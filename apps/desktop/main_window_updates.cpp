// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window_updates.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/version.hpp"
#include "update_center_dialog.hpp"

#include <QApplication>
#include <QStatusBar>
#include <QToolButton>

namespace quesail::ui {

MainWindowUpdatesController::MainWindowUpdatesController(QWidget *owner,
                                                         QStatusBar *statusBar,
                                                         Callbacks callbacks,
                                                         QObject *parent)
    : QObject(parent ? parent : owner),
      owner_(owner),
      callbacks_(std::move(callbacks)),
      service_(new quesail::UpdateService(quesail::versionString(), this)) {
    if (statusBar) {
        auto *pill = new QToolButton(statusBar);
        pill->setObjectName(QStringLiteral("statusUpdateReadyPill"));
        pill->setAutoRaise(true);
        pill->setCursor(Qt::PointingHandCursor);
        pill->hide();
        connect(pill, &QToolButton::clicked, this, [this] { openUpdateCenter(0); });
        statusBar->addPermanentWidget(pill);
        statusPill_ = pill;
    }

    connect(service_, &quesail::UpdateService::stateChanged, this, &MainWindowUpdatesController::updateStatusPill);
    connect(service_, &quesail::UpdateService::appUpdateReadyToRestart, this,
            [this](const QString &, const QString &) { updateStatusPill(); });

    refreshTheme();
    updateStatusPill();
}

void MainWindowUpdatesController::scheduleStartupCheck() {
    if (service_)
        service_->schedulePeriodicChecks(15000);
}

void MainWindowUpdatesController::openUpdateCenter(int initialTab) {
    if (!owner_ || !service_)
        return;
    const int dirty = callbacks_.dirtyTabCount ? callbacks_.dirtyTabCount() : 0;
    const int active = callbacks_.activeTaskCount ? callbacks_.activeTaskCount() : 0;
    UpdateCenterDialog dlg(service_, dirty, active, initialTab, owner_);
    connect(&dlg, &UpdateCenterDialog::openDriverManagerRequested, this, [this] {
        if (callbacks_.openDriverManager)
            callbacks_.openDriverManager();
    });
    connect(&dlg, &UpdateCenterDialog::requestAppRestartForUpdate, this,
            &MainWindowUpdatesController::handleRestartAndUpdate);
    if (service_->lastCheckedEpochMs() == 0 && !service_->isChecking())
        service_->checkAll(true);
    dlg.exec();
}

void MainWindowUpdatesController::handleRestartAndUpdate(const QString &stagedPath) {
    if (callbacks_.saveSessionBeforeRestart && !callbacks_.saveSessionBeforeRestart()) {
        quesail::ui::MessageDialog::warning(owner_,
                                            quesail::trText(QStringLiteral("无法重启更新")),
                                            quesail::trText(QStringLiteral("保存当前工作区现场失败，已取消重启。")));
        return;
    }
    QString err;
    if (!service_->launchAppSelfUpdate(stagedPath, &err)) {
        quesail::ui::MessageDialog::warning(owner_,
                                            quesail::trText(QStringLiteral("启动更新失败")),
                                            err.isEmpty() ? quesail::trText(QStringLiteral("无法启动独立更新程序。")) : err);
        return;
    }
    if (callbacks_.quitApplication)
        callbacks_.quitApplication();
}

void MainWindowUpdatesController::updateStatusPill() {
    if (!statusPill_ || !service_)
        return;
    const int ready = service_->readyCount();
    const int total = service_->totalAvailableCount();
    if (ready > 0) {
        statusPill_->setText(quesail::trText(QString("更新就绪 (%1)")).arg(ready));
        statusPill_->setProperty("pillKind", QStringLiteral("ready"));
        statusPill_->show();
    } else if (total > 0) {
        statusPill_->setText(quesail::trText(QString("发现更新 (%1)")).arg(total));
        statusPill_->setProperty("pillKind", QStringLiteral("info"));
        statusPill_->show();
    } else {
        statusPill_->hide();
    }
    refreshTheme();
}

void MainWindowUpdatesController::refreshTheme() {
    if (!statusPill_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const bool ready = statusPill_->property("pillKind").toString() == QLatin1String("ready");
    statusPill_->setStyleSheet(QStringLiteral(
        "QToolButton#statusUpdateReadyPill { background:%1; color:%2; border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }"
        "QToolButton#statusUpdateReadyPill:hover { border:1px solid %2; }")
        .arg(ready ? c.badgeDevBg : c.accentSoft,
             ready ? c.badgeDevFg : c.accent));
}

std::unique_ptr<MainWindowUpdatesController> createMainWindowUpdatesController(
    QWidget *owner,
    QStatusBar *statusBar,
    std::function<int()> dirtyTabCount,
    std::function<int()> activeTaskCount,
    std::function<bool()> saveSessionBeforeRestart,
    std::function<void()> openDriverManager) {
    MainWindowUpdatesController::Callbacks cb;
    cb.dirtyTabCount = std::move(dirtyTabCount);
    cb.activeTaskCount = std::move(activeTaskCount);
    cb.saveSessionBeforeRestart = std::move(saveSessionBeforeRestart);
    cb.openDriverManager = std::move(openDriverManager);
    cb.quitApplication = [] { QApplication::quit(); };
    return std::make_unique<MainWindowUpdatesController>(owner, statusBar, std::move(cb), owner);
}

} // namespace quesail::ui
