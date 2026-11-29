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
/* a session between two consoles (the same on both, frame by frame): 0 none, 1 on the way to VERSUS (the main menu
   takes it at once), 2 the Versus begun (back on the main menu, the session is over) */
int host_net_session(void);
void host_net_versus_begun(void);  /* VERSUS decided in a session */
void host_net_session_over(void);  /* back on the main menu after it */
/* 1 while the game, started again by a session's start or end, goes straight to the mode menu (its logos and
   title passed over); host_net_at_menu: there */
int host_net_fast(void);
void host_net_at_menu(void);

#endif
