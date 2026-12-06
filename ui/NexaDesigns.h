#pragma once

#include "ui/NexaCoreSpec.h"

#include <QList>
#include <QString>

#include <optional>

namespace nexa {

// Mission Control window layouts: the 4 Stonic-inspired Mission Control HUD themes plus the multi-agent room.
enum class WindowLayout {
    Halo,           // Default: Your World + Globe left, Wired PCB Core Stage center, Voice/Notes/History/Missions right
    Nebula,         // Compact icon rail + ambient plasma core stage + telemetry panel
    Pulse,          // Calm full-bleed voice stage + 4-card bottom dock + collapsible drawer
    Eclipse,        // Mirrored obsidian command deck (Voice/History left, Core Stage center, Your World right)
    MissionControl, // Multi-agent control room: Agents rail | Core card & Mission board | Live activity stream
};
inline constexpr int kWindowLayoutCount = 5;

// What the transcript draws around what you said.
enum class BubbleStyle { Bubbles, Lines, Cards };

enum class FontFace { Sans, Mono, Serif };

// A Mission Control design: layout, core shape & motion, corners, typography, and paired palette.
struct DesignSpec {
    QString id;             // "halo", "nebula", "pulse", "eclipse", "agents"
    QString name;           // "Halo"
    QString blurb;          // one line for the gallery
    WindowLayout layout{WindowLayout::Halo};
    CoreShape shape{CoreShape::Ring};
    CoreStyle motion{CoreStyle::Classic};
    BubbleStyle bubbles{BubbleStyle::Cards};
    FontFace font{FontFace::Sans};
    int fontPoints{0};      // added to the system's size
    int radius{12};         // the corners, in pixels
    QString palette;        // the ui.theme setting the design was drawn in
};

// The catalogue of Mission Control designs. Legacy ids ("studio", "mission", etc.) resolve to Halo.
class NexaDesigns {
public:
    static const QList<DesignSpec> &all();
    static std::optional<DesignSpec> find(const QString &id);
    static DesignSpec resolve(const QString &id);          // unknown / legacy → Halo
    static QString layoutName(WindowLayout layout);
    static QString fontFamily(FontFace face);               // what the stylesheet asks for
};

} // namespace nexa
