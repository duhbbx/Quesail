// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/update_service.hpp"

#include <QObject>
#include <QPointer>
#include <functional>
#include <memory>

class QStatusBar;
class QToolButton;
class QWidget;

namespace quesail::ui {

class MainWindowUpdatesController final : public QObject {
    Q_OBJECT

public:
    struct Callbacks {
        std::function<int()> dirtyTabCount;
        std::function<int()> activeTaskCount;
        std::function<bool()> saveSessionBeforeRestart;
        std::function<void()> openDriverManager;
        std::function<void()> quitApplication;
    };

    MainWindowUpdatesController(QWidget *owner,
                                QStatusBar *statusBar,
                                Callbacks callbacks,
                                QObject *parent = nullptr);

    void scheduleStartupCheck();
    void openUpdateCenter(int initialTab = 0);
    void refreshTheme();
    quesail::UpdateService *service() const { return service_; }

private:
    void updateStatusPill();
    void handleRestartAndUpdate(const QString &stagedPath);

    QWidget *owner_ = nullptr;
    Callbacks callbacks_;
    quesail::UpdateService *service_ = nullptr;
    QPointer<QToolButton> statusPill_;
};

std::unique_ptr<MainWindowUpdatesController> createMainWindowUpdatesController(
    QWidget *owner,
    QStatusBar *statusBar,
    std::function<int()> dirtyTabCount,
    std::function<int()> activeTaskCount,
    std::function<bool()> saveSessionBeforeRestart,
    std::function<void()> openDriverManager);

} // namespace quesail::ui
