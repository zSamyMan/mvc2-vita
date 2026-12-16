/*
 * vita_file.c  The card's files with as few requests as can be. On a large, slow memory card each request (an open,
 * a stat, a read, a close) took 50 to 800 ms while others were under way, and the console's log showed:
 *   - newlib's fopen asking sceIoGetstat before sceIoOpen: two requests an open;
 *   - a buffered fread of a whole file cut into 1 KB requests (the menus' font: 48 of them, 20 s; _index.bin's 19);
 *   - env.txt and the memory card's file written on the game's thread: 2.5 to 5.6 s held up each time.
 * So: opens with sceIoOpen alone, a file whole in one read, and the writes on a thread of their own, the game's own
 * card accesses first (dc_gd.c's giving way).
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>

#include "vita_file.h"

void host_log(const char* fmt, ...);
void dc_gd_bg_wait(void) __attribute__((weak));

/* ---- reading ---- */

typedef struct {
    SceUID fd;
} COOKIE;

static ssize_t ck_read(void* c, char* buf, size_t n) {
    size_t done = 0;
    while (done < n) {
        int got = sceIoRead(((COOKIE*)c)->fd, buf + done, (SceSize)(n - done));
        if (got <= 0) {
            break;
        }
        done += (size_t)got;
    }
    return (ssize_t)done;
}

#ifdef __LARGE64_FILES
static int ck_seek(void* c, _off64_t* off, int whence) {
#else
static int ck_seek(void* c, off_t* off, int whence) {
#endif
    SceOff r = sceIoLseek(((COOKIE*)c)->fd, (SceOff)*off,
                          whence == SEEK_END ? SCE_SEEK_END : whence == SEEK_CUR ? SCE_SEEK_CUR : SCE_SEEK_SET);
    if (r < 0) {
        return -1;
    }
    *off = r;
    return 0;
}

static int ck_close(void* c) {
    int r = sceIoClose(((COOKIE*)c)->fd);
    free(c);
    return r < 0 ? -1 : 0;
}

FILE* vita_fopen_read(const char* path) {
    cookie_io_functions_t io = { ck_read, NULL, ck_seek, ck_close };
    COOKIE* c;
    FILE* f;
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) {
        return NULL;
    }
    if ((c = malloc(sizeof *c)) == NULL) {
        sceIoClose(fd);
        return NULL;
    }
    c->fd = fd;
    if ((f = fopencookie(c, "rb", io)) == NULL) {
        sceIoClose(fd);
        free(c);
        return NULL;
    }
    setvbuf(f, NULL, _IONBF, 0);
    return f;
}

/* the open file's size (sceIoLseek asks the card nothing), or -1 */
static SceOff fd_size(SceUID fd) {
    SceOff size = sceIoLseek(fd, 0, SCE_SEEK_END);
    if (size < 0 || sceIoLseek(fd, 0, SCE_SEEK_SET) != 0) {
        return -1;
    }
    return size;
}

static int read_all(SceUID fd, uint8_t* d, size_t n) {
    size_t done = 0;
    while (done < n) {
        int got = sceIoRead(fd, d + done, (SceSize)(n - done));
        if (got <= 0) {
            return 0;
        }
        done += (size_t)got;
    }
    return 1;
}

uint8_t* vita_read_whole(const char* path, size_t* n) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    SceOff size;
    uint8_t* d = NULL;
    if (fd < 0) {
        return NULL;
    }
    size = fd_size(fd);
    if (size > 0 && size < (SceOff)(256u << 20) && (d = malloc((size_t)size)) != NULL) {
        if (read_all(fd, d, (size_t)size)) {
            *n = (size_t)size;
        } else {
            free(d);
            d = NULL;
        }
    }
    sceIoClose(fd);
    return d;
}

int vita_read_into(const char* path, void* buf, size_t n) {
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    int ok;
    if (fd < 0) {
        return 0;
    }
    ok = read_all(fd, buf, n);
    sceIoClose(fd);
    return ok;
}

/* ---- the writes, later ---- */

#define LATER_MOST 6
static struct {
    char path[128];
    uint8_t* data;      /* the bytes waiting (NULL: nothing waits) */
    size_t len;
    int atomic;
    int writing;        /* the thread has the slot's last bytes on the card now */
} later[LATER_MOST];
static volatile int later_lock;
static SceUID later_sema = -1, later_th = -1;
static volatile unsigned later_asked, later_done;

static void lock(void) {
    while (__sync_lock_test_and_set(&later_lock, 1)) {
        sceKernelDelayThread(100);
    }
}

static void unlock(void) {
    __sync_lock_release(&later_lock);
}

static int write_file(const char* path, const uint8_t* d, size_t n) {
    SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    size_t done = 0;
    if (fd < 0) {
        return 0;
    }
    while (done < n) {
        int put = sceIoWrite(fd, d + done, (SceSize)(n - done));
        if (put <= 0) {
            break;
        }
        done += (size_t)put;
    }
    return sceIoClose(fd) >= 0 && done == n;
}

static void write_now(const char* path, const uint8_t* d, size_t n, int atomic) {
    uint64_t t0 = sceKernelGetProcessTimeWide();
    char tmp[136];
    int ok;
    if (dc_gd_bg_wait) {
        dc_gd_bg_wait();    /* the game's opens and reads first */
    }
    if (!atomic) {
        ok = write_file(path, d, n);
    } else {
        /* path.new whole and closed first, then newlib's rename (both paths made real, the old file removed, then
           sceIoRename: the way the console's saves were always put in place). Cut short between the two (the game
           closed), path.new is whole: dc_vmu.c's load takes it */
        snprintf(tmp, sizeof tmp, "%s.new", path);
        ok = write_file(tmp, d, n);
        if (ok) {
            ok = rename(tmp, path) == 0;
        }
    }
    host_log("file: %s %s, %u KB in %.0f ms (the card writer's thread)", path, ok ? "written" : "NOT written",
             (unsigned)(n >> 10), (sceKernelGetProcessTimeWide() - t0) / 1000.0);
}

static int later_main(SceSize args, void* argp) {
    (void)args, (void)argp;
    for (;;) {
        int i, any = 0;
        unsigned seen;
        sceKernelWaitSema(later_sema, 1, NULL);
        seen = later_asked;     /* a later request signals again: its write is the next pass's */
        __sync_synchronize();
        do {
            any = 0;
            for (i = 0; i < LATER_MOST; i++) {
                uint8_t* d;
                size_t n;
                int atomic;
                char path[128];
                lock();
                d = later[i].data;
                n = later[i].len;
                atomic = later[i].atomic;
                if (d != NULL) {
                    later[i].data = NULL;
                    later[i].writing = 1;
                    snprintf(path, sizeof path, "%s", later[i].path);
                }
                unlock();
                if (d == NULL) {
                    continue;
                }
                any = 1;
                write_now(path, d, n, atomic);
                free(d);
                lock();
                later[i].writing = 0;
                if (later[i].data == NULL) {
                    later[i].path[0] = 0;      /* the slot free again */
                }
                unlock();
            }
        } while (any);
        __sync_synchronize();
        later_done = seen;
    }
    return 0;
}

static int later_start(void) {
    if (later_th >= 0) {
        return 1;
    }
    later_sema = sceKernelCreateSema("card_writes", 0, 0, 1 << 20, NULL);
    if (later_sema < 0) {
        return 0;
    }
    later_th = sceKernelCreateThread("card_writer", later_main, 190, 16 * 1024, 0, 0, NULL);
    if (later_th < 0 || sceKernelStartThread(later_th, 0, NULL) < 0) {
        host_log("file: no thread for the card's writes (%08X): written on the caller's", later_th);
        if (later_th >= 0) {
            sceKernelDeleteThread(later_th);
        }
        later_th = -1;
        return 0;
    }
    return 1;
}

void vita_write_later(const char* path, const void* data, size_t len, int atomic) {
    uint8_t* d = malloc(len > 0 ? len : 1);
    if (d == NULL) {
        write_now(path, data, len, atomic);
        return;
    }
    memcpy(d, data, len);
    vita_write_later_own(path, d, len, atomic);
}

void vita_write_later_own(const char* path, void* data, size_t len, int atomic) {
    uint8_t* d = data;
    int i, at = -1;
    static volatile int starting;
    if (strlen(path) >= sizeof later[0].path) {
        write_now(path, d, len, atomic);
        free(d);
        return;
    }
    while (__sync_lock_test_and_set(&starting, 1)) {
        sceKernelDelayThread(100);
    }
    i = later_start();
    __sync_lock_release(&starting);
    if (!i) {
        write_now(path, d, len, atomic);
        free(d);
        return;
    }
    lock();
    for (i = 0; i < LATER_MOST && at < 0; i++) {
        if (strcmp(later[i].path, path) == 0) {
            at = i;     /* the same file: these bytes in place of the ones waiting */
        }
    }
    for (i = 0; i < LATER_MOST && at < 0; i++) {
        if (later[i].path[0] == 0) {
            at = i;
        }
    }
    if (at >= 0) {
        free(later[at].data);
        snprintf(later[at].path, sizeof later[0].path, "%s", path);
        later[at].data = d;
        later[at].len = len;
        later[at].atomic = atomic;
        later_asked++;
    }
    unlock();
    if (at < 0) {
        write_now(path, d, len, atomic);    /* every slot taken (never seen): here */
        free(d);
        return;
    }
    sceKernelSignalSema(later_sema, 1);
}

int vita_write_pending(const char* path) {
    int i, r = 0;
    lock();
    for (i = 0; i < LATER_MOST; i++) {
        r |= strcmp(later[i].path, path) == 0 && (later[i].data != NULL || later[i].writing);
    }
    unlock();
    return r;
}

void vita_write_flush(void) {
    unsigned want = later_asked;
    while (later_th >= 0 && (int)(later_done - want) < 0) {
        sceKernelDelayThread(2000);
    }
}
