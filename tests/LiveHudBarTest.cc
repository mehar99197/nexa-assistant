#include "app/LiveHudBar.h"

#include "QtStringMakers.h"
#include "ui/NexaThemes.h"

#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSignalSpy>
#include <QTest>
#include <QToolButton>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

bool hasNonTransparentPixels(const QImage &image) {
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) return false;
    const QImage rgba = image.convertToFormat(QImage::Format_ARGB32);
    int nonEmpty = 0;
    for (int y = 0; y < rgba.height(); ++y) {
        const auto *line = reinterpret_cast<const QRgb *>(rgba.constScanLine(y));
        for (int x = 0; x < rgba.width(); ++x) {
            if (qAlpha(line[x]) > 0) ++nonEmpty;
        }
    }
    return nonEmpty > (rgba.width() * rgba.height()) / 10;
}

} // namespace

TEST_CASE("LiveHudBar applies themes and renders non-empty offscreen visual output") {
    LiveHudBar hud;
    hud.setCoreAnimated(false);

    const ThemePack hudPack = NexaThemes::resolve(u"hud-jarvis"_s);
    hud.applyTheme(hudPack);
    CHECK(hud.theme().id == hudPack.id);

    hud.setPhase(LivePhase::Watching);
    hud.setEngine(LiveEngineKind::GeminiLive);
    hud.setAudioLevel(0.65);
    hud.setTranscriptTicker(u"Watching active window and listening for your next instruction"_s);
    hud.show();
    QTest::qWait(30);

    const QPixmap snap = hud.grab();
    REQUIRE_FALSE(snap.isNull());
    const QImage img = snap.toImage();
    CHECK(img.width() >= 600);
    CHECK(img.height() >= 40);
    CHECK(hasNonTransparentPixels(img));

    // Also verify Flat chrome theme pack renders cleanly.
    const ThemePack flatPack = NexaThemes::resolve(NexaThemes::defaultId());
    hud.applyTheme(flatPack);
    QTest::qWait(20);
    CHECK(hasNonTransparentPixels(hud.grab().toImage()));
}

TEST_CASE("LiveHudBar emits mode toggle, engine switch, stop, and expand signals") {
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    hud.show();
    QTest::qWait(20);

    QSignalSpy modeSpy(&hud, &LiveHudBar::modeToggled);
    QSignalSpy engineSpy(&hud, &LiveHudBar::engineToggleRequested);
    QSignalSpy stopSpy(&hud, &LiveHudBar::stopRequested);
    QSignalSpy expandSpy(&hud, &LiveHudBar::expandRequested);

    auto *guideBtn = hud.findChild<QPushButton *>(u"liveModeGuide"_s);
    auto *actBtn = hud.findChild<QPushButton *>(u"liveModeAct"_s);
    auto *engineBtn = hud.findChild<QPushButton *>(u"liveEngineBadge"_s);
    auto *stopBtn = hud.findChild<QPushButton *>(u"liveStopButton"_s);
    auto *expandBtn = hud.findChild<QToolButton *>(u"liveExpandButton"_s);

    REQUIRE(guideBtn != nullptr);
    REQUIRE(actBtn != nullptr);
    REQUIRE(engineBtn != nullptr);
    REQUIRE(stopBtn != nullptr);
    REQUIRE(expandBtn != nullptr);

    guideBtn->click();
    REQUIRE(modeSpy.count() == 1);
    CHECK(qvariant_cast<LiveModeKind>(modeSpy.at(0).at(0)) == LiveModeKind::Guide);
    CHECK(hud.mode() == LiveModeKind::Guide);

    actBtn->click();
    REQUIRE(modeSpy.count() == 2);
    CHECK(qvariant_cast<LiveModeKind>(modeSpy.at(1).at(0)) == LiveModeKind::Act);
    CHECK(hud.mode() == LiveModeKind::Act);

    engineBtn->click();
    CHECK(engineSpy.count() == 1);

    stopBtn->click();
    CHECK(stopSpy.count() == 1);

    expandBtn->click();
    CHECK(expandSpy.count() == 1);
}

TEST_CASE("LiveHudBar inline approval strip shows details and emits Approve or Deny") {
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    hud.show();
    QTest::qWait(20);

    QSignalSpy decisionSpy(&hud, &LiveHudBar::approvalDecided);
    CHECK_FALSE(hud.hasPendingApproval());

    hud.showApproval(42, u"run_command"_s, u"rm -rf /tmp/scratch"_s, u"Deletes files permanently"_s);
    CHECK(hud.hasPendingApproval());
    REQUIRE(hud.pendingApprovalId().has_value());
    CHECK(*hud.pendingApprovalId() == 42);

    auto *approveBtn = hud.findChild<QPushButton *>(u"liveApproveButton"_s);
    auto *denyBtn = hud.findChild<QPushButton *>(u"liveDenyButton"_s);
    REQUIRE(approveBtn != nullptr);
    REQUIRE(denyBtn != nullptr);

    approveBtn->click();
    REQUIRE(decisionSpy.count() == 1);
    CHECK(decisionSpy.at(0).at(0).toULongLong() == 42);
    CHECK(decisionSpy.at(0).at(1).toBool() == true);
    CHECK_FALSE(hud.hasPendingApproval());

    hud.showApproval(77, u"send_email"_s, u"Send invoice to client"_s, u"External communication"_s);
    CHECK(hud.hasPendingApproval());
    denyBtn->click();
    REQUIRE(decisionSpy.count() == 2);
    CHECK(decisionSpy.at(1).at(0).toULongLong() == 77);
    CHECK(decisionSpy.at(1).at(1).toBool() == false);
    CHECK_FALSE(hud.hasPendingApproval());
}

TEST_CASE("LiveHudBar takeover paused strip shows reason and emits Resume and Stop") {
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    hud.show();
    QTest::qWait(20);

    QSignalSpy resumeSpy(&hud, &LiveHudBar::resumeRequested);
    QSignalSpy stopSpy(&hud, &LiveHudBar::stopRequested);

    CHECK_FALSE(hud.isPausedVisible());
    hud.showPaused(u"You moved the mouse"_s);
    CHECK(hud.isPausedVisible());

    auto *pausedLabel = hud.findChild<QLabel *>(u"livePausedLabel"_s);
    auto *resumeBtn = hud.findChild<QPushButton *>(u"liveResumeButton"_s);
    auto *pausedStopBtn = hud.findChild<QPushButton *>(u"livePausedStopButton"_s);
    REQUIRE(pausedLabel != nullptr);
    REQUIRE(resumeBtn != nullptr);
    REQUIRE(pausedStopBtn != nullptr);
    CHECK(pausedLabel->text().contains(u"You moved the mouse"_s));

    resumeBtn->click();
    CHECK(resumeSpy.count() == 1);

    pausedStopBtn->click();
    CHECK(stopSpy.count() == 1);

    hud.clearPaused();
    CHECK_FALSE(hud.isPausedVisible());
}

TEST_CASE("LiveHudBar supports Ctrl+D input mode switch, Escape signal, and Enter text submit") {
    LiveHudBar hud;
    hud.setCoreAnimated(false);
    hud.show();
    QTest::qWait(20);

    QSignalSpy inputSpy(&hud, &LiveHudBar::inputModeToggled);
    QSignalSpy submitSpy(&hud, &LiveHudBar::textSubmitted);
    QSignalSpy escSpy(&hud, &LiveHudBar::escapePressed);

    auto *input = hud.findChild<QLineEdit *>(u"liveTextInput"_s);
    REQUIRE(input != nullptr);
    CHECK(hud.inputMode() == LiveInputMode::Voice);

    // Ctrl+D switches Voice -> Text.
    QTest::keyClick(&hud, Qt::Key_D, Qt::ControlModifier);
    REQUIRE(inputSpy.count() == 1);
    CHECK(qvariant_cast<LiveInputMode>(inputSpy.at(0).at(0)) == LiveInputMode::Text);
    CHECK(hud.inputMode() == LiveInputMode::Text);

    // Typing and pressing Enter submits trimmed prompt and clears field.
    input->setText(u"  click the settings icon  "_s);
    QTest::keyClick(input, Qt::Key_Return);
    REQUIRE(submitSpy.count() == 1);
    CHECK(submitSpy.at(0).at(0).toString() == u"click the settings icon"_s);
    CHECK(input->text().isEmpty());

    // Escape inside the text field emits escapePressed().
    QTest::keyClick(input, Qt::Key_Escape);
    CHECK(escSpy.count() == 1);

    // Ctrl+D inside the text field toggles back Text -> Voice.
    QTest::keyClick(input, Qt::Key_D, Qt::ControlModifier);
    REQUIRE(inputSpy.count() == 2);
    CHECK(qvariant_cast<LiveInputMode>(inputSpy.at(1).at(0)) == LiveInputMode::Voice);
    CHECK(hud.inputMode() == LiveInputMode::Voice);

    // HUD allows keyboard focus into liveTextInput on Wayland (no WindowDoesNotAcceptFocus)
    // while action buttons use NoFocus so clicking them never steals target-app focus.
    CHECK_FALSE(hud.windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
    CHECK(hud.focusPolicy() == Qt::NoFocus);
    auto *stopBtn = hud.findChild<QPushButton *>(u"liveStopButton"_s);
    REQUIRE(stopBtn != nullptr);
    CHECK(stopBtn->focusPolicy() == Qt::NoFocus);
}
