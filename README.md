# Discord Rich Presence — Android ARM64

Experimental Geode Android ARM64 port targeting the official Geode APK. It does not require a modified Geometry Dash APK, a modified Geode APK, or a companion application.

## Runtime architecture

The SDK is prepared in CI from one verified Discord Social SDK AAR:
- The two Java archives in the AAR are compiled into `discord_social_sdk.dex`.
- The ARM64 native library is extracted from that same AAR.
- A small Java bootstrap is compiled into the DEX. At runtime it calls `DiscordSocialSdkInit.setEngineActivity(Activity)`.
- Geode loads the DEX with Android's `DexClassLoader`, providing the private native-library directory.
- The C++ bridge is linked against the matching SDK library and uses an `$ORIGIN` dependency path.

The AAR is a build-time/source package; Android does not load an AAR directly at runtime. The mod does not attempt to merge its manifest into the installed game APK. This build targets Android 7.0/API 24 and newer. Android 10/API 29 is within that range.

## Manual installation

The mod first checks these three matching files inside its own Geode configuration directory, under `discord-rpc`:

```text
<Geode mod config directory>/
└── discord-rpc/
    ├── discord_partner_sdk.aar
    ├── libdiscord_partner_sdk.so
    └── discord_social_sdk.dex
```

The exact parent path is the directory returned by `Mod::get()->getConfigDir()`; it can differ between Geode installations. The mod creates the `discord-rpc` subdirectory automatically.

If any file is missing or invalid, the mod downloads only that file and verifies its expected size and SHA-256 before use. For completely offline manual setup, install all three files. The `.so` and DEX assets must come from the same published SDK release.

## Runtime files and crash diagnostics

Executable files are copied from the mod config into Android's private `codeCacheDir/discord-rpc/` before loading. This avoids attempting to execute native code directly from a shared/external-storage location.

The mod creates `sdk.json` and records its latest diagnostic checkpoint at:

```text
<Geode mod config directory>/discord-rpc/runtime/last-stage.txt
```

Geode's log also receives lines prefixed with `[DRPC-DIAG]`. On the next launch, the mod logs the previous checkpoint. It is a crash clue, not proof of a crash: the game may also have exited normally after that stage.

Useful stages include:
- `runtime.*`: asset validation and downloads.
- `jni.*`: Android Activity lookup, DEX loading, and Java SDK initialization.
- `native.*`: native linker and C++ bridge.
- `rpc.*`: callback pump and first Rich Presence update.

## Build

Use the **Build Discord Rich Presence for Android64** GitHub Actions workflow. Install the generated `.geode` through the official Geode Android loader.
