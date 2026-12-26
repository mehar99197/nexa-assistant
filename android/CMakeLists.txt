cmake_minimum_required(VERSION 3.22)

# Nexa Phone: Nexa's own app for the phone — the web remote's client, native. It is built two ways:
# - inside Nexa's own build, for the desktop, so the screens can be tried and tested against a Nexa
#   on the same machine (`./build/android/nexa-phone`);
# - on its own with the Qt for Android kit, for the APK (README → "The phone app"):
#     cmake -S android -B build-android -DCMAKE_TOOLCHAIN_FILE=…/android_arm64_v8a/lib/cmake/Qt6/qt.toolchain.cmake …
project(NexaPhone VERSION 2.0.0 LANGUAGES CXX)

set(NEXA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(NEXA_PHONE_STANDALONE OFF)
if(NOT TARGET nexa_remote)
    set(NEXA_PHONE_STANDALONE ON)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    option(NEXA_DEV_BUILD "Allow development/test license endpoint overrides" OFF)
    option(NEXA_OBFUSCATE_LICENSE "Enable control-flow & value obfuscation on shipping license checks" ON)
    set(NEXA_LICENSE_PUBLIC_KEY "" CACHE STRING "Hex-encoded Ed25519 public key for licenses")
    if(NOT NEXA_LICENSE_PUBLIC_KEY AND EXISTS "${NEXA_ROOT}/packaging/license-public-key.txt")
        file(READ "${NEXA_ROOT}/packaging/license-public-key.txt" _nexa_pubkey_raw)
        string(STRIP "${_nexa_pubkey_raw}" _nexa_pubkey_raw)
        if(_nexa_pubkey_raw)
            set(NEXA_LICENSE_PUBLIC_KEY "${_nexa_pubkey_raw}")
        endif()
    endif()
    if(NEXA_LICENSE_PUBLIC_KEY)
        string(LENGTH "${NEXA_LICENSE_PUBLIC_KEY}" NEXA_LICENSE_KEY_LENGTH)
        if(NOT NEXA_LICENSE_KEY_LENGTH EQUAL 64
           OR NOT NEXA_LICENSE_PUBLIC_KEY MATCHES "^[0-9a-fA-F]+$")
            message(FATAL_ERROR
                "NEXA_LICENSE_PUBLIC_KEY must be exactly 64 hex characters (32-byte Ed25519 public key); "
                "got ${NEXA_LICENSE_KEY_LENGTH} characters")
        endif()
        string(SHA256 NEXA_LICENSE_KEY_DIGEST "${NEXA_LICENSE_PUBLIC_KEY}")
    elseif(NEXA_DEV_BUILD)
        set(NEXA_LICENSE_KEY_DIGEST "")
    else()
        message(FATAL_ERROR
            "NEXA_LICENSE_PUBLIC_KEY is required for a non-dev Android build.\n"
            "  Ensure packaging/license-public-key.txt exists or pass -DNEXA_LICENSE_PUBLIC_KEY=<64-hex>.")
    endif()
    if(NOT DEFINED NEXA_CHECK_ROTATION_SEED OR "${NEXA_CHECK_ROTATION_SEED}" STREQUAL "")
        string(SHA256 _nexa_rot_hash "nexa-license-guard-${PROJECT_VERSION}")
        string(SUBSTRING "${_nexa_rot_hash}" 0 8 _nexa_rot_hex)
        set(NEXA_CHECK_ROTATION_SEED "0x${_nexa_rot_hex}u")
    endif()
    find_package(Qt6 6.6 REQUIRED COMPONENTS Core Gui Widgets Network WebSockets Multimedia)
    qt_standard_project_setup()
endif()

# The screens and what they need, as a library so the tests can drive them.
add_library(nexa_phone_ui STATIC
    ChatPage.h ChatPage.cc
    IPhoneDeviceController.h
    LaunchIntent.h LaunchIntent.cc
    LivePage.h LivePage.cc
    MessageDelegate.h MessageDelegate.cc
    NexaAiLiveSession.h NexaAiLiveSession.cc
    PairPage.h PairPage.cc
    PhoneAssistantEngine.h PhoneAssistantEngine.cc
    PhoneDeviceBridge.h PhoneDeviceBridge.cc
    PhoneDeviceTools.h PhoneDeviceTools.cc
    PhoneLiveController.h PhoneLiveController.cc
    PhoneSettings.h PhoneSettings.cc
    PhoneWindow.h PhoneWindow.cc
    Recorder.h Recorder.cc
    SpeechPlayer.h SpeechPlayer.cc
    WakeWordParser.h WakeWordParser.cc
)
target_include_directories(nexa_phone_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${NEXA_ROOT}")
target_link_libraries(nexa_phone_ui PUBLIC
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::WebSockets Qt6::Multimedia
)
if(NEXA_PHONE_STANDALONE)
    # Shared with the PC side, so the two ends cannot drift: the wire format and the client, Nexa's
    # verified account/licence stack for Pro Nexa AI Live, its OpenAI-compatible SSE + voice relay
    # clients, WAV decoder, audio converter, shared Gemini Live WebSocket + 24 kHz streaming player
    # + bilingual voice controls, and the look (ui/).
    target_sources(nexa_phone_ui PRIVATE
        "${NEXA_ROOT}/core/Logging.h" "${NEXA_ROOT}/core/Logging.cc"
        "${NEXA_ROOT}/core/account/AccountManager.h" "${NEXA_ROOT}/core/account/AccountManager.cc"
        "${NEXA_ROOT}/core/account/CredentialStore.h" "${NEXA_ROOT}/core/account/CredentialStore.cc"
        "${NEXA_ROOT}/core/account/Entitlements.h" "${NEXA_ROOT}/core/account/Entitlements.cc"
        "${NEXA_ROOT}/core/account/Guard.h" "${NEXA_ROOT}/core/account/Guard.cc"
        "${NEXA_ROOT}/core/account/KeyIntegrity.h" "${NEXA_ROOT}/core/account/KeyIntegrity.cc"
        "${NEXA_ROOT}/core/account/LicenseToken.h" "${NEXA_ROOT}/core/account/LicenseToken.cc"
        "${NEXA_ROOT}/core/account/Obfuscation.h"
        "${NEXA_ROOT}/core/agent/Agent.h" "${NEXA_ROOT}/core/agent/Agent.cc"
        "${NEXA_ROOT}/core/agent/CompletionGuard.h" "${NEXA_ROOT}/core/agent/CompletionGuard.cc"
        "${NEXA_ROOT}/core/agent/Conversation.h" "${NEXA_ROOT}/core/agent/Conversation.cc"
        "${NEXA_ROOT}/core/agent/Persona.h" "${NEXA_ROOT}/core/agent/Persona.cc"
        "${NEXA_ROOT}/core/ai/ChatRequest.h" "${NEXA_ROOT}/core/ai/ChatRequest.cc"
        "${NEXA_ROOT}/core/ai/ChatStream.h" "${NEXA_ROOT}/core/ai/ChatStream.cc"
        "${NEXA_ROOT}/core/ai/GeminiLiveProtocol.h" "${NEXA_ROOT}/core/ai/GeminiLiveProtocol.cc"
        "${NEXA_ROOT}/core/ai/GeminiLiveSession.h" "${NEXA_ROOT}/core/ai/GeminiLiveSession.cc"
        "${NEXA_ROOT}/core/ai/IAiProvider.h"
        "${NEXA_ROOT}/core/ai/ILiveSession.h"
        "${NEXA_ROOT}/core/ai/OpenAiProvider.h" "${NEXA_ROOT}/core/ai/OpenAiProvider.cc"
        "${NEXA_ROOT}/core/ai/SseChatStream.h" "${NEXA_ROOT}/core/ai/SseChatStream.cc"
        "${NEXA_ROOT}/core/ai/ToolCallAccumulator.h" "${NEXA_ROOT}/core/ai/ToolCallAccumulator.cc"
        "${NEXA_ROOT}/core/audit/AuditLog.h" "${NEXA_ROOT}/core/audit/AuditLog.cc"
        "${NEXA_ROOT}/core/config/Config.h" "${NEXA_ROOT}/core/config/Config.cc"
        "${NEXA_ROOT}/core/config/Portable.h" "${NEXA_ROOT}/core/config/Portable.cc"
        "${NEXA_ROOT}/core/live/LiveSafety.h" "${NEXA_ROOT}/core/live/LiveSafety.cc"
        "${NEXA_ROOT}/core/live/LiveSessionState.h" "${NEXA_ROOT}/core/live/LiveSessionState.cc"
        "${NEXA_ROOT}/core/live/LiveVoiceControl.h" "${NEXA_ROOT}/core/live/LiveVoiceControl.cc"
        "${NEXA_ROOT}/core/live/SteeringQueue.h" "${NEXA_ROOT}/core/live/SteeringQueue.cc"
        "${NEXA_ROOT}/core/net/HttpClient.h" "${NEXA_ROOT}/core/net/HttpClient.cc"
        "${NEXA_ROOT}/core/net/MultipartForm.h" "${NEXA_ROOT}/core/net/MultipartForm.cc"
        "${NEXA_ROOT}/core/net/SseParser.h" "${NEXA_ROOT}/core/net/SseParser.cc"
        "${NEXA_ROOT}/core/policy/PolicyEngine.h" "${NEXA_ROOT}/core/policy/PolicyEngine.cc"
        "${NEXA_ROOT}/core/tools/FunctionTool.h" "${NEXA_ROOT}/core/tools/FunctionTool.cc"
        "${NEXA_ROOT}/core/tools/ITool.h"
        "${NEXA_ROOT}/core/tools/TextToolParser.h" "${NEXA_ROOT}/core/tools/TextToolParser.cc"
        "${NEXA_ROOT}/core/tools/ToolArguments.h" "${NEXA_ROOT}/core/tools/ToolArguments.cc"
        "${NEXA_ROOT}/core/tools/ToolExecutor.h" "${NEXA_ROOT}/core/tools/ToolExecutor.cc"
        "${NEXA_ROOT}/core/tools/ToolRegistry.h" "${NEXA_ROOT}/core/tools/ToolRegistry.cc"
        "${NEXA_ROOT}/core/tools/ToolSpec.h" "${NEXA_ROOT}/core/tools/ToolSpec.cc"
        "${NEXA_ROOT}/remote/RemoteClient.h" "${NEXA_ROOT}/remote/RemoteClient.cc"
        "${NEXA_ROOT}/remote/RemoteProtocol.h" "${NEXA_ROOT}/remote/RemoteProtocol.cc"
        "${NEXA_ROOT}/remote/RemoteRoutes.h" "${NEXA_ROOT}/remote/RemoteRoutes.cc"
        "${NEXA_ROOT}/voice/Wav.h" "${NEXA_ROOT}/voice/Wav.cc"
        "${NEXA_ROOT}/voice/capture/AudioConverter.h" "${NEXA_ROOT}/voice/capture/AudioConverter.cc"
        "${NEXA_ROOT}/voice/stt/CloudRecognizer.h" "${NEXA_ROOT}/voice/stt/CloudRecognizer.cc"
        "${NEXA_ROOT}/voice/stt/ISpeechRecognizer.h"
        "${NEXA_ROOT}/voice/tts/AudioFileDecoder.h" "${NEXA_ROOT}/voice/tts/AudioFileDecoder.cc"
        "${NEXA_ROOT}/voice/tts/CloudSynthesizer.h" "${NEXA_ROOT}/voice/tts/CloudSynthesizer.cc"
        "${NEXA_ROOT}/voice/tts/ISpeechSynthesizer.h"
        "${NEXA_ROOT}/voice/tts/LiveAudioPlayer.h" "${NEXA_ROOT}/voice/tts/LiveAudioPlayer.cc"
        "${NEXA_ROOT}/voice/tts/SentenceChunker.h" "${NEXA_ROOT}/voice/tts/SentenceChunker.cc"
        "${NEXA_ROOT}/ui/ElidedLabel.h" "${NEXA_ROOT}/ui/ElidedLabel.cc"
        "${NEXA_ROOT}/ui/NexaCorePainter.h" "${NEXA_ROOT}/ui/NexaCorePainter.cc"
        "${NEXA_ROOT}/ui/NexaCoreSpec.h" "${NEXA_ROOT}/ui/NexaCoreSpec.cc"
        "${NEXA_ROOT}/ui/NexaCoreWidget.h" "${NEXA_ROOT}/ui/NexaCoreWidget.cc"
        "${NEXA_ROOT}/ui/NexaDesigns.h" "${NEXA_ROOT}/ui/NexaDesigns.cc"
        "${NEXA_ROOT}/ui/NexaIcons.h" "${NEXA_ROOT}/ui/NexaIcons.cc"
        "${NEXA_ROOT}/ui/NexaTheme.h" "${NEXA_ROOT}/ui/NexaTheme.cc"
        "${NEXA_ROOT}/ui/NexaThemes.h" "${NEXA_ROOT}/ui/NexaThemes.cc"
    )
    set_source_files_properties("${NEXA_ROOT}/ui/theme.qss" PROPERTIES QT_RESOURCE_ALIAS theme.qss)
    set_source_files_properties("${NEXA_ROOT}/ui/chevron-down.svg" PROPERTIES QT_RESOURCE_ALIAS chevron-down.svg)
    set_source_files_properties("${NEXA_ROOT}/ui/check.svg" PROPERTIES QT_RESOURCE_ALIAS check.svg)
    qt_add_resources(nexa_phone_ui "nexa_theme"
        PREFIX "/nexa/ui"
        FILES "${NEXA_ROOT}/ui/theme.qss" "${NEXA_ROOT}/ui/chevron-down.svg" "${NEXA_ROOT}/ui/check.svg"
    )
    target_compile_definitions(nexa_phone_ui PRIVATE
        NEXA_VERSION="${PROJECT_VERSION}"
        $<$<AND:$<BOOL:${NEXA_OBFUSCATE_LICENSE}>,$<NOT:$<BOOL:${NEXA_DEV_BUILD}>>,$<OR:$<CONFIG:Release>,$<CONFIG:MinSizeRel>>>:NEXA_OBFUSCATE_LICENSE=1>
        NEXA_CHECK_ROTATION_SEED=${NEXA_CHECK_ROTATION_SEED}
    )
    if(NEXA_LICENSE_PUBLIC_KEY AND NOT NEXA_DEV_BUILD)
        target_compile_definitions(nexa_phone_ui PRIVATE
            NEXA_LICENSE_PUBLIC_KEY="${NEXA_LICENSE_PUBLIC_KEY}"
            NEXA_LICENSE_KEY_DIGEST="${NEXA_LICENSE_KEY_DIGEST}"
        )
    endif()
    if(NEXA_DEV_BUILD)
        target_compile_definitions(nexa_phone_ui PRIVATE NEXA_DEV_BUILD=1)
    endif()
    target_compile_options(nexa_phone_ui PRIVATE -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
else()
    # Keep nexa_phone_ui decoupled from nexa_account vs nexa_account_dev so nexa-phone links the
    # production account library while nexa_tests links nexa_account_dev without ODR conflicts.
    target_link_libraries(nexa_phone_ui PUBLIC nexa_core nexa_remote nexa_voice nexa_ui PRIVATE nexa_options)
endif()

qt_add_executable(nexa-phone main.cc)
target_link_libraries(nexa-phone PRIVATE nexa_phone_ui)
if(NEXA_PHONE_STANDALONE)
    target_compile_definitions(nexa-phone PRIVATE NEXA_VERSION="${PROJECT_VERSION}")
else()
    target_link_libraries(nexa-phone PRIVATE nexa_account nexa_options)
endif()

if(ANDROID)
    # Qt 6.10+ Android templates pull androidx.core 1.17 which requires API 36; Qt 6.8 builds cleanly on API 35.
    if(Qt6_VERSION VERSION_GREATER_EQUAL "6.10.0")
        set(_nexa_android_target_sdk 36)
    else()
        set(_nexa_android_target_sdk 35)
    endif()
    set_target_properties(nexa-phone PROPERTIES
        QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/manifest"
        QT_ANDROID_PACKAGE_NAME "org.nexa.phone"
        QT_ANDROID_APP_NAME "Nexa"
        QT_ANDROID_APP_ICON "@drawable/icon"
        QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
        QT_ANDROID_VERSION_CODE 200
        QT_ANDROID_MIN_SDK_VERSION 28
        QT_ANDROID_TARGET_SDK_VERSION ${_nexa_android_target_sdk}
    )
    # Only what it does: reach Nexa, hear the user, camera vision, always-on background wake, alarms, notifications.
    if(COMMAND qt_add_android_permission)
        qt_add_android_permission(nexa-phone NAME android.permission.INTERNET)
        qt_add_android_permission(nexa-phone NAME android.permission.RECORD_AUDIO)
        qt_add_android_permission(nexa-phone NAME android.permission.CAMERA)
        qt_add_android_permission(nexa-phone NAME android.permission.FOREGROUND_SERVICE)
        qt_add_android_permission(nexa-phone NAME android.permission.FOREGROUND_SERVICE_MICROPHONE)
        qt_add_android_permission(nexa-phone NAME android.permission.POST_NOTIFICATIONS)
        qt_add_android_permission(nexa-phone NAME android.permission.WAKE_LOCK)
        qt_add_android_permission(nexa-phone NAME android.permission.RECEIVE_BOOT_COMPLETED)
        qt_add_android_permission(nexa-phone NAME android.permission.REQUEST_IGNORE_BATTERY_OPTIMIZATIONS)
        qt_add_android_permission(nexa-phone NAME com.android.alarm.permission.SET_ALARM)
        qt_add_android_permission(nexa-phone NAME android.permission.CALL_PHONE)
    endif()

    # TLS. Qt for Android ships its OpenSSL plugin but not OpenSSL: the APK has to carry libcrypto_3.so
    # and libssl_3.so for the ABI, which the plugin loads by exactly those names. Without them the app
    # has no TLS at all — every https:// and wss:// address ends in "TLS initialization failed", and
    # only http://localhost through adb works — so a build without them is refused here rather than
    # found out on the phone. scripts/download-android-openssl.sh fetches them (KDAB's prebuilt ones).
    set(NEXA_ANDROID_OPENSSL_DIR "$ENV{HOME}/Android/android_openssl" CACHE PATH
        "OpenSSL built for Android, in KDAB's layout: ssl_3/<abi>/libcrypto_3.so and libssl_3.so")
    set(nexa_openssl_abi "${CMAKE_ANDROID_ARCH_ABI}")
    if(NOT nexa_openssl_abi)
        set(nexa_openssl_abi "${ANDROID_ABI}")
    endif()
    set(nexa_openssl_libs
        "${NEXA_ANDROID_OPENSSL_DIR}/ssl_3/${nexa_openssl_abi}/libcrypto_3.so"
        "${NEXA_ANDROID_OPENSSL_DIR}/ssl_3/${nexa_openssl_abi}/libssl_3.so"
    )
    foreach(lib IN LISTS nexa_openssl_libs)
        if(NOT EXISTS "${lib}")
            message(FATAL_ERROR "OpenSSL for Android is missing: ${lib}\n"
                "Run scripts/download-android-openssl.sh, or point NEXA_ANDROID_OPENSSL_DIR at a copy; "
                "without it the phone app cannot use HTTPS.")
        endif()
    endforeach()
    set_property(TARGET nexa-phone APPEND PROPERTY QT_ANDROID_EXTRA_LIBS ${nexa_openssl_libs})
    # Link libcrypto_3.so directly so Android's dynamic linker binds OpenSSL 3 Ed25519 symbols
    # (OPENSSL_3.0.0) deterministically at load time with build-time symbol verification.
    target_link_libraries(nexa_phone_ui PRIVATE "${NEXA_ANDROID_OPENSSL_DIR}/ssl_3/${nexa_openssl_abi}/libcrypto_3.so")
endif()
