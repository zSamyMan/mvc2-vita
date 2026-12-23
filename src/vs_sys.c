/* The fight's progress in vs_sys_work: the entrances, the clock, KOs and time over, the winner and
   the scores, and the arcade's display of each side's score and wins. */
#include "player.h"
#include "trophy_hooks.h"	/* the port's: the PS Vita's trophies */
#include "mods_hooks.h"	/* the port's: REMATCH, the wins added up */
#include "pl_color.h"

#define VS_ROUND_SIZE	0x94	/* the part of vs_sys_work set up again for each fight */
#define FULL_VITAL	432	/* a team's three vitals, untouched */

/* the streams of the boss's second and third forms */
#ifdef TARGET_DC
#define BOSS2_STREAM	17
#define BOSS3_STREAM	18
#else
#define BOSS2_STREAM	9
#define BOSS3_STREAM	10
#endif

extern int sprintf( char *s, const char *fmt, ... ) ;
extern void vs_msg_set( int no ) ;	/* the fight's start and end messages */
extern void vs_res_set( int no ) ;	/* the result messages */
extern void finish_ef_set( void ) ;
extern void soft_reset( int trans ) ;	/* dc/system.c: back to the title, as the pause's QUIT GAME */
extern void SysTransReset( void ) ;	/* sys_trans.c: the frame's late routines and words dropped */

static void vs_move_init( VS_SYS_WORK *vs_w ) ;
static void vs_move_wait( VS_SYS_WORK *vs_w ) ;
static void vs_move_appear( VS_SYS_WORK *vs_w ) ;
static void vs_move_ready( VS_SYS_WORK *vs_w ) ;
static void vs_move_fight( VS_SYS_WORK *vs_w ) ;
static int ko_ck( VS_SYS_WORK *vs_w ) ;
static void time_over_ck( VS_SYS_WORK *vs_w ) ;
static int win_set_1p( VS_SYS_WORK *vs_w ) ;
static int win_set_2p( VS_SYS_WORK *vs_w ) ;
static int draw_set( VS_SYS_WORK *vs_w ) ;
static void pl_round_end_clr( PLAYER_WORK *pl_w ) ;
static void round_end_set( VS_SYS_WORK *vs_w ) ;
static void vs_move_end_wait( VS_SYS_WORK *vs_w ) ;
static void win_mes_set( void ) ;
static void vs_move_win( VS_SYS_WORK *vs_w ) ;
static void vs_move_boss( VS_SYS_WORK *vs_w ) ;
static void vs_move_bonus( VS_SYS_WORK *vs_w ) ;
static void vs_move_exit( VS_SYS_WORK *vs_w ) ;
#ifndef TARGET_DC	/* the home game's training menu calls it too */
static void vs_rule_set( VS_SYS_WORK *vs_w ) ;
#endif
static Uint8 pl_end_wait_ck( PLAYER_WORK *pl_w ) ;
static int land_flag_get( void ) ;
static int wall_flag_get( void ) ;
static void win_cnt_set( VS_SYS_WORK *vs_w ) ;
#ifdef HOST_PORT
static int rematch_ask( void ) ;
#endif
static void round_time_init( void ) ;
static int round_time_ck( VS_SYS_WORK *vs_w ) ;
static void time_frame_set( VS_SYS_WORK *vs_w ) ;
static void pl_stand_all( void ) ;
#ifdef TARGET_DC
static void training_dm_disp( int side ) ;
static void training_disp( void ) ;
static void win_pts_add( int kind ) ;
#endif

/****************************************************************/
/*			Set up the match: the teams in their chosen			*/
/*			order												*/
/****************************************************************/
void vs_sys_init( void )
{
	memset( &vs_sys_work, 0, sizeof( VS_SYS_WORK ) ) ;
	vs_sys_w = &vs_sys_work ;
	pl_work[0].team_no = pl_work[0].team_order ;
	pl_work[2].team_no = pl_work[2].team_order ;
	pl_work[4].team_no = pl_work[4].team_order ;
	pl_work[1].team_no = pl_work[1].team_order ;
	pl_work[3].team_no = pl_work[3].team_order ;
	pl_work[5].team_no = pl_work[5].team_order ;
	vs_sys_work.team_w[0][0] = &pl_work[0] ;
	vs_sys_work.team_w[0][1] = &pl_work[2] ;
	vs_sys_work.team_w[0][2] = &pl_work[4] ;
	vs_sys_work.team_w[1][0] = &pl_work[1] ;
	vs_sys_work.team_w[1][1] = &pl_work[3] ;
	vs_sys_work.team_w[1][2] = &pl_work[5] ;
	vs_sys_work.speed_rate = 6 ;
	vs_sys_work.speed_cnt = 1 ;
	vs_sys_work.speed_flag = 0 ;
}

/****************************************************************/
/*			Set up a fight: the clock, and each player in		*/
/*			its team's place									*/
/****************************************************************/
void vs_round_init( void )
{
	int i ;

	memset( &vs_sys_work, 0, VS_ROUND_SIZE ) ;
	vs_sys_work.speed_rate = 6 ;
	vs_sys_work.speed_cnt = 1 ;
	vs_sys_work.speed_flag = 0 ;
	vs_sys_work.game_mode = stage_no ;
	round_time_init() ;
	pl_work[0].team_no = pl_work[0].team_order ;
	pl_work[2].team_no = pl_work[2].team_order ;
	pl_work[4].team_no = pl_work[4].team_order ;
	pl_work[1].team_no = pl_work[1].team_order ;
	pl_work[3].team_no = pl_work[3].team_order ;
	pl_work[5].team_no = pl_work[5].team_order ;
	i = 0 ;
	while( i < 6 ){
		vs_sys_work.team_w[i & 1][pl_work[i].team_no] = &pl_work[i] ;
		i ++ ;
	}
}

/****************************************************************/
/*			Each frame: the fight's step, then the score		*/
/*			display												*/
/****************************************************************/
void vs_sys_move( void )
{
	static void ( *vs_jmp[10] )( VS_SYS_WORK *vs_w ) = {
		vs_move_init, vs_move_wait, vs_move_appear, vs_move_ready, vs_move_fight,
		vs_move_end_wait, vs_move_win, vs_move_boss, vs_move_bonus, vs_move_exit,
	} ;

	vs_jmp[vs_sys_work.vs_st]( &vs_sys_work ) ;
	naomi_level_disp() ;
#ifdef TARGET_DC
	if( Sys->no_ko_flag ) training_disp() ;
#endif
}

/*==============================================================*/
/*			The fight's start									*/
/*==============================================================*/
static void vs_move_init( VS_SYS_WORK *vs_w )
{
	Sys->entry_stop = 1 ;
	Sys->hyper_bg = 0 ;
	vs_w->ctrl_flag = CTRL_NO_INPUT | CTRL_NO_THROW ;
	vs_w->first_hit = 0 ;
	vs_w->time_over = 0 ;
	vs_w->ko_hit_data = 0 ;
	vs_w->ko_atck_no = 0 ;
	vs_w->ko_at_w = 0 ;
	vs_w->vs_timer = 1 ;
	if( !vs_w->round_cnt ){
		scr_excep_set( 0, 11, 11 ) ;
	} else {
		if( vs_w->game_mode == 8 && Sys->boss_flag ){
			Sys->entry_stop = 0 ;
			if( vs_w->round_cnt == 1 ){
				vs_w->vs_timer = 420 ;
				stage_work.event = 1 ;
			} else {
				vs_w->vs_timer = 300 ;
				stage_work.event = 2 ;
			}
		}
		pl_stand_all() ;
	}
	vs_w->vs_st = VS_WAIT ;
}

/*==============================================================*/
/*			Wait, then the entrances							*/
/*==============================================================*/
static void vs_move_wait( VS_SYS_WORK *vs_w )
{
	if( -- vs_w->vs_timer > 0 ) return ;
	vs_rule_set( vs_w ) ;
	if( !vs_w->round_cnt ) vs_w->vs_timer = 120 ;
	else vs_w->vs_timer = 1 ;
	Sys->entry_stop = 0 ;
	vs_w->vs_st = VS_APPEAR ;
}

/*==============================================================*/
/*			The entrances: the point players don't push			*/
/*==============================================================*/
static void vs_move_appear( VS_SYS_WORK *vs_w )
{
	vs_w->team_w[0][0]->push_ng_timer = vs_w->team_w[1][0]->push_ng_timer = 1 ;
	if( -- vs_w->vs_timer > 0 ) return ;
	vs_w->vs_timer = 90 ;	/* set over at once */
	vs_w->vs_timer = 250 ;
	vs_w->vs_st = VS_READY ;
	vs_w->ctrl_flag = CTRL_WALK ;
	vs_msg_set( 0 ) ;
}

/*==============================================================*/
/*			The start message, then the fight					*/
/*==============================================================*/
static void vs_move_ready( VS_SYS_WORK *vs_w )
{
	if( vs_w->vs_timer == 60 ) vs_msg_set( 1 ) ;
	if( -- vs_w->vs_timer > 0 ) return ;
	scr_excep_clr() ;
	pl_work[0].pl_new_lvbt = pl_work[0].pl_last_lvbt = pl_work[0].pad_sw.now & ( KEY_LEVER | KEY_BUTTON | KEY_START ) ;
	pl_work[1].pl_new_lvbt = pl_work[1].pl_last_lvbt = pl_work[1].pad_sw.now & ( KEY_LEVER | KEY_BUTTON | KEY_START ) ;
	vs_w->ctrl_flag = CTRL_PLAY | CTRL_NO_THROW ;
	vs_w->vs_timer = 60 ;
	vs_w->win_skip_flag = 0 ;
	vs_w->vs_st = VS_FIGHT ;
	if( vs_w->round_cnt && vs_w->game_mode == 8 && Sys->boss_flag ){
		stream_stop() ;
		s3l_fade_in_set( 1 ) ;
		stream_req( vs_w->round_cnt == 1 ? BOSS2_STREAM : BOSS3_STREAM ) ;
		stream_start() ;
	}
}

/*==============================================================*/
/*			The fight, until a KO or time over					*/
/*==============================================================*/
static void vs_move_fight( VS_SYS_WORK *vs_w )
{
	if( vs_w->vs_timer ){
		if( -- vs_w->vs_timer <= 0 ) vs_w->ctrl_flag = CTRL_PLAY ;
	}
	if( !ko_ck( vs_w ) ){
		if( round_time_ck( vs_w ) ) return ;
		time_over_ck( vs_w ) ;
	}
	round_end_set( vs_w ) ;
}

/*==============================================================*/
/*			A team with no vital left loses						*/
/*==============================================================*/
static int ko_ck( VS_SYS_WORK *vs_w )
{
	Sint16 vital0, vital1 ;

#ifdef TARGET_DC	/* a home rule: one character a side */
	if( Sys->one_char ){
		vital0 = pl_work[vs_w->one_char_no[0]].vital_new ;
		vital1 = pl_work[vs_w->one_char_no[1]].vital_new ;
	} else {
		vital0 = pl_work[0].vital_new + pl_work[2].vital_new + pl_work[4].vital_new ;
		vital1 = pl_work[1].vital_new + pl_work[3].vital_new + pl_work[5].vital_new ;
	}
#else
	vital0 = pl_work[0].vital_new + pl_work[2].vital_new + pl_work[4].vital_new ;
	vital1 = pl_work[1].vital_new + pl_work[3].vital_new + pl_work[5].vital_new ;
#endif
	if( vital0 + vital1 == 0 ) return draw_set( vs_w ) ;
	if( !vital1 ) return win_set_1p( vs_w ) ;
	if( !vital0 ) return win_set_2p( vs_w ) ;
	return 0 ;
}

/*==============================================================*/
/*			Time over: the team with more vital wins			*/
/*==============================================================*/
static void time_over_ck( VS_SYS_WORK *vs_w )
{
	Sint16 vital0, vital1 ;
	PLAYER_WORK *pl_w ;

	vs_w->time_over = 1 ;
#ifdef TARGET_DC
	if( Sys->one_char ){
		vital0 = pl_work[vs_w->one_char_no[0]].vital_new ;
		vital1 = pl_work[vs_w->one_char_no[1]].vital_new ;
	} else {
		vital0 = pl_work[0].vital_new + pl_work[2].vital_new + pl_work[4].vital_new ;
		vital1 = pl_work[1].vital_new + pl_work[3].vital_new + pl_work[5].vital_new ;
	}
#else
	vital0 = pl_work[0].vital_new + pl_work[2].vital_new + pl_work[4].vital_new ;
	vital1 = pl_work[1].vital_new + pl_work[3].vital_new + pl_work[5].vital_new ;
#endif
	if( vital0 == vital1 ){
		draw_set( vs_w ) ;
		return ;
	}
	if( vital0 > vital1 ) win_set_1p( vs_w ) ;
	else win_set_2p( vs_w ) ;
	pl_w = vs_w->team_w[vs_w->winner_id][0] ;
	if( !Sys->vs_flag && pl_w->pl_type == PL_ABYSS2 && pl_w->cpu_flag ) vs_w->winner_id ^= 1 ;
}

/*==============================================================*/
static int win_set_1p( VS_SYS_WORK *vs_w )
{
	vs_w->winner_id = 0 ;
	return 1 ;
}

/*==============================================================*/
static int win_set_2p( VS_SYS_WORK *vs_w )
{
	vs_w->winner_id = 1 ;
	return 1 ;
}

/*==============================================================*/
static int draw_set( VS_SYS_WORK *vs_w )
{
	vs_w->winner_id = -1 ;
	return 1 ;
}

/*==============================================================*/
/*			Clear a player's commands at the fight's end		*/
/*==============================================================*/
static void pl_round_end_clr( PLAYER_WORK *pl_w )
{
	memset( &pl_w->dash_w, 0, sizeof( COM_WORK ) * 2 ) ;
	pl_w->win_flag = 0 ;
	pl_w->win_wait = 4 ;
	pl_w->fly_flag = 0 ;
}

/*==============================================================*/
/*			The fight is over: the result, its message and		*/
/*			the last hit's bonus. kind is how it ended;			*/
/*			only the home game reads it							*/
/*==============================================================*/
/* Nothing reads bonus; with no statement after kind in those arms the loop takes another shape. */
static void round_end_set( VS_SYS_WORK *vs_w )
{
	PLAYER_WORK *pl_w ;
	PLAYER_WORK *em ;
	HIT_DATA *hd ;
	int flag ;
	int kind ;
	int bonus ;
	int i ;

	vs_w->ctrl_flag = CTRL_NO_INPUT ;
	vs_w->vs_st = VS_END_WAIT ;
	trophy_ev( TR_EV_FIGHT_END, 0 ) ;	/* the KO's attacker and hit, the team hyper's bits, before they are cleared */
	vs_w->pose_wait_timer = 150 ;
	vs_w->vs_timer = 360 ;
#ifdef TARGET_DC
	if( 0 ) vs_w->vs_timer = 360 ;	/* left out of the build */
#endif
	for( i = 0 ; i < 6 ; i ++ ) pl_round_end_clr( &pl_work[i] ) ;
	kind = 0 ;
	if( vs_w->time_over ){
		vs_res_set( 2 ) ;
		kind = 4 ;
	} else {
		vs_msg_set( 2 ) ;
		if( vs_w->winner_id >= 0 ){
			flag = 0 ;
			em = vs_w->ko_at_w ;
			if( em && em->pl_type == PL_HAYATO ) flag = ( ( int ( * )( PLAYER_WORK * ) )em->pl_tbl[TBL_EX0] )( em ) ;
			pl_w = vs_w->team_w[vs_w->winner_id][0] ;
			if( ( hd = vs_w->ko_hit_data ) ){
				if( ( hd->atck_kind & A_HYPER ) || flag ){
					flash_finish_set() ;
					finish_ef_set() ;
					if( vs_w->team_hyper_flag && vs_w->be_cnt[vs_w->winner_id] > 1 ){
						if( vs_w->be_cnt[vs_w->winner_id] > 2 ) vs_w->bonus_lo = 0x50000000 ;
						else vs_w->bonus_lo = 0x30000000 ;
						vs_w->bonus_hi = 0 ;
						kind = 2 ;
						bonus = 2 ;
					} else if( pl_w->team_type == 6 ){
						vs_w->bonus_hi = 0 ;
						vs_w->bonus_lo = 0x70000000 ;
						kind = 3 ;
						bonus = 3 ;
					} else {
						vs_w->bonus_hi = 0 ;
						vs_w->bonus_lo = 0x10000000 ;
						kind = 1 ;
						bonus = 1 ;
					}
					score_add( pl_w, vs_w->bonus_hi, vs_w->bonus_lo ) ;
					em = vs_w->ko_at_w ;
					if( em && em->pl_type == PL_AKUMA && vs_w->ko_atck_no == 34 ) pl_voice_req( em, 32 ) ;
					else pl_se_req( em, 65 ) ;
					na_req( 32 ) ;
				} else {
					pl_se_req( pl_w, 66 ) ;
					na_req( 31 ) ;
					kind = 0 ;
				}
			}
		}
		vs_w->slow_bit = SLOW_HALF ;
		Sys->hyper_bg = 0 ;
		vs_w->hyper_bg_req = 0 ;
	}
	if( vs_w->winner_id < 0 ){
		kind = 5 ;
		if( vs_w->time_over ) kind = 6 ;
	}
#ifdef TARGET_DC
	vs_w->end_kind = kind ;
	win_pts_add( kind ) ;
#endif
	Sys->entry_stop = 1 ;
	vs_w->vs_end_flag = 1 ;
	if( vs_w->winner_id >= 0 ){
		pl_w = vs_w->team_w[vs_w->winner_id][0] ;
		if( !pl_w->cpu_flag && vs_w->game_mode == 8 && Sys->boss_flag ){
			if( vs_w->round_cnt == 2 ){
				if( !Sys->vs_flag ){
					Sys->ending_flag = 1 ;
					Sys->name_stop = 1 ;
					vs_w->ending_wait_flag = 1 ;
					vs_w->ending_wait_timer = 60 ;
					hyper_ef_set( vs_w->team_w[vs_w->winner_id][0], 7 ) ;
					flash_ending_set() ;
				}
			} else {
				Sys->entry_stop = 0 ;
				vs_w->vs_end_flag = 0 ;
			}
		}
	}
	Sys->entry_stop = 1 ;
	win_cnt_set( vs_w ) ;
}

/*==============================================================*/
/*			The winner's pose: wait for every player to			*/
/*			finish what it is doing								*/
/*==============================================================*/
static void vs_move_end_wait( VS_SYS_WORK *vs_w )
{
	int i ;

	if( vs_w->game_stop ) return ;
	if( vs_w->ending_wait_flag ){
		if( -- vs_w->ending_wait_timer > 0 ) return ;
		vs_w->ending_wait_flag = 0 ;
	}
	if( flash_flag_get() ) return ;
	if( Sys->hyper_bg ) return ;
	if( -- vs_w->vs_timer > 0 ){
		if( vs_w->pose_wait_timer ){
			if( -- vs_w->pose_wait_timer > 0 ) return ;
		}
		vs_w->slow_bit = 0 ;
		for( i = 0 ; i < 6 ; i ++ ){
			if( pl_end_wait_ck( &pl_work[i] ) ) return ;
		}
	}
	vs_w->slow_bit = 0 ;
	win_mes_set() ;
	cpu_level_perfect() ;
	if( vs_w->winner_id > 0 || vs_w->time_over ) vs_w->ctrl_flag = CTRL_NO_INPUT | CTRL_NO_THROW ;
	vs_w->vs_st = VS_WIN ;
	vs_w->vs_timer = 130 ;
}

/*==============================================================*/
/*			The winner's message								*/
/*==============================================================*/
static void win_mes_set( void )
{
	if( vs_sys_w->winner_id < 0 ){
		vs_res_set( 0 ) ;
		return ;
	}
	if( Sys->play_side == 3 ){
		vs_res_set( vs_sys_w->winner_id + 6 ) ;
		return ;
	} else if( Sys->play_side & 1 << vs_sys_w->winner_id ) vs_res_set( 4 ) ;
	else vs_res_set( 5 ) ;
}

/*==============================================================*/
/*			After the pose: the next fight, or the special		*/
/*			mode's next stage									*/
/*==============================================================*/
static void vs_move_win( VS_SYS_WORK *vs_w )
{
	PLAYER_WORK *pl_w ;
	Sint16 vital ;

	if( -- vs_w->vs_timer > 0 ) return ;
	combo_reset( vs_w->team_w[0][0] ) ;
	combo_reset( vs_w->team_w[0][1] ) ;
	combo_reset( vs_w->team_w[0][2] ) ;
	combo_reset( vs_w->team_w[1][0] ) ;
	combo_reset( vs_w->team_w[1][1] ) ;
	combo_reset( vs_w->team_w[1][2] ) ;
	vs_w->round_cnt ++ ;
	if( vs_w->winner_id >= 0 ){
		pl_w = !vs_w->winner_id ? vs_w->team_w[1][0] : vs_w->team_w[0][0] ;
		if( vs_w->game_mode == 8 && Sys->boss_flag && FLAG_CK( pl_w->pl_bit, PLB0( PL_ABYSS1 ) | PLB0( PL_ABYSS2 ), 0 ) ){
			vs_w->ctrl_flag = CTRL_NO_INPUT ;
			vs_w->vs_timer = 360 ;
			vs_w->vs_st = VS_BOSS ;
			return ;
		}
	}
	vs_w->vs_timer = 120 ;
	vs_w->vs_st = VS_BONUS ;
	s3l_fade_out_set( 60 ) ;
	if( vs_w->winner_id >= 0 ){
		pl_w = vs_w->team_w[0][0] ;
		if( vs_w->winner_id ) pl_w = vs_w->team_w[1][0] ;
		if( !pl_w->cpu_flag ){
			vital = vs_w->team_w[pl_w->pl_no][0]->vital_new ;
			vital += vs_w->team_w[pl_w->pl_no][1]->vital_new ;
			vital += vs_w->team_w[pl_w->pl_no][2]->vital_new ;
			if( vital == FULL_VITAL ) vs_res_set( 3 ) ;
			else vs_res_set( 0x83 ) ;
			return ;
		}
	}
	vs_w->vs_st = VS_EXIT ;
	if( vs_w->game_mode == 8 && Sys->boss_flag && vs_w->round_cnt == 3 ) vs_w->vs_timer += 90 ;
}

/*==============================================================*/
/*			The special mode: the boss changes					*/
/*==============================================================*/
static void vs_move_boss( VS_SYS_WORK *vs_w )
{
	PLAYER_WORK *pl_w ;
	int i ;

	if( -- vs_w->vs_timer > 0 ){
		for( i = 0 ; i < 6 ; i ++ ){
			if( pl_end_wait_ck( &pl_work[i] ) ) return ;
		}
	}
	round_time_init() ;
	pl_w = !vs_w->winner_id ? vs_w->team_w[1][0] : vs_w->team_w[0][0] ;
	if( vs_w->game_mode == 8 && Sys->boss_flag && FLAG_CK( pl_w->pl_bit, PLB0( PL_ABYSS1 ) | PLB0( PL_ABYSS2 ), 0 ) ){
		if( pl_w->pl_type == PL_ABYSS1 ) pl_boss_change( 0 ) ;
		else pl_boss_change( 1 ) ;
		s3l_fade_out_set( 60 ) ;
	}
	vs_w->vs_st = VS_INIT ;
}

/*==============================================================*/
/*			The fade out										*/
/*==============================================================*/
static void vs_move_bonus( VS_SYS_WORK *vs_w )
{
	if( -- vs_w->vs_timer > 0 ) return ;
	vs_w->speed_rate = vs_w->speed_cnt = vs_w->speed_flag = 0 ;
	vs_w->vs_timer = 0 ;
	vs_w->vs_st = VS_EXIT ;
	if( Sys->ending_flag ){
		vs_w->vs_timer = 390 ;
		work_list_kill( W_SYS ) ;
		work_list_kill( W_FRONT ) ;
	}
}

/*==============================================================*/
/*			The match is over									*/
/*==============================================================*/
#ifdef HOST_PORT
#define ANSWER_NAME( a )	( ( a ) == 1 ? "KEEP TEAM" : ( a ) == 2 ? "CHANGE TEAM" : ( a ) == 3 ? "QUIT" : "none" )
/* the button glyphs drawn over the game's screen (render/rd_vgl.c's, weak: the program has none of its headers) */
void rd_vgl_game_item( int kind, int arg, const char *s, float gx, float gy, float height, float alpha ) ;
#pragma weak rd_vgl_game_item
/* the wide screen's extra past a side (nl_obj.c's; 0 on 4:3): the glyphs moved out with their side's words */
float host_wide_side_x( int side ) ;
#pragma weak host_wide_side_x
#define REMATCH_GI_GLYPH	4	/* RD_GI_GLYPH; the glyphs 1 the triangle, 2 the cross, 3 the circle, + 16 lit */
/* the columns, in the print's units (4 dots; a letter 3): each side's under its player's name (the port's, 44 dots in
   from its side: render/rd_vgl.c), the left one from it on, the right one to it, the glyphs outside them */
#define REMATCH_LEFT	11
#define REMATCH_RIGHT	149

/* one side's answer line: its words and its button's glyph (lit once chosen) on the outer side, a space from the
   words: player 1's at their left, player 2's at their right (the words still under the names) */
static void rematch_line( int side, int y, int lit, const char *s, int glyph )
{
	int n = 0, x ;
	float gx ;

	while( s[n] ) n ++ ;
	x = side ? REMATCH_RIGHT - n * 3 : REMATCH_LEFT ;
	gx = side ? REMATCH_RIGHT * 4.0f + 19.0f : REMATCH_LEFT * 4.0f - 16.0f ;	/* the right words end some dots past their column */
	if( host_wide_side_x ) gx += host_wide_side_x( side ? 1 : -1 ) ;
	STrPrint( x, y | MES_Y_SIDE, 11, "%s", s ) ;	/* the colour of 1P / 2P (the green bar marks the answer) */
	if( rd_vgl_game_item ) rd_vgl_game_item( REMATCH_GI_GLYPH, glyph | ( lit ? 16 : 0 ), "", gx, y * 4.0f + 8.0f,
						13.0f, 1.0f ) ;
}

/* an answer's words and glyph */
#define ANSWER_GLYPH( a )	( ( a ) == 1 ? 2 : ( a ) == 2 ? 3 : 1 )
#define ANSWER_LEN( a )		( ( a ) == 1 ? 9 : ( a ) == 2 ? 11 : 4 )
#define ANSWER_ROW( a )		( ( a ) == 1 ? 64 : ( a ) == 2 ? 72 : 80 )	/* its line, as asked */
#define REMATCH_FLASH	30	/* the frames an answer's green bar blinks, the question kept up for them */

/* the mods' REMATCH (ports/MODS.md): a VERSUS match between two players over, its win screen plays (ranking.c: the
   arcade's event game's 1P / 2P WIN and the team, any button ending it) and the question comes over its last frame,
   in the pause's boxes (vs_rematch_disp): each side keeps its team (cross: the menus' L.KICK), changes it (circle:
   H.KICK) or quits (triangle: H.PUNCH), in 10 seconds; the select then picks each team kept (both kept, the stage is
   still the players' to choose). A QUIT from either side ends the session as START on the select does (back to the
   rooms' menu). Its state is the host's (the game's data keep the disc's layout), kept with a network session's saves:
   the answers come from the buttons of both, the same on both consoles */

/* the match over (VS_EXIT): the teams and the stage noted while the fight's works still hold them, the win screen
   next (s_play.c's play_end keeps the ranking for it) */
static void rematch_note( void )
{
	extern void host_log( const char *fmt, ... ) ;
	HOST_REMATCH *rm = host_rematch() ;
	int i ;

	rm->asking = 0 ;
	rm->answer[0] = rm->answer[1] = 0 ;
	rm->keep = 0 ;
	for( i = 0 ; i < 6 ; i ++ ){
		rm->type[i] = pl_work[i].load_type ;
		rm->color[i] = pl_work[i].load_color ;
		rm->personal[i] = pl_work[i].pl_personal ;
	}
	rm->handicap[0] = pl_work[0].handicap ;
	rm->handicap[1] = pl_work[1].handicap ;
	rm->speed = Sys->game_speed ;
	for( i = REMATCH_RECENT - 1 ; i > 0 ; i -- ) rm->recent[i] = rm->recent[i - 1] ;
	rm->recent[0] = stage_no ;
	if( rm->recent_n < REMATCH_RECENT ) rm->recent_n ++ ;
	rm->win_screen = 1 ;
	rm->win_skip = 0 ;
	host_log( "rematch: the match over (stage %d, winner %d): its win screen", stage_no, vs_sys_work.winner_id ) ;
}

/* the win screen over (ranking.c's ranking_end, each frame): the question; 1 while it is up, 2 for a QUIT (the game
   reset to its title), 0 when answered (the select next). Its boxes open first as the pause's window does; each
   answer taken sounds and blinks its green bar, and the question stays up until both blinks are over */
int vs_rematch_ask( void )
{
	extern void host_log( const char *fmt, ... ) ;
	HOST_REMATCH *rm = host_rematch() ;
	Uint16 sw ;
	int side, n, a, done ;

	if( !rm->asking ){
		rm->asking = 1 ;
		rm->answer[0] = rm->answer[1] = 0 ;
		rm->flash[0] = rm->flash[1] = 0 ;
		rm->keep = 0 ;
		rm->timer = 600 ;
		rm->open_timer = 10 ;
		host_log( "rematch: asked (stage %d)", rm->recent[0] ) ;
	}
	if( rm->open_timer ){
		rm->open_timer -- ;	/* the boxes opening: the words once open */
		return 1 ;
	}
#define REMATCH_DONE()	( rm->answer[0] == 3 || rm->answer[1] == 3 || ( rm->answer[0] && rm->answer[1] ) || !rm->timer )
	done = REMATCH_DONE() ;
	for( side = 0 ; side < 2 && !done ; side ++ ){
		if( rm->answer[side] ) continue ;
		sw = sw_work[side].on ;
		if( sw & KEY_LK ) rm->answer[side] = 1 ;
		else if( sw & KEY_HK ) rm->answer[side] = 2 ;
		else if( sw & KEY_HP ) rm->answer[side] = 3 ;
		else continue ;
		rm->flash[side] = REMATCH_FLASH ;
		na_req( 2 ) ;
		host_log( "rematch: %dP %s", side + 1, ANSWER_NAME( rm->answer[side] ) ) ;
	}
	done = REMATCH_DONE() ;
#undef REMATCH_DONE
	if( rm->flash[0] ) rm->flash[0] -- ;
	if( rm->flash[1] ) rm->flash[1] -- ;
	if( !done && rm->timer ) rm->timer -- ;
	STrPrint( 68, 10, 19, "REMATCH?" ) ;	/* above the win screen's 1P / 2P WIN */
	for( side = 0 ; side < 2 ; side ++ ){
		a = rm->answer[side] ;
		STrPrint( side ? 132 : 22, 52 | MES_Y_SIDE, 11, "%dP", side + 1 ) ;	/* centred in its box */
		/* the three lines where they are, the answer's glyph lit and its green bar over it (vs_rematch_disp) */
		rematch_line( side, 64, a == 1, "KEEP TEAM", 2 ) ;
		rematch_line( side, 72, a == 2, "CHANGE TEAM", 3 ) ;
		rematch_line( side, 80, a == 3, "QUIT", 1 ) ;
	}
	/* the seconds left, centred (one digit or two) */
	n = ( rm->timer + 59 ) / 60 ;
	STrPrint( n >= 10 ? 77 : 78, 96, 11, "%d", n ) ;
	if( !done || rm->flash[0] || rm->flash[1] ) return 1 ;
	rm->asking = 0 ;
	rm->win_screen = 0 ;
	rm->win_skip = 0 ;
	if( rm->answer[0] == 3 || rm->answer[1] == 3 ){
		/* QUIT: the session over, as START on the select ends it (select.c): the mode menu, where it ends */
		rm->answer[0] = rm->answer[1] = 0 ;
		rm->keep = 0 ;
		na_req( 3 ) ;
		Sys->quit_flag = 1 ;
		soft_reset( 0 ) ;
		SysTransReset() ;	/* the question's words and boxes not kept up over the reset's frames (soft_reset( 1 ) would
							   also clear the save's points) */
		Sys->ended_mode = Sys->home_mode ;
		return 2 ;
	}
	if( !rm->timer ) host_log( "rematch: time out (1P %s, 2P %s)", ANSWER_NAME( rm->answer[0] ), ANSWER_NAME( rm->answer[1] ) ) ;
	if( rm->answer[0] == 1 ) rm->keep |= 1 ;
	if( rm->answer[1] == 1 ) rm->keep |= 2 ;
	if( rm->keep == 3 ) rm->keep |= 4 ;
	return 0 ;
}

/* a strip's four corners (left, top, right, bottom) in one colour above, one below, at depth z */
static void rematch_quad( NLVERTEX00 *v, Float x0, Float y0, Float x1, Float y1, Float z, Uint32 top, Uint32 bottom )
{
#ifdef TARGET_DC
	x0 += option_w.adjust_x ;
	x1 += option_w.adjust_x ;
	y0 += option_w.adjust_y ;
	y1 += option_w.adjust_y ;
#endif
	v[0].x = v[2].x = x0 ;
	v[1].x = v[3].x = x1 ;
	v[0].y = v[1].y = y0 ;
	v[2].y = v[3].y = y1 ;
	v[0].z = v[1].z = v[2].z = v[3].z = z ;
	v[0].col = v[1].col = top ;
	v[2].col = v[3].col = bottom ;
	nlDispStripTrnsl( 4, v ) ;
}

/* the question's boxes, as the pause's (pl_sw.c's pause_disp: the screen darkened, the window opening from its centre
   in 10 frames, a white edge 4 dots out, the blue going lighter down, the green bar under the line chosen): one a side
   about its words, moved out with them on a screen wider than 4:3. Run by SysTrans after the win screen's scene
   (ranking.c), its words over them */
void vs_rematch_disp( void )
{
	HOST_REMATCH *rm = host_rematch() ;
	NLVERTEX00 v[4] ;
	Float w = host_wide_side_x ? host_wide_side_x( 1 ) : 0.0f, cx, hw, hh, rate, x0, x1, y ;
	int side, a, n ;

	if( !rm->asking ) return ;
	rematch_quad( v, -w - 8.0f, -8.0f, 648.0f + w, 488.0f, 0.99f, 96u << 24, 96u << 24 ) ;
	rate = ( 10 - rm->open_timer ) / 10.0f ;
	for( side = 0 ; side < 2 ; side ++ ){
		/* the glyphs' column (16 dots outside the words) to the longest words' end (CHANGE TEAM), the 1P / 2P line to
		   the QUIT line: 12 to 188 dots (452 to 628 on the right), 196 to 348 */
		cx = ( side ? 540.0f : 100.0f ) + ( side ? w : -w ) ;
		hw = 88.0f * rate ;
		hh = 76.0f * rate ;
		rematch_quad( v, cx - hw - 4.0f, 272.0f - hh - 4.0f, cx + hw + 4.0f, 272.0f + hh + 4.0f, 0.98f, 0xffffffff,
					  0xffffffff ) ;
		rematch_quad( v, cx - hw, 272.0f - hh, cx + hw, 272.0f + hh, 0.97f, 0xff0000ee, 0xff00b4ff ) ;
		a = rm->answer[side] ;
		if( rm->open_timer || !a || ( rm->flash[side] & 4 ) ) continue ;
		/* the answer, on its own line: the green bar under its words, as the pause's cursor (blinking just taken) */
		n = ANSWER_LEN( a ) ;
		y = ANSWER_ROW( a ) * 4.0f ;
		x0 = side ? ( REMATCH_RIGHT - n * 3 ) * 4.0f : REMATCH_LEFT * 4.0f ;
		x1 = side ? REMATCH_RIGHT * 4.0f + 3.0f : ( REMATCH_LEFT + n * 3 ) * 4.0f ;
		x0 += side ? w : -w ;
		x1 += side ? w : -w ;
		rematch_quad( v, x0 - 4.0f, y - 2.0f, x1 + 4.0f, y + 17.0f, 0.96f, 0xff00ff15, 0xff00ff15 ) ;
	}
}
#endif

static void vs_move_exit( VS_SYS_WORK *vs_w )
{
	if( vs_w->vs_timer > 0 && -- vs_w->vs_timer > 0 ) return ;
#ifdef HOST_PORT
	/* REMATCH: a Versus match between two players over, its win screen next, the question after it (ranking.c) */
	if( rematch_on() && Sys->home_mode == HOME_VERSUS && Sys->play_side == 3 && !host_rematch()->win_screen )
		rematch_note() ;
#endif
	Sys->routine_1 = 3 ;
}

/*==============================================================*/
#ifdef TARGET_DC
void vs_rule_set( VS_SYS_WORK *vs_w )
#else
static void vs_rule_set( VS_SYS_WORK *vs_w )
#endif
{
	vs_w->speed_rate = 6 ;
	vs_w->speed_cnt = 1 ;
	vs_w->speed_flag = 0 ;
	switch( Sys->game_speed ){
	case 0 :
		vs_w->speed_rate = 6 ;
		vs_w->speed_cnt = 1 ;
		break ;
	case 1 :
		vs_w->speed_rate = 4 ;
		vs_w->speed_cnt = 1 ;
		break ;
	case 2 :
		vs_w->speed_rate = 2 ;
		vs_w->speed_cnt = 1 ;
		break ;
	}
}

/*==============================================================*/
/*			1 while a player is still busy with an act the		*/
/*			win pose must wait for								*/
/*==============================================================*/
static Uint8 pl_end_wait_ck( PLAYER_WORK *pl_w )
{
	int act ;

	if( !pl_w->be_flag ) return 0 ;
	if( pl_w->pl_type == PL_ABYSS1 && !pl_w->vital_new ){
		if( pl_w->act_st == N_DOWN ) goto end ;
		return 1 ;
	} else {
		if( pl_w->routine_1 ) return 1 ;
		if( ( act = pl_w->act_st ) != N_DOWN && act && act != N_WIN ) return 1 ;
	}
end:
	return 0 ;
}

/****************************************************************/
void side_flag_clr( void )
{
	vs_sys_work.land_flag = 0 ;
	vs_sys_work.wall_flag = 0 ;
}

/****************************************************************/
int side_flag_get( int side )
{
	static int ( *side_flag_jmp[2] )( void ) = {
		land_flag_get, wall_flag_get,
	} ;

	return side_flag_jmp[side]() ;
}

/*==============================================================*/
static int land_flag_get( void )
{
	return vs_sys_work.land_flag ;
}

/*==============================================================*/
static int wall_flag_get( void )
{
	return vs_sys_work.wall_flag ;
}

/*==============================================================*/
/*			Count the winner's wins in a row					*/
/*==============================================================*/
static void win_cnt_set( VS_SYS_WORK *vs_w )
{
	int side ;

	if( vs_w->vs_end_flag ){
		if( Sys->vs_flag ){
			if( vs_w->winner_id < 0 ){
#ifdef HOST_PORT	/* with REMATCH each side's wins add up: a loss or a draw takes none away */
				if( rematch_on() ) return ;
#endif
				vs_w->win_cnt[0] = vs_w->win_cnt[1] = 0 ;
			} else {
				side = 0 ;
				if( vs_w->winner_id ) side = 1 ;
				if( pl_work[vs_w->winner_id].cpu_flag ) return ;
				if( ++ vs_w->win_cnt[side] > 99 ) vs_w->win_cnt[side] = 99 ;
#ifdef HOST_PORT
				if( rematch_on() ) return ;
#endif
				vs_w->win_cnt[side ^ 1] = 0 ;
			}
		} else if( vs_w->winner_id < 0 ){
			/* a draw changes nothing */
		} else if( !vs_w->ko_cnt[vs_w->winner_id] ){
			vs_w->no_ko_cnt[vs_w->winner_id] ++ ;
		} else {
			vs_w->no_ko_cnt[vs_w->winner_id] = 0 ;
		}
	}
}

/*==============================================================*/
static void round_time_init( void )
{
#ifdef TARGET_DC	/* the home game's setting */
	static Sint8 round_time_tbl[4] = { 30, 60, 99, 99 } ;

	vs_sys_work.round_time = vs_sys_work.cpu_time = round_time_tbl[Sys->round_time_no] ;
#else
	vs_sys_work.round_time = vs_sys_work.cpu_time = 99 ;
#endif
	time_frame_set( &vs_sys_work ) ;
}

/*==============================================================*/
/*			The clock: 0 when it has run out					*/
/*==============================================================*/
static int round_time_ck( VS_SYS_WORK *vs_w )
{
	if( vs_w->game_stop == 0 ){
		if( !-- vs_w->time_frame ){
			if( !vs_w->round_time ) return 0 ;
			vs_w->team_w[0][0]->fight_sec ++ ;
			vs_w->team_w[1][0]->fight_sec ++ ;
#ifdef TARGET_DC	/* the home game's clock can be off */
			if( Sys->round_time_no != 3 && vs_w->round_time > 0 ){
#else
			if( vs_w->round_time > 0 ){
#endif
				vs_w->round_time -- ;
				if( vs_w->round_time == 10 || vs_w->round_time == 20 ) na_req( 24 ) ;
			}
			if( vs_w->cpu_time > 0 ) vs_w->cpu_time -- ;
			time_frame_set( vs_w ) ;
		}
	}
	return 1 ;
}

/*==============================================================*/
/*			The frames in a second of the clock, by the			*/
/*			speed setting										*/
/*==============================================================*/
static void time_frame_set( VS_SYS_WORK *vs_w )
{
	static Uint8 time_frame_tbl[4] = { 180, 120, 90, 70 } ;

	vs_w->time_frame = vs_w->time_frame_max = time_frame_tbl[Sys->time_speed] ;
}

/****************************************************************/
/*			Run in each frame of a win pose: 1 when the pose	*/
/*			must end											*/
/****************************************************************/
int pl_win_end_ck( PLAYER_WORK *pl_w )
{
	VS_SYS_WORK *vs_w = &vs_sys_work ;

	if( vs_w->vs_st < VS_WIN ) goto end ;
	if( Sys->ending_flag ) goto keep ;
#ifdef TARGET_DC
	if( Sys->one_char ) goto keep ;
#endif
	if( vs_w->winner_id < 0 ) return 0 ;
	if( vs_w->winner_id != pl_w->pl_no ) return 0 ;
	if( vs_w->time_over ) return 0 ;
	if( vs_w->be_cnt[pl_w->pl_no] != 1 ) return 0 ;
	if( ABYSS_CK( pl_w->target_w ) ) return 0 ;
	if( pl_w->win_wait ){
		pl_w->win_wait -- ;
		goto keep ;
	}
	if( !( pl_w->pl_new_lvbt & KEY_START ) ) return 0 ;
	vs_w->ctrl_flag = CTRL_PLAY ;
	vs_w->win_skip_flag = 1 ;
	pl_w->win_flag |= 0x80 ;
end:
	pl_dir_set( pl_w ) ;
	pl_color_set( pl_w, 1 ) ;
	SCR_EXCEP_SET ;
	return 1 ;
keep:
	pl_w->catch_ng_timer = 3 ;
	pl_w->dm_flag = 0 ;
	return 0 ;
}

/*==============================================================*/
/*			Players left in act 22 stand						*/
/*==============================================================*/
static void pl_stand_all( void )
{
	int i ;
	PLAYER_WORK *pl_w ;

	for( i = 0 ; i < 6 ; i ++ ){
		pl_w = &pl_work[i] ;
		if( pl_w->act_st == N_WIN ) pl_stand_ret( pl_w ) ;
	}
}

#ifdef TARGET_DC
/* the points a win earns for the shop, by how the fight ended */
static int win_pts_tbl[7] = { 100, 120, 150, 200, 50, 0, 0 } ;

/* the characters' names for the home rule of one character a side: as the Japanese game has
   them, set left and set right, then as the others have them */
static char *pl_name_j_tbl[59] = {
	"RYU             ", "ZANGIEF         ", "GUILE           ", "MORRIGAN        ",
	"ANAKARIS        ", "STRIDER HIRYU   ", "CYCLOPS         ", "WOLVERINE       ",
	"PSYLOCKE        ", "ICEMAN          ", "ROGUE           ", "CAPTAIN AMERICA ",
	"SPIDER-MAN      ", "HULK            ", "VENOM           ", "DOCTOR DOOM     ",
	"TRON            ", "JILL            ", "HAYATO          ", "RUBY HEART      ",
	"SONSON          ", "AMINGO          ", "MARROW          ", "CABLE           ",
	"ABYSS           ", "ABYSS           ", "ABYSS           ", "CHUN-LI         ",
	"ROCKMAN         ", "ROLL            ", "GOUKI           ", "BULLETA         ",
	"FELICIA         ", "NASH            ", "SAKURA          ", "DAN             ",
	"CAMMY           ", "DHALSIM         ", "VEGA            ", "KEN             ",
	"GAMBIT          ", "JUGGERNAUT      ", "STORM           ", "SABRETOOTH      ",
	"MAGNETO         ", "SHUMA-GORATH    ", "WAR MACHINE     ", "SILVER SAMURAI  ",
	"OMEGA RED       ", "SPIRAL          ", "COLOSSUS        ", "IRON MAN        ",
	"SENTINEL        ", "BLACKHEART      ", "THANOS          ", "JIN             ",
	"CAPTAIN COMMANDO", "WOLVERINE       ", "KOBUN           ",
} ;

static char *pl_name_j_r_tbl[59] = {
	"             RYU", "         ZANGIEF", "           GUILE", "        MORRIGAN",
	"        ANAKARIS", "   STRIDER HIRYU", "         CYCLOPS", "       WOLVERINE",
	"        PSYLOCKE", "          ICEMAN", "           ROGUE", " CAPTAIN AMERICA",
	"      SPIDER-MAN", "            HULK", "           VENOM", "     DOCTOR DOOM",
	"            TRON", "            JILL", "          HAYATO", "      RUBY HEART",
	"          SONSON", "          AMINGO", "          MARROW", "           CABLE",
	"           ABYSS", "           ABYSS", "           ABYSS", "         CHUN-LI",
	"         ROCKMAN", "            ROLL", "           GOUKI", "         BULLETA",
	"         FELICIA", "            NASH", "          SAKURA", "             DAN",
	"           CAMMY", "         DHALSIM", "            VEGA", "             KEN",
	"          GAMBIT", "      JUGGERNAUT", "           STORM", "      SABRETOOTH",
	"         MAGNETO", "    SHUMA-GORATH", "     WAR MACHINE", "  SILVER SAMURAI",
	"       OMEGA RED", "          SPIRAL", "        COLOSSUS", "        IRON MAN",
	"        SENTINEL", "      BLACKHEART", "          THANOS", "             JIN",
	"CAPTAIN COMMANDO", "       WOLVERINE", "           KOBUN",
} ;

static char *pl_name_e_tbl[59] = {
	"RYU             ", "ZANGIEF         ", "GUILE           ", "MORRIGAN        ",
	"ANAKARIS        ", "STRIDER HIRYU   ", "CYCLOPS         ", "WOLVERINE       ",
	"PSYLOCKE        ", "ICEMAN          ", "ROGUE           ", "CAPTAIN AMERICA ",
	"SPIDER-MAN      ", "HULK            ", "VENOM           ", "DOCTOR DOOM     ",
	"T.BONNE         ", "JILL            ", "HAYATO          ", "RUBY HEART      ",
	"SONSON          ", "AMINGO          ", "MARROW          ", "CABLE           ",
	"ABYSS           ", "ABYSS           ", "ABYSS           ", "CHUN-LI         ",
	"MEGAMAN         ", "ROLL            ", "AKUMA           ", "B.B.HOOD        ",
	"FELICIA         ", "CHARLIE         ", "SAKURA          ", "DAN             ",
	"CAMMY           ", "DHALSIM         ", "M.BISON         ", "KEN             ",
	"GAMBIT          ", "JUGGERNAUT      ", "STORM           ", "SABRETOOTH      ",
	"MAGNETO         ", "SHUMA-GORATH    ", "WAR MACHINE     ", "SILVER SAMURAI  ",
	"OMEGA RED       ", "SPIRAL          ", "COLOSSUS        ", "IRON MAN        ",
	"SENTINEL        ", "BLACKHEART      ", "THANOS          ", "JIN             ",
	"CAPTAIN COMMANDO", "WOLVERINE       ", "SERVROT         ",
} ;

static char *pl_name_e_r_tbl[59] = {
	"             RYU", "         ZANGIEF", "           GUILE", "        MORRIGAN",
	"        ANAKARIS", "   STRIDER HIRYU", "         CYCLOPS", "       WOLVERINE",
	"        PSYLOCKE", "          ICEMAN", "           ROGUE", " CAPTAIN AMERICA",
	"      SPIDER-MAN", "            HULK", "           VENOM", "     DOCTOR DOOM",
	"         T.BONNE", "            JILL", "          HAYATO", "      RUBY HEART",
	"          SONSON", "          AMINGO", "          MARROW", "           CABLE",
	"           ABYSS", "           ABYSS", "           ABYSS", "         CHUN-LI",
	"         MEGAMAN", "            ROLL", "           AKUMA", "        B.B.HOOD",
	"         FELICIA", "         CHARLIE", "          SAKURA", "             DAN",
	"           CAMMY", "         DHALSIM", "         M.BISON", "             KEN",
	"          GAMBIT", "      JUGGERNAUT", "           STORM", "      SABRETOOTH",
	"         MAGNETO", "    SHUMA-GORATH", "     WAR MACHINE", "  SILVER SAMURAI",
	"       OMEGA RED", "          SPIRAL", "        COLOSSUS", "        IRON MAN",
	"        SENTINEL", "      BLACKHEART", "          THANOS", "             JIN",
	"CAPTAIN COMMANDO", "       WOLVERINE", "         SERVROT",
} ;

static char **pl_name_tbl[4] = { pl_name_j_tbl, pl_name_j_r_tbl, pl_name_e_tbl, pl_name_e_r_tbl } ;
#endif

/****************************************************************/
/*			The arcade's display: each side's wins in a row,	*/
/*			or the player's score								*/
/****************************************************************/
void naomi_level_disp( void )
{
	PLAYER_WORK *pl_w ;
	int side ;
	Uint8 x ;
	Uint8 wx ;
	char buf[16] ;

	if( vs_sys_w->vs_st == VS_EXIT ) return ;
	if( flash_flag_get() ) return ;
#ifdef TARGET_DC	/* training has its own */
	if( Sys->home_mode == HOME_TRAINING ) return ;
#endif
	if( !Sys->vs_flag ){
		if( Sys->play_side & 1 ) side = 0 ;
		else side = 1 ;
		x = side * 27 ;
		if( vs_sys_w->win_cnt[side] ){
			wx = ( x + 3 ) * 3 ;
			sprintf( buf, "WINS %2d", vs_sys_w->win_cnt[side] ) ;
			STrPrint( wx, Sys->disp_line, 19, buf ) ;
		}
#ifdef TARGET_DC
		pl_w = &pl_work[side] ;
#endif
		x = ( x + 15 ) * 3 ;
#ifdef TARGET_DC
		if( pl_w->score[1] ){
			if( 0 ) x -= 9 ;	/* left out of the build */
#else
		if( ( pl_w = &pl_work[side] )->score[1] ){
#endif
			sprintf( buf, "%08x", pl_w->score[0] ) ;
			STrPrint( x, Sys->disp_line, 21, buf ) ;
			sprintf( buf, "%3x", pl_w->score[1] ) ;
			STrPrint( x - 9, Sys->disp_line, 21, buf ) ;
		} else {
			sprintf( buf, "%8x", pl_w->score[0] ) ;
			STrPrint( x, Sys->disp_line, 21, buf ) ;
		}
#ifdef TARGET_DC	/* a score attack shows the time played on the other side */
		if( Sys->home_mode == HOME_SCORE ){
			wx = ( ( 1 - side ) * 27 + 15 ) * 3 ;
			sprintf( buf, "%02d`%02d'%02d", pl_work[side].play_time / 3600, pl_work[side].play_time / 60 % 60, pl_work[side].play_time % 60 * 100 / 60 ) ;
			STrPrint( wx, Sys->disp_line, 21, buf ) ;
		}
#endif
	} else {
#ifdef HOST_PORT	/* REMATCH's wins added up: shown from 0 */
		if( !vs_sys_w->win_cnt[0] && !rematch_on() ){
#else
		if( !vs_sys_w->win_cnt[0] ){
#endif
			if( !vs_sys_w->vs_end_flag && vs_sys_w->vs_st < VS_END_WAIT ){
				sprintf( buf, "NEW HERO" ) ;
				STrPrint( 42, Sys->disp_line, 19, buf ) ;
			}
		} else {
			sprintf( buf, "WINS %2d", vs_sys_w->win_cnt[0] ) ;
			STrPrint( 45, Sys->disp_line, 19, buf ) ;
		}
#ifdef HOST_PORT	/* REMATCH's wins added up: shown from 0 */
		if( !vs_sys_w->win_cnt[1] && !rematch_on() ){
#else
		if( !vs_sys_w->win_cnt[1] ){
#endif
			if( !vs_sys_w->vs_end_flag && vs_sys_w->vs_st < VS_END_WAIT ){
				sprintf( buf, "NEW HERO" ) ;
				STrPrint( 93, Sys->disp_line, 19, buf ) ;
			}
		} else {
			sprintf( buf, "WINS %2d", vs_sys_w->win_cnt[1] ) ;
			STrPrint( 96, Sys->disp_line, 19, buf ) ;
		}
#ifdef TARGET_DC	/* a home rule: one character a side, named */
		if( Sys->one_char ){
			int n ;

			n = !Sys->cpu_level_type ? 0 : 2 ;
			STrPrint( 6, Sys->disp_line + 25, 55, pl_name_tbl[n][pl_work[vs_sys_w->one_char_no[0]].pl_type] ) ;
			STrPrint( 105, Sys->disp_line + 25, 55, pl_name_tbl[n + 1][pl_work[vs_sys_w->one_char_no[1]].pl_type] ) ;
		}
#endif
	}
}

#ifdef TARGET_DC
/*==============================================================*/
/*			Training: the damage done to a side's player		*/
/*==============================================================*/
static void training_dm_disp( int side )
{
	PLAYER_WORK *pl_w ;
	int x ;
	char buf[32] ;

	pl_w = vs_sys_w->team_w[side][0] ;
	x = pl_w->pl_no * 102 + 6 ;
	STrPrint( x, Sys->disp_line + 25, 52, "DAMAGE" ) ;
	STrPrint( x + 36, Sys->disp_line + 25, 56, "%3d", pl_w->vital_dm ) ;
	STrPrint( x, Sys->disp_line + 30, 53, "TOTAL DAMAGE" ) ;
	STrPrint( x + 36, Sys->disp_line + 30, 56, "%3d", pl_w->combo_vital - pl_w->combo_damage ) ;
	STrPrint( x, Sys->disp_line + 35, 55, "MAX COMBO" ) ;
	STrPrint( x + 36, Sys->disp_line + 35, 56, "%3d", vs_sys_w->combo_max[pl_w->pl_no ^ 1] ) ;
}

/*==============================================================*/
/*			Training: the damage each player does				*/
/*==============================================================*/
static void training_disp( void )
{
	if( vs_sys_w->vs_st != VS_FIGHT ) return ;
	if( !Sys->damage_disp ) return ;
#ifdef HOST_PORT
	if( host_training_info ){	/* the MOD TOOL's Enhanced Training Mode, always on (port/game/training_glue.c) */
		if( pause_work.side & 1 ) host_training_info( 1 ) ;
		if( pause_work.side & 2 ) host_training_info( 0 ) ;
		return ;
	}
#endif
	if( pause_work.side & 1 ) training_dm_disp( 1 ) ;
	if( pause_work.side & 2 ) training_dm_disp( 0 ) ;
}

/*==============================================================*/
/*			A player's win earns points for the shop			*/
/*==============================================================*/
static void win_pts_add( int kind )
{
	int side ;
	int pts ;

	if( Sys->home_mode == HOME_VERSUS ) return ;
	side = vs_sys_work.winner_id ;
	if( side < 0 ) return ;
	if( pl_work[side].cpu_flag ) return ;
	pts = win_pts_tbl[kind] ;
	if( Sys->home_mode == HOME_NETWORK ){
		/* a network game earns none */
	} else d_point_add( pts ) ;
#if BUILD_DATE >= 20000412	/* and more for each partner still standing */
	pts = ( 2 - vs_sys_work.ko_cnt[side] ) * 50 ;
	if( Sys->home_mode == HOME_ARCADE || Sys->home_mode == HOME_SCORE ) d_point_add( pts ) ;
#endif
}
#endif

/*==============================================================*/
/*	End of File.												*/
/*==============================================================*/
/* "vs_sys.c" End of File	*/
