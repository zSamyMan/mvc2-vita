/*
 * touch_hooks.h  The PS Vita's touch screen on the game's menus, by direct taps: a tap on a menu's item puts its
 * cursor there at once (with the menu's own cursor sound), a tap on the item the cursor is on chooses it. The game's
 * menus (port/game/touch_glue.c and hooks in their modules) find the item tapped, in the game's 640 by 480, and move
 * their cursors; the host (port/naomi/host_touch.c) holds the tap and presses the buttons that choose; the front end
 * (input_sdl.c) gives it the taps and takes the buttons. A tap no menu takes is START (the title, the continue).
 */

#ifndef TOUCH_HOOKS_H
#define TOUCH_HOOKS_H

/* the buttons the touch screen presses */
enum { TB_UP = 1, TB_DOWN = 2, TB_LEFT = 4, TB_RIGHT = 8, TB_LP = 16, TB_LK = 32, TB_HK = 64, TB_START = 128 };

/* the menus that take taps (touch_list's) */
enum { TM_HOME, TM_PAUSE, TM_PAUSE_QUIT, TM_PAUSE_TRAINING, TM_OPTION, TM_OPTION_GAME, TM_SECRET, TM_SHOP,
       TM_TRAIN_MENU, TM_TRAIN_SUB, TM_TRAIN_CFG, TM_TRAIN_YN, TM_TRAIN_OPT };

/* the game's: the tap of this frame in the game's 640 by 480 (once: a menu that asks takes it, hit or miss) */
int host_touch_tap(int* x, int* y);
/* a button pressed at once (a tap on the item a menu's cursor is on) */
void host_touch_press(int button);

/* the front end's: a tap (in the game's 640 by 480), and the buttons to hold this frame (in_fight: a tap no menu
   took is dropped, not START) */
void host_touch_put(int x, int y);
int host_touch_buttons(int in_fight);

/* the game's hooks (port/game/touch_glue.c) */
struct PLAYER_WORK;
void touch_home(void);                          /* the main menu's lines (src/dc/home_menu.c) */
/* a list of n lines of a menu (TM_OPTION and after): the line tapped (by its height) for the menu to put its cursor
   on, or -1; a tap on the cursor's own line presses RIGHT on its first values lines (a setting: the next value), else
   light kick (decide), and gives -1 */
int touch_list(int menu, int n, int cursor, int values);

#endif
