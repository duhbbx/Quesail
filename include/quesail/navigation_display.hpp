#pragma once

#include "types.hpp"
#include <QHash>
#include <QJsonArray>
#include <QPoint>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>
#include <optional>

namespace quesail {

struct FuzzyMatchResult {
    bool matched = false;
    int score = 0;
    QVector<QPoint> ranges; // UTF-16 (start, length) highlight ranges in candidate
};

QStringList parseHiddenTablePrefixes(const QString &raw);
QString formatTableDisplayName(const QString &tableName, const QStringList &hiddenPrefixes);
QString formatCompactRowCount(qint64 count);
std::optional<qint64> extractTableRowCount(const QVariantMap &tableProperties);
QString defaultCloneTableName(const QString &tableName);
FuzzyMatchResult fuzzyMatchObjectName(const QString &query, const QString &candidate);

struct DeepLinkTarget {
    QString action = QStringLiteral("open"); // "open", "table", "query"
    QString connection;
    QString database;
    QString schema;
    QString table;
    QString filter;
    QString primaryKey;
    bool isValid() const { return !connection.trimmed().isEmpty(); }
};
QString buildQuesailDeepLink(const DeepLinkTarget &target);
std::optional<DeepLinkTarget> parseQuesailDeepLink(const QString &uri, QString *error = nullptr);

QString resolveRestoredTabConnectionId(const QString &savedProfileId,
                                       const QString &savedProfileName,
                                       const QVector<ConnectionProfile> &availableProfiles);

struct PartitionGroupResult {
    QStringList topLevelTables;
    QHash<QString, QStringList> partitionsByParent;
};
PartitionGroupResult groupPartitionedTables(const QStringList &tableNames,
                                            const QHash<QString, QString> &explicitParentByTable = {});

struct NavigatorAutoExpandDecision {
    bool shouldAutoExpand = false;
    int maxNodesToExpand = 0;
};
NavigatorAutoExpandDecision evaluateNavigatorFilterAutoExpand(const QString &filterQuery,
                                                              int matchedNodeCount,
                                                              int maxAutoExpandNodes = 250);

struct PostgresTableListOptions {
    bool excludeChildPartitions = true;
    int maxTables = 5000;
    QString nameFilter;
    bool includeForeignTables = true;
};
QString buildPostgresTablesCatalogSql(const QString &schema,
                                      const PostgresTableListOptions &options = {});
struct BatchSchemaRefreshPlan {
    QStringList normalizedTables;
    int batchCount = 0;
    int batchSize = 50;
    bool truncated = false;
};
BatchSchemaRefreshPlan planBatchTableStructureRefresh(const QStringList &tableNames,
                                                      int batchSize = 50,
                                                      int maxTables = 2000);

struct NavigatorColumnLabelOptions {
    bool showType = true;
    bool showNullability = false;
    bool showComment = false;
};
QString formatNavigatorColumnLabel(const QString &columnName,
                                   const QString &dataType,
                                   bool nullable,
                                   const QString &comment = {},
                                   const NavigatorColumnLabelOptions &options = {});

struct NavigatorSortPolicy {
    bool sortObjectsAlphabetically = true;
    bool sortColumnsAlphabetically = false;
    bool caseInsensitive = true;
};
QStringList sortNavigatorEntries(const QStringList &names,
                                 bool isColumnOrParameterList,
                                 const NavigatorSortPolicy &policy = {});

struct NavigatorSubtreeState {
    QString connectionId;
    QStringList expandedNodeKeys;
    QString activeNodeKey;
};
NavigatorSubtreeState captureNavigatorSubtreeState(const QString &connectionId,
                                                   const QStringList &allExpandedKeys,
                                                   const QString &currentSelectedKey);
QStringList mergeRestoredSubtreeExpandedKeys(const QStringList &currentExpandedKeys,
                                             const NavigatorSubtreeState &savedState,
                                             int maxExpandedKeys = 2000);

struct PinnedCatalogObject {
    QString connectionId;
    QString database;
    QString schema;
    QString objectName;
    QString objectKind;
    QString label;
    bool operator==(const PinnedCatalogObject &o) const {
        return connectionId == o.connectionId && database == o.database &&
               schema == o.schema && objectName == o.objectName &&
               objectKind == o.objectKind && label == o.label;
    }
};
bool togglePinnedCatalogObject(QVector<PinnedCatalogObject> &pins,
                               const PinnedCatalogObject &item,
                               int maxPins = 200);
QJsonArray serializePinnedCatalogObjects(const QVector<PinnedCatalogObject> &pins);
QVector<PinnedCatalogObject> parsePinnedCatalogObjects(const QJsonArray &array);

QVector<ConnectionProfile> filterQuerySelectorProfiles(const QVector<ConnectionProfile> &allProfiles,
                                                       const QSet<QString> &connectedProfileIds,
                                                       bool connectedOnly,
                                                       const QString &alwaysKeepProfileId = {});

struct PostgresSchemaListOptions {
    bool excludeSystemSchemas = true;
    bool currentSchemaOnly = false;
    bool filterByUsagePrivilege = false;
    QString nameFilter;
    int limit = 500;
    int offset = 0;
};
QString buildPostgresSchemasCatalogSql(const PostgresSchemaListOptions &options = {});

bool shouldFetchChildrenOnNodeExpand(bool hasCachedChildren,
                                     bool autoRefreshOnExpand,
                                     bool forceManualRefresh = false);

struct TableOverviewItem {
    QString schema;
    QString name;
    QString comment;
    QString engine;
    qint64 rowCount = -1;
    qint64 totalBytes = -1;
};
enum class TableOverviewSortField { Name, RowCount, TotalBytes };
QVector<TableOverviewItem> filterAndSortTableOverview(
    const QVector<TableOverviewItem> &tables,
    const QString &nameOrCommentQuery,
    TableOverviewSortField sortField = TableOverviewSortField::Name,
    bool ascending = true);

struct NavigatorFilterEmptyState {
    bool hasActiveFilter = false;
    int totalUnfilteredCount = 0;
    int visibleFilteredCount = 0;
    bool shouldOfferClearFilter = false;
    QString hintMessage;
};

NavigatorFilterEmptyState evaluateNavigatorEmptyFilterState(
    const QString &activeFilterText,
    int totalUnfilteredCount,
    int visibleFilteredCount);

struct RefreshedSchemaSelection {
    QStringList sortedSchemas;
    QString selectedSchema;
    bool previousSelectionLost = false;
};

RefreshedSchemaSelection mergeRefreshedSchemaDropdown(
    const QStringList &discoveredSchemas,
    const QString &previousSelectedSchema,
    const QString &defaultFallbackSchema = QStringLiteral("public"));

struct ConnectionGroupVisualBadge {
    QString normalizedColorHex;
    QString iconKey;
    bool valid = false;
};

ConnectionGroupVisualBadge normalizeConnectionGroupVisualBadge(
    const QString &rawColorHex,
    const QString &rawIconKey = {});

QStringList filterTablesPreservingAlphabeticalOrder(const QStringList &tables,
                                                     const QString &searchQuery,
                                                     bool caseInsensitive = true);

bool shouldThrottleSchemaDiscoveryRefresh(qint64 lastRefreshEpochMs,
                                          qint64 nowEpochMs,
                                          int minIntervalSeconds = 30,
                                          bool forceManualRefresh = false);

struct CatalogPagingPlan {
    int pageSize = 500;
    int offset = 0;
    int totalPages = 0;
    bool lazyDetailsRecommended = false;
};

CatalogPagingPlan computeLargeCatalogPagingPlan(int totalTableCount,
                                                int currentPage,
                                                int requestedPageSize = 500,
                                                int lazyThreshold = 5000);

QSet<QString> intersectExpandedTreeKeysOnRefresh(const QSet<QString> &previouslyExpandedKeys,
                                                   const QSet<QString> &currentNodeKeys);
QStringList fuzzyRankTableFilterMatches(const QStringList &tables,
                                        const QString &query,
                                        int maxResults = 200);
QString preserveExactQuotedObjectName(const QString &rawName, bool stripOuterQuotesOnly = true);
bool isIrisSystemSchemaOrTable(const QString &schemaName);

QStringList sortTablesWithPinnedFirst(const QStringList &tables,
                                      const QSet<QString> &pinnedTables,
                                      bool caseInsensitive = true);
QStringList upsertSavedSearchPattern(const QStringList &existingPatterns,
                                     const QString &newPattern,
                                     int maxPatterns = 30);

} // namespace quesail
