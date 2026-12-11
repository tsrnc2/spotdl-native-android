# spotDL Native Android

Native Android wrapper for spotDL using Chaquopy, embedded Python packages, and bundled arm64 FFmpeg libraries.

## Features

- Queue Spotify tracks, albums, playlists, playlist searches, and shared URLs.
- Search Spotify playlists from the Android UI.
- Download in a foreground Android service with notification status and Stop action.
- Optional Wi-Fi-only download gate.
- Optional background mode and Android Music publishing.
- In-app help and runtime health check.

## Build

Use JDK 17, Android SDK platform 36 and build-tools 36.0.0, and a host
Python 3.14 interpreter. Configure the Android SDK with `ANDROID_HOME`
or the normal local Gradle SDK configuration. The checked-in Gradle
wrapper verifies its versioned distribution.

```bash
tools/build-android.sh debug
tools/build-android.sh release
```

The debug APK is `app/build/outputs/apk/debug/app-debug.apk`. The release
preparation command produces `app/build/outputs/apk/release/app-release-unsigned.apk`
without loading release signing settings. For a deliberate signed build,
the existing `./gradlew :app:assembleRelease` path supports
`SPOTDL_NATIVE_KEYSTORE_PROPERTIES` or `~/.android/spotdl-native/release.properties`.
Keep release signing settings outside the checkout.

Set `SPOTDL_BUILD_PYTHON` if `python3.14` is unavailable on `PATH`.
Termux hosts can set `SPOTDL_AAPT2` to a host-compatible `aapt2` executable.

## APK Archive

Built APKs are organized on Google Drive under:

```text
APK Releases/
```

Current spotDL Native release:

```text
APK Releases/release/spotdl-native-app-release.apk
```


## Offline download lifecycle smoke

Run `python3 tools/smoke-download-lifecycle.py` with Python 3 and JDK 17.
The smoke uses fake providers and temporary files. It exercises the real Python
runner for fixture downloads and the activity permission-request method with
stub Android APIs. Cancellation checkpoints and resume run in the test fixture.
The device service lifecycle and Android permission dialogs have separate
validation requirements.
