#include "core/agent/Persona.h"

using namespace Qt::StringLiterals;

namespace nexa {

const QList<PersonaSpec> &Personas::all() {
    static const QList<PersonaSpec> catalogue{
        PersonaSpec{
            .id = u"operator"_s,
            .name = u"Operator"_s,
            .summary = u"Direct systems operator — acts immediately with tools and reports concisely"_s,
            .suggestedTheme = u"mission-dark"_s,
            .instructions = u"Communication style — Operator: Be crisp, direct and action-first. Carry out tasks "
                            "immediately through tools with zero filler, and report results in clear, compact lines."_s,
            .aliases = {u"operator"_s, u"nexa"_s, u"default"_s, u"standard"_s, u"normal"_s},
        },
        PersonaSpec{
            .id = u"companion"_s,
            .name = u"Companion"_s,
            .summary = u"Warm, natural desk companion tone merged with full PC and phone control"_s,
            .suggestedTheme = u"hud-jarvis"_s,
            .instructions = u"Communication style — Companion: Use a warm, natural, conversational tone while staying "
                            "grounded and practical. Carry out every system and phone action decisively with your "
                            "tools, then summarize what you did in plain, approachable language."_s,
            .aliases = {u"companion"_s, u"friendly"_s, u"desk companion"_s, u"assistant"_s, u"human-like"_s},
        },
        PersonaSpec{
            .id = u"engineer"_s,
            .name = u"Engineer"_s,
            .summary = u"Methodical systems architect — verifies exit codes, state and edge cases"_s,
            .suggestedTheme = u"hud-console"_s,
            .instructions = u"Communication style — Engineer: Operate like a methodical senior systems engineer. "
                            "Inspect state when uncertain, verify exit codes and outputs after running tools, handle "
                            "edge cases cleanly, and give structured technical summaries."_s,
            .aliases = {u"engineer"_s, u"architect"_s, u"developer"_s, u"coder"_s, u"technical"_s},
        },
        PersonaSpec{
            .id = u"tactical"_s,
            .name = u"Tactical"_s,
            .summary = u"Ultra-brief hands-free commander — minimal words, full multi-step execution"_s,
            .suggestedTheme = u"hud-stark"_s,
            .instructions = u"Communication style — Tactical: Optimise for hands-free voice and mobile control. "
                            "Execute every step of multi-step instructions thoroughly with tools, then confirm "
                            "completion in one brief, plain sentence."_s,
            .aliases = {u"tactical"_s, u"minimal"_s, u"concise"_s, u"brief"_s, u"commander"_s, u"fast"_s},
        },
        PersonaSpec{
            .id = u"guide"_s,
            .name = u"Guide"_s,
            .summary = u"Patient, clear walkthrough tone while performing actions directly for you"_s,
            .suggestedTheme = u"hud-aurora"_s,
            .instructions = u"Communication style — Guide: Be patient, clear and easy to follow. Perform the requested "
                            "work directly with your tools (never ask the user to manually do what a tool can do), "
                            "and briefly note the steps you completed."_s,
            .aliases = {u"guide"_s, u"coach"_s, u"mentor"_s, u"teacher"_s, u"helper"_s},
        },
    };
    return catalogue;
}

std::optional<PersonaSpec> Personas::find(QStringView idOrAlias) {
    const QString cleaned = idOrAlias.trimmed().toString().toLower();
    if (cleaned.isEmpty()) return std::nullopt;
    for (const PersonaSpec &spec : all()) {
        if (spec.id == cleaned || spec.name.toLower() == cleaned) return spec;
        for (const QString &alias : spec.aliases) {
            if (alias == cleaned) return spec;
        }
    }
    return std::nullopt;
}

const PersonaSpec &Personas::resolve(QStringView idOrAlias) {
    const QString cleaned = idOrAlias.trimmed().toString().toLower();
    for (const PersonaSpec &spec : all()) {
        if (spec.id == cleaned || spec.name.toLower() == cleaned || spec.aliases.contains(cleaned)) return spec;
    }
    return all().first();
}

const PersonaSpec &Personas::next(QStringView currentId) {
    const QList<PersonaSpec> &list = all();
    const QString resolved = resolve(currentId).id;
    for (qsizetype i = 0; i < list.size(); ++i) {
        if (list.at(i).id == resolved) return list.at((i + 1) % list.size());
    }
    return list.first();
}

QString Personas::promptSection(QStringView personaId, QStringView customNote) {
    const PersonaSpec &spec = resolve(personaId);
    QString section = spec.instructions;
    const QString note = customNote.trimmed().toString();
    if (!note.isEmpty()) {
        section += u"\nAdditional user-configured communication style preference: "_s + note;
    }
    section += u"\n\nExecution & control discipline (active across every persona and model): "
               "Your communication style merges with full control over all offered PC, browser, screen, camera and "
               "Android tools. Complete every part of the user's request end-to-end before stopping: call the needed "
               "tools immediately in the same turn (never announce an action and stop), verify each tool's result "
               "before moving on, recover from transient errors by inspecting current state, and finish only once all "
               "requested actions are done or genuinely waiting on user permission."_s;
    return section;
}

} // namespace nexa
