/*
 * net_adhoc.h  The PS Vita's AdHoc link (net_adhoc.c): the system's AdHoc dialog puts the console in the group, then
 * datagrams (PDP) on one port, to a console or to all. ports/MULTIPLAYER.md has the design.
 */

#ifndef NET_ADHOC_H
#define NET_ADHOC_H

#include <psp2/net/net.h>

/* the modules, the system's dialog (blocks until it closes) and the socket: 1 once in a group */
int net_adhoc_open(void);
void net_adhoc_close(void);
/* a datagram to a console, or to every one in the group (to NULL); 0 or more when sent, below 0 an error */
int net_adhoc_send(const SceNetEtherAddr* to, const void* data, int len);
/* the next datagram, waiting up to timeout_us (0: not at all): its bytes, 0 for none, below 0 an error */
int net_adhoc_recv(SceNetEtherAddr* from, void* buf, int max, unsigned timeout_us);
/* this console's address */
const SceNetEtherAddr* net_adhoc_self(void);

#endif
