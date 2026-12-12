#pragma once

#include "Constants.h"
#include "Vector.h"

#include <array>
#include <cstdint>
#include <istream>
#include <ostream>

namespace RTE {

	class StateHasher;

	/// Everything the simulation reads from one player's input devices during one sim update.
	/// While the UInputMan has one of these set for a player, every per-player input query answers from it instead of the real devices. This is what lets input be recorded, replayed, and sent to the other machines of a lockstep game, which all have to see exactly the same input on the same sim update.
	/// Settings that come from the player's own control scheme and change how the input is interpreted (the device, the digital aim speed) are part of it too, since another machine has its own settings for that player.
	struct PlayerInputFrame {
		static_assert(InputElements::INPUT_COUNT <= 64, "The input elements don't fit in the bitsets of a PlayerInputFrame!");
		static_assert(MouseButtons::MAX_MOUSE_BUTTONS <= 8, "The mouse buttons don't fit in the bitsets of a PlayerInputFrame!");

		/// The keys menus like the buy menu use, as far as the keyboard goes. Letters and such come as text instead.
		enum GUIKey {
			GUIKeySpace = 0,
			GUIKeyBackspace,
			GUIKeyTab,
			GUIKeyEnter,
			GUIKeyEscape,
			GUIKeyLeft,
			GUIKeyRight,
			GUIKeyUp,
			GUIKeyDown,
			GUIKeyInsert,
			GUIKeyDelete,
			GUIKeyHome,
			GUIKeyEnd,
			GUIKeyPageUp,
			GUIKeyPageDown,
			GUIKeyCount
		};

		/// The modifier keys held, with the same values as GUIInput's.
		enum GUIModifier {
			GUIModifierShift = 0x01,
			GUIModifierCtrl = 0x02,
			GUIModifierAlt = 0x04,
			GUIModifierCommand = 0x08,
			GUIModifierAll = 0x0F
		};

		static constexpr size_t c_MaxGUITextInput = 15; //!< How many bytes of text typed in one sim update a frame holds. More than anyone types in a sixtieth of a second.

		uint64_t ElementsHeld = 0; //!< One bit per InputElements value, for whether that element is held.
		uint64_t ElementsPressed = 0; //!< One bit per InputElements value, for whether that element was pressed this update.
		uint64_t ElementsReleased = 0; //!< One bit per InputElements value, for whether that element was released this update.
		uint8_t MouseButtonsHeld = 0; //!< One bit per MouseButtons value, for whether that mouse button is held.
		uint8_t MouseButtonsPressed = 0; //!< One bit per MouseButtons value, for whether that mouse button was pressed this update.
		uint8_t MouseButtonsReleased = 0; //!< One bit per MouseButtons value, for whether that mouse button was released this update.
		uint8_t Device = InputDevice::DEVICE_KEYB_ONLY; //!< The InputDevice the player uses.
		int32_t MouseWheelChange = 0; //!< How far the mouse wheel moved this update.
		float DigitalAimSpeed = 1.0F; //!< The aim speed multiplier from the player's control scheme, used for digital aiming.
		Vector AnalogMove; //!< The analog movement values, from a gamepad stick.
		Vector AnalogAim; //!< The analog aim values, from a gamepad stick or the trapped mouse.
		Vector MouseMovement; //!< The relative mouse movement this update.
		Vector GUIMousePosition; //!< Where the mouse cursor is for menus like the buy menu, in game resolution pixels (not window pixels, which depend on the window's resolution multiplier).
		uint16_t GUIKeysHeld = 0; //!< One bit per GUIKey, for whether that key is held, for menus.
		uint16_t GUIKeysPressed = 0; //!< One bit per GUIKey, for whether that key was pressed this update, for menus.
		uint8_t GUIModifiers = 0; //!< The GUIModifier keys held, for menus.
		std::array<char, c_MaxGUITextInput + 1> GUITextInput{}; //!< The text typed this update, for menus, in UTF-8, ending with a 0.

		/// Gets whether a bit is set in one of the bitsets.
		/// @param bits The bitset to check.
		/// @param index Which bit to check, an InputElements or MouseButtons value.
		/// @return Whether the bit is set.
		static bool HasBit(uint64_t bits, int index) { return index >= 0 && index < 64 && ((bits >> index) & 1) != 0; }

		/// Sets a bit in one of the bitsets.
		/// @param bits The bitset to change.
		/// @param index Which bit to set.
		static void SetBit(uint64_t& bits, int index) { bits |= (uint64_t{1} << index); }

		/// Gets whether this frame has no input in it at all, leaving aside the settings that come from the control scheme, and the menu mouse position, which stays wherever the mouse was left.
		/// @return Whether this frame is empty.
		bool IsEmpty() const {
			return ElementsHeld == 0 && ElementsPressed == 0 && ElementsReleased == 0 && MouseButtonsHeld == 0 && MouseButtonsPressed == 0 && MouseButtonsReleased == 0 && MouseWheelChange == 0 && AnalogMove.IsZero() && AnalogAim.IsZero() && MouseMovement.IsZero() && GUIKeysHeld == 0 && GUIKeysPressed == 0 && GUIModifiers == 0 && GUITextInput[0] == 0;
		}

		/// Makes a copy of this frame with all the input taken out, keeping the settings that come from the control scheme.
		/// @return The emptied copy.
		PlayerInputFrame WithoutInput() const {
			PlayerInputFrame emptied;
			emptied.Device = Device;
			emptied.DigitalAimSpeed = DigitalAimSpeed;
			emptied.GUIMousePosition = GUIMousePosition;
			return emptied;
		}

		/// Adds this frame to a hash.
		/// @param hasher The StateHasher to add to.
		void AddToHash(StateHasher& hasher) const;

		/// Writes this frame out in binary. The format is only meant to be read back on the same platform.
		/// @param stream The stream to write to.
		void Write(std::ostream& stream) const;

		/// Reads a frame written by Write(), and sanitizes it, since it comes from another machine or a file.
		/// @param stream The stream to read from.
		/// @return Whether a whole frame could be read.
		bool Read(std::istream& stream);

		/// Makes every value in this frame one the game can take: numbers that aren't finite become 0, and everything is kept within the range it can have.
		/// Frames come from other machines and replay files, and the simulation turns some of these values into integers or array indices, which out of range values would break.
		void Sanitize();

		bool operator==(const PlayerInputFrame& other) const = default;
	};
} // namespace RTE
