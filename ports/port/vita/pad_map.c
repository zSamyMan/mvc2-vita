/*
 * pad_map.c  The players' controls as the port keeps them (pad_map.h): the schemes' mappings, the settings' lines
 * (BUTTON_MAP and BUTTON_MAP2: a character a source, 0 to 9, A and B the jobs, C none), the bindings made of them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "naomi_host.h"
#include "vita_sys.h"
#include "pad_map.h"

void input_map(int pl, const unsigned char* jobs);     /* input_sdl.c */
void vita_env_rewrite(void);                           /* config_menu.c */

unsigned char pad_map[2][PM_SOURCES];
int pad_scheme[2];

static const char* const scheme_names[PM_SCHEMES] = { "VITA", "PS2", "GRIP", "PSTV" };

/* the schemes (the settings menu's pictures): the face buttons the same in all, square light punch, triangle heavy
   punch, cross light kick, circle heavy kick; a tag is light punch and light kick together (LIGHT, partner 1),
   heavy punch and heavy kick (HEAVY, partner 2): src/pl_com.c's pl_change_ck.
     VITA  L assist 1, R assist 2; the right stick up PUNCH (light and heavy), down KICK
     PS2   L assist 1, the rear's left assist 2, R tags partner 1, the rear's right partner 2; the right stick as VITA's;
           on a PS TV L2 and R2 stand for the rear's left and right
     GRIP  L assist 1, R assist 2; the rear's right PUNCH, its left KICK; the right stick up LIGHT, down HEAVY
     PSTV  (a DualShock) L1 assist 1, R1 assist 2, R2 PUNCH, L2 KICK; the right stick as VITA's */
enum { J_LP, J_HP, J_LK, J_HK, J_A1, J_A2, J_PUNCH, J_KICK, J_LIGHT, J_HEAVY, J_ASSIST, J_START_LK };
#define J_TAUNT J_START_LK  /* START + L.KICK: the taunt, SELECT's in every scheme */
static const unsigned char presets[PM_SCHEMES][PM_SOURCES] = {
    /*            sq    tri   cross circle L     R        rear L  rear R   up       down     L2      R2       SELECT */
    [PM_VITA] = { J_LP, J_HP, J_LK, J_HK, J_A1, J_A2,    PM_OFF, PM_OFF,  J_PUNCH, J_KICK,  PM_OFF, PM_OFF,  J_TAUNT },
    [PM_PS2] = { J_LP, J_HP, J_LK, J_HK, J_A1, J_LIGHT, J_A2,   J_HEAVY, J_PUNCH, J_KICK,  J_A2,   J_HEAVY, J_TAUNT },
    [PM_GRIP] = { J_LP, J_HP, J_LK, J_HK, J_A1, J_A2,    J_KICK, J_PUNCH, J_LIGHT, J_HEAVY, PM_OFF, PM_OFF,  J_TAUNT },
    [PM_PSTV] = { J_LP, J_HP, J_LK, J_HK, J_A1, J_A2,    PM_OFF, PM_OFF,  J_PUNCH, J_KICK,  J_KICK, J_PUNCH, J_TAUNT },
};

const char* pad_map_scheme_name(int scheme) {
    return scheme >= 0 && scheme < PM_SCHEMES ? scheme_names[scheme] : "VITA";
}

int pad_map_schemes(const int** list) {
    static const int handheld[3] = { PM_VITA, PM_PS2, PM_GRIP }, tv[2] = { PM_PSTV, PM_PS2 };
    *list = vita_pstv() ? tv : handheld;
    return vita_pstv() ? 2 : 3;
}

int pad_map_has(int source) {
    if (source == PM_REAR_L || source == PM_REAR_R) {
        return !vita_pstv();
    }
    if (source == PM_L2 || source == PM_R2) {
        return vita_pstv();
    }
    return 1;
}

/* a scheme this console has: its first otherwise */
static int scheme_here(int scheme) {
    const int* list;
    int n = pad_map_schemes(&list), i;
    for (i = 0; i < n; i++) {
        if (list[i] == scheme) {
            return scheme;
        }
    }
    return list[0];
}

void pad_map_preset(int side, int scheme, int right_stick) {
    int s;
    scheme = scheme_here(scheme);
    memcpy(pad_map[side], presets[scheme], PM_SOURCES);
    pad_scheme[side] = scheme;
    if (!right_stick && !vita_pstv()) {
        pad_map[side][PM_UP] = pad_map[side][PM_DOWN] = PM_OFF;   /* a PS TV's always on, as before */
    }
    for (s = 0; s < PM_SOURCES; s++) {
        if (!pad_map_has(s)) {
            pad_map[side][s] = PM_OFF;
        }
    }
}

static int scheme_named(const char* v) {
    int i;
    for (i = 0; v != NULL && i < PM_SCHEMES; i++) {
        if (strcasecmp(v, scheme_names[i]) == 0) {
            return i;
        }
    }
    return -1;
}

/* a mapping's line read: a character a source, each a job (0-9, A, B) or none (C); 0 if it is not one. One written
   before SELECT was a source (12 characters) has SELECT's taunt */
static int map_read(const char* v, unsigned char* out) {
    int i, n;
    if (v == NULL || ((n = (int)strlen(v)) != PM_SOURCES && n != PM_SELECT)) {
        return 0;
    }
    out[PM_SELECT] = J_TAUNT;
    for (i = 0; i < n; i++) {
        int c = v[i];
        int j = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'C' ? c - 'A' + 10 : c >= 'a' && c <= 'c' ? c - 'a' + 10 : -1;
        if (j < 0 || (i < PM_REAR_L && j == PM_OFF)) {
            return 0;   /* the game's own six always have a job */
        }
        out[i] = (unsigned char)j;
    }
    return 1;
}

static void map_write(const unsigned char* map, char* out) {
    int i;
    for (i = 0; i < PM_SOURCES; i++) {
        out[i] = "0123456789ABC"[map[i] <= PM_OFF ? map[i] : PM_OFF];
    }
    out[PM_SOURCES] = 0;
}

void pad_map_load(void) {
    static const char* const map_vars[2] = { "BUTTON_MAP", "BUTTON_MAP2" };
    static const char* const scheme_vars[2] = { "CONTROL_SCHEME", "CONTROL_SCHEME2" };
    const char* stick = getenv("RIGHT_STICK");
    int right_stick = stick == NULL || strcasecmp(stick, "OFF") != 0;
    int side, s;
    for (side = 0; side < 2; side++) {
        int scheme = scheme_named(getenv(scheme_vars[side]));
        unsigned char map[PM_SOURCES];
        if (scheme < 0) {
            scheme = side == 1 ? pad_scheme[0] : -1;
        }
        pad_map_preset(side, scheme < 0 ? PM_VITA : scheme, right_stick);
        if (map_read(getenv(map_vars[side]), map)) {
            for (s = 0; s < PM_SOURCES; s++) {
                pad_map[side][s] = pad_map_has(s) ? map[s] : PM_OFF;
            }
        }
    }
    pad_map_apply();
}

/* the mapping holds in the fights (as the game's own button config did: src/dc/system.c's pl_sw_config, its menus
   read the pad's buttons as they are); the menus, the fights' pause included, have the six buttons as the game's
   and nothing more */
static int mode = -1;   /* the bindings made: 1 the fights', 0 the menus' */

static void bind(int fighting) {
    static const unsigned char menus[PM_SOURCES] = { 0, 1, 2, 3, 4, 5, PM_OFF, PM_OFF, PM_OFF, PM_OFF, PM_OFF, PM_OFF,
                                                     PM_OFF };
    input_map(0, fighting ? pad_map[0] : menus);
    input_map(1, fighting ? pad_map[1] : menus);
    mode = fighting;
}

void pad_map_frame(int fighting) {
    if (fighting != mode) {
        bind(fighting);
    }
}

void pad_map_apply(void) {
    char a[PM_SOURCES + 1], b[PM_SOURCES + 1];
    bind(mode > 0);
    map_write(pad_map[0], a);
    map_write(pad_map[1], b);
    host_log("input: mapping %s (%s), %s (%s)", a, scheme_names[pad_scheme[0]], b, scheme_names[pad_scheme[1]]);
}

void pad_map_save(void) {
    char a[PM_SOURCES + 1], b[PM_SOURCES + 1];
    map_write(pad_map[0], a);
    map_write(pad_map[1], b);
    setenv("BUTTON_MAP", a, 1);
    setenv("BUTTON_MAP2", b, 1);
    setenv("CONTROL_SCHEME", scheme_names[pad_scheme[0]], 1);
    setenv("CONTROL_SCHEME2", scheme_names[pad_scheme[1]], 1);
    if (!vita_pstv()) {
        setenv("RIGHT_STICK", pad_map[0][PM_UP] != PM_OFF || pad_map[0][PM_DOWN] != PM_OFF ? "ON" : "OFF", 1);
    }
    vita_env_rewrite();
}

void pad_map_save_changed(void) {
    static unsigned char saved[2][PM_SOURCES];
    static int saved_scheme[2];
    static int have;
    int side, i, same = have;
    for (side = 0; side < 2; side++) {
        for (i = 0; i < PM_SOURCES; i++) {
            same &= saved[side][i] == pad_map[side][i];
            saved[side][i] = pad_map[side][i];
        }
        same &= saved_scheme[side] == pad_scheme[side];
        saved_scheme[side] = pad_scheme[side];
    }
    if (!have) {
        have = 1;
        return;
    }
    if (!same) {
        pad_map_apply();
        pad_map_save();
    }
}

int pad_map_match(int side) {
    unsigned char keep[PM_SOURCES], want[PM_SOURCES];
    const int* list;
    int keep_scheme = pad_scheme[side & 1], n = pad_map_schemes(&list), i, stick, found = -1;
    side &= 1;
    memcpy(want, pad_map[side], PM_SOURCES);
    memcpy(keep, pad_map[side], PM_SOURCES);
    for (i = 0; i < n && found < 0; i++) {
        for (stick = 1; stick >= 0 && found < 0; stick--) {
            pad_map_preset(side, list[i], stick);
            if (memcmp(pad_map[side], want, PM_SOURCES) == 0) {
                found = list[i];
            }
        }
    }
    memcpy(pad_map[side], keep, PM_SOURCES);
    pad_scheme[side] = keep_scheme;
    return found;
}

void pad_map_settle(int side) {
    int m = pad_map_match(side);
    if (m >= 0) {
        pad_scheme[side & 1] = m;
    }
}
