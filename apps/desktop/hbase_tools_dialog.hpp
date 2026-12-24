// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/hbase_dba.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QVector>
#include <functional>

class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;
class QThread;
class QWidget;

namespace quesail::ui {

class Select;

class HBaseToolsDialog final : public Dialog {
public:
    explicit HBaseToolsDialog(const ConnectionProfile &profile,
                              QWidget *parent = nullptr,
                              int initialTab = 0,
                              const QString &initialTable = {});
    ~HBaseToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Public form setters & test hooks
    void setTableFormValues(const QString &tableName,
                            const QString &cfName,
                            int versions = 3,
                            const QString &compression = {},
                            const QString &bloomFilter = {});
    void setScanFormValues(const QString &tableName,
                           const QString &startRow,
                           int maxRows = 50,
                           HBaseValueEncoding encoding = HBaseValueEncoding::Utf8);
    void setCrudFormValues(const QString &tableName,
                           const QString &rowKey,
                           const QString &cf,
                           const QString &qualifier,
                           const QString &value,
                           qint64 timestampMs = 0,
                           qint64 incrementAmount = 1);
    void setOpsFormValues(const QString &tableOrRegion,
                          const QString &splitPoint = {},
                          const QString &snapshotName = {},
                          const QString &cloneTargetTable = {});
    void loadRowsForDisplay(const QVector<HBaseRowEntry> &rows);

    void previewTablesCommand();
    void previewSchemaCommand();
    void previewCreateTableShell();
    void previewAlterColumnFamilyShell(bool isDelete = false);
    void previewRestSchemaJson();
    void previewRowsCommand();
    void previewGetShell();
    void previewPutShell();
    void previewDeleteShell();
    void previewIncrementShell();
    void previewAppendShell();
    void previewClusterStatusShell(bool detailed = true);
    void previewMetaRegionScanShell();
    void previewTableToggleShell(bool enable);
    void previewFlushShell();
    void previewCompactionShell(bool major);
    void previewSplitShell();
    void previewMergeRegionShell();
    void previewSnapshotShell();
    void previewCloneSnapshotShell();
    void previewRestoreSnapshotShell();
    void previewDeleteSnapshotShell();
    void previewListSnapshotsShell();
    void previewBalancerShell();
    void analyzeManualRegionSkew();
    void exportLoadedRowsJson();
    void exportLoadedRowsCsv();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildSchemaPage();
    QWidget *buildScannerPage();
    QWidget *buildCrudPage();
    QWidget *buildDbaOpsPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    QTableWidget *makeStyledTable(const QStringList &headers,
                                  const QVector<int> &widths,
                                  const QString &objectName,
                                  QWidget *parent);

    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<HBaseToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runFetchCommand(const QString &taskLabel,
                         const QString &title,
                         const QString &commandJson,
                         int maxRows,
                         std::function<void(const QueryResult &)> onSuccess);
    void previewText(const QString &title, const QString &body, const QString &statusMsg);

    HBaseColumnFamilySpec currentCfDraft() const;
    HBaseCrudInput currentCrudInput() const;
    HBaseValueEncoding currentValueEncoding() const;
    QString effectiveTable(TextInput *input) const;
    QStringList parseSplitKeys() const;

    void onLoadTables();
    void onLoadSchema();
    void onAddOrUpdateCfDraft();
    void onRemoveSelectedCfDraft();
    void onLoadRows();

    void populateSchemaTable(const QVector<HBaseColumnFamilySpec> &families);
    void populateRowsTable();
    void populateSkewTable(const HBaseRegionSkewReport &report);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<HBaseColumnFamilySpec> cfDrafts_;
    QVector<HBaseRowEntry> loadedRows_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshTablesBtn_ = nullptr;

    // Navigation
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Schema & CF designer
    TextInput *schemaTableInput_ = nullptr;
    Select *tablesSelect_ = nullptr;
    PushButton *loadTablesBtn_ = nullptr;
    PushButton *loadSchemaBtn_ = nullptr;
    QLabel *schemaSummaryLabel_ = nullptr;
    QTableWidget *schemaTable_ = nullptr;

    TextInput *cfNameInput_ = nullptr;
    NumberInput *cfVersionsSpin_ = nullptr;
    NumberInput *cfMinVersionsSpin_ = nullptr;
    NumberInput *cfTtlSpin_ = nullptr;
    Select *cfCompressionSelect_ = nullptr;
    Select *cfBloomSelect_ = nullptr;
    NumberInput *cfBlockSizeSpin_ = nullptr;
    CheckBox *cfInMemoryCheck_ = nullptr;
    Select *cfEncodingSelect_ = nullptr;
    TextInput *splitKeysInput_ = nullptr;

    // Page 1: RowKey Scanner & Multi-Version Timeline
    TextInput *scanTableInput_ = nullptr;
    TextInput *scanStartRowInput_ = nullptr;
    NumberInput *scanMaxRowsSpin_ = nullptr;
    Select *valueEncodingSelect_ = nullptr;
    PushButton *scanLoadBtn_ = nullptr;
    QLabel *scanSummaryLabel_ = nullptr;
    QTableWidget *scanTable_ = nullptr;

    // Page 2: CRUD Shell Templates & Base64 Tool
    TextInput *crudTableInput_ = nullptr;
    TextInput *crudRowKeyInput_ = nullptr;
    TextInput *crudCfInput_ = nullptr;
    TextInput *crudQualifierInput_ = nullptr;
    TextInput *crudValueInput_ = nullptr;
    TextInput *crudTimestampInput_ = nullptr;
    NumberInput *crudIncrSpin_ = nullptr;
    NumberInput *crudGetVersionsSpin_ = nullptr;
    CheckBox *crudDeleteAllCheck_ = nullptr;
    TextInput *b64ToolInput_ = nullptr;
    TextInput *b64ToolOutput_ = nullptr;

    // Page 3: Region Skew, Compaction, Split/Merge, Snapshots & Balancer
    TextInput *opsTableInput_ = nullptr;
    TextInput *opsSplitPointInput_ = nullptr;
    TextInput *opsMergeRegionAInput_ = nullptr;
    TextInput *opsMergeRegionBInput_ = nullptr;
    CheckBox *opsMergeForceCheck_ = nullptr;
    MultiLineInput *regionSamplesInput_ = nullptr;
    QLabel *skewSummaryLabel_ = nullptr;
    QTableWidget *skewTable_ = nullptr;
    TextInput *opsSnapshotInput_ = nullptr;
    TextInput *opsCloneTargetInput_ = nullptr;
    CheckBox *opsBalancerSwitchCheck_ = nullptr;
    CheckBox *opsBalancerRunCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
