#include "core/ai/ProgramLookup.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QStandardPaths>
#include <QVersionNumber>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <string>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// npm's `prefix=` in ~/.npmrc (where `npm install -g` puts programs for this user), with ~ and ${HOME} expanded.
QString npmPrefix(const QString &home) {
    QFile file(home + u"/.npmrc"_s);
    if (!file.open(QIODevice::ReadOnly)) return {};
    for (const QByteArray &raw : file.readAll().split('\n')) {
        const QString line = QString::fromUtf8(raw).trimmed();
        if (!line.startsWith(u"prefix"_s)) continue;
        const qsizetype equals = line.indexOf(u'=');
        if (equals < 0 || line.left(equals).trimmed() != u"prefix"_s) continue;
        QString prefix = line.mid(equals + 1).trimmed();
        if (prefix.size() >= 2 && (prefix.startsWith(u'"') || prefix.startsWith(u'\''))) prefix = prefix.mid(1, prefix.size() - 2);
        prefix.replace(u"${HOME}"_s, home);
        prefix.replace(u"$HOME"_s, home);
        if (prefix.startsWith(u"~/"_s)) prefix = home + prefix.mid(1);
        return QDir::isAbsolutePath(prefix) ? QDir::cleanPath(prefix) : QString();
    }
    return {};
}

#ifdef Q_OS_WIN
QString stripQuotes(QString value) {
    value = value.trimmed();
    if (value.size() >= 2 &&
        ((value.startsWith(u'"') && value.endsWith(u'"')) || (value.startsWith(u'\'') && value.endsWith(u'\'')))) {
        value = value.mid(1, value.size() - 2).trimmed();
    }
    return value;
}

QString expandWindowsEnv(const QString &value) {
    if (!value.contains(u'%')) return value;
    const std::wstring src = value.toStdWString();
    const DWORD needed = ::ExpandEnvironmentStringsW(src.c_str(), nullptr, 0);
    if (needed == 0) return value;
    std::wstring buf(needed, L'\0');
    const DWORD written = ::ExpandEnvironmentStringsW(src.c_str(), buf.data(), needed);
    if (written == 0 || written > needed) return value;
    size_t len = written;
    while (len > 0 && buf[len - 1] == L'\0') --len;
    return QString::fromWCharArray(buf.c_str(), int(len));
}

QString readRegistryString(HKEY root, const wchar_t *subKey, const wchar_t *valueName) {
    HKEY key = nullptr;
    if (::RegOpenKeyExW(root, subKey, 0, KEY_READ, &key) != ERROR_SUCCESS || !key) return {};
    DWORD type = 0;
    DWORD bytes = 0;
    const LONG first = ::RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &bytes);
    if (first != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) {
        ::RegCloseKey(key);
        return {};
    }
    std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
    DWORD bufBytes = DWORD(buf.size() * sizeof(wchar_t));
    const LONG second =
        ::RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &bufBytes);
    ::RegCloseKey(key);
    if (second != ERROR_SUCCESS) return {};
    size_t len = bufBytes / sizeof(wchar_t);
    while (len > 0 && buf[len - 1] == L'\0') --len;
    return expandWindowsEnv(QString::fromWCharArray(buf.c_str(), int(len)));
}

QStringList registryPathDirs() {
    QStringList dirs;
    const QString userPath = readRegistryString(HKEY_CURRENT_USER, L"Environment", L"Path");
    const QString sysPath = readRegistryString(
        HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment", L"Path");
    for (const QString &rawPath : {userPath, sysPath}) {
        for (const QString &part : rawPath.split(u';', Qt::SkipEmptyParts)) {
            const QString entry = QDir::cleanPath(QDir::fromNativeSeparators(stripQuotes(expandWindowsEnv(part))));
            if (!entry.isEmpty() && QDir::isAbsolutePath(entry)) dirs.append(entry);
        }
    }
    dirs.removeDuplicates();
    return dirs;
}

QStringList windowsAppSubdirs(const QString &root) {
    QStringList out;
    if (root.isEmpty()) return out;
    const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(root));
    const QDir base(cleaned);
    if (!base.exists()) return out;
    for (const QString &child : base.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString app = cleaned + u'/' + child;
        out.append(app);
        const QString bin = app + u"/bin"_s;
        if (QFileInfo::exists(bin)) out.append(bin);
        const QString resBin = app + u"/resources/app/bin"_s;
        if (QFileInfo::exists(resBin)) out.append(resBin);
    }
    return out;
}
#endif

constexpr qint64 kProgramCacheTtlMs = 15'000;

struct ProgramCacheEntry {
    QString path;
    QString envKey;
    QElapsedTimer age;
};

struct SearchDirsCacheEntry {
    QStringList dirs;
    QElapsedTimer age;
};

QMutex &lookupCacheMutex() {
    static QMutex mutex;
    return mutex;
}

QHash<QString, ProgramCacheEntry> &programCache() {
    static QHash<QString, ProgramCacheEntry> cache;
    return cache;
}

QHash<QString, SearchDirsCacheEntry> &searchDirsCache() {
    static QHash<QString, SearchDirsCacheEntry> cache;
    return cache;
}

} // namespace

QStringList programSearchDirs(const QString &home) {
    QStringList dirs{home + u"/.local/bin"_s, home + u"/.opencode/bin"_s, home + u"/.npm-global/bin"_s,
                     home + u"/.cargo/bin"_s};
    if (const QString prefix = npmPrefix(home); !prefix.isEmpty()) {
#ifdef Q_OS_WIN
        dirs.append(prefix);
#endif
        dirs.append(prefix + u"/bin"_s);
    }
#ifdef Q_OS_WIN
    dirs.append(registryPathDirs());
    const QString appData = QDir::fromNativeSeparators(qEnvironmentVariable("APPDATA"));
    if (!appData.isEmpty()) dirs.append(QDir::cleanPath(appData + u"/npm"_s));
    dirs.append(home + u"/AppData/Roaming/npm"_s);

    const QString localAppData = QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA"));
    const QString programsEnv = !localAppData.isEmpty() ? QDir::cleanPath(localAppData + u"/Programs"_s) : QString();
    const QString programsHome = QDir::cleanPath(home + u"/AppData/Local/Programs"_s);
    if (!programsEnv.isEmpty()) {
        dirs.append(programsEnv);
        dirs.append(windowsAppSubdirs(programsEnv));
    }
    dirs.append(programsHome);
    dirs.append(windowsAppSubdirs(programsHome));

    const QString userProfile = QDir::fromNativeSeparators(qEnvironmentVariable("USERPROFILE"));
    const QString winHome = userProfile.isEmpty() ? home : QDir::cleanPath(userProfile);
    if (winHome != home) {
        dirs.append({winHome + u"/.local/bin"_s, winHome + u"/.opencode/bin"_s, winHome + u"/.cargo/bin"_s});
    }
    dirs.append({winHome + u"/.antigravity/bin"_s, winHome + u"/.gemini/antigravity/bin"_s,
                 winHome + u"/.gemini/bin"_s, winHome + u"/scoop/shims"_s});
    if (!localAppData.isEmpty()) {
        dirs.append({QDir::cleanPath(localAppData + u"/antigravity/bin"_s),
                     QDir::cleanPath(localAppData + u"/opencode/bin"_s),
                     QDir::cleanPath(localAppData + u"/AnthropicClaude"_s),
                     QDir::cleanPath(localAppData + u"/Microsoft/WinGet/Links"_s),
                     QDir::cleanPath(localAppData + u"/pnpm"_s),
                     QDir::cleanPath(localAppData + u"/Yarn/bin"_s)});
    }
    if (const QString pnpmHome = QDir::fromNativeSeparators(qEnvironmentVariable("PNPM_HOME")); !pnpmHome.isEmpty()) {
        dirs.append(QDir::cleanPath(pnpmHome));
    }
    if (const QString programData = QDir::fromNativeSeparators(qEnvironmentVariable("ProgramData"));
        !programData.isEmpty()) {
        dirs.append(QDir::cleanPath(programData + u"/chocolatey/bin"_s));
    }
    if (const QString fnmPath = QDir::fromNativeSeparators(qEnvironmentVariable("FNM_MULTISHELL_PATH")); !fnmPath.isEmpty()) {
        dirs.append(QDir::cleanPath(fnmPath));
    }
    if (const QString nvmSymlink = QDir::fromNativeSeparators(qEnvironmentVariable("NVM_SYMLINK")); !nvmSymlink.isEmpty()) {
        dirs.append(QDir::cleanPath(nvmSymlink));
    }
    if (const QString nvmHome = QDir::fromNativeSeparators(qEnvironmentVariable("NVM_HOME")); !nvmHome.isEmpty()) {
        dirs.append(QDir::cleanPath(nvmHome));
    }
    if (const QString progFiles = QDir::fromNativeSeparators(qEnvironmentVariable("ProgramFiles")); !progFiles.isEmpty()) {
        dirs.append({QDir::cleanPath(progFiles + u"/Antigravity/bin"_s),
                     QDir::cleanPath(progFiles + u"/Google/Antigravity/bin"_s),
                     QDir::cleanPath(progFiles + u"/nodejs"_s)});
    }
    if (const QString progFiles86 = QDir::fromNativeSeparators(qEnvironmentVariable("ProgramFiles(x86)"));
        !progFiles86.isEmpty()) {
        dirs.append(QDir::cleanPath(progFiles86 + u"/nodejs"_s));
    }
#endif

    QStringList nodes = QDir(home + u"/.nvm/versions/node"_s).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    std::sort(nodes.begin(), nodes.end(), [](const QString &a, const QString &b) {
        return QVersionNumber::fromString(a.mid(a.startsWith(u'v') ? 1 : 0))
               > QVersionNumber::fromString(b.mid(b.startsWith(u'v') ? 1 : 0));
    });
    for (const QString &node : nodes) dirs.append(home + u"/.nvm/versions/node/"_s + node + u"/bin"_s);

    dirs.append({home + u"/.volta/bin"_s, home + u"/.bun/bin"_s});
#ifndef Q_OS_WIN
    dirs.append(u"/usr/local/bin"_s);
#endif
    dirs.removeDuplicates();
    return dirs;
}

QString findProgramIn(const QString &name, const QStringList &dirs) {
    if (dirs.isEmpty() || name.isEmpty()) return {};
#ifdef Q_OS_WIN
    static const QStringList kWinExts{u".exe"_s, u".cmd"_s, u".bat"_s, u".com"_s};
    const QString lower = name.toLower();
    const bool hasWinExt = std::any_of(kWinExts.cbegin(), kWinExts.cend(),
                                       [&lower](const QString &ext) { return lower.endsWith(ext); });
    for (const QString &rawDir : dirs) {
        if (rawDir.isEmpty()) continue;
        const QDir dir(rawDir);
        if (hasWinExt) {
            const QFileInfo candidate(dir.filePath(name));
            if (candidate.isFile()) return candidate.absoluteFilePath();
        } else {
            for (const QString &ext : kWinExts) {
                const QFileInfo candidate(dir.filePath(name + ext));
                if (candidate.isFile()) return candidate.absoluteFilePath();
            }
        }
    }
#endif
    return QStandardPaths::findExecutable(name, dirs);
}

QString findProgram(const QString &name, const QString &configured) {
    QString explicitPath = configured.trimmed();
    if (!explicitPath.isEmpty()) {
        if (explicitPath.size() >= 2 &&
            ((explicitPath.startsWith(u'"') && explicitPath.endsWith(u'"')) ||
             (explicitPath.startsWith(u'\'') && explicitPath.endsWith(u'\'')))) {
            explicitPath = explicitPath.mid(1, explicitPath.size() - 2).trimmed();
        }
        const QFileInfo file(explicitPath);
        if (file.isFile() && file.isExecutable()) return file.absoluteFilePath();
#ifdef Q_OS_WIN
        static const QStringList kWinExts{u".exe"_s, u".cmd"_s, u".bat"_s, u".com"_s};
        const QString lower = explicitPath.toLower();
        const bool hasWinExt = std::any_of(kWinExts.cbegin(), kWinExts.cend(),
                                           [&lower](const QString &ext) { return lower.endsWith(ext); });
        if (hasWinExt && file.isFile()) return file.absoluteFilePath();
        if (!hasWinExt) {
            for (const QString &ext : kWinExts) {
                const QFileInfo withExt(explicitPath + ext);
                if (withExt.isFile()) return withExt.absoluteFilePath();
            }
        }
#endif
        return {};
    }
    const QString home = QDir::homePath();
    const QString envKey = qEnvironmentVariable("PATH") + u'\n' + home;
    {
        QMutexLocker lock(&lookupCacheMutex());
        const auto it = programCache().constFind(name);
        if (it != programCache().cend() && it->envKey == envKey && it->age.elapsed() < kProgramCacheTtlMs) {
            if (it->path.isEmpty() || QFileInfo::exists(it->path)) return it->path;
        }
    }
    QString found = QStandardPaths::findExecutable(name);
    if (found.isEmpty()) {
        QStringList dirs;
        bool dirsHit = false;
        {
            QMutexLocker lock(&lookupCacheMutex());
            const auto dit = searchDirsCache().constFind(home);
            if (dit != searchDirsCache().cend() && dit->age.elapsed() < kProgramCacheTtlMs) {
                dirs = dit->dirs;
                dirsHit = true;
            }
        }
        if (!dirsHit) {
            dirs = programSearchDirs(home);
            QMutexLocker lock(&lookupCacheMutex());
            SearchDirsCacheEntry entry;
            entry.dirs = dirs;
            entry.age.start();
            searchDirsCache().insert(home, std::move(entry));
        }
        found = findProgramIn(name, dirs);
    }
    {
        QMutexLocker lock(&lookupCacheMutex());
        ProgramCacheEntry entry;
        entry.path = found;
        entry.envKey = envKey;
        entry.age.start();
        programCache().insert(name, std::move(entry));
    }
    return found;
}

QString programSearchHint() {
#ifdef Q_OS_WIN
    return u"looked on PATH, Windows Registry PATH, %APPDATA%\\npm, %LOCALAPPDATA%\\Programs, %USERPROFILE%\\.opencode\\bin, %USERPROFILE%\\.local\\bin, Scoop, WinGet, npm, nvm, Volta and Bun folders"_s;
#else
    return u"looked on PATH, in ~/.local/bin, ~/.opencode/bin, ~/.npm-global/bin, npm's prefix, nvm's, Volta's and Bun's folders "
           "and /usr/local/bin"_s;
#endif
}

QProcessEnvironment environmentFor(const QString &program) {
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    const QString folder = QFileInfo(program).absolutePath();
    QString path = environment.value(u"PATH"_s);
    path = path.isEmpty() ? folder : folder + QDir::listSeparator() + path;
#ifdef Q_OS_WIN
    QSet<QString> seen;
    for (const QString &entry : path.split(u';', Qt::SkipEmptyParts)) {
        seen.insert(QDir::cleanPath(QDir::fromNativeSeparators(entry)).toLower());
    }
    for (const QString &dir : registryPathDirs()) {
        const QString key = QDir::cleanPath(dir).toLower();
        if (!seen.contains(key)) {
            seen.insert(key);
            path += u';' + QDir::toNativeSeparators(dir);
        }
    }
#endif
    environment.insert(u"PATH"_s, path);
    return environment;
}

QProcessEnvironment mergedSystemEnvironment() {
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
#ifdef Q_OS_WIN
    QStringList parts;
    QSet<QString> seen;
    const auto addEntry = [&parts, &seen](const QString &raw) {
        const QString cleaned = QDir::cleanPath(QDir::fromNativeSeparators(raw));
        if (cleaned.isEmpty()) return;
        const QString key = cleaned.toLower();
        if (seen.contains(key)) return;
        seen.insert(key);
        parts.append(QDir::toNativeSeparators(cleaned));
    };

    QString pathKey = u"PATH"_s;
    for (const QString &k : environment.keys()) {
        if (k.compare(u"PATH"_s, Qt::CaseInsensitive) == 0) {
            pathKey = k;
            break;
        }
    }
    for (const QString &entry : environment.value(pathKey).split(u';', Qt::SkipEmptyParts)) addEntry(entry);
    for (const QString &entry : registryPathDirs()) addEntry(entry);
    for (const QString &entry : programSearchDirs(QDir::homePath())) {
        if (QFileInfo::exists(entry)) addEntry(entry);
    }
    environment.remove(u"Path"_s);
    environment.insert(u"PATH"_s, parts.join(u';'));
#endif
    return environment;
}

} // namespace nexa
