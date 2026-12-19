#pragma once

#include <functional>

// Validates manually installed Discord Social SDK files first, then downloads
// only missing/invalid assets. Creates the runtime directory and sdk.json.
// The callback is invoked on Geode's main thread after setup completes.
void ensureDiscordSDKRuntime(std::function<void(bool)> callback);
