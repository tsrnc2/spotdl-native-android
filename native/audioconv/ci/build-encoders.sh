#!/bin/bash
# Builds the encoder libraries for the x86_64 emulators: LAME (LGPL), libogg, libvorbis and libopus (BSD).
# Test only: the app's own ones exist for arm64 alone. usage: build-encoders.sh OUT_DIR
set -euo pipefail
mkdir -p "$1"
out=$(cd "$1" && pwd) work=$(mktemp -d) prefix=$(mktemp -d)
bin=$(ls -d "$ANDROID_HOME"/ndk/29.* | tail -1)/toolchains/llvm/prebuilt/linux-x86_64/bin

build() { # NAME URL SHA256 CONFIGURE-OPTIONS...
  local name=$1 url=$2 sum=$3 log=$work/$1.log; shift 3
  curl -fsSL --retry 5 --retry-all-errors -o "$work/$name.tar.gz" "$url"
  echo "$sum  $work/$name.tar.gz" | sha256sum -c -
  tar -xzf "$work/$name.tar.gz" -C "$work"
  (
    cd "$work/$name"
    [ "$name" != lame-3.100 ] || sed -i '/lame_init_old/d' include/libmp3lame.sym  # listed for export, but defined nowhere
    ./configure --host=x86_64-linux-android --prefix="$prefix" --enable-shared --disable-static "$@" \
      CC="$bin/x86_64-linux-android24-clang" AR="$bin/llvm-ar" RANLIB="$bin/llvm-ranlib" NM="$bin/llvm-nm" \
      STRIP="$bin/llvm-strip" CFLAGS=-O2 CPPFLAGS="-I$prefix/include" \
      LDFLAGS="-L$prefix/lib -Wl,-z,max-page-size=16384"
    make -j"$(nproc)" install
  ) >"$log" 2>&1 || { tail -40 "$log"; exit 1; }
}

build lame-3.100 https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz \
  ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e --disable-frontend
build libogg-1.3.5 https://downloads.xiph.org/releases/ogg/libogg-1.3.5.tar.gz \
  0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664
# The app has Opus 1.6.1; the arm64 row of the tests uses that one.
build opus-1.5.2 https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz \
  65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1 --disable-doc --disable-extra-programs
build libvorbis-1.3.7 https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.gz \
  0e982409a9c3fc82ee06e08205b1355e5c6aa4c36bca58146ef399621b0ce5ab --with-ogg="$prefix"
cp -L "$prefix"/lib/lib{mp3lame,ogg,opus,vorbis,vorbisenc}.so "$out/"
file "$out"/lib{mp3lame,ogg,opus,vorbis,vorbisenc}.so
