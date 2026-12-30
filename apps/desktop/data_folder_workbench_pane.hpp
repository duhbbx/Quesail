// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_folder_workbench.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QSet>
#include <QString>
#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSplitter;
class QTableWidget;
class QTableWidgetItem;
class QThread;

namespace quesail::ui {

class Button;
class Select;
class SingleLineStatusLabel;

/**
 * Interactive analytics workbench pane for local data folders (`DatabaseKind::DataFiles`).
 * Scans supported datasets, builds DuckDB SQL (preview/schema/count/JOIN/Parquet export),
 * and executes all I/O and queries off the GUI thread.
 */
class DataFolderWorkbenchPane : public QWidget {
    Q_OBJECT

public:
    explicit DataFolderWorkbenchPane(const quesail::ConnectionProfile &profile,
                                     QWidget *parent = nullptr);
    ~DataFolderWorkbenchPane() override;

    void refreshFiles();

protected:
    void changeEvent(QEvent *event) override;

private:
    void buildUi();
    void applyThemeColors();
    void updateRootPathBadge();
    void applyFileFilters();
    void updateFormatSummary();
    void updateActionStates();

    void chooseRootDirectory();
    void previewSelectedFile();
    void inspectSelectedSchema();
    void countSelectedRows();
    void generateJoinSql();
    void exportParquet();
    void runEditorSql();
    void startSqlExecution(const QString &sql, const QString &operationLabel);

    void onFileItemChanged(QTableWidgetItem *item);
    void onFileCellDoubleClicked(int row, int column);
    void onScanFinished(quint64 generation, const quesail::DataFolderScanSummary &summary);
    void onQueryFinished(quint64 generation,
                         const QString &operationLabel,
                         const quesail::QueryResult &result);

    int currentEntryIndex() const;
    QVector<quesail::DataFolderFileEntry> checkedEntries() const;
    void setStatusMessage(const QString &text, const QString &tone = {});
    void populateResultTable(const quesail::QueryResult &result);

    quesail::ConnectionProfile profile_;
    QString rootPath_;
    quesail::DataFolderScanSummary scanSummary_;
    QVector<int> visibleEntryIndices_;
    QSet<QString> checkedPaths_;

    quesail::Cancellation scanCancel_;
    quesail::Cancellation queryCancel_;
    QPointer<QThread> scanThread_;
    QPointer<QThread> queryThread_;
    quint64 scanGeneration_ = 0;
    quint64 queryGeneration_ = 0;
    bool scanning_ = false;
    bool querying_ = false;
    bool refreshingTheme_ = false;

    QLabel *rootPathBadge_ = nullptr;
    Select *formatFilter_ = nullptr;
    QLineEdit *searchInput_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *switchDirBtn_ = nullptr;

    QSplitter *splitter_ = nullptr;
    QTableWidget *fileTable_ = nullptr;
    QLabel *summaryLabel_ = nullptr;

    Button *previewBtn_ = nullptr;
    Button *schemaBtn_ = nullptr;
    Button *countBtn_ = nullptr;
    Button *joinSqlBtn_ = nullptr;
    Button *exportParquetBtn_ = nullptr;
    Button *runSqlBtn_ = nullptr;
    QLineEdit *joinKeyInput_ = nullptr;
    Select *joinTypeSelect_ = nullptr;

    QPlainTextEdit *sqlEditor_ = nullptr;
    QTableWidget *resultTable_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
};

} // namespace quesail::ui
