#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <optional>

namespace nexa {

// One assistant persona preset (Value Object). Customises communication tone and pairs with a
// suggested theme pack while preserving 100% identical access to every PC, browser and Android tool.
struct PersonaSpec {
    QString id;                 // stable config key: "operator", "companion", "engineer", "tactical", "guide"
    QString name;               // shown in the toolbar and Settings → General
    QString summary;            // one-line description for tooltips and Settings
    QString suggestedTheme;     // a theme id resolved through NexaThemes::resolve
    QString instructions;       // grounded tone & communication guidance
    QStringList aliases;        // spoken/typed names for voice & fast-path switching
};

// Catalogue / Registry of grounded assistant personas (pure, no QtWidgets). Every persona merges its
// communication style with Nexa's full system- and Android-control execution discipline.
class Personas {
public:
    static const QList<PersonaSpec> &all();
    // Resolves an id or alias; falls back to the default "operator" persona.
    static const PersonaSpec &resolve(QStringView idOrAlias);
    // Strict lookup for voice/text "switch persona to …" commands; nullopt when unknown.
    static std::optional<PersonaSpec> find(QStringView idOrAlias);
    // Steps round the catalogue (for quick toolbar switching).
    static const PersonaSpec &next(QStringView currentId);
    // Builds the system-prompt section combining the active persona's communication style, optional
    // user style note, and the shared end-to-end tool-execution & completion discipline.
    static QString promptSection(QStringView personaId, QStringView customNote = {});
};

} // namespace nexa
