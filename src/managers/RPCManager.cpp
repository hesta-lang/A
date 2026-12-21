#include "RPCManager.hpp"
#include "SDKRuntime.hpp"
#include "Observer.hpp"

#if defined(DRPC_ANDROID_SOCIAL_SDK)
#include "DiscordBridge.hpp"
#include <dlfcn.h>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>
#include <chrono>
#include <jni.h>
#include <Geode/cocos/platform/android/jni/JniHelper.h>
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

    using InitializeFn = bool (*)(const char*, const char*, DrpcBridgeDispatch, DrpcBridgeLog);
    using RunCallbacksFn = void (*)();
    using UpdatePresenceFn = bool (*)(
        const char*, const char*, const char*, const char*, const char*, const char*,
        int64_t, int64_t, const char*, int, int, const DrpcBridgeButton*, size_t
    );
    using ClearPresenceFn = void (*)();

    void* s_sdkHandle = nullptr;
    void* s_bridgeHandle = nullptr;
    jobject s_sdkClassLoader = nullptr;
    jclass s_sdkBootstrapClass = nullptr;
    bool s_javaSdkInitialized = false;
    std::filesystem::path s_nativeRuntimeDir;
    std::filesystem::path s_nativeLibraryDir;
    bool s_bridgeInitialized = false;
    void JNICALL nativeOnActivityStopped(JNIEnv*, jclass) {
        // Backgrounding is not an exit: pause updates but preserve the last
        // published Discord activity until the Activity is actually finishing.
        discordRpcDiagnostic("android.activity.stopped", "preserving Discord presence");
        RPCManager::get().setAppActive(false);
    }

    void JNICALL nativeOnActivityResumed(JNIEnv*, jclass) {
        discordRpcDiagnostic("android.activity.resumed", "resuming Discord presence");
        RPCManager::get().setAppActive(true);
        Observer::get().updateRPC();
    }

    void JNICALL nativeOnActivityDestroyed(JNIEnv*, jclass) {
        discordRpcDiagnostic("android.activity.destroyed", "clearing Discord presence on final Activity exit");
        RPCManager::get().clearRPC();
    }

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
        const std::string_view text(message);
        if (text.starts_with("RPC_UPDATE_RESULT=")) {
            discordRpcDiagnostic("rpc.sdk_callback", text);
        }
        switch (severity) {
            case 1:
            case 2:
                geode::log::info("[DRPC-DIAG] SDK: {}", message);
                break;
            case 3:
                geode::log::warn("[DRPC-DIAG] SDK: {}", message);
                break;
            case 4:
                geode::log::error("[DRPC-DIAG] SDK: {}", message);
                break;
            default:
                geode::log::debug("[DRPC-DIAG] SDK: {}", message);
                break;
        }
    }


    std::string describeAndClearJavaException(JNIEnv* env) {
        if (!env || !env->ExceptionCheck()) return {};
        jthrowable exception = env->ExceptionOccurred();
        env->ExceptionClear();
        std::string description = "Java exception";
        if (exception) {
            jclass throwableClass = env->GetObjectClass(exception);
            if (throwableClass) {
                jmethodID toString = env->GetMethodID(throwableClass, "toString", "()Ljava/lang/String;");
                if (toString && !env->ExceptionCheck()) {
                    auto value = static_cast<jstring>(env->CallObjectMethod(exception, toString));
                    if (!env->ExceptionCheck() && value) {
                        const char* chars = env->GetStringUTFChars(value, nullptr);
                        if (chars) {
                            description = chars;
                            env->ReleaseStringUTFChars(value, chars);
                        }
                        env->DeleteLocalRef(value);
                    }
                }
                if (env->ExceptionCheck()) env->ExceptionClear();
                env->DeleteLocalRef(throwableClass);
            }
            env->DeleteLocalRef(exception);
        }
        return description;
    }

    jobject findAndroidActivity(JNIEnv* env, jclass activityClass) {
        struct MethodCandidate {
            const char* className;
            const char* methodName;
            const char* signature;
        };
        static constexpr MethodCandidate methods[] = {
            {"org/cocos2dx/lib/Cocos2dxActivity", "getContext", "()Landroid/content/Context;"},
            {"org/cocos2dx/lib/Cocos2dxHelper", "getActivity", "()Lorg/cocos2dx/lib/Cocos2dxActivity;"},
            {"org/cocos2dx/lib/Cocos2dxHelper", "getActivity", "()Landroid/app/Activity;"},
            {"org/cocos2dx/lib/Cocos2dxHelper", "getContext", "()Landroid/content/Context;"},
            {"com/geode/launcher/GeometryDashActivity", "getContext", "()Landroid/content/Context;"}
        };

        for (const auto& candidate : methods) {
            jclass owner = env->FindClass(candidate.className);
            if (describeAndClearJavaException(env).size() || !owner) continue;
            jmethodID method = env->GetStaticMethodID(owner, candidate.methodName, candidate.signature);
            if (describeAndClearJavaException(env).size() || !method) {
                env->DeleteLocalRef(owner);
                continue;
            }
            jobject result = env->CallStaticObjectMethod(owner, method);
            const auto exception = describeAndClearJavaException(env);
            env->DeleteLocalRef(owner);
            if (!exception.empty()) {
                geode::log::warn("[DRPC-DIAG] Activity lookup {}.{} failed: {}",
                    candidate.className, candidate.methodName, exception);
                continue;
            }
            if (result && env->IsInstanceOf(result, activityClass)) {
                geode::log::info("[DRPC-DIAG] Activity obtained from {}.{}.",
                    candidate.className, candidate.methodName);
                return result;
            }
            if (result) env->DeleteLocalRef(result);
        }

        // Fallback for game/launcher builds that expose the Activity only in a
        // static field. Restrict the scan to known game/Geode classes.
        jclass classClass = env->FindClass("java/lang/Class");
        if (describeAndClearJavaException(env).size() || !classClass) return nullptr;
        jclass fieldClass = env->FindClass("java/lang/reflect/Field");
        if (describeAndClearJavaException(env).size() || !fieldClass) {
            env->DeleteLocalRef(classClass);
            return nullptr;
        }
        jclass modifierClass = env->FindClass("java/lang/reflect/Modifier");
        if (describeAndClearJavaException(env).size() || !modifierClass) {
            env->DeleteLocalRef(fieldClass);
            env->DeleteLocalRef(classClass);
            return nullptr;
        }

        jmethodID getFields = env->GetMethodID(classClass, "getDeclaredFields", "()[Ljava/lang/reflect/Field;");
        jmethodID getModifiers = env->GetMethodID(fieldClass, "getModifiers", "()I");
        jmethodID setAccessible = env->GetMethodID(fieldClass, "setAccessible", "(Z)V");
        jmethodID getField = env->GetMethodID(fieldClass, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
        jmethodID isStatic = env->GetStaticMethodID(modifierClass, "isStatic", "(I)Z");
        if (!getFields || !getModifiers || !setAccessible || !getField || !isStatic ||
            !describeAndClearJavaException(env).empty()) {
            env->DeleteLocalRef(modifierClass);
            env->DeleteLocalRef(fieldClass);
            env->DeleteLocalRef(classClass);
            return nullptr;
        }

        static constexpr const char* classes[] = {
            "org/cocos2dx/lib/Cocos2dxActivity",
            "org/cocos2dx/lib/Cocos2dxHelper",
            "com/customRobTop/BaseRobTopActivity",
            "com/customRobTop/DefaultRobTopActivity",
            "com/geode/launcher/GeometryDashActivity",
            "com/geode/launcher/utils/GeodeUtils"
        };
        jobject found = nullptr;
        for (const char* name : classes) {
            jclass owner = env->FindClass(name);
            if (describeAndClearJavaException(env).size() || !owner) continue;
            auto fields = static_cast<jobjectArray>(env->CallObjectMethod(owner, getFields));
            if (!describeAndClearJavaException(env).empty() || !fields) {
                env->DeleteLocalRef(owner);
                continue;
            }
            const jsize count = env->GetArrayLength(fields);
            for (jsize index = 0; index < count && !found; ++index) {
                jobject field = env->GetObjectArrayElement(fields, index);
                if (!field) continue;
                jint modifiers = env->CallIntMethod(field, getModifiers);
                if (!describeAndClearJavaException(env).empty()) {
                    env->DeleteLocalRef(field);
                    continue;
                }
                const bool staticField = env->CallStaticBooleanMethod(modifierClass, isStatic, modifiers);
                if (!describeAndClearJavaException(env).empty() || !staticField) {
                    env->DeleteLocalRef(field);
                    continue;
                }
                env->CallVoidMethod(field, setAccessible, JNI_TRUE);
                if (!describeAndClearJavaException(env).empty()) {
                    env->DeleteLocalRef(field);
                    continue;
                }
                jobject value = env->CallObjectMethod(field, getField, nullptr);
                if (!describeAndClearJavaException(env).empty() || !value) {
                    if (value) env->DeleteLocalRef(value);
                    env->DeleteLocalRef(field);
                    continue;
                }
                if (env->IsInstanceOf(value, activityClass)) {
                    found = value;
                    geode::log::info("[DRPC-DIAG] Activity found in static field of {}.", name);
                } else {
                    env->DeleteLocalRef(value);
                }
                env->DeleteLocalRef(field);
            }
            env->DeleteLocalRef(fields);
            env->DeleteLocalRef(owner);
            if (found) break;
        }
        env->DeleteLocalRef(modifierClass);
        env->DeleteLocalRef(fieldClass);
        env->DeleteLocalRef(classClass);
        return found;
    }

    bool initializeAndroidJavaSdk() {
        if (s_javaSdkInitialized && s_sdkClassLoader && s_sdkBootstrapClass) return true;
        discordRpcDiagnostic("jni.bootstrap.begin");

        JavaVM* vm = cocos2d::JniHelper::getJavaVM();
        if (!vm) {
            discordRpcDiagnostic("jni.vm.missing");
            geode::log::error("[DRPC-DIAG] Android JavaVM is unavailable.");
            return false;
        }

        JNIEnv* env = nullptr;
        bool attached = false;
        const jint envStatus = vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
        if (envStatus == JNI_EDETACHED) {
            if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
                discordRpcDiagnostic("jni.thread.attach.failed");
                geode::log::error("[DRPC-DIAG] Could not attach native thread to Android JVM.");
                return false;
            }
            attached = true;
        } else if (envStatus != JNI_OK || !env) {
            discordRpcDiagnostic("jni.environment.failed", std::to_string(envStatus));
            geode::log::error("[DRPC-DIAG] Could not obtain JNIEnv: {}.", envStatus);
            return false;
        }

        bool success = false;
        jclass activityClass = nullptr;
        jobject activity = nullptr;
        jobject classLoader = nullptr;
        jobject dexLoader = nullptr;
        jclass bootstrapClass = nullptr;
        jstring dexPathString = nullptr;
        jstring optimizedPathString = nullptr;
        jstring nativePathString = nullptr;
        jstring classNameString = nullptr;
        jstring codeCachePathString = nullptr;
        jobject codeCacheFile = nullptr;

        do {
            activityClass = env->FindClass("android/app/Activity");
            auto exception = describeAndClearJavaException(env);
            if (!activityClass || !exception.empty()) {
                discordRpcDiagnostic("jni.activity.class.failed", exception);
                break;
            }

            activity = findAndroidActivity(env, activityClass);
            if (!activity) {
                discordRpcDiagnostic("jni.activity.not_found");
                geode::log::error("[DRPC-DIAG] Could not locate Geometry Dash's Android Activity.");
                break;
            }
            discordRpcDiagnostic("jni.activity.found");

            jclass contextClass = env->FindClass("android/content/Context");
            exception = describeAndClearJavaException(env);
            if (!contextClass || !exception.empty()) {
                discordRpcDiagnostic("jni.context.class.failed", exception);
                break;
            }
            jmethodID getClassLoader = env->GetMethodID(contextClass, "getClassLoader", "()Ljava/lang/ClassLoader;");
            jmethodID getCodeCacheDir = env->GetMethodID(contextClass, "getCodeCacheDir", "()Ljava/io/File;");
            exception = describeAndClearJavaException(env);
            if (!getClassLoader || !getCodeCacheDir || !exception.empty()) {
                discordRpcDiagnostic("jni.context.methods.failed", exception);
                env->DeleteLocalRef(contextClass);
                break;
            }

            classLoader = env->CallObjectMethod(activity, getClassLoader);
            exception = describeAndClearJavaException(env);
            if (!classLoader || !exception.empty()) {
                discordRpcDiagnostic("jni.parent_classloader.failed", exception);
                env->DeleteLocalRef(contextClass);
                break;
            }

            codeCacheFile = env->CallObjectMethod(activity, getCodeCacheDir);
            exception = describeAndClearJavaException(env);
            env->DeleteLocalRef(contextClass);
            if (!codeCacheFile || !exception.empty()) {
                discordRpcDiagnostic("jni.code_cache_dir.failed", exception);
                break;
            }
            jclass fileClass = env->FindClass("java/io/File");
            exception = describeAndClearJavaException(env);
            if (!fileClass || !exception.empty()) {
                discordRpcDiagnostic("jni.file.class.failed", exception);
                break;
            }
            jmethodID getAbsolutePath = env->GetMethodID(fileClass, "getAbsolutePath", "()Ljava/lang/String;");
            exception = describeAndClearJavaException(env);
            if (!getAbsolutePath || !exception.empty()) {
                discordRpcDiagnostic("jni.file.path_method.failed", exception);
                env->DeleteLocalRef(fileClass);
                break;
            }
            codeCachePathString = static_cast<jstring>(env->CallObjectMethod(codeCacheFile, getAbsolutePath));
            exception = describeAndClearJavaException(env);
            env->DeleteLocalRef(fileClass);
            if (!codeCachePathString || !exception.empty()) {
                discordRpcDiagnostic("jni.code_cache_path.failed", exception);
                break;
            }
            const char* codeCacheChars = env->GetStringUTFChars(codeCachePathString, nullptr);
            if (!codeCacheChars) {
                discordRpcDiagnostic("jni.code_cache_path.string_failed");
                break;
            }
            const std::filesystem::path codeCachePath(codeCacheChars);
            env->ReleaseStringUTFChars(codeCachePathString, codeCacheChars);

            const auto configDirectory = std::filesystem::path(geode::Mod::get()->getConfigDir().string()) / "discord-rpc";
            const auto resourceDirectory = std::filesystem::path(geode::Mod::get()->getResourcesDir().string());
            s_nativeRuntimeDir = codeCachePath / "discord-rpc";
            s_nativeLibraryDir = s_nativeRuntimeDir / "lib";
            const auto dexPath = s_nativeRuntimeDir / "discord_social_sdk.dex";
            const auto optimizedDirectory = s_nativeRuntimeDir / "opt";
            const auto sdkSource = configDirectory / "libdiscord_partner_sdk.so";
            const auto dexSource = configDirectory / "discord_social_sdk.dex";
            const auto bridgeSource = resourceDirectory / "libdiscord_rpc_bridge.so";

            std::error_code fsError;
            std::filesystem::create_directories(optimizedDirectory, fsError);
            if (!fsError) std::filesystem::create_directories(s_nativeLibraryDir, fsError);
            if (fsError) {
                discordRpcDiagnostic("jni.runtime_dirs.failed", fsError.message());
                break;
            }
            discordRpcDiagnostic("jni.runtime_dirs.created");

            auto stageFile = [&](const std::filesystem::path& source, const std::filesystem::path& destination,
                                 const char* stage) -> bool {
                if (!std::filesystem::is_regular_file(source)) {
                    discordRpcDiagnostic(std::string(stage) + ".source_missing", source.string());
                    return false;
                }
                std::error_code copyError;
                std::filesystem::copy_file(source, destination, std::filesystem::copy_options::overwrite_existing, copyError);
                if (copyError) {
                    discordRpcDiagnostic(std::string(stage) + ".copy_failed", copyError.message());
                    return false;
                }
                discordRpcDiagnostic(std::string(stage) + ".copied", destination.string());
                return true;
            };

            if (!stageFile(dexSource, dexPath, "jni.dex")) break;
            if (!stageFile(sdkSource, s_nativeLibraryDir / "libdiscord_partner_sdk.so", "jni.sdk_native")) break;
            if (!stageFile(bridgeSource, s_nativeLibraryDir / "libdiscord_rpc_bridge.so", "jni.bridge")) break;

            // Load the SDK natively before DexClassLoader/System.loadLibrary sees it.
            // On Android 10, reopening a library first loaded by a Java classloader
            // may return its handle without promoting its exports into RTLD_GLOBAL.
            // The C++ bridge has unresolved Discord_* imports, so load it globally
            // from the app's native linker namespace before Java SDK initialization.
            if (!s_sdkHandle) {
                const auto sdkNativePath = (s_nativeLibraryDir / "libdiscord_partner_sdk.so").string();
                discordRpcDiagnostic("native.sdk.preload_global.begin", sdkNativePath);
                dlerror();
                s_sdkHandle = dlopen(sdkNativePath.c_str(), RTLD_NOW | RTLD_GLOBAL);
                if (!s_sdkHandle) {
                    const char* error = dlerror();
                    discordRpcDiagnostic("native.sdk.preload_global.failed",
                        error ? error : "unknown dlopen error");
                    break;
                }
                void* handleFree = dlsym(s_sdkHandle, "Discord_Free");
                void* globalFree = dlsym(RTLD_DEFAULT, "Discord_Free");
                if (!handleFree || !globalFree) {
                    discordRpcDiagnostic("native.sdk.preload_global.symbol_check.failed",
                        std::string("handle=") + (handleFree ? "found" : "missing") +
                        ", global=" + (globalFree ? "found" : "missing"));
                    break;
                }
                discordRpcDiagnostic("native.sdk.preload_global.success",
                    "Discord_Free resolved from handle and RTLD_DEFAULT");
            }

            jclass dexClassLoaderClass = env->FindClass("dalvik/system/DexClassLoader");
            exception = describeAndClearJavaException(env);
            if (!dexClassLoaderClass || !exception.empty()) {
                discordRpcDiagnostic("jni.dexclassloader.class.failed", exception);
                break;
            }
            jmethodID dexConstructor = env->GetMethodID(
                dexClassLoaderClass, "<init>",
                "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/ClassLoader;)V"
            );
            exception = describeAndClearJavaException(env);
            if (!dexConstructor || !exception.empty()) {
                discordRpcDiagnostic("jni.dexclassloader.constructor.failed", exception);
                env->DeleteLocalRef(dexClassLoaderClass);
                break;
            }

            dexPathString = env->NewStringUTF(dexPath.string().c_str());
            optimizedPathString = env->NewStringUTF(optimizedDirectory.string().c_str());
            nativePathString = env->NewStringUTF(s_nativeLibraryDir.string().c_str());
            if (!dexPathString || !optimizedPathString || !nativePathString) {
                exception = describeAndClearJavaException(env);
                discordRpcDiagnostic("jni.dexclassloader.paths.failed", exception);
                env->DeleteLocalRef(dexClassLoaderClass);
                break;
            }

            dexLoader = env->NewObject(
                dexClassLoaderClass, dexConstructor,
                dexPathString, optimizedPathString, nativePathString, classLoader
            );
            exception = describeAndClearJavaException(env);
            env->DeleteLocalRef(dexClassLoaderClass);
            if (!dexLoader || !exception.empty()) {
                discordRpcDiagnostic("jni.dexclassloader.create.failed", exception);
                break;
            }
            discordRpcDiagnostic("jni.dexclassloader.created");

            jclass loaderClass = env->FindClass("java/lang/ClassLoader");
            exception = describeAndClearJavaException(env);
            if (!loaderClass || !exception.empty()) {
                discordRpcDiagnostic("jni.classloader.class.failed", exception);
                break;
            }
            jmethodID loadClass = env->GetMethodID(loaderClass, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
            exception = describeAndClearJavaException(env);
            env->DeleteLocalRef(loaderClass);
            if (!loadClass || !exception.empty()) {
                discordRpcDiagnostic("jni.classloader.load_method.failed", exception);
                break;
            }

            classNameString = env->NewStringUTF("com.hesta.discordrpc.DiscordSdkBootstrap");
            bootstrapClass = static_cast<jclass>(env->CallObjectMethod(dexLoader, loadClass, classNameString));
            exception = describeAndClearJavaException(env);
            if (!bootstrapClass || !exception.empty()) {
                discordRpcDiagnostic("jni.bootstrap.class_load.failed", exception);
                break;
            }
            discordRpcDiagnostic("jni.bootstrap.class_loaded");

            JNINativeMethod lifecycleMethods[] = {
                { const_cast<char*>("nativeOnActivityStopped"), const_cast<char*>("()V"), reinterpret_cast<void*>(nativeOnActivityStopped) },
                { const_cast<char*>("nativeOnActivityResumed"), const_cast<char*>("()V"), reinterpret_cast<void*>(nativeOnActivityResumed) },
                { const_cast<char*>("nativeOnActivityDestroyed"), const_cast<char*>("()V"), reinterpret_cast<void*>(nativeOnActivityDestroyed) }
            };
            const jint lifecycleRegisterResult = env->RegisterNatives(bootstrapClass, lifecycleMethods, 3);
            const std::string lifecycleRegisterException = describeAndClearJavaException(env);
            if (lifecycleRegisterResult != JNI_OK || !lifecycleRegisterException.empty()) {
                const std::string detail =
                    "RegisterNatives result=" + std::to_string(lifecycleRegisterResult) +
                    (lifecycleRegisterException.empty()
                        ? std::string{}
                        : "; exception=" + lifecycleRegisterException);
                discordRpcDiagnostic("jni.lifecycle.register.failed", detail);
                geode::log::error("[DRPC-DIAG] JNI lifecycle native registration failed: {}", detail);
                break;
            }
            discordRpcDiagnostic("jni.lifecycle.register.success",
                "registered nativeOnActivityStopped, nativeOnActivityResumed and nativeOnActivityDestroyed");

            jmethodID initialize = env->GetStaticMethodID(bootstrapClass, "initialize", "(Landroid/app/Activity;)V");
            exception = describeAndClearJavaException(env);
            if (!initialize || !exception.empty()) {
                discordRpcDiagnostic("jni.bootstrap.method_missing", exception);
                break;
            }

            discordRpcDiagnostic("jni.sdk.java_initialize.begin");
            env->CallStaticVoidMethod(bootstrapClass, initialize, activity);
            exception = describeAndClearJavaException(env);
            if (!exception.empty()) {
                discordRpcDiagnostic("jni.sdk.java_initialize.failed", exception);
                geode::log::error("[DRPC-DIAG] Discord Java SDK initialization threw: {}", exception);
                break;
            }

            s_sdkClassLoader = env->NewGlobalRef(dexLoader);
            s_sdkBootstrapClass = static_cast<jclass>(env->NewGlobalRef(bootstrapClass));
            if (!s_sdkClassLoader || !s_sdkBootstrapClass) {
                exception = describeAndClearJavaException(env);
                discordRpcDiagnostic("jni.global_refs.failed", exception);
                break;
            }
            s_javaSdkInitialized = true;
            discordRpcDiagnostic("jni.sdk.java_initialize.success");
            success = true;
        } while (false);

        if (classNameString) env->DeleteLocalRef(classNameString);
        if (nativePathString) env->DeleteLocalRef(nativePathString);
        if (optimizedPathString) env->DeleteLocalRef(optimizedPathString);
        if (dexPathString) env->DeleteLocalRef(dexPathString);
        if (bootstrapClass) env->DeleteLocalRef(bootstrapClass);
        if (dexLoader) env->DeleteLocalRef(dexLoader);
        if (classLoader) env->DeleteLocalRef(classLoader);
        if (codeCachePathString) env->DeleteLocalRef(codeCachePathString);
        if (codeCacheFile) env->DeleteLocalRef(codeCacheFile);
        if (activity) env->DeleteLocalRef(activity);
        if (activityClass) env->DeleteLocalRef(activityClass);
        if (attached) vm->DetachCurrentThread();
        if (!success && env->ExceptionCheck()) env->ExceptionClear();
        return success;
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
        discordRpcDiagnostic("native.bridge.load.begin");

        if (!s_javaSdkInitialized && !initializeAndroidJavaSdk()) {
            discordRpcDiagnostic("native.bridge.blocked.java_sdk_failed");
            geode::log::error("[DRPC-DIAG] Native bridge loading stopped because Java SDK initialization failed.");
            return false;
        }

        const auto bridgePath = s_nativeLibraryDir / "libdiscord_rpc_bridge.so";
        const auto sdkPath = s_nativeLibraryDir / "libdiscord_partner_sdk.so";
        if (!std::filesystem::is_regular_file(bridgePath) || !std::filesystem::is_regular_file(sdkPath)) {
            discordRpcDiagnostic("native.runtime_files.missing");
            geode::log::error("[DRPC-DIAG] Native SDK or bridge is missing from the private code-cache directory.");
            return false;
        }

        // DiscordSocialSdkInit has already loaded this exact file through the
        // DexClassLoader native search path. Re-open it globally so the native
        // bridge can resolve the SDK C ABI without a DT_NEEDED link-time path.
        if (!s_sdkHandle) {
            discordRpcDiagnostic("native.sdk.dlopen_global.begin", sdkPath.string());
            dlerror();
            s_sdkHandle = dlopen(sdkPath.c_str(), RTLD_NOW | RTLD_GLOBAL);
            if (!s_sdkHandle) {
                const char* error = dlerror();
                discordRpcDiagnostic("native.sdk.dlopen_global.failed", error ? error : "unknown dlopen error");
                geode::log::error("[DRPC-DIAG] Could not expose Social SDK symbols globally: {}",
                    error ? error : "unknown error");
                return false;
            }
            discordRpcDiagnostic("native.sdk.dlopen_global.success");
        }

        discordRpcDiagnostic("native.bridge.dlopen.begin", bridgePath.string());
        dlerror();
        s_bridgeHandle = dlopen(bridgePath.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!s_bridgeHandle) {
            const char* error = dlerror();
            discordRpcDiagnostic("native.bridge.dlopen.failed", error ? error : "unknown dlopen error");
            geode::log::error("[DRPC-DIAG] dlopen failed for {}: {}",
                bridgePath.string(), error ? error : "unknown error");
            return false;
        }
        discordRpcDiagnostic("native.bridge.dlopen.success");

        if (!loadBridgeSymbol(s_initialize, "drpc_bridge_initialize") ||
            !loadBridgeSymbol(s_runCallbacks, "drpc_bridge_run_callbacks") ||
            !loadBridgeSymbol(s_updatePresence, "drpc_bridge_update_presence") ||
            !loadBridgeSymbol(s_clearPresence, "drpc_bridge_clear_presence")) {
            discordRpcDiagnostic("native.bridge.symbols.failed");
            dlclose(s_bridgeHandle);
            s_bridgeHandle = nullptr;
            return false;
        }
        discordRpcDiagnostic("native.bridge.symbols.success");

        discordRpcDiagnostic("native.bridge.initialize.begin");
        const auto sdkLogDirectory =
            (std::filesystem::path(geode::Mod::get()->getConfigDir().string()) / "discord-rpc" / "runtime").string();
        std::error_code logDirectoryError;
        std::filesystem::create_directories(sdkLogDirectory, logDirectoryError);
        if (logDirectoryError) {
            discordRpcDiagnostic("native.sdk_log_directory.failed", logDirectoryError.message());
        }
        if (!s_initialize(APPLICATION_ID, sdkLogDirectory.c_str(), dispatchDiscordTask, logDiscordSdkMessage)) {
            discordRpcDiagnostic("native.bridge.initialize.failed");
            geode::log::error("[DRPC-DIAG] Discord Social SDK C++ client initialization failed.");
            dlclose(s_bridgeHandle);
            s_bridgeHandle = nullptr;
            s_initialize = nullptr;
            s_runCallbacks = nullptr;
            s_updatePresence = nullptr;
            s_clearPresence = nullptr;
            return false;
        }
        s_bridgeInitialized = true;
        discordRpcDiagnostic("native.bridge.initialize.success");
        geode::log::info("[DRPC-DIAG] Discord Social SDK Java loader and native bridge initialized.");
        return true;
    }

    bool s_callbackCheckpointWritten = false;
    bool s_firstPresenceUpdateAttempted = false;
    uint64_t s_callbackFrameCount = 0;
    std::chrono::steady_clock::time_point s_lastPumpHeartbeat{};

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
            ++s_callbackFrameCount;
            if (!s_callbackCheckpointWritten) {
                s_callbackCheckpointWritten = true;
                discordRpcDiagnostic("rpc.callbacks.first_frame");
            }

            const auto now = std::chrono::steady_clock::now();
            if (now - s_lastPumpHeartbeat >= std::chrono::seconds(10)) {
                s_lastPumpHeartbeat = now;
                discordRpcDiagnostic("rpc.callbacks.heartbeat",
                    "frames=" + std::to_string(s_callbackFrameCount) +
                    ", sdk_callbacks=" + std::string(s_runCallbacks ? "active" : "waiting_for_sdk"));
            }

            if (s_runCallbacks) s_runCallbacks();
        }
    };

    DiscordCallbackPump* s_callbackPump = nullptr;

    void startDiscordCallbackPump() {
        discordRpcDiagnostic("rpc.callback_pump.create.begin");
        if (!s_callbackPump) {
            s_callbackPump = DiscordCallbackPump::create();
            if (!s_callbackPump) {
                discordRpcDiagnostic("rpc.callback_pump.create.failed");
                geode::log::error("[DRPC-DIAG] Failed to create Discord callback pump.");
            } else {
                // The pump is process-lifetime infrastructure. Keep an explicit
                // reference so its scheduled update cannot disappear when the
                // autorelease pool drains, even before it is attached to a scene.
                s_callbackPump->retain();
                discordRpcDiagnostic("rpc.callback_pump.create.success",
                    "scheduled update retained for process lifetime");
            }
        }
    }

    void updateAndroidPresence(const RPCOptions& options) {
        if (!RPCManager::get().isAppActive()) return;
        if (!loadAndroidDiscordBridge()) {
            geode::log::warn("[DRPC-DIAG] Presence update skipped because the bridge is not initialized.");
            return;
        }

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

        if (!s_firstPresenceUpdateAttempted) {
            s_firstPresenceUpdateAttempted = true;
            discordRpcDiagnostic("rpc.presence.first_update.begin");
        }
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
            discordRpcDiagnostic("rpc.presence.update.rejected");
            geode::log::warn("[DRPC-DIAG] Discord Social SDK rejected the Rich Presence update.");
        } else if (s_firstPresenceUpdateAttempted) {
            discordRpcDiagnostic("rpc.presence.first_update.submitted");
            s_firstPresenceUpdateAttempted = false;
        }
    }
}
#endif

void RPCManager::initRPC() {
    if (hasInitializedRPC) return;
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    discordRpcDiagnostic("rpc.init.begin");
    // The SDK may enqueue synchronization work during initialization.
    // Ensure the per-frame callback pump exists before creating the client.
    startDiscordCallbackPump();
    if (!s_callbackPump) {
        discordRpcDiagnostic("rpc.callback_pump.unavailable");
        geode::log::error("[DRPC-DIAG] Callback pump unavailable; SDK initialization skipped.");
        return;
    }
    discordRpcDiagnostic("rpc.runtime_setup.requested");
    ensureDiscordSDKRuntime([](bool ready) {
        if (!ready) {
            discordRpcDiagnostic("rpc.runtime_setup.failed");
            geode::log::error("[DRPC-DIAG] Discord SDK runtime validation/download failed; the game will continue without RPC.");
            return;
        }
        discordRpcDiagnostic("rpc.runtime_setup.ready");
        if (!initializeAndroidJavaSdk()) {
            discordRpcDiagnostic("rpc.java_sdk.initialize.failed");
            geode::log::error("[DRPC-DIAG] Android Java SDK bootstrap failed.");
            return;
        }
        discordRpcDiagnostic("rpc.java_sdk.initialize.success");
        if (!loadAndroidDiscordBridge()) {
            discordRpcDiagnostic("rpc.native_bridge.initialize.failed");
            geode::log::error("[DRPC-DIAG] Discord native bridge initialization failed.");
            return;
        }
        discordRpcDiagnostic("rpc.native_bridge.initialize.success");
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

void RPCManager::setAppActive(bool active) {
    // A stopped Activity is only backgrounded. Keep Discord's last presence;
    // clearRPC() is reserved for final Activity destruction / mod unload.
    appActive.store(active);
}

void RPCManager::clearRPC() {
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    if (s_clearPresence) {
        geode::log::info("[DRPC-DIAG] Clearing Rich Presence.");
        s_clearPresence();
    }
#elif defined(DRPC_ANDROID_NO_PRESENCE)
    currentOptions = RPCOptions{};
#else
    discord::RPCManager::get().clearPresence();
#endif
}

void RPCManager::setRPC(RPCOptions options) {
#if defined(DRPC_ANDROID_SOCIAL_SDK)
    if (!isAppActive()) return;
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
