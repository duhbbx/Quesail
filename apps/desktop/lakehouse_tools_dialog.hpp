// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/lakehouse_dba.hpp"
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

class DistributedPlanViewerWidget;
class LakehouseDdlDecompilerWidget;

class LakehouseToolsDialog final : public Dialog {
public:
    explicit LakehouseToolsDialog(const ConnectionProfile &profile, QWidget *parent = nullptr);
    ~LakehouseToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Form helpers used by tests and external callers
    void setCatalogFilterValues(const QString &catalog,
                                const QString &schema,
                                const QString &tablePath);
    void setSnapshotFormValues(const QString &tablePath,
                               const QString &zorderCols = {},
                               int retainHours = 168,
                               const QString &olderThan = {},
                               int retainLast = 5);
    void setRepairFormValues(const QString &tablePath,
                             bool syncPartitions = false,
                             bool allColumns = true);
    void setDiagnosticsFormValues(const QString &confFilter,
                                  const QString &dbOrTable,
                                  const QString &queryId);

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildCatalogPage();
    QWidget *buildSnapshotPage();
    QWidget *buildRepairPage();
    QWidget *buildDiagnosticsPage();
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
                     std::function<void(const Cancellation &, QPointer<LakehouseToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runSqlAction(const QString &taskLabel,
                      const QString &sql,
                      const QString &okBadge,
                      bool populateGenericTable = false);
    void runFetchSql(const QString &taskLabel,
                     const QString &sqlComment,
                     const QString &sql,
                     int maxRows,
                     std::function<void(const QueryResult &)> onSuccess);
    void previewSqlText(const QString &comment,
                        const QString &sql,
                        const QString &statusMsg);

    // Header
    void onRefreshStatus();

    // Page 0: Catalog & External Tables
    void onPreviewShowCatalogs();
    void onRunShowCatalogs();
    void onPreviewShowSchemas();
    void onRunShowSchemas();
    void onPreviewShowTables();
    void onRunShowTables();
    void onPreviewDescribeExtended();
    void onRunDescribeExtended();
    void onPreviewShowPartitions();
    void onRunShowPartitions();

    // Page 1: Delta / Iceberg Snapshots & Optimization
    void onPreviewDeltaHistory();
    void onRunDeltaHistory();
    void onPreviewOptimize();
    void onRunOptimize();
    void onPreviewVacuum();
    void onRunVacuum();
    void onPreviewIcebergSnapshots();
    void onRunIcebergSnapshots();
    void onPreviewIcebergExpire();
    void onRunIcebergExpire();

    // Page 2: Partition Repair, Statistics & Impala Metadata Sync
    void onPreviewMsckRepair();
    void onRunMsckRepair();
    void onPreviewAnalyzeTable();
    void onRunAnalyzeTable();
    void onPreviewImpalaInvalidate();
    void onRunImpalaInvalidate();
    void onPreviewImpalaRefresh();
    void onRunImpalaRefresh();

    // Page 3: Session & Job Diagnostics
    void onPreviewShowConf();
    void onRunShowConf();
    void onPreviewShowCompactions();
    void onRunShowCompactions();
    void onPreviewShowLocks();
    void onRunShowLocks();
    void onPreviewCancelQuery();

    // Table populators
    void populateCatalogTable(const QVector<LakehouseDbaCatalogEntry> &entries);
    void populateDescribeTable(const QVector<LakehouseDbaTableDescribeRow> &rows);
    void populatePartitionsTable(const QVector<LakehouseDbaPartitionEntry> &entries);
    void populateDeltaHistoryTable(const QVector<LakehouseDbaDeltaHistoryEntry> &entries);
    void populateIcebergSnapshotsTable(const QVector<LakehouseDbaIcebergSnapshot> &entries);
    void populateGenericResultTable(QTableWidget *table, const QueryResult &result);
    void populateConfTable(const QVector<LakehouseDbaConfEntry> &entries);
    void populateCompactionsTable(const QVector<LakehouseDbaCompactionEntry> &entries);
    void populateLocksTable(const QVector<LakehouseDbaLockEntry> &entries);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;

    QVector<QFrame *> cards_;
    QVector<PushButton *> runButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Catalog & External Tables
    TextInput *catalogInput_ = nullptr;
    TextInput *schemaInput_ = nullptr;
    TextInput *metaTableInput_ = nullptr;
    QTableWidget *catalogTable_ = nullptr;
    QTableWidget *describeTable_ = nullptr;
    QTableWidget *partitionsTable_ = nullptr;

    // Page 1: Delta / Iceberg Snapshots & Optimization
    TextInput *deltaTableInput_ = nullptr;
    NumberInput *deltaLimitSpin_ = nullptr;
    TextInput *zorderColsInput_ = nullptr;
    NumberInput *vacuumHoursSpin_ = nullptr;
    QTableWidget *deltaHistoryTable_ = nullptr;

    TextInput *icebergTableInput_ = nullptr;
    NumberInput *icebergLimitSpin_ = nullptr;
    TextInput *icebergOlderThanInput_ = nullptr;
    NumberInput *icebergRetainLastSpin_ = nullptr;
    QTableWidget *icebergSnapshotsTable_ = nullptr;

    // Page 2: Partition Repair & Statistics
    TextInput *repairTableInput_ = nullptr;
    CheckBox *repairSyncCheck_ = nullptr;
    CheckBox *analyzeAllColsCheck_ = nullptr;
    TextInput *impalaMetaTableInput_ = nullptr;
    QTableWidget *repairResultTable_ = nullptr;

    // Page 3: Session & Job Diagnostics
    TextInput *confFilterInput_ = nullptr;
    QTableWidget *confTable_ = nullptr;
    TextInput *compactionDbInput_ = nullptr;
    TextInput *lockTableInput_ = nullptr;
    CheckBox *lockExtendedCheck_ = nullptr;
    QTableWidget *compactionsTable_ = nullptr;
    QTableWidget *locksTable_ = nullptr;
    TextInput *cancelQueryIdInput_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    LakehouseDdlDecompilerWidget *ddlDecompiler_ = nullptr;
    DistributedPlanViewerWidget *distPlanViewer_ = nullptr;
};

} // namespace quesail::ui
