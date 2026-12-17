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
 * mods/stages: the stages added beside the disc's (a folder each, as the stage tools give them: STGXXPOL.BIN,
 * STGXXTEX.BIN, thumb.png). The place a stage takes is its files' number (STG03POL.BIN) or, with STGXX, the folder's
 * first two letters ("03 CvS2 Rooftop"); its name the rest of the folder's. Its files are listed under names of
 * their own (V03P01.BIN, V03T01.BIN: the place, then the stage), so that dc_gd.c's reads and memory keep them apart
 * from the disc's; the versus opens those when the stage is chosen (dc_mods_stage_file). The thumb.png pictures are
 * read and made the select's (128 by 128, RGB565, twiddled) by dc_gd.c's cache thread before its own reads, a few
 * KB each, giving way to the game's.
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
#ifdef __vita__
#include <zlib.h>
#include <psp2/kernel/processmgr.h>
#include "../vita/vita_file.h"
#endif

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

/* the stages added */
#define EXTRAS_MOST 64
#define EXTRAS_PLACE 15
#define PIC_SIDE 128
#define PIC_BYTES (PIC_SIDE * PIC_SIDE * 2)
typedef struct {
    char name[28];          /* shown on the select: upper case, the game's letters */
    char* thumb;            /* thumb.png's path, or NULL */
    uint16_t* pic;          /* the select's picture once read */
} EXTRA;
static EXTRA extras[EXTRAS_MOST];
static int nextras;
static unsigned char place_n[STAGE_PLACES];
static unsigned char place_of[STAGE_PLACES][EXTRAS_PLACE];  /* the extras' indexes by place and stage - 1 */
static HOST_STAGES stages;
static uint16_t* pic_disc[STAGE_PLACES];    /* the disc's picture of a place, kept while another is shown */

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
/* one file under the name the game asks for (upper case), at path */
static int add_as(const char* n, const char* path, uint32_t size) {
    size_t plen = strlen(path) + 1;
    if (nmods >= MODS_MOST) {
        if (!told++) {
            host_log("mods: more than %d files: the rest not taken", MODS_MOST);
        }
        return 0;
    }
    if ((mods[nmods].path = malloc(plen)) == NULL) {
        return 0;
    }
    memcpy(mods[nmods].path, path, plen);
    snprintf(mods[nmods].name, sizeof mods[0].name, "%s", n);
    mods[nmods].size = size;
    nmods++;
    return 1;
}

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
    {
        char path[1200];
        (void)plen;
        snprintf(path, sizeof path, "%s/%s", dir, entry);
        add_as(n, path, size);
    }
}

/* a two-letter hex number (00 to 10): the place, or -1 */
static int place_at(const char* c) {
    int v = 0, i;
    for (i = 0; i < 2; i++) {
        int ch = toupper((unsigned char)c[i]);
        if (ch >= '0' && ch <= '9') {
            v = v * 16 + ch - '0';
        } else if (ch >= 'A' && ch <= 'F') {
            v = v * 16 + ch - 'A' + 10;
        } else {
            return -1;
        }
    }
    return v < STAGE_PLACES ? v : -1;
}

/* STG??POL.BIN or STG??TEX.BIN (any case): 'P' or 'T', the place in *place (-1 for XX) */
static int stage_file(const char* e, int* place) {
    if (strlen(e) != 12 || strncasecmp(e, "STG", 3) != 0 || strcasecmp(e + 8, ".BIN") != 0) {
        return 0;
    }
    *place = place_at(e + 3);
    if (strncasecmp(e + 5, "POL", 3) == 0) {
        return 'P';
    }
    return strncasecmp(e + 5, "TEX", 3) == 0 ? 'T' : 0;
}

/* a stage added: its folder (dir/folder) holding its two files and its picture */
static void stage_folder(const char* dir, const char* folder) {
    char path[1100], pol[1200] = "", tex[1200] = "", thumb[1200] = "", n[16], name[28];
    uint32_t pol_size = 0, tex_size = 0;
    int place = -1, k, at = 0;
    const char* why = NULL;
    EXTRA* x;
    snprintf(path, sizeof path, "%s/%s", dir, folder);
#ifdef __vita__
    {
        SceIoDirent ent;
        SceUID d = sceIoDopen(path);
        if (d < 0) {
            return;
        }
        while (sceIoDread(d, &ent) > 0) {
            int p = -1, kind = SCE_S_ISDIR(ent.d_stat.st_mode) ? 0 : stage_file(ent.d_name, &p);
            if (kind) {
                snprintf(kind == 'P' ? pol : tex, sizeof pol, "%s/%s", path, ent.d_name);
                *(kind == 'P' ? &pol_size : &tex_size) = (uint32_t)ent.d_stat.st_size;
                if (p >= 0) {
                    place = p;
                }
            } else if (strcasecmp(ent.d_name, "thumb.png") == 0) {
                snprintf(thumb, sizeof thumb, "%s/%s", path, ent.d_name);
            }
        }
        sceIoDclose(d);
    }
#else
    {
        DIR* d = opendir(path);
        struct dirent* e;
        if (d == NULL) {
            return;
        }
        while ((e = readdir(d)) != NULL) {
            char f[1200];
            struct stat st;
            int p = -1, kind;
            snprintf(f, sizeof f, "%s/%s", path, e->d_name);
            if (stat(f, &st) != 0 || S_ISDIR(st.st_mode)) {
                continue;
            }
            if ((kind = stage_file(e->d_name, &p)) != 0) {
                snprintf(kind == 'P' ? pol : tex, sizeof pol, "%s", f);
                *(kind == 'P' ? &pol_size : &tex_size) = (uint32_t)st.st_size;
                if (p >= 0) {
                    place = p;
                }
            } else if (strcasecmp(e->d_name, "thumb.png") == 0) {
                snprintf(thumb, sizeof thumb, "%s", f);
            }
        }
        closedir(d);
    }
#endif
    /* the place: the files' number, else the folder's first two letters ("03 ...", "STG03 ...") */
    if (place < 0) {
        const char* c = strncasecmp(folder, "STG", 3) == 0 ? folder + 3 : folder;
        if ((place = place_at(c)) >= 0) {
            at = (int)(c - folder) + 2;
        }
    } else if (place_at(folder) == place) {
        at = 2;
    } else if (strncasecmp(folder, "STG", 3) == 0 && place_at(folder + 3) == place) {
        at = 5;
    }
    if (pol[0] == 0 || tex[0] == 0) {
        why = "no STG..POL.BIN and STG..TEX.BIN in it";
    } else if (place < 0) {
        why = "no place: name the folder with the stage it goes beside first (\"03 Name\", 00 to 10)";
    } else if (pol_size == 0 || tex_size == 0) {
        why = "empty";
    } else if (pol_size > room_for("STG00POL.BIN") || tex_size > room_for("STG00TEX.BIN")) {
        why = "larger than the room the game reads it to";
    } else if (place_n[place] >= EXTRAS_PLACE || nextras >= EXTRAS_MOST) {
        why = "too many stages at its place";
    }
    if (why != NULL) {
        host_log("mods: stages/%s not taken: %s", folder, why);
        return;
    }
    /* its name: the rest of the folder's, in the game's letters */
    while (folder[at] == ' ' || folder[at] == '-' || folder[at] == '_') {
        at++;
    }
    for (k = 0; folder[at] != 0 && k < (int)sizeof name - 1; at++) {
        int ch = toupper((unsigned char)folder[at]);
        name[k++] = (char)(isalnum(ch) || strchr(" .-'!?&", ch) ? ch : ' ');
    }
    name[k] = 0;
    x = &extras[nextras];
    snprintf(x->name, sizeof x->name, "%s", name[0] ? name : folder);
    x->thumb = thumb[0] ? strdup(thumb) : NULL;
    x->pic = NULL;
    k = ++place_n[place];
    place_of[place][k - 1] = (unsigned char)nextras;
    snprintf(n, sizeof n, "V%02XP%02X.BIN", place, k);
    add_as(n, pol, pol_size);
    snprintf(n, sizeof n, "V%02XT%02X.BIN", place, k);
    add_as(n, tex, tex_size);
    host_log("mods: stage %s beside STG%02X (its stage %d)%s", x->name, place, k, x->thumb ? "" : ", no thumb.png");
    nextras++;
}

/* mods/stages: each folder a stage, in the order of their names (the same on every console, whatever order the
   card lists them in: a network session's two must number them alike) */
static int by_folder(const void* a, const void* b) {
    return strcasecmp(*(char* const*)a, *(char* const*)b);
}

static void stages_list(const char* dir) {
    char* names[EXTRAS_MOST * 2];
    int n = 0, i;
#ifdef __vita__
    SceIoDirent ent;
    SceUID d = sceIoDopen(dir);
    if (d < 0) {
        return;
    }
    while (sceIoDread(d, &ent) > 0 && n < EXTRAS_MOST * 2) {
        if (SCE_S_ISDIR(ent.d_stat.st_mode) && ent.d_name[0] != '.' && ent.d_name[0] != '_' &&
            (names[n] = strdup(ent.d_name)) != NULL) {
            n++;
        }
    }
    sceIoDclose(d);
#else
    DIR* d = opendir(dir);
    struct dirent* e;
    if (d == NULL) {
        return;
    }
    while ((e = readdir(d)) != NULL && n < EXTRAS_MOST * 2) {
        char p[1100];
        struct stat st;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (e->d_name[0] != '.' && e->d_name[0] != '_' && stat(p, &st) == 0 && S_ISDIR(st.st_mode) &&
            (names[n] = strdup(e->d_name)) != NULL) {
            n++;
        }
    }
    closedir(d);
#endif
    qsort(names, (size_t)n, sizeof names[0], by_folder);
    for (i = 0; i < n; i++) {
        stage_folder(dir, names[i]);
        free(names[i]);
    }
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
                if (strcasecmp(ent.d_name, "stages") == 0) {
                    stages_list(sub);
                } else {
                    list(sub, 1);
                }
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
            if (depth == 0 && strcasecmp(e->d_name, "stages") == 0) {
                stages_list(p);
            } else if (depth == 0) {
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
    host_log("mods: ON, %d files from %s (%d stages added)", nmods, mods_dir, nextras);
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
    if (max < 2) {
        return 0;
    }
    at[0] = &rematch, size[0] = sizeof rematch, name[0] = "rematch";
    at[1] = &stages, size[1] = sizeof stages, name[1] = "stages";
    return 2;
}

/* ---- the stages added ---- */

/* a stage added's file, a listed name of dc_gd.c's own (V03P01.BIN), for its listing: i from 0, 0 past the last */
int dc_mods_stage_listed(int i, const char** name, uint32_t* size) {
    int k, seen = 0;
    for (k = 0; k < nmods; k++) {
        if (mods[k].name[0] == 'V' && strlen(mods[k].name) == 10 && (mods[k].name[3] == 'P' || mods[k].name[3] == 'T') &&
            strcmp(mods[k].name + 6, ".BIN") == 0) {
            if (seen++ == i) {
                *name = mods[k].name;
                *size = mods[k].size;
                return 1;
            }
        }
    }
    return 0;
}

/* the name the versus' file is read under: a stage added's own when the fight has one (gdFsOpen) */
const char* dc_mods_stage_file(const char* name, char* buf) {
    int p = stages.load_place;
    if (stages.load_stage == 0 || p >= STAGE_PLACES || stages.load_stage > place_n[p] || strlen(name) != 12 ||
        strncmp(name, "STG", 3) != 0 || place_at(name + 3) != p || strcmp(name + 8, ".BIN") != 0) {
        return name;
    }
    if (strncmp(name + 5, "POL", 3) != 0 && strncmp(name + 5, "TEX", 3) != 0) {
        return name;
    }
    snprintf(buf, 16, "V%02X%c%02X.BIN", p, name[5], stages.load_stage);   /* STG03TEX.BIN -> V03T01.BIN */
    return buf;
}

#ifdef __vita__
/* a PNG (8 bits a channel: grey, RGB, palette, grey and alpha, RGBA; not interlaced) as RGB565, PIC_SIDE square,
   the select's way: twiddled, its bottom row first */
static uint32_t be32(const uint8_t* p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    return pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
}

static uint32_t twiddle(uint32_t x, uint32_t y) {
    uint32_t r = 0, b;
    for (b = 0; b < 8; b++) {
        r |= ((y >> b) & 1u) << (2 * b) | ((x >> b) & 1u) << (2 * b + 1);
    }
    return r;
}

static uint16_t* png_pic(const uint8_t* d, size_t len) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    uint32_t w = 0, h = 0, x, y;
    int type = -1, ch, ok = 0;
    uint8_t pal[256][3];
    uint8_t *z = NULL, *raw = NULL;
    size_t zn = 0, at = 8;
    uLongf rawn;
    uint16_t* pic = NULL;
    memset(pal, 0, sizeof pal);
    if (len < 8 || memcmp(d, sig, 8) != 0) {
        return NULL;
    }
    while (at + 12 <= len) {
        uint32_t n = be32(d + at);
        const uint8_t* t = d + at + 4;
        const uint8_t* c = d + at + 8;
        if (n > len - at - 12) {
            break;
        }
        if (memcmp(t, "IHDR", 4) == 0 && n >= 13) {
            w = be32(c), h = be32(c + 4), type = c[9];
            if (c[8] != 8 || c[12] != 0 || w == 0 || h == 0 || w > 2048 || h > 2048) {
                return NULL;
            }
        } else if (memcmp(t, "PLTE", 4) == 0) {
            memcpy(pal, c, n < sizeof pal ? n : sizeof pal);
        } else if (memcmp(t, "IDAT", 4) == 0) {
            uint8_t* more = realloc(z, zn + n);
            if (more == NULL) {
                free(z);
                return NULL;
            }
            z = more;
            memcpy(z + zn, c, n);
            zn += n;
        } else if (memcmp(t, "IEND", 4) == 0) {
            break;
        }
        at += 12 + n;
    }
    ch = type == 0 ? 1 : type == 2 ? 3 : type == 3 ? 1 : type == 4 ? 2 : type == 6 ? 4 : 0;
    if (ch == 0 || z == NULL) {
        free(z);
        return NULL;
    }
    rawn = (uLongf)h * (1 + w * ch);
    if ((raw = malloc(rawn)) != NULL && uncompress(raw, &rawn, z, zn) == Z_OK && rawn == (uLongf)h * (1 + w * ch)) {
        uint32_t stride = w * ch;
        ok = 1;
        for (y = 0; y < h && ok; y++) {     /* the rows' filters undone */
            uint8_t* row = raw + y * (stride + 1);
            uint8_t* up = y ? row - (stride + 1) : NULL;
            int f = row[0];
            row++;
            if (up) {
                up++;
            }
            for (x = 0; x < stride; x++) {
                int a = x >= (uint32_t)ch ? row[x - ch] : 0, b = up ? up[x] : 0, cc = up && x >= (uint32_t)ch ? up[x - ch] : 0;
                switch (f) {
                case 0: break;
                case 1: row[x] = (uint8_t)(row[x] + a); break;
                case 2: row[x] = (uint8_t)(row[x] + b); break;
                case 3: row[x] = (uint8_t)(row[x] + ((a + b) >> 1)); break;
                case 4: row[x] = (uint8_t)(row[x] + paeth(a, b, cc)); break;
                default: ok = 0; break;
                }
            }
        }
    }
    if (ok && (pic = malloc(PIC_BYTES)) != NULL) {
        for (y = 0; y < PIC_SIDE; y++) {
            const uint8_t* row = raw + (y * h / PIC_SIDE) * (w * ch + 1) + 1;
            for (x = 0; x < PIC_SIDE; x++) {
                const uint8_t* px = row + (x * w / PIC_SIDE) * ch;
                int r, g, b;
                if (type == 3) {
                    r = pal[px[0]][0], g = pal[px[0]][1], b = pal[px[0]][2];
                } else if (ch <= 2) {
                    r = g = b = px[0];
                } else {
                    r = px[0], g = px[1], b = px[2];
                }
                pic[twiddle(x, PIC_SIDE - 1 - y)] = (uint16_t)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
            }
        }
    }
    free(raw);
    free(z);
    return pic;
}
#endif

/* the stages' pictures, read on dc_gd.c's cache thread before its own reads (giving way to the game's) */
void dc_mods_stage_pics(void) {
#ifdef __vita__
    int i, got = 0;
    uint64_t t0 = sceKernelGetProcessTimeWide();
    for (i = 0; i < nextras; i++) {
        size_t n = 0;
        uint8_t* d;
        if (extras[i].thumb == NULL) {
            continue;
        }
        dc_gd_bg_wait();
        if ((d = vita_read_whole(extras[i].thumb, &n)) == NULL) {
            continue;
        }
        if ((extras[i].pic = png_pic(d, n)) != NULL) {
            got++;
        } else {
            host_log("mods: %s: thumb.png not read (8 bits a channel, not interlaced)", extras[i].name);
        }
        free(d);
    }
    if (nextras) {
        host_log("mods: %d of the stages' pictures in %.1f ms", got, (sceKernelGetProcessTimeWide() - t0) / 1000.0);
    }
#endif
}

int host_stage_extras(int place) {
    return place >= 0 && place < STAGE_PLACES ? place_n[place] : 0;
}

const char* host_stage_name(int place, int stage) {
    if (place < 0 || place >= STAGE_PLACES || stage < 1 || stage > place_n[place]) {
        return "";
    }
    return extras[place_of[place][stage - 1]].name;
}

HOST_STAGES* host_stages(void) {
    return &stages;
}

/* the place's picture in the select's (base: the 17 pictures unpacked): its chosen stage's, or the disc's back */
void host_stage_pic(int place, void* base) {
    uint8_t* at;
    int c;
    if (place < 0 || place >= STAGE_PLACES || place_n[place] == 0) {
        return;
    }
    at = (uint8_t*)base + place * PIC_BYTES;
    c = stages.choice[place];
    if (c > 0 && c <= place_n[place] && extras[place_of[place][c - 1]].pic != NULL) {
        if (pic_disc[place] == NULL && (pic_disc[place] = malloc(PIC_BYTES)) != NULL) {
            memcpy(pic_disc[place], at, PIC_BYTES);
        }
        memcpy(at, extras[place_of[place][c - 1]].pic, PIC_BYTES);
    } else if (pic_disc[place] != NULL) {
        memcpy(at, pic_disc[place], PIC_BYTES);
    }
}

void host_stage_pics_unpacked(void* base) {
    int p;
    for (p = 0; p < STAGE_PLACES; p++) {
        free(pic_disc[p]);
        pic_disc[p] = NULL;     /* the disc's, unpacked again */
        host_stage_pic(p, base);
    }
}
