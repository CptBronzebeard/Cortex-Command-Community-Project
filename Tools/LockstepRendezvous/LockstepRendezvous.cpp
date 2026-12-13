// The rendezvous server for Cortex Command lockstep multiplayer games.
//
// Hosts register their games here and get a short game code. Machines that want to join look the code up, and the server's
// NatPunchthroughServer then gets both machines' NATs (home routers) to let each other's packets through, after which they connect directly.
// The game's traffic never goes through this server, only the setting up, so it needs very little bandwidth.
//
// It has to run somewhere both machines can reach, with a public IP address, and its UDP port (61111 unless given as the first argument) open.
// Usage: LockstepRendezvous [port]

#include "RakPeerInterface.h"
#include "MessageIdentifiers.h"
#include "NatPunchthroughServer.h"
#include "RakSleep.h"
#include "GetTime.h"

#include "LockstepRendezvousProtocol.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <random>
#include <string>
#include <unordered_map>

using namespace LockstepRendezvous;

namespace {
	constexpr unsigned short c_MaxConnections = 1024; //!< How many machines can be connected at once.
	constexpr size_t c_MaxLookupsPerMinute = 20; //!< How many codes a machine can look up in a minute, so codes can't be found by trying them all.

	RakNet::RakPeerInterface* s_Peer = nullptr;
	std::unordered_map<std::string, RakNet::RakNetGUID> s_HostsByCode; //!< The host of each registered game, by its code.
	std::unordered_map<uint64_t, std::string> s_CodesByHost; //!< The code of each registered host's game, by the host's RakNetGUID.
	std::unordered_map<std::string, std::deque<RakNet::TimeMS>> s_LookupTimes; //!< When codes were looked up recently, by the IP address they were looked up from, as a machine gets a new RakNetGUID each time it connects.

	void Send(const std::string& message, const RakNet::RakNetGUID& to) {
		s_Peer->Send(message.data(), static_cast<int>(message.size()), HIGH_PRIORITY, RELIABLE_ORDERED, 0, to, false);
	}

	std::string MakeMessage(MessageID id) {
		return std::string(1, static_cast<char>(id));
	}

	template <typename ValueType>
	void Append(std::string& message, const ValueType& value) {
		message.append(reinterpret_cast<const char*>(&value), sizeof(value));
	}

	/// Makes a new game code, one no registered game has. From the system's secure random source, so codes can't be guessed from each other.
	std::string MakeGameCode() {
		std::random_device secureRandom;
		std::string code;
		do {
			code.clear();
			for (size_t i = 0; i < c_GameCodeLength; ++i) {
				code += c_GameCodeCharacters[secureRandom() % c_GameCodeCharacters.size()];
			}
		} while (s_HostsByCode.contains(code));
		return code;
	}

	void Forget(const RakNet::RakNetGUID& machine) {
		if (auto code = s_CodesByHost.find(machine.g); code != s_CodesByHost.end()) {
			std::printf("Game %s is gone. %zu games registered.\n", code->second.c_str(), s_HostsByCode.size() - 1);
			s_HostsByCode.erase(code->second);
			s_CodesByHost.erase(code);
		}
	}

	/// Forgets lookups from over a minute ago.
	void ForgetOldLookups(RakNet::TimeMS now) {
		for (auto lookupTimes = s_LookupTimes.begin(); lookupTimes != s_LookupTimes.end();) {
			while (!lookupTimes->second.empty() && now - lookupTimes->second.front() > 60000) {
				lookupTimes->second.pop_front();
			}
			lookupTimes = lookupTimes->second.empty() ? s_LookupTimes.erase(lookupTimes) : std::next(lookupTimes);
		}
	}

	void HandlePacket(const RakNet::Packet* packet) {
		const unsigned char* data = packet->data;
		size_t size = packet->length;
		switch (data[0]) {
			case ID_NEW_INCOMING_CONNECTION:
				break;
			case ID_DISCONNECTION_NOTIFICATION:
			case ID_CONNECTION_LOST:
				Forget(packet->guid);
				break;
			case RendezvousRegister: {
				uint32_t version = 0;
				if (size < 1 + sizeof(version)) {
					break;
				}
				std::memcpy(&version, data + 1, sizeof(version));
				if (version != c_ProtocolVersion) {
					Send(MakeMessage(RendezvousRefused), packet->guid);
					break;
				}
				// A host that registers again keeps its code.
				std::string code;
				if (auto existing = s_CodesByHost.find(packet->guid.g); existing != s_CodesByHost.end()) {
					code = existing->second;
				} else {
					code = MakeGameCode();
					s_HostsByCode[code] = packet->guid;
					s_CodesByHost[packet->guid.g] = code;
					std::printf("Game %s registered. %zu games registered.\n", code.c_str(), s_HostsByCode.size());
				}
				std::string message = MakeMessage(RendezvousRegistered);
				message += code;
				Send(message, packet->guid);
				break;
			}
			case RendezvousLookup: {
				uint32_t version = 0;
				if (size != 1 + sizeof(version) + c_GameCodeLength) {
					break;
				}
				std::memcpy(&version, data + 1, sizeof(version));
				std::deque<RakNet::TimeMS>& lookupTimes = s_LookupTimes[packet->systemAddress.ToString(false)];
				RakNet::TimeMS now = RakNet::GetTimeMS();
				while (!lookupTimes.empty() && now - lookupTimes.front() > 60000) {
					lookupTimes.pop_front();
				}
				if (version != c_ProtocolVersion || lookupTimes.size() >= c_MaxLookupsPerMinute) {
					Send(MakeMessage(RendezvousRefused), packet->guid);
					break;
				}
				lookupTimes.push_back(now);
				std::string code = NormalizeGameCode(std::string_view(reinterpret_cast<const char*>(data + 1 + sizeof(version)), c_GameCodeLength));
				auto host = s_HostsByCode.find(code);
				if (host == s_HostsByCode.end()) {
					Send(MakeMessage(RendezvousNotFound), packet->guid);
					break;
				}
				std::string message = MakeMessage(RendezvousFound);
				Append(message, host->second.g);
				Send(message, packet->guid);
				break;
			}
			default:
				// Everything about getting through NATs is handled by the NatPunchthroughServer plugin.
				break;
		}
	}
} // namespace

int main(int argc, char** argv) {
	unsigned short port = argc > 1 ? static_cast<unsigned short>(std::atoi(argv[1])) : c_DefaultPort;

	s_Peer = RakNet::RakPeerInterface::GetInstance();
	RakNet::NatPunchthroughServer natPunchthroughServer;
	s_Peer->AttachPlugin(&natPunchthroughServer);

	RakNet::SocketDescriptor socketDescriptor(port, nullptr);
	socketDescriptor.socketFamily = AF_INET;
	if (s_Peer->Startup(c_MaxConnections, &socketDescriptor, 1) != RakNet::RAKNET_STARTED) {
		std::fprintf(stderr, "Couldn't listen on UDP port %u.\n", port);
		return EXIT_FAILURE;
	}
	s_Peer->SetMaximumIncomingConnections(c_MaxConnections);
	// Machines that are gone without saying so are noticed sooner, so their game codes go away.
	s_Peer->SetTimeoutTime(15000, RakNet::UNASSIGNED_SYSTEM_ADDRESS);
	std::printf("Cortex Command lockstep rendezvous server, listening on UDP port %u.\n", port);
	std::fflush(stdout);

	RakNet::TimeMS lastForgotLookups = RakNet::GetTimeMS();
	while (true) {
		for (RakNet::Packet* packet = s_Peer->Receive(); packet; s_Peer->DeallocatePacket(packet), packet = s_Peer->Receive()) {
			HandlePacket(packet);
		}
		if (RakNet::TimeMS now = RakNet::GetTimeMS(); now - lastForgotLookups > 60000) {
			ForgetOldLookups(now);
			lastForgotLookups = now;
		}
		std::fflush(stdout);
		RakSleep(5);
	}
}
