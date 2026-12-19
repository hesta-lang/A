#include "RPCManager.hpp"
#include "SDKRuntime.hpp"

#if defined(DRPC_ANDROID_SOCIAL_SDK)
#include "DiscordBridge.hpp"
#include <dlfcn.h>
#include <filesystem>
#include <vector>
#elif !defined(DRPC_ANDROID_NO_PRESENCE)
#include <discord-rpc.hpp>
#endif

#include <Geode/loader/Log.hpp>

using namespace geode::log;

#if !defined(DRPC_ANDROID_SOCIAL_SDK)
#define APPLICATION_ID "1563310668881334374"
#endif

#if defined(DRPC_ANDROID_SOCIAL_SDK)
namespace {
    constexpr const char* APPLICATION_ID = "1563310668881334374";

    using InitializeFn = bool (*)(const char*, DrpcBridgeDispatch, DrpcBridgeLog);
    using RunCallbacksFn = void (*)();
    using UpdatePresenceFn = bool (*)(
        const char*, const char*, const char*, const char*, const char*, const char*,
        int64_t, int64_t, const char*, int, int, const DrpcBridgeButton*, size_t
    );
    using ClearPresenceFn = void (*)();

    void* s_sdkHandle = nullptr;
    void* s_bridgeHandle = nullptr;
    bool s_bridgeInitialized = false;
    InitializeFn s_initialize = nullptr;
    RunCallbacksFn s_runCallbacks = nullptr;
    UpdatePresenceFn s_updatePresence = nullptr;
    ClearPresenceFn s_clearPresence = nullptr;

    void dispatchDiscordTask(DrpcBridgeTask task, void* context) {
        geode::queueInMainThread([task, context] {
            if (task) task(context);
        });
    }

    void logDiscordSdkMessage(const char* message, int severity) {
        if (!message) return;
        switch (severity) {
            case 1:
            case 2:
                geode::log::info("Discord SDK: {}", message);
                break;
            case 3:
                geode::log::warn("Discord SDK: {}", message);
                break;
            case 4:
                geode::log::error("Discord SDK: {}", message);
                break;
            default:
                geode::log::debug("Discord SDK: {}", message);
                break;
        }
    }

    template <typename T>
    bool loadBridgeSymbol(T& output, const char* name) {
        output = reinterpret_cast<T>(dlsym(s_bridgeHandle, name));
        if (!output) {
            geode::log::error("Discord RPC bridge is missing symbol {}: {}", name, dlerror());
            return false;
        }
        return true;
    }

    bool loadAndroidDiscordBridge() {
        if (s_bridgeHandle) return s_bridgeInitialized;

        namespace fs = std::filesystem;
        const auto resources = geode::Mod::get()->getResourcesDir();
        const auto config = geode::Mod::get()->getConfigDir();
        const fs::path resourceDir(resources.string());
        const fs::path configDir = fs::path(config.string()) / "discord-rpc";
        const fs::path runtimeDir = configDir / "runtime";

        std::error_code error;
        fs::create_directories(runtimeDir, error);
        if (error) {
            geode::log::error("Discord RPC: cannot create private runtime directory: {}", error.message());
            return false;
        }

        const auto sdkPath = configDir / "libdiscord_partner_sdk.so";
        if (!fs::is_regular_file(sdkPath)) {
            geode::log::error("Discord RPC: native SDK file is missing: {}", sdkPath.string());
            return false;
        }

        // Load the downloaded SDK first and publish its symbols globally. The
        // bridge intentionally has no DT_NEEDED entry for this SDK; its imports
        // are resolved by Android's dynamic linker from this global handle.
        if (!s_sdkHandle) {
            dlerror();
            s_sdkHandle = dlopen(sdkPath.c_str(), RTLD_NOW | RTLD_GLOBAL);
            if (!s_sdkHandle) {
                geode::log::error("Discord RPC: failed to load downloaded SDK {}: {}",
                    sdkPath.string(), dlerror());
                return false;
            }
            geode::log::info("Discord RPC: downloaded Discord Social SDK loaded globally.");
        }

        const auto bridgeSource = resourceDir / "libdiscord_rpc_bridge.so";
        const auto bridgeDestination = runtimeDir / "libdiscord_rpc_bridge.so";
        if (!fs::exists(bridgeSource)) {
            geode::log::error("Discord RPC: packaged bridge is missing: {}", bridgeSource.string());
            return false;
        }
        fs::copy_file(bridgeSource, bridgeDestination, fs::copy_options::overwrite_existing, error);
        if (error) {
            geode::log::error("Discord RPC: failed to stage bridge: {}", error.message());
            return false;
        }

        const auto bridgePath = (runtimeDir / "libdiscord_rpc_bridge.so").string();
        dlerror();
        s_bridgeHandle = dlopen(bridgePath.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!s_bridgeHandle) {
            geode::log::error("Discord RPC: dlopen failed for {}: {}", bridgePath, dlerror());
            return false;
        }

        if (!loadBridgeSymbol(s_initialize, "drpc_bridge_initialize") ||
            !loadBridgeSymbol(s_runCallbacks, "drpc_bridge_run_callbacks") ||
            !loadBridgeSymbol(s_updatePresence, "drpc_bridge_update_presence") ||
            !loadBridgeSymbol(s_clearPresence, "drpc_bridge_clear_presence")) {
            dlclose(s_bridgeHandle);
            s_bridgeHandle = nullptr;
            return false;
        }

        if (!s_initialize(APPLICATION_ID, dispatchDiscordTask, logDiscordSdkMessage)) {
            geode::log::error("Discord Social SDK initialization failed. Verify SDK version and Discord installation.");
            dlclose(s_bridgeHandle);
            s_bridgeHandle = nullptr;
            s_initialize = nullptr;
            s_runCallbacks = nullptr;
            s_updatePresence = nullptr;
            s_clearPresence = nullptr;
            return false;
        }
        s_bridgeInitialized = true;
        geode::log::info("Discord Social SDK bridge loaded from the .geode package.");
        return true;
    }

    class DiscordCallbackPump final : public cocos2d::CCNode {
    public:
        static DiscordCallbackPump* create() {
            auto* node = new DiscordCallbackPump();
            if (node && node->init()) {
                node->autorelease();
                node->scheduleUpdate();
                return node;
            }
            delete node;
            return nullptr;
        }

        void update(float) override {
            if (s_runCallbacks) s_runCallbacks();
        }
    };

    DiscordCallbackPump* s_callbackPump = nullptr;

    void startDiscordCallbackPump() {
        if (!s_callbackPump) {
            s_callbackPump = DiscordCallbackPump::create();
            if (!s_callbackPump) {
                geode::log::error("Discord RPC: failed to create callback pump.");
            }
        }
    }

    void updateAndroidPresence(const RPCOptions& options) {
        if (!loadAndroidDiscordBridge()) return;

        const auto state = options.state.empty()
            ? RPCManager::get().defaultState : options.state;
        const auto details = options.details.empty()
            ? std::string("Playing Geometry Dash") : options.details;

        std::vector<DrpcBridgeButton> buttons;
        buttons.reserve(options.buttons.size());
        for (const auto& button : options.buttons) {
            buttons.push_back({button.title.c_str(), button.url.c_str()});
        }

        const auto startTimestamp = options.startTimestamp != 0
            ? options.startTimestamp
            : static_cast<int64_t>(RPCManager::get().startTime);

        if (!s_updatePresence(
            state.empty() ? "Playing Geometry Dash" : state.c_str(),
            details.c_str(),
            options.largeImage.c_str(),
            options.largeImageText.c_str(),
            options.smallImage.c_str(),
            options.smallImageText.c_str(),
            startTimestamp,
            options.endTimestamp,
            options.partyID.c_str(),
            options.partySize,
            options.maxPartySize,
            buttons.data(),
            buttons.size()
        )) {
            geode::log::warn("Discord Social SDK rejected the Rich Presence update.");
        }
    }
}
#endif

void RPCManager::initRPC() {
    if (hasInitializedRPC) return;
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    // The SDK may enqueue synchronization work during initialization.
    // Ensure the per-frame callback pump exists before creating the client.
    startDiscordCallbackPump();
    if (!s_callbackPump) {
        geode::log::error("Discord RPC: callback pump unavailable; SDK initialization skipped.");
        return;
    }
    ensureDiscordSDKRuntime([](bool ready) {
        if (!ready) {
            geode::log::error("Discord Rich Presence runtime download/validation failed; the game will continue without RPC.");
            return;
        }
        if (!loadAndroidDiscordBridge()) {
            geode::log::error("Discord Rich Presence could not initialize the downloaded Android SDK.");
            return;
        }
        RPCManager::get().hasInitializedRPC = true;
        updateAndroidPresence(RPCManager::get().currentOptions);
    });
    return;
#elif defined(DRPC_ANDROID_NO_PRESENCE)
    geode::log::warn("Discord Rich Presence is disabled in this non-Android build target.");
#else
    discord::RPCManager::get()
        .setClientID(APPLICATION_ID)
        .onReady([](discord::User const& user) {
            geode::log::info("connected to user {}#{} (user id: {})", user.username, user.discriminator, user.id);
        })
        .onDisconnected([](int errcode, std::string_view message) {
            geode::log::error("disconnected with error code {} - message: {}", errcode, message);
        })
        .initialize();
#endif
    hasInitializedRPC = true;
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    // Presence updates observed during the loading screen were cached.
    // Send the latest one only after the SDK is fully initialized.
    updateAndroidPresence(currentOptions);
#endif
}

void RPCManager::clearRPC() {
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    if (s_clearPresence) s_clearPresence();
#elif defined(DRPC_ANDROID_NO_PRESENCE)
    currentOptions = RPCOptions{};
#else
    discord::RPCManager::get().clearPresence();
#endif
}

void RPCManager::setRPC(RPCOptions options) {
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    if (options == currentOptions) return;
    currentOptions = options;
    // Observer can run while Geometry Dash is still loading. Cache its latest
    // state without touching dlopen or Discord's SDK before initRPC().
    if (!hasInitializedRPC) return;
    updateAndroidPresence(currentOptions);
#elif defined(DRPC_ANDROID_NO_PRESENCE)
    return;
#else
    if (options == currentOptions) return;
    currentOptions = options;
    auto& presence = discord::Presence::get();
    presence.clear();

    presence
        .setState(options.state.empty() ? defaultState : options.state)
        .setDetails(options.details)
        .setLargeImageKey(options.largeImage.empty() ? defaultLargeImage : options.largeImage)
        .setLargeImageText(options.largeImage.empty() ? defaultLargeImageText : options.largeImageText)
        .setSmallImageKey(options.smallImage)
        .setSmallImageText(options.smallImageText)
        .setStartTimestamp(options.startTimestamp != 0 ? options.startTimestamp : startTime)
        .setEndTimestamp(options.endTimestamp)
        .setPartyID(options.partyID)
        .setPartySize(options.partySize)
        .setPartyMax(options.maxPartySize)
        .setInstance(false);

    if (options.buttons.size() >= 1 && !options.buttons[0].title.empty()) {
        presence.setButton1(options.buttons[0].title, options.buttons[0].url);
    }
    if (options.buttons.size() >= 2 && !options.buttons[1].title.empty()) {
        presence.setButton2(options.buttons[1].title, options.buttons[1].url);
    }

    presence.refresh();
#endif
}

LevelDifficulty RPCManager::getDifficultyFromLevel(GJGameLevel* level) {
    if (level->m_autoLevel) return Auto;
    if (level->m_demon == 1) {
        switch (level->m_demonDifficulty) {
            case 3: return EasyDemon;
            case 4: return MediumDemon;
            case 0: return HardDemon;
            case 5: return InsaneDemon;
            case 6: return ExtremeDemon;
        }
    }
#define DIFF_INT(diff) static_cast<int>(GJDifficulty::diff)
    auto diff = level->getAverageDifficulty();
    if (level->m_levelType == GJLevelType::Main) diff = static_cast<int>(level->m_difficulty);
    switch (diff) {
        case 0: return NA;
        case DIFF_INT(Easy): return Easy;
        case DIFF_INT(Normal): return Normal;
        case DIFF_INT(Hard): return Hard;
        case DIFF_INT(Harder): return Harder;
        case DIFF_INT(Insane): return Insane;
    }
#undef DIFF_INT
    return NA;
}

std::string RPCManager::getAssetKey(LevelDifficulty difficulty) {
    switch (difficulty) {
        case NA: return "na";
        case Auto: return "auto";
        case Easy: return "easy";
        case Normal: return "normal";
        case Hard: return "hard";
        case Harder: return "harder";
        case Insane: return "insane";
        case EasyDemon: return "easy_demon";
        case MediumDemon: return "medium_demon";
        case HardDemon: return "hard_demon";
        case InsaneDemon: return "insane_demon";
        case ExtremeDemon: return "extreme_demon";
    }
}
