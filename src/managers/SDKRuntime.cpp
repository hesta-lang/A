#include "SDKRuntime.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/crypto.hpp>

#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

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

    std::filesystem::path configDirectory() {
        return std::filesystem::path(Mod::get()->getConfigDir().string()) / "discord-rpc";
    }

    std::filesystem::path runtimeDirectory() {
        return configDirectory() / "runtime";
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
        if (!input) return false;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        return bytes.size() == expectedSize && hashMatches(bytes, expectedHash);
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

    bool createRuntimeFiles() {
        std::error_code error;
        std::filesystem::create_directories(runtimeDirectory(), error);
        if (error) {
            log::error("Cannot create Discord RPC runtime directory: {}", error.message());
            return false;
        }

        // This marker is generated locally. The AAR and SDK library remain
        // user-provided/downloaded assets; no APK modification is required.
        const auto manifest = configDirectory() / "sdk.json";
        std::ofstream output(manifest, std::ios::binary | std::ios::trunc);
        if (!output) {
            log::error("Cannot create Discord SDK runtime manifest.");
            return false;
        }
        output << "{\n"
               << "  \"sdk\": \"Discord Social SDK\",\n"
               << "  \"version\": \"1.10+\",\n"
               << "  \"abi\": \"arm64-v8a\",\n"
               << "  \"aar_sha256\": \"" << SDK_AAR_SHA256 << "\",\n"
               << "  \"library_sha256\": \"" << SDK_LIBRARY_SHA256 << "\"\n"
               << "}\n";
        return output.good();
    }

    void finishSetup(std::function<void(bool)> callback) {
        const auto aar = configDirectory() / "discord_partner_sdk.aar";
        const auto library = configDirectory() / "libdiscord_partner_sdk.so";
        if (!validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256) ||
            !validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
            FLAlertLayer::create(
                "Discord SDK Files Invalid",
                "The Discord SDK files are missing or invalid. Place the matching AAR and ARM64 .so in this mod's Geode config folder under discord-rpc, or allow the mod to download them. Rich Presence will remain disabled.",
                "OK"
            )->show();
            finish(std::move(callback), false);
            return;
        }
        finish(std::move(callback), createRuntimeFiles());
    }

    void downloadLibrary(std::function<void(bool)> callback);

    void downloadAAR(std::function<void(bool)> callback) {
        const auto destination = configDirectory() / "discord_partner_sdk.aar";
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_AAR_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_AAR_SIZE, SDK_AAR_SHA256)) {
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The Android SDK package could not be downloaded or verified. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                log::info("Discord SDK Android package downloaded and verified.");
                const auto library = configDirectory() / "libdiscord_partner_sdk.so";
                if (validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
                    finishSetup(std::move(callback));
                } else {
                    downloadLibrary(std::move(callback));
                }
            }
        );
    }

    void downloadLibrary(std::function<void(bool)> callback) {
        const auto destination = configDirectory() / "libdiscord_partner_sdk.so";
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_LIBRARY_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The native ARM64 Discord SDK could not be downloaded or verified. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                log::info("Discord SDK native library downloaded and verified.");
                finishSetup(std::move(callback));
            }
        );
    }

    void continueSetup(std::function<void(bool)> callback) {
        const auto aar = configDirectory() / "discord_partner_sdk.aar";
        const auto library = configDirectory() / "libdiscord_partner_sdk.so";
        const bool aarValid = validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256);
        const bool libraryValid = validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256);

        if (aarValid && libraryValid) {
            log::info("Discord SDK files found locally; using manual installation.");
            finishSetup(std::move(callback));
        } else if (!aarValid) {
            log::info("Discord SDK AAR missing or invalid; starting automatic download.");
            downloadAAR(std::move(callback));
        } else {
            log::info("Discord SDK native library missing or invalid; starting automatic download.");
            downloadLibrary(std::move(callback));
        }
    }
}

void ensureDiscordSDKRuntime(std::function<void(bool)> callback) {
    if (s_downloadInProgress) {
        log::warn("Discord SDK setup is already running; skipping duplicate request.");
        return;
    }
    s_downloadInProgress = true;

    std::error_code error;
    std::filesystem::create_directories(configDirectory(), error);
    if (error) {
        log::error("Cannot create Discord SDK config directory: {}", error.message());
        finish(std::move(callback), false);
        return;
    }

    const auto aar = configDirectory() / "discord_partner_sdk.aar";
    const auto library = configDirectory() / "libdiscord_partner_sdk.so";
    if (!validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256) ||
        !validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
        FLAlertLayer::create(
            "Downloading Discord SDK",
            "Discord Rich Presence is preparing its required components. You can also install the matching SDK files manually in this mod's Geode config folder under discord-rpc.",
            "OK"
        )->show();
    }

    // Manual files are preferred. Only an absent/invalid asset is downloaded;
    // valid manually installed files are preserved.
    continueSetup(std::move(callback));
}
