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
void mg_footer(unsigned light);   /* OPTION MODE's bottom right stripe and the game's logo */
void mg_steel_box(float x0, float y0, float x1, float y1, float t, unsigned shade); /* and its boxes */
void mg_headline(const char* l1, const char* l2, unsigned light, unsigned dark);  /* OPTION MODE's band and oval */
void mg_option_piece(int kind, float x0, float y0, float x1, float y1, unsigned c); /* 0 name pill, 1 value box, 2 blue mark, 3 green, 4 navy */
void mg_pill(int lime, float x0, float y0, float x1, float y1, unsigned c);
void mg_text(const char* s, float x, float y, float scale, int align, unsigned top, unsigned bottom, unsigned edge,
             float e, int bold);
float mg_text_width(const char* s, float scale);
float mg_word(const char* s, float x, float cy, float cap, int align, unsigned top, unsigned bottom);
float mg_word_width(const char* s, float cap);   /* -1: a letter the disc's hasn't, or not cut yet */
int mg_text_wrapped(const char* s, float x, float y, float width, float scale, float step, unsigned c, unsigned edge,
                    float e);
/* the disc's message letters (black, a white edge: "Save complete.", SECRET FACTOR's help), their capitals' middle
   at cy, scale their texels' size (the game's 1.25); ink the letters' colour */
void mg_msg(const char* s, float x, float cy, float scale, int align, unsigned ink);
float mg_msg_width(const char* s, float scale);
int mg_msg_wrapped(const char* s, float x, float cy, float width, float scale, float step, int align, unsigned ink);
/* a DM0C model as the game's menus draw it (27.8 dots a unit about the screen's middle): its place, its turn in
   degrees, its tint (the band's colour), wide: its vertices past 4:3's sides out to the wide screen's */
void mg_model(int no, float ox, float oy, float deg, unsigned tint, int wide);
void mg_option_pill(int chosen, float cx, float cy, float glow);  /* OPTION MODE's line, from the disc */
void mg_sf_lens(float cx, float cy, float rx, float ry, float glow);  /* SECRET FACTOR's item, glow 0 to 1 */
float mg_word_edge(const char* s, float x, float cy, float cap, int align, unsigned top, unsigned bottom, unsigned edge,
                   int edge_r);    /* edge_r 3 the menus' edge, 2 OPTION MODE's lines' (thinner) */
void mg_sf_capsule(float x0, float x1, float cy);   /* SECRET FACTOR's black capsule, 22 dots tall */
/* words and glyphs: "[START]" a button's, "[X]" and "[O]" the face buttons' */
void mg_hint(const char* const* parts, int n, float x, float cy);
float mg_hint_width(const char* const* parts, int n);
void mg_fill(float x0, float y0, float x1, float y1, unsigned top, unsigned bottom);
void mg_frame_rect(float x0, float y0, float x1, float y1, float t, unsigned c);
int mg_tapped(float* x, float* y);     /* a front touch tap, in the screen's pixels */
unsigned mg_buttons(void);             /* SCE_CTRL_* bits, the left stick as the D-pad */

#endif
