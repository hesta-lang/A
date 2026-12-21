cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(DiscordRichPresence VERSION 4.2.0)

file(GLOB_RECURSE SOURCES
    src/*.cpp
)

# The bridge is built separately and loaded with dlopen().
# Android diagnostics keep an append-only runtime event trace for field testing.
list(REMOVE_ITEM SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/managers/DiscordBridge.cpp")

add_library(${PROJECT_NAME} SHARED ${SOURCES})

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
else()
    message(STATUS "Found Geode: $ENV{GEODE_SDK}")
endif()

target_include_directories(${PROJECT_NAME} PRIVATE src/)

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# Discord Social SDK 1.10+ supports unauthenticated Rich Presence on Android.
# The mod stages the bundled SDK and bridge in Geode's private runtime directory.
if (ANDROID)
    option(DRPC_ENABLE_ANDROID_SOCIAL_SDK "Enable Discord Social SDK for Android" OFF)

    set(DRPC_ANDROID_API_LEVEL "")
    if (DEFINED ANDROID_PLATFORM)
        string(REGEX MATCH "[0-9]+$" DRPC_ANDROID_API_LEVEL "${ANDROID_PLATFORM}")
    endif()
    if (NOT DRPC_ANDROID_API_LEVEL AND DEFINED ANDROID_PLATFORM_LEVEL)
        set(DRPC_ANDROID_API_LEVEL "${ANDROID_PLATFORM_LEVEL}")
    endif()
    if (NOT DRPC_ANDROID_API_LEVEL AND CMAKE_SYSTEM_VERSION MATCHES "^[0-9]+$")
        set(DRPC_ANDROID_API_LEVEL "${CMAKE_SYSTEM_VERSION}")
    endif()
    if (DRPC_ANDROID_API_LEVEL AND DRPC_ANDROID_API_LEVEL LESS 24)
        message(FATAL_ERROR "Discord Social SDK Android support requires Android 7.0 / API 24 or newer (detected API ${DRPC_ANDROID_API_LEVEL}).")
    elseif (NOT DRPC_ANDROID_API_LEVEL)
        message(WARNING "Could not determine Android API level; relying on -DANDROID_PLATFORM=android-24.")
    endif()

    if (DRPC_ENABLE_ANDROID_SOCIAL_SDK)
        set(DISCORD_SOCIAL_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/discord-social-sdk"
            CACHE PATH "Path to extracted Discord Social SDK for Android")
        set(DISCORD_SOCIAL_SDK_LIBRARY
            "${DISCORD_SOCIAL_SDK_ROOT}/libs/${ANDROID_ABI}/libdiscord_partner_sdk.so")

        if (NOT EXISTS "${DISCORD_SOCIAL_SDK_ROOT}/include/discordpp.h"
           OR NOT EXISTS "${DISCORD_SOCIAL_SDK_ROOT}/include/cdiscord.h"
           OR NOT EXISTS "${DISCORD_SOCIAL_SDK_LIBRARY}")
            message(FATAL_ERROR "Discord Social SDK headers or ABI library are missing: ${DISCORD_SOCIAL_SDK_ROOT}")
        endif()

        # The SDK library is intentionally not bundled. The mod downloads the
        # matching ARM64 runtime into its private config directory on first launch.
        # The bridge is bundled and resolves the downloaded SDK through $ORIGIN.
        add_library(discord_rpc_bridge SHARED src/managers/DiscordBridge.cpp)
        target_include_directories(discord_rpc_bridge PRIVATE
            src/managers
            "${DISCORD_SOCIAL_SDK_ROOT}/include")
        # Keep the bridge independent of a build-time SDK path. Android loads
        # the AAR-matched SDK from the private runtime directory with RTLD_GLOBAL
        # before dlopen() opens this bridge. This avoids linking against the
        # prebuilt SDK binary, which the current Android NDK linker rejects.
        # discordpp.h emits wrappers for the full Social SDK API, including
        # optional voice APIs that are not exported by the Android runtime.
        # Isolate functions/data so the linker can discard unused wrappers;
        # this keeps Rich Presence-only builds free of unresolved voice symbols.
        target_compile_options(discord_rpc_bridge PRIVATE
            -ffunction-sections
            -fdata-sections
        )
        target_link_options(discord_rpc_bridge PRIVATE
            "-Wl,--gc-sections"
            "-Wl,--unresolved-symbols=ignore-all"
            "-Wl,--allow-shlib-undefined"
            "-Wl,-rpath,$ORIGIN"
        )
        set_target_properties(discord_rpc_bridge PROPERTIES OUTPUT_NAME "discord_rpc_bridge")
        add_custom_command(TARGET discord_rpc_bridge POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:discord_rpc_bridge>"
                "${CMAKE_CURRENT_SOURCE_DIR}/resources/libdiscord_rpc_bridge.so")
        add_dependencies(${PROJECT_NAME} discord_rpc_bridge)

        target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_SOCIAL_SDK=1)
        message(STATUS "Discord Social SDK bridge enabled for Android ABI: ${ANDROID_ABI}")
    else()
        target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_NO_PRESENCE=1)
        message(WARNING "Android Rich Presence explicitly disabled.")
    endif()
else()
    # This project currently targets the official Geode Android loader package.
    # Do not fetch the legacy desktop-only discord-presence dependency in CI:
    # it is unavailable to unauthenticated GitHub runners and is not used by
    # the Android Social SDK implementation.
    target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_NO_PRESENCE=1)
    message(STATUS "Desktop Rich Presence disabled; Android builds use the bundled Discord Social SDK.")
endif()

setup_geode_mod(${PROJECT_NAME} EXTERNALS ninxout.champions:1.0.0-alpha.1)
