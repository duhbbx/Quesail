#include "quesail/modern_db_features.hpp"

#include <QTest>
#include <cmath>

using namespace quesail;

class ModernDbFeaturesTest final : public QObject {
    Q_OBJECT

private slots:
    void mysqlInstantDdlMatrix() {
        // Tail ADD COLUMN -> INSTANT on 8.0.12+ and 8.4
        const auto tailAdd = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD COLUMN note VARCHAR(200) NULL;"), 8, 0, 12);
        QCOMPARE(tailAdd.algorithm, MysqlDdlAlgorithm::Instant);
        QCOMPARE(tailAdd.lockLevel, MysqlDdlLockLevel::None);
        QVERIFY(!tailAdd.triggersFullTableCopy);
        QVERIFY(!tailAdd.blocksDml);
        QVERIFY(tailAdd.suggestedSql.contains(QLatin1String("ALGORITHM=INSTANT")));

        // AFTER col on 8.0.12 -> INPLACE (full rebuild), vs 8.0.29+ -> INSTANT
        const auto after8012 = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD COLUMN channel VARCHAR(32) AFTER user_id;"), 8, 0, 12);
        QCOMPARE(after8012.algorithm, MysqlDdlAlgorithm::Inplace);
        QCOMPARE(after8012.lockLevel, MysqlDdlLockLevel::None);
        QVERIFY(after8012.triggersFullTableCopy);
        QVERIFY(!after8012.blocksDml);

        const auto after8029 = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD COLUMN channel VARCHAR(32) AFTER user_id;"), 8, 0, 29);
        QCOMPARE(after8029.algorithm, MysqlDdlAlgorithm::Instant);
        QCOMPARE(after8029.lockLevel, MysqlDdlLockLevel::None);
        QVERIFY(!after8029.triggersFullTableCopy);
        QVERIFY(!after8029.blocksDml);

        const auto first84 = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD COLUMN tenant_id BIGINT FIRST;"), 8, 4, 0);
        QCOMPARE(first84.algorithm, MysqlDdlAlgorithm::Instant);
        QCOMPARE(first84.lockLevel, MysqlDdlLockLevel::None);

        // DROP COLUMN: INPLACE before 8.0.29, INSTANT on 8.0.29+
        const auto dropOld = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders DROP COLUMN legacy_code;"), 8, 0, 28);
        QCOMPARE(dropOld.algorithm, MysqlDdlAlgorithm::Inplace);
        QVERIFY(dropOld.triggersFullTableCopy);

        const auto dropNew = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders DROP COLUMN legacy_code;"), 8, 0, 36);
        QCOMPARE(dropNew.algorithm, MysqlDdlAlgorithm::Instant);
        QVERIFY(!dropNew.triggersFullTableCopy);

        // RENAME COLUMN & SET DEFAULT -> INSTANT
        const auto renameCol = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders RENAME COLUMN old_note TO remark;"), 8, 0, 36);
        QCOMPARE(renameCol.algorithm, MysqlDdlAlgorithm::Instant);
        QCOMPARE(renameCol.lockLevel, MysqlDdlLockLevel::None);

        const auto setDef = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ALTER COLUMN status SET DEFAULT 'pending';"), 8, 0, 36);
        QCOMPARE(setDef.algorithm, MysqlDdlAlgorithm::Instant);

        // MODIFY COLUMN INT -> BIGINT -> COPY + LOCK=SHARED
        const auto modifyType = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders MODIFY COLUMN amount BIGINT NOT NULL;"), 8, 4, 0);
        QCOMPARE(modifyType.algorithm, MysqlDdlAlgorithm::Copy);
        QCOMPARE(modifyType.lockLevel, MysqlDdlLockLevel::Shared);
        QVERIFY(modifyType.triggersFullTableCopy);
        QVERIFY(modifyType.blocksDml);
        QVERIFY(modifyType.suggestedSql.contains(QLatin1String("ALGORITHM=COPY")));

        // MODIFY VARCHAR within <=255 vs >=256 boundary
        const auto varcharSmall = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders MODIFY COLUMN note VARCHAR(200);"), 8, 0, 36);
        QCOMPARE(varcharSmall.algorithm, MysqlDdlAlgorithm::Inplace);
        QCOMPARE(varcharSmall.lockLevel, MysqlDdlLockLevel::None);
        QVERIFY(!varcharSmall.triggersFullTableCopy);

        const auto varcharLarge = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders MODIFY COLUMN note VARCHAR(500);"), 8, 0, 36);
        QCOMPARE(varcharLarge.algorithm, MysqlDdlAlgorithm::Copy);
        QCOMPARE(varcharLarge.lockLevel, MysqlDdlLockLevel::Shared);
        QVERIFY(varcharLarge.triggersFullTableCopy);

        // STORED generated column -> COPY
        const auto storedCol = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD COLUMN total BIGINT GENERATED ALWAYS AS (qty * price) STORED;"),
            8, 4, 0);
        QCOMPARE(storedCol.algorithm, MysqlDdlAlgorithm::Copy);
        QCOMPARE(storedCol.lockLevel, MysqlDdlLockLevel::Shared);
        QVERIFY(storedCol.triggersFullTableCopy);
        QVERIFY(storedCol.blocksDml);

        // ADD INDEX -> INPLACE + LOCK=NONE; FULLTEXT -> INPLACE + LOCK=SHARED
        const auto addIdx = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD INDEX idx_created (created_at);"), 8, 0, 36);
        QCOMPARE(addIdx.algorithm, MysqlDdlAlgorithm::Inplace);
        QCOMPARE(addIdx.lockLevel, MysqlDdlLockLevel::None);
        QVERIFY(!addIdx.triggersFullTableCopy);
        QVERIFY(!addIdx.blocksDml);

        const auto addFt = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD FULLTEXT INDEX ft_note (note);"), 8, 0, 36);
        QCOMPARE(addFt.algorithm, MysqlDdlAlgorithm::Inplace);
        QCOMPARE(addFt.lockLevel, MysqlDdlLockLevel::Shared);
        QVERIFY(addFt.blocksDml);

        // ADD PRIMARY KEY & CONVERT TO CHARACTER SET
        const auto addPk = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders ADD PRIMARY KEY (id);"), 8, 0, 36);
        QCOMPARE(addPk.algorithm, MysqlDdlAlgorithm::Inplace);
        QCOMPARE(addPk.lockLevel, MysqlDdlLockLevel::Shared);
        QVERIFY(addPk.triggersFullTableCopy);

        const auto convertCharset = analyzeMysqlDdlLockImpact(
            QStringLiteral("ALTER TABLE orders CONVERT TO CHARACTER SET utf8mb4;"), 8, 0, 36);
        QCOMPARE(convertCharset.algorithm, MysqlDdlAlgorithm::Copy);
        QCOMPARE(convertCharset.lockLevel, MysqlDdlLockLevel::Shared);
        QVERIFY(convertCharset.triggersFullTableCopy);
    }

    void pgMultimodalSqlBuilders() {
        const QString hnswSql = buildPgVectorIndexSql(
            QStringLiteral("public"), QStringLiteral("items"), QStringLiteral("vec"),
            PgVectorIndexKind::Hnsw, PgVectorMetric::L2, 16, 64, 100);
        QVERIFY(hnswSql.contains(QLatin1String("USING hnsw")));
        QVERIFY(hnswSql.contains(QLatin1String("vector_l2_ops")));
        QVERIFY(hnswSql.contains(QLatin1String("m = 16")));
        QVERIFY(hnswSql.contains(QLatin1String("ef_construction = 64")));

        const QString ivfSql = buildPgVectorIndexSql(
            QStringLiteral("public"), QStringLiteral("items"), QStringLiteral("vec"),
            PgVectorIndexKind::IvfFlat, PgVectorMetric::Cosine, 16, 64, 250);
        QVERIFY(ivfSql.contains(QLatin1String("USING ivfflat")));
        QVERIFY(ivfSql.contains(QLatin1String("vector_cosine_ops")));
        QVERIFY(ivfSql.contains(QLatin1String("lists = 250")));

        const QString topKSql = buildPgVectorTopKQuerySql(
            QStringLiteral("public"), QStringLiteral("items"), QStringLiteral("vec"),
            QStringLiteral("id, title"), QStringLiteral("[0.1, 0.2, 0.3]"),
            PgVectorMetric::Cosine, 15);
        QVERIFY(topKSql.contains(QLatin1String("<=>")));
        QVERIFY(topKSql.contains(QLatin1String("LIMIT 15")));
        QVERIFY(topKSql.contains(QLatin1String("::vector")));

        const QString ipSql = buildPgVectorTopKQuerySql(
            QStringLiteral("public"), QStringLiteral("items"), QStringLiteral("vec"),
            QStringLiteral("*"), QStringLiteral("[1, 0]"), PgVectorMetric::InnerProduct, 5);
        QVERIFY(ipSql.contains(QLatin1String("<#>")));

        const QString gisSql = buildPostGisProximityQuerySql(
            QStringLiteral("geo"), QStringLiteral("places"), QStringLiteral("geom"),
            121.4737, 31.2304, 4326, 25);
        QVERIFY(gisSql.contains(QLatin1String("ST_SetSRID(ST_MakePoint(")));
        QVERIFY(gisSql.contains(QLatin1String("4326")));
        QVERIFY(gisSql.contains(QLatin1String("<->")));
        QVERIFY(gisSql.contains(QLatin1String("LIMIT 25")));

        const QString ginPathOps = buildPgJsonbGinIndexSql(
            QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("payload"), true);
        QVERIFY(ginPathOps.contains(QLatin1String("USING gin")));
        QVERIFY(ginPathOps.contains(QLatin1String("jsonb_path_ops")));

        const QString ginDefault = buildPgJsonbGinIndexSql(
            QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("payload"), false);
        QVERIFY(ginDefault.contains(QLatin1String("USING gin")));
        QVERIFY(!ginDefault.contains(QLatin1String("jsonb_path_ops")));

        const QString ftsSql = buildPgTsvectorFtsSql(
            QStringLiteral("public"), QStringLiteral("articles"), QStringLiteral("body"),
            QStringLiteral("english"), QStringLiteral("quesail database"));
        QVERIFY(ftsSql.contains(QLatin1String("to_tsvector('english'")));
        QVERIFY(ftsSql.contains(QLatin1String("websearch_to_tsquery('english', 'quesail database')")));
        QVERIFY(ftsSql.contains(QLatin1String("ts_rank(")));

        const QString tsWithRetention = buildTimescaleCompressionPolicySql(
            QStringLiteral("metrics"), QStringLiteral("cpu_usage"),
            QStringLiteral("host_id"), QStringLiteral("ts DESC"),
            QStringLiteral("7 days"), QStringLiteral("90 days"));
        QVERIFY(tsWithRetention.contains(QLatin1String("timescaledb.compress")));
        QVERIFY(tsWithRetention.contains(QLatin1String("timescaledb.compress_segmentby = 'host_id'")));
        QVERIFY(tsWithRetention.contains(QLatin1String("timescaledb.compress_orderby = 'ts DESC'")));
        QVERIFY(tsWithRetention.contains(QLatin1String("add_compression_policy")));
        QVERIFY(tsWithRetention.contains(QLatin1String("add_retention_policy")));

        const QString tsNoRetention = buildTimescaleCompressionPolicySql(
            QStringLiteral("metrics"), QStringLiteral("cpu_usage"),
            QStringLiteral("host_id"), QStringLiteral("ts DESC"),
            QStringLiteral("14 days"));
        QVERIFY(tsNoRetention.contains(QLatin1String("add_compression_policy")));
        QVERIFY(!tsNoRetention.contains(QLatin1String("add_retention_policy")));
    }

    void wktGeometryParsing() {
        const auto pt = parseWktGeometry(QStringLiteral("srid=4326;point(121.47 31.23)"));
        QVERIFY(pt.valid);
        QCOMPARE(pt.typeName, QStringLiteral("POINT"));
        QCOMPARE(pt.shapes.size(), 1);
        QCOMPARE(pt.shapes.first().size(), 1);
        QVERIFY(std::abs(pt.minX - 121.47) < 1e-6);
        QVERIFY(std::abs(pt.maxY - 31.23) < 1e-6);

        const auto line = parseWktGeometry(QStringLiteral("LINESTRING (0 0, 3 4, 6 2)"));
        QVERIFY(line.valid);
        QCOMPARE(line.typeName, QStringLiteral("LINESTRING"));
        QCOMPARE(line.shapes.first().size(), 3);
        QCOMPARE(line.minX, 0.0);
        QCOMPARE(line.maxX, 6.0);
        QCOMPARE(line.minY, 0.0);
        QCOMPARE(line.maxY, 4.0);

        const auto poly = parseWktGeometry(QStringLiteral("POLYGON ((0 0, 10 0, 10 5, 0 5, 0 0))"));
        QVERIFY(poly.valid);
        QCOMPARE(poly.typeName, QStringLiteral("POLYGON"));
        QCOMPARE(poly.shapes.size(), 1);
        QCOMPARE(poly.shapes.first().size(), 5);
        QCOMPARE(poly.maxX, 10.0);
        QCOMPARE(poly.maxY, 5.0);

        const auto multiPoly = parseWktGeometry(
            QStringLiteral("SRID=4326;MULTIPOLYGON (((0 0, 2 0, 2 2, 0 2, 0 0)), ((5 5, 8 5, 8 9, 5 9, 5 5)))"));
        QVERIFY(multiPoly.valid);
        QCOMPARE(multiPoly.typeName, QStringLiteral("MULTIPOLYGON"));
        QCOMPARE(multiPoly.shapes.size(), 2);
        QCOMPARE(multiPoly.minX, 0.0);
        QCOMPARE(multiPoly.maxX, 8.0);
        QCOMPARE(multiPoly.minY, 0.0);
        QCOMPARE(multiPoly.maxY, 9.0);

        const auto multiPt = parseWktGeometry(QStringLiteral("MULTIPOINT ((1 2), (3 4))"));
        QVERIFY(multiPt.valid);
        QCOMPARE(multiPt.typeName, QStringLiteral("MULTIPOINT"));
        QCOMPARE(multiPt.shapes.size(), 2);

        const auto multiLine = parseWktGeometry(QStringLiteral("MULTILINESTRING ((0 0, 1 1), (2 2, 4 3))"));
        QVERIFY(multiLine.valid);
        QCOMPARE(multiLine.typeName, QStringLiteral("MULTILINESTRING"));
        QCOMPARE(multiLine.shapes.size(), 2);

        // Invalid inputs
        QVERIFY(!parseWktGeometry(QString()).valid);
        QVERIFY(!parseWktGeometry(QStringLiteral("NOT_WKT(1 2)")).valid);
        QVERIFY(!parseWktGeometry(QStringLiteral("POLYGON(())")).valid);
        QVERIFY(!parseWktGeometry(QStringLiteral("POINT(abc 2)")).valid);
        QVERIFY(!parseWktGeometry(QStringLiteral("LINESTRING(1 2)")).valid);
        QVERIFY(!parseWktGeometry(QStringLiteral("POINT(1 2) EXTRA")).valid);
    }

    void mvAndOracle23aiTemplates() {
        const QString pgMv = buildMaterializedViewDiagnosticSql(
            DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("mv_sales"));
        QVERIFY(pgMv.contains(QLatin1String("pg_catalog.pg_matviews")));
        QVERIFY(pgMv.contains(QLatin1String("mv_sales")));

        const QString oraMv = buildMaterializedViewDiagnosticSql(
            DatabaseKind::Oracle, QStringLiteral("app"), QStringLiteral("mv_sales"));
        QVERIFY(oraMv.contains(QLatin1String("all_mviews")));
        QVERIFY(oraMv.contains(QLatin1String("rewrite_enabled")));
        QVERIFY(oraMv.contains(QLatin1String("MV_SALES")));

        const QString dmMv = buildMaterializedViewDiagnosticSql(
            DatabaseKind::Dameng, QStringLiteral("app"), QStringLiteral("mv_sales"));
        QVERIFY(dmMv.contains(QLatin1String("sys.all_objects")));
        QVERIFY(dmMv.contains(QLatin1String("BITAND(s.info1, 512) > 0")));

        const QString mvLog = buildOracleMvLogSql(
            QStringLiteral("APP"), QStringLiteral("ORDERS"), true, true);
        QVERIFY(mvLog.contains(QLatin1String("CREATE MATERIALIZED VIEW LOG ON")));
        QVERIFY(mvLog.contains(QLatin1String("WITH ROWID")));
        QVERIFY(mvLog.contains(QLatin1String("INCLUDING NEW VALUES")));

        const QString mvFast = buildOracleMvFastRefreshSql(
            QStringLiteral("APP"), QStringLiteral("MV_SALES"), true);
        QVERIFY(mvFast.contains(QLatin1String("REFRESH FAST ON DEMAND")));
        QVERIFY(mvFast.contains(QLatin1String("ENABLE QUERY REWRITE")));
        QVERIFY(mvFast.contains(QLatin1String("DBMS_MVIEW.REFRESH")));

        const QString oraVec = buildOracle23VectorIndexSql(
            QStringLiteral("APP"), QStringLiteral("DOCS"), QStringLiteral("EMBEDDING"), 95);
        QVERIFY(oraVec.contains(QLatin1String("CREATE VECTOR INDEX")));
        QVERIFY(oraVec.contains(QLatin1String("ORGANIZATION INMEMORY NEIGHBOR GRAPH")));
        QVERIFY(oraVec.contains(QLatin1String("TARGET ACCURACY 95")));

        const QString oraDv = buildOracle23JsonDualityViewSql(
            QStringLiteral("APP"), QStringLiteral("ORDERS_DV"), QStringLiteral("ORDERS"), QStringLiteral("o"));
        QVERIFY(oraDv.contains(QLatin1String("JSON RELATIONAL DUALITY VIEW")));
        QVERIFY(oraDv.contains(QLatin1String("WITH INSERT UPDATE DELETE")));

        const QString oraGraph = buildOracle23PropertyGraphSql(
            QStringLiteral("APP"), QStringLiteral("FIN_GRAPH"), QStringLiteral("ACCOUNTS"), QStringLiteral("TXNS"));
        QVERIFY(oraGraph.contains(QLatin1String("CREATE PROPERTY GRAPH")));
        QVERIFY(oraGraph.contains(QLatin1String("VERTEX TABLES")));
        QVERIFY(oraGraph.contains(QLatin1String("EDGE TABLES")));
        QVERIFY(oraGraph.contains(QLatin1String("GRAPH_TABLE")));
    }
};

QTEST_GUILESS_MAIN(ModernDbFeaturesTest)
#include "modern_db_features_test.moc"
