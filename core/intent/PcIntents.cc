#include "core/intent/PcIntents.h"

#include "core/live/LiveVoiceControl.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QRegularExpressionMatch matchWhole(const QString &pattern, const QString &text, bool caseInsensitive = false) {
    thread_local QHash<QString, QRegularExpression> cache;
    const QString key = (caseInsensitive ? u"i:"_s : u"s:"_s) + pattern;
    auto it = cache.find(key);
    if (it == cache.end()) {
        QRegularExpression re(u"^(?:"_s + pattern + u")$"_s,
                              caseInsensitive ? QRegularExpression::CaseInsensitiveOption
                                              : QRegularExpression::NoPatternOption);
        re.optimize();
        it = cache.insert(key, std::move(re));
    }
    return it.value().match(text);
}

IntentMatch toolMatch(const QString &tool, const QJsonObject &arguments) {
    return IntentMatch{.toolName = tool, .arguments = arguments};
}

} // namespace

std::optional<IntentMatch> ControlIntent::match(const IntentInput &input) const {
    // Everything: every task, every tool, every child process.
    static const QRegularExpression everything(
        u"^(?:stop (?:everything|all(?: (?:tasks|agents))?|it all)|panic|halt|emergency stop|kill everything)$"_s);
    // The voice only: the work goes on.
    static const QRegularExpression talking(
        u"^(?:stop (?:talking|speaking|reading)|be quiet|quiet|shut up|hush|silence|(?:that'?s )?enough|"
        "(?:ok(?:ay)?,? )?(?:you can )?stop talking)$"_s);
    // The task in view.
    static const QRegularExpression task(u"^(?:stop|cancel|abort|stop (?:it|that)|cancel (?:it|that)|never ?mind|forget it)$"_s);
    if (everything.match(input.normalized).hasMatch()) return IntentMatch{.panic = true};
    if (talking.match(input.normalized).hasMatch()) return IntentMatch{.control = Control::StopSpeaking};
    if (task.match(input.normalized).hasMatch()) return IntentMatch{.control = Control::StopTask};

    // Bilingual (English + Roman Urdu + Urdu Nastaliq) stop/quiet controls.
    // Note: Pause/Resume stay with LiveModeController (in Live Mode) and MediaIntent/TaskIntent (outside Live Mode);
    // Deny ("mat karo") and EndConversation ("bas") stay with TaskIntent outside Live Mode.
    const VoiceControlResult vc = LiveVoiceControl::parse(input.raw);
    switch (vc.kind) {
    case VoiceControlKind::StopEverything: return IntentMatch{.panic = true};
    case VoiceControlKind::StopSpeaking: return IntentMatch{.control = Control::StopSpeaking};
    case VoiceControlKind::StopTask:
        if (input.normalized != u"mat karo"_s && input.normalized != u"مت کرو"_s
            && input.normalized != u"bas"_s && input.normalized != u"بس"_s) {
            return IntentMatch{.control = Control::StopTask};
        }
        break;
    case VoiceControlKind::Pause:
    case VoiceControlKind::Resume:
    case VoiceControlKind::HideScreen:
    case VoiceControlKind::ShowScreen:
    case VoiceControlKind::PreemptAndRun:
    case VoiceControlKind::None: break;
    }

    static const QRegularExpression personaSwitch(
        u"^(?:(?:switch|change|set)\\s+(?:your\\s+)?(?:persona|character|personality)\\s+(?:to\\s+)?(.+)"
        "|(?:persona|character)\\s+mode\\s+(.+)"
        "|(?:use|activate)\\s+(?:the\\s+)?(.+?)\\s+(?:persona|character))$"_s);
    if (const QRegularExpressionMatch m = personaSwitch.match(input.normalized); m.hasMatch()) {
        QString target = m.captured(1);
        if (target.isEmpty()) target = m.captured(2);
        if (target.isEmpty()) target = m.captured(3);
        return IntentMatch{.control = Control::SwitchPersona, .target = target.trimmed()};
    }

    // Nexa Live (Live Mode): whole-utterance control switches only so ordinary chat is never swallowed.
    static const QRegularExpression liveOn(
        u"^(?:(?:start|open|enter|launch|enable|activate)\\s+)?(?:nexa\\s+)?live\\s+mode(?:\\s+on)?$"
        "|^(?:turn|switch)\\s+(?:on\\s+(?:nexa\\s+)?live\\s+mode|(?:nexa\\s+)?live\\s+mode\\s+on)$"
        "|^(?:(?:start|open|enter|launch)\\s+)?nexa\\s+live$"_s);
    if (liveOn.match(input.normalized).hasMatch()) return IntentMatch{.control = Control::LiveModeOn};

    static const QRegularExpression liveOff(
        u"^(?:exit|stop|close|leave|end|quit|disable)\\s+(?:(?:nexa\\s+)?live\\s+mode|nexa\\s+live)$"
        "|^(?:turn|switch)\\s+(?:off\\s+(?:nexa\\s+)?live\\s+mode|(?:nexa\\s+)?live\\s+mode\\s+off)$"
        "|^(?:nexa\\s+)?live\\s+mode\\s+off$"_s);
    if (liveOff.match(input.normalized).hasMatch()) return IntentMatch{.control = Control::LiveModeOff};

    static const QRegularExpression guideMode(
        u"^(?:(?:switch\\s+to|enter|start|enable|use|turn\\s+on)\\s+)?(?:guide|show\\s+me)\\s+mode$"
        "|^(?:guide|show\\s+me)\\s+mode\\s+on$"_s);
    if (guideMode.match(input.normalized).hasMatch()) return IntentMatch{.control = Control::LiveGuideMode};

    static const QRegularExpression actMode(
        u"^(?:(?:switch\\s+to|enter|start|enable|use|turn\\s+on)\\s+)?act\\s+mode$"
        "|^act\\s+mode\\s+on$"_s);
    if (actMode.match(input.normalized).hasMatch()) return IntentMatch{.control = Control::LiveActMode};

    // Match "do it for me" against `input.raw` (before IntentRouter's trailingFiller strips "for me"
    // into bare "do it", which TaskIntent reserves for Approve).
    QString rawNorm = input.raw.toLower().simplified();
    while (!rawNorm.isEmpty() && QStringView(u".!?").contains(rawNorm.back())) rawNorm.chop(1);
    rawNorm = rawNorm.trimmed();
    static const QRegularExpression doItForMe(
        u"^(?:(?:just|go\\s+ahead\\s+and|ok(?:ay)?,?\\s+)?do\\s+it\\s+for\\s+me)(?:\\s+(?:please|pls|now))?$"_s);
    if (doItForMe.match(rawNorm).hasMatch()) {
        return IntentMatch{.control = Control::LiveActMode, .target = u"act-guided"_s};
    }

    return std::nullopt;
}

std::optional<IntentMatch> MediaIntent::match(const IntentInput &input) const {
    // Bare "next", "back" or "continue" are ordinary chat words, so those need a noun.
    static const QString nouns = u"(?:music|song|track|media|video|playback|player)"_s;
    static const QString optionalNoun = u"(?:\\s+(?:the\\s+)?(?:"_s + nouns + u"|it))?"_s;
    static const QString requiredNoun = u"\\s+(?:the\\s+)?"_s + nouns;
    const QString &text = input.normalized;
    QString action;
    if (matchWhole(u"(?:play|resume|unpause)"_s + optionalNoun, text).hasMatch()) {
        action = u"play"_s;
    } else if (matchWhole(u"pause"_s + optionalNoun, text).hasMatch()) {
        action = u"pause"_s;
    } else if (matchWhole(u"play ?/ ?pause|toggle\\s+(?:the\\s+)?(?:music|playback)"_s, text).hasMatch()) {
        action = u"toggle"_s;
    } else if (matchWhole(u"stop"_s + requiredNoun, text).hasMatch()) {
        action = u"stop"_s;  // bare "stop" is a panic (ControlIntent runs first)
    } else if (matchWhole(u"skip"_s + optionalNoun + u"|(?:play\\s+)?(?:the\\s+)?next"_s + requiredNoun, text)
                   .hasMatch()) {
        action = u"next"_s;
    } else if (matchWhole(u"(?:play\\s+)?(?:the\\s+)?(?:previous|prev|last)"_s + requiredNoun
                              + u"|(?:go\\s+)?back"_s + requiredNoun + u"|go back a (?:song|track)"_s,
                          text)
                   .hasMatch()) {
        action = u"previous"_s;
    } else if (matchWhole(u"(?:gaana|gana|music|song|video|media|گانا|میوزک|ویڈیو)\\s+(?:chalao|chala\\s+do|play\\s+karo|shuru\\s+karo|چلاؤ|چلا\\s+دو|شروع\\s+کرو)"_s,
                          text)
                   .hasMatch()) {
        action = u"play"_s;
    } else if (matchWhole(u"(?:gaana|gana|music|song|video|media|گانا|میوزک|ویڈیو)\\s+(?:roko|rok\\s+do|pause\\s+karo|روکو|روک\\s+دو|پاز\\s+کرو)"_s,
                          text)
                   .hasMatch()) {
        action = u"pause"_s;
    } else if (matchWhole(u"(?:gaana|gana|music|song|گانا|میوزک)\\s+(?:band\\s+karo|band\\s+kar\\s+do|بند\\s+کرو)"_s,
                          text)
                   .hasMatch()) {
        action = u"stop"_s;
    } else if (matchWhole(u"(?:agla|next|اگلا)\\s+(?:gaana|gana|song|track|گانا)(?:\\s+(?:chalao|lagao|چلاؤ|لگاؤ))?"_s,
                          text)
                   .hasMatch()) {
        action = u"next"_s;
    } else if (matchWhole(u"(?:pichla|previous|پچھلا)\\s+(?:gaana|gana|song|track|گانا)(?:\\s+(?:chalao|lagao|چلاؤ|لگاؤ))?"_s,
                          text)
                   .hasMatch()) {
        action = u"previous"_s;
    } else {
        return std::nullopt;
    }
    return toolMatch(u"media_control"_s, {{u"action"_s, action}});
}

std::optional<IntentMatch> AudioIntent::match(const IntentInput &input) const {
    const QString &text = input.normalized;
    static const QString percent = u"(\\d{1,3})\\s*(?:%|percent)?"_s;

    if (QRegularExpressionMatch m = matchWhole(
            u"(?:set\\s+)?(?:the\\s+)?(?:volume|sound)(?:\\s+level)?\\s+(?:to\\s+|at\\s+)?"_s + percent, text);
        m.hasMatch()) {
        return toolMatch(u"set_volume"_s, {{u"level"_s, qMin(m.captured(1).toInt(), 100)}});
    }
    if (matchWhole(u"(?:max|full|maximum)\\s+volume|volume\\s+(?:max|full|maximum)"_s, text).hasMatch()) {
        return toolMatch(u"set_volume"_s, {{u"level"_s, 100}});
    }
    if (QRegularExpressionMatch m = matchWhole(
            u"(?:turn\\s+|crank\\s+)?(?:the\\s+)?(?:volume|sound|it)\\s+(up|down)(?:\\s+(?:by\\s+)?"_s + percent + u")?"_s
                + u"|(?:turn|crank)\\s+(up|down)\\s+(?:the\\s+)?(?:volume|sound)(?:\\s+(?:by\\s+)?"_s + percent + u")?"_s,
            text);
        m.hasMatch()) {
        const bool up = (m.captured(1) == u"up") || (m.captured(3) == u"up");
        const QString amount = m.captured(2).isEmpty() ? m.captured(4) : m.captured(2);
        const int step = amount.isEmpty() ? 10 : qMin(amount.toInt(), 100);
        return toolMatch(u"set_volume"_s, {{u"change"_s, up ? step : -step}});
    }
    if (QRegularExpressionMatch m = matchWhole(u"(louder|quieter|softer)"_s, text); m.hasMatch()) {
        return toolMatch(u"set_volume"_s, {{u"change"_s, m.captured(1) == u"louder" ? 10 : -10}});
    }
    if (QRegularExpressionMatch m = matchWhole(
            u"(mute|unmute)(?:\\s+(?:the\\s+)?(?:sound|audio|volume|speakers?|computer|pc))?"_s, text);
        m.hasMatch()) {
        return toolMatch(u"mute"_s, {{u"muted"_s, m.captured(1) == u"mute"}});
    }
    // Roman-Urdu & Urdu Nastaliq volume & mute commands ("awaaz 50 karo", "آواز بڑھاؤ", "میوٹ کرو")
    if (QRegularExpressionMatch m = matchWhole(
            u"(?:awaaz|awaz|volume|sound|آواز|والیوم)\\s+"_s + percent
                + u"(?:\\s+(?:karo|kar\\s+do|par\\s+karo|set\\s+karo|کرو|کر\\s+دو|پر\\s+کرو))?"_s,
            text);
        m.hasMatch()) {
        return toolMatch(u"set_volume"_s, {{u"level"_s, qMin(m.captured(1).toInt(), 100)}});
    }
    if (matchWhole(u"(?:full|poori|puri|پوری|فل)\\s+(?:awaaz|awaz|volume|آواز|والیوم)"
                   u"|(?:awaaz|awaz|volume|آواز|والیوم)\\s+(?:full|poori|puri|پوری|فل)(?:\\s+(?:karo|kar\\s+do|کرو))?"_s,
                   text)
            .hasMatch()) {
        return toolMatch(u"set_volume"_s, {{u"level"_s, 100}});
    }
    if (QRegularExpressionMatch m = matchWhole(
            u"(?:awaaz|awaz|volume|sound|آواز|والیوم)\\s+"
            u"(?:(?:"_s + percent + u")\\s+)?"
            u"(barhao|badhao|barha\\s+do|tez\\s+karo|up\\s+karo|zyada\\s+karo|بڑھاؤ|بڑھا\\s+دو|تیز\\s+کرو|زیادہ\\s+کرو"
            u"|kam\\s+karo|ahista\\s+karo|halki\\s+karo|down\\s+karo|کم\\s+کرو|آہستہ\\s+کرو|ہلکی\\s+کرو)"_s,
            text);
        m.hasMatch()) {
        const QString dir = m.captured(2);
        const bool up = dir.startsWith(u"barh"_s) || dir.startsWith(u"badh"_s) || dir.startsWith(u"tez"_s)
                        || dir.startsWith(u"up"_s) || dir.startsWith(u"zyada"_s)
                        || dir.startsWith(u"بڑھ"_s) || dir.startsWith(u"تیز"_s) || dir.startsWith(u"زیادہ"_s);
        const int step = m.captured(1).isEmpty() ? 10 : qMin(m.captured(1).toInt(), 100);
        return toolMatch(u"set_volume"_s, {{u"change"_s, up ? step : -step}});
    }
    if (QRegularExpressionMatch m = matchWhole(
            u"(?:(?:sound|audio|pc|awaaz|awaz|آواز)\\s+)?(mute|unmute|میوٹ|ان\\s*میوٹ)\\s*(?:karo|kar\\s+do|کرو|کر\\s+دو)"
            u"|(?:awaaz|awaz|sound|آواز)\\s+(kholo|khol\\s+do|کھولو|کھول\\s+دو)"_s,
            text);
        m.hasMatch()) {
        const QString kw = m.captured(1);
        const bool muted = (kw == u"mute"_s || kw == u"میوٹ"_s) && m.captured(2).isEmpty();
        return toolMatch(u"mute"_s, {{u"muted"_s, muted}});
    }
    return std::nullopt;
}

std::optional<IntentMatch> ScreenIntent::match(const IntentInput &input) const {
    static const QRegularExpression describe(
        u"^(?:(?:(?:take|grab|capture)\\s+(?:a\\s+)?)?screenshot|(?:see|look at)\\s+(?:this|that|my screen|the screen)"
        "|(?:describe|read|check)\\s+(?:my|the)\\s+screen)$"_s);
    static const QRegularExpression question(
        u"^(?:what(?:'s| is)\\s+on\\s+(?:my|the)\\s+screen|what do you see|what am i (?:looking at|seeing))$"_s);

    // Switching the sharing itself: no tool, the controller does it.
    static const QRegularExpression shareOn(
        u"^(?:(?:start|begin)\\s+)?shar(?:e|ing)\\s+(?:my|the)\\s+screen(?:\\s+with\\s+you)?$"
        "|^(?:turn|switch)\\s+(?:on\\s+screen\\s+shar(?:e|ing)|screen\\s+shar(?:e|ing)\\s+on)$"
        "|^screen\\s+shar(?:e|ing)\\s+on$|^share\\s+screen$"_s);
    static const QRegularExpression shareOff(
        u"^(?:stop|end|quit)\\s+sharing\\s+(?:my|the)\\s+screen$|^unshare\\s+(?:my|the)\\s+screen$"
        "|^(?:turn|switch)\\s+(?:off\\s+screen\\s+shar(?:e|ing)|screen\\s+shar(?:e|ing)\\s+off)$"
        "|^screen\\s+shar(?:e|ing)\\s+off$|^stop\\s+(?:screen\\s+)?shar(?:e|ing)$"_s);

    const QString &text = input.normalized;
    if (shareOn.match(text).hasMatch()) return IntentMatch{.shareScreen = true};
    if (shareOff.match(text).hasMatch()) return IntentMatch{.shareScreen = false};

    static const QRegularExpression cameraOn(
        u"^(?:(?:start|begin)\\s+)?shar(?:e|ing)\\s+(?:my|the)\\s+(?:camera|webcam)(?:\\s+with\\s+you)?$"
        "|^(?:turn|switch)\\s+(?:on\\s+(?:camera|webcam)\\s+shar(?:e|ing)|(?:camera|webcam)\\s+shar(?:e|ing)\\s+on)$"
        "|^(?:camera|webcam)\\s+shar(?:e|ing)\\s+on$|^share\\s+(?:camera|webcam)$"_s);
    static const QRegularExpression cameraOff(
        u"^(?:stop|end|quit)\\s+sharing\\s+(?:my|the)\\s+(?:camera|webcam)$|^unshare\\s+(?:my|the)\\s+(?:camera|webcam)$"
        "|^(?:turn|switch)\\s+(?:off\\s+(?:camera|webcam)\\s+shar(?:e|ing)|(?:camera|webcam)\\s+shar(?:e|ing)\\s+off)$"
        "|^(?:camera|webcam)\\s+shar(?:e|ing)\\s+off$|^stop\\s+(?:camera|webcam)\\s+shar(?:e|ing)$"_s);
    static const QRegularExpression cameraDescribe(
        u"^(?:(?:take|grab|capture)\\s+(?:a\\s+)?(?:camera|webcam)\\s+(?:photo|picture|snapshot|shot)"
        "|(?:see|look)\\s+through\\s+(?:my|the)\\s+(?:camera|webcam)"
        "|(?:check|describe)\\s+(?:my|the)\\s+(?:camera|webcam)(?:\\s+view)?)$"_s);
    static const QRegularExpression cameraQuestion(
        u"^(?:what\\s+do\\s+you\\s+see\\s+(?:on|in|through)\\s+(?:my|the)\\s+(?:camera|webcam)"
        "|what(?:'s| is)\\s+in\\s+front\\s+of\\s+(?:my|the)\\s+(?:camera|webcam))$"_s);

    if (cameraOn.match(text).hasMatch()) return IntentMatch{.shareCamera = true};
    if (cameraOff.match(text).hasMatch()) return IntentMatch{.shareCamera = false};
    if (cameraQuestion.match(text).hasMatch()) {
        return IntentMatch{.toolName = u"camera_snapshot"_s, .forwardToAgent = true, .agentPrompt = input.text};
    }
    if (cameraDescribe.match(text).hasMatch()) {
        return IntentMatch{.toolName = u"camera_snapshot"_s, .forwardToAgent = true,
                           .agentPrompt = u"Describe objectively what is visible in front of my camera."_s};
    }

    if (question.match(text).hasMatch()) {
        return IntentMatch{.toolName = u"take_screenshot"_s, .forwardToAgent = true, .agentPrompt = input.text,
                           .textToolName = u"screen_snapshot"_s};
    }
    if (describe.match(text).hasMatch()) {
        return IntentMatch{.toolName = u"take_screenshot"_s, .forwardToAgent = true,
                           .agentPrompt = u"Describe what is on my screen."_s, .textToolName = u"screen_snapshot"_s};
    }
    // Roman-Urdu & Urdu Nastaliq screen sharing & screenshot commands
    static const QRegularExpression urduShareOn(
        u"^(?:meri\\s+|apni\\s+)?(?:screen|اسکرین|سکرین)\\s+(?:share\\s+karo|شیئر\\s+کرو)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression urduShareOff(
        u"^(?:meri\\s+)?(?:screen|اسکرین|سکرین)\\s+(?:share|sharing|شیئر|شیئرنگ)\\s+(?:band\\s+karo|roko|بند\\s+کرو|روکو)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression urduScreenshot(
        u"^(?:screenshot\\s+(?:lo|le\\s+lo)|screen\\s+ki\\s+tasveer\\s+lo|(?:meri\\s+)?screen\\s+dekho"
        u"|اسکرین\\s+شاٹ\\s+لو|سکرین\\s+شاٹ\\s+لو|(?:میری\\s+)?اسکرین\\s+دیکھو)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression urduScreenQuestion(
        u"^(?:(?:meri\\s+)?screen\\s+par\\s+kya\\s+hai|(?:میری\\s+)?(?:اسکرین|سکرین)\\s+پر\\s+کیا\\s+ہے)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (urduShareOn.match(text).hasMatch()) return IntentMatch{.shareScreen = true};
    if (urduShareOff.match(text).hasMatch()) return IntentMatch{.shareScreen = false};
    if (urduScreenQuestion.match(text).hasMatch()) {
        return IntentMatch{.toolName = u"take_screenshot"_s, .forwardToAgent = true, .agentPrompt = input.text,
                           .textToolName = u"screen_snapshot"_s};
    }
    if (urduScreenshot.match(text).hasMatch()) {
        return IntentMatch{.toolName = u"take_screenshot"_s, .forwardToAgent = true,
                           .agentPrompt = u"Describe what is on my screen."_s, .textToolName = u"screen_snapshot"_s};
    }
    return std::nullopt;
}

std::optional<IntentMatch> AppIntent::match(const IntentInput &input) const {
    if (!catalog_) return std::nullopt;
    static const QString app = u"(?:the\\s+|my\\s+|a\\s+|an\\s+)?(.+?)(?:\\s+(?:app|application|program|window))?"_s;

    if (QRegularExpressionMatch m =
            matchWhole(u"(?:open|launch|start|fire up|bring up|show me)\\s+(?:up\\s+)?"_s + app, input.normalized);
        m.hasMatch()) {
        const QString name = m.captured(1);
        if (catalog_->score(name) >= kMinScore) return toolMatch(u"open_app"_s, {{u"name"_s, name}});
        return std::nullopt;
    }
    if (QRegularExpressionMatch m = matchWhole(u"(?:close|quit|exit|kill)\\s+"_s + app, input.normalized);
        m.hasMatch()) {
        const QString name = m.captured(1);
        if (catalog_->score(name) >= kMinScore) return toolMatch(u"close_app"_s, {{u"name"_s, name}});
    }
    // Glued verb+app without a space ("openchrome", "launchfirefox", "closechrome"): require a strong
    // exact/alias catalog hit (>= 0.90) so ordinary English words ("openly", "startup", "closely") never match.
    static const QRegularExpression gluedOpen = [] {
        QRegularExpression re(u"^(?:open|launch|start)([a-z0-9][a-z0-9._-]{2,30})$"_s);
        re.optimize();
        return re;
    }();
    if (const QRegularExpressionMatch m = gluedOpen.match(input.normalized); m.hasMatch()) {
        const QString name = m.captured(1);
        if (catalog_->score(name) >= 0.90) return toolMatch(u"open_app"_s, {{u"name"_s, name}});
    }
    static const QRegularExpression gluedClose = [] {
        QRegularExpression re(u"^(?:close|quit)([a-z0-9][a-z0-9._-]{2,30})$"_s);
        re.optimize();
        return re;
    }();
    if (const QRegularExpressionMatch m = gluedClose.match(input.normalized); m.hasMatch()) {
        const QString name = m.captured(1);
        if (catalog_->score(name) >= 0.90) return toolMatch(u"close_app"_s, {{u"name"_s, name}});
    }
    // Roman-Urdu & Urdu Nastaliq app open/close ("firefox kholo", "chrome کھولو", "terminal band karo"):
    // verified against `catalog_->score(name) >= kMinScore` so non-app nouns never match.
    static const QRegularExpression urduOpenSuffix(
        u"^(.+?)\\s+(?:app\\s+)?(?:kholo|khol\\s+do|chalao|chala\\s+do|open\\s+karo|start\\s+karo|on\\s+karo"
        u"|کھولو|کھول\\s+دو|چلاؤ|چلا\\s+دو|آن\\s+کرو)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduOpenSuffix.match(input.normalized); m.hasMatch()) {
        const QString name = m.captured(1).trimmed();
        if (catalog_->score(name) >= kMinScore) return toolMatch(u"open_app"_s, {{u"name"_s, name}});
    }
    static const QRegularExpression urduOpenPrefix(
        u"^(?:kholo|khol\\s+do|کھولو|کھول\\s+دو)\\s+(.+?)(?:\\s+app)?$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduOpenPrefix.match(input.normalized); m.hasMatch()) {
        const QString name = m.captured(1).trimmed();
        if (catalog_->score(name) >= kMinScore) return toolMatch(u"open_app"_s, {{u"name"_s, name}});
    }
    static const QRegularExpression urduCloseSuffix(
        u"^(.+?)\\s+(?:app\\s+)?(?:band\\s+karo|band\\s+kar\\s+do|close\\s+karo|quit\\s+karo|بند\\s+کرو|بند\\s+کر\\s+دو)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduCloseSuffix.match(input.normalized); m.hasMatch()) {
        const QString name = m.captured(1).trimmed();
        if (catalog_->score(name) >= kMinScore) return toolMatch(u"close_app"_s, {{u"name"_s, name}});
    }
    return std::nullopt;
}

std::optional<IntentMatch> CommandIntent::match(const IntentInput &input) const {
    // Matched on the original text: commands are case-sensitive.
    QRegularExpressionMatch m = matchWhole(u"(?:run|execute|exec)\\s+(?:the\\s+)?(?:command\\s+)?(.+)|\\$\\s*(.+)"_s,
                                           input.text, true);
    if (!m.hasMatch()) return std::nullopt;
    const bool explicitShell = m.captured(1).isEmpty();  // "$ cmd" always means a shell command
    QString command = (explicitShell ? m.captured(2) : m.captured(1)).trimmed();

    QString shell;
    if (!explicitShell) {
        static const QRegularExpression psPrefix(u"^(?:in\\s+)?(?:powershell|pwsh)\\s+(.+)$"_s,
                                                 QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression cmdPrefix(u"^(?:in\\s+)?cmd\\s+(.+)$"_s,
                                                  QRegularExpression::CaseInsensitiveOption);
        if (QRegularExpressionMatch pm = psPrefix.match(command); pm.hasMatch()) {
            shell = u"powershell"_s;
            command = pm.captured(1).trimmed();
        } else if (QRegularExpressionMatch cm = cmdPrefix.match(command); cm.hasMatch()) {
            shell = u"cmd"_s;
            command = cm.captured(1).trimmed();
        }
    }

    static const QRegularExpression asRoot(u"\\s+(?:as|with)\\s+(?:root|sudo|admin|administrator)$"_s,
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression sudoPrefix(u"^sudo\\s+(?:-\\S+\\s+)*"_s);
    bool root = false;
    if (QRegularExpressionMatch suffix = asRoot.match(command); suffix.hasMatch()) {
        command.chop(suffix.capturedLength());
        root = true;
    } else if (QRegularExpressionMatch prefix = sudoPrefix.match(command); prefix.hasMatch()) {
        command.remove(0, prefix.capturedLength());
        root = true;
    }
    command = command.trimmed();
    if (command.isEmpty()) return std::nullopt;

    // "run firefox": a bare application name means launch it (a GUI app would block run_command).
    if (!root && shell.isEmpty() && !command.contains(u' ') && catalog_ && catalog_->score(command.toLower()) >= 0.95) {
        return toolMatch(u"open_app"_s, {{u"name"_s, command.toLower()}});
    }
    // "run me through the steps" is a chat request, not a command: the program must exist.
    const QString program = command.section(u' ', 0, 0, QString::SectionSkipEmpty);
    if (!explicitShell && shell.isEmpty() && commandExists_ && !commandExists_(program)) return std::nullopt;
    QJsonObject args{{u"command"_s, command}};
    if (!shell.isEmpty()) args.insert(u"shell"_s, shell);
    IntentMatch match = toolMatch(root ? u"run_root_command"_s : u"run_command"_s, args);
    match.verbatimPayload = true;
    return match;
}

std::optional<IntentMatch> InputIntent::match(const IntentInput &input) const {
    // Dictated words are typed as said, a final "now" or "thanks" included.
    if (QRegularExpressionMatch m = matchWhole(u"type\\s+(?:out\\s+)?(.+)"_s, input.raw, true); m.hasMatch()) {
        QString text = m.captured(1);
        // "type of thing", "type of error" — a noun phrase, not an instruction to type.
        static const QRegularExpression nounPhrase(u"^of\\b"_s, QRegularExpression::CaseInsensitiveOption);
        if (nounPhrase.match(text).hasMatch()) return std::nullopt;
        // Quotes around the payload are delimiters, not text to type.
        if (text.size() >= 2 && (text.front() == u'"' || text.front() == u'\'') && text.back() == text.front()) {
            text = text.mid(1, text.size() - 2);
        }
        IntentMatch match = toolMatch(u"type_text"_s, {{u"text"_s, text}});
        match.verbatimPayload = true;
        return match;
    }
    if (QRegularExpressionMatch m = matchWhole(u"(?:press|hit)\\s+(?:the\\s+)?(.+?)(?:\\s+keys?)?"_s, input.normalized);
        m.hasMatch()) {
        static const QRegularExpression keySep(u"\\s*\\+\\s*|\\s+"_s);
        const QStringList keys = m.captured(1).split(keySep, Qt::SkipEmptyParts);
        if (keys.isEmpty() || keys.size() > 5) return std::nullopt;
        // One chord, written the way press_keys takes it.
        IntentMatch match = toolMatch(u"press_keys"_s, {{u"keys"_s, keys.join(u'+')}});
        match.verbatimPayload = true;  // "ctrl+shift+t" is one chord, not a compound request
        return match;
    }
    return std::nullopt;
}

} // namespace nexa
