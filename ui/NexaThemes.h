#pragma once

#include "ui/NexaChrome.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaTheme.h"

#include <QList>
#include <QString>
#include <QStringList>

#include <optional>

namespace nexa {

// One theme pack: a palette (the tokens theme.qss takes) with the core's motion style that suits it, named,
// in a category, and its chrome — how its panels are framed and what lies behind them (NexaChrome). Every
// pack is dark — the owner wants no light look — so a pack differs from the next in its accent, how its
// ground is tinted and how deep it is, how far the state colours wander from the accent and how bright they
// glow, the motion of its core, and, for the HUD packs, its brackets, neon, cut corners, glass or rail over a
// grid, dots, a glow, a horizon or scan lines.
struct ThemePack {
    QString id;          // stable, kebab-case: "halo", "nebula", "pulse", "eclipse"
    QString name;        // "Halo"
    QString category;    // "Mission Control"
    QString blurb;       // one-line description for the gallery & Character card
    CoreStyle style;
    CoreShape shape{CoreShape::Ring};
    ThemeTokens tokens;
    ThemeChrome chrome;  // Glass / Glow / Flat panels over Dots / Vignette / Grid / Plain backdrop
};

// The Mission Control theme catalogue: four dark sci-fi HUD packs (Halo default, Nebula, Pulse, Eclipse).
// All legacy theme ids ("nexa-dark", "mission-dark", "system", "dark", "light", etc.) resolve cleanly to
// a Mission Control pack so existing configs never break.
class NexaThemes {
public:
    static constexpr QLatin1StringView kCategory{"Mission Control"};
    static constexpr QLatin1StringView kDefaultId{"halo"};

    static const QList<ThemePack> &all();
    static std::optional<ThemePack> find(const QString &id);
    // The pack for a setting: an id, a legacy id, or anything unknown (defaults to Halo).
    static ThemePack resolve(const QString &setting);
    // What config.ui.theme holds for a pack.
    static QString settingFor(const ThemePack &pack);
    // The categories in the catalogue's order, and the packs of one.
    static QStringList categories();
    static QList<ThemePack> inCategory(const QString &category);
    // The pack after this one in its category, round and round: the toolbar button steps through them.
    static ThemePack nextInCategory(const ThemePack &pack);
    // The id Nexa falls back to ("halo").
    static QString defaultId();
};

} // namespace nexa
