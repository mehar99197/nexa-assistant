#pragma once

#include "core/intent/IIntentHandler.h"

namespace nexa {

// Deterministic O(1) bilingual (English + Roman-Urdu + Urdu Nastaliq) fast-path handler for:
// - Countdown timers (`set_timer`, `cancel_timer`)
// - Persistent reminders (`add_reminder`)
// - Listing / removing proactive items (`list_proactive`, `remove_proactive`)
// - Multi-chat session controls (`Control::NewSession`, `SwitchSession`, `ListSessions`)
// - Floating Quick Assist summon (`Control::QuickAssist`)
class ProactiveIntent : public IIntentHandler {
public:
    std::optional<IntentMatch> match(const IntentInput &input) const override;
};

} // namespace nexa
