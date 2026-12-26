/*
 * mvc2_extract: the PS Vita port's disc unpacking, on a computer. The USA Dreamcast disc's image (.chd, .gdi with its
 * tracks, .cue with its .bins, .iso, or track 3 alone) unpacked into a "disc" folder, the same files the console makes
 * at its first start (the root's files in 32 subfolders by a hash of the name), to copy whole to ux0:data/mvc_2/disc. The
 * image is left as it is.
 *
 *   mvc2_extract IMAGE_OR_FOLDER [OUTPUT_FOLDER]
 *
 * IMAGE_OR_FOLDER: the folder the image is in, or the image itself. OUTPUT_FOLDER: where the files go ("disc" beside
 * the image by default).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <stdarg.h>
#include "naomi_host.h"

/* the port's log, here the terminal */
void host_log(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    va_end(a);
    fputc('\n', stderr);
}

/* the USA disc is told by a few of its files and their sizes (as the port's dc_gd.c checks them) */
static const struct {
    const char* name;
    long size;
} disc_files[] = {
    { "1ST_READ.BIN", 1809817 }, { "AICADRV.BIN", 59264 },   { "FONT.BIN", 73792 },     { "SELTEX.BIN", 1591990 },
    { "PL00_DAT.BIN", 557408 },  { "PL3A_DAT.BIN", 464448 }, { "STG00POL.BIN", 173976 }, { "ADX_SELC.BIN", 417792 },
};

static void progress(uint32_t done, uint32_t total) {
    static int shown = -1;
    int pct = total > 0 ? (int)((uint64_t)done * 100 / total) : 0;
    if (pct != shown) {
        shown = pct;
        printf("\r  %3d%%  (%u of %u KB)", pct, (unsigned)done, (unsigned)total);
        fflush(stdout);
    }
}

static int is_dir(const char* p) {
    struct stat st;
    return stat(p, &st) == 0 && (st.st_mode & S_IFMT) == S_IFDIR;
}

static int unpack(int argc, char** argv) {
    char dir[2048], out[2048];
    const char *err, *image;
    size_t i;
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "Marvel vs. Capcom 2 (PS Vita port): disc unpacker\n\n"
                        "usage: %s IMAGE_OR_FOLDER [OUTPUT_FOLDER]\n\n"
                        "  IMAGE_OR_FOLDER  the USA Dreamcast disc's image (.chd, .gdi, .cue, .iso), or its folder\n"
                        "  OUTPUT_FOLDER    where the files go (default: \"disc\" beside the image)\n\n"
                        "Then copy the OUTPUT_FOLDER's files to ux0:data/mvc_2/disc on the Vita.\n",
                argv[0]);
        return 2;
    }
    snprintf(dir, sizeof dir, "%s", argv[1]);
    if (!is_dir(dir)) {     /* the image itself: its folder */
        char* slash = strrchr(dir, '/');
        char* back = strrchr(dir, '\\');
        if (back != NULL && (slash == NULL || back > slash)) {
            slash = back;
        }
        if (slash != NULL) {
            *slash = 0;
        } else {
            snprintf(dir, sizeof dir, ".");
        }
    }
    image = dc_image_find(dir);
    if (image == NULL) {
        fprintf(stderr, "No disc image (.chd, .gdi, .cue, .iso) in %s\n", dir);
        return 1;
    }
    if (argc == 3) {
        snprintf(out, sizeof out, "%s", argv[2]);
    } else {
        snprintf(out, sizeof out, "%s/disc", dir);
    }
    printf("Unpacking %s/%s\n     into %s\n", dir, image, out);
    err = dc_image_unpack_to(dir, out, progress);
    printf("\n");
    if (err != NULL) {
        fprintf(stderr, "Could not unpack the image: %s\n", err);
        return 1;
    }
    for (i = 0; i < sizeof disc_files / sizeof disc_files[0]; i++) {
        char path[2400];
        struct stat st;
        dc_disc_path(path, sizeof path, out, disc_files[i].name, 1);
        if (stat(path, &st) != 0 || st.st_size != disc_files[i].size) {
            fprintf(stderr, "Unpacked, but %s is missing or the wrong size: is this the USA Dreamcast disc?\n",
                    disc_files[i].name);
            return 1;
        }
    }
    printf("Done. Copy everything in %s (its subfolders too) to ux0:data/mvc_2/disc on the Vita.\n", out);
    return 0;
}

/* on Windows, an image dropped on the program opens a console that closes with it: kept open until Enter */
int main(int argc, char** argv) {
    int rc = unpack(argc, argv);
#ifdef _WIN32
    printf("\nPress Enter to close.");
    fflush(stdout);
    (void)getchar();
#endif
    return rc;
}
