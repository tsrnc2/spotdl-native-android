#!/bin/bash
# Builds app.apk without Gradle. usage: build.sh SAMPLES_DIR ABI
set -euo pipefail
cd "$(dirname "$0")"
samples=$1 abi=$2
bt=$ANDROID_HOME/build-tools/36.0.0 jar=$ANDROID_HOME/platforms/android-36/android.jar
ndk=$(ls -d "$ANDROID_HOME"/ndk/29.* | tail -1)
rm -rf build && mkdir -p build/lib/$abi build/assets build/classes
cp -r "$samples" build/assets/samples
triple=${abi/arm64-v8a/aarch64}
"$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++" --target=$triple-linux-android24 -O2 -Wall -fPIE -pie \
  -static-libstdc++ -Wl,-z,max-page-size=16384 decspike.cpp -lmediandk -o build/lib/$abi/libdecspike.so
javac -nowarn --release 11 -cp "$jar" -d build/classes $(find src -name '*.java')
"$bt/d8" --min-api 24 --lib "$jar" --output build $(find build/classes -name '*.class')
"$bt/aapt2" link -o build/app.unsigned.apk -I "$jar" --manifest AndroidManifest.xml -A build/assets
(cd build && zip -qr app.unsigned.apk classes.dex lib)
"$bt/zipalign" -f 4 build/app.unsigned.apk build/app.aligned.apk
keytool -genkeypair -keystore build/throwaway.jks -storepass android -alias t -keyalg RSA -validity 2 -dname CN=throwaway 2>/dev/null
"$bt/apksigner" sign --ks build/throwaway.jks --ks-pass pass:android --out build/app.apk build/app.aligned.apk
