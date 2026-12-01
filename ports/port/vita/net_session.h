/*
 * net_session.h  A Versus between two consoles (net_session.c, ports/MULTIPLAYER.md): both start the game's program
 * again at once from the host's memory card and settings, then run in lockstep, frame by frame, on each other's
 * controls.
 */

#ifndef NET_SESSION_H
#define NET_SESSION_H

#include <stdint.h>

#include "naomi_input.h"

enum { NS_OFF, NS_BOOT, NS_VERSUS };    /* none; the game starting, on its way to VERSUS; the Versus on */

/* from the rooms' thread: the session's start (the program started again at the main loop's next frame) and its
   packets */
void net_session_begin(int host, uint32_t session, uint32_t clock, int unlock, int delay, const char* card_path);
/* before it: the host's netcode (1 rollback) and whether the link is the internet's (the ONLINE boxes apply) */
void net_session_netcode(int rollback, int online);
int vita_net_rollback_wanted(void);     /* the ONLINE box's netcode, for the host to send */
void net_session_packet(const void* buf, int len);
void net_session_tick(uint64_t now_us);    /* the rooms' thread, each pass: the last input packet sent again */
/* the session over (the program started again on this console's own card and settings) */
void net_session_end(const char* why);
int net_session_state(void);
void net_session_test_restart(void);   /* the debug menu's: the program started again, no session */

/* the front end's main loop: before each frame (a start of the program asked for), and the frame's controls */
void vita_net_before_frame(void);
void vita_net_input(HOST_INPUT* in);

#endif
