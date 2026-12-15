#pragma once

#include "remote/RemoteRoutes.h"

#include <QHash>
#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QFrame;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace nexa {

// Full mobile "Connect & Call" hub (360px-friendly): lets the user select between Auto, Wi-Fi/LAN,
// USB (adb), Tailscale, Custom Domain (Cloudflare), ngrok, and the Call System (In-App live voice
// call, Twilio PSTN callback, or direct system phone dialer), configure call options (continuous
// listen, side-by-side tasks, auto summary), and read/copy the latest call summary.
class ConnectPage : public QWidget {
    Q_OBJECT
public:
    struct State {
        QString preferredRoute{QStringLiteral("auto")};
        QString activeVia;
        bool online{false};
        QString primaryAddress;
        QString fingerprint;
        QList<RemoteRoute> learnedRoutes;
        QString customTailscale;
        QString customDomain;
        QString customNgrok;
        QString callNumber;
        bool continuousListen{true};
        bool parallelWork{true};
        bool autoSummary{true};
        QString lastSummary;
        bool accessibilityEnabled{false};
        QString aiPreset{QStringLiteral("gemini")};
        QString aiBaseUrl{QStringLiteral("https://generativelanguage.googleapis.com/v1beta/openai")};
        QString aiApiKey;
        QString aiModel{QStringLiteral("gemini-2.5-flash")};
        bool phoneSpeakReplies{true};
        bool proEntitled{false};
        QString proPlan;
        QString proEmail;
        QString proBaseUrl{QStringLiteral("https://nexadownloadmanager.com/api/assistant/v1")};
        QString proLicenseToken;
        QString proModel{QStringLiteral("nexa-fast")};
    };

    explicit ConnectPage(QWidget *parent = nullptr);

    void load(const State &state);
    void setLastSummary(const QString &summary);
    void setConnectionStatus(bool online, const QString &via);

signals:
    void backClicked();
    void applyConnectionRequested(const QString &preferredRoute, const QString &tailscaleUrl,
                                  const QString &domainUrl, const QString &ngrokUrl, const QString &callNumber,
                                  bool continuousListen, bool parallelWork, bool autoSummary);
    void startInAppCallRequested();
    void startPstnCallRequested();
    void dialNumberRequested(const QString &number);
    void summarizeNowRequested();
    void assistantConfigChanged(const QString &preset, const QString &baseUrl, const QString &apiKey,
                                const QString &model, bool speakReplies);
    void openAccessibilityRequested();
    void openDefaultAssistantRequested();

private:
    QString selectedRoute() const;
    QString selectedAiPreset() const;
    void emitApply();

    QFrame *statusCard_{nullptr};
    QLabel *statusBanner_{nullptr};
    QLabel *learnedLabel_{nullptr};
    QLabel *fpLabel_{nullptr};
    QHash<QString, QPushButton *> routeBtns_;
    QLineEdit *tailscaleEdit_{nullptr};
    QLineEdit *domainEdit_{nullptr};
    QLineEdit *ngrokEdit_{nullptr};
    QLineEdit *callNumberEdit_{nullptr};
    QCheckBox *continuousCheck_{nullptr};
    QCheckBox *parallelCheck_{nullptr};
    QCheckBox *autoSummaryCheck_{nullptr};
    QPushButton *inAppCallBtn_{nullptr};
    QPushButton *pstnCallBtn_{nullptr};
    QPushButton *dialBtn_{nullptr};
    QPlainTextEdit *summaryView_{nullptr};
    QLabel *a11yStatusLabel_{nullptr};
    QLabel *proStatusLabel_{nullptr};
    QHash<QString, QPushButton *> aiPresetBtns_;
    QString proBaseUrl_{QStringLiteral("https://nexadownloadmanager.com/api/assistant/v1")};
    QString proLicenseToken_;
    QString proModel_{QStringLiteral("nexa-fast")};
    QLineEdit *aiBaseUrlEdit_{nullptr};
    QLineEdit *aiApiKeyEdit_{nullptr};
    QLineEdit *aiModelEdit_{nullptr};
    QCheckBox *phoneSpeakCheck_{nullptr};
};

} // namespace nexa
