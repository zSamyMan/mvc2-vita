/*
 * net_room.c  The rooms (net_room.h, ports/MULTIPLAYER.md). Over a link's datagrams (net_link.h: AdHoc, or UDP on the
 * Wi-Fi network, found by broadcast either way):
 *
 *   BEACON  the host's room, broadcast 4 times a second while it waits: its name, PRESET, ASPECT_RATIO and build
 *   JOIN    a guest asks a host, 4 times a second until answered (3 s at most)
 *   ACCEPT / REFUSE (with the reason)   the host's answer; a room takes one guest
 *   PING / PONG   10 a second each way once paired, for the round trip; 5 s without a packet, the other is gone
 *   LEAVE   either leaves (the room closed, the guest gone)
 *
 * START VERSUS (the host's): SESSION with the host's settings, its memory card in 1 KB pieces (CARD, each acked),
 * the guest's READY once it has it whole, the host's GO (again until GO_ACK); then both start the session
 * (net_session.c), whose GekkoNet messages (P_GEKKO, net_gekko.c) come through here.
 *
 * A room is refused unless both have the same PRESET, ASPECT_RATIO, build, mods (dc_mods.c's fingerprint: the files'
 * names, sizes and contents, the stages added) and REMATCH (the guest sees why in the list, the host checks again). The thread answers as packets come, so a round trip never waits for the game's frame; the
 * receive never blocks (a blocking PDP receive with a timeout hung the thread), 1 ms of sleep when nothing came.
 */

#include <pthread.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <psp2/apputil.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/rng.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/system_param.h>

#include "naomi_host.h"
#include "net_link.h"
#include "net_proto.h"
#include "net_room.h"
#include "mods_hooks.h"
#include "net_session.h"
#include "vita_file.h"
#ifdef MVC2_PC_GUEST
#include "pc_guest.h"
#endif

#define MAGIC NET_MAGIC
#define VERSION NET_VERSION
extern const char net_build_stamp[];    /* net_build.c: compiled again at every build */
#define BUILD net_build_stamp

enum { C_NONE, C_HOST, C_JOIN, C_LEAVE, C_START };

typedef NET_HEAD HEAD;

typedef struct {
    HEAD h;
    char preset[16], aspect[16], build[24], name[32];
    uint32_t mods;          /* the mods' fingerprint (dc_mods.c; 0: none, MODS OFF or the folder empty) */
    uint16_t mods_files;
    uint8_t rematch, pad;   /* VITA CONFIG.'s REMATCH */
} HELLO;   /* P_BEACON and P_JOIN */

typedef struct {
    HEAD h;
    char reason[48];
} REFUSAL;

typedef struct {
    HEAD h;
    uint64_t sent;          /* the pinger's clock, in microseconds, echoed back */
} PING;

/* the rooms heard, by their hosts' addresses */
typedef struct {
    NET_ADDR mac;
    uint64_t heard;
    NR_ROOM room;
} HEARD;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static NR_VIEW view;                    /* under lock */
static HEARD heard[NR_ROOMS];           /* under lock */
static volatile int cmd, cmd_arg, stop_req;
static SceUID thread = -1;
static uint32_t seq;
/* the session's packets to the other console, from any thread */
static NET_ADDR session_peer;
static volatile int session_peer_set;

static uint64_t now_us(void) {
    return sceKernelGetProcessTimeWide();
}

static void head(HEAD* h, int type) {
    h->magic = MAGIC, h->version = VERSION, h->type = (uint8_t)type, h->pad = 0, h->seq = ++seq;
}

static void hello(HELLO* p, int type) {
    const char* v;
    memset(p, 0, sizeof *p);
    head(&p->h, type);
    v = getenv("PRESET");
    snprintf(p->preset, sizeof p->preset, "%s", v != NULL ? v : "BALANCED");
    v = getenv("ASPECT_RATIO");
    /* FILL 4:3 is ORIGINAL's game (only its picture wider): the same to a room */
    snprintf(p->aspect, sizeof p->aspect, "%s", v == NULL ? "WIDE" : strcasecmp(v, "FILL") == 0 ? "ORIGINAL" : v);
    snprintf(p->build, sizeof p->build, "%s", BUILD);
    snprintf(p->name, sizeof p->name, "%s", view.self);
    {
        int files = 0;
        p->mods = dc_mods_fingerprint(&files);
        p->mods_files = (uint16_t)files;
        p->rematch = (uint8_t)(host_rematch_on() != 0);
    }
}

/* why the other console's HELLO can't play with this one ("" when it can): criterion 1, and the same build */
static void mismatch(const HELLO* other, char* why, int n) {
    HELLO me;
    hello(&me, P_BEACON);
    why[0] = 0;
    if (strncmp(me.build, other->build, sizeof me.build) != 0) {
        snprintf(why, n, "Another version of the game");
#ifdef MVC2_PC_GUEST
    } else if (setenv("PRESET", other->preset, 1) != 0) {   /* only the console's clocks: the host's taken */
#else
    } else if (strncmp(me.preset, other->preset, sizeof me.preset) != 0) {
#endif
        snprintf(why, n, "PRESET: %.15s there, %s here", other->preset, me.preset);
    } else if (strncmp(me.aspect, other->aspect, sizeof me.aspect) != 0) {
        snprintf(why, n, "ASPECT RATIO: %.15s there, %s here", other->aspect, me.aspect);
    } else if (me.mods_files != other->mods_files) {
        snprintf(why, n, "MODS: %u files there, %u here", other->mods_files, me.mods_files);
    } else if (me.mods != other->mods) {
        snprintf(why, n, "MODS: the files differ");
    } else if (me.rematch != other->rematch) {
        snprintf(why, n, "REMATCH: %s there, %s here", other->rematch ? "ON" : "OFF", me.rematch ? "ON" : "OFF");
    }
}

static int valid(const void* buf, int len, int size) {
    const HEAD* h = buf;
    return len >= size && h->magic == MAGIC && h->version == VERSION;
}

static const NET_LINK* link = &net_link_adhoc;     /* the transport, as net_room_open was given */

static int same(const NET_ADDR* a, const NET_ADDR* b) {
    return net_addr_same(a, b);
}

static void log_mac(const char* what, const NET_ADDR* a) {
    char s[32];
    link->format(a, s, sizeof s);
    host_log("net: %s %s", what, s);
}

static void set_state(int state, const char* note) {
    pthread_mutex_lock(&lock);
    view.state = state;
    if (note != NULL) {
        static unsigned notes;      /* never reset: the view's cleared on a link's opening, the menu's seen one kept */
        snprintf(view.note, sizeof view.note, "%s", note);
        view.note_no = note[0] != 0 ? ++notes : view.note_no;
    }
    if (state != NR_PAIRED && state != NR_SYNC && state != NR_GO) {
        view.peer[0] = 0;
        view.ping_ms = -1, view.ping_worst_ms = -1;
    }
    pthread_mutex_unlock(&lock);
    host_log("net: state %d%s%s", state, note != NULL && note[0] != 0 ? ": " : "", note != NULL ? note : "");
}

/* the rooms heard in the last 2 seconds, into the view */
static void rooms_update(uint64_t t) {
    int i, n = 0;
    pthread_mutex_lock(&lock);
    for (i = 0; i < NR_ROOMS; i++) {
        if (heard[i].heard != 0 && t - heard[i].heard > 2000000) {
            heard[i].heard = 0;
        }
        if (heard[i].heard != 0) {
            view.room[n++] = heard[i].room;
        }
    }
    view.rooms = n;
    pthread_mutex_unlock(&lock);
}

/* the view's room i's host (the view's order is heard's, with the empty ones left out) */
static int room_mac(int i, NET_ADDR* mac, char* name, int n) {
    int k, at = 0, found = 0;
    pthread_mutex_lock(&lock);
    for (k = 0; k < NR_ROOMS && !found; k++) {
        if (heard[k].heard != 0 && at++ == i) {
            *mac = heard[k].mac;
            snprintf(name, n, "%s", heard[k].room.name);
            found = heard[k].room.why[0] == 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

#ifdef MVC2_PC_GUEST
void rd_vgl_display_apply(void);    /* rd_vgl.c: the display's settings read again at the next frame */
/* the PC guest (VITA/pc-guest) takes a room's settings as its own: a room it would join (pc_rooms.txt's, or any)
   of the same build. ASPECT_RATIO and REMATCH at once, MODS (read as the game starts) by a restart: written to
   ux0:data/mvc_2/pc_room_env.txt, which convidado.sh puts after convidado.env in env.txt, and pc_restart.txt asking
   convidado.sh to start the game again. Different mods files with MODS on both sides can't be taken: said once */
static void guest_adopt(const HELLO* p) {
    static char said[32];
    static int restarting;      /* the restart asked once: the rooms' beacons come 4 times a second till it */
    HELLO me;
    char text[160];
    int changed = 0, restart = 0;
    if (restarting || strncmp(p->build, BUILD, sizeof p->build) != 0 ||
        (pc_guest_room_names() != 0 && !pc_guest_room_named(p->name))) {
        return;
    }
    hello(&me, P_BEACON);
    if (strncmp(me.aspect, p->aspect, sizeof me.aspect) != 0) {
        char v[16];
        snprintf(v, sizeof v, "%.15s", p->aspect);
        setenv("ASPECT_RATIO", v, 1);
        rd_vgl_display_apply();
        host_log("guest: ASPECT_RATIO=%s, as the room \"%.31s\" has it", v, p->name);
        changed = 1;
    }
    if (me.rematch != p->rematch) {
        dc_rematch_set(p->rematch);
        setenv("REMATCH", p->rematch ? "ON" : "OFF", 1);
        host_log("guest: REMATCH=%s, as the room \"%.31s\" has it", p->rematch ? "ON" : "OFF", p->name);
        changed = 1;
    }
    if ((me.mods_files != 0) != (p->mods_files != 0)) {
        setenv("MODS", p->mods_files != 0 ? "ON" : "OFF", 1);
        host_log("guest: MODS=%s, as the room \"%.31s\" has it: the game started again with it",
                 p->mods_files != 0 ? "ON" : "OFF", p->name);
        changed = restart = 1;
    } else if (me.mods_files != 0 && (me.mods != p->mods || me.mods_files != p->mods_files) &&
               strncmp(said, p->name, sizeof said) != 0) {
        snprintf(said, sizeof said, "%.31s", p->name);
        host_log("guest: the room \"%.31s\" has other mods files (%u there, %u here): convidado.env's "
                 "GUEST_MODS_FROM is to be the Vita's folder", p->name, p->mods_files, me.mods_files);
    }
    if (changed) {
        const char* m = getenv("MODS");
        int n = snprintf(text, sizeof text, "ASPECT_RATIO=%s\nREMATCH=%s\nPRESET=%s\n", getenv("ASPECT_RATIO"),
                         host_rematch_on() ? "ON" : "OFF", getenv("PRESET") != NULL ? getenv("PRESET") : "BALANCED");
        if (m != NULL && n > 0 && n < (int)sizeof text) {
            n += snprintf(text + n, sizeof text - (size_t)n, "MODS=%s\n", m);
        }
        vita_write_later("ux0:data/mvc_2/pc_room_env.txt", text, strlen(text), 1);
    }
    if (restart) {
        restarting = 1;
        vita_write_later("ux0:data/mvc_2/pc_restart.txt", "MODS\n", 5, 1);
    }
}
#endif

static void heard_room(const NET_ADDR* from, const HELLO* p, int open, uint64_t t) {
    int i, slot = -1;
    pthread_mutex_lock(&lock);
    for (i = 0; i < NR_ROOMS; i++) {
        if (heard[i].heard != 0 && same(&heard[i].mac, from)) {
            slot = i;
            break;
        }
        if (heard[i].heard == 0 && slot < 0) {
            slot = i;
        }
    }
    if (slot >= 0) {
        heard[slot].mac = *from;
        heard[slot].heard = t;
        snprintf(heard[slot].room.name, sizeof heard[slot].room.name, "%.31s", p->name);
#ifdef MVC2_PC_GUEST
        guest_adopt(p);
#endif
        mismatch(p, heard[slot].room.why, sizeof heard[slot].room.why);
        if (heard[slot].room.why[0] == 0 && !open) {
            snprintf(heard[slot].room.why, sizeof heard[slot].room.why, "The room is full");
        }
    }
    pthread_mutex_unlock(&lock);
}

/* ---- a session's start: the host's settings and memory card to the guest ---- */

static struct {
    uint32_t id, clock;
    int unlock, card, delay, rollback, fight_time;
    uint8_t* bytes;                     /* the card, NET_CARD_BYTES */
    uint8_t have[NET_CARD_PIECES];      /* host: acked; guest: had */
    int count;                          /* of them */
    int ready, begun;                   /* host: the guest's READY had; either: the session started */
    uint64_t since, last_send, last_session;
    unsigned next;                      /* host: the next piece looked at */
    uint64_t sent_at[NET_CARD_PIECES];  /* host: when each was last sent (not again before its ack could come) */
    uint64_t progress_at;               /* either: the last piece had (the session given up after 15 s without one) */
} sync;

static const char* card_path(int own) {
    return host_save_path(own ? "vmu_save_A1.bin" : "net_vmu_A1.bin");
}

static void sync_free(void) {
    free(sync.bytes);
    memset(&sync, 0, sizeof sync);
}

static void sync_progress(void) {
    pthread_mutex_lock(&lock);
    view.progress = sync.card ? sync.count * 100 / NET_CARD_PIECES : 100;
    pthread_mutex_unlock(&lock);
}

/* the host: its card read (none: a blank one for both) */
static int sync_start_host(uint64_t t) {
    FILE* f;
    sync_free();
    sync.bytes = malloc(NET_CARD_BYTES);
    if (sync.bytes == NULL) {
        return 0;
    }
    sceKernelGetRandomNumber(&sync.id, sizeof sync.id);    /* not guessable: a packet of the session needs it */
    (void)t;
    sync.id = sync.id != 0 ? sync.id : 1;
    sync.clock = (uint32_t)time(NULL);
    sync.unlock = host_unlock;
    sync.rollback = vita_net_rollback_wanted();
    sync.fight_time = vita_net_fight_time_wanted() + 1;
#ifdef MVC2_PC_GUEST
    sync.rollback = pc_guest_net_rollback();
#endif
    /* the frames between a control's reading and its frame, from the slow round trips (net_room_delay_for): 2 on
       AdHoc and a quiet network, more over the internet */
    {
        int rtt = view.ping_worst_ms >= 0 ? view.ping_worst_ms : view.ping_ms >= 0 ? view.ping_ms : 20;
#ifdef MVC2_PC_GUEST
        rtt += (int)(pc_guest_net_rtt());       /* a test's made-up distance */
#endif
        sync.delay = net_room_delay_for(rtt);
        /* with the rollback this is the delay outside the fights; in one, net_gekko.c's, from this and the DELAY box */
    }
    vita_write_flush();     /* the game's last save on the card first (dc_vmu.c's, on the card writer's thread) */
    f = vita_fopen_read(card_path(1));     /* one request for the 128 KB (newlib's fread: 1 KB a request) */
    sync.card = f != NULL && fread(sync.bytes, NET_CARD_BYTES, 1, f) == 1;
    if (f != NULL) {
        fclose(f);
    }
    sync.since = sync.progress_at = t;
    memset(sync.sent_at, 0, sizeof sync.sent_at);
    if (sync.card) {
        /* the card's empty pieces (most of it) go as their header alone: a fraction of the bytes over the relay */
        unsigned k, zero = 0;
        for (k = 0; k < NET_CARD_PIECES; k++) {
            const uint8_t* q = sync.bytes + k * NET_CARD_PIECE;
            unsigned b;
            for (b = 0; b < NET_CARD_PIECE && q[b] == 0; b++) {
            }
            zero += b == NET_CARD_PIECE;
        }
        host_log("net: the card: %u of its %u pieces empty", zero, NET_CARD_PIECES);
    }
    host_log("net: the session %08X: the host's card %s, unlock %d, controls %d frames ahead (round trip %d ms, the slow "
             "ones %d), %s", (unsigned)sync.id, sync.card ? "sent" : "none", sync.unlock, sync.delay, view.ping_ms,
             view.ping_worst_ms,
             (sync.rollback & 1) ? "rollback" : "delay");
    return 1;
}

/* the guest: the card whole, into its own file for the session (the guest's own card never touched) */
static int sync_card_write(void) {
    FILE* f;
    vita_write_flush();     /* no write of the last session's copy still to come */
    if (!sync.card) {
        remove(card_path(0));
        return 1;
    }
    f = fopen(card_path(0), "wb");
    if (f == NULL || fwrite(sync.bytes, NET_CARD_BYTES, 1, f) != 1) {
        if (f != NULL) {
            fclose(f);
        }
        host_log("net: the session's card could not be written");
        return 0;
    }
    fclose(f);
    return 1;
}

static void step_send(const NET_ADDR* to, int type) {
    NET_STEP p;
    head(&p.h, type);
    p.session = sync.id;
    link->send(to, &p, sizeof p);
}

/* the frames of delay for a slow round trip of worst_ms: a control must be there by its frame, so the way there (half
   the trip) and the 3DS's 12 ms of room (Wi-Fi's lulls, a frame's poll), rounded up to frames */
int net_room_delay_for(int worst_ms) {
    int ms = worst_ms < 0 ? 20 : worst_ms > 10000 ? 10000 : worst_ms;    /* a made-up pong must not overflow it */
    int d = (ms * 1000 / 2 + 12000 + 16682) / 16683;
    return d < NET_DELAY_MIN ? NET_DELAY_MIN : d > NET_DELAY_MAX ? NET_DELAY_MAX : d;
}

/* this console's name in the rooms: the system's user name (read through AppUtil, on the room's thread) */
static void self_name(void) {
    char name[sizeof view.self];
    SceAppUtilInitParam ai;
    SceAppUtilBootParam ab;
    memset(&ai, 0, sizeof ai);
    memset(&ab, 0, sizeof ab);
    sceAppUtilInit(&ai, &ab);   /* busy when it already is */
#ifdef MVC2_PC_GUEST
    snprintf(name, sizeof name, "PC (CPU)");
    if (0)
#endif
    if (sceAppUtilSystemParamGetString(SCE_SYSTEM_PARAM_ID_USERNAME, (SceChar8*)name, sizeof name) < 0) {
        snprintf(name, sizeof name, "PS Vita");
    }
    name[sizeof name - 1] = 0;
    pthread_mutex_lock(&lock);
    memcpy(view.self, name, sizeof name);
    pthread_mutex_unlock(&lock);
}

static int net_main(SceSize args, void* argp) {
    static uint8_t buf[1536];
    NET_ADDR peer, from;
    char why[48], peer_name[32] = "";
    const char* fail = "Not connected.";
    uint64_t t, last_send = 0, last_peer = 0, asked_at = 0, window = 0, rtt_sum = 0, last_rooms = 0;
    uint64_t rtt_top[2] = { 0, 0 }, slow[3] = { 0, 0, 0 };   /* this second's two slowest; the last 3 s's */
    unsigned rtt_n = 0;
    int state = NR_DIALOG, len;
    (void)args, (void)argp;
    memset(&peer, 0, sizeof peer);
    set_state(NR_DIALOG, "");
    /* the link's opening (the system's modules, names looked up, the keys, the lobby's broker waited for) low and on
       core 2, away from the game's thread on core 0: the rooms' menu keeps its frames and the music its sound (once
       some 3.6 s of them lost while "Connecting..."); then up, so a ping is answered as it comes */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 175);
    self_name();
    if (!link->open(&fail)) {
        set_state(NR_FAILED, fail);
        while (!stop_req) {
            sceKernelDelayThread(10000);
        }
        link->close();
        return 0;
    }
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 96);
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_0);
    state = NR_IDLE;
    set_state(NR_IDLE, "");
    while (!stop_req) {
        int c = cmd;
        t = now_us();
        /* the menu's asks */
        if (c != C_NONE) {
            cmd = C_NONE;
            if (c == C_LEAVE && state != NR_IDLE) {
                HEAD h;
                head(&h, P_LEAVE);
                if (state == NR_PAIRED || state == NR_JOINING || state == NR_SYNC) {
                    link->send(&peer, &h, sizeof h);
                }
                state = NR_IDLE;
                sync_free();
                set_state(NR_IDLE, "");
            } else if (c == C_HOST && state == NR_IDLE) {
                state = NR_HOSTING;
                last_send = 0;
                set_state(NR_HOSTING, "");
            } else if (c == C_START && state == NR_PAIRED && view.host) {
                if (sync_start_host(t)) {
                    state = NR_SYNC;
                    set_state(NR_SYNC, "");
                    sync_progress();
                }
            } else if (c == C_JOIN && state == NR_IDLE) {
                if (room_mac(cmd_arg, &peer, peer_name, sizeof peer_name)) {
                    state = NR_JOINING;
                    asked_at = t, last_send = 0;
                    set_state(NR_JOINING, "");
                    log_mac("asking the room of", &peer);
                }
            }
        }
        /* the host's room while it waits; the guest's ask, until answered */
        if ((state == NR_HOSTING || state == NR_JOINING) && t - last_send > 250000) {
            HELLO p;
            hello(&p, state == NR_HOSTING ? P_BEACON : P_JOIN);
            link->send(state == NR_HOSTING ? NULL : &peer, &p, sizeof p);
            last_send = t;
        }
        if (state == NR_JOINING && t - asked_at > (link->join_us ? link->join_us : 3000000u)) {
            state = NR_IDLE;
            set_state(NR_IDLE, "The room did not answer.");
        }
        /* the session's start: the host's settings and the pieces not yet acked, 8 at a time every 20 ms (a piece not
           again before its ack could have come: twice the round trip, a quarter of a second at least; the relay's
           round trip is long); its GO once the guest has them; the guest's READY until GO. Given up after 15 s
           without a piece had (or 60 s in all) */
        if (state == NR_SYNC && view.host) {
            if (!sync.ready && t - sync.last_session > 100000) {
                NET_SESSION p;
                memset(&p, 0, sizeof p);
                head(&p.h, P_SESSION);
                p.session = sync.id, p.clock = sync.clock, p.unlock = (uint8_t)sync.unlock, p.card = (uint8_t)sync.card;
                p.delay = (uint8_t)sync.delay;
                p.netcode = (uint8_t)sync.rollback;
                p.fight_time = (uint8_t)sync.fight_time;
                link->send(&peer, &p, sizeof p);
                sync.last_session = t;
            }
            if (!sync.ready && sync.card && t - sync.last_send > 20000) {
                static NET_CARD pc;
                int sent = 0, looked = 0;
                uint64_t again = view.ping_ms > 0 ? (uint64_t)view.ping_ms * 2000u : 250000u;
                again = again < 250000u ? 250000u : again;
                while (sent < 8 && looked < NET_CARD_PIECES) {
                    unsigned k = sync.next++ % NET_CARD_PIECES, b;
                    const uint8_t* q = sync.bytes + k * NET_CARD_PIECE;
                    looked++;
                    if (sync.have[k] || (sync.sent_at[k] != 0 && t - sync.sent_at[k] < again)) {
                        continue;
                    }
                    head(&pc.h, P_CARD);
                    pc.session = sync.id, pc.piece = (uint16_t)k;
                    for (b = 0; b < NET_CARD_PIECE && q[b] == 0; b++) {
                    }
                    pc.pad = b == NET_CARD_PIECE;   /* 1: an empty piece, its data not sent */
                    if (!pc.pad) {
                        memcpy(pc.data, q, NET_CARD_PIECE);
                    }
                    link->send(&peer, &pc, pc.pad ? (int)offsetof(NET_CARD, data) : (int)sizeof pc);
                    sync.sent_at[k] = t;
                    sent++;
                }
                sync.last_send = t;
            }
            if (sync.ready && t - sync.last_send > 50000) {
                step_send(&peer, P_GO);
                sync.last_send = t;
            }
        }
        if (state == NR_SYNC && !view.host && sync.ready && t - sync.last_send > 100000) {
            step_send(&peer, P_READY);
            sync.last_send = t;
        }
        if (state == NR_SYNC && (t - sync.progress_at > 15000000 || t - sync.since > 60000000)) {
            HEAD h;
            head(&h, P_LEAVE);
            link->send(&peer, &h, sizeof h);
            state = NR_IDLE;
            sync_free();
            set_state(NR_IDLE, "The two consoles could not be synchronised.");
        }
        if (state == NR_PAIRED) {
            if (t - last_send > 100000) {
                PING p;
                head(&p.h, P_PING);
                p.sent = t;
                link->send(&peer, &p, sizeof p);
                last_send = t;
            }
            if (t - window > 1000000) {
                if (rtt_n > 0) {
                    uint64_t w;
                    slow[2] = slow[1], slow[1] = slow[0];
                    slow[0] = rtt_n > 1 ? rtt_top[1] : rtt_top[0];
                    w = slow[0] > slow[1] ? slow[0] : slow[1];
                    w = w > slow[2] ? w : slow[2];
                    pthread_mutex_lock(&lock);
                    view.ping_ms = (int)((rtt_sum / rtt_n + 500) / 1000);
                    view.ping_worst_ms = (int)((w + 500) / 1000);
                    pthread_mutex_unlock(&lock);
                }
                rtt_sum = 0, rtt_n = 0, window = t, rtt_top[0] = rtt_top[1] = 0;
            }
            if (t - last_peer > 5000000) {
                char note[64];
                snprintf(note, sizeof note, "The connection with %.20s was lost.", peer_name);
                state = NR_IDLE;
                set_state(NR_IDLE, note);
            }
        }
        if (t - last_rooms > 250000) {
            rooms_update(t);
            last_rooms = t;
        }
        len = link->recv(&from, buf, sizeof buf);
        if (len <= 0) {
            sceKernelDelayThread(1000);
            continue;
        }
        if (!valid(buf, len, sizeof(HEAD)) || same(&from, link->self())) {
            continue;
        }
        switch (((HEAD*)buf)->type) {
        case P_BEACON:
            if (valid(buf, len, sizeof(HELLO))) {
                heard_room(&from, (HELLO*)buf, 1, t);
            }
            break;
        case P_JOIN:
            if (valid(buf, len, sizeof(HELLO))) {
                HELLO* p = (HELLO*)buf;
                p->name[31] = 0;
                if (state == NR_PAIRED && same(&from, &peer)) {
                    HEAD a;     /* the ACCEPT lost: again */
                    head(&a, P_ACCEPT);
                    link->send(&from, &a, sizeof a);
                    break;
                }
                mismatch(p, why, sizeof why);
                if (why[0] == 0 && state != NR_HOSTING) {
                    snprintf(why, sizeof why, state == NR_PAIRED ? "The room is full" : "The room was closed");
                }
                if (why[0] != 0) {
                    REFUSAL r;
                    head(&r.h, P_REFUSE);
                    snprintf(r.reason, sizeof r.reason, "%s", why);
                    link->send(&from, &r, sizeof r);
                    host_log("net: %.31s refused: %s", p->name, why);
                } else {
                    HEAD a;
                    head(&a, P_ACCEPT);
                    link->send(&from, &a, sizeof a);
                    peer = from;
                    snprintf(peer_name, sizeof peer_name, "%s", p->name);
                    state = NR_PAIRED;
                    last_peer = t, last_send = 0, window = t, rtt_sum = 0, rtt_n = 0;
                    rtt_top[0] = rtt_top[1] = slow[0] = slow[1] = slow[2] = 0;
                    pthread_mutex_lock(&lock);
                    view.state = NR_PAIRED, view.host = 1, view.ping_ms = -1, view.ping_worst_ms = -1, view.note[0] = 0;
                    snprintf(view.peer, sizeof view.peer, "%s", peer_name);
                    pthread_mutex_unlock(&lock);
                    log_mac("guest in:", &from);
                }
            }
            break;
        case P_ACCEPT:
            if (state == NR_JOINING && same(&from, &peer)) {
                state = NR_PAIRED;
                last_peer = t, last_send = 0, window = t, rtt_sum = 0, rtt_n = 0;
                rtt_top[0] = rtt_top[1] = slow[0] = slow[1] = slow[2] = 0;
                pthread_mutex_lock(&lock);
                view.state = NR_PAIRED, view.host = 0, view.ping_ms = -1, view.ping_worst_ms = -1, view.note[0] = 0;
                snprintf(view.peer, sizeof view.peer, "%s", peer_name);
                pthread_mutex_unlock(&lock);
                log_mac("in the room of", &from);
            }
            break;
        case P_REFUSE:
            if (state == NR_JOINING && same(&from, &peer) && valid(buf, len, sizeof(REFUSAL))) {
                char note[64];
                ((REFUSAL*)buf)->reason[47] = 0;
                snprintf(note, sizeof note, "Refused: %s.", ((REFUSAL*)buf)->reason);
                state = NR_IDLE;
                set_state(NR_IDLE, note);
            }
            break;
        case P_PING:
            if (state == NR_PAIRED && same(&from, &peer) && valid(buf, len, sizeof(PING))) {
                ((PING*)buf)->h.type = P_PONG;
                link->send(&from, buf, sizeof(PING));
                last_peer = t;
            }
            break;
        case P_PONG:
            if (state == NR_PAIRED && same(&from, &peer) && valid(buf, len, sizeof(PING))) {
                uint64_t sent = ((PING*)buf)->sent, r = now_us() - sent;
                if (sent > now_us() || r > 5000000u) {
                    break;  /* not a ping of this console's (the other console echoes the time: it could make one up) */
                }
                rtt_sum += r;
                rtt_n++;
                if (r > rtt_top[0]) {
                    rtt_top[1] = rtt_top[0], rtt_top[0] = r;
                } else if (r > rtt_top[1]) {
                    rtt_top[1] = r;
                }
                last_peer = t;
            }
            break;
        case P_SESSION:     /* the guest: the host's settings; its card next */
            if ((state == NR_PAIRED || state == NR_SYNC) && !view.host && same(&from, &peer) &&
                valid(buf, len, sizeof(NET_SESSION))) {
                const NET_SESSION* p = (const NET_SESSION*)buf;
                if (state == NR_SYNC && sync.id == p->session) {
                    break;
                }
                sync_free();
                sync.bytes = p->card ? malloc(NET_CARD_BYTES) : NULL;
                if (p->card && sync.bytes == NULL) {
                    break;
                }
                sync.id = p->session, sync.clock = p->clock, sync.unlock = p->unlock, sync.card = p->card;
                sync.rollback = p->netcode;
                sync.fight_time = p->fight_time;
                sync.delay = p->delay >= NET_DELAY_MIN && p->delay <= NET_DELAY_MAX ? p->delay : NET_DELAY_MIN;
                sync.since = sync.progress_at = t;
                if (!sync.card) {
                    sync.ready = sync_card_write();
                }
                state = NR_SYNC;
                set_state(NR_SYNC, "");
                sync_progress();
                host_log("net: the session %08X from the host: card %d, unlock %d, controls %d frames ahead, %s",
                         (unsigned)sync.id, sync.card, sync.unlock, sync.delay, (sync.rollback & 1) ? "rollback" : "delay");
            }
            break;
        case P_CARD:
            if (state == NR_SYNC && !view.host && same(&from, &peer) && valid(buf, len, (int)offsetof(NET_CARD, data))) {
                const NET_CARD* p = (const NET_CARD*)buf;
                NET_CARD_ACK a;
                if (p->session != sync.id || p->piece >= NET_CARD_PIECES || sync.bytes == NULL ||
                    (p->pad != 1 && len < (int)sizeof(NET_CARD))) {
                    break;
                }
                if (!sync.have[p->piece]) {
                    if (p->pad == 1) {
                        memset(sync.bytes + p->piece * NET_CARD_PIECE, 0, NET_CARD_PIECE);     /* an empty piece */
                    } else {
                        memcpy(sync.bytes + p->piece * NET_CARD_PIECE, p->data, NET_CARD_PIECE);
                    }
                    sync.progress_at = t;
                    sync.have[p->piece] = 1;
                    sync.count++;
                    sync_progress();
                    if (sync.count == NET_CARD_PIECES) {
                        sync.ready = sync_card_write();
                    }
                }
                head(&a.h, P_CARD_ACK);
                a.session = sync.id, a.piece = p->piece, a.pad = 0;
                link->send(&from, &a, sizeof a);
            }
            break;
        case P_CARD_ACK:
            if (state == NR_SYNC && view.host && same(&from, &peer) && valid(buf, len, sizeof(NET_CARD_ACK))) {
                const NET_CARD_ACK* p = (const NET_CARD_ACK*)buf;
                if (p->session == sync.id && p->piece < NET_CARD_PIECES && !sync.have[p->piece]) {
                    sync.have[p->piece] = 1;
                    sync.progress_at = t;
                    sync.count++;
                    sync_progress();
                }
            }
            break;
        case P_READY:
            if (state == NR_SYNC && view.host && same(&from, &peer) && valid(buf, len, sizeof(NET_STEP)) &&
                ((const NET_STEP*)buf)->session == sync.id && (!sync.card || sync.count == NET_CARD_PIECES)) {
                if (!sync.ready) {
                    host_log("net: the guest has the session's card");
                }
                sync.ready = 1;
            }
            break;
        case P_GO:          /* the guest: both start */
            if ((state == NR_SYNC || state == NR_GO) && !view.host && same(&from, &peer) && valid(buf, len, sizeof(NET_STEP)) &&
                ((const NET_STEP*)buf)->session == sync.id && sync.ready) {
                step_send(&from, P_GO_ACK);
                if (!sync.begun) {
                    sync.begun = 1;
                    state = NR_GO;
                    set_state(NR_GO, "");
                    session_peer = from;
                    session_peer_set = 1;
                    net_session_netcode(sync.rollback, link == &net_link_online);
                    net_session_fight_time(sync.fight_time - 1);
                    net_session_names(peer_name, view.self);
                    net_session_begin(0, sync.id, sync.clock, sync.unlock, sync.delay, card_path(0));
                }
            }
            break;
        case P_GO_ACK:
            if (state == NR_SYNC && view.host && sync.ready && !sync.begun && same(&from, &peer) &&
                valid(buf, len, sizeof(NET_STEP)) &&
                ((const NET_STEP*)buf)->session == sync.id) {
                sync.begun = 1;
                state = NR_GO;
                set_state(NR_GO, "");
                session_peer = from;
                session_peer_set = 1;
                net_session_netcode(sync.rollback, link == &net_link_online);
                net_session_fight_time(sync.fight_time - 1);
                net_session_names(view.self, peer_name);
                net_session_begin(1, sync.id, sync.clock, sync.unlock, sync.delay, NULL);
            }
            break;
        case P_GEKKO:
            if (state == NR_GO && same(&from, &peer)) {
                net_gekko_packet(buf, len);
            }
            break;
        case P_LEAVE:
            if ((state == NR_PAIRED || state == NR_JOINING || state == NR_SYNC) && same(&from, &peer)) {
                char note[64];
                snprintf(note, sizeof note, state != NR_JOINING && view.host ? "%.20s left the room."
                                                                              : "%.20s closed the room.", peer_name);
                state = NR_IDLE;
                sync_free();
                set_state(NR_IDLE, note);
            }
            break;
        }
    }
    if (state == NR_PAIRED || state == NR_JOINING || state == NR_SYNC) {
        HEAD h;
        head(&h, P_LEAVE);
        link->send(&peer, &h, sizeof h);
    }
    sync_free();
    link->close();
    return 0;
}

void net_room_open(const NET_LINK* l) {
    if (thread >= 0) {
        return;
    }
    link = l != NULL ? l : &net_link_adhoc;
    memset(&view, 0, sizeof view);
    memset(heard, 0, sizeof heard);
    view.ping_ms = -1, view.ping_worst_ms = -1;
    snprintf(view.self, sizeof view.self, "PS Vita");
    cmd = C_NONE, stop_req = 0;
    /* low on core 2 while the link opens; then above the game's and the log's threads, so a ping is answered as it
       comes, on core 0, away from the renderer's (net_main) */
    thread = sceKernelCreateThread("net_room", net_main, 175, 64 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) {
        host_log("net: no thread (%08X)", (unsigned)thread);
        if (thread >= 0) {
            sceKernelDeleteThread(thread);
        }
        thread = -1;
        set_state(NR_FAILED, "The network could not be started.");
    }
}

void net_room_close(void) {
    if (thread < 0) {
        return;
    }
    stop_req = 1;
    session_peer_set = 0;
    sceKernelWaitThreadEnd(thread, NULL, NULL);
    sceKernelDeleteThread(thread);
    thread = -1;
    view.state = NR_OFF;
}

int net_room_send(const void* data, int len) {
    return session_peer_set ? link->send(&session_peer, data, len) : -1;
}

void net_room_start(void) {
    cmd = C_START;
}

void net_room_host(void) {
    cmd = C_HOST;
}

void net_room_join(int i) {
    cmd_arg = i;
    cmd = C_JOIN;
}

void net_room_leave(void) {
    cmd = C_LEAVE;
}

void net_room_view(NR_VIEW* v) {
    pthread_mutex_lock(&lock);
    *v = view;
    pthread_mutex_unlock(&lock);
}
