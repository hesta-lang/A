#include "DiscordBridge.hpp"

#define DISCORDPP_IMPLEMENTATION
#include <discordpp.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>

// The Android Social SDK binary omits this invite-handle destructor export,
// although discordpp.h emits a reference to it. This mod never creates or
// consumes ActivityInvite objects (it only publishes Rich Presence), so a
// no-op compatibility shim is safe for the RPC-only code path.
extern "C" __attribute__((visibility("default")))
void Discord_ActivityInvite_Drop(Discord_ActivityInvite* invite) {
    (void)invite;
}

namespace {
    std::shared_ptr<discordpp::Client> s_client;
    DrpcBridgeDispatch s_dispatch = nullptr;
    DrpcBridgeLog s_log = nullptr;

    struct BridgeLogPayload {
        std::string message;
        int severity;
    };

    void deliverBridgeLog(void* context) {
        std::unique_ptr<BridgeLogPayload> payload(
            static_cast<BridgeLogPayload*>(context)
        );
        if (s_log) s_log(payload->message.c_str(), payload->severity);
    }

    bool isImageUrl(const char* value) {
        if (!value || !*value) return false;
        const std::string url(value);
        return url.starts_with("https://") || url.starts_with("http://");
    }
}

extern "C" DRPC_BRIDGE_EXPORT bool drpc_bridge_initialize(
    const char* applicationId,
    const char* logDirectory,
    DrpcBridgeDispatch dispatch,
    DrpcBridgeLog logCallback
) {
    if (s_client) return true;
    if (!applicationId || !*applicationId) return false;

    if (logCallback) logCallback("Discord bridge: initialization entered.", 2);
    const auto sdkMajor = discordpp::Client::GetVersionMajor();
    const auto sdkMinor = discordpp::Client::GetVersionMinor();
    const auto sdkPatch = discordpp::Client::GetVersionPatch();
    const auto sdkHash = discordpp::Client::GetVersionHash();
    if (logCallback) {
        const auto version = std::to_string(sdkMajor) + "." +
            std::to_string(sdkMinor) + "." + std::to_string(sdkPatch);
        logCallback(("Discord bridge: native SDK version " + version +
            " (commit " + sdkHash + ").").c_str(), 2);
    }
    if (sdkMajor < 1 || (sdkMajor == 1 && sdkMinor < 10)) {
        if (logCallback) logCallback("Discord bridge: SDK 1.10+ is required for Android RPC.", 4);
        return false;
    }

    s_dispatch = dispatch;
    s_log = logCallback;
    if (s_log) s_log("Discord bridge: installing SDK synchronization executor.", 2);
    discordpp::SetSynchronizationContext([](std::function<void()> task) {
        if (!s_dispatch) {
            task();
            return;
        }

        auto* queuedTask = new std::function<void()>(std::move(task));
        s_dispatch(
            [](void* context) {
                std::unique_ptr<std::function<void()>> task(
                    static_cast<std::function<void()>*>(context)
                );
                (*task)();
            },
            queuedTask
        );
    });

    try {
        if (s_log) s_log("Discord bridge: constructing native SDK client.", 2);
        s_client = std::make_shared<discordpp::Client>();
        if (s_log) s_log("Discord bridge: native SDK client constructed.", 2);

        // Configure persistent SDK logging immediately after constructing Client.
        if (logDirectory && *logDirectory) {
            const bool logFileReady = s_client->SetLogDir(
                logDirectory, discordpp::LoggingSeverity::Verbose
            );
            if (s_log) {
                const std::string message = std::string("Discord bridge: SDK file logging ") +
                    (logFileReady ? "enabled at " : "could not be enabled at ") + logDirectory;
                s_log(message.c_str(), logFileReady ? 2 : 3);
            }
        } else if (s_log) {
            s_log("Discord bridge: SDK log directory was not supplied.", 3);
        }

        s_client->AddLogCallback(
            [](std::string message, discordpp::LoggingSeverity severity) {
                if (!s_dispatch || !s_log) return;
                auto* payload = new BridgeLogPayload{
                    std::move(message),
                    static_cast<int>(severity)
                };
                s_dispatch(deliverBridgeLog, payload);
            },
            discordpp::LoggingSeverity::Verbose
        );
        if (s_log) s_log("Discord bridge: assigning Discord Application ID.", 2);
        s_client->SetApplicationId(std::stoull(applicationId));
        if (s_log) s_log("Discord bridge: Application ID assigned; native initialization finished.", 2);
    } catch (const std::exception& error) {
        if (s_log) s_log((std::string("Discord bridge: C++ exception during initialization: ") +
            error.what()).c_str(), 4);
        s_client.reset();
        return false;
    } catch (...) {
        if (s_log) s_log("Discord bridge: unknown C++ exception during initialization.", 4);
        s_client.reset();
        return false;
    }
    return true;
}

extern "C" DRPC_BRIDGE_EXPORT void drpc_bridge_run_callbacks() {
    if (s_client) discordpp::RunCallbacks();
}

extern "C" DRPC_BRIDGE_EXPORT bool drpc_bridge_update_presence(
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
) {
    if (!s_client) return false;

    discordpp::Activity activity;
    activity.SetType(discordpp::ActivityTypes::Playing);
    activity.SetName("Geometry Dash");
    activity.SetState(state && *state ? state : "Playing Geometry Dash");
    activity.SetDetails(details && *details ? details : "Playing Geometry Dash");

    // Mobile activities must explicitly advertise Android support. Without this
    // platform bit, the SDK can accept an update while Discord omits it on mobile.
    activity.SetSupportedPlatforms(discordpp::ActivityGamePlatforms::Android);

    discordpp::ActivityAssets assets;
    bool hasAssets = false;
    if (isImageUrl(largeImage)) {
        assets.SetLargeImage(largeImage);
        if (largeImageText && *largeImageText) assets.SetLargeText(largeImageText);
        hasAssets = true;
    }
    if (isImageUrl(smallImage)) {
        assets.SetSmallImage(smallImage);
        if (smallImageText && *smallImageText) assets.SetSmallText(smallImageText);
        hasAssets = true;
    }
    if (hasAssets) activity.SetAssets(std::move(assets));

    if (startTimestamp > 0 || endTimestamp > 0) {
        discordpp::ActivityTimestamps timestamps;
        if (startTimestamp > 0) timestamps.SetStart(static_cast<uint64_t>(startTimestamp));
        if (endTimestamp > 0) timestamps.SetEnd(static_cast<uint64_t>(endTimestamp));
        activity.SetTimestamps(std::move(timestamps));
    }

    if (partyId && std::string(partyId).size() >= 2 && partySize >= 1) {
        discordpp::ActivityParty party;
        party.SetId(partyId);
        party.SetCurrentSize(partySize);
        party.SetMaxSize(maxPartySize >= partySize ? maxPartySize : 0);
        activity.SetParty(std::move(party));
    }

    for (size_t i = 0; buttons && i < buttonCount && i < 2; ++i) {
        if (!buttons[i].label || !*buttons[i].label || !buttons[i].url || !*buttons[i].url) continue;
        discordpp::ActivityButton button;
        button.SetLabel(buttons[i].label);
        button.SetUrl(buttons[i].url);
        activity.AddButton(std::move(button));
    }

    const bool selfTest = details && std::string(details) == "Discord Android RPC self-test";
    s_client->UpdateRichPresence(std::move(activity), [selfTest](discordpp::ClientResult result) {
        if (!s_log) return;

        const auto type = static_cast<int>(result.Type());
        const auto code = result.ErrorCode();
        const auto error = result.Error();
        const auto response = result.ResponseBody();
        const auto summary = result.ToString();
        const bool success = result.Successful();

        std::string message = std::string("RPC_UPDATE_RESULT=") +
            (success ? "SUCCESS" : "FAILURE") +
            " self_test=" + (selfTest ? "true" : "false") +
            " type=" + std::to_string(type) +
            " error_code=" + std::to_string(code) +
            " retryable=" + (result.Retryable() ? "true" : "false") +
            " error=" + error +
            " summary=" + summary;
        if (!response.empty()) message += " response=" + response;

        s_log(message.c_str(), success ? 2 : 4);
    });
    return true;
}

extern "C" DRPC_BRIDGE_EXPORT void drpc_bridge_clear_presence() {
    if (s_client) s_client->ClearRichPresence();
}
