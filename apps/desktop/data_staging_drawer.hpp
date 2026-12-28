// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_staging_sql.hpp"

#include <QSet>
#include <QWidget>

class QCheckBox;
class QLabel;
class QSplitter;
class QTabWidget;
class QTreeWidget;
class SqlReadOnlyView;

namespace quesail::ui {

class Button;
class PushButton;

class DataStagingDrawer final : public QWidget {
    Q_OBJECT

public:
    explicit DataStagingDrawer(QWidget *parent = nullptr);

    void updatePreview(quesail::DatabaseKind dialect,
                       const quesail::TableDefinition &schema,
                       const QVector<quesail::DataRowChange> &rows);
    void setReadOnly(bool readOnly);
    QSet<int> selectedModelRows() const;
    int pendingRowCount() const { return preview_.items.size(); }

signals:
    void commitSelectedRequested(const QSet<int> &modelRows);
    void discardSelectedRequested(const QSet<int> &modelRows);
    void rowFocusRequested(int modelRow);
    void closeRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    void rebuildSelectedSql();
    void updateFieldDiffForCurrentRow();
    void updateActionStates();
    void applyThemeStyles();
    void updateSelectAllCheckState();

    quesail::StagedChangesPreview preview_;
    bool updatingChecks_ = false;
    bool readOnly_ = false;

    QLabel *insertedBadge_ = nullptr;
    QLabel *updatedBadge_ = nullptr;
    QLabel *deletedBadge_ = nullptr;
    QLabel *truncatedLabel_ = nullptr;
    QCheckBox *selectAllCheck_ = nullptr;
    Button *copySqlBtn_ = nullptr;
    Button *discardBtn_ = nullptr;
    PushButton *commitBtn_ = nullptr;
    Button *closeBtn_ = nullptr;

    QSplitter *splitter_ = nullptr;
    QTreeWidget *rowList_ = nullptr;
    QTabWidget *detailTabs_ = nullptr;
    ::SqlReadOnlyView *sqlView_ = nullptr;
    QTreeWidget *diffTree_ = nullptr;
    QString selectedCombinedSql_;
};

} // namespace quesail::ui
