#!/usr/bin/env bash
set -euo pipefail

usage() {
    printf '%s\n' 'Usage: tools/build-android.sh debug|release' \
        'Build a debug APK or prepare an unsigned release APK.'
}

if [[ $# != 1 ]]; then
    usage >&2
    exit 2
fi
case "$1" in
    debug) task=assembleDebug ;;
    release) task=assembleRelease ;;
    --help|-h) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
esac

repo=$(cd -- "$(dirname -- "$0")/.." && pwd -P)
args=(--project-dir "$repo" --no-daemon -PspotdlUnsignedBuild=true)

if [[ -n "${SPOTDL_AAPT2:-}" ]]; then
    if [[ ! -f "$SPOTDL_AAPT2" || ! -x "$SPOTDL_AAPT2" ]]; then
        printf '%s\n' 'SPOTDL_AAPT2 must point to an executable file.' >&2
        exit 2
    fi
    aapt2_dir=$(cd -- "$(dirname -- "$SPOTDL_AAPT2")" && pwd -P)
    args+=("-Pandroid.aapt2FromMavenOverride=$aapt2_dir/$(basename -- "$SPOTDL_AAPT2")")
fi

exec "$repo/gradlew" "${args[@]}" ":app:$task"
