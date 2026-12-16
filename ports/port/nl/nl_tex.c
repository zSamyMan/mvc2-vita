/*
 * nl_tex.c  The NAOMI library's textures and palettes (nlcmntex, nlcmnpal, Kamui's texture loads)
 *
 * Textures are kept untwiddled, their palette bank chosen when drawn.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "naomi_host.h"
#include "nl_port.h"
#include "prof.h"

NL_TEX nl_tex[NL_MAX_TEX];
int nl_tex_offset;
static uint32_t serials;    /* each change of a texture's texels takes the next */

/* Kamui's texture types: the kind in bits 8-15, the texel format in 0-7 */

enum {
    KM_TWIDDLED = 1, KM_TWIDDLED_MM, KM_VQ, KM_VQ_MM, KM_PAL4, KM_PAL4_MM, KM_PAL8, KM_PAL8_MM,
    KM_RECTANGLE, KM_STRIDE = 0x0B, KM_TWIDDLED_RECTANGLE = 0x0D,
};

/* v's bits spread to the even bits */
static uint32_t spread(uint32_t v) {
    uint32_t i = 0, k;
    for (k = 0; v >> k; k++) {
        i |= (v >> k & 1) << (2 * k);
    }
    return i;
}

/* texel (x, y) of a twiddled texture is at col[x] + row[y] */
static uint32_t twiddle_col[1024], twiddle_row[1024];

/* an 8x8 block of a twiddled level is 64 texels in a row: texel (x + i, y + j) is AT(i, j) along */
#define SPREAD3(v) (((v) & 1) | ((v) & 2) << 1 | ((v) & 4) << 2)
#define AT(i, j) (SPREAD3(i) << 1 | SPREAD3(j))
#define ROW8(o, GET, j)                                                                                \
    ((o)[0] = GET(AT(0, j)), (o)[1] = GET(AT(1, j)), (o)[2] = GET(AT(2, j)), (o)[3] = GET(AT(3, j)),  \
     (o)[4] = GET(AT(4, j)), (o)[5] = GET(AT(5, j)), (o)[6] = GET(AT(6, j)), (o)[7] = GET(AT(7, j)))
#define BLOCK8(o, w, GET)                                                                              \
    (ROW8(o, GET, 0), ROW8((o) + (w), GET, 1), ROW8((o) + 2 * (w), GET, 2), ROW8((o) + 3 * (w), GET, 3), \
     ROW8((o) + 4 * (w), GET, 4), ROW8((o) + 5 * (w), GET, 5), ROW8((o) + 6 * (w), GET, 6),             \
     ROW8((o) + 7 * (w), GET, 7))
#define TEXEL(k) s[k]
#define NIBBLE(k) (uint8_t)(s[(k) >> 1] >> ((k) & 1) * 4 & 15)

static int blocks(int w, int h) {
    return w >= 8 && h >= 8 && (w & 7) == 0 && (h & 7) == 0;
}

static void twiddle_axes(uint32_t w, uint32_t h) {
    static uint32_t made_w, made_h;
    uint32_t n = w < h ? w : h, x, y;
    if (w == made_w && h == made_h) {
        return;
    }
    made_w = w;
    made_h = h;
    for (x = 0; x < w; x++) {
        twiddle_col[x] = (w > h ? x / n * n * n : 0) + (spread(x % n) << 1);
    }
    for (y = 0; y < h; y++) {
        twiddle_row[y] = (w > h ? 0 : y / n * n * n) + spread(y % n);
    }
}

/* the smaller levels come first, the 1x1 level after one texel of padding */
static uint32_t mip_offset(uint32_t n) {
    uint32_t t = 1, s;
    for (s = 1; s < n; s <<= 1) {
        t += s * s;
    }
    return t;
}

static int log_once(int type) {
    static int seen[64], n;
    int i;
    for (i = 0; i < n; i++) {
        if (seen[i] == type) {
            return 0;
        }
    }
    if (n < 64) {
        seen[n++] = type;
    }
    return 1;
}

/* 0 when the kind is not drawn yet */
static int unpack_level(int kind, int w, int h, const void* data, void* out) {
    const uint8_t* b = data;
    const uint16_t* p = data;
    const uint32_t* col = twiddle_col;
    int x, y;
    if (kind == KM_VQ || kind == KM_VQ_MM) {
        twiddle_axes((uint32_t)w / 2, (uint32_t)h / 2);
    } else if (kind != KM_RECTANGLE && kind != KM_STRIDE) {
        twiddle_axes((uint32_t)w, (uint32_t)h);
    }
    switch (kind) {
    case KM_PAL4:
    case KM_PAL4_MM:
        if (kind == KM_PAL4_MM) {
            b += (mip_offset((uint32_t)w) + 2) / 2;
        }
        if (blocks(w, h)) {
            for (y = 0; y < h; y += 8) {
                for (x = 0; x < w; x += 8) {
                    const uint8_t* s = b + ((col[x] + twiddle_row[y]) >> 1);
                    uint8_t* o = (uint8_t*)out + y * w + x;
                    if (x + 8 < w) {
                        __builtin_prefetch(b + ((col[x + 8] + twiddle_row[y]) >> 1));
                    }
                    BLOCK8(o, w, NIBBLE);
                }
            }
            return 1;
        }
        for (y = 0; y < h; y++) {
            uint32_t row = twiddle_row[y];
            for (x = 0; x < w; x++) {
                uint32_t i = col[x] + row;
                ((uint8_t*)out)[y * w + x] = (uint8_t)(b[i >> 1] >> ((i & 1) * 4) & 15);
            }
        }
        return 1;
    case KM_PAL8:
    case KM_PAL8_MM:
        if (kind == KM_PAL8_MM) {
            b += mip_offset((uint32_t)w) + 2;
        }
        if (blocks(w, h)) {
            for (y = 0; y < h; y += 8) {
                for (x = 0; x < w; x += 8) {
                    const uint8_t* s = b + col[x] + twiddle_row[y];
                    uint8_t* o = (uint8_t*)out + y * w + x;
                    if (x + 8 < w) {
                        __builtin_prefetch(b + col[x + 8] + twiddle_row[y]);
                    }
                    BLOCK8(o, w, TEXEL);
                }
            }
            return 1;
        }
        for (y = 0; y < h; y++) {
            const uint8_t* row = b + twiddle_row[y];
            for (x = 0; x < w; x++) {
                ((uint8_t*)out)[y * w + x] = row[col[x]];
            }
        }
        return 1;
    case KM_TWIDDLED:
    case KM_TWIDDLED_MM:
    case KM_TWIDDLED_RECTANGLE:
        if (kind == KM_TWIDDLED_MM) {
            p += mip_offset((uint32_t)w);
        }
        if (blocks(w, h)) {
            for (y = 0; y < h; y += 8) {
                for (x = 0; x < w; x += 8) {
                    const uint16_t* s = p + col[x] + twiddle_row[y];
                    uint16_t* o = (uint16_t*)out + y * w + x;
                    if (x + 8 < w) {
                        __builtin_prefetch(p + col[x + 8] + twiddle_row[y]);
                        __builtin_prefetch(p + col[x + 8] + twiddle_row[y] + 32);
                    }
                    BLOCK8(o, w, TEXEL);
                }
            }
            return 1;
        }
        for (y = 0; y < h; y++) {
            const uint16_t* row = p + twiddle_row[y];
            for (x = 0; x < w; x++) {
                ((uint16_t*)out)[y * w + x] = row[col[x]];
            }
        }
        return 1;
    case KM_VQ:
    case KM_VQ_MM: {
        /* a codebook of 256 2x2 blocks, then a byte a block, twiddled */
        const uint8_t* index = b + 2048;
        if (kind == KM_VQ_MM && w > 1) {
            uint32_t s;
            index += 1;
            for (s = 2; s < (uint32_t)w; s <<= 1) {
                index += (s / 2) * (s / 2);
            }
        }
        if (w == 1) {
            ((uint16_t*)out)[0] = p[index[0] * 4];
            return 1;
        }
        /* a block's texels in the codebook: (0, 0), (0, 1), (1, 0), (1, 1) */
        for (y = 0; y < h; y += 2) {
            const uint8_t* row = index + twiddle_row[y / 2];
            __builtin_prefetch(index + twiddle_row[y / 2 + (y + 2 < h)] + 64);
            uint16_t* o = (uint16_t*)out + y * w;
            for (x = 0; x < w; x += 2) {
                const uint16_t* c = p + row[col[x / 2]] * 4;
                o[x] = c[0];
                o[x + 1] = c[2];
                o[x + w] = c[1];
                o[x + w + 1] = c[3];
            }
        }
        return 1;
    }
    case KM_RECTANGLE:
    case KM_STRIDE:
        memcpy(out, p, (size_t)w * h * 2);
        return 1;
    default:
        return 0;
    }
}

static int mipmapped(int kind) {
    return kind == KM_TWIDDLED_MM || kind == KM_VQ_MM || kind == KM_PAL4_MM || kind == KM_PAL8_MM;
}

static size_t source_size(int kind, int w, int h);

/* The 3DS tiles a PAL4 square straight from its source, kept after the texels. A VQ square keeps only its source,
   unpacked when its GPU texture is made. */
static size_t source_kept(int type, int w, int h) {
#ifdef __3DS__
    int kind = type >> 8 & 0xff;
    if (w == h && w >= 8 && (w & (w - 1)) == 0) {
        if (kind == KM_PAL4) {
            return (size_t)w * h / 2;
        }
#ifndef CTR_SOFT
        if (kind == KM_VQ || kind == KM_VQ_MM) {
            return source_size(kind, w, h);
        }
#endif
    }
#endif
    return 0;
}

/* Without the software renderer nothing reads the texels of one drawn from its kept source, so they aren't
   made. Its source and texels are one to one: the same source is the same texels. */
static int texels_made(int type, int w, int h) {
#if defined(__3DS__) && !defined(CTR_SOFT)
    return source_kept(type, w, h) == 0;
#else
    (void)type, (void)w, (void)h;
    return 1;
#endif
}

static void set_mips(RD_TEXTURE* t, size_t texel);
static size_t texel_bytes(int type, int w, int h, size_t* texel);
static void texels_fresh(NL_TEX* t, size_t texel);
static void retire(void* texels);

/* a VQ square's texels from its kept source */
static void unpack_kept(const RD_TEXTURE* t, RD_TEXTURE* out) {
    int kind = t->levels > 0 ? KM_VQ_MM : KM_VQ, k;
    set_mips(out, 2);
    unpack_level(kind, t->width, t->height, t->texels, out->texels);
    for (k = 1; k <= t->levels; k++) {
        unpack_level(kind, t->width >> k, t->height >> k, t->texels, (void*)out->mip[k]);
    }
    out->unpack = NULL;
}

static int unpack_texels(RD_TEXTURE* t, int type, const void* data) {
    int kind = type >> 8 & 0xff, k;
    t->format = kind >= KM_PAL4 && kind <= KM_PAL8_MM ? (kind <= KM_PAL4_MM ? RD_PAL4 : RD_PAL8) : type & 0xff;
    t->unpack = NULL;
    if (!texels_made(type, t->width, t->height)) {
        if (kind == KM_VQ || kind == KM_VQ_MM) {
            size_t texel;
            t->unpack = unpack_kept;
            t->unpacked = (uint32_t)texel_bytes(type, t->width, t->height, &texel);
        }
        return 1;
    }
    if (!unpack_level(kind, t->width, t->height, data, t->texels)) {
        if (log_once(type)) {
            host_log("texture type %04X is not drawn yet", type);
        }
        return 0;
    }
    for (k = 1; k <= t->levels; k++) {
        unpack_level(kind, t->width >> k, t->height >> k, data, (void*)t->mip[k]);
    }
    return 1;
}

static void set_mips(RD_TEXTURE* t, size_t texel) {
    size_t at = (size_t)t->width * t->height * texel;
    int k;
    for (k = 1; k <= t->levels; k++) {
        t->mip[k] = (uint8_t*)t->texels + at;
        at += (size_t)(t->width >> k) * (t->height >> k) * texel;
    }
}

/* the kept source after the texels, or in their place where they aren't made */
static size_t source_at(int type, int w, int h, size_t bytes) {
    return texels_made(type, w, h) ? bytes : 0;
}

static void keep_source(NL_TEX* t, const void* src, size_t bytes) {
    size_t n = source_kept(t->type, t->tex.width, t->tex.height);
    void* at = n != 0 ? memcpy((uint8_t*)t->tex.texels + source_at(t->type, t->tex.width, t->tex.height, bytes), src, n)
                      : NULL;
    t->tex.twiddled = (t->type >> 8 & 0xff) == KM_PAL4 ? at : NULL;
}

/* a load that changes no texels keeps the serial */
static int unpack_again(NL_TEX* t, const void* src, size_t bytes, size_t texel) {
    size_t kept = source_kept(t->type, t->tex.width, t->tex.height), room = bytes + kept;
    void *old = t->tex.texels, *made;
    int ok;
    if (!texels_made(t->type, t->tex.width, t->tex.height)) {
        if (memcmp(old, src, kept) != 0) {
            texels_fresh(t, 0);     /* its kept source is what the renderer unpacks */
            keep_source(t, src, bytes);
            t->tex.serial = ++serials;
        }
        return 1;
    }
    made = host_try_malloc(room);
    if (made == NULL) {
        ok = unpack_texels(&t->tex, t->type, src);      /* no room for both */
        keep_source(t, src, bytes);
        t->tex.serial = ++serials;
        return ok;
    }
    t->tex.texels = made;
    set_mips(&t->tex, texel);
    ok = unpack_texels(&t->tex, t->type, src);
    if (ok && memcmp(old, made, bytes) == 0) {
        free(made);
        t->tex.texels = old;
        set_mips(&t->tex, texel);
        return 1;
    }
    retire(old);    /* a frame in flight may still read it */
    t->bytes = room;
    keep_source(t, src, bytes);
    t->tex.serial = ++serials;
    return ok;
}

/* the bytes unpack_level reads for the whole texture, its mip levels too; 0 for a kind it doesn't draw */
static size_t source_size(int kind, int w, int h) {
    uint32_t s, n = 0;
    switch (kind) {
    case KM_PAL4: return (size_t)w * h / 2;
    case KM_PAL4_MM: return (mip_offset((uint32_t)w) + 2) / 2 + (size_t)w * h / 2;
    case KM_PAL8: return (size_t)w * h;
    case KM_PAL8_MM: return mip_offset((uint32_t)w) + 2 + (size_t)w * h;
    case KM_TWIDDLED:
    case KM_TWIDDLED_RECTANGLE:
    case KM_RECTANGLE:
    case KM_STRIDE: return (size_t)w * h * 2;
    case KM_TWIDDLED_MM: return (mip_offset((uint32_t)w) + (size_t)w * h) * 2;
    case KM_VQ: return 2048 + (size_t)(w / 2) * (h / 2);
    case KM_VQ_MM:
        if (w == 1) {
            return 2048 + 1;
        }
        for (s = 2, n = 1; s < (uint32_t)w; s <<= 1) {
            n += (s / 2) * (s / 2);
        }
        return 2048 + n + (size_t)(w / 2) * (h / 2);
    default: return 0;
    }
}

#define ROR16(v) ((v) >> 16 | (v) << 16)

/* 64 bits of a texture's source, in two lanes of words: the same texels are not unpacked again */
static uint64_t source_hash64(const void* src, size_t n) {
    const uint32_t* p = src;
    const uint8_t* b8 = src;
    uint32_t a = (uint32_t)n ^ 0x2545F491u, b = 0x68E31DA4u, w;
    size_t i = 0;
    if (((uintptr_t)src & 3) == 0) {
        for (; i + 4 <= n / 4; i += 4) {
            if ((i & 7) == 0) {
                __builtin_prefetch(p + i + 64);    /* 256 bytes ahead: the game's RAM read cold, a line at a time */
            }
            a = (p[i] ^ ROR16(a)) * 0x9E3779B1u;
            b = (p[i + 1] ^ ROR16(b)) * 0x85EBCA77u;
            a = (p[i + 2] ^ ROR16(a)) * 0x9E3779B1u;
            b = (p[i + 3] ^ ROR16(b)) * 0x85EBCA77u;
        }
        i *= 4;
    }
    for (; i + 4 <= n; i += 4) {
        memcpy(&w, b8 + i, 4);
        a = (w ^ ROR16(a)) * 0x9E3779B1u;
    }
    for (; i < n; i++) {
        a = (b8[i] ^ ROR16(a)) * 0x9E3779B1u;
    }
    a = (a ^ ROR16(b)) * 0xC2B2AE3Du;
    b = (b ^ ROR16(a)) * 0x27D4EB2Fu;
    return (uint64_t)(a ^ a >> 15) << 32 | (b ^ b >> 13);
}

uint64_t nl_hash64(const void* src, size_t n) {
    return source_hash64(src, n);
}

static uint64_t loaded_hash[NL_MAX_TEX];    /* nl_tex[i]'s source when it was loaded, while hash_ok */
#ifdef __vita__
/* for SELECT + R's capture (nl_tex_dump_slots): each slot's last source, how it came (1 a load, 2 a reload) and in
   which frame */
static struct {
    const void* src;
    uint32_t frame;
    uint8_t how;
} slot_from[NL_MAX_TEX];
#endif
static uint8_t hash_ok[NL_MAX_TEX];

uint32_t host_fills;

/* MVC2_TEX_SKIP (on by default on the 3DS): a slot loaded again in the same frame from the same source, with no
   ROM or disc read since, is taken as the same without hashing it whole; on the PS Vita only if a sample of the
   source (sample_of) is the same too: the game writes sources itself (sprite cells to SPR_BUFF, files unpacked to
   TEX_ADRS) with no disc read to tell, and a rollback runs a frame's number again */
static struct {
    const void* src;
    uint32_t frame, fills, serial, sample;
} last_load[NL_MAX_TEX];

/* a source's sample: 32 pieces of 16 bytes evenly through it, its first and last among them (the whole of a small
   one): another texture written there differs in it all but surely, at some 600 bytes read, not up to 512 KB */
#ifdef __vita__
static uint32_t sample_of(const uint8_t* s, size_t n) {
    uint32_t h = (uint32_t)n * 0x9E3779B1u, w[4];
    size_t k, at;
    if (n <= 1024) {
        return (uint32_t)source_hash64(s, n);
    }
    for (k = 0; k < 32; k++) {
        at = (n - 16) * k / 31;
        memcpy(w, s + at, 16);
        h = ((h ^ w[0]) * 0x85EBCA77u) ^ ((w[1] ^ (h >> 15)) * 0xC2B2AE3Du) ^ w[2] ^ (w[3] << 7 | w[3] >> 25);
        h = h << 13 | h >> 19;
    }
    return h;
}
#endif

static int tex_skip(void) {
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("MVC2_TEX_SKIP");
#ifdef __3DS__
        on = e == NULL || strcmp(e, "0") != 0;
#else
        on = e != NULL && strcmp(e, "0") != 0;
#endif
    }
    return on;
}

static size_t texel_bytes(int type, int w, int h, size_t* texel) {
    int kind = type >> 8 & 0xff;
    size_t bytes;
    *texel = kind >= KM_PAL4 && kind <= KM_PAL8_MM ? 1 : 2;
    bytes = (size_t)w * h * *texel;
    return mipmapped(kind) && w == h ? bytes * 4 / 3 + *texel : bytes;
}

static void retire(void* texels);

/* A slot's texels about to change: a frame handed to the renderer may still read the ones it has (its snapshot points
   at them, and the render thread uploads them while the game makes the next frame), so the change goes into a new
   block, the old one retired until those frames are done. Written in place, a sprite's tile was seen as squares of
   another sprite, or half of each, and a block freed at once was soon another texture's. The old block's bytes are
   copied first (a kept source after the texels stays); in place only when there is no memory for a new one */
static void texels_fresh(NL_TEX* t, size_t texel) {
    void* fresh;
    if (t->tex.texels == NULL || t->bytes == 0 || (fresh = host_try_malloc(t->bytes)) == NULL) {
        return;
    }
    memcpy(fresh, t->tex.texels, t->bytes);
    retire(t->tex.texels);
    t->tex.texels = fresh;
    if (texel != 0) {
        set_mips(&t->tex, texel);
    }
}

#if defined(__3DS__) || defined(__vita__)
/* MVC2_TEX_KEEP_FREED=1: a small texture the game frees kept as it was, with its serial, while the kept ones come to
   no more than KEEP_MOST bytes; loaded again from a source of the same hash it is back as it was, unpacked again
   from none (the game frees its sprites' textures at a screen change and loads the same ones after). Any other load
   into the slot lets go of it as the free would have */
#ifdef __vita__
#define KEEP_ONE (64u << 10)        /* the Vita has the memory: the screens' sprites and fonts come back whole */
#define KEEP_MOST (16u << 20)
#else
#define KEEP_ONE 4096
#define KEEP_MOST (1u << 20)
#endif
static int keep_on = -1;
static uint8_t kept_freed[NL_MAX_TEX];
static size_t kept_bytes;
static uint32_t kept_back;

static int keep_freed(void) {
    if (keep_on < 0) {
        const char* e = getenv("MVC2_TEX_KEEP_FREED");
#ifdef __vita__
        keep_on = e == NULL || strcmp(e, "0") != 0;     /* on unless MVC2_TEX_KEEP_FREED=0 */
#else
        keep_on = e != NULL && strcmp(e, "0") != 0;
#endif
        if (keep_on) {
            host_log("textures: small ones the game frees kept, for the same source loaded again (MVC2_TEX_KEEP_FREED)");
        }
    }
    return keep_on;
}

static void kept_let_go(NL_TEX* t) {
    kept_freed[t - nl_tex] = 0;
    kept_bytes -= t->bytes;
    hash_ok[t - nl_tex] = 0;
    retire(t->tex.texels);
    t->tex.texels = NULL;
    t->tex.levels = 0;
    t->bytes = 0;
}

static void kept_let_go_all(void) {
    int i;
    for (i = 0; i < NL_MAX_TEX; i++) {
        if (kept_freed[i]) {
            kept_let_go(&nl_tex[i]);
        }
    }
}
#endif

#ifdef __vita__
#include <psp2/kernel/processmgr.h>
extern int vita_debug;      /* DEBUG_OPTIONS: the timing below only with the testing tools on */
/* a frame's texture loads taking 10 ms or more, in the log (the load frames' time on the game's thread) */
static unsigned tl_frame, tl_count, tl_hashed_kb, tl_skipped, tl_same, tl_unpacked;
static uint64_t tl_us, tl_pixels, tl_hash_us;
#endif

/* the texels are copied, so the game may reuse the memory */
static int tex_load(NL_TEX* t, const NLthd* thd) {
    int w = thd->width, h = thd->height, kind = thd->type >> 8 & 0xff, levels = 0;
    const void* src = host_ram_ptr(thd->address);
    size_t texel, bytes, room, n;
    uint64_t hash;
    if (w <= 0 || h <= 0 || w > 1024 || h > 1024) {
        return 0;
    }
    if (mipmapped(kind) && w == h) {
        while ((w >> levels) > 1) {
            levels++;
        }
    }
    bytes = texel_bytes(thd->type, w, h, &texel);
    n = source_size(kind, w, h);
    if (t->loaded && t->type == thd->type && t->tex.width == w && t->tex.height == h && t->tex.levels == levels &&
        n != 0 && hash_ok[t - nl_tex] && tex_skip() && last_load[t - nl_tex].src == src &&
        last_load[t - nl_tex].frame == host_frame() && last_load[t - nl_tex].fills == host_fills &&
        last_load[t - nl_tex].serial == t->tex.serial
#ifdef __vita__
        && last_load[t - nl_tex].sample == sample_of((const uint8_t*)src, n)
#endif
        ) {
#ifdef __vita__
        tl_skipped++;
#endif
        return 1;
    }
    last_load[t - nl_tex].src = src;
    last_load[t - nl_tex].frame = host_frame();
    last_load[t - nl_tex].fills = host_fills;
#ifdef __vita__
    uint64_t h0 = vita_debug ? sceKernelGetProcessTimeWide() : 0;
#endif
    hash = n != 0 ? source_hash64(src, n) : 0;
#ifdef __vita__
    last_load[t - nl_tex].sample = n != 0 ? sample_of((const uint8_t*)src, n) : 0;
    if (vita_debug) {
        tl_hash_us += sceKernelGetProcessTimeWide() - h0;
        tl_hashed_kb += (unsigned)(n >> 10);
    }
#endif
#if defined(__3DS__) || defined(__vita__)
    if (kept_freed[t - nl_tex]) {
        if (t->type == thd->type && t->tex.width == w && t->tex.height == h && t->tex.levels == levels && n != 0 &&
            loaded_hash[t - nl_tex] == hash) {
            kept_freed[t - nl_tex] = 0;
            kept_bytes -= t->bytes;
            kept_back++;
            t->loaded = 1;
            return 1;                                   /* the same source: the same texels and serial */
        }
        kept_let_go(t);
    }
#endif
    if (t->loaded && t->type == thd->type && t->tex.width == w && t->tex.height == h && t->tex.levels == levels) {
        if (n != 0 && hash_ok[t - nl_tex] && loaded_hash[t - nl_tex] == hash) {
#ifdef __vita__
            tl_same++;
#endif
            return 1;                                   /* the same source: the same texels and serial */
        }
#ifdef __vita__
        tl_unpacked++;
#endif
        t->loaded = unpack_again(t, src, bytes, texel);
        loaded_hash[t - nl_tex] = hash;
        hash_ok[t - nl_tex] = n != 0 && t->loaded;
        return t->loaded;
    }
    hash_ok[t - nl_tex] = 0;
    room = source_at(thd->type, w, h, bytes) + source_kept(thd->type, w, h);
    if (t->tex.texels != NULL) {
        retire(t->tex.texels);      /* a frame in flight may still read the slot's last texels: a new block */
        t->tex.texels = NULL;
        t->bytes = 0;
    }
    if (t->tex.texels == NULL || t->bytes < room) {
        t->tex.texels = host_try_malloc(room);
#if defined(__3DS__) || defined(__vita__)
        if (t->tex.texels == NULL && kept_bytes != 0) {
            kept_let_go_all();
            t->tex.texels = host_try_malloc(room);
        }
#endif
        t->bytes = room;
        if (t->tex.texels == NULL) {
            static int told;
            if (told++ < 8) {
                host_log("textures: no memory for a %dx%d texture of type %04X, %lu bytes: not drawn", w, h, thd->type,
                         (unsigned long)room);
            }
            return 0;
        }
    }
    t->tex.width = w;
    t->tex.height = h;
    t->tex.levels = levels;
    set_mips(&t->tex, texel);
    t->type = thd->type;
    t->loaded = unpack_texels(&t->tex, thd->type, src);
    keep_source(t, src, bytes);
    t->tex.serial = ++serials;
    loaded_hash[t - nl_tex] = hash;
    hash_ok[t - nl_tex] = n != 0 && t->loaded;
    return t->loaded;
}


#ifdef __vita__
static const void* src_of(const NLthd* thd) {
    return host_ram_ptr(thd->address);
}
#endif

#ifdef __vita__
void vita_tiles_slot_loaded(int index);     /* vita/net_tiles.c */
#endif

int nl_tex_load(NL_TEX* t, const NLthd* thd) {
    PROF_START(t0);
#ifdef __vita__
    uint64_t v0 = vita_debug ? sceKernelGetProcessTimeWide() : 0;
    if (vita_debug && host_frame() != tl_frame) {
        if (tl_us >= 10000) {
            host_log("tex: frame %u: %u loads, %u K texels, in %.1f ms (hashing %u KB %.1f ms; %u skipped, %u the same, "
                     "%u unpacked again)", tl_frame, tl_count, (unsigned)(tl_pixels >> 10), tl_us / 1000.0, tl_hashed_kb,
                     tl_hash_us / 1000.0, tl_skipped, tl_same, tl_unpacked);
        }
        tl_frame = host_frame(), tl_count = 0, tl_us = 0, tl_pixels = 0;
        tl_hash_us = 0, tl_hashed_kb = tl_skipped = tl_same = tl_unpacked = 0;
    }
#endif
    int r = tex_load(t, thd);
#ifdef __vita__
    vita_tiles_slot_loaded((int)(t - nl_tex));
#endif
    last_load[t - nl_tex].serial = t->tex.serial;
#ifdef __vita__
    slot_from[t - nl_tex].src = host_ram_ptr(thd->address);
    slot_from[t - nl_tex].frame = host_frame();
    slot_from[t - nl_tex].how = 1;
#endif
#ifdef __vita__
    /* the stage's (0xC10 on) and the effects' (0xC50 on) slots, each content as it comes (a log's swapped texture
       named by its source's hash, the disc's files hashed the same way to tell whose it is) */
    {
        static uint64_t told_hash[0x80];
        unsigned at = (unsigned)(t - nl_tex) - 0xC10u;
        if (vita_debug && at < 0x80u && hash_ok[t - nl_tex] && told_hash[at] != loaded_hash[t - nl_tex]) {
            told_hash[at] = loaded_hash[t - nl_tex];
            host_log("tex: slot %03X (%s %u) frame %u: %dx%d type %04X, source %p, hash %016llX, serial %u",
                     (unsigned)(t - nl_tex), at < 0x40u ? "stage" : "effects", at & 0x3Fu, host_frame(), t->tex.width,
                     t->tex.height, (unsigned)t->type, src_of(thd), (unsigned long long)loaded_hash[t - nl_tex],
                     (unsigned)t->tex.serial);
        }
    }
    if (vita_debug) {
        tl_us += sceKernelGetProcessTimeWide() - v0;
    }
    tl_count++;
    tl_pixels += (uint64_t)t->tex.width * (uint64_t)t->tex.height;
#endif
    PROF_STOP(PZ_NL_TEX, t0);
    return r;
}

/* The sprites' tiles, reloaded every frame, come back to the same cells as they animate: recent ones are kept
   by their source's hash with their serial, and their texels where they are made. Only kinds whose texels and
   source are one to one are kept, so new source is new texels. */
#define CACHE_WAYS 4
#define CACHE_SETS 64
#define CACHE_SOURCE 512
#define CACHE_TEXELS 1024

typedef struct {
    uint64_t hash;
    uint32_t serial, used;
    uint16_t type, width, height;
} CACHED;

static CACHED cache[CACHE_SETS][CACHE_WAYS];
static uint8_t (*cache_texels)[CACHE_WAYS][CACHE_TEXELS];
static uint32_t cache_clock;

static size_t source_bytes(int kind, int w, int h) {
    switch (kind) {
    case KM_PAL4: return (size_t)w * h / 2;
    case KM_PAL8: return (size_t)w * h;
    case KM_TWIDDLED:
    case KM_TWIDDLED_RECTANGLE:
    case KM_RECTANGLE: return (size_t)w * h * 2;
    default: return 0;
    }
}

/* 0 when the reload is not one the cache takes */
static int reload_cached(NL_TEX* t, const uint8_t* src, size_t bytes) {
    int kind = t->type >> 8 & 0xff, i, made = texels_made(t->type, t->tex.width, t->tex.height);
    size_t n = source_bytes(kind, t->tex.width, t->tex.height), at = (size_t)(t - nl_tex);
    uint64_t h;
    CACHED *set, *e = NULL;
    if (n == 0 || n > CACHE_SOURCE || (n & 3) != 0 || bytes > CACHE_TEXELS || t->tex.levels != 0) {
        return 0;
    }
    if (made && cache_texels == NULL && (cache_texels = host_try_calloc(CACHE_SETS, sizeof *cache_texels)) == NULL) {
        return 0;
    }
    h = source_hash64(src, n);
    if (hash_ok[at] && loaded_hash[at] == h) {
        return 1;       /* the source it has */
    }
    set = cache[h % CACHE_SETS];
    for (i = 0; i < CACHE_WAYS; i++) {
        CACHED* c = &set[i];
        if (c->serial != 0 && c->hash == h && c->type == t->type && c->width == t->tex.width && c->height == t->tex.height) {
            c->used = ++cache_clock;
            if (t->tex.serial != c->serial) {
                size_t texel;
                texel_bytes(t->type, t->tex.width, t->tex.height, &texel);
                texels_fresh(t, texel);
                if (made) {
                    memcpy(t->tex.texels, cache_texels[h % CACHE_SETS][i], bytes);
                }
                keep_source(t, src, bytes);
                t->tex.serial = c->serial;
            }
            loaded_hash[at] = h;
            hash_ok[at] = 1;
            return 1;
        }
        if (e == NULL || c->used < e->used) {
            e = c;
        }
    }
    {
        size_t texel;
        uint8_t* out = made ? cache_texels[h % CACHE_SETS][e - set] : NULL;
        if (made && !unpack_level(kind, t->tex.width, t->tex.height, src, out)) {
            return 0;
        }
        texel_bytes(t->type, t->tex.width, t->tex.height, &texel);
        texels_fresh(t, texel);
        if (made) {
            memcpy(t->tex.texels, out, bytes);
        }
    }
    keep_source(t, src, bytes);
    e->type = (uint16_t)t->type;
    e->width = (uint16_t)t->tex.width;
    e->height = (uint16_t)t->tex.height;
    e->hash = h;
    e->serial = t->tex.serial = ++serials;
    e->used = ++cache_clock;
    loaded_hash[at] = h;
    hash_ok[at] = 1;
    return 1;
}

int nl_tex_reload(NL_TEX* t, const void* texels) {
    size_t texel, bytes;
    PROF_START(t0);
    if (!t->loaded) {
        return 0;
    }
    bytes = texel_bytes(t->type, t->tex.width, t->tex.height, &texel);
    if (!reload_cached(t, texels, bytes)) {
        hash_ok[t - nl_tex] = 0;
        unpack_again(t, texels, bytes, texel);
    }
#ifdef __vita__
    slot_from[t - nl_tex].src = texels;
    slot_from[t - nl_tex].frame = host_frame();
    slot_from[t - nl_tex].how = 2;
#endif
    PROF_STOP(PZ_NL_TEX, t0);
    return 1;
}

/* the stress test's check of a sprite's tile (vita/net_tiles.c): does the slot show what texels would, in its first
   side by side texels? A small tile is the first corner of its slot; the rest comes from whatever follows it in the
   game's memory and is never drawn. -1 when it can't be told */
int nl_tex_corner_same(int index, const void* texels, int side) {
    static uint8_t made[32 * 32];
    const NL_TEX* t;
    const uint8_t* have;
    int y;
    if (index < 0 || index >= NL_MAX_TEX) {
        return -1;
    }
    t = &nl_tex[index];
    if (!t->loaded || (t->type >> 8 & 0xff) != KM_PAL4 || t->tex.width != 32 || t->tex.height != 32 || side > 32 ||
        !texels_made(t->type, 32, 32) || t->tex.texels == NULL || !unpack_level(KM_PAL4, 32, 32, texels, made)) {
        return -1;
    }
    have = t->tex.texels;
    for (y = 0; y < side; y++) {
        if (memcmp(have + y * 32, made + y * 32, (size_t)side) != 0) {
            return 0;
        }
    }
    return 1;
}

/* Texels the game has freed, given back once RETIRE_FRAMES more frames have gone to the renderer: a frame in flight
   may still read them. */
#define RETIRE_FRAMES 3

typedef struct {
    void* texels;
    uint32_t drawn;
} RETIRED;

static RETIRED* retired;
static int nretired, retired_room;
static uint32_t drawn;          /* frames given to the renderer */

static void retire(void* texels) {
    if (texels == NULL) {
        return;
    }
    if (nretired == retired_room) {
        int room = retired_room != 0 ? retired_room * 2 : 512;
        RETIRED* r = host_try_malloc(sizeof *r * (size_t)room);
        if (r == NULL) {
            free(texels);       /* nothing points at them: the slot's pointer is cleared */
            return;
        }
        if (nretired != 0) {
            memcpy(r, retired, sizeof *r * (size_t)nretired);
        }
        free(retired);
        retired = r;
        retired_room = room;
    }
    retired[nretired].texels = texels;
    retired[nretired].drawn = drawn;
    nretired++;
}

static void retire_all(void) {
    int i;
    for (i = 0; i < nretired; i++) {
        free(retired[i].texels);
    }
    free(retired);
    retired = NULL;
    nretired = retired_room = 0;
}

void nl_tex_frame(void) {
    int i, n = 0;
    if (!rd_discard) {
        drawn++;
    }
#if defined(__3DS__) || defined(__vita__)
    if (keep_on > 0 && host_frame() % 600 == 0) {
        host_log("textures: %lu freed ones loaded again from the same source, %lu KB kept (MVC2_TEX_KEEP_FREED)",
                 (unsigned long)kept_back, (unsigned long)(kept_bytes >> 10));
    }
#endif
    if (nretired == 0) {
        return;
    }
    for (i = 0; i < nretired; i++) {
        if (drawn - retired[i].drawn >= RETIRE_FRAMES) {
            free(retired[i].texels);
        } else {
            retired[n++] = retired[i];
        }
    }
    nretired = n;
    if (n == 0) {
        retire_all();
    }
}

void nl_tex_free(NL_TEX* t) {
#if defined(__3DS__) || defined(__vita__)
    if (t->loaded && hash_ok[t - nl_tex] && t->bytes <= KEEP_ONE && kept_bytes + t->bytes <= KEEP_MOST && keep_freed()) {
        kept_freed[t - nl_tex] = 1;
        kept_bytes += t->bytes;
        t->loaded = 0;
        return;
    }
    if (kept_freed[t - nl_tex]) {
        kept_let_go(t);
        return;
    }
#endif
    t->loaded = 0;
    retire(t->tex.texels);
    t->tex.texels = NULL;
    t->tex.levels = 0;
    t->bytes = 0;
}

/* when the board stops */
void nl_tex_free_all(void) {
    int i;
#if defined(__3DS__) || defined(__vita__)
    if (kept_back != 0) {
        host_log("textures: %lu freed ones loaded again from the same source (MVC2_TEX_KEEP_FREED)",
                 (unsigned long)kept_back);
    }
    memset(kept_freed, 0, sizeof kept_freed);
    kept_bytes = 0;
    kept_back = 0;
#endif
    retire_all();
    for (i = 0; i < NL_MAX_TEX; i++) {
        free(nl_tex[i].tex.texels);     /* the mip levels too */
        nl_tex[i].tex.texels = NULL;
        nl_tex[i].tex.levels = 0;
        nl_tex[i].bytes = 0;
        nl_tex[i].loaded = 0;
    }
}

void nlInitCommonTexture(int* work, int nbLoadTex, int nbMaxTex) {
    (void)work;
    (void)nbLoadTex;
    (void)nbMaxTex;
    nl_tex_offset = 0;
}

void nlSetCommonTextureOffset(int ofs) {
    nl_tex_offset = ofs;
}

void nlFreeCommonTextureAll(void) {
    int i;
    for (i = 0; i < NL_MAX_TEX; i++) {
        nl_tex_free(&nl_tex[i]);
    }
}

void vita_state_tex_reload(int index, const void* texels) __attribute__((weak));  /* vita/net_state.c: rollback */

int nlCommonTextureReloadA(int index, const void* texels) {
    int ok;
    if (index < 0 || index >= NL_MAX_TEX) {
        return 0;
    }
    ok = nl_tex_reload(&nl_tex[index], texels);
    if (ok && vita_state_tex_reload != NULL) {
        vita_state_tex_reload(index, texels);
    }
    return ok;
}

/* palettes */

static uint16_t pal_work[1024];
static int pal_dirty;
static int pal_mode = 2;    /* NL_PALETTE_4444 */
int nl_palette_direct;

void nlInitPalette(void* work, int n) {
    (void)work;
    (void)n;
    memset(pal_work, 0, sizeof pal_work);
    pal_dirty = 1;
}

void nlPaletteDirectMode(int on) {
    nl_palette_direct = on;
}

void nlSetPaletteMode(int mode) {
    pal_mode = mode;
    pal_dirty = 1;
}

void nlSetPaletteData(int no, const uint16_t* colours, int n) {
    if (no < 0 || no >= 1024) {
        return;
    }
    if (n > 1024 - no) {
        n = 1024 - no;
    }
    memcpy(&pal_work[no], colours, (size_t)n * 2);
    pal_dirty = 1;
}

/* sprite.c's name for it */
void func_0C1ED250(uint32_t no, const uint16_t* colours, int n) {
    nlSetPaletteData((int)no, colours, n);
}

static uint32_t argb(uint16_t c) {
    switch (pal_mode) {
    case 0:     /* 1555 */
        return (c & 0x8000 ? 0xFF000000u : 0) | (uint32_t)((c >> 10 & 31) * 255 / 31) << 16 |
               (uint32_t)((c >> 5 & 31) * 255 / 31) << 8 | (uint32_t)((c & 31) * 255 / 31);
    case 1:     /* 565 */
        return 0xFF000000u | (uint32_t)((c >> 11) * 255 / 31) << 16 | (uint32_t)((c >> 5 & 63) * 255 / 63) << 8 |
               (uint32_t)((c & 31) * 255 / 31);
    default:    /* 4444 */
        return (uint32_t)(c >> 12) * 0x11000000u | (uint32_t)(c >> 8 & 15) * 0x110000u | (uint32_t)(c >> 4 & 15) * 0x1100u |
               (uint32_t)(c & 15) * 0x11u;
    }
}

void nlLoadCorePaletteData(void) {
    int i;
    if (!pal_dirty) {
        return;
    }
    for (i = 0; i < 1024; i++) {
        rd_palette[i] = argb(pal_work[i]);
    }
    rd_palette_serial++;
    pal_dirty = 0;
}

void nlFreePaletteAll(void) {
}

/* the palette and the textures' offset, for a rollback's save (vita/net_state.c) */
int nl_tex_state_regions(void** at, size_t* size, const char** name, int max) {
    void* a[5] = { pal_work, &pal_dirty, &pal_mode, &nl_palette_direct, &nl_tex_offset };
    size_t s[5] = { sizeof pal_work, sizeof pal_dirty, sizeof pal_mode, sizeof nl_palette_direct, sizeof nl_tex_offset };
    const char* nm[5] = { "pal_work", "pal_dirty", "pal_mode", "nl_palette_direct", "nl_tex_offset" };
    int n = 0;
    for (; n < 5 && n < max; n++) {
        at[n] = a[n], size[n] = s[n], name[n] = nm[n];
    }
    return n;
}

#ifdef __vita__
/* SELECT + R's capture (rd_vgl.c's dump_batches): the slot a renderer's texture key is, -1 none */
int nl_tex_slot_of(const void* key) {
    const uint8_t* k = (const uint8_t*)key;
    if (k < (const uint8_t*)nl_tex || k >= (const uint8_t*)(nl_tex + NL_MAX_TEX)) {
        return -1;
    }
    return (int)((k - (const uint8_t*)nl_tex) / sizeof(NL_TEX));
}

/* and the slots its batches drew with: texslots_<frame>.txt, a line a slot (its size, type, serial now and drawn,
   its source's place, how and when it came, the hash it was loaded with and the source's hash now, where its bytes
   are in the .bin), and texslots_<frame>.bin, each slot's source bytes as they are now then its texels (a palette
   kind's a byte a texel, else 16 bits). Read on the render thread while the game goes on: a slot changed since the
   frame was drawn shows a serial other than the drawn one */
void vita_write_later_own(const char* path, void* data, size_t len, int atomic);    /* vita_file.c */

void nl_tex_dump_slots(const char* dir, unsigned frame, const int* slots, const uint32_t* drawn, int n) {
    char name[128];
    size_t room = 256 + (size_t)n * 200, used = 0, bin_len = 0;
    char* txt;
    uint8_t* bin;
    long at = 0;
    int i;
    /* both made in memory and written on the card writer's thread (written here with fwrite, the render thread held
       about 20 s on a slow card: the screen stopped) */
    for (i = 0; i < n; i++) {
        const NL_TEX* t = &nl_tex[slots[i]];
        size_t texel = 0;
        if (t->loaded && slot_from[slots[i]].src != NULL) {
            bin_len += source_size(t->type >> 8 & 0xff, t->tex.width, t->tex.height);
        }
        if (t->loaded && t->tex.texels != NULL) {
            bin_len += texel_bytes(t->type, t->tex.width, t->tex.height, &texel);
        }
    }
    txt = malloc(room);
    bin = malloc(bin_len > 0 ? bin_len : 1);
    if (txt == NULL || bin == NULL) {
        free(txt);
        free(bin);
        host_log("tex: the capture's slots not written: no room for %u KB", (unsigned)(bin_len >> 10));
        return;
    }
    used += (size_t)snprintf(txt + used, room - used,
                             "# slot w h type serial drawn_serial loaded how(1 load,2 reload) frame src hash_loaded(ok) "
                             "hash_src_now src_off src_len texels_off texels_len texel_bytes\n");
    for (i = 0; i < n && used < room; i++) {
        const NL_TEX* t = &nl_tex[slots[i]];
        int kind = t->type >> 8 & 0xff;
        size_t srclen = t->loaded ? source_size(kind, t->tex.width, t->tex.height) : 0, texel = 0, tb = 0;
        const void* src = slot_from[slots[i]].src;
        uint64_t now = 0;
        long so = -1, to = -1;
        if (t->loaded) {
            tb = texel_bytes(t->type, t->tex.width, t->tex.height, &texel);
        }
        if (src != NULL && srclen != 0 && (size_t)at + srclen <= bin_len) {
            now = source_hash64(src, srclen);
            so = at;
            memcpy(bin + at, src, srclen);
            at += (long)srclen;
        }
        if (t->tex.texels != NULL && tb != 0 && (size_t)at + tb <= bin_len) {
            to = at;
            memcpy(bin + at, t->tex.texels, tb);
            at += (long)tb;
        }
        used += (size_t)snprintf(txt + used, room - used,
                                 "%03X %d %d %04X %u %u %d %u %u %p %016llX(%d) %016llX %ld %u %ld %u %u\n", slots[i],
                                 t->tex.width, t->tex.height, (unsigned)t->type, (unsigned)t->tex.serial,
                                 (unsigned)drawn[i], t->loaded, (unsigned)slot_from[slots[i]].how,
                                 (unsigned)slot_from[slots[i]].frame, src, (unsigned long long)loaded_hash[slots[i]],
                                 hash_ok[slots[i]], (unsigned long long)now, so, (unsigned)srclen, to, (unsigned)tb,
                                 (unsigned)texel);
    }
    if (used > room) {
        used = room;
    }
    snprintf(name, sizeof name, "%stexslots_%06u.bin", dir, frame);
    vita_write_later_own(name, bin, (size_t)at, 0);
    snprintf(name, sizeof name, "%stexslots_%06u.txt", dir, frame);
    vita_write_later_own(name, txt, used, 0);
    host_log("tex: the capture's %d slots to texslots_%06u.txt/.bin (%u KB, the card writer's)", n, frame,
             (unsigned)(at >> 10));
}
#endif
