#!/bin/bash
# Builds LAME 3.100 (LGPL) for the x86_64 emulators. Test only: the app's own
# libmp3lame.so exists for arm64 alone. usage: build-lame.sh OUT_DIR
set -euo pipefail
mkdir -p "$1"
out=$(cd "$1" && pwd) work=$(mktemp -d)
curl -fsSL --retry 5 --retry-all-errors -o "$work/lame.tar.gz" \
  https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz
echo "ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e  $work/lame.tar.gz" | sha256sum -c -
tar -xzf "$work/lame.tar.gz" -C "$work"
cd "$work/lame-3.100"
sed -i '/lame_init_old/d' include/libmp3lame.sym  # listed for export, but defined nowhere
bin=$(ls -d "$ANDROID_HOME"/ndk/29.* | tail -1)/toolchains/llvm/prebuilt/linux-x86_64/bin
./configure --host=x86_64-linux-android --enable-shared --disable-static --disable-frontend \
  CC="$bin/x86_64-linux-android24-clang" AR="$bin/llvm-ar" RANLIB="$bin/llvm-ranlib" NM="$bin/llvm-nm" \
  STRIP="$bin/llvm-strip" CFLAGS=-O2 LDFLAGS=-Wl,-z,max-page-size=16384 >configure.log || { tail -30 configure.log config.log; exit 1; }
make -j"$(nproc)" >make.log 2>&1 || { tail -30 make.log; exit 1; }
cp -L libmp3lame/.libs/libmp3lame.so "$out/libmp3lame.so"
file "$out/libmp3lame.so"
