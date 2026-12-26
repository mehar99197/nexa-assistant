#pragma once

#include "core/Result.h"

#include <QByteArray>
#include <QString>

namespace nexa {

struct PhoneAssistantStatus {
    bool androidPlatform{false};
    bool accessibilityEnabled{false};
    bool defaultAssistant{false};
    bool wakeServiceRunning{false};
    bool wakeServicePaused{false};
    bool batteryOptimizationIgnored{false};
    QString wakeStatus;
};

// Pure interface for controlling the local Android device, querying system assistant onboarding
// state, coordinating foreground microphone ownership with NexaWakeService, and speaking via
// Android's native TextToSpeech fallback. Implemented by PhoneDeviceBridge (JNI on Android, safe
// stub on desktop) and faked in Catch2 unit/integration tests.
class IPhoneDeviceController {
public:
    virtual ~IPhoneDeviceController() = default;

    // True when real or test-injected device control actions should be offered to the model.
    [[nodiscard]] virtual bool isDeviceControlAvailable() const = 0;

    // Accessibility / UI control.
    virtual Result<QString> screenSnapshot() = 0;
    virtual Result<QString> tap(int x, int y, const QString &ref, const QString &text, bool longPress) = 0;
    virtual Result<QString> swipe(const QString &direction, int x1, int y1, int x2, int y2, int durationMs) = 0;
    virtual Result<QString> typeText(const QString &text, const QString &ref, bool pressEnter) = 0;
    virtual Result<QString> globalAction(const QString &action) = 0;
    virtual Result<QByteArray> takeScreenshot() = 0;

    // OS / App / Hardware control.
    virtual Result<QString> openApp(const QString &query) = 0;
    virtual Result<QString> listApps() = 0;
    virtual Result<QString> openUrl(const QString &urlOrQuery) = 0;
    virtual Result<QString> call(const QString &target) = 0;
    virtual Result<QString> sendSms(const QString &recipient, const QString &message, const QString &via) = 0;
    virtual Result<QString> controlVolume(const QString &stream, const QString &action, int levelPercent) = 0;
    virtual Result<QString> controlMedia(const QString &action) = 0;
    virtual Result<QString> setFlashlight(const QString &mode) = 0;
    virtual Result<QString> setAlarm(int hour, int minute, const QString &label) = 0;
    virtual Result<QString> setTimer(int seconds, const QString &label) = 0;
    virtual Result<QString> openSettings(const QString &section) = 0;
    virtual Result<QString> clipboard(const QString &action, const QString &text) = 0;
    virtual Result<QString> deviceInfo() = 0;

    // Android native TextToSpeech fallback.
    virtual bool speak(const QString &text) = 0;
    virtual void stopSpeaking() = 0;

    // System Assistant & Background "Hey Nexa" Wake Service management.
    [[nodiscard]] virtual PhoneAssistantStatus assistantStatus() const = 0;
    virtual bool setWakeServiceEnabled(bool enabled, bool autoStartOnBoot) = 0;
    virtual void setForegroundMicBusy(bool busy) = 0;
    virtual void setTtsSpeaking(bool speaking) { Q_UNUSED(speaking); }
    virtual void requestAssistantPermissions() = 0;
};

} // namespace nexa
