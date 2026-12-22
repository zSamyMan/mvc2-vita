/*
 * vitacfg_glue.c  OPTION's VITA CONFIG. on the PS Vita (src/dc/home_menu.c's option_vita under HOST_PORT): the
 * settings menu's GAME SETUP settings that no other page of the game has (SECRET FACTOR, PRESET, DEBUG OPTIONS), MODS
 * and REMATCH, on a page laid out as the disc's GAME OPTION (src/dc/dm0c_option.c): its marble, its
 * headline (VITA CONFIG. the port's words on its oval), its lines' pills (DM0C's 86 and 87, widened for a longer name)
 * and black boxes (95, 96, 97, as long as the values), the chosen value's blue mark (120), its cursor (205, 125),
 * DEFAULT SETTINGS (94) and EXIT (126) as the disc's. The names and values are the port's words (rd_vgl_game_item) in
 * the disc's font and colours, as large as GAME OPTION's; drawn on the game's frame, so under the DISPLAY FILTERS as
 * the game is.
 *
 * Two pages: the first GAME SETUP's five, the second the MOD TOOL's glitch mods, each its line, and right of them the
 * card window's box (the disc's, as its "Saving" message) saying what the cursor's line does; under the lines an arrow
 * to the other page (X, LEFT or RIGHT on it; R the second page and L the first from anywhere), then DEFAULT SETTINGS and
 * EXIT on both. MODS changed: "Restart needed!" by its values.
 *
 * UP and DOWN choose a line, LEFT and RIGHT its value; X on DEFAULT SETTINGS sets them as a first start has them; X on
 * EXIT, or O, back to OPTION's menu, what changed set at once and env.txt written (config_menu.c's vita_setup_*).
 *
 * Routines only, as the other glue in the game's program: its data and bss keep the disc's layout. The page's state
 * is the game's own (Sys->routine_2 its step, Sys->timer0 its cursor: the page << 4 | the row).
 */
#include "player.h"
#include "nl.h"
#include "dm.h"

#ifdef __vita__

/* the port's (render/rd_vgl.h's, config_menu.c's): the game's program has none of its headers */
#define GI_HEADLINE	13
#define GI_OPTLABEL	14
#define GI_OPTVALUE	15
#define GI_CAPTION	16
#define GI_ARROW	6			/* lit 1, right 2, tone << 2 (16 magenta) */
void rd_vgl_game_item( int kind, int arg, const char *s, float gx, float gy, float height, float alpha ) ;
int vita_setup_lines( void ) ;
const char *vita_setup_label( int line ) ;
int vita_setup_count( int line ) ;
int vita_setup_get( int line ) ;
const char *vita_setup_name( int line, int value ) ;
int vita_setup_fixed( int line ) ;
void vita_setup_set( int line, int value ) ;
void vita_setup_open( void ) ;
void vita_setup_default( void ) ;
void vita_setup_close( void ) ;
float vita_word_width( const char *s, float height ) ;
float vita_value_width( const char *s, float height ) ;
int vita_setup_shoulder( void ) ;
#include "mods_hooks.h"	/* MODS as the game started */
#pragma weak rd_vgl_game_item
#pragma weak vita_setup_lines
#pragma weak vita_setup_label
#pragma weak vita_setup_count
#pragma weak vita_setup_get
#pragma weak vita_setup_name
#pragma weak vita_setup_fixed
#pragma weak vita_setup_set
#pragma weak vita_setup_open
#pragma weak vita_setup_default
#pragma weak vita_setup_close
#pragma weak vita_word_width
#pragma weak vita_value_width
#pragma weak vita_setup_shoulder

extern int decide_ck( void ) ;							/* src/dc/home_menu.c */
extern int cancel_ck( void ) ;
extern int ud_select_loop( Uint16 sw, int no, int max ) ;
extern int lr_select( Uint16 sw, int no, int max, int mode ) ;
extern void option_return( void ) ;
extern void dm0c_wall_paper( int no ) ;					/* src/dc/dm0c_menu.c */
extern PLAYER_WORK *headline_set( int no ) ;			/* src/dc/dm0c_option.c */
extern PLAYER_WORK *headline_sub_set( int no ) ;

#define LINES		8			/* the settings' lines: the first page's five (GAME OPTION's), the second's three */
#define PAGE_LINES	5			/* the first page's */
#define L_ARROW		5			/* the rows under them: the arrow to the other page, DEFAULT SETTINGS, EXIT */
#define L_DEFAULT	6
#define L_EXIT		7
#define ITEM		0x80		/* a piece's type (a Uint8) for a row's own (the arrow, DEFAULT, EXIT): ITEM | its row */
#define S_MODS		3			/* the MODS line */
#define NOTICE		15			/* GI_CAPTION's line for the notice under EXIT (vita_setup_help's) */
#define Z_PAGE		-13.0f		/* the page's depth (the disc's): the 2D camera's 320 / 13 dots a unit */
#define DOTS		( 320.0f / 13.0f )
#define LABEL_H		0.92f		/* a name's largest height (heights(): GAME OPTION's words' size) */
#define REF_LABEL	( 96.0f / DOTS )	/* GAME OPTION's DIFFICULTY's width on the screen (its 640 dots) */
#define VALUE_H		1.08f		/* a value's: as the disc's FREE */
#define PILL_LEFT	-12.3f		/* the pills' left ends clear of a 4:3 screen's left edge (-13) */
#define GAP			0.26f		/* between a value and "/" */
#define BOX_RIGHT	11.6f		/* the boxes' last cap clear of a 4:3 screen's right edge (13) */
#define ARROW_X		3.3f		/* the page's arrow from its pill's middle */
#define ARROW_H		0.9f		/* its height */
#define NOTE_OBJ	317			/* the second page's box: the card window's (dm0c_vm_win.c's), its words the Dreamcast's */
#define NOTE_X0		3.9f		/* its left, right, top and bottom (the page's units) */
#define NOTE_X1		13.1f
#define NOTE_Y0		4.3f
#define NOTE_Y1		-2.2f
#define NOTE_W		19.0f		/* the model's own width and height at scale 1 */
#define NOTE_H		8.4f
#define NOTE_TEXT	0.55f		/* its words' line */
#define HELP_ARROW	14			/* GI_CAPTION's line for the arrow's row (vita_setup_help's) */

/* a piece's kind (the work's sub_no) */
enum { V_CTRL, V_PILL, V_BOX, V_MARK, V_CURSOR, V_ITEM, V_NOTE } ;
/* the page's steps (Sys->routine_2) */
enum { P_START, P_FADE_IN, P_SELECT, P_LEAVE } ;

/* a line's page and row, the cursor's, the line on a page's row (-1 none) */
static int line_page( int line )
{
	return line >= PAGE_LINES ;
}

static int line_row( int line )
{
	return line >= PAGE_LINES ? line - PAGE_LINES : line ;
}

static int cur_page( void )
{
	return Sys->timer0 >> 4 & 1 ;
}

static int cur_row( void )
{
	return Sys->timer0 & 15 ;
}

static int row_line( int page, int row )
{
	int line = page ? row + PAGE_LINES : row ;

	return row < L_ARROW && line < ( page ? LINES : PAGE_LINES ) ? line : -1 ;
}

/* a piece's row shown on the page (its line's page the cursor's) and the cursor on it */
static int shown( int type )
{
	return type >= ITEM || line_page( type ) == cur_page() ;
}

static int lit_on( int type )
{
	return shown( type ) && ( type >= ITEM ? type - ITEM : line_row( type ) ) == cur_row() ;
}

/* GAME OPTION's rows' places (dm0c_option.c's headline_tbl): along a curve, 1.5 apart, then its DEFAULT SETTINGS
   and EXIT */
static Float line_x( int line )
{
	switch( line ){
	case 0 :
	case 5 :	return -6.0f ;		/* the arrow: the curve on */
	case 1 :
	case 4 :	return -6.5f ;
	case L_DEFAULT :	return -4.21f ;
	case L_EXIT :	return -0.5f ;
	default :	return -7.0f ;
	}
}

static Float line_y( int line )
{
	return 3.5f - 1.5f * ( Float )line ;
}

/* a line greyed: none can change it here */
static int fixed( int line )
{
	return line < LINES && vita_setup_fixed( line ) ;
}

/* a line's pieces' places: its pill's middle and width (the disc's, or wider for a longer name, its right end kept),
   its box's caps (x0, x1), its values' height and middles and widths, the slashes' middles between them */
typedef struct {
	Float pill_x, pill_sx, label_h, x0, x1, h ;
	int n ;
	Float wx[4], ww[4], sx[4] ;
} LINE_AT ;

/* a line's name's and values' widths at a height (the page's units) */
static Float label_w( int line, Float h )
{
	return vita_word_width( vita_setup_label( line ), h * DOTS ) / DOTS ;
}

/* a value's width (the disc's thin letters, as GAME OPTION's FREE) */
static Float value_w( const char *s, Float h )
{
	return ( vita_value_width ? vita_value_width( s, h * DOTS ) : vita_word_width( s, h * DOTS ) ) / DOTS ;
}

static Float values_w( int line, Float h )
{
	Float c = 0.0f, slash = value_w( "/", h ) ;
	int i, n = vita_setup_count( line ) ;

	for( i = 0 ; i < n && i < 4 ; i ++ ) c += value_w( vita_setup_name( line, i ), h ) + ( i ? slash + 2.0f * GAP : 0.0f ) ;
	return c ;
}

/* the names' and the values' heights, the same on every line: the largest (to the disc's) with which every pill stays
   right of PILL_LEFT and every box left of BOX_RIGHT */
static void heights( Float *lh, Float *vh )
{
	int line ;

	/* the names as GAME OPTION's: DIFFICULTY's width at this height */
	*lh = REF_LABEL / ( vita_word_width( "DIFFICULTY", DOTS ) / DOTS ) ;
	if( *lh > LABEL_H ) *lh = LABEL_H ;
	*vh = VALUE_H ;
	for( line = 0 ; line < PAGE_LINES ; line ++ ){
		Float x = line_x( line ) ;

		/* a pill (5.12 wide, its right end at x + 2.56) as wide as the name and 1.0 */
		while( *lh > 0.5f && x + 2.56f - ( label_w( line, *lh ) + 1.0f ) < PILL_LEFT ) *lh *= 0.97f ;
		/* a box from x + 4.1 holding the values and 0.9 (its caps' 0.4 in that) */
		while( *vh > 0.5f && x + 4.1f + 0.9f + values_w( line, *vh ) - 0.4f > BOX_RIGHT ) *vh *= 0.97f ;
	}
}

static void line_at( int line, LINE_AT *l )
{
	Float x = line_x( line_row( line ) ), tw, slash, at ;
	int i ;

	heights( &l->label_h, &l->h ) ;
	tw = label_w( line, l->label_h ) ;
	l->pill_sx = tw + 1.0f > 5.12f ? ( tw + 1.0f ) / 5.12f : 1.0f ;
	l->pill_x = x - ( l->pill_sx - 1.0f ) * 2.56f ;
	l->n = vita_setup_count( line ) ;
	if( l->n > 4 ) l->n = 4 ;
	l->x0 = x + 4.1f ;
	l->x1 = l->x0 + 0.9f + values_w( line, l->h ) - 0.4f ;
	slash = value_w( "/", l->h ) ;
	at = l->x0 - 0.2f + 0.45f ;
	for( i = 0 ; i < l->n ; i ++ ){
		l->ww[i] = value_w( vita_setup_name( line, i ), l->h ) ;
		if( i ){
			l->sx[i] = at + GAP + slash * 0.5f ;
			at += slash + 2.0f * GAP ;
		}
		l->wx[i] = at + l->ww[i] * 0.5f ;
		at += l->ww[i] ;
	}
}

/* the screen's fade (src/fade.c), the port's words drawn after it (display_glue.c's the same) */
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

static void item( int kind, int arg, const char *s, Float x, Float y, Float h, Float a )
{
	rd_vgl_game_item( kind, arg, s, 320.0f + x * DOTS, 240.0f - y * DOTS, h * DOTS, a ) ;
}

/* the disc's blink (headline_cursor_main's) */
static void blink( PLAYER_WORK *w )
{
	w->timer1 += 9 ;
	if( w->timer1 >= 360 ) w->timer1 = 0 ;
	w->fade.trnsl = nlCos( DEG_ANG( w->timer1 ) ) * 0.5f + 0.5f ;
}

static void tint( PLAYER_WORK *w, Float c )
{
	w->fade.r = w->fade.g = w->fade.b = c ;
}

/****************************************************************/
/*			The page's pieces, each frame						*/
/****************************************************************/
static void v_ctrl( void ) ;

static void v_move( PLAYER_WORK *w )
{
	int on = lit_on( w->type ) ;
	LINE_AT l ;

	if( w->sub_no != V_CTRL && w->sub_no != V_CURSOR ) w->disp_flag = shown( w->type ) ;
	switch( w->sub_no ){
	case V_CTRL :
		v_ctrl() ;
		break ;
	case V_PILL :
	case V_BOX :
	case V_ITEM :
		/* the disc's: the cursor's line bright, the others 0.7; a greyed line darker */
		tint( w, w->type < ITEM && fixed( w->type ) ? 0.45f : on ? 1.0f : 0.7f ) ;
		break ;
	case V_NOTE :
		tint( w, 1.0f ) ;
		break ;
	case V_MARK :
		/* under the chosen value: blinking on the cursor's line, else 0.7 */
		line_at( w->type, &l ) ;
		{
			int v = vita_setup_get( w->type ) ;

			if( v < 0 || v >= l.n ) v = 0 ;
			w->pos.x = l.wx[v] ;
			w->scale.x = ( l.ww[v] + 1.3f ) / 5.0f ;
		}
		if( on && !fixed( w->type ) ){
			tint( w, 1.0f ) ;
			blink( w ) ;
		} else {
			tint( w, fixed( w->type ) ? 0.45f : 0.7f ) ;
			w->timer1 = 0 ;
			w->fade.trnsl = 1.0f ;
		}
		break ;
	case V_CURSOR :
		/* on the cursor's line's pill (EXIT's own oval), blinking */
		if( cur_row() == L_EXIT ){
			w->obj = obj_dm0c->obj[125] ;
			w->pos.x = line_x( L_EXIT ), w->pos.y = line_y( L_EXIT ), w->pos.z = -12.99f ;
			w->scale.x = 1.0f ;
			w->scale.y = 1.0f ;
		} else {
			w->obj = obj_dm0c->obj[205] ;
			w->pos.y = line_y( cur_row() ) ;
			w->pos.z = cur_row() == L_DEFAULT ? -13.0f : Z_PAGE - 0.01f ;
			w->scale.y = 0.65f ;
			if( cur_row() == L_DEFAULT ){
				w->pos.x = line_x( L_DEFAULT ) ;
				w->scale.x = 3.28f ;
			} else if( cur_row() == L_ARROW ){
				w->pos.x = line_x( L_ARROW ) ;
				w->scale.x = 1.93f ;
			} else {
				line_at( row_line( cur_page(), cur_row() ), &l ) ;
				w->pos.x = l.pill_x ;
				w->scale.x = 1.93f * l.pill_sx ;
			}
		}
		if( w->work2 != Sys->timer0 ){
			w->work2 = Sys->timer0 ;
			w->timer1 = 0 ;
		}
		blink( w ) ;
		break ;
	}
}

/* the port's words each frame: the headline's, the lines' names and values, as GAME OPTION's */
static void v_ctrl( void )
{
	Float a = screen_alpha() ;
	int line, i ;

	if( a <= 0.0f || !rd_vgl_game_item ) return ;
	/* VITA CONFIG. on the headline's oval (the disc's GAME OPTION's place: about -9, 6.45, turned 15 degrees) */
	/* in the disc's letters, where GAME OPTION's words are (their middles on the screen's 640 by 480, a texel 1.03
	   dots, turned 15 degrees), about the oval's middle */
	rd_vgl_game_item( GI_HEADLINE, -15, "VITA", 91.3f, 67.0f, 1.03f, a ) ;
	rd_vgl_game_item( GI_HEADLINE, -15, "CONFIG.", 98.6f, 93.0f, 1.03f, a ) ;
	for( line = 0 ; line < LINES ; line ++ ){
		LINE_AT l ;
		int row = line_row( line ), lit = lit_on( line ), grey = fixed( line ), v = vita_setup_get( line ) ;
		Float y = line_y( row ) ;

		if( !shown( line ) ) continue ;
		line_at( line, &l ) ;
		/* the name by its line (the item's words 15 letters at most) */
		item( GI_OPTLABEL, ( grey ? 4 << 2 : lit | ( row < 2 ? row : row < 4 ? 2 : 3 ) << 2 ) | ( line + 1 ) << 5, "", l.pill_x, y,
			  l.label_h, a ) ;
		for( i = 0 ; i < l.n ; i ++ ){
			if( i ) item( GI_OPTVALUE, grey ? 4 : 0, "/", l.sx[i], y, l.h, a ) ;
			item( GI_OPTVALUE, grey ? 4 : lit | ( i == v ) << 1, vita_setup_name( line, i ), l.wx[i], y, l.h, a ) ;
		}
	}
	/* the arrow's row: the other page's name on its pill */
	{
		LINE_AT l ;

		line_at( 0, &l ) ;
		item( GI_OPTLABEL, lit_on( ITEM | L_ARROW ) | 3 << 2 | 1 << 5, cur_page() ? "PAGE 1" : "PAGE 2", line_x( L_ARROW ),
			  line_y( L_ARROW ), l.label_h, a ) ;
		/* the arrow: right to the second page, left back to the first */
		item( GI_ARROW, lit_on( ITEM | L_ARROW ) | ( cur_page() ? 0 : 2 ) | 16 << 2, "", line_x( L_ARROW ) + ARROW_X,
			  line_y( L_ARROW ), ARROW_H, a ) ;
	}
	/* MODS changed: it takes effect at the next start, said by its values */
	if( !cur_page() && vita_setup_get( S_MODS ) != mods_on() ){
		LINE_AT l ;

		line_at( S_MODS, &l ) ;
		item( GI_CAPTION, 40 << 8 | NOTICE << 4, "", l.x1 + 0.5f, line_y( line_row( S_MODS ) ) + 0.36f, 0.62f, a ) ;
	}
	/* the second page's box: what the cursor's line does (or its row's: the arrow, DEFAULT SETTINGS, EXIT) */
	if( cur_page() ){
		int row = cur_row(), help = row < L_ARROW ? row_line( 1, row ) : row == L_ARROW ? HELP_ARROW : LINES + row - L_DEFAULT ;
		int width = ( int )( ( NOTE_X1 - NOTE_X0 - 1.4f ) * DOTS / 8.0f ) ;

		if( help >= 0 ) item( GI_CAPTION, width << 8 | help << 4 | ( help < LINES ? vita_setup_get( help ) : 0 ), "",
							   NOTE_X0 + 0.7f, NOTE_Y0 - 0.6f, NOTE_TEXT, a ) ;
	}
}

/****************************************************************/
/*			The page's pieces made								*/
/****************************************************************/
static PLAYER_WORK *v_work( int kind, int line, int obj, Float x, Float y, Float z, Float sx, Float sy )
{
	PLAYER_WORK *w ;

	if( !( w = work_get( 0, W_SYS, LIST_TOP ) ) ) return NULL ;
	w->work_func = v_move ;
	w->sub_no = kind ;
	w->type = line ;
	w->routine_0 = 0 ;
	w->timer1 = 0 ;
	w->work2 = -1 ;
	w->base_mtx = NULL ;
	w->obj = obj >= 0 ? obj_dm0c->obj[obj] : NULL ;
	w->disp_flag = obj >= 0 ;
	w->pos.x = x, w->pos.y = y, w->pos.z = z ;
	w->scale.x = sx, w->scale.y = sy, w->scale.z = 1.0f ;
	w->rot[0] = w->rot[1] = w->rot[2] = 0 ;
	w->obj_flag = OBJ_POS | OBJ_SCALE | OBJ_TRNSL | OBJ_FADE ;
	w->fade.trnsl = 1.0f ;
	w->fade.r = w->fade.g = w->fade.b = 0.7f ;
	return w ;
}

/* a black box (the disc's caps 95 and 97, its middle 96 ten units long at scale 1) from x0 to x1 */
static void box_set( int line, Float x0, Float x1, Float y, Float z )
{
	v_work( V_BOX, line, 95, x0, y, z, 1.0f, 1.0f ) ;
	v_work( V_BOX, line, 96, ( x0 + x1 ) * 0.5f, y, z, ( x1 - x0 ) / 10.0f, 1.0f ) ;
	v_work( V_BOX, line, 97, x1, y, z, 1.0f, 1.0f ) ;
}

static void page_set( void )
{
	PLAYER_WORK *w ;
	int line ;

	dm0c_wall_paper( 1 ) ;
	/* GAME OPTION's headline without its title's model (the port's words in its place) */
	if( ( w = headline_set( 0 ) ) ) work_free( w ) ;
	headline_sub_set( 0 ) ;
	v_work( V_CTRL, 0, -1, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f ) ;
	for( line = 0 ; line < LINES ; line ++ ){
		LINE_AT l ;
		Float y = line_y( line_row( line ) ) ;

		line_at( line, &l ) ;
		v_work( V_PILL, line, 87, l.pill_x, y, Z_PAGE - 0.01f, l.pill_sx, 1.0f ) ;
		v_work( V_PILL, line, 86, l.pill_x, y, Z_PAGE, l.pill_sx, 1.0f ) ;
		box_set( line, l.x0, l.x1, y, Z_PAGE ) ;
		v_work( V_MARK, line, 120, l.wx[0], y, Z_PAGE + 0.01f, 1.0f, 1.0f ) ;
	}
	/* the second page's box (a work of its first line's, shown with it); the model's own depth in its points, as the
	   card window's (put at 0) */
	v_work( V_NOTE, PAGE_LINES, NOTE_OBJ, ( NOTE_X0 + NOTE_X1 ) * 0.5f, ( NOTE_Y0 + NOTE_Y1 ) * 0.5f, 0.0f,
			( NOTE_X1 - NOTE_X0 ) / NOTE_W, ( NOTE_Y0 - NOTE_Y1 ) / NOTE_H ) ;
	/* the row to the other page: a pill as a line's (its arrow the port's, v_ctrl) */
	v_work( V_ITEM, ITEM | L_ARROW, 87, line_x( L_ARROW ), line_y( L_ARROW ), Z_PAGE - 0.01f, 1.0f, 1.0f ) ;
	v_work( V_ITEM, ITEM | L_ARROW, 86, line_x( L_ARROW ), line_y( L_ARROW ), Z_PAGE, 1.0f, 1.0f ) ;
	/* DEFAULT SETTINGS (its word, the pill 1.7 wide behind) and EXIT (its word in a small box), as the disc's */
	v_work( V_ITEM, ITEM | L_DEFAULT, 94, line_x( L_DEFAULT ), line_y( L_DEFAULT ), -12.99f, 1.0f, 1.0f ) ;
	v_work( V_ITEM, ITEM | L_DEFAULT, 86, line_x( L_DEFAULT ), line_y( L_DEFAULT ), -13.0f, 1.7f, 1.0f ) ;
	v_work( V_ITEM, ITEM | L_DEFAULT, 87, line_x( L_DEFAULT ), line_y( L_DEFAULT ), -13.01f, 1.7f, 1.0f ) ;
	v_work( V_ITEM, ITEM | L_EXIT, 126, line_x( L_EXIT ), line_y( L_EXIT ), -12.98f, 1.0f, 1.0f ) ;
	box_set( ITEM | L_EXIT, line_x( L_EXIT ) - 0.9f, line_x( L_EXIT ) + 0.9f, line_y( L_EXIT ), -13.0f ) ;
	if( ( w = v_work( V_CURSOR, 0, 205, line_x( 0 ), line_y( 0 ), Z_PAGE - 0.01f, 1.93f, 0.65f ) ) ) tint( w, 1.0f ) ;
}

/****************************************************************/
/*			The page, each frame (option_vita's)				*/
/****************************************************************/
static void leave( void )
{
	vita_setup_close() ;
	Sys->routine_2 = P_LEAVE ;
}

void host_vitacfg_move( OPTION_WORK *ow )
{
	Uint16 sw = menu_sw_get( 3 ) ;
	int line = Sys->timer0 ;

	( void )ow ;
	if( !vita_setup_open ) return ;
	switch( Sys->routine_2 ){
	case P_START :
		if( fade_cnt() ) return ;	/* OPTION's menu gone to black first */
		work_list_kill( 11 ) ;
		work_list_kill( 12 ) ;
		Sys->routine_2 ++ ;
		Sys->timer0 = 0 ;
		vita_setup_open() ;
		page_set() ;
		fade_set( 0xff000000, 10, FADE_IN ) ;
		break ;
	case P_FADE_IN :
		if( !fade_cnt() ) Sys->routine_2 ++ ;
		break ;
	case P_SELECT :
		/* R the second page, L the first, the cursor on the same row (a line the page hasn't: its last) */
		{
			int sh = vita_setup_shoulder ? vita_setup_shoulder() : 0, page = sh > 0 ;

			if( sh && page != cur_page() ){
				int row = cur_row() ;

				while( row < L_ARROW && row > 0 && row_line( page, row ) < 0 ) row -- ;
				na_req( 2 ) ;
				Sys->timer0 = page << 4 | row ;
				break ;
			}
		}
		if( cancel_ck() ){
			leave() ;
		} else if( ( sw & KEY_LEVER ) == KEY_UP || ( sw & KEY_LEVER ) == KEY_DOWN ){
			int page = cur_page(), row = ud_select_loop( sw, cur_row(), L_EXIT ), n ;

			/* the rows the page hasn't, and a greyed line, passed over (the sound already made) */
			for( n = 0 ; n < L_EXIT && row < L_ARROW && ( row_line( page, row ) < 0 || fixed( row_line( page, row ) ) ) ; n ++ ){
				row = ( row + ( ( sw & KEY_LEVER ) == KEY_UP ? L_EXIT : 1 ) ) % ( L_EXIT + 1 ) ;
			}
			Sys->timer0 = page << 4 | row ;
		} else if( cur_row() < L_ARROW ){
			line = row_line( cur_page(), cur_row() ) ;
			if( line >= 0 && ( sw & ( KEY_LEFT | KEY_RIGHT ) ) && !fixed( line ) ){
				vita_setup_set( line, lr_select( sw, vita_setup_get( line ), vita_setup_count( line ) - 1, 2 ) ) ;
			}
		} else if( cur_row() == L_ARROW ){
			/* the other page, the cursor kept on the arrow */
			if( decide_ck() || ( sw & ( KEY_LEFT | KEY_RIGHT ) ) ){
				na_req( 2 ) ;
				Sys->timer0 = ( cur_page() ^ 1 ) << 4 | L_ARROW ;
			}
		} else if( decide_ck() ){
			na_req( 2 ) ;
			if( cur_row() == L_DEFAULT ) vita_setup_default() ;
			else leave() ;
		}
		break ;
	case P_LEAVE :
		option_return() ;
		break ;
	}
}
#endif
