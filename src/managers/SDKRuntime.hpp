#pragma once

#include <functional>
#include <string_view>

// Persists the latest initialization checkpoint and mirrors it into Geode's log.
// This is deliberately lightweight so it can also be called immediately before
// an operation that may crash inside Android/JNI/native linker code.
void discordRpcDiagnostic(std::string_view stage, std::string_view detail = {});

// Validates manually installed Discord Social SDK files first, then downloads
// only missing/invalid assets. Creates the runtime directory and sdk.json.
// The callback is invoked on Geode's main thread after setup completes.
void ensureDiscordSDKRuntime(std::function<void(bool)> callback);

// Performs a read-only integrity check and displays a result popup.
void checkDiscordSDKFiles();

// Opens a manual, read-only integrity check for the AAR, ARM64 shared library,
// and generated DEX. This never downloads or modifies files.
void showDiscordSDKFileCheck();
