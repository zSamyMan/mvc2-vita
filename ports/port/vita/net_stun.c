/*
 * net_stun.c  The online plan's first network measure (the debug menu's NET TEST): can two Vitas behind this network
 * reach each other directly (UDP hole punching), or would the matches have to go through the relay?
 *
 * One UDP socket asks STUN servers at different addresses what it looks like from outside (RFC 5389 binding
 * requests; the response's parsing as naoh-ac's netplay.c does it, zlib license, KiddRwxSsj). The same public port
 * for every server is an endpoint-independent mapping: a peer that learns it can punch through, as naoh-ac's
 * matches do. A port that changes with the server is a symmetric mapping (common behind a carrier's CGNAT): the
 * peer never learns the port meant for it, and direct play would need the relay. Each server is asked twice, its
 * round trip timed. The log keeps the public address's last number hidden.
 *
 * On a thread of its own (a DNS lookup or a lost answer blocks for seconds); SceNet brought up here if the AdHoc
 * code has not, and taken down again after.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include "naomi_host.h"

#define STUN_MEMORY (256 * 1024)
#define STUN_WAIT_US 800000
#define STUN_TRIES 3

static const struct {
    const char* host;
    unsigned short port;
} servers[] = {
    { "stun.l.google.com", 19302 },
    { "stun.cloudflare.com", 3478 },
    { "stun1.l.google.com", 19302 },
};
#define NSERVERS (int)(sizeof servers / sizeof servers[0])

void vita_tests_line(const char* fmt, ...);    /* vita_measure.c: a line kept in online_tests.txt too */
void vita_tests_flush(const char* what);

static volatile int running;
static char verdict[40];

int net_stun_running(void) {
    return running;
}

/* the last test's word for the debug menu ("" before one) */
const char* net_stun_verdict(void) {
    return verdict;
}

/* a.b.c.* */
static void masked(uint32_t ip_be, unsigned short port_be, char* out, size_t n) {
    const uint8_t* b = (const uint8_t*)&ip_be;
    snprintf(out, n, "%u.%u.%u.*:%u", b[0], b[1], b[2], (unsigned)sceNetNtohs(port_be));
}

static int resolve(const char* host, uint32_t* out) {
    SceNetInAddr addr;
    int rid = sceNetResolverCreate("mvc2_stun", NULL, 0), rc;
    if (rid < 0) {
        vita_tests_line("nettest: no resolver (%08X)", (unsigned)rid);
        return 0;
    }
    rc = sceNetResolverStartNtoa(rid, host, &addr, 0, 0, 0);
    sceNetResolverDestroy(rid);
    if (rc < 0) {
        vita_tests_line("nettest: %s not found (%08X)", host, (unsigned)rc);
        return 0;
    }
    *out = addr.s_addr;
    return 1;
}

/* one binding request and its answer: 1 with the mapped address (network order) and the round trip */
static int binding(int s, uint32_t ip, unsigned short port, uint32_t* map_ip, unsigned short* map_port, unsigned* rtt_us) {
    static const uint8_t cookie[4] = { 0x21, 0x12, 0xA4, 0x42 };
    uint8_t req[20], rsp[512], tid[12];
    SceNetSockaddrIn to, from;
    unsigned fromlen;
    int k, n;
    for (k = 0; k < 12; k++) {
        tid[k] = (uint8_t)(rand() >> 7);
    }
    memset(req, 0, sizeof req);
    req[1] = 0x01;                      /* binding request, no attributes */
    memcpy(req + 4, cookie, 4);
    memcpy(req + 8, tid, 12);
    memset(&to, 0, sizeof to);
    to.sin_len = sizeof to;
    to.sin_family = SCE_NET_AF_INET;
    to.sin_port = sceNetHtons(port);
    to.sin_addr.s_addr = ip;
    for (k = 0; k < STUN_TRIES; k++) {
        uint64_t t0 = sceKernelGetProcessTimeWide();
        sceNetSendto(s, req, sizeof req, 0, (SceNetSockaddr*)&to, sizeof to);
        for (;;) {
            fromlen = sizeof from;
            n = sceNetRecvfrom(s, rsp, sizeof rsp, 0, (SceNetSockaddr*)&from, &fromlen);
            if (n < 0) {
                break;          /* the wait ran out: sent again */
            }
            if (n >= 20 && rsp[0] == 0x01 && rsp[1] == 0x01 && memcmp(rsp + 4, cookie, 4) == 0 &&
                memcmp(rsp + 8, tid, 12) == 0) {
                int pos = 20, end = 20 + (rsp[2] << 8 | rsp[3]);
                end = end > n ? n : end;
                while (pos + 4 <= end) {
                    unsigned type = (unsigned)(rsp[pos] << 8 | rsp[pos + 1]), len = (unsigned)(rsp[pos + 2] << 8 | rsp[pos + 3]);
                    const uint8_t* v = rsp + pos + 4;
                    if ((type == 0x0020 || type == 0x0001) && len >= 8 && pos + 12 <= end && v[1] == 0x01) {
                        uint8_t pt[2] = { v[2], v[3] }, ad[4] = { v[4], v[5], v[6], v[7] };
                        int j;
                        if (type == 0x0020) {   /* XOR-MAPPED-ADDRESS */
                            for (j = 0; j < 2; j++) {
                                pt[j] ^= cookie[j];
                            }
                            for (j = 0; j < 4; j++) {
                                ad[j] ^= cookie[j];
                            }
                        }
                        memcpy(map_port, pt, 2);
                        memcpy(map_ip, ad, 4);
                        *rtt_us = (unsigned)(sceKernelGetProcessTimeWide() - t0);
                        return 1;
                    }
                    pos += 4 + (int)((len + 3) & ~3u);
                }
            }
        }
    }
    return 0;
}

static int test_main(SceSize args, void* argp) {
    static void* memory;
    SceNetInitParam ni;
    SceNetCtlInfo info;
    SceNetSockaddrIn local;
    int net_here = 0, ctl_here = 0, s = -1, state = 0, k, rc, got = 0, same_port = 1, i;
    uint32_t first_ip = 0, mip;
    unsigned short first_port = 0, mport, local_port = 0;
    unsigned rtt, rtt_sum = 0, rtt_n = 0, rtt_most = 0;
    char a[40];
    (void)args, (void)argp;
    snprintf(verdict, sizeof verdict, "RUNNING...");
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED && sceSysmoduleLoadModule(SCE_SYSMODULE_NET) < 0) {
        vita_tests_line("nettest: SceNet not loaded");
        snprintf(verdict, sizeof verdict, "NO NETWORK MODULE");
        goto done;
    }
    memory = memory != NULL ? memory : malloc(STUN_MEMORY);
    memset(&ni, 0, sizeof ni);
    ni.memory = memory, ni.size = STUN_MEMORY, ni.flags = 0;
    rc = sceNetInit(&ni);
    net_here = rc >= 0;     /* busy: the AdHoc code has it up already */
    rc = sceNetCtlInit();
    ctl_here = rc >= 0;
    if (sceNetCtlInetGetState(&state) < 0 || state != SCE_NETCTL_STATE_CONNECTED) {
        vita_tests_line("nettest: not connected to a Wi-Fi network (state %d)", state);
        snprintf(verdict, sizeof verdict, "NO WI-FI CONNECTION");
        goto done;
    }
    memset(&info, 0, sizeof info);
    sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info);
    s = sceNetSocket("mvc2_stun", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, SCE_NET_IPPROTO_UDP);
    if (s < 0) {
        vita_tests_line("nettest: no UDP socket (%08X)", (unsigned)s);
        snprintf(verdict, sizeof verdict, "NO SOCKET");
        goto done;
    }
    {
        int wait = STUN_WAIT_US;
        unsigned len = sizeof local;
        sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVTIMEO, &wait, sizeof wait);
        memset(&local, 0, sizeof local);
        local.sin_len = sizeof local;
        local.sin_family = SCE_NET_AF_INET;
        local.sin_port = 0;     /* any: the system's pick */
        sceNetBind(s, (SceNetSockaddr*)&local, sizeof local);
        if (sceNetGetsockname(s, (SceNetSockaddr*)&local, &len) >= 0) {
            local_port = sceNetNtohs(local.sin_port);
        }
    }
    vita_tests_line("nettest: this Vita %s, UDP port %u; asking %d STUN servers what it looks like from outside",
             info.ip_address, local_port, NSERVERS);
    srand((unsigned)sceKernelGetProcessTimeLow());
    for (i = 0; i < NSERVERS; i++) {
        uint32_t ip;
        if (!resolve(servers[i].host, &ip)) {
            continue;
        }
        for (k = 0; k < 2; k++) {
            if (!binding(s, ip, servers[i].port, &mip, &mport, &rtt)) {
                vita_tests_line("nettest:   %s: no answer", servers[i].host);
                continue;
            }
            masked(mip, mport, a, sizeof a);
            vita_tests_line("nettest:   %s: seen as %s, round trip %.1f ms", servers[i].host, a, rtt / 1000.0);
            if (got == 0) {
                first_ip = mip, first_port = mport;
            } else if (mport != first_port || mip != first_ip) {
                same_port = 0;
            }
            got++;
            rtt_sum += rtt, rtt_n++;
            rtt_most = rtt > rtt_most ? rtt : rtt_most;
        }
    }
    if (got < 2) {
        vita_tests_line("nettest: too few answers to tell (%d): UDP may be blocked on this network", got);
        snprintf(verdict, sizeof verdict, "NO STUN ANSWERS (UDP BLOCKED?)");
    } else {
        int no_nat = 0;
        {
            unsigned b[4];
            if (sscanf(info.ip_address, "%u.%u.%u.%u", &b[0], &b[1], &b[2], &b[3]) == 4) {
                uint32_t mine = (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24);
                no_nat = mine == first_ip;
            }
        }
        vita_tests_line("nettest: %s; the public port %s the local one; round trips %.1f ms on average, %.1f at most",
                 no_nat ? "no NAT (this Vita's address is public)"
                 : same_port ? "endpoint-independent mapping (the same public address for every server): direct "
                               "connections (hole punching) should work from this network"
                             : "symmetric mapping (the public port changes with the server, as behind many carriers' "
                               "CGNAT): direct connections are unlikely from here, the relay would carry the matches",
                 sceNetNtohs(first_port) == local_port ? "is" : "is not", rtt_sum / 1000.0 / rtt_n, rtt_most / 1000.0);
        snprintf(verdict, sizeof verdict, "%s", no_nat ? "NAT: NONE (PUBLIC)" : same_port ? "NAT: OPEN (P2P OK)"
                                                                                          : "NAT: SYMMETRIC (RELAY)");
    }
done:
    vita_tests_flush("NET TEST");
    if (s >= 0) {
        sceNetSocketClose(s);
    }
    if (ctl_here) {
        sceNetCtlTerm();
    }
    if (net_here) {
        sceNetTerm();
    }
    running = 0;
    return sceKernelExitDeleteThread(0);
}

/* the test on a thread of its own: 0 if one is under way already */
int net_stun_start(void) {
    SceUID th;
    if (running) {
        return 0;
    }
    running = 1;
    th = sceKernelCreateThread("mvc2_nettest", test_main, 0x10000100 + 30, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2,
                               NULL);
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("nettest: no thread (%08X)", (unsigned)th);
        running = 0;
        return 0;
    }
    return 1;
}
