#include "system/helper/HelperClient.h"

#include "core/Logging.h"
#include "proto/HelperTypes.h"

#ifdef Q_OS_UNIX
#include "HelperProxy.h"

#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMetaType>
#include <QDBusPendingCallWatcher>
#include <QDBusServiceWatcher>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

#ifdef Q_OS_UNIX

namespace {

// Long enough for the user to read polkit's prompt and type a password.
constexpr int kPrivilegedTimeoutMs = 180'000;
constexpr int kProbeTimeoutMs = 25'000;     // enough to start the helper, not enough to hang on

const QString &installHint() {
    static const QString hint = u"The root helper is not installed or its systemd unit is missing. Click 'Install / Repair Helper' "
                                "(or run: sudo ./packaging/install-helper.sh)"_s;
    return hint;
}

QString dbusServiceFilePath() {
    for (const QString &directory : {u"/usr/share/dbus-1/system-services"_s,
                                     u"/usr/local/share/dbus-1/system-services"_s}) {
        const QString candidate = directory + u"/org.nexa.Helper.service"_s;
        if (QFileInfo::exists(candidate)) return candidate;
    }
    return {};
}

constexpr const char *kRepairHelperScript = R"NEXA_SH(
HELPER_SRC="$1"
if [ ! -x "$HELPER_SRC" ]; then
    echo "Helper binary not executable: $HELPER_SRC" >&2
    exit 1
fi
if [ "$HELPER_SRC" = "/usr/libexec/nexa-assistant/nexa-helper" ]; then
    TARGET="/usr/libexec/nexa-assistant/nexa-helper"
else
    install -D -m 0755 "$HELPER_SRC" /usr/local/libexec/nexa-helper
    TARGET="/usr/local/libexec/nexa-helper"
fi
mkdir -p /usr/share/dbus-1/system-services /etc/dbus-1/system.d /usr/share/polkit-1/actions /etc/systemd/system
cat > /usr/share/dbus-1/system-services/org.nexa.Helper.service <<EOF
[D-BUS Service]
Name=org.nexa.Helper
Exec=$TARGET
User=root
SystemdService=nexa-helper.service
EOF
chmod 0644 /usr/share/dbus-1/system-services/org.nexa.Helper.service
cat > /etc/dbus-1/system.d/org.nexa.Helper.conf <<'EOF'
<!DOCTYPE busconfig PUBLIC
 "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <policy user="root">
    <allow own="org.nexa.Helper"/>
  </policy>
  <policy context="default">
    <allow send_destination="org.nexa.Helper"/>
    <allow receive_sender="org.nexa.Helper"/>
  </policy>
</busconfig>
EOF
chmod 0644 /etc/dbus-1/system.d/org.nexa.Helper.conf
cat > /usr/share/polkit-1/actions/org.nexa.helper.policy <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE policyconfig PUBLIC
 "-//freedesktop//DTD polkit Policy Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/polkit/policyconfig-1.dtd">
<policyconfig>
  <vendor>Nexa</vendor>
  <vendor_url>https://github.com/mehar99197/nexa-assistant</vendor_url>
  <action id="org.nexa.helper.control">
    <description>Act as an administrator on this computer</description>
    <message>Nexa needs your password to run commands as an administrator and to type and click for you.</message>
    <defaults>
      <allow_any>no</allow_any>
      <allow_inactive>no</allow_inactive>
      <allow_active>auth_admin_keep</allow_active>
    </defaults>
  </action>
</policyconfig>
EOF
chmod 0644 /usr/share/polkit-1/actions/org.nexa.helper.policy
cat > /etc/systemd/system/nexa-helper.service <<EOF
[Unit]
Description=Nexa root helper (runs commands as root and injects keyboard/mouse events for Nexa)
Documentation=https://assistant.nexadownloadmanager.com/docs

[Service]
Type=dbus
BusName=org.nexa.Helper
ExecStart=$TARGET
ExecStopPost=$TARGET --release-input
Restart=no
MemoryDenyWriteExecute=yes
RestrictRealtime=yes
StandardOutput=journal
StandardError=journal
SyslogIdentifier=nexa-helper
EOF
chmod 0644 /etc/systemd/system/nexa-helper.service
rm -f /usr/lib/x86_64-linux-gnu/systemd/system/nexa-helper.service
systemctl daemon-reload
systemctl reload dbus 2>/dev/null || kill -HUP "$(pgrep -o dbus-daemon 2>/dev/null)" 2>/dev/null || true
systemctl stop nexa-helper.service 2>/dev/null || true
pkill -x nexa-helper 2>/dev/null || true
rm -rf /run/nexa-helper
timeout 20 busctl --system call org.nexa.Helper /org/nexa/Helper org.nexa.Helper Version >/dev/null
)NEXA_SH";

} // namespace

bool HelperClient::isSystemdUnitInstalled() {
    for (const QString &path : {u"/etc/systemd/system/nexa-helper.service"_s,
                                u"/usr/lib/systemd/system/nexa-helper.service"_s,
                                u"/lib/systemd/system/nexa-helper.service"_s,
                                u"/usr/local/lib/systemd/system/nexa-helper.service"_s}) {
        if (QFileInfo::exists(path)) return true;
    }
    return false;
}

bool HelperClient::isInstalled() {
    const QString servicePath = dbusServiceFilePath();
    if (servicePath.isEmpty()) return false;

    QFile file(servicePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return false;
    bool needsSystemdUnit = false;
    QString execPath;
    while (!file.atEnd()) {
        const QString line = QString::fromUtf8(file.readLine()).trimmed();
        if (line.startsWith(u"SystemdService="_s)) {
            if (line.mid(15).trimmed() == u"nexa-helper.service"_s) needsSystemdUnit = true;
        } else if (line.startsWith(u"Exec="_s)) {
            execPath = line.mid(5).trimmed().section(u' ', 0, 0);
        }
    }
    if (needsSystemdUnit && !isSystemdUnitInstalled()) return false;
    if (!execPath.isEmpty() && !QFileInfo(execPath).isExecutable()) return false;
    return true;
}

bool HelperClient::hasPartialOrBrokenInstall() {
    return !dbusServiceFilePath().isEmpty() && !isInstalled();
}

QString HelperClient::findHelperBinary() {
    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates.append(appDir + u"/../helper/nexa-helper"_s);
        candidates.append(appDir + u"/nexa-helper"_s);
        candidates.append(appDir + u"/../libexec/nexa-assistant/nexa-helper"_s);
    }
    candidates.append(u"/usr/libexec/nexa-assistant/nexa-helper"_s);
    candidates.append(u"/usr/local/libexec/nexa-helper"_s);
    for (const QString &path : candidates) {
        const QFileInfo fi(path);
        if (fi.exists() && fi.isFile() && fi.isExecutable()) return fi.canonicalFilePath();
    }
    return {};
}

QString HelperClient::installCommand() {
    return u"sudo ./packaging/install-helper.sh"_s;
}

void HelperClient::installOrRepair(Done done) {
    const QString helperBin = findHelperBinary();
    if (helperBin.isEmpty()) {
        done(Error{ErrorCode::NotFound,
                   u"Could not locate the nexa-helper binary. Build target nexa_helper or reinstall nexa-assistant."_s});
        return;
    }
    const QString pkexec = QStandardPaths::findExecutable(u"pkexec"_s);
    if (pkexec.isEmpty()) {
        done(Error{ErrorCode::NotSupported,
                   u"pkexec is not available. Run in a terminal: %1"_s.arg(installCommand())});
        return;
    }
    auto *proc = new QProcess(this);
    const QPointer<HelperClient> self(this);
    connect(proc, &QProcess::finished, this,
            [self, proc, done = std::move(done)](int exitCode, QProcess::ExitStatus exitStatus) mutable {
        const QString errOut = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();
        if (!self) return;
        if (exitStatus != QProcess::NormalExit || exitCode != 0) {
            if (exitCode == 126 || exitCode == 127) {
                done(Error{ErrorCode::PermissionDenied, u"Administrator authorisation was cancelled."_s});
                return;
            }
            done(Error{ErrorCode::Unknown,
                       errOut.isEmpty() ? u"Helper repair failed (exit code %1)."_s.arg(exitCode) : errOut});
            return;
        }
        self->probe([done = std::move(done)](Result<QString> version) {
            if (version) done(Result<void>{});
            else done(version.error());
        });
    });
    connect(proc, &QProcess::errorOccurred, this, [proc](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            qCWarning(lcApp) << "pkexec failed to start:" << proc->errorString();
        }
    });
    proc->start(pkexec, {u"/bin/sh"_s, u"-e"_s, u"-c"_s, QString::fromUtf8(kRepairHelperScript), u"sh"_s, helperBin});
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
        return Error{ErrorCode::PermissionDenied,
                     u"D-Bus refused the call to the helper. Is packaging/org.nexa.Helper.conf installed? (%1)"_s
                         .arg(error.message())};
    case QDBusError::UnknownMethod:
        // An older helper, installed before this method existed.
        return Error{ErrorCode::NotSupported, u"The installed root helper is older than Nexa. Update it with: sudo "
                                              "./packaging/install-helper.sh"_s};
    case QDBusError::NoReply:
    case QDBusError::Timeout:
    case QDBusError::TimedOut:
        return Error{ErrorCode::Timeout, u"The root helper did not answer in time."_s};
    default:
        break;
    }
    if (error.name() == u"org.freedesktop.systemd1.NoSuchUnit"_s
        || error.message().contains(u"nexa-helper.service"_s)) {
        return Error{ErrorCode::NotSupported, installHint()};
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

void HelperClient::awaitVoid(const QDBusPendingCall &call, Done done) {
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
        if (reply.isError()) {
            done(error);
            return;
        }
        done(Result<void>{});
    });
}

void HelperClient::awaitString(const QDBusPendingCall &call, TextDone done) {
    auto *watcher = new QDBusPendingCallWatcher(call, this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<QString> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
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
    awaitFlag(proxy_->IsAuthorized(), std::move(done));
}

void HelperClient::forgetAuthorization(Done done) {
    awaitVoid(proxy_->ForgetAuthorization(), std::move(done));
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
    awaitString(proxy_->TypeText(text), std::move(done));   // the value is what could not be typed
}

void HelperClient::pressKeys(const QList<int> &codes, Done done) {
    QList<uint> keycodes;
    keycodes.reserve(codes.size());
    for (const int code : codes) keycodes.append(uint(code));
    awaitVoid(proxy_->PressKeys(keycodes), std::move(done));
}

void HelperClient::mouseMove(int dx, int dy, Done done) {
    awaitVoid(proxy_->MouseMove(dx, dy), std::move(done));
}

void HelperClient::mouseMoveAbs(int x, int y, int screenWidth, int screenHeight, Done done) {
    awaitVoid(proxy_->MouseMoveAbs(x, y, screenWidth, screenHeight), std::move(done));
}

void HelperClient::mouseButton(int button, bool down, Done done) {
    awaitVoid(proxy_->MouseButton(uint(button), down), std::move(done));
}

void HelperClient::mouseScroll(int dx, int dy, Done done) {
    awaitVoid(proxy_->MouseScroll(dx, dy), std::move(done));
}

void HelperClient::lockInput(std::function<void(Result<QStringList>)> done) {
    auto *watcher = new QDBusPendingCallWatcher(proxy_->LockInput(), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, done](QDBusPendingCallWatcher *finished) {
        finished->deleteLater();
        const QDBusPendingReply<QStringList> reply = *finished;
        const Error error = reply.isError() ? errorFrom(reply.error()) : Error{};
        noteOutcome(reply.isError(), error);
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
bool HelperClient::isSystemdUnitInstalled() { return false; }
bool HelperClient::hasPartialOrBrokenInstall() { return false; }
QString HelperClient::findHelperBinary() { return {}; }
QString HelperClient::installCommand() { return {}; }
void HelperClient::installOrRepair(Done done) {
    done(Error{ErrorCode::NotSupported, u"Linux root helper is not used on this platform."_s});
}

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
