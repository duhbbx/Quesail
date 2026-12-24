// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Validation, Escaping & Dialect Helpers
// ---------------------------------------------------------------------------

bool Neo4jDbaIsNebula(DatabaseKind kind);
QString Neo4jDbaValidateIdentifier(const QString &name);
QString Neo4jDbaValidateDatabaseName(const QString &name);
QString Neo4jDbaEscapeStringLiteral(const QString &value);
QString Neo4jDbaValidateCsvUrl(const QString &url);
QString Neo4jDbaJsonObjectToCypherMap(const QString &jsonText);
QString Neo4jDbaJsonScalarToCypherLiteral(const QString &jsonValueText);

// ---------------------------------------------------------------------------
// 1. Everyday Features: Schema Overview
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildListLabelsCypher();
QString Neo4jDbaBuildListRelationshipTypesCypher();
QString Neo4jDbaBuildListPropertyKeysCypher();
QString Neo4jDbaBuildSchemaVisualizationCypher();
QString Neo4jDbaBuildLabelCountsCypher(const QStringList &labels = {});

// ---------------------------------------------------------------------------
// 2. Everyday Features: Visual Node & Relationship CRUD Cypher Builders
// ---------------------------------------------------------------------------

enum class Neo4jDbaNodeWriteMode {
    Create,
    Merge,
    Set,
    DetachDelete
};

struct Neo4jDbaNodeCrudOptions {
    QString label;
    QString keyProperty;
    QString keyValueJson;
    QString propertiesJson;
    Neo4jDbaNodeWriteMode mode = Neo4jDbaNodeWriteMode::Merge;
};

enum class Neo4jDbaRelWriteMode {
    Connect,
    Merge,
    Disconnect
};

struct Neo4jDbaRelCrudOptions {
    QString fromLabel;
    QString fromKeyProperty;
    QString fromKeyValueJson;
    QString relationshipType;
    QString toLabel;
    QString toKeyProperty;
    QString toKeyValueJson;
    QString propertiesJson;
    Neo4jDbaRelWriteMode mode = Neo4jDbaRelWriteMode::Merge;
};

QString Neo4jDbaBuildNodeCrudCypher(const Neo4jDbaNodeCrudOptions &options);
QString Neo4jDbaBuildRelCrudCypher(const Neo4jDbaRelCrudOptions &options);

// ---------------------------------------------------------------------------
// 3. Everyday Features: LOAD CSV Bulk Import Generator
// ---------------------------------------------------------------------------

struct Neo4jDbaCsvImportOptions {
    QString csvUrl;
    QString label;
    QString fieldMappingJson;
    QString mergeKeyProperty;
    int batchSize = 1000;
    bool useMerge = true;
    bool withHeaders = true;
    QString fieldTerminator;
};

QString Neo4jDbaBuildLoadCsvCypher(const Neo4jDbaCsvImportOptions &options);

// ---------------------------------------------------------------------------
// 4. Everyday Features: EXPLAIN / PROFILE Plan Runner & Bottleneck Analyzer
// ---------------------------------------------------------------------------

struct Neo4jDbaPlanFinding {
    QString severity;       // "critical", "warning", "info"
    QString operatorName;
    QString issue;
    QString recommendation;
};

struct Neo4jDbaPlanAnalysis {
    qint64 totalDbHits = 0;
    qint64 maxRows = 0;
    qint64 pageCacheHits = 0;
    qint64 pageCacheMisses = 0;
    double pageCacheMissRate = 0.0;
    QStringList operators;
    QVector<Neo4jDbaPlanFinding> findings;
    QString summary;
};

QString Neo4jDbaBuildExplainCypher(const QString &cypher, bool profile = false);
Neo4jDbaPlanAnalysis analyzeNeo4jQueryPlan(const QString &planText,
                                            qint64 totalDbHits = 0,
                                            qint64 pageCacheHits = 0,
                                            qint64 pageCacheMisses = 0);
Neo4jDbaPlanAnalysis analyzeNeo4jQueryPlan(const QueryResult &result);

// ---------------------------------------------------------------------------
// 5. DBA: Constraints & Indexes Manager
// ---------------------------------------------------------------------------

enum class Neo4jDbaIndexKind {
    Range,
    Text,
    Point,
    Fulltext,
    Vector
};

enum class Neo4jDbaConstraintKind {
    Unique,
    NotNull,
    NodeKey,
    RelationshipKey
};

struct Neo4jDbaIndexSpec {
    Neo4jDbaIndexKind kind = Neo4jDbaIndexKind::Range;
    bool isRelationship = false;
    QString name;
    QStringList tokens;
    QStringList properties;
    int vectorDimensions = 0;
    QString vectorSimilarity; // e.g. "cosine", "euclidean"
    bool ifNotExists = true;
};

struct Neo4jDbaConstraintSpec {
    Neo4jDbaConstraintKind kind = Neo4jDbaConstraintKind::Unique;
    bool isRelationship = false;
    QString name;
    QString token;
    QStringList properties;
    bool ifNotExists = true;
};

struct Neo4jDbaIndexEntry {
    QString name;
    QString state;
    QString type;
    QString entityType;
    QString labelsOrTypes;
    QString properties;
    double populationPercent = 0.0;
    QString owningConstraint;
};

struct Neo4jDbaConstraintEntry {
    QString name;
    QString type;
    QString entityType;
    QString labelsOrTypes;
    QString properties;
};

QString Neo4jDbaBuildShowIndexesCypher();
QString Neo4jDbaBuildShowConstraintsCypher();
QString Neo4jDbaBuildCreateIndexCypher(const Neo4jDbaIndexSpec &spec);
QString Neo4jDbaBuildDropIndexCypher(const QString &name, bool ifExists = true);
QString Neo4jDbaBuildCreateConstraintCypher(const Neo4jDbaConstraintSpec &spec);
QString Neo4jDbaBuildDropConstraintCypher(const QString &name, bool ifExists = true);
QVector<Neo4jDbaIndexEntry> Neo4jDbaParseIndexes(const QueryResult &result);
QVector<Neo4jDbaConstraintEntry> Neo4jDbaParseConstraints(const QueryResult &result);

// ---------------------------------------------------------------------------
// 6. DBA: Active Transactions Monitor
// ---------------------------------------------------------------------------

struct Neo4jDbaTransactionEntry {
    QString transactionId;
    QString database;
    QString username;
    QString status;
    QString currentQuery;
    QString elapsedTime;
    qint64 allocatedBytes = 0;
};

QString Neo4jDbaBuildShowTransactionsCypher();
QString Neo4jDbaBuildTerminateTransactionCypher(const QString &transactionId);
QVector<Neo4jDbaTransactionEntry> Neo4jDbaParseTransactions(const QueryResult &result);

// ---------------------------------------------------------------------------
// 7. DBA: Multi-Database Lifecycle
// ---------------------------------------------------------------------------

struct Neo4jDbaDatabaseEntry {
    QString name;
    QString role;
    QString requestedStatus;
    QString currentStatus;
    QString error;
    bool isDefault = false;
    bool isHome = false;
};

QString Neo4jDbaBuildShowDatabasesCypher();
QString Neo4jDbaBuildCreateDatabaseCypher(const QString &name, bool ifNotExists = true);
QString Neo4jDbaBuildStartDatabaseCypher(const QString &name);
QString Neo4jDbaBuildStopDatabaseCypher(const QString &name);
QString Neo4jDbaBuildDropDatabaseCypher(const QString &name,
                                        bool ifExists = true,
                                        bool destroyData = true);
QVector<Neo4jDbaDatabaseEntry> Neo4jDbaParseDatabases(const QueryResult &result);

// ---------------------------------------------------------------------------
// 8. DBA: Server Components, Settings, Store/PageCache Diagnostics & RBAC
// ---------------------------------------------------------------------------

QString Neo4jDbaBuildComponentsCypher();
QString Neo4jDbaBuildShowSettingsCypher(const QString &nameFilter = {});
QString Neo4jDbaBuildStatsRetrieveCypher(const QString &section = QStringLiteral("GRAPH COUNTS"));

QString Neo4jDbaBuildShowUsersCypher();
QString Neo4jDbaBuildShowRolesCypher();
QString Neo4jDbaBuildRoleAssignmentCypher(bool grant, const QString &role, const QString &username);
QString Neo4jDbaBuildPrivilegeCypher(bool grant,
                                     const QString &privilege,
                                     const QString &database,
                                     const QString &role);

// ---------------------------------------------------------------------------
// 9. NebulaGraph nGQL Operations
// ---------------------------------------------------------------------------

QString NebulaDbaBuildShowSpacesNgql();
QString NebulaDbaBuildShowHostsNgql();
QString NebulaDbaBuildShowSessionsNgql();
QString NebulaDbaBuildShowJobsNgql();
QString NebulaDbaBuildShowTagsNgql();
QString NebulaDbaBuildShowEdgesNgql();
QString NebulaDbaBuildKillQueryNgql(qint64 sessionId, qint64 planId);
QString NebulaDbaBuildSubmitJobNgql(const QString &jobKind);
QString NebulaDbaBuildBalanceDataNgql();

// ---------------------------------------------------------------------------
// 10. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult Neo4jDbaExecuteCypher(
    const ConnectionProfile &profile,
    const QString &database,
    const QString &statement,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
