#pragma once

#include "Constants.h"
#include "PlayerInputFrame.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace RTE {

	/// A lockstep multiplayer game. Every machine runs the whole simulation itself, and the only thing sent between them is each player's input, as PlayerInputFrames.
	/// Since the simulation is deterministic, the same input on the same sim update makes it play out the same everywhere.
	///
	/// One machine hosts and the others join it. Each machine sends its player's input for a sim update a few updates ahead of time (the input delay), to hide the time it takes to get to the others.
	/// The host gathers everyone's input for each sim update and sends it out together, so all machines run each sim update with exactly the same input, in the same order. A machine only runs a sim update once it has that input, and waits for it otherwise.
	///
	/// The machines also send the host a hash of their simulation state after each sim update, so the host can tell when one of them stops matching (desyncs).
	/// A machine that desyncs gets put back in sync by having it start over: it restarts the game, joins again, gets every sim update's input from the host so far, and runs through them as fast as it can until it catches up.
	/// Since the simulation is deterministic, that gets it to exactly the host's state, with nothing lost, unlike loading a saved game. Meanwhile, the others play on, with that player's input left empty.
	/// A machine that leaves or crashes can rejoin the same way.
	class LockstepSession {

	public:
		static constexpr unsigned short c_DefaultPort = 27450; //!< The port the host listens on, unless told otherwise.
		static constexpr int c_AutomaticInputDelay = 0; //!< The input delay that means the host picks it once everyone has joined, from how long it takes to get to them.

		/// Keeps the command line this program was started with, for restarting the same way to get back in sync after a desync.
		/// @param argCount Argument count, as given to main().
		/// @param argValue Argument values, as given to main().
		static void SetRelaunchCommand(int argCount, char** argValue);

		/// Starts hosting a game, waiting for the other players to join before the simulation starts.
		/// @param port The port to listen on.
		/// @param playerCount How many players the game is for, including the host.
		/// @param inputDelay How many sim updates ahead of time input is sent, or c_AutomaticInputDelay to pick it from the ping of the players who join.
		/// @param scenario A description of what the game is started with, which the joining machines have to match. See InputReplay::GetScenarioArguments().
		static void StartHosting(unsigned short port, int playerCount, int inputDelay, const std::string& scenario);

		/// Starts joining a hosted game, or rejoining one that's already going.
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

		/// Gets whether the lockstep game failed, such as by a machine desyncing over and over, or the host leaving.
		/// @return Whether the game failed.
		static bool HasFailed() { return s_Failed; }

		/// Gets whether this machine is catching up to the host after joining a game that was already going, by running through the input of every sim update so far as fast as it can.
		/// @return Whether this machine is catching up.
		static bool IsCatchingUp() { return s_CatchingUp; }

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

		/// Leaves the game, letting the other machines know. The host first gives the others a little while to get through the input it sent them, so they can finish too.
		static void Stop();

		/// Lets the game know this machine's player paused, and its simulation is going to stop for a while. The others play on without them, and this machine catches up when it's unpaused.
		/// The host's simulation decides how everyone's goes, so when the host pauses, everyone has to wait.
		static void OnLocalPause();

		/// Lets the game know this machine's player unpaused, so it catches up with what the others played meanwhile and plays again.
		static void OnLocalResume();

		/// Gets a short description of what's going on with the game that the player should know about, like what it's waiting on or other players catching up.
		/// @return The description, or an empty string if there's nothing to tell.
		static std::string GetStatusText();

		/// Gets a string that tells builds apart that could run the simulation differently. Machines with different ones can't play together.
		/// @return The build ID.
		static std::string GetBuildID();

	private:
		enum class Role {
			None,
			Host,
			Client
		};

		/// Where a player is at, as far as the host is concerned.
		enum class PlayerState {
			NotJoined, //!< Nobody has joined as this player yet.
			Live, //!< Playing, with their input coming in.
			Away, //!< Gone, because they desynced or left, but they can rejoin. Their input is left empty meanwhile.
			Paused, //!< Paused, so their machine's simulation isn't going. Their input is left empty until they unpause and catch up.
			CatchingUp //!< Rejoined, and running through the game so far. Their input is left empty until they're caught up.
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
		static bool s_Started; //!< Whether the simulation has started: every player has joined, or this machine has rejoined a game that's going.
		static bool s_CatchingUp; //!< Whether this machine is running through the game so far after rejoining or unpausing.
		static bool s_LocallyPaused; //!< Whether this machine's player has paused.
		static int s_PlayerCount; //!< How many players the game is for.
		static int s_LocalPlayer; //!< Which player this machine plays as.
		static int s_InputDelay; //!< How many sim updates ahead of time input is sent.
		static std::string s_Scenario; //!< What the game is started with, which every machine has to match.
		static int64_t s_StartSimUpdate; //!< The sim update count when the game started. Sim updates of the game are counted from this, so machines that ran a different number of them before the game started still agree on numbering.
		static std::vector<std::string> s_RelaunchCommand; //!< The command line this program was started with.

		static bool s_FuzzInput; //!< Whether this machine plays random input instead of reading its input devices.

		static std::map<int64_t, SimUpdateInput> s_Input; //!< The input that's here for the sim updates still to be run, by sim update of the game.
		static std::map<int64_t, uint64_t> s_LocalStateHashes; //!< This machine's simulation state hash after each recent sim update of the game.
		static std::map<int64_t, std::map<int, uint64_t>> s_RemoteStateHashes; //!< The host's record of the other machines' state hashes that it couldn't check yet, by sim update of the game and player.

		static std::vector<std::array<PlayerInputFrame, Players::MaxPlayerCount>> s_InputHistory; //!< The host's record of everyone's input for every sim update of the game so far, for machines that rejoin. Index 0 is sim update 1.
		static std::array<PlayerState, Players::MaxPlayerCount> s_PlayerStates; //!< Where each player is at, for the host.
		static std::array<int64_t, Players::MaxPlayerCount> s_PlayerLiveFrom; //!< For the host, the first sim update each player's own input is used for, since they joined or caught up. Their input before that is left empty.
		static std::array<int64_t, Players::MaxPlayerCount> s_PlayerProgress; //!< For the host, the last sim update each player's machine has run, as far as the host knows.
		static std::array<std::vector<int64_t>, Players::MaxPlayerCount> s_PlayerResyncTimes; //!< For the host, when each player had to resync, in real time milliseconds, to tell when a machine keeps desyncing.
		static int64_t s_RejoinHistorySimUpdates; //!< For a rejoining machine, how many sim updates of input the host is sending it to catch up with.
		static int64_t s_NextHistorySimUpdate; //!< For a rejoining machine, the sim update the next input to catch up with from the host has to start at, as it comes in order.
		static std::array<uint64_t, Players::MaxPlayerCount> s_PlayerRejoinTokens; //!< For the host, the secret each player's machine got when it joined, which it has to show to rejoin as that player.
		static uint64_t s_RejoinToken; //!< For a joining machine, the secret the host gave it, to show when rejoining.
		static std::string s_HostAddress; //!< For a joining machine, the address and port of the host, which the rejoin token is kept with.

		/// Gets the file a joining machine keeps its rejoin token in, so it can rejoin after it crashed or was closed, by starting again the same way.
		/// @return The path of the file.
		static std::string GetRejoinTokenFilePath();

		static int64_t s_WaitingSince; //!< When the simulation started waiting for input, in real time milliseconds, or -1 if it isn't waiting.

		/// Gets the number of the sim update of the game that's being run, or that ran last.
		/// @return The sim update of the game.
		static int64_t GetGameSimUpdate();

		/// Starts the game. When everyone starts together, every machine starts out with empty input for the sim updates that come before anyone could have sent any. A machine that rejoins gets that from the host instead.
		/// @param rejoining Whether this machine is rejoining a game that's already going.
		static void StartGame(bool rejoining);

		/// Gets this machine's input for a sim update.
		/// @return The input frame.
		static PlayerInputFrame GetLocalInput();

		/// Compares a machine's state hash for a sim update with the host's own, and has the machine resync if they differ.
		/// @param simUpdate The sim update of the game.
		/// @param player The player whose machine the hash is from.
		/// @param hash The hash.
		static void CheckRemoteStateHash(int64_t simUpdate, int player, uint64_t hash);

		/// Has the host put a player back in sync, by having their machine restart and catch up. If they keep desyncing, the game fails instead, as there's something that keeps it from playing out the same.
		/// @param player The player whose machine desynced.
		/// @param simUpdate The sim update it desynced at.
		static void ResyncPlayer(int player, int64_t simUpdate);

		/// Lets a machine join as a player whose machine is gone, sending it the input of every sim update so far to catch up with.
		/// @param player The player to rejoin as.
		static void RejoinPlayer(int player);

		/// Restarts this program the same way it was started, to rejoin the game and catch up. Only returns if that fails.
		static void Relaunch();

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
