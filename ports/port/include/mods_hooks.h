/*
 * mods_hooks.h  The mods' hooks in the game (ports/MODS.md): the host's side is port/dc/dc_mods.c.
 *
 * With MODS = ON when the game started (env.txt; a change takes effect at the next start), the files in
 * ux0:/data/mvc_2/mods take the place of the disc's (dc_gd.c), and MODS ENABLED is on the title's lower left while
 * the folder had any. REMATCH (VITA CONFIG., its own setting, from the page's close) is what the mods' own program
 * added to VERSUS, written again here: after a match each side picks KEEP TEAM or CHANGE TEAM (both keeping, the
 * select picks the same teams by itself, on a stage not among the last ones played), and the wins add up.
 *
 * The stages added (mods/stages/<a folder each>: a stage's STG..POL.BIN and STG..TEX.BIN, its thumb.png) each take
 * one of the disc's 17 stages' places, beside it: on VERSUS' stage select L and R (A1 and A2) go through the place's stages
 * (its picture and name shown), and the one chosen is read in the disc's file's stead; the arcade picks the disc's
 * or one of them at random (sel_decide.c).
 */

#ifndef MODS_HOOKS_H
#define MODS_HOOKS_H

#include "net_hooks.h"

/* 1 when MODS was ON as the game started; the files taken from the mods' folder then */
int host_mods_on(void);
int host_mods_files(void);
/* 1 with REMATCH ON (VITA CONFIG.) */
int host_rematch_on(void);

/* the REMATCH's state: the host's memory, kept with a network session's saves (the game's own data and bss keep the
   disc's layout); the game's fields, Sint8 / Uint8 as the game's */
#define REMATCH_RECENT 8
typedef struct HOST_REMATCH {
    unsigned char asking;           /* the question on the screen */
    unsigned char answer[2];        /* each side's: 0 none yet, 1 KEEP TEAM, 2 CHANGE TEAM, 3 QUIT */
    unsigned char keep;             /* what the select picks by itself: 1 side 1's team, 2 side 2's, 4 the stage */
    unsigned short timer;           /* the frames left to answer: then CHANGE TEAM */
    signed char type[6], color[6], personal[6];  /* by the select's member (pl_work's index: member * 2 + side) */
    unsigned char handicap[2];
    signed char speed;
    unsigned char recent[REMATCH_RECENT], recent_n;  /* the stages played last, the newest first */
    unsigned char win_screen;       /* the match over: its win screen (ranking.c's 1P / 2P WIN), then the question */
    unsigned char win_skip;         /* a button pressed: the win screen at its end at once (rank_page.c, rank_bg.c) */
    unsigned char open_timer;       /* the question's boxes opening, as the pause's window (10 frames to 0) */
    unsigned char flash[2];         /* a side's answer just taken: its green bar blinks, the question up until both 0 */
} HOST_REMATCH;
HOST_REMATCH* host_rematch(void);

/* weak: the programs without the disc's layer (NAOMI) have no mods */
/* the stages added: how many beside the disc's stage (0 to 16), a stage's name (1 on), the stage chosen for each
   place (kept with a network session's saves) and the one the versus reads */
#define STAGE_PLACES 17
typedef struct HOST_STAGES {
    unsigned char choice[STAGE_PLACES];   /* 0 the disc's, else the stage added */
    unsigned char load_place, load_stage; /* what the fight reads: the place's file names, the stage (0 the disc's) */
} HOST_STAGES;
int host_stage_extras(int place);
const char* host_stage_name(int place, int stage);
HOST_STAGES* host_stages(void);
/* the select's pictures unpacked (tex_load.c, at base): each place's chosen picture put in; one place's picture to
   its chosen stage's */
void host_stage_pics_unpacked(void* base);
void host_stage_pic(int place, void* base);
/* one place's picture to its stage c's (0 the disc's), its chosen one kept: the random stage's (select.c) */
void host_stage_pic_put(int place, int c, void* base);
/* 0 to n - 1 by the host's chance (the arcade's pick among a place's stages: the game's nlRand left as the disc's) */
int host_stage_random(int n);
/* the fight's stage is an added one with models of its own (not a texture mod on the disc's): widened in WIDE as the
   disc's that need it are (scr.c) */
int host_stage_own_model(int place);   /* place: the fight's stage_no (an arcade's next fight on a disc's stage keeps
                                         the last stage added's numbers) */

#pragma weak host_mods_on
#pragma weak host_rematch
#pragma weak host_stage_extras
#pragma weak host_stage_name
#pragma weak host_stages
#pragma weak host_stage_pics_unpacked
#pragma weak host_stage_pic
#pragma weak host_stage_pic_put
#pragma weak host_stage_random
#pragma weak host_stage_own_model
#pragma weak host_mods_files
#pragma weak host_rematch_on
static inline int mods_on(void) {
    return host_mods_on != 0 && host_mods_on();
}
/* MODS ENABLED: ON and files in the folder */
static inline int mods_shown(void) {
    return mods_on() && host_mods_files != 0 && host_mods_files() > 0;
}
/* the stages added at a place (0 without the host's) */
static inline int stage_extras(int place) {
    return host_stage_extras != 0 && place >= 0 && place < STAGE_PLACES ? host_stage_extras(place) : 0;
}
/* REMATCH and the wins added up: in a network session too, the rooms having found both consoles' REMATCH and mods
   the same (vita/net_room.c) */
static inline int rematch_on(void) {
    return host_rematch_on != 0 && host_rematch_on();
}

/* the MOD TOOL's (paxtez) mods, written again in C (ports/MODS.md). Its glitch mods: Guile's team hyper glitch as the
   arcade's (s_pl02.c), Gambit's Cajun Strike glitch gone (s_pl28.c), Juggernaut's power-up glow kept to the power-up
   (s_pl29.c), Ruby Heart's ghost no longer kept on after an Assist 2 snapback (shl13_00.c): each its own line on VITA
   CONFIG.'s second page, ON unless env.txt has GLITCH_GUILE, GLITCH_GAMBIT, GLITCH_JUGGERNAUT or GLITCH_RUBY =OFF; always ON in a network session (both consoles the same). Its Enhanced Training Mode
   (vs_sys.c's training_disp) is always on */
enum { GLITCH_GUILE, GLITCH_GAMBIT, GLITCH_JUGGERNAUT, GLITCH_RUBY, GLITCHES };
int host_glitch_on(int which);
#pragma weak host_glitch_on
static inline int glitch_mod(int which) {
    return host_glitch_on == 0 || host_glitch_on(which);
}
/* the MOD TOOL's Expanded Palettes [16 Colors] (include/pal16.h): MODS ON and its fighters' data in the mods' folder */
int host_pal16_on(void);
#pragma weak host_pal16_on
static inline int pal16(void) {
    return host_pal16_on != 0 && host_pal16_on();
}
/* the training's line of figures (the MOD TOOL's ATK INFO), drawn by the port: the player at side's figures */
void host_training_info(int side);
#pragma weak host_training_info

#endif
