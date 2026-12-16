/*
 * net_state.c  Rollback's saves (ports/MULTIPLAYER.md, ports/GEKKONET.md): the game's state between two frames kept
 * in a ring and put back, for the session's rollback and the debug menu's ROLLBACK STRESS (net_gekko.c).
 *
 * What a frame's state is here:
 *   - the game's statics: its data and bss (dc_program.span, 1.37 MB);
 *   - the Dreamcast's RAM it runs in (32 MB at 0x8C000000);
 *   - the game's thread, stopped in nlWaitVSync between two frames: its registers (r4-r11, sp, lr, d8-d15, FPSCR:
 *     the ones a call keeps; newlib's setjmp leaves the VFP's out) and its stack from there up. The game thread saves
 *     them itself at the frame's end (naomi_board.c's nlWaitVSync asks vita_state_save_ctx), and puts them back
 *     itself when woken for the frame after a restore (vita_state_after_switch): the stack copied back from a frame
 *     48 KB further down, then the registers loaded, which lands in vita_state_save_ctx as it was;
 *   - the port's statics the game reads (the board's frame count and timer, its interrupt handlers and mask, the pads'
 *     last buttons, the general timer, the palette, the library's random numbers).
 *
 * The RAM: no room for a copy of its 32 MB, so only a set of its 1 KB blocks is kept: the fight's work, and the
 * blocks seen changing (vita_state_live_sample).
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"
#include "net_tiles.h"
#include "naomi_input.h"
#include "vita_sys.h"

void naomi_run_frame(void);
int vita_net_active(void);

/* ---- the game thread's registers and stack ---- */

typedef struct {
    uint32_t w[27];     /* r4-r11, sp, lr; d8-d15; FPSCR */
} CTX;

/* the registers a call keeps into c: 0 now, 1 when ctx_load lands here again */
__attribute__((naked, noinline, returns_twice)) static int ctx_save(CTX* c) {
    (void)c;
    __asm__ volatile(
        "mov ip, sp\n"
        "stmia r0!, {r4-r11, ip, lr}\n"
        "vstmia r0!, {d8-d15}\n"
        "vmrs r1, fpscr\n"
        "str r1, [r0]\n"
        "movs r0, #0\n"
        "bx lr\n");
}

__attribute__((naked, noinline, noreturn)) static void ctx_load(const CTX* c) {
    (void)c;
    __asm__ volatile(
        "ldmia r0!, {r4-r11, ip, lr}\n"
        "vldmia r0!, {d8-d15}\n"
        "ldr r1, [r0]\n"
        "vmsr fpscr, r1\n"
        "mov sp, ip\n"
        "movs r0, #1\n"
        "bx lr\n");
}

static volatile int want_ctx, have_ctx, want_restore, resim, always_ctx;
static CTX ctx;
static uint8_t* stack_copy;
static uint32_t stack_len, stack_room, stack_most;
static uintptr_t stack_top, ctx_sp;
static SceUID stack_owner;      /* the game thread whose stack_top it is (a program started again has a new one) */

/* a saved frame's game thread: its registers and stack (the capture's copy, kept with the rest of its state) */
typedef struct {
    CTX ctx;
    uint8_t* stack;
    uint32_t len, room;
    uintptr_t sp;
} THREAD_STATE;

static const THREAD_STATE* restore_from;

/* the last capture into t: 0 without one */
static int thread_keep(THREAD_STATE* t) {
    if (!have_ctx) {
        return 0;
    }
    if (stack_len > t->room) {
        free(t->stack);
        t->room = (stack_len + 0xFFFu) & ~0xFFFu;
        t->stack = malloc(t->room);
        if (t->stack == NULL) {
            t->room = 0;
            return 0;
        }
    }
    t->ctx = ctx;
    memcpy(t->stack, stack_copy, stack_len);
    t->len = stack_len, t->sp = ctx_sp;
    return 1;
}

/* the game thread, in nlWaitVSync before it gives way: its registers and stack kept when asked; 1 when a restore
   landed here (the frame after the saved one begins: nlWaitVSync returns at once) */
int vita_state_save_ctx(void) {
    uint32_t len;
    if (!want_ctx) {
        return 0;
    }
    if (ctx_save(&ctx) != 0) {
        return 1;
    }
    if (stack_top == 0 || stack_owner != sceKernelGetThreadId()) {
        SceKernelThreadInfo ti;
        memset(&ti, 0, sizeof ti);
        ti.size = sizeof ti;
        if (sceKernelGetThreadInfo(0, &ti) < 0) {
            want_ctx = 0;
            return 0;
        }
        stack_top = (uintptr_t)ti.stack + ti.stackSize;
        stack_owner = sceKernelGetThreadId();
    }
    ctx_sp = ctx.w[8];
    len = (uint32_t)(stack_top - ctx_sp);
    if (len > stack_room) {
        free(stack_copy);
        stack_room = (len + 0xFFFu) & ~0xFFFu;
        stack_copy = malloc(stack_room);
        if (stack_copy == NULL) {
            stack_room = 0;
            want_ctx = 0;
            return 0;
        }
    }
    memcpy(stack_copy, (const void*)ctx_sp, len);
    stack_len = len;
    stack_most = len > stack_most ? len : stack_most;
    want_ctx = always_ctx;
    have_ctx = 1;
    return 0;
}

/* the stack copied back, from a frame below all of it, then the registers: never returns */
__attribute__((noinline, noreturn)) static void restore_copy(volatile uint8_t* below) {
    uintptr_t sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    (void)below;
    if (sp + 256 > restore_from->sp) {
        host_log("state: the stack can't be put back (sp %08X, saved %08X)", (unsigned)sp, (unsigned)restore_from->sp);
        abort();
    }
    memcpy((void*)restore_from->sp, restore_from->stack, restore_from->len);
    ctx_load(&restore_from->ctx);
}

__attribute__((noinline, noreturn)) static void restore_jump(void) {
    volatile uint8_t pad[48 * 1024];
    pad[0] = 0;
    restore_copy(pad);
}

/* the game thread, woken in nlWaitVSync: the saved frame's registers and stack back when a restore asked */
void vita_state_after_switch(void) {
    if (!want_restore) {
        return;
    }
    want_restore = 0;
    restore_jump();
}

/* a resimulated frame: not handed to the renderer, nor its textures' frame counted (naomi_board.c) */
int vita_state_resim(void) {
    return resim;
}

extern int rd_discard;  /* render/rd.c: the frame's drawing dropped (its models not even turned and lit) */

#ifdef MVC2_PC_GUEST
int vita_pc_guest_hiding(void);      /* pc_guest.c */
#endif

static void resim_set(int on) {
    resim = on;
#ifdef MVC2_PC_GUEST
    rd_discard = on || vita_pc_guest_hiding();
#else
    rd_discard = on;
#endif
}

/* ---- the port's statics the game reads ---- */

#define REGIONS 44

typedef struct {
    void* at;
    size_t size;
    const char* name;
} REGION;

int board_state_regions(void** at, size_t* size, const char** name, int max);    /* naomi_board.c */
int shinobi_state_regions(void** at, size_t* size, const char** name, int max);  /* dc_shinobi.c */
int nl_tex_state_regions(void** at, size_t* size, const char** name, int max);   /* nl_tex.c */
int nl_xmtr_state_regions(void** at, size_t* size, const char** name, int max);  /* nl_xmtr.c: the matrices */
int dc_mods_state_regions(void** at, size_t* size, const char** name, int max);   /* dc_mods.c: the REMATCH */
extern uint32_t nl_random_next;

static REGION regions[REGIONS];
static int nregions;
static size_t regions_bytes;

static void regions_find(void) {
    void* at[REGIONS];
    size_t size[REGIONS];
    const char* name[REGIONS];
    int n = 0, i;
    if (nregions > 0) {
        return;
    }
    n += board_state_regions(at + n, size + n, name + n, REGIONS - n);
    n += shinobi_state_regions(at + n, size + n, name + n, REGIONS - n);
    n += nl_tex_state_regions(at + n, size + n, name + n, REGIONS - n);
    n += nl_xmtr_state_regions(at + n, size + n, name + n, REGIONS - n);
    n += vita_tiles_regions(at + n, size + n, name + n, REGIONS - n);
    n += dc_mods_state_regions(at + n, size + n, name + n, REGIONS - n);
    if (n < REGIONS) {
        at[n] = &nl_random_next, size[n] = sizeof nl_random_next, name[n] = "nl_random_next";
        n++;
    }
    regions_bytes = 0;
    for (i = 0; i < n; i++) {
        regions[i].at = at[i], regions[i].size = size[i], regions[i].name = name[i];
        regions_bytes += size[i];
    }
    nregions = n;
}

static void regions_save(uint8_t* out) {
    int i;
    for (i = 0; i < nregions; i++) {
        memcpy(out, regions[i].at, regions[i].size);
        out += regions[i].size;
    }
}

static void regions_load(const uint8_t* in) {
    int i;
    for (i = 0; i < nregions; i++) {
        memcpy(regions[i].at, in, regions[i].size);
        in += regions[i].size;
    }
}

/* ---- the saves' pieces ---- */

#define RAM_BLOCK 1024
#define RAM_BLOCKS (NAOMI_RAM_SIZE / RAM_BLOCK)

/* the big copies of a save and a restore: the fastest of these, timed once on this console (vita_state_live) */
static void copy_pf256(void* dst, const void* src, size_t n) {
    const uint8_t* s = src;
    uint8_t* d = dst;
    while (n >= 256) {
        __builtin_prefetch(s + 256);
        __builtin_prefetch(s + 320);
        __builtin_prefetch(s + 384);
        __builtin_prefetch(s + 448);
        memcpy(d, s, 256);
        s += 256, d += 256, n -= 256;
    }
    memcpy(d, s, n);
}

/* 64 bytes at a time through the NEON registers, the reads asked for 1 KB ahead (the A9's own prefetch is weak) */
static void copy_neon(void* dst, const void* src, size_t n) {
    const uint8_t* s = src;
    uint8_t* d = dst;
    while (n >= 64) {
        __asm__ volatile("pld [%0, #1024]\n"
                         "vld1.8 {d0-d3}, [%0]!\n"
                         "vld1.8 {d4-d7}, [%0]!\n"
                         "vst1.8 {d0-d3}, [%1]!\n"
                         "vst1.8 {d4-d7}, [%1]!\n"
                         : "+r"(s), "+r"(d)
                         :
                         : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7", "memory");
        n -= 64;
    }
    memcpy(d, s, n);
}

static void copy_libc(void* dst, const void* src, size_t n) {
    memcpy(dst, src, n);
}

static void copy_clib(void* dst, const void* src, size_t n) {
    sceClibMemcpy(dst, src, (SceSize)n);
}

static void (*copy_fast)(void* dst, const void* src, size_t n) = copy_pf256;

/* each way timed copying the game's bss into a buffer (3 times, the best kept); the fastest used from then on */
static void copy_pick(void) {
    static const struct {
        void (*fn)(void*, const void*, size_t);
        const char* name;
    } ways[] = { { copy_libc, "memcpy" }, { copy_pf256, "prefetch 256" }, { copy_neon, "NEON 1 KB ahead" },
                 { copy_clib, "sceClibMemcpy" } };
    static int picked;
    const HOST_SPAN* sp = &dc_program.span;
    size_t n = 512 * 1024;
    uint8_t* buf;
    uint64_t best = ~0ull;
    unsigned i, r;
    char line[160];
    int at = 0;
    if (picked || (size_t)(sp->bss_end - sp->bss) < n || (buf = malloc(n)) == NULL) {
        return;
    }
    picked = 1;
    for (i = 0; i < sizeof ways / sizeof ways[0]; i++) {
        uint64_t most = ~0ull;
        for (r = 0; r < 3; r++) {
            uint64_t t0 = sceKernelGetProcessTimeWide(), t;
            ways[i].fn(buf, sp->bss, n);
            t = sceKernelGetProcessTimeWide() - t0;
            most = t < most ? t : most;
        }
        at += snprintf(line + at, sizeof line - (size_t)at, "%s%s %.2f ms", i ? ", " : "", ways[i].name, most / 1000.0);
        if (most < best) {
            best = most;
            copy_fast = ways[i].fn;
        }
    }
    free(buf);
    for (i = 0; i < sizeof ways / sizeof ways[0]; i++) {
        if (ways[i].fn == copy_fast) {
            host_log("state: 512 KB copied by %s; %s used", line, ways[i].name);
        }
    }
}

/* the game's bss buffers a frame of a fight never depends on, left out of a save (their offsets, for this game's
   bss of 0x11E774 bytes: any other size and the whole is saved): the memory card's work (vms_*), the peripherals'
   buffers (the port's controllers don't use them), the common textures' work (nlInitCommonTexture ignores it), the
   intro's pictures (at02_xpic), the disc's file system work and ADX's (the port's own do the work). 840 of the
   1366 KB: a save is a third of the copy */
#define GAME_DATA_SIZE 0x37314u
#define GAME_BSS_SIZE 0x11E774u
static const struct {
    uint32_t from, to;
} bss_skip[] = {
    { 0x3A30u, 0x1AB34u }, { 0x1ADB0u, 0x32DF0u }, { 0x36568u, 0x6B8A8u }, { 0xAA1D4u, 0xEA1D4u }, { 0xF1AA0u, 0x11E744u },
};
static int skip_ok = -1;

static void skip_check(void) {
    const HOST_SPAN* s = &dc_program.span;
    if (skip_ok < 0) {
        skip_ok = (size_t)(s->data_end - s->data) == GAME_DATA_SIZE && (size_t)(s->bss_end - s->bss) == GAME_BSS_SIZE;
        host_log("state: a save %s", skip_ok ? "leaves out the game's buffers no fight depends on (840 KB)"
                                            : "takes the whole of the game's data and bss (not the sizes expected)");
    }
}


static uint32_t block_hash(const uint32_t* p) {
    uint32_t a = 0x811C9DC5u, b = 0x9E3779B9u;
    unsigned i;
    for (i = 0; i < RAM_BLOCK / 4; i += 2) {
        a = (a ^ p[i]) * 0x01000193u;
        b = (b ^ p[i + 1]) * 0x85EBCA77u;
    }
    return a ^ (b << 13 | b >> 19);
}


/* the main loop's frame: naomi_run_frame; in a session, GekkoNet's turn; or the debug menu's rollback stress test's
   frames (net_gekko.c) */
int vita_gekko_stress_on(void);
void vita_gekko_stress_frame(HOST_INPUT* in);
int vita_gekko_net_on(void);
void vita_gekko_net_frame(HOST_INPUT* in);

static int profile_on;
static void profile_frame(void);

void vita_state_frame(HOST_INPUT* in) {
    if (vita_gekko_net_on()) {
        vita_gekko_net_frame(in);
        return;
    }
    if (vita_gekko_stress_on()) {
        vita_gekko_stress_frame(in);
        return;
    }
    naomi_run_frame();
    if (profile_on) {
        profile_frame();    /* the debug menu's SAVE PROFILE (not in a session's or the stress test's frames) */
    }
}

/* ---- the session's rollback (net_session.c): the frames run on a guess saved in a ring of SNAPS; put back when
   the other's controls come and differ, the frames since run again (the first still on a guess saved anew).

   A save holds the game's data and bss whole but for the buffers no fight depends on (bss_skip), packed (about
   550 KB), and the RAM's set of blocks: its fight work (the test's) and the blocks seen changing at 3 looks in a row
   (a load fills a block once). The RAM's set grows once no frame is saved (the ring's places change). Both copies
   go in runs worked out once (the spans' parts; the set's runs), not block by block.

   Its side effects put right too: a texture the game reloaded in the frames taken back is reloaded as it was
   (nlCommonTextureReloadA's journal), and a sound request in a frame run again is heard only if it was not heard
   in that frame before (the game never reads the driver back: nlsndSeqRequest). ---- */

#define SNAPS 10
#define RAM_LIVE_MOST 192           /* blocks (KB) at most in the RAM's set */
#define PARTS 64            /* the spans' runs saved: the full save's 7, or the minimal list's (36 in its first build) */
#define CHECKS 8            /* the full save's parts: what the stress test's check sums, live */
#define CHECK_BLOCK 1024
#define CHECK_BLOCKS 640    /* the check's blocks (the full save's 530 KB) */
#define CHECK_HIST 16
#define RUNS 256

typedef struct {
    uint32_t frame;
    int valid;
    uint8_t *span, *ram, *reg;
    THREAD_STATE th;
} SNAP;

static SNAP snaps[SNAPS];
static int live_on;

/* the spans' parts saved: where (in the game's memory), how long, packed one after the other */
typedef struct {
    uint8_t* at;
    uint32_t len;
} PART;
static PART parts[PARTS], checks[CHECKS];
static int nparts, nchecks;
static uint32_t parts_bytes;

/* the minimal list (port/tools/state_min_vita.py, in the build): the upstream's variables a rollback keeps, as runs
   of the spans; saved in place of the full parts when asked (vita_state_live_minimal) and the spans are the sizes it
   was made for */
typedef struct {
    uint8_t bss;
    uint32_t off, len;
} STATE_MIN_RUN;
extern const STATE_MIN_RUN state_min_runs[];
extern const unsigned state_min_nruns, state_min_missing, state_min_missing_bytes;
extern const uint32_t state_min_spans[2];
static int live_minimal = 1;

void vita_state_live_minimal(int on) {
    live_minimal = on;
}

/* the RAM's set */
static uint8_t *live_in_set, *live_seen;
static uint32_t* live_hash;
static unsigned live_set, live_new, sample_top, sample_all;
static struct {
    uint32_t first, n;      /* blocks */
} runs[RUNS];
static int nruns;
static unsigned snap_ram_room;

static const struct {
    uint32_t from, to;
} live_seed[] = {
    { 0x8CEB0000u, 0x8CEB9000u }, { 0x8CEDB000u, 0x8CEDC000u },
    { 0x8CEEB000u, 0x8CEEC000u },
};

/* the sprites' scratch: never in the set (net_tiles.h) */
static int scratch_block(unsigned i) {
    return i >= (TILES_SCRATCH_FROM - NAOMI_RAM_BASE) / RAM_BLOCK && i < (TILES_SCRATCH_TO - NAOMI_RAM_BASE) / RAM_BLOCK;
}

/* the full save's parts: the game's data, its bss but for bss_skip's buffers */
static int full_parts(PART* out, int most) {
    const HOST_SPAN* sp = &dc_program.span;
    uint32_t nd = (uint32_t)(sp->data_end - sp->data), nb = (uint32_t)(sp->bss_end - sp->bss), at = 0;
    unsigned k, n = skip_ok ? sizeof bss_skip / sizeof bss_skip[0] : 0;
    int m = 0;
    out[m].at = (uint8_t*)sp->data, out[m++].len = nd;
    for (k = 0; k <= n && m < most; k++) {
        uint32_t end = k < n ? bss_skip[k].from : nb;
        if (end > at) {
            out[m].at = (uint8_t*)sp->bss + at, out[m++].len = end - at;
        }
        if (k < n) {
            at = bss_skip[k].to;
        }
    }
    return m;
}

static void parts_find(void) {
    const HOST_SPAN* sp = &dc_program.span;
    uint32_t nd = (uint32_t)(sp->data_end - sp->data), nb = (uint32_t)(sp->bss_end - sp->bss);
    int k;
    nchecks = full_parts(checks, CHECKS);
    nparts = 0, parts_bytes = 0;
    if (live_minimal && state_min_nruns <= PARTS && state_min_spans[0] == nd && state_min_spans[1] == nb) {
        for (k = 0; k < (int)state_min_nruns; k++) {
            const STATE_MIN_RUN* r = &state_min_runs[k];
            parts[nparts].at = (uint8_t*)(r->bss ? sp->bss : sp->data) + r->off, parts[nparts++].len = r->len;
        }
    } else {
        if (live_minimal) {
            host_log("state: the minimal list doesn't fit this program (%u runs, spans %X/%X here %X/%X): the full "
                     "save", state_min_nruns, state_min_spans[0], state_min_spans[1], nd, nb);
        }
        nparts = full_parts(parts, PARTS);
    }
    for (k = 0; k < nparts; k++) {
        parts_bytes += parts[k].len;
    }
}

static void snaps_invalidate(void) {
    unsigned i;
    for (i = 0; i < SNAPS; i++) {
        snaps[i].valid = 0;
    }
}

/* the RAM's set's new blocks in, its runs worked out again, the saves grown (all invalid then): 0 without room */
static int sets_grow(void) {
    unsigned i, nr = 0;
    for (i = 0; i < RAM_BLOCKS; i++) {
        nr += live_in_set[i] != 0;
    }
    /* the saves grown first: the runs stay those their room was made for when it can't be */
    if (nr > snap_ram_room) {
        unsigned rr = nr + 16;
        for (i = 0; i < SNAPS; i++) {
            uint8_t* b = realloc(snaps[i].ram, (size_t)rr * RAM_BLOCK);
            if (b == NULL) {
                unsigned k;
                for (k = 0; k < RAM_BLOCKS; k++) {
                    live_in_set[k] = live_in_set[k] == 2 ? 0 : live_in_set[k];     /* the new ones left out */
                }
                live_new = 0;
                host_log("state: no memory to grow the rollback's RAM set to %u KB", nr);
                return 0;
            }
            snaps[i].ram = b;
        }
        snap_ram_room = rr;
    }
    for (i = 0; i < RAM_BLOCKS; i++) {
        live_in_set[i] = live_in_set[i] ? 1 : 0;
    }
    nruns = 0;
    for (i = 0; i < RAM_BLOCKS && nruns < RUNS; i++) {
        if (live_in_set[i]) {
            unsigned j = i;
            while (j < RAM_BLOCKS && live_in_set[j]) {
                j++;
            }
            runs[nruns].first = i, runs[nruns++].n = j - i;
            i = j;
        }
    }
    if (nruns == RUNS && i < RAM_BLOCKS) {
        host_log("state: the rollback's RAM set has more than %d runs: the blocks past them left out", RUNS);
        for (; i < RAM_BLOCKS; i++) {
            if (live_in_set[i]) {
                live_in_set[i] = 0, nr--;
            }
        }
    }
    live_set = nr;
    live_new = 0;
    snaps_invalidate();
    return 1;
}

static void check_free(void);

static void live_free(void) {
    unsigned i;
    for (i = 0; i < SNAPS; i++) {
        free(snaps[i].span), free(snaps[i].ram), free(snaps[i].reg), free(snaps[i].th.stack);
        memset(&snaps[i], 0, sizeof snaps[i]);
    }
    check_free();
    free(live_in_set), free(live_seen), free(live_hash);
    live_in_set = live_seen = NULL;
    live_hash = NULL;
    live_set = snap_ram_room = 0;
    nruns = 0;
    live_on = 0;
}

/* the rollback on for a session (its ring, the game thread's registers kept at each frame's end), or off */
int vita_state_live(int on) {
    unsigned i, k;
    if (!on) {
        if (live_on) {
            vita_tiles_live(0);
            host_log("state: the rollback's RAM set at the end: %u KB", live_set);
        }
        always_ctx = 0, want_ctx = 0;
        live_free();
        return 1;
    }
    if (live_on) {
        return 1;
    }
    regions_find();
    copy_pick();
    skip_check();
    parts_find();
    live_in_set = calloc(RAM_BLOCKS, 1);
    live_seen = calloc(RAM_BLOCKS, 1);
    live_hash = calloc(RAM_BLOCKS, 4);
    if (!live_in_set || !live_seen || !live_hash) {
        host_log("state: no memory for the rollback's sets");
        live_free();
        return 0;
    }
    for (i = 0; i < SNAPS; i++) {
        snaps[i].reg = malloc(regions_bytes);
        snaps[i].span = malloc(parts_bytes);
        if (snaps[i].reg == NULL || snaps[i].span == NULL) {
            host_log("state: no memory for the rollback's %d saves (%u KB each)", SNAPS, (unsigned)(parts_bytes >> 10));
            live_free();
            return 0;
        }
    }
    for (k = 0; k < sizeof live_seed / sizeof live_seed[0]; k++) {
        for (i = (live_seed[k].from - NAOMI_RAM_BASE) / RAM_BLOCK; i < (live_seed[k].to - NAOMI_RAM_BASE) / RAM_BLOCK; i++) {
            live_in_set[i] = 1;
        }
    }
    if (!sets_grow()) {
        live_free();
        return 0;
    }
    sample_top = sample_all = 0;
    live_on = 1;
    vita_tiles_live(1);
    have_ctx = 0;
    always_ctx = 1, want_ctx = 1;
    host_log("state: the rollback on: a ring of %d saves, each the game's data and bss in %d %s (%u KB) and the "
             "RAM's set (%u KB)", SNAPS, nparts, nparts == nchecks ? "parts (the full save)"
             : "runs (the minimal list)", (unsigned)(parts_bytes >> 10), live_set);
    if (nparts != nchecks && state_min_missing > 0) {
        host_log("state: %u of the minimal list's names not in this program (%u bytes)", state_min_missing,
                 state_min_missing_bytes);
    }
    return 1;
}

static SNAP* snap_of(uint32_t frame) {
    SNAP* s = &snaps[frame % SNAPS];
    return s->valid && s->frame == frame ? s : NULL;
}

/* the game's thread, once a frame's end was kept (-1 before) */
SceUID vita_state_game_thread(void) {
    return live_on && have_ctx ? stack_owner : -1;
}

int vita_state_live_has(uint32_t frame) {
    return snap_of(frame) != NULL;
}

void vita_state_live_forget(uint32_t frame) {
    SNAP* s = snap_of(frame);
    if (s != NULL) {
        s->valid = 0;
    }
}

/* frame (about to run) saved: the game thread's registers and stack from the last frame's end; 0 if it can't be */
static uint32_t save_th_us, save_span_us, save_ram_us;

/* the last save's time in its parts */
void vita_state_live_save_parts(uint32_t* th_us, uint32_t* span_us, uint32_t* ram_us) {
    *th_us = save_th_us, *span_us = save_span_us, *ram_us = save_ram_us;
}

int vita_state_live_save(uint32_t frame) {
    const uint8_t* ram = (const uint8_t*)(uintptr_t)NAOMI_RAM_BASE;
    SNAP* s = &snaps[frame % SNAPS];
    uint8_t* o;
    uint64_t t0 = sceKernelGetProcessTimeWide(), t1, t2;
    int k;
    if (!live_on || !thread_keep(&s->th)) {
        return 0;
    }
    regions_save(s->reg);
    t1 = sceKernelGetProcessTimeWide();
    for (k = 0, o = s->span; k < nparts; o += parts[k].len, k++) {
        copy_fast(o, parts[k].at, parts[k].len);
    }
    t2 = sceKernelGetProcessTimeWide();
    for (k = 0, o = s->ram; k < nruns; o += runs[k].n * RAM_BLOCK, k++) {
        copy_fast(o, ram + (size_t)runs[k].first * RAM_BLOCK, (size_t)runs[k].n * RAM_BLOCK);
    }
    save_th_us = (uint32_t)(t1 - t0), save_span_us = (uint32_t)(t2 - t1);
    save_ram_us = (uint32_t)(sceKernelGetProcessTimeWide() - t2);
    s->frame = frame;
    s->valid = 1;
    return 1;
}

static unsigned tex_undo(uint32_t frame, unsigned* entries);

static int check_load_frame = -1;  /* the last load's frame: a surge told as so many frames after it */

/* the last load's parts: the copies, the textures put back (and how many reloads, of how many of the journal's) */
static uint32_t load_copy_us, load_tex_us;
static unsigned load_reloads, load_entries;

void vita_state_live_load_parts(uint32_t* copy_us, uint32_t* tex_us, unsigned* reloads, unsigned* entries) {
    *copy_us = load_copy_us, *tex_us = load_tex_us, *reloads = load_reloads, *entries = load_entries;
}

/* frame's save put back (the game thread's own when it is woken for the next frame): 0 without one */
int vita_state_live_load(uint32_t frame) {
    SNAP* s = snap_of(frame);
    uint8_t* o;
    uint64_t t0, t1;
    int k;
    if (s == NULL) {
        return 0;
    }
    t0 = sceKernelGetProcessTimeWide();
    for (k = 0, o = s->span; k < nparts; o += parts[k].len, k++) {
        copy_fast(parts[k].at, o, parts[k].len);
    }
    regions_load(s->reg);
    for (k = 0, o = s->ram; k < nruns; o += runs[k].n * RAM_BLOCK, k++) {
        copy_fast((void*)(uintptr_t)(NAOMI_RAM_BASE + runs[k].first * RAM_BLOCK), o, (size_t)runs[k].n * RAM_BLOCK);
    }
    /* the board's frame count is back to the saved frame's: the reloads made in the frames after it undone */
    t1 = sceKernelGetProcessTimeWide();
    vita_tiles_put_back();
    load_reloads = tex_undo(host_frame() + 1, &load_entries);
    load_copy_us = (uint32_t)(t1 - t0);
    load_tex_us = (uint32_t)(sceKernelGetProcessTimeWide() - t1);
    restore_from = &s->th;
    want_restore = 1;
    check_load_frame = (int)frame;
    return 1;
}

/* no frame on a guess any more: the RAM's new blocks may join now */
void vita_state_live_release(void) {
    if (live_on && live_new > 0) {
        unsigned b = live_set;
        if (sets_grow() && live_set - b >= 8) {
            host_log("state: the rollback's RAM set now %u KB", live_set);
        }
    }
}

static uint32_t snd_pass;

void vita_state_live_resim(int on) {
    if (on) {
        snd_pass++;
    }
    resim_set(on);
}

/* each frame run on its own (not again): 32 of the RAM's blocks looked at; pending says a frame is on a guess (the
   set waits to grow) */
void vita_state_live_sample(int pending) {
    unsigned k;
    if (!live_on) {
        return;
    }
    for (k = 0; k < 32; k++) {
        unsigned i;
        uint32_t h;
        if (k < 16) {
            i = RAM_BLOCKS - 2048 + sample_top;     /* the top 2 MB */
            sample_top = (sample_top + 1) % 2048;
        } else {
            i = sample_all;
            sample_all = (sample_all + 1) % RAM_BLOCKS;
        }
        if (scratch_block(i)) {
            continue;
        }
        h = block_hash((const uint32_t*)(uintptr_t)(NAOMI_RAM_BASE + i * RAM_BLOCK)) | 1u;
        if (live_hash[i] != 0 && h != live_hash[i] && !live_in_set[i]) {
            if (++live_seen[i] >= 3 && live_set + live_new < RAM_LIVE_MOST) {
                live_in_set[i] = 2;
                live_new++;
            }
        } else if (h == live_hash[i]) {
            live_seen[i] = 0;
        }
        live_hash[i] = h;
    }
    if (!pending) {
        vita_state_live_release();
    }
}

/* blocks seen changing outside the RAM's set, waiting to join it (which forgets every save) */
int vita_state_live_growing(void) {
    return live_on && live_new > 0;
}

/* a piece's bytes hashed in two lanes, as block_hash does (any tail of bytes last) */
static uint32_t piece_hash(const uint8_t* p, size_t n) {
    uint32_t a = 0x811C9DC5u, b = 0x9E3779B9u, w0, w1;
    while (n >= 8) {
        memcpy(&w0, p, 4);
        memcpy(&w1, p + 4, 4);
        a = (a ^ w0) * 0x01000193u;
        b = (b ^ w1) * 0x85EBCA77u;
        p += 8, n -= 8;
    }
    while (n > 0) {
        a = (a ^ *p++) * 0x01000193u;
        n--;
    }
    return a ^ (b << 13 | b >> 19);
}

/* the pieces of frame's save, each hashed into sum (the game's data and bss parts, the port's statics, the RAM's
   runs; at most max): how many, -1 without that save. The game thread's stack is left out (what lies below the
   frames it returns to is old) */
/* the stress test's check of frame's save (as it is made): the full save's parts as the memory holds them (what a
   minimal save leaves out too), the port's statics saved, the RAM's set: each a piece's sum in sum (at most max),
   how many, -1 without that save. The game thread's stack is left out.

   For the surges (frames run again that come out different though the save holds what differs), each frame's first
   save keeps: the parts' 1 KB blocks' sums, a copy of the parts (the last CHECK_COPIES frames), and sampled sums of
   bss_skip's buffers (never saved: a word in 16, by 4 KB). A save of it run again that differs is told in the log
   (the first frame of each surge, CHECK_SURGES of them): the blocks, those a minimal save leaves out marked; the
   first words that differ, before and after, and for one in the works' pool (work_buff) its work: the slot, its
   list (work_kind) and routine (work_func, against naomi_run_frame's address: the ELF names it); and the skipped
   buffers' blocks that differ too (what the game may read and the save doesn't put back) */
#define CHECK_COPIES 6
#define CHECK_SURGES 12
#define SKIP_BLOCK 4096
#define SKIP_BLOCKS 224             /* bss_skip's 840 KB in 4 KB blocks */
#define WORK_SLOT 0x1D0             /* hit_work.h's WORK_SIZE; work_kind at +3, work_func at +0x10 (player.h) */
#define WORK_SLOTS 256

extern const uint32_t state_min_work_buff;   /* state_min_vita.py: work_buff's place in the bss, 0 not found */

static struct {
    int frame;
    uint32_t block[CHECK_BLOCKS];
    uint32_t skip[SKIP_BLOCKS];
} check_hist[CHECK_HIST];
static uint8_t* check_copy[CHECK_COPIES];
static int check_copy_frame[CHECK_COPIES];
static uint32_t check_bytes;
static unsigned check_told;
static int check_last = -100;

void vita_state_check_reset(void) {
    unsigned i;
    int k;
    for (i = 0; i < CHECK_HIST; i++) {
        check_hist[i].frame = -1;
    }
    for (k = 0, check_bytes = 0; k < nchecks; k++) {
        check_bytes += checks[k].len;
    }
    for (i = 0; i < CHECK_COPIES; i++) {
        check_copy_frame[i] = -1;
        if (check_copy[i] == NULL) {
            check_copy[i] = malloc(check_bytes);
            if (check_copy[i] == NULL) {
                host_log("state: no memory for the check's copy %u (%u KB): words not told", i, check_bytes >> 10);
                break;
            }
        }
    }
    check_told = 0, check_last = -100;
}

static void check_free(void) {
    unsigned i;
    for (i = 0; i < CHECK_COPIES; i++) {
        free(check_copy[i]), check_copy[i] = NULL;
    }
}

/* a block of the full parts: in a run the save holds? */
static int block_saved(const uint8_t* p, uint32_t len) {
    int k;
    for (k = 0; k < nparts; k++) {
        if (p < parts[k].at + parts[k].len && p + len > parts[k].at) {
            return 1;
        }
    }
    return 0;
}

static void check_name(const uint8_t* p, char* out, size_t n) {
    const HOST_SPAN* sp = &dc_program.span;
    if (p >= (const uint8_t*)sp->data && p < (const uint8_t*)sp->data_end) {
        snprintf(out, n, "data +%X", (unsigned)(p - (const uint8_t*)sp->data));
    } else {
        snprintf(out, n, "bss +%X", (unsigned)(p - (const uint8_t*)sp->bss));
    }
}

/* bss_skip's buffers sampled: a word in 16, each 4 KB block's sum in out; how many */
static int skip_sample(uint32_t* out) {
    const uint8_t* bss = (const uint8_t*)dc_program.span.bss;
    unsigned k;
    int m = 0;
    if (!skip_ok) {
        return 0;
    }
    for (k = 0; k < sizeof bss_skip / sizeof bss_skip[0]; k++) {
        uint32_t off;
        for (off = bss_skip[k].from; off < bss_skip[k].to && m < SKIP_BLOCKS; off += SKIP_BLOCK) {
            uint32_t end = off + SKIP_BLOCK < bss_skip[k].to ? off + SKIP_BLOCK : bss_skip[k].to, a, h = 2166136261u;
            for (a = off; a + 4 <= end; a += 64) {
                uint32_t w;
                memcpy(&w, bss + a, 4);
                h = (h ^ w) * 16777619u;
            }
            out[m++] = h;
        }
    }
    return m;
}

/* the words that differ in [p, p + len) of the parts (copy: the first run's), at most 4; a work's slot named */
static void check_words(const uint8_t* p, const uint8_t* was, uint32_t len) {
    const uint8_t* bss = (const uint8_t*)dc_program.span.bss;
    const uint8_t* wb = state_min_work_buff ? bss + state_min_work_buff : NULL;
    uint32_t a;
    int told = 0;
    unsigned slot_told = ~0u;
    for (a = 0; a + 4 <= len && told < 4; a += 4) {
        uint32_t x, y;
        char where[32];
        memcpy(&x, was + a, 4), memcpy(&y, p + a, 4);
        if (x == y) {
            continue;
        }
        check_name(p + a, where, sizeof where);
        if (wb && p + a >= wb && p + a < wb + WORK_SLOT * WORK_SLOTS) {
            unsigned slot = (unsigned)(p + a - wb) / WORK_SLOT, at = (unsigned)(p + a - wb) % WORK_SLOT;
            const uint8_t* w = wb + slot * WORK_SLOT;
            uint32_t func;
            memcpy(&func, w + 0x10, 4);
            host_log("state:     %s: %08X first, %08X again; work %u +%X (list %u, routine %08X: naomi_run_frame "
                     "%+d)", where, (unsigned)x, (unsigned)y, slot, at, w[3], (unsigned)func,
                     (int)(func - (uint32_t)(uintptr_t)&naomi_run_frame));
            if (slot != slot_told) {
                /* the whole work: every word that differs (the first run's copy of it is at was - (p - w)) */
                const uint8_t* ww = was + a - at;
                char line[400];
                size_t used = 0;
                unsigned o, nd = 0;
                slot_told = slot;
                for (o = 0; o + 4 <= WORK_SLOT; o += 4) {
                    uint32_t u, v;
                    if (p + a - at + o < p || ww + o < was || (p + a - at + o) + 4 > p + len) {
                        continue;   /* outside the block compared */
                    }
                    memcpy(&u, ww + o, 4), memcpy(&v, w + o, 4);
                    if (u != v) {
                        nd++;
                        if (used < sizeof line - 28) {
                            used += (size_t)snprintf(line + used, sizeof line - used, " +%X:%X>%X", o, (unsigned)u,
                                                     (unsigned)v);
                        }
                    }
                }
                host_log("state:     work %u: %u words differ in the block:%s", slot, nd, line);
            }
        } else {
            host_log("state:     %s: %08X first, %08X again", where, (unsigned)x, (unsigned)y);
        }
        told++;
    }
}

int vita_state_live_sums(uint32_t frame, uint32_t* sum, int max) {
    const SNAP* s = snap_of(frame);
    const uint8_t* o;
    uint32_t cur[CHECK_BLOCKS], skip[SKIP_BLOCKS];
    int k, n = 0, b = 0, nskip, slot = (int)(frame % CHECK_HIST), first, copy = (int)(frame % CHECK_COPIES);
    if (s == NULL) {
        return -1;
    }
    first = check_hist[slot].frame != (int)frame;
    for (k = 0; k < nchecks && n < max; k++) {
        uint32_t off, h = 2166136261u;
        for (off = 0; off < checks[k].len; off += CHECK_BLOCK) {
            uint32_t len = checks[k].len - off < CHECK_BLOCK ? checks[k].len - off : CHECK_BLOCK;
            uint32_t x = piece_hash(checks[k].at + off, len);
            if (b < CHECK_BLOCKS) {
                cur[b++] = x;
            }
            h = (h ^ x) * 16777619u;
        }
        sum[n++] = h;
    }
    for (k = 0, o = s->reg; k < nregions && n < max; o += regions[k].size, k++) {
        sum[n++] = piece_hash(o, regions[k].size);
    }
    for (k = 0; k < nruns && n < max; k++) {
        sum[n++] = piece_hash((const uint8_t*)(uintptr_t)(NAOMI_RAM_BASE + runs[k].first * RAM_BLOCK),
                              (size_t)runs[k].n * RAM_BLOCK);
    }
    nskip = skip_sample(skip);
    if (first) {
        uint32_t at = 0;
        check_hist[slot].frame = (int)frame;
        memcpy(check_hist[slot].block, cur, sizeof cur[0] * (size_t)b);
        memcpy(check_hist[slot].skip, skip, sizeof skip[0] * (size_t)nskip);
        if (check_copy[copy]) {
            for (k = 0; k < nchecks; at += checks[k].len, k++) {
                memcpy(check_copy[copy] + at, checks[k].at, checks[k].len);
            }
            check_copy_frame[copy] = (int)frame;
        }
    } else if (memcmp(check_hist[slot].block, cur, sizeof cur[0] * (size_t)b) != 0 && check_told < CHECK_SURGES &&
               (int)frame > check_last + 8) {
        /* a surge's first frame: the blocks that differ, in runs; their words; the skipped buffers */
        const uint8_t* was = check_copy_frame[copy] == (int)frame ? check_copy[copy] : NULL;
        int told = 0, i = 0, d = 0;
        uint32_t at = 0;
        unsigned m;
        check_told++;
        host_log("state: frame %u run again differs (a surge, %u of %u told; %d frames after the load of frame %d):",
                 (unsigned)frame, check_told, CHECK_SURGES, (int)frame - check_load_frame, check_load_frame);
        for (k = 0; k < nchecks && told < 10; at += checks[k].len, k++) {
            uint32_t off;
            for (off = 0; off < checks[k].len && told < 10; off += CHECK_BLOCK, i++) {
                if (i < b && cur[i] != check_hist[slot].block[i]) {
                    uint32_t end = off;
                    int j = i, saved;
                    char where[32];
                    while (j < b && end < checks[k].len && cur[j] != check_hist[slot].block[j]) {
                        end += CHECK_BLOCK, j++;
                    }
                    end = end > checks[k].len ? checks[k].len : end;
                    saved = block_saved(checks[k].at + off, end - off);
                    check_name(checks[k].at + off, where, sizeof where);
                    host_log("state:   %s, %u KB differ (%s)", where, (end - off + 1023) / 1024,
                             saved ? "the save holds some of it" : "NOT IN THE SAVE");
                    if (was) {
                        check_words(checks[k].at + off, was + at + off, end - off);
                    }
                    told++;
                    i = j - 1;
                    off = end - CHECK_BLOCK;
                }
            }
        }
        for (m = 0; m < (unsigned)nskip; m++) {
            d += skip[m] != check_hist[slot].skip[m];
        }
        if (d > 0) {
            const uint8_t* bss = (const uint8_t*)dc_program.span.bss;
            unsigned kk;
            int told_skip = 0;
            m = 0;
            host_log("state:   the skipped buffers (not saved): %d of %d 4 KB blocks differ (sampled)", d, nskip);
            for (kk = 0; kk < sizeof bss_skip / sizeof bss_skip[0]; kk++) {
                uint32_t off;
                for (off = bss_skip[kk].from; off < bss_skip[kk].to && m < (unsigned)nskip; off += SKIP_BLOCK, m++) {
                    if (skip[m] != check_hist[slot].skip[m] && told_skip < 12) {
                        host_log("state:     bss +%X (skipped +%X..+%X)", (unsigned)off, (unsigned)bss_skip[kk].from,
                                 (unsigned)bss_skip[kk].to);
                        told_skip++;
                    }
                }
            }
            (void)bss;
        } else {
            host_log("state:   the skipped buffers (not saved): none differ (sampled)");
        }
    }
    if (!first && memcmp(check_hist[slot].block, cur, sizeof cur[0] * (size_t)b) != 0) {
        check_last = (int)frame;
    }
    return n;
}

/* the name of vita_state_live_sums's piece i, for the log */
void vita_state_live_sum_name(int i, char* out, size_t n) {
    const HOST_SPAN* sp = &dc_program.span;
    if (i < nchecks) {
        if (checks[i].at == (uint8_t*)sp->data) {
            snprintf(out, n, "the game's data (%u bytes)", (unsigned)checks[i].len);
        } else {
            unsigned off = (unsigned)(checks[i].at - (uint8_t*)sp->bss);
            snprintf(out, n, "the game's bss +%X..+%X", off, off + (unsigned)checks[i].len);
        }
        return;
    }
    i -= nchecks;
    if (i < nregions) {
        snprintf(out, n, "the port's %s", regions[i].name);
        return;
    }
    i -= nregions;
    if (i < nruns) {
        snprintf(out, n, "the RAM %08X..%08X", (unsigned)(NAOMI_RAM_BASE + runs[i].first * RAM_BLOCK),
                 (unsigned)(NAOMI_RAM_BASE + (runs[i].first + runs[i].n) * RAM_BLOCK));
        return;
    }
    snprintf(out, n, "piece %d", i);
}

/* the game's bss offsets a save leaves out (net_session.c's hash leaves them out too, both the same) */
int vita_state_bss_skipped(uint32_t off) {
    unsigned k;
    skip_check();
    for (k = 0; skip_ok && k < sizeof bss_skip / sizeof bss_skip[0]; k++) {
        if (off >= bss_skip[k].from && off < bss_skip[k].to) {
            return 1;
        }
    }
    return 0;
}

/* ---- the textures the game reloads (nl_tex.c calls in): a journal of the frames that may be taken back ---- */

int nlCommonTextureReloadA(int index, const void* texels);

#define TEX_JOURNAL 1024        /* some 45 reloads a frame: 10 saves' frames and room (256 ran over past 5) */

static struct {
    uint32_t frame;
    int index;
    const void *before, *after;
} tex_journal[TEX_JOURNAL];
static unsigned tex_head, tex_n;
static const void* tex_src[0x1000];     /* NL_MAX_TEX: each texture's last texels */
static int tex_undoing;
/* a load's textures put back only as their texels say (tex_src), the reload itself left until the frame shown next
   (vita_state_tex_settle): the frames run again reload most of them themselves (a sprite's tiles each frame), and a
   texture they reload is not reloaded again; the frames run again are not drawn */
static uint8_t tex_pending[0x1000];
static uint16_t tex_pend_list[0x1000];
static unsigned tex_npend;

void vita_state_tex_reload(int index, const void* texels) {
    unsigned k;
    if (index < 0 || index >= 0x1000 || tex_undoing) {
        return;
    }
    if (vita_tiles_owned(index)) {
        tex_src[index] = NULL;      /* net_tiles.c knows what it holds, and puts it back */
        tex_pending[index] = 0;
        return;
    }
    vita_tiles_slot_loaded(index);
    if (live_on) {
        k = (tex_head + tex_n) % TEX_JOURNAL;
        if (tex_n == TEX_JOURNAL) {
            tex_head = (tex_head + 1) % TEX_JOURNAL;
        } else {
            tex_n++;
        }
        tex_journal[k].frame = host_frame();
        tex_journal[k].index = index;
        tex_journal[k].before = tex_src[index];
        tex_journal[k].after = texels;
    }
    tex_src[index] = texels;
    tex_pending[index] = 0;     /* reloaded as its texels say: nothing left to put back */
}

/* net_tiles.c's own reloads */
void vita_state_tex_quiet(int index, const void* texels) {
    int was = tex_undoing;
    tex_undoing = 1;
    nlCommonTextureReloadA(index, texels);
    tex_undoing = was;
}

/* before a frame that is shown: the textures a load put back that the frames run again didn't reload, reloaded; how
   many, the time in *us */
unsigned vita_state_tex_settle(uint32_t* us) {
    unsigned i, reloads = 0;
    uint64_t t0;
    *us = 0;
    t0 = sceKernelGetProcessTimeWide();
    reloads = vita_tiles_settle_pics();
    if (tex_npend == 0) {
        *us = reloads != 0 ? (uint32_t)(sceKernelGetProcessTimeWide() - t0) : 0;
        return reloads;
    }
    tex_undoing = 1;
    for (i = 0; i < tex_npend; i++) {
        int index = tex_pend_list[i];
        if (tex_pending[index]) {
            tex_pending[index] = 0;
            if (tex_src[index] != NULL) {
                nlCommonTextureReloadA(index, tex_src[index]);
                reloads++;
            }
        }
    }
    tex_undoing = 0;
    tex_npend = 0;
    *us = (uint32_t)(sceKernelGetProcessTimeWide() - t0);
    return reloads;
}

/* the reloads of frame and after undone: each texture reloaded once, with the texels it had before the first of
   them (the journal walked from the latest, the earliest's "before" kept); the reloads made, the entries undone in
   *entries. A texture reloaded each frame is reloaded once, not once a frame taken back */
static uint32_t tex_seen[0x1000], tex_seen_no;
static const void* tex_back[0x1000];
static uint16_t tex_touched[TEX_JOURNAL];

static unsigned tex_undo(uint32_t frame, unsigned* entries) {
    unsigned n = 0, i, reloads = 0;
    *entries = 0;
    if (++tex_seen_no == 0) {
        memset(tex_seen, 0, sizeof tex_seen);
        tex_seen_no = 1;
    }
    while (tex_n > 0) {
        unsigned k = (tex_head + tex_n - 1) % TEX_JOURNAL;
        int index = tex_journal[k].index;
        if ((int32_t)(tex_journal[k].frame - frame) < 0) {
            break;
        }
        if (tex_seen[index] != tex_seen_no) {
            tex_seen[index] = tex_seen_no;
            tex_touched[n++] = (uint16_t)index;
        }
        tex_back[index] = tex_journal[k].before;
        tex_n--;
        (*entries)++;
    }
    for (i = 0; i < n; i++) {
        int index = tex_touched[i];
        if (tex_back[index] != NULL) {
            reloads++;
        }
        tex_src[index] = tex_back[index];
        if (!tex_pending[index]) {
            tex_pending[index] = 1;
            tex_pend_list[tex_npend++] = (uint16_t)index;
        }
    }
    return reloads;
}

/* ---- the sound requests (snd_nl.c asks): in a frame run again, one heard already in that frame is not again ---- */

#define SND_FRAMES 16
#define SND_PER 24

static struct {
    uint32_t frame;
    int n;
    uint32_t req[SND_PER], pass[SND_PER];   /* the requests heard in that frame; the run again that matched each */
} snd_heard[SND_FRAMES];
static uint32_t snd_pass;               /* each taking back's run again its own */

int vita_state_sound(uint32_t request) {
    uint32_t f = host_frame();
    int i, k = (int)(f % SND_FRAMES);
#ifdef MVC2_PC_GUEST
    {
        extern int pc_guest_net_ops(void);
        extern void vita_gekko_disc_op(void);
        if (pc_guest_net_ops()) {
            vita_gekko_disc_op();       /* a test: the frame waits or is given up here, as at a file */
        }
    }
#endif
    if (!live_on) {
        return 1;
    }
    if (snd_heard[k].frame != f) {
        snd_heard[k].frame = f;
        snd_heard[k].n = 0;
    }
    if (resim) {
        for (i = 0; i < snd_heard[k].n; i++) {
            if (snd_heard[k].req[i] == request && snd_heard[k].pass[i] != snd_pass) {
                snd_heard[k].pass[i] = snd_pass;    /* heard already: matched, once in this run */
                return 0;
            }
        }
    }
    if (snd_heard[k].n < SND_PER) {
        snd_heard[k].req[snd_heard[k].n] = request;
        snd_heard[k].pass[snd_heard[k].n++] = resim ? snd_pass : 0;
    }
    return 1;
}

/* ---- the rollback stress test's look at the whole RAM (net_gekko.c), once a frame run again came out different:
   every block's hash as a frame first runs, again as it is run again; a block outside the RAM's set that differs
   then was written by the frames after it and not put back by the load (the set lacks it): named, and joining the
   set. One inside it that differs was put back and made different by the frame itself. About 100 ms each. ---- */

static uint32_t* look_first;
static uint32_t look_frame;
static int look_have;

static void ram_hashes(uint32_t* h) {
    unsigned i;
    for (i = 0; i < RAM_BLOCKS; i++) {
        h[i] = scratch_block(i) ? 0 : block_hash((const uint32_t*)(uintptr_t)(NAOMI_RAM_BASE + i * RAM_BLOCK));
    }
}

/* as frame first runs (its save): every block's hash kept */
void vita_state_ram_look(uint32_t frame) {
    uint64_t t0 = sceKernelGetProcessTimeWide();
    if (!live_on) {
        return;
    }
    if (look_first == NULL && (look_first = malloc(RAM_BLOCKS * 4u)) == NULL) {
        host_log("state: no memory for the look at the whole RAM");
        return;
    }
    ram_hashes(look_first);
    look_frame = frame, look_have = 1;
    host_log("state: the whole RAM looked at as frame %u first ran (%.1f ms)", (unsigned)frame,
             (sceKernelGetProcessTimeWide() - t0) / 1000.0);
}

void vita_state_ram_look_drop(void) {
    look_have = 0;
}

/* as frame is run again (its save): the blocks that differ from its first run named, those outside the set joining
   it (vita_state_live_growing then); how many KB outside the set differ, -1 without a look at frame */
int vita_state_ram_compare(uint32_t frame) {
    uint32_t* now;
    unsigned i, out = 0, in = 0, joined = 0, told = 0;
    if (!live_on || !look_have || frame != look_frame) {
        return -1;
    }
    look_have = 0;
    if ((now = malloc(RAM_BLOCKS * 4u)) == NULL) {
        return -1;
    }
    ram_hashes(now);
    for (i = 0; i < RAM_BLOCKS; i++) {
        unsigned j;
        int outside;
        if (now[i] == look_first[i]) {
            continue;
        }
        outside = live_in_set[i] != 1;
        for (j = i; j < RAM_BLOCKS && now[j] != look_first[j] && (live_in_set[j] != 1) == outside; j++) {
            if (outside) {
                out++;
                if (live_in_set[j] == 0 && live_set + live_new < RAM_LIVE_MOST) {
                    live_in_set[j] = 2, live_new++, joined++;
                }
            } else {
                in++;
            }
        }
        if (told++ < 16) {
            host_log("state:   the RAM %08X..%08X (%u KB) differs, %s", (unsigned)(NAOMI_RAM_BASE + i * RAM_BLOCK),
                     (unsigned)(NAOMI_RAM_BASE + j * RAM_BLOCK), j - i,
                     outside ? "outside the set: written by the frames after it, not put back"
                             : "in the set: put back, then made different by the frame itself");
        }
        i = j - 1;
    }
    free(now);
    host_log("state: frame %u run again against its first run: %u KB of the RAM outside the set differ (%u KB joining "
             "it, the set %u KB of %u at most), %u KB in it", (unsigned)frame, out, joined, live_set + live_new,
             RAM_LIVE_MOST, in);
    return (int)out;
}

/* ---- the debug menu's SAVE PROFILE: which 1 KB blocks of the full save's parts (the game's data, its bss but for
   bss_skip) a frame writes, in play, for port/tools/state_min_vita.py to make the minimal save from them. A copy of
   the parts is held; each frame a block that differs from it is marked and copied. The marks are kept across runs
   in saveprofile.txt (VITA_DATA_DIR): "spans DATA BSS", then "d OFF" or "b OFF" (hex, a block's place in its span),
   the frames that wrote it after. Written every 10 s with a new block, and when it stops ---- */

#define PROFILE_FILE VITA_DATA_DIR "saveprofile.txt"
#define PROFILE_BLOCK 1024

static uint8_t* profile_copy;
static uint32_t *profile_count[2], profile_blocks[2];   /* data, bss: frames each block was written */
static PART profile_parts[CHECKS];
static int profile_nparts;
static unsigned profile_frames, profile_new, profile_marked;

static void profile_load(void) {
    char line[64];
    FILE* f = fopen(PROFILE_FILE, "r");
    unsigned d = 0, b = 0, n = 0;
    if (f == NULL) {
        return;
    }
    if (fgets(line, sizeof line, f) && sscanf(line, "spans %x %x", &d, &b) == 2 &&
        d == (unsigned)(dc_program.span.data_end - dc_program.span.data) &&
        b == (unsigned)(dc_program.span.bss_end - dc_program.span.bss)) {
        while (fgets(line, sizeof line, f)) {
            char k;
            unsigned off, c = 1;
            if (sscanf(line, "%c %x %u", &k, &off, &c) >= 2 && (k == 'd' || k == 'b')) {
                int i = k == 'b';
                if (off / PROFILE_BLOCK < profile_blocks[i]) {
                    profile_count[i][off / PROFILE_BLOCK] += c ? c : 1, n++;
                }
            }
        }
        host_log("state: SAVE PROFILE: %u blocks marked in earlier runs", n);
    } else {
        host_log("state: SAVE PROFILE: saveprofile.txt is for other spans: begun anew");
    }
    fclose(f);
}

static void profile_write(void) {
    FILE* f = fopen(PROFILE_FILE, "w");
    unsigned i, k, n = 0;
    if (f == NULL) {
        host_log("state: SAVE PROFILE: can't write saveprofile.txt");
        return;
    }
    fprintf(f, "spans %x %x\n", (unsigned)(dc_program.span.data_end - dc_program.span.data),
            (unsigned)(dc_program.span.bss_end - dc_program.span.bss));
    for (k = 0; k < 2; k++) {
        for (i = 0; i < profile_blocks[k]; i++) {
            if (profile_count[k][i]) {
                fprintf(f, "%c %x %u\n", k ? 'b' : 'd', i * PROFILE_BLOCK, (unsigned)profile_count[k][i]);
                n++;
            }
        }
    }
    fclose(f);
    profile_marked = n;
    host_log("state: SAVE PROFILE: %u blocks (%u KB) written in %u frames, saved in saveprofile.txt", n, n,
             profile_frames);
}

static void profile_free(void) {
    free(profile_copy), profile_copy = NULL;
    free(profile_count[0]), profile_count[0] = NULL;
    free(profile_count[1]), profile_count[1] = NULL;
}

int vita_state_profile_on(void) {
    return profile_on;
}

unsigned vita_state_profile_marked(void) {
    return profile_marked;
}

void vita_state_profile(int on) {
    const HOST_SPAN* sp = &dc_program.span;
    uint32_t bytes = 0;
    int k;
    if (!on) {
        if (profile_on) {
            profile_on = 0;
            profile_write();
            profile_free();
        }
        return;
    }
    if (profile_on) {
        return;
    }
    skip_check();
    profile_nparts = full_parts(profile_parts, CHECKS);
    for (k = 0; k < profile_nparts; k++) {
        bytes += profile_parts[k].len;
    }
    profile_blocks[0] = (uint32_t)(sp->data_end - sp->data + PROFILE_BLOCK - 1) / PROFILE_BLOCK;
    profile_blocks[1] = (uint32_t)(sp->bss_end - sp->bss + PROFILE_BLOCK - 1) / PROFILE_BLOCK;
    profile_copy = malloc(bytes);
    profile_count[0] = calloc(profile_blocks[0], 4);
    profile_count[1] = calloc(profile_blocks[1], 4);
    if (!profile_copy || !profile_count[0] || !profile_count[1]) {
        host_log("state: SAVE PROFILE: no memory (%u KB)", (unsigned)(bytes >> 10));
        profile_free();
        return;
    }
    for (k = 0, bytes = 0; k < profile_nparts; bytes += profile_parts[k].len, k++) {
        memcpy(profile_copy + bytes, profile_parts[k].at, profile_parts[k].len);
    }
    profile_load();
    profile_frames = profile_new = 0;
    profile_on = 1;
    host_log("state: SAVE PROFILE on: the full save's %d parts (%u KB) watched each frame", profile_nparts,
             (unsigned)(bytes >> 10));
}

static void profile_frame(void) {
    const HOST_SPAN* sp = &dc_program.span;
    uint8_t* c = profile_copy;
    int k;
    for (k = 0; k < profile_nparts; c += profile_parts[k].len, k++) {
        const uint8_t* at = profile_parts[k].at;
        uint32_t len = profile_parts[k].len, off = 0;
        int bss = at < (const uint8_t*)sp->data || at >= (const uint8_t*)sp->data_end;
        const uint8_t* base = bss ? (const uint8_t*)sp->bss : (const uint8_t*)sp->data;
        while (off < len) {
            /* to the next span block's edge, so a piece never straddles two marks */
            uint32_t place = (uint32_t)(at + off - base), n = PROFILE_BLOCK - place % PROFILE_BLOCK;
            n = n > len - off ? len - off : n;
            if (memcmp(at + off, c + off, n) != 0) {
                uint32_t* m = &profile_count[bss][place / PROFILE_BLOCK];
                memcpy(c + off, at + off, n);
                if (*m == 0) {
                    profile_new++;
                }
                if (*m != 0xFFFFFFFFu) {
                    (*m)++;
                }
            }
            off += n;
        }
    }
    if (++profile_frames % 600 == 0 && profile_new) {
        profile_new = 0;
        profile_write();
    }
}
