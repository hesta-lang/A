#include "SDKRuntime.hpp"

#include <Geode/Geode.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/web.hpp>
#include <Geode/utils/crypto.hpp>

#include <filesystem>
#include <fstream>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace geode;

namespace {
    constexpr char SDK_LIBRARY_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/libdiscord_partner_sdk.so";
    constexpr char SDK_AAR_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/discord_partner_sdk.aar";
    constexpr char SDK_DEX_URL[] =
        "https://github.com/hesta-lang/A/releases/download/discord-sdk-android/discord_social_sdk.dex";

    constexpr uintmax_t SDK_LIBRARY_SIZE = 8758872;
    constexpr uintmax_t SDK_AAR_SIZE = 30196368;
    constexpr uintmax_t SDK_DEX_SIZE = 468376;
    constexpr char SDK_LIBRARY_SHA256[] = "17e1b888e6f8857a77b02e80386fb5bfa2066a09800421e0516751b806a5284c";
    constexpr char SDK_AAR_SHA256[] = "4001d396ee59ee5883440811c965993e63b0c4b7c0010f0d164b84e8508ed978";
    constexpr char SDK_DEX_SHA256[] = "526e7a9a1748708a3c720ecc113d7cc4e9e9d54001beda4eda4e7a4243d50fff";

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
            log::error("[DRPC-DIAG] HTTP {} while downloading {}", response.code(), destination.filename().string());
            return false;
        }

        const auto& bytes = response.data();
        if (bytes.size() != expectedSize || !hashMatches(bytes, expectedHash)) {
            log::error("[DRPC-DIAG] Size/SHA-256 mismatch while downloading {}", destination.filename().string());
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
        discordRpcDiagnostic(success ? "runtime.setup.callback.success" : "runtime.setup.callback.failure");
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
               << "  \"library_sha256\": \"" << SDK_LIBRARY_SHA256 << "\",\n"
               << "  \"dex_sha256\": \"" << SDK_DEX_SHA256 << "\"\n"
               << "}\n";
        return output.good();
    }

    void finishSetup(std::function<void(bool)> callback) {
        const auto aar = configDirectory() / "discord_partner_sdk.aar";
        const auto library = configDirectory() / "libdiscord_partner_sdk.so";
        const auto dex = configDirectory() / "discord_social_sdk.dex";

        const bool aarValid = validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256);
        const bool libraryValid = validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256);
        const bool dexValid = validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256);
        discordRpcDiagnostic("runtime.validation.complete",
            std::string("aar=") + (aarValid ? "valid" : "invalid") +
            ", native=" + (libraryValid ? "valid" : "invalid") +
            ", dex=" + (dexValid ? "valid" : "invalid"));

        if (!aarValid || !libraryValid || !dexValid) {
            FLAlertLayer::create(
                "Discord SDK Files Invalid",
                "The Discord SDK files are missing or invalid. Place the matching AAR, ARM64 .so and DEX in this mod's Geode config folder under discord-rpc, or allow the mod to download them. Rich Presence will remain disabled.",
                "OK"
            )->show();
            discordRpcDiagnostic("runtime.validation.failed");
            finish(std::move(callback), false);
            return;
        }

        const bool created = createRuntimeFiles();
        discordRpcDiagnostic(created ? "runtime.files.created" : "runtime.files.failed");
        finish(std::move(callback), created);
    }

    void downloadDex(std::function<void(bool)> callback) {
        const auto destination = configDirectory() / "discord_social_sdk.dex";
        discordRpcDiagnostic("runtime.download.dex.begin");
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_DEX_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_DEX_SIZE, SDK_DEX_SHA256)) {
                    discordRpcDiagnostic("runtime.download.dex.failed");
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The Android SDK DEX runtime could not be downloaded or verified. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                discordRpcDiagnostic("runtime.download.dex.success");
                finishSetup(std::move(callback));
            }
        );
    }

    void downloadLibrary(std::function<void(bool)> callback);

    void downloadAAR(std::function<void(bool)> callback) {
        const auto destination = configDirectory() / "discord_partner_sdk.aar";
        discordRpcDiagnostic("runtime.download.aar.begin");
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_AAR_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_AAR_SIZE, SDK_AAR_SHA256)) {
                    discordRpcDiagnostic("runtime.download.aar.failed");
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The Android SDK package could not be downloaded or verified. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                discordRpcDiagnostic("runtime.download.aar.success");
                const auto library = configDirectory() / "libdiscord_partner_sdk.so";
                if (validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
                    const auto dex = configDirectory() / "discord_social_sdk.dex";
                    if (validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256)) finishSetup(std::move(callback));
                    else downloadDex(std::move(callback));
                } else {
                    downloadLibrary(std::move(callback));
                }
            }
        );
    }

    void downloadLibrary(std::function<void(bool)> callback) {
        const auto destination = configDirectory() / "libdiscord_partner_sdk.so";
        discordRpcDiagnostic("runtime.download.native.begin");
        s_downloadTask.spawn(
            utils::web::WebRequest().get(SDK_LIBRARY_URL),
            [destination, callback = std::move(callback)](utils::web::WebResponse response) mutable {
                if (!writeResponse(response, destination, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256)) {
                    discordRpcDiagnostic("runtime.download.native.failed");
                    FLAlertLayer::create(
                        "Discord SDK Download Failed",
                        "The matching native ARM64 Discord SDK could not be downloaded or verified. Rich Presence will remain disabled.",
                        "OK"
                    )->show();
                    finish(std::move(callback), false);
                    return;
                }
                discordRpcDiagnostic("runtime.download.native.success");
                const auto dex = configDirectory() / "discord_social_sdk.dex";
                if (validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256)) finishSetup(std::move(callback));
                else downloadDex(std::move(callback));
            }
        );
    }

    void continueSetup(std::function<void(bool)> callback) {
        const auto aar = configDirectory() / "discord_partner_sdk.aar";
        const auto library = configDirectory() / "libdiscord_partner_sdk.so";
        const auto dex = configDirectory() / "discord_social_sdk.dex";
        const bool aarValid = validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256);
        const bool libraryValid = validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256);
        const bool dexValid = validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256);

        discordRpcDiagnostic("runtime.assets.checked",
            std::string("aar=") + (aarValid ? "valid" : "missing/invalid") +
            ", native=" + (libraryValid ? "valid" : "missing/invalid") +
            ", dex=" + (dexValid ? "valid" : "missing/invalid"));

        if (!aarValid) {
            log::info("Discord SDK AAR missing or invalid; starting automatic download.");
            downloadAAR(std::move(callback));
        } else if (!libraryValid) {
            log::info("Matching Discord SDK native library missing or invalid; starting automatic download.");
            downloadLibrary(std::move(callback));
        } else if (!dexValid) {
            log::info("Discord SDK DEX missing or invalid; starting automatic download.");
            downloadDex(std::move(callback));
        } else {
            log::info("Discord SDK assets found locally; using manual installation.");
            finishSetup(std::move(callback));
        }
    }
}


void showDiscordSDKFileCheck() {
#if defined(GEODE_IS_ANDROID)
    discordRpcDiagnostic("runtime.manual_check.begin");

    const auto aar = configDirectory() / "discord_partner_sdk.aar";
    const auto library = configDirectory() / "libdiscord_partner_sdk.so";
    const auto dex = configDirectory() / "discord_social_sdk.dex";

    const bool aarValid = validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256);
    const bool libraryValid = validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256);
    const bool dexValid = validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256);

    discordRpcDiagnostic("runtime.manual_check.complete",
        std::string("aar=") + (aarValid ? "valid" : "missing/invalid") +
        ", native=" + (libraryValid ? "valid" : "missing/invalid") +
        ", dex=" + (dexValid ? "valid" : "missing/invalid"));

    if (aarValid && libraryValid && dexValid) {
        FLAlertLayer::create(
            "Discord SDK Files Found",
            "All required SDK files were found and passed SHA-256 verification:\n\n"
            "AAR: Valid\nARM64 .so: Valid\nDEX: Valid\n\n"
            "The files are ready for the runtime loader.",
            "OK"
        )->show();
        log::info("[DRPC-DIAG] Manual SDK check: all required files valid.");
        return;
    }

    std::string missing = "The following required files are missing or invalid:\n\n";
    if (!aarValid) missing += "• discord_partner_sdk.aar\n";
    if (!libraryValid) missing += "• libdiscord_partner_sdk.so\n";
    if (!dexValid) missing += "• discord_social_sdk.dex\n";
    missing += "\nPlace the matching files in this mod's Geode config folder under discord-rpc. "
               "The DEX is also required to load the Android Java SDK. "
               "This check does not download files.";
    FLAlertLayer::create("Discord SDK Files Not Found", missing, "OK")->show();
    log::warn("[DRPC-DIAG] Manual SDK check failed: {}",
        missing);
#else
    FLAlertLayer::create(
        "Android Only",
        "The Discord Social SDK file check is available on Android ARM64 only.",
        "OK"
    )->show();
#endif
}


void discordRpcDiagnostic(std::string_view stage, std::string_view detail) {
    static std::mutex mutex;
    static bool previousRead = false;
    std::lock_guard lock(mutex);

    try {
        const auto directory = runtimeDirectory();
        const auto marker = directory / "last-stage.txt";
        std::error_code error;
        std::filesystem::create_directories(directory, error);

        if (!previousRead) {
            previousRead = true;
            std::ifstream previous(marker, std::ios::binary);
            std::string oldStage;
            if (previous && std::getline(previous, oldStage) && !oldStage.empty()) {
                log::warn("[DRPC-DIAG] Previous launch last checkpoint: {} (this can also be a normal exit).", oldStage);
            } else {
                log::info("[DRPC-DIAG] No previous crash checkpoint is available.");
            }
        }

        log::info("[DRPC-DIAG] stage={}{}", stage,
            detail.empty() ? "" : std::string(" | ") + std::string(detail));

        if (error) {
            log::warn("[DRPC-DIAG] Could not create checkpoint directory: {}", error.message());
            return;
        }

        auto temporary = marker;
        temporary += ".part";
        {
            std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
            if (!output) {
                log::warn("[DRPC-DIAG] Could not write persistent checkpoint.");
                return;
            }
            output << stage << '\n' << detail << '\n';
            output.flush();
            if (!output.good()) return;
        }
        std::filesystem::rename(temporary, marker, error);
        if (error) {
            std::filesystem::remove(marker, error);
            error.clear();
            std::filesystem::rename(temporary, marker, error);
        }
        if (error) log::warn("[DRPC-DIAG] Checkpoint update failed: {}", error.message());
    } catch (const std::exception& exception) {
        log::warn("[DRPC-DIAG] Diagnostic writer exception: {}", exception.what());
    } catch (...) {
        log::warn("[DRPC-DIAG] Unknown diagnostic writer exception.");
    }
}


void checkDiscordSDKFiles() {
    discordRpcDiagnostic("runtime.manual_check.begin");

    const auto aar = configDirectory() / "discord_partner_sdk.aar";
    const auto library = configDirectory() / "libdiscord_partner_sdk.so";
    const auto dex = configDirectory() / "discord_social_sdk.dex";

    const bool aarValid = validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256);
    const bool libraryValid = validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256);
    const bool dexValid = validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256);

    discordRpcDiagnostic("runtime.manual_check.complete",
        std::string("aar=") + (aarValid ? "valid" : "missing/invalid") +
        ", native=" + (libraryValid ? "valid" : "missing/invalid") +
        ", dex=" + (dexValid ? "valid" : "missing/invalid"));

    if (aarValid && libraryValid && dexValid) {
        FLAlertLayer::create(
            "Discord SDK Files Found",
            "All required Discord SDK files were found and passed their SHA-256 checks. The AAR, ARM64 native library and DEX match the expected SDK release.",
            "OK"
        )->show();
        discordRpcDiagnostic("runtime.manual_check.success");
        return;
    }

    std::string missing;
    if (!aarValid) missing += "\\n• discord_partner_sdk.aar — missing or invalid";
    if (!libraryValid) missing += "\\n• libdiscord_partner_sdk.so — missing or invalid";
    if (!dexValid) missing += "\\n• discord_social_sdk.dex — missing or invalid";

    const auto folder = configDirectory().string();
    FLAlertLayer::create(
        "Discord SDK Files Not Found",
        fmt::format(
            "The following required files are missing or failed integrity checks:{}\\n\\nPlace the matching files in:\\n{}\\n\\nThis check does not download or modify files.",
            missing, folder
        ),
        "OK"
    )->show();
    discordRpcDiagnostic("runtime.manual_check.failed", missing);
}

void ensureDiscordSDKRuntime(std::function<void(bool)> callback) {
    discordRpcDiagnostic("runtime.setup.begin");
    if (s_downloadInProgress) {
        log::warn("[DRPC-DIAG] Discord SDK setup is already running; skipping duplicate request.");
        return;
    }
    s_downloadInProgress = true;

    std::error_code error;
    std::filesystem::create_directories(configDirectory(), error);
    if (error) {
        discordRpcDiagnostic("runtime.config_directory.failed", error.message());
        log::error("Cannot create Discord SDK config directory: {}", error.message());
        finish(std::move(callback), false);
        return;
    }
    discordRpcDiagnostic("runtime.config_directory.ready");

    const auto aar = configDirectory() / "discord_partner_sdk.aar";
    const auto library = configDirectory() / "libdiscord_partner_sdk.so";
    const auto dex = configDirectory() / "discord_social_sdk.dex";
    if (!validFile(aar, SDK_AAR_SIZE, SDK_AAR_SHA256) ||
        !validFile(library, SDK_LIBRARY_SIZE, SDK_LIBRARY_SHA256) ||
        !validFile(dex, SDK_DEX_SIZE, SDK_DEX_SHA256)) {
        FLAlertLayer::create(
            "Downloading Discord SDK",
            "Discord Rich Presence is preparing its required components. You can also install the matching AAR, ARM64 .so and DEX in this mod's Geode config folder under discord-rpc.",
            "OK"
        )->show();
    }

    continueSetup(std::move(callback));
}
