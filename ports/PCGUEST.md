# The PC guest: a second console on the PC

For tests of a real session with one Vita. The port's own Vita build, with `MVC2_PC_GUEST` on (CMake, OFF by default),
run in Vita3K. It looks for ONLINE rooms, joins the first of a console on its own network, picks a team at random and
fights by the game's own computer. The files that aren't the port's are in `VITA/pc-guest/` (outside the repository):

- `convidado.sh iniciar [janela] | parar | estado | log`: the service (a transient systemd user unit)
- `build.sh`: built for the last console build: its stamp taken, the game's data and bss checked to lie the same
- `teste.sh SECONDS`: the guest against itself, one of them as the host (`pc_host.txt`)
- `emu/`, `fs/`: an emulator and its card apart from the user's own Vita3K

How it works:

- `vita/pc_guest.c`: the rooms, the select, the pad. `vita/pc_guest_ai.c`: inside the game's program, with no data of its
  own (the sync hashes compare the program's data place by place): the computer (`em_play`) runs on the state and the
  state is put back; what it decided is pressed on player 2's pad, so the console sees an ordinary guest.
- The computer names a special move by number; its command's table is noted as the character's module asks for it.
  One not seen yet is skipped, with a line in the log.
- A session's frames are not drawn (`rd_discard`; `pc_view.txt` N: one in N is): drawn, the emulator doesn't keep 60.
- Main RAM: Vita3K has no `kuKernelAllocMemBlock` and no P2 mirror, so it is reserved and committed at 0x8C000000.
- The lobby is public. `ux0:data/mvc_2/pc_rooms.txt` (one host name a line, `#` for a comment, case ignored) names
  the rooms joined, from any network; no list: only a host whose LAN address is in the PC's /24. The service's list
  holds the user's room (pc-guest/fs). The guest's name is fixed, "PC (CPU)".
- With no room for 40 s it looks at the other broker. It never presses START, and leaves the stage to the host.

What it doesn't show: Wi-Fi between two consoles, AdHoc, a second Vita's speed, and pictures.

## Out of step

- Vita3K loses flush-to-zero after each system call that returns at once (FPSCR still says it is on); the guest puts
  it back on every import's way out (`vita_sys.c` `console_floats`, through `taiInjectAbs`). The log's "denormals
  flushed" line must end in `00000000 now`.
- `vita/net_record.c` records a session on both sides: each frame's controls and sums, the words hashed in the last
  frames, and, when it ends badly, the game's whole data and bss. The console (`DEBUG_OPTIONS=1`) writes
  `desync_<session>.bin` only then, the newest 4 kept; the guest writes every session, `sessao_<session>.bin`, with the
  memory card it started from (the service keeps the newest 30).
- `pc-guest/desync.py A B`: where two records differ, by the variables' names.
- `pc-guest/repetir.sh SESSAO.bin [ia]`: the session run again on the PC on its recorded controls, each frame's sum held
  against the record's; `ia` lets the computer think meanwhile, as it did.
- After a desync with the console: `desync.py --juntar sessao_X.bin desync_X.bin junta.bin`, then `repetir.sh
  junta.bin` and `desync.py desync_X.bin teste/repeticao.bin`. The replay without the computer the same as the
  console's: the guest's own doing. Different again at the same frame: the two machines compute it differently, and
  the whole state compared names the variables.
- "The part hashed then" in the log is not the one that differs: GekkoNet compares every 16 frames.
- "frame N held ... ms" in the log: no message meanwhile, the link stood still; some, the controls' own were lost.
  Both sides stopped send them again every 30 ms (`INPUT_RETRY_INTERVAL`, 200 upstream).
- The desyncs of the first real sessions (frames 2352 and 26928) were false: some moves give the burst effects a point
  whose z they never set, the stack's, often a pointer; a tenth of it as a float was hashed. `same_word` passes over
  such values and `burst_ef.c` takes that z as 0. A word the same in every object of one side is the sign of it.
  Another (frame 21424): stage 07's models read the key before their table's first, a function's address
  (`set07_00.c`). The game's locals now start at 0 (`-ftrivial-auto-var-init=zero`, `CMakeLists.txt`).
- `pc-guest/cacar.sh [PAIRS]` looks for more of these: each session in `caca/s` (recorded, or made up by
  `sintetica.py`) run by two copies of the guest at different addresses (`MVC2_HUNT`), their sums held frame by frame.

## Rollback tests (2026-12-14)

- `pc-guest/rollback.sh SECONDS NETCODE LAG JITTER [MASH FRAMES OPS]`: two guests of the current source (`caca/build-a`
  and `-b`, built with `ninja` first; the service stopped) against each other, in `caca/rb-host` and `caca/rb-conv`.
  Their `pc_net.txt` holds the netcode (1 rollback AUTO, 17/33/49/65 with the DELAY box 0–3, 0 delay-based), each
  message held LAG ms + up to JITTER, MASH random buttons for 1..MASH frames in a fight, the session's end at FRAMES,
  OPS 1 each sound request taken as a disc operation (waits and frames given up).
- `pc-guest/rollbacks.sh` < lines of those values: each session, then the guest side's record run again without a
  rollback (`caca/um.sh`); `caca/rollbacks.txt`. The host's record has no card and can't be run again.
- The hidden frames' pacing catches up after a wait; a hold moves it on by a frame (`pc_guest_held`).
- `cenarios.sh FOLDER [STAGES]` and `parede.py`: each stage photographed at both walls (WIDE checks).
