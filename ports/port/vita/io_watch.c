/*
 * io_watch.c  The card's slow calls, as they happen (the linker's --wrap of the sceIo calls: the port's own, SDL's and
 * newlib's under fopen, fread, fwrite, remove and rename). Each call that takes IO_SLOW_US or longer is noted in the
 * log with its thread, its file and its size; and a watcher notes what was on the card while the game held its
 * frames IO_HELD_US or longer (the stutters: a write or an open the game waited behind, or nothing on the card).
 * The log's own writes are timed but never noted as they come (their lines would be more writes): the slowest is in
 * the watcher's notes.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>

void host_log(const char* fmt, ...);

#define IO_SLOW_US 40000u
#define IO_HELD_US 250000u
#define SLOTS 24
#define FDS 64

/* the calls on the card now, a thread's each */
static struct {
    volatile SceUID th;
    volatile uint64_t t0;
    const char* volatile op;
    char path[56];
    volatile unsigned bytes;
} slot[SLOTS];

/* the open files' names, for the calls that have only the file's number */
static struct {
    volatile SceUID fd;
    char path[56];
} fds[FDS];

static SceUID quiet_th = -1;        /* the log's writer */
static volatile uint32_t quiet_worst_us;
static volatile uint64_t last_frame_us;
static volatile unsigned frames;

static uint64_t now_us(void) {
    return sceKernelGetProcessTimeWide();
}

/* a name's last 55 characters (the folders before them dropped) */
static void name_put(char* out, const char* path) {
    size_t n = path != NULL ? strlen(path) : 0;
    snprintf(out, 56, "%s", n > 55 ? path + n - 55 : (path != NULL ? path : "?"));
}

static void fd_named(SceUID fd, const char* path) {
    int i;
    if (fd < 0) {
        return;
    }
    for (i = 0; i < FDS; i++) {
        if (fds[i].fd == 0 && __sync_bool_compare_and_swap(&fds[i].fd, 0, fd)) {
            name_put(fds[i].path, path);
            return;
        }
    }
}

static const char* fd_name(SceUID fd) {
    int i;
    for (i = 0; i < FDS; i++) {
        if (fds[i].fd == fd) {
            return fds[i].path;
        }
    }
    return "?";
}

static void fd_gone(SceUID fd) {
    int i;
    for (i = 0; i < FDS; i++) {
        if (fds[i].fd == fd) {
            fds[i].fd = 0;
        }
    }
}

static int begin(const char* op, const char* path, unsigned bytes) {
    SceUID th = sceKernelGetThreadId();
    int i;
    for (i = 0; i < SLOTS; i++) {
        if (slot[i].th == 0 && __sync_bool_compare_and_swap(&slot[i].th, 0, th)) {
            slot[i].op = op;
            name_put(slot[i].path, path);
            slot[i].bytes = bytes;
            __sync_synchronize();
            slot[i].t0 = now_us();
            return i;
        }
    }
    return -1;
}

static const char* thread_name(SceUID th, char* buf) {
    SceKernelThreadInfo info;
    memset(&info, 0, sizeof info);
    info.size = sizeof info;
    if (sceKernelGetThreadInfo(th, &info) < 0) {
        snprintf(buf, 32, "%08X", (unsigned)th);
    } else {
        snprintf(buf, 32, "%s", info.name);
    }
    return buf;
}

static void end(int i) {
    uint64_t dt;
    if (i < 0) {
        return;
    }
    dt = now_us() - slot[i].t0;
    if (slot[i].th == quiet_th) {
        if (dt > quiet_worst_us) {
            quiet_worst_us = (uint32_t)dt;
        }
    } else if (dt >= IO_SLOW_US) {
        char name[32];
        host_log("io: %s %s %s%s%u KB, %.1f ms", thread_name(slot[i].th, name), slot[i].op, slot[i].path,
                 slot[i].bytes ? ", " : " ", slot[i].bytes ? slot[i].bytes >> 10 : 0, dt / 1000.0);
    }
    slot[i].t0 = 0;
    __sync_synchronize();
    slot[i].th = 0;
}

/* ---- the calls ---- */

SceUID __real_sceIoOpen(const char* file, int flags, SceMode mode);
int __real_sceIoClose(SceUID fd);
SceSSize __real_sceIoRead(SceUID fd, void* buf, SceSize n);
SceSSize __real_sceIoWrite(SceUID fd, const void* buf, SceSize n);
SceSSize __real_sceIoPread(SceUID fd, void* buf, SceSize n, SceOff at);
SceSSize __real_sceIoPwrite(SceUID fd, const void* buf, SceSize n, SceOff at);
int __real_sceIoRemove(const char* file);
int __real_sceIoRename(const char* from, const char* to);
int __real_sceIoGetstat(const char* file, SceIoStat* st);
SceUID __real_sceIoDopen(const char* dir);
int __real_sceIoMkdir(const char* dir, SceMode mode);
int __real_sceIoSyncByFd(SceUID fd, int flag);

SceUID __wrap_sceIoOpen(const char* file, int flags, SceMode mode) {
    int s = begin(flags & (SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC | SCE_O_APPEND) ? "open to write" : "open", file, 0);
    SceUID fd = __real_sceIoOpen(file, flags, mode);
    end(s);
    fd_named(fd, file);
    return fd;
}

int __wrap_sceIoClose(SceUID fd) {
    int s = begin("close", fd_name(fd), 0), r;
    r = __real_sceIoClose(fd);
    end(s);
    fd_gone(fd);
    return r;
}

SceSSize __wrap_sceIoRead(SceUID fd, void* buf, SceSize n) {
    int s = begin("read", fd_name(fd), n);
    SceSSize r = __real_sceIoRead(fd, buf, n);
    end(s);
    return r;
}

SceSSize __wrap_sceIoWrite(SceUID fd, const void* buf, SceSize n) {
    int s = begin("write", fd_name(fd), n);
    SceSSize r = __real_sceIoWrite(fd, buf, n);
    end(s);
    return r;
}

SceSSize __wrap_sceIoPread(SceUID fd, void* buf, SceSize n, SceOff at) {
    int s = begin("read", fd_name(fd), n);
    SceSSize r = __real_sceIoPread(fd, buf, n, at);
    end(s);
    return r;
}

SceSSize __wrap_sceIoPwrite(SceUID fd, const void* buf, SceSize n, SceOff at) {
    int s = begin("write", fd_name(fd), n);
    SceSSize r = __real_sceIoPwrite(fd, buf, n, at);
    end(s);
    return r;
}

int __wrap_sceIoRemove(const char* file) {
    int s = begin("remove", file, 0), r;
    r = __real_sceIoRemove(file);
    end(s);
    return r;
}

int __wrap_sceIoRename(const char* from, const char* to) {
    int s = begin("rename", to, 0), r;
    r = __real_sceIoRename(from, to);
    end(s);
    return r;
}

int __wrap_sceIoGetstat(const char* file, SceIoStat* st) {
    int s = begin("stat", file, 0), r;
    r = __real_sceIoGetstat(file, st);
    end(s);
    return r;
}

SceUID __wrap_sceIoDopen(const char* dir) {
    int s = begin("open folder", dir, 0);
    SceUID r = __real_sceIoDopen(dir);
    end(s);
    return r;
}

int __wrap_sceIoMkdir(const char* dir, SceMode mode) {
    int s = begin("make folder", dir, 0), r;
    r = __real_sceIoMkdir(dir, mode);
    end(s);
    return r;
}

int __wrap_sceIoSyncByFd(SceUID fd, int flag) {
    int s = begin("sync", fd_name(fd), 0), r;
    r = __real_sceIoSyncByFd(fd, flag);
    end(s);
    return r;
}

/* ---- the watcher ---- */

/* the game's frame given (rd_vgl_present) */
void io_watch_frame(void) {
    last_frame_us = now_us();
    frames++;
}

/* the log's writer: its writes timed, never noted as they come */
void io_watch_quiet(SceUID th) {
    quiet_th = th;
}

static int watch_main(SceSize args, void* argp) {
    unsigned held_at = 0;
    uint64_t held_from = 0;
    (void)args, (void)argp;
    for (;;) {
        uint64_t now = now_us(), last = last_frame_us;
        unsigned f = frames;
        sceKernelDelayThread(50000);
        if (last == 0) {
            continue;
        }
        if (held_from == 0 && f == frames && now - last >= IO_HELD_US) {
            /* held: what is on the card now (a frame went by between the reads: not held) */
            char line[700], name[32];
            int i, k;
            held_from = last;
            held_at = f;
            k = snprintf(line, sizeof line, "io: the game held %.0f ms at its frame %u; on the card:", (now - last) / 1000.0,
                         f);
            for (i = 0; i < SLOTS && k < (int)sizeof line - 1; i++) {
                SceUID th = slot[i].th;
                uint64_t t0 = slot[i].t0;
                if (th != 0 && t0 != 0 && now > t0) {
                    k += snprintf(line + k, sizeof line - k, " [%s %s %s, %.0f ms]", thread_name(th, name), slot[i].op,
                                  slot[i].path, (now - t0) / 1000.0);
                }
            }
            if (k < (int)sizeof line - 1) {
                snprintf(line + k, sizeof line - k, " (the log's slowest write so far %.0f ms)", quiet_worst_us / 1000.0);
            }
            host_log("%s", line);
        } else if (held_from != 0 && frames != held_at) {
            host_log("io: the game went on after %.0f ms", (last_frame_us - held_from) / 1000.0);
            held_from = 0;
        }
    }
    return 0;
}

void io_watch_start(void) {
    SceUID th = sceKernelCreateThread("io_watch", watch_main, 191, 16 * 1024, 0, 0, NULL);
    if (th >= 0) {
        sceKernelStartThread(th, 0, NULL);
    }
}
