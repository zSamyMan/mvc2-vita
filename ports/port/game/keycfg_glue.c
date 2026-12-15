/*
 * keycfg_glue.c  OPTION's BUTTON CONFIG on the PS Vita (src/dc/home_menu.c's option_key under HOST_PORT): the
 * port's mapping (vita/pad_map.c) on the disc's pieces of the page (src/dc/dm0c_key.c's: the box, the pills and their
 * arrows, the jobs' words, DEFAULT SETTINGS, EXIT), the console's own buttons' glyphs and the new lines' words drawn
 * by the port (rd_vgl_game_item). Routines only, as the other glue in the game's program: its data keeps the disc's
 * layout.
 *
 *   a handheld  one box, PLAYER1's, taller: the face buttons, L, R, the rear panel's halves, the right stick's up and
 *               down, CONTROL TYPE, COMMAND, DEFAULT SETTINGS, EXIT (no VIBRATE: the console has no motor)
 *   a PS TV     both sides' boxes: the face buttons, L1, R1, L2, R2, CONTROL TYPE, VIBRATE (a DualShock's motors),
 *               COMMAND, DEFAULT SETTINGS, EXIT
 *
 * CONTROL TYPE sets the side's mapping to a scheme's (the settings menu's), CUSTOM when it is none of them; a handheld's
 * console beside its box with the mapping on it. The mapping is written to env.txt as the page closes. The pause's
 * BUTTON CONFIG (src/pl_sw.c) is the same mapping's in its text window (host_key_pause).
 */
#include "player.h"
#include "dm.h"

#ifdef __vita__
#include "../vita/pad_map.h"

/* the port's (render/rd_vgl.h's, vita_sys.h's): the game's program has none of its headers */
enum { RD_GI_LABEL, RD_GI_ROW, RD_GI_VALUE, RD_GI_KEY, RD_GI_GLYPH, RD_GI_PIC, RD_GI_ARROW, RD_GI_DIAGRAM } ;
void rd_vgl_game_item( int kind, int arg, const char *s, float gx, float gy, float height, float alpha ) ;
int vita_pstv( void ) ;
/* weak, as option_glue.c's: the program's link (tools/gen_host.py) makes a stub of a strong reference that nothing in
   the game's program defines; a weak one is left for the port's link */
#pragma weak rd_vgl_game_item
#pragma weak vita_pstv
#pragma weak pad_map
#pragma weak pad_scheme
#pragma weak pad_map_preset
#pragma weak pad_map_apply
#pragma weak pad_map_save
#pragma weak pad_map_save_changed
#pragma weak pad_map_schemes
#pragma weak pad_map_scheme_name
#pragma weak pad_map_match
#pragma weak pad_map_settle

extern int home_menu_sw_ck( Uint16 side ) ;			/* src/dc/home_menu.c */
extern int lr_select( Uint16 sw, int no, int max, int mode ) ;
extern int ud_select_loop( Uint16 sw, int no, int max ) ;
extern void vib_req( int pl_no, int no ) ;				/* src/vib.c */

/* a row: a source of the pad (pad_map.h's PM_), or one of these */
enum { ROW_CTYPE = 20, ROW_COMMAND, ROW_DEFAULT, ROW_EXIT, ROW_VIB } ;
/* a piece's kind (the work's sub_no) */
enum { K_CTRL, K_BOX, K_NAME, K_PIECE, K_MARK, K_WORD, K_EXIT_LIT, K_PANEL } ;

static const unsigned char rows_vita[15] = {
	PM_SQUARE, PM_TRIANGLE, PM_CROSS, PM_CIRCLE, PM_L, PM_R, PM_REAR_L, PM_REAR_R, PM_UP, PM_DOWN, PM_SELECT,
	ROW_CTYPE, ROW_COMMAND, ROW_DEFAULT, ROW_EXIT
} ;
static const unsigned char rows_tv[14] = {
	PM_SQUARE, PM_TRIANGLE, PM_CROSS, PM_CIRCLE, PM_L, PM_R, PM_L2, PM_R2, PM_SELECT, ROW_CTYPE, ROW_VIB, ROW_COMMAND, ROW_DEFAULT,
	ROW_EXIT
} ;

/* a box's place: its middle across (cx) and up (cy), each side's (the disc's boxes stand at different heights, under
   and beside the page's title), and its size (sx, sy: the disc's box, its grey panel, is about 9.2 by 10.3 units).
   Inside it, from cx: the words' left end, the glyphs' middle and the pills' right end (their right arrows beyond);
   the first row's height above cy and the rows' step; the pills' width and height (pk, py: the disc's 1) and the
   words' and glyphs' height; CONTROL TYPE's picture's middle and height (the game's dots).
   Inside the game's 4:3 (12.38 units each side of the middle, for ASPECT_RATIO=ORIGINAL), under the page's pink bar
   and its title, clear of the MARVEL VS. CAPCOM 2 logo and the stripe at the bottom right */
typedef struct {
	Float cx[2], cy[2], sx, sy, label, glyph, pill_r, row0, step, pk, py, text_h, glyph_h, pic_y, pic_h ;
	int rows ;
	const unsigned char *row ;
} KC_PLACE ;

static const KC_PLACE place_vita = {
	{ -5.85f, -5.85f }, { -2.255f, -2.255f }, 1.15f, 1.032f, -4.25f, -3.85f, 3.8f, 4.4f, 0.645f, 0.68f, 0.64f, 0.48f,
	0.48f, 108.0f, 262.0f, 15, rows_vita
} ;
static const KC_PLACE place_tv = {
	{ -5.85f, 5.85f }, { -1.9f, -0.15f }, 1.15f, 0.97f, -4.25f, -3.85f, 3.8f, 4.1f, 0.62f, 0.68f, 0.6f, 0.46f, 0.46f,
	141.0f, 238.0f, 14, rows_tv
} ;

static const KC_PLACE *kc( void )
{
	return vita_pstv() ? &place_tv : &place_vita ;
}

/* a pill's middle and half its width: a job's (wide), or a setting's (COMMAND, CONTROL TYPE: narrow, as the disc's) */
#define PILL_HALF	2.95f
#define NARROW_HALF	1.7f

static Float pill_half( int r )
{
	return r == ROW_COMMAND || r == ROW_CTYPE || r == ROW_VIB ? NARROW_HALF : PILL_HALF * kc()->pk ;
}

static Float pill_x( int r )
{
	return kc()->pill_r - pill_half( r ) ;
}

static int kc_sides( void )
{
	return vita_pstv() ? 2 : 1 ;
}

static Float row_y( int side, int row )
{
	return kc()->cy[side] + kc()->row0 - kc()->step * ( Float )row ;
}

/* the jobs' words (src/dc/dm0c_key.c's key_mark_obj), OFF's (VIBRATE's), COMMAND's */
static const Uint16 job_obj[12] = { 196, 198, 197, 199, 193, 194, 200, 201, 191, 192, 195, 202 } ;
#define OBJ_ON		189
#define OBJ_OFF		190
#define OBJ_COMMAND	187

/* the screen's fade (src/fade.c), the port's words drawn after it: a fade out's next step's, so they are gone on the
   frame that is all black (dm0c_option.c's VITA CONFIG. word's the same) */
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

/* x, y, z of the 2D camera to the game's 640 by 480 (320 / -z to a unit) */
static void item( int kind, int arg, const char *s, Float x, Float y, Float h, Float a )
{
	const Float z = -12.38f, k = 320.0f / -z ;

	rd_vgl_game_item( kind, arg, s, 320.0f + x * k, 240.0f - y * k, h * k, a ) ;
}

static int lit( int side, int row )
{
	return Sys->option_cursor[side] == row ;
}

/****************************************************************/
/*			The page's pieces, each frame						*/
/****************************************************************/
static void kc_fade( PLAYER_WORK *w, Float rgb )
{
	w->fade.r = w->fade.g = w->fade.b = rgb ;
}

static void kc_ctrl( PLAYER_WORK *w ) ;

static void kc_move( PLAYER_WORK *w )
{
	const KC_PLACE *p = kc() ;
	int side = w->sub_type, row = w->type ;

	switch( w->sub_no ){
	case K_CTRL :
		kc_ctrl( w ) ;
		break ;
	case K_PIECE :
	case K_WORD :
		kc_fade( w, lit( side, row ) ? 1.0f : 0.6f ) ;
		break ;
	case K_EXIT_LIT :
		w->disp_flag = lit( side, row ) ;
		break ;
	case K_MARK : {
		int r = p->row[row], job ;

		if( r == ROW_COMMAND ) w->obj = obj_dm0c->obj[OBJ_COMMAND + ( option_w.com_time[side] & 1 )] ;
		else if( r == ROW_VIB ) w->obj = obj_dm0c->obj[option_w.vib_bit & 1 << side ? OBJ_ON : OBJ_OFF] ;
		else {
			job = pad_map[side][r] ;
			w->obj = obj_dm0c->obj[job < 12 ? job_obj[job] : OBJ_OFF] ;
		}
		kc_fade( w, lit( side, row ) ? 1.0f : 0.7f ) ;
		break ;
	}
	}
}

/* the port's words and glyphs, and CONTROL TYPE's picture, each frame */
static void kc_ctrl( PLAYER_WORK *w )
{
	static const char *const names[PM_SOURCES] = {
		"", "", "", "", "L", "R", "REAR L", "REAR R", "STICK UP", "STICK DOWN", "L2", "R2", "SELECT"
	} ;
	const KC_PLACE *p = kc() ;
	Float a = screen_alpha() ;
	int side, row ;

	if( a <= 0.0f ) return ;
	for( side = 0 ; side < kc_sides() ; side ++ ){
		Float cx = p->cx[side] ;

		for( row = 0 ; row < p->rows ; row ++ ){
			int r = p->row[row], l = lit( side, row ) ;
			Float y = row_y( side, row ), h = p->text_h ;

			if( r <= PM_CIRCLE ){
				static const int shape[4] = { 0, 1, 2, 3 } ;

				item( RD_GI_GLYPH, shape[r] | ( l ? 16 : 0 ), "", cx + p->glyph, y, p->glyph_h, a ) ;
			} else if( r == PM_L || r == PM_R ){
				item( RD_GI_KEY, l, vita_pstv() ? ( r == PM_L ? "L1" : "R1" ) : names[r], cx + p->glyph, y, p->glyph_h, a ) ;
			} else if( r == PM_L2 || r == PM_R2 ){
				item( RD_GI_KEY, l, names[r], cx + p->glyph, y, p->glyph_h, a ) ;
			} else if( r < PM_SOURCES ){
				item( RD_GI_ROW, l, names[r], cx + p->label, y, h, a ) ;
			} else if( r == ROW_CTYPE ){
				item( RD_GI_ROW, l, "CONTROL TYPE", cx + p->label, y, h, a ) ;
				/* the scheme the mapping is, or CUSTOM when it is none of them */
				item( RD_GI_VALUE, l, pad_map_match( side ) >= 0 ? pad_map_scheme_name( pad_map_match( side ) ) : "CUSTOM",
				      cx + pill_x( r ), y, h, a ) ;
			} else if( r == ROW_COMMAND ){
				item( RD_GI_ROW, l, "COMMAND", cx + p->label, y, h, a ) ;
			} else if( r == ROW_VIB ){
				item( RD_GI_ROW, l, "VIBRATE", cx + p->label, y, h, a ) ;
			}
			/* the arrows each side of a pill: the glyphs' rows blue to purple down the box, the words' magenta, lit
			   cyan (the disc's, which come with its letters' and words' models, not drawn here) */
			if( r < PM_SOURCES || r == ROW_CTYPE || r == ROW_COMMAND || r == ROW_VIB ){
				int tone = ( r <= PM_R || r == PM_L2 || r == PM_R2 ) ? row * 15 / ( p->rows - 1 ) : 16 ;
				Float d = pill_half( r ) + 0.36f ;

				item( RD_GI_ARROW, l | tone << 2, "", cx + pill_x( r ) - d, y, 0.5f, a ) ;
				item( RD_GI_ARROW, l | 2 | tone << 2, "", cx + pill_x( r ) + d, y, 0.5f, a ) ;
			}
		}
	}
	/* while a side's cursor is on CONTROL TYPE: a handheld's console beside its box, the side's mapping on it, from the
	   box's right edge to the screen's (the game's dots: its left end, top and height); a PS TV's scheme's picture
	   over its two boxes */
	/* a handheld's console beside its box, always, its mapping on it (the game's dots: its left end, clear of the box,
	   its top and height); a PS TV shows none */
	if( kc_sides() == 1 ){
		Float right = p->cx[0] + 4.62f * p->sx ;

		rd_vgl_game_item( RD_GI_DIAGRAM, 0, "", 320.0f + right * 25.85f + 40.0f, p->pic_y, p->pic_h, a ) ;
	}
}

/****************************************************************/
/*			The page's pieces made								*/
/****************************************************************/
static PLAYER_WORK *kc_work( int kind, int side, int row, int obj, Float x, Float y, Float z, Float sx, Float sy )
{
	PLAYER_WORK *w ;

	if( !( w = work_get( 0, W_SYS, LIST_TOP ) ) ) return NULL ;
	w->work_func = kc_move ;
	w->sub_no = kind ;
	w->sub_type = side ;
	w->type = row ;
	w->routine_0 = 0 ;
	w->base_mtx = NULL ;
	w->obj = obj >= 0 ? obj_dm0c->obj[obj] : NULL ;
	w->disp_flag = obj >= 0 ;
	w->pos.x = x, w->pos.y = y, w->pos.z = z ;
	w->scale.x = sx, w->scale.y = sy, w->scale.z = 1.0f ;
	w->rot[0] = w->rot[1] = w->rot[2] = 0 ;
	w->obj_flag = OBJ_POS | OBJ_SCALE | OBJ_TRNSL | OBJ_FADE ;
	w->fade.trnsl = 1.0f ;
	w->fade.r = w->fade.g = w->fade.b = 1.0f ;
	return w ;
}

/* a pill (dm0c_key.c's key_parts0, or key_parts2's narrower) about x, y: its ends and middle, two layers */
static void kc_pill( int side, int row, Float x, Float y, int narrow )
{
	const Float k = narrow ? 1.0f : kc()->pk, py = kc()->py ;
	const Float ofs = ( narrow ? 1.39f : 2.64f ) * k, width = ( narrow ? 1.41f : 2.4f ) * k ;
	int layer ;

	for( layer = 0 ; layer < 2 ; layer ++ ){
		Float z = layer ? -12.39f : -12.4f ;
		int m = 163 + layer * 3 ;

		kc_work( K_PIECE, side, row, m, x - ofs, y, z, k, py ) ;
		kc_work( K_PIECE, side, row, m + 1, x, y, z, width, py ) ;
		kc_work( K_PIECE, side, row, m + 2, x + ofs, y, z, k, py ) ;
	}
}

void host_key_set( void )
{
	static const FADE_COL box_fade[2] = { { 1.0f, 1.0f, 0.75f, 1.0f }, { 1.0f, 0.0f, 1.0f, 1.0f } } ;
	const KC_PLACE *p = kc() ;
	PLAYER_WORK *w ;
	int side, row ;

	kc_work( K_CTRL, 0, 0, -1, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f ) ;
	for( side = 0 ; side < kc_sides() ; side ++ ){
		Float cx = p->cx[side], top = p->cy[side] + 5.48f * p->sy ;

		/* the grey panel (170, made about the disc's first box, -6, -2) and its outline (161, about its own middle) */
		kc_work( K_PANEL, side, 0, 170, cx + 6.0f * p->sx, p->cy[side] + 2.0f * p->sy, 0.0f, p->sx, p->sy ) ;
		if( ( w = kc_work( K_BOX, side, 0, 161, cx, p->cy[side], -12.39f, p->sx, p->sy ) ) ) w->fade = box_fade[side] ;
		kc_work( K_NAME, side, 0, side ? 204 : 203, cx - 1.5f * p->sx, top - 0.63f, -12.39f, 1.0f, 1.0f ) ;
		for( row = 0 ; row < p->rows ; row ++ ){
			int r = p->row[row] ;
			Float y = row_y( side, row ) ;

			if( r < PM_SOURCES || r == ROW_CTYPE || r == ROW_COMMAND || r == ROW_VIB ){
				int narrow = r == ROW_COMMAND || r == ROW_CTYPE || r == ROW_VIB ;

				kc_pill( side, row, cx + pill_x( r ), y, narrow ) ;
				if( r != ROW_CTYPE ){
					kc_work( K_MARK, side, row, OBJ_OFF, cx + pill_x( r ), y, -12.38f, narrow ? 1.0f : p->pk, p->py ) ;
				}
			} else if( r == ROW_DEFAULT ){
				kc_work( K_WORD, side, row, 94, cx - 0.57f, y, -12.39f, 1.0f, 1.0f ) ;
			} else {
				/* EXIT: its oval (key_parts3), lit with 205 under the cursor */
				kc_work( K_PIECE, side, row, 124, cx, y, -12.37f, 1.0f, 0.75f ) ;
				kc_work( K_PIECE, side, row, 127, cx, y, -12.38f, 0.45f, 0.2f ) ;
				kc_work( K_PIECE, side, row, 128, cx, y, -12.39f, 0.45f, 0.2f ) ;
				kc_work( K_EXIT_LIT, side, row, 205, cx, y, -12.4f, 1.0f, 1.0f ) ;
			}
		}
	}
}

/****************************************************************/
/*			The page's buttons, each side's						*/
/****************************************************************/
static void kc_leave( int se )
{
	Sys->routine_2 ++ ;
	na_req( se ) ;
	pad_map_apply() ;
	pad_map_save() ;
}

void host_key_move( OPTION_WORK *ow )
{
	const KC_PLACE *p = kc() ;
	int side ;

	for( side = 0 ; side < kc_sides() && Sys->routine_2 == 2 ; side ++ ){
		Uint16 sw = menu_sw_get( 1 << side ) ;
		int cur = Sys->option_cursor[side], r = p->row[cur] ;

		if( sw == KEY_UP || sw == KEY_DOWN ){
			Sys->option_cursor[side] = ud_select_loop( sw, cur, p->rows - 1 ) ;
		} else if( sw == KEY_LEFT || sw == KEY_RIGHT ){
			if( r < PM_SOURCES ){
				/* the game's six always have a job; the others may have none (OFF, 12) */
				pad_map[side][r] = ( unsigned char )lr_select( sw, pad_map[side][r], r < PM_REAR_L ? 11 : 12, 2 ) ;
				pad_map_settle( side ) ;	/* onto another scheme's mapping: that scheme */
			} else if( r == ROW_CTYPE ){
				const int *list ;
				int n = pad_map_schemes( &list ), i, at = 0 ;

				for( i = 0 ; i < n ; i ++ ) if( list[i] == pad_scheme[side] ) at = i ;
				at = lr_select( sw, at, n - 1, 2 ) ;
				pad_map_preset( side, list[at], 1 ) ;
			} else if( r == ROW_COMMAND ){
				ow->com_time[side] ^= 1 ;
				na_req( 4 ) ;
			} else if( r == ROW_VIB ){
				ow->vib_bit ^= 1 << side ;
				na_req( 4 ) ;
				if( ow->vib_bit & 1 << side ) vib_req( side, 8 ) ;	/* a shake, as the disc's */
			}
		} else if( home_menu_sw_ck( side ) ){
			if( r == ROW_DEFAULT ){
				pad_map_preset( side, pad_scheme[side], 1 ) ;
				ow->com_time[side] = 0 ;
				na_req( 2 ) ;
			} else if( r == ROW_EXIT ){
				kc_leave( 2 ) ;
			}
		} else if( sw_work[side].on & KEY_HK ){
			kc_leave( 3 ) ;
		}
	}
}

/****************************************************************/
/*			The pause's BUTTON CONFIG (src/pl_sw.c's window of	*/
/*			text): a side's column, each frame					*/
/****************************************************************/
/* its lines: a handheld's (no VIBRATE), a PS TV's */
static const unsigned char pause_vita[14] = {
	PM_SQUARE, PM_TRIANGLE, PM_CROSS, PM_CIRCLE, PM_L, PM_R, PM_REAR_L, PM_REAR_R, PM_UP, PM_DOWN, PM_SELECT, ROW_COMMAND,
	ROW_DEFAULT, ROW_EXIT
} ;
static const unsigned char pause_tv[13] = {
	PM_SQUARE, PM_TRIANGLE, PM_CROSS, PM_CIRCLE, PM_R, PM_R2, PM_L, PM_L2, PM_SELECT, ROW_VIB, ROW_COMMAND, ROW_DEFAULT, ROW_EXIT
} ;
/* the jobs' words (pl_sw.c's pause_mes'), then none */
static const char *const pause_job[13] = {
	"L.PUNCH", "H.PUNCH", "L.KICK", "H.KICK", "PARTNER-A", "PARTNER-B", "L.P+H.P", "L.K+H.K", "L.P+L.K", "H.P+H.K",
	"PARTNER-A+B", "TAUNT", "OFF"
} ;
/* the window's units (4 dots; a character 3 wide, a line 4 high): PLAYERn's line and the first line's */
#define PAUSE_NAME_Y	32
#define PAUSE_ROW_Y		36

int host_key_handheld( void )
{
	return !vita_pstv() ;
}

/* a word at x, its first character's (the units'), centred about mid when x is below 0 */
static int pause_text( int x, int y, int col, const char *s, int mid )
{
	int len = 0 ;

	while( s[len] ) len ++ ;
	if( x < 0 ) x = mid - len * 3 / 2 ;
	STrPrint( ( Uint8 )x, ( Uint8 )y, ( Uint8 )col, "%s", s ) ;
	return len ;
}

/* the column's lines and its cursor's (decide: the side's choice pressed); the cursor's bar kept in b->unk_0b (its
   left end, right end and line: pl_sw.c's btn_config_disp draws it); 1 when EXIT is chosen, 2 when a setting changed */
int host_key_pause( BTN_WORK *b, int decide )
{
	static const char *const names[PM_SOURCES] = {
		"", "", "", "", "L", "R", "REAR L", "REAR R", "STICK UP", "STICK DOWN", "L2", "R2", "SELECT"
	} ;
	const int tv = vita_pstv() != 0, side = b->side & 1, n = tv ? 13 : 14, sources = tv ? 9 : 11 ;
	const unsigned char *row = tv ? pause_tv : pause_vita ;
	/* the column: its left end, the left arrow's (the right's 36 on, the setting centred between them) */
	const int x0 = tv ? 30 + side * 53 : 40, lt = x0 + ( tv ? 9 : 39 ), mid = lt + 20 ;
	Uint16 sw = sw_work[side].on | sw_work[side].rep ;
	int i, ret = 0, old = b->cursor ;

	if( b->cursor < 0 || b->cursor >= n ) b->cursor = 0 ;
	if( sw & KEY_UP ) b->cursor = ( Sint8 )( ( b->cursor + n - 1 ) % n ) ;
	if( sw & KEY_DOWN ) b->cursor = ( Sint8 )( ( b->cursor + 1 ) % n ) ;
	if( old != b->cursor ) na_req( 1 ) ;

	/* the cursor's line's setting */
	{
		int r = row[b->cursor], d = ( sw & KEY_RIGHT ) ? 1 : ( sw & KEY_LEFT ) ? -1 : 0 ;

		if( r < PM_SOURCES && d ){
			int max = r < PM_REAR_L ? 12 : 13 ;	/* the game's six always have a job; the others may have none */

			pad_map[side][r] = ( unsigned char )( ( pad_map[side][r] + max + d ) % max ) ;
			pad_map_settle( side ) ;
			na_req( 4 ) ;
			ret = 2 ;
		} else if( r == ROW_VIB && d ){
			b->vib ^= 1 ;
			na_req( 4 ) ;
			/* the options' first (vib_req asks them), then a shake, as the game's */
			option_w.vib_bit = ( Sint8 )( ( option_w.vib_bit & ~( 1 << side ) ) | b->vib << side ) ;
			if( b->vib ) vib_req( side, 8 ) ;
			ret = 2 ;
		} else if( r == ROW_COMMAND && d ){
			b->com_time ^= 1 ;
			na_req( 4 ) ;
			ret = 2 ;
		} else if( r == ROW_DEFAULT && decide ){
			/* the scheme's mapping, the game's settings as its own DEFAULT SETTINGS left them */
			pad_map_preset( side, pad_scheme[side], 1 ) ;
			b->vib = 0 ;
			b->com_time = 0 ;
			na_req( 2 ) ;
			ret = 2 ;
		} else if( r == ROW_EXIT && decide ){
			na_req( 2 ) ;
			ret = 1 ;
		}
	}

	STrPrint( ( Uint8 )x0, PAUSE_NAME_Y, ( Uint8 )( side + 32 ), "PLAYER%d", side + 1 ) ;
	for( i = 0 ; i < n ; i ++ ){
		int r = row[i], y = PAUSE_ROW_Y + i * 4, lit = b->cursor == i, col, at = 0, len = 0 ;
		const char *value = NULL ;

		/* the colours: the buttons' lines down the game's six (40 to 45), VIBRATE's, COMMAND's, DEFAULT's, EXIT's */
		col = r < PM_SOURCES ? 40 + i * 5 / ( sources - 1 ) : r == ROW_VIB ? 46 : r == ROW_COMMAND ? 47 :
		      r == ROW_DEFAULT ? 48 : 49 ;
		if( r <= PM_CIRCLE ){
			static const char *const face[4] = { "SQUARE", "TRIANGLE", "CROSS", "CIRCLE" } ;

			rd_vgl_game_item( RD_GI_GLYPH, r | ( lit ? 16 : 0 ), "", option_w.adjust_x + x0 * 4.0f + 6.0f,
					  option_w.adjust_y + y * 4.0f + 8.0f, 13.0f, 1.0f ) ;
			if( !tv ) pause_text( x0 + 5, y, col, face[r], 0 ) ;	/* a handheld's: its name past the glyph */
		} else if( !tv && ( r == PM_L || r == PM_R ) ){
			pause_text( x0, y, col, r == PM_L ? "LEFT BUMPER" : "RIGHT BUMPER", 0 ) ;
		} else if( tv && ( r == PM_L || r == PM_R || r == PM_L2 || r == PM_R2 ) ){
			/* a PS TV's shoulders in the window's letters, each side's two together (R1, R2, then L1, L2) */
			pause_text( x0, y, col, r == PM_L ? "L1" : r == PM_R ? "R1" : names[r], 0 ) ;
		} else if( r == PM_SELECT && tv ){
			/* a PS TV's two columns leave three characters before the arrow: the word as the shoulders' are drawn,
			   smaller */
			rd_vgl_game_item( RD_GI_KEY, lit, "SELECT", option_w.adjust_x + x0 * 4.0f + 16.0f,
					  option_w.adjust_y + y * 4.0f + 8.0f, 9.0f, 1.0f ) ;
		} else if( r < PM_SOURCES ){
			pause_text( x0, y, col, names[r], 0 ) ;
		} else if( r == ROW_VIB ){
			pause_text( x0, y, col, "VIBRATE", 0 ) ;
		} else if( r == ROW_COMMAND ){
			pause_text( x0, y, col, "COMMAND", 0 ) ;
		}
		if( r < PM_SOURCES ) value = pause_job[pad_map[side][r] < 12 ? pad_map[side][r] : 12] ;
		else if( r == ROW_VIB ) value = b->vib ? "ON" : "OFF" ;
		else if( r == ROW_COMMAND ) value = b->com_time ? "LONG" : "NORMAL" ;
		if( value ){
			/* the arrows each side, the setting between them; a PS TV's VIBRATE and COMMAND where the disc's are (past
			   their longer words) */
			int l = lt, m = mid, g = lt + 36 ;

			if( tv && ( r == ROW_VIB || r == ROW_COMMAND ) ){
				l = x0 + ( r == ROW_VIB ? 27 : 24 ) ;
				g = x0 + 45 ;
				m = x0 + 38 ;
			}
			STrPrint( ( Uint8 )l, ( Uint8 )y, ( Uint8 )col, "<" ) ;
			STrPrint( ( Uint8 )g, ( Uint8 )y, ( Uint8 )col, ">" ) ;
			len = pause_text( -1, y, col, value, m ) ;
			at = m - len * 3 / 2 ;
		} else {
			/* DEFAULT SETTINGS and EXIT centred in the column */
			len = pause_text( -1, y, col, r == ROW_DEFAULT ? "DEFAULT SETTINGS" : "EXIT", ( x0 + lt + 39 ) / 2 ) ;
			at = ( x0 + lt + 39 ) / 2 - len * 3 / 2 ;
		}
		if( lit ){
			b->unk_0b[0] = ( Uint8 )at ;
			b->unk_0b[1] = ( Uint8 )( at + len * 3 ) ;
			b->unk_0b[2] = ( Uint8 )y ;
		}
	}
	return ret ;
}

/* the pause's lines kept (each change, and as it closes): written to env.txt when they changed */
void host_key_store( void )
{
	pad_map_save_changed() ;
}
#endif
