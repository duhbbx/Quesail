// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "top_utility_toolbar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <cmath>

namespace quesail::ui {
namespace {

enum class UtilityGlyph {
    Update,
    SidebarLeft,
    Tasks,
    QueryLibrary,
    ScriptRepo,
    History,
    Ai,
    Theme,
    GitHub,
    ExpandLeft,
    ExpandRight,
    Settings
};

constexpr auto kExpandedSettingKey = "ui/topUtilityToolbarExpanded";

QPixmap renderUtilityGlyph(UtilityGlyph glyph, const QColor &color, int sizePx = 18) {
    constexpr qreal dpr = 2.0;
    QPixmap pm(int(sizePx * dpr), int(sizePx * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);

    if (glyph == UtilityGlyph::GitHub) {
        QPixmap src(QStringLiteral(":/action-icons/github.png"));
        if (!src.isNull()) {
            const QPixmap scaled = src.scaled(int(sizePx * dpr), int(sizePx * dpr),
                                              Qt::KeepAspectRatio, Qt::SmoothTransformation);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.drawPixmap(QRectF(0.0, 0.0, qreal(sizePx), qreal(sizePx)), scaled,
                         QRectF(0.0, 0.0, qreal(scaled.width()), qreal(scaled.height())));
            p.setCompositionMode(QPainter::CompositionMode_SourceIn);
            p.fillRect(QRectF(0.0, 0.0, qreal(sizePx), qreal(sizePx)), color);
            return pm;
        }
    }

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.scale(sizePx / 24.0, sizePx / 24.0);

    QPen pen(color, 1.9, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);

    switch (glyph) {
    case UtilityGlyph::Update: {
        // Cloud with downward arrow
        QPainterPath cloud;
        cloud.moveTo(6.5, 16.5);
        cloud.cubicTo(4.0, 16.5, 2.5, 14.8, 2.5, 12.6);
        cloud.cubicTo(2.5, 10.6, 3.9, 9.0, 5.9, 8.7);
        cloud.cubicTo(6.6, 5.8, 9.1, 3.8, 12.1, 3.8);
        cloud.cubicTo(15.3, 3.8, 18.0, 6.1, 18.4, 9.2);
        cloud.cubicTo(20.2, 9.5, 21.5, 11.0, 21.5, 12.8);
        cloud.cubicTo(21.5, 14.9, 19.9, 16.5, 17.8, 16.5);
        p.drawPath(cloud);
        p.drawLine(QPointF(12.0, 11.5), QPointF(12.0, 19.5));
        p.drawLine(QPointF(9.0, 16.8), QPointF(12.0, 19.8));
        p.drawLine(QPointF(15.0, 16.8), QPointF(12.0, 19.8));
        break;
    }
    case UtilityGlyph::SidebarLeft: {
        // Window with left navigation sidebar
        QPainterPath frame;
        frame.addRoundedRect(QRectF(3.5, 4.5, 17.0, 15.0), 2.4, 2.4);
        p.drawPath(frame);
        p.drawLine(QPointF(9.0, 4.5), QPointF(9.0, 19.5));
        p.drawLine(QPointF(5.4, 8.5), QPointF(7.3, 8.5));
        p.drawLine(QPointF(5.4, 11.5), QPointF(7.3, 11.5));
        break;
    }
    case UtilityGlyph::Tasks: {
        // Document with downward arrow
        QPainterPath doc;
        doc.moveTo(6.0, 3.0);
        doc.lineTo(14.5, 3.0);
        doc.lineTo(19.0, 7.5);
        doc.lineTo(19.0, 20.0);
        doc.cubicTo(19.0, 20.6, 18.6, 21.0, 18.0, 21.0);
        doc.lineTo(6.0, 21.0);
        doc.cubicTo(5.4, 21.0, 5.0, 20.6, 5.0, 20.0);
        doc.lineTo(5.0, 4.0);
        doc.cubicTo(5.0, 3.4, 5.4, 3.0, 6.0, 3.0);
        p.drawPath(doc);
        p.drawLine(QPointF(12.0, 10.0), QPointF(12.0, 17.0));
        p.drawLine(QPointF(9.3, 14.5), QPointF(12.0, 17.2));
        p.drawLine(QPointF(14.7, 14.5), QPointF(12.0, 17.2));
        break;
    }
    case UtilityGlyph::QueryLibrary: {
        // Book with bookmark ribbon
        QPainterPath book;
        book.addRoundedRect(QRectF(5.0, 3.0, 14.0, 18.0), 2.2, 2.2);
        p.drawPath(book);
        p.drawLine(QPointF(5.0, 17.0), QPointF(19.0, 17.0));
        QPainterPath mark;
        mark.moveTo(10.0, 3.0);
        mark.lineTo(10.0, 11.2);
        mark.lineTo(12.5, 9.4);
        mark.lineTo(15.0, 11.2);
        mark.lineTo(15.0, 3.0);
        p.drawPath(mark);
        break;
    }
    case UtilityGlyph::ScriptRepo: {
        // Tree branching to two folders (SQL files / repository)
        p.drawLine(QPointF(5.0, 4.0), QPointF(5.0, 17.0));
        p.drawLine(QPointF(5.0, 7.5), QPointF(9.5, 7.5));
        p.drawLine(QPointF(5.0, 17.0), QPointF(9.5, 17.0));
        QPainterPath f1;
        f1.moveTo(10.0, 5.0);
        f1.lineTo(13.0, 5.0);
        f1.lineTo(14.4, 6.4);
        f1.lineTo(19.5, 6.4);
        f1.lineTo(19.5, 10.6);
        f1.lineTo(10.0, 10.6);
        f1.closeSubpath();
        p.drawPath(f1);
        QPainterPath f2;
        f2.moveTo(10.0, 14.4);
        f2.lineTo(13.0, 14.4);
        f2.lineTo(14.4, 15.8);
        f2.lineTo(19.5, 15.8);
        f2.lineTo(19.5, 20.0);
        f2.lineTo(10.0, 20.0);
        f2.closeSubpath();
        p.drawPath(f2);
        break;
    }
    case UtilityGlyph::History: {
        // Clock with counter-clockwise arrow
        p.drawArc(QRectF(4.0, 4.0, 16.0, 16.0), 150 * 16, -290 * 16);
        p.drawLine(QPointF(3.5, 5.5), QPointF(4.5, 9.6));
        p.drawLine(QPointF(4.5, 9.6), QPointF(8.6, 8.6));
        p.drawLine(QPointF(12.0, 8.0), QPointF(12.0, 12.2));
        p.drawLine(QPointF(12.0, 12.2), QPointF(15.2, 14.0));
        break;
    }
    case UtilityGlyph::Ai: {
        // Minimal robot head with antenna
        p.drawLine(QPointF(12.0, 4.0), QPointF(12.0, 7.5));
        p.drawEllipse(QPointF(12.0, 3.5), 1.0, 1.0);
        p.drawRoundedRect(QRectF(4.5, 7.5, 15.0, 11.5), 3.0, 3.0);
        p.drawLine(QPointF(2.5, 13.0), QPointF(4.5, 13.0));
        p.drawLine(QPointF(19.5, 13.0), QPointF(21.5, 13.0));
        p.setBrush(color);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(9.2, 13.2), 1.35, 1.35);
        p.drawEllipse(QPointF(14.8, 13.2), 1.35, 1.35);
        break;
    }
    case UtilityGlyph::Theme: {
        // Crescent moon with top-right rays
        QPainterPath outer;
        outer.addEllipse(QPointF(10.5, 13.5), 6.2, 6.2);
        QPainterPath cutout;
        cutout.addEllipse(QPointF(13.2, 11.0), 5.0, 5.0);
        p.drawPath(outer.subtracted(cutout));
        p.drawLine(QPointF(15.0, 4.0), QPointF(15.0, 5.8));
        p.drawLine(QPointF(18.6, 5.4), QPointF(17.4, 6.6));
        p.drawLine(QPointF(20.2, 9.0), QPointF(18.5, 9.0));
        break;
    }
    case UtilityGlyph::ExpandLeft: {
        p.drawLine(QPointF(11.5, 7.5), QPointF(7.0, 12.0));
        p.drawLine(QPointF(7.0, 12.0), QPointF(11.5, 16.5));
        p.drawLine(QPointF(16.8, 7.5), QPointF(12.3, 12.0));
        p.drawLine(QPointF(12.3, 12.0), QPointF(16.8, 16.5));
        break;
    }
    case UtilityGlyph::ExpandRight: {
        p.drawLine(QPointF(7.2, 7.5), QPointF(11.7, 12.0));
        p.drawLine(QPointF(11.7, 12.0), QPointF(7.2, 16.5));
        p.drawLine(QPointF(12.5, 7.5), QPointF(17.0, 12.0));
        p.drawLine(QPointF(17.0, 12.0), QPointF(12.5, 16.5));
        break;
    }
    case UtilityGlyph::Settings: {
        // 8-tooth gear cog
        QPainterPath gear;
        constexpr int teeth = 8;
        constexpr qreal rOuter = 9.2;
        constexpr qreal rInner = 6.9;
        for (int i = 0; i < teeth * 4; ++i) {
            const qreal angle = i * (2.0 * 3.141592653589793 / (teeth * 4)) - 3.141592653589793 / 2.0;
            const int phase = i % 4;
            const qreal r = (phase == 0 || phase == 1) ? rOuter : rInner;
            const qreal x = 12.0 + std::cos(angle) * r;
            const qreal y = 12.0 + std::sin(angle) * r;
            if (i == 0) gear.moveTo(x, y);
            else gear.lineTo(x, y);
        }
        gear.closeSubpath();
        p.drawPath(gear);
        p.drawEllipse(QPointF(12.0, 12.0), 3.0, 3.0);
        break;
    }
    case UtilityGlyph::GitHub:
        break;
    }
    return pm;
}

class UtilityToolButton final : public QToolButton {
public:
    UtilityToolButton(UtilityGlyph glyph, const QString &objectName, QWidget *parent)
        : QToolButton(parent), glyph_(glyph) {
        setObjectName(objectName);
        setAutoRaise(true);
        setCursor(Qt::PointingHandCursor);
        setIconSize(QSize(18, 18));
        setToolButtonStyle(Qt::ToolButtonIconOnly);
        setProperty("utilityActive", false);
        setProperty("utilityPill", false);
        setFixedHeight(28);
    }

    void setGlyph(UtilityGlyph glyph) {
        if (glyph_ == glyph)
            return;
        glyph_ = glyph;
        refreshIcon();
    }

    void setActive(bool active) {
        if (active_ == active)
            return;
        active_ = active;
        setProperty("utilityActive", active);
        if (style()) {
            style()->unpolish(this);
            style()->polish(this);
        }
        update();
    }

    bool isActive() const { return active_; }

    void setDotColor(const QColor &color) {
        dotColor_ = color;
        update();
    }

    QSize sizeHint() const override {
        if (toolButtonStyle() == Qt::ToolButtonIconOnly) {
            return QSize(objectName() == QLatin1String("utilityExpandToggle") ? 24 : 26, 28);
        }
        const int iconW = icon().isNull() ? 0 : iconSize().width();
        QFont f = font();
        if (property("utilityPill").toBool())
            f.setWeight(QFont::DemiBold);
        const QFontMetrics fm(f);
        const int textW = text().isEmpty() ? 0 : qMax(fm.horizontalAdvance(text()), fm.boundingRect(text()).width());
        const int iconTextGap = (iconW > 0 && textW > 0) ? 4 : 0;
        const int hPad = property("utilityPill").toBool() ? 16 : 10;
        return QSize(iconW + iconTextGap + textW + hPad + 2, 28);
    }

    QSize minimumSizeHint() const override { return sizeHint(); }

    void refreshIcon(const QColor &overrideColor = QColor()) {
        const auto &c = quesail::activeThemeSpec().colors;
        const QColor fg = overrideColor.isValid()
            ? overrideColor
            : (active_ ? QColor(c.textPrimary) : QColor(c.textPrimary));
        fgColor_ = fg;
        setIcon(QIcon(renderUtilityGlyph(glyph_, fg, 18)));
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        QStyleOptionToolButton opt;
        initStyleOption(&opt);
        opt.text.clear();
        opt.icon = QIcon();
        opt.features &= ~QStyleOptionToolButton::MenuButtonPopup;
        if (style())
            style()->drawComplexControl(QStyle::CC_ToolButton, &opt, &p, this);

        const bool iconOnly = (toolButtonStyle() == Qt::ToolButtonIconOnly) || text().isEmpty();
        const QSize icSz = icon().isNull() ? QSize(0, 0) : iconSize();
        QFont f = font();
        if (property("utilityPill").toBool())
            f.setWeight(QFont::DemiBold);
        p.setFont(f);
        const QFontMetrics fm(f);
        const int textW = iconOnly ? 0 : qMax(fm.horizontalAdvance(text()), fm.boundingRect(text()).width());
        const int gap = (!iconOnly && icSz.width() > 0 && textW > 0) ? 4 : 0;
        const int totalW = icSz.width() + gap + textW;
        int x = (width() - totalW) / 2;

        if (icSz.width() > 0) {
            const int iy = (height() - icSz.height()) / 2;
            const QIcon::Mode mode = isEnabled() ? QIcon::Normal : QIcon::Disabled;
            icon().paint(&p, QRect(x, iy, icSz.width(), icSz.height()), Qt::AlignCenter, mode, QIcon::Off);
            x += icSz.width() + gap;
        }
        if (!iconOnly && textW > 0) {
            const auto &c = quesail::activeThemeSpec().colors;
            const QColor fg = fgColor_.isValid() ? fgColor_ : QColor(c.textPrimary);
            p.setPen(isEnabled() ? fg : QColor(c.textDisabled));
            p.drawText(QRect(x, 0, textW + 2, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
        }
        if (active_ && !property("utilityPill").toBool()) {
            const auto &c = quesail::activeThemeSpec().colors;
            const QColor dot = dotColor_.isValid() ? dotColor_ : QColor(c.accent);
            p.setPen(Qt::NoPen);
            p.setBrush(dot);
            p.drawEllipse(QPointF(width() * 0.5, height() - 2.0), 1.6, 1.6);
        }
    }

private:
    UtilityGlyph glyph_;
    bool active_ = false;
    QColor dotColor_;
    QColor fgColor_;
};

} // namespace

TopUtilityToolbar::TopUtilityToolbar(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("topUtilityToolbar"));
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(2, 0, 4, 0);
    layout->setSpacing(1);

    auto addBtn = [this, layout](UtilityGlyph glyph, const QString &objName) {
        auto *btn = new UtilityToolButton(glyph, objName, this);
        layout->addWidget(btn, 0, Qt::AlignVCenter);
        return btn;
    };

    updateBtn_ = addBtn(UtilityGlyph::Update, QStringLiteral("utilityUpdateButton"));
    updateBtn_->setProperty("utilityPill", true);
    updateBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    updateBtn_->setFixedHeight(28);
    updateBtn_->setIconSize(QSize(16, 16));

    navSidebarBtn_ = addBtn(UtilityGlyph::SidebarLeft, QStringLiteral("utilityNavSidebarButton"));
    tasksBtn_ = addBtn(UtilityGlyph::Tasks, QStringLiteral("utilityTasksButton"));
    queryLibraryBtn_ = addBtn(UtilityGlyph::QueryLibrary, QStringLiteral("utilityQueryLibraryButton"));
    scriptRepoBtn_ = addBtn(UtilityGlyph::ScriptRepo, QStringLiteral("utilityScriptRepoButton"));
    historyBtn_ = addBtn(UtilityGlyph::History, QStringLiteral("utilityHistoryButton"));
    aiBtn_ = addBtn(UtilityGlyph::Ai, QStringLiteral("openAiAssistant"));
    themeBtn_ = addBtn(UtilityGlyph::Theme, QStringLiteral("utilityThemeButton"));
    githubBtn_ = addBtn(UtilityGlyph::GitHub, QStringLiteral("utilityGitHubButton"));
    expandBtn_ = addBtn(UtilityGlyph::ExpandLeft, QStringLiteral("utilityExpandToggle"));
    settingsBtn_ = addBtn(UtilityGlyph::Settings, QStringLiteral("utilitySettingsButton"));

    connect(updateBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::updateRequested);
    connect(navSidebarBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::navigationSidebarRequested);
    connect(tasksBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::tasksRequested);
    connect(queryLibraryBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::queryLibraryRequested);
    connect(scriptRepoBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::scriptRepoRequested);
    connect(historyBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::historyRequested);
    connect(aiBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::aiRequested);
    connect(themeBtn_, &QToolButton::clicked, this, [this] { emit themeMenuRequested(themeBtn_); });
    connect(githubBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::githubRequested);
    connect(expandBtn_, &QToolButton::clicked, this, [this] { setExpanded(!expanded_, true); });
    connect(settingsBtn_, &QToolButton::clicked, this, &TopUtilityToolbar::settingsRequested);

    QSettings settings;
    expanded_ = settings.value(QString::fromLatin1(kExpandedSettingKey), false).toBool();

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    retranslate();
    applyExpansionState();
    refreshTheme();
}

void TopUtilityToolbar::setUpdateBadge(int readyCount, int availableCount) {
    const int nextReady = qMax(0, readyCount);
    const int nextAvailable = qMax(0, availableCount);
    if (nextReady == updateReadyCount_ && nextAvailable == updateAvailableCount_)
        return;
    updateReadyCount_ = nextReady;
    updateAvailableCount_ = nextAvailable;
    refreshUpdateLabel();
    refreshTheme();
    updateGeometry();
    emit layoutChanged();
}

void TopUtilityToolbar::setNavigationSidebarActive(bool active) {
    static_cast<UtilityToolButton *>(navSidebarBtn_)->setActive(active);
    navSidebarBtn_->setToolTip(active
        ? quesail::trText(QStringLiteral("收起左侧导航面板 (Ctrl+B)"))
        : quesail::trText(QStringLiteral("展开左侧导航面板 (Ctrl+B)")));
}

void TopUtilityToolbar::setTasksActive(bool active, int activeCount) {
    activeTaskCount_ = qMax(0, activeCount);
    static_cast<UtilityToolButton *>(tasksBtn_)->setActive(active || activeTaskCount_ > 0);
    if (activeTaskCount_ > 0) {
        tasksBtn_->setToolTip(quesail::trText(QStringLiteral("后台任务 (%1)")).arg(activeTaskCount_));
    } else {
        tasksBtn_->setToolTip(quesail::trText(QStringLiteral("后台任务")));
    }
}

void TopUtilityToolbar::setQueryLibraryActive(bool active) {
    static_cast<UtilityToolButton *>(queryLibraryBtn_)->setActive(active);
}

void TopUtilityToolbar::setScriptRepoActive(bool active) {
    static_cast<UtilityToolButton *>(scriptRepoBtn_)->setActive(active);
}

void TopUtilityToolbar::setHistoryActive(bool active) {
    static_cast<UtilityToolButton *>(historyBtn_)->setActive(active);
}

void TopUtilityToolbar::setAiActive(bool active) {
    static_cast<UtilityToolButton *>(aiBtn_)->setActive(active);
}

void TopUtilityToolbar::setExpanded(bool expanded, bool persist) {
    if (expanded_ == expanded)
        return;
    expanded_ = expanded;
    if (persist) {
        QSettings settings;
        settings.setValue(QString::fromLatin1(kExpandedSettingKey), expanded_);
    }
    applyExpansionState();
    refreshTheme();
    updateGeometry();
    emit layoutChanged();
}

void TopUtilityToolbar::applyExpansionState() {
    const Qt::ToolButtonStyle mode = expanded_ ? Qt::ToolButtonTextBesideIcon : Qt::ToolButtonIconOnly;
    const QList<QToolButton *> toggleable{
        navSidebarBtn_, tasksBtn_, queryLibraryBtn_, scriptRepoBtn_, historyBtn_,
        aiBtn_, themeBtn_, githubBtn_, settingsBtn_
    };
    for (auto *btn : toggleable) {
        btn->setToolButtonStyle(mode);
        btn->setProperty("utilityExpanded", expanded_);
        if (btn->style()) {
            btn->style()->unpolish(btn);
            btn->style()->polish(btn);
        }
        btn->updateGeometry();
    }
    static_cast<UtilityToolButton *>(expandBtn_)->setGlyph(
        expanded_ ? UtilityGlyph::ExpandRight : UtilityGlyph::ExpandLeft);
    expandBtn_->setToolTip(expanded_
        ? quesail::trText(QStringLiteral("收起工具栏标签"))
        : quesail::trText(QStringLiteral("展开工具栏标签")));
    updateGeometry();
}

void TopUtilityToolbar::refreshUpdateLabel() {
    const int count = updateReadyCount_ > 0 ? updateReadyCount_ : updateAvailableCount_;
    if (count > 0) {
        updateBtn_->setText(quesail::trText(QStringLiteral("更新 (%1)")).arg(count));
    } else {
        updateBtn_->setText(quesail::trText(QStringLiteral("更新")));
    }
    updateBtn_->setProperty("updateState",
        updateReadyCount_ > 0 ? QStringLiteral("ready")
                              : (updateAvailableCount_ > 0 ? QStringLiteral("available") : QStringLiteral("idle")));
    if (updateBtn_->style()) {
        updateBtn_->style()->unpolish(updateBtn_);
        updateBtn_->style()->polish(updateBtn_);
    }
    updateBtn_->updateGeometry();
}

void TopUtilityToolbar::retranslate() {
    refreshUpdateLabel();
    updateBtn_->setToolTip(quesail::trText(QStringLiteral("检查应用与驱动更新")));
    navSidebarBtn_->setText(quesail::trText(QStringLiteral("导航")));
    navSidebarBtn_->setToolTip(static_cast<UtilityToolButton *>(navSidebarBtn_)->isActive()
        ? quesail::trText(QStringLiteral("收起左侧导航面板 (Ctrl+B)"))
        : quesail::trText(QStringLiteral("展开左侧导航面板 (Ctrl+B)")));
    tasksBtn_->setText(quesail::trText(QStringLiteral("后台任务")));
    if (activeTaskCount_ > 0) {
        tasksBtn_->setToolTip(quesail::trText(QStringLiteral("后台任务 (%1)")).arg(activeTaskCount_));
    } else {
        tasksBtn_->setToolTip(quesail::trText(QStringLiteral("后台任务")));
    }
    queryLibraryBtn_->setText(quesail::trText(QStringLiteral("SQL 库")));
    queryLibraryBtn_->setToolTip(quesail::trText(QStringLiteral("SQL 库")));
    scriptRepoBtn_->setText(quesail::trText(QStringLiteral("脚本仓库")));
    scriptRepoBtn_->setToolTip(quesail::trText(QStringLiteral("脚本仓库")));
    historyBtn_->setText(quesail::trText(QStringLiteral("历史")));
    historyBtn_->setToolTip(quesail::trText(QStringLiteral("执行历史")));
    aiBtn_->setText(quesail::trText(QStringLiteral("AI")));
    aiBtn_->setToolTip(quesail::trText(QStringLiteral("AI 助手")));
    themeBtn_->setText(quesail::trText(QStringLiteral("主题")));
    themeBtn_->setToolTip(quesail::trText(QStringLiteral("界面主题")));
    githubBtn_->setText(QStringLiteral("GitHub"));
    githubBtn_->setToolTip(quesail::trText(QStringLiteral("打开 GitHub 仓库")));
    settingsBtn_->setText(quesail::trText(QStringLiteral("设置")));
    settingsBtn_->setToolTip(quesail::trText(QStringLiteral("首选项")));
    expandBtn_->setToolTip(expanded_
        ? quesail::trText(QStringLiteral("收起工具栏标签"))
        : quesail::trText(QStringLiteral("展开工具栏标签")));
}

void TopUtilityToolbar::refreshTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor normalIcon(c.textPrimary);
    const QColor pillIcon = (updateReadyCount_ > 0)
        ? QColor(c.badgeDevFg)
        : (updateAvailableCount_ > 0 ? QColor(c.accentText) : QColor(c.textPrimary));

    static_cast<UtilityToolButton *>(updateBtn_)->refreshIcon(pillIcon);
    const QList<QToolButton *> standardButtons{
        navSidebarBtn_, tasksBtn_, queryLibraryBtn_, scriptRepoBtn_, historyBtn_,
        aiBtn_, themeBtn_, githubBtn_, expandBtn_, settingsBtn_
    };
    for (auto *raw : standardButtons) {
        auto *btn = static_cast<UtilityToolButton *>(raw);
        btn->refreshIcon(normalIcon);
        btn->setDotColor(QColor(c.accent));
    }
    static_cast<UtilityToolButton *>(tasksBtn_)->setDotColor(
        activeTaskCount_ > 0 ? QColor(c.accent) : QColor(c.textPrimary));
    update();
}

void TopUtilityToolbar::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!event)
        return;
    if (event->type() == QEvent::LanguageChange) {
        retranslate();
        updateGeometry();
        emit layoutChanged();
    } else if (event->type() == QEvent::PaletteChange ||
               event->type() == QEvent::ApplicationPaletteChange) {
        refreshTheme();
    }
}

} // namespace quesail::ui
