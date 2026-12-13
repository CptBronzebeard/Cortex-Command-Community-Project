#pragma once

#include "LockstepSession.h"

#include <string>
#include <vector>

namespace RTE {

	/// The windows for setting up lockstep multiplayer games, drawn with Dear ImGui over the game's own menus.
	/// One is in the main menu, to host a game or join one. The other is in a game that's waiting for its players to join.
	/// Hosting or joining restarts the game with the command line arguments for it (see LockstepSession), as a lockstep game needs the game set up a certain way from the start.
	class LockstepLobbyGUI {

	public:
		/// Opens the window for hosting or joining a game in the main menu.
		static void OpenMenuWindow();

		/// Opens the window for hosting or joining a game in the main menu, showing a message, like why the last game couldn't go on.
		/// @param message The message to show.
		static void OpenMenuWindowWithMessage(const std::string& message);

		/// Gets whether the window for hosting or joining a game is open in the main menu. The game's own menu doesn't take input meanwhile.
		/// @return Whether the window is open.
		static bool IsMenuWindowOpen() { return s_MenuWindowOpen; }

		/// Draws the window for hosting or joining a game in the main menu, if it's open, and handles what's done in it. Has to be done every frame in the menus, before the frame is shown.
		static void UpdateMenuWindow();

		/// Draws the lobby of a lockstep game that's waiting for its players to join, if this is one. Has to be done every frame in a game, before the frame is shown.
		static void UpdateGameWindow();

		/// Joins a game by asking its host what it's started with, and restarting this program the same way. Waits for the host to answer. Only returns if joining fails.
		/// @param target The host's address, with its port if it's not the default one, as in "192.168.1.5:27450", or the game's code from a rendezvous server.
		/// @param rendezvousServer The rendezvous server to find a game by its code through.
		/// @param otherArguments The arguments to restart with besides the ones for the game, like for testing.
		/// @return What went wrong.
		static std::string JoinByAddress(const std::string& target, const std::string& rendezvousServer, const std::vector<std::string>& otherArguments);

	private:
		/// An Activity that can be hosted, and the Scenes it can be played on.
		struct ActivityOption {
			std::string Type; //!< The class name of the Activity.
			std::string Name; //!< The preset name of the Activity.
			std::vector<std::string> Scenes; //!< The preset names of the Scenes it can be played on.
		};

		static bool s_MenuWindowOpen; //!< Whether the window for hosting or joining a game is open in the main menu.
		static std::string s_Message; //!< A message to show in the window, like what went wrong.
		static std::vector<ActivityOption> s_Activities; //!< The Activities that can be hosted.
		static int s_SelectedActivity; //!< Which of s_Activities is picked.
		static int s_SelectedScene; //!< Which of the picked Activity's Scenes is picked.
		static int s_PlayerCount; //!< How many players to host for.
		static int s_Port; //!< The port to host on.
		static char s_JoinAddress[128]; //!< The address of the host to join, or the game code, as typed in.
		static char s_RendezvousServer[128]; //!< The rendezvous server to register hosted games with and find games by code through, as typed in. Empty for none.
		static bool s_RendezvousServerLoaded; //!< Whether the rendezvous server last used was loaded from its file.
		static bool s_AskingHost; //!< Whether the host to join is being asked about its game.
		static std::string s_AskedAddress; //!< The address of the host being asked about its game.

		/// Finds the Activities that can be hosted, the same ones the scenario menu has.
		static void FetchActivities();

		/// Draws the tab for hosting a game.
		static void DrawHostTab();

		/// Draws the tab for joining a game.
		static void DrawJoinTab();

		/// Splits an address as typed in into the host and port.
		/// @param address The address, with its port if it's not the default one.
		/// @param host Filled in with the host.
		/// @param port Filled in with the port.
		/// @return Whether the address could be understood.
		static bool SplitAddress(const std::string& address, std::string& host, unsigned short& port);

		/// Starts asking a host about its game, by address or game code.
		/// @param target The host's address or the game code, as typed in.
		/// @param rendezvousServer The rendezvous server, for a game code.
		/// @param joinArguments Filled in with the arguments for joining that host.
		/// @param tokenKey Filled in with what a rejoin token for that host is kept by.
		/// @return What's wrong, if asking couldn't be started, or an empty string if it could.
		static std::string StartAskingHost(const std::string& target, const std::string& rendezvousServer, std::vector<std::string>& joinArguments, std::string& tokenKey);

		/// Works out how to restart to join a game, from what its host said about it.
		/// @param info What the host said about its game.
		/// @param joinArguments The arguments for joining that host.
		/// @param tokenKey What a rejoin token for that host is kept by.
		/// @param otherArguments The arguments to restart with besides the ones for the game.
		/// @param arguments Filled in with the arguments to restart with.
		/// @return What's wrong, if this machine can't join, or an empty string if it can.
		static std::string GetJoinArguments(const LockstepSession::ScenarioInfo& info, const std::vector<std::string>& joinArguments, const std::string& tokenKey, const std::vector<std::string>& otherArguments, std::vector<std::string>& arguments);

		/// Gets the file the rendezvous server last used is kept in.
		static std::string GetRendezvousServerFilePath();

		/// The arguments and rejoin token key of the host being asked about its game.
		static std::vector<std::string> s_AskedJoinArguments;
		static std::string s_AskedTokenKey;
	};
} // namespace RTE
