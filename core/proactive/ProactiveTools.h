#pragma once

namespace nexa {

class ProactiveEngine;
class ToolRegistry;

// Registers Proactive Engine tools:
// - set_timer, cancel_timer
// - add_reminder
// - add_routine
// - add_watcher
// - list_proactive (read-only)
// - remove_proactive
void registerProactiveTools(ToolRegistry &registry, ProactiveEngine *engine);

} // namespace nexa
