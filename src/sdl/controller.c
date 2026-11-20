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
	SDL_CONTROLLER_BUTTON_Y,              // KEY_FLIP (PSP Triangle)
	SDL_CONTROLLER_BUTTON_LEFTSHOULDER,   // KEY_BOMB (PSP L)
	SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,  // KEY_FIRE
	SDL_CONTROLLER_BUTTON_BACK,           // KEY_HOME (PSP Select; Start is pause)
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_MISSILE
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_STARBURST
	SDL_CONTROLLER_BUTTON_A,              // KEY_ACCEL (PSP Cross)
	SDL_CONTROLLER_BUTTON_X,              // KEY_DECEL (PSP Square)
	SDL_CONTROLLER_BUTTON_INVALID,        // KEY_SOUND
};

static int button_to_key[SDL_CONTROLLER_BUTTON_MAX];

static enum menukey last_menukey = MENUKEY_NONE;
static SDL_GameController *controller = NULL;
static SDL_Joystick *psp_joystick = NULL;
static SDL_JoystickID controller_id;
static int pause_requested;
static int captured_controller_button = -1;
static int controller_capture_active;
static int controller_capture_armed;
static Uint8 controller_buttons_down[SDL_CONTROLLER_BUTTON_MAX];
static Uint8 suppressed_controller_buttons[SDL_CONTROLLER_BUTTON_MAX];
static Uint8 raw_joystick_buttons_down[32];
static Uint8 suppressed_raw_joystick_buttons[32];
static Uint8 raw_joystick_hat;
static Uint8 suppressed_raw_joystick_hat;
static int controller_axis_value[SDL_CONTROLLER_AXIS_MAX];
static Uint8 suppressed_controller_axes[SDL_CONTROLLER_AXIS_MAX];
static int raw_joystick_axis_value[8];
static Uint8 suppressed_raw_joystick_axes[8];

/* Do not arm reassignment until every control that was already held when
 * the prompt opened has been released/centered. */
static bool ControllerInputReleased(void)
{
    int i;

    for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
        if (controller_buttons_down[i]) return false;
    }
    for (i = 0; i < (int) sizeof(raw_joystick_buttons_down); ++i) {
        if (raw_joystick_buttons_down[i]) return false;
    }
    if (raw_joystick_hat != SDL_HAT_CENTERED) return false;

    if (controller != NULL) {
        for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
            if (SDL_GameControllerGetButton(controller,
                    (SDL_GameControllerButton) i)) return false;
        }
        for (i = 0; i < SDL_CONTROLLER_AXIS_MAX; ++i) {
            int value = SDL_GameControllerGetAxis(controller,
                    (SDL_GameControllerAxis) i);
            if (value < -12000 || value > 12000) return false;
        }
    } else if (psp_joystick != NULL) {
        for (i = 0; i < SDL_JoystickNumButtons(psp_joystick); ++i) {
            if (SDL_JoystickGetButton(psp_joystick, i)) return false;
        }
        for (i = 0; i < SDL_JoystickNumHats(psp_joystick); ++i) {
            if (SDL_JoystickGetHat(psp_joystick, i) != SDL_HAT_CENTERED)
                return false;
        }
        for (i = 0; i < SDL_JoystickNumAxes(psp_joystick); ++i) {
            int value = SDL_JoystickGetAxis(psp_joystick, i);
            if (value < -12000 || value > 12000) return false;
        }
    }
    return true;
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
	case SDL_CONTROLLER_BUTTON_B: /* PSP Circle */
		last_menukey = MENUKEY_BACK;
		break;
	case SDL_CONTROLLER_BUTTON_START:
	case SDL_CONTROLLER_BUTTON_A: /* PSP Cross */
		last_menukey = MENUKEY_START;
		break;
	default:
		break;
	}
}

/* Left stick:
 *   up / down     - pitch, same as the D-pad (unchanged)
 *   right / left  - accelerate / decelerate (the plane flies to the right)
 * Horizontal deflection never flips the plane; Triangle does that. */
static int analog_throttle;  /* +1 accelerating, -1 decelerating, 0 neutral */

static void ApplyAnalogGameInput(int axis, int value)
{
	if (axis == 1) {
		/* Vertical: pitch, exactly as before. */
		if (value < -12000) {
			keysdown[KEY_PULLDOWN] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
			keysdown[KEY_PULLUP] &= ~KEYDOWN_GAMEPAD;
		} else if (value > 12000) {
			keysdown[KEY_PULLUP] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
			keysdown[KEY_PULLDOWN] &= ~KEYDOWN_GAMEPAD;
		} else {
			keysdown[KEY_PULLUP] &= ~KEYDOWN_GAMEPAD;
			keysdown[KEY_PULLDOWN] &= ~KEYDOWN_GAMEPAD;
		}
	} else if (axis == 0) {
		/* Horizontal: throttle. Own key bit so it never clobbers a held
		 * button (Cross also accelerates, Square decelerates). */
		int state;

		if (value > 12000) {
			state = 1;
		} else if (value < -12000) {
			state = -1;
		} else {
			state = 0;
		}
		if (state == analog_throttle) {
			return;
		}
		if (analog_throttle == 1) {
			keysdown[KEY_ACCEL] &= ~KEYDOWN_ANALOG;
		} else if (analog_throttle == -1) {
			keysdown[KEY_DECEL] &= ~KEYDOWN_ANALOG;
		}
		analog_throttle = state;
		if (state == 1) {
			keysdown[KEY_ACCEL] |= KEYDOWN_ANALOG | KEYDOWN_WAS_PRESSED;
		} else if (state == -1) {
			keysdown[KEY_DECEL] |= KEYDOWN_ANALOG | KEYDOWN_WAS_PRESSED;
		}
	}
}

void Vid_ControllerAxisMotion(SDL_ControllerAxisEvent *event)
{
	if (event->axis < SDL_CONTROLLER_AXIS_MAX) {
		controller_axis_value[event->axis] = event->value;
		if (suppressed_controller_axes[event->axis]) {
			if (event->value > -8000 && event->value < 8000)
				suppressed_controller_axes[event->axis] = 0;
			return;
		}
	}
	if (controller_capture_active) {
		if (ControllerInputReleased()) controller_capture_armed = 1;
		return;
	}
	if (event->axis == SDL_CONTROLLER_AXIS_LEFTY) {
		if (event->value < -12000) last_menukey = MENUKEY_UP;
		else if (event->value > 12000) last_menukey = MENUKEY_DOWN;
	}
	if (event->axis == SDL_CONTROLLER_AXIS_LEFTX) {
		ApplyAnalogGameInput(0, event->value);
	} else if (event->axis == SDL_CONTROLLER_AXIS_LEFTY) {
		ApplyAnalogGameInput(1, event->value);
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
	controller_buttons_down[event->button] = 1;
	if (suppressed_controller_buttons[event->button]) return;
	if (controller_capture_active) {
		if (controller_capture_armed) {
			captured_controller_button = event->button;
		}
		return;
	}
	captured_controller_button = event->button;
	if (event->button == SDL_CONTROLLER_BUTTON_START) {
		pause_requested = 1;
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
	controller_buttons_down[event->button] = 0;
	suppressed_controller_buttons[event->button] = 0;
	if (controller_capture_active) {
		if (ControllerInputReleased()) controller_capture_armed = 1;
		return;
	}
	gamekey = button_to_key[event->button];
	if (gamekey != KEY_UNKNOWN) {
		keysdown[gamekey] &= ~KEYDOWN_GAMEPAD;
	}
}

void Vid_ControllerAdded(SDL_ControllerDeviceEvent *event)
{
	if (controller != NULL) {
		return;
	}
	controller = SDL_GameControllerOpen(event->which);
	if (controller == NULL) {
		return;
	}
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
	/* SDL2's built-in PSP layout: Cross=A/b2, Circle=B/b1,
	 * Square=X/b3, Triangle=Y/b0, D-pad=hat 0, Select=b6,
	 * Start=b7, and the analog stick uses axes 0/1. Register it
	 * explicitly in case this SDL build omits the PSP database entry. */
	static const char psp_mapping[] =
		"00000000505350206275696c74696e00,PSP builtin joypad,"
		"a:b2,b:b1,back:b6,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,"
		"dpup:h0.1,leftshoulder:b4,leftx:a0,lefty:a1,"
		"rightshoulder:b5,rightx:a2,righty:a3,start:b7,x:b3,y:b0,";
	SDL_GameControllerAddMapping(psp_mapping);
	SDL_Init(SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER);
	SDL_JoystickEventState(SDL_ENABLE);
	SDL_GameControllerEventState(SDL_ENABLE);
	/* SDL may enumerate the built-in PSP pad before this code starts, in
	 * which case no DEVICEADDED event will arrive. Open a mapped controller
	 * now; otherwise use the raw joystick event path. */
	if (SDL_NumJoysticks() > 0) {
		int i;
		for (i = 0; i < SDL_NumJoysticks(); ++i) {
			if (SDL_IsGameController(i)) {
				controller = SDL_GameControllerOpen(i);
				if (controller != NULL) {
					controller_id = SDL_JoystickInstanceID(
						SDL_GameControllerGetJoystick(controller));
					break;
				}
			}
		}
		if (controller != NULL) {
			psp_joystick = SDL_GameControllerGetJoystick(controller);
		} else {
			psp_joystick = SDL_JoystickOpen(0);
		}
	}
	RecalculateButtonMapping();
}

/* Raw PSP button index -> game key: Triangle=b0, Circle=b1, Cross=b2,
 * Square=b3, L=b4, R=b5, Select=b6, Start=b7. Square decelerates, Select
 * flies home, Start is handled as pause (pause_requested), not a game key. */
static const int raw_button_key[] = {
	KEY_FLIP, KEY_UNKNOWN, KEY_ACCEL, KEY_DECEL,
	KEY_BOMB, KEY_FIRE, KEY_HOME, KEY_UNKNOWN
};

// Fallback for SDL PSP ports that report the built-in buttons as raw joystick events.
void Vid_JoystickButtonDown(SDL_JoyButtonEvent *event)
{
	/* Do not process raw events as well as mapped controller events. That
	 * double-handling caused PSP face buttons to override menu navigation. */
	if (controller != NULL) return;
	if (event->button < sizeof(raw_joystick_buttons_down)) {
		raw_joystick_buttons_down[event->button] = 1;
		if (suppressed_raw_joystick_buttons[event->button]) return;
	}
	if (controller_capture_active) {
		/* Convert raw PSP button indices to SDL controller button values. */
		static const int capture_map[] = {
			SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_B,
			SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_X,
			SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
			SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
			SDL_CONTROLLER_BUTTON_BACK, SDL_CONTROLLER_BUTTON_START
		};
		if (controller_capture_armed &&
		    event->button < sizeof(capture_map) / sizeof(capture_map[0]))
			captured_controller_button = capture_map[event->button];
		return;
	}
	/* SDL2's built-in PSP mapping: Y=b0 (Triangle), B=b1 (Circle),
	 * A=b2 (Cross), X=b3 (Square), L=b4, R=b5, Select=b6, Start=b7.
	 * The D-pad is a hat, not buttons 2 and 4. */
	int key;
	if (event->button >= sizeof(raw_button_key) / sizeof(raw_button_key[0])) return;
	key = raw_button_key[event->button];
	if (key != KEY_UNKNOWN) keysdown[key] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
	if (event->button == 7) pause_requested = 1; /* Start */
	switch (event->button) {
	case 1: case 6: last_menukey = MENUKEY_BACK; break;  /* Circle / Select */
	case 2: case 7: last_menukey = MENUKEY_START; break; /* Cross / Start */
	default: break;
	}
}

void Vid_JoystickButtonUp(SDL_JoyButtonEvent *event)
{
	if (controller != NULL) return;
	if (event->button < sizeof(raw_joystick_buttons_down)) {
		raw_joystick_buttons_down[event->button] = 0;
		suppressed_raw_joystick_buttons[event->button] = 0;
	}
	if (controller_capture_active) {
		if (ControllerInputReleased()) controller_capture_armed = 1;
		return;
	}
	int key;
	if (event->button >= sizeof(raw_button_key) / sizeof(raw_button_key[0])) return;
	key = raw_button_key[event->button];
	if (key != KEY_UNKNOWN) keysdown[key] &= ~KEYDOWN_GAMEPAD;
}

void Vid_JoystickAxisMotion(SDL_JoyAxisEvent *event)
{
	if (controller != NULL) return;
	if (event->axis < sizeof(raw_joystick_axis_value) / sizeof(raw_joystick_axis_value[0])) {
		raw_joystick_axis_value[event->axis] = event->value;
		if (suppressed_raw_joystick_axes[event->axis]) {
			if (event->value > -8000 && event->value < 8000)
				suppressed_raw_joystick_axes[event->axis] = 0;
			return;
		}
	}
	if (controller_capture_active) {
		if (ControllerInputReleased()) controller_capture_armed = 1;
		return;
	}
	/* Raw PSP joystick axes: axis 1 is the vertical stick. */
	if (event->axis == 1) {
		if (event->value < -12000) last_menukey = MENUKEY_UP;
		else if (event->value > 12000) last_menukey = MENUKEY_DOWN;
	}
	if (event->axis == 0 || event->axis == 1) {
		ApplyAnalogGameInput(event->axis, event->value);
	}
}

void Vid_JoystickHatMotion(SDL_JoyHatEvent *event)
{
	if (controller != NULL) return;
	raw_joystick_hat = event->value;
	if (suppressed_raw_joystick_hat) {
		if (event->value == SDL_HAT_CENTERED) suppressed_raw_joystick_hat = 0;
		return;
	}
	if (controller_capture_active) {
		if (event->value == SDL_HAT_CENTERED) {
			if (ControllerInputReleased()) controller_capture_armed = 1;
		} else if (controller_capture_armed && (event->value & SDL_HAT_UP))
			captured_controller_button = SDL_CONTROLLER_BUTTON_DPAD_UP;
		else if (controller_capture_armed && (event->value & SDL_HAT_DOWN))
			captured_controller_button = SDL_CONTROLLER_BUTTON_DPAD_DOWN;
		else if (controller_capture_armed && (event->value & SDL_HAT_LEFT))
			captured_controller_button = SDL_CONTROLLER_BUTTON_DPAD_LEFT;
		else if (controller_capture_armed && (event->value & SDL_HAT_RIGHT))
			captured_controller_button = SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
		return;
	}
	if (event->value & SDL_HAT_UP) {
		last_menukey = MENUKEY_UP;
		keysdown[KEY_PULLDOWN] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
	} else keysdown[KEY_PULLDOWN] &= ~KEYDOWN_GAMEPAD;
	if (event->value & SDL_HAT_DOWN) {
		last_menukey = MENUKEY_DOWN;
		keysdown[KEY_PULLUP] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
	} else keysdown[KEY_PULLUP] &= ~KEYDOWN_GAMEPAD;
	if (event->value & SDL_HAT_LEFT) keysdown[KEY_DECEL] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
	else keysdown[KEY_DECEL] &= ~KEYDOWN_GAMEPAD;
	if (event->value & SDL_HAT_RIGHT) keysdown[KEY_ACCEL] |= KEYDOWN_GAMEPAD | KEYDOWN_WAS_PRESSED;
	else keysdown[KEY_ACCEL] &= ~KEYDOWN_GAMEPAD;
}

enum menukey Vid_ControllerMenuKey(void)
{
	enum menukey result = last_menukey;
	last_menukey = MENUKEY_NONE;
	return result;
}

bool Vid_PausePressed(void)
{
	bool result;
	Vid_GetKey(); /* pump SDL events so button presses are seen */
	result = pause_requested != 0;
	pause_requested = 0;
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
{
	int result;
	if (controller_capture_active && !controller_capture_armed &&
	    ControllerInputReleased()) {
		controller_capture_armed = 1;
	}
	result = captured_controller_button;
	captured_controller_button = -1;
	return result;
}

void Vid_SetControllerCapture(int enabled)
{
	controller_capture_active = enabled != 0;
	captured_controller_button = -1;
	last_menukey = MENUKEY_NONE;
	controller_capture_armed = controller_capture_active && ControllerInputReleased();
}

bool Vid_ControllerInputHeld(void)
{
	int i;
	for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
		if (controller_buttons_down[i]) return true;
	}
	for (i = 0; i < (int) sizeof(raw_joystick_buttons_down); ++i) {
		if (raw_joystick_buttons_down[i]) return true;
	}
	for (i = 0; i < SDL_CONTROLLER_AXIS_MAX; ++i) {
		if (controller_axis_value[i] <= -8000 || controller_axis_value[i] >= 8000)
			return true;
	}
	for (i = 0; i < (int) (sizeof(raw_joystick_axis_value) / sizeof(raw_joystick_axis_value[0])); ++i) {
		if (raw_joystick_axis_value[i] <= -8000 || raw_joystick_axis_value[i] >= 8000)
			return true;
	}
	return raw_joystick_hat != SDL_HAT_CENTERED;
}

void Vid_ClearControllerInput(void)
{
	int i;
	/* A menu-confirming press must not become gameplay input. Ignore any
	 * controls still held now until their release/neutral event arrives. */
	for (i = 0; i < SDL_CONTROLLER_BUTTON_MAX; ++i) {
		suppressed_controller_buttons[i] = controller_buttons_down[i];
	}
	for (i = 0; i < (int) sizeof(suppressed_raw_joystick_buttons); ++i) {
		suppressed_raw_joystick_buttons[i] = raw_joystick_buttons_down[i];
	}
	for (i = 0; i < SDL_CONTROLLER_AXIS_MAX; ++i) {
		suppressed_controller_axes[i] =
			controller_axis_value[i] <= -8000 || controller_axis_value[i] >= 8000;
	}
	for (i = 0; i < (int) (sizeof(suppressed_raw_joystick_axes) / sizeof(suppressed_raw_joystick_axes[0])); ++i) {
		suppressed_raw_joystick_axes[i] =
			raw_joystick_axis_value[i] <= -8000 || raw_joystick_axis_value[i] >= 8000;
	}
	suppressed_raw_joystick_hat = raw_joystick_hat != SDL_HAT_CENTERED;
	for (i = 0; i < NUM_KEYS; ++i) {
		keysdown[i] &= ~(KEYDOWN_GAMEPAD | KEYDOWN_ANALOG | KEYDOWN_WAS_PRESSED);
	}
	last_menukey = MENUKEY_NONE;
	captured_controller_button = -1;
	analog_throttle = 0;
	pause_requested = 0;
}

void Vid_SetControllerBinding(enum gamekey key, int button)
{
	if (key <= KEY_UNKNOWN || key >= NUM_KEYS ||
	    button < 0 || button >= SDL_CONTROLLER_BUTTON_MAX) {
		return;
	}
	controller_bindings[key] = button;
	RecalculateButtonMapping();
}
