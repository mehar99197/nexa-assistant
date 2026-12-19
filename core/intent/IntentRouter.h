#pragma once

#include "core/intent/IIntentHandler.h"

#include <QList>
#include <QString>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace nexa {

// Result of splitting a compound command ("openchrome and check assaignments", "open firefox and mute")
// into leading deterministic O(1) fast-path actions and an optional agent tail.
struct CompoundIntent {
    QList<IntentMatch> steps;   // deterministic non-control tool steps to execute immediately in order
    QString agentTail;          // empty when all clauses are fast-path; non-empty when the remainder needs the Agent
};

// Chain of Responsibility over deterministic handlers that turn common phrases into tool calls in
// well under a millisecond, so "open firefox" never waits for a model. The first handler that
// matches wins; matches whose tool is not registered are skipped, and compound requests
// ("open x and do y") are left to routeCompound() or the agent.
class IntentRouter {
public:
    using ToolAvailable = std::function<bool(const QString &toolName)>;

    explicit IntentRouter(ToolAvailable available = {});

    void add(std::unique_ptr<IIntentHandler> handler);
    std::optional<IntentMatch> route(const QString &text) const;
    std::optional<CompoundIntent> routeCompound(const QString &text) const;

    // The wake name the user chose ("Jarvis"): taken off the start of a request like "hey nexa".
    void setAssistantName(const QString &name) { assistantName_ = name; }

    static IntentInput prepare(const QString &text, const QString &assistantName = QStringLiteral("Nexa"));
    static bool isCompound(const QString &normalized);

private:
    ToolAvailable available_;
    QString assistantName_{QStringLiteral("Nexa")};
    std::vector<std::unique_ptr<IIntentHandler>> handlers_;
};

} // namespace nexa
