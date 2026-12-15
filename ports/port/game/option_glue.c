/*
 * option_glue.c  The port's VITA CONFIG. on OPTION's menu (src/dc/home_menu.c's option_main, dm0c_option.c's lines):
 * its line between DISPLAY and EXIT, the PS Vita's settings menu (config_menu.c) behind it. Routines only, as the
 * other glue in the game's program: its data keeps the disc's layout.
 *
 * The four words on the lines are one model (DM0C's 143, on the first line), a group each: EXIT's moved a line down
 * here, VITA CONFIG.'s (the disc has none) drawn by the port in its place, in the disc's 24-dot font.
 */

#include <stdint.h>
#include <string.h>

/* the platform's: the PS Vita's (rd_vgl.c, config_menu.c); none elsewhere */
void rd_vgl_game_label(const char* s, float gx, float gy, float height, float alpha) __attribute__((weak));
int vita_config_ingame(void (*sound)(unsigned char)) __attribute__((weak));
void mg_font_load(void) __attribute__((weak));

static inline uint32_t rd(const uint8_t* p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline float rdf(const uint8_t* p) {
    float v;
    memcpy(&v, p, 4);
    return v;
}

static inline void wrf(uint8_t* p, float v) {
    memcpy(p, &v, 4);
}

/* a position's x has its lowest bit set (a 32-byte vertex, nl_obj.c's): kept set */
static inline void wrx(uint8_t* p, float v) {
    uint32_t b;
    memcpy(&b, &v, 4);
    b |= 1;
    memcpy(p, &b, 4);
}

/* the words' model (6 words of header, then groups: the polygon header, the bounding sphere at 16, the primitives'
   length at 76 and the primitives at 80, a zero word last): EXIT's group (its sphere about -3.5, -4.5) a line down
   the slant, -2.5 across and down, once each time the model is read from the disc */
void host_option_words(void* obj) {
    uint8_t *m = obj, *g, *prim, *end;
    if (mg_font_load) {
        mg_font_load();     /* VITA CONFIG.'s word's font, if no menu of the port's read it yet */
    }
    if (m == NULL || (int32_t)rd(m) < 0) {
        return;
    }
    for (g = m + 24; rd(g) != 0; g += 80 + rd(g + 76)) {
        if (rdf(g + 16) != -3.5f || rdf(g + 20) != -4.5f) {
            continue;
        }
        wrf(g + 16, -6.0f);
        wrf(g + 20, -7.0f);
        prim = g + 80, end = prim + rd(g + 76);
        while (prim < end && (int32_t)rd(prim) > 0) {
            uint32_t n = rd(prim + 4), i;
            uint8_t* v = prim + 8;
            for (i = 0; i < n; i++) {
                if (rd(v) & 1) {
                    wrx(v, rdf(v) - 2.5f);
                    wrf(v + 4, rdf(v + 4) - 2.5f);
                    v += 32;
                } else {
                    v += 8;     /* back to a position already moved */
                }
            }
            prim = v;
        }
        return;
    }
}

/* VITA CONFIG.'s word this frame at x, y, z of the 2D camera (the game's 640 by 480 at 320 / -z to a unit, from its
   middle), as tall as the disc's words (a unit), alpha with its line's fade and the screen's */
void host_option_label(float x, float y, float z, float alpha) {
    float k = 320.0f / -z;
    if (rd_vgl_game_label) {
        rd_vgl_game_label("VITA CONFIG.", 320.0f + x * k, 240.0f - y * k, k, alpha);
    }
}

/* VITA CONFIG. chosen: the settings menu, the game waiting on it (its screen black) */
int host_vita_config(void (*sound)(unsigned char)) {
    return vita_config_ingame ? vita_config_ingame(sound) : 0;
}
