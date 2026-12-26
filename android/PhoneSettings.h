#pragma once

#include "remote/RemoteClient.h"

#include <QSettings>
#include <QString>

namespace nexa {

// Which direct on-device provider Phone Live uses when not mirroring a paired PC:
//   - Auto: Nexa AI automatically when the account holds a verified Pro/Team `nexaAi` entitlement
//           (no third-party API key needed), else Gemini Live if a Gemini key is configured.
//   - NexaAi: strictly requires verified Pro/Team `nexaAi` entitlement (fail-closed).
//   - GeminiLive: direct Gemini Live WebSocket using the user's own Gemini API key.
enum class PhoneLiveProvider { Auto, NexaAi, GeminiLive };

// What the phone remembers between runs: where Nexa is, the token pairing handed out, the
// certificate fingerprint the user trusted, and the name this phone gave itself (Repository over
// QSettings — on Android that is the app's private storage; nothing in it leaves the phone).
class PhoneSettings {
public:
    // The app's own store, or a file of its own (the tests').
    explicit PhoneSettings(const QString &file = {});

    RemoteEndpoint endpoint() const;
    QString token() const;
    QString fingerprint() const;
    bool isPaired() const { return endpoint().isValid() && !token().isEmpty(); }
    // The name the PC lists this phone under: the model, unless the user chose one.
    QString deviceName() const;

    void save(const RemoteEndpoint &endpoint, const QString &token, const QString &fingerprint);
    // The other ways the PC told about (Tailscale, the tunnels), for when the phone is away from home.
    QList<RemoteRoute> routes() const;
    void setRoutes(const QList<RemoteRoute> &routes);
    void setFingerprint(const QString &fingerprint);
    void setDeviceName(const QString &name);
    // Unpaired: the token goes, the address stays for the next time.
    void forgetToken();

    // Direct Phone Nexa Live provider selection & settings.
    PhoneLiveProvider liveProvider() const;
    void setLiveProvider(PhoneLiveProvider provider);
    QString nexaAiModel() const;
    void setNexaAiModel(const QString &model);
    QString nexaAiVoice() const;
    void setNexaAiVoice(const QString &voice);

    // Direct Phone Gemini Live (optional bring-your-own-key WebSocket).
    QString geminiApiKey() const;
    void setGeminiApiKey(const QString &apiKey);
    QString geminiModel() const;
    void setGeminiModel(const QString &model);
    QString geminiVoice() const;
    void setGeminiVoice(const QString &voice);

    // Always-on Android Assistant ("Hey Nexa" background foreground service & boot auto-start).
    bool backgroundWakeEnabled() const;
    void setBackgroundWakeEnabled(bool enabled);
    bool autoStartOnBoot() const;
    void setAutoStartOnBoot(bool enabled);

private:
    QSettings settings_;
};

} // namespace nexa
