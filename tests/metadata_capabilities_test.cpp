// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/db_monitor.hpp"
#include "quesail/metadata_capabilities.hpp"

#include <QTest>
#include <stdexcept>

using namespace quesail;

namespace {

class MockMetadataDb final : public Database {
public:
    QString version;
    explicit MockMetadataDb(QString v = QStringLiteral("8.0.36")) : version(std::move(v)) {}

    QueryResult execute(const QString &, QueryLimits, const Cancellation &) override { return {}; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version; }
};

} // namespace

class MetadataCapabilitiesTest final : public QObject {
    Q_OBJECT

private slots:
    void parseVersionsAcrossEngines() {
        const auto m57 = parseServerVersion(DatabaseKind::MySQL, QStringLiteral("5.7.44-log"));
        QVERIFY(m57.valid && m57.major == 5 && m57.minor == 7 && m57.patch == 44);

        const auto m84 = parseServerVersion(DatabaseKind::MySQL, QStringLiteral("8.4.3"));
        QVERIFY(m84.valid && m84.major == 8 && m84.minor == 4 && m84.patch == 3);

        const auto maria = parseServerVersion(DatabaseKind::MariaDB, QStringLiteral("11.4.2-MariaDB-ubu2404"));
        QVERIFY(maria.valid && maria.major == 11 && maria.minor == 4 && maria.patch == 2);
        QCOMPARE(maria.vendorTag, QStringLiteral("MariaDB"));

        const auto tidb = parseServerVersion(DatabaseKind::TiDB, QStringLiteral("8.0.11-TiDB-v8.5.0"));
        QVERIFY(tidb.valid && tidb.major == 8 && tidb.minor == 0 && tidb.patch == 11);
        QCOMPARE(tidb.vendorTag, QStringLiteral("TiDB-8.5.0"));

        const auto ob = parseServerVersion(DatabaseKind::OceanBase, QStringLiteral("5.7.25-OceanBase_CE-v4.3.5.0"));
        QVERIFY(ob.valid && ob.major == 5 && ob.minor == 7 && ob.patch == 25);
        QCOMPARE(ob.vendorTag, QStringLiteral("OceanBase-4.3.5"));

        const auto og = parseServerVersion(
            DatabaseKind::OpenGauss,
            QStringLiteral("PostgreSQL 9.2.4 (openGauss 5.0.2 build 486259f9) compiled at 2024-05-15"));
        QVERIFY(og.valid && og.major == 5 && og.minor == 0 && og.patch == 2);
        QCOMPARE(og.vendorTag, QStringLiteral("openGauss"));

        const auto pg = parseServerVersion(DatabaseKind::PostgreSQL, QStringLiteral("PostgreSQL 16.4 on aarch64"));
        QVERIFY(pg.valid && pg.major == 16 && pg.minor == 4 && pg.patch == 0);

        const auto ora = parseServerVersion(
            DatabaseKind::Oracle,
            QStringLiteral("Oracle Database 23ai Free Release 23.26.0.0.0 - Develop, Learn, and Run for Free"));
        QVERIFY(ora.valid && ora.major == 23 && ora.minor == 26 && ora.patch == 0);

        const auto dm8 = parseServerVersion(DatabaseKind::Dameng, QStringLiteral("DM Database Server 64 V8"));
        QVERIFY(dm8.valid && dm8.major == 8 && dm8.minor == 0 && dm8.patch == 0);
        QCOMPARE(dm8.vendorTag, QStringLiteral("DM"));

        const auto mssql = parseServerVersion(
            DatabaseKind::SQLServer,
            QStringLiteral("Microsoft SQL Server 2022 (RTM-CU15) - 16.0.4135.4 (X64)"));
        QVERIFY(mssql.valid && mssql.major == 16 && mssql.minor == 0 && mssql.patch == 4135);

        const auto empty = parseServerVersion(DatabaseKind::MySQL, QString{});
        QVERIFY(!empty.valid);
    }

    void capabilityInflectionPoints() {
        // MySQL 5.7 vs 8.0.12 vs 8.0.13 vs 8.0.15 vs 8.0.16 vs 8.4
        const auto m57 = resolveMetadataCapabilities(DatabaseKind::MySQL, QStringLiteral("5.7.44"));
        QVERIFY(m57.supports(MetadataFeature::MysqlGeneratedColumns));
        QVERIFY(m57.supports(MetadataFeature::MysqlGlobalStatusInfoSchema));
        QVERIFY(!m57.supports(MetadataFeature::MysqlInvisibleIndexes));
        QVERIFY(!m57.supports(MetadataFeature::MysqlStatisticsExpression));
        QVERIFY(!m57.supports(MetadataFeature::MysqlCheckConstraintsView));

        const auto m8012 = resolveMetadataCapabilities(DatabaseKind::MySQL, QStringLiteral("8.0.12"));
        QVERIFY(m8012.supports(MetadataFeature::MysqlInvisibleIndexes));
        QVERIFY(!m8012.supports(MetadataFeature::MysqlStatisticsExpression));
        QVERIFY(!m8012.supports(MetadataFeature::MysqlGlobalStatusInfoSchema));

        const auto m8013 = resolveMetadataCapabilities(DatabaseKind::MySQL, QStringLiteral("8.0.13"));
        QVERIFY(m8013.supports(MetadataFeature::MysqlStatisticsExpression));
        QVERIFY(!m8013.supports(MetadataFeature::MysqlCheckConstraintsView));

        const auto m8016 = resolveMetadataCapabilities(DatabaseKind::MySQL, QStringLiteral("8.0.16"));
        QVERIFY(m8016.supports(MetadataFeature::MysqlCheckConstraintsView));

        const auto m84 = resolveMetadataCapabilities(DatabaseKind::MySQL, QStringLiteral("8.4.2"));
        QVERIFY(m84.supports(MetadataFeature::MysqlStatisticsExpression));
        QVERIFY(m84.supports(MetadataFeature::MysqlCheckConstraintsView));
        QVERIFY(!m84.supports(MetadataFeature::MysqlGlobalStatusInfoSchema));

        // MariaDB
        const auto maria106 = resolveMetadataCapabilities(DatabaseKind::MariaDB, QStringLiteral("10.6.18-MariaDB"));
        QVERIFY(maria106.supports(MetadataFeature::MysqlCheckConstraintsView));
        QVERIFY(maria106.supports(MetadataFeature::MysqlGlobalStatusInfoSchema));
        QVERIFY(!maria106.supports(MetadataFeature::MysqlStatisticsExpression));

        // PostgreSQL 9.6 -> 10 -> 11 -> 12 -> 14 -> 15
        const auto pg96 = resolveMetadataCapabilities(DatabaseKind::PostgreSQL, QStringLiteral("9.6.24"));
        QVERIFY(!pg96.supports(MetadataFeature::PgDeclarativePartitions));
        QVERIFY(!pg96.supports(MetadataFeature::PgProcProkind));

        const auto pg10 = resolveMetadataCapabilities(DatabaseKind::PostgreSQL, QStringLiteral("10.23"));
        QVERIFY(pg10.supports(MetadataFeature::PgDeclarativePartitions));
        QVERIFY(!pg10.supports(MetadataFeature::PgProcProkind));

        const auto pg11 = resolveMetadataCapabilities(DatabaseKind::PostgreSQL, QStringLiteral("11.22"));
        QVERIFY(pg11.supports(MetadataFeature::PgProcProkind));
        QVERIFY(!pg11.supports(MetadataFeature::PgGeneratedColumns));

        const auto pg12 = resolveMetadataCapabilities(DatabaseKind::PostgreSQL, QStringLiteral("12.20"));
        QVERIFY(pg12.supports(MetadataFeature::PgGeneratedColumns));
        QVERIFY(!pg12.supports(MetadataFeature::PgStatActivityQueryId));

        const auto pg14 = resolveMetadataCapabilities(DatabaseKind::PostgreSQL, QStringLiteral("14.12"));
        QVERIFY(pg14.supports(MetadataFeature::PgStatActivityQueryId));
        QVERIFY(!pg14.supports(MetadataFeature::PgIndexNullsNotDistinct));

        const auto pg15 = resolveMetadataCapabilities(DatabaseKind::PostgreSQL, QStringLiteral("15.8"));
        QVERIFY(pg15.supports(MetadataFeature::PgIndexNullsNotDistinct));

        // openGauss must NOT inherit PostgreSQL prokind/partition bits.
        const auto og5 = resolveMetadataCapabilities(DatabaseKind::OpenGauss, QStringLiteral("(openGauss 5.0.2 build abc)"));
        QVERIFY(!og5.supports(MetadataFeature::PgProcProkind));
        QVERIFY(!og5.supports(MetadataFeature::PgDeclarativePartitions));

        // Oracle 11g vs 19c / 23ai
        const auto ora11 = resolveMetadataCapabilities(DatabaseKind::Oracle, QStringLiteral("Oracle Release 11.2.0.4.0"));
        QVERIFY(!ora11.supports(MetadataFeature::OracleCdbViews));
        QVERIFY(!ora11.supports(MetadataFeature::OracleIdentityColumns));
        QVERIFY(ora11.supports(MetadataFeature::OracleDbaViews));

        const auto ora23 = resolveMetadataCapabilities(DatabaseKind::Oracle, QStringLiteral("Oracle Database 23ai Release 23.26.0.0.0"));
        QVERIFY(ora23.supports(MetadataFeature::OracleCdbViews));
        QVERIFY(ora23.supports(MetadataFeature::OracleIdentityColumns));

        // Dameng V7 vs V8
        const auto dm7 = resolveMetadataCapabilities(DatabaseKind::Dameng, QStringLiteral("DM Database Server 64 V7"));
        QVERIFY(!dm7.supports(MetadataFeature::DamengV8Views));
        const auto dm8 = resolveMetadataCapabilities(DatabaseKind::Dameng, QStringLiteral("DM Database Server 64 V8"));
        QVERIFY(dm8.supports(MetadataFeature::DamengV8Views));

        // Consolidated feature bits (15..25)
        QVERIFY(!m57.supports(MetadataFeature::MysqlRoles));
        QVERIFY(m57.supports(MetadataFeature::MysqlNativeAuthDefault));
        QVERIFY(m8016.supports(MetadataFeature::MysqlCheckConstraintsEnforced));
        QVERIFY(m84.supports(MetadataFeature::MysqlRoles));
        QVERIFY(!m84.supports(MetadataFeature::MysqlNativeAuthDefault));
        QVERIFY(m84.supports(MetadataFeature::MysqlEventScheduler));
        QVERIFY(maria106.supports(MetadataFeature::MariaDbSequences));
        QVERIFY(!pg96.supports(MetadataFeature::PgIdentityColumns));
        QVERIFY(pg10.supports(MetadataFeature::PgIdentityColumns));
        QVERIFY(!pg11.supports(MetadataFeature::PgExplainSettings));
        QVERIFY(pg12.supports(MetadataFeature::PgExplainSettings));
        QVERIFY(!ora11.supports(MetadataFeature::OracleMetadataFilter));
        QVERIFY(ora23.supports(MetadataFeature::OracleMetadataFilter));

        const auto ms2014 = resolveMetadataCapabilities(DatabaseKind::SQLServer, QStringLiteral("Microsoft SQL Server 2014 - 12.0.6024.0"));
        QVERIFY(!ms2014.supports(MetadataFeature::SqlServerDropIfExists));
        QVERIFY(!ms2014.supports(MetadataFeature::SqlServerStringAgg));
        const auto ms2022 = resolveMetadataCapabilities(DatabaseKind::SQLServer, QStringLiteral("Microsoft SQL Server 2022 - 16.0.4135.4"));
        QVERIFY(ms2022.supports(MetadataFeature::SqlServerDropIfExists));
        QVERIFY(ms2022.supports(MetadataFeature::SqlServerStringAgg));

        const auto c4 = resolveMetadataCapabilities(DatabaseKind::Cassandra, QStringLiteral("4.1.5"));
        QVERIFY(!c4.supports(MetadataFeature::CassandraStorageAttachedIndex));
        const auto c5 = resolveMetadataCapabilities(DatabaseKind::Cassandra, QStringLiteral("5.0.2"));
        QVERIFY(c5.supports(MetadataFeature::CassandraStorageAttachedIndex));

        const auto tidbNative = parseVendorNativeVersion(DatabaseKind::TiDB, QStringLiteral("8.0.11-TiDB-v8.5.0"));
        QVERIFY(tidbNative.valid && tidbNative.major == 8 && tidbNative.minor == 5 && tidbNative.patch == 0);
        const auto obNative = parseVendorNativeVersion(DatabaseKind::OceanBase, QStringLiteral("5.7.25-OceanBase_CE-v4.3.5.0"));
        QVERIFY(obNative.valid && obNative.major == 4 && obNative.minor == 3 && obNative.patch == 5);
        const auto crdbNative = parseVendorNativeVersion(DatabaseKind::CockroachDb, QStringLiteral("CockroachDB CCL v24.1.2"));
        QVERIFY(crdbNative.valid && crdbNative.major == 24 && crdbNative.minor == 1 && crdbNative.patch == 2);
    }

    void versionedSqlVariantSelection() {
        static const VersionedSqlVariant kVariants[] = {
            {0, 0, 0, 9, 5, 99, "LEGACY"},
            {9, 6, 0, 9, 99, 99, "MID"},
            {10, 0, 0, -1, -1, -1, "MODERN"},
        };
        QCOMPARE(selectVersionedMetadataSql(parseServerVersion(DatabaseKind::PostgreSQL, QStringLiteral("9.4.26")), kVariants, 3),
                 QStringLiteral("LEGACY"));
        QCOMPARE(selectVersionedMetadataSql(parseServerVersion(DatabaseKind::PostgreSQL, QStringLiteral("9.6.24")), kVariants, 3),
                 QStringLiteral("MID"));
        QCOMPARE(selectVersionedMetadataSql(parseServerVersion(DatabaseKind::PostgreSQL, QStringLiteral("16.4")), kVariants, 3),
                 QStringLiteral("MODERN"));
        QCOMPARE(selectVersionedMetadataSql(ParsedServerVersion{}, kVariants, 3),
                 QStringLiteral("MODERN"));

        // Verify db_monitor PG version-aware overload preserves unified aliases.
        const QString pg94Sql = sessionsQuerySql(DatabaseKind::PostgreSQL, QStringLiteral("9.4.26"));
        const QString pg16Sql = sessionsQuerySql(DatabaseKind::PostgreSQL, QStringLiteral("16.4"));
        QVERIFY(pg94Sql.contains(QStringLiteral("waiting")));
        QVERIFY(!pg94Sql.contains(QStringLiteral("backend_type")));
        QVERIFY(pg16Sql.contains(QStringLiteral("backend_type")));
        QVERIFY(pg16Sql.contains(QStringLiteral("pg_blocking_pids")));
    }

    void missingSchemaErrorClassification() {
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("Unknown column 'expression' in 'field list'")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("Unknown table 'GLOBAL_STATUS' in information_schema")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("ERROR: column a.attgenerated does not exist")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("ORA-00942: table or view does not exist")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("ORA-00904: \"FOO\": invalid identifier")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("Invalid column name 'x'")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("无效的表或视图名[V$SESSION]")));
        QVERIFY(isMissingMetadataSchemaError(QStringLiteral("无效的列名[FOO]")));

        QVERIFY(!isMissingMetadataSchemaError(QStringLiteral("Access denied for user 'u'@'%'")));
        QVERIFY(!isMissingMetadataSchemaError(QStringLiteral("permission denied for relation pg_stat_activity")));
        QVERIFY(!isMissingMetadataSchemaError(QStringLiteral("ORA-01031: insufficient privileges")));
        QVERIFY(!isMissingMetadataSchemaError(QStringLiteral("Connection refused")));
        QVERIFY(!isMissingMetadataSchemaError(QStringLiteral("query timeout")));
        QVERIFY(!isMissingMetadataSchemaError(QStringLiteral("syntax error at or near 'FROM'")));
        QVERIFY(!isMissingMetadataSchemaError(QString{}));
    }

    void sessionDowngradeCachingBehavior() {
        MockMetadataDb db(QStringLiteral("8.0.36"));
        const auto caps = resolveMetadataCapabilities(DatabaseKind::MySQL, db.serverVersion());
        const Cancellation cancel = cancellation();

        // 1. Success keeps feature enabled.
        int primaryCalls = 0;
        int fallbackCalls = 0;
        const int okVal = executeMetadataWithFallback(
            db, caps, MetadataFeature::MysqlStatisticsExpression, cancel,
            [&] { ++primaryCalls; return 42; },
            [&] { ++fallbackCalls; return 7; });
        QCOMPARE(okVal, 42);
        QCOMPARE(primaryCalls, 1);
        QCOMPARE(fallbackCalls, 0);
        QVERIFY(effectiveMetadataFeature(db, caps, MetadataFeature::MysqlStatisticsExpression));

        // 2. Missing-column error downgrades once and caches disabled bit on session.
        primaryCalls = 0;
        fallbackCalls = 0;
        const int fb1 = executeMetadataWithFallback(
            db, caps, MetadataFeature::MysqlStatisticsExpression, cancel,
            [&] { ++primaryCalls; throw std::runtime_error("Unknown column 'expression' in 'field list'"); return 1; },
            [&] { ++fallbackCalls; return 9; });
        QCOMPARE(fb1, 9);
        QCOMPARE(primaryCalls, 1);
        QCOMPARE(fallbackCalls, 1);
        QVERIFY(!effectiveMetadataFeature(db, caps, MetadataFeature::MysqlStatisticsExpression));

        const int fb2 = executeMetadataWithFallback(
            db, caps, MetadataFeature::MysqlStatisticsExpression, cancel,
            [&] { ++primaryCalls; return 1; },
            [&] { ++fallbackCalls; return 9; });
        QCOMPARE(fb2, 9);
        QCOMPARE(primaryCalls, 1); // Skipped primary on 2nd call!
        QCOMPARE(fallbackCalls, 2);

        // 3. Auth error must NOT disable the feature.
        db.resetMetadataFeatureOverrides();
        bool rethrown = false;
        try {
            (void)executeMetadataWithFallback(
                db, caps, MetadataFeature::MysqlStatisticsExpression, cancel,
                [&] { throw std::runtime_error("Access denied for user 'ro'"); return 1; },
                [&] { return 2; });
        } catch (const std::runtime_error &) {
            rethrown = true;
        }
        QVERIFY(rethrown);
        QVERIFY(effectiveMetadataFeature(db, caps, MetadataFeature::MysqlStatisticsExpression));

        // 4. Cancelled token must NOT disable the feature.
        const Cancellation cancelled = cancellation();
        cancelled->store(true);
        rethrown = false;
        try {
            (void)executeMetadataWithFallback(
                db, caps, MetadataFeature::MysqlStatisticsExpression, cancelled,
                [&] { throw std::runtime_error("Unknown column 'expression'"); return 1; },
                [&] { return 2; });
        } catch (const std::runtime_error &) {
            rethrown = true;
        }
        QVERIFY(rethrown);
        QVERIFY(effectiveMetadataFeature(db, caps, MetadataFeature::MysqlStatisticsExpression));
    }
};

QTEST_GUILESS_MAIN(MetadataCapabilitiesTest)
#include "metadata_capabilities_test.moc"
