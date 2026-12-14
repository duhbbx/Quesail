#pragma once

#include "types.hpp"
#include <QHash>
#include <QPoint>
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

} // namespace quesail
