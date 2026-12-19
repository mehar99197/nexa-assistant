#include "system/helper/HelperClient.h"

#include "core/Logging.h"
#include "proto/HelperTypes.h"

#include <QCoreApplication>
#include <QPointer>

#ifdef Q_OS_UNIX
#include "HelperProxy.h"

#include <QDBusConnection>
#include <QFileInfo>
#include <QDBusError>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString resolvedVersion(const QString &version) {
    if (!version.isEmpty()) return version;
    const QString appVersion = QCoreApplication::applicationVersion();
    return appVersion.isEmpty() ? QString::fromLatin1(NEXA_VERSION) : appVersion;
}

} // namespace

QString HelperClient::packageInstallCommand(const QString &version) {
    return u"sudo apt install ./nexa-assistant_%1_amd64.deb — download from "
           "https://assistant.nexadownloadmanager.com/download"_s
        .arg(resolvedVersion(version));
}

QString HelperClient::packageRestoreHint(const QString &version) {
    return u"The root helper comes with the package, but was not found. Download the installer from "
           "https://assistant.nexadownloadmanager.com/download and install it with: "
           "sudo apt install ./nexa-assistant_%1_amd64.deb"_s
        .arg(resolvedVersion(version));
}

Result<QString> HelperClient::interpretRootCheck(const QString &version, int exitCode, const QString &status,
                                                 const QByteArray &stdoutData) {
    const QString uid = QString::fromUtf8(stdoutData).trimmed();
    if (exitCode == 0 && status == helper::kStatusExited && uid == u"0"_s) return version;
    if (status == helper::kStatusTimeout) {
        return Error{ErrorCode::Timeout, tr("Helper %1 started, but the root check timed out.").arg(version)};
    }
    if (status == helper::kStatusCrashed) {
        return Error{ErrorCode::Unknown, tr("Helper %1 started, but the root check crashed.").arg(version)};
    }
    if (exitCode != 0) {
        return Error{ErrorCode::Unknown,
                     tr("Helper %1 started, but the root check exited with code %2.").arg(version).arg(exitCode)};
    }
    return Error{ErrorCode::Unknown,
                 tr("Helper %1 answered, but ran as uid %2 instead of root.")
                     .arg(version, uid.isEmpty() ? tr("unknown") : uid)};
}

bool HelperClient::isRefusalError(const Error &error) {
    return error.code == ErrorCode::PermissionDenied
        && (error.message == u"polkit refused this action."_s || error.message == u"Permission was refused."_s);
}

void HelperClient::setAuthorized(bool authorized) {
    if (authorized_ == authorized) return;
    authorized_ = authorized;
    emit authorizationChanged(authorized_);
}

#ifdef Q_OS_UNIX

namespace {

// Long enough for the user to read polkit's prompt and type a password.
constexpr int kPrivilegedTimeoutMs = 180'000;
constexpr int kProbeTimeoutMs = 25'000;     // enough to start the helper, not enough to hang on

} // namespace

bool HelperClient::isInstalled() {
    // This file is what lets the bus start the helper on demand; without it the name cannot be
    // reached at all.
    for (const QString &directory : {u"/usr/share/dbus-1/system-services"_s,
                                     u"/usr/local/share/dbus-1/system-services"_s}) {
        if (QFileInfo::exists(directory + u"/org.nexa.Helper.service"_s)) return true;
    }
    return false;
}

QString HelperClient::installCommand() {
#ifdef NEXA_PACKAGED
    return packageInstallCommand();
#else
    return u"sudo ./packaging/install-helper.sh"_s;
#endif
}

QString HelperClient::installHint() {
#ifdef NEXA_PACKAGED
    return packageRestoreHint();
#else
    return u"The root helper is not installed. Install it with: sudo ./packaging/install-helper.sh"_s;
#endif
}

HelperClient::HelperClient(QObject *parent) : QObject(parent) {
    qDBusRegisterMetaType<QList<uint>>();       // PressKeys' argument
    proxy_ = std::make_unique<HelperProxy>(helper::kService, helper::kPath, QDBusConnection::systemBus(), this);
    proxy_->setTimeout(kPrivilegedTimeoutMs);
    connect(proxy_.get(), &HelperProxy::OutputChunk, this, &HelperClient::onOutputChunk);
    connect(proxy_.get(), &HelperProxy::Finished, this, &HelperClient::onFinished);
    connect(proxy_.get(), &HelperProxy::InputUnlocked, this, &HelperClient::inputUnlocked);

    // The helper exits when idle and is started again on demand; if it goes while a job is running,
    // that job would never report, so it is ended here instead of hanging.
    watcher_ = new QDBusServiceWatcher(helper::kService, QDBusConnection::systemBus(),
                                       QDBusServiceWatcher::WatchForUnregistration, this);
    connect(watcher_, &QDBusServiceWatcher::serviceUnregistered, this, &HelperClient::onHelperGone);
}

HelperClient::~HelperClient() = default;

Error HelperClient::errorFrom(const QDBusError &error) const {
    switch (error.type()) {
    case QDBusError::ServiceUnknown:
        // NotSupported, not NotFound: the fast path treats NotFound as "I could not find what you
        // named" and quietly hands the request to the model, which would then try to work around
        // the missing helper with sudo. This is a dead end the user has to fix, so it is reported.
        return Error{ErrorCode::NotSupported, installHint()};
    case QDBusError::AccessDenied:
#ifdef NEXA_PACKAGED
        return Error{ErrorCode::PermissionDenied,
                     u"D-Bus refused the call to the helper. Restore it from "
                     "https://assistant.nexadownloadmanager.com/download with: "
                     "sudo apt install ./nexa-assistant_%1_amd64.deb (%2)"_s
                         .arg(resolvedVersion({}), error.message())};
#else
        return Error{ErrorCode::PermissionDenied,
                     u"D-Bus refused the call to the helper. Is packaging/org.nexa.Helper.conf installed? (%1)"_s
                         .arg(error.message())};
#endif
    case QDBusError::UnknownMethod:
        // An older helper, installed before this method existed.
#ifdef NEXA_PACKAGED
        return Error{ErrorCode::NotSupported,
                     u"The installed root helper is out of sync with Nexa. Restore it from "
                     "https://assistant.nexadownloadmanager.com/download with: "
                     "sudo apt install ./nexa-assistant_%1_amd64.deb"_s
                         .arg(resolvedVersion({}))};
#else
        return Error{ErrorCode::NotSupported, u"The installed root helper is older than Nexa. Update it with: sudo "
                                              "./packaging/install-helper.sh"_s};
#endif
    case QDBusError::NoReply:
    case QDBusError::Timeout:
    case QDBusError::TimedOut:
        return Error{ErrorCode::Timeout, u"The root helper did not answer in time."_s};
    default:
        break;
    }
    if (error.name() == helper::kErrorDenied) {
        const QString reason = error.message().isEmpty() ? u"Permission was refused."_s : error.message();
        return Error{ErrorCode::PermissionDenied, reason};
    }
    if (error.name() == helper::kErrorInvalidArgument) return Error{ErrorCode::InvalidArgument, error.message()};
    if (error.name() == helper::kErrorLocked) return Error{ErrorCode::PermissionDenied, error.message()};
    if (error.name() == helper::kErrorNoInputDevice) return Error{ErrorCode::NotSupported, error.message()};
    return Error{ErrorCode::Unknown, error.message().isEmpty() ? error.name() : error.message()};
}

void HelperClient::setReady(bool ready, const QString &reason) {
    unavailable_ = ready ? QString() : reason;
    if (ready_ == ready) return;
    ready_ = ready;
    emit readyChanged(ready_);
}

// A reply arriving also tells us whether the helper is there at all, so each of the three shapes
// below records that before handing the result on.
void HelperClient::noteOutcome(bool failed, const Error &error) {
    if (!failed) {
        setReady(true, {});
        return;
    }
    if (error.code == ErrorCode::NotSupported || error.code == ErrorCode::Timeout) setReady(false, error.message);
}

void HelperClient::awaitVoid(const QDBusPendingCall &call, Done done, bool grantsAuth) {
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done, grantsAuth](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
        if (reply.isError()) {
            done(error);
            return;
        }
        if (grantsAuth) setAuthorized(true);
        done(Result<void>{});
    });
}

void HelperClient::awaitString(const QDBusPendingCall &call, TextDone done, bool grantsAuth) {
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done, grantsAuth](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<QString> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
        if (!reply.isError() && grantsAuth) setAuthorized(true);
        done(reply.isError() ? Result<QString>{error} : Result<QString>{reply.value()});
    });
}

void HelperClient::awaitFlag(const QDBusPendingCall &call, FlagDone done) {
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<bool> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
        done(reply.isError() ? Result<bool>{error} : Result<bool>{reply.value()});
    });
}

void HelperClient::isAuthorized(FlagDone done) {
    awaitFlag(proxy_->IsAuthorized(), [this, done = std::move(done)](Result<bool> authorized) {
        if (authorized) setAuthorized(authorized.value());
        done(std::move(authorized));
    });
}

void HelperClient::forgetAuthorization(Done done) {
    awaitVoid(proxy_->ForgetAuthorization(), [this, done = std::move(done)](Result<void> result) {
        if (result) setAuthorized(false);
        done(std::move(result));
    });
}

void HelperClient::probe(TextDone done) {
    proxy_->setTimeout(kProbeTimeoutMs);
    awaitString(proxy_->Version(), [this, done](Result<QString> version) {
        proxy_->setTimeout(kPrivilegedTimeoutMs);
        if (version) {
            qCInfo(lcApp) << "root helper" << version.value() << "ready";
        } else {
            qCInfo(lcApp) << "root helper unavailable:" << version.error().message;
        }
        done(std::move(version));
    });
}

void HelperClient::authorize(TextDone done, std::function<void(const QString &version)> probed) {
    const QPointer<HelperClient> self(this);
    probe([self, done = std::move(done), probed = std::move(probed)](Result<QString> version) mutable {
        if (!self) return;
        if (!version) {
            const Error &err = version.error();
            const QString message =
                (!HelperClient::isInstalled() && err.code != ErrorCode::NotSupported) ? installHint() : err.message;
            done(Error{err.code, message});
            return;
        }
        const QString ver = version.value();
        if (probed) probed(ver);
        auto output = std::make_shared<QByteArray>();
        auto sharedDone = std::make_shared<TextDone>(std::move(done));
        self->runCommand(
            {u"id"_s, u"-u"_s}, {}, {}, 10'000,
            [output](quint8 stream, const QByteArray &data) {
                if (stream == helper::kStdout) output->append(data);
            },
            [self, ver, output, sharedDone](int exitCode, const QString &status) {
                // cppcheck-suppress identicalConditionAfterEarlyExit
                if (!self) return;
                Result<QString> checked = interpretRootCheck(ver, exitCode, status, *output);
                if (checked) self->setAuthorized(true);
                if (*sharedDone) std::exchange(*sharedDone, nullptr)(std::move(checked));
            },
            [self, sharedDone](Result<quint64> started) {
                // cppcheck-suppress identicalConditionAfterEarlyExit
                if (!self || started) return;
                const Error &err = started.error();
                const Error reported{err.code,
                                     isRefusalError(err) ? tr("The password was refused or the prompt was cancelled.")
                                                         : err.message};
                if (*sharedDone) std::exchange(*sharedDone, nullptr)(reported);
            });
    });
}

void HelperClient::runCommand(const QStringList &argv, const QString &cwd, const QStringList &env, int timeoutMs,
                              JobOutput output, JobFinished finished, std::function<void(Result<quint64>)> started) {
    auto *watcher = new QDBusPendingCallWatcher(proxy_->RunCommand(argv, cwd, env, timeoutMs), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this,
            [this, output, finished, started](QDBusPendingCallWatcher *done) {
        done->deleteLater();
        const QDBusPendingReply<qulonglong> reply = *done;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
        if (reply.isError()) {
            started(error);
            return;
        }
        setAuthorized(true);
        // The helper sends this reply before any OutputChunk of the job, and D-Bus keeps the order
        // on one connection, so the id is always known by the time output arrives.
        jobs_.emplace(reply.value(), Job{output, finished});
        started(quint64(reply.value()));
    });
}

void HelperClient::cancelJob(quint64 jobId) {
    if (!jobs_.contains(jobId)) return;
    proxy_->CancelJob(jobId);
}

void HelperClient::cancelAllJobs() {
    for (const auto &[id, job] : jobs_) proxy_->CancelJob(id);
}

void HelperClient::onOutputChunk(qulonglong jobId, uchar stream, const QByteArray &data) {
    const auto found = jobs_.find(jobId);
    if (found == jobs_.end()) return;
    if (found->second.output) found->second.output(quint8(stream), data);
}

void HelperClient::onFinished(qulonglong jobId, int exitCode, const QString &status) {
    const auto found = jobs_.find(jobId);
    if (found == jobs_.end()) return;
    const Job job = found->second;
    jobs_.erase(found);
    if (job.finished) job.finished(exitCode, status);
}

void HelperClient::onHelperGone() {
    emit helperGone();
    if (jobs_.empty()) return;
    qCWarning(lcApp) << "the root helper stopped while" << jobs_.size() << "job(s) were running";
    const auto running = std::exchange(jobs_, {});
    for (const auto &[id, job] : running) {
        if (job.finished) job.finished(-1, helper::kStatusCrashed);
    }
}

void HelperClient::typeText(const QString &text, TextDone done) {
    awaitString(proxy_->TypeText(text), std::move(done), true);   // the value is what could not be typed
}

void HelperClient::pressKeys(const QList<int> &codes, Done done) {
    QList<uint> keycodes;
    keycodes.reserve(codes.size());
    for (const int code : codes) keycodes.append(uint(code));
    awaitVoid(proxy_->PressKeys(keycodes), std::move(done), true);
}

void HelperClient::mouseMove(int dx, int dy, Done done) {
    awaitVoid(proxy_->MouseMove(dx, dy), std::move(done), true);
}

void HelperClient::mouseMoveAbs(int x, int y, int screenWidth, int screenHeight, Done done) {
    awaitVoid(proxy_->MouseMoveAbs(x, y, screenWidth, screenHeight), std::move(done), true);
}

void HelperClient::mouseButton(int button, bool down, Done done) {
    awaitVoid(proxy_->MouseButton(uint(button), down), std::move(done), true);
}

void HelperClient::mouseScroll(int dx, int dy, Done done) {
    awaitVoid(proxy_->MouseScroll(dx, dy), std::move(done), true);
}

void HelperClient::lockInput(std::function<void(Result<QStringList>)> done) {
    auto *watcher = new QDBusPendingCallWatcher(proxy_->LockInput(), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<QStringList> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
        if (!reply.isError()) setAuthorized(true);
        done(reply.isError() ? Result<QStringList>{error} : Result<QStringList>{reply.value()});
    });
}

void HelperClient::unlockInput(Done done) {
    awaitVoid(proxy_->UnlockInput(), std::move(done));
}

void HelperClient::unlockInputAndWait() {
    proxy_->setTimeout(2'000);
    QDBusPendingReply<> reply = proxy_->UnlockInput();
    reply.waitForFinished();
    proxy_->setTimeout(kPrivilegedTimeoutMs);
    if (reply.isError()) qCWarning(lcApp).noquote() << "hardcore: the last unlock was not answered:" << reply.error().message();
}
#else
bool HelperClient::isInstalled() { return false; }
QString HelperClient::installCommand() { return {}; }
QString HelperClient::installHint() { return {}; }

HelperClient::HelperClient(QObject *parent) : QObject(parent) {}
HelperClient::~HelperClient() = default;

void HelperClient::noteOutcome(bool, const Error &) {}
void HelperClient::onOutputChunk(qulonglong, uchar, const QByteArray &) {}
void HelperClient::onFinished(qulonglong, int, const QString &) {}
void HelperClient::onHelperGone() {}
void HelperClient::setReady(bool ready, const QString &reason) {
    unavailable_ = ready ? QString() : reason;
    if (ready_ == ready) return;
    ready_ = ready;
    emit readyChanged(ready_);
}

void HelperClient::isAuthorized(FlagDone done) { done(false); }
void HelperClient::forgetAuthorization(Done done) { done(Result<void>{}); }
void HelperClient::probe(TextDone done) {
    const QString reason = u"Linux root helper is not used on this platform."_s;
    setReady(false, reason);
    done(Error{ErrorCode::NotSupported, reason});
}
void HelperClient::authorize(TextDone done, std::function<void(const QString &)>) {
    const QString reason = u"Linux root helper is not used on this platform."_s;
    setReady(false, reason);
    done(Error{ErrorCode::NotSupported, reason});
}
void HelperClient::runCommand(const QStringList &, const QString &, const QStringList &, int, JobOutput, JobFinished,
                              std::function<void(Result<quint64>)> started) {
    started(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::cancelJob(quint64) {}
void HelperClient::cancelAllJobs() {}
void HelperClient::typeText(const QString &, TextDone done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::pressKeys(const QList<int> &, Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::mouseMove(int, int, Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::mouseMoveAbs(int, int, int, int, Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::mouseButton(int, bool, Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::mouseScroll(int, int, Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::lockInput(std::function<void(Result<QStringList>)> done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::unlockInput(Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}
void HelperClient::unlockInputAndWait() {}
#endif

} // namespace nexa
