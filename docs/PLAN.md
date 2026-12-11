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
- [ ] M0: disc extraction, EXE identified, function split builds
- [ ] M1: recompiler emits C for the main EXE that compiles
- [ ] M2: boots to title screen (software renderer is fine)
- [ ] M3: in-mission gameplay, audio, saves (memory card to file)
- [ ] M4: SDL3 gamepad with both sticks, rebindable controls
- [ ] M5: mouse + keyboard aim
- [ ] M6: hardware renderer, upscaling, widescreen
