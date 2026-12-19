// system/a11y/FastActionTools: batch validation, sequential execution, coordinate scaling,
// takeover-guard coordination, visual feedback hooks, mid-batch cancellation, and post-action
// frame + compact accessibility outline attachment.

#include "system/a11y/FastActionTools.h"

#include "core/tools/ToolRegistry.h"
#include "proto/KeyMap.h"
#include "system/input/IInputBackend.h"
#include "system/input/MouseTakeoverGuard.h"
#include "system/screen/IScreenStream.h"

#include "FakeScreenReader.h"
#include "QtStringMakers.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <QTimer>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;
using nexa::atspi::Node;
using nexa::atspi::State;
using ARole = nexa::atspi::Role;

namespace {

constexpr int kWaitMs = 5'000;
constexpr quint64 bit(State state) { return quint64(1) << int(state); }
const quint64 kShowing = bit(State::Showing) | bit(State::Visible) | bit(State::Sensitive);

QJsonObject batch(const QJsonArray &actions, const QJsonObject &extra = {}) {
    QJsonObject obj = extra;
    obj.insert(u"actions"_s, actions);
    return obj;
}

class RecordingInputBackend : public IInputBackend {
public:
    QString name() const override { return u"fake fast input"_s; }
    QString reach() const override { return u"all"_s; }

    void typeText(const QString &text, Done done) override {
        log.append(u"type:%1"_s.arg(text));
        finish(std::move(done));
    }
    void pressKeys(const QList<int> &keyCodes, Done done) override {
        QStringList codes;
        for (int c : keyCodes) codes.append(QString::number(c));
        log.append(u"key:%1"_s.arg(codes.join(u',')));
        finish(std::move(done));
    }
    void mouseMove(int dx, int dy, Done done) override {
        log.append(u"move_rel:%1,%2"_s.arg(dx).arg(dy));
        finish(std::move(done));
    }
    void mouseMoveAbs(int x, int y, int w, int h, Done done) override {
        log.append(u"move_abs:%1,%2/%3x%4"_s.arg(x).arg(y).arg(w).arg(h));
        finish(std::move(done));
    }
    void mouseClick(int button, int count, Done done) override {
        log.append(u"click:%1x%2"_s.arg(button).arg(count));
        finish(std::move(done));
    }
    void mouseScroll(int dx, int dy, Done done) override {
        log.append(u"scroll:%1,%2"_s.arg(dx).arg(dy));
        finish(std::move(done));
    }
    void mouseDrag(int fromX, int fromY, int toX, int toY, int w, int h, int button, Done done) override {
        log.append(u"drag:%1,%2->%3,%4/%5x%6 b=%7"_s.arg(fromX).arg(fromY).arg(toX).arg(toY).arg(w).arg(h).arg(button));
        finish(std::move(done));
    }

    QStringList log;
    int failOnCall{0};
    int callCount{0};
    bool holdDone{false};
    Done heldDone;

private:
    void finish(Done done) {
        ++callCount;
        if (failOnCall > 0 && callCount == failOnCall) {
            done(Error{ErrorCode::Io, u"simulated backend error"_s});
            return;
        }
        if (holdDone) {
            heldDone = std::move(done);
            return;
        }
        done(QString());
    }
};

class FakeScreenStream : public IScreenStream {
public:
    bool running{true};
    ScreenFrame frame;
    int freshRequests{0};

    FakeScreenStream() {
        frame.jpeg = QByteArray("\xFF\xD8\xFF\xE0" "FAKEJPEG", 12);
        frame.imageSize = QSize(1280, 720);
        frame.realSize = QSize(2560, 1440);
        frame.scale = 2.0;
        frame.timestampMs = 12345;
        frame.changeScore = 0.0;
        frame.sequence = 5;
    }

    bool start(int) override {
        running = true;
        return true;
    }
    void stop() override { running = false; }
    bool isRunning() const override { return running; }
    std::optional<ScreenFrame> latestFrame() const override { return frame; }
    void requestFreshFrame(std::function<void(Result<ScreenFrame>)> done) override {
        ++freshRequests;
        frame.sequence++;
        done(frame);
    }
    QString backendName() const override { return u"fake"_s; }
};

AtspiApp sampleWindow() {
    AtspiApp app{u":1.9"_s, u"org.gnome.TextEditor"_s, u"gtk"_s, {}};
    Node win;
    win.ref = {u":1.9"_s, u"/a/1"_s};
    win.parent = {u":1.9"_s, u"/org/a11y/atspi/accessible/root"_s};
    win.role = uint(ARole::Frame);
    win.name = u"Notes"_s;
    win.states = kShowing | bit(State::Active);

    Node btn;
    btn.ref = {u":1.9"_s, u"/a/2"_s};
    btn.parent = win.ref;
    btn.role = uint(ARole::PushButton);
    btn.name = u"Save"_s;
    btn.states = kShowing | bit(State::Focusable);
    btn.interfaces = {u"org.a11y.atspi.Action"_s};
    app.nodes = {win, btn};
    return app;
}

} // namespace

TEST_CASE("parseActionBatch validates every supported op and enforces strict bounds") {
    SECTION("accepts all 11 operations in one batch") {
        const QJsonArray actions{
            QJsonObject{{u"op"_s, u"move"_s}, {u"x"_s, u"100"_s}, {u"y"_s, 200}},
            QJsonObject{{u"op"_s, u"move"_s}, {u"dx"_s, -15}, {u"dy"_s, 25}},
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 50}, {u"y"_s, 60}},
            QJsonObject{{u"op"_s, u"click"_s}},
            QJsonObject{{u"op"_s, u"double_click"_s}, {u"x"_s, 10}, {u"y"_s, 20}},
            QJsonObject{{u"op"_s, u"right_click"_s}, {u"x"_s, 30}, {u"y"_s, 40}},
            QJsonObject{{u"op"_s, u"drag"_s}, {u"x"_s, 10}, {u"y"_s, 20}, {u"to_x"_s, 300}, {u"to_y"_s, 400}},
            QJsonObject{{u"op"_s, u"hover"_s}, {u"x"_s, 75}, {u"y"_s, 85}, {u"ms"_s, 120}},
            QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"Hello world\n"_s}},
            QJsonObject{{u"op"_s, u"key"_s}, {u"keys"_s, QJsonArray{u"ctrl"_s, u"s"_s}}},
            QJsonObject{{u"op"_s, u"scroll"_s}, {u"dy"_s, -5}, {u"x"_s, 400}, {u"y"_s, 300}},
            QJsonObject{{u"op"_s, u"wait"_s}, {u"ms"_s, 250}},
            QJsonObject{{u"op"_s, u"wait_stable"_s}},
        };
        const Result<QList<ActionStep>> parsed = parseActionBatch(batch(actions));
        REQUIRE(parsed);
        REQUIRE(parsed.value().size() == 13);
        CHECK(parsed.value().at(0).x == 100);
        CHECK(parsed.value().at(0).y == 200);
        CHECK(parsed.value().at(1).dx == -15);
        CHECK(parsed.value().at(3).x == -1);
        CHECK(parsed.value().at(5).button == 2);
        CHECK(parsed.value().at(6).toX == 300);
        CHECK(parsed.value().at(6).toY == 400);
        CHECK(parsed.value().at(7).ms == 120);
        CHECK(parsed.value().at(9).keys == u"ctrl+s"_s);
        CHECK(parsed.value().at(12).ms == 1500);
    }

    SECTION("rejects missing, empty, or oversized (>20) batches") {
        CHECK_FALSE(parseActionBatch(QJsonObject{}));
        CHECK_FALSE(parseActionBatch(batch(QJsonArray{})));
        QJsonArray tooMany;
        for (int i = 0; i < 21; ++i) {
            tooMany.append(QJsonObject{{u"op"_s, u"wait"_s}, {u"ms"_s, 10}});
        }
        const Result<QList<ActionStep>> res = parseActionBatch(batch(tooMany));
        REQUIRE_FALSE(res);
        CHECK(res.error().code == ErrorCode::InvalidArgument);
    }

    SECTION("rejects unknown ops and invalid step arguments") {
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"teleport"_s}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"move"_s}, {u"x"_s, -5}, {u"y"_s, 10}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"drag"_s}, {u"x"_s, 1}, {u"y"_s, 2}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"   "_s}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"key"_s}, {u"keys"_s, u"ctrl+notakey"_s}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"scroll"_s}, {u"dx"_s, 0}, {u"dy"_s, 0}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"scroll"_s}, {u"dy"_s, 500}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"wait"_s}, {u"ms"_s, 0}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"wait"_s}, {u"ms"_s, 20000}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"wait_stable"_s}, {u"ms"_s, 10}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 10}, {u"y"_s, 10}, {u"button"_s, u"extra"_s}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"paste"_s}, {u"text"_s, u"   "_s}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"multi_click"_s}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{{u"op"_s, u"multi_click"_s}, {u"targets"_s, QJsonArray{}}}})));
        CHECK_FALSE(parseActionBatch(batch({QJsonObject{
            {u"op"_s, u"multi_click"_s}, {u"targets"_s, QJsonArray{QJsonObject{{u"x"_s, 10}}}}}})));
    }

    SECTION("accepts multi_click and paste operations") {
        const QJsonArray actions{
            QJsonObject{{u"op"_s, u"multi_click"_s},
                        {u"interval_ms"_s, 20},
                        {u"targets"_s,
                         QJsonArray{
                             QJsonObject{{u"x"_s, 100}, {u"y"_s, 120}, {u"label"_s, u"First"_s}},
                             QJsonObject{{u"x"_s, 250}, {u"y"_s, 300}, {u"button"_s, u"right"_s}, {u"count"_s, 2}},
                         }}},
            QJsonObject{{u"op"_s, u"paste"_s}, {u"text"_s, u"سلام دنیا"_s}},
        };
        const Result<QList<ActionStep>> parsed = parseActionBatch(batch(actions));
        REQUIRE(parsed);
        REQUIRE(parsed.value().size() == 2);
        CHECK(parsed.value().at(0).op == u"multi_click"_s);
        CHECK(parsed.value().at(0).ms == 20);
        REQUIRE(parsed.value().at(0).targets.size() == 2);
        CHECK(parsed.value().at(0).targets.at(0).label == u"First"_s);
        CHECK(parsed.value().at(0).targets.at(1).button == 2);
        CHECK(parsed.value().at(0).targets.at(1).count == 2);
        CHECK(parsed.value().at(1).op == u"paste"_s);
        CHECK(parsed.value().at(1).text == u"سلام دنیا"_s);
    }

    SECTION("recovers stringified JSON or Python single-quoted actions arrays and key.text alias") {
        const QJsonObject pyStyled{{u"actions"_s,
                                    u"[{'op': 'click', 'x': 1240, 'y': 80, 'label': '×'}, "
                                    "{'op': 'type', 'text': 'what is kali linux'}, "
                                    "{'op': 'key', 'text': 'Enter'}]"_s}};
        const Result<QList<ActionStep>> parsed = parseActionBatch(pyStyled);
        REQUIRE(parsed);
        REQUIRE(parsed.value().size() == 3);
        CHECK(parsed.value().at(0).op == u"click"_s);
        CHECK(parsed.value().at(0).x == 1240);
        CHECK(parsed.value().at(0).label == u"×"_s);
        CHECK(parsed.value().at(1).text == u"what is kali linux"_s);
        CHECK(parsed.value().at(2).op == u"key"_s);
        CHECK(parsed.value().at(2).keys == u"Enter"_s);

        const QJsonObject jsonStr{{u"actions"_s, uR"([{"op":"click","x":10,"y":20,"count":3}])"_s}};
        const Result<QList<ActionStep>> parsedJson = parseActionBatch(jsonStr);
        REQUIRE(parsedJson);
        REQUIRE(parsedJson.value().size() == 1);
        CHECK(parsedJson.value().at(0).x == 10);
        CHECK(parsedJson.value().at(0).count == 3);
    }
}

TEST_CASE("screen_act executes batched steps, scales image coordinates, notes synthetic moves, and attaches post-action frame + a11y") {
    RecordingInputBackend input;
    FakeScreenStream stream;
    test::FakeScreenReader reader;
    reader.scripted = {sampleWindow()};
    MouseTakeoverGuard guard;
    QSignalSpy takeoverSpy(&guard, &MouseTakeoverGuard::userTookOver);
    guard.evaluateSample(QPoint(0, 0), 1000);

    QStringList feedback;
    bool allowed = true;

    ToolRegistry registry;
    registerFastActionTools(registry, FastActionDeps{
        .input = [&input] { return &input; },
        .screenStream = &stream,
        .screenReader = &reader,
        .takeoverGuard = &guard,
        .allowed = [&allowed] { return allowed; },
        .onVisualFeedback = [&feedback](QPoint pos, const QString &kind) {
            feedback.append(u"%1@%2,%3"_s.arg(kind).arg(pos.x()).arg(pos.y()));
        },
    });

    ITool *tool = registry.find(u"screen_act"_s);
    REQUIRE(tool != nullptr);
    CHECK(tool->spec().mutating);
    CHECK(tool->spec().privileged);
    CHECK_FALSE(tool->spec().risk.isEmpty());

    const QJsonObject args = batch(
        {
            QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 100}, {u"y"_s, 200}},
            QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"hello"_s}},
            QJsonObject{{u"op"_s, u"key"_s}, {u"keys"_s, u"enter"_s}},
            QJsonObject{{u"op"_s, u"drag"_s}, {u"x"_s, 50}, {u"y"_s, 60}, {u"to_x"_s, 150}, {u"to_y"_s, 160}},
            QJsonObject{{u"op"_s, u"scroll"_s}, {u"dy"_s, -3}},
        },
        QJsonObject{{u"include_a11y"_s, true}});

    Result<ToolResult> out = Error{ErrorCode::Unknown, u"never finished"_s};
    bool done = false;
    tool->invoke(args, [&out, &done](Result<ToolResult> res) {
        out = std::move(res);
        done = true;
    });
    REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
    REQUIRE(out);

    // Coordinates scaled by stream.frame.scale (2.0) onto 2560x1440 screen.
    REQUIRE(input.log.size() == 6);
    CHECK(input.log.at(0) == u"move_abs:200,400/2560x1440"_s);
    CHECK(input.log.at(1) == u"click:1x1"_s);
    CHECK(input.log.at(2) == u"type:hello"_s);
    CHECK(input.log.at(3).startsWith(u"key:"_s));
    CHECK(input.log.at(4) == u"drag:100,120->300,320/2560x1440 b=1"_s);
    CHECK(input.log.at(5) == u"scroll:0,-3"_s);

    // Visual feedback emitted for click and drag endpoints.
    CHECK(feedback == QStringList{u"click@200,400"_s, u"drag_start@100,120"_s, u"drag_end@300,320"_s});

    // Takeover guard saw synthetic move at (300, 320), so landing there now must not emit takeover.
    CHECK_FALSE(guard.evaluateSample(QPoint(300, 320), QDateTime::currentMSecsSinceEpoch()));
    CHECK(takeoverSpy.isEmpty());

    // Post-action frame attached by default + compact a11y outline included.
    CHECK(stream.freshRequests == 1);
    REQUIRE(out.value().image.has_value());
    CHECK(out.value().image->data == stream.frame.jpeg);
    CHECK(out.value().text.contains(u"Post-action frame attached: 1280x720 JPEG"_s));
    CHECK(out.value().text.contains(u"Active window outline:"_s));
    CHECK(out.value().text.contains(u"Notes"_s));
}

TEST_CASE("screen_act supports return_frame=false, disallow guard, step failure, and mid-batch cancel()") {
    RecordingInputBackend input;
    FakeScreenStream stream;
    bool allowed = true;

    ToolRegistry registry;
    registerFastActionTools(registry, FastActionDeps{
        .input = [&input] { return &input; },
        .screenStream = &stream,
        .allowed = [&allowed] { return allowed; },
    });
    ITool *tool = registry.find(u"screen_act"_s);
    REQUIRE(tool != nullptr);

    SECTION("return_frame=false skips fresh frame request and image attachment") {
        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        bool done = false;
        tool->invoke(batch({QJsonObject{{u"op"_s, u"scroll"_s}, {u"dy"_s, 2}}},
                           QJsonObject{{u"return_frame"_s, false}}),
                     [&out, &done](Result<ToolResult> res) {
            out = std::move(res);
            done = true;
        });
        REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
        REQUIRE(out);
        CHECK_FALSE(out.value().image.has_value());
        CHECK(stream.freshRequests == 0);
    }

    SECTION("disallowed state refuses invocation with PermissionDenied") {
        allowed = false;
        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        bool done = false;
        tool->invoke(batch({QJsonObject{{u"op"_s, u"scroll"_s}, {u"dy"_s, 1}}}),
                     [&out, &done](Result<ToolResult> res) {
            out = std::move(res);
            done = true;
        });
        REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
        REQUIRE_FALSE(out);
        CHECK(out.error().code == ErrorCode::PermissionDenied);
    }

    SECTION("step failure halts remaining steps and reports step index") {
        input.failOnCall = 2;
        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        bool done = false;
        tool->invoke(batch({
                         QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"first"_s}},
                         QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"second"_s}},
                         QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"third"_s}},
                     }),
                     [&out, &done](Result<ToolResult> res) {
            out = std::move(res);
            done = true;
        });
        REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
        REQUIRE_FALSE(out);
        CHECK(out.error().code == ErrorCode::Io);
        CHECK(out.error().message.contains(u"Step 2 (type) failed"_s));
        CHECK(input.log.size() == 2);
    }

    SECTION("cancel() mid-batch stops further steps and invokes done exactly once with Cancelled") {
        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        int doneCalls = 0;
        tool->invoke(batch({
                         QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"a"_s}},
                         QJsonObject{{u"op"_s, u"wait"_s}, {u"ms"_s, 2000}},
                         QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"never"_s}},
                     }),
                     [&out, &doneCalls](Result<ToolResult> res) {
            out = std::move(res);
            ++doneCalls;
        });
        QTimer::singleShot(30, [tool] { tool->cancel(); });
        REQUIRE(QTest::qWaitFor([&doneCalls] { return doneCalls == 1; }, kWaitMs));
        REQUIRE_FALSE(out);
        CHECK(out.error().code == ErrorCode::Cancelled);
        CHECK(input.log == QStringList{u"type:a"_s});
        QTest::qWait(80);
        CHECK(doneCalls == 1);
    }
}

TEST_CASE("screen_act multi_click projects simultaneous AI cursors, clicks all targets, and never self-pauses") {
    RecordingInputBackend input;
    FakeScreenStream stream;
    MouseTakeoverGuard guard;
    QSignalSpy takeoverSpy(&guard, &MouseTakeoverGuard::userTookOver);
    guard.evaluateSample(QPoint(80, 90), 1000);

    QStringList multiCursors;
    QStringList feedback;
    ToolRegistry registry;
    registerFastActionTools(registry, FastActionDeps{
        .input = [&input] { return &input; },
        .screenStream = &stream,
        .takeoverGuard = &guard,
        .allowed = [] { return true; },
        .onVisualFeedback = [&feedback, &guard](QPoint pos, const QString &kind) {
            feedback.append(u"%1@%2,%3"_s.arg(kind).arg(pos.x()).arg(pos.y()));
            // Simulate compositor polling the pointer mid-click-burst: must NEVER self-pause!
            CHECK_FALSE(guard.evaluateSample(pos, QDateTime::currentMSecsSinceEpoch()));
        },
        .onMultiCursor = [&multiCursors](int idx, QPoint pos, const QString &label) {
            multiCursors.append(u"#%1:%2@%3,%4"_s.arg(idx).arg(label).arg(pos.x()).arg(pos.y()));
        },
        .parkUserCursor = [] { return true; },
    });

    ITool *tool = registry.find(u"screen_act"_s);
    REQUIRE(tool != nullptr);

    const QJsonObject args = batch(
        {QJsonObject{{u"op"_s, u"multi_click"_s},
                     {u"interval_ms"_s, 0},
                     {u"targets"_s,
                      QJsonArray{
                          QJsonObject{{u"x"_s, 100}, {u"y"_s, 150}, {u"label"_s, u"Box A"_s}},
                          QJsonObject{{u"x"_s, 300}, {u"y"_s, 200}, {u"label"_s, u"Box B"_s}},
                          QJsonObject{{u"x"_s, 500}, {u"y"_s, 250}, {u"label"_s, u"Box C"_s}, {u"button"_s, u"right"_s}},
                      }}}},
        QJsonObject{{u"return_frame"_s, false}});

    Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
    bool done = false;
    tool->invoke(args, [&out, &done](Result<ToolResult> res) {
        out = std::move(res);
        done = true;
    });
    REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
    REQUIRE(out);
    CHECK(takeoverSpy.isEmpty());

    // All 3 numbered cursors projected simultaneously upfront (scaled 2x onto 2560x1440).
    CHECK(multiCursors == QStringList{
        u"#1:Box A@200,300"_s,
        u"#2:Box B@600,400"_s,
        u"#3:Box C@1000,500"_s,
    });
    CHECK(feedback == QStringList{
        u"multi_click@200,300"_s,
        u"multi_click@600,400"_s,
        u"multi_click@1000,500"_s,
    });
    // 3 move+click pairs followed by Skydive parked-cursor restore back to (80, 90).
    REQUIRE(input.log.size() == 7);
    CHECK(input.log.at(0) == u"move_abs:200,300/2560x1440"_s);
    CHECK(input.log.at(1) == u"click:1x1"_s);
    CHECK(input.log.at(2) == u"move_abs:600,400/2560x1440"_s);
    CHECK(input.log.at(3) == u"click:1x1"_s);
    CHECK(input.log.at(4) == u"move_abs:1000,500/2560x1440"_s);
    CHECK(input.log.at(5) == u"click:2x1"_s);
    CHECK(input.log.at(6) == u"move_abs:80,90/2560x1440"_s);
}

TEST_CASE("screen_act routes Urdu/Unicode typing and paste ops through clipboard Ctrl+V and preserves hover") {
    RecordingInputBackend input;
    FakeScreenStream stream;
    MouseTakeoverGuard guard;
    guard.evaluateSample(QPoint(40, 50), 1000);

    ToolRegistry registry;
    registerFastActionTools(registry, FastActionDeps{
        .input = [&input] { return &input; },
        .screenStream = &stream,
        .takeoverGuard = &guard,
        .allowed = [] { return true; },
        .parkUserCursor = [] { return true; },
    });
    ITool *tool = registry.find(u"screen_act"_s);
    REQUIRE(tool != nullptr);

    SECTION("Unicode Urdu text in op=type auto-routes via clipboard paste chord") {
        const Result<QList<int>> expectedCtrlV = keymap::parseChord(u"ctrl+v"_s);
        REQUIRE(expectedCtrlV);
        QStringList codeStrings;
        for (int c : expectedCtrlV.value()) codeStrings.append(QString::number(c));
        const QString expectedKeyLog = u"key:"_s + codeStrings.join(u',');

        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        bool done = false;
        tool->invoke(batch({QJsonObject{{u"op"_s, u"type"_s}, {u"text"_s, u"کیا حال ہے"_s}}},
                           QJsonObject{{u"return_frame"_s, false}}),
                     [&out, &done](Result<ToolResult> res) {
            out = std::move(res);
            done = true;
        });
        REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
        REQUIRE(out);
        CHECK(input.log == QStringList{expectedKeyLog});
        if (QClipboard *cb = QGuiApplication::clipboard()) {
            CHECK(cb->text() == u"کیا حال ہے"_s);
        }
    }

    SECTION("batch ending in hover does not park the cursor away from the hover target") {
        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        bool done = false;
        tool->invoke(batch({QJsonObject{{u"op"_s, u"hover"_s}, {u"x"_s, 200}, {u"y"_s, 100}, {u"ms"_s, 0}}},
                           QJsonObject{{u"return_frame"_s, false}}),
                     [&out, &done](Result<ToolResult> res) {
            out = std::move(res);
            done = true;
        });
        REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
        REQUIRE(out);
        CHECK(input.log == QStringList{u"move_abs:400,200/2560x1440"_s});
    }

    SECTION("op=click honors explicit count=3 (triple-click) after move settle") {
        Result<ToolResult> out = Error{ErrorCode::Unknown, {}};
        bool done = false;
        tool->invoke(
            batch({QJsonObject{{u"op"_s, u"click"_s}, {u"x"_s, 200}, {u"y"_s, 150}, {u"count"_s, 3}}},
                  QJsonObject{{u"return_frame"_s, false}}),
            [&out, &done](Result<ToolResult> res) {
                out = std::move(res);
                done = true;
            });
        REQUIRE(QTest::qWaitFor([&done] { return done; }, kWaitMs));
        REQUIRE(out);
        REQUIRE(input.log.size() >= 2);
        CHECK(input.log.at(0) == u"move_abs:400,300/2560x1440"_s);
        CHECK(input.log.at(1) == u"click:1x3"_s);
    }
}
