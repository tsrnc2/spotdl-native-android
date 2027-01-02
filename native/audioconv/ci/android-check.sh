#!/bin/bash
# Android checks for audioconv, run by .github/workflows/audioconv.yml.
#   android-check.sh build ABI OUT_DIR       build the three programs, inspect them, copy them to OUT_DIR
#   android-check.sh emulate IMAGE BIN_DIR   boot an emulator and run the programs through adb shell
#   android-check.sh convert IMAGE APK SAMPLES OUT_DIR
#       boot an emulator, convert the samples in the test app, compare the files with FFmpeg's,
#       tag them with spotDL's code and play the tagged files
#   android-check.sh phone IMAGE APK OUT_DIR
#       boot an emulator, run the phone test in its own screen and read the result off it
set -euo pipefail

die() { echo "FAIL: $*" >&2; exit 1; }

build() {
  local abi=$1 out=$2 src ndk readelf machine f path header program dynamic needed aligns
  src=$(cd "$(dirname "$0")/.." && pwd)
  ndk=$(ls -d "$ANDROID_HOME"/ndk/29.* | tail -1)
  readelf=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf
  case $abi in
    arm64-v8a) machine=AArch64 ;;
    x86_64) machine=X86-64 ;;
    *) die "unknown ABI $abi" ;;
  esac
  echo "NDK: $ndk"
  cmake -S "$src" -B "build/$abi" -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-24
  cmake --build "build/$abi" -j --verbose
  mkdir -p "$out"
  for f in libaudioconv.so audioconv_tests audioconv_fake; do
    path=$out/$f
    cp "build/$abi/$f" "$path"
    header=$("$readelf" -hW "$path") program=$("$readelf" -lW "$path") dynamic=$("$readelf" -dW "$path")
    needed=$(sed -n 's/.*(NEEDED).*\[\(.*\)\].*/\1/p' <<<"$dynamic")
    aligns=$(awk '$1 == "LOAD" { print $NF }' <<<"$program" | sort -u)
    echo "== $abi $f"
    file "$path"
    grep -E 'Type:|Machine:' <<<"$header"
    grep -E 'NEEDED|FLAGS_1|RUNPATH' <<<"$dynamic"
    echo "LOAD alignment: $aligns"
    echo "size: $(stat -c %s "$path") bytes"
    sha256sum "$path"
    grep -q "Machine:.*$machine" <<<"$header" || die "$f: wrong machine"
    grep -q 'Type:.*DYN' <<<"$header" || die "$f: not position independent"
    grep -q 'FLAGS_1.*PIE' <<<"$dynamic" || die "$f: not a PIE"
    grep -q 'interpreter: /system/bin/linker64' <<<"$program" || die "$f: not an executable for Android"
    [ -n "$needed" ] || die "$f: no NEEDED entries read"
    ! grep -vxE 'lib(c|m|dl)\.so' <<<"$needed" || die "$f: needs more than libc, libm and libdl"
    [ "$f" != libaudioconv.so ] || grep -qF '[$ORIGIN]' <<<"$dynamic" || die "$f: no runpath"
    [ "$aligns" = 0x4000 ] || die "$f: LOAD alignment is not 0x4000"
  done
}

boot() {
  local image=$1 bin=$ANDROID_HOME/cmdline-tools/latest/bin more=
  export ANDROID_AVD_HOME=$HOME/.android/avd
  mkdir -p "$ANDROID_AVD_HOME"
  # stdin is empty on purpose: an SDK licence that is not already accepted stops the job.
  "$bin/sdkmanager" emulator "$image" </dev/null | tr '\r' '\n' | grep -v Unzipping | tail -3
  echo no | "$bin/avdmanager" create avd -n t -k "$image" --force >/dev/null
  sudo chmod 666 /dev/kvm
  [[ $image =~ android-3[67] ]] && more="-memory 4096 -cores 4"  # Android 7 stalls with these
  # shellcheck disable=SC2086
  "$ANDROID_HOME/emulator/emulator" -avd t -no-window -no-audio -no-snapshot -no-boot-anim \
    -gpu swiftshader_indirect $more >emulator.log 2>&1 &
  emu=$!
  trap 's=$?; [ $s = 0 ] || tail -40 emulator.log; kill $emu 2>/dev/null || true' EXIT
  for _ in $(seq 120); do
    kill -0 "$emu" 2>/dev/null || die "emulator stopped"
    [ "$(timeout 5 "$adb" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" = 1 ] && return
    sleep 2
  done
  die "emulator did not boot"
}

prop() { timeout 20 "$adb" shell getprop "$1" | tr -d '\r'; }
read_device() { timeout 20 "$adb" shell cat "$dir/$1" | tr -d '\r'; }
must() { "$@" || { echo "not met: $*"; ok=0; }; }
matches() { [[ $1 =~ $2 ]]; }
contains() { [[ $1 == *"$2"* ]]; }

# Runs a command on the device and sets rc, out, err. The exit code is echoed by
# the device's own shell and must agree with the one adb passes on.
on_device() {
  local reply adb_rc=0
  cmd=$1 ok=1
  timeout 20 "$adb" shell "rm -f $dir/o.txt $dir/e.txt $dir/out.mp3"
  reply=$(timeout 120 "$adb" shell "cd $dir; $cmd >o.txt 2>e.txt; rc=\$?; echo rc=\$rc; exit \$rc" </dev/null | tr -d '\r') || adb_rc=$?
  rc=${reply#rc=}
  out=$(read_device o.txt) err=$(read_device e.txt)
  printf '\n$ %s\nexit code: %s (adb: %s)\n--- stdout\n%s\n--- stderr\n%s\n---\n' "$cmd" "$rc" "$adb_rc" "$out" "$err"
  must matches "$rc" '^[0-9]+$'
  must [ "$rc" = "$adb_rc" ]
}

report() { # NAME EXPECTED_RC KEY_LINE
  local result=PASS
  must [ "$rc" = "$2" ]
  [ "$ok" = 1 ] || { result=FAIL; failed=1; }
  echo "$result: $1"
  printf '| %s | %s | `%s` | %s (want %s) | `%s` | %s |\n' "$sdk" "$1" "$cmd" "$rc" "$2" "$3" "$result" >>"$table"
}

emulate() {
  local image=$1 bin=$2 head tail last times
  adb=$ANDROID_HOME/platform-tools/adb dir=/data/local/tmp failed=0 table=$(mktemp)
  boot "$image"
  sdk=$(prop ro.build.version.sdk)
  echo "booted: Android $(prop ro.build.version.release), API $sdk, $(prop ro.product.cpu.abi)"
  [[ $image == *"android-$sdk;"* ]] || die "booted API $sdk, wanted $image"
  timeout 60 "$adb" push "$bin/libaudioconv.so" "$bin/audioconv_tests" "$bin/audioconv_fake" "$dir/"
  timeout 20 "$adb" shell "cd $dir && chmod 755 libaudioconv.so audioconv_tests audioconv_fake && echo not-real-audio >in.webm"

  on_device "TMPDIR=$dir ./audioconv_tests"
  last=$(tail -1 <<<"$out")
  if [[ $last =~ ^([0-9]+)\ of\ ([0-9]+)\ tests\ passed$ ]]; then
    must [ "${BASH_REMATCH[1]}" = "${BASH_REMATCH[2]}" ]
    must [ "${BASH_REMATCH[2]}" -ge 57 ]
  else
    must false
  fi
  report "a. unit tests" 0 "$last"

  on_device "./libaudioconv.so -version"
  must matches "$(head -1 <<<"$out")" '^ffmpeg version [0-9]+\.[0-9]+'
  must contains "$(head -1 <<<"$out")" 'Copyright (c) 2026-2026'
  report "b. version" 0 "$(head -1 <<<"$out")"

  head="-nostdin -y -i $dir/in.webm -movflags +faststart -v debug -progress - -nostats -codec:a libmp3lame -b:a 128k"
  tail=$dir/out.mp3

  on_device "./libaudioconv.so $head $tail"
  must contains "$err" 'neither an MP4 (m4a) nor a WebM file'
  must [ "$(timeout 20 "$adb" shell "if [ -e $tail ] || [ -e $tail.part ]; then echo present; else echo absent; fi" | tr -d '\r')" = absent ]
  report "c. input that is not audio refused, no output file" 3 "$(tail -1 <<<"$err")"

  on_device "./libaudioconv.so $head -af loudnorm $tail"
  must contains "$err" "unsupported option '-af'"
  report "d. unknown option refused" 2 "$(head -1 <<<"$err")"

  on_device "./audioconv_fake $head $tail"
  times=$(grep -c '^out_time=' <<<"$out" || true)
  must [ "$(head -1 <<<"$out")" = 'Duration: 00:00:02.00' ]
  must [ "$times" -ge 3 ]
  must [ "$(tail -1 <<<"$out")" = 'out_time=00:00:02.00' ]
  report "e. progress lines (fake pipeline, $times out_time)" 0 "$(tail -1 <<<"$out")"

  {
    echo "| API | Check | Command | Exit code | Key line | Result |"
    echo "|---|---|---|---|---|---|"
    cat "$table"
  } | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
  [ "$(wc -l <"$table")" = 5 ] || die "not every check was recorded"
  [ "$failed" = 0 ] || die "a check failed"
}

# Runs one mode of the test app and prints its log.
app() { # MODE
  local log=$out_dir/$1.txt line
  timeout 60 "$adb" shell am start -S -n "$pkg/.Main" -e mode "$1"
  for _ in $(seq 300); do
    timeout 20 "$adb" exec-out run-as "$pkg" cat "files/$1.txt" >"$log" 2>/dev/null || true
    grep -q '^DONE' "$log" && break
    sleep 2
  done
  cat "$log"
  timeout 60 "$adb" logcat -d >"$out_dir/logcat-$1.txt"
  grep 'gave no configuration' "$out_dir/logcat-$1.txt" || true
  line=$(tail -1 "$log")
  if [ "$line" != 'DONE PASS' ]; then
    grep -E 'audioconvtest|AudioCodecServer|DEBUG|FATAL|avc: +denied|libc  ' "$out_dir/logcat-$1.txt" | tail -60 || true
    failed=1
  fi
}

convert() {
  local image=$1 apk=$2 samples=$3 here file
  out_dir=$4 pkg=com.local.audioconvtest adb=$ANDROID_HOME/platform-tools/adb failed=0
  here=$(cd "$(dirname "$0")/.." && pwd)
  mkdir -p "$out_dir/converted"
  boot "$image"
  echo "booted: Android $(prop ro.build.version.release), API $(prop ro.build.version.sdk), $(prop ro.product.cpu.abilist)"
  for _ in 1 2 3 4 5; do timeout 120 "$adb" install -r "$apk" && break; sleep 5; done
  app convert
  for file in $(timeout 20 "$adb" shell run-as "$pkg" ls files/converted | tr -d '\r'); do
    timeout 60 "$adb" exec-out run-as "$pkg" cat "files/converted/$file" >"$out_dir/converted/$file"
  done
  python3 -I "$here/tests/compare.py" "$samples" "$out_dir/converted" --tagged "$out_dir/tagged" \
    --spotdl-utils "$here/../../app/src/main/python/spotdl/utils" | tee "$out_dir/compare.md" || failed=1

  timeout 120 "$adb" push "$out_dir/tagged" /data/local/tmp/
  timeout 20 "$adb" shell chmod -R a+rX /data/local/tmp/tagged
  timeout 60 "$adb" shell run-as "$pkg" cp -r /data/local/tmp/tagged files/
  app play
  {
    echo "## $image"
    grep -E '^(Android|FAIL|DONE)' "$out_dir/convert.txt"
    cat "$out_dir/compare.md"
    echo
    echo "Played to the end by MediaPlayer: $(grep -c '^ok' "$out_dir/play.txt" || true) files"
    grep '^FAIL' "$out_dir/play.txt" || true
  } >>"${GITHUB_STEP_SUMMARY:-/dev/null}"
  [ "$failed" = 0 ] || die "a check failed"
}

phone() {
  local image=$1 apk=$2 out_dir=$3 pkg=com.local.audioconvtest screen=
  adb=$ANDROID_HOME/platform-tools/adb
  mkdir -p "$out_dir"
  boot "$image"
  echo "booted: Android $(prop ro.build.version.release), API $(prop ro.build.version.sdk), $(prop ro.product.cpu.abilist)"
  for _ in 1 2 3 4 5; do timeout 120 "$adb" install -r "$apk" && break; sleep 5; done
  # Started the way a person does, by its launcher icon.
  timeout 60 "$adb" shell monkey -p "$pkg" -c android.intent.category.LAUNCHER 1
  for _ in $(seq 150); do
    timeout 30 "$adb" exec-out uiautomator dump /dev/tty >"$out_dir/screen.xml" 2>/dev/null || true
    screen=$(tr '>' '\n' <"$out_dir/screen.xml" | sed -n 's/.* text="\([^"]*\)".*/\1/p' | sed 's/&#10;/\n/g')
    grep -qE 'checks (passed|failed)' <<<"$screen" && break
    sleep 3
  done
  echo "on the screen ($(timeout 20 "$adb" shell wm size | tr -d '\r')):"
  tr '>' '\n' <"$out_dir/screen.xml" | sed -nE 's/.* text="([^"&]{1,40})[^"]*".* bounds="([^"]*)".*/\2 \1/p'
  timeout 30 "$adb" exec-out screencap -p >"$out_dir/screen.png"
  timeout 60 "$adb" logcat -d >"$out_dir/logcat.txt"
  tee "$out_dir/screen.txt" <<<"$screen"
  { echo "## Phone test on $image"; echo '```'; echo "$screen"; echo '```'; } >>"${GITHUB_STEP_SUMMARY:-/dev/null}"
  if ! grep -qE '^All [0-9]+ checks passed' <<<"$screen"; then
    grep -E 'AndroidRuntime|AudioCodecServer|DEBUG  ' "$out_dir/logcat.txt" | tail -40 || true
    die "the phone test did not pass"
  fi
}

case ${1-} in
  build) build "$2" "$3" ;;
  emulate) emulate "$2" "$3" ;;
  convert) convert "$2" "$3" "$4" "$5" ;;
  phone) phone "$2" "$3" "$4" ;;
  *) die "usage: $0 build ABI OUT_DIR | emulate IMAGE BIN_DIR | convert IMAGE APK SAMPLES OUT_DIR | phone IMAGE APK OUT_DIR" ;;
esac
