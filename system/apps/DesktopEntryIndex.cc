#include "system/apps/DesktopEntryIndex.h"

#include "core/Logging.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>

#include <algorithm>
#include <vector>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

constexpr qint64 kMaxDesktopFileSize = 256 * 1024;

QStringList words(const QString &text) {
    static const QRegularExpression separators(u"[^\\p{L}\\p{N}]+"_s);
    return text.split(separators, Qt::SkipEmptyParts);
}

bool containsAllWords(const QStringList &haystack, const QStringList &needles) {
    if (needles.isEmpty()) return false;
    for (const QString &needle : needles) {
        if (!haystack.contains(needle)) return false;
    }
    return true;
}

int levenshtein(const QString &a, const QString &b) {
    std::vector<int> previous(size_t(b.size()) + 1);
    std::vector<int> current(size_t(b.size()) + 1);
    for (size_t j = 0; j < previous.size(); ++j) previous[j] = int(j);
    for (qsizetype i = 1; i <= a.size(); ++i) {
        current[0] = int(i);
        for (qsizetype j = 1; j <= b.size(); ++j) {
            const int substitution = previous[size_t(j - 1)] + (a.at(i - 1) == b.at(j - 1) ? 0 : 1);
            current[size_t(j)] = std::min({previous[size_t(j)] + 1, current[size_t(j - 1)] + 1, substitution});
        }
        std::swap(previous, current);
    }
    return previous[size_t(b.size())];
}

// Score for a likely typo ("firefx" → "firefox"): capped below whole-word matches, so a near-miss
// ("terminal" vs "qterminal") never outranks an app that really is called that.
double typoScore(const QString &query, const QString &candidate) {
    if (query.size() < 4 || candidate.size() < 4 || qAbs(query.size() - candidate.size()) > 2) return 0;
    const double similarity =
        1.0 - double(levenshtein(query, candidate)) / double(qMax(query.size(), candidate.size()));
    return similarity < 0.75 ? 0.0 : std::min(0.84, similarity * 0.95);
}

QString normalizeQuery(const QString &query) {
    QString normalized = query.toLower().simplified();
    for (const QString &article : {u"the "_s, u"a "_s, u"an "_s, u"my "_s}) {
        if (normalized.startsWith(article)) normalized.remove(0, article.size());
    }
    return normalized;
}

bool executableExists(const QString &program) {
    if (QDir::isAbsolutePath(program)) return QFileInfo(program).isExecutable();
    return !QStandardPaths::findExecutable(program).isEmpty();
}

QString compactName(const QString &lowerName) {
    QString out;
    out.reserve(lowerName.size());
    for (const QChar c : lowerName) {
        if (c.isLetterOrNumber()) out.append(c);
    }
    return out;
}

} // namespace

struct DesktopEntryIndex::FastIndex {
    struct EntryMeta {
        QString name;
        QString generic;
        QString executable;
        QString id;
        QString idLast;
        QString compact;
        QStringList nameWords;
        QStringList genericWords;
        QStringList execWords;
        QStringList lowerKeywords;
        bool nativeGnome{false};
    };

    struct ScoredRef {
        int index{0};
        double score{0};
    };

    bool gnome{false};
    QList<EntryMeta> meta;
    // O(1) lookup for exact name/exec/id/prefix/generic/keyword/alias -> pre-sorted candidates
    QHash<QString, QList<ScoredRef>> direct;
    // O(1) inverted word index for multi-word queries
    QHash<QString, QList<int>> byWord;
    // O(1) memoization for repeated queries (e.g. AppIntent::match immediately followed by open_app)
    mutable QHash<QString, QList<Match>> queryCache;
};

DesktopEntryIndex::DesktopEntryIndex(QStringList dataDirs, QStringList desktops, QObject *parent)
    : QObject(parent), dataDirs_(std::move(dataDirs)), desktops_(std::move(desktops)) {
    pool_.setMaxThreadCount(1);
}

DesktopEntryIndex::~DesktopEntryIndex() {
    pool_.waitForDone();
}

std::shared_ptr<DesktopEntryIndex::FastIndex> DesktopEntryIndex::buildIndex(const QList<DesktopEntry> &entries, bool gnome) {
    auto idx = std::make_shared<FastIndex>();
    idx->gnome = gnome;
    idx->meta.reserve(entries.size());
    idx->direct.reserve(entries.size() * 4);
    idx->byWord.reserve(entries.size() * 3);

    const auto addDirect = [&idx](const QString &key, int entryIdx, double score) {
        if (key.size() < 2) return;
        QList<FastIndex::ScoredRef> &bucket = idx->direct[key];
        for (FastIndex::ScoredRef &existing : bucket) {
            if (existing.index == entryIdx) {
                existing.score = std::max(existing.score, score);
                return;
            }
        }
        bucket.append(FastIndex::ScoredRef{entryIdx, score});
    };

    const auto addWord = [&idx](const QString &word, int entryIdx) {
        if (word.size() < 2) return;
        QList<int> &bucket = idx->byWord[word];
        if (bucket.isEmpty() || bucket.last() != entryIdx) bucket.append(entryIdx);
    };

    for (int i = 0; i < int(entries.size()); ++i) {
        const DesktopEntry &entry = entries.at(i);
        FastIndex::EntryMeta m;
        m.name = entry.name.toLower().simplified();
        m.generic = entry.genericName.toLower().simplified();
        m.executable = entry.executableName().toLower();
        m.id = entry.id.toLower();
        if (m.id.endsWith(u".desktop")) m.id.chop(8);
        m.idLast = m.id.section(u'.', -1);
        m.compact = compactName(m.name);
        m.nameWords = words(m.name);
        m.genericWords = words(m.generic);
        m.execWords = words(m.executable);
        m.nativeGnome = gnome && entry.id.startsWith(u"org.gnome.");
        m.lowerKeywords.reserve(entry.keywords.size());
        for (const QString &kw : entry.keywords) m.lowerKeywords.append(kw.toLower());

        addDirect(m.name, i, 1.0);
        addDirect(m.executable, i, 1.0);
        addDirect(m.idLast, i, 1.0);
        addDirect(m.id, i, 1.0);

        // Unspaced compact form ("googlechrome" -> Google Chrome)
        if (!m.compact.isEmpty() && m.compact != m.name) addDirect(m.compact, i, 0.98);

        // Space/dash prefixes ("firefox" -> "Firefox ESR", "google" -> "google-chrome")
        if (const qsizetype sp = m.name.indexOf(u' '); sp > 1) addDirect(m.name.left(sp), i, 0.95);
        if (const qsizetype dash = m.executable.indexOf(u'-'); dash > 1) addDirect(m.executable.left(dash), i, 0.95);
        if (const qsizetype dash = m.idLast.indexOf(u'-'); dash > 1) addDirect(m.idLast.left(dash), i, 0.95);

        if (!m.generic.isEmpty()) addDirect(m.generic, i, 0.9);
        for (const QString &kw : m.lowerKeywords) addDirect(kw, i, 0.85);

        // Spoken aliases for common apps (e.g. "chrome" -> google-chrome, "vscode" -> code, "edge" -> msedge)
        if (m.executable.startsWith(u"google-chrome"_s) || m.executable == u"chrome"_s || m.executable == u"chrome.exe"_s) {
            addDirect(u"chrome"_s, i, 0.98);
            addDirect(u"google chrome"_s, i, 0.98);
        } else if (m.executable.startsWith(u"microsoft-edge"_s) || m.executable == u"msedge"_s || m.executable == u"msedge.exe"_s) {
            addDirect(u"edge"_s, i, 0.98);
            addDirect(u"msedge"_s, i, 0.98);
        } else if (m.executable == u"code"_s || m.executable == u"code.exe"_s) {
            addDirect(u"vscode"_s, i, 0.98);
            addDirect(u"vs code"_s, i, 0.98);
        } else if (m.executable == u"gnome-calculator"_s || m.executable == u"calc"_s || m.executable == u"calc.exe"_s) {
            addDirect(u"calc"_s, i, 0.95);
        }

        for (const QString &w : m.nameWords) {
            addWord(w, i);
            addDirect(w, i, 0.85);
        }
        for (const QString &w : m.genericWords) {
            addWord(w, i);
            addDirect(w, i, 0.85);
        }
        idx->meta.append(std::move(m));
    }

    const auto rank = [&entries, &idx](const FastIndex::ScoredRef &a, const FastIndex::ScoredRef &b) {
        if (a.score != b.score) return a.score > b.score;
        const bool nativeA = idx->meta.at(a.index).nativeGnome;
        const bool nativeB = idx->meta.at(b.index).nativeGnome;
        if (nativeA != nativeB) return nativeA;
        return entries.at(a.index).name.size() < entries.at(b.index).name.size();
    };
    for (auto it = idx->direct.begin(); it != idx->direct.end(); ++it) {
        std::stable_sort(it.value().begin(), it.value().end(), rank);
    }
    return idx;
}

void DesktopEntryIndex::adoptEntries(QList<DesktopEntry> entries, std::shared_ptr<FastIndex> index) {
    entries_ = std::move(entries);
    index_ = std::move(index);
    ready_ = true;
    emit ready(int(entries_.size()));
}

void DesktopEntryIndex::refresh() {
    const QStringList dirs = dataDirs_;
    const QStringList desktops = desktops_;
    const bool gnome = desktops.contains(u"GNOME"_s, Qt::CaseInsensitive);
    const QPointer<DesktopEntryIndex> self(this);
    pool_.start([self, dirs, desktops, gnome, this] {
        QElapsedTimer timer;
        timer.start();
        QList<DesktopEntry> entries = scan(dirs, desktops, DesktopEntry::preferredLocales());
        std::shared_ptr<FastIndex> index = buildIndex(entries, gnome);
        qCDebug(lcApp) << "Indexed" << entries.size() << "applications in" << timer.elapsed() << "ms";
        // `this` stays valid: the destructor waits for the pool before anything is torn down.
        QMetaObject::invokeMethod(this, [self, entries = std::move(entries), index = std::move(index)]() mutable {
            if (!self) return;
            self->adoptEntries(std::move(entries), std::move(index));
        }, Qt::QueuedConnection);
    });
}

void DesktopEntryIndex::refreshNow() {
    QList<DesktopEntry> entries = scan(dataDirs_, desktops_, DesktopEntry::preferredLocales());
    const bool gnome = desktops_.contains(u"GNOME"_s, Qt::CaseInsensitive);
    std::shared_ptr<FastIndex> index = buildIndex(entries, gnome);
    adoptEntries(std::move(entries), std::move(index));
}

QStringList DesktopEntryIndex::defaultDataDirs() {
#ifdef Q_OS_WIN
    QStringList dirs = QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation);
    const QString programData = qEnvironmentVariable("ProgramData");
    if (!programData.isEmpty()) dirs.append(programData + u"/Microsoft/Windows/Start Menu/Programs"_s);
#else
    QStringList dirs{QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)};
    QString system = qEnvironmentVariable("XDG_DATA_DIRS");
    if (system.isEmpty()) system = u"/usr/local/share:/usr/share"_s;
    dirs += system.split(u':', Qt::SkipEmptyParts);
#endif
    QStringList cleaned;
    for (const QString &dir : std::as_const(dirs)) {
        const QString path = QDir::cleanPath(dir);
        if (!path.isEmpty() && !cleaned.contains(path)) cleaned.append(path);
    }
    return cleaned;
}

QStringList DesktopEntryIndex::currentDesktops() {
#ifdef Q_OS_WIN
    return {u"Windows"_s};
#else
    return qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(u':', Qt::SkipEmptyParts);
#endif
}

QList<DesktopEntry> DesktopEntryIndex::scan(const QStringList &dataDirs, const QStringList &desktops,
                                            const QStringList &locales) {
    QList<DesktopEntry> entries;
    QSet<QString> seenIds;
    for (const QString &dataDir : dataDirs) {
        const QString base = dataDir + u"/applications"_s;
        if (QFileInfo(base).isDir()) {
            QDirIterator it(base, {u"*.desktop"_s}, QDir::Files, QDirIterator::Subdirectories | QDirIterator::FollowSymlinks);
            QStringList paths;
            while (it.hasNext()) paths.append(it.next());
            paths.sort();
            for (const QString &path : std::as_const(paths)) {
                const QString id = QDir(base).relativeFilePath(path).replace(u'/', u'-');
                // A higher-priority directory owns the ID even when it hides the entry (Hidden=true).
                if (seenIds.contains(id)) continue;
                seenIds.insert(id);

                QFile file(path);
                if (file.size() > kMaxDesktopFileSize || !file.open(QIODevice::ReadOnly)) continue;
                std::optional<DesktopEntry> entry = DesktopEntry::parse(file.readAll(), id, path, locales);
                if (!entry || entry->noDisplay || !entry->isShownIn(desktops)) continue;
                if (entry->exec.isEmpty() && !entry->dbusActivatable) continue;
                if (!entry->tryExec.isEmpty() && !executableExists(entry->tryExec)) continue;
                entries.append(*entry);
            }
        }
#ifdef Q_OS_WIN
        if (QFileInfo(dataDir).isDir()) {
            QDirIterator it(dataDir, {u"*.lnk"_s}, QDir::Files, QDirIterator::Subdirectories);
            QStringList links;
            while (it.hasNext()) links.append(it.next());
            links.sort();
            for (const QString &path : std::as_const(links)) {
                const QFileInfo info(path);
                const QString name = info.completeBaseName().trimmed();
                if (name.isEmpty() || name.contains(u"uninstall"_s, Qt::CaseInsensitive)) continue;
                const QString target = info.symLinkTarget();
                if (target.isEmpty() || !QFileInfo::exists(target)) continue;
                const QString id = u"win:"_s + QDir(dataDir).relativeFilePath(path).replace(u'\\', u'/');
                if (seenIds.contains(id)) continue;
                seenIds.insert(id);

                DesktopEntry entry;
                entry.id = id;
                entry.path = path;
                entry.name = name;
                entry.exec = u"\"%1\""_s.arg(target);
                entries.append(entry);
            }
        }
#endif
    }
    std::sort(entries.begin(), entries.end(), [](const DesktopEntry &a, const DesktopEntry &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return entries;
}

double DesktopEntryIndex::matchScore(const DesktopEntry &entry, const QString &query) {
    const QString q = normalizeQuery(query);
    if (q.size() < 2) return 0;

    const QString name = entry.name.toLower().simplified();
    const QString generic = entry.genericName.toLower().simplified();
    const QString executable = entry.executableName().toLower();
    QString id = entry.id.toLower();
    if (id.endsWith(u".desktop")) id.chop(8);
    const QString idLast = id.section(u'.', -1);  // org.gnome.nautilus → nautilus

    double score = 0;
    const auto consider = [&score](double value) { score = std::max(score, value); };

    if (q == name || q == executable || q == idLast || q == id) consider(1.0);
    if (name.startsWith(q + u' ') || executable.startsWith(q + u'-') || idLast.startsWith(q + u'-')) consider(0.95);
    if (!generic.isEmpty() && q == generic) consider(0.9);
    for (const QString &keyword : entry.keywords) {
        if (keyword.toLower() == q) consider(0.85);
    }
    const QStringList queryWords = words(q);
    const QStringList nameWords = words(name);
    if (containsAllWords(nameWords, queryWords)) consider(0.85);
    if (containsAllWords(words(generic), queryWords)) consider(0.85);
    for (const QString &candidate : nameWords + words(executable) + QStringList{name, executable, idLast}) {
        consider(typoScore(q, candidate));
    }
    return score;
}

QList<DesktopEntryIndex::Match> DesktopEntryIndex::search(const QString &query, int limit) const {
    if (limit <= 0 || entries_.isEmpty()) return {};
    const QString q = normalizeQuery(query);
    if (q.size() < 2) return {};

    if (index_) {
        if (const auto cached = index_->queryCache.constFind(q); cached != index_->queryCache.cend()) {
            const QList<Match> &stored = cached.value();
            if (stored.size() >= limit || stored.size() < 8) {
                return stored.size() > limit ? stored.first(limit) : stored;
            }
        }
        // O(1) direct hash path for exact, alias, prefix, generic, keyword or single-word hits
        if (const auto direct = index_->direct.constFind(q); direct != index_->direct.cend()) {
            const QList<FastIndex::ScoredRef> &refs = direct.value();
            // When the caller only wants top matches (or we have exact/prefix hits ≥ 0.90), no typo scan can beat them.
            if (!refs.isEmpty() && (limit == 1 || refs.first().score >= 0.85)) {
                QList<Match> out;
                const qsizetype cap = std::min<qsizetype>(refs.size(), std::max(limit, 8));
                out.reserve(cap);
                for (qsizetype i = 0; i < cap; ++i) {
                    out.append(Match{entries_.at(refs.at(i).index), refs.at(i).score});
                }
                if (index_->queryCache.size() > 512) index_->queryCache.clear();
                index_->queryCache.insert(q, out);
                return out.size() > limit ? out.first(limit) : out;
            }
        }
        // O(k) inverted-index path for multi-word queries ("visual studio code")
        const QStringList qWords = words(q);
        if (qWords.size() > 1) {
            const QList<int> *smallest = nullptr;
            for (const QString &w : qWords) {
                const auto wit = index_->byWord.constFind(w);
                if (wit == index_->byWord.cend()) {
                    smallest = nullptr;
                    break;
                }
                if (!smallest || wit->size() < smallest->size()) smallest = &wit.value();
            }
            if (smallest && !smallest->isEmpty()) {
                QList<Match> matches;
                for (const int idx : *smallest) {
                    const FastIndex::EntryMeta &m = index_->meta.at(idx);
                    if (containsAllWords(m.nameWords, qWords) || containsAllWords(m.genericWords, qWords)) {
                        const double exact = (q == m.name || q == m.executable || q == m.idLast || q == m.id) ? 1.0
                                           : (m.name.startsWith(q + u' ') ? 0.95 : (!m.generic.isEmpty() && q == m.generic ? 0.9 : 0.85));
                        matches.append(Match{entries_.at(idx), exact});
                    }
                }
                if (!matches.isEmpty()) {
                    const bool gnome = index_->gnome;
                    std::stable_sort(matches.begin(), matches.end(), [gnome](const Match &a, const Match &b) {
                        if (a.score != b.score) return a.score > b.score;
                        const bool nativeA = gnome && a.entry.id.startsWith(u"org.gnome.");
                        const bool nativeB = gnome && b.entry.id.startsWith(u"org.gnome.");
                        if (nativeA != nativeB) return nativeA;
                        return a.entry.name.size() < b.entry.name.size();
                    });
                    if (matches.size() > std::max(limit, 8)) matches.resize(std::max(limit, 8));
                    if (index_->queryCache.size() > 512) index_->queryCache.clear();
                    index_->queryCache.insert(q, matches);
                    return matches.size() > limit ? matches.first(limit) : matches;
                }
            }
        }
    }

    const bool gnome = desktops_.contains(u"GNOME"_s, Qt::CaseInsensitive);
    QList<Match> matches;
    for (const DesktopEntry &entry : entries_) {
        const double value = matchScore(entry, query);
        if (value > 0) matches.append(Match{entry, value});
    }
    // Ties: the desktop's own apps first (GNOME's Terminal over QTerminal), then the shorter name.
    std::stable_sort(matches.begin(), matches.end(), [gnome](const Match &a, const Match &b) {
        if (a.score != b.score) return a.score > b.score;
        const bool nativeA = gnome && a.entry.id.startsWith(u"org.gnome.");
        const bool nativeB = gnome && b.entry.id.startsWith(u"org.gnome.");
        if (nativeA != nativeB) return nativeA;
        return a.entry.name.size() < b.entry.name.size();
    });
    if (index_) {
        QList<Match> toCache = matches;
        if (toCache.size() > std::max(limit, 8)) toCache.resize(std::max(limit, 8));
        if (index_->queryCache.size() > 512) index_->queryCache.clear();
        index_->queryCache.insert(q, std::move(toCache));
    }
    if (matches.size() > limit) matches.resize(limit);
    return matches;
}

std::optional<DesktopEntryIndex::Match> DesktopEntryIndex::best(const QString &query) const {
    if (index_) {
        const QString q = normalizeQuery(query);
        if (q.size() < 2) return std::nullopt;
        if (const auto direct = index_->direct.constFind(q); direct != index_->direct.cend() && !direct->isEmpty()) {
            const FastIndex::ScoredRef &top = direct->first();
            return Match{entries_.at(top.index), top.score};
        }
    }
    const QList<Match> matches = search(query, 1);
    if (matches.isEmpty()) return std::nullopt;
    return matches.first();
}

double DesktopEntryIndex::score(const QString &query) const {
    if (index_) {
        const QString q = normalizeQuery(query);
        if (q.size() < 2) return 0.0;
        if (const auto direct = index_->direct.constFind(q); direct != index_->direct.cend() && !direct->isEmpty()) {
            return direct->first().score;
        }
    }
    const std::optional<Match> match = best(query);
    return match ? match->score : 0.0;
}

} // namespace nexa
