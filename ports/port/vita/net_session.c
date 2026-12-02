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
static int delay = NET_DELAY_MIN;       /* frames between a control's reading and its frame at the session's start:
                                           the host's pick (net_room.c), the same on both; the frames before it have
                                           no controls on either */
static int cur_delay = NET_DELAY_MIN;   /* the delay now: with rollback it changes with the game (the fight: the
                                           DELAY box's; the menus and the select: more, from the round trip), each
                                           console on its own (a frame's controls are sent once, whatever the delay) */
static uint32_t last_target;            /* the last frame ours were set for */
static int delay_box = -1;              /* the host's DELAY box (-1 AUTO) */
static int host;
static uint32_t session, clock_base;
static int session_unlock, own_unlock = -1;
static char card[256];
static volatile int restart_req, restart_session;   /* the program to start again, in a session or not */
static char end_why[64];
static int fast;                        /* the program started again: straight to the mode menu (net_hooks.h) */
static int conn_lost;                   /* the session ended by the other console gone: the CONNECTION LOST screen */

/* the netcode: the ONLINE boxes (net_menu.c) and the session's (the host's choice) */
static int want_rollback, want_frames, want_delay = -1;     /* want_delay: the DELAY box, -1 AUTO */
static int rollback, frames_shown;
static uint32_t rb_recent, rb_recent_at;        /* the most frames run on guesses lately, for the screen */
static int rb_pending;                  /* rollback (below): a frame saved, its guesses not all confirmed */
static float ahead_avg, their_ahead;    /* the time sync's (below) */
static uint32_t sync_at, sync_stalls;
static volatile uint64_t latest_at;     /* when the other's latest frame came (copies sent again don't count) */
static uint32_t frame;                  /* the next frame's number (below) */
int vita_state_live(int on);            /* net_state.c: the rollback's save made, or let go */

void vita_net_set_netcode(int rb, int shown, int delay_box) {
    want_rollback = rb, want_frames = shown, want_delay = delay_box;
}

/* the host's NET_SESSION.netcode: bit 0 rollback, bits 4-6 the DELAY box + 1 (0 AUTO) */
int vita_net_rollback_wanted(void) {
    return want_rollback ? 1 | (want_delay >= 0 ? (want_delay + 1) << 4 : 0) : 0;
}

void net_session_netcode(int rb, int online) {
    rollback = rb & 1;
    delay_box = (rb >> 4) != 0 ? (rb >> 4) - 1 : -1;
    frames_shown = online && want_frames;
}

/* the round trip in the session, from the packets' clocks: the other's last t_send and when it came; the smoothed
   round trip (microseconds, 0 before one), its least and most this report */
static volatile uint32_t echo_t, echo_at, rtt_us, rtt_least, rtt_most;
static uint32_t ping_shown_ms, ping_shown_at;

int host_hud_drawn(void);   /* nl_obj.c: the fight's gauges drawn in this frame */

/* the renderer's, as a frame is handed to it (rd_vgl.c): the frames shown between the hyper gauges, in a session's
   fight (NULL: none) */
const char* vita_net_hud_text(void) {
    static char text[48];
    static unsigned seen_at;
    if (state != NS_VERSUS || !frames_shown) {
        return NULL;
    }
    /* while the fight's gauges are drawn (kept 10 frames past the last that drew them: no flicker) */
    if (host_hud_drawn()) {
        seen_at = host_frame();
    } else if (host_frame() - seen_at > 10) {
        return NULL;
    }
    /* the ping: the round trip, as games show it, changed on screen at most 4 times a second */
    if (host_frame() - ping_shown_at >= 15 || ping_shown_at == 0) {
        ping_shown_ms = (rtt_us + 500) / 1000;
        ping_shown_at = host_frame();
    }
    {
        char ping[16];
        if (rtt_us == 0) {
            snprintf(ping, sizeof ping, "--");
        } else {
            snprintf(ping, sizeof ping, "%ums", (unsigned)ping_shown_ms);
        }
        if (rollback) {
            /* the most frames run on guesses in the last second */
            unsigned rb = frame - rb_recent_at <= 60 ? rb_recent : 0;
            snprintf(text, sizeof text, "PING %s  DELAY %d  ROLLBACK %u", ping, cur_delay, rb);
        } else {
            snprintf(text, sizeof text, "PING %s  DELAY %d", ping, delay);
        }
    }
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
static uint32_t last_hash_frame = ~0u, desyncs, told_at, waits_told_at, dumps;

/* the last input packet, for the rooms' thread to send again (AdHoc loses them in bursts: a copy 4 and 8 ms later
   gets through where the next frame's would come 16.7 ms late, and the other console wait for it) */
static pthread_mutex_t last_lock = PTHREAD_MUTEX_INITIALIZER;
static NET_INPUT last_pkt;
static int last_copies = RESENDS;
static uint64_t last_pkt_us;

/* the link, for the log: the other's packets (lost by their numbers), its latest frame, our waits */
static volatile uint32_t their_seq, their_latest, got, lost;
static volatile uint32_t their_top;     /* the latest frame the other's controls came for */
static volatile int their_cur = NET_DELAY_MIN, their_ask;      /* its delay now, and the one it asks of this one */
static int my_ask, ask_need, ask_prev;  /* out of a fight: the delay asked of the other (the worst need of this window
                                           and the last, ASK_WINDOW frames each) */
static uint32_t ask_at;
#define ASK_WINDOW 600
static volatile uint64_t their_at;
static volatile uint32_t gap_most_us;   /* the longest the other's packets stopped coming, this report's */
static uint32_t waits, wait_worst_us;
static uint64_t wait_total_us;


static void stamp(NET_INPUT* p) {
    uint32_t now = (uint32_t)sceKernelGetProcessTimeWide();
    float a = ahead_avg * 256.0f;
    p->ahead_q8 = (int16_t)(a > 32000.0f ? 32000 : a < -32000.0f ? -32000 : (int)a);
    p->cur_delay = (uint8_t)cur_delay;
    p->ask_delay = (uint8_t)my_ask;
    p->t_send = now;
    p->t_echo = echo_t;
    p->t_hold = echo_at != 0 ? now - echo_at : 0;
}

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
    /* with rollback the DELAY box may go to 0 (pure rollback); lockstep needs its 2 at least */
    delay = frames_ahead >= (rollback ? 0 : NET_DELAY_MIN) && frames_ahead <= NET_DELAY_MAX ? frames_ahead
                                                                                             : NET_DELAY_MIN;
    session = id;
    clock_base = clock;
    session_unlock = unlock;
    snprintf(card, sizeof card, "%s", card_path != NULL ? card_path : "");
    cur_delay = delay;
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
    rb_pending = 0, rb_recent = rb_recent_at = 0;
    ahead_avg = their_ahead = 0.0f, sync_at = 0, sync_stalls = 0, latest_at = 0;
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
    cur_delay = delay;
    last_target = (uint32_t)delay - 1u;
    for (i = 0; i < RING; i++) {
        mine[i] = 0;
        theirs_frame[i] = ~0u;
        my_hash_frame[i] = ~0u;
        their_hash_frame[i] = ~0u;
    }
    last_hash_frame = ~0u, desyncs = 0, told_at = 0, waits_told_at = 0, dumps = 0;
    pthread_mutex_lock(&last_lock);
    last_copies = RESENDS;
    pthread_mutex_unlock(&last_lock);
    their_seq = their_latest = got = lost = 0, their_at = 0;
    their_top = 0, their_cur = delay, their_ask = 0;
    my_ask = ask_need = ask_prev = 0, ask_at = 0;
    echo_t = echo_at = rtt_us = rtt_least = rtt_most = 0;
    ping_shown_ms = ping_shown_at = 0;
    waits = wait_worst_us = 0, wait_total_us = 0;
    /* two empty frames first: the render thread done with the last ones' textures before they are freed */
    host_present();
    host_present();
    /* the port's state the game reads, as at a first start */
    ADXT_Stop(ADXT_Create(0, NULL, 0));
    host_log("net: the game's program started again %s", restart_session ? "for the session" : "after it");
    vita_state_live(0);     /* the rollback's save let go (made again for a session that wants it) */
    game_restart();
    if (restart_session && rollback && !vita_state_live(1)) {
        rollback = 0;
        host_log("net: no memory for the rollback: the session plays with delay");
    }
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
    /* any word that could be an address in the console's memory (the executable, the heap) counts not at all, the
       RAM (0x8C) and its P2 mirror (0xAC) kept: a pointer's place in its segment is no help, for constants that only
       look like one (shl06_02_unk_tbl's bytes 132, 131, 131, 130) then differ with each console's load address */
    if (w >= 0x81000000u && w < 0xC0000000u && !(w >= 0x8C000000u && w < 0x8E000000u) &&
        !(w >= 0xAC000000u && w < 0xAE000000u)) {
        return 0;
    }
    return w;
}

int vita_state_bss_skipped(uint32_t off);   /* net_state.c: the buffers a rollback's save leaves out */

#define NOT_HASHED_LO 0x354E0u     /* the game's data: kb_top_tbl's offset */
#define NOT_HASHED_HI 0x367DCu     /* html_end's end */
/* the game's bss: the memory card's work (vms_sys_buf to vms_exec_name: each console's card reads and writes, never
   part of a fight; seen differing at +4898) */
#define NOT_HASHED_BSS_LO 0x3A30u
#define NOT_HASHED_BSS_HI 0x1AB34u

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
        w = (o >= NOT_HASHED_LO && o < NOT_HASHED_HI) ||
                    (o >= data + NOT_HASHED_BSS_LO && o < data + NOT_HASHED_BSS_HI) ||
                    (o >= data && vita_state_bss_skipped(o - data))
                ? 0
                : same_word(w);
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
                if (dumps < 2) {
                    /* its words as this console hashes them (the other console's log has its own: compared, the
                       words that differ) */
                    uint32_t q, e = o + piece;
                    dumps++;
                    for (q = o; q < e; q += 32) {
                        uint32_t w8[8], z;
                        for (z = 0; z < 8; z++) {
                            uint32_t oo = q + z * 4, w = 0;
                            if (oo + 4 <= span_bytes()) {
                                memcpy(&w, oo < data ? s->data + oo : s->bss + (oo - data), 4);
                            }
                            w8[z] = same_word(w);
                        }
                        host_log("net:     +%05X: %08X %08X %08X %08X %08X %08X %08X %08X", (unsigned)(q < data ? q : q - data),
                                 (unsigned)w8[0], (unsigned)w8[1], (unsigned)w8[2], (unsigned)w8[3], (unsigned)w8[4],
                                 (unsigned)w8[5], (unsigned)w8[6], (unsigned)w8[7]);
                    }
                }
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
    p.now_frame = frame;
    for (i = 0; i < NET_INPUTS; i++) {
        uint32_t f = last - (NET_INPUTS - 1) + (uint32_t)i;
        p.in[i] = (int32_t)f >= 0 ? mine[f % RING] : 0;
    }
    p.hash_frame = last_hash_frame;
    p.hash = last_hash_frame != ~0u ? my_hash[last_hash_frame % RING] : 0;
    if (last_hash_frame != ~0u) {
        memcpy(p.sub, my_sub[last_hash_frame % RING], sizeof p.sub);
    }
    stamp(&p);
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
    stamp(&p);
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
    {
        uint32_t now = (uint32_t)sceKernelGetProcessTimeWide();
        echo_t = p->t_send;
        echo_at = now;
        if (p->t_echo != 0) {
            uint32_t r = now - p->t_echo - p->t_hold;
            if (r < 2000000u) {
                rtt_us = rtt_us == 0 ? r : (rtt_us * 7 + r) / 8;
                rtt_least = rtt_least == 0 || r < rtt_least ? r : rtt_least;
                rtt_most = r > rtt_most ? r : rtt_most;
            }
        }
    }
    if (p->h.seq > their_seq) {
        if (their_seq != 0) {
            lost += p->h.seq - their_seq - 1;
        }
        their_seq = p->h.seq;
    }
    if (p->now_frame > their_latest || their_latest == 0) {
        their_latest = p->now_frame;
        latest_at = sceKernelGetProcessTimeWide();
        their_ahead = p->ahead_q8 / 256.0f;
        their_cur = p->cur_delay;
        their_ask = p->ask_delay;
    }
    if (p->frame > their_top) {
        their_top = p->frame;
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

/* ---- rollback (the ONLINE box's ROLLBACK, the host's choice): in a fight, a frame whose other controls have not
   come runs on a guess (the other's last controls, held) instead of waiting, saved first (net_state.c's ring). When
   the controls come and differ from a guess, the first frame guessed wrong is put back and the frames since run
   again, unseen and unheard, on what came (still guessing, each saved, where nothing has come). At most ROLL_MAX
   frames are guessed: past them, the frame waits as lockstep does. The delay is the host's DELAY box (AUTO: the
   round trip's, the hybrid; 0: pure rollback, every frame of the other's guessed until it comes) ---- */

#define ROLL_MAX 8
#define RB_SAVES 10     /* net_state.c's ring (SNAPS): a guess never saved over the save a fix would go back to */

void naomi_run_frame(void);
int vita_state_live_save(uint32_t frame);
int vita_state_live_load(uint32_t frame);
void vita_state_live_release(void);
void vita_state_live_resim(int on);
void vita_state_live_sample(int pending);
void vita_state_live_forget(uint32_t frame);
int vita_state_live_has(uint32_t frame);

static uint32_t rb_known;               /* with rb_pending: the first frame whose other controls have not come */
static uint32_t rb_base;                /* with rb_pending: the latest save at or before rb_known (all before it sure):
                                           a fix's farthest way back (the frames run again after a fix have none) */
static uint16_t pred[RING];             /* what each frame ran on for the other */
static uint8_t guessed[RING];           /* it was a guess */
static uint32_t rb_count, rb_frames, rb_most, rb_saves, rb_waits;      /* this report's */
static uint64_t rb_save_us, rb_load_us, rb_resim_us, rb_save_most, rb_fix_most;

/* the guess for the frames from k on: the other's controls of the frame before k (held) */
static uint16_t guess_from(uint32_t k) {
    return k >= (uint32_t)delay + 1 && theirs_frame[(k - 1) % RING] == k - 1 ? theirs[(k - 1) % RING] : 0;
}

/* the fight's delay: the DELAY box's; AUTO, the one-way time in frames (1 to 3) */
static int fight_delay(void) {
    int ms = (int)(rtt_us / 1000u), d;
    if (delay_box >= 0) {
        return delay_box;
    }
    d = (ms / 2 + 16) / 17;
    return d < 1 ? 1 : d > 3 ? 3 : d;
}

/* the menus', the select's, the fight's intro and end (lockstep, no guesses): the one-way time and a frame, or
   what the other asks for (its packets' ask_delay: our controls came that late to it lately), 2 to 8, never under
   the fight's (fd) */
static int menu_delay(int fd) {
    int ms = (int)(rtt_us / 1000u), d = (ms / 2 + 8) / 17 + 1;
    d = their_ask > d ? their_ask : d;
    d = d < 2 ? 2 : d > 8 ? 8 : d;
    return d > fd ? d : fd;
}

/* out of a fight, how late the other's controls come: at each frame's start (before any wait) the frames of them
   in hand past this one; the delay the other would need for one to spare (its own less that lead, and one), the
   worst of this window and the last asked of it */
static void ask_measure(uint32_t f) {
    int lead, need;
    if (their_top == 0 || f < (uint32_t)delay + 60u) {
        return;
    }
    /* no packet for 150 ms: the other stopped (a load of its own) or the network did, past what any delay hides */
    if (sceKernelGetProcessTimeWide() - latest_at > 150000u) {
        return;
    }
    lead = (int)(int32_t)(their_top - f);
    need = their_cur - lead + 1;
    ask_need = need > ask_need ? need : ask_need;
    if (f - ask_at >= ASK_WINDOW) {
        ask_prev = ask_need;
        ask_need = 0;
        ask_at = f;
    }
    need = ask_need > ask_prev ? ask_need : ask_prev;
    my_ask = need < 0 ? 0 : need > 8 ? 8 : need;
}

static void run_again(HOST_INPUT* in, uint32_t j, uint16_t other) {
    uint16_t local = j >= (uint32_t)delay ? mine[j % RING] : 0;
    in->player[0] = host ? local : other;
    in->player[1] = host ? other : local;
    in->coin = 0;
    in->test = 0;
    naomi_run_frame();
}

static int save_frame(uint32_t j) {
    uint64_t s0 = sceKernelGetProcessTimeWide(), sd;
    if (!vita_state_live_save(j)) {
        return 0;
    }
    sd = sceKernelGetProcessTimeWide() - s0;
    rb_saves++;
    rb_save_us += sd;
    rb_save_most = sd > rb_save_most ? sd : rb_save_most;
    return 1;
}

/* the guesses from rb_known on checked against what has come: from the first that was wrong, the frames to f put
   right (its save back, the frames run again) */
static void rb_check(HOST_INPUT* in, uint32_t f) {
    uint32_t j = rb_known, wrong = ~0u, known;
    __sync_synchronize();
    while (j < f && theirs_frame[j % RING] == j) {
        if (wrong == ~0u && guessed[j % RING] && theirs[j % RING] != pred[j % RING]) {
            wrong = j;
        }
        j++;
    }
    known = j;
    if (wrong != ~0u) {
        uint64_t t0 = sceKernelGetProcessTimeWide(), t1, t;
        uint16_t g = guess_from(known);
        /* its own save, or the nearest before it still kept (the frames between were guessed right), back to the
           base at most (kept for this: never saved over, never forgotten) */
        while (wrong > rb_base && !vita_state_live_has(wrong)) {
            wrong--;
        }
        if (!vita_state_live_load(wrong)) {
            host_log("net: rollback: no save of frame %u to put back (the base %u)", (unsigned)wrong, (unsigned)rb_base);
        } else {
            t1 = sceKernelGetProcessTimeWide();
            vita_state_live_resim(1);
            for (j = wrong; j < f; j++) {
                uint16_t o;
                int unknown = theirs_frame[j % RING] != j;
                if (j > wrong) {
                    if (j == known) {
                        save_frame(j);  /* the first still on a guess: saved anew (a later fix goes back to it) */
                    } else {
                        vita_state_live_forget(j);  /* the others' saves were of the run taken back */
                    }
                }
                o = unknown ? g : theirs[j % RING];
                pred[j % RING] = o;
                guessed[j % RING] = (uint8_t)unknown;
                run_again(in, j, o);
            }
            vita_state_live_resim(0);
            t = sceKernelGetProcessTimeWide();
            rb_count++;
            rb_frames += f - wrong;
            rb_most = f - wrong > rb_most ? f - wrong : rb_most;
            rb_load_us += t1 - t0;
            rb_resim_us += t - t1;
            rb_fix_most = t - t0 > rb_fix_most ? t - t0 : rb_fix_most;
        }
    }
    rb_known = known;
    if (rb_known >= f) {
        rb_pending = 0;
        vita_state_live_release();
    } else {
        /* the base moved up to the latest save at or before the first frame not come (every save up to it is of
           frames run on what came: those of a run taken back were forgotten) */
        uint32_t s = known;
        while (s > rb_base && !vita_state_live_has(s)) {
            s--;
        }
        rb_base = s;
    }
}

/* the other's controls for frame j waited for (ours sent again meanwhile): 0 when they never came */
static int wait_for(uint32_t j, uint32_t f) {
    uint64_t t0 = sceKernelGetProcessTimeWide(), last_send = t0, now;
    uint32_t w;
    while (theirs_frame[j % RING] != j) {
        now = sceKernelGetProcessTimeWide();
        if (now - t0 > WAIT_US) {
            net_session_end("the other console stopped answering");
            return 0;
        }
        if (now - last_send > RESEND_US) {
            send_inputs(last_target);   /* ours again, in case they were lost */
            last_send = now;
        }
        sceKernelDelayThread(200);
    }
    __sync_synchronize();
    now = sceKernelGetProcessTimeWide();
    w = (uint32_t)(now - t0);
    if (w > 1000) {
        waits++;
        wait_total_us += w;
        wait_worst_us = w > wait_worst_us ? w : wait_worst_us;
    }
    if (w > 20000 && f - waits_told_at > 60) {
        /* the other's latest frame then: behind ours, it was slow itself; level, its packets were lost */
        host_log("net: frame %u waited %.1f ms for the other's controls of frame %u (its frame %u before, a packet %.1f "
                 "ms before the end of the wait)", (unsigned)f, w / 1000.0, (unsigned)j, (unsigned)their_latest,
                 (now - their_at) / 1000.0);
        waits_told_at = f;
    }
    return 1;
}

/* ---- the two consoles kept level in time: lockstep leaves the one ahead at the very edge of its controls' arrival
   (it waits until they come, then runs on as soon as they do), so the least delay on the network makes it wait (or,
   with rollback, guess) again, while the other has twice the room. Where the other console is now, from its latest
   frame, the time since that packet came and half the round trip: when this one is a frame ahead of it on average,
   it gives up one frame (waits a vertical blank), at most once in SYNC_EVERY frames, so both have the same room ---- */

#define SYNC_EVERY 20

static void time_sync(uint32_t f) {
    uint64_t now;
    float there, ahead;
    if (latest_at == 0 || rtt_us == 0 || f < (uint32_t)delay + 30u || their_latest == 0) {
        ahead_avg = 0.0f;
        return;
    }
    now = sceKernelGetProcessTimeWide();
    there = (float)their_latest + ((float)(now - latest_at) + rtt_us * 0.5f) / 16683.0f;
    ahead = (float)f - there;
    if (ahead > 30.0f || ahead < -30.0f) {
        return;     /* a gap in the packets: not a measure */
    }
    ahead_avg += (ahead - ahead_avg) * 0.1f;
    /* each side's own view of it, the other's sent in its packets: half their difference is how far this one is
       really ahead (what both get wrong the same, the round trip's halves, cancels out) */
    if ((ahead_avg - their_ahead) * 0.5f > 0.75f && f - sync_at >= SYNC_EVERY) {
        sceDisplayWaitVblankStart();
        sync_at = f;
        sync_stalls++;
        ahead_avg -= 1.0f;
    }
}

/* the frame's controls: ours sent delay frames ahead, the other's waited for (or guessed, with rollback); the host's
   player 1 */
void vita_net_input(HOST_INPUT* in) {
    uint32_t f = frame, k = f % RING, at, len;
    uint16_t local = (uint16_t)in->player[0], other = 0, p1, p2;
    int rb_ok, in_fight;
    static uint32_t hud_at, delay_at;
    static int was_fight;
    if (state == NS_OFF) {
        return;
    }
    if (f == 0) {
        hud_at = delay_at = 0, was_fight = 0;
    }
    /* in a fight: its gauges drawn lately (a second's grace: a hyper's flash hides them) */
    if (host_hud_drawn()) {
        hud_at = f;
    }
    in_fight = state == NS_VERSUS && hud_at != 0 && f - hud_at < 60;
    /* the delay follows the game: the fight's (the DELAY box's with rollback, the session's without), or the
       menus' and the select's, from how late each one's controls reach the other (each asks the other for its
       delay). Each frame's controls are set once: a longer delay holds this frame's for the frames between, at
       once; a shorter one comes a frame at a time, on a frame whose controls are the last's (nothing dropped but a
       frame of the same), out of a fight only once it has been wanted for 2 s (the network's wobble) */
    if (!in_fight) {
        ask_measure(f);
    }
    if (f >= (uint32_t)delay) {
        int fd = rollback ? fight_delay() : delay;
        int want = in_fight ? fd : menu_delay(fd);
        if (want >= cur_delay || in_fight != was_fight) {
            delay_at = f;
        }
        if (want > cur_delay) {
            host_log("net: frame %u: the delay %d (%s; asked %d, asking %d)", (unsigned)f, want,
                     in_fight ? "the fight" : "out of a fight", their_ask, my_ask);
            cur_delay = want;
        } else if (want < cur_delay && (in_fight || f - delay_at >= 120) &&
                   local == mine[last_target % RING]) {
            cur_delay--;
            if (cur_delay == want) {
                host_log("net: frame %u: the delay %d (%s; asked %d, asking %d)", (unsigned)f, want,
                         in_fight ? "the fight" : "out of a fight", their_ask, my_ask);
            }
        }
        was_fight = in_fight;
    }
    /* ours for frame f + the delay; the frames before the session's delay have none, on both */
    while (last_target < f + (uint32_t)cur_delay) {
        last_target++;
        mine[last_target % RING] = local;
    }
    send_inputs(last_target);
    time_sync(f);
    /* guesses only in a fight */
    rb_ok = rollback && in_fight;
    for (;;) {
        uint32_t first;
        if (rb_pending) {
            rb_check(in, f);
        }
        if (f < (uint32_t)delay) {
            other = 0;
            guessed[k] = 0;
            break;
        }
        if (theirs_frame[k] == f) {
            __sync_synchronize();
            other = theirs[k];
            guessed[k] = 0;
            break;
        }
        /* a guess: up to ROLL_MAX frames from the first not come; past them (or out of a fight), waited for */
        first = rb_pending ? rb_known : f;
        if (rb_ok && f - first < ROLL_MAX && (!rb_pending || f - rb_base < RB_SAVES) && save_frame(f)) {
            other = guess_from(first);
            pred[k] = other;
            guessed[k] = 1;
            if (!rb_pending) {
                rb_pending = 1;
                rb_known = f;
                rb_base = f;
            }
            /* the screen's: the most frames run on guesses lately (what a late packet would take back) */
            if (f - first + 1 >= rb_recent || frame - rb_recent_at > 60) {
                rb_recent = f - first + 1;
                rb_recent_at = frame;
            }
            break;
        }
        rb_waits += rb_pending;
        if (!wait_for(first, f)) {
            return;
        }
    }
    if (rollback) {
        vita_state_live_sample(rb_pending);
    }
    local = f >= (uint32_t)delay ? mine[k] : 0;
    /* the check of this frame's start, once its state is sure (no guess before it) */
    if (!rb_pending || rb_known == f) {
        my_hash[k] = chunk_hash((int)(f % CHUNKS), &at, &len, my_sub[k]);
        my_hash_frame[k] = f;
        last_hash_frame = f;
        hash_compare(f);
    }
    if (f >= NET_INPUTS && their_hash_frame[(f - NET_INPUTS) % RING] == f - NET_INPUTS) {
        hash_compare(f - NET_INPUTS);
    }
    p1 = host ? local : other;
    p2 = host ? other : local;
    in->player[0] = p1;
    in->player[1] = p2;
    in->coin = 0;
    in->test = 0;
    if (f != 0 && f % REPORT_FRAMES == 0) {
        host_log("net: link at frame %u: %u packets had, %u lost (%.1f%%), the longest gap between them %.1f ms; round "
                 "trip %.1f ms (%.1f to %.1f); %u waits over 1 ms, %.1f ms in all, the worst %.1f ms; %u desyncs; %u "
                 "frames given up to keep level (%.2f ahead by this one's view, %.2f by the other's)",
                 (unsigned)f, (unsigned)got, (unsigned)lost, got + lost ? lost * 100.0 / (got + lost) : 0.0,
                 gap_most_us / 1000.0, rtt_us / 1000.0, rtt_least / 1000.0, rtt_most / 1000.0, (unsigned)waits,
                 wait_total_us / 1000.0, wait_worst_us / 1000.0, (unsigned)desyncs, (unsigned)sync_stalls,
                 (double)ahead_avg, (double)-their_ahead);
        sync_stalls = 0;
        if (rollback) {
            host_log("net: rollback at frame %u: %u saves (%.2f ms on average, the most %.2f), %u put right (%u frames run "
                     "again, the most %u at once; back %.2f ms and again %.2f ms on average, the worst fix %.2f ms), %u "
                     "waits past %d guessed frames", (unsigned)f, (unsigned)rb_saves,
                     rb_saves ? rb_save_us / 1000.0 / rb_saves : 0.0, rb_save_most / 1000.0, (unsigned)rb_count,
                     (unsigned)rb_frames, (unsigned)rb_most, rb_count ? rb_load_us / 1000.0 / rb_count : 0.0,
                     rb_count ? rb_resim_us / 1000.0 / rb_count : 0.0, rb_fix_most / 1000.0, (unsigned)rb_waits,
                     ROLL_MAX);
            rb_saves = rb_count = rb_frames = rb_most = rb_waits = 0;
            rb_save_us = rb_load_us = rb_resim_us = rb_save_most = rb_fix_most = 0;
        }
        rtt_least = rtt_most = 0;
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
