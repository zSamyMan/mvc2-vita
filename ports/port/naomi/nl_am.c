/*
 * nl_am.c  The NAOMI amusement library (nla*): fixed settings, the JVS switch report from the host's
 * buttons, credits, backup memory and EEPROM as files, the clock
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "naomi.h"
#include "naomi_host.h"
#include "naomi_input.h"

static NLA_SYSTEM_FLAG system_flag = {
    NLA_COUNTRY_USA, NLA_ADVSND_ON, NLA_MONITOR_HORIZONTAL, NLA_DISPLAY_31K, { 'B', 'B', 'G', '0' },
};

static NLA_CREDIT_CONF credit_conf_data = {
    9,                      /* MaxCredit */
    NLA_CHUTE_2,            /* CabinetType: two players */
    NLA_CHUTE_COMMON,
    NLA_COINOPE,
    1,
    { 1, 1, 1, 1, 1, 1, 1, 1 },
    { 1, 1 },
    0,
    1,
};

void nlaGetBootFlag(void) {
}

void nlaInitSystem(void) {
}

NLA_SYSTEM_FLAG* nlaGetSystemFlag(void) {
    return &system_flag;
}

int host_freeplay;

NLA_CREDIT_CONF* nlaGetCreditConf(void) {
    credit_conf_data.CoinFlag = host_freeplay ? NLA_FREEPLAY : NLA_COINOPE;
    return &credit_conf_data;
}

int nlaROMTypeSet(int type, int a) {
    (void)type;
    (void)a;
    return 0;
}

void nlaInTestMode(void) {
}

void nlaJumpTestMode(void) {
    host_log("the game asked for the board's test menu");
}

void nlaPutLED(unsigned char led) {
    (void)led;
}

int nlaJAMMANodes;
NLA_JAMMA_INFO nlaJAMMAInfo[31];
char nlaJAMMAInput[31][512];
int nlaJAMMAAcknowledgeIndex[31][256];
unsigned char nlaInput6149[16];         /* [5]: test and service, active low */

void nlaJAMMAInit(void) {
    nlaJAMMANodes = 1;
    nlaJAMMAInfo[1].node = 1;
    strcpy(nlaJAMMAInfo[1].IDCode, "SEGA ENTERPRISES,LTD.;I/O BD JVS;837-13551;Ver1.00");
    nlaJAMMAInfo[1].Switch[0] = 2;      /* players */
    nlaJAMMAInfo[1].Switch[1] = 13;     /* switches each */
    nlaJAMMAInfo[1].Coin = 2;
    nlaJAMMAAcknowledgeIndex[1][NLA_JAMMA_COMMAND_SWITCH_READ] = 0;
    nlaJAMMAAcknowledgeIndex[1][NLA_JAMMA_COMMAND_ANALOG_READ] = 6;
}

void nlaJAMMACreditInit(void) {
}

void nlaJAMMASetPrimaryNode(int node) {
    (void)node;
}

static NLA_CREDIT_INFO credits;
static NLA_BACKUP_CREDIT backup_credit;     /* the boot ROM's coin book-keeping */

static void credit_status(int pl, int sequence) {
    NLA_CREDIT_DATA* p = &credits.Player[pl];
    uint32_t need = credit_conf_data.Sequence[sequence & 7];
    p->Status = p->Credit >= need ? NLA_CREDIT_ENOUGH : p->Credit ? NLA_CREDIT_MORE : NLA_CREDIT_ZERO;
}

static void add_credit(void) {
    NLA_CREDIT_DATA* p = &credits.Player[0];
    if (credit_conf_data.CoinFlag == NLA_FREEPLAY || p->Credit >= credit_conf_data.MaxCredit) {
        return;
    }
    p->Credit++;
    credits.Player[1].Credit = p->Credit;   /* a common chute: both sides share the credits */
    backup_credit.CoinChute[0]++;
    backup_credit.TotalCoin++;
    backup_credit.CoinCredit++;
    backup_credit.TotalCredit++;
}

void nlaGetCreditData(NLA_CREDIT_INFO* info) {
    int i;
    credits.CoinFlag = credit_conf_data.CoinFlag;
    credits.ChuteType = credit_conf_data.ChuteType;
    credits.Chute = 2;
    for (i = 0; i < NLA_CREDIT_SEQUENCE; i++) {
        credits.Sequence[i] = credit_conf_data.Sequence[i];
    }
    for (i = 0; i < 2; i++) {
        credits.Player[i].BaseRate = 1;
        credit_status(i, 0);
    }
    *info = credits;
}

int nlaCheckCreditEnough(int pl, int sequence) {
    if (credit_conf_data.CoinFlag == NLA_FREEPLAY) {
        return 1;
    }
    return credits.Player[pl & 1].Credit >= credit_conf_data.Sequence[sequence & 7];
}

void nlaChangeCreditSequence(int pl, int sequence) {
    uint32_t need = credit_conf_data.Sequence[sequence & 7];
    if (credit_conf_data.CoinFlag == NLA_FREEPLAY) {
        return;
    }
    if (credits.Player[0].Credit >= need) {
        credits.Player[0].Credit -= need;
        credits.Player[1].Credit = credits.Player[0].Credit;
    }
    (void)pl;
}

static char* user_backup;
static int user_backup_size;
static char* user_eeprom;
static int user_eeprom_size;

static int load_file(const char* name, char* p, int size) {
    FILE* f = fopen(name, "rb");
    int ok;
    if (f == NULL) {
        return 0;
    }
    ok = fread(p, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    return ok;
}

/* through a temporary file, never half written */
static void save_file(const char* name, const char* p, int size) {
    char tmp[256];
    FILE* f;
    snprintf(tmp, sizeof tmp, "%s.tmp", name);
    f = fopen(tmp, "wb");
    if (f == NULL) {
        return;
    }
    if (fwrite(p, 1, (size_t)size, f) == (size_t)size && fclose(f) == 0) {
        remove(name);
        rename(tmp, name);
    } else {
        fclose(f);
    }
}

/* a test run keeps them in the current folder */
static const char* save_name(const char* name) {
    return getenv("MVC2_FRAMES") != NULL ? name : host_save_path(name);
}

/* 0 when the saved data was there; otherwise the game sets its defaults */
int nlaInitUserBackup(int size, char* sdram) {
    user_backup = sdram;
    user_backup_size = size;
    return load_file(save_name("backup.bin"), sdram, size) ? 0 : -1;
}

int nlaInitUserEEPROM(int size, char* sdram) {
    user_eeprom = sdram;
    user_eeprom_size = size;
    return load_file(save_name("eeprom.bin"), sdram, size) ? 0 : -1;
}

void nlaUpdateUserBackup(void) {
    if (user_backup != NULL) {
        save_file(save_name("backup.bin"), user_backup, user_backup_size);
    }
}

void nlaUpdateUserEEPROM(void) {
    if (user_eeprom != NULL) {
        save_file(save_name("eeprom.bin"), user_eeprom, user_eeprom_size);
    }
}

void nlaUpdateSystemBackup(void) {
}

void* host_user_eeprom(void) {
    return user_eeprom;
}

void* host_user_backup(void) {
    return user_backup;
}

void nlaGetBackupData(NLA_BACKUP_BANK* bank) {
    memset(bank, 0, sizeof *bank);
    bank->credit = backup_credit;
    bank->usersize = (Uint32)user_backup_size;
    bank->usersram = (Uint32*)user_backup;
    bank->userdata = (Uint32*)user_backup;
}

int vita_net_clock(time_t* t) __attribute__((weak));     /* vita/net_session.c */
int vita_gekko_fixed_reads(void) __attribute__((weak));   /* vita/net_gekko.c: the rollback stress test on */

/* a test run's MVC2_CLOCK (seconds from 1970, UTC) fixes it; read once */
void host_clock(struct tm* out) {
    static int looked, fixed;
    static time_t fixed_t;
    time_t t;
    struct tm* tm;
    if (!looked) {
        const char* e = getenv("MVC2_FRAMES") != NULL ? getenv("MVC2_CLOCK") : NULL;
        fixed = e != NULL;
        fixed_t = fixed ? (time_t)strtoll(e, NULL, 10) : 0;
        looked = 1;
    }
    t = fixed ? fixed_t : time(NULL);
    if (!fixed && vita_net_clock && vita_net_clock(&t)) {
        fixed = 2;      /* an AdHoc session's: the same on both consoles */
    } else if (!fixed && vita_gekko_fixed_reads && vita_gekko_fixed_reads()) {
        /* the stress test's: on by the frames from 2000-01-01 10:10, so a frame run again reads the time its first
           run did (the Clock Tower's hands, set06_02.c, read it each frame: run again a minute later, they had
           turned on, the test's surges a minute apart) */
        t = (time_t)946721400 + (time_t)(host_frame() / 60);
        fixed = 2;
    }
    tm = fixed ? gmtime(&t) : localtime(&t);
    fixed = fixed == 2 ? 0 : fixed;
    *out = *tm;
}

int host_unlock;

/* the game's fight drawn (src/disp.c's game_disp), its pause's menus run (src/pl_sw.c's pause_main): counted each
   frame, for the Vita's touch screen, which works the menus only outside a fight or in its pause */
volatile unsigned host_fight_frames, host_pause_frames;
void host_fight_frame(void) {
    host_fight_frames++;
}
void host_pause_frame(void) {
    host_pause_frames++;
}

void nlaGetRTC(NLA_RTC_DATE* date) {
    struct tm now, *tm = &now;
    host_clock(&now);
    memset(date, 0, sizeof *date);
    date->year = (Uint16)(tm->tm_year + 1900);
    date->month = (Uint8)(tm->tm_mon + 1);
    date->day = (Uint8)tm->tm_mday;
    date->hour = (Uint8)tm->tm_hour;
    date->minute = (Uint8)tm->tm_min;
    date->second = (Uint8)tm->tm_sec;
    date->dayofweek = (Uint8)tm->tm_wday;
}

/* system (bit 7 test), then two bytes a player: start, service, up, down, left, right, push 1 to 8 */
void nla_frame_input(void) {
    const HOST_INPUT* in = host_input();
    char* r = nlaJAMMAInput[1];      /* node 1's acknowledge, read through nlaJAMMAInput[0] + 512 */
    int pl;
    r[0] = NLA_JAMMA_REPORT_OK;
    r[1] = (char)(in->test ? 0x80 : 0);
    for (pl = 0; pl < 2; pl++) {
        uint32_t b = in->player[pl];
        r[2 + pl * 2] = (char)(b >> 8);
        r[3 + pl * 2] = (char)b;
    }
    r[6] = 0;       /* no analog report */
    nlaInput6149[5] = 0xFF;
    if (in->coin) {
        add_credit();
    }
}
