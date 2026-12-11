/*
 * net_gekko.c  GekkoNet on the PS Vita (ports/GEKKONET.md). For now its phase 2: the debug menu's ROLLBACK STRESS N,
 * GekkoNet's stress session on this console alone.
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

void naomi_run_frame(void);
int vita_net_active(void);
int host_hud_drawn(void);       /* nl_obj.c: the fight's gauges drawn in this frame */
int vita_state_live(int on);
int vita_state_live_save(uint32_t frame);
int vita_state_live_load(uint32_t frame);
void vita_state_live_release(void);
void vita_state_live_resim(int on);
void vita_state_live_sample(int pending);
int vita_state_live_growing(void);
int vita_state_live_sums(uint32_t frame, uint32_t* sum, int max);
void vita_state_live_sum_name(int i, char* out, size_t n);

enum { ST_OFF, ST_ASKED, ST_WARMING, ST_RUNNING };

#define WARM_FRAMES 120
#define HUD_GRACE 180           /* frames without the gauges before the test ends */
#define REPORT_FRAMES 600
#define INPUT_SIZE 6            /* a player's: its JVS bits, the coin, the test button */
#define PIECES 96               /* vita_state_live_sums's: 8 parts, 16 statics, 64 runs, and room */
#define HISTORY 16              /* frames whose first save's pieces are kept (more than N + 1) */
#define DESYNCS_TOLD 4          /* desyncs whose pieces are named in the log */

static volatile int asked_back, asked_stop;
static int state = ST_OFF, back;
static GekkoSession* gs;
static unsigned warm_left, hud_gone, restarts;
static char status[40];

static struct {
    int frame, n;
    uint32_t sum[PIECES];
} hist[HISTORY];

/* this report's counts, and the whole test's */
typedef struct {
    unsigned shown, resims, saves, loads, desyncs, mine;
    uint64_t save_us, save_most, hash_us, hash_most, load_us, load_most, resim_us, resim_most, update_us, update_most;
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
#define MOST(f) a->f = b->f > a->f ? b->f : a->f
    MOST(save_most), MOST(hash_most), MOST(load_most), MOST(resim_most), MOST(update_most);
#undef MOST
}

static double avg_ms(uint64_t total, unsigned n) {
    return n ? total / 1000.0 / n : 0.0;
}

static void report(const STATS* s, const char* what) {
    host_log("stress: %s, %d back: %u frames shown, %u run again, %u saves, %u loads; %u desyncs by GekkoNet, %u by "
             "the pieces; %u sessions made again (the RAM's set grew)",
             what, back, s->shown, s->resims, s->saves, s->loads, s->desyncs, s->mine, restarts);
    host_log("stress: %s: a save %.2f ms (the most %.2f) and its sums %.2f ms (%.2f), a load %.2f ms (%.2f), a frame run "
             "again %.2f ms (%.2f); each frame's whole work %.2f ms (the most %.2f)",
             what, avg_ms(s->save_us, s->saves), s->save_most / 1000.0, avg_ms(s->hash_us, s->saves),
             s->hash_most / 1000.0, avg_ms(s->load_us, s->loads), s->load_most / 1000.0, avg_ms(s->resim_us, s->resims),
             s->resim_most / 1000.0, avg_ms(s->update_us, s->shown), s->update_most / 1000.0);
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
    if (!gekko_create(&gs, GekkoStressSession)) {
        return 0;
    }
    gekko_start(gs, &c);
    gekko_add_actor(gs, GekkoLocalPlayer, NULL);
    gekko_add_actor(gs, GekkoLocalPlayer, NULL);
    for (i = 0; i < HISTORY; i++) {
        hist[i].frame = -1;
    }
    return 1;
}

static void stop(const char* why) {
    if (state == ST_RUNNING || state == ST_WARMING) {
        stats_add(&all_st, &now_st);
        if (state == ST_RUNNING) {
            report(&all_st, "the whole test");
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

static void stress_frame(HOST_INPUT* in) {
    unsigned char a[INPUT_SIZE], b[INPUT_SIZE];
    GekkoGameEvent** ev;
    GekkoSessionEvent** se;
    uint64_t t_update = us();
    int n, i, shown = 0;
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
            in->coin = in->test = 0;
            unpack(e->data.adv.inputs, &in->player[0], &in->coin, &in->test);
            unpack(e->data.adv.inputs + INPUT_SIZE, &in->player[1], &in->coin, &in->test);
            vita_state_live_resim(again);
            naomi_run_frame();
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
            t1 = us();
            *e->data.save.checksum = sums_check(f);
            timed(&now_st.hash_us, &now_st.hash_most, t1);
            memcpy(e->data.save.state, &token, sizeof token);
            *e->data.save.state_len = sizeof token;
            now_st.saves++;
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
        if (now_st.shown % REPORT_FRAMES == 0) {
            report(&now_st, "the last 10 s");
            stats_add(&all_st, &now_st);
            memset(&now_st, 0, sizeof now_st);
        }
    }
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
        restarts = 0;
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
    /* ST_RUNNING */
    if (vita_state_live_growing()) {
        session_end();
        vita_state_live_release();
        restarts++;
        naomi_run_frame();      /* a plain frame: the next save has the game thread's registers of its end */
        if (!session_make()) {
            stop("no GekkoNet session");
        }
        return;
    }
    stress_frame(in);
    if (state == ST_RUNNING) {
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
