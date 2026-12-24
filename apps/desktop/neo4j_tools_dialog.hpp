// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/neo4j_dba.hpp"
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

class Neo4jToolsDialog final : public Dialog {
public:
    explicit Neo4jToolsDialog(const ConnectionProfile &profile,
                              QWidget *parent = nullptr,
                              int initialTab = 0,
                              const QString &initialLabel = {});
    ~Neo4jToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();

    // Test & automation hooks
    void setCrudFormValues(const QString &label,
                           const QString &keyProperty,
                           const QString &keyValueJson,
                           const QString &propertiesJson,
                           int modeIndex = 1);
    void setSchemaFormValues(const QString &name,
                             const QString &token,
                             const QString &propertiesCsv,
                             int kindIndex = 0,
                             bool relationship = false);
    void setPlanCypher(const QString &cypher);

    void previewSchemaOverviewCypher();
    void previewNodeCrudCypher();
    void previewRelCrudCypher();
    void previewLoadCsvCypher();
    void previewShowIndexesCypher();
    void previewCreateIndexCypher();
    void previewShowConstraintsCypher();
    void previewCreateConstraintCypher();
    void previewExplainCypher(bool profile = false);
    void previewShowTransactionsCypher();
    void previewTerminateTransactionCypher();
    void previewDatabaseLifecycleCypher(const QString &action);
    void previewDiagnosticsCypher();
    void previewRbacCypher();
    void previewNebulaOpsNgql();

private:
    void buildUi();
    QWidget *buildHeaderCard();
    QWidget *buildDataAndSchemaPage();
    QWidget *buildSchemaAndIndexesPage();
    QWidget *buildTransactionsAndPlanPage();
    QWidget *buildDatabaseAndOpsPage();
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
                     std::function<void(const Cancellation &, QPointer<Neo4jToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runCypherTask(const QString &taskLabel,
                       const QString &database,
                       const QString &title,
                       const QString &statement,
                       int maxRows,
                       std::function<void(const QueryResult &)> onSuccess);
    void previewStatement(const QString &title,
                          const QString &statement,
                          const QString &statusMsg);

    QString activeDatabase(const QString &fallback = QStringLiteral("neo4j")) const;
    Neo4jDbaNodeCrudOptions currentNodeCrudOptions() const;
    Neo4jDbaRelCrudOptions currentRelCrudOptions() const;
    Neo4jDbaCsvImportOptions currentCsvImportOptions() const;
    Neo4jDbaIndexSpec currentIndexSpec() const;
    Neo4jDbaConstraintSpec currentConstraintSpec() const;

    void onLoadSchemaTable(const QString &title, const QString &cypher);
    void onExecuteNodeCrud();
    void onExecuteRelCrud();
    void onExecuteLoadCsv();
    void onLoadIndexes();
    void onExecuteCreateIndex();
    void onExecuteDropSelectedIndex();
    void onLoadConstraints();
    void onExecuteCreateConstraint();
    void onExecuteDropSelectedConstraint();
    void onRunPlan(bool profile);
    void onLoadTransactions();
    void onExecuteTerminateTransaction();
    void onLoadDatabases();
    void onExecuteDatabaseAction(const QString &action);
    void onLoadGenericResult(const QString &title, const QString &statement, QTableWidget *table);
    void onExecuteRbacRole(bool grant);
    void onExecuteRbacPrivilege(bool grant);
    void onExecuteNebulaStatement(const QString &title, const QString &ngql);

    void populateGenericTable(QTableWidget *table, const QueryResult &result);
    void populateIndexesTable(const QVector<Neo4jDbaIndexEntry> &items);
    void populateConstraintsTable(const QVector<Neo4jDbaConstraintEntry> &items);
    void populateTransactionsTable(const QVector<Neo4jDbaTransactionEntry> &items);
    void populateDatabasesTable(const QVector<Neo4jDbaDatabaseEntry> &items);
    void displayPlanAnalysis(const Neo4jDbaPlanAnalysis &analysis);

    ConnectionProfile profile_;
    bool isNebula_ = false;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QVector<QFrame *> cards_;
    QVector<PushButton *> busyButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Graph Data & Schema
    QTableWidget *schemaTable_ = nullptr;
    TextInput *nodeLabelInput_ = nullptr;
    TextInput *nodeKeyPropInput_ = nullptr;
    TextInput *nodeKeyValInput_ = nullptr;
    TextInput *nodePropsInput_ = nullptr;
    Select *nodeModeSelect_ = nullptr;

    TextInput *relFromLabelInput_ = nullptr;
    TextInput *relFromKeyInput_ = nullptr;
    TextInput *relFromValInput_ = nullptr;
    TextInput *relTypeInput_ = nullptr;
    TextInput *relToLabelInput_ = nullptr;
    TextInput *relToKeyInput_ = nullptr;
    TextInput *relToValInput_ = nullptr;
    TextInput *relPropsInput_ = nullptr;
    Select *relModeSelect_ = nullptr;

    TextInput *csvUrlInput_ = nullptr;
    TextInput *csvLabelInput_ = nullptr;
    TextInput *csvMappingInput_ = nullptr;
    TextInput *csvMergeKeyInput_ = nullptr;
    NumberInput *csvBatchSpin_ = nullptr;
    CheckBox *csvHeadersCheck_ = nullptr;
    CheckBox *csvMergeCheck_ = nullptr;

    // Page 1: Constraints & Indexes
    QTableWidget *indexesTable_ = nullptr;
    QTableWidget *constraintsTable_ = nullptr;
    Select *indexKindSelect_ = nullptr;
    CheckBox *indexRelCheck_ = nullptr;
    CheckBox *indexIfNotExistsCheck_ = nullptr;
    TextInput *indexNameInput_ = nullptr;
    TextInput *indexTokenInput_ = nullptr;
    TextInput *indexPropsInput_ = nullptr;
    NumberInput *indexVectorDimSpin_ = nullptr;
    Select *indexVectorSimSelect_ = nullptr;

    Select *constraintKindSelect_ = nullptr;
    CheckBox *constraintRelCheck_ = nullptr;
    CheckBox *constraintIfNotExistsCheck_ = nullptr;
    TextInput *constraintNameInput_ = nullptr;
    TextInput *constraintTokenInput_ = nullptr;
    TextInput *constraintPropsInput_ = nullptr;

    // Page 2: Transactions & Query Plan
    MultiLineInput *planCypherInput_ = nullptr;
    QLabel *planSummaryLabel_ = nullptr;
    QTableWidget *planFindingsTable_ = nullptr;
    QTableWidget *txTable_ = nullptr;
    TextInput *txTerminateIdInput_ = nullptr;

    // Page 3: Databases, Diagnostics, RBAC & NebulaGraph
    QTableWidget *dbTable_ = nullptr;
    TextInput *dbNameInput_ = nullptr;
    TextInput *settingsFilterInput_ = nullptr;
    Select *statsSectionSelect_ = nullptr;
    QTableWidget *opsResultTable_ = nullptr;
    TextInput *rbacUserInput_ = nullptr;
    TextInput *rbacRoleInput_ = nullptr;
    Select *rbacPrivSelect_ = nullptr;
    TextInput *rbacDbInput_ = nullptr;
    NumberInput *nebulaSessionSpin_ = nullptr;
    NumberInput *nebulaPlanSpin_ = nullptr;
    Select *nebulaJobSelect_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
