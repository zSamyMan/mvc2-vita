/* training_glue.c  The MOD TOOL's (paxtez) Enhanced Training Mode ("ATK INFO MOD"), written again in C: its training
   display in place of the disc's DAMAGE, TOTAL DAMAGE and MAX COMBO (vs_sys.c's training_disp, mods_hooks.h). A
   panel for each side shown, its lines one under another (the user's layout): DAMAGE the last hit's, TOTAL DAMAGE the
   combo's, STUN left before a dizzy, UNFLY the other side's jump attacks left (kicks/punches), FLYING SCREEN while an
   air combo's finisher has the player flying. START + LIGHT KICK held on side 1's pad gives the other side its jump attacks again.

   Routines only, as the other glue in the game's program: its data and bss keep the disc's layout. */
#include "player.h"
#include "mods_hooks.h"

extern int sprintf( char *s, const char *fmt, ... ) ;	/* the C library's, as vs_sys.c declares it */

#ifdef TARGET_DC

/* the panel's place and sizes, in the polygon font's steps (4 of the game's 640 by 480 dots; a letter 3 along) */
#define LETTER		3
#define LABELS		13			/* "TOTAL DAMAGE:", the longest name */
#define VALUES		5			/* "15/15" */
#define WIDTH		( ( LABELS + 1 + VALUES ) * LETTER )
#define LEFT		3			/* side 1's from the 4:3 screen's left, 12 dots in */
#define RIGHT		156			/* side 2's right end, 16 dots in from its right (its last letter, 16 wide, 4 past it) */
#define LINE		5			/* 20 dots down each line */
#define F_LABEL		56			/* orange, as the reference's names */
#define F_VALUE		29			/* white */
#define F_FLY		53			/* white to red */

/* a line: its name at x, its value right aligned at the panel's right end; MES_Y_SIDE: moved with the gauges on a
   screen wider than 4:3 (the game's text on their row), out to the 16:9 screen's sides */
static void info_line( int x, int y, const char *name, const char *value )
{
	int n = 0 ;

	while( value[n] ) n ++ ;
	STrPrint( x, y | MES_Y_SIDE, F_LABEL, "%s", name ) ;
	STrPrint( x + WIDTH - n * LETTER, y | MES_Y_SIDE, F_VALUE, "%s", value ) ;
}

/* the panel of a side's player (the side training_disp asks for, as training_dm_disp's): under its gauges, side 1's
   from the left, side 2's to the right, each line under the one before */
void host_training_info( int side )
{
	PLAYER_WORK *pl_w = vs_sys_w->team_w[side][0] ;
	PLAYER_WORK *em_w = vs_sys_w->team_w[side ^ 1][0] ;
	Uint8 jump = ( Uint8 )em_w->jump_atk_cnt ;
	int x = pl_w->pl_no ? RIGHT - WIDTH : LEFT ;
	int y = Sys->disp_line + 26 ;		/* the mod's line 29 at the screen's usual size (disp_line 3) */
	char v[16] ;

	sprintf( v, "%d", pl_w->vital_dm ) ;
	info_line( x, y, "DAMAGE:", v ) ;
	sprintf( v, "%d", pl_w->combo_vital - pl_w->combo_damage ) ;
	info_line( x, y + LINE, "TOTAL DAMAGE:", v ) ;
	sprintf( v, "%d", ( Sint8 )pl_w->stun_cnt ) ;
	info_line( x, y + LINE * 2, "STUN:", v ) ;
	/* the other side's jump attacks left: kicks (the high nibble), then punches */
	sprintf( v, "%d/%d", jump >> 4, jump & 15 ) ;
	info_line( x, y + LINE * 3, "UNFLY:", v ) ;
	if( ( Sint8 )pl_w->fly_screen_flag > 0 ) STrPrint( x, ( y + LINE * 4 ) | MES_Y_SIDE, F_FLY, "FLYING SCREEN" ) ;
	if( sw_work[0].now == ( KEY_START | KEY_LK ) ) em_w->jump_atk_cnt = -1 ;
}

#endif
