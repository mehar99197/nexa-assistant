// core/briefing: Your World daily briefing defaults, JSON parsing, and disk persistence.

#include "core/briefing/BriefingStore.h"

#include "QtStringMakers.h"

#include <QTemporaryDir>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("BriefingStore provides three curated default picks and persists updates") {
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(u"briefing.json"_s);

    BriefingStore store(path);
    REQUIRE(store.load().isOk());
    CHECK(store.current().picks.size() == 3);

    DailyBriefing custom;
    custom.date = QDate(2026, 12, 6);
    custom.location = u"Lahore"_s;
    custom.weather = u"21°"_s;
    custom.overview = u"Clear skies."_s;
    custom.picks = {
        BriefingPick{u"Work"_s, u"Ship Nexa"_s, u"Finish Mission Control build."_s, u"Help me ship Nexa."_s},
        BriefingPick{u"Tech"_s, u"Qt 6.12"_s, u"Explore Qt 6.12 features."_s, u"What's new in Qt 6?"_s},
        BriefingPick{u"Goals"_s, u"Deep Work"_s, u"Block 90 minutes for focus."_s, u"Plan my deep work block."_s},
    };
    store.setBriefing(custom);

    BriefingStore reloaded(path);
    REQUIRE(reloaded.load().isOk());
    CHECK(reloaded.current().location == u"Lahore"_s);
    CHECK(reloaded.current().weather == u"21°"_s);
    REQUIRE(reloaded.current().picks.size() == 3);
    CHECK(reloaded.current().picks.first().title == u"Ship Nexa"_s);
}

TEST_CASE("BriefingStore::parseAiReply parses clean and fenced JSON and rejects invalid replies") {
    const QString fenced = u"```json\n"
                           "{\"location\":\"Multan\",\"weather\":\"18°\",\"overview\":\"Calm morning\","
                           "\"picks\":["
                           "{\"tag\":\"Work\",\"title\":\"Standup\",\"summary\":\"Prep updates.\",\"prompt\":\"Help prep standup\"},"
                           "{\"tag\":\"Tech\",\"title\":\"AI Voice\",\"summary\":\"Low latency TTS.\",\"prompt\":\"Discuss voice AI\"},"
                           "{\"tag\":\"Goals\",\"title\":\"Evening walk\",\"summary\":\"Unwind after work.\",\"prompt\":\"Remind me to walk\"}"
                           "]}\n```"_s;
    const Result<DailyBriefing> ok = BriefingStore::parseAiReply(fenced);
    REQUIRE(ok.isOk());
    CHECK(ok.value().location == u"Multan"_s);
    CHECK(ok.value().weather == u"18°"_s);
    REQUIRE(ok.value().picks.size() == 3);
    CHECK(ok.value().picks.at(1).title == u"AI Voice"_s);

    CHECK_FALSE(BriefingStore::parseAiReply(u"not json at all"_s).isOk());
    CHECK_FALSE(BriefingStore::parseAiReply(u"{\"picks\":[]}"_s).isOk());
}
