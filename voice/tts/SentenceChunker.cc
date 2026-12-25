#include "voice/tts/SentenceChunker.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// A partial line longer than this is spoken up to its last comma or space, so a long sentence
// does not hold back the speech.
constexpr qsizetype kMaxPartial = 320;
constexpr qsizetype kMinSplit = 80;
// Eager first-clause streaming (~40 chars): before any audio has started playing for a reply, flush
// the opening clause as soon as a natural clause boundary (or ~76-char unpunctuated word break)
// arrives so time-to-first-voice drops without chopping subsequent sentences.
constexpr qsizetype kFirstClauseMin = 36;
constexpr qsizetype kFirstClauseMinSpeakable = 30;
constexpr qsizetype kFirstClauseFallbackTrigger = 76;
constexpr qsizetype kFirstClauseFallbackMaxCut = 68;

bool isTerminator(QChar c) {
    return c == u'.' || c == u'!' || c == u'?' || c == u'…' || c == u'。' || c == u'！' || c == u'？'
           || c == u'\u06D4' || c == u'\u061F';   // Urdu full stop (۔) and Arabic/Urdu question mark (؟)
}

// Characters that may follow a terminator and still belong to the sentence: ."  !)  ?**
bool isCloser(QChar c) {
    return isTerminator(c) || QStringView(u"\"')]}*_`”’»").contains(c);
}

// Characters to skip when looking at what starts the next sentence.
bool isOpener(QChar c) {
    return c.isSpace() || QStringView(u"*_`#>-\"'“‘«([").contains(c);
}

bool isAbbreviation(QStringView text, qsizetype dot) {
    static const QSet<QString> known{u"mr"_s, u"mrs"_s, u"ms"_s, u"dr"_s, u"prof"_s, u"sr"_s, u"jr"_s,
                                     u"st"_s, u"vs"_s, u"etc"_s, u"e.g"_s, u"i.e"_s, u"no"_s, u"fig"_s,
                                     u"approx"_s, u"inc"_s, u"ltd"_s, u"co"_s, u"mt"_s, u"cf"_s};
    qsizetype start = dot;
    while (start > 0 && (text[start - 1].isLetter() || text[start - 1] == u'.')) --start;
    const QStringView word = text.sliced(start, dot - start);
    if (word.size() == 1 && word[0].isUpper()) return true;     // an initial: "J. Smith"
    return known.contains(word.toString().toLower());
}

// "1." / "12." at the start: list numbering, not a sentence.
bool isListNumber(QStringView text, qsizetype dot) {
    const QStringView before = text.first(dot).trimmed();
    return !before.isEmpty() && before.size() <= 3
        && std::all_of(before.begin(), before.end(), [](QChar c) { return c.isDigit(); });
}

// True when `pos` lies inside an unclosed inline code span (`...`) or Markdown link (`[...](...)` / `[...][...]`),
// where splitting mid-token would leave broken markup across chunks.
bool isInsideInlineConstruct(QStringView text, qsizetype pos) {
    bool inCode = false;
    int bracketDepth = 0;
    QChar linkClose;
    const qsizetype limit = std::min(pos, text.size());
    for (qsizetype i = 0; i < limit; ++i) {
        const QChar c = text[i];
        if (c == u'`') {
            inCode = !inCode;
            continue;
        }
        if (inCode) continue;
        if (!linkClose.isNull()) {
            if (c == linkClose || (linkClose == u')' && c.isSpace())) linkClose = QChar();
            continue;
        }
        if (c == u'[') {
            ++bracketDepth;
        } else if (c == u']' && bracketDepth > 0) {
            --bracketDepth;
            if (bracketDepth == 0 && i + 1 < text.size()) {
                if (text[i + 1] == u'(') linkClose = u')';
                else if (text[i + 1] == u'[') linkClose = u']';
            }
        }
    }
    return inCode || bracketDepth > 0 || !linkClose.isNull();
}

// End (exclusive) of the first complete sentence in `text`, or -1. Unless `final`, a sentence
// only counts once the text after it shows that it really ended (not "e.g. this"), and never
// tears an unclosed inline Markdown link or inline code span in half mid-stream.
qsizetype sentenceEnd(QStringView text, bool final) {
    const qsizetype size = text.size();
    for (qsizetype i = 0; i < size; ++i) {
        if (!isTerminator(text[i])) continue;
        if (text[i] == u'.' && isListNumber(text, i)) continue;
        if (!final && isInsideInlineConstruct(text, i)) continue;
        qsizetype end = i + 1;
        while (end < size && isCloser(text[end])) ++end;
        if (end == size) return final ? end : -1;
        if (!text[end].isSpace()) continue;            // 3.14, example.com, v1.2
        qsizetype next = end;
        while (next < size && isOpener(text[next])) ++next;
        if (next == size) return final ? end : -1;
        if (text[next].isLower()) continue;            // "e.g. this", "approx. three"
        if (text[i] == u'.' && isAbbreviation(text, i)) continue;
        return end;
    }
    return final && !text.trimmed().isEmpty() ? size : -1;
}

// Where to cut a long partial line: after its last clause separator, else its last space.
qsizetype softBreak(QStringView text) {
    const QStringView window = text.first(kMaxPartial);
    for (const QStringView separator : {QStringView(u", "), QStringView(u"; "), QStringView(u": "),
                                        QStringView(u"\u060C "), QStringView(u"\u061B "),
                                        QStringView(u" – "), QStringView(u" — ")}) {
        const qsizetype at = window.lastIndexOf(separator);
        if (at >= kMinSplit) return at + 1;
    }
    const qsizetype space = window.lastIndexOf(u' ');
    if (space >= kMinSplit) return space;
    if (kMaxPartial < text.size() && text[kMaxPartial - 1].isHighSurrogate() && text[kMaxPartial].isLowSurrogate()) {
        return kMaxPartial - 1;
    }
    return kMaxPartial;
}

bool hasWordAfter(QStringView text, qsizetype pos) {
    while (pos < text.size() && text[pos].isSpace()) ++pos;
    return pos < text.size();
}

// Earliest natural ~40-char opening clause break when no full sentence has ended yet, or -1.
qsizetype eagerFirstClauseEnd(QStringView text, bool continuation) {
    if (text.size() < kFirstClauseMin) return -1;

    struct ClauseSep {
        QStringView token;
        qsizetype keepChars;
    };
    static constexpr ClauseSep kSeps[] = {
        {u", ", 1},      {u"; ", 1},      {u": ", 1},
        {u"\u060C ", 1}, {u"\u061B ", 1}, // Urdu comma (، ) and semicolon (؛ )
        {u" — ", 0},     {u" – ", 0},     {u" - ", 0},
    };

    qsizetype bestCut = -1;
    qsizetype bestAt = text.size();
    for (const ClauseSep &sep : kSeps) {
        qsizetype from = kFirstClauseMin;
        while (from < text.size()) {
            const qsizetype at = text.indexOf(sep.token, from);
            if (at < 0 || at >= bestAt) break;
            const qsizetype afterSep = at + sep.token.size();
            if (!isInsideInlineConstruct(text, at) && hasWordAfter(text, afterSep)) {
                const qsizetype cut = at + sep.keepChars;
                if (SentenceChunker::speakable(text.first(cut), continuation).size() >= kFirstClauseMinSpeakable) {
                    bestAt = at;
                    bestCut = cut;
                    break;
                }
            }
            from = at + 1;
        }
    }
    if (bestCut > 0) return bestCut;

    // Fallback for long unpunctuated opening streams: break before a natural connector word or last space <= 68 chars.
    if (text.size() >= kFirstClauseFallbackTrigger
        && SentenceChunker::speakable(text, continuation).size() >= kFirstClauseFallbackMaxCut) {
        const QStringView window = text.first(std::min(text.size(), kFirstClauseFallbackMaxCut));
        for (const QStringView word : {QStringView(u" and "),     QStringView(u" or "),      QStringView(u" but "),
                                       QStringView(u" because "), QStringView(u" while "),   QStringView(u" so "),
                                       QStringView(u" to "),      QStringView(u" for "),     QStringView(u" with "),
                                       QStringView(u" that "),    QStringView(u" which "),   QStringView(u" aur "),
                                       QStringView(u" اور ")}) {
            const qsizetype at = window.lastIndexOf(word, -1, Qt::CaseInsensitive);
            if (at >= kFirstClauseMin && !isInsideInlineConstruct(text, at)
                && hasWordAfter(text, at + word.size())
                && SentenceChunker::speakable(text.first(at), continuation).size() >= kFirstClauseMinSpeakable) {
                return at;
            }
        }
        for (qsizetype at = window.size() - 1; at >= kFirstClauseMin; --at) {
            if (window[at] == u' ' && !isInsideInlineConstruct(text, at) && hasWordAfter(text, at + 1)
                && SentenceChunker::speakable(text.first(at), continuation).size() >= kFirstClauseMinSpeakable) {
                return at;
            }
        }
    }
    return -1;
}

bool isFence(QStringView line) {
    const QStringView trimmed = line.trimmed();
    return trimmed.startsWith(u"```") || trimmed.startsWith(u"~~~");
}

} // namespace

SentenceChunker::SentenceChunker(bool eagerFirstClause) : eagerFirstClause_(eagerFirstClause) {}

QStringList SentenceChunker::feed(QStringView delta) {
    QStringList out;
    line_.append(delta);
    qsizetype newline;
    while ((newline = line_.indexOf(u'\n')) >= 0) {
        const QString line = line_.left(newline);
        line_.remove(0, newline + 1);
        takeLine(line, out);
    }
    takePartial(out);
    return out;
}

QStringList SentenceChunker::finish() {
    QStringList out;
    if (!line_.isEmpty()) takeLine(std::exchange(line_, {}), out);
    reset();
    return out;
}

void SentenceChunker::reset() {
    line_.clear();
    continuation_ = false;
    inFence_ = false;
    firstEmitted_ = false;
}

void SentenceChunker::takeLine(const QString &line, QStringList &out) {
    const bool continuation = std::exchange(continuation_, false);
    if (isFence(line) && !continuation) {
        inFence_ = !inFence_;
        return;
    }
    if (inFence_) return;
    // Headings, list items and table rows are cleaned as a whole line first.
    QString text = speakable(line, continuation);
    for (qsizetype end; !text.isEmpty() && (end = sentenceEnd(text, true)) > 0;) {
        emitSentence(QStringView(text).first(end), out);
        text = text.sliced(end).trimmed();
    }
}

void SentenceChunker::takePartial(QStringList &out) {
    if (inFence_ || line_.isEmpty()) return;
    const QStringView start = QStringView(line_).trimmed();
    // Possibly the start of a code fence or a table row: wait for the whole line.
    if (!continuation_ && (start.startsWith(u'`') || start.startsWith(u'~') || start.startsWith(u'|'))) return;

    for (;;) {
        qsizetype end = sentenceEnd(line_, false);
        if (end < 0 && eagerFirstClause_ && !firstEmitted_) {
            end = eagerFirstClauseEnd(line_, continuation_);
        }
        if (end < 0 && line_.size() > kMaxPartial) end = softBreak(line_);
        if (end < 0) return;
        const QString sentence = line_.left(end);
        line_.remove(0, end);
        while (!line_.isEmpty() && line_.front().isSpace()) line_.remove(0, 1);
        emitSentence(speakable(sentence, std::exchange(continuation_, true)), out);
    }
}

void SentenceChunker::emitSentence(QStringView text, QStringList &out) {
    const QString sentence = text.trimmed().toString();
    if (!sentence.isEmpty()) {
        out.append(sentence);
        firstEmitted_ = true;
    }
}

QString SentenceChunker::speakable(QStringView markdown, bool continuation) {
    static const QRegularExpression htmlComment(u"<!--[\\s\\S]*?-->"_s);
    static const QRegularExpression heading(u"^#{1,6}\\s+"_s);
    static const QRegularExpression quote(u"^(?:>\\s?)+"_s);
    static const QRegularExpression calloutBadge(
        u"\\[!(?:NOTE|TIP|IMPORTANT|WARNING|CAUTION)\\]\\s*"_s, QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression footnoteDef(u"^\\[\\^[A-Za-z0-9_-]+\\]:\\s*"_s);
    static const QRegularExpression footnoteRef(u"\\[\\^[A-Za-z0-9_-]+\\]"_s);
    static const QRegularExpression bullet(u"^[-*+]\\s+(?:\\[[ xX]\\]\\s+)?"_s);
    static const QRegularExpression numbered(u"^\\d{1,3}[.)]\\s+"_s);
    static const QRegularExpression rule(u"^(?:[-*_]\\s*){3,}$"_s);
    static const QRegularExpression tableSeparator(u"^\\|?[\\s:|-]+\\|?$"_s);
    static const QRegularExpression image(u"!\\[([^\\]]*)\\]\\([^)]*\\)"_s);
    static const QRegularExpression link(u"\\[([^\\]]+)\\]\\([^)]*\\)"_s);
    static const QRegularExpression refLink(u"\\[([^\\]]+)\\]\\[[^\\]]*\\]"_s);
    static const QRegularExpression autolink(u"<(https?://[^>\\s]+)>"_s);
    static const QRegularExpression url(u"https?://(?:www\\.)?([^/\\s)\\]>]+)[^\\s)\\]>]*"_s);
    static const QRegularExpression html(u"</?[A-Za-z][^>]*>"_s);
    static const QRegularExpression unixDeepPathWithLine(
        u"(?<![A-Za-z0-9_:/])(?:~|\\.\\.)?(?:/[A-Za-z0-9._-]+){2,}/([A-Za-z0-9._-]+)(?::|#L)(\\d+)(?:-L?\\d+|:\\d+)?"_s);
    static const QRegularExpression unixDeepPath(
        u"(?<![A-Za-z0-9_:/])(?:~|\\.\\.)?(?:/[A-Za-z0-9._-]+){2,}/([A-Za-z0-9._-]+)"_s);
    static const QRegularExpression winDeepPathWithLine(
        u"\\b[A-Za-z]:(?:\\\\[A-Za-z0-9._-]+){2,}\\\\([A-Za-z0-9._-]+)(?::|#L)(\\d+)(?:-L?\\d+|:\\d+)?"_s);
    static const QRegularExpression winDeepPath(
        u"\\b[A-Za-z]:(?:\\\\[A-Za-z0-9._-]+){2,}\\\\([A-Za-z0-9._-]+)"_s);
    static const QRegularExpression uuidRe(
        u"\\b([0-9a-fA-F]{8})-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}\\b"_s);
    static const QRegularExpression hexHashRe(u"\\b([0-9a-fA-F]{7})[0-9a-fA-F]{25,57}\\b"_s);
    static const QRegularExpression asciiArrow(u"(?<=\\S)\\s+(?:->|=>|-->|==>)\\s+(?=\\S)"_s);
    static const QRegularExpression unicodeArrow(u"(?<=\\S)\\s*→\\s*(?=\\S)"_s);
    static const QRegularExpression strongOrStrike(u"\\*\\*|__|~~"_s);
    static const QRegularExpression edgeEmphasis(u"(?<!\\w)[*_]+|[*_]+(?!\\w)"_s);

    QString text = markdown.trimmed().toString();
    text.remove(htmlComment);
    if (!continuation) {
        if (rule.match(text).hasMatch()) return {};
        text.remove(footnoteDef);
        text.remove(heading).remove(quote);
        text.remove(calloutBadge);
        text.remove(bullet).remove(numbered);
        if (text.startsWith(u'|')) {
            if (tableSeparator.match(text).hasMatch()) return {};
            QStringList cells;
            for (const QString &cell : text.split(u'|', Qt::SkipEmptyParts)) {
                if (!cell.trimmed().isEmpty()) cells.append(cell.trimmed());
            }
            text = cells.join(u", "_s);
        }
    } else {
        text.remove(calloutBadge);
    }
    text.remove(footnoteRef);
    text.replace(image, u"\\1"_s);
    text.replace(link, u"\\1"_s);
    text.replace(refLink, u"\\1"_s);
    text.replace(autolink, u"\\1"_s);
    text.replace(url, u"\\1"_s);
    text.replace(html, u" "_s);
    text.replace(u"&nbsp;"_s, u" "_s, Qt::CaseInsensitive);
    text.replace(u"&amp;"_s, u" and "_s, Qt::CaseInsensitive);
    text.replace(u"&rarr;"_s, u" to "_s, Qt::CaseInsensitive);
    text.replace(u"&mdash;"_s, u" — "_s, Qt::CaseInsensitive);
    text.replace(u"&ndash;"_s, u" – "_s, Qt::CaseInsensitive);
    text.replace(u"&lt;"_s, u"<"_s, Qt::CaseInsensitive);
    text.replace(u"&gt;"_s, u">"_s, Qt::CaseInsensitive);
    text.replace(u"&quot;"_s, u"\""_s, Qt::CaseInsensitive);
    text.replace(u"&#39;"_s, u"'"_s, Qt::CaseInsensitive);
    text.replace(u"&apos;"_s, u"'"_s, Qt::CaseInsensitive);
    text.replace(unixDeepPathWithLine, u"\\1, line \\2"_s);
    text.replace(unixDeepPath, u"\\1"_s);
    text.replace(winDeepPathWithLine, u"\\1, line \\2"_s);
    text.replace(winDeepPath, u"\\1"_s);
    text.replace(uuidRe, u"\\1"_s);
    text.replace(hexHashRe, u"\\1"_s);
    text.replace(asciiArrow, u" to "_s);
    text.replace(unicodeArrow, u" to "_s);
    text.remove(u'`');
    text.remove(strongOrStrike);
    text.remove(edgeEmphasis);
    return text.simplified();
}

} // namespace nexa
