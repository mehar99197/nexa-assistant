// ui/OverlayScene & ui/OverlayPainter: scene model (upsert, remove, TTL pruning, fade curves,
// coordinate mapping) and pure 60fps QPainter rendering onto offscreen QImage canvases.

#include "ui/NexaTheme.h"
#include "ui/OverlayPainter.h"
#include "ui/OverlayScene.h"

#include "QtStringMakers.h"

#include <QColor>
#include <QImage>
#include <QPainter>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <limits>

using namespace nexa;
using namespace Qt::StringLiterals;
using Catch::Approx;

namespace {

QImage paintScene(const OverlayScene &scene, const QSize &size, qint64 nowMs,
                  const ThemeTokens &tokens = NexaTheme::tokens(ThemeScheme::Dark)) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    OverlayPainter::paint(painter, QSizeF(size), scene, tokens, nowMs);
    return image;
}

int nonTransparentPixels(const QImage &image, const QRect &region = {}) {
    const QRect area = region.isValid() ? region.intersected(image.rect()) : image.rect();
    int count = 0;
    for (int y = area.top(); y <= area.bottom(); ++y) {
        for (int x = area.left(); x <= area.right(); ++x) {
            if (qAlpha(image.pixel(x, y)) > 0) ++count;
        }
    }
    return count;
}

} // namespace

TEST_CASE("OverlayScene supports upsert, replacement by id, removal, and auto-generated ids") {
    OverlayScene scene;
    CHECK_FALSE(scene.hasActiveVisuals());
    CHECK(scene.items().isEmpty());

    OverlayItem a;
    a.id = u"btn-save"_s;
    a.kind = OverlayKind::Box;
    a.rect = QRectF(10, 20, 100, 40);
    a.label = u"Save"_s;
    a.createdMs = 100;
    scene.upsert(a);

    REQUIRE(scene.items().size() == 1);
    CHECK(scene.hasActiveVisuals());
    CHECK(scene.items().first().label == u"Save"_s);

    // Upsert with the same id replaces in place rather than duplicating.
    a.label = u"Save Changes"_s;
    scene.upsert(a);
    REQUIRE(scene.items().size() == 1);
    CHECK(scene.items().first().label == u"Save Changes"_s);

    // Empty id gets an auto-generated non-empty id.
    OverlayItem autoItem;
    autoItem.kind = OverlayKind::Circle;
    autoItem.to = QPointF(200, 200);
    scene.upsert(autoItem);
    REQUIRE(scene.items().size() == 2);
    CHECK_FALSE(scene.items().at(1).id.isEmpty());

    CHECK_FALSE(scene.remove(u"nonexistent"_s));
    CHECK(scene.remove(u"btn-save"_s));
    REQUIRE(scene.items().size() == 1);
    CHECK(scene.remove(scene.items().first().id));
    CHECK_FALSE(scene.hasActiveVisuals());
}

TEST_CASE("OverlayScene clearAnnotations keeps ripples, drag trails, and watch border; clearAll resets everything") {
    OverlayScene scene;
    scene.setWatchBorder(true, u"NEXA LIVE · GUIDE"_s);
    CHECK(scene.watchBorderActive());
    CHECK(scene.watchBorderBadge() == u"NEXA LIVE · GUIDE"_s);

    OverlayItem box;
    box.id = u"b1"_s;
    box.kind = OverlayKind::Box;
    box.rect = QRectF(10, 10, 50, 50);
    scene.upsert(box);

    OverlayItem arrow;
    arrow.id = u"a1"_s;
    arrow.kind = OverlayKind::Arrow;
    arrow.from = QPointF(0, 0);
    arrow.to = QPointF(100, 100);
    scene.upsert(arrow);

    scene.addClickRipple(QPointF(150, 150), QSizeF(1920, 1080), 1000);
    scene.addDragTrail(QPointF(100, 100), QPointF(300, 200), QSizeF(1920, 1080), 1000);
    REQUIRE(scene.items().size() == 4);

    scene.clearAnnotations();
    REQUIRE(scene.items().size() == 2);
    CHECK(scene.items().at(0).kind == OverlayKind::ClickRipple);
    CHECK(scene.items().at(0).ttlMs == OverlayScene::kClickRippleTtlMs);
    CHECK(scene.items().at(1).kind == OverlayKind::DragTrail);
    CHECK(scene.items().at(1).ttlMs == OverlayScene::kDragTrailTtlMs);
    CHECK(scene.watchBorderActive());
    CHECK(scene.watchBorderBadge() == u"NEXA LIVE · GUIDE"_s);

    scene.clearAll();
    CHECK(scene.items().isEmpty());
    CHECK_FALSE(scene.watchBorderActive());
    CHECK(scene.watchBorderBadge().isEmpty());
    CHECK_FALSE(scene.hasActiveVisuals());
}

TEST_CASE("OverlayScene prunes expired items while keeping persistent annotations and watch border") {
    OverlayScene scene;

    OverlayItem transient;
    transient.id = u"temp"_s;
    transient.kind = OverlayKind::Box;
    transient.createdMs = 1000;
    transient.ttlMs = 2000;
    scene.upsert(transient);

    OverlayItem persistent;
    persistent.id = u"perm"_s;
    persistent.kind = OverlayKind::Callout;
    persistent.label = u"Pinned"_s;
    persistent.createdMs = 1000;
    persistent.ttlMs = 0; // persistent until cleared
    scene.upsert(persistent);

    scene.addClickRipple(QPointF(50, 50), QSizeF(800, 600), 1000); // ttl 650

    CHECK(scene.pruneExpired(1600));
    CHECK(scene.items().size() == 3);

    // At 1650 the click ripple expires.
    CHECK(scene.pruneExpired(1650));
    CHECK(scene.items().size() == 2);

    // At 3000 the transient box expires, leaving only the persistent callout.
    CHECK(scene.pruneExpired(3000));
    REQUIRE(scene.items().size() == 1);
    CHECK(scene.items().first().id == u"perm"_s);

    // Even far in the future, persistent item stays until removed.
    CHECK(scene.pruneExpired(999'999));
    CHECK(scene.items().size() == 1);

    scene.remove(u"perm"_s);
    CHECK_FALSE(scene.pruneExpired(1'000'000));
    CHECK_FALSE(scene.hasActiveVisuals());

    // Watch border alone keeps scene active.
    scene.setWatchBorder(true);
    CHECK(scene.pruneExpired(1'000'500));
    CHECK(scene.hasActiveVisuals());
}

TEST_CASE("OverlayScene::fadeOpacity smoothly fades in over 150ms and out over 350ms before TTL") {
    OverlayItem box;
    box.kind = OverlayKind::Box;
    box.createdMs = 1000;
    box.ttlMs = 6000;

    CHECK(OverlayScene::fadeOpacity(box, 900) == Approx(0.0));
    CHECK(OverlayScene::fadeOpacity(box, 1000) == Approx(0.0));
    CHECK(OverlayScene::fadeOpacity(box, 1075) == Approx(0.5));
    CHECK(OverlayScene::fadeOpacity(box, 1150) == Approx(1.0));
    CHECK(OverlayScene::fadeOpacity(box, 4000) == Approx(1.0));
    CHECK(OverlayScene::fadeOpacity(box, 6650) == Approx(1.0));
    CHECK(OverlayScene::fadeOpacity(box, 6825) == Approx(0.5));
    CHECK(OverlayScene::fadeOpacity(box, 7000) == Approx(0.0));
    CHECK(OverlayScene::fadeOpacity(box, 8000) == Approx(0.0));

    // Persistent item fades in and stays at 1.0 indefinitely.
    box.ttlMs = 0;
    CHECK(OverlayScene::fadeOpacity(box, 1075) == Approx(0.5));
    CHECK(OverlayScene::fadeOpacity(box, 100'000) == Approx(1.0));

    // ClickRipple starts immediately visible and fades out over 650ms.
    OverlayItem ripple;
    ripple.kind = OverlayKind::ClickRipple;
    ripple.createdMs = 500;
    ripple.ttlMs = 650;
    CHECK(OverlayScene::fadeOpacity(ripple, 500) == Approx(1.0));
    CHECK(OverlayScene::fadeOpacity(ripple, 825) == Approx(0.5));
    CHECK(OverlayScene::fadeOpacity(ripple, 1150) == Approx(0.0));

    // DragTrail starts immediately visible and fades out over the tail of 800ms.
    OverlayItem drag;
    drag.kind = OverlayKind::DragTrail;
    drag.createdMs = 500;
    drag.ttlMs = 800;
    CHECK(OverlayScene::fadeOpacity(drag, 500) == Approx(1.0));
    CHECK(OverlayScene::fadeOpacity(drag, 950) == Approx(1.0));
    CHECK(OverlayScene::fadeOpacity(drag, 1125) == Approx(0.5));
    CHECK(OverlayScene::fadeOpacity(drag, 1300) == Approx(0.0));
}

TEST_CASE("OverlayScene maps normalized and reference-scaled pixel coordinates cleanly") {
    const QSizeF canvas(1280, 720);

    // Normalized 0..1 coordinates ignore refSize and map directly onto canvasSize.
    const QPointF nPt = OverlayScene::mapPoint(QPointF(0.25, 0.5), true, QSizeF(1920, 1080), canvas);
    CHECK(nPt.x() == Approx(320.0));
    CHECK(nPt.y() == Approx(360.0));

    const QRectF nRect = OverlayScene::mapRect(QRectF(0.1, 0.2, 0.5, 0.25), true, QSizeF(), canvas);
    CHECK(nRect.left() == Approx(128.0));
    CHECK(nRect.top() == Approx(144.0));
    CHECK(nRect.width() == Approx(640.0));
    CHECK(nRect.height() == Approx(180.0));

    // Pixel coordinates scale from referenceSize (1920x1080) to canvasSize (960x540 -> 0.5x).
    const QSizeF halfCanvas(960, 540);
    const QPointF pPt = OverlayScene::mapPoint(QPointF(400, 200), false, QSizeF(1920, 1080), halfCanvas);
    CHECK(pPt.x() == Approx(200.0));
    CHECK(pPt.y() == Approx(100.0));

    const QRectF pRect = OverlayScene::mapRect(QRectF(100, 80, 200, 120), false, QSizeF(1920, 1080), halfCanvas);
    CHECK(pRect.left() == Approx(50.0));
    CHECK(pRect.top() == Approx(40.0));
    CHECK(pRect.width() == Approx(100.0));
    CHECK(pRect.height() == Approx(60.0));

    // Empty referenceSize passes pixel coords through 1:1.
    const QPointF rawPt = OverlayScene::mapPoint(QPointF(333, 222), false, QSizeF(), canvas);
    CHECK(rawPt.x() == Approx(333.0));
    CHECK(rawPt.y() == Approx(222.0));

    // Degenerate canvas or non-finite values never produce NaN/Inf.
    const QPointF zeroCanvas = OverlayScene::mapPoint(QPointF(0.5, 0.5), true, QSizeF(), QSizeF(0, 0));
    CHECK(zeroCanvas == QPointF(0.0, 0.0));

    const QPointF nanSafe = OverlayScene::mapPoint(QPointF(std::numeric_limits<double>::quiet_NaN(), 0.5), true,
                                                   QSizeF(), canvas);
    CHECK(std::isfinite(nanSafe.x()));
    CHECK(nanSafe.x() == Approx(0.0));
    CHECK(nanSafe.y() == Approx(360.0));
}

TEST_CASE("OverlayPainter renders every OverlayKind and WatchBorder onto a transparent QImage") {
    const QSize canvas(640, 360);
    const qint64 created = 1000;
    const qint64 settled = 1250; // past 150ms fade-in, well before expiry

    SECTION("empty scene leaves canvas completely transparent") {
        OverlayScene empty;
        const QImage img = paintScene(empty, canvas, settled);
        CHECK(nonTransparentPixels(img) == 0);
    }

    SECTION("Box draws glowing highlight, corner brackets, and badge") {
        OverlayScene scene;
        OverlayItem item;
        item.kind = OverlayKind::Box;
        item.rect = QRectF(0.2, 0.25, 0.3, 0.25);
        item.normalized = true;
        item.label = u"Click Submit"_s;
        item.createdMs = created;
        scene.upsert(item);

        const QImage img = paintScene(scene, canvas, settled);
        CHECK(nonTransparentPixels(img) > 500);
        // Pixels appear in the box area itself.
        CHECK(nonTransparentPixels(img, QRect(120, 85, 200, 100)) > 200);
    }

    SECTION("Circle draws pulsing ring with and without bounding rect") {
        OverlayScene scene;
        OverlayItem ringed;
        ringed.kind = OverlayKind::Circle;
        ringed.rect = QRectF(100, 100, 80, 80);
        ringed.referenceSize = QSizeF(canvas);
        ringed.label = u"Settings"_s;
        ringed.createdMs = created;
        scene.upsert(ringed);

        OverlayItem pointCircle;
        pointCircle.kind = OverlayKind::Circle;
        pointCircle.to = QPointF(420, 200);
        pointCircle.referenceSize = QSizeF(canvas);
        pointCircle.createdMs = created;
        scene.upsert(pointCircle);

        const QImage img = paintScene(scene, canvas, settled);
        CHECK(nonTransparentPixels(img, QRect(80, 80, 120, 120)) > 100);
        CHECK(nonTransparentPixels(img, QRect(380, 160, 80, 80)) > 100);
    }

    SECTION("Arrow draws shaft, chevron head, and tail label") {
        OverlayScene scene;
        OverlayItem item;
        item.kind = OverlayKind::Arrow;
        item.from = QPointF(120, 80);
        item.to = QPointF(380, 220);
        item.referenceSize = QSizeF(canvas);
        item.label = u"Look here"_s;
        item.createdMs = created;
        scene.upsert(item);

        const QImage img = paintScene(scene, canvas, settled);
        CHECK(nonTransparentPixels(img) > 400);
        // Arrowhead pixels near `to`.
        CHECK(nonTransparentPixels(img, QRect(350, 195, 50, 50)) > 40);
    }

    SECTION("Callout draws dark pill tooltip, anchor dot, and wraps text near edges") {
        OverlayScene scene;
        OverlayItem item;
        item.kind = OverlayKind::Callout;
        item.to = QPointF(620, 20); // intentionally near top-right edge to exercise clamping
        item.referenceSize = QSizeF(canvas);
        item.label = u"Open the menu here to export your report as PDF"_s;
        item.createdMs = created;
        scene.upsert(item);

        const QImage img = paintScene(scene, canvas, settled);
        CHECK(nonTransparentPixels(img) > 800);
    }

    SECTION("Path draws smooth multi-point polyline and tolerates empty/single-point paths") {
        OverlayScene scene;
        OverlayItem curve;
        curve.kind = OverlayKind::Path;
        curve.points = {QPointF(60, 260), QPointF(160, 180), QPointF(280, 220), QPointF(420, 110)};
        curve.referenceSize = QSizeF(canvas);
        curve.label = u"Drag along here"_s;
        curve.createdMs = created;
        scene.upsert(curve);

        OverlayItem single;
        single.kind = OverlayKind::Path;
        single.points = {QPointF(540, 280)};
        single.referenceSize = QSizeF(canvas);
        single.createdMs = created;
        scene.upsert(single);

        OverlayItem empty;
        empty.kind = OverlayKind::Path;
        empty.createdMs = created;
        scene.upsert(empty);

        const QImage img = paintScene(scene, canvas, settled);
        CHECK(nonTransparentPixels(img) > 500);
        CHECK(nonTransparentPixels(img, QRect(525, 265, 30, 30)) > 20);
    }

    SECTION("ClickRipple draws expanding concentric rings") {
        OverlayScene scene;
        scene.addClickRipple(QPointF(320, 180), QSizeF(canvas), created);

        const QImage early = paintScene(scene, canvas, created + 50);
        const QImage mid = paintScene(scene, canvas, created + 250);
        const QImage expired = paintScene(scene, canvas, created + OverlayScene::kClickRippleTtlMs + 10);

        CHECK(nonTransparentPixels(early, QRect(260, 120, 120, 120)) > 80);
        CHECK(nonTransparentPixels(mid, QRect(260, 120, 120, 120)) > 80);
        CHECK(nonTransparentPixels(expired) == 0);
    }

    SECTION("DragTrail draws dashed gradient motion trail and end ring") {
        OverlayScene scene;
        scene.addDragTrail(QPointF(100, 180), QPointF(480, 180), QSizeF(canvas), created);

        const QImage img = paintScene(scene, canvas, created + 200);
        const QImage expired = paintScene(scene, canvas, created + OverlayScene::kDragTrailTtlMs + 10);

        CHECK(nonTransparentPixels(img) > 400);
        CHECK(nonTransparentPixels(img, QRect(455, 155, 50, 50)) > 40);
        CHECK(nonTransparentPixels(expired) == 0);
    }

    SECTION("WatchBorder draws perimeter glow on all four edges and top-right badge pill") {
        OverlayScene scene;
        scene.setWatchBorder(true, u"NEXA LIVE · WATCHING"_s);

        const QImage img = paintScene(scene, canvas, settled);
        CHECK(nonTransparentPixels(img) > 1500);
        // Perimeter strokes present along top, bottom, left, and right edges.
        CHECK(nonTransparentPixels(img, QRect(200, 0, 80, 6)) > 40);
        CHECK(nonTransparentPixels(img, QRect(200, canvas.height() - 6, 80, 6)) > 40);
        CHECK(nonTransparentPixels(img, QRect(0, 120, 6, 80)) > 40);
        CHECK(nonTransparentPixels(img, QRect(canvas.width() - 6, 120, 6, 80)) > 40);
        // Badge pill visible near top-right corner.
        CHECK(nonTransparentPixels(img, QRect(canvas.width() - 180, 10, 170, 40)) > 300);
    }

    SECTION("AiCursor glides smoothly, paints visibly, and serializes cleanly to JSON") {
        OverlayScene scene;
        scene.setWatchBorder(true, u"LIVE"_s);
        scene.setAiCursor(QPointF(100, 100), QSizeF(canvas), created, u"Click"_s);
        scene.setAiCursor(QPointF(300, 220), QSizeF(canvas), created + 200, u"Click"_s);

        const QPointF mid = OverlayScene::cursorPosition(scene.items().constFirst(), QSizeF(canvas), created + 290);
        CHECK(mid.x() > 100.0);
        CHECK(mid.x() < 300.0);
        CHECK(mid.y() > 100.0);
        CHECK(mid.y() < 220.0);

        const QImage img = paintScene(scene, canvas, created + 400);
        CHECK(nonTransparentPixels(img, QRect(280, 200, 140, 70)) > 150);

        const QString json = scene.toJsonString(QSizeF(canvas), NexaTheme::tokens(ThemeScheme::Dark), created + 400);
        CHECK(json.contains(u"\"watchBorder\":true"_s));
        CHECK(json.contains(u"\"kind\":\"cursor\""_s));
        CHECK(json.contains(u"\"label\":\"Click\""_s));

        scene.hideAiCursor();
        CHECK(scene.items().isEmpty());
    }

    SECTION("Multiple simultaneous AI cursors coexist with distinct ids, colors, and labels") {
        OverlayScene scene;
        scene.setWatchBorder(true, u"LIVE"_s);
        scene.setAiCursor(QPointF(100, 120), QSizeF(canvas), created, u"#1 Submit"_s,
                          QColor(0x38, 0xbd, 0xf8), u"nexa-ai-cursor-1"_s);
        scene.setAiCursor(QPointF(300, 180), QSizeF(canvas), created, u"#2 Next"_s,
                          QColor(0x34, 0xd3, 0x99), u"nexa-ai-cursor-2"_s);
        scene.setAiCursor(QPointF(480, 240), QSizeF(canvas), created, u"#3 Save"_s,
                          QColor(0xfb, 0xbf, 0x24), u"nexa-ai-cursor-3"_s);
        REQUIRE(scene.items().size() == 3);

        const QImage img = paintScene(scene, canvas, created + 250);
        CHECK(nonTransparentPixels(img, QRect(80, 100, 120, 60)) > 80);
        CHECK(nonTransparentPixels(img, QRect(280, 160, 120, 60)) > 80);
        CHECK(nonTransparentPixels(img, QRect(460, 220, 120, 60)) > 80);

        const QString json = scene.toJsonString(QSizeF(canvas), NexaTheme::tokens(ThemeScheme::Dark), created + 250);
        CHECK(json.contains(u"\"label\":\"#1 Submit\""_s));
        CHECK(json.contains(u"\"label\":\"#2 Next\""_s));
        CHECK(json.contains(u"\"label\":\"#3 Save\""_s));

        scene.hideAiCursor(u"nexa-ai-cursor-2"_s);
        REQUIRE(scene.items().size() == 2);

        scene.hideAllAiCursors();
        CHECK(scene.items().isEmpty());
        CHECK(scene.watchBorderActive());
    }

    SECTION("Zero-size canvas does not crash") {
        OverlayScene scene;
        scene.setWatchBorder(true);
        QImage tiny(1, 1, QImage::Format_ARGB32_Premultiplied);
        tiny.fill(Qt::transparent);
        QPainter painter(&tiny);
        OverlayPainter::paint(painter, QSizeF(0, 0), scene, NexaTheme::tokens(ThemeScheme::Dark), settled);
        CHECK(nonTransparentPixels(tiny) == 0);
    }
}
