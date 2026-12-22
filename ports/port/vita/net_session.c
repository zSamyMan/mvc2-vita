/*
 * net_session.c  A Versus between two PS Vitas (net_session.h, ports/MULTIPLAYER.md, ports/GEKKONET.md), over whichever
 * link the rooms found the other on (net_link.h: AdHoc, UDP on the Wi-Fi network, or the internet).
 *
 * The start: rather than the host's 32 MB of RAM and the port's own state (its textures' table, its open files, the
 * game's stack), both consoles start the game's program again at the same frame, from the same memory card (the
 * host's: its characters, colours and extras, its options), with the same settings: the game is the same from its
 * first frame on the same controls. What the port lets the game read that could differ is made the same for the
 * session: the frame count (from 0), the library's random numbers (nlRand), the clock (the host's time at the start,
 * on by the frames), SECRET_FACTOR (the host's), the disc's reads (complete a fixed number of frames after they are
 * asked: dc_gd.c), the touch screen and the debug options (off).
 *
 * The frames: GekkoNet's session, delay-based (net_gekko.c), as the upstream 3DS plays: each console's controls for a
 * frame sent the delay's frames ahead, each frame run once both sides' controls for it are in. The host plays as
 * player 1, the guest as player 2. Until the game reaches VERSUS (on its own: home_menu.c asks), its logos and title
 * passed over (sys_mode.c asks host_net_fast).
 *
 * The check: a rolling sum of the game's data and bss (a 64th of it hashed each frame, below), which GekkoNet's health
 * checks compare: the two games out of step end the session.
 *
 * The end: back on the main menu after the Versus, the other gone, or out of step: both start the program again,
 * each on its own card and settings (the guest's own card never touched: the host's was kept apart, net_vmu_A1.bin).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <psp2/display.h>

#include "menu_gfx.h"
#include "naomi_host.h"
#include "net_proto.h"
#include "rd_vgl.h"
#include "net_room.h"
#include "net_session.h"
#include "mods_hooks.h"

int game_restart(void);                 /* start.c: the program started again */
extern uint32_t nl_random_next;         /* nlmath.c */
void* ADXT_Create(int32_t maxnch, void* work, int32_t worksize);     /* dc_adx.c */
void ADXT_Stop(void* adxt);
void pdInitPeripheral(int32_t logic, void* recvbuf, void* sendbuf);  /* dc_shinobi.c */

/* net_gekko.c: the session's frames */
void net_gekko_open(int host, uint32_t session, int delay, int netcode);
int net_gekko_delay(void);
int net_gekko_rollback_shown(void);
void net_gekko_close(void);
int net_gekko_ping_ms(void);

static volatile int state;              /* NS_* */
static int delay = NET_DELAY_MIN;       /* frames between a control's reading and its frame: the host's pick
                                           (net_room.c, from the round trip), the same on both */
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
static int want_window;                                     /* the ROLLBACK box: the frames guessed at most, 0 AUTO */
static char names[2][32];                                   /* player 1's (the host's) and 2's */
static int frames_shown;
static int session_netcode;                /* as vita_net_rollback_wanted gives it: the host's */
static int want_fight_time = 2;            /* the TIME LIMIT box: the game's round_time_no (99, the game's own default) */
static int session_fight_time = -1;        /* the session's, the host's box (-1: the card's GAME OPTION) */
static int rooms_again;                    /* the session left by its players: the rooms' menu again */

void vita_net_set_netcode(int rb, int shown, int delay_box, int window) {
    want_rollback = rb, want_frames = shown, want_delay = delay_box > 8 ? 8 : delay_box;
    want_window = window <= 0 ? 0 : window < 2 ? 2 : window > 8 ? 8 : window;
}

/* the rooms', as the session starts: the two players' names (the host's first) */
void net_session_names(const char* p1, const char* p2) {
    snprintf(names[0], sizeof names[0], "%s", p1 != NULL ? p1 : "");
    snprintf(names[1], sizeof names[1], "%s", p2 != NULL ? p2 : "");
}

/* the host's NET_SESSION.netcode: bit 0 rollback, bits 1-3 the ROLLBACK box's frames - 2 (7 AUTO), bits 4-7 the
   delay's box + 1 (0 AUTO): with ROLLBACK the delay under it, with DELAY the whole delay */
int vita_net_rollback_wanted(void) {
    int box = want_delay >= 0 ? (want_delay + 1) << 4 : 0;
    return want_rollback ? 1 | (want_window ? want_window - 2 : 7) << 1 | box : box;
}

void vita_net_set_fight_time(int t) {
    want_fight_time = t >= 0 && t <= 3 ? t : 2;
}

int vita_net_fight_time_wanted(void) {
    return want_fight_time;
}

void net_session_fight_time(int t) {
    session_fight_time = t >= 0 && t <= 3 ? t : -1;
    host_log("net: the session's TIME LIMIT: %s", t == 0 ? "30" : t == 1 ? "60" : t == 2 ? "99" : t == 3 ? "none"
                                                   : "the card's");
}

/* the game's (host_net.c): the session's TIME LIMIT, -1 out of one */
int vita_net_fight_time(void) {
    return state != NS_OFF ? session_fight_time : -1;
}

int vita_net_rooms_again(void) {
    return rooms_again;
}

void vita_net_rooms_again_done(void) {
    rooms_again = 0;
}

void net_session_netcode(int rb, int online) {
    session_netcode = rb;
    frames_shown = online && want_frames;
#ifdef MVC2_PC_GUEST
    frames_shown = 1;      /* the guest's frames drawn now and then (pc_view.txt): the HUD as a console's */
#endif
}

int host_hud_drawn(void);   /* nl_obj.c: the fight's gauges drawn in this frame */

/* the renderer's, as a frame is handed to it (rd_vgl.c): the ping and the delay between the hyper gauges, in a
   session's fight (NULL: none) */
/* while the fight's gauges are drawn (kept 10 frames past the last that drew them: no flicker) */
static int hud_on(void) {
    static unsigned seen_at;
    if (host_hud_drawn()) {
        seen_at = host_frame();
        return 1;
    }
    return host_frame() - seen_at <= 10;
}

const char* vita_net_hud_text(void) {
    static char text[64];
    static unsigned ping_shown_at;
    static int ping_shown, rb_shown;
    int n;
    if (state != NS_VERSUS || !frames_shown || !hud_on()) {
        return NULL;
    }
    /* the ping (the round trip, as games show it) and the frames the last corrections ran again, changed on screen
       at most 4 times a second */
    if (host_frame() - ping_shown_at >= 15 || ping_shown_at == 0) {
        ping_shown = net_gekko_ping_ms();
        rb_shown = net_gekko_rollback_shown();
        ping_shown_at = host_frame();
    }
    if (ping_shown < 0) {
        n = snprintf(text, sizeof text, "PING --  DELAY %d", net_gekko_delay());
    } else {
        n = snprintf(text, sizeof text, "PING %dms  DELAY %d", ping_shown, net_gekko_delay());
    }
    if (rb_shown >= 0 && n > 0 && n < (int)sizeof text) {
        snprintf(text + n, sizeof text - (size_t)n, "  ROLLBACK %dF", rb_shown);
    }
    return text;
}

/* the renderer's (rd_vgl.c): the players' names under the life gauges, in a session's fight */
/* REMATCH's question up (src/vs_sys.c: over the win screen, no gauges there): the names shown, just above its boxes */
int vita_net_names_low(void) {
    return state == NS_VERSUS && host_rematch != NULL && host_rematch()->asking;
}

int vita_net_hud_names(char* p1, char* p2, int n) {
    if (state != NS_VERSUS || (names[0][0] == 0 && names[1][0] == 0) || (!hud_on() && !vita_net_names_low())) {
        return 0;
    }
    snprintf(p1, (size_t)n, "%s", names[0]);
    snprintf(p2, (size_t)n, "%s", names[1]);
    return 1;
}

int net_session_state(void) {
    return state;
}

#ifdef MVC2_PC_GUEST
int vita_net_delay(void) {      /* pc_guest.c */
    return net_gekko_delay();
}
#endif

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
    host_log("net: the session ends at frame %u: %s", (unsigned)host_frame(), why);
}

/* the debug menu's NET LOOPBACK TEST (net_gekko.c): a session as the host, the other side made up on this console;
   the HUD's ping and delay shown */
void net_session_loopback(int frames_ahead) {
    frames_shown = 1;
    session_netcode = vita_net_rollback_wanted();
    net_session_names("HOST", "LOOPBACK");
    net_session_begin(1, (uint32_t)sceKernelGetProcessTimeWide() | 1u, (uint32_t)time(NULL), host_unlock, frames_ahead,
                      NULL);
}

/* the session over and its end not yet done (the frames meanwhile run on the controls as they are) */
int net_session_ending(void) {
    return restart_req;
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
    if (!restart_req) {
        return;
    }
    restart_req = 0;
    if (!restart_session && conn_lost && state == NS_VERSUS) {
        lost_screen();
    }
    conn_lost = 0;
    net_gekko_close();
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
    fast = 1;
    /* two empty frames first: the render thread done with the last ones' textures before they are freed */
    host_present();
    host_present();
    /* the port's state the game reads, as at a first start */
    ADXT_Stop(ADXT_Create(0, NULL, 0));
    host_log("net: the game's program started again %s", restart_session ? "for the session" : "after it");
    game_restart();
    nl_random_next = 1;
    pdInitPeripheral(0, NULL, NULL);
    if (restart_session) {
        net_gekko_open(host, session, delay, session_netcode);
    }
}

/* ---- the check: a 64th of the game's data and bss hashed (net_gekko.c's rolling sum takes one a frame) ---- */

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
       look like one (shl06_02_unk_tbl's bytes 132, 131, 131, 130) then differ with each console's load address.
       Nor such an address scaled down as a float, 0x808 to 0x80F (-1e-38 to -2e-38, nothing on screen): some moves give
       the burst effects a point whose z they never set, the stack's, and a tenth of it is kept (the false desyncs at
       frames 2352 and 26928 of the first real sessions) */
#ifdef MVC2_HUNT
    const uint32_t from = 0x81000000u;      /* VITA/pc-guest/cacar.sh looks for them */
#else
    const uint32_t from = 0x80800000u;
    if (w >= 0x00800000u && w < 0x01000000u) {      /* the same with its sign turned (set07_00's, frame 21412) */
        return 0;
    }
#endif
    if (w >= from && w < 0xC0000000u && !(w >= 0x8C000000u && w < 0x8E000000u) &&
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

/* the k-th 64th's hash, the same on both consoles */
uint32_t vita_net_sum_part(unsigned k) {
    uint32_t at, len;
    return chunk_hash((int)(k % CHUNKS), &at, &len, NULL);
}

/* the words the k-th 64th's hash takes, as they are (net_record.c) */
unsigned vita_net_part_words(unsigned k, uint32_t* out, unsigned most) {
    const HOST_SPAN* s = &dc_program.span;
    uint32_t total = span_bytes(), size = (total / CHUNKS + 3) & ~3u, from = k % CHUNKS * size, to = from + size;
    uint32_t data = (uint32_t)(s->data_end - s->data), in_data;
    to = to > total ? total : to;
    to = to > from + most * 4 ? from + most * 4 : to;
    if (to <= from) {
        return 0;
    }
    in_data = from >= data ? 0 : to <= data ? to - from : data - from;
    memcpy(out, s->data + from, in_data);
    if (to - from > in_data) {
        memcpy((char*)out + in_data, s->bss + (from + in_data - data), to - from - in_data);
    }
    return (to - from) / 4;
}

/* what the session started with (net_record.c) */
void vita_net_params(uint32_t* clock, uint32_t* unlock) {
    *clock = clock_base, *unlock = (uint32_t)session_unlock;
}

/* ---- the game's hooks (host_net.c) ---- */

/* the main menu in a session: 1 on the way to VERSUS, 2 back on it after the Versus */
int vita_net_session(void) {
    return state == NS_BOOT ? 1 : state == NS_VERSUS ? 2 : 0;
}

void vita_net_versus_begun(void) {
    if (state == NS_BOOT) {
        state = NS_VERSUS;
        host_log("net: the session's Versus begins at frame %u", (unsigned)host_frame());
    }
}

int vita_net_fast(void) {
    return fast;
}

void vita_net_at_menu(void) {
    if (fast) {
        fast = 0;
        host_log("net: the mode menu reached at frame %u", (unsigned)host_frame());
    }
}

/* the rooms' menu's OPTIONS: its page again once OPTION MODE is left (home_menu.c's rooms_again) */
void net_session_rooms_again(void) {
    rooms_again = 1;
}

void vita_net_session_over(void) {
    if (state == NS_VERSUS && !restart_req) {
        rooms_again = 1;    /* left by its players: the rooms' menu again once the program has started over */
    }
    net_session_end("back on the main menu");
}
