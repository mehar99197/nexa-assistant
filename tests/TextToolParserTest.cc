// core/tools/TextToolParser: tool calls written as text, for models that cannot make them natively.

#include "core/tools/TextToolParser.h"

#include "core/tools/ToolArguments.h"
#include "QtStringMakers.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

const QStringList kKnown{u"open_app"_s, u"set_volume"_s, u"take_screenshot"_s};

QJsonObject arguments(const ToolCall &call) {
    return QJsonDocument::fromJson(call.argumentsJson.toUtf8()).object();
}

} // namespace

TEST_CASE("Calls in <tool_call> blocks are taken out of the reply") {
    const auto parsed = TextToolParser::parse(
        u"Sure, opening it.\n<tool_call>{\"name\": \"open_app\", \"arguments\": {\"name\": \"firefox\"}}</tool_call>\n"
        "<tool_call>\n{\"name\": \"set_volume\", \"arguments\": {\"level\": 30}}\n</tool_call>"_s,
        kKnown);
    CHECK(parsed.text == u"Sure, opening it."_s);
    REQUIRE(parsed.calls.size() == 2);
    CHECK(parsed.calls[0].id == u"text_call_1"_s);
    CHECK(parsed.calls[0].name == u"open_app"_s);
    CHECK(arguments(parsed.calls[0]).value(u"name"_s).toString() == u"firefox"_s);
    CHECK(parsed.calls[1].name == u"set_volume"_s);
    CHECK(arguments(parsed.calls[1]).value(u"level"_s).toInt() == 30);
}

TEST_CASE("The shapes models actually write are all understood") {
    // Arguments as a string of JSON, or under another key, or the call wrapped as a function.
    const auto asString = TextToolParser::parse(
        u"<tool_call>{\"name\": \"open_app\", \"arguments\": \"{\\\"name\\\": \\\"files\\\"}\"}</tool_call>"_s, kKnown);
    REQUIRE(asString.calls.size() == 1);
    CHECK(arguments(asString.calls[0]).value(u"name"_s).toString() == u"files"_s);

    const auto parameters = TextToolParser::parse(
        u"<tool_call>{\"tool\": \"set_volume\", \"parameters\": {\"change\": -10}}</tool_call>"_s, kKnown);
    REQUIRE(parameters.calls.size() == 1);
    CHECK(arguments(parameters.calls[0]).value(u"change"_s).toInt() == -10);

    const auto wrapped = TextToolParser::parse(
        u"<tool_call>{\"function\": {\"name\": \"take_screenshot\", \"arguments\": {}}}</tool_call>"_s, kKnown);
    REQUIRE(wrapped.calls.size() == 1);
    CHECK(wrapped.calls[0].argumentsJson == u"{}"_s);

    // No arguments at all is an empty object, not nothing.
    const auto bare = TextToolParser::parse(u"<tool_call>{\"name\": \"take_screenshot\"}</tool_call>"_s, kKnown);
    REQUIRE(bare.calls.size() == 1);
    CHECK(bare.calls[0].argumentsJson == u"{}"_s);
}

TEST_CASE("A reply that is nothing but a call counts, fenced or bare") {
    const auto fenced = TextToolParser::parse(
        u"```json\n{\"name\": \"open_app\", \"arguments\": {\"name\": \"terminal\"}}\n```"_s, kKnown);
    REQUIRE(fenced.calls.size() == 1);
    CHECK(fenced.text.isEmpty());

    const auto bare = TextToolParser::parse(u"  {\"name\": \"open_app\", \"arguments\": {\"name\": \"x\"}}  "_s, kKnown);
    REQUIRE(bare.calls.size() == 1);

    const auto several = TextToolParser::parse(
        u"[{\"name\": \"open_app\", \"arguments\": {\"name\": \"a\"}}, {\"name\": \"take_screenshot\"}]"_s, kKnown);
    CHECK(several.calls.size() == 2);
}

TEST_CASE("Anything that is not a call Nexa can make is left for the user to read") {
    // An unknown tool, broken JSON, and JSON in the middle of an explanation.
    const QString unknown = u"<tool_call>{\"name\": \"format_disk\", \"arguments\": {}}</tool_call>"_s;
    CHECK(TextToolParser::parse(unknown, kKnown).calls.isEmpty());
    CHECK(TextToolParser::parse(unknown, kKnown).text == unknown);
    CHECK(TextToolParser::parse(u"<tool_call>{\"name\": \"open_app\", </tool_call>"_s, kKnown).calls.isEmpty());

    const QString explanation = u"A tool call looks like {\"name\": \"open_app\", \"arguments\": {}} in JSON."_s;
    const auto prose = TextToolParser::parse(explanation, kKnown);
    CHECK(prose.calls.isEmpty());
    CHECK(prose.text == explanation);

    // A list that is only partly calls is not a list of calls.
    CHECK(TextToolParser::parse(u"[{\"name\": \"open_app\"}, {\"name\": \"rm\"}]"_s, kKnown).calls.isEmpty());
    CHECK(TextToolParser::parse(u"plain answer"_s, kKnown).text == u"plain answer"_s);
}

TEST_CASE("The instructions list each tool and its arguments") {
    ToolSpec volume{u"set_volume"_s, u"Set the speaker volume."_s,
                    schema::object({{u"level"_s, schema::integer(u"Percent"_s, 0, 100)},
                                    {u"mode"_s, schema::choice(u"How"_s, {u"fast"_s, u"slow"_s})}},
                                   {u"level"_s})};
    const QString text = TextToolParser::instructions({volume});
    CHECK(text.contains(u"<tool_call>"_s));
    CHECK(text.contains(u"- set_volume: Set the speaker volume."_s));
    CHECK(text.contains(u"level: integer, required, 0…100 — Percent"_s));
    CHECK(text.contains(u"mode: string, one of fast|slow — How"_s));
}

TEST_CASE("History for a model without tools carries calls and results as text") {
    QList<ChatMessage> history{
        {.role = Role::System, .text = u"be brief"_s},
        {.role = Role::User, .text = u"open firefox and mute"_s},
        {.role = Role::Assistant, .text = u"On it."_s,
         .toolCalls = {ToolCall{u"c1"_s, u"open_app"_s, u"{\"name\":\"firefox\"}"_s},
                       ToolCall{u"c2"_s, u"mute"_s, u"{}"_s}}},
        {.role = Role::Tool, .text = u"Opened Firefox"_s, .toolCallId = u"c1"_s, .toolName = u"open_app"_s},
        {.role = Role::Tool, .text = u"Muted"_s, .toolCallId = u"c2"_s, .toolName = u"mute"_s},
    };
    const QList<ChatMessage> text = TextToolParser::asText(history);
    REQUIRE(text.size() == 4);      // the two results became one user message
    CHECK(text[0].text == u"be brief"_s);
    CHECK(text[2].role == Role::Assistant);
    CHECK(text[2].toolCalls.isEmpty());
    CHECK(text[2].text.startsWith(u"On it.\n<tool_call>{"_s));
    CHECK(text[2].text.contains(u"\"name\":\"open_app\""_s));
    CHECK(text[3].role == Role::User);
    CHECK(text[3].text == u"<tool_result name=\"open_app\">\nOpened Firefox\n</tool_result>\n\n"
                          "<tool_result name=\"mute\">\nMuted\n</tool_result>"_s);
}

TEST_CASE("StreamFilter passes prose through as it arrives") {
    TextToolParser::StreamFilter filter;
    CHECK(filter.feed(u"Hello "_s) == u"Hello"_s);      // the space waits for what follows it
    CHECK(filter.feed(u"world"_s) == u" world"_s);
    CHECK(filter.shown() == u"Hello world"_s);
}

TEST_CASE("StreamFilter holds back a call and the partial tag before it") {
    TextToolParser::StreamFilter filter;
    CHECK(filter.feed(u"Opening it.<to"_s) == u"Opening it."_s);
    CHECK(filter.feed(u"ol_call>{\"name\": \"open_app\"}"_s).isEmpty());
    CHECK(filter.feed(u"</tool_call> and more"_s).isEmpty());
    CHECK(filter.shown() == u"Opening it."_s);
}

TEST_CASE("StreamFilter lets a '<' through once it is clearly not a tag") {
    TextToolParser::StreamFilter filter;
    CHECK(filter.feed(u"x <"_s) == u"x"_s);
    CHECK(filter.feed(u"= y"_s) == u" <= y"_s);
}

TEST_CASE("StreamFilter holds a reply that starts like a bare call") {
    TextToolParser::StreamFilter filter;
    CHECK(filter.feed(u"  {\"name\": \"open_app\""_s).isEmpty());
    CHECK(filter.feed(u", \"arguments\": {}}"_s).isEmpty());
    TextToolParser::StreamFilter fenced;
    CHECK(fenced.feed(u"```json\n{}"_s).isEmpty());
}

TEST_CASE("Claude Haiku <function_calls> XML blocks are parsed in one pass") {
    const QString reply =
        u"Checking that.\n<function_calls>\n"
        "<invoke name=\"open_app\">\n"
        "<parameter name=\"name\">firefox</parameter>\n"
        "</invoke>\n"
        "<invoke name=\"set_volume\">\n"
        "<parameter name=\"level\">35</parameter>\n"
        "</invoke>\n"
        "</function_calls>\nTrailing note."_s;
    const auto parsed = TextToolParser::parse(reply, kKnown);
    CHECK(parsed.text == u"Checking that.\n\nTrailing note."_s);
    REQUIRE(parsed.calls.size() == 2);
    CHECK(parsed.calls[0].id == u"text_call_1"_s);
    CHECK(parsed.calls[0].name == u"open_app"_s);
    CHECK(arguments(parsed.calls[0]).value(u"name"_s).toString() == u"firefox"_s);
    CHECK(parsed.calls[1].id == u"text_call_2"_s);
    CHECK(parsed.calls[1].name == u"set_volume"_s);
    CHECK(toolargs::intArg(arguments(parsed.calls[1]), u"level"_s) == 35);

    // Self-closing invoke + <antml:function_calls> namespace + JSON object parameter.
    const QString antml =
        u"<antml:function_calls><antml:invoke name=\"take_screenshot\"/>"
        "<antml:invoke name='open_app'><antml:parameter name='extra'>{\"tab\":2}</antml:parameter></antml:invoke>"
        "</antml:function_calls>"_s;
    const auto parsedAntml = TextToolParser::parse(antml, kKnown);
    CHECK(parsedAntml.text.isEmpty());
    REQUIRE(parsedAntml.calls.size() == 2);
    CHECK(parsedAntml.calls[0].name == u"take_screenshot"_s);
    CHECK(parsedAntml.calls[0].argumentsJson == u"{}"_s);
    CHECK(parsedAntml.calls[1].name == u"open_app"_s);
    CHECK(arguments(parsedAntml.calls[1]).value(u"extra"_s).toObject().value(u"tab"_s).toInt() == 2);

    // Unknown tool in <function_calls> is left untouched for the user to see.
    const QString unknown = u"<function_calls><invoke name=\"format_disk\"></invoke></function_calls>"_s;
    const auto kept = TextToolParser::parse(unknown, kKnown);
    CHECK(kept.calls.isEmpty());
    CHECK(kept.text == unknown);
}

TEST_CASE("StreamFilter holds back <function_calls> and <antml:function_calls> prefixes across deltas") {
    TextToolParser::StreamFilter filter;
    CHECK(filter.feed(u"Wait a second.<fun"_s) == u"Wait a second."_s);
    CHECK(filter.feed(u"ction_calls>\n<invoke name=\"open_app\">"_s).isEmpty());
    CHECK(filter.feed(u"</function_calls>"_s).isEmpty());
    CHECK(filter.shown() == u"Wait a second."_s);

    TextToolParser::StreamFilter antml;
    CHECK(antml.feed(u"Working.<antml:"_s) == u"Working."_s);
    CHECK(antml.feed(u"function_calls><antml:invoke name=\"take_screenshot\"/></antml:function_calls>"_s).isEmpty());
    CHECK(antml.shown() == u"Working."_s);
}

TEST_CASE("Unclosed literal opening tags do not abort subsequent valid blocks and stay O(n)") {
    const QString reply1 =
        u"Note about <tool_call> syntax.\n"
        "<function_calls><invoke name=\"open_app\"><parameter name=\"name\">Firefox</parameter></invoke></function_calls>"_s;
    const auto p1 = TextToolParser::parse(reply1, kKnown);
    REQUIRE(p1.calls.size() == 1);
    CHECK(p1.calls[0].name == u"open_app"_s);
    CHECK(p1.text == u"Note about <tool_call> syntax."_s);

    const QString reply2 =
        u"Literal <function_calls> mention.\n"
        "<tool_call>{\"name\": \"set_volume\", \"arguments\": {\"level\": 25}}</tool_call>"_s;
    const auto p2 = TextToolParser::parse(reply2, kKnown);
    REQUIRE(p2.calls.size() == 1);
    CHECK(p2.calls[0].name == u"set_volume"_s);
    CHECK(p2.text == u"Literal <function_calls> mention."_s);

    // Adversarial repetition of unclosed tags finishes in linear time and finds the trailing call.
    QString manyUnclosed;
    manyUnclosed.reserve(70000);
    for (int i = 0; i < 4000; ++i) manyUnclosed += u"<tool_call> "_s;
    manyUnclosed += u"<function_calls><invoke name=\"take_screenshot\"/></function_calls>"_s;
    const auto p3 = TextToolParser::parse(manyUnclosed, kKnown);
    REQUIRE(p3.calls.size() == 1);
    CHECK(p3.calls[0].name == u"take_screenshot"_s);
}

TEST_CASE("Small-model variants — trailing commas, fenced blocks in prose, [TOOL_CALLS] and unclosed EOF tags") {
    // Trailing JSON commas inside <tool_call>.
    const auto trailingComma = TextToolParser::parse(
        u"<tool_call>{\"name\": \"open_app\", \"arguments\": {\"name\": \"firefox\",},}</tool_call>"_s, kKnown);
    REQUIRE(trailingComma.calls.size() == 1);
    CHECK(arguments(trailingComma.calls[0]).value(u"name"_s).toString() == u"firefox"_s);

    // <tool_use> and <|tool_call|> variants.
    const auto toolUse = TextToolParser::parse(
        u"<tool_use>{\"name\": \"set_volume\", \"arguments\": {\"level\": 40}}</tool_use>"_s, kKnown);
    REQUIRE(toolUse.calls.size() == 1);
    CHECK(toolUse.calls[0].name == u"set_volume"_s);

    const auto pipeTag = TextToolParser::parse(
        u"<|tool_call|>{\"name\": \"take_screenshot\", \"arguments\": {}}<|/tool_call|>"_s, kKnown);
    REQUIRE(pipeTag.calls.size() == 1);
    CHECK(pipeTag.calls[0].name == u"take_screenshot"_s);

    // Mistral / Llama [TOOL_CALLS] format.
    const auto mistral = TextToolParser::parse(
        u"Opening Firefox.\n[TOOL_CALLS] [{\"name\": \"open_app\", \"arguments\": {\"name\": \"firefox\"}}]"_s, kKnown);
    REQUIRE(mistral.calls.size() == 1);
    CHECK(mistral.text == u"Opening Firefox."_s);

    // Fenced ```json block preceded by prose.
    const auto fencedInProse = TextToolParser::parse(
        u"Let me open it now:\n```json\n{\"name\": \"open_app\", \"arguments\": {\"name\": \"firefox\"}}\n```"_s, kKnown);
    REQUIRE(fencedInProse.calls.size() == 1);
    CHECK(fencedInProse.text == u"Let me open it now:"_s);

    // Unclosed <tool_call> at EOF with complete JSON object.
    const auto unclosedEof = TextToolParser::parse(
        u"Working.\n<tool_call>{\"name\": \"take_screenshot\", \"arguments\": {}}"_s, kKnown);
    REQUIRE(unclosedEof.calls.size() == 1);
    CHECK(unclosedEof.text == u"Working."_s);

    CHECK(TextToolParser::hasToolMarkup(u"<tool_call>{bad"_s));
    CHECK(TextToolParser::hasToolMarkup(u"[TOOL_CALLS] broken"_s));
    CHECK_FALSE(TextToolParser::hasToolMarkup(u"Just a plain reply."_s));
}
