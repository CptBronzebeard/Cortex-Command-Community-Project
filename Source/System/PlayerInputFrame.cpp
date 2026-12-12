#include "PlayerInputFrame.h"

#include "DeterminismChecker.h"

#include <algorithm>
#include <cmath>

using namespace RTE;

namespace {
	template <typename ValueType>
	void WriteValue(std::ostream& stream, const ValueType& value) {
		stream.write(reinterpret_cast<const char*>(&value), sizeof(value));
	}

	template <typename ValueType>
	void ReadValue(std::istream& stream, ValueType& value) {
		stream.read(reinterpret_cast<char*>(&value), sizeof(value));
	}
} // namespace

void PlayerInputFrame::AddToHash(StateHasher& hasher) const {
	hasher.Add(ElementsHeld);
	hasher.Add(ElementsPressed);
	hasher.Add(ElementsReleased);
	hasher.Add(MouseButtonsHeld);
	hasher.Add(MouseButtonsPressed);
	hasher.Add(MouseButtonsReleased);
	hasher.Add(Device);
	hasher.Add(MouseWheelChange);
	hasher.Add(DigitalAimSpeed);
	hasher.Add(AnalogMove);
	hasher.Add(AnalogAim);
	hasher.Add(MouseMovement);
	hasher.Add(GUIMousePosition);
	hasher.Add(GUIKeysHeld);
	hasher.Add(GUIKeysPressed);
	hasher.Add(GUIModifiers);
	hasher.AddBytes(GUITextInput.data(), GUITextInput.size());
}

void PlayerInputFrame::Write(std::ostream& stream) const {
	WriteValue(stream, ElementsHeld);
	WriteValue(stream, ElementsPressed);
	WriteValue(stream, ElementsReleased);
	WriteValue(stream, MouseButtonsHeld);
	WriteValue(stream, MouseButtonsPressed);
	WriteValue(stream, MouseButtonsReleased);
	WriteValue(stream, Device);
	WriteValue(stream, MouseWheelChange);
	WriteValue(stream, DigitalAimSpeed);
	WriteValue(stream, AnalogMove.m_X);
	WriteValue(stream, AnalogMove.m_Y);
	WriteValue(stream, AnalogAim.m_X);
	WriteValue(stream, AnalogAim.m_Y);
	WriteValue(stream, MouseMovement.m_X);
	WriteValue(stream, MouseMovement.m_Y);
	WriteValue(stream, GUIMousePosition.m_X);
	WriteValue(stream, GUIMousePosition.m_Y);
	WriteValue(stream, GUIKeysHeld);
	WriteValue(stream, GUIKeysPressed);
	WriteValue(stream, GUIModifiers);
	stream.write(GUITextInput.data(), static_cast<std::streamsize>(GUITextInput.size()));
}

bool PlayerInputFrame::Read(std::istream& stream) {
	ReadValue(stream, ElementsHeld);
	ReadValue(stream, ElementsPressed);
	ReadValue(stream, ElementsReleased);
	ReadValue(stream, MouseButtonsHeld);
	ReadValue(stream, MouseButtonsPressed);
	ReadValue(stream, MouseButtonsReleased);
	ReadValue(stream, Device);
	ReadValue(stream, MouseWheelChange);
	ReadValue(stream, DigitalAimSpeed);
	ReadValue(stream, AnalogMove.m_X);
	ReadValue(stream, AnalogMove.m_Y);
	ReadValue(stream, AnalogAim.m_X);
	ReadValue(stream, AnalogAim.m_Y);
	ReadValue(stream, MouseMovement.m_X);
	ReadValue(stream, MouseMovement.m_Y);
	ReadValue(stream, GUIMousePosition.m_X);
	ReadValue(stream, GUIMousePosition.m_Y);
	ReadValue(stream, GUIKeysHeld);
	ReadValue(stream, GUIKeysPressed);
	ReadValue(stream, GUIModifiers);
	stream.read(GUITextInput.data(), static_cast<std::streamsize>(GUITextInput.size()));
	Sanitize();
	return static_cast<bool>(stream);
}

void PlayerInputFrame::Sanitize() {
	auto sanitize = [](float& value, float min, float max) {
		value = std::isfinite(value) ? std::clamp(value, min, max) : 0.0F;
	};
	// Analog values from sticks and the trapped mouse are within -1 to 1. Mouse movement and the menu mouse position are in pixels, which are well within these limits for any real screen.
	sanitize(AnalogMove.m_X, -1.0F, 1.0F);
	sanitize(AnalogMove.m_Y, -1.0F, 1.0F);
	sanitize(AnalogAim.m_X, -1.0F, 1.0F);
	sanitize(AnalogAim.m_Y, -1.0F, 1.0F);
	sanitize(MouseMovement.m_X, -10000.0F, 10000.0F);
	sanitize(MouseMovement.m_Y, -10000.0F, 10000.0F);
	sanitize(GUIMousePosition.m_X, 0.0F, 10000.0F);
	sanitize(GUIMousePosition.m_Y, 0.0F, 10000.0F);
	sanitize(DigitalAimSpeed, 0.0F, 100.0F);
	MouseWheelChange = std::clamp(MouseWheelChange, -100, 100);
	if (Device >= InputDevice::DEVICE_COUNT) {
		Device = InputDevice::DEVICE_KEYB_ONLY;
	}
	constexpr uint16_t allGUIKeys = (1 << GUIKeyCount) - 1;
	GUIKeysHeld &= allGUIKeys;
	GUIKeysPressed &= allGUIKeys;
	GUIModifiers &= GUIModifierAll;
	// The text always ends, and has no control characters, which text boxes have no use for.
	GUITextInput.back() = 0;
	for (char& character: GUITextInput) {
		if (character == 0) {
			break;
		}
		if (static_cast<unsigned char>(character) < 0x20 || character == 0x7F) {
			character = ' ';
		}
	}
}
