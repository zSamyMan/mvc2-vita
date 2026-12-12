/*
 * vita_prof.c  The game's frame split for the log (prof.h's zones on the Vita): while the debug menu's PROFILE THE
 * GAME is on, each zone's microseconds are added up, and every 2 s (main_sdl.c's perf line) a line gives them a
 * frame: the library's models, sprites and strips, the sound's driver (the emulated ARM7), its channels and its
 * mix, the disc, the game's interrupts, and the rest of the game's own code.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>

#include "naomi_host.h"
#include "prof.h"
#include "resim_parts.h"

volatile int vita_prof_on;
static volatile uint32_t zone_us[PZ_COUNT];
static volatile uint32_t counts[VC_COUNT];
uint32_t vita_prof_read_x100 = 70;     /* measured when the profile is first on */

void vita_prof_count(int what, uint32_t n) {
    if (what >= 0 && what < VC_COUNT) {
        counts[what] += n;  /* the game's thread only */
    }
}

/* a tick read's cost: 4000 of them back to back */
static void calibrate(void) {
    uint32_t t0 = sceKernelGetProcessTimeLow(), t1;
    int i;
    for (i = 0; i < 4000; i++) {
        (void)sceKernelGetProcessTimeLow();
    }
    t1 = sceKernelGetProcessTimeLow();
    vita_prof_read_x100 = (t1 - t0) * 100u / 4000u;
    host_log("prof: a tick read costs %.2f us (taken off the models' groups' parts)", vita_prof_read_x100 / 100.0);
}

uint32_t vita_prof_now(void) {
    return sceKernelGetProcessTimeLow();
}

/* the zones a frame's time is known by (as vita_prof_report adds them up), kept running: vita_prof_frame takes a
   frame's share */
static volatile uint32_t known_total;

/* the rollback stress test's frames run again (net_gekko.c): the game thread's zones while one runs, kept apart */
static volatile int resim_on;
static const int resim_zones[VITA_PROF_RESIM_N] = { PZ_NL_OBJ, PZ_NL_SPRITE, PZ_NL_STRIP, PZ_NL_TEX, PZ_GD_READ,
                                                     PZ_GAME_SETUP, PZ_GAME_IRQ, PZ_SND_PREPARE };
static uint32_t resim_us[VITA_PROF_RESIM_N];

/* and by the game's routines (resim_wrap.c): each moment given to the innermost part running, on the game's thread.
   A routine left by a restore, or begun before the timing, has no token that fits the depth: nothing is taken off */
#define PART_DEPTH 24
volatile int resim_parts_on;
static uint32_t part_us[RP_COUNT], part_at, part_begun, part_whole, part_reads;
static uint8_t part_stack[PART_DEPTH];
static int part_depth;

static void part_mark(void) {
    uint32_t t = sceKernelGetProcessTimeLow();
    if (part_depth > 0) {
        part_us[part_stack[part_depth - 1]] += t - part_at;
    }
    part_at = t;
    part_reads++;
}

int resim_part_in(int part) {
    if (part_depth >= PART_DEPTH) {
        return 0;
    }
    part_mark();
    part_stack[part_depth++] = (uint8_t)part;
    return part_depth;
}

void resim_part_out(int token) {
    if (!resim_parts_on || token > part_depth) {
        return;
    }
    part_mark();
    part_depth = token - 1;
}

const uint32_t* vita_prof_resim_parts(uint32_t* whole, uint32_t* reads) {
    *whole = part_whole;
    *reads = part_reads;
    return part_us;
}

void vita_prof_resim(int on) {
    if (on && vita_prof_on) {
        memset(part_us, 0, sizeof part_us);
        part_depth = 0;
        part_reads = 0;
        part_begun = part_at = sceKernelGetProcessTimeLow();
        resim_parts_on = 1;
    } else if (resim_parts_on) {
        part_mark();
        part_whole = part_at - part_begun;
        resim_parts_on = 0;
    }
    resim_on = on;
}

/* the frames run again since the last take: each zone's microseconds, added to out and cleared */
void vita_prof_resim_take(uint64_t* out) {
    int i;
    for (i = 0; i < VITA_PROF_RESIM_N; i++) {
        out[i] += __sync_fetch_and_and(&resim_us[i], 0);
    }
}

void vita_prof_add(int zone, uint32_t us) {
    if ((int32_t)us < 0) {
        us = 0;             /* PROF_START's time has its low bit set: stopped in the same microsecond, it is -1 */
    }
    if (zone >= 0 && zone < PZ_COUNT) {
        if (resim_on) {
            int i;
            for (i = 0; i < VITA_PROF_RESIM_N; i++) {
                if (resim_zones[i] == zone || (i == 4 && zone == PZ_GD_OPEN)) {
                    __sync_fetch_and_add(&resim_us[i], us);
                    break;
                }
            }
        }
        __sync_fetch_and_add(&zone_us[zone], us);   /* the disc's zones come from its reader too */
        if (zone == PZ_NL_OBJ || zone == PZ_NL_SPRITE || zone == PZ_NL_STRIP || zone == PZ_GD_READ ||
            zone == PZ_GD_OPEN || zone == PZ_GAME_SETUP) {
            __sync_fetch_and_add(&known_total, us);
        }
    }
}

/* each frame's own logic (main_sdl.c: the game's frame, the sound and the presenting aside, less the library's
   drawing and the disc): what a frame run again by a rollback would cost, its drawing dropped (rd_discard). Kept a
   frame at a time, so that the report gives the worst frames, not the mean alone */
#define LOGIC_MOST 256
static uint16_t logic_us[LOGIC_MOST];
static int nlogic;
static uint32_t known_at;

/* and over the whole run, in 0.1 ms steps to 25 ms (the last step all above), for vita_prof_logic_summary */
#define LOGIC_BINS 250
static uint32_t logic_bins[LOGIC_BINS], logic_frames;
static uint64_t logic_sum;

void vita_prof_frame(uint32_t run_us) {
    uint32_t k = known_total - known_at, l;
    known_at += k;
    if (!vita_prof_on) {
        return;
    }
    l = run_us > k ? run_us - k : 0;
    logic_bins[l / 100 < LOGIC_BINS ? l / 100 : LOGIC_BINS - 1]++;
    logic_frames++;
    logic_sum += l;
    if (nlogic < LOGIC_MOST) {
        logic_us[nlogic++] = (uint16_t)(l > 65535 ? 65535 : l);
    }
}

/* the run's frames so far: mean, 50, 90, 99 and 99.9% under, the worst step */
void vita_prof_logic_summary(char* out, int n) {
    uint32_t want[4], at = 0;
    double q[4] = { 0, 0, 0, 0 }, worst = 0;
    int i, k = 0;
    if (logic_frames == 0) {
        snprintf(out, (size_t)n, "no frames timed (DEBUG_OPTIONS off?)");
        return;
    }
    want[0] = logic_frames / 2, want[1] = logic_frames * 9 / 10, want[2] = logic_frames * 99 / 100;
    want[3] = (uint32_t)((uint64_t)logic_frames * 999 / 1000);
    for (i = 0; i < LOGIC_BINS; i++) {
        at += logic_bins[i];
        while (k < 4 && at > want[k]) {
            q[k++] = (i + 1) * 0.1;
        }
        if (logic_bins[i]) {
            worst = (i + 1) * 0.1;
        }
    }
    snprintf(out, (size_t)n, "mean %.2f ms, half under %.1f, 90%% under %.1f, 99%% under %.1f, 99.9%% under %.1f, worst "
             "under %.1f%s (%u frames)", logic_sum / 1000.0 / logic_frames, q[0], q[1], q[2], q[3], worst,
             worst >= LOGIC_BINS * 0.1 ? " (or more)" : "", logic_frames);
}

static int us_cmp(const void* a, const void* b) {
    return (int)*(const uint16_t*)a - (int)*(const uint16_t*)b;
}

static void logic_report(void) {
    uint32_t sum = 0;
    int i, n = nlogic;
    if (n == 0) {
        return;
    }
    qsort(logic_us, (size_t)n, sizeof logic_us[0], us_cmp);
    for (i = 0; i < n; i++) {
        sum += logic_us[i];
    }
    host_log("prof: the game's logic a frame (a frame run again by a rollback, its drawing dropped): mean %.2f ms, "
             "half under %.2f, 90%% under %.2f, 99%% under %.2f, worst %.2f (%d frames)", sum / 1000.0 / n,
             logic_us[n / 2] / 1000.0, logic_us[n * 9 / 10] / 1000.0, logic_us[n * 99 / 100] / 1000.0,
             logic_us[n - 1] / 1000.0, n);
    nlogic = 0;
}

/* the perf line's: the last frames' zones, a frame each; game_ms and sound_ms its own figures (the game's frame
   with the sound in it, and the sound) */
void vita_prof_report(unsigned frames, double game_ms, double sound_ms) {
    static int was_on;
    double z[PZ_COUNT], known, rest;
    int i;
    if (!vita_prof_on) {
        if (was_on) {
            memset((void*)zone_us, 0, sizeof zone_us);
            was_on = 0;
        }
        return;
    }
    if (!was_on || frames == 0) {
        static int calibrated;
        if (!calibrated) {
            calibrate();
            calibrated = 1;
        }
        memset((void*)zone_us, 0, sizeof zone_us);  /* the first 2 s only partly timed: from the next */
        memset((void*)counts, 0, sizeof counts);
        nlogic = 0;
        was_on = 1;
        return;
    }
    logic_report();
    for (i = 0; i < PZ_COUNT; i++) {
        z[i] = __sync_fetch_and_and(&zone_us[i], 0) / 1000.0 / frames;
    }
    known = z[PZ_NL_OBJ] + z[PZ_NL_SPRITE] + z[PZ_NL_STRIP] + z[PZ_GD_READ] + z[PZ_GD_OPEN] + z[PZ_GAME_SETUP];
    rest = game_ms - sound_ms - known;
    host_log("prof: a frame's game %.2f ms = models %.2f, sprites %.2f, strips %.2f, disc %.2f, setup %.2f, the game's "
             "own code %.2f (of it its interrupts %.2f) + sound %.2f (driver %.2f, channels %.2f, mix %.2f)",
             game_ms, z[PZ_NL_OBJ], z[PZ_NL_SPRITE], z[PZ_NL_STRIP], z[PZ_GD_READ] + z[PZ_GD_OPEN], z[PZ_GAME_SETUP],
             rest > 0 ? rest : 0.0, z[PZ_GAME_IRQ], sound_ms, z[PZ_SND_ARM], z[PZ_SND_CHANNELS], z[PZ_SND_PREPARE]);
    {
        /* the models' groups (one in 8 timed and counted, nl_obj.c): where their time went, and their ways */
        double c[VC_COUNT], parts = z[PZ_NLG_CULL] + z[PZ_NLG_STATE] + z[PZ_NLG_FIND] + z[PZ_NLG_PUT] + z[PZ_NLG_HERE];
        for (i = 0; i < VC_COUNT; i++) {
            c[i] = (double)__sync_fetch_and_and(&counts[i], 0) / frames;
        }
        host_log("prof: models %.2f ms = sphere test %.2f, state %.2f, mesh find/check %.2f, to the GPU %.2f, on the CPU "
                 "%.2f (of it the lists' adds %.2f), the rest %.2f | groups a frame %.0f: %.0f culled, %.0f GPU, %.0f CPU (translucent %.0f, light %.0f, "
                 "no mesh %.0f, wide edge %.0f, near or off the guard band %.0f, flat (sprites, far planes) %.0f) | CPU %.0f triangles, %.0f vertices (%.0f from the cache)",
                 z[PZ_NL_OBJ], z[PZ_NLG_CULL], z[PZ_NLG_STATE], z[PZ_NLG_FIND], z[PZ_NLG_PUT], z[PZ_NLG_HERE],
                 z[PZ_NLG_LIST], z[PZ_NL_OBJ] - parts > 0 ? z[PZ_NL_OBJ] - parts : 0.0, c[VC_GROUPS], c[VC_CULLED], c[VC_GPU], c[VC_CPU],
                 c[VC_REJ_TRANS], c[VC_REJ_LIGHT], c[VC_REJ_MESH], c[VC_REJ_EDGE], c[VC_REJ_NEAR], c[VC_REJ_LEVEL], c[VC_CPU_TRIS], c[VC_CPU_VERTS],
                 c[VC_CPU_CACHED]);
    }
}
