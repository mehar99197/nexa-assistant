#include "ui/NexaThemes.h"

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QList<ThemePack> buildMissionControl() {
    QList<ThemePack> packs;

    // 1. Halo (Default) — Cyan + Violet on deep slate charcoal, Ring core, Mission Control HUD.
    packs.append(ThemePack{
        .id = u"halo"_s,
        .name = u"Halo"_s,
        .category = QString(NexaThemes::kCategory),
        .blurb = u"Cyan ring core with violet scan arcs · Mission Control HUD"_s,
        .style = CoreStyle::Classic,
        .shape = CoreShape::Ring,
        .tokens = ThemeTokens{
            .ground = QColor(u"#0A0D12"_s),
            .panel = QColor(u"#141921"_s),
            .panelRaised = QColor(u"#1C222D"_s),
            .line = QColor(u"#252E3D"_s),
            .text = QColor(u"#EEF2F7"_s),
            .muted = QColor(u"#8B95A7"_s),
            .idle = QColor(u"#22D3EE"_s),
            .wake = QColor(u"#38BDF8"_s),
            .listen = QColor(u"#34E4F8"_s),
            .stt = QColor(u"#7DD3FC"_s),
            .think = QColor(u"#8B5CF6"_s),
            .act = QColor(u"#34D399"_s),
            .speak = QColor(u"#A78BFA"_s),
            .fast = QColor(u"#E0F2FE"_s),
            .error = QColor(u"#F87171"_s),
            .onAccent = QColor(u"#061016"_s),
        },
        .chrome = ThemeChrome{PanelChrome::Flat, Backdrop::Dots},
    });

    // 2. Nebula — Violet + Cyan on cosmic slate, Plasma Orb core, Mission Control HUD.
    packs.append(ThemePack{
        .id = u"nebula"_s,
        .name = u"Nebula"_s,
        .category = QString(NexaThemes::kCategory),
        .blurb = u"Violet plasma orb with orbiting particles · Mission Control HUD"_s,
        .style = CoreStyle::Nebula,
        .shape = CoreShape::Orb,
        .tokens = ThemeTokens{
            .ground = QColor(u"#0C0A13"_s),
            .panel = QColor(u"#181524"_s),
            .panelRaised = QColor(u"#221E32"_s),
            .line = QColor(u"#2F2947"_s),
            .text = QColor(u"#F1EFFA"_s),
            .muted = QColor(u"#9892B0"_s),
            .idle = QColor(u"#A78BFA"_s),
            .wake = QColor(u"#C084FC"_s),
            .listen = QColor(u"#22D3EE"_s),
            .stt = QColor(u"#67E8F9"_s),
            .think = QColor(u"#C4B5FD"_s),
            .act = QColor(u"#38BDF8"_s),
            .speak = QColor(u"#34D399"_s),
            .fast = QColor(u"#EDE9FE"_s),
            .error = QColor(u"#FB7185"_s),
            .onAccent = QColor(u"#0B0814"_s),
        },
        .chrome = ThemeChrome{PanelChrome::Flat, Backdrop::Vignette},
    });

    // 3. Pulse — Teal + Indigo on obsidian teal, Sonar Iris core, Mission Control HUD.
    packs.append(ThemePack{
        .id = u"pulse"_s,
        .name = u"Pulse"_s,
        .category = QString(NexaThemes::kCategory),
        .blurb = u"Teal sonar rings reactive to your voice · Mission Control HUD"_s,
        .style = CoreStyle::Pulse,
        .shape = CoreShape::Iris,
        .tokens = ThemeTokens{
            .ground = QColor(u"#08100F"_s),
            .panel = QColor(u"#111B1C"_s),
            .panelRaised = QColor(u"#182628"_s),
            .line = QColor(u"#223639"_s),
            .text = QColor(u"#ECF6F5"_s),
            .muted = QColor(u"#87A0A2"_s),
            .idle = QColor(u"#2DD4BF"_s),
            .wake = QColor(u"#34D399"_s),
            .listen = QColor(u"#5EEAD4"_s),
            .stt = QColor(u"#67E8F9"_s),
            .think = QColor(u"#818CF8"_s),
            .act = QColor(u"#38BDF8"_s),
            .speak = QColor(u"#A5B4FC"_s),
            .fast = QColor(u"#CCFBF1"_s),
            .error = QColor(u"#F87171"_s),
            .onAccent = QColor(u"#041514"_s),
        },
        .chrome = ThemeChrome{PanelChrome::Flat, Backdrop::Grid},
    });

    // 4. Eclipse — Ice-Blue + Violet on pure charcoal obsidian, Eclipse Arc core, Mission Control HUD.
    packs.append(ThemePack{
        .id = u"eclipse"_s,
        .name = u"Eclipse"_s,
        .category = QString(NexaThemes::kCategory),
        .blurb = u"Dark disc with living cyan-violet corona · Mission Control HUD"_s,
        .style = CoreStyle::Aurora,
        .shape = CoreShape::Arc,
        .tokens = ThemeTokens{
            .ground = QColor(u"#07080A"_s),
            .panel = QColor(u"#141519"_s),
            .panelRaised = QColor(u"#1E1F25"_s),
            .line = QColor(u"#2B2D36"_s),
            .text = QColor(u"#F1F3F7"_s),
            .muted = QColor(u"#8E94A2"_s),
            .idle = QColor(u"#7DD3FC"_s),
            .wake = QColor(u"#38BDF8"_s),
            .listen = QColor(u"#93C5FD"_s),
            .stt = QColor(u"#A5F3FC"_s),
            .think = QColor(u"#C084FC"_s),
            .act = QColor(u"#34D399"_s),
            .speak = QColor(u"#D8B4FE"_s),
            .fast = QColor(u"#E0F2FE"_s),
            .error = QColor(u"#F87171"_s),
            .onAccent = QColor(u"#07090D"_s),
        },
        .chrome = ThemeChrome{PanelChrome::Flat, Backdrop::Plain},
    });

    return packs;
}

} // namespace

const QList<ThemePack> &NexaThemes::all() {
    static const QList<ThemePack> packs = buildMissionControl();
    return packs;
}

std::optional<ThemePack> NexaThemes::find(const QString &id) {
    const QString key = id.trimmed().toLower();
    for (const ThemePack &pack : all()) {
        if (pack.id == key) return pack;
    }
    return std::nullopt;
}

QString NexaThemes::defaultId() {
    return QString(kDefaultId);
}

ThemePack NexaThemes::resolve(const QString &setting) {
    if (const std::optional<ThemePack> pack = find(setting)) return *pack;
    const QString key = setting.trimmed().toLower();
    if (key.contains(u"nebula"_s) || key.contains(u"violet"_s) || key.contains(u"purple"_s)) {
        return *find(u"nebula"_s);
    }
    if (key.contains(u"pulse"_s) || key.contains(u"teal"_s) || key.contains(u"ocean"_s)) {
        return *find(u"pulse"_s);
    }
    if (key.contains(u"eclipse"_s) || key.contains(u"mono"_s) || key.contains(u"obsidian"_s)) {
        return *find(u"eclipse"_s);
    }
    return *find(defaultId());
}

QString NexaThemes::settingFor(const ThemePack &pack) {
    return pack.id;
}

QStringList NexaThemes::categories() {
    QStringList names;
    for (const ThemePack &pack : all()) {
        if (!names.contains(pack.category)) names.append(pack.category);
    }
    return names;
}

QList<ThemePack> NexaThemes::inCategory(const QString &category) {
    QList<ThemePack> packs;
    for (const ThemePack &pack : all()) {
        if (pack.category == category) packs.append(pack);
    }
    return packs;
}

ThemePack NexaThemes::nextInCategory(const ThemePack &pack) {
    const QList<ThemePack> packs = inCategory(pack.category);
    for (qsizetype i = 0; i < packs.size(); ++i) {
        if (packs.at(i).id == pack.id) return packs.at((i + 1) % packs.size());
    }
    return packs.isEmpty() ? resolve(pack.id) : packs.first();
}

} // namespace nexa
