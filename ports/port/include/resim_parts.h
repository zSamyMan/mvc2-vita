/* resim_parts.h  The rollback stress test's frames run again, timed by the game's routines (the Vita): the calls
   between the game's modules go through port/vita/resim_wrap.c (ld -r --wrap, CMakeLists), and vita_prof.c keeps
   the time spent in each part itself, the parts called inside it aside. Outside such a frame nothing but a flag's test */
#ifndef RESIM_PARTS_H
#define RESIM_PARTS_H

enum {
    RP_SYSTEM,          /* System_Main and the fight's script, what no other part takes */
    RP_PLAYERS,         /* pl_work_move */
    RP_SHOTS,           /* work_list_move: shots, */
    RP_PL_EF,           /* the players' effects, */
    RP_STAGE_OBJ,       /* the stage's objects and the background's, */
    RP_EFFECTS,         /* dust, sparks, marks, the finish, damage, */
    RP_GAUGES,          /* gauges, messages, the front */
    RP_STAGE,           /* scr_move, stage_frame, bg_move, fog_set */
    RP_HIT,             /* hit_ck0, pl_hit_work_set */
    RP_RULES,           /* vs_sys_move, flash_move */
    RP_DISP_LIST,       /* disp_prio_clr, pl_work_disp, work_list_disp: what to draw, in its order */
    RP_TILES,           /* sprite_tex_set: the sprites cut in tiles */
    RP_UNPACK,          /* lz_unpack: their cells unpacked */
    RP_RELOAD,          /* nlCommonTextureReloadA */
    RP_DRAW,            /* game_disp: the drawing's calls */
    RP_SPRITES,         /* sprite_disp */
    RP_TRANS,           /* SysTrans, SysTrans2: the text, and what isn't game_disp */
    RP_OTHER,           /* sound_vsync, vms_check, load_main */
    RP_COUNT
};

int resim_part_in(int part);        /* 0 when not timing; else what resim_part_out takes */
void resim_part_out(int token);
extern volatile int resim_parts_on;

#endif
