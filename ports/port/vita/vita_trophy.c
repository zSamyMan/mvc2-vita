/*
 * vita_trophy.c  The PS Vita's trophies (sce_sys/trophy/NPWR97241_00/TROPHY.TRP; a homebrew's need the NoTrpDrm
 * plugin), unlocked on a thread of their own: the system's trophy calls (its context made, the set installed the
 * first time) take long enough to drop frames on the game's thread. Off for a run started with
 * SECRET_FACTOR=UNLOCKED. The roster trophy's characters are kept in ux0:data/mvc_2/trophy_roster.bin.
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/common_dialog.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/np/common.h>
#include <psp2/sysmodule.h>

#include "naomi_host.h"
#include "trophy_hooks.h"
#include "vita_sys.h"
#include "rd_vgl.h"

/* SceNpTrophy (libSceNpTrophy_stub; VitaSDK has no header for it) */
typedef struct {
    SceUInt32 bits[4];
} TROPHY_FLAGS;
int sceNpTrophyInit(void* opt);
int sceNpTrophyCreateContext(SceInt32* ctx, const SceNpCommunicationId* id, const SceNpCommunicationSignature* sig,
                             SceUInt64 options);
int sceNpTrophyCreateHandle(SceInt32* handle);
int sceNpTrophyUnlockTrophy(SceInt32 ctx, SceInt32 handle, SceInt32 id, SceInt32* platinum);
int sceNpTrophyGetTrophyUnlockState(SceInt32 ctx, SceInt32 handle, TROPHY_FLAGS* flags, SceUInt32* count);
/* the set's details (SceNpTrophyGameDetails: size, groups, trophies, platinum, gold, silver, bronze, title[128],
   description[1024]) and progress (SceNpTrophyGameData: size, then the same counts unlocked and a percentage) */
typedef struct {
    SceSize size;
    SceUInt32 groups, trophies, platinum, gold, silver, bronze;
    char title[128];
    char description[1024];
} TROPHY_GAME;
typedef struct {
    SceSize size;
    SceUInt32 trophies, platinum, gold, silver, bronze, percent;
} TROPHY_PROGRESS;
/* the system's trophy setup dialog (SceCommonDialog): it installs the set the context names */
typedef struct {
    SceUInt32 sdkVersion;
    SceCommonDialogParam commonParam;
    SceInt32 context;
    SceUInt32 options;
    SceUInt8 reserved[128];
} TROPHY_SETUP;
int sceNpTrophySetupDialogInit(TROPHY_SETUP* param);
SceCommonDialogStatus sceNpTrophySetupDialogGetStatus(void);
int sceNpTrophySetupDialogTerm(void);
int sceNpTrophyGetGameInfo(SceInt32 ctx, SceInt32 handle, TROPHY_GAME* details, TROPHY_PROGRESS* data);

#ifndef TROPHY_COMMID
#define TROPHY_COMMID "NPWR97241"     /* TROPHY.TRP's, without _00 (CMake's MVC2_TROPHY_COMMID) */
#endif
#define ROSTER_FILE VITA_DATA_DIR "trophy_roster.bin"
/* the 56 characters: 0 to 58 but Abyss's three forms (24 to 26) */
#define ROSTER_LO (~(7u << 24))
#define ROSTER_HI ((1u << (59 - 32)) - 1)

static volatile int enabled;
static SceUID sema = -1;
static volatile unsigned wanted;        /* asked for, not unlocked yet (the game's thread sets, the trophy thread takes) */
static volatile unsigned owned;         /* unlocked, by the system's state and this run's unlocks */
static volatile unsigned roster_add[2]; /* characters to add to the roster */

static void roster_read(unsigned r[2]) {
    FILE* f = fopen(ROSTER_FILE, "rb");
    r[0] = r[1] = 0;
    if (f != NULL) {
        if (fread(r, sizeof(unsigned), 2, f) != 2) {
            r[0] = r[1] = 0;
        }
        fclose(f);
    }
}

static void roster_write(const unsigned r[2]) {
    FILE* f = fopen(ROSTER_FILE, "wb");
    if (f != NULL) {
        fwrite(r, sizeof(unsigned), 2, f);
        fclose(f);
    }
}

static int trophy_main(SceSize args, void* argp) {
    static const SceNpCommunicationId comm = { TROPHY_COMMID, 0, 0, 0 };
    /* a signature of the form the trophy service parses (its header: b9 dd e1 3b, version 1): NoTrpDrm waives its
       check, not its form. All zeros, the context was made but the set's setup refused it (80103909) */
    static const SceNpCommunicationSignature sig = { { 0xb9, 0xdd, 0xe1, 0x3b, 0x01, 0x00 } };
    SceInt32 ctx = -1, handle = -1;
    TROPHY_FLAGS flags;
    SceUInt32 count = 0;
    unsigned roster[2];
    int rc, i;
    (void)args, (void)argp;
    if ((rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NP_TROPHY)) < 0 || (rc = sceNpTrophyInit(NULL)) < 0 ||
        (rc = sceNpTrophyCreateContext(&ctx, &comm, &sig, 0)) < 0 || (rc = sceNpTrophyCreateHandle(&handle)) < 0) {
        host_log("trophy: off: the trophy system said %08X (is NoTrpDrm installed?)", (unsigned)rc);
        enabled = 0;
        return 0;
    }
    {
        /* the set installed (or checked) by the system's setup dialog before any other call: without it each one
           was refused (80551612) and the set never reached the Trophies app. The render thread's swaps update it.
           A set the system finds malformed (TROPCONF's "01,00", "Yes") it refuses with an error dialog (NP-6185-0,
           80103909), under which the game crashed (C2-12828-1): trophy_pack.py writes the system's own form */
        static TROPHY_SETUP setup;
        int waited = 0;
        memset(&setup, 0, sizeof setup);
        setup.sdkVersion = 0x03570011;
        _sceCommonDialogSetMagicNumber(&setup.commonParam);
        setup.context = ctx;
        rd_vgl_dialog(1);
        rc = sceNpTrophySetupDialogInit(&setup);
        if (rc >= 0) {
            while (sceNpTrophySetupDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING && waited < 60000) {
                sceKernelDelayThread(10000);
                waited += 10;
            }
            sceNpTrophySetupDialogTerm();
        }
        rd_vgl_dialog(0);
        host_log("trophy: setup dialog %08X, %d ms", (unsigned)rc, waited);
    }
    memset(&flags, 0, sizeof flags);
    rc = sceNpTrophyGetTrophyUnlockState(ctx, handle, &flags, &count);
    if (rc >= 0) {
        owned |= flags.bits[0];
    }
    roster_read(roster);
    host_log("trophy: on (context %d, handle %d); unlock state %08X: %u trophies, unlocked %08X; roster %08X %08X",
             (int)ctx, (int)handle, (unsigned)rc, (unsigned)count, owned, roster[0], roster[1]);
    {
        static TROPHY_GAME game;
        static TROPHY_PROGRESS progress;
        game.size = sizeof game;
        progress.size = sizeof progress;
        rc = sceNpTrophyGetGameInfo(ctx, handle, &game, &progress);
        host_log("trophy: the set %08X: \"%.40s\", %u trophies (%u/%u/%u/%u), %u unlocked", (unsigned)rc, game.title,
                 game.trophies, game.platinum, game.gold, game.silver, game.bronze, progress.trophies);
    }
    for (;;) {
        unsigned take, add0, add1;
        sceKernelWaitSema(sema, 1, NULL);
        add0 = __sync_fetch_and_and(&roster_add[0], 0);
        add1 = __sync_fetch_and_and(&roster_add[1], 0);
        if (((roster[0] | add0) != roster[0]) || ((roster[1] | add1) != roster[1])) {
            roster[0] |= add0, roster[1] |= add1;
            roster_write(roster);
            host_log("trophy: roster now %08X %08X", roster[0], roster[1]);
        }
        if ((roster[0] & ROSTER_LO) == ROSTER_LO && (roster[1] & ROSTER_HI) == ROSTER_HI) {
            __sync_fetch_and_or(&wanted, 1u << TR_ROSTER);
        }
        take = __sync_fetch_and_and(&wanted, 0) & ~owned;
        for (i = 1; i < TROPHIES; i++) {
            SceInt32 platinum = -1;
            if (!(take & 1u << i)) {
                continue;
            }
            rc = sceNpTrophyUnlockTrophy(ctx, handle, i, &platinum);
            __sync_fetch_and_or(&owned, 1u << i);
            host_log("trophy: %d unlocked (%08X)%s", i, (unsigned)rc, platinum >= 0 ? ", and the platinum" : "");
        }
    }
    return 0;
}

/* after the settings menu, once: SECRET_FACTOR=UNLOCKED turns the trophies off for the run */
void vita_trophy_start(int on) {
    SceUID th;
    static int started;
    if (started++) {
        return;
    }
    if (!on) {
        host_log("trophy: off for this run (SECRET_FACTOR=UNLOCKED)");
        return;
    }
    sema = sceKernelCreateSema("trophy", 0, 0, 1 << 20, NULL);
    /* a low priority, absolute (64 to 191 for an app's threads): 0x10000100 + 40 was refused (80028023) */
    th = sceKernelCreateThread("trophy", trophy_main, 180, 64 * 1024, 0, 0, NULL);
    if (sema < 0 || th < 0 || sceKernelStartThread(th, 0, NULL) < 0) {
        host_log("trophy: no thread (%08X)", (unsigned)th);
        return;
    }
    enabled = 1;
}

/* SECRET_FACTOR made UNLOCKED in the game (VITA CONFIG.): the trophies off for the rest of the run, as when it starts
   so (none won with everything open) */
void vita_trophy_off(void) {
    if (enabled) {
        enabled = 0;
        host_log("trophy: off for this run (SECRET_FACTOR=UNLOCKED in VITA CONFIG.)");
    }
}

/* the game's thread: asked for, unlocked by the trophy thread (later, if it is still starting) */
void vita_trophy_unlock(int id) {
    if (!enabled || (owned & 1u << id) != 0) {
        return;
    }
    __sync_fetch_and_or(&wanted, 1u << id);
    sceKernelSignalSema(sema, 1);
}

void vita_trophy_roster(unsigned lo, unsigned hi) {
    if (!enabled) {
        return;
    }
    __sync_fetch_and_or(&roster_add[0], lo);
    __sync_fetch_and_or(&roster_add[1], hi);
    sceKernelSignalSema(sema, 1);
}
