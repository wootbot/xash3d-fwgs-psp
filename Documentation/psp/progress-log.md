# PSP port progress log

Chronological notes: what was tried, measured numbers, what worked and what didn't.
Newest entries at the end. Plan and open work: [PLAN.md](../../PLAN.md). Search this file
(grep) for a topic instead of reading it whole; append new entries at the end.

- 2026-11-17: Fresh upstream fork created; old fork and hlsdk moved to `reference/`. Plan written.
- 2026-11-17: Phase 0 tooling (Docker build, stub audit, hlsdk build). Phase 1: upstream builds and
  links for PSP with `ref_null` (`--psp=prx,660,NULL`), EBOOT.PBP produced, 0 unresolved stubs in
  engine and game PRXs. Not run on hardware yet. Static memory measured (see Phase 1).
- 2026-11-17: **Milestone 1 on hardware.** Fixes needed: `CreateInterface` export for static
  filesystem_stdio, `XASH_REDUCE_FD` revived (9 file handles), nested sound lock deadlock.
- 2026-11-17: Running from `host0:` (game root = `build-psp`, PC `valve` data): first frame 13.8 s
  (stick: 35 s), `c0a0` loads in 4.7 s (stick: ~23 s). Sound audible. Tram ride through
  `c0a0a`/`c0a0b`/`c0a0c` transitions works after: device-root `chdir` fix, net_graph without font
  fix, `SAVE_HEAPSIZE` 2 MB on PSP (4 MB didn't fit). Engine heap on `c0a0c`: 24.3 MB allocated.
  ~~Open: ~25 s after "Verifying and uploading resources" before spawning~~ fixed, see below.
- 2026-11-17: Phase 2: `ref/gu` ported to REF_API 20 and linked (`--psp=prx,660,HW`, now the
  `docker-build.sh` default), 0 unresolved stubs. Static memory with `ref_gu`: text 4.98 MB, BSS
  15.8 MB (+2.4 MB over `ref_null`: 1 MB GU display list, 276 KB texture table, 296 KB studio
  state after capping MAXSTUDIOVERTS at 2048, 245 KB decal pool, 196 KB lightmap blocklights).
- 2026-11-17: **First frames with `ref_gu` on hardware.** Menu renders (first frame 5–6 s from
  host0:). Fixed: invisible menu buttons (8-bit BMP palettes have alpha 0), 1024x1024 button atlas
  (→ mainui text buttons on PSP), HD menu background (105 tiles, 6 MB → classic 12 tiles, menu
  texture RAM 6.71 → 1.29 MB). `c0a0` loads and runs scripted sequences but memory is exhausted:
  engine pools 23.5 MB (client edicts 4.8 MB, Zone Engine 4.6 MB, c0a0.bsp 3.9 MB, SoundLib 2.6 MB),
  textures 4.5 MB RAM + 1.5 MB VRAM, BSS 15.8 MB; even a PNG screenshot fails. max_edicts default
  now 900 (−0.9 MB, not yet measured). Next: texture compression (32-bit images → CLUT/DXT,
  fonts → 4-bit alpha CLUT), sound cache, Zone Engine.
  Debug aids: `+vid_autoshot N`, `+sys_cmdfile cmd.txt` (console commands from the PC via host0:),
  `gu_dumptexture <n>`; quit with `quit` via the cmdfile instead of PSPLink `reset`.
- 2026-11-17: **World renders in `c0a0`** (screenshots via the cmdfile work in game now). The engine
  was built with `-T debug` (`-O0`): 4 fps, ~200 ms per server frame (40 fps with the server
  paused); `docker-build.sh` now defaults to `-T fast` like the old port: 36–52 fps in the tram,
  xash.prx 6.2 → 4.8 MB, `c0a0` spawn 26 → 13 s. `timerefresh`: 196 fps (5 ms per frame).
  Textures: almost everything was already T8; mainui stb fonts → T4 alpha CLUT (640 → 160 KB),
  opaque 32-bit images → NeuQuant palette instead of RGB332, CLUT format per texture
  (5650/5551/4444 instead of always 4444), the shared 332 palette (lightmaps) no longer tops out
  at 14/15 red/green and 12/15 blue (darker, tinted lighting). c0a0 now: 735 textures, 3.1 MB RAM
  + 1.56 MB VRAM (incl. palettes); models 1.5 MB, map 0.65 MB, menu background tiles kept in game
  0.45 MB, sky 0.38 MB. Engine pools 22.3 MB (client edicts 4.78 → 3.92 MB with 900 edicts).
  Partition 2 has 0.68 MB free besides our heap (the 3 MB threshold minus game PRXs).
- 2026-11-17: `psp_meminfo` added. Headroom in `c0a0`: 5.5 MB heap + 0.68 MB kernel memory.
- 2026-11-17: **Map load stall fixed** (upstream bug, not PSP-specific): the server starts its
  netchan sequence at a random number up to BIT( 27 ) and `CL_ParseClientData` marked every
  "dropped" frame from 1 up to it: 15-36 s of soft-float compares on the PSP after `ucmd->begin()`
  (also the 10 s freeze when the c0a0 welder sparks fired). `c0a0` now: `map` -> connected 13 s
  (client connected 7 s after client start); remaining load time is `svc_resourcelist` (6.5 s:
  model/sound precache + renderer setup over host0:) and a 2.1 s loading-screen frame.
  Filesystem: PSP dirs count as case insensitive, so missing `custom/`/`valve_downloads/` are no
  longer rescanned on every lookup.
- 2026-11-17: Phase 3 started: on-demand Wi-Fi bring-up (`net_psp.c`). Modules load and apctl starts
  joining; the AP join failed (`0x80410106`) on the user's main router. With a 2.4 GHz SSID for the
  PSP ("<ssid>", profile 2) it connects in a few seconds and UDP works both ways (getchallenge
  reaches the PC, a connectionless `print` from the PC shows up in the PSP console). The PC
  couldn't ARP the PSP at first (stale state; fine after relaunching). `psp-ld -r` of ref_gu
  sometimes failed with "bad value" (fixed later: duplicate object names, see below).
- 2026-11-17: Receive fixed (per-frame yield for the net threads), clean quit with Wi-Fi up.
  **First GoldSrc connection**: the PSP joins ReHLDS (LAN, crossfire) over `connect ... gs`, gets
  serverdata and resources, loads the map, then runs out of engine heap before spawning.
- 2026-11-17: **Milestone 4: the PSP plays on ReHLDS over GoldSrc protocol** (crossfire, LAN).
  OOM fix: client packet-entity ring 64 -> 16 frames (5.3 -> 1.3 MB, client-local, protocol
  untouched), `MAX_STATIC_ENTITIES` 256 like the old port (the client allocated 3096 x 3 KB on the
  first static entity; server array 1 MB -> 87 KB), console scrollback 1.4 MB -> 224 KB. Out of
  memory now dumps the pool list and big allocations. Crossfire in game: heap 22.7 MB in use,
  10.6 MB largest free block (was 28.9 / 4.4); c0a0: 26.0 / 7.0 MB. Kernel: 65 KB free with the
  Wi-Fi modules loaded (they stay loaded until quit). Remaining big pools in MP: client edicts
  2.7 MB, temp entities 1.5 MB (`max_tempents` 500), SoundLib 2.2 MB, server edicts/baselines
  1 MB (allocated even as a pure client).
- 2026-11-17: **Steam tickets through steam-broker work on the PSP** (LAN server, `sv_lan 1`).
- 2026-11-17: **Heap fragmentation on level changes** (c0a0c: 5.8 MB free, 1.5 MB largest block, the
  1.55 MB surface array didn't fit). Fix: P5 RAM (`vmem_psp.c`, 4 MB volatile partition, one kernel
  block per allocation) behind a new `MEM_VOLATILE` pool flag in `zone.c`; `host.volatilepool` holds
  the 2 MB save/restore buffers and, on PSP, the model file buffer while a model loads
  (`FS_LoadFileToPool`). **The whole c0a0 tram ride runs** (c0a0 -> c0a0e, 4.9 MB largest block
  at the end). P5 contents don't survive suspend; only short-lived buffers go there.
  Broker no longer retries (and fails) every 5 s while Wi-Fi is down in singleplayer.
  The flaky `psp-ld -r` "bad value": `ref_gu` builds ref/common sources itself and waf gave them
  the same object names as the `ref_common` target, so two tasks wrote the same files (`idx = 7`).
- 2026-11-18: **Combat and load-time profiling over the Wi-Fi debug console** (HLDS test server,
  c1a3a, ~18 grunts in view). Studio models: one display list block per mesh and precomputed vertex
  colors (mesh submit 7.9 -> 4.6 ms/frame), a direct vertex lighting path without local lights
  (3.4 -> 2.0 ms), live entity lights collected once per frame instead of walking all 128 for each
  model with software double compares (1.2-1.9 ms -> ~0). Studio total ~19.7 -> ~16 ms/frame, idle
  frame ~32 -> ~27 ms. FPS counter on by default, screen kept on (`scePowerTick`).
  **Memory stick lookups were the load-time bottleneck**: a stat costs ~15 ms, a file found across
  the search paths ~45 ms, a missing one ~65 ms, and every console line with `-log` was its own
  write (~2 ms, sometimes ~130 ms), as was the watchdog heartbeat every 5 s. A directory listing
  cache in the filesystem (names and sizes, dropped on any write), a buffered `engine.log` and the
  heartbeat off the stick: **connect to c1a3a 66 s -> 23 s**, a sound loaded in game 85 -> 35 ms.
  Left in the 23 s: world load 3.2 s, model precache 3.5 s, CL_RegisterResources 2.8 s, serverdata
  2.7 s. Out of memory while loading a map (brokenpath) now drops to the menu instead of a fatal
  error (uncommitted, needs the earlier soft-fail work cleaned up first).
- 2026-11-18: **Firefight benchmark on blastcorpse1** (the user's map: walk forward from the spawn
  into a big fight; `tools/dbg/combat_test.sh`). Started at ~9-10 fps (~100-110 ms/frame), now
  **~14 fps (~72 ms)**. Movement prediction re-ran every unacknowledged command each frame (15 runs,
  10 ms): results are now reused until the next packet (7 runs, 4.5 ms), and player traces skip box
  physents out of reach (brush models can't be culled by their bounds: clip brushes). Sound mixed at
  22 kHz with the hardware SRC channel resampling (mixing 13 -> 5-7 ms); sentence words stay loaded
  (they were re-read from the stick, ~35 ms each, every time a soldier talked: svc_sound was up to
  25% of the frame). Netchan_TransmitBits cleared its 192 KB send buffer for every packet (1.2 ms);
  entity interpolation in float. Out of memory in game is now a Host_Error back to the menu
  (committed; host.status was never HOST_FRAME on PSP, which hid it). Maps whose entity lump was
  stripped by the download server are no longer downloaded again on every connect.
  Left per frame in the fight: studio ~25 ms for ~55 models (about half in the client DLL's bone
  setup, which does double math: hlsdk), world 6, temp entities 4 (client DLL, double math),
  server messages 4-7, prediction 3.5 + redo 3, sound 3-4.
- 2026-11-19: **Firefight ~13 -> ~16.5-19 fps** (blastcorpse1, 60 s windows: 75 -> 60 ms per frame
  with ~59 models, 53 ms with ~47). Client DLL (hlsdk `psp-hl`, committed there): bone setup sin/cos/
  asin on the VFPU (matrix 5 only, ref_gu keeps state in 6/7), per-model math in float, light
  transforms copied instead of recomputed: bones 4.4 -> 3.0 ms; pm_shared untouched (prediction
  must match the server). Engine: entity lighting 4.3 -> 1.6 ms (a dead CL_TraceLine in the sky
  test, float dlight compares, PSP sky-test cache per entity); particles without software doubles
  (2-3 -> 0.4 ms); **func_water warp 8.6 -> 1.7 ms** (16 software double ops per vertex, found with
  new brush-model timers: brush entities were 11 ms of untimed render time); translucent entity
  sort with precomputed keys (2.3 -> 0.4 ms). Static scan for hot software-double code:
  `psp-objdump -d xash | awk` counting `jal __*df*` per function. `psp_update <file>` pushes any
  game file (client PRX). Left per frame: studio ~17-19 (engine mesh submit ~11, client ~7),
  world 6-7, brush 5, prediction ~6.5, server messages 3.5-5, sound ~3.
- 2026-11-19 (later): pmove physents built once per packet instead of up to 4x a frame (-0.8 ms,
  checked against full rebuilds). **Memory is the studio bottleneck, not math**: with the GE
  drawing, the CPU's memory accesses run at about half speed (a mesh loop takes 1.6 ms with the GE
  idle vs 3.0 ms while it draws; 6 uncached stores per vertex alone cost 160 ns). Tried and
  reverted: vertices written through the cached alias (worse: thrashes the 16 KB dcache), indexed
  studio strips (each record is shared by only ~1.5 strip vertices: no gain), 16-byte packed
  vertices (loop -1 ms, but the packing pass costs 2.4 ms). Texture filtering doesn't change CPU
  times. In-game VRAM is full; all model textures (2.1 MB), lightmaps and most sprites are in RAM.
  Real fix would be GE skinning + GE lighting, which can't match GoldSrc's wrap lighting exactly.
  Other measured costs: TriBoxInPVS for temp entities 7.6 us/call (1.2 ms), PM_TestPlayerPosition
  ~160 us/call (brush entities can't be bounds-culled, clip hulls stick out).
- 2026-11-19 (evening): **Only 2 MB of VRAM were mapped**: `ka.prx` was never on the stick, so the
  unlock silently failed (1.2 MB left for textures after the frame buffers). Now falls back to
  KUBridge `kuKernelCall` on `sctrlHENFindFunction("sceGE_Manager", "sceGe_driver", 0x5BAA5439)`
  (sceGeEdramSetSize): **4 MB on 6.20 PRO**, `psp_meminfo` says which path worked. Menu images
  go to RAM. `gu_texture_maxsize` caps world/model/sprite textures, `gu_texture_vram 0` keeps
  everything in RAM. In-game texture memory at cap 256: ~6.9 MB + 0.55 MB palettes (studio 2.1,
  sprites 1.6, world ~1.7, lightmaps 0.3), VRAM full, ~3.5 MB still in RAM; at cap 16 all of it
  fits with ~1 MB VRAM to spare. **Measured, same 25-model scene before the blastcorpse1 fight:
  cap 256 27.3-29.5 ms, cap 64 27.0-28.4, cap 16 all VRAM 26.6-26.8, cap 16 all RAM 27.5-27.6.**
  VRAM vs RAM is ~0.8 ms (3%), downscaling ~1 ms more: textures aren't the bottleneck, default
  stays 256. Textures are already swizzled T8/T4 (lightmaps and rows < 16 bytes excepted);
  DXT1 would only halve sizes that don't matter. Palettes (512 B each, ~1000) are as big as
  the textures at cap 16.
  **Wi-Fi stopped working** after a TEMP-profiling client PRX (+24 KB BSS) was pushed: only
  ~32 KB of user memory were left once Wi-Fi was up, the inet module failed with 0x800208d9.
  Heap threshold 3 MB -> 3.25 MB (290 KB free in the menu now).
- 2026-11-19 (night): **Studio models skinned and lit on the GE** (`r_studio_ge`, default on):
  static per-model batches of <= 8 bones, bone matrices relative to the eye, lighting as a second
  pass from a 32-texel ramp indexed by the GE's texture matrix on the skinned normal (exact GoldSrc
  wrap lambert + gamma; screenshots match the CPU path to ~2.5%, less than two idle frames differ).
  Batches and state are CALLed sub-lists. **blastcorpse1 before the fight (25 models): engine studio
  9.7 -> 4.3 ms, frame 26.4 -> ~23.5 ms.** In the fight the gain is smaller (st_points ~10.5 -> ~7.5)
  because models lit by muzzle flashes (local lights) take the CPU path: exact local lights need the
  LinearGamma/ScreenGamma math per vertex; GE point lights would only approximate them. Writing
  per-frame vertices to VRAM instead of the RAM display list: ~0.5 ms. Left in the GE path: skin
  state blocks ~0.6 ms (rebuilt per frame), bone uploads ~0.4 ms, ramp + light block ~0.4 ms.
  `tools/dbg/shots.sh` / `fetch.sh` (with retries) take and fetch screenshots over the debug console.
- 2026-11-19 (late): **Syscall per draw removed**: in a GU_DIRECT list every `sceGuGetMemory` and
  `sceGuDrawArray` moves the GE stall address (a syscall). World/brush polygons, water, sky, sprites,
  particles, decals, triapi and 2D now use no-stall variants and update the stall every 16 draws:
  blastcorpse1 fight world 5.5 -> 4.0 ms, func_water 1.9 -> 1.4 ms (~330 polys, ~1,330 vertices),
  brush solids 0.6 -> 0.4, HUD/sprites ~0.5 less. GE skin state blocks are persistent per texture
  (were rebuilt ~70 times a frame, ~0.7 ms); the per-entity sky test cache is keyed by address
  (temp entities all have index 0) with a 32 unit radius. Fight windows now ~41-50 ms per frame
  (was ~50-55) with 47-62 models. **Bug fixed**: GE-skinned models were modulated by the last
  `sceGuColor` (the batches have no vertex color): the view model flickered red/gold after blood
  sprites and shells. Measured and left alone: mixer (fixed-point already; ~25 channels in a
  fight, ~3.7 ms), temp entity PVS test (~5 us/call, an early-exit walk didn't help), only ~1
  submodel per frame takes the CPU path for local lights. Left in the fight: studio ~13-15
  (engine draws ~6, light sampling ~1.5, client DLL ~5), world 4, brush 3.8, temp entities ~4.5,
  prediction ~4, sound ~4.
- 2026-11-19 (night): **Chrome on the GE**: one chrome mesh (gun parts, gloves, grunt goggles;
  chrome textures are also flat shaded) sent its whole submodel through the CPU path, 7-19
  submodels a frame in the fight including the view model. The skin pass now generates chrome
  texcoords from the skinned normals (texture matrix per batch, one view direction per batch) and
  flat shading reads the light ramp at a fixed point: view model 1.4 -> 0.5 ms, StudioDrawPoints
  ~6.5 -> ~4.5 ms. **Player traces cull brush entities** by the box HLDS links them with (origin +
  mins/maxs): a trace ~100 -> ~50 us, prediction ~2.5 -> ~1.9 ms per frame. **Temp entity PVS
  clusters are kept** while the box doesn't move (~70% of shells/gibs lie still): ~6 us -> ~1 us a
  test on a hit. Client DLL (hlsdk `psp-hl`, commit `psp: client: reuse the bones of unchanged
  models`): bone setups with the same inputs as the entity's last one (~20%, corpses) copy the
  cached bones, ~101 -> ~83 us per model. Each change was checked with a temporary recompute
  against the old path (0 differences). Measured and left alone: func_water is ~330 visible
  64-unit polygons (~1.7 us warp + ~2.4 us copy to the list each; none culled), studio bbox
  culling ~5-8 us a model, the mixer loops are ~25 cycles per sample and channel already.
  **Sound**: CL_ExtraUpdate topped the mix up three times a frame, ~5 paint calls a frame with a
  ~70 us setup per channel and call; extra updates are skipped while half the mixahead is left
  (1.3 calls a frame, mixing ~4.5 -> ~3 ms). With the profiler timers compiled out the firefight
  now runs at **25-30 fps** (~37 ms a frame; the timers add ~15%). World in the fight: BSP walk
  1.4, texture chains 1.9, lightmaps 0.9 ms. Tried and dropped: the child bone matrices on the
  VFPU (the whole bone loop is ~0.7 ms a frame, saved ~0.15). Uncached display list stores are
  faster than cached ones (306 vs 488 us per 64 KB, line fills), so the list stays uncached.
- 2026-11-20: **Network yield** 1 ms -> 200 us a frame: the stack's threads need ~0.6 ms of it in
  a firefight, the rest was idle (same packets per frame). Host frame outside the client: events
  (net yield, debug console, pad) ~0.8 ms, everything else < 0.1 ms. Note: a push with
  `dbgcon.py update` once came back at the menu without the debug console answering;
  relaunching from the XMB fixed it.
- 2026-11-20 (later): **Benchmark**: `timedemo` of a recorded firefight is repeatable to ~2%
  (`tools/dbg/timedemo.sh`, demo `fight1` on the stick; it includes ~8 ms a frame of demo reads
  from the stick, constant between builds). With it: the engine at `-O2` instead of `-Ofast`
  (540 KB smaller) made no difference, so code size isn't the lever. **Sky test** answers are
  also kept per 16 unit map cell (shells and gibs land near each other): sky traces 0.8 -> 0.4 ms.
  **GE skin blocks** are checked once per texture and frame (~220 meshes share ~40 textures):
  0.7 -> 0.4 ms. Client DLL (`client: psp: save the bones only for draws that set up a parent`):
  0.5 ms -> ~0. Measured and left alone: the studio bbox test's ~10 us a model are cache misses on
  model data bone setup reads anyway; batching each water surface into one indexed draw saved
  nothing (the cost is the per-vertex warp and walking the polygons, not draw commands); temp
  entities in a long fight are ~200-260 blood drip sprites (GoldSrc spawns 5-32 per hit, 1-3 s
  life), ~3.5-4.5 ms a frame of client loop work dominated by cache misses on the ~3 KB structs;
  the mixer is all 16-bit mono (half same rate, half resampled), ~35 cycles per sample and
  channel, ~3 ms at 30 channels: a VFPU version could save ~1 ms in heavy fights. The stick's
  `valve/gameinfo.txt` (generated by an older build) sets `max_tempents 500`; the PSP default is
  300 (deleting the file regenerates it).
- 2026-11-20 (evening): **Measuring.** Each TEMP profiler timer is a ~0.6 us syscall: with all
  sub-timers compiled out the timedemo goes 16.3 -> 17.5 fps. The profiler's 5 s report wrote
  three lines to `watchdog.log` (~130 ms per stick append): a ~0.35 s hitch every 5 s, now sent
  over the debug console instead. The timedemo clock starts at the demo's second frame, so it
  includes the level load (resource list + server info, ~20% of the run): fine for A/B, but
  gameplay fps is higher than it reports, and the menu stays drawn under a demo started from it.
  Ablations (`r_abl` bits, timedemo ms/frame saved): all studio models 14.4, studio draw points
  8.8, temp entity update 3.4 + their entities in the render list 9.1 (sprites themselves 1.6:
  the rest are studio temp entities, ~25 MP5 shells at ~200 us each), world 4.9, brush entities
  4.5, model lighting 3.1, mixing 0.7. Drawing every model twice in a row (cache warm) makes the
  second draw only ~20% cheaper; sorting opaque entities by model gained nothing. A stage
  sampler (TEMP `psp_samples start` / `psp_samples`: a thread counts the main thread's stage
  stack every ~1 ms, no timers in the measured code) showed the same spread: studio ~18% of
  the frame, prediction ~6.5%, world ~7.5%, brush ~6%, sound channel loop ~4.4%. A PSP froze
  during the first timedemo after adding per-bone and mixer stage marks (watchdog silent, then
  no ping): cause not found, the stage stack writes are now bounds checked against negative
  depths as well.
- 2026-11-20 (night): **Performance target set** (see the section at the top: under 60 fps is a
  bug, ~100 fps in the fight1 scene). The two PSP power-offs during timedemos were most likely
  the battery (15 years old, loose charger, found at 30% after the second), not the code.
  `r_studio_precull` (commit `054d4177`) culls studio models before the client renderer: client
  bbox calls 60-96 -> ~40 a frame, fps within noise. Tried and reverted: a cache of the floor
  light trace per model position (traces 15-22 -> 1-7 a frame, no fps change). Floor of the
  timedemo with all 3D work skipped (`r_abl 252`): 37.6 fps, but ~6 s of the 14 s are the level
  load, so ~15 ms a frame, of which ~7.5 ms are timedemo/debug artifacts (other threads: the
  debug console ~3.7 ms, demo reads from the stick ~2.4 ms, the menu under the demo ~1.5 ms).
  The network yield length (20 vs 200 us) changes nothing. CPU path for all studio models
  (`r_studio_ge 0`): 4.5 ms a frame slower. Water: 328 polygons, 1330 vertices a frame.
- 2026-11-20 (night, later): **Where a model's time goes** (engine renderer, fight1, per draw):
  soldier ~650 us = transform+cull 20, animation decode 114, bone matrix loop 74 (~2.5 us per
  bone for ~250 scalar FPU operations), save bones/attachments/events 56, lighting 38, GE
  output 150. A 1-bone prop costs 3-6 us per stage when five of the same model are drawn in a
  row and 14-20 us when it's drawn once: props and shells are dominated by cache misses (cold
  model data and code, ~0.3-0.4 us each), soldiers by scalar FPU arithmetic. Done: VFPU
  sin/cos/slerp in the engine (`1c6ed0c0`: soldier bones ~400 -> ~250 us), the engine studio
  renderer as the PSP default (`fc439acf`, now faster than the client DLL's). Tried and
  reverted: a cache of decoded animation frames (768 KB, soldier bones 252 -> 231 us, no fps
  change: the decode isn't the cost), the floor light trace cache, water batching. The debug
  console restart now leaves Wi-Fi first (`d536d059`) and the listener follows the PSP to a
  new address (`691f1ae9`). fight1 in game: 25.9 fps, 1% low 14.5.
  Next, by expected gain: the bone matrix pipeline on the VFPU; a rigid-model path (props,
  shells, gibs: cached pose and light, models drawn grouped so their data stays in the cache);
  then a PSP model format generated offline (reduced bones, pre-baked quantized animation, GE
  command lists), which removes both the arithmetic and most of the scattered data.
- 2026-11-20 (night, later still): Bone matrices on the VFPU (`67cf0eac`: a 3x4 concat with
  `vmmul`, self-tested against the C version on first use; without the distort/hologram
  effects the light transforms are a copy of the bone transforms): soldier matrix loop 74 ->
  39 us. **Static water** (`b58bddfb`, `r_water_static 1`): water surfaces are built once into
  GE triangle lists with a scrolling texture instead of the warp; only polygons that need
  clipping are still warped (fight1: ~310 of ~328 a frame from the lists), 26.3 -> 26.65 fps.
  Pitfall found on the way: a cvar registered lazily behind its own `value` check never gets
  registered, so setting it does nothing and an A/B measures the same code twice. Register
  cvars in an init or new-map hook. fight1 in game: 26.65 fps.
- 2026-11-20 (late night): Tried and reverted: **bone LOD** (distant models reuse their last
  bone setup for 1/20-1/10 s, through one old-to-new pose transform when they moved or turned).
  ~14 of ~37 bone setups a frame were reused in fight1, fps unchanged (26.7 vs 26.7): the reused
  ones are cheap models (shells, gibs, far props), and the expensive soldiers are close or
  changing sequences. At 26 fps a 1/20 s period can only skip every other frame anyway. Fresh
  profile (ms per in-game frame): studio models and other render work not split into stages
  ~10, world ~3.7, prediction ~3.8, sound mixing ~2.5 (costs the same per second at any fps:
  ~0.65 ms a frame at 100 fps), demo reads ~2.7 and the debug console ~2.2 (timedemo/debug only).
  The level load's resource list and server data are ~22% of a sampled timedemo, so read
  sampled profiles net of them.
- 2026-11-21: **Screen-size cull** (`r_studio_minpixels 2`): studio models whose bounding radius
  is under 2 pixels on screen are skipped in the pre-cull. Per-model profile before it (fight1,
  per frame): ~23 brass shells 3.8 ms (~170 us each for 20 triangles), 8 soldiers 3.7 ms,
  ~10 static props 3.5 ms (300-400 us each: light 40-145 us, GE output 95-165 us). With it the
  shells drop to ~0.15 ms: 27.0 -> 28.9 fps. Next: the props (static, so their bones and light
  could be kept between frames) and the per-draw GE output cost.
- 2026-11-21: `r_dynamic 0` by default on the PSP (`4993bc24`: no lightmap updates or model
  lights for muzzle flashes, 28.85 -> 29.4 fps), entity lights folded into the GE model light
  (`48bc9bce`: 1% low 14.5 -> 15.1), HOME quits through the system dialog (`2266b58d`).
  Static props measured by skipping them (TEMP `r_abl 2048`): ~2.5 ms a frame (29.35 -> 31.65
  fps without them). Keeping their bones and light between frames (`r_studio_propcache`) saves
  only ~0.3 ms of it, so most of a prop's cost is the per-draw path (setup, GE output). Next
  for props: a persistent GE command list per static prop, replayed with only the view
  matrix changing. Prediction runs ~1.5 player moves a frame (~37 physents each, out-of-reach
  ones already skipped): nothing to cut there without touching the movement code. Tried and
  reverted: saving bone names without string copies (no gain).
- 2026-11-21 (later): **Temp entity cap** (`f7509b73`, `cl_tents_cap 32`): a firefight kept
  150-300 temp entities alive (blood drips, shells) that the client DLL walks every frame.
  fight1 29.4 -> 33.6 fps, 1% low 15.8 -> 17.5 (cap 16: another ~0.4 fps, kept at 32 so
  explosions and muzzle flashes still get slots). Measured and left for now (TEMP `r_abl`,
  fight1 with the cap): ~140 bullet impact traces a frame from client events cost ~nothing
  (world-only traces: no change; skipping the traces saves only what their effects cost),
  impact particles ~0.35 ms, bullet decals ~0.35 ms, the impact sound's texture lookup ~0.
  The menu update under a timedemo costs nothing (its samples were the level load). The GPU
  wait at the end of a frame is 0.2%: the GE overlaps the CPU, everything is CPU bound.
  Fresh sampled profile, ms per in-game frame at ~34 fps: render work not split into stages
  (mostly studio models) ~5.4, world ~3.1, prediction ~2.9, brush entities ~2, mixing ~1.7.
  **The sampler overcounts blocking calls**: it put ~3 ms a frame in the net yield, but the
  threads' own run clocks (TEMP `psp_threads`, `sceKernelReferThreadStatus` of every thread
  over a fight1 timedemo, 25 s) show all Wi-Fi and network threads together at ~195 ms in
  25 s (~0.25 ms a frame), and a direct timer shows the 200 us yield takes ~0.45 ms a frame
  (wake-up latency). So the sampler's numbers for the debug console and demo reads (both
  blocking) are likely too high as well; time blocking work with timers or thread clocks.
  Without rendering a frame is ~8 ms (prediction, parsing, the client DLL's frame work,
  mixing). 100 fps still needs rendering at ~2 ms against ~17 ms now, and 60 fps ~8-9 ms:
  that needs the PSP model format (baked bones and animation, GE command lists) and world
  display lists, not more small cuts.
- 2026-11-21 (later still): **Exact stage profile** (TEMP `psp_stagetime`: on every stage
  change the main thread reads the clock and adds the time since the last change to the stage
  it was in; armed, it covers the in-game frames of the next timedemo). Checks: the stages sum
  to the wall time, the main thread's own run clock is 31.7 of 32.6 ms a frame (the rest is
  the net yield and higher priority threads), 2511 clock reads a frame at 0.77 us = 1.9 ms of
  overhead, subtracted below by each stage's read count. pspsdk's gprof (`libpspprof`) was
  not used: its 1 ms timer credits the function entered last, not the running code, and
  `-pg` adds a call with a divide to every function call. fight1, ms per in-game frame
  (~30.5 net, 33.8 fps untimed):

  | Part | ms | Sampler said |
  |---|---|---|
  | Render work outside marked stages (studio model setup, bones, lighting) | 6.7 | ~5.4 |
  | Prediction (c_predict + CL_RedoPrediction, traces, pmove) | 5.0 | ~2.9 |
  | World | 4.0 | ~3.1 |
  | Network message parsing (svc 41 packet entities ~1.8) | 2.75 | |
  | Brush entities | 2.7 | ~2 |
  | Mixing | 2.5 | ~1.7 |
  | Studio GE output (meshes, skin/bone/light blocks) | 2.0 | |
  | Entity and temp entity emit | 1.75 | |
  | HUD, console, 2D | 0.75 | |
  | Effects, sprites | 0.5 | |
  | Net yield (Wi-Fi threads included) | 0.46 | ~3 |
  | View model | 0.3 | |

  Without rendering that is ~13.5 ms a frame (prediction, parsing, emit, mixing), so both
  halves need cuts: rendering ~17 -> ~3-5 ms and the rest ~13.5 -> ~11 for 60 fps.
- 2026-11-21 (night): **Prediction** (user decision: float math is fine in prediction, small
  errors are ok). The client's movement code spent ~250 us per move, mostly software doubles:
  `sin`/`cos` of a double ~23 us each (six per `AngleVectors`), `sqrt` ~8 us, against 0.2-0.7 us
  for the float versions (TEMP `psp_mathbench`). The game libraries now build with
  `-fsingle-precision-constant` and `<tgmath.h>` for C (hlsdk `7a1818c4`): movement ~250 -> ~70 us
  a move, prediction 5.0 -> 3.5 ms a frame, fight1 ~1.4 ms a frame faster. What's left
  (exact stages, ms a frame): engine traces and position tests ~1.7 (~77 us each, no doubles in
  them), client movement ~0.6, player state copies ~0.4 (a `local_state_t` with its 64 weapons
  is copied for every move), the prediction loop ~0.5. **The timedemo overstates prediction**:
  fight1 was recorded at ~7-10 fps, so its commands are 100-150 ms long and each runs as 3-4
  moves of up to 50 ms (~8 moves a frame). Playing at 60 fps a command is ~16 ms, one move,
  so about half the moves per second. A demo recorded at the current frame rate would measure
  prediction closer to real play. Note: `docker-build.sh hlsdk` can fail with
  `psp/exports.c: No such file`: client and server both generate and delete that file and race
  under `make -j`; a plain `make` works.
  Then (`be055ae1`): `PM_TestPlayerPosition` traces only when the point test hits something
  (pm_shared reads that trace only when the player is stuck), and client prediction keeps the
  physents' link boxes in one small array while it runs its commands, so each trace's broad
  phase no longer reads two cache lines of every physent. Traces 0.49 -> 0.38, position tests
  0.61 -> 0.24 ms a frame. Left alone: the per-move `local_state_t` copy (~0.4 ms; the client
  reads back part of the weapon data with `-=`, so it has to be copied). Prediction ~5.0 ->
  ~3.0 ms a frame in fight1, which is now 35.6 fps (1% low 18.8; it was 33.6 before the float
  math).
- 2026-11-21 (night, later): **Prediction, all of it** (exact stages, fight1, ms a frame, net of
  timer overhead): it was 2.9 after the float math, made of client movement 0.52, traces 0.52
  (0.17 world hull, the rest the loop that rejects ~36 out-of-reach physents a trace), state
  copies 0.52, the prediction functions' own code 0.51, position tests 0.23, contents 0.22,
  footstep texture traces 0.16, setup and hull lookups ~0.2. Done: the reach cache keeps one box
  per physent and each trace computes its swept box once (`a5056aa8`), the cache also lists the
  physents that can have contents, the footstep texture is reused while the player stays within
  4 units on the same ground, the per-move state copy stops at the highest weapon slot ever
  used and the split temporary isn't cleared (`cc19b674`). Prediction 2.9 -> 1.7 ms a frame:
  client movement ~0.48 (~60 us a move, no doubles left in it), world hull ~0.2, traces' own
  code ~0.3, position tests ~0.15, contents ~0.12, the prediction functions ~0.28, setup and
  copies ~0.15. fight1 37.0 fps, 1% low 19.5.
- 2026-11-21 (early morning): **Software doubles outside prediction, clipping, pre-cull.**
  A count of `jal __*df*` calls per function in the engine ELF found the remaining hot
  doubles: `DEG2RAD`/`RAD2DEG` cast to double (every `AngleVectors`, entity transform and
  interpolation) and the delta decoder compared each field's multipliers with `1.0` as doubles
  (`cc6d3abe`: both float now, decoding math unchanged; no timedemo change, the demo skips
  entity interpolation). The mixer's per channel bookkeeping was ~60 double calls (~30 us) per
  channel and paint call; it steps the position in 32.32 fixed point now (`f9ff9c91`): channel
  mixing 2.26 -> 1.58 ms a frame. What's left there is the per sample loops (~1.45 ms for
  ~17,400 channel-samples a frame, nearly all 8-bit mono, ~28 cycles each): a cap on mixed
  channels (~28 at once in a firefight) or table lookups instead of multiplies would be next.
  **World clipping** (`8e5e4e6d`): the CPU clipped polygons against the view frustum, ~65 a
  frame in fight1, but the GE only drops primitives that leave its 4096 pixel guard band
  (~2 a frame do). The clip planes sit inside the guard band now (6x / 12x the half view), and
  each surface's box is tested once against them, so its passes skip the per vertex test
  (~800 of ~815 polygon draws a frame): lightmap pass 0.88 -> 0.50 ms, water 0.74 -> 0.49 (more
  static lists), fight1 37.8 -> 38.9 fps. Needs a look on the screen for missing polygons near
  the camera. Studio pre-cull in one pass per draw list (`06bcb12c`): ~+0.2 fps.
  **Measuring pitfall:** the stage timer showed the pre-cull at ~17 us a call cold against ~3 us
  in a loop and the batched pass saving 0.66 ms, but an A/B timedemo showed ~0.15 ms: the
  timer's own ticks evict cache lines around tiny functions. A/B small changes with timedemos.
  Fresh split of the studio work (fight1, ms a frame, ~12 models past the cull): bone setup
  1.74, GE output ~2.6 (meshes, skin/bone/light blocks), lighting ~0.55, save bones 0.39, bbox
  0.35, header 0.2. Grunts are ~4 of it (~8 a frame, ~510 us each). The world texture chains
  are ~1.7 ms for ~350 surfaces (~5 us each, ~0.2 ms of it the draws): cache misses on the
  surface structs, a display list per visible area is still the way to cut it.
- 2026-11-21 (morning): **Memory costs measured, world and studio per item costs.**
  A one-shot benchmark in game: a cache miss on a read is ~0.2 us (~66 cycles, random lines in
  1 MB), a write that misses ~0.32 us (the dirty line goes back too), an uncached store ~25 ns,
  and the GE drawing the world slows CPU misses by only ~10%. Everything below is "many small
  items at ~1-5 us each", mostly misses on scattered structs, not one hot spot.
  World (fight1, ms a frame): node walk ~1.3 (~630 nodes at ~1 us, most of it the frustum box
  tests, plus ~410 surfaces that pass at ~1.4 us), texture chains ~1.65 for ~350 surfaces
  (~3 us each: draw 0.84, texture animation check 0.61, lightmap chain 0.57, box test 0.48,
  bind 0.36), lightmap pass ~0.5, sky clipping ~0.3. No surface is ever back face culled
  in the walk: a node's own surfaces come before its back side, so the ones facing away aren't
  marked yet and the visframe check drops them. Tried and dropped: the walk's surface marks in
  their own array (skips touching ~460 rejected msurface_t a frame, no fps change).
  `GU_ClipBoxInside` on the VFPU (`d7868af8`): ~0.2 us a box warm, world chains 1.77 ->
  1.65 ms, +0.2-0.3 fps against the scalar version in the same build. Sky polygons with all
  vertices on one face skip the clipping (`c3bd6b9b`, same bounds, checked for a whole run):
  ~70% of ~29 a frame, ~0.07 ms. The node walk's side plane tests on the VFPU (checked, same
  results) gave no fps change in a same build A/B: dropped. **Builds differ by up to
  ~0.5-1 fps with no related change** (39.3 one build, 38.3 the next; code layout and the
  16 KB caches): compare changes only with a switch inside one build.
  Studio GE path (~13 models, ~170 meshes a frame): ~12.7 us a mesh (skin block lookup ~3,
  light block ~1.4, bone upload and calls ~4, the loop ~5), ~31 us a body part before the
  mesh loop. Next steps that can still give whole milliseconds, all restructuring: the world
  as prebuilt GE blocks per node side (static surfaces only, dlights/lightstyles/decals on the
  old path; ~1.3 ms), or compact per surface draw records in one cache line (~1.2 ms); fewer
  meshes per model (texture atlas per model, palettes are the problem); half rate animation
  for distant models (fidelity, ~0.5 ms).
- 2026-11-21 (afternoon): **The GE became the limit; deferred GE wait + studio texture atlas
  (committed later: `17d26a33`, `9f972138`; the to-do list below is done up to (3)).** fight1 breakdown before
  (26 ms a frame, 38.5 fps): SCR_UpdateScreen 17.1 (studio 8.0 for 19 models, world 3.9,
  ~5.2 not split yet: brush models, effects, HUD, view model), CL_ReadPackets 2.6, sound 2.0,
  CL_EmitEntities 1.8, CL_Move 1.2, prediction 0.7.
  **Finding:** `R_EndFrame` waited for the GE (`sceGuSync`) at the end of every frame, so the
  GE sat idle during the ~9 ms of game code and had only the ~17 ms of rendering to draw a
  frame. Its work per frame is about that long now: the atlas cut studio CPU by 1.1-1.2 ms but
  the CPU then waited 0.6-0.9 ms for the GE (TEMP `gpu_wait`, PROF3 slot 190) and fps didn't
  move. CPU render savings only count while the GE has headroom.
  **Deferred GE wait** (`ref/gu/gu_rmain.c`): `R_EndFrame` only does `sceGuFinish`; the new
  `R_WaitFrame` (GE sync, swap, vertex ring reset, `extGuStart`) runs at `R_BeginFrame` and
  before anything that frees or rewrites memory the GE may still read: `Mod_ProcessRenderData`,
  `R_NewMap`, `Mod_StudioLoadTextures`/`Unload`, `GL_FreeTexture`, `GU_UpdateTextureRect`,
  `VID_ScreenShot`, `GU_Shutdown`. TEMP switch `gu_deferred_sync` (1), TEMP warning
  "GU: N command words between frames" if something emits GU commands while no list is open
  (none seen in fight1). Frame shows ~9 ms later (one frame of extra latency).
  **Studio texture atlas** (`ref/gu/gu_studio.c`, "STUDIO TEXTURE ATLAS", cvar
  `r_studio_atlas` 1, built at model load): plain textures of a model (not masked, additive,
  chrome, flat shade, fullbright, remap, nomips) go into 8-bit pages (skyline packer on the
  16 px grid, up to 512x512, median cut palette per page = fidelity loss), the GE meshes of a
  submodel in a page are one merged batch list per skin family (`R_StudioGEGetMerge`, atlas
  UVs in the vertices, skin block binds the page). Memory: `GL_CreateAtlasPage` stores only
  the used rows of each mip level (`gl_texture_t.rows`, `GL_TextureRows`), and each original
  texture becomes an alias of its slot (`GL_AliasTexture`: base level only, `stride` = page
  width, own pixels and palette freed), so the CPU path and single meshes still work
  (wrapping included, but without mips). Per-mesh GE batches are built lazily
  (`R_StudioGEMeshBatches`) so merged meshes don't keep a second copy. Pages: ~1.8 MB for
  1.6 MB of textures on fight1's map; heap in game 29.0 MB without atlases, 29.1-29.3 with.
  The first version (pow2 pages, originals kept) cost +2.5 MB and ran out of memory on the
  4th map load. Results (same build, fight1): old wait + no atlas 37.6, deferred 38.2,
  deferred + atlas 39.1-39.6 fps; GE meshes a frame ~160 -> ~25 (+ merged batches).
  **To do next:** (1) the user hasn't checked the atlas on screen yet: model textures (palette
  banding, seams/bleeding at slot edges, distant models), no flicker or tearing from the
  deferred wait, map changes and the menu. (2) Commit: the working tree also holds older TEMP
  instrumentation in the same files and `stage_clean.py` mangles these files (it dropped real
  lines like `R_DrawWorld()`); stage by hand (`git add -p`) or apply
  `tools/dbg/atlas_defer_wip.patch` (untracked: diff of the 7 ref/gu files against HEAD,
  includes the old TEMP code) selectively; build the staged tree with `verify_staged.sh`.
  Probably two commits: deferred wait, then atlas. Remove the TEMP `ATLAS`/`itemkb` log, keep
  or drop `gu_deferred_sync`. (3) With the GE no longer waited on, CPU savings count again:
  split the ~5.2 ms of unattributed rendering, then the world restructuring above.
  (4) Watch the GE budget: it has ~25 ms now instead of ~17, but heavier GE work (more
  passes, unswizzled textures) can make it the limit again; `gpu_wait` shows it.
- 2026-11-21 (evening): **Render time split, brush models grouped.** The user checked the
  atlas and the deferred GE wait on screen (fine). Committed by hand from the mixed working
  tree, in order: deferred GE wait (`17d26a33`, without the `gu_deferred_sync` switch),
  upload scratch buffers from the P5 RAM (`43c1124a`, older uncommitted work the atlas
  needs), studio atlas (`9f972138`, the load log is now a `Con_Reportf`), static brush model
  grouping (`66e0c2ec`). Method that works: list `git diff -U0` hunks, apply the chosen ones
  to the index with `git apply --cached --unidiff-zero` (recompute each hunk's `+` start from
  the selected hunks only, or insertions land on the wrong lines), then fix the mixed hunks on
  the staged blob (`git show :file`, `git hash-object -w`, `git update-index --cacheinfo`).
  Some working tree hunks are older text that HEAD has since cleaned up (comments,
  `R_StaticWaterClear` prototype, `r_studio_ge`): leave those out.
  **Render breakdown** (fight1 timedemo, `psp_stagetime`, exclusive stage times, ms a frame,
  16.9 before the grouping): studio models 7.7 (bone setup 1.8, mesh submit 1.7, client DLL
  glue between the engine callbacks ~0.8 over ~20 models, prop cache render 0.6, dynamic light
  0.5, bbox 0.4, bone save 0.4), world 3.7 (chains 1.5, node walk 1.3, lightmaps 0.5),
  **brush models 2.9**, entity loops and glue 0.7, 2D (HUD 0.24, console 0.13) 0.5,
  effects/sprites/tris 0.5, frame setup and precull 0.5, view model 0.4 (its bones are set up
  twice: once for the view model events in `R_RunViewmodelEvents`, ~0.11 ms).
  **Brush models:** ~17 drawn a frame, all but 2 alpha-tested func_walls at the world origin
  (rendermode 4, 6-10 surfaces, ~3 visible), ~170 us each, nearly all fixed cost (matrix and
  model frustum ~19 us, own lightmap/fullbright/detail passes ~24, cull and sort ~27, restore
  ~10). Now the ones at the origin, unrotated, normal or alpha test, are drawn together
  (`R_StaticBrushModel`, `R_DrawStaticBrushGroup`, `R_DrawStaticBrushModels`): state and
  passes once, no matrix. 2.9 -> 1.6 ms; same build A/B 39.6 -> 41.6 fps (TEMP switch
  `r_abl 8388608` = old path). The user checked the walls on screen: fine. What's left
  there: cull and sort ~35 us a model (`R_CullSurface` misses on ~10 surfaces, dlight push).
  Note: the demo load once ran out of memory (256 KB TGA in `img_tga.c`) after a long
  session with many map loads; a restart fixed it. Watch for heap fragmentation from the
  atlas pages across map changes.
  **Next:** studio models stay the biggest bucket (bone setup and the client DLL glue);
  the world restructuring above (~1.3 ms); the view model's double bone setup (~0.1 ms).
- 2026-11-21 (night): **Props from recorded GE commands.** Skipping all small models
  (TEMP `r_abl 2048`, <= 2 bones) in fight1: 40.75 -> 44.95 fps, so they were ~2.3 ms a
  frame, ~150 us each even on a prop cache hit (cache misses all along the studio path).
  Now a prop the cache hits is recorded once (`52ff7a17`, `r_studio_proplist`): bones
  relative to its origin, its own ramp and light blocks, calls of the persistent skin
  blocks and batches; later frames test its box, send a view matrix with the origin in
  the translation and call it, ~30 us (checks ~12 of cache misses, emit ~14). The prop
  cache also takes sequences that don't play (`caccbf20`: shells, `w_357`), and
  MOVETYPE_STEP items that don't move. Same build A/B: 40.5 -> 41.0 fps (~5 props a frame
  on the fast path in the demo); the cache extension ~+0.3 fps more. The user checked the
  props on screen: fine. Note: the "studio" exclusive time (~0.8 ms) isn't client DLL
  code as the last entry says: the engine renderer is the PSP default. Most likely it is
  the stage timer's own ticks and the TEMP per-model timers between the stages (not
  measured).
  Left out of the fast path: moving props (shells in flight), chrome skins (`w_crossbow`:
  the chrome matrix follows the view), animated 1-bone models (`dirtycloths.mdl`, ~0.35 ms,
  ~120 us of it lighting), a light expiry every 0.25 s per prop (2 slow frames each).
  Still the biggest: grunts, ~0.5-0.65 ms each (bones ~150 us, GE output ~230 us).
  **Lazy bone save** (`afc68a32`): R_StudioSaveBones only keeps a pointer, the names and
  matrices are copied when a merge reads them. Same build A/B: 41.35 -> 42.3 fps. Not yet
  seen on screen with a merged model (a player's weapon on the test server).
  **The user doesn't want animation rate LOD** (bones every other frame for distant
  models): it makes the scene look low fps. Keep full rate poses.
  `sm_render` split (stage timer, ~12 models, ~23 body parts, ~3.1 ms with the timer's
  overhead): merged atlas draws 0.61 (27 us a group), submit loop glue 0.67 (view matrix,
  ramp, state, restore: 29 us a body part), per mesh draws 0.34 (14 us), render glue 0.47
  (~40 us a model), pre (GE model, merge lookup, batches, flags) 0.5, light loop 0.2. About
  150 us a model is set up around the GE commands, per body part again: candidates are
  one view matrix/ramp/restore per model instead of per body part, and the batched
  renderer of the plan above.
  **Bone setup, measured in game** (TEMP `psp_bonebench`: the last soldier drawn, 50 runs
  warm): it is FPU latency bound, not cache bound (cold only ~20% slower). Soldier, 31 bones,
  one blend: ~100 us = decode ~50 (channel decode ~1.5 us a bone, ~2 cycles per instruction,
  already tight code), matrices ~18, light copy 5, the rest; a second blend or a sequence
  change in progress adds a whole decode pass and an 11 us slerp. Done: bone matrix in
  locals, slerp by the dot sign, angle interpolation for small keyframe steps (`d3032a77`,
  41.77 -> 42.0 fps), quaternions 4 bones at a time on the VFPU (`0246fae9`: 15 -> 3.7 us
  a pass, exact, below the timedemo noise). What's left would need fewer decodes (a per
  entity cache of the decoded keyframe pair, which changes only when the integer frame
  does) rather than faster ones.
- 2026-11-21 (late night): **Whole frame budget, by switching parts off** (fight1 timedemo,
  one run each, TEMP `r_abl` bits): all on 42.8 fps (23.4 ms); studio models off 58.7
  (17.0: studio 6.4 ms); also world and brush models off 87.6 (11.4: 5.6 ms); also
  sprites, temp entity update, mixing off 107.9 (9.3 ms). That floor is nearly the whole
  100 fps budget: prediction ~3.0 ms (two player move runs a frame), packet parsing 2.4,
  render work that is left (translucent effects, view model, HUD, setup) 2.1, entity list
  1.2, the network yield 1.0, sound 0.5. The yield (`net_psp_yield`, TEMP, 1000 us of
  sceKernelDelayThread per frame for the network threads): 100 us gives 107.8 -> 117.4 fps
  on the floor; 0 starves the network threads (debug console commands get lost). 100 still
  needs a check in multiplayer. `cl_predict 0` changes nothing in a timedemo.
  Correction: the committed yield is 200 us; the TEMP cvar had overridden it with 1000, so
  the floor above is ~0.8 ms too high.
- 2026-11-22: **Floor work** (fight1, all 3D content off = `r_abl 252`). The timedemo ran ~8
  player moves a frame: after every packet the whole unacknowledged window (~280 ms of
  commands in fight1) was simulated again, and the recorded newest command (~160 ms, 4
  moves) every frame. Prediction reuse when the server agrees with it (`0193bc4a`): all on
  42.8 -> 44.5 fps, the redo is left for damage punches and the like. Floor now 129.5 fps
  (7.7 ms), all on ~45 (22 ms): the 3D content costs ~14.5 ms, 100 fps leaves 2.3 ms for it.
  Note the timedemo has a packet in ~90% of its frames (recorded at ~40 fps); at 100 fps in
  real play only every 3rd-5th frame gets one, so parsing and the redo count 3-4x more
  there than in a game. What is left of the floor is spread thin: entity state copies into
  cl_entity_t ~5 us an entity (cache misses on two 340 byte structs, 0.49 ms), physents
  0.41, delta decode 0.64, the emit loop 1.2 (every frame), HUD 0.3, console 0.14,
  particles 0.15, beams 0.14, the newest player move ~0.5. Dropping the main thread below
  the network threads (instead of the yield) locks the game up: they busy-poll once they
  get the CPU, the map load stalled and the watchdog could not get through.
  World alone (`r_abl 236`): 3.7 ms = BSP walk 1.33, texture chains 1.51 (~350 surfaces,
  two passes each, ~4.3 us a surface), lightmaps 0.48, decals 0.19.
- 2026-11-22: **World surfaces** (fight1, `r_abl 236` = world only). Per frame the walk visits
  ~550 nodes, ~880 node surfaces, ~470 of them not marked by a visible leaf (the back faces
  too: a node's own surfaces are tested before its back side's leaves mark them, so the
  backface test never culls one), ~380 drawn. Switching parts off showed the cost is the
  cache misses on the scattered per surface structures (msurface_t, mextrasurf_t, texinfo,
  texture, polygon), not GE commands: the texture draw ~0.3 ms, the guard band box test
  0.29 (mostly reading `info`), the lightmap chain and pass ~0.6. Now each world surface has a
  32 byte copy (short box, vertices, texture, lightmap page, flags) that the leaves mark and
  the visible ones are chained through per texture and per lightmap page; random tiling
  textures get their frame at load, animated ones once per texture per frame. Dlit, decal,
  light style, fullbright/detail, water, conveyor surfaces still go through
  R_RenderBrushPoly (~10 a frame). Light style 0 arrives from the server after the
  lightmaps are built: every copy is marked stale then and redrawn the old way once, which
  updates its lightmap. The sky polygons (~30 a frame, ~10 us each cutting them at the box
  edges) only mark the sky as seen, and the box faces are drawn whole behind the world.
  World 3.7 -> 2.0 ms (walk 1.33 -> 1.07, chains 1.51 -> 0.35, lightmaps 0.48 -> 0.22),
  world only 83 -> 97 fps, all on ~45 -> ~48. Screenshots of the old and new path at the
  spawn, at the sky and at fresh decals: identical (only the fps counter, console text and
  the view model idle differ). 190 KB for blastcorpse1's 5987 surfaces.
- 2026-11-22: **BSP walk** (fight1, `r_abl 236`). Per frame: ~530 nodes in the PVS (~140
  leaves), ~220 children outside it, ~240 node and ~160 surface box tests, ~700 leaf marks.
  Nodes and leaves are copied in DFS order into 32 byte records (short box, plane type and
  distance, children, surface range, parent; leaf 0 is shared by all solid children),
  blastcorpse1: 4302 records, 6250 marks, ~150 KB. Node and surface visframes are 16 bit
  arrays of their own (refilled when they could wrap), so a child outside the PVS or a
  surface no visible leaf marked costs no record read. One VFPU test per box gives the
  frustum side planes it is behind or in front of and the clip planes (GU_ClipBoxInside) it
  is in front of; the clip planes are clip flags like the frustum ones, so a node inside the
  guard band spares its subtree the test (node boxes are grown at load to hold their children
  and surfaces). Pitfalls: reading the VFPU CC with `mfvc` right after `vcmp` gave stale
  bits (~10% wrong answers), the distances are stored with `sv.q` and their sign bits read
  instead (`mfv` of the 12 was slower); a check against the scalar tests found no mismatches.
  Walk 1.21 (old walk, same build) -> 0.92 ms; screenshots of both identical. Ablations of
  what is left: no surface culling 0.55, no leaf marks 0.64, neither 0.49 (the plane reads
  0.01, efrags 0.04); doing every box test twice costs +0.26.
- 2026-11-22: **Working tree cleanup.** HEAD couldn't play fight1 (out of memory loading the
  demo): memory and robustness work from earlier sessions had never been committed and sat in
  the working tree among the TEMP probes. Committed by theme (`23adbf2c`..`80e5b234`): entity
  array and packet ring kept between connections, server tables on the heap only for a local
  server, loopback buffers on first use and fresh sockets on a Wi-Fi retry, bzip2 buffers from
  the P5 RAM, HTTP connection/receive buffer limits, decoders that give up on a failed
  allocation, 64 KB file copy buffer and 300 temp entities, textures without data or memory
  no longer fatal, studio models skipped when the display list is nearly full, the timedemo's
  slow frame list, and particles with a float client time (bullet impact particles 0.175 ->
  0.13 ms a frame: each allocation did ~5 software double operations). Older text that HEAD
  had since cleaned up (comments, stick axes, the yield) was dropped. **The clean build runs
  fight1 at 54.3 fps all on; the probes cost ~2 ms a frame** (~48-50 with them): measure fps
  on a clean build, use the probes only for the split. The probes are back in the working
  tree on top (one `TEMP` per line or block, as before). Floor findings: physents built from
  the visent copy saved nothing (0.41 -> 0.39), processing the packet in reverse order (states
  still in cache) saved nothing (the cost is the ~3 KB cl_entity_t, ~15-25 lines an entity a
  pass), -O2 instead of -Ofast no better (floor 127.6 vs 129.0 fps), the timedemo's svc_tempentity
  is ~0.34 ms a frame (gunshot decals ~1 ms each: particles, decal, ricochet sound), an
  explosion sound loads from the stick mid fight (one ~78 ms hitch, by design: sounds load on
  first use to keep the heap free).
- 2026-11-22: **Clean floor/content split, keyframe cache, batching bound** (fight1).
  `r_drawworld` (`42ca6b89`) with `r_drawentities`, `r_drawviewmodel` and
  `r_draw{particles,beams,tracers}` splits the timedemo on a build without probes: all on
  53.5-54.0 fps (18.6 ms), all 3D off 139.2 (7.18 ms), world only 104.0 (world 2.43 ms),
  everything but entities 94.8 (10.55 ms: entities 8.05 ms), world off 61.5. At 100 fps the
  3D content has ~2.8 ms, against 11.4 ms now. Tried and reverted: a cache of each
  animation's decoded keyframe pair at an integer frame (2-way, 32 entries of 64 bones,
  48 KB): ~52% hits, but bone setup only 1.65 -> 1.61 ms (most lookups are small models; a
  hit saves ~5 us), fps unchanged (53.3 vs 53.75 all on, 60.7 vs 61.5 world off). The decode
  is not what bone setup costs: the per bone float work around it is. Batching bound
  (probe build, `r_abl 4` / `r_abl 1024`): studio models cost 6.6 ms a frame cold, a warm
  repeat of every draw 5.9 ms, so cache misses are ~10% of the studio cost.
- 2026-11-22: **Brush model surface cull; VFPU bone values tried** (fight1). The static brush
  models' pass (`bg_sort`, 0.62 ms a frame) was 0.47 ms of R_SortBrushModelSurfaces: ~177
  surfaces a frame through R_CullSurface (surface, texinfo, texture, plane, extents: ~2.6 us
  each, cache misses). A 32 byte copy of the plane and extents for the world BSP's brush
  models, water included, and the frustum planes the model's box is inside dropped per model
  (`c3d14579`): fight1 53.7-53.9 -> 54.7-54.9 fps on clean builds. Same surfaces and cull
  types. Bone math: per bone (hgrunt, 31 bones, warm) the decode of the keyframes is 0.46 us,
  the float values 0.36 us and the lerp/angle tail 0.52 us of 1.34 us. Tried and reverted:
  the values, lerp and angles on the VFPU, one bone at a time (channels 0-3 and 2-5 as two
  quads): exact, but slower (1.65 vs 1.3 us a bone): filling the aligned record of keys and
  controller values alone is 1.0 us, and the VFPU's latencies, ulv.q and reading the result
  back cost ~0.6 us. Four bones a pass would hide the latency, but the per bone gather costs
  as much as it saves. The bench's "getanim" figure included a calcrot loop (it's ~4 us).
- 2026-11-22 (evening): **Sound, water, brush models, instruction cache** (fight1, clean
  builds, A/B of 2-4 timedemo runs each). Mixing at 11 kHz (`c1e4bef8`, most HL sounds are
  11 kHz and mix at the unit rate; the 22 kHz ones lose their top octave): 54.6 -> 55.5.
  Static water whose box is inside the clip planes in one draw (`789a94b7`: the brush model
  water was ~100 us a surface of per polygon clip tests): 55.75 -> 56.8. Static brush model
  surfaces through the world's surface chains (`d35978a2`, ~55 of ~60 a frame, most of them
  kRenderTransAlpha func_walls) and dlights culled by the brush model's box (`dd97b2f2`):
  56.75 -> 57.1, screenshots identical. **The per model studio overhead is instruction
  cache misses**: `R_StudioCheckBBox` is 15-18 us cold, 3.5 us called again right away,
  16 us again after `sceKernelIcacheInvalidateAll` (only ~9 after a data cache flush).
  Cold/warm per phase, us a frame: header+transform 88/35, dynamic light 207/81, bbox
  125/31, light setup 56/43, GE output 814/498. The studio code a model can run is ~69 KB.
  Solid studio models in passes over the list (`487172ca`): 56.9 -> 57.9. Tried: `-Os` for
  everything (EBOOT 4.9 -> 3.8 MB) is slower, 57.5 -> 55.7 (loses inlining in hot loops);
  recorded props replayed in the precull pass: only ~4 a frame hit, the rest were tested
  twice, no gain. Bone setup itself is FPU bound (amortized over 30 bones), and a full
  pre-decode of the animations doesn't fit (hgrunt ~1.5 MB of quaternions). Mixing is still
  ~1 ms a frame at ~50 fps (26-28 channels, most through the pitched loop: 22 kHz sounds and
  random weapon pitch). A third pass for the light alone (bones and light restored
  per model) was no faster: 57.7 vs 58.0 (invalid: `r_studio_batch` was left at 0 in the
  config, see below).
- 2026-11-22 (late): **GE lighting for studio models** (`53253f1c`): the plan path lights
  with one GE directional light toward -lightvec and the global ambient (the ramp's colors
  edge on and facing the light) instead of drawing every batch a second time through the
  ramp texture: no ramp, no light block, half the draws, one skin block per mesh. The side
  away from the light stays at the edge on color (a bit lighter). 57.65 -> 60.1 fps clean,
  frames under 60 ~285 -> ~215. After it, the two pass studio batch gives nothing (60.0 vs
  60.25, three passes 60.5 vs 60.7): removed (`5bb434f7`). Batching the client's packet
  entities (DLL AddEntity, renderer lists, effects in three passes) was slower, 57.1 vs
  57.75. Pitfall: `FCVAR_ARCHIVE` cvars toggled for an A/B are saved to config.cfg on the
  next restart and carry over to every build after it. Clean split now (ms a frame): all
  16.6, entities ~6.9, floor 6.6, world 2.3, view model/particles/beams/tracers 1.05.
- 2026-11-22 (night): **Floor and studio leftovers** (fight1 clean A/B): 8 bit mono mixing
  with one multiply for both channels and the volumes in locals (`99711055`, 59.95 ->
  61.35); the floor light of a studio model kept per entity for 0.25 s while it stays within
  2 units (`a6cc3a30`, 60.6 -> 61.55: where the trace down finds no light direction four
  more traces build a gradient, an animated prop was ~120 us a frame); small rigid models
  (<= 2 bones) skipped under 6 pixels instead of 2 (`d3e1a637`, 60.9 -> 64.0: a shell goes
  at ~120 units, an item at ~400, players and monsters keep 2); the channel position to
  fixed point from the double's bits (`e3af08ef`, 63.95 -> 64.2); the view model's bones
  set up once a frame instead of twice (`b37b0ab8`, 64.1 -> 64.7). Sound in the fight:
  ~47 channels at once, mostly loud (a higher inaudible threshold drops few). Temp entity
  traces are for flying ones only (landed ones drop their collide flags). Studio GE output
  after the GE lighting, per frame: bone uploads ~0.25 ms (~3.5 us a batch), light setup
  ~0.15, skin blocks ~0.15, the rest of the plan loop ~0.4.
- 2026-11-22 (night, 2): **Caps** (fight1 clean A/B): decals from shots and blood capped at
  100 (`r_decals_max`, the map's own permanent decals on top; `0ed4523d`, 64.25 -> 65.2);
  only the 16 loudest sounds mixed, the others move on silently (`s_mixchannels`,
  `c66cb45c`, all 65.3, 24 65.8, 16 66.0, 12 66.2). Clean split at 66 fps (15.15 ms): the
  studio models the precull can drop are 4.1 ms (all culled: 90.4 fps), other entities 1.65,
  the rest 9.4: with no studio models at all the frame would still be 11 ms. Toggles:
  HUD ~0.1 ms, particles ~0.4, beams/tracers ~0.3, view model ~0.6 (drawn last, the studio
  code cold: drawing it right after the solid entities gave nothing). Tried and dropped:
  props that move (flying shells) drawn from commands recorded relative to the entity with
  its transform in the view matrix, chrome kept as recorded (+0.15 fps, not worth changing
  how every prop keeps its bones and light); temp entity collision traces (landed ones
  don't trace anyway). hgrunt has 2 blend sequences only for crouched shooting; player.mdl
  has 52, with ~70% of the bones identical in both blends (an exact saving for players).
- 2026-11-22 (night, 3): delta entities read only the sent fields over a copy of the old state
  (`0bb78023`, 65.95 -> 66.15). `#pragma GCC optimize( "Os" )` on gu_studio.c (icache): no
  change. **Media Engine** (`7889528f`): the second CPU (same clock, no VFPU, no syscalls,
  caches not coherent with the main CPU) runs engine code from main RAM, started from kernel
  mode via kuKernelCall with a reset handler at 0xbfc00000 (mcidclan's me-minimal-handler).
  Empty job round trip 15 us; as fast as the main CPU; ME polling its control block flat out
  (~600k uncached reads/s) cost the main CPU ~1.5 fps, one read per ~10 us costs nothing. The
  mixer's sample loops run there a frame behind (fight1 66.15 -> 66.35, and all channels mixed
  again: the 16 cap only applies without the ME; `s_mixme 0` mixes on the main CPU). While our
  code runs on the ME, Sony's ME codecs (sceMp3/sceAudiocodec) can't be used: MP3 music and
  Opus voice would be software decoders as ME jobs. The VME (reconfigurable DSP beside the ME,
  loaded by Sony's firmware) is undocumented. Next ME candidate: bone setup (~1.3 ms in fight1).
- 2026-11-22 (night, 4): sound back to 22 kHz with the ME mixing (`dfb3ccf2`, 66.4 -> 65.7: the
  main CPU's DSP, gain and transfer doubled), then those on the ME too (`df6a341f`, 65.65 ->
  65.95): the ME job adds the main CPU's raw/sentence buffers, runs the room DSP loops (their
  state and delay lines cache line aligned, their own random seed; presets and allocation stay
  on the main CPU), the gain and the clipping; the main CPU copies 16 bit samples to the DMA
  buffer. Left on the main CPU for sound: spatialization and the per-channel bookkeeping.
- 2026-11-23: ME jobs queue (`5331f815`, tickets, the mixer waits for its own) and studio bones
  on the ME (`9458e2db`, 65.8 -> 67.9 fps): before the world is drawn the main CPU gathers each
  unculled animated model's frames, blend weights, controller adjustments and transform, one ME
  job computes all their bones with plain float math (no VFPU there), and R_StudioSetupBones
  takes them if a key of the entity state, time and transform still matches. fight1: ~9 models
  a frame posted, ~7 used, no misses, no waits; within 0.08 units of the VFPU results.
  `r_studio_me 0` turns it off. Writeback-only instead of writeback-invalidate before a job:
  no difference, kept the invalidate (the mixer's DSP state is read back by the main CPU).
- 2026-11-23 (2): **World, brush models and whole studio models on the ME** (fight1, clean
  builds, 68.2 -> 80.0 fps). World walk, surface culls and the GE commands of both passes as an ME
  job (`de1a6eb9`, 68.2 -> 73.4): scalar box tests, called lists, the main CPU keeps the slow
  surfaces, the clipped polygons and the efrag leaves; ~1.15 ms on the ME, with the old order the
  main CPU waited 0.7 ms for it, so the view model (if nothing of it blends: its depth range is in
  front of everything) and props are drawn first. Static brush models the same way (`e3fd377e`,
  74.9). Solid models drawn from plans: cull, attachments and all GE commands on the ME, 36 us a
  model left on the main CPU (events, light, two calls) (`3602291d`, 77.8; hgrunt has smooth and
  flat shaded meshes: a list for each). Their bones are posted right after CL_EmitEntities for the
  models visible in the last frame: posted after the world they kept the main CPU waiting ~1 ms.
  The renderer is linked with local symbols: the engine calls it through a hook in me_psp.c.
  Pitfalls: a job struct the ME writes to must not share a cache line with anything the main CPU
  writes (the ME's write back put old values over the main CPU's: the ME hung after ~150 frames
  and everything ran on the main CPU, only visible as lower fps and the "ME: stopped answering"
  line); flushing the ME's whole cache after every model was slow; the ME can't read the system
  timer (0xbc600000) and its COP0 count stands still, so time jobs from the main CPU. Waits move:
  each saving on the main CPU showed up as a longer wait for the ME until the ME was faster too.
- 2026-11-23: **GE time** (fight1). Measured with the GE held by a jump to itself at the start
  of the list, released after sceGuFinish: ~9 ms a frame alone (world ~4, entities ~4), ~4 of
  them vertices and commands (a 32x32 scissor), ~5 fill; not sensitive to texture filter or lod
  bias. In a normal frame it starts ~2 ms after the list is opened and the main CPU waits only
  ~0.1-0.4 ms for it, but while it draws (during the next frame's floor too) it competes for the
  bus: the floor is ~2 ms slower than without drawing. 4 bones a skinned batch instead of 8
  (`37bcb018`): 9.0 -> 8.3 ms; 3 no better and more CPU. Lightmaps were in RAM, the VRAM (4 MB
  here) was full before they were built while 512 KB were kept for CPU skinned vertices
  (`63437061`, +1.5 fps). Front to back inside a texture: no difference. VRAM/RAM use in KB:
  lightmaps 288/16, world 1438/0, models 409/1941, sprites 349/895, HUD and menu 500/1215.
  Render split on the main CPU now, ms: cull and gather 0.65, setup and dlights 0.3, view model
  0.28, world 0.55 (slow surfaces, decals, sky), brushes 0.15, ME models 0.25, other solid models
  ~0.2, particles and beams 0.38, translucent 0.35. Next: HUD and menu images out of the VRAM for
  models, fewer GE vertices, players on the ME, culling on the ME.
- 2026-11-23 (3): **Culling and players on the Media Engine** (`e8879404`, fight1 clean 80.0 -> 84.1).
  The ME tells the entities of the draw lists apart (a table of 32 byte entries: bounding sphere,
  model, body and skin, who may draw it, brush models ready to queue, sort keys of the translucent
  ones) before the view is known; the main CPU tests spheres against the planes. Preparation on the
  main CPU (cull, gather, brush models, sort) 1.0 -> 0.4 ms. Alone that gave only +1.8 fps: the ME
  was the longer path then and the main CPU waited 0.5 ms for the models. What got it back: two
  early jobs (one after CL_LinkPacketEntities, before the temp entity update, ~0.75-1.2 ms earlier
  in fight1), the early job giving way to the world's between two models, the world posted before
  the view model's events and the sort. On the ME alone (main CPU waiting): early 1.3-1.6 ms, world
  0.9-1.1, models 0.4-0.5, brush models 0.2. Left to wait: world ~0.1 ms, models ~0.1 ms, GE ~0.06.
  Players: gait on the main CPU before the first job, then blends, legs of the gait sequence,
  weapon model merged by bone name, draws with the remapped skins (no atlas). Tried with 3 fake
  players (gordon, barney, gina walking with an MP5, TEMP code, c1a3a live): 15.1 -> 12.1 ms a
  frame, same picture. A player is ~560 us on the ME after: each bone computed only in the sequence
  that decides it, one rotation where both blends agree, normalized lerp below ~25 degrees (1 ms
  before). Pitfall: `__attribute__(( aligned( 64 )))` on a variable doesn't pad its size, the last
  cache line is shared with whatever follows: align the type of anything the ME writes. A Wi-Fi join
  that never finishes after a pushed restart looks like a crash from the PC, the game was fine.
- 2026-11-23 (4): **Light and translucent models on the Media Engine** (`8eed13a6`, fight1 clean 84.1 ->
  88.6, frames under 60 5-8 -> 4). Measured before, us a frame on the main CPU: light of the ME's
  models 115-160 (15 a model), their events 100, commands 60, fading grunts 140-310 (1.3 ms each,
  drawn on the CPU with every vertex), props and shells 530-850 (crossbow clips, shotguns, shells:
  recorded commands that had to be recorded again every quarter second, or lit 5 traces at a time
  while they fly). Now: those props always on the ME (they were only there between recordings), a
  fading grunt 32 us, events only looked at if the ME says there may be one. The light on the ME has
  its own traces and caches (sky by entity and 16 unit cell, floor for 0.25 s within 2 units, 16 for
  models of 1 or 2 bones). Translucent: blend function and alpha (the global ambient's alpha) from the
  main CPU, the ME turns blending on after each skin block. All that alone gave +1 fps: the main CPU
  waited 0.5-0.6 ms for the models job (0.5 -> 1 ms on the ME). It doesn't need the commands, the GE
  does, and that one is still at the world: the lists are called through gates (BASE, a jump to
  itself, replaced with a NOP by the ME with uncached writes), events and attachments moved to
  R_EndFrame, the brush models' job before the models'. +3.5 fps. What the ME can't draw (no space, a
  sequence group not loaded) is missing for one frame, then the main CPU draws it for half a second.
  Lights made by an event show a frame later. Compared with the main CPU: solid and
  half transparent grunts look the same up close, additive ones from afar; a live firefight ran without
  ME errors (its pictures weren't compared). A pushed restart left the Wi-Fi join hanging twice
  more (menu running fine both times); cause not known.
- 2026-11-23 (5): **Wi-Fi with -dbgcon**: the PSP stayed offline after pushed restarts with the menu
  running fine. The join was already retried forever (and blocked the main thread for up to a
  minute), but once joined the link was never looked at again. Now the join is a state machine polled
  every frame (first frame after 10 s instead of 23-42 s), the link is checked every second, and a
  link with nothing from the PC for 60 s (doubling, only while not in a game) is left and joined
  again; output is kept while the PC is silent. Tested: pushed restart (5 attempts, 27 s), listener
  off for 100 s (left after 60 s, back after 9 attempts and 44 s), then a server connect. Whether the
  outages were dead links isn't known, `wifi.log` on the stick should tell next time.
- 2026-11-23 (6): **Waits, the bus and temp entities** (fight1 clean 87.8 -> 102 fps, frames under 60:
  4 -> 2). Timers in the clean build (PSP_MeWaitFor, sceGuSync): the main CPU waited 0.36 ms a frame
  for the GE and 0.35 ms for the world's job, which is why savings on it hardly showed. Steps:
  - Temp entities on the ME (`2c27b78f`): it runs HUD_TempEntUpdate's simulation (gravity, bounces off
    the world, animation, fading, PVS) after the packets are read, while the main CPU predicts and
    links, and only reads them; CL_TempEntUpdate applies the results. Callbacks, players, entities,
    sine waves: still the client DLL. **The benchmark didn't use it at first**: CL_LerpPoint sets cl.time
    in timedemos after the job is posted and the results were dropped; found with the stage profile
    (`b9e3826c`, 95.4 -> 99.6). Visents filled in on demand (16 KB of writes a packet).
  - Two display lists (`9102f2be`, 90.3 -> 92): the next frame is built while the GE draws the last one,
    shown by the GE's finish interrupt. Everything it reads that changes every frame is there twice.
  - The sound update while waiting for the world (`e6d386f5`): world wait 340 -> 60 us, but no fps.
    With the waits gone the main CPU itself got slower: the GE and both CPUs share the bus.
  - So: textures (`4b32313f`, 92 -> 95.4). gu_texture_maxsize 32 gave 98.2 and 64 97.1, 128 only 93.4:
    it's the fetches from RAM. The textures drawn lately now move into VRAM (one a frame), the cold
    ones out: a run of neighbouring cold and free blocks, the cheapest. First versions: evicting
    until the largest block fits never ends when the VRAM is fragmented (2 MB of VRAM empty, the heap
    full); one victim that is big enough is hardly ever there. A NULL palette must never get to the
    GE (address 0 can hang the console).
  - Light styles and ideal pitch (`b1ab7a4e`, 99.6 -> 102): 64 structs of 1.2 KB scanned every frame
    with double math, 6 traces for the ideal pitch.
  The PSP switched off once, right after a single player map had loaded, with a build that had the
  endless eviction and the palette bug; the same steps ran through with the fixed one. Cause not proven
  (the battery was fine). Memory: +100 KB, stays flat in a long live fight.
  Left on the main CPU (stage profile, ms): packet entities ~2 (states copied twice, physents), linking
  and adding entities ~0.9, the net yield 0.25, prediction ~1. A frame now and then takes 90 ms in some runs.
- 2026-11-23/24: **Stress scene, levels of detail** (`867e70f5`, `6f6332f3`, `a753dbe9`, `ad07adb1`).
  A metamod plugin on the test server fills crossfire with 31 bots and 32 monsters in combat (up to 200
  studio models in view, 56 of them dropped rifles). Demo `stress1` has it; memory is nearly gone there
  (31 of 32 MB), a second join in the same session can run out (Host_Error, back to the menu).
  - First it didn't survive: entities now come in chunks of 16 instead of 3 KB each for all 2047, player
    models are only loaded if they fit, the models' GE commands are budgeted exactly (they flickered),
    and whatever frees world memory waits for the ME and the GE (R_DropFrame).
  - The ME's model job is the limit there. Levels of detail are made from the models at run time: bones by
    how little they move against their parent in 10 frames of the model's own sequences (root mean square,
    with a limit), triangles by edge collapse in the frame closest to the others. The first version merged
    bones by size in the default pose down to 8: legs welded to the pelvis, off by 40 units, the user saw
    broken models at once. Now 0.3 units on average,
    ~15 at worst, 48 on the garg (PC measurement, 4 frames of each sequence in the model file).
    Commands of a grunt 1352 words -> 604 -> 484.
  - Poses are kept for 2-3 frames at those levels, longer and for all models (`frame->hold`, 0-4) while the
    main CPU waits for the ME; the light traces as well. 224 models instead of 96 in the ME's list: the
    ones that didn't fit cost 0.2-1 ms each on the main CPU. Same when a server update can't be used and
    the lists stay: the ME had no table then and the main CPU drew all 200.
  - The coprocessor 0 count register stands still on the ME: for a profile it stores what it's doing in an
    uncached word, the main CPU's sampling thread reads that.
  - stress1: about 10 -> 20-21 fps (with probes). fight1 (recorded again, the old one was lost): 106 fps with levels of
    detail, 103 without, 5-9 of 1800 frames under 60.
  - Demo recording took ~40 ms a frame (dozens of 1-40 byte writes to the stick): buffered. `timedemo in
    game` counted server updates instead of frames; older numbers can't be compared with the new ones.
  - The level of detail code ran on the PC first (extracted from gu_studio.c, 32 bit, address and undefined
    behaviour sanitizers, all models of the game, failing mallocs, unloads in the middle). It found a
    stack overflow that had switched the PSP off, and `doctor.mdl`, whose bones have parents out of range.
  - Left in stress1 (ms a frame, ~45): packets ~9, the ME wait ~5, entities 6, sound 2-3, world 4-5. Sounds
    that play for the first time stop the game for 30-95 ms each (open and read from the stick).
- 2026-11-24 (2): **Long frames** (live blastcorpse1 fight, the sampler's last samples dumped after every frame
  over 45 ms). Frames of up to 646 ms, now 33 ms at most:
  - Sounds (30-95 ms when one first plays, mostly the stick looking for the file): `aio_psp.c`, a thread that
    reads one file, and channels that wait for their sound. Frames are ~2 ms longer on average while it
    reads. The first version ended in a power-off 2 s after a fight; its buffer shared cache lines with
    other data, which the driver drops after the DMA while the game runs (suspected, not proven; with
    whole lines several fights and the stress scene ran through). Tested on the PC with a fake driver
    that overwrites the whole lines, failing reads and allocations, cancels (no race detector: it
    doesn't run in the container).
  - Decals, 69 ms each: FS_LoadImage without an extension searched `name.*`, which lists the directory
    from the stick. The listing cache answers for every extension: 0.7 ms. 44 common decals load with
    the map (0.2 s). Joining blastcorpse1 27.2 -> 23.2 s.
  - Directory listings, 20-60 ms: any open for writing dropped all of them, only its directory's now.
  - fight1: 108 fps, 4 of 1800 frames under 60. Stress scene: memory is the limit (largest block
    104 KB after a few demos in the same session).
- 2026-11-24: **Stress scene: memory, the ME in the next frame, still props** (`edfeb807`, `6c8de8fa`, `a24ea7fa`, `90adba40`).
  - Every model kept its pose for up to 5 frames when the ME had too much to do: an alien slave next to the
    player moved 4 times a second. Only models under 40 pixels keep it now, for 0.05-0.1 s at most.
  - Memory: the server library and its tables are loaded for local games only; `mod_known`, `s_knownSfx`
    in chunks; the client's own resource list had 8192 entries (1.1 MB, it's the logo); consistency list,
    light styles, rate limit tables. Largest block in the scene 60 KB -> 7 MB (all player models loaded),
    three joins in a session work, singleplayer still has 12.5 MB left in c1a0. A demo after another one
    ran out of memory before.
  - The main CPU waited ~9 ms a frame for the ME, which was idle for 40% of the time: its model job read
    the entities until its end. It copies what it needs first now (R_MeItemGather), the bones and commands
    run during the next frame's packets. Attachments are stored then (R_StudioMeSettle), after
    CL_LinkPacketEntities resets them: beams start at the hands instead of the origin. stress1 52 -> 32-36 ms.
  - 150 of the 190 models are dropped rifles with one bone: their bones and light are kept (meprop_t).
  - Detail: the scale of the distances was pinned at 4 by the rifles' words, so players up to 120 pixels
    in radius were drawn with 145 triangles (user: weird when close). Scale at most 1.35, 65%/40% of the
    triangles instead of 45%/30%. stress1 29-32 ms with that, fight1 unchanged (8.3-8.4 ms), live ~30 fps
    (was ~18).
  - The first run of a demo is slower (loading, the levels of detail are being made): compare the others.
- 2026-11-24: **Entities updated 1-2 times a second in the stress scene** (user report). Two causes: `rate 3500`
  in the config of the old port (an update is 1.5 KB there; connecting raises it to 25000 now), and the
  network threads only ran in the 200 us sleep of each frame. That's enough at 100 fps, not at 30, and the
  main thread doesn't wait for the ME anymore: 20 packets a second arrived in bursts with gaps of up to
  0.7 s, ping 500-1000 ms. The sleep is 4% of a long frame now: gaps 0.2 s, ping 80-180 ms, the lowest net
  pool 75-90 KB instead of 0. 12-14 updates a second are what's left: the server's own limit is ~19 KB/s
  (the same with rate 100000). `net_showpackets 1` shows it, tools/dbg/netburst.sh sums it up.
- 2026-11-24: **Stress scene with the bots firing.** The bots had only fired their first 50 rounds (the
  plugin's ammo never reached them): all numbers above are without gunfire. The plugin plays the MP5 event
  and the muzzle flash itself now, 10 a second and bot: 12 fps. A third of the frame were
  EV_SetUpPlayerPrediction (the positions of all players, 1.3 ms) and EV_SetSolidPlayers of every shot: kept
  for the frame, 23 fps.
  - A stretched alien slave beam (user report): the server sends a beam in view without the entity at its end
    (R_BeamGetEntity: no beam if that wasn't in one of the last 3 updates).
  - Muzzle flashes were missing since the ME draws the models (user report): R_MuzzleFlash adds a sprite for
    the current frame, the events of those models come after it's drawn (R_StudioFinishMeModels). They wait
    for the next frame in a list now (psp_late_events), ~13 a frame in the scene.
  - The ~110 dropped rifles of the scene were the test's: kicked bots left them every time it was set up
    again. The plugin removes them; demo `stress3` is 31 firing bots and 32 monsters, 41 ms median (repeats
    within 2%). stress1 (no gunfire, rifles) can't be compared with it.
  - Beams that aren't drawn computed their noise, 64 random numbers each: fx_beams 4.7 -> 0.3% of the frame.
    stress3 41.2 -> 39.6 ms.
  - What's left in stress3 is flat: shots ~16% (sounds, traces, shells, decals), packets 14%, prediction 9%,
    entities 11%, drawing ~30%, the network sleep 4%. The ME is busy for 81% of the frame, 29% for full
    skeletons: at 25 ms it would be the limit.

## 2026-11-24: analog stick axes

- The stick was swapped and inverted with the default joystick settings: the backend sent X as axis 2
  (pitch) and Y as axis 3 (yaw), both negated, like the old port, which expects its config to remap
  them. Now X is yaw and Y is pitch, not negated, so the defaults (`joy_axis_binding sfpyrl`,
  positive `joy_yaw`/`joy_pitch`) are right. Configs that worked around it (`sfyprl`, negative
  `joy_yaw`/`joy_pitch`) have to go back to the defaults.

## 2026-11-24: brush entities seen through walls

- User report: water and gates show through the world at a distance, not close up. The depth offset
  of brush models was `gl_polyoffset_bmodels` 2 * 128 = 256 steps of the 16-bit depth buffer, about z*z/1024
  units (the old port had none). The scale is for decals only now, 2 is 2 steps: 8 units at z = 1000.
  Tried live with 0.016 (2 steps) and confirmed by the user.
- The analog axes' workaround was confirmed by the user too.
- The FPS meter stuck at 71 was `fps_max 72`, the PSP never dropped under it. 200 shows 95-116 there.
- Textures of floor polygons shifted and stretched when the view shook (user report, `blastcorpse1` at
  -3107 3371 -106): the texture coordinates of world polygons were map coordinates over the texture size, tens
  of repeats far from the origin, and the GE interpolates in 24 bit floats. Whole repeats are subtracted per
  polygon at load (GL_BuildPolygonFromSurface), free at runtime. Confirmed by the user; the guard band clip
  planes were not it, they stay at 1440 / 1632 pixels. Detail textures (off by default) can get seams.
- Stress server plugin: `setpos <eye x y z> <pitch> <yaw>` takes what the client's `viewpos` prints.

## 2026-11-24: depth precision

- User report: a func_wall picture a unit in front of a wall vanishes at some view angles, decals flicker
  (`blastcorpse1`, viewpos -3460.6 3407.4 -99.9 / 4.7 112). It took ~32 steps of depth offset to see it from 100
  units where it should win by 25. Not oversized polygons (tighter clip planes changed nothing), not the GE's
  24 bit floats in the view transform (simulated: 1 step). The divide: with depths of -1 to 1 nearly everything is
  at 0.9 or more, and it isn't exact to 16 bits there. The projection gives -1 (near) to 0 (far) now and the
  viewport's Z scale and center make the same depth values of it (GU_LoadProjection, GU_DepthRange): complete
  without any offset. Confirmed by the user, decals too (with gl_polyoffset 0.1, 12 steps).
- START is Escape in the menu while a game is active (closes the main menu it opened, one level back in submenus).
- Default binds for the PSP, chosen by the user (`psp_binds` in in_keys.c): Triangle/Cross forward/back, Square jump,
  Circle duck, L/R secondary/primary fire, d-pad up use, down reload, left/right weapons, Select flashlight, Start
  menu. `resetkeys` sets them, and the first start without a config.cfg (the game's default.cfg binds a PC
  keyboard). No suggested gamepad preset anymore: Joy_AutoPreset takes default binds for not customized and
  would load the PC pad's over them. "Use defaults" in the Controls menu still reads kb_def.lst (PC keys).
- Level change during HTTP downloads (user report: left at the console): the server changed the map again while the
  PSP still downloaded ~155 files, the client reconnected, and the next file of the old list to finish found the
  new, still empty list: "everything here", no world model, CL_Disconnect. Not PSP code, slow downloads make it
  likely. A connection that ends or restarts cancels its downloads now (HTTP_CancelGameDownloads in
  CL_ClearState), and a file nobody needs doesn't register resources. Built, not tried on the PSP yet.
- `deluge_beta_v3` doesn't fit: the 25 MB .bsp is loaded as a whole (`Not enough memory`, filesystem_engine.c:83; the
  largest free block was 8.6 MB), after 12 minutes of downloads. The PSP is left at the console.
- 2026-11-24 (evening): **`deluge_beta_v3` loads** (`47337a07`; 25 MB .bsp, 30738 surfaces, 336 embedded textures).
  - The raw file was the smaller problem. mextrasurf_t was 324 bytes a surface, face bevels ~170 (used by
    PM_RecursiveSurfCheck and the ME's sky trace only), polygons 5.5 MB, textures 14 MB at 256, light 3.2 MB. A place in
    it sees ~1300 surfaces (median, max 4750). Heap: 36.5 MB, 6.3 MB of it used at the menu.
  - Streaming loader compared with the old one on the PC (address sanitizer, dedicated build): identical on 63 of 63
    maps. The first try read every lump twice: Q_max( 0, FS_Read( )) evaluates its argument twice.
  - Mod_PointInFace against the bevels: 32 of 1.2 million points differ, all within 1/32 unit of an edge.
  - Memory after loading: world 14 MB (from 15.4 without the lightmap part), ~33.5 MB in use in game, 1.5-3 MB free.
    DXT1 halved the world textures (4.0 -> 0.8 MB in RAM), sprites 2.5 -> 1.1 MB with a 64 pixel limit.
  - The first frame has no view leaf: its PVS is everything, all polygons were built and never dropped (5.5 MB,
    a 583 ms frame).
  - Lightmaps built at load time were black: CL_RunLightStyles returns without a world, the styles were 0.
  - **Power-offs: an uninitialised pointer.** gu_poly_t.chain of the on-demand polygons (Mem_Calloc before, raw memory
    now), followed by DrawGLPolyChain in the lightmap pass of slow surfaces. Found with stage names sent one by
    one over Wi-Fi (`psp_crumbs`, not committed). Suspected and not confirmed before that: battery, main thread stack
    (460 of 512 KB: CL_ProcessFile and CL_BatchResourceRequest had 192 KB buffers around the map load, moved
    to the heap), GE list overflow (a guard was added). Two restarts that didn't come back are unexplained.
  - With it: 8 places of the map visited, 38 (main start) to 178 fps. Allocation failures that free idle models
    and sounds, and blastcorpse1 with the final version, aren't tested on the PSP.
  - Open: the main start at 60 fps (SCR_UpdateScreen 20 ms: world 6.5, models 3.4, ~10 not explained), light styles on
    big maps, loading (~35 s in one call), memory in pieces after a while.
- 2026-11-25: **`deluge_beta_v3` main start 38 -> 56-61 fps** (it varies with the monsters about; the PSP measures
  itself with `PROF` lines every 5 s over the Wi-Fi console).
  - `907ad360`: the world's ME job had been off on every map since an old allocation failure archived `r_world_me 0`
    (38 -> 51). Then the brush models' plain surfaces through the world's chains, conveyor offsets once per texture,
    masked studio meshes (trees) in GE plans and the ME's draws (51 -> ~55).
  - The main CPU waited ~2 ms a frame for the ME's world walk (~4.7 ms for 1900 surfaces; as slow on the main CPU,
    memory bound: the plane fetch, the far plane, the leaf marks and the box math aren't it, measured one by one).
    The walk of the next frame now starts at the end of a frame from this frame's view moved on, with 8 degrees and
    8 units of margin, and is taken if the view stays that close (`R_MeWorldEarly`): 57 -> 61. ~85% of the frames
    take it while walking and turning, all standing. The user saw no holes or flicker. The ME's walk now slows the
    main CPU's work that runs beside it by ~0.6 ms (memory bus).
  - Entities: CL_InterpolateModel's history search compares doubles, ~10 us an entity; entities that haven't moved
    for 16 updates skip it. CL_EmitEntities 3.7 -> 2.4 ms with 170 packet entities.
  - Smaller: a sort key per translucent brush surface (0.56 -> 0.46 ms), LOD building at 200 us a frame while frames
    are slower than 60 fps (~1 ms a frame for seconds after a join before), dlights don't put prebuilt lightmaps'
    surfaces on the slow path.
  - The network threads use ~0.8 ms a frame (WLAN driver, ~1 ms a packet) during the main thread's sleep for them
    (`PSP_NetFrame`): giving the main thread a lower priority than theirs instead made it slower. `cl_updaterate 15`
    would give +2.5 fps; the user keeps 20. `cl_cmdrate 20` changes nothing measurable.
  - Fixed on the way: textures past MAX_TEXTURES end the join no more (default texture), a cold model warms only
    with a 384 KB block (a texture conversion failed in a game with 2.4 MB free in small pieces: Host_Error).
  - Prebuilt lightmaps had the switchable lights that start off baked in on (styles from the map's light
    entities now). Not the cause of the red tint the user sees on some floors and on the spawn door's lips,
    which changes as you move and turn: it stays with the old world path, the old brush path, without the ME's
    brushes, without entities, without dynamic lights, at mip 0 only. The lightmap pages and the 332 palette are
    unchanged in memory (checked with checksums of the uploads). Not found yet.
  - Two power-offs today: after a second `screenshot` (the first failed in `deflateInit`, memory in pieces) and
    20 s after `r_fullbright 1` (20 fps, `GU_WorldListFull`). Don't take screenshots or use r_fullbright there.
- 2026-11-25 (later): **the red tint found: the GE's CLUT goes stale in long runs of draws.**
  - How it was found: screenshots now work on big maps (TGA instead of PNG: `deflateInit` needs ~256 KB in one
    piece), so A/B runs could be measured by counting reddish pixels instead of asking the user. The red came only
    after a while of play and moved with the view; it came from the lightmap pass (`gu_dbg_nolm`), first from the
    main CPU's clipped near-floor polygons (skipping just those removed it), later also from the ME's lists (a
    door, gone when close because then it's clipped on the main CPU). Everything was as it should be: the pages and
    the 332 palette in memory, the page fields, every bind word in the lists, the GE registers read back after the
    pass, the vertices (every polygon checked against what it's built from), the clipper's output. Binding the page
    again right before each polygon removed it; then bits of the bind one at a time: **only CLOAD matters** (CMODE,
    the texture registers, TFLUSH/TSYNC don't). Why the loaded CLUT stops being used isn't known.
  - Fix: a CLOAD word before every lightmap draw, in the ME's lists and on the main CPU (the 332 palette is in VRAM,
    so no main bus time). Not measured for speed yet. Things ruled out on the way: the guard band, the texture LOD,
    fog, leftover colour/lighting/texture-coordinate state, the clip planes in the VFPU (checked before every test).
  - The flashlight on prebuilt maps: dlit surfaces get their lightmap from the page's 332 pixels plus the dynamic
    lights. All dynamic blocks of a frame went into one texture that the GE reads later: black or distorted
    lightmaps with more than one block. Each block is copied into the display list now.
  - The weapon's skin (v_gundor) flickered to wrong colours on one part while it animated, on the GE, ME and CPU
    paths alike, only with its atlas pages; reloading the CLUT per batch didn't help. View models get no atlas.
    Cause not found.
  - Also: skin blocks are replaced instead of rewritten while the GE may call them, recorded props re-record after a
    texture move and touch their textures, `GU_ClipIsRequired`'s result was an output-only asm operand (worked by
    luck of register allocation), `psp_update` wrote a truncated EBOOT on a full stick (both today's updates).
  - Known limitation: prebuilt lightmaps keep switchable lights as the map starts them; when the game switches
    one later (deluge's key lights go off when a key is used) the baked light stays.
- 2026-11-25 (evening): **switchable lights in prebuilt lightmaps** (`56d34483`). The surfaces that styles 32 and
  up reach (with a layer brighter than 8 of 255) keep their light without those styles as 332 pixels, plus a byte a
  luxel per style (the brightest channel) and the layer's color: deluge_beta_v3 1482 surfaces, 149 KB. When the
  server changes such a style, its surfaces are built again into their pages (light scale back from each 332 level,
  plus the layers, gamma, 332). Tested with a server command that Use()s the red key light by name: off, then on
  again; on again matches the load-time bake (mean difference 1.3 of 255). Animated styles (1-31) stay frozen there.
- 2026-11-25: **blastcorpse1 fight with 8 more players** (stress plugin, `stress 8 0 here`: 8 fake players
  with MP5s placed in front of the player right after the fight trigger, firing ~80% of the time; 9 players
  on the server). Build with the TEMP probes of the day. Steady state 66-78 fps (~73), one 5 s window of
  50 fps while the bots join (player models load); baseline on the same server and build without bots
  110-117 fps (~114). Per frame with the bots: CL_EmitEntities 1.4 -> 3.1 ms, SCR2 4.2 -> 5.8 ms, packets
  0.6 -> 1.0 ms, sound channels 5 -> 15, particles 28-136 -> 380, tracers 1-5 -> 26.
  With 15 bots (16 players): 51-58 fps (~54), 45 fps while they join, all under 60. Per frame: CL_EmitEntities
  4.6 ms, SCR2 7.5 ms, packets 1.9 ms, send 2.2 ms; sound channels 31, particles 452, tracers 37.
  16 players with only 6 bots firing (`stress 15 0 here 6`): 55-62 fps (~59), half the windows at 60 or
  above. 9 fewer shooters save only ~1.6 ms a frame (18.5 -> 16.9 ms): sound channels 31 -> 16, particles 452 -> 240,
  tracers 37 -> 7; the players themselves (entities, packets, drawing) are the rest.
- 2026-11-25 (2): **Profile of the 16 player fight** (15 firing bots, demo `fight16` recorded live, ~19 ms median).
  - The stage sampler and `psp_stagetime` both put ~1 ms a frame (8%) in R_StudioSetupPlayerModel, timed
    directly it is 0.04 ms (15 calls). Cause not found (the stack is 5 deep there; PSP_STAGE_MAX raised
    to 24 changed nothing). The PSP_PROF slot numbers collide too (cl_adjclock, e_late showed other
    sections' times). New TEMP timer `PSP_PT( name, x )`: its own counter per call site, inclusive wall time,
    `PT` line after `PROF`; PSP_PROF goes through it with `PSP_PT_ON 1` (~1.5 us a call, ~2 ms a frame).
  - Inclusive ms a frame (demo, with that overhead): renderer 7.2 (prepare 2.0-2.25, world 1.0, brush
    entities 0.5, view model 0.45), packets 2.1-4.0 (4 ms each: entity states copied 1.3, delta 1.1),
    packet entities linked 1.8-2.6 (CL_AddVisibleEntity 110-150 a frame), events 1.3-1.75 (bullet traces
    ~150 us each), prediction 1.2, ME player setup 1.0, particles 0.9, HUD 0.35. Flat, as before.
  - **Levels of detail are made again after every map load** (each demo, each join) and that takes ~50 ms
    of frames per submodel on the PSP (PC ~0.5 ms: CPU bound, no doubles). With 16 players ~38 submodels,
    2.1 s of frames: 0.2-0.7 ms a frame for ~50 s, and the models are drawn without them until then.
    Live: 45-50 fps during it, **60-63 fps after** (15 firing bots, no probes). The earlier 54 fps
    (above) were mostly measured during it. Not fixed yet (PLAN).
  - LOD code: the cheapest vertex from a packed cost array, each neighbor's edge cost once (`7c6a84c4`).
    Same results byte for byte (PC harness over all 597 submodels, sanitizers), PC 455 -> 310 ms, PSP
    ~57 -> 42-56 ms per submodel (the per collapse math dominates there).
  - Network yield (`67318da1`): the main thread drops below the stack's threads instead of sleeping 4% of
    the frame. Demo 1.08 -> 0.50 ms a frame; live the same fps (60.1 vs 59.8, alternating every 25 s).
  - Test tools (ignored): stress plugin `stress <p> <m> here [shooters]` (in front of the player, only the
    first ones fire), `fight_bots.sh` (RECORD=, PROFILE=), `fight_toggle.sh` (live A/B after the LODs),
    `td_pt.sh`.
- 2026-11-25: the TEMP profiling probes (stage marks, PROF/PT timers, sampler, benchmarks, checks) are committed
  on the local branch `psp-probes` (`c32bfe8f`), not on master; master's working tree carries the same changes
  uncommitted. `git diff master psp-probes | git apply` brings them back onto a clean master tree.
- 2026-11-25: server browser showed no GoldSrc servers (favorites, history, Direct): Steam HLDS and ReHLDS answer
  `TSource Engine Query` without a challenge with `A` + challenge only, and the engine repeated the query with
  the challenge only for NetAPI requests. `NET_QueryServerChallenge` (masterlist.c) now remembers browser info
  queries and sends each again once with the challenge; the PSP got `I` replies from HLDS and an internet server
  right after. Upstream has the same bug. Favorites are in `valve/favorite_servers.lst` (`<adr> gs` per line),
  the name in `config.cfg`.
- 2026-11-25: the server browser tabs (Direct/Favorites/History) could only be clicked with the mouse, so the
  PSP was stuck on Direct. mainui is now a fork (`wootbot/mainui_cpp`, branch `psp`): L/R switch the tabs
  there instead of paging the list.
- 2026-11-25: walls looked far blurrier than their size (seen on `dis_hl`, whose textures are capped to 128 px
  and DXT1 by `Mod_LimitTextureSize`). The GE's slope LOD mode (`gl_texture_lodfunc 2`, slope 0.3, bias -6)
  picked small mip levels much too early and hardly ever level 0. Default is now constant level 0
  (`gl_texture_lodfunc 1`, `gl_texture_lodbias 0`); the user confirmed it looks better. FCVAR_GLCONFIG:
  a saved config keeps the old values.
- 2026-11-26: memory graph, `psp_memgraph 1` (`engine/platform/psp/memgraph_psp.c`): bars for the user RAM
  (modules, the engine pools by name, textures, studio animations, heap and kernel free), the VRAM (walked by
  block in `GU_MemStats`, an export of ref_gu: its other symbols are local) and the P5 RAM, updated every
  0.5 s. Model and map pool names carry colour codes (`^2maps/x.bsp^7`). On `dis_hl` (33 MB BSP, 36k faces):
  code 11.4 MB (3.3 MB text, 7.5 MB bss: `cl` 1.9 MB, the GU list 1 MB), map 12.4 MB (surfaces 3.2 MB,
  extra surfaces 2.2 MB, nodes 1 MB), edicts 4.3 MB (packet ring 1.4 MB, 256 static slots 0.75 MB, chunks
  of 16 entities at 3,000 bytes each).
- 2026-11-26: `mextrasurf_t` 64 -> 40 bytes on the PSP: no deluxemap (GoldSrc maps have none, `.dlit` files
  aren't loaded) and shadowmap pointers, no `surf` back pointer (the fullbright and detail chains link the
  surfaces), bounds as shorts rounded outwards. `dis_hl` (36k faces): map pool 12.42 -> 11.59 MB. The user
  saw no rendering change.
- 2026-11-26: hitches while walking on `dis_hl` (~2.4 MB heap free): `Mod_MakeRoom` and `S_MakeRoom` free idle
  sounds until there is a block of the size, with a fragmented heap that freed all of them (35 in 160 s,
  footsteps twice) and each came back from the stick with a hitch. `S_FreeIdleSound` now frees nothing while
  the loaded sounds take less than 2 MB. Next 100 s: 0 sounds freed, 18 refused ("no memory for now"), 9 model
  loads; the user found it better.
- 2026-11-26: big and many sounds (`dis_hl`: `rngremake` alone has 12.8 MB of WAVs, the ambient loops 0.6-1.7 MB
  each, refused with ~2.4 MB heap free). `engine/platform/psp/sndcache_psp.c`:
  - WAV files over `s_streamsize` KB (256) play from the stick: the AIO thread reads the first 8 KB and the last
    4 KB, `S_StreamProbe` reads the header the way `Sound_LoadWAV` does (it gives up when a chunk header is
    elsewhere, then the file loads as before: 11 of 2,532 test files). A playing channel gets one of 4 slots
    with a 64 KB ring that a thread fills; the mixer reads it like a sound in memory (positions counted from the
    channel's start). A looping stream that isn't heard for 2 s gives its slot back and starts again from there.
  - mono sounds are kept as IMA ADPCM (`s_adpcm 1`): blocks of 256 samples with the exact predictor, decoded
    by the mixer (on the ME) 2048 samples at most at once. A quarter of 16 bit, half of 8 bit; 16-37 dB SNR on
    real sounds (sharp ones the lowest).
  - checked on the PC with ASan/UBSan: random decode ranges against a full decode, the probe against a
    reference parser of the whole file (2,532 WAVs), the ring byte by byte over loop and ring wraps with a
    lagging thread. On the PSP `hangar_loop.wav` (1.59 MB) and `compmoan_loop.wav` stream; 15 sounds took
    117 KB. The user heard no problem.
- 2026-11-26: model hitches while walking on `dis_hl` (cold models loaded on first sight, `Mod_LoadCold`).
  Measured on the main thread before: ~40 ms opening the header for `Mod_StudioHeader`, ~40 ms opening the
  file plus the read (141 ms for the 1.2 MB `rmk_barney.mdl`), ~45 ms for a `T.mdl` (`w_medkit.mdl`: 57 ms
  for a 4 KB file), then 30-64 ms parsing big models. Now:
  - the AIO module has a slot per user (`PSP_AIO_SOUNDS`, `PSP_AIO_MODELS`), each with its own thread. The
    model, then its `T.mdl`, are read into P5 RAM in the background (`Mod_StudioTexFile` hands the latter to
    `Mod_LoadStudioModel`); the memory check uses the header in the read file. Files in archives load as before.
  - `GL_AllocTexture` starts looking for a free slot at the lowest freed one (all ~1,000 from 0: 130 us).
    `valloc` remembers the largest free block after a failed walk (with VRAM full, every texture walked the
    table twice); the block table is in main RAM instead of the end of VRAM (16 KB of VRAM back). Palette
    conversions have a fast path. A small texture: ~800 -> ~300 us.
  - the atlas palette's median cut keeps the boxes in a heap (8.6x faster on the PC, slightly lower error).
  - models loaded during play (`ca_active`) get no atlas pages: a big model's pages took ~20 ms and its GE
    merges on the first draw up to 13 ms more. Map load still builds them.
  Main thread per load on the same walk: `k_zombie` 41 -> 21.5 ms, `hlcoop_v2/barney` 64 -> 23 ms,
  `w_medkit` 57 -> ~6 ms, `w_pistol18` ~85 -> 2 ms. The user: hitches still noticeable, much smaller.
  Checked on the PC with ASan/UBSan: palette old against new, converter fast paths byte for byte, the VRAM
  allocator under 400k random allocations and frees against a full walk.

## 2026-11-26: silent pistol, sounds and models fighting over the last 2 MB

After a weapon pickup in `dis_hl` the pistol made no sound: `weapons/pl_gun3.wav: no memory for now`
(also ric1/ric3), with 2.1 MB free. Models load while more than `MOD_MARGIN` (2 MB) stays free, sounds
wanted `S_RESERVE` (2 MB) + 128 KB free, and they could only free idle sounds (and only while those
took 2 MB or more). Once models filled the heap no new sound fit. Now `S_RESERVE` is 1.5 MB and
`S_MakeRoom` frees models not drawn for `MOD_IDLE_TIME` (`Mod_FreeIdleModel`) when no sound can go.
Next play session: 0 skipped sounds, weapon sounds play.
- 2026-11-26: mip selection tuned live with the user: constant level 0 (the 2026-11-25 default) shimmers far
  away, slope 0.3 with bias -6 hardly ever picked level 0 next to a wall. Default now slope mode
  (`gl_texture_lodfunc 2`), bias -6, `gl_texture_lodslope 0.1` (0.02: no small levels at all, 0.06: still
  shimmering; each halving is one level bigger).
- 2026-11-26: letting sounds go down to 1.5 MB free (for the silent pistol) starved the models: they leave 2 MB
  and may only free sounds above `S_KEEP_CACHED` (2 MB, kept on purpose against reload hitches), so
  enemies and the view model stopped loading. `S_RESERVE` is 2 MB again; sounds free idle models instead
  (`Mod_FreeIdleModel`). Model loads that wait log `no room for now`: in the next run 12 retries, all
  loaded within seconds, 0 skipped sounds.
- 2026-11-26: a medkit (`remakeitem.mdl`) drawn with the checkerboard: `dis_hl` took all 1,536 texture
  slots while connecting, textures after that got the default one. `MAX_TEXTURES` is 2048 (~310 bytes a
  slot with the per-texture tables, ~160 KB); no more warnings, no missing textures.

## 2026-11-26: map load 56 -> 23 s

From `connect` to in game on `dis_hl` (32 MB BSP, 374 textures, ~140 models and sprites, the server's
download of two missing .ogg fails as before). Measured with `dbgcon_time 1` (new: every console line
starts with the time in ms) and TEMP counters of file opens, stats, reads and directory listings per phase:

| phase | before | after | what it was |
|---|---|---|---|
| map checksum | 8.9 s | 0.08 s | `CRC32_MapFile` read all 32 MB (~4.4 MB/s, 64 KB reads aren't faster than 2 KB): kept in `mapcrc.lst` by size and time; the first connect to a map still pays it |
| resource check | 2.35 s | 1.43 s | directory listings: the same directory under three spellings (`valve/../valve_downloads/...`), now canonical |
| BSP textures | 11.2 s | 3.7 s | 25 MB read: only the level the renderer keeps (8.4 MB); DXT1 of the world textures ~9 ms each with ~6 integer divisions a pixel in its first level: divisions gone, the blocks on the ME |
| BSP surfaces | 4.7 s | 0.8 s | `Mod_PointVecsProduct` in software doubles 4 times a vertex: float where provably the same |
| before the precache | 1.3 s | 1.1 s | `R_PrebuildSwitches` scanned each switchable layer per luxel; the rest is building the lightmap pages |
| precache | 16.4 s | 5.5 s | every open also stat'ed the file (~15 ms each); every model was opened by `Mod_OpenMap` first; cold models were opened 2-3 times and read whole for their bounds |

- Checked on the PC before the PSP: the extents (3.5 M faces of 82 maps, -O2 and -Ofast), the DXT1
  pipeline (3,200 size/level combinations), the box filter (10,404), the cold bounds cut (398 models),
  the path canonicalization. On the PSP a TEMP check compressed each ME job again on the main CPU:
  348 of 348 the same.
- Left: the sky's 6 RGB faces are quantized to 8 bits, ~270 ms each (1.6 s, NeuQuant); DXT1 would take
  ~16 ms each but looks different. Building the lightmap pages ~1 s. Opens (~17 ms each) and reads
  (~4.4 MB/s) of what's needed. Network round trips ~3 s.

## 2026-11-26: invisible enemies in dis_hl, mip slope that never applied

- Enemies (`rmk_doc`) weren't drawn: their load waited for memory for minutes (`no room for now`, ~3 MB
  free). Three causes: the cost estimate is often twice what a model takes (rmk_doc over 1.2 MB, took
  ~0.9 with its meshes); models and sounds each left 2 MB alone; the file's part and the texture
  conversion buffer were asked for as one block (572 KB, the largest free one 552 KB). Now a model
  counts what it took when it was loaded or freed before, both reserves are 1.5 MB (`S_KEEP_CACHED`
  stays 2 MB), the two blocks are tested separately, and `no room for now` says what's missing.
  The user: enemies appear normally.
- `gl_texture_lodslope` read 0.3 on the PSP: a value tried once stayed in `ref_gu.cfg` over every
  default since (the 0.1 above never applied). The three LOD cvars aren't saved any more; the slope
  is 0.05 (each level twice as far away as with 0.1).

- Rejoining dis_hl after playing a while: Host_Error, out of memory for the ~1 MB world node table
  (gu_rsurf.c). A same-map rejoin keeps the world, 6.5 MB free in pieces (17 MB on a fresh load).
  The table is optional (this map never fits it anyway): malloc, without it R_RecursiveWorldNode walks.

## 2026-11-26: dis_hl replay: power-offs, the world going missing, enemies without memory

The user recorded a playthrough of `dis_hl` with their HLTV server plugin (SevenKewp `plugins/HLTV`):
on the PSP much of the world stopped being drawn part way and enemies were mostly invisible. Test: HLDS
on dis_hl, the PSP connects, `cmd spectate`, rcon `.replay` (the plugin plays `hltv/dis_hl.demo`, 8:09,
on the server with bots), `cmd follownext 0`, `cmd specmode 4` (first person). Script:
`tools/dbg/replay_test.sh` (ignored), memory each minute, model waits (`tools/dbg/model_waits.py`).

- **The PSP switched off** a few seconds after the replay started, and again while connecting to a
  server that was replaying. `psp_crumbs <n> now` (new: from now on, not from the first drawn frame;
  each crumb also has the free heap in KB) showed the last message parsed: `svc_director` with 30 MB
  free. The client library's `CHudSpectator::DirectorMessage` (`DRC_CMD_MESSAGE`) unpacked the color
  into the byte fields `r1, g1, b1` of `client_textmessage_t` through `int&`: 32-bit stores at odd
  addresses, an address error on MIPS. SevenKewp sends HUD text this way (`UTIL_HudMessage`, channel
  -1). Fixed in hlsdk-portable `662466cc`. Other `*(int *)&` casts in cl_dll are aligned.
- **Client entities**: `memlist` showed 4.32 MB in `Client Edicts Zone` (the entity chunks, ~1000
  slots at 3000 bytes, plus the 1.36 MB packet ring). 1792 bytes of each entity are the 64 entries
  of position history: `HISTORY_MAX` is 16 on the PSP now (1656 bytes an entity, ~1.3 MB back on
  dis_hl). The client library shares `cl_entity_t`: hlsdk `602979cc` has the same change, **old
  client PRXs don't work with new engines**.
- **The world going missing**: on-demand world polygons (`R_PolyAlloc`) got no 256 KB chunk once
  models and sounds had filled the heap, and `R_PolysForPVS` stopped: the rest of the view wasn't
  drawn. Now a failed chunk frees idle models and sounds (`Mod_MakeRoomFor`) and tries again, the
  chunks are 128 KB (a heap in pieces), up to 40 (5 MB; one view needed more than the 14 x 256 KB),
  and a failure is printed (`R_PolyAlloc: no memory for world polygons, N chunks`). In the last run
  of the replay: once at the cap (40, right after connecting), 4 times at 27-31 chunks with the heap
  exhausted.
- **Enemies without memory** (still open): the heap keeps 3-4.5 MB free, but in blocks of 170-580 KB,
  and a model needs its file's part in one block (rmk_barney ~535 KB, rmk_doc ~510) plus 288 KB for
  the texture conversion. Whole replays: rmk_barney, rmk_doc, the troopers waited 2-6 minutes or
  never loaded. When the heap has no block for the data it goes to P5 RAM now (MEM_VOLATILE model
  pool), if the biggest model file read so far still fits there besides it (model files are read
  into P5 RAM: when model data filled it, 1.2-1.7 MB file reads failed); the imagelib's buffers of a
  model load use P5 RAM too. Only 2 models used it in a run. Dropping the 288 KB heap block when the
  images go to P5 was a mistake: the textures' own copies take that block, k_slave_undead's data then
  didn't fit, Host_Error. The block stays.
- Numbers of the last run (after connecting 29.4 MB in use, 6.2 MB free in one block; during the
  replay 31-34 MB in use, 2.2-4.8 MB free, largest block 260-580 KB; P5 1.4 of 4 MB in use).
- 2026-11-26: engine image trimmed of features Half-Life doesn't use (branch `psp-trim`): 11.79 -> 11.27 MB
  (text 4.07 -> 3.73 MB, BSS 7.67 -> 7.48 MB). No Quake support (`XASH_QUAKE_COMPAT` 0: alias models, Quake
  protocol and demos) -203 KB; `--gc-sections` with a configure-time copy of the SDK's PRX linker script
  that KEEPs the import/export tables -232 KB; no bzip2 compressor (the client sends uncompressed, the
  decompressor for HLDS's BZ2 fragments stays) -36 KB; no touch/gyro menus in mainui -42 KB. Kept on purpose:
  Opus (voice codec, encoder too: the PSP has a microphone), Ogg Vorbis, HTTP (fastdl), mpg123, MultiEmulator.
  On the PSP: boots, `map c1a0`, save and load, connect to HLDS (`blastcorpse1`, ~22 s as before), the
  MP5 fight at ~108 fps.
- 2026-11-26: GE display list use measured with the new `gu_liststats` (peak, world/after-world split, frames
  per 64 KB, left-out world surfaces and studio models since the last call). `dis_hl` replay (8 min, 9 enemy
  models never loaded for lack of heap): peak 322 KB of a 512 KB half, world part up to 264 KB, after the
  world up to 258 KB, 99% of frames under 192 KB, nothing left out. A single list without overlap
  (`r_ge_async 0`) would free 512 KB but costs ~6% in the `blastcorpse1` fight (115.4 -> 108.4 fps over 6
  alternations each); halves of 448 KB would cut the world at 256 KB. The user kept 2 x 512 KB.
- 2026-11-27: studio animations on demand (`engine/platform/psp/modanim_psp.c`). A model's block is made
  without its animation region (one region in every model checked, between hitboxes and sequences); each
  sequence's part is read in the background (third AIO slot, `PSP_AioReadRange`) when an entity plays it
  (`Mod_UseSequence` in `CL_AddVisibleEntity`, viewmodel, weapon model) and freed after 10 s unplayed or for
  room. Not-loaded sequences point at zeros (default pose), so the client library needs no change.
  Viewmodels stay whole (their draw would start in the default pose). PC harness on the server's 19,679
  models: 18,633 split, structures and every frame's values identical; an odd value offset (broken model)
  is rejected instead of read. rmk_doc's block 508 -> 115 KB, k_zombie 356 -> 73 KB. `dis_hl` replay: 4
  models still waiting at the end (pickups, a lamp, one trooper) instead of 9 (rmk_doc, rmk_barney,
  rmk_medic, osprey/mask troopers, k_zombie, jackal...), largest free block 0.6-1.8 MB instead of
  0.26-0.58, 478 sequence loads, at most 283 KB of animations in memory, 7.3 MB stay on the stick.
  `psp_anims` lists what is loaded. Models with a `T.mdl` (most of HL's own) aren't split yet.
- 2026-11-27: cold models are drawn as a flat-coloured box of their bounds (`CL_DrawPlaceholders`) instead
  of nothing. A screenshot during the replay ran the heap out (382 KB buffer, Host_Error): don't take
  screenshots on `dis_hl`. The boxes weren't seen on screen yet.
- 2026-11-27: the animation split rebased the textures' `index` too, a texture number by then: models
  drew with and, going cold, freed a lightmap's, a sprite's or another model's slot (blood sprites as red
  squares on the default texture, ~7000 binds of freed textures in a replay, the PSP powered off once).
  Fixed; a studio model now frees only slots that still hold its own textures, a bind of a freed texture
  is reported once per caller with its address. The boxes show (shells, trees, pickups).
- 2026-11-27: the 288 KB texture conversion block for a cold model is sized by its largest texture (4
  bytes a pixel + 32 KB): `dis_hl` waits 166 -> 115, shells and batteries load. A scratch block held in
  the heap and freed before each load didn't help (the model's data took the hole, it couldn't be taken
  again); 3 bytes a pixel in the heap when the conversion is in P5 didn't either: the models still
  waiting have 512x512 and 400x400 textures. Without a recoverable load (an allocation failing in a model
  load is a Host_Error) the checks can't get much further.
- 2026-11-27: `psp_heapmap` (newlib's blocks by size, small ones between big free blocks, a map) and
  `gu_meminfo [groups]`. Near the blue key on `dis_hl`: 3.5-5.7 MB free in pieces of 16-256 KB between
  medium blocks in use (model data, textures, mesh copies, sounds), almost no small ones splitting them:
  a custom allocator wouldn't help, less memory would. The map pool is 11.5 MB (surfaces 36,325 x 132 B
  = 4.8 MB, nodes 1 MB, texinfo 0.8 MB, edges/surfedges/vertexes 1.9 MB that the polygons on demand
  need), the entity text is already only worldspawn (290 bytes). In the renderer: sprites 2.3 MB RAM (518
  frames, effects 70-165 KB each, HUD sheets 85 KB), menu pictures 0.73 MB, world polygons 1.5-2.8 MB in
  128 KB chunks, its surface copy 1.2 MB, lightmaps 1 MB, sky 384 KB. The menu's pictures loaded from
  files (48, 781 KB) now give back their data 3 s into a game without the menu and are read again when
  it's up (`GL_PSPEvictTexture`/`GL_PSPRestoreTexture`): largest free block late in the replay 1.1 MB
  instead of ~0.23, waits 111.
- 2026-11-27: HUD sprites (the client's, `#HUD/`) without mip levels: drawn 1:1 or bigger, the mips were a
  quarter of their memory (384 KB of them in the replay). Idle effect sprites give back their textures
  for room like studio models (`Mod_SpriteChill`): the frames stay (the client library and the temp
  entities read their sizes), the textures are read again in the background (`Mod_LoadCold`) the next
  time the sprite is drawn, it isn't drawn until then. PC harness on the server's 2114 sprites: load,
  free, reload give the same frames and texture names, nothing allocated again. `dis_hl` replay: 63
  sprites went cold (1.67 MB), 19 were read again (into the VRAM the cold ones freed), sprites in RAM 0
  instead of 2.1 MB, no missing effects seen. Free heap in the last 4 minutes 5.7-7.5 MB instead of
  3.8-6.0, but the same models wait: rmk_trooper_vulgar and riverlamp need a 288 KB block for their
  textures (512x512), 7.5 MB free and no such block.
- 2026-11-27: the heap block a cold model needs besides its data is sized by what the renderer keeps of its
  largest texture when the conversions are in P5 RAM (power of two, `gu_texture_maxsize`, the 128 KB budget
  of `R_StudioLimitTextures` on maps with a smaller `gu_texture_mapsize`, 8 bits with mips; remapped
  textures at their file size), not by the file's texture: rmk_trooper_vulgar 288 -> 38 KB, riverlamp and
  rmk_medic 288 -> 54 KB (dis_hl keeps their 512x512 textures at 64-128). `dis_hl` replay: no model waits
  at all (5 that ended and 2 that never loaded before), no texture out of memory, free heap 5.2-5.7 MB at
  the end.
- 2026-11-27: smaller map structures on the PSP: `msurface_t` 92 -> 76 bytes (numedges, the lightmap page
  and coordinates, the cached light style values as shorts), node and leaf boxes as the BSP30 file's shorts
  (`mnode_t` 52 -> 40). The client library doesn't use them (hlsdk's `cl_dll` has no `msurface_t`). `dis_hl`:
  19.10 MB free after the map instead of 18.19, replay without missing geometry or wrong lightmaps, no
  model waits. 16-bit world polygon vertices were dropped: 17% of the vertices of 26 maps from the server
  aren't on the unit grid (6% on dis_hl and c1a0, up to 59%), some maps go past +-8192.
- 2026-11-27: world polygons with one vertex set: the lightmap coordinates are the texture coordinates
  scaled and moved (same texinfo vectors), the GE does it per polygon (TexScale/TexOffset, the scale only
  when it changes) in the three lightmap draw paths (world chains, the ME's lists, `DrawGLPolyChain`);
  surfaces with lightmap vectors of their own keep a second set (`GU_POLY_LMVERTS`). dis_hl: 6212 ->
  3845 KB for all polygons, the whole map fits in 31 chunks (40 = 5 MB weren't enough), no "no memory for
  world polygons", 68.8 fps average over the replay (65.9 before). The first build shut the PSP down at the
  blue key: the world's part of the display list got full for the first time (all of the view's polygons
  exist now) and the lightmap passes went on writing 5 words a skipped surface past the end of the list.
  The passes stop when it's full now, the polygon values the GE gets are checked. In the busiest views the
  world's part of the list (320 KB) is the limit now: 85-161 frames a minute cut there near the blue key.
- 2026-11-27: brush models keep only the vertex of each surfedge after the load (`Mod_MakeCorners`, 2 bytes
  each in `model_t::corners`, at the end of the struct): surfedges and edges are freed. dis_hl 998 -> 335
  KB, 19.74 MB free after the map instead of 19.10; replay without missing geometry, no waits, 68.5 fps.
  Studio GE meshes with 16-bit positions were dropped: the scale would go into the bone matrices and
  scale the 8-bit normals (the lighting) too.
- 2026-11-27: world polygon chunks out of the view can be given back (`R_PSPTrimPolygons`, 31 -> 12 chunks,
  the view's built again in ~32 ms), as the last thing `Mod_MakeRoom` does: first, the 2.4 MB went to models
  and sounds in pieces and the blue key's view found no 128 KB block (2 "no memory for world polygons").
  Last, it didn't trigger on dis_hl: no waits, no missing geometry, 7.7 MB free at the end. Kept as they are
  on the user's decision: interpolation history 16 (8 would save ~400 KB), the packet entity ring 16 frames
  (8 would save 0.7 MB, less margin for Wi-Fi stalls). Static entities are never allocated with the GoldSrc
  protocol (it ignores svc_spawnstatic).
- 2026-11-27: the menu pictures' restore could Host_Error: after a disconnect from dis_hl the heap was in
  pieces and a menu TGA (268-491 KB) failed in the imagelib. They're decoded in P5 RAM now (MEM_VOLATILE
  pool for the imagelib), read back only when there's a block for the file (and for the image without P5
  room), the rest tried again every half second: 48 of 48 back right after the disconnect. c1a0 checked
  by the user after today's changes (lighting, brush models, effects).
- 2026-11-27: studio meshes in pieces: a model's vertices, normals, meshes and triangle commands go into
  blocks of up to 64 KB of their own (`Mod_StudioSplit`, with the animations' split); the block left is
  the bones, sequences, body parts and textures (rmk_doc 520 KB -> 25 KB and two pieces, k_zombie 16 KB
  and one). The first harness run caught the cut shifting rmk_doc's textures by 2 bytes (its triangle
  commands end at 2): the cuts are multiples of 16 now. PC harness on the server's 19,679 models: 18,511
  split, 11,982 with mesh pieces, every structure, mesh and animation value the same through the offsets.
  A cold model with room for its data but not its textures loads them point sampled to 16x16 from the
  file's pixels (no conversion buffer), its own are tried every 10 s (idle models may go, the world's
  polygons not); not for remapped textures. `psp_mod_tinytest 1` forces it (own textures 10 s later),
  `2` keeps them 16x16. `dis_hl` replay: no model waits, no errors, 37 models with mesh pieces, free heap
  in the last two minutes 7.8-7.9 MB instead of 6.9-7.1.
- 2026-11-27: rejoins of the same map. A server-side restart ran out of memory on the rejoin (the sky's
  256 KB in the imagelib): room is made while connecting too, and the imagelib's buffers come from P5 RAM
  (`ImageLib Pool`, MEM_VOLATILE; the copies textures keep stay in the heap, `ImageLib Kept`): 11.4 MB
  free at the rejoin instead of 6.8, no models freed for the sky. Diagnostics: `psp_heapmap owners` (who
  sits between free blocks of 32 KB or more), `memlist <KB> <pool name part>`. Three dis_hl replays in a
  row found three more: `CL_ConvertImageToWAD3` (the spray, GoldSrc protocol) leaked its 64x64 image on
  success, 9 blocks in P5 RAM per connect that split the room a 2 MB model file needed; a raw sound
  channel's 128 KB block was a Host_Error on the rejoin (soft fail now, the samples are skipped); and
  `Mod_MakeRoomFor` chilled every model for that 2 MB file (no such block with 10 MB free), it stops at
  1 MB now. After the fixes: three sessions, no errors, P5 RAM at 5 blocks throughout, one "no memory
  for world polygons" (session 1). `psp_mod_flush 1` (free all models and sprites at the map's start)
  didn't help: 2.2 MB free at the end of the third session against 6.2 in the second, it stays off.
- 2026-11-27: **`io_hl` out of memory after a long session** (26.8 MB .bsp, 35,774 faces, 17.6 MB of textures):
  `Mod_LoadLighting` failed at its 2.62 MB colored lightmap lump with 26.9 MB free, the largest block 5.2 MB
  (~10 hours of uptime, many maps; the menu used 9.9 MB of heap against 5.3 fresh, 2.3 MB of it the last
  maps' sounds). A fresh start loads it (connected at 25.8 s, ~9.9 MB free in game). Now:
  - online, before every map's precache, `Mod_FreeAllAssets`: all studio models, the server's sprites (HUD
    sprites stay), all sound data (`S_FreeAllSoundData`, they come back from the stick) and the menu's
    pictures (`UI_PSPEvictImages`; read again in the game only when the menu is up). The user's decision:
    kept assets split the heap for the loads of later maps. Replaces `psp_mod_flush`. Local games free
    the unlisted studio models only (the server has them).
  - a world load that runs out of memory anyway goes back to `Mod_LoadMap` (setjmp, `Mod_LoadOutOfMemory`
    longjmps after freeing the partial map), everything is freed and it's loaded once more; a second
    failure is the Host_Error as before. `psp_mod_worldfail 1` makes the next map load fail once at its
    lightmaps, to test it.
  - On the PSP: `psp_mod_worldfail 1` + join io_hl: failed, 31.07 MB free after the partial map went (31.08
    before it), loaded again, connected at 31.1 s. Rejoin: 142 models freed (9.2 -> 17.8 MB free), connected
    at 13.6 s, 10.9 MB free in game. Not reproduced: the 10-hour heap itself.
- 2026-11-27: **`epsteinisland_hla`: props of the spawn area not drawn.** `memlist 0 epsteinisland` (by
  allocation site): the map took 16.6 MB (19.2 with headers), 9.1 MB of it in 99,329 water polygons
  (`SubdividePolygon_r`, the ocean `!mtxwater` in 64 unit cells, one allocation each). Water is cut into
  256 unit cells now, a surface's polygons in one block: 24.1 MB free at the precache instead of 12.2.
  The props were one model, `models/epstein/props_v1.mdl` (25.5 MB: 154 props, 2.2 MB of data, 23 MB of
  pixels of 292 textures), asked for as one buffer every second (`out of memory (24.33 Mb)`). Big files
  that are mostly pixels are read in parts now (`Mod_AioBig`): header, texture headers, the data, then the
  pixels point sampled by the AIO thread (32x32 here): 2.6 MB read, it took 2.4 MB. That file had also
  set `mod_maxfile` to 24 MB, which kept every model's data out of P5 RAM: it counts files that fit only.
  After joining: 96 models loaded, no waits, 2.2 MB heap free (models fill it, idle ones make room).
- 2026-11-27: then the view model and props had the default texture: all 2016 texture slots taken while
  connecting (more models fit at the precache now, the prop pack adds 292). Full slots chill the idle
  studio model used the longest ago (`Mod_PSPFreeTextureSlots`, between frames or while connecting):
  17 models gave theirs back on the join, no slot warnings. A model texture without memory is tried at
  16x16 before the default texture (the user's preference).
- 2026-11-28: epsteinisland_hla, more of it:
  - NPCs with other models' textures after running around: `studio_atlas_slots` (atlas page by texture
    slot) was only cleared for a model's slots when it built its own atlas, models loaded in a game don't;
    one in a slot of a model freed for room was drawn from that model's page. Cleared when a model
    texture gets its slot (`gu_atlascheck`, TEMP, found 0 stale of 514 after).
  - After a map restart 18-20 MB free at the precache instead of 24 (not found what keeps the rest) and
    no 2.6 MB block for the prop pack's buffer: data and sampled pixels in blocks of their own, the pixels
    16x16 or 8x8 when there's no block at the size chosen.
  - A restart after exploring: the prop pack's room check found blocks for its 32 mesh pieces, its 292
    textures took them, a 329 KB piece failed: Host_Error, kicked to the console. A background model load
    out of memory is cold again now (setjmp in `Mod_WarmFrom`), tried 10 s later as 1.5 times its cost;
    `psp_mod_coldfail 1` tests it.
  - Invisible spawned props and enemies: the SevenKewp server sent Xash3D clients no entity numbered
    1365 or more (`Overflowed 36 edicts`, the legacy Steam client's limit). The user's server change gives
    Xash3D the Steam client's 1665; the PSP takes 1665 too now (2048 before, chunks only when used).
- 2026-11-28: **`fallback_ice_hla_2` didn't load after ~97 minutes of play** (Host_Error "Not enough memory",
  twice: the retry after freeing everything failed the same way). Its colored lightmap is one 2.23 MB block;
  in the menu the heap had 28.5 MB free but the largest block was 2008 KB (`psp_heapmap owners`: 7 free
  blocks of 512 KB or more, 40 small blocks in use between big free ones). P5 RAM was empty. Now a world
  block of 256 KB or more that the heap can't give (after `Mod_MakeRoomFor`) comes from P5 RAM if 1 MB stays
  free there (`Mod_PSPWorldBigAlloc`, printed when used). A fresh start loads the map in the heap (connected
  at 38.6 s); the P5 path itself hasn't run on the PSP yet.
- 2026-11-28: **The heap split into a session heap and a map heap** (the user's request: a heap that can be
  freed completely and started over, so a long session never splits it again). At startup newlib's arena
  (36 MB) is split once: newlib keeps 11 MB for the session (`-sessionheap <KB>`), the rest (~25 MB) is one
  block run by dlmalloc 2.8.6's mspace (MIT-0, vendored in `engine/platform/psp/dlmalloc/`, config in
  `dlmalloc_psp.c`, no locks of its own: newlib's). `heap_psp.c`:
  - Placement: MEM_MAP pools (world, studio models, server sprites, SoundLib Pool, Sound Streams, Render
    Zone, the kept images of a map's assets, "Local Server": a local game's server tables and loopback
    buffers, 6.5 MB) and the renderer's own allocations in `gu_studio.c`, `gu_rsurf.c` (macros) and the
    textures made while a map's asset loads (`gl_texture_t.mapheap`, from `Mod_PSPLoadingMapAsset` or the
    renderer's new map). Tables kept for the whole run call `(malloc)` there. Frees and resizes find the
    heap by address (`PSP_MemFree`, zone.c and the renderer use it); what doesn't fit goes to the other
    heap and is counted. `PSP_HeapFree`/`PSP_HeapHasBlock`, which models and sounds make room by, are the
    map heap's.
  - Online, `Mod_LoadWorld` frees the last map's models, sprites and sounds before the world (not only at
    the precache) and calls `PSP_MapHeapNewMap`: an empty map heap is made again, otherwise what is left is
    listed by owner (zone pools by line; renderer blocks too when built with `PSP_MAPHEAP_TRACE 1`).
  - Leftovers found and fixed: decal polygons (`R_ClearDecals` never freed them, an upstream leak; now also
    cleared with the world), the studio skin command blocks per texture slot and the light block template
    (whole run: session heap), and after a local game the loopback buffers (2 x 750 KB, freed with the
    local server now) and the server tables, which hadn't fit the session heap and stayed in the map heap.
  - PC test first (`modtest` container, 32 bit, ASan/UBSan, dlmalloc DEBUG): 5M random allocations, frees,
    resizes and map changes with patterns checked, also with a full session heap; passed.
  - On the PSP: menu 5.2 MB of the session heap, map heap empty. fallback_ice_hla_2 -> epsteinisland_hla ->
    fallback_ice_hla_2 -> epsteinisland_hla: every change "map heap: empty, made again", connected at
    36-53 s. Online epsteinisland_hla: session 8.2-9.8 MB of 11, map heap 20.8-22.2 of 25 MB. c1a0 and a
    changelevel: session 7.7 MB, nothing in the other heap, then online: empty, made again.
  - timedemo fight1, three runs each, same code: 94.5/95.4/95.6 fps split, 94.0/96.6/97.4 without (the
    session size above the heap). The 108 fps of 2026-11-24 were lost before this work.
  - `psp_memgraph 1` has a "Heaps" bar (session used/free, map used/free); `psp_meminfo` prints both heaps
    and how many blocks went to the other one.
- 2026-11-28: **The client's entities in the map heap, the session heap 11 -> 8 MB.** The "Client Edicts
  Zone" (~3 MB online: entity chunks, the packet entity ring, remap infos, static entities) is the server's,
  so it goes in the map heap; titles.txt moved to the client static pool. The entities are allocated at the
  server's data, before the world loads, so the map heap starts over there now (`Mod_PSPNewServer` from
  `CL_InitEdicts`, which frees the last map's world, models and sounds first); `Mod_LoadWorld` only does it
  for a local game. On the PSP: map heap 28.06 MB. Online epsteinisland_hla: session 5.3 of 8 MB (8.4 MB
  before), map heap 25.4 of 28.7 MB. rcon changelevel to fallback_ice_hla_2: empty, made again. c1a0 and a
  changelevel: session 6.5 MB (largest free block ~800 KB), then online: empty, made again, session 6.4 MB
  (the local server's "Server Edicts Zone", 1 MB, stays while server.prx is loaded). No blocks in the
  other heap anywhere.
- 2026-11-28: **Downloads in 64 KB pieces.** Through the netchan a file was in memory three times: in its
  fragments (each in a 32 KB `NET_MAX_FRAGMENT` buffer for ~1 KB of data: a 1 MB file ~30 MB), then all of
  it, then decompressed. Now the fragment buffers are as big as the fragment, and the client writes the file
  stream to `<file>.incomplete` as it comes in, through a 64 KB buffer (`Netchan_SpoolFragments`), undoes
  bzip2 from that file 64 KB at a time and renames it. Sprays ('!') and LZSS (Xash servers) the old way.
  HTTP gzip responses are inflated 64 KB at a time too (before: the compressed and the whole file in memory).
  Test: HLDS with `sv_downloadurl ""` (rcon), apache.mdl (430 KB) replaced by a 2 KB file on the stick:
  downloaded through the netchan, right size on the next connect, loads. ReHLDS sent it uncompressed, so the
  bzip2 and gzip loops were tested on the PC (ASan/UBSan, -m32: 0 B - 3 MB, truncated, oversized).
  The bzip2 path on the PSP too: ReHLDS sends `<file>.ztmp` (bzip2, made with `sv_filetransfercompression 1`
  where it can write it next to the file under `valve/`; elsewhere, e.g. new `models/` folders, the file goes
  uncompressed). sky35up.tga replaced by a 2 KB file: "Decompressed file gfx/env/sky35up.tga (159558 bytes)",
  the server's size, and the sky loads.
- 2026-11-28: **Session heap 6 MB.** The memgraph shows the RAM by heap and a Session and a Map bar. Moved
  to the map heap: the sky and the player color textures (loaded outside the map scope; the sky is unloaded
  before the map heap starts over), and the server library's memory (edicts 706 KB, pmove 317 KB, baselines
  ~400 KB, strings). The server library stayed loaded after a local game; now it is unloaded when the client
  connects to a server (`CL_Connect_f`), and `SV_InitGame` loads it again. The unload failed with
  SCE_KERNEL_ERROR_NO_MEMORY (module_stop's thread with the default stack, 168 KB the largest kernel block):
  16 KB now; online after a local game 2 MB of kernel memory free instead of 300 KB. HUD sprites stay in the
  session heap: the client keeps them by name across servers. At 6 MB: online epsteinisland_hla 4.7 MB in
  use, c1a0 + changelevel 4.1-4.5 MB, then online 4.4 MB, no blocks in the other heap. Before the server
  library move a local game at 6 MB had 5.9 MB in use and 21 blocks in the map heap. A load frame over 15 s
  shows as "main thread is stuck" in dbgcon: wait for the load before restarting.
- 2026-11-28: **What "other" holds in the session heap** (TEMP malloc tracer, `--wrap=malloc` and the caller's
  address; `psp_memgraph_dump` prints the graph). Online epsteinisland_hla, 1.37 MB: the menu's TrueType
  fonts kept whole by stb_truetype 571 KB (FiraSans-Regular.ttf 441 KB, tahoma.ttf 144 KB), mainui objects
  211 KB and arrays 260 KB, Opus voice decoders and encoder 112 KB, studio atlas slots 40 KB, ME 32 KB, the
  VRAM allocator 32 KB, newlib's own ~90 KB. The fonts are cut down to the glyphs the game shows
  (`scripts/psp/subset_fonts.py`, 57 KB and 35 KB): "other" 885 KB, the session heap 480 KB less in use.
- 2026-11-28: **Temp entities, particles and beams in the map heap** (~750 KB). Freed only before the map heap
  starts over online and allocated as its first blocks: the same address every time (0x9327300 after each of
  three new map heaps), so the client library's egon beam and flare pointers, kept until the next InitHUD,
  still hit valid slots. Session heap in use: online epsteinisland_hla 3.6 MB, fallback_ice_hla_2 3.3 MB,
  c1a0 + changelevel 3.3-3.5 MB, then online 3.4 MB. The TEMP malloc tracer is out of the build.
- 2026-11-28: **Session heap 5 MB** (map heap 31 MB). The high-water mark (counted mallocs; room checks not
  counted, they allocate the block they ask about) gave the real peaks: at 4 MB loading epsteinisland_hla
  3.95 MB, other loads 3.5-3.85 MB, and blocks went to the map heap (65 in a round; two of them, 1 KB, kept a
  changelevel's map heap from starting over). The menu's pictures from files moved to the map heap first
  (given back before every map's load; the menu holds 1.9 MB of the session heap instead of 2.7). At 5 MB a
  round (epsteinisland_hla, changelevel to fallback_ice_hla_2, the menu, c1a0 + changelevel, online again):
  3.0-3.6 MB in use, peaks 3.5-3.9 MB (4.8 MB once with the menu pictures read back after the connect, which
  only happens when there's room), largest free block 1 MB, no block in the other heap, every online map's
  heap empty and made again, the temp entities at the same address each time.
- 2026-11-28: **Session heap 4.5 MB** (map heap 31.5 MB). The same round: 3.0-3.5 MB in use, peaks 3.5-3.92 MB,
  largest free block 668 KB, no block in the other heap, every online map's heap empty and made again, the
  temp entities at the same address.
- 2026-12-06: **Menu, flashlight, lightmaps** (tested on the PSP, online):
  - Menu: text input with the engine's OSK (`Platform_EnableTextInput`). Main menu buttons are plain text:
    the bitmap atlas (512x1024, over the GE's limit) and the heavy blur font (a 256x512 page, halved,
    looked corrupted) are gone. Favorite servers are saved when they change (an added server was dropped
    on save, and a restart from a game lost new ones). `-dbgcon` turns the console on.
  - The flashlight works again with `r_dynamic 0`: other dlights get a slot the renderer never sees.
  - No download again for a file of another size (only missing files).
  - Lightmaps were darker than on the PC and changed hue as the light faded: `gl_overbright 1` as in
    ref_gl (up to 4/3, same pass), and a lightmap byte is now one of 8 per map tints (k-means over the
    luxels' hues at load) times 32 brightness levels rounded up, instead of 3-3-2 bits. The user: "the
    lighting looks much better".
- 2026-12-06: **Controls, scoreboard, menus, player models** (tested on the PSP, online):
  - SELECT opens an action overlay (`psp_select.txt` in the game directory: button, text, command), drawn
    over the game just above the HUD. The d-pad picks from the open weapon menu.
  - Scoreboard laid out like the PC's VGUI one (server name, SCORE/DEATHS/LATENCY, team colours, own row
    and killer highlighted), in the small console font, not shown on death.
  - Server text menus: `\w \y \r \d \R` colour codes; Right starts d-pad picking (up/down, R picks, L closes).
  - Multiplayer > Customize: the model list was empty-looking (no model set, 8.3 names in capitals, the
    preview took left/right). Custom player models were in the default pose (upright, floating): the
    animations on demand were only asked for on `player.mdl`, not the model the player is drawn with.
  - `cl_advertise_engine_in_name` and `r_sprite_lighting` default to 0.

## 2026-12-08 — native Windows build (pspdev-win), no more Docker

- Docker Desktop is to be removed, so the build moved to
  [pspdev-win](https://github.com/dmang-dev/pspdev-win) v2 (psp-gcc 15.2.0, binutils 2.43, newlib 4.4.0,
  pspsdk 2026-06-12; MSYS2/Cygwin-hosted): `scripts/psp/msys-build.sh`, same commands as `docker-build.sh`.
- Pitfalls: (1) the bundle's own `msys-2.0.dll` (3.6.7) next to MSYS2's (3.6.9) breaks pipes, so
  waf's `psp-gcc -dM -E -` never sees EOF and configure hangs: rename the bundled one. Git Bash's runtime
  is a third one: the script restarts itself under MSYS2's bash and passes its variables as arguments
  (Git Bash hands MSYS2 programs ~7 env vars). (2) `libpspsystemctrl_user`/`libpspkubridge` come from
  the `psp-cfw-sdk` package, which the bundle lacks; its psp-pacman needs MSYS2's libarchive, so the
  package was extracted by hand. (3) `psp-config` reports `/pspdev` (the build path): hlsdk gets
  `PSPSDK=` on the make command line.
- Result: engine full build ~1.5 min (16 cores), incremental 4 s; 150 stubs, 0 unresolved; server
  42 / client 46 stubs, 0 unresolved. Same section sizes as the Docker build (data/bss identical, text
  +32 B from different sources); game PRXs +56 B (longer `__FILE__` paths).
- On the PSP (engine only, Docker-built client PRX): connects to HLDS (GoldSrc protocol), blastcorpse1
  firefight 45 s at the 60 fps cap (297-300 frames per 5 s, one 279), no errors; looks normal.

## 2026-12-15: Steam ticket on a public server, invisible entities with players present

- First join of a public GoldSrc co-op server with `cl_ticket_generator steam` (broker on the PC,
  set once in the console and kept in `config.cfg`). Connect with `gs`: without it the PSP uses
  protocol 49 and never asks the broker.
- The broker (single session at a time) got stuck on dead sessions: the PSP restarted without
  closing its socket. Now `psp_restart`/`psp_update` close it first. The client also waited forever
  once a ticket request went unanswered (`cls.broker_wait` never reset): now reset in `connect`,
  10 s timeout then a new request.
- On a server with players no studio models or sprites were drawn (empty server fine; a corpse was,
  with the player's own model). A late download (another player's custom model) ran
  `CL_PrecacheResources` again, whose PSP `Mod_FreeUnlisted` freed every model; the map's models were
  marked precached and never registered again (`modellist`: map, submodels, player models only).
  Now only before the map's precache. Tested: entities visible on the busy server.
- Open: downloads fail with "Permission denied" writing `VALVE_downloads/models/player/<name>/...`
  (and `tempdecal.wad`), so custom player models never arrive.

## 2026-12-17: singleplayer with the SevenKewp client, a crash handler for the Wi-Fi console

- `map c1a0` with the SevenKewp client failed: the Half-Life server library (one ~1.3 MB block)
  loads into the kernel memory the client DLL leaves, and the client's bss held 1 MB of tables only a
  SevenKewp server uses (64 custom weapons at 6.5 KB, the entity name table, the weapon event pool,
  advanced sprite arguments). They now come from the kernel (`sceKernelAllocPartitionMemory`, high end
  of user memory) when a SevenKewp server first uses them, and go back on disconnect: the engine calls
  the client's `HUD_PSPReleaseMemory` export from `CL_Disconnect`. Client bss 1025 -> 304 KB.
- The server library is built `-Os --gc-sections` (text 1309 -> 1061 KB; `-Ofast` before). It only
  runs in singleplayer. `--gc-sections` needs a copy of the SDK linker script with
  `KEEP(*(.pspexp))`: the export table is only reached through its start marker.
- Numbers in c1a0 (SevenKewp client, all HL weapons given): kernel 180 KB free (largest block 120 KB),
  session heap 3.0 of 4.5 MB, 69-79 fps at the spawn. Online (blastcorpse1, dual Uzis and the Eagle
  given): 1500 KB kernel free; disconnect gives the custom weapons back (1728 KB).
- Crash 1: an address error (exc 5) in `Vector::Vector()` whenever a `CWeaponCustom` was constructed at
  run time. `custom_weapon.h` is `#pragma pack(1)`: `MeleeOpts::attackOffset` is at an odd offset and
  Vector's constructor zeroes it with `sw`. On the PSP it's a plain struct of three floats now.
- Crash 2 (`impulse 101` in c1a0): custom weapons were made for slots Half-Life doesn't use (21, 23,
  ..., 63) until the kernel ran out; then the fallback object (NULL `pev`) was written through. The
  PSP prediction shortcut copied only some fields of skipped slots into the predicted state, and the
  engine's `CL_CopyLocalState` doesn't copy weapons: stale `m_iId` values looked like weapons the
  player has. Skipped slots copy the whole `weapon_data_t` now; the fallback has its own entvars.
- `HPAK_AddLump` copied the whole `custom.hpk` (~500 KB with 50 sprays) to `custom.hp2` on the stick
  on every map load, only to find the player's logo already in it and delete the copy. It looks first
  now (PSP only).
- **Catching crashes over Wi-Fi** (debug code, not committed): an unhandled CPU exception freezes the
  whole PSP (watchdog and network threads too), and some power it off. A default exception handler
  keeps it alive long enough to report:
  - `sceKernelRegisterDefaultExceptionHandler` (found with `sctrlHENFindFunction("sceExceptionManager",
    "ExceptionManagerForKernel", 0x565C0B0E)`) called through `kuKernelCall`, with the handler's
    address `| 0x80000000` as `pspDebugInstallErrorHandler` does; the plain user address never fired.
  - The handler (asm, starts with two nops) gets v0/v1 in COP0 control registers $4/$5: it saves all
    registers into a record, skips the faulting instruction (EPC += 4, += 8 in a branch delay slot),
    restores v0/v1 with `cfc0` and `eret`s. The game limps on; the watchdog thread prints `CRASH:`
    lines with module+offset (`sceKernelGetModuleIdList`/`sceKernelQueryModuleInfo`) for
    `psp-addr2line` on the unstripped ELF.
  - It found both crashes above on the first try, where before the PSP froze or shut down.
- Open: `tempdecal.wad` and downloads still fail with "Permission denied" (see 2026-12-15).
