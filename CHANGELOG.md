# Changelog

## 1.0.2

### New
- **Online play over the internet**: VS MODE > ONLINE opens a lobby where you can create or join a room.
  - **Netcode:** ROLLBACK (based on GekkoNet) or DELAY, each with an AUTO setting, which is the default.
  - **Room options:** NETCODE, DELAY and SHOW STATS are next to the room list. OPTIONS opens OPTION MODE without
    leaving the lobby.
  - **Desync check:** if a session goes wrong, it is saved to a file so it can be investigated.
  - **Security:** online sessions are encrypted and both consoles are authenticated. Replayed or spoofed packets are
    rejected.
- **Mods**, read from `ux0:data/mvc_2/mods` with MODS = ON (VITA CONFIG.). The README explains how to install them.
  - **Replacement files:** stages, textures, the stage select's pictures, sounds and music.
  - **Added stages:** they sit beside the disc's own, under `mods/stages/`. Press L / R on the VERSUS stage select
    to switch between them; each has its own picture and, optionally, its own song (`bgm.adx`).
  - **Expanded Palettes [16 Colors]:** pick colours with LP/LK/HP/HK, plus A1 and/or A2.
  - **B.Wolverine's face and select pictures:** read from `ux0:data/mvc_2/always/`, whether MODS is on or off.
  - **Online:** a match only starts when both consoles have the same mods.
  - **Trophies:** mods that change a fighter's moves turn off only the trophies they could affect.
- **REMATCH** (on by default): after a Versus fight, each side picks KEEP TEAM or CHANGE TEAM, and win counts add up
  over the session.
- **Glitch toggles** on VITA CONFIG.'s second page, each with a description box:
  - GUILE HYPER: restores the arcade's Guile glitch.
  - GAMBIT STRIKE: fixes the Cajun Strike off the wall.
  - JUGGERNAUT FLASHING: fixes the power-up flash going off too early.
  - RUBY GHOST: fixes the ghost that stays after an Assist 2 snapback.
- **Hold START to pause**, always on in online and AdHoc matches, so a tap can't pause the game for both players.
- **Enhanced Training Mode**: the attack data shows DAMAGE, TOTAL DAMAGE, STUN, FLYING SCREEN and UNFLY. It fits
  the screen in 4:3 and uses the extra room in WIDE.
- **The port's settings are part of the game's menus**:
  - **VITA CONFIG.:** in OPTION MODE, with two pages (L / R switch between them).
  - **Display settings:** in OPTION MODE > DISPLAY.
  - **Controls:** custom button mapping, also from the pause menu, which now shows PlayStation glyphs.
- **FILL 4:3** aspect ratio: the game's picture is widened until it meets the artwork borders.
  - The order is now ORIGINAL, FILL 4:3, STRETCHED, WIDE.
  - The artwork is no longer stretched, and there is a third artwork.
- **CRT display filters**, taken from naoh-ac's implementation (credits to KiddRwxSsj), with a preview in DISPLAY
  FILTERS.
- **Swap characters with L / R** (PS Vita only): when both assists are mapped to L and R, in any control scheme,
  holding L or R swaps the character.
- **VS MODE menu redesigned** in the style of OPTION MODE. It is titled VS MODE, ONLINE MODE or ADHOC MODE, and its
  errors appear in the game's own message box.
- **Tools for your computer**, on the Releases page:
  - **Disc unpacker** (`mvc2_extract`).
  - **Song converter** (`mvc2_bgm`): turns a WAV, MP3, FLAC or OGG into a looping `bgm.adx` for an added stage. It
    finds the loop by itself.

### Improved
- **Input lag**: buttons are read as late as possible before each frame, and double buffering is the default.
- **Performance**:
  - Faster CPU model drawing (NEON vertex colours, triangle list prefetch) and cheaper transparency effects.
  - The sound driver runs on its own core.
  - Saves are written on a background thread, and music and assets load earlier. Large SD cards no longer cause
    I/O stalls.
- **Text**: sharper fonts and text rendering in the port's menus, also on a TV through the PS TV.
- **Widescreen**: fixes for Blodia Punch / Blodia Vulcan, Jin's intro, Ruby Heart's ship hyper, Abyss's Erosion
  Cannon, alternate and added stages, and centred READY / FIGHT.
- **Multiplayer HUD**: a larger font.

### Fixed
- The game ran too fast during online matches.
- Sprites were corrupted after resuming from the pause menu.
- A race condition in the file reading thread could load the wrong textures for a stage.
- The right-side hyper gauge was drawn wrong.
- Nicknames were drawn wrong in online play.
- Changing settings in the game's menus could overwrite `env.txt`.
- Selecting VS MODE now plays the confirm sound.
- The "Restart needed!" note no longer touches the MODS toggle.
- REMATCH's selected option now stays in place instead of jumping to the top.

### Compatibility
- Saves and settings from 1.01 are kept: they are in `ux0:data/mvc_2/`, which installing the VPK doesn't touch.
- Online and AdHoc matches need both consoles on 1.0.2, with the same mods.

## 1.01

### New
- **Trophies**: full trophy set (19 trophies), with strict triggers checked against the game's own state (e.g. the
  snapback trophy needs the snapback to connect and actually swap the opponent's character). Trophies are disabled
  in multiplayer sessions.
- **Local AdHoc multiplayer (experimental)**: on a PS Vita, VERSUS opens a rooms menu to create or join a room with a
  nearby console.
  - Both consoles need the same PRESET and ASPECT_RATIO; the versus uses the host's memory card and unlocks.
  - Lockstep netcode with a desync check; the game restarts straight into character select on both consoles.
  - START at character select ends the session; both consoles return to the main menu.
  - The PS TV keeps the regular VERSUS (two controllers on one console).
- **PS TV support**: DualShock control scheme (`PSTV`) plus `PS2`, PERFORMANCE preset by default, right stick always
  on.

### Improved
- **Touch controls**: direct taps instead of gestures. Tap an item to move the cursor there, tap it again to select.
  Works in the main menu, OPTION, SECRET FACTOR (menu and shop), pause, QUIT GAME and the Training menus.
- **Settings menu**: game sounds, cursor blink and fades matching the game's own menus; centred title.
- **Loading**: asset reading moved to a background thread on the third core, from memory once cached. This removes
  the stutters and freezes on first boot, notably on larger SD cards and with the settings menu turned off.
- `DEBUG_OPTIONS` is now off by default.

### Fixed
- Changes made in the settings menu now apply immediately instead of after a restart.
- Selecting an option no longer makes the cursor run through the list.
