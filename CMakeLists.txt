cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(DiscordRichPresence VERSION 4.2.0)

file(GLOB_RECURSE SOURCES
    src/*.cpp
)

add_library(${PROJECT_NAME} SHARED ${SOURCES})

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
else()
    message(STATUS "Found Geode: $ENV{GEODE_SDK}")
endif()

target_include_directories(${PROJECT_NAME} PRIVATE src/)

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

# Discord Social SDK 1.10+ supports unauthenticated Rich Presence on Android.
# The SDK is bundled inside the .geode package and loaded through its RUNPATH.
if (ANDROID)
    option(DRPC_ENABLE_ANDROID_SOCIAL_SDK "Enable Discord Social SDK for Android" ON)
    option(DRPC_ANDROID_DIAGNOSTIC_INIT_ONLY "Only test SDK initialization; skip callbacks and presence" OFF)
    option(DRPC_ANDROID_DIAGNOSTIC_CLIENT_CONSTRUCTOR "Run isolated Client-constructor test at mod startup" OFF)

    # The NDK toolchain may expose the API level as ANDROID_PLATFORM
    # (for example "android-24") rather than CMAKE_SYSTEM_VERSION.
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
        message(WARNING "Could not determine Android API level from the toolchain; relying on the workflow's -DANDROID_PLATFORM=android-24 setting.")
    endif()

    if (DRPC_ENABLE_ANDROID_SOCIAL_SDK)
        set(DISCORD_SOCIAL_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/discord-social-sdk"
            CACHE PATH "Path to extracted Discord Social SDK for Android")
        set(DISCORD_SOCIAL_SDK_LIBRARY
            "${DISCORD_SOCIAL_SDK_ROOT}/libs/${ANDROID_ABI}/libdiscord_partner_sdk.so")

        if (NOT EXISTS "${DISCORD_SOCIAL_SDK_ROOT}/include/discordpp.h"
           OR NOT EXISTS "${DISCORD_SOCIAL_SDK_ROOT}/include/cdiscord.h"
           OR NOT EXISTS "${DISCORD_SOCIAL_SDK_LIBRARY}")
            message(FATAL_ERROR "Discord Social SDK is enabled but its headers or ABI library are missing: ${DISCORD_SOCIAL_SDK_ROOT}")
        endif()

        # Geode packages project resources into the .geode archive. Keep a copy
        # beside the mod's packaged resources so Android's linker can resolve
        # the SDK dependency through the mod binary's relative RUNPATH.
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/resources")
        configure_file("${DISCORD_SOCIAL_SDK_LIBRARY}"
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/libdiscord_partner_sdk.so" COPYONLY)

        add_library(discord_partner_sdk SHARED IMPORTED)
        set_target_properties(discord_partner_sdk PROPERTIES
            IMPORTED_LOCATION "${DISCORD_SOCIAL_SDK_LIBRARY}"
            IMPORTED_SONAME "libdiscord_partner_sdk.so")
        target_include_directories(${PROJECT_NAME} PRIVATE
            "${DISCORD_SOCIAL_SDK_ROOT}/include")
        target_link_libraries(${PROJECT_NAME} PRIVATE discord_partner_sdk)
        target_link_options(${PROJECT_NAME} PRIVATE
            "-Wl,-rpath,$ORIGIN/../../resources")
        target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_SOCIAL_SDK=1)

        if (DRPC_ANDROID_DIAGNOSTIC_INIT_ONLY)
            target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_DIAGNOSTIC_INIT_ONLY=1)
            message(WARNING "Diagnostic mode: callbacks and presence are disabled.")
        endif()
        if (DRPC_ANDROID_DIAGNOSTIC_CLIENT_CONSTRUCTOR)
            target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_DIAGNOSTIC_CLIENT_CONSTRUCTOR=1)
            message(WARNING "Diagnostic mode: isolated discordpp::Client constructor test.")
        endif()
        message(STATUS "Discord Social SDK enabled for Android ABI: ${ANDROID_ABI}")
    else()
        target_compile_definitions(${PROJECT_NAME} PRIVATE DRPC_ANDROID_NO_PRESENCE=1)
        message(WARNING "Android Rich Presence explicitly disabled by DRPC_ENABLE_ANDROID_SOCIAL_SDK=OFF.")
    endif()
else()
    CPMAddPackage("gh:EclipseMenu/discord-presence#3b50b08")
    target_link_libraries(${PROJECT_NAME} discord-rpc)
endif()

setup_geode_mod(${PROJECT_NAME} EXTERNALS ninxout.champions:1.0.0-alpha.1)
