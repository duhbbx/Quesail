// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_project_bar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/project_scope.hpp"
#include "quesail/ui_theme.hpp"

#include <QAction>
#include <QEvent>
#include <QHBoxLayout>
#include <QMenu>
#include <QPaintEvent>
#include <QPainter>
#include <QPixmap>
#include <QStyle>
#include <algorithm>

namespace {

QColor resolveBadgeColor(const QString &colorKey) {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString key = colorKey.trimmed().toLower();
    if (key == QLatin1String("dev"))
        return QColor(c.badgeDevFg);
    if (key == QLatin1String("test"))
        return QColor(c.badgeTestFg);
    if (key == QLatin1String("prod"))
        return QColor(c.badgeProdFg);
    if (key == QLatin1String("info"))
        return QColor(c.accentText);
    if (key == QLatin1String("neutral"))
        return QColor(c.textMuted);
    return QColor(c.accent);
}

} // namespace

QIcon projectBadgeDotIcon(const QString &colorKey, int sizePx) {
    const int dpr = 2;
    const int px = qMax(6, sizePx) * dpr;
    QPixmap pm(px, px);
    pm.fill(Qt::transparent);
    QPainter painter(&pm);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(resolveBadgeColor(colorKey));
    const qreal pad = 2.0 * dpr;
    painter.drawEllipse(QRectF(pad, pad, px - pad * 2.0, px - pad * 2.0));
    pm.setDevicePixelRatio(dpr);
    return QIcon(pm);
}

QString projectBadgeColorDisplayName(const QString &colorKey) {
    const QString key = colorKey.trimmed().toLower();
    if (key == QLatin1String("dev"))
        return quesail::trText(QStringLiteral("开发绿"));
    if (key == QLatin1String("test"))
        return quesail::trText(QStringLiteral("测试黄"));
    if (key == QLatin1String("prod"))
        return quesail::trText(QStringLiteral("生产红"));
    if (key == QLatin1String("info"))
        return quesail::trText(QStringLiteral("信息蓝"));
    if (key == QLatin1String("neutral"))
        return quesail::trText(QStringLiteral("中性灰"));
    return quesail::trText(QStringLiteral("默认主题色"));
}

NavigationProjectBar::NavigationProjectBar(QWidget *parent) : QFrame(parent) {
    setObjectName(QStringLiteral("navigationProjectBar"));
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 2);
    layout->setSpacing(4);

    switcherBtn_ = new quesail::ui::Button({}, QStringLiteral("navProjectSwitcherBtn"), this);
    switcherBtn_->setProperty("i18nSkip", true);
    switcherBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    switcherBtn_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    switcherBtn_->setIconSize(QSize(12, 12));
    switcherBtn_->setCursor(Qt::PointingHandCursor);
    switcherBtn_->setToolTip(quesail::trText(QStringLiteral("切换当前连接项目或全局视图")));

    switcherMenu_ = new quesail::ui::ToolbarMenu(switcherBtn_, Qt::AlignLeft);
    switcherMenu_->setObjectName(QStringLiteral("navProjectSwitcherMenu"));
    switcherMenu_->setMinimumWidth(200);

    connect(switcherBtn_, &QToolButton::clicked, this, [this] {
        rebuildMenu();
        switcherMenu_->togglePopup();
    });

    layout->addWidget(switcherBtn_, 1);
    syncButtonAppearance();
}

void NavigationProjectBar::setState(const QVector<quesail::ConnectionProject> &projects,
                                    const QVector<quesail::ConnectionProfile> &allProfiles,
                                    const QString &activeProjectId) {
    projects_ = projects;
    allProfiles_ = allProfiles;
    activeProjectId_ = activeProjectId;
    syncButtonAppearance();
}

void NavigationProjectBar::refreshTheme() {
    syncButtonAppearance();
    if (style()) {
        style()->unpolish(this);
        style()->polish(this);
    }
    update();
}

void NavigationProjectBar::openPopup() {
    if (!switcherMenu_)
        return;
    rebuildMenu();
    switcherMenu_->togglePopup();
}

void NavigationProjectBar::paintEvent(QPaintEvent *event) {
    QFrame::paintEvent(event);
    const auto *active = quesail::findConnectionProject(projects_, activeProjectId_);
    if (!active || (!active->highlightWindowAccent && !active->defaultReadOnly))
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const bool alertTone = active->defaultReadOnly ||
                           active->badgeColorKey.compare(QLatin1String("prod"), Qt::CaseInsensitive) == 0;
    QColor bg(alertTone ? c.badgeProdBg : c.accentSoft);
    bg.setAlphaF(alertTone ? 0.35 : 0.25);
    const QColor stripe(alertTone ? c.badgeProdFg : c.accent);
    QPainter painter(this);
    painter.fillRect(rect(), bg);
    painter.fillRect(QRect(0, 0, 3, height()), stripe);
}

void NavigationProjectBar::changeEvent(QEvent *event) {
    QFrame::changeEvent(event);
    if (event->type() == QEvent::LanguageChange || event->type() == QEvent::PaletteChange)
        syncButtonAppearance();
}

void NavigationProjectBar::syncButtonAppearance() {
    if (!switcherBtn_)
        return;
    const auto *active = quesail::findConnectionProject(projects_, activeProjectId_);
    if (!active) {
        switcherBtn_->setIcon(projectBadgeDotIcon(QStringLiteral("neutral"), 10));
        switcherBtn_->setText(
            quesail::trText(QStringLiteral("全部连接（%1）")).arg(int(allProfiles_.size())));
        switcherBtn_->setToolTip(
            quesail::trText(QStringLiteral("当前显示全部全局与项目连接，点击可切换或管理项目")));
    } else {
        const int visCount = int(quesail::visibleConnectionsForProject(
            allProfiles_, projects_, active->id).size());
        QStringList tags;
        QStringList tooltipLines;
        tooltipLines.push_back(quesail::trText(QStringLiteral("当前项目：%1")).arg(active->name));
        if (active->defaultReadOnly) {
            tags.push_back(quesail::trText(QStringLiteral("只读")));
            tooltipLines.push_back(quesail::trText(QStringLiteral("已启用默认只读护栏")));
        }
        if (active->lockScopeTransfer) {
            tags.push_back(quesail::trText(QStringLiteral("锁定")));
            tooltipLines.push_back(quesail::trText(QStringLiteral("已锁定连接作用域，禁止移出或拖出")));
        }
        QString display = quesail::trText(QStringLiteral("%1（%2）")).arg(active->name).arg(visCount);
        if (!tags.isEmpty())
            display += QStringLiteral(" [") + tags.join(QStringLiteral("/")) + QLatin1Char(']');
        switcherBtn_->setIcon(projectBadgeDotIcon(active->badgeColorKey, 10));
        switcherBtn_->setText(display);
        switcherBtn_->setToolTip(tooltipLines.join(QLatin1Char('\n')));
    }
    update();
}

void NavigationProjectBar::rebuildMenu() {
    if (!switcherMenu_)
        return;
    switcherMenu_->clear();

    auto *allAct = switcherMenu_->addAction(
        projectBadgeDotIcon(QStringLiteral("neutral"), 10),
        quesail::trText(QStringLiteral("全部连接（%1）")).arg(int(allProfiles_.size())),
        this, [this] { emit projectSelected(QString{}); });
    allAct->setObjectName(QStringLiteral("navProjectSelectAll"));
    allAct->setCheckable(true);
    allAct->setChecked(activeProjectId_.isEmpty());

    if (!projects_.isEmpty()) {
        switcherMenu_->addSeparator();
        QVector<quesail::ConnectionProject> sorted = projects_;
        std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
            if (a.lastOpenedMs != b.lastOpenedMs)
                return a.lastOpenedMs > b.lastOpenedMs;
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
        for (int i = 0; i < int(sorted.size()); ++i) {
            const auto &proj = sorted.at(i);
            const int cnt = int(quesail::visibleConnectionsForProject(
                allProfiles_, projects_, proj.id).size());
            auto *act = switcherMenu_->addAction(
                projectBadgeDotIcon(proj.badgeColorKey, 10),
                quesail::trText(QStringLiteral("%1（%2）")).arg(proj.name).arg(cnt),
                this, [this, pid = proj.id] { emit projectSelected(pid); });
            act->setCheckable(true);
            act->setChecked(activeProjectId_ == proj.id);
        }
    }

    switcherMenu_->addSeparator();
    if (!projects_.isEmpty()) {
        QMenu *newWinMenu = switcherMenu_->addMenu(
            quesail::trText(QStringLiteral("在新窗口打开项目")));
        newWinMenu->setObjectName(QStringLiteral("navProjectOpenInNewWindowMenu"));
        for (int i = 0; i < int(projects_.size()); ++i) {
            const auto &proj = projects_.at(i);
            auto *act = newWinMenu->addAction(
                projectBadgeDotIcon(proj.badgeColorKey, 10),
                proj.name, this, [this, pid = proj.id] {
                    emit openProjectInNewWindowRequested(pid);
                });
            act->setProperty("projectId", proj.id);
        }
        switcherMenu_->addSeparator();
    }
    auto *createAct = switcherMenu_->addAction(
        quesail::trText(QStringLiteral("新建项目")), this, [this] { emit createProjectRequested(); });
    createAct->setObjectName(QStringLiteral("navProjectCreateAction"));
    auto *manageAct = switcherMenu_->addAction(
        quesail::trText(QStringLiteral("管理项目")), this, [this] { emit manageProjectsRequested(); });
    manageAct->setObjectName(QStringLiteral("navProjectManageAction"));
}
