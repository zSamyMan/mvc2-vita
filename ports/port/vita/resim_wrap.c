/* resim_wrap.c  Linked into the game's program: ld -r --wrap sends the calls from other modules to these, so that a
   frame run again by the rollback stress test is timed by its routines (resim_parts.h). No data of its own: the
   program's is laid out as the disc's, and saved by the rollback */

#include "resim_parts.h"

#define IN(part) int token = resim_parts_on ? resim_part_in(part) : 0
#define OUT() do { if (token) resim_part_out(token); } while (0)

#define WRAP(name, part)                                                                                               \
    void __real_##name(void);                                                                                          \
    void __wrap_##name(void) {                                                                                         \
        IN(part);                                                                                                      \
        __real_##name();                                                                                               \
        OUT();                                                                                                         \
    }

WRAP(System_Main, RP_SYSTEM)
WRAP(SysTrans, RP_TRANS)
WRAP(SysTrans2, RP_TRANS)
WRAP(load_main, RP_OTHER)
WRAP(sound_vsync, RP_OTHER)
WRAP(vms_check, RP_OTHER)
WRAP(pl_work_move, RP_PLAYERS)
WRAP(scr_move, RP_STAGE)
WRAP(stage_frame, RP_STAGE)
WRAP(bg_move, RP_STAGE)
WRAP(fog_set, RP_STAGE)
WRAP(pl_hit_work_set, RP_HIT)
WRAP(hit_ck0, RP_HIT)
WRAP(vs_sys_move, RP_RULES)
WRAP(flash_move, RP_RULES)
WRAP(disp_prio_clr, RP_DISP_LIST)
WRAP(pl_work_disp, RP_DISP_LIST)
WRAP(game_disp, RP_DRAW)

int __real_sprite_disp(void* w);
int __wrap_sprite_disp(void* w) {
    int n;
    IN(RP_SPRITES);
    n = __real_sprite_disp(w);
    OUT();
    return n;
}

int __real_sprite_tex_set(void* w);
int __wrap_sprite_tex_set(void* w) {
    int n;
    IN(RP_TILES);
    n = __real_sprite_tex_set(w);
    OUT();
    return n;
}

int __real_lz_unpack(signed char* src, int size, unsigned char* dst);
int __wrap_lz_unpack(signed char* src, int size, unsigned char* dst) {
    int n;
    IN(RP_UNPACK);
    n = __real_lz_unpack(src, size, dst);
    OUT();
    return n;
}

int __real_nlCommonTextureReloadA(int index, const void* texels);
int __wrap_nlCommonTextureReloadA(int index, const void* texels) {
    int n;
    IN(RP_RELOAD);
    n = __real_nlCommonTextureReloadA(index, texels);
    OUT();
    return n;
}

/* hit_work.h's lists */
static int list_part(unsigned char list) {
    switch (list) {
    case 1: case 2: return RP_SHOTS;
    case 3: case 4: return RP_PL_EF;
    case 5: case 6: return RP_STAGE_OBJ;
    case 7: case 8: case 9: case 10: return RP_EFFECTS;
    default: return RP_GAUGES;
    }
}

void __real_work_list_move(unsigned char list);
void __wrap_work_list_move(unsigned char list) {
    IN(list_part(list));
    __real_work_list_move(list);
    OUT();
}

void __real_work_list_disp(unsigned char list);
void __wrap_work_list_disp(unsigned char list) {
    IN(RP_DISP_LIST);
    __real_work_list_disp(list);
    OUT();
}
