/*
 * net_echo.h  The multiplayer's first stage (net_echo.c): an AdHoc room between two consoles, its link measured.
 */

#ifndef NET_ECHO_H
#define NET_ECHO_H

enum { NET_HOST = 1, NET_GUEST = 2 };

void net_echo_start(int role);     /* the system's AdHoc dialog, then the room, on a thread of its own */
void net_echo_stop(void);
int net_echo_running(void);
/* the status line ("" before a start), and its version (bumped at each change) */
const char* net_echo_status(unsigned* version);

#endif
