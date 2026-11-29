/*
 * host_trophy.c  The trophies' state across frames, from the game's hooks (port/game/trophy_glue.c,
 * trophy_hooks.h). Unlocking is the platform's: the Vita's vita_trophy.c; elsewhere nothing.
 */

#include "naomi_host.h"
#include "trophy_hooks.h"

/* the Vita's (port/vita/vita_trophy.c), absent elsewhere */
void vita_trophy_unlock(int id) __attribute__((weak));
void vita_trophy_roster(unsigned lo, unsigned hi) __attribute__((weak));

static unsigned asked;          /* the trophies already asked for this run */

const char* vita_net_card(void) __attribute__((weak));  /* an AdHoc guest's session: the host's card */

void host_trophy_unlock(int id) {
    if (id <= TR_PLATINUM || id >= TROPHIES || (asked & 1u << id) != 0) {
        return;
    }
    if (vita_net_card && vita_net_card() != NULL) {
        return;     /* a guest plays on the host's card: none of its trophies */
    }
    asked |= 1u << id;
    if (vita_trophy_unlock) {
        vita_trophy_unlock(id);
    }
}

/* the first point: failed once he is tagged out (a tag, a delayed hyper combo) or knocked out, from the fight's
   start */
static unsigned char point_failed[2];

void host_trophy_point(int side, int failed) {
    point_failed[side & 1] = failed != 0;
}

void host_trophy_point_won(int side) {
    if (!point_failed[side & 1]) {
        host_trophy_unlock(TR_POINT_ONLY);
    }
}

/* a combo begun by a partner (an assist's hit, team_no 1 or 2): the point's first hit in it on a player in the
   air (the assist launched him), then a second hit of the point's */
static struct {
    int last, from_assist, point_hits;
} combo[2];

void host_trophy_combo(int side, int total, int at_team_no, int dm_in_air) {
    side &= 1;
    if (combo[side].last == 0 || total <= combo[side].last) {
        combo[side].from_assist = at_team_no != 0;
        combo[side].point_hits = 0;
    } else if (combo[side].from_assist && at_team_no == 0) {
        if (!dm_in_air && combo[side].point_hits == 0) {
            combo[side].from_assist = 0;    /* the point's first hit on the ground: not off a launch */
        } else if (++combo[side].point_hits >= 2 && total >= 3) {
            host_trophy_unlock(TR_ASSIST_LAUNCH);
        }
    }
    combo[side].last = total;
}

/* the other side's point (team_no 0) and a partner (1 or 2) both hit in the same frame */
static unsigned damage_frame[2], damage_kinds[2];

void host_trophy_damage(int side, int dm_team_no) {
    unsigned now = host_frame();
    side &= 1;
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
    if (vita_trophy_roster) {
        vita_trophy_roster(lo, hi);
    }
}
