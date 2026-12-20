// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

/**
 * Execution algorithm predicted for a MySQL ALTER TABLE statement.
 */
enum class MysqlDdlAlgorithm {
    Instant,
    Inplace,
    Copy,
    Unknown
};

/**
 * Lock level required during MySQL online DDL execution.
 */
enum class MysqlDdlLockLevel {
    None,
    Shared,
    Exclusive,
    Default
};

/**
 * Result of pre-flight lock and table-copy impact analysis for MySQL DDL.
 */
struct MysqlDdlLockImpact {
    MysqlDdlAlgorithm algorithm = MysqlDdlAlgorithm::Unknown;
    MysqlDdlLockLevel lockLevel = MysqlDdlLockLevel::Default;
    bool triggersFullTableCopy = false;
    bool blocksDml = false;
    QString summary;
    QString detail;
    QString suggestedSql;
};

/**
 * Analyzes an ALTER TABLE statement against a target MySQL version (8.0.x / 8.4.x)
 * and predicts its algorithm, lock level, full-table-copy risk, and DML blocking.
 */
MysqlDdlLockImpact analyzeMysqlDdlLockImpact(const QString &alterSql,
                                             int mysqlMajor = 8,
                                             int mysqlMinor = 0,
                                             int mysqlPatch = 36);

/**
 * Distance metric supported by pgvector indexes and similarity operators.
 */
enum class PgVectorMetric {
    L2,
    Cosine,
    InnerProduct
};

/**
 * Index algorithm supported by pgvector.
 */
enum class PgVectorIndexKind {
    Hnsw,
    IvfFlat
};

/**
 * Builds a pgvector CREATE INDEX statement (HNSW or IVFFlat).
 */
QString buildPgVectorIndexSql(const QString &schema,
                                const QString &table,
                                const QString &column,
                                PgVectorIndexKind kind,
                                PgVectorMetric metric,
                                int m = 16,
                                int efConstruction = 64,
                                int lists = 100);

/**
 * Builds a pgvector Top-K similarity query using <->, <=>, or <#>.
 */
QString buildPgVectorTopKQuerySql(const QString &schema,
                                    const QString &table,
                                    const QString &column,
                                    const QString &selectCols,
                                    const QString &vectorLiteral,
                                    PgVectorMetric metric,
                                    int topK = 10);

/**
 * 2D Cartesian / geographic coordinate pair parsed from WKT.
 */
struct GeoPoint {
    double x = 0.0;
    double y = 0.0;
};

/**
 * Parsed WKT / EWKT geometry shapes and bounding box.
 */
struct ParsedWktGeometry {
    bool valid = false;
    QString typeName;
    QVector<QVector<GeoPoint>> shapes;
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
    QString error;
};

/**
 * Parses POINT, LINESTRING, POLYGON, MULTIPOINT, MULTILINESTRING, and MULTIPOLYGON
 * WKT strings (case-insensitive, stripping optional EWKT SRID=...; prefix).
 */
ParsedWktGeometry parseWktGeometry(const QString &wkt);

/**
 * Builds a PostGIS KNN proximity query ordered by <-> distance.
 */
QString buildPostGisProximityQuerySql(const QString &schema,
                                       const QString &table,
                                       const QString &geomCol,
                                       double lon,
                                       double lat,
                                       int srid = 4326,
                                       int limit = 50);

/**
 * Builds a PostgreSQL GIN index statement for a JSONB column.
 */
QString buildPgJsonbGinIndexSql(const QString &schema,
                                  const QString &table,
                                  const QString &column,
                                  bool jsonbPathOps = true);

/**
 * Builds a PostgreSQL tsvector GIN index and full-text search query.
 */
QString buildPgTsvectorFtsSql(const QString &schema,
                                const QString &table,
                                const QString &textCol,
                                const QString &langConfig = QStringLiteral("simple"),
                                const QString &queryText = {});

/**
 * Builds TimescaleDB hypertable compression settings, compression policy, and optional retention policy.
 */
QString buildTimescaleCompressionPolicySql(const QString &schema,
                                             const QString &hypertable,
                                             const QString &segmentBy,
                                             const QString &orderBy,
                                             const QString &compressAfter = QStringLiteral("7 days"),
                                             const QString &dropAfter = {});

/**
 * Builds catalog diagnostic SQL for materialized views on PostgreSQL, Oracle, or Dameng (DM8).
 */
QString buildMaterializedViewDiagnosticSql(DatabaseKind kind,
                                           const QString &schema,
                                           const QString &viewName = {});

/**
 * Builds an Oracle CREATE MATERIALIZED VIEW LOG statement on a base table.
 */
QString buildOracleMvLogSql(const QString &schema,
                            const QString &baseTable,
                            bool withRowId = true,
                            bool includingNewValues = true);

/**
 * Builds Oracle fast-refresh / query-rewrite DDL and DBMS_MVIEW.REFRESH invocation.
 */
QString buildOracleMvFastRefreshSql(const QString &schema,
                                    const QString &mvName,
                                    bool enableQueryRewrite = true);

/**
 * Builds an Oracle 23ai AI Vector Search CREATE VECTOR INDEX statement.
 */
QString buildOracle23VectorIndexSql(const QString &schema,
                                      const QString &table,
                                      const QString &column,
                                      int targetAccuracy = 95);

/**
 * Builds an Oracle 23ai JSON Relational Duality View DDL statement.
 */
QString buildOracle23JsonDualityViewSql(const QString &schema,
                                         const QString &viewName,
                                         const QString &rootTable,
                                         const QString &rootAlias);

/**
 * Builds an Oracle 23ai SQL/PGQ property graph DDL and GRAPH_TABLE query.
 */
QString buildOracle23PropertyGraphSql(const QString &schema,
                                       const QString &graphName,
                                       const QString &vertexTable,
                                       const QString &edgeTable);

} // namespace quesail
