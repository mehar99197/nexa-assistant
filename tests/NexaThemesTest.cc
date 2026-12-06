// ui/NexaThemes: ONLY the 4 Mission Control dark sci-fi packs exist (Halo default, Nebula, Pulse, Eclipse).

#include "ui/NexaChrome.h"
#include "ui/NexaCoreSpec.h"
#include "ui/NexaDesigns.h"
#include "ui/NexaTheme.h"
#include "ui/NexaThemes.h"

#include "QtStringMakers.h"

#include <QRegularExpression>
#include <QSet>

#include <catch2/catch_test_macros.hpp>

#include <cmath>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

double luminance(const QColor &colour) {
    const auto channel = [](double c) { return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); };
    return 0.2126 * channel(colour.redF()) + 0.7152 * channel(colour.greenF()) + 0.0722 * channel(colour.blueF());
}

double contrast(const QColor &a, const QColor &b) {
    const double la = luminance(a);
    const double lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

} // namespace

TEST_CASE("Only the 4 Mission Control themes exist, every one dark, high-contrast, and valid") {
    const QList<ThemePack> &packs = NexaThemes::all();
    REQUIRE(packs.size() == 4);
    CHECK(NexaThemes::categories() == QStringList{u"Mission Control"_s});
    CHECK(NexaThemes::defaultId() == u"halo"_s);

    QSet<QString> ids;
    QSet<QString> names;
    const QRegularExpression kebab(u"^[a-z]+(-[a-z]+)*$"_s);
    for (const ThemePack &pack : packs) {
        INFO(pack.id.toStdString());
        ids.insert(pack.id);
        names.insert(pack.name);
        CHECK(kebab.match(pack.id).hasMatch());
        CHECK(pack.category == u"Mission Control"_s);
        CHECK_FALSE(pack.name.isEmpty());
        CHECK_FALSE(pack.blurb.isEmpty());
        CHECK(pack.tokens.ground.lightness() < 30);
        CHECK(pack.tokens.panel.lightness() < 60);
        CHECK(pack.tokens.text.lightness() > 210);
        CHECK(contrast(pack.tokens.text, pack.tokens.ground) >= 10.0);
        CHECK(contrast(pack.tokens.text, pack.tokens.panel) >= 10.0);
        CHECK(contrast(pack.tokens.muted, pack.tokens.ground) >= 4.0);
        for (const CoreMode mode : kCoreModes) CHECK(contrast(pack.tokens.stateColor(mode), pack.tokens.ground) >= 3.0);

        const QString sheet = NexaTheme::styleSheet(pack.tokens, pack.style, NexaDesigns::resolve(pack.id), pack.chrome);
        CHECK_FALSE(sheet.contains(u'@'));
        CHECK(sheet.contains(u"qproperty-coreStyle: %1;"_s.arg(static_cast<int>(pack.style))));
        CHECK(NexaThemes::resolve(NexaThemes::settingFor(pack)).id == pack.id);
    }
    CHECK(ids == QSet<QString>{u"halo"_s, u"nebula"_s, u"pulse"_s, u"eclipse"_s});
    CHECK(names.size() == 4);
}

TEST_CASE("Legacy theme ids and unknown names safely resolve to Mission Control packs") {
    CHECK(NexaThemes::resolve(u"halo"_s).id == u"halo"_s);
    CHECK(NexaThemes::resolve(u"nebula"_s).id == u"nebula"_s);
    CHECK(NexaThemes::resolve(u"pulse"_s).id == u"pulse"_s);
    CHECK(NexaThemes::resolve(u"eclipse"_s).id == u"eclipse"_s);
    CHECK(NexaThemes::resolve(u"system"_s).id == u"halo"_s);
    CHECK(NexaThemes::resolve(u"dark"_s).id == u"halo"_s);
    CHECK(NexaThemes::resolve(u"light"_s).id == u"halo"_s);
    CHECK(NexaThemes::resolve(u"nexa-dark"_s).id == u"halo"_s);
    CHECK(NexaThemes::resolve(u"mission-dark"_s).id == u"halo"_s);
    CHECK(NexaThemes::resolve(u"ocean-dark"_s).id == u"pulse"_s);
    CHECK(NexaThemes::resolve(u"space-nebula"_s).id == u"nebula"_s);
    CHECK(NexaThemes::resolve(u"mono-graphite"_s).id == u"eclipse"_s);
    CHECK(NexaThemes::resolve(u"no-such-theme"_s).id == u"halo"_s);

    CHECK_FALSE(NexaThemes::find(u"neon-cyan"_s).has_value());
    CHECK_FALSE(NexaThemes::find(u"nature-forest"_s).has_value());
    CHECK_FALSE(NexaThemes::find(u"hud-console"_s).has_value());

    // Cycling walks Halo -> Nebula -> Pulse -> Eclipse -> Halo.
    ThemePack cur = NexaThemes::resolve(u"halo"_s);
    cur = NexaThemes::nextInCategory(cur);
    CHECK(cur.id == u"nebula"_s);
    cur = NexaThemes::nextInCategory(cur);
    CHECK(cur.id == u"pulse"_s);
    cur = NexaThemes::nextInCategory(cur);
    CHECK(cur.id == u"eclipse"_s);
    cur = NexaThemes::nextInCategory(cur);
    CHECK(cur.id == u"halo"_s);
}
