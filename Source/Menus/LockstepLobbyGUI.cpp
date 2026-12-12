#include "LockstepLobbyGUI.h"

#include "ActivityMan.h"
#include "PresetMan.h"
#include "UInputMan.h"

#include "GameActivity.h"
#include "InputReplay.h"
#include "LockstepSession.h"
#include "Scene.h"

#include "GUI/imgui/imgui.h"

#include <algorithm>
#include <chrono>
#include <thread>

using namespace RTE;

bool LockstepLobbyGUI::s_MenuWindowOpen = false;
std::string LockstepLobbyGUI::s_Message;
std::vector<LockstepLobbyGUI::ActivityOption> LockstepLobbyGUI::s_Activities;
int LockstepLobbyGUI::s_SelectedActivity = 0;
int LockstepLobbyGUI::s_SelectedScene = 0;
int LockstepLobbyGUI::s_PlayerCount = 2;
int LockstepLobbyGUI::s_Port = LockstepSession::c_DefaultPort;
char LockstepLobbyGUI::s_JoinAddress[128] = "127.0.0.1";
bool LockstepLobbyGUI::s_AskingHost = false;
std::string LockstepLobbyGUI::s_AskedAddress;

namespace {
	const ImVec4 c_ErrorColor(1.0F, 0.45F, 0.4F, 1.0F);
	const ImVec4 c_HintColor(0.7F, 0.7F, 0.7F, 1.0F);
} // namespace

void LockstepLobbyGUI::OpenMenuWindow() {
	s_MenuWindowOpen = true;
	s_Message.clear();
}

void LockstepLobbyGUI::OpenMenuWindowWithMessage(const std::string& message) {
	s_MenuWindowOpen = true;
	s_Message = message;
}

void LockstepLobbyGUI::FetchActivities() {
	s_Activities.clear();

	// The same Activities and Scenes the scenario menu has.
	std::list<Entity*> presetList;
	g_PresetMan.GetAllOfType(presetList, "Scene");
	std::vector<Scene*> scenes;
	for (Entity* presetEntity: presetList) {
		Scene* presetScene = dynamic_cast<Scene*>(presetEntity);
		if (presetScene && !presetScene->GetLocation().IsZero() && !presetScene->IsMetagameInternal() && !presetScene->IsSavedGameInternal() && presetScene->GetMetasceneParent().empty()) {
			scenes.push_back(presetScene);
		}
	}
	presetList.clear();
	g_PresetMan.GetAllOfType(presetList, "Activity");
	for (Entity* presetEntity: presetList) {
		if (GameActivity* presetActivity = dynamic_cast<GameActivity*>(presetEntity); presetActivity && presetActivity->GetShowInMenus()) {
			ActivityOption option{presetActivity->GetClassName(), presetActivity->GetPresetName(), {}};
			for (Scene* scene: scenes) {
				if (presetActivity->SceneIsCompatible(scene)) {
					option.Scenes.push_back(scene->GetPresetName());
				}
			}
			if (!option.Scenes.empty()) {
				std::sort(option.Scenes.begin(), option.Scenes.end());
				s_Activities.push_back(std::move(option));
			}
		}
	}
	std::sort(s_Activities.begin(), s_Activities.end(), [](const ActivityOption& lhs, const ActivityOption& rhs) { return lhs.Name < rhs.Name; });
	s_SelectedActivity = 0;
	s_SelectedScene = 0;
	for (size_t i = 0; i < s_Activities.size(); ++i) {
		if (s_Activities[i].Name == "Dummy Assault") {
			s_SelectedActivity = static_cast<int>(i);
		}
	}
}

bool LockstepLobbyGUI::SplitAddress(const std::string& address, std::string& host, unsigned short& port) {
	host = address;
	port = LockstepSession::c_DefaultPort;
	host.erase(std::remove_if(host.begin(), host.end(), [](char character) { return character == ' ' || character == '\t'; }), host.end());
	if (size_t colon = host.rfind(':'); colon != std::string::npos) {
		int parsedPort = std::atoi(host.c_str() + colon + 1);
		if (parsedPort <= 0 || parsedPort > 65535) {
			return false;
		}
		port = static_cast<unsigned short>(parsedPort);
		host.resize(colon);
	}
	return !host.empty();
}

std::string LockstepLobbyGUI::GetJoinArguments(const LockstepSession::ScenarioInfo& info, const std::string& address, const std::vector<std::string>& otherArguments, std::vector<std::string>& arguments) {
	if (!info.Compatible) {
		return info.Incompatibility;
	}
	std::string host;
	unsigned short port;
	SplitAddress(address, host, port);
	// A game that's going can only be rejoined, by a machine that was in it.
	if (info.Started && !LockstepSession::HasKeptRejoinToken(host + ":" + std::to_string(port), info.Scenario)) {
		return "That game has already started, and only players who were in it can rejoin.";
	}
	if (!info.Started && info.JoinedCount >= info.PlayerCount) {
		return "That game is full.";
	}
	std::optional<std::vector<std::string>> scenarioArguments = InputReplay::ParseScenarioArguments(info.Scenario);
	if (!scenarioArguments) {
		return "The host described its game in a way this game doesn't understand.";
	}
	// And it has to be an Activity and Scene this game has, which it would have if it's the same release.
	auto activityArgument = std::find(scenarioArguments->begin(), scenarioArguments->end(), "-activity");
	if (activityArgument == scenarioArguments->end() || std::distance(activityArgument, scenarioArguments->end()) < 4) {
		return "The host's game doesn't say which activity it is.";
	}
	if (!dynamic_cast<const GameActivity*>(g_PresetMan.GetEntityPreset(*(activityArgument + 1), *(activityArgument + 2))) || !dynamic_cast<const Scene*>(g_PresetMan.GetEntityPreset("Scene", *(activityArgument + 3)))) {
		return "The host's game is an activity or scene this game doesn't have.";
	}
	arguments = otherArguments;
	arguments.insert(arguments.end(), scenarioArguments->begin(), scenarioArguments->end());
	arguments.push_back("-lockstep-join");
	arguments.push_back(host + ":" + std::to_string(port));
	return "";
}

std::string LockstepLobbyGUI::JoinByAddress(const std::string& address, const std::vector<std::string>& otherArguments) {
	std::string host;
	unsigned short port;
	if (!SplitAddress(address, host, port)) {
		return "\"" + address + "\" isn't an address to join.";
	}
	if (!LockstepSession::StartScenarioQuery(host, port)) {
		return "Couldn't start asking the host at " + address + " about its game.";
	}
	LockstepSession::ScenarioInfo info;
	std::string error;
	int result = 0;
	while ((result = LockstepSession::PollScenarioQuery(info, error)) == 0) {
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	if (result < 0) {
		return error;
	}
	std::vector<std::string> arguments;
	if (std::string problem = GetJoinArguments(info, address, otherArguments, arguments); !problem.empty()) {
		return problem;
	}
	return LockstepSession::RelaunchWithArguments(arguments);
}

void LockstepLobbyGUI::DrawHostTab() {
	if (s_Activities.empty()) {
		FetchActivities();
	}
	if (s_Activities.empty()) {
		ImGui::TextColored(c_ErrorColor, "There are no Activities to host.");
		return;
	}
	s_SelectedActivity = std::clamp(s_SelectedActivity, 0, static_cast<int>(s_Activities.size()) - 1);
	const ActivityOption& activity = s_Activities[s_SelectedActivity];

	if (ImGui::BeginCombo("Activity", activity.Name.c_str())) {
		for (size_t i = 0; i < s_Activities.size(); ++i) {
			if (ImGui::Selectable(s_Activities[i].Name.c_str(), static_cast<int>(i) == s_SelectedActivity)) {
				s_SelectedActivity = static_cast<int>(i);
				s_SelectedScene = 0;
			}
		}
		ImGui::EndCombo();
	}
	const ActivityOption& selectedActivity = s_Activities[s_SelectedActivity];
	s_SelectedScene = std::clamp(s_SelectedScene, 0, static_cast<int>(selectedActivity.Scenes.size()) - 1);
	if (ImGui::BeginCombo("Scene", selectedActivity.Scenes[s_SelectedScene].c_str())) {
		for (size_t i = 0; i < selectedActivity.Scenes.size(); ++i) {
			if (ImGui::Selectable(selectedActivity.Scenes[i].c_str(), static_cast<int>(i) == s_SelectedScene)) {
				s_SelectedScene = static_cast<int>(i);
			}
		}
		ImGui::EndCombo();
	}
	ImGui::SliderInt("Players", &s_PlayerCount, 2, 4);
	ImGui::InputInt("Port", &s_Port, 0);
	s_Port = std::clamp(s_Port, 1024, 65535);
	ImGui::TextColored(c_HintColor, "Everyone plays co-op on the first team. The others need UDP port %d of this machine to be reachable.", s_Port);

	if (ImGui::Button("Host game", ImVec2(160, 0))) {
		std::vector<std::string> arguments = {"-activity", selectedActivity.Type, selectedActivity.Name, selectedActivity.Scenes[s_SelectedScene], "-lockstep-host", std::to_string(s_Port), "-lockstep-players", std::to_string(s_PlayerCount), "-lockstep-from-menu"};
		// Only comes back if restarting failed.
		s_Message = LockstepSession::RelaunchWithArguments(arguments);
	}
}

void LockstepLobbyGUI::DrawJoinTab() {
	ImGui::InputText("Host address", s_JoinAddress, sizeof(s_JoinAddress));
	ImGui::TextColored(c_HintColor, "The host's IP address, with :port if it isn't %d.", LockstepSession::c_DefaultPort);

	if (s_AskingHost) {
		ImGui::Text("Asking the host about its game...");
		LockstepSession::ScenarioInfo info;
		std::string error;
		int result = LockstepSession::PollScenarioQuery(info, error);
		if (result < 0) {
			s_AskingHost = false;
			s_Message = error;
		} else if (result > 0) {
			s_AskingHost = false;
			std::vector<std::string> arguments;
			s_Message = GetJoinArguments(info, s_AskedAddress, {"-lockstep-from-menu"}, arguments);
			if (s_Message.empty()) {
				// Only comes back if restarting failed.
				s_Message = LockstepSession::RelaunchWithArguments(arguments);
			}
		}
		return;
	}
	if (ImGui::Button("Join game", ImVec2(160, 0))) {
		std::string host;
		unsigned short port;
		if (!SplitAddress(s_JoinAddress, host, port)) {
			s_Message = "That isn't an address to join.";
		} else if (!LockstepSession::StartScenarioQuery(host, port)) {
			s_Message = "Couldn't start asking the host about its game.";
		} else {
			s_AskingHost = true;
			s_AskedAddress = s_JoinAddress;
			s_Message.clear();
		}
	}
}

void LockstepLobbyGUI::UpdateMenuWindow() {
	ImGuiIO& io = ImGui::GetIO();
	if (!s_MenuWindowOpen) {
		return;
	}
	// The game hides the system's mouse cursor, so ImGui draws its own while the window is up.
	io.MouseDrawCursor = true;
	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5F, io.DisplaySize.y * 0.5F), ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
	ImGui::SetNextWindowSize(ImVec2(520, 0), ImGuiCond_Appearing);
	if (ImGui::Begin("Lockstep Multiplayer", &s_MenuWindowOpen, ImGuiWindowFlags_NoCollapse)) {
		ImGui::TextWrapped("Every player's machine runs the whole game, and only the players' input goes over the network. Everyone has to play the same release, on the same OS, at the same game resolution.");
		ImGui::Separator();
		if (ImGui::BeginTabBar("LockstepTabs")) {
			if (ImGui::BeginTabItem("Host")) {
				DrawHostTab();
				ImGui::EndTabItem();
			}
			if (ImGui::BeginTabItem("Join")) {
				DrawJoinTab();
				ImGui::EndTabItem();
			}
			ImGui::EndTabBar();
		}
		if (!s_Message.empty()) {
			ImGui::Separator();
			ImGui::PushStyleColor(ImGuiCol_Text, c_ErrorColor);
			ImGui::TextWrapped("%s", s_Message.c_str());
			ImGui::PopStyleColor();
		}
	}
	ImGui::End();
	if (!s_MenuWindowOpen) {
		io.MouseDrawCursor = false;
	}
}

void LockstepLobbyGUI::UpdateGameWindow() {
	if (!LockstepSession::IsActive()) {
		return;
	}
	LockstepSession::LobbyInfo info = LockstepSession::GetLobbyInfo();
	ImGuiIO& io = ImGui::GetIO();
	if (info.Started) {
		io.MouseDrawCursor = false;
		return;
	}
	// Until the game starts, the mouse is free for the lobby, and the game takes it back once it starts.
	io.MouseDrawCursor = true;
	g_UInputMan.TrapMousePos(false);

	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5F, io.DisplaySize.y * 0.3F), ImGuiCond_Appearing, ImVec2(0.5F, 0.5F));
	ImGui::SetNextWindowSize(ImVec2(460, 0), ImGuiCond_Appearing);
	if (ImGui::Begin("Lockstep Lobby", nullptr, ImGuiWindowFlags_NoCollapse)) {
		if (info.IsHost) {
			ImGui::Text("Hosting a game for %d players.", info.PlayerCount);
			if (!info.JoinAddresses.empty()) {
				ImGui::Text("The others join at:");
				for (const std::string& address: info.JoinAddresses) {
					ImGui::BulletText("%s", address.c_str());
				}
				ImGui::TextColored(c_HintColor, "Over the internet, use this network's public IP address, with the port forwarded.");
			}
			ImGui::Separator();
			for (size_t player = 0; player < info.PlayerStatuses.size(); ++player) {
				ImGui::Text("Player %d: %s", static_cast<int>(player) + 1, info.PlayerStatuses[player].c_str());
			}
		} else if (info.LocalPlayer < 0) {
			ImGui::Text("Connecting to the host...");
		} else {
			ImGui::Text("Joined as player %d of %d.", info.LocalPlayer + 1, info.PlayerCount);
			ImGui::Text("Waiting for the others to join...");
		}
		ImGui::Separator();
		if (ImGui::Button("Leave", ImVec2(120, 0))) {
			LockstepSession::RelaunchWithArguments({});
		}
	}
	ImGui::End();
}
