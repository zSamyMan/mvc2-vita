/*
 * net_gekko.c  GekkoNet on the PS Vita (ports/GEKKONET.md): the session's frames (below), and the debug
 * menu's ROLLBACK STRESS N, GekkoNet's stress session on this console alone.
 *
 * Each frame the session takes the game back N frames (net_state.c's ring: the save of the frame N back put back),
 * runs those frames again on the same controls, unseen and unheard, saving each again, then runs the new frame. A
 * frame saved twice must come out the same: GekkoNet compares the two saves' checksums (GekkoDesyncDetected), and
 * this side compares each piece of them too (the game's data and bss parts, the port's statics, the RAM's runs) to
 * say where they differ. The cost of each save, load and frame run again is logged, the worst of each too: what a
 * rollback of N frames costs in a fight.
 *
 * It runs in a fight only (the ring keeps the fight's state: net_state.c), and not in a session:
 *   asked     waits for a fight (its gauges drawn)
 *   warming   the ring on, 2 s of plain frames so that the RAM's set learns the fight's blocks
 *   running   the stress session; when the RAM's set has new blocks to take (which forgets every save), the session
 *             is made again after they join
 *   barrier   a frame that opened, read or closed a disc file, or started or stopped a song (dc_disc_ops), is one no
 *             load may go back past (the port's side of it isn't saved): the session let go, plain frames run until
 *             the read asked for is complete (the session's reads, complete at a fixed frame: dc_gd.c), then the
 *             session made again
 * It ends when asked, or 3 s after the gauges were last drawn (the fight over, a pause). mvc2.log's "stress:" lines
 * report every 10 s and at the end.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>

#include "gekkonet.h"
#include "naomi_host.h"
#include "naomi_input.h"
#include "net_tiles.h"
#include "prof.h"
#include "resim_parts.h"

void naomi_run_frame(void);
int vita_net_active(void);
int host_hud_drawn(void);       /* nl_obj.c: the fight's gauges drawn in this frame */
int vita_state_live(int on);
int vita_state_live_save(uint32_t frame);
int vita_state_live_load(uint32_t frame);
void vita_state_live_release(void);
void vita_state_live_resim(int on);
unsigned vita_state_tex_settle(uint32_t* us);
void vita_state_live_sample(int pending);
int vita_state_live_growing(void);
int vita_state_live_sums(uint32_t frame, uint32_t* sum, int max);
void vita_state_live_sum_name(int i, char* out, size_t n);
void vita_state_check_reset(void);
void vita_state_live_load_parts(uint32_t* copy_us, uint32_t* tex_us, unsigned* reloads, unsigned* entries);
void vita_state_ram_look(uint32_t frame);
void vita_state_live_save_parts(uint32_t* th_us, uint32_t* span_us, uint32_t* ram_us);
void vita_state_ram_look_drop(void);
int vita_state_ram_compare(uint32_t frame);
extern unsigned dc_disc_ops;    /* dc_gd.c */
int dc_gd_read_due(void);

enum { ST_OFF, ST_ASKED, ST_WARMING, ST_RUNNING, ST_BARRIER };

#define WARM_FRAMES 120
#define HUD_GRACE 180           /* frames without the gauges before the test ends */
#define REPORT_FRAMES 600
#define INPUT_SIZE 6            /* a player's: its JVS bits, the coin, the test button */
#define PIECES 320              /* vita_state_live_sums's: 8 parts, 40 statics, 256 runs, and room */
#define HISTORY 16              /* frames whose first save's pieces are kept (more than N + 1) */
#define DESYNCS_TOLD 4          /* desyncs whose pieces are named in the log */

static volatile int asked_back, asked_stop;
static int state = ST_OFF, back;
static GekkoSession* gs;
static unsigned warm_left, hud_gone, restarts, barriers;
/* the look at the whole RAM once a frame run again came out different (net_state.c): 0 none, 1 wanted (at the next
   frame's first run), 2 taken (at look_at's, compared as it is run again) */
#define LOOKS_MOST 8
static int look_state, look_at, last_again;
static unsigned looks;
static char status[40];

static struct {
    int frame, n;
    uint32_t sum[PIECES];
} hist[HISTORY];

/* this report's counts, and the whole test's */
typedef struct {
    unsigned shown, resims, saves, loads, desyncs, mine, reloads, entries;
    uint64_t save_us, save_most, hash_us, hash_most, load_us, load_most, resim_us, resim_most, update_us, update_most;
    uint64_t copy_us, copy_most, tex_us, tex_most;
    uint64_t settle_us, settle_most;
    unsigned settles, settle_reloads;      /* before a frame shown: a load's textures the frames run again left */
    uint64_t sv_th_us, sv_span_us, sv_ram_us;     /* a save's parts: the thread and the port's regions, the spans, the RAM */
    uint64_t rz[VITA_PROF_RESIM_N], rz_us;  /* the frames run again with the profile on: their zones (vita_prof.c), */
    unsigned rz_frames;                     /* and their whole time */
    uint64_t rp[RP_COUNT], rp_us, rp_reads; /* and by the game's routines (resim_parts.h) */
    uint32_t rp_most[RP_COUNT], rp_most_us; /* the longest of them */
} STATS;
static STATS now_st, all_st;

static uint64_t us(void) {
    return sceKernelGetProcessTimeWide();
}

static void timed(uint64_t* total, uint64_t* most, uint64_t t0) {
    uint64_t t = us() - t0;
    *total += t;
    if (most != NULL && t > *most) {
        *most = t;
    }
}

static void stats_add(STATS* a, const STATS* b) {
    a->shown += b->shown, a->resims += b->resims, a->saves += b->saves, a->loads += b->loads;
    a->desyncs += b->desyncs, a->mine += b->mine;
    a->save_us += b->save_us, a->hash_us += b->hash_us, a->load_us += b->load_us, a->resim_us += b->resim_us;
    a->update_us += b->update_us;
    a->reloads += b->reloads, a->entries += b->entries, a->copy_us += b->copy_us, a->tex_us += b->tex_us;
    a->settle_us += b->settle_us, a->settles += b->settles, a->settle_reloads += b->settle_reloads;
    a->sv_th_us += b->sv_th_us, a->sv_span_us += b->sv_span_us, a->sv_ram_us += b->sv_ram_us;
    {
        int i;
        for (i = 0; i < VITA_PROF_RESIM_N; i++) {
            a->rz[i] += b->rz[i];
        }
        a->rz_us += b->rz_us, a->rz_frames += b->rz_frames;
        for (i = 0; i < RP_COUNT; i++) {
            a->rp[i] += b->rp[i];
        }
        a->rp_us += b->rp_us, a->rp_reads += b->rp_reads;
        if (b->rp_most_us > a->rp_most_us) {
            a->rp_most_us = b->rp_most_us;
            memcpy(a->rp_most, b->rp_most, sizeof a->rp_most);
        }
    }
#define MOST(f) a->f = b->f > a->f ? b->f : a->f
    MOST(save_most), MOST(hash_most), MOST(load_most), MOST(resim_most), MOST(update_most), MOST(copy_most);
    MOST(tex_most), MOST(settle_most);
#undef MOST
}

static double avg_ms(uint64_t total, unsigned n) {
    return n ? total / 1000.0 / n : 0.0;
}

/* a frame run again, by the game's routines */
static void report_parts(const char* what, const char* which, const double* ms, double whole) {
    static const char* const names[RP_COUNT] = {
        "system", "players", "shots", "player effects", "stage objects", "effects", "gauges", "stage", "hit check",
        "rules", "draw lists", "tiles", "unpacking", "reloads", "drawing", "sprites", "text", "other"
    };
    char line[640];
    double known = 0;
    int i, n = 0;
    for (i = 0; i < RP_COUNT; i++) {
        known += ms[i];
        n += snprintf(line + n, sizeof line - (size_t)n, "%s%s %.3f", i ? ", " : "", names[i], ms[i]);
    }
    host_log("stress: %s: %s %.2f ms by routine = %s, outside them %.3f", what, which, whole, line, whole - known);
}

static void report(const STATS* s, const char* what) {
    host_log("stress: %s, %d back: %u frames shown, %u run again, %u saves, %u loads; %u desyncs by GekkoNet, %u by "
             "the pieces; the session made again %u times for the RAM's set, %u at the disc's barriers",
             what, back, s->shown, s->resims, s->saves, s->loads, s->desyncs, s->mine, restarts, barriers);
    host_log("stress: %s: a save %.2f ms (the most %.2f) and its sums %.2f ms (%.2f), a load %.2f ms (%.2f), a frame run "
             "again %.2f ms (%.2f); each frame's whole work %.2f ms (the most %.2f)",
             what, avg_ms(s->save_us, s->saves), s->save_most / 1000.0, avg_ms(s->hash_us, s->saves),
             s->hash_most / 1000.0, avg_ms(s->load_us, s->loads), s->load_most / 1000.0, avg_ms(s->resim_us, s->resims),
             s->resim_most / 1000.0, avg_ms(s->update_us, s->shown), s->update_most / 1000.0);
    host_log("stress: %s: a load's copies %.2f ms (the most %.2f), its textures marked %.2f ms (the most %.2f; %.1f "
             "a load, of %.1f journal entries); left by the frames run again, reloaded before a frame shown %.2f ms "
             "(the most %.2f; %.1f reloads)",
             what, avg_ms(s->copy_us, s->loads), s->copy_most / 1000.0, avg_ms(s->tex_us, s->loads), s->tex_most / 1000.0,
             s->loads ? (double)s->reloads / s->loads : 0.0, s->loads ? (double)s->entries / s->loads : 0.0,
             avg_ms(s->settle_us, s->settles), s->settle_most / 1000.0,
             s->settles ? (double)s->settle_reloads / s->settles : 0.0);
    if (s->rz_frames == 0) {
        host_log("stress: %s: a frame run again's parts not timed (the debug menu's PROFILE THE GAME off)", what);
    } else {
        double n = s->rz_frames, z[VITA_PROF_RESIM_N], known = 0, whole = s->rz_us / 1000.0 / n;
        int i;
        for (i = 0; i < VITA_PROF_RESIM_N; i++) {
            z[i] = s->rz[i] / 1000.0 / n;
            known += z[i];
        }
        host_log("stress: %s: a frame run again %.2f ms = models %.2f, sprites %.2f, strips %.2f, texture loads %.2f, "
                 "disc %.2f, setup %.2f, interrupts %.2f, the sound's mix %.2f, the game's own code and the rest %.2f "
                 "(%u frames timed)", what, whole, z[0], z[1], z[2], z[3], z[4], z[5], z[6], z[7],
                 whole > known ? whole - known : 0.0, s->rz_frames);
        {
            double ms[RP_COUNT];
            for (i = 0; i < RP_COUNT; i++) {
                ms[i] = s->rp[i] / 1000.0 / n;
            }
            report_parts(what, "a frame run again", ms, s->rp_us / 1000.0 / n);
            for (i = 0; i < RP_COUNT; i++) {
                ms[i] = s->rp_most[i] / 1000.0;
            }
            report_parts(what, "the longest", ms, s->rp_most_us / 1000.0);
            host_log("stress: %s: the timing itself %.0f clock reads a frame, about %.3f ms", what, s->rp_reads / n,
                     s->rp_reads / n * vita_prof_read_x100 / 100000.0);
        }
    }
    host_log("stress: %s: a save's thread and regions %.2f ms, the game's data and bss %.2f ms, the RAM's set %.2f ms",
             what, avg_ms(s->sv_th_us, s->saves), avg_ms(s->sv_span_us, s->saves), avg_ms(s->sv_ram_us, s->saves));
}

static void session_end(void) {
    if (gs != NULL) {
        gekko_destroy(&gs);
    }
}

static int session_make(void) {
    GekkoConfig c;
    unsigned i;
    memset(&c, 0, sizeof c);
    c.num_players = 2;
    c.input_size = INPUT_SIZE;
    c.state_size = sizeof(uint32_t);    /* the frame, net_state.c's ring holds the save */
    c.max_input_prediction_window = (unsigned char)back;
    c.check_distance = (unsigned)back;
    c.desync_detection = true;
    look_state = 0;     /* a new session's frames count from 0 again */
    vita_state_ram_look_drop();
    if (!gekko_create(&gs, GekkoStressSession)) {
        return 0;
    }
    gekko_start(gs, &c);
    gekko_add_actor(gs, GekkoLocalPlayer, NULL);
    gekko_add_actor(gs, GekkoLocalPlayer, NULL);
    for (i = 0; i < HISTORY; i++) {
        hist[i].frame = -1;
    }
    vita_state_check_reset();   /* frames count from 0 again */
    return 1;
}

static void stop(const char* why) {
    if (state == ST_RUNNING || state == ST_WARMING || state == ST_BARRIER) {
        stats_add(&all_st, &now_st);
        if (state != ST_WARMING) {
            report(&all_st, "the whole test");
            vita_tiles_report("the whole test", 1);
        }
        host_log("stress: over (%s)", why);
        snprintf(status, sizeof status, "%u DESYNCS IN %u FRAMES", all_st.desyncs + all_st.mine, all_st.shown);
    } else {
        unsigned k;
        for (k = 0; why[k] != 0 && k < sizeof status - 1; k++) {
            status[k] = why[k] >= 'a' && why[k] <= 'z' ? (char)(why[k] - 32) : why[k];
        }
        status[k] = 0;
    }
    session_end();
    vita_state_live_resim(0);
    {
        uint32_t su;
        vita_state_tex_settle(&su);     /* a load's textures not reloaded yet */
    }
    vita_state_live(0);
    state = ST_OFF;
}

/* a save's pieces against the frame's first save's: the ones that differ named (the first desyncs only) */
static uint32_t sums_check(int f) {
    uint32_t sum[PIECES], h = 2166136261u;
    int n = vita_state_live_sums((uint32_t)f, sum, PIECES), i, bad = 0;
    unsigned k = (unsigned)f % HISTORY;
    if (n < 0) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        h = (h ^ sum[i]) * 16777619u;
    }
    if (hist[k].frame == f && hist[k].n == n) {
        for (i = 0; i < n; i++) {
            if (sum[i] != hist[k].sum[i]) {
                if (now_st.mine + all_st.mine < DESYNCS_TOLD && bad < 8) {
                    char name[64];
                    vita_state_live_sum_name(i, name, sizeof name);
                    host_log("stress:   frame %d run again differs in %s", f, name);
                }
                bad++;
            }
        }
        if (bad > 0) {
            now_st.mine++;
            if (look_state == 0 && looks < LOOKS_MOST) {
                look_state = 1;
            }
            host_log("stress: frame %d run again came out different (%d of %d pieces)", f, bad, n);
        }
    } else {
        hist[k].frame = f, hist[k].n = n;
        memcpy(hist[k].sum, sum, sizeof sum[0] * (size_t)n);
    }
    return h | 1u;
}

static void pack(unsigned char* p, uint32_t player, int coin, int test) {
    p[0] = (unsigned char)player, p[1] = (unsigned char)(player >> 8);
    p[2] = (unsigned char)(player >> 16), p[3] = (unsigned char)(player >> 24);
    p[4] = (unsigned char)(coin != 0), p[5] = (unsigned char)(test != 0);
}

static void unpack(const unsigned char* p, uint32_t* player, int* coin, int* test) {
    *player = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    *coin |= p[4], *test |= p[5];
}

/* each frame's inputs as first run, against a run again's (a run again given other inputs isn't the game's fault) */
static unsigned char adv_in[HISTORY][2 * INPUT_SIZE];
static int adv_frame[HISTORY] = {-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
static unsigned adv_told;

static void inputs_check(int f, int again, const unsigned char* inputs) {
    unsigned k = (unsigned)f % HISTORY;
    if (!again) {
        adv_frame[k] = f;
        memcpy(adv_in[k], inputs, sizeof adv_in[k]);
    } else if (adv_frame[k] == f && memcmp(adv_in[k], inputs, sizeof adv_in[k]) != 0 && adv_told++ < 8) {
        host_log("stress: frame %d run again with other inputs (%02X%02X%02X%02X/%02X%02X%02X%02X first, "
                 "%02X%02X%02X%02X/%02X%02X%02X%02X again)", f, adv_in[k][3], adv_in[k][2], adv_in[k][1], adv_in[k][0],
                 adv_in[k][9], adv_in[k][8], adv_in[k][7], adv_in[k][6], inputs[3], inputs[2], inputs[1], inputs[0],
                 inputs[9], inputs[8], inputs[7], inputs[6]);
    }
}

static void stress_frame(HOST_INPUT* in) {
    unsigned char a[INPUT_SIZE], b[INPUT_SIZE];
    GekkoGameEvent** ev;
    GekkoSessionEvent** se;
    uint64_t t_update = us();
    int n, i, shown = 0, watching = 0;
    pack(a, in->player[0], in->coin, in->test);
    pack(b, in->player[1], 0, 0);
    gekko_add_local_input(gs, 0, a);
    gekko_add_local_input(gs, 1, b);
    ev = gekko_update_session(gs, &n);
    for (i = 0; i < n; i++) {
        GekkoGameEvent* e = ev[i];
        uint64_t t0 = us();
        if (e->type == GekkoAdvanceEvent) {
            int again = e->data.adv.rolling_back;
            last_again = again;
            inputs_check(e->data.adv.frame, again, e->data.adv.inputs);
            in->coin = in->test = 0;
            unpack(e->data.adv.inputs, &in->player[0], &in->coin, &in->test);
            unpack(e->data.adv.inputs + INPUT_SIZE, &in->player[1], &in->coin, &in->test);
            if (!again) {
                uint32_t su;
                unsigned sr = vita_state_tex_settle(&su);
                if (su != 0) {
                    now_st.settles++, now_st.settle_reloads += sr, now_st.settle_us += su;
                    now_st.settle_most = su > now_st.settle_most ? su : now_st.settle_most;
                }
            }
            vita_state_live_resim(again);
            {
                int profiled = again && vita_prof_on;
                uint64_t t2 = us();
                watching = !again && now_st.shown % 15 == 0;
                if (watching) {
                    vita_tiles_watch(1);
                }
                vita_prof_resim(again);
                naomi_run_frame();
                vita_prof_resim(0);
                if (profiled && vita_prof_on) {
                    vita_prof_resim_take(now_st.rz);
                    uint32_t whole, reads;
                    const uint32_t* parts = vita_prof_resim_parts(&whole, &reads);
                    int k;
                    now_st.rz_us += us() - t2;
                    now_st.rz_frames++;
                    for (k = 0; k < RP_COUNT; k++) {
                        now_st.rp[k] += parts[k];
                    }
                    now_st.rp_us += whole, now_st.rp_reads += reads;
                    if (whole > now_st.rp_most_us) {
                        now_st.rp_most_us = whole;
                        memcpy(now_st.rp_most, parts, sizeof now_st.rp_most);
                    }
                } else if (again) {
                    uint64_t drop[VITA_PROF_RESIM_N] = { 0 };
                    vita_prof_resim_take(drop);
                }
            }
            vita_state_live_resim(0);
            if (again) {
                now_st.resims++;
                timed(&now_st.resim_us, &now_st.resim_most, t0);
            } else {
                shown = 1;
                vita_state_live_sample(1);      /* the set grows between sessions only */
                hud_gone = host_hud_drawn() ? 0 : hud_gone + 1;
            }
        } else if (e->type == GekkoSaveEvent) {
            int f = e->data.save.frame;
            uint32_t token = (uint32_t)f;
            uint64_t t1;
            if (!vita_state_live_save((uint32_t)f)) {
                host_log("stress: frame %d couldn't be saved", f);
                stop("a save failed");
                return;
            }
            timed(&now_st.save_us, &now_st.save_most, t0);
            {
                uint32_t a, b, c;
                vita_state_live_save_parts(&a, &b, &c);
                now_st.sv_th_us += a, now_st.sv_span_us += b, now_st.sv_ram_us += c;
            }
            t1 = us();
            *e->data.save.checksum = sums_check(f);
            timed(&now_st.hash_us, &now_st.hash_most, t1);
            memcpy(e->data.save.state, &token, sizeof token);
            *e->data.save.state_len = sizeof token;
            now_st.saves++;
            if (look_state == 1 && !last_again) {
                vita_state_ram_look((uint32_t)f);
                look_state = 2, look_at = f;
            } else if (look_state == 2 && last_again && f == look_at) {
                vita_state_ram_compare((uint32_t)f);
                look_state = 0;
                looks++;
            }
        } else if (e->type == GekkoLoadEvent) {
            uint32_t token;
            memcpy(&token, e->data.load.state, sizeof token);
            if (token != (uint32_t)e->data.load.frame || !vita_state_live_load(token)) {
                host_log("stress: frame %d's save couldn't be put back (the slot's frame %d)", e->data.load.frame,
                         (int)token);
                stop("a load failed");
                return;
            }
            timed(&now_st.load_us, &now_st.load_most, t0);
            now_st.loads++;
            {
                uint32_t cu, tu;
                unsigned rl, en;
                vita_state_live_load_parts(&cu, &tu, &rl, &en);
                now_st.copy_us += cu, now_st.tex_us += tu, now_st.reloads += rl, now_st.entries += en;
                now_st.copy_most = cu > now_st.copy_most ? cu : now_st.copy_most;
                now_st.tex_most = tu > now_st.tex_most ? tu : now_st.tex_most;
            }
        }
    }
    se = gekko_session_events(gs, &n);
    for (i = 0; i < n; i++) {
        if (se[i]->type == GekkoDesyncDetected) {
            if (now_st.desyncs + all_st.desyncs < DESYNCS_TOLD) {
                host_log("stress: GekkoNet: frame %d desynced (%08X, first %08X)", se[i]->data.desynced.frame,
                         se[i]->data.desynced.local_checksum, se[i]->data.desynced.remote_checksum);
            }
            now_st.desyncs++;
        }
    }
    if (shown) {
        now_st.shown++;
        timed(&now_st.update_us, &now_st.update_most, t_update);
        if (watching) {
            vita_tiles_verify();        /* after the frame's time is taken */
        }
        if (now_st.shown % REPORT_FRAMES == 0) {
            vita_tiles_verify_pics();
            report(&now_st, "the last 10 s");
            vita_tiles_report("the last 10 s", 0);
            stats_add(&all_st, &now_st);
            memset(&now_st, 0, sizeof now_st);
        }
    }
}

/* the session's way of reading the disc (each read complete a fixed number of frames after it is asked), while the
   test is on: as a session's frames run again, the reads do */
int vita_gekko_fixed_reads(void) {
    return state == ST_WARMING || state == ST_RUNNING || state == ST_BARRIER;
}

int vita_gekko_stress_on(void) {
    return state != ST_OFF || asked_back > 0;
}

/* the main loop's frame while the test is asked for or on (net_state.c's vita_state_frame) */
void vita_gekko_stress_frame(HOST_INPUT* in) {
    if (asked_stop) {
        asked_stop = 0, asked_back = 0;
        stop("stopped");
        naomi_run_frame();
        return;
    }
    if (state == ST_OFF) {
        back = asked_back;
        asked_back = 0;
        if (vita_net_active()) {
            host_log("stress: not in a session");
            snprintf(status, sizeof status, "NOT IN A SESSION");
            naomi_run_frame();
            return;
        }
        state = ST_ASKED;
        hud_gone = 0;
        snprintf(status, sizeof status, "WAITING FOR A FIGHT");
    }
    if (state == ST_ASKED) {
        naomi_run_frame();
        if (!host_hud_drawn()) {
            return;
        }
        if (!vita_state_live(1)) {
            stop("no memory for the ring");
            return;
        }
        memset(&now_st, 0, sizeof now_st);
        memset(&all_st, 0, sizeof all_st);
        restarts = barriers = looks = 0;
        warm_left = WARM_FRAMES;
        state = ST_WARMING;
        snprintf(status, sizeof status, "LEARNING THE FIGHT'S RAM");
        return;
    }
    if (state == ST_WARMING) {
        naomi_run_frame();
        vita_state_live_sample(0);
        hud_gone = host_hud_drawn() ? 0 : hud_gone + 1;
        if (hud_gone >= HUD_GRACE) {
            stop("the fight is over");
        } else if (--warm_left == 0) {
            if (!session_make()) {
                stop("no GekkoNet session");
                return;
            }
            host_log("stress: on, %d frames back each frame", back);
            state = ST_RUNNING;
        }
        return;
    }
    if (state == ST_RUNNING && vita_state_live_growing()) {
        session_end();
        vita_state_live_release();
        restarts++;
        naomi_run_frame();      /* a plain frame: the next save has the game thread's registers of its end */
        if (!session_make()) {
            stop("no GekkoNet session");
        }
        return;
    }
    if (state == ST_BARRIER) {
        /* plain frames until the disc is still a frame and no read waits for its frame */
        unsigned ops = dc_disc_ops;
        naomi_run_frame();
        vita_state_live_sample(1);
        hud_gone = host_hud_drawn() ? 0 : hud_gone + 1;
        if (hud_gone >= HUD_GRACE) {
            stop("the fight is over");
        } else if (ops == dc_disc_ops && !dc_gd_read_due()) {
            if (vita_state_live_growing()) {
                vita_state_live_release();      /* no session holds a save: the set's new blocks join now */
                restarts++;
            }
            if (!session_make()) {
                stop("no GekkoNet session");
                return;
            }
            state = ST_RUNNING;
        }
        return;
    }
    {
        unsigned ops = dc_disc_ops;
        stress_frame(in);
        if (state == ST_RUNNING && (ops != dc_disc_ops || dc_gd_read_due())) {
            session_end();      /* no load back past this frame */
            vita_tiles_settle();        /* while the sprites they come from are there */
            barriers++;
            state = ST_BARRIER;
        }
    }
    if (state == ST_RUNNING || state == ST_BARRIER) {
        snprintf(status, sizeof status, "%u FRAMES  %u DESYNCS", all_st.shown + now_st.shown,
                 all_st.desyncs + now_st.desyncs + all_st.mine + now_st.mine);
        if (hud_gone >= HUD_GRACE) {
            stop("the fight is over");
        }
    }
}

/* the debug menu's: start with n frames back, or stop */
void vita_gekko_stress_start(int n) {
    asked_stop = 0;
    asked_back = n;
}

void vita_gekko_stress_stop(void) {
    if (vita_gekko_stress_on()) {
        asked_stop = 1;
    }
}

int vita_gekko_stress_busy(void) {
    return vita_gekko_stress_on();
}

const char* vita_gekko_stress_status(void) {
    return status;
}

/* ---- the session (net_session.c starts and ends it): GekkoNet's, delay-based, as the upstream 3DS plays, or with a
   rollback of up to the host's ROLLBACK frames (2 to RB_MOST) (below, "the rollback") ----

   Its messages go through the rooms' link (net_room_send: AdHoc, the Wi-Fi network, the hole or the relay) as
   P_GEKKO packets; the rooms' thread hands the other's to net_gekko_packet, which queues them (one writer, one
   reader) for GekkoNet's receive on the game's thread. A frame's turn: this side's controls given, GekkoNet updated;
   its advance runs the frame on both sides' controls, once both are in for it (the delay's frames ahead: no guess, no
   frame run again). Until then the turn waits, reading the other's messages as they come (net_room's thread), and
   gives up after a while (the other gone). The side whose frames run ahead by most of the delay holds a frame now
   and then (net_play.c's net_step, as the 3DS and the MiSTer do), never more than one at a time.

   The check: GekkoNet's health checks compare, every few frames, a rolling sum: the game's data and bss in 64 parts,
   one hashed again each frame (net_session.c's vita_net_sum_part), the sum of the 64 the frame's. Out of step: the
   session ends. */

#include <stdlib.h>
#include <psp2/display.h>
#include <psp2/kernel/threadmgr.h>

#include "net_proto.h"
#include "net_record.h"
#include "net_session.h"
#ifdef MVC2_PC_GUEST
#include "pc_guest.h"
static int ng_replay;                       /* a recorded session running again */
#endif

int net_room_send(const void* data, int len);
int net_room_delay_for(int worst_ms);
uint32_t vita_net_sum_part(unsigned k);
int vita_state_live_has(uint32_t frame);
void dc_adx_counts(uint64_t* made, uint64_t* taken, uint64_t* expect);
void sdl_audio_counts(int* d, int* r, int* p, double* low, double* high);
SceUID vita_state_game_thread(void);
void board_frame_drop(void);        /* naomi_board.c: the game's thread gives up the frame it is in */
void net_gekko_close(void);
int net_gekko_ping_ms(void);

#define NG_SLOTS 128                /* messages queued from the rooms' thread */
#define NG_START_US 30000000ull     /* the other side in step within this, after the program's start */
#define NG_SILENT_US 8000000ull     /* no frame for this long: the other gone (GekkoNet's own timeout is 5 s) */
#define NG_PARTS 64
#define RB_MOST 8                   /* the ROLLBACK box's most: the ring keeps 10 saves */

static struct {
    int len;
#ifdef MVC2_PC_GUEST
    uint64_t due;                   /* a test's made-up distance (pc_guest.c) */
#endif
    uint8_t data[NET_GEKKO_MOST];
} ng_q[NG_SLOTS];
static volatile unsigned ng_head, ng_tail;
static volatile uint32_t ng_session;        /* the session whose messages are taken (0: none) */
static volatile int ng_open;

static GekkoSession* ng;
static int ng_local, ng_delay, ng_started, ng_over;
static unsigned ng_events_seen;
static uint64_t ng_since, ng_shown_at;
static uint32_t ng_part[NG_PARTS], ng_sum;
static double ng_debt;
static unsigned ng_holds_told;              /* long waits in the log */
static GekkoNetResult* ng_got[NG_SLOTS];
static char ng_peer[] = "peer";             /* the one other side's address, to GekkoNet */
static struct {
    unsigned frames, base, holds, waits, desyncs;       /* base: the frames before this report's */
    uint64_t wait_us, wait_most, sum_us;
    /* the rollback's: frames run on a guess, saves, loads, frames run again, given up at the disc, waits there */
    unsigned guesses, saves, loads, again, dropped, sures, deep[RB_MOST + 2];
    uint64_t save_us, load_us, again_us, settle_us, sure_us, work_us, work_most;
} ng_st;

/* ---- the rollback ----

   A frame may run before the other side's controls for it are in, on a guess (they stay as they last were), up to
   ng_window such frames (the host's ROLLBACK box): the delay is that much shorter in a fight. The controls come and were not those: the game
   is taken back to before the first wrong frame (net_state.c's ring) and the frames since run again, unseen.

     guesses    in a fight only: the ring on for RB_WARM frames first, so that the RAM's set has learned the fight's
                blocks. Outside one (the menus, the loadings) the session is delay-based as ever, with the whole of
                the delay the round trip asks for; each side changes its own delay and window when it wants to.
     saves      only before a frame that runs on a guess: where a load can go back to. A frame whose controls are in
                costs nothing more than it did.
     the disc   what the port does for a file or a song isn't in a save: a frame on a guess that is about to open,
                read or close one waits there for the controls (vita_gekko_disc_op). The guess right, it goes on;
                wrong, it is given up on the spot and run again after the load. While a read is due no frame runs on
                a guess.
     the sums   the rolling sum's parts are taken back with the game, and the record's frames rewritten; GekkoNet
                compares only frames whose controls were in on both sides. */

#define RB_WARM 120
#define RB_GONE 60              /* frames without the gauges: the fight over */
#define RB_CALM 20              /* frames after the disc was touched with the whole delay */
#define RB_GROW 30              /* frames a new block of RAM waits for a moment with no guess, before one is made */

enum { RB_NONE, RB_WARMING, RB_ON, RB_FAILED };

static int ng_rb, ng_box, ng_window;        /* the session may roll back; the host's DELAY box (-1 AUTO), ROLLBACK
                                               box (the frames guessed at most) */
static int ng_hud_n;                        /* the frames the latest correction ran again */
static unsigned ng_hud_at;                  /* and the frame shown then */
static int ng_fight_delay, ng_delay_now, ng_window_now;
static int rb_state, rb_warm, rb_gone, rb_calm, rb_grow, rb_late;   /* rb_late: frames in a row that waited */
static int ng_state_at;                     /* the frame whose end the memory holds (RB_DIRTY: none's) */
#define RB_DIRTY (-100)
static int ng_unsettled;                    /* a load's or a frame run again's textures not loaded yet */
static volatile int ng_run_f = -1, ng_run_guess, ng_gave_up, ng_touched;
static uint32_t ng_part_was[16];            /* each of the last frames' part before it was hashed again */

/* a GekkoNet message from the other side queued for the game's thread (one writer: the rooms' thread, or the
   loopback test's) */
static void ng_enqueue(const uint8_t* d, int n) {
    unsigned h = ng_head;
    if (!ng_open || n <= 0 || n > NET_GEKKO_MOST || h - ng_tail >= NG_SLOTS) {
        return;
    }
    memcpy(ng_q[h % NG_SLOTS].data, d, (size_t)n);
    ng_q[h % NG_SLOTS].len = n;
#ifdef MVC2_PC_GUEST
    {
        static uint64_t last;
        uint64_t due = us() + pc_guest_net_lag_us();
        last = due > last ? due : last;         /* in the order they came */
        ng_q[h % NG_SLOTS].due = last;
    }
#endif
    __sync_synchronize();
    ng_head = h + 1;
}

/* the rooms' thread: a P_GEKKO packet from the other console */
void net_gekko_packet(const void* buf, int len) {
    const NET_GEKKO* p = buf;
    if (len < (int)sizeof(NET_GEKKO) || p->h.magic != NET_MAGIC || p->h.version != NET_VERSION ||
        p->session != ng_session) {
        return;
    }
    ng_enqueue((const uint8_t*)buf + sizeof(NET_GEKKO), len - (int)sizeof(NET_GEKKO));
}

/* the loopback test's (below) */
static int lb_on, lb_want;
static void lb_push(int to_ghost, const void* data, int n);
static void lb_begin(int delay);
static void lb_end(void);
static volatile int ng_last_frame = -1;    /* the last frame the game ran in the session */
static volatile uint32_t lb_sum[256], lb_sum_frame[256];
static volatile uint16_t lb_pad[64];
static volatile unsigned lb_pad_w;

static void ng_send(GekkoNetAddress* to, const char* data, int n) {
    uint8_t b[sizeof(NET_GEKKO) + NET_GEKKO_MOST];
    NET_GEKKO* p = (NET_GEKKO*)b;
    static uint32_t seq;
    (void)to;
    if (n <= 0 || n > NET_GEKKO_MOST) {
        return;
    }
    if (lb_on) {
        lb_push(1, data, n);    /* to the loopback test's other side */
        return;
    }
    memset(p, 0, sizeof *p);
    p->h.magic = NET_MAGIC, p->h.version = NET_VERSION, p->h.type = P_GEKKO, p->h.seq = ++seq;
    p->session = ng_session;
    memcpy(b + sizeof *p, data, (size_t)n);
    net_room_send(b, (int)sizeof *p + n);
}

static GekkoNetResult** ng_receive(int* length) {
    int k = 0;
    while (ng_tail != ng_head && k < NG_SLOTS) {
        unsigned t = ng_tail;
        GekkoNetResult* r;
        void *d, *a;
        __sync_synchronize();
#ifdef MVC2_PC_GUEST
        if (ng_q[t % NG_SLOTS].due > us()) {
            break;
        }
#endif
        r = malloc(sizeof *r);
        d = malloc((size_t)ng_q[t % NG_SLOTS].len);
        a = malloc(sizeof ng_peer - 1);
        if (r == NULL || d == NULL || a == NULL) {
            free(r), free(d), free(a);
            break;
        }
        memcpy(d, ng_q[t % NG_SLOTS].data, (size_t)ng_q[t % NG_SLOTS].len);
        memcpy(a, ng_peer, sizeof ng_peer - 1);
        r->addr.data = a, r->addr.size = sizeof ng_peer - 1;
        r->data = d, r->data_len = (unsigned)ng_q[t % NG_SLOTS].len;
        ng_got[k++] = r;
        __sync_synchronize();
        ng_tail = t + 1;
    }
    *length = k;
    return ng_got;
}

static void ng_free(void* p) {
    free(p);
}

static GekkoNetAdapter ng_adapter = { ng_send, ng_receive, ng_free };

static void ng_rb_off(void) {
    if (rb_state == RB_WARMING || rb_state == RB_ON) {
        uint32_t su;
        vita_state_live_resim(0);
        vita_state_tex_settle(&su);
        vita_state_live(0);
    }
    rb_state = RB_NONE;
    ng_unsettled = 0;
}

/* the main loop's thread, as the program starts again for a session (net_session.c); delay is the whole one, the
   round trip's; box the DELAY box's frames with the rollback (-1: AUTO) */
void net_gekko_open(int host, uint32_t session, int delay, int netcode) {
    int rollback = netcode & 1, box = (netcode >> 4 & 15) - 1, win = netcode >> 1 & 7;
    GekkoConfig c;
    GekkoNetAddress a;
    net_gekko_close();
    memset(ng_part, 0, sizeof ng_part);
    ng_sum = 0, ng_debt = 0, ng_holds_told = 0;
    ng_last_frame = -1, ng_state_at = -1;
    memset(ng_part_was, 0, sizeof ng_part_was);
    if (!rollback && box >= 0) {
        /* DELAY's box: the whole delay, the round trip's put aside */
        delay = box < NET_DELAY_MIN ? NET_DELAY_MIN : box > NET_DELAY_MAX ? NET_DELAY_MAX : box;
        box = -1;
    }
    ng_rb = rollback, ng_box = box;
    /* ROLLBACK's box, AUTO (7): the round trip's delay but a frame, 2 at least */
    ng_window = !rollback ? 0 : win != 7 ? 2 + win : delay - 1 < 2 ? 2 : delay - 1;
    ng_window = ng_window > RB_MOST ? RB_MOST : ng_window;
    ng_hud_n = 0, ng_hud_at = 0;
    rb_state = RB_NONE, rb_gone = RB_GONE, rb_calm = 0, rb_grow = 0, rb_late = 0;
    ng_run_f = -1, ng_run_guess = ng_gave_up = ng_touched = ng_unsettled = 0;
    /* in a fight the guesses stand for ng_window frames of the delay: no less than the rest, or the game waits at
       every frame. AUTO keeps one at least: the fewest guesses that still take a frame or two off */
    if (rollback && box > delay) {
        delay = box;
    }
    ng_fight_delay = delay > ng_window ? delay - ng_window : 0;
    if (ng_fight_delay < (box >= 0 ? box : 1)) {
        ng_fight_delay = box >= 0 ? box : 1;
    }
    net_rec_open(session, host, delay);
#ifdef MVC2_PC_GUEST
    if (pc_guest_replaying()) {
        ng_replay = 1;
        return;
    }
#endif
    memset(&c, 0, sizeof c);
    c.num_players = 2;
    c.input_size = 2;               /* the JVS switches' low 16 bits, as the game reads them */
    c.state_size = 16;              /* nothing kept there: the health checks' sums alone */
    c.max_input_prediction_window = (unsigned char)ng_window;
    c.limited_saving = !ng_rb;      /* limited, GekkoNet takes the game back every few frames to save it */
    c.desync_detection = true;
    if (!gekko_create(&ng, GekkoGameSession)) {
        host_log("netplay: no GekkoNet session");
        net_session_end("GekkoNet's session couldn't be made");
        return;
    }
    gekko_start(ng, &c);
    gekko_net_adapter_set(ng, &ng_adapter);
    a.data = ng_peer, a.size = sizeof ng_peer - 1;
    if (host) {
        ng_local = gekko_add_actor(ng, GekkoLocalPlayer, NULL);
        gekko_add_actor(ng, GekkoRemotePlayer, &a);
    } else {
        gekko_add_actor(ng, GekkoRemotePlayer, &a);
        ng_local = gekko_add_actor(ng, GekkoLocalPlayer, NULL);
    }
    ng_delay = ng_delay_now = delay;
    ng_window_now = 0;
    gekko_set_input_prediction_window(ng, 0);
    gekko_set_local_delay(ng, ng_local, (unsigned char)delay);
    gekko_set_disconnect_timeout(ng, 5000);
    ng_started = ng_over = 0, ng_events_seen = 0;
    ng_since = us(), ng_shown_at = 0;
    memset(&ng_st, 0, sizeof ng_st);
    ng_tail = ng_head;
    ng_session = session;
    __sync_synchronize();
    ng_open = 1;
    if (ng_rb) {
        host_log("netplay: GekkoNet session as player %d, with rollback: %d frames of delay, %d and up to %d on a guess "
                 "in a fight", host ? 1 : 2, delay, ng_fight_delay, ng_window);
    } else {
        host_log("netplay: GekkoNet session as player %d, delay-based, %d frames of delay", host ? 1 : 2, delay);
    }
    if (lb_want) {
        lb_begin(delay);
    }
}

static void ng_report(const char* what) {
    host_log("netplay: %s: %u frames, %u held to keep level, %u waits over 1 ms (%.1f ms in all, the worst %.1f), the "
             "sums %.3f ms a frame; %u desyncs; ping %d ms",
             what, ng_st.frames, ng_st.holds, ng_st.waits, ng_st.wait_us / 1000.0, ng_st.wait_most / 1000.0,
             avg_ms(ng_st.sum_us, ng_st.frames - ng_st.base), ng_st.desyncs, net_gekko_ping_ms());
    {
        uint64_t made, taken, expect;
        int dr, dry, pl;
        double lo, hi;
        dc_adx_counts(&made, &taken, &expect);
        sdl_audio_counts(&dr, &dry, &pl, &lo, &hi);
        host_log("netplay: %s: the sound: %d frames made, %d dropped, %d ran dry, the queue %.2f to %.2f frames; the "
                 "song %llu samples taken for %llu made (%llu at its rate)", what, pl, dr, dry, lo < 99 ? lo : 0.0, hi,
                 (unsigned long long)taken, (unsigned long long)made, (unsigned long long)(expect >> 16));
    }
    if (ng_rb && ng_st.guesses + ng_st.loads != 0) {
        char by[96];
        int k, m = 0;
        for (k = 1; k <= ng_window && m < (int)sizeof by; k++) {
            m += snprintf(by + m, sizeof by - (size_t)m, "%s%u by %d", k > 1 ? ", " : "", ng_st.deep[k], k);
        }
        host_log("netplay: %s: %u frames on a guess, %u saves (%.2f ms), %u times taken back (%.2f ms; %s), %u frames "
                 "run again (%.2f ms), textures %.2f ms a time, %u given up at the disc, %u waits there (%.1f ms); a "
                 "frame's whole work %.2f ms (the most %.2f)",
                 what, ng_st.guesses, ng_st.saves, avg_ms(ng_st.save_us, ng_st.saves), ng_st.loads,
                 avg_ms(ng_st.load_us, ng_st.loads), by, ng_st.again, avg_ms(ng_st.again_us, ng_st.again),
                 avg_ms(ng_st.settle_us, ng_st.loads), ng_st.dropped, ng_st.sures, ng_st.sure_us / 1000.0,
                 avg_ms(ng_st.work_us, ng_st.frames - ng_st.base), ng_st.work_most / 1000.0);
    }
}

void net_gekko_close(void) {
#ifdef MVC2_PC_GUEST
    if (ng_replay) {
        ng_replay = 0;
        net_rec_close(1);       /* the state as it stopped, to hold against the console's */
        pc_guest_replay_over();
    }
#endif
    if (ng == NULL) {
        return;
    }
    net_rec_close(ng_over);
    ng_report("the session's end");
    ng_rb_off();
    lb_end();
    ng_open = 0;
    __sync_synchronize();
    gekko_destroy(&ng);
    ng_session = 0;
}

/* the side this console plays in a session (its pad's vibration, input_sdl.c), -1 when none */
int vita_gekko_local_side(void) {
    return ng != NULL ? ng_local : -1;
}

int vita_gekko_net_on(void) {
#ifdef MVC2_PC_GUEST
    if (ng_replay) {
        return 1;
    }
#endif
    return ng != NULL;
}

/* the HUD's: the frames the latest correction ran again, 0 after half a second without one; -1 delay-based */
int net_gekko_rollback_shown(void) {
    if (ng == NULL || !ng_rb) {
        return -1;
    }
    return ng_st.frames - ng_hud_at <= 30 ? ng_hud_n : 0;
}

/* the frames between this side's controls and the game, as they are now */
int net_gekko_delay(void) {
    return ng_delay_now;
}

int net_gekko_ping_ms(void) {
    GekkoNetworkStats s;
    if (ng == NULL || !ng_started) {
        return -1;
    }
    memset(&s, 0, sizeof s);
    gekko_network_stats(ng, ng_local == 0 ? 1 : 0, &s);
    return s.avg_ping > 0 ? (int)(s.avg_ping + 0.5f) : (int)s.last_ping;
}

static void ng_end(const char* why) {
    if (!ng_over) {
        ng_over = 1;
        net_session_end(why);
    }
}

/* GekkoNet's session events since the last look */
static void ng_events(void) {
    int n, i;
    GekkoSessionEvent** se = gekko_session_events(ng, &n);
    if ((unsigned)n < ng_events_seen) {
        ng_events_seen = 0;     /* a new update's list */
    }
    for (i = (int)ng_events_seen; i < n; i++) {
        switch (se[i]->type) {
        case GekkoPlayerConnected:
            host_log("netplay: player %d connected", se[i]->data.connected.handle + 1);
            break;
        case GekkoSessionStarted:
            host_log("netplay: in step after %.0f ms", (us() - ng_since) / 1000.0);
            ng_started = 1;
            ng_shown_at = us();
            break;
        case GekkoPlayerDisconnected:
            host_log("netplay: player %d left", se[i]->data.disconnected.handle + 1);
            ng_end("the other console stopped answering");
            break;
        case GekkoDesyncDetected:
            ng_st.desyncs++;
            host_log("netplay: frame %d differs: %08X here, %08X there (the part hashed then: %d of 64)",
                     se[i]->data.desynced.frame, se[i]->data.desynced.local_checksum,
                     se[i]->data.desynced.remote_checksum, se[i]->data.desynced.frame % NG_PARTS);
            net_rec_desync((unsigned)se[i]->data.desynced.frame, se[i]->data.desynced.local_checksum,
                           se[i]->data.desynced.remote_checksum);
            ng_end("the two games went out of step");
            break;
        default:
            break;
        }
    }
    ng_events_seen = (unsigned)n;
}

/* a frame's time with the other side's messages read as they come (the frame left out) */
static int ng_held_now;     /* the main loop's: this turn ran no frame (a hold), so it makes no sound frame */

int vita_gekko_take_held(void) {
    int h = ng_held_now;
    ng_held_now = 0;
    return h;
}

static void ng_hold(void) {
    ng_st.holds++;
    ng_held_now = 1;
#ifdef MVC2_PC_GUEST
    pc_guest_held();
#endif
    sceDisplayWaitVblankStart();
    gekko_network_poll(ng);
    ng_events();
}

/* a frame just run: the next 64th hashed, the rolling sum, the record */
static void ng_sum_frame(unsigned f, const HOST_INPUT* in) {
    uint32_t h = 2166136261u;
    int k;
    ng_part_was[f % 16] = ng_part[f % NG_PARTS];
    ng_part[f % NG_PARTS] = vita_net_sum_part(f % NG_PARTS);
    for (k = 0; k < NG_PARTS; k++) {
        h = (h ^ ng_part[k]) * 16777619u;
    }
    ng_sum = h;
    net_rec_frame(f, (in->player[0] & 0xffffu) | in->player[1] << 16, ng_sum, ng_part[f % NG_PARTS]);
}

#ifdef MVC2_PC_GUEST
/* a recorded session run again (pc_guest.c), no other side and no GekkoNet: each frame's sum against the record's */
static void ng_replay_frame(HOST_INPUT* in) {
    unsigned f = (unsigned)(ng_last_frame + 1);
    uint32_t pads;
    if (net_session_ending() || !pc_guest_replay_pads(f, &pads)) {
        naomi_run_frame();
        return;
    }
    in->player[0] = pads & 0xffffu, in->player[1] = pads >> 16;
    in->coin = 0, in->test = 0;
    naomi_run_frame();
    ng_sum_frame(f, in);
    ng_last_frame = (int)f;
    pc_guest_replay_sum(f, ng_sum);
}
#endif

/* ---- the rollback's frames ---- */

/* frame f and those before it ran, or will, on the controls both sides gave: 1; 0 not known yet; -1 one was wrong */
static int ng_sure(int f) {
    int bad = gekko_incorrect_frame(ng);
    if (bad >= 0 && bad <= f) {
        return -1;
    }
    return gekko_newest_input(ng, ng_local == 0 ? 1 : 0) >= f;
}

/* the other side's controls waited for, up to frame f's: 1 the guesses were right (or the session is over), 0 not */
static int ng_make_sure(int f) {
    uint64_t t0 = us();
    int s;
    while ((s = ng_sure(f)) == 0 && !ng_over) {
        sceKernelDelayThread(300);
        gekko_network_poll(ng);
        ng_events();
        if (us() - t0 > NG_SILENT_US) {
            host_log("netplay: no controls for frame %d for 8 s", f);
            ng_end("the other console stopped answering");
        }
    }
    ng_st.sures++;
    ng_st.sure_us += us() - t0;
    return s >= 0 || ng_over;
}

/* the game's thread is about to open, read or close a file, or to start or stop a song (dc_gd.c, dc_adx.c) */
void vita_gekko_disc_op(void) {
    uint32_t su;
    if (ng == NULL || ng_run_f < 0 || rb_state != RB_ON || sceKernelGetThreadId() != vita_state_game_thread()) {
        return;
    }
    if (ng_run_guess) {
        if (!ng_make_sure(ng_run_f)) {
            ng_gave_up = 1;
            board_frame_drop();     /* never back */
        }
        ng_run_guess = 0;
    }
    ng_touched = 1;
    /* what the frames run again left for later comes from RAM the disc may write over */
    vita_state_tex_settle(&su);
    vita_tiles_settle();
}

/* the memory back to the end of frame f */
static int ng_take_back(int f) {
    uint64_t t0 = us();
    int k, n = ng_last_frame - f;
    for (k = ng_last_frame; k > f && k > ng_last_frame - 16; k--) {
        ng_part[k % NG_PARTS] = ng_part_was[k % 16];
    }
    ng_last_frame = f;
    if (ng_state_at != f) {
        if (!vita_state_live_load((uint32_t)f)) {
            host_log("netplay: no save of frame %d to go back to", f);
            return 0;
        }
        ng_state_at = f;
        ng_unsettled = 1;
        ng_st.loads++;
        ng_st.load_us += us() - t0;
        ng_st.deep[n < 0 ? 0 : n > RB_MOST ? RB_MOST + 1 : n]++;
        ng_hud_n = n, ng_hud_at = ng_st.frames;
    }
    return 1;
}

/* GekkoNet's frame f run: 1, or 0 when a guess it stands on is known to be wrong (the rest of this turn's frames are
   left out: GekkoNet takes the game back at the next) */
static int ng_run(const GekkoGameEvent* e, HOST_INPUT* in) {
    const unsigned char* p = e->data.adv.inputs;
    int f = e->data.adv.frame, again = e->data.adv.rolling_back, live = rb_state == RB_ON, guess = 0;
    uint64_t t1;
    if (e->data.adv.predicted) {
        int s = ng_sure(f);
        if (s == 0) {
            /* a save first, unless the one just put back is this very moment */
            t1 = us();
            guess = live && vita_state_live_save((uint32_t)(f - 1));
            if (guess) {
                ng_st.saves++;
                ng_st.save_us += us() - t1;
            }
            if (!guess || dc_gd_read_due()) {
                s = ng_make_sure(f) ? 1 : -1;
                guess = 0;
            }
        }
        if (s < 0) {
            return 0;
        }
    }
    if (live && !again && ng_unsettled) {
        uint32_t su;
        vita_state_tex_settle(&su);
        ng_st.settle_us += su;
        ng_unsettled = 0;
    }
    in->player[0] = p[0] | (uint32_t)p[1] << 8;
    in->player[1] = p[2] | (uint32_t)p[3] << 8;
    in->coin = 0, in->test = 0;
    ng_run_guess = guess, ng_gave_up = 0, ng_touched = 0;
    __sync_synchronize();
    ng_run_f = f;
    if (live && again) {
        vita_state_live_resim(1);
    }
    t1 = us();
    naomi_run_frame();
    if (live && again) {
        vita_state_live_resim(0);
        ng_unsettled = 1;
        ng_st.again++;
        ng_st.again_us += us() - t1;
    }
    ng_run_f = -1;
    if (ng_gave_up) {
        ng_state_at = RB_DIRTY;
        ng_st.dropped++;
        return 0;
    }
    ng_st.guesses += (unsigned)guess;
    if (live && (ng_touched || dc_gd_read_due())) {
        rb_calm = RB_CALM;
        vita_tiles_settle();
    }
    t1 = us();
    ng_sum_frame((unsigned)f, in);
    lb_sum[f % 256] = ng_sum;
    __sync_synchronize();
    lb_sum_frame[f % 256] = (uint32_t)f;
    ng_last_frame = ng_state_at = f;
    ng_st.sum_us += us() - t1;
    if (!again) {
        ng_st.frames++;
        ng_shown_at = us();
        rb_gone = host_hud_drawn() ? 0 : rb_gone + (rb_gone < RB_GONE);
        rb_calm -= rb_calm > 0;
        if (live) {
            vita_state_live_sample(1);      /* the set grows between guesses only (ng_rb_turn) */
        }
    }
    return 1;
}

/* before a frame: whether it may run on a guess, and this side's delay */
static void ng_rb_turn(void) {
    int window = 0, delay = ng_delay, sure;
    if (!ng_rb || !ng_started) {
        return;
    }
    sure = ng_last_frame < 0 || ng_sure(ng_last_frame) > 0;
    switch (rb_state) {
    case RB_NONE:
        if (rb_gone == 0 && sure) {
            rb_state = vita_state_live(1) ? RB_WARMING : RB_FAILED;
            rb_warm = RB_WARM, rb_grow = 0;
            if (rb_state == RB_FAILED) {
                host_log("netplay: no memory for the rollback's ring: this fight is delay-based");
            }
        }
        break;
    case RB_WARMING:
        vita_state_live_sample(0);          /* no frame on a guess yet: the set grows at once */
        if (rb_gone >= RB_GONE) {
            ng_rb_off();
        } else if (--rb_warm <= 0) {
            rb_state = RB_ON;
        }
        break;
    case RB_ON:
        if (rb_gone >= RB_GONE) {
            if (sure) {
                ng_rb_off();
            }
            break;
        }
        if (vita_state_live_growing()) {
            if (sure) {
                vita_state_live_release();
                rb_grow = 0;
            } else {
                rb_grow++;
            }
        }
        window = rb_grow < RB_GROW && !dc_gd_read_due() ? ng_window : 0;
        delay = rb_calm > 0 ? ng_delay : ng_fight_delay;
        break;
    case RB_FAILED:
        rb_state = rb_gone >= RB_GONE ? RB_NONE : RB_FAILED;
        break;
    }
    if (window != ng_window_now) {
        ng_window_now = window;
        gekko_set_input_prediction_window(ng, (unsigned char)window);
    }
    if (delay != ng_delay_now) {
        ng_delay_now = delay;
        gekko_set_local_delay(ng, ng_local, (unsigned char)delay);
    }
}

/* the main loop's frame in a session (net_state.c's vita_state_frame) */
void vita_gekko_net_frame(HOST_INPUT* in) {
    unsigned char mine[2];
    uint16_t own = (uint16_t)in->player[0];     /* this console's pad, whichever side it plays */
    uint64_t t0 = us();
    int waited = 0;
    unsigned came = ng_head;        /* the other side's messages before the wait */
    uint64_t came_at = 0, wait_from = 0, waited_us = 0;
#ifdef MVC2_PC_GUEST
    if (ng == NULL) {
        ng_replay_frame(in);
        return;
    }
#endif
    if (ng_over || net_session_ending()) {
        naomi_run_frame();      /* the program starts again before the next */
        return;
    }
    /* ahead by most of the delay, a frame left out now and then (net_step's rule) */
    if (ng_started) {
        float ahead = gekko_frames_ahead(ng);
        float from = ng_window_now > 0 ? 0.5f : ng_delay_now > 1 ? (float)ng_delay_now - 0.5f : 0.75f;
        ahead = ahead > 4 ? 4 : ahead < -4 ? -4 : ahead;
        ng_debt = ahead >= from ? ng_debt + (ng_window_now > 0 ? 0.03 : 0.01) * ahead : 0;
        if (ng_window_now > 0 && rb_late >= 3) {
            ng_debt = 1;        /* past the guesses and waiting at every frame: a whole one let go at once */
        }
        if (ng_debt >= 1) {
            ng_debt -= 1;
            rb_late = 0;
            ng_hold();
            return;
        }
    }
    ng_rb_turn();
    mine[0] = (unsigned char)own, mine[1] = (unsigned char)(own >> 8);
    lb_pad[lb_pad_w % 64] = own;    /* the loopback test's other side plays this, a few frames later */
    lb_pad_w++;
    for (;;) {
        GekkoGameEvent** ev;
        int n, i, ran = 0, left = 0;
        uint64_t t = us();
        gekko_add_local_input(ng, ng_local, mine);    /* the first for a frame counts, the rest are dropped */
        ev = gekko_update_session(ng, &n);
        ng_events_seen = 0;
        for (i = 0; i < n; i++) {
            GekkoGameEvent* e = ev[i];
            if (left) {
                /* the rest of a turn given up: its frames are asked for again after the load */
                if (e->type == GekkoSaveEvent) {
                    *e->data.save.state_len = 0;
                    *e->data.save.checksum = 0;
                }
            } else if (e->type == GekkoAdvanceEvent) {
                if (!ng_run(e, in)) {
                    left = 1;
                } else if (!e->data.adv.rolling_back) {
                    ran = 1;
                }
            } else if (e->type == GekkoSaveEvent) {
                *e->data.save.state_len = 0;
                *e->data.save.checksum = ng_sum;
            } else if (e->type == GekkoLoadEvent) {
                if (!ng_rb || !ng_take_back(e->data.load.frame)) {
                    host_log("netplay: frame %d can't be gone back to", e->data.load.frame);
                    ng_end("the session went wrong");
                    left = 1;
                }
            }
        }
        if (ran) {
            waited_us = wait_from != 0 ? t - wait_from : 0;
            t = us() - t;
            ng_st.work_us += t;
            ng_st.work_most = t > ng_st.work_most ? t : ng_st.work_most;
        }
        ng_events();
        if (ran || ng_over) {
            break;
        }
        if (left) {
            continue;       /* taken back at once */
        }
        /* waiting: for the other side's controls, or for the session to be in step */
        t = us();
        if (ng_started ? t - ng_shown_at > NG_SILENT_US : t - ng_since > NG_START_US) {
            host_log("netplay: %s", ng_started ? "no frame for 8 s" : "not in step after 30 s");
            ng_end("the other console stopped answering");
            break;
        }
        waited = 1;
        wait_from = wait_from != 0 ? wait_from : t;
        sceKernelDelayThread(300);
        if (came_at == 0 && ng_head != came) {
            came_at = us();
        }
        gekko_network_poll(ng);
        ng_events();
        if (ng_over) {
            break;
        }
    }
    if (ng_over && !waited) {
        return;
    }
    rb_late = waited && waited_us > 3000 ? rb_late + 1 : 0;
    if (waited && ng_started) {
        uint64_t w = waited_us;
        if (w > 1000) {
            ng_st.waits++;
            ng_st.wait_us += w;
            ng_st.wait_most = w > ng_st.wait_most ? w : ng_st.wait_most;
        }
        if (w > 100000 && ng_holds_told < 40) {
            /* none came at all: the link itself stood still; some did: the controls' own were lost */
            ng_holds_told++;
            host_log("netplay: frame %d held %.0f ms: %u messages came meanwhile, the first after %.0f ms",
                     ng_last_frame, w / 1000.0, ng_head - came, came_at ? (came_at - t0) / 1000.0 : 0.0);
        }
    }
    if (ng_st.frames != 0 && ng_st.frames % 600 == 0 && ng_shown_at >= t0) {
        ng_report("the last 10 s");
        {
            unsigned f = ng_st.frames, d = ng_st.desyncs;
            memset(&ng_st, 0, sizeof ng_st);
            ng_st.frames = ng_st.base = f, ng_st.desyncs = d;
        }
    }
}

/* ---- the debug menu's NET LOOPBACK TEST: a session on this console alone ----

   The session as two consoles play it (the program started again, GekkoNet's turns, the delay, the holds, the
   checks, the HUD), the other side made up on a thread of its own (core 2): a second GekkoNet session, the guest,
   that runs no game, its turns at 60 Hz. It plays player 2 as player 1 played 8 frames before, so that both choose
   their fighters and the fight goes on. Between the two, a made-up network: each message held for half the ping
   and up to a fifth of it more (out of order, as UDP may), 2% of them lost. Its health checks give the sums the game
   made for the same frames: a frame's sum not made yet, the other side waits for it (it reads and sends meanwhile).
   CUT THE LINK drops every message from then on: the session ends as when the other console is gone. */

#include <psp2/kernel/threadmgr.h>

#define LB_POOL 256
#define LB_BYTES 512            /* a message's bytes at most through the made-up network (more is dropped, counted) */
#define LB_LAG 8

typedef struct {
    int used, to_ghost, len;
    uint64_t due;
    uint8_t data[LB_BYTES];
} LB_PKT;

static LB_PKT* lb_pool;
static SceUID lb_mutex = -1, lb_thread = -1;
static volatile int lb_stop, lb_cut;
static int lb_ping;
static GekkoSession* lb_gs;
static GekkoNetResult* lb_got[LB_POOL];
static uint32_t lb_rand = 0x2545F491u;
static unsigned lb_frames, lb_sent, lb_lost, lb_big, lb_full, lb_sum_waits;
static unsigned* lb_pending_sum;    /* a health check's sum to fill, for frame lb_pending_frame */
static int lb_pending_frame, lb_delay;
static char lb_text[40];
static char lb_host[] = "host";

static uint32_t lb_next_rand(void) {
    lb_rand ^= lb_rand << 13, lb_rand ^= lb_rand >> 17, lb_rand ^= lb_rand << 5;
    return lb_rand;
}

/* a message into the made-up network, either way (any thread) */
static void lb_push(int to_ghost, const void* data, int n) {
    int i;
    if (lb_pool == NULL) {
        return;
    }
    sceKernelLockMutex(lb_mutex, 1, NULL);
    lb_sent++;
    if (lb_cut || lb_next_rand() % 100 < 2) {
        lb_lost++;
    } else if (n > LB_BYTES) {
        lb_big++;
    } else {
        for (i = 0; i < LB_POOL && lb_pool[i].used; i++) {
        }
        if (i == LB_POOL) {
            lb_full++;
        } else {
            uint64_t half = (uint64_t)lb_ping * 500u, jitter = (uint64_t)lb_ping * 200u;
            lb_pool[i].used = 1, lb_pool[i].to_ghost = to_ghost, lb_pool[i].len = n;
            lb_pool[i].due = us() + half + (jitter ? lb_next_rand() % jitter : 0);
            memcpy(lb_pool[i].data, data, (size_t)n);
        }
    }
    sceKernelUnlockMutex(lb_mutex, 1);
}

static void lb_send(GekkoNetAddress* to, const char* data, int n) {
    (void)to;
    lb_push(0, data, n);
}

/* the other side's GekkoNet receives the messages due for it */
static GekkoNetResult** lb_receive(int* length) {
    uint64_t now = us();
    int i, k = 0;
    sceKernelLockMutex(lb_mutex, 1, NULL);
    for (i = 0; i < LB_POOL && k < LB_POOL; i++) {
        LB_PKT* q = &lb_pool[i];
        GekkoNetResult* r;
        void *d, *a;
        if (!q->used || !q->to_ghost || q->due > now) {
            continue;
        }
        r = malloc(sizeof *r), d = malloc((size_t)q->len), a = malloc(sizeof lb_host - 1);
        if (r == NULL || d == NULL || a == NULL) {
            free(r), free(d), free(a);
            break;
        }
        memcpy(d, q->data, (size_t)q->len);
        memcpy(a, lb_host, sizeof lb_host - 1);
        r->addr.data = a, r->addr.size = sizeof lb_host - 1;
        r->data = d, r->data_len = (unsigned)q->len;
        lb_got[k++] = r;
        q->used = 0;
    }
    sceKernelUnlockMutex(lb_mutex, 1);
    *length = k;
    return lb_got;
}

static GekkoNetAdapter lb_adapter = { lb_send, lb_receive, ng_free };

/* the game's sum for frame f, if it ran it yet. GekkoNet's first save is frame -1, before any frame runs (the
   state the session starts from): the game's side gave it the sum as it was then, 0 */
static int lb_sum_of(int frame, unsigned* sum) {
    unsigned f = (unsigned)frame;
    if (frame < 0) {
        *sum = 0;
        return 1;
    }
    if (lb_sum_frame[f % 256] != f || ng_last_frame < frame) {
        return 0;
    }
    __sync_synchronize();
    *sum = lb_sum[f % 256];
    return 1;
}

/* a turn of the other side */
static void lb_turn(void) {
    unsigned char in[2];
    uint16_t pad = lb_pad[(lb_pad_w - LB_LAG) % 64];
    GekkoGameEvent** ev;
    int n, i;
    in[0] = (unsigned char)pad, in[1] = (unsigned char)(pad >> 8);
    if (lb_delay != ng_delay_now) {
        lb_delay = ng_delay_now;        /* the other console's fight begins and ends with this one's */
        gekko_set_local_delay(lb_gs, 1, (unsigned char)lb_delay);
    }
    gekko_add_local_input(lb_gs, 1, in);
    if (lb_pending_sum != NULL) {
        unsigned sum;
        if (!lb_sum_of(lb_pending_frame, &sum)) {
            lb_sum_waits++;
            gekko_network_poll(lb_gs);  /* read and sent, not advanced: the check would go out without its sum */
            return;
        }
        *lb_pending_sum = sum;
        lb_pending_sum = NULL;
    }
    ev = gekko_update_session(lb_gs, &n);
    for (i = 0; i < n; i++) {
        GekkoGameEvent* e = ev[i];
        if (e->type == GekkoAdvanceEvent) {
            lb_frames++;
        } else if (e->type == GekkoSaveEvent) {
            int f = e->data.save.frame;
            *e->data.save.state_len = 0;
            if (ng_rb) {
                *e->data.save.checksum = 0;
            } else if (!lb_sum_of(f, e->data.save.checksum)) {
                *e->data.save.checksum = 0;
                lb_pending_sum = e->data.save.checksum, lb_pending_frame = f;
            }
        }
    }
}

static int lb_main(SceSize args, void* argp) {
    uint64_t next = us();
    (void)args, (void)argp;
    while (!lb_stop) {
        uint64_t now = us();
        int i;
        /* the messages due for the game's side */
        sceKernelLockMutex(lb_mutex, 1, NULL);
        for (i = 0; i < LB_POOL; i++) {
            LB_PKT* q = &lb_pool[i];
            if (q->used && !q->to_ghost && q->due <= now) {
                ng_enqueue(q->data, q->len);
                q->used = 0;
            }
        }
        sceKernelUnlockMutex(lb_mutex, 1);
        if (now >= next) {
            next += 16683;
            if (now > next + 100000) {
                next = now + 16683;     /* fallen far behind: no turns run back to back to catch up */
            }
            lb_turn();
        }
        sceKernelDelayThread(1000);
    }
    return sceKernelExitDeleteThread(0);
}

static void lb_begin(int delay) {
    GekkoConfig c;
    GekkoNetAddress a;
    lb_pool = calloc(LB_POOL, sizeof *lb_pool);
    lb_mutex = sceKernelCreateMutex("netloop", 0, 0, NULL);
    if (lb_pool == NULL || lb_mutex < 0 || !gekko_create(&lb_gs, GekkoGameSession)) {
        host_log("netplay: the loopback test couldn't start");
        lb_end();
        ng_end("the loopback test couldn't start");
        return;
    }
    memset(&c, 0, sizeof c);
    c.num_players = 2;
    c.input_size = 2;
    c.state_size = 16;
    c.max_input_prediction_window = (unsigned char)ng_window;
    c.limited_saving = !ng_rb;
    c.desync_detection = !ng_rb;    /* with the rollback this side saves frames the game has no last word on yet */
    gekko_start(lb_gs, &c);
    gekko_net_adapter_set(lb_gs, &lb_adapter);
    a.data = lb_host, a.size = sizeof lb_host - 1;
    gekko_add_actor(lb_gs, GekkoRemotePlayer, &a);
    gekko_add_actor(lb_gs, GekkoLocalPlayer, NULL);
    gekko_set_local_delay(lb_gs, 1, (unsigned char)delay);
    gekko_set_disconnect_timeout(lb_gs, 5000);
    lb_frames = lb_sent = lb_lost = lb_big = lb_full = lb_sum_waits = 0;
    lb_pending_sum = NULL;
    lb_delay = delay;
    lb_stop = 0, lb_cut = 0;
    lb_on = 1;
    lb_thread = sceKernelCreateThread("netloop", lb_main, 165, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (lb_thread < 0 || sceKernelStartThread(lb_thread, 0, NULL) < 0) {
        host_log("netplay: the loopback test's thread couldn't start");
        lb_end();
        ng_end("the loopback test couldn't start");
        return;
    }
    snprintf(lb_text, sizeof lb_text, "%d MS  X: CUT THE LINK", lb_ping);
    host_log("netplay: the loopback test: a ping of %d ms (up to %d ms more), 2%% of the messages lost, player 2 as "
             "player 1 %d frames later", lb_ping, lb_ping / 5, LB_LAG);
}

static void lb_end(void) {
    if (lb_thread >= 0) {
        lb_stop = 1;
        sceKernelWaitThreadEnd(lb_thread, NULL, NULL);
        lb_thread = -1;
    }
    if (lb_on) {
        host_log("netplay: the loopback test over: the other side ran %u frames; %u messages, %u lost, %u too big, %u "
                 "with no room; %u turns waited for a sum", lb_frames, lb_sent, lb_lost, lb_big, lb_full,
                 lb_sum_waits);
    }
    lb_on = 0, lb_want = 0;
    if (lb_gs != NULL) {
        gekko_destroy(&lb_gs);
    }
    if (lb_mutex >= 0) {
        sceKernelDeleteMutex(lb_mutex);
        lb_mutex = -1;
    }
    free(lb_pool);
    lb_pool = NULL;
    snprintf(lb_text, sizeof lb_text, "OVER: SEE MVC2.LOG");
}

/* the debug menu's: the test started with this ping (0 when a session is on already) */
void net_session_loopback(int delay);

int vita_net_loopback_start(int ping_ms) {
    int delay;
    if (vita_net_active() || lb_want) {
        return 0;
    }
    lb_ping = ping_ms;
    lb_want = 1;
    /* the delay as the rooms pick it from the slow round trips (net_room.c): the made-up network's both ways late by
       most of their fifth */
    delay = net_room_delay_for(ping_ms + 2 * (ping_ms / 5));
    snprintf(lb_text, sizeof lb_text, "%d MS  STARTING", ping_ms);
    net_session_loopback(delay);
    return 1;
}

void vita_net_loopback_cut(void) {
    if (lb_on && !lb_cut) {
        lb_cut = 1;
        snprintf(lb_text, sizeof lb_text, "%d MS  LINK CUT", lb_ping);
        host_log("netplay: the loopback test's link cut");
    }
}

int vita_net_loopback_on(void) {
    return lb_on || lb_want;
}

const char* vita_net_loopback_status(void) {
    return lb_text;
}
