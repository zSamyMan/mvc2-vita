/*
 * host_trophy.c  The trophies' state across frames, from the game's hooks (port/game/trophy_glue.c,
 * trophy_hooks.h). Unlocking is the platform's: the Vita's vita_trophy.c; elsewhere nothing.
 */

#include "naomi_host.h"
#include "trophy_hooks.h"

/* the Vita's (port/vita/vita_trophy.c), absent elsewhere */
void vita_trophy_unlock(int id) __attribute__((weak));
void vita_trophy_roster(unsigned lo, unsigned hi) __attribute__((weak));
int vita_net_active(void) __attribute__((weak));        /* an AdHoc session (vita/net_session.c) */

int dc_mods_fight_char(int pl_type) __attribute__((weak));  /* port/dc/dc_mods.c: a fighter's fight data modded */

static unsigned asked;          /* the trophies already asked for this run */

/* the trophies a fight's data can change (ports/MODS.md, "Trophies"): not given while a fighter whose fight data a
   mod changes is in the fight (the arcade's ending and roster: the last fight's team, the same all the way) */
#define FIGHT_TROPHIES (1u << TR_FIRST_WIN | 1u << TR_AIR_RAVE | 1u << TR_POINT_ONLY | 1u << TR_ASSIST_LAUNCH | \
                        1u << TR_DOUBLE_SHINKU | 1u << TR_COMBO_50 | 1u << TR_COMPLETE | 1u << TR_ACTIVE_RESERVE | \
                        1u << TR_HYPER_FINISH | 1u << TR_ROSTER)
static int fight_modded;

void host_trophy_fighters(const int* types, int n) {
    int i, m = 0;
    if (!dc_mods_fight_char) {
        return;
    }
    for (i = 0; i < n && !m; i++) {
        m = dc_mods_fight_char(types[i]);
    }
    if (m != fight_modded) {
        fight_modded = m;
        host_log("trophies: %s", m ? "a fighter's fight data is a mod's: the fights' outcome trophies off in this fight"
                                   : "no fighter's fight data modded: every trophy on");
    }
}

void host_trophy_unlock(int id) {
    if (id <= TR_PLATINUM || id >= TROPHIES || (asked & 1u << id) != 0) {
        return;
    }
    if (fight_modded && (FIGHT_TROPHIES & 1u << id) != 0) {
        return;
    }
    if (vita_net_active && vita_net_active()) {
        return;     /* none in an AdHoc session, the host's nor the guest's */
    }
    asked |= 1u << id;
    if (vita_trophy_unlock) {
        vita_trophy_unlock(id);
    }
}

static int bits_in(unsigned v) {
    int n = 0;
    for (; v != 0; v &= v - 1) {
        n++;
    }
    return n;
}

/* "You Just Sit Back and Relax": the first point never tagged out or knocked out from the fight's start, and no
   partner called (an assist, a team hyper combo) */
static unsigned char point_failed[2], assist_used[2];

void host_trophy_point(int side, int failed) {
    side &= 1;
    point_failed[side] = failed != 0;
    if (!failed) {
        assist_used[side] = 0;      /* before the fight: from its start */
    }
}

void host_trophy_assist_used(int side) {
    assist_used[side & 1] = 1;
}

void host_trophy_point_won(int side) {
    side &= 1;
    if (!point_failed[side] && !assist_used[side]) {
        host_trophy_unlock(TR_POINT_ONLY);
    }
}

/* "Exit, Stage Left": a snapback begun; its hit (by the same character, within 45 frames) on the other side's point;
   that point put out (the other side's point another character) within 150 frames of it */
static struct {
    unsigned begun, hit;
    int at, victim;
} snap[2];

void host_trophy_snapback(int side, int at) {
    side &= 1;
    snap[side].begun = host_frame() | 1;
    snap[side].hit = 0;
    snap[side].at = at;
}

void host_trophy_point_is(int side, int index) {
    int s = (side & 1) ^ 1;     /* the snapback's side: the other one */
    unsigned now = host_frame();
    if (snap[s].hit == 0) {
        if (snap[s].begun != 0 && now - snap[s].begun > 45) {
            snap[s].begun = 0;  /* it never hit */
        }
        return;
    }
    if (index != snap[s].victim) {
        host_trophy_unlock(TR_SNAPBACK);
        snap[s].begun = snap[s].hit = 0;
    } else if (now - snap[s].hit > 150) {
        snap[s].begun = snap[s].hit = 0;
    }
}

/* the team hyper combos: their participants' hyper combo hits, by team_no (the duo's and the team's trophies once
   each has hit; the Shinkuu Hadoukens' with both Ryu's and Sakura's) */
static struct {
    int need, bits;
    unsigned until;
} team[2];

void host_trophy_team_hyper(int side, int count) {
    side &= 1;
    team[side].need = count;
    team[side].bits = 0;
    team[side].until = host_frame() + 600;
}

void host_trophy_double_shinku(int side, int team_bits) {
    side &= 1;
    if ((team[side].bits & team_bits) == team_bits && (int)(host_frame() - team[side].until) < 300) {
        host_trophy_unlock(TR_DOUBLE_SHINKU);
    }
}

/* each side's combo as it goes:
   - "A Whole New World of Pain": begun by the character himself from the ground (his launcher, not an assist), his
     alone, then 3 of his hits in a super jump on the other in the air;
   - "Teamwork Makes the Dream Hurt": begun by an assist, then 2 of the point's hits with the other still in the air
     (a hit of his on the ground: not off the assist's launch), 3 hits at least;
   - "Push It to the Limit": 50 hits, none of them a team hyper combo's, and not a hyper combo's alone */
static struct {
    int last, starter, ground_start, mixed, rave;
    int from_assist, point_hits;
    int team_hyper, other_than_hyper;
} combo[2];

/* "Give 'Em the Ol' One-Two": the other side's point (team_no 0) and a partner (1 or 2) both hit in one frame */
static unsigned damage_frame[2], damage_kinds[2];

void host_trophy_hit(int side, int total, int at, int at_team_no, int dm, int dm_team_no, int flags) {
    unsigned now = host_frame();
    side &= 1;
    (void)dm;
    if (combo[side].last == 0 || total <= combo[side].last) {
        combo[side].starter = at;
        combo[side].ground_start = at_team_no == 0 && !(flags & TH_AT_AIR);
        combo[side].mixed = 0;
        combo[side].rave = 0;
        combo[side].from_assist = at_team_no != 0;
        combo[side].point_hits = 0;
        combo[side].team_hyper = 0;
        combo[side].other_than_hyper = 0;
    }
    combo[side].last = total;
    if (at != combo[side].starter) {
        combo[side].mixed = 1;
    }
    /* the air rave */
    if (!combo[side].mixed && combo[side].ground_start && (flags & TH_AT_SJUMP) && (flags & TH_DM_AIR) &&
        ++combo[side].rave >= 3) {
        host_trophy_unlock(TR_AIR_RAVE);
    }
    /* the assist's launch */
    if (combo[side].from_assist && at_team_no == 0) {
        if (!(flags & TH_DM_AIR)) {
            combo[side].from_assist = 0;
        } else if (++combo[side].point_hits >= 2 && total >= 3) {
            host_trophy_unlock(TR_ASSIST_LAUNCH);
        }
    }
    /* the 50 hits */
    combo[side].team_hyper |= (flags & TH_TEAM_HYPER) != 0;
    combo[side].other_than_hyper |= !(flags & TH_HYPER);
    if (total >= 50 && !combo[side].team_hyper && combo[side].other_than_hyper) {
        host_trophy_unlock(TR_COMBO_50);
    }
    /* the snapback's hit on the other side's point */
    if (snap[side].begun != 0 && snap[side].hit == 0 && at == snap[side].at && dm_team_no == 0 &&
        now - snap[side].begun <= 45) {
        snap[side].hit = now | 1;
        snap[side].victim = dm;
    }
    /* a team hyper combo's participants' hits */
    if (team[side].need > 0 && (flags & TH_HYPER) && (int)(now - team[side].until) < 0 && at_team_no >= 0 &&
        at_team_no < 3) {
        team[side].bits |= 1 << at_team_no;
        if (bits_in((unsigned)team[side].bits) >= team[side].need) {
            host_trophy_unlock(team[side].need >= 3 ? TR_TEAM_HYPER : TR_DUO_HYPER);
        }
    }
    /* the point and a partner both hit */
    if (damage_frame[side] != now) {
        damage_frame[side] = now;
        damage_kinds[side] = 0;
    }
    damage_kinds[side] |= dm_team_no == 0 ? 1u : 2u;
    if (damage_kinds[side] == 3) {
        host_trophy_unlock(TR_ACTIVE_RESERVE);
    }
}

void host_trophy_roster(unsigned lo, unsigned hi) {
    if (vita_trophy_roster && !fight_modded) {
        vita_trophy_roster(lo, hi);
    }
}
