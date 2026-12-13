/*          ______   ______   ______  ______  ______  __  __       ______   ______   __    __   __    __   ______   __   __   _____
           /\  ___\ /\  __ \ /\  == \/\__  _\/\  ___\/\_\_\_\     /\  ___\ /\  __ \ /\ "-./  \ /\ "-./  \ /\  __ \ /\ "-.\ \ /\  __-.
           \ \ \____\ \ \/\ \\ \  __<\/_/\ \/\ \  __\\/_/\_\/_    \ \ \____\ \ \/\ \\ \ \-./\ \\ \ \-./\ \\ \  __ \\ \ \-.  \\ \ \/\ \
            \ \_____\\ \_____\\ \_\ \_\ \ \_\ \ \_____\/\_\/\_\    \ \_____\\ \_____\\ \_\ \ \_\\ \_\ \ \_\\ \_\ \_\\ \_\\"\_\\ \____-
             \/_____/ \/_____/ \/_/ /_/  \/_/  \/_____/\/_/\/_/     \/_____/ \/_____/ \/_/  \/_/ \/_/  \/_/ \/_/\/_/ \/_/ \/_/ \/____/
   ______   ______   __    __   __    __   __  __   __   __   __   ______  __  __       ______  ______   ______      __   ______   ______   ______
  /\  ___\ /\  __ \ /\ "-./  \ /\ "-./  \ /\ \/\ \ /\ "-.\ \ /\ \ /\__  _\/\ \_\ \     /\  == \/\  == \ /\  __ \    /\ \ /\  ___\ /\  ___\ /\__  _\
  \ \ \____\ \ \/\ \\ \ \-./\ \\ \ \-./\ \\ \ \_\ \\ \ \-.  \\ \ \\/_/\ \/\ \____ \    \ \  _-/\ \  __< \ \ \/\ \  _\_\ \\ \  __\ \ \ \____\/_/\ \/
   \ \_____\\ \_____\\ \_\ \ \_\\ \_\ \ \_\\ \_____\\ \_\\"\_\\ \_\  \ \_\ \/\_____\    \ \_\   \ \_\ \_\\ \_____\/\_____\\ \_____\\ \_____\  \ \_\
    \/_____/ \/_____/ \/_/  \/_/ \/_/  \/_/ \/_____/ \/_/ \/_/ \/_/   \/_/  \/_____/     \/_/    \/_/ /_/ \/_____/\/_____/ \/_____/ \/_____/   \/_/

/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\/////\\\\\*/

/// <summary>
/// Main driver implementation of the Retro Terrain Engine.
/// Data Realms, LLC - http://www.datarealms.com
/// Cortex Command Community Project - https://github.com/cortex-command-community
/// Cortex Command Community Project Discord - https://discord.gg/TSU6StNQUG
/// </summary>

#include "allegro.h"
#include <cmath>
#include <optional>
#include <sstream>
#include <unordered_map>
#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>

#include "GUI.h"
#include "GUIInputWrapper.h"
#include "AllegroScreen.h"
#include "AllegroBitmap.h"

#include "MainMenuGUI.h"
#include "ScenarioGUI.h"
#include "PauseMenuGUI.h"
#include "TitleScreen.h"
#include "LoadingScreen.h"

#include "MenuMan.h"
#include "ConsoleMan.h"
#include "SettingsMan.h"
#include "PresetMan.h"
#include "UInputMan.h"
#include "PerformanceMan.h"
#include "FrameMan.h"
#include "PostProcessMan.h"
#include "SceneMan.h"
#include "MetaMan.h"
#include "WindowMan.h"
#include "GLResourceMan.h"
#include "CameraMan.h"
#include "ActivityMan.h"
#include "PrimitiveMan.h"
#include "ThreadMan.h"
#include "LuaMan.h"
#include "MusicMan.h"
#include "System.h"
#include "DeterminismChecker.h"
#include "InputReplay.h"
#include "LockstepSession.h"
#include "LockstepLobbyGUI.h"

#include "RenderTarget.h"
#include "tracy/Tracy.hpp"

#include "imgui_impl_sdl3.h"

#ifdef _WIN32
#include "windows.h"
#endif

extern "C" {
FILE __iob_func[3] = {*stdin, *stdout, *stderr};
}

using namespace RTE;

/// <summary>
/// The number of simulation updates to quit after, as set by command-line argument. Negative means to keep going.
/// </summary>
static long long s_SimUpdatesToQuitAfter = -1;

/// <summary>
/// Whether to quit once the Activity is over, as set by command-line argument.
/// </summary>
static bool s_QuitWhenActivityOver = false;

/// <summary>
/// Initializes all the essential managers.
/// </summary>
void InitializeManagers() {
	ThreadMan::Construct();
	TimerMan::Construct();
	PresetMan::Construct();
	SettingsMan::Construct();
	WindowMan::Construct();
	GLResourceMan::Construct();
	LuaMan::Construct();
	FrameMan::Construct();
	PerformanceMan::Construct();
	PostProcessMan::Construct();
	PrimitiveMan::Construct();
	AudioMan::Construct();
	GUISound::Construct();
	MusicMan::Construct();
	UInputMan::Construct();
	ConsoleMan::Construct();
	SceneMan::Construct();
	MovableMan::Construct();
	MetaMan::Construct();
	MenuMan::Construct();
	CameraMan::Construct();
	ActivityMan::Construct();
	LoadingScreen::Construct();

	g_ThreadMan.Initialize();
	g_SettingsMan.Initialize();
	g_WindowMan.Initialize();
	g_GLResourceMan.Initialize();

	g_LuaMan.Initialize();
	g_TimerMan.Initialize();
	g_FrameMan.Initialize();
	g_PostProcessMan.Initialize();
	g_PerformanceMan.Initialize();

	if (g_AudioMan.Initialize()) {
		g_GUISound.Initialize();
		g_MusicMan.Initialize();
	}

	g_UInputMan.Initialize();
	g_ConsoleMan.Initialize();
	g_SceneMan.Initialize();
	g_MovableMan.Initialize();
	g_MetaMan.Initialize();
	g_MenuMan.Initialize();

	// Overwrite Settings.ini after all the managers are created to fully populate the file. Up until this moment Settings.ini is populated only with minimal required properties to run.
	// If Settings.ini already exists and is fully populated, this will deal with overwriting it to apply any overrides performed by the managers at boot (e.g resolution validation).
	if (g_SettingsMan.SettingsNeedOverwrite()) {
		g_SettingsMan.UpdateSettingsFile();
	}
}

/// <summary>
/// Destroys all the managers and frees all loaded data before termination.
/// </summary>
void DestroyManagers() {
	g_MetaMan.Destroy();
	g_PerformanceMan.Destroy();
	g_MovableMan.Destroy();
	g_SceneMan.Destroy();
	g_ActivityMan.Destroy();
	g_GUISound.Destroy();
	g_AudioMan.Destroy();
	g_MusicMan.Destroy();
	g_PresetMan.Destroy();
	g_UInputMan.Destroy();
	g_PostProcessMan.Destroy();
	g_FrameMan.Destroy();
	g_TimerMan.Destroy();
	g_LuaMan.Destroy();
	ContentFile::FreeAllLoaded();
	g_ConsoleMan.Destroy();
	g_GLResourceMan.Destroy();
	g_WindowMan.Destroy();

#ifdef DEBUG_BUILD
	Entity::ClassInfo::DumpPoolMemoryInfo(Writer("MemCleanupInfo.txt"));
#endif
}

/// <summary>
/// Handling of the command-line arguments that affect how the managers are initialized, so have to be dealt with before that happens.
/// </summary>
/// <param name="argCount">Argument count.</param>
/// <param name="argValue">Argument values.</param>
/// <summary>
/// Gets how many values follow an argument that takes some, so that going through the arguments skips them, and a value is never taken for an argument.
/// Values can come from elsewhere, like the arguments a lockstep game's host says to start with.
/// </summary>
/// <param name="argument">The argument.</param>
/// <returns>How many values follow it.</returns>
int GetArgumentValueCount(const std::string& argument) {
	static const std::unordered_map<std::string, int> valueCounts = {
	    {"-activity", 3},
	    {"-save", 1},
	    {"-editor", 1},
	    {"-module", 1},
	    {"-seed", 1},
	    {"-sim-updates", 1},
	    {"-determinism-record", 1},
	    {"-determinism-verify", 1},
	    {"-replay-record", 1},
	    {"-replay-play", 1},
	    {"-replay-fuzz-input", 1},
	    {"-lockstep-host", 1},
	    {"-lockstep-join", 1},
	    {"-lockstep-join-auto", 1},
	    {"-lockstep-players", 1},
	    {"-lockstep-delay", 1},
	    {"-lockstep-fuzz-input", 1},
	    {"-lockstep-error", 1},
	    {"-lockstep-rendezvous", 1},
	    {"-lockstep-join-code", 1},
	    {"-lockstep-sim-settings", 1},
	    {"-lockstep-mods", 1},
	    {"-lockstep-global-scripts", 1},
	};
	auto valueCount = valueCounts.find(argument);
	return valueCount != valueCounts.end() ? valueCount->second : 0;
}

void HandleEarlyMainArgs(int argCount, char** argValue) {
	std::string replayToRecord;
	std::string replayToPlay;
	std::optional<uint32_t> fuzzInputSeed;
	std::optional<unsigned short> lockstepHostPort;
	std::string lockstepHostAddress;
	int lockstepPlayers = 2;
	int lockstepInputDelay = LockstepSession::c_AutomaticInputDelay;
	std::string lockstepRendezvousServer;
	std::string lockstepGameCode;
	std::optional<uint32_t> lockstepFuzzInputSeed;

	// Skip the first argument because it's always the executable path/name
	for (int i = 1; i < argCount; ++i) {
		std::string currentArg = argValue[i];
		bool lastArg = i + 1 == argCount;

		// The values of the arguments handled later get skipped, so none of them is taken for one of these.
		if (currentArg == "-activity" || currentArg == "-save" || currentArg == "-editor" || currentArg == "-module" || currentArg == "-sim-updates" || currentArg == "-lockstep-join-auto" || currentArg == "-lockstep-error" || currentArg == "-lockstep-sim-settings" || currentArg == "-lockstep-mods" || currentArg == "-lockstep-global-scripts") {
			i += GetArgumentValueCount(currentArg);
			continue;
		}

		if (currentArg == "-headless") {
			System::EnableHeadlessMode();
		} else if (!lastArg && currentArg == "-determinism-record") {
			DeterminismChecker::StartRecording(argValue[++i]);
		} else if (!lastArg && currentArg == "-determinism-verify") {
			DeterminismChecker::StartVerifying(argValue[++i]);
		} else if (!lastArg && currentArg == "-seed") {
			SetRNGSeedOffset(static_cast<uint32_t>(std::atoll(argValue[++i])));
		} else if (!lastArg && currentArg == "-replay-record") {
			replayToRecord = argValue[++i];
		} else if (!lastArg && currentArg == "-replay-play") {
			replayToPlay = argValue[++i];
		} else if (!lastArg && currentArg == "-replay-fuzz-input") {
			fuzzInputSeed = static_cast<uint32_t>(std::atoll(argValue[++i]));
		} else if (!lastArg && currentArg == "-lockstep-host") {
			lockstepHostPort = static_cast<unsigned short>(std::atoi(argValue[++i]));
		} else if (!lastArg && currentArg == "-lockstep-join") {
			lockstepHostAddress = argValue[++i];
		} else if (!lastArg && currentArg == "-lockstep-players") {
			lockstepPlayers = std::atoi(argValue[++i]);
		} else if (!lastArg && currentArg == "-lockstep-delay") {
			lockstepInputDelay = std::atoi(argValue[++i]);
		} else if (!lastArg && currentArg == "-lockstep-fuzz-input") {
			lockstepFuzzInputSeed = static_cast<uint32_t>(std::atoll(argValue[++i]));
		} else if (currentArg == "-lockstep-from-menu") {
			LockstepSession::SetLaunchedFromMenu();
		} else if (!lastArg && currentArg == "-lockstep-rendezvous") {
			lockstepRendezvousServer = argValue[++i];
		} else if (!lastArg && currentArg == "-lockstep-join-code") {
			lockstepGameCode = argValue[++i];
		}
	}

	if ((lockstepHostPort || !lockstepHostAddress.empty() || !lockstepGameCode.empty()) && (!replayToRecord.empty() || !replayToPlay.empty())) {
		RTEError::ShowMessageBox("Can't record or play back a replay in a lockstep game, yet!");
		std::exit(EXIT_FAILURE);
	}
	if (lockstepHostPort) {
		LockstepSession::StartHosting(*lockstepHostPort, lockstepPlayers, lockstepInputDelay, InputReplay::GetScenarioArguments(argCount, argValue), lockstepRendezvousServer);
	} else if (!lockstepGameCode.empty()) {
		LockstepSession::StartJoiningByCode(lockstepGameCode, lockstepRendezvousServer, lockstepPlayers, InputReplay::GetScenarioArguments(argCount, argValue));
	} else if (!lockstepHostAddress.empty()) {
		// The address can come with a port, as in "192.168.1.5:27450".
		unsigned short port = LockstepSession::c_DefaultPort;
		if (size_t colon = lockstepHostAddress.rfind(':'); colon != std::string::npos) {
			port = static_cast<unsigned short>(std::atoi(lockstepHostAddress.c_str() + colon + 1));
			lockstepHostAddress.resize(colon);
		}
		LockstepSession::StartJoining(lockstepHostAddress, port, lockstepPlayers, InputReplay::GetScenarioArguments(argCount, argValue));
	}
	if (LockstepSession::IsActive() && lockstepFuzzInputSeed) {
		LockstepSession::SetFuzzInputSeed(*lockstepFuzzInputSeed);
	}

	if (!replayToRecord.empty() && !replayToPlay.empty()) {
		RTEError::ShowMessageBox("Can't record a replay and play one back at the same time!");
		std::exit(EXIT_FAILURE);
	}
	if (!replayToRecord.empty()) {
		InputReplay::StartRecording(replayToRecord, InputReplay::GetScenarioArguments(argCount, argValue));
		if (fuzzInputSeed) {
			InputReplay::SetFuzzInputSeed(*fuzzInputSeed);
		}
	} else if (!replayToPlay.empty()) {
		InputReplay::StartPlaying(replayToPlay, InputReplay::GetScenarioArguments(argCount, argValue));
	}
}

/// <summary>
/// Command-line argument handling.
/// </summary>
/// <param name="argCount">Argument count.</param>
/// <param name="argValue">Argument values.</param>
void HandleMainArgs(int argCount, char** argValue) {
	// Discard the first argument because it's always the executable path/name
	argCount--;
	argValue++;
	if (argCount == 0) {
		return;
	}
	bool launchModeSet = false;
	bool singleModuleSet = false;
	// A lockstep game's host's setup, as the lockstep multiplayer menu restarts this program to join it with, which goes for this run only.
	std::optional<std::vector<std::string>> lockstepMods;
	std::optional<std::vector<std::string>> lockstepGlobalScripts;
	auto failLockstepSetup = [](const std::string& problem) {
		std::string error = "Couldn't set the game up the way the lockstep game's host has it: " + problem;
		if (System::IsInHeadlessMode()) {
			std::cerr << error << std::endl;
		} else {
			RTEError::ShowMessageBox(error);
		}
		std::exit(EXIT_FAILURE);
	};
	auto splitNames = [&failLockstepSetup](const std::string& joined, bool mods) {
		std::vector<std::string> names;
		std::istringstream entries(joined);
		for (std::string name; std::getline(entries, name, ',');) {
			if (!LockstepSession::SimulationSetup::IsSafeName(name) || (mods && !name.ends_with(System::GetModulePackageExtension()))) {
				failLockstepSetup("\"" + name + "\" isn't a " + (mods ? "mod" : "global script") + ".");
			}
			names.push_back(name);
		}
		return names;
	};

	for (int i = 0; i < argCount;) {
		std::string currentArg = argValue[i];
		bool lastArg = i + 1 == argCount;

		if (!lastArg && currentArg == "-lockstep-sim-settings") {
			if (std::string problem = g_SettingsMan.ApplySimulationSettings(argValue[++i]); !problem.empty()) {
				failLockstepSetup(problem);
			}
		} else if (!lastArg && currentArg == "-lockstep-mods") {
			lockstepMods = splitNames(argValue[++i], true);
		} else if (!lastArg && currentArg == "-lockstep-global-scripts") {
			lockstepGlobalScripts = splitNames(argValue[++i], false);
		}

		if (currentArg == "-cout") {
			System::EnableLoggingToCLI();
		}

		if (currentArg == "-ext-validate") {
			System::EnableExternalModuleValidationMode();
		}

		if (!lastArg && !singleModuleSet && currentArg == "-module") {
			std::string moduleToLoad = argValue[++i];
			if (moduleToLoad.find(System::GetModulePackageExtension()) == moduleToLoad.length() - System::GetModulePackageExtension().length()) {
				g_PresetMan.SetSingleModuleToLoad(moduleToLoad);
				singleModuleSet = true;
			}
		}
		if (!lastArg && currentArg == "-sim-updates") {
			s_SimUpdatesToQuitAfter = std::atoll(argValue[++i]);
		}
		if (currentArg == "-quit-when-over") {
			s_QuitWhenActivityOver = true;
		}
		if (!launchModeSet) {
			if (!lastArg && currentArg == "-editor") {
				g_ActivityMan.SetEditorToLaunch(argValue[++i]);
				launchModeSet = true;
			} else if (!lastArg && currentArg == "-save") {
				g_ActivityMan.SetSaveGameToLaunch(argValue[++i]);
				launchModeSet = true;
			} else if (i + 3 < argCount && currentArg == "-activity") {
				g_ActivityMan.SetActivityToLaunch(argValue[i + 1], argValue[i + 2], argValue[i + 3]);
				i += 3;
				launchModeSet = true;
			}
		}
		++i;
	}
	if (lockstepMods || lockstepGlobalScripts) {
		g_SettingsMan.ApplyModsAndGlobalScripts(lockstepMods.value_or(std::vector<std::string>()), lockstepGlobalScripts.value_or(std::vector<std::string>()));
	}
	if (launchModeSet) {
		g_SettingsMan.SetSkipIntro(true);
	}
	if (LockstepSession::IsActive()) {
		g_ActivityMan.SetHumanPlayersToLaunchWith(LockstepSession::GetPlayerCount());
	}

}

/// <summary>
/// Handles the lockstep multiplayer arguments that need the game's data loaded: joining by just the host's address, which checks the host's game is one this game has, and showing an error from a lockstep game started from the menu.
/// </summary>
/// <param name="argCount">Argument count.</param>
/// <param name="argValue">Argument values.</param>
void HandleLockstepMenuArgs(int argCount, char** argValue) {
	// Discard the first argument because it's always the executable path/name
	argCount--;
	argValue++;
	// Joining by just the host's address: ask it what its game is started with, and restart the same way, keeping the other arguments, like for testing.
	// An error from a lockstep game started from the menu gets shown in the menu.
	for (int i = 0; i + 1 < argCount; i += 1 + GetArgumentValueCount(argValue[i])) {
		std::string currentArg = argValue[i];
		if (currentArg == "-lockstep-join-auto") {
			// The rendezvous server goes along with the arguments for joining by game code, if that's how the host is found.
			std::vector<std::string> otherArguments;
			std::string rendezvousServer;
			for (int j = 0; j < argCount; ++j) {
				if (j == i || j == i + 1) {
					continue;
				}
				if (j + 1 < argCount && std::string(argValue[j]) == "-lockstep-rendezvous") {
					rendezvousServer = argValue[++j];
					continue;
				}
				otherArguments.emplace_back(argValue[j]);
			}
			std::string error = "Couldn't join the lockstep game at " + std::string(argValue[i + 1]) + ": " + LockstepLobbyGUI::JoinByAddress(argValue[i + 1], rendezvousServer, otherArguments);
			if (System::IsInHeadlessMode()) {
				std::cerr << error << std::endl;
			} else {
				RTEError::ShowMessageBox(error);
			}
			std::exit(EXIT_FAILURE);
		} else if (currentArg == "-lockstep-error") {
			LockstepLobbyGUI::OpenMenuWindowWithMessage(argValue[i + 1]);
		}
	}
}

/// <summary>
/// Polls the SDL event queue and passes events to be handled by the relevant managers.
/// </summary>
void PollSDLEvents() {
	SDL_Event sdlEvent;
	while (SDL_PollEvent(&sdlEvent)) {
		switch (sdlEvent.type) {
			case SDL_EVENT_QUIT :
				System::SetQuit(true);
				return;
			case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
				System::SetQuit(true);
				return;
			case SDL_EVENT_KEY_UP :
			case SDL_EVENT_KEY_DOWN :
			case SDL_EVENT_TEXT_INPUT :
			case SDL_EVENT_MOUSE_MOTION :
			case SDL_EVENT_MOUSE_BUTTON_UP :
			case SDL_EVENT_MOUSE_BUTTON_DOWN :
			case SDL_EVENT_MOUSE_WHEEL :
			case SDL_EVENT_GAMEPAD_AXIS_MOTION :
			case SDL_EVENT_GAMEPAD_BUTTON_DOWN :
			case SDL_EVENT_GAMEPAD_BUTTON_UP :
			case SDL_EVENT_JOYSTICK_AXIS_MOTION :
			case SDL_EVENT_JOYSTICK_BUTTON_DOWN :
			case SDL_EVENT_JOYSTICK_BUTTON_UP :
			case SDL_EVENT_JOYSTICK_ADDED :
			case SDL_EVENT_JOYSTICK_REMOVED :
				g_UInputMan.HandleInputEvent(sdlEvent);
				break;
			default:
				break;
		}
		ImGui_ImplSDL3_ProcessEvent(&sdlEvent);
		if (sdlEvent.type >= SDL_EVENT_WINDOW_FIRST && sdlEvent.type <= SDL_EVENT_WINDOW_LAST) {
			g_WindowMan.QueueWindowEvent(sdlEvent);
		}
	}
}

/// <summary>
/// Game menus loop.
/// </summary>
void RunMenuLoop() {
	// There's no one to use the menus when headless, so ending up here means there's nothing left to do.
	if (System::IsInHeadlessMode()) {
		System::SetQuit();
		return;
	}

	g_MenuMan.SetIsInMenuScreen(true);
	g_UInputMan.DisableKeys(false);
	g_UInputMan.TrapMousePos(false);

	while (!System::IsSetToQuit()) {
		g_WindowMan.ClearBackbuffer();
		PollSDLEvents();
		// A lockstep game goes on while this machine's player is in the menus, so its input keeps coming in.
		LockstepSession::Update();

		g_WindowMan.Update();

		g_UInputMan.Update();
		g_TimerMan.Update();
		g_TimerMan.UpdateSim();
		g_AudioMan.Update();
		g_MusicMan.Update();

		if (g_WindowMan.ResolutionChanged()) {
			g_MenuMan.Reinitialize();
			g_ConsoleMan.Destroy();
			g_ConsoleMan.Initialize();
			g_LoadingScreen.CreateLoadingSplash();
			g_WindowMan.CompleteResolutionChange();
		}

		// The lockstep multiplayer window takes the input while it's open, rather than the menu under it.
		if (!LockstepLobbyGUI::IsMenuWindowOpen() && g_MenuMan.Update()) {
			g_UInputMan.EndFrame();
			break;
		}

		g_ConsoleMan.Update();

		g_UInputMan.EndFrame();
		g_WindowMan.GetScreenBuffer()->Begin();
		g_MenuMan.Draw();
		g_ConsoleMan.Draw(g_FrameMan.GetBackBuffer32());
		g_WindowMan.GetScreenBuffer()->End();
		LockstepLobbyGUI::UpdateMenuWindow();
		g_WindowMan.UploadFrame();
	}

	g_MenuMan.SetIsInMenuScreen(false);
}

/// <summary>
/// Game simulation loop.
/// </summary>
/// Prints a line of frame pacing stats to stderr once a second, when the CCCP_LOG_FRAMETIMES environment variable is set. For diagnosing frame rate problems.
/// @param updateTime How long the update part of this game loop iteration took, in microseconds.
/// @param drawTime How long the draw part of this game loop iteration took, in microseconds.
void LogFrameTimes(long long updateTime, long long drawTime) {
	static const bool logFrameTimes = std::getenv("CCCP_LOG_FRAMETIMES") != nullptr;
	if (!logFrameTimes) {
		return;
	}

	static long long windowStart = g_TimerMan.GetAbsoluteTime();
	static long long windowStartSimUpdate = g_TimerMan.GetSimUpdateCount();
	static int frames = 0;
	static long long updateTotal = 0;
	static long long drawTotal = 0;
	static long long worstFrame = 0;

	++frames;
	updateTotal += updateTime;
	drawTotal += drawTime;
	worstFrame = std::max(worstFrame, updateTime + drawTime);

	long long now = g_TimerMan.GetAbsoluteTime();
	if (now - windowStart >= 1000000) {
		std::fprintf(stderr, "FRAMETIMES fps=%d sim_ups=%lld avg_update_ms=%.2f avg_draw_ms=%.2f worst_frame_ms=%.2f actors=%ld particles=%ld\n",
		             frames, g_TimerMan.GetSimUpdateCount() - windowStartSimUpdate,
		             updateTotal / 1000.0 / frames, drawTotal / 1000.0 / frames, worstFrame / 1000.0,
		             g_MovableMan.GetActorCount(), g_MovableMan.GetParticleCount());
		windowStart = now;
		windowStartSimUpdate = g_TimerMan.GetSimUpdateCount();
		frames = 0;
		updateTotal = 0;
		drawTotal = 0;
		worstFrame = 0;
	}
}

void RunGameLoop() {
	if (System::IsSetToQuit()) {
		return;
	}
	g_TimerMan.PauseSim(false);

	if (g_ActivityMan.ActivitySetToRestart()) {
		g_LoadingScreen.DrawLoadingSplash();
		g_WindowMan.UploadFrame();
		if (!g_ActivityMan.RestartActivity()) {
			// This doesn't work.
			// Somewhat related to https://github.com/cortex-command-community/Cortex-Command-Community-Project-Source/issues/472
			// Deal with later.
			// g_MenuMan.GetTitleScreen()->SetTitleTransitionState(TitleScreen::TitleTransition::ScrollingFadeIn);
		}
	}

	long long updateStartTime = 0;
	long long updateTotalTime = 0;
	long long updateEndAndDrawStartTime = 0;
	long long drawStartTime = 0;
	long long drawTotalTime = 0;

	while (!System::IsSetToQuit()) {
		bool serverUpdated = false;
		updateStartTime = g_TimerMan.GetAbsoluteTime();

		LockstepSession::Update();

		PollSDLEvents();
		g_WindowMan.Update();
		// Nothing gets drawn to the backbuffer when headless, so there's nothing to clear from it either.
		if (!System::IsInHeadlessMode()) {
			g_WindowMan.ClearBackbuffer();
		}

		// While catching up with a lockstep game, the simulation runs as fast as it can, and only gets drawn now and then.
		const bool catchingUp = LockstepSession::IsCatchingUp();
		g_TimerMan.SetFastForward(catchingUp);
		g_TimerMan.Update();

		// Simulation update, as many times as the fixed update step allows in the span since last frame draw.
		int simUpdatesThisFrame = 0;
		while (g_TimerMan.TimeForSimUpdate()) {
			ZoneScopedN("Simulation Update");

			// In a lockstep game, the simulation can only go on once everyone's input for the next sim update is here. It may have come in since the frame started, so the network gets checked again first.
			if (!LockstepSession::ReadyForNextSimUpdate()) {
				LockstepSession::Update();
				if (!LockstepSession::ReadyForNextSimUpdate()) {
					// Not the simulation falling behind, so not to be made up for after, or the machine would stay ahead of the others, always waiting on them, and stutter.
					g_TimerMan.DropSimBacklog();
					break;
				}
			}

			serverUpdated = false;

			g_PerformanceMan.NewPerformanceSample();
			g_PerformanceMan.UpdateMSPSU();
			g_TimerMan.UpdateSim();

			g_PerformanceMan.StartPerformanceMeasurement(PerformanceMan::SimTotal);

			g_LuaMan.Update();

			g_UInputMan.Update();
			// After the input devices are updated, and before anything in the sim reads them.
			InputReplay::BeginSimUpdate();
			LockstepSession::BeginSimUpdate();

			g_FrameMan.Update();

			g_MovableMan.CompleteQueuedMOIDDrawings();
			g_MovableMan.CompleteActorsSeeing();

			g_ConsoleMan.Update();
			g_ActivityMan.Update();

			if (g_SceneMan.GetScene()) {
				g_SceneMan.GetScene()->Update();
			}

			g_LuaMan.ClearScriptTimings();
			g_MovableMan.Update();
			g_PerformanceMan.UpdateSortedScriptTimings(g_LuaMan.GetScriptTimings());

			g_AudioMan.Update();
			g_MusicMan.Update();

			g_ActivityMan.LateUpdateGlobalScripts();

			// This is to support hot reloading entities in SceneEditorGUI. It's a bit hacky to put it in Main like this, but PresetMan has no update in which to clear the value, and I didn't want to set up a listener for the job.
			// It's in this spot to allow it to be set by UInputMan update and ConsoleMan update, and read from ActivityMan update.
			g_PresetMan.ClearReloadEntityPresetCalledThisUpdate();

			g_PerformanceMan.StopPerformanceMeasurement(PerformanceMan::SimTotal);
			InputReplay::EndSimUpdate();
			LockstepSession::EndSimUpdate();
			simUpdatesThisFrame++;
			g_UInputMan.EndFrame();

			if (s_SimUpdatesToQuitAfter >= 0 && g_TimerMan.GetSimUpdateCount() >= s_SimUpdatesToQuitAfter) {
				System::SetQuit();
				break;
			}
			if (s_QuitWhenActivityOver && g_ActivityMan.GetActivity() && g_ActivityMan.GetActivity()->IsOver()) {
				System::SetQuit();
				break;
			}

			if (!g_ActivityMan.IsInActivity()) {
				g_TimerMan.PauseSim(true);

				if (!g_ActivityMan.ActivitySetToRestart()) {
					LockstepSession::OnLocalPause();
					g_MenuMan.HandleTransitionIntoMenuLoop();
					RunMenuLoop();
				}
			}
			if (g_ActivityMan.ActivitySetToRestart()) {
				g_LoadingScreen.DrawLoadingSplash();
				g_WindowMan.UploadFrame();
				if (!g_ActivityMan.RestartActivity()) {
					break;
				}
			}
			if (g_ActivityMan.ActivitySetToResume()) {
				g_ActivityMan.ResumeActivity();
				LockstepSession::OnLocalResume();
				g_PerformanceMan.ResetSimUpdateTimer();
				updateStartTime = g_TimerMan.GetAbsoluteTime();
			}
		}

		LockstepSession::EndFrame(simUpdatesThisFrame);
		updateEndAndDrawStartTime = g_TimerMan.GetAbsoluteTime();
		updateTotalTime = updateEndAndDrawStartTime - updateStartTime;
		drawStartTime = updateEndAndDrawStartTime;

		static int updatesSinceDrawnWhileCatchingUp = 0;
		if (!System::IsInHeadlessMode() && (!catchingUp || ++updatesSinceDrawnWhileCatchingUp >= 30)) {
			updatesSinceDrawnWhileCatchingUp = 0;
			g_FrameMan.Draw();
			g_WindowMan.DrawPostProcessBuffer();
			LockstepLobbyGUI::UpdateGameWindow();
			g_WindowMan.UploadFrame();
		}

		drawTotalTime = g_TimerMan.GetAbsoluteTime() - drawStartTime;
		g_PerformanceMan.UpdateMSPF(updateTotalTime, drawTotalTime);
		LogFrameTimes(updateTotalTime, drawTotalTime);
	}
}

/// <summary>
/// Self-invoking lambda that installs exception handlers before Main is executed.
/// </summary>
static const bool RTESetExceptionHandlers = []() {
	RTEError::SetExceptionHandlers();
	return true;
}();

/// <summary>
/// Implementation of the main function.
/// </summary>
int main(int argc, char** argv) {
#if defined(_WIN32) && defined(_M_X64)
	// The C runtime's math functions, like sin and pow, take a different path on processors with FMA3 instructions than on ones without, which can round differently.
	// A lockstep game has to play out the same on every machine, whatever its processor, so they all take the same path.
	_set_FMA3_enable(0);
#endif
	install_allegro(SYSTEM_NONE, &errno, std::atexit);
	loadpng_init();

	SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD );

	SDL_SetHint(SDL_HINT_MOUSE_AUTO_CAPTURE, "0");
	SDL_SetHint("SDL_ALLOW_TOPMOST", "0");
	SDL_HideCursor();

	if (std::filesystem::exists("Base.rte/gamecontrollerdb.txt")) {
		SDL_AddGamepadMappingsFromFile("Base.rte/gamecontrollerdb.txt");
	}

#ifdef WIN32
	// Stops framespiking from our child threads being sat on for too long
	// TODO: use a better thread system that'll do what we want ASAP instead of letting the OS schedule all over us
	// Disabled for now because windows is great and this means when the game lags out it freezes the entire computer. Which we wouldn't expect with anything but REALTIME priority.
	// Because apparently high priority class is preferred over "processing mouse input"?!
	// SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
#endif // WIN32

	// argv[0] actually unreliable for exe path and name, because of course, why would it be, why would anything be simple and make sense.
	// Just use it anyway until some dumb edge case pops up and it becomes a problem.
	System::Initialize(argv[0]);

	LockstepSession::SetRelaunchCommand(argc, argv);
	HandleEarlyMainArgs(argc, argv);

	// This comes after the early arguments because the seed can be set by them, and before the managers because the Lua states get their seeds from it.
	SeedRNG();

	InitializeManagers();

	HandleMainArgs(argc, argv);

	g_PresetMan.LoadAllDataModules();
	HandleLockstepMenuArgs(argc, argv);

	if (!System::IsInExternalModuleValidationMode()) {
		// Load the different input device icons. This can't be done during UInputMan::Create() because the icon presets don't exist so we need to do this after modules are loaded.
		g_UInputMan.LoadDeviceIcons();

		if (g_ConsoleMan.LoadWarningsExist()) {
			g_ConsoleMan.PrintString("WARNING: Encountered non-fatal errors during module loading!\nSee \"LogLoadingWarning.txt\" for information.");
			g_ConsoleMan.SaveLoadWarningLog("LogLoadingWarning.txt");
			// Open the console so the user is aware there are loading warnings.
			g_ConsoleMan.SetEnabled(true);
		} else {
			// Delete an existing log if there are no warnings so there's less junk in the root folder.
			if (std::filesystem::exists(System::GetWorkingDirectory() + "LogLoadingWarning.txt")) {
				std::remove("LogLoadingWarning.txt");
			}
		}

		if (!g_ActivityMan.Initialize()) {
			RunMenuLoop();
		}

		RunGameLoop();
	}

	g_ThreadMan.GetPriorityThreadPool().wait_for_tasks();
	g_ThreadMan.GetBackgroundThreadPool().wait_for_tasks();

	InputReplay::Stop();
	LockstepSession::Stop();
	DeterminismChecker::Stop();

	DestroyManagers();

	allegro_exit();
	SDL_Quit();

	return (DeterminismChecker::HasDiverged() || InputReplay::HasFailed() || LockstepSession::HasFailed()) ? EXIT_FAILURE : EXIT_SUCCESS;
}

#ifdef _WIN32
int APIENTRY WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) { return main(__argc, __argv); }
#endif
