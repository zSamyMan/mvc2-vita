/*
 * net_session.h  A Versus between two consoles (net_session.c, ports/MULTIPLAYER.md, ports/GEKKONET.md): both start
 * the game's program again at once from the host's memory card and settings, then run GekkoNet's delay-based session
 * (net_gekko.c) on each other's controls.
 */

#ifndef NET_SESSION_H
#define NET_SESSION_H

#include <stdint.h>

#include "naomi_input.h"

enum { NS_OFF, NS_BOOT, NS_VERSUS };    /* none; the game starting, on its way to VERSUS; the Versus on */

/* from the rooms' thread: the session's start (the program started again at the main loop's next frame); its packets
   go to net_gekko_packet */
void net_session_begin(int host, uint32_t session, uint32_t clock, int unlock, int delay, const char* card_path);
/* before it: the host's netcode (1 rollback) and whether the link is the internet's (the ONLINE boxes apply) */
void net_session_netcode(int rollback, int online);
void net_session_rooms_again(void);     /* the rooms' menu again once back on the main menu */
int vita_net_rollback_wanted(void);     /* the ONLINE box's netcode, for the host to send */
/* the TIME LIMIT box (net_menu.c: the game's round_time_no, 0 to 3), the host's sent with the session's start; the
   session's set on both (-1: the card's GAME OPTION) */
void vita_net_set_fight_time(int t);
int vita_net_fight_time_wanted(void);
void net_session_fight_time(int t);
/* a session left by its players (the REMATCH's QUIT, START on the select): the rooms' menu opened again, once */
void vita_net_rooms_again_done(void);
void net_session_names(const char* p1, const char* p2);     /* the players' names, the host's first */
void net_gekko_packet(const void* buf, int len);     /* net_gekko.c */
/* the session over (the program started again on this console's own card and settings) */
void net_session_end(const char* why);
int net_session_state(void);
int net_session_ending(void);           /* the session over, the program not yet started again */

/* the front end's main loop: before each frame (a start of the program asked for); the frame itself then runs through
   net_state.c's vita_state_frame (net_gekko.c's in a session) */
void vita_net_before_frame(void);

#endif
