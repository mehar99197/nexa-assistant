#pragma once

#include <QString>

namespace nexa {

// High-priority bilingual (English + Roman Urdu + Urdu Nastaliq) voice control classification
// used by both Nexa Live Mode and standard voice mode so users can reliably silence speech,
// stop/pause/resume work, or immediately cancel one task and switch to another in a single phrase.
enum class VoiceControlKind {
    None,
    StopSpeaking,    // Silence TTS output only without stopping running work or exiting Live Mode
    StopTask,        // Stop/cancel the active task immediately
    StopEverything,  // Emergency halt of all tasks & actions
    Pause,           // Pause active task / Live run
    Resume,          // Resume paused task / Live run
    HideScreen,      // Blind screen vision temporarily while keeping Live voice/text active
    ShowScreen,      // Restore Live screen vision after hiding it
    PreemptAndRun,   // Cancel the active task right now and immediately execute `newCommand`
};

struct VoiceControlResult {
    VoiceControlKind kind{VoiceControlKind::None};
    QString newCommand; // Populated only when kind == VoiceControlKind::PreemptAndRun
};

class LiveVoiceControl {
public:
    static VoiceControlResult parse(const QString &rawText);
};

} // namespace nexa
