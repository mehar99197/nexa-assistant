#include "core/agent/CompletionGuard.h"

#include "core/tools/TextToolParser.h"

#include <QRegularExpression>
#include <QStringList>
#include <QStringView>

#include <algorithm>
#include <array>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

// True when the model is asking the user for permission, a setting toggle, or clarification — never
// auto-continue over a genuine question or consent request.
bool waitsForUser(const QString &trimmed) {
    if (trimmed.endsWith(u'?')) return true;
    static const QRegularExpression consentOrQuestion = [] {
        QRegularExpression re(
            u"\\b(?:share\\s+(?:your\\s+|my\\s+|the\\s+)?(?:screen|camera)|switch\\s+(?:share\\s+)?(?:screen|camera)\\s+on|"
            "turn\\s+on\\s+share\\s+(?:screen|camera)|cannot\\s+be\\s+done\\s+without|"
            "would\\s+you\\s+like\\s+me\\s+to|do\\s+you\\s+want\\s+me\\s+to|should\\s+i\\s+proceed|"
            "please\\s+(?:confirm|let\\s+me\\s+know|sign\\s+in|provide|enable))\\b"_s,
            QRegularExpression::CaseInsensitiveOption);
        re.optimize();
        return re;
    }();
    return consentOrQuestion.match(trimmed).hasMatch();
}

// Last non-empty line or sentence, where mid-task announcements appear.
QString tailClause(const QString &trimmed) {
    const qsizetype lastNewline = trimmed.lastIndexOf(u'\n');
    const QString lastLine = (lastNewline >= 0 ? trimmed.mid(lastNewline + 1) : trimmed).trimmed();
    return lastLine.isEmpty() ? trimmed : lastLine;
}

bool namesKnownToolWithIntent(const QString &trimmed, const QSet<QString> &knownTools) {
    static const QRegularExpression intentPrefix = [] {
        QRegularExpression re(
            u"\\b(?:let\\s+me|i\\s+will|i'll|going\\s+to|need\\s+to|now\\s+i(?:'ll|\\s+will)?)\\s+"
            "(?:call|use|run|invoke|execute|try)\\s+`?([a-z][a-z0-9_]{2,40})`?"_s,
            QRegularExpression::CaseInsensitiveOption);
        re.optimize();
        return re;
    }();
    QRegularExpressionMatchIterator it = intentPrefix.globalMatch(trimmed);
    while (it.hasNext()) {
        const QString candidate = it.next().captured(1).toLower();
        if (knownTools.contains(candidate)) return true;
    }
    return false;
}

bool isUnfinishedAnnouncement(const QString &reply, const QSet<QString> &knownTools) {
    const QString trimmed = reply.trimmed();
    if (trimmed.isEmpty() || waitsForUser(trimmed)) return false;

    const QString tail = tailClause(trimmed);

    // 1. Dangling action lead-in ending in ':' or ellipsis ("Let me check that:", "Step 2 — opening Chrome…").
    const bool danglingPunct = tail.endsWith(u':') || tail.endsWith(u"..."_s) || tail.endsWith(u'…');
    if (danglingPunct) {
        static const QRegularExpression danglingAction = [] {
            QRegularExpression re(
                u"\\b(?:let\\s+me|let's|i\\s+will|i'll|going\\s+to|now\\s+i|next[,\\s]+i|first[,\\s]+i|"
                "checking|opening|launching|running|executing|reading|taking|tapping|clicking|typing|"
                "searching|navigating|fetching|inspecting|verifying|creating|writing|proceeding|continuing|"
                "step\\s+\\d+)\\b"_s,
                QRegularExpression::CaseInsensitiveOption);
            re.optimize();
            return re;
        }();
        if (danglingAction.match(tail).hasMatch()) return true;
    }

    // 2. Explicitly announces calling a specific offered tool without emitting the call.
    if (namesKnownToolWithIntent(trimmed, knownTools)) return true;

    // 3. Short transitional narration ("Let me check the disk space.", "Okay, now I'll open YouTube on your phone.",
    //    "Step 2: Next I will read the file.") where the model stopped before calling the tool.
    if (trimmed.size() <= 280 && trimmed.count(u'\n') <= 3) {
        static const QRegularExpression pureIntent = [] {
            QRegularExpression re(
                u"^(?:(?:okay|ok|sure|alright|got\\s+it|understood|right|great|perfect)[,!.]?\\s+|"
                "(?:now|next|first|then)[,:\\s]+|step\\s+\\d+[:.\\s—-]+)*"
                "(?:let\\s+me|i\\s+will\\s+now|i'll\\s+now|now\\s+i\\s+will|now\\s+i'll|"
                "next[,\\s]+i\\s+will|next[,\\s]+i'll|i\\s+am\\s+going\\s+to|i'm\\s+going\\s+to)\\s+"
                "(?:check|run|execute|open|launch|start|read|inspect|look|take|capture|tap|click|type|press|"
                "search|navigate|browse|fetch|verify|create|write|save|list|get|set|call|use|pull|push|swipe|scroll)\\b"_s,
                QRegularExpression::CaseInsensitiveOption);
            re.optimize();
            return re;
        }();
        if (pureIntent.match(tail).hasMatch()) return true;
    }

    return false;
}

QString sampleToolList(const QSet<QString> &knownTools) {
    QStringList sorted = knownTools.values();
    sorted.sort();
    constexpr qsizetype kMaxSample = 14;
    if (sorted.size() <= kMaxSample) return sorted.join(u", "_s);
    return sorted.mid(0, kMaxSample).join(u", "_s) + u", …"_s;
}

} // namespace

CompletionGuard::Decision CompletionGuard::evaluate(FinishReason reason, const QString &reply,
                                                    const QSet<QString> &knownTools, int consecutiveContinuations,
                                                    int maxContinuations) {
    if (maxContinuations <= 0 || consecutiveContinuations >= maxContinuations || knownTools.isEmpty()) {
        return {};
    }

    if (reason == FinishReason::Length) {
        return Decision{
            Trigger::LengthCutoff,
            u"[System: Your previous response was cut off by the output length limit before finishing. "
            "Continue immediately from where you stopped: invoke the next required tool now, or finish your "
            "concise final answer if every requested action has already been executed.]"_s,
        };
    }

    if (TextToolParser::hasToolMarkup(reply)) {
        return Decision{
            Trigger::MalformedToolCall,
            u"[System: Your last reply contained a tool call that could not be parsed or named an unknown tool. "
            "Re-issue the call now using valid double-quoted JSON and an exact offered tool name (%1) — for example "
            "<tool_call>{\"name\": \"TOOL_NAME\", \"arguments\": {}}</tool_call> — or give your final answer if "
            "every step is already complete.]"_s.arg(sampleToolList(knownTools)),
        };
    }

    if (isUnfinishedAnnouncement(reply, knownTools)) {
        return Decision{
            Trigger::UnfinishedAnnouncement,
            u"[System: You announced an action without invoking any tool. Do not stop mid-task — call the required "
            "tool right now to carry out the remaining steps, and stop only once the user's request is verified "
            "complete (or explain clearly if no tool is needed).]"_s,
        };
    }

    return {};
}

QString CompletionGuard::cleanVisibleText(const QString &reply) {
    static constexpr std::array<QStringView, 6> kMarkers{
        u"<tool_call",
        u"<tool_use",
        u"<|tool_call|>",
        u"<function_calls",
        u"<antml:function_calls",
        u"[TOOL_CALLS]",
    };
    const QStringView view(reply);
    qsizetype cut = view.size();
    for (const QStringView marker : kMarkers) {
        if (const qsizetype idx = view.indexOf(marker); idx >= 0 && idx < cut) cut = idx;
    }
    return view.left(cut).trimmed().toString();
}

} // namespace nexa
