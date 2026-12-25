#pragma once

#include "core/Result.h"

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace nexa {

// One thing Nexa knows about the user: "my office is in Multan".
struct MemoryEntry {
    QString id;                 // "m3fa9c1": what forget and Settings name it by
    QString text;
    QString origin;             // asked (the user said "remember …") | learned (the model noticed it)
    QDateTime created;
    QDateTime updated;          // a fact said again is refreshed, not repeated
    QString category{QStringLiteral("general")}; // general | profile | preference | work | project | contact | location | routine | custom
    bool pinned{false};         // pinned facts always stay at the top of the prompt budget

    bool operator==(const MemoryEntry &) const = default;
};

// What Nexa remembers about the user between conversations, kept in
// ~/.local/share/nexa/memory.json (0600). The model saves and forgets through the memory tools, the
// fast path through "remember that …", the user edits in Settings → Memory; every fact comes back in
// the system prompt (promptSection), ranked by pinned priority + per-request Okapi BM25 relevance
// within the prompt budget, marked as data about the user rather than instructions.
// Passwords, keys and card numbers are refused, whoever asks. (Repository)
class MemoryStore : public QObject {
    Q_OBJECT
public:
    static constexpr int kMaxEntries = 300;
    static constexpr int kMaxText = 500;

    explicit MemoryStore(QString path = defaultPath(), QObject *parent = nullptr);
    static QString defaultPath();

    // Reads the file (backward-compatible with legacy memory.json entries lacking category/pinned).
    // A missing file is an empty memory; a malformed one is moved aside (its name in the error) and
    // memory starts empty, so one bad write never stops Nexa remembering.
    Result<void> load();
    const QList<MemoryEntry> &entries() const { return entries_; }

    // Whether the model may save what it learns on its own (Settings → Memory → Learn).
    void setLearning(bool learn) {
        if (learn_ == learn) return;
        learn_ = learn;
        cachedPromptBudget_ = -1;
    }
    bool learning() const { return learn_; }

    // Saves a fact, or refreshes the one already saved in the same words. Refused: an empty or too
    // long text, a secret, a "learned" fact while learning is off, a full memory.
    Result<MemoryEntry> remember(const QString &text, const QString &origin,
                                 const QString &category = {}, std::optional<bool> pinned = std::nullopt);
    Result<MemoryEntry> setPinned(const QString &idOrWords, bool pinned);
    Result<MemoryEntry> setCategory(const QString &idOrWords, const QString &category);

    // Removes the entry with that id, or the one entry the words point to. Words that fit several
    // remove nothing: the error lists them with their ids. Words that fit none are an error too.
    Result<QList<MemoryEntry>> forget(const QString &idOrWords);
    // Best BM25 matches first (with optional category filter); an empty query lists pinned then newest.
    QList<MemoryEntry> search(const QString &query, int limit = 10, const QString &categoryFilter = {}) const;

    // Okapi BM25 relevance score of `entry` against `query` over the current memory corpus (>= 0).
    double bm25Score(const QString &query, const MemoryEntry &entry) const;

    // Approximate character length required to display all entries in promptSection().
    int estimatedEntriesChars() const;

    // What Settings → Memory changed while it was open, applied to the memory as it is now, so a
    // fact the model saved in the meantime survives the OK.
    struct Edits {
        QStringList removed;            // ids
        QList<MemoryEntry> changed;     // id + new text / category / pinned
        QStringList added;              // texts, saved as asked
        QList<MemoryEntry> addedEntries;// optional rich entries (text + category + pinned)
    };
    Result<void> applyEdits(const Edits &edits);

    // For the system prompt: pinned facts first, then BM25-relevant facts for `queryContext` (when
    // provided), then newest facts, up to `budget` characters, plus how many more are saved.
    QString promptSection(int budget = 6000) const { return promptSection(QString(), budget); }
    QString promptSection(const QString &queryContext, int budget = 6000) const;

    // Pure helpers, public for the tests.
    static QString normalized(const QString &text);         // lower case, letters and digits, single spaces
    static QString normalizeCategory(const QString &category);
    static const QStringList &standardCategories();
    static QString looksSecret(const QString &text);        // what it looks like ("a password"), or empty
    static double score(const QString &query, const QString &text);   // 0..1: how much of the query it holds

signals:
    void changed();

private:
    Result<void> save();
    Result<QString> checked(const QString &text) const;     // trimmed and allowed, or why not
    Result<qsizetype> resolveSingleIndex(const QString &idOrWords, const QString &verb) const;
    QString newId() const;
    qsizetype indexOf(const QString &id) const;
    void rebuildIndex();

    QString path_;
    QList<MemoryEntry> entries_;
    QHash<QString, qsizetype> byId_;
    QHash<QString, qsizetype> byKey_;
    bool learn_{true};
    mutable QString cachedPrompt_;
    mutable QString cachedPromptQuery_;
    mutable int cachedPromptBudget_{-1};
};

} // namespace nexa
