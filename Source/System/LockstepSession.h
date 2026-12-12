#pragma once

#include "Constants.h"
#include "PlayerInputFrame.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

namespace RTE {

	/// A lockstep multiplayer game. Every machine runs the whole simulation itself, and the only thing sent between them is each player's input, as PlayerInputFrames.
	/// Since the simulation is deterministic, the same input on the same sim update makes it play out the same everywhere.
	///
	/// One machine hosts and the others join it. Each machine sends its player's input for a sim update a few updates ahead of time (the input delay), to hide the time it takes to get to the others.
	/// The host gathers everyone's input for each sim update and sends it out together, so all machines run each sim update with exactly the same input, in the same order. A machine only runs a sim update once it has that input, and waits for it otherwise.
	/// The machines also send the host a hash of their simulation state after each sim update, so the host can tell when one of them stops matching (desyncs).
	class LockstepSession {

	public:
		static constexpr unsigned short c_DefaultPort = 27450; //!< The port the host listens on, unless told otherwise.
		static constexpr int c_AutomaticInputDelay = 0; //!< The input delay that means the host picks it once everyone has joined, from how long it takes to get to them.

		/// Starts hosting a game, waiting for the other players to join before the simulation starts.
		/// @param port The port to listen on.
		/// @param playerCount How many players the game is for, including the host.
		/// @param inputDelay How many sim updates ahead of time input is sent, or c_AutomaticInputDelay to pick it from the ping of the players who join.
		/// @param scenario A description of what the game is started with, which the joining machines have to match. See InputReplay::GetScenarioArguments().
		static void StartHosting(unsigned short port, int playerCount, int inputDelay, const std::string& scenario);

		/// Starts joining a hosted game.
		/// @param hostAddress The address of the host.
		/// @param port The port the host listens on.
		/// @param playerCount How many players the game is for, which has to match the host's.
		/// @param scenario A description of what this machine's game is started with, which has to match the host's.
		static void StartJoining(const std::string& hostAddress, unsigned short port, int playerCount, const std::string& scenario);

		/// Makes this machine play random input instead of reading its input devices. This is for testing, without anyone having to play.
		/// @param seed The seed of the random input.
		static void SetFuzzInputSeed(uint32_t seed);

		/// Gets whether a lockstep game is going on.
		/// @return Whether a lockstep game is going on.
		static bool IsActive() { return s_Role != Role::None; }

		/// Gets whether the lockstep game failed, such as by a machine desyncing or disconnecting.
		/// @return Whether the game failed.
		static bool HasFailed() { return s_Failed; }

		/// Gets which player this machine plays as.
		/// @return The player of this machine.
		static int GetLocalPlayer() { return s_LocalPlayer; }

		/// Gets how many players the game is for.
		/// @return How many players the game is for.
		static int GetPlayerCount() { return s_PlayerCount; }

		/// Handles what came in from the network. Has to be done every game loop, whether the simulation gets updated or not.
		static void Update();

		/// Gets whether the input of every player for the next sim update is here, so that it can be run. The simulation has to wait until it is.
		/// @return Whether the next sim update can be run.
		static bool ReadyForNextSimUpdate();

		/// Sends this machine's input for a later sim update, and sets everyone's input for this one as virtual input. Has to be done after the UInputMan updates, and before anything in the simulation reads input.
		static void BeginSimUpdate();

		/// Makes the input queries go back to the real devices, and checks this sim update's simulation state against the other machines'. Has to be done after everything in the simulation is updated.
		static void EndSimUpdate();

		/// Leaves the game, letting the other machines know.
		static void Stop();

		/// Gets a short description of what the game is waiting on, if anything, for showing to the player.
		/// @return The description, or an empty string if nothing is being waited on.
		static std::string GetWaitingText();

		/// Gets a string that tells builds apart that could run the simulation differently. Machines with different ones can't play together.
		/// @return The build ID.
		static std::string GetBuildID();

	private:
		enum class Role {
			None,
			Host,
			Client
		};

		/// Everyone's input for one sim update.
		struct SimUpdateInput {
			std::array<std::optional<PlayerInputFrame>, Players::MaxPlayerCount> Frames; //!< Each player's input, once it's here.

			/// Gets whether the input of the first so many players is all here.
			/// @param playerCount How many players to check.
			/// @return Whether their input is all here.
			bool IsComplete(int playerCount) const;
		};

		static Role s_Role; //!< Whether this machine hosts, has joined, or isn't in a game.
		static bool s_Failed; //!< Whether the game failed.
		static bool s_Started; //!< Whether every player has joined and the simulation has started.
		static int s_PlayerCount; //!< How many players the game is for.
		static int s_LocalPlayer; //!< Which player this machine plays as.
		static int s_InputDelay; //!< How many sim updates ahead of time input is sent.
		static std::string s_Scenario; //!< What the game is started with, which every machine has to match.
		static int64_t s_StartSimUpdate; //!< The sim update count when the game started. Sim updates of the game are counted from this, so machines that ran a different number of them before the game started still agree on numbering.

		static bool s_FuzzInput; //!< Whether this machine plays random input instead of reading its input devices.

		static std::map<int64_t, SimUpdateInput> s_Input; //!< The input that's here for the sim updates still to be run, by sim update of the game.
		static std::map<int64_t, uint64_t> s_LocalStateHashes; //!< This machine's simulation state hash after each recent sim update of the game.
		static std::map<int64_t, std::map<int, uint64_t>> s_RemoteStateHashes; //!< The host's record of the other machines' state hashes that it couldn't check yet, by sim update of the game and player.

		static int64_t s_WaitingSince; //!< When the simulation started waiting for input, in real time milliseconds, or -1 if it isn't waiting.

		/// Gets the number of the sim update of the game that's being run, or that ran last.
		/// @return The sim update of the game.
		static int64_t GetGameSimUpdate();

		/// Starts the game once every player has joined: every machine starts out with empty input for the sim updates that come before anyone could have sent any.
		static void StartGame();

		/// Gets this machine's input for a sim update.
		/// @return The input frame.
		static PlayerInputFrame GetLocalInput();

		/// Compares a machine's state hash for a sim update with the host's own, and reports a desync if they differ.
		/// @param simUpdate The sim update of the game.
		/// @param player The player whose machine the hash is from.
		/// @param hash The hash.
		static void CheckRemoteStateHash(int64_t simUpdate, int player, uint64_t hash);

		/// Reports what went wrong and ends the game, making the program quit with a failure code.
		/// @param message What went wrong.
		static void Fail(const std::string& message);

		/// Handles a message from another machine.
		/// @param data The message, starting with its message ID.
		/// @param size The size of the message, in bytes.
		/// @param sender The RakNetGUID of the machine that sent it, as a number.
		static void HandleMessage(const unsigned char* data, size_t size, uint64_t sender);
	};
} // namespace RTE
