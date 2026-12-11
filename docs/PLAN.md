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
- [ ] M0: disc extraction ✅, EXE identified ✅, overlays mapped ✅, function split builds
- [ ] M1: recompiler emits C for the main EXE that compiles
- [ ] M2: boots to title screen (software renderer is fine)
- [ ] M3: in-mission gameplay, audio, saves (memory card to file)
- [ ] M4: SDL3 gamepad with both sticks, rebindable controls
- [ ] M5: mouse + keyboard aim
- [ ] M6: hardware renderer, upscaling, widescreen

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
