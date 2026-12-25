#include "core/intent/MemoryIntents.h"

#include <QJsonObject>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// The words as said, without the full stop at the end.
QString cleaned(QString text) {
    text = text.trimmed();
    while (!text.isEmpty() && QStringView(u".!۔").contains(text.back())) text.chop(1);
    return text.trimmed();
}

} // namespace

std::optional<IntentMatch> MemoryIntent::match(const IntentInput &input) const {
    static const QRegularExpression whatAboutMe(
        u"^(?:what (?:do|did) you (?:remember|know) about me"
        u"|what have you (?:remembered|saved|learned|learnt) about me"
        u"|what do you remember"
        u"|(?:tumhe|tumhain|aap\\s+ko)\\s+mere\\s+baare\\s+mein\\s+kya\\s+(?:yaad|pata)\\s+hai"
        u"|mere\\s+baare\\s+mein\\s+kya\\s+(?:yaad|pata)\\s+hai"
        u"|(?:تمہیں|آپ\\s+کو\\s+)?میرے\\s+بارے\\s+میں\\s+کیا\\s+(?:یاد|پتہ|معلوم)\\s+ہے)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (whatAboutMe.match(input.normalized).hasMatch()) {
        return IntentMatch{.toolName = u"search_memory"_s, .arguments = QJsonObject{}};
    }

    const QString said = input.raw.trimmed();
    if (said.endsWith(u'?') || said.endsWith(u'؟')) return std::nullopt; // "remember that time we met?" is a question

    // Pin / Unpin existing memory fast path: "pin memory about my office", "unpin memory m123456"
    static const QRegularExpression pinRe(
        u"^(pin|unpin)\\s+(?:the\\s+|my\\s+|that\\s+)?memory(?:\\s+(?:about|that))?\\s+(.+)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch pm = pinRe.match(said); pm.hasMatch()) {
        const QString what = cleaned(pm.captured(2));
        if (!what.isEmpty()) {
            const bool pinned = pm.captured(1).compare(u"pin"_s, Qt::CaseInsensitive) == 0;
            return IntentMatch{
                .toolName = u"pin_memory"_s,
                .arguments = QJsonObject{{u"query"_s, what}, {u"pinned"_s, pinned}},
                .verbatimPayload = true,
            };
        }
    }

    // Optional "[category]" tag and/or "pin and remember that ..."
    static const QRegularExpression remember(
        u"^(?:(?<pin>pin\\s+(?:and\\s+)?)?(?:remember|keep in mind|don'?t forget|do not forget)"
        u"(?:\\s*\\[(?<cat>[A-Za-z0-9_-]{1,24})\\])?\\s+that\\s+(?<en1>.+)"
        u"|(?<pin2>pin\\s+(?:and\\s+)?)?remember(?:\\s*\\[(?<cat2>[A-Za-z0-9_-]{1,24})\\])?\\s*:\\s*(?<en2>.+)"
        u"|(?<pin3>pin\\s+(?:and\\s+)?)?remember(?:\\s*\\[(?<cat3>[A-Za-z0-9_-]{1,24})\\])?\\s+(?<en3>(?:my|our|i'm|i am)\\s+.+)"
        u"|(?:yaad\\s+(?:rakho|rakhna)|یاد\\s+(?:رکھو|رکھنا))(?:\\s+(?:ke|keh|کہ))?\\s+(?<ur>.+))$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption
            | QRegularExpression::UseUnicodePropertiesOption);
    // A moment, not a fact: "remember that time we went to Lahore".
    static const QRegularExpression event(u"^(?:time|day|night|week|month|year|moment|trip|song|movie|film|place)\\b"_s,
                                          QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = remember.match(said); m.hasMatch()) {
        const QString fact = cleaned(m.captured(u"en1"_s) + m.captured(u"en2"_s) + m.captured(u"en3"_s)
                                     + m.captured(u"ur"_s));
        if (fact.isEmpty() || event.match(fact).hasMatch()) return std::nullopt;
        QJsonObject args{{u"text"_s, fact}, {u"origin"_s, u"asked"_s}};
        const QString cat = (m.captured(u"cat"_s) + m.captured(u"cat2"_s) + m.captured(u"cat3"_s)).trimmed();
        if (!cat.isEmpty()) args.insert(u"category"_s, cat.toLower());
        const bool pinned = !m.captured(u"pin"_s).isEmpty() || !m.captured(u"pin2"_s).isEmpty()
                            || !m.captured(u"pin3"_s).isEmpty();
        if (pinned) args.insert(u"pinned"_s, true);
        return IntentMatch{.toolName = u"remember"_s, .arguments = args, .verbatimPayload = true};
    }

    static const QRegularExpression forget(
        u"^(?:forget\\s+(?:that|about|what\\s+i\\s+(?:said|told\\s+you)\\s+about)\\s+(.+)"
        u"|(?:bhool\\s+jao|بھول\\s+جاؤ)(?:\\s+(?:ke|keh|کہ))?\\s+(.+))$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption
            | QRegularExpression::UseUnicodePropertiesOption);
    // "forget about it", "bhool jao isse": a shrug, not a memory to remove.
    static const QRegularExpression vague(
        u"^(?:it|that|this|them|him|her|everything|all|all of it|all that|me|you"
        u"|isse|isko|ye|yeh|sab|اسے|یہ|سب)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = forget.match(said); m.hasMatch()) {
        const QString what = cleaned(m.captured(1) + m.captured(2));
        if (what.isEmpty() || vague.match(what).hasMatch()) return std::nullopt;
        return IntentMatch{.toolName = u"forget"_s, .arguments = QJsonObject{{u"query"_s, what}}, .verbatimPayload = true};
    }
    return std::nullopt;
}

} // namespace nexa
