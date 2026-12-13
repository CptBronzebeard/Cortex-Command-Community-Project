#include "GUI.h"
#include "GUIInputWrapper.h"
#include "SDL3/SDL.h"
#include "WindowMan.h"
#include "FrameMan.h"
#include "UInputMan.h"
#include "PlayerInputFrame.h"
#include "Timer.h"
#include <SDL3/SDL.h>
#include <iostream>

using namespace RTE;

GUIInputWrapper::GUIInputWrapper(int whichPlayer, bool keyJoyMouseCursor) :
	GUIInput(whichPlayer, keyJoyMouseCursor),
	m_KeyTimer(std::make_unique<Timer>()),
	m_CursorAccelTimer(std::make_unique<Timer>())
	{

	memset(m_KeyboardBuffer, 0, sizeof(uint8_t) * GUIInput::Constants::KEYBOARD_BUFFER_SIZE);
	memset(m_ScanCodeState, 0, sizeof(uint8_t) * GUIInput::Constants::KEYBOARD_BUFFER_SIZE);

	m_KeyHoldDuration.fill(-1);
}

void GUIInputWrapper::ConvertKeyEvent(SDL_Scancode sdlKey, int guilibKey, float elapsedS) {
	int nKeys;
	const bool* sdlKeyState = SDL_GetKeyboardState(&nKeys);
	if (sdlKeyState[sdlKey]) {
		if (m_KeyHoldDuration[guilibKey] < 0) {
			m_KeyboardBuffer[guilibKey] = GUIInput::Pushed;
			m_KeyHoldDuration[guilibKey] = 0;
		} else if (m_KeyHoldDuration[guilibKey] < m_KeyRepeatDelay) {
			m_KeyboardBuffer[guilibKey] = GUIInput::None;
		} else {
			m_KeyboardBuffer[guilibKey] = GUIInput::Repeat;
			m_KeyHoldDuration[guilibKey] = 0;
		}
		m_KeyHoldDuration[guilibKey] += elapsedS;
	} else {
		if (m_KeyHoldDuration[guilibKey] >= 0) {
			m_KeyboardBuffer[guilibKey] = GUIInput::Released;
		} else {
			m_KeyboardBuffer[guilibKey] = GUIInput::None;
		}
		m_KeyHoldDuration[guilibKey] = -1;
	}
}

void GUIInputWrapper::Update() {
	float keyElapsedTime = static_cast<float>(m_KeyTimer->GetElapsedRealTimeS());
	m_KeyTimer->Reset();

	if (const PlayerInputFrame* virtualInput = g_UInputMan.GetVirtualPlayerInput(m_Player)) {
		UpdateVirtualInput(*virtualInput);
		return;
	}

	UpdateKeyboardInput(keyElapsedTime);
	UpdateMouseInput();

	// If joysticks and keyboard can control the mouse cursor too.
	if (m_KeyJoyMouseCursor) {
		UpdateKeyJoyMouseInput(keyElapsedTime);
	}

	// Update the mouse position of this GUIInput, based on the SDL mouse vars (which may have been altered by joystick or keyboard input).
	Vector mousePos = g_UInputMan.GetAbsoluteMousePosition(m_Player);
	m_MouseX = static_cast<int>(mousePos.GetX() / g_UInputMan.GetGUIToWindowScale());
	m_MouseY = static_cast<int>(mousePos.GetY() / g_UInputMan.GetGUIToWindowScale());
}

void GUIInputWrapper::UpdateVirtualInput(const PlayerInputFrame& input) {
	// The keys menus use, their modifiers and the text typed all come from the player's input frame. Keys held down repeat by sim updates rather than real time, so they do the same everywhere.
	memset(m_KeyboardBuffer, 0, sizeof(uint8_t) * GUIInput::Constants::KEYBOARD_BUFFER_SIZE);
	memset(m_ScanCodeState, 0, sizeof(uint8_t) * GUIInput::Constants::KEYBOARD_BUFFER_SIZE);
	static_assert(PlayerInputFrame::GUIKeyCount <= std::tuple_size_v<decltype(m_VirtualKeyHeldUpdates)>);
	static constexpr std::array<int, PlayerInputFrame::GUIKeyCount> guiLibraryKeys = {' ', GUIInput::Key_Backspace, GUIInput::Key_Tab, GUIInput::Key_Enter, GUIInput::Key_Escape, GUIInput::Key_LeftArrow, GUIInput::Key_RightArrow, GUIInput::Key_UpArrow, GUIInput::Key_DownArrow, GUIInput::Key_Insert, GUIInput::Key_Delete, GUIInput::Key_Home, GUIInput::Key_End, GUIInput::Key_PageUp, GUIInput::Key_PageDown};
	constexpr int repeatDelayUpdates = 30;
	constexpr int repeatIntervalUpdates = 3;
	for (int key = 0; key < PlayerInputFrame::GUIKeyCount; ++key) {
		bool held = PlayerInputFrame::HasBit(input.GUIKeysHeld, key);
		bool pressed = PlayerInputFrame::HasBit(input.GUIKeysPressed, key);
		int& heldUpdates = m_VirtualKeyHeldUpdates[key];
		unsigned char& keyState = m_KeyboardBuffer[guiLibraryKeys[key]];
		if (pressed || (held && heldUpdates == 0)) {
			keyState = GUIInput::Pushed;
			heldUpdates = 1;
		} else if (held) {
			keyState = (heldUpdates >= repeatDelayUpdates && (heldUpdates - repeatDelayUpdates) % repeatIntervalUpdates == 0) ? GUIInput::Repeat : GUIInput::None;
			++heldUpdates;
		} else {
			keyState = heldUpdates > 0 ? GUIInput::Released : GUIInput::None;
			heldUpdates = 0;
		}
	}
	m_TextInput = std::string(input.GUITextInput.data());
	m_HasTextInput = !m_TextInput.empty();
	m_Modifier = input.GUIModifiers;

	Vector mousePos = g_UInputMan.GetVirtualGUIMousePosition(m_Player);
	m_MouseX = mousePos.GetFloorIntX();
	m_MouseY = mousePos.GetFloorIntY();

	for (int button = 0; button < 3; button++) {
		bool held = PlayerInputFrame::HasBit(input.MouseButtonsHeld, button + 1);
		bool changed = PlayerInputFrame::HasBit(input.MouseButtonsPressed, button + 1) || PlayerInputFrame::HasBit(input.MouseButtonsReleased, button + 1);
		m_MouseButtonsStates[button] = held ? Down : Up;
		if (held) {
			m_MouseButtonsEvents[button] = changed ? Pushed : Repeat;
		} else {
			m_MouseButtonsEvents[button] = changed ? Released : None;
		}
	}
	m_MouseWheelChange = input.MouseWheelChange;
}

void GUIInputWrapper::StartTextInput() {
	GUIInput::StartTextInput();
	SDL_StartTextInput(g_WindowMan.GetWindow());
}

void GUIInputWrapper::StopTextInput() {
	GUIInput::StopTextInput();
	if (m_TextInputActive <= 0) {
		SDL_StopTextInput(g_WindowMan.GetWindow());
	}
}

void GUIInputWrapper::UpdateKeyboardInput(float keyElapsedTime) {
	// Clear the keyboard buffer, we need it to check for changes.
	memset(m_KeyboardBuffer, 0, sizeof(uint8_t) * GUIInput::Constants::KEYBOARD_BUFFER_SIZE);
	memset(m_ScanCodeState, 0, sizeof(uint8_t) * GUIInput::Constants::KEYBOARD_BUFFER_SIZE);

	for (size_t k = 0; k < GUIInput::Constants::KEYBOARD_BUFFER_SIZE; ++k) {
		if (g_UInputMan.KeyPressed(static_cast<SDL_Scancode>(k))) {
			m_ScanCodeState[k] = GUIInput::Pushed;
			uint8_t keyName = static_cast<uint8_t>(SDL_GetKeyFromScancode(static_cast<SDL_Scancode>(k), NULL, false));
			m_KeyboardBuffer[keyName] = GUIInput::Pushed;
		}
	}
	m_HasTextInput = g_UInputMan.GetTextInput(m_TextInput);

	ConvertKeyEvent(SDL_SCANCODE_SPACE, ' ', keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_BACKSPACE, GUIInput::Key_Backspace, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_TAB, GUIInput::Key_Tab, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_RETURN, GUIInput::Key_Enter, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_KP_ENTER, GUIInput::Key_Enter, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_ESCAPE, GUIInput::Key_Escape, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_LEFT, GUIInput::Key_LeftArrow, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_RIGHT, GUIInput::Key_RightArrow, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_UP, GUIInput::Key_UpArrow, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_DOWN, GUIInput::Key_DownArrow, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_INSERT, GUIInput::Key_Insert, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_DELETE, GUIInput::Key_Delete, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_HOME, GUIInput::Key_Home, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_END, GUIInput::Key_End, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_PAGEUP, GUIInput::Key_PageUp, keyElapsedTime);
	ConvertKeyEvent(SDL_SCANCODE_PAGEDOWN, GUIInput::Key_PageDown, keyElapsedTime);

	m_Modifier = GUIInput::ModNone;
	SDL_Keymod keyShifts = SDL_GetModState();

	if (keyShifts & SDL_KMOD_SHIFT) {
		m_Modifier |= GUIInput::ModShift;
	}
	if (keyShifts & SDL_KMOD_ALT) {
		m_Modifier |= GUIInput::ModAlt;
	}
	if (keyShifts & SDL_KMOD_CTRL) {
		m_Modifier |= GUIInput::ModCtrl;
	}
	if (keyShifts & SDL_KMOD_GUI) {
		m_Modifier |= GUIInput::ModCommand;
	}
}

void GUIInputWrapper::UpdateMouseInput() {
	const auto& buttonStates = g_UInputMan.GetMouseState(m_Player);
	const auto& buttonChange = g_UInputMan.GetMouseChange(m_Player);
	Vector mousePos = g_UInputMan.GetAbsoluteMousePosition(m_Player);

	m_MouseX = mousePos.GetFloorIntX();
	m_MouseY = mousePos.GetFloorIntY();

	for (int button = 0; button < 3; button++) {
		m_MouseButtonsStates[button] = buttonStates[button + 1] ? Down : Up;
		if (m_MouseButtonsStates[button] == Down) {
			m_MouseButtonsEvents[button] = buttonChange[button + 1] ? Pushed : Repeat;
		} else {
			m_MouseButtonsEvents[button] = buttonChange[button + 1] ? Released : None;
		}
	}
}

void GUIInputWrapper::UpdateKeyJoyMouseInput(float keyElapsedTime) {
	// TODO Try to not use magic numbers throughout this method.
	// The cursor moves the same number of interface pixels, whatever the interface scale.
	float mouseDenominator = g_UInputMan.GetGUIToWindowScale();
	Vector joyKeyDirectional = g_UInputMan.GetMenuDirectional() * 5;

	// See how much to accelerate the joystick input based on how long the stick has been pushed around.
	if (joyKeyDirectional.MagnitudeIsLessThan(0.95F)) {
		m_CursorAccelTimer->Reset();
	}

	float acceleration = 0.25F + static_cast<float>(std::min(m_CursorAccelTimer->GetElapsedRealTimeS(), 0.5)) * 20.0F;
	Vector newMousePos = g_UInputMan.GetAbsoluteMousePosition(m_Player);

	// Manipulate the mouse position with the joysticks or keys.
	newMousePos.m_X += joyKeyDirectional.GetX() * static_cast<float>(mouseDenominator) * keyElapsedTime * 15.0F * acceleration;
	newMousePos.m_Y += joyKeyDirectional.GetY() * static_cast<float>(mouseDenominator) * keyElapsedTime * 15.0F * acceleration;

	// Keep the mouse within the bounds of the screen. Give it a bit of leeway on the right side, to account for the cursor sprite size.
	newMousePos.m_X = std::clamp(newMousePos.m_X, 0.0F, static_cast<float>(g_WindowMan.GetResX() * g_WindowMan.GetResMultiplier()) - 3.0F);
	newMousePos.m_Y = std::clamp(newMousePos.m_Y, 0.0F, static_cast<float>(g_WindowMan.GetResY() * g_WindowMan.GetResMultiplier()) - 3.0F);

	g_UInputMan.SetAbsoluteMousePosition(newMousePos, m_Player);

	// Update mouse button states and presses. In the menu, either left or mouse button works.
	if (g_UInputMan.MenuButtonHeld(UInputMan::MenuCursorButtons::MENU_EITHER)) {
		m_MouseButtonsStates[0] = GUIInput::Down;
		m_MouseButtonsEvents[0] = GUIInput::Repeat;
	}
	if (g_UInputMan.MenuButtonPressed(UInputMan::MenuCursorButtons::MENU_EITHER)) {
		m_MouseButtonsStates[0] = GUIInput::Down;
		m_MouseButtonsEvents[0] = GUIInput::Pushed;
	} else if (g_UInputMan.MenuButtonReleased(UInputMan::MenuCursorButtons::MENU_EITHER)) {
		m_MouseButtonsStates[0] = GUIInput::Up;
		m_MouseButtonsEvents[0] = GUIInput::Released;
	} else if (m_MouseButtonsEvents[0] == GUIInput::Released) {
		m_MouseButtonsStates[0] = GUIInput::Up;
		m_MouseButtonsEvents[0] = GUIInput::None;
	}

    m_MouseWheelChange = g_UInputMan.MouseWheelMovedByPlayer(m_Player);
}
