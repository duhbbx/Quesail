// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "types.hpp"

#include <QHash>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

class Database;

/**
 * @brief Supported ClickHouse MergeTree family table engines.
 */
enum class ClickHouseEngine {
    MergeTree,
    ReplacingMergeTree,
    SummingMergeTree,
    AggregatingMergeTree,
    CollapsingMergeTree,
    ReplicatedMergeTree
};

/**
 * @brief Column specification shared by ClickHouse, Apache Doris, and StarRocks table designers.
 */
struct OlapColumnSpec {
    QString name;
    QString type;
    bool nullable = false;
    QString defaultExpr;
    QString comment;
    QString codec;
    QString aggregateKind;
    bool isKey = false;
    QString originalName;
};

/**
 * @brief Ordered ALTER TABLE statements plus non-fatal warnings and blocking errors.
 */
struct OlapTableAlterResult {
    QStringList statements;
    QStringList warnings;
    QStringList errors;
};

/**
 * @brief ClickHouse native MergeTree-family table specification.
 */
struct ClickHouseTableSpec {
    QString database;
    QString tableName;
    ClickHouseEngine engine = ClickHouseEngine::MergeTree;
    QVector<OlapColumnSpec> columns;
    QStringList orderBy;
    QString partitionBy;
    QString primaryKey;
    QString ttlExpr;
    QString replacingVersionCol;
    QString replicatedZooPath;
    QString replicatedReplicaName;
    QHash<QString, QString> settings;
    QString comment;
};

/**
 * @brief Table data model kinds for Apache Doris and StarRocks.
 */
enum class DorisModelKind {
    Duplicate,
    Aggregate,
    Unique,
    PrimaryKey
};

/**
 * @brief Apache Doris / StarRocks OLAP table specification.
 */
struct DorisTableSpec {
    QString catalog;
    QString database;
    QString tableName;
    bool starRocks = false;
    DorisModelKind modelKind = DorisModelKind::Duplicate;
    QVector<OlapColumnSpec> columns;
    QStringList keyColumns;
    QString partitionByRangeOrList;
    QStringList distributedHashColumns;
    bool distributedRandom = false;
    int buckets = 8;
    int replicationNum = 1;
    QString comment;
    QVector<QPair<QString, QString>> externalProperties;
};

/**
 * @brief Returns the canonical ClickHouse engine keyword name.
 */
QString clickHouseEngineName(ClickHouseEngine engine);

/**
 * @brief Returns the Doris/StarRocks key model keyword (e.g. DUPLICATE KEY, PRIMARY KEY).
 */
QString dorisModelKeyword(DorisModelKind modelKind, bool starRocks = false);

/**
 * @brief Validates a ClickHouse table specification. Returns empty list if valid,
 *        or Simplified Chinese diagnostic error messages otherwise.
 */
QStringList validateClickHouseTableSpec(const ClickHouseTableSpec &spec);

/**
 * @brief Validates an Apache Doris or StarRocks table specification. Returns empty list if valid,
 *        or Simplified Chinese diagnostic error messages otherwise.
 */
QStringList validateDorisTableSpec(const DorisTableSpec &spec);

/**
 * @brief Generates a ClickHouse CREATE TABLE DDL statement from @p spec.
 *        Returns an empty string if validation fails.
 */
QString buildClickHouseCreateTableSql(const ClickHouseTableSpec &spec);

/**
 * @brief Generates a ClickHouse ALTER TABLE ... MODIFY TTL statement.
 *        Returns an empty string if inputs fail validation.
 */
QString buildClickHouseAlterTtlSql(const QString &database,
                                    const QString &tableName,
                                    const QString &ttlExpr);

/**
 * @brief Generates an Apache Doris or StarRocks CREATE TABLE DDL statement from @p spec.
 *        Returns an empty string if validation fails.
 */
QString buildDorisCreateTableSql(const DorisTableSpec &spec);

/**
 * @brief Reads an existing ClickHouse table specification from system.tables and system.columns.
 */
ClickHouseTableSpec readClickHouseTableSpec(Database &db,
                                            const ConnectionProfile &profile,
                                            const QString &database,
                                            const QString &table,
                                            const Cancellation &cancel,
                                            QString *errorOut = nullptr);

/**
 * @brief Reads an existing Apache Doris or StarRocks table specification from
 *        SHOW CREATE TABLE and information_schema.columns.
 */
DorisTableSpec readDorisTableSpec(Database &db,
                                  const ConnectionProfile &profile,
                                  const QString &database,
                                  const QString &table,
                                  const Cancellation &cancel,
                                  QString *errorOut = nullptr);

/**
 * @brief Computes ordered ClickHouse ALTER TABLE statements transforming @p before into @p after.
 *        Immutable clause changes emit warnings instead of unsafe DDL.
 */
OlapTableAlterResult buildClickHouseAlterTableSql(const ClickHouseTableSpec &before,
                                                  const ClickHouseTableSpec &after);

/**
 * @brief Computes ordered Apache Doris or StarRocks ALTER TABLE statements transforming @p before into @p after.
 *        Immutable model, key, partition, or distribution changes emit warnings instead of unsafe DDL.
 */
OlapTableAlterResult buildDorisAlterTableSql(const DorisTableSpec &before,
                                             const DorisTableSpec &after);

} // namespace quesail
