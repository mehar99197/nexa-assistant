#include "system/commands/LocalCommandRunner.h"

#include "core/Logging.h"
#include "core/ProcessUtils.h"
#include "core/ai/ProgramLookup.h"

#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTimer>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kKillGraceMs = 1'500;

void terminateTree(qint64 pid, bool force) {
    process::killTree(pid, force);
}

QString shellProgram() {
#ifdef Q_OS_WIN
    return LocalCommandRunner::cmdProgram();
#else
    static const QString shell = QFileInfo::exists(u"/bin/bash"_s) ? u"/bin/bash"_s : u"/bin/sh"_s;
    return shell;
#endif
}

QString decodeProcessOutput(const QByteArray &raw, bool preferUtf8) {
#ifdef Q_OS_WIN
    if (preferUtf8) return QString::fromUtf8(raw);
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString utf8 = decoder.decode(raw);
    if (!decoder.hasError()) return utf8;
    return QString::fromLocal8Bit(raw);
#else
    Q_UNUSED(preferUtf8);
    return QString::fromLocal8Bit(raw);
#endif
}

#ifdef Q_OS_WIN
// Rebuilds a cmd.exe /D /S /C command line with an explicitly resolved batch path, preserving
// the original tail arguments unmangled.
QString replaceCommandHead(const QString &trimmed, const QString &resolvedNative) {
    qsizetype i = 0;
    if (trimmed.startsWith(u'"')) {
        const qsizetype close = trimmed.indexOf(u'"', 1);
        i = close >= 0 ? close + 1 : trimmed.size();
    } else {
        while (i < trimmed.size() && !trimmed.at(i).isSpace()) ++i;
    }
    return u'"' + resolvedNative + u'"' + trimmed.mid(i);
}
#endif

} // namespace

// ---- OutputCollector ----

OutputCollector::OutputCollector(qsizetype headLimit, qsizetype tailLimit)
    : headLimit_(headLimit), tailLimit_(tailLimit) {}

void OutputCollector::append(const QByteArray &data) {
    total_ += data.size();
    const qsizetype toHead = qMin(headLimit_ - head_.size(), data.size());
    if (toHead > 0) head_.append(data.first(toHead));
    if (toHead < data.size()) {
        tail_.append(data.sliced(qMax<qsizetype>(toHead, 0)));
        if (tail_.size() > tailLimit_) tail_ = tail_.right(tailLimit_);
    }
}

QByteArray OutputCollector::text() const {
    if (!truncated()) return head_ + tail_;
    const qsizetype omitted = total_ - head_.size() - tail_.size();
    return head_ + "\n[… " + QByteArray::number(omitted) + " bytes omitted …]\n" + tail_;
}

// ---- LocalCommandRunner ----

struct LocalCommandRunner::Job {
    Done done;
    OutputCollector output;
    QElapsedTimer timer;
    bool timedOut{false};
    bool cancelled{false};
    bool utf8Output{false};
};

LocalCommandRunner::LocalCommandRunner(QObject *parent) : QObject(parent) {}

LocalCommandRunner::~LocalCommandRunner() {
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
        QProcess *process = it.key();
        process->disconnect(this);
        terminateTree(process->processId(), true);
        process->waitForFinished(1'000);
    }
}

LocalCommandRunner::Shell LocalCommandRunner::parseShell(const QString &name) {
    const QString lower = name.trimmed().toLower();
    if (lower == u"powershell" || lower == u"pwsh" || lower == u"ps") return Shell::PowerShell;
    if (lower == u"cmd" || lower == u"cmd.exe" || lower == u"command_prompt"
        || lower == u"command-prompt" || lower == u"batch") {
        return Shell::Cmd;
    }
    return Shell::Auto;
}

QString LocalCommandRunner::cmdProgram() {
#ifdef Q_OS_WIN
    const QString comspec = qEnvironmentVariable("COMSPEC");
    if (!comspec.isEmpty() && QFileInfo::exists(comspec)) return comspec;
    const QString sysRoot = QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot", u"C:/Windows"_s));
    const QString sysCmd = QDir::toNativeSeparators(sysRoot + u"/System32/cmd.exe"_s);
    if (QFileInfo::exists(sysCmd)) return sysCmd;
    return u"cmd.exe"_s;
#else
    return {};
#endif
}

QString LocalCommandRunner::powerShellProgram() {
#ifdef Q_OS_WIN
    const QString sysRoot = QDir::fromNativeSeparators(qEnvironmentVariable("SystemRoot", u"C:/Windows"_s));
    const QString winPs = QDir::toNativeSeparators(sysRoot + u"/System32/WindowsPowerShell/v1.0/powershell.exe"_s);
    if (QFileInfo::exists(winPs)) return winPs;
    if (const QString found = findProgram(u"powershell"_s); !found.isEmpty()) return found;
    if (const QString found = findProgram(u"pwsh"_s); !found.isEmpty()) return found;
    return u"powershell.exe"_s;
#else
    return findProgram(u"pwsh"_s);
#endif
}

bool LocalCommandRunner::isPowerShellCommand(const QString &command) {
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty()) return false;
    const QString first = trimmed.section(u' ', 0, 0, QString::SectionSkipEmpty).toLower();
    if (first == u"powershell" || first == u"powershell.exe" || first == u"pwsh" || first == u"pwsh.exe"
        || first == u"cmd" || first == u"cmd.exe") {
        return false;
    }
    static const QRegularExpression psCmdlet(
        u"(?:^|[|;]\\s*)(?:Get|Set|New|Remove|Invoke|Start|Stop|Restart|Test|Select|Where|ForEach|Format|Out|"
        "Write|Resolve|Measure|Sort|Group|Export|Import|ConvertTo|ConvertFrom|Enable|Disable|Add|Clear|Copy|"
        "Move|Rename|Join|Split|Push|Pop|Install|Uninstall|Update|Find|Show|Wait|Read|Compare)"
        "-[A-Za-z][A-Za-z0-9]*\\b"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (psCmdlet.match(trimmed).hasMatch()) return true;
    static const QRegularExpression psSyntax(
        u"\\$env:|\\$PSVersionTable\\b|\\$PSScriptRoot\\b|\\$HOME\\b|\\$\\(|"
        "\\[(?:System\\.|Environment|Math|IO\\.|Net\\.|Convert|Text\\.)|"
        "\\|\\s*[%?](?:\\s|\\{)"_s,
        QRegularExpression::CaseInsensitiveOption);
    return psSyntax.match(trimmed).hasMatch();
}

QString LocalCommandRunner::encodePowerShellCommand(const QString &script) {
    const QString full =
        u"try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8; "
        "[Console]::InputEncoding = [System.Text.Encoding]::UTF8 } catch {}; "
        "$OutputEncoding = [System.Text.Encoding]::UTF8;\n"_s
        + script;
    const QByteArray utf16(reinterpret_cast<const char *>(full.utf16()), int(full.size() * 2));
    return QString::fromLatin1(utf16.toBase64());
}

QStringList LocalCommandRunner::commandLine(const QString &command) {
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty()) return {};
#ifdef Q_OS_WIN
    if (needsShell(trimmed)) return {shellProgram(), u"/C"_s, trimmed};
#else
    if (needsShell(trimmed)) return {shellProgram(), u"-c"_s, trimmed};
#endif
    return QProcess::splitCommand(trimmed);
}

bool LocalCommandRunner::needsShell(const QString &command) {
#ifdef Q_OS_WIN
    static const QRegularExpression syntax(u"[|&<>()^%\\r\\n]"_s);
    static const QSet<QString> builtins{
        u"assoc"_s, u"break"_s, u"call"_s, u"cd"_s, u"chdir"_s, u"cls"_s, u"color"_s, u"copy"_s, u"date"_s,
        u"del"_s,   u"dir"_s,   u"echo"_s, u"endlocal"_s, u"erase"_s, u"exit"_s, u"for"_s, u"ftype"_s, u"goto"_s,
        u"if"_s,    u"md"_s,    u"mkdir"_s, u"mklink"_s, u"move"_s, u"path"_s, u"pause"_s, u"popd"_s, u"prompt"_s,
        u"pushd"_s, u"rd"_s,    u"rem"_s,  u"ren"_s, u"rename"_s, u"rmdir"_s, u"set"_s, u"setlocal"_s, u"shift"_s,
        u"start"_s, u"time"_s,  u"title"_s, u"type"_s, u"ver"_s, u"verify"_s, u"vol"_s,
    };
    if (syntax.match(command).hasMatch()) return true;
    const QString first = command.section(u' ', 0, 0, QString::SectionSkipEmpty).toLower();
    return builtins.contains(first);
#else
    static const QRegularExpression syntax(u"[|&;<>()$`\\\\*?\\[\\]{}~'\"#!]|^\\s*\\w+="_s);
    static const QSet<QString> builtins{
        u"cd"_s, u"export"_s, u"source"_s, u"."_s, u"alias"_s, u"unset"_s, u"set"_s, u"eval"_s, u"exec"_s,
        u"ulimit"_s, u"umask"_s, u"type"_s, u"command"_s, u"builtin"_s, u"declare"_s, u"read"_s, u"shopt"_s,
        u"history"_s, u"jobs"_s, u"wait"_s, u"trap"_s, u"let"_s, u"for"_s, u"while"_s, u"if"_s, u"case"_s,
        u"exit"_s, u"return"_s, u"pushd"_s, u"popd"_s, u"dirs"_s, u"hash"_s, u"times"_s, u"getopts"_s,
        u"readonly"_s, u"shift"_s, u"local"_s, u"function"_s, u"until"_s, u"select"_s,
    };
    if (syntax.match(command).hasMatch()) return true;
    return builtins.contains(command.section(u' ', 0, 0, QString::SectionSkipEmpty));
#endif
}

QProcessEnvironment LocalCommandRunner::environment() {
    QProcessEnvironment env = mergedSystemEnvironment();
    env.remove(u"QT_LOGGING_RULES"_s);
    const QString platform = env.value(u"QT_QPA_PLATFORM"_s);
    if (platform == u"offscreen" || platform == u"minimal") env.remove(u"QT_QPA_PLATFORM"_s);
    env.insert(u"PAGER"_s, u"cat"_s);
    env.insert(u"GIT_PAGER"_s, u"cat"_s);
    env.insert(u"NO_COLOR"_s, u"1"_s);
#ifndef Q_OS_WIN
    env.insert(u"MANPAGER"_s, u"cat"_s);
    env.insert(u"SYSTEMD_PAGER"_s, QString());
    env.insert(u"DEBIAN_FRONTEND"_s, u"noninteractive"_s);
#endif
    return env;
}

namespace {

// Configures `process` for `trimmed` + `shell`; returns an error on invalid input or missing shell.
Result<bool> configureShellCommand(QProcess &process, const QString &trimmed, LocalCommandRunner::Shell shell) {
    if (trimmed.isEmpty()) return Error{ErrorCode::InvalidArgument, u"The command is empty"_s};
#ifdef Q_OS_WIN
    LocalCommandRunner::Shell effective = shell;
    if (effective == LocalCommandRunner::Shell::Auto && LocalCommandRunner::isPowerShellCommand(trimmed)) {
        effective = LocalCommandRunner::Shell::PowerShell;
    }
    if (effective == LocalCommandRunner::Shell::PowerShell) {
        process.setProgram(LocalCommandRunner::powerShellProgram());
        process.setArguments({u"-NoLogo"_s, u"-NoProfile"_s, u"-NonInteractive"_s, u"-ExecutionPolicy"_s, u"Bypass"_s,
                              u"-EncodedCommand"_s, LocalCommandRunner::encodePowerShellCommand(trimmed)});
        return true;
    }
    if (effective == LocalCommandRunner::Shell::Cmd || LocalCommandRunner::needsShell(trimmed)) {
        process.setProgram(LocalCommandRunner::cmdProgram());
        process.setNativeArguments(u"/D /S /C \""_s + trimmed + u'"');
        return false;
    }
    const QStringList argv = QProcess::splitCommand(trimmed);
    if (argv.isEmpty()) return Error{ErrorCode::InvalidArgument, u"The command is empty"_s};
    const QString resolved = findProgram(argv.first());
    if (!resolved.isEmpty()
        && (resolved.endsWith(u".cmd"_s, Qt::CaseInsensitive)
            || resolved.endsWith(u".bat"_s, Qt::CaseInsensitive))) {
        process.setProgram(LocalCommandRunner::cmdProgram());
        process.setNativeArguments(
            u"/D /S /C \""_s + replaceCommandHead(trimmed, QDir::toNativeSeparators(resolved)) + u'"');
        return false;
    }
    process.setProgram(resolved.isEmpty() ? argv.first() : resolved);
    process.setArguments(argv.mid(1));
    return false;
#else
    if (shell == LocalCommandRunner::Shell::PowerShell) {
        const QString pwsh = LocalCommandRunner::powerShellProgram();
        if (pwsh.isEmpty()) {
            return Error{ErrorCode::NotSupported, u"PowerShell (pwsh) is not installed on this system"_s};
        }
        process.setProgram(pwsh);
        process.setArguments({u"-NoLogo"_s, u"-NoProfile"_s, u"-NonInteractive"_s, u"-EncodedCommand"_s,
                              LocalCommandRunner::encodePowerShellCommand(trimmed)});
        return true;
    }
    const QStringList argv = LocalCommandRunner::commandLine(trimmed);
    if (argv.isEmpty()) return Error{ErrorCode::InvalidArgument, u"The command is empty"_s};
    process.setProgram(argv.first());
    process.setArguments(argv.mid(1));
    return false;
#endif
}

} // namespace

void LocalCommandRunner::run(const QString &command, const QString &workingDirectory, int timeoutMs, Done done,
                             Shell shell) {
    const QString trimmed = command.trimmed();
    auto *process = new QProcess(this);
    const Result<bool> utf8 = configureShellCommand(*process, trimmed, shell);
    if (!utf8) {
        delete process;
        done(utf8.error());
        return;
    }
    auto job = std::make_shared<Job>();
    job->done = std::move(done);
    job->utf8Output = utf8.value();
    startJob(process, job, workingDirectory, timeoutMs, environment(), utf8.value());
}

void LocalCommandRunner::runProgram(const QString &program, const QStringList &arguments,
                                    const QString &workingDirectory, int timeoutMs,
                                    const QProcessEnvironment &env, Done done) {
    if (program.isEmpty()) {
        done(Error{ErrorCode::InvalidArgument, u"The command is empty"_s});
        return;
    }
    auto *process = new QProcess(this);
    process->setProgram(program);
    process->setArguments(arguments);
    auto job = std::make_shared<Job>();
    job->done = std::move(done);
    startJob(process, job, workingDirectory, timeoutMs, env, false);
}

void LocalCommandRunner::startJob(QProcess *process, const std::shared_ptr<Job> &job,
                                  const QString &workingDirectory, int timeoutMs,
                                  const QProcessEnvironment &env, bool utf8Output) {
    job->utf8Output = utf8Output;
    job->timer.start();
    jobs_.insert(process, job);

    process->setProcessChannelMode(QProcess::MergedChannels);
    process->setProcessEnvironment(env);
    process->setWorkingDirectory(workingDirectory.isEmpty() ? QDir::homePath() : workingDirectory);
    process->setStandardInputFile(QProcess::nullDevice());  // nothing may wait for keyboard input
    process::configureChild(*process);

    connect(process, &QProcess::readyReadStandardOutput, this, [process, job] {
        job->output.append(process->readAllStandardOutput());
    });
    connect(process, &QProcess::finished, this, [this, process, job](int exitCode, QProcess::ExitStatus status) {
        job->output.append(process->readAllStandardOutput());
        if (job->cancelled) {
            finish(process, Error{ErrorCode::Cancelled, u"Cancelled"_s});
            return;
        }
        finish(process, CommandOutput{exitCode, status == QProcess::CrashExit, job->timedOut,
                                      decodeProcessOutput(job->output.text(), job->utf8Output),
                                      job->timer.elapsed()});
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;  // the other errors are followed by finished()
        finish(process, Error{ErrorCode::NotFound,
                              u"Cannot start \"%1\": %2"_s.arg(process->program(), process->errorString())});
    });

    auto *timeout = new QTimer(process);
    timeout->setSingleShot(true);
    connect(timeout, &QTimer::timeout, process, [process, job] {
        job->timedOut = true;
        terminateTree(process->processId(), false);
        QTimer::singleShot(kKillGraceMs, process, [process] { terminateTree(process->processId(), true); });
    });
    timeout->start(timeoutMs);

    process->start();
}

Result<qint64> LocalCommandRunner::startDetached(const QString &command, const QString &workingDirectory, Shell shell) {
    QProcess process;
    const Result<bool> configured = configureShellCommand(process, command.trimmed(), shell);
    if (!configured) return configured.error();
    process.setWorkingDirectory(workingDirectory.isEmpty() ? QDir::homePath() : workingDirectory);
    process.setProcessEnvironment(environment());
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    process.setStandardErrorFile(QProcess::nullDevice());
    process::configureDetached(process);
    qint64 pid = 0;
    if (!process.startDetached(&pid)) {
        return Error{ErrorCode::NotFound, u"Cannot start \"%1\": %2"_s.arg(process.program(), process.errorString())};
    }
    return pid;
}

void LocalCommandRunner::cancelAll() {
    for (auto it = jobs_.begin(); it != jobs_.end(); ++it) {
        QProcess *process = it.key();
        it.value()->cancelled = true;
        terminateTree(process->processId(), false);
        QTimer::singleShot(kKillGraceMs, process, [process] { terminateTree(process->processId(), true); });
    }
}

void LocalCommandRunner::finish(QProcess *process, Result<CommandOutput> result) {
    const std::shared_ptr<Job> job = jobs_.take(process);
    if (!job) return;  // already reported
    process->deleteLater();
    qCDebug(lcApp) << "command finished" << process->program() << "ok:" << result.isOk();
    job->done(std::move(result));
}

} // namespace nexa
