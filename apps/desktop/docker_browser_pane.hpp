// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class DockerBrowserPane final : public QWidget {
    Q_OBJECT
public:
    explicit DockerBrowserPane(const quesail::ConnectionProfile &profile, QWidget *parent = nullptr);
    void refreshAll();

private:
    void runContainerAction(const QString &action);
    void loadSelectedLogs();

    quesail::ConnectionProfile profile_;
    QLabel *statusLabel_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QTableWidget *containersTable_ = nullptr;
    QTableWidget *imagesTable_ = nullptr;
    QPlainTextEdit *logsEdit_ = nullptr;
};

} // namespace quesail::ui
