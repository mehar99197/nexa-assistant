// system/a11y/OverlayTools: `overlay_annotate` and `overlay_clear` tools against a fake IOverlaySink,
// checking shape parsing, coordinate conversion, LastGuidedTarget tracking, validation, and gating.

#include "system/a11y/OverlayTools.h"

#include "core/tools/ToolRegistry.h"

#include "QtStringMakers.h"

#include <QJsonArray>
#include <QJsonObject>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <optional>

using namespace nexa;
using namespace Qt::StringLiterals;
using Catch::Approx;

namespace {

class FakeOverlaySink : public IOverlaySink {
public:
    void addAnnotation(const OverlayAnnotationRequest &req) override { annotations.append(req); }
    void clearAnnotations() override { ++clearCalls; }
    void showClickRipple(QPoint screenPos, QSize refSize) override {
        ripples.append({screenPos, refSize});
    }
    void showDragTrail(QPoint from, QPoint to, QSize refSize) override {
        drags.append({from, to, refSize});
    }
    QSize overlayScreenSize() const override { return screenSize; }

    QSize screenSize{1920, 1080};
    QList<OverlayAnnotationRequest> annotations;
    int clearCalls{0};
    QList<std::pair<QPoint, QSize>> ripples;
    struct DragRecord {
        QPoint from;
        QPoint to;
        QSize refSize;
    };
    QList<DragRecord> drags;
};

struct Rig {
    Rig() {
        registerOverlayTools(
            registry, &sink,
            [this] { return allowed; },
            [this](const LastGuidedTarget &target) { lastTarget = target; });
    }

    Result<ToolResult> run(const QString &name, const QJsonObject &arguments = {}) {
        ITool *tool = registry.find(name);
        REQUIRE(tool != nullptr);
        Result<ToolResult> out = Error{ErrorCode::Unknown, u"callback not invoked"_s};
        bool invoked = false;
        tool->invoke(arguments, [&out, &invoked](Result<ToolResult> res) {
            out = std::move(res);
            invoked = true;
        });
        REQUIRE(invoked);
        return out;
    }

    FakeOverlaySink sink;
    bool allowed{true};
    std::optional<LastGuidedTarget> lastTarget;
    ToolRegistry registry;
};

} // namespace

TEST_CASE("Overlay tools are registered as non-mutating and non-privileged for both Act and Guide modes") {
    Rig rig;
    for (const QString &name : {u"overlay_annotate"_s, u"overlay_clear"_s}) {
        ITool *tool = rig.registry.find(name);
        REQUIRE(tool != nullptr);
        CHECK_FALSE(tool->spec().mutating);
        CHECK_FALSE(tool->spec().privileged);
        CHECK_FALSE(tool->spec().description.isEmpty());
    }
}

TEST_CASE("overlay_annotate parses box, circle, arrow, callout, and path and reports accurate LastGuidedTarget") {
    Rig rig;

    SECTION("box in pixel coordinates with optional metadata") {
        const Result<ToolResult> res = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"box"_s},
            {u"x"_s, 100},
            {u"y"_s, 200},
            {u"w"_s, 160},
            {u"h"_s, 40},
            {u"label"_s, u"Export button"_s},
            {u"color"_s, u"#5BE3D6"_s},
            {u"ttl_ms"_s, 12000},
            {u"id"_s, u"step-1"_s},
        });
        REQUIRE(res);
        REQUIRE(rig.sink.annotations.size() == 1);
        const OverlayAnnotationRequest &req = rig.sink.annotations.first();
        CHECK(req.kind == u"box"_s);
        CHECK(req.id == u"step-1"_s);
        CHECK(req.x == Approx(100.0));
        CHECK(req.y == Approx(200.0));
        CHECK(req.w == Approx(160.0));
        CHECK(req.h == Approx(40.0));
        CHECK(req.label == u"Export button"_s);
        CHECK(req.colorHex == u"#5BE3D6"_s);
        CHECK(req.ttlMs == 12000);
        CHECK(req.referenceSize == QSize(1920, 1080));
        CHECK_FALSE(req.normalized);

        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(180, 220));
        CHECK(rig.lastTarget->referenceSize == QSize(1920, 1080));
        CHECK(rig.lastTarget->label == u"Export button"_s);
        CHECK(rig.lastTarget->kind == u"box"_s);
    }

    SECTION("box in normalized coordinates converts LastGuidedTarget center to screen pixels") {
        const Result<ToolResult> res = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"box"_s},
            {u"x"_s, 0.25},
            {u"y"_s, 0.5},
            {u"w"_s, 0.5},
            {u"h"_s, 0.2},
            {u"normalized"_s, true},
            {u"label"_s, u"Center panel"_s},
        });
        REQUIRE(res);
        REQUIRE(rig.sink.annotations.size() == 1);
        CHECK(rig.sink.annotations.first().normalized);

        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(960, 648));
        CHECK(rig.lastTarget->kind == u"box"_s);
    }

    SECTION("circle supports radius, w/h bounding box, and center-only coordinates") {
        const Result<ToolResult> withRadius = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"circle"_s},
            {u"x"_s, 500},
            {u"y"_s, 300},
            {u"radius"_s, 30},
            {u"label"_s, u"Gear icon"_s},
        });
        REQUIRE(withRadius);
        REQUIRE(rig.sink.annotations.size() == 1);
        CHECK(rig.sink.annotations.first().x == Approx(470.0));
        CHECK(rig.sink.annotations.first().y == Approx(270.0));
        CHECK(rig.sink.annotations.first().w == Approx(60.0));
        CHECK(rig.sink.annotations.first().h == Approx(60.0));
        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(500, 300));

        const Result<ToolResult> centerOnly = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"circle"_s},
            {u"x"_s, u"640"_s}, // forgiving string-encoded number
            {u"y"_s, u"360"_s},
        });
        REQUIRE(centerOnly);
        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(640, 360));
    }

    SECTION("arrow points LastGuidedTarget to the arrowhead destination (to_x, to_y)") {
        const Result<ToolResult> res = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"arrow"_s},
            {u"x"_s, 200},
            {u"y"_s, 100},
            {u"to_x"_s, 840},
            {u"to_y"_s, 520},
            {u"label"_s, u"Click here"_s},
        });
        REQUIRE(res);
        REQUIRE(rig.sink.annotations.size() == 1);
        CHECK(rig.sink.annotations.first().x == Approx(200.0));
        CHECK(rig.sink.annotations.first().y == Approx(100.0));
        CHECK(rig.sink.annotations.first().toX == Approx(840.0));
        CHECK(rig.sink.annotations.first().toY == Approx(520.0));

        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(840, 520));
        CHECK(rig.lastTarget->kind == u"arrow"_s);
    }

    SECTION("callout requires label and anchors at (x, y)") {
        const Result<ToolResult> res = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"callout"_s},
            {u"x"_s, 420},
            {u"y"_s, 180},
            {u"label"_s, u"Paste your API key in this box"_s},
            {u"ttl_ms"_s, 0}, // persistent
        });
        REQUIRE(res);
        REQUIRE(rig.sink.annotations.size() == 1);
        CHECK(rig.sink.annotations.first().ttlMs == 0);
        CHECK(rig.sink.annotations.first().label == u"Paste your API key in this box"_s);
        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(420, 180));
        CHECK(rig.lastTarget->kind == u"callout"_s);
    }

    SECTION("path accepts both {x,y} objects and [x,y] pairs and computes bounding center") {
        QJsonArray objPts;
        objPts.append(QJsonObject{{u"x"_s, 100}, {u"y"_s, 200}});
        objPts.append(QJsonObject{{u"x"_s, 300}, {u"y"_s, 400}});
        objPts.append(QJsonObject{{u"x"_s, 500}, {u"y"_s, 200}});

        const Result<ToolResult> res = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"path"_s},
            {u"points"_s, objPts},
            {u"label"_s, u"Highlight region"_s},
        });
        REQUIRE(res);
        REQUIRE(rig.sink.annotations.size() == 1);
        CHECK(rig.sink.annotations.first().points.size() == 3);
        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(300, 300));
        CHECK(rig.lastTarget->kind == u"path"_s);

        QJsonArray pairPts;
        pairPts.append(QJsonArray{0.1, 0.2});
        pairPts.append(QJsonArray{0.5, 0.6});
        const Result<ToolResult> pairRes = rig.run(u"overlay_annotate"_s, {
            {u"kind"_s, u"path"_s},
            {u"points"_s, pairPts},
            {u"normalized"_s, true},
        });
        REQUIRE(pairRes);
        REQUIRE(rig.lastTarget.has_value());
        CHECK(rig.lastTarget->center == QPoint(576, 432));
    }
}

TEST_CASE("overlay_annotate rejects invalid arguments without invoking sink or guided target callback") {
    Rig rig;

    const QList<QJsonObject> badCases = {
        {},                                                                               // missing kind
        {{u"kind"_s, u"triangle"_s}},                                                     // unsupported kind
        {{u"kind"_s, u"box"_s}, {u"x"_s, 10}, {u"y"_s, 10}},                              // missing w/h
        {{u"kind"_s, u"box"_s}, {u"x"_s, 10}, {u"y"_s, 10}, {u"w"_s, 0}, {u"h"_s, 40}},   // non-positive w
        {{u"kind"_s, u"box"_s}, {u"x"_s, 1.5}, {u"y"_s, 0.2}, {u"w"_s, 0.1}, {u"h"_s, 0.1}, {u"normalized"_s, true}},
        {{u"kind"_s, u"circle"_s}, {u"x"_s, 50}},                                         // missing y
        {{u"kind"_s, u"circle"_s}, {u"x"_s, 50}, {u"y"_s, 50}, {u"radius"_s, -5}},        // negative radius
        {{u"kind"_s, u"arrow"_s}, {u"x"_s, 10}, {u"y"_s, 20}},                            // missing to_x/to_y
        {{u"kind"_s, u"callout"_s}, {u"x"_s, 10}, {u"y"_s, 20}},                          // missing label
        {{u"kind"_s, u"path"_s}},                                                         // missing points
        {{u"kind"_s, u"path"_s}, {u"points"_s, QJsonArray{QJsonObject{{u"x"_s, 1}, {u"y"_s, 2}}}}}, // < 2 points
        {{u"kind"_s, u"path"_s}, {u"points"_s, QJsonArray{QJsonObject{{u"x"_s, 1}}, QJsonObject{{u"x"_s, 2}, {u"y"_s, 3}}}}},
    };

    for (const QJsonObject &args : badCases) {
        const Result<ToolResult> res = rig.run(u"overlay_annotate"_s, args);
        REQUIRE_FALSE(res);
        CHECK(res.error().code == ErrorCode::InvalidArgument);
    }
    CHECK(rig.sink.annotations.isEmpty());
    CHECK_FALSE(rig.lastTarget.has_value());
}

TEST_CASE("overlay_annotate and overlay_clear respect allowed() gating and handle clear calls") {
    Rig rig;

    const Result<ToolResult> cleared = rig.run(u"overlay_clear"_s);
    REQUIRE(cleared);
    CHECK(rig.sink.clearCalls == 1);

    rig.allowed = false;
    const Result<ToolResult> deniedAnnotate = rig.run(u"overlay_annotate"_s, {
        {u"kind"_s, u"box"_s},
        {u"x"_s, 10},
        {u"y"_s, 20},
        {u"w"_s, 30},
        {u"h"_s, 40},
    });
    REQUIRE_FALSE(deniedAnnotate);
    CHECK(deniedAnnotate.error().code == ErrorCode::PermissionDenied);
    CHECK(rig.sink.annotations.isEmpty());
    CHECK_FALSE(rig.lastTarget.has_value());

    const Result<ToolResult> deniedClear = rig.run(u"overlay_clear"_s);
    REQUIRE_FALSE(deniedClear);
    CHECK(deniedClear.error().code == ErrorCode::PermissionDenied);
    CHECK(rig.sink.clearCalls == 1);
}

TEST_CASE("Overlay tools fail cleanly with NotSupported when no sink is attached") {
    ToolRegistry registry;
    registerOverlayTools(registry, nullptr, [] { return true; });

    for (const QString &name : {u"overlay_annotate"_s, u"overlay_clear"_s}) {
        Result<ToolResult> out = Error{ErrorCode::Unknown, u"uncalled"_s};
        registry.find(name)->invoke({{u"kind"_s, u"box"_s}, {u"x"_s, 0}, {u"y"_s, 0}, {u"w"_s, 10}, {u"h"_s, 10}},
                                    [&out](Result<ToolResult> r) { out = std::move(r); });
        REQUIRE_FALSE(out);
        CHECK(out.error().code == ErrorCode::NotSupported);
    }
}
