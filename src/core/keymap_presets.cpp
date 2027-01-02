#include "quesail/keymap_presets.hpp"

#include <QHash>
#include <QJsonArray>
#include <QJsonValue>

namespace quesail {
namespace {

struct PresetActionSpec {
    const char *actionId;
    const char *actionLabel;
    const char *category;
    const char *seqDefault;
    const char *seqDataGrip;
    const char *seqVSCode;
    const char *seqNavicat;
    const char *seqEmacs;
    const char *seqDBeaver;
};

constexpr PresetActionSpec kCoreActions[] = {
    {"runQuery", "运行查询", "查询执行", "Ctrl+Return", "Ctrl+Return", "Ctrl+Shift+E", "Ctrl+R", "Ctrl+Return", "Alt+X"},
    {"runStatement", "运行当前语句", "查询执行", "Ctrl+Shift+Return", "F9", "F5", "Ctrl+Shift+R", "Ctrl+Shift+Return", "Ctrl+Return"},
    {"stopQuery", "停止查询", "查询执行", "Ctrl+.", "Ctrl+F2", "Shift+F5", "Ctrl+.", "Ctrl+G", "Ctrl+."},
    {"formatSql", "格式化 SQL", "SQL 编辑", "Ctrl+Shift+F", "Ctrl+Alt+L", "Shift+Alt+F", "Ctrl+Shift+F", "Alt+Q", "Ctrl+Shift+F"},
    {"explainSql", "执行计划", "查询分析", "Ctrl+E", "Ctrl+Shift+E", "Ctrl+Alt+E", "Ctrl+E", "Ctrl+Alt+E", "Ctrl+Shift+E"},
    {"findSql", "查找", "SQL 编辑", "Ctrl+F", "Ctrl+F", "Ctrl+F", "Ctrl+F", "Ctrl+Shift+F", "Ctrl+F"},
    {"replaceSql", "替换", "SQL 编辑", "Ctrl+H", "Ctrl+R", "Ctrl+H", "Ctrl+H", "Ctrl+Alt+R", "Ctrl+H"},
    {"foldBlock", "折叠代码块", "代码折叠", "Ctrl+[", "Ctrl+-", "Ctrl+Shift+[", "Ctrl+[", "Ctrl+[", "Ctrl+["},
    {"unfoldAll", "展开全部折叠", "代码折叠", "Ctrl+Shift+]", "Ctrl+Shift+=", "Ctrl+Shift+]", "Ctrl+Shift+]", "Ctrl+Shift+]", "Ctrl+Shift+]"},
    {"newQuery", "新建查询", "工作区", "Ctrl+N", "Ctrl+N", "Ctrl+N", "Ctrl+N", "Ctrl+Shift+N", "Ctrl+N"},
    {"saveFile", "保存脚本", "工作区", "Ctrl+S", "Ctrl+S", "Ctrl+S", "Ctrl+S", "Ctrl+S", "Ctrl+S"},
    {"toggleAi", "切换 AI 助手", "AI 与工具", "Ctrl+Shift+A", "Alt+Shift+A", "Ctrl+I", "Ctrl+Shift+I", "Ctrl+Shift+A", "Ctrl+Shift+A"},
    {"manualComplete", "触发代码补全", "SQL 编辑", "F6", "Ctrl+Space", "Ctrl+Space", "F6", "Alt+/", "Ctrl+Space"},
    {"openObject", "打开对象定义", "SQL 编辑", "F4", "F4", "F12", "F4", "Alt+.", "F4"},
    {"lockWorkspace", "锁定工作区", "工作区", "Ctrl+Alt+L", "Ctrl+Shift+Alt+L", "Ctrl+Alt+L", "Ctrl+Alt+L", "Ctrl+Alt+L", "Ctrl+Alt+L"},
    {"switchProject", "切换连接项目", "导航", "Ctrl+Shift+P", "Ctrl+Shift+P", "Ctrl+Shift+P", "Ctrl+Shift+P", "Ctrl+Shift+P", "Ctrl+Shift+P"},
};

QString canonicalKeyToken(const QString &rawKey) {
    const QString trimmed = rawKey.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (trimmed.size() == 1) {
        const QChar ch = trimmed.at(0);
        return ch.isLetter() ? QString(ch.toUpper()) : trimmed;
    }

    const QString lower = trimmed.toLower();
    if (lower.startsWith(QLatin1Char('f')) && lower.size() <= 3) {
        bool ok = false;
        const int num = lower.mid(1).toInt(&ok);
        if (ok && num >= 1 && num <= 35)
            return QStringLiteral("F%1").arg(num);
    }

    struct NamedKey {
        const char *alias;
        const char *canonical;
    };
    static constexpr NamedKey kNamedKeys[] = {
        {"return", "Return"},     {"enter", "Enter"},       {"esc", "Esc"},         {"escape", "Esc"},
        {"space", "Space"},       {"tab", "Tab"},           {"backtab", "Backtab"}, {"backspace", "Backspace"},
        {"del", "Del"},           {"delete", "Del"},        {"ins", "Ins"},         {"insert", "Ins"},
        {"home", "Home"},         {"end", "End"},           {"pgup", "PgUp"},       {"pageup", "PgUp"},
        {"pgdown", "PgDown"},     {"pagedown", "PgDown"},   {"up", "Up"},           {"down", "Down"},
        {"left", "Left"},         {"right", "Right"},       {"plus", "+"},          {"minus", "-"},
        {"pause", "Pause"},       {"print", "Print"},
    };
    for (const auto &nk : kNamedKeys) {
        if (lower == QLatin1String(nk.alias))
            return QString::fromLatin1(nk.canonical);
    }
    return trimmed;
}

QString normalizeChord(const QString &rawChord) {
    const QString chord = rawChord.trimmed();
    if (chord.isEmpty())
        return {};

    QStringList rawParts;
    if (chord == QLatin1String("+")) {
        rawParts << QStringLiteral("+");
    } else if (chord.endsWith(QLatin1String("++"))) {
        rawParts = chord.left(chord.size() - 2).split(QLatin1Char('+'), Qt::SkipEmptyParts);
        rawParts << QStringLiteral("+");
    } else {
        rawParts = chord.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    }

    bool hasCtrl = false;
    bool hasAlt = false;
    bool hasShift = false;
    bool hasMeta = false;
    QString keyToken;

    for (const QString &part : rawParts) {
        const QString tok = part.trimmed();
        if (tok.isEmpty())
            continue;
        const QString lower = tok.toLower();
        if (lower == QLatin1String("ctrl") || lower == QLatin1String("control")) {
            hasCtrl = true;
        } else if (lower == QLatin1String("alt") || lower == QLatin1String("option")) {
            hasAlt = true;
        } else if (lower == QLatin1String("shift")) {
            hasShift = true;
        } else if (lower == QLatin1String("meta") || lower == QLatin1String("super")) {
            hasMeta = true;
        } else {
            keyToken = canonicalKeyToken(tok);
        }
    }

    if (keyToken.isEmpty())
        return {};

    QStringList out;
    if (hasCtrl)
        out << QStringLiteral("Ctrl");
    if (hasAlt)
        out << QStringLiteral("Alt");
    if (hasShift)
        out << QStringLiteral("Shift");
    if (hasMeta)
        out << QStringLiteral("Meta");
    out << keyToken;
    return out.join(QLatin1Char('+'));
}

QString normalizeShortcutSequence(const QString &sequence) {
    const QString trimmed = sequence.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QStringList chords = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList normalized;
    for (const QString &ch : chords) {
        const QString norm = normalizeChord(ch);
        if (!norm.isEmpty())
            normalized << norm;
    }
    return normalized.join(QStringLiteral(", "));
}

} // namespace

QString keymapPresetKey(KeymapPreset preset) {
    switch (preset) {
    case KeymapPreset::Default: return QStringLiteral("default");
    case KeymapPreset::DataGrip: return QStringLiteral("datagrip");
    case KeymapPreset::VSCode: return QStringLiteral("vscode");
    case KeymapPreset::Navicat: return QStringLiteral("navicat");
    case KeymapPreset::Emacs: return QStringLiteral("emacs");
    case KeymapPreset::DBeaver: return QStringLiteral("dbeaver");
    case KeymapPreset::Custom: return QStringLiteral("custom");
    }
    return QStringLiteral("default");
}

KeymapPreset keymapPresetFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("datagrip"))
        return KeymapPreset::DataGrip;
    if (lower == QLatin1String("vscode") || lower == QLatin1String("vs_code") || lower == QLatin1String("vs-code"))
        return KeymapPreset::VSCode;
    if (lower == QLatin1String("navicat"))
        return KeymapPreset::Navicat;
    if (lower == QLatin1String("emacs"))
        return KeymapPreset::Emacs;
    if (lower == QLatin1String("dbeaver"))
        return KeymapPreset::DBeaver;
    if (lower == QLatin1String("custom"))
        return KeymapPreset::Custom;
    return KeymapPreset::Default;
}

QString keymapPresetLabel(KeymapPreset preset) {
    switch (preset) {
    case KeymapPreset::Default: return QStringLiteral("Quesail 默认");
    case KeymapPreset::DataGrip: return QStringLiteral("DataGrip");
    case KeymapPreset::VSCode: return QStringLiteral("VS Code");
    case KeymapPreset::Navicat: return QStringLiteral("Navicat");
    case KeymapPreset::Emacs: return QStringLiteral("Emacs");
    case KeymapPreset::DBeaver: return QStringLiteral("DBeaver");
    case KeymapPreset::Custom: return QStringLiteral("自定义");
    }
    return QStringLiteral("Quesail 默认");
}

KeymapProfile builtinKeymapProfile(KeymapPreset preset) {
    KeymapProfile profile;
    profile.preset = preset;
    profile.bindings.reserve(static_cast<int>(sizeof(kCoreActions) / sizeof(kCoreActions[0])));

    for (const auto &spec : kCoreActions) {
        ShortcutBinding binding;
        binding.actionId = QString::fromUtf8(spec.actionId);
        binding.actionLabel = QString::fromUtf8(spec.actionLabel);
        binding.category = QString::fromUtf8(spec.category);

        const char *seq = spec.seqDefault;
        switch (preset) {
        case KeymapPreset::DataGrip: seq = spec.seqDataGrip; break;
        case KeymapPreset::VSCode: seq = spec.seqVSCode; break;
        case KeymapPreset::Navicat: seq = spec.seqNavicat; break;
        case KeymapPreset::Emacs: seq = spec.seqEmacs; break;
        case KeymapPreset::DBeaver: seq = spec.seqDBeaver; break;
        case KeymapPreset::Default:
        case KeymapPreset::Custom:
            seq = spec.seqDefault;
            break;
        }
        binding.sequence = QString::fromUtf8(seq);
        profile.bindings.append(std::move(binding));
    }
    return profile;
}

QVector<QPair<QString, QStringList>> findShortcutConflicts(const KeymapProfile &profile) {
    QVector<QString> order;
    QHash<QString, QStringList> grouped;

    for (const auto &binding : profile.bindings) {
        const QString normalized = normalizeShortcutSequence(binding.sequence);
        if (normalized.isEmpty())
            continue;
        if (!grouped.contains(normalized))
            order.append(normalized);
        grouped[normalized].append(binding.actionId);
    }

    QVector<QPair<QString, QStringList>> conflicts;
    for (const QString &seq : order) {
        const QStringList &actions = grouped.value(seq);
        if (actions.size() > 1)
            conflicts.append(qMakePair(seq, actions));
    }
    return conflicts;
}

QJsonObject keymapProfileToJson(const KeymapProfile &profile) {
    QJsonObject obj;
    obj.insert(QStringLiteral("version"), 1);
    obj.insert(QStringLiteral("preset"), keymapPresetKey(profile.preset));

    QJsonArray array;
    for (const auto &binding : profile.bindings) {
        QJsonObject item;
        item.insert(QStringLiteral("actionId"), binding.actionId);
        item.insert(QStringLiteral("actionLabel"), binding.actionLabel);
        item.insert(QStringLiteral("category"), binding.category);
        item.insert(QStringLiteral("sequence"), binding.sequence);
        array.append(item);
    }
    obj.insert(QStringLiteral("bindings"), array);
    return obj;
}

KeymapProfile keymapProfileFromJson(const QJsonObject &obj) {
    const KeymapPreset preset = keymapPresetFromKey(obj.value(QStringLiteral("preset")).toString());
    KeymapProfile profile = builtinKeymapProfile(preset == KeymapPreset::Custom ? KeymapPreset::Default : preset);
    profile.preset = preset;

    const QJsonValue bindingsVal = obj.value(QStringLiteral("bindings"));
    if (!bindingsVal.isArray())
        return profile;

    QHash<QString, int> indexById;
    for (int i = 0; i < profile.bindings.size(); ++i)
        indexById.insert(profile.bindings.at(i).actionId, i);

    const QJsonArray array = bindingsVal.toArray();
    for (const QJsonValue &entryVal : array) {
        if (!entryVal.isObject())
            continue;
        const QJsonObject entry = entryVal.toObject();
        const QString actionId = entry.value(QStringLiteral("actionId")).toString().trimmed();
        if (actionId.isEmpty())
            continue;

        const QString label = entry.value(QStringLiteral("actionLabel")).toString();
        const QString category = entry.value(QStringLiteral("category")).toString();
        const bool hasSequence = entry.contains(QStringLiteral("sequence"));
        const QString seq = entry.value(QStringLiteral("sequence")).toString().trimmed();

        const auto existing = indexById.constFind(actionId);
        if (existing != indexById.cend()) {
            ShortcutBinding &target = profile.bindings[*existing];
            if (!label.isEmpty())
                target.actionLabel = label;
            if (!category.isEmpty())
                target.category = category;
            if (hasSequence)
                target.sequence = seq;
        } else {
            ShortcutBinding added;
            added.actionId = actionId;
            added.actionLabel = label.isEmpty() ? actionId : label;
            added.category = category.isEmpty() ? QStringLiteral("其他") : category;
            added.sequence = seq;
            indexById.insert(actionId, profile.bindings.size());
            profile.bindings.append(std::move(added));
        }
    }

    return profile;
}

VimKeyOutcome applyVimNormalKey(const QString &text,
                                int cursorPos,
                                VimMode currentMode,
                                const QString &keyText,
                                bool escapePressed) {
    VimKeyOutcome out;
    const int n = text.size();
    const int pos = qBound(0, cursorPos, n);
    out.newText = text;
    out.newCursorPos = pos;
    out.nextMode = currentMode;

    if (escapePressed) {
        out.handled = true;
        out.nextMode = VimMode::Normal;
        if (currentMode == VimMode::Insert && pos > 0 && text.at(pos - 1) != QLatin1Char('\n'))
            out.newCursorPos = pos - 1;
        return out;
    }

    if (currentMode == VimMode::Insert)
        return out;

    int lineStart = pos;
    while (lineStart > 0 && text.at(lineStart - 1) != QLatin1Char('\n'))
        --lineStart;
    int lineEnd = pos;
    while (lineEnd < n && text.at(lineEnd) != QLatin1Char('\n'))
        ++lineEnd;

    if (currentMode == VimMode::PendingReplace) {
        out.handled = true;
        out.nextMode = VimMode::Normal;
        if (keyText.size() == 1 && !keyText.at(0).isNull() &&
            keyText.at(0) != QLatin1Char('\r') && keyText.at(0) != QLatin1Char('\n')) {
            if (pos < n && out.newText.at(pos) != QLatin1Char('\n'))
                out.newText[pos] = keyText.at(0);
        }
        return out;
    }

    if (keyText == QLatin1String("i")) {
        out.handled = true;
        out.nextMode = VimMode::Insert;
    } else if (keyText == QLatin1String("a")) {
        out.handled = true;
        out.nextMode = VimMode::Insert;
        out.newCursorPos = (pos < lineEnd) ? (pos + 1) : pos;
    } else if (keyText == QLatin1String("h")) {
        out.handled = true;
        out.newCursorPos = (pos > lineStart) ? (pos - 1) : pos;
    } else if (keyText == QLatin1String("l")) {
        out.handled = true;
        out.newCursorPos = (pos + 1 < lineEnd) ? (pos + 1) : pos;
    } else if (keyText == QLatin1String("0")) {
        out.handled = true;
        out.newCursorPos = lineStart;
    } else if (keyText == QLatin1String("$")) {
        out.handled = true;
        out.newCursorPos = (lineEnd > lineStart) ? (lineEnd - 1) : lineStart;
    } else if (keyText == QLatin1String("x")) {
        out.handled = true;
        if (pos < lineEnd) {
            out.newText.remove(pos, 1);
            const int newLineEnd = lineEnd - 1;
            out.newCursorPos = (pos >= newLineEnd && newLineEnd > lineStart) ? (newLineEnd - 1) : pos;
        }
    } else if (keyText == QLatin1String("r")) {
        out.handled = true;
        out.nextMode = VimMode::PendingReplace;
    }
    return out;
}

ShortcutAssignmentResult assignShortcutResolvingConflict(KeymapProfile &profile,
                                                         const QString &actionId,
                                                         const QString &newSequence,
                                                         bool clearConflicts) {
    ShortcutAssignmentResult result;
    const QString id = actionId.trimmed();
    const QString seq = newSequence.trimmed();
    if (id.isEmpty())
        return result;

    int targetIdx = -1;
    for (int i = 0; i < profile.bindings.size(); ++i) {
        if (profile.bindings.at(i).actionId == id) {
            targetIdx = i;
            break;
        }
    }
    if (targetIdx < 0)
        return result;

    if (clearConflicts && !seq.isEmpty()) {
        for (int i = 0; i < profile.bindings.size(); ++i) {
            if (i == targetIdx)
                continue;
            if (QString::compare(profile.bindings.at(i).sequence.trimmed(), seq, Qt::CaseInsensitive) == 0) {
                result.clearedConflictingActions.append(profile.bindings.at(i).actionId);
                profile.bindings[i].sequence.clear();
            }
        }
    }

    profile.bindings[targetIdx].sequence = seq;
    result.updated = true;
    return result;
}

QString normalizeShortcutSequenceInput(const QString &rawSequence) {
    const QString trimmed = rawSequence.trimmed();
    if (trimmed.isEmpty())
        return {};

    const QStringList parts = trimmed.split(QLatin1Char('+'), Qt::SkipEmptyParts);
    QStringList mods;
    QString key;

    auto appendUniqueMod = [&](const QString &m) {
        if (!mods.contains(m))
            mods.append(m);
    };

    for (QString tok : parts) {
        tok = tok.trimmed();
        if (tok.isEmpty())
            continue;
        const QString low = tok.toLower();
        if (low == QLatin1String("ctrl") || low == QLatin1String("control"))
            appendUniqueMod(QStringLiteral("Ctrl"));
        else if (low == QLatin1String("alt") || low == QLatin1String("option"))
            appendUniqueMod(QStringLiteral("Alt"));
        else if (low == QLatin1String("shift"))
            appendUniqueMod(QStringLiteral("Shift"));
        else if (low == QLatin1String("meta") || low == QLatin1String("cmd") ||
                 low == QLatin1String("command") || low == QLatin1String("super"))
            appendUniqueMod(QStringLiteral("Meta"));
        else if (low == QLatin1String("tab"))
            key = QStringLiteral("Tab");
        else if (low == QLatin1String("enter") || low == QLatin1String("return"))
            key = QStringLiteral("Return");
        else if (low == QLatin1String("esc") || low == QLatin1String("escape"))
            key = QStringLiteral("Esc");
        else if (low == QLatin1String("space"))
            key = QStringLiteral("Space");
        else if (tok.size() == 1)
            key = tok.toUpper();
        else
            key = tok;
    }

    QStringList combined = mods;
    if (!key.isEmpty())
        combined.append(key);
    return combined.join(QLatin1Char('+'));
}

QString defaultCopyCellValueShortcut(bool macOs) {
    return macOs ? QStringLiteral("Meta+Shift+C") : QStringLiteral("Ctrl+Shift+C");
}

QString formatActionTooltipWithActiveShortcut(const QString &actionLabel,
                                              const KeymapProfile &activeProfile,
                                              const QString &actionId) {
    const QString label = actionLabel.trimmed();
    for (const ShortcutBinding &b : activeProfile.bindings) {
        if (b.actionId == actionId) {
            const QString seq = b.sequence.trimmed();
            if (!seq.isEmpty())
                return QStringLiteral("%1 (%2)").arg(label, seq);
            break;
        }
    }
    return label;
}

bool isAltGrPrintableConflictSequence(const QString &sequence) {
    const QString norm = normalizeShortcutSequenceInput(sequence);
    return norm == QLatin1String("Ctrl+Alt+7") ||
           norm == QLatin1String("Ctrl+Alt+8") ||
           norm == QLatin1String("Ctrl+Alt+9") ||
           norm == QLatin1String("Ctrl+Alt+0") ||
           norm == QLatin1String("Alt+7") ||
           norm == QLatin1String("Alt+8") ||
           norm == QLatin1String("Alt+9") ||
           norm == QLatin1String("Alt+0");
}

bool isAllowedCustomActionShortcut(const QString &sequence,
                                   bool allowCtrlEnter,
                                   bool allowEscape) {
    const QString norm = normalizeShortcutSequenceInput(sequence);
    if (norm.isEmpty() || isAltGrPrintableConflictSequence(norm))
        return false;
    if ((norm == QLatin1String("Ctrl+Enter") || norm == QLatin1String("Ctrl+Return")) && !allowCtrlEnter)
        return false;
    if ((norm == QLatin1String("Esc") || norm == QLatin1String("Escape")) && !allowEscape)
        return false;
    return true;
}

QHash<QString, QString> defaultDialogAndCopyShortcuts(bool macOs,
                                                      const QString &defaultCopyFormat) {
    const QString mod = macOs ? QStringLiteral("Meta") : QStringLiteral("Ctrl");
    const QString fmt = defaultCopyFormat.trimmed().isEmpty()
        ? QStringLiteral("tsv")
        : defaultCopyFormat.trimmed().toLower();
    QHash<QString, QString> map;
    map.insert(QStringLiteral("dialog.apply"), QStringLiteral("Ctrl+Return"));
    map.insert(QStringLiteral("dialog.close"), QStringLiteral("Esc"));
    map.insert(QStringLiteral("action.save"), mod + QStringLiteral("+S"));
    map.insert(QStringLiteral("action.find"), mod + QStringLiteral("+F"));
    map.insert(QStringLiteral("app.exit"), mod + QStringLiteral("+Q"));
    map.insert(QStringLiteral("copy.default"), mod + QStringLiteral("+C"));
    map.insert(QStringLiteral("copy.defaultFormat"), fmt);
    return map;
}

QStringList redoShortcutsForPreset(const QString &presetId, bool isMacOs) {
    Q_UNUSED(presetId);
    if (isMacOs)
        return {QStringLiteral("Cmd+Shift+Z"), QStringLiteral("Cmd+Y")};
    return {QStringLiteral("Ctrl+Shift+Z"), QStringLiteral("Ctrl+Y")};
}

bool unbindActionShortcut(QHash<QString, QString> &shortcutMap, const QString &actionId) {
    const QString key = actionId.trimmed();
    if (key.isEmpty() || !shortcutMap.contains(key))
        return false;
    shortcutMap.remove(key);
    return true;
}

bool shouldAllowGlobalShortcutInMode(const QString &sequence,
                                    bool vimNormalMode,
                                    bool inMapOrSecondaryPane) {
    Q_UNUSED(vimNormalMode);
    Q_UNUSED(inMapOrSecondaryPane);
    const QString seq = sequence.trimmed();
    if (seq.isEmpty())
        return false;
    return seq.contains(QLatin1String("Ctrl+"), Qt::CaseInsensitive) ||
           seq.contains(QLatin1String("Cmd+"), Qt::CaseInsensitive) ||
           seq.contains(QLatin1String("Meta+"), Qt::CaseInsensitive) ||
           seq.contains(QLatin1String("Alt+"), Qt::CaseInsensitive) ||
           seq.startsWith(QLatin1Char('F'), Qt::CaseInsensitive);
}

} // namespace quesail
