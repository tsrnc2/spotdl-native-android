#!/bin/bash
# Boots one emulator, runs the app, pulls the WAV files. usage: run.sh IMAGE APK OUT_DIR
set -euo pipefail
image=$1 apk=$2 out=$3; mkdir -p "$out"
bin=$ANDROID_HOME/cmdline-tools/latest/bin adb=$ANDROID_HOME/platform-tools/adb pkg=com.local.decodespike
# stdin is empty on purpose: an SDK licence that is not already accepted stops the job.
"$bin/sdkmanager" emulator "$image" </dev/null | tail -3
echo no | "$bin/avdmanager" create avd -n t -k "$image" --force >/dev/null
sudo chmod 666 /dev/kvm
"$ANDROID_HOME/emulator/emulator" -avd t -no-window -no-audio -no-snapshot -no-boot-anim -gpu swiftshader_indirect >"$out/emulator.log" 2>&1 &
timeout 420 bash -c "$adb wait-for-device; until [ \"\$($adb shell getprop sys.boot_completed | tr -d '\r')\" = 1 ]; do sleep 2; done"
for i in 1 2 3 4 5; do $adb install -r "$apk" && break; sleep 5; done
$adb shell am start -W -n $pkg/.Main
for i in $(seq 90); do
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
$adb emu kill || true
