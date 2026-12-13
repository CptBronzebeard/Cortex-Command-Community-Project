#pragma once

// The messages between lockstep games and the rendezvous server that helps them get through each other's NATs.
// Shared by the game and the server, which only has RakNet, so this only uses RakNet and the standard library.

#include "MessageIdentifiers.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace LockstepRendezvous {

	/// A host registers its game with the server and gets a short code for it. A machine that wants to join looks the code up, and the server's NatPunchthroughServer then gets both machines' NATs to let each other's packets through, after which they connect directly.
	/// All messages are the message ID followed by the values, in the byte order of x86 and ARM machines (little endian), as RakNet's machines all are.
	enum MessageID : unsigned char {
		RendezvousRegister = ID_USER_PACKET_ENUM + 115, //!< After the lockstep game messages, which go up to ID_USER_PACKET_ENUM + 113. A host registers its game: protocol version.
		RendezvousRegistered, //!< The server gives the host its game code: the code's characters.
		RendezvousLookup, //!< A machine looks a game code up: protocol version, the code's characters.
		RendezvousFound, //!< The server found the game: the host's RakNetGUID, as a number.
		RendezvousNotFound, //!< The server has no game with that code.
		RendezvousRefused //!< The server won't do what was asked, as the protocol version is different, or the machine looked up too many codes too quickly.
	};
	static_assert(ID_USER_PACKET_ENUM + 115 + 5 <= 255, "Rendezvous message IDs don't fit in a byte!");

	constexpr uint32_t c_ProtocolVersion = 1; //!< Changes whenever the messages change.
	constexpr unsigned short c_DefaultPort = 61111; //!< The port the server listens on, unless told otherwise.
	constexpr size_t c_GameCodeLength = 6; //!< How many characters game codes have.
	constexpr std::string_view c_GameCodeCharacters = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"; //!< The characters game codes are made of, leaving out ones that look alike, like O and 0.

	/// Gets whether a string is a game code, as typed in, ignoring case.
	/// @param text The string.
	/// @return Whether it's a game code.
	inline bool IsGameCode(std::string_view text) {
		if (text.size() != c_GameCodeLength) {
			return false;
		}
		for (char character: text) {
			char upper = (character >= 'a' && character <= 'z') ? static_cast<char>(character - 'a' + 'A') : character;
			if (c_GameCodeCharacters.find(upper) == std::string_view::npos) {
				return false;
			}
		}
		return true;
	}

	/// Gets a game code in the form the server uses, upper case.
	/// @param text The game code, as typed in.
	/// @return The game code in upper case.
	inline std::string NormalizeGameCode(std::string_view text) {
		std::string code(text);
		for (char& character: code) {
			if (character >= 'a' && character <= 'z') {
				character = static_cast<char>(character - 'a' + 'A');
			}
		}
		return code;
	}
} // namespace LockstepRendezvous
