/* The port's: the MOD TOOL's (paxtez) Expanded Palettes [16 Colors], written again in C (ports/MODS.md). With MODS
   ON and the mod's fighters' data in the mods' folder (every PLxx_DAT.BIN, their palettes 16 colours long:
   dc_mods.c), PAL16 is 1: a fighter's sixteen colours (0x800 words of palettes, the effects' after them) picked at
   the select by LP / LK / HP / HK and A1, A2 or both held (+4, +8, +12), and the colour tables of the fighters whose
   own code picks palettes by colour laid out as the mod's data has them. 0 the disc's six. */
#ifndef PAL16_H
#define PAL16_H

#ifdef HOST_PORT
#include "mods_hooks.h"
#define PAL16		pal16()
#else
#define PAL16		0
#endif
/* the words of the fighter's own colours before its flashes and effects' palettes */
#define PAL_WORDS	( PAL16 ? 0x800 : 0x300 )

#endif
