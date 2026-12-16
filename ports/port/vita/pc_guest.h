/* pc_guest.h  The PC guest (MVC2_PC_GUEST, ports/PCGUEST.md): this port's own build for an emulator on the PC, which
   joins the rooms a console on the same network makes and plays its side by the game's own computer, through the pad */
#ifndef PC_GUEST_H
#define PC_GUEST_H

#include <stdint.h>

/* the game's recognisers of commands, by how their table is read (pl_com.c) */
enum { GC_NONE, GC_MOTION, GC_CHARGE, GC_MASH, GC_TURN, GC_SEQ, GC_HOLD };

/* what the computer wants this frame (pc_guest_ai.c), the stick as the pad gives it */
typedef struct {
    int fight;              /* its side has a point player in a fight */
    int pl_type, pl_dir, air;
    uint16_t pad;           /* its stick and buttons */
    int act;                /* a move it started by itself (N_DASH...), -1 none */
    int act_dir;            /* an air dash's stick, >> 10 */
    int special, special_no, kick, heavy;
    int guard;              /* an attack is near and it chose to guard it: 1 standing, 2 crouching */
} GUEST_WISH;

/* pc_guest_ai.c, inside the game's program: no data of its own, as that would move the game's */
unsigned pc_guest_size(void);                               /* the bytes guest_think's memory takes */
void pc_guest_think(void* mem, GUEST_WISH* w, int side, int script);    /* the game's state comes back as it was */

/* pc_guest.c, the host's */
extern int pc_guest_thinking;
extern int pc_guest_act;
void pc_guest_com(int kind, const uint16_t* com, int pl_type);
void pc_guest_select(int step);
unsigned pc_guest_random(void);

/* net_gekko.c's: a recorded session run again */
int pc_guest_replaying(void);
int pc_guest_replay_pads(unsigned f, uint32_t* pads);
void pc_guest_replay_sum(unsigned f, uint32_t sum);
void pc_guest_replay_over(void);

/* net_online.c's and its own: pc_rooms.txt, the room names (a host's name) joined from any network, one a line; 0
   when there is no list (only a console on the PC's own network is then joined) */
int pc_guest_room_names(void);
int pc_guest_room_named(const char* name);

/* net_room.c's and net_gekko.c's: pc_net.txt, a test's netcode and made-up distance */
int pc_guest_net_rollback(void);
int pc_guest_net_rtt(void);
int pc_guest_net_ops(void);
void pc_guest_held(void);
uint64_t pc_guest_net_lag_us(void);

/* main_sdl.c's: each frame, before the session's step, and before the game's frame */

void pc_guest_rooms(void);
void pc_guest_pad(uint32_t* player1, uint32_t* player2);
#endif
