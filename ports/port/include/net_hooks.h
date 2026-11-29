/*
 * net_hooks.h  The multiplayer's hooks in the game (ports/MULTIPLAYER.md): the host's side is port/naomi/host_net.c,
 * the PS Vita's rooms' menu port/vita/net_menu.c.
 */

#ifndef NET_HOOKS_H
#define NET_HOOKS_H

/* 1 when VERSUS on the main menu is the port's (the AdHoc rooms' menu, on a PS Vita handheld), 0 for the game's own
   Versus (a PS TV's: two pads on one console) */
int host_net_wanted(void);
/* the rooms' menu, the game waiting on it (its screen faded out to black before, faded in after); sound the game's
   system sound (na_req: 1 the cursor, 2 a choice, 3 back); 1 when it ran */
int host_net_versus(void (*sound)(unsigned char));

#endif
