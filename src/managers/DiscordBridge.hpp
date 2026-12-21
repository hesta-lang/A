#pragma once

#include <cstddef>
#include <cstdint>

#if defined(__GNUC__)
#define DRPC_BRIDGE_EXPORT __attribute__((visibility("default")))
#else
#define DRPC_BRIDGE_EXPORT
#endif

extern "C" {
using DrpcBridgeTask = void (*)(void*);
using DrpcBridgeDispatch = void (*)(DrpcBridgeTask, void*);
using DrpcBridgeLog = void (*)(const char*, int);

struct DrpcBridgeButton {
    const char* label;
    const char* url;
};

DRPC_BRIDGE_EXPORT bool drpc_bridge_initialize(const char* applicationId, const char* logDirectory, DrpcBridgeDispatch dispatch, DrpcBridgeLog logCallback);
DRPC_BRIDGE_EXPORT void drpc_bridge_run_callbacks();
DRPC_BRIDGE_EXPORT bool drpc_bridge_update_presence(
    const char* state,
    const char* details,
    const char* largeImage,
    const char* largeImageText,
    const char* smallImage,
    const char* smallImageText,
    int64_t startTimestamp,
    int64_t endTimestamp,
    const char* partyId,
    int partySize,
    int maxPartySize,
    const DrpcBridgeButton* buttons,
    size_t buttonCount
);
DRPC_BRIDGE_EXPORT void drpc_bridge_clear_presence();
}
