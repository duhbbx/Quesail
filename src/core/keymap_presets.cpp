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
};

constexpr PresetActionSpec kCoreActions[] = {
    {"runQuery", "运行查询", "查询执行", "Ctrl+Return", "Ctrl+Return", "Ctrl+Shift+E", "Ctrl+R", "Ctrl+Return"},
    {"runStatement", "运行当前语句", "查询执行", "Ctrl+Shift+Return", "F9", "F5", "Ctrl+Shift+R", "Ctrl+Shift+Return"},
    {"stopQuery", "停止查询", "查询执行", "Ctrl+.", "Ctrl+F2", "Shift+F5", "Ctrl+.", "Ctrl+G"},
    {"formatSql", "格式化 SQL", "SQL 编辑", "Ctrl+Shift+F", "Ctrl+Alt+L", "Shift+Alt+F", "Ctrl+Shift+F", "Alt+Q"},
    {"explainSql", "执行计划", "查询分析", "Ctrl+E", "Ctrl+Shift+E", "Ctrl+Alt+E", "Ctrl+E", "Ctrl+Alt+E"},
    {"findSql", "查找", "SQL 编辑", "Ctrl+F", "Ctrl+F", "Ctrl+F", "Ctrl+F", "Ctrl+Shift+F"},
    {"replaceSql", "替换", "SQL 编辑", "Ctrl+H", "Ctrl+R", "Ctrl+H", "Ctrl+H", "Ctrl+Alt+R"},
    {"foldBlock", "折叠代码块", "代码折叠", "Ctrl+[", "Ctrl+-", "Ctrl+Shift+[", "Ctrl+[", "Ctrl+["},
    {"unfoldAll", "展开全部折叠", "代码折叠", "Ctrl+Shift+]", "Ctrl+Shift+=", "Ctrl+Shift+]", "Ctrl+Shift+]", "Ctrl+Shift+]"},
    {"newQuery", "新建查询", "工作区", "Ctrl+N", "Ctrl+N", "Ctrl+N", "Ctrl+N", "Ctrl+Shift+N"},
    {"saveFile", "保存脚本", "工作区", "Ctrl+S", "Ctrl+S", "Ctrl+S", "Ctrl+S", "Ctrl+S"},
    {"toggleAi", "切换 AI 助手", "AI 与工具", "Ctrl+Shift+A", "Alt+Shift+A", "Ctrl+I", "Ctrl+Shift+I", "Ctrl+Shift+A"},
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

} // namespace quesail
