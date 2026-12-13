/*
 * net_build.c  The build's stamp for the rooms (net_room.c): this file is compiled again at every build (CMake
 * sees to it), so two consoles pair only when they run the very same build (an older one hashes the game's state
 * its own way: every frame a "desync").
 */

#ifdef MVC2_PC_GUEST
#include "pc_guest_stamp.h"     /* the console's build's own (VITA/pc-guest/build.sh): the guest is of that build */
const char net_build_stamp[] = PC_GUEST_STAMP;
#else
const char net_build_stamp[] = __DATE__ " " __TIME__;
#endif
