#include "core/agent/Conversation.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString imageNote(qsizetype count) {
    return QStringLiteral("\n[%1 earlier image(s) omitted]").arg(count);
}

// Rough size estimate; images count as a fixed cost because they are sent downscaled.
constexpr qsizetype kImageCost = 4'000;

qsizetype weight(const ChatMessage &message) {
    qsizetype total = message.text.size() + message.images.size() * kImageCost;
    for (const ToolCall &call : message.toolCalls) total += call.name.size() + call.argumentsJson.size();
    return total;
}

qsizetype totalWeight(const QList<ChatMessage> &list, qsizetype from = 0) {
    qsizetype sum = 0;
    for (qsizetype i = std::max<qsizetype>(0, from); i < list.size(); ++i) sum += weight(list.at(i));
    return sum;
}

QString oneLineExcerpt(const QString &raw, qsizetype maxLen) {
    QString clean = Conversation::withoutImageNotes(raw).simplified();
    if (clean.startsWith(u"[Image returned by the tool call above]"_s)) {
        clean = clean.mid(39).simplified();
    }
    if (clean.size() > maxLen) clean = clean.left(maxLen - 1) + u"…"_s;
    return clean;
}

QString extractToolTarget(const QString &argumentsJson) {
    const QJsonObject obj = QJsonDocument::fromJson(argumentsJson.toUtf8()).object();
    for (const QString &key : {u"path"_s, u"command"_s, u"query"_s, u"pattern"_s, u"url"_s,
                               u"name"_s, u"task"_s, u"label"_s, u"text"_s}) {
        const QString val = obj.value(key).toString().simplified();
        if (!val.isEmpty()) return val.size() > 64 ? val.left(63) + u"…"_s : val;
    }
    return {};
}

} // namespace

Conversation::Conversation(QString systemPrompt) : systemPrompt_(std::move(systemPrompt)) {}

void Conversation::setHistoryBudget(qsizetype chars) {
    if (historyBudget_ == chars) return;
    historyBudget_ = chars;
    resetCompactionCache();
}

void Conversation::setMaxMessages(qsizetype count) {
    if (maxMessages_ == count) return;
    maxMessages_ = count;
    resetCompactionCache();
}

void Conversation::setCompactionEnabled(bool enabled) {
    if (compactionEnabled_ == enabled) return;
    compactionEnabled_ = enabled;
    resetCompactionCache();
}

void Conversation::resetCompactionCache() const {
    compactedUpTo_ = 0;
    compactedPrefix_.clear();
}

void Conversation::addUser(const QString &text, const QList<ImageAttachment> &images) {
    messages_.append(ChatMessage{.role = Role::User, .text = text, .images = images});
}

void Conversation::addAssistant(const QString &text, const QList<ToolCall> &toolCalls) {
    messages_.append(ChatMessage{.role = Role::Assistant, .text = text, .toolCalls = toolCalls});
}

void Conversation::addToolResult(const QString &callId, const QString &toolName, const QString &text) {
    messages_.append(ChatMessage{.role = Role::Tool, .text = text, .toolCallId = callId, .toolName = toolName});
}

void Conversation::setMessages(QList<ChatMessage> messages) {
    messages_ = std::move(messages);
    compactedUpTo_ = 0;
    compactedPrefix_.clear();
    compactionCount_ = 0;
}

void Conversation::clear() {
    messages_.clear();
    compactedUpTo_ = 0;
    compactedPrefix_.clear();
    compactionCount_ = 0;
}

QString Conversation::compactSummary(const QList<ChatMessage> &evicted, qsizetype maxChars) {
    if (evicted.isEmpty() || maxChars < 120) return {};

    QStringList userRequests;
    QStringList filesTouched;
    QSet<QString> seenFiles;
    QStringList actions;
    QStringList decisions;
    QHash<QString, QString> callTargetById;

    for (const ChatMessage &msg : evicted) {
        switch (msg.role) {
        case Role::User: {
            const QString line = oneLineExcerpt(msg.text, 140);
            if (!line.isEmpty()) userRequests.append(line);
            break;
        }
        case Role::Assistant: {
            for (const ToolCall &call : msg.toolCalls) {
                const QString target = extractToolTarget(call.argumentsJson);
                if (!target.isEmpty()) callTargetById.insert(call.id, target);
                if ((call.name == u"read_file"_s || call.name == u"write_file"_s || call.name == u"edit_file"_s)
                    && !target.isEmpty() && !seenFiles.contains(target)) {
                    seenFiles.insert(target);
                    filesTouched.append(u"%1 (%2)"_s.arg(target, call.name));
                }
            }
            const QString line = oneLineExcerpt(msg.text, 160);
            if (!line.isEmpty()) decisions.append(line);
            break;
        }
        case Role::Tool: {
            const bool failed = msg.text.startsWith(u"Error:"_s, Qt::CaseInsensitive)
                                || (msg.text.startsWith(u"exit code "_s) && !msg.text.startsWith(u"exit code 0"_s));
            const QString target = callTargetById.value(msg.toolCallId);
            const QString outcome = oneLineExcerpt(msg.text.section(u'\n', 0, 0), 80);
            QString entry = u"%1 %2"_s.arg(failed ? u"✗"_s : u"✓"_s, msg.toolName.isEmpty() ? u"tool"_s : msg.toolName);
            if (!target.isEmpty()) entry += u" → "_s + target;
            if (!outcome.isEmpty()) entry += u" ("_s + outcome + u")"_s;
            actions.append(entry);
            break;
        }
        case Role::System:
            break;
        }
    }

    QStringList sections;
    sections.append(u"[Compacted earlier session context — %1 message(s) summarized deterministically]"_s
                        .arg(evicted.size()));
    if (!userRequests.isEmpty()) {
        sections.append(u"Original goal: "_s + userRequests.first());
        if (userRequests.size() > 1) {
            const qsizetype start = std::max<qsizetype>(1, userRequests.size() - 5);
            QStringList followUps;
            for (qsizetype i = start; i < userRequests.size(); ++i) followUps.append(u"- "_s + userRequests.at(i));
            sections.append(u"Follow-up instructions:\n"_s + followUps.join(u'\n'));
        }
    }
    const bool tightBudget = maxChars < 700;
    if (!filesTouched.isEmpty()) {
        const qsizetype cap = tightBudget ? 4 : 12;
        QStringList recentFiles;
        if (filesTouched.size() <= cap) {
            recentFiles = filesTouched;
        } else {
            recentFiles.append(filesTouched.first());
            recentFiles.append(filesTouched.mid(filesTouched.size() - (cap - 1)));
        }
        sections.append(u"Files inspected/modified: "_s + recentFiles.join(u", "_s));
    }
    if (!actions.isEmpty()) {
        const qsizetype cap = tightBudget ? 3 : 10;
        QStringList recentActions = actions.size() > cap ? actions.mid(actions.size() - cap) : actions;
        if (tightBudget) {
            for (QString &act : recentActions) {
                if (act.size() > 56) act = act.left(55) + u"…"_s;
            }
        }
        sections.append(u"Key tool actions:\n- "_s + recentActions.join(u"\n- "_s));
    }
    if (!decisions.isEmpty() && !tightBudget) {
        const QStringList recentDecisions = decisions.size() > 5 ? decisions.mid(decisions.size() - 5) : decisions;
        sections.append(u"Earlier outcomes:\n- "_s + recentDecisions.join(u"\n- "_s));
    }

    QString out = sections.join(u"\n"_s);
    if (out.size() > maxChars) {
        out = out.left(maxChars - 16).trimmed() + u"\n[…compacted]"_s;
    }
    return out;
}

ChatRequest Conversation::buildRequest(const QString &model, const QList<ToolSpec> &tools) const {
    QList<ChatMessage> history;
    const bool allowCompaction =
        compactionEnabled_ && maxMessages_ == 0 && historyBudget_ >= kMinCompactionBudget && !messages_.isEmpty();

    if (!allowCompaction) {
        history = messages_.mid(firstMessageInBudget(historyBudget_));
    } else {
        const qsizetype rawWeight = totalWeight(messages_);
        if (rawWeight <= historyBudget_ && compactedUpTo_ == 0) {
            history = messages_;
        } else {
            const qsizetype prefixWeight = totalWeight(compactedPrefix_);
            const qsizetype tailWeight = totalWeight(messages_, compactedUpTo_);
            // Re-compact with ~55% tail retention hysteresis so consecutive turns keep an identical prefix
            // (avoiding TurnLedger warm-session resets on every single turn).
            if (compactedUpTo_ == 0 || compactedUpTo_ > messages_.size() || (prefixWeight + tailWeight) > historyBudget_) {
                const qsizetype summaryBudget =
                    std::min<qsizetype>(historyBudget_ / 2, std::clamp<qsizetype>(historyBudget_ * 42 / 100, 420, 4'000));
                const qsizetype maxTail = std::max<qsizetype>(1, historyBudget_ - summaryBudget - 80);
                const qsizetype targetTailBudget = std::min<qsizetype>(
                    maxTail, std::max<qsizetype>(historyBudget_ * 55 / 100, std::min<qsizetype>(maxTail, 300)));
                const qsizetype cut = findCompactionCut(targetTailBudget);
                if (cut > 0 && cut < messages_.size()) {
                    const QString summary = compactSummary(messages_.first(cut), summaryBudget);
                    if (!summary.isEmpty()) {
                        if (messages_.at(cut).role == Role::User) {
                            compactedPrefix_ = {
                                ChatMessage{.role = Role::User, .text = summary},
                                ChatMessage{.role = Role::Assistant,
                                            .text = u"Context noted — continuing from this session state."_s},
                            };
                        } else {
                            // Tail starts at Role::Assistant (start of a complete tool-call round): a single User
                            // summary message keeps User -> Assistant(toolCalls) -> Tool(toolResult) schema-valid.
                            compactedPrefix_ = {
                                ChatMessage{.role = Role::User, .text = summary},
                            };
                        }
                        compactedUpTo_ = cut;
                        ++compactionCount_;
                    }
                }
            }
            if (compactedUpTo_ > 0 && compactedUpTo_ < messages_.size() && !compactedPrefix_.isEmpty()) {
                const qsizetype pWeight = totalWeight(compactedPrefix_);
                if (pWeight + totalWeight(messages_, compactedUpTo_) <= historyBudget_) {
                    history = compactedPrefix_;
                    history.append(messages_.mid(compactedUpTo_));
                } else {
                    // Single oversized latest message blew past remaining budget: send what fits in historyBudget_.
                    const qsizetype remaining = std::max<qsizetype>(0, historyBudget_ - pWeight);
                    const qsizetype trimmedCut = firstMessageInBudget(remaining);
                    if (remaining > 0 && pWeight + totalWeight(messages_, trimmedCut) <= historyBudget_) {
                        history = compactedPrefix_;
                        history.append(messages_.mid(trimmedCut));
                    } else {
                        history = messages_.mid(firstMessageInBudget(historyBudget_));
                    }
                }
            } else {
                history = messages_.mid(firstMessageInBudget(historyBudget_));
            }
        }
    }

    qsizetype newestWithImages = -1;
    for (qsizetype i = history.size() - 1; i >= 0 && newestWithImages < 0; --i) {
        if (!history.at(i).images.isEmpty()) newestWithImages = i;
    }
    for (qsizetype i = 0; i < history.size(); ++i) {
        ChatMessage &message = history[i];
        if (i == newestWithImages || message.images.isEmpty()) continue;
        message.text += imageNote(message.images.size());
        message.images.clear();
    }
    return ChatRequestBuilder().model(model).system(systemPrompt_).messages(history).tools(tools).build();
}

QString Conversation::withoutImageNotes(const QString &text) {
    static const QRegularExpression note(QStringLiteral("\\n\\[\\d+ earlier image\\(s\\) omitted\\]"));
    QString plain = text;
    return plain.remove(note);
}

qsizetype Conversation::findCompactionCut(qsizetype tailBudget) const {
    if (messages_.size() < 2) return 0;
    qsizetype bestCut = -1;
    qsizetype used = 0;
    for (qsizetype i = messages_.size() - 1; i >= 1; --i) {
        used += weight(messages_.at(i));
        // Never cut at Role::Tool (which would orphan tool results from their preceding Assistant toolCalls).
        if (messages_.at(i).role == Role::Tool) continue;
        if (used <= tailBudget || bestCut < 0) {
            bestCut = i;
        }
        if (used > tailBudget && bestCut >= 0) break;
    }
    return bestCut > 0 ? bestCut : 0;
}

qsizetype Conversation::firstMessageInBudget(qsizetype budget, qsizetype fromIndex) const {
    const qsizetype floorIdx = std::clamp<qsizetype>(fromIndex, 0, messages_.size());
    qsizetype first = messages_.size();
    qsizetype used = 0;
    qsizetype count = 0;
    for (qsizetype i = messages_.size() - 1; i >= floorIdx; --i) {
        used += weight(messages_.at(i));
        ++count;
        if ((used > budget || (maxMessages_ > 0 && count > maxMessages_)) && first < messages_.size()) break;
        first = i;
    }
    while (first > floorIdx && first < messages_.size() && messages_.at(first).role != Role::User) --first;
    return first;
}

} // namespace nexa
