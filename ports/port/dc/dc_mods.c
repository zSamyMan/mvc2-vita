/*
 * dc_mods.c  The mods (ports/MODS.md): with MODS = ON as the game starts, the files in the mods folder (beside the
 * disc's: ux0:/data/mvc_2/mods) take the place of the disc's, read by dc_gd.c in their stead.
 *
 * The folder is listed once, as the disc is opened (the start's thread, behind the boot screen; never the game's), its
 * files loose or in folders one level down (as the disc's own DPTEX/...). Refused, the disc's file used, and said in
 * the log: the programs (1ST_READ.BIN, IP.BIN, the characters' S_PL*.BIN: the port runs its own, compiled), PALTEX.BIN
 * (read only by a mod's program), and the files larger than the room the game reads them to (load.h's places).
 * A change of MODS takes effect at the next start: what the game reads stays the same while it runs.
 *
 * Also the host's side of mods_hooks.h: the switch as the game started, and the REMATCH's state.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>
#include <sys/stat.h>
#ifdef __vita__
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#else
#include <dirent.h>
#endif

#include "naomi_host.h"
#include "mods_hooks.h"

#define MODS_MOST 1024
#define NAME_MOST 24

typedef struct {
    char name[NAME_MOST];   /* the disc's name, upper case */
    char* path;
    uint32_t size;
} MOD_FILE;

static MOD_FILE* mods;
static int nmods, mods_state = -1;
static char mods_dir[1024];
static HOST_REMATCH rematch;

/* the largest each file can be: the room before what the game keeps next to it (load.h) */
static uint32_t room_for(const char* n) {
    size_t len = strlen(n);
    if (strcmp(n, "SELSTG.BIN") == 0) {
        return 0x0CD6F000u - 0x0CCF8000u;           /* packed at 0x0ccf8000, DM00_TEX_ADRS next */
    }
    if (len == 12 && strncmp(n, "STG", 3) == 0 && strcmp(n + 5, "TEX.BIN") == 0) {
        return 0x0CDA0000u - 0x0CC00000u;           /* TEX_ADRS to EFKY_TEX2_ADRS */
    }
    if (len == 12 && strncmp(n, "STG", 3) == 0 && strcmp(n + 5, "POL.BIN") == 0) {
        return 0x0CED0000u - 0x0CEA0000u;           /* STG_OBJ_ADRS to EFKY_OBJ_ADRS */
    }
    return 0xFFFFFFFFu;
}

/* why a file is not taken, or NULL */
static const char* refused(const char* n, uint32_t size) {
    if (strcmp(n, "1ST_READ.BIN") == 0 || strcmp(n, "IP.BIN") == 0) {
        return "a program: the port runs its own";
    }
    if (strncmp(n, "S_PL", 4) == 0) {
        return "a character's program: the port runs its own";
    }
    if (strcmp(n, "PALTEX.BIN") == 0) {
        return "read only by a mod's program";
    }
    if (size == 0) {
        return "empty";
    }
    if (size > room_for(n)) {
        return "larger than the room the game reads it to";
    }
    return NULL;
}

static int by_name(const void* a, const void* b) {
    return strcmp(((const MOD_FILE*)a)->name, ((const MOD_FILE*)b)->name);
}

static int told;
static void add(const char* dir, const char* entry, uint32_t size) {
    char n[NAME_MOST];
    const char* why;
    size_t i, len = strlen(entry), plen;
    int k;
    if (entry[0] == '_' || entry[0] == '.' || len >= NAME_MOST) {
        return;
    }
    for (i = 0; i <= len; i++) {
        n[i] = (char)toupper((unsigned char)entry[i]);
    }
    if ((why = refused(n, size)) != NULL) {
        host_log("mods: %s/%s not taken: %s", dir + strlen(mods_dir), entry, why);
        return;
    }
    for (k = 0; k < nmods; k++) {
        if (strcmp(mods[k].name, n) == 0) {
            host_log("mods: %s/%s not taken: %s is already in %s", dir + strlen(mods_dir), entry, n, mods[k].path);
            return;
        }
    }
    if (nmods >= MODS_MOST) {
        if (!told++) {
            host_log("mods: more than %d files: the rest not taken", MODS_MOST);
        }
        return;
    }
    plen = strlen(dir) + len + 2;
    if ((mods[nmods].path = malloc(plen)) == NULL) {
        return;
    }
    snprintf(mods[nmods].path, plen, "%s/%s", dir, entry);
    memcpy(mods[nmods].name, n, sizeof n);
    mods[nmods].size = size;
    nmods++;
}

/* a folder's files, and (depth 0) its folders' */
static void list(const char* dir, int depth) {
#ifdef __vita__
    SceIoDirent ent;
    SceUID d = sceIoDopen(dir);
    if (d < 0) {
        if (depth == 0) {
            host_log("mods: no folder %s", dir);
        }
        return;
    }
    while (sceIoDread(d, &ent) > 0) {
        if (SCE_S_ISDIR(ent.d_stat.st_mode)) {
            if (depth == 0 && ent.d_name[0] != '.') {
                char sub[1100];
                snprintf(sub, sizeof sub, "%s/%s", dir, ent.d_name);
                list(sub, 1);
            }
        } else {
            add(dir, ent.d_name, (uint32_t)ent.d_stat.st_size);
        }
    }
    sceIoDclose(d);
#else
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d == NULL) {
        if (depth == 0) {
            host_log("mods: no folder %s", dir);
        }
        return;
    }
    while ((e = readdir(d)) != NULL) {
        char p[1100];
        struct stat st;
        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (stat(p, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth == 0) {
                list(p, 1);
            }
        } else {
            add(dir, e->d_name, (uint32_t)st.st_size);
        }
    }
    closedir(d);
#endif
}

/* the disc is opened (dc_gd_open): MODS read as the game starts, the folder listed if ON */
void dc_mods_start(const char* disc_root) {
    const char* v = getenv("MODS");
    const char* dir = getenv("MVC2_MODS_DIR");
    char line[256];
    size_t at = 0;
    int i;
    if (mods_state >= 0) {
        return;
    }
    mods_state = v != NULL && strcasecmp(v, "ON") == 0;
    if (!mods_state) {
        return;
    }
    if (dir != NULL) {
        snprintf(mods_dir, sizeof mods_dir, "%s", dir);
    } else {
        /* beside the disc's folder: ux0:data/mvc_2/disc -> ux0:data/mvc_2/mods */
        const char* slash = strrchr(disc_root, '/');
        int keep = slash != NULL ? (int)(slash - disc_root) : 0;
        snprintf(mods_dir, sizeof mods_dir, "%.*s%smods", keep, disc_root, keep ? "/" : "");
    }
    if ((mods = calloc(MODS_MOST, sizeof *mods)) == NULL) {
        return;
    }
    list(mods_dir, 0);
    qsort(mods, (size_t)nmods, sizeof *mods, by_name);
    host_log("mods: ON, %d files from %s", nmods, mods_dir);
    line[0] = 0;
    for (i = 0; i < nmods; i++) {
        char one[48];
        size_t n = (size_t)snprintf(one, sizeof one, "%s %u", mods[i].name, (unsigned)mods[i].size);
        if (at > 0 && at + 2 + n >= sizeof line) {     /* the line full: out, and a new one */
            host_log("mods: %s", line);
            at = 0;
        }
        at += (size_t)snprintf(line + at, sizeof line - at, "%s%s", at ? ", " : "", one);
    }
    if (at) {
        host_log("mods: %s", line);
    }
}

/* the mod's path in place of the disc's file name, its size in *size; NULL when the disc's is read */
const char* dc_mods_path(const char* name, uint32_t* size) {
    MOD_FILE key, *m;
    size_t i;
    if (nmods == 0 || name == NULL) {
        return NULL;
    }
    for (i = 0; i < NAME_MOST - 1 && name[i] != 0; i++) {
        key.name[i] = (char)toupper((unsigned char)name[i]);
    }
    if (name[i] != 0) {
        return NULL;
    }
    key.name[i] = 0;
    if ((m = bsearch(&key, mods, (size_t)nmods, sizeof *mods, by_name)) == NULL) {
        return NULL;
    }
    if (size != NULL) {
        *size = m->size;
    }
    return m->path;
}

int dc_mods_count(void) {
    return nmods;
}

/* ---- mods_hooks.h ---- */

int host_mods_on(void) {
    return mods_state > 0;
}

int host_mods_files(void) {
    return mods_state > 0 ? nmods : 0;
}

/* REMATCH: env.txt's as the game started (OFF when it has none: the disc's VERSUS), then VITA CONFIG.'s as it closes */
static int rematch_state = -1;

int host_rematch_on(void) {
    if (rematch_state < 0) {
        const char* v = getenv("REMATCH");
        rematch_state = v != NULL && strcasecmp(v, "ON") == 0;
    }
    return rematch_state;
}

void dc_rematch_set(int on) {
    rematch_state = on != 0;
}

HOST_REMATCH* host_rematch(void) {
    return &rematch;
}

/* the REMATCH's state, kept with a network session's saves (vita/net_state.c) */
int dc_mods_state_regions(void** at, size_t* size, const char** name, int max) {
    if (max < 1) {
        return 0;
    }
    at[0] = &rematch, size[0] = sizeof rematch, name[0] = "rematch";
    return 1;
}
