#pragma once

#include "core/ai/ChatRequest.h"
#include "core/tools/ToolSpec.h"

#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

namespace nexa {

// Tool calls for models that cannot make them natively (pure). The tools are described in the
// system prompt, the model writes a call as text —
//
//     <tool_call>{"name": "open_app", "arguments": {"name": "firefox"}}</tool_call>
//
// — and parse() reads it back out of the reply. The same text is recognised from models that do
// have native tools, which some write anyway when a server forwards them badly.
class TextToolParser {
public:
    struct Parsed {
        QString text;               // the reply with the calls taken out
        QList<ToolCall> calls;      // ids "text_call_1", … — the caller may give its own
    };

    // Recognises <tool_call>…</tool_call>, <tool_use>…</tool_use>, <|tool_call|>…<|/tool_call|>,
    // Anthropic-style <function_calls><invoke name="…"><parameter name="…">…</parameter></invoke></function_calls>
    // (including <antml:function_calls> variants), Mistral/Llama [TOOL_CALLS] JSON blocks, fenced
    // ```json / ```tool_call blocks naming a known tool (with or without surrounding prose), and a
    // reply that is nothing but a JSON object/array naming a tool. Only names in `known` count:
    // prose that merely looks like JSON or XML is left alone.
    static Parsed parse(const QString &reply, const QStringList &known);
    static Parsed parse(const QString &reply, const QSet<QString> &known);

    // True when `reply` contains tool-call tags (<tool_call, <tool_use, <|tool_call|>, <function_calls,
    // <antml:function_calls, [TOOL_CALLS]) — used by the agent loop to detect malformed or unknown
    // tool calls when parse() extracted no valid calls.
    static bool hasToolMarkup(const QString &reply);

    // The system-prompt addendum that teaches the convention and lists the tools.
    static QString instructions(const QList<ToolSpec> &tools);

    // History for a model without tools: its calls written back out as text, and the results as
    // user messages, since a server without tool support refuses "tool" messages.
    static QList<ChatMessage> asText(const QList<ChatMessage> &messages);
    // A whole request for such a model: the history asText, the convention for `request.tools` added to
    // the system prompt, and no native tools.
    static ChatRequest asTextRequest(const ChatRequest &request);

    // Lets a reply stream to the screen while it arrives without ever showing call markup: text goes
    // out up to the first "<tool_call", "<function_calls" or "<antml:function_calls" (a tail that
    // may be the start of one waits for the next piece), and nothing after it. A reply that opens
    // like a bare call — "{", "[" or a ``` fence — is held whole. Leading whitespace is never shown
    // and trailing whitespace waits for what follows, so a reply that stops before a call leaves no
    // dangling line. parse() still reads the whole reply.
    class StreamFilter {
    public:
        QString feed(const QString &delta);     // what may be shown now
        const QString &shown() const { return shown_; }

    private:
        QString pending_;
        QString shown_;
        bool holding_{false};
    };
};

} // namespace nexa
