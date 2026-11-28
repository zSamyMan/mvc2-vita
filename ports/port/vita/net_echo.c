/*
 * net_echo.c  The multiplayer's first stage (ports/MULTIPLAYER.md): two consoles find each other over AdHoc and
 * measure the link. One creates a room (HOST: it announces it 4 times a second), the other joins (GUEST: the first
 * room heard). A room is refused unless both have the same PRESET, ASPECT_RATIO and build. Joined, each sends a ping
 * every 100 ms and answers the other's at once: the round trip, its spread and the losses go to the debug menu's
 * status line and to the log each second. A thread of its own, so an answer never waits for the game's frame.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/apputil.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/system_param.h>

#include "naomi_host.h"
#include "net_adhoc.h"
#include "net_echo.h"

#define MAGIC 0x4e32564du       /* "MV2N" */
#define VERSION 1
#define BUILD __DATE__ " " __TIME__

enum { P_BEACON = 1, P_JOIN, P_ACCEPT, P_REFUSE, P_PING, P_PONG };

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t type, pad;
    uint32_t seq;
} HEAD;

typedef struct {
    HEAD h;
    char preset[16], aspect[16], build[24], name[32];
} HELLO;   /* P_BEACON (the host's room) and P_JOIN (the guest's request) */

typedef struct {
    HEAD h;
    char reason[64];
} REFUSAL;

typedef struct {
    HEAD h;
    uint64_t sent;          /* the pinger's clock, in microseconds, echoed back */
} PING;

static volatile int role, running, stop_req;
static SceUID thread = -1;
static char status[80] = "";
static volatile unsigned status_version;
static uint32_t seq;

static uint64_t now_us(void) {
    return sceKernelGetProcessTimeWide();
}

static void say_status(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void say_status(const char* fmt, ...) {
    va_list ap;
    char line[80];
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (strcmp(line, status) != 0) {
        snprintf(status, sizeof status, "%s", line);
        status_version++;
        host_log("net: %s", line);
    }
}

static void head(HEAD* h, int type) {
    h->magic = MAGIC, h->version = VERSION, h->type = (uint8_t)type, h->pad = 0, h->seq = ++seq;
}

static void hello(HELLO* p, int type) {
    const char* v;
    memset(p, 0, sizeof *p);
    head(&p->h, type);
    v = getenv("PRESET");
    snprintf(p->preset, sizeof p->preset, "%s", v != NULL ? v : "BALANCED");
    v = getenv("ASPECT_RATIO");
    snprintf(p->aspect, sizeof p->aspect, "%s", v != NULL ? v : "WIDE");
    snprintf(p->build, sizeof p->build, "%s", BUILD);
    if (sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, (SceChar8*)p->name, sizeof p->name) < 0) {
        snprintf(p->name, sizeof p->name, "PS Vita");
    }
    p->name[sizeof p->name - 1] = 0;
}

/* why the other console's HELLO can't play with this one ("" when it can): criterion 1, and the same build */
static void mismatch(const HELLO* other, char* why, int n) {
    HELLO me;
    hello(&me, P_BEACON);
    why[0] = 0;
    if (strcmp(me.build, other->build) != 0) {
        snprintf(why, n, "different builds");
    } else if (strcmp(me.preset, other->preset) != 0) {
        snprintf(why, n, "PRESET %s / %.15s", me.preset, other->preset);
    } else if (strcmp(me.aspect, other->aspect) != 0) {
        snprintf(why, n, "ASPECT %s / %.15s", me.aspect, other->aspect);
    }
}

static void log_mac(const char* who, const SceNetEtherAddr* a) {
    host_log("net: %s is %02x:%02x:%02x:%02x:%02x:%02x", who, a->data[0], a->data[1], a->data[2], a->data[3],
             a->data[4], a->data[5]);
}

static int valid(const HEAD* h, int len, int size) {
    return len >= size && h->magic == MAGIC && h->version == VERSION;
}

static int net_main(SceSize args, void* argp) {
    static uint8_t buf[512];
    SceNetEtherAddr peer, from;
    char name[32] = "", why[64];
    uint64_t t, last_send = 0, last_peer = 0, last_report = 0, rtt_min = ~0ull, rtt_max = 0, rtt_sum = 0;
    unsigned pings = 0, pongs = 0, rx = 0, rx_pings = 0, tx_err = 0, rx_err = 0, beat = 0;
    int joined = 0, refused = 0, len, rc, last_tx = 0, last_rx = 0;
    (void)args, (void)argp;
    say_status("ADHOC: the system's dialog (join the group)");
    if (!net_adhoc_open()) {
        say_status("ADHOC: no group (dialog closed/failed)");
        running = 0;
        return 0;
    }
    say_status(role == NET_HOST ? "ADHOC HOST: room open, waiting for a guest" : "ADHOC GUEST: looking for a room");
    while (!stop_req) {
        t = now_us();
        /* the host's room, until a guest is in; the guest's request, until it is answered */
        if (!joined && !refused && t - last_send > 250000) {
            HELLO p;
            hello(&p, role == NET_HOST ? P_BEACON : P_JOIN);
            if (role == NET_HOST) {
                net_adhoc_send(NULL, &p, sizeof p);
                last_send = t;
            } else if (name[0] != 0) {
                net_adhoc_send(&peer, &p, sizeof p);
                last_send = t;
            }
        }
        /* joined: a ping every 100 ms; 5 s without a word, the other is gone */
        if (joined) {
            if (t - last_send > 100000) {
                PING p;
                head(&p.h, P_PING);
                p.sent = t;
                rc = net_adhoc_send(&peer, &p, sizeof p);
                if (rc > 0) {
                    pings++;
                } else {
                    tx_err++, last_tx = rc;
                }
                last_send = t;
            }
            if (t - last_peer > 5000000) {
                say_status("ADHOC: %.16s lost (5 s silent)", name);
                joined = 0;
                name[0] = 0;
            }
            /* each second, to the log: what came and went (a stuck thread stops these lines) */
            if (t - last_report > 1000000) {
                host_log("net: %u s: ping %u pong %u, received %u (pings %u), errors send %u (%08X) recv %u (%08X)",
                         ++beat, pings, pongs, rx, rx_pings, tx_err, (unsigned)last_tx, rx_err, (unsigned)last_rx);
            }
            if (t - last_report > 1000000 && pongs == 0) {
                say_status("%.10s PING %u PONG 0 RX %u ERR %u/%u", name, pings, rx, tx_err, rx_err);
                last_report = t;
            } else if (t - last_report > 1000000) {
                say_status("%.10s RTT %.1f/%.1f/%.1fms LOST %u/%u", name, rtt_min / 1000.0,
                           rtt_sum / 1000.0 / pongs, rtt_max / 1000.0, pings > pongs ? pings - pongs : 0, pings);
                last_report = t;
            }
        }
        /* without blocking (a blocking receive's timeout is not to be trusted): 1 ms of sleep when nothing came */
        len = net_adhoc_recv(&from, buf, sizeof buf, 0);
        if (len < 0) {
            rx_err++, last_rx = len;
        }
        if (len <= 0) {
            sceKernelDelayThread(1000);
            continue;
        }
        if (!valid((HEAD*)buf, len, sizeof(HEAD))) {
            continue;
        }
        rx++;
        switch (((HEAD*)buf)->type) {
        case P_BEACON:     /* the guest: the first room heard */
            if (role == NET_GUEST && name[0] == 0 && !refused && valid((HEAD*)buf, len, sizeof(HELLO))) {
                HELLO* p = (HELLO*)buf;
                mismatch(p, why, sizeof why);
                peer = from;
                snprintf(name, sizeof name, "%s", p->name);
                if (why[0] != 0) {
                    say_status("ADHOC: can't join %.12s: %s", name, why);
                    refused = 1;
                } else {
                    say_status("ADHOC GUEST: joining %s's room", name);
                    last_send = 0;
                }
            }
            break;
        case P_JOIN:       /* the host: a guest asks */
            if (role == NET_HOST && valid((HEAD*)buf, len, sizeof(HELLO))) {
                HELLO* p = (HELLO*)buf;
                mismatch(p, why, sizeof why);
                if (why[0] != 0) {
                    REFUSAL r;
                    head(&r.h, P_REFUSE);
                    snprintf(r.reason, sizeof r.reason, "%s", why);
                    net_adhoc_send(&from, &r, sizeof r);
                    say_status("ADHOC HOST: %.12s refused: %s", p->name, why);
                } else {
                    HEAD a;
                    head(&a, P_ACCEPT);
                    net_adhoc_send(&from, &a, sizeof a);
                    if (!joined) {
                        peer = from;
                        snprintf(name, sizeof name, "%s", p->name);
                        joined = 1;
                        last_peer = t;
                        say_status("ADHOC HOST: %s joined", name);
                        log_mac("the guest", &from);
                    }
                }
            }
            break;
        case P_ACCEPT:
            if (role == NET_GUEST && !joined && name[0] != 0) {
                joined = 1;
                last_peer = t;
                say_status("ADHOC GUEST: in %s's room", name);
                log_mac("the host", &peer);
            }
            break;
        case P_REFUSE:
            if (role == NET_GUEST && valid((HEAD*)buf, len, sizeof(REFUSAL))) {
                ((REFUSAL*)buf)->reason[63] = 0;
                say_status("ADHOC: refused by %.12s: %s", name, ((REFUSAL*)buf)->reason);
                refused = 1;
            }
            break;
        case P_PING:       /* answered at once, the pinger's clock echoed */
            if (joined && valid((HEAD*)buf, len, sizeof(PING))) {
                ((PING*)buf)->h.type = P_PONG;
                rx_pings++;
                rc = net_adhoc_send(&from, buf, sizeof(PING));
                if (rc <= 0) {
                    tx_err++, last_tx = rc;
                }
                last_peer = t;
            }
            break;
        case P_PONG:
            if (joined && valid((HEAD*)buf, len, sizeof(PING))) {
                uint64_t rtt = now_us() - ((PING*)buf)->sent;
                rtt_min = rtt < rtt_min ? rtt : rtt_min;
                rtt_max = rtt > rtt_max ? rtt : rtt_max;
                rtt_sum += rtt;
                pongs++;
                last_peer = t;
            }
            break;
        }
    }
    net_adhoc_close();
    say_status("ADHOC: closed");
    running = 0;
    return 0;
}

void net_echo_start(int as) {
    if (running) {
        return;
    }
    role = as, stop_req = 0, running = 1;
    /* above the game's and the log's threads, so a ping is answered as it comes; core 0, away from the renderer's */
    thread = sceKernelCreateThread("net_echo", net_main, 96, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_0, NULL);
    if (thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) {
        running = 0;
        say_status("ADHOC: no thread (%08X)", (unsigned)thread);
    }
}

void net_echo_stop(void) {
    stop_req = 1;
}

int net_echo_running(void) {
    return running;
}

const char* net_echo_status(unsigned* version) {
    if (version != NULL) {
        *version = status_version;
    }
    return status;
}
