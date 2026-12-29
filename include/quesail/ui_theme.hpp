// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#ifdef QT_GUI_LIB
#include <QColor>
#endif

namespace quesail {

/**
 * Semantic color tokens for desktop UI chrome (menus, toolbars, dialogs, tabs, cards, grids, badges).
 */
struct ThemeColorTokens {
    QString bgCanvas;
    QString bgSurface;
    QString bgSubtle;
    QString bgToolbar;
    QString bgPanelHeader;
    QString bgHover;
    QString bgSelected;
    QString bgSelectedStrong;
    QString bgPressed;
    QString bgDisabled;
    QString border;
    QString borderSubtle;
    QString borderToolbar;
    QString borderFocus;
    QString textPrimary;
    QString textSecondary;
    QString textMuted;
    QString textDisabled;
    QString textSelected;
    QString accent;
    QString accentHover;
    QString accentSoft;
    QString accentBorder;
    QString accentText;
    QString accentDisabledBg;
    QString accentDisabledFg;
    QString tabInactiveBg;
    QString tabSelectedText;
    QString tabSelectedBorder;
    QString scrollTrack;
    QString scrollHandle;
    QString danger;
    QString dangerHover;
    QString warning;
    QString success;
    QString badgeProdBg;
    QString badgeProdFg;
    QString badgeStagingBg;
    QString badgeStagingFg;
    QString badgeTestBg;
    QString badgeTestFg;
    QString badgeDevBg;
    QString badgeDevFg;
    QString menuPopupBg;
    QString menuPopupSelectedBg;
    QString menuPopupSelectedFg;
    QString toolbarPopupSelectedBg;
    QString toolbarPopupSelectedFg;
};

/**
 * Semantic color tokens for the SQL / JSON / Log editor and read-only SQL viewport.
 */
struct ThemeEditorTokens {
    QString background;
    QString foreground;
    QString currentLineBg;
    QString selectionBg;
    QString selectionFg;
    QString gutterBg;
    QString gutterText;
    QString gutterMarker;
    QString gutterErrorMarker;
    QString gutterWarningMarker;
    QString gutterBreakpoint;
    QString gutterBookmark;
    QString keyword;
    QString stringLiteral;
    QString number;
    QString comment;
    QString operatorSymbol;
    QString identifierSchema;
    QString identifierAlias;
    QString functionName;
    QString variableName;
    QString quotedIdentifier;
    QString errorText;
    QString errorUnderline;
    QString errorBg;
    QString warningUnderline;
    QString warningBg;
    QString pairBg;
    QString diffHighlightBg;
    QString debugLineBg;
    QString foldBadgeBg;
    QString foldBadgeFg;
    QString prefixColumn;
    QString statementFrameBorder;
    QString statementFrameBg;
};

/**
 * Complete theme specification loaded from built-in or external JSON theme packs.
 */
struct ThemeSpec {
    QString id;
    QString name;
    QString description;
    QString author;
    int version = 1;
    bool isDark = false;
    ThemeColorTokens colors;
    ThemeEditorTokens editor;
};

/**
 * Returns the canonical built-in theme IDs ("light", "dark", "light-yellow", "light-green").
 */
QStringList builtinThemeIds();

/**
 * Returns all available themes (built-ins in order, followed by registered custom themes sorted by id).
 */
QVector<ThemeSpec> availableThemes();

/**
 * Looks up a theme specification by ID (falls back to "light" for unknown IDs).
 */
ThemeSpec themeSpecById(const QString &id);

/**
 * Returns true if id matches any built-in or registered custom theme.
 */
bool hasTheme(const QString &id);

/**
 * Normalizes a persisted theme setting ("system"/"auto" -> "system", known theme IDs lowercased, otherwise "light").
 */
QString normalizeThemeSetting(const QString &setting);

/**
 * Resolves a persisted theme setting (which may be "system"/"auto") into an active theme ID.
 */
QString resolveThemeId(const QString &setting, bool osDark);

/**
 * Returns the currently active theme ID (defaults to "light").
 */
QString currentThemeId();

/**
 * Activates a theme by ID (unknown IDs normalize to "light").
 */
void setCurrentThemeId(const QString &id);

/**
 * Returns the ThemeSpec of the currently active theme.
 */
ThemeSpec activeThemeSpec();

/**
 * Lock-free monotonically increasing counter incremented whenever the active theme changes.
 */
std::uint64_t activeThemeGeneration();

/**
 * Parses and validates a JSON theme pack, filling optional omitted tokens from the light or dark baseline.
 */
bool parseThemeSpecJson(const QByteArray &jsonBytes, ThemeSpec &outSpec, QString *error = nullptr);

/**
 * Serializes a ThemeSpec as formatted JSON suitable as a starter template for external authoring.
 */
QByteArray exportThemeSpecJson(const ThemeSpec &spec);

/**
 * Validates and registers (or replaces) a custom theme JSON pack in memory.
 */
bool registerCustomThemeJson(const QByteArray &jsonBytes, QString *outId = nullptr, QString *error = nullptr);

/**
 * Loads all `*.json` theme packs from `dirPath` (excluding schema/template files). Returns number loaded.
 */
int loadExternalThemesFromDirectory(const QString &dirPath, QString *error = nullptr);

/**
 * Removes all registered custom themes (built-ins remain).
 */
void resetCustomThemes();
double computeWcagContrastRatioRgb(int r1, int g1, int b1, int r2, int g2, int b2);
QString resolveEffectiveEditorThemeMode(const QString &appThemeId, bool isDarkAppTheme);
#ifdef QT_GUI_LIB
inline double computeWcagContrastRatio(const QColor &fg, const QColor &bg) {
    if (!fg.isValid() || !bg.isValid())
        return 1.0;
    return computeWcagContrastRatioRgb(fg.red(), fg.green(), fg.blue(),
                                       bg.red(), bg.green(), bg.blue());
}
inline bool hasSufficientChartContrast(const QColor &barColor,
                                       const QColor &backgroundColor,
                                       double minRatio = 3.0) {
    return computeWcagContrastRatio(barColor, backgroundColor) >= qMax(1.0, minRatio);
}
inline bool verifyThemeContrastAccessibility(const QColor &foreground,
                                             const QColor &background,
                                             double minContrastRatio = 4.5) {
    return computeWcagContrastRatio(foreground, background) >= qMax(1.0, minContrastRatio);
}
#endif

} // namespace quesail

Q_DECLARE_METATYPE(quesail::ThemeSpec)
