# Android ARM64 port status

## Target

- Geode v6.1.0 and Geometry Dash 2.2091.
- Android64 / arm64-v8a.
- Install as a normal `.geode` mod into the official Geode Android installation. No custom Geometry Dash or Geode APK is required.
- Preserve the existing game-state collection in `src/managers/Observer.cpp`; Android transport changes stay in `RPCManager.cpp`.

## Android Rich Presence transport

Discord Social SDK 1.10+ supports Rich Presence over an unauthenticated RPC transport on Android. The Discord Android app must be installed and signed in, and the mod must use a valid Discord Application ID. This path does not use the SDK OAuth authentication flow, so the Android authentication activity intent filter and browser dependency are not prerequisites for basic Rich Presence.

The Android CMake configuration now enables the SDK by default, requires API 24+, copies the ARM64 SDK library into the package resources, and adds a relative linker RUNPATH. Builds fail if the required SDK headers or ABI library are missing instead of silently producing a mod with no presence.

## Important verification

A successful compile is not proof that Android can load the bundled SDK library. The Android64 workflow therefore inspects the generated `.geode` archive and the mod ELF metadata, checking that:

- `libdiscord_partner_sdk.so` is present in the package.
- The mod binary has a `DT_NEEDED` entry for the SDK.
- The mod binary has an RPATH/RUNPATH entry for the packaged SDK resource directory.

The final runtime check still requires installing the artifact in the official Geode APK, with the Discord Android app installed and signed in, then confirming that presence updates and clears correctly.

## Desktop

Non-Android builds keep the existing legacy RPC backend. The Android Social SDK is not linked on desktop.
