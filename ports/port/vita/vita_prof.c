/*
 * vita_prof.c  The game's frame split for the log (prof.h's zones on the Vita): while the debug menu's PROFILE THE
 * GAME is on, each zone's microseconds are added up, and every 2 s (main_sdl.c's perf line) a line gives them a
 * frame: the library's models, sprites and strips, the sound's driver (the emulated ARM7), its channels and its
 * mix, the disc, the game's interrupts, and the rest of the game's own code.
 */

#include <stdint.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>

#include "naomi_host.h"
#include "prof.h"

volatile int vita_prof_on;
static volatile uint32_t zone_us[PZ_COUNT];

uint32_t vita_prof_now(void) {
    return sceKernelGetProcessTimeLow();
}

void vita_prof_add(int zone, uint32_t us) {
    if (zone >= 0 && zone < PZ_COUNT) {
        __sync_fetch_and_add(&zone_us[zone], us);   /* the disc's zones come from its reader too */
    }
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
        memset((void*)zone_us, 0, sizeof zone_us);  /* the first 2 s only partly timed: from the next */
        was_on = 1;
        return;
    }
    for (i = 0; i < PZ_COUNT; i++) {
        z[i] = __sync_fetch_and_and(&zone_us[i], 0) / 1000.0 / frames;
    }
    known = z[PZ_NL_OBJ] + z[PZ_NL_SPRITE] + z[PZ_NL_STRIP] + z[PZ_GD_READ] + z[PZ_GD_OPEN] + z[PZ_GAME_SETUP];
    rest = game_ms - sound_ms - known;
    host_log("prof: a frame's game %.2f ms = models %.2f, sprites %.2f, strips %.2f, disc %.2f, setup %.2f, the game's "
             "own code %.2f (of it its interrupts %.2f) + sound %.2f (driver %.2f, channels %.2f, mix %.2f)",
             game_ms, z[PZ_NL_OBJ], z[PZ_NL_SPRITE], z[PZ_NL_STRIP], z[PZ_GD_READ] + z[PZ_GD_OPEN], z[PZ_GAME_SETUP],
             rest > 0 ? rest : 0.0, z[PZ_GAME_IRQ], sound_ms, z[PZ_SND_ARM], z[PZ_SND_CHANNELS], z[PZ_SND_PREPARE]);
}
