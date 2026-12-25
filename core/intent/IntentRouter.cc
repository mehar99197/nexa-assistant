#include "core/intent/IntentRouter.h"

#include <QRegularExpression>
#include <QSet>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// Deterministic, side-effect-safe fast-path tools that may be chained or pre-executed before an agent tail.
bool isChainableFastTool(const QString &toolName) {
    static const QSet<QString> allowed{
        u"open_app"_s,       u"close_app"_s,      u"set_volume"_s,     u"mute"_s,
        u"media_control"_s,  u"set_timer"_s,      u"cancel_timer"_s,   u"add_reminder"_s,
        u"list_proactive"_s, u"remove_proactive"_s,
        u"remember"_s,       u"forget"_s,         u"search_memory"_s,  u"pin_memory"_s,
        u"android_open_app"_s, u"android_volume"_s, u"android_media"_s, u"android_key"_s,
        u"android_tap"_s,    u"android_swipe"_s,  u"android_status"_s,
    };
    return allowed.contains(toolName);
}

struct ClauseSpan {
    qsizetype start{0};
    qsizetype end{0};
    bool sequenceBreakBefore{false};
};

// Splits `text` on English, Roman-Urdu, and Urdu Nastaliq compound connectors outside quotes,
// preserving exact character offsets so any untouched remainder slice becomes `agentTail` verbatim.
QList<ClauseSpan> splitClauses(const QString &text) {
    static const QRegularExpression sep = [] {
        QRegularExpression re(
            u"(?:[,،]\\s+(?:then|phir|پھر)\\s+"
            u"|\\s+(?:and\\s+then|and\\s+also|after\\s+that|afterwards|then|and"
            u"|aur\\s+phir|us\\s*ke\\s+baad|is\\s*ke\\s+baad|phir|aur"
            u"|اور\\s+پھر|اس\\s+کے\\s+بعد|پھر|اور)\\s+"
            u"|\\s*[;؛]\\s*)"_s,
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        re.optimize();
        return re;
    }();
    QList<ClauseSpan> spans;
    qsizetype pos = 0;
    bool nextIsSequenceBreak = false;
    auto it = sep.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        // Skip separators inside quotes.
        bool inSingle = false;
        bool inDouble = false;
        for (qsizetype i = 0; i < m.capturedStart(); ++i) {
            const QChar c = text.at(i);
            if (c == u'"' && !inSingle) inDouble = !inDouble;
            else if (c == u'\'' && !inDouble) inSingle = !inSingle;
        }
        if (inSingle || inDouble) continue;
        if (m.capturedStart() > pos) {
            spans.append(ClauseSpan{pos, m.capturedStart(), nextIsSequenceBreak});
        }
        const QString tok = m.captured(0).trimmed().toLower();
        const bool coordinating = (tok == u"and"_s || tok == u"aur"_s || tok == u"اور"_s);
        nextIsSequenceBreak = !coordinating;
        pos = m.capturedEnd();
    }
    if (pos < text.size()) spans.append(ClauseSpan{pos, text.size(), nextIsSequenceBreak});
    return spans;
}

// Wake words — "Nexa" and the name the user chose — and English/Urdu politeness that carry no meaning for matching
// ("hey jarvis, please open …", "nexa zara firefox kholo").
const QRegularExpression &leadingFiller(const QString &assistantName) {
    thread_local QString builtFor;
    thread_local QRegularExpression expression;
    if (builtFor != assistantName || !expression.isValid() || expression.pattern().isEmpty()) {
        QStringList names{u"nexa"_s};
        const QString name = assistantName.simplified().toLower();
        if (!name.isEmpty() && name != u"nexa"_s) {
            names.prepend(QRegularExpression::escape(name).replace(u"\\ "_s, u"\\s+"_s));
        }
        const QString wake = u"(?:%1)"_s.arg(names.join(u'|'));
        expression = QRegularExpression(
            u"^(?:(?:hey|hi|ok|okay|yo|suno|acha|achha|accha|سنو|اچھا)\\s+%1|%1"
            u"|please|pls|plz|kindly|can you|could you|would you|will you"
            u"|zara|bara-?e-?karam|meherbani(?:\\s+kar\\s+ke)?|ذرا|براہ\\s*کرم|مہربانی)"
            u"(?:[\\s,:!.،]+|$)"_s.arg(wake),
            QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
        builtFor = assistantName;
    }
    return expression;
}

const QRegularExpression &trailingFiller() {
    static const QRegularExpression expression(
        u"[\\s,،]+(?:please|pls|plz|for me|now|thanks|thank you|shukriya|meherbani|شکریہ|مہربانی)[\\s.!?۔؟]*$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return expression;
}

} // namespace

IntentRouter::IntentRouter(ToolAvailable available) : available_(std::move(available)) {}

void IntentRouter::add(std::unique_ptr<IIntentHandler> handler) {
    handlers_.push_back(std::move(handler));
}

IntentInput IntentRouter::prepare(const QString &text, const QString &assistantName) {
    const QRegularExpression &leading = leadingFiller(assistantName);
    QString raw = text.trimmed();
    for (bool changed = true; changed;) {
        const QString before = raw;
        raw.remove(leading);
        raw = raw.trimmed();
        changed = raw != before;
    }

    QString stripped = raw;
    for (bool changed = true; changed;) {
        const QString before = stripped;
        stripped.remove(leading);
        stripped.remove(trailingFiller());
        stripped = stripped.trimmed();
        changed = stripped != before;
    }

    QString normalized = stripped.toLower().simplified();
    while (!normalized.isEmpty() && QStringView(u".!?۔؟").contains(normalized.back())) normalized.chop(1);
    return IntentInput{stripped, normalized.trimmed(), raw};
}

bool IntentRouter::isCompound(const QString &normalized) {
    static const QRegularExpression expression(
        u"\\b(?:and|then|after that|also|afterwards|aur phir|uske baad|us ke baad|iske baad|phir|aur)\\b"
        u"|(?:^|\\s)(?:اور\\s+پھر|اس\\s+کے\\s+بعد|پھر|اور)(?:\\s|$)"
        u"|[,;&؛]"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    return expression.match(normalized).hasMatch();
}

std::optional<IntentMatch> IntentRouter::route(const QString &text) const {
    const IntentInput input = prepare(text, assistantName_);
    if (input.normalized.isEmpty()) return std::nullopt;
    for (const auto &handler : handlers_) {
        std::optional<IntentMatch> match = handler->match(input);
        if (!match) continue;
        if (!match->panic && match->control == Control::None && !match->verbatimPayload && isCompound(input.normalized)) {
            return std::nullopt;
        }
        if (!match->toolName.isEmpty() && available_ && !available_(match->toolName)) continue;
        return match;
    }
    return std::nullopt;
}

std::optional<CompoundIntent> IntentRouter::routeCompound(const QString &text) const {
    const IntentInput input = prepare(text, assistantName_);
    if (input.normalized.isEmpty() || !isCompound(input.normalized)) return std::nullopt;

    const QList<ClauseSpan> spans = splitClauses(input.text);
    if (spans.size() < 2) return std::nullopt;

    auto matchChainable = [this](const IntentInput &clauseInput, bool allowVerbatimCompound) -> std::optional<IntentMatch> {
        if (clauseInput.normalized.isEmpty()) return std::nullopt;
        const bool compound = isCompound(clauseInput.normalized);
        if (compound && !allowVerbatimCompound) return std::nullopt;
        for (const auto &handler : handlers_) {
            std::optional<IntentMatch> candidate = handler->match(clauseInput);
            if (!candidate) continue;
            if (compound && !candidate->verbatimPayload) continue;
            if (candidate->panic || candidate->control != Control::None || candidate->shareScreen.has_value()
                || candidate->shareCamera.has_value() || candidate->forwardToAgent || candidate->toolName.isEmpty()) {
                return std::nullopt;
            }
            if (!isChainableFastTool(candidate->toolName)) return std::nullopt;
            if (available_ && !available_(candidate->toolName)) continue;
            return candidate;
        }
        return std::nullopt;
    };

    CompoundIntent plan;
    for (qsizetype i = 0; i < spans.size(); ++i) {
        const QString clause = input.text.mid(spans.at(i).start, spans.at(i).end - spans.at(i).start).trimmed();
        const IntentInput clauseInput = prepare(clause, assistantName_);
        std::optional<IntentMatch> matched = matchChainable(clauseInput, /*allowVerbatimCompound=*/false);

        // A verbatim-payload fast tool (e.g. `remember` or `add_reminder`) may contain coordinating
        // "and"/"aur"/"اور" inside its user payload ("open chrome and remember that Sara and Ali live in Lahore",
        // "open chrome and remind me to buy milk and bread in 10 minutes"). Extend greedily across subsequent
        // coordinating spans up to any explicit sequence break (";", "then", "aur phir") or next fast-path clause.
        if (!matched || matched->verbatimPayload) {
            qsizetype maxJ = i;
            for (qsizetype k = i + 1; k < spans.size(); ++k) {
                if (spans.at(k).sequenceBreakBefore) break;
                const QString kClause = input.text.mid(spans.at(k).start, spans.at(k).end - spans.at(k).start).trimmed();
                if (matchChainable(prepare(kClause, assistantName_), /*allowVerbatimCompound=*/false).has_value()) {
                    break;
                }
                maxJ = k;
            }
            for (qsizetype j = maxJ; j > i; --j) {
                const QString extended =
                    input.text.mid(spans.at(i).start, spans.at(j).end - spans.at(i).start).trimmed();
                if (std::optional<IntentMatch> verbatimMatch =
                        matchChainable(prepare(extended, assistantName_), /*allowVerbatimCompound=*/true);
                    verbatimMatch && verbatimMatch->verbatimPayload) {
                    matched = std::move(verbatimMatch);
                    i = j;
                    break;
                }
            }
        }

        if (matched) {
            plan.steps.append(std::move(*matched));
        } else {
            plan.agentTail = input.text.mid(spans.at(i).start).trimmed();
            break;
        }
    }
    if (plan.steps.isEmpty() || (plan.steps.size() == 1 && plan.agentTail.isEmpty())) return std::nullopt;
    return plan;
}

} // namespace nexa
