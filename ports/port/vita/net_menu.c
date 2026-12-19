/*
 * net_menu.c  The rooms' menu (ports/MULTIPLAYER.md): VERSUS opens it (on a PS TV with LOCAL too: the game's own
 * Versus, two pads on one console). Drawn as the settings menu is (menu_gfx.h: the disc's marble, pills and font),
 * over the game, which waits on its thread meanwhile (the sound kept going here, a frame at a time).
 *
 *   VERSUS MODE    ADHOC / ONLINE / LOCAL (a PS TV's) / BACK (the link: net_link.h)
 *   ADHOC VERSUS   CREATE A ROOM / JOIN A ROOM / BACK
 *   ONLINE VERSUS  the same, and two boxes: the netcode (DELAY or ROLLBACK, the host's used) and the frames shown in
 *                  the fight (between the hyper gauges)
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
enum { M_CREATE, M_JOIN, M_NETCODE, M_WINDOW, M_DELAY, M_FRAMES, M_TIME, M_BACK };
enum { R_START, R_LEAVE };
enum { ROWS_MAX = NR_ROOMS + 2 };    /* the rooms and BACK; PG_MAIN's 7 rows at most (ONLINE, ROLLBACK) */

typedef struct {
    int page, row;
    int wifi;           /* the link chosen: 0 AdHoc, 2 the internet */
    int rollback;       /* the ONLINE boxes: the netcode wanted (ROLLBACK, else DELAY), the frames shown in the fight */
    int frames_shown;
    int delay_box;      /* with ROLLBACK: the delay, -1 AUTO (the round trip's) or 0 to 3 */
    int window;         /* with ROLLBACK: the frames guessed at most in a fight, 2 to 8 */
    int fight_time;     /* the TIME LIMIT box (both links; the host's room's): the game's round_time_no, 0 to 3 */
    int fade;           /* black over the menu: 255 to 0 as it opens, back as it closes */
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
    const char* value;  /* a box's: its value at the right, between arrows when chosen (the settings menu's way) */
} ROW;

/* the ONLINE boxes, kept while the game runs */
static int want_rollback, want_frames = 1, want_window = 2;
static int want_time = 2;       /* the TIME LIMIT box: the game's GAME OPTION values (30, 60, 99, none), 99 first */
static int last_wifi = -1;      /* the link of the last session's room: the menu opened on it again after a QUIT */

static int rows_of(const SHOWN* s, ROW* r) {
    static const ROW create = { "CREATE A ROOM", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255), M_CREATE };
    static const ROW join = { "JOIN A ROOM", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255), M_JOIN };
    static const ROW link_rows[] = {
        { "ADHOC", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255), L_ADHOC },
        { "ONLINE", 0, MG_RGBA(255, 222, 120, 255), MG_RGBA(255, 120, 30, 255), L_ONLINE },
        { "LOCAL", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255), L_LOCAL },
    };
    const ROW back = { "BACK", 0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255),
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
    if (v->state == NR_DIALOG || v->state == NR_OFF) {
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
        if (s->wifi == 2) {
            ROW net = { "NETCODE", 0, MG_RGBA(255, 222, 120, 255), MG_RGBA(255, 120, 30, 255), M_NETCODE,
                        s->rollback ? "ROLLBACK" : "DELAY" };
            ROW fr = { "SHOW FRAMES", 0, MG_RGBA(235, 190, 255, 255), MG_RGBA(160, 70, 255, 255), M_FRAMES,
                       s->frames_shown ? "ON" : "OFF" };
            r[n++] = net;
            if (s->rollback) {
                /* the delay with ROLLBACK always AUTO (the round trip's): no box for it */
                static const char* const windows[] = { "2F", "3F", "4F", "5F", "6F", "7F", "8F" };
                ROW wn = { "ROLLBACK", 0, MG_RGBA(255, 190, 150, 255), MG_RGBA(240, 90, 60, 255), M_WINDOW,
                           windows[s->window - 2] };
                r[n++] = wn;
            }
            r[n++] = fr;
        }
        {
            static const char* const times[] = { "30", "60", "99", "INFINITE" };
            ROW tm = { "TIME LIMIT", 0, MG_RGBA(255, 240, 150, 255), MG_RGBA(230, 170, 20, 255), M_TIME,
                       times[s->fight_time & 3] };
            r[n++] = tm;
        }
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

/* a row's pill (of n): as the settings menu's, wide to the right; closer together when many */
/* the menu's width: 960, or 720 in ORIGINAL's 4:3 view (mg_area_43, the render thread's; read by the touches too) */
static volatile float menu_w = 960.0f;

static float rows_left(void) {
    return menu_w < 900.0f ? 296.0f : 330.0f;
}

static void row_box(int i, int n, float* x0, float* y0, float* x1, float* y1) {
    float step = n > 5 ? 290.0f / n : 55.0f, h = n > 5 ? step - 8 : 42.0f;
    *y0 = 130 + i * step, *y1 = *y0 + h;
    *x0 = rows_left() - i * 20.0f, *x1 = menu_w - 28 - i * 20.0f;
}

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
    if (v->state == NR_FAILED) {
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
               : id == M_DELAY ? (s->delay_box < 0 ? "AUTO: the delay from the ping, less the frames that rollback "
                                                     "covers in a fight. The host's is used."
                                  : s->delay_box == 0 ? "0: no delay, rollback covering the ROLLBACK frames. Raised by itself "
                                                        "when the ping asks for more. The host's is used."
                                                      : "The frames of delay, rollback covering the ROLLBACK frames. Raised by "
                                                        "itself when the ping asks for more. The host's is used.")
               : id == M_WINDOW ? "The frames guessed at most in a fight, and put right when the other's controls come: "
                                  "the delay is as much shorter. Past 4, a correction may cost the Vita a frame. The "
                                  "host's is used."
               : id == M_FRAMES ? "Show the ping and the netcode's frames (delay, rollback) between the two hyper gauges "
                                  "in the fight."
               : id == M_TIME ? "The fights' clock in the room's Versus, as GAME OPTION's TIME LIMIT. The host's choice "
                                "is used."
                                : "Return to the main menu.";
    }
    if (s->page == PG_LIST) {
        if (s->row < v->rooms) {
            if (v->room[s->row].why[0] != 0) {
                snprintf(line, sizeof line, "Can't be joined. %s.", v->room[s->row].why);
            } else {
                snprintf(line, sizeof line, "Join %s's room.", v->room[s->row].name);
            }
            return line;
        }
        return v->rooms == 0 ? (s->wifi == 2 ? "No rooms online yet: ask the other player to create one."
                                             : "No rooms nearby yet: ask the other player to create one.")
                             : s->wifi == 2 ? "Back to ONLINE VERSUS." : "Back to ADHOC VERSUS.";
    }
    if (v->state == NR_PAIRED && v->host && id == R_START) {
        return "Start the Versus: both consoles start the game again with your memory card, then go to the fight.";
    }
    switch (v->state) {
    case NR_SYNC:
    case NR_GO:
        return "Synchronising the two consoles: the host's characters, extras and options to the guest.";
    case NR_HOSTING:
        snprintf(line, sizeof line, "Your room is open as %s. The other PS Vita joins it from JOIN A ROOM.", v->self);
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
            snprintf(big, n, "Joining the room...");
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

static void draw(void) {
    static const char* const keys[] = { "[X]", "Choose", "[O]", "Back" };
    const SHOWN* s = &shown[shown_at];
    const NR_VIEW* v = &s->view;
    ROW r[ROWS_MAX];
    char line[96];
    int n = rows_of(s, r), i;
    float bx;
    float W;
    mg_begin();
    W = menu_w = mg_area_43();
    mg_cursor_at((unsigned)(s->page * 100 + s->row));
    mg_wallpaper();
    mg_title(s->page == PG_LINK ? "VERSUS" : s->wifi == 2 ? "ONLINE" : "ADHOC",
             s->page == PG_LINK ? "MODE" : "VERSUS");
    mg_header(s->page == PG_LINK ? "Choose the connection mode" : s->page == PG_LIST ? "Pick a room to join."
              : s->page == PG_ROOM ? "Your room." : "Create a room or pick one.");
    /* the round trip once two are in a room; the rooms heard otherwise */
    if (v->state == NR_PAIRED) {
        if (v->ping_ms >= 0) {
            snprintf(line, sizeof line, "Ping: %d ms (slow ones %d)", v->ping_ms, v->ping_worst_ms);
        } else {
            snprintf(line, sizeof line, "Ping: ...");
        }
    } else if (s->page != PG_LINK && v->state != NR_DIALOG && v->state != NR_FAILED && v->state != NR_OFF) {
        snprintf(line, sizeof line, s->wifi == 2 ? "Rooms online: %d" : "Rooms nearby: %d", v->rooms);
    } else {
        line[0] = 0;
    }
    mg_text(line, W - 18, 62, 0.72f, MG_RIGHT, WHITE, WHITE, MG_RGBA(10, 10, 30, 255), 1.5f, 0);
    bx = W - 18 - mg_hint_width(keys, 4);
    mg_hint(keys, 4, bx, 98);
    status_text(s, line, sizeof line);
    if (line[0] != 0) {
        /* under the rows; with none (connecting, no rooms yet), in the screen's middle */
        mg_text(line, n > 0 ? rows_left() : W * 0.5f, n > 0 ? 146 + n * 55.0f : 250, 0.95f, n > 0 ? MG_LEFT : MG_CENTRE, WHITE,
                MG_RGBA(200, 205, 225, 255), EDGE, 2.0f, 1);
    }
    for (i = 0; i < n; i++) {
        float x0, y0, x1, y1, cy, sc = 1.0f;
        int chosen = s->row == i;
        row_box(i, n, &x0, &y0, &x1, &y1);
        cy = (y0 + y1) * 0.5f;
        if (y1 - y0 < 40) {
            sc = (y1 - y0) / 42.0f;
        }
        if (row_word_width(r[i].label, sc) > x1 - x0 - 60) {
            sc = (x1 - x0 - 60) / row_word_width(r[i].label, 1.0f);
        }
        if (r[i].off) {
            const unsigned dim = MG_RGBA(150, 155, 170, 255);
            mg_pill(0, x0, y0, x1, y1, MG_RGBA(120, 125, 140, 150));
            if (chosen) {
                mg_pill(1, x0, y0, x1, y1, (mg_blink() & 0x00ffffffu) | ((mg_blink() >> 24) * 3 / 5) << 24);
            }
            row_word(r[i].label, (x0 + x1) * 0.5f, cy, sc, MG_CENTRE, dim, dim);
            continue;
        }
        mg_choice_pill(chosen, x0, y0, x1, y1);
        if (r[i].value != NULL) {
            /* a box, as the settings menu's rows: its name at the left, its value at the right (kept in place),
               the yellow arrows 26 pixels either side of the value when chosen */
            float vs = sc, right = x1 - 30, vx = right - 26, left = vx - row_word_width(r[i].value, vs) - 26;
            row_word(r[i].label, x0 + 34, cy, sc, MG_LEFT, r[i].top, r[i].bottom);
            row_word(r[i].value, vx, cy, vs, MG_RIGHT, WHITE, MG_RGBA(200, 205, 225, 255));
            if (chosen) {
                mg_arrows(left, right, cy);
            }
            continue;
        }
        /* the cursor is the pill's blink: the text keeps its colours */
        row_word(r[i].label, (x0 + x1) * 0.5f, cy, sc, MG_CENTRE, r[i].top, r[i].bottom);
    }
    /* what the chosen row does, and the last thing that went wrong */
    mg_fill(22, 440, W - 22, 530, MG_RGBA(8, 18, 85, 225), MG_RGBA(8, 14, 70, 235));
    mg_frame_rect(22, 440, W - 22, 530, 2, MG_RGBA(80, 120, 255, 255));
    if (v->note[0] != 0 && v->state != NR_FAILED && s->page != PG_LINK) {
        int k = mg_text_wrapped(v->note, 42, 448, W - 84, 0.75f, 21, MG_RGBA(255, 230, 90, 255), 0, 0);
        if (k < 3) {
            mg_text_wrapped(help_of(s, r, n), 42, 450 + k * 21, W - 84, 0.75f, 21, WHITE, 0, 0);
        }
    } else {
        /* ORIGINAL's narrower box: a size smaller, three lines fit in it */
        int k = mg_text_wrapped(help_of(s, r, n), 42, 452, W - 84, W < 900.0f ? 0.74f : 0.85f, W < 900.0f ? 23 : 26, WHITE,
                                0, 0);
        if (k < 2) {
            /* under the help's one line, wrapped within the box (one line, two at most, to its bottom) */
            mg_text_wrapped(s->page == PG_LINK ? "Both consoles need the same version of the game, PRESET and ASPECT RATIO."
                            : s->wifi == 2 ? "Lobby: both consoles need the same version, PRESET and ASPECT RATIO."
                                           : "Lobby: AdHoc, the PS Vita consoles nearby. Both need the same PRESET and "
                                        "ASPECT RATIO.",
                            42, 484, W - 84, 0.7f, 20, MG_RGBA(170, 190, 255, 255), 0, 0);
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
    } else if (id == M_WINDOW) {
        cur.window = want_window = (cur.window - 2 + step + 7) % 7 + 2;     /* 2 to 8 */
    } else if (id == M_DELAY) {
        cur.delay_box = -1;     /* AUTO only (no box now) */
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
            vita_net_set_netcode(cur.wifi == 2 && cur.rollback, cur.wifi == 2 && cur.frames_shown, cur.delay_box,
                                 cur.window);
            net_room_host();
        } else if (r[cur.row].id == M_JOIN) {
            vita_net_set_netcode(cur.wifi == 2 && cur.rollback, cur.wifi == 2 && cur.frames_shown, cur.delay_box,
                                 cur.window);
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

/* LOCAL taken (a PS TV's): the game's own Versus next, its menu not opened again for it (host_net.c) */
static int local_chosen;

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
    int finished = 0, was_room = 0;
    uint64_t t_top = 0, t_vbl = 0, t_snd = 0;
    se = sound_fn;
    host_log("net: the rooms' menu");
    prev = mg_buttons();
    memset(&cur, 0, sizeof cur);
    cur.view.state = NR_OFF;
    cur.page = PG_LINK;
    cur.fade = 255;
    cur.rollback = want_rollback, cur.frames_shown = want_frames, cur.delay_box = -1;   /* AUTO */
    cur.window = want_window;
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
        if (finished) {
        } else if (cur.view.state != NR_DIALOG || cur.page == PG_LINK) {
            if (mg_tapped(&tx, &ty)) {
                int i;
                tx -= (960.0f - menu_w) * 0.5f;     /* ORIGINAL's 4:3 view: its left edge the menu's 0 */
                for (i = 0; i < n; i++) {
                    float x0, y0, x1, y1;
                    row_box(i, n, &x0, &y0, &x1, &y1);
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
    host_log("net: the rooms' menu closed%s", finished == 2 ? ": the session begins" : finished == 3 ? ": LOCAL" : "");
    return finished == 2 || finished == 3 ? finished : 1;
}
