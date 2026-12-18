# Xash3D FWGS — PSP port (current upstream)

## Goal

Bring the PlayStation Portable port of Xash3D FWGS up to **current upstream FWGS**, so the PSP can
play Half-Life online on **official GoldSrc (HLDS) servers**:

- GoldSrc network protocol (`connect ip:port gs`, `engine/client/parse/cl_parse_gs.c`).
- Steam ticket authentication through [steam-broker](https://github.com/FWGS/steam-broker)
  (`engine/client/cl_steam.c`, `cl_ticket_generator steam`, `cl_steam_broker_addr <pc ip>`): the
  broker runs on a PC with Steam + Half-Life and hands the PSP its auth ticket over TCP.
- Singleplayer must keep working as well as it did in the old port.

The only working PSP port is Crow-bar's fork, based on upstream from Oct 2020 (~5,700 upstream
commits behind). This repo starts from fresh upstream and re-implements the PSP port on top of it.
The plan (targets, open items, phase summaries) is **[PLAN.md](PLAN.md)** — keep it short and updated.
Details per phase are in `Documentation/psp/phases.md`. Experiments that failed and hardware pitfalls are
in `Documentation/psp/dead-ends.md`: check it before retrying an idea. Git holds the rest of the history.

## Repository layout

- Root: fork of upstream FWGS (`origin` = github.com/wootbot/xash3d-fwgs-psp). Add upstream with
  `git remote add upstream https://github.com/FWGS/xash3d-fwgs` to merge later updates.
- `reference/` (git-ignored, read-only reference material):
  - `reference/xash3d-fwgs-crowbar-psp/` — the old, working PSP fork (branch `psp`). Key PSP code:
    `engine/platform/psp/` (sys, vid, input, sound, module loader, P5 RAM, `ka.prx` VRAM unlock,
    hw MP3 decoder, filesystem helper), `ref_gu/` (~25k-line sceGu renderer, REF_API v1),
    PSP changes in `engine/common/filesystem.c`, math/memory tweaks across engine/public.
    `grep -rl XASH_PSP` there lists every touched file. Our last 5 commits there are toolchain fixes.
  - `reference/hlsdk-portable/` — game code, branch `psp-hl` (Crow-bar/hlsdk-xash3d), builds
    `valve/dlls/server.prx` and `valve/cl_dlls/client.prx` with `make -f Makefile.psp`.
- Upstream already contains a partial, untested PSP scaffold from 2023 (see `Documentation/psp/phases.md`, phase 1):
  `XASH_PSP` in `3rdparty/library_suffix/include/build.h`, `*_PSP` backends in `common/backends.h` /
  `common/defaults.h`, a `PSP` class + `--psp=` option in `scripts/waifulib/xcompile.py`, and EBOOT/PRX
  tasks in `scripts/waifulib/psp.py`. It has known bugs — don't trust it blindly.

## Conventions

- Keep PSP code in `engine/platform/psp/`, `ref/gu/` and PSP-specific waf scripts. Changes to shared
  engine code go behind `#if XASH_PSP` (or a generic feature macro) and stay minimal, so future
  upstream merges stay cheap.
- **Don't shrink network/protocol limits** (`protocol.h`, `netchan.h`, delta sizes) the way the old
  fork did: they must stay GoldSrc-compatible. Save memory elsewhere.
- Follow upstream style: tabs, `.clang-format`/`uncrustify.cfg`, commit subjects like
  `engine: platform: psp: ...`. LF line endings (watch out when editing from Windows tools).
- **Commit as you make progress** — small, focused commits whenever a piece of work builds or a
  step in PLAN.md is done; don't wait until the end of a session. Put measurements and test results in
  the commit message, not in a separate log. Update PLAN.md (checkboxes, current numbers) in the same
  commit; add a line to `Documentation/psp/dead-ends.md` when an experiment fails or is reverted.
  The old chronological `progress-log.md` was retired on 2026-12-17 (it's in git history). Don't push unless asked.
- **Keep personal info out of tracked files, commits and PR text.** This repo is public-bound. Local
  IP addresses, Wi-Fi SSIDs, passwords (rcon etc.), account or Windows user names, absolute paths that
  contain them, SteamIDs and similar details go **only** into the untracked, git-ignored
  **`tools/dbg/README.md`**. Read it before testing (it has the PC's address, the HLDS command line,
  the Wi-Fi setup and the rcon password). In tracked files use placeholders (`<pc ip>`, `<home>`,
  `<ssid>`, `<see README>`). When you learn a new personal detail that future agents need for testing,
  add it to that README, not to CLAUDE.md/PLAN.md. Before every commit, check the diff for such details.
- `3rdparty/*` are submodules (mainui, library_suffix, ...). Changes there need a fork of that
  submodule — avoid if possible and note it in PLAN.md when unavoidable.

## Building (native Windows toolchain, pspdev-win)

Builds use [pspdev-win](https://github.com/dmang-dev/pspdev-win) (pspdev with psp-gcc 15.2, hosted on
MSYS2) through **`scripts/psp/msys-build.sh`** (`configure`, `build`, `all`, `hlsdk`, `exec`, `shell`).
The toolchain folder is in `tools/dbg/README.md`; pass it as `PSPDEV=`. The setup steps are in the
script's header: MSYS2 with `make python tar git`, the bundle's own `msys-2.0.dll` renamed so it
uses MSYS2's (otherwise configure hangs), and `psp-cfw-sdk` (kubridge, systemctrl) added by hand.

- Run it from Git Bash or MSYS2. From Git Bash it restarts itself under MSYS2's bash, because
  the two MSYS runtimes don't mix. Git Bash hands MSYS2 programs almost no environment variables,
  so the script passes its own (`PSPDEV PSP_OPTS BUILD_TYPE OUT SRC`) as arguments.
- `build` runs in-tree (`build/`) and copies the install into `build-psp/` → `EBOOT.PBP`,
  `xash.prx`, and `xash.elf` (unstripped, keep it for symbols); then it runs the stub audit.
  The interface is `--psp=<elf|prx>,<fw>,<SW|HW|ALL>` (`PSP_OPTS`, default `prx,660,HW`).
- `hlsdk [dir]` builds the game DLLs from a clean copy of `reference/hlsdk-portable` (main worktree)
  in `build/hlsdk` and installs them into `build-psp/valve/`. A full engine build is about 2 min.
- `psp-config` reports the toolchain's build path (`/pspdev`), not where it is installed. The script passes
  `PSPSDK=` to make instead. `psp-pacman` doesn't work: it needs MSYS2's libarchive.
- `scripts/psp/docker-build.sh` (`pspdev/pspdev` image) still works where there is Docker (Linux, CI).

### Toolchain pitfalls already solved (old fork; re-apply in the new port)

- GCC 15 defaults to C23 (`bool` is a keyword) → add `-std=gnu11` to C flags. `vasprintf` needs
  `-D_GNU_SOURCE` for C++.
- newlib: `int32_t` is `long` → typedef clashes (e.g. mainui's miniutl `int32`/`uint32`), pointer-type
  mismatches with `SceInt32*` APIs. `SceIoStat` now has `sce_st_mtime` (check `#ifdef st_mtime`).
  `struct timeval` may already be defined (`_TIMEVAL_DEFINED`).
- libcglue: `__psp_libc_init` is now `__libcglue_init` (custom PRX startup code in hlsdk's
  `psp/server_psp.c` / `client_psp.c` had to be updated, plus `_exit` and `.init_array` handling).
- Heap: any negative `PSP_HEAP_SIZE_KB` now means "all free minus `PSP_HEAP_THRESHOLD_SIZE_KB`"
  (default 512 KB). Use `PSP_HEAP_SIZE_KB(-1)` + `PSP_HEAP_THRESHOLD_SIZE_KB(3*1024)` to leave room for
  the game PRX modules.
- **Link order / unresolved imports (the nasty one):** psp-gcc's specs already append
  `-lpthreadglue -lpthread -lcglue -lc ... -lpsputility -lpsprtc -lpspnet_inet -lpspnet_resolver
  -lpspsdk -lpspmodinfo -lpspuser` at the end. Listing those libs (or `-lpspkernel`, which is
  kernel-only) explicitly earlier splits a library's import stubs into two groups, and
  `psp-fixup-imports` only registers the first contiguous run. The rest stay `jr ra; nop` and silently
  return garbage (this caused the "Mem_AllocPool: out of memory" at startup: `sceKernelMaxFreeMemSize`
  was a dead stub). Upstream `xcompile.py` `PSP.stdlibs()` still has this bug. **After every link,
  audit**: every symbol in `.sceStub.text` must be covered by a `.lib.stub` entry (a small script over
  `psp-objdump`/`psp-readelf` output; zero uncovered stubs is the pass condition). Check game PRXs too.

## Target hardware & deployment

- User's PSP: 64 MB model (partition 2 ≈ 55 MB usable), 6.20 PRO CFW. Old engine left ~3 MB free
  after startup — memory is the main constraint.
- Memory stick layout: `PSP/GAME/Xash3D/` → `EBOOT.PBP`, `xash.prx`, `start.cmd`, `valve/`
  (game data + `dlls/server.prx`, `cl_dlls/client.prx`). PSPLink in `PSP/GAME/PSPLink32/`.
- PSP needs PSP-specific configs (from Crow-bar's release `2603`, binds translated to gamepad key
  names) plus `extras.pak`; PC configs cause no forward movement, a grey bar and upside-down text.
  The user's PC configs on the stick were renamed `*.pc`.
- PSP Wi-Fi: WEP / WPA-PSK (TKIP/AES) only — WPA2-only/WPA3 routers may need mixed mode.

## Debugging over USB (PSPLink)

- PSPLink 3.2.1 on the PSP; on Windows `usbhostfs_pc.exe` + `pspsh.exe` (+ cygwin DLLs), libusb driver
  installed with Zadig. **These PC tools lived in the old `build-psp/psplink/` folder, which did not
  survive the move — re-download them** and keep them out of git (e.g. `tools/psplink/`, ignored).
- Run `usbhostfs_pc -g -c <dir>`: `<dir>` becomes `host0:` on the PSP and must be a relative or
  cygwin-style path (a Windows path breaks `host0:`). `-g` opens the gdb port (10001).
- Point `host0:` at the build output and run the debug build straight from the PC (no stick copy).
  Engine printf/console output appears in the usbhostfs/pspsh console.
- pspsh: **never send `exit`** — it quits PSPLink back to the XMB. `pspsh -e` doesn't split
  arguments; pipe commands into pspsh instead. Useful: `meminfo`, `modlist`, `modinfo`, `peekw`,
  `disasm`, `bpset`, `exprint`, `exresume`, `modload`/`modstart`, `malloc`/`mfree`, `cp`, `reset`.
- Crashes: PSPLink catches exceptions and dumps registers. Map the EPC with `psp-addr2line` on the
  unstripped ELF (`xash`); for game modules subtract the module base from `modlist` and use the
  unstripped `server.elf`/`client.elf`.
- gdb: `psp-gdb` from the toolchain, `target remote localhost:10001` (untested end to end).
- Games launched from the XMB can't be attached to — reproduce problems under PSPLink.
- **"Hard freezes" under PSPLink are the USB link dying while Wi-Fi is up** (found 2026-11-18). PSPLink
  stops answering and the game looks frozen, but the PSP keeps running: the main thread is blocked
  forever on a `host0:` file operation (the watchdog's stall report shows `cmdfile open`, waiting on an
  event flag), and the watchdog kept logging to `ms0:` for 20 minutes. It happens with the Wi-Fi stack
  loaded, connected or not; never in XMB runs without USB. Not a game bug, players don't hit it.
  **So: use PSPLink only with Wi-Fi off.** For multiplayer use the Wi-Fi debug console below.
- **Wi-Fi debug console** (`engine/platform/psp/dbg_psp.c`, `-dbgcon` in `start.cmd`, launch from the
  XMB with USB unplugged): the game joins Wi-Fi at startup and talks to `scripts/psp/dbgcon.py` on the PC.
  - `py -I scripts/psp/dbgcon.py listen <psp ip>` (run in the background): console output, watchdog and
    stall reports go to `build-psp/dbgcon.log`.
  - `dbgcon_time 1` (console) starts every line of the log with the PSP's time in ms: phases of a
    load or a hitch can be timed from the log.
  - `dbgcon.py cmd "<console command>"` runs a command. Wait for output from the game before sending the
    first one (packets sent before it's up are lost).
  - `dbgcon.py update <psp ip> build-psp/EBOOT.PBP` pushes a new build over TCP; the game writes it to
    the stick and restarts with it (`sctrlKernelLoadExecVSHMs2`, needs PRO/ARK CFW). With a third
    argument it replaces another game file instead, e.g. `dbgcon.py update <psp ip>
    build-psp/valve/cl_dlls/client_psp_mipsel.prx valve/cl_dlls/client_psp_mipsel.prx` for the
    client DLL (`scripts/psp/msys-build.sh hlsdk` builds it). The Wi-Fi join is in the background
    and can take a few minutes (retries with `0x80410106`): wait for output before assuming it failed.
    The game joins again by itself when the link is lost, or when nothing came from the PC for 60 s
    while not in a game (so keep the listener running). Attempts are logged to `wifi.log` in the game
    directory on the stick.
  - User memory is tight: the game PRXs and the Wi-Fi modules share what the heap leaves
    (`PSP_HEAP_THRESHOLD_SIZE_KB`). If Wi-Fi stops joining with `can't load the inet module
    (0x800208d9)`, a game PRX grew (e.g. TEMP profiling tables in the client); `psp_meminfo` shows
    the kernel memory left. PSPLink can still run a stick build to see startup output:
    `cd ms0:/PSP/GAME/Xash3D` then `./xash.prx -dev 2 -log -dbgcon` (it can't run `EBOOT.PBP`).
  - The PSP FPU has no doubles: every `double` operation is a software call. In hot loops (per
    vertex, particle, bone, entity) keep math in float; find offenders with `psp-objdump -d` and a
    count of `jal __*df*` calls per function (`sin`/`cos` of a double ~23 us, `sqrt` ~8 us, the float
    versions 0.2-0.7 us). Prediction may use float math: the user decided (2026-11-21) that small
    prediction errors are fine, the game libraries build with `-fsingle-precision-constant` and
    `<tgmath.h>`. Delta decoding stays exact (protocol). Game time stays double (float loses ms
    precision within hours).
  - `dbgcon.py cmd psp_restart` restarts the game, also when it's stuck (hang, error dialog waiting for
    X): the watchdog thread handles it then. Error dialogs are sent to the log too.
  - **Crash reports**: with `-dbgcon` a CPU exception no longer freezes the PSP. The engine's
    exception handler skips the faulting instruction and the watchdog sends `CRASH:` lines to the log
    (thread, cause, `epc`/`ra` as module+offset, registers, code addresses on the stack). Map the
    offsets with `psp-addr2line -f -C -i -e <elf> 0x<offset>`: `build-psp/xash.elf` for `Xash3D`, the
    unstripped ELF of a game module for the others. The game runs on in a broken state: `psp_restart`
    it after the report. `psp_crashstatus` counts the faults, `psp_crashtest` makes one.
  - **Hangs**: after 2 s without a frame a thread drops the main thread below the network stack, so
    the watchdog's `STALL:` reports (stage of the frame, renderer step, wait) still get out. It also
    writes every thread's state to `stall.log` on the stick after 15, 25 and 45 s: if the log goes
    silent, fetch it after the restart (`tools/dbg/fetch.sh stall.log <out>`); the thread whose run
    time grows between snapshots is the one spinning.
  - **Detect connects and spawns yourself** (the user only restarts the PSP after crashes): after a
    deploy or restart, poll `build-psp/dbgcon.log` for the map load (e.g. "SevenKewp data is
    up-to-date"), wait ~40 s with WATCHDOG frames advancing, then run the test (`cmd give ...`, rcon).
    A crash shows as the log going silent (no WATCHDOG lines): only then ask the user to restart.
  - **Take screenshots instead of asking the user what's on screen**: `bash tools/dbg/shot.sh <name>
    <out.png>` runs `screenshot scrshots/<name>.tga` on the PSP and fetches it with `psp_catfile`
    (`tools/dbg/fetch.sh`), then converts it to PNG. Both commands need an engine with `psp_catfile`.
  - The PC always sends first (keepalives), so the Windows firewall needs no rule.
  - The test server's RockTheVote plugin changes the map after 60 minutes without players, and
    `server.cfg` clears `rcon_password` on map changes, so rcon `changelevel` only works once:
    restart HLDS (PSP disconnected) to change maps or get a fresh one.
  - **Restart HLDS with `powershell -ExecutionPolicy Bypass -File tools/dbg/hlds_restart.ps1 <map>`**
    (default `blastcorpse1`). The user works on this PC: the server window must open minimized
    without taking the focus. The script does it with `WScript.Shell.Run(cmdline, 7, $false)`
    (7 = SW_SHOWMINNOACTIVE); never use `Start-Process` for it, that pops the window up in front.
    The full command line, the HLDS folder and the PC's address are in `tools/dbg/README.md`
    (untracked, see Conventions).
  - Test scripts (ignored, in `tools/dbg/`): `deploy.sh` (disconnect, push `build-psp/EBOOT.PBP`,
    wait until the game is back, reconnect to the test server; `CONNECT=` stays in the menu), `combat_test.sh` (restarts HLDS on `MAP`, default `blastcorpse1`,
    connects, walks forward into the fight trigger, prints PROF/SVCPROF lines; `FIRE=1` fires the
    MP5, `WALK`/`HOLD` seconds), `fire_test.sh` (c1a3a, MP5 fire), `idle_test.sh`,
    `verify_staged.sh` (builds the staged tree in the container before a commit),
    `ab.sh "<setup A>" "<setup B>"`. **`blastcorpse1` is the combat benchmark**: the user set it up
    so walking a few units forward from the spawn starts a big firefight.
  - HLDS test server: `valve/psptest.cfg` (cheats, AFK kick off, no map rotation, rcon password in
    `tools/dbg/README.md`); `tools/psplink/rcon.ps1` is an rcon client
    (`powershell -ExecutionPolicy Bypass -File rcon.ps1 status`).
- Still avoid restarting HLDS while the PSP is connected; send `disconnect` first.
