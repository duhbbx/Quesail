#include "ssh_terminal_themes.hpp"

#include "quesail/ui_theme.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextCursor>
#include <QTextLayout>
#include <algorithm>

namespace quesail::ui {
namespace {

SshSemanticRole parseSemanticRole(const QString &name) {
    const QString k = name.trimmed().toLower();
    if (k == QLatin1String("error"))
        return SshSemanticRole::Error;
    if (k == QLatin1String("warning") || k == QLatin1String("warn"))
        return SshSemanticRole::Warning;
    if (k == QLatin1String("debug"))
        return SshSemanticRole::Debug;
    if (k == QLatin1String("success"))
        return SshSemanticRole::Success;
    if (k == QLatin1String("timestamp"))
        return SshSemanticRole::Timestamp;
    if (k == QLatin1String("ipaddress") || k == QLatin1String("ip"))
        return SshSemanticRole::IpAddress;
    if (k == QLatin1String("code"))
        return SshSemanticRole::Code;
    if (k == QLatin1String("keyword"))
        return SshSemanticRole::Keyword;
    return SshSemanticRole::Info;
}

SshTerminalThemeSpec buildQuesailThemeFallback(bool dark) {
    const auto spec = quesail::themeSpecById(dark ? QStringLiteral("dark") : QStringLiteral("light"));
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    SshTerminalThemeSpec t;
    t.id = dark ? QStringLiteral("quesail-dark") : QStringLiteral("quesail-light");
    t.name = dark ? QStringLiteral("Quesail 深色") : QStringLiteral("Quesail 浅色");
    t.isDark = dark;
    t.background = ed.background;
    t.foreground = ed.foreground;
    t.cursor = c.accentText;
    t.selectionBg = ed.selectionBg;
    t.selectionFg = ed.selectionFg;
    t.ansiPalette = {
        c.textPrimary, c.danger, c.success, c.warning,
        c.accent, ed.identifierSchema, ed.functionName, c.border,
        c.textMuted, ed.errorText, ed.stringLiteral, ed.number,
        c.accentText, ed.identifierAlias, ed.variableName, c.bgSurface
    };
    t.semantic.error = ed.errorText;
    t.semantic.warning = c.warning;
    t.semantic.info = ed.functionName;
    t.semantic.debug = ed.comment;
    t.semantic.success = ed.stringLiteral;
    t.semantic.timestamp = ed.keyword;
    t.semantic.ipAddress = ed.identifierSchema;
    t.semantic.code = ed.number;
    t.semantic.keyword = ed.variableName;
    return t;
}

QByteArray readThemesBundleBytes() {
    QStringList candidates{
        QStringLiteral(":/themes/ssh_terminal_themes.json"),
    };

    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        QDir dir(appDir);
        for (int up = 0; up < 5; ++up) {
            candidates.append(dir.filePath(QStringLiteral("resources/themes/ssh_terminal_themes.json")));
            if (!dir.cdUp())
                break;
        }
    }

    QDir cwd(QDir::currentPath());
    for (int up = 0; up < 4; ++up) {
        candidates.append(cwd.filePath(QStringLiteral("resources/themes/ssh_terminal_themes.json")));
        if (!cwd.cdUp())
            break;
    }

    const QFileInfo srcFile(QString::fromUtf8(__FILE__));
    candidates.append(srcFile.dir().filePath(QStringLiteral("../../resources/themes/ssh_terminal_themes.json")));

    for (const QString &path : std::as_const(candidates)) {
        QFile f(path);
        if (f.exists() && f.open(QIODevice::ReadOnly))
            return f.readAll();
    }
    return {};
}

struct BundleData {
    QVector<SshTerminalThemeSpec> themes;
    QVector<SshSemanticPresetSpec> presets;
};

BundleData parseThemesBundle() {
    BundleData data;
    const QByteArray raw = readThemesBundleBytes();
    if (!raw.isEmpty()) {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject root = doc.object();

            const QJsonArray themeArr = root.value(QStringLiteral("themes")).toArray();
            for (const QJsonValue &val : themeArr) {
                if (!val.isObject())
                    continue;
                const QJsonObject obj = val.toObject();
                SshTerminalThemeSpec t;
                t.id = obj.value(QStringLiteral("id")).toString();
                t.name = obj.value(QStringLiteral("name")).toString(t.id);
                t.isDark = obj.value(QStringLiteral("isDark")).toBool(true);
                t.background = obj.value(QStringLiteral("background")).toString();
                t.foreground = obj.value(QStringLiteral("foreground")).toString();
                t.cursor = obj.value(QStringLiteral("cursor")).toString(t.foreground);
                t.selectionBg = obj.value(QStringLiteral("selectionBg")).toString();
                t.selectionFg = obj.value(QStringLiteral("selectionFg")).toString(t.foreground);
                const QJsonArray palArr = obj.value(QStringLiteral("ansiPalette")).toArray();
                for (const QJsonValue &pv : palArr)
                    t.ansiPalette.append(pv.toString());
                const QJsonObject sem = obj.value(QStringLiteral("semantic")).toObject();
                t.semantic.error = sem.value(QStringLiteral("error")).toString();
                t.semantic.warning = sem.value(QStringLiteral("warning")).toString();
                t.semantic.info = sem.value(QStringLiteral("info")).toString();
                t.semantic.debug = sem.value(QStringLiteral("debug")).toString();
                t.semantic.success = sem.value(QStringLiteral("success")).toString();
                t.semantic.timestamp = sem.value(QStringLiteral("timestamp")).toString();
                t.semantic.ipAddress = sem.value(QStringLiteral("ipAddress")).toString();
                t.semantic.code = sem.value(QStringLiteral("code")).toString();
                t.semantic.keyword = sem.value(QStringLiteral("keyword")).toString();
                if (!t.id.isEmpty() && !t.background.isEmpty() && !t.foreground.isEmpty())
                    data.themes.append(std::move(t));
            }

            const QJsonArray presetArr = root.value(QStringLiteral("semanticPresets")).toArray();
            for (const QJsonValue &val : presetArr) {
                if (!val.isObject())
                    continue;
                const QJsonObject obj = val.toObject();
                SshSemanticPresetSpec p;
                p.id = obj.value(QStringLiteral("id")).toString();
                p.name = obj.value(QStringLiteral("name")).toString(p.id);
                p.description = obj.value(QStringLiteral("description")).toString();
                const QJsonArray ruleArr = obj.value(QStringLiteral("rules")).toArray();
                for (const QJsonValue &rv : ruleArr) {
                    if (!rv.isObject())
                        continue;
                    const QJsonObject ro = rv.toObject();
                    SshSemanticHighlightRule rule;
                    rule.id = ro.value(QStringLiteral("id")).toString();
                    rule.pattern = ro.value(QStringLiteral("pattern")).toString();
                    rule.caseSensitive = ro.value(QStringLiteral("caseSensitive")).toBool(false);
                    rule.role = parseSemanticRole(ro.value(QStringLiteral("role")).toString());
                    rule.bold = ro.value(QStringLiteral("bold")).toBool(false);
                    if (!rule.pattern.isEmpty())
                        p.rules.append(std::move(rule));
                }
                if (!p.id.isEmpty())
                    data.presets.append(std::move(p));
            }
        }
    }

    if (data.themes.isEmpty()) {
        data.themes.append(buildQuesailThemeFallback(true));
        data.themes.append(buildQuesailThemeFallback(false));
    }
    return data;
}

const BundleData &cachedBundle() {
    static const BundleData bundle = parseThemesBundle();
    return bundle;
}

bool rangeHasExplicitAnsiColor(const QVector<QTextLayout::FormatRange> &ranges, int start, int length) {
    const int end = start + length;
    for (const auto &fr : ranges) {
        if (fr.start + fr.length <= start || fr.start >= end)
            continue;
        if (fr.format.hasProperty(QTextFormat::ForegroundBrush))
            return true;
    }
    return false;
}

} // namespace

QVector<SshTerminalThemeSpec> availableSshTerminalThemes() {
    return cachedBundle().themes;
}

SshTerminalThemeSpec sshTerminalThemeById(const QString &id) {
    const QString key = id.trimmed().toLower();
    const auto &themes = cachedBundle().themes;
    for (const auto &t : themes) {
        if (t.id == key)
            return t;
    }
    const bool preferDark = quesail::activeThemeSpec().isDark;
    const QString fallbackId = preferDark ? QStringLiteral("quesail-dark") : QStringLiteral("quesail-light");
    for (const auto &t : themes) {
        if (t.id == fallbackId)
            return t;
    }
    return buildQuesailThemeFallback(preferDark);
}

QVector<SshSemanticPresetSpec> availableSshSemanticPresets() {
    return cachedBundle().presets;
}

SshSemanticPresetSpec sshSemanticPresetById(const QString &id) {
    const QString key = id.trimmed().toLower();
    if (key.isEmpty() || key == QLatin1String("none"))
        return {};
    for (const auto &p : cachedBundle().presets) {
        if (p.id == key)
            return p;
    }
    return {};
}

QVector<CompiledSshSemanticRule> compileSshSemanticRules(
    const QString &presetId,
    const QVector<SshSemanticHighlightRule> &customRules) {
    QVector<CompiledSshSemanticRule> out;
    const SshSemanticPresetSpec preset = sshSemanticPresetById(presetId);

    auto appendRule = [&out](const SshSemanticHighlightRule &r) {
        if (r.pattern.trimmed().isEmpty())
            return;
        const QString boundedPattern =
            QStringLiteral("(*LIMIT_MATCH=500)(*LIMIT_DEPTH=200)") + r.pattern;
        QRegularExpression::PatternOptions opts = QRegularExpression::NoPatternOption;
        if (!r.caseSensitive)
            opts |= QRegularExpression::CaseInsensitiveOption;
        QRegularExpression re(boundedPattern, opts);
        if (!re.isValid())
            return;
        out.push_back({r, std::move(re)});
    };

    for (const auto &r : preset.rules)
        appendRule(r);
    for (const auto &r : customRules)
        appendRule(r);
    return out;
}

QColor resolveSshSemanticColor(const SshTerminalThemeSpec &theme, SshSemanticRole role) {
    QString hex;
    switch (role) {
    case SshSemanticRole::Error:
        hex = theme.semantic.error;
        break;
    case SshSemanticRole::Warning:
        hex = theme.semantic.warning;
        break;
    case SshSemanticRole::Info:
        hex = theme.semantic.info;
        break;
    case SshSemanticRole::Debug:
        hex = theme.semantic.debug;
        break;
    case SshSemanticRole::Success:
        hex = theme.semantic.success;
        break;
    case SshSemanticRole::Timestamp:
        hex = theme.semantic.timestamp;
        break;
    case SshSemanticRole::IpAddress:
        hex = theme.semantic.ipAddress;
        break;
    case SshSemanticRole::Code:
        hex = theme.semantic.code;
        break;
    case SshSemanticRole::Keyword:
        hex = theme.semantic.keyword;
        break;
    }
    QColor c(hex);
    if (!c.isValid())
        c = QColor(theme.foreground);
    if (!c.isValid())
        c = QColor(quesail::activeThemeSpec().colors.textPrimary);
    return c;
}

QList<QTextEdit::ExtraSelection> computeVisibleSemanticHighlights(
    const QVector<QTextBlock> &visibleBlocks,
    const SshTerminalThemeSpec &theme,
    const QVector<CompiledSshSemanticRule> &compiledRules,
    int maxSelections) {
    QList<QTextEdit::ExtraSelection> selections;
    if (visibleBlocks.isEmpty() || compiledRules.isEmpty() || maxSelections <= 0)
        return selections;

    const int cap = qBound(1, maxSelections, 5000);
    for (const QTextBlock &block : visibleBlocks) {
        if (!block.isValid() || !block.isVisible())
            continue;
        QString text = block.text();
        if (text.isEmpty())
            continue;
        if (text.size() > kMaxSshSemanticLineChars)
            text = text.left(kMaxSshSemanticLineChars);

        const QVector<QTextLayout::FormatRange> existingFormats =
            block.layout() ? block.layout()->formats() : QVector<QTextLayout::FormatRange>{};

        for (const auto &compiled : compiledRules) {
            auto it = compiled.regex.globalMatch(text);
            while (it.hasNext()) {
                const auto m = it.next();
                const int start = m.capturedStart();
                const int len = m.capturedLength();
                if (len <= 0)
                    continue;
                if (rangeHasExplicitAnsiColor(existingFormats, start, len))
                    continue;

                QTextEdit::ExtraSelection sel;
                QTextCursor c(block);
                c.setPosition(block.position() + start);
                c.setPosition(block.position() + start + len, QTextCursor::KeepAnchor);
                sel.cursor = c;
                sel.format.setForeground(resolveSshSemanticColor(theme, compiled.rule.role));
                if (compiled.rule.bold)
                    sel.format.setFontWeight(QFont::DemiBold);
                selections.append(sel);
                if (selections.size() >= cap)
                    return selections;
            }
        }
    }
    return selections;
}

} // namespace quesail::ui
