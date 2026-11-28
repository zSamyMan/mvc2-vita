/* touch_glue.c  The touch screen's taps on the game's menus (touch_hooks.h): where each menu's items are in the
   game's 640 by 480, from the menu's own places. Routines only, no data of its own: the program's data is laid out
   as the disc's (the state across frames is the host's, port/naomi/host_touch.c). */
#include "player.h"
#include "touch_hooks.h"

extern int home_menu_2p_ck( void ) ;	/* src/dc/home_menu.c */
extern void option_menu_move( PLAYER_WORK *w ) ;	/* src/dc/dm0c_option.c: OPTION's lines */

/* the 2D camera's (scr_2d_matrix_set: 90 degrees across, 4:3) point x, y at depth z on the 640 by 480 */
static Float front_x( Float x, Float z )
{
	return 320.0f + x * ( 320.0f / -z ) ;
}

static Float front_y( Float y, Float z )
{
	return 240.0f - y * ( 320.0f / -z ) ;
}

#ifdef TARGET_DC
/* the main menu's mode lines, by mode (src/dc/dm0c_menu.c's menu_pos_tbl, z -12.9) */
static void home_line( int i, Float *x, Float *y )
{
	switch( i ){
	case 0 : *x = -9.2f ; *y = 5.3f ; break ;
	case 1 : *x = -3.4f ; *y = 6.0f ; break ;
	case 2 : *x = 2.0f ; *y = 5.8f ; break ;
	case 3 : *x = 6.6f ; *y = 4.8f ; break ;
	case 4 : *x = 10.5f ; *y = 3.0f ; break ;
	case 5 : *x = 8.7f ; *y = -5.5f ; break ;
	case 6 : *x = 2.0f ; *y = -6.0f ; break ;
	case 7 : *x = -4.0f ; *y = -5.3f ; break ;
	default : *x = -9.2f ; *y = -3.8f ; break ;
	}
}
#endif

/* the main menu, while its cursor may move: the line nearest a tap (NETWORK, and VERSUS with one pad, left out)
   becomes the cursor's, as LEFT and RIGHT make it; a tap on the cursor's line chooses it */
void touch_home( void )
{
#ifdef TARGET_DC
	int x, y, i, hit = -1 ;
	Float best = 110.0f * 110.0f, px, py, dx, dy ;

	if( !host_touch_tap( &x, &y ) ) return ;
	for( i = 0 ; i < 9 ; i ++ ){
		if( i == HOME_NETWORK || ( i == HOME_VERSUS && home_menu_2p_ck() ) ) continue ;
		home_line( i, &px, &py ) ;
		dx = front_x( px, -12.9f ) - x ;
		dy = front_y( py, -12.9f ) - y ;
		if( dx * dx + dy * dy < best ){
			best = dx * dx + dy * dy ;
			hit = i ;
		}
	}
	if( hit < 0 ) return ;
	if( hit == Sys->timer0 ){
		host_touch_press( TB_LK ) ;
		return ;
	}
	Sys->timer0 = hit ;
	na_req( 1 ) ;
	Sys->timer1 = 4 ;
#endif
}

#ifdef TARGET_DC
/* OPTION's line i: its work (option_menu_move's, sub_no 0, type i) and its place; 0 when not found */
static int option_line( int i, Float *y, Float *z )
{
	PLAYER_WORK *w ;
	int list ;

	for( list = 0 ; list < LIST_MAX ; list ++ ){
		for( w = work_top[list] ; w ; w = w->behind_w ){
			if( w->work_func == option_menu_move && w->sub_no == 0 && w->type == i ){
				*y = w->pos.y ;
				*z = w->pos.z ;
				return 1 ;
			}
		}
	}
	return 0 ;
}
#endif

/* a menu's line i, its height and depth in the 2D camera (each list's places in its module: dm0c_option.c's
   headline_tbl, dm0f_menu.c's dm0f_menu_y, pause_win.c's pause_cursor_pos, pause_opt.c's pause_sub_cursor_pos and
   pause_opt_cursor_pos, pause_cfg.c's pause_cfg_cursor_pos and pause_cfg_end_pos, pause_yn.c's pause_yn_pos);
   0 when there is no such line */
static int list_line( int menu, int i, Float *y, Float *z )
{
	switch( menu ){
#ifdef TARGET_DC
	case TM_OPTION :
		return option_line( i, y, z ) ;
	case TM_OPTION_GAME :
		*z = -13.0f ;
		switch( i ){
		case 0 : *y = 3.5f ; return 1 ;
		case 1 : *y = 2.0f ; return 1 ;
		case 2 : *y = 0.5f ; return 1 ;
		case 3 : *y = -1.0f ; return 1 ;
		case 4 : *y = -2.5f ; return 1 ;
		case 5 : *y = -4.0f ; return 1 ;
		case 6 : *y = -5.5f ; return 1 ;
		}
		return 0 ;
	case TM_SECRET :
		*z = -12.99f ;
		switch( i ){
		case 0 : *y = 2.7f ; return 1 ;
		case 1 : *y = 0.9f ; return 1 ;
		case 2 : *y = -0.9f ; return 1 ;
		case 3 : *y = -3.2f ; return 1 ;
		case 4 : *y = -6.0f ; return 1 ;
		}
		return 0 ;
	case TM_TRAIN_MENU :
		*z = -12.99f ;
		switch( i ){
		case 0 : *y = 3.84f ; return 1 ;
		case 1 : *y = 1.076f ; return 1 ;
		case 2 : *y = -1.64f ; return 1 ;
		case 3 : *y = -4.452f ; return 1 ;
		case 4 : *y = -7.612f ; return 1 ;
		}
		return 0 ;
	case TM_TRAIN_SUB :
		*z = -12.99f ;
		switch( i ){
		case 0 : *y = 3.64f ; return 1 ;
		case 1 : *y = 0.168f ; return 1 ;
		case 2 : *y = -3.28f ; return 1 ;
		case 3 : *y = -7.016f ; return 1 ;
		}
		return 0 ;
	case TM_TRAIN_CFG :
		*z = -13.02f ;
		switch( i ){
		case 0 : *y = 4.9f ; return 1 ;
		case 1 : *y = 3.3f ; return 1 ;
		case 2 : *y = 1.54f ; return 1 ;
		case 3 : *y = -0.22f ; return 1 ;
		case 4 : *y = -1.94f ; return 1 ;
		case 5 : *y = -3.78f ; return 1 ;
		case 6 : *y = -5.26f ; return 1 ;
		case 7 : *y = -7.0f ; *z = -12.98f ; return 1 ;
		}
		return 0 ;
	case TM_TRAIN_YN :
		*z = -12.99f ;
		switch( i ){
		case 0 : *y = 0.968f ; return 1 ;
		case 1 : *y = -0.952f ; return 1 ;
		}
		return 0 ;
	case TM_TRAIN_OPT :
		*z = -13.02f ;
		switch( i ){
		case 0 : *y = 3.164f ; return 1 ;
		case 1 : *y = 1.412f ; return 1 ;
		case 2 : *y = -0.236f ; return 1 ;
		case 3 : *y = -2.104f ; return 1 ;
		case 4 : *y = -3.86f ; return 1 ;
		case 5 : *y = -5.06f ; return 1 ;
		}
		return 0 ;
#endif
	}
	return 0 ;
}

int touch_list( int menu, int n, int cursor, int values )
{
	int x, y, i, hit = -1 ;
	Float ly, lz, d, best = 22.0f ;

	if( !host_touch_tap( &x, &y ) ) return -1 ;
	for( i = 0 ; i < n ; i ++ ){
		if( !list_line( menu, i, &ly, &lz ) ) continue ;
		d = front_y( ly, lz ) - y ;
		if( d < 0.0f ) d = -d ;
		if( d < best ){
			best = d ;
			hit = i ;
		}
	}
	if( hit == cursor ){
		host_touch_press( cursor < values ? TB_RIGHT : TB_LK ) ;
		return -1 ;
	}
	return hit ;
}
