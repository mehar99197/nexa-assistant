#pragma once

#include "core/ai/AgySession.h"
#include "core/ai/IAiProvider.h"
#include "core/ai/TurnLedger.h"
#include "core/config/Config.h"

#include <QPointer>
#include <QStringList>
#include <QTimer>

#include <memory>

namespace nexa {

class AgyStream;

// Provider for agy, Google's Antigravity CLI, on the user's own sign-in and quota (Strategy). One warm
// `agy acp` process holds the conversation (AgySession) and TurnLedger decides what it still needs to
// be told. ACP prompts accept image blocks (`vision = true`, `takesImages = true`); agy cannot take
// Nexa's tools natively, so they travel as text (`nativeTools = false`) and agy's own tools are refused
// when it requests permission (plus denied in Nexa's private agy HOME). `baseUrl` in the config names
// the program; empty finds it on the PATH or in ~/.local/bin.
class AgyProvider : public IAiProvider {
    Q_OBJECT
public:
    // `workingDir` empty: ~/.cache/nexa/agy, an empty folder of agy's own.
    explicit AgyProvider(ProviderConfig config, QString workingDir = {}, QObject *parent = nullptr);
    ~AgyProvider() override;

    QString id() const override { return config_.id; }
    QString displayName() const override { return config_.name; }
    Capabilities capabilities() const override;
    void listModels(std::function<void(Result<QStringList>)> done) override;
    std::shared_ptr<ChatStream> chat(const ChatRequest &request) override;
    void warmUp() override;
    std::optional<bool> takesImages(const QString &) const override { return true; }    // ACP accepts image blocks

    // How long a turn may go without a sign of life from agy before it fails (Timeout), so the chain
    // can ask another provider; 5 minutes, like the HTTP providers' streams.
    void setTurnTimeoutMs(int ms) { turnTimeoutMs_ = ms; }
    // How long a cancelled turn gets to settle before agy's process group is killed; 3 s.
    void setCancelGraceMs(int ms);

private:
    QString program() const;
    void replaceSession(const QString &program, const QString &model);
    void onTurnFinished(const AgyTurnResult &result);

    ProviderConfig config_;
    QString workingDir_;
    std::unique_ptr<AgySession> session_;
    TurnLedger ledger_;
    QPointer<AgyStream> stream_;
    QObject *activeStream_{nullptr};    // the stream of the latest request: compared, never used
    ChatRequest pending_;               // the request of the turn on its way
    bool reminded_{false};
    QTimer turnTimer_;
    int turnTimeoutMs_{300'000};
    int cancelGraceMs_{3'000};
    QStringList models_;
};

} // namespace nexa
