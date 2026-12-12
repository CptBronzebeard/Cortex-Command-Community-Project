#pragma once

#include "Constants.h"
#include "PlayerInputFrame.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <optional>
#include <vector>
#include <random>
#include <string>

namespace RTE {

	/// Records the input of all players to a replay file, one PlayerInputFrame per player per sim update, or plays such a file back.
	/// While it's active, the simulation reads all player input from virtual input frames (see UInputMan::SetVirtualPlayerInput) instead of the real devices, both when recording and when playing back, so that both runs read their input the same way.
	/// A replay only plays back the same as it was recorded on the same platform and build, started with the same scenario arguments (see GetScenarioArguments()).
	class InputReplay {

	public:
		/// Starts recording the input of all players to a replay file.
		/// @param replayFilePath The path of the replay file to write.
		/// @param scenario A description of what the run was started with, written to the replay so playing it back can check it's started the same way.
		static void StartRecording(const std::string& replayFilePath, const std::string& scenario);

		/// Starts playing back the input of a replay file, instead of reading the real input devices.
		/// @param replayFilePath The path of the replay file to read.
		/// @param scenario A description of what this run was started with, which has to match the one the replay was recorded with.
		static void StartPlaying(const std::string& replayFilePath, const std::string& scenario);

		/// Makes a recording generate random input for the human players instead of reading the real input devices. This is for testing that input plays back the same, without anyone having to play.
		/// This also seeds GenerateFuzzInput() for use without recording.
		/// @param seed The seed of the random input.
		static void SetFuzzInputSeed(uint32_t seed);

		/// Gets whether input is being recorded or played back.
		/// @return Whether input is being recorded or played back.
		static bool IsActive() { return s_Mode != Mode::Inactive; }

		/// Gets whether something went wrong with the replay, such as it not matching the run it's played back in.
		/// @return Whether the replay failed.
		static bool HasFailed() { return s_Failed; }

		/// Sets the virtual input of all players for this sim update, recording it or reading it from the replay. Has to be done after the UInputMan updates, and before anything in the simulation reads input.
		static void BeginSimUpdate();

		/// Makes the input queries go back to the real devices, so menus and such outside the simulation work as usual.
		static void EndSimUpdate();

		/// Stops recording or playing back, and closes the replay file.
		static void Stop();

		/// Gets the command line arguments that decide what a run plays out as, the ones a replay has to be played back with as well.
		/// @param argCount Argument count, as given to main().
		/// @param argValue Argument values, as given to main().
		/// @return The arguments, one per line.
		static std::string GetScenarioArguments(int argCount, char** argValue);

		/// Turns a description made by GetScenarioArguments() back into command line arguments, for joining a lockstep game whose host sent it. As it comes from another machine, it's strict about what it takes:
		/// only the arguments that pick an Activity and Scene, the seed and the player count, and nothing like saved games or modules, which would have this machine load files the host picks.
		/// Values can't start with a "-", so they can't be taken for arguments, only have characters names of presets have, and numbers have to be numbers in range.
		/// @param scenario The description.
		/// @return The arguments, or nothing if the description isn't one a lockstep game is started with.
		static std::optional<std::vector<std::string>> ParseScenarioArguments(const std::string& scenario);

		/// Gets the input of a player from their real input devices, the way it's recorded.
		/// @param player Which player's input devices to read.
		/// @return The input frame.
		static PlayerInputFrame SampleRealInput(int player);

		/// Generates random input for a player, carrying on from the input generated for them before. See SetFuzzInputSeed().
		/// @param player Which player to generate input for. Only human players get any input.
		/// @return The input frame.
		static PlayerInputFrame GenerateFuzzInput(int player);

	private:
		enum class Mode {
			Inactive,
			Recording,
			Playing
		};

		static constexpr char c_FileMagic[8] = {'C', 'C', 'R', 'P', 'L', 'A', 'Y', '3'}; //!< What every replay file starts with. The digit is the format version.

		static Mode s_Mode; //!< Whether input is being recorded, played back or neither.
		static bool s_Failed; //!< Whether something went wrong with the replay.
		static bool s_ReachedEnd; //!< Whether playback ran out of recorded sim updates.
		static std::string s_ReplayFilePath; //!< The path of the replay file.
		static std::fstream s_ReplayFile; //!< The replay file being recorded to or played back from.

		static bool s_FuzzInput; //!< Whether a recording generates random input instead of reading the real devices.
		static std::mt19937 s_FuzzRNG; //!< The random number generator for fuzzed input. Separate from the simulation's, which it mustn't disturb.
		static std::array<PlayerInputFrame, Players::MaxPlayerCount> s_FuzzPreviousFrames; //!< The fuzzed input of the previous sim update, which the next one carries on from.
		static std::array<float, Players::MaxPlayerCount> s_FuzzAimAngles; //!< The angle each fuzzed player is aiming at, which drifts around.
		static std::array<Vector, Players::MaxPlayerCount> s_FuzzGUIMousePositions; //!< Where each fuzzed player has the menu mouse cursor, which wanders around the screen.

		/// Opens the replay file, and quits the program if that fails.
		/// @param replayFilePath The path of the replay file.
		/// @param openMode Whether to open the file for reading or writing.
		static void OpenReplayFile(const std::string& replayFilePath, std::ios::openmode openMode);

		/// Reports that the replay doesn't fit this run, stops using it, and makes the program quit with a failure code.
		/// @param message What went wrong.
		static void Fail(const std::string& message);
	};
} // namespace RTE
