// system/screen/FrameDiff & ScreenStream: fast image diffing, dirty rect accuracy, JPEG downscale
// encoding, and live stream lifecycle.

#include "system/screen/FrameDiff.h"
#include "system/screen/ScreenStream.h"

#include "QtStringMakers.h"

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QPainter>
#include <QSignalSpy>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

QImage solidImage(int w, int h, QColor color, QImage::Format format = QImage::Format_RGB888) {
    QImage img(w, h, format);
    img.fill(color);
    return img;
}

} // namespace

TEST_CASE("computeFrameDiff handles null, mismatched, identical, and full-change images") {
    SECTION("null current frame produces zero score and null rect") {
        const FrameDiff diff = computeFrameDiff(solidImage(64, 64, Qt::black), QImage{});
        CHECK(diff.changeScore == 0.0);
        CHECK(diff.dirtyRect.isNull());
    }

    SECTION("null previous frame reports full change covering the whole frame") {
        const QImage curr = solidImage(120, 80, QColor(30, 60, 90));
        const FrameDiff diff = computeFrameDiff(QImage{}, curr);
        CHECK(diff.changeScore == 1.0);
        CHECK(diff.dirtyRect == curr.rect());
    }

    SECTION("size mismatch reports full change covering the new frame") {
        const QImage prev = solidImage(100, 100, Qt::black);
        const QImage curr = solidImage(200, 120, Qt::black);
        const FrameDiff diff = computeFrameDiff(prev, curr);
        CHECK(diff.changeScore == 1.0);
        CHECK(diff.dirtyRect == curr.rect());
    }

    SECTION("identical frames report zero change and empty dirty rect") {
        const QImage a = solidImage(320, 180, QColor(42, 84, 126));
        const QImage b = a.copy();
        const FrameDiff diff = computeFrameDiff(a, b);
        CHECK(diff.changeScore == 0.0);
        CHECK(diff.dirtyRect.isEmpty());
    }

    SECTION("sub-threshold channel jitter is ignored") {
        const QImage a = solidImage(320, 180, QColor(100, 100, 100));
        const QImage b = solidImage(320, 180, QColor(106, 95, 104));
        const FrameDiff diff = computeFrameDiff(a, b, 14);
        CHECK(diff.changeScore == 0.0);
        CHECK(diff.dirtyRect.isEmpty());
    }

    SECTION("completely different images report score 1.0 and full dirty rect") {
        const QImage a = solidImage(320, 180, QColor(10, 10, 10));
        const QImage b = solidImage(320, 180, QColor(240, 240, 240));
        const FrameDiff diff = computeFrameDiff(a, b);
        CHECK(diff.changeScore == Catch::Approx(1.0));
        CHECK(diff.dirtyRect == b.rect());
    }
}

TEST_CASE("computeFrameDiff localizes a changed region and works across pixel formats") {
    SECTION("localized 160x90 patch on 1280x720 RGB888 frame") {
        const QImage prev = solidImage(1280, 720, QColor(20, 24, 30), QImage::Format_RGB888);
        QImage curr = prev.copy();
        const QRect patch(400, 200, 160, 90);
        {
            QPainter p(&curr);
            p.fillRect(patch, QColor(230, 80, 40));
        }

        QElapsedTimer timer;
        timer.start();
        const FrameDiff diff = computeFrameDiff(prev, curr);
        const qint64 elapsedMs = timer.elapsed();

        const double expectedAreaRatio = double(patch.width() * patch.height()) / double(1280 * 720);
        CHECK(diff.changeScore == Catch::Approx(expectedAreaRatio).margin(0.01));
        CHECK(diff.dirtyRect.contains(patch.adjusted(8, 8, -8, -8)));
        CHECK(diff.dirtyRect.left() >= patch.left() - 16);
        CHECK(diff.dirtyRect.top() >= patch.top() - 16);
        CHECK(diff.dirtyRect.right() <= patch.right() + 16);
        CHECK(diff.dirtyRect.bottom() <= patch.bottom() + 16);
        CHECK(elapsedMs < 50);
    }

    SECTION("32-bit ARGB32 fast path detects quadrant change") {
        const QImage prev = solidImage(640, 360, QColor(0, 0, 0), QImage::Format_ARGB32);
        QImage curr = prev.copy();
        {
            QPainter p(&curr);
            p.fillRect(QRect(0, 0, 320, 180), QColor(255, 255, 255));
        }
        const FrameDiff diff = computeFrameDiff(prev, curr);
        CHECK(diff.changeScore == Catch::Approx(0.25).margin(0.02));
        CHECK(diff.dirtyRect.left() == 0);
        CHECK(diff.dirtyRect.top() == 0);
        CHECK(diff.dirtyRect.right() <= 328);
        CHECK(diff.dirtyRect.bottom() <= 188);
    }

    SECTION("mixed pixel formats compare accurately via generic fallback") {
        const QImage prev = solidImage(100, 100, QColor(20, 20, 20), QImage::Format_RGB888);
        QImage curr = solidImage(100, 100, QColor(20, 20, 20), QImage::Format_RGB32);
        {
            QPainter p(&curr);
            p.fillRect(QRect(10, 10, 20, 20), QColor(200, 200, 200));
        }
        const FrameDiff diff = computeFrameDiff(prev, curr);
        CHECK(diff.changeScore == Catch::Approx(0.04).margin(0.005));
        CHECK(diff.dirtyRect == QRect(10, 10, 20, 20));
    }
}

TEST_CASE("ScreenStream::encodeFrame downscales, encodes JPEG, and computes diff against previous frame") {
    const QImage raw1 = solidImage(2560, 1440, QColor(15, 25, 45), QImage::Format_RGB32);
    const ScreenFrame first = ScreenStream::encodeFrame(raw1, QImage{}, 1, 1000, 1280, 75);

    CHECK(first.sequence == 1);
    CHECK(first.timestampMs == 1000);
    CHECK(first.realSize == QSize(2560, 1440));
    CHECK(first.imageSize == QSize(1280, 720));
    CHECK(first.scale == Catch::Approx(2.0));
    CHECK(first.changeScore == Catch::Approx(1.0));
    CHECK(first.dirtyRect == QRect(0, 0, 1280, 720));
    REQUIRE(first.jpeg.size() > 100);
    CHECK(static_cast<unsigned char>(first.jpeg.at(0)) == 0xFF);
    CHECK(static_cast<unsigned char>(first.jpeg.at(1)) == 0xD8);

    // Identical second raw image produces zero change score against first.image.
    const ScreenFrame second = ScreenStream::encodeFrame(raw1, first.image, 2, 1500, 1280, 75);
    CHECK(second.sequence == 2);
    CHECK(second.changeScore == 0.0);
    CHECK(second.dirtyRect.isEmpty());

    // Third raw image with a changed region produces localized non-zero diff.
    QImage raw3 = raw1.copy();
    {
        QPainter p(&raw3);
        p.fillRect(QRect(200, 200, 400, 200), QColor(250, 200, 30));
    }
    const ScreenFrame third = ScreenStream::encodeFrame(raw3, second.image, 3, 2000, 1280, 75);
    CHECK(third.sequence == 3);
    CHECK(third.changeScore > 0.01);
    CHECK(third.changeScore < 0.15);
    CHECK_FALSE(third.dirtyRect.isEmpty());
    // Patch in 1280x720 coordinates is (100, 100, 200, 100).
    CHECK(third.dirtyRect.intersects(QRect(100, 100, 200, 100)));
}

TEST_CASE("ScreenStream lifecycle starts and stops cleanly under offscreen QApplication") {
    ScreenStream stream;
    CHECK_FALSE(stream.isRunning());
    CHECK_FALSE(stream.latestFrame().has_value());
    CHECK(stream.backendName() == u"Idle"_s);

    QSignalSpy runningSpy(&stream, &IScreenStream::runningChanged);
    const bool started = stream.start(3);
    if (started) {
        CHECK(stream.isRunning());
        CHECK(runningSpy.count() == 1);
        CHECK(runningSpy.first().first().toBool());
        CHECK_FALSE(stream.backendName().isEmpty());

        stream.stop();
        CHECK_FALSE(stream.isRunning());
        CHECK(runningSpy.count() == 2);
        CHECK_FALSE(runningSpy.last().first().toBool());
    }
}
