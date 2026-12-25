/*
 * vita_sys.c  The PS Vita's part of the front end
 *
 * Main RAM: the Vita gives a program nothing at the game's 0x0C000000, but kubridge's kernel calls map memory
 * at 0x8C000000 and alias the same pages at 0xAC000000, which are the SH-4's P1 and P2 mirrors of main RAM, so
 * the Dreamcast program's own addresses work as they are and the game's C is built with its 0x0C... addresses
 * moved to 0x8C... (port/tools/vita_rewrite.py). An address the build could not see (a pointer stored in a
 * file the game loads, say) can still be 0x0C...: a data abort there has the register that holds it moved to
 * 0x8C... and the access tried again, and the log names the code that did it, once.
 */

#include <stdarg.h>
#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <kubridge.h>

#include <malloc.h>
#include "naomi_host.h"
#include "vita_sys.h"

/* the newlib heap (textures, sound, the software renderer's buffers). 64 MB filled by the fight (64.2 MB in use:
   textures of 128 KB came back NULL and were not drawn) with 92 MB of the system's left over: 112 MB leaves some
   40 MB free. Its block (at 0x82D00000 on this console) must end below the main RAM's at 0x8C000000 */
int _newlib_heap_size_user = 112 * 1024 * 1024;
unsigned int sceUserMainThreadStackSize = 1024 * 1024;

#define P1_BASE 0x8C000000u
#define P2_BASE 0xAC000000u
#define LOW_BASE 0x0C000000u
#define LOW_END 0x0E000000u

static SceUID log_fd = -1;
static int log_off;             /* DEBUG_OPTIONS=0: no log at all */

/*
 * The log, written by a thread of its own (core 2, low priority): a write to the memory card can take milliseconds,
 * and one on the game's or the renderer's thread was a missed frame. Lines go into a ring under a lightweight
 * mutex; before the writer is started they are written at once. A full ring drops the line and says so later.
 */
#define LOG_RING (256 * 1024)
static char log_ring[LOG_RING];
static volatile unsigned log_head, log_tail, log_dropped;
static SceKernelLwMutexWork log_lock;
static SceUID log_sema = -1;

/* the TTY too until the writer thread starts (a start that dies early is seen there), then only with MVC2_TTY=1:
   once the PC's reader of the TTY stops, a print can hold the writer up, and the log file with it (seen in tests:
   the TTY quiet from 49 s, and in some runs the log and the pictures stopped) */
static int tty_on = -1;

static void log_write_now(const char* s, int n) {
    if (log_fd >= 0) {
        sceIoWrite(log_fd, s, n);
    }
    if (log_sema < 0 || tty_on > 0) {
        sceClibPrintf("%.*s", n, s);
    }
}

static void log_put(const char* s, int n) {
    unsigned used;
    int i;
    if (log_sema < 0) {
        log_write_now(s, n);
        return;
    }
    /* the writers among themselves only, for a copy's time: the log's thread never takes the lock (it was, at the
       lowest priority, held up while holding it, and the game with it) */
    sceKernelLockLwMutex(&log_lock, 1, NULL);
    used = log_head - log_tail;
    if (used + (unsigned)n > LOG_RING) {
        log_dropped++;
    } else {
        for (i = 0; i < n; i++) {
            log_ring[(log_head + (unsigned)i) % LOG_RING] = s[i];
        }
        __sync_synchronize();   /* the bytes before the head that shows them */
        log_head += (unsigned)n;
    }
    sceKernelUnlockLwMutex(&log_lock, 1);
    sceKernelSignalSema(log_sema, 1);
}

/* the lines gathered for up to LOG_GATHER_US (or LOG_GATHER bytes) and written in one go, once the game is not at the
   card: a write a line was dozens of small writes a second, and on a card that takes a long time for each (0.5 s
   seen), the game's opens waited behind them (stutters at the start and in the menus, on the larger card) */
/* every 5 s (was 1 s): on the large SD card each write kept the card from answering anything else for 250 to 400 ms
   (every "game held" of the io_watch build had the log's write under way), so as few as can be */
#define LOG_GATHER_US 5000000
#define LOG_GATHER (64u * 1024)
int dc_gd_card_busy(void);
static int log_main(SceSize args, void* argp) {
    static char chunk[64 * 1024];   /* a gathering in one write */
    (void)args, (void)argp;
    for (;;) {
        unsigned n = 0;
        uint64_t t0;
        sceKernelWaitSema(log_sema, 1, NULL);
        t0 = sceKernelGetProcessTimeWide();
        while (log_head - log_tail < LOG_GATHER && sceKernelGetProcessTimeWide() - t0 < LOG_GATHER_US) {
            sceKernelDelayThread(50000);
        }
        for (n = 0; n < 400 && dc_gd_card_busy(); n++) {   /* 2 s at most: the ring must not fill */
            sceKernelDelayThread(5000);
        }
        while (sceKernelPollSema(log_sema, 1) >= 0) {
            /* the lines' signals taken: they are written below */
        }
        for (;;) {
            unsigned head = log_head;
            __sync_synchronize();
            n = head - log_tail;
            n = n > sizeof chunk ? (unsigned)sizeof chunk : n;
            for (unsigned i = 0; i < n; i++) {
                chunk[i] = log_ring[(log_tail + i) % LOG_RING];
            }
            __sync_synchronize();
            log_tail += n;
            if (n == 0) {
                break;
            }
            log_write_now(chunk, (int)n);
        }
        if (log_dropped) {
            char note[64];
            int k = snprintf(note, sizeof note, "(log: %u lines dropped, the ring full)\n", log_dropped);
            log_dropped = 0;
            log_write_now(note, k);
        }
    }
    return 0;
}

static void log_start(void) {
    SceUID th;
    sceKernelCreateLwMutex(&log_lock, "log_lock", 0, 0, NULL);
    log_sema = sceKernelCreateSema("log_lines", 0, 0, 1 << 20, NULL);
    th = sceKernelCreateThread("log_writer", log_main, 190, 32 * 1024, 0, 0x00040000, NULL);
    if (th >= 0) {
        extern void rd_vgl_watch_thread(const char* name, int id) __attribute__((weak));
        extern void io_watch_quiet(SceUID th), io_watch_start(void);     /* io_watch.c */
        if (rd_vgl_watch_thread) {
            rd_vgl_watch_thread("LOG", th);
        }
        io_watch_quiet(th);
        io_watch_start();
    }
    if (log_sema < 0 || th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        char note[96];
        int k = snprintf(note, sizeof note, "vita: no log thread (%08X): the log written as it comes\n", th);
        log_sema = -1;
        log_write_now(note, k);
    }
}

/* before main() and SDL's start-up: on the TTY only, to tell a start that never reached main() */
__attribute__((constructor(101))) static void vita_first_words(void) {
    SceKernelFreeMemorySizeInfo mem = { sizeof mem };
    sceKernelGetFreeMemorySize(&mem);
    sceClibPrintf("mvc2: started, free user %d KB, CDRAM %d KB, phycont %d KB\n", mem.size_user >> 10,
                  mem.size_cdram >> 10, mem.size_phycont >> 10);
}

void vita_log_line(const char* fmt, va_list ap) {
    static uint64_t start;
    if (log_off) {
        return;
    }
    char line[1024];
    uint64_t now = sceKernelGetProcessTimeWide();
    int n, at;
    if (start == 0) {
        start = now;
    }
    /* each line with the seconds since the first, to set beside a test's own times */
    at = snprintf(line, sizeof line, "[%7.2f] ", (now - start) / 1e6);
    n = vsnprintf(line + at, sizeof line - 1 - at, fmt, ap);
    if (n >= 0) {
        n += at;
    }
    if (n < 0) {
        return;
    }
    if (n > (int)sizeof line - 2) {
        n = (int)sizeof line - 2;
    }
    line[n++] = '\n';
    line[n] = 0;
    log_put(line, n);
}

static void say(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vita_log_line(fmt, ap);
    va_end(ap);
}

/* the build's date and time: net_build.c's, compiled again at every build (this file's own __DATE__ stayed at its last
   change, so the log named an old build) */
extern const char net_build_stamp[];
static void say_built(void) {
    say("Marvel vs. Capcom 2 for the PS Vita, built %s", net_build_stamp);
}

/* ---- the abort handler: a 0x0C... address moved to 0x8C... ---- */

#define FIX_SITES 64
static struct {
    unsigned pc, addr, count, told;
} sites[FIX_SITES];
static volatile unsigned fixes, unfixed_sites;
static KuKernelExceptionHandler old_abort;

static void on_data_abort(KuKernelExceptionContext* c) {
    unsigned far = c->FAR, best = 13, i;
    SceUInt32* r = &c->r0;
    if (far >= LOW_BASE && far < LOW_END) {
        /* the base register: the highest value in the low mirror at most 4 KB below the address (a register
           further off, a count or a bound, is not moved: that would only hide the fault) */
        for (i = 0; i <= 12; i++) {
            if (r[i] >= LOW_BASE && r[i] <= far && far - r[i] < 0x1000u && (best == 13 || r[i] > r[best])) {
                best = i;
            }
        }
        if (best < 13) {
            r[best] += P1_BASE - LOW_BASE;
            fixes++;
            for (i = 0; i < FIX_SITES; i++) {
                if (sites[i].pc == c->pc || sites[i].count == 0) {
                    sites[i].pc = c->pc;
                    sites[i].addr = far;
                    sites[i].count++;
                    return;
                }
            }
            unfixed_sites++;    /* the table is full: still fixed, not named */
            return;
        }
    }
    /* not one it can fix: returning would only run the access again, and again. With the handler gone,
       the access faults once more and the system stops the program there, with a core dump */
    sceClibPrintf("vita: data abort at %08X from %08X (lr %08X sp %08X), not fixed; r0-r3 %08X %08X %08X %08X "
                  "r4-r7 %08X %08X %08X %08X r8-r12 %08X %08X %08X %08X %08X\n", far, c->pc, c->lr, c->sp, r[0],
                  r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11], r[12]);
    if (old_abort != NULL) {
        old_abort(c);
        return;
    }
    kuKernelReleaseExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT);
}

#ifdef MVC2_VITA3K
SceUID taiInjectAbs(void* dest, const void* src, size_t size);     /* taihen.h, whose kernel types clash here */
/* A console's threads flush denormals to zero. Vita3K's do at first, but a system call that returns at once (the time,
   a free semaphore) leaves the emulated CPU without it, though FPSCR still says so: the camera's smallest steps
   (scr_work) then differ from the console's, the desync at frame 112 of every session (-6e-40 here, -0 there). FPSCR
   written again puts it right, so each import's way back (Vita3K's stub: svc 0; mov pc, lr; the NID) goes by it */
extern char _init[], __exidx_end[];
void guest_svc_back(void);
__asm__(".pushsection .text.guest_svc_back,\"ax\",%progbits\n"
        ".balign 4\n.arm\n.global guest_svc_back\n.type guest_svc_back, %function\n"
        "guest_svc_back:\n"
        "    mov r12, #0x03000000\n"    /* FZ, DN; the nearest */
        "    vmsr fpscr, r12\n"
        "    bx lr\n"
        ".size guest_svc_back, . - guest_svc_back\n.popsection\n");

/* a denormal's sum after a system call, 0 once the flushing holds */
static uint32_t denormal_left(void) {
    uint32_t out;
    sceKernelGetProcessTimeWide();
    __asm__ volatile("vmov s0, %1\n vmov s1, %2\n vdiv.f32 s2, s0, s1\n vmov %0, s2"
                     : "=r"(out) : "r"(0x8082A8B3u), "r"(0x41A00000u) : "s0", "s1", "s2");
    return out & 0x7FFFFFFFu;
}

static void console_floats(void) {
    uint32_t* p = (uint32_t*)(((uintptr_t)_init + 3) & ~3u);
    uint32_t to = (uint32_t)(uintptr_t)guest_svc_back & ~1u, before = denormal_left();
    unsigned n = 0;
    for (; p + 2 < (uint32_t*)__exidx_end; p++) {
        if (p[0] == 0xEF000000u && p[1] == 0xE1A0F00Eu) {
            uint32_t b = 0xEA000000u | (((to - (uint32_t)(uintptr_t)&p[1] - 8) >> 2) & 0x00FFFFFFu);
            taiInjectAbs(&p[1], &b, 4);     /* the one way Vita3K has to write code it may have run already */
            n += p[1] == b;
        }
    }
    say("guest: denormals flushed as on a console: %u imports put right; after a system call %08X before, %08X now%s", n,
        before, denormal_left(), denormal_left() ? ": NOT RIGHT, sessions with a console will go out of step" : "");
}
#endif

/* for each thread that runs the game's code (port/sys/coro_vita.c): kubridge's handler may be the thread's */
void vita_thread_start(void) {
    KuKernelExceptionHandler old = NULL;
    int rc = kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT, on_data_abort, &old, NULL);
    if (old != NULL && old != on_data_abort) {
        old_abort = old;
    }
    say("vita: abort handler on thread %08X (%08X)", sceKernelGetThreadId(), rc);
}

/* MVC2_SNDPROF=1: the sound's time split, its emulated ARM7 (the driver), the channels' mix and the rest (the
   output stage), a line every 2 s */
#include <stdint.h>
#include "../snd/aica.h"
static uint64_t sp_at, sp_part[3], sp_line_at;
static unsigned sp_chunks, sp_frames;
static int sp_last;
static void snd_prof(int at) {
    uint64_t t = sceKernelGetProcessTimeWide();
    switch (at) {
    case AICA_PERF_CHUNK:
        if (sp_at != 0 && sp_last == AICA_PERF_MIX_END) {
            sp_part[2] += t - sp_at;    /* the last chunk's output stage */
        }
        sp_chunks++;
        break;
    case AICA_PERF_ARM_END:
        sp_part[0] += t - sp_at;
        break;
    case AICA_PERF_MIX_END:
        sp_part[1] += t - sp_at;
        break;
    default:
        return;
    }
    sp_at = t, sp_last = at;
}

void vita_frame(void) {
    unsigned i;
    static int sp_on = -1;
    if (sp_on < 0) {
        sp_on = getenv("MVC2_SNDPROF") != NULL && atoi(getenv("MVC2_SNDPROF")) != 0;
        if (sp_on) {
            aica_perf = snd_prof;
        }
    }
    if (sp_on) {
        uint64_t t = sceKernelGetProcessTimeWide();
        sp_frames++;
        sp_last = -1;   /* what follows the last chunk until the next frame isn't the sound's */
        if (sp_line_at == 0) {
            sp_line_at = t;
        } else if (t - sp_line_at >= 2000000) {
            say("sound: a frame's ARM7 %.3f ms, channels %.3f ms, output %.3f ms (%u chunks)", sp_part[0] / 1000.0 / sp_frames,
                sp_part[1] / 1000.0 / sp_frames, sp_part[2] / 1000.0 / sp_frames, sp_chunks / sp_frames);
            memset(sp_part, 0, sizeof sp_part);
            sp_chunks = sp_frames = 0;
            sp_line_at = t;
        }
    }
    for (i = 0; i < FIX_SITES && sites[i].count != 0; i++) {
        if (!sites[i].told) {
            sites[i].told = 1;
            say("vita: a 0x0C address (%08X) from code at %08X, moved to the P1 mirror", sites[i].addr, sites[i].pc);
        }
    }
}

/* ---- the disc's model files ---- */

static int low_ram(uint32_t a) {
    return a - LOW_BASE < NAOMI_RAM_SIZE;
}

/*
 * A model file (OBJ_FILE, src/tex_load.c's obj_file_reloc) holds pointers to where it was built to sit, in the
 * 0x0C mirror: its object table (header word 0, the header's 16 bytes before it), the table's entries, its
 * texture headers (word 2) and their texels. Moved to the 0x8C mirror they point at the same bytes. Anything
 * that doesn't check out as one, all of it inside the file, is left alone.
 */
void vita_relocate_file(void* data, size_t size) {
    uint32_t* p = data;
    uint32_t built, cnt, i, thd_off, ntex = 0;
    uint32_t* tbl;
    uint8_t* thd;
    if (size < 32 || ((uintptr_t)data & 3) != 0 || !low_ram(p[0]) || !low_ram(p[2])) {
        return;
    }
    built = p[0] - 16;
    cnt = p[1];
    thd_off = p[2] - built;
    if (cnt == 0 || cnt > 4096 || 16 + (size_t)cnt * 4 > size || thd_off < 16 || thd_off + 16 > size ||
        (thd_off & 3) != 0) {
        return;
    }
    tbl = p + 4;
    for (i = 0; i < cnt; i++) {
        if (!low_ram(tbl[i]) || tbl[i] - built >= size) {
            return;
        }
    }
    /* the texture headers (NLthd: width, height, type, address, index), ended by a width of 0 */
    thd = (uint8_t*)data + thd_off;
    while (thd + 16 <= (uint8_t*)data + size && *(int16_t*)thd != 0) {
        uint32_t addr = *(uint32_t*)(thd + 8);
        if (*(int16_t*)thd < 0 || *(int16_t*)thd > 1024 || (addr != 0 && !low_ram(addr) && addr - NAOMI_RAM_BASE >= NAOMI_RAM_SIZE)) {
            return;
        }
        thd += 16;
        ntex++;
    }
    p[0] += NAOMI_RAM_BASE - LOW_BASE;
    p[2] += NAOMI_RAM_BASE - LOW_BASE;
    for (i = 0; i < cnt; i++) {
        tbl[i] += NAOMI_RAM_BASE - LOW_BASE;
    }
    thd = (uint8_t*)data + thd_off;
    for (i = 0; i < ntex; i++, thd += 16) {
        uint32_t* addr = (uint32_t*)(thd + 8);
        if (low_ram(*addr)) {
            *addr += NAOMI_RAM_BASE - LOW_BASE;
        }
    }
    say("vita: a model file at %p moved to the P1 mirror: %u objects, %u textures", data, cnt, ntex);
}

/* ---- start-up ---- */

int vita_map_ram(void) {
    SceKernelAllocMemBlockKernelOpt opt;
    KuKernelMemCommitOpt commit;
    void* p2 = (void*)P2_BASE;
    SceUID block, alias;
    int rc;

    memset(&opt, 0, sizeof opt);
    opt.size = sizeof opt;
    opt.attr = 0x1;                 /* SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_VBASE: field_C is the address */
    opt.field_C = P1_BASE;
#ifdef MVC2_VITA3K
    /* Vita3K's kubridge has no block at an address nor mirrors: main RAM reserved and committed at 0x8C000000, the
       0xAC000000 mirror (which the game never uses) left out */
    {
        void* p1 = (void*)P1_BASE;
        (void)opt, (void)alias, (void)p2;
        block = kuKernelMemReserve(&p1, NAOMI_RAM_SIZE, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW);
        memset(&commit, 0, sizeof commit);
        commit.size = sizeof commit;
        if (block < 0 || p1 != (void*)P1_BASE ||
            (rc = kuKernelMemCommit(p1, NAOMI_RAM_SIZE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE, &commit)) < 0) {
            say("guest: main RAM at %08X: error %08X", P1_BASE, block < 0 ? block : rc);
            return 0;
        }
        memset((void*)P1_BASE, 0, NAOMI_RAM_SIZE);
        rc = kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT, on_data_abort, &old_abort, NULL);
        say("guest: main RAM at %08X, 0x0C addresses fixed on a fault (%08X)", P1_BASE, rc);
        return 1;
    }
#endif
    block = kuKernelAllocMemBlock("mvc2_ram", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, NAOMI_RAM_SIZE, &opt);
    if (block < 0) {
        say("vita: main RAM at %08X: error %08X (is kubridge 0.3 or later in ur0:tai/config.txt?)", P1_BASE, block);
        return 0;
    }
    alias = kuKernelMemReserve(&p2, NAOMI_RAM_SIZE, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW);
    if (alias < 0 || p2 != (void*)P2_BASE) {
        say("vita: the P2 mirror at %08X: error %08X", P2_BASE, alias);
        return 0;
    }
    memset(&commit, 0, sizeof commit);
    commit.size = sizeof commit;
    commit.attr = KU_KERNEL_MEM_COMMIT_ATTR_HAS_BASE;
    commit.baseBlock = block;
    commit.baseOffset = 0;
    rc = kuKernelMemCommit(p2, NAOMI_RAM_SIZE, KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE, &commit);
    if (rc < 0) {
        say("vita: the P2 mirror's pages: error %08X", rc);
        return 0;
    }
    memset((void*)P1_BASE, 0, NAOMI_RAM_SIZE);
    *(volatile uint32_t*)P1_BASE = 0x4D564332;
    if (*(volatile uint32_t*)P2_BASE != 0x4D564332) {
        say("vita: the P2 mirror is not the same memory");
        return 0;
    }
    *(volatile uint32_t*)P1_BASE = 0;
    {
        /* how fast each mirror reads (a texture's source is read from the game's RAM as it is loaded) */
        static const struct {
            const char* name;
            uintptr_t at;
        } where[2] = { { "P1", P1_BASE }, { "P2", P2_BASE } };
        void* heap = malloc(2 << 20);
        int w;
        for (w = 0; w < 3; w++) {
            const volatile uint32_t* q = w < 2 ? (const uint32_t*)(where[w].at + (4u << 20)) : (const uint32_t*)heap;
            uint64_t t0 = sceKernelGetProcessTimeWide(), us;
            uint32_t sum = 0;
            int i;
            if (q == NULL) {
                continue;
            }
            for (i = 0; i < (1 << 18); i += 4) {
                sum += q[i] + q[i + 1] + q[i + 2] + q[i + 3];
            }
            us = sceKernelGetProcessTimeWide() - t0;
            say("vita: reading 1 MB from %s: %.2f ms (%u MB/s)%s", w < 2 ? where[w].name : "the heap", us / 1000.0,
                us ? (unsigned)((1u << 20) / us) : 0, sum == 12345 ? "" : "");
            /* the next MB, prefetched 256 bytes ahead */
            q += 1 << 18;
            t0 = sceKernelGetProcessTimeWide();
            for (i = 0; i < (1 << 18); i += 8) {
                __builtin_prefetch((const void*)(q + i + 64));
                sum += q[i] + q[i + 1] + q[i + 2] + q[i + 3] + q[i + 4] + q[i + 5] + q[i + 6] + q[i + 7];
            }
            us = sceKernelGetProcessTimeWide() - t0;
            say("vita: reading 1 MB from %s, prefetched: %.2f ms (%u MB/s)%s", w < 2 ? where[w].name : "the heap",
                us / 1000.0, us ? (unsigned)((1u << 20) / us) : 0, sum == 12345 ? "" : "");
        }
        free(heap);
    }
    rc = kuKernelRegisterExceptionHandler(KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT, on_data_abort, &old_abort, NULL);
    say("vita: main RAM at %08X and %08X, 0x0C addresses fixed on a fault (%08X)", P1_BASE, P2_BASE, rc);
    return 1;
}

/*
 * env.txt takes only these (the settings menu, config_menu.c, writes them). The player's: ASPECT_RATIO, BORDERS
 * (ARTWORK or NONE: ORIGINAL's sides), CRT_FILTER (OFF or one of rd_vgl_crt_env's: the picture's CRT look), PRESET (STOCK, BALANCED or PERFORMANCE: the clocks), CONTROL_SCHEME (VITA, PS2 or GRIP), RIGHT_STICK (ON or OFF: the scheme's right stick), CONTROL_SCHEME2 (a PS TV's second DualShock's), BUTTON_MAP and BUTTON_MAP2 (each side's mapping, BUTTON CONFIG's: vita/pad_map.c), SECRET_FACTOR (UNLOCKED or
 * LOCKED), MODS (ON or OFF: read once as the game starts, dc_mods.c), REMATCH (ON or OFF: VERSUS' REMATCH, dc_mods.c), CONFIG_MENU (OFF: the menu only with SELECT held at the start), DEBUG_OPTIONS (0 or 1, 0 unless set: 0 turns off every
 * tool made for testing, for a players' build: the log, the overlay, the pictures, dumps and bursts and their SELECT
 * keys, the debug menu, the TTY and the watchdog). With DEBUG_OPTIONS=1 also the test runs' MVC2_STAGE, MVC2_BOSS and
 * MVC2_TEST, and the latency tests' MVC2_LATE_INPUT, MVC2_LATE_MARGIN and MVC2_SWAPCHAIN (rd_vgl.c). Any other line is noted in the log and left out: the program's own settings keep their defaults, and the
 * tools DEBUG_OPTIONS turns on are on with it (the software renderer's picture beside each capture)
 */
int vita_debug = 0;     /* the release's: off unless env.txt (or the settings menu) turns it on */
extern volatile int vita_prof_on;   /* vita_prof.c: on with DEBUG_OPTIONS (the debug menu's PROFILE THE GAME turns it off) */
static const char* const player_vars[] = { "ASPECT_RATIO", "BORDERS", "PRESET", "DEBUG_OPTIONS", "CONTROL_SCHEME",
                                            "RIGHT_STICK", "SECRET_FACTOR", "CONFIG_MENU", "CRT_FILTER",
                                            "CONTROL_SCHEME2", "BUTTON_MAP", "BUTTON_MAP2", "MODS",
                                            "REMATCH" };
static const char* const debug_vars[] = { "MVC2_STAGE", "MVC2_EXTRA", "MVC2_BOSS", "MVC2_TEST", "MVC2_PSTV",
                                           "MVC2_LATE_INPUT", "MVC2_LATE_MARGIN", "MVC2_SWAPCHAIN",   /* the input's latency tests (rd_vgl.c) */
#ifdef MVC2_PC_GUEST
                                           "MVC2_CONTROL",      /* the emulator's pictures, for the tests */
                                           "MVC2_SHOT", "MVC2_SHOT_SOFT", "MVC2_GPU_TL",    /* rd_soft's pictures of listed frames; models on the CPU */
                                           "MVC2_GUEST_REMATCH",    /* its answer to REMATCH (pc_guest.c, pc-guest/convidado.env) */
                                           "MVC2_SEAMS", "MVC2_WIDE_MIRROR", "MVC2_MIRROR_LOG",   /* the renderer's fixes, compared off and on */
#endif
};

static int listed_in(const char* name, const char* const* list, int n) {
    int i;
    for (i = 0; i < n; i++) {
        if (strcmp(name, list[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

/* MVC2_TEST=bits (testing only): 1 the computer's players at 1 vital, 2 the human's hyper gauge kept full, 4 a note of
   the computer's vital each second, 8 the human's vital kept full, 32 a Versus' side 2 knocked out, 64 the computer's Abyss played
   by host_test_cpu_pad's script */
static int test_flags = -1;
int vita_net_active(void);

int host_test_flags(void) {
    if (vita_net_active()) {
        return 0;   /* an AdHoc session: the game as it is, the same on both */
    }
    if (test_flags < 0) {
        test_flags = getenv("MVC2_TEST") != NULL ? atoi(getenv("MVC2_TEST")) : 0;
    }
    return test_flags;
}

/* MVC2_TEST 64: the computer's Abyss (first form) played by this script, his hyper stock kept (pl_team.c): a stand,
   then over and over a walk (back, forward, a longer one back, a longer forward) and his Erosion Cannon (the row of
   pillars, shl18_03.c), seen from each place; "test: Abyss's Erosion Cannon n" in the log at each. state: his act,
   routine_1 << 8, specials held << 16, attacks held << 17, stance << 20 (em_play.c). -1: the computer's own play */
int host_test_cpu_pad(int pl_type, int pl_dir, int state) {
    enum { FORWARD = 0x0800, BACK = 0x0400, KICKS = 0x0060, CANNON = -1 };
    static const struct { int pad, frames; } step[] = {
        { 0, 300 }, { CANNON, 0 }, { 0, 420 },
        { BACK, 900 }, { CANNON, 0 }, { 0, 420 },   /* his back to the wall: the row across the whole screen */
        { BACK, 120 }, { CANNON, 0 }, { 0, 420 },
        { FORWARD, 300 }, { CANNON, 0 }, { 0, 420 },
        { BACK, 420 }, { CANNON, 0 }, { 0, 420 },
        { FORWARD, 200 }, { CANNON, 0 }, { 0, 420 },
    };
    /* the computer's commands go by their numbers (pl_com.c): his pillars' (pl18_def.h's pl18_sp_pillar, 3) with the kicks */
    static const struct { int pad, frames; } cannon[] = { { (3 + 1) << 16 | KICKS, 4 } };
    static int at, f, k, n;
    int pad, lr;
    if (!(host_test_flags() & 64) || pl_type != 0x18) {
        return -1;
    }
    if (step[at].pad == CANNON) {
        if (k == 0 && f == 0) {
            say("test: Abyss's Erosion Cannon %d (act %d, routine %d, specials held %d, attacks held %d, stance %d)", ++n,
                state & 0xff, state >> 8 & 0xff, state >> 16 & 1, state >> 17 & 1, state >> 20 & 0xf);
        }
        pad = cannon[k].pad;
        if (++f >= cannon[k].frames) {
            f = 0;
            if (++k == (int)(sizeof cannon / sizeof cannon[0])) {
                k = 0;
                at = (at + 1) % (int)(sizeof step / sizeof step[0]);
            }
        }
    } else {
        pad = step[at].pad;
        if (++f >= step[at].frames) {
            f = 0;
            at = (at + 1) % (int)(sizeof step / sizeof step[0]);
        }
    }
    if (pad >> 16 && f != 1) {
        pad &= 0xffff;      /* the number on the command's first frame only */
    }
    lr = pad & (FORWARD | BACK);
    return pl_dir && lr ? pad ^ (FORWARD | BACK) : pad;   /* pl_sw_set turns the pad's sides to his own (pl_dir) */
}

/* the debug menu's switches over them */
void host_test_flags_set(int f) {
    test_flags = f;
}

/* a PlayStation TV (its model), or MVC2_PSTV=1 (testing only: its menus and schemes on a handheld) */
int vita_pstv(void) {
    static int pstv = -1;
    if (pstv < 0) {
        const char* v = getenv("MVC2_PSTV");
        pstv = v != NULL ? atoi(v) != 0 : sceKernelGetModelForCDialog() == 0x20000;    /* SCE_KERNEL_MODEL_VITATV */
        say("vita: model %08X: %s", (unsigned)sceKernelGetModelForCDialog(), pstv ? "a PlayStation TV" : "a PS Vita");
    }
    return pstv;
}

/* MVC2_BOSS=n (testing only): a side joining the arcade starts at its fight n (7: the last, Abyss) */
int host_first_stage(void) {
    const char* v = getenv("MVC2_BOSS");
    int n = v != NULL ? atoi(v) : 0;
    return n < 0 ? 0 : n > 7 ? 7 : n;
}

/* PRESET (env.txt): STOCK (the Vita's own: ARM 333, bus 166, GPU 166, crossbar 111 MHz), BALANCED (a handheld's
   default: the GPU at 222) or PERFORMANCE (ARM 444, bus 222, GPU 222, crossbar 166: more heat and battery). At the start, and again
   when the settings menu closes */
void vita_clocks_apply(void) {
    /* unset: PERFORMANCE on a PS TV (no battery to spare), else BALANCED */
    const char* p = getenv("PRESET") != NULL ? getenv("PRESET") : vita_pstv() ? "PERFORMANCE" : NULL;
    if (p != NULL && strcasecmp(p, "STOCK") == 0) {
        scePowerSetArmClockFrequency(333);
        scePowerSetBusClockFrequency(166);
        scePowerSetGpuClockFrequency(166);
        scePowerSetGpuXbarClockFrequency(111);
    } else if (p != NULL && strcasecmp(p, "PERFORMANCE") == 0) {
        scePowerSetArmClockFrequency(444);
        scePowerSetBusClockFrequency(222);
        scePowerSetGpuClockFrequency(222);
        scePowerSetGpuXbarClockFrequency(166);
    } else {
        /* the GPU at 222 (ARM, bus and crossbar the Vita's own): Abyss's triple hyper finish, its screen of large
           translucent layers, kept the GPU past a frame's 16.7 ms at 166 (the swap waited up to 20 ms for it) */
        scePowerSetArmClockFrequency(333);
        scePowerSetBusClockFrequency(166);
        scePowerSetGpuClockFrequency(222);
        scePowerSetGpuXbarClockFrequency(111);
    }
    say("vita: preset %s: clocks ARM %d, bus %d, GPU %d, crossbar %d MHz", p != NULL ? p : "BALANCED",
        scePowerGetArmClockFrequency(),
        scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
}

void rd_vgl_debug_on(void) __attribute__((weak));   /* rd_vgl.c */

/* env.txt's lines as read at the start: DEBUG_OPTIONS turned on later (the settings menu) takes the test runs' too */
static char names[32][64], values[32][128];
static int env_n, env_from_new;

/* env.txt's lines as read at the start (config_menu.c's rewrite keeps the test runs' MVC2_ ones: nothing read from
   the card on the game's thread then) */
int vita_env_boot_line(int i, const char** name, const char** value) {
    if (i < 0 || i >= env_n) {
        return 0;
    }
    *name = names[i], *value = values[i];
    return 1;
}

/* DEBUG_OPTIONS's tools that start once: the log (and stderr's file), the software picture beside each capture */
static void debug_tools_on(void) {
    setenv("MVC2_SHOT_SOFT", "1", 1);   /* each capture with the software renderer's picture of its frame */
    if (log_fd < 0) {
        /* the last run's log kept beside this one's (mvc2_prev.log): a session's not lost to the next start. At the
           boot, before the game: two directory changes */
        sceIoRemove(VITA_DATA_DIR "mvc2_prev.log");
        sceIoRename(VITA_DATA_DIR "mvc2.log", VITA_DATA_DIR "mvc2_prev.log");
        log_fd = sceIoOpen(VITA_DATA_DIR "mvc2.log", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        /* what the front end writes to stderr itself (SDL's errors) */
        if (freopen(VITA_DATA_DIR "stderr.txt", "w", stderr) != NULL) {
            setvbuf(stderr, NULL, _IONBF, 0);
        }
    }
    if (log_sema < 0) {
        log_start();
    }
    log_off = 0;
}

/* DEBUG_OPTIONS changed while running (the settings menu, before the game): the tools on or off from now on */
void vita_debug_set(int on) {
    int i;
    on = on != 0;
    if (on == vita_debug) {
        return;
    }
    if (on) {
        vita_debug = 1;
        vita_prof_on = 1;
        debug_tools_on();
        for (i = 0; i < env_n; i++) {
            if (listed_in(names[i], debug_vars, (int)(sizeof debug_vars / sizeof debug_vars[0]))) {
                setenv(names[i], values[i], 1);
            }
        }
        say_built();
        say("vita: DEBUG_OPTIONS turned on by the settings menu");
        if (rd_vgl_debug_on) {
            rd_vgl_debug_on();
        }
    } else {
        say("vita: DEBUG_OPTIONS turned off by the settings menu: no more log");
        vita_debug = 0;
        vita_prof_on = 0;
        log_off = 1;
        unsetenv("MVC2_SHOT_SOFT");
    }
}

void vita_early_init(void) {
    SceKernelFreeMemorySizeInfo mem = { sizeof mem };
    static char env_lines[32][128];
    int nenv = 0, i;
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/mvc_2", 0777);
    /* env.txt's NAME=value lines (a Vita app has no command line): the listed ones as environment variables. Read
       before the log, which DEBUG_OPTIONS may turn off */
    static char env_left[32][128];
    int nleft = 0;
    {
        FILE* f = fopen(VITA_DATA_DIR "env.txt", "r");
        char line[512];
        int n = 0;
        if (f == NULL) {
            /* no env.txt but a whole env.txt.new: the game closed while the last one was put in place (written whole,
               the old removed, not yet renamed); without this the start took the defaults: GAME SETUP shown again,
               MODS OFF */
            struct stat st;
            if (stat(VITA_DATA_DIR "env.txt.new", &st) == 0 && st.st_size > 0) {
                if (rename(VITA_DATA_DIR "env.txt.new", VITA_DATA_DIR "env.txt") == 0) {
                    f = fopen(VITA_DATA_DIR "env.txt", "r");
                } else {
                    f = fopen(VITA_DATA_DIR "env.txt.new", "r");
                }
                env_from_new = 1;
            }
        }
        while (f != NULL && fgets(line, sizeof line, f) != NULL && n < 32) {
            char* eq = strchr(line, '=');
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] != '#' && eq != NULL) {
                *eq = 0;
                snprintf(names[n], sizeof names[0], "%s", line);
                snprintf(values[n], sizeof values[0], "%s", eq + 1);
                n++;
            }
        }
        if (f != NULL) {
            fclose(f);
        }
        env_n = n;
        for (i = 0; i < n; i++) {
            if (strcmp(names[i], "DEBUG_OPTIONS") == 0) {
                vita_debug = atoi(values[i]) != 0;
            }
        }
        vita_prof_on = vita_debug;  /* the "prof:" lines in every debug log, not only when the menu turned them on */
        for (i = 0; i < n; i++) {
            int take = listed_in(names[i], player_vars, (int)(sizeof player_vars / sizeof player_vars[0])) ||
                       (vita_debug && listed_in(names[i], debug_vars, (int)(sizeof debug_vars / sizeof debug_vars[0])));
            if (take) {
                setenv(names[i], values[i], 1);
                if (nenv < 32) {
                    snprintf(env_lines[nenv++], sizeof env_lines[0], "%s=%s", names[i], values[i]);
                }
            } else if (nleft < 32) {
                snprintf(env_left[nleft++], sizeof env_left[0], "%s=%s", names[i], values[i]);
            }
        }
    }
    if (!vita_debug) {
        log_off = 1;
    } else {
        debug_tools_on();
    }
    say_built();
    if (env_from_new) {
        host_log("vita: env.txt was missing, its last write whole in env.txt.new: taken");
    }
#ifdef MVC2_VITA3K
    console_floats();
#endif
    for (i = 0; i < nenv; i++) {
        say("vita: env.txt: %s", env_lines[i]);
    }
    for (i = 0; i < nleft; i++) {
        say("vita: env.txt: %s left out (not one env.txt takes)", env_left[i]);
    }
    /* MVC2_RENDERER=soft: the software renderer at 320 by 240 with the nearest texel (about three times faster
       than exact) */
    if (getenv("MVC2_RENDERER") != NULL && strcmp(getenv("MVC2_RENDERER"), "soft") == 0) {
        setenv("MVC2_RDQUALITY", "fast+half", 0);
    }
    /* MVC2_TEX_SKIP: a slot loaded again in a frame from the same address, its source's sample the same (nl_tex.c's
       sample_of), not hashed whole again. Off, a fight's load frames hashed up to 43 MB (130 ms) of repeats */
    setenv("MVC2_TEX_SKIP", "1", 0);
    tty_on = getenv("MVC2_TTY") != NULL && atoi(getenv("MVC2_TTY")) != 0;
    say("vita: renderer %s, soft picture %s, texture skip %s", getenv("MVC2_RENDERER") ? getenv("MVC2_RENDERER") : "gpu",
        getenv("MVC2_RDQUALITY") ? getenv("MVC2_RDQUALITY") : "exact", getenv("MVC2_TEX_SKIP") ? getenv("MVC2_TEX_SKIP") : "0");
    vita_clocks_apply();
    sceKernelGetFreeMemorySize(&mem);
    say("vita: free memory: user %d KB, CDRAM %d KB, phycont %d KB", mem.size_user >> 10, mem.size_cdram >> 10,
        mem.size_phycont >> 10);
    {
        /* the heap's own block, and the most it hands out in one piece now */
        void* probe = malloc(16);
        SceKernelMemBlockInfo bi;
        SceUID hb = probe != NULL ? sceKernelFindMemBlockByAddr(probe, 0) : -1;
        size_t most = 0, step;
        memset(&bi, 0, sizeof bi);
        bi.size = sizeof bi;
        if (hb >= 0) {
            sceKernelGetMemBlockInfoByAddr(probe, &bi);
        }
        for (step = (size_t)128 << 20; step >= ((size_t)1 << 20); step >>= 1) {
            void* q = malloc(most + step);
            if (q != NULL) {
                free(q);
                most += step;
            }
        }
        say("vita: heap block %08X at %p, %u KB; the most malloc gives in one piece at start: %u KB", hb, bi.mappedBase,
            (unsigned)(bi.mappedSize >> 10), (unsigned)(most >> 10));
        free(probe);
    }
}
