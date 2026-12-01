/*
 * vita_measure.c  The online plan's first measures (the debug menu's MEASURE GAME STATE): what a rollback would have
 * to save and put back each frame, and what that costs.
 *
 * Between two frames (main_sdl.c calls vita_measure_frame after the game's frame) the game's memory is hashed in
 * blocks: its own data and bss (the program's spans, 256-byte blocks) and the Dreamcast's RAM it runs in (1 KB
 * blocks). SAMPLES times, SPACING frames apart, the next frame is hashed again and the blocks that changed counted:
 * the state one frame changes. The blocks any sample saw change are kept as a map, the union a rollback's save
 * would have to cover, and at the end their ranges are logged, then the copy of that much memory is timed (a
 * save's cost, and a restore's). Hashing the RAM takes a few frames' time: the game stutters while it runs (10 s).
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <stdarg.h>
#include <stdio.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>

#include "naomi_host.h"

#define SPAN_BLOCK 256
#define RAM_BLOCK 1024
#define SAMPLES 10
#define SPACING 60

/* the tests' results kept in a file of their own, added to (the log starts again at each start): written once a test
   is done, in one write, never while a game runs on undisturbed. Each line goes to the log too */
#define TESTS_FILE "ux0:data/mvc_2/online_tests.txt"
static char tests_buf[4096];
static int tests_len;

void vita_tests_line(const char* fmt, ...) {
    char line[320];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    n = n >= (int)sizeof line ? (int)sizeof line - 1 : n;
    host_log("%s", line);
    if (tests_len + n + 2 <= (int)sizeof tests_buf) {
        memcpy(tests_buf + tests_len, line, (size_t)n);
        tests_len += n;
        tests_buf[tests_len++] = '\n';
    }
}

/* the lines gathered so far added to the file, under a heading */
void vita_tests_flush(const char* what) {
    char head[96];
    SceUID fd;
    int n;
    if (tests_len == 0) {
        return;
    }
    n = snprintf(head, sizeof head, "== %s (frame %u)\n", what, host_frame());
    fd = sceIoOpen(TESTS_FILE, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, head, (SceSize)n);
        sceIoWrite(fd, tests_buf, (SceSize)tests_len);
        sceIoClose(fd);
    }
    tests_len = 0;
}

static volatile int asked;
static int on, phase, samples;
static unsigned wait_frames;
static uint32_t *span_a, *span_b, *ram_a, *ram_b;
static uint8_t *span_union, *ram_union;
static unsigned nspan, nram;
static uint64_t span_changed_sum, ram_changed_sum, span_changed_most, ram_changed_most, hash_us_most;

int vita_measure_busy(void) {
    return on || asked;
}

void vita_measure_start(void) {
    asked = 1;
}

/* four words at a time, so the multiplies overlap (the RAM's 32 MB in a few frames' time) */
static uint32_t block_hash(const uint32_t* p, unsigned words) {
    uint32_t a = 0x811C9DC5u, b = 0x9E3779B9u, c = 0x85EBCA6Bu, d = 0xC2B2AE35u;
    unsigned i;
    for (i = 0; i + 4 <= words; i += 4) {
        a = (a ^ p[i]) * 0x01000193u;
        b = (b ^ p[i + 1]) * 0x85EBCA77u;
        c = (c ^ p[i + 2]) * 0xC2B2AE3Du;
        d = (d ^ p[i + 3]) * 0x27D4EB2Fu;
    }
    return a ^ (b << 7 | b >> 25) ^ (c << 13 | c >> 19) ^ (d << 21 | d >> 11);
}

static void hash_all(uint32_t* span_out, uint32_t* ram_out) {
    const HOST_SPAN* s = &dc_program.span;
    uint64_t t0 = sceKernelGetProcessTimeWide(), t;
    unsigned i, nd = (unsigned)(s->data_end - s->data) / SPAN_BLOCK;
    for (i = 0; i < nspan; i++) {
        /* the data's blocks, then the bss's (each span's tail under a block left out: a few bytes) */
        const char* p = i < nd ? s->data + (size_t)i * SPAN_BLOCK : s->bss + (size_t)(i - nd) * SPAN_BLOCK;
        span_out[i] = block_hash((const uint32_t*)(const void*)p, SPAN_BLOCK / 4);
    }
    for (i = 0; i < nram; i++) {
        ram_out[i] = block_hash((const uint32_t*)(uintptr_t)(NAOMI_RAM_BASE + (uint32_t)i * RAM_BLOCK), RAM_BLOCK / 4);
    }
    t = sceKernelGetProcessTimeWide() - t0;
    hash_us_most = t > hash_us_most ? t : hash_us_most;
}

static void stop(void) {
    free(span_a), free(span_b), free(ram_a), free(ram_b), free(span_union), free(ram_union);
    span_a = span_b = ram_a = ram_b = NULL;
    span_union = ram_union = NULL;
    on = 0;
}

/* the RAM's changed ranges, the largest first (up to 12), and their bytes in all */
static uint64_t log_ranges(void) {
    struct {
        unsigned first, n;
    } top[12];
    unsigned i = 0, ntop = 0, k;
    uint64_t total = 0;
    memset(top, 0, sizeof top);
    while (i < nram) {
        unsigned first;
        if (!ram_union[i]) {
            i++;
            continue;
        }
        first = i;
        while (i < nram && ram_union[i]) {
            i++;
        }
        total += (uint64_t)(i - first) * RAM_BLOCK;
        for (k = 0; k < 12; k++) {
            if (i - first > top[k].n) {
                memmove(&top[k + 1], &top[k], (11 - k) * sizeof top[0]);
                top[k].first = first, top[k].n = i - first;
                if (ntop < 12) {
                    ntop++;
                }
                break;
            }
        }
    }
    for (k = 0; k < ntop; k++) {
        vita_tests_line("measure:   RAM %08X..%08X, %u KB", NAOMI_RAM_BASE + top[k].first * RAM_BLOCK,
                 NAOMI_RAM_BASE + (top[k].first + top[k].n) * RAM_BLOCK, top[k].n * RAM_BLOCK / 1024);
    }
    return total;
}

/* a save's cost: that many bytes copied into a block of their own (and back: a restore's) */
static void time_copies(uint64_t span_bytes, uint64_t ram_bytes) {
    const HOST_SPAN* s = &dc_program.span;
    size_t want = (size_t)span_bytes + (size_t)ram_bytes, size = (want + 0xFFFFF) & ~(size_t)0xFFFFF;
    SceUID blk = sceKernelAllocMemBlock("measure", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, NULL);
    void* base = NULL;
    uint64_t t0, t1, t2;
    size_t nd = (size_t)(s->data_end - s->data), nb = (size_t)(s->bss_end - s->bss);
    if (blk < 0 || sceKernelGetMemBlockBase(blk, &base) < 0) {
        vita_tests_line("measure: no %u KB block to time a save's copy (%08X)", (unsigned)(size >> 10), (unsigned)blk);
        return;
    }
    /* the game's whole data and bss (the save of the spans), then as many bytes of the RAM (its changed ranges') */
    t0 = sceKernelGetProcessTimeWide();
    memcpy(base, s->data, nd);
    memcpy((char*)base + nd, s->bss, nb);
    t1 = sceKernelGetProcessTimeWide();
    if (ram_bytes > 0 && nd + nb + ram_bytes <= size) {
        memcpy((char*)base + nd + nb, (const void*)(uintptr_t)NAOMI_RAM_BASE, (size_t)ram_bytes);
    }
    t2 = sceKernelGetProcessTimeWide();
    vita_tests_line("measure: a save's copy: the game's data and bss (%u KB) %.2f ms, %u KB of the RAM %.2f ms: %.2f ms a "
             "frame, as much again for a restore", (unsigned)((nd + nb) >> 10), (t1 - t0) / 1000.0,
             (unsigned)(ram_bytes >> 10), (t2 - t1) / 1000.0, (t2 - t0) / 1000.0);
    sceKernelFreeMemBlock(blk);
}

static void finish(void) {
    unsigned i, su = 0;
    uint64_t ram_total;
    for (i = 0; i < nspan; i++) {
        su += span_union[i];
    }
    vita_tests_line("measure: over %d frames a frame changed the game's data and bss by %.1f KB (at most %.1f KB) of %u KB, "
             "and its RAM by %.1f KB (at most %.1f KB); hashing them took %.1f ms", samples,
             span_changed_sum / 1024.0 / samples, span_changed_most / 1024.0, nspan * SPAN_BLOCK / 1024,
             ram_changed_sum / 1024.0 / samples, ram_changed_most / 1024.0, hash_us_most / 1000.0);
    vita_tests_line("measure: all the frames together changed %u KB of the data and bss, and these ranges of the RAM:",
             su * SPAN_BLOCK / 1024);
    ram_total = log_ranges();
    vita_tests_line("measure: %u KB of the RAM in all", (unsigned)(ram_total >> 10));
    time_copies((uint64_t)nspan * SPAN_BLOCK, ram_total);
    {
        extern void vita_prof_logic_summary(char* out, int n);
        char logic[200];
        vita_prof_logic_summary(logic, sizeof logic);
        vita_tests_line("measure: the game's logic a frame since the start (a rollback's frame run again): %s", logic);
    }
    vita_tests_flush("MEASURE GAME STATE");
    stop();
}

void vita_measure_frame(void) {
    unsigned i;
    if (asked && !on) {
        const HOST_SPAN* s = &dc_program.span;
        asked = 0;
        nspan = (unsigned)((s->data_end - s->data) / SPAN_BLOCK + (s->bss_end - s->bss) / SPAN_BLOCK);
        nram = NAOMI_RAM_SIZE / RAM_BLOCK;
        span_a = malloc(nspan * 4), span_b = malloc(nspan * 4);
        ram_a = malloc(nram * 4), ram_b = malloc(nram * 4);
        span_union = calloc(nspan, 1), ram_union = calloc(nram, 1);
        if (!span_a || !span_b || !ram_a || !ram_b || !span_union || !ram_union) {
            host_log("measure: no memory for the hashes");
            stop();
            return;
        }
        on = 1, phase = 0, samples = 0, wait_frames = 0;
        span_changed_sum = ram_changed_sum = span_changed_most = ram_changed_most = hash_us_most = 0;
        host_log("measure: the game's state, %d samples %d frames apart (the game stutters at each)", SAMPLES, SPACING);
        return;
    }
    if (!on) {
        return;
    }
    if (phase == 0) {
        if (++wait_frames < SPACING) {
            return;
        }
        wait_frames = 0;
        hash_all(span_a, ram_a);
        phase = 1;
    } else {
        uint64_t sc = 0, rc = 0;
        hash_all(span_b, ram_b);
        for (i = 0; i < nspan; i++) {
            if (span_a[i] != span_b[i]) {
                sc += SPAN_BLOCK;
                span_union[i] = 1;
            }
        }
        for (i = 0; i < nram; i++) {
            if (ram_a[i] != ram_b[i]) {
                rc += RAM_BLOCK;
                ram_union[i] = 1;
            }
        }
        span_changed_sum += sc, ram_changed_sum += rc;
        span_changed_most = sc > span_changed_most ? sc : span_changed_most;
        ram_changed_most = rc > ram_changed_most ? rc : ram_changed_most;
        phase = 0;
        if (++samples == SAMPLES) {
            finish();
        }
    }
}
