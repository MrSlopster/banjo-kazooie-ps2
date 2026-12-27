# Banjo-Kazooie PS2

![Banjo-Kazooie PS2](cover.webp)

A native **PlayStation 2** port of *Banjo-Kazooie* (US v1.0) built directly from the matching decompilation.

> **No copyrighted game data or ROMs are included in this repository.** You must supply your own legally obtained copy of **Banjo-Kazooie (USA v1.0)** (`SHA-1: 1fe1632098865f639e22c11b9a81ee8f29c75d7a`).

## Quick Start — Web Builder

Build a playable `banjo.elf` or bootable PS2 ISO (`BANJ_000.01`) directly in your browser (100% client-side, nothing uploaded):

👉 **[Banjo-Kazooie PS2 Web Builder](https://mrslopster.github.io/banjo-kazooie-ps2/)**

For offline CLI injection (`tools/ps2/inject_rom.py`), building from source with Docker/Podman, and hardware notes (uLaunchELF, OPL, PCSX2, Memory Card & sd2psXtd MMCE `BANJ-00001`), see **[README_PS2.md](README_PS2.md)**.

## Credits & Inspiration

- **Original Decompilation**: [Banjo-Kazooie Decompilation](https://gitlab.com/banjo.decomp/banjo-kazooie) — the 100% matching N64 decompilation this port is built on (native N64 matching ROM remains byte-exact).
- **PC Port & Graphics/Audio HLE**: [sm64-port / Fast3D (`gfx_pc`)](https://github.com/sm64-port/sm64-port) (and the PS2 gsKit backend) for the F3DEX display-list renderer, and the [Perfect Dark PC Port](https://github.com/fgsfdsfgs/perfect_dark) for the `n_audio` HLE mixer.
- **Web Builder**: Inspired by [meetox80/omori](https://github.com/meetox80/omori) (`omori.ox80.cc`).
- **Toolchain**: [PS2DEV](https://github.com/ps2dev) (`ps2toolchain`, `ps2sdk`, `gsKit`).

*Not affiliated with Rare Ltd., Nintendo, Microsoft, or Sony Interactive Entertainment.*
