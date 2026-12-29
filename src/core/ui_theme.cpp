#include "quesail/ui_theme.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <algorithm>
#include <atomic>
#include <cmath>

static void initQuesailThemesResource() {
    Q_INIT_RESOURCE(themes);
}

namespace quesail {
namespace {

constexpr int kMaxThemeJsonBytes = 512 * 1024;

QMutex &themeMutex() {
    static QMutex mutex;
    return mutex;
}

QString &currentThemeIdStorage() {
    static QString id = QStringLiteral("light");
    return id;
}

QHash<QString, ThemeSpec> &customThemesStorage() {
    static QHash<QString, ThemeSpec> storage;
    return storage;
}

ThemeSpec &activeThemeCacheStorage() {
    static ThemeSpec cached;
    return cached;
}

bool &activeThemeCacheValidStorage() {
    static bool valid = false;
    return valid;
}

std::atomic<std::uint64_t> &activeThemeGenerationStorage() {
    static std::atomic<std::uint64_t> gen{1};
    return gen;
}

void ensureThemeResourcesInitialized() {
    static const bool initialized = [] {
        initQuesailThemesResource();
        return true;
    }();
    Q_UNUSED(initialized);
}

bool isValidColorToken(const QString &value, bool allowRgba) {
    static const QRegularExpression hexRe(QStringLiteral("^#([0-9a-fA-F]{3}|[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$"));
    if (hexRe.match(value).hasMatch())
        return true;
    if (allowRgba) {
        static const QRegularExpression rgbaRe(
            QStringLiteral("^rgba?\\(\\s*\\d+\\s*,\\s*\\d+\\s*,\\s*\\d+(?:\\s*,\\s*[0-9.]+)?\\s*\\)$"));
        if (rgbaRe.match(value).hasMatch())
            return true;
    }
    return false;
}

ThemeSpec makeEmergencyLightFallback() {
    ThemeSpec s;
    s.id = QStringLiteral("light");
    s.name = QStringLiteral("经典浅色");
    s.isDark = false;
    s.colors = {
        "#f8fafc", "#ffffff", "#f1f5f9", "#f0f1f3", "#f2f4f6", "#e7edf5",
        "#dce8f5", "#2878d8", "#dceaf7", "#edf2f7", "#ccd7e3", "#dce4ed",
        "#cbd2d9", "#628cba", "#253548", "#52677d", "#7e8fa2", "#8795a5",
        "#244f7e", "#295f9b", "#214e80", "#deedf9", "#bdd8ed", "#194c79",
        "#99b1cb", "#eef4fa", "#edf2f7", "#245c99", "#3674b8", "#f4f7fa",
        "#c3cfdb", "#aa3834", "#912c29", "#b45309", "#1f7a4c", "#fde8e8",
        "#9b1c1c", "#ffedd5", "#9a3412", "#fef3c7", "#92400e", "#dcfce7",
        "#166534", "#fcfdff", "#2878d8", "#ffffff", "#e6f1fb", "#194c79"
    };
    s.editor = {
        "#ffffff", "#253548", "#f3f7fc", "#9ec5fe", "#102136", "#f8fafc",
        "#7e8fa2", "#9aa8b6", "#d00020", "#b57516", "#cc344b", "#d39200",
        "#315bb0", "#247867", "#a76932", "#8997a3", "#5b6b7c", "#7c3aed",
        "#b45309", "#0e7490", "#9c4a1a", "#9b5823", "#bd303d", "#d00020",
        "#fff0f2", "#a56309", "#fff4d6", "#e8f3ff", "#d6eaff", "#fff0a8",
        "#e2ecf6", "#295f9b", "#536f89"
    };
    return s;
}

ThemeSpec makeEmergencyDarkFallback() {
    ThemeSpec s;
    s.id = QStringLiteral("dark");
    s.name = QStringLiteral("深色暗黑");
    s.isDark = true;
    s.colors = {
        "#0f172a", "#162033", "#1e293b", "#162033", "#1e293b", "#273549",
        "#1d3b5f", "#2563eb", "#1e40af", "#1e293b", "#334155", "#293548",
        "#334155", "#60a5fa", "#e2e8f0", "#cbd5e1", "#94a3b8", "#64748b",
        "#eff6ff", "#2563eb", "#1d4ed8", "#1d3b5f", "#60a5fa", "#93c5fd",
        "#334155", "#94a3b8", "#1e293b", "#93c5fd", "#60a5fa", "#0f172a",
        "#475569", "#dc2626", "#b91c1c", "#d97706", "#16a34a", "#451a1d",
        "#fca5a5", "#432818", "#fdba74", "#422006", "#fde047", "#143326",
        "#86efac", "#162033", "#2563eb", "#ffffff", "#1d3b5f", "#eff6ff"
    };
    s.editor = {
        "#111b2e", "#e2e8f0", "#192841", "#1d4ed8", "#ffffff", "#0f172a",
        "#64748b", "#64748b", "#f87171", "#fbbf24", "#ef4444", "#f59e0b",
        "#7dd3fc", "#6ee7b7", "#fbbf24", "#94a3b8", "#cbd5e1", "#c4b5fd",
        "#fdba74", "#38bdf8", "#f9a8d4", "#fde68a", "#f87171", "#f87171",
        "#3b1720", "#fbbf24", "#382912", "#1e3a5f", "#1e3a5f", "#423310",
        "#1e3a5f", "#93c5fd", "#93c5fd"
    };
    return s;
}

bool parseThemeObject(const QByteArray &jsonBytes,
                      const ThemeSpec &lightBase,
                      const ThemeSpec &darkBase,
                      ThemeSpec &outSpec,
                      QString *error) {
    if (jsonBytes.size() > kMaxThemeJsonBytes) {
        if (error)
            *error = QStringLiteral("Theme JSON exceeds maximum size (512 KB).");
        return false;
    }

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (error)
            *error = parseError.errorString();
        return false;
    }
    if (!doc.isObject()) {
        if (error)
            *error = QStringLiteral("Theme JSON root must be an object.");
        return false;
    }

    const QJsonObject root = doc.object();
    const QString id = root.value(QStringLiteral("id")).toString().trimmed().toLower();
    static const QRegularExpression idRe(QStringLiteral("^[a-z0-9][a-z0-9-]{1,47}$"));
    if (!idRe.match(id).hasMatch()) {
        if (error)
            *error = QStringLiteral("Theme 'id' must match ^[a-z0-9][a-z0-9-]{1,47}$ (for example: 'warm-sand').");
        return false;
    }

    const QString name = root.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) {
        if (error)
            *error = QStringLiteral("Theme 'name' is required.");
        return false;
    }

    if (!root.value(QStringLiteral("colors")).isObject() || !root.value(QStringLiteral("editor")).isObject()) {
        if (error)
            *error = QStringLiteral("Theme JSON must contain both 'colors' and 'editor' objects.");
        return false;
    }

    const bool isDark = root.value(QStringLiteral("isDark")).toBool(false);
    ThemeSpec spec = isDark ? darkBase : lightBase;
    spec.id = id;
    spec.name = name;
    spec.description = root.value(QStringLiteral("description")).toString().trimmed();
    spec.author = root.value(QStringLiteral("author")).toString().trimmed();
    spec.version = qMax(1, root.value(QStringLiteral("version")).toInt(1));
    spec.isDark = isDark;

    const QJsonObject colorsObj = root.value(QStringLiteral("colors")).toObject();
    const QStringList requiredColors = {
        QStringLiteral("bgCanvas"),   QStringLiteral("bgSurface"),   QStringLiteral("bgSubtle"),
        QStringLiteral("bgHover"),    QStringLiteral("bgSelected"),  QStringLiteral("border"),
        QStringLiteral("borderFocus"), QStringLiteral("textPrimary"), QStringLiteral("textSecondary"),
        QStringLiteral("textMuted"),  QStringLiteral("accent"),      QStringLiteral("accentHover"),
    };
    for (const QString &req : requiredColors) {
        const QString val = colorsObj.value(req).toString().trimmed();
        if (!isValidColorToken(val, false)) {
            if (error)
                *error = QStringLiteral("Theme colors.%1 must be a valid hex color (#RRGGBB).").arg(req);
            return false;
        }
    }

    auto applyColor = [&](const QString &key, QString &dst, bool allowRgba = false) -> bool {
        if (!colorsObj.contains(key))
            return true;
        const QString val = colorsObj.value(key).toString().trimmed();
        if (!isValidColorToken(val, allowRgba)) {
            if (error)
                *error = QStringLiteral("Invalid color value for colors.%1: %2").arg(key, val);
            return false;
        }
        dst = val;
        return true;
    };

    if (!applyColor(QStringLiteral("bgCanvas"), spec.colors.bgCanvas) ||
        !applyColor(QStringLiteral("bgSurface"), spec.colors.bgSurface) ||
        !applyColor(QStringLiteral("bgSubtle"), spec.colors.bgSubtle) ||
        !applyColor(QStringLiteral("bgToolbar"), spec.colors.bgToolbar) ||
        !applyColor(QStringLiteral("bgPanelHeader"), spec.colors.bgPanelHeader) ||
        !applyColor(QStringLiteral("bgHover"), spec.colors.bgHover) ||
        !applyColor(QStringLiteral("bgSelected"), spec.colors.bgSelected) ||
        !applyColor(QStringLiteral("bgSelectedStrong"), spec.colors.bgSelectedStrong) ||
        !applyColor(QStringLiteral("bgPressed"), spec.colors.bgPressed) ||
        !applyColor(QStringLiteral("bgDisabled"), spec.colors.bgDisabled) ||
        !applyColor(QStringLiteral("border"), spec.colors.border) ||
        !applyColor(QStringLiteral("borderSubtle"), spec.colors.borderSubtle) ||
        !applyColor(QStringLiteral("borderToolbar"), spec.colors.borderToolbar) ||
        !applyColor(QStringLiteral("borderFocus"), spec.colors.borderFocus) ||
        !applyColor(QStringLiteral("textPrimary"), spec.colors.textPrimary) ||
        !applyColor(QStringLiteral("textSecondary"), spec.colors.textSecondary) ||
        !applyColor(QStringLiteral("textMuted"), spec.colors.textMuted) ||
        !applyColor(QStringLiteral("textDisabled"), spec.colors.textDisabled) ||
        !applyColor(QStringLiteral("textSelected"), spec.colors.textSelected) ||
        !applyColor(QStringLiteral("accent"), spec.colors.accent) ||
        !applyColor(QStringLiteral("accentHover"), spec.colors.accentHover) ||
        !applyColor(QStringLiteral("accentSoft"), spec.colors.accentSoft) ||
        !applyColor(QStringLiteral("accentBorder"), spec.colors.accentBorder) ||
        !applyColor(QStringLiteral("accentText"), spec.colors.accentText) ||
        !applyColor(QStringLiteral("accentDisabledBg"), spec.colors.accentDisabledBg) ||
        !applyColor(QStringLiteral("accentDisabledFg"), spec.colors.accentDisabledFg) ||
        !applyColor(QStringLiteral("tabInactiveBg"), spec.colors.tabInactiveBg) ||
        !applyColor(QStringLiteral("tabSelectedText"), spec.colors.tabSelectedText) ||
        !applyColor(QStringLiteral("tabSelectedBorder"), spec.colors.tabSelectedBorder) ||
        !applyColor(QStringLiteral("scrollTrack"), spec.colors.scrollTrack) ||
        !applyColor(QStringLiteral("scrollHandle"), spec.colors.scrollHandle) ||
        !applyColor(QStringLiteral("danger"), spec.colors.danger) ||
        !applyColor(QStringLiteral("dangerHover"), spec.colors.dangerHover) ||
        !applyColor(QStringLiteral("warning"), spec.colors.warning) ||
        !applyColor(QStringLiteral("success"), spec.colors.success) ||
        !applyColor(QStringLiteral("badgeProdBg"), spec.colors.badgeProdBg) ||
        !applyColor(QStringLiteral("badgeProdFg"), spec.colors.badgeProdFg) ||
        !applyColor(QStringLiteral("badgeStagingBg"), spec.colors.badgeStagingBg) ||
        !applyColor(QStringLiteral("badgeStagingFg"), spec.colors.badgeStagingFg) ||
        !applyColor(QStringLiteral("badgeTestBg"), spec.colors.badgeTestBg) ||
        !applyColor(QStringLiteral("badgeTestFg"), spec.colors.badgeTestFg) ||
        !applyColor(QStringLiteral("badgeDevBg"), spec.colors.badgeDevBg) ||
        !applyColor(QStringLiteral("badgeDevFg"), spec.colors.badgeDevFg) ||
        !applyColor(QStringLiteral("menuPopupBg"), spec.colors.menuPopupBg, true) ||
        !applyColor(QStringLiteral("menuPopupSelectedBg"), spec.colors.menuPopupSelectedBg) ||
        !applyColor(QStringLiteral("menuPopupSelectedFg"), spec.colors.menuPopupSelectedFg) ||
        !applyColor(QStringLiteral("toolbarPopupSelectedBg"), spec.colors.toolbarPopupSelectedBg) ||
        !applyColor(QStringLiteral("toolbarPopupSelectedFg"), spec.colors.toolbarPopupSelectedFg)) {
        return false;
    }

    // Derive sensible fallback tokens when a compact custom theme omits optional fields.
    if (!colorsObj.contains(QStringLiteral("bgToolbar")))
        spec.colors.bgToolbar = spec.colors.bgSubtle;
    if (!colorsObj.contains(QStringLiteral("bgPanelHeader")))
        spec.colors.bgPanelHeader = spec.colors.bgSubtle;
    if (!colorsObj.contains(QStringLiteral("bgSelectedStrong")))
        spec.colors.bgSelectedStrong = spec.colors.accent;
    if (!colorsObj.contains(QStringLiteral("borderSubtle")))
        spec.colors.borderSubtle = spec.colors.border;
    if (!colorsObj.contains(QStringLiteral("borderToolbar")))
        spec.colors.borderToolbar = spec.colors.border;
    if (!colorsObj.contains(QStringLiteral("accentSoft")))
        spec.colors.accentSoft = spec.colors.bgSelected;
    if (!colorsObj.contains(QStringLiteral("accentBorder")))
        spec.colors.accentBorder = spec.colors.borderFocus;
    if (!colorsObj.contains(QStringLiteral("accentText")))
        spec.colors.accentText = spec.colors.textSelected;
    if (!colorsObj.contains(QStringLiteral("tabSelectedText")))
        spec.colors.tabSelectedText = spec.colors.accentText;
    if (!colorsObj.contains(QStringLiteral("tabSelectedBorder")))
        spec.colors.tabSelectedBorder = spec.colors.accent;
    if (!colorsObj.contains(QStringLiteral("menuPopupBg")))
        spec.colors.menuPopupBg = spec.colors.bgSurface;
    if (!colorsObj.contains(QStringLiteral("menuPopupSelectedBg")))
        spec.colors.menuPopupSelectedBg = spec.colors.bgSelectedStrong;
    if (!colorsObj.contains(QStringLiteral("toolbarPopupSelectedBg")))
        spec.colors.toolbarPopupSelectedBg = spec.colors.accentSoft;
    if (!colorsObj.contains(QStringLiteral("toolbarPopupSelectedFg")))
        spec.colors.toolbarPopupSelectedFg = spec.colors.accentText;

    const QJsonObject editorObj = root.value(QStringLiteral("editor")).toObject();
    const QStringList requiredEditor = {
        QStringLiteral("background"), QStringLiteral("foreground"), QStringLiteral("currentLineBg"),
        QStringLiteral("selectionBg"), QStringLiteral("gutterBg"), QStringLiteral("gutterText"),
        QStringLiteral("keyword"),    QStringLiteral("stringLiteral"), QStringLiteral("number"),
        QStringLiteral("comment"),
    };
    for (const QString &req : requiredEditor) {
        const QString val = editorObj.value(req).toString().trimmed();
        if (!isValidColorToken(val, false)) {
            if (error)
                *error = QStringLiteral("Theme editor.%1 must be a valid hex color (#RRGGBB).").arg(req);
            return false;
        }
    }

    auto applyEditor = [&](const QString &key, QString &dst) -> bool {
        if (!editorObj.contains(key))
            return true;
        const QString val = editorObj.value(key).toString().trimmed();
        if (!isValidColorToken(val, false)) {
            if (error)
                *error = QStringLiteral("Invalid color value for editor.%1: %2").arg(key, val);
            return false;
        }
        dst = val;
        return true;
    };

    if (!applyEditor(QStringLiteral("background"), spec.editor.background) ||
        !applyEditor(QStringLiteral("foreground"), spec.editor.foreground) ||
        !applyEditor(QStringLiteral("currentLineBg"), spec.editor.currentLineBg) ||
        !applyEditor(QStringLiteral("selectionBg"), spec.editor.selectionBg) ||
        !applyEditor(QStringLiteral("selectionFg"), spec.editor.selectionFg) ||
        !applyEditor(QStringLiteral("gutterBg"), spec.editor.gutterBg) ||
        !applyEditor(QStringLiteral("gutterText"), spec.editor.gutterText) ||
        !applyEditor(QStringLiteral("gutterMarker"), spec.editor.gutterMarker) ||
        !applyEditor(QStringLiteral("gutterErrorMarker"), spec.editor.gutterErrorMarker) ||
        !applyEditor(QStringLiteral("gutterWarningMarker"), spec.editor.gutterWarningMarker) ||
        !applyEditor(QStringLiteral("gutterBreakpoint"), spec.editor.gutterBreakpoint) ||
        !applyEditor(QStringLiteral("gutterBookmark"), spec.editor.gutterBookmark) ||
        !applyEditor(QStringLiteral("keyword"), spec.editor.keyword) ||
        !applyEditor(QStringLiteral("stringLiteral"), spec.editor.stringLiteral) ||
        !applyEditor(QStringLiteral("number"), spec.editor.number) ||
        !applyEditor(QStringLiteral("comment"), spec.editor.comment) ||
        !applyEditor(QStringLiteral("operatorSymbol"), spec.editor.operatorSymbol) ||
        !applyEditor(QStringLiteral("identifierSchema"), spec.editor.identifierSchema) ||
        !applyEditor(QStringLiteral("identifierAlias"), spec.editor.identifierAlias) ||
        !applyEditor(QStringLiteral("functionName"), spec.editor.functionName) ||
        !applyEditor(QStringLiteral("variableName"), spec.editor.variableName) ||
        !applyEditor(QStringLiteral("quotedIdentifier"), spec.editor.quotedIdentifier) ||
        !applyEditor(QStringLiteral("errorText"), spec.editor.errorText) ||
        !applyEditor(QStringLiteral("errorUnderline"), spec.editor.errorUnderline) ||
        !applyEditor(QStringLiteral("errorBg"), spec.editor.errorBg) ||
        !applyEditor(QStringLiteral("warningUnderline"), spec.editor.warningUnderline) ||
        !applyEditor(QStringLiteral("warningBg"), spec.editor.warningBg) ||
        !applyEditor(QStringLiteral("pairBg"), spec.editor.pairBg) ||
        !applyEditor(QStringLiteral("diffHighlightBg"), spec.editor.diffHighlightBg) ||
        !applyEditor(QStringLiteral("debugLineBg"), spec.editor.debugLineBg) ||
        !applyEditor(QStringLiteral("foldBadgeBg"), spec.editor.foldBadgeBg) ||
        !applyEditor(QStringLiteral("foldBadgeFg"), spec.editor.foldBadgeFg) ||
        !applyEditor(QStringLiteral("prefixColumn"), spec.editor.prefixColumn) ||
        !applyEditor(QStringLiteral("statementFrameBorder"), spec.editor.statementFrameBorder) ||
        !applyEditor(QStringLiteral("statementFrameBg"), spec.editor.statementFrameBg)) {
        return false;
    }

    if (spec.editor.statementFrameBorder.isEmpty())
        spec.editor.statementFrameBorder = spec.colors.accentBorder;
    if (spec.editor.statementFrameBg.isEmpty())
        spec.editor.statementFrameBg = spec.colors.accentSoft;

    outSpec = std::move(spec);
    if (error)
        error->clear();
    return true;
}

const QVector<ThemeSpec> &builtinThemeSpecs() {
    static const QVector<ThemeSpec> specs = [] {
        ensureThemeResourcesInitialized();
        const ThemeSpec lightFallback = makeEmergencyLightFallback();
        const ThemeSpec darkFallback = makeEmergencyDarkFallback();

        QVector<ThemeSpec> result;
        const QStringList ids = {
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green"),
        };

        ThemeSpec resolvedLight = lightFallback;
        ThemeSpec resolvedDark = darkFallback;

        for (const QString &id : ids) {
            QFile f(QStringLiteral(":/themes/%1.json").arg(id));
            if (f.open(QIODevice::ReadOnly)) {
                ThemeSpec parsed;
                if (parseThemeObject(f.readAll(), resolvedLight, resolvedDark, parsed, nullptr)) {
                    if (id == QLatin1String("light"))
                        resolvedLight = parsed;
                    else if (id == QLatin1String("dark"))
                        resolvedDark = parsed;
                    result.append(parsed);
                    continue;
                }
            }
            if (id == QLatin1String("dark"))
                result.append(resolvedDark);
            else
                result.append(resolvedLight);
        }
        return result;
    }();
    return specs;
}

} // namespace

QStringList builtinThemeIds() {
    return {
        QStringLiteral("light"),
        QStringLiteral("dark"),
        QStringLiteral("light-yellow"),
        QStringLiteral("light-green"),
    };
}

QVector<ThemeSpec> availableThemes() {
    QVector<ThemeSpec> list = builtinThemeSpecs();

    QMutexLocker locker(&themeMutex());
    const auto &customs = customThemesStorage();
    QStringList customIds = customs.keys();
    std::sort(customIds.begin(), customIds.end());
    for (const QString &id : customIds) {
        // Override matching built-in if customized, else append.
        bool replaced = false;
        for (int i = 0; i < list.size(); ++i) {
            if (list[i].id == id) {
                list[i] = customs.value(id);
                replaced = true;
                break;
            }
        }
        if (!replaced)
            list.append(customs.value(id));
    }
    return list;
}

ThemeSpec themeSpecById(const QString &id) {
    const QString key = id.trimmed().toLower();
    if (!key.isEmpty()) {
        {
            QMutexLocker locker(&themeMutex());
            const auto &customs = customThemesStorage();
            const auto it = customs.constFind(key);
            if (it != customs.constEnd())
                return it.value();
        }
        for (const ThemeSpec &spec : builtinThemeSpecs()) {
            if (spec.id == key)
                return spec;
        }
    }
    return builtinThemeSpecs().first();
}

bool hasTheme(const QString &id) {
    const QString key = id.trimmed().toLower();
    if (key.isEmpty())
        return false;
    {
        QMutexLocker locker(&themeMutex());
        if (customThemesStorage().contains(key))
            return true;
    }
    for (const ThemeSpec &spec : builtinThemeSpecs()) {
        if (spec.id == key)
            return true;
    }
    return false;
}

QString normalizeThemeSetting(const QString &setting) {
    const QString key = setting.trimmed().toLower();
    if (key == QLatin1String("system") || key == QLatin1String("auto"))
        return QStringLiteral("system");
    if (key == QLatin1String("yellow") || key == QLatin1String("light_yellow"))
        return QStringLiteral("light-yellow");
    if (key == QLatin1String("green") || key == QLatin1String("light_green"))
        return QStringLiteral("light-green");
    if (hasTheme(key))
        return key;
    return QStringLiteral("light");
}

QString resolveThemeId(const QString &setting, bool osDark) {
    const QString normalized = normalizeThemeSetting(setting);
    if (normalized == QLatin1String("system"))
        return osDark ? QStringLiteral("dark") : QStringLiteral("light");
    return hasTheme(normalized) ? normalized : QStringLiteral("light");
}

QString currentThemeId() {
    QMutexLocker locker(&themeMutex());
    return currentThemeIdStorage();
}

void setCurrentThemeId(const QString &id) {
    const QString resolved = resolveThemeId(id, false);
    QMutexLocker locker(&themeMutex());
    currentThemeIdStorage() = resolved;
    activeThemeCacheValidStorage() = false;
    activeThemeGenerationStorage().fetch_add(1, std::memory_order_release);
}

std::uint64_t activeThemeGeneration() {
    return activeThemeGenerationStorage().load(std::memory_order_acquire);
}

ThemeSpec activeThemeSpec() {
    QMutexLocker locker(&themeMutex());
    if (activeThemeCacheValidStorage())
        return activeThemeCacheStorage();
    const QString key = currentThemeIdStorage().trimmed().toLower();
    ThemeSpec resolved;
    bool found = false;
    if (!key.isEmpty()) {
        const auto &customs = customThemesStorage();
        const auto it = customs.constFind(key);
        if (it != customs.constEnd()) {
            resolved = it.value();
            found = true;
        } else {
            for (const ThemeSpec &spec : builtinThemeSpecs()) {
                if (spec.id == key) {
                    resolved = spec;
                    found = true;
                    break;
                }
            }
        }
    }
    if (!found)
        resolved = builtinThemeSpecs().first();
    activeThemeCacheStorage() = resolved;
    activeThemeCacheValidStorage() = true;
    return resolved;
}

bool parseThemeSpecJson(const QByteArray &jsonBytes, ThemeSpec &outSpec, QString *error) {
    const ThemeSpec lightBase = themeSpecById(QStringLiteral("light"));
    const ThemeSpec darkBase = themeSpecById(QStringLiteral("dark"));
    return parseThemeObject(jsonBytes, lightBase, darkBase, outSpec, error);
}

QByteArray exportThemeSpecJson(const ThemeSpec &spec) {
    QJsonObject colors;
    colors.insert(QStringLiteral("bgCanvas"), spec.colors.bgCanvas);
    colors.insert(QStringLiteral("bgSurface"), spec.colors.bgSurface);
    colors.insert(QStringLiteral("bgSubtle"), spec.colors.bgSubtle);
    colors.insert(QStringLiteral("bgToolbar"), spec.colors.bgToolbar);
    colors.insert(QStringLiteral("bgPanelHeader"), spec.colors.bgPanelHeader);
    colors.insert(QStringLiteral("bgHover"), spec.colors.bgHover);
    colors.insert(QStringLiteral("bgSelected"), spec.colors.bgSelected);
    colors.insert(QStringLiteral("bgSelectedStrong"), spec.colors.bgSelectedStrong);
    colors.insert(QStringLiteral("bgPressed"), spec.colors.bgPressed);
    colors.insert(QStringLiteral("bgDisabled"), spec.colors.bgDisabled);
    colors.insert(QStringLiteral("border"), spec.colors.border);
    colors.insert(QStringLiteral("borderSubtle"), spec.colors.borderSubtle);
    colors.insert(QStringLiteral("borderToolbar"), spec.colors.borderToolbar);
    colors.insert(QStringLiteral("borderFocus"), spec.colors.borderFocus);
    colors.insert(QStringLiteral("textPrimary"), spec.colors.textPrimary);
    colors.insert(QStringLiteral("textSecondary"), spec.colors.textSecondary);
    colors.insert(QStringLiteral("textMuted"), spec.colors.textMuted);
    colors.insert(QStringLiteral("textDisabled"), spec.colors.textDisabled);
    colors.insert(QStringLiteral("textSelected"), spec.colors.textSelected);
    colors.insert(QStringLiteral("accent"), spec.colors.accent);
    colors.insert(QStringLiteral("accentHover"), spec.colors.accentHover);
    colors.insert(QStringLiteral("accentSoft"), spec.colors.accentSoft);
    colors.insert(QStringLiteral("accentBorder"), spec.colors.accentBorder);
    colors.insert(QStringLiteral("accentText"), spec.colors.accentText);
    colors.insert(QStringLiteral("accentDisabledBg"), spec.colors.accentDisabledBg);
    colors.insert(QStringLiteral("accentDisabledFg"), spec.colors.accentDisabledFg);
    colors.insert(QStringLiteral("tabInactiveBg"), spec.colors.tabInactiveBg);
    colors.insert(QStringLiteral("tabSelectedText"), spec.colors.tabSelectedText);
    colors.insert(QStringLiteral("tabSelectedBorder"), spec.colors.tabSelectedBorder);
    colors.insert(QStringLiteral("scrollTrack"), spec.colors.scrollTrack);
    colors.insert(QStringLiteral("scrollHandle"), spec.colors.scrollHandle);
    colors.insert(QStringLiteral("danger"), spec.colors.danger);
    colors.insert(QStringLiteral("dangerHover"), spec.colors.dangerHover);
    colors.insert(QStringLiteral("warning"), spec.colors.warning);
    colors.insert(QStringLiteral("success"), spec.colors.success);
    colors.insert(QStringLiteral("badgeProdBg"), spec.colors.badgeProdBg);
    colors.insert(QStringLiteral("badgeProdFg"), spec.colors.badgeProdFg);
    colors.insert(QStringLiteral("badgeStagingBg"), spec.colors.badgeStagingBg);
    colors.insert(QStringLiteral("badgeStagingFg"), spec.colors.badgeStagingFg);
    colors.insert(QStringLiteral("badgeTestBg"), spec.colors.badgeTestBg);
    colors.insert(QStringLiteral("badgeTestFg"), spec.colors.badgeTestFg);
    colors.insert(QStringLiteral("badgeDevBg"), spec.colors.badgeDevBg);
    colors.insert(QStringLiteral("badgeDevFg"), spec.colors.badgeDevFg);
    colors.insert(QStringLiteral("menuPopupBg"), spec.colors.menuPopupBg);
    colors.insert(QStringLiteral("menuPopupSelectedBg"), spec.colors.menuPopupSelectedBg);
    colors.insert(QStringLiteral("menuPopupSelectedFg"), spec.colors.menuPopupSelectedFg);
    colors.insert(QStringLiteral("toolbarPopupSelectedBg"), spec.colors.toolbarPopupSelectedBg);
    colors.insert(QStringLiteral("toolbarPopupSelectedFg"), spec.colors.toolbarPopupSelectedFg);

    QJsonObject editor;
    editor.insert(QStringLiteral("background"), spec.editor.background);
    editor.insert(QStringLiteral("foreground"), spec.editor.foreground);
    editor.insert(QStringLiteral("currentLineBg"), spec.editor.currentLineBg);
    editor.insert(QStringLiteral("selectionBg"), spec.editor.selectionBg);
    editor.insert(QStringLiteral("selectionFg"), spec.editor.selectionFg);
    editor.insert(QStringLiteral("gutterBg"), spec.editor.gutterBg);
    editor.insert(QStringLiteral("gutterText"), spec.editor.gutterText);
    editor.insert(QStringLiteral("gutterMarker"), spec.editor.gutterMarker);
    editor.insert(QStringLiteral("gutterErrorMarker"), spec.editor.gutterErrorMarker);
    editor.insert(QStringLiteral("gutterWarningMarker"), spec.editor.gutterWarningMarker);
    editor.insert(QStringLiteral("gutterBreakpoint"), spec.editor.gutterBreakpoint);
    editor.insert(QStringLiteral("gutterBookmark"), spec.editor.gutterBookmark);
    editor.insert(QStringLiteral("keyword"), spec.editor.keyword);
    editor.insert(QStringLiteral("stringLiteral"), spec.editor.stringLiteral);
    editor.insert(QStringLiteral("number"), spec.editor.number);
    editor.insert(QStringLiteral("comment"), spec.editor.comment);
    editor.insert(QStringLiteral("operatorSymbol"), spec.editor.operatorSymbol);
    editor.insert(QStringLiteral("identifierSchema"), spec.editor.identifierSchema);
    editor.insert(QStringLiteral("identifierAlias"), spec.editor.identifierAlias);
    editor.insert(QStringLiteral("functionName"), spec.editor.functionName);
    editor.insert(QStringLiteral("variableName"), spec.editor.variableName);
    editor.insert(QStringLiteral("quotedIdentifier"), spec.editor.quotedIdentifier);
    editor.insert(QStringLiteral("errorText"), spec.editor.errorText);
    editor.insert(QStringLiteral("errorUnderline"), spec.editor.errorUnderline);
    editor.insert(QStringLiteral("errorBg"), spec.editor.errorBg);
    editor.insert(QStringLiteral("warningUnderline"), spec.editor.warningUnderline);
    editor.insert(QStringLiteral("warningBg"), spec.editor.warningBg);
    editor.insert(QStringLiteral("pairBg"), spec.editor.pairBg);
    editor.insert(QStringLiteral("diffHighlightBg"), spec.editor.diffHighlightBg);
    editor.insert(QStringLiteral("debugLineBg"), spec.editor.debugLineBg);
    editor.insert(QStringLiteral("foldBadgeBg"), spec.editor.foldBadgeBg);
    editor.insert(QStringLiteral("foldBadgeFg"), spec.editor.foldBadgeFg);
    editor.insert(QStringLiteral("prefixColumn"), spec.editor.prefixColumn);
    editor.insert(QStringLiteral("statementFrameBorder"), spec.editor.statementFrameBorder);
    editor.insert(QStringLiteral("statementFrameBg"), spec.editor.statementFrameBg);

    QJsonObject root;
    root.insert(QStringLiteral("id"), spec.id);
    root.insert(QStringLiteral("name"), spec.name);
    root.insert(QStringLiteral("description"), spec.description);
    root.insert(QStringLiteral("author"), spec.author);
    root.insert(QStringLiteral("version"), spec.version);
    root.insert(QStringLiteral("isDark"), spec.isDark);
    root.insert(QStringLiteral("colors"), colors);
    root.insert(QStringLiteral("editor"), editor);

    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool registerCustomThemeJson(const QByteArray &jsonBytes, QString *outId, QString *error) {
    ThemeSpec parsed;
    if (!parseThemeSpecJson(jsonBytes, parsed, error))
        return false;
    if (outId)
        *outId = parsed.id;
    QMutexLocker locker(&themeMutex());
    const QString themeId = parsed.id;
    customThemesStorage().insert(themeId, std::move(parsed));
    activeThemeCacheValidStorage() = false;
    activeThemeGenerationStorage().fetch_add(1, std::memory_order_release);
    return true;
}

int loadExternalThemesFromDirectory(const QString &dirPath, QString *error) {
    const QString trimmed = dirPath.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            error->clear();
        return 0;
    }
    const QDir root(trimmed);
    if (!root.exists()) {
        if (error)
            error->clear();
        return 0;
    }

    int count = 0;
    QStringList errs;
    const QFileInfoList files = root.entryInfoList({QStringLiteral("*.json")}, QDir::Files | QDir::Readable);
    for (const QFileInfo &fi : files) {
        const QString base = fi.completeBaseName().toLower();
        if (base == QLatin1String("theme-schema") || base == QLatin1String("schema") ||
            base == QLatin1String("template")) {
            continue;
        }
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QString err;
        if (registerCustomThemeJson(f.readAll(), nullptr, &err))
            ++count;
        else if (!err.isEmpty())
            errs << QStringLiteral("%1: %2").arg(fi.fileName(), err);
    }

    if (error)
        *error = errs.join(QStringLiteral("; "));
    return count;
}

void resetCustomThemes() {
    QMutexLocker locker(&themeMutex());
    customThemesStorage().clear();
    if (!builtinThemeIds().contains(currentThemeIdStorage()))
        currentThemeIdStorage() = QStringLiteral("light");
    activeThemeCacheValidStorage() = false;
    activeThemeGenerationStorage().fetch_add(1, std::memory_order_release);
}

double computeWcagContrastRatioRgb(int r1, int g1, int b1, int r2, int g2, int b2) {
    auto channelLum = [](int channel) {
        const double c = qBound(0, channel, 255) / 255.0;
        return (c <= 0.03928) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
    };
    auto relLum = [&](int r, int g, int b) {
        return 0.2126 * channelLum(r) +
               0.7152 * channelLum(g) +
               0.0722 * channelLum(b);
    };
    const double l1 = relLum(r1, g1, b1);
    const double l2 = relLum(r2, g2, b2);
    const double lighter = qMax(l1, l2);
    const double darker = qMin(l1, l2);
    return (lighter + 0.05) / (darker + 0.05);
}

QString resolveEffectiveEditorThemeMode(const QString &appThemeId, bool isDarkAppTheme) {
    if (isDarkAppTheme)
        return QStringLiteral("dark");
    const QString id = appThemeId.trimmed().toLower();
    if (id.contains(QLatin1String("dark")))
        return QStringLiteral("dark");
    if (id.contains(QLatin1String("green")))
        return QStringLiteral("light-green");
    if (id.contains(QLatin1String("yellow")))
        return QStringLiteral("light-yellow");
    return QStringLiteral("light");
}

} // namespace quesail
