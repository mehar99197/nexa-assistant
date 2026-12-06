// ui/NexaDesigns: Mission Control designs (Halo default, Nebula, Pulse, Eclipse, Agents Room).

#include "core/config/Config.h"
#include "ui/NexaDesigns.h"
#include "ui/NexaTheme.h"
#include "ui/NexaThemes.h"

#include "QtStringMakers.h"

#include <QSet>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("Every Mission Control design has a unique layout and a valid Mission Control palette") {
    const QList<DesignSpec> &designs = NexaDesigns::all();
    REQUIRE(designs.size() == kWindowLayoutCount);
    QSet<QString> ids;
    QSet<int> layouts;
    for (const DesignSpec &design : designs) {
        INFO(design.id.toStdString());
        ids.insert(design.id);
        layouts.insert(static_cast<int>(design.layout));
        CHECK_FALSE(design.name.isEmpty());
        CHECK_FALSE(design.blurb.isEmpty());
        REQUIRE(NexaThemes::find(design.palette).has_value());
        const ThemePack pack = NexaThemes::resolve(design.palette);
        const QString sheet = NexaTheme::styleSheet(pack.tokens, pack.style, design, pack.chrome);
        CHECK_FALSE(sheet.contains(u'@'));
        CHECK(sheet.contains(u"qproperty-coreShape: %1;"_s.arg(static_cast<int>(design.shape))));
    }
    CHECK(ids.size() == designs.size());
    CHECK(layouts.size() == kWindowLayoutCount);
}

TEST_CASE("Halo is the default Mission Control design and unknown ids resolve to Halo") {
    CHECK(Config{}.ui.design == u"halo"_s);
    CHECK(Config{}.ui.theme == u"halo"_s);
    CHECK(NexaDesigns::resolve(u"halo"_s).layout == WindowLayout::Halo);
    CHECK(NexaDesigns::resolve(u"nebula"_s).layout == WindowLayout::Nebula);
    CHECK(NexaDesigns::resolve(u"pulse"_s).layout == WindowLayout::Pulse);
    CHECK(NexaDesigns::resolve(u"eclipse"_s).layout == WindowLayout::Eclipse);
    CHECK(NexaDesigns::resolve(u"agents"_s).layout == WindowLayout::MissionControl);
    CHECK(NexaDesigns::resolve(u"studio"_s).id == u"halo"_s);
    CHECK(NexaDesigns::resolve(u"no-such-design"_s).id == u"halo"_s);
    CHECK(NexaDesigns::fontFamily(FontFace::Mono) == NexaTheme::monoFamily());
    CHECK_FALSE(NexaDesigns::fontFamily(FontFace::Sans).isEmpty());
    CHECK(NexaDesigns::fontFamily(FontFace::Serif) == u"serif"_s);
}
