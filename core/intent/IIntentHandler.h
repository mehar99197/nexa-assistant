#pragma once

#include <QJsonObject>
#include <QString>

#include <optional>

namespace nexa {

struct IntentInput {
    QString text;               // politeness/wake words stripped, original case
    QString normalized;         // lower case, single spaces, no trailing punctuation
    // As said, minus the wake word and opening politeness — nothing removed at the end. Dictated
    // payloads (text to type, a message to send) come from here: "come home now" must not lose
    // its "now" to the politeness filter.
    QString raw;
};

// A command about Nexa itself or the tasks on its board, not a tool (AppController carries it out).
enum class Control {
    None,
    StopSpeaking,       // "stop talking", "be quiet": the voice stops, the work goes on
    StopTask,           // "stop", "cancel", "stop task two": one task (`target`; none: the one in view)
    PauseTask,
    ResumeTask,
    PauseAll,
    ResumeAll,
    Approve,            // "yes, do it": the question a task waits on (when none waits, it is ordinary talk)
    Deny,
    Status,             // "what are you doing?": a sentence about the board
    AddTask,            // "add a task: …" (`target` holds the task's words)
    EndConversation,    // "that's all", "go to sleep": the conversation by voice ends
    Unlock,             // "unlock", "hardcore off": the laptop's keyboard and mouse back now (hardcore mode)
    HardcoreOn,         // "hardcore on": the tasks started from now lock the keyboard and mouse while they run
    SwitchPersona,      // "switch persona to companion": change communication persona (`target` = id/alias)
    LiveModeOn,         // "live mode", "start live mode", "open live mode", "enter live mode"
    LiveModeOff,        // "exit live mode", "stop live mode", "close live mode"
    LiveGuideMode,      // "guide mode", "show me mode"
    LiveActMode,        // "act mode", "do it for me" (`target` == "act-guided" for "do it for me")
    NewSession,         // "new chat", "nayi chat": start a fresh chat session
    SwitchSession,      // "switch to chat …", "open session …" (`target` = id/title/ordinal)
    ListSessions,       // "list chats", "show chat history": open/announce saved chat sessions
    QuickAssist,        // "quick assist", "explain selection": open floating Quick-Assist palette
};

struct IntentMatch {
    QString toolName;           // empty for control intents
    QJsonObject arguments;
    bool panic{false};          // "stop everything", "panic": stop everything instead of running a tool
    Control control{Control::None};
    QString target;             // which task ("2", "browser", "browser 01"), or AddTask's words
    bool forwardToAgent{false}; // run the tool, then let the model answer with its result attached
    QString agentPrompt;        // what the model is asked when forwarding
    bool verbatimPayload{false};// the payload is user text (a command, text to type): skip the compound check
    std::optional<bool> shareScreen;    // "share my screen" / "stop sharing": switch screen sharing, no tool
    std::optional<bool> shareCamera;    // "share my camera" / "stop sharing my camera": switch camera sharing, no tool
    QString textToolName;       // the tool instead when the model cannot see images: screen_snapshot for take_screenshot
};

// One step in an O(1) fast-path or prefix-to-agent pipeline, with an optional fallback tool if the
// primary fails (e.g. browser_snapshot falling back to open_app("chrome")).
struct PipelineStep {
    IntentMatch primary;
    std::optional<IntentMatch> fallback;
};

// One link of the IntentRouter chain: recognises a phrase family without any network call.
class IIntentHandler {
public:
    virtual ~IIntentHandler() = default;
    virtual std::optional<IntentMatch> match(const IntentInput &input) const = 0;
};

// What the fast path needs to know about installed applications (implemented by the app index).
class IAppCatalog {
public:
    virtual ~IAppCatalog() = default;
    // 0..1 confidence that `query` names an installed application.
    virtual double score(const QString &query) const = 0;
};

} // namespace nexa
