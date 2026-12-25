/*
 * rd_vgl.c  The PS Vita's GPU back end: the frame's lists drawn by vitaGL, by rd_soft.c's rules
 *
 * Threads: the game fills one RD_FRAME while a render thread (core 1, the only one making GL calls) reads the
 * other. At the hand-over the frame's palette, fog and textures are frozen with it; the render thread gives the
 * frame back as soon as it has read it (its vertices built, its textures uploaded), before its GL calls and the
 * wait for the vertical blank, so the game's next frame and this one's drawing overlap.
 *
 * Depth: 1/w, bigger nearer, as the PowerVR2 compares it, but sprites the game puts one float step apart must
 * stay apart, so each frame's distinct 1/w values are sorted and a vertex's depth is half its value's rank and
 * half its place between the nearest and farthest (for the slope across a model's triangles). Values that are
 * equal stay equal, and the depth tests keep their meaning.
 *
 * Perspective: a vertex's clip w is its w (1/z), so the GPU interpolates u, v and the colours over w as the
 * PowerVR2 does, and a varying of w gives the fog each pixel's 1/w.
 *
 * Shading: four Cg programs (no texture, a texture, a palette's by the nearest texel, a palette's filtered by
 * hand), the TSP's modes, the offset colour, table fog and punch-through by uniforms. Palettes are read on the
 * GPU, so a palette's change costs 4 KB. The translucent list is sorted by triangle, far to near, in the order
 * sent where equal: rd_soft sorts by pixel, which a flat sprite's triangle matches.
 */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <vitaGL.h>
#include <vitashark.h>

#include "naomi_host.h"
#include "rd.h"
#include "rd_list.h"
#include "rd_vgl.h"
#include "../vita/vita_file.h"

const char* config_get(const char* key);    /* port/sdl/start.c */
extern int vita_debug;                      /* port/vita/vita_sys.c: DEBUG_OPTIONS */

#define SCREEN_W 960
#define SCREEN_H 544
#define MAX_SNAPS 2048
#define MAX_VERTS (3 * 49152)
#define MAX_BATCHES 8192
#define TEX_SLOTS 4096          /* a power of 2 */
#define TEX_IDLE 600            /* frames a texture goes undrawn before it is let go */
#define DATA_DIR "ux0:data/mvc_2/"

static uint64_t now_us(void) {
    return sceKernelGetProcessTimeWide();
}

/* ---- the frames handed over ---- */

typedef struct {
    RD_TEXTURE t;               /* the texture as it was when its frame was handed over */
    const RD_TEXTURE* orig;     /* its slot: the cache's key */
} SNAP;

typedef struct {
    RD_FRAME* f;
    uint32_t palette[1024];
    uint32_t palette_serial;
    RD_FOG fog;
    SNAP snaps[MAX_SNAPS];
    int nsnaps;
    unsigned frame_no;
    uint64_t handed;
    int shot;                   /* a picture of it wanted, rd_soft's of it already taken (MVC2_SHOT_SOFT) */
    int early;                  /* its depths and translucent list's steps begun on the cutting thread as it was handed
                                   over (job 5), while the frame before is drawn: prepare waits for them */
    uint64_t in_us;             /* when its buttons were read (rd_vgl_input_mark): the latency's start */
    int delayed;                /* its buttons read after the frame delay (rd_vgl_wait_frame) */
    char hud[64];               /* the netcode's frames between the hyper gauges (net_session.c), "" for none */
    char names[2][32];          /* a session's players under the life gauges, "" for none */
    int names_y;                /* their row in the game's 480: 116, or 180 above REMATCH's boxes */
    RD_GAME_ITEM items[RD_GAME_ITEMS];  /* the port's words and pictures on the game's screen (rd_vgl_game_item) */
    int nitems;
} VFRAME;

const char* vita_net_hud_text(void) __attribute__((weak));     /* net_session.c */
void mg_hud_text(const char* s, float x, float cy, float scale, float width);    /* config_menu.c: outside menus */
void mg_hud_text_side(const char* s, float x, float cy, float scale, float width, int align);
int vita_net_hud_names(char* p1, char* p2, int n) __attribute__((weak));       /* net_session.c */
int vita_net_names_low(void) __attribute__((weak));     /* net_session.c: REMATCH's question up, the names over its boxes */
void mg_game_item(const RD_GAME_ITEM* it, float x, float y, float h);   /* config_menu.c */
void mg_game_service(void);                                              /* config_menu.c */
void mg_game_flush(void);                                                /* config_menu.c */

/* the port's words and pictures on the game's screen this frame (OPTION's VITA CONFIG., BUTTON CONFIG's glyphs and
   lines: option_glue.c, keycfg_glue.c): the game's thread's, handed over with its frame, drawn with it under the
   CRT filter */
static RD_GAME_ITEM items_next[RD_GAME_ITEMS];
static int nitems_next;

void rd_vgl_game_item(int kind, int arg, const char* s, float gx, float gy, float height, float alpha) {
    RD_GAME_ITEM* it;
    if (nitems_next >= RD_GAME_ITEMS || alpha <= 0.0f) {
        return;
    }
    it = &items_next[nitems_next++];
    snprintf(it->s, sizeof it->s, "%s", s != NULL ? s : "");
    it->kind = (short)kind, it->arg = (short)arg;
    it->x = gx, it->y = gy, it->h = height, it->a = alpha > 1.0f ? 1.0f : alpha;
}

void rd_vgl_game_label(const char* s, float gx, float gy, float height, float alpha) {
    rd_vgl_game_item(RD_GI_LABEL, 0, s, gx, gy, height, alpha);
}

static VFRAME* vf[2];
static int fill;                /* the game's: vf[fill] is rd_frame */
static SceUID sem_ready, sem_free, sem_started;
/* a system dialog up (vita_trophy.c's trophy setup): each swap updates it too, else not (it costs) */
static volatile int dialog_on;
static volatile int requests;
static volatile int started_ok;
static unsigned presented;

/* ---- the render thread's own copy of what it draws ---- */

typedef struct {
    float x, y, z, w;           /* clip */
    float u, v;
    uint8_t base[4];            /* r g b a */
    uint8_t offs[4];
    float clamp[4];             /* u, v kept within: a sprite's own texels (half a texel in), else unbounded */
    float fw;                   /* w (1 over the game's 1/w) for the fog: a level triangle is drawn with w 1 */
} VTX;

typedef struct {
    RD_STATE s;
    int list, first, count;
    uint8_t clamp, offs;        /* some vertex has a sprite's UV bounds; some an offset colour: the programs that do them */
    uint16_t tl;                /* not 0: a model the GPU turns and lights, tl_draws[tl - 1] (no vertices of its own) */
    struct TEX* tex;
} BATCH;

typedef struct TEX {
    const RD_TEXTURE* key;
    uint32_t serial;
    GLuint id;
    int w, h, format, levels;
    uint32_t used;
    GLint wrap_s, wrap_t, filter;
    int hwpal;                  /* a palette's texture made P8 for the GPU's own lookup (MVC2_HWPAL) */
    GLuint ring[6];             /* the GL textures it takes turns in (id is ring[ring_at]), see tex_upload */
    uint32_t ring_used[6];      /* render_no each was last drawn with */
    uint8_t ring_at, ring_n;
    uint32_t up_no;             /* render_no of its last upload */
    uint32_t late_no;           /* render_no it was last left a frame late (tex_get) */
} TEX;

static VTX* verts;
static int nverts;
static BATCH* batches;
static int nbatches;

/* where add_tri_raw puts a triangle: the frame's own arrays, or the cutting thread's for the translucent list's
   second half (appended to the frame's after); a batch's texture is looked up later, on the render thread (GL) */
typedef struct {
    VTX* v;
    int* nv;
    BATCH* b;
    int* nb;
    int vmax, bmax;
    int last_w, last_h;         /* sprite_fit's half texel, by the texture's size */
    float iw, ih;
    int first_b;                /* a batch from here on may be added to; one before it is another chunk's */
    int st_batch, st_state;     /* the batch (its number + 1; 0: none) last found to be of the frame's state st_state */
} VBUF;
static VBUF vb_main;
static uint32_t palette[1024], palette_serial = ~0u, palette_uploaded = ~1u;
static RD_FOG fog;
static int fog_on;
static VTX background[4];
static TEX texes[TEX_SLOTS];
static uint32_t render_no;
static uint16_t* conv;          /* a texture's texels in the GPU's order */

/* depth: each vertex's, from its 1/w's place among the frame's (positive floats sort as their bits). A vertex's
   id is its list's base, then its triangle's * 3 + its corner; the background's three come last */
static float* vdepth;
static int nz, zroom, vbase[RD_LISTS + 1];

/* ---- the statistics, over PERF_US ---- */

/* the threads whose CPU time the log and the overlay show */
#define WATCHED 16
#define OV_THREADS 6     /* the overlay shows the first ones */
static struct {
    char name[8];
    SceUID id;
    uint64_t last_clocks, log_clocks;
    unsigned pct, cpu;
} watched[WATCHED];
static uint64_t watch_log_at;
static int nwatched;

#define PERF_US 2000000
typedef struct {
    uint64_t start;
    unsigned frames, missed, worst_us;
    uint64_t wait_us;           /* the game, waiting for the render thread to give a frame back */
    uint64_t prep_us, tex_us, gl_us, swap_us, frame_us;
    unsigned tris, batches, uploads, upload_kb, binds;
    uint64_t slow_total, slow[6];
    uint64_t part_us[4], part_worst[4];     /* prepare's: depth table, opaque and punch, translucent cut and sort, add */
    unsigned tl_groups, tl_tris;    /* the models the GPU turned and lit */
    unsigned last_vcount;
    uint64_t last_swap;
} PERF;
static PERF perf;
/* the GPU's models' meshes (see rd_gpu_mesh_make), for the log */
static uint32_t mesh_pool_size = 4u << 20;
static unsigned mesh_count, mesh_full;
int rd_vgl_gpu_tl_ok;               /* the pool and the shader made: rd_gpu_tl may be turned on (the debug menu) */
int rd_vgl_tl_mode = 1;             /* see add_group_expanded */
static unsigned tl_lost;            /* groups the frames sent that were not drawn (no mesh, no room): logged */
static unsigned tl_races, tl_race_frame;   /* frames whose depth_scale the next frame's had changed by their draws */
static volatile uint64_t game_wait_us;
static uint64_t report_us;
/* the slowest single GL step of the window over 20 ms, and what it was */
static uint64_t spike_us;
static const char* spike_what;
static unsigned stall_dumps;

static void gl_step(const char* what, uint64_t t0) {
    uint64_t d = now_us() - t0;
    if (d > 20000 && d > spike_us) {
        spike_us = d;
        spike_what = what;
    }
    /* a GPU stall past the first frames, in the log (its dump and picture, taken here before, held the render
       thread up seconds more on the card: gone) */
    if (d > 200000 && render_no > 600 && stall_dumps < 16) {
        stall_dumps++;
        host_log("vgl: %s stalled %.1f ms at frame %u", what, d / 1000.0, render_no);
    }
}      /* the slowest perf_report of the window (its log lines, the threads' CPU) */
/* MVC2_TRACE=N: the first N frames' times one by one (us), to trace.csv once all are in. The game's side (its
   own work and the sound's) comes by rd_vgl_trace_game; attract mode is deterministic by frame, so runs compare */
typedef struct {
    uint32_t wait, prep, gl, extras, swap, missed, uploads, up_kb, tris, game, sound, game_wait, pieces;
} TRACE_ROW;
static TRACE_ROW* trace;
static unsigned trace_n, trace_at;    /* MVC2_TRACE_AT: the last frame traced (the trace the trace_n before it) */
static volatile int trace_ready;
#define TRACE_SLOT(frame) (((frame) - 1) % trace_n)
#define TRACE_ON(frame) ((frame) >= 1 && (frame) <= trace_at && (frame) + trace_n > trace_at)

/* the game's logic a frame (its own work and the sound's, not the hand-over): a running mean and mean deviation, as a
   round-trip time is estimated, and a decaying maximum for the log */
static volatile float logic_avg_us = 4000.0f, logic_dev_us = 1000.0f, logic_max_us, busy_max_us;
void rd_vgl_trace_game(unsigned frame, unsigned game_us, unsigned sound_us) {
    float g = (float)game_us, d;
    if (g < 200000.0f) {        /* a load is no frame's logic */
        d = g - logic_avg_us;
        logic_avg_us += d / 16.0f;
        logic_dev_us += ((d < 0 ? -d : d) - logic_dev_us) / 16.0f;
    }
    logic_max_us = g > logic_max_us ? g : logic_max_us * 0.98f;
    if (trace != NULL && TRACE_ON(frame)) {
        trace[TRACE_SLOT(frame)].game = game_us;
        trace[TRACE_SLOT(frame)].sound = sound_us;
    }
}

/*
 * Late input, as RetroArch's automatic frame delay: the buttons are read as late as the frame can still be ready
 * when the render thread takes it. A frame handed over is taken at the first vertical blank after it (the render
 * thread's swap returns there: the display holds it, double buffered, until then), so the next frame is wanted one
 * period after that blank. The main loop sleeps until that moment less the logic's estimate (mean + 2.5 deviations)
 * and a margin, then reads the buttons and runs. Nothing waits on the render thread earlier than before (the wait
 * stays in rd_vgl_present), so the render thread is never held back while the estimate holds; when it does wait for
 * a delayed frame (over 1 ms), the margin grows by 1 ms (to 8 at most) and comes back down by 0.6 ms a second, as
 * RetroArch's automatic frame delay steps down after a frame's time ran over. MVC2_LATE_INPUT=0: no delay;
 * MVC2_LATE_MARGIN=ms: the base margin (1.5).
 *
 * Latency measured: each frame's read time goes with it to its swap, from the swap to vitaGL's display callback (in
 * the display queue's order) and from there to the vertical blank it is shown at (a thread stamping each blank):
 * buttons read -> the blank its picture becomes the front buffer at, in the 2 s report.
 *
 * MVC2_SWAPCHAIN=3: triple buffering (RetroArch's video_max_swapchain_images); double buffering otherwise (the console
 * logs of 2026-12-24: 16 ms less from the buttons to the screen in fights, no more vblanks missed than with 3).
 */
#define VBLANK_US 16683.0       /* 59.94 Hz */
static float late_base_us = 1500.0f;        /* MVC2_LATE_MARGIN (ms) in its place */
static volatile float late_margin_us = 1500.0f;
static int late_mode = -1;
static uint64_t target_us;                  /* when the frame being made is wanted (0: not known) */
static volatile uint64_t last_vblank_us;    /* the blank thread's last stamp */
static int delayed_now;                     /* this frame's buttons read after a delay */
static uint64_t in_mark_us;                 /* this frame's buttons read */
static unsigned late_frames, early_frames, late_bumps;
static uint64_t in_age_us, delay_sum_us;    /* buttons read -> frame handed over, the delays: summed */
#ifndef MVC2_SWAPCHAIN_DEFAULT
#define MVC2_SWAPCHAIN_DEFAULT 2     /* double buffering (MVC2_SWAPCHAIN=3: triple) */
#endif
static int swapchain = 2;
#define LAT_RING 16
static volatile uint64_t swap_in[LAT_RING];         /* the render thread's swaps, in order, for the display callback */
static volatile unsigned swap_w, swap_r;
static volatile uint64_t shown_in[LAT_RING];        /* the callback's frames and the blank each is shown at */
static volatile unsigned shown_vc[LAT_RING], shown_w, shown_r;
static volatile uint64_t lat_sum, lat_n, lat_min = ~0ull, lat_max, lat_total_n, lat_total_sum;

static void late_setup(void) {
    if (late_mode < 0) {
        const char* e = getenv("MVC2_LATE_INPUT");
        late_mode = e == NULL || atoi(e) != 0;
        e = getenv("MVC2_LATE_MARGIN");
        if (e != NULL && atof(e) >= 0) {
            late_base_us = late_margin_us = (float)(atof(e) * 1000.0);
        }
        host_log("vgl: late input %s (the buttons read as late as the frame is still ready for its blank: the "
                 "logic's mean + 2.5 deviations and a margin of %.1f ms before it)",
                 late_mode ? "on" : "off (MVC2_LATE_INPUT=0)", late_base_us / 1000.0f);
    }
}

/* the main loop, before it reads the buttons: the frame delay */
void rd_vgl_wait_frame(void) {
    uint64_t now, at;
    float est;
    late_setup();
    delayed_now = 0;
    if (!late_mode || !started_ok || target_us == 0) {
        return;
    }
    if (late_margin_us > late_base_us) {
        late_margin_us -= 10.0f;
    }
    est = logic_avg_us + 2.5f * logic_dev_us + late_margin_us;
    now = now_us();
    at = target_us - (uint64_t)est;
    if (est >= VBLANK_US || at <= now + 200 || at - now > (uint64_t)VBLANK_US) {
        return;         /* no time to spare (or the target is stale) */
    }
    sceKernelDelayThread((SceUInt)(at - now));
    delay_sum_us += now_us() - now;
    delayed_now = 1;
}

/* the main loop, right after it read the buttons */
void rd_vgl_input_mark(void) {
    in_mark_us = now_us();
}

/* a swap, its frame's read time queued for the display callback (0: no buttons in it) */
static void swap_now(uint64_t in_us) {
    swap_in[swap_w % LAT_RING] = in_us;
    __sync_synchronize();
    swap_w++;
    vglSwapBuffers(dialog_on ? GL_TRUE : GL_FALSE);
}

/* vitaGL's display queue, each frame as it is set to be shown at the next blank */
static void on_display(void* fb) {
    uint64_t in;
    (void)fb;
    if (swap_r == swap_w) {
        return;
    }
    in = swap_in[swap_r % LAT_RING];
    __sync_synchronize();
    swap_r++;
    if (in == 0 || shown_w - shown_r >= LAT_RING) {
        return;
    }
    shown_in[shown_w % LAT_RING] = in;
    shown_vc[shown_w % LAT_RING] = sceDisplayGetVcount() + 1;
    __sync_synchronize();
    shown_w++;
}

/* each vertical blank stamped: the frames shown at it measured */
static int vblank_main(SceSize args, void* argp) {
    (void)args, (void)argp;
    for (;;) {
        uint64_t t;
        unsigned vc;
        sceDisplayWaitVblankStart();
        t = now_us();
        last_vblank_us = t;
        vc = sceDisplayGetVcount();
        while (shown_r != shown_w && (int)((vc - shown_vc[shown_r % LAT_RING]) << 16) >= 0) {
            uint64_t d = t - shown_in[shown_r % LAT_RING];
            __sync_synchronize();
            shown_r++;
            if (d > 500000) {
                continue;       /* a load or a pause in between */
            }
            lat_sum += d, lat_n++;
            lat_total_sum += d, lat_total_n++;
            lat_min = d < lat_min ? d : lat_min;
            lat_max = d > lat_max ? d : lat_max;
        }
    }
    return 0;
}

static unsigned guard_cuts, cut_count, order_moves, order_checks, order_planes, order_adds;
static unsigned add_mine, add_all;      /* the translucent list's chunks: the render thread's, all */
static uint64_t add_wait_us;
static uint64_t order_us, order_init_us, tl_us[5], cut_stats[3], cut_us[3];   /* cut_us: index (sort, grid), the deep ones cut, the rest put */   /* deep, shallow, the cuts' candidates looked at */

static void perf_report(int now) {
    uint64_t t = now_us();
    double s;
    unsigned n = perf.frames ? perf.frames : 1;
    if (perf.start == 0) {
        perf.start = t;
        return;
    }
    if (!now && t - perf.start < PERF_US) {
        return;
    }
    s = (t - perf.start) / 1e6;
    host_log("vgl: %.1f fps, %u vblanks missed, worst %.1f ms | game waited %.2f ms | render: prep %.2f tex %.2f "
             "(%u up, %u KB) gl %.2f swap %.2f | %u tris %u batches %u binds a frame, %u guard-cut %u depth-cut %u reordered (%u weighed, %u planes, %u adding, %.2f ms, setup %.2f)",
             perf.frames / s, perf.missed, perf.worst_us / 1000.0, game_wait_us / 1000.0 / n, perf.prep_us / 1000.0 / n,
             perf.tex_us / 1000.0 / n, perf.uploads, perf.upload_kb, perf.gl_us / 1000.0 / n, perf.swap_us / 1000.0 / n,
             perf.tris / n, perf.batches / n, perf.binds / n, guard_cuts / n, cut_count / n, order_moves / n,
             order_checks / n, order_planes / n, order_adds / n, order_us / 1000.0 / n, order_init_us / 1000.0 / n);
    {
        unsigned f = late_frames + early_frames ? late_frames + early_frames : 1;
        uint64_t ln = lat_n ? lat_n : 1;
        host_log("vgl: input: delayed %u%% of frames, %.2f ms a frame (logic %.1f +- %.1f, max %.1f; prepare/GL max %.1f; "
                 "margin %.1f ms, %u bumps) | buttons read -> handed over %.2f ms | buttons read -> shown (its blank) "
                 "%.1f ms avg, %.1f min, %.1f max = %.2f frames; %.1f avg since the start | %d buffers, %u vblanks missed",
                 late_frames * 100 / f, delay_sum_us / 1000.0 / f, logic_avg_us / 1000.0f, logic_dev_us / 1000.0f,
                 logic_max_us / 1000.0f, busy_max_us / 1000.0f, late_margin_us / 1000.0f, late_bumps,
                 in_age_us / 1000.0 / f, lat_sum / 1000.0 / ln, lat_n ? lat_min / 1000.0 : 0.0, lat_max / 1000.0,
                 lat_sum / VBLANK_US / ln, lat_total_n ? lat_total_sum / 1000.0 / lat_total_n : 0.0, swapchain,
                 perf.missed);
        late_frames = early_frames = late_bumps = 0, in_age_us = delay_sum_us = 0;
        lat_sum = lat_n = lat_max = 0, lat_min = ~0ull;
    }
    guard_cuts = cut_count = order_moves = order_checks = order_planes = order_adds = 0;
    order_us = order_init_us = 0;
    host_log("vgl: translucent list's steps a frame: info %.2f, bounds and cuts %.2f, sort %.2f, order %.2f ms (%u tris; "
             "%u deep, %u shallow, %u candidates; index %.2f, pieces %.2f, waiting for the cutting thread %.2f ms; %u of %u chunks added by the render thread, waited %.2f ms)", tl_us[0] / 1000.0 / n, tl_us[1] / 1000.0 / n, tl_us[2] / 1000.0 / n,
             tl_us[3] / 1000.0 / n, (unsigned)(tl_us[4] / n), (unsigned)(cut_stats[0] / n), (unsigned)(cut_stats[1] / n),
             (unsigned)(cut_stats[2] / n), cut_us[0] / 1000.0 / n, cut_us[1] / 1000.0 / n, cut_us[2] / 1000.0 / n, add_mine / n, add_all / n,
             add_wait_us / 1000.0 / n);
    add_mine = add_all = 0, add_wait_us = 0;
    memset(tl_us, 0, sizeof tl_us);
    memset(cut_us, 0, sizeof cut_us);
    memset(cut_stats, 0, sizeof cut_stats);
    if (rd_vgl_gpu_tl_ok) {
        host_log("vgl: models on the GPU: %.1f groups, %u tris a frame%s; %u meshes in %u KB of %u KB, %u not made for "
                 "want of room; %u groups not drawn; %u frames' depth scale changed under their draws", (double)perf.tl_groups / n, perf.tl_tris / n,
                 !rd_gpu_tl ? " (off)" : rd_vgl_tl_mode == 2 ? " (expanded here)" : "", mesh_count,
                 (unsigned)((mesh_pool_size - rd_gpu_mesh_room()) >> 10), (unsigned)(mesh_pool_size >> 10), mesh_full,
                 tl_lost, tl_races);
        tl_lost = 0;
        tl_races = 0;
    }
    host_log("vgl: prepare's parts a frame (worst): depth %.2f (%.1f), opaque %.2f (%.1f), translucent cuts %.2f (%.1f), "
             "translucent add %.2f (%.1f)", perf.part_us[0] / 1000.0 / n, perf.part_worst[0] / 1000.0,
             perf.part_us[1] / 1000.0 / n, perf.part_worst[1] / 1000.0, perf.part_us[2] / 1000.0 / n,
             perf.part_worst[2] / 1000.0, perf.part_us[3] / 1000.0 / n, perf.part_worst[3] / 1000.0);
    host_log("vgl: slowest loop %.1f ms: waited for the game %.1f, read %.1f, GL %.1f, extras %.1f, swap %.1f, the rest "
             "%.1f; the last report %.2f ms", perf.slow_total / 1000.0, perf.slow[0] / 1000.0, perf.slow[1] / 1000.0,
             perf.slow[2] / 1000.0, perf.slow[3] / 1000.0, perf.slow[4] / 1000.0, perf.slow[5] / 1000.0,
             report_us / 1000.0);
    report_us = 0;
    if (spike_us != 0) {
        host_log("vgl: a GL step took %.1f ms: %s", spike_us / 1000.0, spike_what);
        spike_us = 0;
    }
    game_wait_us = 0;
    memset(&perf, 0, offsetof(PERF, last_vcount));
    perf.start = t;
}

/* ---- GL state, set only when it changes ---- */

static struct {
    int prog, blend, src, dst, depth_func, depth_mask;
    GLuint tex;
} cur;

/* ---- the threads' CPU time, and the overlay ---- */

static uint64_t watch_at;

void rd_vgl_watch_thread(const char* name, int id) {
    if (nwatched < WATCHED) {
        snprintf(watched[nwatched].name, sizeof watched[nwatched].name, "%s", name);
        watched[nwatched].id = id;
        nwatched++;
    }
}

/* each watched thread's share of the time since the last call, and the core it last ran on */
static void watch_threads(void) {
    uint64_t t = now_us(), span = t - watch_at;
    int i;
    for (i = 0; i < nwatched; i++) {
        SceKernelThreadInfo info;
        uint64_t clocks;
        memset(&info, 0, sizeof info);
        info.size = sizeof info;
        if (sceKernelGetThreadInfo(watched[i].id, &info) < 0) {
            continue;
        }
        memcpy(&clocks, &info.runClocks, sizeof clocks);
        if (watch_at != 0 && span > 0) {
            watched[i].pct = (unsigned)((clocks - watched[i].last_clocks) * 100 / span);
        }
        watched[i].cpu = (unsigned)info.lastExecutedCpuId;
        watched[i].last_clocks = clocks;
    }
    watch_at = t;
}

/* the game's side, from the front end's perf line */
static volatile float game_ms, sound_ms, game_worst_ms;

/* the threads' CPU shares since the last call, into the log: on the file thread, as sceKernelGetThreadInfo on a
   thread of another core can take long (it held the renderer's report up to 140 ms) */
static void log_threads(void) {
    uint64_t t = now_us();
    {
        char line[160];
        int k, at = 0;
        uint64_t span = t - watch_log_at;
        for (k = 0; k < nwatched && at < (int)sizeof line - 32; k++) {
            SceKernelThreadInfo info;
            uint64_t clocks;
            memset(&info, 0, sizeof info);
            info.size = sizeof info;
            if (sceKernelGetThreadInfo(watched[k].id, &info) < 0) {
                continue;
            }
            memcpy(&clocks, &info.runClocks, sizeof clocks);
            at += snprintf(line + at, sizeof line - at, " %s %u%% (core %d)", watched[k].name,
                           watch_log_at && span ? (unsigned)((clocks - watched[k].log_clocks) * 100 / span) : 0,
                           info.lastExecutedCpuId);
            watched[k].log_clocks = clocks;
        }
        watch_log_at = t;
        host_log("vgl: threads' CPU:%s", line);
        {
            struct mallinfo mi = mallinfo();
            SceKernelFreeMemorySizeInfo fm;
            fm.size = sizeof fm;
            sceKernelGetFreeMemorySize(&fm);
            host_log("vgl: heap %u KB in use of %u KB taken (%u KB free in it, %u KB in blocks of their own); system "
                     "free: user %d KB, CDRAM %d KB; vitaGL free: RAM %u KB, VRAM %u KB", (unsigned)mi.uordblks >> 10,
                     (unsigned)mi.arena >> 10, (unsigned)mi.fordblks >> 10, (unsigned)mi.hblkhd >> 10, fm.size_user >> 10,
                     fm.size_cdram >> 10, (unsigned)(vglMemFree(VGL_MEM_RAM) >> 10), (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
        }
    }
}

void rd_vgl_game_stats(float game, float sound, float worst) {
    game_ms = game, sound_ms = sound, game_worst_ms = worst;
}

/* MVC2_OVERLAY=1 or SELECT + UP: the figures in the left pillar, 116 by 220 */
#define OV_W 116
#define OV_H 232
static int overlay_on;
static GLuint overlay_tex;
static uint32_t overlay_px[OV_W * OV_H];
static struct {
    unsigned frames, missed, worst_us;
    uint64_t start, prep, gl, swap;
} ov;

void menu_text(uint32_t* buf, int w, int h, int x, int y, const char* s, uint32_t color, int scale);
#include "vita_debug_menu.h"

static void overlay_update(void) {
    char line[32];
    int i, y = 3;
    uint64_t t = now_us();
    double s = (t - ov.start) / 1e6;
    unsigned n = ov.frames ? ov.frames : 1;
#define OV_LINE(colour, ...) do { snprintf(line, sizeof line, __VA_ARGS__); menu_text(overlay_px, OV_W, OV_H, 3, y, line, colour, 1); y += 10; } while (0)
    for (i = 0; i < OV_W * OV_H; i++) {
        overlay_px[i] = 0xB0000000u;
    }
    OV_LINE(ov.missed ? 0xFF4040FFu : 0xFF40FF40u, "FPS %.1f", ov.frames / s);
    OV_LINE(ov.missed ? 0xFF4040FFu : 0xFFFFFFFFu, "MISSED %u", ov.missed);
    OV_LINE(0xFFFFFFFFu, "WORST %.1f", ov.worst_us / 1000.0);
    y += 4;
    OV_LINE(0xFF80FFFFu, "GAME %.1f", game_ms);
    OV_LINE(0xFF80FFFFu, " PEAK %.1f", game_worst_ms);
    OV_LINE(0xFF80FFFFu, "SOUND %.1f", sound_ms);
    y += 4;
    OV_LINE(0xFFFFC080u, "PREP %.2f", ov.prep / 1000.0 / n);
    OV_LINE(0xFFFFC080u, "GL %.2f", ov.gl / 1000.0 / n);
    OV_LINE(0xFFFFC080u, "SWAP %.2f", ov.swap / 1000.0 / n);
    OV_LINE(0xFFFFC080u, "TRIS %d", nverts / 3);
    OV_LINE(0xFFFFC080u, "BATCH %d", nbatches);
    y += 4;
    OV_LINE(0xFFFFFFFFu, "CPU%%  CORE");
    for (i = 0; i < nwatched && i < OV_THREADS; i++) {
        OV_LINE(watched[i].pct > 80 ? 0xFF4040FFu : 0xFFFFFFFFu, "%-5.5s%3u %u", watched[i].name, watched[i].pct,
                watched[i].cpu);
    }
#undef OV_LINE
    glActiveTexture(GL_TEXTURE0);
    /* two textures in turn, the other's last draw 30 frames back: one written in place while the GPU may still read
       it waits for the GPU (the debug menu's panel lost the render thread its overlap that way) */
    {
        static GLuint ring[2];
        static int at, made[2];
        if (ring[0] == 0) {
            glGenTextures(2, ring);
            for (i = 0; i < 2; i++) {
                glBindTexture(GL_TEXTURE_2D, ring[i]);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            }
        } else {
            at ^= 1;
        }
        glBindTexture(GL_TEXTURE_2D, ring[at]);
        if (!made[at]) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, OV_W, OV_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, overlay_px);
            made[at] = 1;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, OV_W, OV_H, GL_RGBA, GL_UNSIGNED_BYTE, overlay_px);
        }
        overlay_tex = ring[at];
    }
    cur.tex = overlay_tex;
    memset(&ov, 0, sizeof ov);
    ov.start = t;
}

/* the debug menu's (vita_debug_menu.c) switch over the overlay */
void rd_vgl_overlay_toggle(void) {
    overlay_on = !overlay_on;
}

int rd_vgl_overlay_shown(void) {
    return overlay_on;
}

/* the debug menu's panel: its lines drawn into a texture, shown in the middle at 1.5 times. Drawn again only when its
   text changed, and then into the other of two textures, at most once in DM_GAP frames: a texture the GPU may still be
   reading (vitaGL keeps up to 4 frames in flight) is never written. Written every frame into one texture, each write
   waited for the GPU to finish the frame before: the render thread lost its overlap (GL 3 to 8.5 ms, 46 to 50 fps
   on stage 4 while the menu was open) */
#define DM_W 304
#define DM_H 208
#define DM_GAP 6
static GLuint dmenu_ring[2], dmenu_tex;
static int dmenu_at;
static unsigned dmenu_wrote;    /* render_no of the last write */
static uint32_t dmenu_px[DM_W * DM_H];

static int dmenu_update(void) {
    static char last[18][DBG_LINE_MAX];
    static int last_n = -1, last_pick = -1;
    char lines[18][DBG_LINE_MAX];
    int n, pick, i, k;
    dbg_menu_text(lines, 18, &n, &pick);
    glActiveTexture(GL_TEXTURE0);
    if (dmenu_tex != 0 && (( n == last_n && pick == last_pick && memcmp(lines, last, sizeof lines) == 0) ||
                           render_no - dmenu_wrote < DM_GAP)) {
        cur.tex = 0;            /* bound by the caller */
        return 1;               /* the same text (or one written too lately): the texture as it is */
    }
    memcpy(last, lines, sizeof lines);
    last_n = n, last_pick = pick;
    for (i = 0; i < DM_W * DM_H; i++) {
        dmenu_px[i] = 0xD0200000u;
    }
    for (k = 0; k < n; k++) {
        int y = 4 + k * 11 + (k >= 3 ? 4 : 0);
        uint32_t col = k == 0 ? 0xFF40FFFFu : k < 3 ? 0xFFC0C0C0u : k == pick ? 0xFF40FF40u : 0xFFFFFFFFu;
        if (k == pick) {
            for (i = (y - 1) * DM_W; i < (y + 9) * DM_W && i < DM_W * DM_H; i++) {
                dmenu_px[i] = 0xF0503000u;
            }
        }
        menu_text(dmenu_px, DM_W, DM_H, 6, y, lines[k], col, 1);
    }
    if (dmenu_ring[0] == 0) {
        glGenTextures(2, dmenu_ring);
        for (k = 0; k < 2; k++) {
            glBindTexture(GL_TEXTURE_2D, dmenu_ring[k]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, DM_W, DM_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, dmenu_px);
        }
        dmenu_at = 0;
    } else {
        dmenu_at ^= 1;          /* the one not drawn with for DM_GAP frames */
        glBindTexture(GL_TEXTURE_2D, dmenu_ring[dmenu_at]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, DM_W, DM_H, GL_RGBA, GL_UNSIGNED_BYTE, dmenu_px);
    }
    dmenu_tex = dmenu_ring[dmenu_at];
    dmenu_wrote = render_no;
    cur.tex = dmenu_tex;
    return 1;
}

/* ---- textures ---- */

static TEX* tex_find(const RD_TEXTURE* key) {
    uint32_t h = (uint32_t)(uintptr_t)key * 2654435761u >> 20, i;
    TEX* free_slot = NULL;
    for (i = 0; i < TEX_SLOTS; i++) {
        TEX* t = &texes[(h + i) & (TEX_SLOTS - 1)];
        if (t->key == key) {
            return t;
        }
        if (t->key == NULL) {
            return free_slot != NULL ? free_slot : t;
        }
        if (t->key == (const RD_TEXTURE*)1 && free_slot == NULL) {
            free_slot = t;      /* a let-go one's slot, kept so later keys are still found */
        }
    }
    return free_slot;
}

static int is_pal(int format) {
    return format == RD_PAL4 || format == RD_PAL8;
}

/* a level's texels in the GPU's order: ARGB1555 to RGBA5551, ARGB4444 to RGBA4444, RGB565 as it is, palette
   indices as bytes */
static const void* convert(int format, const void* src, int n) {
    const uint16_t* s = src;
    int i;
    switch (format) {
    case RD_ARGB1555:
        i = 0;
#ifdef __ARM_NEON
        /* NEON: eight texels a step, each rotated left by one (a shift left, the top bit inserted at the bottom) */
        for (; i + 8 <= n; i += 8) {
            uint16x8_t v = vld1q_u16(s + i);
            vst1q_u16(conv + i, vsriq_n_u16(vshlq_n_u16(v, 1), v, 15));
        }
#endif
        for (; i < n; i++) {
            conv[i] = (uint16_t)(s[i] << 1 | s[i] >> 15);
        }
        return conv;
    case RD_ARGB4444:
        i = 0;
#ifdef __ARM_NEON
        for (; i + 8 <= n; i += 8) {
            uint16x8_t v = vld1q_u16(s + i);
            vst1q_u16(conv + i, vsriq_n_u16(vshlq_n_u16(v, 4), v, 12));
        }
#endif
        for (; i < n; i++) {
            conv[i] = (uint16_t)(s[i] << 4 | s[i] >> 12);
        }
        return conv;
    default:
        return src;
    }
}

/*
 * MVC2_HWPAL=1: a palette's texture looked up by the GPU itself: its indices uploaded as L8 (a copy), its
 * descriptor then made P8, and before each draw pointed at its bank in the frame's palette (ABGR words in
 * GPU-mapped memory, a ring of PAL_RING copies so a copy the GPU may still read is not written). The texture
 * unit then filters the looked-up colours: one read where the shader did eight (the filtered program's four
 * indices and four colours).
 */
#define PAL_RING 8
static int hwpal = -1;
static uint32_t* pal_ring;      /* PAL_RING times 1024 words, 64-byte aligned */
static int pal_slot;

static void hwpal_upload(void) {
    int i;
    uint32_t* d;
    if (pal_ring == NULL) {
        uint8_t* m = vglAlloc(PAL_RING * 4096 + 64, VGL_MEM_RAM);
        if (m == NULL) {
            host_log("vgl: no GPU memory for the palettes: MVC2_HWPAL off");
            hwpal = 0;
            return;
        }
        pal_ring = (uint32_t*)(((uintptr_t)m + 63) & ~(uintptr_t)63);
    }
    pal_slot = (pal_slot + 1) % PAL_RING;
    d = pal_ring + pal_slot * 1024;
    for (i = 0; i < 1024; i++) {
        uint32_t c = palette[i];    /* ARGB to ABGR */
        d[i] = (c & 0xFF00FF00u) | (c >> 16 & 0xFFu) | (c & 0xFFu) << 16;
    }
}

/*
 * The uploads' time in a frame: a burst of sprite tiles changed at once (Abyss's last fall, thousands of tiles that
 * frame) held one frame up 15 ms. Past TEX_FRAME_US of uploads in a frame, a texture already on the GPU whose source
 * changed at the same size and format keeps its last texels for that frame and is sent the next (a tile a frame
 * late, in such a burst only); one never sent is always sent. MVC2_TEX_FRAME_US: the budget, 0 none.
 */
static uint64_t frame_up_us;
static unsigned frame_up_no;
static unsigned tex_frame_us = 1;

static void tex_upload(TEX* e, const RD_TEXTURE* t) {
    GLenum fmt = GL_RGBA, type = GL_UNSIGNED_SHORT_5_5_5_1;
    int k, bytes = 0;
    uint64_t t0 = now_us();
    switch (t->format) {
    case RD_RGB565: fmt = GL_RGB, type = GL_UNSIGNED_SHORT_5_6_5; break;
    case RD_ARGB4444: fmt = GL_RGBA, type = GL_UNSIGNED_SHORT_4_4_4_4; break;
    case RD_PAL4:
    case RD_PAL8: fmt = GL_LUMINANCE, type = GL_UNSIGNED_BYTE; break;
    default: break;
    }
    /*
     * A sprite's tile changes its texels nearly every frame. glTexImage2D on a texture the GPU may still read made
     * vitaGL take new memory and free the old a few frames on, some 60 times a frame in a fight, and now and then
     * its pools held the render thread up (0.1 to 2 s, in the clear). So a texture changed again at the same size
     * and format takes turns in up to TEX_RING GL textures, one not drawn with for more than vitaGL's 4 frames
     * written in place with glTexSubImage2D: no memory taken or freed. MVC2_TEXRING=0: as before.
     */
    static int ring_on = -1;
    int sub = 0;
    if (ring_on < 0) {
        ring_on = getenv("MVC2_TEXRING") == NULL || atoi(getenv("MVC2_TEXRING")) != 0;
    }
    if (ring_on && e->ring_n > 0 && e->w == t->width && e->h == t->height && e->format == t->format &&
        e->levels == t->levels) {
        int j, pick = -1;
        e->ring_used[e->ring_at] = e->used;
        for (j = 1; j <= e->ring_n && pick < 0; j++) {
            int c = (e->ring_at + j) % e->ring_n;
            if (c != e->ring_at && render_no - e->ring_used[c] > 5) {
                pick = c;
            }
        }
        if (pick >= 0) {
            e->ring_at = (uint8_t)pick, sub = 1;
        } else if (e->ring_n < (int)(sizeof e->ring / sizeof e->ring[0])) {
            e->ring_at = e->ring_n++;
            glGenTextures(1, &e->ring[e->ring_at]);
        }
        e->id = e->ring[e->ring_at];
    } else {
        if (e->ring_n > 1) {
            glDeleteTextures(e->ring_n - 1, &e->ring[1]);   /* another size: the turns start again */
        }
        if (e->ring_n == 0) {
            glGenTextures(1, &e->ring[0]);
        }
        e->ring_n = 1, e->ring_at = 0, e->id = e->ring[0];
    }
    e->wrap_s = e->wrap_t = e->filter = -1;
    glBindTexture(GL_TEXTURE_2D, e->id);
    cur.tex = e->id;
    for (k = 0; k <= t->levels && k < 11; k++) {
        int w = t->width >> k, h = t->height >> k;
        const void* src = k == 0 ? t->texels : t->mip[k];
        w = w < 1 ? 1 : w;
        h = h < 1 ? 1 : h;
        if (src == NULL) {
            break;
        }
        {
            uint64_t g0 = now_us();
            if (sub) {
                glTexSubImage2D(GL_TEXTURE_2D, k, 0, 0, w, h, fmt, type, convert(t->format, src, w * h));
            } else {
                glTexImage2D(GL_TEXTURE_2D, k, fmt, w, h, 0, fmt, type, convert(t->format, src, w * h));
            }
            gl_step("a texture's upload", g0);
        }
        bytes += w * h * (is_pal(t->format) ? 1 : 2);
    }
    if (frame_up_no != render_no) {
        frame_up_no = render_no, frame_up_us = 0;
    }
    frame_up_us += now_us() - t0;
    e->hwpal = 0;
    if (hwpal > 0 && is_pal(t->format)) {
        SceGxmTexture* g = vglGetGxmTexture(GL_TEXTURE_2D);
        int r = g != NULL ? sceGxmTextureSetFormat(g, SCE_GXM_TEXTURE_FORMAT_P8_ABGR) : -1;
        static unsigned made, failed;
        if (r == 0) {
            e->hwpal = 1;
            made++;
        } else if (failed++ < 4) {
            host_log("vgl: a palette's texture not made P8 (%08X, descriptor %p)", r, (void*)g);
        }
        if (made == 1 || made == 100 || made == 1000) {
            host_log("vgl: %u palette textures made P8 (%u not)", made, failed);
        }
    }
    e->serial = t->serial;
    e->up_no = render_no;
    e->w = t->width, e->h = t->height, e->format = t->format, e->levels = k - 1;
    e->filter = -1;             /* glTexImage2D may reset the sampler: set again at the next draw */
    e->wrap_s = e->wrap_t = -1;
    perf.uploads++;
    perf.upload_kb += (unsigned)(bytes >> 10);
    perf.tex_us += now_us() - t0;
}

/* the texture as its frame froze it, uploaded when its texels changed */
static TEX* tex_get(const SNAP* sn) {
    TEX* e = tex_find(sn->orig);
    if (e == NULL || sn->t.texels == NULL || sn->t.width <= 0 || sn->t.height <= 0) {
        return NULL;
    }
    if (e->key != sn->orig) {
        memset(e, 0, sizeof *e);
        e->key = sn->orig;
        e->serial = ~sn->t.serial;
    }
    if (e->serial != sn->t.serial || e->w != sn->t.width || e->h != sn->t.height || e->format != sn->t.format) {
        if (tex_frame_us == 1) {
            const char* v = getenv("MVC2_TEX_FRAME_US");
            tex_frame_us = v != NULL ? (unsigned)atoi(v) : 0u;   /* none: a tile left a frame late showed another
                                                                    sprite's squares (Abyss's entrance, its slots
                                                                    passed from sprite to sprite each frame) */
        }
        /* only a tile that changed in the last two frames (a sprite's animation: its last texels are its frame
           before) and that was not late the frame before. A tile taken over by another sprite (still for a while,
           then changed) left late showed the sprite it held before, squares of the wrong sprite; one left late
           frame after frame stayed wrong */
        if (tex_frame_us != 0 && e->ring_n > 0 && frame_up_no == render_no && frame_up_us > tex_frame_us &&
            e->w == sn->t.width && e->h == sn->t.height && e->format == sn->t.format && e->levels == sn->t.levels &&
            render_no - e->up_no <= 2 && e->late_no != render_no - 1) {
            e->used = render_no;    /* the frame's budget spent: its last texels this frame, sent the next */
            e->late_no = render_no;
            return e;
        }
        tex_upload(e, &sn->t);
    }
    e->used = render_no;
    return e;
}

/* a sixteenth of the table a frame, not all of it now and then (that was a missed frame) */
static void tex_sweep(void) {
    static int at;
    int i, end = at + TEX_SLOTS / 16;
    for (i = at; i < end; i++) {
        TEX* t = &texes[i];
        if (t->key != NULL && t->key != (const RD_TEXTURE*)1 && render_no - t->used > TEX_IDLE) {
            glDeleteTextures(t->ring_n, t->ring);
            memset(t, 0, sizeof *t);
            t->key = (const RD_TEXTURE*)1;
        }
    }
    at = end % TEX_SLOTS;
}

/* ---- depth ---- */

/* a float's and a double's bits: compared as integers, with no wait for the FPU's flags (some 15 cycles each) */
static inline int32_t fbits(float v) {
    int32_t b;
    memcpy(&b, &v, sizeof b);
    return b;
}

static inline int64_t dbits(double v) {
    int64_t b;
    memcpy(&b, &v, sizeof b);
    return b;
}

/* a 1/w that is drawn (above 0, under 3e38), by its bits */
static inline int z_ok_bits(int32_t b) {
    return (uint32_t)b - 1u < (uint32_t)fbits(3.0e38f) - 1u;
}

/* a triangle's three cache lines: one prefetch brought a third of it */
static inline void tri_prefetch(const RD_TRI* t) {
    __builtin_prefetch(t);
    __builtin_prefetch((const char*)t + 32);
    __builtin_prefetch((const char*)t + 64);
}

/* every vertex's depth, by list (vbase), then the background's three */
static int depth_room(int n) {
    if (n > zroom) {
        free(vdepth);
        zroom = n + n / 2;
        vdepth = malloc((size_t)zroom * 4);
        if (vdepth == NULL) {
            zroom = 0;
        }
    }
    return zroom != 0;
}

/* d = 1/w times a power of two (depth_scale), the largest just under 1: exact (two layers a float's step apart stay
   apart), and linear in 1/w as rd_soft compares it, so a triangle's d interpolates across it as its 1/w does and
   overlapping slanted layers meet where they should (a mapping by rank bent them: the title's water showed its
   triangles). vdepth holds 1/w (0 where it is not drawn); the power of two is applied as a vertex is made (exactly
   the same: a multiply by a power of two does not round), not in a pass of its own */
static float depth_scale = 1.0f;
/* the frame's, kept by prepare for the GPU's models' draws after it: by then the cutting thread may already be making
   the next frame's depths (job 5, at its hand-over), depth_scale with them; read there, a model was drawn at twice or
   half its depth for a frame whenever the next one's nearest 1/w crossed a power of two (a flicker) */
static float tl_depth_scale = 1.0f;

/* the triangles g0..g1-1 counted through the lists (the background's three corners last), their 1/w in vdepth; their
   largest 1/w */
static float depth_part(const RD_FRAME* f, int g0, int g1) {
    int32_t most = 0;           /* the largest's bits: positive floats are in their bits' order */
    float zmax;
    int l, g = 0;
    for (l = 0; l <= RD_LISTS && g < g1; l++) {
        int nt = l < RD_LISTS ? f->ntris[l] : 1, i = g0 > g ? g0 - g : 0;
        float* out = &vdepth[vbase[l]];
        for (; i < nt && g + i < g1; i++) {
            const RD_VTX* v3 = l < RD_LISTS ? f->tris[l][i].v : f->background;
            if (l < RD_LISTS && i + 6 < nt) {
                tri_prefetch(&f->tris[l][i + 6]);       /* the frame read cold: a line at a time without */
            }
            int k;
            for (k = 0; k < 3; k++) {
                int32_t z = fbits(v3[k].z);
                z = z_ok_bits(z) ? z : 0;
                most = z > most ? z : most;
                memcpy(&out[i * 3 + k], &z, sizeof z);
            }
        }
        g += nt;
    }
    memcpy(&zmax, &most, sizeof zmax);
    return zmax;
}

static int cut_go_ready(void);
static float depth_work_max;
static void cut_run(int kind, const RD_FRAME* f, int from, int to);
static void cut_wait(void);

static void depth_table_split(const RD_FRAME* f, int split);
static void depth_table(const RD_FRAME* f) {
    depth_table_split(f, 1);
}

/* split: its second half on the cutting thread (not when it runs there itself) */
static void depth_table_split(const RD_FRAME* f, int split) {
    int l, n = 0, g = 0;
    float zmax;
    for (l = 0; l < RD_LISTS; l++) {
        vbase[l] = n;
        n += f->ntris[l] * 3;
        g += f->ntris[l];
    }
    vbase[RD_LISTS] = n;
    n += 3;
    g += 1;
    nz = 0;
    if (!depth_room(n)) {
        return;
    }
    if (split && cut_go_ready() && g >= 1024) {
        /* the second half on the cutting thread */
        cut_run(3, f, g / 2, g);
        zmax = depth_part(f, 0, g / 2);
        cut_wait();
        zmax = depth_work_max > zmax ? depth_work_max : zmax;
    } else {
        zmax = depth_part(f, 0, g);
    }
    {
        /* the GPU's models: the nearest 1/w of each one's bounds (their w at least the near plane's) */
        int k;
        for (k = 0; k < f->ngroups; k++) {
            float wlo = f->groups[k].g.wlo;
            if (wlo > 0.0f && 1.0f / wlo > zmax) {
                zmax = 1.0f / wlo;
            }
        }
    }
    {
        int e;
        frexpf(zmax > 0.0f ? zmax : 1.0f, &e);
        depth_scale = ldexpf(1.0f, -e);
    }
    nz = n;
}

/* ---- models the GPU turns and lights (rd_gpu_tl, as the 3DS's back end does) ----
 *
 * nl_obj.c makes a model's group into a mesh once (rd_gpu_mesh_make, on the game's thread) and then sends only its
 * matrix, light and colour each frame (rd_gpu_group): its vertices are turned, lit, widened (ASPECT_RATIO=WIDE's
 * stage) and put on the screen by the vertex shader (vs_tl_src), with the depth and the fog's w the frame's own
 * triangles get, and drawn where its list's triangles sent before it end. The meshes live in a pool of GPU-mapped
 * memory; one freed goes back to it once no frame that may draw it is left on the GPU. MVC2_GPU_TL=0: none, every
 * model drawn by the game's thread as before; MVC2_MESH_POOL: the pool's KB.
 */
#define MESH_MAX 1024
#define MESH_HOLES (MESH_MAX + 1)   /* holes lie between meshes, so there are never more */
#define MESH_STRIDE 36              /* x, y, z, u, v, the normal's x, y, z, then the vertex colour's 4 bytes */

typedef struct {
    uint16_t first, count;      /* triangles drawn with one culling */
    uint8_t cull;               /* RD_STATE's: 2 drops a triangle of negative area on the game's screen, 3 positive */
} MRUN;

typedef struct {
    uint32_t at, size;          /* in the pool */
    uint32_t voff, ioff;        /* its vertices and indices, bytes from the pool's start */
    MRUN* run;
    int nruns, ntri, kind;
    uint8_t live;
    unsigned freed;             /* not 0: the frame (presented's number) it was let go in */
} GMESH;

typedef struct {
    uint32_t lo, hi;
} HOLE;

static uint8_t* mesh_pool;
static GMESH gmesh[MESH_MAX];
static HOLE holes[MESH_HOLES];
static int nholes, mesh_next, ngone;
static uint16_t mesh_gone[MESH_MAX];
static volatile unsigned drawn_no;  /* the render thread's: the last frame whose draw calls it has sent */
static unsigned mesh_bytes;
static GLuint mesh_vbo, mesh_ibo;
static int tl_cull_flip;            /* MVC2_TL_CULLFLIP=1: the cullings the other way round (a test) */

/* a group as the render thread copied it from its frame: what the vertex shader takes, and its mesh */
typedef struct {
    float mx[4], my[4], mw[4];  /* x * w and y * w in the game's pixels, and w, from the model's x, y, z, 1 */
    float face[4];              /* r, g, b, a: 0 to 1 */
    float light[4];             /* the light in the model's space, the ambient */
    float kind[4];              /* lit, vertex colours, the colour's alpha taken (else 1) */
    float wide[4];              /* widened (0 or 1), the players' plane's w, the camera's x times WIDE_STAGE_F */
    uint32_t voff, ioff;
    const MRUN* run;
    int nruns;
} TLDRAW;
static TLDRAW tl_draws[RD_GPU_GROUPS];
static int ntl;

static int pool_take(uint32_t size, uint32_t* at) {
    int i;
    for (i = 0; i < nholes; i++) {
        if (holes[i].hi - holes[i].lo >= size) {
            *at = holes[i].lo;
            holes[i].lo += size;
            if (holes[i].lo == holes[i].hi) {
                memmove(&holes[i], &holes[i + 1], (size_t)(nholes - i - 1) * sizeof *holes);
                nholes--;
            }
            return 1;
        }
    }
    return 0;
}

static void pool_give(uint32_t lo, uint32_t hi) {
    int i = 0;
    while (i < nholes && holes[i].lo < lo) {
        i++;
    }
    if (i > 0 && holes[i - 1].hi == lo) {
        holes[i - 1].hi = hi;
        if (i < nholes && holes[i].lo == hi) {
            holes[i - 1].hi = holes[i].hi;
            memmove(&holes[i], &holes[i + 1], (size_t)(nholes - i - 1) * sizeof *holes);
            nholes--;
        }
    } else if (i < nholes && holes[i].lo == hi) {
        holes[i].lo = lo;
    } else if (nholes < MESH_HOLES) {
        memmove(&holes[i + 1], &holes[i], (size_t)(nholes - i) * sizeof *holes);
        holes[i].lo = lo;
        holes[i].hi = hi;
        nholes++;
    }
}

/* the freed meshes no frame left may draw: the render thread has sent MESH_HOLD frames' draws after the frame each
   was let go in (vitaGL keeps up to 4 frames in flight; a mesh's memory written again sooner could still be read by
   the GPU for an older frame: its vertices another's for that frame) */
#define MESH_HOLD 6
static void mesh_release(void) {
    unsigned done = drawn_no;
    int i, n = 0;
    for (i = 0; i < ngone; i++) {
        GMESH* g = &gmesh[mesh_gone[i]];
        if ((int)(done - g->freed) < MESH_HOLD) {
            mesh_gone[n++] = mesh_gone[i];
        } else {
            pool_give(g->at, g->at + g->size);
            free(g->run);
            g->run = NULL;
            g->size = 0;
            g->freed = 0;
            mesh_count--;
        }
    }
    ngone = n;
}

/* the pool, on the render thread at its start: 0 if there is no room for it */
static int mesh_pool_start(void) {
    SceUID blk;
    void* base = NULL;
    const char* e = getenv("MVC2_MESH_POOL");
    if (e != NULL) {
        int kb = atoi(e);
        mesh_pool_size = (uint32_t)(kb < 256 ? 256 : kb > 16384 ? 16384 : kb) << 10;
    }
    mesh_pool_size = (mesh_pool_size + 0xFFFFF) & ~0xFFFFFu;
    blk = sceKernelAllocMemBlock("vgl_meshes", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, mesh_pool_size, NULL);
    if (blk < 0 || sceKernelGetMemBlockBase(blk, &base) < 0 ||
        sceGxmMapMemory(base, mesh_pool_size, SCE_GXM_MEMORY_ATTRIB_READ) < 0) {
        host_log("vgl: no GPU-mapped memory for the models' meshes (%08X): every model drawn by the game's thread", blk);
        return 0;
    }
    mesh_pool = base;
    holes[0].lo = 0;
    holes[0].hi = mesh_pool_size;
    nholes = 1;
    /* buffer objects over the pool: the draws read it where it lies (offsets in it), nothing copied */
    glGenBuffers(1, &mesh_vbo);
    glGenBuffers(1, &mesh_ibo);
    glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo);
    vglBufferData(GL_ARRAY_BUFFER, mesh_pool);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh_ibo);
    vglBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh_pool);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    return 1;
}

static uint32_t align16(uint32_t n) {
    return (n + 15) & ~15u;
}

/* on the game's thread */
int rd_gpu_mesh_make(const NL_MESH* m) {
    uint32_t vbytes, ibytes, at, size;
    MRUN* run;
    int id, i, nr = 0, ntri = 0;
    if (!rd_gpu_tl || mesh_pool == NULL || m->kind < RD_GPU_UNLIT || m->kind > RD_GPU_LIT || m->nv <= 0 ||
        m->nv > 65536 || m->ntri <= 0 || m->ntri > 65535 || m->nspan <= 0) {
        return -1;
    }
    for (i = 0; i < m->ntri * 3; i++) {
        if (m->idx[i] >= m->nv) {
            return -1;
        }
    }
    for (i = 0; i < m->nspan; i++) {
        if (m->span[i].first + m->span[i].count > m->ntri) {
            return -1;
        }
    }
    mesh_release();
    for (i = 0; i < MESH_MAX && (gmesh[mesh_next].live || gmesh[mesh_next].size != 0); i++) {
        mesh_next = (mesh_next + 1) % MESH_MAX;
    }
    vbytes = align16((uint32_t)m->nv * MESH_STRIDE);
    ibytes = align16((uint32_t)m->ntri * 6);
    size = vbytes + ibytes;
    if (i == MESH_MAX || (run = malloc((size_t)m->nspan * sizeof *run)) == NULL) {
        mesh_full++;
        return -1;
    }
    if (!pool_take(size, &at)) {
        free(run);
        mesh_full++;
        return -1;
    }
    id = mesh_next;
    {
        /* written in order, a vertex at a time: the pool is uncached, its stores merged */
        uint8_t* p = mesh_pool + at;
        for (i = 0; i < m->nv; i++) {
            const NL_MVTX* s = &m->v[i];
            float d[9];
            d[0] = s->x, d[1] = s->y, d[2] = s->z, d[3] = s->u, d[4] = s->v;
            if (m->kind == RD_GPU_LIT) {
                d[5] = s->nx, d[6] = s->ny, d[7] = s->nz;
            } else {
                d[5] = d[6] = d[7] = 0.0f;
            }
            memcpy(&d[8], &s->argb, 4);
            memcpy(p + (size_t)i * MESH_STRIDE, d, MESH_STRIDE);
        }
        memcpy(p + vbytes, m->idx, (size_t)m->ntri * 6);
    }
    for (i = 0; i < m->nspan; i++) {
        const NL_MSPAN* s = &m->span[i];
        uint8_t cull = s->cull;     /* 1 (tiny ones) culls nothing on the GPU; tl_expand drops those as rd_strip does */
        if (s->count == 0) {
            continue;
        }
        ntri += s->count;
        if (nr > 0 && run[nr - 1].cull == cull && run[nr - 1].first + run[nr - 1].count == s->first) {
            run[nr - 1].count += s->count;
        } else {
            run[nr].first = s->first;
            run[nr].count = s->count;
            run[nr].cull = cull;
            nr++;
        }
    }
    gmesh[id].at = at;
    gmesh[id].size = size;
    gmesh[id].voff = at;
    gmesh[id].ioff = at + vbytes;
    gmesh[id].run = run;
    gmesh[id].nruns = nr;
    gmesh[id].ntri = ntri;
    gmesh[id].kind = m->kind;
    gmesh[id].freed = 0;
    __sync_synchronize();
    gmesh[id].live = 1;
    mesh_count++;
    mesh_bytes += size;
    mesh_next = (id + 1) % MESH_MAX;
    return id;
}

/* on the game's thread: drawn by no frame made from now on */
void rd_gpu_mesh_free(int id) {
    if (id < 0 || id >= MESH_MAX || !gmesh[id].live) {
        return;
    }
    gmesh[id].live = 0;
    gmesh[id].freed = presented + 1;    /* the frame being made, which may still draw it */
    mesh_gone[ngone++] = (uint16_t)id;
}

uint32_t rd_gpu_mesh_room(void) {
    uint32_t n = 0;
    int i;
    for (i = 0; i < nholes; i++) {
        n += holes[i].hi - holes[i].lo;
    }
    return n;
}

/* the debug menu's MODELS ON THE GPU: 0 off (the game's thread draws them), 1 the GPU turns and lights them, 2 their
   meshes expanded here into the frame's own triangles (tl_expand), as nl_obj.c's CPU path makes them: a test, which
   keeps the meshes and their order and leaves out only the vertex shader and its draws */

/* nl_port.h's, here without its types */
static inline uint32_t tl_byte(float f) {
    union {
        float f;
        int32_t i;
    } u = { f };
    if ((u.i > 0 && u.i < 0x3F800000) || (u.i & 0x7FFFFFFF) > 0x7F800000) {
        return (uint32_t)(int)(f * 255.0f + 0.5f);
    }
    return u.i > 0 ? 255 : 0;
}

/* group d's triangles into out (room of them) as nl_obj.c's CPU path makes them: its transform, colour and screen,
   rd.c's widen and rd_strip's culling, the same sums in the same order (the GPU's groups reach no near plane, so
   none is cut). The reference the GPU's draw must match: rd_soft's picture of the frame (MVC2_SHOT_SOFT), and the
   debug menu's EXPANDED. Its count; -1 for a group with no mesh */
static int tl_expand(const RD_FRAME* f, const RD_GPU_DRAW* d, RD_TRI* out, int room) {
    const RD_GPU_GROUP* g = &d->g;
    const GMESH* e;
    const float* m;
    const uint8_t* vb;
    const uint16_t* ib;
    uint32_t face_a = tl_byte(g->face[0]) << 24;
    int face_one = g->face[0] == 1.0f && g->face[1] == 1.0f && g->face[2] == 1.0f && g->face[3] == 1.0f;
    int r, n = 0;
    if (g->mesh < 0 || g->mesh >= MESH_MAX || d->put >= f->nputs || (e = &gmesh[g->mesh])->run == NULL) {
        return -1;
    }
    m = f->puts[d->put].m;
    vb = mesh_pool + e->voff;
    ib = (const uint16_t*)(mesh_pool + e->ioff);
    for (r = 0; r < e->nruns; r++) {
        const MRUN* run = &e->run[r];
        int t;
        for (t = run->first; t < run->first + run->count && n < room; t++) {
            RD_TRI* o = &out[n];
            double area;
            int k;
            for (k = 0; k < 3; k++) {
                float q[9], w, X, Y, rw;
                uint32_t argb;
                RD_VTX* v = &o->v[k];
                memcpy(q, vb + (size_t)ib[3 * t + k] * MESH_STRIDE, sizeof q);
                w = q[0] * m[0] + q[1] * m[4] + q[2] * m[8] + m[12];
                X = q[0] * m[1] + q[1] * m[5] + q[2] * m[9] + m[13];
                Y = q[0] * m[2] + q[1] * m[6] + q[2] * m[10] + m[14];
                if (g->kind == RD_GPU_VTXCOL) {
                    uint32_t col;
                    memcpy(&col, &q[8], 4);
                    argb = face_one ? col : tl_byte(g->face[0] * (col >> 24) / 255.0f) << 24 |
                                            tl_byte(g->face[1] * (col >> 16 & 255) / 255.0f) << 16 |
                                            tl_byte(g->face[2] * (col >> 8 & 255) / 255.0f) << 8 |
                                            tl_byte(g->face[3] * (col & 255) / 255.0f);
                } else if (g->kind == RD_GPU_LIT) {
                    float dd = q[5] * g->l[0] + q[6] * g->l[1] + q[7] * g->l[2];
                    float i = g->ambient + (dd > 0.0f ? dd : 0.0f);
                    argb = face_a | tl_byte(g->face[1] * i) << 16 | tl_byte(g->face[2] * i) << 8 | tl_byte(g->face[3] * i);
                } else {
                    argb = g->face_argb;
                }
                rw = 1.0f / w;
                v->x = X * rw;
                v->y = Y * rw;
                v->z = rw;
                v->u = q[3];
                v->v = q[4];
                v->base = argb;
                v->offset = 0;
                if (d->wide[0] != 0.0f && rw > 0.0f && rw < 3.0e38f) {
                    float dz = 1.0f / rw - d->wide[1];
                    if (dz > 0.0f) {
                        float s0 = 320.0f - WIDE_STAGE_F * d->wide[2] * rw;
                        float kk = dz < WIDE_STAGE_D0 ? WIDE_STAGE_MID / WIDE_STAGE_D0 * dz : WIDE_STAGE_MID;
                        if (dz > WIDE_STAGE_D1) {
                            kk += dz < WIDE_STAGE_D2 ? WIDE_STAGE_FAR / (WIDE_STAGE_D2 - WIDE_STAGE_D1) * (dz - WIDE_STAGE_D1)
                                                     : WIDE_STAGE_FAR;
                        }
                        kk *= d->wide[0];   /* 1, or WIDE_STAGE_ADDED for a stage added */
                        v->x = v->x + kk * (v->x - s0);
                    }
                }
            }
            if (run->cull != 0) {
                area = ((double)o->v[1].x - o->v[0].x) * ((double)o->v[2].y - o->v[0].y) -
                       ((double)o->v[1].y - o->v[0].y) * ((double)o->v[2].x - o->v[0].x);
                if ((run->cull == 2 && area < 0) || (run->cull == 3 && area > 0) || fabs(area) < RD_CULL_VAL) {
                    continue;
                }
            }
            o->state = d->state;
            o->share = 0;
            o->stays = 3;       /* a model's (rd_model_tri) */
            n++;
        }
    }
    return n;
}

static void add_tri_v(VBUF* o, const RD_FRAME* f, int list, const RD_TRI* t, const float* d);
/* expanded groups' triangles, made a group at a time */
#define TL_EXPAND_MOST 4096
static RD_TRI* tl_tris;

/* group d's triangles added to the frame's (the debug menu's EXPANDED) */
static void add_group_expanded(const RD_FRAME* f, const RD_GPU_DRAW* d, int list) {
    int n, k;
    if (tl_tris == NULL && (tl_tris = malloc(TL_EXPAND_MOST * sizeof *tl_tris)) == NULL) {
        return;
    }
    n = tl_expand(f, d, tl_tris, TL_EXPAND_MOST);
    for (k = 0; k < n; k++) {
        float dz[3] = { tl_tris[k].v[0].z, tl_tris[k].v[1].z, tl_tris[k].v[2].z };
        add_tri_v(&vb_main, f, list, &tl_tris[k], dz);
    }
    if (n > 0) {
        perf.tl_groups++;
        perf.tl_tris += (unsigned)n;
    }
}

/* on the render thread, as prepare reaches it: the group's draw, a batch of its own in its list's order */
static void add_group(const RD_FRAME* f, const RD_GPU_DRAW* d, int list) {
    const RD_GPU_GROUP* g = &d->g;
    const float* m;
    const GMESH* e;
    const RD_STATE* s = &f->states[d->state];
    TLDRAW* t;
    BATCH* b;
    if (rd_vgl_tl_mode == 2) {
        add_group_expanded(f, d, list);
        return;
    }
    if (g->mesh < 0 || g->mesh >= MESH_MAX || d->put >= f->nputs || ntl == RD_GPU_GROUPS || nbatches == MAX_BATCHES) {
        tl_lost++;
        return;
    }
    e = &gmesh[g->mesh];
    if (e->run == NULL || e->nruns == 0) {
        tl_lost++;
        return;
    }
    m = f->puts[d->put].m;
    t = &tl_draws[ntl++];
    t->mw[0] = m[0], t->mw[1] = m[4], t->mw[2] = m[8], t->mw[3] = m[12];
    t->mx[0] = m[1], t->mx[1] = m[5], t->mx[2] = m[9], t->mx[3] = m[13];
    t->my[0] = m[2], t->my[1] = m[6], t->my[2] = m[10], t->my[3] = m[14];
    /* RD_GPU_GROUP's face is A, R, G, B; nl_obj.c's lit colour: the face's R, G, B times the light, its A */
    t->face[0] = g->face[1], t->face[1] = g->face[2], t->face[2] = g->face[3], t->face[3] = g->face[0];
    t->light[0] = g->l[0], t->light[1] = g->l[1], t->light[2] = g->l[2], t->light[3] = g->ambient;
    t->kind[0] = g->kind == RD_GPU_LIT, t->kind[1] = g->kind == RD_GPU_VTXCOL, t->kind[2] = s->use_alpha != 0;
    t->kind[3] = 0.0f;
    t->wide[0] = d->wide[0], t->wide[1] = d->wide[1], t->wide[2] = d->wide[2] * WIDE_STAGE_F, t->wide[3] = 0.0f;
    t->voff = e->voff;
    t->ioff = e->ioff;
    t->run = e->run;
    t->nruns = e->nruns;
    b = &batches[nbatches++];
    b->s = *s;
    b->list = list;
    b->first = 0;
    b->count = 0;
    b->clamp = b->offs = 0;
    b->tl = (uint16_t)ntl;
    b->tex = NULL;
    perf.tl_groups++;
    perf.tl_tris += (unsigned)e->ntri;
}

/* ---- the frame's vertices and batches ---- */

static float view_x0, view_w;   /* the game's 640 by 480 on the screen */
/* ASPECT_RATIO (env.txt): ORIGINAL the game's 4:3 between pillars; STRETCHED its 640 across the screen; WIDE the
   whole screen at the 4:3's scale, the game's x from game_x0 for game_w (-103.5 to 743.5): the 640 in the middle,
   what the game draws past its sides seen in the rest */
enum { ASPECT_ORIGINAL, ASPECT_STRETCHED, ASPECT_WIDE, ASPECT_FILL };
/* ORIGINAL's 4:3, or FILL 4:3's (the 4:3 widened to the borders' artworks: their inner edges at 93 and 867): the
   borders at the sides */
#define PILLARED() (aspect_mode == ASPECT_ORIGINAL || aspect_mode == ASPECT_FILL)
#define FILL_W 774.0f
static int aspect_mode = ASPECT_WIDE;
static float game_x0 = 0.0f, game_w = RD_WIDTH;
static float ndc_kx = 2.0f / RD_WIDTH, ndc_bx = -1.0f;    /* x in the game's pixels to the viewport's -1..1 */

/* d goes to the depth buffer as it is (glDepthRange -1 to 1, a float buffer). A level triangle (a sprite: one 1/w at
   its three corners) has nothing to correct for perspective: drawn with w 1, d is not multiplied then divided by w,
   which could round two layers the game puts a float's step apart into one */
static int depth_mode;  /* MVC2_DEPTHMODE: 0 d as it is (depth range -1 to 1); 1 2 d - 1 (range 0 to 1), w kept */

/* w: 1 over v's 1/w (a level triangle's corners share it: one division for the three). The fields written in order:
   the arrays are the GPU's memory */
static inline void put_vtx(VTX* o, const RD_VTX* v, const RD_VTX* colours, const RD_STATE* s, float d, float w,
                           float32x4_t cl, int level) {
    uint32_t b = colours->base, k = s->offset ? colours->offset : 0;
    float x = v->x * ndc_kx + ndc_bx, y = 1.0f - v->y * (2.0f / RD_HEIGHT);
    d *= depth_scale;
    d = depth_mode == 0 ? d : depth_mode == 1 ? 2.0f * d - 1.0f : depth_mode == 2 ? 0.5f + 0.5f * d : d;
    if (level && depth_mode == 0) {
        o->x = x, o->y = y, o->z = d, o->w = 1.0f;
    } else {
        o->x = x * w, o->y = y * w, o->z = d * w, o->w = w;
    }
    o->u = v->u;
    o->v = v->v;
    /* r, g, b, a in memory, from ARGB */
    b = (b >> 16 & 0xff) | (b & 0xff00) | (b & 0xff) << 16 | (s->use_alpha ? b & 0xff000000u : 0xff000000u);
    k = (k >> 16 & 0xff) | (k & 0xff00) | (k & 0xff) << 16;
    memcpy(o->base, &b, sizeof b);
    memcpy(o->offs, &k, sizeof k);
    vst1q_f32(o->clamp, cl);
    o->fw = w;
}

/* rd_soft's setup_tri: what it leaves undrawn */
static int tri_drawn(const RD_STATE* s, const RD_TRI* t) {
    const RD_VTX *a = &t->v[0], *b = &t->v[1], *c = &t->v[2];
    double area = ((double)b->x - a->x) * ((double)c->y - a->y) - ((double)b->y - a->y) * ((double)c->x - a->x);
    int64_t bits = dbits(area), size = bits & 0x7fffffffffffffffll;
    if (size == 0 || size > 0x7ff0000000000000ll) {     /* none, or not a number */
        return 0;
    }
    if (s->cull != 0 && (size < dbits(RD_CULL_VAL) || (s->cull == 2 && bits < 0) || (s->cull == 3 && bits > 0))) {
        return 0;
    }
    return z_ok_bits(fbits(a->z)) & z_ok_bits(fbits(b->z)) & z_ok_bits(fbits(c->z));
}

static SNAP* snap_of(const RD_STATE* s) {
    return (SNAP*)s->tex;       /* the hand-over pointed it at its snapshot */
}

typedef struct {
    RD_VTX v;
    float d;
} PV;

/* a to b by the corners' weights over w (ka, kb: each corner's 1/w times its share, over the point's) */
static inline uint32_t lerp_colour(uint32_t a, uint32_t b, float ka, float kb) {
    uint32_t out = 0;
    int sh;
    if (a == b) {
        return a;
    }
    for (sh = 0; sh < 32; sh += 8) {
        int c = (int)((float)(a >> sh & 255) * ka + (float)(b >> sh & 255) * kb + 0.5f);
        out |= (uint32_t)(c < 0 ? 0 : c > 255 ? 255 : c) << sh;
    }
    return out;
}

/* the point t of the way from a to b on the screen: x, y, 1/w and the depth straight, the rest over w (one
   division for all of it) */
static PV lerp_pv(const PV* a, const PV* b, float t) {
    PV o;
    float z = a->v.z + (b->v.z - a->v.z) * t, iz = 1.0f / z;
    float ka = a->v.z * (1.0f - t) * iz, kb = b->v.z * t * iz;
    o.v.x = a->v.x + (b->v.x - a->v.x) * t;
    o.v.y = a->v.y + (b->v.y - a->v.y) * t;
    o.v.z = z;
    o.v.u = a->v.u * ka + b->v.u * kb;
    o.v.v = a->v.v * ka + b->v.v * kb;
    o.v.base = lerp_colour(a->v.base, b->v.base, ka, kb);
    o.v.offset = lerp_colour(a->v.offset, b->v.offset, ka, kb);
    o.d = a->d + (b->d - a->d) * t;
    return o;
}

/* the point of a to b where 1/w is z */
static PV cut_at(const PV* a, const PV* b, float z) {
    return lerp_pv(a, b, (z - a->v.z) / (b->v.z - a->v.z));
}

/*
 * A triangle reaching far past the screen (a corner cut at the near plane can be millions of pixels off) cut to a
 * guard band of four times the game's screen each way, for the float's precision: the GXM does not clip, and its tiler pays for such a triangle's
 * reach. What is cut away is past the screen; what stays is interpolated as rd_soft would (over w).
 */
#define GUARD_X0 (-RD_WIDTH * 4.0f)
#define GUARD_X1 (RD_WIDTH * 5.0f)
#define GUARD_Y0 (-RD_HEIGHT * 4.0f)
#define GUARD_Y1 (RD_HEIGHT * 5.0f)


static int clip_edge(const PV* in, int n, PV* out, int axis, float edge, int keep_above) {
    int k, m = 0;
    for (k = 0; k < n && m < 14; k++) {
        const PV* a = &in[k];
        const PV* b = &in[(k + 1) % n];
        float va = axis ? a->v.y : a->v.x, vb = axis ? b->v.y : b->v.x;
        int ina = keep_above ? va >= edge : va <= edge, inb = keep_above ? vb >= edge : vb <= edge;
        if (ina) {
            out[m++] = *a;
        }
        if (ina != inb) {
            out[m++] = lerp_pv(a, b, (edge - va) / (vb - va));
        }
    }
    return m;
}

static void add_tri_raw(VBUF* o, const RD_FRAME* f, int list, const RD_TRI* t, const float* d);

static int add_tri_guarded(VBUF* o, const RD_FRAME* f, int list, const RD_TRI* t, const float* d) {
    PV a[16], b[16];
    RD_TRI piece;
    float pd[3];
    int n = 3, k;
    for (k = 0; k < 3; k++) {
        const RD_VTX* v = &t->v[k];
        if (v->x < GUARD_X0 || v->x > GUARD_X1 || v->y < GUARD_Y0 || v->y > GUARD_Y1) {
            break;
        }
    }
    if (k == 3) {
        return 0;
    }
    for (k = 0; k < 3; k++) {
        a[k].v = t->v[k];
        a[k].d = d[k];
        if (f->states[t->state].flat) {
            a[k].v.base = t->v[2].base, a[k].v.offset = t->v[2].offset;
        }
    }
    n = clip_edge(a, n, b, 0, GUARD_X0, 1);
    n = clip_edge(b, n, a, 0, GUARD_X1, 0);
    n = clip_edge(a, n, b, 1, GUARD_Y0, 1);
    n = clip_edge(b, n, a, 1, GUARD_Y1, 0);
    guard_cuts++;
    piece = *t;
    for (k = 1; k + 1 < n; k++) {
        piece.v[0] = a[0].v, piece.v[1] = a[k].v, piece.v[2] = a[k + 1].v;
        pd[0] = a[0].d, pd[1] = a[k].d, pd[2] = a[k + 1].d;
        add_tri_raw(o, f, list, &piece, pd);
    }
    return 1;
}

/* every corner within the guard band (nearly every triangle), in one test; 0: add_tri_guarded looks corner by corner */
static inline int in_guard_band(const RD_TRI* t) {
    static const float lim[4] = { GUARD_X0, GUARD_Y0, -GUARD_X1, -GUARD_Y1 };
    float32x2_t a = vld1_f32(&t->v[0].x), b = vld1_f32(&t->v[1].x), c = vld1_f32(&t->v[2].x);
    float32x2_t lo = vmin_f32(vmin_f32(a, b), c), hi = vmax_f32(vmax_f32(a, b), c);
    uint16x4_t in = vmovn_u32(vcgeq_f32(vcombine_f32(lo, vneg_f32(hi)), vld1q_f32(lim)));
    return vget_lane_u64(vreinterpret_u64_u16(in), 0) == ~0ull;
}

static void add_tri_v(VBUF* o, const RD_FRAME* f, int list, const RD_TRI* t, const float* d) {
    if (in_guard_band(t) || !add_tri_guarded(o, f, list, t, d)) {
        add_tri_raw(o, f, list, t, d);
    }
}

/*
 * Sprites drawn larger than the game's 640 by 480 (here 1.133 times): two tiles the game puts side by side, one
 * ending at 100.4 and the next starting at 100.6, cover the same pixels there (by their centres), and none is left
 * between; scaled, the fifth of a pixel between them can hold a pixel's centre, a line through the sprite. And a
 * pixel at a tile's edge, its centre past the tile's last texel's, reads the texel beside it in the texture: another
 * tile's. As rd_gpu.c (the PC's) does: a sprite's corners (textured, its 1/w level) on a sixteenth of a game pixel
 * then on the whole pixel whose edge rd_soft's coverage gives it, u and v moved with them along the sprite's own
 * plane; and its texels read only between its own u and v, half a texel in. MVC2_SEAMS=0: neither.
 */
static const float no_clamp[4] = { -16384.0f, -16384.0f, 16384.0f, 16384.0f };   /* within a half float: a varying may be one */
static int seams_fix = -1;

/* the game pixel whose edge rd_soft's coverage gives a corner at x, y: on a sixteenth first (neighbours a float's
   rounding apart then agree), then the nearest whole one. In NEON, both at once and no flags waited for (within the
   guard band, so well within an int) */
static inline float32x2_t pixel_edges(float32x2_t p) {
    float32x2_t v = vadd_f32(vmul_n_f32(p, 16.0f), vdup_n_f32(0.5f));
    int32x2_t i = vcvt_s32_f32(v);
    i = vadd_s32(i, vreinterpret_s32_u32(vclt_f32(v, vcvt_f32_s32(i))));    /* the floor: one less when v is below */
    return vcvt_f32_s32(vshr_n_s32(vadd_s32(i, vdup_n_s32(8)), 4));
}

/* 2 when t is a sprite put on whole game pixels in out, 1 a sprite already on them (out not written), 0 not a
   sprite; cl its texels' bounds */
static int sprite_fit(VBUF* o, const RD_STATE* s, const RD_TRI* t, RD_TRI* out, float* cl) {
    const RD_VTX *a = &t->v[0], *b = &t->v[1], *c = &t->v[2];
    float32x2_t pa, pb, pc, ea, eb, ec, half, lo, hi;
    uint64_t kept;      /* a byte a coordinate, not 0 where it stays: a's x and y, b's, c's, c's again */
    int k, moved = 0;
    if (s->tex == NULL || ((fbits(a->z) ^ fbits(b->z)) | (fbits(b->z) ^ fbits(c->z))) != 0 || s->tex->width <= 0 ||
        s->tex->height <= 0) {
        return 0;
    }
    pa = vld1_f32(&a->x), pb = vld1_f32(&b->x), pc = vld1_f32(&c->x);
    ea = pixel_edges(pa), eb = pixel_edges(pb), ec = pixel_edges(pc);
    {
        uint32x2_t sc = vceq_f32(pc, ec);
        uint16x4_t ab = vmovn_u32(vcombine_u32(vceq_f32(pa, ea), vceq_f32(pb, eb))), cc = vmovn_u32(vcombine_u32(sc, sc));
        kept = vget_lane_u64(vreinterpret_u64_u8(vmovn_u16(vcombine_u16(ab, cc))), 0);
    }
    if (kept != ~0ull && (!(t->stays & 4) || seams_fix == 2)) {    /* the fight stage's where it is (stays bit 2); MVC2_SEAMS=2 as before */
        float edge[3][2];
        float area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x), dux, duy, dvx, dvy;
        if (area == 0.0f) {
            return 0;
        }
        area = 1.0f / area;
        dux = ((b->u - a->u) * (c->y - a->y) - (c->u - a->u) * (b->y - a->y)) * area;
        duy = ((c->u - a->u) * (b->x - a->x) - (b->u - a->u) * (c->x - a->x)) * area;
        dvx = ((b->v - a->v) * (c->y - a->y) - (c->v - a->v) * (b->y - a->y)) * area;
        dvy = ((c->v - a->v) * (b->x - a->x) - (b->v - a->v) * (c->x - a->x)) * area;
        vst1_f32(edge[0], ea), vst1_f32(edge[1], eb), vst1_f32(edge[2], ec);
        *out = *t;
        for (k = 0; k < 3; k++) {
            RD_VTX* v = &out->v[k];
            if ((kept >> (16 * k) & 0xffff) != 0xffff) {
                float mx = edge[k][0] - v->x, my = edge[k][1] - v->y;
                v->u += dux * mx + duy * my;
                v->v += dvx * mx + dvy * my;
                v->x = edge[k][0], v->y = edge[k][1];
            }
        }
        moved = 1;
    }
    if (s->tex->width != o->last_w || s->tex->height != o->last_h) {   /* by size: a snapshot's slot changes */
        o->last_w = s->tex->width, o->last_h = s->tex->height;
        o->iw = 0.5f / (float)o->last_w, o->ih = 0.5f / (float)o->last_h;
    }
    /* (the texels the triangle as sent spans) */
    half = vld1_f32(&o->iw);
    lo = vmin_f32(vmin_f32(vld1_f32(&a->u), vld1_f32(&b->u)), vld1_f32(&c->u));
    hi = vmax_f32(vmax_f32(vld1_f32(&a->u), vld1_f32(&b->u)), vld1_f32(&c->u));
    lo = vadd_f32(lo, half), hi = vsub_f32(hi, half);
    vst1q_f32(cl, vcombine_f32(lo, hi));
    if (vget_lane_u64(vreinterpret_u64_u32(vcgt_f32(lo, hi)), 0) != 0) {
        if (cl[0] > cl[2]) {
            cl[0] = cl[2] = (cl[0] + cl[2]) * 0.5f;
        }
        if (cl[1] > cl[3]) {
            cl[1] = cl[3] = (cl[1] + cl[3]) * 0.5f;
        }
    }
    return moved ? 2 : 1;
}

static void add_tri_raw(VBUF* o, const RD_FRAME* f, int list, const RD_TRI* t, const float* d) {
    const RD_STATE* s = &f->states[t->state];
    BATCH* b = *o->nb > o->first_b ? &o->b[*o->nb - 1] : NULL;
    const float* cl = no_clamp;
    float fit_cl[4];
    RD_TRI fitted;
    int k, level, nv = *o->nv;
    int32_t z0, z1, z2;
    float w;
    float32x4_t clv;
    if (nv + 3 > o->vmax) {
        return;
    }
    if (seams_fix) {
        int fit = sprite_fit(o, s, t, &fitted, fit_cl);
        if (fit) {
            cl = fit_cl;
            t = fit == 2 ? &fitted : t;
        }
    }
    z0 = fbits(t->v[0].z), z1 = fbits(t->v[1].z), z2 = fbits(t->v[2].z);
    level = ((z0 ^ z1) | (z1 ^ z2)) == 0;
    /* (the frame's state number the batch's last had: the same state, not compared again) */
    if (b == NULL || b->tl != 0 || b->list != list ||
        !((o->st_batch == *o->nb && o->st_state == t->state) || rd_same_state(&b->s, s))) {
        if (*o->nb == o->bmax) {
            return;
        }
        b = &o->b[(*o->nb)++];
        b->s = *s;
        b->list = list;
        b->first = nv;
        b->count = 0;
        b->clamp = b->offs = 0;
        b->tl = 0;
        b->tex = NULL;          /* tex_resolve, on the render thread */
    }
    o->st_batch = *o->nb, o->st_state = t->state;
    b->clamp |= cl != no_clamp;
    if (s->offset) {
        const RD_TRI* ct = s->flat ? NULL : t;
        b->offs |= ct != NULL ? (t->v[0].offset | t->v[1].offset | t->v[2].offset) != 0 : t->v[2].offset != 0;
    }
    clv = vld1q_f32(cl);
    w = 1.0f / t->v[0].z;
    for (k = 0; k < 3; k++) {
        if (k > 0 && !level) {
            w = 1.0f / t->v[k].z;
        }
        put_vtx(&o->v[nv + k], &t->v[k], s->flat ? &t->v[2] : &t->v[k], s, d[k], w, clv, level);
    }
    *o->nv = nv + 3;
    b->count += 3;
}

static void add_tri(const RD_FRAME* f, int list, int index) {
    add_tri_v(&vb_main, f, list, &f->tris[list][index], &vdepth[vbase[list] + index * 3]);
}

/* the batches' textures, uploaded where their texels changed: GL, so here on the render thread */
static void tex_resolve(int from) {
    int i;
    for (i = from; i < nbatches; i++) {
        BATCH* b = &batches[i];
        b->tex = b->s.tex != NULL ? tex_get(snap_of(&b->s)) : NULL;
    }
}

/*
 * The translucent list. rd_soft sorts it by pixel; here by triangle, far to near, in the order sent where equal,
 * after a deep triangle (a plane seen at a slant, a cloud layer reaching the near plane) is cut along the 1/w of
 * each shallower one that lies within its depths and over its pixels: each piece then lies on one side of each such
 * layer, and its middle's 1/w sorts it where rd_soft's pixels have it. The cuts follow lines of equal 1/w on the
 * screen (1/w is linear there), and a cut's new corner takes u, v and the colours over w, as rd_soft interpolates.
 */
typedef struct {
    const RD_TRI* t;    /* the frame's triangle, or a cut piece's in cut_pool */
    const float* d;     /* its corners' depths */
    float key;          /* the middle's 1/w */
    float zlo, zhi;     /* its corners' least and most 1/w */
    int adds;           /* its state adds (dst ONE): its order among others that add changes nothing */
} PIECE;

/* the pieces deep triangles are cut into, a fixed pool so that the pieces' pointers stay good */
#define CUT_POOL 16384
typedef struct {
    RD_TRI t;
    float d[3];
} CUT;

/* the pieces a thread makes: the render thread's (pcx[0]) and, for the second half of a frame's deep triangles,
   the cutting thread's on the third core (pcx[1]); a thread's pieces are appended in the triangles' order, so the
   two halves joined are the pieces one thread would have made */
typedef struct {
    PIECE* p;
    int n, room;
    CUT* pool;
    int npool;
    int cand[4096];             /* find_cuts' candidates */
    unsigned stamp;             /* its marks in cand_seen: odd the render thread's, even the cutting thread's */
    unsigned candidates, cut;   /* for the log */
} PCTX;
static PCTX pcx[2];

typedef struct {
    float zlo, zhi, zmid;
    float x0, y0, x1, y1;
    int deep, shallow, drawn;
} TINFO;

static PIECE* pieces;           /* the frame's, pcx[0]'s once trans_list has made them */
static int npieces;
static uint8_t state_adds[RD_MAX_STATES];   /* by the frame's state: dst ONE, src not the frame's colour */
static TINFO* tinfo;
static int tinfo_room;
static uint32_t *pkey, *pkey2;
static int *pidx, *pidx2, pkey_room;

static PIECE* new_piece(PCTX* x) {
    if (x->n == x->room) {
        int room = x->room ? x->room * 2 : 4096;
        PIECE* p = realloc(x->p, sizeof *p * (size_t)room);
        if (p == NULL) {
            return NULL;
        }
        x->p = p;
        x->room = room;
    }
    return &x->p[x->n++];
}

static void emit_poly(PCTX* x, const PV* p, int n, uint16_t state) {
    int k;
    float zsum = 0.0f;
    for (k = 0; k < n; k++) {
        zsum += p[k].v.z;
    }
    for (k = 1; k + 1 < n; k++) {
        PIECE* q;
        CUT* c;
        if (x->pool == NULL && (x->pool = malloc(sizeof(CUT) * CUT_POOL)) == NULL) {
            return;
        }
        if (x->npool == CUT_POOL || (q = new_piece(x)) == NULL) {
            return;
        }
        c = &x->pool[x->npool++];
        c->t.state = state;
        c->t.share = 0;
        c->t.stays = 1;
        c->t.v[0] = p[0].v, c->t.v[1] = p[k].v, c->t.v[2] = p[k + 1].v;
        c->d[0] = p[0].d, c->d[1] = p[k].d, c->d[2] = p[k + 1].d;
        q->t = &c->t;
        q->d = c->d;
        q->key = zsum / (float)n;
        q->adds = state_adds[state];
        q->zlo = q->zhi = c->t.v[0].z;
        q->zlo = c->t.v[1].z < q->zlo ? c->t.v[1].z : q->zlo, q->zhi = c->t.v[1].z > q->zhi ? c->t.v[1].z : q->zhi;
        q->zlo = c->t.v[2].z < q->zlo ? c->t.v[2].z : q->zlo, q->zhi = c->t.v[2].z > q->zhi ? c->t.v[2].z : q->zhi;
    }
}

#define MAX_CUTS 12

/* the shallow triangles' indices, by their middles' 1/w: built once a frame, searched for each deep one */
static int* shallow_by_z;
static int nshallow, shallow_room;

static int shallow_cmp(const void* a, const void* b) {
    float x = tinfo[*(const int*)a].zmid, y = tinfo[*(const int*)b].zmid;
    return x < y ? -1 : x > y;
}

/*
 * The shallow triangles by place too: the game's screen in GRID_X by GRID_Y cells, each listing (in the order of
 * shallow_by_z, so by their middles' 1/w) those whose bounds reach it. Two bounds that overlap share the cell of the
 * corner (the larger x0, the larger y0) of their overlap, so a deep triangle's cuts are among its cells' lists; a
 * shallow one in several of them comes up again with the same 1/w and is passed over then as the cut before. Their
 * candidates merged by 1/w give the cuts the whole list gave, without looking at the screen's other side.
 * MVC2_CUTGRID=0: the whole list.
 */
#define GRID_X 10
#define GRID_Y 8
static int cut_grid = -1;
static int grid_start[GRID_X * GRID_Y + 1], *grid_list, grid_room, grid_ok;   /* grid_ok: built for this frame */

/* the shallow ones by place in shallow_by_z, packed: middle 1/w, bounds (read in order, no pointer chasing) */
typedef struct {
    float x0, y0, x1, y1;
} BOX;
static float* sh_z;
static BOX* sh_box;
static float* grid_z;           /* grid_list's entries' middle 1/w, beside it */
static int sh_room;

static inline int grid_cx(float x) {
    int c = x > 0.0f ? (int)(x * (GRID_X / (float)RD_WIDTH)) : 0;
    return c < GRID_X ? c : GRID_X - 1;
}

static inline int grid_cy(float y) {
    int c = y > 0.0f ? (int)(y * (GRID_Y / (float)RD_HEIGHT)) : 0;
    return c < GRID_Y ? c : GRID_Y - 1;
}

/* the cells' lists, two passes (count, then fill) over shallow_by_z */
static void grid_build(void) {
    int j, total = 0, c;
    memset(grid_start, 0, sizeof grid_start);
    for (j = 0; j < nshallow; j++) {
        const BOX* o = &sh_box[j];
        int x0 = grid_cx(o->x0), x1 = grid_cx(o->x1), y0 = grid_cy(o->y0), y1 = grid_cy(o->y1), x, y;
        for (y = y0; y <= y1; y++) {
            for (x = x0; x <= x1; x++) {
                grid_start[y * GRID_X + x + 1]++;
            }
        }
        total += (x1 - x0 + 1) * (y1 - y0 + 1);
    }
    if (total > grid_room) {
        free(grid_list);
        free(grid_z);
        grid_room = total + total / 2;
        grid_list = malloc(sizeof(int) * (size_t)grid_room);
        grid_z = malloc(sizeof(float) * (size_t)grid_room);
        if (grid_list == NULL || grid_z == NULL) {
            free(grid_list), free(grid_z);
            grid_list = NULL, grid_z = NULL;
            grid_room = 0;
            return;
        }
    }
    for (c = 0; c < GRID_X * GRID_Y; c++) {
        grid_start[c + 1] += grid_start[c];
    }
    {
        static int fill_at[GRID_X * GRID_Y];
        memcpy(fill_at, grid_start, sizeof fill_at);
        for (j = 0; j < nshallow; j++) {
            const BOX* o = &sh_box[j];
            int x0 = grid_cx(o->x0), x1 = grid_cx(o->x1), y0 = grid_cy(o->y0), y1 = grid_cy(o->y1), x, y;
            for (y = y0; y <= y1; y++) {
                for (x = x0; x <= x1; x++) {
                    grid_z[fill_at[y * GRID_X + x]] = sh_z[j];
                    grid_list[fill_at[y * GRID_X + x]++] = j;   /* the place in shallow_by_z: its order by 1/w */
                }
            }
        }
    }
}

/* insertion sort: the candidates are few and nearly in order (each cell's list is) */
static void sort_ints(int* v, int n) {
    int i, j;
    for (i = 1; i < n; i++) {
        int x = v[i];
        for (j = i; j > 0 && v[j - 1] > x; j--) {
            v[j] = v[j - 1];
        }
        v[j] = x;
    }
}
static unsigned* cand_seen;     /* by place in shallow_by_z: the deep triangle that last took it (no repeats) */
static int cand_seen_room;


/* the first place in z[from, to) whose value is past v (above: or at it, when at is 0) */
static inline int first_past(const float* z, int from, int to, float v, int at) {
    while (from < to) {
        int mid = (from + to) >> 1;
        if (at ? z[mid] < v : z[mid] <= v) {
            from = mid + 1;
        } else {
            to = mid;
        }
    }
    return from;
}

static inline int box_apart(const BOX* o, const TINFO* me) {
    return o->x1 < me->x0 || o->x0 > me->x1 || o->y1 < me->y0 || o->y0 > me->y1;
}

/* the cuts of deep triangle i: shallow middles past its zlo and before its zhi, over its pixels, a hundredth
   apart at least, the first MAX_CUTS of them */
static int find_cuts(PCTX* pc, int i, float* cuts) {
    const TINFO* me = &tinfo[i];
    int ncuts = 0, j, lo = first_past(sh_z, 0, nshallow, me->zlo, 0);
    if (grid_ok) {
        /* the shallow ones within its depths scanned straight when they are few beside its cells (a big
           triangle over many cells, or a narrow band of depths); else its cells' */
        int hi = first_past(sh_z, lo, nshallow, me->zhi, 1);
        int x0 = grid_cx(me->x0), x1 = grid_cx(me->x1), y0 = grid_cy(me->y0), y1 = grid_cy(me->y1), x, y;
        if (hi - lo > (x1 - x0 + 1) * (y1 - y0 + 1) * 8) {
            int* cand = pc->cand;
            unsigned stamp = (pc->stamp += 2);
            int ncand = 0;
            for (y = y0; y <= y1; y++) {
                for (x = x0; x <= x1; x++) {
                    int c = y * GRID_X + x, e = grid_start[c + 1];
                    int k = first_past(grid_z, grid_start[c], e, me->zlo, 0);
                    for (; k < e && grid_z[k] < me->zhi; k++) {
                        int jj = grid_list[k];
                        pc->candidates++;
                        if (cand_seen[jj] == stamp || box_apart(&sh_box[jj], me)) {
                            continue;
                        }
                        cand_seen[jj] = stamp;
                        if (ncand == (int)(sizeof pc->cand / sizeof pc->cand[0])) {
                            goto whole;     /* too many: the whole list instead */
                        }
                        cand[ncand++] = jj;
                    }
                }
            }
            sort_ints(cand, ncand);
            for (j = 0; j < ncand && ncuts < MAX_CUTS; j++) {
                float z = sh_z[cand[j]];
                if (ncuts > 0 && z < cuts[ncuts - 1] * 1.01f) {
                    continue;
                }
                cuts[ncuts++] = z;
            }
            return ncuts;
        }
    }
whole:
    ncuts = 0;
    for (j = lo; j < nshallow && ncuts < MAX_CUTS; j++) {
        float z = sh_z[j];
        if (!(z < me->zhi)) {
            break;
        }
        pc->candidates++;
        if (box_apart(&sh_box[j], me) || (ncuts > 0 && z < cuts[ncuts - 1] * 1.01f)) {
            continue;
        }
        cuts[ncuts++] = z;
    }
    return ncuts;
}

static void cut_deep(PCTX* x, const RD_FRAME* f, int i) {
    const RD_TRI* t = &f->tris[RD_TRANS][i];
    float cuts[MAX_CUTS];
    PV poly[8];
    int ncuts, j, np = 3, c;
    ncuts = find_cuts(x, i, cuts);
    for (j = 0; j < 3; j++) {
        poly[j].v = t->v[j];
        poly[j].d = vdepth[vbase[RD_TRANS] + i * 3 + j];
        if (f->states[t->state].flat) {
            poly[j].v.base = t->v[2].base, poly[j].v.offset = t->v[2].offset;
        }
    }
    if (ncuts == 0) {
        emit_poly(x, poly, 3, t->state);
        return;
    }
    /* slab by slab, far to near: the part at or behind the cut goes out, the rest goes on */
    for (c = 0; c <= ncuts && np >= 3; c++) {
        PV below[8], above[8];
        int nb = 0, na = 0, k;
        if (c == ncuts || (c > 0 && cuts[c] == cuts[c - 1])) {
            if (c == ncuts) {
                emit_poly(x, poly, np, t->state);
            }
            continue;
        }
        for (k = 0; k < np; k++) {
            const PV* a = &poly[k];
            const PV* b = &poly[(k + 1) % np];
            int ina = a->v.z <= cuts[c], inb = b->v.z <= cuts[c];
            if (ina) {
                below[nb++] = *a;
            } else {
                above[na++] = *a;
            }
            if (ina != inb && nb < 8 && na < 8) {
                PV m = cut_at(a, b, cuts[c]);
                below[nb++] = m;
                above[na++] = m;
            }
        }
        if (nb >= 3) {
            emit_poly(x, below, nb, t->state);
        }
        memcpy(poly, above, sizeof(PV) * (size_t)na);
        np = na;
    }
}

static int keys_room(int n) {
    if (n <= pkey_room) {
        return 1;
    }
    free(pkey), free(pkey2), free(pidx), free(pidx2);
    pkey_room = n + n / 2;
    pkey = malloc((size_t)pkey_room * 4), pkey2 = malloc((size_t)pkey_room * 4);
    pidx = malloc((size_t)pkey_room * 4), pidx2 = malloc((size_t)pkey_room * 4);
    if (pkey == NULL || pkey2 == NULL || pidx == NULL || pidx2 == NULL) {
        pkey_room = 0;
        return 0;
    }
    return 1;
}


static void order_fix(const RD_FRAME* f);

/* triangles from..to-1 of the translucent list as pieces: a deep one cut, the rest as they are */
/* the cuts' candidates one half of the list may look at in a frame (MVC2_CUT_MOST): past them its deep triangles are
   drawn whole, sorted by their middles as the stages' are. A screen of effects (Abyss's last fall, a hyper's finish)
   gave 3800 a frame on average and up to 10.8 ms of cutting, the frame over its 16.7 ms; the others look at a few
   hundred */
static unsigned cut_most;
/* the budget only while the frames are heavy: armed for CUT_HOLD frames by a frame that took over CUT_HEAVY_US to
   prepare (at the default 333 MHz the fights' heaviest take 11 ms; Abyss's fall, 15 at 444 MHz and so about 19 here,
   for many frames), and again by each frame in which it had to stop cutting (the screen still that full); a frame
   prepared lighter thanks to it keeps it on */
#define CUT_HEAVY_US 12000u
/* or by two frames running whose preparing and the frame before's drawing (its uploads and GL) passed CUT_BUSY_US
   together: Abyss's last form under a triple hyper's finish prepared in 11.2 ms, but with 1.5 ms of uploads and 5 ms
   of GL the render thread took 17.7, and the frames fell to 30 for a second. A frame that had to stop cutting keeps it
   on only while it is still near the frame's end (CUT_KEEP_US): kept on by that alone, or at 10.5 ms, one heavy
   frame on the clock tower (11 to 13 ms there; its gears' light and shade, translucent, 800 to 1250 candidates every
   frame) held it for good, its light flickering as the pieces cut and whole took turns */
#define CUT_BUSY_US 15000u
#define CUT_KEEP_US 14000u
#define CUT_PERIOD_US 17500u        /* a period past a frame's 16.7 ms: frames late */
#define CUT_PERIOD_KEEP_US 16000u
#define CUT_HOLD 60
static int cut_hold, cut_heavy_run;
static uint64_t last_draw_us;   /* draw_frame's last, from the render loop */
static volatile int cut_capped;

static void make_pieces(PCTX* x, const RD_FRAME* f, int from, int to) {
    int i;
    unsigned most;
    if (cut_most == 0) {
        cut_most = getenv("MVC2_CUT_MOST") != NULL && atoi(getenv("MVC2_CUT_MOST")) > 0 ? (unsigned)atoi(getenv("MVC2_CUT_MOST")) : 500u;
    }
    /* every cut while the frames are light (a hyper's finish, its streaks cut against the fighters, behind them as
       they should be); the budget only after a heavy frame, the one way to keep that 60 */
    most = cut_hold > 0 ? cut_most : 0xffffffffu;
    for (i = from; i < to; i++) {
        if (!tinfo[i].drawn) {
            continue;
        }
        if (tinfo[i].deep && shallow_room && x->candidates >= most) {
            cut_capped = 1;
        }
        if (tinfo[i].deep && shallow_room && x->candidates < most) {
            int before = x->n;
            cut_deep(x, f, i);
            x->cut += x->n - before > 1;
        } else {
            PIECE* q = new_piece(x);
            if (q == NULL) {
                break;
            }
            q->t = &f->tris[RD_TRANS][i];
            q->d = &vdepth[vbase[RD_TRANS] + i * 3];
            /* a deep one left whole by the budget: sorted by its far end, so a backdrop plane reaching toward the
               camera (a hyper's finish, its streaks behind the fighters) is drawn behind the sprites, not through them */
            q->key = tinfo[i].deep ? tinfo[i].zlo : tinfo[i].zmid;
            q->zlo = tinfo[i].zlo, q->zhi = tinfo[i].zhi;
            q->adds = state_adds[q->t->state];
        }
    }
}

/* MVC2_CUTMT=0: the cuts all on the render thread */
static SceUID cut_go = -1, cut_done = -1;
static struct {
    int kind;                   /* 0 pieces from triangles from..to-1, 1 the sorted pieces (to of them) added, from the back */
    const RD_FRAME* f;
    int from, to;
} cut_job;

/* the cutting thread's own vertices and batches, for the translucent list's chunks it adds */
#define WORK_VERTS (3 * 24576)
#define WORK_BATCHES 4096
static VTX* work_v;
static BATCH* work_b;
static int work_nv, work_nb;
static VBUF vb_work;

static void add_from_back(const RD_FRAME* f, int n);
static void trans_pre(const RD_FRAME* f);
static void trans_post(const RD_FRAME* f);
/* 1 while trans_post runs on the cutting thread (job 4): its cuts then all there, none handed back to itself */
static volatile int tl_on_cut;
/* MVC2_TRANS_AWAY (on unless 0): the translucent list's steps, all of them (pre, cuts, sort, order), on the cutting
   thread while the render thread adds the opaque list; off: only pre there, the rest after on the render thread */
static int trans_away = -1;

static int cut_main(SceSize args, void* argp) {
    (void)args, (void)argp;
    for (;;) {
        sceKernelWaitSema(cut_go, 1, NULL);
        switch (cut_job.kind) {
        case 0:
            pcx[1].n = 0, pcx[1].npool = 0;
            make_pieces(&pcx[1], cut_job.f, cut_job.from, cut_job.to);
            break;
        case 1:
            add_from_back(cut_job.f, cut_job.to);
            break;
        case 2:
            trans_pre(cut_job.f);
            break;
        case 3:
            depth_work_max = depth_part(cut_job.f, cut_job.from, cut_job.to);
            break;
        case 4:
            trans_pre(cut_job.f);
            tl_on_cut = 1;
            trans_post(cut_job.f);
            tl_on_cut = 0;
            break;
        case 5:
            /* a frame just handed over, while the render thread draws the one before: its depths and its translucent
               list's steps (a hyper's finish, the screen nearly all translucent: the render thread had waited 5 ms
               for these, idle, after drawing) */
            depth_table_split(cut_job.f, 0);
            trans_pre(cut_job.f);
            tl_on_cut = 1;
            trans_post(cut_job.f);
            tl_on_cut = 0;
            break;
        }
        sceKernelSignalSema(cut_done, 1);
    }
    return 0;
}

static int cut_go_ready(void) {
    return cut_go >= 0;
}

static void cut_run(int kind, const RD_FRAME* f, int from, int to) {
    cut_job.kind = kind, cut_job.f = f, cut_job.from = from, cut_job.to = to;
    sceKernelSignalSema(cut_go, 1);
}

static void cut_wait(void) {
    sceKernelWaitSema(cut_done, 1, NULL);
}

static void cut_thread_start(void) {
    SceUID th;
    if (getenv("MVC2_CUTMT") != NULL && atoi(getenv("MVC2_CUTMT")) == 0) {
        return;
    }
    work_v = malloc(sizeof(VTX) * WORK_VERTS);
    work_b = malloc(sizeof(BATCH) * WORK_BATCHES);
    if (work_v == NULL || work_b == NULL) {
        host_log("vgl: no memory for the cutting thread: the cuts on the render thread");
        return;
    }
    vb_work = (VBUF){ work_v, &work_nv, work_b, &work_nb, WORK_VERTS, WORK_BATCHES, 0, 0, 0.0f, 0.0f };
    cut_go = sceKernelCreateSema("vgl_cut_go", 0, 0, 1, NULL);
    cut_done = sceKernelCreateSema("vgl_cut_done", 0, 0, 1, NULL);
    pcx[0].stamp = 1, pcx[1].stamp = 2;
    /* core 2, or core 0 while the game's thread (160 there) waits: the sound's frame (150, core 2) took it from its
       early job for milliseconds in heavy translucent frames, and prepare waited (up to 10 ms: 60 fps lost). Just
       under the game's priority, so the game takes core 0 back the moment it runs */
    /* 149: above the sound thread (150, the same core 2): under a hyper the render thread waited 3.5 to 4.5 ms a frame
       for its translucent steps (job 5) while the sound's 3 ms ran first, and frames came late (54 fps); the sound
       has the rest of the frame to finish in (the game waits for it only at the next) */
    th = sceKernelCreateThread("vgl_cut", cut_main, 149, 64 * 1024, 0,
                               SCE_KERNEL_CPU_MASK_USER_0 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("vgl: no cutting thread (%08X): the cuts on the render thread", th);
        cut_go = -1;
        return;
    }
    rd_vgl_watch_thread("CUT", th);
}

/*
 * A watchdog (core 2): when the render thread or the game hands over no frame for 3 s, every watched thread's state
 * (status, what it waits on, priority, core, CPU time) to DATA_DIR "hang.txt", written here at once (the log's own
 * thread may be the one held up), and to the log. Once a run.
 */
static unsigned drawing_frame_wd;
static int watchdog_main(SceSize args, void* argp) {
    unsigned last_render = 0, last_presented = 0, still = 0;
    int dumped = 0;
    (void)args, (void)argp;
    for (;;) {
        sceKernelDelayThread(500000);
        if (render_no == last_render || presented == last_presented) {
            still++;
        } else {
            still = 0;
        }
        last_render = render_no, last_presented = presented;
        if (still >= 6 && !dumped && render_no > 60) {
            static char txt[4096];
            int n = 0, i;
            SceUID fd;
            dumped = 1;
            n += snprintf(txt + n, sizeof txt - n, "held up: render frame %u, game frame %u, drawing %u, cut job %d\n",
                          render_no, presented, drawing_frame_wd, cut_job.kind);
            for (i = 0; i < nwatched && n < (int)sizeof txt - 200; i++) {
                SceKernelThreadInfo info;
                memset(&info, 0, sizeof info);
                info.size = sizeof info;
                if (sceKernelGetThreadInfo(watched[i].id, &info) < 0) {
                    n += snprintf(txt + n, sizeof txt - n, "%-6s %08X: no info\n", watched[i].name, watched[i].id);
                    continue;
                }
                n += snprintf(txt + n, sizeof txt - n,
                              "%-6s %08X %-16s status %X wait type %X on %08X prio %d core %d last %d clocks %llu\n",
                              watched[i].name, watched[i].id, info.name, info.status, info.waitType, info.waitId,
                              info.currentPriority, info.currentCpuId, info.lastExecutedCpuId,
                              (unsigned long long)info.runClocks);
            }
            fd = sceIoOpen(DATA_DIR "hang.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
            if (fd >= 0) {
                sceIoWrite(fd, txt, n);
                sceIoClose(fd);
            }
            host_log("vgl: HELD UP for 3 s:\n%s", txt);
        }
    }
    return 0;
}

static void watchdog_start(void) {
    static int started;
    SceUID th;
    if (!vita_debug || started) {
        return;
    }
    started = 1;
    th = sceKernelCreateThread("vgl_watchdog", watchdog_main, 150, 16 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th >= 0) {
        sceKernelStartThread(th, 0, NULL);
    }
}

/* trans_pre: what each triangle is (its depths, deep or shallow), the bounds and the shallow ones' index; run on
   the cutting thread while the render thread adds the opaque list. trans_post: the pieces, sorted and set right */
static int tl_ok, tl_ndeep;
static uint64_t tl_pre_us[2];   /* info, then the rest */

/* triangle i's bounds on the screen */
static inline float32x4_t tri_box(const RD_TRI* t) {
    float32x2_t a = vld1_f32(&t->v[0].x), b = vld1_f32(&t->v[1].x), c = vld1_f32(&t->v[2].x);
    return vcombine_f32(vmin_f32(vmin_f32(a, b), c), vmax_f32(vmax_f32(a, b), c));
}

/*
 * shallow_by_z: the shallow triangles that a deep one may be cut by, in the order sent; the rest can give no cut, and
 * were most of what was sorted and put in the grid (a hyper's finish: 1250 shallow ones a frame for 4 deep ones). The
 * deep ones are taken in up to NEAR_SETS sets, in the order sent (so of one model, mostly); a shallow one is kept when
 * its middle's 1/w is within a set's depths and its bounds reach the set's, find_cuts' own tests on a wider box. The
 * bounds (TINFO's) are made for the deep ones and the shallow ones kept, the only ones read.
 * With many deep ones under the cuts' budget (cut_hold) every shallow one is kept: the budget counts the candidates
 * looked at, and would stretch to more cuts in the heaviest frames.
 */
#define NEAR_SETS 8
static void near_shallow(const RD_FRAME* f, int n, int ndeep) {
    float32x4_t box[NEAR_SETS];     /* x1, y1, -x0, -y0 of each set */
    float32x2_t zr[NEAR_SETS];      /* its largest 1/w, and the least's negative */
    int i, k, nsets = 0, at = 0, per = (ndeep + NEAR_SETS - 1) / NEAR_SETS;
    int all = cut_hold > 0 && ndeep > NEAR_SETS;
    for (i = 0; i < n; i++) {
        TINFO* in = &tinfo[i];
        float32x4_t b, e;
        float32x2_t z;
        if (!in->drawn || !in->deep) {
            continue;
        }
        b = tri_box(&f->tris[RD_TRANS][i]);
        vst1q_f32(&in->x0, b);
        e = vcombine_f32(vget_high_f32(b), vneg_f32(vget_low_f32(b)));
        z = vset_lane_f32(in->zhi, vdup_n_f32(-in->zlo), 0);
        if (at++ % per == 0) {
            box[nsets] = e, zr[nsets] = z, nsets++;
        } else {
            box[nsets - 1] = vmaxq_f32(box[nsets - 1], e), zr[nsets - 1] = vmax_f32(zr[nsets - 1], z);
        }
    }
    for (i = 0; i < n; i++) {
        TINFO* in = &tinfo[i];
        float32x4_t b, e;
        float32x2_t z;
        uint32x2_t hit = vdup_n_u32(0);
        if (!in->drawn || !in->shallow) {
            continue;
        }
        if (i + 8 < n) {
            __builtin_prefetch(&f->tris[RD_TRANS][i + 8]);
            __builtin_prefetch((const char*)&f->tris[RD_TRANS][i + 8] + 64);
        }
        b = tri_box(&f->tris[RD_TRANS][i]);
        if (!all) {
            e = vcombine_f32(vget_low_f32(b), vneg_f32(vget_high_f32(b)));
            z = vset_lane_f32(in->zmid, vdup_n_f32(-in->zmid), 0);
            for (k = 0; k < nsets; k++) {
                uint32x4_t c = vcleq_f32(e, box[k]);
                uint32x2_t m = vand_u32(vand_u32(vget_low_u32(c), vget_high_u32(c)), vclt_f32(z, zr[k]));
                hit = vorr_u32(hit, vpmin_u32(m, m));
            }
            if (vget_lane_u32(hit, 0) == 0) {
                continue;
            }
        }
        vst1q_f32(&in->x0, b);
        shallow_by_z[nshallow++] = i;
    }
}

/* the four passes' counts of a radix sort by bytes in one walk, each made the places its values go to; a pass whose
   byte is one value for all is left out (go 0) */
static void radix_places(const uint32_t* key, int n, int place[4][256], int go[4]) {
    int i, pass;
    memset(place, 0, sizeof(int) * 4 * 256);
    for (i = 0; i < n; i++) {
        uint32_t k = key[i];
        place[0][k & 255]++, place[1][k >> 8 & 255]++, place[2][k >> 16 & 255]++, place[3][k >> 24]++;
    }
    for (pass = 0; pass < 4; pass++) {
        int sum = 0;
        go[pass] = n > 0 && place[pass][key[0] >> (pass * 8) & 255] != n;
        for (i = 0; go[pass] && i < 256; i++) {
            int c = place[pass][i];
            place[pass][i] = sum, sum += c;
        }
    }
}

static void trans_pre(const RD_FRAME* f) {
    int n = f->ntris[RD_TRANS], i, ndeep = 0;
    uint64_t tt0 = now_us(), tt1;
    tl_ok = 0;
    for (i = 0; i < f->nstates; i++) {
        const RD_STATE* st = &f->states[i];
        state_adds[i] = st->dst == 1 && (st->src == 0 || st->src == 1 || st->src == 4 || st->src == 5);
    }
    if (n > tinfo_room) {
        free(tinfo);
        tinfo_room = n + n / 2;
        tinfo = malloc(sizeof *tinfo * (size_t)tinfo_room);
        if (tinfo == NULL) {
            tinfo_room = 0;
            return;
        }
    }
    for (i = 0; i < n; i++) {
        const RD_TRI* t = &f->tris[RD_TRANS][i];
        TINFO* in = &tinfo[i];   /* (trans_pre)*/
        int32_t z0, z1, z2, lo, hi;
        if (i + 6 < n) {
            tri_prefetch(&f->tris[RD_TRANS][i + 6]);
        }
        in->drawn = tri_drawn(&f->states[t->state], t);
        if (!in->drawn) {
            continue;
        }
        /* (drawn: each 1/w positive, in its bits' order) */
        z0 = fbits(t->v[0].z), z1 = fbits(t->v[1].z), z2 = fbits(t->v[2].z);
        lo = z0 < z1 ? z0 : z1, hi = z0 > z1 ? z0 : z1;
        lo = z2 < lo ? z2 : lo, hi = z2 > hi ? z2 : hi;
        memcpy(&in->zlo, &lo, 4), memcpy(&in->zhi, &hi, 4);
        in->zmid = (t->v[0].z + t->v[1].z + t->v[2].z) * (1.0f / 3.0f);
        /* deep: 1/w more than doubles across it (a plane seen nearly edge on, reaching toward the near plane); a
           shallow one, whose middle cuts the deep: within a fifth (a sprite, a near-flat layer). Between the two,
           as a stage's meshes are, the middle sorts it well enough, and cutting them all costs far more */
        if (lo == hi) {
            in->deep = 0, in->shallow = 1;
            continue;
        }
        in->deep = hi > fbits(in->zlo * 2.0f);
        in->shallow = hi <= fbits(in->zlo * 1.2f);
        ndeep += in->deep;
    }
    tt1 = now_us();
    if (n > shallow_room) {
        free(shallow_by_z);
        shallow_room = n + n / 2;
        shallow_by_z = malloc(sizeof(int) * (size_t)shallow_room);
        if (shallow_by_z == NULL) {
            shallow_room = 0;
        }
    }
    nshallow = 0;
    if (shallow_room && ndeep > 0) {
        near_shallow(f, n, ndeep);
    }
    cut_stats[0] += (unsigned)ndeep, cut_stats[1] += (unsigned)nshallow;
    uint64_t ci0 = now_us();
    if (nshallow > 1) {
        /* by their middles' 1/w: a radix sort of its bits (a positive float sorts as its bits), not qsort's
           calls (a thousand shallow ones cost more than a millisecond) */
        static uint32_t *k1, *k2;
        static int *i2, room;
        int pass;
        if (nshallow > room) {
            free(k1), free(k2), free(i2);
            room = nshallow + nshallow / 2;
            k1 = malloc(sizeof *k1 * (size_t)room), k2 = malloc(sizeof *k2 * (size_t)room);
            i2 = malloc(sizeof *i2 * (size_t)room);
            if (k1 == NULL || k2 == NULL || i2 == NULL) {
                room = 0;
            }
        }
        if (room == 0) {
            qsort(shallow_by_z, (size_t)nshallow, sizeof(int), shallow_cmp);
        } else {
            uint32_t *ka = k1, *kb = k2;
            int *ia = shallow_by_z, *ib = i2;
            for (i = 0; i < nshallow; i++) {
                memcpy(&ka[i], &tinfo[ia[i]].zmid, 4);
            }
            int place[4][256], go[4];
            radix_places(ka, nshallow, place, go);
            for (pass = 0; pass < 4; pass++) {
                int *count = place[pass], sh = pass * 8;
                uint32_t* tk;
                int* ti;
                if (!go[pass]) {
                    continue;
                }
                for (i = 0; i < nshallow; i++) {
                    int at = count[ka[i] >> sh & 255]++;
                    kb[at] = ka[i];
                    ib[at] = ia[i];
                }
                tk = ka, ka = kb, kb = tk;
                ti = ia, ia = ib, ib = ti;
            }
            if (ia != shallow_by_z) {
                memcpy(shallow_by_z, ia, sizeof(int) * (size_t)nshallow);
            }
        }
    }
    if (nshallow > sh_room) {
        free(sh_z), free(sh_box);
        sh_room = nshallow + nshallow / 2;
        sh_z = malloc(sizeof(float) * (size_t)sh_room);
        sh_box = malloc(sizeof(BOX) * (size_t)sh_room);
        if (sh_z == NULL || sh_box == NULL) {
            free(sh_z), free(sh_box);
            sh_z = NULL, sh_box = NULL;
            sh_room = 0;
            nshallow = 0;   /* no cuts this frame: the middles sort them */
        }
    }
    for (i = 0; i < nshallow; i++) {
        const TINFO* o = &tinfo[shallow_by_z[i]];
        sh_z[i] = o->zmid;
        sh_box[i].x0 = o->x0, sh_box[i].y0 = o->y0, sh_box[i].x1 = o->x1, sh_box[i].y1 = o->y1;
    }
    if (cut_grid < 0) {
        cut_grid = getenv("MVC2_CUTGRID") == NULL || atoi(getenv("MVC2_CUTGRID")) != 0;
    }
    grid_ok = 0;
    if (cut_grid && ndeep > 0 && nshallow > 32) {   /* a few: the whole list is cheaper */
        if (nshallow > cand_seen_room) {
            free(cand_seen);
            cand_seen_room = nshallow + nshallow / 2;
            cand_seen = calloc((size_t)cand_seen_room, sizeof *cand_seen);
            pcx[0].stamp = 1, pcx[1].stamp = 2;
            if (cand_seen == NULL) {
                cand_seen_room = 0;
            }
        }
        if (cand_seen_room > 0) {
            grid_build();
            grid_ok = grid_room > 0;
        }
    }
    cut_us[0] += now_us() - ci0;
    tl_ndeep = ndeep;
    tl_pre_us[0] += tt1 - tt0, tl_pre_us[1] += now_us() - tt1;
    tl_ok = 1;
}

static void trans_post(const RD_FRAME* f) {
    int n = f->ntris[RD_TRANS], i, pass, ndeep = tl_ndeep, place[4][256], go[4];
    uint64_t tp0 = now_us(), tt2, tt3;
    npieces = 0;
    if (!tl_ok) {
        return;
    }
    pcx[0].n = 0, pcx[0].npool = 0;
    if (cut_go >= 0 && !tl_on_cut && ndeep >= 32 && nshallow > 0) {
        /* the second half of the deep ones (and the triangles among them) on the cutting thread */
        int half = 0, m;
        for (m = 0; m < n && half * 2 < ndeep; m++) {
            half += tinfo[m].drawn && tinfo[m].deep;
        }
        cut_job.kind = 0, cut_job.f = f, cut_job.from = m, cut_job.to = n;
        uint64_t m0 = now_us(), m1;
        sceKernelSignalSema(cut_go, 1);
        make_pieces(&pcx[0], f, 0, m);
        m1 = now_us();
        sceKernelWaitSema(cut_done, 1, NULL);
        cut_us[1] += m1 - m0, cut_us[2] += now_us() - m1;
        if (pcx[1].n > 0) {
            if (pcx[0].n + pcx[1].n > pcx[0].room) {
                int room = pcx[0].n + pcx[1].n + 1024;
                PIECE* p = realloc(pcx[0].p, sizeof *p * (size_t)room);
                if (p != NULL) {
                    pcx[0].p = p, pcx[0].room = room;
                }
            }
            if (pcx[0].n + pcx[1].n <= pcx[0].room) {
                memcpy(pcx[0].p + pcx[0].n, pcx[1].p, sizeof(PIECE) * (size_t)pcx[1].n);
                pcx[0].n += pcx[1].n;
            }
        }
        cut_stats[2] += pcx[1].candidates, cut_count += pcx[1].cut;
        pcx[1].candidates = pcx[1].cut = 0;
    } else {
        uint64_t m0 = now_us();
        make_pieces(&pcx[0], f, 0, n);
        cut_us[1] += now_us() - m0;
    }
    cut_stats[2] += pcx[0].candidates, cut_count += pcx[0].cut;
    pcx[0].candidates = pcx[0].cut = 0;
    pieces = pcx[0].p, npieces = pcx[0].n;
    tt2 = now_us();
    if (!keys_room(npieces)) {
        return;
    }
    for (i = 0; i < npieces; i++) {
        memcpy(&pkey[i], &pieces[i].key, 4);    /* a positive float sorts as its bits */
        pidx[i] = i;
    }
    /* stable: far (small 1/w) first, then as sent */
    radix_places(pkey, npieces, place, go);
    for (pass = 0; pass < 4; pass++) {
        int *count = place[pass], sh = pass * 8;
        uint32_t* tk;
        int* ti;
        if (!go[pass]) {
            continue;
        }
        for (i = 0; i < npieces; i++) {
            int at = count[pkey[i] >> sh & 255]++;
            pkey2[at] = pkey[i];
            pidx2[at] = pidx[i];
        }
        tk = pkey, pkey = pkey2, pkey2 = tk;
        ti = pidx, pidx = pidx2, pidx2 = ti;
    }
    tt3 = now_us();
    order_fix(f);
    tl_us[0] += tl_pre_us[0], tl_us[1] += tl_pre_us[1] + (tt2 - tp0), tl_us[2] += tt3 - tt2, tl_us[3] += now_us() - tt3,
        tl_us[4] += (unsigned)n;
    tl_pre_us[0] = tl_pre_us[1] = 0;
}

/*
 * The sorted pieces put right where their middles misled: a slanted piece reaching nearer than another over part of
 * its pixels has a nearer middle while lying behind it where they overlap ("Recommend !": the bubble's lower
 * triangle sorted over the text a hair in front of it). Each piece is weighed against the next ORDER_WINDOW whose
 * depths and bounds overlap its own, by both planes at the middle of the overlap, as rd_soft's pixels would; a
 * nearer one drawn first is moved after the other, unless that puts it after one it lies behind (then the other is
 * moved before it, unless that is as wrong: then they stay). Only the blended pieces are weighed, among
 * themselves: those that add (dst ONE) keep their places, their order among others that add changing nothing, and
 * weighing them too (the select screen's sphere: thousands) cost milliseconds a frame.
 */
#define ORDER_WINDOW 12
/*
 * By place in the sorted order, moved with it. The pairs weighed are mostly apart (stage 4's scenery: eleven
 * thousand a frame, a tenth overlapping), and on the Vita's A9 each float compare waits for the VFP (vmrs): about
 * 70 cycles a pair. So the pairs are first sifted with NEON, eight neighbours at a time with no flags: zlo, zhi as
 * ordered integers (oz*) and the bounds in whole pixels, truncated a pixel out so never tighter than the exact ones
 * (ox*, oy*), each in its own array; PINFO's floats are read only for the pairs that may overlap.
 */
#define ORDER_PAD 16            /* the arrays' room past the last entry: the sift reads 16 on */
typedef struct {
    float x0, y0, x1, y1;
    float px, py, pz, a, b;     /* z = pz + a (x - px) + b (y - py), made when first wanted */
    int piece;
    uint8_t moved, plane, level;    /* level: one 1/w all over (a sprite); plane 1 once made */
} PINFO;
static PINFO* pinfo;
static int16_t *ox0, *oy0, *ox1, *oy1;
static int32_t *ozlo, *ozhi;
static int* pplace;             /* the places in the sorted order the blended pieces hold, in order */
static int pinfo_room;

/* a float's bits as an integer in the same order (negative ones too) */
static inline int32_t zkey(float z) {
    int32_t b;
    memcpy(&b, &z, sizeof b);
    return b >= 0 ? b : (int32_t)(b ^ 0x7fffffff);
}

/* the bounds of the piece at place i, floats and whole pixels, in NEON (no compares) */
static void make_bounds(int i) {
    PINFO* p = &pinfo[i];
    const RD_TRI* t = pieces[p->piece].t;
    float32x2_t a = vld1_f32(&t->v[0].x), b = vld1_f32(&t->v[1].x), c = vld1_f32(&t->v[2].x);
    float32x2_t lo = vmin_f32(vmin_f32(a, b), c), hi = vmax_f32(vmax_f32(a, b), c);
    /* truncation toward zero saturates; a pixel out either way covers floor and ceil */
    int32x2_t ilo = vqsub_s32(vcvt_s32_f32(lo), vdup_n_s32(1)), ihi = vqadd_s32(vcvt_s32_f32(hi), vdup_n_s32(1));
    int16x4_t n = vqmovn_s32(vcombine_s32(ilo, ihi));
    vst1_f32(&p->x0, lo);       /* x0, y0 */
    vst1_f32(&p->x1, hi);       /* x1, y1 */
    ox0[i] = vget_lane_s16(n, 0), oy0[i] = vget_lane_s16(n, 1);
    ox1[i] = vget_lane_s16(n, 2), oy1[i] = vget_lane_s16(n, 3);
}

static void make_plane(PINFO* p) {
    const RD_TRI* t = pieces[p->piece].t;
    double ux = t->v[1].x - t->v[0].x, uy = t->v[1].y - t->v[0].y, uz = t->v[1].z - t->v[0].z;
    double vx = t->v[2].x - t->v[0].x, vy = t->v[2].y - t->v[0].y, vz = t->v[2].z - t->v[0].z;
    double det = ux * vy - uy * vx;
    p->px = t->v[0].x, p->py = t->v[0].y, p->pz = t->v[0].z;
    p->a = det != 0.0 ? (float)((uz * vy - uy * vz) / det) : 0.0f;
    p->b = det != 0.0 ? (float)((ux * vz - uz * vx) / det) : 0.0f;
    p->plane = 1;
    order_planes++;
}

/* 1: the entries at places a and b may overlap (depths and whole-pixel bounds); 0: apart */
static inline int may_overlap(int a, int b) {
    int x0 = ox0[a] > ox0[b] ? ox0[a] : ox0[b], x1 = ox1[a] < ox1[b] ? ox1[a] : ox1[b];
    int y0 = oy0[a] > oy0[b] ? oy0[a] : oy0[b], y1 = oy1[a] < oy1[b] ? oy1[a] : oy1[b];
    return (ozlo[b] <= ozhi[a]) & (ozhi[b] >= ozlo[a]) & (x0 < x1) & (y0 < y1);
}

/* the places i+1..i+16 that may overlap the one at i, as bits (bit 0: i+1), eight at a time */
static unsigned sift(int i) {
    static const uint8_t bit[8] = {1, 2, 4, 8, 16, 32, 64, 128};
    const uint8x8_t bits = vld1_u8(bit);
    int16x8_t ax0 = vdupq_n_s16(ox0[i]), ay0 = vdupq_n_s16(oy0[i]), ax1 = vdupq_n_s16(ox1[i]), ay1 = vdupq_n_s16(oy1[i]);
    int32x4_t azlo = vdupq_n_s32(ozlo[i]), azhi = vdupq_n_s32(ozhi[i]);
    unsigned mask = 0;
    int g;
    for (g = 0; g < 2; g++) {
        int j = i + 1 + g * 8;
        uint16x8_t cx = vcltq_s16(vmaxq_s16(vld1q_s16(&ox0[j]), ax0), vminq_s16(vld1q_s16(&ox1[j]), ax1));
        uint16x8_t cy = vcltq_s16(vmaxq_s16(vld1q_s16(&oy0[j]), ay0), vminq_s16(vld1q_s16(&oy1[j]), ay1));
        uint32x4_t z0 = vandq_u32(vcleq_s32(vld1q_s32(&ozlo[j]), azhi), vcgeq_s32(vld1q_s32(&ozhi[j]), azlo));
        uint32x4_t z1 = vandq_u32(vcleq_s32(vld1q_s32(&ozlo[j + 4]), azhi), vcgeq_s32(vld1q_s32(&ozhi[j + 4]), azlo));
        uint16x8_t c = vandq_u16(vandq_u16(cx, cy), vcombine_u16(vmovn_u32(z0), vmovn_u32(z1)));
        uint8x8_t m = vand_u8(vmovn_u16(c), bits);
        m = vpadd_u8(m, m), m = vpadd_u8(m, m), m = vpadd_u8(m, m);
        mask |= (unsigned)vget_lane_u8(m, 0) << (g * 8);
    }
    return mask;
}

/* 1: p lies in front of q where they overlap (by more than rounding); 0 behind, level, or apart. The exact test,
   for a pair the sift passed */
static int in_front_exact(PINFO* p, PINFO* q) {
    float x0, y0, x1, y1, cx, cy, zp, zq;
    /* two level ones: the sort by 1/w already has them right (the menu's buttons: thousands of pairs a frame) */
    if (p->level & q->level) {
        return 0;
    }
    order_checks++;
    x0 = p->x0 > q->x0 ? p->x0 : q->x0, x1 = p->x1 < q->x1 ? p->x1 : q->x1;
    y0 = p->y0 > q->y0 ? p->y0 : q->y0, y1 = p->y1 < q->y1 ? p->y1 : q->y1;
    if (x0 >= x1 || y0 >= y1) {
        return 0;
    }
    if (!p->plane) {
        make_plane(p);
    }
    if (!q->plane) {
        make_plane(q);
    }
    cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
    zp = p->pz + p->a * (cx - p->px) + p->b * (cy - p->py);
    zq = q->pz + q->a * (cx - q->px) + q->b * (cy - q->py);
    return zp > zq + zq * 1e-5f;
}

/* the entries at places a and b: a in front of b */
static int front_at(int a, int b) {
    return may_overlap(a, b) && in_front_exact(&pinfo[a], &pinfo[b]);
}

/* each array's entries at from..to-1 one place on (on 1) or at from+1..to one place back (on 0) */
#define ORDER_SHIFT(arr, from, to, on) \
    memmove(&(arr)[(from) + (on)], &(arr)[(from) + !(on)], sizeof *(arr) * (size_t)((to) - (from)))
#define ORDER_SHIFT_ALL(from, to, on) do { \
        ORDER_SHIFT(pinfo, from, to, on), ORDER_SHIFT(ox0, from, to, on), ORDER_SHIFT(oy0, from, to, on); \
        ORDER_SHIFT(ox1, from, to, on), ORDER_SHIFT(oy1, from, to, on); \
        ORDER_SHIFT(ozlo, from, to, on), ORDER_SHIFT(ozhi, from, to, on); \
    } while (0)

typedef struct {
    PINFO p;
    int16_t x0, y0, x1, y1;
    int32_t zlo, zhi;
} PKEEP;

static void keep_at(PKEEP* k, int i) {
    k->p = pinfo[i], k->x0 = ox0[i], k->y0 = oy0[i], k->x1 = ox1[i], k->y1 = oy1[i], k->zlo = ozlo[i], k->zhi = ozhi[i];
}

static void put_at(const PKEEP* k, int i) {
    pinfo[i] = k->p, ox0[i] = k->x0, oy0[i] = k->y0, ox1[i] = k->x1, oy1[i] = k->y1, ozlo[i] = k->zlo, ozhi[i] = k->zhi;
}

/* the entries at from..to-1 one place on, the one at to put at from */
static void rotate_in(int from, int to) {
    PKEEP k;
    keep_at(&k, to);
    ORDER_SHIFT_ALL(from, to, 1);
    put_at(&k, from);
}

/* the entry at from put at to, those after it one place back */
static void rotate_out(int from, int to) {
    PKEEP k;
    keep_at(&k, from);
    ORDER_SHIFT_ALL(from, to, 0);
    put_at(&k, to);
}

static void order_free(void) {
    free(pinfo), free(pplace), free(ox0), free(oy0), free(ox1), free(oy1), free(ozlo), free(ozhi);
    pinfo = NULL, pplace = NULL, ox0 = oy0 = ox1 = oy1 = NULL, ozlo = ozhi = NULL;
    pinfo_room = 0;
}

/* among the blended (not adding) pieces only, in the places they hold: those that add keep theirs */
static void order_fix(const RD_FRAME* f) {
    int i, j, k, n = 0, budget = 4096, slanted = 0;
    uint64_t t0 = now_us();
    (void)f;
    if (npieces > pinfo_room) {
        size_t room;
        order_free();
        pinfo_room = npieces + npieces / 2;
        room = (size_t)pinfo_room + ORDER_PAD;
        pinfo = malloc(sizeof *pinfo * room), pplace = malloc(sizeof(int) * room);
        ox0 = calloc(room, sizeof *ox0), oy0 = calloc(room, sizeof *oy0);
        ox1 = calloc(room, sizeof *ox1), oy1 = calloc(room, sizeof *oy1);
        ozlo = calloc(room, sizeof *ozlo), ozhi = calloc(room, sizeof *ozhi);
        if (!pinfo || !pplace || !ox0 || !oy0 || !ox1 || !oy1 || !ozlo || !ozhi) {
            order_free();
            return;
        }
    }
    for (i = 0; i < npieces; i++) {
        const PIECE* q = &pieces[pidx[i]];
        if (i + 8 < npieces) {
            __builtin_prefetch(&pieces[pidx[i + 8]]);
        }
        if (!q->adds) {
            PINFO* p = &pinfo[n];
            ozlo[n] = zkey(q->zlo), ozhi[n] = zkey(q->zhi);
            p->piece = pidx[i];
            p->moved = p->plane = 0;
            p->level = ozlo[n] == ozhi[n];
            slanted += !p->level;
            pplace[n++] = i;
        }
    }
    if (slanted == 0) {         /* all level: the sort has them right, in_front_exact would pass over every pair */
        order_adds += (unsigned)(npieces - n);
        order_init_us += now_us() - t0;
        order_us += now_us() - t0;
        return;
    }
    for (i = 0; i < n; i++) {
        if (i + 4 < n) {
            const RD_TRI* t = pieces[pinfo[i + 4].piece].t;
            __builtin_prefetch(t);
            __builtin_prefetch((const char*)t + 64);
        }
        make_bounds(i);
    }
    order_adds += (unsigned)(npieces - n);
    order_init_us += now_us() - t0;
    for (i = 0; i < n - 1 && budget > 0; i++) {
        PINFO* p = &pinfo[i];
        int end = i + ORDER_WINDOW < n - 1 ? i + ORDER_WINDOW : n - 1;
        unsigned mask = sift(i) & ((1u << (end - i)) - 1u);   /* bit b: place i + 1 + b, up to end */
        while (mask != 0) {
            PINFO* q;
            int ok;
            j = i + 1 + __builtin_ctz(mask);
            mask &= mask - 1u;
            q = &pinfo[j];
            if (!in_front_exact(p, q)) {
                continue;
            }
            if (p->moved >= 3 || --budget <= 0) {
                break;
            }
            /* p after q: not past one between that p lies behind */
            for (ok = 1, k = i + 1; k < j && ok; k++) {
                ok = !front_at(k, i);
            }
            if (ok) {
                p->moved++;
                rotate_out(i, j);
                order_moves++;
                i--;            /* the one now at i weighed in its turn */
                break;
            }
            /* or q before p: not before one between that lies behind q */
            for (ok = 1, k = i + 1; k < j && ok; k++) {
                ok = !front_at(j, k);
            }
            if (ok) {
                q->moved++;
                rotate_in(i, j);
                order_moves++;
                i--;
                break;
            }
        }
    }
    for (i = 0; i < n; i++) {
        pidx[pplace[i]] = pinfo[i].piece;
    }
    order_us += now_us() - t0;
}

/* everything the drawing needs, out of the handed-over frame, which can then go back to the game */
/* the sorted translucent pieces from..to-1 added (pidx's order) */
static void add_pieces(VBUF* o, const RD_FRAME* f, int from, int to) {
    int i;
    for (i = from; i < to; i++) {
        const PIECE* q = &pieces[pidx[i]];
        /* sorted, the pieces are read in no order: their triangles fetched a few ahead (each a cache miss) */
        if (i + 8 < to) {
            __builtin_prefetch(&pieces[pidx[i + 8]]);
        }
        if (i + 4 < to) {
            const PIECE* r = &pieces[pidx[i + 4]];
            tri_prefetch(r->t);
            __builtin_prefetch(r->d);
        }
        add_tri_v(o, f, RD_TRANS, q->t, q->d);
    }
}

/*
 * The pieces added by both threads, ADD_CHUNK at a time: the render thread takes the chunks from the front, straight
 * into the frame's arrays, the cutting thread those from the back, into its own, until they meet; then its chunks are
 * appended in order. The vertices and batches are those one thread would have made. (Halved beforehand, the render
 * thread stood waiting whenever the sound's frame held the cutting thread up on core 2: 8 ms in a hyper's finish. Now
 * it waits for one chunk at most.)
 */
#define ADD_CHUNK 128
#define ADD_CHUNKS 1024         /* more pieces than these hold: the rest by the render thread alone */
#define ADD_MOST (5 * 3)        /* a triangle's most vertices, cut to the guard band */
static volatile uint32_t add_left;      /* the chunks not taken: from the low half's to before the high half's */
static struct {
    int v, nv, b, nb;           /* the chunk's vertices and batches in the cutting thread's arrays */
} add_chunk[ADD_CHUNKS];

/* the next chunk from the front or the back; -1: none is left */
static int add_take(int back) {
    for (;;) {
        uint32_t was = __atomic_load_n(&add_left, __ATOMIC_ACQUIRE), lo = was & 0xffff, hi = was >> 16;
        if (lo >= hi) {
            return -1;
        }
        if (__sync_bool_compare_and_swap(&add_left, was, back ? lo | (hi - 1) << 16 : (lo + 1) | hi << 16)) {
            return (int)(back ? hi - 1 : lo);
        }
    }
}

/* the cutting thread's part (job 1) */
static void add_from_back(const RD_FRAME* f, int n) {
    int c;
    work_nv = work_nb = 0;
    vb_work.st_batch = 0;
    /* (a chunk is taken only with room for all it can make) */
    while (work_nv + ADD_CHUNK * ADD_MOST <= WORK_VERTS && work_nb + ADD_CHUNK <= WORK_BATCHES && (c = add_take(1)) >= 0) {
        int to = (c + 1) * ADD_CHUNK;
        vb_work.first_b = work_nb;      /* its first batch its own: the one before is of the chunk after it */
        add_chunk[c].v = work_nv, add_chunk[c].b = work_nb;
        add_pieces(&vb_work, f, c * ADD_CHUNK, to < n ? to : n);
        add_chunk[c].nv = work_nv - add_chunk[c].v, add_chunk[c].nb = work_nb - add_chunk[c].b;
    }
}

/* a chunk of the cutting thread's after the frame's: its first batch joined to the frame's last when of one state */
static void add_append(int c) {
    const VTX* v = work_v + add_chunk[c].v;
    const BATCH* b = work_b + add_chunk[c].b;
    int nv = add_chunk[c].nv, nb = add_chunk[c].nb, k = 0, move = nverts - add_chunk[c].v;
    if (nv == 0 || nverts + nv > vb_main.vmax || nbatches + nb > MAX_BATCHES) {
        return;
    }
    memcpy(verts + nverts, v, sizeof(VTX) * (size_t)nv);
    nverts += nv;
    if (nbatches > 0) {
        BATCH* last = &batches[nbatches - 1];
        if (last->tl == 0 && last->list == b->list && rd_same_state(&last->s, &b->s)) {
            last->count += b->count;        /* its vertices follow on */
            last->clamp |= b->clamp, last->offs |= b->offs;
            k = 1;
        }
    }
    for (; k < nb; k++) {
        batches[nbatches] = b[k];
        batches[nbatches].first += move;
        nbatches++;
    }
}

static void add_shared(const RD_FRAME* f, int n) {
    int chunks = (n + ADD_CHUNK - 1) / ADD_CHUNK, shared = chunks < ADD_CHUNKS ? chunks : ADD_CHUNKS, c, mine = 0;
    uint64_t w0;
    add_left = (uint32_t)shared << 16;
    cut_run(1, f, 0, n);
    while ((c = add_take(0)) >= 0) {
        int to = (c + 1) * ADD_CHUNK;
        add_pieces(&vb_main, f, c * ADD_CHUNK, to < n ? to : n);
        mine = c + 1;
    }
    w0 = now_us();
    cut_wait();
    add_wait_us += now_us() - w0, add_mine += (unsigned)mine, add_all += (unsigned)shared;
    for (c = mine; c < shared; c++) {
        add_append(c);
    }
    vb_main.st_batch = 0;
    if (shared * ADD_CHUNK < n) {
        add_pieces(&vb_main, f, shared * ADD_CHUNK, n);
    }
}

static void vring_next(void);

/* ASPECT_RATIO=WIDE: a stage's sky is a plane facing the camera far behind everything (a quad at one 1/w, far below
   any model's), made as wide as the 4:3 screen and a little more: the wider screen showed the background colour past
   its side. Those far level triangles of the opaque list, taken together, stretched across about their middle until
   they reach the wide screen's sides; a far plane, so the stretch shows as no more than a slightly wider sky */
#define BACKDROP_Z 0.0001f      /* 1/w: farther than 10000 */
/* a triangle of the far sky: farther than BACKDROP_Z, its corners at about one depth (to within 3%: a sky plane can
   lean a little, stage 0's by 1% across the screen) */
static int far_level(const RD_TRI* t) {
    float z = t->v[0].z, e = z * 0.03f;
    return z > 0.0f && z < BACKDROP_Z && fabsf(t->v[1].z - z) <= e && fabsf(t->v[2].z - z) <= e;
}
static void wide_backdrop(const RD_FRAME* cf) {
    enum { LAYERS = 8, FAR_MAX = 512 };
    static int logged, last_n;
    static uint16_t far_i[FAR_MAX];
    static uint8_t far_m[FAR_MAX];
    struct { float z, lo, hi, c, k; int n, state; } ly[LAYERS];
    RD_FRAME* f = (RD_FRAME*)cf;    /* the frame is the render thread's now */
    RD_TRI* tris = f->tris[RD_OPAQUE];
    float need_lo = game_x0 - 2.0f, need_hi = game_x0 + game_w + 2.0f;
    int i, j, m, nl = 0, n = 0, any = 0, ntris = f->ntris[RD_OPAQUE];
    if (aspect_mode != ASPECT_WIDE) {
        return;
    }
    /* the far level triangles by their state and depth: each plane its own layer (stage 13's sky and the plain band
       under it, 1% apart, apart); one walk, the few found kept for the stretch */
    for (i = 0; i < ntris; i++) {
        const RD_TRI* t = &tris[i];
        float z = t->v[0].z;
        if (!(z < BACKDROP_Z) || !far_level(t)) {
            continue;
        }
        for (m = 0; m < nl && (fabsf(ly[m].z - z) > ly[m].z * 0.03f || (ly[m].state != t->state &&
                                            !rd_same_state(&f->states[ly[m].state], &f->states[t->state]))); m++) {
        }
        if (m == nl) {
            if (nl == LAYERS) {
                continue;
            }
            ly[nl].z = z, ly[nl].lo = 1e9f, ly[nl].hi = -1e9f, ly[nl].n = 0, ly[nl].k = 1.0f, ly[nl].state = t->state;
            nl++;
        }
        for (j = 0; j < 3; j++) {
            ly[m].lo = t->v[j].x < ly[m].lo ? t->v[j].x : ly[m].lo;
            ly[m].hi = t->v[j].x > ly[m].hi ? t->v[j].x : ly[m].hi;
        }
        ly[m].n++;
        if (n < FAR_MAX) {
            far_i[n] = (uint16_t)i, far_m[n] = (uint8_t)m;
            n++;
        }
    }
    /* only a plane that already spans the 4:3 screen (far things of their own, a moon, some far pieces, are left) */
    for (m = 0; m < nl; m++) {
        float lo = ly[m].lo, hi = ly[m].hi, c = 0.5f * (lo + hi), k, k2;
        if (ly[m].n > 64 || lo > 40.0f || hi < 600.0f || (lo <= need_lo && hi >= need_hi)) {
            continue;
        }
        k = lo > need_lo && c > lo ? (c - need_lo) / (c - lo) : 1.0f;     /* short of the left side */
        k2 = hi < need_hi && hi > c ? (need_hi - c) / (hi - c) : 1.0f;    /* short of the right */
        k = k2 > k ? k2 : k;
        ly[m].k = k > 1.25f ? 1.25f : k;
        ly[m].c = c;
        any = 1;
    }
    if (vita_debug && n != last_n && n >= 2 && logged < 40) {     /* each new set of far layers, taken or not */
        logged++;
        for (m = 0; m < nl; m++) {
            if (ly[m].n >= 2) {
                host_log("vgl: far layer %d: %d triangles at 1/w %.7f, x %.1f..%.1f: stretched %.3f", m, ly[m].n,
                         ly[m].z, ly[m].lo, ly[m].hi, ly[m].k);
            }
        }
    }
    last_n = n;
    for (i = 0; any && i < n; i++) {
        RD_TRI* t = &tris[far_i[i]];
        m = far_m[i];
        if (ly[m].k != 1.0f) {
            for (j = 0; j < 3; j++) {
                t->v[j].x = ly[m].c + (t->v[j].x - ly[m].c) * ly[m].k;
            }
        }
    }
}

/* ASPECT_RATIO=WIDE, a stage added only (mods/stages: pictures made for the 4:3 slot): at a wall the wide screen shows
   past a far layer's end (the WIDE camera stops w sooner, and a far layer moves less than the camera), where the stage
   has only its background colour or a plain untextured quad (Suzaku Castle's blue bars), or the picture's own
   padding of one colour. Each layer of the fight stage's textured triangles facing the camera (corners within 1% of one
   depth, across half the screen), in each list (Suzaku Castle's pictures are translucent), whose picture ends in the
   wide margin is continued past that end by its own edge mirrored about it: on its depths, a hair nearer (over its
   padding), the copy cut at the end so that only the padding or nothing is covered. Rigid with the layer, nothing
   stretched (wide-no-scene-warp). Made at the frame's hand-over, in the frame's own lists, so the translucent list's
   sorting takes the copies as any triangle. The disc's stages fill the margins of their own. (A layer's lower edge
   mirrored down the same way, for lines opening under it in a jump, drew Concrete Rooftop's pipe again on the floor
   behind it: not done) */
extern int host_stage_added_on(void);
#pragma weak host_stage_added_on
static int mirror_on = -1;              /* MVC2_WIDE_MIRROR=0: none */
static int mirror_dbg;                  /* MVC2_MIRROR_LOG: each list's stage layers, every 2 s */
static unsigned mirror_logged;

/* a triangle facing the camera: its corners at one depth to within 1% (a far picture may lean a little: stage 09's
   Red Thirst's sky) */
static inline int facing(const RD_TRI* t) {
    float z = t->v[0].z, e = z * 0.01f;
    return z > 0.0f && fabsf(t->v[1].z - z) <= e && fabsf(t->v[2].z - z) <= e;
}

/* a texel's colour as 5-6-5-ish channels (palette indices as they are: one index, one colour) */
static inline void texel_rgb(const RD_TEXTURE* t, int i, int* c) {
    if (t->format == RD_PAL4 || t->format == RD_PAL8) {
        c[0] = ((const uint8_t*)t->texels)[i], c[1] = c[2] = 0;
        return;
    }
    {
        uint16_t v = ((const uint16_t*)t->texels)[i];
        if (t->format == RD_RGB565) {
            c[0] = v >> 11, c[1] = (v >> 6) & 31, c[2] = v & 31;
        } else if (t->format == RD_ARGB4444) {
            c[0] = (v >> 7) & 30, c[1] = (v >> 3) & 30, c[2] = (v << 1) & 30;
        } else {
            c[0] = (v >> 10) & 31, c[1] = (v >> 5) & 31, c[2] = v & 31;
        }
    }
}

/* a picture's flat edge: from column col on, toward dir, the columns the same as the next one in rows r0..r1 (each row
   one colour across them: one colour's padding, black, white or the sky's own blue as Suzaku Castle's, or a band
   of a colour a row, Honda Bath House's purple gradient); the steps counted (0: none), found once a texture's piece
   (by its texels, serial and the piece's rows) */
typedef struct {
    const void* texels;
    uint32_t serial;
    int16_t col, dir, r0, r1, limit, run;
} FLATRUN;
static FLATRUN flatruns[64];
static int flat_next;

static int flat_run(const RD_TEXTURE* t, int col, int dir, int r0, int r1, int limit) {
    FLATRUN* e;
    int k, n, y, a[3], b[3], tol = t->format == RD_PAL4 || t->format == RD_PAL8 ? 0 : 2;
    for (k = 0; k < 64; k++) {
        e = &flatruns[k];
        if (e->texels == t->texels && e->serial == t->serial && e->col == col && e->dir == dir && e->r0 == r0 &&
            e->r1 == r1 && e->limit == limit) {
            return e->run;
        }
    }
    for (n = 0; n < limit; n++) {
        /* nine rows in ten the same at least (a piece of the picture over the band at its foot: Honda Bath House's) */
        int x0 = col + n * dir, x1 = x0 + dir, odd = 0, most = (r1 - r0 + 1) / 10;
        if (x1 < 0 || x1 >= t->width) {
            break;
        }
        for (y = r0; y <= r1 && odd <= most; y++) {
            texel_rgb(t, y * t->width + x0, a);
            texel_rgb(t, y * t->width + x1, b);
            odd += abs(a[0] - b[0]) > tol || abs(a[1] - b[1]) > tol || abs(a[2] - b[2]) > tol;
        }
        if (odd > most) {
            break;
        }
    }
    e = &flatruns[flat_next], flat_next = (flat_next + 1) & 63;
    e->texels = t->texels, e->serial = t->serial, e->col = (int16_t)col, e->dir = (int16_t)dir;
    e->r0 = (int16_t)r0, e->r1 = (int16_t)r1, e->limit = (int16_t)limit, e->run = (int16_t)n;
    if (vita_debug && n >= 2 && mirror_logged < 48 && (mirror_logged++, 1)) {
        host_log("vgl: WIDE, a stage added: a %dx%d picture's flat edge, %d columns from column %d %s (rows %d..%d)",
                 t->width, t->height, n + 1, col, dir > 0 ? "right" : "left", r0, r1);
    }
    return n;
}

/* most of a texture's column opaque in rows r0..r1 (the palettes' alpha unknown here: not) */
static int column_opaque(const RD_TEXTURE* t, int col, int r0, int r1) {
    FLATRUN* e;
    int y, k, n = 0;
    for (k = 0; k < 64; k++) {      /* found once a texture's piece, as its flat edges (dir 0) */
        e = &flatruns[k];
        if (e->texels == t->texels && e->serial == t->serial && e->col == col && e->dir == 0 && e->r0 == r0 && e->r1 == r1) {
            return e->run;
        }
    }
    for (y = r0; y <= r1; y++) {
        uint16_t v = ((const uint16_t*)t->texels)[y * t->width + col];
        if (t->format == RD_PAL4 || t->format == RD_PAL8) {
            return 0;
        }
        n += t->format == RD_RGB565 || (t->format == RD_ARGB4444 ? (v >> 12) >= 8 : (v >> 15) != 0);
    }
    e = &flatruns[flat_next], flat_next = (flat_next + 1) & 63;
    e->texels = t->texels, e->serial = t->serial, e->col = (int16_t)col, e->dir = 0;
    e->r0 = (int16_t)r0, e->r1 = (int16_t)r1, e->limit = 0, e->run = (int16_t)(n * 2 > r1 - r0 + 1);
    return e->run;
}

/* where a triangle's picture lies on the screen, its flat edges left out: x0..x1 (its own x range when it has no
   picture facing us, or its u runs past the texture). cut0 / cut1: that end the texture's own edge (u 0 or 1), the
   picture cut there, not ended by an edge of its own. Only by the screen's sides (the rest as they are) */
static void content_x(const RD_FRAME* f, const RD_TRI* t, float* x0, float* x1, int* cut0, int* cut1) {
    const RD_STATE* st = &f->states[t->state];
    const RD_TEXTURE* tx = st->tex;
    const RD_VTX *a = &t->v[0], *b = &t->v[1], *c = &t->v[2];
    float lo = fminf(a->x, fminf(b->x, c->x)), hi = fmaxf(a->x, fmaxf(b->x, c->x)), area, dux, duy, umin, umax, vmin, vmax;
    int e, W, H, r0, r1, limit, edge[2] = { 0, 0 };
    (void)edge;
    float eu[2] = { 0.0f, 0.0f };
    *x0 = lo, *x1 = hi, *cut0 = *cut1 = 0;
    umin = fminf(a->u, fminf(b->u, c->u)), umax = fmaxf(a->u, fmaxf(b->u, c->u));
    if (tx == NULL || tx->texels == NULL || tx->width < 8 || umin < -0.001f || umax > 1.001f || (lo > 1.0f && hi < RD_WIDTH - 1.0f)) {
        return;
    }
    W = tx->width, H = tx->height;
    vmin = fminf(a->v, fminf(b->v, c->v)), vmax = fmaxf(a->v, fmaxf(b->v, c->v));
    r0 = (int)(vmin * H + 0.5f), r1 = (int)(vmax * H - 0.5f);
    r0 = r0 < 0 ? 0 : r0 >= H ? H - 1 : r0;
    r1 = r1 < r0 ? r0 : r1 >= H ? H - 1 : r1;
    /* each end's u (its corners'), whether it is the texture's own edge (u 0 or 1), and whether the picture is still
       opaque there: cut short (Onslaught's ship, its model ending in the wide margin where its picture goes on), not
       ended by a clear edge of its own */
    for (e = 0; e < 2; e++) {
        int k, at = 0, col;
        for (k = 0; k < 3; k++) {
            if (fabsf(t->v[k].x - (e ? hi : lo)) < 0.5f) {
                at++, eu[e] += t->v[k].u;
                edge[e] += t->v[k].u < 0.002f || t->v[k].u > 0.998f;
            }
        }
        eu[e] /= at, edge[e] = edge[e] == at;
        col = (int)(eu[e] * W);
        col = col < 0 ? 0 : col >= W ? W - 1 : col;
        *(e ? cut1 : cut0) = column_opaque(tx, col, r0, r1);
    }
    area = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (area == 0.0f) {
        return;
    }
    dux = ((b->u - a->u) * (c->y - a->y) - (c->u - a->u) * (b->y - a->y)) / area;
    duy = ((c->u - a->u) * (b->x - a->x) - (b->u - a->u) * (c->x - a->x)) / area;
    if (fabsf(dux) < 1e-7f || fabsf(duy) > fabsf(dux) * 0.01f) {    /* u along x alone (a picture facing us) */
        return;
    }
    limit = (int)((umax - umin) * W / 3.0f);
    for (e = 0; e < 2; e++) {
        float x = e ? hi : lo, u = a->u + (x - a->x) * dux;     /* the u at that end */
        int dir = (dux > 0.0f) == (e == 0) ? 1 : -1;            /* inward, in the texture */
        int col = (int)(u * W - (dir > 0 ? -0.5f : 0.5f)), n;
        if ((e == 0 && lo > 1.0f) || (e == 1 && hi < RD_WIDTH - 1.0f)) {
            continue;
        }
        col = col < 0 ? 0 : col >= W ? W - 1 : col;
        n = limit >= 2 ? flat_run(tx, col, dir, r0, r1, limit) : 0;
        {
            /* the content from the first column past the flat ones, past the end's own column at least: a border's
               column (Honda Bath House's purple), or the texture's edge column blended by the filter with the far
               side's (Greedia's cliffs, dark), drawn twice by the mirror was a line. Not past the 4:3 screen's side:
               a sky of one colour a row (Greedia's) is all flat, and its end in the margin is still to be continued */
            float uc, xc;
            n = n >= 2 ? n : 0;
            uc = dir > 0 ? (float)(col + n + 1) / W : (float)(col - n) / W;
            xc = a->x + (uc - a->u) / dux;
            if (e == 0) {
                *x0 = fmaxf(lo, fminf(fminf(hi, xc), fmaxf(lo, 1.0f)));
            } else {
                *x1 = fminf(hi, fmaxf(fmaxf(lo, xc), fminf(hi, RD_WIDTH - 1.0f)));
            }
            if (n >= 2) {
                *(e ? cut1 : cut0) = 0;     /* a flat edge: padding, not a cut */
            }
        }
    }
}

/* t mirrored about the line x = ax + bz on the screen (z its 1/w: a line of the world's at one x, seen in perspective;
   b 0 for a picture facing us), cut to the side past it (side -1: left of it, 1: right), appended to list l. A corner's
   mirror is the projection of the world's point mirrored about that line's plane, so the copy is the stage's own
   surface folded over at its end: rigid, at its depths, a hair nearer (over the padding or the background) */
static void mirror_append(RD_FRAME* f, int l, const RD_TRI* t, float ax, float bz, float side) {
    RD_VTX m[3], p[4];
    int k, n = 0;
    /* the copy's winding turned back (corners 1 and 2 swapped), as a cull keeps it */
    m[0] = t->v[0], m[1] = t->v[2], m[2] = t->v[1];
    for (k = 0; k < 3; k++) {
        m[k].x = 2.0f * (ax + bz * m[k].z) - m[k].x;
    }
    /* cut at the line, its corners' u, v, depths and colours along its edges (all of them affine on the screen) */
    for (k = 0; k < 3; k++) {
        const RD_VTX *a = &m[k], *b = &m[(k + 1) % 3];
        float sa = (a->x - ax - bz * a->z) * side, sb = (b->x - ax - bz * b->z) * side;
        if (sa >= 0.0f) {
            p[n++] = *a;
        }
        if ((sa >= 0.0f) != (sb >= 0.0f) && n < 4) {
            float q = sa / (sa - sb);
            p[n] = *a;
            p[n].x = a->x + (b->x - a->x) * q, p[n].y = a->y + (b->y - a->y) * q;
            p[n].z = a->z + (b->z - a->z) * q;
            p[n].u = a->u + (b->u - a->u) * q, p[n].v = a->v + (b->v - a->v) * q;
            n++;
        }
    }
    for (k = 0; k < n; k++) {
        p[k].z *= 1.0002f;      /* a hair nearer: over the layer's padding at its own depth */
    }
    for (k = 1; k + 1 < n && f->ntris[l] < f->room[l]; k++) {
        RD_TRI* o = &f->tris[l][f->ntris[l]++];
        *o = *t;
        o->share = 0;
        o->v[0] = p[0], o->v[1] = p[k], o->v[2] = p[k + 1];
    }
}

int rd_mirror_dump;     /* pc_guest.c (the test builds' pictures): the next frame's stage triangles by the sides logged */

static void mirror_dump(const RD_FRAME* f) {
    int l, i, n = 0;
    host_log("mirror dump: frame %u, game x %.1f..%.1f", presented, game_x0, game_x0 + game_w);
    for (l = 0; l < RD_LISTS; l++) {
        for (i = 0; i < f->ntris[l] && n < 400; i++) {
            const RD_TRI* t = &f->tris[l][i];
            const RD_TEXTURE* tx = f->states[t->state].tex;
            float lo = fminf(t->v[0].x, fminf(t->v[1].x, t->v[2].x)), hi = fmaxf(t->v[0].x, fmaxf(t->v[1].x, t->v[2].x));
            float yl = fminf(t->v[0].y, fminf(t->v[1].y, t->v[2].y)), yh = fmaxf(t->v[0].y, fmaxf(t->v[1].y, t->v[2].y));
            float x0, x1;
            int c0, c1;
            if (!(t->stays & 4) || (lo > 40.0f && hi < 600.0f)) {
                continue;
            }
            content_x(f, t, &x0, &x1, &c0, &c1);
            n++;
            host_log("mirror dump: l%d #%d %s%s 1/w %.6f x %.1f..%.1f (c %.1f..%.1f%s%s) y %.1f..%.1f u %.3f..%.3f "
                     "tex %dx%d f%d col %08X", l, i, tx ? "T" : "-", facing(t) ? "F" : "-", t->v[0].z, lo, hi, x0, x1,
                     c0 ? " cut0" : "", c1 ? " cut1" : "", yl, yh,
                     fminf(t->v[0].u, fminf(t->v[1].u, t->v[2].u)), fmaxf(t->v[0].u, fmaxf(t->v[1].u, t->v[2].u)),
                     tx ? tx->width : 0, tx ? tx->height : 0, tx ? (int)tx->format : -1, (unsigned)t->v[0].base);
        }
    }
}

/* a plane of the stage's not facing us (a floor seen in perspective, Suzaku Castle's: its far rows ending short of
   the wide screen's corners), its picture's end a line of the world's (its corners at one u there, as a texture's
   edge): that line on the screen fitted as x = a + bz, and the plane folded over it past its end */
static void mirror_planes(RD_FRAME* f, int l, float need_lo, float need_hi) {
    enum { GROUPS = 8 };
    const RD_TEXTURE* g[GROUPS];
    int ng = 0, i, k, m, e, ntris = f->ntris[l];
    const RD_TRI* tris = f->tris[l];
    for (i = 0; i < ntris; i++) {
        const RD_TRI* t = &tris[i];
        const RD_TEXTURE* tx = f->states[t->state].tex;
        if (!(t->stays & 4) || tx == NULL || facing(t)) {
            continue;
        }
        for (m = 0; m < ng && g[m] != tx; m++) {
        }
        if (m == ng && ng < GROUPS) {
            g[ng++] = tx;
        }
    }
    for (m = 0; m < ng; m++) {
        for (e = 0; e < 2; e++) {
            /* the end: the corner farthest that way, and every corner at its u */
            float ex = e ? -1e9f : 1e9f, eu = 0.0f, sz = 0, sx = 0, szz = 0, szx = 0, zl = 1e9f, zh = -1e9f, ax, bz, gap = 0;
            int nv = 0, ok = 1, in = 0, ntex = 0;
            for (i = 0; i < ntris; i++) {
                const RD_TRI* t = &tris[i];
                if (!(t->stays & 4) || f->states[t->state].tex != g[m] || facing(t)) {
                    continue;
                }
                ntex++;
                for (k = 0; k < 3; k++) {
                    if (t->v[k].u < -0.001f || t->v[k].u > 1.001f) {
                        ok = 0;
                    }
                    if (e ? t->v[k].x > ex : t->v[k].x < ex) {
                        ex = t->v[k].x, eu = t->v[k].u;
                    }
                }
            }
            if (!ok || ntex < 2 || (e ? ex < RD_WIDTH - 1.0f : ex > 1.0f)) {
                continue;
            }
            for (i = 0; i < ntris; i++) {
                const RD_TRI* t = &tris[i];
                if (!(t->stays & 4) || f->states[t->state].tex != g[m] || facing(t)) {
                    continue;
                }
                for (k = 0; k < 3; k++) {
                    const RD_VTX* v = &t->v[k];
                    if (fabsf(v->u - eu) > 0.002f) {
                        continue;
                    }
                    nv++, sz += v->z, sx += v->x, szz += v->z * v->z, szx += v->z * v->x;
                    zl = fminf(zl, v->z), zh = fmaxf(zh, v->z);
                    if (e ? v->x < RD_WIDTH - 1.0f : v->x > 1.0f) {
                        ok = 0;             /* the end seen on the 4:3 screen too: the stage's own */
                    }
                    if (e ? v->x < need_hi : v->x > need_lo) {
                        in = 1;             /* the end on the wide screen */
                    }
                }
            }
            if (!ok || !in || nv < 3 || zh - zl < zh * 0.01f) {
                continue;
            }
            bz = (nv * szx - sz * sx) / (nv * szz - sz * sz);
            ax = (sx - bz * sz) / nv;
            /* every corner at that u on the line (to 2 pixels), the gap's widest */
            for (i = 0; i < ntris && ok; i++) {
                const RD_TRI* t = &tris[i];
                if (!(t->stays & 4) || f->states[t->state].tex != g[m] || facing(t)) {
                    continue;
                }
                for (k = 0; k < 3; k++) {
                    const RD_VTX* v = &t->v[k];
                    if (fabsf(v->u - eu) <= 0.002f) {
                        float ln = ax + bz * v->z;
                        ok &= fabsf(v->x - ln) <= 2.0f;
                        gap = fmaxf(gap, e ? need_hi - ln : ln - need_lo);
                    }
                }
            }
            if (!ok || gap <= 0.0f) {
                continue;
            }
            if (vita_debug && mirror_logged < 48 && (mirror_logged++, 1)) {
                host_log("vgl: WIDE, a stage added: a plane in list %d (%dx%d picture) ends on the wide screen at x %.1f "
                         "+ %.1f z (%d corners, 1/w %.6f..%.6f): folded over its %s end", l, g[m]->width, g[m]->height,
                         ax, bz, nv, zl, zh, e ? "right" : "left");
            }
            ax += e ? -1.0f : 1.0f;     /* a pixel in: no crack at the fold */
            for (i = 0; i < ntris; i++) {
                const RD_TRI* t = &tris[i];
                float dmin = 1e9f;
                if (!(t->stays & 4) || f->states[t->state].tex != g[m] || facing(t)) {
                    continue;
                }
                for (k = 0; k < 3; k++) {
                    float d = (t->v[k].x - ax - bz * t->v[k].z) * (e ? -1.0f : 1.0f);
                    dmin = fminf(dmin, d);
                }
                if (dmin < gap + 2.0f) {
                    mirror_append(f, l, t, ax, bz, e ? 1.0f : -1.0f);
                }
            }
        }
    }
}

static void wide_mirror(RD_FRAME* f) {
    enum { LAYERS = 24 };
    struct { float z, lo, hi; int n, tex, cut_lo, cut_hi; } ly[LAYERS];
    float need_lo = game_x0 - 1.0f, need_hi = game_x0 + game_w + 1.0f;
    int i, l, m;
    if (mirror_on < 0) {
        /* off: a mirrored copy scrolls against the camera (the stage seemed to move on its own); the stages added
           are widened in the world as the disc's are (scr.c's scr_wide_stage). MVC2_WIDE_MIRROR=1 for a comparison */
        mirror_on = getenv("MVC2_WIDE_MIRROR") != NULL && atoi(getenv("MVC2_WIDE_MIRROR")) != 0;
        mirror_dbg = getenv("MVC2_MIRROR_LOG") != NULL;
    }
    if (rd_mirror_dump) {     /* the test pictures' frame (pc_guest.c): the stage's triangles by the sides logged */
        rd_mirror_dump = 0;
        mirror_dump(f);
    }
    if (aspect_mode != ASPECT_WIDE || !mirror_on || host_stage_added_on == NULL || !host_stage_added_on()) {
        return;
    }
    for (l = 0; l < RD_LISTS; l++) {
        const RD_TRI* tris = f->tris[l];
        int nl = 0, ntris = f->ntris[l];
        /* the layers facing us: by depth, textured or not (an untextured band apart from the pictures by it:
           Onslaught's horizon, a gradient of plain quads ending short of the side) */
        for (i = 0; i < ntris; i++) {
            const RD_TRI* t = &tris[i];
            float z = t->v[0].z, x0, x1;
            int tex = f->states[t->state].tex != NULL, c0, c1;
            if (!(t->stays & 4) || !facing(t)) {
                continue;
            }
            for (m = 0; m < nl && (ly[m].tex != tex || fabsf(ly[m].z - z) > ly[m].z * 0.002f); m++) {
            }
            if (m == nl) {
                if (nl == LAYERS) {
                    continue;
                }
                ly[nl].z = z, ly[nl].lo = 1e9f, ly[nl].hi = -1e9f, ly[nl].n = 0, ly[nl].tex = tex;
                ly[nl].cut_lo = ly[nl].cut_hi = 0;
                nl++;
            }
            content_x(f, t, &x0, &x1, &c0, &c1);
            if (x0 < ly[m].lo - 0.5f) {
                ly[m].cut_lo = c0;
            } else if (x0 < ly[m].lo + 0.5f) {
                ly[m].cut_lo |= c0;
            }
            if (x1 > ly[m].hi + 0.5f) {
                ly[m].cut_hi = c1;
            } else if (x1 > ly[m].hi - 0.5f) {
                ly[m].cut_hi |= c1;
            }
            ly[m].lo = x0 < ly[m].lo ? x0 : ly[m].lo;
            ly[m].hi = x1 > ly[m].hi ? x1 : ly[m].hi;
            ly[m].n++;
        }
        if (mirror_dbg > 0 && (presented % 120) == 0) {
            host_log("mirror: frame %u list %d: %d tris, %d layers", presented, l, ntris, nl);
            for (m = 0; m < nl; m++) {
                host_log("mirror:   layer 1/w %.6f x %.1f..%.1f (%d%s%s%s)", ly[m].z, ly[m].lo, ly[m].hi, ly[m].n,
                         ly[m].tex ? "" : ", plain", ly[m].cut_lo ? ", cut left" : "", ly[m].cut_hi ? ", cut right" : "");
            }
        }
        for (m = 0; m < nl; m++) {
            /* its picture's end in the wide margin (past the 4:3 screen's side, short of the wide one's); a piece
               narrower than half the screen only where it is cut short there, opaque, seen on the 4:3 screen in part
               (Onslaught's ship) */
            int wide = ly[m].hi - ly[m].lo >= RD_WIDTH * 0.5f;
            int left = ly[m].lo > need_lo && ly[m].lo <= 1.0f && (wide || (ly[m].cut_lo && ly[m].hi > 1.0f));
            int right = ly[m].hi < need_hi && ly[m].hi >= RD_WIDTH - 1.0f && (wide || (ly[m].cut_hi && ly[m].lo < RD_WIDTH - 1.0f));
            float al = ly[m].lo + 1.0f, ar = ly[m].hi - 1.0f;      /* a pixel in: no crack at the fold */
            if (!(left || right)) {
                continue;
            }
            if (vita_debug && mirror_logged < 48 && (mirror_logged++, 1)) {
                host_log("vgl: WIDE, a stage added: its %slayer in list %d at 1/w %.6f, x %.1f..%.1f (%d triangles), "
                         "continued past its %s end by its edge mirrored", ly[m].tex ? "" : "plain ", l, ly[m].z, ly[m].lo,
                         ly[m].hi, ly[m].n, left && right ? "left and right" : left ? "left" : "right");
            }
            for (i = 0; i < ntris; i++) {
                const RD_TRI* t = &tris[i];
                float lo, hi;
                if (!(t->stays & 4) || (f->states[t->state].tex != NULL) != ly[m].tex || !facing(t) ||
                    fabsf(ly[m].z - t->v[0].z) > ly[m].z * 0.002f) {
                    continue;
                }
                lo = fminf(t->v[0].x, fminf(t->v[1].x, t->v[2].x)), hi = fmaxf(t->v[0].x, fmaxf(t->v[1].x, t->v[2].x));
                /* the triangles reaching within the gap's width inside the end, mirrored onto the gap */
                if (left && lo < al + (al - need_lo) && hi > al) {
                    mirror_append(f, l, t, al, 0.0f, -1.0f);
                }
                if (right && hi > ar - (need_hi - ar) && lo < ar) {
                    mirror_append(f, l, t, ar, 0.0f, 1.0f);
                }
            }
        }
        mirror_planes(f, l, need_lo, need_hi);
    }
}

static void prepare(const VFRAME* v) {
    const RD_FRAME* f = v->f;
    uint64_t t0 = now_us(), t1;
    int l, i;
    nverts = 0;
    nbatches = 0;
    vb_main.st_batch = 0;
    vring_next();
    memcpy(palette, v->palette, sizeof palette);
    palette_serial = v->palette_serial;
    fog = v->fog;
    fog_on = 0;
    for (i = 0; i < 128; i++) {
        fog_on |= fog.table[i] != 0.0f;
    }
    uint64_t q0 = now_us(), q1, q2, q3, q4;
    if (v->early) {
        cut_wait();             /* the depths and the translucent steps begun at the hand-over */
        cut_us[2] += now_us() - q0;
    } else {
        depth_table(f);
    }
    q1 = now_us();
    tl_depth_scale = depth_scale;
    /* the background: three corners of a plane, the fourth made from them; its colours and depth not over w */
    {
        const RD_VTX* bg = f->background;
        RD_VTX c[4];
        uint8_t col[4][4];
        int k, ch;
        c[0] = bg[0], c[1] = bg[1], c[2] = bg[2];
        c[3] = bg[1];
        c[3].x = bg[1].x + bg[2].x - bg[0].x;
        c[3].y = bg[1].y + bg[2].y - bg[0].y;
        c[3].z = bg[1].z + bg[2].z - bg[0].z;
        for (k = 0; k < 3; k++) {
            for (ch = 0; ch < 4; ch++) {
                col[k][ch] = (uint8_t)(c[k].base >> (ch == 3 ? 24 : 16 - 8 * ch));
            }
        }
        for (ch = 0; ch < 4; ch++) {
            int x = col[1][ch] + col[2][ch] - col[0][ch];
            col[3][ch] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
        }
        for (k = 0; k < 4; k++) {
            const float* bd = &vdepth[vbase[RD_LISTS]];
            float d = (k < 3 ? bd[k] : bd[1] + bd[2] - bd[0]) * depth_scale;
            /* its own 1/w, as rd_soft's zbuf takes it: a floor here hid what lies farther (the intro's sea, the
               sky's far clouds), now that depth is 1/w scaled and can be far below any floor */
            d = d < 0.0f ? 0.0f : d > 0.9999f ? 0.9999f : d;
            background[k].x = c[k].x * (2.0f / RD_WIDTH) - 1.0f;
            background[k].y = 1.0f - c[k].y * (2.0f / RD_HEIGHT);
            background[k].z = depth_mode == 1 ? 2.0f * d - 1.0f : depth_mode == 2 ? 0.5f + 0.5f * d : d;
            background[k].w = 1.0f;
            background[k].u = background[k].v = 0.0f;
            memcpy(background[k].clamp, no_clamp, sizeof no_clamp);
            background[k].fw = 1.0f;
            memcpy(background[k].base, col[k], 4);
            memset(background[k].offs, 0, 4);
        }
    }
    /* the translucent list's first steps on the cutting thread meanwhile */
    int pre_away = !v->early && cut_go_ready() && f->ntris[RD_TRANS] >= 256;
    if (trans_away < 0) {
        trans_away = getenv("MVC2_TRANS_AWAY") == NULL || atoi(getenv("MVC2_TRANS_AWAY")) != 0;
    }
    if (pre_away) {
        cut_run(trans_away ? 4 : 2, f, 0, 0);
    }
    wide_backdrop(f);
    ntl = 0;
    for (l = 0; l < RD_TRANS; l++) {
        int gk = 0;     /* the next of the frame's GPU models to look at: each drawn where its list's triangles end */
        for (i = 0; i < f->ntris[l]; i++) {
            const RD_TRI* t = &f->tris[l][i];
            /* (another list's groups passed over: each list's come in its own order) */
            while (gk < f->ngroups && (f->states[f->groups[gk].state].list != l || f->groups[gk].at <= i)) {
                if (f->states[f->groups[gk].state].list == l) {
                    add_group(f, &f->groups[gk], l);
                }
                gk++;
            }
            if (i + 4 < f->ntris[l]) {
                __builtin_prefetch(t + 4);
                __builtin_prefetch(&vdepth[vbase[l] + (i + 4) * 3]);
            }
            if (tri_drawn(&f->states[t->state], t)) {
                add_tri(f, l, i);
            }
        }
        for (; gk < f->ngroups; gk++) {
            if (f->states[f->groups[gk].state].list == l) {
                add_group(f, &f->groups[gk], l);
            }
        }
    }
    q2 = now_us();
    if (v->early) {
        /* done before it began */
    } else if (pre_away) {
        cut_wait();
        if (trans_away) {
            cut_us[2] += now_us() - q2;     /* all of it done there: what the render thread waited */
        }
    } else {
        trans_pre(f);
    }
    if (!v->early && (!pre_away || !trans_away)) {
        trans_post(f);
    }
    q3 = now_us();
    if (pkey_room && cut_go >= 0 && npieces >= 512) {
        add_shared(f, npieces);
    } else if (pkey_room) {
        add_pieces(&vb_main, f, 0, npieces);
    }
    tex_resolve(0);
    q4 = now_us();
    {
        uint64_t part[4] = { q1 - q0, q2 - q1, q3 - q2, q4 - q3 };
        int k;
        for (k = 0; k < 4; k++) {
            perf.part_us[k] += part[k];
            perf.part_worst[k] = part[k] > perf.part_worst[k] ? part[k] : perf.part_worst[k];
        }
    }
    t1 = now_us();
    perf.prep_us += t1 - t0;
    /* the render thread's period, prepare's end to prepare's end: with the translucent steps begun at the hand-over
       (job 5) prepare itself is short while the frames still come late (Abyss's triple finish: 5 ms of it, 46 fps) */
    {
        static uint64_t last_end;
        uint64_t period = last_end != 0 ? t1 - last_end : 0;
        last_end = t1;
        cut_heavy_run = t1 - t0 > CUT_HEAVY_US || t1 - t0 + last_draw_us > CUT_BUSY_US || period > CUT_PERIOD_US
                        ? cut_heavy_run + 1 : 0;
        if (cut_capped && period > CUT_PERIOD_KEEP_US) {
            cut_hold = CUT_HOLD;
        }
    }
    if (cut_heavy_run >= 2 || (cut_capped && t1 - t0 + last_draw_us > CUT_KEEP_US)) {
        cut_hold = CUT_HOLD;
    } else if (cut_hold > 0) {
        cut_hold--;
    }
    cut_capped = 0;
    perf.tris += (unsigned)(nverts / 3);
    perf.batches += (unsigned)nbatches;
}

/* ---- programs ---- */

static const char* const vs_src =
    "void main(float4 aPos, float2 aUV, float4 aBase, float4 aOffs, float4 aClamp, float aW,"
    " out float4 oPos : POSITION, out float2 vUV : TEXCOORD0, out float4 vBase : TEXCOORD1,"
    " out float4 vOffs : TEXCOORD2, out float vW : TEXCOORD3, out float4 vClamp : TEXCOORD4) {"
    " oPos = aPos; vUV = aUV; vBase = aBase; vOffs = aOffs; vW = aW; vClamp = aClamp; }";

/* a model's vertex, turned, lit and put on the screen as nl_obj.c's transform, colour and screen and rd.c's widen do
   it on the CPU, and as put_vtx makes the frame's own vertices: clip x and y from the game's pixels, w the vertex's
   w (so u, v and the colours go over w), z the depth put_vtx gives a vertex of its 1/w (uNdc.z + uNdc.w * w: d
   scaled by the frame's depth_scale, times w), and the fog's w */
static const char* const vs_tl_fmt =
    "uniform float4 uMx; uniform float4 uMy; uniform float4 uMw; uniform float4 uNdc;"
    "uniform float4 uFace; uniform float4 uLight; uniform float4 uKind; uniform float4 uWide;"
    "void main(float3 aPos, float2 aUV, float3 aNrm, float4 aCol,"
    " out float4 oPos : POSITION, out float2 vUV : TEXCOORD0, out float4 vBase : TEXCOORD1,"
    " out float4 vOffs : TEXCOORD2, out float vW : TEXCOORD3, out float4 vClamp : TEXCOORD4) {"
    " float4 p = float4(aPos, 1.0);"
    " float w = dot(uMw, p); float x = dot(uMx, p); float y = dot(uMy, p);"
    /* widen: x + k (x - s0), s0 the world's x 0 on the screen at its depth, all of it times w */
    " float d = w - uWide.y;"
    /* uWide.x: the widening's factor, 1, or WIDE_STAGE_ADDED for a stage added */
    " float k = (clamp(d * %.9g, 0.0, %.9g) + clamp((d - %.9g) * %.9g, 0.0, %.9g)) * uWide.x;"
    " if (uWide.x > 0.5 && d > 0.0) x += k * (x - 320.0 * w + uWide.z);"
    " oPos = float4(x * uNdc.x + uNdc.y * w, w - y * 0.004166666667, uNdc.z + uNdc.w * w, w);"
    " float4 c = uFace;"
    " if (uKind.x > 0.5) c.rgb *= uLight.w + max(dot(uLight.xyz, aNrm), 0.0);"
    " if (uKind.y > 0.5) c *= aCol.zyxw;"     /* the colour's bytes B, G, R, A */
    " if (uKind.z < 0.5) c.a = 1.0;"
    " vBase = saturate(c); vUV = aUV; vOffs = float4(0.0, 0.0, 0.0, 0.0); vW = w;"
    " vClamp = float4(-16384.0, -16384.0, 16384.0, 16384.0); }";

static GLuint vs_tl_shader;
static char vs_tl_src[2048];        /* vs_tl_fmt with rd_list.h's WIDE_STAGE_ numbers */

/* the colours' math in C4/C3/C1: half when MVC2_HALF=1 (the USSE does two halves where it does one float; the
   colours are 8 bits), else float; the texture coordinates and the fog's 1/w stay float */
static const char* const fs_head =
    "uniform float4 uShade; uniform float4 uFog; uniform float4 uFogColor; uniform float4 uMisc;"
    "uniform sampler2D uTex; uniform sampler2D uPal; uniform sampler2D uFogT;"
    "\n#if SH_MODE >= 0\n"
    /* the TSP's mode, the program's own: decal, modulate, decal alpha, modulate alpha; the texel's alpha or 1 */
    "C4 shade(C4 t, C4 b) {\n"
    "#if !SH_TA\n"
    " t.a = 1.0;\n"
    "#endif\n"
    "#if SH_MODE == 1\n"
    " t.rgb *= b.rgb;\n"
    "#elif SH_MODE == 2\n"
    " t = C4(lerp(b.rgb, t.rgb, t.a), b.a);\n"
    "#elif SH_MODE == 3\n"
    " t *= b;\n"
    "#endif\n"
    " return t; }\n"
    "#elif FSX_SHADE\n"
    "C4 shade(C4 t, C4 b) { return t * b; }\n"
    "#elif FSX_BRANCH\n"
    /* the TSP's four modes by branches on the uniform (the same for all the batch's pixels), not lerps */
    "C4 shade(C4 t, C4 b) {"
    " if (uShade.w < 0.5) t.a = 1.0;"
    " if (uShade.z > 0.5) return C4(lerp(b.rgb, t.rgb, t.a), b.a);"
    " if (uShade.x > 0.5) t.rgb *= b.rgb;"
    " if (uShade.y > 0.5) t.a *= b.a;"
    " return t; }\n"
    "#else\n"
    "C4 shade(C4 t, C4 b) {"
    " C4 sh = (C4)uShade;"
    " t.a = lerp(1.0, t.a, sh.w);"
    " C3 m = t.rgb * lerp(C3(1.0, 1.0, 1.0), b.rgb, sh.x);"
    " C3 c = lerp(m, lerp(b.rgb, t.rgb, t.a), sh.z);"
    " C1 a = lerp(t.a * lerp(1.0, b.a, sh.y), b.a, sh.z);"
    " return C4(c, a); }\n"
    "#endif\n"
    "C4 finish(C4 c, C4 o, float w) {"
    "\n#if !FSX_NOOFFS\n"
    " c.rgb = min(c.rgb + o.rgb, 1.0);\n"
    "#endif\n"
    "#if FOG\n"
    "  float q = clamp(uFog.z / w, 1.0, 255.9999);"
    "  float e = floor(log2(q));"
    "  float p = 16.0 * e + 16.0 * (q * exp2(-e) - 1.0);"
    "  C1 f = (C1)tex2D(uFogT, float2((p + 0.5) * 0.0078125, 0.5)).r;"
    "  C1 t2 = (C1)uFog.y;"
    "  c.rgb = lerp(c.rgb, (C3)uFogColor.rgb, lerp(f, 1.0, t2));"
    "  c.a = lerp(c.a, f, t2);\n"
    "#endif\n"
    "#if PUNCH\n"
    " if (c.a < 0.4999) discard;\n"
    "#endif\n"
    " return c; }"
    "\n#if SNAP\n"
    /* a sprite sampled as the console samples it, once a game pixel: the texture coordinate moved from this screen
       pixel's centre to the centre of the game pixel it lies in (by the coordinate's slopes on the screen) */
    "float2 snapuv(float2 uv, float4 wp) {"
    " float2 gp = (wp.xy - SNAP_ORIGIN) * SNAP_SCALE;"
    " float2 d = (floor(gp) + 0.5 - gp) / SNAP_SCALE;"
    " return uv + ddx(uv) * d.x + ddy(uv) * d.y; }\n"
    "#define SUV(uv) snapuv(uv, wp)\n"
    "#else\n"
    "#define SUV(uv) (uv)\n"
    "#endif\n"
    "C4 pal(float2 at) {"
    " float i = floor(tex2D(uTex, at).r * 255.0 + 0.5);"
    " return (C4)tex2D(uPal, float2((i + uMisc.y + 0.5) * 0.0009765625, 0.5)); }";

/* MVC2_FSX (measuring only, the picture not right): 1 no UV clamp, 2 no offset colour, 4 shade as t * b */
#define FS_ARGS "float2 vUV : TEXCOORD0, C4 vBase : TEXCOORD1, C4 vOffs : TEXCOORD2, float vW : TEXCOORD3, float4 vClamp : TEXCOORD4" \
    "\n#if SNAP\n, float4 wp : WPOS\n#endif\n"

static const char* const fs_main[4] = {
    /* no texture */
    "float4 main(" FS_ARGS ") : COLOR { return finish(vBase, vOffs, vW); }",
    /* a texture */
    "float4 main(" FS_ARGS ") : COLOR { return finish(shade((C4)tex2D(uTex, CLMP(SUV(vUV))), vBase), vOffs, vW); }",
    /* a palette's, the nearest texel */
    "float4 main(" FS_ARGS ") : COLOR { return finish(shade(pal(CLMP(SUV(vUV))), vBase), vOffs, vW); }",
    /* a palette's, filtered: the four texels around it looked up, then blended */
    "float4 main(" FS_ARGS ") : COLOR {"
    " float2 s = SUV(vUV) * uMisc.zw - 0.5; float2 i = floor(s); float2 fr = s - i;"
    " float2 inv = 1.0 / uMisc.zw; float2 a = (i + 0.5) * inv;"
    " float2 b = CLMP(a + inv); a = CLMP(a);"
    " C4 c00 = pal(a), c10 = pal(float2(b.x, a.y)), c01 = pal(float2(a.x, b.y)), c11 = pal(b);"
    " C4 t = lerp(lerp(c00, c10, (C1)fr.x), lerp(c01, c11, (C1)fr.x), (C1)fr.y);"
    " return finish(shade(t, vBase), vOffs, vW); }",
};

/* a program: its kind, + P_PUNCH when it discards (punch-through: only those, as a discard keeps the PowerVR from
   leaving hidden pixels unshaded), + P_FOG when it fogs (table fog, or table 2 with uFog.y 1) */
/* + P_SHADE times the TSP's shading mode and its texture alpha (3 bits) for a textured kind: made when first used */
enum { P_UNTEX, P_TEX, P_PAL, P_PAL_FILTER, P_KINDS, P_PUNCH = 4, P_FOG = 8, P_CLAMP = 16, P_OFFS = 32, P_SHADE = 64,
       P_GENERIC = 512, P_SNAP = 1024, PROGRAMS = 2048 };

static struct {
    GLuint prog;
    GLint shade, fog, fog_color, misc;
    float last[4][4];
} progs[PROGRAMS];

/*
 * The programs. A batch's own program (its kind, punch, fog, UV bounds, offset colour, TSP shading mode and texture
 * alpha) is made from compiled shaders kept in DATA_DIR "shaders/pack.bin" (records of a source hash, a length and
 * the binary vitaGL takes back with glShaderBinary), read whole at the start. One not compiled yet is compiled by a
 * thread of its own (core 2, low priority: some 0.2 to 9 s each on the console) while the batch is drawn by the
 * generic program of its kind (P_GENERIC: the shading by uniforms, bounds and offset done: the same picture, more
 * GPU time); after that thread has compiled those the frames ask for, it compiles every other one, once ever, so
 * a later run has them all. Nothing is compiled on the render thread after the start (that was a 2 to 8 s hold-up
 * in a fight). MVC2_SHCACHE=0: no pack (everything compiled on the render thread, as it comes).
 */
static int sh_cache = -1;
static unsigned sh_loaded, sh_compiled;

#define PACK_MOST 4096       /* (1024 filled up: the shaders compiled after were lost, compiled again each run) */
static struct {
    uint64_t hash;
    const void* bin;
    uint32_t len;
} pack[PACK_MOST];
static volatile int npack;
static uint8_t* pack_mem;

static uint64_t src_hash(GLenum kind, int n, const char* const* src) {
    uint64_t h = 1469598103934665603ull ^ (uint64_t)kind;
    int i;
    for (i = 0; i < n; i++) {
        const unsigned char* c = (const unsigned char*)src[i];
        for (; *c; c++) {
            h = (h ^ *c) * 1099511628211ull;     /* FNV-1a */
        }
    }
    return h;
}

static const void* pack_find(uint64_t h, uint32_t* len) {
    int i, n = npack;
    __sync_synchronize();
    for (i = 0; i < n; i++) {
        if (pack[i].hash == h) {
            *len = pack[i].len;
            return pack[i].bin;
        }
    }
    return NULL;
}

/* a record appended to the file and the table (the render thread at the start, the compiling thread after) */
static SceUID pack_lock = -1;   /* the render thread (the start's compiles) and the compiling thread both add */
static void pack_add(uint64_t h, const void* bin, uint32_t len) {
    SceUID fd;
    uint8_t* rec;
    if (pack_lock >= 0) {
        sceKernelLockMutex(pack_lock, 1, NULL);
    }
    if (npack == PACK_MOST || (rec = malloc(12 + len)) == NULL) {
        if (pack_lock >= 0) {
            sceKernelUnlockMutex(pack_lock, 1);
        }
        return;
    }
    pack[npack].hash = h, pack[npack].bin = bin, pack[npack].len = len;
    __sync_synchronize();
    npack++;
    /* the record in one write: two writes from two threads interleaved, and a record cut short once hid every
       later one from the next start's read (the file grew 2.7 MB of shaders compiled again each run) */
    {
        uint32_t head[3] = { (uint32_t)h, (uint32_t)(h >> 32), len };
        memcpy(rec, head, 12);
        memcpy(rec + 12, bin, len);
    }
    fd = sceIoOpen(DATA_DIR "shaders/pack.bin", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, rec, 12 + len);
        sceIoClose(fd);
    }
    free(rec);
    if (pack_lock >= 0) {
        sceKernelUnlockMutex(pack_lock, 1);
    }
}

/* the records of one pack file into the table (a hash already there kept as it was) */
static void pack_read(const char* path, int mend) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    SceOff size;
    uint8_t* mem = NULL;
    uint32_t at = 0, len, keep = 0;
    int added = 0, cut = 0, bad = 0;
    if (fd < 0) {
        return;
    }
    size = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (size > 0 && size < (16 << 20) && (mem = malloc((size_t)size)) != NULL) {
        sceIoLseek(fd, 0, SCE_SEEK_SET);
        if (sceIoRead(fd, mem, (SceSize)size) != (int)size) {
            size = 0;
        }
        while (at + 12 <= (uint32_t)size && npack < PACK_MOST) {
            uint32_t head[3], gxp_size;
            uint64_t h;
            const uint8_t* bin;
            memcpy(head, mem + at, 12);
            if (head[2] < 20 || head[2] > (1u << 20) || at + 12 + head[2] > (uint32_t)size) {
                cut = 1;        /* a record cut short (the app closed as it was written) */
                break;
            }
            bin = mem + at + 12;
            memcpy(&gxp_size, bin + 12, 4);
            /* vitaGL's binary: 4 zero bytes, then a GXP program whose own size (at its byte 8) is the record's, give
               or take the 3 bytes of padding: a record mixed by two writers (an older build's) had another's header
               in it, and vitaGL took 1.4 GB for its size and crashed */
            if (memcmp(bin + 4, "GXP", 4) != 0 || gxp_size > head[2] - 4 || head[2] - 4 - gxp_size > 3) {
                bad++;
                at += 12 + head[2];
                continue;
            }
            if (keep != at) {
                memmove(mem + keep, mem + at, 12 + head[2]);    /* the good records together, for the mend */
            }
            h = (uint64_t)head[1] << 32 | head[0];
            if (pack_find(h, &len) == NULL) {
                pack[npack].hash = h;
                pack[npack].bin = mem + keep + 12;
                pack[npack].len = head[2];
                npack++;
                added++;
            }
            keep += 12 + head[2];
            at += 12 + head[2];
        }
        pack_mem = mem;
    }
    sceIoClose(fd);
    if (mend && mem != NULL && added == 0 && keep > 0 && !cut && !bad) {
        /* every record already in the VPK's pack: the copy only cost the card a read at each start */
        sceIoRemove(path);
        host_log("vgl: %s holds only the VPK's shaders: removed", path);
    }
    if ((cut || bad) && mend && mem != NULL) {
        /* the good records written again on their own, else every record added after a cut stays unread */
        SceUID w = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (w >= 0) {
            sceIoWrite(w, mem, keep);
            sceIoClose(w);
        }
    }
    if (cut || bad) {
        host_log("vgl: %s: %d broken records dropped%s (%u of %u bytes good)", path, bad, cut ? ", its tail cut short" : "",
                 keep, (unsigned)size);
    }
    host_log("vgl: %d shaders from %s", added, path);
}

/*
 * The VPK's own pack (app0:shaders/pack.bin: the shaders compiled on a console before the build, every Vita's GPU
 * being the same), then the memory card's (those compiled since: a later build takes them into its VPK, see
 * vita-tools/pull_shaders.sh)
 */
static void pack_load(void) {
    sceIoMkdir(DATA_DIR "shaders", 0777);
    pack_lock = sceKernelCreateMutex("vgl_pack", 0, 0, NULL);
    pack_read("app0:shaders/pack.bin", 0);
    pack_read(DATA_DIR "shaders/pack.bin", 1);
}

/* a shader: from the pack, else compiled here when allowed (the start's), else 0 */
static GLuint compile(GLenum kind, int n, const char* const* src, int allow) {
    GLuint sh;
    GLint len[4];
    uint64_t h = src_hash(kind, n, src);
    uint32_t blen;
    const void* bin;
    int i;
    if (sh_cache < 0) {
        sh_cache = getenv("MVC2_SHCACHE") == NULL || atoi(getenv("MVC2_SHCACHE")) != 0;
        if (sh_cache) {
            pack_load();
        }
    }
    if (sh_cache && (bin = pack_find(h, &blen)) != NULL) {
        sh = glCreateShader(kind);
        glShaderBinary(1, &sh, 0, bin, (GLsizei)blen);
        sh_loaded++;
        return sh;
    }
    if (!allow && sh_cache) {
        return 0;
    }
    sh = glCreateShader(kind);
    for (i = 0; i < n; i++) {
        len[i] = (GLint)strlen(src[i]);
    }
    glShaderSource(sh, n, src, len);
    glCompileShader(sh);
    sh_compiled++;
    if (sh_cache) {
        static uint8_t tmp[256 * 1024];
        GLsizei got = 0;
        vglGetShaderBinary(sh, sizeof tmp, &got, tmp);
        if (got > 0 && got <= (GLsizei)sizeof tmp) {
            void* keep = malloc((size_t)got);
            if (keep != NULL) {
                memcpy(keep, tmp, (size_t)got);
                pack_add(h, keep, (uint32_t)got);
            }
        }
    }
    return sh;
}

static int half_on;     /* MVC2_HALF */
static int snap_on = -1;   /* MVC2_SNAP: 1 (the default) sprites by the nearest texel sampled once a game pixel, as the
                              console does; 2 the filtered ones too; 0 neither */
static int fsx;         /* MVC2_FSX */
static float snap_ox;   /* MVC2_SNAP_OX: added to the snap's origin (a test of the screen position's convention) */

static GLuint vs_shader;
static unsigned progs_made;
static uint64_t progs_us;

/* program key i's fragment source: defs + fs_head + its kind's main */
static void program_source(int i, char* defs, size_t room, const char** src) {
    int textured = i % P_KINDS != P_UNTEX, sv = (i % P_GENERIC) / P_SHADE, generic = (i & P_GENERIC) != 0;
    int snap = (i & P_SNAP) != 0;
    snprintf(defs, room, "#define PUNCH %d\n#define FOG %d\n#define C4 %s4\n#define C3 %s3\n#define C1 %s\n"
             "#define CLMP(x) %s\n#define FSX_NOOFFS %d\n#define FSX_SHADE %d\n#define FSX_BRANCH %d\n"
             "#define SH_MODE %d\n#define SH_TA %d\n#define SNAP %d\n",
             (i & P_PUNCH) != 0, (i & P_FOG) != 0, half_on ? "half" : "float", half_on ? "half" : "float",
             half_on ? "half" : "float",
             ((i & P_CLAMP) || generic) && !(fsx & 1) ? "min(max((x), vClamp.xy), vClamp.zw)" : "(x)",
             (!(i & P_OFFS) && !generic) || (fsx & 2), (fsx & 4) != 0, (fsx & 8) != 0,
             textured && !generic && !(fsx & 12) ? (sv & 3) : -1, (sv & 4) != 0, snap);
    if (snap) {
        /* the snap's geometry in its own programs only: the others' source (and pack hash) is the viewport's own */
        size_t at = strlen(defs);
        snprintf(defs + at, room - at, "#define SNAP_ORIGIN float2(%.6f, 0.0)\n#define SNAP_SCALE float2(%.8f, %.8f)\n",
                 (double)(view_x0 - game_x0 * view_w / game_w) + snap_ox, (double)game_w / view_w,
                 (double)RD_HEIGHT / SCREEN_H);
    }
    src[0] = defs, src[1] = fs_head, src[2] = fs_main[i % P_KINDS];
}

/* program key i, its fragment shader from the pack (or compiled, when allow); 0 when not compiled yet */
static int make_program(int i, int allow) {
    char defs[400];
    const char* src[3];
    uint64_t t0 = now_us();
    GLuint fs, p;
    GLint ok = 0;
    program_source(i, defs, sizeof defs, src);
    fs = compile(GL_CG_FRAGMENT_SHADER_EXT, 3, src, allow);
    if (fs == 0) {
        return 0;
    }
    p = glCreateProgram();
    glAttachShader(p, vs_shader);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aUV");
    glBindAttribLocation(p, 2, "aBase");
    glBindAttribLocation(p, 3, "aOffs");
    glBindAttribLocation(p, 4, "aClamp");
    glBindAttribLocation(p, 5, "aW");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        host_log("vgl: program %d did not link: %s", i, log);
        return 0;
    }
    glUseProgram(p);
    cur.prog = -1;
    /* vitaGL starts every sampler at unit 0: only glUniform1i moves one */
    glUniform1i(glGetUniformLocation(p, "uTex"), 0);
    glUniform1i(glGetUniformLocation(p, "uPal"), 1);
    glUniform1i(glGetUniformLocation(p, "uFogT"), 2);
    progs[i].prog = p;
    progs[i].shade = glGetUniformLocation(p, "uShade");
    progs[i].fog = glGetUniformLocation(p, "uFog");
    progs[i].fog_color = glGetUniformLocation(p, "uFogColor");
    progs[i].misc = glGetUniformLocation(p, "uMisc");
    memset(progs[i].last, 0xFF, sizeof progs[i].last);    /* NaNs: set at the first draw */
    progs_made++;
    progs_us += now_us() - t0;
    return 1;
}

/* ---- the compiling thread ---- */

static SceUID shc_sema = -1;
static volatile int shc_want[PROGRAMS];     /* 1 asked for by a draw, 2 queued as the frames asked */
static int shc_queue[PROGRAMS];
static volatile unsigned shc_head, shc_tail;   /* the render thread puts, the compiling thread takes */
static volatile unsigned shc_done;
static uint64_t shc_us;

/* a program worth having: textured kinds by every mode, the untextured by punch, fog and offset */
static int program_useful(int i) {
    if (i & P_SNAP) {
        int k = i % P_KINDS;
        return !(i & P_GENERIC) && (i & P_CLAMP) && k != P_UNTEX;
    }
    if (i & P_GENERIC) {
        return 0;
    }
    if (i % P_KINDS == P_UNTEX) {
        return !(i & P_CLAMP) && i < P_SHADE;
    }
    return 1;
}

static int shc_main(SceSize args, void* argp) {
    unsigned next_all = 0;
    int ready = 0;
    (void)args, (void)argp;
    for (;;) {
        int key = -1;
        if (shc_tail != shc_head) {
            key = shc_queue[shc_tail % PROGRAMS];
            __sync_synchronize();
            shc_tail++;
        } else if (next_all < PROGRAMS && render_no < 600) {
            /* not while the game starts: the compiler held its start up (its first disc read waited out the
               compiles, a minute) */
            SceUInt32 t = 500000;
            sceKernelWaitSema(shc_sema, 1, &t);
            continue;
        } else if (next_all < PROGRAMS) {
            /* then all the others, once ever: the next runs find them in the pack */
            for (; next_all < PROGRAMS && key < 0; next_all++) {
                if (program_useful((int)next_all) && progs[next_all].prog == 0 && shc_want[next_all] == 0) {
                    key = (int)next_all;
                }
            }
        }
        if (key < 0) {
            static int told;
            if (!told && next_all >= PROGRAMS) {
                told = 1;
                host_log("vgl: every program compiled: %u in %.1f s, %d shaders in the pack", shc_done, shc_us / 1e6, npack);
            }
            sceKernelWaitSema(shc_sema, 1, NULL);
            continue;
        }
        if (!ready) {
            /* the compiler, here: vitaGL starts it only at its own first compile, and none happened when the start
               found every shader in the pack */
            if (sh_compiled == 0) {
                shark_set_allocators(malloc, free);
                if (shark_init(NULL) < 0 && shark_init("ur0:data/external/libshacccg.suprx") < 0) {
                    host_log("vgl: no shader compiler (libshacccg.suprx): the generic programs only");
                    return 0;
                }
            }
            ready = 1;
        }
        {
            char defs[400];
            const char* src[3];
            uint64_t h, t0 = now_us();
            uint32_t len;
            program_source(key, defs, sizeof defs, src);
            h = src_hash(GL_CG_FRAGMENT_SHADER_EXT, 3, src);
            if (pack_find(h, &len) == NULL) {
                static char whole[16 * 1024];
                SceGxmProgram* prog;
                uint32_t size = 0;
                snprintf(whole, sizeof whole, "%s%s%s", src[0], src[1], src[2]);
                size = (uint32_t)strlen(whole);     /* in: the source's length (vitashark's), out: the program's */
                prog = shark_compile_shader_extended(whole, &size, SHARK_FRAGMENT_SHADER, SHARK_OPT_FAST, 1, 0, 1);
                if (prog != NULL && size > 0) {
                    uint8_t* bin = malloc(size + 4);
                    if (bin != NULL) {
                        memset(bin, 0, 4);       /* vitaGL's binary: no matrix uniforms, then the program */
                        memcpy(bin + 4, prog, size);
                        pack_add(h, bin, size + 4);
                    }
                } else {
                    static int told;
                    const SceShaccCgCompileOutput* out = shark_get_internal_compile_output();
                    if (told++ < 3) {
                        host_log("vgl: program %d did not compile (%d messages%s%s)", key,
                                 out != NULL ? out->diagnosticCount : -1,
                                 out != NULL && out->diagnosticCount > 0 ? ": " : "",
                                 out != NULL && out->diagnosticCount > 0 ? out->diagnostics[0].message : "");
                    }
                }
                shark_clear_output();
                shc_us += now_us() - t0;
                shc_done++;
                if (shc_tail == shc_head) {
                    sceKernelDelayThread(20000);    /* the others in turn: a breath between prewarm compiles */
                }
            }
        }
    }
    return 0;
}

static void shc_start(void) {
    SceUID th;
    if (!sh_cache) {
        return;
    }
    if (sh_compiled != 0) {
        shark_set_allocators(malloc, free); /* the app's heap (locked), not vitaGL's pools, from this thread */
    }
    shc_sema = sceKernelCreateSema("vgl_shc", 0, 0, 1, NULL);
    th = sceKernelCreateThread("vgl_shc", shc_main, 189, 1024 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("vgl: no compiling thread (%08X)", th);
        shc_sema = -1;
        return;
    }
    rd_vgl_watch_thread("SHC", th);
}

/* the program to draw a batch with: its own when made or in the pack, else the generic one of its kind meanwhile */
static int program_for(int key) {
    static unsigned tried[PROGRAMS];    /* shc_done + 1 when the pack was last looked in for it */
    if (progs[key].prog != 0) {
        return key;
    }
    if (tried[key] != shc_done + 1) {   /* looked for again only once the compiling thread has made another */
        tried[key] = shc_done + 1;
        if (make_program(key, shc_sema < 0)) {
            return key;
        }
    }
    if (shc_want[key] == 0 && shc_sema >= 0) {
        shc_want[key] = 1;
        shc_queue[shc_head % PROGRAMS] = key;
        __sync_synchronize();
        shc_head++;
        sceKernelSignalSema(shc_sema, 1);
        if (render_no > 1) {
            host_log("vgl: program %d being compiled, its batches drawn by the generic one meanwhile", key);
        }
    }
    {
        int g = P_GENERIC + key % (P_FOG * 2);     /* kind, punch, fog */
        if (progs[g].prog == 0) {
            make_program(g, 1);
        }
        return progs[g].prog != 0 ? g : key;
    }
}

static int make_programs(void) {
    const char* vsrc[1] = { vs_src };
    uint64_t t0 = now_us();
    int i;
    vs_shader = compile(GL_CG_VERTEX_SHADER_EXT, 1, vsrc, 1);
    {
        const char* tsrc[1] = { vs_tl_src };
        snprintf(vs_tl_src, sizeof vs_tl_src, vs_tl_fmt, (double)(WIDE_STAGE_MID / WIDE_STAGE_D0), (double)WIDE_STAGE_MID,
                 (double)WIDE_STAGE_D1, (double)(WIDE_STAGE_FAR / (WIDE_STAGE_D2 - WIDE_STAGE_D1)), (double)WIDE_STAGE_FAR);
        vs_tl_shader = compile(GL_CG_VERTEX_SHADER_EXT, 1, tsrc, 1);
    }
    for (i = 0; i < P_FOG * 2; i++) {
        if (!make_program(P_GENERIC + i, 1)) {      /* the generic ones: compiled at the very first start only */
            return 0;
        }
    }
    for (i = 0; i < PROGRAMS; i++) {
        if (program_useful(i)) {
            make_program(i, 0);                     /* those in the pack */
        }
    }
    host_log("vgl: %u programs made in %.0f ms (%u shaders from the pack, %u compiled)", progs_made,
             (now_us() - t0) / 1000.0, sh_loaded, sh_compiled);
    if (getenv("MVC2_SHCTEST") != NULL) {
        /* the compiling thread's call, made here: does the compiler work from this thread at all */
        char defs[400], whole[16 * 1024];
        const char* src[3];
        uint32_t size = 0;
        SceGxmProgram* prog;
        if (sh_compiled == 0) {
            shark_set_allocators(malloc, free);
            host_log("vgl: shark_init %d", shark_init(NULL));
        }
        program_source(P_TEX + P_SHADE, defs, sizeof defs, src);
        snprintf(whole, sizeof whole, "%s%s%s", src[0], src[1], src[2]);
        size = (uint32_t)strlen(whole);
        prog = shark_compile_shader_extended(whole, &size, SHARK_FRAGMENT_SHADER, SHARK_OPT_FAST, 1, 0, 1);
        {
            const SceShaccCgCompileOutput* out = shark_get_internal_compile_output();
            host_log("vgl: compiled here: %p, %u bytes, %d messages %s", (void*)prog, size,
                     out ? out->diagnosticCount : -1, out && out->diagnosticCount > 0 ? out->diagnostics[0].message : "");
        }
        shark_clear_output();
    }
    shc_start();
    return 1;
}

static GLuint pal_tex, fog_tex;

static void set_uniform(int p, int which, GLint loc, const float* v) {
    if (loc >= 0 && memcmp(progs[p].last[which], v, 16) != 0) {
        memcpy(progs[p].last[which], v, 16);
        glUniform4fv(loc, 1, v);
    }
}

static const GLenum src_factor[8] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
static const GLenum dst_factor[8] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                      GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
static const GLenum depth_funcs[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL,
                                       GL_ALWAYS };

static void use_program(int p) {
    if (cur.prog != p) {
        cur.prog = p;
        glUseProgram(progs[p].prog);
    }
}

static void set_blend(int on, int src, int dst) {
    if (cur.blend != on) {
        cur.blend = on;
        if (on) {
            glEnable(GL_BLEND);
        } else {
            glDisable(GL_BLEND);
        }
    }
    if (on && (cur.src != src || cur.dst != dst)) {
        cur.src = src, cur.dst = dst;
        glBlendFunc(src_factor[src & 7], dst_factor[dst & 7]);
    }
}

static void set_depth(int func, int mask) {
    if (cur.depth_func != func) {
        cur.depth_func = func;
        glDepthFunc(depth_funcs[func & 7]);
    }
    if (cur.depth_mask != mask) {
        cur.depth_mask = mask;
        glDepthMask(mask ? GL_TRUE : GL_FALSE);
    }
}

static void bind_tex(TEX* t, const RD_STATE* s) {
    GLint ws = s->uv_mode & 2 ? GL_CLAMP_TO_EDGE : s->uv_mode & 8 ? GL_MIRRORED_REPEAT : GL_REPEAT;
    GLint wt = s->uv_mode & 1 ? GL_CLAMP_TO_EDGE : s->uv_mode & 4 ? GL_MIRRORED_REPEAT : GL_REPEAT;
    GLint filter = (is_pal(t->format) && !t->hwpal) || !s->bilinear ? GL_NEAREST : GL_LINEAR;
    if (cur.tex != t->id) {
        cur.tex = t->id;
        glBindTexture(GL_TEXTURE_2D, t->id);
        perf.binds++;
    }
    if (t->hwpal && pal_ring != NULL) {
        /* the descriptor is copied into the commands at each draw: the bank set now holds for this one */
        SceGxmTexture* g = vglGetGxmTexture(GL_TEXTURE_2D);
        if (g != NULL) {
            sceGxmTextureSetPalette(g, pal_ring + pal_slot * 1024 + (s->palette & 1023));
        }
    }
    if (t->filter != filter) {
        GLint min = filter;
        if (t->levels > 0) {
            min = filter == GL_LINEAR ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST;
        }
        t->filter = filter;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    }
    if (t->wrap_s != ws) {
        t->wrap_s = ws;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, ws);
    }
    if (t->wrap_t != wt) {
        t->wrap_t = wt;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wt);
    }
}

/*
 * The frame's vertices written straight into GPU-mapped memory (uncached, mapped with sceGxmMapMemory), a ring of
 * VRING frames so the GPU still reading one is not written, and drawn from a buffer object over it (vglBufferData):
 * from arrays in the app's memory vitaGL copied each draw's vertices, per attribute, whole strides each (some
 * 4 MB a frame on the title). MVC2_VBO=0: as before.
 */
#define VRING 3
#define RING_VERTS (3 * 32768)
static VTX* vring[VRING];
static int vring_slot, vbo_on = -1;
static GLuint vbo;
static VTX* verts_heap;         /* the arrays in the app's memory: MVC2_VBO=0, or a frame past RING_VERTS */

static void vring_start(void) {
    size_t size = ((size_t)VRING * RING_VERTS * sizeof(VTX) + 0xFFFFF) & ~(size_t)0xFFFFF;
    SceUID blk;
    void* base = NULL;
    int k;
    vbo_on = getenv("MVC2_VBO") == NULL || atoi(getenv("MVC2_VBO")) != 0;
    if (!vbo_on) {
        return;
    }
    blk = sceKernelAllocMemBlock("vgl_verts", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size, NULL);
    if (blk < 0 || sceKernelGetMemBlockBase(blk, &base) < 0 || sceGxmMapMemory(base, size, SCE_GXM_MEMORY_ATTRIB_READ) < 0) {
        host_log("vgl: no GPU-mapped memory for the vertices (%08X): copied each draw", blk);
        vbo_on = 0;
        return;
    }
    for (k = 0; k < VRING; k++) {
        vring[k] = (VTX*)base + (size_t)k * RING_VERTS;
    }
    glGenBuffers(1, &vbo);
    host_log("vgl: the vertices in %u KB of GPU-mapped memory, %d frames of %d", (unsigned)(size >> 10), VRING, RING_VERTS);
}

/* the next frame's vertex arrays */
static void vring_next(void) {
    if (vbo_on > 0) {
        vring_slot = (vring_slot + 1) % VRING;
        verts = vring[vring_slot];
        vb_main.v = verts, vb_main.vmax = RING_VERTS;
    }
}

static void attribs(const VTX* base) {
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, sizeof(VTX), &base->x);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(VTX), &base->u);
    glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(VTX), base->base);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(VTX), base->offs);
    glVertexAttribPointer(4, 4, GL_FLOAT, GL_FALSE, sizeof(VTX), base->clamp);
    glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, sizeof(VTX), &base->fw);
}

/* ---- the GPU's models' draws ---- */


enum { TU_MX, TU_MY, TU_MW, TU_NDC, TU_FACE, TU_LIGHT, TU_KIND, TU_WIDE, TU_N };
static struct {
    GLuint prog;
    uint8_t failed;
    GLint shade, fog, fog_color, misc, u[TU_N];
    float last[5][4];       /* shade, fog, fog colour, misc, ndc */
} progs_tl[PROGRAMS];
static int tl_cull = -1;            /* the culling set: 0 none, 2 or 3 as a run's */
static int tl_attribs_on;           /* the attributes point at a mesh: the frame's set again before its next batch */

/* program key k's fragment shader (made: program_for found it) with the models' vertex shader */
static int make_tl_program(int k) {
    char defs[400];
    const char* src[3];
    GLuint fs, p;
    GLint ok = 0;
    int i;
    static const char* const names[TU_N] = { "uMx", "uMy", "uMw", "uNdc", "uFace", "uLight", "uKind", "uWide" };
    if (vs_tl_shader == 0) {
        return 0;
    }
    program_source(k, defs, sizeof defs, src);
    if ((fs = compile(GL_CG_FRAGMENT_SHADER_EXT, 3, src, 1)) == 0) {
        return 0;
    }
    p = glCreateProgram();
    glAttachShader(p, vs_tl_shader);
    glAttachShader(p, fs);
    glBindAttribLocation(p, 0, "aPos");
    glBindAttribLocation(p, 1, "aUV");
    glBindAttribLocation(p, 2, "aNrm");
    glBindAttribLocation(p, 3, "aCol");
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512] = "";
        glGetProgramInfoLog(p, sizeof log, NULL, log);
        host_log("vgl: the models' program %d did not link: %s", k, log);
        return 0;
    }
    glUseProgram(p);
    cur.prog = -1;
    glUniform1i(glGetUniformLocation(p, "uTex"), 0);
    glUniform1i(glGetUniformLocation(p, "uPal"), 1);
    glUniform1i(glGetUniformLocation(p, "uFogT"), 2);
    progs_tl[k].prog = p;
    progs_tl[k].shade = glGetUniformLocation(p, "uShade");
    progs_tl[k].fog = glGetUniformLocation(p, "uFog");
    progs_tl[k].fog_color = glGetUniformLocation(p, "uFogColor");
    progs_tl[k].misc = glGetUniformLocation(p, "uMisc");
    for (i = 0; i < TU_N; i++) {
        progs_tl[k].u[i] = glGetUniformLocation(p, names[i]);
    }
    memset(progs_tl[k].last, 0xFF, sizeof progs_tl[k].last);
    return 1;
}

static void tl_uniform(int k, int which, GLint loc, const float* v) {
    if (loc >= 0 && memcmp(progs_tl[k].last[which], v, 16) != 0) {
        memcpy(progs_tl[k].last[which], v, 16);
        glUniform4fv(loc, 1, v);
    }
}

/* the culling of a run: 2 drops a triangle of negative area on the game's screen (y down), counter-clockwise in
   GL's (y up); 3 the clockwise ones; vitaGL culls only back faces */
static void set_cull(int c) {
    c = c >= 2 ? c : 0;
    if (tl_cull_flip && c >= 2) {
        c ^= 1;
    }
    if (c == tl_cull) {
        return;
    }
    if (c == 0) {
        glDisable(GL_CULL_FACE);
    } else {
        if (tl_cull <= 0) {
            glEnable(GL_CULL_FACE);
            glCullFace(GL_BACK);
        }
        glFrontFace(c == 2 ? GL_CW : GL_CCW);
    }
    tl_cull = c;
}

/* the frame's vertex attributes, after a model's */
static void frame_attribs(void) {
    if (vbo_on > 0 && verts == vring[vring_slot]) {
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        attribs(NULL);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        attribs(verts);
    }
    tl_attribs_on = 0;
}

static void draw_tl(const BATCH* b, int k, const float* shade, const float* fg, const float* fc, const float* misc) {
    const TLDRAW* t = &tl_draws[b->tl - 1];
    const RD_STATE* s = &b->s;
    float ndc[4];
    int r;
    if (progs_tl[k].prog == 0) {
        if (progs_tl[k].failed || !make_tl_program(k)) {
            progs_tl[k].failed = 1;
            return;
        }
    }
    if (cur.prog != -2 - k) {
        cur.prog = -2 - k;
        glUseProgram(progs_tl[k].prog);
    }
    ndc[0] = ndc_kx, ndc[1] = ndc_bx;
    /* d a little farther (2^-18 of it) than the CPU's for the same vertex: the GPU's w and division round their own
       way, and what the game lays on a model at its very depth (a translucent piece, drawn by the CPU) passes its
       GEQUAL test as it does on the console */
    if (depth_scale != tl_depth_scale && tl_race_frame != render_no) {
        tl_race_frame = render_no;
        tl_races++;     /* the frames that drew their models at a wrong depth before tl_depth_scale */
    }
    ndc[2] = tl_depth_scale * (1.0f - 1.0f / 262144.0f);
    ndc[2] = depth_mode == 1 ? 2.0f * ndc[2] : depth_mode == 2 ? 0.5f * ndc[2] : ndc[2];
    ndc[3] = depth_mode == 1 ? -1.0f : depth_mode == 2 ? 0.5f : 0.0f;
    tl_uniform(k, 0, progs_tl[k].shade, shade);
    tl_uniform(k, 1, progs_tl[k].fog, fg);
    tl_uniform(k, 2, progs_tl[k].fog_color, fc);
    tl_uniform(k, 3, progs_tl[k].misc, misc);
    tl_uniform(k, 4, progs_tl[k].u[TU_NDC], ndc);
    glUniform4fv(progs_tl[k].u[TU_MX], 1, t->mx);
    glUniform4fv(progs_tl[k].u[TU_MY], 1, t->my);
    glUniform4fv(progs_tl[k].u[TU_MW], 1, t->mw);
    glUniform4fv(progs_tl[k].u[TU_FACE], 1, t->face);
    glUniform4fv(progs_tl[k].u[TU_LIGHT], 1, t->light);
    glUniform4fv(progs_tl[k].u[TU_KIND], 1, t->kind);
    glUniform4fv(progs_tl[k].u[TU_WIDE], 1, t->wide);
    if (b->tex != NULL) {
        bind_tex(b->tex, s);
    }
    if (b->list == RD_OPAQUE) {
        set_blend(0, 0, 0);
        set_depth(s->depth, s->zwrite);
    } else {
        set_blend(1, s->src, s->dst);
        set_depth(RD_GEQUAL, b->list == RD_PUNCH);
    }
    /* the buffer object moved to the mesh's own vertices, the attributes at their places within a vertex: the GXM
       keeps an attribute's offset in 16 bits (and vitaGL its vertex program by the offsets), so an offset into the
       whole pool read another mesh's vertices past its first 64 KB */
    glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo);
    vglBufferData(GL_ARRAY_BUFFER, mesh_pool + t->voff);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, MESH_STRIDE, (const void*)0);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, MESH_STRIDE, (const void*)12);
    glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, MESH_STRIDE, (const void*)20);
    glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, MESH_STRIDE, (const void*)32);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    tl_attribs_on = 1;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh_ibo);
    for (r = 0; r < t->nruns; r++) {
        set_cull(t->run[r].cull);
        glDrawElements(GL_TRIANGLES, t->run[r].count * 3, GL_UNSIGNED_SHORT,
                       (const void*)(uintptr_t)(t->ioff + t->run[r].first * 6u));
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    set_cull(0);
}

static void draw_batch(const BATCH* b) {
    const RD_STATE* s = &b->s;
    int p = P_UNTEX;
    float shade[4] = { 0, 0, 0, 1 }, fg[4] = { 0, 0, fog.density, 0 }, fc[4], misc[4] = { 0, 0, 1, 1 };
    if (b->tex != NULL) {
        p = !is_pal(b->tex->format) || b->tex->hwpal ? P_TEX : s->bilinear ? P_PAL_FILTER : P_PAL;
        shade[0] = s->shading == RD_MODULATE || s->shading == RD_MODULATE_ALPHA;
        shade[1] = s->shading == RD_MODULATE_ALPHA;
        shade[2] = s->shading == RD_DECAL_ALPHA;
        shade[3] = s->tex_alpha;
        misc[1] = (float)s->palette;
        misc[2] = (float)b->tex->w;
        misc[3] = (float)b->tex->h;
    }
    fg[0] = s->fog == RD_FOG_TABLE && fog_on && !rd_q.nofog;
    fg[1] = s->fog == RD_FOG_TABLE2;
    if (fg[0] != 0.0f || fg[1] != 0.0f) {
        p += P_FOG;
    }
    if (b->list == RD_PUNCH) {
        p += P_PUNCH;
    }
    if (b->clamp && b->tex != NULL) {
        p += P_CLAMP;
    }
    if (b->offs) {
        p += P_OFFS;
    }
    if (b->tex != NULL && !(fsx & 12)) {
        p += P_SHADE * ((s->shading & 3) | (s->tex_alpha ? 4 : 0));
    }
    if (snap_on && b->clamp && b->tex != NULL && (!s->bilinear || snap_on == 2)) {
        p += P_SNAP;    /* a sprite sampled once a game pixel, as the console does (MVC2_SNAP=2: filtered ones too) */
    }
    p = program_for(p);
    fc[0] = (fog.color >> 16 & 255) / 255.0f, fc[1] = (fog.color >> 8 & 255) / 255.0f;
    fc[2] = (fog.color & 255) / 255.0f, fc[3] = (fog.color >> 24) / 255.0f;
    misc[0] = b->list == RD_PUNCH;
    if (b->tl != 0) {
        draw_tl(b, p, shade, fg, fc, misc);
        return;
    }
    if (tl_attribs_on) {
        frame_attribs();
    }
    use_program(p);
    set_uniform(p, 0, progs[p].shade, shade);
    set_uniform(p, 1, progs[p].fog, fg);
    set_uniform(p, 2, progs[p].fog_color, fc);
    set_uniform(p, 3, progs[p].misc, misc);
    if (b->tex != NULL) {
        bind_tex(b->tex, s);
    }
    if (b->list == RD_OPAQUE) {
        set_blend(0, 0, 0);
        set_depth(s->depth, s->zwrite);
    } else {
        set_blend(1, s->src, s->dst);
        set_depth(RD_GEQUAL, b->list == RD_PUNCH);
    }
    glDrawArrays(GL_TRIANGLES, b->first, b->count);
}

/* ---- debugging: a picture, the batches ---- */

/* a picture: read on the render thread, written by a thread of its own at a low priority, in one write (each of
   many small writes to ux0: costs a great deal) */
static uint8_t* shot_px;
static volatile int shot_busy;
static SceUID sem_shot;
static unsigned shot_no;
static const char* shot_prefix = "shot";
static unsigned drawing_frame;  /* the game's number of the frame being drawn (rd_vgl_present's count) */
/* MVC2_SHOT_SOFT=1: with each picture (SELECT + L), rd_soft's of the very same frame, drawn on the game's thread
   as it is handed over (a few hundred ms, only then) and written beside it as soft_n.bmp, shot_n.bmp the GPU's */
static uint32_t* soft_px;
static volatile int soft_busy;
static unsigned soft_no;
static int soft_pairs = -1;
/* a burst (SELECT + down, or MVC2_BURST=frame,frame...: the game's frames to start one at): BURST_N pictures at half
   size, one every BURST_STEP frames (two seconds of motion), kept in a block of their own (not the heap) and written
   when it ends as burst_<first frame>_<k>.bmp, to follow a move frame by frame */
#define BURST_N 30
#define BURST_STEP 4
#define BURST_W (SCREEN_W / 2)
#define BURST_H (SCREEN_H / 2)
#define BURST_ROW ((BURST_W * 3 + 3) & ~3)
static uint8_t* burst_mem;
static int burst_left, burst_k, burst_tick;
static unsigned burst_first;
static volatile int burst_ready;    /* set for the file thread: burst_k pictures to write */

/* MVC2_SHOT=n,m,...: the game's frames n, m... as gpu_n.bmp, to set beside rd_soft's soft_n.bmp of the same run */
static int listed(const char* var, unsigned frame) {
    const char* list = getenv(var);
    while (list != NULL && *list != 0) {
        if ((unsigned)strtoul(list, NULL, 10) == frame) {
            return 1;
        }
        list = strchr(list, ',');
        list = list != NULL ? list + 1 : NULL;
    }
    return 0;
}

static void read_commands(void);
static int control_on;
static void watch_threads(void);
static void log_threads(void);

/* the render thread's files, here: the pictures, and control.txt once a second (opening a file can take half a
   second on a console whose writes are watched) */
static int io_main(SceSize args, void* argp) {
    uint64_t last_control = 0, last_watch = 0, last_threads_log = 0;
    (void)args, (void)argp;
    for (;;) {
        static const int row = SCREEN_W * 3;
        uint8_t* bmp;
        char name[96];
        int y;
        SceUInt timeout = 250000;
        int got = sceKernelWaitSema(sem_shot, 1, &timeout) >= 0;
        if (control_on && now_us() - last_control >= 1000000) {
            last_control = now_us();
            read_commands();
        }
        if (now_us() - last_watch >= 500000) {
            last_watch = now_us();
            watch_threads();
        }
        if (now_us() - last_threads_log >= 2000000) {
            last_threads_log = now_us();
            log_threads();
        }
        (void)got;
        if (soft_busy) {
            static const int srow = RD_WIDTH * 3;
            static uint8_t* sb;
            if (sb == NULL && (sb = malloc(54 + srow * RD_HEIGHT)) == NULL) {
                host_log("vgl: no memory for rd_soft's picture");
            }
            if (sb != NULL) {
                uint32_t v[6] = { 54 + srow * RD_HEIGHT, 0, 54, 40, RD_WIDTH, RD_HEIGHT };
                SceUID fd;
                memset(sb, 0, 54);
                sb[0] = 'B', sb[1] = 'M';
                memcpy(sb + 2, &v[0], 4), memcpy(sb + 6, &v[1], 4), memcpy(sb + 10, &v[2], 4);
                memcpy(sb + 14, &v[3], 4), memcpy(sb + 18, &v[4], 4), memcpy(sb + 22, &v[5], 4);
                sb[26] = 1, sb[28] = 24;
                for (y = 0; y < RD_HEIGHT; y++) {   /* rd_soft's rows run top down, a BMP's bottom up */
                    const uint32_t* sp = soft_px + (RD_HEIGHT - 1 - y) * RD_WIDTH;
                    uint8_t* d = sb + 54 + y * srow;
                    int x;
                    for (x = 0; x < RD_WIDTH; x++) {
                        d[x * 3] = (uint8_t)sp[x], d[x * 3 + 1] = (uint8_t)(sp[x] >> 8), d[x * 3 + 2] = (uint8_t)(sp[x] >> 16);
                    }
                }
                sceIoMkdir(DATA_DIR "shots", 0777);
                snprintf(name, sizeof name, DATA_DIR "shots/soft_%06u.bmp", soft_no);
                fd = sceIoOpen(name, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
                if (fd >= 0) {
                    sceIoWrite(fd, sb, 54 + srow * RD_HEIGHT);
                    sceIoClose(fd);
                    host_log("vgl: picture %s (rd_soft's)", name);
                }
            }
            soft_busy = 0;
        }
        if (trace_ready == 1) {
            /* one text in memory, one write */
            size_t room = (size_t)trace_n * 96 + 256, len = 0;
            char* txt = malloc(room);
            unsigned i;
            if (txt != NULL) {
                len += snprintf(txt, room, "frame,wait,prep,gl,extras,swap,missed,uploads,up_kb,tris,game,sound,game_wait,pieces\n");
                for (i = 0; i < trace_n; i++) {
                    const TRACE_ROW* r = &trace[TRACE_SLOT(trace_at - trace_n + 1 + i)];
                    len += snprintf(txt + len, room - len, "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", trace_at - trace_n + 1 + i, r->wait,
                                    r->prep, r->gl, r->extras, r->swap, r->missed, r->uploads, r->up_kb, r->tris, r->game,
                                    r->sound, r->game_wait, r->pieces);
                }
                {
                    SceUID fd = sceIoOpen(DATA_DIR "trace.csv", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
                    if (fd >= 0) {
                        sceIoWrite(fd, txt, len);
                        sceIoClose(fd);
                    }
                    host_log("vgl: trace of %u frames written (%08X)", trace_n, fd);
                }
                free(txt);
            }
            trace_ready = 2;
        }
        if (burst_ready) {
            static uint8_t head[54];
            int k;
            uint32_t v[6] = { 54 + BURST_ROW * BURST_H, 0, 54, 40, BURST_W, BURST_H };
            memset(head, 0, 54);
            head[0] = 'B', head[1] = 'M';
            memcpy(head + 2, &v[0], 4), memcpy(head + 6, &v[1], 4), memcpy(head + 10, &v[2], 4);
            memcpy(head + 14, &v[3], 4), memcpy(head + 18, &v[4], 4), memcpy(head + 22, &v[5], 4);
            head[26] = 1, head[28] = 24;
            sceIoMkdir(DATA_DIR "shots", 0777);
            for (k = 0; k < burst_ready; k++) {
                SceUID fd;
                snprintf(name, sizeof name, DATA_DIR "shots/burst_%06u_%02d.bmp", burst_first, k);
                fd = sceIoOpen(name, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
                if (fd >= 0) {
                    sceIoWrite(fd, head, 54);
                    sceIoWrite(fd, burst_mem + (size_t)k * BURST_ROW * BURST_H, BURST_ROW * BURST_H);
                    sceIoClose(fd);
                }
            }
            host_log("vgl: burst of %d pictures from frame %u written", burst_ready, burst_first);
            burst_ready = 0;
        }
        if (!shot_busy) {
            continue;
        }
        /* kept: a picture's 1.5 MB asked of the heap each time came back NULL late in a run, and none was written */
        {
            static uint8_t* keep;
            if (keep == NULL && (keep = malloc(54 + row * SCREEN_H)) == NULL) {
                host_log("vgl: no memory for a picture");
            }
            bmp = keep;
        }
        if (bmp != NULL) {
            uint32_t v[6] = { 54 + row * SCREEN_H, 0, 54, 40, SCREEN_W, SCREEN_H };
            SceUID fd;
            memset(bmp, 0, 54);
            bmp[0] = 'B', bmp[1] = 'M';
            memcpy(bmp + 2, &v[0], 4), memcpy(bmp + 6, &v[1], 4), memcpy(bmp + 10, &v[2], 4);
            memcpy(bmp + 14, &v[3], 4), memcpy(bmp + 18, &v[4], 4), memcpy(bmp + 22, &v[5], 4);
            bmp[26] = 1, bmp[28] = 24;
            for (y = 0; y < SCREEN_H; y++) {    /* GL's rows run bottom up, as a BMP's */
                const uint8_t* s = shot_px + y * SCREEN_W * 4;
                uint8_t* d = bmp + 54 + y * row;
                int x;
                for (x = 0; x < SCREEN_W; x++) {
                    d[x * 3] = s[x * 4 + 2], d[x * 3 + 1] = s[x * 4 + 1], d[x * 3 + 2] = s[x * 4];
                }
            }
            sceIoMkdir(DATA_DIR "shots", 0777);
            snprintf(name, sizeof name, DATA_DIR "shots/%s_%06u.bmp", shot_prefix, shot_no);
            fd = sceIoOpen(name, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
            if (fd >= 0) {
                sceIoWrite(fd, bmp, 54 + row * SCREEN_H);
                sceIoClose(fd);
                host_log("vgl: picture %s", name);
            } else {
                host_log("vgl: picture %s not opened (%08X)", name, fd);
            }
        }
        shot_busy = 0;
    }
    return 0;
}

static void io_start(void) {
    SceUID th;
    sem_shot = sceKernelCreateSema("vgl_io", 0, 0, 1, NULL);
    th = sceKernelCreateThread("vgl_io", io_main, 180, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("vgl: no file thread (%08X): no pictures or control.txt", th);
    } else {
        rd_vgl_watch_thread("IO", th);
    }
}

static void save_shot(const char* prefix, unsigned no) {
    if (shot_busy) {
        return;
    }
    shot_prefix = prefix;
    if (shot_px == NULL && (shot_px = malloc(SCREEN_W * SCREEN_H * 4)) == NULL) {
        return;
    }
    glReadPixels(0, 0, SCREEN_W, SCREEN_H, GL_RGBA, GL_UNSIGNED_BYTE, shot_px);
    shot_no = no;
    shot_busy = 1;
    sceKernelSignalSema(sem_shot, 1);
}

int nl_tex_slot_of(const void* key);    /* nl/nl_tex.c */
void nl_tex_dump_slots(const char* dir, unsigned frame, const int* slots, const uint32_t* drawn, int n);

/* the frame's batches into dump_<frame>.txt, written once */
static void dump_batches(void) {
    static const char* const lists[] = { "opaque", "punch", "trans" };
    size_t room = 256 + (size_t)nbatches * 300 + (size_t)nverts * 130, n = 0;
    char* out = malloc(room);
    char name[96];
    int i;
    if (out == NULL) {
        return;
    }
    n += snprintf(out + n, room - n, "frame %u: %d batches, %d vertices, %d depths, fog %08X density %g on %d\n",
                  render_no, nbatches, nverts, nz, (unsigned)fog.color, fog.density, fog_on);
    for (i = 0; i < nbatches && n < room - 300; i++) {
        const BATCH* b = &batches[i];
        const RD_STATE* s = &b->s;
        const VTX* v = &verts[b->first];
        float dlo = 2.0f, dhi = -1.0f;
        int k;
        for (k = 0; k < b->count; k++) {
            const VTX* q = &verts[b->first + k];
            float d = q->w > 0 ? q->z / q->w : 0;
            dlo = d < dlo ? d : dlo;
            dhi = d > dhi ? d : dhi;
        }
        n += snprintf(out + n, room - n, "%s", "");
        n += snprintf(out + n, room - n, "d %.5f..%.5f ", dlo, dhi);
        n += snprintf(out + n, room - n,
                      "%4d %-6s n %4d slot %03X s %u tex %dx%d f%d pal %d sh %d ta %d ua %d bil %d off %d fog %d uv %X "
                      "depth %d zw %d blend %d/%d | v0 %.1f,%.1f d %.5f c %02X%02X%02X%02X\n",
                      i, lists[b->list], b->count / 3, b->tex ? (unsigned)nl_tex_slot_of(b->tex->key) & 0xFFFu : 0xFFFu,
                      b->tex ? (unsigned)b->tex->serial : 0u, b->tex ? b->tex->w : 0, b->tex ? b->tex->h : 0,
                      b->tex ? b->tex->format : -1, s->palette, s->shading, s->tex_alpha, s->use_alpha, s->bilinear,
                      s->offset, s->fog, s->uv_mode, s->depth, s->zwrite, s->src, s->dst,
                      v->w > 0 ? (v->x / v->w - ndc_bx) / ndc_kx : 0, v->w > 0 ? (1 - v->y / v->w) * 240 : 0,
                      v->w > 0 ? v->z / v->w : 0, v->base[3], v->base[0], v->base[1], v->base[2]);
        /* a small batch's every vertex: x, y in the game's pixels, its depth, the game's z (1/w), u, v, colours */
        for (k = 0; b->count <= 3000 && k < b->count && n < room - 100; k++) {
            const VTX* q = &verts[b->first + k];
            float iw = q->w > 0 ? 1.0f / q->w : 0;
            n += snprintf(out + n, room - n, "    %8.2f %8.2f d %.7f z %.7f uv %.4f %.4f c %02X%02X%02X%02X o %02X%02X%02X%02X\n",
                          (q->x * iw - ndc_bx) / ndc_kx, (1 - q->y * iw) * 240, q->z * iw, q->fw > 0 ? 1.0f / q->fw : 0, q->u, q->v,
                          q->base[3], q->base[0], q->base[1], q->base[2], q->offs[3], q->offs[0], q->offs[1], q->offs[2]);
        }
    }
    /* the slots drawn with, each once: their sources and texels (nl_tex.c) */
    {
        static int slots[1024];
        static uint32_t drawn[1024];
        int ns = 0, j;
        for (i = 0; i < nbatches; i++) {
            int sl = batches[i].tex ? nl_tex_slot_of(batches[i].tex->key) : -1;
            if (sl < 0) {
                continue;
            }
            for (j = 0; j < ns && slots[j] != sl; j++) {
            }
            if (j == ns && ns < 1024) {
                slots[ns] = sl, drawn[ns++] = batches[i].tex->serial;
            }
        }
        nl_tex_dump_slots(DATA_DIR, drawing_frame, slots, drawn, ns);
    }
    /* on the card writer's thread: written here, the render thread held 2 s on a slow card (the whole capture 27 s,
       its frames stopped) */
    snprintf(name, sizeof name, DATA_DIR "dump_%06u.txt", drawing_frame);
    vita_write_later_own(name, out, n, 0);
    host_log("vgl: batches to %s (the card writer's)", name);
}

/* ux0:data/mvc_2/control.txt, written by a tool on the PC: "<number> <words>" with shot, dump or perf. Done once
   for each new number; the file is never deleted here, so a tool's own write of it (a transaction: the old file
   moved aside, the new one renamed in) is not raced */
static int control_last = -1;
/* MVC2_CONTROL=1: control.txt read once a second. Off by default: on this console a file's open can take half a
   second, and an open on one thread then holds up the game's own opens (its loads) */
/* "gputime": for this many frames, the GPU waited for after each (glFinish), its time logged: costs the overlap */
static int gpu_time_left;
static uint64_t gpu_time_sum, gpu_time_worst;
static unsigned gpu_time_frames;

/* the number in control.txt when the game starts: a command from an earlier run is not done again */
static void control_start(void) {
    char buf[32];
    SceUID fd = sceIoOpen(DATA_DIR "control.txt", SCE_O_RDONLY, 0);
    int n;
    control_last = 0;
    if (fd >= 0) {
        n = sceIoRead(fd, buf, sizeof buf - 1);
        sceIoClose(fd);
        buf[n > 0 ? n : 0] = 0;
        sscanf(buf, "%d", &control_last);
    }
}

static void read_commands(void) {
    int last = control_last;
    char buf[128];
    SceUID fd = sceIoOpen(DATA_DIR "control.txt", SCE_O_RDONLY, 0);
    int n, seq;
    if (fd < 0) {
        return;
    }
    n = sceIoRead(fd, buf, sizeof buf - 1);
    sceIoClose(fd);
    buf[n > 0 ? n : 0] = 0;
    if (sscanf(buf, "%d", &seq) != 1 || seq == last) {
        return;
    }
    control_last = seq;
    if (strstr(buf, "shot") != NULL) {
        __sync_fetch_and_or(&requests, RD_VGL_SHOT);
    }
    if (strstr(buf, "dump") != NULL) {
        __sync_fetch_and_or(&requests, RD_VGL_DUMP);
    }
    if (strstr(buf, "perf") != NULL) {
        __sync_fetch_and_or(&requests, RD_VGL_PERF);
    }
    if (strstr(buf, "gputime") != NULL) {
        gpu_time_left = 120;
    }
    host_log("vgl: control.txt: %s", buf);
}

/* ---- the port's own pictures (app0:assets, from ports/tools/vita_assets.py): 960 by 544, RGB 565 ---- */

#define PIC_W 960
#define PIC_H 544

/* a picture as a GL texture (0 when it could not be read) */
static GLuint pic_load(const char* name) {
    char path[96];
    GLuint t = 0;
    size_t n = (size_t)PIC_W * PIC_H * 2;
    uint16_t* px = malloc(n);
    snprintf(path, sizeof path, "app0:assets/%s.565", name);
    /* in one read (stdio's fread of it went 1 KB at a time: a thousand requests for a picture) */
    if (px != NULL && vita_read_into(path, px, n)) {
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        cur.tex = t;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, PIC_W, PIC_H, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    } else {
        host_log("vgl: picture %s not read", path);
    }
    free(px);
    return t;
}

/* a 1 by 1 texture of one colour (for a bar) */
static GLuint pic_colour(uint8_t r, uint8_t g, uint8_t b) {
    GLuint t;
    uint16_t px = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | b >> 3);
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    cur.tex = t;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, &px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}

/* the screen's pixels x0..x1, y0..y1 (top down) from the texture's u0..u1, v0..v1 (0 to 1), opaque (or blended by the
   texel's alpha), over what is there; the viewport and scissor left whole */
static void pic_draw_as(GLuint tex, float tw, float th, float x0, float y0, float x1, float y1, float u0, float v0,
                        float u1, float v1, int blend);
static void pic_draw(GLuint tex, float tw, float th, float x0, float y0, float x1, float y1, float u0, float v0, float u1,
                     float v1) {
    pic_draw_as(tex, tw, th, x0, y0, x1, y1, u0, v0, u1, v1, 0);
}
static void pic_draw_as(GLuint tex, float tw, float th, float x0, float y0, float x1, float y1, float u0, float v0,
                        float u1, float v1, int blend) {
    static const float zero[4] = { 0, 0, 0, 0 }, decal[4] = { 0, 0, 0, 1 };
    float size[4] = { 0, 0, tw, th };
    float nx0 = x0 / SCREEN_W * 2 - 1, nx1 = x1 / SCREEN_W * 2 - 1, ny0 = 1 - y0 / SCREEN_H * 2, ny1 = 1 - y1 / SCREEN_H * 2;
    const float xy[6][4] = { { nx0, ny0, u0, v0 }, { nx1, ny0, u1, v0 }, { nx0, ny1, u0, v1 },
                             { nx0, ny1, u0, v1 }, { nx1, ny0, u1, v0 }, { nx1, ny1, u1, v1 } };
    VTX q[6];
    int i, op;
    if (tex == 0) {
        return;
    }
    memset(q, 0, sizeof q);
    for (i = 0; i < 6; i++) {
        q[i].x = xy[i][0], q[i].y = xy[i][1], q[i].z = 0.0f, q[i].w = 1.0f, q[i].u = xy[i][2], q[i].v = xy[i][3];
        memcpy(q[i].clamp, no_clamp, sizeof no_clamp);
        q[i].fw = 1.0f;
        memset(q[i].base, 255, 4);
    }
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    op = program_for(P_TEX + P_SHADE * 4);    /* decal */
    use_program(op);
    set_uniform(op, 0, progs[op].shade, decal);
    set_uniform(op, 1, progs[op].fog, zero);
    set_uniform(op, 2, progs[op].fog_color, zero);
    set_uniform(op, 3, progs[op].misc, size);
    glBindTexture(GL_TEXTURE_2D, tex);
    cur.tex = tex;
    if (blend) {
        set_blend(1, RD_SRC_ALPHA, RD_INV_SRC_ALPHA);
    } else {
        set_blend(0, RD_ONE, RD_ZERO);
    }
    set_depth(RD_ALWAYS, 0);
    attribs(q);
    glDrawArrays(GL_TRIANGLES, 0, 6);
}

/* the pictures read while the game runs: ORIGINAL's borders (at the start, and when ASPECT_RATIO or BORDERS change
   in a menu) and OPTION's DISPLAY FILTERS previews. A thread of their own reads each a strip at a time (the heap has no
   room for a whole picture once the game runs, and the render thread never waits on the card: a border's whole read
   held the screen a second), the render thread puts each strip in its texture (lp_poll). Each kept once read */
enum { LP_PREVIEW_WIDE, LP_PREVIEW_43, LP_BORDERS, LP_BORDERS2, LP_BORDERS3, LP_PICS };
#define LP_ROWS 136     /* 255 KB a strip: four requests of the card for a picture */
static const char* const lp_names[LP_PICS] = { "preview_wide", "preview_43", "borders", "borders2", "borders3" };
static struct {
    GLuint tex[LP_PICS];
    int put[LP_PICS];               /* the rows in each texture (the render thread's) */
    volatile unsigned wanted;       /* the pictures asked for, a bit each */
    volatile int full, pic, y, n;   /* the strip read and not put yet: its picture, first row and rows */
    SceUID thread, sema;
} lp = { { 0 }, { 0 }, 0, 0, 0, 0, 0, -1, -1 };
static uint16_t lp_strip[PIC_W * LP_ROWS];

static int lp_main(SceSize args, void* argp) {
    int read[LP_PICS] = { 0 }, pic, i;
    (void)args, (void)argp;
    for (;;) {
        sceKernelWaitSema(lp.sema, 1, NULL);
        for (;;) {
            char path[64];
            uint64_t t0 = now_us();
            SceUID fd;
            for (pic = -1, i = 0; i < LP_PICS && pic < 0; i++) {
                if ((lp.wanted >> i & 1) && read[i] < PIC_H) {
                    pic = i;
                }
            }
            if (pic < 0) {
                break;
            }
            snprintf(path, sizeof path, "app0:assets/%s.565", lp_names[pic]);
            fd = sceIoOpen(path, SCE_O_RDONLY, 0);
            if (fd < 0) {
                host_log("vgl: picture %s not read (%08X)", path, (unsigned)fd);
                read[pic] = PIC_H;
                continue;
            }
            while (read[pic] < PIC_H) {
                int n = PIC_H - read[pic] < LP_ROWS ? PIC_H - read[pic] : LP_ROWS;
                while (lp.full) {
                    sceKernelDelayThread(2000);     /* the render thread puts the last strip at its next frame */
                }
                if (sceIoRead(fd, lp_strip, (SceSize)(PIC_W * 2 * n)) != PIC_W * 2 * n) {
                    host_log("vgl: picture %s not read whole", path);
                    read[pic] = PIC_H;
                    break;
                }
                lp.pic = pic, lp.y = read[pic], lp.n = n;
                __sync_synchronize();
                lp.full = 1;
                read[pic] += n;
            }
            sceIoClose(fd);
            host_log("vgl: picture %s read in %.0f ms", lp_names[pic], (now_us() - t0) / 1000.0);
        }
    }
    return 0;
}

/* a picture asked for (any thread): read once, kept */
static void lp_want(int pic) {
    if (lp.wanted >> pic & 1) {
        return;
    }
    if (lp.thread < 0) {
        lp.sema = sceKernelCreateSema("vgl_pics", 0, 0, 1, NULL);
        /* low, on core 2 with the other readers */
        lp.thread = sceKernelCreateThread("vgl_pics", lp_main, 191, 16 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (lp.thread < 0 || sceKernelStartThread(lp.thread, 0, NULL) < 0) {
            host_log("vgl: no thread for the pictures (%08X)", (unsigned)lp.thread);
            return;
        }
    }
    __sync_fetch_and_or(&lp.wanted, 1u << pic);
    sceKernelSignalSema(lp.sema, 1);
}

/* the render thread's, each frame: the strip read put in its picture's texture */
static void lp_poll(void) {
    int p;
    if (!lp.full) {
        return;
    }
    p = lp.pic;
    if (lp.tex[p] == 0) {
        glGenTextures(1, &lp.tex[p]);
        glBindTexture(GL_TEXTURE_2D, lp.tex[p]);
        cur.tex = lp.tex[p];
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, PIC_W, PIC_H, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glBindTexture(GL_TEXTURE_2D, lp.tex[p]);
    cur.tex = lp.tex[p];
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, lp.y, PIC_W, lp.n, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, lp_strip);
    lp.put[p] = lp.y + lp.n;
    __sync_synchronize();
    lp.full = 0;
}

/* a picture's texture once it is whole, else 0 */
static GLuint lp_ready(int p) {
    return lp.put[p] >= PIC_H ? lp.tex[p] : 0;
}

/* ASPECT_RATIO=ORIGINAL: the pillars beside the game's 4:3 drawn from Borders.png (its middle, where the game is,
   transparent in the PNG, is not drawn) */
static GLuint borders_tex;
static int borders_art = 1;     /* BORDERS (env.txt): ARTWORK1 (the default) borders.565, ARTWORK2 borders2.565, ARTWORK3
                                   borders3.565, NONE black */

/* the borders' picture BORDERS asks for, read by the pictures' thread: none drawn until it is whole */
static void borders_pick(void) {
    int want = PILLARED() ? borders_art : 0;
    borders_tex = 0;
    if (want != 0) {
        lp_want(LP_BORDERS + want - 1);
        borders_tex = lp_ready(LP_BORDERS + want - 1);
    }
}

/* OPTION's DISPLAY (game/display_glue.c): ASPECT_RATIO and CRT_FILTER changed in the environment, read again at the next
   frame; its DISPLAY FILTERS preview's picture (WIDE's, or the 4:3 one for ORIGINAL and STRETCHED) asked for */
static volatile int display_apply;

void rd_vgl_display_apply(void) {
    display_apply = 1;
}

void rd_vgl_preview_want(int wide) {
    lp_want(wide ? LP_PREVIEW_WIDE : LP_PREVIEW_43);
}

int rd_vgl_preview_ready(int wide) {
    return lp.put[wide ? LP_PREVIEW_WIDE : LP_PREVIEW_43] >= PIC_H;
}

/* the render thread's, before each frame: a strip put, the display's settings read again, the borders asked for */
static void aspect_setup(void);
static void pics_service(void) {
    lp_poll();
    if (display_apply) {
        display_apply = 0;
        aspect_setup();
    }
    borders_pick();
}

static void draw_borders(void) {
    float r0 = view_x0 + view_w;
    if (!PILLARED() || borders_tex == 0) {
        return;
    }
    pic_draw(borders_tex, PIC_W, PIC_H, 0, 0, view_x0, SCREEN_H, 0, 0, view_x0 / PIC_W, 1);
    pic_draw(borders_tex, PIC_W, PIC_H, r0, 0, SCREEN_W, SCREEN_H, r0 / PIC_W, 0, 1, 1);
}

/* CRT_FILTER (env.txt): a CRT's look over the game's view as naoh-ac's display filters make it (its main.c: "crt
   filter / vignette baking"): the pattern (dark lines, a grid, an aperture grille's tints, the edges darkened) baked
   once on the CPU into an RGBA texture the view's size, at the screen's own pixels, then one quad a frame blended over
   the game's picture by the texel's alpha (the program the overlay already uses: no shader of its own). Only the
   view: ORIGINAL's sides, the port's text (the online HUD, the names), its menus and the debug tools stay clear. The
   game's picture is all it touches, never its state: not one of a room's matches (net_room.c) */
const char* const rd_vgl_crt_env[RD_CRT_KINDS] = { "OFF", "SCANLINES", "SCANLINES_HEAVY", "GRID", "GRID_HEAVY",
                                                   "CURVED", "LIGHT_SCANLINES", "RGB_MASK", "INTERLACE" };
enum { CRT_OFF, CRT_SCAN, CRT_SCAN_HEAVY, CRT_GRID, CRT_GRID_HEAVY, CRT_CURVED, CRT_LIGHT, CRT_RGB, CRT_INTERLACE };
static int crt_mode;                    /* CRT_FILTER's, read with ASPECT_RATIO (aspect_setup) */
/* two sizes kept: [0] the game's view, [1] the whole screen (the menus over the game: the rooms', the session's
   end) when the view is narrower (ORIGINAL) */
static int crt_baked[2] = { -1, -1 }, crt_baked_w[2];  /* what crt_tex holds */
static GLuint crt_tex[2][2];            /* each size's INTERLACE two fields, the rest's one */

#define CRT_RGBA(r, g, b, a) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | (uint32_t)(a) << 24)

/* straight-alpha "over" of one texel on another, as naoh-ac's blend_over: overlapping lines darken as two blended
   draws would */
static uint32_t crt_over(uint32_t dst, uint32_t src) {
    int sa = (int)(src >> 24), da = (int)(dst >> 24), oa, k, c, out = 0;
    if (sa <= 0) {
        return dst;
    }
    if (sa >= 255) {
        return src;
    }
    oa = sa + da * (255 - sa) / 255;
    if (oa <= 0) {
        return 0;
    }
    k = da * (255 - sa) / 255;
    for (c = 0; c < 24; c += 8) {
        int sc = (int)(src >> c & 255), dc = (int)(dst >> c & 255);
        out |= ((sc * sa + dc * k) / oa) << c;
    }
    return (uint32_t)out | (uint32_t)oa << 24;
}

static void crt_rows(uint32_t* px, int w, int h, int first, int step, int thick, uint32_t c, int blend) {
    int x, y, t;
    for (y = first; y < h; y += step) {
        for (t = 0; t < thick && y + t < h; t++) {
            uint32_t* r = px + (size_t)(y + t) * w;
            for (x = 0; x < w; x++) {
                r[x] = blend ? crt_over(r[x], c) : c;
            }
        }
    }
}

static void crt_columns(uint32_t* px, int w, int h, int step, uint32_t c) {
    int x, y;
    for (y = 0; y < h; y++) {
        uint32_t* r = px + (size_t)y * w;
        for (x = 0; x < w; x += step) {
            r[x] = crt_over(r[x], c);
        }
    }
}

/* the edges darkened, frac_y of the height at the top and bottom and frac_x of the width at the sides, from peak to
   nothing (naoh-ac's bake_vignette) */
static void crt_vignette(uint32_t* px, int w, int h, float frac_y, float frac_x, int peak_y, int peak_x) {
    int vy = (int)(h * frac_y), vx = (int)(w * frac_x), i, x, y;
    /* the rows are each one texel across until the sides are darkened: the top's and bottom's worked out once a row */
    for (i = 0; i < vy; i++) {
        uint32_t c = CRT_RGBA(0, 0, 0, (vy - i) * peak_y / vy);
        uint32_t top = crt_over(px[(size_t)i * w], c), bottom = crt_over(px[(size_t)(h - 1 - i) * w], c);
        for (x = 0; x < w; x++) {
            px[(size_t)i * w + x] = top;
            px[(size_t)(h - 1 - i) * w + x] = bottom;
        }
    }
    for (i = 0; i < vx; i++) {
        uint32_t c = CRT_RGBA(0, 0, 0, (vx - i) * peak_x / vx);
        for (y = 0; y < h; y++) {
            px[(size_t)y * w + i] = crt_over(px[(size_t)y * w + i], c);
            px[(size_t)y * w + w - 1 - i] = crt_over(px[(size_t)y * w + w - 1 - i], c);
        }
    }
}

/* one pattern at w by h (field: INTERLACE's second, its dark rows two lower) */
static void crt_pattern(uint32_t* px, int w, int h, int mode, int field) {
    memset(px, 0, (size_t)w * h * 4);
    switch (mode) {
    case CRT_SCAN:
        crt_rows(px, w, h, 0, 2, 1, CRT_RGBA(0, 0, 0, 90), 0);
        break;
    case CRT_SCAN_HEAVY:            /* thicker lines, closer together, much darker */
        crt_rows(px, w, h, 0, 3, 2, CRT_RGBA(0, 0, 0, 190), 0);
        break;
    case CRT_GRID:
        crt_rows(px, w, h, 0, 2, 1, CRT_RGBA(0, 0, 0, 90), 0);
        crt_columns(px, w, h, 3, CRT_RGBA(0, 0, 0, 60));
        break;
    case CRT_GRID_HEAVY:
        crt_rows(px, w, h, 0, 2, 1, CRT_RGBA(0, 0, 0, 150), 0);
        crt_columns(px, w, h, 2, CRT_RGBA(0, 0, 0, 110));
        break;
    case CRT_CURVED:                /* a curved tube's darker edges (the picture itself kept flat) */
        crt_rows(px, w, h, 0, 2, 1, CRT_RGBA(0, 0, 0, 70), 0);
        crt_vignette(px, w, h, 0.12f, 0.08f, 180, 150);
        break;
    case CRT_LIGHT:
        crt_rows(px, w, h, 0, 2, 1, CRT_RGBA(0, 0, 0, 40), 0);
        break;
    case CRT_RGB: {                 /* an aperture grille: red, green and blue columns two pixels wide, then lines */
        static const uint32_t tint[3] = { CRT_RGBA(255, 60, 60, 70), CRT_RGBA(60, 255, 60, 70),
                                          CRT_RGBA(60, 60, 255, 70) };
        uint32_t lined[3];
        int x, y, k;
        for (k = 0; k < 3; k++) {
            lined[k] = crt_over(tint[k], CRT_RGBA(0, 0, 0, 60));   /* the six texels it has, worked out once */
        }
        for (y = 0; y < h; y++) {
            const uint32_t* t = y % 2 == 0 ? lined : tint;
            for (x = 0; x < w; x++) {
                px[(size_t)y * w + x] = t[x / 2 % 3];
            }
        }
        break;
    }
    case CRT_INTERLACE:             /* two rows dark of each four, the two fields' in turn */
        crt_rows(px, w, h, field * 2, 4, 2, CRT_RGBA(0, 0, 0, 200), 0);
        break;
    }
}

/* the textures for crt_mode w wide in size k: made again only when either changes (the settings menu's close) */
static void crt_bake(int k, int w) {
    int h = SCREEN_H, f, fields = crt_mode == CRT_INTERLACE ? 2 : 1;
    uint64_t t0 = now_us();
    uint32_t* px;
    for (f = 0; f < 2; f++) {
        if (crt_tex[k][f] != 0) {
            glDeleteTextures(1, &crt_tex[k][f]);
            crt_tex[k][f] = 0;
        }
    }
    crt_baked[k] = crt_mode, crt_baked_w[k] = w;
    if (crt_mode == CRT_OFF) {
        return;
    }
    px = malloc((size_t)w * h * 4);
    if (px == NULL) {
        host_log("vgl: CRT_FILTER %s: no room for its %dx%d picture", rd_vgl_crt_env[crt_mode], w, h);
        return;
    }
    for (f = 0; f < fields; f++) {
        crt_pattern(px, w, h, crt_mode, f);
        glGenTextures(1, &crt_tex[k][f]);
        glBindTexture(GL_TEXTURE_2D, crt_tex[k][f]);
        cur.tex = crt_tex[k][f];
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    free(px);
    host_log("vgl: CRT_FILTER %s: %dx%d baked in %.1f ms", rd_vgl_crt_env[crt_mode], w, h, (now_us() - t0) / 1000.0);
}

/* over x0 to x0 + w of the screen: one quad, pixel for pixel. INTERLACE's fields swap every 4 frames (15 times a
   second, as naoh-ac's; counted by the screen's swaps, the menus' too) */
static unsigned crt_swaps;
static float crt_skip0 = SCREEN_H, crt_skip1 = SCREEN_H;   /* rows the filter leaves out: DISPLAY FILTERS' preview's band */

static void draw_crt_at(float x0, float w) {
    int k = (int)w != (int)view_w;
    GLuint tex;
    if (crt_baked[k] != crt_mode || crt_baked_w[k] != (int)w) {
        crt_bake(k, (int)w);
    }
    if (crt_mode == CRT_OFF) {
        return;
    }
    tex = crt_tex[k][crt_mode == CRT_INTERLACE && crt_tex[k][1] != 0 && (crt_swaps++ >> 2 & 1)];
    if (tex == 0) {
        return;
    }
    set_cull(0);
    pic_draw_as(tex, w, SCREEN_H, x0, 0, x0 + w, crt_skip0, 0, 0, 1, crt_skip0 / SCREEN_H, 1);
    if (crt_skip1 < SCREEN_H) {
        pic_draw_as(tex, w, SCREEN_H, x0, crt_skip1, x0 + w, SCREEN_H, 0, crt_skip1 / SCREEN_H, 1, 1, 1);
    }
}

/* the game's frame: its view, after its last batch (before the debug overlays) */
static void draw_crt(void) {
    draw_crt_at(view_x0, view_w);
    crt_skip0 = crt_skip1 = SCREEN_H;
}

/* the frame being drawn's words of the port's: copied from it before it goes back to the game (which fills it again
   while it is drawn: read from it, the word flickered) */
static struct {
    RD_GAME_ITEM items[RD_GAME_ITEMS];
    int nitems;
    char hud[64];
    char names[2][32];
    int names_y;
} drawn;

static void drawn_keep(const VFRAME* v) {
    drawn.nitems = v->nitems;
    memcpy(drawn.items, v->items, sizeof drawn.items[0] * (size_t)v->nitems);
    memcpy(drawn.hud, v->hud, sizeof drawn.hud);
    memcpy(drawn.names, v->names, sizeof drawn.names);
    drawn.names_y = v->names_y;
}

float rd_vgl_view_right(void) {
    return view_x0 + view_w;
}

/* DISPLAY FILTERS' preview over the game's view, under the port's words and the CRT filter: WIDE's picture whole, or the
   4:3 one's middle (720 of its 960, the borders its sides) on ORIGINAL's view or stretched on STRETCHED's; black until
   it is read; darkened by the screen's fade (alpha) */
static void draw_preview(int wide, float alpha) {
    GLuint tex = lp_ready(wide ? LP_PREVIEW_WIDE : LP_PREVIEW_43);
    float x1 = view_x0 + view_w, u0 = wide ? 0.0f : 120.0f / PIC_W, u1 = wide ? 1.0f : 840.0f / PIC_W;
    unsigned dark = (unsigned)((1.0f - (tex != 0 ? alpha : 0.0f)) * 255.0f + 0.5f) << 24;
    RD2D_VTX q[6] = { { view_x0, 0, 0, 0, dark }, { x1, 0, 1, 0, dark }, { view_x0, SCREEN_H, 0, 1, dark },
                      { view_x0, SCREEN_H, 0, 1, dark }, { x1, 0, 1, 0, dark }, { x1, SCREEN_H, 1, 1, dark } };
    set_cull(0);
    pic_draw(tex, PIC_W, PIC_H, view_x0, 0, x1, SCREEN_H, u0, 0, u1, 1);
    if (dark >> 24 != 0) {
        rd_vgl_2d_draw(0, q, 6);
    }
}

/* the port's words and pictures on the frame drawn (rd_vgl_game_item), the game's pixels to the screen's */
static void draw_game_label(void) {
    float k = SCREEN_H / (float)RD_HEIGHT;
    int i;
    mg_game_service();
    for (i = 0; i < drawn.nitems; i++) {
        if (drawn.items[i].kind == RD_GI_PREVIEW) {
            draw_preview(drawn.items[i].arg, drawn.items[i].a);
        }
        if (drawn.items[i].kind == RD_GI_BAND) {
            /* the preview's band (the filter's name and help): over the filtered picture, itself not filtered */
            crt_skip0 = floorf((drawn.items[i].y - drawn.items[i].h * 0.5f) * k);
            crt_skip1 = ceilf((drawn.items[i].y + drawn.items[i].h * 0.5f) * k);
        }
    }
    for (i = 0; i < drawn.nitems; i++) {
        const RD_GAME_ITEM* it = &drawn.items[i];
        if (it->kind != RD_GI_PREVIEW) {
            mg_game_item(it, view_x0 + (it->x - game_x0) * view_w / game_w, it->y * k, it->h * k);
        }
    }
    mg_game_flush();
}

/* the first start's screen while the disc's files are unpacked (rd_vgl_boot_progress): First_boot.png, its black bar
   filled in yellow from the left as far as the unpacking has come */
#define BOOT_BAR_X0 45.0f   /* inside the picture's black bar (42 to 392, 240 to 270): a 3-pixel black frame kept */
#define BOOT_BAR_X1 390.0f
#define BOOT_BAR_Y0 243.0f
#define BOOT_BAR_Y1 268.0f
static volatile int boot_on, boot_permille, boot_shown;
static GLuint boot_tex, boot_bar_tex;

void rd_vgl_boot_progress(int permille) {
    if (permille < 0) {
        boot_on = 0;
        return;
    }
    boot_permille = permille > 1000 ? 1000 : permille;
    if (!boot_on) {
        host_log("vgl: the first start's screen on");
    }
    boot_on = 1;
}

/* no game data found: Warning.png, until the program is left (the PS button) */
static volatile int warn_on;
static GLuint warn_tex;

void rd_vgl_warning(void) {
    warn_on = 1;
}

static void draw_warning(void) {
    if (warn_tex == 0) {
        warn_tex = pic_load("warning");
    }
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    pic_draw(warn_tex, PIC_W, PIC_H, 0, 0, SCREEN_W, SCREEN_H, 0, 0, 1, 1);
    swap_now(0);
}

static void draw_boot(void) {
    static int drawn;
    float x1;
    if (boot_tex == 0) {
        host_log("vgl: the first start's screen: loading its picture");
        boot_tex = pic_load("first_boot");
        boot_bar_tex = pic_colour(250, 200, 20);
        host_log("vgl: the first start's screen: picture %u", (unsigned)boot_tex);
    }
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    pic_draw(boot_tex, PIC_W, PIC_H, 0, 0, SCREEN_W, SCREEN_H, 0, 0, 1, 1);
    x1 = BOOT_BAR_X0 + (BOOT_BAR_X1 - BOOT_BAR_X0) * boot_permille / 1000.0f;
    if (x1 > BOOT_BAR_X0) {
        pic_draw(boot_bar_tex, 1, 1, BOOT_BAR_X0, BOOT_BAR_Y0, x1, BOOT_BAR_Y1, 0, 0, 1, 1);
    }
    swap_now(0);
    if (drawn++ == 0) {
        host_log("vgl: the first start's screen drawn");
    }
    boot_shown = 1;
}

/* the first start's screen up before the unpacking starts writing: its picture read from app0: first, as the
   unpacking's long writes to the card held that read up for more than a minute (the vitaGL splash shown meanwhile) */
void rd_vgl_boot_wait(void) {
    int i;
    for (i = 0; i < 300 && !boot_shown; i++) {
        sceKernelDelayThread(10000);
    }
    if (!boot_shown) {
        host_log("vgl: the first start's screen not up after 3 s");
    }
}

/* ---- the render thread ---- */

static void draw_frame(void) {
    uint64_t t0 = now_us();
    int i;
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    cur.depth_mask = 1;
    glClearColor(0, 0, 0, 1);
    glClearDepthf(0.0f);
    {
        uint64_t g0 = now_us();
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        gl_step("the clear", g0);
    }
    draw_borders();
    glViewport((GLint)view_x0, 0, (GLsizei)view_w, SCREEN_H);
    /* the GXM clips only to its region: without the scissor a triangle past the game's sides is drawn into the
       pillars (and costs their pixels) */
    glEnable(GL_SCISSOR_TEST);
    glScissor((GLint)view_x0, 0, (GLsizei)view_w, SCREEN_H);
    if (palette_serial != palette_uploaded && hwpal > 0) {
        hwpal_upload();
    }
    if (palette_serial != palette_uploaded) {
        palette_uploaded = palette_serial;
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, pal_tex);
        {
            static uint8_t rgba[1024 * 4];
            for (i = 0; i < 1024; i++) {
                rgba[i * 4] = (uint8_t)(palette[i] >> 16), rgba[i * 4 + 1] = (uint8_t)(palette[i] >> 8);
                rgba[i * 4 + 2] = (uint8_t)palette[i], rgba[i * 4 + 3] = (uint8_t)(palette[i] >> 24);
            }
            uint64_t g0 = now_us();
            static int made;
            if (!made) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1024, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
                made = 1;
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1024, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
            }
            gl_step("the palette", g0);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    if (fog_on) {
        static uint8_t table[128];
        static uint8_t last[128];
        for (i = 0; i < 128; i++) {
            table[i] = (uint8_t)(fog.table[i] * 255.0f + 0.5f);
        }
        if (memcmp(table, last, sizeof table) != 0) {
            memcpy(last, table, sizeof table);
            glActiveTexture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, fog_tex);
            static int made;
            uint64_t g0 = now_us();
            if (!made) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 128, 1, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, table);
                made = 1;
            } else {
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 128, 1, GL_LUMINANCE, GL_UNSIGNED_BYTE, table);
            }
            gl_step("the fog table", g0);
            glActiveTexture(GL_TEXTURE0);
        }
    }
    /* the background, filling the depth buffer with its plane */
    {
        static const RD_STATE plain = { RD_OPAQUE, RD_ALWAYS, 1, RD_ONE, RD_ZERO, 0, 1, 0, 0, 0, 0, RD_FOG_NONE };
        BATCH b;
        memset(&b, 0, sizeof b);
        b.s = plain;
        b.list = RD_OPAQUE;
        b.count = 6;
        /* its own six below: not the frame's attributes, which draw_batch would set again were the frame before's
           last batch a GPU model's (the background then drawn from the frame's first six vertices) */
        tl_attribs_on = 0;
        attribs(background);
        {
            static const uint8_t order[6] = { 0, 1, 2, 2, 1, 3 };
            VTX six[6];
            for (i = 0; i < 6; i++) {
                six[i] = background[order[i]];
            }
            attribs(six);
            draw_batch(&b);
        }
    }
    if (vbo_on > 0 && verts == vring[vring_slot]) {
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        vglBufferData(GL_ARRAY_BUFFER, verts);
        attribs(NULL);          /* offsets in the buffer */
        glBindBuffer(GL_ARRAY_BUFFER, 0);   /* the attributes keep it; the overlay's from its own array */
    } else {
        attribs(verts);
    }
    for (i = 0; i < nbatches; i++) {
        uint64_t g0 = now_us();
        draw_batch(&batches[i]);
        gl_step(batches[i].list == RD_TRANS ? "a translucent batch's draw" : "an opaque or punch batch's draw", g0);
    }
    draw_game_label();
    draw_crt();
    if (overlay_on && overlay_tex != 0) {
        /* in the left pillar, over everything */
        static const float zero[4] = { 0, 0, 0, 0 }, decal[4] = { 0, 0, 0, 1 }, size[4] = { 0, 0, OV_W, OV_H };
        float x0 = 2.0f / SCREEN_W * 2 - 1, x1 = (2.0f + OV_W) / SCREEN_W * 2 - 1;
        /* WIDE has no pillar: below the gauges then */
        float top = aspect_mode == ASPECT_WIDE ? 140.0f : 2.0f;
        float y0 = 1 - top / SCREEN_H * 2, y1 = 1 - (top + OV_H) / SCREEN_H * 2;
        VTX q[6];
        const float xy[6][4] = { { x0, y0, 0, 0 }, { x1, y0, 1, 0 }, { x0, y1, 0, 1 },
                                 { x0, y1, 0, 1 }, { x1, y0, 1, 0 }, { x1, y1, 1, 1 } };
        memset(q, 0, sizeof q);
        for (i = 0; i < 6; i++) {
            q[i].x = xy[i][0], q[i].y = xy[i][1], q[i].z = 0.0f, q[i].w = 1.0f, q[i].u = xy[i][2], q[i].v = xy[i][3];
            memcpy(q[i].clamp, no_clamp, sizeof no_clamp);
            q[i].fw = 1.0f;
            memset(q[i].base, 255, 4);
        }
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, SCREEN_W, SCREEN_H);
        const int op = program_for(P_TEX + P_SHADE * 4);    /* decal, the texel's alpha */
        use_program(op);
        set_uniform(op, 0, progs[op].shade, decal);
        set_uniform(op, 1, progs[op].fog, zero);
        set_uniform(op, 2, progs[op].fog_color, zero);
        set_uniform(op, 3, progs[op].misc, size);
        glBindTexture(GL_TEXTURE_2D, overlay_tex);
        cur.tex = overlay_tex;
        set_blend(1, RD_SRC_ALPHA, RD_INV_SRC_ALPHA);
        set_depth(RD_ALWAYS, 0);
        attribs(q);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    if (dbg_menu_open() && dmenu_update()) {
        /* the debug menu, in the middle, over everything */
        static const float zero[4] = { 0, 0, 0, 0 }, decal[4] = { 0, 0, 0, 1 }, size[4] = { 0, 0, DM_W, DM_H };
        float w = DM_W * 1.5f, h = DM_H * 1.5f, left = (SCREEN_W - w) * 0.5f, top = (SCREEN_H - h) * 0.5f;
        float x0 = left / SCREEN_W * 2 - 1, x1 = (left + w) / SCREEN_W * 2 - 1;
        float y0 = 1 - top / SCREEN_H * 2, y1 = 1 - (top + h) / SCREEN_H * 2;
        VTX q[6];
        const float xy[6][4] = { { x0, y0, 0, 0 }, { x1, y0, 1, 0 }, { x0, y1, 0, 1 },
                                 { x0, y1, 0, 1 }, { x1, y0, 1, 0 }, { x1, y1, 1, 1 } };
        memset(q, 0, sizeof q);
        for (i = 0; i < 6; i++) {
            q[i].x = xy[i][0], q[i].y = xy[i][1], q[i].z = 0.0f, q[i].w = 1.0f, q[i].u = xy[i][2], q[i].v = xy[i][3];
            memcpy(q[i].clamp, no_clamp, sizeof no_clamp);
            q[i].fw = 1.0f;
            memset(q[i].base, 255, 4);
        }
        glDisable(GL_SCISSOR_TEST);
        glViewport(0, 0, SCREEN_W, SCREEN_H);
        const int op = program_for(P_TEX + P_SHADE * 4);
        use_program(op);
        set_uniform(op, 0, progs[op].shade, decal);
        set_uniform(op, 1, progs[op].fog, zero);
        set_uniform(op, 2, progs[op].fog_color, zero);
        set_uniform(op, 3, progs[op].misc, size);
        glBindTexture(GL_TEXTURE_2D, dmenu_tex);
        cur.tex = dmenu_tex;
        set_blend(1, RD_SRC_ALPHA, RD_INV_SRC_ALPHA);
        set_depth(RD_ALWAYS, 0);
        attribs(q);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    perf.gl_us += now_us() - t0;
}

void rd_vgl_dialog(int on) {
    dialog_on = on;
}

/* a point of the screen (960 by 544) in the game's 640 by 480, by ASPECT_RATIO's picture (the touch screen's taps) */
void rd_vgl_screen_to_game(float sx, float sy, int* gx, int* gy) {
    *gx = (int)((sx - view_x0) * game_w / view_w + game_x0);
    *gy = (int)(sy * RD_HEIGHT / SCREEN_H);
}

/* DEBUG_OPTIONS turned on while running (vita_sys.c): its watchdog too */
void rd_vgl_debug_on(void) {
    watchdog_start();
}

/* ---- the settings menu's drawing (config_menu.c), before the game's first frame ---- */

static void (*volatile menu_draw)(void);
static void (*volatile menu_done)(void);
static volatile int menu_closing, menu_closed, menu_live;
static GLuint white_tex;
static void aspect_setup(void);

void rd_vgl_menu(void (*draw)(void), void (*done)(void)) {
    int i;
    if (draw != NULL) {
        menu_done = done;
        menu_closed = 0;
        __sync_synchronize();
        menu_draw = draw;
        return;
    }
    menu_draw = NULL;
    __sync_synchronize();
    menu_closing = 1;
    for (i = 0; i < 3000 && !menu_closed; i++) {
        sceKernelDelayThread(1000);
    }
    if (!menu_closed) {
        host_log("vgl: the settings menu not closed after 3 s");
    }
}

/* a menu of the running game's laid out in ORIGINAL's 4:3 (net_menu.c): its 2D drawn from the 4:3 view's left
   edge, the borders' picture beside it. rd_vgl_menu_43 gives the view's width then (0 on the other aspects or before
   the game's first frame), rd_vgl_2d_area turns it on for this frame's drawing */
static float d2_dx;
static int menu_narrow;

int rd_vgl_menu_43(void) {
    return render_no > 0 && PILLARED() ? (int)view_w : 0;
}

void rd_vgl_2d_area(int narrow) {
    menu_narrow = narrow && rd_vgl_menu_43() > 0;
    d2_dx = menu_narrow ? view_x0 : 0.0f;
}

unsigned rd_vgl_2d_texture(const void* rgba, int w, int h, int linear) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    cur.tex = t;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, linear ? GL_LINEAR : GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return t;
}

/* a texture of w by h RGBA with nothing in it yet, filled a strip of rows at a time (rd_vgl_2d_texture_rows): a
   picture read from a file by parts, the running game's heap having no room for the whole of one */
unsigned rd_vgl_2d_texture_blank(int w, int h, int linear) {
    return rd_vgl_2d_texture(NULL, w, h, linear);
}

void rd_vgl_2d_texture_rows(unsigned tex, int y, int w, int n, const void* rgba) {
    glBindTexture(GL_TEXTURE_2D, tex);
    cur.tex = tex;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y, w, n, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
}

void rd_vgl_2d_free(unsigned tex) {
    GLuint t = tex;
    if (t != 0) {
        glDeleteTextures(1, &t);
    }
}

void rd_vgl_2d_draw(unsigned tex, const RD2D_VTX* v, int n) {
    static const float zero[4] = { 0, 0, 0, 0 }, modulate[4] = { 1, 1, 0, 1 };
    static VTX q[1536];
    float size[4] = { 0, 0, 1, 1 };
    int i, op;
    if (n > (int)(sizeof q / sizeof q[0])) {
        n = (int)(sizeof q / sizeof q[0]);
    }
    if (n <= 0) {
        return;
    }
    if (tex == 0) {
        static const uint32_t white = 0xffffffffu;
        if (white_tex == 0) {
            white_tex = rd_vgl_2d_texture(&white, 1, 1, 0);
        }
        tex = white_tex;
    }
    memset(q, 0, sizeof q[0] * (size_t)n);
    for (i = 0; i < n; i++) {
        q[i].x = (v[i].x + d2_dx) / SCREEN_W * 2 - 1, q[i].y = 1 - v[i].y / SCREEN_H * 2, q[i].z = 0.0f, q[i].w = 1.0f;
        q[i].u = v[i].u, q[i].v = v[i].v;
        memcpy(q[i].base, &v[i].rgba, 4);
        memcpy(q[i].clamp, no_clamp, sizeof no_clamp);
        q[i].fw = 1.0f;
    }
    glDisable(GL_SCISSOR_TEST);
    glViewport(0, 0, SCREEN_W, SCREEN_H);
    op = program_for(P_TEX + P_SHADE * 7);    /* modulate alpha, the texel's alpha */
    use_program(op);
    set_uniform(op, 0, progs[op].shade, modulate);
    set_uniform(op, 1, progs[op].fog, zero);
    set_uniform(op, 2, progs[op].fog_color, zero);
    set_uniform(op, 3, progs[op].misc, size);
    glBindTexture(GL_TEXTURE_2D, tex);
    cur.tex = tex;
    set_blend(1, RD_SRC_ALPHA, RD_INV_SRC_ALPHA);
    set_depth(RD_ALWAYS, 0);
    attribs(q);
    glDrawArrays(GL_TRIANGLES, 0, n);
}

/* one of the menu's frames, or its end: its textures freed and ASPECT_RATIO read again (the borders' picture with
   ORIGINAL) */
/* in a menu's draw (net_session.c's CONNECTION LOST): the game's last frame drawn again, as it was handed over (the
   game waits meanwhile: nothing it made since) */
void rd_vgl_redraw_game(void) {
    if (render_no > 0) {
        draw_frame();
    }
}

/* the menus' frames: how many, how many late (over a vblank and a half), the worst, told as the menu closes */
static struct {
    uint64_t last;
    unsigned frames, late;
    float worst;
} menu_t;

static void menu_frame(void) {
    void (*draw)(void) = menu_draw;
    if (draw != NULL) {
        uint64_t t = now_us();
        if (!menu_live) {
            host_log("vgl: the settings menu on");
            memset(&menu_t, 0, sizeof menu_t);
        } else {
            float ms = (t - menu_t.last) / 1000.0f;
            menu_t.late += ms > 25.0f;
            menu_t.worst = ms > menu_t.worst ? ms : menu_t.worst;
        }
        menu_t.last = t;
        menu_t.frames++;
        menu_live = 1;
        glViewport(0, 0, SCREEN_W, SCREEN_H);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        rd_vgl_2d_area(0);
        draw();
        mg_game_flush();    /* the menus' last batch (the rooms' help box's words were left in it, never drawn) */
        if (menu_narrow) {
            draw_borders();     /* ORIGINAL's: the menu in the 4:3 view, the borders beside it as the game's screens */
        }
        if (render_no > 0) {
            /* a menu of the running game's (VERSUS's rooms, a session's end): CRT_FILTER over it as over the game's
               own screens, over what it fills. The settings menu at the start (no game frame yet) clear */
            if (menu_narrow) {
                draw_crt_at(view_x0, view_w);
            } else {
                draw_crt_at(0, SCREEN_W);
            }
        }
        rd_vgl_2d_area(0);
        swap_now(0);
        return;
    }
    if (menu_live && menu_done != NULL) {
        menu_done();
    }
    rd_vgl_2d_free(white_tex);
    white_tex = 0;
    menu_live = 0;
    aspect_setup();
    borders_pick();
    host_log("vgl: the settings menu closed; aspect %d; %u frames, %u late, the worst %.1f ms", aspect_mode,
             menu_t.frames, menu_t.late, menu_t.worst);
    menu_closing = 0;
    __sync_synchronize();
    menu_closed = 1;
}

/* ASPECT_RATIO's picture: at the start, and again when the settings menu closes (before the game's first frame) */
static void aspect_setup(void) {
    const char* aspect = getenv("MVC2_ASPECT");
    if (aspect == NULL) {
        aspect = config_get("aspect");
    }
    {
        const char* ar = getenv("ASPECT_RATIO");
        if (ar != NULL) {
            aspect_mode = strcasecmp(ar, "ORIGINAL") == 0  ? ASPECT_ORIGINAL
                          : strcasecmp(ar, "FILL") == 0    ? ASPECT_FILL
                          : strcasecmp(ar, "STRETCHED") == 0 ? ASPECT_STRETCHED : ASPECT_WIDE;
        } else if (aspect != NULL) {
            aspect_mode = strcmp(aspect, "stretch") == 0 ? ASPECT_STRETCHED : ASPECT_ORIGINAL;
        }
    }
    game_x0 = 0.0f, game_w = RD_WIDTH, host_wide_x = 0.0f;
    {
        const char* b = getenv("BORDERS");
        borders_art = b == NULL ? 1 : strcasecmp(b, "NONE") == 0 ? 0 : strcasecmp(b, "ARTWORK2") == 0 ? 2 : strcasecmp(b, "ARTWORK3") == 0 ? 3 : 1;
    }
    {
        const char* c = getenv("CRT_FILTER");
        crt_mode = 0;
        for (int k = 1; c != NULL && k < RD_CRT_KINDS; k++) {
            if (strcasecmp(c, rd_vgl_crt_env[k]) == 0) {
                crt_mode = k;
            }
        }
    }
    view_w = aspect_mode == ASPECT_ORIGINAL ? SCREEN_H * 4.0f / 3.0f : aspect_mode == ASPECT_FILL ? FILL_W : SCREEN_W;
    if (aspect_mode == ASPECT_WIDE) {
        /* the vertical's scale across: 847 of the game's pixels on the 960, 103.5 more each side */
        game_w = SCREEN_W * (float)RD_HEIGHT / SCREEN_H;
        game_x0 = (RD_WIDTH - game_w) * 0.5f;
        host_wide_x = -game_x0;
    }
    ndc_kx = 2.0f / game_w;
    ndc_bx = -game_x0 * ndc_kx - 1.0f;
    /* whole and even: vitaGL's glViewport halves the width with a shift (725 drew 724 wide from 117), and the
       snap's game pixels must be exactly the ones the geometry lands on */
    view_w = (float)((int)view_w & ~1);
    view_x0 = (float)(((int)SCREEN_W - (int)view_w) / 2);
}

static int render_main(SceSize args, void* argp) {
    int i, ok;
    (void)args, (void)argp;
    aspect_setup();
    /* the GPU's room for a frame's geometry (its parameter buffer): a hyper combo's many large translucent
       triangles filled the default, and the GPU then stalled the next frame's start by up to half a second */
    vglSetParamBufferSize(48 * 1024 * 1024);   /* 32 MB: half-second stalls came back in hypers once a vertex carried its clamp too */
    vglSetupGarbageCollector(0x10000100 - 10, SCE_KERNEL_CPU_MASK_USER_2);
    vglSetupRuntimeShaderCompiler(SHARK_OPT_FAST, GL_TRUE, GL_FALSE, GL_TRUE);
    {
        /* vitaGL's RAM pool is the free memory less the threshold, and fails past 200 MB: 64 MB of it, the
           rest left (textures and the frame's buffers go to the 112 MB of VRAM first) */
        SceKernelFreeMemorySizeInfo mem = { sizeof mem };
        int threshold;
        sceKernelGetFreeMemorySize(&mem);
        threshold = mem.size_user - 64 * 1024 * 1024;
        threshold = threshold < 16 * 1024 * 1024 ? 16 * 1024 * 1024 : threshold;
        host_log("vgl: free user memory %d KB, RAM pool threshold %d KB", mem.size_user >> 10, threshold >> 10);
        {
            const char* e = getenv("MVC2_SWAPCHAIN");
            swapchain = e != NULL ? (atoi(e) == 3 ? 3 : 2) : MVC2_SWAPCHAIN_DEFAULT;
            vglUseTripleBuffering(swapchain == 3 ? GL_TRUE : GL_FALSE);
            host_log("vgl: %d display buffers (MVC2_SWAPCHAIN)%s", swapchain, swapchain == 2 ? ": double buffering" : ": triple buffering");
        }
        ok = vglInitExtended(0, SCREEN_W, SCREEN_H, threshold, SCE_GXM_MULTISAMPLE_NONE);
    }
    vglSetDisplayCallback(on_display);
    {
        SceUID th = sceKernelCreateThread("vgl_vblank", vblank_main, 64, 4 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
        if (th >= 0) {
            sceKernelStartThread(th, 0, NULL);
        }
    }
    /* the vdpm build's return value is a stack word on its success path, not 1: what follows (the shaders
       linking, GL errors, a picture) tells whether it started */
    host_log("vgl: vglInitExtended returned %d; free VRAM %u KB", ok, (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10));
    vglWaitVblankStart(GL_TRUE);
    {
        /* what a time stamp costs: they are taken per batch and per upload */
        uint64_t a = now_us(), b;
        int k;
        for (k = 0; k < 10000; k++) {
            b = now_us();
        }
        b = now_us();
        host_log("vgl: a time stamp costs %.3f us", (b - a) / 10001.0);
    }
    fsx = getenv("MVC2_FSX") != NULL ? atoi(getenv("MVC2_FSX")) : 0;
    snap_on = getenv("MVC2_SNAP") == NULL ? 1 : atoi(getenv("MVC2_SNAP"));
    snap_ox = getenv("MVC2_SNAP_OX") == NULL ? 0.0f : (float)atof(getenv("MVC2_SNAP_OX"));
    half_on = getenv("MVC2_HALF") == NULL || atoi(getenv("MVC2_HALF")) != 0;   /* on unless MVC2_HALF=0: 1 or 2 levels in 255 at most, the GPU much faster */
    hwpal = getenv("MVC2_HWPAL") != NULL && atoi(getenv("MVC2_HWPAL")) != 0;
    host_log("vgl: palettes looked up by %s; colours in %s", hwpal ? "the texture unit (MVC2_HWPAL)" : "the shaders",
             half_on ? "half floats (MVC2_HALF)" : "floats");
    verts = verts_heap = malloc(sizeof(VTX) * MAX_VERTS);
    batches = malloc(sizeof(BATCH) * MAX_BATCHES);
    conv = malloc(1024 * 1024 * 2);
    vb_main = (VBUF){ verts, &nverts, batches, &nbatches, MAX_VERTS, MAX_BATCHES, 0, 0, 0.0f, 0.0f };
    vring_start();
    if (verts == NULL || batches == NULL || conv == NULL || !make_programs()) {
        host_log("vgl: could not start (memory or the shaders: is ur0:data/libshacccg.suprx there?)");
        sceKernelSignalSema(sem_started, 1);
        return 0;
    }
    {
        /* the models the GPU turns and lights: the opaque and punch-through ones, none reaching the near plane (cut
           there on the CPU) */
        const char* e = getenv("MVC2_GPU_TL");
        tl_cull_flip = getenv("MVC2_TL_CULLFLIP") != NULL && atoi(getenv("MVC2_TL_CULLFLIP")) != 0;
        if (vs_tl_shader != 0 && mesh_pool_start()) {
            rd_vgl_gpu_tl_ok = 1;
            rd_gpu_tl_nearclip = 1;
            rd_gpu_tl_trans = 0;
            rd_gpu_tl = e == NULL || atoi(e) != 0;
            rd_gpu_tl_stage_only = e == NULL || atoi(e) != 2;   /* MVC2_GPU_TL=2: every model, the menus' too */
            host_log("vgl: models turned and lit by the GPU %s, their meshes in %u KB of GPU-mapped memory",
                     rd_gpu_tl ? "on" : "off (MVC2_GPU_TL=0)", (unsigned)(mesh_pool_size >> 10));
        } else {
            host_log("vgl: models turned and lit by the game's thread (%s)", vs_tl_shader == 0 ? "no vertex shader" : "no pool");
        }
    }
    cut_thread_start();
    watchdog_start();
    glGenTextures(1, &pal_tex);
    glGenTextures(1, &fog_tex);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, pal_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, fog_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glActiveTexture(GL_TEXTURE0);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    for (i = 0; i < 6; i++) {
        glEnableVertexAttribArray(i);
    }
    depth_mode = getenv("MVC2_DEPTHMODE") != NULL ? atoi(getenv("MVC2_DEPTHMODE")) : 0;
    if (depth_mode != 1) {
        glDepthRangef(-1.0f, 1.0f);     /* d through as it is: no 2 d - 1 rounding near 0 */
    }
    {
        GLfloat r[2] = { 0, 0 };
        glGetFloatv(GL_DEPTH_RANGE, r);
        host_log("vgl: depth range %g to %g (wanted -1 to 1)", r[0], r[1]);
    }
    seams_fix = getenv("MVC2_SEAMS") == NULL ? 1 : atoi(getenv("MVC2_SEAMS"));
    memset(&cur, 0xFF, sizeof cur);
    host_log("vgl: aspect %s: the game's x %.1f to %.1f on the screen's %.0f from x %.0f",
             aspect_mode == ASPECT_WIDE ? "WIDE" : aspect_mode == ASPECT_STRETCHED ? "STRETCHED" : aspect_mode == ASPECT_FILL ? "FILL" : "ORIGINAL",
             game_x0, game_x0 + game_w, view_w, view_x0);
    host_log("vgl: started, %dx%d, the game at %.0fx%d from x %.0f; free VRAM %u KB, RAM %u KB", SCREEN_W, SCREEN_H,
             view_w, SCREEN_H, view_x0, (unsigned)(vglMemFree(VGL_MEM_VRAM) >> 10), (unsigned)(vglMemFree(VGL_MEM_RAM) >> 10));
    control_on = getenv("MVC2_CONTROL") != NULL && atoi(getenv("MVC2_CONTROL")) != 0;
    overlay_on = getenv("MVC2_OVERLAY") != NULL && atoi(getenv("MVC2_OVERLAY")) != 0;
    if (getenv("MVC2_TRACE") != NULL && atoi(getenv("MVC2_TRACE")) > 0) {
        trace_n = (unsigned)atoi(getenv("MVC2_TRACE"));
        trace = calloc(trace_n, sizeof *trace);
        trace_at = getenv("MVC2_TRACE_AT") != NULL && (unsigned)atoi(getenv("MVC2_TRACE_AT")) >= trace_n
                   ? (unsigned)atoi(getenv("MVC2_TRACE_AT")) : trace_n;
        if (getenv("MVC2_GPUTIME") != NULL && atoi(getenv("MVC2_GPUTIME")) != 0) {
            gpu_time_left = 1 << 30;    /* glFinish after each frame's draw calls: the GPU's time in the trace's extras */
        }
        host_log("vgl: tracing frames %u to %u%s", trace_at - trace_n + 1, trace_at, trace != NULL ? "" : ": no memory");
    }
    if (control_on) {
        control_start();
    }
    io_start();
    if (PILLARED() && borders_art) {
        borders_pick();
    }
    started_ok = 1;
    sceKernelSignalSema(sem_started, 1);
    perf.last_vcount = sceDisplayGetVcount();
    for (;;) {
        VFRAME* v;
        uint64_t t0, t1, t2, tw = now_us(), tp, td, tend;
        unsigned vc_missed_now = 0;
        int want;
        /* the next frame, waited for a thirtieth of a second at a time: the first start's unpacking (which may begin
           while this waits, before the game's first frame) has its screen drawn each time none came. A frame comes
           every 16.7 ms in a game, so the wait runs out only in a pause */
        for (;;) {
            /* the settings menu: drawn at each vertical blank (the swap waits for it) */
            SceUInt timeout = menu_draw != NULL || menu_closing ? 1000 : 33000;
            if (sceKernelWaitSema(sem_ready, 1, &timeout) >= 0) {
                break;
            }
            if (menu_draw != NULL || menu_closing) {
                menu_frame();
            } else if (boot_on) {
                draw_boot();
            } else if (warn_on) {
                draw_warning();
            }
        }
        if (boot_tex != 0 && !boot_on) {
            glDeleteTextures(1, &boot_tex);     /* the unpacking done: its picture's memory back */
            glDeleteTextures(1, &boot_bar_tex);
            boot_tex = boot_bar_tex = 0;
        }
        t0 = now_us();
        pics_service();
        v = vf[render_no & 1];
        render_no++;
        if (v->delayed && t0 - tw > 1000 && late_margin_us < 8000.0f) {
            late_margin_us += 1000.0f;  /* a delayed frame came late: more margin (rd_vgl_wait_frame) */
            late_bumps++;
        }
        drawing_frame = v->frame_no;
        drawing_frame_wd = drawing_frame;
        want = v->shot ? RD_VGL_SHOT : 0;
        v->shot = 0;
        prepare(v);
        drawn_keep(v);
        tp = now_us();
        sceKernelSignalSema(sem_free, 1);   /* the frame goes back to the game */
        want |= __sync_fetch_and_and(&requests, 0);
        draw_frame();
        if (drawn.hud[0] != 0) {
            /* WIDE: centred between the hyper gauges (moved to the corners), on their row, as small as fits the gap
               (258 of its 280 pixels: clear of their arrows). The 4:3 views leave the gauges almost touching in the
               middle: just above them */
            if (view_w > 900.0f) {
                mg_hud_text(drawn.hud, view_x0 + view_w * 0.5f, SCREEN_H - 22.0f, 0.65f, 258.0f);
            } else {
                mg_hud_text(drawn.hud, view_x0 + view_w * 0.5f, SCREEN_H - 52.0f, 0.62f, view_w * 0.45f);
            }
        }
        if (drawn.names[0][0] != 0 || drawn.names[1][0] != 0) {
            /* under each side's life gauge and partners' (the game's 44, 113 from its corner), where WIDE moves them */
            float k = view_w / ((float)RD_WIDTH + 2.0f * host_wide_x), y = drawn.names_y * SCREEN_H / (float)RD_HEIGHT;
            mg_hud_text_side(drawn.names[0], view_x0 + 44.0f * k, y, 0.68f, 200.0f * k, 0);
            mg_hud_text_side(drawn.names[1], view_x0 + view_w - 44.0f * k, y, 0.68f, 200.0f * k, 2);
        }
        /* the words' last batch sent now: left over, it was drawn in the next frame's game items, under the scene (the
           left name's white fill lost, its outline alone seen) */
        mg_game_flush();
        td = now_us();
        last_draw_us = td - tp;
        if (gpu_time_left > 0) {
            uint64_t g0 = now_us(), g;
            glFinish();
            g = now_us() - g0;
            gpu_time_sum += g;
            gpu_time_worst = g > gpu_time_worst ? g : gpu_time_worst;
            gpu_time_frames++;
            if (--gpu_time_left == 0) {
                host_log("vgl: GPU after the draw calls: %.2f ms a frame, worst %.2f, over %u frames (%u tris, %d batches "
                         "the last)", gpu_time_sum / 1000.0 / gpu_time_frames, gpu_time_worst / 1000.0, gpu_time_frames,
                         (unsigned)(nverts / 3), nbatches);
                gpu_time_sum = gpu_time_worst = 0;
                gpu_time_frames = 0;
            }
        }
        if (want & RD_VGL_SHOT) {
            save_shot("shot", soft_pairs > 0 ? drawing_frame : render_no);
        } else if (listed("MVC2_SHOT", drawing_frame)) {
            save_shot("gpu", drawing_frame);
        }
        if (((want & RD_VGL_BURST) || listed("MVC2_BURST", drawing_frame)) && burst_left == 0 && !burst_ready) {
            if (burst_mem == NULL) {
                SceUID blk = sceKernelAllocMemBlock("vgl_burst", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                                    ((size_t)BURST_N * BURST_ROW * BURST_H + 0xFFFFF) & ~0xFFFFF, NULL);
                if (blk < 0 || sceKernelGetMemBlockBase(blk, (void**)&burst_mem) < 0) {
                    host_log("vgl: no block for a burst (%08X)", blk);
                    burst_mem = NULL;
                }
            }
            if (burst_mem != NULL && (shot_px != NULL || (shot_px = malloc(SCREEN_W * SCREEN_H * 4)) != NULL)) {
                burst_left = BURST_N, burst_k = 0, burst_tick = 0, burst_first = drawing_frame;
                host_log("vgl: a burst from frame %u", burst_first);
            }
        }
        if (burst_left > 0 && burst_tick++ % BURST_STEP == 0 && !shot_busy) {
            /* the frame just drawn, halved (each 2 by 2 averaged), its rows bottom up as GL's and a BMP's */
            uint8_t* out = burst_mem + (size_t)burst_k * BURST_ROW * BURST_H;
            int y, x;
            glReadPixels(0, 0, SCREEN_W, SCREEN_H, GL_RGBA, GL_UNSIGNED_BYTE, shot_px);
            for (y = 0; y < BURST_H; y++) {
                const uint8_t *r0 = shot_px + (size_t)(2 * y) * SCREEN_W * 4, *r1 = r0 + SCREEN_W * 4;
                uint8_t* d = out + (size_t)y * BURST_ROW;
                for (x = 0; x < BURST_W; x++) {
                    const uint8_t *a = r0 + 8 * x, *b = r1 + 8 * x;
                    d[3 * x] = (uint8_t)((a[2] + a[6] + b[2] + b[6] + 2) >> 2);
                    d[3 * x + 1] = (uint8_t)((a[1] + a[5] + b[1] + b[5] + 2) >> 2);
                    d[3 * x + 2] = (uint8_t)((a[0] + a[4] + b[0] + b[4] + 2) >> 2);
                }
            }
            burst_k++;
            if (--burst_left == 0) {
                burst_ready = burst_k;
                sceKernelSignalSema(sem_shot, 1);
            }
        }
        if ((want & RD_VGL_DUMP) || listed("MVC2_DUMP", drawing_frame)) {
            dump_batches();
        }
        t1 = now_us();
        {
            float b = (float)(t1 - t0);     /* prepare + GL: what late input puts after the game's logic */
            busy_max_us = b > busy_max_us ? b : busy_max_us * 0.98f;
        }
        swap_now(v->in_us);
        drawn_no = v->frame_no;     /* its draws sent: the meshes freed before it go back MESH_HOLD frames on */
        t2 = now_us();
        perf.swap_us += t2 - t1;
        {
            /* the count is 16 bits: it wraps every 18 minutes (a wrap was 4294901760 vblanks missed) */
            unsigned vc = sceDisplayGetVcount(), us = (unsigned)(t2 - (perf.last_swap ? perf.last_swap : t0));
            unsigned dv = (vc - perf.last_vcount) & 0xFFFFu;
            vc_missed_now = dv > 1 ? dv - 1 : 0;
            perf.missed += vc_missed_now;
            perf.last_vcount = vc;
            perf.last_swap = t2;
            perf.worst_us = us > perf.worst_us ? us : perf.worst_us;
        }
        if (trace != NULL && TRACE_ON(drawing_frame)) {
            static unsigned up_was, kb_was;
            TRACE_ROW* r = &trace[TRACE_SLOT(drawing_frame)];
            unsigned up = perf.uploads - up_was, kb = perf.upload_kb - kb_was;
            if (perf.uploads < up_was) {    /* the window's figures were reset */
                up = perf.uploads, kb = perf.upload_kb;
            }
            up_was = perf.uploads, kb_was = perf.upload_kb;
            r->wait = (uint32_t)(t0 - tw), r->prep = (uint32_t)(tp - t0), r->gl = (uint32_t)(td - tp);
            r->extras = (uint32_t)(t1 - td), r->swap = (uint32_t)(t2 - t1), r->missed = vc_missed_now;
            r->uploads = up, r->up_kb = kb, r->tris = (uint32_t)(nverts / 3), r->pieces = (uint32_t)npieces;
            if (drawing_frame == trace_at) {
                trace_ready = 1;
                sceKernelSignalSema(sem_shot, 1);
            }
        }
        perf.frames++;
        ov.frames++;
        ov.prep += tp - t0;
        ov.gl += td - tp;
        ov.swap += t2 - t1;
        if (vc_missed_now) {
            ov.missed += vc_missed_now;
        }
        if ((unsigned)(t2 - tw) > ov.worst_us) {
            ov.worst_us = (unsigned)(t2 - tw);
        }
        if (overlay_on && render_no % 30 == 0) {
            overlay_update();
        }
        if (render_no % 60 == 0) {
            GLenum e = glGetError();
            if (e != GL_NO_ERROR) {
                host_log("vgl: GL error %04X by frame %u", e, render_no);
            }
        }
        tex_sweep();
        tend = now_us();
        /* the slowest loop of the window, part by part: waiting for the game's frame, reading it, the GL calls,
           the pictures and dumps, the swap, and the rest (the sweep, the log) */
        if (tend - tw > perf.slow_total) {
            perf.slow_total = tend - tw;
            perf.slow[0] = t0 - tw, perf.slow[1] = tp - t0, perf.slow[2] = td - tp, perf.slow[3] = t1 - td;
            perf.slow[4] = t2 - t1, perf.slow[5] = tend - t2;
        }
        {
            uint64_t r0 = now_us();
            perf_report(want & RD_VGL_PERF);
            report_us = now_us() - r0 > report_us ? now_us() - r0 : report_us;
        }
    }
    return 0;
}

/* ---- the game's side ---- */

int rd_vgl_init(void) {
    SceUID th;
    int i;
    for (i = 0; i < 2; i++) {
        vf[i] = calloc(1, sizeof(VFRAME));
        if (vf[i] == NULL) {
            return 0;
        }
    }
    vf[0]->f = rd_frame;
    vf[1]->f = malloc(sizeof(RD_FRAME));
    if (vf[1]->f == NULL) {
        return 0;
    }
    fill = 0;
    sem_ready = sceKernelCreateSema("vgl_ready", 0, 0, 1, NULL);
    sem_free = sceKernelCreateSema("vgl_free", 0, 1, 1, NULL);
    sem_started = sceKernelCreateSema("vgl_started", 0, 0, 1, NULL);
    rd_vgl_watch_thread("HOST", sceKernelGetThreadId());
    th = sceKernelCreateThread("vgl_render", render_main, 0x10000100 - 4, 1024 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (th >= 0) {
        rd_vgl_watch_thread("RNDR", th);
    }
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("vgl: no render thread (%08X)", th);
        return 0;
    }
    sceKernelWaitSema(sem_started, 1, NULL);
    if (started_ok && rd_vgl_gpu_tl_ok) {
        nl_obj_gpu_setup();
    }
    return started_ok;
}

void rd_vgl_request(int what) {
    requests |= what;
}

/* SELECT + L: a picture; SELECT + R: the next frame's batches */
static void debug_keys(void) {
    static uint32_t held;
    SceCtrlData pad;
    uint32_t now;
    if (!vita_debug) {
        return;         /* DEBUG_OPTIONS=0: SELECT is the game's again */
    }
    if (sceCtrlPeekBufferPositiveExt2(0, &pad, 1) < 0) {    /* as SDL reads it (and as vita-agent-use's input reaches it) */
        return;
    }
    now = pad.buttons;
    if ((now & SCE_CTRL_SELECT) && (now & SCE_CTRL_DOWN) && (now & (SCE_CTRL_L1 | SCE_CTRL_LTRIGGER))) {
        held = now;     /* the debug menu's combination: no picture, burst or overlay switch */
        return;
    }
    if (dbg_menu_open()) {
        now &= ~(uint32_t)(SCE_CTRL_UP | SCE_CTRL_DOWN);    /* its lines' moves: no burst, no overlay switch */
    }
    /* a combination when both its buttons are down and were not both before: in either order */
#define COMBO(k) ((now & SCE_CTRL_SELECT) && (now & (k)) && !((held & SCE_CTRL_SELECT) && (held & (k))))
    /* through the Ext2 call the handheld's shoulder buttons are L1 and R1 (LTRIGGER and RTRIGGER being L2 and R2):
       either, as vita-agent-use's injected presses set the triggers */
    if (COMBO(SCE_CTRL_LTRIGGER) || COMBO(SCE_CTRL_L1)) {
        requests |= RD_VGL_SHOT;
    }
    if (COMBO(SCE_CTRL_RTRIGGER) || COMBO(SCE_CTRL_R1)) {
        requests |= RD_VGL_DUMP | RD_VGL_SHOT;
        host_log("vgl: SELECT + R: the next frame's batches and pictures");
    }
    if (COMBO(SCE_CTRL_DOWN)) {
        requests |= RD_VGL_BURST;
    }
    if (COMBO(SCE_CTRL_UP)) {
        overlay_on = !overlay_on;
    }
#undef COMBO
    held = now;
}

/* rd_soft's picture of frame f with its GPU groups' triangles (tl_expand) in its opaque and punch-through lists where
   the groups were sent: the reference the GPU's drawing is compared with */
static void soft_with_groups(RD_FRAME* f) {
    RD_TRI* keep[RD_LISTS];
    int nkeep[RD_LISTS], l;
    RD_TRI* made[RD_LISTS] = { NULL, NULL, NULL };
    unsigned added = 0, lost = 0;
    for (l = 0; l < RD_TRANS; l++) {
        int count = 0, k, i = 0, n = 0, room;
        keep[l] = f->tris[l];
        nkeep[l] = f->ntris[l];
        for (k = 0; k < f->ngroups; k++) {
            if (f->states[f->groups[k].state].list == l && f->groups[k].g.mesh >= 0 && f->groups[k].g.mesh < MESH_MAX) {
                count += gmesh[f->groups[k].g.mesh].ntri;
            }
        }
        if (count == 0) {
            continue;
        }
        room = f->ntris[l] + count;
        if ((made[l] = malloc((size_t)room * sizeof(RD_TRI))) == NULL) {
            host_log("vgl: no memory for the soft picture's %d model triangles", count);
            continue;
        }
        for (k = 0; k <= f->ngroups; k++) {
            const RD_GPU_DRAW* d = k < f->ngroups ? &f->groups[k] : NULL;
            int upto = d != NULL ? d->at : f->ntris[l], got;
            if (d != NULL && f->states[d->state].list != l) {
                continue;
            }
            for (; i < upto && i < f->ntris[l]; i++) {
                made[l][n++] = f->tris[l][i];
            }
            if (d != NULL) {
                got = tl_expand(f, d, &made[l][n], room - n);
                if (got < 0) {
                    lost++;
                } else {
                    n += got;
                    added += (unsigned)got;
                }
            }
        }
        f->tris[l] = made[l];
        f->ntris[l] = n;
    }
    rd_end_frame(soft_px, RD_WIDTH);    /* the textures, palette and fog as the GPU will see them */
    for (l = 0; l < RD_TRANS; l++) {
        f->tris[l] = keep[l];
        f->ntris[l] = nkeep[l];
        free(made[l]);
    }
    host_log("vgl: the soft picture has the GPU's %d groups as %u triangles (%u without a mesh)", f->ngroups, added, lost);
}

void rd_vgl_present(void) {
    VFRAME* v = vf[fill];
    RD_FRAME* f = v->f;
    uint64_t t0 = now_us();
    int i;
    sceKernelWaitSema(sem_free, 1, NULL);   /* the render thread has read the frame before */
    game_wait_us += now_us() - t0;
    if (delayed_now) {
        late_frames++;
    } else {
        early_frames++;
    }
    v->delayed = delayed_now;
    delayed_now = 0;
    {
        /* this frame taken at the first blank after now; the next one wanted a period after that */
        uint64_t h = now_us(), lv = last_vblank_us;
        if (lv != 0 && h >= lv && h - lv < 1000000) {
            uint64_t k = (uint64_t)((h - lv) / VBLANK_US) + 1;
            target_us = lv + (uint64_t)(k * VBLANK_US + VBLANK_US);
        } else {
            target_us = 0;
        }
    }
    v->in_us = in_mark_us;
    in_age_us += in_mark_us ? now_us() - in_mark_us : 0;
    in_mark_us = 0;
    {
        extern void io_watch_frame(void);   /* vita/io_watch.c: the stutters' watcher */
        io_watch_frame();
    }
    if (trace != NULL && TRACE_ON(presented + 1)) {
        trace[TRACE_SLOT(presented + 1)].game_wait = (uint32_t)(now_us() - t0);
    }
    debug_keys();
    if (soft_pairs < 0) {
        const char* e = getenv("MVC2_SHOT_SOFT");
        soft_pairs = e != NULL && atoi(e) != 0;
    }
    v->shot = 0;
    if (soft_pairs > 0 && listed("MVC2_SHOT", presented + 1) && !soft_busy) {
        __sync_fetch_and_or(&requests, RD_VGL_SHOT);    /* a listed frame: rd_soft's picture of it too */
    }
    if (soft_pairs > 0 && (requests & RD_VGL_SHOT) && !soft_busy) {
        uint64_t s0 = now_us();
        __sync_fetch_and_and(&requests, ~RD_VGL_SHOT);
        if (soft_px == NULL) {
            soft_px = malloc(RD_WIDTH * RD_HEIGHT * 4);
        }
        if (soft_px != NULL) {
            soft_with_groups(f);                /* the GPU's models in its lists, as the CPU would have made them */
            soft_no = presented + 1;
            soft_busy = 1;
            v->shot = 1;
            host_log("vgl: rd_soft drew frame %u in %.1f ms for its picture", soft_no, (now_us() - s0) / 1000.0);
            sceKernelSignalSema(sem_shot, 1);
        }
    }
    /* frozen with the frame: the palette, the fog, and each texture as it is now */
    memcpy(v->palette, rd_palette, sizeof v->palette);
    v->palette_serial = rd_palette_serial;
    v->fog = rd_fog;
    v->nsnaps = 0;
    for (i = 0; i < f->nstates; i++) {
        RD_STATE* s = &f->states[i];
        int k;
        if (s->tex == NULL) {
            continue;
        }
        for (k = v->nsnaps - 1; k >= 0 && v->snaps[k].orig != s->tex; k--) {
        }
        if (k < 0) {
            if (v->nsnaps == MAX_SNAPS) {
                static int told;
                if (told++ < 4) {
                    host_log("vgl: frame %u has more than %d textures: the rest drawn untextured", presented + 1,
                             MAX_SNAPS);
                }
                s->tex = NULL;
                continue;
            }
            k = v->nsnaps++;
            v->snaps[k].t = *s->tex;
            v->snaps[k].orig = s->tex;
        }
        s->tex = &v->snaps[k].t;
    }
    {
        const char* hud = vita_net_hud_text != NULL ? vita_net_hud_text() : NULL;
        snprintf(v->hud, sizeof v->hud, "%s", hud != NULL ? hud : "");
        v->names_y = vita_net_names_low != NULL && vita_net_names_low() ? 180 : 116;
        if (vita_net_hud_names == NULL || !vita_net_hud_names(v->names[0], v->names[1], (int)sizeof v->names[0])) {
            v->names[0][0] = v->names[1][0] = 0;
        }
        v->nitems = nitems_next;
        memcpy(v->items, items_next, sizeof items_next[0] * (size_t)nitems_next);
        nitems_next = 0;
    }
    wide_mirror(f);     /* the stages added's layers continued past their ends (ASPECT_RATIO=WIDE) */
    v->frame_no = ++presented;
    v->handed = now_us();
    /* a frame with a translucent list worth it: its depths and translucent steps begun now on the cutting thread
       (idle: the render thread's prepare of the frame before is done, it only draws that one now) */
    v->early = cut_go_ready() && trans_away != 0 && f->ntris[RD_TRANS] >= 256;
    if (v->early) {
        cut_run(5, f, 0, 0);
    }
    sceKernelSignalSema(sem_ready, 1);
    fill ^= 1;
    rd_frame = vf[fill]->f;
}
