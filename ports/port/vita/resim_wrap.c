/* resim_wrap.c  Linked into the game's program: ld -r --wrap sends the calls from other modules to these, so that a
   frame run again by the rollback stress test is timed by its routines (resim_parts.h), and a frame run again by the
   rollback leaves out its sprites' tiles and pictures (net_tiles.h). No data of its own: the
   program's is laid out as the disc's, and saved by the rollback */

#include "net_tiles.h"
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
    vita_tiles_begin();
    n = __real_sprite_tex_set(w);
    vita_tiles_end();
    OUT();
    return n;
}

int __real_lz_unpack(signed char* src, int size, unsigned char* dst);
int __wrap_lz_unpack(signed char* src, int size, unsigned char* dst) {
    int n;
    if (vita_tiles_cell(src, size, dst)) {
        return size;
    }
    IN(RP_UNPACK);
    n = __real_lz_unpack(src, size, dst);
    OUT();
    return n;
}

int __real_nlCommonTextureReloadA(int index, const void* texels);
void __real_lz_unpack16(void* src, void* dst);
int __wrap_nlCommonTextureReloadA(int index, const void* texels) {
    void *src, *dst;
    int n, way;
    if (vita_tiles_reload(index, texels)) {
        return 1;
    }
    IN(RP_RELOAD);
    way = vita_pic_reload(index, texels, &src, &dst);
    if (way == 1) {
        n = 1;
    } else {
        if (way == 2) {
            __real_lz_unpack16(src, dst);
        }
        n = __real_nlCommonTextureReloadA(index, texels);
        vita_pic_loaded(index);
    }
    OUT();
    return n;
}

/* a picture's unpacking waits for its reload, which knows whether the slot holds it already */
void __wrap_lz_unpack16(void* src, void* dst) {
    if (!vita_pic_unpack(src, dst)) {
        __real_lz_unpack16(src, dst);
    }
}

#define WRAP_PIC(name)                                                                                                 \
    void __real_##name(void* w);                                                                                       \
    void __wrap_##name(void* w) {                                                                                      \
        vita_pic_begin();                                                                                              \
        __real_##name(w);                                                                                              \
        vita_pic_end();                                                                                                \
    }
WRAP_PIC(pl_pic_send)
WRAP_PIC(pl_pic_send2)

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
