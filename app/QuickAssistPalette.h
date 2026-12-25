#pragma once

#include <QDialog>
#include <QString>

#include <functional>
#include <memory>
#include <optional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace nexa {

class AppController;
class ChatStream;
class IAiProvider;
class IInputBackend;

// Floating Global Quick-Assist palette (Pillar 2):
// Summoned from any window via global hotkey (`quick_assist`), in-window Ctrl+Shift+A, Tray menu,
// or voice/fast-path. Grabs selected text (Linux primary selection) or clipboard text (respecting
// PrivacyShield & secret detection), streams Explain / Fix / Translate / Summarize / Ask answers
// without disrupting active Mission Control tasks, and offers Copy / Replace in app / Open in Chat.
class QuickAssistPalette : public QDialog {
    Q_OBJECT
public:
    enum class ActionKind {
        Explain,
        Fix,
        Translate,
        Summarize,
        Ask,
    };

    QuickAssistPalette(AppController *controller, std::function<IInputBackend *()> inputBackend = {},
                       QWidget *parent = nullptr);
    ~QuickAssistPalette() override;

    // Summons the palette centered on the active screen and grabs primary-selection or clipboard text
    // unless `explicitText` is provided or `privacyBlocked` is true.
    void summon(const std::optional<QString> &explicitText = std::nullopt, bool privacyBlocked = false,
                const QString &privacyReason = {});

    void setSourceText(const QString &text);
    QString sourceText() const;
    void setAskText(const QString &question);
    QString askText() const;
    QString resultText() const;
    bool isStreaming() const { return stream_ != nullptr; }

    void setReplaceSettleDelayMs(int ms) { replaceDelayMs_ = std::max(0, ms); }

    void runAction(ActionKind kind);
    void cancelStream();
    void copyResult();
    void replaceInApp();
    void openInChat();

    static QString buildPrompt(ActionKind kind, const QString &selectedText, const QString &customQuestion = {});

signals:
    void openInChatRequested(const QString &prompt, const QString &answer);
    void replacedInApp(bool typedPaste);

protected:
    void reject() override;

private:
    void setStreamingUi(bool streaming);
    void positionOnActiveScreen();

    AppController *controller_{nullptr};
    std::function<IInputBackend *()> inputBackend_;
    std::shared_ptr<IAiProvider> provider_;
    std::shared_ptr<ChatStream> stream_;
    QString lastPrompt_;
    bool hadExternalFocus_{false};
    int replaceDelayMs_{120};

    QLabel *statusLabel_{nullptr};
    QLabel *warnLabel_{nullptr};
    QPlainTextEdit *sourceEdit_{nullptr};
    QLineEdit *askEdit_{nullptr};
    QPushButton *explainBtn_{nullptr};
    QPushButton *fixBtn_{nullptr};
    QPushButton *translateBtn_{nullptr};
    QPushButton *summarizeBtn_{nullptr};
    QPushButton *askBtn_{nullptr};
    QPushButton *stopBtn_{nullptr};
    QPlainTextEdit *resultEdit_{nullptr};
    QPushButton *copyBtn_{nullptr};
    QPushButton *replaceBtn_{nullptr};
    QPushButton *openChatBtn_{nullptr};
};

} // namespace nexa
