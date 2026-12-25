#pragma once

#include "core/Result.h"

#include <QList>
#include <QReadWriteLock>
#include <QString>
#include <QStringList>

#include <atomic>
#include <optional>

namespace nexa {

// File reads, surgical edits, and native code searches for the model, confined to allowed roots
// (home, /tmp, and user-configured workspace folders) while strictly blocking sensitive secret paths
// (~/.ssh, ~/.gnupg, .env secrets, and Nexa's own credential files).
// Paths are canonicalised first, so `..` and symlinks cannot escape a root or reach a secret.
class FileAccess {
public:
    struct EditHunk {
        QString oldText;
        QString newText;
        bool replaceAll{false};
    };

    struct EditOutcome {
        QString resolvedPath;
        int replacements{0};
        int addedLines{0};
        int removedLines{0};
    };

    struct SearchFilesOptions {
        QString pattern;
        QString rootPath;
        int maxResults{100};
        bool includeHidden{false};
    };

    struct GrepFilesOptions {
        QString query;
        QString path;
        QString fileGlob;
        bool caseSensitive{false};
        bool fixedStrings{false};
        int contextLines{0};
        int maxMatches{100};
    };

    explicit FileAccess(QStringList roots = defaultRoots());

    static QStringList defaultRoots();

    // Adds or updates user-configured workspace roots (thread-safe for async search/grep workers).
    void setExtraRoots(const QStringList &extraRoots);
    QStringList allowedRoots() const;

    // Pure check: true if `canonicalOrCleanPath` targets ~/.ssh, ~/.gnupg, .env secrets, or Nexa credentials.
    static bool isProtectedSecretPath(const QString &path);

    // "~/x", relative (to home) or absolute → canonical absolute path inside an allowed root and not protected.
    Result<QString> resolve(const QString &path) const;
    // Text only; refuses binary files. Longer files are cut at `maxBytes` with a note.
    Result<QString> read(const QString &path, qint64 maxBytes = 64 * 1024) const;
    // Line-ranged text reader (1-indexed inclusive). Delegates to `read` when no range or line numbering is asked.
    Result<QString> readLines(const QString &path, std::optional<int> startLine, std::optional<int> endLine,
                              qint64 maxBytes = 64 * 1024, bool numberLines = false) const;
    // Creates missing parent folders; overwrites atomically unless `append`. Returns the bytes written.
    Result<qint64> write(const QString &path, const QString &content, bool append) const;
    // Surgical atomic multi-hunk file edit. Either all hunks match unambiguously and commit via QSaveFile, or
    // nothing on disk is modified.
    Result<EditOutcome> edit(const QString &path, const QList<EditHunk> &hunks) const;
    // Fast native C++ file name/glob search inside an allowed root, skipping secrets and symlink loops.
    Result<QString> searchFiles(const SearchFilesOptions &options,
                                const std::atomic<bool> *cancelled = nullptr) const;
    // Fast native C++ regex/literal content search across files, skipping binaries, secrets, and symlink loops.
    Result<QString> grepFiles(const GrepFilesOptions &options,
                              const std::atomic<bool> *cancelled = nullptr) const;

private:
    QStringList baseRoots_;
    QStringList extraRoots_;
    mutable QReadWriteLock lock_;
};

} // namespace nexa
