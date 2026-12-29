// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/update_service.hpp"

#include <QDialog>
#include <array>

class QFrame;
class QLabel;
class QStackedWidget;
class QToolButton;
class UpdateCenterAppTab;
class UpdateCenterComponentsTab;
class UpdateCenterChangelogTab;

namespace quesail::ui {
class PushButton;
} // namespace quesail::ui

/**
 * @brief Unified Update Center dialog matching the tabbed header layout:
 *        Quesail app, Drivers & Components, JDBC drivers, and Changelog accordion.
 */
class UpdateCenterDialog final : public QDialog {
    Q_OBJECT

public:
    enum TabIndex {
        AppTab = 0,
        ComponentsTab = 1,
        JdbcTab = 2,
        ChangelogTab = 3
    };

    UpdateCenterDialog(quesail::UpdateService *service,
                       int dirtyTabCount,
                       int activeTaskCount,
                       int initialTab = AppTab,
                       QWidget *parent = nullptr);

    void setCurrentTab(int index);
    int currentTab() const;
    void refreshAll();
    void applyTheme();

signals:
    void openDriverManagerRequested();
    void requestAppRestartForUpdate(const QString &stagedPath);

protected:
    void changeEvent(QEvent *event) override;

private:
    void updateAll();
    void updateTabBadges();
    void openOfflineVerifier();
    void openReleasePage();

    quesail::UpdateService *service_ = nullptr;
    int dirtyTabCount_ = 0;
    int activeTaskCount_ = 0;
    bool updateAllPendingAppRestart_ = false;
    bool applyingTheme_ = false;
    int activeTab_ = AppTab;

    QLabel *headerTitle_ = nullptr;
    QLabel *headerBadge_ = nullptr;
    quesail::ui::PushButton *updateAllBtn_ = nullptr;
    QToolButton *closeBtn_ = nullptr;

    std::array<QToolButton *, 4> tabButtons_ = {};
    QFrame *contentCard_ = nullptr;
    QStackedWidget *stack_ = nullptr;

    UpdateCenterAppTab *appTab_ = nullptr;
    UpdateCenterComponentsTab *componentsTab_ = nullptr;
    UpdateCenterComponentsTab *jdbcTab_ = nullptr;
    UpdateCenterChangelogTab *changelogTab_ = nullptr;
};
