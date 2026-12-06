// Settings → General's Mission Control theme gallery and accessibility toggle.

#include "app/SettingsDialog.h"
#include "app/SystemStatus.h"
#include "core/ai/ProviderRegistry.h"
#include "core/net/HttpClient.h"
#include "ui/NexaThemes.h"

#include "QtStringMakers.h"

#include <QAbstractButton>
#include <QCheckBox>
#include <QListWidget>
#include <QPushButton>

#include <catch2/catch_test_macros.hpp>

#include <memory>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

struct ThemeRig {
    void open(const QString &theme) {
        Config config;
        config.ui.theme = theme;
        config.providers = {ProviderConfig{.id = u"groq"_s, .kind = QString(kKindOpenAiCompatible), .name = u"Groq"_s,
                                           .baseUrl = u"https://api.groq.com/openai/v1"_s}};
        config.activeProvider = u"groq"_s;
        SystemStatus status;
        dialog = std::make_unique<SettingsDialog>(config, &registry, &http, status);
        dialog->show();
    }
    QListWidget *gallery() const { return dialog->findChild<QListWidget *>(u"themeGallery"_s); }
    QAbstractButton *chip(const QString &category) const {
        for (QPushButton *button : dialog->findChildren<QPushButton *>(u"galleryChip"_s)) {
            if (button->property("category").toString() == category) return button;
        }
        return nullptr;
    }
    QStringList shown() const {
        QStringList ids;
        for (int i = 0; i < gallery()->count(); ++i) ids.append(gallery()->item(i)->data(Qt::UserRole).toString());
        return ids;
    }
    QString current() const {
        const QListWidgetItem *item = gallery()->currentItem();
        return item ? item->data(Qt::UserRole).toString() : QString();
    }

    HttpClient http;
    ProviderRegistry registry{&http};
    std::unique_ptr<SettingsDialog> dialog;
};

} // namespace

TEST_CASE("The theme gallery shows only the 4 Mission Control packs and saves selection") {
    ThemeRig rig;
    rig.open(u"nebula"_s);
    REQUIRE(rig.gallery());
    CHECK(rig.shown().size() == 4);
    CHECK(rig.shown().first() == u"halo"_s);
    CHECK(rig.current() == u"nebula"_s);
    REQUIRE(rig.chip(u"Mission Control"_s));
    CHECK(rig.chip(u"Nature"_s) == nullptr);
    CHECK(rig.chip(u"Neon"_s) == nullptr);

    rig.gallery()->setCurrentRow(2);
    CHECK(rig.current() == u"pulse"_s);
    rig.dialog->accept();
    CHECK(rig.dialog->config().ui.theme == u"pulse"_s);
}

TEST_CASE("Legacy theme settings map cleanly to Mission Control packs in the gallery") {
    ThemeRig rig;
    rig.open(u"system"_s);
    CHECK(rig.current() == u"halo"_s);
    rig.dialog->accept();
    CHECK(rig.dialog->config().ui.theme == u"halo"_s);

    rig.open(u"ocean-light"_s);
    CHECK(rig.current() == u"pulse"_s);
    rig.dialog->accept();
    CHECK(rig.dialog->config().ui.theme == u"pulse"_s);
}

TEST_CASE("Settings → General has the screen-as-text group, its switch disabled without an accessibility bus") {
    ThemeRig rig;
    rig.open(u"halo"_s);
    auto *box = rig.dialog->findChild<QCheckBox *>(u"exposeContents"_s);
    REQUIRE(box != nullptr);
    CHECK_FALSE(box->isEnabled());
    CHECK_FALSE(box->isChecked());
#ifdef Q_OS_WIN
    CHECK(box->text().contains(u"Windows UI Automation"_s));
#else
    CHECK(box->text().contains(u"GNOME's accessibility switch"_s));
#endif
}
