/*
 * net_menu.c  The rooms' menu (ports/MULTIPLAYER.md): VERSUS on a PS Vita handheld opens it (a PS TV keeps the
 * game's own Versus, two pads on one console). Drawn as the settings menu is (menu_gfx.h: the disc's marble, pills
 * and font), over the game, which waits on its thread meanwhile (the sound kept going here, a frame at a time).
 *
 *   VERSUS MODE    ADHOC / WI-FI / ONLINE / BACK (the link: net_link.h)
 *   ADHOC VERSUS   CREATE A ROOM / JOIN A ROOM / BACK (WI-FI VERSUS the same)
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
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"
#include "menu_gfx.h"
#include "net_room.h"
#include "rd_vgl.h"
#include "vita_sys.h"

void sdl_audio_frame(void);     /* sdl_audio.c: the sound's frame, the game's loop's own being held */

/* the game's system sounds (its na_req, handed in by the hook): 1 the cursor, 2 a choice, 3 back */
static void (*se)(unsigned char);
enum { SE_CURSOR = 1, SE_DECIDE = 2, SE_CANCEL = 3 };

static void sound(int no) {
    if (se != NULL) {
        se((unsigned char)no);
    }
}

enum { PG_LINK, PG_MAIN, PG_LIST, PG_ROOM };
enum { L_ADHOC, L_WIFI, L_ONLINE, L_BACK, L_ITEMS };
enum { M_CREATE, M_JOIN, M_BACK, M_ITEMS };
enum { R_START, R_LEAVE };
enum { ROWS_MAX = NR_ROOMS + 1 };

typedef struct {
    int page, row;
    int wifi;           /* the link chosen: 0 AdHoc, 1 UDP on the Wi-Fi network, 2 the internet */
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
} ROW;

static int rows_of(const SHOWN* s, ROW* r) {
    static const ROW main_rows[M_ITEMS] = {
        { "CREATE A ROOM", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255) },
        { "JOIN A ROOM", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255) },
        { "BACK", 0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255) },
    };
    static const ROW link_rows[L_ITEMS] = {
        { "ADHOC", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255) },
        { "WI-FI", 0, MG_RGBA(150, 222, 255, 255), MG_RGBA(70, 120, 255, 255) },
        { "ONLINE", 0, MG_RGBA(255, 222, 120, 255), MG_RGBA(255, 120, 30, 255) },
        { "BACK", 0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255) },
    };
    const ROW back = { "BACK", 0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255) };
    int n = 0, i;
    const NR_VIEW* v = &s->view;
    if (s->page == PG_LINK) {
        for (i = 0; i < L_ITEMS; i++) {
            r[n++] = link_rows[i];
        }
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
        for (i = 0; i < M_ITEMS; i++) {
            r[n++] = main_rows[i];
        }
        break;
    case PG_LIST:
        for (i = 0; i < v->rooms; i++) {
            ROW x = { v->room[i].name, v->room[i].why[0] != 0, MG_RGBA(255, 222, 120, 255),
                      MG_RGBA(255, 120, 30, 255) };
            r[n++] = x;
        }
        r[n++] = back;
        break;
    case PG_ROOM: {
        ROW start = { "START VERSUS", 0, MG_RGBA(170, 255, 205, 255), MG_RGBA(40, 200, 120, 255) };
        ROW leave = { v->state == NR_JOINING ? "CANCEL" : (v->state == NR_PAIRED || v->state == NR_SYNC) && !v->host
                                                              ? "LEAVE ROOM"
                                                              : "CLOSE ROOM",
                      0, MG_RGBA(255, 130, 105, 255), MG_RGBA(230, 20, 30, 255) };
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
static void row_box(int i, int n, float* x0, float* y0, float* x1, float* y1) {
    float step = n > 5 ? 290.0f / n : 55.0f, h = n > 5 ? step - 8 : 42.0f;
    *y0 = 130 + i * step, *y1 = *y0 + h;
    *x0 = 330 - i * 20.0f, *x1 = 932 - i * 20.0f;
}

/* ---- the drawing, on the render thread ---- */

static const char* help_of(const SHOWN* s, const ROW* r, int n) {
    const NR_VIEW* v = &s->view;
    static char line[160];
    if (s->page == PG_LINK) {
        return s->row == L_ADHOC ? "Play with a console nearby through Adhoc."
               : s->row == L_WIFI ? "Play with a PS Vita on the same Wi-Fi network as this one (the router carries the "
                                    "game)."
               : s->row == L_ONLINE ? "Play with anyone around the world over the internet, rooms are exposed in a "
                                      "public lobby with P2P used when possible."
                                    : "Return to the main menu.";
    }
    if (v->state == NR_DIALOG || v->state == NR_OFF) {
        return s->wifi == 2 ? "Connecting to the online lobby..." : s->wifi ? "Connecting to the Wi-Fi network..."
                                                                        : "Connecting the PS Vita to the consoles nearby...";
    }
    if (v->state == NR_FAILED) {
        return v->note;
    }
    if (s->page == PG_MAIN) {
        return s->row == M_CREATE ? "Open a room and wait for a guest. You play as the host: the Versus uses your "
                                    "characters and extras."
               : s->row == M_JOIN ? (s->wifi == 2 ? "See the rooms open in the lobby and join one. The host's "
                                                    "characters and extras are used."
                                                  : "See the rooms open nearby and join one. The host's characters and "
                                                    "extras are used.")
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
                             : s->wifi == 2 ? "Back to ONLINE VERSUS." : s->wifi ? "Back to WI-FI VERSUS."
                                                                              : "Back to ADHOC VERSUS.";
    }
    if (v->state == NR_PAIRED && v->host && s->row == R_START) {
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

static void draw(void) {
    static const char* const keys[] = { "[X]", "Choose", "[O]", "Back" };
    const SHOWN* s = &shown[shown_at];
    const NR_VIEW* v = &s->view;
    ROW r[ROWS_MAX];
    char line[96];
    int n = rows_of(s, r), i;
    float bx;
    mg_begin();
    mg_cursor_at((unsigned)(s->page * 100 + s->row));
    mg_wallpaper();
    mg_title(s->page == PG_LINK ? "VERSUS" : s->wifi == 2 ? "ONLINE" : s->wifi ? "WI-FI" : "ADHOC",
             s->page == PG_LINK ? "MODE" : "VERSUS");
    mg_header(s->page == PG_LINK ? "Choose the connection mode" : s->page == PG_LIST ? "Pick a room to join."
              : s->page == PG_ROOM ? "Your room." : "Create a room or pick one.");
    /* the round trip once two are in a room; the rooms heard otherwise */
    if (v->state == NR_PAIRED) {
        if (v->ping_ms >= 0) {
            snprintf(line, sizeof line, "Ping: %d ms", v->ping_ms);
        } else {
            snprintf(line, sizeof line, "Ping: ...");
        }
    } else if (s->page != PG_LINK && v->state != NR_DIALOG && v->state != NR_FAILED && v->state != NR_OFF) {
        snprintf(line, sizeof line, s->wifi == 2 ? "Rooms online: %d" : "Rooms nearby: %d", v->rooms);
    } else {
        line[0] = 0;
    }
    mg_text(line, 942, 62, 0.72f, MG_RIGHT, WHITE, WHITE, MG_RGBA(10, 10, 30, 255), 1.5f, 0);
    bx = 942 - mg_hint_width(keys, 4);
    mg_hint(keys, 4, bx, 98);
    status_text(s, line, sizeof line);
    if (line[0] != 0) {
        /* under the rows; with none (connecting, no rooms yet), in the screen's middle */
        mg_text(line, n > 0 ? 330 : 480, n > 0 ? 146 + n * 55.0f : 250, 0.95f, n > 0 ? MG_LEFT : MG_CENTRE, WHITE,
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
        if (mg_text_width(r[i].label, sc) > x1 - x0 - 60) {
            sc = (x1 - x0 - 60) / mg_text_width(r[i].label, 1.0f);
        }
        if (r[i].off) {
            const unsigned dim = MG_RGBA(150, 155, 170, 255);
            mg_pill(0, x0, y0, x1, y1, MG_RGBA(120, 125, 140, 150));
            if (chosen) {
                mg_pill(1, x0, y0, x1, y1, (mg_blink() & 0x00ffffffu) | ((mg_blink() >> 24) * 3 / 5) << 24);
            }
            mg_text(r[i].label, (x0 + x1) * 0.5f, cy - MG_GLYPH * sc * 0.5f - 1, sc, MG_CENTRE, dim, dim,
                    MG_RGBA(20, 20, 45, 160), 2.0f, 1);
            continue;
        }
        mg_choice_pill(chosen, x0, y0, x1, y1);
        /* the cursor is the pill's blink: the text keeps its colours */
        mg_text(r[i].label, (x0 + x1) * 0.5f, cy - MG_GLYPH * sc * 0.5f - 1, sc, MG_CENTRE, r[i].top, r[i].bottom, EDGE,
                2.0f, 1);
    }
    /* what the chosen row does, and the last thing that went wrong */
    mg_fill(22, 440, 938, 530, MG_RGBA(8, 18, 85, 225), MG_RGBA(8, 14, 70, 235));
    mg_frame_rect(22, 440, 938, 530, 2, MG_RGBA(80, 120, 255, 255));
    if (v->note[0] != 0 && v->state != NR_FAILED && s->page != PG_LINK) {
        int k = mg_text_wrapped(v->note, 42, 448, 876, 0.75f, 21, MG_RGBA(255, 230, 90, 255), 0, 0);
        if (k < 3) {
            mg_text_wrapped(help_of(s, r, n), 42, 450 + k * 21, 876, 0.75f, 21, WHITE, 0, 0);
        }
    } else {
        int k = mg_text_wrapped(help_of(s, r, n), 42, 452, 876, 0.85f, 26, WHITE, 0, 0);
        if (k < 2) {
            /* under the help's one line, wrapped within the box (one line, two at most, to its bottom) */
            mg_text_wrapped(s->page == PG_LINK ? "Both consoles need the same version of the game, PRESET and ASPECT RATIO."
                            : s->wifi == 2 ? "Lobby: both consoles need the same version, PRESET and ASPECT RATIO."
                            : s->wifi ? "Lobby: the PS Vita consoles on this Wi-Fi network. Both need the same PRESET "
                                        "and ASPECT RATIO."
                                      : "Lobby: AdHoc, the PS Vita consoles nearby. Both need the same PRESET and "
                                        "ASPECT RATIO.",
                            42, 484, 876, 0.7f, 20, MG_RGBA(170, 190, 255, 255), 0, 0);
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
    cur.page = PG_LINK, cur.row = cur.wifi == 2 ? L_ONLINE : cur.wifi ? L_WIFI : L_ADHOC;
}

/* a row taken (X, or a tap on the chosen one): 1 when the menu is done */
static int take(const ROW* r, int n) {
    if (cur.row >= n) {
        return 0;
    }
    if (r[cur.row].off) {
        sound(SE_CANCEL);   /* a room that can't be joined (its why on the help line): the game's cancel */
        return 0;
    }
    if (cur.page == PG_LINK) {
        if (cur.row == L_BACK) {
            sound(SE_CANCEL);
            return 1;
        }
        sound(SE_DECIDE);
        cur.wifi = cur.row == L_ONLINE ? 2 : cur.row == L_WIFI;
        cur.page = PG_MAIN, cur.row = 0;
        cur.view.state = NR_DIALOG;
        publish();
        net_room_open(cur.wifi == 2 ? &net_link_online : cur.wifi ? &net_link_udp : &net_link_adhoc);
        return 0;
    }
    if (cur.view.state == NR_FAILED) {
        sound(SE_CANCEL);
        to_links();
        return 0;
    }
    sound(cur.page == PG_MAIN && cur.row == M_BACK ? SE_CANCEL
          : cur.page == PG_LIST && cur.row >= cur.view.rooms ? SE_CANCEL
          : cur.page == PG_ROOM && !(cur.view.state == NR_PAIRED && cur.view.host && cur.row == R_START) ? SE_CANCEL
                                                                                                          : SE_DECIDE);
    switch (cur.page) {
    case PG_MAIN:
        if (cur.row == M_CREATE) {
            net_room_host();
        } else if (cur.row == M_JOIN) {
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
        if (cur.view.state == NR_PAIRED && cur.view.host && cur.row == R_START) {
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

/* VERSUS is the rooms' menu's: on a PS Vita handheld */
int vita_net_wanted(void) {
    return !vita_pstv();
}

/* VERSUS chosen: 1 when the rooms' menu took it (and is done), 0 for the game's own Versus (a PS TV's) */
int vita_net_rooms(void (*sound_fn)(unsigned char)) {
    uint32_t prev, repeat_at = 0;
    unsigned frames = 0;
    int finished = 0, was_room = 0;
    if (vita_pstv()) {
        return 0;
    }
    se = sound_fn;
    host_log("net: the rooms' menu");
    prev = mg_buttons();
    memset(&cur, 0, sizeof cur);
    cur.view.state = NR_OFF;
    cur.page = PG_LINK;
    cur.fade = 255;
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
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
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
    host_log("net: the rooms' menu closed%s", finished == 2 ? ": the session begins" : "");
    return finished == 2 ? 2 : 1;
}
