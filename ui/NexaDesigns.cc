#include "ui/NexaDesigns.h"

#include <QFontDatabase>

using namespace Qt::StringLiterals;

namespace nexa {

const QList<DesignSpec> &NexaDesigns::all() {
    static const QList<DesignSpec> designs{
        DesignSpec{u"halo"_s, u"Halo — Command Split"_s,
                   u"Your World + 3D Globe left, wired PCB core stage center, Voice/Notes/History/Missions right."_s,
                   WindowLayout::Halo, CoreShape::Ring, CoreStyle::Classic, BubbleStyle::Cards, FontFace::Sans, 0, 12,
                   u"halo"_s},
        DesignSpec{u"nebula"_s, u"Nebula — Rail Command"_s,
                   u"Ambient violet plasma core with side icon rail, circuit traces, and Your World dock."_s,
                   WindowLayout::Nebula, CoreShape::Orb, CoreStyle::Nebula, BubbleStyle::Cards, FontFace::Sans, 0, 14,
                   u"nebula"_s},
        DesignSpec{u"pulse"_s, u"Pulse — Calm Stage"_s,
                   u"Spacious voice-first sonar stage with 4-card bottom dock and slide-in panel."_s,
                   WindowLayout::Pulse, CoreShape::Iris, CoreStyle::Pulse, BubbleStyle::Bubbles, FontFace::Sans, 0, 14,
                   u"pulse"_s},
        DesignSpec{u"eclipse"_s, u"Eclipse — Mirrored HUD"_s,
                   u"Obsidian corona deck: Voice/History left, wired core stage center, Your World right."_s,
                   WindowLayout::Eclipse, CoreShape::Arc, CoreStyle::Aurora, BubbleStyle::Cards, FontFace::Sans, 0, 12,
                   u"eclipse"_s},
        DesignSpec{u"agents"_s, u"Mission Board — Agents Room"_s,
                   u"Multi-agent control room: Agents rail on the left, Mission board in the middle, live activity on the right."_s,
                   WindowLayout::MissionControl, CoreShape::Ring, CoreStyle::Comet, BubbleStyle::Cards, FontFace::Sans, 0, 10,
                   u"halo"_s},
    };
    return designs;
}

std::optional<DesignSpec> NexaDesigns::find(const QString &id) {
    const QString key = id.trimmed().toLower();
    for (const DesignSpec &design : all()) {
        if (design.id == key) return design;
    }
    return std::nullopt;
}

DesignSpec NexaDesigns::resolve(const QString &id) {
    if (const std::optional<DesignSpec> design = find(id)) return *design;
    return all().first();   // Halo (default Mission Control layout)
}

QString NexaDesigns::layoutName(WindowLayout layout) {
    switch (layout) {
    case WindowLayout::Halo: return u"Halo"_s;
    case WindowLayout::Nebula: return u"Nebula"_s;
    case WindowLayout::Pulse: return u"Pulse"_s;
    case WindowLayout::Eclipse: return u"Eclipse"_s;
    case WindowLayout::MissionControl: return u"Mission Board"_s;
    }
    return {};
}

QString NexaDesigns::fontFamily(FontFace face) {
    switch (face) {
    case FontFace::Sans: return QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
    case FontFace::Mono: return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    case FontFace::Serif: return u"serif"_s;
    }
    return {};
}

} // namespace nexa
