//
// Copyright(C) 2024 Simon Howard
//
// You can redistribute and/or modify this program under the terms of the
// GNU General Public License version 2 as published by the Free Software
// Foundation, or any later version. This program is distributed WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
// FITNESS FOR A PARTICULAR PURPOSE.
//
//
// SDL game controller
//

#include <SDL.h>

#include "sw.h"
#include "swgrpha.h"
#include "video.h"

int controller_bindings[NUM_KEYS] = {
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_UNKNOWN
	SDL_CONTROLLER_BUTTON_DPAD_DOWN,      // KEY_PULLUP
	SDL_CONTROLLER_BUTTON_DPAD_UP,        // KEY_PULLDOWN
	SDL_CONTROLLER_BUTTON_Y,              // KEY_FLIP
	SDL_CONTROLLER_BUTTON_LEFTSHOULDER,   // KEY_BOMB
	SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,  // KEY_FIRE
	SDL_CONTROLLER_BUTTON_START,          // KEY_HOME
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_MISSILE
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_STARBURST
	SDL_CONTROLLER_BUTTON_A,              // KEY_ACCEL
	SDL_CONTROLLER_BUTTON_B,              // KEY_DECEL
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_SOUND
};

static int button_to_key[SDL_CONTROLLER_BUTTON_MAX];

static enum menukey last_menukey = MENUKEY_NONE;
static SDL_GameController *controller = NULL;
static SDL_JoystickID controller_id;
static Uint8 buttons_down[SDL_CONTROLLER_BUTTON_MAX];
static int capture_active, capture_armed, captured_button = -1;
static int flip_active;
static int AllControllerInputReleased(void);
const char *Vid_ControllerButtonNameByValue(int button);

static int AllControllerInputReleased(void)
{
	int i;
	for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) if (buttons_down[i]) return 0;
	if (controller) for (i = 0; i < SDL_CONTROLLER_AXIS_MAX; ++i) {
		int v = SDL_GameControllerGetAxis(controller, (SDL_GameControllerAxis) i);
		if (v < -12000 || v > 12000) return 0;
	}
	return 1;
}

static void RecalculateButtonMapping(void)
{
	int i;

	for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; i++) {
		button_to_key[i] = KEY_UNKNOWN;
	}
	for (i = 0; i < NUM_KEYS; i++) {
		int button = controller_bindings[i];
		if (button != SDL_CONTROLLER_BUTTON_INVALID) {
			button_to_key[button] = i;
		}
	}
}

static void CheckForMenuKeypress(SDL_ControllerButtonEvent *event)
{
	switch (event->button) {
	case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
		last_menukey = MENUKEY_DOWN;
		break;
	case SDL_CONTROLLER_BUTTON_DPAD_UP:
		last_menukey = MENUKEY_UP;
		break;
	case SDL_CONTROLLER_BUTTON_BACK:
	case SDL_CONTROLLER_BUTTON_B:
		last_menukey = MENUKEY_BACK;
		break;
	case SDL_CONTROLLER_BUTTON_START:
	case SDL_CONTROLLER_BUTTON_A:
		last_menukey = MENUKEY_START;
		break;
	default:
		break;
	}
}

void Vid_ControllerButtonDown(SDL_ControllerButtonEvent *event)
{
	int gamekey;

	if (controller != NULL && event->which != controller_id) {
		return;
	}
	if (event->button >= SDL_CONTROLLER_BUTTON_MAX) {
		return;
	}
	buttons_down[event->button] = 1;
	if (capture_active) {
		if (capture_armed) captured_button = event->button;
		return;
	}
	CheckForMenuKeypress(event);
	gamekey = button_to_key[event->button];
	if (gamekey != KEY_UNKNOWN) {
		keysdown[gamekey] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
	}
}

void Vid_ControllerButtonUp(SDL_ControllerButtonEvent *event)
{
	int gamekey;

	if (controller != NULL && event->which != controller_id) {
		return;
	}
	if (event->button >= SDL_CONTROLLER_BUTTON_MAX) {
		return;
	}
	buttons_down[event->button] = 0;
	if (capture_active) {
		if (AllControllerInputReleased()) capture_armed = 1;
		return;
	}
	gamekey = button_to_key[event->button];
	if (gamekey != KEY_UNKNOWN) keysdown[gamekey] &= ~KEYDOWN_GAMEPAD;
}

void Vid_ControllerAdded(SDL_ControllerDeviceEvent *event)
{
	if (controller != NULL) {
		return;
	}
	controller = SDL_GameControllerOpen(event->which);
	if (controller == NULL) return;
	controller_id = SDL_JoystickInstanceID(
		SDL_GameControllerGetJoystick(controller));
	Notification("Connected %s", SDL_GameControllerName(controller));
}

void Vid_ControllerRemoved(SDL_ControllerDeviceEvent *event)
{
	if (controller == NULL || event->which != controller_id) {
		return;
	}
	SDL_GameControllerClose(controller);
	controller = NULL;
	Notification("Controller disconnected");
}

void Vid_ControllerInit(void)
{
	static const char mapping[] =
		"00000000505350206275696c74696e00,PSP builtin joypad,"
		"a:b2,b:b1,back:b6,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,"
		"leftshoulder:b4,leftx:a0,lefty:a1,rightshoulder:b5,start:b7,x:b3,y:b0,";
	int i;
	SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
	SDL_GameControllerAddMapping(mapping);
	SDL_JoystickEventState(SDL_ENABLE);
	SDL_GameControllerEventState(SDL_ENABLE);
	for (i = 0; i < SDL_NumJoysticks(); ++i) {
		if (SDL_IsGameController(i)) {
			SDL_ControllerDeviceEvent e;
			e.which = i;
			Vid_ControllerAdded(&e);
			break;
		}
	}
	RecalculateButtonMapping();
}

enum menukey Vid_ControllerMenuKey(void)
{
	enum menukey result = last_menukey;
	last_menukey = MENUKEY_NONE;
	return result;
}

bool Vid_HaveController(void)
{
	return controller != NULL;
}

const char *Vid_ControllerButtonName(enum gamekey key)
{
	return Vid_ControllerButtonNameByValue(controller_bindings[key]);
}


void Vid_ControllerAxisMotion(SDL_ControllerAxisEvent *event)
{
	int value = event->value;
	if (controller && event->which != controller_id) return;
	if (capture_active) {
		if (AllControllerInputReleased()) capture_armed = 1;
		return;
	}
	if (event->axis == SDL_CONTROLLER_AXIS_LEFTY) {
		if (value < -12000) { last_menukey = MENUKEY_UP; keysdown[KEY_PULLDOWN] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED; keysdown[KEY_PULLUP] &= ~KEYDOWN_GAMEPAD; }
		else if (value > 12000) { last_menukey = MENUKEY_DOWN; keysdown[KEY_PULLUP] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED; keysdown[KEY_PULLDOWN] &= ~KEYDOWN_GAMEPAD; }
		else { keysdown[KEY_PULLUP] &= ~KEYDOWN_GAMEPAD; keysdown[KEY_PULLDOWN] &= ~KEYDOWN_GAMEPAD; }
	} else if (event->axis == SDL_CONTROLLER_AXIS_LEFTX) {
		if (value < -16000 || value > 16000) {
			if (!flip_active) keysdown[KEY_FLIP] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
			flip_active = 1;
		} else { keysdown[KEY_FLIP] &= ~KEYDOWN_GAMEPAD; flip_active = 0; }
	}
}

const char *Vid_ControllerButtonNameByValue(int button)
{
	switch (button) {
	case SDL_CONTROLLER_BUTTON_A: return "Cross";
	case SDL_CONTROLLER_BUTTON_B: return "Circle";
	case SDL_CONTROLLER_BUTTON_X: return "Square";
	case SDL_CONTROLLER_BUTTON_Y: return "Triangle";
	case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return "L";
	case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return "R";
	case SDL_CONTROLLER_BUTTON_START: return "Start";
	case SDL_CONTROLLER_BUTTON_BACK: return "Select";
	case SDL_CONTROLLER_BUTTON_DPAD_UP: return "D-pad Up";
	case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "D-pad Down";
	case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "D-pad Left";
	case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "D-pad Right";
	default: return "Unassigned";
	}
}

int Vid_GetCapturedControllerButton(void)
{ int b = captured_button; captured_button = -1; return b; }

void Vid_SetControllerCapture(int enabled)
{
	capture_active = enabled; captured_button = -1;
	capture_armed = enabled && AllControllerInputReleased();
}

bool Vid_ControllerInputHeld(void)
{
	return !AllControllerInputReleased();
}

void Vid_ClearControllerInput(void)
{
	int i;
	for (i = 0; i < NUM_KEYS; ++i) keysdown[i] &= ~(KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED);
	last_menukey = MENUKEY_NONE; captured_button = -1; flip_active = 0;
}

void Vid_SetControllerBinding(enum gamekey key, int button)
{
	if (key <= KEY_UNKNOWN || key >= NUM_KEYS || button < 0 || button >= SDL_CONTROLLER_BUTTON_MAX) return;
	controller_bindings[key] = button;
	RecalculateButtonMapping();
}
