#pragma once

#include "quesail/ui_theme.hpp"
#include <QColor>
#include <QCoreApplication>
#include <QFont>
#include <QPalette>
#include <QProxyStyle>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <functional>
#include <optional>

class QApplication;
class QFrame;
class QLabel;
class QPainter;
class QPoint;
class QRect;
class QStyleOption;
class QWidget;

namespace quesail::ui {

enum class ThemeMode { Light, Dark };

struct UiRadius {
    static constexpr int None = 0;    // 工作区面板、QSplitter 子区、Tab、工具条、树/表项
    static constexpr int Micro = 2;   // 复选框、Badge、筛选 Chip、菜单/列表项、小图标按钮、滚动条
    static constexpr int Control = 3; // 按钮、输入框、下拉框、搜索框、进度条、QGroupBox、cardPanel、Tooltip、查找条
    static constexpr int Popup = 4;   // 顶层菜单、PopupSurface、下拉/补全浮层
};

struct ThemePalette {
    QString bgCanvas, bgSurface, bgSubtle, bgHover, bgSelected;
    QString border, borderFocus;
    QString textPrimary, textSecondary, textMuted;
    QString accent, accentHover, danger, warning, success;
    QString badgeProdBg, badgeProdFg;
    QString badgeStagingBg, badgeStagingFg;
    QString badgeTestBg, badgeTestFg;
    QString badgeDevBg, badgeDevFg;
};

void syncNativeWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec);
void syncNativeAppAppearance(const quesail::ThemeSpec &spec);
void configureMacPopupWindow(QWidget *window, bool visible);
void releaseMacWindowSurfaces(QWidget *window);
void trimMacHiddenWindowResources();
QStringList registerBundledAndCustomUiFonts(const QString &dataDirectory = {});
QStringList bundledUiFontFamilies();
QStringList cachedSystemFontFamilies(bool forceRefresh = false);
QString importCustomUiFontFile(const QString &sourcePath, const QString &dataDirectory, QString *error = nullptr);
QString currentUiFontFamily();
int currentUiFontSizePx();
void setActiveUiFont(const QString &family, int sizePx);
QFont adjustedFont(QFont base, qreal delta, qreal minSize = 9.0);
void applyRelativeFont(QWidget *widget, int deltaPx, bool bold = false, int minPx = 9);
QString resolvedUiFontFamilyCss(const QString &preferredFamily);
void installSelectableTipLabelsFilter(QApplication *app);

#ifdef Q_OS_MACOS
void syncMacWindowTitleBar(QWidget *window, const quesail::ThemeSpec &spec);
void syncMacAppAppearance(const quesail::ThemeSpec &spec);
void syncNativeMouseButtons(QWidget *anchor = nullptr, bool flushEvents = true);
void installNativeMouseSyncFilter(QCoreApplication *app);
void injectNativeRightMouseDownForTest(QWidget *target, const QPoint &localPos);
#endif

inline QString currentThemeId() { return quesail::currentThemeId(); }
inline void setCurrentThemeId(const QString &id) { quesail::setCurrentThemeId(id); }
inline quesail::ThemeSpec activeThemeSpec() { return quesail::activeThemeSpec(); }

inline ThemeMode currentThemeMode() {
    return quesail::activeThemeSpec().isDark ? ThemeMode::Dark : ThemeMode::Light;
}

inline void setCurrentThemeMode(ThemeMode mode) {
    quesail::setCurrentThemeId(mode == ThemeMode::Dark ? QStringLiteral("dark")
                                                       : QStringLiteral("light"));
}

bool detectSystemDarkTheme();
QString resolveThemeId(const QString &setting, std::optional<bool> osDarkOverride = std::nullopt);
ThemeMode resolveThemeMode(const QString &setting, std::optional<bool> osDarkOverride = std::nullopt);

void drawChevron(QPainter &painter, const QRect &bounds, const QColor &color, Qt::ArrowType arrow,
                 qreal maxHalfMajor = 3.5, qreal maxHalfMinor = 1.8);
QColor indicatorStrokeColor(const QStyleOption *option, const QWidget *widget, bool isMenu);
bool drawIndicatorPrimitive(QStyle::PrimitiveElement element, const QStyleOption *option,
                            QPainter *painter, const QWidget *widget);
bool resolveMenuStyleHint(QStyle::StyleHint hint, int &value);

class ChromeStyle : public QProxyStyle {
public:
    ChromeStyle();
    int styleHint(StyleHint hint, const QStyleOption *option = nullptr, const QWidget *widget = nullptr,
                  QStyleHintReturn *result = nullptr) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption *option = nullptr,
                    const QWidget *widget = nullptr) const override;
    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget = nullptr) const override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget = nullptr) const override;
    void drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                     const QWidget *widget = nullptr) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size,
                           const QWidget *widget = nullptr) const override;
};

ThemePalette themePaletteFromSpec(const quesail::ThemeSpec &spec);
ThemePalette themePalette(ThemeMode mode);
QString menuStyleSheet(const quesail::ThemeSpec &spec);
QString menuStyleSheet(ThemeMode mode);
QLabel *makeBadgeLabel(const QString &text, const QString &kind, QWidget *parent = nullptr);
void styleCardPanel(QFrame *frame, ThemeMode mode = currentThemeMode());
void styleFlatPanel(QFrame *frame, ThemeMode mode = currentThemeMode());
void styleToolbarStrip(QFrame *frame, ThemeMode mode = currentThemeMode());
QPalette buildThemePalette(const quesail::ThemeSpec &spec);
void bindThemeRefresh(QWidget *owner, std::function<void()> refresh);
void notifyThemeRefreshes();
QString themeCacheKey(const quesail::ThemeSpec &spec);
void applyTheme(QWidget *widget, const quesail::ThemeSpec &spec);
void applyTheme(QWidget *widget, ThemeMode mode);
void applyTheme(QWidget *widget);

} // namespace quesail::ui
