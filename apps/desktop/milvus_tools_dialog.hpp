// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/milvus_dba.hpp"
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

class MilvusToolsDialog final : public Dialog {
public:
    explicit MilvusToolsDialog(const ConnectionProfile &profile,
                               int initialTab = 0,
                               const QString &initialCollection = {},
                               QWidget *parent = nullptr);
    ~MilvusToolsDialog() override;

    void switchToPage(int index);
    int currentPageIndex() const;
    QString consoleText() const;
    void refreshThemeStyles();
    VectorDbaEngine engine() const { return engine_; }

    // Test & programmatic helpers
    void setCollectionFormValues(const QString &dbName,
                                 const QString &collectionName,
                                 int dimension = 128,
                                 const QString &metricType = QStringLiteral("COSINE"),
                                 const QString &idType = QStringLiteral("Int64"),
                                 bool autoId = true,
                                 const QString &primaryField = QStringLiteral("id"),
                                 const QString &vectorField = QStringLiteral("vector"),
                                 const QString &description = {});
    void setAddFieldFormValues(const QString &fieldName,
                               const QString &dataType = QStringLiteral("VarChar"),
                               int maxLength = 256,
                               const QString &description = {});
    void setSearchFormValues(const QString &collectionName,
                             const QString &vectorText,
                             int limit = 10,
                             const QString &filter = {},
                             const QString &outputFieldsCsv = {},
                             const QString &annsField = {});
    void setIndexFormValues(const QString &fieldName,
                            const QString &indexName,
                            const QString &indexType = QStringLiteral("HNSW"),
                            const QString &metricType = QStringLiteral("COSINE"),
                            const QString &paramsJson = {});
    void setPartitionName(const QString &partitionName);
    void setAliasFormValues(const QString &aliasName, const QString &targetCollection);
    void setRbacFormValues(const QString &userName,
                           const QString &roleName,
                           const QString &privilege = {},
                           bool revoke = false);

    // Command & script preview hooks
    void previewCreateCollectionCommand();
    void previewAddFieldCommand();
    void previewDropCollectionCommand();
    void previewSearchCommand();
    void previewQueryCommand();
    void previewUpsertCommand();
    void previewDeleteCommand();
    void previewCreateIndexCommand();
    void previewDropIndexCommand();
    void previewLoadStateCommand();
    void previewFlushScript();
    void previewCompactionScript();
    void previewAliasSwitchScript();
    void previewRbacScript();
    void previewQdrantCollectionCommand();
    void previewQdrantSearchCommand();
    void previewQdrantSnapshotTemplate();

private:
    void buildUi(int initialTab, const QString &initialCollection);
    QWidget *buildHeaderCard();
    QWidget *buildCollectionPage(const QString &initialCollection);
    QWidget *buildSearchAndDataPage(const QString &initialCollection);
    QWidget *buildIndexAndPartitionPage();
    QWidget *buildOpsAndScriptsPage();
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
                     std::function<void(const Cancellation &, QPointer<MilvusToolsDialog>)> task);
    void finishWorkerWithError(const QString &error);
    void runFetchCommand(const QString &taskLabel,
                         const QString &title,
                         const QString &commandJson,
                         int maxRows,
                         std::function<void(const QueryResult &)> onSuccess);
    void previewText(const QString &title, const QString &body, const QString &statusMsg);

    QString activeDb() const;
    QString activeCollection() const;
    QString serviceUri() const;

    MilvusCollectionCreateOptions currentCollectionOptions() const;
    MilvusAddFieldOptions currentAddFieldOptions() const;
    MilvusSearchOptions currentSearchOptions() const;
    MilvusIndexOptions currentIndexOptions() const;
    MilvusRbacGrantOptions currentRbacOptions() const;

    // Live actions
    void onRefreshStatus();
    void onListDatabases();
    void onCreateDatabase();
    void onListCollections();
    void onDescribeCollection();
    void onCreateCollection();
    void onAddField();
    void onDropCollection();
    void onRunSearch();
    void onRunQuery();
    void onRunGet();
    void onRunInsert();
    void onRunUpsert();
    void onRunDelete();
    void onLoadStats();
    void onCheckLoadState();
    void onLoadCollection();
    void onReleaseCollection();
    void onListPartitions();
    void onCreatePartition();
    void onDropPartition();
    void onListIndexes();
    void onCreateIndex();
    void onDropIndex();
    void onListUsers();
    void onListRoles();
    void onGrantRole();
    void onGrantPrivilege();

    void populateNameTable(QTableWidget *table, const QStringList &names);
    void populateFieldsTable(const QVector<MilvusFieldInfo> &fields);
    void populateSearchHitsTable(const QVector<MilvusSearchHit> &hits);
    void populateIndexesTable(const QVector<MilvusIndexInfo> &indexes);

    ConnectionProfile profile_;
    VectorDbaEngine engine_ = VectorDbaEngine::Milvus;
    Cancellation activeCancel_;
    QPointer<QThread> activeThread_;
    bool busy_ = false;
    QVector<QFrame *> cards_;
    QVector<PushButton *> busyButtons_;

    // Header
    QLabel *engineBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    PushButton *refreshStatusBtn_ = nullptr;

    // Navigation & pages
    CategoryList *sidebar_ = nullptr;
    QStackedWidget *pages_ = nullptr;

    // Page 0: Collections & Schema
    TextInput *dbNameInput_ = nullptr;
    TextInput *newDbNameInput_ = nullptr;
    TextInput *collectionInput_ = nullptr;
    NumberInput *dimensionSpin_ = nullptr;
    Select *idTypeSelect_ = nullptr;
    Select *metricSelect_ = nullptr;
    CheckBox *autoIdCheck_ = nullptr;
    TextInput *primaryFieldInput_ = nullptr;
    TextInput *vectorFieldInput_ = nullptr;
    TextInput *collectionDescInput_ = nullptr;
    TextInput *addFieldNameInput_ = nullptr;
    Select *addFieldTypeSelect_ = nullptr;
    NumberInput *addFieldMaxLenSpin_ = nullptr;
    TextInput *addFieldDescInput_ = nullptr;
    TextInput *confirmInput_ = nullptr;
    QTableWidget *collectionsTable_ = nullptr;
    QTableWidget *fieldsTable_ = nullptr;

    // Page 1: Vector Search & Entity Data
    TextInput *searchVectorInput_ = nullptr;
    TextInput *searchAnnsFieldInput_ = nullptr;
    TextInput *searchFilterInput_ = nullptr;
    TextInput *searchOutputFieldsInput_ = nullptr;
    TextInput *searchPartitionsInput_ = nullptr;
    NumberInput *searchLimitSpin_ = nullptr;
    NumberInput *searchOffsetSpin_ = nullptr;
    Select *consistencySelect_ = nullptr;
    TextInput *searchParamsInput_ = nullptr;
    QTableWidget *searchHitsTable_ = nullptr;
    TextInput *getIdsInput_ = nullptr;
    TextInput *deleteFilterInput_ = nullptr;
    MultiLineInput *jsonlInput_ = nullptr;
    CheckBox *partialUpdateCheck_ = nullptr;

    // Page 2: Index, Load/Release & Partitions
    TextInput *indexFieldInput_ = nullptr;
    TextInput *indexNameInput_ = nullptr;
    Select *indexTypeSelect_ = nullptr;
    Select *indexMetricSelect_ = nullptr;
    TextInput *indexParamsInput_ = nullptr;
    QTableWidget *indexesTable_ = nullptr;
    QLabel *statsSummaryLabel_ = nullptr;
    QLabel *loadStateSummaryLabel_ = nullptr;
    TextInput *partitionNameInput_ = nullptr;
    QTableWidget *partitionsTable_ = nullptr;

    // Page 3: Operations, Scripts & Qdrant
    TextInput *aliasNameInput_ = nullptr;
    TextInput *aliasTargetInput_ = nullptr;
    CheckBox *compactWaitCheck_ = nullptr;
    TextInput *rbacUserInput_ = nullptr;
    TextInput *rbacRoleInput_ = nullptr;
    TextInput *rbacPrivilegeInput_ = nullptr;
    CheckBox *rbacRevokeCheck_ = nullptr;
    NumberInput *qdrantDimSpin_ = nullptr;
    Select *qdrantDistSelect_ = nullptr;
    CheckBox *qdrantOnDiskCheck_ = nullptr;
    TextInput *qdrantFilterInput_ = nullptr;

    // Console & Footer
    MultiLineInput *consoleOutput_ = nullptr;
    SingleLineStatusLabel *footerStatus_ = nullptr;
    PushButton *cancelBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
