// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Classification
// ---------------------------------------------------------------------------

enum class AnalyticsDwDbaEngine {
    Databend,
    Vertica,
    Teradata,
    Exasol
};

bool isAnalyticsDwDbaKind(DatabaseKind kind);
AnalyticsDwDbaEngine analyticsDwDbaEngineForKind(DatabaseKind kind);
QString analyticsDwDbaEngineKey(AnalyticsDwDbaEngine engine);
QString analyticsDwDbaEngineDisplayName(AnalyticsDwDbaEngine engine);

// ---------------------------------------------------------------------------
// Identifier Validation, Quoting & Credential Redaction
// ---------------------------------------------------------------------------

QString quoteAnalyticsDwDbaIdentifier(AnalyticsDwDbaEngine engine,
                                      const QString &identifier,
                                      const QString &label = {});

QString quoteAnalyticsDwDbaQualifiedName(AnalyticsDwDbaEngine engine,
                                         const QString &schemaName,
                                         const QString &tableName);

QString redactAnalyticsDwDbaSecrets(const QString &text);

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Resources
// ---------------------------------------------------------------------------

struct AnalyticsDwDbaNodeInfo {
    QString name;
    QString roleOrType;
    QString address;
    QString state;
    QString versionOrDetail;
};

struct AnalyticsDwDbaResourceInfo {
    QString name;
    QString metricA;
    QString metricB;
    QString metricC;
    QString stateOrNote;
};

QString buildAnalyticsDwDbaNodesSql(AnalyticsDwDbaEngine engine,
                                    int limit = 100);
QVector<AnalyticsDwDbaNodeInfo> parseAnalyticsDwDbaNodes(
    AnalyticsDwDbaEngine engine,
    const QueryResult &result);

QString buildAnalyticsDwDbaResourcesSql(AnalyticsDwDbaEngine engine,
                                        const QString &filter = {},
                                        int limit = 100);
QVector<AnalyticsDwDbaResourceInfo> parseAnalyticsDwDbaResources(
    AnalyticsDwDbaEngine engine,
    const QueryResult &result);

// ---------------------------------------------------------------------------
// 2. Storage, Compaction & Projection
// ---------------------------------------------------------------------------

struct AnalyticsDwDbaStorageInfo {
    QString schemaName;
    QString objectName;
    QString subObject;
    qint64 rowCount = 0;
    qint64 usedBytes = 0;
    QString extraMetric;
};

QString buildAnalyticsDwDbaStorageSql(AnalyticsDwDbaEngine engine,
                                      const QString &schemaName = {},
                                      const QString &tableName = {},
                                      int limit = 100);
QVector<AnalyticsDwDbaStorageInfo> parseAnalyticsDwDbaStorage(
    AnalyticsDwDbaEngine engine,
    const QueryResult &result);

QString buildAnalyticsDwDbaOptimizeSql(AnalyticsDwDbaEngine engine,
                                       const QString &schemaName,
                                       const QString &tableName,
                                       bool deepOption = false);

// ---------------------------------------------------------------------------
// 3. Slow Queries & Session Kill
// ---------------------------------------------------------------------------

struct AnalyticsDwDbaSessionInfo {
    QString sessionOrQueryId;
    QString userName;
    QString clientOrHost;
    QString state;
    QString durationOrCpu;
    QString queryText;
};

QString buildAnalyticsDwDbaSessionsSql(AnalyticsDwDbaEngine engine,
                                       double minThreshold = 0.0,
                                       int limit = 100);
QVector<AnalyticsDwDbaSessionInfo> parseAnalyticsDwDbaSessions(
    AnalyticsDwDbaEngine engine,
    const QueryResult &result);

QString buildAnalyticsDwDbaKillSessionSql(AnalyticsDwDbaEngine engine,
                                          const QString &sessionOrQueryId);

// ---------------------------------------------------------------------------
// 4. Statistics Maintenance & Redacted Export Wizard
// ---------------------------------------------------------------------------

struct AnalyticsDwDbaExportSpec {
    QString schemaName;
    QString tableName;
    QString targetPath;
    QString format = QStringLiteral("parquet");
    QString host;
    int port = 0;
    QString user;
    QString database;
    bool remoteTarget = false;
};

QString buildAnalyticsDwDbaAnalyzeStatsSql(AnalyticsDwDbaEngine engine,
                                           const QString &schemaName,
                                           const QString &tableName,
                                           const QStringList &columns = {});

QString buildAnalyticsDwDbaExportSqlTemplate(AnalyticsDwDbaEngine engine,
                                             const AnalyticsDwDbaExportSpec &spec);

QString buildAnalyticsDwDbaExportCliTemplate(AnalyticsDwDbaEngine engine,
                                             const AnalyticsDwDbaExportSpec &spec);

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeAnalyticsDwDbaSql(
    const ConnectionProfile &profile,
    const QString &sql,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

QVector<AnalyticsDwDbaNodeInfo> fetchAnalyticsDwDbaNodes(
    const ConnectionProfile &profile,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<AnalyticsDwDbaResourceInfo> fetchAnalyticsDwDbaResources(
    const ConnectionProfile &profile,
    const QString &filter = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<AnalyticsDwDbaStorageInfo> fetchAnalyticsDwDbaStorage(
    const ConnectionProfile &profile,
    const QString &schemaName = {},
    const QString &tableName = {},
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

QVector<AnalyticsDwDbaSessionInfo> fetchAnalyticsDwDbaSessions(
    const ConnectionProfile &profile,
    double minThreshold = 0.0,
    int limit = 100,
    const Cancellation &cancel = {},
    QString *errorOut = nullptr);

} // namespace quesail
