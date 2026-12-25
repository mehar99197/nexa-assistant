// core/live/PrivacyShield, core/live/LiveMetrics, and system/screen/ScreenStream in-RAM redaction
// & native-resolution cropRegion tests.

#include "core/live/LiveMetrics.h"
#include "core/live/PrivacyShield.h"
#include "system/screen/ScreenStream.h"

#include "QtStringMakers.h"

#include <QColor>
#include <QImage>
#include <QPainter>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

QImage solidImage(int w, int h, QColor color) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(color);
    return img;
}

} // namespace

TEST_CASE("PrivacyShield classifies sensitive windows accurately without false positives", "[live][privacy]") {
    SECTION("detects password managers, private browsing, secret files, and banking/2FA windows") {
        struct SensitiveCase {
            QString app;
            QString title;
            QString expectedRule;
        };
        const QList<SensitiveCase> cases{
            {u"1Password"_s, u"Personal Vault"_s, u"password-manager"_s},
            {u"Bitwarden"_s, u"Bitwarden Desktop"_s, u"password-manager"_s},
            {u"keepassxc"_s, u"passwords.kdbx — KeePassXC"_s, u"password-manager"_s},
            {u"org.gnome.seahorse"_s, u"Passwords and Keys"_s, u"password-manager"_s},
            {u"Google Chrome"_s, u"New Tab - Incognito"_s, u"private-browser"_s},
            {u"Microsoft Edge"_s, u"InPrivate browsing"_s, u"private-browser"_s},
            {u"Firefox"_s, u"Mozilla Firefox (Private Browsing)"_s, u"private-browser"_s},
            {u"Code"_s, u".env.production — Visual Studio Code"_s, u"secret-file"_s},
            {u"Code"_s, u"id_ed25519 — Visual Studio Code"_s, u"secret-file"_s},
            {u"Google Chrome"_s, u"Chase Online Banking - Accounts"_s, u"finance-or-auth"_s},
            {u"Google Chrome"_s, u"Stripe Dashboard — Payouts"_s, u"finance-or-auth"_s},
            {u"Authenticator"_s, u"2FA Recovery Codes"_s, u"finance-or-auth"_s},
        };
        for (const SensitiveCase &c : cases) {
            INFO((c.app + u" | "_s + c.title).toStdString());
            const PrivacyAssessment res = PrivacyShield::classifyWindow(c.app, c.title);
            CHECK(res.sensitive);
            CHECK(res.matchedRule == c.expectedRule);
            CHECK_FALSE(res.reason.isEmpty());
        }
    }

    SECTION("supports user-configured custom blocked apps and keywords") {
        const QStringList blocked = PrivacyShield::parseBlockedAppsText(u"Signal, Slack DM;\nTax Return 2026\nSignal"_s);
        CHECK(blocked == QStringList{u"Signal"_s, u"Slack DM"_s, u"Tax Return 2026"_s});

        const PrivacyAssessment hit = PrivacyShield::classifyWindow(u"Signal Desktop"_s, u"Chat with Alex"_s, blocked);
        CHECK(hit.sensitive);
        CHECK(hit.matchedRule == u"custom:Signal"_s);
    }

    SECTION("never false-positives on routine developer or productivity windows") {
        const QList<QPair<QString, QString>> benign{
            {u"Code"_s, u"LiveModeController.cc — Ai Assistant"_s},
            {u"Google Chrome"_s, u"GitHub - Pull Requests"_s},
            {u"LibreOffice Calc"_s, u"Q4 Budget.ods"_s},
            {u"GNOME Terminal"_s, u"cmake --build build"_s},
            {u"Code"_s, u"environment.md — Docs"_s},
            {QString(), QString()},
        };
        for (const auto &[app, title] : benign) {
            INFO((app + u" | "_s + title).toStdString());
            const PrivacyAssessment res = PrivacyShield::classifyWindow(app, title);
            CHECK_FALSE(res.sensitive);
        }
    }

    SECTION("sanitizeMasks clamps invalid bounds and round-trips JSON") {
        const QList<PrivacyMask> raw{
            PrivacyMask{QRectF(-0.2, 0.1, 0.5, 0.4), u"Chat"_s},
            PrivacyMask{QRectF(0.8, 0.8, 0.5, 0.5), u"Corner"_s},
            PrivacyMask{QRectF(0.5, 0.5, 0.0, 0.2), u"Empty"_s},
        };
        const QList<PrivacyMask> clean = PrivacyShield::sanitizeMasks(raw);
        REQUIRE(clean.size() == 2);
        CHECK(clean.at(0).normalizedRect == QRectF(0.0, 0.1, 0.3, 0.4));
        CHECK(clean.at(1).normalizedRect == QRectF(0.8, 0.8, 0.2, 0.2));

        const PrivacyMask roundTripped = PrivacyMask::fromJson(clean.at(0).toJson());
        CHECK(roundTripped.normalizedRect.x() == Catch::Approx(0.0));
        CHECK(roundTripped.normalizedRect.width() == Catch::Approx(0.3));
        CHECK(roundTripped.label == u"Chat"_s);
    }
}

TEST_CASE("ScreenStream::encodeFrame redacts full frames and masks in RAM before JPEG encoding", "[live][privacy]") {
    // Bright neon green screen simulating sensitive content (e.g. password manager).
    const QImage secretScreen = solidImage(1280, 720, QColor(0, 255, 80));

    SECTION("full Privacy Shield redaction scrubs sensitive pixels before JPEG compression") {
        const ScreenFrame redacted = ScreenStream::encodeFrame(
            secretScreen, QImage{}, QByteArray{}, 1, 1000, 1280, 75, true, true,
            u"Password manager detected"_s, {});

        CHECK(redacted.privacyRedacted);
        CHECK(redacted.privacyReason == u"Password manager detected"_s);
        REQUIRE_FALSE(redacted.jpeg.isEmpty());

        // Decode JPEG back: ZERO neon-green pixels may survive into the compressed JPEG!
        QImage decoded;
        REQUIRE(decoded.loadFromData(redacted.jpeg, "JPEG"));
        for (int y = 0; y < decoded.height(); y += 16) {
            for (int x = 0; x < decoded.width(); x += 16) {
                const QColor c = decoded.pixelColor(x, y);
                CHECK(c.green() < 210);
            }
        }
    }

    SECTION("partial normalized PrivacyMask blacks out only the masked region") {
        const QList<PrivacyMask> masks{PrivacyMask{QRectF(0.0, 0.0, 0.25, 0.25), u"Vault"_s}};
        const ScreenFrame frame =
            ScreenStream::encodeFrame(secretScreen, QImage{}, QByteArray{}, 1, 1000, 1280, 75, true, false, {}, masks);

        CHECK(frame.privacyRedacted);
        QImage decoded;
        REQUIRE(decoded.loadFromData(frame.jpeg, "JPEG"));
        // Inside masked top-left corner -> dark redacted pixel.
        CHECK(decoded.pixelColor(40, 40).green() < 120);
        // Outside masked region -> original bright green preserved.
        CHECK(decoded.pixelColor(900, 500).green() > 220);
    }
}

TEST_CASE("LiveMetrics accumulates encode savings, bandwidth saved, TTFA/TTFT, fast-path, and privacy counts",
          "[live][metrics]") {
    LiveMetrics metrics;
    CHECK(metrics.snapshot().compactBadge().isEmpty());

    metrics.recordFrame(12.0, false, 60 * 1024, 0.45);
    metrics.recordFrame(0.4, true, 60 * 1024, 0.0);
    metrics.recordFrame(0.5, true, 60 * 1024, 0.0);
    metrics.recordFrame(0.6, true, 60 * 1024, 0.0);
    metrics.recordVideoFrameSent();
    metrics.recordVideoFrameSkipped(60 * 1024);
    metrics.recordVideoFrameSkipped(60 * 1024);
    metrics.recordPrivacyRedaction();

    auto snap = metrics.snapshot();
    CHECK(snap.framesCaptured == 4);
    CHECK(snap.framesEncodeSkipped == 3);
    CHECK(snap.encodeSkipPercent() == Catch::Approx(75.0));
    CHECK(snap.videoFramesSent == 1);
    CHECK(snap.videoFramesSkipped == 2);
    CHECK(snap.bandwidthSavedKb() == Catch::Approx(120.0));
    CHECK(snap.privacyRedactions == 1);
    CHECK(snap.detailedSummary().contains(u"75%"_s));
    CHECK(snap.detailedSummary().contains(u"120 KB saved"_s));
    CHECK(snap.detailedSummary().contains(u"Privacy Shield: 1"_s));

    metrics.recordFastPathHit(3);
    snap = metrics.snapshot();
    CHECK(snap.fastPathHits == 1);
    CHECK(snap.lastFastPathMs == 3);
    CHECK(snap.compactBadge() == u"3ms ⚡"_s);
    CHECK(snap.detailedSummary().contains(u"Zero-AI C++ fast path"_s));

    metrics.recordActionLatency(62, 18, 0.14);
    snap = metrics.snapshot();
    CHECK(snap.compactBadge() == u"62ms"_s);
    CHECK(snap.detailedSummary().contains(u"diff 14.0%"_s));

    // Newer response or fast-path events must replace stale action badges immediately.
    metrics.recordResponseLatency(240);
    CHECK(metrics.snapshot().compactBadge() == u"240ms"_s);
    metrics.recordFastPathHit(2);
    CHECK(metrics.snapshot().compactBadge() == u"2ms ⚡"_s);

    metrics.reset();
    CHECK(metrics.snapshot().framesCaptured == 0);
    CHECK(metrics.snapshot().compactBadge().isEmpty());
}
