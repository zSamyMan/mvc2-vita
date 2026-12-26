# Marvel vs. Capcom 2 for the PS Vita

**AI Disclosure**:
AI-assisted development, i'm a C developer and i'm familiar with programming for embedded systems, with that said, i still have limited knowledge about the Vita hardware and i absolutely suck at 3D rendering, so AI was used to bridge that gap on my skillset. NO GEN AI was used in any of the artwork/assets, some of them are ripped straight from other releases of the game/the game itself and others are human-made by myself to fit the overall aesthetic

A native PS Vita port of *Marvel vs. Capcom 2: New Age of Heroes* (Dreamcast/NAOMI version). It is not
an emulator: the game's code is natively compiled for the Vita's ARM CPU, and the port supplies what the
Dreamcast and Sega's libraries did, with vitaGL drawing on the Vita's GPU.

**No game data is included.** The game's program, graphics and sound come from your own copy of the USA
Dreamcast disc, read at start-up.

## Disclaimer

The game code is under `src/` and `include/` contains the decompilation of the NAOMI arcade and Dreamcast releases by
Giblet (`mvc2-naomi-dc`), which rebuilds both programs byte for byte. This
repository keeps only what the Vita port needs from it, and does not aim to contribute back to the original project: the
decompilation's own toolchain, tests and documentation live in there.

## Features

- **60 FPS** on PS Vita and PS TV, with late input reading and double buffering for low input lag.
- **Aspect ratios:** ORIGINAL, FILL 4:3, STRETCHED and true Widescreen.
  Artwork borders in 4:3, and display filters.
- **Online and AdHoc play.**
- **Trophies support** (needs NoTrpDrm, see below).
- **Custom button mapping, touch screen menu navigation**
- **SECRET FACTOR UNLOCKED:** every character, colour and stage.
- **REMATCH:** after a Versus fight, each side picks KEEP TEAM or CHANGE TEAM.
- **Glitch toggles (VITA CONFIG., page 2):** each one off or on, and fixed for both players in an online session.
  - GUILE HYPER: restores the arcade's Guile glitch.
  - GAMBIT STRIKE: fixes the Cajun Strike glitch.
  - JUGGERNAUT FLASHING: fixes the power-up flash going off too early.
  - RUBY GHOST: fixes the ghost that stays after an Assist 2 snapback.
- **Hold Start to Pause:** always on in online and AdHoc sessions.
- **B.Wolverine's face and select pictures:** from `always/`, you need to supply the files yourself, get them [here](https://paxtez.zachd.com/index.php) in the Download section, put the files under ux0:/data/mvc_2/always/
- Mods with custom stages, music and character colors


## Installing and running

1. A PS Vita or PS TV with HENkaku, [kubridge](https://github.com/bythos14/kubridge) and [ShaRKBR33D](https://github.com/Rinnegatamante/ShaRKBR33D/releases).
2. Download `mvc2dc.vpk` from the Releases page and install `mvc2dc.vpk` with VitaShell.
3. Put the USA image of the disc (`.chd`, `.gdi`, `.cue`,
   or an `.iso` of track 3), in `ux0:data/mvc_2/disc/`. An image is unpacked into that folder at the first start. (Takes about 2 minutes)
4. *(Optional, for trophies)* Install the [NoTrpDrm](https://github.com/Rinnegatamante/NoTrpDrm) plugin to unlock
   the port's trophies. Without it the game still works, but you won't be able to unlock achievements.

### Unpacking on a computer instead (optional)

The disc's files can be unpacked on a PC and copied to the Vita, in place of step 3: nothing is unpacked on the
console then, and the image never has to go onto the memory card. Download the unpacker for your system from the
Releases page (`mvc2_extract-windows-x86_64.exe` or `mvc2_extract-linux-x86_64`), then:

1. Unpack the image:
   - **Windows:** drag the image file (`.chd`, `.gdi`, `.cue` or `.iso`) onto `mvc2_extract-windows-x86_64.exe`,
     or from a command prompt: `mvc2_extract-windows-x86_64.exe "C:\path\to\image.chd"`
   - **Linux:** `chmod +x mvc2_extract-linux-x86_64` then `./mvc2_extract-linux-x86_64 /path/to/image.chd`

   The files go into a `disc` folder beside the image (or a folder given as a second argument). The unpacker
   checks them against the USA disc and says so if anything is missing.
2. Copy **everything** in that `disc` folder, its 32 subfolders included, to `ux0:data/mvc_2/disc/` on the Vita
   using VitaShell.
3. Start the game: it finds the files already unpacked and goes straight to the settings menu.

Building the unpacker yourself? see `ports/tools/extract/CMakeLists.txt` (CMake; for Windows from Linux, with
mingw-w64 and `ports/tools/extract/mingw64.cmake`).

## Mods

Mods are read **only when the game starts**, you can toggle them in **VITA CONFIG.** and restart the game. No mod files are distributted with the port, your disc folder and saves are never touched.

### Folder layout

    ux0:data/mvc_2/
        disc/                 the game's disc (never put mod files here)
        mods/                 replacement files (MODS = ON only)
            STG02TEX.BIN          loose, under the disc's own file name...
            DPTEX/...             ...or in the same subfolders as on the disc
            stages/               stages added beside the disc's (see below)
                01 Concrete Rooftop Dusk/
                    STG01POL.BIN
                    STG01TEX.BIN
                    thumb.png     stage select thumbnail (optional)
                    bgm.adx       bgm (optional)
                    01.txt        the stage slot (optional, see below)
        always/               B.Wolverine's face and select pictures:
                              (PLxx_FAC.BIN, SELTEX.BIN) (optional)

### Replacement files (`mods/`)

- A file in `mods/` named like one of the disc's files (stages, textures, models, the stage select's pictures,
  sounds, music, the fighters' `PLxx_DAT.BIN`) is used **instead of** the disc's.
- **Never used, logged and ignored:** `1ST_READ.BIN`, `IP.BIN` and the `S_PL*.BIN` modules. The port runs its
  own compiled code, so a mod that patches the program can't be loaded as is. Features from such mods that the
  port has rewritten in C are listed under "Mods built into the port".
- **Size limits:** a file too large for the room the game keeps for it is refused, and the disc's file is used
  instead.
  - `SELSTG.BIN`: 487,424 bytes.
  - `STGxxTEX.BIN`: 1,703,936 bytes.
  - `STGxxPOL.BIN`: 196,608 bytes.
- **The game's own menus are safe:** the port's menus always read the disc's files, so a mod can't break them.
- **Stage objects:** a modded stage keeps its animated objects only when its model has the same number of parts as
  the disc's. Otherwise the objects are left out, which avoids crashes with stages made for another slot.

### Custom stages (`mods/stages/`)

Each folder holds one stage, as stage tools export it: `STGxxPOL.BIN` + `STGxxTEX.BIN`, or only `STGxxTEX.BIN`
for a texture mod.
- **The slot (place):** an empty text file named after it (`03.txt` or `STG03.txt`), or else the number in its
  files' names (`STG03POL.BIN`).
- **L / R** switch between the disc's stage and the ones added for the slot under
  the cursor (`L < NAME n/m > R`). The picture is `thumb.png`. The random stage select can pick custom stages too.
- Custom stages inherit the lighting, fog, background colour and objects from their respective slot, if a stage looks funky, it's probably because of the slot.
- **Texture mods:** must be the same size as the slot's disc texture.
- **The stage's song (`bgm.adx`):** a 4-bit ADX (version 3 header) under 8 MB, looping. It plays in place of the
  slot's own song when the fight is on a custom stage.
- The Arcade mode can pick added stages at random.

### BGM Converter

The Releases page has a converter for the stages' songs: `mvc2_bgm-windows-x86_64.exe` or `mvc2_bgm-linux-x86_64`.
It turns a WAV, MP3, FLAC or OGG into a `bgm.adx`.
- **M4A and other formats:** on Windows they go through Windows' own decoders. On Linux ffmpeg is needed.
- **Looping:** the converter guesses the loop point as the longest part of the song that repeats, before the
  fade-out, and applies a short crossfade so it doesn't click.

1. Convert the song:
   - **Windows:** drag the song (or several) onto `mvc2_bgm-windows-x86_64.exe`, or from a command prompt:
     `mvc2_bgm-windows-x86_64.exe "C:\path\to\song.mp3"`
   - **Linux:** `chmod +x mvc2_bgm-linux-x86_64` then `./mvc2_bgm-linux-x86_64 /path/to/song.mp3`

1. Rename the converted file to `bgm.adx` and copy it into the stage's folder: `ux0:data/mvc_2/mods/stages/<stage>/bgm.adx`.

If you wish to tweak the loop yourself, the converter has options to do so:
- `-p`: creates `song_seam.wav`, with 8 s before the loop's end and 8 s after its start, to hear the join.
- `-s 0:14.118 -e 0:50.115`: the loop's start and end, in seconds or m:ss.sss.
- `-w`: the whole song loops.
- `-o bgm.adx`: name the output file.

`mvc2_bgm --help` lists all the options, refer to`ports/tools/bgm/README.md` for more info.

### Expanded palettes (16 colours)

- **Install:** the Expanded Palettes mod's 59 `PLxx_DAT.BIN` files go in `mods/`, all of them.
- **Picking a colour on the character select:**
  - LP, LK, HP or HK alone: colours 0 to 3.
  - Holding A1 adds 4, A2 adds 8, both add 12.

## Building

See [ports/README.md](ports/README.md): VitaSDK with vitaGL, then CMake and Ninja.

## Layout

    ports/         the Vita port: its CMake build, the host (board, disc, sound, renderer) and its notices
    src/           the decompiled game code, a file for each of Capcom's (src/dc: the Dreamcast's own)
    include/       the decompilation's headers
    mvc2.sub       the programs' link order and section addresses (mvc2dc.sub for the Dreamcast)
    symbols.txt    every named address of the arcade's program (symbols_dc.txt: the Dreamcast's)
    pointers.tsv   the words of the programs that hold addresses (pointers_dc.tsv: the Dreamcast's), which the
                   port needs to load the program's data

## Credits
- [Rinnegatamante](https://github.com/Rinnegatamante) for VitaGL, VitaShaRK/ShaRKBR33D and NoTrpDrm
- [Giblet](https://github.com/gibletto) for the original MvC2 decompilation and 3DS port which this version is based of
- [bythos14](https://github.com/bythos14): kubridge and SceShaccCgExt.
- The [VitaSDK](https://vitasdk.org/) team
- [HeatXD](https://github.com/HeatXD): GekkoNet.
- [KiddRwxSsj](https://github.com/KiddRwxSsj): Display filters, netplay implementation
- [dr_libs](https://github.com/mackron/dr_libs) and [xiph.org](https://xiph.org/vorbis/): MP3, WAV, FLAC and OGG decoders.
- **Modding Community**:
  - Paxtez: MvC2 Modding Tool and Website
  - ZachD/Preppy
  - Anotak
  - Magnetro
  - TV Industries: Enhanced Training mode, Cammy color fix, rematch, expanded palettes, glitch restoring/fixing and B.Wolverine
  - Spider-Dan: Expanded Palettes
  - bankbank: Rematch
  - mountainmanjed: Expanded Palettes

## License

The Vita's port code and the changes made for the console are under GNU Affero General Public License v3.0 (`LICENSE`).
`ports/NOTICE.md` show the libraries the Vita build links (VitaGL and others, with their respective licenses in
`ports/licenses/`).

The game's code comes from the decompilation, and the LiveArea assets use the game's artwork, belonging to their rights holders.
This project is not affiliated with or endorsed by MARVEL/CAPCOM/DISNEY, and does NOT distribute any of the game's data. Provide
your own legally obtained copy in order to use it.
