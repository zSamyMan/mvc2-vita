/*
 * net_session.c  A Versus between two PS Vitas (net_session.h, ports/MULTIPLAYER.md), over whichever link the rooms
 * found the other on (net_link.h: AdHoc, or UDP on the Wi-Fi network).
 *
 * The start: rather than the host's 32 MB of RAM and the port's own state (its textures' table, its open files, the
 * game's stack), both consoles start the game's program again at the same frame, from the same memory card (the
 * host's: its characters, colours and extras, its options), with the same settings: the game is the same from its
 * first frame on the same controls. What the port lets the game read that could differ is made the same for the
 * session: the frame count (from 0), the library's random numbers (nlRand), the clock (the host's time at the start,
 * on by the frames), SECRET_FACTOR (the host's), the disc's reads (done at once, not on the reader thread, whose
 * finish depends on the memory card), the touch screen and the debug options (off).
 *
 * The frames: lockstep. Each console's controls for frame F are sent as it reads them at frame F - delay, the last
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
#include <pthread.h>

#include <psp2/display.h>

#include "menu_gfx.h"
#include "naomi_host.h"
#include "net_proto.h"
#include "rd_vgl.h"
#include "net_room.h"
#include "net_session.h"

#define RING 256
#define WAIT_US 5000000u
#define RESEND_US 4000u     /* the last input packet sent again this often (the rooms' thread), RESENDS times */
#define RESENDS 3
#define REPORT_FRAMES 600   /* the link's report in the log, every 10 s */

int game_restart(void);                 /* start.c: the program started again */
extern uint32_t nl_random_next;         /* nlmath.c */
void* ADXT_Create(int32_t maxnch, void* work, int32_t worksize);     /* dc_adx.c */
void ADXT_Stop(void* adxt);
void pdInitPeripheral(int32_t logic, void* recvbuf, void* sendbuf);  /* dc_shinobi.c */

static volatile int state;              /* NS_* */
static int delay = NET_DELAY_MIN;       /* frames between a control's reading and its frame: the host's pick, from
                                           the round trip (net_room.c), the same on both */
static int host;
static uint32_t session, clock_base;
static int session_unlock, own_unlock = -1;
static char card[256];
static volatile int restart_req, restart_session;   /* the program to start again, in a session or not */
static char end_why[64];
static int fast;                        /* the program started again: straight to the mode menu (net_hooks.h) */
static int conn_lost;                   /* the session ended by the other console gone: the CONNECTION LOST screen */

/* the netcode: the ONLINE boxes (net_menu.c) and the session's (the host's choice) */
static int want_rollback, want_frames;
static int rollback, frames_shown;

void vita_net_set_netcode(int rb, int shown) {
    want_rollback = rb, want_frames = shown;
}

int vita_net_rollback_wanted(void) {
    return want_rollback;
}

void net_session_netcode(int rb, int online) {
    rollback = rb;
    frames_shown = online && want_frames;
}

int host_hud_drawn(void);   /* nl_obj.c: the fight's gauges drawn in this frame */

/* the renderer's, as a frame is handed to it (rd_vgl.c): the frames shown between the hyper gauges, in a session's
   fight (NULL: none) */
const char* vita_net_hud_text(void) {
    static char text[32];
    if (state != NS_VERSUS || !frames_shown || !host_hud_drawn()) {
        return NULL;
    }
    snprintf(text, sizeof text, "DELAY %d", delay);
    return text;
}

/* the controls: ours (sent) and the other's (had), by frame */
static uint16_t mine[RING];
static volatile uint16_t theirs[RING];
static volatile uint32_t theirs_frame[RING];
static uint32_t frame;                  /* the next frame's number */
static uint32_t seq;

/* the hashes: ours and the other's, by frame */
static uint32_t my_hash[RING], my_hash_frame[RING], my_sub[RING][NET_SUBS];
static volatile uint32_t their_hash[RING], their_hash_frame[RING], their_sub[RING][NET_SUBS];
static uint32_t last_hash_frame = ~0u, desyncs, told_at, waits_told_at;

/* the last input packet, for the rooms' thread to send again (AdHoc loses them in bursts: a copy 4 and 8 ms later
   gets through where the next frame's would come 16.7 ms late, and the other console wait for it) */
static pthread_mutex_t last_lock = PTHREAD_MUTEX_INITIALIZER;
static NET_INPUT last_pkt;
static int last_copies = RESENDS;
static uint64_t last_pkt_us;

/* the link, for the log: the other's packets (lost by their numbers), its latest frame, our waits */
static volatile uint32_t their_seq, their_latest, got, lost;
static volatile uint64_t their_at;
static volatile uint32_t gap_most_us;   /* the longest the other's packets stopped coming, this report's */
static uint32_t waits, wait_worst_us;
static uint64_t wait_total_us;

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

void net_session_begin(int as_host, uint32_t id, uint32_t clock, int unlock, int frames_ahead, const char* card_path) {
    host = as_host;
    delay = frames_ahead >= NET_DELAY_MIN && frames_ahead <= NET_DELAY_MAX ? frames_ahead : NET_DELAY_MIN;
    session = id;
    clock_base = clock;
    session_unlock = unlock;
    snprintf(card, sizeof card, "%s", card_path != NULL ? card_path : "");
    restart_session = 1;
    __sync_synchronize();
    restart_req = 1;
    host_log("net: the session %08X begins as the %s (clock %u, unlock %d, controls %d frames ahead)", (unsigned)id,
             as_host ? "host" : "guest", (unsigned)clock, unlock, delay);
}

void net_session_end(const char* why) {
    if (state == NS_OFF || restart_req) {
        return;
    }
    conn_lost = strstr(why, "stopped answering") != NULL || strstr(why, "link") != NULL;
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

/* ---- CONNECTION LOST: the fight's last frame faded to black, the words in the fight's colours (the gauges' and
   the "VERY GOOD"'s), then black again before the program starts over ---- */

void sdl_audio_frame(void);

static volatile int lost_fade, lost_words;     /* the black over the frame (0-255), the words' alpha */

static unsigned with_alpha(unsigned c, int a) {
    return (c & 0x00ffffffu) | (unsigned)((c >> 24) * (unsigned)a / 255u) << 24;
}

static void lost_draw(void) {
    int a = lost_words;
    mg_begin();
    rd_vgl_redraw_game();       /* the fight as it stopped */
    mg_fill(0, 0, 960, 544, MG_RGBA(0, 0, 0, lost_fade), MG_RGBA(0, 0, 0, lost_fade));
    if (a > 0) {
        /* a gauge's plate behind the words: the name plates' violet, edged as they are */
        mg_fill(0, 214, 960, 330, with_alpha(MG_RGBA(70, 20, 120, 210), a), with_alpha(MG_RGBA(25, 5, 60, 230), a));
        mg_fill(0, 212, 960, 215, with_alpha(MG_RGBA(150, 110, 255, 255), a), with_alpha(MG_RGBA(150, 110, 255, 255), a));
        mg_fill(0, 329, 960, 332, with_alpha(MG_RGBA(150, 110, 255, 255), a), with_alpha(MG_RGBA(150, 110, 255, 255), a));
        mg_text("CONNECTION LOST", 480, 226, 2.2f, MG_CENTRE, with_alpha(MG_RGBA(255, 150, 240, 255), a),
                with_alpha(MG_RGBA(150, 40, 220, 255), a), with_alpha(MG_RGBA(30, 0, 50, 255), a), 3.0f, 1);
        mg_text("RETURNING TO THE MENU", 480, 289, 1.05f, MG_CENTRE, with_alpha(MG_RGBA(150, 240, 255, 255), a),
                with_alpha(MG_RGBA(40, 130, 255, 255), a), with_alpha(MG_RGBA(10, 10, 45, 255), a), 2.0f, 1);
    }
}

static void lost_done(void) {
    mg_done();
}

static void lost_frames(int n, int fade_to, int words_to) {
    int f0 = lost_fade, w0 = lost_words, i;
    for (i = 1; i <= n; i++) {
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
        lost_fade = f0 + (fade_to - f0) * i / n;
        lost_words = w0 + (words_to - w0) * i / n;
    }
}

static void lost_screen(void) {
    host_log("net: CONNECTION LOST shown");
    lost_fade = 0, lost_words = 0;
    mg_load();
    rd_vgl_menu(lost_draw, lost_done);
    lost_frames(30, 200, 0);    /* the fight dimmed */
    lost_frames(15, 200, 255);  /* the words in */
    lost_frames(150, 200, 255); /* held 2.5 s */
    lost_frames(30, 255, 0);    /* all black */
    rd_vgl_menu(NULL, NULL);
    mg_free();
}

/* the main loop's, before a frame: the program started again when asked, in the session or out of it */
void vita_net_before_frame(void) {
    int i;
    if (!restart_req) {
        return;
    }
    restart_req = 0;
    if (!restart_session && conn_lost && state == NS_VERSUS) {
        lost_screen();
    }
    conn_lost = 0;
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
    last_hash_frame = ~0u, desyncs = 0, told_at = 0, waits_told_at = 0;
    pthread_mutex_lock(&last_lock);
    last_copies = RESENDS;
    pthread_mutex_unlock(&last_lock);
    their_seq = their_latest = got = lost = 0, their_at = 0;
    waits = wait_worst_us = 0, wait_total_us = 0;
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

/* a word as both consoles see it: the executable's two segments (code and read-only data; data and bss) are each
   loaded at an address of their own, not the same on both consoles, and the heap differs: a pointer into a segment
   counts by its place in it (code and data told apart) and one into the heap not at all (the game's RAM is at the
   same address on both) */
extern char _init[], __exidx_end[], __data_start[], _end[];

static uint32_t same_word(uint32_t w) {
    if (w >= (uint32_t)(uintptr_t)_init && w < (uint32_t)(uintptr_t)__exidx_end + 0x10000u) {
        return (w - (uint32_t)(uintptr_t)_init) | 0x40000000u;
    }
    if (w >= (uint32_t)(uintptr_t)__data_start && w < (uint32_t)(uintptr_t)_end) {
        return (w - (uint32_t)(uintptr_t)__data_start) | 0x50000000u;
    }
    return w >= 0x81000000u && w < 0x8C000000u ? 0 : w;
}

#define NOT_HASHED_LO 0x354E0u     /* the game's data: kb_top_tbl's offset */
#define NOT_HASHED_HI 0x367DCu     /* html_end's end */

/* the k-th 64th of the game's data and bss, hashed (FNV-1a by words); its NET_SUBS pieces' own hashes in sub */
static uint32_t chunk_hash(int k, uint32_t* at, uint32_t* len, uint32_t* sub) {
    const HOST_SPAN* s = &dc_program.span;
    uint32_t total = span_bytes(), size = (total / CHUNKS + 3) & ~3u, from = (uint32_t)k * size, to = from + size;
    uint32_t data = (uint32_t)(s->data_end - s->data), h = 2166136261u, o;
    uint32_t piece = (size / NET_SUBS + 3) & ~3u, hs = 2166136261u;
    int j = 0;
    to = to > total ? total : to;
    *at = from, *len = to > from ? to - from : 0;
    for (o = from; o + 4 <= to; o += 4) {
        const char* p = o < data ? s->data + o : s->bss + (o - data);
        uint32_t w;
        memcpy(&w, p, 4);
        /* the Dreamcast's network screens' tables, never part of a fight (kb_top_tbl to html_end: the software
           keyboard's, the network menu's, the ranking pages' HTML): the game writes each console's own text into them
           (the desync seen from frame 10 in every session, its pieces narrowed to here) */
        w = o >= NOT_HASHED_LO && o < NOT_HASHED_HI ? 0 : same_word(w);
        h = (h ^ w) * 16777619u;
        hs = (hs ^ w) * 16777619u;
        if (sub != NULL && (o - from + 4) % piece == 0 && j < NET_SUBS - 1) {
            sub[j++] = hs;
            hs = 2166136261u;
        }
    }
    if (sub != NULL) {
        while (j < NET_SUBS) {
            sub[j++] = hs;
            hs = 2166136261u;
        }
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
        uint32_t piece, j;
        chunk_hash((int)(f % CHUNKS), &at, &len, NULL);
        host_log("net: DESYNC at frame %u (%u so far): the game's %s at +%X, %u bytes (%p)", (unsigned)f,
                 (unsigned)desyncs, at < data ? "data" : "bss", (unsigned)(at < data ? at : at - data), (unsigned)len,
                 (void*)(at < data ? s->data + at : s->bss + (at - data)));
        /* the pieces that differ, each as the game's data or bss and its offset there (nm maps them to names) */
        piece = (((span_bytes() / CHUNKS + 3) & ~3u) / NET_SUBS + 3) & ~3u;
        for (j = 0; j < NET_SUBS; j++) {
            uint32_t o = at + j * piece;
            if (my_sub[k][j] != their_sub[k][j] && o < at + len) {
                host_log("net:   differs: the game's %s +%X..+%X", o < data ? "data" : "bss",
                         (unsigned)(o < data ? o : o - data), (unsigned)(o < data ? o + piece : o - data + piece));
            }
        }
        told_at = f;
    }
}

/* ---- the frames ---- */

static void send_inputs(uint32_t last) {
    NET_INPUT p;
    int i;
    memset(&p, 0, sizeof p);
    p.h.magic = NET_MAGIC, p.h.version = NET_VERSION, p.h.type = P_INPUT, p.h.seq = __sync_add_and_fetch(&seq, 1);
    p.session = session;
    p.frame = last;
    for (i = 0; i < NET_INPUTS; i++) {
        uint32_t f = last - (NET_INPUTS - 1) + (uint32_t)i;
        p.in[i] = (int32_t)f >= 0 ? mine[f % RING] : 0;
    }
    p.hash_frame = last_hash_frame;
    p.hash = last_hash_frame != ~0u ? my_hash[last_hash_frame % RING] : 0;
    if (last_hash_frame != ~0u) {
        memcpy(p.sub, my_sub[last_hash_frame % RING], sizeof p.sub);
    }
    net_room_send(&p, sizeof p);
    pthread_mutex_lock(&last_lock);
    last_pkt = p;
    last_copies = 0;
    last_pkt_us = sceKernelGetProcessTimeWide();
    pthread_mutex_unlock(&last_lock);
}

/* the rooms' thread, about each millisecond in a session: the last packet sent again, RESEND_US apart (a new number
   each time, so the other counts what was lost) */
void net_session_tick(uint64_t now) {
    NET_INPUT p;
    if (state == NS_OFF) {
        return;
    }
    pthread_mutex_lock(&last_lock);
    if (last_copies >= RESENDS || now - last_pkt_us < RESEND_US) {
        pthread_mutex_unlock(&last_lock);
        return;
    }
    last_copies++;
    last_pkt_us = now;
    last_pkt.h.seq = __sync_add_and_fetch(&seq, 1);
    p = last_pkt;
    pthread_mutex_unlock(&last_lock);
    net_room_send(&p, sizeof p);
}

void net_session_packet(const void* buf, int len) {
    const NET_INPUT* p = buf;
    int i;
    if (state == NS_OFF || len < (int)sizeof(NET_INPUT) || p->h.magic != NET_MAGIC || p->h.version != NET_VERSION ||
        p->session != session) {
        return;
    }
    got++;
    if (p->h.seq > their_seq) {
        if (their_seq != 0) {
            lost += p->h.seq - their_seq - 1;
        }
        their_seq = p->h.seq;
    }
    if (p->frame - delay > their_latest || their_latest == 0) {
        their_latest = p->frame - delay;
    }
    {
        uint64_t now = sceKernelGetProcessTimeWide();
        if (their_at != 0 && now - their_at > gap_most_us && now - their_at < 10000000u) {
            gap_most_us = (uint32_t)(now - their_at);
        }
        their_at = now;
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
        memcpy((void*)their_sub[k], p->sub, sizeof p->sub);
        their_hash[k] = p->hash;
        __sync_synchronize();
        their_hash_frame[k] = p->hash_frame;
    }
}

/* the frame's controls: ours sent delay frames ahead, the other's waited for; the host's player 1 */
void vita_net_input(HOST_INPUT* in) {
    uint32_t f = frame, k = f % RING, at, len;
    uint16_t local = (uint16_t)in->player[0], other = 0, p1, p2;
    uint64_t t0, last_send;
    if (state == NS_OFF) {
        return;
    }
    /* the check of this frame's start */
    my_hash[k] = chunk_hash((int)(f % CHUNKS), &at, &len, my_sub[k]);
    my_hash_frame[k] = f;
    last_hash_frame = f;
    hash_compare(f);
    if (f >= NET_INPUTS && their_hash_frame[(f - NET_INPUTS) % RING] == f - NET_INPUTS) {
        hash_compare(f - NET_INPUTS);
    }
    /* ours for frame f + delay; the frames before delay have none, on both */
    mine[(f + delay) % RING] = local;
    send_inputs(f + delay);
    if (f >= delay) {
        t0 = last_send = sceKernelGetProcessTimeWide();
        while (theirs_frame[k] != f) {
            uint64_t now = sceKernelGetProcessTimeWide();
            if (now - t0 > WAIT_US) {
                net_session_end("the other console stopped answering");
                return;
            }
            if (now - last_send > RESEND_US) {
                send_inputs(f + delay);     /* ours again, in case they were lost */
                last_send = now;
            }
            sceKernelDelayThread(200);
        }
        __sync_synchronize();
        other = theirs[k];
        local = mine[k];
        {
            uint64_t now = sceKernelGetProcessTimeWide();
            uint32_t w = (uint32_t)(now - t0);
            if (w > 1000) {
                waits++;
                wait_total_us += w;
                wait_worst_us = w > wait_worst_us ? w : wait_worst_us;
            }
            if (w > 20000 && f - waits_told_at > 60) {
                /* the other's latest frame then: behind ours, it was slow itself; level, its packets were lost */
                host_log("net: frame %u waited %.1f ms for the other's controls (its frame %u before, a packet %.1f ms "
                         "before the end of the wait)", (unsigned)f, w / 1000.0, (unsigned)their_latest,
                         (now - their_at) / 1000.0);
                waits_told_at = f;
            }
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
    if (f != 0 && f % REPORT_FRAMES == 0) {
        host_log("net: link at frame %u: %u packets had, %u lost (%.1f%%), the longest gap between them %.1f ms; %u waits "
                 "over 1 ms, %.1f ms in all, the worst %.1f ms; %u desyncs", (unsigned)f, (unsigned)got, (unsigned)lost,
                 got + lost ? lost * 100.0 / (got + lost) : 0.0, gap_most_us / 1000.0, (unsigned)waits,
                 wait_total_us / 1000.0, wait_worst_us / 1000.0, (unsigned)desyncs);
        got = lost = 0;
        gap_most_us = 0;
        waits = wait_worst_us = 0, wait_total_us = 0;
    }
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
