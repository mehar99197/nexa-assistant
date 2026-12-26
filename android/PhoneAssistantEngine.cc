#include "PhoneAssistantEngine.h"

#include "IPhoneDeviceController.h"
#include "NexaAiLiveSession.h"
#include "PhoneDeviceTools.h"
#include "WakeWordParser.h"
#include "core/Logging.h"
#include "core/account/AccountManager.h"
#include "core/ai/OpenAiProvider.h"
#include "core/config/Config.h"
#include "voice/tts/CloudSynthesizer.h"
#include "voice/tts/LiveAudioPlayer.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>

#include <utility>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kAuthRefreshTimeoutMs = 8'000;
constexpr auto kDefaultModel = "nexa-fast";
constexpr auto kDefaultTtsModel = "nexa-tts";
constexpr auto kDefaultTtsVoice = "troy";

bool isEndpointUnsupported(const Error &error) {
    return error.code == ErrorCode::Http
           && (error.message.startsWith(u"HTTP 404"_s) || error.message.startsWith(u"HTTP 405"_s)
               || error.message.startsWith(u"HTTP 501"_s) || error.message.startsWith(u"HTTP 503"_s));
}

bool isHttp401(const Error &error) {
    return error.code == ErrorCode::Unauthorized && error.message.startsWith(u"HTTP 401"_s);
}

bool isHttp403(const Error &error) {
    return error.code == ErrorCode::Unauthorized && error.message.startsWith(u"HTTP 403"_s);
}

QString androidAssistantSystemPrompt() {
    return u"You are Nexa, a full system AI assistant running directly on the user's Android phone via Nexa AI. "
           "You can inspect the live Android screen (android_screen_snapshot, android_take_screenshot), tap/swipe/type "
           "on any app (android_tap, android_swipe, android_type, android_global_action), launch installed apps "
           "(android_open_app, android_list_apps), open URLs, dial/call, compose SMS/WhatsApp/email, adjust volume "
           "and media playback, toggle flashlight, set alarms and timers, open Android settings, read/write clipboard, "
           "and inspect device status. "
           "Always call android_screen_snapshot before tapping UI refs so you use fresh ref IDs (a1, a2, ...). "
           "Password field contents are redacted and must never be asked for or echoed. "
           "After performing the requested actions, reply concisely in 1-2 short natural spoken sentences without "
           "Markdown formatting, matching the user's language (English, Urdu, or Roman Urdu)."_s;
}

} // namespace

PhoneAssistantEngine::PhoneAssistantEngine(AccountManager *account, IPhoneDeviceController *device, QObject *parent)
    : QObject(parent),
      account_(account),
      device_(device),
      http_(new HttpClient(QCoreApplication::instance())),
      executor_(&registry_, &policy_, &audit_, this),
      conversation_(androidAssistantSystemPrompt()),
      agent_(&executor_, &registry_, this),
      audioPlayer_(std::make_unique<LiveAudioPlayer>(this)) {
    conversation_.setHistoryBudget(24'000);
    agent_.setMaxSteps(10);
    registerPhoneDeviceTools(&registry_, device_);

    connect(audioPlayer_.get(), &LiveAudioPlayer::started, this, [this] { setCloudTtsSpeaking(true); });
    connect(audioPlayer_.get(), &LiveAudioPlayer::stopped, this, [this] { setCloudTtsSpeaking(false); });

    authRetryTimer_.setSingleShot(true);
    authRetryTimer_.setInterval(kAuthRefreshTimeoutMs);
    connect(&authRetryTimer_, &QTimer::timeout, this, [this] {
        if (tearingDown_ || !pendingAuthRetry_) return;
        const PendingAuthRetry retry = std::exchange(pendingAuthRetry_, std::nullopt).value();
        failAuthClosed(tr("Could not refresh your Nexa AI session (%1).").arg(retry.originalError));
    });

    if (account_) {
        connect(http_, &HttpClient::nexaRemaining, account_, &AccountManager::noteUsageRemaining);
        connect(account_, &AccountManager::featuresChanged, this, &PhoneAssistantEngine::checkLiveEntitlement);
        connect(account_, &AccountManager::entitlementChanged, this, &PhoneAssistantEngine::checkLiveEntitlement);
        connect(account_, &AccountManager::tokenRefreshed, this, &PhoneAssistantEngine::onAccountRefreshSettled);
        connect(account_, &AccountManager::activationFinished, this, &PhoneAssistantEngine::onAccountRefreshSettled);
        connect(account_, &AccountManager::statusChanged, this, &PhoneAssistantEngine::onAccountRefreshSettled);
    }

    connect(&agent_, &Agent::textDelta, this, [this](const QString &delta) {
        if (tearingDown_ || delta.isEmpty()) return;
        currentReply_ += delta;
        emit replyDelta(delta);
        if (speakReplies_) {
            const QStringList chunks = chunker_.feed(delta);
            if (!chunks.isEmpty()) {
                for (const QString &c : chunks) enqueueSpokenText(c);
            }
        }
    });
    connect(&agent_, &Agent::toolStarted, this, [this](const QString &tool, const QJsonObject &args) {
        if (tearingDown_) return;
        emit toolStarted(tool, args);
        emit statusNotice(tr("Running %1…").arg(tool));
    });
    connect(&agent_, &Agent::toolFinished, this,
            [this](const QString &tool, bool ok, const QString &summary, qint64) {
                if (tearingDown_) return;
                emit toolFinished(tool, ok, summary);
            });
    connect(&agent_, &Agent::finished, this, [this](FinishReason reason) {
        if (tearingDown_) return;
        if (reason == FinishReason::Cancelled) {
            conversation_.setMessages(preTurnMessages_);
            currentReply_.clear();
            chunker_.reset();
            return;
        }
        const QString full = std::exchange(currentReply_, {}).trimmed();
        lastReply_ = full;
        if (speakReplies_) {
            const QStringList tail = chunker_.finish();
            for (const QString &c : tail) enqueueSpokenText(c);
        } else {
            chunker_.reset();
        }
        emit replyFinished(full, false);
    });
    connect(&agent_, &Agent::failed, this, [this](const Error &err) {
        if (tearingDown_) return;
        currentReply_.clear();
        chunker_.reset();
        // Always roll back the failed unanswered turn so subsequent turns never send consecutive Role::User messages.
        conversation_.setMessages(preTurnMessages_);
        if (err.code == ErrorCode::Cancelled) return;

        if (err.code == ErrorCode::Unauthorized) {
            if (isHttp401(err) && !activeRetriedAfterAuth_ && account_ && account_->verifiedFeatures().nexaAi) {
                pendingAuthRetry_ = PendingAuthRetry{
                    .command = activeCommand_,
                    .fromBackground = activeFromBackground_,
                    .originalError = err.message,
                };
                emit statusNotice(tr("Refreshing Nexa AI session…"));
                authRetryTimer_.start();
                if (!account_->isValidating()) account_->refresh();
                if (!account_->isValidating() && pendingAuthRetry_) onAccountRefreshSettled();
                return;
            }
            if (account_ && !account_->isValidating()) account_->refresh();
            failAuthClosed(tr("Nexa AI Assistant requires an active Pro or Team plan (%1).").arg(err.message));
            return;
        }

        emit failed(err);
    });
}

PhoneAssistantEngine::~PhoneAssistantEngine() {
    tearingDown_ = true;
    cancelTurnWork(true);
    provider_.reset();
    if (http_) {
        HttpClient *client = std::exchange(http_, nullptr);
        client->disconnect();
        if (QCoreApplication::instance() && !QCoreApplication::closingDown()) {
            QMetaObject::invokeMethod(client, &QObject::deleteLater, Qt::QueuedConnection);
        } else {
            delete client;
        }
    }
}

void PhoneAssistantEngine::setModel(const QString &model) {
    const QString cleaned = model.trimmed();
    model_ = cleaned.isEmpty() ? QString::fromLatin1(kDefaultModel) : cleaned;
}

void PhoneAssistantEngine::setVoice(const QString &voice) {
    const QString cleaned = voice.trimmed();
    voice_ = cleaned.isEmpty() ? QString::fromLatin1(kDefaultTtsVoice) : cleaned;
}

bool PhoneAssistantEngine::hasProEntitlement(QString *reasonOut) const {
    if (!account_) {
        if (reasonOut) *reasonOut = tr("Nexa AI Assistant requires a Pro or Team plan.");
        return false;
    }
    if (!account_->verifiedFeatures().nexaAi) {
        if (reasonOut) {
            *reasonOut = tr("Nexa AI Assistant requires a Pro or Team plan. Sign in or activate a Pro licence in Setup.");
        }
        return false;
    }
    return true;
}

bool PhoneAssistantEngine::isEntitled(QString *reasonOut) const {
    if (!hasProEntitlement(reasonOut)) return false;
    if (account_->licenseToken().trimmed().isEmpty()) {
        if (reasonOut) {
            *reasonOut = tr("Nexa AI licence token is not ready yet. Check your internet connection and try again.");
        }
        return false;
    }
    return true;
}

void PhoneAssistantEngine::handleCommand(const QString &rawCommand, bool fromBackground) {
    QString cmd = rawCommand.trimmed();
    if (cmd.isEmpty()) return;

    // Strip optional leading wake phrase ("Hey Nexa open YouTube" -> "open YouTube").
    const WakeParseResult wake = WakeWordParser::parse(cmd);
    if (wake.matched) {
        if (!wake.hasCommand) return;
        cmd = wake.command;
    }

    // Strictly fail-closed Pro/Team entitlement gate: zero tool runs, zero AI requests for Free/signed-out users.
    QString why;
    if (!hasProEntitlement(&why)) {
        failAuthClosed(why);
        return;
    }

    cancelTurnWork(true);
    emit commandAccepted(cmd, fromBackground);

    // Zero-AI local fast path (< 20 ms, bilingual EN + Roman Urdu, works even offline during Pro grace).
    if (device_ && device_->isDeviceControlAvailable()) {
        if (const std::optional<FastAndroidCommand> fast = matchFastAndroidCommand(cmd)) {
            fastPathInFlight_ = true;
            const quint64 gen = turnGen_;
            const QString toolName = fast->tool;
            const QJsonObject args = fast->arguments;
            const QString ack = fast->spokenAck;
            emit toolStarted(toolName, args);
            emit statusNotice(ack);

            const QPointer<PhoneAssistantEngine> self(this);
            executor_.execute(
                toolName, args, fromBackground ? u"android-wake-fast"_s : u"android-fast"_s,
                [self, gen, toolName, ack, cmd, fromBackground](Result<ToolResult> res) {
                    if (!self || self->tearingDown_ || self->turnGen_ != gen) return;
                    self->fastPathInFlight_ = false;
                    if (!res) {
                        emit self->toolFinished(toolName, false, res.error().message);
                        // If a speculative fast-path open_app did not match an installed app, let the
                        // Pro Nexa AI agentic loop resolve the user's intent cleanly instead of failing.
                        if (toolName == u"android_open_app"_s) {
                            self->dispatchOrRefreshForAgent(cmd, fromBackground);
                            return;
                        }
                        emit self->failed(res.error());
                        return;
                    }
                    const QString rawText = res.value().text.trimmed();
                    QString reply = rawText.isEmpty() ? ack : rawText;
                    if (toolName == u"android_device_info"_s) reply = formatAndroidDeviceInfoReply(rawText);
                    self->lastReply_ = reply;
                    emit self->toolFinished(toolName, true, reply);
                    emit self->replyDelta(reply);
                    emit self->replyFinished(reply, true);
                    if (self->speakReplies_ && !reply.isEmpty()) {
                        self->speakNativeFallback(reply);
                    }
                });
            return;
        }
    }

    dispatchOrRefreshForAgent(cmd, fromBackground);
}

void PhoneAssistantEngine::dispatchOrRefreshForAgent(const QString &command, bool fromBackground) {
    if (!account_->hasFreshLicenseToken(5)) {
        pendingAuthRetry_ = PendingAuthRetry{
            .command = command,
            .fromBackground = fromBackground,
            .originalError = tr("session token expired"),
        };
        emit statusNotice(tr("Refreshing Nexa AI session…"));
        authRetryTimer_.start();
        if (!account_->isValidating()) account_->refresh();
        if (!account_->isValidating() && pendingAuthRetry_) onAccountRefreshSettled();
        return;
    }

    dispatchAgentTurn(command, fromBackground, false);
}

void PhoneAssistantEngine::setCloudTtsSpeaking(bool speaking) {
    if (cloudTtsSpeaking_ == speaking) return;
    cloudTtsSpeaking_ = speaking;
    if (!tearingDown_ && device_) device_->setTtsSpeaking(speaking);
}

void PhoneAssistantEngine::cancel() {
    cancelTurnWork(true);
}

void PhoneAssistantEngine::resetConversation() {
    cancelTurnWork(true);
    conversation_.clear();
}

void PhoneAssistantEngine::stopSpeaking() {
    ttsQueue_.clear();
    if (synthesizer_) {
        std::unique_ptr<CloudSynthesizer> old = std::move(synthesizer_);
        old->disconnect(this);
        old->cancel();
        if (!tearingDown_) old.release()->deleteLater();
    }
    ttsInFlight_ = false;
    if (audioPlayer_) audioPlayer_->flush();
    setCloudTtsSpeaking(false);
    if (!tearingDown_ && device_) device_->stopSpeaking();
}

void PhoneAssistantEngine::checkLiveEntitlement() {
    if (tearingDown_) return;
    if (!isBusy() && !ttsInFlight_ && ttsQueue_.isEmpty()) return;
    QString why;
    if (!hasProEntitlement(&why)) {
        failAuthClosed(why);
    }
}

void PhoneAssistantEngine::onAccountRefreshSettled() {
    if (tearingDown_ || !pendingAuthRetry_ || !account_ || account_->isValidating()) return;
    const PendingAuthRetry retry = std::exchange(pendingAuthRetry_, std::nullopt).value();
    authRetryTimer_.stop();
    if (account_->verifiedFeatures().nexaAi && account_->hasFreshLicenseToken()) {
        dispatchAgentTurn(retry.command, retry.fromBackground, true);
        return;
    }
    failAuthClosed(tr("Nexa AI Assistant requires an active Pro or Team plan (%1).").arg(retry.originalError));
}

void PhoneAssistantEngine::dispatchAgentTurn(const QString &command, bool fromBackground,
                                             bool retriedAfterAuthRefresh) {
    QString why;
    if (!isEntitled(&why)) {
        failAuthClosed(why);
        return;
    }

    ProviderConfig cfg;
    cfg.id = u"nexa-ai"_s;
    cfg.kind = QString(kKindOpenAiCompatible);
    cfg.name = u"Nexa AI"_s;
    cfg.baseUrl = account_->nexaAiBaseUrl();
    cfg.apiKey = account_->licenseToken(); // Fresh Ed25519 JWT; never logged.
    cfg.defaultModel = model_;
    cfg.requiresKey = false;
    provider_ = std::make_unique<OpenAiProvider>(std::move(cfg), http_, this);

    preTurnMessages_ = conversation_.messages();
    activeCommand_ = command;
    activeFromBackground_ = fromBackground;
    activeRetriedAfterAuth_ = retriedAfterAuthRefresh;
    currentReply_.clear();
    chunker_.reset();

    conversation_.addUser(command);
    emit statusNotice(tr("Thinking…"));
    agent_.run(provider_.get(), &conversation_, model_,
               fromBackground ? u"android-wake"_s : u"android-assistant"_s);
}

void PhoneAssistantEngine::cancelTurnWork(bool stopAudio) {
    ++turnGen_;
    authRetryTimer_.stop();
    pendingAuthRetry_.reset();
    fastPathInFlight_ = false;
    if (agent_.isRunning()) agent_.cancel();
    executor_.cancelAll();
    currentReply_.clear();
    chunker_.reset();
    if (stopAudio) stopSpeaking();
}

void PhoneAssistantEngine::enqueueSpokenText(const QString &text) {
    const QString sentence = text.trimmed();
    if (sentence.isEmpty()) return;
    if (ttsDisabledForSession_ || !isEntitled()) {
        speakNativeFallback(sentence);
        return;
    }
    ttsQueue_.append(sentence);
    pumpTts();
}

void PhoneAssistantEngine::pumpTts() {
    if (tearingDown_ || ttsInFlight_ || ttsQueue_.isEmpty() || !speakReplies_) return;
    if (ttsDisabledForSession_) {
        const QStringList rest = std::exchange(ttsQueue_, {});
        for (const QString &s : rest) speakNativeFallback(s);
        return;
    }
    if (!isEntitled()) {
        ttsQueue_.clear();
        return;
    }

    const QString sentence = ttsQueue_.takeFirst().trimmed();
    if (sentence.isEmpty()) {
        pumpTts();
        return;
    }

    CloudSynthesizer::Settings tts;
    tts.providerName = u"Nexa AI"_s;
    tts.baseUrl = account_->nexaAiBaseUrl();
    tts.apiKey = account_->licenseToken(); // Never logged.
    tts.model = QString::fromLatin1(kDefaultTtsModel);
    tts.voice = voice_;

    synthesizer_ = std::make_unique<CloudSynthesizer>(http_, std::move(tts), this);
    ttsInFlight_ = true;

    const quint64 gen = turnGen_;
    const QPointer<PhoneAssistantEngine> self(this);
    synthesizer_->synthesize(sentence, [self, gen, sentence](Result<PcmAudio> result) {
        if (!self || self->tearingDown_ || self->turnGen_ != gen) return;
        self->ttsInFlight_ = false;
        if (std::unique_ptr<CloudSynthesizer> old = std::move(self->synthesizer_)) {
            old->disconnect(self.data());
            old.release()->deleteLater();
        }

        if (result && !result.value().samples.isEmpty()) {
            const QByteArray pcm24k = NexaAiLiveSession::resampleTo24kMono(result.value());
            if (!pcm24k.isEmpty()) {
                emit self->audioDeltaPcm24k(pcm24k);
                if (self->localAudioOutput_ && self->audioPlayer_) {
                    self->audioPlayer_->pushPcm24k(pcm24k);
                }
            }
        } else if (!result && result.error().code != ErrorCode::Cancelled) {
            qCDebug(lcVoice) << "phone assistant cloud tts unavailable, falling back to android tts:"
                             << result.error().message;
            if (result.error().code == ErrorCode::Unauthorized) {
                self->ttsQueue_.clear();
                if (isHttp403(result.error())) {
                    if (self->account_ && !self->account_->isValidating()) self->account_->refresh();
                    self->failAuthClosed(
                        tr("Nexa AI Assistant requires an active Pro or Team plan (%1).").arg(result.error().message));
                    return;
                }
                if (self->account_ && !self->account_->isValidating()) self->account_->refresh();
                self->speakNativeFallback(sentence);
                return;
            }
            if (isEndpointUnsupported(result.error())) {
                self->ttsDisabledForSession_ = true;
            }
            self->speakNativeFallback(sentence);
        }
        self->pumpTts();
    });
}

void PhoneAssistantEngine::speakNativeFallback(const QString &text) {
    const QString cleaned = text.trimmed();
    if (cleaned.isEmpty()) return;
    if (device_ && device_->speak(cleaned)) {
        emit spokeViaNativeTts(cleaned);
    }
}

void PhoneAssistantEngine::failAuthClosed(const QString &message) {
    cancelTurnWork(true);
    if (!tearingDown_) emit failed(Error{ErrorCode::Unauthorized, message});
}

} // namespace nexa
