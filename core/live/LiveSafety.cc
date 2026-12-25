#include "core/live/LiveSafety.h"

#include "core/policy/PolicyEngine.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>

#include <array>
#include <utility>
#include <vector>

using namespace Qt::StringLiterals;

namespace nexa {

namespace {

struct KeywordPattern {
    const char16_t *pattern;
    const char16_t *reason;
};

// Sensitive / irreversible UI actions and text targets that always require explicit HUD approval.
constexpr std::array kSensitiveUiPatterns{
    KeywordPattern{u"\\b(?:purchase|buy\\s+now|place\\s+order|submit\\s+order|confirm\\s+order|checkout|pay(?:\\s+now|\\s+bill)?|make\\s+payment|confirm\\s+payment|complete\\s+payment|confirm\\s+transfer|wire\\s+transfer|send\\s+money|authorize\\s+payment|charge\\s+card)\\b",
                   u"triggers a financial or payment action"},
    KeywordPattern{u"\\b(?:delete(?:d|s)?|delete\\s+all|delete\\s+account|permanently\\s+remove|remove\\s+permanently|empty\\s+trash|erase|wipe|destroy|factory\\s+reset|format\\s+drive|uninstall|drop\\s+table|purge)\\b",
                   u"performs a destructive or delete action"},
    KeywordPattern{u"\\b(?:send(?:\\s+email|\\s+message|\\s+now)?|reply\\s+all|post\\s+publicly|publish|share\\s+publicly|submit\\s+form|submit\\s+application)\\b",
                   u"sends or publishes external content"},
    KeywordPattern{u"\\b(?:change\\s+password|reset\\s+password|disable\\s+2fa|revoke\\s+access|transfer\\s+ownership|grant\\s+admin)\\b",
                   u"changes account security or ownership"},
};

// Shell commands that attempt privilege escalation or delete files outside destructiveReason's -rf patterns.
constexpr std::array kSensitiveShellPatterns{
    KeywordPattern{u"^\\s*(?:sudo|pkexec|doas|runas)\\b", u"attempts elevated privileges"},
    KeywordPattern{u"\\b(?:rm|unlink|shred|rmdir)\\s+", u"deletes files via shell"},
    KeywordPattern{u"\\b(?:del|erase|rd|Remove-Item)\\s+", u"deletes files via shell"},
    KeywordPattern{u"\\bgit\\s+push\\b", u"pushes changes to a remote repository"},
    KeywordPattern{u"\\bcurl\\b.*(?:-X|--request)\\s*(?:POST|PUT|PATCH|DELETE)\\b",
                   u"sends a mutating network request"},
};

// Dangerous system key chords.
constexpr std::array kSensitiveKeyPatterns{
    KeywordPattern{u"\\bctrl\\s*\\+\\s*alt\\s*\\+\\s*(?:del|delete|backspace)\\b", u"sends a critical system key chord"},
};

// Sensitive file paths that should never be silently overwritten in Live Mode.
constexpr std::array kSensitivePathTokens{
    u"/.ssh/", u"/.gnupg/", u"/.aws/", u"/.config/", u"/etc/", u"/usr/", u"/bin/", u"/sbin/", u"/boot/",
    u"\\.ssh\\", u"\\.gnupg\\", u"\\.aws\\", u"\\windows\\", u"\\system32\\", u"\\program files",
    u".bashrc", u".zshrc", u".profile", u".bash_profile", u".env", u"id_rsa", u"id_ed25519",
    u"authorized_keys", u"credentials", u"config.json",
};

std::vector<std::pair<QRegularExpression, QString>> compilePatterns(const KeywordPattern *items, size_t count) {
    std::vector<std::pair<QRegularExpression, QString>> out;
    out.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        QRegularExpression re(QString::fromUtf16(items[i].pattern), QRegularExpression::CaseInsensitiveOption);
        re.optimize();
        out.emplace_back(std::move(re), QString::fromUtf16(items[i].reason));
    }
    return out;
}

QString matchUiSensitive(const QString &text) {
    if (text.trimmed().isEmpty()) return {};
    if (const QString destructive = PolicyEngine::destructiveReason(text); !destructive.isEmpty()) {
        return destructive;
    }
    static const auto patterns = compilePatterns(kSensitiveUiPatterns.data(), kSensitiveUiPatterns.size());
    for (const auto &[re, reason] : patterns) {
        if (re.match(text).hasMatch()) return reason;
    }
    return {};
}

QString matchKeySensitive(const QString &keys) {
    if (keys.trimmed().isEmpty()) return {};
    static const auto patterns = compilePatterns(kSensitiveKeyPatterns.data(), kSensitiveKeyPatterns.size());
    for (const auto &[re, reason] : patterns) {
        if (re.match(keys).hasMatch()) return reason;
    }
    return {};
}

QString matchShellSensitive(const QString &command) {
    if (command.trimmed().isEmpty()) return {};
    if (const QString destructive = PolicyEngine::destructiveReason(command); !destructive.isEmpty()) {
        return destructive;
    }
    static const auto patterns = compilePatterns(kSensitiveShellPatterns.data(), kSensitiveShellPatterns.size());
    for (const auto &[re, reason] : patterns) {
        if (re.match(command).hasMatch()) return reason;
    }
    return {};
}

QString extractCommand(const QJsonObject &arguments) {
    const QJsonValue cmd = arguments.value(u"command"_s);
    if (cmd.isString()) return cmd.toString();
    QStringList parts;
    for (const QJsonValue &part : arguments.value(u"argv"_s).toArray()) {
        parts.append(part.toString());
    }
    return parts.join(u' ');
}

QString extractKeysValue(const QJsonValue &value) {
    if (value.isString()) return value.toString();
    if (value.isArray()) {
        QStringList parts;
        for (const QJsonValue &entry : value.toArray()) {
            const QString s = entry.toString().trimmed();
            if (!s.isEmpty()) parts.append(s);
        }
        return parts.join(u'+');
    }
    return {};
}

bool isSafeTempWritePath(const QString &rawPath) {
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) return false;
    QString normalized = trimmed;
    normalized.replace(u'\\', u'/');
    if (normalized.contains(u"../"_s) || normalized.endsWith(u"/.."_s) || normalized == u".."_s) {
        return false;
    }
    const QString lower = normalized.toLower();
    for (const char16_t *token : kSensitivePathTokens) {
        if (lower.contains(QString::fromUtf16(token), Qt::CaseInsensitive)) return false;
    }
    if (normalized.startsWith(u"/tmp/"_s)) return true;
    QString sysTemp = QDir::cleanPath(QDir::tempPath());
    sysTemp.replace(u'\\', u'/');
    if (!sysTemp.isEmpty() && !sysTemp.endsWith(u'/')) sysTemp += u'/';
    if (!sysTemp.isEmpty() && normalized.startsWith(sysTemp, Qt::CaseInsensitive)) return true;
    return false;
}

bool isReadOnlyMcpToolName(const QString &toolName) {
    // MCP tool names follow `mcp_<server>_<tool>`. Inspect the `<tool>` suffix for obvious read-only prefixes.
    const qsizetype firstSep = toolName.indexOf(u'_', 4);
    const QString action = (firstSep > 0 ? toolName.mid(firstSep + 1) : toolName.mid(4)).toLower();
    static const QStringList kReadPrefixes{
        u"get_"_s, u"list_"_s, u"read_"_s, u"search_"_s, u"query_"_s, u"find_"_s,
        u"describe_"_s, u"show_"_s, u"whoami"_s, u"status"_s, u"info"_s,
    };
    for (const QString &prefix : kReadPrefixes) {
        if (action.startsWith(prefix)) return true;
    }
    return false;
}

void collectGuiTexts(const QJsonObject &obj, QStringList &texts, QStringList &keys) {
    static const QStringList kTextKeys{
        u"text"_s, u"label"_s, u"element"_s, u"name"_s, u"target"_s, u"selector"_s,
        u"value"_s, u"description"_s, u"reason"_s, u"title"_s, u"button_label"_s,
    };
    for (const QString &key : kTextKeys) {
        const QJsonValue val = obj.value(key);
        if (val.isString()) {
            const QString s = val.toString().trimmed();
            if (!s.isEmpty()) texts.append(s);
        }
    }
    if (obj.contains(u"keys"_s)) {
        const QString chord = extractKeysValue(obj.value(u"keys"_s));
        if (!chord.isEmpty()) keys.append(chord);
    }
    if (obj.contains(u"key"_s)) {
        const QString chord = extractKeysValue(obj.value(u"key"_s));
        if (!chord.isEmpty()) keys.append(chord);
    }
}

bool isActingGuiOrInputTool(const QString &name) {
    static const QSet<QString> kActing{
        u"screen_act"_s,
        u"screen_click"_s,
        u"screen_type"_s,
        u"type_text"_s,
        u"press_keys"_s,
        u"mouse_click"_s,
        u"browser_click"_s,
        u"browser_type"_s,
        u"browser_fill_form"_s,
        u"browser_press_key"_s,
        u"android_tap"_s,
        u"android_type"_s,
    };
    return kActing.contains(name);
}

void setReason(QString *reasonOut, const QString &reason) {
    if (reasonOut) *reasonOut = reason;
}

QString pythonLikeToJson(const QString &input) {
    QString out;
    out.reserve(input.size() + 16);
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;
    for (const QChar ch : input) {
        if (escaped) {
            out.append(ch);
            escaped = false;
            continue;
        }
        if (ch == u'\\' && (inSingle || inDouble)) {
            out.append(ch);
            escaped = true;
            continue;
        }
        if (ch == u'"' && !inSingle) {
            inDouble = !inDouble;
            out.append(ch);
            continue;
        }
        if (ch == u'\'' && !inDouble) {
            inSingle = !inSingle;
            out.append(u'"');
            continue;
        }
        if (ch == u'"' && inSingle) {
            out.append(u"\\\""_s);
            continue;
        }
        out.append(ch);
    }
    return out;
}

QJsonArray extractArrayValue(const QJsonValue &raw) {
    if (raw.isArray()) return raw.toArray();
    if (!raw.isString()) return {};
    const QString text = raw.toString().trimmed();
    if (!text.startsWith(u'[')) return {};
    QJsonParseError err{};
    QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray()) return doc.array();
    doc = QJsonDocument::fromJson(pythonLikeToJson(text).toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isArray()) return doc.array();
    return {};
}

} // namespace

bool LiveSafety::isGuiNavigationTool(const QString &toolName) {
    static const QSet<QString> kTools{
        u"screen_act"_s,
        u"screen_click"_s,
        u"screen_type"_s,
        u"screen_snapshot"_s,
        u"screen_read"_s,
        u"screen_wait_for"_s,
        u"mouse_move"_s,
        u"mouse_move_abs"_s,
        u"mouse_click"_s,
        u"mouse_scroll"_s,
        u"type_text"_s,
        u"press_keys"_s,
        u"take_screenshot"_s,
        u"open_app"_s,
        u"overlay_annotate"_s,
        u"overlay_clear"_s,
        u"browser_navigate"_s,
        u"browser_navigate_back"_s,
        u"browser_snapshot"_s,
        u"browser_click"_s,
        u"browser_type"_s,
        u"browser_hover"_s,
        u"browser_select_option"_s,
        u"browser_press_key"_s,
        u"browser_drag"_s,
        u"browser_tabs"_s,
        u"browser_wait_for"_s,
        u"browser_find"_s,
        u"browser_take_screenshot"_s,
    };
    return kTools.contains(toolName);
}

bool LiveSafety::looksSensitiveTextOrAction(const QString &toolName, const QJsonObject &arguments,
                                            QString *reasonOut) {
    const QString name = toolName.trimmed().toLower();

    // 1. Always-sensitive tools (elevated, destructive, outbound comms, file upload, code eval).
    if (name == u"run_root_command"_s) {
        setReason(reasonOut, u"runs an elevated administrator/root command"_s);
        return true;
    }
    if (name == u"delete_file"_s || name == u"remove_file"_s || name == u"rm_file"_s || name == u"unlink_file"_s) {
        setReason(reasonOut, u"deletes a file on your PC"_s);
        return true;
    }
    if (name == u"send_email"_s || name == u"email_send"_s || name == u"send_message"_s
        || name == u"post_message"_s || name == u"publish_post"_s || name == u"send_sms"_s
        || name == u"android_sms_send"_s || name == u"android_send_sms"_s) {
        setReason(reasonOut, u"sends an external email or message"_s);
        return true;
    }
    if (name == u"android_call"_s) {
        setReason(reasonOut, u"places a phone call"_s);
        return true;
    }
    if (name == u"android_install_apk"_s) {
        setReason(reasonOut, u"installs an application on your phone"_s);
        return true;
    }
    if (name == u"browser_file_upload"_s || name == u"browser_drop"_s) {
        setReason(reasonOut, u"uploads local files to a website"_s);
        return true;
    }
    if (name == u"browser_evaluate"_s) {
        setReason(reasonOut, u"runs custom JavaScript in your browser"_s);
        return true;
    }
    if (name == u"save_skill"_s) {
        setReason(reasonOut, u"saves persistent agent instructions"_s);
        return true;
    }

    // 2. Shell commands: check destructive and file-deletion patterns.
    if (name == u"run_command"_s || name == u"run_powershell"_s || name == u"run_cmd"_s) {
        const QString cmd = extractCommand(arguments);
        if (const QString reason = matchShellSensitive(cmd); !reason.isEmpty()) {
            setReason(reasonOut, reason);
            return true;
        }
        return false;
    }

    // 3. File writes outside safe temporary paths.
    if (name == u"write_file"_s) {
        const QString path = arguments.value(u"path"_s).toString().trimmed();
        if (!isSafeTempWritePath(path)) {
            setReason(reasonOut, u"writes or overwrites a file outside safe temporary paths"_s);
            return true;
        }
        return false;
    }

    // 4. External MCP tools: flag write/mutating names (read-only names fall through).
    if (name.startsWith(u"mcp_"_s)) {
        if (!isReadOnlyMcpToolName(name)) {
            setReason(reasonOut, u"calls an external MCP write tool"_s);
            return true;
        }
        return false;
    }

    // 5. Acting GUI / typing / browser interaction tools: inspect labels, text, keys, and batched steps.
    // Visual overlay annotations and read-only lookups (overlay_annotate, screen_snapshot, screen_wait_for)
    // do not click or type anything, so their labels are not flagged.
    if (!isActingGuiOrInputTool(name)) return false;

    QStringList texts;
    QStringList chords;
    collectGuiTexts(arguments, texts, chords);

    if (name == u"screen_act"_s) {
        // Parse both JSON arrays and stringified JSON/Python arrays (matching FastActionTools) so
        // string-encoded action batches can never bypass Smart Live Safeguards.
        const QJsonArray actions = extractArrayValue(arguments.value(u"actions"_s));
        for (const QJsonValue &entry : actions) {
            if (!entry.isObject()) continue;
            const QJsonObject stepObj = entry.toObject();
            collectGuiTexts(stepObj, texts, chords);
            // Also inspect every target inside op="multi_click" so sensitive button labels can never bypass safeguards.
            for (const QJsonValue &targetVal : extractArrayValue(stepObj.value(u"targets"_s))) {
                if (targetVal.isObject()) collectGuiTexts(targetVal.toObject(), texts, chords);
            }
        }
    }

    if (name == u"browser_fill_form"_s) {
        const QJsonArray fields = extractArrayValue(arguments.value(u"fields"_s));
        for (const QJsonValue &entry : fields) {
            if (!entry.isObject()) continue;
            collectGuiTexts(entry.toObject(), texts, chords);
        }
    }

    for (const QString &chord : chords) {
        if (const QString reason = matchKeySensitive(chord); !reason.isEmpty()) {
            setReason(reasonOut, reason);
            return true;
        }
    }
    for (const QString &text : texts) {
        if (const QString reason = matchUiSensitive(text); !reason.isEmpty()) {
            setReason(reasonOut, reason);
            return true;
        }
    }

    return false;
}

LiveSafetyAssessment LiveSafety::classify(const ToolSpec &spec, const QJsonObject &arguments) {
    // 1. Explicit sensitive/irreversible detection always wins.
    QString sensitiveReason;
    if (looksSensitiveTextOrAction(spec.name, arguments, &sensitiveReason)) {
        return LiveSafetyAssessment{
            .allowedWithoutPrompt = false,
            .sensitive = true,
            .reason = sensitiveReason,
        };
    }

    // 2. Non-mutating, non-privileged read-only tools are always safe.
    if (!spec.mutating && !spec.privileged) {
        return LiveSafetyAssessment{
            .allowedWithoutPrompt = true,
            .sensitive = false,
            .reason = {},
        };
    }

    // 3. Any mutating or privileged MCP tool requires confirmation.
    if (spec.name.startsWith(u"mcp_"_s, Qt::CaseInsensitive)) {
        return LiveSafetyAssessment{
            .allowedWithoutPrompt = false,
            .sensitive = true,
            .reason = spec.risk.isEmpty() ? u"calls an external MCP write tool"_s : spec.risk,
        };
    }

    // 4. Supervised local GUI navigation tools (already cleared of sensitive targets/text above) run freely.
    if (isGuiNavigationTool(spec.name)) {
        return LiveSafetyAssessment{
            .allowedWithoutPrompt = true,
            .sensitive = false,
            .reason = {},
        };
    }

    // 5. Remaining privileged tools require explicit HUD approval.
    if (spec.privileged) {
        return LiveSafetyAssessment{
            .allowedWithoutPrompt = false,
            .sensitive = true,
            .reason = spec.risk.isEmpty() ? u"requires approval in Live Mode"_s : spec.risk,
        };
    }

    // 6. Non-privileged, non-sensitive mutating tools (e.g., set_volume, safe run_command, safe /tmp write).
    return LiveSafetyAssessment{
        .allowedWithoutPrompt = true,
        .sensitive = false,
        .reason = {},
    };
}

} // namespace nexa
