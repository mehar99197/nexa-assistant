// core/live/LiveVoiceControl: bilingual (English + Roman Urdu + Urdu Nastaliq) stop, silence,
// pause, resume, and compound preempt-and-run voice command parsing with zero false positives.

#include "core/live/LiveVoiceControl.h"

#include "QtStringMakers.h"

#include <QList>

#include <catch2/catch_test_macros.hpp>

using namespace nexa;
using namespace Qt::StringLiterals;

TEST_CASE("LiveVoiceControl recognizes English and Urdu stop, quiet, pause, and resume commands",
          "[live][voice]") {
    for (const QString &phrase : {u"stop"_s, u"Stop it."_s, u"cancel that"_s, u"never mind"_s,
                                  u"ruko"_s, u"Ruk jao!"_s, u"rok do"_s, u"band karo"_s, u"isse band karo"_s,
                                  u"chhor do"_s, u"bas karo"_s, u"rehne do"_s, u"Hey, ruko!"_s,
                                  u"رکو"_s, u"روک دو"_s, u"بند کرو"_s, u"چھوڑ دو"_s}) {
        INFO(phrase.toStdString());
        const VoiceControlResult res = LiveVoiceControl::parse(phrase);
        CHECK(res.kind == VoiceControlKind::StopTask);
        CHECK(res.newCommand.isEmpty());
    }

    for (const QString &phrase : {u"stop talking"_s, u"be quiet"_s, u"shut up"_s, u"chup"_s,
                                  u"chup raho"_s, u"bolna band karo"_s, u"khamosh"_s, u"چپ"_s}) {
        INFO(phrase.toStdString());
        CHECK(LiveVoiceControl::parse(phrase).kind == VoiceControlKind::StopSpeaking);
    }

    for (const QString &phrase : {u"stop everything"_s, u"sab band karo"_s, u"sab rok do"_s, u"سب بند کرو"_s}) {
        INFO(phrase.toStdString());
        CHECK(LiveVoiceControl::parse(phrase).kind == VoiceControlKind::StopEverything);
    }

    CHECK(LiveVoiceControl::parse(u"thoda ruko"_s).kind == VoiceControlKind::Pause);
    CHECK(LiveVoiceControl::parse(u"pause"_s).kind == VoiceControlKind::Pause);
    CHECK(LiveVoiceControl::parse(u"jaari rakho"_s).kind == VoiceControlKind::Resume);
    CHECK(LiveVoiceControl::parse(u"resume"_s).kind == VoiceControlKind::Resume);
}

TEST_CASE("LiveVoiceControl parses English and Urdu compound stop-and-switch preemption phrases",
          "[live][voice]") {
    struct Case {
        QString spoken;
        QString expectedCmd;
    };
    const QList<Case> cases{
        {u"stop and open Chrome"_s, u"open Chrome"_s},
        {u"Cancel that, minimize this terminal."_s, u"minimize this terminal"_s},
        {u"No, open settings instead."_s, u"open settings"_s},
        {u"Never mind, check the weather"_s, u"check the weather"_s},
        {u"Ruko aur terminal minimize karo"_s, u"terminal minimize karo"_s},
        {u"Rok do, Chrome kholo"_s, u"Chrome kholo"_s},
        {u"Isse chhoro, VS Code kholo"_s, u"VS Code kholo"_s},
        {u"Nahi ye nahi, settings kholo"_s, u"settings kholo"_s},
        {u"Pehle wala chhoro aur YouTube chalao"_s, u"YouTube chalao"_s},
        {u"نہیں یہ نہیں، کروم کھولو"_s, u"کروم کھولو"_s},
        {u"رکو اور ٹرمینل بند کرو"_s, u"ٹرمینل بند کرو"_s},
    };
    for (const Case &c : cases) {
        INFO(c.spoken.toStdString());
        const VoiceControlResult res = LiveVoiceControl::parse(c.spoken);
        CHECK(res.kind == VoiceControlKind::PreemptAndRun);
        CHECK(res.newCommand == c.expectedCmd);
    }
}

TEST_CASE("LiveVoiceControl never swallows ordinary requests, app closes, or media commands",
          "[live][voice]") {
    for (const QString &phrase : {u"open Chrome"_s, u"chrome band karo"_s, u"terminal band karo"_s,
                                  u"stop the music"_s, u"pause the video"_s, u"stop task two"_s,
                                  u"no problem, open Chrome"_s, u"no thanks"_s,
                                  u"Hello is terminal ko minimize karo"_s}) {
        INFO(phrase.toStdString());
        CHECK(LiveVoiceControl::parse(phrase).kind == VoiceControlKind::None);
    }
}
