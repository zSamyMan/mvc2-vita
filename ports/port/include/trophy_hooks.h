/*
 * trophy_hooks.h  The PS Vita's trophies (sce_sys/trophy/NPWR97241_00/TROPHY.TRP): the game's hooks
 * (port/game/trophy_glue.c, in the game's program, called from its modules) and what they call in the host
 * (port/naomi/host_trophy.c, which keeps the state across frames; port/vita/vita_trophy.c unlocks)
 */

#ifndef TROPHY_HOOKS_H
#define TROPHY_HOOKS_H

/* the trophies, by their ids in TROPHY.TRP (000, the platinum, the system's own once the others are in) */
enum {
    TR_PLATINUM = 0,
    TR_FIRST_WIN = 1,       /* win a fight in the arcade */
    TR_SNAPBACK = 2,
    TR_CONTINUE = 3,
    TR_AIR_RAVE = 4,        /* three hits of a combo in a super jump, on a player in the air */
    TR_SHUMA = 5,           /* Shuma-Gorath in his light kick colour (Marvel Super Heroes'), in a fight */
    TR_DUO_HYPER = 6,       /* a team hyper combo of two */
    TR_POINT_ONLY = 7,      /* a fight won with the first point, never tagged out or knocked out */
    TR_ASSIST = 8,
    TR_DAN_ENTRANCE = 9,    /* Dan's entrance with light punch held: he drops in */
    TR_ASSIST_LAUNCH = 10,  /* a combo begun by an assist, the point's first hits on a player in the air */
    TR_TEAM_HYPER = 11,     /* a team hyper combo of three */
    TR_DOUBLE_SHINKU = 12,  /* the last KO by Ryu's or Sakura's Shinkuu Hadouken in a team hyper with both */
    TR_COMBO_50 = 13,
    TR_COMPLETE = 14,       /* the arcade's ending */
    TR_ACTIVE_RESERVE = 15, /* the other side's point and a partner both hit in one frame */
    TR_HYPER_FINISH = 16,
    TR_ROSTER = 17,         /* the arcade's ending with each of the 56 characters on the team */
    TR_SECRET_FACTOR = 18,  /* every character, second colour and extra bought */
    TROPHIES = 19
};

/* the game's: events of its modules, each hit counted in a combo, each frame of a fight */
enum {
    TR_EV_SNAPBACK,         /* a player's snapback begins (pl_com.c) */
    TR_EV_ASSIST,           /* a player calls an assist (pl_com.c) */
    TR_EV_VCOMBI,           /* a player's team hyper combo begins (pl_com.c) */
    TR_EV_DAN,              /* Dan's dropping entrance (s_pl23.c) */
    TR_EV_CONTINUE,         /* a side continues (cont.c) */
    TR_EV_ENDING,           /* the arcade's ending begins (s_play.c) */
    TR_EV_FIGHT_END,        /* a fight is over, before its players are cleared (vs_sys.c) */
    TR_EV_SHOP              /* the secret factor opened or something bought (src/dc/secret.c) */
};
struct PLAYER_WORK;
void trophy_ev(int ev, struct PLAYER_WORK* w);
void trophy_hit(struct PLAYER_WORK* dm_w, struct PLAYER_WORK* ew);
void trophy_frame(void);

/* the host's (plain numbers only: the game's program shares no data with it) */
void host_trophy_unlock(int id);
void host_trophy_point(int side, int failed);       /* the first point: 0 a fight starts, 1 he left or fell */
void host_trophy_point_won(int side);               /* the side won the fight by KOs */
void host_trophy_combo(int side, int total, int at_team_no, int dm_in_air);
void host_trophy_damage(int side, int dm_team_no);
void host_trophy_roster(unsigned lo, unsigned hi);  /* the characters (a bit each) of a team at the ending */

#endif
