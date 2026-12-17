/*
 * menu_gfx.h  The settings menu's pieces (config_menu.c) for the port's other menus: the disc's marble, pills and
 * font, the title's oval, the hints' glyphs. mg_load / mg_free on the game's thread, around rd_vgl_menu; the drawing
 * on the render thread, in the menu's draw (mg_begin first) and done (mg_done).
 */

#ifndef MENU_GFX_H
#define MENU_GFX_H

#define MG_RGBA(r, g, b, a) ((unsigned)(r) | (unsigned)(g) << 8 | (unsigned)(b) << 16 | (unsigned)(a) << 24)
#define MG_GLYPH 24     /* the font's height at scale 1 */
enum { MG_LEFT, MG_CENTRE, MG_RIGHT };

void mg_load(void);
void mg_free(void);
void mg_begin(void);    /* each frame first: the textures made at the first */
void mg_wallpaper(void);    /* OPTION's pink marble, scrolling */
float mg_area_43(void);     /* after mg_begin: a running game's menu in ORIGINAL's 4:3 view (its width, 720), else 960 */
void mg_done(void);
unsigned mg_blink(void);    /* the chosen pill's green's colour (its alpha blinking as the game's cursor) */
void mg_cursor_at(unsigned key);    /* the cursor's place: its blink from whole when it changes */
void mg_choice_pill(int chosen, float x0, float y0, float x1, float y1);  /* slate, the blinking green over */
void mg_arrows(float l, float r, float cy);    /* a chosen value's yellow arrows, their points at l and r */
void mg_fade(int a);        /* black over everything, alpha 0 to 255 (last) */
void mg_title(const char* l1, const char* l2);
void mg_header(const char* s);
void mg_pill(int lime, float x0, float y0, float x1, float y1, unsigned c);
void mg_text(const char* s, float x, float y, float scale, int align, unsigned top, unsigned bottom, unsigned edge,
             float e, int bold);
float mg_text_width(const char* s, float scale);
float mg_word(const char* s, float x, float cy, float cap, int align, unsigned top, unsigned bottom);
float mg_word_width(const char* s, float cap);   /* -1: a letter the disc's hasn't, or not cut yet */
int mg_text_wrapped(const char* s, float x, float y, float width, float scale, float step, unsigned c, unsigned edge,
                    float e);
/* words and glyphs: "[START]" a button's, "[X]" and "[O]" the face buttons' */
void mg_hint(const char* const* parts, int n, float x, float cy);
float mg_hint_width(const char* const* parts, int n);
void mg_fill(float x0, float y0, float x1, float y1, unsigned top, unsigned bottom);
void mg_frame_rect(float x0, float y0, float x1, float y1, float t, unsigned c);
int mg_tapped(float* x, float* y);     /* a front touch tap, in the screen's pixels */
unsigned mg_buttons(void);             /* SCE_CTRL_* bits, the left stick as the D-pad */

#endif
