/*
 * The debug menu (DEBUG_OPTIONS=1 only): L + DOWN + SELECT opens and closes it. UP/DOWN pick a line, LEFT/RIGHT
 * change a setting, CROSS does a line's action, CIRCLE closes. While it is open the game gets no buttons; the game
 * goes on. Its actions are asked of the game's side (src/dc/port_debug.c), done at the start of a game frame; its
 * lines are drawn by the renderer (rd_vgl.c) over the picture.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <psp2/ctrl.h>
#include "vita_debug_menu.h"

extern int vita_debug;
extern int host_test_flags(void);
extern void host_test_flags_set(int f);

/* the game's side asks for these each frame (the program keeps its own names: it calls out, nothing calls in) */
static volatile int pending, game_state[4];
/* the STAGE line's numbers (stage_no; -1 the game's own choice). 9 to 16 are the Dreamcast's second looks of 0 to 7
   (9 + n is stage n's other look; src/stage.c: "the first eight have another look each, from 9 on"). Named from the
   code where it says so (src/scr.c, disp.c, sel_decide.c) and otherwise from each stage's objects (src/setXX_*.c):
     0 Airship (propellers turning, a flag's wave, things crossing the sky)     9 Airship, other look
     1 Desert (WIDE-widened)                                                     10 Desert, other look (widened)
     2 Factory (a machine of nested parts)                                       11 Factory, other look
     3 Carnival (a lit ring of twelve that turns)                                12 Carnival, other look
     4 Swamp (WIDE-widened)                                                      13 Swamp, other look (not widened)
     5 Cave (water in waves, falling drops; widened)                             14 Cave, other look (widened)
     6 Clock Tower (clock hands at the console's time; widened)                  15 Clock Tower, other look (widened)
     7 Raft (a path of 89 keys the ground rides along, shimmering swingers)    16 Raft, other look (twice as fast)
     8 Abyss's stage (the last boss; its core is a stage object, never widened) */
static int port_dbg_stage = -1;

/* the STAGE line's names. 7 is the raft's (a path the ground rides along, its other look twice as fast) */
static const char* const stage_name[9] = {
    "AIRSHIP", "DESERT", "FACTORY", "CARNIVAL", "SWAMP", "CAVE", "CLOCK TOWER", "RAFT", "ABYSS",
};

int vita_net_active(void);

int host_dbg_take(void) {
    int a = pending;
    if (vita_net_active()) {
        pending = 0;
        return 0;   /* an AdHoc session: none of the menu's jumps */
    }
    pending = 0;
    return a;
}

int host_dbg_stage(void) {
    static int read;
    if (!read) {
        /* MVC2_STAGE=n (testing): the stage the menu starts with, so a run can go straight to one stage */
        const char* e = getenv("MVC2_STAGE");
        read = 1;
        if (e != NULL && atoi(e) >= 0 && atoi(e) <= 16) {
            port_dbg_stage = atoi(e);
        }
    }
#ifdef MVC2_HUNT
    return port_dbg_stage;      /* a replay's, for pictures of a stage (VITA/pc-guest/cenarios.sh) */
#else
    return vita_net_active() ? -1 : port_dbg_stage;
#endif
}

/* MVC2_EXTRA=k (testing, with MVC2_STAGE): the next fight on the place's k-th stage added (mods/stages), in its
   order; cenarios.sh pictures each stage added this way */
int host_dbg_extra(void) {
    const char* e = getenv("MVC2_EXTRA");
    return host_dbg_stage() >= 0 && e != NULL ? atoi(e) : 0;
}

void host_dbg_report(int task, int scene, int stage, int fight) {
    game_state[0] = task, game_state[1] = scene, game_state[2] = stage, game_state[3] = fight;
}

void host_dbg_burst(void) {
    extern void rd_vgl_request(int what);
    rd_vgl_request(8);      /* RD_VGL_BURST */
}

static void port_dbg_request(int action, int arg) {
    (void)arg;
    pending = action;
}

static void port_dbg_state(int* task, int* scene, int* stage, int* fight) {
    *task = game_state[0], *scene = game_state[1], *stage = game_state[2], *fight = game_state[3];
}

/* where the game is, for the status line */
static void where(char* buf, int n) {
    static const char* task[] = { "BOOT", "ATTRACT", "GAME", "MENU" };
    static const char* scene[] = { "START", "SELECT", "FIGHT", "CONTINUE", "STAFF", "OVER", "END" };
    int t, s, st, f;
    port_dbg_state(&t, &s, &st, &f);
    if (t == 2 && s >= 0 && s < 7) {
        snprintf(buf, n, "GAME %s  STAGE %d  FIGHT %d", scene[s], st, f);
    } else {
        snprintf(buf, n, "%s %d", t >= 0 && t < 4 ? task[t] : "?", s);
    }
}
extern void rd_vgl_overlay_toggle(void);
extern volatile int vita_prof_on;        /* vita_prof.c */
extern int rd_vgl_overlay_shown(void);
extern int rd_gpu_tl;                    /* render/rd.c: the models turned and lit by the GPU */
extern int rd_vgl_gpu_tl_ok;             /* render/rd_vgl.c: its pool and shader made */
extern int rd_vgl_tl_mode;               /* render/rd_vgl.c: 1 the GPU's vertex shader, 2 expanded on the render thread */
/* net_gekko.c: GekkoNet's stress session, N frames back each frame (ports/GEKKONET.md's phase 2) */
extern void vita_gekko_stress_start(int n);
extern void vita_gekko_stress_stop(void);
extern int vita_gekko_stress_busy(void);
extern const char* vita_gekko_stress_status(void);
/* net_gekko.c: a session on this console alone, the other side made up, through a network of this ping */
extern int vita_net_loopback_start(int ping_ms);
extern void vita_net_loopback_cut(void);
extern int vita_net_loopback_on(void);
extern const char* vita_net_loopback_status(void);

enum { IT_LIFE, IT_CPU1, IT_GAUGE, IT_STAGE, IT_BOSS, IT_STAFF, IT_LOGO, IT_ATTRACT, IT_OVERLAY, IT_PROFILE, IT_GPU_TL,
       IT_STRESS, IT_SAVELIST, IT_SAVEPROF, IT_LOOPBACK, IT_CLOSE, ITEMS };

#define STRESS_MOST 8           /* net_state.c's ring keeps 10 saves: N + 1 of them in use */
static int stress_back = 4;
static int save_minimal = 1;    /* the stress test's saves: the minimal list (net_state.c) or the full parts */
extern void vita_state_live_minimal(int on);
/* net_state.c: which blocks of the game's data and bss play writes, for the minimal save (saveprofile.txt) */
extern void vita_state_profile(int on);
extern int vita_state_profile_on(void);
extern unsigned vita_state_profile_marked(void);
static const int loop_pings[] = { 0, 20, 60, 120, 200 };
static int loop_pick = 2;

static int open, sel;
static unsigned prev;
static volatile unsigned version = 1;
static char note[40];       /* the last action's word */

static const char* on_off(int on) {
    return on ? "ON" : "OFF";
}

static void line_of(int i, char* buf, int n) {
    int f = host_test_flags();
    switch (i) {
    case IT_LIFE:
        snprintf(buf, n, "INFINITE LIFE (HUMAN)   %s", on_off(f & 8));
        break;
    case IT_CPU1:
        snprintf(buf, n, "CPU AT 1 VITAL          %s", on_off(f & 1));
        break;
    case IT_GAUGE:
        snprintf(buf, n, "HYPER GAUGE FULL        %s", on_off(f & 2));
        break;
    case IT_STAGE:
        /* one line: LEFT/RIGHT pick the stage, X applies it (to the character select, the next fight on it) */
        if (port_dbg_stage < 0) {
            snprintf(buf, n, "STAGE  < GAME'S >     X: APPLY");
        } else {
            snprintf(buf, n, "STAGE  < %2d %s%s >  X: APPLY", port_dbg_stage, stage_name[port_dbg_stage % 9],
                     port_dbg_stage >= 9 ? " (ALT)" : "");
        }
        break;
    case IT_BOSS:
        snprintf(buf, n, "NEXT FIGHT: ABYSS");
        break;
    case IT_STAFF:
        snprintf(buf, n, "GO TO: STAFF ROLL");
        break;
    case IT_LOGO:
        snprintf(buf, n, "GO TO: END LOGO (CAPCOM)");
        break;
    case IT_ATTRACT:
        snprintf(buf, n, "GO TO: ATTRACT / TITLE");
        break;
    case IT_OVERLAY:
        snprintf(buf, n, "PERFORMANCE OVERLAY     %s", on_off(rd_vgl_overlay_shown()));
        break;
    case IT_PROFILE:
        snprintf(buf, n, "PROFILE THE GAME (LOG)  %s", on_off(vita_prof_on));
        break;
    case IT_GPU_TL:
        snprintf(buf, n, "MODELS ON THE GPU  %s", !rd_vgl_gpu_tl_ok ? "     N/A" : !rd_gpu_tl ? "     OFF" :
                                                  rd_vgl_tl_mode == 2 ? "EXPANDED" : "      ON");
        break;
    case IT_STRESS:
        /* LEFT/RIGHT: the frames taken back each frame; X starts it (in a fight) or stops it */
        if (vita_gekko_stress_busy()) {
            snprintf(buf, n, "STRESS %d: %s", stress_back, vita_gekko_stress_status());
        } else if (vita_gekko_stress_status()[0] != 0) {
            snprintf(buf, n, "STRESS < %d > %s", stress_back, vita_gekko_stress_status());
        } else {
            snprintf(buf, n, "ROLLBACK STRESS  < %d >   X: START", stress_back);
        }
        break;
    case IT_SAVEPROF:
        /* X: on until X again; the blocks marked so far (written to saveprofile.txt every 10 s) */
        if (vita_state_profile_on()) {
            snprintf(buf, n, "SAVE PROFILE  ON (%u KB marked)   X: STOP", vita_state_profile_marked());
        } else {
            snprintf(buf, n, "SAVE PROFILE  OFF   X: START");
        }
        break;
    case IT_SAVELIST:
        /* LEFT/RIGHT: what the stress test's saves hold, from its next start */
        snprintf(buf, n, "ROLLBACK SAVE  < %s >", save_minimal ? "MINIMAL LIST" : "FULL");
        break;
    case IT_LOOPBACK:
        /* LEFT/RIGHT: the made-up network's ping; X starts the session (the game starts again), then cuts the link */
        if (vita_net_loopback_on()) {
            snprintf(buf, n, "LOOPBACK %s", vita_net_loopback_status());
        } else {
            snprintf(buf, n, "NET LOOPBACK  < %3d MS >   X: START", loop_pings[loop_pick]);
        }
        break;
    case IT_CLOSE:
        snprintf(buf, n, "CLOSE");
        break;
    }
}

/* the handheld's buttons as the menu wants them, read as the renderer's SELECT shortcuts are (Ext2: the shoulder
   buttons L1, and vita-agent-use's injected L the trigger) */
unsigned dbg_menu_raw(void) {
    static const struct { unsigned sce, bit; } map[] = {
        { SCE_CTRL_UP, DBG_UP }, { SCE_CTRL_DOWN, DBG_DOWN }, { SCE_CTRL_LEFT, DBG_LEFT }, { SCE_CTRL_RIGHT, DBG_RIGHT },
        { SCE_CTRL_CROSS, DBG_CROSS }, { SCE_CTRL_CIRCLE, DBG_CIRCLE }, { SCE_CTRL_L1, DBG_L },
        { SCE_CTRL_LTRIGGER, DBG_L }, { SCE_CTRL_SELECT, DBG_SELECT },
    };
    SceCtrlData pad;
    unsigned raw = 0, i;
    if (sceCtrlPeekBufferPositiveExt2(0, &pad, 1) < 0) {
        return 0;
    }
    for (i = 0; i < sizeof map / sizeof map[0]; i++) {
        if (pad.buttons & map[i].sce) {
            raw |= map[i].bit;
        }
    }
    return raw;
}

int dbg_menu_open(void) {
    return open;
}

/* the panel's lines (at most max, DBG_LINE_MAX bytes each), the picked one in *pick; the lines' version */
unsigned dbg_menu_text(char (*lines)[DBG_LINE_MAX], int max, int* n, int* pick) {
    int k = 0, i;
    if (k < max) snprintf(lines[k++], DBG_LINE_MAX, "DEBUG MENU      L+DOWN+SELECT");
    if (k < max) where(lines[k++], DBG_LINE_MAX);
    if (k < max) snprintf(lines[k++], DBG_LINE_MAX, "%s", note);
    for (i = 0; i < ITEMS && k < max; i++) {
        line_of(i, lines[k++], DBG_LINE_MAX);
    }
    *n = k;
    *pick = 3 + sel;
    return version;
}

static void act(int i, int dir) {
    int f = host_test_flags();
    note[0] = 0;
    switch (i) {
    case IT_LIFE:
        host_test_flags_set(f ^ 8);
        break;
    case IT_CPU1:
        host_test_flags_set(f ^ 1);
        break;
    case IT_GAUGE:
        host_test_flags_set(f ^ 2);
        break;
    case IT_STAGE:
        if (dir != 0) {
            port_dbg_stage += dir;      /* LEFT/RIGHT: the stage the next fight loads (a fight's own loads only:
                                           forcing one mid-fight crashed) */
            port_dbg_stage = port_dbg_stage < -1 ? 16 : port_dbg_stage > 16 ? -1 : port_dbg_stage;
        } else {
            port_dbg_request(1, 0);     /* X: to the character select, the next fight on that stage */
            open = 0;                   /* closed: the select's buttons are the game's again */
            snprintf(note, sizeof note, "TO THE SELECT (IN A GAME ONLY)");
        }
        break;
    case IT_BOSS:
        port_dbg_request(2, 0);
        snprintf(note, sizeof note, "THE NEXT ARCADE FIGHT IS ABYSS");
        break;
    case IT_STAFF:
        port_dbg_request(3, 0);
        snprintf(note, sizeof note, "STAFF ROLL (IN A GAME ONLY)");
        break;
    case IT_LOGO:
        port_dbg_request(4, 0);
        snprintf(note, sizeof note, "END LOGO (IN A GAME ONLY)");
        break;
    case IT_ATTRACT:
        port_dbg_request(5, 0);
        break;
    case IT_OVERLAY:
        rd_vgl_overlay_toggle();
        break;
    case IT_PROFILE:
        vita_prof_on = !vita_prof_on;   /* mvc2.log's "prof:" line every 2 s while on */
        snprintf(note, sizeof note, vita_prof_on ? "PROFILE IN MVC2.LOG, EVERY 2 S" : "");
        break;
    case IT_GPU_TL:
        if (rd_vgl_gpu_tl_ok) {
            /* ON, EXPANDED (their meshes made into plain triangles on the render thread: a test), OFF (every model
               turned and lit by the game's thread, as before) */
            if (!rd_gpu_tl) {
                rd_gpu_tl = 1, rd_vgl_tl_mode = 1;
            } else if (rd_vgl_tl_mode == 1) {
                rd_vgl_tl_mode = 2;
            } else {
                rd_gpu_tl = 0, rd_vgl_tl_mode = 1;
            }
        }
        break;
    case IT_STRESS:
        if (dir != 0) {
            if (!vita_gekko_stress_busy()) {
                stress_back += dir;
                stress_back = stress_back < 1 ? STRESS_MOST : stress_back > STRESS_MOST ? 1 : stress_back;
            }
        } else if (vita_gekko_stress_busy()) {
            vita_gekko_stress_stop();
        } else if (vita_state_profile_on()) {
            snprintf(note, sizeof note, "STOP THE SAVE PROFILE FIRST");
        } else {
            /* in a fight, alone: the game slower while it runs (N frames run again each frame) */
            vita_gekko_stress_start(stress_back);
            snprintf(note, sizeof note, "STRESS: IN A FIGHT, SEE MVC2.LOG");
        }
        break;
    case IT_SAVEPROF:
        if (dir == 0) {
            if (vita_state_profile_on()) {
                vita_state_profile(0);
                snprintf(note, sizeof note, "SAVE PROFILE: SAVED IN SAVEPROFILE.TXT");
            } else if (vita_net_active() || vita_gekko_stress_busy()) {
                snprintf(note, sizeof note, "NOT WITH A SESSION OR THE STRESS TEST ON");
            } else {
                vita_state_profile(1);
                open = 0;
            }
        }
        break;
    case IT_SAVELIST:
        if (dir != 0 && !vita_gekko_stress_busy()) {
            save_minimal = !save_minimal;
            vita_state_live_minimal(save_minimal);
        }
        break;
    case IT_LOOPBACK:
        if (dir != 0) {
            if (!vita_net_loopback_on()) {
                int k = (int)(sizeof loop_pings / sizeof loop_pings[0]);
                loop_pick = (loop_pick + dir + k) % k;
            }
        } else if (vita_net_loopback_on()) {
            vita_net_loopback_cut();
            snprintf(note, sizeof note, "LINK CUT: LOST IN ABOUT 5 S");
        } else if (vita_state_profile_on()) {
            snprintf(note, sizeof note, "STOP THE SAVE PROFILE FIRST");
        } else if (vita_net_loopback_start(loop_pings[loop_pick])) {
            open = 0;       /* the game starts again: its buttons are the game's */
        } else {
            snprintf(note, sizeof note, "NOT WHILE A SESSION IS ON");
        }
        break;
    case IT_CLOSE:
        open = 0;
        break;
    }
}

/* each poll of the buttons (DBG_* bits): 1 while the menu is open, the game's buttons then to be dropped */
int dbg_menu_poll(unsigned raw) {
    const unsigned combo = DBG_L | DBG_DOWN | DBG_SELECT;
    unsigned edge = raw & ~prev;
    if (!vita_debug) {
        return 0;
    }
    prev = raw;
    if ((raw & combo) == combo && (edge & combo)) {
        open = !open;
        sel = 0;    /* always from its first line: a test's presses land where they mean to */
        note[0] = 0;
        version++;
        return 1;
    }
    if (!open) {
        return 0;
    }
    if (edge & DBG_UP) {
        sel = (sel + ITEMS - 1) % ITEMS;
    }
    if (edge & DBG_DOWN) {
        sel = (sel + 1) % ITEMS;
    }
    if ((edge & (DBG_LEFT | DBG_RIGHT)) && (sel <= IT_STAGE || sel == IT_OVERLAY || sel == IT_STRESS || sel == IT_SAVELIST || sel == IT_LOOPBACK)) {    /* settings, not actions */
        act(sel, edge & DBG_LEFT ? -1 : 1);
    }
    if (edge & DBG_CROSS) {
        act(sel, 0);
    }
    if (edge & DBG_CIRCLE) {
        open = 0;
    }
    version++;
    return 1;
}
