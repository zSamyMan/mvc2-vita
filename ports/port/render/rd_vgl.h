/*
 * rd_vgl.h  The PS Vita's GPU back end (vitaGL): the frame's lists drawn on a render thread of their own, by
 * rd_soft.c's rules, at the screen's 960 by 544
 */

#ifndef RD_VGL_H
#define RD_VGL_H

/* the render thread started and vitaGL with it: 0 when it could not (no libshacccg.suprx, a shader) */
int rd_vgl_init(void);
/* in place of rd_end_frame: the frame the game filled given to the render thread, rd_frame another to fill.
   Waits only while the render thread still reads the one before */
void rd_vgl_present(void);
void rd_vgl_wait_frame(void);     /* late input: the wait for the render thread, before the buttons are read */
void rd_vgl_input_mark(void);     /* the buttons just read (the latency's start) */
/* asks the render thread for a picture (ux0:data/mvc_2/shots/) or the next frame's batches in the log */
enum { RD_VGL_SHOT = 1, RD_VGL_DUMP = 2, RD_VGL_PERF = 4, RD_VGL_BURST = 8 };
void rd_vgl_request(int what);
/* the first start's screen while the disc's files are unpacked: 0 to 1000 as far as it has come; below 0 hides it */
void rd_vgl_boot_progress(int permille);
/* waits (3 s at most) for that screen's first drawing, its picture read before the unpacking's writes begin */
void rd_vgl_boot_wait(void);
/* no game data: the warning screen shown from now on */
void rd_vgl_warning(void);
/* the settings menu (config_menu.c), drawn before the game's first frame: draw is called on the render thread for
   each of its frames (the screen cleared before, swapped after) with only the rd_vgl_2d calls below; NULL ends it,
   done called there once (its textures freed) and ASPECT_RATIO read again before this returns */
void rd_vgl_menu(void (*draw)(void), void (*done)(void));
/* on the render thread, in draw or done only: an RGBA 8888 texture (rows top down; linear: filtered), and freed */
unsigned rd_vgl_2d_texture(const void* rgba, int w, int h, int linear);
void rd_vgl_2d_free(unsigned tex);
/* a texture with nothing in it yet, and n of its rows (from y) put in it: a picture read by parts */
unsigned rd_vgl_2d_texture_blank(int w, int h, int linear);
void rd_vgl_2d_texture_rows(unsigned tex, int y, int w, int n, const void* rgba);
/* triangles in screen pixels (960 by 544, top down) over what is there, blended by their alpha: the texture (0 for
   plain white) times the vertex colour (r g b a in its bytes, lowest first) */
typedef struct {
    float x, y, u, v;
    unsigned rgba;
} RD2D_VTX;
void rd_vgl_2d_draw(unsigned tex, const RD2D_VTX* v, int n);
/* a running game's menu in ORIGINAL's 4:3: the view's width (0 otherwise); its 2D from the view's left edge this frame */
int rd_vgl_menu_43(void);
void rd_vgl_2d_area(int narrow);
/* in draw only: the game's last frame drawn again under what follows (the game waiting, none made since) */
void rd_vgl_redraw_game(void);

/* a system dialog (the trophies' setup) up: the swaps update it while on */
void rd_vgl_dialog(int on);

/* DEBUG_OPTIONS turned on while running: the tools the render thread starts once (its watchdog) */
void rd_vgl_debug_on(void);

/* a point of the screen (960 by 544) in the game's 640 by 480 (the touch screen's taps) */
void rd_vgl_screen_to_game(float sx, float sy, int* gx, int* gy);

/* the overlay's figures: a thread's CPU share (by its id), the game's frame times from the front end */
void rd_vgl_watch_thread(const char* name, int id);
void rd_vgl_game_stats(float game_ms, float sound_ms, float worst_ms);
void rd_vgl_trace_game(unsigned frame, unsigned game_us, unsigned sound_us);

/* CRT_FILTER's values in env.txt (the settings menu's, in its order) */
#define RD_CRT_KINDS 9

/* the port's words, glyphs and pictures on the game's screen, a frame's (rd_vgl_game_item): at gx, gy of the game's
   640 by 480 (a word's middle, a word of RD_GI_ROW's left end), height tall, alpha */
/* OPTION's DISPLAY (game/display_glue.c): RD_GI_TITLE a setting's name centred (the disc's DISPLAY ADJUST's pink),
   RD_GI_NUMBER its value centred (the disc's yellow digits), RD_GI_HELP a DISPLAY FILTERS value's help (arg) in a line
   at its middle, RD_GI_BAND a dark band of arg game dots across, height tall, about its middle, RD_GI_PREVIEW the
   DISPLAY FILTERS preview's picture over the view (arg: WIDE's), the fade's alpha */
enum { RD_GI_LABEL, RD_GI_ROW, RD_GI_VALUE, RD_GI_KEY, RD_GI_GLYPH, RD_GI_PIC, RD_GI_ARROW, RD_GI_DIAGRAM, RD_GI_TITLE,
       RD_GI_NUMBER, RD_GI_HELP, RD_GI_BAND, RD_GI_PREVIEW, RD_GI_HEADLINE, RD_GI_OPTLABEL, RD_GI_OPTVALUE, RD_GI_CAPTION };
/* OPTION's VITA CONFIG. (game/vitacfg_glue.c), as GAME OPTION: RD_GI_HEADLINE the headline's word turned arg degrees,
   RD_GI_OPTLABEL a line's name (lit, tone << 2), RD_GI_OPTVALUE a value (lit, chosen 2, greyed 4), RD_GI_CAPTION the
   help (line << 4 | value) from its left and top */
/* the screen's right end of the game's picture (ASPECT_RATIO's), in the screen's dots */
float rd_vgl_view_right(void);
#define RD_GAME_ITEMS 96
typedef struct {
    char s[16];
    short kind, arg;            /* arg: lit (1) or not for the words; a glyph's shape (0 square, 1 triangle, 2 cross,
                                   3 circle) and lit (16); a picture's number; an arrow's lit (1), right (2) and
                                   tone (4 up: 0 to 15 blue to purple, 16 magenta) */
    float x, y, h, a;
} RD_GAME_ITEM;
void rd_vgl_game_item(int kind, int arg, const char* s, float gx, float gy, float height, float alpha);
extern const char* const rd_vgl_crt_env[RD_CRT_KINDS];
/* OPTION's DISPLAY: ASPECT_RATIO and CRT_FILTER read again from the environment at the next frame; the DISPLAY FILTERS
   preview's picture asked for (WIDE's, or the 4:3 one), and whether it is read whole */
void rd_vgl_display_apply(void);
void rd_vgl_preview_want(int wide);
int rd_vgl_preview_ready(int wide);

#endif
