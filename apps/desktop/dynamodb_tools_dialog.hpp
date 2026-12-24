// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/dynamodb_dba.hpp"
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

class DynamoDbToolsDialog final : public Dialog {
public:
    explicit DynamoDbToolsDialog(const ConnectionProfile &profile,
                                 QWidget *parent = nullptr,
                                 int initialTab = 0,
                                 const QString &initialTable = {});
    ~DynamoDbToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Test & automation hooks
    void setTableFormValues(const QString &tableName, const QString &partitionKey,
                            const QString &partitionType = QStringLiteral("S"), const QString &sortKey = {},
                            const QString &sortType = QStringLiteral("S"),
                            const QString &billingMode = QStringLiteral("PAY_PER_REQUEST"),
                            bool deletionProtection = false);
    void setQueryFormValues(const QString &tableName, const QString &indexName,
                            const QString &pkName, const QString &pkValue,
                            const QString &skName = {}, const QString &skOp = QStringLiteral("="),
                            const QString &skValue = {}, const QString &filterExpr = {}, int limit = 100);
    void setItemFormValues(const QString &tableName, const QString &tableId,
                           const QString &keyJson, const QString &originalJson,
                           const QString &itemJson, const QString &confirmTable = {});

    void previewListTablesCommand();
    void previewDescribeTableCommand();
    void previewCreateTableCommand();
    void previewCreateTableCli();
    void previewUpdateProtectionCommand();
    void previewDeleteTableCommand();
    void previewQueryCommand();
    void previewQueryCli();
    void previewScanCommand();
    void previewScanCli();
    void previewPartiqlCommand();
    void previewGetItemCommand();
    void previewInsertItemCommand();
    void previewUpdateItemCommand();
    void previewDeleteItemCommand();
    void previewBillingModeCli();
    void previewTtlCli();
    void previewStreamsCli();
    void previewPitrCli();
    void previewCreateBackupCli();
    void previewRestoreBackupCli();
    void previewGlobalTableCli();
    void runCapacityAdvisor();

private:
    void buildUi(int initialTab, const QString &initialTable);
    QWidget *buildHeaderCard();
    QWidget *buildTablePage(const QString &initialTable);
    QWidget *buildQueryPage();
    QWidget *buildItemPage();
    QWidget *buildDbaPage();
    QWidget *buildConsoleCard();
    QWidget *buildFooterBar();
    QWidget *wrapInScrollPage(QWidget *content);
    QFrame *makeCard(QWidget *parent);
    void appendConsole(const QString &text);
    void setStatusMessage(const QString &text, const QString &tone = {});
    void setHeaderBadge(const QString &text, const QString &kind);
    void setBusy(bool busy, const QString &message = {});
    void cancelActiveTask();
    void startWorker(const QString &taskLabel,
                     std::function<void(const Cancellation &, QPointer<DynamoDbToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void previewText(const QString &title, const QString &text, const QString &statusMsg);
    void runSafely(const std::function<void()> &fn);
    void previewSafely(const QString &title, const QString &statusMsg, const std::function<QString()> &builder);
    QTableWidget *makeStyledTable(const QStringList &headers, const QVector<int> &widths,
                                  const QString &objectName, QWidget *parent);
    void runDynamoCommand(const QString &taskLabel, const QString &title, const QString &commandJson,
                          int maxRows, std::function<void(const QueryResult &)> onSuccess);

    DynamoDbaCreateTableSpec currentCreateTableSpec() const;
    DynamoDbaQuerySpec currentQuerySpec() const;
    DynamoDbaScanSpec currentScanSpec() const;
    QString currentTableName() const;
    QString currentRegion() const;

    void onLoadTables();
    void onDescribeTable();
    void onCreateTable();
    void onApplyProtection();
    void onDeleteTable();
    void onAddIndexRow();
    void onRemoveIndexRow();
    void onExecuteQuery();
    void onExecuteScan();
    void onFillPartiqlTemplate();
    void onExecutePartiql();
    void onGetItem();
    void onInsertItem();
    void onUpdateItem();
    void onDeleteItem();
    void onExportItemsJsonl();
    void onValidateJsonl();

    void applyTableDescription(const DynamoDbaTableDescription &desc);
    void populateIndexTable(const QVector<DynamoDbaIndexSpec> &indexes);
    void populateQueryItemsTable(const QVector<DynamoDbaItemEntry> &items);
    void populateAdvisorTable(const QVector<DynamoDbaAdvisorFinding> &findings);

    ConnectionProfile profile_;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QString loadedTableId_;
    QVector<DynamoDbaIndexSpec> designedIndexes_;
    QVector<DynamoDbaItemEntry> lastQueryItems_;

    QVector<QFrame *> cards_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshBtn_ = nullptr;

    // Navigation
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Tables & Secondary Indexes
    TextInput *tableNameInput_ = nullptr;
    TextInput *tableIdInput_ = nullptr;
    QLabel *tableSummaryLabel_ = nullptr;
    TextInput *pkNameInput_ = nullptr;
    Select *pkTypeSelect_ = nullptr;
    TextInput *skNameInput_ = nullptr;
    Select *skTypeSelect_ = nullptr;
    Select *billingModeSelect_ = nullptr;
    NumberInput *rcuSpin_ = nullptr;
    NumberInput *wcuSpin_ = nullptr;
    CheckBox *protectCheck_ = nullptr;
    TextInput *confirmDropTableInput_ = nullptr;
    TextInput *idxNameInput_ = nullptr;
    Select *idxKindSelect_ = nullptr;
    TextInput *idxPkInput_ = nullptr;
    Select *idxPkTypeSelect_ = nullptr;
    TextInput *idxSkInput_ = nullptr;
    Select *idxProjSelect_ = nullptr;
    QTableWidget *indexesTable_ = nullptr;
    PushButton *loadTablesBtn_ = nullptr;
    PushButton *describeBtn_ = nullptr;
    PushButton *createTableBtn_ = nullptr;
    PushButton *applyProtectBtn_ = nullptr;
    PushButton *deleteTableBtn_ = nullptr;

    // Page 1: Query / Scan / PartiQL
    TextInput *qTableInput_ = nullptr;
    TextInput *qIndexInput_ = nullptr;
    TextInput *qPkNameInput_ = nullptr;
    Select *qPkTypeSelect_ = nullptr;
    TextInput *qPkValueInput_ = nullptr;
    TextInput *qSkNameInput_ = nullptr;
    Select *qSkTypeSelect_ = nullptr;
    Select *qSkOpSelect_ = nullptr;
    TextInput *qSkValueInput_ = nullptr;
    TextInput *qSkEndInput_ = nullptr;
    TextInput *qFilterInput_ = nullptr;
    TextInput *qProjInput_ = nullptr;
    CheckBox *qConsistentCheck_ = nullptr;
    CheckBox *qForwardCheck_ = nullptr;
    NumberInput *qLimitSpin_ = nullptr;
    Select *partiqlTplSelect_ = nullptr;
    MultiLineInput *partiqlEdit_ = nullptr;
    QTableWidget *queryResultsTable_ = nullptr;
    PushButton *execQueryBtn_ = nullptr;
    PushButton *execScanBtn_ = nullptr;
    PushButton *execPartiqlBtn_ = nullptr;

    // Page 2: Item CRUD & JSONL
    TextInput *itemTableInput_ = nullptr;
    TextInput *itemTableIdInput_ = nullptr;
    TextInput *itemConfirmInput_ = nullptr;
    MultiLineInput *itemKeyEdit_ = nullptr;
    MultiLineInput *itemOriginalEdit_ = nullptr;
    MultiLineInput *itemBodyEdit_ = nullptr;
    MultiLineInput *jsonlEdit_ = nullptr;
    PushButton *getItemBtn_ = nullptr;
    PushButton *insertItemBtn_ = nullptr;
    PushButton *updateItemBtn_ = nullptr;
    PushButton *deleteItemBtn_ = nullptr;

    // Page 3: Capacity, TTL, Streams, Backup & Global Tables
    TextInput *dbaTableInput_ = nullptr;
    TextInput *dbaRegionInput_ = nullptr;
    Select *dbaTargetBillingSelect_ = nullptr;
    NumberInput *dbaTargetRcuSpin_ = nullptr;
    NumberInput *dbaTargetWcuSpin_ = nullptr;
    NumberInput *advItemsSpin_ = nullptr;
    DecimalInput *advSizeMbSpin_ = nullptr;
    NumberInput *advGsiSpin_ = nullptr;
    NumberInput *advLsiSpin_ = nullptr;
    DecimalInput *advReadThrottleSpin_ = nullptr;
    DecimalInput *advWriteThrottleSpin_ = nullptr;
    DecimalInput *advReadUtilSpin_ = nullptr;
    DecimalInput *advWriteUtilSpin_ = nullptr;
    QTableWidget *advisorTable_ = nullptr;
    TextInput *ttlAttrInput_ = nullptr;
    CheckBox *ttlEnabledCheck_ = nullptr;
    CheckBox *streamsEnabledCheck_ = nullptr;
    Select *streamsViewSelect_ = nullptr;
    CheckBox *pitrEnabledCheck_ = nullptr;
    TextInput *backupNameInput_ = nullptr;
    TextInput *restoreTargetInput_ = nullptr;
    TextInput *restoreArnInput_ = nullptr;
    TextInput *replicaRegionInput_ = nullptr;
    CheckBox *replicaAddCheck_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
