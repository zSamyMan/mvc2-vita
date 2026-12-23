# Mods on the PS Vita port (plan)

Status: phases 0, 1, 1b and 2 done (2026-12-17). Next: phase 3 (WIDE check of the modded stages).

## Decisions (the user's, 2026-12-16)

- **Where**: `ux0:/data/mvc_2/mods`. With MODS = ON its files take the place of the disc's.
- **When**: at the game's start only. Changing MODS (OFF -> ON or ON -> OFF) on VITA CONFIG. shows a notice that it
  takes effect when the game is started again; nothing changes while it runs.
- **Online / AdHoc**: both consoles must have the same mods. On a mismatch the room refuses the match and says why.
- **Trophies**: visual mods keep them. A mod that changes fight data turns off only the trophies whose trigger it
  changes (see "Trophies" below).

## What a Dreamcast MvC2 mod is

The sample pack (`~/Downloads/MVC2_MODDED`, a whole modded disc, 763 files, "MARVEL VS CAPCOM 2 [MODS]" in its
IP.BIN) differs from the USA disc in 388 files plus 3 new ones:

| Files | What changed | For the port |
|---|---|---|
| `1ST_READ.BIN` | The program patched in 22 places plus 1911 bytes of new SH4 code at its end (see "The program's patches") | **Never loaded.** The port is the game's source compiled for the Vita; `dc_board.c` reads the disc's `1ST_READ.BIN` into RAM as the data image that code expects. Its features are rewritten in C where wanted |
| `IP.BIN` | The disc's header (title, maker) | Not read by the port |
| `S_PLxxA..F.BIN` (360) | Character program modules. 359 only have their calls into the main program moved (by +596 to +2048 bytes: linked against some other build of the program, not this pack's `1ST_READ.BIN` nor the USA one); `S_PL38*` (Abyss) has real changes | **Never loaded** (code; the port has them compiled in) |
| `STGxxPOL.BIN` / `STGxxTEX.BIN` | 15 of the 17 stages replaced (08 and 0B kept). Most are one flat model (POL 768 to 4192 bytes) with a new texture set; 01, 06 and 07 are new 3D models | Yes |
| `SELSTG.BIN` | The Versus stage select's pictures (485,152 bytes against 432,634) | Yes (fits: see below) |
| `PL16_DAT.BIN` | One byte in part 3 (positions), a visual fix | Yes |
| `S24RM04.BIN` | One byte of the font (a pixel) | Yes for the game; the port's own menus keep the disc's |
| `PALTEX.BIN` (new) | In the game's file table, read only by the patched program | No effect: ignored |
| `DP*` folders, `.PVR`, `.DPS`, `.INI` | The network lobby's files, unchanged | Nothing to do |

## Phase 0: feasibility (done in the emulator, harness `caca/run-*`, build-a)

The pack's data files were put in place of the disc's (the program and the S_PL modules left as the disc's):

- **Stages load and draw with the original program.** The attract fight and the Versus fights showed the modded
  stages in ORIGINAL and in WIDE; 60 fps held. Pictures of each stage in WIDE (cenarios.sh): see "Stage pictures".
- **The stages' objects** (`stage_obj_set`, src/stage.c): each original stage adds animated objects that take
  models by fixed index from the stage's POL (`obj_stg->obj[1]` ... `obj[45]`). The modded POLs have 1 model each
  (vanilla: 15 to 91). The pack's program empties `stage_obj_no[]` for every stage but 08 (its table at
  0x8C165C64 all pointed to stage 11's `{ -1 }`); the port compiles the table in, so its objects would read past
  the file's models (garbage pointers). **The mod layer must do the same**: a stage's objects are left out when
  its POL has fewer models than the objects use (a per-stage table of the highest index, made from src/set*.c:
  0:14 1:15 2:45 3:30 4:36 5:18 6:22 7:1 8:78, 9-16 as their originals), logged. A mod that keeps the original
  models keeps its objects.
- **SELSTG.BIN** is read at 0x0CCF8000 and unpacked (LZ) to 0x0CC60000. The modded one unpacks to the same
  0x92000 bytes and ends at 0x0CD6E720, just short of `DM00_TEX_ADRS` 0x0CD6F000: the modder filled the room
  exactly. Its packed data lacks the last 2 bytes of the end mark; the Dreamcast's sector reads give zeros there,
  and so does the port's `read_sectors` (it clears the rest of the last 2048-byte sector), so it unpacks right.
  **Limit: 487,424 bytes.**
- **Room for the stages**: TEX is read to `TEX_ADRS` 0x0CC00000 (largest original 1,671,168; the room before
  `EFKY_TEX2_ADRS` 0x0CDA0000 is 1,703,936); POL to `STG_OBJ_ADRS` 0x0CEA0000 (room 196,608 before
  `EFKY_OBJ_ADRS`). All the pack's files fit.
- **The disc check** (`dc_disc_check`, dc_gd.c's `disc_files[]`) compares a few files' sizes, `STG00POL.BIN`
  among them: a modded copy put into the disc folder makes the port say the disc is missing. The mods must stay in
  `mods/` and the check must look at the disc only (it does, as long as the layer is not in `dc_disc_path`).
  Stage 00 could therefore not be tested in phase 0; it is tested with the layer (phase 3).
- **What a PLxx_DAT holds** (tex_load.c, the DC's layout): parts 0-4 cells, sprites, palettes, throw and effect
  positions (looks); parts 5-13 animation scripts, frame and hit boxes, attacks' damage, the computer's play (the
  fight itself). A mod can change either: the layer tells them apart by comparing the parts with the disc's.

## The program's patches (1ST_READ.BIN), and what the port does about each

Read with a small SH4 disassembler against the USA program and symbols_dc.txt:

| Patch | What it does | In the port |
|---|---|---|
| "UNLOCKS": `System_Init` calls new code that sets `Sys->char_open0/1` and `char_open_all0/1` to every bit (0xF8FFFFFF / 0x07FFFFFF) and `arcade_clear`; `sel_mask_set` and `sel_pl_mask_set` drop the cards' masks | Every character, every second colour, every stage | **Already there**: SECRET FACTOR UNLOCKED (`host_unlock` in select.c: the same masks, `stage_ex_cnt` 7, `ARCADE_CLEAR`). Redundant |
| "REMATCH": `vs_move_win` / `vs_move_bonus` jump to new code after a Versus fight: a "REMATCH?" screen (red and blue halves, `STrPrint`), each side picks KEEP TEAM (cross) or CHANGE TEAM (circle), with the buttons' glyphs. With both keeping, the select is skipped (`sel_init`, `sel_pl_pick_char/type`, `sel_def_char_set`, `sel_door_set`, `sel_stage_move` and the cursor tables `ef05_grid_tbl` all check a flag in a spare byte of `pl_work`): same characters, assists and colours | Rematch without the character select | **Done (phase 1)**: `rematch_ask` in src/vs_sys.c (the question, 10 s, then CHANGE TEAM), the select's picks in src/select.c (`rematch_keep`); per side: a side that keeps gets its team (characters, colours, assists, handicap), the other picks; both keeping, the speed too, the stage still the players' to choose. REMATCH is ON unless env.txt says OFF. State in `HOST_REMATCH` (dc_mods.c), a rollback region (vita/net_state.c) |
| Random stage for a rematch: new code in the library's date string area: `nlRand() & 63` into a table of stages, never one of the last 8 | The stage changes each rematch | **Not taken (the user's, 2026-12-17)**: both keeping, the stage select opens as after any match (`sel_stage_move` only gives back the handicaps) |
| `win_cnt_set`: the stores that reset the loser's count (and both on a draw) are nopped; `naomi_level_disp`: the "0 WINS" case shown too | Each side's wins add up over the session and are always on screen | **Done**: `win_cnt_set` and `naomi_level_disp` (src/vs_sys.c) under `mods_on()` |
| `sys_set_init`: the speed setting's default 1 instead of 0, and the sound setting taken from another field | Defaults of the options | Redundant: OPTION's settings are kept on the save |
| "PRESS START BUTTON" -> "REMATCH MOD ENABLED"; the ranking's default names and scores (ONI, KAD... -> CFM, EPY...) | Texts | Replaced by the user's choice: the title keeps PRESS START BUTTON and shows **MODS ENABLED** on its lower left, only with MODS = ON and files taken from the folder (`mods_shown()`, src/sys_mode.c `attract_coin_move`); the names are not taken |
| `stage_obj_no[]` emptied for the replaced stages | See phase 0 | **Required** of the mod layer (automatic, by the models' count) |
| `gdFsOpenRangeG`, `gdFsDaPlaySctG`, Shinobi's version | Constants of the rebuilt disc image | Nothing (the port's disc is its own) |

## Where it goes in the port

Every read of a game file goes through `ports/port/dc/dc_gd.c`: `open_file()`, `dc_gd_read_file()`,
`read_head()` (music heads), `cache_read()` / `late_read()` (the memory cache and the late reads), all building
their path with `dc_disc_path()`; `listed_size()` gives sizes from `_index.bin`. `dc_disc_path()` also serves the
unpacking, the folder migration and the disc check: it stays as it is. Mods are a layer in `dc_gd.c` for the
game's reads only.

## Design

1. **The mods' list, once, at the start** (`dc_mods.c`, new). With `MODS=ON` read at start (env.txt), before
   `dc_gd_open()` starts the cache: one listing of `ux0:/data/mvc_2/mods` (`sceIoDopen`/`Dread`, subfolders one
   level down), on the start thread behind the boot screen, never on the game's thread. A table: the disc's name
   (upper case) -> the mod's path and size (from the listing: no `stat` per open).
   - Layouts: loose files (`mods/STG02POL.BIN`) or as on the disc (`mods/DPTEX/WALLPAPER.PVR`). First found wins;
     a second copy is logged.
   - Only names the disc has (`_index.bin`). Refused and logged: `1ST_READ.BIN`, `IP.BIN`, `S_PL*.BIN` (programs),
     names the game never reads (`PALTEX.BIN`), and files larger than their room (`SELSTG.BIN` 487,424; `STG*TEX`
     1,703,936; `STG*POL` 196,608; the other fixed-address loads from load.h added as found). Refused = the
     disc's file is used.
   - Each accepted file gets a kind: **look** (stages, SELSTG, fonts, textures, models, sounds, music, PL_DAT parts
     0-4) or **fight** (PL_DAT parts 5-13 differing from the disc's, compared once at the start and kept in a small
     cache file `mods/_mods.bin` keyed by name, size and mtime so the comparison is not redone each start).
2. **One resolver for reads**: `read_path(name, &size)` in `dc_gd.c`: the mod's path and size when the list has
   it, else `dc_disc_path()` and the index's size. `open_file`, `dc_gd_read_file`, `read_head`, `cache_read`,
   `late_read` and `listed_size` use it. The cache's budget takes the mods' sizes.
3. **The port's menus keep the disc's files**: `dc_gd_cached()` / `disc_file()` callers in config_menu.c (the disc
   letters cut from fixed places of `DM0CTEX.BIN`, the menus' font, the marble) read the original (a flag on the
   resolver), so a mod can never break the port's screens.
4. **Stage objects**: in `stage_obj_set` (src/stage.c, `#ifdef HOST_PORT`, through a weak port hook, no new
   statics) the stage's objects are left out when `obj_stg->cnt` is below what they use (the table above).
5. **MODS ON/OFF**: read once at start. The VITA CONFIG. page shows, when the value is changed, a notice: "Mods
   take effect the next time the game is started" (and the same on the boot GAME SETUP if it has the line).
6. **Network**: the room handshake carries the mods' fingerprint (sorted names, sizes, a CRC32 of each, made at the
   start with the list) and NET_VERSION goes up. Different fingerprints: the room refuses the match with a
   message ("the other player's mods differ: N files") on both sides. MODS OFF on both = the same empty
   fingerprint.
7. **Trophies**: the trophies' triggers are in the port's code, which no mod changes. A **look** mod changes no
   trigger: all trophies stay. A **fight** mod (a character's attacks, boxes, damage or the computer's play) changes
   what the outcome trophies count; in a fight where a character with fight mods is on either side, these are not
   awarded: FIRST_WIN, AIR_RAVE, POINT_ONLY, ASSIST_LAUNCH, DOUBLE_SHINKU, COMBO_50, COMPLETE, ACTIVE_RESERVE,
   HYPER_FINISH, ROSTER. The ones a fight's data cannot change stay: SNAPBACK, CONTINUE, SHUMA, DUO_HYPER, ASSIST,
   DAN_ENTRANCE, TEAM_HYPER, SECRET_FACTOR. Done in host_trophy.c by a flag the layer sets per fight
   (`host_trophy_fight_modded`); logged once.
8. **Logs**: `mods: N files (stages S, select, ...), M refused (1ST_READ.BIN: the port runs its own program; ...)`
   and the fingerprint, in mvc2.log.

## Rules that apply

- 60 FPS, no stutter: no `stat`/open on the game's thread for mods; listing and comparisons at start; reads on the
  cache's thread or as today's late reads; `vita_file.c` (whole reads), never buffered stdio.
- Saves never lost: nothing outside `mods/` is touched; the only file written there is `_mods.bin`.
- WIDE: modded stages are drawn as the game draws them; the WIDE edge fixes that are per original stage (their
  models) are skipped for a stage whose POL is modded. Holes are filled rigidly or left as borders, never by
  stretching or warping the scene.
- Texture swap investigation (STG0A/STG05): the EFKY guard stays on; a modded stage that trips it is logged.
- Game glue keeps weak references and no statics; the work is in `dc/`, `naomi/host_trophy.c`, `vita/`.

## Phases

0. Feasibility: **done** (this file).
1. **Done (2026-12-16)**: `dc_mods.c` (list, refusals, log) and the resolver in `dc_gd.c` (`game_path`, `lsize`;
   `dc_gd_cached` gives NULL for a modded name, so the menus read the disc's); stage objects by the models' count;
   the VITA CONFIG. notice (GI_CAPTION under EXIT while MODS differs from the start's). The pack's program features
   in C. REMATCH and the wins adding up are VITA CONFIG.'s own REMATCH setting (env REMATCH, `rematch_on()`, from the
   page's close; off in a network session until phase 2 compares it); MODS ENABLED on the title needs MODS = ON and
   files in the folder. Kinds (look / fight) and the fingerprint move to phase 2.
1b. **Done (2026-12-16)**: the stages added beside the disc's (`mods/stages/<folder>`, a stage tool's zip as it
   comes: STGXXPOL.BIN, STGXXTEX.BIN, thumb.png; the place from the files' number or the folder's first two letters,
   "01 CvS2 Concrete Rooftop Dusk"; the name from the rest). Listed once at the start; their files under names of
   their own (V01P01.BIN, V01T01.BIN) so that
   dc_gd.c's reads keep them apart from the disc's, never read at the start, read ahead when the versus opens the
   chosen one (late_read: 72 KB + 1.3 MB during the loading tunnel). VERSUS' stage select: L / R go through the
   cursor's place's stages, its picture (thumb.png, read and made the select's 128x128 RGB565 on dc_gd.c's cache
   thread before its own reads, giving way to the game's) and "L < NAME n/m > R" under the box (L and R are A1 and A2 in the menus, every scheme); the random stage
   and REMATCH's pick among them too. The choices are a rollback region ("stages"); the arcade, the training and the
   title's demo read the disc's stages. Loose STG files in mods/ still replace the disc's; a loose SELSTG.BIN is not
   needed any more (the pictures come with the stages). image.jpg (the tool's own preview) is not used.
   **Its song (2026-12-21)**: a `bgm.adx` in the stage's folder (a 4-bit ADX, version 3 header, its loop at
   0x18/0x1C/0x24; under 8 MB so dc_adx.c's reader takes it whole) plays in place of the place's song (ADX_S0x0.BIN,
   never ADX_SELC) when the fight is on that stage: listed as V01M02.BIN (dc_mods.c), ADXT_StartFname asks
   dc_mods_stage_song for the name. Left out of the mods' count and fingerprint (the fight is the same without it).
   Made with VITA/vita-tools/adx/make_bgm.sh (loop points from loop_find.py / loop_refine.py, the level the disc's
   stage songs' -17 dB mean). On the console: Concrete Rooftop Dusk/Dawn = Stimulation, Training Stage = Real Eyes,
   London = This Is True Love Makin', Osaka Castle Roof = True Spirit (CvS2).
   2026-12-23: 32 more songs on 36 stages (list in VITA/vita-tools/adx/stages-2026-12-23.txt, the user's choices; Ken SFA2 =
   Eliza Birthday Bash, The Road SFA3 = Ryus Stage). build.py: the same ADX with a 46 ms crossfade baked in before the
   loop's end (YouTube rips do not repeat sample for sample), the rate lowered past 8 MB; loop_find2.py / pick.py
   prefer the longest loop that matches as well.
2. **Done (2026-12-17)**: `dc_mods_digest` (dc_mods.c, on dc_gd.c's cache thread once its reads are done, giving way
   to the game's: 34 files, 22 MB, in 0.3 s in the emulator; the rooms' thread makes it itself if asked first): a
   CRC32 of the names, sizes and contents, the stages added's names and places. The rooms' HELLO carries it, the
   number of files and REMATCH (NET_VERSION 12); a difference is refused with "MODS: N files there, M here", "MODS:
   the files differ" or "REMATCH: ON there, OFF here". REMATCH is on in network sessions too (tested guest against
   guest: both kept, the same stage added on both, no desync). A PLxx_DAT whose parts 5 to 13 differ from the
   disc's (read: the header and those parts, ~40 KB) makes its fighter's fights give none of the outcome trophies
   (host_trophy.c, `host_trophy_fighters` from trophy_glue.c's trophy_frame); its looks (parts 0 to 4) keep them.
   The arcade (and the score attack) gives a place's disc stage or one added, at random by the host's own chance
   (sel_decide.c's stage_decide; never the boss's 08). The PC guest's env is pc-guest/convidado.env
   (`./convidado.sh env KEY=VALUE`; MODS=ON copies GUEST_MODS_FROM; MVC2_GUEST_REMATCH KEEP / CHANGE / WAIT / RANDOM).
   **Since (the user's, 2026-12-17)**: no name the user gives counts. A stage added's slot is an empty text file
   named by it in its folder (`03.txt` or `STG03.txt`; only its name is read), else its files' number (STG03POL.BIN);
   the folder's name is free (only the name shown; a leading "03 " left out of it). A place's stages are numbered by
   their contents (their POL's CRC32, read on the cache thread as it lists: a few KB to 150 KB each), and the
   fingerprint has the loose files' disc names, sizes and contents and the stages' places and contents, never the
   folders' names (checked: two folders renamed, the same order and fingerprint). The files' names inside are
   V<place>P<stage listed>.BIN. Lighting, fog, background colour, objects and music are the slot's (src/stage.c's
   stage_set by `stage_no`): a stage added gets those of the place it is put in.
   **Texture mods (2026-12-17)**: a stage folder with only STGXXTEX.BIN (the stage tools' "Texture Mod") takes its
   slot's disc POL (its objects run as the disc's) and is refused unless its TEX is the size of the slot's disc TEX
   (the tools allow each only beside its own stages). Its place's order key is its TEX's CRC32 (the disc's POL is the
   same for all of them), read once on the cache thread and kept as its fingerprint sum. Slots by the disc's TEX sizes
   and the page's "Allowed Stages": 01/0A Desert, 03/0C Carnival, 05/0E Cave, 06 Clock Tower clear, 0F Clock Tower
   snowy, 0B Training Room. A stage added's TEX may run to EFKY_TEX_ADRS (0x0cda4000, `EXTRA_TEX_ROOM`): in a fight the
   stage's textures are read last, and only the attract demo (disc stages only) puts the effects at 0x0cda0000; the
   disc's own names keep the old room. MvC1 Onslaughts World (TEX to 0x0cda4000 exactly, 83 models: the Training
   Room's count, its objects run) goes only at 0B: v5.0 installed there (fought in the emulator, 60 fps, no EFKY
   guard note); v5.1 (made for the mod program's emptied objects) left out.
   **Objects only with the disc's model count (2026-12-17)**: MK2 The Tower (83 models, made for the Training Room)
   put beside STG0D (39) crashed the console and the PC guest (obj_uv_next reading past the models: the old guard only
   left the objects out with fewer models). src/stage.c now runs a place's objects only when the POL has exactly the
   disc's count, and logs "made for another place" when it has more. Tested at slot 01: 60 fps, no crash.
3. WIDE check of every modded stage of the pack (pictures at both ends, stage 00 included), fixes where needed.
   **Done 2026-12-17** (below: "Phase 3").
4. Online REMATCH checked between two real consoles (guest against guest done in phase 2) (its state is already a rollback region; the fingerprint of phase 2
   makes both sides' `mods_on()` the same).

## Stage pictures (phase 0, WIDE)

cenarios.sh with the pack's stages in the disc folder (stage 00 left as the disc's: see the disc check):

- **Without the objects' guard**: stages 05 and 06 stopped as they loaded (their objects read models 1-22 of a
  one-model POL); 03 stopped later in the fight.
- **With the guard** (src/stage.c `stage_obj_set`, `#ifdef HOST_PORT`: no objects when the POL has fewer models
  than the disc's `{ 15, 16, 49, 37, 37, 25, 23, 18, 91, 21, 16, 83, 37, 39, 25, 25, 26 }`; the disc's stages
  never meet it; in the build since 2026-12-16): 01-07, 09, 10, 12-16 load and play at 60 fps; 08 and 11 are the
  disc's.
- Both ends filled in WIDE: 01, 03, 04, 07, 09, 10, 12, 13, 14, 15, 16.
- **02 (Galactus over the Earth) leaves black at both ends in WIDE**: its picture is narrower than 16:9. Phase 3
  (filled rigidly or bordered, never stretched).
- 05 and 06: only the left end pictured (the test replay drifts once the objects are gone: some of them draw
  `nlRand`); to be pictured with the layer in phase 3.
- **Converted stages drawn with no face culling** (2026-12-17, nl_obj.c `host_stage_nocull`, called by
  src/stage.c's guard): CvS2 Concrete Rooftop (Dusk and Dawn, one model) has its right side's groups mirrored from the
  left's with the same culling bits (groups 0-2 / 3-5, 19 / 20: same sphere, opposite winding), so the right's
  buildings and part of the horizon were culled; the mods' own video shows both sides. Only the POLs the guard finds
  converted (fewer models than the disc's); the disc's stages and the fighters cull as before. 60 fps kept.
- The replay drift matters only for recorded replays made on the disc's stages; two consoles with the same mods stay
  in step.

## Not in this plan

- Loading a modded `1ST_READ.BIN` or `S_PL*.BIN` in any form.
- Shipping any mod or disc file with the port.

## Other mods (Paxtez's MVC2 MODIFICATION TOOL)

The loader takes data files only. What the tool does by patching 1ST_READ.BIN (Expanded Palettes' 12 / 16 colours
and their buttons, the text and window modifications, Hold Start to Pause, Ruby Heart's ghost fix, Disable Blue
Screen, the ratio mod, the select layouts, the music shuffles) is code or the program's own data: refused with
1ST_READ, it needs to be written again in C, as REMATCH was. Expanded Palettes' files are loaded, but without the
selection code the game uses only its 6 colours.

## Phase 3: WIDE and seams (2026-12-17)

**Pictures.** `pc-guest/cenarios-mods.sh PASTA [NN:K ...]` pictures each stage added at both ends (both mid-jump)
in WIDE, by caca/build-a (`MVC2_STAGE`=place, `MVC2_EXTRA`=K, the K-th stage added there in its order; K=0 the disc's).
Both runs (run-1, run-2) have the Vita3K stages hard-linked into mods/stages. A second picture sometimes misses (the
other emulator's screen, or late): picture that stage again alone.

**Holes at the ends.** The converted stages' far picture (one quad facing the camera, e.g. Red Thirst's sky 512x256 at
1/w 0.000323) is made for 4:3: at a wall it ends at x -47 / 675 of the wide screen's -104..744 (the WIDE camera stops
w sooner, and a far layer moves less than the camera: the margin shows past the picture, the background colour).
rd_vgl.c `wide_mirror`: on a stage added only (dc_mods `host_stage_added_on`), each layer of the fight stage's models
facing the camera (corners within 1% of one depth, across half the screen) whose end lies in the wide margin is
continued past its end by its own edge mirrored about it, on the same depths: rigid with the layer, nothing stretched,
nearer things still cover it. Only the stage's models (RD_TRI stays bit 2, from `rd_stage_draw`): the HUD's gauges and
portraits are models too and were mirrored in a first try. MVC2_WIDE_MIRROR=0 turns it off; MVC2_MIRROR_LOG=1 logs
each list's stage layers every 120th frame (in the pictures' run-1: the line on its own line in env.txt, the file has
no newline at its end). Round 2 (2026-12-18): the copies are made at the frame's hand-over (`rd_vgl_present`) in the
frame's own lists, every list: Suzaku Castle's pictures are translucent (list 2, 1024x512, four layers ending at x
-67/-45/-54/-58 and 707/685/698) over a flat untextured opaque quad of the sky's blue (the "bars": that quad where a
layer ends). A layer's ends are its picture's, its texture's side columns of one colour (any colour, the art's own
borders) left out (`texpad_of`, `content_x`). In these replays Suzaku showed no bar with the mirror off either (the
frames pictured); the 53 pictured again: no new hole, no invalid access. Filled: Red Thirst, Frosty Beach (both ends), Frosty Beach No Boat, Mega Man 8, Training
Cube, Honda Bath House, Galactus V2, Greedia Red. Galactus and Spencer Estate are dark there in their own art.

**Seams when jumping.** Two causes looked at:
- The sprites' fit to whole game pixels (rd_vgl.c `sprite_fit`, against lines between a sprite's tiles) took every
  triangle with its corners at one depth, a stage's wall facing the camera too, beside a floor in perspective left
  where it was. The fight stage's triangles (RD_TRI stays bit 2) are no longer moved; the HUD's models still are.
  Compared on 7 stages (MVC2_SEAMS=2 the old way): no stage pixel changed in those frames, so not the main cause.
- The converted stages' flat layers lie at different depths and meet on the screen only with the camera at rest.
  Continuing each wide layer's lower edge downward by its mirror was tried: no picture of the 53 showed a gap filled,
  and Concrete Rooftop's pipe was drawn again on the floor behind it. Taken out. The user's seams still to be
  pictured where they show (which stages, which moment).

## REMATCH and the rooms, round 2 (2026-12-18)

- The question (src/vs_sys.c `rematch_ask`): REMATCH? and the seconds left centred; each side's answers in a column under
  its player's name (the port's names, 44 game dots in from a side: the left column from there on, the right one to
  there, its glyphs outside it, a space from the words), moved out with the names on WIDE (the line's y with MES_Y_SIDE: message.c
  shifts it as the gauges' row, `host_text_dx`; the glyphs by `host_wide_side_x`). KEEP TEAM (cross, L.KICK), CHANGE
  TEAM (circle, H.KICK), **QUIT** (triangle, H.PUNCH): either side's QUIT ends the session as START on the select does
  (`soft_reset`, then the mode menu's `host_net_session_over`).
- A session left by its players (QUIT, START on the select: not CONNECTION LOST) opens the rooms' menu again at once
  after the program starts over (`host_net_rooms_again`, home_menu.c), on the link the room had, at its CREATE / JOIN
  page (net_menu.c `last_wifi`).
- TIME LIMIT in the rooms' menu (ADHOC and ONLINE, beside the ONLINE boxes): the game's own values, GAME OPTION's
  30 / 60 / 99 / no limit (99 first); the host's travels in NET_SESSION.fight_time (NET_VERSION 13) and is the session's
  `Sys->round_time_no` when VERSUS is decided (home_menu_decide). The card's GAME OPTION is left as it was.
- Tested guest against guest (teste.sh): the question pictured on WIDE; 2P's QUIT ended the session and the rooms'
  menu opened again; the WAIT answers ran out to CHANGE TEAM. MVC2_GUEST_REMATCH takes QUIT too.

## The win screen before REMATCH (2026-12-18)

The Dreamcast's Versus goes straight back to the select after a match (s_play.c `play_end`: `game_reset`); the
arcade's event game's win screen (ranking.c with `play_mode` 96 and `event_flag`: the purple tunnel, 1P / 2P WIN and
the winner's team, the VERSUS model DM06 and its pictures still in memory) was never shown. With REMATCH on, a Versus
match between two players now: VS_EXIT notes the teams (vs_sys.c `rematch_note`, HOST_REMATCH.win_screen), play_end
keeps the ranking, the win screen plays (any button of either side ends it after half a second, its WIN page brought in
if not yet; no fade at its end), and `ranking_end` asks the question over its last frame (`vs_rematch_ask`), in boxes (1P / 2P centred in each, REMATCH? above the WIN page)
drawn as the pause's (`vs_rematch_disp`: the screen darkened, a white edge, the blue going lighter down, the green bar
under the answer chosen; one a side, moved out on WIDE); the players' names (the port's) over the boxes while it is
up. Answered: `game_reset`, the select. QUIT as before. REMATCH off: the disc's way. Tested guest against guest (two
sessions, no desync): the win screen, its skip, the question, the select after.

## Round 3: the win screen, REMATCH's boxes, the random stage's picture, WIDE (2026-12-18)

- **The win screen skipped**: any button (after its first half second) takes it to its end at once. The WIN page is
  put in its place (`rank_page.c`), the light's rounds are over (`rank_bg.c`), and the camera's path is run to its
  end in the same frame (`ranking.c`: only its sums, nothing drawn). This is HOST_REMATCH.win_skip.
- **REMATCH's boxes**: they open from their centres in 10 frames, as the pause's window does; the words come once
  they are open. Each answer sounds and blinks its green bar for 30 frames. The question stays up until both blinks
  are over, the second answer's included, then goes to the select (or QUIT to the rooms). A QUIT shows its bar too,
  and its words and boxes are dropped with the reset (`SysTransReset`), not left over the reset's frames.
  The state is HOST_REMATCH.open_timer and flash[2].
- **The random stage's picture**: the Versus select's random stage, when it falls on a stage added, now shows that
  stage's picture (`host_stage_pic_put`). The place's chosen one is kept for the next select.
- **WIDE: the stages added's ends** (`render/rd_vgl.c`, `wide_mirror`):
  - A picture's flat edge is any run of columns, each the same as the next on nine rows in ten of the piece's rows.
    That covers one colour and also a band of one colour a row, such as Honda Bath House's purple gradient. The end
    column is always trimmed, the texture's own edge too: a border's single column, or an edge column the filter
    blends with the far side's (Greedia's cliffs, dark), is no longer drawn twice as a line at the fold. The trim
    stops at the 4:3 screen's side, so a piece flat all over (Greedia's sky) is still continued from the margin.
  - The untextured layers facing us are continued as well, kept apart from the pictures at their depth. This covers
    Onslaught's horizon gradient, whose ends showed the dark background as a square.
  - A piece narrower than half the screen is continued only where it is cut short: opaque at an end in the margin,
    and seen in part on the 4:3 screen (Onslaught's ship).
  - Planes not facing us are folded over their picture's end, a line of the world's (`mirror_planes`). An example is
    Suzaku Castle's floor, whose far rows ended short of the corners. The line is fitted on the screen as
    x = a + b·(1/w); each corner's mirror is the projection of the world's point mirrored about it, so the fold is
    rigid.
  - Every fold sits one pixel in, so there is no crack.
  - The test pictures leave the players' sprites out (`host_shot_hide`, `src/disp.c`; MVC2_SHOT_PL=1 keeps them).
  - On the picture frame, the stage's triangles by the sides are logged (`rd_mirror_dump`).


## Round 4: WIDE without the mirror, the PC guest set by the room (2026-12-21)

- **WIDE: the stages added are widened as the disc's are.** The mirror of round 3 (`wide_mirror`) is off: a mirrored
  copy scrolls against the camera, so the stage seemed to move on its own (the lesson of the disc's stages, 2026-11-26).
  It stays in the code for a comparison (`MVC2_WIDE_MIRROR=1`).
  - The fix is the disc's way: the camera drawn with stops sooner at a wall (`scr_wide_dx`), and the stage's models
    are made wider in the world (`scr_wide_stage` -> `host_wide_stage` -> `widen` in `rd.c`, the T&L shader's
    uWide). Everything scrolls with the camera; nothing slides or stretches as it moves.
  - A stage added with its own models (`host_stage_own_model`, `dc_mods.c`) is widened whatever its place; a texture
    mod keeps its place's rule (`widened[]`).
  - Its widening is the disc's times `WIDE_STAGE_ADDED` (1.5, `rd_list.h`; `host_wide_stage` on 2): 18% in the
    middle depths. The same at every depth past the floor, so layers built at different depths stay lined up.
    Onslaught's city (6100 behind) was 18 px short of the left side at 12%.
  - `rd_mirror_dump` (the test pictures' frame) logs the stage's triangles by the sides whatever the mirror.
- **The PC guest takes the room's settings** (`net_room.c`'s `guest_adopt`, MVC2_PC_GUEST only): for a room it would
  join (pc_rooms.txt's names, or any) of the same build, ASPECT_RATIO and REMATCH at once (PRESET as before), and
  MODS by a restart. It writes `ux0:data/mvc_2/pc_room_env.txt` (put after convidado.env in env.txt by convidado.sh)
  and `pc_restart.txt` (convidado.sh and teste.sh start its game again). Different mods files with MODS on both
  sides are only logged. convidado.env changed by hand drops pc_room_env.txt.
- **teste.sh** accepts its own room ("PC (CPU)"), does the guest's restart for MODS, and puts env.txt, pc_rooms.txt
  and pc_room_env.txt back at the end.

## Round 5: the MOD TOOL's behaviour mods written again in C (2026-12-21)

The two packs in `Downloads/STAGE_MUSIC` (1ST_READs patched by the tool) read word by word against the disc's
(`symbols_dc.txt`, S_PL programs at 0x0CE30000). Both change three gdFs LBAs (45150 -> 150: a CD's), nothing for us.

- **Enhanced Training Mode** (always on): `training_disp` (vs_sys.c) calls `host_training_info(side)`
  (`ports/port/game/training_glue.c`): H the damage taken, T the combo's, D the stun count, "UK P" the other's
  jump attack counts, FS when flying. y from the port's damage line (+26). START+LK on side 1 sets the other's
  jump_atk_cnt to 0xFF, as the mod.
  2026-12-22 (the user's layout, from a picture): a panel, one line under another, orange names (font 56) and white
  values (29) right aligned: DAMAGE, TOTAL DAMAGE, STUN, UNFLY k/p (the other's jump kicks/punches), FLYING SCREEN
  (font 53) under them. Side 1's from x 3 steps, side 2's ending at 156 (steps of 4 dots); MES_Y_SIDE moves them with
  the gauges, so WIDE puts them at the 16:9 screen's sides and 4:3 inside its 640. DAMAGE/TOTAL DAMAGE below 0 fixed
  (the disc's too): a throw's hold damage and drains (vital_add_dmg/2, hold_damage) took the last hit's vital, before
  the training's refill, as the start; pl_dmg.c `dm_vital_was` (HOST_PORT) raises combo_damage and combo_vital to the
  vital before each damage when it rose (both only shown, never read by the fight). Test: build-a's
  decomp/src/pl_sw.c with damage_disp = 1 (the training's pause menus drop pc_pad presses), undone after.
- **Glitch fixes**, each its own line on VITA CONFIG.'s second page (GUILE HYPER, GAMBIT STRIKE, JUGGERNAUT FLASHING, descriptions the user's words; env
  `GLITCH_GUILE`, `GLITCH_GAMBIT`, `GLITCH_JUGGERNAUT`, ON unless OFF, an older `GLITCH_MODS` read for the three;
  always ON in a net session so both play the same; `glitch_mod(GLITCH_*)` in mods_hooks.h). The page's arrow row
  (PAGE 2 / PAGE 1, X or LEFT/RIGHT) under the lines; the first page's five keep its scale (heights() from them only).
  A piece's `type` is a Uint8: the rows' own pieces are 0x80 | row. R goes to page 2 and L to page 1 (the console's
  own shoulders, `vita_setup_shoulder`; the test scripts' `M ms 0200`/`0100`). Page 2 shows the card window's box
  (DM0C model 317, as OPTION's "Saving"/"Save complete", at depth 0: its points hold their own) right of the lines with
  the cursor's line's description in the Dreamcast's letters (S24RM04, GI_CAPTION with a width: arg >> 8, 8 dots).
  MODS changed: "Restart needed!" right of its values. Guile's unison keeps no `atck_level = 1` (s_pl02.c), Gambit's strike_wall reads the computer's
  switches for a human too (s_pl28.c), Juggernaut's power-up that a hit cancelled comes back (`pw_lost`, s_pl29.c,
  its flag in `LW->unk_03` per player, the mod's one global byte).
  2026-12-22: RUBY GHOST (MOD TOOL "Fix Ruby Heart's Ghost", MVC2_MODS_2026-12-22.zip; its only change besides the
  LBAs: the literal at 0x8c07a71c in ef_fantome_shot_init, 0x8c153c18 -> 0x8c153c3c). The ghost's shot time table
  shl13_00_fantome_shot_time has two entries; an Assist 2 snapback comes with atck_level 2 and read the speeds after it
  (0x5555 = 21845 frames, the ghost left on). shl13_00.c takes shl13_00_mille_shot_time (three 120s) under
  glitch_mod( GLITCH_RUBY ); env GLITCH_RUBY, the second page's fourth line (LINES 9). The box (and its text) shows only on
  the glitch lines: not on the arrow, DEFAULT SETTINGS or EXIT (the user's call).
- **B.Wolverine's face and select pictures**: data only, `ux0:data/mvc_2/always/` (`PLxx_FAC.BIN`, `SELTEX.BIN`),
  read whatever MODS is, out of the fingerprint (looks).
- **Expanded Palettes [16 Colors]** (`include/pal16.h`, only with MODS ON and all 59 `PLxx_DAT.BIN` of the mod in
  the mods folder, their part 2 after the last part and 0xA00 bytes longer: `pal16_find`, "mods: expanded palettes
  on"):
  - palettes 0x800 words before the effects' (`EF_COL_ADRS`, `pl_color_set`), Sakura +40, SonSon +24 (pl_char.c);
  - the select: A1/A2 alone pick no one; LP 0, LK 1, HP 2, HK 3, +4 A1, +8 A2, +12 both, held on the picking side;
    `used` a u16; colours 4/5 not locked;
  - the fighters' own colour tables as the mod's data has them: Zangief 24+3c / 72+3c, Morrigan 96+9c, 48+3c,
    240+c (pls03_00 0x32/0x30+3c, pls03_03 0x60+9c), Iceman +64, SonSon 22 / +40 +41, Rogue c+1, Cyclops' beam
    +160, BB Hood's win c+29, Jin +96 +101 +192 +240, Cammy's entrance line 0x90+c (the mod's code passes col_no as
    the line, line 2 here as the disc);
  - not in the mod's data: Morrigan's Silhouette Blade lines (126-131): the disc's table, colour % 6.
  - the fight parts' comparison (trophies) stops at a looks' part put after them, so the pack counts as looks only.
- The console's PL16_DAT.BIN (the disc's with one byte of part 3 changed) merged with the pack's palettes before it was
  replaced (its old copy in Downloads/PSVITA/mods-backup).
- **Hold Start to Pause** (the MOD TOOL's, `MVC2_MODS_2026-12-21 (1).zip`: a jump from pause_sw_ck at 0x8C036D78 to
  new code at 0x8C140780): always in a session between two consoles, never offline. `hold_start()` in pl_sw.c: START
  held alone (no button) more than 40 frames pauses, a tap doesn't; START pressed in one's own pause ends it at once.
  Its count per side in PAUSE_WORK's spare bytes (`hold_cnt`, 0x1C: the game's memory, so rollbacks keep it).
- Left out: the 12-18 pack's Custom Ratio.
