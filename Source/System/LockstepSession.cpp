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

#include <chrono>
#include <cmath>
#include <deque>
#include <iostream>
#include <sstream>
#include <thread>

// RakNet comes last, since it includes Windows.h, whose macros clash with names in our headers.
#include "RakPeerInterface.h"
#include "MessageIdentifiers.h"
#undef GetClassName

using namespace RTE;

LockstepSession::Role LockstepSession::s_Role = Role::None;
bool LockstepSession::s_Failed = false;
bool LockstepSession::s_Started = false;
int LockstepSession::s_PlayerCount = 1;
int LockstepSession::s_LocalPlayer = Players::NoPlayer;
int LockstepSession::s_InputDelay = LockstepSession::c_AutomaticInputDelay;
std::string LockstepSession::s_Scenario;
int64_t LockstepSession::s_StartSimUpdate = 0;
bool LockstepSession::s_FuzzInput = false;
std::map<int64_t, LockstepSession::SimUpdateInput> LockstepSession::s_Input;
std::map<int64_t, uint64_t> LockstepSession::s_LocalStateHashes;
std::map<int64_t, std::map<int, uint64_t>> LockstepSession::s_RemoteStateHashes;
int64_t LockstepSession::s_WaitingSince = -1;

namespace {
	/// The messages sent between the machines of a lockstep game. They come after the ones the old network multiplayer uses.
	enum LockstepMessageID : unsigned char {
		LockstepHello = ID_USER_PACKET_ENUM + 100, //!< A joining machine introduces itself to the host: protocol version, build ID, scenario, game resolution.
		LockstepWelcome, //!< The host lets a joining machine in: its player and the player count.
		LockstepReject, //!< The host turns a joining machine away: why.
		LockstepStart, //!< The host starts the game, as every player has joined: the input delay.
		LockstepInput, //!< A joining machine's input for a sim update: the sim update, the input frame.
		LockstepSimUpdateInput, //!< The host sends everyone's input for a sim update: the sim update, an input frame for each player.
		LockstepStateHash, //!< A joining machine's simulation state hash after a sim update: the sim update, the hash.
		LockstepDesync //!< The host tells everyone a machine desynced: the sim update, the player.
	};
	static_assert(ID_USER_PACKET_ENUM + 100 + 7 <= 255, "Lockstep message IDs don't fit in a byte!");

	constexpr uint32_t c_ProtocolVersion = 2; //!< Changes whenever the messages or the input frames change.
	constexpr int64_t c_SceneLayerHashInterval = 300; //!< How many sim updates to go between including the scene's layers in the state hash, as they're big.
	constexpr int64_t c_StateHashesKept = 600; //!< How many sim updates' worth of this machine's state hashes to keep, for checking the others' against.
	constexpr int64_t c_MaxSimUpdatesAhead = 600; //!< How far past the sim update being run anything sent in is taken. Nothing a well-behaved machine sends gets near it, and it keeps a misbehaving one from filling up memory.

	RakNet::RakPeerInterface* s_Peer = nullptr; //!< This machine's RakNet peer.
	RakNet::RakNetGUID s_HostGUID; //!< The host, for a joining machine.
	std::array<RakNet::RakNetGUID, Players::MaxPlayerCount> s_PlayerGUIDs; //!< The machine each player plays from, for the host.
	std::array<bool, Players::MaxPlayerCount> s_PlayerJoined{}; //!< Whether each player has joined, for the host.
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
	std::deque<DelayedMessage> s_DelayedMessages; //!< Messages held back to simulate network latency, in the order they were sent.

	/// For testing how the game copes with the latency of playing over the internet, on one machine: the CCCP_LOCKSTEP_SIMULATED_LATENCY_MS environment variable holds back every message this machine sends for that long.
	/// @return The latency to simulate, in milliseconds.
	int64_t GetSimulatedLatencyMS() {
		static const int64_t simulatedLatency = std::getenv("CCCP_LOCKSTEP_SIMULATED_LATENCY_MS") ? std::atoll(std::getenv("CCCP_LOCKSTEP_SIMULATED_LATENCY_MS")) : 0;
		return simulatedLatency;
	}

	void SendNow(const std::string& data, const RakNet::AddressOrGUID& to, bool broadcast) {
		s_Peer->Send(data.data(), static_cast<int>(data.size()), HIGH_PRIORITY, RELIABLE_ORDERED, 0, to, broadcast);
	}

	/// Sends the messages held back to simulate latency whose time has come, or all of them.
	/// @param all Whether to send all of them, whether their time has come or not.
	void SendDelayedMessages(bool all) {
		int64_t now = GetRealTimeMS();
		while (!s_DelayedMessages.empty() && (all || s_DelayedMessages.front().SendAt <= now)) {
			const DelayedMessage& message = s_DelayedMessages.front();
			SendNow(message.Data, message.To, message.Broadcast);
			s_DelayedMessages.pop_front();
		}
	}

	/// Sends a message reliably and in order.
	/// @param message The message.
	/// @param to Who to send it to, or everyone when broadcasting.
	/// @param broadcast Whether to send it to everyone connected.
	void Send(const MessageWriter& message, const RakNet::AddressOrGUID& to, bool broadcast = false) {
		if (GetSimulatedLatencyMS() > 0) {
			s_DelayedMessages.push_back({GetRealTimeMS() + GetSimulatedLatencyMS(), message.GetData(), to, broadcast});
		} else {
			SendNow(message.GetData(), to, broadcast);
		}
	}
} // namespace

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

void LockstepSession::StartHosting(unsigned short port, int playerCount, int inputDelay, const std::string& scenario) {
	s_PlayerCount = std::clamp(playerCount, 1, static_cast<int>(Players::MaxPlayerCount));
	s_InputDelay = inputDelay == c_AutomaticInputDelay ? c_AutomaticInputDelay : std::max(1, inputDelay);
	s_Scenario = scenario;
	s_LocalPlayer = Players::PlayerOne;
	s_PlayerJoined.fill(false);
	s_PlayerJoined[Players::PlayerOne] = true;

	s_Peer = RakNet::RakPeerInterface::GetInstance();
	RakNet::SocketDescriptor socketDescriptor(port, nullptr);
	socketDescriptor.socketFamily = AF_INET;
	if (s_Peer->Startup(Players::MaxPlayerCount, &socketDescriptor, 1) != RakNet::RAKNET_STARTED) {
		// This happens before there are any managers around to report through.
		RTEError::ShowMessageBox("Failed to start hosting a lockstep game on port " + std::to_string(port) + "!");
		std::exit(EXIT_FAILURE);
	}
	s_Peer->SetMaximumIncomingConnections(static_cast<unsigned short>(s_PlayerCount - 1));
	s_Role = Role::Host;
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
	std::cerr << "Lockstep: joining " << hostAddress << ":" << port << "." << std::endl;
}

void LockstepSession::SetFuzzInputSeed(uint32_t seed) {
	s_FuzzInput = true;
	InputReplay::SetFuzzInputSeed(seed);
}

int64_t LockstepSession::GetGameSimUpdate() {
	return g_TimerMan.GetSimUpdateCount() - s_StartSimUpdate;
}

void LockstepSession::StartGame() {
	if (s_Role == Role::Host && s_InputDelay == c_AutomaticInputDelay) {
		// Input has to get to the host and back out to everyone before it's needed, which takes the round trip time of the slowest connection, plus some leeway for the time between sim updates and the ping varying.
		int worstPing = 0;
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			if (player != s_LocalPlayer) {
				worstPing = std::max(worstPing, s_Peer->GetAveragePing(s_PlayerGUIDs[player]));
			}
		}
		constexpr double simUpdateMS = 1000.0 / 60.0;
		s_InputDelay = std::clamp(static_cast<int>(std::ceil((worstPing + 16) / simUpdateMS)), 2, 30);
		std::cerr << "Lockstep: the worst ping is " << worstPing << " ms, so the input delay is " << s_InputDelay << " sim updates." << std::endl;
	}
	s_Started = true;
	s_StartSimUpdate = g_TimerMan.GetSimUpdateCount();
	// Nobody could have sent input for the sim updates before the input delay is up, so everyone starts out with none for them.
	for (int64_t simUpdate = 1; simUpdate <= s_InputDelay; ++simUpdate) {
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			s_Input[simUpdate].Frames[player] = PlayerInputFrame();
		}
	}
	if (s_Role == Role::Host) {
		Send(MessageWriter(LockstepStart).Write(static_cast<int32_t>(s_InputDelay)), RakNet::UNASSIGNED_SYSTEM_ADDRESS, true);
	}
	g_ConsoleMan.PrintString("SYSTEM: The lockstep game has started, playing as player " + std::to_string(s_LocalPlayer + 1) + " of " + std::to_string(s_PlayerCount) + ".");
	std::cerr << "Lockstep: the game has started, playing as player " << s_LocalPlayer + 1 << " of " << s_PlayerCount << "." << std::endl;
}

void LockstepSession::Update() {
	if (!IsActive() || !s_Peer) {
		return;
	}

	SendDelayedMessages(false);

	for (RakNet::Packet* packet = s_Peer->Receive(); packet && !s_Failed; s_Peer->DeallocatePacket(packet), packet = s_Peer->Receive()) {
		switch (packet->data[0]) {
			case ID_CONNECTION_REQUEST_ACCEPTED:
				if (s_Role == Role::Client) {
					s_HostGUID = packet->guid;
					Send(MessageWriter(LockstepHello).Write(c_ProtocolVersion).WriteString(GetBuildID()).WriteString(s_Scenario).Write(static_cast<int32_t>(g_WindowMan.GetResX())).Write(static_cast<int32_t>(g_WindowMan.GetResY())), s_HostGUID);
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
					s_HostLeft = true;
				} else {
					for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
						if (s_PlayerJoined[player] && player != s_LocalPlayer && s_PlayerGUIDs[player] == packet->guid) {
							Fail("Player " + std::to_string(player + 1) + " left the game.");
						}
					}
				}
				break;
			default:
				if (packet->data[0] >= LockstepHello && packet->data[0] <= LockstepDesync) {
					HandleMessage(packet->data, packet->length, packet->guid.g);
				}
				break;
		}
	}

	if (s_Role == Role::Host && !s_Started && !s_Failed && std::all_of(s_PlayerJoined.begin(), s_PlayerJoined.begin() + s_PlayerCount, [](bool joined) { return joined; })) {
		StartGame();
	}

	// Waiting for input is all a headless run does then, which doesn't need to take a whole CPU core.
	if (System::IsInHeadlessMode() && !s_Failed && (!s_Started || !ReadyForNextSimUpdate())) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
}

void LockstepSession::HandleMessage(const unsigned char* data, size_t size, uint64_t sender) {
	MessageReader reader(data, size);

	auto playerOfSender = [sender]() {
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			if (s_PlayerJoined[player] && player != s_LocalPlayer && s_PlayerGUIDs[player].g == sender) {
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
			int32_t resX = reader.Read<int32_t>();
			int32_t resY = reader.Read<int32_t>();
			std::string rejection;
			if (!reader.IsValid() || protocolVersion != c_ProtocolVersion) {
				rejection = "It runs a different version of the lockstep protocol.";
			} else if (buildID != GetBuildID()) {
				rejection = "It runs a different build of the game (" + buildID + " here, " + GetBuildID() + " on the host), which could play out differently.";
			} else if (scenario != s_Scenario) {
				rejection = "It was started with different arguments.\nIt has:\n" + scenario + "The host has:\n" + s_Scenario;
			} else if (resX != g_WindowMan.GetResX() || resY != g_WindowMan.GetResY()) {
				// Menus like the buy menu are laid out by the game resolution, and what a mouse click hits has to be the same everywhere. The window can still be scaled up differently.
				rejection = "Its game resolution is " + std::to_string(resX) + "x" + std::to_string(resY) + ", but the host's is " + std::to_string(g_WindowMan.GetResX()) + "x" + std::to_string(g_WindowMan.GetResY()) + ". Everyone has to play at the same game resolution.";
			} else if (s_Started) {
				rejection = "The game has already started.";
			} else if (playerOfSender() != Players::NoPlayer) {
				rejection = "It has already joined.";
			}
			int freePlayer = Players::NoPlayer;
			for (int player = Players::PlayerOne; player < s_PlayerCount && freePlayer == Players::NoPlayer; ++player) {
				if (!s_PlayerJoined[player]) {
					freePlayer = player;
				}
			}
			if (rejection.empty() && freePlayer == Players::NoPlayer) {
				rejection = "The game is full.";
			}
			if (!rejection.empty()) {
				Send(MessageWriter(LockstepReject).WriteString(rejection), senderGUID);
				s_Peer->CloseConnection(senderGUID, true);
				g_ConsoleMan.PrintString("SYSTEM: Turned away a machine trying to join: " + rejection);
				break;
			}
			s_PlayerJoined[freePlayer] = true;
			s_PlayerGUIDs[freePlayer] = senderGUID;
			Send(MessageWriter(LockstepWelcome).Write(static_cast<int32_t>(freePlayer)).Write(static_cast<int32_t>(s_PlayerCount)), senderGUID);
			g_ConsoleMan.PrintString("SYSTEM: Player " + std::to_string(freePlayer + 1) + " joined.");
			std::cerr << "Lockstep: player " << freePlayer + 1 << " joined." << std::endl;
			break;
		}
		case LockstepWelcome: {
			int32_t player = reader.Read<int32_t>();
			int32_t playerCount = reader.Read<int32_t>();
			if (!reader.IsValid() || player < Players::PlayerOne || player >= playerCount || playerCount != s_PlayerCount) {
				Fail("The host sent a broken welcome.");
				break;
			}
			s_LocalPlayer = player;
			std::cerr << "Lockstep: joined as player " << player + 1 << " of " << playerCount << ", waiting for the others." << std::endl;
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
			if (s_Role == Role::Client && !s_Started && s_LocalPlayer != Players::NoPlayer) {
				s_InputDelay = inputDelay;
				StartGame();
			}
			break;
		}
		case LockstepInput: {
			int64_t simUpdate = reader.Read<int64_t>();
			PlayerInputFrame frame = reader.ReadFrame();
			int player = playerOfSender();
			// Input only ever comes for the sim updates up to the input delay away from the one the machine is running, which can't be ahead of the host.
			if (reader.IsValid() && player != Players::NoPlayer && simUpdate > GetGameSimUpdate() && simUpdate <= GetGameSimUpdate() + s_InputDelay + c_MaxSimUpdatesAhead) {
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
			if (reader.IsValid() && simUpdate > GetGameSimUpdate() && simUpdate <= GetGameSimUpdate() + c_MaxSimUpdatesAhead) {
				s_Input[simUpdate] = input;
			}
			break;
		}
		case LockstepStateHash: {
			int64_t simUpdate = reader.Read<int64_t>();
			uint64_t hash = reader.Read<uint64_t>();
			int player = playerOfSender();
			if (reader.IsValid() && player != Players::NoPlayer) {
				CheckRemoteStateHash(simUpdate, player, hash);
			}
			break;
		}
		case LockstepDesync: {
			int64_t simUpdate = reader.Read<int64_t>();
			int32_t player = reader.Read<int32_t>();
			Fail("Player " + std::to_string(player + 1) + "'s game stopped matching the host's at sim update " + std::to_string(simUpdate) + ".");
			break;
		}
		default:
			break;
	}
}

bool LockstepSession::ReadyForNextSimUpdate() {
	if (!IsActive()) {
		return true;
	}
	if (s_Failed || !s_Started) {
		return false;
	}

	auto input = s_Input.find(GetGameSimUpdate() + 1);
	bool ready = input != s_Input.end() && input->second.IsComplete(s_PlayerCount);
	if (ready) {
		s_WaitingSince = -1;
	} else {
		if (s_WaitingSince < 0) {
			s_WaitingSince = GetRealTimeMS();
		}
		if (s_Role == Role::Client && s_HostLeft) {
			Fail("The host left the game.");
		}
	}
	return ready;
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

	// This machine's input goes to the sim update the input delay away, by when it'll have got to everyone.
	PlayerInputFrame localInput = GetLocalInput();
	int64_t localInputSimUpdate = simUpdate + s_InputDelay;
	if (s_Role == Role::Host) {
		s_Input[localInputSimUpdate].Frames[s_LocalPlayer] = localInput;

		MessageWriter message(LockstepSimUpdateInput);
		message.Write(simUpdate);
		for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
			message.WriteFrame(*input->second.Frames[player]);
		}
		Send(message, RakNet::UNASSIGNED_SYSTEM_ADDRESS, true);
	} else {
		Send(MessageWriter(LockstepInput).Write(localInputSimUpdate).WriteFrame(localInput), s_HostGUID);
	}

	StateHasher inputHasher;
	for (int player = Players::PlayerOne; player < Players::MaxPlayerCount; ++player) {
		PlayerInputFrame frame = player < s_PlayerCount ? *input->second.Frames[player] : PlayerInputFrame();
		g_UInputMan.SetVirtualPlayerInput(player, frame);
		frame.AddToHash(inputHasher);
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

	uint64_t hash = DeterminismChecker::ComputeSimStateHash(simUpdate % c_SceneLayerHashInterval == 0);
	s_LocalStateHashes[simUpdate] = hash;
	s_LocalStateHashes.erase(s_LocalStateHashes.begin(), s_LocalStateHashes.lower_bound(simUpdate - c_StateHashesKept));

	if (s_Role == Role::Client) {
		Send(MessageWriter(LockstepStateHash).Write(simUpdate).Write(hash), s_HostGUID);
	} else if (auto remoteHashes = s_RemoteStateHashes.find(simUpdate); remoteHashes != s_RemoteStateHashes.end()) {
		std::map<int, uint64_t> hashesToCheck = std::move(remoteHashes->second);
		s_RemoteStateHashes.erase(remoteHashes);
		for (const auto& [player, remoteHash]: hashesToCheck) {
			CheckRemoteStateHash(simUpdate, player, remoteHash);
		}
	}
}

void LockstepSession::CheckRemoteStateHash(int64_t simUpdate, int player, uint64_t hash) {
	auto localHash = s_LocalStateHashes.find(simUpdate);
	if (localHash == s_LocalStateHashes.end()) {
		// The host hasn't got to this sim update yet, so it gets checked when it does. Anything too old to check is just dropped, and so is anything too far ahead to be real, as the other machines can't get ahead of the host.
		if (simUpdate > GetGameSimUpdate() && simUpdate <= GetGameSimUpdate() + c_MaxSimUpdatesAhead) {
			s_RemoteStateHashes[simUpdate][player] = hash;
		}
		return;
	}
	if (localHash->second != hash) {
		Send(MessageWriter(LockstepDesync).Write(simUpdate).Write(static_cast<int32_t>(player)), RakNet::UNASSIGNED_SYSTEM_ADDRESS, true);
		Fail("Player " + std::to_string(player + 1) + "'s game stopped matching the host's at sim update " + std::to_string(simUpdate) + ".");
	}
}

std::string LockstepSession::GetWaitingText() {
	if (!IsActive() || s_Failed) {
		return "";
	}
	if (!s_Started) {
		if (s_Role == Role::Host) {
			int joined = static_cast<int>(std::count(s_PlayerJoined.begin(), s_PlayerJoined.begin() + s_PlayerCount, true));
			return "Waiting for players to join: " + std::to_string(joined) + " of " + std::to_string(s_PlayerCount) + ".";
		}
		return s_LocalPlayer == Players::NoPlayer ? "Connecting to the host..." : "Waiting for the other players to join...";
	}
	// Short waits are just the network doing its thing, and not worth showing.
	if (s_WaitingSince < 0 || GetRealTimeMS() - s_WaitingSince < 500) {
		return "";
	}
	if (s_Role == Role::Client) {
		return "Waiting for the host...";
	}
	std::string waitingFor;
	auto input = s_Input.find(GetGameSimUpdate() + 1);
	for (int player = Players::PlayerOne; player < s_PlayerCount; ++player) {
		if (input == s_Input.end() || !input->second.Frames[player].has_value()) {
			waitingFor += (waitingFor.empty() ? "" : ", ") + std::to_string(player + 1);
		}
	}
	return "Waiting for player " + waitingFor + "...";
}

void LockstepSession::Fail(const std::string& message) {
	if (s_Failed) {
		return;
	}
	s_Failed = true;
	std::cerr << "Lockstep game failed: " << message << std::endl;
	g_ConsoleMan.PrintString("ERROR: " + message);
	g_UInputMan.ClearVirtualPlayerInput();
	System::SetQuit(true);
}

void LockstepSession::Stop() {
	if (!s_Peer) {
		return;
	}
	// Give what's still queued up for the others, like the host's last input, a moment to get out before disconnecting.
	SendDelayedMessages(true);
	s_Peer->Shutdown(s_Role == Role::Host ? 1000 : 300);
	RakNet::RakPeerInterface::DestroyInstance(s_Peer);
	s_Peer = nullptr;
	s_Role = Role::None;
}
