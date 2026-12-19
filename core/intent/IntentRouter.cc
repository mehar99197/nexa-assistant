#include "core/intent/IntentRouter.h"

#include <QRegularExpression>
#include <QSet>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// Deterministic, side-effect-safe fast-path tools that may be chained or pre-executed before an agent tail.
bool isChainableFastTool(const QString &toolName) {
    static const QSet<QString> allowed{
        u"open_app"_s, u"close_app"_s, u"set_volume"_s, u"mute"_s, u"media_control"_s,
        u"android_open_app"_s, u"android_volume"_s, u"android_media"_s, u"android_key"_s,
        u"android_tap"_s, u"android_swipe"_s, u"android_status"_s,
    };
    return allowed.contains(toolName);
}

struct ClauseSpan {
    qsizetype start{0};
    qsizetype end{0};
};

// Splits `text` on compound connectors outside quotes, preserving exact character offsets so the
// untouched remainder slice becomes `agentTail` verbatim.
QList<ClauseSpan> splitClauses(const QString &text) {
    static const QRegularExpression sep = [] {
        QRegularExpression re(
            u"(?:,\\s+then\\s+|\\s+(?:and\\s+then|and\\s+also|after\\s+that|afterwards|then|and)\\s+|\\s*;\\s*)"_s,
            QRegularExpression::CaseInsensitiveOption);
        re.optimize();
        return re;
    }();
    QList<ClauseSpan> spans;
    qsizetype pos = 0;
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
        if (m.capturedStart() > pos) spans.append(ClauseSpan{pos, m.capturedStart()});
        pos = m.capturedEnd();
    }
    if (pos < text.size()) spans.append(ClauseSpan{pos, text.size()});
    return spans;
}

// Wake words — "Nexa" and the name the user chose — and politeness that carry no meaning for matching
// ("hey jarvis, please open …").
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
            u"^(?:(?:hey|hi|ok|okay|yo)\\s+%1|%1|please|pls|kindly|can you|could you|would you|will you)"
            "(?:[\\s,:!.]+|$)"_s.arg(wake),
            QRegularExpression::CaseInsensitiveOption);
        builtFor = assistantName;
    }
    return expression;
}

const QRegularExpression &trailingFiller() {
    static const QRegularExpression expression(u"[\\s,]+(?:please|pls|for me|now|thanks|thank you)[\\s.!?]*$"_s,
                                               QRegularExpression::CaseInsensitiveOption);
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
    while (!normalized.isEmpty() && QStringView(u".!?").contains(normalized.back())) normalized.chop(1);
    return IntentInput{stripped, normalized.trimmed(), raw};
}

bool IntentRouter::isCompound(const QString &normalized) {
    static const QRegularExpression expression(u"\\b(?:and|then|after that|also|afterwards)\\b|[,;&]"_s);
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

    CompoundIntent plan;
    for (qsizetype i = 0; i < spans.size(); ++i) {
        const QString clause = input.text.mid(spans.at(i).start, spans.at(i).end - spans.at(i).start).trimmed();
        const IntentInput clauseInput = prepare(clause, assistantName_);
        std::optional<IntentMatch> matched;
        if (!clauseInput.normalized.isEmpty() && !isCompound(clauseInput.normalized)) {
            for (const auto &handler : handlers_) {
                std::optional<IntentMatch> candidate = handler->match(clauseInput);
                if (!candidate) continue;
                if (candidate->panic || candidate->control != Control::None || candidate->shareScreen.has_value()
                    || candidate->shareCamera.has_value() || candidate->forwardToAgent || candidate->toolName.isEmpty()) {
                    matched.reset();
                    break;
                }
                if (!isChainableFastTool(candidate->toolName)) {
                    matched.reset();
                    break;
                }
                if (available_ && !available_(candidate->toolName)) continue;
                matched = std::move(candidate);
                break;
            }
        }
        if (matched) {
            plan.steps.append(std::move(*matched));
        } else {
            plan.agentTail = input.text.mid(spans.at(i).start).trimmed();
            break;
        }
    }
    if (plan.steps.isEmpty()) return std::nullopt;
    return plan;
}

} // namespace nexa
