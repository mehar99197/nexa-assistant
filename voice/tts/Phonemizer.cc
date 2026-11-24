#include "voice/tts/Phonemizer.h"

#include "core/ProcessUtils.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLibrary>
#include <QProcess>
#include <QProcessEnvironment>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mutex>
#endif

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr int kTimeoutMs = 20'000;
#ifdef Q_OS_WIN
const QString kInstall = u"download the speech models in Settings → Voice or reinstall Nexa Assistant"_s;

// piper_windows_amd64.zip ships espeak-ng.dll + espeak-ng-data (without piper_phonemize.exe).
// Calling espeak_TextToPhonemesWithTerminator directly produces the exact same IPA + clause tokens.
Result<QStringList> tokensViaEspeakDll(const QString &piperDir, const QString &line) {
    using InitFn = int (*)(int output, int buflength, const char *path, int options);
    using SetVoiceFn = int (*)(const char *name);
    using PhonemesFn = const char *(*)(const void **textptr, int textmode, int phonememode, int *terminator);

    static std::mutex mutex;
    static QLibrary library;
    static QString loadedFrom;
    static InitFn initFn = nullptr;
    static SetVoiceFn setVoiceFn = nullptr;
    static PhonemesFn phonemesFn = nullptr;

    std::lock_guard<std::mutex> lock(mutex);
    const QString dllPath = piperDir + u"/espeak-ng.dll"_s;
    if (!library.isLoaded() || loadedFrom != dllPath) {
        if (library.isLoaded()) library.unload();
        initFn = nullptr;
        setVoiceFn = nullptr;
        phonemesFn = nullptr;
        const QString nativeDir = QDir::toNativeSeparators(QFileInfo(dllPath).absolutePath());
        ::SetDllDirectoryW(reinterpret_cast<LPCWSTR>(nativeDir.utf16()));
        library.setFileName(dllPath);
        const bool ok = library.load();
        ::SetDllDirectoryW(nullptr);
        if (!ok) {
            return Error{ErrorCode::NotFound,
                         u"Cannot load Piper's phonemizer (%1): %2"_s.arg(QDir::toNativeSeparators(dllPath),
                                                                          library.errorString())};
        }
        initFn = reinterpret_cast<InitFn>(library.resolve("espeak_Initialize"));
        setVoiceFn = reinterpret_cast<SetVoiceFn>(library.resolve("espeak_SetVoiceByName"));
        phonemesFn = reinterpret_cast<PhonemesFn>(library.resolve("espeak_TextToPhonemesWithTerminator"));
        if (!initFn || !setVoiceFn || !phonemesFn) {
            library.unload();
            return Error{ErrorCode::NotSupported, u"espeak-ng.dll is missing expected phoneme functions."_s};
        }
        const QByteArray dataPath = QDir::toNativeSeparators(piperDir + u"/espeak-ng-data"_s).toUtf8();
        constexpr int kAudioOutputSynchronous = 0x02;
        if (initFn(kAudioOutputSynchronous, 0, dataPath.constData(), 0) <= 0) {
            library.unload();
            return Error{ErrorCode::Io, u"Failed to initialise espeak-ng phonemizer data."_s};
        }
        loadedFrom = dllPath;
    }

    if (setVoiceFn("en-us") != 0) {
        return Error{ErrorCode::Io, u"Cannot select the en-us voice in espeak-ng."_s};
    }

    const QByteArray utf8 = line.toUtf8();
    const void *cursor = utf8.constData();
    QStringList tokens;
    constexpr int kCharsUtf8 = 1;
    constexpr int kPhonemesIpa = 0x02;
    while (cursor != nullptr) {
        int terminator = 0;
        const char *ipaRaw = phonemesFn(&cursor, kCharsUtf8, kPhonemesIpa, &terminator);
        const QString ipa = ipaRaw ? QString::fromUtf8(ipaRaw) : QString();
        Phonemizer::appendClauseTokens(tokens, ipa, terminator);
    }
    if (tokens.isEmpty()) {
        return Error{ErrorCode::Parse, u"Piper's phonemizer found no sounds in the words."_s};
    }
    return tokens;
}
#else
const QString kInstall = u"run scripts/download-piper.sh"_s;
#endif

} // namespace

Phonemizer::Phonemizer(QString piperDir) : piperDir_(std::move(piperDir)) {}

QString Phonemizer::binary(const QString &piperDir) {
#ifdef Q_OS_WIN
    return piperDir + u"/piper_phonemize.exe"_s;
#else
    return piperDir + u"/piper_phonemize"_s;
#endif
}

bool Phonemizer::available() const {
    if (!QFileInfo(piperDir_ + u"/espeak-ng-data"_s).isDir()) return false;
#ifdef Q_OS_WIN
    return QFileInfo(binary(piperDir_)).isExecutable() || QFileInfo::exists(piperDir_ + u"/espeak-ng.dll"_s);
#else
    return QFileInfo(binary(piperDir_)).isExecutable();
#endif
}

QString Phonemizer::problem() const {
    if (available()) return {};
    return u"Piper's phonemizer is not installed (it turns words into sounds for your voice) — %1."_s.arg(kInstall);
}

void Phonemizer::appendClauseTokens(QStringList &out, const QString &ipa, int terminator) {
    for (const uint cp : ipa.toUcs4()) {
        const char32_t ch = static_cast<char32_t>(cp);
        out.append(QString::fromUcs4(&ch, 1));
    }
    const int clause = terminator & 0x000FFFFF;
    switch (clause) {
    case 0x00080028: out.append(u"."_s); break;
    case 0x00082028: out.append(u"?"_s); break;
    case 0x0008302d: out.append(u"!"_s); break;
    case 0x00041014:
        out.append(u","_s);
        out.append(u" "_s);
        break;
    case 0x0004001e:
        out.append(u":"_s);
        out.append(u" "_s);
        break;
    case 0x0004101e:
        out.append(u";"_s);
        out.append(u" "_s);
        break;
    default: break;
    }
}

Result<QStringList> Phonemizer::tokens(const QString &text) const {
    if (!available()) return Error{ErrorCode::NotFound, problem()};
    const QString line = text.simplified();
    if (line.isEmpty()) return Error{ErrorCode::InvalidArgument, u"Nothing to say."_s};
#ifdef Q_OS_WIN
    if (!QFileInfo(binary(piperDir_)).isExecutable()) return tokensViaEspeakDll(piperDir_, line);
#endif
    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_WIN
    const QString pathEnv = environment.value(u"PATH"_s);
    environment.insert(u"PATH"_s, pathEnv.isEmpty() ? piperDir_ : piperDir_ + QDir::listSeparator() + pathEnv);
#else
    const QString libraries = environment.value(u"LD_LIBRARY_PATH"_s);
    environment.insert(u"LD_LIBRARY_PATH"_s, libraries.isEmpty() ? piperDir_ : piperDir_ + u':' + libraries);
#endif
    process.setProcessEnvironment(environment);
    process::configureChild(process);
    process.setProgram(binary(piperDir_));
    process.setArguments({u"-l"_s, u"en-us"_s, u"--espeak-data"_s, piperDir_ + u"/espeak-ng-data"_s});
    process.start();
    if (!process.waitForStarted(5'000)) {
        return Error{ErrorCode::NotFound, u"Cannot start Piper's phonemizer: %1"_s.arg(process.errorString())};
    }
    process.write(line.toUtf8() + '\n');
    process.closeWriteChannel();
    if (!process.waitForFinished(kTimeoutMs)) {
        process.kill();
        return Error{ErrorCode::Timeout, u"Piper's phonemizer did not answer within %1 s."_s.arg(kTimeoutMs / 1000)};
    }
    const QByteArray output = process.readAllStandardOutput();
    const qsizetype newline = output.indexOf('\n');
    return parse(newline < 0 ? output : output.left(newline));
}

Result<QStringList> Phonemizer::parse(const QByteArray &jsonLine) {
    const QJsonDocument document = QJsonDocument::fromJson(jsonLine.trimmed());
    if (!document.isObject()) return Error{ErrorCode::Parse, u"Piper's phonemizer answered something that is not JSON."_s};
    const QJsonValue phonemes = document.object().value(u"phonemes"_s);
    if (!phonemes.isArray()) return Error{ErrorCode::Parse, u"Piper's phonemizer listed no phonemes."_s};
    QStringList tokens;
    for (const QJsonValue &value : phonemes.toArray()) {
        const QString token = value.toString();
        if (!token.isEmpty()) tokens.append(token);
    }
    if (tokens.isEmpty()) return Error{ErrorCode::Parse, u"Piper's phonemizer found no sounds in the words."_s};
    return tokens;
}

} // namespace nexa
