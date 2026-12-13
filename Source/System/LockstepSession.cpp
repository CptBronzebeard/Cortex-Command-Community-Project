#include "LockstepSession.h"

#include "ConsoleMan.h"
#include "TimerMan.h"
#include "UInputMan.h"
#include "WindowMan.h"

#include "DeterminismChecker.h"
#include "GameVersion.h"
#include "InputReplay.h"
#include "RTEError.h"
#include "System.h"
#include "DataModule.h"
#include "SettingsMan.h"
#include "PresetMan.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <random>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <cctype>
#include <map>
#include <optional>
#include <thread>
#include <mutex>
#include <condition_variable>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

// RakNet comes last, since it includes Windows.h, whose macros clash with names in our headers.
#include "RakPeerInterface.h"
#include "MessageIdentifiers.h"
#include "NatPunchthroughClient.h"
#include "LockstepRendezvousProtocol.h"
#undef GetClassName

using namespace RTE;

LockstepSession::Role LockstepSession::s_Role = Role::None;
bool LockstepSession::s_Failed = false;
bool LockstepSession::s_Started = false;
bool LockstepSession::s_CatchingUp = false;
bool LockstepSession::s_LocallyPaused = false;
int LockstepSession::s_PlayerCount = 1;
int LockstepSession::s_LocalPlayer = Players::NoPlayer;
int LockstepSession::s_InputDelay = LockstepSession::c_AutomaticInputDelay;
std::string LockstepSession::s_Scenario;
int64_t LockstepSession::s_StartSimUpdate = 0;
std::vector<std::string> LockstepSession::s_RelaunchCommand;
bool LockstepSession::s_FuzzInput = false;
std::map<int64_t, LockstepSession::SimUpdateInput> LockstepSession::s_Input;
std::map<int64_t, DeterminismChecker::StateHashParts> LockstepSession::s_LocalStateHashes;
std::map<int64_t, std::map<int, DeterminismChecker::StateHashParts>> LockstepSession::s_RemoteStateHashes;
std::vector<std::array<PlayerInputFrame, Players::MaxPlayerCount>> LockstepSession::s_InputHistory;
std::array<LockstepSession::PlayerState, Players::MaxPlayerCount> LockstepSession::s_PlayerStates;
std::array<int64_t, Players::MaxPlayerCount> LockstepSession::s_PlayerLiveFrom;
std::array<int64_t, Players::MaxPlayerCount> LockstepSession::s_PlayerProgress;
std::array<std::vector<int64_t>, Players::MaxPlayerCount> LockstepSession::s_PlayerResyncTimes;
std::array<int64_t, Players::MaxPlayerCount> LockstepSession::s_PlayerCatchUpFrom{};
int64_t LockstepSession::s_RejoinHistorySimUpdates = 0;
int64_t LockstepSession::s_NextHistorySimUpdate = 1;
std::array<uint64_t, Players::MaxPlayerCount> LockstepSession::s_PlayerRejoinTokens{};
uint64_t LockstepSession::s_RejoinToken = 0;
std::string LockstepSession::s_HostAddress;
unsigned short LockstepSession::s_Port = 0;
bool LockstepSession::s_LaunchedFromMenu = false;
std::string LockstepSession::s_GameCode;
std::string LockstepSession::s_RendezvousStatus;
int64_t LockstepSession::s_WaitingSince = -1;

namespace {
	/// The messages sent between the machines of a lockstep game. They come after the ones the old network multiplayer uses.
	enum LockstepMessageID : unsigned char {
		LockstepHello = ID_USER_PACKET_ENUM + 100, //!< A joining machine introduces itself to the host: protocol version, build ID, scenario, game resolution, and the rejoin token it got before, if it's rejoining.
		LockstepWelcome, //!< The host lets a joining machine in: its player, the player count, and the rejoin token it has to show to rejoin as that player.
		LockstepReject, //!< The host turns a joining machine away: why.
		LockstepStart, //!< The host starts the game, as every player has joined: the machine's input delay.
		LockstepInput, //!< A joining machine's input for a sim update: the sim update, the input frame.
		LockstepSimUpdateInput, //!< The host sends everyone's input for a sim update: the sim update, an input frame for each player.
		LockstepStateHash, //!< A joining machine's simulation state hashes after a sim update: the sim update, then the hash of each part (see DeterminismChecker::ComputeSimStateHashParts()).
		LockstepResync, //!< The host tells a machine that desynced to restart and catch up: the sim update it desynced at, and which parts of its state differed.
		LockstepRejoin, //!< The host lets a machine rejoin a game that's going: the input delay, how many sim updates of input it'll send to catch up with.
		LockstepInputHistory, //!< The host sends a rejoining machine input to catch up with: the first sim update, how many there are, an input frame for each player of each.
		LockstepCaughtUp, //!< A rejoined or unpaused machine has caught up with the host: the last sim update it ran.
		LockstepPause, //!< A joining machine's player paused, so its simulation is stopping for a while.
		LockstepQuery, //!< A machine that's thinking of joining asks the host about its game.
		LockstepScenarioInfo //!< The host answers a LockstepQuery: protocol version, build ID, scenario, game resolution, player count, how many have joined, whether it's started.
	};
	static_assert(ID_USER_PACKET_ENUM + 100 + 13 <= 255, "Lockstep message IDs don't fit in a byte!");

	constexpr uint32_t c_ProtocolVersion = 9; //!< Changes whenever the messages or the input frames change.
	constexpr int64_t c_MaxHistorySimUpdates = 60LL * 60 * 60 * 24; //!< The most sim updates of input a rejoining machine takes from the host to catch up with, a day's worth. It keeps a misbehaving host from making it take any amount.
	constexpr int64_t c_SceneLayerHashInterval = 300; //!< How many sim updates to go between including the scene's layers in the state hash, as they're big.
	constexpr int64_t c_StateHashesKept = 600; //!< How many sim updates' worth of this machine's state hashes to keep, for checking the others' against.
	constexpr int64_t c_MaxSimUpdatesAhead = 600; //!< How far past the sim update being run anything sent in is taken. Nothing a well-behaved machine sends gets near it, and it keeps a misbehaving one from filling up memory.
	constexpr int64_t c_InputHistoryChunkSize = 1000; //!< How many sim updates of input go in each message to a rejoining machine.
	constexpr int c_MaxResyncs = 3; //!< How many times a machine can resync within c_ResyncWindowMS before the game gives up on it.
	constexpr int64_t c_ResyncWindowMS = 5 * 60 * 1000;
	constexpr int64_t c_CatchingUpStateHashInterval = 60; //!< How many sim updates a catching up machine goes between telling the host how far it's got.
	constexpr int64_t c_HostStopWaitMS = 30000; //!< How long the host waits for the others to get through the input it sent before leaving.

	RakNet::RakPeerInterface* s_Peer = nullptr; //!< This machine's RakNet peer.
	RakNet::RakNetGUID s_HostGUID; //!< The host, for a joining machine.
	std::array<RakNet::RakNetGUID, Players::MaxPlayerCount> s_PlayerGUIDs; //!< The machine each player plays from, for the host.
	std::array<std::string, Players::MaxPlayerCount> s_PlayerIPAddresses; //!< The IP address each player's machine joined from, for the host. Kept, rather than looked up, as the connection may be gone by the time it's needed.
	bool s_HostLeft = false; //!< Whether the host has left, for a joining machine.

	/// Puts a message together, starting with its message ID. The data is in this machine's own byte order, which every machine has, as they all have to be the same platform.
	class MessageWriter {
	public:
		explicit MessageWriter(unsigned char messageID) { m_Stream.put(static_cast<char>(messageID)); }

		template <typename ValueType>
		MessageWriter& Write(const ValueType& value) {
			static_assert(std::is_trivially_copyable_v<ValueType>);
			m_Stream.write(reinterpret_cast<const char*>(&value), sizeof(value));
			return *this;
		}

		MessageWriter& WriteString(const std::string& value) {
			Write(static_cast<uint32_t>(value.size()));
			m_Stream.write(value.data(), static_cast<std::streamsize>(value.size()));
			return *this;
		}

		MessageWriter& WriteFrame(const PlayerInputFrame& frame) {
			frame.Write(m_Stream);
			return *this;
		}

		std::string GetData() const { return m_Stream.str(); }

	private:
		std::ostringstream m_Stream{std::ios::binary};
	};

	/// Takes a message written by MessageWriter apart, after its message ID.
	class MessageReader {
	public:
		MessageReader(const unsigned char* data, size_t size) :
		    m_Stream(std::string(reinterpret_cast<const char*>(data) + 1, size - 1), std::ios::binary) {}

		template <typename ValueType>
		ValueType Read() {
			static_assert(std::is_trivially_copyable_v<ValueType>);
			ValueType value{};
			m_Stream.read(reinterpret_cast<char*>(&value), sizeof(value));
			return value;
		}

		std::string ReadString() {
			uint32_t size = Read<uint32_t>();
			// Anything this long isn't from a well-behaved machine.
			if (!m_Stream || size > (1 << 20)) {
				m_Stream.setstate(std::ios::failbit);
				return {};
			}
			std::string value(size, '\0');
			m_Stream.read(value.data(), size);
			return value;
		}

		PlayerInputFrame ReadFrame() {
			PlayerInputFrame frame;
			frame.Read(m_Stream);
			return frame;
		}

		bool IsValid() const { return static_cast<bool>(m_Stream); }

	private:
		std::istringstream m_Stream;
	};

	/// Makes a secret token for a player's machine to rejoin with. Each one comes straight from the system's secure random source, not the simulation's random numbers, which every machine knows, nor a generator that one token would give the others away by.
	/// @return The token, which is never 0, as 0 means having none.
	uint64_t MakeRejoinToken() {
		std::random_device secureRandom;
		uint64_t token = 0;
		while (token == 0) {
			token = (static_cast<uint64_t>(secureRandom()) << 32) | static_cast<uint64_t>(secureRandom());
		}
		return token;
	}

	/// Compares two rejoin tokens in the same time however much of them matches, so how long it takes doesn't give the right token away bit by bit.
	/// @return Whether the tokens are the same.
	bool TokensMatch(uint64_t lhs, uint64_t rhs) {
		volatile uint64_t difference = lhs ^ rhs;
		return difference == 0;
	}

	int64_t GetRealTimeMS() {
		return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	}

	/// A message held back to simulate network latency.
	struct DelayedMessage {
		int64_t SendAt; //!< When to send it, in real time milliseconds.
		std::string Data; //!< The message.
		RakNet::AddressOrGUID To; //!< Who to send it to.
		bool Broadcast; //!< Whether to send it to everyone connected.
	};

	/// For testing how the game copes with the latency of playing over the internet, on one machine: the CCCP_LOCKSTEP_SIMULATED_LATENCY_MS environment variable holds back every message this machine sends for that long.
	/// @return The latency to simulate, in milliseconds.
	int64_t GetSimulatedLatencyMS() {
		static const int64_t simulatedLatency = std::getenv("CCCP_LOCKSTEP_SIMULATED_LATENCY_MS") ? std::atoll(std::getenv("CCCP_LOCKSTEP_SIMULATED_LATENCY_MS")) : 0;
		return simulatedLatency;
	}

	void SendNow(const std::string& data, const RakNet::AddressOrGUID& to, bool broadcast) {
		// The peer's gone after restarting failed, with the game failed too.
		if (!s_Peer) {
			return;
		}
		// Input is what the game waits on, so it goes out right away, rather than with RakNet's next update, which can be up to 10 ms later.
		bool urgent = !data.empty() && (static_cast<unsigned char>(data[0]) == LockstepInput || static_cast<unsigned char>(data[0]) == LockstepSimUpdateInput);
		s_Peer->Send(data.data(), static_cast<int>(data.size()), urgent ? IMMEDIATE_PRIORITY : HIGH_PRIORITY, RELIABLE_ORDERED, 0, to, broadcast);
	}

	/// Sends the messages held back to simulate latency when their time comes, on a thread of its own, so they go out right on time, like over a real network, rather than whenever the game loop gets to them.
	/// Never destroyed, as the thread goes on until the program ends.
	struct DelayedMessageSender {
		std::mutex Mutex; //!< Guards the messages, and sending them, as the peer can't be shut down while a message is being sent.
		std::condition_variable MessageAdded; //!< Wakes the thread when there's a message to send.
		std::deque<DelayedMessage> Messages; //!< The messages held back, in the order they were sent.

		DelayedMessageSender() {
			std::thread([this]() {
				std::unique_lock lock(Mutex);
				while (true) {
					if (Messages.empty()) {
						MessageAdded.wait(lock);
					} else if (int64_t waitMS = Messages.front().SendAt - GetRealTimeMS(); waitMS > 0) {
						MessageAdded.wait_for(lock, std::chrono::milliseconds(waitMS));
					} else {
						if (s_Peer) {
							SendNow(Messages.front().Data, Messages.front().To, Messages.front().Broadcast);
						}
						Messages.pop_front();
					}
				}
			}).detach();
		}
	};

	DelayedMessageSender& GetDelayedMessageSender() {
		static DelayedMessageSender* sender = new DelayedMessageSender();
		return *sender;
	}

	/// Sends all the messages held back to simulate latency right away, as before shutting the peer down.
	void SendDelayedMessages() {
		if (GetSimulatedLatencyMS() > 0) {
			DelayedMessageSender& sender = GetDelayedMessageSender();
			std::lock_guard lock(sender.Mutex);
			for (const DelayedMessage& message: sender.Messages) {
				SendNow(message.Data, message.To, message.Broadcast);
			}
			sender.Messages.clear();
		}
	}

	void Send(const MessageWriter& message, const RakNet::AddressOrGUID& to, bool broadcast = false) {
		if (GetSimulatedLatencyMS() > 0) {
			DelayedMessageSender& sender = GetDelayedMessageSender();
			std::lock_guard lock(sender.Mutex);
			sender.Messages.push_back({GetRealTimeMS() + GetSimulatedLatencyMS(), message.GetData(), to, broadcast});
			sender.MessageAdded.notify_one();
		} else {
			SendNow(message.GetData(), to, broadcast);
		}
	}

	/// Splits a rendezvous server's address into its host and port.
	bool SplitRendezvousAddress(const std::string& address, std::string& host, unsigned short& port) {
		host = address;
		port = LockstepRendezvous::c_DefaultPort;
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

	/// Gets a RakNet peer connected to a host by its game code, through a rendezvous server: it connects to the server, looks the code up,
	/// has the server get both machines' NATs to let each other's packets through, and then connects to the host directly. After that, the connection to the host is like any other.
	class RendezvousConnector {
	public:
		enum class State {
			Idle,
			ConnectingToServer,
			LookingUp,
			Punching,
			ConnectingToHost,
			Connected,
			Failed
		};

		/// Starts getting connected. The peer has to be started up, with room for two connections.
		/// @return Whether it could be started.
		bool Start(RakNet::RakPeerInterface* peer, const std::string& rendezvousServer, const std::string& gameCode) {
			Stop();
			std::string serverHost;
			unsigned short serverPort;
			if (!SplitRendezvousAddress(rendezvousServer, serverHost, serverPort) || !LockstepRendezvous::IsGameCode(gameCode)) {
				return false;
			}
			m_Peer = peer;
			m_ServerAddress = RakNet::UNASSIGNED_SYSTEM_ADDRESS;
			m_HostGUID = RakNet::UNASSIGNED_RAKNET_GUID;
			m_Error.clear();
			m_GameCode = LockstepRendezvous::NormalizeGameCode(gameCode);
			m_Peer->AttachPlugin(&m_NatPunchthroughClient);
			if (m_Peer->Connect(serverHost.c_str(), serverPort, nullptr, 0) != RakNet::CONNECTION_ATTEMPT_STARTED) {
				Stop();
				return false;
			}
			m_State = State::ConnectingToServer;
			return true;
		}

		/// Detaches from the peer, which has to be done before it's destroyed.
		void Stop() {
			if (m_Peer) {
				m_Peer->DetachPlugin(&m_NatPunchthroughClient);
				m_Peer = nullptr;
			}
			m_State = State::Idle;
		}

		/// Handles a packet if it's about getting connected.
		/// @return Whether the packet was about getting connected, and has been handled. The host accepting the connection isn't, so the session handles that as usual.
		bool HandlePacket(const RakNet::Packet* packet) {
			if (!m_Peer || m_State == State::Idle || m_State == State::Failed) {
				return false;
			}
			bool fromServer = m_ServerAddress != RakNet::UNASSIGNED_SYSTEM_ADDRESS && packet->systemAddress == m_ServerAddress;
			switch (packet->data[0]) {
				case ID_CONNECTION_REQUEST_ACCEPTED:
					if (m_State == State::ConnectingToServer) {
						m_ServerAddress = packet->systemAddress;
						std::string lookup(1, static_cast<char>(LockstepRendezvous::RendezvousLookup));
						lookup.append(reinterpret_cast<const char*>(&LockstepRendezvous::c_ProtocolVersion), sizeof(LockstepRendezvous::c_ProtocolVersion));
						lookup += m_GameCode;
						m_Peer->Send(lookup.data(), static_cast<int>(lookup.size()), HIGH_PRIORITY, RELIABLE_ORDERED, 0, m_ServerAddress, false);
						m_State = State::LookingUp;
						return true;
					}
					if (m_State == State::ConnectingToHost && packet->guid == m_HostGUID) {
						// Through to the host. The rendezvous server isn't needed anymore.
						m_State = State::Connected;
						m_Peer->CloseConnection(m_ServerAddress, true);
						return false;
					}
					return fromServer;
				case ID_CONNECTION_ATTEMPT_FAILED:
				case ID_NO_FREE_INCOMING_CONNECTIONS:
					if (m_State == State::ConnectingToServer) {
						Fail("Couldn't reach the rendezvous server.");
						return true;
					}
					if (m_State == State::ConnectingToHost) {
						Fail("Got through the host's NAT, but couldn't connect to it.");
						return true;
					}
					return false;
				case ID_DISCONNECTION_NOTIFICATION:
				case ID_CONNECTION_LOST:
					if (fromServer) {
						if (m_State != State::Connected) {
							Fail("Lost the connection to the rendezvous server.");
						}
						return true;
					}
					return false;
				case LockstepRendezvous::RendezvousFound:
					if (fromServer && m_State == State::LookingUp && packet->length == 1 + sizeof(uint64_t)) {
						std::memcpy(&m_HostGUID.g, packet->data + 1, sizeof(uint64_t));
						if (!m_NatPunchthroughClient.OpenNAT(m_HostGUID, m_ServerAddress)) {
							Fail("Couldn't start getting through the host's NAT.");
						} else {
							m_State = State::Punching;
						}
					}
					return true;
				case LockstepRendezvous::RendezvousNotFound:
					if (fromServer) {
						Fail("The rendezvous server has no game with the code " + m_GameCode + ".");
					}
					return true;
				case LockstepRendezvous::RendezvousRefused:
					if (fromServer) {
						Fail("The rendezvous server turned this machine away. It may run a different version, or the code was tried too many times.");
					}
					return true;
				case ID_NAT_PUNCHTHROUGH_SUCCEEDED:
					// Only the machine that asked to get through connects.
					if (m_State == State::Punching && packet->length >= 2 && packet->data[1] == 1 && packet->guid == m_HostGUID) {
						if (m_Peer->Connect(packet->systemAddress.ToString(false), packet->systemAddress.GetPort(), nullptr, 0) != RakNet::CONNECTION_ATTEMPT_STARTED) {
							Fail("Got through the host's NAT, but couldn't connect to it.");
						} else {
							m_State = State::ConnectingToHost;
						}
					}
					return true;
				case ID_NAT_TARGET_NOT_CONNECTED:
				case ID_NAT_TARGET_UNRESPONSIVE:
				case ID_NAT_CONNECTION_TO_TARGET_LOST:
				case ID_NAT_ALREADY_IN_PROGRESS:
				case ID_NAT_PUNCHTHROUGH_FAILED:
					if (m_State == State::Punching) {
						Fail("Couldn't get through to the host. One of the networks may have a NAT that can't be got through (a symmetric NAT), in which case the host has to forward its port instead.");
					}
					return true;
				default:
					// Anything else the rendezvous server sends is no business of the game, as the game's messages only come from the host.
					return fromServer;
			}
		}

		State GetState() const { return m_State; }
		const std::string& GetError() const { return m_Error; }

	private:
		RakNet::RakPeerInterface* m_Peer = nullptr;
		RakNet::NatPunchthroughClient m_NatPunchthroughClient;
		RakNet::SystemAddress m_ServerAddress = RakNet::UNASSIGNED_SYSTEM_ADDRESS;
		RakNet::RakNetGUID m_HostGUID;
		std::string m_GameCode;
		State m_State = State::Idle;
		std::string m_Error;

		void Fail(const std::string& error) {
			m_Error = error;
			m_State = State::Failed;
		}
	};

	constexpr int64_t c_ClientSpareSimUpdates = 2; //!< How many sim updates' input from the host a machine joining it keeps to spare, to smooth over it coming in unevenly. More than that and it catches up.

	constexpr int c_HostInputDelay = 1; //!< The host's own input delay, when it's picked automatically. Its input doesn't have to get anywhere before it's used, as the others only run each sim update once the host has sent them everyone's input for it.
	constexpr double c_InputDelayLeewayMS = 40.0; //!< What's added to a machine's ping to work out its input delay: up to a frame on each end before the game gets to the input, and some for the ping varying. With less, the game stutters, waiting on input that's just a little late.

	std::array<int, Players::MaxPlayerCount> s_PlayerInputDelays{}; //!< For the host, each player's input delay. Each machine's input takes as long as its own connection to get to the host, so each gets its own.

	std::optional<PlayerInputFrame> s_LatestLocalInput; //!< The input this machine's player gave most recently, which won't have reached the simulation yet, for showing what it does before it does. See GetPredictionInput().

	int64_t s_GameStartRealTimeMS = -1; //!< When the game started, in real time milliseconds, for saying how fast it went.
	int64_t s_GameStartSimUpdate = 0; //!< The game's sim update when this machine started playing it, after catching up if it rejoined.
	int64_t s_WaitedForInputMS = 0; //!< How long the simulation has waited on other machines' input while it was due to run, in milliseconds.
	std::array<int64_t, 4> s_FramesBySimUpdates{}; //!< How many frames ran no sim updates, one, two, and more, since the game started. Ideally every frame runs one, for smooth motion.

	RendezvousConnector s_JoinConnector; //!< Gets a joining machine through to the host by game code.
	RendezvousConnector s_QueryConnector; //!< Gets the menu's question about a game through to its host by game code.
	RakNet::NatPunchthroughClient s_HostNatPunchthroughClient; //!< Lets the host's NAT be got through, when it's registered with a rendezvous server.
	RakNet::SystemAddress s_RendezvousServerAddress = RakNet::UNASSIGNED_SYSTEM_ADDRESS; //!< The host's rendezvous server, once connected to it.
	bool s_RegisteringWithRendezvous = false; //!< Whether the host is connecting to, or is connected to, a rendezvous server.
} // namespace

void LockstepSession::SetRendezvousStatus(const std::string& status) {
	s_RendezvousStatus = status;
	std::cerr << "Lockstep: " << status << std::endl;
}

LockstepSession::SimulationSetup LockstepSession::SimulationSetup::GetLocal() {
	SimulationSetup setup;
	setup.Settings = g_SettingsMan.GetSimulationSettings();
	for (int module = 0; module < g_PresetMan.GetTotalModuleCount(); ++module) {
		if (const DataModule* dataModule = g_PresetMan.GetDataModule(module)) {
			const std::string& moduleName = dataModule->GetFileName();
			if (!g_PresetMan.IsModuleOfficial(moduleName) && !g_PresetMan.IsModuleUserdata(moduleName)) {
				setup.Mods.push_back(moduleName);
			}
		}
	}
	for (const auto& [globalScript, enabled]: g_SettingsMan.GetEnabledGlobalScriptMap()) {
		if (enabled) {
			setup.GlobalScripts.push_back(globalScript);
		}
	}
	std::sort(setup.Mods.begin(), setup.Mods.end());
	std::sort(setup.GlobalScripts.begin(), setup.GlobalScripts.end());
	return setup;
}

std::string LockstepSession::SimulationSetup::ToString() const {
	auto join = [](const std::vector<std::string>& names) {
		std::string joined;
		for (const std::string& name: names) {
			joined += (joined.empty() ? "" : ",") + name;
		}
		return joined;
	};
	return Settings + "\n" + join(Mods) + "\n" + join(GlobalScripts);
}

bool LockstepSession::SimulationSetup::IsSafeName(const std::string& name) {
	return !name.empty() && name.size() <= 128 && name.front() != '-' && std::all_of(name.begin(), name.end(), [](char character) { return std::isalnum(static_cast<unsigned char>(character)) || std::string_view(" ._-()&'!").find(character) != std::string_view::npos; });
}

bool LockstepSession::SimulationSetup::FromString(const std::string& text, SimulationSetup& setup) {
	setup = SimulationSetup();
	std::istringstream lines(text);
	std::string modsText;
	std::string globalScriptsText;
	if (!std::getline(lines, setup.Settings) || !std::getline(lines, modsText)) {
		return false;
	}
	std::getline(lines, globalScriptsText);
	auto split = [](const std::string& joined, std::vector<std::string>& names) {
		std::istringstream entries(joined);
		for (std::string name; std::getline(entries, name, ',');) {
			if (!IsSafeName(name)) {
				return false;
			}
			names.push_back(name);
		}
		return true;
	};
	// The settings are just names and numbers, which SettingsMan checks closer when they're applied.
	bool settingsLookRight = setup.Settings.size() <= 4096 && std::all_of(setup.Settings.begin(), setup.Settings.end(), [](char character) { return std::isalnum(static_cast<unsigned char>(character)) || std::string_view("=;.-+").find(character) != std::string_view::npos; });
	return settingsLookRight && split(modsText, setup.Mods) && split(globalScriptsText, setup.GlobalScripts);
}

std::string LockstepSession::SimulationSetup::DescribeDifferences(const SimulationSetup& host) const {
	auto toMap = [](const std::string& settings) {
		std::map<std::string, std::string> values;
		std::istringstream entries(settings);
		for (std::string entry; std::getline(entries, entry, ';');) {
			size_t equals = entry.find('=');
			values[entry.substr(0, equals)] = equals == std::string::npos ? "" : entry.substr(equals + 1);
		}
		return values;
	};
	std::string differences;
	auto add = [&differences](const std::string& difference) {
		differences += (differences.empty() ? "" : " ") + difference;
	};
	std::map<std::string, std::string> settings = toMap(Settings);
	for (const auto& [name, hostValue]: toMap(host.Settings)) {
		if (auto value = settings.find(name); value == settings.end() || value->second != hostValue) {
			add("The setting " + name + " is " + (value == settings.end() ? std::string("missing") : value->second) + " here, but " + hostValue + " on the host.");
		}
	}
	for (const std::string& mod: host.Mods) {
		if (!std::binary_search(Mods.begin(), Mods.end(), mod)) {
			add("The host has the mod " + mod + ", which isn't loaded here.");
		}
	}
	for (const std::string& mod: Mods) {
		if (!std::binary_search(host.Mods.begin(), host.Mods.end(), mod)) {
			add("The mod " + mod + " is loaded here, but not on the host.");
		}
	}
	for (const std::string& globalScript: host.GlobalScripts) {
		if (!std::binary_search(GlobalScripts.begin(), GlobalScripts.end(), globalScript)) {
			add("The host has the global script " + globalScript + " enabled, which isn't here.");
		}
	}
	for (const std::string& globalScript: GlobalScripts) {
		if (!std::binary_search(host.GlobalScripts.begin(), host.GlobalScripts.end(), globalScript)) {
			add("The global script " + globalScript + " is enabled here, but not on the host.");
		}
	}
	return differences;
}

std::string LockstepSession::GetBuildID() {
	std::string os;
#if defined(_WIN32)
	os = "windows";
#elif defined(__APPLE__)
	os = "macos";
#else
	os = "linux";
#endif
	std::string architecture;
#if defined(__aarch64__) || defined(_M_ARM64)
	architecture = "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	architecture = "x64";
#else
	architecture = "x86";
#endif
	std::string compiler;
#if defined(_MSC_FULL_VER)
	compiler = "msvc " + std::to_string(_MSC_FULL_VER);
#else
	compiler = __VERSION__;
#endif
	return std::string(c_VersionString) + " " + os + " " + architecture + " " + compiler;
}

bool LockstepSession::SimUpdateInput::IsComplete(int playerCount) const {
	for (int player = Players::PlayerOne; player < playerCount; ++player) {
		if (!Frames[player].has_value()) {
			return false;
		}
	}
	return true;
}

uint64_t LockstepSession::ReadKeptRejoinToken(const std::string& hostAddress, const std::string& scenario) {
	std::ifstream tokenFile(GetRejoinTokenFilePath());
	if (!tokenFile.is_open()) {
		return 0;
	}
	std::string keptHostAddress;
	std::string keptToken;
	std::getline(tokenFile, keptHostAddress);
	std::getline(tokenFile, keptToken);
	std::string keptScenario((std::istreambuf_iterator<char>(tokenFile)), std::istreambuf_iterator<char>());
	return (keptHostAddress == hostAddress && keptScenario == scenario) ? std::strtoull(keptToken.c_str(), nullptr, 10) : 0;
}

std::string LockstepSession::GetRejoinTokenFilePath() {
	// Several copies of the game on one machine, as when testing, each have settings of their own, so each gets its rejoin token kept next to them, rather than taking each other's.
	if (const char* settingsPath = std::getenv("CCCP_SETTINGSPATH")) {
		return std::string(settingsPath) + ".LockstepRejoinToken.txt";
	}
	return System::GetUserdataDirectory() + "LockstepRejoinToken.txt";
}

void LockstepSession::SetRelaunchCommand(int argCount, char** argValue) {
	s_RelaunchCommand.assign(argValue, argValue + argCount);
}

void LockstepSession::StartHosting(unsigned short port, int playerCount, int inputDelay, const std::string& scenario, const std::string& rendezvousServer) {
	s_PlayerCount = std::clamp(playerCount, 1, static_cast<int>(Players::MaxPlayerCount));
	s_InputDelay = inputDelay == c_AutomaticInputDelay ? c_AutomaticInputDelay : std::max(1, inputDelay);
	s_Scenario = scenario;
	s_LocalPlayer = Players::PlayerOne;
	s_PlayerStates.fill(PlayerState::NotJoined);
	s_PlayerStates[Players::PlayerOne] = PlayerState::Live;
	s_PlayerLiveFrom.fill(1);
	s_PlayerProgress.fill(0);

	s_Peer = RakNet::RakPeerInterface::GetInstance();
	RakNet::SocketDescriptor socketDescriptor(port, nullptr);
	socketDescriptor.socketFamily = AF_INET;
	// Room for every other player, one more for a machine rejoining before its old connection has timed out, and the rendezvous server.
	if (s_Peer->Startup(Players::MaxPlayerCount + 2, &socketDescriptor, 1) != RakNet::RAKNET_STARTED) {
		// This happens before there are any managers around to report through.
		RTEError::ShowMessageBox("Failed to start hosting a lockstep game on port " + std::to_string(port) + "!");
		std::exit(EXIT_FAILURE);
	}
	// Room for one more connection than there are other players, so a machine can rejoin before its old connection has timed out.
	s_Peer->SetMaximumIncomingConnections(static_cast<unsigned short>(s_PlayerCount));
	s_Role = Role::Host;
	s_Port = port;

	// With a rendezvous server, the others can join by a game code, getting through both machines' NATs, without this machine's port having to be forwarded.
	if (!rendezvousServer.empty()) {
		std::string serverHost;
		unsigned short serverPort;
		s_Peer->AttachPlugin(&s_HostNatPunchthroughClient);
		if (SplitRendezvousAddress(rendezvousServer, serverHost, serverPort) && s_Peer->Connect(serverHost.c_str(), serverPort, nullptr, 0) == RakNet::CONNECTION_ATTEMPT_STARTED) {
			s_RegisteringWithRendezvous = true;
			SetRendezvousStatus("Connecting to the rendezvous server " + rendezvousServer + "...");
		} else {
			SetRendezvousStatus("Couldn't connect to the rendezvous server " + rendezvousServer + ".");
		}
	}
	std::cerr << "Lockstep: hosting on port " << port << " for " << s_PlayerCount << " players." << std::endl;
}

void LockstepSession::StartJoining(const std::string& hostAddress, unsigned short port, int playerCount, const std::string& scenario) {
	s_PlayerCount = std::clamp(playerCount, 1, static_cast<int>(Players::MaxPlayerCount));
	s_Scenario = scenario;

	s_Peer = RakNet::RakPeerInterface::GetInstance();
	RakNet::SocketDescriptor socketDescriptor;
	socketDescriptor.socketFamily = AF_INET;
	if (s_Peer->Startup(1, &socketDescriptor, 1) != RakNet::RAKNET_STARTED || s_Peer->Connect(hostAddress.c_str(), port, nullptr, 0) != RakNet::CONNECTION_ATTEMPT_STARTED) {
		RTEError::ShowMessageBox("Failed to start joining the lockstep game at " + hostAddress + ":" + std::to_string(port) + "!");
		std::exit(EXIT_FAILURE);
	}
	s_Role = Role::Client;
	s_HostAddress = hostAddress + ":" + std::to_string(port);
	// A machine that restarted to catch up got the token it rejoins with from before it restarted. One that crashed or was closed kept it in a file, for the same host and arguments.
	if (const char* rejoinToken = std::getenv("CCCP_LOCKSTEP_REJOIN_TOKEN")) {
		s_RejoinToken = std::strtoull(rejoinToken, nullptr, 10);
	} else {
		s_RejoinToken = ReadKeptRejoinToken(s_HostAddress, scenario);
	}
	std::cerr << "Lockstep: joining " << hostAddress << ":" << port << "." << std::endl;
}

void LockstepSession::StartJoiningByCode(const std::string& gameCode, const std::string& rendezvousServer, int playerCount, const std::string& scenario) {
	s_PlayerCount = std::clamp(playerCount, 1, static_cast<int>(Players::MaxPlayerCount));
	s_Scenario = scenario;

	s_Peer = RakNet::RakPeerInterface::GetInstance();
	RakNet::SocketDescriptor socketDescriptor;
	socketDescriptor.socketFamily = AF_INET;
	if (s_Peer->Startup(2, &socketDescriptor, 1) != RakNet::RAKNET_STARTED || !s_JoinConnector.Start(s_Peer, rendezvousServer, gameCode)) {
		RTEError::ShowMessageBox("Failed to start joining the lockstep game " + gameCode + " through the rendezvous server " + rendezvousServer + "!");
		std::exit(EXIT_FAILURE);
	}
	s_Role = Role::Client;
	// The rejoin token is kept by the game code and server, as the host's address isn't known.
	s_HostAddress = "code " + LockstepRendezvous::NormalizeGameCode(gameCode) + " at " + rendezvousServer;
	if (const char* rejoinToken = std::getenv("CCCP_LOCKSTEP_REJOIN_TOKEN")) {
		s_RejoinToken = std::strtoull(rejoinToken, nullptr, 10);
	} else {
		s_RejoinToken = ReadKeptRejoinToken(s_HostAddress, scenario);
	}
	std::cerr << "Lockstep: joining game " << LockstepRendezvous::NormalizeGameCode(gameCode) << " through the rendezvous server " << rendezvousServer << "." << std::endl;
}

void LockstepSession::SetFuzzInputSeed(uint32_t seed) {
	s_FuzzInput = true;
	InputReplay::SetFuzzInputSeed(seed);
}

void LockstepSession::EndFrame(int simUpdatesRun) {
	if (!IsActive() || !s_Started || s_Failed || s_CatchingUp) {
		return;
	}
	if (s_GameStartRealTimeMS >= 0) {
		s_FramesBySimUpdates[std::clamp(simUpdatesRun, 0, 3)]++;
	}
	// The host keeps time for the game, and the others follow it, running each sim update once its input comes from the host. If they've fallen behind, as after the network held up the input for a while, more of it is here than they need to keep going,
	// so they run an extra sim update a frame until they're back to having a couple of sim updates' input to spare, which smooths over the input coming in unevenly.
	if (s_Role == Role::Client) {
		int64_t sparedSimUpdates = 0;
		for (auto input = s_Input.find(GetGameSimUpdate() + 1); input != s_Input.end() && input->first == GetGameSimUpdate() + 1 + sparedSimUpdates && input->second.IsComplete(s_PlayerCount); ++input) {
			sparedSimUpdates++;
		}
		if (sparedSimUpdates > c_ClientSpareSimUpdates) {
			g_TimerMan.AddSimUpdate();
		}
	}
}

int64_t LockstepSession::GetGameSimUpdate() {
	return g_TimerMan.GetSimUpdateCount() - s_StartSimUpdate;
}

void LockstepSession::StartGame(bool rejoining) {
	if (s_Role == Role::Host && !rejoining) {
		if (s_InputDelay == c_AutomaticInputDelay) {
			// Each machine's input has to get to the host before it's needed, and the host's sends everyone the input for a sim update when it runs it, which the others then run once it gets to them, so they're a little behind.
			// So each machine's input delay is about the round trip time of its connection, and the host's own can be as short as it gets.
			s_InputDelay = c_HostInputDelay;
			for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
				if (player == s_LocalPlayer) {
					s_PlayerInputDelays[player] = s_InputDelay;
				} else {
					// Simulated latency doesn't show in the ping, as it's added to messages only.
					int ping = s_Peer->GetAveragePing(s_PlayerGUIDs[player]) + static_cast<int>(2 * GetSimulatedLatencyMS());
					s_PlayerInputDelays[player] = std::clamp(static_cast<int>(std::ceil((ping + c_InputDelayLeewayMS) / (1000.0 / 60.0))), 2, 30);
					std::cerr << "Lockstep: player " << player + 1 << "'s ping is " << ping << " ms, so their input delay is " << s_PlayerInputDelays[player] << " sim updates." << std::endl;
				}
			}
		} else {
			s_PlayerInputDelays.fill(s_InputDelay);
		}
	}
	s_Started = true;
	s_StartSimUpdate = g_TimerMan.GetSimUpdateCount();
	g_TimerMan.SetKeepUpWithRealTime(true);
	if (s_Role == Role::Host && !rejoining) {
		// Nobody could have sent input for the sim updates before their input delay is up, so everyone starts out with none for them. The others go by the input the host sends them for every sim update.
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			for (int64_t simUpdate = 1; simUpdate <= s_PlayerInputDelays[player]; ++simUpdate) {
				s_Input[simUpdate].Frames[player] = PlayerInputFrame();
			}
			if (player != s_LocalPlayer) {
				Send(MessageWriter(LockstepStart).Write(static_cast<int32_t>(s_PlayerInputDelays[player])), s_PlayerGUIDs[player]);
			}
		}
	}
	std::string message = rejoining ? "Rejoined the lockstep game as player " + std::to_string(s_LocalPlayer + 1) + ", catching up with " + std::to_string(s_RejoinHistorySimUpdates) + " sim updates." : "The lockstep game has started, playing as player " + std::to_string(s_LocalPlayer + 1) + " of " + std::to_string(s_PlayerCount) + ".";
	g_ConsoleMan.PrintString("SYSTEM: " + message);
	std::cerr << "Lockstep: " << message << std::endl;
}

void LockstepSession::Update() {
	if (!IsActive() || !s_Peer) {
		return;
	}

	// Handling a packet can restart the game, which shuts the peer down before restarting, and if restarting fails, the peer, and the packet with it, is gone.
	auto nextPacket = [](RakNet::Packet* handledPacket) -> RakNet::Packet* {
		if (!s_Peer) {
			return nullptr;
		}
		s_Peer->DeallocatePacket(handledPacket);
		return s_Failed ? nullptr : s_Peer->Receive();
	};
	for (RakNet::Packet* packet = s_Peer->Receive(); packet; packet = nextPacket(packet)) {
		// Getting through to the host by game code comes first.
		if (s_Role == Role::Client && s_JoinConnector.HandlePacket(packet)) {
			if (s_JoinConnector.GetState() == RendezvousConnector::State::Failed) {
				Fail(s_JoinConnector.GetError());
			}
			continue;
		}
		// The host's connection to the rendezvous server is about registering the game, and getting through NATs, which the plugin handles.
		if (s_Role == Role::Host && s_RegisteringWithRendezvous) {
			bool fromServer = packet->systemAddress == s_RendezvousServerAddress;
			bool handled = true;
			switch (packet->data[0]) {
				case ID_CONNECTION_REQUEST_ACCEPTED: {
					// The only connection the host makes itself is to the rendezvous server.
					s_RendezvousServerAddress = packet->systemAddress;
					std::string message(1, static_cast<char>(LockstepRendezvous::RendezvousRegister));
					message.append(reinterpret_cast<const char*>(&LockstepRendezvous::c_ProtocolVersion), sizeof(LockstepRendezvous::c_ProtocolVersion));
					s_Peer->Send(message.data(), static_cast<int>(message.size()), HIGH_PRIORITY, RELIABLE_ORDERED, 0, s_RendezvousServerAddress, false);
					SetRendezvousStatus("Registering with the rendezvous server...");
					break;
				}
				case ID_CONNECTION_ATTEMPT_FAILED:
					s_RegisteringWithRendezvous = false;
					SetRendezvousStatus("Couldn't reach the rendezvous server, so the others can only join by address.");
					break;
				case LockstepRendezvous::RendezvousRegistered:
					if (fromServer && packet->length == 1 + LockstepRendezvous::c_GameCodeLength) {
						s_GameCode.assign(reinterpret_cast<const char*>(packet->data + 1), LockstepRendezvous::c_GameCodeLength);
						s_RendezvousStatus.clear();
						g_ConsoleMan.PrintString("SYSTEM: The others can join by the game code " + s_GameCode + ".");
						std::cerr << "Lockstep: game code " << s_GameCode << "." << std::endl;
					}
					break;
				case LockstepRendezvous::RendezvousRefused:
					SetRendezvousStatus("The rendezvous server turned this game away. It may run a different version.");
					break;
				case ID_DISCONNECTION_NOTIFICATION:
				case ID_CONNECTION_LOST:
					handled = fromServer;
					if (fromServer) {
						s_RegisteringWithRendezvous = false;
						s_GameCode.clear();
						SetRendezvousStatus("Lost the connection to the rendezvous server, so the others can only join by address.");
					}
					break;
				default:
					handled = fromServer || packet->data[0] == ID_NAT_PUNCHTHROUGH_SUCCEEDED || packet->data[0] == ID_NAT_PUNCHTHROUGH_FAILED;
					break;
			}
			if (handled) {
				continue;
			}
		}
		switch (packet->data[0]) {
			case ID_CONNECTION_REQUEST_ACCEPTED:
				if (s_Role == Role::Client) {
					s_HostGUID = packet->guid;
					Send(MessageWriter(LockstepHello).Write(c_ProtocolVersion).WriteString(GetBuildID()).WriteString(s_Scenario).Write(static_cast<int32_t>(g_WindowMan.GetResX())).Write(static_cast<int32_t>(g_WindowMan.GetResY())).Write(s_RejoinToken).WriteString(SimulationSetup::GetLocal().ToString()), s_HostGUID);
				}
				break;
			case ID_CONNECTION_ATTEMPT_FAILED:
				Fail("Couldn't connect to the host.");
				break;
			case ID_NO_FREE_INCOMING_CONNECTIONS:
				Fail("The game is full.");
				break;
			case ID_DISCONNECTION_NOTIFICATION:
			case ID_CONNECTION_LOST:
				if (s_Role == Role::Client) {
					// What the host sent before leaving can still be played out, so that's only a problem once input is needed that it didn't send.
					if (packet->guid == s_HostGUID) {
						s_HostLeft = true;
					}
				} else {
					for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
						if (player != s_LocalPlayer && s_PlayerStates[player] != PlayerState::NotJoined && s_PlayerGUIDs[player] == packet->guid) {
							if (!s_Started) {
								s_PlayerStates[player] = PlayerState::NotJoined;
							} else if (s_PlayerStates[player] != PlayerState::Away) {
								// The game goes on without them, and they can rejoin.
								s_PlayerStates[player] = PlayerState::Away;
								g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(player + 1) + " left the game. They can rejoin.");
								std::cerr << "Lockstep: player " << player + 1 << " left the game." << std::endl;
							}
						}
					}
				}
				break;
			default:
				if (packet->data[0] >= LockstepHello && packet->data[0] <= LockstepQuery) {
					HandleMessage(packet->data, packet->length, packet->guid.g);
				}
				break;
		}
	}

	if (s_Role == Role::Host && !s_Started && !s_Failed && std::all_of(s_PlayerStates.begin(), s_PlayerStates.begin() + s_PlayerCount, [](PlayerState state) { return state == PlayerState::Live; })) {
		StartGame(false);
	}

	// Waiting for input is all a headless run does then, which doesn't need to take a whole CPU core.
	if (System::IsInHeadlessMode() && !s_Failed && (!s_Started || !ReadyForNextSimUpdate(false))) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}

void LockstepSession::HandleMessage(const unsigned char* data, size_t size, uint64_t sender) {
	MessageReader reader(data, size);

	auto playerOfSender = [sender]() {
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			if (player != s_LocalPlayer && s_PlayerStates[player] != PlayerState::NotJoined && s_PlayerGUIDs[player].g == sender) {
				return player;
			}
		}
		return static_cast<int>(Players::NoPlayer);
	};
	RakNet::RakNetGUID senderGUID;
	senderGUID.g = sender;

	// Each message only ever goes one way, from the joining machines to the host or from the host to them, so anything else is from a misbehaving machine and gets ignored.
	switch (data[0]) {
		case LockstepHello:
		case LockstepInput:
		case LockstepStateHash:
		case LockstepCaughtUp:
		case LockstepPause:
		case LockstepQuery:
			if (s_Role != Role::Host) {
				return;
			}
			break;
		default:
			if (s_Role != Role::Client || sender != s_HostGUID.g) {
				return;
			}
			break;
	}

	switch (data[0]) {
		case LockstepHello: {
			uint32_t protocolVersion = reader.Read<uint32_t>();
			std::string buildID = reader.ReadString();
			std::string scenario = reader.ReadString();
			// The game resolution is sent along, but they can differ, as everything the simulation lays out goes by a set resolution in a lockstep game. See FrameMan::GetSimUIResX().
			static_cast<void>(reader.Read<int32_t>());
			static_cast<void>(reader.Read<int32_t>());
			uint64_t rejoinToken = reader.Read<uint64_t>();
			std::string setupText = reader.ReadString();
			SimulationSetup setup;
			std::string rejection;
			if (!reader.IsValid() || protocolVersion != c_ProtocolVersion) {
				rejection = "It runs a different version of the lockstep protocol.";
			} else if (buildID != GetBuildID()) {
				rejection = "It runs a different build of the game (" + buildID + " here, " + GetBuildID() + " on the host), which could play out differently.";
			} else if (scenario != s_Scenario) {
				rejection = "It was started with different arguments.\nIt has:\n" + scenario + "The host has:\n" + s_Scenario;
			} else if (!SimulationSetup::FromString(setupText, setup)) {
				rejection = "It sent a broken description of how its game is set up.";
			} else if (std::string differences = setup.DescribeDifferences(SimulationSetup::GetLocal()); !differences.empty()) {
				rejection = "Its game is set up differently from the host's, which would make it play out differently. " + differences;
			} else if (playerOfSender() != Players::NoPlayer && s_PlayerStates[playerOfSender()] != PlayerState::Away) {
				rejection = "It has already joined.";
			}
			// Before the game starts, a machine takes a player nobody has joined as yet. After, it can only take the place of a player whose machine it is, coming back, as shown by the secret token that machine got when it joined.
			// That player may not even be away yet, when the machine crashed and came back before its old connection timed out.
			int freePlayer = Players::NoPlayer;
			for (int player = Players::PlayerOne; player < s_PlayerCount && freePlayer == Players::NoPlayer; ++player) {
				if (player == s_LocalPlayer) {
					continue;
				}
				if (s_Started ? (s_PlayerStates[player] != PlayerState::NotJoined && rejoinToken != 0 && TokensMatch(rejoinToken, s_PlayerRejoinTokens[player])) : s_PlayerStates[player] == PlayerState::NotJoined) {
					freePlayer = player;
				}
			}
			if (rejection.empty() && freePlayer == Players::NoPlayer) {
				rejection = s_Started ? "The game has already started, and only players who were in it can rejoin." : "The game is full.";
			}
			// The token goes over the network unencrypted, so rejoining also has to come from the IP address the player joined from, which someone who overheard the token can't easily do.
			std::string senderIPAddress = s_Peer->GetSystemAddressFromGuid(senderGUID).ToString(false);
			if (rejection.empty() && s_Started && s_PlayerIPAddresses[freePlayer] != senderIPAddress) {
				rejection = "That player joined from somewhere else, and can only rejoin from there.";
			}
			if (!rejection.empty()) {
				Send(MessageWriter(LockstepReject).WriteString(rejection), senderGUID);
				s_Peer->CloseConnection(senderGUID, true);
				g_ConsoleMan.PrintString("SYSTEM: Turned away a machine trying to join: " + rejection);
				break;
			}
			if (s_Started && s_PlayerStates[freePlayer] != PlayerState::Away && s_PlayerGUIDs[freePlayer] != senderGUID) {
				// The machine came back on a new connection while its old one hadn't timed out yet. The old one is done for, and so is any input it sent for later on.
				s_Peer->CloseConnection(s_PlayerGUIDs[freePlayer], false);
				for (auto& [inputSimUpdate, input]: s_Input) {
					if (inputSimUpdate > GetGameSimUpdate()) {
						input.Frames[freePlayer].reset();
					}
				}
			}
			s_PlayerGUIDs[freePlayer] = senderGUID;
			s_PlayerIPAddresses[freePlayer] = senderIPAddress;
			// A new token every time, so one can only be used to rejoin once.
			s_PlayerRejoinTokens[freePlayer] = MakeRejoinToken();
			Send(MessageWriter(LockstepWelcome).Write(static_cast<int32_t>(freePlayer)).Write(static_cast<int32_t>(s_PlayerCount)).Write(s_PlayerRejoinTokens[freePlayer]), senderGUID);
			if (s_Started) {
				RejoinPlayer(freePlayer);
			} else {
				s_PlayerStates[freePlayer] = PlayerState::Live;
				s_PlayerLiveFrom[freePlayer] = 1;
				g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(freePlayer + 1) + " joined.");
				std::cerr << "Lockstep: player " << freePlayer + 1 << " joined." << std::endl;
			}
			break;
		}
		case LockstepWelcome: {
			int32_t player = reader.Read<int32_t>();
			int32_t playerCount = reader.Read<int32_t>();
			uint64_t rejoinToken = reader.Read<uint64_t>();
			if (!reader.IsValid() || player < Players::PlayerOne || player >= playerCount || playerCount != s_PlayerCount) {
				Fail("The host sent a broken welcome.");
				break;
			}
			s_LocalPlayer = player;
			s_RejoinToken = rejoinToken;
			// Kept in a file too, so this machine can rejoin if it crashes or gets closed, by starting again the same way. Only this user can read it, as it lets whoever has it rejoin as this player.
			{
				std::string tokenFilePath = GetRejoinTokenFilePath();
				std::ofstream(tokenFilePath, std::ios::trunc).close();
				std::error_code ignored;
				std::filesystem::permissions(tokenFilePath, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write, std::filesystem::perm_options::replace, ignored);
				if (std::ofstream tokenFile(tokenFilePath, std::ios::trunc); tokenFile.is_open()) {
					tokenFile << s_HostAddress << "\n" << s_RejoinToken << "\n" << s_Scenario;
				}
			}
			std::cerr << "Lockstep: joined as player " << player + 1 << " of " << playerCount << "." << std::endl;
			break;
		}
		case LockstepReject:
			Fail("The host turned this machine away: " + reader.ReadString());
			break;
		case LockstepStart: {
			int32_t inputDelay = reader.Read<int32_t>();
			if (!reader.IsValid() || inputDelay < 1 || inputDelay > c_MaxSimUpdatesAhead) {
				Fail("The host sent a broken start.");
				break;
			}
			if (!s_Started && s_LocalPlayer != Players::NoPlayer) {
				s_InputDelay = inputDelay;
				StartGame(false);
			}
			break;
		}
		case LockstepRejoin: {
			int32_t inputDelay = reader.Read<int32_t>();
			int64_t historySimUpdates = reader.Read<int64_t>();
			if (!reader.IsValid() || inputDelay < 1 || inputDelay > c_MaxSimUpdatesAhead || historySimUpdates < 0 || historySimUpdates > c_MaxHistorySimUpdates) {
				Fail("The host sent a broken rejoin.");
				break;
			}
			if (!s_Started && s_LocalPlayer != Players::NoPlayer) {
				s_InputDelay = inputDelay;
				s_RejoinHistorySimUpdates = historySimUpdates;
				s_NextHistorySimUpdate = 1;
				s_CatchingUp = true;
				StartGame(true);
			}
			break;
		}
		case LockstepInputHistory: {
			int64_t firstSimUpdate = reader.Read<int64_t>();
			int32_t count = reader.Read<int32_t>();
			// The input to catch up with comes in order, and only as much of it as the host said there'd be.
			if (!reader.IsValid() || !s_CatchingUp || firstSimUpdate != s_NextHistorySimUpdate || count < 1 || count > c_InputHistoryChunkSize || firstSimUpdate + count - 1 > s_RejoinHistorySimUpdates) {
				Fail("The host sent broken input to catch up with.");
				break;
			}
			s_NextHistorySimUpdate = firstSimUpdate + count;
			for (int64_t simUpdate = firstSimUpdate; simUpdate < firstSimUpdate + count; ++simUpdate) {
				SimUpdateInput input;
				for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
					input.Frames[player] = reader.ReadFrame();
				}
				if (reader.IsValid() && simUpdate > GetGameSimUpdate()) {
					s_Input[simUpdate] = input;
				}
			}
			break;
		}
		case LockstepInput: {
			int64_t simUpdate = reader.Read<int64_t>();
			PlayerInputFrame frame = reader.ReadFrame();
			int player = playerOfSender();
			// Input only ever comes for the sim updates up to the input delay away from the one the machine is running, which can't be ahead of the host.
			// It's only used from when the player is playing, and the host has left it empty before that.
			if (reader.IsValid() && player != Players::NoPlayer && s_PlayerStates[player] == PlayerState::Live && simUpdate >= s_PlayerLiveFrom[player] && simUpdate > GetGameSimUpdate() && simUpdate <= GetGameSimUpdate() + s_PlayerInputDelays[player] + c_MaxSimUpdatesAhead) {
				s_Input[simUpdate].Frames[player] = frame;
			}
			break;
		}
		case LockstepSimUpdateInput: {
			int64_t simUpdate = reader.Read<int64_t>();
			SimUpdateInput input;
			for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
				input.Frames[player] = reader.ReadFrame();
			}
			// While catching up, input for the sim updates past the ones to catch up with already comes in, so those are taken too.
			// A paused machine takes the input for however long it stays paused, up to a day's worth, as it catches up with all of it afterwards.
			int64_t latestTaken = s_LocallyPaused ? GetGameSimUpdate() + c_MaxHistorySimUpdates : (s_CatchingUp ? std::max(GetGameSimUpdate(), s_RejoinHistorySimUpdates) : GetGameSimUpdate()) + c_MaxSimUpdatesAhead;
			if (reader.IsValid() && simUpdate > GetGameSimUpdate() && simUpdate <= latestTaken) {
				s_Input[simUpdate] = input;
			}
			break;
		}
		case LockstepStateHash: {
			int64_t simUpdate = reader.Read<int64_t>();
			DeterminismChecker::StateHashParts hash;
			for (uint64_t& part: hash) {
				part = reader.Read<uint64_t>();
			}
			int player = playerOfSender();
			if (reader.IsValid() && player != Players::NoPlayer && simUpdate <= GetGameSimUpdate() + c_MaxSimUpdatesAhead) {
				s_PlayerProgress[player] = std::max(s_PlayerProgress[player], simUpdate);
				// A machine that isn't playing right now, like one catching up, isn't checked, and its hashes from before it went away are stale.
				if (s_PlayerStates[player] == PlayerState::Live) {
					CheckRemoteStateHash(simUpdate, player, hash);
				}
			}
			break;
		}
		case LockstepCaughtUp: {
			int64_t simUpdate = reader.Read<int64_t>();
			int player = playerOfSender();
			if (reader.IsValid() && player != Players::NoPlayer && (s_PlayerStates[player] == PlayerState::CatchingUp || s_PlayerStates[player] == PlayerState::Paused) && simUpdate >= s_PlayerCatchUpFrom[player] && simUpdate <= GetGameSimUpdate()) {
				// The machine sends its input from the sim update the input delay after the next one it runs. If the host is already past that, it goes from the next one the host runs, and the machine's input for the ones in between goes unused.
				s_PlayerStates[player] = PlayerState::Live;
				s_PlayerLiveFrom[player] = std::max(simUpdate + 1 + s_PlayerInputDelays[player], GetGameSimUpdate() + 1);
				s_PlayerProgress[player] = std::max(s_PlayerProgress[player], simUpdate);
				g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(player + 1) + " caught up and is back in the game.");
				std::cerr << "Lockstep: player " << player + 1 << " caught up at sim update " << simUpdate << ", and plays again from sim update " << s_PlayerLiveFrom[player] << "." << std::endl;
			}
			break;
		}
		case LockstepQuery: {
			// Anyone can ask, as it's what lets them start the game the same way to join it. They disconnect once they have the answer.
			int joinedCount = static_cast<int>(std::count_if(s_PlayerStates.begin(), s_PlayerStates.begin() + s_PlayerCount, [](PlayerState state) { return state != PlayerState::NotJoined; }));
			Send(MessageWriter(LockstepScenarioInfo).Write(c_ProtocolVersion).WriteString(GetBuildID()).WriteString(s_Scenario).Write(static_cast<int32_t>(g_WindowMan.GetResX())).Write(static_cast<int32_t>(g_WindowMan.GetResY())).Write(static_cast<int32_t>(s_PlayerCount)).Write(static_cast<int32_t>(joinedCount)).Write(static_cast<uint8_t>(s_Started ? 1 : 0)).WriteString(SimulationSetup::GetLocal().ToString()), senderGUID);
			break;
		}
		case LockstepPause: {
			int player = playerOfSender();
			if (player != Players::NoPlayer && s_PlayerStates[player] == PlayerState::Live) {
				// The game goes on without them until they unpause and catch up.
				s_PlayerStates[player] = PlayerState::Paused;
				s_PlayerCatchUpFrom[player] = std::max<int64_t>(0, std::min(s_PlayerProgress[player], GetGameSimUpdate()));
				g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(player + 1) + " paused. The game goes on without them.");
				std::cerr << "Lockstep: player " << player + 1 << " paused." << std::endl;
			}
			break;
		}
		case LockstepResync: {
			int64_t simUpdate = reader.Read<int64_t>();
			std::string differences = reader.ReadString();
			// Said on the console too, so it's in the log if anything goes wrong after.
			g_ConsoleMan.PrintString("SYSTEM: This machine's game stopped matching the host's at sim update " + std::to_string(simUpdate) + ", in " + differences + ". Restarting to catch up again.");
			std::cerr << "Lockstep: this machine's game stopped matching the host's at sim update " << simUpdate << " in " << differences << ", so it's restarting to catch up again." << std::endl;
			Relaunch();
			break;
		}
		default:
			break;
	}
}

void LockstepSession::RejoinPlayer(int player) {
	s_PlayerStates[player] = PlayerState::CatchingUp;
	s_PlayerProgress[player] = 0;

	int64_t historySimUpdates = static_cast<int64_t>(s_InputHistory.size());
	s_PlayerCatchUpFrom[player] = historySimUpdates;
	Send(MessageWriter(LockstepRejoin).Write(static_cast<int32_t>(s_PlayerInputDelays[player])).Write(historySimUpdates), s_PlayerGUIDs[player]);
	for (int64_t firstSimUpdate = 1; firstSimUpdate <= historySimUpdates; firstSimUpdate += c_InputHistoryChunkSize) {
		int64_t count = std::min(c_InputHistoryChunkSize, historySimUpdates - firstSimUpdate + 1);
		MessageWriter message(LockstepInputHistory);
		message.Write(firstSimUpdate).Write(static_cast<int32_t>(count));
		for (int64_t simUpdate = firstSimUpdate; simUpdate < firstSimUpdate + count; ++simUpdate) {
			for (int otherPlayer = Players::PlayerOne; otherPlayer < s_PlayerCount; ++otherPlayer) {
				message.WriteFrame(s_InputHistory[simUpdate - 1][otherPlayer]);
			}
		}
		Send(message, s_PlayerGUIDs[player]);
	}
	g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(player + 1) + " rejoined, and is catching up.");
	std::cerr << "Lockstep: player " << player + 1 << " rejoined, catching up with " << historySimUpdates << " sim updates." << std::endl;
}

bool LockstepSession::ReadyForNextSimUpdate(bool due) {
	if (!IsActive()) {
		return true;
	}
	if (s_Failed || !s_Started) {
		return false;
	}

	int64_t nextSimUpdate = GetGameSimUpdate() + 1;
	if (s_Role == Role::Host) {
		// Players who aren't playing right now get no input, so the game goes on without waiting for them.
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			if (s_PlayerStates[player] != PlayerState::Live || nextSimUpdate < s_PlayerLiveFrom[player]) {
				std::optional<PlayerInputFrame>& frame = s_Input[nextSimUpdate].Frames[player];
				if (!frame.has_value()) {
					frame = PlayerInputFrame();
				}
			}
		}
	}

	auto input = s_Input.find(nextSimUpdate);
	bool ready = input != s_Input.end() && input->second.IsComplete(s_PlayerCount);
	if (ready) {
		if (s_WaitingSince >= 0 && !s_CatchingUp) {
			s_WaitedForInputMS += GetRealTimeMS() - s_WaitingSince;
		}
		s_WaitingSince = -1;
		if (s_GameStartRealTimeMS < 0 && !s_CatchingUp && due) {
			s_GameStartRealTimeMS = GetRealTimeMS();
			s_GameStartSimUpdate = nextSimUpdate;
		}
	} else {
		if (s_CatchingUp && nextSimUpdate > s_RejoinHistorySimUpdates) {
			// Ran through all the input the host had when this machine rejoined, and whatever came since, so it's caught up.
			s_CatchingUp = false;
			Send(MessageWriter(LockstepCaughtUp).Write(GetGameSimUpdate()), s_HostGUID);
			g_ConsoleMan.PrintString("SYSTEM: Caught up with the game.");
			std::cerr << "Lockstep: caught up at sim update " << GetGameSimUpdate() << "." << std::endl;
		}
		if (s_WaitingSince < 0 && due) {
			s_WaitingSince = GetRealTimeMS();
		}
		if (s_Role == Role::Client && s_HostLeft) {
			Fail("The host left the game.");
		}
	}
	return ready;
}

const PlayerInputFrame* LockstepSession::GetPredictionInput(int player) {
	// Only worth it with input delay enough to feel, which the host's never is.
	constexpr int minInputDelayToPredict = 2;
	if (!IsActive() || !s_Started || s_Failed || s_CatchingUp || player != s_LocalPlayer || s_InputDelay < minInputDelayToPredict || !s_LatestLocalInput) {
		return nullptr;
	}
	return &*s_LatestLocalInput;
}

PlayerInputFrame LockstepSession::GetLocalInput() {
	if (s_FuzzInput) {
		return InputReplay::GenerateFuzzInput(s_LocalPlayer);
	}
	// This machine's own input devices are set up as player one's, whichever player it plays as.
	return InputReplay::SampleRealInput(Players::PlayerOne);
}

void LockstepSession::BeginSimUpdate() {
	if (!IsActive() || !s_Started || s_Failed) {
		return;
	}
	int64_t simUpdate = GetGameSimUpdate();
	auto input = s_Input.find(simUpdate);
	RTEAssert(input != s_Input.end() && input->second.IsComplete(s_PlayerCount), "Running a lockstep sim update without everyone's input for it!");

	g_UInputMan.ClearVirtualPlayerInput();

	std::array<PlayerInputFrame, Players::MaxPlayerCount> frames{};
	for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
		frames[player] = *input->second.Frames[player];
	}

	if (s_Role == Role::Host) {
		RTEAssert(static_cast<int64_t>(s_InputHistory.size()) == simUpdate - 1, "The lockstep input history is missing sim updates!");
		s_InputHistory.push_back(frames);

		// This machine's input goes to the sim update the input delay away, by when it'll have got to everyone.
		s_LatestLocalInput = GetLocalInput();
		s_Input[simUpdate + s_InputDelay].Frames[s_LocalPlayer] = *s_LatestLocalInput;

		MessageWriter message(LockstepSimUpdateInput);
		message.Write(simUpdate);
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			message.WriteFrame(frames[player]);
		}
		Send(message, RakNet::UNASSIGNED_SYSTEM_ADDRESS, true);
	} else if (!s_CatchingUp) {
		// While catching up, this player's input was decided long ago, so there's none to send.
		s_LatestLocalInput = GetLocalInput();
		Send(MessageWriter(LockstepInput).Write(simUpdate + s_InputDelay).WriteFrame(*s_LatestLocalInput), s_HostGUID);
	}

	StateHasher inputHasher;
	for (int player = Players::PlayerOne; player < Players::MaxPlayerCount; ++player) {
		g_UInputMan.SetVirtualPlayerInput(player, frames[player]);
		frames[player].AddToHash(inputHasher);
	}
	DeterminismCheck("Player input", inputHasher.GetHash());

	s_Input.erase(input);
}

void LockstepSession::EndSimUpdate() {
	if (!IsActive() || !s_Started || s_Failed) {
		return;
	}
	g_UInputMan.ClearVirtualPlayerInput();

	int64_t simUpdate = GetGameSimUpdate();

	// For testing what happens when machines desync, without having to find a real cause of desyncs: the CCCP_LOCKSTEP_DESYNC_AT environment variable makes this machine's simulation diverge at that sim update.
	static const int64_t desyncAtSimUpdate = std::getenv("CCCP_LOCKSTEP_DESYNC_AT") ? std::atoll(std::getenv("CCCP_LOCKSTEP_DESYNC_AT")) : -1;
	if (simUpdate == desyncAtSimUpdate) {
		g_RandomGenerator.RandomNum<int>();
	}

	// For testing pausing in a headless run, which has no pause menu: the CCCP_LOCKSTEP_PAUSE_AT environment variable, as "<sim update>:<seconds>", pauses this machine's simulation at that sim update for that long, still keeping up with the network meanwhile.
	static const std::pair<int64_t, int64_t> pauseAt = []() {
		const char* setting = std::getenv("CCCP_LOCKSTEP_PAUSE_AT");
		if (!setting || !std::strchr(setting, ':')) {
			return std::make_pair<int64_t, int64_t>(-1, 0);
		}
		return std::make_pair<int64_t, int64_t>(std::atoll(setting), std::atoll(std::strchr(setting, ':') + 1));
	}();

	DeterminismChecker::StateHashParts hash = DeterminismChecker::ComputeSimStateHashParts(simUpdate % c_SceneLayerHashInterval == 0);
	s_LocalStateHashes[simUpdate] = hash;
	s_LocalStateHashes.erase(s_LocalStateHashes.begin(), s_LocalStateHashes.lower_bound(simUpdate - c_StateHashesKept));

	if (s_Role == Role::Client) {
		// A catching up machine only tells the host how far it's got now and then, as it runs through sim updates far faster than they'd be worth checking.
		if (!s_CatchingUp || simUpdate % c_CatchingUpStateHashInterval == 0) {
			MessageWriter message(LockstepStateHash);
			message.Write(simUpdate);
			for (uint64_t part: hash) {
				message.Write(part);
			}
			Send(message, s_HostGUID);
		}
		if (simUpdate == pauseAt.first) {
			OnLocalPause();
			int64_t resumeAt = GetRealTimeMS() + pauseAt.second * 1000;
			while (GetRealTimeMS() < resumeAt && !s_Failed) {
				Update();
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			OnLocalResume();
		}
	} else if (auto remoteHashes = s_RemoteStateHashes.find(simUpdate); remoteHashes != s_RemoteStateHashes.end()) {
		std::map<int, DeterminismChecker::StateHashParts> hashesToCheck = std::move(remoteHashes->second);
		s_RemoteStateHashes.erase(remoteHashes);
		for (const auto& [player, remoteHash]: hashesToCheck) {
			if (s_PlayerStates[player] == PlayerState::Live) {
				CheckRemoteStateHash(simUpdate, player, remoteHash);
			}
		}
	}
}

void LockstepSession::CheckRemoteStateHash(int64_t simUpdate, int player, const DeterminismChecker::StateHashParts& hash) {
	auto localHash = s_LocalStateHashes.find(simUpdate);
	if (localHash == s_LocalStateHashes.end()) {
		// The host hasn't got to this sim update yet, so it gets checked when it does. Anything too old to check is just dropped, and so is anything too far ahead to be real, as the other machines can't get ahead of the host.
		if (simUpdate > GetGameSimUpdate() && simUpdate <= GetGameSimUpdate() + c_MaxSimUpdatesAhead) {
			s_RemoteStateHashes[simUpdate][player] = hash;
		}
		return;
	}
	if (localHash->second != hash) {
		ResyncPlayer(player, simUpdate, DeterminismChecker::DescribeStateHashPartDifferences(localHash->second, hash));
	}
}

void LockstepSession::ResyncPlayer(int player, int64_t simUpdate, const std::string& differences) {
	// A machine that keeps desyncing has something that keeps it from playing out the same, which catching up again won't fix.
	int64_t now = GetRealTimeMS();
	std::vector<int64_t>& resyncTimes = s_PlayerResyncTimes[player];
	std::erase_if(resyncTimes, [now](int64_t resyncTime) { return now - resyncTime > c_ResyncWindowMS; });
	resyncTimes.push_back(now);
	if (static_cast<int>(resyncTimes.size()) > c_MaxResyncs) {
		// Catching up again won't fix whatever keeps it from playing out the same, so it's dropped from the game for good, and the others play on.
		g_ConsoleMan.PrintString("ERROR: Player " + std::to_string(player + 1) + "'s game keeps desyncing from the host's, most recently at sim update " + std::to_string(simUpdate) + " in " + differences + ", so they're out of the game.");
		std::cerr << "Lockstep: player " << player + 1 << " keeps desyncing, dropping them from the game." << std::endl;
		s_PlayerStates[player] = PlayerState::Away;
		s_PlayerRejoinTokens[player] = 0;
		s_Peer->CloseConnection(s_PlayerGUIDs[player], true);
		for (auto& [inputSimUpdate, input]: s_Input) {
			if (inputSimUpdate > GetGameSimUpdate()) {
				input.Frames[player].reset();
			}
		}
		return;
	}

	g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(player + 1) + "'s game stopped matching the host's at sim update " + std::to_string(simUpdate) + ", in " + differences + ". They're restarting to catch up again.");
	std::cerr << "Lockstep: player " << player + 1 << " desynced at sim update " << simUpdate << " in " << differences << ", having them restart and catch up." << std::endl;
	Send(MessageWriter(LockstepResync).Write(simUpdate).WriteString(differences), s_PlayerGUIDs[player]);

	// The game goes on without them until they're back. Whatever input of theirs came in for later on is dropped, as it's from a game that went wrong.
	s_PlayerStates[player] = PlayerState::Away;
	for (auto& [inputSimUpdate, input]: s_Input) {
		if (inputSimUpdate > GetGameSimUpdate()) {
			input.Frames[player].reset();
		}
	}
	for (auto& [hashSimUpdate, hashes]: s_RemoteStateHashes) {
		hashes.erase(player);
	}
}

void LockstepSession::OnLocalPause() {
	if (!IsActive() || !s_Started || s_Failed || s_LocallyPaused) {
		return;
	}
	s_LocallyPaused = true;
	if (s_Role == Role::Client) {
		Send(MessageWriter(LockstepPause), s_HostGUID);
		std::cerr << "Lockstep: paused, the others play on." << std::endl;
	}
}

void LockstepSession::OnLocalResume() {
	if (!IsActive() || !s_Started || s_Failed || !s_LocallyPaused) {
		return;
	}
	s_LocallyPaused = false;
	if (s_Role == Role::Client) {
		// Catch up with what the others played meanwhile, the same way as after rejoining. It's caught up once it runs out of input from the host.
		s_CatchingUp = true;
		s_RejoinHistorySimUpdates = s_Input.empty() ? GetGameSimUpdate() : s_Input.rbegin()->first;
		std::cerr << "Lockstep: unpaused, catching up." << std::endl;
	}
}

void LockstepSession::Relaunch() {
	if (s_RelaunchCommand.empty()) {
		Fail("This machine's game stopped matching the host's, and it can't restart to catch up again.");
		return;
	}
	// Leave right away so the host knows, bring the rejoin token along, and don't desync on purpose again when testing.
	SendDelayedMessages();
	s_Peer->Shutdown(300);
	s_JoinConnector.Stop();
	s_Peer->DetachPlugin(&s_HostNatPunchthroughClient);
	RakNet::RakPeerInterface::DestroyInstance(s_Peer);
	s_Peer = nullptr;
	std::string rejoinToken = std::to_string(s_RejoinToken);
#ifdef _WIN32
	_putenv_s("CCCP_LOCKSTEP_DESYNC_AT", "");
	_putenv_s("CCCP_LOCKSTEP_REJOIN_TOKEN", rejoinToken.c_str());
#else
	unsetenv("CCCP_LOCKSTEP_DESYNC_AT");
	setenv("CCCP_LOCKSTEP_REJOIN_TOKEN", rejoinToken.c_str(), 1);
#endif
	std::cerr << std::flush;

	std::string error = ExecuteCommandLine(s_RelaunchCommand);
	s_Role = Role::None;
	Fail("This machine's game stopped matching the host's, and restarting to catch up again failed: " + error);
}

std::string LockstepSession::ExecuteCommandLine(std::vector<std::string> commandLine) {
	if (commandLine.empty()) {
		return "There's no program to restart.";
	}
	std::cerr << std::flush;
	std::vector<std::string> relaunchArguments = std::move(commandLine);
#ifdef _WIN32
	// The program's own path, rather than the first argument it was started with, which may not be a path to it that works from here, or at all once it's been restarted once.
	std::string programPath = relaunchArguments[0];
	if (char* fullProgramPath = nullptr; _get_pgmptr(&fullProgramPath) == 0 && fullProgramPath && fullProgramPath[0] != '\0') {
		programPath = fullProgramPath;
	}
	relaunchArguments[0] = programPath;
	// _execv joins the arguments together with spaces, without quoting them, so ones with spaces in them, like "Dummy Assault" or the program's path, "Cortex Command.exe", get quoted here the way the C runtime splits them up again.
	// The program's path too, or the restarted program would get its first argument cut off at the space, and couldn't restart itself again.
	for (size_t i = 0; i < relaunchArguments.size(); ++i) {
		const std::string& argument = relaunchArguments[i];
		if (!argument.empty() && argument.find_first_of(" \t\"") == std::string::npos) {
			continue;
		}
		std::string quoted = "\"";
		size_t backslashes = 0;
		for (char character: argument) {
			if (character == '\\') {
				++backslashes;
			} else if (character == '"') {
				// The backslashes before a quote are already in, and they have to come out doubled, plus one more to escape the quote.
				quoted.append(backslashes + 1, '\\');
				backslashes = 0;
			} else {
				backslashes = 0;
			}
			quoted += character;
		}
		// Backslashes right before the closing quote have to come out doubled too.
		quoted.append(backslashes, '\\');
		quoted += "\"";
		relaunchArguments[i] = quoted;
	}
#endif
	std::vector<char*> arguments;
	for (std::string& argument: relaunchArguments) {
		arguments.push_back(argument.data());
	}
	arguments.push_back(nullptr);
#ifdef _WIN32
	_execv(programPath.c_str(), arguments.data());
#else
	execv(arguments[0], arguments.data());
#endif
	// The exec functions only return when they fail.
	return std::string("Couldn't restart the game: ") + std::strerror(errno);
}

std::string LockstepSession::RelaunchWithArguments(const std::vector<std::string>& arguments) {
	if (s_RelaunchCommand.empty()) {
		return "Don't know how this program was started, to restart it.";
	}
	if (s_Peer) {
		SendDelayedMessages();
		s_Peer->Shutdown(300);
		s_JoinConnector.Stop();
		s_Peer->DetachPlugin(&s_HostNatPunchthroughClient);
		RakNet::RakPeerInterface::DestroyInstance(s_Peer);
		s_Peer = nullptr;
		s_Role = Role::None;
	}
	std::vector<std::string> commandLine = {s_RelaunchCommand.front()};
	commandLine.insert(commandLine.end(), arguments.begin(), arguments.end());
	return ExecuteCommandLine(std::move(commandLine));
}

LockstepSession::LobbyInfo LockstepSession::GetLobbyInfo() {
	LobbyInfo info;
	info.IsHost = s_Role == Role::Host;
	info.GameCode = s_GameCode;
	info.RendezvousStatus = s_RendezvousStatus;
	info.Started = s_Started;
	info.PlayerCount = s_PlayerCount;
	info.LocalPlayer = s_LocalPlayer;
	if (s_Role == Role::Host) {
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			switch (s_PlayerStates[player]) {
				case PlayerState::NotJoined: info.PlayerStatuses.emplace_back("waiting to join"); break;
				case PlayerState::Live: info.PlayerStatuses.emplace_back(player == s_LocalPlayer ? "you, the host" : "joined"); break;
				case PlayerState::Away: info.PlayerStatuses.emplace_back("away"); break;
				case PlayerState::Paused: info.PlayerStatuses.emplace_back("paused"); break;
				case PlayerState::CatchingUp: info.PlayerStatuses.emplace_back("catching up"); break;
			}
		}
		if (s_Peer) {
			for (unsigned index = 0; index < s_Peer->GetNumberOfAddresses(); ++index) {
				std::string address = s_Peer->GetLocalIP(index);
				if (!address.empty() && address != "127.0.0.1" && address.find(':') == std::string::npos) {
					info.JoinAddresses.emplace_back(address + ":" + std::to_string(s_Port));
				}
			}
		}
	}
	return info;
}

namespace {
	RakNet::RakPeerInterface* s_QueryPeer = nullptr; //!< The RakNet peer asking a host about its game, before joining it.
	int64_t s_QueryGiveUpAt = 0; //!< When to give up on the host answering, in real time milliseconds.

	void StopScenarioQuery() {
		s_QueryConnector.Stop();
		if (s_QueryPeer) {
			s_QueryPeer->Shutdown(100);
			RakNet::RakPeerInterface::DestroyInstance(s_QueryPeer);
			s_QueryPeer = nullptr;
		}
	}
} // namespace

bool LockstepSession::StartScenarioQuery(const std::string& hostAddress, unsigned short port) {
	StopScenarioQuery();
	s_QueryPeer = RakNet::RakPeerInterface::GetInstance();
	RakNet::SocketDescriptor socketDescriptor;
	socketDescriptor.socketFamily = AF_INET;
	if (s_QueryPeer->Startup(1, &socketDescriptor, 1) != RakNet::RAKNET_STARTED || s_QueryPeer->Connect(hostAddress.c_str(), port, nullptr, 0) != RakNet::CONNECTION_ATTEMPT_STARTED) {
		StopScenarioQuery();
		return false;
	}
	s_QueryGiveUpAt = GetRealTimeMS() + 10000;
	return true;
}

bool LockstepSession::StartScenarioQueryByCode(const std::string& gameCode, const std::string& rendezvousServer) {
	StopScenarioQuery();
	s_QueryPeer = RakNet::RakPeerInterface::GetInstance();
	RakNet::SocketDescriptor socketDescriptor;
	socketDescriptor.socketFamily = AF_INET;
	if (s_QueryPeer->Startup(2, &socketDescriptor, 1) != RakNet::RAKNET_STARTED || !s_QueryConnector.Start(s_QueryPeer, rendezvousServer, gameCode)) {
		StopScenarioQuery();
		return false;
	}
	// Getting through NATs takes a while longer.
	s_QueryGiveUpAt = GetRealTimeMS() + 20000;
	return true;
}

int LockstepSession::PollScenarioQuery(ScenarioInfo& info, std::string& error) {
	if (!s_QueryPeer) {
		error = "Not asking a host about its game.";
		return -1;
	}
	for (RakNet::Packet* packet = s_QueryPeer->Receive(); packet; s_QueryPeer->DeallocatePacket(packet), packet = s_QueryPeer->Receive()) {
		if (s_QueryConnector.HandlePacket(packet)) {
			if (s_QueryConnector.GetState() == RendezvousConnector::State::Failed) {
				error = s_QueryConnector.GetError();
				s_QueryPeer->DeallocatePacket(packet);
				StopScenarioQuery();
				return -1;
			}
			continue;
		}
		switch (packet->data[0]) {
			case ID_CONNECTION_REQUEST_ACCEPTED: {
				std::string query = MessageWriter(LockstepQuery).GetData();
				s_QueryPeer->Send(query.data(), static_cast<int>(query.size()), HIGH_PRIORITY, RELIABLE_ORDERED, 0, packet->guid, false);
				break;
			}
			case ID_CONNECTION_ATTEMPT_FAILED:
			case ID_NO_FREE_INCOMING_CONNECTIONS:
			case ID_DISCONNECTION_NOTIFICATION:
			case ID_CONNECTION_LOST:
				error = packet->data[0] == ID_NO_FREE_INCOMING_CONNECTIONS ? "The host has no room for more connections." : "Couldn't reach the host.";
				s_QueryPeer->DeallocatePacket(packet);
				StopScenarioQuery();
				return -1;
			case LockstepScenarioInfo: {
				MessageReader reader(packet->data, packet->length);
				uint32_t protocolVersion = reader.Read<uint32_t>();
				std::string buildID = reader.ReadString();
				info.Scenario = reader.ReadString();
				int32_t resX = reader.Read<int32_t>();
				int32_t resY = reader.Read<int32_t>();
				info.PlayerCount = reader.Read<int32_t>();
				info.JoinedCount = reader.Read<int32_t>();
				info.Started = reader.Read<uint8_t>() != 0;
				std::string setupText = reader.ReadString();
				if (!reader.IsValid() || protocolVersion != c_ProtocolVersion) {
					info.Incompatibility = "The host runs a different version of the game.";
				} else if (buildID != GetBuildID()) {
					info.Incompatibility = "The host runs a different build of the game (" + buildID + ", this is " + GetBuildID() + "). Everyone has to play the same release on the same OS.";
				} else if (!SimulationSetup::FromString(setupText, info.Setup)) {
					info.Incompatibility = "The host sent a broken description of how its game is set up.";
				}
				// The game resolutions can differ, as everything the simulation lays out goes by a set resolution in a lockstep game. See FrameMan::GetSimUIResX().
				static_cast<void>(resX);
				static_cast<void>(resY);
				info.Compatible = info.Incompatibility.empty();
				s_QueryPeer->DeallocatePacket(packet);
				StopScenarioQuery();
				return 1;
			}
			default:
				break;
		}
	}
	if (GetRealTimeMS() > s_QueryGiveUpAt) {
		error = "The host didn't answer.";
		StopScenarioQuery();
		return -1;
	}
	return 0;
}

std::string LockstepSession::GetStatusText() {
	if (!IsActive() || s_Failed) {
		return "";
	}
	if (!s_Started) {
		if (s_Role == Role::Host) {
			int joined = static_cast<int>(std::count(s_PlayerStates.begin(), s_PlayerStates.begin() + s_PlayerCount, PlayerState::Live));
			return "Waiting for players to join: " + std::to_string(joined) + " of " + std::to_string(s_PlayerCount) + ".";
		}
		return s_LocalPlayer == Players::NoPlayer ? "Connecting to the host..." : "Waiting for the other players to join...";
	}
	if (s_CatchingUp) {
		return "Catching up with the game: " + std::to_string(GetGameSimUpdate()) + " of " + std::to_string(std::max(s_RejoinHistorySimUpdates, GetGameSimUpdate())) + "...";
	}
	std::string status;
	if (s_Role == Role::Host) {
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			if (s_PlayerStates[player] == PlayerState::Away) {
				status += "Player " + std::to_string(player + 1) + " is away. ";
			} else if (s_PlayerStates[player] == PlayerState::Paused) {
				status += "Player " + std::to_string(player + 1) + " paused. ";
			} else if (s_PlayerStates[player] == PlayerState::CatchingUp) {
				status += "Player " + std::to_string(player + 1) + " is catching up (" + std::to_string(s_PlayerProgress[player]) + " of " + std::to_string(GetGameSimUpdate()) + "). ";
			}
		}
	}
	// Short waits are just the network doing its thing, and not worth showing.
	if (s_WaitingSince >= 0 && GetRealTimeMS() - s_WaitingSince >= 500) {
		if (s_Role == Role::Client) {
			status += "Waiting for the host...";
		} else {
			std::string waitingFor;
			auto input = s_Input.find(GetGameSimUpdate() + 1);
			for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
				if (input == s_Input.end() || !input->second.Frames[player].has_value()) {
					waitingFor += (waitingFor.empty() ? "" : ", ") + std::to_string(player + 1);
				}
			}
			status += "Waiting for player " + waitingFor + "...";
		}
	}
	return status;
}

void LockstepSession::Fail(const std::string& message) {
	if (s_Failed) {
		return;
	}
	s_Failed = true;
	std::cerr << "Lockstep game failed: " << message << std::endl;
	g_ConsoleMan.PrintString("ERROR: " + message);
	g_UInputMan.ClearVirtualPlayerInput();
	// A game started from the menu goes back to it, to say what went wrong, rather than just quitting. That only returns if restarting fails.
	if (s_LaunchedFromMenu && !System::IsInHeadlessMode()) {
		RelaunchWithArguments({"-lockstep-error", message});
	}
	System::SetQuit(true);
}

void LockstepSession::Stop() {
	if (!s_Peer) {
		return;
	}
	if (s_Role == Role::Host && s_Started && !s_Failed) {
		// The others are a little behind, and may be catching up, so give them a while to get through all the input sent to them before leaving, or they'd be left waiting for input that never comes.
		int64_t finalSimUpdate = GetGameSimUpdate();
		int64_t giveUpAt = GetRealTimeMS() + c_HostStopWaitMS;
		while (GetRealTimeMS() < giveUpAt && !s_Failed) {
			Update();
			bool everyoneDone = true;
			for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
				if (player != s_LocalPlayer && (s_PlayerStates[player] == PlayerState::Live || s_PlayerStates[player] == PlayerState::CatchingUp) && s_PlayerProgress[player] < finalSimUpdate) {
					everyoneDone = false;
				}
			}
			if (everyoneDone) {
				break;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	}
	if (s_GameStartRealTimeMS >= 0) {
		// How fast the game went, as it should go at 60 sim updates a second, and anything slower is from waiting on the network or the machine being too slow.
		double seconds = static_cast<double>(GetRealTimeMS() - s_GameStartRealTimeMS) / 1000.0;
		int64_t simUpdates = GetGameSimUpdate() - s_GameStartSimUpdate;
		if (seconds > 0) {
			std::cerr << "Lockstep: played " << simUpdates << " sim updates in " << seconds << " seconds, " << static_cast<double>(simUpdates) / seconds << " a second, having waited on the network for " << static_cast<double>(s_WaitedForInputMS) / 1000.0 << " seconds, with an input delay of " << s_InputDelay << ". Frames with 0, 1, 2 and more sim updates: " << s_FramesBySimUpdates[0] << ", " << s_FramesBySimUpdates[1] << ", " << s_FramesBySimUpdates[2] << ", " << s_FramesBySimUpdates[3] << "." << std::endl;
		}
	}
	g_TimerMan.SetKeepUpWithRealTime(false);
	SendDelayedMessages();
	s_Peer->Shutdown(s_Role == Role::Host ? 1000 : 300);
	s_JoinConnector.Stop();
	s_Peer->DetachPlugin(&s_HostNatPunchthroughClient);
	RakNet::RakPeerInterface::DestroyInstance(s_Peer);
	s_Peer = nullptr;
	s_Role = Role::None;
}
