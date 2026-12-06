#include "core/mission/AgentRole.h"

using namespace Qt::StringLiterals;

namespace nexa {

QString roleName(AgentRole role) {
    switch (role) {
    case AgentRole::Web: return u"Web"_s;
    case AgentRole::Code: return u"Code"_s;
    case AgentRole::Screen: return u"Screen"_s;
    case AgentRole::Phone: return u"Phone"_s;
    case AgentRole::General: return u"General"_s;
    }
    return u"General"_s;
}

QString roleKey(AgentRole role) {
    return roleName(role).toLower();
}

std::optional<AgentRole> roleFromKey(QStringView key) {
    for (const AgentRole role : kAgentRoles) {
        if (key.compare(roleKey(role), Qt::CaseInsensitive) == 0) return role;
    }
    return std::nullopt;
}

QString agentPrefix(AgentRole role) {
    switch (role) {
    case AgentRole::Web: return u"BROWSER"_s;
    case AgentRole::Code: return u"CODE"_s;
    case AgentRole::Screen: return u"SCREEN"_s;
    case AgentRole::Phone: return u"PHONE"_s;
    case AgentRole::General: return u"AGENT"_s;
    }
    return u"AGENT"_s;
}

QString agentIdFor(AgentRole role, int ordinal) {
    return u"%1-%2"_s.arg(agentPrefix(role)).arg(ordinal, 2, 10, QLatin1Char('0'));
}

QString roleBrief(AgentRole role) {
    switch (role) {
    case AgentRole::Web:
        return u"You are Nexa's web agent for this task: drive the browser with the browser_* tools (read pages as text "
               "snapshots, click, fill forms, wait for pages to load). Follow Observe → Act → Verify and keep going "
               "until the entire web task is finished and confirmed. Ask only before irreversible actions such as "
               "buying, paying, deleting, or sending/publishing when not explicitly asked."_s;
    case AgentRole::Code:
        return u"You are Nexa's coding agent for this task: read, write, build, and test code end-to-end using your "
               "file and command tools. Do not stop until the change builds cleanly, tests/checks pass, and the full "
               "request is satisfied. Say clearly what you changed and how you verified it."_s;
    case AgentRole::Screen:
        return u"You are Nexa's desktop screen agent for this task: control the PC end-to-end using screen_snapshot / "
               "screen_click / screen_type / screen_wait_for first, take_screenshot + mouse_move_abs / mouse_click / "
               "mouse_scroll / type_text / press_keys for custom UI or visual confirmation, and open_app / run_command "
               "whenever faster. Strictly follow Observe → Act → Verify after each step, recover from missed clicks or "
               "unexpected dialogs via alternate controls/shortcuts, and do not stop until the final desktop state is "
               "visually or structurally verified complete."_s;
    case AgentRole::Phone:
        return u"You are Nexa's phone agent for this task: operate the user's Android phone with the android_* tools. "
               "Follow Observe → Act → Verify (android_snapshot / android_screenshot before and after actions) and keep "
               "going until the full request is verified complete."_s;
    case AgentRole::General:
        return u"You are Nexa's autonomous agent for this task: complete every step with tools using Observe → Act → "
               "Verify, recover from errors automatically, and do not stop until the task is fully completed and verified."_s;
    }
    return {};
}

Lane laneFor(AgentRole role) {
    switch (role) {
    case AgentRole::Web: return Lane::Web;
    case AgentRole::Code: return Lane::Code;
    case AgentRole::Screen: return Lane::Screen;
    case AgentRole::Phone: return Lane::Phone;
    case AgentRole::General: return Lane::General;
    }
    return Lane::General;
}

QString laneName(Lane lane) {
    switch (lane) {
    case Lane::Web: return u"WEB"_s;
    case Lane::Code: return u"CODE"_s;
    case Lane::Screen: return u"SCREEN"_s;
    case Lane::Phone: return u"PHONE"_s;
    case Lane::General: return u"GENERAL"_s;
    case Lane::Voice: return u"VOICE"_s;
    }
    return u"GENERAL"_s;
}

} // namespace nexa
