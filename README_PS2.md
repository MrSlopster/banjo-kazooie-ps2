# Banjo-Kazooie — Native PlayStation 2 Port

An open-source native PlayStation 2 port of **Banjo-Kazooie** built on the matching decompilation.
Zero copyrighted game data is included in this repository — you supply your own legally obtained **Banjo-Kazooie (USA v1.0)** N64 ROM.

## 1. Web Builder (Easiest — GitHub Pages)

Visit the GitHub Pages Web Builder (`https://mrslopster.github.io/banjo-kazooie-ps2/` once Pages is enabled):

1. Drop your **Banjo-Kazooie (USA v1.0)** ROM (`.z64`, `.v64`, or `.n64` — auto-converted and SHA-1 verified locally in your browser).
2. Click **Build & Download `banjo.elf`** (for uLaunchELF, PS2Link, USB, MX4SIO, MMCE, PCSX2) or **Build & Download PS2 ISO** (bootable `BANJ_000.01` ISO9660 image for OPL, Neutrino, PCSX2).

Everything runs **100% client-side** in your browser; your ROM is never uploaded.

## 2. Offline CLI Builder (Python 3, zero dependencies)

If you have `banjo-stub.elf` (or `banjo-stub.elf.gz`) and your own US v1.0 ROM:

```bash
python3 tools/ps2/inject_rom.py \
  --stub banjo-stub.elf.gz \
  --rom "Banjo-Kazooie (USA).z64" \
  --out banjo.elf \
  --iso banjo-kazooie-ps2.iso
```

## 3. Building From Source (Podman / Docker)

```bash
# 1. Build the PS2DEV container and provision ps2sdk + gsKit once
podman build -t bk-ps2dev -f ps2/Containerfile ps2/
podman run --rm -v ps2sdk-vol:/ps2sdk -v "$PWD:/src" -w /src bk-ps2dev 'sh ps2/setup-libs.sh'

# 2a. Build the ROM-less stub ELF (no ROM required)
podman run --rm -v ps2sdk-vol:/ps2sdk -v "$PWD:/src" -w /src bk-ps2dev \
  'sh ps2/run-build.sh VERSION=us.v10 TARGET_PS2=1 -j8 ps2stub'

# 2b. Or place baserom.us.v10.z64 in the repo root and build banjo.elf directly
podman run --rm -v ps2sdk-vol:/ps2sdk -v "$PWD:/src" -w /src bk-ps2dev \
  'sh ps2/run-build.sh VERSION=us.v10 TARGET_PS2=1 -j8'
```

## Running on Real PS2 Hardware

- **uLaunchELF / PS2Link / USB / MX4SIO**: Launch `banjo.elf` directly.
- **OPL / Neutrino / PCSX2**: Place `banjo-kazooie-ps2.iso` in `DVD/` (GameID `BANJ_000.01`).
- **Memory Card & sd2psXtd (MMCE)**: Saves to standard PS2 memory cards (`mc0:`/`mc1:`) and automatically detects **sd2psXtd** / MMCE cards, switching to dedicated GameID `BANJ-00001` VMC storage.

## Enabling GitHub Pages (Repo Maintainer)

1. Push the `ps2` branch to `git@github.com:MrSlopster/banjo-kazooie-ps2.git`.
2. In GitHub repo **Settings → Pages → Build and deployment**, set **Source** to **GitHub Actions**.
3. The `.github/workflows/pages.yml` workflow will automatically build `banjo-stub.elf.gz` and publish the Web Builder.
