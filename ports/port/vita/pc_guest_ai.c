/* pc_guest_ai.c  The PC guest's side of the game's program (pc_guest.h): the game's computer (em_play.c) run on a copy
   of the state, so that what it decides can be pressed on the pad. Nothing here may keep data: the program's data and
   bss are hashed place by place against the console's */
#include "player.h"
#include "pc_guest.h"

extern void em_play( PLAYER_WORK *pl_w ) ;
extern void em_init( PLAYER_WORK *pl_w ) ;
extern void em_near_set( PLAYER_WORK *pl_w ) ;
extern int em_guard_ck( PLAYER_WORK *pl_w ) ;
extern int em_atck_kind( PLAYER_WORK *pl_w ) ;
extern PLAYER_WORK *em_atck_near( PLAYER_WORK *pl_w ) ;

#define KEEP_FROM	( ( unsigned )&( ( PLAYER_WORK * )0 )->cpu_routine_1 )
#define KEEP_TO		( ( unsigned )&( ( PLAYER_WORK * )0 )->entry_routine_1 )

#define GUEST_LEVEL	20	/* how well it plays, of 0 to 31: the Versus has no level of its own */

typedef struct {
	PLAYER_WORK	pl[6] ;		/* the game's, put back */
	unsigned char	vs[sizeof( vs_sys_work )] ;
	unsigned char	keep[6][0x100] ;	/* the computer's own fields, for each player work: in no game's state */
	unsigned char	on[6] ;
	PLAYER_WORK	*atck_w ;	/* the attack its guard's chance was last taken for */
	int	atck_no, guard ;
} GUEST_MEM ;

unsigned pc_guest_size( void )
{
	return sizeof( GUEST_MEM ) ;
}

void pc_guest_think( void *mem, GUEST_WISH *w, int side, int script )
{
	GUEST_MEM *m = mem ;
	PLAYER_WORK *pl_w, *ew ;
	int i, level, size = KEEP_TO - KEEP_FROM ;

	w->fight = 0 ;
	w->act = -1 ;
	w->special = w->guard = 0 ;
	w->pad = 0 ;
	if( vs_sys_work.vs_st != VS_FIGHT ){
		for( i = 0 ; i < 6 ; i ++ ) m->on[i] = 0 ;
		return ;
	}
	pl_w = vs_sys_work.team_w[side][0] ;
	if( !pl_w || !pl_w->be_flag || pl_w->routine_0 != PL_FIGHT || !pl_w->target_w || !pl_w->cpu_adrs[0] ) return ;
	w->fight = 1 ;
	w->pl_type = pl_w->pl_type ;
	w->pl_dir = pl_w->pl_dir & 1 ;
	w->air = pl_w->pl_stance == STANCE_AIR ;

	memcpy( m->pl, pl_work, sizeof( m->pl ) ) ;
	memcpy( m->vs, &vs_sys_work, sizeof( m->vs ) ) ;
	pc_guest_thinking = 1 ;
	pc_guest_act = -1 ;
	level = cpu_level_work.level ;
	cpu_level_work.level = GUEST_LEVEL ;
	i = pl_w - pl_work ;
	if( !m->on[i] ){
		pl_w->cpu_loop_max = 0 ;
		pl_w->fight_sec = 0 ;
		em_init( pl_w ) ;
		m->on[i] = 1 ;
	} else memcpy( ( char * )pl_w + KEEP_FROM, m->keep[i], size ) ;
	pl_w->cpu_flag = 1 ;
	em_near_set( pl_w ) ;
	if( script ){
		em_play( pl_w ) ;
		w->pad = pl_w->pad_sw.now ;
		w->act = pc_guest_act ;
		w->act_dir = pl_w->dir ;
		if( pl_w->cpu_sp_flag ){
			w->special = 1 ;
			w->special_no = ( Uint8 )pl_w->cpu_sp_no ;
			w->kick = pl_w->cpu_atck_pk ;
			w->heavy = pl_w->cpu_atck_level ;
		}
	}
	/* its guard: the game asks for it as a hit lands (guard_ck), which a pad must hold back for before. Its chance is
	   taken once for each attack */
	ew = em_atck_near( pl_w ) ;
	if( !ew ){
		m->atck_w = 0 ;
		m->guard = 0 ;
	} else {
		if( ew != m->atck_w || ( ew->atck_no & ATCK_NO_MASK ) != m->atck_no ){
			m->atck_w = ew ;
			m->atck_no = ew->atck_no & ATCK_NO_MASK ;
			m->guard = em_guard_ck( pl_w ) ;
		}
		if( m->guard ) w->guard = ( em_atck_kind( pl_w ) & 4 ) ? 2 : 1 ;
	}
	memcpy( m->keep[i], ( char * )pl_w + KEEP_FROM, size ) ;
	pc_guest_thinking = 0 ;
	cpu_level_work.level = level ;
	memcpy( pl_work, m->pl, sizeof( m->pl ) ) ;
	memcpy( &vs_sys_work, m->vs, sizeof( m->vs ) ) ;
}

/* ---- the calls between the game's modules that go through here (ld -r --wrap, CMakeLists) ---- */

/* the tables of the commands the players look for, as its module hands them over: the computer names a command by
   its number, and its table is how a pad makes it */
#define WRAP_COM( name, kind ) \
	Uint8 __real_##name( PLAYER_WORK *pl_w, Uint16 *com, COM_WORK *cw ) ; \
	Uint8 __wrap_##name( PLAYER_WORK *pl_w, Uint16 *com, COM_WORK *cw ) \
	{ \
		pc_guest_com( kind, com, pl_w->pl_type ) ; \
		return __real_##name( pl_w, com, cw ) ; \
	}
WRAP_COM( com_nml_ck, GC_MOTION )
WRAP_COM( com_tame_ck, GC_CHARGE )
WRAP_COM( com_renda_ck, GC_MASH )
WRAP_COM( com_rot_ck, GC_TURN )
WRAP_COM( com_seq_ck, GC_SEQ )
WRAP_COM( com_hold_ck, GC_HOLD )

/* a move the computer starts by itself: only noted, the pad starts it */
int __real_pl_act_set( PLAYER_WORK *pl_w, Uint8 act ) ;
int __wrap_pl_act_set( PLAYER_WORK *pl_w, Uint8 act )
{
	if( pc_guest_thinking ){
		pc_guest_act = act ;
		pl_w->act_st = act ;	/* its script looks for it at once, in the copy */
		return 1 ;
	}
	return __real_pl_act_set( pl_w, act ) ;
}

/* its chances come from the host: the game's random numbers are the same on both consoles */
Uint32 __real_Rnd( void ) ;
Uint32 __wrap_Rnd( void )
{
	return pc_guest_thinking ? pc_guest_random() : __real_Rnd() ;
}

void __real_SelectMainMove_yu( void ) ;
void __wrap_SelectMainMove_yu( void )
{
	__real_SelectMainMove_yu() ;
	pc_guest_select( Sys->routine_0 ) ;
}
