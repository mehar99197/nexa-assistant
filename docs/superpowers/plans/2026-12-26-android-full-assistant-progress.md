# Android Full System Assistant + Always-On "Hey Nexa" + Pro Nexa AI Control — Progress & Verification

## Status: Completed & Locally Verified

## Summary of Changes
1. **Android System Digital Assistant & Platform Java Layer (`android/manifest/`)**:
   - `android/manifest/AndroidManifest.xml`, `android/manifest/res/xml/nexa_voice_interaction.xml`, `android/manifest/res/xml/nexa_accessibility_service.xml`, `android/manifest/res/values/strings.xml`:
     - Wired `org.nexa.phone.NexaActivity` (subclassing `QtActivity`) for `MAIN`/`LAUNCHER`, `ACTION_ASSIST`, `ACTION_VOICE_COMMAND`, and wakeup/command extras (`nexa.assist_wake`, `nexa.voice_command`, `nexa.open_mode`, `nexa.from_background`) across cold starts and `singleTop` `onNewIntent`.
     - Added Android Default Digital Assistant stack: `NexaVoiceInteractionService`, `NexaVoiceInteractionSessionService`, `NexaVoiceInteractionSession`, `NexaRecognitionService`, and 1-tap Quick Settings `NexaAssistTileService` (API 34+ `PendingIntent` + legacy fallback).
     - Added `<queries>` for Android 11–16 package visibility (launchable apps, HTTPS links, dialer, SMS, TTS, `RecognitionService`) and compatible permissions (`FOREGROUND_SERVICE`, `FOREGROUND_SERVICE_MICROPHONE`, `POST_NOTIFICATIONS`, `WAKE_LOCK`, `RECEIVE_BOOT_COMPLETED`, `REQUEST_IGNORE_BATTERY_OPTIMIZATIONS`, `SET_ALARM`, `CALL_PHONE`).
   - **Always-On Background `"Hey Nexa"` Service**:
     - `NexaWakeService.java` (`foregroundServiceType="microphone"`, `START_STICKY`, persistent silent notification with **Listen Now** / **Pause** / **Stop** actions, bounded `PARTIAL_WAKE_LOCK`, continuous `SpeechRecognizer` loop preferring on-device recognizer on Android 12+ with fallback & exponential backoff, one-breath and two-step wake via `NexaWakeParser.java`, and zero mic contention via `setForegroundMicBusy` / `setTtsSpeaking`).
     - `NexaBootReceiver.java` (`BOOT_COMPLETED` / `MY_PACKAGE_REPLACED` auto-restart when enabled).
     - `NexaNativeBridge.java` (thread-safe JNI dispatch + deduplicated cold-start handoff).
   - **Full Entire-Android Device Control**:
     - `NexaAccessibilityService.java` (ref-indexed live UI snapshot `a1, a2, ...` with strict `isPassword()` redaction, tap/long-press/swipe/scroll, `ACTION_SET_TEXT` + IME enter, 8 global actions, and Android 11+ `takeScreenshot` → JPEG bytes).
     - `NexaDeviceController.java` (fuzzy app discovery & launch, URL/search, call/dial fallback, SMS/WhatsApp/email, volume, media keys, flashlight torch, alarms & timers, Settings shortcuts, clipboard, device info, native Android `TextToSpeech` fallback, and assistant status/permissions).
2. **Pro-Only Nexa AI On-Device Agentic Engine & Tools (`android/`)**:
   - `android/WakeWordParser.{h,cc}`: pure wake-word matcher & command extractor (`"Hey Nexa ..."`, `"OK Nexa"`, `"Nexa ..."`, fuzzy ASR variants, noise rejection).
   - `android/IPhoneDeviceController.h` & `android/PhoneDeviceBridge.{h,cc}`: testable device controller interface + JNI bridge on Android / safe desktop stub.
   - `android/PhoneDeviceTools.{h,cc}`: all 19 `android_*` tools (`android_screen_snapshot`, `android_tap`, `android_swipe`, `android_type`, `android_global_action`, `android_take_screenshot`, `android_open_app`, `android_list_apps`, `android_open_url`, `android_call`, `android_send_sms`, `android_volume`, `android_media`, `android_flashlight`, `android_set_alarm`, `android_set_timer`, `android_open_settings`, `android_clipboard`, `android_device_info`), C++ password redaction sanitizer, and `< 20 ms` bilingual EN/Roman-Urdu zero-AI fast path with compound-command guard.
   - `android/PhoneAssistantEngine.{h,cc}`: standalone Pro-only Nexa AI agentic loop (`Agent` + `Conversation` + `ToolRegistry` + `ToolExecutor` + `PolicyEngine` + `OpenAiProvider` → `AccountManager::nexaAiBaseUrl()`), fail-closed Pro/Team gating, single HTTP 401 refresh-retry without duplicate turns, strict HTTP 403 fail-closed, mid-session revocation cancellation, and Cloud TTS with seamless Android native TTS fallback on 404/unavailable.
3. **Android Live, Recorder & Touch-First UI Integration (`android/`)**:
   - `android/Recorder.{h,cc}` & `android/PhoneLiveController.{h,cc}`: `micBusyChanged` & `setForegroundMicBusy` pause/resume hooks eliminating mic contention with `NexaWakeService`.
   - `android/NexaAiLiveSession.{h,cc}`: attached `IPhoneDeviceController *` enabling Android fast-path + multi-step `android_*` tool calling inside Direct Phone Live, safe tool-continuation 401 retry, safe history trimming (never orphan `Role::Tool`), and Android native TTS fallback.
   - `android/PhoneSettings.{h,cc}`, `android/LaunchIntent.{h,cc}`, `android/PairPage.{h,cc}` (`"Use as Phone Assistant (Pro)"`), `android/ChatPage.cc`, `android/PhoneWindow.{h,cc}` (in-window `Android System Assistant & "Hey Nexa"` setup section fitting `<= 360px` width, background vs foreground wake command handling), `android/main.cc`, `android/CMakeLists.txt`.
4. **Tests (`tests/AndroidPhoneAssistantTest.cc`, `tests/CMakeLists.txt`)**:
   - Added 5 comprehensive Catch2 test cases covering wake-word parsing, all 19 tools + password redaction + EN/Roman-Urdu fast path + compound guard, fail-closed Pro gating (null/signed-out/Free JWT/403/401 refresh-retry/mid-session revoke), 4-step agentic Android control loop + 404 Cloud TTS → native TTS fallback, mic-contention pause/resume, Direct Phone Live Android tools, and 360px phone layout fit.

## Verification Results
- **Release (`build`)**: Zero warnings; full `nexa_tests` suite and `nexa_guard_obf_test` passed (0 failures).
- **Debug `-Werror` (`build-debug`)**: Zero warnings; **38/38** test cases (`1,144` assertions) across `[android],[assistant],[account],*phone app*,*PhoneWindow*,*LivePage*` passed.
- **ASan + UBSan (`build-asan`)**: Zero warnings, zero ASan/UBSan errors across **38/38** test cases (`1,144` assertions); LeakSanitizer (`detect_leaks=1`) confirmed **0 leaks in `nexa::`** across `[android][assistant],[android][account]` (`506` assertions).
- **JVM Java Unit Check (`NexaWakeParser.java`)**: Compiled with `-Xlint:all -Werror` on JDK 21 and passed 8/8 wake-word parsing assertions.
- **Android NDK + Gradle + Signed APK (`build-android/nexa-phone.apk`)**: Zero C++ warnings and zero Java `-Xlint:all` warnings; verified via `aapt2`/`unzip`/`dexdump`: `org.nexa.phone`, `versionName='2.0.0'`, `versionCode='200'`, `libcrypto_3.so`, `libssl_3.so`, `libnexa-phone_arm64-v8a.so`, all 12 `org.nexa.phone.*` classes in `classes.dex`, and `NexaVoiceInteractionSessionService` `android:exported="true"` in merged `AndroidManifest.xml`.
- **Linux Freeze Manifest (`packaging/linux-freeze.manifest`)**: Re-baselined and verified (`python3 -I scripts/linux_freeze.py self-test` + `check` both exit `0`).

## Review Hardening Fixes Applied
- Fixed `NexaVoiceInteractionSessionService` manifest declaration (`android:exported="true"` gated by `BIND_VOICE_INTERACTION`) and added `settingsActivity` + `mailto:` `<queries>`.
- Fixed `NexaWakeService` self-binding infinite `ERROR_NO_MATCH` loop when Nexa is selected as Android Default Digital Assistant by explicitly resolving an external non-Nexa `RecognitionService` component.
- Fixed first-time `"Hey Nexa"` activation in `NexaActivity` (`onRequestPermissionsResult` + `onResume` wake restoration) and cold-start BAL handoff via `VoiceInteractionService.triggerAssistWithCommand` + 30s TTL queue.
- Fixed foreground mic contention synchronization (synchronous bounded `SpeechRecognizer` teardown before `QAudioSource` open + single-owner C++ coordination so `Recorder` errors never clear `PhoneLiveController`'s active hold).
- Fixed `NexaDeviceController` `TextToSpeech` constructor callback race, multi-utterance `ACTIVE_TTS_UTTERANCES` tracking, and wired C++ Cloud TTS / `SpeechPlayer` playback to `setTtsSpeaking` to prevent `"Hey Nexa"` self-triggering.
- Fixed `PhoneAssistantEngine` conversation rollback on failed turns (HTTP 403 / errors), immediate settle when `AccountManager::refresh()` cannot validate, fast-path domain URL & non-app guards with seamless AI fallback when `openApp` misses, shared `formatAndroidDeviceInfoReply` in `NexaAiLiveSession`, and `NexaAiLiveSession` tool-screenshot vision-rejection retry + history trimming.
- Hardened `NexaAccessibilityService` (removed double JSON serialization, explicit unknown-ref error in `doTypeText`, clickable-ancestor lookup on IME submit fallback, null `HardwareBuffer` guard), `NexaDeviceController.openUrl` scheme validation, `isDefaultAssistant` (`RoleManager.ROLE_ASSISTANT` + `NexaVoiceInteractionService.isActiveService()`), and `#include <iterator>` + `jarr` null-check + `cppcheck` portability hygiene in `PhoneDeviceBridge.cc`.
