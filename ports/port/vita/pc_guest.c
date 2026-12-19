/*
 * pc_guest.c  The PC guest (MVC2_PC_GUEST, ports/PCGUEST.md): an emulator on the PC standing in for a second console.
 * It looks for online rooms, joins the first it can (net_online.c takes only a host on its own network), picks a team
 * at random and fights by the game's own computer (pc_guest_ai.c). Everything it does goes through player 2's pad, as a
 * person's would: the game's state is never touched, and the other console sees a guest like any other.
 *
 * The computer names a special move by its number; the pad makes it by the command's own table, learnt as the
 * character's module asks for it each frame (pc_guest_com).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"
#include "naomi_input.h"
#include "net_link.h"
#include "net_record.h"
#include "net_room.h"
#include "net_session.h"
#include "pc_guest.h"
#include "mods_hooks.h"

int vita_net_delay(void);       /* net_session.c */
extern int net_online_first;    /* net_online.c */

enum { UP = 0x2000, DOWN = 0x1000, FORWARD = 0x0800, BACK = 0x0400, LEVER = 0x3c00, LP = 0x0200, HP = 0x0100, A1 = 0x0080,
       LK = 0x0040, HK = 0x0020, A2 = 0x0010, PUNCH = LP | HP, KICK = LK | HK, LIGHT = LP | LK, HEAVY = HP | HK,
       BUTTONS = 0x03f0 };
enum { ALL_SW = 0x8000, NO_SW = 0x0080 };               /* com.h's */
enum { N_DASH = 10, N_BACK_DASH = 11, N_SJUMP = 13, N_AIR_DASH = 26 };  /* pl_def.h's */

int pc_guest_thinking, pc_guest_act;

static uint64_t now_us(void) {
    return sceKernelGetProcessTimeWide();
}

unsigned pc_guest_random(void) {
    static uint32_t x;
    while (x == 0) {
        sceKernelGetRandomNumber(&x, sizeof x);
    }
    x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    return x >> 7;
}

static int pick(int n) {
    return (int)(pc_guest_random() % (unsigned)n);
}

/* a test of the guest against itself (ux0:data/mvc_2/pc_host.txt there): this one makes the room, starts the Versus and
   plays player 1, the same way */
static int hosting(void) {
    static int on = -1;
    if (on < 0) {
        FILE* f = fopen("ux0:data/mvc_2/pc_host.txt", "r");
        on = f != NULL;
        if (f != NULL) {
            fclose(f);
        }
    }
    return on;
}

/* ---- a test's netcode and distance: ux0:data/mvc_2/pc_net.txt, "NETCODE LAG JITTER MASH FRAMES OPS" ----

   NETCODE as the host's NET_SESSION has it (1 rollback, + 16 * (the DELAY box + 1)); each GekkoNet message from the
   other side is kept LAG ms, and up to JITTER more. MASH not 0: in a fight, buttons and the stick at random for 1 to
   MASH frames each, for as many wrong guesses as can be. FRAMES: the session ends there (its record is
   written). OPS 1: each sound asked for stands for a file opened (net_gekko.c's vita_gekko_disc_op). Without the file: delay-based, no distance (a console's host
   says its own netcode, and the guest follows). */

static int net_test[6], net_test_read;

static void net_test_look(void) {
    FILE* f;
    if (net_test_read) {
        return;
    }
    net_test_read = 1;
    f = fopen("ux0:data/mvc_2/pc_net.txt", "r");
    if (f != NULL) {
        if (fscanf(f, "%d %d %d %d %d %d", &net_test[0], &net_test[1], &net_test[2], &net_test[3],
                   &net_test[4], &net_test[5]) < 1) {
            net_test[0] = 0;
        }
        fclose(f);
        host_log("guest: a test's netcode %d, %d ms away (up to %d more)", net_test[0], net_test[1], net_test[2]);
    }
}

int pc_guest_net_rollback(void) {
    net_test_look();
    return net_test[0];
}

int pc_guest_net_ops(void) {
    net_test_look();
    return net_test[5];
}

int pc_guest_net_rtt(void) {
    net_test_look();
    return 2 * net_test[1] + net_test[2];
}

uint64_t pc_guest_net_lag_us(void) {
    net_test_look();
    return (uint64_t)net_test[1] * 1000u + (net_test[2] > 0 ? pc_guest_random() % ((unsigned)net_test[2] * 1000u) : 0);
}

/* ---- a recorded session run again ----

   ux0:data/mvc_2/replay.bin (a sessao_<session>.bin, or one with the console's last frames joined: desync.py) and
   pc_replay.txt (1: the computer thinks meanwhile, as it did; 0: it doesn't) there at the start. The session starts as
   it did, with the record's card, clock and settings, and plays its controls. Each frame's sum is held against the
   record's; the game's state at its last frame goes to sessao_<session>.bin as any session's. */

static REC_HEAD rp;
static REC_FRAME* rp_frames;
static int rp_on = -1, rp_think, rp_begun;
static unsigned rp_bad;
static const char rp_card[] = "ux0:data/mvc_2/replay_vmu.bin";

int pc_guest_replaying(void) {
    if (rp_on < 0) {
        FILE* f = fopen("ux0:data/mvc_2/pc_replay.txt", "r");
        rp_on = 0;
        if (f != NULL) {
            uint8_t* c = NULL;
            if (fscanf(f, "%d", &rp_think) != 1) {
                rp_think = 0;
            }
            fclose(f);
            f = fopen("ux0:data/mvc_2/replay.bin", "rb");
            if (f != NULL && fread(&rp, sizeof rp, 1, f) == 1 && rp.magic == REC_MAGIC && rp.first == 0 && rp.frames > 0 &&
                rp.frames <= 1000000 && rp.card > 0 && rp.card <= 1024 * 1024 &&
                (rp_frames = malloc(rp.frames * sizeof *rp_frames)) != NULL && (c = malloc(rp.card)) != NULL &&
                fread(rp_frames, sizeof *rp_frames, rp.frames, f) == rp.frames &&
                fseek(f, -(long)rp.card, SEEK_END) == 0 && fread(c, 1, rp.card, f) == rp.card) {
                FILE* o = fopen(rp_card, "wb");
                if (o != NULL) {
                    rp_on = fwrite(c, 1, rp.card, o) == rp.card;
                    rp_on = fclose(o) == 0 && rp_on;
                }
            }
            if (f != NULL) {
                fclose(f);
            }
            free(c);
            host_log(rp_on ? "replay: session %08X, %u frames, the computer %s" : "replay: replay.bin can't be used",
                     (unsigned)rp.session, (unsigned)rp.frames, rp_think ? "thinking" : "still");
        }
    }
    return rp_on;
}

int pc_guest_replay_pads(unsigned f, uint32_t* pads) {
    if (f >= rp.frames) {
        return 0;
    }
    *pads = rp_frames[f].pads;
    return 1;
}

void pc_guest_replay_sum(unsigned f, uint32_t sum) {
    if (sum != rp_frames[f].sum && rp_bad++ == 0) {
        host_log("replay: frame %u differs: %08X now, %08X in the record", f, (unsigned)sum, (unsigned)rp_frames[f].sum);
    }
    if (f + 1 == rp.frames) {
        host_log("replay: %u frames run, %u differ%s", (unsigned)rp.frames, rp_bad, rp_bad ? "" : ": the same");
        net_session_end("the replay is over");
    }
}

void pc_guest_replay_over(void) {
    host_log("replay: over");       /* VITA/pc-guest/repetir.sh waits for this */
}

/* ---- the rooms ---- */

/* ---- the rooms joined: ux0:data/mvc_2/pc_rooms.txt, a name a line (the host's, as the lobby shows it) ---- */

#define ROOM_NAMES 8
static char room_names[ROOM_NAMES][32];
static int n_room_names = -1;

int pc_guest_room_names(void) {
    if (n_room_names < 0) {
        FILE* f = fopen("ux0:data/mvc_2/pc_rooms.txt", "r");
        char line[64];
        n_room_names = 0;
        while (f != NULL && n_room_names < ROOM_NAMES && fgets(line, sizeof line, f) != NULL) {
            size_t n = strcspn(line, "\r\n");
            line[n] = 0;
            if (n > 0 && line[0] != '#') {
                snprintf(room_names[n_room_names++], sizeof room_names[0], "%s", line);
                host_log("guest: rooms named \"%s\" joined, from any network", line);
            }
        }
        if (f != NULL) {
            fclose(f);
        }
    }
    return n_room_names;
}

int pc_guest_room_named(const char* name) {
    int i;
    for (i = 0; i < pc_guest_room_names(); i++) {
        if (strcasecmp(name, room_names[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* ux0:data/mvc_2/pc_pad.txt (the tests' pictures of the menus): lines of a frame and a pad (hex, the game's: 8000
   START, 0200 the first button, 2000 up, 1000 down), each pressed from its frame for 6 frames, a third number 2 for
   the second player's; no rooms then */
#define PAD_MOST 256
static struct { unsigned frame, pad, side; } pad_script[PAD_MOST];
static int pad_n = -1;
static int pad_scripted(void) {
    if (pad_n < 0) {
        FILE* f = fopen("ux0:data/mvc_2/pc_pad.txt", "r");
        char line[64];
        pad_n = 0;
        while (f != NULL && fgets(line, sizeof line, f) != NULL && pad_n < PAD_MOST) {
            int got = sscanf(line, "%u %x %u", &pad_script[pad_n].frame, &pad_script[pad_n].pad, &pad_script[pad_n].side);
            if (got >= 2) {
                if (got < 3 || pad_script[pad_n].side != 2) {
                    pad_script[pad_n].side = 1;
                }
                pad_n++;
            }
        }
        if (f != NULL) {
            fclose(f);
            host_log("guest: pc_pad.txt: %d presses, no rooms", pad_n);
        } else {
            pad_n = 0;
            return 0;
        }
        pad_n = pad_n > 0 ? pad_n : -2;
    }
    return pad_n != 0;
}

/* the port's menus' presses (lines "M ms buttons", sceCtrl's bits, hex): from the first menu's ask, ms later, 100 ms
   each; the game's frames stand still under these menus */
#define MENU_MOST 32
static struct { unsigned ms, pad; } menu_script[MENU_MOST];
static int menu_n = -1;
uint32_t pc_guest_menu_pad(void) {
    static uint64_t t0, last;
    uint64_t t = now_us();
    uint32_t b = 0;
    int i;
    if (menu_n < 0) {
        FILE* f = fopen("ux0:data/mvc_2/pc_pad.txt", "r");
        char line[64];
        menu_n = 0;
        while (f != NULL && fgets(line, sizeof line, f) != NULL && menu_n < MENU_MOST) {
            if (sscanf(line, "M %u %x", &menu_script[menu_n].ms, &menu_script[menu_n].pad) == 2) {
                menu_n++;
            }
        }
        if (f != NULL) {
            fclose(f);
        }
    }
    if (menu_n == 0) {
        return 0;
    }
    if (t0 == 0 || t - last > 1000000) {
        t0 = t;     /* a menu opened (the start's look at SELECT is one too, alone) */
    }
    last = t;
    for (i = 0; i < menu_n; i++) {
        uint64_t at = t0 + (uint64_t)menu_script[i].ms * 1000;
        if (t >= at && t < at + 100000) {
            b |= menu_script[i].pad;
        }
    }
    return b;
}

void pc_guest_rooms(void) {
    static int open, asked, told_state = -1;
    static uint64_t wait_until, idle_since;
    static char told[NR_ROOMS][96];
    static NR_VIEW v;
    uint64_t t = now_us();
    int i;
    if (pad_scripted()) {
        return;
    }
    if (pc_guest_replaying()) {
        if (!rp_begun && host_frame() > 120) {
            rp_begun = 1;
            net_session_begin(0, rp.session, rp.clock, (int)rp.unlock, (int)rp.delay, rp_card);
        }
        return;
    }
    if (net_session_state() != NS_OFF) {
        open = 0;           /* the session closes the rooms as it ends */
        asked = 0;
        wait_until = t + 3000000;
        return;
    }
    if (net_session_ending() || t < wait_until) {
        return;
    }
    if (!open) {
        memset(told, 0, sizeof told);
        host_log("guest: looking for rooms");
        net_room_open(&net_link_online);
        open = 1, asked = 0;
        return;
    }
    net_room_view(&v);
    if (v.state != told_state) {
        told_state = v.state;
        if (v.note[0] != 0) {
            host_log("guest: %s", v.note);
        }
    }
    if (v.state == NR_FAILED) {
        net_room_close();
        open = 0;
        wait_until = t + 15000000;
        return;
    }
    if (hosting()) {
        if (v.state == NR_IDLE) {
            net_room_host();
            wait_until = t + 1000000;
        } else if (v.state == NR_PAIRED && v.ping_worst_ms >= 0) {
            net_room_start();
            wait_until = t + 2000000;
        }
        return;
    }
    if (v.state != NR_IDLE) {
        idle_since = 0;
        return;
    }
    if (idle_since == 0) {
        idle_since = t;
    }
    if (t - idle_since > 40000000 && v.rooms == 0) {
        /* no room on this broker: the other one looked at, where a console goes when its first doesn't answer */
        net_online_first ^= 1;
        idle_since = 0;
        net_room_close();
        open = 0;
        return;
    }
    if (asked) {            /* not let in, or the room closed */
        asked = 0;
        wait_until = t + 5000000;
        return;
    }
    for (i = 0; i < v.rooms; i++) {
        if (v.room[i].why[0] == 0 && (pc_guest_room_names() == 0 || pc_guest_room_named(v.room[i].name))) {
            host_log("guest: joining the room \"%s\"", v.room[i].name);
            net_room_join(i);
            asked = 1;
            wait_until = t + 1000000;
            return;
        }
        {
            char line[96];
            snprintf(line, sizeof line, "%.31s: %.47s", v.room[i].name, v.room[i].why);
            if (strcmp(line, told[i]) != 0) {
                snprintf(told[i], sizeof told[i], "%s", line);
                host_log("guest: a room not joined, %s", line);
            }
        }
    }
}

/* ---- the commands' tables ---- */

static struct {
    const uint16_t* com;
    uint8_t kind;
} known[64][128];

void pc_guest_com(int kind, const uint16_t* com, int pl_type) {
    int no = *(const uint8_t*)&com[2] & 127;
    if (pl_type >= 0 && pl_type < 64) {
        known[pl_type][no].com = com;
        known[pl_type][no].kind = (uint8_t)kind;
    }
}

/* the game's own, not asked through its modules (pl_com.c) */
static const uint16_t snapback[] = { 3, 0, 124, 0, DOWN, DOWN | FORWARD, FORWARD, A1 | A2 };
static const uint16_t counter[] = { 3, 0, 125, 0, BACK, DOWN | BACK, DOWN, A1 | A2 };

/* ---- what is being pressed: steps of a stick (forward and back by the facing) and buttons, for some frames ---- */

#define STEPS 96
static struct {
    uint16_t sw;
    uint8_t frames, abs;    /* abs: the stick as the pad gives it */
} step[STEPS];
static int step_n, step_i, step_left, rest;     /* rest: frames until what was pressed is seen in the game */

static void add(unsigned sw, int frames, int abs) {
    if (step_n < STEPS && frames > 0) {
        step[step_n].sw = (uint16_t)sw, step[step_n].frames = (uint8_t)(frames > 250 ? 250 : frames), step[step_n].abs = (uint8_t)abs;
        step_n++;
    }
}

static void begin(void) {
    step_n = step_i = 0;
    step_left = 0;
}

/* a command's last buttons: the punch or the kick the computer wants, of those that do it */
static unsigned button(unsigned mask, int all, const GUEST_WISH* w) {
    unsigned b;
    mask &= BUTTONS;
    if (all) {
        return mask;
    }
    b = mask & (w->kick ? KICK : PUNCH) & (w->heavy ? HEAVY : LIGHT);
    b = b ? b : mask & (w->heavy ? HEAVY : LIGHT);
    b = b ? b : mask;
    if (b == (A1 | A2)) {
        return pick(2) ? A1 : A2;
    }
    return b & (~b + 1);
}

static int command(const GUEST_WISH* w) {
    static const uint16_t turn[4] = { FORWARD, DOWN, BACK, UP };
    const uint16_t* com = NULL;
    int kind = GC_NONE, i, no = w->special_no & 127;
    unsigned b;
    begin();
    switch (no) {
    case 122:               /* a partner tagged in: both light or both heavy */
        add(pick(2) ? LIGHT : HEAVY, 2, 0);
        return 1;
    case 123:               /* a partner called: the button let go */
        add(pick(2) ? A1 : A2, 2, 0);
        add(0, 2, 0);
        return 1;
    case 126:               /* the team's hypers: both assist buttons */
        add(0, 2, 0);
        add(A1 | A2, 2, 0);
        return 1;
    case 124: com = snapback, kind = GC_MOTION; break;
    case 125: com = counter, kind = GC_MOTION; break;
    default:
        if (w->pl_type < 64) {
            com = known[w->pl_type][no].com, kind = known[w->pl_type][no].kind;
        }
    }
    if (com == NULL) {
        return 0;
    }
    add(0, 1, 0);
    switch (kind) {
    case GC_MOTION:
        for (i = 0; i < com[0] && i < 16; i++) {
            add(com[4 + i], 2, 0);
        }
        if (!(com[1] & NO_SW)) {
            add((com[3 + i] & LEVER) | button(com[4 + i], (com[1] & ALL_SW) != 0, w), 2, 0);
        }
        break;
    case GC_CHARGE:
        add(com[4], com[0] + 4, 0);
        add(com[5], 2, 0);
        add((com[5] & LEVER) | button(com[6], 0, w), 2, 0);
        break;
    case GC_MASH:
        b = button(com[4], 0, w);
        for (i = 0; i < com[0] + 1 && i < 20; i++) {
            add(b, 2, 0);
            add(0, 1, 0);
        }
        break;
    case GC_TURN:
        for (i = 0; i < com[0] && i < 16; i++) {
            add(turn[i & 3], 1, 0);
        }
        add((turn[(i - 1) & 3]) | button(com[4], (com[1] & ALL_SW) != 0, w), 2, 0);
        break;
    case GC_SEQ:
        for (i = 0; i < com[0] && i < 16; i++) {
            add(com[4 + i], 2, 0);
            add(0, 1, 0);
        }
        add(com[1] & ALL_SW ? com[4 + i] & (BUTTONS | LEVER) : com[4 + i] & BUTTONS ? button(com[4 + i], 0, w) : com[4 + i], 2, 0);
        break;
    case GC_HOLD:
        add(button(com[4], 0, w), com[0] + 4, 0);
        break;
    default:
        return 0;
    }
    return 1;
}

/* ---- the team: the cursor about at random, then one of the attack buttons ---- */

static int selecting;

void pc_guest_select(int at) {
    selecting = at + 1;     /* each frame of the select (select.c's step) */
}

static unsigned select_pad(void) {
    static int moves, hold, gap, picks;
    static unsigned sw;
    static const uint16_t way[4] = { UP, DOWN, FORWARD, BACK };     /* left and right: either is as good */
    if (hold > 0) {
        hold--;
        return sw;
    }
    if (gap > 0) {
        gap--;
        return 0;
    }
    if (moves <= 0) {
        static const uint16_t pk[4] = { LP, HP, LK, HK };
        sw = pk[pick(4)];
        picks++;
        moves = 4 + pick(18);   /* to the next member, or its assist */
        hold = 2, gap = 20;
    } else {
        sw = way[pick(4)];
        moves--;
        hold = 2, gap = 3 + pick(4);
    }
    return sw;
}

/* ---- REMATCH's question (src/vs_sys.c): MVC2_GUEST_REMATCH in the guest's env.txt (pc-guest/convidado.env):
   KEEP (cross: L.KICK), CHANGE (circle: H.KICK), WAIT (no answer: the 10 s run out, CHANGE TEAM), QUIT (triangle:
   H.PUNCH, the session over, both back on the rooms' menu) or RANDOM (the default: one of the first three), after half
   a second to three seconds ---- */

static unsigned rematch_pad(void) {
    static int was, wait;
    static unsigned answer;
    int asking = host_rematch && host_rematch()->asking;
    if (!asking) {
        was = 0;
        return 0;
    }
    if (!was) {
        const char* v = getenv("MVC2_GUEST_REMATCH");
        int k = v == NULL ? 3 : strcasecmp(v, "KEEP") == 0 ? 0 : strcasecmp(v, "CHANGE") == 0 ? 1 : strcasecmp(v, "WAIT") == 0 ? 2
              : strcasecmp(v, "QUIT") == 0 ? 4 : 3;
        if (k == 3) {
            k = pick(3);
        }
        answer = k == 0 ? LK : k == 1 ? HK : k == 4 ? HP : 0;
        wait = 30 + pick(150);
        was = 1;
        host_log("guest: REMATCH asked: %s", k == 0 ? "KEEP TEAM" : k == 1 ? "CHANGE TEAM" : k == 4 ? "QUIT" : "no answer");
    }
    if (wait > 0) {
        wait--;
        return 0;
    }
    return answer;
}

/* ---- the pad ---- */

static struct {
    unsigned thinks, moves, commands, unknown, guards, changed;
} st;

/* the game's data and bss after a think, against before it: anything left changed would be a desync of the guest's own
   making (the first seconds of each fight looked at) */
static int think_checked(void* mem, GUEST_WISH* w, int script) {
    static char* copy;
    static int left = 120;
    const HOST_SPAN* s = &dc_program.span;
    size_t d = (size_t)(s->data_end - s->data), b = (size_t)(s->bss_end - s->bss), i;
    int bad = 0;
    if (left > 0 && copy == NULL) {
        copy = malloc(d + b);
    }
    if (left <= 0 || copy == NULL) {
        pc_guest_think(mem, w, hosting() ? 0 : 1, script);
        return 0;
    }
    memcpy(copy, s->data, d);
    memcpy(copy + d, s->bss, b);
    pc_guest_think(mem, w, hosting() ? 0 : 1, script);
    if (!w->fight) {
        return 0;
    }
    left--;
    if (memcmp(copy, s->data, d) == 0 && memcmp(copy + d, s->bss, b) == 0) {
        i = d + b;
    } else {
        i = 0;
    }
    for (; i < d + b; i++) {
        char now = i < d ? s->data[i] : s->bss[i - d];
        if (now != copy[i]) {
            if (bad++ == 0 && st.changed++ < 8) {
                host_log("guest: the computer's turn left the game's %s changed at +%X", i < d ? "data" : "bss",
                         (unsigned)(i < d ? i : i - d));
            }
        }
    }
    if (left == 0) {
        host_log("guest: 120 of the computer's turns looked at, %u left something of the game's changed", st.changed);
        free(copy);
        copy = NULL;
    }
    return bad;
}

static unsigned fight_pad(int* on) {
    static void* mem;
    static GUEST_WISH w;
    static unsigned last;
    static int guarding;
    unsigned sw = 0;
    int abs = 0;
    *on = 0;
    if (mem == NULL) {
        mem = calloc(1, pc_guest_size());
        if (mem == NULL) {
            return 0;
        }
    }
    {
        int script = step_i >= step_n && rest <= 0;
        static int told = 60;
        think_checked(mem, &w, script);
        if (script && w.fight && told > 0 && (w.pad || w.act >= 0 || w.special || w.guard)) {
            told--;
            host_log("guest: turn: pad %04X act %d special %d (%d) guard %d", w.pad, w.act, w.special, w.special_no, w.guard);
        }
    }
    *on = w.fight;
    if (!w.fight) {
        begin();
        rest = 0, last = 0;
        return 0;
    }
    if (step_i >= step_n && rest <= 0) {
        int lag = vita_net_delay() + 2;
        st.thinks++;
        begin();
        if (w.special) {
            if (command(&w)) {
                st.commands++;
                rest = lag;
            } else if (st.unknown++ < 20) {
                host_log("guest: character %d's command %d not known yet", w.pl_type, w.special_no);
            }
        } else if (w.act == N_DASH || w.act == N_BACK_DASH) {
            add((w.act == N_DASH ? FORWARD : BACK) | PUNCH, 2, 0);
            rest = lag;
        } else if (w.act == N_AIR_DASH) {
            add((unsigned)w.act_dir << 10 & LEVER, 1, 0);
            add(((unsigned)w.act_dir << 10 & LEVER) | PUNCH, 2, 0);
            rest = lag;
        } else if (w.act == N_SJUMP) {
            add(DOWN, 2, 0);
            add(w.pad & LEVER, 3, 1);
            rest = lag;
        } else if (w.pad != 0) {
            if (w.pad & BUTTONS) {
                if (last & w.pad & BUTTONS) {
                    add(w.pad & LEVER, 1, 1);   /* let go, to be pressed again */
                }
                add(w.pad, 2, 1);
                add(w.pad & LEVER, lag, 1);
            } else if ((w.pad & LEVER) != (last & LEVER)) {
                add(w.pad, lag, 1);     /* held until the game shows it, so that the script sees its move start */
            } else {
                add(w.pad, 1, 1);
            }
            st.moves++;
        }
    }
    if (step_i < step_n) {
        if (step_left <= 0) {
            step_left = step[step_i].frames;
        }
        sw = step[step_i].sw, abs = step[step_i].abs;
        if (--step_left <= 0) {
            step_i++;
        }
    } else if (rest > 0) {
        rest--;
    }
    if (w.guard && !(sw & BUTTONS)) {
        begin();                /* back, or down and back, while the attack is near */
        rest = 0;
        sw = BACK | (w.guard == 2 && !w.air ? DOWN : 0), abs = 0;
        st.guards += !guarding;
    }
    guarding = w.guard;
    if (!abs && (sw & (FORWARD | BACK)) && w.pl_dir) {
        sw ^= FORWARD | BACK;
    }
    return last = sw;
}

/* pc_view.txt's number N: one frame in N of a session drawn (none of them without it). The rest is the game's logic
   alone: an emulator that draws each one doesn't keep 60 a second, and the console would wait for it */
extern int rd_discard;      /* render/rd.c */
void nl_tex_frame(void);    /* nl/nl_tex.c */
static int hide;
static int shot_window;      /* MVC2_HUNT: a picture's frames (host_shot_hide) */

int vita_pc_guest_hiding(void) {
    return hide != 0;
}

static uint64_t next;           /* when the next hidden frame ends */

void pc_guest_held(void) {      /* net_gekko.c: a frame let go to fall level with the other side */
    next = next != 0 ? next + 16683 : 0;
}

int vita_pc_guest_hidden(void) {    /* naomi_board.c, at the frame's end */
    uint64_t t;
    if (!hide) {
        next = 0;
        return 0;
    }
    rd_discard = 0;         /* the textures let go are freed by the frames drawn */
    nl_tex_frame();
    rd_discard = 1;
    t = now_us();
    if (next != 0 && next > t && !pc_guest_replaying()) {     /* a replay as fast as it goes */
        sceKernelDelayThread((SceUInt)(next - t));
    }
    t = now_us();
    next = (next != 0 && t - next < 50000 ? next : t) + 16683;
    return 1;
}

static void view(int session) {
    static int every = -1;
    static unsigned n;
    if (every < 0) {
        FILE* f = fopen("ux0:data/mvc_2/pc_view.txt", "r");
        every = 0;
        if (f != NULL) {
            if (fscanf(f, "%d", &every) != 1 || every < 0) {
                every = 0;
            }
            fclose(f);
        }
    }
    n++;
    hide = rd_discard = session && (every == 0 || n % (unsigned)every != 0);
#ifdef MVC2_HUNT
    {
        /* pc_shots.txt (cenarios.sh): the session's frames a picture is taken of, the 40 before each drawn */
        extern int rd_gpu_tl;       /* the models by the CPU: the emulator gets the WIDE widening of vs_tl_src wrong left of the middle */
        static int at[64], shots = -1, i;
        static unsigned s;
        if (shots < 0) {
            FILE* f = fopen("ux0:data/mvc_2/pc_shots.txt", "r");
            shots = 0;
            while (f != NULL && shots < 64 && fscanf(f, "%d", &at[shots]) == 1) {
                shots++;
            }
            if (f != NULL) {
                fclose(f);
            }
        }
        s = session ? s + 1 : 0;
        shot_window = 0;
        for (i = 0; session && i < shots; i++) {
            if ((int)s > at[i] - 40 && (int)s < at[i] + 20) {
                hide = rd_discard = 0, rd_gpu_tl = 0;
                shot_window = 1;
                if ((int)s == at[i] - 1) {
                    extern int rd_mirror_dump;      /* render/rd_vgl.c */
                    rd_mirror_dump = 1;
                }
                if ((int)s == at[i]) {
                    host_log("foto %d", i);     /* the screen still for 4 s: taken from outside (glReadPixels is black there) */
                    sceKernelDelayThread(4000000);
                }
            }
        }
    }
#endif
}

#ifdef MVC2_HUNT
/* src/disp.c: in the frames drawn for a picture of the stage's ends, the players' sprites dropped (MVC2_SHOT_PL=1 keeps
   them): the stage seen whole, nothing of it under a player */
int host_shot_hide(int on) {
    static int keep = -1;
    if (keep < 0) {
        const char* v = getenv("MVC2_SHOT_PL");
        keep = v != NULL && atoi(v) != 0;
    }
    if (!shot_window || keep) {
        return 0;
    }
    rd_discard = on;
    return 1;
}
#endif

void pc_guest_pad(uint32_t* player1, uint32_t* player2) {
    static unsigned frame, told;
    static int fought;
    unsigned sw = 0;
    *player1 = 0;
    if (pad_scripted()) {
        /* the frames counted from the first a menu takes taps on (the main menu's: START pressed on the title till
           then); a boot's length differs from run to run */
        extern unsigned host_touch_asked;   /* naomi/host_touch.c */
        static unsigned f, title;
        int i;
        if (host_touch_asked == 0) {
            *player1 = ++title % 40 < 6 ? 0x8000 : 0;
            return;
        }
        f++;
        for (i = 0; i < pad_n; i++) {
            if (f >= pad_script[i].frame && f < pad_script[i].frame + 6) {
                *(pad_script[i].side == 2 ? player2 : player1) = pad_script[i].pad;
                if (f == pad_script[i].frame) {
                    host_log("guest: pad %04X at frame %u%s", pad_script[i].pad, f, pad_script[i].side == 2 ? " (2P)" : "");
                }
            }
        }
        return;
    }
    view(net_session_state() == NS_VERSUS);
    if (net_session_state() != NS_VERSUS) {
        selecting = fought = 0;
        return;
    }
    if (pc_guest_replaying() && !rp_think) {
        return;
    }
    frame++;
    net_test_look();
    if (net_test[4] > 0 && frame == (unsigned)net_test[4]) {
        net_session_end("the test is over");
    }
    if (host_rematch && host_rematch()->asking) {
        *player1 = rematch_pad();
        return;
    }
    rematch_pad();
    if (selecting) {
        fought = 0;
        /* the stage (step 2) is the host's to choose */
        sw = selecting - 1 == 3 || (selecting - 1 == 2 && hosting()) ? select_pad() : 0;
        selecting = 0;
    } else {
        static unsigned since;
        int on;
        sw = fight_pad(&on);
        if (on && net_test[3] > 0) {
            static unsigned mash;
            static int left;
            if (left-- <= 0) {
                mash = pc_guest_random() & pc_guest_random() & (LEVER | BUTTONS);
                left = pick(net_test[3]);
            }
            sw = mash;
        }
        since = on ? 0 : since + 1;
        fought |= on;
        if (!on && fought && since % 240 > 236) {
            sw = LP;        /* the winners' screens passed (START is never pressed: it pauses, or leaves the session) */
        }
    }
    *player1 = sw;
    if (frame - told >= 3600) {
        told = frame;
        host_log("guest: frame %u: %u turns, %u moves, %u commands (%u not known), %u guards, %u turns left a mark", frame,
                 st.thinks, st.moves, st.commands, st.unknown, st.guards, st.changed);
    }
}

#if defined(MVC2_HUNT) && MVC2_HUNT > 0
/* the linker puts .text.unlikely first: the rest of the code moves by 0x48000; the data segment follows the read-only
   data: the array moves it */
__asm__(".pushsection .text.unlikely,\"ax\",%progbits\n.space 0x48000\n.popsection\n");
__attribute__((used, retain)) const char pc_guest_hunt_room[MVC2_HUNT] = { 1 };
#endif
