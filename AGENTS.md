# AGENTS.md — Banjo-Kazooie PS2 Port

Instructions and invariants for AI agents and contributors working in this repository.

## Golden Rules

1. **Preserve the native N64 matching ROM (`us.v10`) byte-exact**:
   - Wrap every PS2-only change in shared game files (`src/boot/`, `src/core1/`, `src/core2/`, `src/<LEVEL>/`) with `#ifdef TARGET_PS2` (keeping the `#else` branch verbatim).
   - After modifying any shared game file, verify the native N64 build still produces exact SHA-1 `1fe1632098865f639e22c11b9a81ee8f29c75d7a` (`build/us.v10/banjo.us.v10.z64`).
2. **Never commit copyrighted data**:
   - Never commit `.z64`/`.v64`/`.n64` ROMs, extracted `assets/` or `bin/`, or built `.elf`/`.iso` files.
   - The `ps2stub` target embeds a 16-byte sentinel (`BKPS2ROM_STUBv01`) + zeros (`0xF19250` bytes) in `.bkrom` for the Web/CLI builders.
3. **Keep submodules clean**:
   - Do not modify `lib/ultralib` or `tools/n64splat` unless explicitly asked.

## Repository Layout

- `src/ps2/` — PS2 EE runtime shims (`os_pi.c`, `os_cache.c`, `os_sp.c`, `ps2_asset_convert.c`, `ps2_overlay.c`, `ps2_globals.c`, `ps2_memset_guard.c`, `vu1_draw.vsm`, `ps2_prof.c`, `ps2_irx.s`, `ps2_heap.s`).
- `src/pc/gfx/` — Fast3D display-list interpreter (`gfx_pc.c`) and PS2 VU1/gsKit backend (`gfx_ps2_rapi.c`, `gfx_ps2_wapi.c`).
- `src/port/Audio/` — `n_audio` HLE mixer (`mixer.c`, with EE MMI SIMD in `aInterleaveImpl`, `aEnvMixerImpl`, `aMixImpl`).
- `ps2/` — Custom `crt0.c` (clears only `_fbss.._end_bss` so `.bkrom` survives boot), `linkfile`, `Containerfile`, `setup-libs.sh`, `run-build.sh`, embedded IRX modules.
- `web/` & `tools/ps2/inject_rom.py` — Client-side GitHub Pages Web Builder and offline CLI ROM injector (ELF + bootable `BANJ_000.01` ISO).
- `.github/workflows/pages.yml` — Builds stripped `banjo-stub.elf.gz`, verifies zero ROM bytes, and deploys `web/` to GitHub Pages.

## Build & Verification Commands

```bash
# PS2 full ELF (requires baserom.us.v10.z64 in repo root)
podman run --rm -v ps2sdk-vol:/ps2sdk -v "$PWD:/src" -w /src localhost/bk-ps2dev \
  "sh ps2/run-build.sh VERSION=us.v10 TARGET_PS2=1 -j8"

# PS2 ROM-less stub ELF (no ROM required)
podman run --rm -v ps2sdk-vol:/ps2sdk -v "$PWD:/src" -w /src localhost/bk-ps2dev \
  "sh ps2/run-build.sh VERSION=us.v10 TARGET_PS2=1 -j8 ps2stub"

# Native N64 matching ROM verification (must match 1fe1632098865f639e22c11b9a81ee8f29c75d7a)
podman run --rm -v "$PWD:/banjo" localhost/banjo-kazooie \
  "cd /banjo && make -j4 && sha1sum build/us.v10/banjo.us.v10.z64"

# Inject ROM into stub and verify byte-exact ELF + ISO
python3 tools/ps2/inject_rom.py \
  --stub build/us.v10_ps2/banjo-stub.elf \
  --rom baserom.us.v10.z64 \
  --out build/us.v10_ps2/banjo-from-stub.elf \
  --iso build/us.v10_ps2/banjo-test.iso
```

## Critical PS2 Hardware & Port Invariants

- **ROM layout & trimming**: Embedded `.bkrom` is trimmed at `0xF19250` (`soundfont2tbl_ROM_END`). Bytes `0xF19250..0x1000000` (compressed N64 MIPS overlays + `0xFF` padding) are omitted because all C code is statically linked; overlay CRCs are populated directly in `src/ps2/ps2_overlay.c` and `src/boot/bk_boot_1050.c`.
- **Scratchpad RAM (SPR, `0x70000000`, 16 KiB)**: Shared between double-buffered VIF1 packet assembly (2×8 KiB halves, `D1_MADR` bit 31 = 1) and texture import scratch (`ps2_tex_scratch()` in `gfx_pc.c`). Always wait for VIF1 DMA idle (`*(volatile uint32_t *)0x10009000u & 0x100u`) before reusing SPR.
- **VU1 / GIF PATH1 synchronization**: Always kick VU1 microprograms with `VIF_MSCALF` (not `VIF_MSCAL`) and precede `VIF_DIRECT` GS register writes with `VIF_FLUSH` (not `VIF_FLUSHE`) so VIF1 never overwrites a VU1 double-buffer while `XGKICK` is still draining to the GS.
- **GS state caching**: `vu1_emit_gs_state_direct()` deduplicates `ZBUF`/`ALPHA`/`TEST`/`CLAMP`/`TEX1`/`TEX0` writes and must be invalidated (`vu1_invalidate_gs_cache()`) after any PATH3 flush, texture-cache flush, or frame start.
- **Thread safety**: Never call `printf()` or newlib `malloc()`/`free()` from the game thread while the render thread is active (newlib heap is not thread-safe across EE threads). Critical sections shared between game and audio threads use `osSetIntMask()` (`DIntr()`/`EIntr()` in `src/ps2/os_cache.c`).
- **Asset byte-order conversion**:
  - Models (`0x02D1..0x1515`) all have big-endian magic `0x0B`. Never accept `0x44` in `ps2_model_convert()` — `0x44` is `ALCMidiHdr.trackOffset[0]` in compact MIDI files!
  - `ps2_seq_convert()` converts compact MIDI headers idempotently keyed on `division >= 0x00010000u`.
- **GCC `-fdata-sections` / `-fcommon`**: Do not rely on adjacent `.bss` globals (`*(&var + 1)`) in PS2 builds (see `src/core2/code_41460.c`).
- **Saving & sd2psXtd (MMCE)**: Supports standard `mc0:`/`mc1:` and auto-detects `sd2psXtd` via `mmceman`, switching VMC GameID to `BANJ-00001` and writing directly via `mmce0:/`.
- **Real hardware vs. PCSX2**: PCSX2 can mask alignment, DMA-ordering, `XGKICK` double-buffer, and thread-race bugs. Treat real PS2 hardware (`ps2link` / OPL / uLaunchELF) as the source of truth.
