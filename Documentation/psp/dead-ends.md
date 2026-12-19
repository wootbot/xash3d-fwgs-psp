# PSP port: tried and rejected, pitfalls

What git doesn't record: experiments that were reverted, and hardware facts learned the hard way.
Check here before retrying an idea. Numbers are fight1 timedemo fps unless noted. Add a line when an
experiment fails; results of work that lands go in its commit message.
The full chronological log up to 2026-12-17 is `Documentation/psp/progress-log.md` in git history
(`git log -- Documentation/psp/progress-log.md`).

## Measuring

- Builds differ by 0.5-1 fps with no related change (code layout, 16 KB caches): compare a change
  with a switch inside one build, not across builds.
- `FCVAR_ARCHIVE` cvars toggled for an A/B are saved to config.cfg and carry into later builds.
  A cvar registered too late does nothing, so an A/B measures the same code twice.
- Profiler probes cost ~2 ms a frame: measure fps on a clean build, use probes only for the split.
- Never profile with hardware counters through `kuKernelCall`: it froze the PSP.
- The first run of a demo is slower (loading, LOD building): compare the later runs.

## Performance: tried, no gain or slower

- Compiler: `-O2` instead of `-Ofast` (540 KB smaller) no difference; `-Os` for everything slower
  (57.5 -> 55.7, loses inlining); `#pragma GCC optimize("Os")` on gu_studio.c no change. Code size
  isn't the lever.
- Studio vertices through the cached alias (thrashes the 16 KB dcache), indexed strips (~1.5 uses per
  vertex), 16-byte packed vertices (packing costs more than it saves). The CPU studio path
  (`r_studio_ge 0`) is 4.5 ms slower.
- Caches of decoded animation frames (768 KB) or keyframe pairs (48 KB): bone setup barely moves, the
  decode isn't the cost. A full pre-decode of animations doesn't fit (hgrunt ~1.5 MB).
- Bone math on the VFPU one bone at a time: slower (1.65 vs 1.3 us a bone; gather and latency).
  Child bone matrices on the VFPU saved ~0.15 ms: dropped. Bone setup is FPU latency bound.
- Bone LOD (distant models reuse old bones): fps unchanged, the reused ones are cheap models.
- Floor light trace cache per model position, prop bones/light kept between frames: no fps change
  (most of a prop's cost is the per-draw path).
- Batching client packet entities in passes was slower; a third studio pass for light alone, and the
  two-pass studio batch after GE lighting: no gain.
- Moving props drawn from recorded commands (+0.15 fps), recorded props replayed in the precull: not
  worth it.
- World walk: surface marks in their own array, side-plane tests on the VFPU, front to back inside a
  texture: no fps change.
- Floor: physents from the visent copy, packet processing in reverse order: nothing (the cost is the
  ~3 KB cl_entity_t).
- Temp entity PVS early-exit walk, temp entity collision traces: no gain.
- Uncached display list stores are faster than cached (line fills): the list stays uncached.
- ME jobs: writeback-only instead of writeback-invalidate: no difference. Sound update while waiting
  for the world: no fps (the GE and both CPUs share the bus; saving on one shows up as waits elsewhere).
- 3 bones per skinned GE batch no better than 4 (and more CPU).
- Network: dropping the main thread below the network threads locks the game up (they busy-poll);
  a lower main thread priority than theirs is slower. The yield length (20 vs 200 us) changes nothing.
- `cl_updaterate 15` would give +2.5 fps; the user keeps 20.
- coldburn_hl's heavy view, sampling profiler (ms a frame): the music's MP3 decoded at half rate
  saved ~0.3 (the Media Engine decode landed instead); a float `R_StudioMeRefused` nothing (no
  refusals there).
- Glow shell vertices without a colour (one colour for the mesh, 20 instead of 24 bytes to the
  VRAM): shell submit 3.52 -> 3.51. The loop is cache-miss bound (~19 KB of vertex, normal, chrome
  and command data per model), not VRAM writes.
- Skipping the packet state shuffle when curstate, prevstate and the new state are the same: only
  67 of 224 entities qualify (the link code rewrites curstate's rendercolor, renderamt and movetype
  every frame), and the compare made it slower (1.35 -> 1.49).
- `R_StudioMostlyAdditive` cached per model: R_AddEntity's opaque check 0.35 -> 0.30 (noise). Decals
  drawn straight from their cached polygon: 0.54 -> 0.51 (noise). Both are cache misses on the
  entity, model, decal and texture structs (~9 us a decal), not the work.
- GE glow shells (coldburn_hl corridor, ~1230 batches a frame): writing a pass's display list words
  to the per-frame VRAM block and calling it: 6.4 us a batch, against 4.1 written into the list
  through the cache. Cached instead of uncached list writes alone changed nothing (base pass 3.53 ->
  3.46 ms): the cost was the ~40 words of bone matrices per batch (now a call to a block per bone).
  8-bone batches weren't retried: the GE's vertex cost (see `37bcb018`).

## Memory: tried, didn't help

- A custom allocator: the heap's free space is in 16-256 KB pieces between medium blocks in use;
  less memory helps, a different allocator wouldn't.
- A scratch block held in the heap for texture conversion (the model's data takes the hole); 3 bytes
  a pixel in the heap when the conversion is in P5 RAM.
- `psp_mod_flush 1` (free all models and sprites at each map's start): less free memory later.
- 16-bit world polygon vertices: 17% of vertices on server maps aren't on the unit grid, some maps
  pass +-8192. 16-bit studio GE positions: the scale would distort the 8-bit normals.
- Network/protocol limits stay GoldSrc-sized (see CLAUDE.md).

## Hardware and platform pitfalls

- With the GE drawing, the CPU's memory accesses run at about half speed; the ME's work also slows
  the main CPU (~0.6 ms). Per-model studio overhead is instruction cache misses.
- Stores of 1024 words while the GE draws: cached hits 19 us, cached misses 30-42 us (the D-cache
  allocates on a write miss), uncached 20-200 us depending on the GE's load. The display list
  (`sceGuStart` maps it uncached) is the uncached case.
- VFPU: reading the CC with `mfvc` right after `vcmp` gives stale bits; store with `sv.q` and read
  sign bits instead.
- Media Engine: a job struct it writes must not share a cache line with anything the main CPU
  writes (the ME hung after ~150 frames); it can't read the system timer and its COP0 count stands
  still, so time ME jobs from the main CPU; flushing its whole cache per model is slow.
- The GE's CLUT goes stale in long runs of draws (red tint): CLOAD per draw.
- A CLOAD right after a large draw can be lost (the texture keeps the palette before): load the
  CLUT after TFLUSH (`GL_BindCommands`). Padding with NOPs instead didn't help.
- PNG screenshots need ~256 KB in one piece for `deflateInit`: use TGA on big maps.
  `r_fullbright 1` on a heavy map overfilled the world display list and powered the PSP off once.
- Display list overruns and uninitialised pointers have shown up as power-offs, not crashes.
- `ka.prx` missing on the stick silently leaves only 2 MB of VRAM mapped.
- Module unload with the default `module_stop` stack fails with SCE_KERNEL_ERROR_NO_MEMORY when
  kernel memory is short: give it 16 KB.
- PSPLink freezes are the USB link dying with Wi-Fi up (see CLAUDE.md).
- A main thread that spins starves the network stack's threads (0x27-0x30, below it): the Wi-Fi
  console goes silent, the watchdog's next `sendto` never leaves, the sound loops the mix buffer.
  It looks like a hard freeze. `sceKernelChangeThreadPriority` to 0x7e fails: user threads go
  down to 0x77 (the old watchdog demotion never worked).
- A surface chained twice into the world chains (`R_WorldSurfChain`) links to itself: drawing the
  chain never ends. A brush model at several origins can bring a surface twice.

## Still unexplained

- v_gundor's skin flickers to wrong colours on one part while animating, only with its atlas
  pages (reloading the CLUT per batch didn't help; view models get no atlas now).
- After a map restart 18-20 MB is free at the precache instead of 24; what keeps the rest wasn't found.
- `tempdecal.wad` and some downloads fail with "Permission denied" on the stick.
- The PSP crashed once after `gl_fog 0` then `gl_fog 1` on coldburn_hl (no report caught). Avoid
  toggling `gl_fog` and `r_drawentities` in tests.
