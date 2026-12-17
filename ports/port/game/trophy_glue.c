/* trophy_glue.c  The trophies' hooks in the game's program (trophy_hooks.h): what the game's state says at each
   event, hit and fight frame, given to the host as plain numbers. Routines only, no data of its own: the program's
   data is laid out as the disc's, and the state kept across frames is the host's (port/naomi/host_trophy.c). */
#include "player.h"
#include "trophy_hooks.h"

static int human( PLAYER_WORK *w )
{
	return w != 0 && !w->cpu_flag ;
}

/* the player a work (a shot, an effect) belongs to */
static PLAYER_WORK *owner( PLAYER_WORK *ew )
{
	return &pl_work[ew->work_no] ;
}

/* the arcade mode, one human side against the computer */
static int arcade( void )
{
#ifdef TARGET_DC
	return Sys->home_mode == HOME_ARCADE && !Sys->vs_flag ;
#else
	return !Sys->vs_flag ;
#endif
}

/* the fight is over: the first win, the point who never left, the hyper combo finish and the Shinkuu Hadoukens */
static void fight_end( void )
{
	VS_SYS_WORK *vs = &vs_sys_work ;
	PLAYER_WORK *at, *w ;
	HIT_DATA *hd ;
	int side, i, t, ryu, sakura, bits ;

	side = vs->winner_id ;
	if( side < 0 || side > 1 || !human( vs->team_w[side][0] ) ) return ;
	if( arcade() ) host_trophy_unlock( TR_FIRST_WIN ) ;
	if( vs->time_over ) return ;
	host_trophy_point_won( side ) ;
	hd = vs->ko_hit_data ;
	at = vs->ko_at_w ;
	if( hd == 0 || at == 0 || !( hd->atck_kind & A_HYPER ) || !human( owner( at ) ) ) return ;
	host_trophy_unlock( TR_HYPER_FINISH ) ;
	if( !( vs->team_hyper_flag & ( 1 << side ) ) ) return ;
	/* the team hyper's Ryu and Sakura: both their Shinkuus hit (the host's count), the last KO one of them */
	ryu = sakura = bits = 0 ;
	for( i = 0 ; i < 3 ; i ++ ){
		w = &pl_work[side + i * 2] ;
		if( !( vs->team_hyper_bit[side] & ( 1 << w->team_no ) ) ) continue ;
		if( w->pl_type == PL_RYU ) ryu = 1, bits |= 1 << w->team_no ;
		if( w->pl_type == PL_SAKURA ) sakura = 1, bits |= 1 << w->team_no ;
	}
	t = owner( at )->pl_type ;
	if( ryu && sakura && ( t == PL_RYU || t == PL_SAKURA ) ) host_trophy_double_shinku( side, bits ) ;
}

/* the arcade's ending: complete, and the team's three characters toward the roster */
static void ending( void )
{
	int side, i, t ;
	unsigned lo = 0, hi = 0 ;

	side = vs_sys_work.winner_id ;
	if( side < 0 || side > 1 || !human( &pl_work[side] ) || !arcade() ) return ;
	host_trophy_unlock( TR_COMPLETE ) ;
	for( i = 0 ; i < 3 ; i ++ ){
		t = pl_work[side + i * 2].pl_type ;
		if( t < 32 ) lo |= 1u << t ;
		else if( t < 64 ) hi |= 1u << ( t - 32 ) ;
	}
	host_trophy_roster( lo, hi ) ;
}

/* the secret factor: every character (0 to 58 but Abyss's 24 to 26), each one's second colour, the seven extras */
static void shop( void )
{
#ifdef TARGET_DC
	const Uint32 lo = ~( 7u << 24 ), hi = ( 1u << ( 59 - 32 ) ) - 1 ;

	if( ( Sys->char_open0 & lo ) == lo && ( Sys->char_open1 & hi ) == hi && ( Sys->char_open_all0 & lo ) == lo
	    && ( Sys->char_open_all1 & hi ) == hi && vms_work.stage_ex_cnt >= 7 ){
		host_trophy_unlock( TR_SECRET_FACTOR ) ;
	}
#endif
}

void trophy_ev( int ev, struct PLAYER_WORK *w )
{
	switch( ev ){
	case TR_EV_SNAPBACK :
		/* every character's check takes a gauge level next (s_pl*.c): one it would turn down is left out. The
		   trophy once it hits and the other side's point is put out (the host's) */
		if( human( w ) && *w->gauge_level ) host_trophy_snapback( w->pl_no & 1, w->pl_index ) ;
		break ;
	case TR_EV_ASSIST :
		if( human( w ) ){
			host_trophy_unlock( TR_ASSIST ) ;
			host_trophy_assist_used( w->pl_no & 1 ) ;
		}
		break ;
	case TR_EV_VCOMBI :
		/* the duo's and the team's trophies once each of its hyper combos has hit (the host's) */
		if( human( w ) ){
			host_trophy_team_hyper( w->pl_no & 1, w->v_combi_cnt ) ;
			host_trophy_assist_used( w->pl_no & 1 ) ;
		}
		break ;
	case TR_EV_DAN :
		if( human( w ) ) host_trophy_unlock( TR_DAN_ENTRANCE ) ;
		break ;
	case TR_EV_CONTINUE :
		host_trophy_unlock( TR_CONTINUE ) ;
		break ;
	case TR_EV_ENDING :
		ending() ;
		break ;
	case TR_EV_FIGHT_END :
		fight_end() ;
		break ;
	case TR_EV_SHOP :
		shop() ;
		break ;
	}
}

/* a hit counted in a combo, by ew (or its owner) on dm_w: its kind to the host, which follows the combos. Called as
   the combo counts it, before the hit's reaction: dm_w's stance is the one it was struck in */
void trophy_hit( struct PLAYER_WORK *dm_w, struct PLAYER_WORK *ew )
{
	PLAYER_WORK *at = owner( ew ) ;
	int side, flags = 0 ;

	if( !human( at ) ) return ;
	side = at->pl_no & 1 ;
	if( at->pl_stance == STANCE_AIR ) flags |= TH_AT_AIR ;
	if( at->sjump_flag && at->pl_stance == STANCE_AIR ) flags |= TH_AT_SJUMP ;
	if( dm_w->pl_stance == STANCE_AIR ) flags |= TH_DM_AIR ;
	/* the attack that hit: its hit data, set as it struck (dm_guard_type is set after the combo counts it) */
	if( dm_w->hit_data_adrs != 0 && ( dm_w->hit_data_adrs->atck_kind & A_HYPER ) ) flags |= TH_HYPER ;
	if( vs_sys_work.team_hyper_flag & ( 1 << side ) ) flags |= TH_TEAM_HYPER ;
	host_trophy_hit( side, vs_sys_work.combo_total[side], at->pl_index, at->team_no, dm_w->pl_index, dm_w->team_no,
	                 flags ) ;
}

/* each frame of a fight (game_disp): the first point watched, each side's point for the snapback, and
   Shuma-Gorath in his light kick colour once the fight is on */
void trophy_frame( void )
{
	VS_SYS_WORK *vs = &vs_sys_work ;
	PLAYER_WORK *w ;
	int side, i ;
	int types[6] ;

	for( i = 0 ; i < 6 ; i ++ ) types[i] = pl_work[i].pl_type ;
	host_trophy_fighters( types, 6 ) ;	/* a mod's fight data: some trophies off (ports/MODS.md) */
	for( side = 0 ; side < 2 ; side ++ ){
		if( vs->vs_st == VS_FIGHT ){
			for( i = 0 ; i < 3 ; i ++ ){
				w = &pl_work[side + i * 2] ;
				if( w->team_no == 0 ) host_trophy_point_is( side, w->pl_index ) ;
			}
		}
		if( !human( vs->team_w[side][0] ) ) continue ;
		if( vs->vs_st < VS_FIGHT ){
			host_trophy_point( side, 0 ) ;
			continue ;
		}
		if( vs->vs_st != VS_FIGHT ) continue ;
		for( i = 0 ; i < 3 ; i ++ ){
			w = &pl_work[side + i * 2] ;
			if( w->team_no_org == 0 && ( w->team_no != 0 || w->ko_flag || w->vital_new <= 0 ) ) host_trophy_point( side, 1 ) ;
		}
	}
	if( vs->vs_st != VS_FIGHT ) return ;
	for( i = 0 ; i < 6 ; i ++ ){
		w = &pl_work[i] ;
		if( w->be_flag && human( w ) && w->pl_type == PL_SHUMA_GORATH && w->pl_color == 1 ) host_trophy_unlock( TR_SHUMA ) ;
	}
}
