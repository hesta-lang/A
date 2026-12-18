#pragma once

#include <functional>

// Downloads the Android Social SDK runtime into the mod's private config directory.
// The callback is invoked on Geode's main thread after both files have been staged.
void ensureDiscordSDKRuntime(std::function<void(bool)> callback);
