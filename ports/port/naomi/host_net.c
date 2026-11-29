/*
 * host_net.c  The multiplayer's hooks for the game (net_hooks.h): the platform's menus behind them, the PS Vita's
 * rooms (port/vita/net_menu.c); elsewhere the game's own modes.
 */

#include "net_hooks.h"

int vita_net_rooms(void (*sound)(unsigned char)) __attribute__((weak));
int vita_net_wanted(void) __attribute__((weak));

int host_net_wanted(void) {
    return vita_net_wanted ? vita_net_wanted() : 0;
}

int host_net_versus(void (*sound)(unsigned char)) {
    return vita_net_rooms ? vita_net_rooms(sound) : 0;
}
