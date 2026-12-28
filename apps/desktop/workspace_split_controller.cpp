// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "workspace_split_controller.hpp"
#include "components.hpp"
#include "theme_style.hpp"
#include "workspace_tabs.hpp"
#include "quesail/i18n.hpp"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QMenu>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr const char *kSplitControllerProp = "quesailWorkspaceSplitController";

class DetachedWorkspaceWindow final : public QWidget {
public:
    DetachedWorkspaceWindow(QWidget *pane,
                            const QString &title,
                            const QIcon &icon,
                            std::function<void(DetachedWorkspaceWindow *, QWidget *)> onRedock,
                            QWidget *owner)
        : QWidget(owner, Qt::Window), pane_(pane), onRedock_(std::move(onRedock)) {
        setAttribute(Qt::WA_DeleteOnClose, true);
        setObjectName(QStringLiteral("detachedWorkspaceWindow"));
        setWindowTitle(title);
        if (!icon.isNull())
            setWindowIcon(icon);
        resize(960, 640);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(0, 0, 0, 0);
        root->setSpacing(0);

        auto *header = new QWidget(this);
        header->setObjectName(QStringLiteral("detachedWindowHeader"));
        auto *hl = new QHBoxLayout(header);
        hl->setContentsMargins(10, 4, 10, 4);
        hl->setSpacing(8);

        if (!icon.isNull()) {
            auto *iconLbl = new QLabel(header);
            iconLbl->setPixmap(icon.pixmap(QSize(16, 16)));
            hl->addWidget(iconLbl);
        }
        auto *titleLbl = new QLabel(title, header);
        titleLbl->setObjectName(QStringLiteral("sectionTitle"));
        titleLbl->setProperty("i18nSkip", true);
        hl->addWidget(titleLbl, 1);

        auto *redockBtn = new Button(quesail::trText(QStringLiteral("停靠回主窗口")),
                                     QStringLiteral("detachedWindowRedock"),
                                     QuickActionIcon::RestorePanel,
                                     header);
        hl->addWidget(redockBtn);
        root->addWidget(header);

        pane_->setParent(this);
        root->addWidget(pane_, 1);
        pane_->show();

        connect(redockBtn, &QToolButton::clicked, this, [this] { redockAndClose(); });
        applyTheme(this, quesail::activeThemeSpec());
    }

    QWidget *takePane() {
        if (!pane_)
            return nullptr;
        QWidget *p = pane_;
        pane_ = nullptr;
        if (layout())
            layout()->removeWidget(p);
        return p;
    }

    QString paneTitle() const { return windowTitle(); }
    QIcon paneIcon() const { return windowIcon(); }

    void redockAndClose() {
        if (redocked_)
            return;
        redocked_ = true;
        if (pane_ && onRedock_)
            onRedock_(this, pane_);
        close();
    }

protected:
    void closeEvent(QCloseEvent *event) override {
        if (!redocked_ && pane_ && onRedock_) {
            redocked_ = true;
            onRedock_(this, pane_);
        }
        QWidget::closeEvent(event);
    }

private:
    QPointer<QWidget> pane_;
    std::function<void(DetachedWorkspaceWindow *, QWidget *)> onRedock_;
    bool redocked_ = false;
};

} // namespace

WorkspaceSplitController *WorkspaceSplitController::attach(QWidget *workspaceHost,
                                                           WorkspaceTabs *primaryTabs) {
    if (!workspaceHost || !primaryTabs)
        return nullptr;
    if (auto *existing = forTabs(primaryTabs))
        return existing;
    return new WorkspaceSplitController(workspaceHost, primaryTabs);
}

WorkspaceSplitController *WorkspaceSplitController::forTabs(const WorkspaceTabs *primaryTabs) {
    if (!primaryTabs)
        return nullptr;
    return qobject_cast<WorkspaceSplitController *>(
        primaryTabs->property(kSplitControllerProp).value<QObject *>());
}

WorkspaceSplitController::WorkspaceSplitController(QWidget *workspaceHost, WorkspaceTabs *primaryTabs)
    : QObject(primaryTabs), workspaceHost_(workspaceHost), primaryTabs_(primaryTabs) {
    primaryTabs_->setProperty(kSplitControllerProp, QVariant::fromValue(static_cast<QObject *>(this)));

    auto *hostLayout = workspaceHost_->layout();
    if (!hostLayout)
        return;

    const int idx = hostLayout->indexOf(primaryTabs_);
    splitHost_ = new QSplitter(Qt::Horizontal, workspaceHost_);
    splitHost_->setObjectName(QStringLiteral("workspaceDualSplitter"));
    splitHost_->setChildrenCollapsible(false);
    splitHost_->setHandleWidth(2);

    if (idx >= 0) {
        if (auto *box = qobject_cast<QBoxLayout *>(hostLayout)) {
            box->removeWidget(primaryTabs_);
            splitHost_->addWidget(primaryTabs_);
            box->insertWidget(idx, splitHost_, 1);
        } else {
            hostLayout->removeWidget(primaryTabs_);
            splitHost_->addWidget(primaryTabs_);
            hostLayout->addWidget(splitHost_);
        }
    } else {
        splitHost_->addWidget(primaryTabs_);
        hostLayout->addWidget(splitHost_);
    }

    secondaryTabs_ = new QTabWidget(splitHost_);
    secondaryTabs_->setObjectName(QStringLiteral("secondaryWorkspaceTabs"));
    secondaryTabs_->setDocumentMode(true);
    secondaryTabs_->setTabsClosable(true);
    secondaryTabs_->setMovable(true);
    if (auto *bar = secondaryTabs_->tabBar()) {
        bar->setObjectName(QStringLiteral("secondaryWorkspaceTabBar"));
        bar->setExpanding(false);
        bar->setUsesScrollButtons(true);
        bar->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(bar, &QWidget::customContextMenuRequested, this,
                [this](const QPoint &pos) { showSecondaryTabContextMenu(pos); });
    }
    secondaryTabs_->hide();
    splitHost_->addWidget(secondaryTabs_);
    splitHost_->setStretchFactor(0, 1);
    splitHost_->setStretchFactor(1, 1);

    connect(secondaryTabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (QWidget *pane = secondaryTabs_->widget(index))
            moveBackToPrimary(pane);
    });
}

void WorkspaceSplitController::ensureSecondaryVisible() {
    if (!splitHost_ || !secondaryTabs_)
        return;
    if (!secondaryTabs_->isVisible()) {
        secondaryTabs_->show();
        const int total = splitHost_->orientation() == Qt::Horizontal
                              ? qMax(600, splitHost_->width())
                              : qMax(400, splitHost_->height());
        splitHost_->setSizes(QList<int>{total / 2, total / 2});
    }
}

void WorkspaceSplitController::hideSecondaryIfEmpty() {
    if (secondaryTabs_ && secondaryTabs_->count() == 0 && secondaryTabs_->isVisible())
        secondaryTabs_->hide();
}

void WorkspaceSplitController::splitToSecondary(QWidget *pane, Qt::Orientation orientation) {
    if (!pane || !primaryTabs_ || !secondaryTabs_ || !splitHost_)
        return;
    if (secondaryTabs_->indexOf(pane) >= 0) {
        splitHost_->setOrientation(orientation);
        secondaryTabs_->setCurrentWidget(pane);
        return;
    }
    const int pIdx = primaryTabs_->indexOf(pane);
    if (pIdx < 0)
        return;

    const QString title = primaryTabs_->tabText(pIdx);
    const QIcon icon = primaryTabs_->tabIcon(pIdx);
    primaryTabs_->removeTab(pIdx);

    splitHost_->setOrientation(orientation);
    const int sIdx = secondaryTabs_->addTab(pane, icon, title);
    secondaryTabs_->setCurrentIndex(sIdx);
    pane->show();
    ensureSecondaryVisible();
    emit splitStateChanged();
}

void WorkspaceSplitController::moveBackToPrimary(QWidget *pane) {
    if (!pane || !primaryTabs_ || !secondaryTabs_)
        return;
    const int sIdx = secondaryTabs_->indexOf(pane);
    if (sIdx < 0)
        return;
    const QString title = secondaryTabs_->tabText(sIdx);
    const QIcon icon = secondaryTabs_->tabIcon(sIdx);
    secondaryTabs_->removeTab(sIdx);

    const int pIdx = primaryTabs_->insertWorkspace(pane, icon, title);
    primaryTabs_->setCurrentIndex(pIdx);
    hideSecondaryIfEmpty();
    emit splitStateChanged();
}

void WorkspaceSplitController::toggleSplitOrientation() {
    if (!splitHost_)
        return;
    splitHost_->setOrientation(
        splitHost_->orientation() == Qt::Horizontal ? Qt::Vertical : Qt::Horizontal);
    emit splitStateChanged();
}

void WorkspaceSplitController::mergeAllSplitTabs() {
    if (!secondaryTabs_)
        return;
    while (secondaryTabs_->count() > 0)
        moveBackToPrimary(secondaryTabs_->widget(0));
}

QWidget *WorkspaceSplitController::detachToWindow(QWidget *pane) {
    if (!pane || !primaryTabs_)
        return nullptr;

    QString title;
    QIcon icon;
    if (const int pIdx = primaryTabs_->indexOf(pane); pIdx >= 0) {
        title = primaryTabs_->tabText(pIdx);
        icon = primaryTabs_->tabIcon(pIdx);
        primaryTabs_->removeTab(pIdx);
    } else if (secondaryTabs_) {
        if (const int sIdx = secondaryTabs_->indexOf(pane); sIdx >= 0) {
            title = secondaryTabs_->tabText(sIdx);
            icon = secondaryTabs_->tabIcon(sIdx);
            secondaryTabs_->removeTab(sIdx);
            hideSecondaryIfEmpty();
        } else {
            return nullptr;
        }
    }

    auto *win = new DetachedWorkspaceWindow(
        pane, title, icon,
        [this](DetachedWorkspaceWindow *w, QWidget *hosted) {
            if (redocking_ || !primaryTabs_ || !hosted)
                return;
            redocking_ = true;
            const QString t = w->paneTitle();
            const QIcon ic = w->paneIcon();
            w->takePane();
            const int idx = primaryTabs_->insertWorkspace(hosted, ic, t);
            primaryTabs_->setCurrentIndex(idx);
            detachedWindows_.removeAll(w);
            redocking_ = false;
            emit splitStateChanged();
        },
        workspaceHost_ ? workspaceHost_->window() : nullptr);
    detachedWindows_.append(win);
    win->show();
    emit splitStateChanged();
    return win;
}

void WorkspaceSplitController::redockWindow(QWidget *window) {
    if (auto *detached = dynamic_cast<DetachedWorkspaceWindow *>(window))
        detached->redockAndClose();
}

void WorkspaceSplitController::redockAllWindows() {
    const auto copy = detachedWindows_;
    for (int i = 0; i < copy.size(); ++i) {
        if (copy.at(i))
            redockWindow(copy.at(i));
    }
    detachedWindows_.clear();
}

bool WorkspaceSplitController::isSplitVisible() const {
    return secondaryTabs_ && secondaryTabs_->isVisible();
}

int WorkspaceSplitController::secondaryTabCount() const {
    return secondaryTabs_ ? secondaryTabs_->count() : 0;
}

int WorkspaceSplitController::detachedWindowCount() const {
    int count = 0;
    for (int i = 0; i < detachedWindows_.size(); ++i) {
        if (detachedWindows_.at(i))
            ++count;
    }
    return count;
}

Qt::Orientation WorkspaceSplitController::splitOrientation() const {
    return splitHost_ ? splitHost_->orientation() : Qt::Horizontal;
}

void WorkspaceSplitController::showSecondaryTabContextMenu(const QPoint &pos) {
    if (!secondaryTabs_ || !secondaryTabs_->tabBar())
        return;
    const int idx = secondaryTabs_->tabBar()->tabAt(pos);
    if (idx < 0)
        return;
    QWidget *pane = secondaryTabs_->widget(idx);
    if (!pane)
        return;
    ContextMenu menu(secondaryTabs_);
    appendTabContextMenuActions(menu, pane, true);
    menu.execAt(secondaryTabs_->tabBar()->mapToGlobal(pos), secondaryTabs_->tabBar());
}

void WorkspaceSplitController::appendTabContextMenuActions(QMenu &menu, QWidget *pane, bool fromSecondary) {
    if (!pane)
        return;
    menu.addSeparator();
    if (!fromSecondary) {
        addIconAction(menu, QuickActionIcon::LayoutBeside, quesail::trText(QStringLiteral("向右分屏")),
                      this, [this, pane] { splitToSecondary(pane, Qt::Horizontal); })
            ->setObjectName(QStringLiteral("splitWorkspaceTabRight"));
        addIconAction(menu, QuickActionIcon::LayoutBelow, quesail::trText(QStringLiteral("向下分屏")),
                      this, [this, pane] { splitToSecondary(pane, Qt::Vertical); })
            ->setObjectName(QStringLiteral("splitWorkspaceTabDown"));
    } else {
        addIconAction(menu, QuickActionIcon::RestorePanel, quesail::trText(QStringLiteral("移回主工作区")),
                      this, [this, pane] { moveBackToPrimary(pane); })
            ->setObjectName(QStringLiteral("moveWorkspaceTabBack"));
        addIconAction(menu, QuickActionIcon::Refresh, quesail::trText(QStringLiteral("切换分屏方向")),
                      this, [this] { toggleSplitOrientation(); });
        addIconAction(menu, QuickActionIcon::Undo, quesail::trText(QStringLiteral("合并全部分屏标签")),
                      this, [this] { mergeAllSplitTabs(); });
    }
    addIconAction(menu, QuickActionIcon::MaximizePanel, quesail::trText(QStringLiteral("拆分为独立窗口")),
                  this, [this, pane] { detachToWindow(pane); })
        ->setObjectName(QStringLiteral("detachWorkspaceTab"));
}

} // namespace quesail::ui
