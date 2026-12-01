/*
 * net_udp.c  The rooms' link over the Wi-Fi network the console is on (net_link.h's net_link_udp): one UDP socket on
 * PORT, never blocking. A datagram to every one goes to the network's broadcast address (its own address with the
 * host bits set, from the netmask), so the rooms of the consoles on the same network are found as AdHoc's are; to
 * one console, to its address and port. The online lobby (to come) hands net_room a console's address on the
 * internet, after STUN and a hole punched (net_stun.c's test is the first step), and the same packets go to it.
 *
 * SceNet brought up here when nothing has (the AdHoc code keeps it up once it has), and taken down when closed.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include "naomi_host.h"
#include "net_link.h"

#define PORT 31902
#define UDP_MEMORY (512 * 1024)
#define SOCKET_BUFFER (64 * 1024)

static int sock = -1, net_here, ctl_here;
static NET_ADDR me;
static uint32_t broadcast_ip;   /* network order */

static int parse_ip(const char* s, uint32_t* out) {
    unsigned b[4];
    if (sscanf(s, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) != 4 || b[0] > 255 || b[1] > 255 || b[2] > 255 ||
        b[3] > 255) {
        return 0;
    }
    *out = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24);    /* the bytes in order: network order */
    return 1;
}

static void udp_close(void) {
    if (sock >= 0) {
        sceNetSocketClose(sock);
        sock = -1;
    }
    if (ctl_here) {
        sceNetCtlTerm();
        ctl_here = 0;
    }
    if (net_here) {
        sceNetTerm();
        net_here = 0;
    }
    host_log("net: the Wi-Fi link closed");
}

static int udp_open(const char** why) {
    static void* memory;
    SceNetInitParam ni;
    SceNetCtlInfo ip, mask;
    SceNetSockaddrIn a;
    uint32_t my_ip = 0, my_mask = 0;
    int state = 0, on = 1, size = SOCKET_BUFFER, rc;
    if (sock >= 0) {
        return 1;
    }
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED && sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0) {
        *why = "The network could not be started.";
        return 0;
    }
    memory = memory != NULL ? memory : malloc(UDP_MEMORY);
    memset(&ni, 0, sizeof ni);
    ni.memory = memory, ni.size = UDP_MEMORY, ni.flags = 0;
    rc = sceNetInit(&ni);
    net_here = rc >= 0;     /* busy: up already (the AdHoc code's) */
    rc = sceNetCtlInit();
    ctl_here = rc >= 0;
    if (sceNetCtlInetGetState(&state) < 0 || state != SCE_NETCTL_STATE_CONNECTED) {
        host_log("net: not on a Wi-Fi network (state %d)", state);
        *why = "Not connected: connect the PS Vita to a Wi-Fi network in Settings first.";
        udp_close();
        return 0;
    }
    memset(&ip, 0, sizeof ip);
    memset(&mask, 0, sizeof mask);
    sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &ip);
    sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_NETMASK, &mask);
    if (!parse_ip(ip.ip_address, &my_ip) || my_ip == 0) {
        *why = "Not connected: the Wi-Fi network gave the PS Vita no address.";
        udp_close();
        return 0;
    }
    if (!parse_ip(mask.netmask, &my_mask) || my_mask == 0) {
        my_mask = 0x00FFFFFFu;  /* 255.255.255.0 */
    }
    broadcast_ip = my_ip | ~my_mask;
    sock = sceNetSocket("mvc2_udp", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, SCE_NET_IPPROTO_UDP);
    if (sock < 0) {
        host_log("net: no UDP socket (%08X)", (unsigned)sock);
        *why = "The network could not be started.";
        sock = -1;
        udp_close();
        return 0;
    }
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_BROADCAST, &on, sizeof on);
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &on, sizeof on);
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_REUSEADDR, &on, sizeof on);
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVBUF, &size, sizeof size);
    sceNetSetsockopt(sock, SCE_NET_SOL_SOCKET, SCE_NET_SO_SNDBUF, &size, sizeof size);
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = SCE_NET_AF_INET;
    a.sin_port = sceNetHtons(PORT);
    a.sin_addr.s_addr = SCE_NET_INADDR_ANY;
    if ((rc = sceNetBind(sock, (SceNetSockaddr*)&a, sizeof a)) < 0) {
        host_log("net: UDP port %d not had (%08X)", PORT, (unsigned)rc);
        *why = "The network could not be started (the port is in use).";
        udp_close();
        return 0;
    }
    memset(&me, 0, sizeof me);
    memcpy(me.b, &my_ip, 4);
    {
        unsigned short p = sceNetHtons(PORT);
        memcpy(me.b + 4, &p, 2);
    }
    host_log("net: on the Wi-Fi network as %s (mask %s), UDP port %d", ip.ip_address, mask.netmask, PORT);
    return 1;
}

static int udp_send(const NET_ADDR* to, const void* data, int len) {
    SceNetSockaddrIn a;
    unsigned short port;
    if (sock < 0) {
        return -1;
    }
    memset(&a, 0, sizeof a);
    a.sin_len = sizeof a;
    a.sin_family = SCE_NET_AF_INET;
    if (to == NULL) {
        a.sin_addr.s_addr = broadcast_ip;
        a.sin_port = sceNetHtons(PORT);
    } else {
        memcpy(&a.sin_addr.s_addr, to->b, 4);
        memcpy(&port, to->b + 4, 2);
        a.sin_port = port;
    }
    return sceNetSendto(sock, data, (unsigned)len, 0, (SceNetSockaddr*)&a, sizeof a);
}

static int udp_recv(NET_ADDR* from, void* buf, int max) {
    SceNetSockaddrIn a;
    unsigned len = sizeof a;
    int n;
    if (sock < 0) {
        return -1;
    }
    n = sceNetRecvfrom(sock, buf, (unsigned)max, SCE_NET_MSG_DONTWAIT, (SceNetSockaddr*)&a, &len);
    if (n < 0) {
        return n == (int)SCE_NET_ERROR_EAGAIN || n == (int)SCE_NET_ERROR_EWOULDBLOCK ? 0 : n;
    }
    memset(from, 0, sizeof *from);
    memcpy(from->b, &a.sin_addr.s_addr, 4);
    memcpy(from->b + 4, &a.sin_port, 2);
    return n;
}

static const NET_ADDR* udp_self(void) {
    return &me;
}

static void udp_format(const NET_ADDR* a, char* out, int n) {
    unsigned short p;
    memcpy(&p, a->b + 4, 2);
    snprintf(out, (size_t)n, "%u.%u.%u.%u:%u", a->b[0], a->b[1], a->b[2], a->b[3], (unsigned)sceNetNtohs(p));
}

const NET_LINK net_link_udp = { "Wi-Fi", udp_open, udp_close, udp_send, udp_recv, udp_self, udp_format, 0 };
