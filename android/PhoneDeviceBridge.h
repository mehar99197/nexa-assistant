#pragma once

#include "IPhoneDeviceController.h"

#include <QObject>
#include <QString>

namespace nexa {

// Concrete Bridge between C++ (PhoneAssistantEngine, PhoneWindow, PhoneLiveController) and
// Android's Java platform layer (NexaNativeBridge, NexaDeviceController, NexaAccessibilityService,
// NexaWakeService). On desktop builds it safely reports non-Android status so the desktop phone
// preview and test suite run without JNI.
class PhoneDeviceBridge : public QObject, public IPhoneDeviceController {
    Q_OBJECT
public:
    explicit PhoneDeviceBridge(QObject *parent = nullptr);
    ~PhoneDeviceBridge() override;

    // Registers JNI native callbacks and flushes any intents/commands queued before C++ booted.
    void installNativeBridge();

    [[nodiscard]] bool isDeviceControlAvailable() const override;

    Result<QString> screenSnapshot() override;
    Result<QString> tap(int x, int y, const QString &ref, const QString &text, bool longPress) override;
    Result<QString> swipe(const QString &direction, int x1, int y1, int x2, int y2, int durationMs) override;
    Result<QString> typeText(const QString &text, const QString &ref, bool pressEnter) override;
    Result<QString> globalAction(const QString &action) override;
    Result<QByteArray> takeScreenshot() override;

    Result<QString> openApp(const QString &query) override;
    Result<QString> listApps() override;
    Result<QString> openUrl(const QString &urlOrQuery) override;
    Result<QString> call(const QString &target) override;
    Result<QString> sendSms(const QString &recipient, const QString &message, const QString &via) override;
    Result<QString> controlVolume(const QString &stream, const QString &action, int levelPercent) override;
    Result<QString> controlMedia(const QString &action) override;
    Result<QString> setFlashlight(const QString &mode) override;
    Result<QString> setAlarm(int hour, int minute, const QString &label) override;
    Result<QString> setTimer(int seconds, const QString &label) override;
    Result<QString> openSettings(const QString &section) override;
    Result<QString> clipboard(const QString &action, const QString &text) override;
    Result<QString> deviceInfo() override;

    bool speak(const QString &text) override;
    void stopSpeaking() override;

    [[nodiscard]] PhoneAssistantStatus assistantStatus() const override;
    bool setWakeServiceEnabled(bool enabled, bool autoStartOnBoot) override;
    void setForegroundMicBusy(bool busy) override;
    void setTtsSpeaking(bool speaking) override;
    void requestAssistantPermissions() override;

    // Invoked by JNI callbacks (or directly in desktop tests) to deliver Java events to Qt thread.
    void postVoiceCommand(const QString &command, bool fromBackground);
    void postAssistWake(const QString &mode, bool autoListen);
    void postStatusChanged();

signals:
    void voiceCommandReceived(const QString &command, bool fromBackground);
    void assistWakeReceived(const QString &mode, bool autoListen);
    void assistantStatusChanged();

private:
    bool nativeInstalled_{false};
};

} // namespace nexa
