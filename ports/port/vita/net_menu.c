/*
 * net_menu.c  The rooms' menu (ports/MULTIPLAYER.md): VERSUS opens it (on a PS TV with LOCAL too: the game's own
 * Versus, two pads on one console). Laid out as OPTION's VITA CONFIG. (game/vitacfg_glue.c), with the same disc's pieces
 * (menu_gfx.h): the marble, the headline's band (VS MODE's word's colours on the home menu, green to blue) under the
 * title's oval (VERSUS MODE, then ONLINE MODE or ADHOC MODE), a box's name in its silver pill and all its values in the
 * black box beside it (the chosen one on the blue mark), actions in silver pills, BACK in EXIT's box; in WIDE's 960 or
 * ORIGINAL's 720. Drawn over the game, which waits on its thread meanwhile (the sound kept going here, a frame at a time).
 *
 *   VERSUS MODE    ADHOC / ONLINE / LOCAL (a PS TV's) / BACK (the link: net_link.h)
 *   ADHOC VERSUS   CREATE A ROOM / JOIN A ROOM / BACK
 *   ONLINE VERSUS  the same, and the boxes: the netcode (DELAY or ROLLBACK, the host's used), SHOW STATS (the ping and
 *                  the netcode's frames in the fight, between the hyper gauges), TIME LIMIT
 *   the rooms      the rooms nearby, the ones that can't be joined dimmed with why
 *   the room       waiting for a guest, joining, the two in it with their round trip
 *
 * AdHoc's system dialog comes once it is chosen; leaving the rooms (O on their first page) leaves the room and closes
 * the link.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"
#include "menu_gfx.h"
#include "net_room.h"
#include "rd_vgl.h"
#include "vita_sys.h"

void sdl_audio_frame(void);     /* sdl_audio.c: the sound's frame, the game's loop's own being held */
void vita_net_set_netcode(int rollback, int frames_shown, int delay_box, int window);    /* net_session.c: the ONLINE boxes */
void net_session_rooms_again(void);     /* net_session.c: the rooms' menu again once back on the main menu */
void vita_net_set_fight_time(int t);    /* net_session.c: the TIME LIMIT box */
int vita_net_rooms_again(void);         /* net_session.c: a session left by its players, the menu opened again */
void vita_net_rooms_again_done(void);

/* the game's system sounds (its na_req, handed in by the hook): 1 the cursor, 2 a choice, 3 back */
static void (*se)(unsigned char);
enum { SE_CURSOR = 1, SE_DECIDE = 2, SE_CANCEL = 3 };

static void sound(int no) {
    if (se != NULL) {
        se((unsigned char)no);
    }
}

enum { PG_LINK, PG_MAIN, PG_LIST, PG_ROOM };
enum { L_ADHOC, L_ONLINE, L_LOCAL, L_BACK };
enum { M_CREATE, M_JOIN, M_OPTIONS, M_NETCODE, M_WINDOW, M_DELAY, M_FRAMES, M_TIME, M_BACK };
enum { R_START, R_LEAVE };
enum { ROWS_MAX = NR_ROOMS + 2 };    /* the rooms and BACK; PG_MAIN's 8 at most (ONLINE: three, four rules, BACK) */

typedef struct {
    int page, row;
    int wifi;           /* the link chosen: 0 AdHoc, 2 the internet */
    int rollback;       /* the ONLINE boxes: the netcode wanted (ROLLBACK, else DELAY), the frames shown in the fight */
    int frames_shown;
    int delay_box;      /* with ROLLBACK: the delay, -1 AUTO (the round trip's) or 0 to 3 */
    int window;         /* with ROLLBACK: the frames guessed at most in a fight, 2 to 8, 0 AUTO (from the ping) */
    int delay_frames;   /* with DELAY: the frames of delay, 2 to 8, 0 AUTO (from the ping) */
    int fight_time;     /* the TIME LIMIT box (both links; the host's room's): the game's round_time_no, 0 to 3 */
    int fade;           /* black over the menu: 255 to 0 as it opens, back as it closes */
    int glow;           /* the chosen item's glow's angle (SECRET FACTOR's: 9 degrees a frame, 0 when it moves) */
    int ret;            /* PG_MAIN: the left column's row the rules' boxes were entered from */
    unsigned note_seen; /* the last note (NR_VIEW's note_no) closed by X or O */
    NR_VIEW view;
} SHOWN;

#define FADE_STEP 17    /* 15 frames, as the game's own menus' fades */

static void publish(void);

/* what the render thread draws: two copies, the game's thread filling the one not shown */
static SHOWN shown[2];
static volatile int shown_at;
static SHOWN cur;               /* the game's thread's */

#define WHITE MG_RGBA(255, 255, 255, 255)
#define EDGE MG_RGBA(20, 20, 45, 255)

/* ---- the rows of each page ---- */

typedef struct {
    const char* label;
    int off;            /* shown dimmed, not taken */
    unsigned top, bottom;
    int id;             /* the page's L_* / M_*; a room's index on the rooms' page */
    const char* value;  /* a box's: its value (else an action's row) */
    const char* const* values;  /* the box's values, all shown as VITA CONFIG.'s ("DELAY / ROLLBACK"), and which */
    int count, chosen;
} ROW;

/* the ONLINE boxes, kept while the game runs */
static int want_rollback, want_frames = 1, want_window, want_delay;     /* the frames: AUTO (0) first */
static int want_time = 2;       /* the TIME LIMIT box: the game's GAME OPTION values (30, 60, 99, none), 99 first */
static int last_wifi = -1;      /* the link of the last session's room: the menu opened on it again after a QUIT */

/* the room's rules (PG_MAIN's boxes, the other pages' box shown as they are): ONLINE's NETCODE, its frames (DELAY's
   or ROLLBACK's), SHOW STATS; both links' TIME LIMIT */
static int rules_of(const SHOWN* s, ROW* r) {
    int n = 0;
    if (s->wifi == 2) {
        static const char* const netcodes[] = { "DELAY", "ROLLBACK" };
        static const char* const offon[] = { "OFF", "ON" };
        ROW net = { "NETCODE", 0, MG_RGBA(255, 222, 120, 255), MG_RGBA(255, 120, 30, 255), M_NETCODE,
                    netcodes[s->rollback != 0], netcodes, 2, s->rollback != 0 };
        ROW fr = { "SHOW STATS", 0, MG_RGBA(235, 190, 255, 255), MG_RGBA(160, 70, 255, 255), M_FRAMES,
                   offon[s->frames_shown != 0], offon, 2, s->frames_shown != 0 };
        r[n++] = net;
        {
            /* the netcode's frames: ROLLBACK's guessed at most, DELAY's delay; AUTO from the ping (the delay with
               ROLLBACK always AUTO, the round trip's) */
            static const char* const frames[] = { "AUTO", "2F", "3F", "4F", "5F", "6F", "7F", "8F" };
            int at = s->rollback ? (s->window ? s->window - 1 : 0) : (s->delay_frames ? s->delay_frames - 1 : 0);
            ROW wn = { s->rollback ? "ROLLBACK" : "DELAY", 0, MG_RGBA(255, 190, 150, 255),
                       MG_RGBA(240, 90, 60, 255), s->rollback ? M_WINDOW : M_DELAY, frames[at], frames, 8, at };
            r[n++] = wn;
        }
        r[n++] = fr;
    }
    {
        static const char* const times[] = { "30", "60", "99", "INFINITE" };
        ROW tm = { "TIME LIMIT", 0, MG_RGBA(255, 240, 150, 255), MG_RGBA(230, 170, 20, 255), M_TIME,
                   times[s->fight_time & 3], times, 4, s->fight_time & 3 };
        r[n++] = tm;
    }
    return n;
}

/* a room's error or news (the room left, refused, lost...): shown alone in the "Save complete." window until X or O */
static int note_up(const SHOWN* s) {
    return s->page != PG_LINK && s->view.state == NR_IDLE && s->view.note[0] != 0 && s->view.note_no != s->note_seen;
}

static int rows_of(const SHOWN* s, ROW* r) {
    static const ROW create = { "CREATE A ROOM", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255), M_CREATE };
    static const ROW join = { "JOIN A ROOM", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255), M_JOIN };
    static const ROW options = { "OPTIONS", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255), M_OPTIONS };
    static const ROW link_rows[] = {
        { "ADHOC", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255), L_ADHOC },
        { "ONLINE", 0, MG_RGBA(255, 222, 120, 255), MG_RGBA(255, 120, 30, 255), L_ONLINE },
        { "LOCAL", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255), L_LOCAL },
    };
    const ROW back = { s->page == PG_LINK ? "EXIT" : "BACK", 0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255),
                       s->page == PG_LINK ? L_BACK : M_BACK };
    int n = 0, i;
    const NR_VIEW* v = &s->view;
    if (s->page == PG_LINK) {
        r[n++] = link_rows[0];
        r[n++] = link_rows[1];
        if (vita_pstv()) {
            r[n++] = link_rows[2];  /* a PS TV: its two pads on one console, the game's own Versus */
        }
        r[n++] = back;
        return n;
    }
    if (v->state == NR_DIALOG || v->state == NR_OFF || note_up(s)) {
        return 0;
    }
    if (v->state == NR_FAILED) {
        r[n++] = back;
        return n;
    }
    switch (s->page) {
    case PG_MAIN:
        r[n++] = create;
        r[n++] = join;
        r[n++] = options;
        n += rules_of(s, r + n);
        r[n++] = back;
        break;
    case PG_LIST:
        for (i = 0; i < v->rooms; i++) {
            ROW x = { v->room[i].name, v->room[i].why[0] != 0, MG_RGBA(255, 222, 120, 255),
                      MG_RGBA(255, 120, 30, 255), i };
            r[n++] = x;
        }
        r[n++] = back;
        break;
    case PG_ROOM: {
        ROW start = { "START VERSUS", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255), R_START };
        ROW leave = { v->state == NR_JOINING ? "CANCEL" : (v->state == NR_PAIRED || v->state == NR_SYNC) && !v->host
                                                              ? "LEAVE ROOM"
                                                              : "CLOSE ROOM",
                      0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255), R_LEAVE };
        if (v->state == NR_PAIRED && v->host) {
            r[n++] = start;
        }
        r[n++] = leave;
        break;
    }
    }
    return n;
}

/* the menu's width: 960, or 720 in ORIGINAL's 4:3 view (mg_area_43, the render thread's; read by the touches too) */
static volatile float menu_w = 960.0f;

/* ---- the drawing, on the render thread ---- */

static const char* help_of(const SHOWN* s, const ROW* r, int n) {
    const NR_VIEW* v = &s->view;
    static char line[160];
    int id = s->row < n ? r[s->row].id : -1;
    if (s->page == PG_LINK) {
        return id == L_ADHOC ? "Play with a console nearby through Adhoc."
               : id == L_ONLINE ? "Play with anyone around the world over the internet, rooms are exposed in a public "
                                  "lobby with P2P used when possible."
               : id == L_LOCAL ? "Standard 2 controller local multiplayer."
                               : "Return to the main menu.";
    }
    if (v->state == NR_DIALOG || v->state == NR_OFF) {
        return s->wifi == 2 ? "Connecting to the online lobby..." : "Connecting the PS Vita to the consoles nearby...";
    }
    if (v->state == NR_FAILED || note_up(s)) {
        return v->note;
    }
    if (s->page == PG_MAIN) {
        return id == M_CREATE ? "Open a room and wait for a guest. You play as the host: the Versus uses your "
                                "characters and extras."
               : id == M_JOIN ? (s->wifi == 2 ? "See the rooms open in the lobby and join one. The host's characters "
                                                "and extras are used."
                                              : "See the rooms open nearby and join one. The host's characters and "
                                                "extras are used.")
               : id == M_NETCODE ? (s->rollback ? "Rollback: late controls are guessed and the frames put right when "
                                                  "they come, instead of the game waiting. The host's choice is used."
                                                : "Delay-based netcode: the controls wait a few frames for the other "
                                                  "console's. The host's choice is used.")
               : id == M_DELAY ? (s->delay_frames == 0 ? "Auto: the frames the controls wait, from the ping. The "
                                                         "host's choice is used."
                                                       : "The frames the controls wait for the other console's: fewer "
                                                         "feel quicker, more stand a slow link better. The host's "
                                                         "choice is used.")
               : id == M_WINDOW ? (s->window == 0 ? "Auto: the frames guessed at most in a fight, from the ping: the "
                                                    "delay is as much shorter. The host's choice is used."
                                                  : "The frames guessed at most in a fight, and put right when the "
                                                    "other's controls come: the delay is as much shorter. Past four, a "
                                                    "correction may cost the Vita a frame. The host's choice is used.")
               : id == M_FRAMES ? "Show the ping and the netcode's frames (delay, rollback) between the two hyper gauges "
                                  "in the fight."
               : id == M_OPTIONS ? "Open OPTION MODE to change your settings, then come back to this menu."
               : id == M_TIME ? "The fights' clock in the room's Versus, as the time limit in the options. The host's "
                                "choice is used."
                                : "Return to the main menu.";
    }
    if (s->page == PG_LIST) {
        if (s->row < v->rooms) {
            if (v->room[s->row].why[0] != 0) {
                snprintf(line, sizeof line, "Can't be joined. %s.", v->room[s->row].why);
            } else {
                snprintf(line, sizeof line, "Enter %s's room.", v->room[s->row].name);
            }
            return line;
        }
        return v->rooms == 0 ? (s->wifi == 2 ? "No rooms online yet: ask the other player to create one."
                                             : "No rooms nearby yet: ask the other player to create one.")
                             : s->wifi == 2 ? "Return to the online menu." : "Return to the Adhoc menu.";
    }
    if (v->state == NR_PAIRED && v->host && id == R_START) {
        return "Start the Versus: both consoles start the game again with your memory card, then go to the fight.";
    }
    switch (v->state) {
    case NR_SYNC:
    case NR_GO:
        return "Synchronising the two consoles: the host's characters, extras and options to the guest.";
    case NR_HOSTING:
        snprintf(line, sizeof line, "Your room is open as %s. The other PS Vita finds it in the list of rooms.", v->self);
        return line;
    case NR_JOINING:
        return "Waiting for the host's answer.";
    default:
        return v->host ? "Close the room: the guest goes back to the menu." : "Leave the room.";
    }
}

static void status_text(const SHOWN* s, char* big, int n) {
    const NR_VIEW* v = &s->view;
    big[0] = 0;
    if (s->page == PG_LINK) {
    } else if (v->state == NR_DIALOG || v->state == NR_OFF) {
        snprintf(big, n, "Connecting...");
    } else if (s->page == PG_ROOM) {
        if (v->state == NR_HOSTING) {
            snprintf(big, n, "Waiting for a guest...");
        } else if (v->state == NR_JOINING) {
            snprintf(big, n, "Entering the room...");
        } else if (v->state == NR_PAIRED && v->host) {
            snprintf(big, n, "%.24s joined your room.", v->peer);
        } else if (v->state == NR_PAIRED) {
            snprintf(big, n, "In %.24s's room. The host starts.", v->peer);
        } else if (v->state == NR_SYNC || v->state == NR_GO) {
            snprintf(big, n, "Synchronising... %d%%", v->state == NR_GO ? 100 : v->progress);
        }
    } else if (s->page == PG_LIST && v->rooms == 0) {
        snprintf(big, n, "Searching for rooms...");
    }
}

/* a row's word in the disc's letters (as the game's own pills': its capitals 0.8 of the port's font's size), else
   the port's font; and its width */
#define WORD_CAP (MG_GLYPH * 0.8f)
static void row_word(const char* s, float x, float cy, float sc, int align, unsigned top, unsigned bottom) {
    if (mg_word(s, x, cy, WORD_CAP * sc, align, top, bottom) == 0.0f) {
        mg_text(s, x, cy - MG_GLYPH * sc * 0.5f - 1, sc, align, top, bottom, EDGE, 2.0f, 1);
    }
}

static float row_word_width(const char* s, float sc) {
    float w = mg_word_width(s, WORD_CAP * sc);
    return w >= 0.0f ? w : mg_text_width(s, sc);
}

/* ---- the pages' places. The first (ADHOC, ONLINE, LOCAL, EXIT) as OPTION MODE's: wide slate pills down a slant, 70
   apart each way, the cursor's blinking green, centred on the screen's middle (OPTION MODE's five's middle at 486,
   294), OPTION MODE's foot under them. The others (CREATE A ROOM / JOIN A ROOM with the room's rules, the rooms, the
   room) as SECRET FACTOR's: the choices in lenses down the left (BACK low, as its EXIT), right of them a steel box of
   the rules (a name and its value in a navy capsule each line), a smaller one with the rooms heard or the ping, and the
   big one under them with what the cursor's choice does. Places as the console's SECRET FACTOR (960 wide), ORIGINAL's
   720 the same about the middle ---- */

#define LINK_W 307.0f
#define LINK_H 48.0f
#define LINK_STEP 70.0f
#define LINK_CAP 20.0f          /* OPTION MODE's words' capitals */
#define LENS_RY 17.0f
#define BACK_Y 439.0f           /* SECRET FACTOR's EXIT */
#define RULE_STEP 32.0f         /* the rules' lines */

enum { K_ACTION, K_BOX, K_BACK };

typedef struct {
    int kind;
    float x0, y0, x1, y1;       /* its whole place (a tap's) */
    float cx, cy, rx, sc;       /* a lens's middle, half width and words' size; a rule's line's middle */
} PLACE;

typedef struct {
    float W, ox, col_x, col_rx, sc;     /* the left column: its middle, its lenses' half width, the words' size */
    float rx0, rx1;                     /* the boxes at the right */
    float rules_y0, rules_y1, info_y0, info_y1, help_y0, help_y1;
    int rules;                          /* the rules' lines */
} FRAME;

static int row_kind(const SHOWN* s, const ROW* r) {
    if (r->value != NULL) {
        return K_BOX;
    }
    if (strcmp(r->label, "BACK") == 0 || strcmp(r->label, "EXIT") == 0 || (s->page == PG_ROOM && r->id == R_LEAVE)) {
        return K_BACK;
    }
    return K_ACTION;
}

/* the pages' boxes, the same size on all (SECRET FACTOR's: fixed): the rules' four lines, the rooms or the ping, what
   the choice does; the lenses 200 wide, their words made smaller to fit */
static void frame_of(const SHOWN* s, const ROW* r, int n, FRAME* f) {
    (void)s, (void)r, (void)n;
    f->W = menu_w, f->ox = (menu_w - 960.0f) * 0.5f;
    f->sc = menu_w < 900.0f ? 0.7f : 0.78f;
    f->col_rx = 100;
    f->rules = 4;
    f->col_x = 236 + f->ox;
    if (f->col_x - f->col_rx < 14) {
        f->col_x = f->col_rx + 14;
    }
    f->rx0 = f->col_x + f->col_rx + 22;
    f->rx1 = 803 + f->ox + (menu_w > 900.0f ? 40 : 0);
    if (f->rx1 > menu_w - 14) {
        f->rx1 = menu_w - 14;
    }
    f->rules_y0 = 118, f->rules_y1 = f->rules_y0 + 16 + 4 * RULE_STEP;
    f->info_y0 = f->rules_y1 + 12, f->info_y1 = f->info_y0 + 46;
    f->help_y0 = f->info_y1 + 14, f->help_y1 = 506;
}

static void place(const SHOWN* s, const ROW* r, int n, int i, PLACE* p) {
    const float W = menu_w;
    FRAME f;
    int k, left = 0, rule = 0;
    p->kind = row_kind(s, &r[i]);
    if (s->page == PG_LINK) {
        float mid = (n - 1) * 0.5f, cx = W * 0.5f + 6 + (mid - i) * LINK_STEP;
        p->cy = 294 + (i - mid) * LINK_STEP, p->y0 = p->cy - LINK_H * 0.5f, p->y1 = p->cy + LINK_H * 0.5f;
        p->x0 = cx - LINK_W * 0.5f, p->x1 = cx + LINK_W * 0.5f, p->cx = cx, p->sc = 1.15f;
        return;
    }
    frame_of(s, r, n, &f);
    for (k = 0; k < i; k++) {
        if (row_kind(s, &r[k]) == K_BOX) {
            rule++;
        } else if (row_kind(s, &r[k]) == K_ACTION) {
            left++;
        }
    }
    if (p->kind == K_BOX) {
        p->cy = f.rules_y0 + 8 + rule * RULE_STEP + RULE_STEP * 0.5f;
        p->x0 = f.rx0 + 8, p->x1 = f.rx1 - 8, p->y0 = p->cy - RULE_STEP * 0.5f, p->y1 = p->cy + RULE_STEP * 0.5f;
        p->sc = f.sc * 0.92f;
        return;
    }
    p->cx = f.col_x, p->sc = f.sc;
    if (p->kind == K_BACK) {
        p->cy = BACK_Y, p->rx = 62;
    } else {
        p->cy = (s->page == PG_LIST ? 190.0f + left * 40.0f : 197.0f + left * 50.0f), p->rx = f.col_rx;
    }
    {
        float w = row_word_width(r[i].label, p->sc), room = p->rx * 2 - 34;
        if (w > room) {
            p->sc *= room / w;      /* fixed lenses: a long name smaller */
        }
    }
    p->x0 = p->cx - p->rx, p->x1 = p->cx + p->rx, p->y0 = p->cy - LENS_RY - 4, p->y1 = p->cy + LENS_RY + 4;
}

/* the row's whole place, for a tap */
static void row_box(const SHOWN* s, const ROW* r, int n, int i, float* x0, float* y0, float* x1, float* y1) {
    PLACE p;
    place(s, r, n, i, &p);
    *x0 = p.x0, *x1 = p.x1, *y0 = p.y0, *y1 = p.y1;
}

#define INK MG_RGBA(0, 0, 0, 255)                    /* the game's message letters: black, a white edge */
#define SF_RED MG_RGBA(255, 0, 0, 255)              /* SECRET FACTOR's values in its black capsules */
#define MSG_SCALE 1.25f                             /* the disc's message letters as the game shows them */
#define MSG_STEP 26.0f
#define BOX_SHADE MG_RGBA(255, 255, 255, 100)        /* the boxes' middles: 40% over the marble */

/* a navy capsule with its words in the middle (SECRET FACTOR's LEVEL 99) */
static void capsule(const char* v, float x0, float x1, float cy, float sc, unsigned top, unsigned bottom) {
    mg_sf_capsule(x0, x1, cy);     /* SECRET FACTOR's: black, its silver rim */
    row_word(v, (x0 + x1) * 0.5f, cy, sc, MG_CENTRE, top, bottom);
}

/* a rule's line in its box: its name, its value in the capsule (when chosen the green under its name, the yellow
   arrows by the value) */
static void rule_line(const FRAME* f, const ROW* r, float cy, float sc, int chosen, unsigned blink) {
    float c0 = f->rx0 + (f->rx1 - 35 - f->rx0) * 0.5f, c1 = f->rx1 - 35 - 24;
    if (chosen) {
        mg_option_piece(3, f->rx0 + 12, cy - 13, c0 - 10, cy + 13, blink);
    }
    row_word(r->label, f->rx0 + 24, cy, sc, MG_LEFT, r->top, r->bottom);
    capsule(r->value, c0 + 22, c1 - 22, cy, sc, SF_RED, SF_RED);
    if (chosen) {
        mg_arrows(c0 + 2, c1 - 2, cy);
    }
}

#define SF_CYAN MG_RGBA(153, 255, 238, 255)    /* SECRET FACTOR's items' words (SHOP's), and their edge */
#define SF_BLUE MG_RGBA(18, 52, 255, 255)

static unsigned dim8(unsigned c) {
    return MG_RGBA((c & 255) * 4 / 5, (c >> 8 & 255) * 4 / 5, (c >> 16 & 255) * 4 / 5, c >> 24);
}

/* a lens's word in the disc's letters, its edge coloured; not chosen, all at 0.8 */
static void sf_word(const char* s, const PLACE* p, unsigned top, unsigned bottom, unsigned edge, int chosen) {
    if (!chosen) {
        top = dim8(top), bottom = dim8(bottom), edge = dim8(edge);
    }
    if (mg_word_edge(s, p->cx, p->cy, WORD_CAP * p->sc, MG_CENTRE, top, bottom, edge, 3) == 0.0f) {
        mg_text(s, p->cx, p->cy - MG_GLYPH * p->sc * 0.5f - 1, p->sc, MG_CENTRE, top, bottom, edge, 2.0f, 1);
    }
}

static void draw(void) {
    /* the band's colours: VS MODE's word's on the home menu's ring (its green to blue's middle), the dark part's 23
       less each, as OPTION MODE's */
    const unsigned band_l = MG_RGBA(10, 226, 196, 255), band_d = MG_RGBA(0, 203, 173, 255);
    const SHOWN* s = &shown[shown_at];
    const NR_VIEW* v = &s->view;
    ROW r[ROWS_MAX];
    char line[96];
    int n = rows_of(s, r), i;
    FRAME f;
    unsigned blink;
    float glow;
    mg_begin();
    menu_w = mg_area_43();
    mg_cursor_at((unsigned)(s->page * 100 + s->row));
    /* the chosen item's glow: the game's cos, its angle stepped a frame on the game's thread (SECRET FACTOR's) */
    glow = __builtin_cosf((float)s->glow * 3.14159265f / 180.0f) * 0.5f + 0.5f;
    blink = MG_RGBA(255, 255, 255, (unsigned)(glow * 191.0f + 0.5f));
    mg_wallpaper();
    if (s->page != PG_LINK && (v->state == NR_DIALOG || v->state == NR_OFF || v->state == NR_FAILED || note_up(s))) {
        /* connecting, or the link failed: the game's "Save complete." screen, the marble and its window (DM0C's
           model 317) in the middle, the words on it in the disc's message letters, as big */
        mg_model(317, 0, 0, 0, WHITE, 0);
        mg_msg_wrapped(help_of(s, r, n), menu_w * 0.5f, 272, 500, MSG_SCALE, MSG_STEP, MG_CENTRE, INK);
        mg_fade(s->fade);
        return;
    }
    mg_headline(s->page == PG_LINK ? "VS" : s->wifi == 2 ? "ONLINE" : "ADHOC", "MODE", band_l, band_d);
    if (s->page == PG_LINK) {
        mg_footer(band_l);
        for (i = 0; i < n; i++) {
            PLACE p;
            int back = row_kind(s, &r[i]) == K_BACK;
            place(s, r, n, i, &p);
            mg_option_pill(s->row == i, p.cx, p.cy, glow);
            /* OPTION MODE's words' size and edge (measured on the console: 20 dots of capitals, 1.25 the disc's 16
               texels, a 2 dot edge) */
            if (mg_word_edge(r[i].label, p.cx, p.cy, LINK_CAP, MG_CENTRE, back ? MG_RGBA(255, 120, 100, 255) : r[i].top,
                             back ? MG_RGBA(225, 20, 30, 255) : r[i].bottom, MG_RGBA(0, 0, 0, 255), 2) == 0.0f) {
                row_word(r[i].label, p.cx, p.cy, p.sc, MG_CENTRE, back ? MG_RGBA(255, 120, 100, 255) : r[i].top,
                         back ? MG_RGBA(225, 20, 30, 255) : r[i].bottom);
            }
        }
        mg_fade(s->fade);
        return;
    }
    frame_of(s, r, n, &f);
    /* the boxes, fixed: the room's rules (PG_MAIN's to change, the other pages' as they are), the rooms heard or the
       ping, what the choice does */
    mg_steel_box(f.rx0, f.rules_y0, f.rx1 - 35, f.rules_y1, 6, BOX_SHADE);
    if (s->page != PG_MAIN) {
        ROW rr[4];
        int k, m = rules_of(s, rr);
        for (k = 0; k < m; k++) {
            rule_line(&f, &rr[k], f.rules_y0 + 8 + k * RULE_STEP + RULE_STEP * 0.5f, f.sc * 0.92f, 0, 0);
        }
    }
    mg_steel_box(f.rx0 + 35, f.info_y0, f.rx1, f.info_y1, 5, BOX_SHADE);
    if (v->state == NR_PAIRED) {
        if (v->ping_ms >= 0) {
            snprintf(line, sizeof line, "%d ms", v->ping_ms);
        } else {
            snprintf(line, sizeof line, "...");
        }
        row_word("PING", f.rx0 + 60, (f.info_y0 + f.info_y1) * 0.5f, f.sc, MG_LEFT, MG_RGBA(120, 140, 255, 255),
                 MG_RGBA(20, 30, 200, 255));
    } else if (v->state != NR_DIALOG && v->state != NR_FAILED && v->state != NR_OFF) {
        snprintf(line, sizeof line, "%d", v->rooms);
        row_word(s->wifi == 2 ? "ROOMS ONLINE" : "ROOMS NEARBY", f.rx0 + 60, (f.info_y0 + f.info_y1) * 0.5f, f.sc,
                 MG_LEFT, MG_RGBA(120, 140, 255, 255), MG_RGBA(20, 30, 200, 255));
    } else {
        line[0] = 0;
        row_word("CONNECTING", f.rx0 + 60, (f.info_y0 + f.info_y1) * 0.5f, f.sc, MG_LEFT, MG_RGBA(120, 140, 255, 255),
                 MG_RGBA(20, 30, 200, 255));
    }
    if (line[0] != 0) {
        capsule(line, f.rx1 - 200, f.rx1 - 40, (f.info_y0 + f.info_y1) * 0.5f, f.sc, SF_RED, SF_RED);
    }
    mg_steel_box(f.rx0 - 10, f.help_y0, f.rx1, f.help_y1, 12, BOX_SHADE);
    {
        /* the state, what went wrong last (yellow), what the cursor's choice does */
        float x = f.rx0 + 18, y = f.help_y0 + 30, w = f.rx1 - f.rx0 - 36;
        status_text(s, line, sizeof line);
        if (line[0] != 0) {
            mg_msg(line, x, y, MSG_SCALE, MG_LEFT, INK);
            y += MSG_STEP + 4;
        }
        if (y < f.help_y1 - 8 - MSG_STEP * 0.5f) {
            mg_msg_wrapped(help_of(s, r, n), x, y, w, MSG_SCALE, MSG_STEP, MG_LEFT, INK);
        }
    }
    for (i = 0; i < n; i++) {
        PLACE p;
        int chosen = s->row == i;
        place(s, r, n, i, &p);
        if (p.kind == K_BOX) {
            rule_line(&f, &r[i], p.cy, p.sc, chosen, blink);
            continue;
        }
        /* SECRET FACTOR's item: its plate, the glow over the chosen one; its word at full when chosen, else 0.8 (as
           dm0f_menu_move); the words SECRET FACTOR's (measured on the console: cyan, a blue edge), BACK's red */
        mg_sf_lens(p.cx, p.cy, p.rx, LENS_RY, chosen ? glow : 0.0f);
        if (p.kind == K_BACK) {
            sf_word(r[i].label, &p, MG_RGBA(255, 120, 100, 255), MG_RGBA(225, 20, 30, 255), MG_RGBA(60, 0, 0, 255), chosen);
        } else if (r[i].off) {
            sf_word(r[i].label, &p, MG_RGBA(140, 140, 155, 255), MG_RGBA(140, 140, 155, 255), MG_RGBA(50, 50, 60, 255), 0);
        } else {
            sf_word(r[i].label, &p, SF_CYAN, SF_CYAN, SF_BLUE, chosen);
        }
    }
    mg_fade(s->fade);
}

static void done(void) {
    mg_done();
}

/* the black over the menu up to whole, a frame at a time, the sound kept going */
static void fade_out(void) {
    while (cur.fade < 255) {
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
        cur.fade = cur.fade + FADE_STEP < 255 ? cur.fade + FADE_STEP : 255;
        publish();
    }
    sceDisplayWaitVblankStart();
    sdl_audio_frame();
}

/* ---- the run, on the game's thread ---- */

static void publish(void) {
    int next = !shown_at;
    shown[next] = cur;
    __sync_synchronize();
    shown_at = next;
}

/* back to the links' page: the room left and the link closed */
static void to_links(void) {
    net_room_close();
    memset(&cur.view, 0, sizeof cur.view);
    cur.view.state = NR_OFF;
    cur.page = PG_LINK, cur.row = cur.wifi == 2 ? 1 : 0;   /* ONLINE's row, or ADHOC's */
}

/* an ONLINE box changed (X or RIGHT: the next value, LEFT: the one before) */
static void toggle(int id, int step) {
    sound(SE_CURSOR);
    if (id == M_NETCODE) {
        cur.rollback = want_rollback = !cur.rollback;
    } else if (id == M_WINDOW || id == M_DELAY) {
        /* AUTO, 2F to 8F (0, 2 to 8) */
        int* f = id == M_WINDOW ? &cur.window : &cur.delay_frames;
        int at = ((*f ? *f - 1 : 0) + step + 8) % 8;
        *f = at ? at + 1 : 0;
        want_window = cur.window, want_delay = cur.delay_frames;
    } else if (id == M_TIME) {
        cur.fight_time = want_time = (cur.fight_time + step + 4) % 4;
    } else {
        cur.frames_shown = want_frames = !cur.frames_shown;
    }
}

/* a row taken (X, or a tap on the chosen one): 1 when the menu is done (3: LOCAL, the game's own Versus) */
static int take(const ROW* r, int n) {
    if (cur.row >= n) {
        return 0;
    }
    if (r[cur.row].off) {
        sound(SE_CANCEL);   /* a room that can't be joined (its why on the help line): the game's cancel */
        return 0;
    }
    if (cur.page == PG_LINK) {
        if (r[cur.row].id == L_BACK) {
            sound(SE_CANCEL);
            return 1;
        }
        sound(SE_DECIDE);
        if (r[cur.row].id == L_LOCAL) {
            return 3;       /* the game's own Versus, its two pads */
        }
        cur.wifi = r[cur.row].id == L_ONLINE ? 2 : 0;
        cur.page = PG_MAIN, cur.row = 0;
        cur.view.state = NR_DIALOG;
        publish();
        net_room_open(cur.wifi == 2 ? &net_link_online : &net_link_adhoc);
        return 0;
    }
    if (cur.page == PG_MAIN && (r[cur.row].id == M_NETCODE || r[cur.row].id == M_WINDOW || r[cur.row].id == M_DELAY ||
                        r[cur.row].id == M_FRAMES || r[cur.row].id == M_TIME)) {
        toggle(r[cur.row].id, 1);
        return 0;
    }
    if (cur.view.state == NR_FAILED) {
        sound(SE_CANCEL);
        to_links();
        return 0;
    }
    sound(cur.page == PG_MAIN && r[cur.row].id == M_BACK ? SE_CANCEL
          : cur.page == PG_LIST && cur.row >= cur.view.rooms ? SE_CANCEL
          : cur.page == PG_ROOM && r[cur.row].id != R_START ? SE_CANCEL
                                                             : SE_DECIDE);
    switch (cur.page) {
    case PG_MAIN:
        vita_net_set_fight_time(cur.fight_time);
        last_wifi = cur.wifi;
        if (r[cur.row].id == M_CREATE) {
            vita_net_set_netcode(cur.wifi == 2 && cur.rollback, cur.wifi == 2 && cur.frames_shown,
                                 cur.rollback ? cur.delay_box : cur.delay_frames ? cur.delay_frames : -1, cur.window);
            net_room_host();
        } else if (r[cur.row].id == M_OPTIONS) {
            return 4;       /* OPTION MODE, last_wifi's page again after it */
        } else if (r[cur.row].id == M_JOIN) {
            vita_net_set_netcode(cur.wifi == 2 && cur.rollback, cur.wifi == 2 && cur.frames_shown,
                                 cur.rollback ? cur.delay_box : cur.delay_frames ? cur.delay_frames : -1, cur.window);
            cur.page = PG_LIST, cur.row = 0;
        } else {
            to_links();
        }
        break;
    case PG_LIST:
        if (cur.row < cur.view.rooms) {
            net_room_join(cur.row);
        } else {
            cur.page = PG_MAIN, cur.row = M_JOIN;
        }
        break;
    case PG_ROOM:
        if (r[cur.row].id == R_START) {
            net_room_start();
        } else {
            net_room_leave();
        }
        break;
    }
    return 0;
}

/* O: a page back; 1 when the menu is done */
static int back(void) {
    if (cur.page == PG_LINK) {
        sound(SE_CANCEL);
        return 1;
    }
    if (cur.view.state == NR_DIALOG) {
        return 0;
    }
    sound(SE_CANCEL);
    if (cur.view.state == NR_FAILED || cur.page == PG_MAIN) {
        to_links();
        return 0;
    }
    if (cur.page == PG_ROOM) {
        net_room_leave();
    } else {
        cur.page = PG_MAIN, cur.row = M_JOIN;
    }
    return 0;
}

/* PG_MAIN's cursor (SECRET FACTOR's way): UP and DOWN along the left column (CREATE A ROOM, JOIN A ROOM, OPTIONS,
   BACK), RIGHT into the rules' boxes (back to where it came from by O, or UP or DOWN past their ends; LEFT and RIGHT
   there change a value). 1 when the press was taken */
static int main_move(const ROW* r, int n, uint32_t press) {
    int box = r[cur.row].value != NULL, k, first = -1, last = -1;
    for (k = 0; k < n; k++) {
        if (r[k].value != NULL) {
            first = first < 0 ? k : first;
            last = k;
        }
    }
    if (!box) {
        if (press & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
            int step = press & SCE_CTRL_UP ? n - 1 : 1;
            k = cur.row;
            do {
                k = (k + step) % n;
            } while (r[k].value != NULL && k != cur.row);
            cur.row = k;
            sound(SE_CURSOR);
            return 1;
        }
        if ((press & SCE_CTRL_RIGHT) && first >= 0) {
            cur.ret = cur.row, cur.row = first;
            sound(SE_CURSOR);
            return 1;
        }
        return 0;
    }
    if ((press & SCE_CTRL_CIRCLE) || ((press & SCE_CTRL_UP) && cur.row == first) ||
        ((press & SCE_CTRL_DOWN) && cur.row == last)) {
        cur.row = cur.ret < n && r[cur.ret].value == NULL ? cur.ret : 0;
        sound(press & SCE_CTRL_CIRCLE ? SE_CANCEL : SE_CURSOR);
        return 1;
    }
    if (press & (SCE_CTRL_UP | SCE_CTRL_DOWN)) {
        cur.row += press & SCE_CTRL_UP ? -1 : 1;
        sound(SE_CURSOR);
        return 1;
    }
    return 0;   /* RIGHT on a value: the value's change */
}

/* LOCAL taken (a PS TV's): the game's own Versus next, its menu not opened again for it (host_net.c) */
static int local_chosen;
static int options_chosen;      /* OPTIONS taken: OPTION MODE next, decided without its buttons (host_net.c) */

int vita_net_options(void) {
    int was = options_chosen;
    options_chosen = 0;
    return was;
}

int vita_net_local(void) {
    return local_chosen;
}

void vita_net_local_done(void) {
    local_chosen = 0;
}

/* VERSUS is the rooms' menu's, on a PS TV too (its LOCAL row the game's own Versus) */
int vita_net_wanted(void) {
    return !local_chosen;
}

/* VERSUS chosen: 1 when the rooms' menu took it (and is done), 2 when a session starts, 3 for LOCAL (the game's own
   Versus, a PS TV's two pads) */
int vita_net_rooms(void (*sound_fn)(unsigned char)) {
    uint32_t prev, repeat_at = 0;
    unsigned frames = 0, held_told = 0;
    int finished = 0, was_room = 0, glow_row = -1, glow_page = -1;
    uint64_t t_top = 0, t_vbl = 0, t_snd = 0;
    se = sound_fn;
    host_log("net: the rooms' menu");
    prev = mg_buttons();
    memset(&cur, 0, sizeof cur);
    cur.view.state = NR_OFF;
    cur.page = PG_LINK;
    cur.fade = 255;
    cur.rollback = want_rollback, cur.frames_shown = want_frames, cur.delay_box = -1;   /* AUTO */
    cur.window = want_window, cur.delay_frames = want_delay;
    cur.fight_time = want_time;
    if (vita_net_rooms_again() && last_wifi >= 0) {
        /* a session left by its players: back on its link's page (CREATE A ROOM, JOIN A ROOM), the link opened again */
        vita_net_rooms_again_done();
        host_log("net: the rooms' menu again, on %s", last_wifi == 2 ? "ONLINE" : "ADHOC");
        cur.wifi = last_wifi;
        cur.page = PG_MAIN, cur.row = 0;
        cur.view.state = NR_DIALOG;
        publish();
        net_room_open(cur.wifi == 2 ? &net_link_online : &net_link_adhoc);
    }
    vita_net_rooms_again_done();
    publish();
    publish();
    mg_load();
    rd_vgl_menu(draw, done);
    while (!finished) {
        ROW r[ROWS_MAX];
        uint32_t now = mg_buttons(), press = now & ~prev;
        const uint32_t dirs = SCE_CTRL_UP | SCE_CTRL_DOWN;
        int n, in_room;
        float tx, ty;
        uint64_t t_was = t_top, vbl_was = t_vbl, snd_was = t_snd;
        t_top = sceKernelGetProcessTimeWide();
        if (t_was != 0 && t_top - t_was > 50000 && held_told < 20) {
            /* a frame of the menu's held (the music is made a frame at a time here): where, to be put right */
            held_told++;
            host_log("net: the menu's frame took %u ms (vblank %u, sound %u, the rest %u; state %d)",
                     (unsigned)((t_top - t_was) / 1000), (unsigned)((vbl_was - t_was) / 1000),
                     (unsigned)((snd_was - vbl_was) / 1000), (unsigned)((t_top - snd_was) / 1000), cur.view.state);
        }
        sceDisplayWaitVblankStart();
        t_vbl = sceKernelGetProcessTimeWide();
        sdl_audio_frame();
        t_snd = sceKernelGetProcessTimeWide();
        frames++;
        cur.fade = cur.fade > FADE_STEP ? cur.fade - FADE_STEP : 0;
        if ((now & dirs) != 0 && (now & dirs) == (prev & dirs)) {
            if (frames >= repeat_at) {
                press |= now & dirs;
                repeat_at = frames + 7;
            }
        } else {
            repeat_at = frames + 24;
        }
        prev = now;
        if (cur.page != PG_LINK) {
            net_room_view(&cur.view);
        }
        /* the room's page while in one; out of it, back where it was asked from */
        in_room = cur.view.state == NR_HOSTING || cur.view.state == NR_JOINING || cur.view.state == NR_PAIRED ||
                  cur.view.state == NR_SYNC || cur.view.state == NR_GO;
        if (cur.view.state == NR_GO) {
            finished = 2;   /* the session on: the menu closes, the program starts again */
        }
        if (cur.page == PG_LINK) {
        } else if (in_room && cur.page != PG_ROOM) {
            cur.page = PG_ROOM, cur.row = 0;
        } else if (!in_room && cur.page == PG_ROOM) {
            cur.page = was_room == NR_JOINING || was_room == NR_PAIRED ? PG_LIST : PG_MAIN;
            cur.row = 0;
        }
        was_room = in_room ? cur.view.state : was_room;
        n = rows_of(&cur, r);
        if (cur.row >= n) {
            cur.row = n > 0 ? n - 1 : 0;
        }
        /* the glow: from whole again when the cursor moves, else 9 degrees on (dm0f_menu_glow) */
        cur.glow = cur.row != glow_row || cur.page != glow_page ? 0 : (cur.glow + 9) % 360;
        glow_row = cur.row, glow_page = cur.page;
        if (finished) {
        } else if (note_up(&cur)) {
            if (press & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE)) {
                cur.note_seen = cur.view.note_no;      /* the window closed: the page under it again */
                sound(press & SCE_CTRL_CROSS ? SE_DECIDE : SE_CANCEL);
            }
            mg_tapped(&tx, &ty);    /* a tap: nothing to take under the window */
        } else if (cur.view.state != NR_DIALOG || cur.page == PG_LINK) {
            if (mg_tapped(&tx, &ty)) {
                int i;
                tx -= (960.0f - menu_w) * 0.5f;     /* ORIGINAL's 4:3 view: its left edge the menu's 0 */
                for (i = 0; i < n; i++) {
                    float x0, y0, x1, y1;
                    row_box(&cur, r, n, i, &x0, &y0, &x1, &y1);
                    if (tx >= x0 && tx < x1 && ty >= y0 - 4 && ty < y1 + 4) {
                        if (cur.row == i) {
                            finished = take(r, n);
                        } else {
                            cur.row = i;
                            sound(SE_CURSOR);
                        }
                        break;
                    }
                }
            }
            if (finished) {
            } else if (cur.page == PG_MAIN && cur.view.state != NR_FAILED && n > 1 &&
                       (press & (SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_RIGHT | SCE_CTRL_CIRCLE)) &&
                       main_move(r, n, press)) {
                /* the left column (CREATE A ROOM, JOIN A ROOM, OPTIONS, BACK) and, RIGHT from it, the rules */
            } else if ((press & SCE_CTRL_UP) && n > 1) {
                cur.row = (cur.row + n - 1) % n;
                sound(SE_CURSOR);
            } else if ((press & SCE_CTRL_DOWN) && n > 1) {
                cur.row = (cur.row + 1) % n;
                sound(SE_CURSOR);
            } else if ((press & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT)) && cur.page == PG_MAIN && cur.row < n &&
                       (r[cur.row].id == M_NETCODE || r[cur.row].id == M_WINDOW || r[cur.row].id == M_DELAY ||
                        r[cur.row].id == M_FRAMES || r[cur.row].id == M_TIME) &&
                       cur.view.state != NR_FAILED) {
                toggle(r[cur.row].id, (press & SCE_CTRL_LEFT) ? -1 : 1);
            } else if (press & SCE_CTRL_CROSS) {
                finished = take(r, n);
            } else if (press & SCE_CTRL_CIRCLE) {
                finished = back();
            }
        }
        publish();
    }
    fade_out();
    if (finished != 2) {
        net_room_close();   /* a session keeps the room's link for its frames */
    }
    rd_vgl_menu(NULL, NULL);
    mg_free();
    /* the buttons let go before the game has them again, so its menu doesn't take this one's last press */
    while (mg_buttons() & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START)) {
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
    }
    if (finished == 3) {
        local_chosen = 1;
    }
    if (finished == 4) {
        options_chosen = 1;
        net_session_rooms_again();      /* this page again when OPTION MODE is left */
    }
    host_log("net: the rooms' menu closed%s", finished == 2 ? ": the session begins" : finished == 3 ? ": LOCAL"
                                              : finished == 4 ? ": OPTIONS" : "");
    return finished >= 2 && finished <= 4 ? finished : 1;
}
