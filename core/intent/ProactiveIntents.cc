#include "core/intent/ProactiveIntents.h"

#include "core/proactive/ProactiveEngine.h"

#include <QDateTime>
#include <QJsonObject>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

QString trimQuotesAndPunct(QString s) {
    s = s.trimmed();
    while (!s.isEmpty() && QStringView(u".,!?;:۔؟").contains(s.back())) s.chop(1);
    s = s.trimmed();
    if (s.size() >= 2 && ((s.front() == u'"' && s.back() == u'"') || (s.front() == u'\'' && s.back() == u'\''))) {
        s = s.mid(1, s.size() - 2).trimmed();
    }
    return s;
}

IntentMatch makeTimerMatch(int seconds, const QString &rawLabel) {
    QJsonObject args{{u"duration_seconds"_s, seconds}};
    const QString label = trimQuotesAndPunct(rawLabel);
    if (!label.isEmpty()) args.insert(u"label"_s, label);
    return IntentMatch{.toolName = u"set_timer"_s, .arguments = args};
}

} // namespace

std::optional<IntentMatch> ProactiveIntent::match(const IntentInput &input) const {
    const QString &norm = input.normalized;
    const QString &orig = input.text;

    // -------------------------------------------------------------------------
    // 1. Multi-chat session controls & Quick Assist (EN + Roman Urdu + Urdu)
    // -------------------------------------------------------------------------
    static const QRegularExpression newSessionRe(
        u"^(?:(?:start|open|create|begin)\\s+(?:a\\s+)?)?(?:new|fresh)\\s+(?:chat|conversation|session)$"
        u"|^(?:nayi|naya|new)\\s+(?:chat|baat|guftagu|session)(?:\\s+(?:shuru|start|open|kholo)(?:\\s+karo)?)?$"
        u"|^(?:نئی|نیا)\\s+(?:چیٹ|بات|گفتگو|سیشن)(?:\\s+(?:شروع\\s+کرو|کھولو))?$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (newSessionRe.match(norm).hasMatch()) {
        return IntentMatch{.control = Control::NewSession};
    }

    static const QRegularExpression listSessionsRe(
        u"^(?:(?:show|open|list|view)\\s+(?:my\\s+|saved\\s+|recent\\s+)?(?:chat\\s+history|session\\s+history|chats|chat\\s+sessions|saved\\s+chats)"
        u"|chat\\s+history"
        u"|(?:chat\\s+history|purani\\s+chats?|saved\\s+chats?)\\s+(?:dikhao|kholo)"
        u"|(?:چیٹ\\s+ہسٹری|پرانی\\s+چیٹس?)\\s*(?:دکھاؤ|کھولو)?)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (listSessionsRe.match(norm).hasMatch()) {
        return IntentMatch{.control = Control::ListSessions};
    }

    static const QRegularExpression switchSessionRe(
        u"^(?:(?:switch\\s+to|open|resume|load)\\s+(?:the\\s+)?(?:chat|session|conversation)\\s+(?:about\\s+|named\\s+|called\\s+)?(.+)"
        u"|(?:chat|session)\\s+(?:switch|kholo|open)(?:\\s+karo)?\\s+(.+)"
        u"|(.+?)\\s+wali\\s+chat\\s+(?:kholo|open\\s+karo)"
        u"|(?:چیٹ|سیشن)\\s+کھولو\\s+(.+))$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch sm = switchSessionRe.match(orig); sm.hasMatch()) {
        QString target;
        for (int i = 1; i <= 4 && target.isEmpty(); ++i) target = sm.captured(i).trimmed();
        target = trimQuotesAndPunct(target);
        if (!target.isEmpty() && target.compare(u"history"_s, Qt::CaseInsensitive) != 0) {
            return IntentMatch{.control = Control::SwitchSession, .target = target};
        }
    }

    static const QRegularExpression quickAssistRe(
        u"^(?:(?:open|show|launch|start)\\s+)?quick\\s*[- ]?assist$"
        u"|^کوئیک\\s+اسسٹ(?:\\s+کھولو)?$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (quickAssistRe.match(norm).hasMatch()) {
        return IntentMatch{.control = Control::QuickAssist};
    }

    // -------------------------------------------------------------------------
    // 2. List / Cancel timers & proactive items (EN + Roman Urdu + Urdu)
    // -------------------------------------------------------------------------
    static const QRegularExpression listProactiveRe(
        u"^(?:(?:list|show|check|what\\s+are)\\s+(?:all\\s+)?(?:my\\s+|active\\s+|running\\s+)?(?:timers?|reminders?|routines?|watchers?|alarms?)"
        u"|what\\s+timers?\\s+are\\s+(?:running|active|set)"
        u"|(?:mere\\s+|active\\s+|sab\\s+)?(?:timers?|reminders?|alarms?)\\s+(?:dikhao|batao|check\\s+karo)"
        u"|(?:میرے\\s+|سب\\s+)?(?:ٹائمر|ٹائمرز|ریمائنڈر|ریمائنڈرز)\\s+(?:دکھاؤ|بتاؤ))$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (listProactiveRe.match(norm).hasMatch()) {
        return IntentMatch{.toolName = u"list_proactive"_s, .arguments = QJsonObject{}};
    }

    static const QRegularExpression cancelAllTimersRe(
        u"^(?:(?:cancel|stop|clear|delete|remove)\\s+(?:all\\s+)?(?:my\\s+|the\\s+)?timers?"
        u"|(?:sab|saare|sare)\\s+timers?\\s+(?:band|cancel|khatam)(?:\\s+karo|\\s+kar\\s+do)?"
        u"|timers?\\s+(?:band|cancel|khatam)(?:\\s+karo|\\s+kar\\s+do)?"
        u"|(?:سب\\s+|سارے\\s+)?(?:ٹائمر|ٹائمرز)\\s+(?:بند|کینسل|ختم)\\s*(?:کرو|کر\\s+دو)?)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (cancelAllTimersRe.match(norm).hasMatch()) {
        const bool all = norm.contains(u"all"_s) || norm.contains(u"timers"_s) || norm.contains(u"sab"_s)
                         || norm.contains(u"saare"_s) || norm.contains(u"sare"_s) || norm.contains(u"سب"_s)
                         || norm.contains(u"سارے"_s) || norm.contains(u"ٹائمرز"_s);
        QJsonObject args;
        if (all) args.insert(u"target"_s, u"all"_s);
        return IntentMatch{.toolName = u"cancel_timer"_s, .arguments = args};
    }

    static const QRegularExpression cancelNamedTimerRe(
        u"^(?:(?:cancel|stop|delete|remove)\\s+(?:the\\s+|my\\s+)?(.+?)\\s+timer"
        u"|(.+?)\\s+(?:wala\\s+|ka\\s+)?timer\\s+(?:band|cancel|khatam)(?:\\s+karo|\\s+kar\\s+do)?"
        u"|(.+?)\\s+(?:والا\\s+|کا\\s+)?ٹائمر\\s+(?:بند|کینسل|ختم)\\s*(?:کرو|کر\\s+دو)?)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch cm = cancelNamedTimerRe.match(orig); cm.hasMatch()) {
        QString target;
        for (int i = 1; i <= 3 && target.isEmpty(); ++i) target = cm.captured(i).trimmed();
        target = trimQuotesAndPunct(target);
        if (!target.isEmpty()) {
            return IntentMatch{.toolName = u"cancel_timer"_s, .arguments = QJsonObject{{u"target"_s, target}}};
        }
    }

    // -------------------------------------------------------------------------
    // 3. Countdown Timers: English, Roman-Urdu, and Urdu Nastaliq
    // -------------------------------------------------------------------------
    // English: "set a timer for 5 minutes [for tea]", "start a 10m timer [called pasta]", "timer for 30 seconds"
    static const QRegularExpression enTimerForRe(
        u"^(?:(?:set|start|create|begin|put)\\s+(?:a\\s+|an\\s+)?)?timer\\s+(?:for|of)\\s+(.+?)"
        u"(?:\\s+(?:for|called|named|labelled|labeled)\\s+(.+))?$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = enTimerForRe.match(orig); m.hasMatch()) {
        if (const Result<int> sec = ProactiveEngine::parseDurationSeconds(m.captured(1))) {
            return makeTimerMatch(sec.value(), m.captured(2));
        }
    }

    static const QRegularExpression enPreDurTimerRe(
        u"^(?:(?:set|start|create|begin)\\s+(?:a\\s+|an\\s+)?)?(.+?)\\s+timer"
        u"(?:\\s+(?:for|called|named)\\s+(.+))?$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = enPreDurTimerRe.match(orig); m.hasMatch()) {
        // E.g. "start a 25 minute pomodoro timer" or "5 minute timer for eggs"
        QString durPart = m.captured(1).trimmed();
        QString labelPart = m.captured(2).trimmed();
        if (Result<int> sec = ProactiveEngine::parseDurationSeconds(durPart); sec.isOk()) {
            // Check if trailing word of durPart wasn't a unit (e.g. "25 minute pomodoro" -> label "pomodoro").
            static const QRegularExpression durPlusLabel(
                u"^((?:\\d+|one|two|three|four|five|six|seven|eight|nine|ten|fifteen|twenty|thirty|forty|fifty|sixty|half\\s+an|an|a)"
                u"\\s*(?:h|hr|hrs|hour|hours|m|min|mins|minute|minutes|s|sec|secs|second|seconds)(?:\\s+\\d+\\s*(?:m|min|mins|minute|minutes|s|sec|secs|second|seconds))?)\\s+(.+)$"_s,
                QRegularExpression::CaseInsensitiveOption);
            if (labelPart.isEmpty()) {
                if (const QRegularExpressionMatch dm = durPlusLabel.match(durPart); dm.hasMatch()) {
                    if (const Result<int> exactSec = ProactiveEngine::parseDurationSeconds(dm.captured(1))) {
                        return makeTimerMatch(exactSec.value(), dm.captured(2));
                    }
                }
            }
            return makeTimerMatch(sec.value(), labelPart);
        }
    }

    // Roman-Urdu & Urdu Nastaliq timers:
    // - "5 minute ka timer lagao", "tea ke liye 10 minute ka timer set karo", "timer lagao 5 minute ka"
    // - "پانچ منٹ کا ٹائمر لگاؤ", "چائے کے لیے 10 منٹ کا ٹائمر چلاؤ"
    static const QRegularExpression urduTimerRe(
        u"^(?:(?<label1>.+?)\\s+(?:ke\\s+liye|k\\s+liye|کے\\s+لیے)\\s+)?"
        u"(?<dur>.+?)\\s+(?:ka|ki|کا|کی)\\s+"
        u"(?:(?<label2>[\\p{L}\\p{N}_-]+)\\s+)?"
        u"(?:timer|ٹائمر)"
        u"(?:\\s+(?:lagao|laga\\s+do|set\\s+karo|chala\\s+do|chalao|shuru\\s+karo|on\\s+karo|لگاؤ|لگا\\s+دو|چلاؤ|چلا\\s+دو|شروع\\s+کرو|سیٹ\\s+کرو))?$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduTimerRe.match(orig); m.hasMatch()) {
        if (const Result<int> sec = ProactiveEngine::parseDurationSeconds(m.captured(u"dur"_s))) {
            const QString lbl = !m.captured(u"label1"_s).trimmed().isEmpty() ? m.captured(u"label1"_s)
                                                                              : m.captured(u"label2"_s);
            return makeTimerMatch(sec.value(), lbl);
        }
    }

    static const QRegularExpression urduVerbFirstTimerRe(
        u"^(?:timer|ٹائمر)\\s+(?:lagao|laga\\s+do|set\\s+karo|chalao|chala\\s+do|لگاؤ|لگا\\s+دو|چلاؤ)\\s+"
        u"(?<dur>.+?)(?:\\s+(?:ka|ki|کا|کی))?(?:\\s+(?<label>.+?)\\s+(?:ke\\s+liye|کے\\s+لیے))?$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduVerbFirstTimerRe.match(orig); m.hasMatch()) {
        if (const Result<int> sec = ProactiveEngine::parseDurationSeconds(m.captured(u"dur"_s))) {
            return makeTimerMatch(sec.value(), m.captured(u"label"_s));
        }
    }

    // -------------------------------------------------------------------------
    // 4. Persistent Reminders: English, Roman-Urdu, and Urdu Nastaliq
    // -------------------------------------------------------------------------
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    // English Form A: "remind me in 20 minutes to check the oven" / "remind me at 17:30 to join standup"
    // / "remind me tomorrow 09:00 about the deployment"
    static const QRegularExpression enRemindWhenFirstRe(
        u"^remind\\s+me\\s+((?:in|at)\\s+.+?|tomorrow\\s+.+?)\\s+(?:to|that|about)\\s+(.+)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = enRemindWhenFirstRe.match(orig); m.hasMatch()) {
        const QString whenRaw = m.captured(1).trimmed();
        const QString what = trimQuotesAndPunct(m.captured(2));
        if (!what.isEmpty()) {
            if (whenRaw.startsWith(u"in "_s, Qt::CaseInsensitive)) {
                if (const Result<int> sec = ProactiveEngine::parseDurationSeconds(whenRaw)) {
                    return IntentMatch{
                        .toolName = u"add_reminder"_s,
                        .arguments = QJsonObject{{u"text"_s, what}, {u"in_seconds"_s, sec.value()}},
                        .verbatimPayload = true,
                    };
                }
            }
            if (const Result<qint64> due = ProactiveEngine::parseWhenMs(whenRaw, nowMs); due.isOk()) {
                QString cleanWhen = whenRaw;
                if (cleanWhen.startsWith(u"at "_s, Qt::CaseInsensitive)) cleanWhen = cleanWhen.mid(3).trimmed();
                return IntentMatch{
                    .toolName = u"add_reminder"_s,
                    .arguments = QJsonObject{{u"text"_s, what}, {u"when"_s, cleanWhen}},
                    .verbatimPayload = true,
                };
            }
        }
    }

    // English Form B: "remind me to call Ali in 30 minutes" / "remind me to send invoice at 17:00"
    static const QRegularExpression enRemindWhatFirstRe(
        u"^remind\\s+me\\s+(?:to|about|that)\\s+(.+?)\\s+((?:in|at)\\s+[^,;]+|tomorrow\\s+[^,;]+)$"_s,
        QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = enRemindWhatFirstRe.match(orig); m.hasMatch()) {
        const QString what = trimQuotesAndPunct(m.captured(1));
        const QString whenRaw = m.captured(2).trimmed();
        if (!what.isEmpty()) {
            if (whenRaw.startsWith(u"in "_s, Qt::CaseInsensitive)) {
                if (const Result<int> sec = ProactiveEngine::parseDurationSeconds(whenRaw)) {
                    return IntentMatch{
                        .toolName = u"add_reminder"_s,
                        .arguments = QJsonObject{{u"text"_s, what}, {u"in_seconds"_s, sec.value()}},
                        .verbatimPayload = true,
                    };
                }
            }
            QString cleanWhen = whenRaw;
            if (cleanWhen.startsWith(u"at "_s, Qt::CaseInsensitive)) cleanWhen = cleanWhen.mid(3).trimmed();
            if (ProactiveEngine::parseWhenMs(cleanWhen, nowMs).isOk()) {
                return IntentMatch{
                    .toolName = u"add_reminder"_s,
                    .arguments = QJsonObject{{u"text"_s, what}, {u"when"_s, cleanWhen}},
                    .verbatimPayload = true,
                };
            }
        }
    }

    // Roman-Urdu & Urdu Nastaliq Reminders:
    // - "20 minute baad mujhe yaad dilana ke meeting hai"
    // - "mujhe 15 minute mein yaad dilao chai peeni hai"
    // - "5 baje mujhe yaad dilana standup call"
    // - "20 منٹ بعد مجھے یاد دلانا میٹنگ ہے"
    // - "مجھے 15 منٹ میں یاد دلاؤ نماز پڑھنی ہے"
    static const QRegularExpression urduRemindRe(
        u"^(?:(?:mujhe|mujh\\s+ko|مجھے)\\s+)?"
        u"(?<when>.+?)\\s+(?:baad|bad|mein|par|pe|بعد|میں|پر)\\s+"
        u"(?:(?:mujhe|mujh\\s+ko|مجھے)\\s+)?"
        u"(?:yaad\\s+(?:dilana|dilao|dila\\s+dena|karana|karao)|یاد\\s+(?:دلانا|دلاؤ|دلا\\s+دینا|کرانا))"
        u"(?:\\s+(?:ke|keh|کہ))?\\s+(?<what>.+)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduRemindRe.match(orig); m.hasMatch()) {
        const QString whenPart = m.captured(u"when"_s).trimmed();
        const QString what = trimQuotesAndPunct(m.captured(u"what"_s));
        if (!what.isEmpty()) {
            if (const Result<int> sec = ProactiveEngine::parseDurationSeconds(whenPart)) {
                return IntentMatch{
                    .toolName = u"add_reminder"_s,
                    .arguments = QJsonObject{{u"text"_s, what}, {u"in_seconds"_s, sec.value()}},
                    .verbatimPayload = true,
                };
            }
            if (ProactiveEngine::parseWhenMs(whenPart, nowMs).isOk()) {
                return IntentMatch{
                    .toolName = u"add_reminder"_s,
                    .arguments = QJsonObject{{u"text"_s, what}, {u"when"_s, whenPart}},
                    .verbatimPayload = true,
                };
            }
        }
    }

    // Clock-time Urdu reminder without "par/mein": "5 baje yaad dilana standup call" / "کل 9 بجے یاد دلانا میٹنگ"
    static const QRegularExpression urduClockRemindRe(
        u"^(?:(?:mujhe|مجھے)\\s+)?(?<when>(?:(?:kal|کل)\\s+)?\\d{1,2}(?::\\d{2})?\\s*(?:am|pm|baje|bjay|بجے))\\s+"
        u"(?:(?:mujhe|مجھے)\\s+)?(?:yaad\\s+(?:dilana|dilao|dila\\s+dena)|یاد\\s+(?:دلانا|دلاؤ))\\s+"
        u"(?:(?:ke|keh|کہ)\\s+)?(?<what>.+)$"_s,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (const QRegularExpressionMatch m = urduClockRemindRe.match(orig); m.hasMatch()) {
        const QString whenPart = m.captured(u"when"_s).trimmed();
        const QString what = trimQuotesAndPunct(m.captured(u"what"_s));
        if (!what.isEmpty() && ProactiveEngine::parseWhenMs(whenPart, nowMs).isOk()) {
            return IntentMatch{
                .toolName = u"add_reminder"_s,
                .arguments = QJsonObject{{u"text"_s, what}, {u"when"_s, whenPart}},
                .verbatimPayload = true,
            };
        }
    }

    return std::nullopt;
}

} // namespace nexa
