#include "core/live/LiveVoiceControl.h"

#include <QRegularExpression>
#include <QSet>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString stripOuterPunctuation(QString text) {
    text = text.trimmed();
    while (!text.isEmpty() && QStringView(u".,!?;:\"'،۔").contains(text.back())) text.chop(1);
    while (!text.isEmpty() && QStringView(u".,!?;:\"'،۔").contains(text.front())) text.remove(0, 1);
    return text.simplified();
}

QString stripLeadingPoliteness(const QString &text) {
    static const QRegularExpression lead(
        u"^(?:(?:hey|hi|hello|ok|okay|alright|acha|achha|accha|sun|suno|bhai|yaar|please|pls|plz|excuse me)"
        u"(?:[,،.!\\s]+))+\\s*"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    QString out = text;
    const QRegularExpressionMatch m = lead.match(out);
    if (m.hasMatch() && m.capturedLength() < out.size()) {
        out = out.mid(m.capturedLength()).trimmed();
    }
    return out;
}

QString cleanRedirectCommand(QString cmd) {
    cmd = cmd.trimmed();
    while (!cmd.isEmpty() && QStringView(u",;:-–—.،۔").contains(cmd.front())) cmd.remove(0, 1);
    cmd = cmd.trimmed();
    // Strip leading connectors like "and", "aur", "instead", "balkay", "balki", "just".
    static const QRegularExpression leadConn(
        u"^(?:(?:and|aur|or|instead|balkay|balki|balke|just|ab|phir|بلکہ|اور)\\s+)+"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = leadConn.match(cmd); m.hasMatch() && m.capturedLength() < cmd.size()) {
        cmd = cmd.mid(m.capturedLength()).trimmed();
    }
    // Strip trailing standalone "instead" so fast-path intents like "open Chrome" match cleanly.
    static const QRegularExpression trailInstead(
        u"\\s+instead[.!?]*$"_s, QRegularExpression::CaseInsensitiveOption);
    cmd.remove(trailInstead);
    return cmd.trimmed();
}

} // namespace

VoiceControlResult LiveVoiceControl::parse(const QString &rawText) {
    const QString cleanedRaw = stripOuterPunctuation(rawText);
    if (cleanedRaw.isEmpty()) return {};

    const QString noLeadRaw = stripLeadingPoliteness(cleanedRaw);
    const QString lower = noLeadRaw.toLower();
    const QString bareLower = stripOuterPunctuation(lower);
    if (bareLower.isEmpty()) return {};

    // 1. Emergency stop everything (EN + Roman Urdu + Urdu script).
    static const QSet<QString> kStopAll{
        u"stop everything"_s, u"stop all"_s, u"stop all tasks"_s, u"stop all agents"_s,
        u"stop it all"_s, u"panic"_s, u"emergency stop"_s, u"kill everything"_s,
        u"sab band karo"_s, u"sab rok do"_s, u"sab roko"_s, u"sab kuch band karo"_s, u"sab kuch rok do"_s,
        u"سب بند کرو"_s, u"سب روک دو"_s, u"سب کچھ بند کرو"_s,
    };
    if (kStopAll.contains(bareLower)) return {VoiceControlKind::StopEverything, {}};

    // 2. Silence speech only (does not stop running work or exit Live Mode).
    static const QSet<QString> kQuiet{
        u"stop talking"_s, u"stop speaking"_s, u"stop reading"_s, u"be quiet"_s, u"quiet"_s,
        u"shut up"_s, u"hush"_s, u"silence"_s, u"mute yourself"_s,
        u"chup"_s, u"chup raho"_s, u"chup karo"_s, u"chup ho jao"_s, u"khamosh"_s,
        u"bolna band karo"_s, u"awaaz band karo"_s, u"awaz band karo"_s,
        u"چپ"_s, u"چپ رہو"_s, u"خاموش"_s, u"بولنا بند کرو"_s,
    };
    if (kQuiet.contains(bareLower)) return {VoiceControlKind::StopSpeaking, {}};

    // 3. Pure stop / cancel current task (EN + Roman Urdu + Urdu script).
    // Deliberately bare or pronoun-object only ("band karo", "isse band karo") — NEVER matches
    // app-specific requests like "chrome band karo" or "stop the music".
    static const QSet<QString> kStopTask{
        u"stop"_s, u"halt"_s, u"cancel"_s, u"abort"_s,
        u"stop it"_s, u"stop that"_s, u"stop this"_s, u"stop now"_s, u"stop doing that"_s, u"stop doing this"_s,
        u"cancel it"_s, u"cancel that"_s, u"cancel this"_s, u"abort it"_s, u"abort that"_s,
        u"never mind"_s, u"nevermind"_s, u"forget it"_s, u"forget that"_s, u"leave it"_s, u"drop it"_s,
        u"ruko"_s, u"ruk jao"_s, u"ruk ja"_s, u"rok do"_s, u"roko"_s, u"rok"_s,
        u"isse rok do"_s, u"isko rok do"_s, u"ye rok do"_s, u"yeh rok do"_s, u"kaam rok do"_s,
        u"band karo"_s, u"isse band karo"_s, u"isko band karo"_s, u"ye band karo"_s, u"yeh band karo"_s,
        u"chhor do"_s, u"chhoro"_s, u"chor do"_s, u"choro"_s, u"chod do"_s, u"chodo"_s,
        u"isse chhoro"_s, u"isse choro"_s, u"isse chhor do"_s, u"isko chhoro"_s, u"isko chhor do"_s,
        u"ye chhor do"_s, u"yeh chhor do"_s, u"ye chhoro"_s, u"pehle wala chhoro"_s, u"pehle wala rok do"_s,
        u"rehne do"_s, u"rahne do"_s, u"bas"_s, u"bas karo"_s, u"bus karo"_s, u"mat karo"_s, u"nahi chahiye"_s,
        u"رکو"_s, u"رک جاؤ"_s, u"روک دو"_s, u"بند کرو"_s, u"اسے روک دو"_s, u"اسے بند کرو"_s,
        u"چھوڑ دو"_s, u"اسے چھوڑ دو"_s, u"رہنے دو"_s, u"بس کرو"_s, u"مت کرو"_s, u"نہیں چاہیے"_s,
    };
    if (kStopTask.contains(bareLower)) return {VoiceControlKind::StopTask, {}};

    // 4. Pure pause / resume (EN + Roman Urdu + Urdu script; bare only so "pause the music" stays MediaIntent).
    static const QSet<QString> kPause{
        u"pause"_s, u"pause it"_s, u"pause that"_s, u"hold on"_s, u"wait"_s, u"wait a second"_s, u"wait a moment"_s,
        u"thairo"_s, u"thehro"_s, u"thoda ruko"_s, u"zara ruko"_s, u"ek minute ruko"_s, u"ek second ruko"_s,
        u"ٹھہرو"_s, u"ذرا رکو"_s, u"تھوڑا رکو"_s,
    };
    if (kPause.contains(bareLower)) return {VoiceControlKind::Pause, {}};

    static const QSet<QString> kResume{
        u"resume"_s, u"resume it"_s, u"continue"_s, u"carry on"_s, u"go on"_s, u"unpause"_s,
        u"jaari rakho"_s, u"jari rakho"_s, u"aage badho"_s, u"age badho"_s, u"dobara shuru karo"_s,
        u"جاری رکھو"_s, u"آگے بڑھو"_s,
    };
    if (kResume.contains(bareLower)) return {VoiceControlKind::Resume, {}};

    // 4b. Live Privacy Shield quick screen blind / restore (keeps audio/text live while hiding screen).
    static const QSet<QString> kHideScreen{
        u"hide my screen"_s, u"hide screen"_s, u"pause screen"_s, u"pause screen sharing"_s,
        u"stop watching screen"_s, u"stop watching my screen"_s, u"blind screen"_s, u"privacy shield on"_s,
        u"screen chhupao"_s, u"screen chupao"_s, u"screen dekhna band karo"_s,
        u"اسکرین چھپاؤ"_s, u"سکرین چھپاؤ"_s,
    };
    if (kHideScreen.contains(bareLower)) return {VoiceControlKind::HideScreen, {}};

    static const QSet<QString> kShowScreen{
        u"show my screen"_s, u"show screen"_s, u"resume screen"_s, u"resume screen sharing"_s,
        u"watch my screen"_s, u"unhide screen"_s, u"privacy shield off"_s,
        u"screen dikhao"_s, u"screen dobara dikhao"_s,
        u"اسکرین دکھاؤ"_s, u"سکرین دکھاؤ"_s,
    };
    if (kShowScreen.contains(bareLower)) return {VoiceControlKind::ShowScreen, {}};

    // 5. Compound Preempt-and-Run: explicit stop/cancel/pivot prefix followed by a new command.
    // Preserves the original case of `noLeadRaw` when extracting `newCommand`.
    static const QRegularExpression kCompoundEn(
        u"^(?:"
        u"(?:stop|cancel|abort|halt)(?:\\s+(?:it|that|this|doing\\s+(?:it|that|this)|now))?"
        u"|(?:never\\s*mind|forget\\s+(?:it|that|this)|leave\\s+(?:it|that)|drop\\s+(?:it|that))"
        u"|(?:no|nope|wait|hold\\s+on|actually)"
        u")"
        u"(?:\\s*[,;:\\-–—.]+\\s*|\\s+(?:and|instead|now)\\s+)"
        u"(?<rest>.+)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    static const QRegularExpression kCompoundEnInstead(
        u"^(?:no|nope|nahi|nahin)\\s+(?:not\\s+that|don'?t\\s+do\\s+(?:that|it))\\s*[,;:\\-–—.\\s]+(?<rest>.+)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    static const QRegularExpression kCompoundUrdu(
        u"^(?:"
        u"(?:nahi|nahin|na)\\s+(?:ye|yeh|wo|woh|aisa)\\s+(?:nahi|nahin|mat\\s+karo)"
        u"|(?:pehle|pehla)\\s+wala\\s+(?:chhor\\s*do|chhoro|chor\\s*do|choro|chod\\s*do|chodo|rok\\s*do|roko|band\\s+karo)"
        u"|(?:isse|isko|is\\s+ko|usko|use|ye|yeh|woh|wo)\\s+(?:chhor\\s*do|chhoro|chor\\s*do|choro|chod\\s*do|chodo|rok\\s*do|roko|band\\s+karo|rehne\\s+do|rahne\\s+do)"
        u"|(?:ruko|ruk\\s+jao|rok\\s*do|roko|band\\s+karo|chhor\\s*do|chhoro|chor\\s*do|choro|chod\\s*do|chodo|rehne\\s+do|rahne\\s+do|bas\\s+karo|bas|mat\\s+karo)"
        u"|(?:nahi|nahin)(?=\\s*[,;:\\-–—.،۔]|\\s+(?:balkay|balki|balke|instead)\\b)"
        u"|(?:نہیں\\s+یہ\\s+نہیں|اسے\\s+چھوڑ\\s*دو|اسے\\s+روک\\s*دو|رکو|رک\\s+جاؤ|روک\\s*دو|بند\\s+کرو|چھوڑ\\s*دو|بس\\s+کرو|مت\\s+کرو)"
        u")"
        u"(?:\\s*[,;:\\-–—.،۔]+\\s*|\\s+(?:aur|and|balkay|balki|balke|instead|ab|phir|اور|بلکہ)\\s+|\\s+)"
        u"(?<rest>.+)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);

    // Guard against ordinary English idioms like "no problem ...", "no worries ...", "stop the music".
    static const QRegularExpression kNotPreempt(
        u"^(?:no\\s+(?:problem|worries|thanks|thank\\s+you|way|need)|"
        u"(?:stop|pause)\\s+(?:the\\s+)?(?:music|song|track|video|audio|playback|media|player|recording|timer|alarm))\\b"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (kNotPreempt.match(noLeadRaw).hasMatch()) return {};

    auto tryCompound = [&](const QRegularExpression &re) -> VoiceControlResult {
        const QRegularExpressionMatch m = re.match(noLeadRaw);
        if (!m.hasMatch()) return {};
        const QString cmd = cleanRedirectCommand(m.captured(u"rest"_s));
        if (cmd.size() < 2) return {};
        // If the remainder is itself just another bare stop phrase (e.g. "ruko, band karo"), treat as StopTask.
        const QString cmdLower = stripOuterPunctuation(cmd.toLower());
        if (kStopTask.contains(cmdLower)) return {VoiceControlKind::StopTask, {}};
        if (kQuiet.contains(cmdLower)) return {VoiceControlKind::StopSpeaking, {}};
        return {VoiceControlKind::PreemptAndRun, cmd};
    };

    if (const VoiceControlResult res = tryCompound(kCompoundEnInstead); res.kind != VoiceControlKind::None) return res;
    if (const VoiceControlResult res = tryCompound(kCompoundUrdu); res.kind != VoiceControlKind::None) return res;
    if (const VoiceControlResult res = tryCompound(kCompoundEn); res.kind != VoiceControlKind::None) return res;

    return {};
}

} // namespace nexa
