// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "update_center_dialog.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "update_center_app_tab.hpp"
#include "update_center_changelog_tab.hpp"
#include "update_center_components_tab.hpp"
#include "update_dialog.hpp"

#include <QDesktopServices>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QScopedValueRollback>
#include <QStackedWidget>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

namespace {
constexpr auto kReleasesPageUrl = "https://github.com/duhbbx/Quesail/releases";
} // namespace

UpdateCenterDialog::UpdateCenterDialog(quesail::UpdateService *service,
                                       int dirtyTabCount,
                                       int activeTaskCount,
                                       int initialTab,
                                       QWidget *parent)
    : QDialog(parent),
      service_(service),
      dirtyTabCount_(dirtyTabCount),
      activeTaskCount_(activeTaskCount),
      activeTab_(qBound(0, initialTab, 3)) {
    setObjectName(QStringLiteral("updateCenterDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("更新中心")));
    setMinimumSize(720, 520);
    resize(800, 580);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Edge-to-edge surface header bar matching Quesail theme chrome.
    headerBar_ = new QFrame(this);
    headerBar_->setObjectName(QStringLiteral("updateCenterHeaderBar"));
    auto *headerBarLay = new QVBoxLayout(headerBar_);
    headerBarLay->setContentsMargins(0, 0, 0, 0);
    headerBarLay->setSpacing(0);

    // Top Header: 更新中心 [N 项可用更新]             [↻ 更新全部]
    auto *header = new QHBoxLayout;
    header->setContentsMargins(20, 16, 20, 8);
    header->setSpacing(10);
    headerTitle_ = new QLabel(quesail::trText(QStringLiteral("更新中心")), headerBar_);
    headerTitle_->setObjectName(QStringLiteral("updateCenterTitle"));
    headerBadge_ = new QLabel(headerBar_);
    headerBadge_->setObjectName(QStringLiteral("updateCenterHeaderBadge"));
    headerBadge_->setAlignment(Qt::AlignCenter);
    headerBadge_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    headerBadge_->setContentsMargins(0, 0, 0, 0);
    header->addWidget(headerTitle_);
    header->addWidget(headerBadge_, 0, Qt::AlignVCenter);
    header->addStretch(1);

    updateAllBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("更新全部")), headerBar_);
    updateAllBtn_->setObjectName(QStringLiteral("updateCenterUpdateAllBtn"));
    updateAllBtn_->setProperty("primary", true);
    header->addWidget(updateAllBtn_);
    headerBarLay->addLayout(header);

    // Underline Tab Bar: Quesail | 驱动与组件 | JDBC | 更新日志
    auto *tabBarRow = new QHBoxLayout;
    tabBarRow->setContentsMargins(16, 0, 16, 0);
    tabBarRow->setSpacing(4);
    for (int i = 0; i < 4; ++i) {
        auto *btn = new QToolButton(headerBar_);
        btn->setObjectName(QStringLiteral("updateCenterTab_%1").arg(i));
        btn->setCheckable(true);
        btn->setAutoRaise(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setMinimumHeight(34);
        tabButtons_[std::size_t(i)] = btn;
        tabBarRow->addWidget(btn);
        connect(btn, &QToolButton::clicked, this, [this, i] { setCurrentTab(i); });
    }
    tabBarRow->addStretch(1);
    headerBarLay->addLayout(tabBarRow);
    root->addWidget(headerBar_);

    // Transparent content container directly on bgCanvas (avoids double-bordered cards).
    contentCard_ = new QFrame(this);
    contentCard_->setObjectName(QStringLiteral("updateCenterContentCard"));
    auto *cardLay = new QVBoxLayout(contentCard_);
    cardLay->setContentsMargins(20, 16, 20, 18);
    stack_ = new QStackedWidget(contentCard_);
    cardLay->addWidget(stack_);
    root->addWidget(contentCard_, 1);

    appTab_ = new UpdateCenterAppTab(service_, stack_);
    componentsTab_ = new UpdateCenterComponentsTab(
        service_,
        quesail::UpdateItemCategory::Component,
        quesail::trText(QStringLiteral("驱动与组件")),
        quesail::trText(QStringLiteral("管理独立 Worker、原生库与运行时组件更新，支持后台预下载。")),
        stack_);
    jdbcTab_ = new UpdateCenterComponentsTab(
        service_,
        quesail::UpdateItemCategory::Jdbc,
        quesail::trText(QStringLiteral("JDBC 驱动")),
        quesail::trText(QStringLiteral("仅显示已安装且存在新版本的托管 JDBC 驱动。")),
        stack_);
    changelogTab_ = new UpdateCenterChangelogTab(service_, stack_);

    stack_->addWidget(appTab_);
    stack_->addWidget(componentsTab_);
    stack_->addWidget(jdbcTab_);
    stack_->addWidget(changelogTab_);

    connect(updateAllBtn_, &QPushButton::clicked, this, &UpdateCenterDialog::updateAll);

    connect(appTab_, &UpdateCenterAppTab::checkRequested, this, [this] {
        if (service_)
            service_->checkAll(true);
    });
    connect(appTab_, &UpdateCenterAppTab::openOfflineVerifierRequested, this, &UpdateCenterDialog::openOfflineVerifier);
    connect(appTab_, &UpdateCenterAppTab::openDownloadPageRequested, this, &UpdateCenterDialog::openReleasePage);
    connect(appTab_, &UpdateCenterAppTab::restartAndUpdateRequested, this, [this](const QString &stagedPath) {
        emit requestAppRestartForUpdate(stagedPath);
        accept();
    });

    connect(componentsTab_, &UpdateCenterComponentsTab::checkRequested, this, [this] {
        if (service_)
            service_->checkAll(true);
    });
    connect(componentsTab_, &UpdateCenterComponentsTab::openDriverManagerRequested, this, [this] {
        emit openDriverManagerRequested();
        accept();
    });

    connect(jdbcTab_, &UpdateCenterComponentsTab::checkRequested, this, [this] {
        if (service_)
            service_->checkAll(true);
    });
    connect(jdbcTab_, &UpdateCenterComponentsTab::openDriverManagerRequested, this, [this] {
        emit openDriverManagerRequested();
        accept();
    });

    connect(changelogTab_, &UpdateCenterChangelogTab::checkRequested, this, [this] {
        if (service_)
            service_->checkAll(true);
    });
    connect(changelogTab_, &UpdateCenterChangelogTab::openReleasePageRequested, this, &UpdateCenterDialog::openReleasePage);

    if (service_) {
        connect(service_, &quesail::UpdateService::stateChanged, this, &UpdateCenterDialog::refreshAll);
        connect(service_, &quesail::UpdateService::itemChanged, this, [this](const QString &) { refreshAll(); });
        connect(service_, &quesail::UpdateService::changelogChanged, this, [this] {
            if (changelogTab_)
                changelogTab_->refresh();
        });
    }

    setCurrentTab(activeTab_);
    refreshAll();
    applyTheme();
}

void UpdateCenterDialog::setCurrentTab(int index) {
    activeTab_ = qBound(0, index, 3);
    stack_->setCurrentIndex(activeTab_);
    for (int i = 0; i < 4; ++i)
        tabButtons_[std::size_t(i)]->setChecked(i == activeTab_);
    applyTheme();
}

int UpdateCenterDialog::currentTab() const {
    return activeTab_;
}

void UpdateCenterDialog::refreshAll() {
    updateTabBadges();
    if (appTab_)
        appTab_->refresh();
    if (componentsTab_)
        componentsTab_->refresh();
    if (jdbcTab_)
        jdbcTab_->refresh();
    if (changelogTab_)
        changelogTab_->refresh();

    if (updateAllPendingAppRestart_ && service_) {
        const bool busy = service_->availableCount(quesail::UpdateItemCategory::Component) > 0 &&
                          std::any_of(service_->componentItems().cbegin(), service_->componentItems().cend(),
                                      [](const quesail::UpdateItem &i) {
                                          return i.state == quesail::UpdateItemState::Downloading ||
                                                 i.state == quesail::UpdateItemState::Verifying ||
                                                 i.state == quesail::UpdateItemState::Applying;
                                      });
        const bool jdbcBusy = std::any_of(service_->jdbcItems().cbegin(), service_->jdbcItems().cend(),
                                          [](const quesail::UpdateItem &i) {
                                              return i.state == quesail::UpdateItemState::Downloading ||
                                                     i.state == quesail::UpdateItemState::Verifying ||
                                                     i.state == quesail::UpdateItemState::Applying;
                                          });
        if (!busy && !jdbcBusy &&
            service_->appItem().state == quesail::UpdateItemState::ReadyToApply &&
            !service_->appItem().stagedPath.isEmpty()) {
            updateAllPendingAppRestart_ = false;
            emit requestAppRestartForUpdate(service_->appItem().stagedPath);
            accept();
        }
    }
}

void UpdateCenterDialog::updateTabBadges() {
    if (!service_)
        return;
    const int appCount = service_->availableCount(quesail::UpdateItemCategory::App);
    const int compCount = service_->availableCount(quesail::UpdateItemCategory::Component);
    const int jdbcCount = service_->availableCount(quesail::UpdateItemCategory::Jdbc);
    const int total = appCount + compCount + jdbcCount;

    if (total > 0) {
        headerBadge_->setText(quesail::trText(QString("%1 项可用更新")).arg(total));
        headerBadge_->setProperty("hasUpdates", true);
        updateAllBtn_->setEnabled(true);
    } else {
        headerBadge_->setText(quesail::trText(QStringLiteral("已是最新")));
        headerBadge_->setProperty("hasUpdates", false);
        updateAllBtn_->setEnabled(false);
    }

    auto formatTab = [](const QString &label, int count) {
        return count > 0 ? QStringLiteral("%1  %2").arg(label).arg(count) : label;
    };
    tabButtons_[0]->setText(formatTab(QStringLiteral("Quesail"), appCount));
    tabButtons_[1]->setText(formatTab(quesail::trText(QStringLiteral("驱动与组件")), compCount));
    tabButtons_[2]->setText(formatTab(QStringLiteral("JDBC"), jdbcCount));
    tabButtons_[3]->setText(quesail::trText(QStringLiteral("更新日志")));
    applyTheme();
}

void UpdateCenterDialog::updateAll() {
    if (!service_)
        return;
    // 1. Apply/download JDBC & Component updates first
    bool anyDeferred = false;
    for (const auto &it : service_->jdbcItems()) {
        if (it.state == quesail::UpdateItemState::ReadyToApply) {
            service_->applyComponentOrJdbcUpdate(it.id);
            anyDeferred = true;
        } else if (it.state == quesail::UpdateItemState::Available || it.state == quesail::UpdateItemState::Failed) {
            service_->downloadItem(it.id);
            anyDeferred = true;
        }
    }
    for (const auto &it : service_->componentItems()) {
        if (it.state == quesail::UpdateItemState::ReadyToApply) {
            service_->applyComponentOrJdbcUpdate(it.id);
            anyDeferred = true;
        } else if (it.state == quesail::UpdateItemState::Available || it.state == quesail::UpdateItemState::Failed) {
            service_->downloadItem(it.id);
            anyDeferred = true;
        }
    }
    // 2. App self-update last (restarts immediately if ready and no component ops are running)
    const auto &app = service_->appItem();
    if (app.state == quesail::UpdateItemState::ReadyToApply && !app.stagedPath.isEmpty()) {
        if (!anyDeferred) {
            emit requestAppRestartForUpdate(app.stagedPath);
            accept();
        } else {
            updateAllPendingAppRestart_ = true;
        }
    } else if (app.state == quesail::UpdateItemState::Available || app.state == quesail::UpdateItemState::Failed) {
        service_->downloadItem(app.id);
    }
}

void UpdateCenterDialog::openOfflineVerifier() {
    if (!service_)
        return;
    UpdateDialog legacy(service_->currentVersion(), dirtyTabCount_, activeTaskCount_, this);
    legacy.exec();
}

void UpdateCenterDialog::openReleasePage() {
    QDesktopServices::openUrl(QUrl(QString::fromLatin1(kReleasesPageUrl)));
}

void UpdateCenterDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event && (event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::PaletteChange)) {
        applyTheme();
    }
}

void UpdateCenterDialog::applyTheme() {
    if (applyingTheme_)
        return;
    const QScopedValueRollback<bool> guard(applyingTheme_, true);

    const auto &c = quesail::activeThemeSpec().colors;
    const bool hasUpdates = headerBadge_->property("hasUpdates").toBool();
    const QString badgeBg = hasUpdates ? c.accentSoft : c.badgeDevBg;
    const QString badgeFg = hasUpdates ? c.accent : c.badgeDevFg;
    const QString dialogCss = QStringLiteral(
        "QDialog#updateCenterDialog { background: %1; }"
        "QFrame#updateCenterHeaderBar { background: %2; border: none; border-bottom: 1px solid %3; }"
        "QLabel#updateCenterTitle { font-size: 18px; font-weight: 700; color: %4; }"
        "QFrame#updateCenterContentCard { background: transparent; border: none; }"
        "QPushButton#updateCenterUpdateAllBtn { background: %5; color: %6; border: none; border-radius: 3px; padding: 6px 14px; font-weight: 600; }"
        "QPushButton#updateCenterUpdateAllBtn:hover { background: %7; }"
        "QPushButton#updateCenterUpdateAllBtn:disabled { background: %8; color: %9; }")
                                  .arg(c.bgCanvas, c.bgSurface, c.borderSubtle, c.textPrimary,
                                       c.accent, c.menuPopupSelectedFg, c.accentHover,
                                       c.accentDisabledBg, c.accentDisabledFg);
    if (styleSheet() != dialogCss)
        setStyleSheet(dialogCss);

    const QString badgeCss = QStringLiteral(
        "QLabel#updateCenterHeaderBadge { background: %1; color: %2; border: none; "
        "border-radius: 2px; padding: 3px 10px; font-size: 12px; font-weight: 600; }")
                                 .arg(badgeBg, badgeFg);
    if (headerBadge_->styleSheet() != badgeCss)
        headerBadge_->setStyleSheet(badgeCss);
    headerBadge_->adjustSize();
    headerBadge_->updateGeometry();

    updateAllBtn_->setIcon(quesail::ui::quickActionIcon(
        quesail::ui::QuickActionIcon::Refresh, false,
        QColor(updateAllBtn_->isEnabled() ? c.menuPopupSelectedFg : c.accentDisabledFg)));

    for (int i = 0; i < 4; ++i) {
        const bool active = (i == activeTab_);
        const QString tabCss = active
            ? QStringLiteral(
                  "QToolButton { border: none; border-radius: 0px; border-bottom: 2px solid %1; "
                  "background: transparent; color: %2; font-size: 13px; font-weight: 600; padding: 8px 12px; }")
                  .arg(c.tabSelectedBorder, c.tabSelectedText)
            : QStringLiteral(
                  "QToolButton { border: none; border-radius: 0px; border-bottom: 2px solid transparent; "
                  "background: transparent; color: %1; font-size: 13px; font-weight: 500; padding: 8px 12px; }"
                  "QToolButton:hover { color: %2; background: %3; border-top-left-radius: 0px; border-top-right-radius: 0px; }")
                  .arg(c.textSecondary, c.textPrimary, c.bgHover);
        if (tabButtons_[std::size_t(i)]->styleSheet() != tabCss)
            tabButtons_[std::size_t(i)]->setStyleSheet(tabCss);
    }

    if (appTab_)
        appTab_->applyTheme();
    if (componentsTab_)
        componentsTab_->applyTheme();
    if (jdbcTab_)
        jdbcTab_->applyTheme();
    if (changelogTab_)
        changelogTab_->applyTheme();
}
