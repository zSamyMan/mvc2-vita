/*
 * net_tiles.c  The sprites' tiles and the hyper combos' pictures under the rollback
 *
 * A frame run again isn't drawn, but the game unpacks every sprite's cells in it and reloads them as textures, a third
 * of its time. Here they are left out:
 *
 *   tiles     sprite_tex_set's cells and reloads are only noted: what each slot should hold (its cell and the place in
 *             it). The frame shown after loads its own. A slot left so is marked, and if a frame shown draws it without
 *             having loaded it (the game paused, say) it is unpacked and loaded there, before it is drawn.
 *   pictures  pl_pic_send's is left out only when the slot holds that very picture already: the same packed bytes (by
 *             their hash), the slot's texels not changed since (by their serial). Any other is loaded as ever.
 *
 * What the slots should hold is saved and put back with the rollback's saves; the texels are made to follow it. In
 * the stress test drawn tiles and the pictures are checked against their sources unpacked anew; the first one wrong
 * turns the leaving out off until the program ends, and every frame run again does all its work as before.
 */

#include <string.h>

#include "naomi_host.h"
#include "net_tiles.h"
#include "../nl/nl_port.h"

int vita_state_resim(void);
void vita_state_tex_quiet(int index, const void* texels);   /* net_state.c: a reload the journal isn't told of */
int nl_tex_corner_same(int index, const void* texels, int side);

#define TILE_FIRST 16           /* src/sprite.c: the two banks of tiles, 16 and 400 on, 0x180 each */
#define PIC_FIRST 0xC80         /* 0xC99 and 0xCA6 on */
#define PICS 64
#define SCRATCH_BYTES 0x20000

/* what a slot should hold; saved with the rollback's saves */
typedef struct {
    uint32_t src;               /* the packed cell, 0 not known */
    uint16_t at, size;          /* the tile's place in it and its size unpacked, in 32 bytes */
} TILE;
typedef struct {
    uint32_t src, len;          /* the packed picture and its bytes (0: not measured) */
    uint32_t hash[2];
} PIC;
static TILE tile_from[VITA_TILE_SLOTS];
static PIC pic_from[PICS];

/* what the slots do hold: not saved */
#define STALE 1                 /* not what tile_from says */
#define WATCHED 2               /* told when drawn (vita_tiles_watch) */
uint8_t vita_tile_flags[VITA_TILE_SLOTS];
static PIC pic_real[PICS];
static uint32_t pic_serial[PICS], pic_fills[PICS];

static int live, cuts_off, in_tiles, leave, in_pic, pic_put_off;
static const void* cell_src;
static void* cell_dst;
static int cell_size;
static void *pic_src, *pic_dst;

typedef struct {
    unsigned tiles, cells, drawn, settled, pics, pics_back, checked, unchecked, pics_checked, wrong, unknown;
} COUNTS;
static COUNTS now_c, begin_c, last_c;

/* a cell or a picture unpacked here, room before it and after it for what bad data could reach, and for the 512 bytes
   a slot always takes, a small tile's too */
static uint8_t room[64 + SCRATCH_BYTES + 64 + 512] __attribute__((aligned(64)));
#define BUFF (room + 64)
static const void* buff_cell;
static int buff_size;

static void wrong(const char* what, int index) {
    now_c.wrong++;
    if (now_c.wrong <= 8) {
        host_log("tiles: slot %03X (%s) doesn't hold what it should (frame %u): the frames run again do all their work "
                 "from here on", index, what, host_frame());
    }
    cuts_off = 1;
}

/* ---- unpacking, as src/pl_char.c's ---- */

static void cell_unpack(const int8_t* src, int size, uint8_t* dst) {
    uint8_t *end = dst + size, *p;
    int flag = 0, bit = 0, n;
    do {
        if (!bit) {
            flag = *src++;
            bit = 0x80;
        }
        if (flag & bit) {
            uint32_t c = *src++ & 0xff;
            n = c & 15;
            p = dst - (c >> 4) - 1;
            *dst++ = *p++;
            do {
                *dst++ = *p++;
            } while (n--);
        } else {
            *dst++ = (uint8_t)*src++;
        }
        bit >>= 1;
    } while (dst < end);
}

/* lz_unpack16 bounded, to out, or only measured (out NULL): the packed bytes, 0 when it isn't such data */
static uint32_t pic_walk(const void* packed, uint16_t* out) {
    const int16_t *src = packed, *top = src;
    uint32_t at = 0, w, n;
    int flag = 0, bit = 0;
    for (;;) {
        if (!bit) {
            flag = *src++;
            bit = 0x8000;
        }
        if (flag & bit) {
            w = *src++ & 0xffff;
            if (w >> 11) {
                n = w >> 11;
                w &= 0x7ff;
            } else {
                n = *src++ & 0xffff;
            }
            if (!w && !n) {
                return (uint32_t)((src - top) * 2);
            }
            if (w > at || n == 0 || n > SCRATCH_BYTES / 2 - at) {
                return 0;
            }
            if (out != NULL) {
                uint32_t k;
                for (k = 0; k < n; k++) {
                    out[at + k] = w ? out[at + k - w] : 0;
                }
            }
            at += n;
        } else {
            if (at >= SCRATCH_BYTES / 2) {
                return 0;
            }
            if (out != NULL) {
                out[at] = (uint16_t)*src;
            }
            src++, at++;
        }
        bit >>= 1;
    }
}

static void pic_hash(const void* src, uint32_t len, uint32_t* h) {
    const uint8_t* p = src;
    uint32_t a = 0x811C9DC5u ^ len, b = 0x9E3779B9u, w[2];
    for (; len >= 8; p += 8, len -= 8) {
        memcpy(w, p, 8);
        a = (a ^ w[0]) * 0x01000193u;
        a ^= a >> 15;
        b = (b ^ w[1]) * 0x85EBCA77u;
        b ^= b >> 13;
    }
    for (; len > 0; len--) {
        a = (a ^ *p++) * 0x01000193u;
    }
    h[0] = a, h[1] = b;
}

static int ram_at(uint32_t a) {
    return a >= NAOMI_RAM_BASE && a < NAOMI_RAM_BASE + NAOMI_RAM_SIZE;
}

/* ---- tiles ---- */

void vita_tiles_begin(void) {
    in_tiles = 1;
    leave = live && !cuts_off && vita_state_resim();
    cell_src = NULL;
}

void vita_tiles_end(void) {
    in_tiles = 0;
    leave = 0;
}

int vita_tiles_cell(const void* src, int size, void* dst) {
    if (!in_tiles) {
        return 0;
    }
    cell_src = src, cell_size = size, cell_dst = dst;
    if (leave) {
        now_c.cells++;
    }
    return leave;
}

int vita_tiles_reload(int index, const void* texels) {
    uint32_t at = (uint32_t)((const uint8_t*)texels - (const uint8_t*)cell_dst);
    TILE* t;
    if (!in_tiles) {
        return 0;
    }
    if (cell_src == NULL || index < TILE_FIRST || index >= VITA_TILE_SLOTS || at >= (uint32_t)cell_size || (at & 31) ||
        (cell_size & 31) || cell_size > SCRATCH_BYTES || !ram_at((uint32_t)(uintptr_t)cell_src)) {
        /* none the game has; loaded for real all the same, as any other texture */
        if (leave && cell_src != NULL) {
            cell_unpack(cell_src, cell_size, cell_dst);
        }
        vita_tiles_slot_loaded(index);
        return 0;
    }
    t = &tile_from[index];
    t->src = (uint32_t)(uintptr_t)cell_src;
    t->at = (uint16_t)(at >> 5);
    t->size = (uint16_t)(cell_size >> 5);
    if (leave) {
        vita_tile_flags[index] |= STALE;
        now_c.tiles++;
        return 1;
    }
    vita_tile_flags[index] &= (uint8_t)~STALE;
    return 0;
}

/* its cell in BUFF, the tile's place in it; NULL when the slot's isn't known */
static const void* tile_source(int index) {
    const TILE* t = &tile_from[index];
    const void* src = (const void*)(uintptr_t)t->src;
    int size = t->size << 5;
    if (!ram_at(t->src) || size == 0 || size > SCRATCH_BYTES) {
        return NULL;
    }
    if (buff_cell != src || buff_size != size) {
        cell_unpack(src, size, BUFF);
        buff_cell = src, buff_size = size;
    }
    return BUFF + (t->at << 5);
}

/* a tile's side in texels, as sprite_tex_set cuts its cell: the cell's own, in 8 texels, before its packed bytes */
static int tile_side(const TILE* t) {
    const uint8_t* head = (const uint8_t*)(uintptr_t)t->src - 2;
    int least = head[0] < head[1] ? head[0] : head[1];
    if (head[0] * head[1] != t->size) {
        return 0;               /* not such a cell */
    }
    return least == 1 ? 8 : least == 2 ? 16 : 32;
}

static int tile_make(int index) {
    const void* texels = tile_source(index);
    vita_tile_flags[index] &= (uint8_t)~STALE;
    if (texels == NULL) {
        return 0;
    }
    vita_state_tex_quiet(index, texels);
    return 1;
}

static int16_t watched[VITA_TILE_SLOTS];
static int nwatched;

/* a flagged slot about to be drawn */
void vita_tiles_draw(int index) {
    if (rd_discard || vita_state_resim()) {
        return;
    }
    if (vita_tile_flags[index] & STALE) {
        buff_cell = NULL;       /* the cell as it is now: kept only in one go over the slots */
        if (tile_make(index)) {
            now_c.drawn++;
        } else {
            now_c.unknown++;
        }
    }
    if (vita_tile_flags[index] & WATCHED) {
        vita_tile_flags[index] &= (uint8_t)~WATCHED;
        watched[nwatched++] = (int16_t)index;   /* each slot once */
    }
}

/* ---- pictures ---- */

void vita_pic_begin(void) {
    in_pic = 1;
    pic_put_off = 0;
    pic_src = NULL;
}

void vita_pic_end(void) {
    in_pic = 0;
}

int vita_pic_unpack(void* src, void* dst) {
    if (!in_pic) {
        return 0;
    }
    pic_src = src, pic_dst = dst;
    pic_put_off = live;
    return pic_put_off;
}

static int pic_holds(int i, const PIC* want) {
    const NL_TEX* t = &nl_tex[PIC_FIRST + i];
    const PIC* r = &pic_real[i];
    return r->len != 0 && t->loaded && t->tex.serial == pic_serial[i] && r->src == want->src && r->len == want->len &&
           r->hash[0] == want->hash[0] && r->hash[1] == want->hash[1];
}

static int pic_same_bytes(const PIC* p) {
    uint32_t h[2];
    if (p->len == 0 || !ram_at(p->src)) {
        return 0;
    }
    pic_hash((const void*)(uintptr_t)p->src, p->len, h);
    return h[0] == p->hash[0] && h[1] == p->hash[1];
}

int vita_pic_reload(int index, const void* texels, void** src, void** dst) {
    int i = index - PIC_FIRST;
    if (!in_pic || !pic_put_off) {
        return 0;
    }
    pic_put_off = 0;
    *src = pic_src, *dst = pic_dst;
    if (i >= 0 && i < PICS && texels == pic_dst && !cuts_off && vita_state_resim() &&
        pic_real[i].src == (uint32_t)(uintptr_t)pic_src && pic_holds(i, &pic_real[i]) && pic_same_bytes(&pic_real[i])) {
        pic_from[i] = pic_real[i];
        now_c.pics++;
        return 1;
    }
    return 2;
}

static void pic_measure(PIC* p) {
    p->len = ram_at(p->src) ? pic_walk((const void*)(uintptr_t)p->src, NULL) : 0;
    if (p->len != 0) {
        pic_hash((const void*)(uintptr_t)p->src, p->len, p->hash);
    }
}

void vita_pic_loaded(int index) {
    int i = index - PIC_FIRST;
    if (!in_pic || i < 0 || i >= PICS) {
        return;
    }
    memset(&pic_from[i], 0, sizeof pic_from[i]);
    pic_from[i].src = (uint32_t)(uintptr_t)pic_src;
    if (live) {
        pic_measure(&pic_from[i]);      /* out of a session only where it came from: measured as one begins */
    }
    pic_real[i] = pic_from[i];
    pic_serial[i] = nl_tex[index].tex.serial;
    pic_fills[i] = host_fills;
}

unsigned vita_tiles_settle_pics(void) {
    unsigned n = 0;
    int i;
    for (i = 0; i < PICS; i++) {
        const PIC* p = &pic_from[i];
        if (p->src == 0 || !nl_tex[PIC_FIRST + i].loaded || pic_holds(i, p)) {
            continue;                   /* nothing there, the slot freed (none is drawn from it), or as it should be */
        }
        if (p->len == 0 && pic_real[i].len == 0 && pic_real[i].src == p->src) {
            continue;                   /* never measured, nor replaced */
        }
        buff_cell = NULL;
        if (pic_same_bytes(p) && pic_walk((const void*)(uintptr_t)p->src, (uint16_t*)BUFF) == p->len) {
            vita_state_tex_quiet(PIC_FIRST + i, BUFF);
            now_c.pics_back++, n++;
            pic_real[i] = *p;
            pic_serial[i] = nl_tex[PIC_FIRST + i].tex.serial;
        } else {
            now_c.unknown++;
            memset(&pic_from[i], 0, sizeof pic_from[i]);    /* not known: told once */
        }
    }
    return n;
}

/* ---- the library's other loads, and the rollback ---- */

int vita_tiles_owned(int index) {
    return (in_tiles && index >= TILE_FIRST && index < VITA_TILE_SLOTS && tile_from[index].src != 0) ||
           (in_pic && index >= PIC_FIRST && index < PIC_FIRST + PICS);
}

void vita_tiles_slot_loaded(int index) {
    if (index >= 0 && index < VITA_TILE_SLOTS) {
        memset(&tile_from[index], 0, sizeof tile_from[index]);
        vita_tile_flags[index] &= (uint8_t)~STALE;
    } else if (index >= PIC_FIRST && index < PIC_FIRST + PICS) {
        memset(&pic_from[index - PIC_FIRST], 0, sizeof pic_from[0]);
        memset(&pic_real[index - PIC_FIRST], 0, sizeof pic_real[0]);
    }
}

int vita_tiles_regions(void** at, size_t* size, const char** name, int max) {
    if (max < 2) {
        return 0;
    }
    at[0] = tile_from, size[0] = sizeof tile_from, name[0] = "tile_from";
    at[1] = pic_from, size[1] = sizeof pic_from, name[1] = "pic_from";
    return 2;
}

void vita_tiles_live(int on) {
    int i;
    if (on && !live) {
        for (i = 0; i < PICS; i++) {
            PIC* p = &pic_from[i];
            if (p->src == 0) {
                continue;
            }
            /* the one it was loaded from still, as far as is known: no disc read since */
            if (nl_tex[PIC_FIRST + i].loaded && nl_tex[PIC_FIRST + i].tex.serial == pic_serial[i] &&
                pic_fills[i] == host_fills) {
                pic_measure(p);
            } else {
                memset(p, 0, sizeof *p);
            }
            pic_real[i] = *p;
        }
        begin_c = last_c = now_c;
    } else if (!on && live) {
        vita_tiles_settle_pics();
        vita_tiles_settle();
    }
    live = on;
}

int vita_tiles_is_live(void) {
    return live;
}

void vita_tiles_put_back(void) {
    int i;
    for (i = TILE_FIRST; i < VITA_TILE_SLOTS; i++) {
        vita_tile_flags[i] |= STALE;
    }
}

void vita_tiles_settle(void) {
    int i;
    buff_cell = NULL;
    for (i = TILE_FIRST; i < VITA_TILE_SLOTS; i++) {
        if ((vita_tile_flags[i] & STALE) && tile_make(i)) {
            now_c.settled++;
        }
    }
}

/* ---- the stress test's checks ---- */

void vita_tiles_watch(int on) {
    int i;
    for (i = TILE_FIRST; i < VITA_TILE_SLOTS; i++) {
        vita_tile_flags[i] = (uint8_t)(on ? vita_tile_flags[i] | WATCHED : vita_tile_flags[i] & ~WATCHED);
    }
    if (on) {
        nwatched = 0;
    }
}

void vita_tiles_verify(void) {
    int i;
    vita_tiles_watch(0);
    buff_cell = NULL;
    for (i = 0; i < nwatched; i++) {
        int index = watched[i], side, same;
        const void* texels;
        if ((vita_tile_flags[index] & STALE) || (texels = tile_source(index)) == NULL) {
            continue;                           /* left out since it was drawn, or a slot something else loaded */
        }
        side = tile_side(&tile_from[index]);
        same = side != 0 ? nl_tex_corner_same(index, texels, side) : -1;
        now_c.unchecked += same < 0;
        now_c.checked += same >= 0;
        if (same == 0) {
            wrong("a sprite's tile", index);
            vita_state_tex_quiet(index, texels);
        }
    }
    nwatched = 0;
}

/* each picture loaded again from its source: the same texels keep their serial */
void vita_tiles_verify_pics(void) {
    int i;
    buff_cell = NULL;
    for (i = 0; i < PICS; i++) {
        const PIC* p = &pic_from[i];
        if (p->len == 0 || !pic_holds(i, p) || !pic_same_bytes(p) ||
            pic_walk((const void*)(uintptr_t)p->src, (uint16_t*)BUFF) != p->len) {
            continue;
        }
        vita_state_tex_quiet(PIC_FIRST + i, BUFF);
        now_c.pics_checked++;
        if (nl_tex[PIC_FIRST + i].tex.serial != pic_serial[i]) {
            wrong("a picture", PIC_FIRST + i);
            pic_serial[i] = nl_tex[PIC_FIRST + i].tex.serial;
        }
    }
}

void vita_tiles_report(const char* what, int whole) {
    const COUNTS *a = whole ? &begin_c : &last_c, *b = &now_c;
    host_log("stress: %s: left out of the frames run again: %u tiles of %u cells, %u pictures; made after all: %u tiles "
             "as they were drawn, %u at the disc's barriers, %u pictures put back; checked %u tiles drawn (%u couldn't be), %u pictures: "
             "%u WRONG, %u not known%s", what, b->tiles - a->tiles, b->cells - a->cells, b->pics - a->pics,
             b->drawn - a->drawn, b->settled - a->settled, b->pics_back - a->pics_back, b->checked - a->checked,
             b->unchecked - a->unchecked,
             b->pics_checked - a->pics_checked, b->wrong - a->wrong, b->unknown - a->unknown,
             cuts_off ? " (OFF: nothing left out any more)" : "");
    if (!whole) {
        last_c = now_c;
    }
}
