#include "WakeWordParser.h"

#include <QRegularExpression>
#include <QStringList>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString cleanTrailingCommand(QString raw) {
    static const QRegularExpression kLeadPunct(uR"(^[\s,.:;!?–—-]+)"_s);
    static const QRegularExpression kLeadFiller(uR"(^(?:please|plz|can you|could you|kindly|zara)\s+)"_s,
                                                QRegularExpression::CaseInsensitiveOption);
    raw = raw.trimmed();
    raw.remove(kLeadPunct);
    raw = raw.trimmed();
    // Only strip leading filler if an actual command follows it (keep "please" if alone).
    const QRegularExpressionMatch m = kLeadFiller.match(raw);
    if (m.hasMatch() && !raw.mid(m.capturedLength()).trimmed().isEmpty()) {
        raw = raw.mid(m.capturedLength()).trimmed();
    }
    return raw;
}

} // namespace

WakeParseResult WakeWordParser::parse(const QString &utterance) {
    const QString trimmed = utterance.trimmed();
    if (trimmed.isEmpty()) return {};

    // Case 1: Explicit greeting + wake name anywhere near the start (allowing brief filler like "um", "uh").
    // Accepts common Android ASR phonetic slips for "Nexa" (naksa, neksa, nexo, nexon, next a, nexus).
    static const QRegularExpression kGreetingWake(
        uR"(^(?:(?:um+|uh+|oh+|well|so|listen|suno|bhai|yaar)\s+){0,2}((?:hey|hay|he|hi|hello|ok|okay|yo|oye|ae)\s+(?:nexa|naksa|neksa|nexo|nexon|next\s*a|nexus))(?:\b|[\s,.:;!?–—-]+|$)(.*)$)"_s,
        QRegularExpression::CaseInsensitiveOption);

    if (const QRegularExpressionMatch m = kGreetingWake.match(trimmed); m.hasMatch()) {
        WakeParseResult res;
        res.matched = true;
        res.matchedPhrase = m.captured(1).simplified().toLower();
        res.command = cleanTrailingCommand(m.captured(2));
        res.hasCommand = !res.command.isEmpty();
        return res;
    }

    // Case 2: Bare "Nexa" (or close phonetic match) right at the start of the utterance.
    // We intentionally do NOT accept bare "nexus" or "next" alone without a greeting to avoid false wakes.
    static const QRegularExpression kBareWake(
        uR"(^(nexa|naksa|neksa)(?:\b|[\s,.:;!?–—-]+|$)(.*)$)"_s,
        QRegularExpression::CaseInsensitiveOption);

    if (const QRegularExpressionMatch m = kBareWake.match(trimmed); m.hasMatch()) {
        WakeParseResult res;
        res.matched = true;
        res.matchedPhrase = m.captured(1).simplified().toLower();
        res.command = cleanTrailingCommand(m.captured(2));
        res.hasCommand = !res.command.isEmpty();
        return res;
    }

    return {};
}

} // namespace nexa
