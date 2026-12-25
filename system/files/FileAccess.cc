#include "system/files/FileAccess.h"

#include "core/config/Portable.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QReadLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QWriteLocker>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif

constexpr qint64 kMaxGrepFileSize = 4 * 1024 * 1024;
constexpr int kMaxVisitedFiles = 25'000;

QString expandTilde(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed == u"~" || trimmed.startsWith(u"~/") || trimmed.startsWith(u"~\\")) {
        return QDir::homePath() + u'/' + trimmed.mid(2);
    }
    return trimmed;
}

QString canonicalizeExistingOrParent(const QString &inputPath) {
    const QString expanded = expandTilde(inputPath);
    if (expanded.isEmpty()) return {};
    const QString absolute = QDir::cleanPath(QDir(QDir::homePath()).absoluteFilePath(expanded));
    QString existing = absolute;
    QStringList missing;
    while (!QFileInfo::exists(existing)) {
        const QString parent = QFileInfo(existing).absolutePath();
        if (parent.isEmpty() || parent == existing) break;
        missing.prepend(QFileInfo(existing).fileName());
        existing = parent;
    }
    QString canonical = QFileInfo(existing).canonicalFilePath();
    if (canonical.isEmpty()) canonical = QDir::cleanPath(existing);
    if (!missing.isEmpty()) canonical = QDir::cleanPath(canonical + u'/' + missing.join(u'/'));
    return canonical;
}

bool isAllowedTemplateEnvFile(const QString &lowerName) {
    return lowerName == u".env.example"_s || lowerName == u".env.sample"_s || lowerName == u".env.template"_s
           || lowerName == u".env.dist"_s || lowerName == u".env.defaults"_s;
}

bool isSkippedHeavyDir(const QString &name) {
    return name == u".git"_s || name == u"node_modules"_s || name == u".cache"_s || name == u"__pycache__"_s
           || name == u".venv"_s || name == u".tox"_s || name == u"CMakeFiles"_s;
}

// Expands simple brace globs like "*.{h,cc}" into multiple QRegularExpressions.
QList<QRegularExpression> compileGlobPatterns(const QString &pattern) {
    QStringList rawPatterns;
    static const QRegularExpression braceRe(u"^(.*)\\{([^}]+)\\}(.*)$"_s);
    if (const QRegularExpressionMatch m = braceRe.match(pattern.trimmed()); m.hasMatch()) {
        const QString prefix = m.captured(1);
        const QString suffix = m.captured(3);
        for (const QString &alt : m.captured(2).split(u',', Qt::SkipEmptyParts)) {
            rawPatterns.append(prefix + alt.trimmed() + suffix);
        }
    } else if (!pattern.trimmed().isEmpty()) {
        rawPatterns.append(pattern.trimmed());
    }

    QList<QRegularExpression> compiled;
    for (const QString &pat : rawPatterns) {
        QString regex = QRegularExpression::escape(pat);
        regex.replace(u"\\*\\*\\/"_s, u"(?:.+/)?"_s);
        regex.replace(u"\\*\\*"_s, u".*"_s);
        regex.replace(u"\\*"_s, u"[^/]*"_s);
        regex.replace(u"\\?"_s, u"[^/]"_s);
        QRegularExpression re(u"^"_s + regex + u"$"_s, QRegularExpression::CaseInsensitiveOption);
        re.optimize();
        compiled.append(std::move(re));
    }
    return compiled;
}

bool matchesAnyGlob(const QList<QRegularExpression> &globs, const QString &fileName, const QString &relPath) {
    if (globs.isEmpty()) return true;
    for (const QRegularExpression &re : globs) {
        if (re.match(fileName).hasMatch() || re.match(relPath).hasMatch()) return true;
    }
    return false;
}

int countLines(const QString &s) {
    if (s.isEmpty()) return 0;
    return int(s.count(u'\n')) + 1;
}

} // namespace

FileAccess::FileAccess(QStringList roots) {
    for (const QString &root : roots) {
        const QString canonical = QFileInfo(expandTilde(root)).canonicalFilePath();
        if (!canonical.isEmpty() && !baseRoots_.contains(canonical, kPathCase)) baseRoots_.append(canonical);
    }
}

QStringList FileAccess::defaultRoots() {
    return {QDir::homePath(), QDir::tempPath()};
}

void FileAccess::setExtraRoots(const QStringList &extraRoots) {
    QStringList resolved;
    for (const QString &root : extraRoots) {
        const QString canonical = QFileInfo(expandTilde(root)).canonicalFilePath();
        if (!canonical.isEmpty() && QFileInfo(canonical).isDir() && !isProtectedSecretPath(canonical)
            && !resolved.contains(canonical, kPathCase)) {
            resolved.append(canonical);
        }
    }
    QWriteLocker guard(&lock_);
    extraRoots_ = std::move(resolved);
}

QStringList FileAccess::allowedRoots() const {
    QReadLocker guard(&lock_);
    QStringList all = baseRoots_;
    for (const QString &extra : extraRoots_) {
        if (!all.contains(extra, kPathCase)) all.append(extra);
    }
    return all;
}

bool FileAccess::isProtectedSecretPath(const QString &path) {
    const QString clean = QDir::fromNativeSeparators(QDir::cleanPath(path));
    if (clean.isEmpty()) return false;

    const QStringList segments = clean.split(u'/', Qt::SkipEmptyParts);
    for (const QString &seg : segments) {
        const QString lower = seg.toLower();
        if (lower == u".ssh"_s || lower == u".gnupg"_s) return true;
    }
    if (!segments.isEmpty()) {
        const QString fileLower = segments.last().toLower();
        if ((fileLower == u".env"_s || fileLower == u".envrc"_s || fileLower.startsWith(u".env."_s))
            && !isAllowedTemplateEnvFile(fileLower)) {
            return true;
        }
        if (fileLower == u"id_rsa"_s || fileLower == u"id_ed25519"_s || fileLower == u"id_ecdsa"_s
            || fileLower == u"id_dsa"_s) {
            return true;
        }
    }

    // Also protect Nexa's own stored API keys, pairing hashes, and TLS private key.
    const QString cfgDir = QDir::fromNativeSeparators(QDir::cleanPath(portable::configDir()));
    if (!cfgDir.isEmpty()) {
        const QString cfgPrefix = cfgDir.endsWith(u'/') ? cfgDir : cfgDir + u'/';
        if (clean.startsWith(cfgPrefix, kPathCase)) {
            const QString rel = clean.mid(cfgPrefix.size()).toLower();
            if (rel == u"config.json"_s || rel == u"config.json.prev"_s || rel == u"remote-devices.json"_s
                || rel.startsWith(u"tls/"_s) || rel == u"tls"_s) {
                return true;
            }
        }
    }
    return false;
}

Result<QString> FileAccess::resolve(const QString &path) const {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return Error{ErrorCode::InvalidArgument, u"No path given"_s};

    const QString canonical = canonicalizeExistingOrParent(trimmed);
    const QStringList roots = allowedRoots();
    bool insideRoot = false;
    for (const QString &root : roots) {
        const QString prefix = root.endsWith(u'/') ? root : root + u'/';
        if (canonical.compare(root, kPathCase) == 0 || canonical.startsWith(prefix, kPathCase)) {
            insideRoot = true;
            break;
        }
    }
    if (!insideRoot) {
        return Error{ErrorCode::PermissionDenied,
                     u"%1 is outside the folders Nexa may use (%2)"_s.arg(path, roots.join(u", "_s))};
    }
    if (isProtectedSecretPath(canonical)) {
        return Error{ErrorCode::PermissionDenied,
                     u"Access to %1 is blocked to protect sensitive secrets (.ssh, .gnupg, .env)"_s.arg(path)};
    }
    return canonical;
}

Result<QString> FileAccess::read(const QString &path, qint64 maxBytes) const {
    const Result<QString> resolved = resolve(path);
    if (!resolved) return resolved.error();
    QFile file(resolved.value());
    if (QFileInfo(file).isDir()) return Error{ErrorCode::InvalidArgument, u"%1 is a folder"_s.arg(resolved.value())};
    if (!file.open(QIODevice::ReadOnly)) {
        return Error{ErrorCode::Io, u"Cannot read %1: %2"_s.arg(resolved.value(), file.errorString())};
    }
    const qint64 size = file.size();
    const QByteArray data = file.read(qMax<qint64>(maxBytes, 1));
    if (data.first(qMin<qsizetype>(data.size(), 8 * 1024)).contains('\0')) {
        return Error{ErrorCode::InvalidArgument, u"%1 is a binary file"_s.arg(resolved.value())};
    }
    QString text = QString::fromUtf8(data);
    if (size > data.size()) text += u"\n[truncated: showing the first %1 of %2 bytes]"_s.arg(data.size()).arg(size);
    return text;
}

Result<QString> FileAccess::readLines(const QString &path, std::optional<int> startLine, std::optional<int> endLine,
                                      qint64 maxBytes, bool numberLines) const {
    if (!startLine && !endLine && !numberLines) {
        return read(path, maxBytes);
    }
    const Result<QString> resolved = resolve(path);
    if (!resolved) return resolved.error();
    QFile file(resolved.value());
    if (QFileInfo(file).isDir()) return Error{ErrorCode::InvalidArgument, u"%1 is a folder"_s.arg(resolved.value())};
    if (!file.open(QIODevice::ReadOnly)) {
        return Error{ErrorCode::Io, u"Cannot read %1: %2"_s.arg(resolved.value(), file.errorString())};
    }
    const QByteArray probe = file.peek(8 * 1024);
    if (probe.contains('\0')) {
        return Error{ErrorCode::InvalidArgument, u"%1 is a binary file"_s.arg(resolved.value())};
    }

    const int firstWanted = std::max(1, startLine.value_or(1));
    const int lastWanted = endLine ? std::max(firstWanted, *endLine) : 1'000'000'000;
    const qint64 byteCap = std::max<qint64>(maxBytes, 1);

    QStringList outLines;
    qint64 usedBytes = 0;
    int totalLines = 0;
    int firstShown = 0;
    int lastShown = 0;
    bool byteTruncated = false;

    while (!file.atEnd()) {
        QByteArray rawLine = file.readLine();
        ++totalLines;
        if (totalLines < firstWanted || totalLines > lastWanted || byteTruncated) continue;
        if (rawLine.endsWith('\n')) rawLine.chop(1);
        if (rawLine.endsWith('\r')) rawLine.chop(1);
        const QString formatted = u"%1: %2"_s.arg(totalLines).arg(QString::fromUtf8(rawLine));
        const qint64 lineBytes = formatted.toUtf8().size() + 1;
        if (!outLines.isEmpty() && usedBytes + lineBytes > byteCap) {
            byteTruncated = true;
            continue;
        }
        if (firstShown == 0) firstShown = totalLines;
        lastShown = totalLines;
        usedBytes += lineBytes;
        outLines.append(formatted);
    }

    if (totalLines == 0) return u"[Empty file: 0 lines]"_s;
    if (firstWanted > totalLines) {
        return u"[Requested start_line %1 exceeds file length (%2 lines)]"_s.arg(firstWanted).arg(totalLines);
    }
    QString out = outLines.join(u'\n');
    if (firstShown > 1 || lastShown < totalLines || byteTruncated) {
        out += u"\n[Showing lines %1-%2 of %3%4]"_s.arg(firstShown)
                   .arg(lastShown)
                   .arg(totalLines)
                   .arg(byteTruncated ? u" (max_bytes limit reached)"_s : QString());
    }
    return out;
}

Result<qint64> FileAccess::write(const QString &path, const QString &content, bool append) const {
    const Result<QString> resolved = resolve(path);
    if (!resolved) return resolved.error();
    const QString target = resolved.value();
    if (QFileInfo(target).isDir()) return Error{ErrorCode::InvalidArgument, u"%1 is a folder"_s.arg(target)};
    if (!QDir().mkpath(QFileInfo(target).absolutePath())) {
        return Error{ErrorCode::Io, u"Cannot create the folder for %1"_s.arg(target)};
    }
    const QByteArray data = content.toUtf8();

    if (append) {
        QFile file(target);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
            return Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(target, file.errorString())};
        }
        return file.write(data);
    }
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly)) {
        return Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(target, file.errorString())};
    }
    const qint64 written = file.write(data);
    if (!file.commit()) return Error{ErrorCode::Io, u"Cannot save %1: %2"_s.arg(target, file.errorString())};
    return written;
}

Result<FileAccess::EditOutcome> FileAccess::edit(const QString &path, const QList<EditHunk> &hunks) const {
    if (hunks.isEmpty()) return Error{ErrorCode::InvalidArgument, u"No edits provided"_s};
    const Result<QString> resolved = resolve(path);
    if (!resolved) return resolved.error();
    const QString target = resolved.value();
    const QFileInfo info(target);
    if (!info.exists()) return Error{ErrorCode::NotFound, u"%1 does not exist"_s.arg(target)};
    if (info.isDir()) return Error{ErrorCode::InvalidArgument, u"%1 is a folder"_s.arg(target)};

    QFile inFile(target);
    const QFileDevice::Permissions existingPerms = inFile.permissions();
    if (!inFile.open(QIODevice::ReadOnly)) {
        return Error{ErrorCode::Io, u"Cannot read %1: %2"_s.arg(target, inFile.errorString())};
    }
    const QByteArray rawBytes = inFile.readAll();
    inFile.close();
    if (rawBytes.first(qMin<qsizetype>(rawBytes.size(), 8 * 1024)).contains('\0')) {
        return Error{ErrorCode::InvalidArgument, u"%1 is a binary file"_s.arg(target)};
    }

    const QString original = QString::fromUtf8(rawBytes);
    const bool fileUsesCrlf = original.contains(u"\r\n"_s);

    struct SpanReplacement {
        qsizetype start{0};
        qsizetype length{0};
        QString replacement;
        int addedLines{0};
        int removedLines{0};
    };
    QList<SpanReplacement> replacements;

    for (qsizetype h = 0; h < hunks.size(); ++h) {
        QString oldText = hunks.at(h).oldText;
        QString newText = hunks.at(h).newText;
        if (oldText.isEmpty()) {
            return Error{ErrorCode::InvalidArgument, u"Edit %1 has empty old_text"_s.arg(h + 1)};
        }
        // Adapt LF hunk input to CRLF file endings when the target file uses CRLF.
        if (fileUsesCrlf && !oldText.contains(u"\r\n"_s) && !original.contains(oldText)) {
            QString crlfOld = oldText;
            crlfOld.replace(u"\n"_s, u"\r\n"_s);
            if (original.contains(crlfOld)) {
                oldText = std::move(crlfOld);
                if (!newText.contains(u"\r\n"_s)) newText.replace(u"\n"_s, u"\r\n"_s);
            }
        }

        QList<qsizetype> positions;
        qsizetype searchFrom = 0;
        while (true) {
            const qsizetype at = original.indexOf(oldText, searchFrom);
            if (at < 0) break;
            positions.append(at);
            searchFrom = at + oldText.size();
        }
        if (positions.isEmpty()) {
            return Error{ErrorCode::InvalidArgument,
                         u"Edit %1 failed: old_text was not found in %2 (read the file first for exact whitespace)."_s
                             .arg(h + 1)
                             .arg(target)};
        }
        if (!hunks.at(h).replaceAll && positions.size() > 1) {
            return Error{ErrorCode::InvalidArgument,
                         u"Edit %1 failed: old_text matched %2 locations in %3; include more surrounding lines or "
                         "set replace_all=true."_s
                             .arg(h + 1)
                             .arg(positions.size())
                             .arg(target)};
        }
        const int oldLines = countLines(oldText);
        const int newLines = countLines(newText);
        for (const qsizetype pos : positions) {
            replacements.append(SpanReplacement{
                .start = pos,
                .length = oldText.size(),
                .replacement = newText,
                .addedLines = newLines,
                .removedLines = oldLines,
            });
        }
    }

    std::sort(replacements.begin(), replacements.end(),
              [](const SpanReplacement &a, const SpanReplacement &b) { return a.start < b.start; });
    for (qsizetype i = 1; i < replacements.size(); ++i) {
        if (replacements.at(i - 1).start + replacements.at(i - 1).length > replacements.at(i).start) {
            return Error{ErrorCode::InvalidArgument,
                         u"Overlapping edits in %1; combine neighboring edits into a single hunk."_s.arg(target)};
        }
    }

    QString updated;
    updated.reserve(original.size());
    qsizetype cursor = 0;
    int totalAdded = 0;
    int totalRemoved = 0;
    for (const SpanReplacement &rep : replacements) {
        updated.append(QStringView(original).sliced(cursor, rep.start - cursor));
        updated.append(rep.replacement);
        cursor = rep.start + rep.length;
        totalAdded += rep.addedLines;
        totalRemoved += rep.removedLines;
    }
    updated.append(QStringView(original).sliced(cursor));

    QSaveFile outFile(target);
    if (!outFile.open(QIODevice::WriteOnly)) {
        return Error{ErrorCode::Io, u"Cannot write %1: %2"_s.arg(target, outFile.errorString())};
    }
    outFile.write(updated.toUtf8());
    if (!outFile.commit()) {
        return Error{ErrorCode::Io, u"Cannot commit atomic edit to %1: %2"_s.arg(target, outFile.errorString())};
    }
    QFile::setPermissions(target, existingPerms);

    return EditOutcome{
        .resolvedPath = target,
        .replacements = int(replacements.size()),
        .addedLines = totalAdded,
        .removedLines = totalRemoved,
    };
}

Result<QString> FileAccess::searchFiles(const SearchFilesOptions &options,
                                        const std::atomic<bool> *cancelled) const {
    const QString pattern = options.pattern.trimmed();
    if (pattern.isEmpty()) return Error{ErrorCode::InvalidArgument, u"pattern must not be empty"_s};

    const QString rawRoot = options.rootPath.trimmed().isEmpty() ? QDir::homePath() : options.rootPath.trimmed();
    const Result<QString> resolvedRoot = resolve(rawRoot);
    if (!resolvedRoot) return resolvedRoot.error();
    const QFileInfo rootInfo(resolvedRoot.value());
    if (!rootInfo.exists()) return Error{ErrorCode::NotFound, u"%1 does not exist"_s.arg(resolvedRoot.value())};
    if (!rootInfo.isDir()) return Error{ErrorCode::InvalidArgument, u"%1 is not a folder"_s.arg(resolvedRoot.value())};

    const bool isGlob = pattern.contains(u'*') || pattern.contains(u'?') || pattern.contains(u'{');
    const QList<QRegularExpression> globs = isGlob ? compileGlobPatterns(pattern) : QList<QRegularExpression>{};
    const int cap = std::clamp(options.maxResults, 1, 500);
    const QDir baseDir(resolvedRoot.value());
    const QStringList roots = allowedRoots();

    const auto insideAllowed = [&roots](const QString &canonical) {
        for (const QString &r : roots) {
            const QString prefix = r.endsWith(u'/') ? r : r + u'/';
            if (canonical.compare(r, kPathCase) == 0 || canonical.startsWith(prefix, kPathCase)) return true;
        }
        return false;
    };

    QStringList matches;
    QSet<QString> visitedDirs;
    QStringList queue{resolvedRoot.value()};
    int scanned = 0;
    bool hitCap = false;

    while (!queue.isEmpty() && !hitCap && scanned < kMaxVisitedFiles) {
        if (cancelled && cancelled->load(std::memory_order_relaxed)) {
            return Error{ErrorCode::Cancelled, u"Cancelled"_s};
        }
        const QString dirPath = queue.takeFirst();
        const QString canonDir = QFileInfo(dirPath).canonicalFilePath();
        if (canonDir.isEmpty() || visitedDirs.contains(canonDir) || isProtectedSecretPath(canonDir)
            || !insideAllowed(canonDir)) {
            continue;
        }
        visitedDirs.insert(canonDir);

        QDir::Filters filters = QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot;
        if (options.includeHidden) filters |= QDir::Hidden;
        const QFileInfoList entries = QDir(dirPath).entryInfoList(filters, QDir::Name | QDir::DirsFirst);
        for (const QFileInfo &entry : entries) {
            if (++scanned > kMaxVisitedFiles) break;
            const QString name = entry.fileName();
            if (isSkippedHeavyDir(name)) continue;
            const QString canonEntry = entry.canonicalFilePath();
            if (canonEntry.isEmpty() || isProtectedSecretPath(canonEntry) || !insideAllowed(canonEntry)) continue;

            if (entry.isDir()) {
                queue.append(entry.absoluteFilePath());
                continue;
            }
            const QString relPath = QDir::fromNativeSeparators(baseDir.relativeFilePath(entry.absoluteFilePath()));
            const bool matched = isGlob ? matchesAnyGlob(globs, name, relPath)
                                        : (name.contains(pattern, Qt::CaseInsensitive)
                                           || relPath.contains(pattern, Qt::CaseInsensitive));
            if (matched) {
                matches.append(entry.absoluteFilePath());
                if (matches.size() >= cap) {
                    hitCap = true;
                    break;
                }
            }
        }
    }

    if (matches.isEmpty()) {
        return u"No files matched \"%1\" under %2."_s.arg(pattern, resolvedRoot.value());
    }
    QString out = matches.join(u'\n');
    if (hitCap) out += u"\n[Showing first %1 matching files — narrow `path` or `pattern` for more]"_s.arg(cap);
    return out;
}

Result<QString> FileAccess::grepFiles(const GrepFilesOptions &options,
                                      const std::atomic<bool> *cancelled) const {
    const QString query = options.query;
    if (query.isEmpty()) return Error{ErrorCode::InvalidArgument, u"query must not be empty"_s};

    const QString rawPath = options.path.trimmed().isEmpty() ? QDir::homePath() : options.path.trimmed();
    const Result<QString> resolvedPath = resolve(rawPath);
    if (!resolvedPath) return resolvedPath.error();
    const QFileInfo targetInfo(resolvedPath.value());
    if (!targetInfo.exists()) return Error{ErrorCode::NotFound, u"%1 does not exist"_s.arg(resolvedPath.value())};

    QRegularExpression regex;
    if (!options.fixedStrings) {
        QRegularExpression::PatternOptions reOpts = QRegularExpression::NoPatternOption;
        if (!options.caseSensitive) reOpts |= QRegularExpression::CaseInsensitiveOption;
        regex = QRegularExpression(query, reOpts);
        if (!regex.isValid()) {
            return Error{ErrorCode::InvalidArgument,
                         u"Invalid regular expression \"%1\": %2"_s.arg(query, regex.errorString())};
        }
        regex.optimize();
    }

    const QList<QRegularExpression> fileGlobs = compileGlobPatterns(options.fileGlob);
    const int cap = std::clamp(options.maxMatches, 1, 500);
    const int ctx = std::clamp(options.contextLines, 0, 5);
    const Qt::CaseSensitivity literalCs = options.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const QStringList roots = allowedRoots();

    const auto insideAllowed = [&roots](const QString &canonical) {
        for (const QString &r : roots) {
            const QString prefix = r.endsWith(u'/') ? r : r + u'/';
            if (canonical.compare(r, kPathCase) == 0 || canonical.startsWith(prefix, kPathCase)) return true;
        }
        return false;
    };

    QStringList outputLines;
    int matchCount = 0;
    bool hitCap = false;

    const auto scanFile = [&](const QString &filePath) {
        QFile file(filePath);
        if (file.size() > kMaxGrepFileSize || !file.open(QIODevice::ReadOnly)) return;
        const QByteArray probe = file.peek(4 * 1024);
        if (probe.contains('\0')) return;

        if (ctx == 0) {
            int lineNo = 0;
            while (!file.atEnd() && !hitCap) {
                QByteArray raw = file.readLine();
                ++lineNo;
                if (raw.endsWith('\n')) raw.chop(1);
                if (raw.endsWith('\r')) raw.chop(1);
                const QString line = QString::fromUtf8(raw);
                const bool hit = options.fixedStrings ? line.contains(query, literalCs) : regex.match(line).hasMatch();
                if (hit) {
                    const QString shown = line.size() > 260 ? line.left(259) + u"…"_s : line;
                    outputLines.append(u"%1:%2: %3"_s.arg(filePath).arg(lineNo).arg(shown));
                    if (++matchCount >= cap) hitCap = true;
                }
            }
            return;
        }

        const QStringList allLines = QString::fromUtf8(file.readAll()).split(u'\n');
        int lastPrinted = -1;
        for (int i = 0; i < allLines.size() && !hitCap; ++i) {
            QString line = allLines.at(i);
            if (line.endsWith(u'\r')) line.chop(1);
            const bool hit = options.fixedStrings ? line.contains(query, literalCs) : regex.match(line).hasMatch();
            if (!hit) continue;
            const int from = std::max(0, i - ctx);
            const int to = std::min(int(allLines.size()) - 1, i + ctx);
            if (lastPrinted >= 0 && from > lastPrinted + 1) outputLines.append(u"--"_s);
            for (int k = std::max(from, lastPrinted + 1); k <= to; ++k) {
                QString ctxLine = allLines.at(k);
                if (ctxLine.endsWith(u'\r')) ctxLine.chop(1);
                if (ctxLine.size() > 260) ctxLine = ctxLine.left(259) + u"…"_s;
                outputLines.append(u"%1:%2%3 %4"_s.arg(filePath).arg(k + 1).arg(k == i ? u":"_s : u"-"_s).arg(ctxLine));
                lastPrinted = k;
            }
            if (++matchCount >= cap) hitCap = true;
        }
    };

    if (targetInfo.isFile()) {
        scanFile(targetInfo.absoluteFilePath());
    } else {
        const QDir baseDir(targetInfo.absoluteFilePath());
        QSet<QString> visitedDirs;
        QStringList queue{targetInfo.absoluteFilePath()};
        int scanned = 0;

        while (!queue.isEmpty() && !hitCap && scanned < kMaxVisitedFiles) {
            if (cancelled && cancelled->load(std::memory_order_relaxed)) {
                return Error{ErrorCode::Cancelled, u"Cancelled"_s};
            }
            const QString dirPath = queue.takeFirst();
            const QString canonDir = QFileInfo(dirPath).canonicalFilePath();
            if (canonDir.isEmpty() || visitedDirs.contains(canonDir) || isProtectedSecretPath(canonDir)
                || !insideAllowed(canonDir)) {
                continue;
            }
            visitedDirs.insert(canonDir);

            const QFileInfoList entries =
                QDir(dirPath).entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::Name | QDir::DirsFirst);
            for (const QFileInfo &entry : entries) {
                if (++scanned > kMaxVisitedFiles || hitCap) break;
                const QString name = entry.fileName();
                if (isSkippedHeavyDir(name)) continue;
                const QString canonEntry = entry.canonicalFilePath();
                if (canonEntry.isEmpty() || isProtectedSecretPath(canonEntry) || !insideAllowed(canonEntry)) continue;

                if (entry.isDir()) {
                    queue.append(entry.absoluteFilePath());
                    continue;
                }
                const QString relPath = QDir::fromNativeSeparators(baseDir.relativeFilePath(entry.absoluteFilePath()));
                if (!matchesAnyGlob(fileGlobs, name, relPath)) continue;
                scanFile(entry.absoluteFilePath());
            }
        }
    }

    if (outputLines.isEmpty()) {
        return u"No matches found for \"%1\" in %2."_s.arg(query, resolvedPath.value());
    }
    QString out = outputLines.join(u'\n');
    if (hitCap) out += u"\n[Showing first %1 matches — narrow `path` or `glob` for more]"_s.arg(cap);
    return out;
}

} // namespace nexa
