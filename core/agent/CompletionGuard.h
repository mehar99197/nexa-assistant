#pragma once

#include "core/ai/ChatStream.h"

#include <QSet>
#include <QString>

#include <optional>

namespace nexa {

// Policy / Strategy deciding whether a tool-free model turn actually finished the user's task or
// stopped prematurely mid-work — a common failure mode of smaller or lower-capability models that
// emit malformed <tool_call> markup, hit a token-length cutoff, or announce "Let me check…" /
// "Next I will…" without invoking the tool. Pure and deterministic; bounded by `maxContinuations`.
class CompletionGuard {
public:
    enum class Trigger {
        None,
        LengthCutoff,
        MalformedToolCall,
        UnfinishedAnnouncement,
    };

    struct Decision {
        Trigger trigger{Trigger::None};
        QString prompt;     // empty when trigger == None
    };

    static Decision evaluate(FinishReason reason, const QString &reply, const QSet<QString> &knownTools,
                             int consecutiveContinuations, int maxContinuations);

    // Strips trailing broken tool-call markup (<tool_call…, <function_calls…, [TOOL_CALLS]…) so
    // malformed tags are not dumped onto the chat view while the repair round runs.
    static QString cleanVisibleText(const QString &reply);
};

} // namespace nexa
