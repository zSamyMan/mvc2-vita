/*
 * vita_pagewatch.c  The debug menu's PAGE WATCH PROBE (ports/GEKKONET.md, phase 7): can a save cost the pages a frame
 * writes rather than the whole state (the upstream's state_undo.c), here? It needs kubridge to make 4 KB pages
 * read-only (kuKernelMemProtect) and a write to one to come to the abort handler (vita_sys.c), on any thread, and
 * the page made writable again from there. The probe finds out, in steps, each written to DATA_DIR "pagewatch.txt"
 * at once (the log's writer may not get to write its last lines if a step brings the program down):
 *
 *   1. a page of the heap and one of a block of kubridge's own: made read-only (the call's time), written, the
 *      fault taken and the page made writable in the handler (a fault's whole time, 200 times);
 *   2. the same written from a thread of its own, one that never registered the handler (is kubridge's handler the
 *      process's or the thread's?);
 *   3. then the fight's own: the pages a save holds (net_state.c's vita_state_watch_zones: the game's data and bss
 *      parts, the RAM's fight work) read-only at each frame's start, for 180 frames: the pages each frame writes,
 *      the threads that write them, the time put back read-only takes, the game's frame time beside 120 frames
 *      before without the watch.
 *
 * Kernel calls given a read-only buffer fail rather than fault: the probe is short, and its third step is for a fight
 * (no disc read).
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <kubridge.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#include "naomi_host.h"

#define DATA_DIR "ux0:data/mvc_2/"
#define PW_PAGE 4096u
#define PW_ZONES 32
#define PW_HITS 2048            /* pages faulted in a frame at most (more are counted, the frame's left writable) */
#define PW_THREADS 8
#define PW_BASE_FRAMES 120
#define PW_WATCH_FRAMES 180
#define PW_TRIES 200

int vita_state_watch_zones(uint32_t* lo, uint32_t* hi, int max);

/* on the heap: a page of the probe's own statics could lie in a zone (the game's data and bss sit beside them) */
typedef struct {
    volatile int armed;
    int nzones;
    uint32_t lo[PW_ZONES], hi[PW_ZONES], first[PW_ZONES];   /* first: the zone's first page's place in counts */
    uint32_t npages;
    uint16_t* counts;           /* each page of the zones: the watched frames it was written in */
    volatile uint32_t lock;
    volatile uint32_t nhit, over;
    uint32_t hit[PW_HITS];
    volatile uint32_t faults, fail, fail_rc, reads;
    SceUID thread[PW_THREADS];
    uint32_t thread_faults[PW_THREADS];
    volatile uint32_t test_lo, test_hi;      /* steps 1 and 2: the page under test */
    volatile uint32_t outside;               /* permission faults outside the zones (protected more than asked) */
    uint32_t out_page[16], out_pc[16];
} PW;

static PW* pw;
static int stage;               /* 0 off; 1 frames before the watch; 2 watched */
static unsigned frames;
static uint64_t base_us, base_most, watch_us, watch_most, prot_us, prot_most, fault_frames;
static uint32_t pages_sum, pages_most;
static char status[40] = "X: RUN";

static void say(const char* fmt, ...) {
    char line[512];
    va_list ap;
    int n, fd;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    n = n > (int)sizeof line - 2 ? (int)sizeof line - 2 : n;
    host_log("pagewatch: %s", line);
    line[n++] = '\n';
    fd = sceIoOpen(DATA_DIR "pagewatch.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666);
    if (fd >= 0) {
        sceIoWrite(fd, line, n);
        sceIoClose(fd);
    }
}

static void lock(void) {
    while (__atomic_exchange_n(&pw->lock, 1, __ATOMIC_ACQUIRE)) {
    }
}

static void unlock(void) {
    __atomic_store_n(&pw->lock, 0, __ATOMIC_RELEASE);
}

/* vita_sys.c's abort handler, first: a write to a watched page; 1 when it was one (made writable: the access runs
   again) */
int vita_pagewatch_fault(unsigned far, unsigned fsr) {
    uint32_t page = far & ~(PW_PAGE - 1), i;
    int z = -1, rc;
    SceUID me;
    if (pw == NULL || !pw->armed) {
        return 0;
    }
    if (page >= pw->test_lo && page < pw->test_hi) {
        z = PW_ZONES;
    } else {
        for (i = 0; i < (uint32_t)pw->nzones; i++) {
            if (page >= pw->lo[i] && page < pw->hi[i]) {
                z = (int)i;
                break;
            }
        }
    }
    if (z < 0) {
        /* a permission fault (FS 0x0D, 0x0F) on a page not watched: the protection reached past what was asked (a
           larger page). Made writable, noted, the program kept going */
        unsigned fs = (fsr & 0xFu) | ((fsr >> 6) & 0x10u);
        if (fs != 0x0Du && fs != 0x0Fu) {
            return 0;
        }
        lock();
        rc = kuKernelMemProtect((void*)(uintptr_t)page, PW_PAGE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
        if (rc >= 0) {
            unsigned k = pw->outside++;
            if (k < 16) {
                pw->out_page[k] = page, pw->out_pc[k] = 0;
            }
        } else {
            pw->fail++, pw->fail_rc = (uint32_t)rc;
        }
        unlock();
        return rc >= 0;
    }
    lock();
    rc = kuKernelMemProtect((void*)(uintptr_t)page, PW_PAGE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
    if (rc < 0) {
        pw->fail++, pw->fail_rc = (uint32_t)rc;
        unlock();
        return 0;
    }
    pw->faults++;
    pw->reads += (fsr & (1u << 11)) == 0;      /* WnR clear: a read (the page shouldn't have kept it out) */
    me = sceKernelGetThreadId();
    for (i = 0; i < PW_THREADS; i++) {
        if (pw->thread[i] == me || pw->thread[i] == 0) {
            pw->thread[i] = me;
            pw->thread_faults[i]++;
            break;
        }
    }
    if (z < PW_ZONES) {
        if (pw->nhit < PW_HITS) {
            pw->hit[pw->nhit++] = page;
        } else {
            pw->over++;
        }
        pw->counts[pw->first[z] + (page - pw->lo[z]) / PW_PAGE]++;
    }
    unlock();
    return 1;
}

static uint64_t now(void) {
    return sceKernelGetProcessTimeWide();
}

/* step 1 (and 2's page): area's first page read-only, written, the fault's time */
static int try_area(const char* what, volatile uint8_t* area) {
    uint32_t page = (uint32_t)(uintptr_t)area;
    uint64_t t0, prot = 0, whole = 0;
    int rc, i, f0;
    pw->test_lo = page, pw->test_hi = page + PW_PAGE;
    rc = kuKernelMemProtect((void*)area, PW_PAGE, KU_KERNEL_PROT_READ);
    say("1. %s %08X made read-only: %08X", what, page, rc);
    if (rc < 0) {
        return 0;
    }
    f0 = (int)pw->faults;
    area[16] = 1;
    say("1. %s written: %s (faults %d, the handler's protect errors %u, %08X)", what,
        (int)pw->faults > f0 ? "the fault taken and the page made writable" : "NO FAULT (the page wasn't read-only)",
        (int)pw->faults - f0, pw->fail, pw->fail_rc);
    if ((int)pw->faults == f0) {
        kuKernelMemProtect((void*)area, PW_PAGE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
        return 0;
    }
    for (i = 0; i < PW_TRIES; i++) {
        t0 = now();
        kuKernelMemProtect((void*)area, PW_PAGE, KU_KERNEL_PROT_READ);
        prot += now() - t0;
        t0 = now();
        area[16 + (i & 63)] = (uint8_t)i;
        whole += now() - t0;
    }
    say("1. %s: a page made read-only %.1f us, a write's fault (the handler making it writable) %.1f us (%d tries, "
        "%u faults in all)", what, (double)prot / PW_TRIES, (double)whole / PW_TRIES, PW_TRIES, pw->faults);
    return 1;
}

/* step 1's pages of the program's own data and bss, each beside one that must stay writable: is a 4 KB page made
   read-only alone there? */
static uint8_t elf_bss[3 * PW_PAGE] __attribute__((aligned(4096)));
static uint8_t elf_data[3 * PW_PAGE] __attribute__((aligned(4096))) = { 1 };

static void try_elf(const char* what, volatile uint8_t* area) {
    uint32_t f0, o0;
    int rc;
    pw->test_lo = (uint32_t)(uintptr_t)area, pw->test_hi = pw->test_lo + PW_PAGE;
    rc = kuKernelMemProtect((void*)area, PW_PAGE, KU_KERNEL_PROT_READ);
    say("1. %s %08X made read-only: %08X", what, (unsigned)(uintptr_t)area, rc);
    if (rc < 0) {
        return;
    }
    o0 = pw->outside;
    area[PW_PAGE + 8] = 3;      /* the next page: no fault if the page was made read-only alone */
    area[-PW_PAGE + 8] = 3;     /* the one before */
    f0 = pw->faults;
    area[8] = 3;
    say("1. %s: the pages beside it %s; the page itself %s", what,
        pw->outside == o0 ? "stayed writable (4 KB pages)" : "WERE MADE READ-ONLY TOO (a larger page)",
        pw->faults > f0 ? "faulted" : "DIDN'T FAULT");
    kuKernelMemProtect((void*)area, PW_PAGE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
    if (pw->outside != o0) {
        kuKernelMemProtect((void*)(area - PW_PAGE), 3 * PW_PAGE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
    }
    pw->test_lo = pw->test_hi = 0;
}

static volatile uint8_t* other_area;
static volatile int other_done;

static int other_main(SceSize args, void* argp) {
    (void)args, (void)argp;
    other_area[32] = 7;
    other_done = 1;
    return sceKernelExitDeleteThread(0);
}

static void frames_done(void);

/* the debug menu's X: steps 1 and 2 now, 3 over the frames to come (net_state.c's vita_state_frame) */
void vita_pagewatch_start(void) {
    uint8_t* heap;
    void* blk = NULL;
    SceUID rsv;
    int ok_heap, ok_blk = 0, f0;
    SceUID th;
    if (stage != 0) {
        return;
    }
    if (pw == NULL && (pw = calloc(1, sizeof *pw)) == NULL) {
        return;
    }
    memset(pw, 0, sizeof *pw);
    say("---- the page watch probe ----");
    heap = memalign(PW_PAGE, 2 * PW_PAGE);
    if (heap == NULL) {
        say("no memory");
        return;
    }
    memset(heap, 0, 2 * PW_PAGE);
    pw->armed = 1;
    ok_heap = try_area("a page of the heap", heap);
    rsv = kuKernelMemReserve(&blk, 0x10000, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW);
    if (rsv >= 0 && kuKernelMemCommit(blk, 0x10000, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE, NULL) >= 0) {
        memset(blk, 0, 0x10000);
        ok_blk = try_area("a page of a block of kubridge's", blk);
    } else {
        say("1. a block of kubridge's: not made (%08X)", rsv);
    }
    try_elf("a page of the program's bss", elf_bss + PW_PAGE);
    try_elf("a page of the program's data", elf_data + PW_PAGE);
    if (!ok_heap && !ok_blk) {
        pw->armed = 0;
        say("the pages can't be watched here: the probe stops");
        snprintf(status, sizeof status, "NO: SEE PAGEWATCH.TXT");
        free(heap);
        return;
    }
    /* step 2: a thread that never registered the handler writes to a read-only page */
    other_area = ok_heap ? heap + PW_PAGE : (uint8_t*)blk + PW_PAGE;
    pw->test_lo = (uint32_t)(uintptr_t)other_area, pw->test_hi = pw->test_lo + PW_PAGE;
    kuKernelMemProtect((void*)other_area, PW_PAGE, KU_KERNEL_PROT_READ);
    say("2. a thread of its own (no handler registered) writes to a read-only page; the program stops here if the "
        "handler is only the threads'");
    f0 = (int)pw->faults;
    other_done = 0;
    th = sceKernelCreateThread("pagewatch", other_main, 0x10000100, 16 * 1024, 0, 0, NULL);
    if (th >= 0 && sceKernelStartThread(th, 0, NULL) >= 0) {
        int i;
        for (i = 0; i < 200 && !other_done; i++) {
            sceKernelDelayThread(1000);
        }
    }
    say("2. %s (faults %d)", other_done ? ((int)pw->faults > f0 ? "the fault taken: the handler is the process's"
                                                                : "written with no fault")
                                        : "the thread didn't finish in 200 ms",
        (int)pw->faults - f0);
    kuKernelMemProtect((void*)other_area, PW_PAGE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
    pw->test_lo = pw->test_hi = 0;
    free(heap);
    if (rsv >= 0) {
        kuKernelMemDecommit(blk, 0x10000);
        sceKernelFreeMemBlock(rsv);
    }
    if (!other_done || (int)pw->faults == f0) {
        pw->armed = 0;
        say("the probe stops before the fight's step");
        snprintf(status, sizeof status, "STEP 2 FAILED: SEE LOG");
        return;
    }
    /* step 3's zones */
    {
        int i;
        uint32_t n = 0;
        pw->nzones = vita_state_watch_zones(pw->lo, pw->hi, PW_ZONES);
        for (i = 0; i < pw->nzones; i++) {
            pw->first[i] = n;
            n += (pw->hi[i] - pw->lo[i]) / PW_PAGE;
            say("3. zone %d: %08X..%08X (%u pages)", i, pw->lo[i], pw->hi[i], (pw->hi[i] - pw->lo[i]) / PW_PAGE);
        }
        pw->npages = n;
        pw->counts = calloc(n, sizeof pw->counts[0]);
        if (pw->counts == NULL) {
            pw->armed = 0;
            say("no memory for the counts");
            return;
        }
    }
    pw->armed = 0;
    stage = 1, frames = 0;
    base_us = base_most = watch_us = watch_most = prot_us = prot_most = fault_frames = 0;
    pages_sum = pages_most = 0;
    snprintf(status, sizeof status, "MEASURING: KEEP FIGHTING");
    say("3. %d frames of the game measured, then %d watched: keep fighting", PW_BASE_FRAMES, PW_WATCH_FRAMES);
}

/* the zones read-only (or writable) whole: the time */
static uint64_t zones_protect(unsigned prot) {
    uint64_t t0 = now();
    int i;
    for (i = 0; i < pw->nzones; i++) {
        int rc = kuKernelMemProtect((void*)(uintptr_t)pw->lo[i], pw->hi[i] - pw->lo[i], prot);
        if (rc < 0 && prot == KU_KERNEL_PROT_READ) {
            say("3. zone %d couldn't be made read-only: %08X", i, rc);
        }
    }
    return now() - t0;
}

/* the frame's written pages read-only again, in runs */
static uint64_t hits_protect(void) {
    uint64_t t0 = now();
    uint32_t n = pw->nhit, i, j;
    for (i = 1; i < n; i++) {
        uint32_t x = pw->hit[i];
        for (j = i; j > 0 && pw->hit[j - 1] > x; j--) {
            pw->hit[j] = pw->hit[j - 1];
        }
        pw->hit[j] = x;
    }
    for (i = 0; i < n; i = j) {
        for (j = i + 1; j < n && pw->hit[j] == pw->hit[j - 1] + PW_PAGE; j++) {
        }
        kuKernelMemProtect((void*)(uintptr_t)pw->hit[i], pw->hit[j - 1] + PW_PAGE - pw->hit[i], KU_KERNEL_PROT_READ);
    }
    return now() - t0;
}

int vita_pagewatch_on(void) {
    return stage != 0;
}

/* net_state.c's vita_state_frame: the game's frame, timed and (step 3) watched */
void vita_pagewatch_frame(void) {
    void naomi_run_frame(void);
    uint64_t t0, dt;
    if (stage == 2 && frames == 0) {
        uint64_t p;
        say("3. the zones to be made read-only now");
        pw->armed = 1;  /* first: a write to a page as it is made read-only is the handler's */
        p = zones_protect(KU_KERNEL_PROT_READ);
        say("3. the zones made read-only whole: %.2f ms (%u faults outside them so far)", p / 1000.0, pw->outside);
    }
    t0 = now();
    naomi_run_frame();
    dt = now() - t0;
    if (stage == 1) {
        base_us += dt, base_most = dt > base_most ? dt : base_most;
        if (++frames == PW_BASE_FRAMES) {
            stage = 2, frames = 0;
        }
        return;
    }
    {
        uint32_t n = pw->nhit;
        uint64_t p;
        watch_us += dt, watch_most = dt > watch_most ? dt : watch_most;
        pages_sum += n, pages_most = n > pages_most ? n : pages_most;
        fault_frames += n > 0;
        lock();
        p = hits_protect();
        pw->nhit = 0;
        unlock();
        prot_us += p, prot_most = p > prot_most ? p : prot_most;
        if (++frames == PW_WATCH_FRAMES) {
            frames_done();
        }
    }
}

static void frames_done(void) {
    uint32_t i, hot = 0, ever = 0, z;
    pw->armed = 0;
    zones_protect(KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
    say("3. the game's frame: %.2f ms (the worst %.2f) without the watch, %.2f ms (the worst %.2f) watched",
        base_us / 1000.0 / PW_BASE_FRAMES, base_most / 1000.0, watch_us / 1000.0 / PW_WATCH_FRAMES,
        watch_most / 1000.0);
    say("3. permission faults outside the zones (pages protected past what was asked): %u", pw->outside);
    for (i = 0; i < 16 && i < pw->outside; i++) {
        say("3.   at %08X", pw->out_page[i]);
    }
    say("3. pages written a frame: %.1f (the most %u, %u over the list), %u faults in all (%u reads, %u protect "
        "errors %08X); the written ones made read-only again %.3f ms a frame (the worst %.3f)",
        (double)pages_sum / PW_WATCH_FRAMES, pages_most, pw->over, pw->faults, pw->reads, pw->fail, pw->fail_rc,
        prot_us / 1000.0 / PW_WATCH_FRAMES, prot_most / 1000.0);
    for (i = 0; i < pw->npages; i++) {
        ever += pw->counts[i] > 0;
        hot += pw->counts[i] >= PW_WATCH_FRAMES * 9 / 10;
    }
    say("3. of the zones' %u pages: %u written at all, %u in 9 frames of 10 or more (hot: copied at each save rather "
        "than watched)", pw->npages, ever, hot);
    for (z = 0; z < (uint32_t)pw->nzones; z++) {
        uint32_t w = 0, h = 0, k, n = (pw->hi[z] - pw->lo[z]) / PW_PAGE;
        for (k = 0; k < n; k++) {
            w += pw->counts[pw->first[z] + k] > 0;
            h += pw->counts[pw->first[z] + k] >= PW_WATCH_FRAMES * 9 / 10;
        }
        say("3. zone %u %08X..%08X: %u of %u pages written, %u hot", z, pw->lo[z], pw->hi[z], w, n, h);
    }
    for (i = 0; i < PW_THREADS && pw->thread[i] != 0; i++) {
        SceKernelThreadInfo ti;
        memset(&ti, 0, sizeof ti);
        ti.size = sizeof ti;
        sceKernelGetThreadInfo(pw->thread[i], &ti);
        say("3. thread %08X (%s): %u faults", pw->thread[i], ti.name[0] ? ti.name : "gone", pw->thread_faults[i]);
    }
    say("---- the probe over ----");
    free(pw->counts);
    pw->counts = NULL;
    stage = 0;
    snprintf(status, sizeof status, "DONE: SEE PAGEWATCH.TXT");
}

const char* vita_pagewatch_status(void) {
    return status;
}
