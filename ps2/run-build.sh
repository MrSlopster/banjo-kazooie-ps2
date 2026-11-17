#!/bin/sh
# Build wrapper for the bk-ps2dev container. Run with:
#   podman run --rm -v ps2sdk-vol:/ps2sdk -v "$(pwd):/src" -w /src bk-ps2dev sh ps2/run-build.sh [make args...]
set -e

# Cross toolchain lives in the image; libs live in the volume.
export PS2DEV_TOOLCHAIN=/usr/local/ps2dev
export PS2DEV=/ps2sdk
export PS2SDK=/ps2sdk/ps2sdk
export GSKIT=/ps2sdk/gsKit
export PATH="$PS2DEV_TOOLCHAIN/ee/bin:$PS2DEV_TOOLCHAIN/iop/bin:$PS2DEV_TOOLCHAIN/dvp/bin:$PS2DEV_TOOLCHAIN/ps2sdk/bin:$PATH"

[ -d "$PS2SDK" ] || { echo "ERROR: $PS2SDK missing — run ps2/setup-libs.sh first" >&2; exit 1; }

# crt0.o and lib symlinks land outside the volume on SDK install; recreate them.
LIB=$PS2DEV_TOOLCHAIN/ee/mips64r5900el-ps2-elf/lib
cp -f "$PS2SDK/ee/startup/obj/crt0.o" "$LIB/crt0.o" 2>/dev/null || true
for l in libcglue libkernel libcdvd libpthreadglue libprofglue; do
  ln -sf "/ps2sdk/ps2sdk/ee/lib/$l.a" "$LIB/$l.a" 2>/dev/null || true
done

exec make "$@"
