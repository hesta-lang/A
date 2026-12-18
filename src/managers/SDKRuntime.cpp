#include "SDKRuntime.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>

#include <filesystem>
#include <fstream>
#include <array>
#include <memory>

using namespace geode;

namespace {
    constexpr char SDK_LIBRARY_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/libdiscord_partner_sdk.so";
    constexpr char SDK_AAR_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/discord_partner_sdk.aar";

    constexpr uintmax_t SDK_LIBRARY_SIZE = 14635384;
    constexpr uintmax_t SDK_AAR_SIZE = 30196368;

    async::TaskHolder<utils::web::WebResponse> s_downloadTask;
    bool s_downloadInProgress = false;

    std::filesystem::path runtimeDirectory() {
        return std::filesystem::path(Mod::get()->getConfigDir().string()) / "discord-sdk";
    }

    bool validFile(const std::filesystem::path& path, uintmax_t expectedSize) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(path, error) || error) return false;
        const auto size = std::filesystem::file_size(path, error);
        if (error || size != expectedSize) return false;

        std::ifstream input(path, std::ios::binary);
        std::array<unsigned char, 4> magic{};
        input.read(reinterpret_cast<char*>(magic.data()), magic.size());
        if (input.gcount() != static_cast<std::streamsize>(magic.size())) return false;

        if (path.extension() == ".aar") {
            return magic[0] == 0x50 && magic[1] == 0x4b;
        }
        return magic[0] == 0x7f && magic[1] == 'E' &&
               magic[2] == 'L' && magic[3] == 'F';
    }

    bool writeResponse(utils::web::WebResponse const& response,
                       std::filesystem::path const& destination,
                       uintmax_t expectedSize) {
        if (response.code() != 200) {
            log::error("Discord SDK download failed with HTTP status {}.", response.code());
            return false;
        }

        const auto& bytes = response.data();
        if (bytes.size() != expectedSize) {
            log::error("Discord SDK download has an unexpected size ({} bytes; expected {}).",
                       bytes.size(), expectedSize);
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
        return validFile(destination, expectedSize);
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
                if (!writeResponse(response, destination, SDK_LIBRARY_SIZE)) {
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
                if (!writeResponse(response, destination, SDK_AAR_SIZE)) {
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
    if (validFile(aar, SDK_AAR_SIZE) && validFile(library, SDK_LIBRARY_SIZE)) {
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
