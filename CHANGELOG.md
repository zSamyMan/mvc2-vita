# Changelog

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
