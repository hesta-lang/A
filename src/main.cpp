#include <Geode/Geode.hpp>
#if defined(GEODE_IS_ANDROID)
#include <Geode/modify/MenuLayer.hpp>
#endif
#include <managers/RPCManager.hpp>
#include <managers/Observer.hpp>
#include <managers/SDKRuntime.hpp>

using namespace geode::prelude;

std::string getSysName() {
#if defined(GEODE_IS_WINDOWS)
    return "Windows";
#elif defined(GEODE_IS_ANDROID)
    return "Android";
#elif defined(GEODE_IS_IOS)
    return "iOS";
#else
    return "macOS";
#endif
}

$on_mod(Loaded) {
#if defined(GEODE_IS_ANDROID)
    ButtonSettingPressedEventV3(Mod::get(), "check-sdk-files").listen([](std::string_view buttonKey) {
        if (buttonKey == "check") checkDiscordSDKFiles();
    }).leak();

    ButtonSettingPressedEventV3(Mod::get(), "test-rpc").listen([](std::string_view buttonKey) {
        if (buttonKey == "test") RPCManager::get().runAutoTest();
    }).leak();
#endif
    auto& rpcManager = RPCManager::get();
#if !defined(GEODE_IS_ANDROID)
    rpcManager.initRPC();
#endif
    rpcManager.defaultState = "Browsing menus";
    rpcManager.defaultLargeImage = "gd-large";
    rpcManager.defaultLargeImageText = fmt::format("Playing Geometry Dash on {}", getSysName());
    rpcManager.startTime = time(0);

    // Start state observation immediately, but Android SDK startup is deferred
    // until MenuLayer has finished initializing.
    Observer::get();
}

#if defined(GEODE_IS_ANDROID)
class $modify(DiscordRPCMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) return false;

        // Do not load Discord's native SDK while Geode is still loading mods.
        // At this point the game has constructed its main-menu layer.
        RPCManager::get().initRPC();
        return true;
    }
};
#endif
