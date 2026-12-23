/*
 * config_menu.c  The PS Vita's settings menu, before the game: env.txt's settings chosen on two screens drawn like
 * the later ports' option screens. GAME SETUP: ASPECT RATIO (and ORIGINAL's BORDERS beside it), DISPLAY FILTERS, SECRET FACTOR, RIGHT
 * ANALOG STICK, PRESET (the clocks), DEBUG OPTIONS. CONTROL TYPE: CONTROL_SCHEME's VITA, PS2 or GRIP over its picture (on a
 * PlayStation TV: PSTV or PS2, over the DualShock's), and "don't show this again".
 *
 * Shown at the start unless env.txt has CONFIG_MENU=OFF; with it, only while SELECT is held as the game starts. Its
 * pieces: the Dreamcast disc's option screen textures (DM0CTEX.BIN, by DM0CPOL.BIN's headers: the marble behind, the
 * pills), its 24-dot roman font (S24RM04.BIN) for the words, and the port's own pictures (app0:assets: the schemes'
 * pictures and the check box, ports/tools/vita_assets.py). The title's oval and the buttons' glyphs are drawn.
 *
 * The menu runs here, on the game's thread, before dc_init; the render thread draws it (rd_vgl_menu) from the
 * state below, which only this thread changes.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/touch.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/io/fcntl.h>

#include "naomi_host.h"
#include "mods_hooks.h"   /* the glitch mods' GLITCH_* */
#include "rd_vgl.h"
#include "vita_sys.h"

#include "pad_map.h"
#include "vita_file.h"

/* ---- the settings ---- */

enum { O_ASPECT, O_CRT, O_SECRET, O_STICK, O_PRESET, O_DEBUG, OPTIONS };
enum { SCHEME_VITA, SCHEME_PS2, SCHEME_GRIP, SCHEME_PSTV, SCHEMES };

static const char* const aspect_names[] = { "WIDE", "ORIGINAL", "FILL", "STRETCHED" };
#define ASPECT_KINDS 4
#define PILLARED(v) ((v) == 1 || (v) == 2)     /* ORIGINAL, FILL 4:3: the borders at the sides */
static const char* const scheme_names[] = { "VITA", "PS2", "GRIP", "PSTV" };
static const char* const preset_names[] = { "STOCK", "BALANCED", "PERFORMANCE" };
static const char* const border_names[] = { "NO BORDERS", "ARTWORK 1", "ARTWORK 2", "ARTWORK 3" };
static const char* const border_env[] = { "NONE", "ARTWORK1", "ARTWORK2", "ARTWORK3" };
#define BORDER_KINDS 4
static const char* const border_help[] = { "Black at the sides of the 4:3 picture.",
                                           "The first artwork at the sides of the 4:3 picture.",
                                           "The second artwork at the sides of the 4:3 picture.",
                                           "The third artwork at the sides of the 4:3 picture." };

static const struct {
    const char* label;
    int count;
    const char* values[RD_CRT_KINDS];
    const char* help[RD_CRT_KINDS];
} options[OPTIONS] = {
    { "ASPECT RATIO", ASPECT_KINDS, { "WIDE", "ORIGINAL", "FILL 4:3", "STRETCHED" },
      { "The picture fills the whole PS Vita screen; the stages are widened out to its sides.",
        "The arcade's 4:3 picture in the middle of the screen; the box beside it sets what fills its sides.",
        "The 4:3 picture widened a little, out to the artworks at its sides; the box beside it sets them.",
        "The 4:3 picture stretched across the whole screen." } },
    /* rd_vgl_crt_env's order. Only this console's picture: never a match two consoles need online or over AdHoc */
    { "DISPLAY FILTERS", RD_CRT_KINDS,
      { "OFF", "SCANLINES", "SCANLINES+", "GRID", "GRID+", "CURVED", "LIGHT SCANLINES", "RGB MASK", "INTERLACE" },
      { "The picture as the game draws it.",
        "A dark line on every other row of the screen, as on an arcade monitor.",
        "Thicker, darker lines closer together: a stronger arcade monitor look.",
        "Scanlines with faint columns between them, like a monitor's phosphor grid.",
        "A denser, darker grid on both rows and columns.",
        "Scanlines with the screen's edges darkened, like a curved picture tube.",
        "Faint scanlines that keep the picture bright.",
        "Red, green and blue columns with scanlines, like an aperture grille's.",
        "Every other pair of rows darkened, the two fields shown in turn." } },
    { "SECRET FACTOR", 2, { "LOCKED", "UNLOCKED" },
      { "The hidden characters and extras are won in play, as on the Dreamcast.",
        "Every hidden character, colour and extra is open from the start." } },
    { "RIGHT ANALOG STICK", 2, { "OFF", "ON" },
      { "The right stick does nothing, in every control type.",
        "The right stick does its control type's button combinations (see the next screen)." } },
    { "PRESET", 3, { "STOCK", "BALANCED", "PERFORMANCE" },
      { "CPU 333 MHz, GPU 166 MHz: the PS Vita's own clocks, the least heat and battery. The heaviest hyper combos "
        "may slow down.",
        "CPU 333 MHz, GPU 222 MHz: a steady 60 frames a second (a PS Vita's default).",
        "CPU 444 MHz, GPU 222 MHz: more heat and battery used (a PS TV's default)." } },
    { "DEBUG OPTIONS", 2, { "OFF", "ON" },
      { "Every testing tool off: the game as it is meant to be played.",
        "The log (mvc2.log), the pictures and the debug menu (L + DOWN + SELECT)." } },
};

static const char* const scheme_help[SCHEMES] = {
    "The PS Vita's own buttons: four attacks on the face buttons, the assists on L and R.",
    "As on the PlayStation 2: R and the rear panel's right tag your partners in, its left calls assist 2.",
    "For grips with rear buttons: the rear panel does the punch and kick pairs, the right stick tags partners in.",
    "For the DualShock: L1 and R1 call the assists, R2 does both punches, L2 both kicks.",
};
/* PS2's on a PlayStation TV (the DualShock's L2 and R2 for the rear panel) */
static const char* const scheme_help_ps2_tv =
    "As on the PlayStation 2: L1 and L2 call the assists, R1 and R2 tag your partners in.";

/* the schemes the console offers, in turn: a handheld's three, a PlayStation TV's two */
static int schemes(int* list) {
    if (vita_pstv()) {
        list[0] = SCHEME_PSTV, list[1] = SCHEME_PS2;
        return 2;
    }
    list[0] = SCHEME_VITA, list[1] = SCHEME_PS2, list[2] = SCHEME_GRIP;
    return 3;
}

/* the menu's state: changed on the game's thread, read by the render thread's drawing */
static volatile struct {
    int page;                   /* 0 GAME SETUP, 1 CONTROL TYPE */
    int row;                    /* page 0: an option or NEXT (OPTIONS); page 1: P1_* */
    int side;                   /* page 0's ASPECT RATIO row: its BORDERS box chosen (ORIGINAL only) */
    int value[OPTIONS];
    int borders;                /* ORIGINAL's sides: 0 black, 1 the artwork */
    int scheme, hide;
    unsigned frame;
    int fade;                   /* black over the menu, 255 to 0 as it opens and back as it closes */
} m;

enum { P1_TYPE, P1_HIDE, P1_BACK, P1_START, P1_ROWS };

static void from_env(void) {
    const char* v;
    int i;
    m.value[O_CRT] = 0;
    if ((v = getenv("CRT_FILTER")) != NULL) {
        for (i = 1; i < RD_CRT_KINDS; i++) {
            if (strcasecmp(v, rd_vgl_crt_env[i]) == 0) {
                m.value[O_CRT] = i;
            }
        }
    }
    m.value[O_ASPECT] = 0;
    if ((v = getenv("ASPECT_RATIO")) != NULL) {
        for (i = 0; i < ASPECT_KINDS; i++) {
            if (strcasecmp(v, aspect_names[i]) == 0) {
                m.value[O_ASPECT] = i;
            }
        }
    }
    v = getenv("SECRET_FACTOR");
    m.value[O_SECRET] = v != NULL ? strcasecmp(v, "UNLOCKED") == 0 : host_unlock;
    v = getenv("RIGHT_STICK");
    m.value[O_STICK] = v == NULL || strcasecmp(v, "OFF") != 0 || vita_pstv();   /* a PS TV's always on */
    m.value[O_PRESET] = vita_pstv() ? 2 : 1;    /* PERFORMANCE on a PS TV (no battery), else BALANCED */
    if ((v = getenv("PRESET")) != NULL) {
        for (i = 0; i < 3; i++) {
            if (strcasecmp(v, preset_names[i]) == 0) {
                m.value[O_PRESET] = i;
            }
        }
    }
    v = getenv("BORDERS");
    m.borders = 1;     /* ARTWORK1, also the "ARTWORK" of before */
    if (v != NULL) {
        m.borders = strcasecmp(v, "NONE") == 0 ? 0 : strcasecmp(v, "ARTWORK2") == 0 ? 2 : strcasecmp(v, "ARTWORK3") == 0 ? 3 : 1;
    }
    m.value[O_DEBUG] = vita_debug != 0;
    m.scheme = SCHEME_VITA;
    if ((v = getenv("CONTROL_SCHEME")) != NULL) {
        for (i = 0; i < SCHEMES; i++) {
            if (strcasecmp(v, scheme_names[i]) == 0) {
                m.scheme = i;
            }
        }
    }
    /* a scheme the console lacks: its own first (a PS TV has no rear panel or grip; a handheld no DualShock) */
    if (vita_pstv() && (m.scheme == SCHEME_VITA || m.scheme == SCHEME_GRIP)) {
        m.scheme = SCHEME_PSTV;
    } else if (!vita_pstv() && m.scheme == SCHEME_PSTV) {
        m.scheme = SCHEME_VITA;
    }
    v = getenv("CONFIG_MENU");
    m.hide = v != NULL && strcasecmp(v, "OFF") == 0;
}

/* env.txt rewritten: the settings' lines first (the menus' and the mapping's, pad_map.c: from the environment, as
   set), then the test runs' own lines (MVC2_...) as they were; any other line left out (the pieces of lines a write
   over a longer file left behind, before env.txt was written whole and then put in place) */
#define MANAGED 9
static const char* const managed[] = { "ASPECT_RATIO", "BORDERS", "CONTROL_SCHEME", "RIGHT_STICK",
                                       "SECRET_FACTOR", "PRESET", "DEBUG_OPTIONS", "CONFIG_MENU",
                                       "CRT_FILTER", "CONTROL_SCHEME2", "BUTTON_MAP", "BUTTON_MAP2", "MODS",
                                       "REMATCH", "GLITCH_GUILE", "GLITCH_GAMBIT", "GLITCH_JUGGERNAUT", "GLITCH_RUBY",
                                       "GLITCH_MODS" };   /* the last an older env.txt's: the three's from then */
#define WRITTEN ((int)(sizeof managed / sizeof managed[0]))

/* the other lines read once (only this writes the file), the new text written on the card writer's thread: the
   game's thread held 2.5 to 4.6 s for the read and the write on a slow card */
int vita_env_boot_line(int i, const char** name, const char** value);     /* vita_sys.c */

void vita_env_rewrite(void) {
    static char kept[32][160];
    static int nkept = -1;
    static char text[32 * 160 + WRITTEN * 48];
    int i;
    size_t used = 0;
    char told[480];
    if (nkept < 0) {
        /* the test runs' MVC2_ lines, as env.txt had them at the start (vita_sys.c): not read again from the card, on
           the game's thread (a slow card held it there as the page closed) */
        const char *name, *value;
        nkept = 0;
        for (i = 0; nkept < 32 && vita_env_boot_line(i, &name, &value); i++) {
            if (strncmp(name, "MVC2_", 5) == 0) {
                snprintf(kept[nkept++], sizeof kept[0], "%s=%s", name, value);
            }
        }
    }
    told[0] = 0;
    for (i = 0; i < WRITTEN; i++) {
        const char* v = getenv(managed[i]);
        if (v != NULL) {
            used += (size_t)snprintf(text + used, sizeof text - used, "%s=%s\n", managed[i], v);
            snprintf(told + strlen(told), sizeof told - strlen(told), " %s=%s", managed[i], v);
        }
    }
    for (i = 0; i < nkept && used < sizeof text; i++) {
        used += (size_t)snprintf(text + used, sizeof text - used, "%s\n", kept[i]);
    }
    if (used > sizeof text) {
        used = sizeof text;
    }
    vita_write_later(VITA_DATA_DIR "env.txt", text, used, 1);
    host_log("menu: env.txt to be written:%s", told);
}

static void to_env(void) {
    char vals[MANAGED][16];
    int i;
    snprintf(vals[0], sizeof vals[0], "%s", aspect_names[m.value[O_ASPECT]]);
    snprintf(vals[1], sizeof vals[1], "%s", border_env[m.borders]);
    snprintf(vals[2], sizeof vals[2], "%s", scheme_names[m.scheme]);
    snprintf(vals[3], sizeof vals[3], "%s", m.value[O_STICK] ? "ON" : "OFF");
    snprintf(vals[4], sizeof vals[4], "%s", m.value[O_SECRET] ? "UNLOCKED" : "LOCKED");
    snprintf(vals[5], sizeof vals[5], "%s", preset_names[m.value[O_PRESET]]);
    snprintf(vals[6], sizeof vals[6], "%s", m.value[O_DEBUG] ? "1" : "0");
    snprintf(vals[7], sizeof vals[7], "%s", m.hide ? "OFF" : "ON");
    snprintf(vals[8], sizeof vals[8], "%s", rd_vgl_crt_env[m.value[O_CRT]]);
    for (i = 0; i < MANAGED; i++) {
        setenv(managed[i], vals[i], 1);
    }
}

/* the controls after the menu: the mapping the scheme's again when CONTROL TYPE or RIGHT ANALOG STICK changed (a
   mapping made on BUTTON CONFIG kept otherwise); env.txt written with it all */
static void controls_after(int scheme_was, int stick_was) {
    pad_map_load();
    if (m.scheme != scheme_was || m.value[O_STICK] != stick_was) {
        pad_map_preset(0, m.scheme, m.value[O_STICK]);
        pad_map_apply();
    }
    pad_map_save();
}

/* ---- its pictures: read here, made into textures by the render thread at its first frame ---- */

typedef struct {
    uint8_t* px;                /* RGBA, rows top down; freed once a texture */
    int w, h;
    unsigned tex;
    const char* file;           /* or read from this file a strip at a time (VITA CONFIG.'s, the game's heap having no
                                   room for a whole picture): strip_feed */
    int read, put;              /* its rows read, and put in its texture */
} PIC;

/* VITA CONFIG. (OPTION's, option_glue.c): the menu over the running game; its sounds the game's */
static int ingame;
static void (*ingame_se)(unsigned char);

/* the pictures read from their files by a thread of their own, low, a strip at a time, put in their textures by the
   render thread: neither the render nor the menu's thread waits on the card (a whole picture read at once held the
   menu's first frame back about a second; read by the menu's thread, a strip took 40 ms while the disc's files were
   still being read into memory, and its frames slowed to 23 a second) */
enum { STRIP_ROWS = 32 };
static volatile int strip_stop, strip_alive;
static struct {
    uint8_t* px;
    volatile int full;          /* read, not yet put */
    int pic, y, n;
    SceUID fd;
    int fd_pic;
    uint64_t t0;
} strip = { NULL, 0, 0, 0, 0, -1, -1, 0 };

/* T_CTL0 + a scheme's picture: VITA, PS2, GRIP, PSTV, and PS2's on a PS TV (CTL_PS2_TV) */
enum { T_MARBLE, T_PILLS, T_FONT, T_ICONS, T_KC, T_TITLE, T_LOGO, T_PLATE, T_MSG, T_SFCAP, T_SFPLATE, T_SFGLOW, T_WORDS, T_CTL0, T_CTL1, T_CTL2, T_CTL3, T_CTL4, PICS };
enum { CTL_PS2_TV = 4 };
/* BUTTON CONFIG's handheld console's picture, kc_vita.rgba (kc_diagram) */
#define KC_ART_W 533
#define KC_ART_H 497
static PIC pics[PICS];

/* a file whole, in one read (stdio's fread of it was cut into 1 KB requests: the font took 20 s on a slow card) */
static uint8_t* read_whole(const char* path, size_t* n) {
    return vita_read_whole(path, n);
}

static uint32_t rd32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* a 16-bit texel: 0 ARGB 1555, 1 RGB 565, 2 ARGB 4444 */
static void texel(uint16_t v, int fmt, uint8_t* o) {
    if (fmt == 0) {
        o[0] = (uint8_t)((v >> 10 & 31) * 255 / 31), o[1] = (uint8_t)((v >> 5 & 31) * 255 / 31);
        o[2] = (uint8_t)((v & 31) * 255 / 31), o[3] = v & 0x8000 ? 255 : 0;
    } else if (fmt == 1) {
        o[0] = (uint8_t)((v >> 11 & 31) * 255 / 31), o[1] = (uint8_t)((v >> 5 & 63) * 255 / 63);
        o[2] = (uint8_t)((v & 31) * 255 / 31), o[3] = 255;
    } else {
        o[0] = (uint8_t)((v >> 8 & 15) * 17), o[1] = (uint8_t)((v >> 4 & 15) * 17), o[2] = (uint8_t)((v & 15) * 17);
        o[3] = (uint8_t)((v >> 12 & 15) * 17);
    }
}

/* ---- the disc's letters (DM0CTEX's word textures: the game's own menus' words) for the port's words in the game's
   menus and its own: BOLD, texture 6's (its pages' titles' words, white with a black edge; H from 12's HOMEPAGE),
   each letter cut from a word, its edge made again (the words' edges are shared by neighbours) 3 texels round (the
   titles' and pills' black) or 2 (GAME OPTION's names' light edge); THIN, texture 9's (GAME OPTION's values: FREE,
   TURBO, STEREO..., white, no edge), its K made of L's stem and X's right half (the disc has none). The textures
   are 256 square, 4444, twiddled, read from DM0CTEX.BIN (the game's copies in its memory are written over once
   made); the letters are cut into T_TITLE on a thread of their own, the port's font drawn until they are there ---- */

enum { LEFT, CENTRE, RIGHT };
enum { DF_BOLD, DF_THIN, DF_COND };
typedef struct {
    char c;                     /* 0: a part of the letter before, dx along */
    uint8_t tex;                /* DM0CTEX's 6, 9 or 12 */
    uint8_t s, e;               /* its white's columns (the texture upright) */
    float top, bottom;          /* its line's flat capitals' (E's, T's) top and bottom edges, to the texel's fraction
                                   (each line's are a fraction apart): drawn the font's cap rows tall, a round letter's
                                   overshoot kept */
    uint8_t y0, y1, dx;         /* its own rows (from its line's, a dot's, a dash's), its part's place along */
} DGLYPH;

static const DGLYPH bold_glyphs[] = {
    { 'A', 6, 122, 136, 3.87f, 20.20f, 2, 21, 0 }, { 'B', 6, 5, 16, 123.33f, 139.73f, 122, 140, 0 },
    { 'C', 6, 106, 119, 3.87f, 20.20f, 2, 21, 0 }, { 'D', 6, 152, 164, 3.87f, 20.20f, 2, 21, 0 },
    { 'E', 6, 22, 32, 3.87f, 20.20f, 2, 21, 0 }, { 'F', 6, 95, 106, 27.87f, 44.20f, 26, 45, 0 },
    { 'G', 6, 86, 99, 51.87f, 68.20f, 50, 69, 0 }, { 'H', 12, 129, 141, 167.33f, 183.73f, 166, 184, 0 },
    { 'I', 6, 218, 220, 3.87f, 20.20f, 2, 21, 0 }, { 'J', 6, 136, 145, 147.87f, 164.20f, 146, 165, 0 },
    { 'K', 6, 201, 214, 51.87f, 68.20f, 50, 69, 0 }, { 'L', 6, 50, 62, 147.87f, 164.20f, 146, 165, 0 },
    { 'M', 6, 4, 19, 3.87f, 20.20f, 2, 21, 0 }, { 'N', 6, 239, 252, 3.87f, 20.20f, 2, 21, 0 },
    { 'O', 6, 174, 188, 3.87f, 20.20f, 2, 21, 0 }, { 'P', 6, 191, 202, 3.87f, 20.20f, 2, 21, 0 },
    { 'R', 6, 68, 80, 3.87f, 20.20f, 2, 21, 0 }, { 'S', 6, 4, 15, 27.87f, 44.20f, 26, 45, 0 },
    { 'T', 6, 204, 216, 3.87f, 20.20f, 2, 21, 0 }, { 'U', 6, 147, 160, 147.87f, 164.20f, 146, 165, 0 },
    { 'V', 6, 114, 128, 51.87f, 68.20f, 50, 69, 0 }, { 'W', 6, 48, 66, 99.87f, 116.20f, 98, 117, 0 },
    { 'X', 6, 221, 235, 99.87f, 116.20f, 98, 117, 0 }, { 'Y', 6, 82, 96, 3.87f, 20.20f, 2, 21, 0 },
    { 'Z', 6, 121, 132, 123.33f, 139.73f, 122, 140, 0 }, { '0', 6, 7, 17, 195.87f, 212.20f, 194, 213, 0 },
    { '1', 6, 34, 39, 195.87f, 212.20f, 194, 213, 0 }, { '2', 6, 55, 66, 195.87f, 212.20f, 194, 213, 0 },
    { '3', 6, 79, 89, 195.87f, 212.20f, 194, 213, 0 }, { '4', 6, 102, 113, 195.87f, 212.20f, 194, 213, 0 },
    { '5', 6, 127, 137, 195.87f, 212.20f, 194, 213, 0 }, { '6', 6, 150, 161, 195.87f, 212.20f, 194, 213, 0 },
    { '7', 6, 174, 184, 195.87f, 212.20f, 194, 213, 0 }, { '8', 6, 198, 208, 195.87f, 212.20f, 194, 213, 0 },
    { '9', 6, 222, 232, 195.87f, 212.20f, 194, 213, 0 }, { '+', 6, 196, 211, 147.87f, 164.20f, 146, 165, 0 },
    { '-', 6, 220, 235, 147.87f, 164.20f, 155, 156, 0 }, { ':', 6, 247, 249, 99.87f, 116.20f, 102, 113, 0 },
    { '.', 7, 212, 214, 76.33f, 92.73f, 88, 94, 0 }, { '%', 6, 220, 235, 171.87f, 188.20f, 172, 188, 0 },
};
static const DGLYPH thin_glyphs[] = {
    { 'O', 9, 131, 143, 3.27f, 20.20f, 1, 21, 0 }, { 'F', 9, 145, 154, 3.27f, 20.20f, 1, 21, 0 },
    { 'N', 9, 191, 201, 3.27f, 20.20f, 1, 21, 0 }, { 'E', 9, 212, 221, 3.27f, 20.20f, 1, 21, 0 },
    { 'X', 9, 223, 234, 3.27f, 20.20f, 1, 21, 0 }, { 'I', 9, 237, 239, 3.27f, 20.20f, 1, 21, 0 },
    { 'T', 9, 241, 252, 3.27f, 20.20f, 1, 21, 0 }, { '0', 9, 17, 26, 3.27f, 20.20f, 1, 21, 0 },
    { '3', 9, 7, 15, 3.27f, 20.20f, 1, 21, 0 }, { '6', 9, 39, 47, 3.27f, 20.20f, 1, 21, 0 },
    { '9', 9, 71, 79, 3.27f, 20.20f, 1, 21, 0 }, { 'R', 9, 30, 39, 27.27f, 44.20f, 25, 45, 0 },
    { 'U', 9, 103, 113, 27.27f, 44.20f, 25, 45, 0 }, { 'B', 9, 127, 136, 27.27f, 44.20f, 25, 45, 0 },
    { '2', 9, 227, 236, 27.27f, 44.20f, 25, 45, 0 }, { 'M', 9, 5, 17, 51.27f, 68.20f, 49, 69, 0 },
    { 'A', 9, 46, 57, 51.27f, 68.20f, 49, 69, 0 }, { 'L', 9, 97, 106, 51.27f, 68.20f, 49, 69, 0 },
    { 'S', 9, 134, 143, 51.27f, 68.20f, 49, 69, 0 }, { '/', 9, 233, 240, 51.27f, 68.20f, 50, 69, 0 },
    { 'C', 9, 108, 119, 75.60f, 92.93f, 74, 94, 0 }, { 'H', 9, 172, 183, 75.60f, 92.93f, 74, 94, 0 },
    { 'D', 9, 228, 238, 99.60f, 116.93f, 97, 117, 0 }, { 'P', 9, 100, 110, 99.60f, 116.93f, 97, 117, 0 },
    { 'G', 9, 176, 188, 99.60f, 116.93f, 97, 117, 0 }, { '.', 9, 36, 38, 99.60f, 116.93f, 113, 117, 0 },
    { 'Y', 9, 97, 108, 147.33f, 164.20f, 145, 165, 0 }, { '1', 9, 135, 139, 147.33f, 164.20f, 145, 165, 0 },
    { 'K', 9, 97, 99, 51.27f, 68.20f, 49, 69, 0 }, { 0, 9, 228, 234, 3.27f, 20.20f, 1, 21, 2 },
};
#define BOLD_N ((int)(sizeof bold_glyphs / sizeof bold_glyphs[0]))
#define THIN_N ((int)(sizeof thin_glyphs / sizeof thin_glyphs[0]))
/* OPTION's BUTTON CONFIG.'s letters (DM0C's texture 7, narrower than texture 6's): VITA CONFIG.'s, so its CONFIG. is
   BUTTON CONFIG.'s own. '#' the word CONFIG whole (its letters as the disc spaces them), V from texture 12's VS-NET,
   I from CONTINUE, A and T from DATA, the dot from line 4's; their capitals 15 rows (texture 6's 16) */
static const DGLYPH cond_glyphs[] = {
    { 'V', 12, 5, 17, 167.87f, 183.20f, 165, 185, 0 },  { 'I', 7, 138, 140, 4.87f, 20.20f, 2, 22, 0 },
    { 'T', 7, 137, 150, 28.87f, 44.20f, 26, 46, 0 },    { 'A', 7, 121, 135, 28.87f, 44.20f, 26, 46, 0 },
    { '#', 7, 8, 86, 52.87f, 68.20f, 50, 70, 0 },      { '.', 7, 212, 214, 76.87f, 92.20f, 74, 94, 0 },
};
#define COND_N ((int)(sizeof cond_glyphs / sizeof cond_glyphs[0]))

static const struct {
    const DGLYPH* g;
    int n;
    int cap, pad;               /* its capitals' rows; the room round a letter in T_TITLE */
    float gap, space;           /* between two letters' whites, and a space's (in texels) */
    int y, layer_dy;            /* its letters' first row in T_TITLE; its layers' (BOLD: white, edge 3, edge 2) */
} dfonts[3] = { { bold_glyphs, BOLD_N, 16, 4, 1.5f, 5.0f, 0, 72 }, { thin_glyphs, THIN_N, 17, 2, 1.5f, 8.0f, 216, 0 },
                { cond_glyphs, COND_N, 15, 4, 1.5f, 5.0f, 48, 72 } };     /* COND in BOLD's free third row */
#define DF_W 512
#define DF_H 256
static uint16_t df_x[3][32 + BOLD_N], df_y[3][32 + BOLD_N], df_w[3][32 + BOLD_N];  /* each letter's cell */

/* a letter's white's width in texels (its parts' together) */
static int dglyph_width(const DGLYPH* g, int k, int n) {
    int w = g[k].e - g[k].s + 1, j;
    for (j = k + 1; j < n && g[j].c == 0; j++) {
        if (g[j].dx + g[j].e - g[j].s + 1 > w) {
            w = g[j].dx + g[j].e - g[j].s + 1;
        }
    }
    return w;
}

static int dglyph_find(int font, char c) {
    int k;
    for (k = 0; k < dfonts[font].n; k++) {
        if (dfonts[font].g[k].c == c && c != 0) {
            return k;
        }
    }
    return -1;
}

/* a texel of a twiddled 256 square 4444 texture, upright x, y */
static void dtexel(const uint8_t* tex, int x, int y, uint8_t* o) {
    uint32_t i = 0, ty = 255 - (uint32_t)y;
    int b;
    for (b = 0; b < 8; b++) {
        i |= (ty >> b & 1) << (2 * b) | ((uint32_t)x >> b & 1) << (2 * b + 1);
    }
    texel((uint16_t)(tex[i * 2] | tex[i * 2 + 1] << 8), 2, o);
}

/* a texel's cover (BOLD: its white, the edge's black none; THIN: its alpha); a column beside the letter's white only
   beside its own white and not a neighbour's (W's stub of NETWORK's T, N's of OPTION's O, L's of DISPLAY's P) */
static float dcover(const uint8_t* t, int x, int y, int s, int e, int bold) {
    uint8_t o[4];
    if (x < s || x > e) {
        float in, out;
        dtexel(t, x < s ? s : e, y, o);
        in = bold ? (o[3] > 128 ? (o[0] + o[1] + o[2]) / 765.0f : 0) : o[3] / 255.0f;
        dtexel(t, x < s ? x - 1 : x + 1, y, o);
        out = bold ? (o[3] > 128 ? (o[0] + o[1] + o[2]) / 765.0f : 0) : o[3] / 255.0f;
        if (in < 0.5f || out >= 0.3f) {
            return 0.0f;    /* not its own, or shared with a neighbour's white a column on (OPTION's O and N) */
        }
    }
    dtexel(t, x, y, o);
    return bold ? (o[3] > 128 ? (o[0] + o[1] + o[2]) / 765.0f : 0) : o[3] / 255.0f;
}

/* the fonts cut into px (DF_W by DF_H): 0 if the textures aren't the ones (BOLD's O, THIN's E without white) */
static int dfonts_cut(uint8_t* px, const uint8_t* const tex[16]) {
    int f, ok = 1;
    for (f = 0; f < 3; f++) {
        const DGLYPH* g = dfonts[f].g;
        int n = dfonts[f].n, pad = dfonts[f].pad, cap = dfonts[f].cap, ch = cap + 2 * pad, k, x = 0, y = dfonts[f].y;
        for (k = 0; k < n; k++) {
            enum { CW = 96, CH = 28 };     /* COND's CONFIG a letter */
            float cov[CH][CW];
            int w, j, cx, cy, whites = 0;
            if (g[k].c == 0) {
                continue;
            }
            w = dglyph_width(g, k, n) + 2 + 2 * pad;
            if (x + w > DF_W) {
                x = 0, y += ch;
            }
            df_x[f][k] = (uint16_t)x, df_y[f][k] = (uint16_t)y, df_w[f][k] = (uint16_t)w;
            memset(cov, 0, sizeof cov);
            /* its white (and its soft border) from each part, its rows to the font's capitals' (linear) */
            for (j = k; j < n && (j == k || g[j].c == 0); j++) {
                const DGLYPH* q = &g[j];
                const uint8_t* t = tex[q->tex];
                int y0 = q->y0, y1 = q->y1, sx;
                float per = (q->bottom - q->top) / (float)cap;
                int lo = j == k ? q->s - 1 : q->s, hi = (j + 1 < n && g[j + 1].c == 0) || j > k ? q->e : q->e + 1;
                for (cy = -1; cy <= cap; cy++) {
                    float sy = q->top + ((float)cy + 0.5f) * per - 0.5f;   /* the texel centre's row */
                    int ya = (int)floorf(sy), yb = ya + 1;
                    float fy = sy - (float)ya;
                    if (sy < (float)y0 || sy > (float)y1) {
                        continue;
                    }
                    for (sx = lo; sx <= hi; sx++) {
                        float va = 0, vb = 0, v;
                        int dxp = pad + 1 + q->dx + sx - q->s;
                        if (ya >= y0 && ya <= y1) {
                            va = dcover(t, sx, ya, q->s, q->e, f != DF_THIN);
                        }
                        if (yb >= y0 && yb <= y1) {
                            vb = dcover(t, sx, yb, q->s, q->e, f != DF_THIN);
                        }
                        v = va + (vb - va) * fy;
                        if (dxp >= 0 && dxp < CW && pad + cy >= 0 && pad + cy < CH && v > cov[pad + cy][dxp]) {
                            cov[pad + cy][dxp] = v;
                        }
                    }
                }
            }
            /* the white in its layer (white, alpha its cover); BOLD's two edges under it, made from it */
            for (cy = 0; cy < ch && cy < CH; cy++) {
                for (cx = 0; cx < w && cx < CW; cx++) {
                    uint8_t* o = px + ((size_t)(y + cy) * DF_W + x + cx) * 4;
                    int r;
                    o[0] = o[1] = o[2] = 255, o[3] = (uint8_t)(cov[cy][cx] * 255.0f + 0.5f);
                    whites += cov[cy][cx] > 0.8f;
                    if (f == DF_THIN) {
                        continue;
                    }
                    for (r = 3; r >= 2; r--) {
                        uint8_t* e = o + (size_t)dfonts[f].layer_dy * (r == 3 ? 1 : 2) * DF_W * 4;
                        int dx, dy, d2 = 1 << 20;
                        for (dy = -4; dy <= 4; dy++) {
                            for (dx = -4; dx <= 4; dx++) {
                                int yy = cy + dy, xx = cx + dx;
                                if (yy >= 0 && yy < CH && xx >= 0 && xx < CW && cov[yy][xx] >= 0.5f &&
                                    dx * dx + dy * dy < d2) {
                                    d2 = dx * dx + dy * dy;
                                }
                            }
                        }
                        /* the disc's edge (its words' in textures 6 and 7: black, whole, cut hard, nothing faint
                           round it): 2 texels round the white, a knight's move in for 3, straight only for 2 */
                        e[0] = e[1] = e[2] = 255;
                        e[3] = cov[cy][cx] > 0.05f || d2 <= (r == 3 ? 5 : 4) ? 255 : 0;
                    }
                }
            }
            if ((f == DF_BOLD && g[k].c == 'O' && whites < 40) || (f == DF_THIN && g[k].c == 'E' && whites < 25)) {
                ok = 0;
            }
            x += w;
        }
    }
    return ok;
}


/* ---- the disc's message letters (the game's "Save complete." and SECRET FACTOR's help: black, a white edge round
   them, the two drawn in the textures): DM0C's texture 10 (the home menu's descriptions) and DM0F's 5 (SECRET
   FACTOR's), each letter's core columns cut from a sentence (its line's baseline, its rows), copied as they are with
   2 columns round of its own edge, into T_MSG: its cell (base - 16 to base + 5), and under it its black alone (to be
   drawn over its neighbours' edges, as the disc's sentences are: the edges never over a letter). The disc has no
   message B G H J Q U X nor digits but 2: those drawn in the port's font ---- */
typedef struct {
    char c;
    uint8_t src;                /* 0 DM0C's texture 10, 1 DM0C's 15, 2 DM0F's 5 (512, VQ) */
    uint16_t s, e, base, y0, y1;    /* its core's columns, its baseline's row, its line's rows (upright) */
} MGLYPH;
static const MGLYPH msg_glyphs[] = {
    { '!', 2, 294, 295, 339, 326, 341 }, { '"', 2, 72, 75, 202, 188, 204 }, { '\'', 2, 216, 218, 247, 233, 249 },
    { '(', 2, 249, 253, 109, 95, 111 }, { ')', 2, 357, 360, 109, 95, 111 }, { ',', 2, 274, 275, 178, 164, 180 },
    { '-', 2, 377, 380, 362, 350, 364 }, { '.', 2, 216, 217, 40, 28, 42 }, { '/', 2, 161, 168, 109, 95, 111 },
    { '2', 0, 170, 178, 61, 48, 62 }, { ':', 2, 493, 494, 63, 51, 65 }, { '?', 2, 436, 444, 86, 72, 86 },
    { 'A', 2, 193, 204, 86, 72, 86 }, { 'C', 2, 283, 293, 63, 51, 65 }, { 'D', 0, 7, 16, 208, 196, 210 },
    { 'E', 2, 8, 16, 63, 51, 65 }, { 'F', 2, 69, 77, 155, 143, 157 }, { 'I', 2, 356, 357, 132, 120, 134 },
    { 'K', 2, 437, 446, 316, 304, 316 }, { 'L', 2, 151, 159, 109, 95, 111 }, { 'M', 2, 259, 270, 63, 51, 65 },
    { 'N', 2, 488, 498, 86, 72, 86 }, { 'O', 2, 344, 355, 86, 72, 86 }, { 'P', 2, 443, 451, 271, 259, 273 },
    { 'R', 2, 9, 17, 86, 72, 86 }, { 'S', 2, 228, 236, 40, 28, 42 }, { 'T', 2, 8, 18, 17, 5, 19 },
    { 'V', 2, 247, 257, 63, 51, 65 }, { 'W', 2, 208, 222, 316, 304, 316 }, { 'Y', 2, 452, 462, 86, 72, 86 },
    { 'Z', 2, 261, 269, 109, 95, 111 }, { 'a', 2, 238, 246, 17, 5, 19 }, { 'b', 2, 272, 280, 17, 5, 19 },
    { 'c', 2, 228, 235, 17, 5, 19 }, { 'd', 2, 417, 425, 63, 51, 65 }, { 'e', 2, 327, 334, 17, 5, 19 },
    { 'f', 2, 92, 97, 40, 28, 42 }, { 'g', 2, 66, 74, 40, 28, 42 }, { 'h', 2, 20, 27, 17, 5, 19 },
    { 'i', 2, 29, 30, 17, 5, 19 }, { 'j', 0, 30, 33, 145, 133, 147 }, { 'k', 2, 40, 47, 385, 373, 387 },
    { 'l', 2, 370, 371, 40, 28, 42 }, { 'm', 2, 391, 403, 132, 120, 134 }, { 'n', 2, 248, 255, 17, 5, 19 },
    { 'o', 2, 204, 211, 17, 5, 19 }, { 'p', 2, 122, 130, 17, 5, 19 }, { 'q', 2, 190, 200, 385, 373, 387 },
    { 'r', 2, 386, 391, 17, 5, 19 }, { 's', 2, 32, 38, 17, 5, 19 }, { 't', 2, 64, 69, 17, 5, 19 },
    { 'u', 2, 213, 221, 17, 5, 19 }, { 'v', 2, 409, 417, 40, 28, 42 }, { 'w', 2, 337, 349, 17, 5, 19 },
    { 'x', 2, 18, 26, 40, 28, 42 }, { 'y', 2, 194, 202, 17, 5, 19 }, { 'z', 0, 134, 140, 82, 70, 84 },
};
#define MSG_N ((int)(sizeof msg_glyphs / sizeof msg_glyphs[0]))
#define MSG_W 512
#define MSG_H 128
#define MSG_CELL 22             /* base - 16 to base + 5 */
#define MSG_CORES 64            /* the cores' layer's rows from the cells' */
#define MSG_GAP 2.0f            /* the texels from a letter's core to the next's (the disc's sentences') */
#define MSG_SPACE 6.0f
static uint16_t msg_x[MSG_N], msg_y[MSG_N];

/* a texel of a message texture, upright x, y: DM0F's 5 a VQ one (its 256 codes of 2 by 2 texels, then a code a 2
   by 2, twiddled), the rest twiddled 256 squares */
static void msg_texel(const uint8_t* t, int src, int x, int y, uint8_t* o) {
    if (src < 2) {
        dtexel(t, x, y, o);
    } else {
        uint32_t ty = 511 - (uint32_t)y, i = 0, k;
        int b;
        for (b = 0; b < 8; b++) {
            i |= (ty >> 1 >> b & 1) << (2 * b) | ((uint32_t)x >> 1 >> b & 1) << (2 * b + 1);
        }
        k = (uint32_t)t[2048 + i] * 8 + ((uint32_t)x & 1) * 4 + (ty & 1) * 2;
        texel((uint16_t)(t[k] | t[k + 1] << 8), 2, o);
    }
}

static int msg_dark(const uint8_t* t, int src, int x, int y) {
    uint8_t o[4];
    msg_texel(t, src, x, y, o);
    return o[3] > 140 && o[0] < 90 && o[1] < 90 && o[2] < 90;
}

/* the letters cut into px (MSG_W by MSG_H): 0 if the textures aren't the ones (S's core missing) */
static int msg_cut(uint8_t* px, const uint8_t* const src[3]) {
    int k, x = 0, y = 0, ok = 0;
    for (k = 0; k < MSG_N; k++) {
        const MGLYPH* g = &msg_glyphs[k];
        const uint8_t* t = src[g->src];
        int w = g->e - g->s + 5, size = g->src == 2 ? 512 : 256, cx, cy, top, bot;
        if (t == NULL) {
            continue;
        }
        if (x + w > MSG_W) {
            x = 0, y += MSG_CELL + 1;   /* a texel apart: none of a neighbour's filtered in */
        }
        if (y + MSG_CELL > MSG_CORES) {
            break;
        }
        msg_x[k] = (uint16_t)x, msg_y[k] = (uint16_t)y;
        top = g->base - 16 > g->y0 - 3 ? g->base - 16 : g->y0 - 3;
        bot = g->base + 5 < g->y1 + 3 ? g->base + 5 : g->y1 + 3;
        for (cy = top; cy <= bot; cy++) {
            for (cx = g->s - 2; cx <= g->e + 2; cx++) {
                uint8_t o[4], *d = px + ((size_t)(y + cy - (g->base - 16)) * MSG_W + x + cx - g->s + 2) * 4;
                int dark, near = 9, far = 9, xx, yy;
                if (cx < 0 || cy < 0 || cx >= size || cy >= size) {
                    continue;
                }
                msg_texel(t, g->src, cx, cy, o);
                dark = o[3] > 140 && o[0] < 90 && o[1] < 90 && o[2] < 90;
                if (dark && cx >= g->s && cx <= g->e) {
                    /* its own black: the cell's, and the core's layer (white, its cover the darkness, for its colour
                       from the vertices) */
                    uint8_t* e = d + (size_t)MSG_CORES * MSG_W * 4;
                    memcpy(d, o, 4);
                    e[0] = e[1] = e[2] = 255;
                    e[3] = (uint8_t)(o[3] * (255 - (o[0] + o[1] + o[2]) / 3) / 255);
                    ok += g->c == 'S';
                    continue;
                }
                /* the rest its edge: within 2 texels of its own black (the neighbours' bits in the sentence, the
                   lines' above and under, left out); a neighbour's black or its blend there (the sentence's letters
                   touching) the edge's white, as the disc's edge is, so the edge has no holes */
                for (yy = cy - 2; yy <= cy + 2; yy++) {
                    for (xx = cx - 2; xx <= cx + 2; xx++) {
                        int k = abs(xx - cx) > abs(yy - cy) ? abs(xx - cx) : abs(yy - cy);
                        if (xx < 0 || yy < 0 || xx >= size || yy >= size || yy < top || yy > bot ||
                            !msg_dark(t, g->src, xx, yy)) {
                            continue;
                        }
                        if (xx >= g->s && xx <= g->e) {
                            near = k < near ? k : near;
                        } else {
                            far = k < far ? k : far;
                        }
                    }
                }
                if (near > 2) {
                    continue;
                }
                if (dark || ((o[0] + o[1] + o[2]) / 3 < 230 && far < near)) {
                    o[0] = o[1] = o[2] = o[3] = 255;
                }
                if (o[3] != 0) {
                    memcpy(d, o, 4);
                }
            }
        }
        x += w + 1;
    }
    return ok > 10;
}

/* ---- the BOLD letters made for the small sizes (capitals 10 to 16 dots): T_TITLE's 16 shrunk by a dot's share
   of each texel (its area), each letter's white made a whole number of dots wide, its edges then made on the dots
   themselves as T_TITLE's are on its texels; drawn a texel a dot on whole dots, nothing filtered: every stroke and
   edge as even as the disc's letters (bilinear's shrinking of the 16 made strokes of uneven width, edges lost
   between letters: NETCODE's E and T) ---- */
#define DV_MIN 10
#define DV_MAX 16
#define DV_P 4                  /* a cell's dots round the letter's white */
#define DV_W 1024
#define DV_H 512
#define DV_LH 170               /* a layer's rows: the white, then the edge 3's, the edge 2's */
static uint16_t dv_x[DV_MAX - DV_MIN + 1][BOLD_N], dv_y[DV_MAX - DV_MIN + 1][BOLD_N];
static uint8_t dv_w[DV_MAX - DV_MIN + 1][BOLD_N];

/* a dot's share of each texel along one way: the dot from a to b (texels), its texels i0.. and their weights */
static int dv_span(float a, float b, int limit, int* i0, float* wt) {
    int i = (int)floorf(a), n = 0;
    float len = b - a;
    *i0 = i;
    for (; (float)i < b && n < 4; i++, n++) {
        float lo = a > (float)i ? a : (float)i, hi = b < (float)(i + 1) ? b : (float)(i + 1);
        wt[n] = i >= 0 && i < limit && hi > lo ? (hi - lo) / len : 0.0f;
    }
    return n;
}

static void words_cut(const uint8_t* px, uint8_t* out) {
    const DGLYPH* g = dfonts[DF_BOLD].g;
    const int pad = dfonts[DF_BOLD].pad, n = dfonts[DF_BOLD].n;
    int c, y = 0;
    for (c = DV_MIN; c <= DV_MAX; c++) {
        const float s = (float)c / (float)dfonts[DF_BOLD].cap;
        const int rh = c + 2 * DV_P;
        int k, x = 0;
        for (k = 0; k < n; k++) {
            enum { VW = 48, VH = 2 * DV_P + DV_MAX };
            float cov[VH][VW];
            int width, wt, cw, X, Y;
            float hs;
            if (g[k].c == 0) {
                continue;
            }
            width = dglyph_width(g, k, n);
            wt = (int)floorf((float)width * s + 0.5f);
            wt = wt < 1 ? 1 : wt;
            hs = (float)wt / (float)width;
            cw = wt + 2 * DV_P;
            if (cw > VW) {
                continue;
            }
            if (x + cw > DV_W) {
                x = 0, y += rh + 1;
            }
            if (y + rh > DV_LH) {
                return;
            }
            dv_x[c - DV_MIN][k] = (uint16_t)x, dv_y[c - DV_MIN][k] = (uint16_t)y, dv_w[c - DV_MIN][k] = (uint8_t)cw;
            /* the dot X, Y: T_TITLE's white from pad + 1 + (X - P - px) / hs across, pad + (Y - P - py) / s down
               (across first, each texel row's, then down); the phase px, py (a dot's fraction) the one making its
               strokes sharpest: px any letter's (each is placed on its own), py only the marks off the capitals' rows
               (a dash's two half grey rows made one white) */
            {
                static const float phases[5] = { 0.0f, -0.25f, 0.25f, -0.5f, 0.5f };
                const int ch = dfonts[DF_BOLD].cap + 2 * pad, sw = df_w[DF_BOLD][k];
                const int marks = g[k].c == '-' || g[k].c == '+' || g[k].c == ':' || g[k].c == '.';
                float across[2 * DV_P + DV_MAX + 4][VW], wt[4], best = -1.0f;
                int r, i0, m, j, a, b;
                for (a = 0; a < (marks ? 5 : 3); a++) {
                    for (X = 0; X < cw; X++) {
                        float x0 = (float)(X - DV_P) - phases[a];
                        m = dv_span((float)(pad + 1) + x0 / hs, (float)(pad + 1) + (x0 + 1.0f) / hs, sw, &i0, wt);
                        for (r = 0; r < ch && r < (int)(sizeof across / sizeof across[0]); r++) {
                            const uint8_t* row = px + ((size_t)(df_y[DF_BOLD][k] + r) * DF_W + df_x[DF_BOLD][k]) * 4 + 3;
                            float sum = 0.0f;
                            for (j = 0; j < m; j++) {
                                sum += wt[j] != 0.0f ? wt[j] * row[(i0 + j) * 4] : 0.0f;
                            }
                            across[r][X] = sum / 255.0f;
                        }
                    }
                    for (b = 0; b < (marks ? 5 : 1); b++) {
                        float tcov[VH][VW], score = 0.0f;
                        for (Y = 0; Y < rh; Y++) {
                            float y0 = (float)(Y - DV_P) - phases[b];
                            m = dv_span((float)pad + y0 / s, (float)pad + (y0 + 1.0f) / s, ch, &i0, wt);
                            for (X = 0; X < cw; X++) {
                                float sum = 0.0f;
                                for (j = 0; j < m; j++) {
                                    sum += wt[j] != 0.0f ? wt[j] * across[i0 + j][X] : 0.0f;
                                }
                                tcov[Y][X] = sum;
                                score += sum * sum;
                            }
                        }
                        if (score > best + 1e-3f) {     /* the first (no phase) kept when as sharp */
                            best = score;
                            memcpy(cov, tcov, sizeof cov);
                        }
                    }
                }
            }
            for (Y = 0; Y < rh; Y++) {
                for (X = 0; X < cw; X++) {
                    uint8_t* o = out + ((size_t)(y + Y) * DV_W + x + X) * 4;
                    int r, dx, dy, d2 = 1 << 20;
                    o[0] = o[1] = o[2] = 255, o[3] = (uint8_t)(fminf(cov[Y][X], 1.0f) * 255.0f + 0.5f);
                    if (cov[Y][X] <= 0.05f) {
                        /* the nearest dot of white (its cover half or more): T_TITLE's edges' rule (dfonts_cut) */
                        for (dy = -2; dy <= 2; dy++) {     /* only d2 up to 5 matters: 2 dots each way */
                            for (dx = -2; dx <= 2; dx++) {
                                int yy = Y + dy, xx = X + dx;
                                if (dx * dx + dy * dy < d2 && yy >= 0 && yy < rh && xx >= 0 && xx < cw &&
                                    cov[yy][xx] >= 0.5f) {
                                    d2 = dx * dx + dy * dy;
                                }
                            }
                        }
                    }
                    for (r = 3; r >= 2; r--) {
                        uint8_t* e = o + (size_t)DV_LH * (r == 3 ? 1 : 2) * DV_W * 4;
                        e[0] = e[1] = e[2] = 255;
                        e[3] = cov[Y][X] > 0.05f || d2 <= (r == 3 ? 5 : 4) ? 255 : 0;     /* dfonts_cut's */
                    }
                }
            }
            x += cw + 1;
        }
        y += rh + 1;
    }
}

/* the textures read for them on a thread of their own, begun with the menus' font (or OPTION's menu): from the
   disc's cache in memory, or their 128 KB each from the card, the game never waiting on it */
#define DF_TEX_LEN (256 * 256 * 2)
static volatile int title_started;
static char menu_disc[1024];

#define MSG_F_AT 0x80800       /* DM0FTEX.BIN's texture 5: its codes, then a code a 2 by 2 */
#define MSG_F_LEN (2048 + 256 * 256)
static int title_main(SceSize args, void* argp) {
    static const uint32_t at[16] = { [6] = 0x4d800, [7] = 0x6d800, [9] = 0xad800, [10] = 0xcd800, [12] = 0xef800,
                                     [15] = 0x14f800 };
    uint32_t len = 0, flen = 0;
    const uint8_t* d = dc_gd_cached("DM0CTEX.BIN", &len);
    const uint8_t* f = dc_gd_cached("DM0FTEX.BIN", &flen);
    const uint8_t* tex[16] = { 0 };
    const uint8_t* msg[3];
    uint8_t *buf = NULL, *fbuf = NULL, *px = calloc(DF_W * DF_H, 4), *mpx = calloc(MSG_W * MSG_H, 4);
    uint64_t t0 = sceKernelGetProcessTimeWide();
    int i, got = 0;
    char path[1400];
    (void)args, (void)argp;
    if (d != NULL && len >= 0x14f800 + DF_TEX_LEN) {
        for (i = 0; i < 16; i++) {
            tex[i] = at[i] ? d + at[i] : NULL;
        }
        got = 1;
    } else if ((buf = malloc(6 * DF_TEX_LEN)) != NULL) {
        SceUID fd;
        dc_disc_path(path, sizeof path, menu_disc, "DM0CTEX.BIN", dc_disc_buckets(menu_disc));
        fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (fd >= 0) {
            int k = 0;
            got = 1;
            for (i = 0; i < 16; i++) {
                if (at[i] == 0) {
                    continue;
                }
                tex[i] = buf + k * DF_TEX_LEN;
                if (sceIoLseek(fd, at[i], SCE_SEEK_SET) != at[i] || sceIoRead(fd, buf + k * DF_TEX_LEN, DF_TEX_LEN) != DF_TEX_LEN) {
                    got = 0;
                }
                k++;
            }
            sceIoClose(fd);
        }
    }
    if (f != NULL && flen >= MSG_F_AT + MSG_F_LEN) {
        f += MSG_F_AT;
    } else if ((fbuf = malloc(MSG_F_LEN)) != NULL) {
        SceUID fd;
        dc_disc_path(path, sizeof path, menu_disc, "DM0FTEX.BIN", dc_disc_buckets(menu_disc));
        fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        f = NULL;
        if (fd >= 0) {
            if (sceIoLseek(fd, MSG_F_AT, SCE_SEEK_SET) == MSG_F_AT && sceIoRead(fd, fbuf, MSG_F_LEN) == MSG_F_LEN) {
                f = fbuf;
            }
            sceIoClose(fd);
        }
    } else {
        f = NULL;
    }
    if (got && px != NULL && dfonts_cut(px, tex)) {
        uint8_t* wpx;
        pics[T_TITLE].w = DF_W, pics[T_TITLE].h = DF_H;
        __sync_synchronize();
        pics[T_TITLE].px = px;      /* drawn scaled until the small sizes' are made (kept: never freed) */
        wpx = calloc((size_t)DV_W * DV_H, 4);
        if (wpx != NULL) {
            uint64_t tw = sceKernelGetProcessTimeWide();
            words_cut(px, wpx);
            host_log("menu: the small sizes' letters made in %.1f ms", (sceKernelGetProcessTimeWide() - tw) / 1000.0);
            pics[T_WORDS].w = DV_W, pics[T_WORDS].h = DV_H;
            __sync_synchronize();
            pics[T_WORDS].px = wpx;
        }
        px = NULL;
    }
    msg[0] = got ? tex[10] : NULL, msg[1] = got ? tex[15] : NULL, msg[2] = f;
    if (got && f != NULL && mpx != NULL && msg_cut(mpx, msg)) {
        pics[T_MSG].w = MSG_W, pics[T_MSG].h = MSG_H;
        __sync_synchronize();
        pics[T_MSG].px = mpx;
        mpx = NULL;
    }
    free(px);
    free(mpx);
    free(buf);
    free(fbuf);
    host_log("menu: the disc's letters from %s in %.1f ms (%s; messages' %s)", d != NULL ? "memory" : "the card",
             (sceKernelGetProcessTimeWide() - t0) / 1000.0, pics[T_TITLE].px != NULL ? "made" : "none: the port's font",
             pics[T_MSG].px != NULL ? "made" : "none");
    return sceKernelExitDeleteThread(0);
}

static void title_load_start(void) {
    SceUID th;
    if (__sync_lock_test_and_set(&title_started, 1)) {
        return;
    }
    th = sceKernelCreateThread("menu_letters", title_main, 191, 64 * 1024, 0, 0, NULL);  /* words_cut's cells */
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("menu: no thread for the disc's letters (%08X)", th);
    }
}

static int quad_at(RD2D_VTX* v, int pic, float x0, float y0, float x1, float y1, float sx0, float sy0, float sx1,
                   float sy1, unsigned top, unsigned bottom);
static void draw2d(unsigned tex, const RD2D_VTX* v, int n);
static float rot_s;     /* turn()'s (below): a turn's sine, 0 unturned */
/* a space's texels when not the font's (the game's pills' words: BUTTON's N and CONFIG.'s C 16.5 apart) */
static float df_space;
static const float* df_kern;    /* when set: the texels between each two characters (a space's then df_space) */
#define PILL_SPACE 13.5f
#define MENU_SPACE 7.0f     /* the port's menus' pills (the rooms' menu): JOIN A ROOM's short A not adrift */

/* s's width in font's letters, its capitals cap dots tall; -1 when it has a letter the font hasn't (by the tables
   alone: the same before the letters are cut) */
static int words_cap(int font, float cap);
static float words_width(const char* s, int c);

static float disc_width(int font, const char* s, float cap) {
    float w = 0, sc = cap / (float)dfonts[font].cap;
    const char* p;
    if (words_cap(font, cap)) {
        return words_width(s, words_cap(font, cap));     /* the small sizes': what's drawn */
    }
    for (p = s; *p != 0; p++) {
        int k = *p == ' ' ? -2 : dglyph_find(font, *p);
        if (k == -1) {
            return -1.0f;
        }
        w += (k == -2 ? (df_space > 0.0f ? df_space : dfonts[font].space) : (float)dglyph_width(dfonts[font].g, k, dfonts[font].n)) +
             (p != s ? (df_kern != NULL ? df_kern[p - s - 1] : dfonts[font].gap) : 0.0f);
    }
    return w * sc;
}

/* the small sizes' gaps between two letters' whites (the disc's 1.5 texels, the game's 1.25 scale's nearly 2 dots:
   whole dots, up, so two letters' whites always have their edge between them) and spaces */
static float words_gap(int c) {
    return ceilf(dfonts[DF_BOLD].gap * (float)c / (float)dfonts[DF_BOLD].cap - 0.01f);
}

static float words_space(int c) {
    return floorf((df_space > 0.0f ? df_space : dfonts[DF_BOLD].space) * (float)c / (float)dfonts[DF_BOLD].cap + 0.5f);
}

/* the small sizes' in use for a cap: 0 when not (turned, not made yet, out of their range) */
static int words_cap(int font, float cap) {
    return font == DF_BOLD && rot_s == 0.0f && pics[T_WORDS].px != NULL && cap >= DV_MIN - 0.5f && cap < DV_MAX + 0.5f
               ? (int)floorf(cap + 0.5f)
               : 0;
}

/* s's width in the small size c; -1 with a letter the font hasn't */
static float words_width(const char* s, int c) {
    const int z = c - DV_MIN;
    float w = 0.0f;
    const char* p;
    for (p = s; *p != 0; p++) {
        int k = *p == ' ' ? -2 : dglyph_find(DF_BOLD, *p);
        if (k == -1) {
            return -1.0f;
        }
        w += (p != s ? words_gap(c) : 0.0f) + (k < 0 ? words_space(c) : (float)(dv_w[z][k] - 2 * DV_P));
    }
    return w;
}

/* s in BOLD's letters made for capitals c dots tall (words_cut), a texel a dot on whole dots: disc_text's for them */
static float words_text(const char* s, float x, float cy, int c, int align, unsigned top, unsigned bottom,
                        unsigned edge, int edge_r) {
    RD2D_VTX v[6 * 40];
    const int z = c - DV_MIN, rh = c + 2 * DV_P;
    const float gp = words_gap(c), sp = words_space(c);
    float w = words_width(s, c), pen, gy;
    const char* p;
    int pass;
    if (w <= 0.0f) {
        return 0.0f;
    }
    if (pics[T_WORDS].tex == 0) {
        pics[T_WORDS].tex = rd_vgl_2d_texture(pics[T_WORDS].px, pics[T_WORDS].w, pics[T_WORDS].h, 1);
    }
    x -= align == CENTRE ? w * 0.5f : align == RIGHT ? w : 0.0f;
    x = floorf(x + 0.5f);
    gy = floorf(cy - (float)c * 0.5f + 0.5f) - (float)DV_P;
    for (pass = edge_r ? 0 : 1; pass < 2; pass++) {
        int n = 0, dy = pass ? 0 : DV_LH * (edge_r == 3 ? 1 : 2);
        unsigned c0 = pass ? top : edge, c1 = pass ? bottom : edge;
        pen = x;
        for (p = s; *p != 0; p++) {
            int k = *p == ' ' ? -2 : dglyph_find(DF_BOLD, *p);
            if (p != s) {
                pen += gp;
            }
            if (k < 0) {
                pen += sp;
                continue;
            }
            if (dv_w[z][k] == 0) {
                continue;
            }
            n += quad_at(v + n, T_WORDS, pen - DV_P, gy, pen - DV_P + dv_w[z][k], gy + rh, dv_x[z][k],
                         (float)(dv_y[z][k] + dy), dv_x[z][k] + dv_w[z][k], (float)(dv_y[z][k] + dy + rh), c0, c1);
            pen += (float)(dv_w[z][k] - 2 * DV_P);
            if (n + 6 > (int)(sizeof v / sizeof v[0])) {
                draw2d(pics[T_WORDS].tex, v, n);
                n = 0;
            }
        }
        if (n > 0) {
            draw2d(pics[T_WORDS].tex, v, n);
        }
    }
    return w;
}

/* s in font's letters, its capitals cap dots tall and about cy, at x by align; its white top to bottom, BOLD's edge
   (edge_r 3 or 2 texels; 0 none) in edge; turned by turn(). Its width; 0 when it can't (not cut yet, a letter the
   font hasn't: the caller draws it in the port's font) */
static float disc_text(int font, const char* s, float x, float cy, float cap, int align, unsigned top, unsigned bottom,
                       unsigned edge, int edge_r) {
    RD2D_VTX v[6 * 40];
    float w = disc_width(font, s, cap), sc = cap / (float)dfonts[font].cap, pen;
    int pad = dfonts[font].pad, ch = dfonts[font].cap + 2 * pad, pass;
    const char* p;
    if (w <= 0.0f || pics[T_TITLE].px == NULL) {
        return 0.0f;
    }
    if (words_cap(font, cap)) {
        return words_text(s, x, cy, words_cap(font, cap), align, top, bottom, edge, edge_r);
    }
    if (pics[T_TITLE].tex == 0) {
        pics[T_TITLE].tex = rd_vgl_2d_texture(pics[T_TITLE].px, pics[T_TITLE].w, pics[T_TITLE].h, 1);
    }
    if (rot_s == 0.0f) {
        /* unturned, on whole dots: each letter's white as wide as it rounds to, the gaps all the same (rounded
           apiece, two letters' gaps came out a dot apart: VITA's T and A) */
        float gp = floorf(dfonts[font].gap * sc + 0.5f),
              sp = floorf((df_space > 0.0f ? df_space : dfonts[font].space) * sc + 0.5f);
        w = 0.0f;
        for (p = s; *p != 0; p++) {
            int k = *p == ' ' ? -2 : dglyph_find(font, *p);
            w += (p != s ? (df_kern != NULL ? floorf(df_kern[p - s - 1] * sc + 0.5f) : gp) : 0.0f) +
                 (k < 0 ? sp : floorf((float)dglyph_width(dfonts[font].g, k, dfonts[font].n) * sc + 0.5f));
        }
    }
    if (align == CENTRE) {
        x -= w * 0.5f;
    } else if (align == RIGHT) {
        x -= w;
    }
    if (rot_s == 0.0f) {
        x = floorf(x + 0.5f);
    }
    /* every edge first, then the whites: a letter's edge never over its neighbour's white, as in the disc's words */
    for (pass = font != DF_THIN && edge_r ? 0 : 1; pass < 2; pass++) {
        int n = 0, dy = pass ? 0 : dfonts[font].layer_dy * (edge_r == 3 ? 1 : 2);
        unsigned c0 = pass ? top : edge, c1 = pass ? bottom : edge;
        pen = x;
        for (p = s; *p != 0; p++) {
            int k = *p == ' ' ? -2 : dglyph_find(font, *p);
            float gx, gy;
            if (p != s) {
                float gap = df_kern != NULL ? df_kern[p - s - 1] : dfonts[font].gap;
                pen += rot_s == 0.0f ? floorf(gap * sc + 0.5f) : gap * sc;
            }
            if (k < 0) {
                float sp = df_space > 0.0f ? df_space : dfonts[font].space;
                pen += rot_s == 0.0f ? floorf(sp * sc + 0.5f) : sp * sc;
                continue;
            }
            gx = pen - (float)(pad + 1) * sc;
            gy = cy - (float)(dfonts[font].cap * 0.5f + pad) * sc;
            if (rot_s == 0.0f) {
                gy = floorf(gy + 0.5f);     /* on whole dots: every letter as sharp (pen is whole already) */
            }
            n += quad_at(v + n, T_TITLE, gx, gy, gx + (float)df_w[font][k] * sc, gy + (float)ch * sc,
                         df_x[font][k], (float)(df_y[font][k] + dy), df_x[font][k] + df_w[font][k],
                         (float)(df_y[font][k] + dy + ch), c0, c1);
            pen += rot_s == 0.0f ? floorf((float)dglyph_width(dfonts[font].g, k, dfonts[font].n) * sc + 0.5f)
                                 : (float)dglyph_width(dfonts[font].g, k, dfonts[font].n) * sc;
            if (n + 6 > (int)(sizeof v / sizeof v[0])) {
                draw2d(pics[T_TITLE].tex, v, n);
                n = 0;
            }
        }
        if (n > 0) {
            draw2d(pics[T_TITLE].tex, v, n);
        }
    }
    return w;
}

/* DM0CTEX.BIN's texture idx (a square twiddled one), by DM0CPOL.BIN's header for it; the file's rows run bottom up.
   key_black: its black made clear (for one drawn on black) */
static int dm_texture(const uint8_t* pol, size_t pn, const uint8_t* tex, size_t tn, int idx, int key_black, PIC* out) {
    uint32_t built, thd, type, addr, off;
    const uint8_t* e;
    int w, h, kind, fmt, x, y;
    if (pol == NULL || tex == NULL || pn < 32) {
        return 0;
    }
    built = rd32(pol) - 16;
    thd = rd32(pol + 8) - built;
    if (thd + (uint32_t)(idx + 1) * 16 > pn) {
        return 0;
    }
    e = pol + thd + idx * 16;
    w = (int16_t)(e[0] | e[1] << 8), h = (int16_t)(e[2] | e[3] << 8);
    type = rd32(e + 4), addr = rd32(e + 8);
    kind = type >> 8 & 255, fmt = type & 255;
    off = addr - 0x0cc00000u;
    if (w != h || w <= 0 || w > 1024 || (w & (w - 1)) != 0 || kind != 1 || fmt > 2 || off + (uint32_t)w * h * 2 > tn) {
        host_log("menu: DM0C texture %d not one read here (%dx%d, kind %d, format %d)", idx, w, h, kind, fmt);
        return 0;
    }
    out->px = malloc((size_t)w * h * 4);
    if (out->px == NULL) {
        return 0;
    }
    out->w = w, out->h = h;
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            uint32_t i = 0;
            int b;
            const uint8_t* s;
            uint8_t* o = out->px + ((size_t)(h - 1 - y) * w + x) * 4;
            for (b = 0; (1 << b) < w; b++) {
                i |= (uint32_t)(y >> b & 1) << (2 * b) | (uint32_t)(x >> b & 1) << (2 * b + 1);
            }
            s = tex + off + i * 2;
            texel((uint16_t)(s[0] | s[1] << 8), fmt, o);
            if (key_black && o[0] + o[1] + o[2] < 24) {
                o[3] = 0;
            }
        }
    }
    return 1;
}

/* a piece of a DMxxTEX.BIN's square twiddled texture: its columns x0 on, w wide, its rows y0 to y0 + h - 1 (the
   file's, bottom up), kept upright as dm_texture's (SECRET FACTOR's black capsule, DM0F's texture 7: the texture
   whole is 1 MB) */
static int dm_texture_part(const uint8_t* pol, size_t pn, const uint8_t* tex, size_t tn, int idx, int x0, int y0,
                           int w, int h, PIC* out) {
    uint32_t built, thd, type, addr, off;
    const uint8_t* e;
    int tw, th, kind, fmt, x, y;
    if (pol == NULL || tex == NULL || pn < 32) {
        return 0;
    }
    built = rd32(pol) - 16;
    thd = rd32(pol + 8) - built;
    if (thd + (uint32_t)(idx + 1) * 16 > pn) {
        return 0;
    }
    e = pol + thd + idx * 16;
    tw = (int16_t)(e[0] | e[1] << 8), th = (int16_t)(e[2] | e[3] << 8);
    type = rd32(e + 4), addr = rd32(e + 8);
    kind = type >> 8 & 255, fmt = type & 255;
    off = addr - 0x0cc00000u;
    if (tw != th || tw <= 0 || tw > 1024 || (tw & (tw - 1)) != 0 || kind != 1 || fmt > 2 ||
        off + (uint32_t)tw * th * 2 > tn || x0 + w > tw || y0 + h > th) {
        host_log("menu: texture %d not one read here (%dx%d, kind %d, format %d)", idx, tw, th, kind, fmt);
        return 0;
    }
    out->px = malloc((size_t)w * h * 4);
    if (out->px == NULL) {
        return 0;
    }
    out->w = w, out->h = h;
    for (y = y0; y < y0 + h; y++) {
        for (x = x0; x < x0 + w; x++) {
            uint32_t i = 0;
            int b;
            const uint8_t* s;
            for (b = 0; (1 << b) < tw; b++) {
                i |= (uint32_t)(y >> b & 1) << (2 * b) | (uint32_t)(x >> b & 1) << (2 * b + 1);
            }
            s = tex + off + i * 2;
            texel((uint16_t)(s[0] | s[1] << 8), fmt, out->px + ((size_t)(y0 + h - 1 - y) * w + x - x0) * 4);
        }
    }
    return 1;
}

/* the font: S24RM04.BIN's glyphs (24 rows of 6 bytes, four 2-bit shades a byte, after 16 bytes of their own, in
   JIS order) for ASCII 32 to 126, 10 to a row of 25-pixel cells, white with their shade as alpha; each one's inked
   columns kept for its width */
#define CELL 25
#define GLYPH 24
static uint8_t ink_x0[95], ink_x1[95];

static uint16_t ascii_jis(int c) {
    static const char punct[] = "!\"#$%&'()*+,-./:;<=>?@[\\]^_`{|}~";
    static const uint16_t punct_jis[] = { 0x212A, 0x2149, 0x2174, 0x2170, 0x2173, 0x2175, 0x2147, 0x214A, 0x214B,
                                          0x2176, 0x215C, 0x2124, 0x215D, 0x2125, 0x213F, 0x2127, 0x2128, 0x2163,
                                          0x2161, 0x2164, 0x2129, 0x2177, 0x214E, 0x2140, 0x214F, 0x2130, 0x2132,
                                          0x212E, 0x2150, 0x2143, 0x2151, 0x2141 };
    const char* p;
    if (c >= '0' && c <= '9') {
        return (uint16_t)(0x2330 + c - '0');
    }
    if (c >= 'A' && c <= 'Z') {
        return (uint16_t)(0x2341 + c - 'A');
    }
    if (c >= 'a' && c <= 'z') {
        return (uint16_t)(0x2361 + c - 'a');
    }
    p = strchr(punct, c);
    return p != NULL && c != 0 ? punct_jis[p - punct] : 0x2121;
}

static int font_make(const uint8_t* d, size_t n) {
    const int size = GLYPH * 6 + 16;
    int c;
    PIC* p = &pics[T_FONT];
    if (d == NULL) {
        return 0;
    }
    p->w = p->h = 256;
    p->px = calloc(256 * 256, 4);
    if (p->px == NULL) {
        return 0;
    }
    for (c = 32; c < 127; c++) {
        uint16_t jis = ascii_jis(c);
        size_t at = (size_t)(((jis >> 8) - 0x21) * 94 + (jis & 255) - 0x21) * size + 16;
        int cx = (c - 32) % 10 * CELL, cy = (c - 32) / 10 * CELL, x, y, lo = GLYPH, hi = 0;
        if (at + GLYPH * 6 > n) {
            continue;
        }
        for (y = 0; y < GLYPH; y++) {
            for (x = 0; x < GLYPH; x++) {
                int v = d[at + y * 6 + x / 4] >> (6 - 2 * (x & 3)) & 3;
                uint8_t* o = p->px + ((size_t)(cy + y) * 256 + cx + x) * 4;
                o[0] = o[1] = o[2] = 255;
                o[3] = (uint8_t)(v * 85);
                if (v != 0) {
                    lo = x < lo ? x : lo;
                    hi = x + 1 > hi ? x + 1 : hi;
                }
            }
        }
        ink_x0[c - 32] = (uint8_t)(lo < hi ? lo : 0);
        ink_x1[c - 32] = (uint8_t)(lo < hi ? hi : 0);
    }
    return 1;
}

static int asset_rgba(const char* name, int w, int h, PIC* p) {
    char path[96];
    size_t n = 0;
    snprintf(path, sizeof path, "app0:assets/%s.rgba", name);
    p->px = read_whole(path, &n);
    if (p->px != NULL && n != (size_t)w * h * 4) {
        free(p->px);
        p->px = NULL;
    }
    if (p->px == NULL) {
        host_log("menu: %s not read", path);
        return 0;
    }
    p->w = w, p->h = h;
    return 1;
}

/* a disc file: from the disc cache's memory when it has it (*own 0), else read from the card (*own 1: freed after) */
static const uint8_t* disc_file(const char* disc, int buckets, const char* name, size_t* n, int* own) {
    char path[1400];
    uint32_t len = 0;
    const uint8_t* d = dc_gd_cached(name, &len);
    if (d != NULL) {
        *n = len, *own = 0;
        return d;
    }
    dc_disc_path(path, sizeof path, disc, name, buckets);
    *own = 1;
    return read_whole(path, n);
}

/* the pictures; controls: the schemes' pictures too (6 MB: the settings menu's only). The rest (the marble, the
   pills, the font, the icons: under 1 MB) read once and kept, for the AdHoc rooms' menu to open at once */
static volatile int base_ready;

/* the font alone, once (the menus' load, or OPTION's VITA CONFIG. word before them: the preload waits for the disc's
   cache, 25 s after the start): the game's thread and the preload's by turns */
static volatile int font_lock, font_done;
static void font_load(const char* disc) {
    size_t fn = 0;
    int own_font;
    const uint8_t* font;
    if (font_done) {
        return;
    }
    while (__sync_lock_test_and_set(&font_lock, 1)) {
        sceKernelDelayThread(1000);
    }
    if (!font_done) {
        uint64_t t0 = sceKernelGetProcessTimeWide();
        font = disc_file(disc, dc_disc_buckets(disc), "S24RM04.BIN", &fn, &own_font);
        if (!font_make(font, fn)) {
            host_log("menu: the font not read");
        }
        if (own_font) free((void*)font);
        host_log("menu: the font from %s in %.1f ms", own_font ? "the card" : "memory",
                 (sceKernelGetProcessTimeWide() - t0) / 1000.0);
        __sync_synchronize();
        font_done = 1;
        title_load_start();     /* the disc's letters for the menus' words, cut meanwhile */
    }
    __sync_lock_release(&font_lock);
}



/* ---- DM0C's models drawn as the game's menus do (nl_obj.c's layout: groups of a polygon header, a texture number,
   face colours, strips or triangles of 32-byte vertices or 8-byte ones pointing back): OPTION MODE's headline (81 the
   band's light part and the ring under the oval, 82 its dark part, 127 the oval's steel rim, 128 its brushed middle
   at half, 83 the logo) and the "Save complete." window (317: its middle at half, its bevelled edge). Their
   triangles kept in the screen's units at pics_load; a group's colour its face's (the header's intensity 1, or the
   last one's), its alpha the face's when the header blends ---- */
typedef struct {
    float x, y, u, v;
} MVTX;
typedef struct {
    int16_t model, pic;         /* pic: T_PLATE (texture 16), T_LOGO (13), -1 none */
    float a, r, g, b;
    uint16_t first, n;
} MGROUP;
#define MODEL_VTX 1536
#define MODEL_GROUPS 20
static MVTX model_v[MODEL_VTX];
static MGROUP model_g[MODEL_GROUPS];
static int model_nv, model_ng;

static float rdf(const uint8_t* p) {
    float f;
    memcpy(&f, p, 4);
    return f;
}

/* SECRET FACTOR's pieces of DM0F's texture 7 (512 square: the whole is 1 MB) by the model using them: the capsule's
   (137) in T_SFCAP, the cursor's glow's strip (188) in T_SFGLOW; the lens's plate (3, 4) DM0F's texture 9 whole */
static const struct {
    int16_t model, pic, x0, y0, w, h;
} sf_parts[] = { { 137, T_SFCAP, 0, 80, 128, 32 }, { 188, T_SFGLOW, 256, 320, 128, 16 } };
#define DM0F_MODEL 1000         /* DM0F's models' numbers here: theirs and this */

/* the wanted models of one file (dm0f: DM0F's, their numbers DM0F_MODEL on), after those kept */
static void models_load(const uint8_t* pol, size_t pn, const int16_t* want, int wants, int dm0f) {
    uint32_t base;
    float last[4] = { 1, 1, 1, 1 };
    int i;
    if (pol == NULL || pn < 32) {
        return;
    }
    base = rd32(pol) - 16;
    for (i = 0; i < wants; i++) {
        uint32_t o, g;
        if (16 + 4 * (uint32_t)want[i] + 4 > pn) {
            return;
        }
        o = rd32(pol + 16 + 4 * want[i]) - base;
        for (g = o + 24; g + 80 <= pn && rd32(pol + g) != 0 && model_ng < MODEL_GROUPS;) {
            const uint8_t* h = pol + g;
            uint32_t pcw = rd32(h), tsp = rd32(h + 8), q = g + 80, end = q + rd32(h + 76);
            int tex = (int32_t)rd32(h + 32), k, pic, part;
            float face[4] = { 1, 1, 1, 1 };
            MGROUP* m = &model_g[model_ng];
            if (end > pn || end <= q) {
                return;
            }
            if ((pcw >> 4 & 3) == 2) {
                for (k = 0; k < 4; k++) {
                    face[k] = last[k] = rdf(h + 44 + k * 4);
                }
            } else if ((pcw >> 4 & 3) == 3) {
                memcpy(face, last, sizeof face);
            }
            pic = !(pcw & 8) || tex < 0 ? -1 : !dm0f ? (tex == 16 ? T_PLATE : tex == 13 ? T_LOGO : tex == 14 ? T_PILLS : -2) : tex == 9 ? T_SFPLATE : -2;
            part = -1;
            for (k = 0; dm0f && tex == 7 && k < (int)(sizeof sf_parts / sizeof sf_parts[0]); k++) {
                if (sf_parts[k].model == want[i]) {
                    part = k, pic = sf_parts[k].pic;
                }
            }
            m->model = (int16_t)(want[i] + (dm0f ? DM0F_MODEL : 0)), m->pic = (int16_t)pic, m->first = (uint16_t)model_nv;
            m->a = tsp >> 20 & 1 ? face[0] : 1.0f, m->r = face[1], m->g = face[2], m->b = face[3];
            while (q + 8 <= end) {
                uint32_t head = rd32(pol + q), n, j;
                uint32_t rec[96];
                if ((int32_t)head <= 0) {
                    break;
                }
                n = rd32(pol + q + 4) * (head & 8 ? 3 : 1);
                q += 8;
                if (n > 96) {
                    return;
                }
                for (j = 0; j < n; j++) {
                    if (q + 8 > end) {
                        return;
                    }
                    if (rd32(pol + q) & 1) {
                        rec[j] = q, q += 32;
                    } else {
                        rec[j] = q + 8 + (uint32_t)(int32_t)rd32(pol + q + 4), q += 8;
                    }
                    if (rec[j] + 32 > end || rec[j] < g + 80) {
                        return;
                    }
                }
                for (j = head & 8 ? 0 : 2; j < n; j += head & 8 ? 3 : 1) {
                    uint32_t t[3];
                    int c;
                    if (head & 8) {
                        if (j + 2 >= n) {
                            break;
                        }
                        t[0] = rec[j], t[1] = rec[j + 1], t[2] = rec[j + 2];
                    } else {
                        t[0] = j & 1 ? rec[j - 1] : rec[j - 2], t[1] = j & 1 ? rec[j - 2] : rec[j - 1], t[2] = rec[j];
                    }
                    if (model_nv + 3 > MODEL_VTX) {
                        return;
                    }
                    for (c = 0; c < 3; c++) {
                        const uint8_t* r = pol + t[c];
                        MVTX* d = &model_v[model_nv++];
                        d->x = rdf(r), d->y = rdf(r + 4), d->u = rdf(r + 24), d->v = rdf(r + 28);
                        if (part >= 0) {
                            /* to the piece's coordinates (mg_model's 1 - v its rows from its top) */
                            d->u = (d->u * 512.0f - sf_parts[part].x0) / sf_parts[part].w;
                            d->v = 1.0f - ((float)(sf_parts[part].y0 + sf_parts[part].h) - d->v * 512.0f) / sf_parts[part].h;
                        }
                    }
                }
            }
            m->n = (uint16_t)(model_nv - m->first);
            if (pic != -2 && m->n > 0) {
                model_ng++;
            } else {
                model_nv = m->first;
            }
            g = end;
        }
    }
    host_log("menu: %s's models: %d groups, %d vertices in all", dm0f ? "DM0F" : "DM0C", model_ng, model_nv);
}

static void pics_load(const char* disc, int controls) {
    size_t pn = 0, tn = 0;
    int buckets = dc_disc_buckets(disc), own_pol, own_tex;
    const uint8_t *pol, *tex;
    uint64_t t0 = sceKernelGetProcessTimeWide();
    if (base_ready) {
        goto schemes;
    }
    pol = disc_file(disc, buckets, "DM0CPOL.BIN", &pn, &own_pol);
    tex = disc_file(disc, buckets, "DM0CTEX.BIN", &tn, &own_tex);
    dm_texture(pol, pn, tex, tn, 5, 0, &pics[T_MARBLE]);
    dm_texture(pol, pn, tex, tn, 14, 0, &pics[T_PILLS]);
    dm_texture(pol, pn, tex, tn, 13, 0, &pics[T_LOGO]);     /* the MARVEL VS. CAPCOM 2 logo's (DM0C's model 83) */
    dm_texture(pol, pn, tex, tn, 16, 0, &pics[T_PLATE]);   /* the steel of the oval's rim and "Save complete." */
    {
        static const int16_t dm0c[] = { 81, 82, 83, 127, 128, 140, 141, 142, 317 }, dm0f[] = { 3, 4, 137, 188 };
        int k;
        size_t fpn = 0, ftn = 0;
        int own_fpol, own_ftex;
        const uint8_t* fpol = disc_file(disc, buckets, "DM0FPOL.BIN", &fpn, &own_fpol);
        const uint8_t* ftex = disc_file(disc, buckets, "DM0FTEX.BIN", &ftn, &own_ftex);
        model_nv = model_ng = 0;
        models_load(pol, pn, dm0c, 9, 0);
        for (k = 0; k < (int)(sizeof sf_parts / sizeof sf_parts[0]); k++) {
            dm_texture_part(fpol, fpn, ftex, ftn, 7, sf_parts[k].x0, sf_parts[k].y0, sf_parts[k].w, sf_parts[k].h,
                            &pics[sf_parts[k].pic]);
        }
        dm_texture(fpol, fpn, ftex, ftn, 9, 0, &pics[T_SFPLATE]);     /* the lens's plate: the headline's oval's */
        models_load(fpol, fpn, dm0f, 4, 1);
        if (own_fpol) free((void*)fpol);
        if (own_ftex) free((void*)ftex);
    }
    font_load(disc);
    host_log("menu: pictures from %s in %.0f ms", own_tex ? "the card" : "memory",
             (sceKernelGetProcessTimeWide() - t0) / 1000.0);
    if (own_pol) free((void*)pol);
    if (own_tex) free((void*)tex);
    if (pics[T_ICONS].px == NULL) {
        asset_rgba("menu_icons", 64, 32, &pics[T_ICONS]);
    }
    base_ready = 1;
schemes:
    if (!controls) {
    } else if (ingame) {
        static const char* const files[5] = { "app0:assets/ctl_vita.rgba", "app0:assets/ctl_ps2.rgba",
                                               "app0:assets/ctl_grip.rgba", "app0:assets/ctl_pstv.rgba",
                                               "app0:assets/ctl_ps2tv.rgba" };
        int i;
        for (i = 0; i < 5; i++) {
            if ((vita_pstv() != 0) == (i >= SCHEME_PSTV)) {     /* a handheld's three, a PS TV's two */
                pics[T_CTL0 + i].file = files[i];
                pics[T_CTL0 + i].w = 960, pics[T_CTL0 + i].h = 544;
            }
        }
    } else if (vita_pstv()) {
        asset_rgba("ctl_pstv", 960, 544, &pics[T_CTL0 + SCHEME_PSTV]);
        asset_rgba("ctl_ps2tv", 960, 544, &pics[T_CTL0 + CTL_PS2_TV]);
    } else {
        asset_rgba("ctl_vita", 960, 544, &pics[T_CTL0 + SCHEME_VITA]);
        asset_rgba("ctl_ps2", 960, 544, &pics[T_CTL0 + SCHEME_PS2]);
        asset_rgba("ctl_grip", 960, 544, &pics[T_CTL0 + SCHEME_GRIP]);
    }
}

/* the schemes' pictures freed (the rest kept); the textures, freed by the render thread, forgotten */
static void pics_free(void) {
    int i;
    for (i = 0; i < PICS; i++) {
        if (i >= T_CTL0) {
            free(pics[i].px);
            pics[i].px = NULL;
            pics[i].file = NULL;
            pics[i].read = pics[i].put = 0;
        }
        pics[i].tex = 0;
    }
}

/* ---- the drawing, on the render thread ---- */

#define RGBA(r, g, b, a) ((unsigned)(r) | (unsigned)(g) << 8 | (unsigned)(b) << 16 | (unsigned)(a) << 24)

static float rot_c = 1.0f, rot_s = 0.0f, rot_x, rot_y;     /* a turn about rot_x, rot_y for what follows */

static void turn(float degrees, float x, float y) {
    float r = degrees * 3.14159265f / 180.0f;
    rot_c = __builtin_cosf(r), rot_s = __builtin_sinf(r), rot_x = x, rot_y = y;
}

static void put_vtx(RD2D_VTX* v, float x, float y, float u, float t, unsigned c) {
    float dx = x - rot_x, dy = y - rot_y;
    v->x = rot_x + dx * rot_c - dy * rot_s;
    v->y = rot_y + dx * rot_s + dy * rot_c;
    v->u = u, v->v = t, v->rgba = c;
}

/* a quad into v (6 vertices): the texture's pixels sx0..sx1, sy0..sy1 of a w by h one on the screen's x0..x1,
   y0..y1, coloured top to bottom */
/* the 2D drawing batched: the triangles of one texture in a row sent in one draw (a menu's frame or the game's
   items each make hundreds: each its own draw cost frames), sent when the texture changes, the batch fills or the
   frame's drawing ends (draw2d_flush) */
static RD2D_VTX batch_v[1536];
static int batch_n;
static unsigned batch_tex;

static void draw2d_flush(void) {
    if (batch_n > 0) {
        rd_vgl_2d_draw(batch_tex, batch_v, batch_n);
    }
    batch_n = 0;
}

static void draw2d(unsigned tex, const RD2D_VTX* v, int n) {
    if (n <= 0) {
        return;
    }
    if (tex != batch_tex || batch_n + n > (int)(sizeof batch_v / sizeof batch_v[0])) {
        draw2d_flush();
        batch_tex = tex;
    }
    if (n > (int)(sizeof batch_v / sizeof batch_v[0])) {
        rd_vgl_2d_draw(tex, v, n);
        return;
    }
    memcpy(&batch_v[batch_n], v, sizeof v[0] * (size_t)n);
    batch_n += n;
}

static int quad_at(RD2D_VTX* v, int pic, float x0, float y0, float x1, float y1, float sx0, float sy0, float sx1,
                   float sy1, unsigned top, unsigned bottom) {
    float w = pic >= 0 ? (float)pics[pic].w : 1.0f, h = pic >= 0 ? (float)pics[pic].h : 1.0f;
    float u0 = sx0 / w, u1 = sx1 / w, t0 = sy0 / h, t1 = sy1 / h;
    put_vtx(&v[0], x0, y0, u0, t0, top);
    put_vtx(&v[1], x1, y0, u1, t0, top);
    put_vtx(&v[2], x0, y1, u0, t1, bottom);
    put_vtx(&v[3], x0, y1, u0, t1, bottom);
    put_vtx(&v[4], x1, y0, u1, t0, top);
    put_vtx(&v[5], x1, y1, u1, t1, bottom);
    return 6;
}

static unsigned tex_of(int pic) {
    return pic >= 0 ? pics[pic].tex : 0;
}

static void quad(int pic, float x0, float y0, float x1, float y1, float sx0, float sy0, float sx1, float sy1,
                 unsigned top, unsigned bottom) {
    RD2D_VTX v[6];
    if (pic >= 0 && pics[pic].tex == 0) {
        return;
    }
    draw2d(tex_of(pic), v, quad_at(v, pic, x0, y0, x1, y1, sx0, sy0, sx1, sy1, top, bottom));
}

static void fill(float x0, float y0, float x1, float y1, unsigned top, unsigned bottom) {
    quad(-1, x0, y0, x1, y1, 0, 0, 1, 1, top, bottom);
}

static void frame_rect(float x0, float y0, float x1, float y1, float t, unsigned c) {
    fill(x0, y0, x1, y0 + t, c, c);
    fill(x0, y1 - t, x1, y1, c, c);
    fill(x0, y0, x0 + t, y1, c, c);
    fill(x1 - t, y0, x1, y1, c, c);
}

static void tri(float x0, float y0, float x1, float y1, float x2, float y2, unsigned c) {
    RD2D_VTX v[3];
    put_vtx(&v[0], x0, y0, 0, 0, c);
    put_vtx(&v[1], x1, y1, 0, 0, c);
    put_vtx(&v[2], x2, y2, 0, 0, c);
    draw2d(0, v, 3);
}

/* a pill from the pills' texture (its rect sx, sy, sw, sh), its round ends kept round and its middle stretched */
typedef struct {
    float x, y, w, h;
} RECT;
static const RECT PILL_SLATE = { 102, 68, 94, 33 }, PILL_LIME = { 2, 187, 240, 29 }, GLOW_GREEN = { 9, 112, 102, 18 };
static const RECT ICON_BOX = { 0, 0, 30, 30 }, ICON_TICK = { 32, 0, 25, 22 };
/* GAME OPTION's own pieces (the same texture): a line's silver name pill, a value's black box in its magenta and
   steel frame (EXIT's too), the chosen value's blue mark */
static const RECT PILL_SILVER = { 8, 138, 120, 20 }, VALUE_BOX = { 2, 1, 192, 34 }, MARK_BLUE = { 9, 45, 102, 18 };
static const RECT PILL_NAVY = { 10, 164, 116, 16 };   /* SECRET FACTOR's values' capsules (LEVEL's 99) */

/* the chosen pill's blink, as the game's own menus' cursor (dm0c_option.c's): its green over the slate one fading
   out and back by a cosine, 9 degrees a frame (40 frames), from whole each time the cursor moves */
static unsigned draws, moved_at, cursor_key = ~0u;

static void cursor_at(unsigned key) {
    if (key != cursor_key) {
        cursor_key = key, moved_at = draws;
    }
}

static unsigned blink(void) {
    float a = 0.5f + 0.5f * __builtin_cosf((float)((draws - moved_at) % 40) * 9.0f * 3.14159265f / 180.0f);
    return RGBA(255, 255, 255, (unsigned)(a * 255.0f + 0.5f));
}

/* black over everything, alpha a (0 to 255): the fades */
static float menu_w = 960.0f;   /* the menu's width: 960, or ORIGINAL's 4:3 view's (mg_area_43) */

static void fade_over(int a) {
    if (a > 0) {
        fill(0, 0, menu_w, 544, RGBA(0, 0, 0, a > 255 ? 255 : a), RGBA(0, 0, 0, a > 255 ? 255 : a));
    }
}

static void pill(const RECT* r, float x0, float y0, float x1, float y1, unsigned c);

/* a row's pill: the slate one, with the blinking green over it when chosen */
static void choice_pill(int chosen, float x0, float y0, float x1, float y1) {
    pill(&PILL_SLATE, x0, y0, x1, y1, RGBA(255, 255, 255, 255));
    if (chosen) {
        pill(&PILL_LIME, x0, y0, x1, y1, blink());
    }
}

static void pill(const RECT* r, float x0, float y0, float x1, float y1, unsigned c) {
    float cap = r->h * 0.5f, dcap = (y1 - y0) * 0.5f;
    float sx0 = r->x + 0.5f, sy0 = r->y + 0.5f, sx1 = r->x + r->w - 0.5f, sy1 = r->y + r->h - 0.5f;
    RD2D_VTX v[18];
    int n = 0;
    if (pics[T_PILLS].tex == 0) {
        fill(x0, y0, x1, y1, c, c);
        return;
    }
    n += quad_at(v + n, T_PILLS, x0, y0, x0 + dcap, y1, sx0, sy0, r->x + cap, sy1, c, c);
    n += quad_at(v + n, T_PILLS, x0 + dcap, y0, x1 - dcap, y1, r->x + cap, sy0, r->x + r->w - cap, sy1, c, c);
    n += quad_at(v + n, T_PILLS, x1 - dcap, y0, x1, y1, r->x + r->w - cap, sy0, sx1, sy1, c, c);
    draw2d(pics[T_PILLS].tex, v, n);
}

static void icon(const RECT* r, float x, float y, float scale, unsigned c) {
    quad(T_ICONS, x, y, x + r->w * scale, y + r->h * scale, r->x, r->y, r->x + r->w, r->y + r->h, c, c);
}

/* the words */
static float text_width(const char* s, float scale) {
    float w = 0;
    for (; *s != 0; s++) {
        int c = (unsigned char)*s;
        if (c < 33 || c > 126 || ink_x1[c - 32] == 0) {
            w += 7.0f * scale;
        } else {
            w += (float)(ink_x1[c - 32] - ink_x0[c - 32] + 2) * scale;
        }
    }
    return w > 0 ? w - 2.0f * scale : 0;
}

/* one pass of s at x, y (its top), every glyph moved by dx, dy */
static void text_pass(const char* s, float x, float y, float scale, float dx, float dy, unsigned top, unsigned bottom) {
    static RD2D_VTX v[1536];
    int n = 0;
    for (; *s != 0 && n + 6 <= (int)(sizeof v / sizeof v[0]); s++) {
        int c = (unsigned char)*s;
        float cx, cy, w;
        if (c < 33 || c > 126 || ink_x1[c - 32] == 0) {
            x += 7.0f * scale;
            continue;
        }
        cx = (float)((c - 32) % 10 * CELL), cy = (float)((c - 32) / 10 * CELL);
        w = (float)(ink_x1[c - 32] - ink_x0[c - 32]);
        n += quad_at(v + n, T_FONT, x + dx, y + dy, x + dx + w * scale, y + dy + GLYPH * scale, cx + ink_x0[c - 32], cy,
                     cx + ink_x1[c - 32], cy + GLYPH, top, bottom);
        x += (w + 2.0f) * scale;
    }
    draw2d(pics[T_FONT].tex, v, n);
}


/* s with an outline of edge pixels round it (none for 0), filled top to bottom; bold doubles its strokes. Its top
   at y, its x by align */
static void text(const char* s, float x, float y, float scale, int align, unsigned top, unsigned bottom, unsigned edge,
                 float e, int bold) {
    static const float ring[8][2] = { { -1, -1 }, { 0, -1 }, { 1, -1 }, { -1, 0 }, { 1, 0 }, { -1, 1 }, { 0, 1 }, { 1, 1 } };
    int i;
    if (pics[T_FONT].tex == 0) {
        return;
    }
    if (align != LEFT) {
        x -= text_width(s, scale) * (align == CENTRE ? 0.5f : 1.0f);
    }
    if (e > 0) {
        for (i = 0; i < 8; i++) {
            text_pass(s, x, y, scale, ring[i][0] * e + (bold ? 0.5f : 0), ring[i][1] * e, edge, edge);
        }
    }
    text_pass(s, x, y, scale, 0, 0, top, bottom);
    if (bold) {
        text_pass(s, x, y, scale, 1.0f, 0, top, bottom);
    }
}

/* s in lines no wider than width, from y down; the lines' count. In bold (strokes doubled) for mg_text_wrapped: the
   game's message letters, black with a white edge, as thick as its */
static int wrap_bold;
static int text_wrapped(const char* s, float x, float y, float width, float scale, float step, unsigned c, unsigned edge,
                        float e) {
    char line[160];
    int lines = 0;
    while (*s != 0) {
        int n = 0, cut = 0;
        while (s[n] != 0 && n < (int)sizeof line - 1) {
            memcpy(line, s, (size_t)n + 1);
            line[n + 1] = 0;
            if (text_width(line, scale) > width) {
                break;
            }
            if (s[n] == ' ') {
                cut = n;
            }
            n++;
        }
        if (s[n] != 0 && cut > 0) {
            n = cut;
        }
        memcpy(line, s, (size_t)n);
        line[n] = 0;
        text(line, x, y + lines * step, scale, LEFT, c, c, edge, e, wrap_bold);
        lines++;
        s += n;
        while (*s == ' ') {
            s++;
        }
    }
    return lines;
}

/* a chosen value's yellow arrows: the left one's point at l, the right one's at r, their middle at cy */
static void arrows(float l, float r, float cy) {
    const unsigned yellow = RGBA(255, 220, 40, 255), dark = RGBA(30, 25, 60, 255);
    tri(r - 16, cy - 11, r + 3, cy, r - 16, cy + 11, dark);
    tri(r - 14, cy - 8, r, cy, r - 14, cy + 8, yellow);
    tri(l + 16, cy - 11, l - 3, cy, l + 16, cy + 11, dark);
    tri(l + 14, cy - 8, l, cy, l + 14, cy + 8, yellow);
}

/* an ellipse about cx, cy: its middle's colour out to its edge's */
static void ellipse(float cx, float cy, float rx, float ry, unsigned mid, unsigned edge) {
    enum { SIDES = 48 };
    RD2D_VTX v[SIDES * 3];
    int i;
    for (i = 0; i < SIDES; i++) {
        float a0 = i * 6.2831853f / SIDES, a1 = (i + 1) * 6.2831853f / SIDES;
        put_vtx(&v[i * 3], cx, cy, 0, 0, mid);
        put_vtx(&v[i * 3 + 1], cx + rx * __builtin_cosf(a0), cy + ry * __builtin_sinf(a0), 0, 0, edge);
        put_vtx(&v[i * 3 + 2], cx + rx * __builtin_cosf(a1), cy + ry * __builtin_sinf(a1), 0, 0, edge);
    }
    draw2d(0, v, SIDES * 3);
}

/* a button's glyph (START, SELECT): a dark rounded pill with its name, its left at x, its middle at cy; its width */
static float button_glyph(const char* name, float x, float cy) {
    float w = text_width(name, 0.5f) + 18;
    pill(&PILL_SLATE, x, cy - 11, x + w, cy + 11, RGBA(70, 70, 82, 255));
    text(name, x + w * 0.5f, cy - 6, 0.5f, CENTRE, RGBA(255, 255, 255, 255), RGBA(225, 225, 235, 255), 0, 0, 0);
    return w;
}

/* the face buttons' glyphs ("[X]", "[O]"): a dark disc with the cross or the circle; its width */
static float face_glyph(int circle, float x, float cy) {
    const float r = 11, cx = x + r;
    ellipse(cx, cy, r, r, RGBA(60, 60, 75, 255), RGBA(40, 40, 52, 255));
    if (circle) {
        ellipse(cx, cy, 6.5f, 6.5f, RGBA(255, 90, 110, 255), RGBA(255, 90, 110, 255));
        ellipse(cx, cy, 4.2f, 4.2f, RGBA(50, 50, 63, 255), RGBA(50, 50, 63, 255));
    } else {
        const unsigned c = RGBA(120, 170, 255, 255);
        turn(45, cx, cy);
        fill(cx - 7, cy - 1.3f, cx + 7, cy + 1.3f, c, c);
        fill(cx - 1.3f, cy - 7, cx + 1.3f, cy + 7, c, c);
        turn(0, 0, 0);
    }
    return 2 * r;
}

static int face_name(const char* part) {
    return strcmp(part, "[X]") == 0 ? 1 : strcmp(part, "[O]") == 0 ? 2 : 0;
}

/* a line of words and button glyphs: "[NAME]" a glyph; its left at x, its middle at cy */
static void hint(const char* const* parts, int n, float x, float cy) {
    const unsigned white = RGBA(255, 255, 255, 255), edge = RGBA(10, 10, 30, 255);
    int i;
    for (i = 0; i < n; i++) {
        if (face_name(parts[i])) {
            x += face_glyph(face_name(parts[i]) == 2, x, cy) + 6;
        } else if (parts[i][0] == '[') {
            char name[16];
            snprintf(name, sizeof name, "%.*s", (int)strlen(parts[i]) - 2, parts[i] + 1);
            x += button_glyph(name, x, cy) + 6;
        } else {
            text(parts[i], x, cy - 9, 0.72f, LEFT, white, white, edge, 1.5f, 0);
            x += text_width(parts[i], 0.72f) + 6;
        }
    }
}

static float hint_width(const char* const* parts, int n) {
    float w = 0;
    int i;
    for (i = 0; i < n; i++) {
        if (face_name(parts[i])) {
            w += 22 + 6;
        } else if (parts[i][0] == '[') {
            char name[16];
            snprintf(name, sizeof name, "%.*s", (int)strlen(parts[i]) - 2, parts[i] + 1);
            w += text_width(name, 0.5f) + 18 + 6;
        } else {
            w += text_width(parts[i], 0.72f) + 6;
        }
    }
    return w - 6;
}

static void background(void) {
    const unsigned top = RGBA(70, 95, 235, 255), bottom = RGBA(35, 48, 165, 255);
    if (pics[T_MARBLE].tex != 0) {
        quad(T_MARBLE, 0, 0, 960, 544, 0, 0, 960 * 256.0f / 400, 544 * 256.0f / 400, top, bottom);
    } else {
        fill(0, 0, 960, 544, top, bottom);
    }
    /* darker at the top and bottom, as the later ports' screens */
    fill(0, 0, 960, 90, RGBA(10, 15, 70, 150), RGBA(10, 15, 70, 0));
    fill(0, 420, 960, 544, RGBA(10, 15, 70, 0), RGBA(10, 15, 70, 170));
}

/* the title in a tilted white oval with a grey-blue rim, as the later ports' */
static void title_oval(const char* l1, const char* l2) {
    const float cx = 150, cy = 90;
    turn(-9.0f, cx, cy);
    ellipse(cx + 3, cy + 5, 132, 79, RGBA(0, 0, 40, 90), RGBA(0, 0, 40, 0));
    ellipse(cx, cy, 130, 77, RGBA(150, 158, 200, 255), RGBA(70, 80, 135, 255));
    ellipse(cx, cy, 125, 72, RGBA(190, 196, 225, 255), RGBA(175, 182, 215, 255));
    ellipse(cx, cy, 118, 66, RGBA(255, 255, 255, 255), RGBA(208, 212, 228, 255));
    /* each line in the oval's middle, smaller when wider than it there: the disc's letters (as OPTION's GAME OPTION,
       yellow on black, a texel 1.6 dots), else the port's font */
    {
        const float room = 200.0f, cap = 16.0f * 1.6f;
        float w1 = disc_width(DF_BOLD, l1, cap), w2 = disc_width(DF_BOLD, l2, cap);
        if (w1 > 0.0f && w2 > 0.0f && pics[T_TITLE].px != NULL) {
            const unsigned yellow = RGBA(255, 255, 0, 255), black = RGBA(0, 0, 0, 255);
            disc_text(DF_BOLD, l1, cx, cy - 17.0f, w1 > room ? cap * room / w1 : cap, CENTRE, yellow, yellow, black, 3);
            disc_text(DF_BOLD, l2, cx, cy + 17.0f, w2 > room ? cap * room / w2 : cap, CENTRE, yellow, yellow, black, 3);
            turn(0, 0, 0);
            return;
        }
    }
    {
        const float room = 200.0f;
        float s1 = text_width(l1, 1.55f) > room ? room / text_width(l1, 1.0f) : 1.55f;
        float s2 = text_width(l2, 1.55f) > room ? room / text_width(l2, 1.0f) : 1.55f;
        text(l1, cx, cy - 2 - GLYPH * s1, s1, CENTRE, RGBA(255, 252, 110, 255), RGBA(255, 196, 0, 255),
             RGBA(25, 18, 60, 255), 2.5f, 1);
        text(l2, cx, cy + 2, s2, CENTRE, RGBA(255, 252, 110, 255), RGBA(255, 196, 0, 255), RGBA(25, 18, 60, 255),
             2.5f, 1);
    }
    turn(0, 0, 0);
}

static void header(const char* s) {
    text(s, menu_w - 18, 18, 1.05f, RIGHT, RGBA(235, 255, 90, 255), RGBA(170, 225, 0, 255), RGBA(15, 25, 10, 255), 2.0f, 1);
}

static const unsigned label_top[OPTIONS + 1] = { RGBA(150, 222, 255, 255), RGBA(255, 240, 150, 255),
                                                RGBA(255, 175, 240, 255),
                                                RGBA(255, 222, 120, 255), RGBA(170, 255, 205, 255),
                                                RGBA(215, 185, 255, 255), RGBA(255, 130, 105, 255) };
static const unsigned label_bottom[OPTIONS + 1] = { RGBA(70, 120, 255, 255), RGBA(240, 170, 20, 255),
                                                   RGBA(230, 60, 200, 255),
                                                   RGBA(255, 120, 30, 255), RGBA(40, 200, 120, 255),
                                                   RGBA(140, 90, 255, 255), RGBA(230, 20, 30, 255) };

/* a GAME SETUP row's places, for its drawing and the touch screen: its pill, its label's left and size, its value's
   right and size, and its arrows' points (the value kept in place whether chosen or not, 12 pixels from each) */
typedef struct {
    float x0, y0, x1, y1, label_x, label_scale, value_x, value_scale, left, right;
    int narrow;                 /* ASPECT RATIO with ORIGINAL: the BORDERS box beside it */
} ROW;

#define BOX_X0 730.0f           /* the BORDERS box */
#define BOX_X1 952.0f

static void row_place(int i, ROW* g) {
    const char* label = i < OPTIONS ? options[i].label : "NEXT";
    float w, room;
    g->y0 = 110 + i * 48.0f, g->y1 = g->y0 + 41;    /* seven rows above the help's box (452) */
    g->x0 = 330 - i * 20.0f, g->x1 = i < OPTIONS ? 932 - i * 20.0f : g->x0 + 240;
    g->narrow = i == O_ASPECT && PILLARED(m.value[O_ASPECT]);
    if (g->narrow) {
        g->x0 = 296, g->x1 = BOX_X0 - 9;
    }
    g->label_scale = 1.12f;
    if (i == OPTIONS) {
        g->label_x = (g->x0 + g->x1) * 0.5f;
        return;
    }
    g->value_scale = g->narrow ? 0.85f : 1.0f;
    w = text_width(options[i].values[m.value[i]], g->value_scale);
    g->right = g->x1 - (g->narrow ? 20 : 30);
    g->value_x = g->right - 26;
    g->left = g->value_x - w - 26;
    g->label_x = g->x0 + (g->narrow ? 26 : 34);
    /* the label smaller when it would come within 18 pixels of the left arrow */
    room = g->left - 18 - g->label_x;
    if (text_width(label, g->label_scale) > room) {
        g->label_scale = room / text_width(label, 1.0f);
    }
}

/* a row the console does not offer: a PS TV's RIGHT ANALOG STICK (always on), shown dimmed and passed over */
static int row_off(int i) {
    return i == O_STICK && vita_pstv();
}

static void page_setup(void) {
    int i;
    const char* help;
    static const char* const save[] = { "Press", "[START]", "to save" };
    const unsigned white = RGBA(255, 255, 255, 255);
    title_oval("GAME", "SETUP");
    header("Choose the settings you wish to use.");
    hint(save, 3, 940 - hint_width(save, 3), 64);
    for (i = 0; i <= OPTIONS; i++) {
        ROW g;
        int chosen = m.row == i && !m.side;
        const char* label = i < OPTIONS ? options[i].label : "NEXT";
        float cy;
        row_place(i, &g);
        cy = (g.y0 + g.y1) * 0.5f;
        if (row_off(i)) {
            const unsigned dim = RGBA(150, 155, 170, 255), dim_edge = RGBA(20, 20, 45, 160);
            pill(&PILL_SLATE, g.x0, g.y0, g.x1, g.y1, RGBA(120, 125, 140, 150));
            text(label, g.label_x, cy - GLYPH * g.label_scale * 0.5f - 1.0f, g.label_scale, LEFT, dim, dim, dim_edge,
                 2.0f, 1);
            text(options[i].values[m.value[i]], g.value_x, cy - GLYPH * g.value_scale * 0.5f - 1.0f, g.value_scale,
                 RIGHT, dim, dim, dim_edge, 2.0f, 1);
            continue;
        }
        choice_pill(chosen, g.x0, g.y0, g.x1, g.y1);
        text(label, g.label_x, cy - GLYPH * g.label_scale * 0.5f - 1.0f, g.label_scale, i < OPTIONS ? LEFT : CENTRE,
             label_top[i], label_bottom[i],     /* the cursor is the pill's blink: the text keeps its colours */
             RGBA(20, 20, 45, 255), 2.0f, 1);
        if (i < OPTIONS) {
            text(options[i].values[m.value[i]], g.value_x, cy - GLYPH * g.value_scale * 0.5f - 1.0f, g.value_scale,
                 RIGHT, white, RGBA(200, 205, 225, 255), RGBA(20, 22, 50, 255), 2.0f, 1);
            if (chosen) {
                arrows(g.left, g.right, cy);
            }
        }
        if (g.narrow) {
            /* the BORDERS box: its value in the middle, as large as fits 12 pixels inside its arrows */
            int on = m.row == O_ASPECT && m.side;
            const char* v = border_names[m.borders];
            float l = BOX_X0 + 10, r = BOX_X1 - 10, room = (r - 14 - 12) - (l + 14 + 12);
            float sc = text_width(v, 0.8f) > room ? room / text_width(v, 1.0f) : 0.8f;
            choice_pill(on, BOX_X0, g.y0, BOX_X1, g.y1);
            text(v, (BOX_X0 + BOX_X1) * 0.5f, cy - GLYPH * sc * 0.5f - 1.0f, sc, CENTRE, white, RGBA(200, 205, 225, 255),
                 RGBA(20, 22, 50, 255), 2.0f, 1);
            if (on) {
                arrows(l, r, cy);
            }
        }
    }
    fill(22, 452, 938, 530, RGBA(8, 18, 85, 225), RGBA(8, 14, 70, 235));
    frame_rect(22, 452, 938, 530, 2, RGBA(80, 120, 255, 255));
    help = m.row == O_ASPECT && m.side ? border_help[m.borders]
           : m.row < OPTIONS          ? options[m.row].help[m.value[m.row]]
                                      : "Choose your control type.";
    text_wrapped(help, 42, 466, 876, 0.85f, 26, white, 0, 0);
}

/* the CONTROL TYPE screen's places, for its drawing and the touch screen. A handheld's: the scheme's picture whole,
   the type in the pictured Vita's screen. A PlayStation TV's: the DualShock's picture at 85%, higher, the type at the
   top left and the rest in a band below it */
typedef struct {
    float pic_x, pic_y, pic_scale;
    float title_x, title_y;             /* CONTROL TYPE, centred */
    float type_x0, type_y0, type_x1, type_y1;
    float help_x, help_y, help_w, help_scale, help_step;
    float hide_x, hide_y;               /* the check box */
    float hint_x, hint_y;
    float back_x0, start_x0, buttons_y0;
    int tv;
} P1_PLACES;

static const P1_PLACES p1_vita = { 0, 0, 1.0f, 472, 44, 334, 76, 612, 112, 330, 124, 284, 0.72f, 20,
                                   10, 418, 744, 400, 16, 714, 476, 0 };
static const P1_PLACES p1_tv = { 72, 14, 0.85f, 150, 8, 16, 38, 284, 74, 16, 84, 268, 0.62f, 17,
                                 236, 488, 470, 486, 16, 714, 482, 1 };

static const P1_PLACES* p1_places(void) {
    return vita_pstv() ? &p1_tv : &p1_vita;
}

/* the scheme's picture (and, on a handheld's, its right stick labels dimmed when RIGHT ANALOG STICK is off) */
static void page_controls(void) {
    const unsigned white = RGBA(255, 255, 255, 255), edge = RGBA(10, 10, 30, 255);
    const P1_PLACES* p = p1_places();
    int s = m.scheme, pic = T_CTL0 + (p->tv && s == SCHEME_PS2 ? CTL_PS2_TV : s);
    float cy = (p->type_y0 + p->type_y1) * 0.5f, mid = (p->type_x0 + p->type_x1) * 0.5f;
    if (pics[pic].tex != 0 && (pics[pic].file == NULL || pics[pic].put >= pics[pic].h)) {
        quad(pic, p->pic_x, p->pic_y, p->pic_x + 960 * p->pic_scale, p->pic_y + 544 * p->pic_scale, 0, 0, 960, 544,
             white, white);
    }
    if (!m.value[O_STICK] && !p->tv) {
        fill(744, 130, 954, 188, RGBA(15, 22, 90, 215), RGBA(15, 22, 90, 215));
        text("RIGHT STICK OFF", 849, 149, 0.72f, CENTRE, RGBA(200, 205, 230, 255), RGBA(160, 165, 200, 255),
             RGBA(10, 10, 30, 255), 1.5f, 0);
    }
    /* the type, its choice and what it does */
    text("CONTROL TYPE", p->title_x, p->title_y, p->tv ? 1.0f : 1.1f, CENTRE, RGBA(255, 250, 100, 255),
         RGBA(255, 180, 0, 255), RGBA(20, 15, 45, 255), 2.0f, 1);
    choice_pill(m.row == P1_TYPE, p->type_x0, p->type_y0, p->type_x1, p->type_y1);
    text(scheme_names[s], mid, cy - 13, 1.1f, CENTRE, white, RGBA(200, 205, 225, 255), RGBA(20, 22, 50, 255), 2.0f, 1);
    if (m.row == P1_TYPE) {
        arrows(p->type_x0 + 19, p->type_x1 - 19, cy);
    }
    text_wrapped(p->tv && s == SCHEME_PS2 ? scheme_help_ps2_tv : scheme_help[s], p->help_x, p->help_y, p->help_w,
                 p->help_scale, p->help_step, white, edge, 1.0f);
    /* don't show this again */
    if (m.row == P1_HIDE) {
        pill(&GLOW_GREEN, p->hide_x - 10, p->hide_y - 14, p->hide_x + 200, p->hide_y + 44, blink());
    }
    icon(&ICON_BOX, p->hide_x, p->hide_y, 1.0f, white);
    if (m.hide) {
        icon(&ICON_TICK, p->hide_x + 3, p->hide_y, 1.1f, white);
    }
    text("Don't show this", p->hide_x + 36, p->hide_y - 4, 0.7f, LEFT, white, white, edge, 1.5f, 0);
    text("again at startup", p->hide_x + 36, p->hide_y + 14, 0.7f, LEFT, white, white, edge, 1.5f, 0);
    /* the way back to it */
    if (p->tv) {
        static const char* const l1[] = { "Hold", "[SELECT]", "at boot" }, * const l2[] = { "to show this menu again" };
        hint(l1, 3, p->hint_x, p->hint_y);
        hint(l2, 1, p->hint_x, p->hint_y + 22);
    } else {
        static const char* const l1[] = { "Hold", "[SELECT]", "at boot" }, * const l2[] = { "to show this" },
                                 * const l3[] = { "menu again" };
        hint(l1, 3, p->hint_x, p->hint_y);
        hint(l2, 1, p->hint_x, p->hint_y + 22);
        hint(l3, 1, p->hint_x, p->hint_y + 44);
    }
    /* BACK and START GAME */
    choice_pill(m.row == P1_BACK, p->back_x0, p->buttons_y0, p->back_x0 + 190, p->buttons_y0 + 48);
    text("BACK", p->back_x0 + 95, p->buttons_y0 + 11, 1.15f, CENTRE,
         RGBA(170, 190, 255, 255), RGBA(80, 90, 230, 255), RGBA(20, 20, 45, 255), 2.0f, 1);
    choice_pill(m.row == P1_START, p->start_x0, p->buttons_y0, p->start_x0 + 234, p->buttons_y0 + 48);
    text(ingame ? "SAVE" : "START GAME", p->start_x0 + 117, p->buttons_y0 + 13, 1.0f, CENTRE,
         RGBA(255, 120, 100, 255), RGBA(225, 20, 30, 255), RGBA(20, 20, 45, 255), 2.0f, 1);
}

/* the render thread's: the textures of the pictures read by parts made, the strip read put in its own */
static void strips_put(void) {
    int i;
    for (i = T_CTL0; i < PICS; i++) {
        if (pics[i].file != NULL && pics[i].tex == 0) {
            pics[i].tex = rd_vgl_2d_texture_blank(pics[i].w, pics[i].h, 1);
        }
    }
    if (strip.full) {
        PIC* p = &pics[strip.pic];
        if (p->tex != 0) {
            rd_vgl_2d_texture_rows(p->tex, strip.y, p->w, strip.n, strip.px);
            p->put = strip.y + strip.n;
        }
        __sync_synchronize();
        strip.full = 0;
    }
}

static void menu_draw_body(void);

static void menu_draw(void) {
    menu_draw_body();
    draw2d_flush();
}

static void menu_draw_body(void) {
    int i;
    for (i = 0; i < PICS; i++) {
        if (pics[i].px != NULL && pics[i].tex == 0) {
            pics[i].tex = rd_vgl_2d_texture(pics[i].px, pics[i].w, pics[i].h, 1);
        }
    }
    strips_put();
    draws++;
    cursor_at((unsigned)(m.page * 100 + m.row * 2 + m.side));
    background();
    if (m.page == 0) {
        page_setup();
    } else {
        page_controls();
    }
    fade_over(m.fade);
}

static void menu_done(void) {
    int i;
    for (i = 0; i < PICS; i++) {
        rd_vgl_2d_free(pics[i].tex);
        pics[i].tex = 0;
    }
}

/* ---- the menu's run, on the game's thread ---- */

static uint32_t buttons(void) {
    SceCtrlData pad;
    uint32_t b = 0;
    memset(&pad, 0, sizeof pad);
    if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
        b = pad.buttons;
        /* the left stick as the D-pad */
        b |= pad.ly < 50 ? SCE_CTRL_UP : pad.ly > 205 ? SCE_CTRL_DOWN : 0;
        b |= pad.lx < 50 ? SCE_CTRL_LEFT : pad.lx > 205 ? SCE_CTRL_RIGHT : 0;
    }
#ifdef MVC2_PC_GUEST
    {
        extern uint32_t pc_guest_menu_pad(void);    /* pc_guest.c: the tests' presses in the port's menus */
        b |= pc_guest_menu_pad();
    }
#endif
    return b;
}

static void step(int dir) {
    if (m.page == 0) {
        if (m.row == O_ASPECT && m.side) {
            m.borders = (m.borders + dir + BORDER_KINDS) % BORDER_KINDS;
        } else if (m.row < OPTIONS) {
            int n = options[m.row].count;
            m.value[m.row] = (m.value[m.row] + dir + n) % n;
        }
    } else if (m.row == P1_TYPE) {
        int list[SCHEMES], n = schemes(list), i;
        for (i = 0; i < n && list[i] != m.scheme; i++) {
        }
        m.scheme = list[((i < n ? i : 0) + dir + n) % n];
    } else if (m.row == P1_BACK || m.row == P1_START) {
        m.row = m.row == P1_BACK ? P1_START : P1_BACK;
    }
}

/* a tap on the front touch screen (down and up within 40 frames, moved less than 24 pixels): where it came down, in
   the screen's pixels */
static int tapped(float* tx, float* ty) {
    static int ready, down, sx, sy, frames, far;
    SceTouchData d;
    int n;
    if (!ready) {
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
        ready = 1;
    }
    n = sceTouchPeek(SCE_TOUCH_PORT_FRONT, &d, 1) > 0 ? (int)d.reportNum : 0;
    if (n > 0) {
        int x = d.report[0].x / 2, y = d.report[0].y / 2;
        if (!down) {
            down = 1, sx = x, sy = y, frames = 0, far = 0;
        }
        frames++;
        far |= (x - sx) * (x - sx) + (y - sy) * (y - sy) > 24 * 24;
        return 0;
    }
    if (!down) {
        return 0;
    }
    down = 0;
    *tx = (float)sx, *ty = (float)sy;
    return !far && frames <= 40;
}

static int inside(float x, float y, float x0, float y0, float x1, float y1) {
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

/* a tap's work: what it lands on chosen, or done when already chosen (a value's arrows step it that way, the rest of
   its row forward); START GAME, BACK, NEXT, the check box and "Press START to save" at once. 1: the menu done */
static int touch(float x, float y) {
    if (m.page == 0) {
        static const char* const save[] = { "Press", "[START]", "to save" };
        int i;
        if (inside(x, y, 940 - hint_width(save, 3) - 8, 48, 948, 80)) {
            return 1;
        }
        for (i = 0; i <= OPTIONS; i++) {
            ROW g;
            row_place(i, &g);
            if (g.narrow && inside(x, y, BOX_X0, g.y0 - 6, BOX_X1, g.y1 + 6)) {
                if (m.row == O_ASPECT && m.side) {
                    step(x < (BOX_X0 + BOX_X1) * 0.5f ? -1 : 1);
                }
                m.row = O_ASPECT, m.side = 1;
                return 0;
            }
            if (!inside(x, y, g.x0, g.y0 - 6, g.x1, g.y1 + 6)) {
                continue;
            }
            if (row_off(i)) {
                return 0;
            }
            if (i == OPTIONS) {
                m.page = 1, m.row = P1_TYPE, m.side = 0;
            } else if (m.row == i && !m.side) {
                step(x < g.left + 30 && x > g.left - 30 ? -1 : 1);
            } else {
                m.row = i, m.side = 0;
            }
            return 0;
        }
        return 0;
    }
    {
        const P1_PLACES* p = p1_places();
        if (inside(x, y, p->type_x0, p->type_y0 - 6, p->type_x1, p->type_y1 + 6)) {
            if (m.row == P1_TYPE) {
                step(x < (p->type_x0 + p->type_x1) * 0.5f ? -1 : 1);
            }
            m.row = P1_TYPE;
        } else if (inside(x, y, p->hide_x - 10, p->hide_y - 18, p->hide_x + 204, p->hide_y + 48)) {
            m.row = P1_HIDE, m.hide = !m.hide;
        } else if (inside(x, y, p->back_x0, p->buttons_y0 - 6, p->back_x0 + 190, p->buttons_y0 + 54)) {
            m.page = 0, m.row = OPTIONS, m.side = 0;
        } else if (inside(x, y, p->start_x0, p->buttons_y0 - 6, p->start_x0 + 234, p->buttons_y0 + 54)) {
            return 1;
        }
    }
    return 0;
}

#define FADE_STEP 17         /* the fades' 15 frames, as the game's own menus' */

/* the game's system sounds (sound.c's na_req, bank 0x3D), before the game: its sound driver (AICADRV.BIN) and the
   common pack (SE_COMN.BIN, port 1) put in the emulated sound chip as the game does at its start, which does it again
   from the beginning; the sound mixed a frame at a time here */
void sdl_audio_frame(void);
int32_t nlsndInit(const void* driver, int32_t mode);
int32_t nlsndPackLoad(const void* pack, int32_t port);
int32_t nlsndSeqRequest(uint32_t request);
int32_t nlsndSystemControl(uint16_t pack, uint32_t command, int32_t param);
enum { SE_CURSOR = 1, SE_DECIDE = 2, SE_CANCEL = 3, SE_SET = 4 };
static int se_on;

static void sounds_open(const char* disc) {
    int buckets = dc_disc_buckets(disc), own_drv = 0, own_pack = 0, rc = -1, rp = -1;
    size_t dn = 0, pn = 0;
    const uint8_t* drv = disc_file(disc, buckets, "AICADRV.BIN", &dn, &own_drv);
    const uint8_t* pack = disc_file(disc, buckets, "SE_COMN.BIN", &pn, &own_pack);
    if (drv != NULL && pack != NULL && dn > 0xC8 && (rc = nlsndInit(drv, 0)) == 0) {
        rp = nlsndPackLoad(pack, 1);
        nlsndSystemControl(0, 0x0800a0, 0);     /* stereo */
        se_on = rp == 0;
    }
    host_log("menu: the game's sounds %s (driver %d, pack %d)", se_on ? "on" : "off", rc, rp);
    if (own_drv) free((void*)drv);
    if (own_pack) free((void*)pack);
}

static void se(int no) {
    if (ingame) {
        if (ingame_se != NULL) {
            ingame_se((unsigned char)(no == SE_SET ? SE_CURSOR : no));   /* the game's: 1 cursor, 2 choice, 3 back */
        }
    } else if (se_on) {
        nlsndSeqRequest((uint32_t)no << 16 | 0x3d << 8 | 0xa9);
    }
}

/* the settings' state in one number, to see when one changed */
static int settings_sum(void) {
    int i, sum = m.borders * 7 + m.scheme * 131 + m.hide * 1009;
    for (i = 0; i < OPTIONS; i++) {
        sum += m.value[i] * (i + 3) * 17;
    }
    return sum;
}

/* the black over the menu up to whole, a frame at a time */
static void fade_out(void) {
    while (m.fade < 255) {
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
        m.fade = m.fade + FADE_STEP < 255 ? m.fade + FADE_STEP : 255;
    }
    sceDisplayWaitVblankStart();
}

/* the menu's thread, once a frame: the next strip of the pictures read from their files (the scheme shown's first),
   if the render thread took the last */
static void strip_feed(void) {
    int i, pic = -1, scheme = T_CTL0 + m.scheme;
    PIC* p;
    if (strip.full) {
        return;
    }
    if (scheme < PICS && pics[scheme].file != NULL && pics[scheme].read < pics[scheme].h) {
        pic = scheme;
    }
    for (i = T_CTL0; i < PICS && pic < 0; i++) {
        if (pics[i].file != NULL && pics[i].read < pics[i].h) {
            pic = i;
        }
    }
    if (pic < 0) {
        if (strip.fd >= 0) {
            sceIoClose(strip.fd);
            strip.fd = -1, strip.fd_pic = -1;
            host_log("menu: the control pictures read in %.0f ms", (sceKernelGetProcessTimeWide() - strip.t0) / 1000.0);
        }
        return;
    }
    p = &pics[pic];
    if (strip.px == NULL) {
        strip.px = malloc((size_t)p->w * 4 * STRIP_ROWS);
        strip.t0 = sceKernelGetProcessTimeWide();
        if (strip.px == NULL) {
            return;
        }
    }
    if (strip.fd_pic != pic) {
        if (strip.fd >= 0) {
            sceIoClose(strip.fd);
        }
        strip.fd = sceIoOpen(p->file, SCE_O_RDONLY, 0);
        strip.fd_pic = pic;
        if (strip.fd >= 0 && p->read > 0) {
            sceIoLseek(strip.fd, (SceOff)p->read * p->w * 4, SCE_SEEK_SET);
        }
    }
    strip.n = p->h - p->read < STRIP_ROWS ? p->h - p->read : STRIP_ROWS;
    if (strip.fd < 0 || sceIoRead(strip.fd, strip.px, (SceSize)p->w * 4 * strip.n) != p->w * 4 * strip.n) {
        host_log("menu: %s not read", p->file);
        p->file = NULL;     /* the picture left out */
        return;
    }
    if (strip_stop) {
        return;     /* the menu closed meanwhile: its pictures' counts already reset */
    }
    strip.pic = pic, strip.y = p->read;
    p->read += strip.n;
    __sync_synchronize();
    strip.full = 1;
}

static int strip_main(SceSize args, void* argp) {
    (void)args, (void)argp;
    while (!strip_stop) {
        int i, left = 0;
        if (!strip.full) {
            strip_feed();
        }
        for (i = T_CTL0; i < PICS; i++) {
            left |= pics[i].file != NULL && pics[i].read < pics[i].h;
        }
        if (!left && !strip.full) {
            strip_feed();   /* its log, the file closed */
            break;
        }
        sceKernelDelayThread(2000);
    }
    /* its own file closed and buffer freed here: the menu's close never waits on the card (a strip's open, read and
       close in hand held the game 1.2 s after VITA CONFIG. closed) */
    if (strip.fd >= 0) {
        sceIoClose(strip.fd);
    }
    free(strip.px);
    strip.px = NULL, strip.full = 0, strip.fd = -1, strip.fd_pic = -1;
    __sync_synchronize();
    strip_alive = 0;
    return sceKernelExitDeleteThread(0);
}

static SceUID strip_th = -1;

static void strip_start(void) {
    int i;
    /* the last menu's thread, when still in a read: its end waited for (once the menu opens again at once) */
    for (i = 0; i < 3000 && strip_alive; i++) {
        sceKernelDelayThread(1000);
    }
    if (strip_alive) {
        host_log("menu: the control pictures' last thread still busy: none this time");
        return;
    }
    for (i = T_CTL0; i < PICS; i++) {
        pics[i].read = pics[i].put = 0;
    }
    strip_stop = 0;
    strip_alive = 1;
    strip_th = sceKernelCreateThread("menu_pics", strip_main, 191, 16 * 1024, 0, 0, NULL);
    if (strip_th < 0 || sceKernelStartThread(strip_th, 0, NULL) < 0) {
        host_log("menu: no thread for the control pictures (%08X)", (unsigned)strip_th);
        strip_th = -1;
        strip_alive = 0;
    }
}

/* the thread told to stop, not waited for: it closes its file and frees its strip itself */
static void strip_end(void) {
    if (strip_th >= 0) {
        strip_stop = 1;
        strip_th = -1;
    }
}

/* the menu until START GAME (or START): 1; in the game (VITA CONFIG.), O on GAME SETUP leaves it unsaved: 2 */
static int run(void) {
    uint32_t held = buttons(), prev = held, repeat_at = 0;
    unsigned frames = 0;
    int done = 0;
    m.page = 0, m.row = 0, m.side = 0, m.fade = 255;
    rd_vgl_menu(menu_draw, menu_done);
    while (!done) {
        uint32_t now = buttons(), press = now & ~prev;
        const uint32_t dirs = SCE_CTRL_UP | SCE_CTRL_DOWN | SCE_CTRL_LEFT | SCE_CTRL_RIGHT;
        int was_page = m.page, was_row = m.row * 2 + m.side, was_set = settings_sum();
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
        frames++;
        m.frame = frames;
        m.fade = m.fade > FADE_STEP ? m.fade - FADE_STEP : 0;
        /* a direction held repeats after 24 frames, every 7 */
        if ((now & dirs) != 0 && (now & dirs) == (prev & dirs)) {
            if (frames >= repeat_at) {
                press |= now & dirs;
                repeat_at = frames + 7;
            }
        } else {
            repeat_at = frames + 24;
        }
        prev = now;
        {
            float tx, ty;
            if (tapped(&tx, &ty) && touch(tx, ty)) {
                done = 1;
            }
        }
        if (done) {
        } else if (press & SCE_CTRL_START) {
            done = 1;
        } else if (m.page == 0) {
            /* ORIGINAL's BORDERS box beside ASPECT RATIO: chosen between it and the row below */
            const int original = PILLARED(m.value[O_ASPECT]);
            if (press & SCE_CTRL_UP) {
                if (m.side) {
                    m.side = 0;
                } else {
                    m.row = (m.row + OPTIONS) % (OPTIONS + 1);
                    if (row_off(m.row)) {
                        m.row = (m.row + OPTIONS) % (OPTIONS + 1);
                    }
                    m.side = m.row == O_ASPECT && original;
                }
            } else if (press & SCE_CTRL_DOWN) {
                if (m.row == O_ASPECT && original && !m.side) {
                    m.side = 1;
                } else {
                    m.row = (m.row + 1) % (OPTIONS + 1);
                    if (row_off(m.row)) {
                        m.row = (m.row + 1) % (OPTIONS + 1);
                    }
                    m.side = 0;
                }
            } else if (press & SCE_CTRL_LEFT) {
                step(-1);
            } else if (press & SCE_CTRL_RIGHT) {
                step(1);
            } else if (press & SCE_CTRL_CROSS) {
                if (m.row == OPTIONS) {
                    m.page = 1, m.row = P1_TYPE, m.side = 0;
                } else {
                    step(1);
                }
            } else if ((press & SCE_CTRL_CIRCLE) && ingame) {
                done = 2;
            }
        } else {
            if (press & SCE_CTRL_UP) {
                m.row = m.row == P1_START ? P1_HIDE : m.row > 0 ? m.row - 1 : P1_START;
            } else if (press & SCE_CTRL_DOWN) {
                m.row = m.row == P1_BACK || m.row == P1_START ? P1_TYPE : m.row + 1;
            } else if (press & SCE_CTRL_LEFT) {
                step(-1);
            } else if (press & SCE_CTRL_RIGHT) {
                step(1);
            } else if (press & SCE_CTRL_CIRCLE) {
                m.page = 0, m.row = OPTIONS;
            } else if (press & SCE_CTRL_CROSS) {
                if (m.row == P1_TYPE) {
                    step(1);
                } else if (m.row == P1_HIDE) {
                    m.hide = !m.hide;
                } else if (m.row == P1_BACK) {
                    m.page = 0, m.row = OPTIONS;
                } else {
                    done = 1;
                }
            }
        }
        /* the game's sound for what changed: a choice made or the next page, back, a setting, the cursor */
        if (done == 2) {
            se(SE_CANCEL);
        } else if (done || m.page > was_page) {
            se(SE_DECIDE);
        } else if (m.page < was_page) {
            se(SE_CANCEL);
        } else if (settings_sum() != was_set) {
            se(SE_SET);
        } else if (m.row * 2 + m.side != was_row) {
            se(SE_CURSOR);
        }
    }
    return done;
}

static char menu_disc[1024];
static SceUID preload = -1;

static volatile int preload_now;

/* after the disc cache has read its files (90 s at most), or at once when the rooms' menu wants them: from its
   memory then, no card access beside the game's; the game's priority on the third core, so it never holds the heap's
   lock long behind the busier threads (a low priority one did, the game waiting on it) */
static int preload_main(SceSize args, void* argp) {
    int i;
    (void)args, (void)argp;
    /* the font first, at once: OPTION's VITA CONFIG. word and the rooms' menu want it, and read from the card when
       they came to it (the cache still reading) it held their screens black for 0.7 s */
    font_load(menu_disc);
    /* the menus' icons (8 KB) next: read last, when OPTION was opened early, their open, read and close behind the
       disc cache's held VITA CONFIG.'s first frame 1.2 s */
    asset_rgba("menu_icons", 64, 32, &pics[T_ICONS]);
    if (!vita_pstv()) {
        /* BUTTON CONFIG's console (kc_diagram), kept: its page shows it from its first frame */
        asset_rgba("kc_vita", KC_ART_W, KC_ART_H, &pics[T_KC]);
    }
    if (vita_pstv()) {
        return 0;   /* the rest not read ahead on a PS TV, as before (its menus read them when they open) */
    }
    for (i = 0; i < 900 && !preload_now && !dc_gd_cache_done(); i++) {
        sceKernelDelayThread(100000);
    }
    pics_load(menu_disc, 0);
    return 0;
}

void vita_config_menu(const char* disc) {
    static int ran;
    snprintf(menu_disc, sizeof menu_disc, "%s", disc);
    const char* soft = getenv("MVC2_RENDERER");
    int show, scheme_was, stick_was;
    if (ran++) {
        return;     /* once a run: not again when the game is restarted */
    }
    from_env();
    scheme_was = m.scheme, stick_was = m.value[O_STICK];
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);     /* the left stick read too */
    show = (buttons() & SCE_CTRL_SELECT) != 0 || !m.hide;
    if (getenv("MVC2_FRAMES") != NULL || (soft != NULL && strcmp(soft, "soft") == 0)) {
        show = 0;
    }
    host_log("menu: %s (CONFIG_MENU %s, SELECT %s)", show ? "shown" : "not shown", m.hide ? "OFF" : "ON",
             (buttons() & SCE_CTRL_SELECT) != 0 ? "held" : "not held");
    if (show) {
        pics_load(disc, 1);
        sounds_open(disc);
        /* the settings set before the menu closes: its close reads ASPECT_RATIO and BORDERS again, so the game's
           first frame has them */
        run();
        fade_out();
        to_env();
        controls_after(scheme_was, stick_was);
        vita_clocks_apply();
        vita_debug_set(m.value[O_DEBUG]);
        rd_vgl_menu(NULL, NULL);
        pics_free();
    }
    if (!show) {
        pad_map_load();
    }
    /* the menu not shown: its pictures read now, beside the game's start, for the rooms' menu */
    if (!base_ready) {
        preload = sceKernelCreateThread("menu_pics", preload_main, 160, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (preload >= 0 && sceKernelStartThread(preload, 0, NULL) < 0) {
            sceKernelDeleteThread(preload);
            preload = -1;
        }
    }
}

/* OPTION's menu set up (option_glue.c): its VITA CONFIG. word's font there before its first frame */
void mg_font_load(void) {
    font_load(menu_disc);
    title_load_start();     /* VITA CONFIG.'s headline's letters, read meanwhile */
}

/* VITA CONFIG. on OPTION's menu (option_glue.c): the same two screens over the running game, the game waiting (its
   screen black). START (or SAVE) writes env.txt and sets it all at once: ASPECT_RATIO, BORDERS and CRT_FILTER as the
   menu closes (rd_vgl.c's aspect_setup), the clocks, the controls, the debug tools, SECRET_FACTOR (its masks are
   read at each select; UNLOCKED turns the trophies off for the run, as at the start). O on GAME SETUP leaves with
   nothing changed. 1 when saved */
void mg_load(void);         /* below */
extern int host_unlock;     /* nl_am.c */
void vita_trophy_off(void); /* vita_trophy.c */

int vita_config_ingame(void (*sound_fn)(unsigned char)) {
    int saved, scheme_was, stick_was;
    ingame = 1, ingame_se = sound_fn;
    from_env();
    scheme_was = m.scheme, stick_was = m.value[O_STICK];
    mg_load();
    pics_load(menu_disc, 1);
    strip_start();
    host_log("menu: VITA CONFIG. opened");
    saved = run() == 1;
    fade_out();
    if (saved) {
        to_env();
        controls_after(scheme_was, stick_was);
        vita_clocks_apply();
        vita_debug_set(m.value[O_DEBUG]);
        host_unlock = m.value[O_SECRET];
        if (host_unlock) {
            vita_trophy_off();
        }
    }
    host_log("menu: VITA CONFIG. closed, %s", saved ? "saved" : "nothing changed");
    rd_vgl_menu(NULL, NULL);
    strip_end();
    pics_free();
    /* the buttons let go before the game has them again, so its menu doesn't take this one's last press */
    while (buttons() & (SCE_CTRL_CROSS | SCE_CTRL_CIRCLE | SCE_CTRL_START)) {
        sceDisplayWaitVblankStart();
        sdl_audio_frame();
    }
    ingame = 0, ingame_se = NULL;
    return saved;
}

/* ---- its pieces for the other menus (menu_gfx.h: the AdHoc rooms', net_menu.c) ---- */

void mg_load(void) {
    if (preload >= 0) {
        preload_now = 1;
        sceKernelWaitThreadEnd(preload, NULL, NULL);
        sceKernelDeleteThread(preload);
        preload = -1;
    }
    pics_load(menu_disc, 0);
}

void mg_free(void) {
    pics_free();
}

void mg_begin(void) {
    int i;
    draws++;
    menu_w = 960.0f;
    for (i = 0; i < PICS; i++) {
        if (pics[i].px != NULL && pics[i].tex == 0) {
            pics[i].tex = rd_vgl_2d_texture(pics[i].px, pics[i].w, pics[i].h, 1);
        }
    }
}

/* a running game's menu laid out in ORIGINAL's 4:3 when that is the aspect (after mg_begin): its width, 720, or 960 */
float mg_area_43(void) {
    int w = rd_vgl_menu_43();
    rd_vgl_2d_area(w > 0);
    menu_w = w > 0 ? (float)w : 960.0f;
    return menu_w;
}

void mg_done(void) {
    menu_done();
}

unsigned mg_blink(void) {
    return blink();
}

void mg_fade(int a) {
    fade_over(a);
}

void mg_title(const char* l1, const char* l2) {
    title_oval(l1, l2);
}

void mg_header(const char* s) {
    header(s);
}

void mg_pill(int lime, float x0, float y0, float x1, float y1, unsigned c) {
    pill(lime ? &PILL_LIME : &PILL_SLATE, x0, y0, x1, y1, c);
}

void mg_arrows(float l, float r, float cy) {
    arrows(l, r, cy);
}

void mg_choice_pill(int chosen, float x0, float y0, float x1, float y1) {
    choice_pill(chosen, x0, y0, x1, y1);
}

void mg_cursor_at(unsigned key) {
    cursor_at(key);
}

/* the darker edges of OPTION MODE's screens (its marble's light, measured on the console): the marble kept whole to
   a fifth of the way out from the middle, then darker out to 0.57 of it at the edges (by the farther of the two
   ways, across or down), black over it in a grid of 16 by 10 */
static void vignette(void) {
    enum { GX = 16, GY = 10 };
    RD2D_VTX v[GX * GY * 6];
    int i, j, n = 0;
    for (j = 0; j < GY; j++) {
        for (i = 0; i < GX; i++) {
            float xs[2] = { menu_w * i / GX, menu_w * (i + 1) / GX }, ys[2] = { 544.0f * j / GY, 544.0f * (j + 1) / GY };
            unsigned c[2][2];
            int a, b;
            for (a = 0; a < 2; a++) {
                for (b = 0; b < 2; b++) {
                    float dx = (xs[a] - menu_w * 0.5f) / (menu_w * 0.5f), dy = (ys[b] - 272.0f) / 272.0f, d, f;
                    dx = dx < 0 ? -dx : dx, dy = dy < 0 ? -dy : dy;
                    d = dx > dy ? dx : dy;
                    f = d < 0.2f ? 0.0f : (d - 0.2f) / 0.8f;
                    c[a][b] = RGBA(0, 0, 0, (unsigned)(f * 0.43f * 255.0f + 0.5f));
                }
            }
            put_vtx(&v[n++], xs[0], ys[0], 0, 0, c[0][0]), put_vtx(&v[n++], xs[1], ys[0], 0, 0, c[1][0]);
            put_vtx(&v[n++], xs[0], ys[1], 0, 0, c[0][1]), put_vtx(&v[n++], xs[1], ys[0], 0, 0, c[1][0]);
            put_vtx(&v[n++], xs[1], ys[1], 0, 0, c[1][1]), put_vtx(&v[n++], xs[0], ys[1], 0, 0, c[0][1]);
        }
    }
    draw2d(0, v, n);
}

/* OPTION's wall paper (dm0c_menu.c's number 1): DM0C's marble in squares of 11.745 units at 15 away (284 pixels high
   on the screen, wider by WIDE's 4:3 to 16:9), one square's middle at the screen's, an edge across its middle,
   tinted (0.97, 0.57, 0.67); scrolled a thousandth of a square a frame each way, over 1000 frames */
void mg_wallpaper(void) {
    const float th = 11.745f * 320.0f / 15.0f * 544.0f / 480.0f, tw = th * (960.0f / 544.0f) / (640.0f / 480.0f);
    float sc = (float)(draws % 1000) * 0.001f, w = (float)pics[T_MARBLE].w, h = (float)pics[T_MARBLE].h;
    const unsigned tint = RGBA(247, 145, 171, 255);
    const float half = menu_w * 0.5f;
    if (pics[T_MARBLE].tex == 0) {
        fill(0, 0, menu_w, 544, tint, tint);
        return;
    }
    quad(T_MARBLE, 0, 0, menu_w, 544, (-half / tw + 0.5f + sc) * w, (-272.0f / th + 1.0f - sc) * h,
         (half / tw + 0.5f + sc) * w, (272.0f / th + 1.0f - sc) * h, tint, tint);
    vignette();
}

/* a DM0C model (models_load) as the menus' (dm0c_option.c's labels: 27.8 dots a unit at their depth, about the
   screen's middle and 272): turned deg about its place, its faces' colours by tint's; wide, its vertices past 4:3's
   sides pushed out by what the wide screen shows more (OBJ_WIDE_EDGE: the band's ends) */
/* a model's groups at px, py on the screen (S dots a unit), scaled sx, sy, turned deg; its colours by tint's, its
   alpha by amul's (the game's fade.trnsl) */
static void model_draw(int no, float px, float py, float sx, float sy, float deg, unsigned tint, int wide, float amul) {
    const float S = 27.8f, cx = menu_w * 0.5f, ext = menu_w > 720.0f ? (menu_w - 720.0f) * 0.5f : 0.0f;
    const float r = deg * 3.14159265f / 180.0f, c = __builtin_cosf(r), sn = __builtin_sinf(r);
    const float tr = (tint & 255) / 255.0f, tg = (tint >> 8 & 255) / 255.0f, tb = (tint >> 16 & 255) / 255.0f;
    RD2D_VTX v[240];
    int i;
    for (i = 0; i < model_ng; i++) {
        const MGROUP* g = &model_g[i];
        unsigned col;
        int k, n = 0;
        if (g->model != no || (g->pic >= 0 && pics[g->pic].tex == 0)) {
            continue;
        }
        col = RGBA((int)(g->r * tr * 255.0f + 0.5f), (int)(g->g * tg * 255.0f + 0.5f),
                   (int)(g->b * tb * 255.0f + 0.5f), (int)(g->a * amul * 255.0f + 0.5f));
        for (k = 0; k < g->n; k++) {
            const MVTX* m = &model_v[g->first + k];
            float mx = m->x * sx, my = m->y * sy;
            float x = px + (mx * c - my * sn) * S, y = py - (mx * sn + my * c) * S;
            if (wide && ext > 0.0f) {
                x = x < cx - 360.0f ? x - ext : x > cx + 360.0f ? x + ext : x;
            }
            v[n].x = x, v[n].y = y, v[n].u = m->u, v[n].v = 1.0f - m->v, v[n].rgba = col;
            if (++n == (int)(sizeof v / sizeof v[0])) {
                draw2d(tex_of(g->pic), v, n);
                n = 0;
            }
        }
        draw2d(tex_of(g->pic), v, n);
    }
}

void mg_model(int no, float ox, float oy, float deg, unsigned tint, int wide) {
    model_draw(no, menu_w * 0.5f + ox * 27.8f, 272.0f - oy * 27.8f, 1, 1, deg, tint, wide, 1);
}

/* OPTION MODE's line (dm0c_option.c): DM0C's model 141, the cursor's green (142) over it at glow's alpha when chosen,
   the silver rim (140) over both, at cx, cy as the game's (its size) */
void mg_option_pill(int chosen, float cx, float cy, float glow) {
    const unsigned white = RGBA(255, 255, 255, 255);
    model_draw(141, cx, cy, 1, 1, 0, white, 0, 1);
    if (chosen && glow > 0.0f) {
        model_draw(142, cx, cy, 1, 1, 0, white, 0, glow);
    }
    model_draw(140, cx, cy, 1, 1, 0, white, 0, 1);
}

/* SECRET FACTOR's item (dm0f_menu.c): its plate (DM0F's model 4, its middle 3) scaled to rx, ry about cx, cy, and
   when chosen the glow over it (188) at glow's alpha (0 to 1: the game's cos, 9 degrees a frame) */
void mg_sf_lens(float cx, float cy, float rx, float ry, float glow) {
    const float sx = rx / (2.79f * 27.8f), sy = ry / (2.07f * 27.8f);
    const unsigned white = RGBA(255, 255, 255, 255);
    model_draw(DM0F_MODEL + 3, cx, cy, sx, sy, 0, white, 0, 1);
    model_draw(DM0F_MODEL + 4, cx, cy, sx, sy, 0, white, 0, 1);
    if (glow > 0.0f) {
        model_draw(DM0F_MODEL + 188, cx, cy, sx, sy, 0, white, 0, glow > 0.99f ? 0.99f : glow);
    }
}

/* SECRET FACTOR's capsule (DM0F's model 137: black, its silver rim) from x0 to x1 about cy, as tall as the game's
   (22 dots): its ends as they are, its middle drawn out to the width */
void mg_sf_capsule(float x0, float x1, float cy) {
    const float S = 27.8f, half = (x1 - x0) * 0.5f, mx = (x0 + x1) * 0.5f;
    RD2D_VTX v[240];
    int i;
    for (i = 0; i < model_ng; i++) {
        const MGROUP* g = &model_g[i];
        int k, n = 0;
        if (g->model != DM0F_MODEL + 137 || pics[T_SFCAP].tex == 0) {
            continue;
        }
        for (k = 0; k < g->n && n < (int)(sizeof v / sizeof v[0]); k++) {
            const MVTX* m = &model_v[g->first + k];
            float in = (1.95f - (m->x < 0 ? -m->x : m->x)) * S;    /* from its end, its ends' all at 1.62 out */
            v[n].x = mx + (m->x < 0 ? -1.0f : 1.0f) * (half - in), v[n].y = cy - m->y * S;
            v[n].u = m->u, v[n].v = 1.0f - m->v, v[n].rgba = RGBA(255, 255, 255, 255);
            n++;
        }
        draw2d(pics[T_SFCAP].tex, v, n);
    }
}

/* GAME OPTION's headline as OPTION MODE's (dm0c_option.c's headline_label0): the band (81 light, the ring under the
   oval too, 82 dark) its ends out to the wide screen's, the oval (128's brushed middle at half, 127's steel rim)
   turned 15 degrees at (-9.14, 6.5); its two lines in the disc's yellow letters where OPTION MODE's are (measured on
   the console: capitals 18 dots, their middles 17.5 above and 14.4 below the oval's, along its turn) */
void mg_headline(const char* l1, const char* l2, unsigned light, unsigned dark) {
    const unsigned white = RGBA(255, 255, 255, 255);
    const float cx = menu_w * 0.5f - 9.14f * 27.8f - 1.3f, cy = 272.0f - 6.5f * 27.8f;
    mg_model(82, 0, 0, 0, dark, 1);    /* by depth: 82 the farthest (-13.04), 81's band and stripes over it (-13.03) */
    mg_model(81, 0, 0, 0, light, 1);
    mg_model(128, -9.14f, 6.5f, 15, white, 0);
    mg_model(127, -9.14f, 6.5f, 15, white, 0);
    turn(-15.0f, cx, cy);
    {
        const float room = 104.0f, cap = 18.2f;
        float w1 = disc_width(DF_BOLD, l1, cap), w2 = disc_width(DF_BOLD, l2, cap);
        if (w1 > 0.0f && w2 > 0.0f && pics[T_TITLE].px != NULL) {
            const unsigned yellow = RGBA(255, 255, 0, 255), black = RGBA(0, 0, 0, 255);
            disc_text(DF_BOLD, l1, cx, cy - 17.5f, w1 > room ? cap * room / w1 : cap, CENTRE, yellow, yellow, black, 3);
            disc_text(DF_BOLD, l2, cx, cy + 14.4f, w2 > room ? cap * room / w2 : cap, CENTRE, yellow, yellow, black, 3);
        } else {
            float s1 = text_width(l1, 1.0f) > room ? room / text_width(l1, 1.0f) : 1.0f;
            float s2 = text_width(l2, 1.0f) > room ? room / text_width(l2, 1.0f) : 1.0f;
            text(l1, cx, cy - 17.5f - GLYPH * s1 * 0.5f, s1, CENTRE, RGBA(255, 255, 0, 255), RGBA(255, 255, 0, 255),
                 RGBA(0, 0, 0, 255), 2.0f, 1);
            text(l2, cx, cy + 14.4f - GLYPH * s2 * 0.5f, s2, CENTRE, RGBA(255, 255, 0, 255), RGBA(255, 255, 0, 255),
                 RGBA(0, 0, 0, 255), 2.0f, 1);
        }
    }
    turn(0, 0, 0);
}

/* GAME OPTION's foot as OPTION MODE's: the band (81) turned over at (11.06, -1.6), its end out to the wide screen's,
   and the game's logo (83) */
void mg_footer(unsigned light) {
    mg_model(81, 11.06f, -1.6f, 180, light, 1);
    mg_model(83, 0, 0, 0, RGBA(255, 255, 255, 255), 0);
}

/* SECRET FACTOR's boxes (measured on the console): a frame of brushed steel thick t, the four bars of the one
   texture and tint (DM0C's texture 16, the steel inside its lens), so no seam shows at the corners; a thin one's
   dark line inside it; the middle a blue grey at 40% over the marble (shade's alpha: 0 none), lighter at its top */
static const RECT BRUSHED = { 80, 176, 50, 38 };

static void brushed(float x0, float y0, float x1, float y1, unsigned c) {
    if (pics[T_PLATE].tex == 0) {
        fill(x0, y0, x1, y1, c, c);
        return;
    }
    quad(T_PLATE, x0, y0, x1, y1, BRUSHED.x, BRUSHED.y, BRUSHED.x + BRUSHED.w * ((x1 - x0) < 3 * (y1 - y0) ? 0.3f : 1.0f),
         BRUSHED.y + BRUSHED.h, c, c);
}

void mg_steel_box(float x0, float y0, float x1, float y1, float t, unsigned shade) {
    const unsigned steel = RGBA(214, 210, 224, 255);
    unsigned a = shade >> 24;
    if (a != 0) {
        fill(x0 + t, y0 + t, x1 - t, y1 - t, RGBA(200, 206, 238, a), RGBA(190, 198, 232, a * 9 / 10));
        fill(x0 + t, y0 + t, x1 - t, y0 + t + 12, RGBA(255, 240, 225, a * 6 / 10), RGBA(255, 240, 225, 0));
    }
    brushed(x0, y0, x1, y0 + t, steel);
    brushed(x0, y1 - t, x1, y1, steel);
    brushed(x0, y0 + t, x0 + t, y1 - t, steel);
    brushed(x1 - t, y0 + t, x1, y1 - t, steel);
    if (t < 8) {
        frame_rect(x0 + t - 1, y0 + t - 1, x1 - t + 1, y1 - t + 1, 1.5f, RGBA(30, 28, 36, 255));
    }
}

/* GAME OPTION's pieces: 0 a name's silver pill, 1 a value's box (EXIT's), 2 the chosen value's blue mark, 3 the
   cursor's green (its blink in c's alpha), 4 SECRET FACTOR's navy capsule */
void mg_option_piece(int kind, float x0, float y0, float x1, float y1, unsigned c) {
    pill(kind == 0 ? &PILL_SILVER : kind == 1 ? &VALUE_BOX : kind == 2 ? &MARK_BLUE : kind == 4 ? &PILL_NAVY : &PILL_LIME,
         x0, y0, x1, y1, c);
}

void mg_text(const char* s, float x, float y, float scale, int align, unsigned top, unsigned bottom, unsigned edge,
             float e, int bold) {
    text(s, x, y, scale, align, top, bottom, edge, e, bold);
}

/* on the render thread outside the menus (rd_vgl.c, the fight's netcode frames): s centred at x and cy, at most width
   wide, in
   white (the settings' values' white to grey, for clarity), the font's texture made the first time (a menu's done
   frees it, made again after) */
void mg_hud_text(const char* s, float x, float cy, float scale, float width) {
    float w;
    if (pics[T_FONT].tex == 0) {
        if (pics[T_FONT].px == NULL) {
            return;
        }
        pics[T_FONT].tex = rd_vgl_2d_texture(pics[T_FONT].px, pics[T_FONT].w, pics[T_FONT].h, 1);
    }
    /* the font at half its size (each screen pixel two of its texels: sharp, as the menus' small lines), smaller only
       when it would not fit width; on whole pixels, a thin outline, no bold pass (doubled strokes blur this small) */
    w = text_width(s, 1.0f);
    if (w * scale > width && w > 0) {
        scale = width / w;
    }
    x = (float)(int)(x - text_width(s, scale) * 0.5f + 0.5f);
    cy = (float)(int)(cy - GLYPH * scale * 0.5f + 0.5f);
    text(s, x, cy, scale, LEFT, RGBA(255, 255, 255, 255), RGBA(215, 220, 235, 255), RGBA(0, 0, 0, 200), 1.0f, 0);
}

/* ---- the port's words, glyphs and pictures on the game's screen (rd_vgl.c's rd_vgl_game_item: OPTION's VITA
   CONFIG., BUTTON CONFIG's lines, keycfg_glue.c), drawn by the render thread under the CRT filter ---- */

static unsigned dim(unsigned c, int lit) {
    float k = lit ? 1.0f : 0.6f;
    return RGBA((unsigned)((c & 255) * k), (unsigned)((c >> 8 & 255) * k), (unsigned)((c >> 16 & 255) * k), c >> 24);
}

static unsigned with_alpha(unsigned c, float alpha) {
    return (c & 0xffffffu) | (unsigned)(alpha * 255.0f + 0.5f) << 24;
}

/* a word in the heavy style of the disc's: the font's strokes three times over, outlined. Its middle at x (align
   CENTRE) or its left end, its middle height cy */
static void heavy_text(const char* s, float x, float cy, float height, int align, unsigned top, unsigned bottom,
                       unsigned edge) {
    static const float ring[8][2] = { { -1, -1 }, { 0, -1 }, { 1, -1 }, { -1, 0 }, { 1, 0 }, { -1, 1 }, { 0, 1 }, { 1, 1 } };
    float scale = height / GLYPH * 0.82f, y, e = 2.2f * height / GLYPH * 0.82f, w;
    int i;
    w = text_width(s, scale) + 2.0f * scale;
    if (align == CENTRE) {
        x -= w * 0.5f;
    }
    y = cy - GLYPH * scale * 0.5f;
    for (i = 0; i < 8; i++) {
        text_pass(s, x, y, scale, ring[i][0] * e, ring[i][1] * e, edge, edge);
        text_pass(s, x, y, scale, ring[i][0] * e + 2.0f * scale, ring[i][1] * e, edge, edge);
    }
    for (i = 0; i < 3; i++) {
        text_pass(s, x, y, scale, (float)i * scale, 0, top, bottom);
    }
}

/* heavy_text's words in the disc's letters (BOLD; THIN: the values'), their capitals CAPK of its height; heavy_text
   when the disc's aren't there or lack a letter */
#define CAPK 0.7f
static void word_text(int font, const char* s, float x, float cy, float height, int align, unsigned top,
                      unsigned bottom, unsigned edge, int edge_r) {
    if (disc_text(font, s, x, cy, height * CAPK, align, top, bottom, edge, edge_r) == 0.0f) {
        heavy_text(s, x, cy, height, align, top, bottom, edge);
    }
}

/* a stroke from x0, y0 to x1, y1, w wide, its ends out by half its width (a shape's corners closed) */
static void stroke(float x0, float y0, float x1, float y1, float w, unsigned c) {
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy), nx, ny;
    if (l <= 0.0f) {
        return;
    }
    dx /= l, dy /= l;
    x0 -= dx * w * 0.5f, y0 -= dy * w * 0.5f, x1 += dx * w * 0.5f, y1 += dy * w * 0.5f;
    nx = -dy * w * 0.5f, ny = dx * w * 0.5f;
    tri(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x0 - nx, y0 - ny, c);
    tri(x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}

/* a PlayStation face button's mark (0 square, 1 triangle, 2 cross, 3 circle), h tall about cx, cy: its colour's
   strokes on a dark outline */
static void glyph(int shape, float cx, float cy, float h, int lit, float alpha) {
    static const unsigned colour[4] = { RGBA(240, 130, 210, 255), RGBA(70, 220, 180, 255), RGBA(130, 170, 255, 255),
                                        RGBA(255, 95, 105, 255) };
    const unsigned edge = with_alpha(RGBA(25, 10, 35, 255), alpha), c = with_alpha(dim(colour[shape & 3], lit), alpha);
    int pass;
    for (pass = 0; pass < 2; pass++) {
        float w = pass == 0 ? h * 0.25f : h * 0.13f, r = h * 0.36f;
        unsigned k = pass == 0 ? edge : c;
        int i;
        switch (shape & 3) {
        case 0:
            stroke(cx - r, cy - r, cx + r, cy - r, w, k), stroke(cx + r, cy - r, cx + r, cy + r, w, k);
            stroke(cx + r, cy + r, cx - r, cy + r, w, k), stroke(cx - r, cy + r, cx - r, cy - r, w, k);
            break;
        case 1: {
            float t = cy - h * 0.40f, b = cy + h * 0.30f, s2 = h * 0.42f;
            stroke(cx, t, cx + s2, b, w, k), stroke(cx + s2, b, cx - s2, b, w, k), stroke(cx - s2, b, cx, t, w, k);
            break;
        }
        case 2:
            stroke(cx - r, cy - r, cx + r, cy + r, w, k), stroke(cx + r, cy - r, cx - r, cy + r, w, k);
            break;
        default:
            for (i = 0; i < 20; i++) {
                float a0 = (float)i * 6.2831853f / 20, a1 = (float)(i + 1) * 6.2831853f / 20;
                stroke(cx + cosf(a0) * r, cy + sinf(a0) * r, cx + cosf(a1) * r, cy + sinf(a1) * r, w * 0.85f, k);
            }
            break;
        }
    }
}

/* BUTTON CONFIG's handheld console (kc_vita.rgba: Control_schemes_VITA.png's front over back, no words or lines,
   tools/kc_vita_art.py): each source's place on it, and the height its word would like (the picture's dots, as the
   schemes' pictures had them), the words on its left and its right in their order down (KC_MOVE the d-pad, KC_PAUSE
   START; the back panel's halves seen from behind, left for right) */
enum { KC_MOVE = 100, KC_PAUSE };
typedef struct {
    float x, y, want;
    int source;
} KC_LINE;
#define KC_LEFT 3
#define KC_RIGHT 10
static const KC_LINE kc_left[KC_LEFT] = { { 55, 10, 15, PM_L }, { 50, 80, 143, KC_MOVE }, { 150, 315, 313, PM_REAR_R } };
static const KC_LINE kc_right[KC_RIGHT] = {
    { 478, 10, 15, PM_R },      { 457, 82, 35, PM_SQUARE }, { 481, 58, 57, PM_TRIANGLE }, { 504, 82, 82, PM_CIRCLE },
    { 481, 105, 105, PM_CROSS }, { 466, 126, 126, PM_UP },  { 466, 164, 156, PM_DOWN },   { 484, 191, 190, KC_PAUSE },
    { 458, 191, 214, PM_SELECT }, { 380, 315, 316, PM_REAR_L }
};

static const char* kc_word(int side, int source) {
    static const char* const jobs[PM_JOBS] = { "L.PUNCH", "H.PUNCH", "L.KICK", "H.KICK", "PARTNER A", "PARTNER B",
                                               "L.P+H.P", "L.K+H.K", "L.P+L.K", "H.P+H.K", "PARTNER A+B",
                                               "TAUNT" };
    if (source == KC_MOVE) {
        return "MOVE";
    }
    if (source == KC_PAUSE) {
        return "PAUSE";
    }
    return pad_map[side & 1][source] < PM_JOBS ? jobs[pad_map[side & 1][source]] : "OFF";
}

/* a leader: a dark edge under a white line, a dot where it meets its button */
static void kc_lead(float x0, float y0, float x1, float y1, float x2, float y2, float alpha) {
    const unsigned edge = with_alpha(RGBA(15, 10, 35, 255), alpha * 0.8f), white = with_alpha(RGBA(255, 255, 255, 255), alpha);
    int pass;
    for (pass = 0; pass < 2; pass++) {
        float w = pass ? 1.6f : 3.6f;
        unsigned c = pass ? white : edge;
        stroke(x0, y0, x1, y1, w, c);
        stroke(x1, y1, x2, y2, w, c);
        fill(x0 - w, y0 - w, x0 + w, y0 + w, c, c);
    }
}

/* the words of a column spread to at least step apart, each as near the height it would like, inside lo..hi */
static void kc_spread(float* y, int n, float step, float lo, float hi) {
    int i;
    for (i = 0; i < n; i++) {
        if (y[i] < lo + i * step) {
            y[i] = lo + i * step;
        }
        if (i > 0 && y[i] < y[i - 1] + step) {
            y[i] = y[i - 1] + step;
        }
    }
    for (i = n - 1; i >= 0; i--) {
        if (y[i] > hi - (n - 1 - i) * step) {
            y[i] = hi - (n - 1 - i) * step;
        }
        if (i < n - 1 && y[i] > y[i + 1] - step) {
            y[i] = y[i + 1] - step;
        }
    }
}

/* the right column's words' heights for an order of them: each as near its button's wish, spread apart */
static void kc_place(const int* order, float* ly, float ax, float ay, float s, float step, float lo, float hi) {
    int k;
    for (k = 0; k < KC_RIGHT; k++) {
        ly[k] = ay + kc_right[order[k]].want * s;
    }
    kc_spread(ly, KC_RIGHT, step, lo, hi);
}

static int kc_cross(float ax, float ay, float bx, float by, float cx, float cy, float dx, float dy) {
    float d1 = (dx - cx) * (ay - cy) - (dy - cy) * (ax - cx), d2 = (dx - cx) * (by - cy) - (dy - cy) * (bx - cx);
    float d3 = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax), d4 = (bx - ax) * (dy - ay) - (by - ay) * (dx - ax);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

/* how many of the right column's lines (a button to its bend) cross */
static int kc_crossings(const int* order, const float* ly, float ax, float ay, float s, float bend) {
    int i, j, n = 0;
    for (i = 0; i < KC_RIGHT; i++) {
        for (j = i + 1; j < KC_RIGHT; j++) {
            const KC_LINE *a = &kc_right[order[i]], *b = &kc_right[order[j]];
            n += kc_cross(ax + a->x * s, ay + a->y * s, bend, ly[i], ax + b->x * s, ay + b->y * s, bend, ly[j]);
        }
    }
    return n;
}

static void kc_word_at(int side, int source, float x, float cy, int align, float scale, float alpha) {
    const char* w = kc_word(side, source);
    int is_off = w[0] == 'O' && w[1] == 'F';
    unsigned top = is_off ? RGBA(150, 150, 165, 255) : RGBA(255, 255, 255, 255);
    unsigned bottom = is_off ? RGBA(130, 130, 145, 255) : RGBA(205, 215, 240, 255);
    text(w, x, cy - GLYPH * scale * 0.5f, scale, align, with_alpha(top, alpha), with_alpha(bottom, alpha),
         with_alpha(RGBA(15, 10, 35, 255), alpha), 1.5f, 0);
}

/* the console and a side's mapping on it, fitted to x0..x1 by y0..y1 (the screen's): the words in a column each side,
   joined to their buttons by the port's lines. Where that leaves the console small (ASPECT_RATIO=ORIGINAL's 4:3), the
   left's words go over and under it instead (the d-pad's left out) and the console takes the width */
static void kc_diagram(int side, float x0, float x1, float y0, float y1, float alpha) {
    const PIC* pic = &pics[T_KC];
    const float scale = 0.6f, th = GLYPH * scale, step = th + 4.0f, fan = 22.0f, gap = 4.0f;
    float lw = 0.0f, rw = 0.0f, s, ax, ay, aw, ah, ly[KC_RIGHT];
    int i, narrow;
    if (pic->tex == 0) {
        return;     /* the words with the picture, not before it */
    }
    for (i = 0; i < KC_LEFT; i++) {
        float w = text_width(kc_word(side, kc_left[i].source), scale);
        lw = w > lw ? w : lw;
    }
    for (i = 0; i < KC_RIGHT; i++) {
        float w = text_width(kc_word(side, kc_right[i].source), scale);
        rw = w > rw ? w : rw;
    }
    s = (x1 - x0 - lw - rw - 2.0f * (fan + gap)) / KC_ART_W;
    narrow = s < 0.4f;
    if (narrow) {
        /* the 4:3's: the console nearer its box (16 pixels clear of it) and its right words to 12 pixels inside the
           border, as large as that lets it */
        x0 -= 15.0f, x1 += 18.0f;
        s = (x1 - x0 - rw - fan - gap) / KC_ART_W;
        if (s * KC_ART_H > y1 - y0 - 2.0f * step) {
            s = (y1 - y0 - 2.0f * step) / KC_ART_H;
        }
    } else if (s * KC_ART_H > y1 - y0) {
        s = (y1 - y0) / KC_ART_H;
    }
    aw = KC_ART_W * s, ah = KC_ART_H * s;
    if (narrow) {
        ax = x0 + (x1 - x0 - (aw + fan + gap + rw)) * 0.5f;
    } else {
        ax = x0 + (x1 - x0 - (lw + rw + 2.0f * (fan + gap) + aw)) * 0.5f + lw + fan + gap;
    }
    ay = y0 + (y1 - y0 - ah) * 0.5f;
    quad(T_KC, ax, ay, ax + aw, ay + ah, 0, 0, KC_ART_W, KC_ART_H, with_alpha(RGBA(255, 255, 255, 255), alpha),
         with_alpha(RGBA(255, 255, 255, 255), alpha));
    /* the right's column: its words in the order whose lines cross least (from their buttons' heights down, neighbours
       swapped while that crosses fewer) */
    {
        int order[KC_RIGHT], k, better = 1, tries;
        float ex = ax + aw + fan, bend = ex - fan * 0.45f;
        for (i = 0; i < KC_RIGHT; i++) {
            order[i] = i;
        }
        for (i = 1; i < KC_RIGHT; i++) {
            for (k = i; k > 0 && kc_right[order[k]].y < kc_right[order[k - 1]].y; k--) {
                int t = order[k];
                order[k] = order[k - 1], order[k - 1] = t;
            }
        }
        kc_place(order, ly, ax, ay, s, step, y0 + th * 0.5f, y1 - th * 0.5f);
        for (tries = 0; better && tries < 12; tries++) {
            int now = kc_crossings(order, ly, ax, ay, s, bend);
            better = 0;
            for (k = 0; k + 1 < KC_RIGHT; k++) {
                float ly2[KC_RIGHT];
                int t = order[k], n2;
                order[k] = order[k + 1], order[k + 1] = t;
                kc_place(order, ly2, ax, ay, s, step, y0 + th * 0.5f, y1 - th * 0.5f);
                n2 = kc_crossings(order, ly2, ax, ay, s, bend);
                if (n2 < now) {
                    memcpy(ly, ly2, sizeof ly2);
                    now = n2, better = 1;
                } else {
                    order[k + 1] = order[k], order[k] = t;
                }
            }
        }
        for (k = 0; k < KC_RIGHT; k++) {
            const KC_LINE* l = &kc_right[order[k]];
            kc_lead(ax + l->x * s, ay + l->y * s, bend, ly[k], ex, ly[k], alpha);
            kc_word_at(side, l->source, ex + gap, ly[k], LEFT, scale, alpha);
        }
    }
    /* the left's: a column, or over and under the console */
    if (!narrow) {
        for (i = 0; i < KC_LEFT; i++) {
            ly[i] = ay + kc_left[i].want * s;
        }
        kc_spread(ly, KC_LEFT, step, y0 + th * 0.5f, y1 - th * 0.5f);
        for (i = 0; i < KC_LEFT; i++) {
            float bx = ax + kc_left[i].x * s, by = ay + kc_left[i].y * s, ex = ax - fan;
            kc_lead(bx, by, ex + fan * 0.45f, ly[i], ex, ly[i], alpha);
            kc_word_at(side, kc_left[i].source, ex - gap, ly[i], RIGHT, scale, alpha);
        }
    } else {
        const KC_LINE* l = &kc_left[0];     /* L, over the console's top left */
        float bx = ax + l->x * s, by = ay + l->y * s, wy = ay - step * 0.75f;
        kc_lead(bx, by, bx, wy + th * 0.5f, bx, wy + th * 0.5f, alpha);
        kc_word_at(side, l->source, bx - th * 0.3f, wy - 1.0f, LEFT, scale, alpha);
        l = &kc_left[2];                    /* the back's right half, under the console */
        bx = ax + l->x * s, by = ay + l->y * s, wy = ay + ah + step * 0.75f;
        kc_lead(bx, by, bx, wy - th * 0.5f, bx, wy - th * 0.5f, alpha);
        kc_word_at(side, l->source, bx - th * 0.3f, wy + 1.0f, LEFT, scale, alpha);
    }
}

void mg_game_flush(void) {
    draw2d_flush();
}

/* the render thread's, before the game's items: BUTTON CONFIG's console's texture made (its pixels read at start-up,
   kc_preload), so it is there on the page's first frame */
void mg_game_service(void) {
    if (pics[T_KC].tex == 0 && pics[T_KC].px != NULL) {
        pics[T_KC].tex = rd_vgl_2d_texture(pics[T_KC].px, pics[T_KC].w, pics[T_KC].h, 1);
    }
}

const char* vita_setup_help(int line, int value);   /* below */
const char* vita_setup_label(int line);

void mg_game_item(const RD_GAME_ITEM* it, float x, float y, float h) {
    int lit = it->arg & 1;
    float a = it->a;
    if (pics[T_FONT].tex == 0 && it->kind != RD_GI_GLYPH && it->kind != RD_GI_PIC) {
        if (pics[T_FONT].px == NULL) {
            return;
        }
        pics[T_FONT].tex = rd_vgl_2d_texture(pics[T_FONT].px, pics[T_FONT].w, pics[T_FONT].h, 1);
    }
    switch (it->kind) {
    case RD_GI_LABEL:   /* OPTION's VITA CONFIG.: as its other lines' words, the disc's white tinted, a unit their
                           line (GAME OPTION's and BUTTON CONFIG.'s size there: a texel 1.03 of the game's dots) */
    {
        /* BUTTON CONFIG.'s letters at its size (its line's unit 24 texels: the capitals' 15.33 rows), spaced as the
           disc's: V I T A as CONFIG's and DATA's letters, BUTTON CONFIG.'s space (N to C: 17.3 texels), its dot 4.3
           after G */
        static const float kern[6] = { 2.0f, 2.0f, 1.0f, 0.0f, 0.0f, 4.3f };
        float drawn = 0.0f;
        if (strcmp(it->s, "VITA CONFIG.") == 0) {
            df_space = 17.3f, df_kern = kern;
            drawn = disc_text(DF_COND, "VITA #.", x, y, h * 15.33f / 24.0f, CENTRE, with_alpha(RGBA(255, 150, 0, 255), a),
                              with_alpha(RGBA(255, 150, 0, 255), a), with_alpha(RGBA(0, 0, 0, 255), a), 3);
            df_space = 0.0f, df_kern = NULL;
        }
        if (drawn == 0.0f) {
            df_space = PILL_SPACE;
            drawn = disc_text(DF_BOLD, it->s, x, y, h * 0.763f, CENTRE, with_alpha(RGBA(255, 150, 0, 255), a),
                              with_alpha(RGBA(255, 150, 0, 255), a), with_alpha(RGBA(0, 0, 0, 255), a), 3);
            df_space = 0.0f;
        }
        if (drawn == 0.0f) {
            heavy_text(it->s, x, y, h, CENTRE, with_alpha(RGBA(255, 240, 110, 255), a),
                       with_alpha(RGBA(255, 135, 0, 255), a), with_alpha(RGBA(50, 15, 5, 255), a));
        }
        break;
    }
    case RD_GI_ROW:     /* as the disc's VIBRATE and COMMAND */
        word_text(DF_BOLD, it->s, x, y, h, LEFT, with_alpha(dim(RGBA(255, 90, 235, 255), lit), a),
                  with_alpha(dim(RGBA(225, 0, 165, 255), lit), a), with_alpha(RGBA(45, 0, 40, 255), a), 2);
        break;
    case RD_GI_VALUE:   /* as the jobs' words on their pills */
        word_text(DF_BOLD, it->s, x, y, h, CENTRE, with_alpha(dim(RGBA(255, 255, 255, 255), lit), a),
                  with_alpha(dim(RGBA(225, 225, 235, 255), lit), a), with_alpha(RGBA(0, 0, 70, 255), a), 2);
        break;
    case RD_GI_KEY:     /* as the disc's X, Y, A, B, L and R: lit white to cyan, else blue to purple */
        word_text(DF_BOLD, it->s, x, y, h, CENTRE, with_alpha(lit ? RGBA(235, 250, 255, 255) : RGBA(70, 110, 210, 255), a),
                  with_alpha(lit ? RGBA(0, 180, 240, 255) : RGBA(150, 60, 190, 255), a), with_alpha(RGBA(20, 10, 40, 255), a),
                  2);
        break;
    case RD_GI_GLYPH:
        glyph(it->arg & 3, x, y, h, (it->arg & 16) != 0, a);
        break;
    case RD_GI_ARROW: { /* a pill's arrow, as the disc's: a dark edge, its tone, lit cyan */
        int tone = it->arg >> 2;
        float s2 = (it->arg & 2) ? 1.0f : -1.0f, hw = h * 0.36f, hh = h * 0.5f, e = h * 0.12f;
        unsigned c, edge = with_alpha(RGBA(20, 10, 40, 255), a);
        if (lit) {
            c = RGBA(90, 215, 255, 255);
        } else if (tone >= 16) {
            c = RGBA(200, 0, 150, 255);
        } else {
            float t = (float)tone / 15.0f;
            c = RGBA((unsigned)(70 + 90 * t), (unsigned)(110 - 50 * t), (unsigned)(215 - 25 * t), 255);
        }
        c = with_alpha(c, a);
        tri(x + s2 * (hw + e * 1.4f), y, x - s2 * (hw + e * 0.6f), y - hh - e, x - s2 * (hw + e * 0.6f), y + hh + e, edge);
        tri(x + s2 * hw, y, x - s2 * hw, y - hh, x - s2 * hw, y + hh, c);
        break;
    }
    case RD_GI_DIAGRAM: /* a handheld's console and a side's mapping, from x to the picture's right end */
        kc_diagram(it->arg, x, rd_vgl_view_right() - 30.0f, y, y + h, a);   /* clear of the screen's edge or the 4:3's borders */
        break;
    case RD_GI_TITLE:   /* as the disc's DISPLAY ADJUST; greyed (arg 2) when it can't be set */
    case RD_GI_NUMBER:  /* as the disc's yellow digits */
        if (it->arg & 2) {
            word_text(DF_BOLD, it->s, x, y, h, CENTRE, with_alpha(RGBA(165, 160, 175, 255), a),
                      with_alpha(RGBA(110, 105, 125, 255), a), with_alpha(RGBA(30, 25, 40, 255), a), 2);
        } else if (it->kind == RD_GI_TITLE) {
            word_text(DF_BOLD, it->s, x, y, h, CENTRE, with_alpha(dim(RGBA(255, 160, 245, 255), lit), a),
                      with_alpha(dim(RGBA(235, 50, 205, 255), lit), a), with_alpha(RGBA(55, 0, 50, 255), a), 2);
        } else {
            word_text(DF_BOLD, it->s, x, y, h, CENTRE, with_alpha(dim(RGBA(255, 255, 140, 255), lit), a),
                      with_alpha(dim(RGBA(255, 205, 0, 255), lit), a), with_alpha(RGBA(50, 25, 0, 255), a), 2);
        }
        break;
    case RD_GI_HELP: {  /* a DISPLAY FILTERS value's help, as small as fits the view */
        const char* help = it->arg >= 0 && it->arg < RD_CRT_KINDS ? options[O_CRT].help[it->arg] : "";
        float right = rd_vgl_view_right(), left = 2.0f * x - right, sc = h / GLYPH, w = text_width(help, 1.0f);
        if (w * sc > right - left - 40.0f && w > 0) {
            sc = (right - left - 40.0f) / w;
        }
        text(help, (float)(int)(x - text_width(help, sc) * 0.5f), (float)(int)(y - GLYPH * sc * 0.5f), sc, LEFT,
             with_alpha(RGBA(255, 255, 255, 255), a), with_alpha(RGBA(215, 220, 235, 255), a),
             with_alpha(RGBA(0, 0, 0, 200), a), 1.0f, 0);
        break;
    }
    case RD_GI_HEADLINE: {  /* a headline's word, as the disc's GAME OPTION: yellow on black, turned arg degrees */
        turn((float)it->arg, x, y);
        /* the disc's letters, h screen dots a texel; else the port's font */
        if (disc_text(DF_BOLD, it->s, x, y, 16.0f * h, CENTRE, with_alpha(RGBA(255, 255, 0, 255), a),
                      with_alpha(RGBA(255, 255, 0, 255), a), with_alpha(RGBA(0, 0, 0, 255), a), 3) == 0.0f) {
            heavy_text(it->s, x, y, h * 20.0f, CENTRE, with_alpha(RGBA(255, 255, 90, 255), a),
                       with_alpha(RGBA(255, 220, 0, 255), a), with_alpha(RGBA(10, 5, 20, 255), a));
        }
        turn(0.0f, 0.0f, 0.0f);
        break;
    }
    case RD_GI_OPTLABEL: {  /* a line's name on its pill, as the disc's DIFFICULTY, TIME, DAMAGE...: cyan under the
                               cursor, else its tone (arg >> 2: blue, purple, magenta, crimson; 4 greyed) */
        static const unsigned tones[5][2] = {
            { RGBA(150, 150, 255, 255), RGBA(70, 70, 225, 255) }, { RGBA(215, 130, 255, 255), RGBA(150, 45, 215, 255) },
            { RGBA(255, 120, 240, 255), RGBA(205, 25, 185, 255) }, { RGBA(255, 90, 140, 255), RGBA(190, 10, 70, 255) },
            { RGBA(170, 165, 180, 255), RGBA(115, 110, 130, 255) } };
        int tone = (it->arg >> 2 & 7) % 5;
        const char* name = it->s[0] != 0 ? it->s : vita_setup_label((it->arg >> 5) - 1);  /* past the item's 15 letters */
        unsigned top = lit ? RGBA(205, 250, 255, 255) : tones[tone][0], bottom = lit ? RGBA(0, 195, 245, 255) : tones[tone][1];
        word_text(DF_BOLD, name, x, y, h, CENTRE, with_alpha(top, a), with_alpha(bottom, a),
                  with_alpha(lit ? RGBA(255, 250, 200, 255) : RGBA(235, 225, 245, 255), a), 2);
        break;
    }
    case RD_GI_OPTVALUE: {  /* a value in its black box, as the disc's FREE / TURBO: the chosen one cyan (dimmer off the
                               cursor's line, arg 1), the others dark grey, "/" light grey; greyed (4) */
        unsigned top, bottom;
        if (it->arg & 4) {
            top = RGBA(120, 118, 128, 255), bottom = RGBA(85, 82, 95, 255);
        } else if (it->s[0] == '/' && it->s[1] == 0) {
            top = RGBA(215, 215, 220, 255), bottom = RGBA(170, 170, 178, 255);
        } else if (it->arg & 2) {
            top = dim(RGBA(150, 255, 255, 255), lit), bottom = dim(RGBA(0, 200, 205, 255), lit);
        } else {
            top = RGBA(100, 100, 106, 255), bottom = RGBA(62, 62, 68, 255);
        }
        word_text(DF_THIN, it->s, x, y, h, CENTRE, with_alpha(top, a), with_alpha(bottom, a),
                  with_alpha(RGBA(0, 0, 0, 255), a), 0);
        break;
    }
    case RD_GI_CAPTION: {   /* VITA CONFIG.'s line's help (arg: its width in 8 game dots << 8 (0: 410, clear of the
                               logo) | its line << 4 | its value), wrapped from x (its left), from y (its top) down, h a
                               line; the Dreamcast's own letters (S24RM04), as the card window's messages */
        const char* help = vita_setup_help(it->arg >> 4 & 15, it->arg & 15);
        float sc = h / GLYPH, width = (it->arg >> 8 ? (float)(it->arg >> 8) * 8.0f : 410.0f) * h / it->h;
        text_wrapped(help, (float)(int)x, (float)(int)y, width, sc, (float)(int)(h * 1.15f + 0.5f),
                     with_alpha(RGBA(255, 255, 255, 255), a), with_alpha(RGBA(20, 0, 30, 230), a), 1.0f);
        break;
    }
    case RD_GI_BAND: {  /* across the view, about its middle (x), h tall: dark, a thin violet edge */
        float right = rd_vgl_view_right(), left = 2.0f * x - right;
        fill(left, y - h * 0.5f, right, y + h * 0.5f, with_alpha(RGBA(20, 5, 45, 200), a), with_alpha(RGBA(40, 10, 80, 215), a));
        fill(left, y - h * 0.5f, right, y - h * 0.5f + 2.0f, with_alpha(RGBA(240, 110, 230, 255), a),
             with_alpha(RGBA(240, 110, 230, 255), a));
        fill(left, y + h * 0.5f - 2.0f, right, y + h * 0.5f, with_alpha(RGBA(240, 110, 230, 255), a),
             with_alpha(RGBA(240, 110, 230, 255), a));
        break;
    }
    }
}

/* the same, from x to its right (align 0) or ending at x (align 2) */
void mg_hud_text_side(const char* s, float x, float cy, float scale, float width, int align) {
    float w = text_width(s, 1.0f);
    if (pics[T_FONT].tex == 0) {
        if (pics[T_FONT].px == NULL) {
            return;
        }
        pics[T_FONT].tex = rd_vgl_2d_texture(pics[T_FONT].px, pics[T_FONT].w, pics[T_FONT].h, 1);
    }
    if (w * scale > width && w > 0) {
        scale = width / w;
    }
    if (align == RIGHT) {
        x -= text_width(s, scale);
    }
    x = (float)(int)(x + 0.5f);
    cy = (float)(int)(cy - GLYPH * scale * 0.5f + 0.5f);
    text(s, x, cy, scale, LEFT, RGBA(255, 255, 255, 255), RGBA(215, 220, 235, 255), RGBA(0, 0, 0, 200), 1.0f, 0);
}

/* a menu's word in the disc's letters (BOLD, its pills' black edge), its capitals cap dots tall about cy; 0 when it
   can't (the caller's mg_text then) */
float mg_word(const char* s, float x, float cy, float cap, int align, unsigned top, unsigned bottom) {
    float w;
    df_space = MENU_SPACE;
    w = disc_text(DF_BOLD, s, x, cy, cap, align, top, bottom, RGBA(0, 0, 0, 255), 3);
    df_space = 0.0f;
    return w;
}

float mg_word_edge(const char* s, float x, float cy, float cap, int align, unsigned top, unsigned bottom, unsigned edge,
                   int edge_r) {
    float w;
    df_space = MENU_SPACE;
    w = disc_text(DF_BOLD, s, x, cy, cap, align, top, bottom, edge, edge_r);
    df_space = 0.0f;
    return w;
}

float mg_word_width(const char* s, float cap) {
    float w = -1.0f;
    df_space = MENU_SPACE;
    if (pics[T_TITLE].px != NULL) {
        w = disc_width(DF_BOLD, s, cap);
    }
    df_space = 0.0f;
    return w;
}

float mg_text_width(const char* s, float scale) {
    return text_width(s, scale);
}

int mg_text_wrapped(const char* s, float x, float y, float width, float scale, float step, unsigned c, unsigned edge,
                    float e) {
    int n;
    wrap_bold = 1;
    n = text_wrapped(s, x, y, width, scale, step, c, edge, e);
    wrap_bold = 0;
    return n;
}

void mg_hint(const char* const* parts, int n, float x, float cy) {
    hint(parts, n, x, cy);
}

float mg_hint_width(const char* const* parts, int n) {
    return hint_width(parts, n);
}

void mg_fill(float x0, float y0, float x1, float y1, unsigned top, unsigned bottom) {
    fill(x0, y0, x1, y1, top, bottom);
}

void mg_frame_rect(float x0, float y0, float x1, float y1, float t, unsigned c) {
    frame_rect(x0, y0, x1, y1, t, c);
}

int mg_tapped(float* x, float* y) {
    return tapped(x, y);
}

unsigned mg_buttons(void) {
    return buttons();
}

/* ---- OPTION's DISPLAY (game/display_glue.c): ASPECT RATIO and DISPLAY FILTERS while the game runs, the environment's
   (the renderer reads them again at its next frame), env.txt written as the page closes ---- */

static int display_changed;

/* 0: ASPECT RATIO (WIDE, ORIGINAL, STRETCHED), 1: DISPLAY FILTERS (rd_vgl_crt_env's order), 2: BORDERS (ARTWORK 1,
   ARTWORK 2, ARTWORK 3, NONE: border_env's 1, 2, 3, 0) */
static const char* display_env(int which) {
    return which == 2 ? "BORDERS" : which ? "CRT_FILTER" : "ASPECT_RATIO";
}

static const char* display_value(int which, int i) {
    return which == 2 ? border_env[(i + 1) % BORDER_KINDS] : which ? rd_vgl_crt_env[i] : aspect_names[i];
}

int vita_display_count(int which) {
    return which == 1 ? RD_CRT_KINDS : which == 2 ? BORDER_KINDS : ASPECT_KINDS;
}

int vita_display_get(int which) {
    const char* v = getenv(display_env(which));
    int i;
    for (i = 0; v != NULL && i < vita_display_count(which); i++) {
        if (strcasecmp(v, display_value(which, i)) == 0) {
            return i;
        }
    }
    /* BORDERS' "ARTWORK" of before, or none: ARTWORK 1 */
    return 0;
}

const char* vita_display_name(int which, int value) {
    static const char* const borders[BORDER_KINDS] = { "ARTWORK 1", "ARTWORK 2", "ARTWORK 3", "NONE" };
    return which == 2 ? borders[value] : options[which ? O_CRT : O_ASPECT].values[value];
}

void vita_display_set(int which, int value) {
    if (value < 0 || value >= vita_display_count(which) || value == vita_display_get(which)) {
        return;
    }
    setenv(display_env(which), display_value(which, value), 1);
    if (which == 2) {
        m.borders = (value + 1) % BORDER_KINDS;
    } else {
        m.value[which ? O_CRT : O_ASPECT] = value;
    }
    display_changed = 1;
    rd_vgl_display_apply();
}

/* the page closed: env.txt written (by the card's writer, the game never waiting) when a setting changed */
void vita_display_save(void) {
    if (display_changed) {
        display_changed = 0;
        host_log("menu: DISPLAY: ASPECT_RATIO=%s BORDERS=%s CRT_FILTER=%s", getenv("ASPECT_RATIO"), getenv("BORDERS"),
                 getenv("CRT_FILTER"));
        vita_env_rewrite();
    }
}

/* ---- OPTION's VITA CONFIG. page (game/vitacfg_glue.c): GAME SETUP's settings that no other page of the game has,
   in GAME OPTION's look: SECRET FACTOR, PRESET, DEBUG OPTIONS, MODS (ux0:data/mvc_2/mods, read from the next start:
   dc_mods.c), REMATCH (VERSUS', at once) and, on its second page, the MOD TOOL's glitch mods each on its line (at
   once). Chosen on the page, set all at once as it closes, env.txt written then */

enum { S_SECRET, S_PRESET, S_DEBUG, S_MODS, S_REMATCH, S_GUILE, S_GAMBIT, S_JUGGERNAUT, S_RUBY, SETUP_LINES };
static const char* const setup_label[SETUP_LINES] = { "SECRET FACTOR", "PRESET", "DEBUG OPTIONS", "MODS", "REMATCH",
                                                      "GUILE HYPER", "GAMBIT STRIKE", "JUGGERNAUT FLASHING",
                                                      "RUBY GHOST" };
static const int setup_option[SETUP_LINES] = { O_SECRET, O_PRESET, O_DEBUG, -1, -1, -1, -1, -1, -1 };
static const char* const mods_names[2] = { "OFF", "ON" };
static const char* const mods_help[2] = {
    "The game as it is on the disc: nothing read from ux0:/data/mvc_2/mods.",
    "The files in ux0:/data/mvc_2/mods take the place of the disc's." };
static const char* const rematch_help[2] = {
    "VERSUS as on the disc: back to the select after each match, the loser's wins back to 0.",
    "After a VERSUS match each side picks KEEP TEAM or CHANGE TEAM, and the wins add up. Online too, when both have it." };
/* what each glitch mod does (the second page's box, whatever its value) */
static const char* const glitch_help[GLITCHES] = {
    "Restores the arcade's Guile glitch, his team hyper keeps the strength of the attack it came from.",
    "Fixes Cajun Strike glitch, off the wall, the strike reads the stick and buttons as they are.",
    "Fixes a bug where the power-up flashing would turn off even if it was still on, also works with the glitch",
    "Fixes the persistent ghost after performing an Assist 2 snapback" };
static int setup_mods, setup_rematch, setup_glitch[GLITCHES], setup_scheme_was, setup_stick_was, setup_changed;

/* a glitch mod's line: its GLITCH_* (-1 none) */
static int glitch_line(int line) {
    return line >= S_GUILE && line <= S_RUBY ? line - S_GUILE : -1;
}

/* MODS, REMATCH and the glitch mods: an ON / OFF of the port's own */
static int own_line(int line) {
    return line == S_MODS || line == S_REMATCH || glitch_line(line) >= 0;
}

int vita_setup_lines(void) {
    return SETUP_LINES;
}

const char* vita_setup_label(int line) {
    return line >= 0 && line < SETUP_LINES ? setup_label[line] : "";
}

int vita_setup_count(int line) {
    return own_line(line) ? 2 : line >= 0 && line < SETUP_LINES ? options[setup_option[line]].count : 0;
}

int vita_setup_get(int line) {
    return line == S_MODS      ? setup_mods
           : line == S_REMATCH ? setup_rematch
           : glitch_line(line) >= 0 ? setup_glitch[glitch_line(line)]
           : line >= 0 && line < SETUP_LINES ? m.value[setup_option[line]]
                                             : 0;
}

const char* vita_setup_name(int line, int value) {
    if (value < 0 || value >= vita_setup_count(line)) {
        return "";
    }
    return own_line(line) ? mods_names[value] : options[setup_option[line]].values[value];
}

/* a line that can't be changed here: none now (RIGHT ANALOG STICK, a PS TV's always on, left to the settings menu) */
int vita_setup_fixed(int line) {
    (void)line;
    return 0;
}

/* the help under the page: the cursor's line's value's (5 DEFAULT SETTINGS, 6 EXIT) */
const char* vita_setup_help(int line, int value) {
    if (line == 15) {   /* the notice by MODS' values: MODS changed */
        return "Restart needed!";
    }
    if (line == SETUP_LINES) {
        return "SECRET FACTOR, PRESET, DEBUG OPTIONS, MODS, REMATCH and the glitch mods back to how they first were.";
    }
    if (line > SETUP_LINES) {
        return "Back to OPTION MODE: these settings set and kept in env.txt.";
    }
    if (value < 0 || value >= vita_setup_count(line)) {
        return "";
    }
    return line == S_MODS      ? mods_help[value]
           : line == S_REMATCH ? rematch_help[value]
           : glitch_line(line) >= 0 ? glitch_help[glitch_line(line)]
                               : options[setup_option[line]].help[value];
}

void vita_setup_set(int line, int value) {
    if (vita_setup_fixed(line) || value < 0 || value >= vita_setup_count(line) || value == vita_setup_get(line)) {
        return;
    }
    if (line == S_MODS) {
        setup_mods = value;
    } else if (line == S_REMATCH) {
        setup_rematch = value;
    } else if (glitch_line(line) >= 0) {
        setup_glitch[glitch_line(line)] = value;
    } else {
        m.value[setup_option[line]] = value;
    }
    setup_changed = 1;
}

/* the shoulder buttons pressed since the last frame: -1 L (the first page), 1 R (the second), 0 neither; the console's
   own (the game's L and R may be its assists) */
int vita_setup_shoulder(void) {
    static uint32_t held;
    uint32_t now = buttons(), on = now & ~held;
    held = now;
    if (on & (SCE_CTRL_LTRIGGER | SCE_CTRL_L1)) {
        return -1;
    }
    return on & (SCE_CTRL_RTRIGGER | SCE_CTRL_R1) ? 1 : 0;
}

/* the page opened: the settings as env.txt has them (font for the words' widths loaded by OPTION's menu) */
void vita_setup_open(void) {
    const char* v = getenv("MODS");
    from_env();
    setup_mods = v != NULL && strcasecmp(v, "ON") == 0;
    v = getenv("REMATCH");
    setup_rematch = v == NULL || strcasecmp(v, "OFF") != 0;    /* ON by default */
    for (int i = 0; i < GLITCHES; i++) {
        setup_glitch[i] = dc_glitch_env(i);     /* ON by default */
    }
    setup_scheme_was = m.scheme, setup_stick_was = m.value[O_STICK];
    setup_changed = 0;
    title_load_start();     /* the headline's letters (begun with OPTION's menu: ready by now) */
    host_log("menu: VITA CONFIG. opened");
}

/* DEFAULT SETTINGS: as a first start has them */
void vita_setup_default(void) {
    vita_setup_set(S_SECRET, 0);
    vita_setup_set(S_PRESET, vita_pstv() ? 2 : 1);
    vita_setup_set(S_DEBUG, 0);
    vita_setup_set(S_MODS, 0);
    vita_setup_set(S_REMATCH, 1);
    vita_setup_set(S_GUILE, 1);
    vita_setup_set(S_GAMBIT, 1);
    vita_setup_set(S_JUGGERNAUT, 1);
}

/* the page closed: what changed set at once, as the settings menu's START does, and env.txt written */
void vita_setup_close(void) {
    if (!setup_changed) {
        host_log("menu: VITA CONFIG. closed, nothing changed");
        return;
    }
    setup_changed = 0;
    to_env();
    setenv("MODS", setup_mods ? "ON" : "OFF", 1);
    setenv("REMATCH", setup_rematch ? "ON" : "OFF", 1);
    dc_rematch_set(setup_rematch);
    for (int i = 0; i < GLITCHES; i++) {
        setenv(dc_glitch_name(i), setup_glitch[i] ? "ON" : "OFF", 1);
        dc_glitch_set(i, setup_glitch[i]);
    }
    unsetenv("GLITCH_MODS");
    controls_after(setup_scheme_was, setup_stick_was);
    vita_clocks_apply();
    vita_debug_set(m.value[O_DEBUG]);
    host_unlock = m.value[O_SECRET];
    if (host_unlock) {
        vita_trophy_off();
    }
    host_log("menu: VITA CONFIG. closed: SECRET_FACTOR=%s PRESET=%s DEBUG_OPTIONS=%s MODS=%s REMATCH=%s GLITCH_GUILE=%s "
             "GLITCH_GAMBIT=%s GLITCH_JUGGERNAUT=%s GLITCH_RUBY=%s", getenv("SECRET_FACTOR"), getenv("PRESET"), getenv("DEBUG_OPTIONS"),
             getenv("MODS"), getenv("REMATCH"), getenv("GLITCH_GUILE"), getenv("GLITCH_GAMBIT"),
             getenv("GLITCH_JUGGERNAUT"), getenv("GLITCH_RUBY"));
    vita_env_rewrite();
}

/* a word's width in the game's dots, as RD_GI_OPTLABEL and RD_GI_OPTVALUE draw it height tall */
float vita_word_width(const char* s, float height) {
    float scale = height / GLYPH * 0.82f, w = disc_width(DF_BOLD, s, height * CAPK);
    return w >= 0.0f ? w : text_width(s, scale) + 2.0f * scale;
}

/* a value's (the disc's THIN letters) */
float vita_value_width(const char* s, float height) {
    float scale = height / GLYPH * 0.82f, w = disc_width(DF_THIN, s, height * CAPK);
    return w >= 0.0f ? w : text_width(s, scale) + 2.0f * scale;
}

/* ---- the disc's message letters drawn (T_MSG: msg_cut): s at x, its capitals' middle at cy, scale the texels' size
   (the game's "Save complete." 1.25 on the screen); a letter the disc hasn't in the port's font, black with a white
   edge, as big. Every cell first, then every core in ink over them ---- */
#define MSG_FB_K (13.0f / 17.0f)    /* the port's font's scale for the disc's capitals' 13 texels */

static int msg_find(int c) {
    int k;
    for (k = 0; k < MSG_N; k++) {
        if (msg_glyphs[k].c == c) {
            return k;
        }
    }
    return -1;
}

static float msg_advance(int c, float scale, int* k) {
    char one[2] = { (char)c, 0 };
    *k = c == ' ' ? -1 : msg_find(c);
    if (c == ' ') {
        return MSG_SPACE * scale;
    }
    if (*k < 0 || pics[T_MSG].px == NULL) {
        return text_width(one, scale * MSG_FB_K);
    }
    return (float)(msg_glyphs[*k].e - msg_glyphs[*k].s + 1) * scale;
}

float mg_msg_width(const char* s, float scale) {
    float w = 0;
    int k;
    for (; *s != 0; s++) {
        w += msg_advance((unsigned char)*s, scale, &k) + (s[1] != 0 ? MSG_GAP * scale : 0.0f);
    }
    return w;
}

void mg_msg(const char* s, float x, float cy, float scale, int align, unsigned ink) {
    RD2D_VTX v[6 * 48];
    const unsigned white = RGBA(255, 255, 255, 255);
    const char* p;
    int pass;
    float w = mg_msg_width(s, scale);
    if (pics[T_MSG].px != NULL && pics[T_MSG].tex == 0) {
        pics[T_MSG].tex = rd_vgl_2d_texture(pics[T_MSG].px, pics[T_MSG].w, pics[T_MSG].h, 1);
    }
    x -= align == CENTRE ? w * 0.5f : align == RIGHT ? w : 0.0f;
    x = floorf(x + 0.5f);
    for (pass = 0; pass < 3; pass++) {
        float pen = x;
        int n = 0;
        for (p = s; *p != 0; p++) {
            int k;
            float a = msg_advance((unsigned char)*p, scale, &k);
            if (pass < 2 && k >= 0 && pics[T_MSG].tex != 0) {
                const MGLYPH* g = &msg_glyphs[k];
                float top = cy - 9.5f * scale, sy = (float)msg_y[k] + (pass ? MSG_CORES : 0);
                if (n + 6 > (int)(sizeof v / sizeof v[0])) {
                    draw2d(pics[T_MSG].tex, v, n);
                    n = 0;
                }
                n += quad_at(v + n, T_MSG, pen - 2 * scale, top, pen + (float)(g->e - g->s + 3) * scale,
                             top + MSG_CELL * scale, (float)msg_x[k], sy, (float)msg_x[k] + (float)(g->e - g->s + 5),
                             sy + MSG_CELL, pass ? ink : white, pass ? ink : white);
            } else if (pass == 2 && k < 0 && *p != ' ') {
                char one[2] = { *p, 0 };
                text(one, pen, cy - GLYPH * scale * MSG_FB_K * 0.5f, scale * MSG_FB_K, LEFT, ink, ink, white, 1.5f, 1);
            }
            pen += a + MSG_GAP * scale;
        }
        if (n > 0) {
            draw2d(pics[T_MSG].tex, v, n);
        }
    }
}

/* s in lines no wider than width, the first's capitals' middle at cy, step apart; the lines' count */
int mg_msg_wrapped(const char* s, float x, float cy, float width, float scale, float step, int align, unsigned ink) {
    char line[200];
    int lines = 0;
    while (*s != 0) {
        int n = 0, cut = 0;
        while (s[n] != 0 && n < (int)sizeof line - 1) {
            memcpy(line, s, (size_t)n + 1);
            line[n + 1] = 0;
            if (mg_msg_width(line, scale) > width) {
                break;
            }
            if (s[n] == ' ') {
                cut = n;
            }
            n++;
        }
        if (s[n] != 0 && cut > 0) {
            n = cut;
        }
        if (n == 0) {
            n = 1;
        }
        memcpy(line, s, (size_t)n);
        line[n] = 0;
        mg_msg(line, x, cy + lines * step, scale, align, ink);
        lines++;
        s += n;
        while (*s == ' ') {
            s++;
        }
    }
    return lines;
}
