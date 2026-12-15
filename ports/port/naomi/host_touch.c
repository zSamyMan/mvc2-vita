/*
 * host_touch.c  The touch screen's taps on the game's menus (touch_hooks.h): the tap waiting for a menu, and the
 * presses (a tap on the item a menu's cursor is on chooses it).
 */

#include "naomi_host.h"
#include "touch_hooks.h"

static int tap_ready, tap_x, tap_y, tap_age;
static int pulse_button, pulse_left;    /* a press: held 2 frames, then let go 3, so the menu sees each one */

enum { PULSE = 5, PULSE_HELD = 2 };

unsigned host_touch_asked;   /* the menus' asks (a frame on a menu that takes taps): the PC guest's tests */

int host_touch_tap(int* x, int* y) {
    host_touch_asked++;
    if (!tap_ready) {
        return 0;
    }
    tap_ready = 0;
    *x = tap_x, *y = tap_y;
    return 1;
}

void host_touch_press(int button) {
    if (pulse_left == 0) {
        pulse_button = button, pulse_left = PULSE;
    }
}

void host_touch_put(int x, int y) {
    tap_ready = 1, tap_x = x, tap_y = y, tap_age = 0;
}

int host_touch_buttons(int in_fight) {
    /* a tap no menu took in 2 frames: START (the title, the continue), not in a fight */
    if (tap_ready && ++tap_age > 2) {
        tap_ready = 0;
        if (!in_fight) {
            host_touch_press(TB_START);
        }
    }
    if (pulse_left > 0) {
        int held = pulse_left > PULSE - PULSE_HELD;
        pulse_left--;
        return held ? pulse_button : 0;
    }
    return 0;
}
