/*
 * pad_map.h  The players' controls as the port keeps them (vita/pad_map.c): each source of a pad (the face buttons,
 * the shoulders, the rear panel's halves, the right stick's up and down, a DualShock's L2 and R2) given one of the
 * game's twelve jobs (its BUTTON CONFIG's: src/dc/system.c's key_func_tbl) or none. The jobs are pressed as the
 * game's buttons before anything else sees them (the AdHoc and online sessions' too), the game's own button config
 * left as it came: each player's mapping holds in a session (the host's RAM, its button config with it, is the
 * guest's there).
 */
#ifndef PAD_MAP_H
#define PAD_MAP_H

/* the sources: the first six the game's own lines (its pad's X, Y, A, B, L and R); SELECT on both consoles */
enum { PM_SQUARE, PM_TRIANGLE, PM_CROSS, PM_CIRCLE, PM_L, PM_R, PM_REAR_L, PM_REAR_R, PM_UP, PM_DOWN, PM_L2, PM_R2,
       PM_SELECT, PM_SOURCES };

/* the jobs: the game's (L.PUNCH, H.PUNCH, L.KICK, H.KICK, PARTNER-A, PARTNER-B, PUNCH, KICK, LIGHT, HEAVY, ASSIST,
   START + L.KICK), then none */
enum { PM_JOBS = 12, PM_OFF = 12 };

/* the schemes (CONTROL_SCHEME): a handheld's VITA, PS2 and GRIP, a PS TV's PSTV and PS2 */
enum { PM_VITA, PM_PS2, PM_GRIP, PM_PSTV, PM_SCHEMES };

extern unsigned char pad_map[2][PM_SOURCES];
extern int pad_scheme[2];

/* a side's mapping set to its scheme's (the right stick's jobs none when right_stick is 0) */
void pad_map_preset(int side, int scheme, int right_stick);
/* both sides' from the settings (BUTTON_MAP, BUTTON_MAP2; a scheme's when missing or not the console's) */
void pad_map_load(void);
/* the mappings to the pads' bindings (input_sdl.c), the fights' or the menus' */
void pad_map_apply(void);
/* each frame: the bindings for a fight (unpaused: the mapping) or the menus (the six buttons as the game's) */
void pad_map_frame(int fighting);
/* BUTTON_MAP, BUTTON_MAP2, CONTROL_SCHEME and RIGHT_STICK set from the mappings and written to env.txt */
void pad_map_save(void);
/* the same, and the bindings made again, when the mappings changed since the last call (the pause's BUTTON CONFIG,
   which keeps its lines each change: the first call only notes them) */
void pad_map_save_changed(void);
/* the schemes this console offers, in their order on the menus */
int pad_map_schemes(const int** list);
/* whether a source is on this console (the rear panel and right stick a handheld's; L2 and R2 a PS TV's) */
int pad_map_has(int source);
const char* pad_map_scheme_name(int scheme);
/* the scheme a side's mapping is (any of the console's, its right stick on or off), -1 for none (BUTTON CONFIG's
   CUSTOM) */
int pad_map_match(int side);
/* a side's scheme set to the one its mapping now is, if any (kept as it was, the mapping's base, if CUSTOM) */
void pad_map_settle(int side);

#endif
