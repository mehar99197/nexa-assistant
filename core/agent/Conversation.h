#pragma once

#include "core/ai/ChatRequest.h"

#include <QList>
#include <QString>

namespace nexa {

// Chat history plus system prompt. buildRequest() keeps requests small by sending only the newest
// messages that fit the character budget; when a long coding/tool session exceeds the budget (and
// historyBudget >= kMinCompactionBudget without a fixed maxMessages sliding window), earlier turns
// are deterministically compacted into a structured checkpoint exchange preserving user goals,
// tool actions/files touched, and assistant conclusions instead of dropping earlier turns abruptly.
class Conversation {
public:
    static constexpr qsizetype kMinCompactionBudget = 400;

    explicit Conversation(QString systemPrompt = {});

    void setSystemPrompt(const QString &prompt) { systemPrompt_ = prompt; }
    const QString &systemPrompt() const { return systemPrompt_; }
    void setHistoryBudget(qsizetype chars);
    qsizetype historyBudget() const { return historyBudget_; }
    void setMaxMessages(qsizetype count);
    void setCompactionEnabled(bool enabled);
    bool compactionEnabled() const { return compactionEnabled_; }
    int compactionCount() const { return compactionCount_; }

    void addUser(const QString &text, const QList<ImageAttachment> &images = {});
    void addAssistant(const QString &text, const QList<ToolCall> &toolCalls = {});
    void addToolResult(const QString &callId, const QString &toolName, const QString &text);
    void setMessages(QList<ChatMessage> messages);
    void clear();

    const QList<ChatMessage> &messages() const { return messages_; }
    bool isEmpty() const { return messages_.isEmpty(); }

    // Only the newest message with images keeps them (older screenshots become a text note),
    // so a long session does not resend every image.
    ChatRequest buildRequest(const QString &model, const QList<ToolSpec> &tools = {}) const;
    // Pure deterministic summary of evicted earlier messages, public for direct unit testing.
    static QString compactSummary(const QList<ChatMessage> &evicted, qsizetype maxChars = 3200);
    // The text without the note buildRequest() leaves where it dropped an older message's images —
    // the same message, as far as a backend that already saw them is concerned.
    static QString withoutImageNotes(const QString &text);

private:
    qsizetype firstMessageInBudget(qsizetype budget, qsizetype fromIndex = 0) const;
    qsizetype findCompactionCut(qsizetype tailBudget) const;
    void resetCompactionCache() const;

    QString systemPrompt_;
    QList<ChatMessage> messages_;
    qsizetype historyBudget_{48'000};
    qsizetype maxMessages_{0};      // 0 = unlimited (budget + compaction); >0 caps Live Mode sliding window
    bool compactionEnabled_{true};
    mutable qsizetype compactedUpTo_{0};
    mutable QList<ChatMessage> compactedPrefix_;
    mutable int compactionCount_{0};
};

} // namespace nexa
