// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/git_workspace.hpp"

#include <QDialog>
#include <QVector>
#include <functional>

class QLabel;
class QTableView;
class SqlDiffView;

class GitFileHistoryDialog final : public QDialog {
    Q_OBJECT

public:
    explicit GitFileHistoryDialog(const QString &repoRoot,
                                  const QString &relativePath,
                                  quesail::DatabaseKind dialect = quesail::DatabaseKind::PostgreSQL,
                                  QWidget *parent = nullptr);
    ~GitFileHistoryDialog() override;

    std::function<void(const QString &sqlContent, const QString &title)> openRevisionRequested;
    std::function<void()> fileRestored;

private:
    class HistoryModel;

    void loadHistory();
    void loadDiffForSelection();
    void openSelectedRevision();
    void restoreSelectedRevision();

    QString repoRoot_;
    QString relativePath_;
    quesail::DatabaseKind dialect_;

    QTableView *table_ = nullptr;
    HistoryModel *model_ = nullptr;
    SqlDiffView *diffView_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPushButton *openBtn_ = nullptr;
    QPushButton *restoreBtn_ = nullptr;

    quesail::Cancellation cancel_;
    quint64 generation_ = 0;
};
