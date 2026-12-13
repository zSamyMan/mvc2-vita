/* pause_look.h  A look at the fight's picture while it is paused (pause_look.c) */
#ifndef PAUSE_LOOK_H
#define PAUSE_LOOK_H

#include "rd.h"

void vita_pause_sprite(int slot, const RD_STATE* s, const RD_VTX* v);  /* nl_sprite.c: a sprite as it is drawn */
void vita_pause_frame(int shown);       /* naomi_board.c: the game's frame made; shown 0, one run again by a rollback */

#endif
