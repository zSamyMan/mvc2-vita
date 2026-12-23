/*
 * display_glue.c  OPTION's DISPLAY on the PS Vita (src/dc/home_menu.c's option_adjust under HOST_PORT): the disc's
 * page (src/dc/dm0c_adjust.c's pieces: the box, its lines' frames, their words, the screen's outline) with the
 * port's settings on it, ASPECT RATIO and DISPLAY FILTERS (the settings menu's, config_menu.c), their names and values
 * drawn by the port (rd_vgl_game_item) in the disc's font, in its colours.
 *
 *   a handheld  ASPECT RATIO, BORDERS, DISPLAY FILTERS, DEFAULT SETTINGS, EXIT (no DISPLAY ADJUST: its screen is the
 *               console's)
 *   a PS TV     DISPLAY ADJUST (the disc's, as it was) first, then the same
 *
 * The box made wider and taller than the disc's for them: its lines' frames clear of its pink border (and of its
 * corners' slants) by a margin, the same gap between them. LEFT and RIGHT change ASPECT RATIO and BORDERS at once (the
 * renderer reads them again at its next frame); BORDERS (ARTWORK 1, ARTWORK 2, ARTWORK 3, NONE: ORIGINAL's sides) greyed and
 * passed over unless ASPECT RATIO is ORIGINAL. X on DISPLAY FILTERS fades to its preview: a fight's picture (WIDE's, or
 * the 4:3 one's middle, the borders set drawn at its sides) under the filter, LEFT and RIGHT changing it there, X or O
 * fading back. DEFAULT SETTINGS: WIDE, ARTWORK 1, no filter (and the disc's position, a PS TV's). env.txt written as
 * the page closes.
 *
 * Routines only, as the other glue in the game's program: its data and bss keep the disc's layout. The page's state
 * is the game's own (Sys->routine_2 its step, Sys->timer0 its cursor, Sys->timer3 a count).
 */
#include "player.h"
#include "nl.h"
#include "dm.h"

#ifdef __vita__

/* the port's (render/rd_vgl.h's, vita_sys.h's, config_menu.c's): the game's program has none of its headers */
enum { RD_GI_LABEL, RD_GI_ROW, RD_GI_VALUE, RD_GI_KEY, RD_GI_GLYPH, RD_GI_PIC, RD_GI_ARROW, RD_GI_DIAGRAM, RD_GI_TITLE,
       RD_GI_NUMBER, RD_GI_HELP, RD_GI_BAND, RD_GI_PREVIEW } ;
void rd_vgl_game_item( int kind, int arg, const char *s, float gx, float gy, float height, float alpha ) ;
void rd_vgl_preview_want( int wide ) ;
int rd_vgl_preview_ready( int wide ) ;
int vita_pstv( void ) ;
int vita_display_get( int which ) ;
int vita_display_count( int which ) ;
const char *vita_display_name( int which, int value ) ;
void vita_display_set( int which, int value ) ;
void vita_display_save( void ) ;
/* weak, as keycfg_glue.c's: the program's link (tools/gen_host.py) makes a stub of a strong reference that nothing in
   the game's program defines; a weak one is left for the port's link */
#pragma weak rd_vgl_game_item
#pragma weak rd_vgl_preview_want
#pragma weak rd_vgl_preview_ready
#pragma weak vita_pstv
#pragma weak vita_display_get
#pragma weak vita_display_count
#pragma weak vita_display_name
#pragma weak vita_display_set
#pragma weak vita_display_save

extern int decide_ck( void ) ;							/* src/dc/home_menu.c */
extern int cancel_ck( void ) ;
extern int ud_select_loop( Uint16 sw, int no, int max ) ;
extern int lr_select( Uint16 sw, int no, int max, int mode ) ;
extern void option_return( void ) ;
extern void option_adjust_move( OPTION_WORK *ow ) ;
extern void disp_adjust_clear( void ) ;					/* src/dc/system.c */
extern void sys_set_init( int kind ) ;
extern void adjust_move( PLAYER_WORK *w ) ;				/* src/dc/dm0c_adjust.c */
extern PLAYER_WORK *dm0c_adjust_set( Uint8 kind, Uint8 no ) ;

/* the settings (vita_display_get's) */
#define S_ASPECT	0
#define S_FILTER	1
#define S_BORDERS	2
/* a line's kind: a handheld's lines are the last five */
enum { L_ADJUST, L_ASPECT, L_BORDERS, L_FILTER, L_DEFAULT, L_EXIT } ;
/* a piece's kind (the work's sub_no) */
enum { D_CTRL, D_BOX, D_WORDS, D_LINE, D_LIT } ;
/* the page's steps (Sys->routine_2): the disc's 0 to 4, then the preview's */
enum { P_START, P_FADE_IN, P_SELECT, P_ADJUST, P_LEAVE, P_TO_PREVIEW, P_PREVIEW, P_FROM_PREVIEW } ;

#define Z_PAGE		-13.0f		/* the page's pieces' depth (the disc's), the 2D camera's 320 / 13 dots to a unit */
#define HIDE_DY		60.0f		/* a word moved off the screen (DISPLAY ADJUST's, a handheld's) */

static int tv( void )
{
	return vita_pstv && vita_pstv() ;
}

static int lines( void )
{
	return tv() ? 6 : 5 ;
}

static int line_kind( int line )
{
	return tv() ? line : line + 1 ;
}

/* a line's middle up the page (the page's units: 27.9 of the screen's dots), from its frame's height (DISPLAY ADJUST's
   tall one 1.72, DEFAULT SETTINGS' 1.0, EXIT's oval 1.0), 0.3 apart (a PS TV's 0.28), 0.42 inside the pink border
   (0.4): a PS TV's DISPLAY ADJUST where the disc has it (its numbers are the disc's, at their place), the rest below */
static Float line_y( int kind )
{
	if( tv() ){
		switch( kind ){
		case L_ADJUST :		return 2.2f ;
		case L_ASPECT :		return 0.2f ;
		case L_BORDERS :	return -1.8f ;
		case L_FILTER :		return -3.44f ;
		case L_DEFAULT :	return -4.72f ;
		default :			return -6.0f ;
		}
	}
	switch( kind ){
	case L_ASPECT :		return 3.35f ;
	case L_BORDERS :	return 1.33f ;
	case L_FILTER :		return -0.33f ;
	case L_DEFAULT :	return -1.63f ;
	default :			return -2.93f ;
	}
}

/* the box's place and scale: the disc's pink border's inside is 3.82 each side of its middle (0.35 up in the model)
   and 4.4 across with its corners cut: wider by 1.12 (the lines' frames, 3.98 across, then a full 0.95 from it, its
   slanted corners too), taller to hold the lines with their margins */
static Float box_y( void )
{
	return tv() ? -2.195f : 0.0f ;
}

static Float box_sx( void )
{
	return 1.12f ;
}

static Float box_sy( void )
{
	return tv() ? 1.356f : 1.11f ;
}

/* BORDERS: ORIGINAL's sides, set only with ASPECT RATIO's ORIGINAL */
static int borders_on( void )
{
	return vita_display_get( S_ASPECT ) == 1 || vita_display_get( S_ASPECT ) == 2 ;	/* ORIGINAL, FILL 4:3 */
}

static int line_off( int line )
{
	return line_kind( line ) == L_BORDERS && !borders_on() ;
}

static int previewing( void )
{
	return Sys->routine_2 == P_PREVIEW || Sys->routine_2 == P_FROM_PREVIEW ;
}

/* the screen's fade (src/fade.c), the port's words drawn after it: a fade out's next step's, so they are gone on the
   frame that is all black (keycfg_glue.c's the same) */
static Float screen_alpha( void )
{
	Float f ;

	if( !fade_work.on ) return 1.0f ;
	f = ( Float )( ( Uint32 )fade_work.col >> 24 ) / 255.0f ;
	if( fade_work.out && fade_work.time > 0 ){
		Float next = ( Float )( fade_work.time - ( fade_work.cnt > 0 ? fade_work.cnt - 1 : 0 ) ) / ( Float )fade_work.time ;

		if( next > f ) f = next ;
	}
	return 1.0f - f ;
}

/* x, y of the page (its depth's units, from the screen's middle) to the game's 640 by 480 */
static void item( int kind, int arg, const char *s, Float x, Float y, Float h, Float a )
{
	const Float k = 320.0f / -Z_PAGE ;

	rd_vgl_game_item( kind, arg, s, 320.0f + x * k, 240.0f - y * k, h * k, a ) ;
}

/****************************************************************/
/*			The words' model (DM0C's 41: a group a word, the	*/
/*			lines' places baked in): a group's up and down		*/
/****************************************************************/
static inline Uint32 rd( const Uint8 *p )
{
	Uint32 v ;

	memcpy( &v, p, 4 ) ;
	return v ;
}

static inline Float rdf( const Uint8 *p )
{
	Float v ;

	memcpy( &v, p, 4 ) ;
	return v ;
}

static inline void wrf( Uint8 *p, Float v )
{
	memcpy( p, &v, 4 ) ;
}

/* a group (its header: the bounding sphere at 16, the primitives' length at 76, the primitives at 80) moved dy up */
static void group_up( Uint8 *g, Float dy )
{
	Uint8 *prim = g + 80, *end = prim + rd( g + 76 ) ;

	wrf( g + 20, rdf( g + 20 ) + dy ) ;
	while( prim < end && ( Sint32 )rd( prim ) > 0 ){
		Uint32 n = rd( prim + 4 ), i ;
		Uint8 *v = prim + 8 ;

		for( i = 0 ; i < n ; i ++ ){
			if( rd( v ) & 1 ){		/* a 32-byte vertex, its x's lowest bit set (nl_obj.c's) */
				wrf( v + 4, rdf( v + 4 ) + dy ) ;
				v += 32 ;
			} else v += 8 ;			/* back to a vertex already moved */
		}
		prim = v ;
	}
}

/* the words where this console's lines are, each time the page opens (the model is the disc's until then: its groups
   known by their spheres' sizes, which moving keeps): EXIT's (0.87) and DEFAULT SETTINGS' (3.24) on their lines,
   DISPLAY ADJUST's (3.1) and its X, Y and arrows (under 0.5, off the middle) off the screen on a handheld, where the
   disc has them on a PS TV */
static void words_place( Uint8 *m )
{
	Uint8 *g ;

	if( m == NULL || ( Sint32 )rd( m ) < 0 ) return ;
	for( g = m + 24 ; rd( g ) != 0 ; g += 80 + rd( g + 76 ) ){
		Float r = rdf( g + 28 ), x = rdf( g + 16 ), y = rdf( g + 20 ) ;

		if( r > 0.8f && r < 0.95f && x > -0.1f && x < 0.1f ) group_up( g, line_y( L_EXIT ) - y ) ;
		else if( r > 3.2f && r < 3.3f ) group_up( g, line_y( L_DEFAULT ) - y ) ;
		else if( ( r > 3.0f && r < 3.2f ) || r < 0.5f ){
			if( !tv() && y < HIDE_DY * 0.5f ) group_up( g, HIDE_DY ) ;
			else if( tv() && y > HIDE_DY * 0.5f ) group_up( g, -HIDE_DY ) ;
		}
	}
}

/****************************************************************/
/*			The page's pieces, each frame						*/
/****************************************************************/
static void d_ctrl( PLAYER_WORK *w ) ;

static void d_move( PLAYER_WORK *w )
{
	int on = !previewing() ;

	switch( w->sub_no ){
	case D_CTRL :
		d_ctrl( w ) ;
		break ;
	case D_BOX :
	case D_WORDS :
		w->disp_flag = on ;
		break ;
	case D_LINE :
		/* the disc's: the chosen line's frame yellow and blinking, the others blue */
		w->disp_flag = on ;
		if( line_off( w->type ) ){
			w->fade.r = 0.42f, w->fade.g = 0.42f, w->fade.b = 0.46f ;
			w->timer1 = 0 ;
			w->fade.trnsl = 0.7f ;
		} else if( Sys->timer0 == w->type ){
			w->fade.r = 0.98f, w->fade.g = 1.0f, w->fade.b = 0.33f ;
			w->timer1 += 9 ;
			if( w->timer1 >= 360 ) w->timer1 = 0 ;
			w->fade.trnsl = nlCos( DEG_ANG( w->timer1 ) ) * 0.5f + 0.5f ;
		} else {
			w->fade.r = 0.29f, w->fade.g = 0.48f, w->fade.b = 0.72f ;
			w->timer1 = 0 ;
			w->fade.trnsl = 1.0f ;
		}
		break ;
	case D_LIT :
		/* the frame's light while its line is being set (the disc's: DISPLAY ADJUST's moving, a press's moment) */
		w->disp_flag = on && Sys->timer0 == w->type && Sys->routine_2 == P_ADJUST ;
		break ;
	}
}

/* a setting's line: its name, its value between the disc's magenta arrows (yellow under the cursor) */
static void setting_words( int line, int which, const char *name, Float a )
{
	Float y = line_y( line_kind( line ) ) ;
	int lit = Sys->timer0 == line, grey = line_off( line ) ? 2 : 0 ;

	/* greyed (arg 2) and without its arrows while it can't be set */
	item( RD_GI_TITLE, 1 | grey, name, 0.0f, y + 0.4f, 0.68f, a ) ;
	item( RD_GI_NUMBER, 1 | grey, vita_display_name( which, vita_display_get( which ) ), 0.0f, y - 0.37f, 0.62f, a ) ;
	if( grey ) return ;
	item( RD_GI_ARROW, lit | 16 << 2, "", -2.85f, y - 0.37f, 0.45f, a ) ;
	item( RD_GI_ARROW, lit | 2 | 16 << 2, "", 2.85f, y - 0.37f, 0.45f, a ) ;
}

/* the port's words each frame: the settings' lines, or the preview (its picture under the filter, the filter's name
   and help on a band at the bottom) */
static void d_ctrl( PLAYER_WORK *w )
{
	Float a = screen_alpha() ;
	int line ;

	if( a <= 0.0f || !rd_vgl_game_item ) return ;
	if( previewing() ){
		int f = vita_display_get( S_FILTER ) ;

		rd_vgl_game_item( RD_GI_PREVIEW, vita_display_get( S_ASPECT ) == 0, "", 320.0f, 240.0f, 480.0f, a ) ;
		rd_vgl_game_item( RD_GI_BAND, 0, "", 320.0f, 424.0f, 96.0f, a ) ;
		rd_vgl_game_item( RD_GI_TITLE, 1, "DISPLAY FILTERS", 320.0f, 392.0f, 18.0f, a ) ;
		rd_vgl_game_item( RD_GI_NUMBER, 1, vita_display_name( S_FILTER, f ), 320.0f, 418.0f, 16.0f, a ) ;
		rd_vgl_game_item( RD_GI_ARROW, 1 | 16 << 2, "", 200.0f, 418.0f, 12.0f, a ) ;
		rd_vgl_game_item( RD_GI_ARROW, 1 | 2 | 16 << 2, "", 440.0f, 418.0f, 12.0f, a ) ;
		rd_vgl_game_item( RD_GI_HELP, f, "", 320.0f, 449.0f, 11.0f, a ) ;
		return ;
	}
	for( line = 0 ; line < lines() ; line ++ ){
		int kind = line_kind( line ) ;

		if( kind == L_ASPECT ) setting_words( line, S_ASPECT, "ASPECT RATIO", a ) ;
		else if( kind == L_BORDERS ) setting_words( line, S_BORDERS, "BORDERS", a ) ;
		else if( kind == L_FILTER ){
			/* a button only: X to its preview, where the filter is chosen */
			item( RD_GI_TITLE, 1, "DISPLAY FILTERS", 0.0f, line_y( kind ), 0.68f, a ) ;
		}
	}
}

/****************************************************************/
/*			The page's pieces made								*/
/****************************************************************/
static PLAYER_WORK *d_work( int kind, int line, int obj, Float y, Float z, Float sx, Float sy )
{
	PLAYER_WORK *w ;

	if( !( w = work_get( 0, W_SYS, LIST_TOP ) ) ) return NULL ;
	w->work_func = d_move ;
	w->sub_no = kind ;
	w->type = line ;
	w->routine_0 = 0 ;
	w->timer1 = 0 ;
	w->base_mtx = NULL ;
	w->obj = obj >= 0 ? obj_dm0c->obj[obj] : NULL ;
	w->disp_flag = obj >= 0 ;
	w->pos.x = 0.0f, w->pos.y = y, w->pos.z = z ;
	w->scale.x = sx, w->scale.y = sy, w->scale.z = 1.0f ;
	w->rot[0] = w->rot[1] = w->rot[2] = 0 ;
	w->obj_flag = OBJ_POS | OBJ_SCALE | OBJ_TRNSL | OBJ_FADE ;
	w->fade.trnsl = 1.0f ;
	w->fade.r = w->fade.g = w->fade.b = 1.0f ;
	return w ;
}

static void page_set( void )
{
	PLAYER_WORK *w ;
	int line, i ;

	d_work( D_CTRL, 0, -1, 0.0f, 0.0f, 1.0f, 1.0f ) ;
	/* the box: its frame (32, the disc's tint), its panel behind (34) and its border (33) */
	if( ( w = d_work( D_BOX, 0, 32, box_y(), Z_PAGE, box_sx(), box_sy() ) ) ) w->fade.r = 0.96f, w->fade.g = 0.9f, w->fade.b = 0.98f ;
	d_work( D_BOX, 0, 34, box_y(), Z_PAGE - 0.15f, box_sx(), box_sy() ) ;
	d_work( D_BOX, 0, 33, box_y(), Z_PAGE, box_sx(), box_sy() ) ;
	/* the disc's words (their depth baked in) where this console's lines are */
	words_place( ( Uint8 * )obj_dm0c->obj[41] ) ;
	d_work( D_WORDS, 0, 41, 0.0f, 0.0f, 1.0f, 1.0f ) ;
	/* the lines' frames and their lights: DISPLAY ADJUST's tall one (35, 36) for it and the settings (a name and a
	   value each), DEFAULT SETTINGS' (37, 38) for it and DISPLAY FILTERS (a button), EXIT's (39, 40) */
	for( line = 0 ; line < lines() ; line ++ ){
		int kind = line_kind( line ), obj = kind == L_DEFAULT || kind == L_FILTER ? 37 : kind == L_EXIT ? 39 : 35 ;
		Float y = line_y( kind ) ;

		d_work( D_LINE, line, obj, y, Z_PAGE, 1.0f, 1.0f ) ;
		d_work( D_LIT, line, obj + 1, y, Z_PAGE - 0.1f, 1.0f, 1.0f ) ;
	}
	/* the screen's outline (the disc's), and a PS TV's position's numbers (the disc's, on DISPLAY ADJUST's line) */
	dm0c_adjust_set( 4, 0 ) ;
	for( i = 0 ; tv() && i < 2 ; i ++ ){
		if( ( w = work_get( 0, W_FRONT, LIST_TOP ) ) ){
			w->disp_flag = 0 ;
			w->work_func = adjust_move ;
			w->sub_no = 2 ;
			w->type = i ;
			w->scale.x = w->scale.y = w->scale.z = 1.0f ;
			w->fade.r = w->fade.g = w->fade.b = w->fade.trnsl = 1.0f ;
		}
	}
	/* the preview's picture read ahead, for the ASPECT RATIO set */
	if( rd_vgl_preview_want ) rd_vgl_preview_want( vita_display_get( S_ASPECT ) == 0 ) ;
}

/****************************************************************/
/*			The page, each frame (option_adjust's)				*/
/****************************************************************/
static void set_value( int which, Uint16 sw )
{
	int v = lr_select( sw, vita_display_get( which ), vita_display_count( which ) - 1, 2 ) ;

	vita_display_set( which, v ) ;
	if( which == S_ASPECT && rd_vgl_preview_want ) rd_vgl_preview_want( v == 0 ) ;
}

static void leave( void )
{
	if( vita_display_save ) vita_display_save() ;
	Sys->routine_2 = P_LEAVE ;
}

void host_disp_move( OPTION_WORK *ow )
{
	Uint16 sw = menu_sw_get( 3 ) ;
	int kind = line_kind( Sys->timer0 ) ;

	if( !vita_display_get ) return ;
	switch( Sys->routine_2 ){
	case P_START :
		work_list_kill( 11 ) ;
		work_list_kill( 12 ) ;
		Sys->routine_2 ++ ;
		Sys->timer3 = 0 ;
		Sys->option_cursor[0] = 0 ;
		Sys->timer0 = 0 ;
		page_set() ;
		disp_adjust_clear() ;
		fade_set( 0xff000000, 10, FADE_IN ) ;
		break ;
	case P_FADE_IN :
		if( fade_cnt() ) return ;
		if( ++ Sys->timer3 >= 8 ){
			Sys->routine_2 ++ ;
			Sys->timer3 = 8 ;
		}
		break ;
	case P_SELECT :
		if( sw & ( KEY_UP | KEY_DOWN ) ){
			Sys->timer0 = ud_select_loop( sw, Sys->timer0, lines() - 1 ) ;
			/* a greyed line passed over (its sound already made) */
			if( line_off( Sys->timer0 ) ) Sys->timer0 = ( Sys->timer0 + ( sw & KEY_UP ? lines() - 1 : 1 ) ) % lines() ;
		} else if( ( sw & ( KEY_LEFT | KEY_RIGHT ) ) && ( kind == L_ASPECT || ( kind == L_BORDERS && borders_on() ) ) ){
			set_value( kind == L_ASPECT ? S_ASPECT : S_BORDERS, sw ) ;
		} else if( decide_ck() ){
			if( kind == L_ADJUST ){
				Sys->routine_2 = P_ADJUST ;
			} else if( kind == L_FILTER ){
				/* to the preview: the screen black, then its picture (read ahead; waited for a moment at most) */
				na_req( 2 ) ;
				Sys->routine_2 = P_TO_PREVIEW ;
				Sys->timer3 = 0 ;
				if( rd_vgl_preview_want ) rd_vgl_preview_want( vita_display_get( S_ASPECT ) == 0 ) ;
				fade_set( 0xff000000, 10, FADE_OUT ) ;
			} else if( kind == L_DEFAULT ){
				sys_set_init( 4 ) ;		/* the disc's: the position and size */
				vita_display_set( S_ASPECT, 0 ) ;
				vita_display_set( S_BORDERS, 0 ) ;
				vita_display_set( S_FILTER, 0 ) ;
				if( rd_vgl_preview_want ) rd_vgl_preview_want( 1 ) ;
				na_req( 2 ) ;
			} else if( kind == L_EXIT ){
				na_req( 2 ) ;
				leave() ;
			}
		} else if( cancel_ck() ){
			leave() ;
		}
		break ;
	case P_ADJUST :
		/* a PS TV's DISPLAY ADJUST, as the disc's: the directions move the screen, X or O done */
		if( decide_ck() || cancel_ck() ) Sys->routine_2 = P_SELECT ;
		else option_adjust_move( ow ) ;
		break ;
	case P_LEAVE :
		option_return() ;
		break ;
	case P_TO_PREVIEW :
		if( fade_cnt() ) return ;
		/* the picture whole (or 3 s gone: black under the filter's name then, the picture as it comes) */
		if( ( rd_vgl_preview_ready && !rd_vgl_preview_ready( vita_display_get( S_ASPECT ) == 0 ) ) && ++ Sys->timer3 < 180 ) return ;
		Sys->routine_2 = P_PREVIEW ;
		fade_set( 0xff000000, 10, FADE_IN ) ;
		break ;
	case P_PREVIEW :
		if( fade_cnt() ) return ;
		if( sw & ( KEY_LEFT | KEY_RIGHT ) ){
			set_value( S_FILTER, sw ) ;
		} else if( decide_ck() || cancel_ck() ){
			na_req( 3 ) ;
			Sys->routine_2 = P_FROM_PREVIEW ;
			fade_set( 0xff000000, 10, FADE_OUT ) ;
		}
		break ;
	case P_FROM_PREVIEW :
		if( fade_cnt() ) return ;
		Sys->routine_2 = P_SELECT ;
		fade_set( 0xff000000, 10, FADE_IN ) ;
		break ;
	}
}
#endif
