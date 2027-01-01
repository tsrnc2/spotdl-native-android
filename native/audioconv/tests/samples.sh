#!/bin/bash
# Synthetic downloads: pink noise plus a tone, left and right different. usage: samples.sh OUT_DIR
set -euo pipefail
out=$1; mkdir -p "$out"
make() { # name rate channels seconds codec-options...
  local name=$1 rate=$2 ch=$3 sec=$4; shift 4
  local mix='[0][1]amerge=inputs=2'; [ "$ch" = 1 ] && mix='[0][1]amix=inputs=2'
  ffmpeg -nostdin -hide_banner -loglevel error -y \
    -f lavfi -i "anoisesrc=c=pink:r=$rate:a=0.3:s=7:d=$sec" \
    -f lavfi -i "sine=f=440:r=$rate:d=$sec" \
    -filter_complex "$mix" -ar "$rate" -ac "$ch" "$@" "$out/$name" &
}
# Noise substitution is off: with it on, every decoder makes its own noise.
aac=(-c:a aac -aac_pns 0)
make 1-aac-44100-stereo.m4a 44100 2 12.3 "${aac[@]}" -b:a 128k
make 2-aac-48000-stereo-fragmented.m4a 48000 2 10.7 "${aac[@]}" -b:a 128k -movflags dash+frag_keyframe+empty_moov -frag_duration 2000000
make 3-aac-22050-mono.m4a 22050 1 8.1 "${aac[@]}" -b:a 48k
make 4-opus-48000-stereo.webm 48000 2 11.9 -c:a libopus -b:a 128k
make 5-opus-24000-mono.webm 24000 1 9.4 -c:a libopus -b:a 48k
make 6-aac-44100-no-edit-list.m4a 44100 2 6.2 "${aac[@]}" -b:a 128k -use_editlist 0
make 7-opus-song-length.webm 48000 2 240 -c:a libopus -b:a 128k
wait
[ "$(ls "$out" | wc -l)" = 7 ]
