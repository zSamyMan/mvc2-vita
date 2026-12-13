/*
 * pause_look.c  A look at the fight's picture while it is paused
 *
 * The fight is held while it is paused, and its sprites and models are drawn again from what the last frame left: each
 * frame shown should have them as the one before had, the first paused as the last that was not. Here each is
 * compared, in what goes to the renderer (a sprite's place, texture, colours and palette; a model's mesh, matrix and
 * colours), and the differences told in the log, with a line for each pause. It only looks: nothing is changed.
 * The sprites are noted in every frame (the one before a pause isn't known for it until after), compared in a pause
 * only. No differences with a flicker seen on the screen would put it after this: the render thread.
 */

#include <string.h>

#include "naomi_host.h"
#include "net_tiles.h"
#include "pause_look.h"
#include "rd_list.h"
#include "../nl/nl_port.h"

extern RD_FRAME* rd_frame;

#define SPRITES 1024
#define OWN_SLOTS 16        /* the font and the pause's own words: they change with its menu */
#define TOLD_FIRST 5        /* lines of differences for a pause's first frame, against the last of the fight */
#define TOLD_PAUSE 12       /* and for its others */

typedef struct {
    int slot;
    RD_VTX v[4];
    uint16_t palette;
    const RD_TEXTURE* tex;
    /* as the renderer is given them, at the frame's end; the texels stay for 3 frames after they are let go (nl_tex.c) */
    const void* texels;
    int w, h, format;
    uint32_t serial;
} SPR;

typedef struct {
    SPR s[SPRITES];
    int n, over;
    unsigned frame;         /* host_frame's */
    uint32_t pal[1024];
    const RD_FRAME* rf;
    int ngroups;
} LOOK;

static LOOK look[2];
static int now_at, have_last;
static unsigned pause_seen;

static struct {
    int on, told_first, told, first;
    unsigned from, frames, differ, order, place, colour, bank, texels, palette, models, hidden, live;
} p;

void vita_pause_sprite(int slot, const RD_STATE* s, const RD_VTX* v) {
    LOOK* l = &look[now_at];
    SPR* o;
    if (rd_discard || slot < OWN_SLOTS) {
        return;
    }
    if (l->n == SPRITES) {
        l->over = 1;
        return;
    }
    o = &l->s[l->n++];
    o->slot = slot;
    memcpy(o->v, v, sizeof o->v);
    o->palette = s->palette;
    o->tex = s->tex;
}

/* the texels a sprite shows, from its corners' u and v: how many differ */
static int texels_differ(const SPR* a, const SPR* b) {
    float u0 = a->v[0].u, u1 = u0, v0 = a->v[0].v, v1 = v0;
    int size = a->format == RD_PAL4 || a->format == RD_PAL8 ? 1 : 2, x0, x1, y0, y1, x, y, n = 0;
    if (a->w != b->w || a->h != b->h || a->format != b->format) {
        return -1;
    }
    if (a->texels == b->texels) {
        return 0;
    }
    if (a->texels == NULL || b->texels == NULL) {
        return -1;
    }
    for (x = 1; x < 4; x++) {
        u0 = a->v[x].u < u0 ? a->v[x].u : u0, u1 = a->v[x].u > u1 ? a->v[x].u : u1;
        v0 = a->v[x].v < v0 ? a->v[x].v : v0, v1 = a->v[x].v > v1 ? a->v[x].v : v1;
    }
    x0 = (int)(u0 * a->w), x1 = (int)(u1 * a->w + 0.99f);
    y0 = (int)(v0 * a->h), y1 = (int)(v1 * a->h + 0.99f);
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > a->w ? a->w : x1, y1 = y1 > a->h ? a->h : y1;
    for (y = y0; y < y1; y++) {
        const uint8_t *ra = (const uint8_t*)a->texels + (size_t)y * a->w * size;
        const uint8_t *rb = (const uint8_t*)b->texels + (size_t)y * a->w * size;
        if (x1 > x0 && memcmp(ra + x0 * size, rb + x0 * size, (size_t)(x1 - x0) * size) != 0) {
            for (x = x0; x < x1; x++) {
                n += memcmp(ra + x * size, rb + x * size, (size_t)size) != 0;
            }
        }
    }
    return n;
}

static int told(void) {
    return p.frames == 1 ? p.told_first++ < TOLD_FIRST : p.told++ < TOLD_PAUSE;
}

static void sprites_compare(const LOOK* a, const LOOK* b, int* differ) {
    int i, n = a->n < b->n ? a->n : b->n;
    if (a->n != b->n) {
        for (i = 0; i < n && a->s[i].slot == b->s[i].slot; i++) {
        }
        p.order++, *differ = 1;
        if (told()) {
            host_log("pause: frame %u (%u of the pause): %d sprites, the frame before %d; the same slots up to number %d "
                     "(slot %03X, before %03X)", b->frame, p.frames, b->n, a->n, i, i < b->n ? b->s[i].slot : 0,
                     i < a->n ? a->s[i].slot : 0);
        }
        return;             /* not one to one */
    }
    for (i = 0; i < n; i++) {
        const SPR *x = &a->s[i], *y = &b->s[i];
        int k, slot = x->slot != y->slot, place = 0, colour = 0, bank = x->palette != y->palette, tex = 0, pal = 0;
        if (!slot) {
            int cols = y->format == RD_PAL4 ? 16 : y->format == RD_PAL8 ? 256 : 0;
            for (k = 0; k < 4; k++) {
                place |= x->v[k].x != y->v[k].x || x->v[k].y != y->v[k].y || x->v[k].z != y->v[k].z ||
                         x->v[k].u != y->v[k].u || x->v[k].v != y->v[k].v;
                colour |= x->v[k].base != y->v[k].base || x->v[k].offset != y->v[k].offset;
            }
            tex = texels_differ(x, y);
            if (!bank && cols != 0 && y->palette + cols <= 1024) {
                pal = memcmp(&a->pal[y->palette], &b->pal[y->palette], (size_t)cols * 4) != 0;
            }
        }
        if (!(slot | place | colour | bank | tex | pal)) {
            continue;
        }
        *differ = 1;
        p.order += slot, p.place += place, p.colour += colour, p.bank += bank, p.texels += tex != 0, p.palette += pal;
        if (told()) {
            host_log("pause: frame %u (%u of the pause): sprite %d of %d, slot %03X (before %03X):%s%s%s%s%s; %d texels; at "
                     "%.2f %.2f %.4f (before %.2f %.2f %.4f), colour %08X (%08X), palette %u (%u), serial %u (%u)",
                     b->frame, p.frames, i, n, y->slot, x->slot, slot ? " another slot" : "", place ? " PLACE" : "",
                     colour ? " COLOUR" : "", bank ? " PALETTE BANK" : pal ? " PALETTE'S COLOURS" : "",
                     tex ? " TEXELS" : "", tex, (double)y->v[0].x, (double)y->v[0].y, (double)y->v[0].z,
                     (double)x->v[0].x, (double)x->v[0].y, (double)x->v[0].z, (unsigned)y->v[0].base,
                     (unsigned)x->v[0].base, (unsigned)y->palette, (unsigned)x->palette, (unsigned)y->serial,
                     (unsigned)x->serial);
        }
    }
}

/* the models the GPU turns (the gauges, the stage); the frame before's record is the other of the renderer's two */
static void models_compare(const LOOK* a, const LOOK* b, int* differ) {
    const RD_FRAME *x = a->rf, *y = b->rf;
    int i;
    if (x == y) {
        return;
    }
    if (a->ngroups != b->ngroups) {
        p.models++, *differ = 1;
        if (told()) {
            host_log("pause: frame %u (%u of the pause): %d models' groups, the frame before %d", b->frame, p.frames,
                     b->ngroups, a->ngroups);
        }
        return;
    }
    for (i = 0; i < b->ngroups; i++) {
        const RD_GPU_DRAW *g = &x->groups[i], *h = &y->groups[i];
        int mesh = g->g.mesh != h->g.mesh, face = memcmp(g->g.face, h->g.face, sizeof g->g.face) != 0,
            light = memcmp(g->g.l, h->g.l, sizeof g->g.l) != 0 || g->g.ambient != h->g.ambient,
            place = memcmp(x->puts[g->put].m, y->puts[h->put].m, sizeof x->puts[0].m) != 0 ||
                    memcmp(g->wide, h->wide, sizeof g->wide) != 0;
        if (mesh | face | light | place) {
            p.models++, *differ = 1;
            if (told()) {
                host_log("pause: frame %u (%u of the pause): model group %d of %d (mesh %d, before %d):%s%s%s%s", b->frame,
                         p.frames, i, b->ngroups, h->g.mesh, g->g.mesh, mesh ? " another mesh" : "", place ? " PLACE" : "",
                         face ? " COLOUR" : "", light ? " LIGHT" : "");
            }
        }
    }
}

static void pause_over(void) {
    host_log("pause: over: %u frames shown from %u (%u in the rollback stress test): %u differed from the one before%s; "
             "sprites: %u of number or order, %u place, %u colour, %u palette bank, %u palette's colours, %u texels; "
             "%u models; %u frames without the fight", p.frames, p.from, p.live, p.differ,
             p.first ? " (the first one too, from the fight's last)" : "", p.order, p.place, p.colour,
             p.bank, p.palette, p.texels, p.models, p.hidden);
    memset(&p, 0, sizeof p);
}

void vita_pause_frame(int shown) {
    LOOK *b = &look[now_at], *a = &look[now_at ^ 1];
    int paused = host_pause_frames != pause_seen, i, differ = 0;
    pause_seen = host_pause_frames;
    if (!shown) {
        return;             /* not drawn: nothing noted, the next one shown decides */
    }
    b->frame = host_frame();
    b->rf = rd_frame, b->ngroups = rd_frame->ngroups;
    memcpy(b->pal, rd_palette, sizeof b->pal);
    for (i = 0; i < b->n; i++) {
        SPR* s = &b->s[i];
        s->texels = s->tex->texels, s->serial = s->tex->serial;
        s->w = s->tex->width, s->h = s->tex->height, s->format = s->tex->format;
    }
    if (!paused) {
        if (p.on) {
            pause_over();
        }
    } else {
        if (!p.on) {
            p.on = 1, p.from = b->frame;
        }
        p.frames++;
        p.live += (unsigned)vita_tiles_is_live();
        if (b->n == 0 || a->n == 0) {
            p.hidden++;     /* the training's menu, over a screen of its own */
        } else if (have_last && !a->over && !b->over) {
            sprites_compare(a, b, &differ);
            models_compare(a, b, &differ);
            p.differ += (unsigned)differ;
            p.first |= differ && p.frames == 1;
        }
    }
    have_last = 1;
    now_at ^= 1;
    look[now_at].n = look[now_at].over = 0;
}
