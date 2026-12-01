/*
 * net_state.c  Rollback's first stage (ports/MULTIPLAYER.md): the game's whole state saved between two frames and
 * put back, and the debug menu's ROLLBACK TEST that proves it.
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
 * The test (in a fight, alone: not in a session), every 3 s, 12 times: the state saved at a frame T, the frames T and
 * T+1 run (their controls kept) and the state there (A) kept; then the state of T put back and the same two frames
 * run again, unseen and unheard (resim: not handed to the renderer, the sound's frame not run), and the state compared
 * with A. The same means the save holds everything the game's frames depend on (a rollback's resimulation would come
 * out right); a difference names the bytes (the game's data or bss by offset, the RAM by address, the port's by
 * name). The cost of a save and of a restore is logged too. The game stops for about half a second at each.
 *
 * The RAM: no room for a copy of its 32 MB (the first try had none), so its 1 KB blocks are hashed at T and at A, and
 * only the blocks seen changing are copied: the set is learned, a run that finds blocks outside it adds them and is
 * a learning run (no restore); the set is what a rollback's save of the RAM will have to cover.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"
#include "naomi_input.h"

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

static THREAD_STATE kept_thread;        /* the test's */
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

static void resim_set(int on) {
    resim = on;
    rd_discard = on;
}

/* ---- the port's statics the game reads ---- */

#define REGIONS 16

typedef struct {
    void* at;
    size_t size;
    const char* name;
} REGION;

int board_state_regions(void** at, size_t* size, const char** name, int max);    /* naomi_board.c */
int shinobi_state_regions(void** at, size_t* size, const char** name, int max);  /* dc_shinobi.c */
int nl_tex_state_regions(void** at, size_t* size, const char** name, int max);   /* nl_tex.c */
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

/* ---- the test ---- */

#define TEST_RUNS 12
#define TEST_EVERY 180      /* frames between two */
#define RAM_BLOCK 1024
#define RAM_BLOCKS (NAOMI_RAM_SIZE / RAM_BLOCK)

static volatile int test_asked;
static int testing, phase, runs_left, run_no;
static unsigned next_at;
static HOST_INPUT rec[2];
static uint8_t *span_s, *span_a, *reg_s, *reg_a, *ram_in_set, *ram_copy;
static uint32_t *ram_hash_s, *ram_hash_a;
static int32_t* ram_copy_at;            /* a block's place in ram_copy (in blocks), -1 outside the set */
static unsigned ram_set, ram_copy_room; /* blocks in the set, room in ram_copy */
static int passes, fails, learning;
#define RAM_SET_MOST 8192               /* 8 MB at most */

void vita_state_test_start(void) {
    test_asked = 1;
}

int vita_state_test_busy(void) {
    return testing || test_asked;
}

static uint32_t span_size(void) {
    const HOST_SPAN* s = &dc_program.span;
    return (uint32_t)(s->data_end - s->data) + (uint32_t)(s->bss_end - s->bss);
}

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

/* the copy of the spans' saved parts, either way (to: the buffer, laid out as the whole) */
static void span_parts(uint8_t* buf, int to_buf) {
    const HOST_SPAN* s = &dc_program.span;
    size_t nd = (size_t)(s->data_end - s->data), nb = (size_t)(s->bss_end - s->bss), at = 0;
    unsigned k;
    skip_check();
    if (to_buf) {
        copy_fast(buf, s->data, nd);
    } else {
        copy_fast(s->data, buf, nd);
    }
    for (k = 0; k <= (skip_ok ? sizeof bss_skip / sizeof bss_skip[0] : 0); k++) {
        size_t end = skip_ok && k < sizeof bss_skip / sizeof bss_skip[0] ? bss_skip[k].from : nb;
        if (end > at) {
            if (to_buf) {
                copy_fast(buf + nd + at, s->bss + at, end - at);
            } else {
                copy_fast(s->bss + at, buf + nd + at, end - at);
            }
        }
        if (skip_ok && k < sizeof bss_skip / sizeof bss_skip[0]) {
            at = bss_skip[k].to;
        }
    }
}

static void span_save(uint8_t* out) {
    span_parts(out, 1);
}

static void span_load(const uint8_t* in) {
    span_parts((uint8_t*)in, 0);
}

/* the whole, for the test's comparison */
static void span_copy_all(uint8_t* out) {
    const HOST_SPAN* s = &dc_program.span;
    size_t nd = (size_t)(s->data_end - s->data);
    copy_fast(out, s->data, nd);
    copy_fast(out + nd, s->bss, (size_t)(s->bss_end - s->bss));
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

/* the RAM's set as ranges, for the log */
static void ram_set_log(void) {
    unsigned i = 0, told = 0;
    while (i < RAM_BLOCKS && told < 16) {
        unsigned first;
        if (!ram_in_set[i]) {
            i++;
            continue;
        }
        first = i;
        while (i < RAM_BLOCKS && ram_in_set[i]) {
            i++;
        }
        host_log("state:   the RAM's set: %08X..%08X (%u KB)", (unsigned)(NAOMI_RAM_BASE + first * RAM_BLOCK),
                 (unsigned)(NAOMI_RAM_BASE + i * RAM_BLOCK), i - first);
        told++;
    }
}

static void test_stop(void) {
    if (ram_in_set != NULL) {
        host_log("state: ROLLBACK TEST over: %d of %d runs the same after the restore, %d learning the RAM's set (%u KB)",
                 passes, passes + fails, learning, ram_set);
        ram_set_log();
    }
    free(span_s), free(span_a), free(reg_s), free(reg_a), free(ram_in_set), free(ram_copy), free(ram_hash_s);
    free(ram_hash_a), free(ram_copy_at);
    span_s = span_a = reg_s = reg_a = ram_in_set = ram_copy = NULL;
    ram_hash_s = ram_hash_a = NULL;
    ram_copy_at = NULL;
    ram_set = ram_copy_room = 0;
    testing = 0;
}

/* the blocks marked new added to the set, ram_copy grown and the places made again: 0 when it would be too big */
static int ram_set_grow(void) {
    unsigned i, k = 0, n = 0;
    for (i = 0; i < RAM_BLOCKS; i++) {
        n += ram_in_set[i] != 0;
    }
    if (n > RAM_SET_MOST) {
        return 0;
    }
    if (n > ram_copy_room) {
        uint8_t* c = realloc(ram_copy, (size_t)n * RAM_BLOCK);
        if (c == NULL) {
            return 0;
        }
        ram_copy = c, ram_copy_room = n;
    }
    for (i = 0; i < RAM_BLOCKS; i++) {
        ram_copy_at[i] = ram_in_set[i] ? (int32_t)k++ : -1;
    }
    ram_set = n;
    return 1;
}

static void ram_hash_all(uint32_t* out) {
    unsigned i;
    for (i = 0; i < RAM_BLOCKS; i++) {
        out[i] = block_hash((const uint32_t*)(uintptr_t)(NAOMI_RAM_BASE + i * RAM_BLOCK));
    }
}

static int test_begin(void) {
    uint32_t n = span_size();
    regions_find();
    span_s = malloc(n), span_a = malloc(n);
    reg_s = malloc(regions_bytes), reg_a = malloc(regions_bytes);
    ram_in_set = calloc(RAM_BLOCKS, 1);
    ram_hash_s = malloc(RAM_BLOCKS * 4);
    ram_hash_a = malloc(RAM_BLOCKS * 4);
    ram_copy_at = malloc(RAM_BLOCKS * 4);
    if (!span_s || !span_a || !reg_s || !reg_a || !ram_in_set || !ram_hash_s || !ram_hash_a || !ram_copy_at) {
        host_log("state: ROLLBACK TEST: no memory for the copies (%u KB)", (unsigned)((2 * n + RAM_BLOCKS * 13) >> 10));
        test_stop();
        return 0;
    }
    ram_set_grow();
    testing = 1, phase = 0, runs_left = TEST_RUNS, run_no = 0, passes = fails = learning = 0;
    next_at = host_frame() + 30;
    host_log("state: ROLLBACK TEST: %d runs, %d frames apart (the game's data and bss %u KB, the port's %u bytes in %d "
             "pieces)", TEST_RUNS, TEST_EVERY, (unsigned)(n >> 10), (unsigned)regions_bytes, nregions);
    return 1;
}

/* the spans' bytes that differ from a, as up to 12 ranges (the game's data or bss and their offsets: nm names them) */
static int span_diff(const uint8_t* a) {
    const HOST_SPAN* s = &dc_program.span;
    uint32_t nd = (uint32_t)(s->data_end - s->data), n = span_size(), o = 0, told = 0, ranges = 0, bytes = 0;
    while (o + 4 <= n) {
        const uint8_t* p = o < nd ? (const uint8_t*)s->data + o : (const uint8_t*)s->bss + (o - nd);
        uint32_t first, last;
        if (memcmp(p, a + o, 4) == 0) {
            o += 4;
            continue;
        }
        first = last = o;
        /* the range: on while the next difference is within 64 bytes */
        while (o + 4 <= n && o - last <= 64) {
            const uint8_t* q = o < nd ? (const uint8_t*)s->data + o : (const uint8_t*)s->bss + (o - nd);
            if (memcmp(q, a + o, 4) != 0) {
                last = o;
                bytes += 4;
            }
            o += 4;
        }
        ranges++;
        if (told < 12) {
            host_log("state:   differs: the game's %s +%X..+%X", first < nd ? "data" : "bss",
                     (unsigned)(first < nd ? first : first - nd), (unsigned)((last < nd ? last : last - nd) + 4));
            told++;
        }
    }
    if (ranges > 0) {
        host_log("state:   the game's data and bss: %u bytes differ in %u ranges", (unsigned)bytes, (unsigned)ranges);
    }
    return ranges > 0;
}

static int regions_diff(const uint8_t* a) {
    int i, bad = 0;
    for (i = 0; i < nregions; i++) {
        if (memcmp(regions[i].at, a, regions[i].size) != 0) {
            host_log("state:   differs: the port's %s", regions[i].name);
            bad = 1;
        }
        a += regions[i].size;
    }
    return bad;
}

static double ms(uint64_t a, uint64_t b) {
    return (b - a) / 1000.0;
}

/* the main loop's frame: naomi_run_frame, and the test's work around it while one runs */
void vita_state_frame(HOST_INPUT* in) {
    const uint8_t* ram = (const uint8_t*)(uintptr_t)NAOMI_RAM_BASE;
    if (test_asked && !testing) {
        test_asked = 0;
        if (vita_net_active()) {
            host_log("state: ROLLBACK TEST: not in a session");
        } else {
            test_begin();
        }
    }
    if (!testing) {
        naomi_run_frame();
        return;
    }
    switch (phase) {
    case 0:     /* the frame before T: the game thread keeps its registers and stack as it ends */
        if (host_frame() >= next_at) {
            have_ctx = 0;
            want_ctx = 1;
            phase = 1;
        }
        naomi_run_frame();
        return;
    case 1: {   /* T: the rest saved, then T run */
        uint64_t t0, t1, t2, t3;
        if (!thread_keep(&kept_thread)) {
            host_log("state: ROLLBACK TEST: the game's registers not kept (a frame without nlWaitVSync)");
            want_ctx = 0;
            phase = 0;
            next_at = host_frame() + TEST_EVERY;
            naomi_run_frame();
            return;
        }
        t0 = sceKernelGetProcessTimeWide();
        span_save(span_s);
        t1 = sceKernelGetProcessTimeWide();
        span_save(span_a);      /* again, into a second buffer: a save's cost once the memory is warm */
        t2 = sceKernelGetProcessTimeWide();
        regions_save(reg_s);
        {
            uint64_t c0 = sceKernelGetProcessTimeWide(), c1;
            unsigned i;
            for (i = 0; i < RAM_BLOCKS; i++) {
                if (ram_copy_at[i] >= 0) {
                    memcpy(ram_copy + (size_t)ram_copy_at[i] * RAM_BLOCK, ram + (size_t)i * RAM_BLOCK, RAM_BLOCK);
                }
            }
            c1 = sceKernelGetProcessTimeWide();
            ram_hash_all(ram_hash_s);
            t3 = sceKernelGetProcessTimeWide();
            run_no++;
            host_log("state: run %d at frame %u: the game's data and bss saved in %.2f ms (%.2f again), its stack %u "
                     "bytes (the most %u), the RAM's set (%u KB) %.2f ms, the RAM hashed in %.1f ms", run_no,
                     host_frame(), ms(t0, t1), ms(t1, t2), (unsigned)stack_len, (unsigned)stack_most, ram_set, ms(c0, c1),
                     ms(c1, t3));
        }
        rec[0] = *in;
        naomi_run_frame();
        phase = 2;
        return;
    }
    case 2:     /* T+1 */
        rec[1] = *in;
        naomi_run_frame();
        phase = 3;
        return;
    case 3: {   /* T+2: the state A kept; T's put back, T and T+1 run again unseen; compared */
        HOST_INPUT now = *in;
        uint64_t t0, t1, t2, t3, t4;
        unsigned i, changed = 0, fresh = 0, ram_bad = 0, first_bad = 0;
        int bad;
        t0 = sceKernelGetProcessTimeWide();
        span_copy_all(span_a);
        regions_save(reg_a);
        ram_hash_all(ram_hash_a);
        for (i = 0; i < RAM_BLOCKS; i++) {
            if (ram_hash_a[i] != ram_hash_s[i]) {
                changed++;
                if (!ram_in_set[i]) {
                    ram_in_set[i] = 1;
                    fresh++;
                }
            }
        }
        t1 = sceKernelGetProcessTimeWide();
        if (fresh > 0) {
            /* blocks changed outside the set: they can't be put back this time; the set grown for the next run */
            int ok = ram_set_grow();
            learning++;
            host_log("state: run %d: learning the RAM: %u KB changed in the two frames, %u KB of them new (the set now "
                     "%u KB%s)", run_no, changed, fresh, ram_set, ok ? "" : ", too big: the test stops");
            naomi_run_frame();
            phase = 0;
            next_at = host_frame() + TEST_EVERY;
            if (--runs_left == 0 || !ok) {
                test_stop();
            }
            return;
        }
        /* the restore: the spans, the port's, the RAM's changed blocks; the game thread's own when it is woken */
        span_load(span_s);
        regions_load(reg_s);
        for (i = 0; i < RAM_BLOCKS; i++) {
            if (ram_hash_a[i] != ram_hash_s[i]) {
                memcpy((void*)(uintptr_t)(NAOMI_RAM_BASE + i * RAM_BLOCK),
                       ram_copy + (size_t)ram_copy_at[i] * RAM_BLOCK, RAM_BLOCK);
            }
        }
        restore_from = &kept_thread;
        want_restore = 1;
        t2 = sceKernelGetProcessTimeWide();
        resim_set(1);
        *in = rec[0];
        naomi_run_frame();
        *in = rec[1];
        naomi_run_frame();
        resim_set(0);
        *in = now;
        t3 = sceKernelGetProcessTimeWide();
        host_log("state: run %d: the restore %.2f ms (%u KB of the RAM changed in the two frames), the two frames run "
                 "again in %.2f ms", run_no, ms(t1, t2), changed, ms(t2, t3));
        bad = span_diff(span_a);
        bad |= regions_diff(reg_a);
        for (i = 0; i < RAM_BLOCKS; i++) {
            const uint32_t* p = (const uint32_t*)(const void*)(ram + (size_t)i * RAM_BLOCK);
            if (block_hash(p) != ram_hash_a[i]) {
                if (ram_bad++ < 8) {
                    host_log("state:   differs: the RAM's block %08X (%s in the first run)",
                             (unsigned)(NAOMI_RAM_BASE + i * RAM_BLOCK),
                             ram_hash_a[i] != ram_hash_s[i] ? "changed" : "unchanged");
                }
                first_bad = first_bad ? first_bad : NAOMI_RAM_BASE + i * RAM_BLOCK;
            }
        }
        if (ram_bad > 0) {
            host_log("state:   the RAM: %u KB differ (the first at %08X)", ram_bad, first_bad);
            bad = 1;
        }
        t4 = sceKernelGetProcessTimeWide();
        if (bad) {
            fails++;
        } else {
            passes++;
        }
        host_log("state: run %d: %s (compared in %.1f ms; the state A taken in %.1f ms)", run_no,
                 bad ? "DIFFERENT after the restore" : "the same after the restore", ms(t3, t4), ms(t0, t1));
        naomi_run_frame();      /* T+2, on the state the second run made */
        phase = 0;
        next_at = host_frame() + TEST_EVERY;
        if (--runs_left == 0) {
            test_stop();
        }
        return;
    }
    }
}

/* ---- the session's rollback (net_session.c): the frames run on a guess saved, each, in a ring of SNAPS; put
   back when the other's controls come and differ, the frames since run again (each saved anew on the way).

   A save is small: only the game's data and bss blocks (256 bytes) seen changing, and the RAM's (1 KB), not the
   whole. The spans' set: each frame a sixteenth of the game's data and bss hashed by blocks (the spans in 16 frames,
   from the session's start: the select and the fight's intro have it whole before the fight), a block that changed
   joins at once. The RAM's: its fight work (the test's), and a block seen changing at 3 looks in a row (a load fills
   a block once). A set that grows waits for no frame to be saved (the ring's places change).

   Its side effects put right too: a texture the game reloaded in the frames taken back is reloaded as it was
   (nlCommonTextureReloadA's journal), and a sound request in a frame run again is heard only if it was not heard
   in that frame before (the game never reads the driver back: nlsndSeqRequest). ---- */

#define SNAPS 8
#define SPAN_BLOCK 256
#define RAM_LIVE_MOST 192           /* blocks (KB) at most in the RAM's set */

typedef struct {
    uint32_t frame;
    int valid;
    uint8_t *span, *ram, *reg;
    THREAD_STATE th;
} SNAP;

static SNAP snaps[SNAPS];
static int live_on;

/* the spans' set */
static uint32_t span_blocks;                    /* the spans' blocks, data then bss */
static uint8_t* span_in;                        /* 1 in the set, 2 found (joins once nothing is saved) */
static int32_t* span_at;                        /* its place in a save, -1 out */
static uint32_t* span_hash;
static unsigned span_set, span_new, span_look;
/* the RAM's */
static uint8_t *live_in_set, *live_seen;
static int32_t* live_at;
static uint32_t* live_hash;
static unsigned live_set, live_new, sample_top, sample_all;
static unsigned snap_span_room, snap_ram_room;  /* blocks each save has room for */

static const struct {
    uint32_t from, to;
} live_seed[] = {
    { 0x8CE60000u, 0x8CE64000u }, { 0x8CEB0000u, 0x8CEB9000u }, { 0x8CEDB000u, 0x8CEDC000u },
    { 0x8CEEB000u, 0x8CEEC000u },
};

static uint8_t* span_block_ptr(uint32_t b) {
    const HOST_SPAN* s = &dc_program.span;
    uint32_t o = b * SPAN_BLOCK, nd = (uint32_t)(s->data_end - s->data);
    return o < nd ? (uint8_t*)s->data + o : (uint8_t*)s->bss + (o - nd);
}

/* a block that is never saved: past a span's end (its tail), or in a buffer no fight depends on */
static int span_block_skipped(uint32_t b) {
    const HOST_SPAN* s = &dc_program.span;
    uint32_t o = b * SPAN_BLOCK, nd = (uint32_t)(s->data_end - s->data), nb = (uint32_t)(s->bss_end - s->bss);
    unsigned k;
    if (o < nd) {
        return o + SPAN_BLOCK > nd;
    }
    o -= nd;
    if (o + SPAN_BLOCK > nb) {
        return 1;
    }
    for (k = 0; skip_ok && k < sizeof bss_skip / sizeof bss_skip[0]; k++) {
        if (o + SPAN_BLOCK > bss_skip[k].from && o < bss_skip[k].to) {
            return 1;
        }
    }
    return 0;
}

static void snaps_invalidate(void) {
    unsigned i;
    for (i = 0; i < SNAPS; i++) {
        snaps[i].valid = 0;
    }
}

/* the sets' new blocks in, the places made again, the saves grown (all of them invalid then): 0 without room */
static int sets_grow(void) {
    unsigned i, k, ns = 0, nr = 0;
    for (i = 0; i < span_blocks; i++) {
        ns += span_in[i] != 0;
    }
    for (i = 0; i < RAM_BLOCKS; i++) {
        nr += live_in_set[i] != 0;
    }
    if (ns > snap_span_room || nr > snap_ram_room) {
        unsigned rs = ns + 256, rr = nr + 16;
        for (i = 0; i < SNAPS; i++) {
            uint8_t* a = realloc(snaps[i].span, (size_t)rs * SPAN_BLOCK);
            uint8_t* b;
            if (a == NULL) {
                return 0;
            }
            snaps[i].span = a;
            b = realloc(snaps[i].ram, (size_t)rr * RAM_BLOCK);
            if (b == NULL) {
                return 0;
            }
            snaps[i].ram = b;
        }
        snap_span_room = rs, snap_ram_room = rr;
    }
    for (i = 0, k = 0; i < span_blocks; i++) {
        span_at[i] = span_in[i] ? (int32_t)k++ : -1;
        span_in[i] = span_in[i] ? 1 : 0;
    }
    for (i = 0, k = 0; i < RAM_BLOCKS; i++) {
        live_at[i] = live_in_set[i] ? (int32_t)k++ : -1;
        live_in_set[i] = live_in_set[i] ? 1 : 0;
    }
    span_set = ns, live_set = nr;
    span_new = live_new = 0;
    snaps_invalidate();
    return 1;
}

static void live_free(void) {
    unsigned i;
    for (i = 0; i < SNAPS; i++) {
        free(snaps[i].span), free(snaps[i].ram), free(snaps[i].reg), free(snaps[i].th.stack);
        memset(&snaps[i], 0, sizeof snaps[i]);
    }
    free(span_in), free(span_at), free(span_hash), free(live_in_set), free(live_seen), free(live_at), free(live_hash);
    span_in = live_in_set = live_seen = NULL;
    span_at = live_at = NULL;
    span_hash = live_hash = NULL;
    span_set = live_set = snap_span_room = snap_ram_room = 0;
    live_on = 0;
}

/* the rollback on for a session (its sets, its ring, the game thread's registers kept at each frame's end), or off */
int vita_state_live(int on) {
    unsigned i, k;
    if (!on) {
        if (live_on) {
            host_log("state: the rollback's sets at the end: the game's data and bss %u KB, the RAM %u KB",
                     span_set * SPAN_BLOCK / 1024, live_set);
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
    span_blocks = span_size() / SPAN_BLOCK + 1;
    span_in = calloc(span_blocks, 1);
    span_at = malloc(span_blocks * 4);
    span_hash = calloc(span_blocks, 4);
    live_in_set = calloc(RAM_BLOCKS, 1);
    live_seen = calloc(RAM_BLOCKS, 1);
    live_at = malloc(RAM_BLOCKS * 4);
    live_hash = calloc(RAM_BLOCKS, 4);
    if (!span_in || !span_at || !span_hash || !live_in_set || !live_seen || !live_at || !live_hash) {
        host_log("state: no memory for the rollback's sets");
        live_free();
        return 0;
    }
    for (i = 0; i < SNAPS; i++) {
        snaps[i].reg = malloc(regions_bytes);
        if (snaps[i].reg == NULL) {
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
    span_look = sample_top = sample_all = 0;
    live_on = 1;
    have_ctx = 0;
    always_ctx = 1, want_ctx = 1;
    host_log("state: the rollback on: a ring of %d saves; the game's data and bss learned by blocks, the RAM's set %u KB",
             SNAPS, live_set);
    return 1;
}

static SNAP* snap_of(uint32_t frame) {
    SNAP* s = &snaps[frame % SNAPS];
    return s->valid && s->frame == frame ? s : NULL;
}

/* frame (about to run) saved: the sets' blocks, the port's, the game thread's registers and stack from the last
   frame's end; 0 if it can't be */
int vita_state_live_save(uint32_t frame) {
    const uint8_t* ram = (const uint8_t*)(uintptr_t)NAOMI_RAM_BASE;
    SNAP* s = &snaps[frame % SNAPS];
    unsigned i;
    if (!live_on || !thread_keep(&s->th)) {
        return 0;
    }
    for (i = 0; i < span_blocks; i++) {
        /* runs of blocks in one copy */
        if (span_at[i] >= 0) {
            unsigned j = i + 1;
            while (j < span_blocks && span_at[j] == span_at[j - 1] + 1 &&
                   span_block_ptr(j) == span_block_ptr(j - 1) + SPAN_BLOCK) {
                j++;
            }
            copy_fast(s->span + (size_t)span_at[i] * SPAN_BLOCK, span_block_ptr(i), (size_t)(j - i) * SPAN_BLOCK);
            i = j - 1;
        }
    }
    regions_save(s->reg);
    for (i = 0; i < RAM_BLOCKS; i++) {
        if (live_at[i] >= 0) {
            unsigned j = i + 1;
            while (j < RAM_BLOCKS && live_at[j] == live_at[j - 1] + 1) {
                j++;
            }
            copy_fast(s->ram + (size_t)live_at[i] * RAM_BLOCK, ram + (size_t)i * RAM_BLOCK, (size_t)(j - i) * RAM_BLOCK);
            i = j - 1;
        }
    }
    s->frame = frame;
    s->valid = 1;
    return 1;
}

static void tex_undo(uint32_t frame);

/* frame's save put back (the game thread's own when it is woken for the next frame): 0 without one */
int vita_state_live_load(uint32_t frame) {
    SNAP* s = snap_of(frame);
    unsigned i;
    if (s == NULL) {
        return 0;
    }
    for (i = 0; i < span_blocks; i++) {
        if (span_at[i] >= 0) {
            unsigned j = i + 1;
            while (j < span_blocks && span_at[j] == span_at[j - 1] + 1 &&
                   span_block_ptr(j) == span_block_ptr(j - 1) + SPAN_BLOCK) {
                j++;
            }
            copy_fast(span_block_ptr(i), s->span + (size_t)span_at[i] * SPAN_BLOCK, (size_t)(j - i) * SPAN_BLOCK);
            i = j - 1;
        }
    }
    regions_load(s->reg);
    for (i = 0; i < RAM_BLOCKS; i++) {
        if (live_at[i] >= 0) {
            unsigned j = i + 1;
            while (j < RAM_BLOCKS && live_at[j] == live_at[j - 1] + 1) {
                j++;
            }
            copy_fast((void*)(uintptr_t)(NAOMI_RAM_BASE + i * RAM_BLOCK), s->ram + (size_t)live_at[i] * RAM_BLOCK,
                      (size_t)(j - i) * RAM_BLOCK);
            i = j - 1;
        }
    }
    /* the board's frame count is back to the saved frame's: the reloads made in the frames after it undone */
    tex_undo(host_frame() + 1);
    restore_from = &s->th;
    want_restore = 1;
    return 1;
}

/* no frame on a guess any more: the sets' new blocks may join now */
void vita_state_live_release(void) {
    if (live_on && (span_new > 0 || live_new > 0)) {
        unsigned a = span_set, b = live_set;
        if (sets_grow() && (span_set - a) * SPAN_BLOCK / 1024 + (live_set - b) >= 16) {
            host_log("state: the rollback's sets now: the game's data and bss %u KB, the RAM %u KB",
                     span_set * SPAN_BLOCK / 1024, live_set);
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

/* each frame run on its own (not again): a sixteenth of the spans' blocks and 32 of the RAM's looked at; pending
   says a frame is on a guess (the sets wait to grow) */
void vita_state_live_sample(int pending) {
    unsigned k, per = span_blocks / 16 + 1;
    if (!live_on) {
        return;
    }
    for (k = 0; k < per; k++, span_look = (span_look + 1) % span_blocks) {
        uint32_t h;
        if (span_in[span_look] || span_block_skipped(span_look)) {
            continue;
        }
        h = block_hash((const uint32_t*)(const void*)span_block_ptr(span_look)) | 1u;
        if (span_hash[span_look] != 0 && h != span_hash[span_look]) {
            span_in[span_look] = 2;
            span_new++;
        }
        span_hash[span_look] = h;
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

/* ---- the textures the game reloads (nl_tex.c calls in): a journal of the frames that may be taken back ---- */

int nlCommonTextureReloadA(int index, const void* texels);

#define TEX_JOURNAL 256

static struct {
    uint32_t frame;
    int index;
    const void *before, *after;
} tex_journal[TEX_JOURNAL];
static unsigned tex_head, tex_n;
static const void* tex_src[0x1000];     /* NL_MAX_TEX: each texture's last texels */
static int tex_undoing;

void vita_state_tex_reload(int index, const void* texels) {
    unsigned k;
    if (index < 0 || index >= 0x1000 || tex_undoing) {
        return;
    }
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
}

/* the reloads of frame and after undone, the latest first (each texture back to the texels it had before) */
static void tex_undo(uint32_t frame) {
    tex_undoing = 1;
    while (tex_n > 0) {
        unsigned k = (tex_head + tex_n - 1) % TEX_JOURNAL;
        if ((int32_t)(tex_journal[k].frame - frame) < 0) {
            break;
        }
        if (tex_journal[k].before != NULL) {
            nlCommonTextureReloadA(tex_journal[k].index, tex_journal[k].before);
        }
        tex_src[tex_journal[k].index] = tex_journal[k].before;
        tex_n--;
    }
    tex_undoing = 0;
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
