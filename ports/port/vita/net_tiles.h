/* net_tiles.h  The sprites' tiles and the hyper combos' pictures under the rollback (net_tiles.c) */
#ifndef NET_TILES_H
#define NET_TILES_H

#include <stddef.h>
#include <stdint.h>

/* where the game unpacks a sprite's cells and a picture (SPR_BUFF, PIC_ADRS: include/load.h, src/sprite.c): each is
   written, then read, in one call, so what it holds between frames is nothing's: not saved, nor compared */
#define TILES_SCRATCH_FROM 0x8CE60000u
#define TILES_SCRATCH_TO   0x8CE80000u

/* the game's side (resim_wrap.c) */
void vita_tiles_begin(void);                                    /* sprite_tex_set */
void vita_tiles_end(void);
int vita_tiles_cell(const void* src, int size, void* dst);      /* its lz_unpack: 1, leave it */
int vita_tiles_reload(int index, const void* texels);           /* its reload: 1, leave it */
void vita_pic_begin(void);                                      /* pl_pic_send, pl_pic_send2 */
void vita_pic_end(void);
int vita_pic_unpack(void* src, void* dst);                      /* its lz_unpack16: 1, left until its reload */
int vita_pic_reload(int index, const void* texels, void** src, void** dst);    /* 1 leave it; 2 unpack src to dst first */
void vita_pic_loaded(int index);                                /* the reload made */

/* the library's side (nl_tex.c, nl_sprite.c) */
extern uint8_t vita_tile_flags[];       /* by slot, the first VITA_TILE_SLOTS: not 0, vita_tiles_draw before it is drawn */
#define VITA_TILE_SLOTS 784
void vita_tiles_draw(int index);
void vita_tiles_slot_loaded(int index); /* a slot loaded by anything else */

/* the rollback's (net_state.c) */
int vita_tiles_owned(int index);        /* this reload is one of the above: not the texture journal's */
int vita_tiles_regions(void** at, size_t* size, const char** name, int max);
void vita_tiles_live(int on);
int vita_tiles_is_live(void);
void vita_tiles_put_back(void);         /* a save was put back */
unsigned vita_tiles_settle_pics(void);  /* before a frame that is shown: how many pictures were loaded again */
void vita_tiles_settle(void);           /* no more frames run again for now, the disc may write over the sprites */

/* the stress test's (net_gekko.c) */
void vita_tiles_watch(int on);          /* the next frame's drawn tiles kept for vita_tiles_verify */
void vita_tiles_verify(void);           /* each against its cell unpacked anew */
void vita_tiles_verify_pics(void);
void vita_tiles_report(const char* what, int whole);

#endif
