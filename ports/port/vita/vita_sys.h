/*
 * vita_sys.h  The PS Vita's part of the front end: main RAM at the SH-4's mirrors, the log, the clocks
 */

#ifndef VITA_SYS_H
#define VITA_SYS_H

/* the data folder: mvc2.cfg, disc/, roms/mvsc2/, the saves and mvc2.log (app0: is read-only) */
#define VITA_DATA_DIR "ux0:data/mvc_2/"

void vita_early_init(void);     /* first thing in main(): the folder, the log, the clocks, the abort handler */
int vita_map_ram(void);         /* main RAM at 0x8C000000, aliased at 0xAC000000 (kubridge) */
void vita_frame(void);          /* once a frame: what the abort handler saw goes to the log */
extern int vita_debug;          /* DEBUG_OPTIONS: 1 the testing tools on, 0 (the default) all off */
void vita_debug_set(int on);    /* DEBUG_OPTIONS changed while running: its tools on or off at once */
void vita_clocks_apply(void);    /* PRESET (env.txt) set: at the start, and when the settings menu closes */
/* the settings menu (config_menu.c), in start_game before the game: shown when CONFIG_MENU is not OFF or SELECT is
   held; writes env.txt and sets its variables. disc: the unpacked disc's folder (its textures and font) */
void vita_config_menu(const char* disc);
/* the trophies (vita_trophy.c), once after the settings menu; on 0 (SECRET_FACTOR=UNLOCKED) off for the run */
void vita_trophy_start(int on);
int vita_pstv(void);             /* a PlayStation TV (MVC2_PSTV=1 says so on a handheld, for testing) */

#endif
