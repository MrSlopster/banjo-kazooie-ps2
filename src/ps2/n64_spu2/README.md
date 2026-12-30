# `n64_spu2` — Reusable N64 `libultra` / `n_audio` → PlayStation 2 SPU2 Hardware Synthesizer

A self-contained, game-agnostic C library that offloads Nintendo 64 `libultra` / `n_audio` software synthesis directly onto the PlayStation 2's 48-voice SPU2 hardware (reducing EE audio CPU time to `~0.0 ms`).

Zero game-specific dependencies live inside `src/ps2/n64_spu2/`. Any N64-to-PS2 port (e.g. *Banjo-Kazooie*, *Super Mario 64*, *Ocarina of Time*, *Majora's Mask*, *Star Fox 64*) can drop this folder in and write a thin ~150-line bridge to its audio driver.

## Architecture

| File | Role |
| :--- | :--- |
| `n64_spu2.h` | Public game-agnostic C API (`n64_spu2_*`, `n64_vadpcm_to_vag`). |
| `n64_spu2.c` | EE driver: 48-voice LRU hardware voice allocator across Core 0 + Core 1, 8-bank ring SPU2 Sound RAM VAG cache (~1.77 MiB) with safe bank eviction, deferred initial attacks, live FXMix routing, and single-RPC per-frame batching. |
| `vadpcm_to_vag.c` | Standalone N64 VADPCM (order 1–2, 9B/16-sample) & RAW16 → Sony VAG (16B/28-sample) transcoder with Sony's mandatory 16-byte zero lead-in block, 28-sample loop alignment, loop pitch compensation, smooth one-shot tail fade + silent loop park (`0x07`), and finite-loop unrolling. |
| `iop/n64_spu2_iop.c` | Minimal BIOS-safe IOP RPC server (`MODULE_RESIDENT_END = 0`, works on all retail PS2 BIOSes without `sdrdrv.irx`) with a 1 kHz linear de-zipper/envelope ramp thread, 48 kHz hardware exponential decrease sweeps, Hall Reverb setup, and strict RPC packet/SRAM bounds validation. |

## Quick Integration Guide

1. **Build the IOP module** (`iop/n64_spu2.irx`) with the PS2SDK IOP toolchain (`make -C iop` or out-of-tree into your build directory) and embed it alongside stock `libsd.irx` via `.incbin`.
2. **Initialize once** with `n64_spu2_init(&cfg)`:
   - Provide `rom_read(rom_addr, dst, size)` (reads verbatim big-endian N64 ROM wave bytes).
   - Provide optional `sif_lock` / `sif_unlock` callbacks if other EE threads use SIF RPC (`libmc`, `libpad`, `fileXio`).
   - Pass `libsd_irx` and `spu2_irx` buffers (or `NULL` if you load them yourself).
   - Check the return code (`0` = ready; `< 0` = fall back to software mixing).
3. **Drain your N64 audio frame** (e.g. `ALParam` queues in `n_alAudioFrame()` or `synthesis_execute()`):
   - Call `n64_spu2_voice_start()`, `n64_spu2_voice_stop()`, `n64_spu2_voice_set_vol()`, `n64_spu2_voice_set_pitch()`, `n64_spu2_voice_set_pan()`, `n64_spu2_voice_set_fxmix()`, and `n64_spu2_voice_step()`.
   - Call `n64_spu2_frame_update(0)` once at the end of the audio frame (or pass `frame_us` if not stepping sub-frame timestamps).
   - Skip RSP `Acmd` generation and software PCM streaming when active.

See `src/ps2/n64_spu2_bk.c` for a complete working reference bridge.

## Notes & Hardware Details

- **SPU2 Sound RAM layout (2 MiB)**:
  - `0x000000..0x00503F`: SPU2 hardware reserved
  - `0x005040..0x1BFFFF`: 8-bank ring VAG sample cache (~1,771 KiB)
  - `0x1C0000..0x1DFFFF`: Core 1 Hall Reverb work area (128 KiB)
  - `0x1E0000..0x1FFFFF`: Core 0 Hall Reverb work area (128 KiB)
- **Click/pop-free voice onset**: Every VAG starts with Sony's mandatory 16-byte all-zero block (`filter=0`) so hardware `KON` flushes prior `(s1, s2)` ADPCM predictor and 4-tap Gaussian state, and physical voices are allocated LRU across all 48 SPU2 channels.
- **Reverb**: PS2 SPU2 provides a per-voice 1-bit reverb send switch (`VMIXEL`/`VMIXER`) feeding a shared per-core wet return (`EVOLL`/`EVOLR`, default `0x1600`).
- **Debug logging**: Silent at runtime by default (EE thread-safe); define `N64_SPU2_DEBUG` for init diagnostics.
