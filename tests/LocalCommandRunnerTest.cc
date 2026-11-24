#include "system/commands/LocalCommandRunner.h"

#include "QtStringMakers.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

#include "core/ProcessUtils.h"
#include <optional>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

std::optional<Result<CommandOutput>> runAndWait(LocalCommandRunner &runner, const QString &command, int timeoutMs = 10'000,
                                                const std::function<void()> &afterStart = {}) {
    std::optional<Result<CommandOutput>> outcome;
    runner.run(command, {}, timeoutMs, [&outcome](Result<CommandOutput> result) { outcome = std::move(result); });
    if (afterStart) afterStart();
    if (!QTest::qWaitFor([&outcome] { return outcome.has_value(); }, 15'000)) return std::nullopt;
    return outcome;
}

#ifndef Q_OS_WIN
bool processAlive(qint64 pid) {
    return process::isAlive(pid);
}
#endif

} // namespace

TEST_CASE("OutputCollector keeps the head and tail of long output") {
    OutputCollector collector(4, 4);
    collector.append("abc");
    CHECK(collector.text() == "abc");
    collector.append("defghijkl");
    collector.append("mn");
    CHECK(collector.totalBytes() == 14);
    CHECK(collector.truncated());
    CHECK(collector.text() == "abcd\n[… 6 bytes omitted …]\nklmn");
}

TEST_CASE("LocalCommandRunner decides when a shell is needed") {
#ifdef Q_OS_WIN
    CHECK_FALSE(LocalCommandRunner::needsShell(u"whoami /all"_s));
    CHECK(LocalCommandRunner::needsShell(u"dir | findstr /i foo"_s));
    CHECK(LocalCommandRunner::needsShell(u"echo %USERPROFILE%"_s));
    CHECK(LocalCommandRunner::needsShell(u"cd C:\\Windows"_s));
    CHECK(LocalCommandRunner::commandLine(u"whoami /all"_s) == QStringList{u"whoami"_s, u"/all"_s});
    CHECK(LocalCommandRunner::commandLine(u"echo a | findstr a"_s).at(1) == u"/C"_s);
#else
    CHECK_FALSE(LocalCommandRunner::needsShell(u"ls -la /tmp"_s));
    CHECK(LocalCommandRunner::needsShell(u"ls | wc -l"_s));
    CHECK(LocalCommandRunner::needsShell(u"echo $HOME"_s));
    CHECK(LocalCommandRunner::needsShell(u"cat ~/notes.txt"_s));
    CHECK(LocalCommandRunner::needsShell(u"cd /tmp"_s));
    CHECK(LocalCommandRunner::needsShell(u"FOO=1 env"_s));
    CHECK(LocalCommandRunner::commandLine(u"ls -la"_s) == QStringList{u"ls"_s, u"-la"_s});
    CHECK(LocalCommandRunner::commandLine(u"echo a | tr a b"_s).at(1) == u"-c"_s);
#endif
}

TEST_CASE("LocalCommandRunner returns output and exit codes") {
    LocalCommandRunner runner;
#ifdef Q_OS_WIN
    const auto echoed = runAndWait(runner, u"echo hello&&echo oops>&2"_s);
    REQUIRE(echoed.has_value());
    REQUIRE(echoed->isOk());
    CHECK(echoed->value().exitCode == 0);
    const QString normalized = echoed->value().output.trimmed().replace(u"\r\n"_s, u"\n"_s);
    CHECK(normalized == u"hello\noops"_s);
#else
    const auto echoed = runAndWait(runner, u"echo hello && echo oops >&2"_s);
    REQUIRE(echoed.has_value());
    REQUIRE(echoed->isOk());
    CHECK(echoed->value().exitCode == 0);
    CHECK(echoed->value().output == u"hello\noops\n"_s);
#endif

    const auto failed = runAndWait(runner, u"exit 3"_s);
    REQUIRE(failed.has_value());
    REQUIRE(failed->isOk());
    CHECK(failed->value().exitCode == 3);
}

TEST_CASE("LocalCommandRunner reports programs that do not exist") {
    LocalCommandRunner runner;
    const auto missing = runAndWait(runner, u"definitely-not-a-program-xyz --flag"_s);
    REQUIRE(missing.has_value());
    REQUIRE_FALSE(missing->isOk());
    CHECK(missing->error().code == ErrorCode::NotFound);
}

#ifndef Q_OS_WIN
TEST_CASE("LocalCommandRunner kills the whole process group on timeout") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString pidFile = dir.filePath(u"child.pid"_s);
    LocalCommandRunner runner;
    // The background `sleep` is a grandchild: only a process-group kill reaches it.
    const auto outcome = runAndWait(runner, u"sleep 30 & echo $! > '%1'; wait"_s.arg(pidFile), 400);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->isOk());
    CHECK(outcome->value().timedOut);
    CHECK(outcome->value().elapsedMs < 5'000);

    QFile file(pidFile);
    REQUIRE(file.open(QIODevice::ReadOnly));
    const qint64 grandchild = file.readAll().trimmed().toLongLong();
    REQUIRE(grandchild > 0);
    CHECK(QTest::qWaitFor([grandchild] { return !processAlive(grandchild); }, 3'000));
}

TEST_CASE("A detached command outlives the start that launched it") {
    // startDetached forks twice and the middle process exits at once: a parent-death signal set in
    // the child would kill the program the moment it starts (every "open <app>" did).
    LocalCommandRunner runner;
    const Result<qint64> started = runner.startDetached(u"sleep 5"_s, {});
    REQUIRE(started.isOk());
    const qint64 pid = started.value();
    REQUIRE(pid > 0);
    QTest::qWait(700);
    CHECK(processAlive(pid));
    process::killTree(pid);
}
#endif

TEST_CASE("LocalCommandRunner::cancelAll reports Cancelled") {
    LocalCommandRunner runner;
#ifdef Q_OS_WIN
    const QString longCmd = u"ping -n 30 127.0.0.1"_s;
#else
    const QString longCmd = u"sleep 30"_s;
#endif
    const auto outcome = runAndWait(runner, longCmd, 60'000, [&runner] {
        QTimer::singleShot(100, &runner, [&runner] { runner.cancelAll(); });
    });
    REQUIRE(outcome.has_value());
    REQUIRE_FALSE(outcome->isOk());
    CHECK(outcome->error().code == ErrorCode::Cancelled);
    CHECK(runner.runningCount() == 0);
}

TEST_CASE("LocalCommandRunner gives commands no stdin and no pager") {
    LocalCommandRunner runner;
#ifdef Q_OS_WIN
    const auto outcome = runAndWait(runner, u"echo pager=%PAGER%"_s);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->isOk());
    CHECK(outcome->value().output.trimmed() == u"pager=cat"_s);
#else
    const auto outcome = runAndWait(runner, u"cat; echo \"pager=$PAGER\""_s);
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->isOk());
    CHECK(outcome->value().output == u"pager=cat\n"_s);
#endif
}

TEST_CASE("LocalCommandRunner detects PowerShell commands and parses shell names") {
    CHECK(LocalCommandRunner::parseShell(u"powershell"_s) == LocalCommandRunner::Shell::PowerShell);
    CHECK(LocalCommandRunner::parseShell(u"PWSH"_s) == LocalCommandRunner::Shell::PowerShell);
    CHECK(LocalCommandRunner::parseShell(u"cmd"_s) == LocalCommandRunner::Shell::Cmd);
    CHECK(LocalCommandRunner::parseShell(u"Command_Prompt"_s) == LocalCommandRunner::Shell::Cmd);
    CHECK(LocalCommandRunner::parseShell(u""_s) == LocalCommandRunner::Shell::Auto);

    CHECK(LocalCommandRunner::isPowerShellCommand(u"Get-Process"_s));
    CHECK(LocalCommandRunner::isPowerShellCommand(u"Get-ChildItem | Select-Object -First 5"_s));
    CHECK(LocalCommandRunner::isPowerShellCommand(u"$PSVersionTable.PSVersion"_s));
    CHECK(LocalCommandRunner::isPowerShellCommand(u"$env:USERPROFILE"_s));
    CHECK(LocalCommandRunner::isPowerShellCommand(u"Write-Output \"hello\""_s));
    CHECK_FALSE(LocalCommandRunner::isPowerShellCommand(u"dir"_s));
    CHECK_FALSE(LocalCommandRunner::isPowerShellCommand(u"whoami /all"_s));
    CHECK_FALSE(LocalCommandRunner::isPowerShellCommand(u"echo %USERPROFILE%"_s));
    CHECK_FALSE(LocalCommandRunner::isPowerShellCommand(u"powershell -NoProfile -Command Get-Date"_s));

    const QString encoded = LocalCommandRunner::encodePowerShellCommand(u"Get-Date"_s);
    const QByteArray raw = QByteArray::fromBase64(encoded.toLatin1());
    REQUIRE(raw.size() % 2 == 0);
    const QString decoded = QString::fromUtf16(reinterpret_cast<const char16_t *>(raw.constData()), int(raw.size() / 2));
    CHECK(decoded.contains(u"OutputEncoding"_s));
    CHECK(decoded.endsWith(u"Get-Date"_s));
}

#ifdef Q_OS_WIN
TEST_CASE("Windows LocalCommandRunner handles quoted CMD arguments, .cmd scripts, and PowerShell when present") {
    LocalCommandRunner runner;

    // Native CMD quoting (QProcess::setNativeArguments) must preserve double-quoted tokens with spaces.
    const auto quoted = runAndWait(runner, u"echo \"hello world\""_s, 10'000);
    REQUIRE(quoted.has_value());
    REQUIRE(quoted->isOk());
    CHECK(quoted->value().output.trimmed() == u"\"hello world\""_s);

    // Explicit Shell::Cmd execution.
    std::optional<Result<CommandOutput>> explicitCmd;
    runner.run(u"ver"_s, {}, 10'000,
               [&explicitCmd](Result<CommandOutput> r) { explicitCmd = std::move(r); },
               LocalCommandRunner::Shell::Cmd);
    REQUIRE(QTest::qWaitFor([&explicitCmd] { return explicitCmd.has_value(); }, 15'000));
    REQUIRE(explicitCmd->isOk());
    CHECK(explicitCmd->value().exitCode == 0);

    // Direct .cmd script invocation under Shell::Auto must route through cmd.exe rather than failing CreateProcessW.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString scriptPath = QDir::toNativeSeparators(dir.filePath(u"hello tool.cmd"_s));
    {
        QFile f(scriptPath);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("@echo off\r\necho batch-arg=%~1\r\n");
    }
    const auto batch = runAndWait(runner, u"\"%1\" ok-value"_s.arg(scriptPath));
    REQUIRE(batch.has_value());
    REQUIRE(batch->isOk());
    CHECK(batch->value().exitCode == 0);
    CHECK(batch->value().output.trimmed() == u"batch-arg=ok-value"_s);

    if (QFileInfo::exists(LocalCommandRunner::powerShellProgram())) {
        // Wine provides a no-op powershell.exe stub that exits 0 with empty stdout; only assert live
        // PowerShell output when powershell.exe actually runs commands.
        std::optional<Result<CommandOutput>> probe;
        runner.run(u"Write-Output ok"_s, {}, 10'000,
                   [&probe](Result<CommandOutput> r) { probe = std::move(r); },
                   LocalCommandRunner::Shell::PowerShell);
        REQUIRE(QTest::qWaitFor([&probe] { return probe.has_value(); }, 15'000));
        if (probe->isOk() && probe->value().output.trimmed() == u"ok"_s) {
            std::optional<Result<CommandOutput>> ps;
            runner.run(u"Write-Output ('ps-' + (2 + 3))"_s, {}, 15'000,
                       [&ps](Result<CommandOutput> r) { ps = std::move(r); },
                       LocalCommandRunner::Shell::PowerShell);
            REQUIRE(QTest::qWaitFor([&ps] { return ps.has_value(); }, 20'000));
            REQUIRE(ps->isOk());
            CHECK(ps->value().output.trimmed() == u"ps-5"_s);
        }
    }
}
#endif
