/*
 * net_hooks.h  The multiplayer's hooks in the game (ports/MULTIPLAYER.md): the host's side is port/naomi/host_net.c,
 * the PS Vita's rooms' menu port/vita/net_menu.c.
 */

#ifndef NET_HOOKS_H
#define NET_HOOKS_H

/* 1 when VERSUS on the main menu is the port's (the rooms' menu), 0 for the game's own Versus (none, or its LOCAL
   just taken) */
int host_net_wanted(void);
/* the rooms' menu, the game waiting on it (its screen faded out to black before, faded in after); sound the game's
   system sound (na_req: 1 the cursor, 2 a choice, 3 back); 1 when it ran, 2 when a session starts, 3 for LOCAL (the
   game's own Versus, two pads on one console: a PS TV's) */
int host_net_versus(void (*sound)(unsigned char));
/* 1 from the rooms' menu's LOCAL to the Versus decided (both sides in, without their buttons) */
int host_net_local(void);
/* 1 once, from the rooms' menu's OPTIONS (it returned 4) to OPTION MODE decided (side 1, without its buttons) */
int host_net_options(void);
/* a session between two consoles (the same on both, frame by frame): 0 none, 1 on the way to VERSUS (the main menu
   takes it at once), 2 the Versus begun (back on the main menu, the session is over) */
int host_net_session(void);
void host_net_versus_begun(void);  /* VERSUS decided in a session */
void host_net_session_over(void);  /* back on the main menu after it */
/* 1 while the game, started again by a session's start or end, goes straight to the mode menu (its logos and
   title passed over); host_net_at_menu: there */
int host_net_fast(void);
void host_net_at_menu(void);
/* 1 when a session was left by its players (the REMATCH's QUIT, START on the select): the mode menu opens the rooms'
   menu again at once, on the connection the session had */
int host_net_rooms_again(void);
/* a session's TIME LIMIT (the host's room's choice, the same on both): the game's round_time_no (0 to 3: 30, 60, 99, no
   limit), now when none */
int host_net_fight_time(int now);

#endif
