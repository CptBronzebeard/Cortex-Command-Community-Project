#include "InputReplay.h"

#include "ActivityMan.h"
#include "ConsoleMan.h"
#include "TimerMan.h"
#include "UInputMan.h"

#include "Activity.h"
#include "DeterminismChecker.h"

#include "RTEError.h"
#include "System.h"

#include <cmath>
#include <cstdlib>
#include <cctype>
#include <iostream>
#include <sstream>
#include <string_view>
#include <unordered_map>

using namespace RTE;

InputReplay::Mode InputReplay::s_Mode = Mode::Inactive;
bool InputReplay::s_Failed = false;
bool InputReplay::s_ReachedEnd = false;
std::string InputReplay::s_ReplayFilePath;
std::fstream InputReplay::s_ReplayFile;
bool InputReplay::s_FuzzInput = false;
std::mt19937 InputReplay::s_FuzzRNG;
std::array<PlayerInputFrame, Players::MaxPlayerCount> InputReplay::s_FuzzPreviousFrames;
std::array<float, Players::MaxPlayerCount> InputReplay::s_FuzzAimAngles;
std::array<Vector, Players::MaxPlayerCount> InputReplay::s_FuzzGUIMousePositions;

namespace {
	void WriteString(std::ostream& stream, const std::string& value) {
		uint32_t length = static_cast<uint32_t>(value.size());
		stream.write(reinterpret_cast<const char*>(&length), sizeof(length));
		stream.write(value.data(), length);
	}

	bool ReadString(std::istream& stream, std::string& value) {
		uint32_t length = 0;
		stream.read(reinterpret_cast<char*>(&length), sizeof(length));
		// Anything this long isn't a scenario description, but a file that isn't a replay.
		if (!stream || length > 1 << 20) {
			return false;
		}
		value.resize(length);
		stream.read(value.data(), length);
		return static_cast<bool>(stream);
	}
} // namespace

namespace {
	/// How many values follow each argument that decides what a run plays out as. Anything else, like being headless or how long to run for, can differ between recording and playing back.
	const std::unordered_map<std::string_view, int> c_ScenarioArguments = {
	    {"-seed", 1},
	    {"-activity", 3},
	    {"-save", 1},
	    {"-editor", 1},
	    {"-module", 1},
	    {"-lockstep-players", 1},
	};
} // namespace

std::string InputReplay::GetScenarioArguments(int argCount, char** argValue) {
	const auto& scenarioArguments = c_ScenarioArguments;

	std::string scenario;
	for (int i = 1; i < argCount; ++i) {
		auto scenarioArgument = scenarioArguments.find(argValue[i]);
		if (scenarioArgument == scenarioArguments.end() || i + scenarioArgument->second >= argCount) {
			continue;
		}
		scenario += argValue[i];
		for (int value = 0; value < scenarioArgument->second; ++value) {
			scenario += std::string(" \"") + argValue[++i] + "\"";
		}
		scenario += "\n";
	}
	return scenario;
}

std::optional<std::vector<std::string>> InputReplay::ParseScenarioArguments(const std::string& scenario) {
	// Only what a lockstep game is started with, with how many values each takes.
	static const std::unordered_map<std::string_view, int> joinableScenarioArguments = {
	    {"-seed", 1},
	    {"-activity", 3},
	    {"-lockstep-players", 1},
	};
	auto isSafeValue = [](const std::string& value) {
		if (value.empty() || value.size() > 128 || value.front() == '-') {
			return false;
		}
		return std::all_of(value.begin(), value.end(), [](char character) {
			return std::isalnum(static_cast<unsigned char>(character)) || std::string_view(" '.,()&!_-:").find(character) != std::string_view::npos;
		});
	};
	auto isNumberInRange = [](const std::string& value, long long min, long long max) {
		if (value.empty() || value.size() > 10 || !std::all_of(value.begin(), value.end(), [](char character) { return character >= '0' && character <= '9'; })) {
			return false;
		}
		long long number = std::atoll(value.c_str());
		return number >= min && number <= max;
	};

	std::vector<std::string> arguments;
	std::istringstream lines(scenario);
	std::string line;
	while (std::getline(lines, line)) {
		size_t nameEnd = line.find(' ');
		std::string name = line.substr(0, nameEnd);
		auto scenarioArgument = joinableScenarioArguments.find(name);
		if (scenarioArgument == joinableScenarioArguments.end()) {
			return std::nullopt;
		}
		size_t firstValue = arguments.size() + 1;
		arguments.push_back(name);
		// Each value is quoted, and can't have quotes or control characters in it.
		size_t position = nameEnd;
		for (int value = 0; value < scenarioArgument->second; ++value) {
			if (position == std::string::npos || position + 1 >= line.size() || line[position] != ' ' || line[position + 1] != '"') {
				return std::nullopt;
			}
			size_t valueEnd = line.find('"', position + 2);
			if (valueEnd == std::string::npos) {
				return std::nullopt;
			}
			std::string valueText = line.substr(position + 2, valueEnd - position - 2);
			if (!isSafeValue(valueText)) {
				return std::nullopt;
			}
			arguments.push_back(valueText);
			position = valueEnd + 1;
		}
		if (position != line.size()) {
			return std::nullopt;
		}
		if ((name == "-seed" && !isNumberInRange(arguments[firstValue], 0, 4294967295LL)) || (name == "-lockstep-players" && !isNumberInRange(arguments[firstValue], 2, Players::MaxPlayerCount))) {
			return std::nullopt;
		}
	}
	return arguments;
}

void InputReplay::OpenReplayFile(const std::string& replayFilePath, std::ios::openmode openMode) {
	s_ReplayFilePath = replayFilePath;
	s_ReplayFile.open(replayFilePath, openMode | std::ios::binary);
	if (!s_ReplayFile.is_open()) {
		// This happens before there are any managers around to report through, and carrying on without the replay would look just like a run that used it.
		RTEError::ShowMessageBox("Failed to open the replay file \"" + replayFilePath + "\"!");
		std::exit(EXIT_FAILURE);
	}
}

void InputReplay::StartRecording(const std::string& replayFilePath, const std::string& scenario) {
	OpenReplayFile(replayFilePath, std::ios::out | std::ios::trunc);
	s_ReplayFile.write(c_FileMagic, sizeof(c_FileMagic));
	WriteString(s_ReplayFile, scenario);
	s_Mode = Mode::Recording;
}

void InputReplay::StartPlaying(const std::string& replayFilePath, const std::string& scenario) {
	OpenReplayFile(replayFilePath, std::ios::in);

	char magic[sizeof(c_FileMagic)] = {};
	s_ReplayFile.read(magic, sizeof(magic));
	std::string recordedScenario;
	if (!s_ReplayFile || !std::equal(std::begin(magic), std::end(magic), std::begin(c_FileMagic)) || !ReadString(s_ReplayFile, recordedScenario)) {
		std::cerr << "\"" << replayFilePath << "\" isn't a replay file, or is from a different version of the replay format." << std::endl;
		std::exit(EXIT_FAILURE);
	}
	if (recordedScenario != scenario) {
		std::cerr << "The replay \"" << replayFilePath << "\" was recorded with different arguments, so it can't play back the same.\nRecorded with:\n" << recordedScenario << "Started with:\n" << scenario << std::flush;
		std::exit(EXIT_FAILURE);
	}
	s_Mode = Mode::Playing;
}

void InputReplay::SetFuzzInputSeed(uint32_t seed) {
	s_FuzzInput = true;
	s_FuzzRNG.seed(seed);
	s_FuzzPreviousFrames.fill(PlayerInputFrame());
	s_FuzzAimAngles.fill(0.0F);
	s_FuzzGUIMousePositions.fill(Vector(static_cast<float>(c_DefaultResX / 2), static_cast<float>(c_DefaultResY / 2)));
}

PlayerInputFrame InputReplay::SampleRealInput(int player) {
	PlayerInputFrame frame = g_UInputMan.SamplePlayerInputFrame(player);
	// Typing into the console shouldn't also move the player's actor around. The Controller used to check this itself, but it can't for input from a replay or another machine, where the console's state is its own.
	if (g_ConsoleMan.IsEnabled() && !g_ConsoleMan.IsReadOnly()) {
		frame = frame.WithoutInput();
	}
	// The machines this goes to, or the replay it's played back from, sanitize it when they read it, so this machine has to use exactly what they'll get. A gamepad axis can go a hair past -1, and the mouse can be off the window.
	frame.Sanitize();
	return frame;
}

PlayerInputFrame InputReplay::GenerateFuzzInput(int player) {
	PlayerInputFrame frame;
	frame.Device = InputDevice::DEVICE_MOUSE_KEYB;

	const Activity* activity = g_ActivityMan.GetActivity();
	if (!activity || !activity->PlayerHuman(player)) {
		s_FuzzPreviousFrames[player] = frame;
		return frame;
	}

	const PlayerInputFrame& previous = s_FuzzPreviousFrames[player];
	std::uniform_real_distribution<float> chance(0.0F, 1.0F);

	// Each element gets pressed now and then, and held for a while, like someone playing would.
	auto fuzzButton = [&chance](uint64_t previousHeld, int index, uint64_t& held, uint64_t& pressed, uint64_t& released) {
		bool wasHeld = PlayerInputFrame::HasBit(previousHeld, index);
		bool isHeld = chance(s_FuzzRNG) < (wasHeld ? 0.9F : 0.02F);
		if (isHeld) {
			PlayerInputFrame::SetBit(held, index);
		}
		if (isHeld && !wasHeld) {
			PlayerInputFrame::SetBit(pressed, index);
		}
		if (!isHeld && wasHeld) {
			PlayerInputFrame::SetBit(released, index);
		}
	};

	for (int element = 0; element < InputElements::INPUT_COUNT; ++element) {
		// These open the pause menu and such, which would stop the run.
		if (element == InputElements::INPUT_START || element == InputElements::INPUT_BACK) {
			continue;
		}
		fuzzButton(previous.ElementsHeld, element, frame.ElementsHeld, frame.ElementsPressed, frame.ElementsReleased);
	}

	uint64_t mouseHeld = 0;
	uint64_t mousePressed = 0;
	uint64_t mouseReleased = 0;
	for (int button: {MouseButtons::MOUSE_LEFT, MouseButtons::MOUSE_RIGHT}) {
		fuzzButton(previous.MouseButtonsHeld, button, mouseHeld, mousePressed, mouseReleased);
	}
	frame.MouseButtonsHeld = static_cast<uint8_t>(mouseHeld);
	frame.MouseButtonsPressed = static_cast<uint8_t>(mousePressed);
	frame.MouseButtonsReleased = static_cast<uint8_t>(mouseReleased);

	if (chance(s_FuzzRNG) < 0.01F) {
		frame.MouseWheelChange = chance(s_FuzzRNG) < 0.5F ? -1 : 1;
	}

	std::uniform_real_distribution<float> drift(-0.2F, 0.2F);
	s_FuzzAimAngles[player] += drift(s_FuzzRNG);
	frame.AnalogAim = Vector(std::cos(s_FuzzAimAngles[player]), std::sin(s_FuzzAimAngles[player]));

	std::uniform_real_distribution<float> mouseMovement(-5.0F, 5.0F);
	frame.MouseMovement = Vector(mouseMovement(s_FuzzRNG), mouseMovement(s_FuzzRNG));

	// The menu mouse cursor wanders around the screen, so that fuzzing clicks the buttons of menus like the buy menu.
	std::uniform_real_distribution<float> menuMouseMovement(-12.0F, 12.0F);
	Vector& guiMousePosition = s_FuzzGUIMousePositions[player];
	guiMousePosition.SetX(std::clamp(guiMousePosition.GetX() + menuMouseMovement(s_FuzzRNG), 0.0F, static_cast<float>(c_DefaultResX - 1)));
	guiMousePosition.SetY(std::clamp(guiMousePosition.GetY() + menuMouseMovement(s_FuzzRNG), 0.0F, static_cast<float>(c_DefaultResY - 1)));
	frame.GUIMousePosition = guiMousePosition;

	// Now and then a menu key gets pressed, a letter typed, or shift held, so fuzzing gets to menus' keyboard handling too.
	// Never escape or space, though, which after a game is over end it, and that would end the run.
	for (int key = 0; key < PlayerInputFrame::GUIKeyCount; ++key) {
		if (key != PlayerInputFrame::GUIKeyEscape && key != PlayerInputFrame::GUIKeySpace && chance(s_FuzzRNG) < 0.003F) {
			frame.GUIKeysHeld |= static_cast<uint16_t>(1 << key);
			frame.GUIKeysPressed |= static_cast<uint16_t>(1 << key);
		}
	}
	if (chance(s_FuzzRNG) < 0.01F) {
		frame.GUITextInput[0] = static_cast<char>('a' + static_cast<int>(chance(s_FuzzRNG) * 25.99F));
	}
	if (chance(s_FuzzRNG) < 0.05F) {
		frame.GUIModifiers = PlayerInputFrame::GUIModifierShift;
	}
	frame.Sanitize();

	s_FuzzPreviousFrames[player] = frame;
	return frame;
}

void InputReplay::BeginSimUpdate() {
	if (!IsActive()) {
		return;
	}
	g_UInputMan.ClearVirtualPlayerInput();

	int64_t simUpdate = g_TimerMan.GetSimUpdateCount();
	std::array<PlayerInputFrame, Players::MaxPlayerCount> frames;

	if (s_Mode == Mode::Recording) {
		for (int player = Players::PlayerOne; player < Players::MaxPlayerCount; ++player) {
			frames[player] = s_FuzzInput ? GenerateFuzzInput(player) : SampleRealInput(player);
		}
		s_ReplayFile.write(reinterpret_cast<const char*>(&simUpdate), sizeof(simUpdate));
		for (const PlayerInputFrame& frame: frames) {
			frame.Write(s_ReplayFile);
		}
	} else if (!s_ReachedEnd) {
		int64_t recordedSimUpdate = 0;
		s_ReplayFile.read(reinterpret_cast<char*>(&recordedSimUpdate), sizeof(recordedSimUpdate));
		if (s_ReplayFile.eof()) {
			s_ReachedEnd = true;
			g_ConsoleMan.PrintString("SYSTEM: The replay has ended, there's no more recorded input.");
		} else {
			bool readAll = static_cast<bool>(s_ReplayFile);
			for (PlayerInputFrame& frame: frames) {
				readAll = readAll && frame.Read(s_ReplayFile);
			}
			if (!readAll) {
				Fail("The replay \"" + s_ReplayFilePath + "\" is cut off in the middle of sim update " + std::to_string(recordedSimUpdate) + ".");
				return;
			}
			if (recordedSimUpdate != simUpdate) {
				Fail("The replay \"" + s_ReplayFilePath + "\" has input for sim update " + std::to_string(recordedSimUpdate) + " where this run is at sim update " + std::to_string(simUpdate) + ".");
				return;
			}
		}
	}

	StateHasher inputHasher;
	for (int player = Players::PlayerOne; player < Players::MaxPlayerCount; ++player) {
		g_UInputMan.SetVirtualPlayerInput(player, frames[player]);
		frames[player].AddToHash(inputHasher);
	}
	DeterminismCheck("Player input", inputHasher.GetHash());
}

void InputReplay::EndSimUpdate() {
	if (IsActive()) {
		g_UInputMan.ClearVirtualPlayerInput();
	}
}

void InputReplay::Fail(const std::string& message) {
	s_Failed = true;
	std::cerr << "Replay failed: " << message << std::endl;
	g_ConsoleMan.PrintString("ERROR: " + message);
	g_UInputMan.ClearVirtualPlayerInput();
	Stop();
	System::SetQuit(true);
}

void InputReplay::Stop() {
	if (!IsActive()) {
		return;
	}
	s_ReplayFile.close();
	s_Mode = Mode::Inactive;
}
