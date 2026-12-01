/*
 * net_link.h  The multiplayer's transports under the rooms and the session (net_room.c, net_session.c): datagrams to
 * one console or to every one in reach, and the next one received, whatever carries them.
 *
 *   net_link_adhoc  the PS Vita's AdHoc (net_adhoc.c): the consoles nearby, no access point
 *   net_link_udp    UDP over the Wi-Fi network the console is on (net_udp.c): the consoles on the same network found by
 *                   broadcast
 *   net_link_online the internet (net_online.c): the rooms on a public MQTT broker, a UDP hole punched between the two
 *                   consoles, the broker relaying when none can be
 *
 * An address is the link's own (a MAC address, or an IPv4 address and port), kept in NET_ADDR's bytes.
 */

#ifndef NET_LINK_H
#define NET_LINK_H

#include <stdint.h>

typedef struct {
    uint8_t b[8];       /* AdHoc: the MAC's 6 bytes; UDP: the IPv4 address and port, in network order */
} NET_ADDR;

typedef struct {
    const char* name;           /* "AdHoc", "Wi-Fi" */
    /* the link up (blocking: the system's dialog, the network's start): 1 when it is; why not in *why */
    int (*open)(const char** why);
    void (*close)(void);
    /* a datagram to one console, or to every one in reach (to NULL): 0 or more when sent, below 0 an error */
    int (*send)(const NET_ADDR* to, const void* data, int len);
    /* the next datagram, never waiting: its bytes, 0 for none, below 0 an error */
    int (*recv)(NET_ADDR* from, void* buf, int max);
    const NET_ADDR* (*self)(void);
    void (*format)(const NET_ADDR* a, char* out, int n);    /* for the log */
    unsigned join_us;           /* a JOIN's wait for the host's answer (0: 3 s; the internet's pairing takes longer) */
} NET_LINK;

extern const NET_LINK net_link_adhoc, net_link_udp, net_link_online;

static inline int net_addr_same(const NET_ADDR* a, const NET_ADDR* b) {
    int i;
    for (i = 0; i < 8; i++) {
        if (a->b[i] != b->b[i]) {
            return 0;
        }
    }
    return 1;
}

#endif
