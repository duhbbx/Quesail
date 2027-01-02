// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/session_sentinel.hpp"
#include <QFrame>
#include <functional>

class QLabel;
class QMainWindow;
class QStatusBar;
class QToolButton;
class QWidget;

namespace quesail::ui {

class PerfStatusBadge;

class UncleanExitBanner final : public QFrame {
    Q_OBJECT
public:
    UncleanExitBanner(const quesail::SessionSentinelInfo &info,
                      bool safeModeActive,
                      QWidget *parent = nullptr);

    void setHandlers(std::function<void()> onExportBundle,
                     std::function<void()> onViewDetails);

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyThemeStyle();

    quesail::SessionSentinelInfo info_;
    bool safeModeActive_ = false;
    QLabel *messageLabel_ = nullptr;
    std::function<void()> onExportBundle_;
    std::function<void()> onViewDetails_;
};

void setPendingSessionSentinelInfo(const quesail::SessionSentinelInfo &info);
quesail::SessionSentinelInfo pendingSessionSentinelInfo();

bool exportDiagnosticBundleWithDialog(QWidget *parent,
                                      const QString &dataDir,
                                      const QString &appVersion,
                                      const QString &workspaceSummaryJson = {});

PerfStatusBadge *installMainWindowObservability(QMainWindow *window,
                                                QStatusBar *statusBar,
                                                const QString &dataDir,
                                                bool showBadge,
                                                bool safeModeActive,
                                                std::function<void()> openPerfCenter,
                                                std::function<QString()> workspaceSummaryProvider = {});

} // namespace quesail::ui
