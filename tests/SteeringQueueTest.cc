// core/live/SteeringQueue: FIFO ordering, source tags, blank filtering, safe capacity capping,
// draining, clearing, and agent prompt formatting.

#include "core/live/SteeringQueue.h"

#include "QtStringMakers.h"

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("SteeringQueue preserves FIFO order, source tags, and timestamps across push and drain") {
    SteeringQueue queue;
    CHECK(queue.isEmpty());
    CHECK(queue.size() == 0);
    CHECK(queue.drain().isEmpty());

    queue.push(u"  skip the first result  "_s, u"live-voice"_s, 1001);
    queue.push(u"open the second link instead"_s, u"live-text"_s, 2002);
    CHECK_FALSE(queue.isEmpty());
    CHECK(queue.size() == 2);

    const QList<SteeringNote> drained = queue.drain();
    CHECK(queue.isEmpty());
    CHECK(queue.size() == 0);
    REQUIRE(drained.size() == 2);
    CHECK(drained.at(0) == SteeringNote{u"skip the first result"_s, u"live-voice"_s, 1001});
    CHECK(drained.at(1) == SteeringNote{u"open the second link instead"_s, u"live-text"_s, 2002});
}

TEST_CASE("SteeringQueue ignores blank messages, defaults source/timestamp, and clears cleanly") {
    SteeringQueue queue;
    queue.push(u""_s, u"live-voice"_s, 10);
    queue.push(u"   \n\t  "_s, u"live-text"_s, 20);
    CHECK(queue.isEmpty());

    queue.push(u"use dark mode"_s, u""_s, 0);
    REQUIRE(queue.size() == 1);
    const QList<SteeringNote> notes = queue.drain();
    REQUIRE(notes.size() == 1);
    CHECK(notes.first().source == u"live-text"_s);
    CHECK(notes.first().timestampMs > 0);

    queue.push(u"cancel later"_s, u"live-voice"_s, 500);
    CHECK(queue.size() == 1);
    queue.clear();
    CHECK(queue.isEmpty());
    CHECK(queue.size() == 0);
}

TEST_CASE("SteeringQueue caps queue size safely by keeping the newest notes in FIFO order") {
    SteeringQueue queue;
    for (int i = 1; i <= SteeringQueue::kMaxNotes + 10; ++i) {
        queue.push(u"note %1"_s.arg(i), u"live-voice"_s, i * 100);
    }
    CHECK(queue.size() == SteeringQueue::kMaxNotes);

    const QList<SteeringNote> drained = queue.drain();
    REQUIRE(drained.size() == SteeringQueue::kMaxNotes);
    CHECK(drained.first().text == u"note 11"_s);
    CHECK(drained.last().text == u"note %1"_s.arg(SteeringQueue::kMaxNotes + 10));
}

TEST_CASE("SteeringQueue::formatForAgent produces clean single-note and multi-note steering messages") {
    CHECK(SteeringQueue::formatForAgent({}).isEmpty());

    const QString single = SteeringQueue::formatForAgent({
        SteeringNote{u"click Settings instead"_s, u"live-voice"_s, 100},
    });
    CHECK(single.contains(u"live-voice"_s));
    CHECK(single.contains(u"click Settings instead"_s));

    const QString multi = SteeringQueue::formatForAgent({
        SteeringNote{u"scroll down first"_s, u"live-voice"_s, 100},
        SteeringNote{u"pick the Pro plan"_s, u"live-text"_s, 200},
    });
    CHECK(multi.contains(u"1. [live-voice] scroll down first"_s));
    CHECK(multi.contains(u"2. [live-text] pick the Pro plan"_s));
    CHECK(multi.indexOf(u"scroll down first"_s) < multi.indexOf(u"pick the Pro plan"_s));
}
