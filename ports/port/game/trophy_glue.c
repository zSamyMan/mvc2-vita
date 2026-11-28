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
	PLAYER_WORK *at ;
	HIT_DATA *hd ;
	int side, i, t, ryu, sakura ;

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
	ryu = sakura = 0 ;
	for( i = 0 ; i < 3 ; i ++ ){
		if( !( vs->team_hyper_bit[side] & ( 1 << i ) ) ) continue ;
		t = vs->team_w[side][i]->pl_type ;
		ryu |= t == PL_RYU ;
		sakura |= t == PL_SAKURA ;
	}
	t = owner( at )->pl_type ;
	if( ryu && sakura && ( t == PL_RYU || t == PL_SAKURA ) ) host_trophy_unlock( TR_DOUBLE_SHINKU ) ;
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
		/* every character's check takes a gauge level next (s_pl*.c): one it would turn down is left out */
		if( human( w ) && *w->gauge_level ) host_trophy_unlock( TR_SNAPBACK ) ;
		break ;
	case TR_EV_ASSIST :
		if( human( w ) ) host_trophy_unlock( TR_ASSIST ) ;
		break ;
	case TR_EV_VCOMBI :
		if( human( w ) && w->v_combi_cnt == 2 ) host_trophy_unlock( TR_DUO_HYPER ) ;
		if( human( w ) && w->v_combi_cnt == 3 ) host_trophy_unlock( TR_TEAM_HYPER ) ;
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

/* a hit counted in a combo, by ew (or its owner) on dm_w: the 50 hits, the air rave, the assist's launch and the
   point and a partner both hit */
void trophy_hit( struct PLAYER_WORK *dm_w, struct PLAYER_WORK *ew )
{
	PLAYER_WORK *at = owner( ew ) ;
	int side, total ;

	if( !human( at ) ) return ;
	side = at->pl_no & 1 ;
	total = vs_sys_work.combo_total[side] ;
	if( total >= 50 ) host_trophy_unlock( TR_COMBO_50 ) ;
	if( at->sjump_flag && at->pl_stance == STANCE_AIR && dm_w->pl_stance == STANCE_AIR && at->combo_cnt >= 3 ){
		host_trophy_unlock( TR_AIR_RAVE ) ;
	}
	host_trophy_combo( side, total, at->team_no, dm_w->pl_stance == STANCE_AIR ) ;
	host_trophy_damage( side, dm_w->team_no ) ;
}

/* each frame of a fight (game_disp): the first point watched, and Shuma-Gorath in his light kick colour */
void trophy_frame( void )
{
	VS_SYS_WORK *vs = &vs_sys_work ;
	PLAYER_WORK *w ;
	int side, i ;

	for( side = 0 ; side < 2 ; side ++ ){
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
	if( vs->vs_st < VS_APPEAR || vs->vs_st >= VS_END_WAIT ) return ;
	for( i = 0 ; i < 6 ; i ++ ){
		w = &pl_work[i] ;
		if( w->be_flag && human( w ) && w->pl_type == PL_SHUMA_GORATH && w->pl_color == 1 ) host_trophy_unlock( TR_SHUMA ) ;
	}
}
