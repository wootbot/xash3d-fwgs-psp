# PSP port plan

Goal: current upstream Xash3D FWGS on the PSP, able to join official GoldSrc (HLDS) servers using the
GoldSrc protocol and Steam tickets from steam-broker. See [CLAUDE.md](CLAUDE.md) for context, build
and debugging notes.

Base: upstream `master` @ `11ed246c` (2026-11-08). Reference: `reference/xash3d-fwgs-crowbar-psp`
(upstream Oct 2020 + PSP port, REF_API v1) and `reference/hlsdk-portable` (`psp-hl`).

This file keeps only the current targets and the open items. More detail lives in:
- **[Documentation/psp/phases.md](Documentation/psp/phases.md)**: full notes per phase (how things
  were done, quirks, memory measurements, how to test each milestone).
- **[Documentation/psp/dead-ends.md](Documentation/psp/dead-ends.md)**: what was tried and rejected,
  and hardware pitfalls. Check it before retrying an idea. Measurements of work that landed are in
  its commit messages (the old chronological progress log is in git history).

Status legend: `[ ]` todo, `[~]` in progress, `[x]` done. Each phase ends with a milestone that must be
verified **on the PSP**, not just compiled.

---

## Performance target (set by the user, 2026-11-20)

**A frame under 60 fps is a bug.** The ceiling scene that must hold 60 fps: **32 players and 32
monsters on screen in heavy combat, in a ~1000 world polygon area**. The current benchmark scene
(the `blastcorpse1` firefight, demo `fight1`: ~10 grunts, a few dozen shells and gibs) is much
lighter and must reach **~100 fps**, which is the headroom for the ceiling scene. 30 fps is not an
acceptable goal.

**Anything goes to get there.** Readability matters, fidelity does not:
- Decimate models (even to ~20 polygons), cut bones, shrink textures (even to 16x16).
- Cheaper or approximate lighting, effects and sounds. Caps on temp entities.
- Bypassing the client DLL's per-model studio rendering.

What still has to hold: GoldSrc protocol and prediction/delta math stay exact (see CLAUDE.md),
multiplayer works on official servers, and the screen stays readable (who is where, who shoots).

Frame budget at 60 fps (16.7 ms) for the ceiling scene, roughly:

| Part | Budget |
|---|---|
| Net parsing, prediction, HUD, client frame, sound | <= 4 ms |
| World, ~1000 polygons | <= 2.5 ms |
| 64 animated models | <= 6 ms (~90 us each with animation) |
| Effects, temp entities, sprites, decals | <= 2 ms |
| Slack | ~2 ms |

**Where it stands:** fight1 106 fps (2026-11-24, target ~100: reached); the stress scene (`stress3`,
31 bots and 32 monsters firing) ~25 fps (2026-11-24, target 60: the main open gap).

**What the numbers say so far** (details in the commit messages):
- Per-model cost is mostly **fixed overhead and bone work, not geometry**: `shell.mdl` is 20
  triangles and 2 bones and still costs ~200 us; a 790 triangle, 30 bone grunt ~550 us.
  Decimating meshes alone won't get there. `scripts/psp/mdlstat.py` prints bones, triangles and
  textures of models.
- The profile is flat: no single stage is above ~5% of the frame. Removing one small cost
  (light traces, a few draw calls) usually doesn't show at all. Only structural changes that
  remove whole stages for many models at once have moved the number.
- Engine built-in studio renderer vs the client DLL's: same speed overall (props and shells
  ~15% cheaper, grunts slower without the client's bone cache).
- GE skinned models save ~130 us each over the CPU path; muzzle flash entity lights used to
  push ~20 models a frame in a live firefight back to the CPU path.

**Plan, by expected gain:**
- [~] Benchmark that measures what matters: `timedemo` now also prints the in-game frames only
      (no level load), the 1% low, the minimum and how many frames were under 60 / 100 fps.
      The stress scene (31 bots, 32 monsters, crossfire) exists, demo `stress3` (all
      bots firing): ~25 fps (40 ms median, 2026-11-24).
- [~] Batched studio renderer in the engine: run each phase (transform + cull, bones,
      lighting, GE output) for all models in a row instead of the whole pipeline per model.
      The first check (a whole model drawn twice in a row, 5.9 vs 6.6 ms) missed the point:
      the cost is instruction cache misses, and a whole model's code doesn't fit the 16 KB
      icache, so the repeat is cold too. Per phase cold vs warm repeat: ~45% misses. The
      solid list's plain models in two passes gave 56.9 -> 57.9 fps, but nothing once the GE
      lighting (one draw per batch) was in: dropped again.
- [x] Reduced skeletons and decimated meshes: levels of detail made from the models at run time
      (`r_studio_lod`), poses kept for a few frames when the ME has too much to do. A cache of decoded
      keyframes was tried twice and saves almost nothing (see dead-ends.md).
- [ ] Levels of detail ready when a game starts: they're made again after every map load, ~50 ms of
      frames per submodel, so with 16 players they take ~50 s and the fight runs at 45-50 fps until
      then, 60-63 after (2026-11-25). Options: make them on the idle ME, or a file of them made on the PC
      (same code) plus the run-time path for unknown models.
- [x] Sounds load in the background, decals with the map: no frames over ~35 ms in the blastcorpse1 fight.
- [~] Map load time: `dis_hl` 56 -> 23 s from connect to in game (2026-11-26). Left:
      the sky's quantization (1.6 s), lightmap pages (~1 s), opens and reads of what's needed.
- [x] Memory in the stress scene: 7 MB left (2026-11-24).
- [x] Heap in pieces over long sessions (maps failing with 28 MB free): the heap is split at startup into a
      5 MB session heap (4.5 until 2026-12-19) and a ~31 MB map heap (`engine/platform/psp/heap_psp.c`, dlmalloc mspace). Online,
      every map change finds the map heap empty and makes it again (2026-11-28). `psp_mapheap`, `psp_memgraph`.
      Left: a local game keeps its models across levels, so its map heap isn't made again there.
- [~] Big maps: `deluge_beta_v3` (25 MB) loads and runs, 56-61 fps at its main start depending on the
      monsters about (38 before 2026-11-25), the other 7 tested places 63-188. Left: that start always over
      60, 192 -1728 (~70), loading time. `io_hl` (26.8 MB) loads; online, every map change frees all models,
      sounds and menu pictures first, and a map that still doesn't fit is tried once more. Switchable lights switch (rebuilt into the
      prebuilt pages); animated styles stay frozen there.
      The red tint was a stale GE CLUT in long runs of lightmap draws (CLOAD per draw now).
- [~] `dis_hl` played through (the user's HLTV replay, `tools/dbg/replay_test.sh`, 2026-11-26): the
      power-off (client library, unaligned stores of director messages) and the world going missing
      (on-demand polygons without memory) are fixed. **Open: enemies without memory**: the heap keeps
      3-4.5 MB free but in blocks under ~580 KB, rmk_barney/rmk_doc/troopers wait minutes or never load.
      Client entities are smaller (`HISTORY_MAX` 16: the client PRX must match the engine).
- [ ] Shells, gibs, blood drips: tiny batched meshes/sprites, caps on count and lifetime.
- [~] World: compact copies of the world surfaces for the walk and both passes (done, world
      3.7 -> 2.0 ms in fight1), and a compact BSP tree for the walk (walk ~1.2 -> 0.92 ms).
      Left: the walk is still ~0.9 ms (~0.45 node traversal, ~0.25 VFPU box tests, the rest
      leaf marks and surface culling), decals.
- [~] Media Engine (second CPU): sound mixing, studio bones, the world walk with its GE commands,
      static brush models, whole studio models with their light (translucent ones and props too),
      players with their weapons, the culling, temp entities and the music's mp3 frames are ME jobs. The main CPU hardly waits
      for the ME or the GE anymore (two display lists), fight1 66 -> 106 fps (2026-11-24). Left: the ME
      is idle until the packets are read and from the models on; packet entities, particles, sprites.
- [~] GE time: ~8 ms of a fight1 frame (world ~4, models ~3.5; half fill, half vertices), and its
      texture and vertex fetches from RAM slow the CPUs down: the textures in sight move into VRAM
      now. Left: vertices and commands from RAM, fewer vertices, less overdraw.
- [ ] The non-render floor: engine-side traces, delta parsing, HUD and client frame (same math).
- [~] Converted maps with hundreds of brush entities (`mario_puzzle_tr_hla` floor puzzle, 281 in view):
      20.6 -> 60 fps with vsync (2026-12-17). Brush models with an origin are batched on both CPUs,
      the node table takes shared leaves, the reach cache takes every physent, and vsync uses three
      framebuffers. Left there: each server packet costs ~5 ms (parse 1.5, process 2.6, solid list
      1.1) plus ~1.5 ms of prediction again, and the main CPU waits ~2.7 ms for the ME's brush job.

---

## SevenKewp client (`SevenKewp_psp/`, its own git repo: branch `psp` on top of upstream `stable`)

- [x] wootguy/SevenKewp's client ported (`stable` branch), chosen in the menu (Options > Game client,
      `psp_setclient`, saved in `psp_client.txt`; a client that crashes at startup falls back to HL's).
- [x] Custom weapons (Uzis and dual Uzis, Eagle laser, M249, sniper rifle, medkit...), HUD icons cut from
      the full resolution sprites, flashlight lighting the world and other players, spectators in their
      own scoreboard team, looking around while dead. Online it runs at the 60 fps cap on blastcorpse1.
- [~] Memory: its custom weapon tables take kernel memory on demand and give it back on disconnect.
      Online ~1.6 MB of kernel memory is left; singleplayer (c1a0) only ~180 KB (the HL server library
      loads there too). The session heap peaks at ~4.0-4.75 MB online (vanilla client ~3.3), of 5 MB; chatsounds
      take 128 KB per speaker, at most 4 at once.
- [ ] Melee custom weapons untested.

## Controls and debugging

- [x] SELECT action overlay (`psp_select.txt`), START shows the scores, OSK text input (START sends enter),
      the stick scrolls the console and scoreboard, L/R slow it down.
- [x] Wi-Fi debug console: commands, `psp_update` of any game file, `psp_catfile`, screenshots,
      `psp_restart`, CPU exception reports (`CRASH:` lines, the game keeps running).

---

## Phases (summary; details in [phases.md](Documentation/psp/phases.md))

- **Phase 0 — Setup:** done. Native Windows build with pspdev-win (`scripts/psp/msys-build.sh`, since
  2026-12-08; `docker-build.sh` before), import-stub audit (`scripts/psp/check_stubs.py`), PSPLink PC
  tools, game PRXs (`msys-build.sh hlsdk`).
  - [ ] Ship the game PRXs with the PSP data (Crow-bar `2603` configs, `extras.pak`).
- **Phase 1 — Toolchain and engine bring-up:** done, Milestone 1 reached 2026-11-17.
  - [ ] Client identification (`identification.c`): use OpenPSID like the Vita uses its PSID.
- **Phase 2 — Renderer (`ref/gu`):** ported to REF_API 20 and running; performance work is in the
  section above.
  - [~] Hardware testing of VRAM/textures, clipping, studio, sprites, beams, decals, particles,
        triapi, warp/sky, lightmaps.
  - [~] Menu: upstream mainui with PSP changes in a fork (see Risks): plain text buttons, OSK text
        input, favorite servers kept, d-pad model picker, the client switch.
  - [ ] Engine-side optimizations from the reference as needed (`fsh_psp.c`, hw MP3, VFPU math).
  - [~] Memory: singleplayer fits with headroom; record numbers. With the SevenKewp client, c1a0
        loaded and in game: 180 KB of kernel memory left (largest block 120 KB), session heap 3.0 of
        4.5 MB (2026-12-17). Tight: the server library (1061 KB text, built `-Os`) loads last.
  - **Milestone 2:** singleplayer on par with the old port (menu, new game, save/load, map
    changes, sound, music), launched from the XMB.
    New game works with both clients (c1a0), map changes tested with the HL client; save/load and
    music not checked yet.
- **Phase 3 — PSP networking:** Wi-Fi backend, UDP and TCP working.
  - [~] Clean shutdown: `quit` works; power/sleep events not handled.
  - Untested: DNS names.
  - **Milestone 3:** PSP joins a Xash3D dedicated server on the LAN (Xash protocol).
- **Phase 4 — GoldSrc protocol:** Milestone 4 (plays on a LAN GoldSrc server) reached 2026-11-17.
  - [~] Downloads: 64 KB pieces to the stick, bzip2 tested. **Open: "Permission denied"** writing
        `VALVE_downloads/models/player/...` and `tempdecal.wad`, so custom player models never arrive.
  - [x] Voice works (unaligned reads fixed, `voice_scale` amplifies above 1.0).
  - [ ] Performance/memory on real servers (`rate`, update rates, 32-player maps), PSP config defaults.
- **Phase 5 — Steam authentication via steam-broker:** ticket from the broker works on the LAN
  server (`sv_lan 1`, not validated by Steam yet).
  - [x] Joined a public GoldSrc co-op server over the internet with a Steam ticket (2026-12-15;
        `connect <addr> gs`). The broker serves one session at a time; ticket waits time out after 10 s.
  - [ ] A VAC-secured official server not tried yet (watch for fake-client kicks).
  - [x] Console input on the PSP: the system on-screen keyboard.
  - **Milestone 5:** reached on a public server (2026-12-15); VAC-secured still to check.
- **Phase 6 — Release polish:**
  - [ ] EBOOT metadata (title, icon), packaged `valve/` PSP configs + `extras.pak`, `start.cmd`.
  - [ ] Docs: install, Wi-Fi setup, steam-broker setup, known limitations.
  - [ ] Decide what to upstream to FWGS (scaffold fixes, platform layer, `ref/gu`).

## Risks / open questions

- **Memory**: the old engine left ~3 MB free on a 64 MB PSP; current upstream is larger, and online
  play adds network buffers, more entities and server content. May require aggressive trimming.
  32 MB PSP-1000 is out of scope unless it falls out naturally.
- **Renderer port size**: `ref_gu` is the largest single job; REF_API changed 19 times.
- **Wi-Fi**: PSP only supports WEP/WPA; modern routers may need mixed mode or a separate SSID.
- **Fake-client kicks** on some GoldSrc servers (upstream known issue).
- **Submodule changes** (mainui, library_suffix) would need forks — track any here.
  - mainui: fork `wootbot/mainui_cpp`, branch `psp` (on top of upstream `8981066`): L/R switch the
    server browser tabs, no touch/gyro menus, text buttons, saved favorites, d-pad model picker, the
    client switch. The last 5 commits are local only (not pushed to the fork yet): push them before
    anyone else builds this repo. Rebase the branch when updating mainui.
