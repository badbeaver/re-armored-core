# Plan

## How it works
1. **Extract**: read the user's disc image, pull the main PS-X EXE and the
   overlays/data files it loads.
2. **Analyse**: split the MIPS R3000A code into functions (splat + spimdisasm),
   identify overlays, jump tables, and library (PsyQ) functions. Ghidra is used
   alongside for reverse engineering.
3. **Recompile**: a translator (in `tools/`) turns each MIPS function into C,
   with registers in a context struct, delay slots resolved, and memory access
   going through the emulated 2 MB RAM. Output goes to `src/recomp/generated/`
   (git-ignored, regenerated from the disc).
4. **Runtime** (`src/runtime/`): replaces the PS1 hardware the game talks to:
   - GPU: command packets rendered with a modern GPU backend at N× resolution
   - GTE: the geometry coprocessor, in C (later: higher-precision mode to kill
     vertex wobble)
   - SPU, CD-ROM (reads from the disc image), timers, interrupts, pads
   - PsyQ BIOS/library calls replaced with high-level native versions
5. **Enhancements**: hook the game's camera/aim and input code to feed mouse
   deltas and right-stick input directly; widescreen via projection changes.

## Milestones
- [x] M0: disc extraction, EXE identified, overlays mapped, function split rebuilds byte for byte
  (main exe: 589 functions; engine 205: 1081 functions)
- [x] M1: recompiler emits C for the main EXE (and engine 205) that compiles, links and runs
- [x] M2: boots to title screen (software renderer is fine). Intro movie, title and menus work.
- [x] M3: in-mission gameplay, audio, saves (memory card to file)
- [x] M4: SDL3 gamepad with both sticks, rebindable controls
- [x] M5: mouse + keyboard aim (and true analog right stick)
- [x] M6: upscaled renderer, widescreen, settings overlay
- [x] M7: GPU (OpenGL 3.3) renderer for the hi-res copy and presenting (see M7 notes)
- [x] Anti-aliasing on the GPU renderer (MSAA, area-averaged shrinking; see M7 notes)
- [x] Option to skip the intros (logos and opening movie) straight to the title screen
  The title sequence is created by ov205 func_800A1E54(a0): a0 = 0 runs the logos, a
  250-frame wait and the opening movie (func_800A3610 plays movie n from the table at
  800BE980: ACOPA, DEMOPLAY, ACOPB, ACED1-5, STAFF) before the title; a0 = 1 (used when
  returning to the title) starts at "Push Start Button". HOOK_INTRO turns the first call
  after boot into a0 = 1. The piracy notice and the language menu stay (they come first
  and the language menu sets the text). `skip_intros = true` by default; headless runs
  default to off. Checked: tools/save_test.sh gives the same card with and without it.
- [x] Widescreen polish: the HUD and radio messages keep their proportions (above 1x),
  the pause screen stays 16:9; edge culling checked (none in the training arena; see
  the widescreen notes)
- [x] Separate menu controls for keyboard and mouse (outside missions = no AC update for
  10 frames, as for widescreen; Enter = cross+start, checked harmless through the whole
  menu/garage/save script): today menus use the pad mapping, so
  W/S move but A/D don't (they are bound to turning), the keypad works, confirm is Space
  and back is the right mouse button. Menus should get their own bindings (arrows and
  WASD to move, Enter/Space to confirm, Esc/Backspace to go back) while a mission's
  controls stay as they are.
- [x] Language option (`language` under `[options]`, General tab, `--language`): with a
  language chosen, the language menu at boot is skipped. The menu is a loop inside ov205
  80099A08, run once after boot (flag 8003A28C); it stores the line at 8003A28B (0-4:
  English, French, German, Italian, Spanish; the Spanish files are named RU) and loads
  MS\M_TIM_xx.T and MIS_xx.T. The langmenu/langpad/langmask/langbeep hooks answer its
  first pad read with cross on the chosen line, with the screen kept off and the beep
  muted, so the game's own code does the rest. Checked: all five set the same byte and
  show the same text as choosing by hand; nothing flashes between the piracy notice
  and the title. (Left alone for 1500 frames, the menu picks English by itself.)
- [x] Final project: smoother motion than the original. The PAL game shows 50 frames/s
  but draws a new picture only every 2-3 frames (about 20 Hz); with `smooth_motion` the
  frames in between show the 3D part of the way to its next position (GPU renderer above
  1x, missions; see the smooth motion notes).
- [x] Bug: after closing the F1 menu the game stayed muted. Its Resume button closed the
  menu without the code that starts the sound again (F1 itself was right). host.c
  update_stopped now decides in one place. Tested with a hidden window and SDL's dummy
  audio driver: Resume left the sound stopped before, all ways out start it now.
- [x] Bug: the weapon panel showed a weapon other than the one in use. The original does this:
  it names the chosen weapon at once but changes to it only when the last shot's reload
  is over (rifle: 1/3 s; slow weapons longer). The `hud` hook now shows the one in use.
  Only tested in engine 206.
- [x] Bug: parts of the yellow trench went dark for a moment at the edge of the screen (see the
  scenery boxes under the distant detail notes, and the smooth motion notes).

## Findings so far (M0)
- Disc: **SCES-00842** (Europe, PAL; English, French, German, Italian, plus files tagged `RU`).
  Raw 2352-byte Mode 2 sectors, single data track.
- `SYSTEM.CNF` boots `SCES_008.42`, stack at `0x801FFFF0`.
- Main executable is small: 172 KB, text at `0x80011000`, size `0x29800`,
  entry `0x80011E50`. Most of the game code is probably in overlays loaded
  from the `GG/*.T` archives (e.g. `GG/COM/FDAT.T`, `GG/P0..P3/PAxx.T`, likely per-mission).
  Overlays mapped: see [overlays.md](overlays.md). All code lives in `GG/COM/FDAT.T`:
  four engine overlays at `0x8004B418` and about 50 scene modules at `0x801C5208`.
- Audio: XA streams in `GG/BGM`; FMVs are `.STR` in `GG/STR`.

## Function split (M0 done)
`config/main.yaml` and `config/engine205.yaml` drive splat. Reassembling the output
with GNU as/ld (in WSL) gives files identical to the originals (SHA-1 checked),
so function boundaries, jump tables and data/code layout are correct.
- Engine 205 layout: `0x0000` pointer tables, `0x29D0`-`0x6C000` code, `0x6C000`- data.
- The main exe calls into the engine at `80099A08`, `800B6020`, `800B6908`, `800B6B0C`.

## Recompiler (M1 done)
`tools/recomp/recomp.py` reads splat's `.s` output (raw words from the comments,
its own MIPS I + GTE decoder) and writes one C function per MIPS function into
`src/recomp/generated/` (git-ignored), built into `recomp_game` with clang-cl.
- Branch condition is evaluated, then the delay slot runs, then the jump.
- Calls inside a module, or into the resident main exe: direct C calls.
  Calls into swappable overlays, `jalr`, BIOS (`A0/B0/C0`): `recomp_call` lookup.
- `jr reg` with jump-table targets becomes a `switch`; otherwise a dynamic jump.
- Not modelled yet: load delay slots, arithmetic overflow traps, interrupts.

Test boot (`acrecomp --boot build/disc/SCES_008.42`): the recompiled start-up
code runs PsyQ init in order (BIOS A0/B0/C0 calls, interrupt mask, DMA, timers,
CD controller) and then busy-waits on timer 1 and GPU status (`1F801110`,
`1F801814`). That wait is where M2 (hardware emulation) begins.

Known splat clean-up: `80011DFC` and `80031BA8` in the main exe are data tables
splat calls functions (harmless, never called).

## M2 notes

- The runtime emulates the hardware the game touches: an HLE BIOS (A0/B0/C0
  calls, events, pads, kernel tables), IRQs and root counters, DMA (GPU, CD,
  SPU, OTC), the CD controller over the cue/bin, a software GPU and the SPU
  register file (no audio yet).
- Interrupts resume the game after its `setjmp` (custom exit buffer), so
  `config/entries.main.txt` lists 80029674 as an extra entry point.
- The recompiler gives every instruction after an unconditional jump its own
  entry point (bodies are shared), because PsyQ libraries reach functions that
  splat merged through pointer tables.
- `GetB0Table`/`GetC0Table` return real tables in low RAM whose entries point
  at a fake area (0x4000); calls there are routed back to the HLE BIOS.
- GTE: full command set from the hardware docs, with flags and the UNR divider.
- MDEC: RLE + IDCT + YUV decoding for the STR movies (v3 frames, 24-bit).
- The movie library completes frames from the CD DMA interrupt, which it
  enables with a byte write to DICR (1F8010F6): sub-word access to 32-bit
  registers must merge, or streaming stalls/garbles.
- `config/main.yaml`: the jump table at 0x80011DFC is rodata, so code starts
  at file offset 0x1648 (still a byte-exact rebuild).
- The recompiler adds an entry point at every direct `jal` target, and after
  every `jr`, `j` or `b`, so library stubs and pointer-reached code resolve.
- Not done yet: CD seek timing.

## M3 notes

- All code is recompiled: main exe, engines 205-208 and the 49 scene modules
  (FDAT.T even entries at `801C5208`). Engine and scene configs come from code
  boundary scans (`tools/make_scene_configs.py`); every split rebuilds byte-exact.
  Byte-exact does not prove the code start is right: modules 44, 74 and 92 have data words
  between the pointer table and the code, which were split as code, so the first function had
  the wrong address and the mission crashed ("call to unknown address"). The start is now the
  first `addiu sp, sp, -N`.
  `tools/recompile.py` recompiles all 54 modules (about 22,800 functions).
- The runtime has two overlay slots (engine `8004B418`, scene `801C5208`). After RAM in a
  slot is written, the module there is identified by 16 instruction words spread
  over each candidate (`recomp_modules.c`, generated).
- Memory cards (`memcard.c`): libcard sector I/O (`_card_read/_card_write/_card_info`)
  with SwCARD events delivered a frame later, and the BIOS `bu00:`/`bu10:` file
  system (open/read/write/lseek/close, firstfile/nextfile, erase, rename, format).
- SPU (`spu.c`): ADPCM voices, ADSR, sweeps, noise, pitch modulation, reverb,
  capture buffers, SPU IRQ, DMA. Mixed at 44.1 kHz in step with emulated time
  (one sample per 768 system cycles); cubic interpolation instead of the
  hardware's Gaussian (cleaner, small difference).
- XA-ADPCM (`cdrom.c`): real-time audio sectors that pass the Setfilter
  file/channel are decoded, put through the CD volume matrix, resampled and mixed.
  The intro movie's soundtrack starts 8 s in (the first 150 audio sectors are silent).
- Display: GP1 06h/07h ranges place the picture in the PAL window (lines 23h-123h),
  as on a TV. The title screen uses 13h-103h, so its top 16 lines are cut as on hardware.
- Failing the Raven test (first mission) ends in game over and returns to the title,
  as expected. The garage is reached by passing it.

## M4 notes

- The game reads a digital pad only (pad type A: Up/Down move, Left/Right turn,
  L1/R1 strafe, L2/R2 look, Cross boost, Square/Triangle right/left weapon, Circle
  switch weapon; found by holding each button in the first mission).
- `input.c`: keyboard and SDL3 gamepads (hot-plug) mapped through `acrecomp.ini`.
  Sticks become d-pad/shoulder presses; axes listed as `proportional` are pulsed for a
  share of frames equal to the deflection, which the game turns into proportional
  turning/looking (checked: a 50% pulse turns about half as far).
- `tests/input_test.c` checks the mapping with an SDL virtual gamepad.
- Pause while unfocused/minimised (blocks in the frame loop, audio paused).
- `diag.c`: stall detection for headless runs and a watchdog for frozen frames.
- True analog aim (mouse, sticks without pulsing) needs hooking the game's own
  camera/turn code: that is M5.

## M5 notes

- Found with RAM diffs (`--ramdump`) and the watch build (`AC_WATCH`):
  - Player heading: AC object +0x12 (4096 per turn, + = left); turn speed +0x1A,
    accelerated by the turning routine (206: `80079E58`) only while a turn button is held.
  - Look angle: 206 `80041828` (-300h up .. +300h down), speed `8004182A`; written by
    206 `80079A30`. Engines 207/208 keep these globals in a block pointed to by
    `8003A358` (+0x220); they were built separately (different code and layout).
  - AC update: 206 `80079030` (207 `80077E50`, 208 `80077C70`) runs once per game
    frame for every AC and calls its state routine. The player's AC has 1 at +0x36,
    enemies 2 (and the player as their target at +0x48).
  - The game logic runs every 2-3 video frames (about 20 Hz).
- Hooks: `config/hooks.txt` names functions; the recompiler calls `rc_hook()` on
  their entry with a per-engine global (absolute or `*PTR+OFF`). `aim.c` adds the
  collected mouse/stick movement to the heading (player update hook) and look
  angle (look hook, clamped to +-300h).
- Checked headless with `--aim`: 20 counts x 60 frames turned exactly 600 units, and
  only the player; -10 x 60 looked up exactly 300.

## Machines and the debug settings (aim.c)

- Every machine, the player included, has a 170h-byte record in one list of 16 (206:
  `801A2D80`, the player first). Fields: position +8, heading +12h, flags +36h (1 = player,
  2 = enemy; others come and go, e.g. 10h after a hit, so test the bits), +40h = FF while in
  working order (else the step of its destruction), armour +160h and maximum +162h in quarter
  points. Its own routines: +4Ch move, +54h decide (each enemy every 16th game frame, and on
  events such as its destruction), +58h fire, +5Ch was hit.
- All hits go through one routine (`damage` hook). `invincible` puts the player's armour back
  after it; it is FFFF in between, as 0 would start the destruction.
- Human Plus slider: sets the operation count at 8003A360 (205 8009B804 counts it up on
  bankruptcy) to 0/1/4/6; mission setup copies it to 8004185F, where 206 reads level 1 (>=1),
  2 (>=4, 8007F4B8) and 3 (>=6, 8007F1A8). `AC_HPLUS=LEVEL:FRAME` moves it in tests.
- `freeze_enemies` hides an enemy's +4Ch and +58h during its update while +40h is FF.
- Tests: `--set debug.KEY=VALUE`. Checked in the oil facility, sewers and arena (engine 206);
  engines 207 and 208 have the same code but no test run reaches them.

## M6 notes

- Upscaling stays in the software renderer instead of a GPU API: native VRAM remains
  exact (the game reads it back, draws into textures and samples them), and an S x
  larger copy receives the same drawing. Polygons are rasterised again at S x with
  the same fill rule and attribute maths on the exact vertex positions; sprites,
  lines, fills and uploads become S x S blocks; VRAM-to-VRAM copies copy the hi-res
  pixels, so moved pictures keep their resolution. 24-bit (movie) frames are shown
  from native VRAM. At 1x nothing changes (headless tests use 1x).
- Speed: each row's span is solved from the edge functions and attributes step
  incrementally; triangles of 4096+ pixels have their rows interleaved over a
  worker pool (cores - 2, max 7), so the result is identical to one thread
  (byte-identical 4x frame checked). Mission frame times: 1x 1.7 ms, 2x 3.8 ms,
  4x 6 ms, 8x 15.5 ms (16 threads).
- Widescreen: RTPS/RTPT multiply the projected X by 3/4 before adding OFX; the host
  shows the picture 16:9. Widescreen is on while ACs are updated or the HUD was drawn
  in the last 10 frames (so the pause screen stays 16:9).
  The pause screen draws nothing (the last mission picture stays up), and later the HUD
  rule no longer covered it: now a frame with no GPU commands keeps the choice as it was.
  Culling: polygons are clipped by their (narrowed) screen positions, so the extra
  width is drawn; checked in the training arena by turning (walls, floor and pillars
  reach the 16:9 edges). Ov206 8005E584's per-object test (func_80068174) checks
  world-space boxes, not the view. Outdoor stages not yet checked.
- Widescreen HUD (wshud.c): hooks "hud" (ov206 80050AE8, ov207 800513F8 untested) and
  "hudmsg" (ov206 80053818, the radio box) run on entry and exit (new `exit` flag in
  hooks.txt: the recompiler wraps the function). On exit the packets written since
  entry (the allocator pointer at GLOBAL +8) are read back, overlapping ones grouped,
  and each group anchored left / centre / right by its centre's third of the screen.
  The DMA walker publishes the packet address; polygons from those packets are
  narrowed by 3/4 around their anchor in hi-res pixels (only above 1x). Lines and
  polylines too: the radar's disc is one textured quad, but its view square and
  blips are polylines in the same packets (they were left wide and off-centre). The
  lock sight is drawn through the GTE (3D), so it is already right. Engine 208 (likely
  versus, its HUD routine runs twice) is not handled.
- Overlay: Dear ImGui (SDL3 + SDL_Renderer backends) in `overlay.cpp`. It edits the
  ini line by line (`input_ini_set`, keeping comments; missing sections are added)
  and reloads the bindings; tested in `input_test`.
- Not done: a depth buffer.

## Distant detail notes

- Objects are drawn part by part by ov206 800591C4 / 800660AC (ov207 80058BAC /
  80065544, ov208 80058360 / 80065380), which take a model base on the stack
  (sp+0x14 / sp+0x18). The caller (ov206 8005E584) passes 0 when the object is
  within 0x1000 of the camera on every axis; otherwise, if the object's model table
  has a cut-down set (flags at table +4: bit 2 = has one, bit 1 = second set), the
  part count (x2). Engine 208 always uses count x2 there. Found by profiling GTE
  projections per caller, disabling candidate functions one at a time, and logging
  the drawer's arguments against the player-enemy distance (switch at about 5000).
- `lod` hooks zero the base when full_detail is on.
- The player is `player_obj` (game.txt), the first machine record (0x170 bytes each; US
  801A26B8, Europe 801A2D80), not any record with side flag 1: in Guard Freight Train the cars
  (sc016, spawned into the slots of destroyed planes) are on the player's side and run the
  same update, so the player hook turned them with the mouse and they left the track. Checked
  against the original in an emulator (planes moved in front of the player, armour 1): the
  cars stop at the same places, to the unit.
- Draw distance: ov206 800619DC draws the mission's objects (trees, crates, buildings, radar
  dishes) and asks 80062604 first whether each is near enough: its depth in view against
  (+0x34 & 0xFFF) << 4 of the root scenery record (flag 0x4000 at +0x30; else 0xFFFF). The
  `drawdist` hook lifts the limit with full_detail. Remove Gun Emplacement Parts (US): trees
  on both islands from the drop-in, as far as the original shows them only close up; the
  game still makes 36-37 pictures per 100 vblanks with ~40% more vertices.
- Pieces with a distance of their own: US ov206 8005CE3C (Phantasma ov202 8005B0D4) draws the
  pieces of scenery listed for the player's one, and leaves out those with flag 0x1000 (+0x30)
  that are further away than +0x34 & 0xFFF; what stands on them goes too. Phantasma's first
  mission left out 44 to 72 of 321, Remove Gun Emplacement Parts (US) 6 to 9 of 140 (a tower
  on the sea wall appeared late). The `pieces` hook takes the flag away while they are drawn,
  with full_detail.
  Those on screen are first noted in two lists on the stack, for 128 near and 192 distant
  pieces, unchecked. With everything drawn in 16:9 Phantasma's first mission came to 185, so
  `piece` and `piecelist` move the lists to the extra memory behind the first packet buffer.
- Scenery boxes: a piece of scenery is drawn only if its box (in its record: y from +0x1A to
  +0x22) is on screen. Some boxes are too small in the game's data: the arena's trench
  pieces are 312 deep, their boxes 62; three sewer models are 250 too low at the top, one
  bridge model 7. Looking down, such a piece was dropped while still in view, but its glow
  was drawn: a dark floor (in the original too, at any setting). With full_detail the
  `tilebox` hook widens the box to the model's real height for the test.
- Only mission 1 (engine 206) was tested; 207/208 use the same code layout.
- Sub-pixel positions (`subpixel`), carried through the game's code (the idea of PGXP):
  the GTE numbers every vertex it projects; that tag travels with the SXY word through
  registers, RAM and the scratchpad (recomp.h "tags", emitted by recomp.py for word
  loads, stores and moves) to the GPU command. It counts only while the word still equals
  the one projected, so stale tags are harmless. Covers 91-97% of polygon vertices.
- Before, positions were looked up by the SXY word alone. Vertices that share a pixel got
  each other's position: 27-35% of vertices were off by ~0.45 px. NCLIP used them too, so
  above 1x the game drew other polygons, ran at slightly other times and a scripted fight
  went differently. Now pictures at 1x and 4x show the same fight and the same save card.
- The position is computed from the unrounded view-space vertex: the GTE divides whole
  units, and near the camera one unit is several pixels.
- Joining (interp.c): pieces that meet in the world but have their own matrices project a
  little apart, which the shared lookup had partly hidden. Vertices of different objects
  within reach and at the same depth are put in one place. Without the depth check, parts
  of the player's AC stuck to floor corners behind them.
- `AC_GAPS=1` clears the picture to magenta in missions, to show gaps. Slivers (4 px wide
  at most) per picture at 4x, before -> now: training arena 259 -> 135, sewers 1922 ->
  1661, bridge and sea 1512 -> 1160. The last two include thin strips of open background.
  What was left was mostly hairlines, where a corner lies on a neighbour's edge (the 1x
  picture has them too): closed by the borders below.
- Borders (gpu.c seam_borders): polygons at least 24 native pixels wide or high whose
  corners are all projected get a strip along each outer edge in the edge's own texels,
  a quarter native pixel wide. The game draws back to front, so no depth buffer is needed;
  outlines grow by that much. Slivers per picture at 4x: arena 135 -> 12, bridge and sea
  1160 -> 635, sewers 1666 -> 1598; what is left in the last two is nearly all real
  background. `AC_SEAM=0` turns them off to compare.
- Borders only on scenery in missions: not on machines (corners marked by the nocull hooks)
  and not in the garage or shop. Part models sit on tight texture atlases; a border painted
  over the next face showed the texels beside it as dark lines (LN-3001 legs, sideways).
- Water is averaged with the black behind it, so overlapping would leave a bright line.
  A stencil buffer marks water polygons and their borders (5/8 native pixel): a border is
  drawn only where there is no water yet, and later water skips it. Not in the software
  renderer, which still shows those lines.
- Perspective-correct textures (`perspective`): the tag also gives each corner's 1 / depth
  (`interp_unit`). When every corner of a polygon has it, u/z, v/z and 1/z are interpolated
  and divided per pixel, in both renderers; otherwise the texture stays affine. Positions
  are untouched, so it opens no gaps. The result is clamped to the triangle's texture
  rectangle: with MSAA the sampled centre can lie outside the triangle. Vertex colours stay
  affine. In the training arena the far tile lines zigzagged without it; the bend that
  remains beside the yellow trench is in the model (tiles there slope 250 units down).
- Remaining gaps on far ACs are parts thinner than a hi-res pixel (they fill in at 8x).
  The real fix is anti-aliasing / supersampling, best done with the GPU renderer (M7).
- Flickering holes in far ACs: not the primitive buffer (no parts skipped) and not
  far-path precision (forcing the near path changed nothing). Partly one-sided plates
  seen from behind: `nocull` hooks on the 12 NCLIP helpers of the model drawers make
  them two-sided (`double_sided`). The rest is the models' thin shapes at sub-pixel size.
- Two-sided on every model let back faces show through near models (the player's rifle,
  arm and back parts at some angles): with no depth buffer the game's back-to-front
  sort assumes culled back faces. Now only objects the game itself counts as distant
  (the lod hook's original value is the cut-down base, i.e. > 0x1000 from the camera)
  are two-sided; checked: the player's AC is identical to one-sided, the far enemy
  keeps its filled-in chest.
- Emulated time is counted in CPU instructions, so enhancements that make the game draw
  more cost it time. Measured: the update count shifts by at most one in ~3000 frames,
  enough to make a scripted fight diverge but not a slowdown.

## Smooth motion notes
- interp.c, with gte.c (vertex keys) and glr.c (recording, replay). The game draws a
  picture into one buffer while the other is shown, in two linked lists, and switches
  every 2-3 vblanks (44 pictures per 100 vblanks in the first mission).
- Vertex identity: rtp() keys each projected vertex by the model vertex: the address
  lwc2 loaded its VXY from (recompiler: `gte_lwc2`; 0 if set by mtc2) and its model
  coordinates. A polygon's
  corner finds its key by its tag (see the sub-pixel positions). Earlier the screen word
  was the link, which lost every word two vertices shared.
- Copies of one model (floor tiles, buildings) share keys, so a whole instance (the
  vertices projected with one matrix; a ctc2 to RT/TR starts a new one) is matched at
  once: each vertex votes for the instance of the nearest vertex with its key in the
  previous picture, within 64 native pixels. Earlier versions went wrong by telling
  copies apart by draw order (tiles slid and opened gaps when the set of drawn tiles
  changed) and by matching each vertex alone (one tile's corners went to different
  copies: stretched floor strips).
- A polygon moves only if all its corners but one at most are matched.
- A picture where over 8% of the vertices found no match within the limit (a camera
  snap, a cut) is shown as it is. In-between frames start from the
  game's own clear colour, and the real picture is put only where nothing was drawn
  (stencil), so a gap between moved polygons does not show. Starting from the real
  picture blended water onto itself: the sea flickered between brightness 38 and 51.
- Fixed scenery does not use that matching. Near the camera a floor corner moves further
  than 64 pixels between pictures, neighbours got different answers, and dark lines
  flashed across the floor (worst at the centre of the training arena). Now interp.c
  solve_camera works out the camera's movement D from the objects' matrices, and the
  replay projects scenery from a camera part of the way back (glr.c move_fixed), so what
  touches keeps touching. Moving things keep the matching above.
- What the matrices look like: near ground is assembled in the scratchpad (VXY loaded from
  1F8000xx) and drawn with the bare camera rotation, which gives D's rotation. It is at
  1/4 size without its matrix showing that (measured, `ground`). Far tiles have matrices
  of length 1/8 or 1/4; rounding puts them ~40 units off at 10000, which matters when a
  tile switches between its near and far form. Matrices are ~0.2% off a pure rotation,
  so D is made with the true inverse. The sky has a fixed translation: not scenery.
- Under the new picture the replay first draws the previous one's scenery from the same
  camera: the strip at the screen's edge when turning, a trench wall just stepped past.
  There the new picture's solid pieces must stop where its own screen ended (clip distances,
  glr.c clip_to): they reach further, but the glow on them was dropped out there, and they
  covered the older, complete ones (a dark patch). A stencil bit (OLD) marks what the
  previous picture still shows, so each picture's glow goes only on its own floor.
  The glow itself is not cut: it lies nearer than the floor and would end elsewhere.
- The trench floor glows: two adding layers (blend modes 1 and 3) over a darker surface. A gap
  in them is a dark line, also in the game's own pictures where near and far tiles meet.
  They get borders like water does, with stencil bits per blend mode; only on scenery, as
  explosions and shots overlap by design.
- `AC_GAPS=1` leaves gaps in in-between frames magenta too. It cannot show gaps in the
  glow. Walking round the arena's centre at 8x: 701 -> 12 magenta pixels per frame.
- Coverage in the training mission: about 55% of polygon vertices are matched to the
  previous picture: all 3D models, walls and floor. The rest: the HUD, 2D effects
  placed around one projected point (boost glow, flashes), and a flat panel behind the
  far wall (`AC_INTERP_DEBUG=1` paints polygons without a match magenta; `AC_INTERP_STATS=1`
  prints the shares). Unmatched vertices of a partly matched polygon move with its other
  vertices. The offset
  is decided once per (joined) position per picture and reused by every polygon there,
  unless that clearly disagrees with the vertex's own movement: decided per polygon (a fill-in or a rejected shape in one polygon, not in its
  neighbour), shared vertices split and cracks opened across the floor.
- A picture starts when the drawing area moves to the other buffer; glr then records
  every batch (with each vertex's offset to the previous picture) and fill. On video
  frame j of a shown picture (j = 0 at the switch), the shown buffer's recording is
  drawn again into a picture of the display's size with offsets scaled by 1 - (j+1)/n,
  n = average frames per picture (smoothed: it alternates 2 and 3); positions stay on
  whole hi-res pixels. Textures are read from VRAM as it is then (an animated texture
  can be one step ahead). Copies are not replayed (none in missions).
- Cost: about 0.7 ms per in-between frame at 8x with 4x MSAA. Shows the game up to one
  picture (2 frames) late. Game state is untouched (save card identical at 4x).
- Headless runs default to off (`--smooth-motion 1` turns it on; `AC_SHOTS_FROM=N` makes
  `--shots` start at frame N, for frame-by-frame dumps).

## Stray voice lines (PAL music timing)

- The mission music player (ov206 8004E190; per-frame check 8004DFEC, 207 8004E208,
  208 8004E0EC) restarts or mutes an XA track at a deadline: clock (vblanks, main
  8004A60C) + table length (tenths of a second, table at 80031D28) * 6. That is 60 Hz;
  on this PAL version tracks overran by 20%. Mission 1's track is 149.0 s of audio
  (channel 0, LBA 125-22469) but restarted at 180 s; in between the drive played the
  next channel-0 audio on the disc (LBA 22797+, other voice lines), heard by the user.
- `music` hooks scale each new deadline by 5/6 (150.2 s for that track; a 1.39 s voice
  clip gets 1.58 s). Checked by logging the deadlines; the clips the game streams match
  the table lengths at 60 Hz.

## M7 notes

- Design: native VRAM stays authoritative and CPU-drawn at 1x (the game reads it back,
  so gameplay cannot depend on the renderer); src/runtime/glr.c mirrors drawing into a
  1024S x 512S RGBA8 target on the GPU in place of the CPU hi-res copy `hv`.
  Textures/CLUTs come from an R16UI copy of native VRAM, uploaded in 16x16 blocks only
  when a primitive is about to read a changed block (queued draws are flushed first).
  The fragment shader repeats gpu.c's texel()/modulate() in 5-bit colour.
  Semi-transparency by GL blend modes; textured semi primitives in two passes (opaque
  texels, then STP texels blended). Sprites are one quad, lines S x S blocks per pixel,
  fills scissored clears, copies blits via a scratch target, CPU uploads quads that
  read native VRAM when the transfer ends. The game never sets mask bits (checked
  through boot, mission, garage, save), so they are ignored.
- Polygon positions are snapped to whole hi-res pixels, as on the CPU path. With
  exact float positions, neighbouring polygons that should meet overlapped by a sliver
  and additive (yellow floor) polygons showed bright seams.
- Presenting: the window is SDL + OpenGL 3.3 core (ImGui's opengl3 backend for the
  overlay). The GPU picture is shown straight from the hi-res target (the shown VRAM
  rows are consecutive, also interlaced); software and 24-bit movie frames are uploaded.
  Headless runs open a hidden window only with --renderer gpu above 1x; dumps read the
  hi-res picture back.
- Checked: mission + garage save at 4x, every 100th frame: menus and briefing identical,
  mission frames 0.00% of pixels off by more than 24/255; the garage title glow (a
  feedback effect) drifts a little (0.13%) from blend rounding. Save card identical
  across 1x, software 4x and GPU 4x (re-checked with tools/save_test.sh; the
  same presses work at every scale). Speed at 8x in the fight: ~2 ms/frame vs ~15.
- Anti-aliasing: the hi-res target is a multisampled renderbuffer (2/4/8 samples,
  default 4; capped by GL_MAX_SAMPLES and 512 MB), resolved into the shown texture
  once per frame (only the displayed region). Fills (scissored clears), uploads and
  copies (same-size MS-to-MS blits through an MS scratch target) keep working on it.
  Transparent texels are discarded, so cut-out texture edges are not smoothed.
  Presenting with the linear filter averages up to 8x8 bilinear taps per window pixel
  when the picture is shrunk (supersampling when the scale exceeds the window).
  Checked: edges smooth, no seams, garage menus intact, save card identical at 8x with
  MSAA; no measurable cost at 3x or 8x.
  The +0.5 hi-res shift that makes GL's pixel-centre rule match the PS1's is left out
  with MSAA: with spread sample positions the shifted bottom edge still covered some
  samples of the next row (a dashed line under the "Now Loading" picture at 4x/AA 4).

## CRT look and smoothed textures (glr.c)

- The CRT shader is our own. It was tuned against crt-royale's default preset (GPL: only
  its look and setting values were used, no code) on the same 1x arena frame at 2880x2160:
  mean light per area within about 15%, and nearly the same contrast between lines and gaps.
- Steps: one row per TV line (averaged over the line's height), an optional full-height copy
  (for `crt_softness` below 1), a small blurred copy (glow), then a bell-shaped beam per line and colour
  that is thin when dark and wide when bright, in linear light. The mask gives the light its
  dark stripes lose to the lit ones, so the picture doesn't get darker.
- About 2.5 ms per picture at 4K. `AC_CRT_SHOT=WxH` with `--set crt=true` makes headless
  dumps show the look at that size (needs the gpu renderer above 1x).
- Smoothing is in the drawing shader: texels are mixed after the palette, transparent ones
  left out, and the outline is cut at half coverage, so letters stay sharp. On 3D polygons
  texel centres are at whole coordinates: tiles that use 0-63 then meet without a step.
  Menus are told from missions by `aim_in_mission`; pictures from text by size and depth.
- Off, the 8x picture is identical to the version before.

## Machine parts by depth (glr.c, draw_machine)

- Bug in the original: the light caps of the player's boosters blinked out while looking up or
  down. The game sorts polygons by average depth; the cap's and the socket panel's averages are
  nearly equal, so their order flips with the angle. Where they overlap, the cap is 2-4% nearer.
- A depth buffer for solid polygons of machines only. They are known by the `nocull` hooks
  (NCLIP in the drawers for ACs, MTs and props), which mark the matrix in use
  (`interp_mark_machine`). Depth comes from the exact projection (`interp_unit`).
- A polygon is rejected only where the one already there is more than 0.4% nearer; closer
  together than that the game's order counts (plates and markings in one plane). Other solid
  polygons reset the depth; see-through ones are drawn as before.
- Checked with it on and off at 2x: arena (with smooth motion), sewers and garage. At most
  0.2% of the pixels differ, and the 16 largest differences were all for the better; the garage
  is identical. No measurable cost at 8x.

## Full packet buffers (hook "packets")

- The game puts a picture's drawing commands in one of two buffers of 114 KB (132 KB in
  engine 208) and skips what no longer fits. With `full_detail` and widescreen Reclaim Oil
  Facility filled them: tiles of the sky (drawn last) turned black in 45 of 261 pictures, and
  distant enemies shrank to one small box (the rest of their parts missing).
- `packets_move` (aim.c) gives the buffers 960 KB each, at 80600000 and 80700000: the last
  2 MB mirror of RAM is memory of its own here (`PSX_RAM_EXTRA`). It can't be higher up: bit 23
  in a packet's link means the end of the list.
- 0 of 261 pictures black afterwards. Where the old size was enough nothing changes: training
  arena, every 100th picture of a whole run identical. Engines 207 and 208: not played.
- `tools/save_test.sh` with no options loses its fight (it did before this too, since the
  correction to the auto-aim test aid); with `--scale 4 --renderer gpu --antialias 4` it
  still gives the usual card.

## Garage and menus in 16:9 (glr.c, "menus in widescreen")

- All of the garage's and main menu's screens start with the same background: 5 x 4 tiles of
  64 x 64 (op 64h, uv/clut 3857C000h, page 448,0). `rect` (gpu.c) knows it by that, draws a
  column more on each side, and `glr_wide_begin` marks that buffer's picture as wide until the
  buffer is filled again. No other screen has these tiles, so title, load menu, movies,
  loading and the mission report stay 4:3 by themselves.
- A wide picture is narrowed to 3/4 around x = 160 in the hi-res copy only (as missions are)
  and shown 16:9. Clip rectangles are narrowed too, except where they are the screen's edge:
  sliding titles and the ring's icons come in from the new edge. Untextured polygons over the
  whole width (fades) go on to the sides.
- Not in the software renderer, nor at 1x (columns would be lost).
- Checked at 2x to 8x, with MSAA and the CRT shader: all entries of the main menu, every garage
  page, briefing, sortie, option and save screens, and the return from a mission. With
  widescreen off 76 of 76 pictures are identical to before; the save test's card is the same.

## Black line at the bottom left in Reclaim Oil Facility

- The game rotates a palette of 13 colours at 1, 507 in VRAM (two 1-pixel-high uploads per other
  picture), which is inside the second screen buffer: row 251 of 256, hidden by a TV's frame.
  Nothing draws with it. `stray_palette` (gpu.c) keeps such uploads out of the hi-res copy; at
  1x the line is still there, as in the original.

## Linux port

- Ubuntu 26.04 (WSL 2), clang 21. The recompiler gives the same 184 files there. SDL3 and
  ImGui are built from source (`cmake/libs.cmake`, now on Windows too), since vcpkg would build 73 packages.
  `-fno-strict-aliasing`, as clang-cl behaves.
- Checks: 1x reference pictures 9 of 9 the same as on Windows; save test at 4x with MSAA and
  smooth motion gives the same card, and its 79 pictures match up to rounding (at most 0.04%
  of samples off by more than 8 of 255). X11 and Wayland windows, CRT shader, sound.
- What Mesa showed that NVIDIA's Windows driver had let pass (all in glr.c):
  - `gl_ClipDistance` indexed by a variable needs a size in the shader: no picture at all.
  - Pieces stay cut after `glDisable(GL_CLIP_DISTANCEi)`, so smooth motion had a strip of the
    later picture at the screen's edge. The shader now switches it (`u_clip`).
  - Mesa on D3D12 (only in WSL) blends with the colour part of `glBlendColor` where its alpha
    is asked for; both are set now.
- Not tried: a real Linux PC with its own AMD, Intel or NVIDIA driver, or a gamepad there.

## Volumes (spu.c, Sound tab)

- Music is of two kinds. In missions it is streamed (`BGM00/01.XA`), in the menus and garage
  it is sequenced and its notes are SPU voices like the effects.
- Streamed: on this disc all music is stereo and all speech (`CPU*.XA`, `TALK*.XA`) mono; the
  movies (LBA from 130930) are stereo too and follow the overall volume only.
- Sequenced: the sound library keeps 52 bytes per voice; the halfword at 80040FAE + 52 * voice
  is 21h for a single sound (SsUtKeyOn, 80021544), else the sequence. Read at key-on.
- Gain is the square of the slider. It is applied after everything the game can read back,
  so emulation is unaffected: pictures the same, and at 100% the sound is byte for byte as
  before. Checked by recording menus, garage, briefing and two missions with each kind alone.

## Lock markers (marker.c)

- The markers (206: 80052078, 80052384, 800526C8, and the dot 800525A8) and a lamp's glow
  (206 8005EAF4) are not projected by the GTE's RTPS: the game transforms the point with
  MVMVA and divides itself. So the widescreen narrowing in gte.c missed them: they were 4/3
  too far from the centre and too wide. Their packets are now narrowed around the centre.
- The original also moves a lock marker only a quarter of the remaining way per picture
  (record +C/+E), so it trails by several pictures while turning. With smooth motion on the
  hook writes the target's place there first, and the marker gets an offset to its
  previous place like the 3D vertices have; with it off the trailing is kept.
- Checked: turning while locked in mission 1 (4:3 and 16:9), 16:9 in the sewers and at the oil
  facility: only the markers differ; smooth motion off in 4:3 gives the same pictures as
  before, and the save test's card is the same. Not seen in a test: the lamp glow, and the
  markers of engines 207/208 (same code, other addresses).

## Area map in 16:9

- Select in a mission runs 206 8008DD64 until it is pressed again; neither HUD nor ACs are
  updated, so the map was taken for a screen outside missions and shown 4:3. Hooks `map` and
  `mapdraw` (8008DA78, one picture) now say it is open, and its pictures are widened like the
  menus' (glr.c), so text keeps its shape and more of the map shows at the sides. One more mission
  picture is built after the map opens: the switch waits for the first `mapdraw`. At 1x and in
  the software renderer it stays 16:9 as missions are, with wider text.
- Smooth motion replayed a picture from before the map for a few frames when it closed: a
  picture that isn't recorded now drops the older recordings.

## One folder per disc

- Groundwork for the US release, Project Phantasma and Master of Arena. Everything that
  depends on the disc is in `config/<disc>/` (`ac1-eu` so far): splat configs, entries,
  symbols, `hooks.txt` and `game.txt`. What is made from the disc goes to `build/<disc>/`
  (`disc`, `fdat`, `split`) and `src/recomp/generated/<disc>/`; CMake builds in every disc found there; the
  program picks the one in game/ at start (C names prefixed per disc, `ac1_eu_...`;
  hook numbers shared in `src/runtime/hooks.h`). The older paths below (`config/main.yaml`,
  `build/disc/...`) now sit in those folders.
- `game.txt`: the disc's title, region, volume ID, program and PAL flag, and every game
  address the runtime used to have written in: overlay slots, Human Plus, the weapon panel,
  the language menu's return addresses, the PAL music fix, the sound library's voice table.
  `tools/recompile.py` turns it into `game_info.c`; the runtime reads it as `GI->...`
  (`src/runtime/game.h`). An address left out is 0: the feature is skipped for that disc.
- Hardware addresses (1F80xxxx) and the GPU/texture checks for widescreen are not in it:
  they are the same machine, and whether the US disc's screens match is for step 3.
- The setup scripts find the disc by its volume ID in `config/*/game.txt`.
- Checked identical to before: the 1x reference pictures, the save test's card, 157 mission
  and area map pictures (16:9, smooth motion, Human Plus 2) and the whole RAM in a mission.

## One program, several discs

- Every disc in `src/recomp/generated/` is built in. Each disc's C names start with its
  folder name (`ac1_eu_main_80011000`, `ac1_eu_modules`), hook ids are shared
  (`src/runtime/hooks.h`), and the generated `games.c` lists the discs. `main.c` opens the
  disc image, finds whose program is on it, and `runtime_select_game` switches the
  overlay slots and module tables to that disc before boot.

## The US release (ac1-us, SCUS-94182)

- The US engines are FDAT.T entries 201-204 (Europe: 205-208; Europe has four language
  files at 201-204) and load at 8004ADA0 (Europe 8004B418); the scene modules at 801C4B40
  (801C5208). They keep the European module names (ov205-ov208) so hooks carry over.
- `tools/match_disc.py` lines the two discs' code up (difflib over instruction words with
  their addresses masked; 97-99% of each module matches). A code address maps through
  the matching run it lies in, checked against the calls to it within the same module
  (overlays share addresses). A data address maps through the instructions that build it
  in matching code (lui + low half, gp-relative, jal targets), by majority.
- `tools/port_disc.py ac1-eu ac1-us` writes config/ac1-us from config/ac1-eu with that:
  game.txt addresses, hooks.txt, entries, symbols, main/engine splat configs. The Human
  Plus count comes out at 80039D20, the address of the known US cheat code.
- Not carried over: the language menu (the US disc has none). The PAL music fix is off on
  60 Hz discs (`pal 0`).
- Checked: boots, intro skip, menus, New Game, the entrance test mission with HUD, area
  map (menu style), Human Plus addresses. Still PAL timing (50 Hz, 256 lines): step 4.

## NTSC timing

- The console's video standard follows the disc (game.txt `pal`): `runtime_select_game`
  sets 50 frames of 314 lines (PAL) or 60 of 263 (NTSC), rounded as the runtime always
  has. The vblank, timers (hblank), GPU status line bit and frame pacing use them.
- The picture window: PAL lines 23h-123h (256 lines), NTSC 10h-100h (240); the GP1 reset
  defaults follow. The target marker's screen centre is 128 (PAL) or 120 (NTSC) lines down.
- Sound is made per system clock cycle, so it keeps real time at either rate. The PAL
  music fix stays off on NTSC (its deadlines are right at 60 Hz).
- US checked: 320 x 240 picture, the mission timer runs 6.67 s per 400 frames (60 Hz).
  Europe unchanged (reference pictures, save, mission pictures and RAM).
- With both discs in game/, the one with the lowest `rank` plays (the US one: its saves
  carry over to Project Phantasma); `--disc ac1-eu` picks the other.

## Project Phantasma (acpp-us, SLUS-00670)

What the disc holds (compared with AC1 US):

- The same layout: GG/BGM, GG/COM/FDAT.T and RTIM.T, GG/MS part archives, GG/P0-P3, GG/STR.
  The program is SLUS_006.70 (176 KB; AC1's is 168 KB).
- FDAT.T has 207 entries (AC1: about 210, laid out differently). Six engines at 201-206,
  all loading at 800490D0 (AC1 US: four at 8004ADA0). 20 mission modules (entries 0, 5,
  ... 95, each followed by its data) at 80097A38, where AC1 loads scenes at 801C4B40.
  Entries 100-190 are small modules (2-6 KB) in groups of four, one per engine it seems;
  their load addresses vary and need checking by running the game.
- Code matching against AC1 US (instruction words, addresses masked): the program 68%,
  the engines 62-75% (201 vs 201: 62%; 202-204: 73-75%; 205 is closest to AC1's 202,
  206 to its 203/204). The same engine reworked: far more than a reskin, far less than
  AC1 Europe vs USA (97-99%). Addresses can be carried over where the code matches; the
  rest is found by hand.

Steps:

1. Configuration: config/acpp-us with game.txt (no addresses yet: every feature that
   needs one is skipped), the program's and engines' splat configs, the mission modules,
   and the small modules once their load addresses are logged from a run.
   Done: config/acpp-us. The program's code runs from the first `jr ra` after its pointer
   table (168C) to 23610, bss 8003C000-800490D0; gp 8003BC7C. Engine code starts at the first
   function, which loads a global before its stack set-up (8 bytes before the first `addiu
   sp`; 201 starts right at it), and ends at the last `jr ra` (201: at 6ADB8, a table with
   `jr ra`-like words follows). Mission modules: FDAT.T 0-80 every 5 and 95 (`scene_entries`
   in game.txt; 85 and 90 are not on the disc). Everything reassembles byte for byte and
   recompiles (main 742 functions, engines 594-1139, missions 47-116). With nothing
   Phantasma-specific turned on it already shows the logos and plays the intro movie.
   Still open for step 2: the engine slot (up to 800CF0D0 for 201) contains the mission
   slot (from 80097A38), which the runtime's lookup does not allow for yet, and the small
   modules (100-190).
2. Boot to the title screen and menus with nothing game-specific turned on; find what
   the recompiler or runtime still assume about AC1 (module tables, the overlay loader).
   Done: the title, menus, shop, garage, saving and loading, the first mission (to its
   report and back) and an Arena match run. What had to change:
   - The controller: Phantasma never calls InitPad/StartPad, its library drives the port
     itself. src/runtime/sio.c emulates the port with a digital pad on it.
   - The memory cards: its library looks "bu" up in the BIOS device table (0x150) before
     firstfile and reports no files without it; bios.c now has that table.
   - Functions only a pointer table names, merged by splat into a neighbour that ends in a
     call which never returns (80055EB8): recomp.py makes every address in a module's data
     that lies inside a function an entry point. Two in Phantasma, none in AC1.
   - The mission slot inside the engine slot: the runtime looks in the inner slot first.
   - The small modules (FDAT.T 100-197): one version per engine, linked for the end of it
     (800904B0 for 203, 8008F5D0 for 204, 8008F828 for 206, 800956F0 for 205), in a slot of
     their own. The Arena loads them (first match: 205 with 102). Seven files are linked
     for 801C9DD8, which no code refers to, and are left out. Modules with little code get
     their pointer table in the fingerprint, as one was a part of another.
   Not tried yet: the other missions and Arena opponents, engines 203, 204 and 206, VS
   mode, importing an AC1 save, sound.
3. Carry over hooks and addresses from ac1-us with match_disc/port_disc where the code
   matches; check the rest by hand (Human Plus, weapon panel, music, voice table).
   Done: config/acpp-us/hooks.txt (89 hooks) and the addresses in game.txt. match_disc does
   not line these discs up (another compiler version, reworked code), so tools/match_funcs.py
   compares each hooked routine with every function of every engine by its instructions; the
   globals were read by hand. The records are laid out as in AC1. What the runtime assumed:
   - One address for the player's machine. Each engine has its own, so it is now the `player`
     hook's GLOBAL. AC1's engines 207 and 208 had the wrong one (mouse aim and invincible
     would not have worked there); not tried, as they seem to be for matches by link cable.
   - Which engine keeps the weapon in use at a fixed address (`weapon_fixed_hud`); the
     others go through a pointer (`weapon_ptr`).
   - 52 bytes per voice in the sound library's table; here 54 (`voice_size`).
   Checked in the first mission (202) and an Arena match (205): mouse aim, invincible, freeze
   enemies, Human Plus, aim assist hits, full detail, the area map's 16:9, skip intros,
   weapon switching, the music/voices/effects volumes (each mutes only its own). Not run:
   the hooks of 203, 204 and 206.
   Found: a new game on the US discs (AC1 too) has circle for the left weapon and triangle
   for switching weapons; Europe has them the other way round. The default keys and mouse
   buttons follow Europe in missions. US cards made by tools/convert_saves.py keep the
   European layout, so a fixed swap would be wrong for them: the runtime reads the layout
   from the player's data (`pad_layout`, eight pad masks) and, when it is the American one,
   swaps the two for the keyboard, mouse and the gamepad's triggers and shoulders.
4. The improvements per screen: 16:9 menus and missions, smooth motion, the target
   marker, the area map.
   Done. Every menu page, the briefings, the first mission, an Arena match with its replay
   and the area map looked at in 16:9 next to 4:3, with the GPU renderer. Most fitted as it
   was. What didn't:
   - READY, GO, WIN/LOSE, CONTINUE? and the replay's captions are drawn outside the HUD's
     routine, and were 4/3 too wide. Hook `hudmid` (203, 205, 206) is like `hudmsg`, but
     narrows everything around the centre: the captions are letters side by side, which the
     thirds would pull apart, and the replay's YOU and COM labels are placed by the CPU as in
     a 4:3 picture. Full-width fades are left alone; the HUD, called from inside, ends the
     pass and starts its own.
   - PAUSE, in AC1 as well: one polygon on the stack, sent with the library's DrawPrim and so
     in no packet buffer. Hook `drawprim` (all three discs).
   - "!!! WARNING PRIM OVER !!!" over the mission: the makers' own check for a packet buffer
     less than 4 KB from full, by the old size. The buffers are larger here (see "Full packet
     buffers"), so `packets_move` empties the text.
   Smooth motion: the camera is known in nearly every picture, 89 to 100% of the moving
   vertices matched; the marker stays on its target while turning. AC1 EU as before (9 of 9
   pictures, the same card). Not run: 203, 204 (split screen: its HUD and READY stay wide) and
   206, later missions and opponents, the WIN picture.
5. Saves: Phantasma imports AC1 US saves from the memory card, so at first it used
   saves-us/ too, as on a console. Now it has its own cards, see below.
   Done. The import worked as it was: LOAD GAME (title) and LOAD DATA (System) list AC1 US
   saves after Phantasma's own, converted European ones too. The pilot, the machine and its
   parts come along and 100,000 is added to the money; the ranking and the mission record
   start anew. Phantasma saves under its own name (BASLUS-00670), so AC1's saves stay, and
   AC1 lists only its own. A card with 15 saves has no room ("Not enough space on Memory
   Card."): use the other slot. Checked: first save on a blank card, a new save next to AC1's,
   overwriting, loading from both menus, the imported machine in an Arena match.
   Fixed: two programs on the same cards. memcard.c read a card once at the start and wrote
   all of it at each save, so with AC1 and Phantasma open together the second to save wiped
   what the first had saved (reproduced). Now every access first reads the file again if its
   time has changed. Not tried: the emblem files, Human Plus carried over.
   Own cards: two full AC1 cards left Phantasma no room, so it now has saves-phantasma/
   (game.txt `saves`), and slot 2 can hold one of AC1's cards instead (`import_saves`, the
   setting "Card in slot 2"), read only: memcard.c refuses every change to it. The choice is
   not kept for the next start. At the first start, with no cards yet, the game's own saves on
   AC1's cards are copied over. The game reads a card's list each time a slot is chosen, so it
   needs no word of the change; but a list still on screen is the old card's, and an overwrite
   from it would have hit a save of the same name on the new one. So nothing opens on the new
   card until its files have been listed. A change waits while a file of the card is open.
   Checked: the copy (same data), import from card 1 and save to slot 1, "Save failed." for a
   new save and an overwrite on AC1's card (file unchanged), changes with the list open.
   Master of Arena can use the same with Phantasma's cards.
6. Play test.
   Found and fixed so far:
   - Objects appearing late in the first mission: see "Pieces with a distance of their own".
   - Arena replays differed from the fight: the game records the buttons of every update and
     plays the fight again from them, and the mouse and right stick turn the machine without
     any. aim.c now keeps that movement too (hooks `replay`, `reptick`). Checked in one fight
     won by scripted aim, the mouse moved during the replay: position, heading and armour the
     same in all 1187 updates. Engines 203, 204 and 206 have the hooks but were not run.
   - 4:3 after an Arena fight, while the replay loads: the last picture stays up for about 3
     seconds, with no machine updated and only textures and palettes sent to the GPU. Those no
     longer count as a new picture (gpu.c g_gpu_cmds), and drawing scenery counts as being in
     a mission (hook `drawdist`).
