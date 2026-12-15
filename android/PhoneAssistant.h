#pragma once

#include "PhoneDeviceBridge.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>

class QNetworkReply;

namespace nexa {

class PhoneSettings;

// Gemini-like on-device Android Assistant engine:
// 1) Instant fast-path voice & text control directly on the phone (apps, calls, WhatsApp/SMS,
//    flashlight, volume, media, alarms/timers, settings, URL/search, and Accessibility UI actions).
// 2) Full multi-step on-device AI agent loop against any OpenAI-compatible endpoint (Google Gemini,
//    OpenRouter, Groq, OpenAI, or Custom) with native + text <tool_call> parsing and small-model
//    premature-stop auto-continuation so complex multi-step tasks complete end-to-end on Android
//    even when disconnected from a PC.
class PhoneAssistant : public QObject {
    Q_OBJECT
public:
    struct LocalCommandOutcome {
        bool handled{false};
        bool ok{false};
        QString stepLabel;
        QString reply;
    };

    PhoneAssistant(PhoneSettings *settings, IPhoneDeviceBridge *bridge, QObject *parent = nullptr);
    ~PhoneAssistant() override;

    void setDeviceBridge(IPhoneDeviceBridge *bridge) { bridge_ = bridge; }
    IPhoneDeviceBridge *deviceBridge() const { return bridge_; }

    // Tries executing an instant on-device phone command.
    // When `pcOnline` is true, only commands unambiguously targeting this phone (e.g. "on my phone",
    // flashlight/torch, alarm/timer, phone screen control) are intercepted locally so desktop
    // commands still route to the PC.
    LocalCommandOutcome tryLocalCommand(const QString &text, bool pcOnline);

    bool hasAiConfigured() const;
    bool isBusy() const { return busy_; }
    void askAi(const QString &text, bool speakReply);
    void askAiWithImage(const QString &text, const QString &jpegBase64, bool speakReply);
    void cancel();
    void clearHistory();

    // Exposed for unit testing tool dispatch directly.
    PhoneActionResult executeTool(const QString &name, const QJsonObject &args);

signals:
    void stepExecuted(const QString &summary, bool ok);
    void replyFinished(const QString &text, bool speakReply);
    void replyFailed(const QString &error);
    void busyChanged(bool busy);

private:
    struct ParsedCall {
        QString id;
        QString name;
        QJsonObject args;
    };

    void setBusy(bool busy);
    void requestNextRound();
    void handleHttpReply(QNetworkReply *reply, quint64 gen);
    static QJsonArray toolSchemas();
    static QList<ParsedCall> parseTextToolCalls(const QString &text, const QSet<QString> &known);
    static bool needsAutoContinuation(const QString &finishReason, const QString &text);
    static QString cleanBrokenToolMarkup(const QString &text);

    PhoneSettings *settings_;
    IPhoneDeviceBridge *bridge_;
    QNetworkAccessManager nam_;
    QPointer<QNetworkReply> inFlight_;
    QJsonArray history_;
    bool busy_{false};
    bool speakCurrentReply_{false};
    int round_{0};
    int continuations_{0};
    quint64 generation_{0};
};

} // namespace nexa
