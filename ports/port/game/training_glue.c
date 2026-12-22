/* training_glue.c  The MOD TOOL's (paxtez) Enhanced Training Mode ("ATK INFO MOD"), written again in C: its training
   display in place of the disc's DAMAGE, TOTAL DAMAGE and MAX COMBO (vs_sys.c's training_disp, mods_hooks.h). One
   line for each side shown: H the last hit's damage, T the combo's total, D the stun left before a dizzy, and the
   other side's jump attacks left (UK its kicks, P its punches); FS while an air combo's finisher has the player
   flying. START + LIGHT KICK held on side 1's pad gives the other side its jump attacks again.

   Routines only, as the other glue in the game's program: its data and bss keep the disc's layout. */
#include "player.h"
#include "mods_hooks.h"

#ifdef TARGET_DC

/* the mod's line, a side's player (the side training_disp asks for, as training_dm_disp's) */
void host_training_info( int side )
{
	PLAYER_WORK *pl_w = vs_sys_w->team_w[side][0] ;
	PLAYER_WORK *em_w = vs_sys_w->team_w[side ^ 1][0] ;
	Uint8 jump = ( Uint8 )em_w->jump_atk_cnt ;
	int x = pl_w->pl_no * 86 + 2 ;
	int y = Sys->disp_line + 26 ;		/* the mod's line 29 at the screen's usual size (disp_line 3) */

	STrPrint( x, y, 52, "H%3d", pl_w->vital_dm ) ;
	STrPrint( x + 14, y, 53, "T%3d", pl_w->combo_vital - pl_w->combo_damage ) ;
	STrPrint( x + 28, y, 54, "D%3d", ( Sint8 )pl_w->stun_cnt ) ;
	STrPrint( x + 42, y, 55, "UK%2d P%2d", jump >> 4, jump & 15 ) ;
	if( ( Sint8 )pl_w->fly_screen_flag > 0 ) STrPrint( x, y + 5, 41, "FS" ) ;
	if( sw_work[0].now == ( KEY_START | KEY_LK ) ) em_w->jump_atk_cnt = -1 ;
}

#endif
