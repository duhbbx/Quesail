// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cloud_table_client.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTableWidget;

namespace quesail::ui {

class Button;
class SingleLineStatusLabel;
class TextInput;

class CloudTableWorkbenchPane final : public QWidget {
    Q_OBJECT

public:
    explicit CloudTableWorkbenchPane(const quesail::ConnectionProfile &profile,
                                     QWidget *parent = nullptr);
    ~CloudTableWorkbenchPane() override;

    void refreshTables();
    void loadNextPage();
    void exportCurrentCsv();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    QLabel *engineBadge() const { return engineBadge_; }
    QLabel *baseLabel() const { return baseLabel_; }
    QTableWidget *tableListWidget() const { return tableListWidget_; }
    QTableWidget *dataTableWidget() const { return dataTableWidget_; }
    QPlainTextEdit *detailEditor() const { return detailEditor_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeStyles();
    QString engineDisplayName() const;
    void populateTableList();
    void onTableSelectionChanged();
    void loadTablePage(const QString &tableId, const QString &cursor, bool append);
    void populateDataTable();
    void updateCellDetail();
    void updateActionStates();

    quesail::ConnectionProfile profile_;
    QVector<quesail::CloudTableMeta> allTables_;
    quesail::CloudTablePage currentPage_;
    QString activeTableId_;
    QString activeTableName_;
    bool tablesLoading_ = false;
    bool pageLoading_ = false;
    quint64 tablesGen_ = 0;
    quint64 pageGen_ = 0;

    // Top bar
    QLabel *engineBadge_ = nullptr;
    QLabel *baseLabel_ = nullptr;
    Button *refreshTablesBtn_ = nullptr;
    Button *nextPageBtn_ = nullptr;
    Button *exportCsvBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    // Splitters & views
    QSplitter *mainSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;
    TextInput *tableSearchInput_ = nullptr;
    QTableWidget *tableListWidget_ = nullptr;
    TextInput *rowFilterInput_ = nullptr;
    QTableWidget *dataTableWidget_ = nullptr;
    QPlainTextEdit *detailEditor_ = nullptr;
};

} // namespace quesail::ui
