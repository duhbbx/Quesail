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
    root->setContentsMargins(20, 18, 20, 18);
    root->setSpacing(14);

    // Top Header: 更新中心 [N 项可用更新]             [↻ 更新全部] [×]
    auto *header = new QHBoxLayout;
    header->setSpacing(10);
    headerTitle_ = new QLabel(quesail::trText(QStringLiteral("更新中心")), this);
    headerTitle_->setObjectName(QStringLiteral("updateCenterTitle"));
    headerBadge_ = new QLabel(this);
    headerBadge_->setObjectName(QStringLiteral("updateCenterHeaderBadge"));
    header->addWidget(headerTitle_);
    header->addWidget(headerBadge_);
    header->addStretch(1);

    updateAllBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("更新全部")), this);
    updateAllBtn_->setObjectName(QStringLiteral("updateCenterUpdateAllBtn"));
    header->addWidget(updateAllBtn_);

    closeBtn_ = new QToolButton(this);
    closeBtn_->setObjectName(QStringLiteral("updateCenterCloseBtn"));
    closeBtn_->setAutoRaise(true);
    closeBtn_->setText(QStringLiteral("×"));
    closeBtn_->setFixedSize(28, 28);
    closeBtn_->setToolTip(quesail::trText(QStringLiteral("关闭")));
    header->addWidget(closeBtn_);
    root->addLayout(header);

    // Underline Tab Bar: Quesail | 驱动与组件 | JDBC | 更新日志
    auto *tabBarRow = new QHBoxLayout;
    tabBarRow->setContentsMargins(0, 0, 0, 0);
    tabBarRow->setSpacing(20);
    for (int i = 0; i < 4; ++i) {
        auto *btn = new QToolButton(this);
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
    root->addLayout(tabBarRow);

    // Outer rounded content card matching reference screenshot
    contentCard_ = new QFrame(this);
    contentCard_->setObjectName(QStringLiteral("updateCenterContentCard"));
    auto *cardLay = new QVBoxLayout(contentCard_);
    cardLay->setContentsMargins(18, 16, 18, 16);
    stack_ = new QStackedWidget(contentCard_);
    cardLay->addWidget(stack_);
    root->addWidget(contentCard_, 1);

    appTab_ = new UpdateCenterAppTab(service_, dirtyTabCount_, activeTaskCount_, stack_);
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

    connect(closeBtn_, &QToolButton::clicked, this, &QDialog::reject);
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
        updateAllBtn_->setEnabled(true);
    } else {
        headerBadge_->setText(quesail::trText(QStringLiteral("已是最新")));
        updateAllBtn_->setEnabled(false);
    }

    auto formatTab = [](const QString &label, int count) {
        return count > 0 ? QStringLiteral("%1  %2").arg(label).arg(count) : label;
    };
    tabButtons_[0]->setText(formatTab(QStringLiteral("Quesail"), appCount));
    tabButtons_[1]->setText(formatTab(quesail::trText(QStringLiteral("驱动与组件")), compCount));
    tabButtons_[2]->setText(formatTab(QStringLiteral("JDBC"), jdbcCount));
    tabButtons_[3]->setText(quesail::trText(QStringLiteral("更新日志")));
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
    const QString dialogCss = QStringLiteral(
        "QDialog#updateCenterDialog { background: %1; }"
        "QLabel#updateCenterTitle { font-size: 20px; font-weight: 700; color: %2; }"
        "QLabel#updateCenterHeaderBadge { background: %3; color: %4; border-radius: 11px; padding: 3px 10px; font-size: 12px; font-weight: 600; }"
        "QFrame#updateCenterContentCard { background: %5; border: 1px solid %6; border-radius: 12px; }"
        "QPushButton#updateCenterUpdateAllBtn { background: %2; color: %5; border: none; border-radius: 8px; padding: 6px 14px; font-weight: 600; }"
        "QPushButton#updateCenterUpdateAllBtn:disabled { background: %7; color: %8; }"
        "QToolButton#updateCenterCloseBtn { border: none; background: transparent; color: %4; font-size: 18px; border-radius: 6px; }"
        "QToolButton#updateCenterCloseBtn:hover { background: %9; color: %2; }")
                                  .arg(c.bgCanvas, c.textPrimary, c.bgSubtle, c.textSecondary,
                                       c.bgSurface, c.border, c.bgDisabled, c.textDisabled, c.bgHover);
    if (styleSheet() != dialogCss)
        setStyleSheet(dialogCss);

    updateAllBtn_->setIcon(quesail::ui::quickActionIcon(
        quesail::ui::QuickActionIcon::Refresh, false, QColor(updateAllBtn_->isEnabled() ? c.bgSurface : c.textDisabled)));

    for (int i = 0; i < 4; ++i) {
        const bool active = (i == activeTab_);
        const QString tabCss = QStringLiteral(
            "QToolButton { border: none; border-bottom: 2px solid %1; background: transparent; "
            "color: %2; font-size: 13px; font-weight: %3; padding: 6px 4px; }"
            "QToolButton:hover { color: %4; }")
                                   .arg(active ? c.textPrimary : QStringLiteral("transparent"),
                                        active ? c.textPrimary : c.textSecondary,
                                        active ? QStringLiteral("700") : QStringLiteral("500"),
                                        c.textPrimary);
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
