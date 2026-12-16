/*
 * net_record.c  A session's record, for a desync to be looked into on the PC (ports/PCGUEST.md): each frame's controls
 * and sums, the words hashed in the last frames, and the game's data and bss as the session stopped.
 *
 * On a console with DEBUG_OPTIONS only, and written only when the session ends badly (out of step, or the other side
 * gone: it may have seen the desync first), once the screen is black: ux0:data/mvc_2/desync_<session>.bin, the newest
 * 4 kept. The PC guest writes every session, whole and with its memory card, to run it again (sessao_<session>.bin).
 * VITA/pc-guest/desync.py reads both.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>

#include "naomi_host.h"
#include "net_record.h"
#include "vita_sys.h"
#include "vita_file.h"

#define DIR_PATH "ux0:data/mvc_2"
#define PART_WORDS 5470         /* a 64th of the data and bss (net_session.c), and room */
#ifdef MVC2_PC_GUEST
#define FRAMES 216000u          /* an hour */
#define PARTS 128u
#else
#define FRAMES 4096u            /* the last ones */
#define PARTS 64u
#define FILES_KEPT 4
#endif

typedef struct {
    uint32_t frame, n, w[PART_WORDS];
} REC_PART;

static REC_FRAME* frames;
static REC_PART* parts;
static REC_HEAD head;
static unsigned count;          /* frames recorded: they come in order from 0 */
static int on;
#ifdef MVC2_PC_GUEST
static uint8_t card[128 * 1024];
#endif

void net_rec_open(uint32_t session, int host, int delay) {
    on = 0;
    if (!vita_debug) {
        return;
    }
    if (frames == NULL) {
        frames = malloc(FRAMES * sizeof *frames);
    }
    if (parts == NULL) {
        parts = malloc(PARTS * sizeof *parts);      /* kept for the next session: no hole left in the heap */
    }
    if (frames == NULL || parts == NULL) {
        host_log("record: no memory, this session isn't recorded");
        return;
    }
    memset(&head, 0, sizeof head);
    head.magic = REC_MAGIC, head.session = session;
    head.host = (uint32_t)host, head.delay = (uint32_t)delay;
    vita_net_params(&head.clock, &head.unlock);
    head.part_words = PART_WORDS;
#ifdef MVC2_PC_GUEST
    {
        /* as the session starts: the game may write to it */
        FILE* f;
        vita_write_flush();
        f = vita_net_card() != NULL ? fopen(vita_net_card(), "rb") : NULL;
        if (f != NULL) {
            head.card = (uint32_t)fread(card, 1, sizeof card, f);
            fclose(f);
        }
    }
#endif
    count = 0;
    on = 1;
}

void net_rec_frame(unsigned f, uint32_t pads, uint32_t sum, uint32_t part) {
    REC_FRAME* r;
    REC_PART* p;
    if (!on || f > count) {       /* one before the last: run again after a rollback, and those after it will be */
        return;
    }
#ifdef MVC2_PC_GUEST
    if (f >= FRAMES) {
        return;
    }
#endif
    r = &frames[f % FRAMES];
    r->pads = pads, r->sum = sum, r->part = part;
    p = &parts[f % PARTS];
    p->frame = f;
    p->n = vita_net_part_words(f, p->w, PART_WORDS);
    count = f + 1;
}

void net_rec_desync(unsigned f, uint32_t here, uint32_t there) {
    if (on && head.here == head.there) {
        head.desync = f, head.here = here, head.there = there;
    }
}

#ifndef MVC2_PC_GUEST
/* room for one more: the oldest of this port's own desync_<session>.bin let go */
static void files_trim(void) {
    for (;;) {
        SceUID d = sceIoDopen(DIR_PATH);
        SceIoDirent e;
        char oldest[64] = "", path[128];
        SceDateTime when = { 0 };
        int n = 0;
        if (d < 0) {
            return;
        }
        memset(&e, 0, sizeof e);
        while (sceIoDread(d, &e) > 0) {
            /* desync_XXXXXXXX.bin */
            if (strncmp(e.d_name, "desync_", 7) == 0 && strlen(e.d_name) == 19 && strcmp(e.d_name + 15, ".bin") == 0) {
                const SceDateTime* t = &e.d_stat.st_mtime;
                int c = t->year - when.year;
                if (n++ > 0) {
                    c = c ? c : t->month - when.month;
                    c = c ? c : t->day - when.day;
                    c = c ? c : t->hour - when.hour;
                    c = c ? c : t->minute - when.minute;
                    c = c ? c : t->second - when.second;
                } else {
                    c = -1;
                }
                if (c < 0) {
                    when = *t;
                    snprintf(oldest, sizeof oldest, "%s", e.d_name);
                }
            }
            memset(&e, 0, sizeof e);
        }
        sceIoDclose(d);
        if (n < FILES_KEPT) {
            return;
        }
        snprintf(path, sizeof path, DIR_PATH "/%s", oldest);
        if (sceIoRemove(path) < 0) {
            return;
        }
    }
}
#endif

/* count frames of a ring of `size`, the oldest first */
static int put_ring(FILE* o, const void* ring, size_t each, unsigned size, unsigned n) {
    unsigned first = (count - n) % size, k = size - first < n ? size - first : n;
    return fwrite((const char*)ring + first * each, each, k, o) == k && fwrite(ring, each, n - k, o) == n - k;
}

/* the session over, the game's program not started again yet (bad: it ended out of step or cut) */
void net_rec_close(int bad) {
    const HOST_SPAN* s = &dc_program.span;
    char path[96];
    uint64_t t0 = sceKernelGetProcessTimeWide();
    FILE* o;
    int ok;
    if (!on) {
        return;
    }
    on = 0;
    if (count == 0) {
        return;
    }
    head.frames = count < FRAMES ? count : FRAMES;
    head.first = count - head.frames;
    if (bad) {
        head.parts = count < PARTS ? count : PARTS;
        head.data = (uint32_t)(s->data_end - s->data), head.bss = (uint32_t)(s->bss_end - s->bss);
    }
#ifdef MVC2_PC_GUEST
    snprintf(path, sizeof path, DIR_PATH "/sessao_%08X.bin", (unsigned)head.session);
#else
    if (!bad) {
        return;
    }
    files_trim();
    snprintf(path, sizeof path, DIR_PATH "/desync_%08X.bin", (unsigned)head.session);
#endif
    o = fopen(path, "wb");
    if (o == NULL) {
        host_log("record: %s couldn't be made", path);
        return;
    }
    ok = fwrite(&head, sizeof head, 1, o) == 1 && put_ring(o, frames, sizeof *frames, FRAMES, head.frames);
    if (ok && bad) {
        ok = put_ring(o, parts, sizeof *parts, PARTS, head.parts) && fwrite(s->data, 1, head.data, o) == head.data &&
             fwrite(s->bss, 1, head.bss, o) == head.bss;
    }
#ifdef MVC2_PC_GUEST
    ok = ok && fwrite(card, 1, head.card, o) == head.card;
#endif
    ok = fclose(o) == 0 && ok;
    if (!ok) {
        sceIoRemove(path);      /* the card full: half a record is no use */
    }
    host_log("record: %s%s, %u frames%s, %.0f ms", path, ok ? "" : " NOT written", (unsigned)head.frames,
             bad ? " and the game's state" : "", (sceKernelGetProcessTimeWide() - t0) / 1000.0);
}
