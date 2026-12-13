#include "SettingsMan.h"
#include <sstream>
#include <set>
#include <map>
#include <array>
#include <cstdlib>
#include <cmath>
#include "ConsoleMan.h"
#include "CameraMan.h"
#include "MovableMan.h"
#include "WindowMan.h"
#include "FrameMan.h"
#include "PostProcessMan.h"
#include "AudioMan.h"
#include "PerformanceMan.h"
#include "UInputMan.h"
#include "System.h"
#include "DeterminismChecker.h"
#include "SimDeterminism.h"

using namespace RTE;

const std::string SettingsMan::c_ClassName = "SettingsMan";

void SettingsMan::Clear() {
	m_SettingsPath = System::GetUserdataDirectory() + "Settings.ini";
	m_SettingsNeedOverwrite = false;

	m_FlashOnBrainDamage = true;
	m_BlipOnRevealUnseen = false;
	m_UnheldItemsHUDDisplayRange = 25 * c_PPM;
	m_AlwaysDisplayUnheldItemsInStrategicMode = true;
	m_SubPieMenuHoverOpenDelay = 1000;
	m_EndlessMetaGameMode = false;
	m_EnableCrabBombs = false;
	m_CrabBombThreshold = 42;
	m_ShowEnemyHUD = true;
	m_EnableSmartBuyMenuNavigation = true;
	m_AutomaticGoldDeposit = true;

	m_NetworkServerAddress = "127.0.0.1:8000";
	m_PlayerNetworkName = "Dummy";
	m_NATServiceAddress = "127.0.0.1:61111";
	m_NATServerName = "DefaultServerName";
	m_NATServerPassword = "DefaultServerPassword";
	m_UseExperimentalMultiplayerSpeedBoosts = true;

	m_AllowSavingToBase = false;
	m_ShowForeignItems = true;
	m_ShowMetaScenes = false;

	m_DisableLuaJIT = false;
	m_EnableLuaDebugging = false;
	m_RecommendedMOIDCount = 512;
	m_SceneBackgroundAutoScaleMode = 1;
	m_DisableFactionBuyMenuThemes = false;
	m_DisableFactionBuyMenuThemeCursors = false;
	m_PathFinderGridNodeSize = SCENEGRIDSIZE;
	m_AIUpdateInterval = 2;
	m_NumberOfLuaStatesOverride = -1;
	m_ForceImmediatePathingRequestCompletion = false;

	m_SkipIntro = false;
	m_ShowToolTips = true;
	m_DisableLoadingScreenProgressReport = true;
	m_LoadingScreenProgressReportPrecision = 100;
	m_MenuTransitionDurationMultiplier = 1.0F;

	m_DrawAtomGroupVisualizations = false;
	m_DrawHandAndFootGroupVisualizations = false;
	m_DrawLimbPathVisualizations = false;
	m_PrintDebugInfo = false;
	m_MeasureModuleLoadTime = false;

	m_DisabledMods.clear();
	m_EnabledGlobalScripts.clear();
}

int SettingsMan::Initialize() {
	if (const char* settingsTempPath = std::getenv("CCCP_SETTINGSPATH")) {
		m_SettingsPath = std::string(settingsTempPath);
	}

	Reader settingsReader(m_SettingsPath, false, nullptr, true, true);

	if (!settingsReader.ReaderOK()) {
		Writer settingsWriter(m_SettingsPath);
		RTEAssert(settingsWriter.WriterOK(), "After failing to open the " + m_SettingsPath + ", could not then even create a new one to save settings to!\nAre you trying to run the game from a read-only disk?\nYou need to install the game to a writable area before running it!");

		// Settings file doesn't need to be populated with anything right now besides this manager's ClassName for serialization. It will be overwritten with the full list of settings with default values from all the managers before modules start loading.
		settingsWriter.ObjectStart(GetClassName());
		settingsWriter.EndWrite();

		m_SettingsNeedOverwrite = true;

		Reader newSettingsReader(m_SettingsPath, false, nullptr, false, true);
		return Serializable::Create(newSettingsReader);
	}

	int failureCode = Serializable::Create(settingsReader);

	if (GetAnyExperimentalSettingsEnabled()) {
		// Show a message box to annoy people as much as possible while they're using experimental settings, so they can't leave it on accidentally
		RTEError::ShowMessageBox("Experimental settings are enabled!\nThis may break mods, crash the game, corrupt saves or worse.\nUse at your own risk.");
	}

	return failureCode;
}

void SettingsMan::UpdateSettingsFile() const {
	// What was applied for a lockstep game isn't saved, but what the settings were before.
	SettingsMan& settings = const_cast<SettingsMan&>(*this);
	std::string simulationSettingsInUse;
	std::unordered_map<std::string, bool> disabledModsInUse = m_DisabledMods;
	std::unordered_map<std::string, bool> enabledGlobalScriptsInUse = m_EnabledGlobalScripts;
	if (!m_SimulationSettingsBeforeLockstep.empty()) {
		simulationSettingsInUse = GetSimulationSettings();
		settings.ReadSimulationSettings(m_SimulationSettingsBeforeLockstep, false);
	}
	if (m_DisabledModsBeforeLockstep) {
		settings.m_DisabledMods = *m_DisabledModsBeforeLockstep;
	}
	if (m_EnabledGlobalScriptsBeforeLockstep) {
		settings.m_EnabledGlobalScripts = *m_EnabledGlobalScriptsBeforeLockstep;
	}

	Writer settingsWriter(m_SettingsPath);
	g_SettingsMan.Save(settingsWriter);

	if (!simulationSettingsInUse.empty()) {
		settings.ReadSimulationSettings(simulationSettingsInUse, false);
	}
	settings.m_DisabledMods = disabledModsInUse;
	settings.m_EnabledGlobalScripts = enabledGlobalScriptsInUse;
}

namespace {
	/// A setting that changes how the simulation plays out, which every machine in a lockstep game has to have the same, and the values it can take from a lockstep game's host. Ones that only change what's shown or heard, or how input is read, aren't these.
	struct SimulationSetting {
		std::string_view Name;
		double Minimum;
		double Maximum;
		bool WholeNumber;
	};
	const std::array<SimulationSetting, 16> c_SimulationSettings = {{
	    {"DeltaTime", 0.001, 0.1, false},
	    {"MaxUnheldItems", 0, 10000, true},
	    {"EnableParticleSettling", 0, 1, true},
	    {"EnableMOSubtraction", 0, 1, true},
	    {"ScrapCompactingHeight", 0, 1000, true},
	    {"PathFinderGridNodeSize", 4, 128, true},
	    {"AIUpdateInterval", 1, 60, true},
	    {"RecommendedMOIDCount", 64, 65535, true},
	    {"EnableCrabBombs", 0, 1, true},
	    {"CrabBombThreshold", 0, 10000, true},
	    {"AutomaticGoldDeposit", 0, 1, true},
	    {"EndlessMode", 0, 1, true},
	    {"ShowForeignItems", 0, 1, true},
	    {"SmartBuyMenuNavigation", 0, 1, true},
	    {"SubPieMenuHoverOpenDelay", 0, 10000, true},
	    {"DisableLuaJIT", 0, 1, true},
	}};
} // namespace

std::string SettingsMan::GetSimulationSettings() const {
	// The settings as they'd be saved, which is how they're read back too.
	auto stream = std::make_unique<std::ostringstream>();
	std::ostringstream* text = stream.get();
	Writer writer(std::move(stream));
	Save(writer);
	std::map<std::string, std::string, std::less<>> values;
	std::istringstream lines(text->str());
	for (std::string line; std::getline(lines, line);) {
		size_t equals = line.find('=');
		if (equals == std::string::npos) {
			continue;
		}
		auto trim = [](std::string value) {
			value.erase(0, value.find_first_not_of(" \t\r"));
			value.erase(value.find_last_not_of(" \t\r") + 1);
			return value;
		};
		values[trim(line.substr(0, equals))] = trim(line.substr(equals + 1));
	}
	std::string settings;
	for (const SimulationSetting& setting: c_SimulationSettings) {
		if (auto value = values.find(setting.Name); value != values.end()) {
			settings += (settings.empty() ? "" : ";") + std::string(setting.Name) + "=" + value->second;
		}
	}
	return settings;
}

std::string SettingsMan::ReadSimulationSettings(const std::string& simulationSettings, bool fromHost) {
	std::string settingsText = "SettingsMan\n";
	std::istringstream entries(simulationSettings);
	for (std::string entry; std::getline(entries, entry, ';');) {
		size_t equals = entry.find('=');
		if (equals == std::string::npos) {
			return "\"" + entry + "\" isn't a setting.";
		}
		std::string name = entry.substr(0, equals);
		std::string value = entry.substr(equals + 1);
		const SimulationSetting* setting = nullptr;
		for (const SimulationSetting& simulationSetting: c_SimulationSettings) {
			if (simulationSetting.Name == name) {
				setting = &simulationSetting;
			}
		}
		if (!setting) {
			return "\"" + name + "\" isn't a setting that changes how the simulation plays out.";
		}
		// Only a number in the range the setting works with, so nothing else can be slipped in, and nothing that would break the game, like a time step of 0.
		char* parsedEnd = nullptr;
		double number = value.size() <= 24 ? std::strtod(value.c_str(), &parsedEnd) : std::nan("");
		bool inRange = !fromHost || (number >= setting->Minimum && number <= setting->Maximum && (!setting->WholeNumber || number == std::floor(number)));
		if (value.empty() || parsedEnd != value.c_str() + value.size() || !std::isfinite(number) || !inRange) {
			return "\"" + value + "\" isn't a value " + name + " can have.";
		}
		std::ostringstream normalizedValue;
		normalizedValue.precision(9);
		normalizedValue << number;
		settingsText += "\t" + name + " = " + normalizedValue.str() + "\n";
	}
	Reader reader(std::make_unique<std::istringstream>(settingsText), "the lockstep game's simulation settings");
	Serializable::Create(reader, true, false);
	return "";
}

std::string SettingsMan::ApplySimulationSettings(const std::string& simulationSettings) {
	std::string settingsBefore = GetSimulationSettings();
	if (std::string problem = ReadSimulationSettings(simulationSettings, true); !problem.empty()) {
		ReadSimulationSettings(settingsBefore, false);
		return problem;
	}
	if (m_SimulationSettingsBeforeLockstep.empty()) {
		m_SimulationSettingsBeforeLockstep = settingsBefore;
	}
	return "";
}

void SettingsMan::ApplyModsAndGlobalScripts(const std::vector<std::string>& enabledMods, const std::vector<std::string>& enabledGlobalScripts) {
	if (!m_DisabledModsBeforeLockstep) {
		m_DisabledModsBeforeLockstep = m_DisabledMods;
	}
	if (!m_EnabledGlobalScriptsBeforeLockstep) {
		m_EnabledGlobalScriptsBeforeLockstep = m_EnabledGlobalScripts;
	}
	// The mods and global scripts this machine has that the host doesn't are turned off, for this run only. Ones it has turned off stay off, as only the player gets to turn on what runs on their machine,
	// so a host that has those can't be joined, which the lockstep multiplayer menu says before getting this far.
	m_LockstepEnabledMods = std::set<std::string>(enabledMods.begin(), enabledMods.end());
	m_LockstepModsSet = true;
	std::set<std::string> hostGlobalScripts(enabledGlobalScripts.begin(), enabledGlobalScripts.end());
	for (auto& [globalScript, enabled]: m_EnabledGlobalScripts) {
		enabled = enabled && hostGlobalScripts.contains(globalScript);
	}
}

bool SettingsMan::GetForceImmediatePathingRequestCompletion() const {
	// Otherwise pathing requests complete after however many sim updates their threads happen to take.
	return m_ForceImmediatePathingRequestCompletion || SimulationMustBeDeterministic();
}

int SettingsMan::GetNumberOfLuaStatesOverride() const {
	// Which Lua state a script runs on decides which random numbers it gets, so the number of them can't depend on how many CPU cores there are.
	constexpr int luaStatesWhenCheckingDeterminism = 4;
	if (m_NumberOfLuaStatesOverride == -1 && SimulationMustBeDeterministic()) {
		return luaStatesWhenCheckingDeterminism;
	}
	return m_NumberOfLuaStatesOverride;
}

int SettingsMan::ReadProperty(const std::string_view& propName, Reader& reader) {
	StartPropertyList(return Serializable::ReadProperty(propName, reader));

	MatchProperty("PaletteFile", { reader >> g_FrameMan.m_PaletteFile; });
	MatchProperty("ResolutionX", { reader >> g_WindowMan.m_ResX; });
	MatchProperty("ResolutionY", { reader >> g_WindowMan.m_ResY; });
	MatchProperty("ResolutionMultiplier", { reader >> g_WindowMan.m_ResMultiplier; });
	MatchProperty("InterfaceScale", { reader >> g_WindowMan.m_UIScale; });
	MatchProperty("EnableVSync", { reader >> g_WindowMan.m_EnableVSync; });
	MatchProperty("Fullscreen", { reader >> g_WindowMan.m_Fullscreen; });
	MatchProperty("UseMultiDisplays", { reader >> g_WindowMan.m_UseMultiDisplays; });
	MatchProperty("LaunchMinimised", { reader >> g_WindowMan.m_LaunchMinimised; });
	MatchProperty("TwoPlayerSplitscreenVertSplit", { reader >> g_FrameMan.m_TwoPlayerVSplit; });
	MatchProperty("MasterVolume", { g_AudioMan.SetMasterVolume(std::stof(reader.ReadPropValue()) / 100.0F); });
	MatchProperty("MuteMaster", { reader >> g_AudioMan.m_MuteMaster; });
	MatchProperty("MusicVolume", { g_AudioMan.SetMusicVolume(std::stof(reader.ReadPropValue()) / 100.0F); });
	MatchProperty("MuteMusic", { reader >> g_AudioMan.m_MuteMusic; });
	MatchProperty("SoundVolume", { g_AudioMan.SetSoundsVolume(std::stof(reader.ReadPropValue()) / 100.0F); });
	MatchProperty("MuteSounds", { reader >> g_AudioMan.m_MuteSounds; });
	MatchProperty("MuteAudioOnFocusLoss", { reader >> g_AudioMan.m_MuteAudioOnFocusLoss; });
	MatchProperty("SoundPanningEffectStrength", {
		reader >> g_AudioMan.m_SoundPanningEffectStrength;

		//////////////////////////////////////////////////
		// TODO These need to be removed when our soundscape is sorted out. They're only here temporarily to allow for easier tweaking by pawnis.
	});
	MatchProperty("ListenerZOffset", { reader >> g_AudioMan.m_ListenerZOffset; });
	MatchProperty("MinimumDistanceForPanning", {
		reader >> g_AudioMan.m_MinimumDistanceForPanning;
		//////////////////////////////////////////////////
	});
	MatchProperty("ShowForeignItems", { reader >> m_ShowForeignItems; });
	MatchProperty("FlashOnBrainDamage", { reader >> m_FlashOnBrainDamage; });
	MatchProperty("BlipOnRevealUnseen", { reader >> m_BlipOnRevealUnseen; });
	MatchProperty("MaxUnheldItems", { reader >> g_MovableMan.m_MaxDroppedItems; });
	MatchProperty("UnheldItemsHUDDisplayRange", { SetUnheldItemsHUDDisplayRange(std::stof(reader.ReadPropValue())); });
	MatchProperty("AlwaysDisplayUnheldItemsInStrategicMode", { reader >> m_AlwaysDisplayUnheldItemsInStrategicMode; });
	MatchProperty("SubPieMenuHoverOpenDelay", { reader >> m_SubPieMenuHoverOpenDelay; });
	MatchProperty("EndlessMode", { reader >> m_EndlessMetaGameMode; });
	MatchProperty("EnableCrabBombs", { reader >> m_EnableCrabBombs; });
	MatchProperty("CrabBombThreshold", { reader >> m_CrabBombThreshold; });
	MatchProperty("ShowEnemyHUD", { reader >> m_ShowEnemyHUD; });
	MatchProperty("SmartBuyMenuNavigation", { reader >> m_EnableSmartBuyMenuNavigation; });
	MatchProperty("ScrapCompactingHeight", { reader >> g_SceneMan.m_ScrapCompactingHeight; });
	MatchProperty("AutomaticGoldDeposit", { reader >> m_AutomaticGoldDeposit; });
	MatchProperty("ScreenShakeStrength", { reader >> g_CameraMan.m_ScreenShakeStrength; });
	MatchProperty("ScreenShakeDecay", { reader >> g_CameraMan.m_ScreenShakeDecay; });
	MatchProperty("MaxScreenShakeTime", { reader >> g_CameraMan.m_MaxScreenShakeTime; });
	MatchProperty("DefaultShakePerUnitOfGibEnergy", { reader >> g_CameraMan.m_DefaultShakePerUnitOfGibEnergy; });
	MatchProperty("DefaultShakePerUnitOfRecoilEnergy", { reader >> g_CameraMan.m_DefaultShakePerUnitOfRecoilEnergy; });
	MatchProperty("DefaultShakeFromRecoilMaximum", { reader >> g_CameraMan.m_DefaultShakeFromRecoilMaximum; });
	MatchProperty("LaunchIntoActivity", { reader >> g_ActivityMan.m_LaunchIntoActivity; });
	MatchProperty("DefaultActivityType", {
		reader >> g_ActivityMan.m_DefaultActivityType;
		// The tutorial was its own Activity type before it became a GAScripted.
		if (g_ActivityMan.m_DefaultActivityType == "GATutorial") {
			g_ActivityMan.m_DefaultActivityType = "GAScripted";
		}
	});
	MatchProperty("DefaultActivityName", { reader >> g_ActivityMan.m_DefaultActivityName; });
	MatchProperty("DefaultSceneName", { reader >> g_SceneMan.m_DefaultSceneName; });
	MatchProperty("DisableLuaJIT", { reader >> m_DisableLuaJIT; });
	MatchProperty("EnableLuaDebugging", { reader >> m_EnableLuaDebugging; });
	MatchProperty("DisableCrashDialogs", { reader >> RTEError::s_DisableCrashDialogs; });
	MatchProperty("RecommendedMOIDCount", { reader >> m_RecommendedMOIDCount; });
	MatchProperty("SceneBackgroundAutoScaleMode", { SetSceneBackgroundAutoScaleMode(std::stoi(reader.ReadPropValue())); });
	MatchProperty("DisableFactionBuyMenuThemes", { reader >> m_DisableFactionBuyMenuThemes; });
	MatchProperty("DisableFactionBuyMenuThemeCursors", { reader >> m_DisableFactionBuyMenuThemeCursors; });
	MatchProperty("PathFinderGridNodeSize", { reader >> m_PathFinderGridNodeSize; });
	MatchProperty("AIUpdateInterval", { reader >> m_AIUpdateInterval; });
	MatchProperty("NumberOfLuaStatesOverride", { reader >> m_NumberOfLuaStatesOverride; });
	MatchProperty("ForceImmediatePathingRequestCompletion", { reader >> m_ForceImmediatePathingRequestCompletion; });
	MatchProperty("EnableParticleSettling", { reader >> g_MovableMan.m_SettlingEnabled; });
	MatchProperty("EnableMOSubtraction", { reader >> g_MovableMan.m_MOSubtractionEnabled; });
	MatchProperty("DeltaTime", { g_TimerMan.SetDeltaTimeSecs(std::stof(reader.ReadPropValue())); });
	MatchProperty("AllowSavingToBase", { reader >> m_AllowSavingToBase; });
	MatchProperty("ShowMetaScenes", { reader >> m_ShowMetaScenes; });
	MatchProperty("SkipIntro", { reader >> m_SkipIntro; });
	MatchProperty("ShowToolTips", { reader >> m_ShowToolTips; });
	MatchProperty("CaseSensitiveFilePaths", { System::EnableFilePathCaseSensitivity(std::stoi(reader.ReadPropValue())); });
	MatchProperty("DisableLoadingScreenProgressReport", { reader >> m_DisableLoadingScreenProgressReport; });
	MatchProperty("LoadingScreenProgressReportPrecision", { reader >> m_LoadingScreenProgressReportPrecision; });
	MatchProperty("ConsoleScreenRatio", { g_ConsoleMan.SetConsoleScreenSize(std::stof(reader.ReadPropValue())); });
	MatchProperty("ConsoleUseMonospaceFont", { reader >> g_ConsoleMan.m_ConsoleUseMonospaceFont; });
	MatchProperty("AdvancedPerformanceStats", { reader >> g_PerformanceMan.m_AdvancedPerfStats; });
	MatchProperty("MenuTransitionDurationMultiplier", { SetMenuTransitionDurationMultiplier(std::stof(reader.ReadPropValue())); });
	MatchProperty("DrawAtomGroupVisualizations", { reader >> m_DrawAtomGroupVisualizations; });
	MatchProperty("DrawHandAndFootGroupVisualizations", { reader >> m_DrawHandAndFootGroupVisualizations; });
	MatchProperty("DrawLimbPathVisualizations", { reader >> m_DrawLimbPathVisualizations; });
	MatchProperty("DrawRaycastVisualizations", { reader >> g_SceneMan.m_DrawRayCastVisualizations; });
	MatchProperty("DrawPixelCheckVisualizations", { reader >> g_SceneMan.m_DrawPixelCheckVisualizations; });
	MatchProperty("PrintDebugInfo", { reader >> m_PrintDebugInfo; });
	MatchProperty("MeasureModuleLoadTime", { reader >> m_MeasureModuleLoadTime; });
	MatchProperty("VisibleAssemblyGroup", { m_VisibleAssemblyGroupsList.push_back(reader.ReadPropValue()); });
	MatchProperty("DisableMod", { m_DisabledMods.try_emplace(reader.ReadPropValue(), true); });
	MatchProperty("EnableGlobalScript", { m_EnabledGlobalScripts.try_emplace(reader.ReadPropValue(), true); });
	MatchProperty("ForceDisableMultimouse", { reader >> g_UInputMan.m_ForceDisableMultiMouseKeyboard; });
	MatchProperty("MouseSensitivity", { reader >> g_UInputMan.m_MouseSensitivity; });
	MatchForwards("Player1Scheme") MatchForwards("Player2Scheme") MatchForwards("Player3Scheme") MatchProperty("Player4Scheme", {
		for (int player = Players::PlayerOne; player < Players::MaxPlayerCount; player++) {
			std::string playerNum = std::to_string(player + 1);
			if (propName == "Player" + playerNum + "Scheme") {
				g_UInputMan.m_ControlScheme[player].Reset();
				reader >> g_UInputMan.m_ControlScheme[player];
				break;
			}
		}
	});

	EndPropertyList;
}

int SettingsMan::Save(Writer& writer) const {
	Serializable::Save(writer);

	writer.NewDivider(false);
	writer.NewLineString("// Display Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("PaletteFile", g_FrameMan.m_PaletteFile);
	writer.NewPropertyWithValue("ResolutionX", g_WindowMan.m_ResX);
	writer.NewPropertyWithValue("ResolutionY", g_WindowMan.m_ResY);
	writer.NewPropertyWithValue("ResolutionMultiplier", g_WindowMan.m_ResMultiplier);
	writer.NewPropertyWithValue("InterfaceScale", g_WindowMan.m_UIScale);
	writer.NewPropertyWithValue("Fullscreen", g_WindowMan.m_Fullscreen);
	writer.NewPropertyWithValue("EnableVSync", g_WindowMan.m_EnableVSync);
	writer.NewPropertyWithValue("UseMultiDisplays", g_WindowMan.m_UseMultiDisplays);
	writer.NewPropertyWithValue("LaunchMinimised", g_WindowMan.m_LaunchMinimised);
	writer.NewPropertyWithValue("TwoPlayerSplitscreenVertSplit", g_FrameMan.m_TwoPlayerVSplit);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Audio Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("MasterVolume", g_AudioMan.m_MasterVolume * 100);
	writer.NewPropertyWithValue("MuteMaster", g_AudioMan.m_MuteMaster);
	writer.NewPropertyWithValue("MusicVolume", g_AudioMan.m_MusicVolume * 100);
	writer.NewPropertyWithValue("MuteMusic", g_AudioMan.m_MuteMusic);
	writer.NewPropertyWithValue("SoundVolume", g_AudioMan.m_SoundsVolume * 100);
	writer.NewPropertyWithValue("MuteSounds", g_AudioMan.m_MuteSounds);
	writer.NewPropertyWithValue("MuteAudioOnFocusLoss", g_AudioMan.m_MuteAudioOnFocusLoss);
	writer.NewPropertyWithValue("SoundPanningEffectStrength", g_AudioMan.m_SoundPanningEffectStrength);

	//////////////////////////////////////////////////
	// TODO These need to be removed when our soundscape is sorted out. They're only here temporarily to allow for easier tweaking.
	writer.NewPropertyWithValue("ListenerZOffset", g_AudioMan.m_ListenerZOffset);
	writer.NewPropertyWithValue("MinimumDistanceForPanning", g_AudioMan.m_MinimumDistanceForPanning);
	//////////////////////////////////////////////////

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Gameplay Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("ShowForeignItems", m_ShowForeignItems);
	writer.NewPropertyWithValue("FlashOnBrainDamage", m_FlashOnBrainDamage);
	writer.NewPropertyWithValue("BlipOnRevealUnseen", m_BlipOnRevealUnseen);
	writer.NewPropertyWithValue("MaxUnheldItems", g_MovableMan.m_MaxDroppedItems);
	writer.NewPropertyWithValue("UnheldItemsHUDDisplayRange", m_UnheldItemsHUDDisplayRange);
	writer.NewPropertyWithValue("AlwaysDisplayUnheldItemsInStrategicMode", m_AlwaysDisplayUnheldItemsInStrategicMode);
	writer.NewPropertyWithValue("SubPieMenuHoverOpenDelay", m_SubPieMenuHoverOpenDelay);
	writer.NewPropertyWithValue("EndlessMetaGameMode", m_EndlessMetaGameMode);
	writer.NewPropertyWithValue("EnableCrabBombs", m_EnableCrabBombs);
	writer.NewPropertyWithValue("CrabBombThreshold", m_CrabBombThreshold);
	writer.NewPropertyWithValue("ShowEnemyHUD", m_ShowEnemyHUD);
	writer.NewPropertyWithValue("SmartBuyMenuNavigation", m_EnableSmartBuyMenuNavigation);
	writer.NewPropertyWithValue("ScrapCompactingHeight", g_SceneMan.m_ScrapCompactingHeight);
	writer.NewPropertyWithValue("AutomaticGoldDeposit", m_AutomaticGoldDeposit);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Screen Shake Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("ScreenShakeStrength", g_CameraMan.m_ScreenShakeStrength);
	writer.NewPropertyWithValue("ScreenShakeDecay", g_CameraMan.m_ScreenShakeDecay);
	writer.NewPropertyWithValue("MaxScreenShakeTime", g_CameraMan.m_MaxScreenShakeTime);
	writer.NewPropertyWithValue("DefaultShakePerUnitOfGibEnergy", g_CameraMan.m_DefaultShakePerUnitOfGibEnergy);
	writer.NewPropertyWithValue("DefaultShakePerUnitOfRecoilEnergy", g_CameraMan.m_DefaultShakePerUnitOfRecoilEnergy);
	writer.NewPropertyWithValue("DefaultShakeFromRecoilMaximum", g_CameraMan.m_DefaultShakeFromRecoilMaximum);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Default Activity Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("LaunchIntoActivity", g_ActivityMan.m_LaunchIntoActivity);
	writer.NewPropertyWithValue("DefaultActivityType", g_ActivityMan.m_DefaultActivityType);
	writer.NewPropertyWithValue("DefaultActivityName", g_ActivityMan.m_DefaultActivityName);
	writer.NewPropertyWithValue("DefaultSceneName", g_SceneMan.m_DefaultSceneName);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Engine Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("DisableLuaJIT", m_DisableLuaJIT);
	writer.NewPropertyWithValue("EnableLuaDebugging", m_EnableLuaDebugging);
	writer.NewPropertyWithValue("DisableCrashDialogs", RTEError::s_DisableCrashDialogs);
	writer.NewPropertyWithValue("RecommendedMOIDCount", m_RecommendedMOIDCount);
	writer.NewPropertyWithValue("SceneBackgroundAutoScaleMode", m_SceneBackgroundAutoScaleMode);
	writer.NewPropertyWithValue("DisableFactionBuyMenuThemes", m_DisableFactionBuyMenuThemes);
	writer.NewPropertyWithValue("DisableFactionBuyMenuThemeCursors", m_DisableFactionBuyMenuThemeCursors);
	writer.NewPropertyWithValue("PathFinderGridNodeSize", m_PathFinderGridNodeSize);
	writer.NewPropertyWithValue("AIUpdateInterval", m_AIUpdateInterval);
	writer.NewPropertyWithValue("NumberOfLuaStatesOverride", m_NumberOfLuaStatesOverride);
	writer.NewPropertyWithValue("ForceImmediatePathingRequestCompletion", m_ForceImmediatePathingRequestCompletion);
	writer.NewPropertyWithValue("EnableParticleSettling", g_MovableMan.m_SettlingEnabled);
	writer.NewPropertyWithValue("EnableMOSubtraction", g_MovableMan.m_MOSubtractionEnabled);
	writer.NewPropertyWithValue("DeltaTime", g_TimerMan.GetDeltaTimeSecs());

	// No experimental settings right now :)
	// writer.NewLine(false, 2);
	// writer.NewDivider(false);
	// writer.NewLineString("// Engine Settings - EXPERIMENTAL", false);
	// writer.NewLineString("// These settings are experimental! They may break mods, crash the game, corrupt saves or worse. Use at your own risk.", false);
	// writer.NewLine(false);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Editor Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("AllowSavingToBase", m_AllowSavingToBase);
	writer.NewPropertyWithValue("ShowMetaScenes", m_ShowMetaScenes);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Misc Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("SkipIntro", m_SkipIntro);
	writer.NewPropertyWithValue("ShowToolTips", m_ShowToolTips);
	writer.NewPropertyWithValue("CaseSensitiveFilePaths", System::FilePathsCaseSensitive());
	writer.NewPropertyWithValue("DisableLoadingScreenProgressReport", m_DisableLoadingScreenProgressReport);
	writer.NewPropertyWithValue("LoadingScreenProgressReportPrecision", m_LoadingScreenProgressReportPrecision);
	writer.NewPropertyWithValue("ConsoleScreenRatio", g_ConsoleMan.m_ConsoleScreenRatio);
	writer.NewPropertyWithValue("ConsoleUseMonospaceFont", g_ConsoleMan.m_ConsoleUseMonospaceFont);
	writer.NewPropertyWithValue("AdvancedPerformanceStats", g_PerformanceMan.m_AdvancedPerfStats);
	writer.NewPropertyWithValue("MenuTransitionDurationMultiplier", m_MenuTransitionDurationMultiplier);

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Modder Debug Settings", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("DrawAtomGroupVisualizations", m_DrawAtomGroupVisualizations);
	writer.NewPropertyWithValue("DrawHandAndFootGroupVisualizations", m_DrawHandAndFootGroupVisualizations);
	writer.NewPropertyWithValue("DrawLimbPathVisualizations", m_DrawLimbPathVisualizations);
	writer.NewPropertyWithValue("DrawRaycastVisualizations", g_SceneMan.m_DrawRayCastVisualizations);
	writer.NewPropertyWithValue("DrawPixelCheckVisualizations", g_SceneMan.m_DrawPixelCheckVisualizations);
	writer.NewPropertyWithValue("PrintDebugInfo", m_PrintDebugInfo);
	writer.NewPropertyWithValue("MeasureModuleLoadTime", m_MeasureModuleLoadTime);

	if (!m_VisibleAssemblyGroupsList.empty()) {
		writer.NewLine(false, 2);
		writer.NewDivider(false);
		writer.NewLineString("// Enabled Bunker Assembly Groups", false);
		writer.NewLine(false);
		for (const std::string& visibleAssembly: m_VisibleAssemblyGroupsList) {
			writer.NewPropertyWithValue("VisibleAssemblyGroup", visibleAssembly);
		}
	}

	if (!m_DisabledMods.empty()) {
		writer.NewLine(false, 2);
		writer.NewDivider(false);
		writer.NewLineString("// Disabled Mods", false);
		writer.NewLine(false);
		for (const auto& [modPath, modDisabled]: m_DisabledMods) {
			if (modDisabled) {
				writer.NewPropertyWithValue("DisableMod", modPath);
			}
		}
	}

	if (!m_EnabledGlobalScripts.empty()) {
		writer.NewLine(false, 2);
		writer.NewDivider(false);
		writer.NewLineString("// Enabled Global Scripts", false);
		writer.NewLine(false);
		for (const auto& [scriptPresetName, scriptEnabled]: m_EnabledGlobalScripts) {
			if (scriptEnabled) {
				writer.NewPropertyWithValue("EnableGlobalScript", scriptPresetName);
			}
		}
	}

	writer.NewLine(false, 2);
	writer.NewDivider(false);
	writer.NewLineString("// Input Mapping", false);
	writer.NewLine(false);
	writer.NewPropertyWithValue("ForceDisableMultimouse", g_UInputMan.m_ForceDisableMultiMouseKeyboard);
	writer.NewPropertyWithValue("MouseSensitivity", g_UInputMan.m_MouseSensitivity);

	writer.NewLine(false);
	writer.NewLineString("// Input Devices:  0 = Keyboard Only, 1 = Mouse + Keyboard, 2 = Gamepad One, 3 = Gamepad Two, , 4 = Gamepad Three, 5 = Gamepad Four");
	writer.NewLineString("// Scheme Presets: 0 = No Preset, 1 = Arrow Keys, 2 = WASD Keys, 3 = Mouse + WASD Keys, 4 = Generic DPad, 5 = Generic Dual Analog, 6 = SNES, 7 = DualShock 4, 8 = XBox 360");

	for (int player = Players::PlayerOne; player < Players::MaxPlayerCount; player++) {
		std::string playerNum = std::to_string(player + 1);
		writer.NewLine(false, 2);
		writer.NewDivider(false);
		writer.NewLineString("// Player " + playerNum, false);
		writer.NewLine(false);
		writer.NewPropertyWithValue("Player" + playerNum + "Scheme", g_UInputMan.m_ControlScheme[player]);
	}

	writer.ObjectEnd();

	return 0;
}
