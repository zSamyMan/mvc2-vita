/*
 * host_net.c  The multiplayer's hooks for the game (net_hooks.h): the platform's menus behind them, the PS Vita's
 * rooms (port/vita/net_menu.c); elsewhere the game's own modes.
 */

#include "net_hooks.h"

int vita_net_rooms(void (*sound)(unsigned char)) __attribute__((weak));
int vita_net_wanted(void) __attribute__((weak));
int vita_net_session(void) __attribute__((weak));
void vita_net_versus_begun(void) __attribute__((weak));
void vita_net_session_over(void) __attribute__((weak));
int vita_net_fast(void) __attribute__((weak));
void vita_net_at_menu(void) __attribute__((weak));
int vita_net_local(void) __attribute__((weak));
int vita_net_options(void) __attribute__((weak));
void vita_net_local_done(void) __attribute__((weak));
int vita_net_rooms_again(void) __attribute__((weak));
int vita_net_fight_time(void) __attribute__((weak));

int host_net_local(void) {
    return vita_net_local ? vita_net_local() : 0;
}

int host_net_options(void) {
    return vita_net_options ? vita_net_options() : 0;
}

int host_net_fast(void) {
    return vita_net_fast ? vita_net_fast() : 0;
}

void host_net_at_menu(void) {
    if (vita_net_at_menu) {
        vita_net_at_menu();
    }
}

int host_net_session(void) {
    return vita_net_session ? vita_net_session() : 0;
}

int host_net_wanted(void) {
    return vita_net_wanted && !host_net_session() ? vita_net_wanted() : 0;
}

void host_net_versus_begun(void) {
    if (vita_net_local_done) {
        vita_net_local_done();  /* LOCAL's Versus decided */
    }
    if (vita_net_versus_begun) {
        vita_net_versus_begun();
    }
}

void host_net_session_over(void) {
    if (vita_net_session_over) {
        vita_net_session_over();
    }
}

int host_net_versus(void (*sound)(unsigned char)) {
    return vita_net_rooms ? vita_net_rooms(sound) : 0;
}

int host_net_rooms_again(void) {
    return vita_net_rooms_again ? vita_net_rooms_again() : 0;
}

int host_net_fight_time(int now) {
    int t = vita_net_fight_time ? vita_net_fight_time() : -1;
    return t >= 0 && t <= 3 ? t : now;
}
