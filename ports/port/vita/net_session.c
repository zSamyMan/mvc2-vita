/*
 * net_session.c  A Versus between two PS Vitas over AdHoc (net_session.h, ports/MULTIPLAYER.md).
 *
 * The start: rather than the host's 32 MB of RAM and the port's own state (its textures' table, its open files, the
 * game's stack), both consoles start the game's program again at the same frame, from the same memory card (the
 * host's: its characters, colours and extras, its options), with the same settings: the game is the same from its
 * first frame on the same controls. What the port lets the game read that could differ is made the same for the
 * session: the frame count (from 0), the library's random numbers (nlRand), the clock (the host's time at the start,
 * on by the frames), SECRET_FACTOR (the host's), the disc's reads (done at once, not on the reader thread, whose
 * finish depends on the memory card), the touch screen and the debug options (off).
 *
 * The frames: lockstep. Each console's controls for frame F are sent as it reads them at frame F - DELAY, the last
 * NET_INPUTS frames in each packet, so a lost one costs nothing; a frame waits for the other's controls for it (5 s
 * at most: the other gone). The host plays as player 1, the guest as player 2. Until the game reaches VERSUS (on its
 * own: home_menu.c asks), its logos and title passed over (sys_mode.c asks host_net_fast).
 *
 * The check: each frame a 64th of the game's data and bss (its statics: Sys, the players' work, its random numbers)
 * hashed in turn, the hash sent with the controls: when the two differ at a frame, the log says where.
 *
 * The end: back on the main menu after the Versus, or the other gone: both start the program again, each on its own
 * card and settings (the guest's own card never touched: the host's was kept apart, net_vmu_A1.bin).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"
#include "net_proto.h"
#include "net_room.h"
#include "net_session.h"

#define DELAY 2         /* frames between a control's reading and its frame */
#define RING 256
#define WAIT_US 5000000u

int game_restart(void);                 /* start.c: the program started again */
extern uint32_t nl_random_next;         /* nlmath.c */
void* ADXT_Create(int32_t maxnch, void* work, int32_t worksize);     /* dc_adx.c */
void ADXT_Stop(void* adxt);
void pdInitPeripheral(int32_t logic, void* recvbuf, void* sendbuf);  /* dc_shinobi.c */

static volatile int state;              /* NS_* */
static int host;
static uint32_t session, clock_base;
static int session_unlock, own_unlock = -1;
static char card[256];
static volatile int restart_req, restart_session;   /* the program to start again, in a session or not */
static char end_why[64];
static int fast;                        /* the program started again: straight to the mode menu (net_hooks.h) */

/* the controls: ours (sent) and the other's (had), by frame */
static uint16_t mine[RING];
static volatile uint16_t theirs[RING];
static volatile uint32_t theirs_frame[RING];
static uint32_t frame;                  /* the next frame's number */
static uint32_t seq;

/* the hashes: ours and the other's, by frame */
static uint32_t my_hash[RING], my_hash_frame[RING];
static volatile uint32_t their_hash[RING], their_hash_frame[RING];
static uint32_t last_hash_frame = ~0u, desyncs, told_at;

int net_session_state(void) {
    return state;
}

/* ---- what the port's layers ask in a session ---- */

int vita_net_active(void) {
    return state != NS_OFF;
}

/* the session's clock: the host's time at its start, on by the frames */
int vita_net_clock(time_t* t) {
    if (state == NS_OFF) {
        return 0;
    }
    *t = (time_t)clock_base + (time_t)(host_frame() / 60);
    return 1;
}

/* the memory card's file for the session: the host's own, the guest's copy of it (NULL: the usual one) */
const char* vita_net_card(void) {
    if (state == NS_OFF || host) {
        return NULL;
    }
    return card;
}

/* ---- the start and the end ---- */

void net_session_begin(int as_host, uint32_t id, uint32_t clock, int unlock, const char* card_path) {
    host = as_host;
    session = id;
    clock_base = clock;
    session_unlock = unlock;
    snprintf(card, sizeof card, "%s", card_path != NULL ? card_path : "");
    restart_session = 1;
    __sync_synchronize();
    restart_req = 1;
    host_log("net: the session %08X begins as the %s (clock %u, unlock %d)", (unsigned)id, as_host ? "host" : "guest",
             (unsigned)clock, unlock);
}

void net_session_end(const char* why) {
    if (state == NS_OFF || restart_req) {
        return;
    }
    snprintf(end_why, sizeof end_why, "%s", why);
    restart_session = 0;
    __sync_synchronize();
    restart_req = 1;
    host_log("net: the session ends at frame %u: %s", (unsigned)frame, why);
}

/* the debug menu's test: the program started again, as a session's end does, without one */
void net_session_test_restart(void) {
    restart_session = 0;
    __sync_synchronize();
    restart_req = 1;
    host_log("net: the program to start again (the debug menu's test)");
}

/* the main loop's, before a frame: the program started again when asked, in the session or out of it */
void vita_net_before_frame(void) {
    int i;
    if (!restart_req) {
        return;
    }
    restart_req = 0;
    if (own_unlock < 0) {
        own_unlock = host_unlock;
    }
    if (restart_session) {
        state = NS_BOOT;
        host_unlock = session_unlock;
    } else {
        state = NS_OFF;
        host_unlock = own_unlock;
        net_room_close();
    }
    frame = 0;
    fast = 1;
    for (i = 0; i < RING; i++) {
        mine[i] = 0;
        theirs_frame[i] = ~0u;
        my_hash_frame[i] = ~0u;
        their_hash_frame[i] = ~0u;
    }
    last_hash_frame = ~0u, desyncs = 0, told_at = 0;
    /* two empty frames first: the render thread done with the last ones' textures before they are freed */
    host_present();
    host_present();
    /* the port's state the game reads, as at a first start */
    ADXT_Stop(ADXT_Create(0, NULL, 0));
    host_log("net: the game's program started again %s", restart_session ? "for the session" : "after it");
    game_restart();
    nl_random_next = 1;
    pdInitPeripheral(0, NULL, NULL);
}

/* ---- the check ---- */

#define CHUNKS 64

static uint32_t span_bytes(void) {
    const HOST_SPAN* s = &dc_program.span;
    return (uint32_t)(s->data_end - s->data) + (uint32_t)(s->bss_end - s->bss);
}

/* a word as both consoles see it: the executable is loaded at a different address on each, and the heap differs,
   so a pointer into the executable counts by its place in it and one into the heap not at all (the game's RAM is
   at the same address on both) */
static uint32_t same_word(uint32_t w) {
    const uintptr_t base = (uintptr_t)dc_program.span.data;
    if (w >= base - 0x600000u && w < base + 0x1800000u) {
        return w - (uint32_t)base;
    }
    return w >= 0x81000000u && w < 0x8C000000u ? 0 : w;
}

/* the k-th 64th of the game's data and bss, hashed (FNV-1a by words) */
static uint32_t chunk_hash(int k, uint32_t* at, uint32_t* len) {
    const HOST_SPAN* s = &dc_program.span;
    uint32_t total = span_bytes(), size = (total / CHUNKS + 3) & ~3u, from = (uint32_t)k * size, to = from + size;
    uint32_t data = (uint32_t)(s->data_end - s->data), h = 2166136261u, o;
    to = to > total ? total : to;
    *at = from, *len = to > from ? to - from : 0;
    for (o = from; o + 4 <= to; o += 4) {
        const char* p = o < data ? s->data + o : s->bss + (o - data);
        uint32_t w;
        memcpy(&w, p, 4);
        h = (h ^ same_word(w)) * 16777619u;
    }
    return h;
}

static void hash_compare(uint32_t f) {
    unsigned k = f % RING;
    if (my_hash_frame[k] != f || their_hash_frame[k] != f || my_hash[k] == their_hash[k]) {
        return;
    }
    desyncs++;
    if (desyncs == 1 || f - told_at >= 600) {
        uint32_t at, len;
        const HOST_SPAN* s = &dc_program.span;
        uint32_t data = (uint32_t)(s->data_end - s->data);
        chunk_hash((int)(f % CHUNKS), &at, &len);
        host_log("net: DESYNC at frame %u (%u so far): the game's %s at +%X, %u bytes (%p)", (unsigned)f,
                 (unsigned)desyncs, at < data ? "data" : "bss", (unsigned)(at < data ? at : at - data), (unsigned)len,
                 (void*)(at < data ? s->data + at : s->bss + (at - data)));
        told_at = f;
    }
}

/* ---- the frames ---- */

static void send_inputs(uint32_t last) {
    NET_INPUT p;
    int i;
    memset(&p, 0, sizeof p);
    p.h.magic = NET_MAGIC, p.h.version = NET_VERSION, p.h.type = P_INPUT, p.h.seq = ++seq;
    p.session = session;
    p.frame = last;
    for (i = 0; i < NET_INPUTS; i++) {
        uint32_t f = last - (NET_INPUTS - 1) + (uint32_t)i;
        p.in[i] = (int32_t)f >= 0 ? mine[f % RING] : 0;
    }
    p.hash_frame = last_hash_frame;
    p.hash = last_hash_frame != ~0u ? my_hash[last_hash_frame % RING] : 0;
    net_room_send(&p, sizeof p);
}

void net_session_packet(const void* buf, int len) {
    const NET_INPUT* p = buf;
    int i;
    if (state == NS_OFF || len < (int)sizeof(NET_INPUT) || p->h.magic != NET_MAGIC || p->h.version != NET_VERSION ||
        p->session != session) {
        return;
    }
    for (i = 0; i < NET_INPUTS; i++) {
        uint32_t f = p->frame - (NET_INPUTS - 1) + (uint32_t)i;
        if ((int32_t)f < 0 || theirs_frame[f % RING] == f) {
            continue;
        }
        theirs[f % RING] = p->in[i];
        __sync_synchronize();
        theirs_frame[f % RING] = f;
    }
    if (p->hash_frame != ~0u) {
        unsigned k = p->hash_frame % RING;
        their_hash[k] = p->hash;
        __sync_synchronize();
        their_hash_frame[k] = p->hash_frame;
    }
}

/* the frame's controls: ours sent DELAY frames ahead, the other's waited for; the host's player 1 */
void vita_net_input(HOST_INPUT* in) {
    uint32_t f = frame, k = f % RING, at, len;
    uint16_t local = (uint16_t)in->player[0], other = 0, p1, p2;
    uint64_t t0, last_send;
    if (state == NS_OFF) {
        return;
    }
    /* the check of this frame's start */
    my_hash[k] = chunk_hash((int)(f % CHUNKS), &at, &len);
    my_hash_frame[k] = f;
    last_hash_frame = f;
    hash_compare(f);
    if (f >= NET_INPUTS && their_hash_frame[(f - NET_INPUTS) % RING] == f - NET_INPUTS) {
        hash_compare(f - NET_INPUTS);
    }
    /* ours for frame f + DELAY; the frames before DELAY have none, on both */
    mine[(f + DELAY) % RING] = local;
    send_inputs(f + DELAY);
    if (f >= DELAY) {
        t0 = last_send = sceKernelGetProcessTimeWide();
        while (theirs_frame[k] != f) {
            uint64_t now = sceKernelGetProcessTimeWide();
            if (now - t0 > WAIT_US) {
                net_session_end("the other console stopped answering");
                return;
            }
            if (now - last_send > 16000) {
                send_inputs(f + DELAY);     /* ours again, in case they were lost */
                last_send = now;
            }
            sceKernelDelayThread(200);
        }
        __sync_synchronize();
        other = theirs[k];
        local = mine[k];
        if (sceKernelGetProcessTimeWide() - t0 > 20000 && f - told_at > 60) {
            host_log("net: frame %u waited %.1f ms for the other's controls", (unsigned)f,
                     (sceKernelGetProcessTimeWide() - t0) / 1000.0);
        }
    } else {
        local = 0;
    }
    p1 = host ? local : other;
    p2 = host ? other : local;
    in->player[0] = p1;
    in->player[1] = p2;
    in->coin = 0;
    in->test = 0;
    frame++;
}

/* ---- the game's hooks (host_net.c) ---- */

/* the main menu in a session: 1 on the way to VERSUS, 2 back on it after the Versus */
int vita_net_session(void) {
    return state == NS_BOOT ? 1 : state == NS_VERSUS ? 2 : 0;
}

void vita_net_versus_begun(void) {
    if (state == NS_BOOT) {
        state = NS_VERSUS;
        host_log("net: the session's Versus begins at frame %u", (unsigned)frame);
    }
}

int vita_net_fast(void) {
    return fast;
}

void vita_net_at_menu(void) {
    if (fast) {
        fast = 0;
        host_log("net: the mode menu reached at frame %u", (unsigned)frame);
    }
}

void vita_net_session_over(void) {
    net_session_end("back on the main menu");
}
