#!/bin/bash
# Boots one emulator, runs the app, pulls the WAV files. usage: run.sh IMAGE APK OUT_DIR
set -euo pipefail
image=$1 apk=$2 out=$3; mkdir -p "$out"
export ANDROID_AVD_HOME=$HOME/.android/avd; mkdir -p "$ANDROID_AVD_HOME"
bin=$ANDROID_HOME/cmdline-tools/latest/bin adb=$ANDROID_HOME/platform-tools/adb pkg=com.local.decodespike
# stdin is empty on purpose: an SDK licence that is not already accepted stops the job.
"$bin/sdkmanager" emulator "$image" </dev/null | tr "\r" "\n" | grep -v Unzipping | tail -3
echo no | "$bin/avdmanager" create avd -n t -k "$image" --force >/dev/null
sudo chmod 666 /dev/kvm
more=; [[ $image =~ android-3[67] ]] && more="-memory 4096 -cores 4"  # Android 7 stalls with these
"$ANDROID_HOME/emulator/emulator" -avd t -no-window -no-audio -no-snapshot -no-boot-anim -gpu swiftshader_indirect $more >"$out/emulator.log" 2>&1 &
emu=$!
trap 's=$?; [ $s = 0 ] || tail -40 "$out/emulator.log"; kill $emu 2>/dev/null || true' EXIT
booted=
for i in $(seq 120); do
  kill -0 $emu 2>/dev/null || { echo "emulator stopped"; exit 1; }
  [ "$(timeout 5 $adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && { booted=1; break; }
  sleep 2
done
[ -n "$booted" ] || { echo "did not boot"; timeout 5 $adb devices; exit 1; }
echo "booted"
for i in 1 2 3 4 5; do timeout 60 $adb install -r "$apk" && break; sleep 5; done
timeout 60 $adb shell am start -n $pkg/.Main
for i in $(seq 120); do
  $adb exec-out run-as $pkg cat files/result.txt >"$out/result.txt" 2>/dev/null || true
  grep -q '^DONE' "$out/result.txt" && break; sleep 2
done
cat "$out/result.txt"
$adb logcat -d >"$out/logcat.txt"
grep -q '^DONE' "$out/result.txt" || { grep -E 'decodespike|DEBUG|FATAL|avc:' "$out/logcat.txt" | tail -60; exit 1; }
for f in $($adb shell run-as $pkg ls files | tr -d '\r' | grep 'wav$'); do
  $adb exec-out run-as $pkg cat "files/$f" >"$out/$f"
done
grep -E 'avc: +denied.*decodespike' "$out/logcat.txt" | tail -20 || true
