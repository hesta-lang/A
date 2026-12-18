#include "SDKRuntime.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/crypto.hpp>

#include <filesystem>
#include <fstream>
#include <array>
#include <span>
#include <vector>
#include <memory>

using namespace geode;

namespace {
    constexpr char SDK_LIBRARY_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/libdiscord_partner_sdk.so";
    constexpr char SDK_AAR_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/discord_partner_sdk.aar";

    constexpr uintmax_t SDK_LIBRARY_SIZE = 14635384;
    constexpr uintmax_t SDK_AAR_SIZE = 30196368;
    constexpr char SDK_LIBRARY_SHA256[] = "e37ceba78a5b102c99bb2dc635814d646966a872e1f9ba22c16c2fbee902ea37";
    constexpr char SDK_AAR_SHA256[] = "4001d396ee59ee5883440811c965993e63b0c4b7c0010f0d164b84e8508ed978";

    async::TaskHolder<utils::web::WebResponse> s_downloadTask;
    bool s_downloadInProgress = false;

    std::filesystem::path runtimeDirectory() {
        return std::filesystem::path(Mod::get()->getConfigDir().string()) / "discord-sdk";
    }

    bool hashMatches(std::span<uint8_t const> bytes, const char* expected) {
        return geode::sha256(bytes).toString() == expected;
    }

    bool validFile(const std::filesystem::path& path, uintmax_t expectedSize, const char* expectedHash) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error) || error) return false;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size != expectedSize) return false;
        std::ifstream input(path, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        return input.eof() && bytes.size() == expectedSize && hashMatches(bytes, expectedHash);
    }
    bool writeResponse(utils::web::WebResponse const& response,
                       std::filesystem::path const& destination,
                       uintmax_t expectedSize, const char* expectedHash) {
        if (response.code() != 200) {
            log::error("Discord SDK download failed with HTTP status {}.", response.code());
            return false;
        }

        const auto& bytes = response.data();
        if (bytes.size() != expectedSize || !hashMatches(bytes, expectedHash)) {
            log::error("Discord SDK download failed size or SHA-256 verification.");
            return false;
        }

        auto temporary = destination;
        temporary += ".part";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) return false;
            output.write(reinterpret_cast<const char*>(bytes.data()),
                         static_cast<std::streamsize>(bytes.size()));
            if (!output.good()) {
                output.close();
                std::error_code ignored;
                std::filesystem::remove(temporary, ignored);
                return false;
            }
        }

        std::error_code error;
        std::filesystem::rename(temporary, destination, error);
        if (error) {
            std::filesystem::remove(destination, error);
            error.clear();
            std::filesystem::rename(temporary, destination, error);
        }
        if (error) {
            std::filesystem::remove(temporary, error);
            return false;
        }
        return validFile(destination, expectedSize, expectedHash);
    }

    void finish(std::function<void(bool)> callback, bool success) {
        s_downloadInProgress = false;
        if (callback) callback(success);
    }

    void downloadLibrary(std::function<void(bool)> callback) {
        const auto destination = runtimeDirectory() / "libdiscord_partner_sdk.so";
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_LIBRARY_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The native Discord SDK could not be downloaded. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                log::info("Discord SDK native library downloaded.");
                finish(std::move(callback), true);
            }
        );
    }

    void downloadAAR(std::function<void(bool)> callback) {
        const auto destination = runtimeDirectory() / "discord_partner_sdk.aar";
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_AAR_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_AAR_SIZE, SDK_AAR_SHA256)) {
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The Android SDK package could not be downloaded. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                log::info("Discord SDK Android package downloaded.");
                downloadLibrary(std::move(callback));
            }
        );
    }
}

void ensureDiscordSDKRuntime(std::function<void(bool)> callback) {
    if (s_downloadInProgress) return;
    s_downloadInProgress = true;

    const auto directory = runtimeDirectory();
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        log::error("Cannot create Discord SDK runtime directory: {}", error.message());
        finish(std::move(callback), false);
        return;
    }

    const auto aar = directory / "discord_partner_sdk.aar";
    const auto library = directory / "libdiscord_partner_sdk.so";
    if (validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256) &&
        validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
        finish(std::move(callback), true);
        return;
    }

    FLAlertLayer::create(
        "Downloading Discord SDK",
        "Discord Rich Presence is downloading the required components. Please wait...",
        "OK"
    )->show();

    // Download the AAR first, then the ARM64 native library. The bridge is only
    // loaded by RPCManager after both files have passed their size checks.
    downloadAAR(std::move(callback));
}
