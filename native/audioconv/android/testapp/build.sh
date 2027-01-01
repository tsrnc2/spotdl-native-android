#!/bin/bash
# Builds the test app without Gradle. usage: build.sh ABI LIB_DIR SAMPLES_DIR OUT_APK
# LIB_DIR holds libaudioconv.so and the encoders it loads.
set -euo pipefail
abi=$1 libs=$2 samples=$3 apk=$4
here=$(cd "$(dirname "$0")" && pwd) work=$(mktemp -d)
bt=$ANDROID_HOME/build-tools/36.0.0 jar=$ANDROID_HOME/platforms/android-36/android.jar
mkdir -p "$work/lib/$abi" "$work/assets" "$work/classes" "$(dirname "$apk")"
cp -r "$samples" "$work/assets/samples"
cp "$libs"/lib{audioconv,mp3lame,ogg,opus,vorbis,vorbisenc}.so "$work/lib/$abi/"
mapfile -t sources < <(find "$here/src" "$here/../server" -name '*.java')
javac -nowarn -Xlint:-options --release 11 -cp "$jar" -d "$work/classes" "${sources[@]}"
mapfile -t classes < <(find "$work/classes" -name '*.class')
"$bt/d8" --min-api 24 --lib "$jar" --output "$work" "${classes[@]}"
"$bt/aapt2" link -o "$work/unsigned.apk" -I "$jar" --manifest "$here/AndroidManifest.xml" -A "$work/assets"
(cd "$work" && zip -qr unsigned.apk classes.dex lib)
"$bt/zipalign" -f 4 "$work/unsigned.apk" "$work/aligned.apk"
keytool -genkeypair -keystore "$work/throwaway.jks" -storepass android -alias t -keyalg RSA -validity 2 \
  -dname CN=throwaway 2>/dev/null
"$bt/apksigner" sign --ks "$work/throwaway.jks" --ks-pass pass:android --out "$apk" "$work/aligned.apk"
