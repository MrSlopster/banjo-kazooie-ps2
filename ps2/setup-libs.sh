#!/bin/sh
# One-time provisioning of ps2sdk + gsKit into the persisted volume.
# Volume is mounted at /ps2sdk and serves as a fake PS2DEV root:
#   /ps2sdk/ps2sdk   = PS2SDK (installed)
#   /ps2sdk/gsKit    = gsKit (installed)
#   /ps2sdk/src      = source trees (persisted; needed for crt0.o)
# Usage: podman run --rm -v ps2sdk-vol:/ps2sdk -v "$(pwd):/src" bk-ps2dev 'sh /src/ps2/setup-libs.sh'
set -e

export PS2DEV=/ps2sdk
export PS2SDK=/ps2sdk/ps2sdk
export GSKIT=/ps2sdk/gsKit
export PATH=/usr/local/ps2dev/ee/bin:/usr/local/ps2dev/iop/bin:/usr/local/ps2dev/dvp/bin:/usr/local/ps2dev/ps2sdk/bin:$PATH

SRC=/ps2sdk/src
mkdir -p $SRC /build
export PS2SDKSRC=$SRC/ps2sdk-src   # the SDK Makefile's self-set export does not propagate to sub-makes

if [ ! -d $SRC/ps2sdk-src ]; then
  git clone --depth 1 https://github.com/ps2dev/ps2sdk $SRC/ps2sdk-src
fi
if [ ! -f $PS2SDK/ee/lib/libkernel.a ]; then
  cd $SRC/ps2sdk-src
  make clean 2>/dev/null || true
  make -j4
  # Install cp's crt0.o into $PS2DEV/{ee,iop} toolchain lib dirs without mkdir -p.
  mkdir -p $PS2DEV/iop/mipsel-none-elf/lib $PS2DEV/ee/mips64r5900el-ps2-elf/lib
  make install
  # ps2sdk installs its cmake files under $PS2DEV/share but consumers (gsKit)
  # look for them at $PS2SDK — mirror them there.
  cp -f $PS2DEV/share/ps2dev.cmake $PS2SDK/ps2dev.cmake
  cp -f $PS2DEV/share/ps2dev_iop.cmake $PS2SDK/ps2dev_iop.cmake
fi
if [ ! -f $PS2SDK/ee/startup/obj/crt0.o ]; then
  ( cd $SRC/ps2sdk-src/ee/startup && make )
fi

if [ ! -d $SRC/gsKit-src ]; then
  git clone --depth 1 https://github.com/ps2dev/gsKit $SRC/gsKit-src
fi

# crt0.o + lib symlinks into the (ephemeral) toolchain tree, and crt0.o into
# $PS2SDK/ee/lib (persists; on gsKit's cmake link path via -L).
TOOLCHAIN_LIB=/usr/local/ps2dev/ee/mips64r5900el-ps2-elf/lib
CRT0=$PS2SDK/ee/startup/obj/crt0.o
[ -f "$CRT0" ] || CRT0=$SRC/ps2sdk-src/ee/startup/obj/crt0.o
cp -f "$CRT0" $TOOLCHAIN_LIB/crt0.o
cp -f "$CRT0" $PS2SDK/ee/lib/crt0.o
for l in libcglue libkernel libcdvd libpthreadglue libprofglue; do
  ln -sf /ps2sdk/ps2sdk/ee/lib/$l.a $TOOLCHAIN_LIB/$l.a 2>/dev/null || true
done

if [ ! -f $GSKIT/lib/libgskit.a ]; then
  cd $SRC/gsKit-src
  make clean 2>/dev/null || true
  make -j4
  make install
fi

echo "PROVISION OK: ps2sdk at $PS2SDK, gsKit at $GSKIT"
