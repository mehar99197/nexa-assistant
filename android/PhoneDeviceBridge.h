#pragma once

#include <QList>
#include <QString>

namespace nexa {

struct PhoneBridgeEvent {
    QString type;       // assist | pair | stt_ready | stt_partial | stt_final | stt_error | stt_rms | tts_done
    QString text;       // query or transcript/error text
    QString address;    // pair event
    QString code;       // pair event
    QString name;       // pair event
    double level{0.0};  // stt_rms 0..1
};

struct PhoneActionResult {
    bool ok{false};
    QString message;
};

// Port / Strategy for native on-device Android system & Accessibility control + voice STT/TTS.
// On Android, AndroidPhoneDeviceBridge talks to NexaAndroidBridge / NexaAccessibilityService via JNI.
// On desktop, AndroidPhoneDeviceBridge reports unavailable while tests can inject a FakePhoneDeviceBridge.
class IPhoneDeviceBridge {
public:
    virtual ~IPhoneDeviceBridge() = default;

    virtual bool isAvailable() const = 0;
    virtual bool isAccessibilityEnabled() const = 0;
    virtual bool isSpeechRecognitionAvailable() const = 0;
    virtual bool hasApp(const QString &query) const {
        Q_UNUSED(query);
        return true;
    }
    virtual void syncAssistantConfig(const QString &baseUrl, const QString &apiKey, const QString &model,
                                     bool speakReplies) {
        Q_UNUSED(baseUrl);
        Q_UNUSED(apiKey);
        Q_UNUSED(model);
        Q_UNUSED(speakReplies);
    }

    virtual PhoneActionResult openApp(const QString &query) = 0;
    virtual PhoneActionResult listApps(const QString &filter = {}) = 0;
    virtual PhoneActionResult placeCall(const QString &number, bool direct = true) = 0;
    virtual PhoneActionResult sendMessage(const QString &app, const QString &to, const QString &body) = 0;
    virtual PhoneActionResult setFlashlight(bool on) = 0;
    virtual PhoneActionResult setVolume(const QString &stream, int percent, int deltaDir, int muteMode) = 0;
    virtual PhoneActionResult mediaControl(const QString &action) = 0;
    virtual PhoneActionResult openSettings(const QString &section) = 0;
    virtual PhoneActionResult openUrl(const QString &urlOrQuery) = 0;
    virtual PhoneActionResult setAlarmOrTimer(const QString &kind, int hour, int minute, int seconds,
                                              const QString &message = {}) = 0;
    virtual PhoneActionResult deviceStatus() = 0;
    virtual PhoneActionResult captureCameraPhoto(const QString &facing = {}) {
        Q_UNUSED(facing);
        return {false, QStringLiteral("Phone camera capture is only available on Android.")};
    }
    virtual void syncPcRelayState(bool pcOnline, bool proEntitled, const QString &proPlan) {
        Q_UNUSED(pcOnline);
        Q_UNUSED(proEntitled);
        Q_UNUSED(proPlan);
    }
    virtual void pushOverlayPcReply(const QString &status, const QString &text, bool done) {
        Q_UNUSED(status);
        Q_UNUSED(text);
        Q_UNUSED(done);
    }

    virtual PhoneActionResult uiSnapshot() = 0;
    virtual PhoneActionResult uiTap(const QString &target, int x = -1, int y = -1) = 0;
    virtual PhoneActionResult uiType(const QString &target, const QString &text, bool submit = false) = 0;
    virtual PhoneActionResult uiScroll(const QString &direction) = 0;
    virtual PhoneActionResult globalAction(const QString &action) = 0;

    virtual PhoneActionResult startSpeechRecognition(const QString &languageTag = {}) = 0;
    virtual void stopSpeechRecognition() = 0;
    virtual void speak(const QString &text) = 0;
    virtual void stopSpeaking() = 0;
    virtual bool isSpeaking() const = 0;
    virtual QList<PhoneBridgeEvent> pollEvents() = 0;
};

class AndroidPhoneDeviceBridge final : public IPhoneDeviceBridge {
public:
    bool isAvailable() const override;
    bool isAccessibilityEnabled() const override;
    bool isSpeechRecognitionAvailable() const override;
    bool hasApp(const QString &query) const override;
    void syncAssistantConfig(const QString &baseUrl, const QString &apiKey, const QString &model,
                             bool speakReplies) override;

    PhoneActionResult openApp(const QString &query) override;
    PhoneActionResult listApps(const QString &filter = {}) override;
    PhoneActionResult placeCall(const QString &number, bool direct = true) override;
    PhoneActionResult sendMessage(const QString &app, const QString &to, const QString &body) override;
    PhoneActionResult setFlashlight(bool on) override;
    PhoneActionResult setVolume(const QString &stream, int percent, int deltaDir, int muteMode) override;
    PhoneActionResult mediaControl(const QString &action) override;
    PhoneActionResult openSettings(const QString &section) override;
    PhoneActionResult openUrl(const QString &urlOrQuery) override;
    PhoneActionResult setAlarmOrTimer(const QString &kind, int hour, int minute, int seconds,
                                      const QString &message = {}) override;
    PhoneActionResult deviceStatus() override;
    PhoneActionResult captureCameraPhoto(const QString &facing = {}) override;
    void syncPcRelayState(bool pcOnline, bool proEntitled, const QString &proPlan) override;
    void pushOverlayPcReply(const QString &status, const QString &text, bool done) override;

    PhoneActionResult uiSnapshot() override;
    PhoneActionResult uiTap(const QString &target, int x = -1, int y = -1) override;
    PhoneActionResult uiType(const QString &target, const QString &text, bool submit = false) override;
    PhoneActionResult uiScroll(const QString &direction) override;
    PhoneActionResult globalAction(const QString &action) override;

    PhoneActionResult startSpeechRecognition(const QString &languageTag = {}) override;
    void stopSpeechRecognition() override;
    void speak(const QString &text) override;
    void stopSpeaking() override;
    bool isSpeaking() const override;
    QList<PhoneBridgeEvent> pollEvents() override;
};

} // namespace nexa
