// system/camera/CameraTools: opt-in single-frame camera tools against a deterministic fake ICameraSource.

#include "system/camera/CameraTools.h"

#include "core/audit/AuditLog.h"
#include "core/policy/PolicyEngine.h"
#include "core/tools/ToolExecutor.h"
#include "core/tools/ToolRegistry.h"
#include "system/camera/CameraCapture.h"

#include "QtStringMakers.h"

#include <QImage>
#include <QTemporaryDir>
#include <QTest>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

namespace {

class FakeCameraSource : public ICameraSource {
public:
    QList<CameraInfo> devices{
        {.id = u"cam0"_s, .description = u"Integrated Webcam"_s, .position = u"front"_s, .isDefault = true},
        {.id = u"cam1"_s, .description = u"USB Desk Cam"_s, .position = {}, .isDefault = false},
    };
    QString lastQuery;
    bool cancelled{false};

    QList<CameraInfo> cameras() const override { return devices; }

    void capture(const QString &deviceQuery, Done done) override {
        lastQuery = deviceQuery;
        if (devices.isEmpty()) {
            done(Error{ErrorCode::NotFound, u"No camera is connected to this computer."_s});
            return;
        }
        QImage img(64, 48, QImage::Format_RGB32);
        img.fill(Qt::darkCyan);
        done(Frame{ScreenCapture::encode(img), deviceQuery.isEmpty() ? devices.first().description : deviceQuery});
    }

    void cancel() override { cancelled = true; }
};

} // namespace

TEST_CASE("CameraTools lists cameras, captures a JPEG frame and respects withholding when Share camera is off") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    ToolRegistry registry;
    PolicyEngine policy;
    AuditLog audit(dir.filePath(u"audit.jsonl"_s));
    ToolExecutor executor(&registry, &policy, &audit);
    FakeCameraSource fake;
    registerCameraTools(registry, &fake);

    // Listing cameras works without taking a picture.
    std::optional<Result<ToolResult>> listed;
    executor.execute(u"camera_list"_s, {}, ToolContext{u"gui"_s, 0}, [&](Result<ToolResult> r) { listed = std::move(r); });
    REQUIRE(QTest::qWaitFor([&] { return listed.has_value(); }, 2000));
    REQUIRE(listed->isOk());
    CHECK(listed->value().text.contains(u"Integrated Webcam"_s));
    CHECK(listed->value().text.contains(u"[default]"_s));

    // When Share camera is off, AppController withholds camera_snapshot from offered specs.
    registry.withhold(u"camera_snapshot"_s, u"the user is not sharing the camera."_s);
    CHECK_FALSE(registry.offeredNames().contains(u"camera_snapshot"_s));
    CHECK(registry.withheldReason(u"camera_snapshot"_s).contains(u"not sharing the camera"_s));

    // Once offered (Share camera switched on), camera_snapshot returns an encoded JPEG ImageAttachment.
    registry.offer(u"camera_snapshot"_s);
    CHECK(registry.offeredNames().contains(u"camera_snapshot"_s));
    std::optional<Result<ToolResult>> snapped;
    executor.execute(u"camera_snapshot"_s, {{u"camera"_s, u"USB Desk Cam"_s}}, ToolContext{u"gui"_s, 0},
                     [&](Result<ToolResult> r) { snapped = std::move(r); });
    REQUIRE(QTest::qWaitFor([&] { return snapped.has_value(); }, 2000));
    REQUIRE(snapped->isOk());
    CHECK(fake.lastQuery == u"USB Desk Cam"_s);
    CHECK(snapped->value().text.contains(u"64x48 JPEG"_s));
    REQUIRE(snapped->value().image.has_value());
    CHECK(snapped->value().image->mimeType == u"image/jpeg"_s);
    CHECK_FALSE(snapped->value().image->data.isEmpty());
}
