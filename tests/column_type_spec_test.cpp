// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/column_type_spec.hpp"
#include "quesail/table_design.hpp"

#include <QtTest/QtTest>

using namespace quesail;

class ColumnTypeSpecTest final : public QObject {
    Q_OBJECT

private slots:
    void fixedScalarStrippingAcrossDialects() {
        const QVector<DatabaseKind> nonMySql{
            DatabaseKind::Firebird,
            DatabaseKind::PostgreSQL,
            DatabaseKind::Kingbase,
            DatabaseKind::OpenGauss,
            DatabaseKind::SQLServer,
            DatabaseKind::Oracle,
            DatabaseKind::Dameng,
            DatabaseKind::YashanDb,
            DatabaseKind::Db2,
            DatabaseKind::DuckDb,
            DatabaseKind::H2,
            DatabaseKind::HsqlDb,
            DatabaseKind::Derby,
            DatabaseKind::Informix,
        };
        for (int i = 0; i < int(nonMySql.size()); ++i) {
            const DatabaseKind k = nonMySql.at(i);
            QVERIFY2(!columnTypeSupportsLength(k, QStringLiteral("BIGINT")),
                     qPrintable(databaseKindName(k)));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BIGINT(18)")),
                     QStringLiteral("BIGINT"));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("INTEGER(10)")),
                     QStringLiteral("INTEGER"));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BOOLEAN(1)")),
                     QStringLiteral("BOOLEAN"));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("DATE(8)")),
                     QStringLiteral("DATE"));
            if (k != DatabaseKind::Db2) {
                QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BLOB(64) SUB_TYPE TEXT")),
                         QStringLiteral("BLOB SUB_TYPE TEXT"));
            } else {
                QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BLOB(64)")),
                         QStringLiteral("BLOB(64)"));
            }
        }

        // MySQL family preserves legacy integer display width and repairs modifier order.
        QVERIFY(columnTypeSupportsLength(DatabaseKind::MySQL, QStringLiteral("BIGINT")));
        QVERIFY(!columnTypeSupportsScale(DatabaseKind::MySQL, QStringLiteral("BIGINT")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::MySQL, QStringLiteral("BIGINT(20)")),
                 QStringLiteral("BIGINT(20)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::MariaDB, QStringLiteral("INT UNSIGNED(11)")),
                 QStringLiteral("INT(11) UNSIGNED"));
        QCOMPARE(normalizeMySqlColumnDimensions(QStringLiteral("BIGINT ZEROFILL(20)")),
                 QStringLiteral("BIGINT(20) ZEROFILL"));
    }

    void temporalPrecisionAndTrailingClauses() {
        QVERIFY(!columnTypeSupportsLength(DatabaseKind::Firebird, QStringLiteral("TIMESTAMP")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Firebird, QStringLiteral("TIMESTAMP(6)")),
                 QStringLiteral("TIMESTAMP"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Firebird,
                                               QStringLiteral("TIMESTAMP(6) WITH TIME ZONE")),
                 QStringLiteral("TIMESTAMP WITH TIME ZONE"));

        QVERIFY(columnTypeSupportsLength(DatabaseKind::PostgreSQL, QStringLiteral("TIMESTAMP")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::PostgreSQL,
                                               QStringLiteral("TIMESTAMP(6) WITH TIME ZONE")),
                 QStringLiteral("TIMESTAMP(6) WITH TIME ZONE"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Oracle,
                                               QStringLiteral("TIMESTAMP(6) WITH TIME ZONE")),
                 QStringLiteral("TIMESTAMP(6) WITH TIME ZONE"));

        bool accepted = false;
        const QString pgTs = applyColumnTypeDimensionEdit(
            DatabaseKind::PostgreSQL, QStringLiteral("TIMESTAMP WITH TIME ZONE"),
            QStringLiteral("3"), QString{}, false, &accepted);
        QVERIFY(accepted);
        QCOMPARE(pgTs, QStringLiteral("TIMESTAMP(3) WITH TIME ZONE"));

        // Array suffix preserved on PG fixed scalars.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::PostgreSQL, QStringLiteral("INTEGER(4)[]")),
                 QStringLiteral("INTEGER[]"));
    }

    void maxLengthScaleAndUnits() {
        QVERIFY(columnTypeAllowsMaxLength(DatabaseKind::SQLServer, QStringLiteral("NVARCHAR")));
        QVERIFY(!columnTypeAllowsMaxLength(DatabaseKind::Firebird, QStringLiteral("VARCHAR")));
        QVERIFY(!columnTypeAllowsMaxLength(DatabaseKind::MySQL, QStringLiteral("VARCHAR")));
        QVERIFY(!columnTypeAllowsMaxLength(DatabaseKind::PostgreSQL, QStringLiteral("VARCHAR")));
        QVERIFY(columnTypeAllowsMaxLength(DatabaseKind::Spanner, QStringLiteral("STRING")));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Access, QStringLiteral("TEXT")));

        bool accepted = false;
        QCOMPARE(applyColumnTypeDimensionEdit(DatabaseKind::SQLServer, QStringLiteral("NVARCHAR"),
                                              QStringLiteral("MAX"), QString{}, false, &accepted),
                 QStringLiteral("NVARCHAR(MAX)"));
        QVERIFY(accepted);

        applyColumnTypeDimensionEdit(DatabaseKind::Firebird, QStringLiteral("VARCHAR(255)"),
                                     QStringLiteral("MAX"), QString{}, false, &accepted);
        QVERIFY(!accepted);

        // Numeric scale allowed across dialects.
        QVERIFY(columnTypeSupportsScale(DatabaseKind::Firebird, QStringLiteral("NUMERIC(18, 2)")));
        QVERIFY(columnTypeSupportsScale(DatabaseKind::PostgreSQL, QStringLiteral("NUMERIC")));
        QVERIFY(columnTypeSupportsScale(DatabaseKind::Oracle, QStringLiteral("NUMBER")));
        QCOMPARE(applyColumnTypeDimensionEdit(DatabaseKind::Firebird, QStringLiteral("NUMERIC(18, 2)"),
                                              QString{}, QStringLiteral("4"), true, &accepted),
                 QStringLiteral("NUMERIC(18,4)"));
        QVERIFY(accepted);

        // Oracle/Dameng length unit preserved on normalization.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Oracle, QStringLiteral("VARCHAR2(64 BYTE)")),
                 QStringLiteral("VARCHAR2(64 BYTE)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Dameng, QStringLiteral("VARCHAR(64 CHAR)")),
                 QStringLiteral("VARCHAR(64 CHAR)"));

        // Float scale allowed only on MySQL family.
        QVERIFY(columnTypeSupportsScale(DatabaseKind::MySQL, QStringLiteral("DOUBLE")));
        QVERIFY(!columnTypeSupportsScale(DatabaseKind::Firebird, QStringLiteral("DOUBLE PRECISION")));
        QVERIFY(!columnTypeSupportsScale(DatabaseKind::PostgreSQL, QStringLiteral("FLOAT")));
    }

    void choiceMembersAndCustomTypesPreserved() {
        QVERIFY(columnTypeHasChoiceMembers(QStringLiteral("ENUM('a','b')")));
        QVERIFY(!columnTypeSupportsLength(DatabaseKind::MySQL, QStringLiteral("ENUM('a','b')")));
        QVERIFY(!columnTypeSupportsScale(DatabaseKind::MySQL, QStringLiteral("SET('x','y')")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::MySQL, QStringLiteral("ENUM('a','b')")),
                 QStringLiteral("ENUM('a','b')"));

        // ClickHouse / user domains untouched.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, QStringLiteral("FixedString(16)")),
                 QStringLiteral("FixedString(16)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, QStringLiteral("Nullable(Int64)")),
                 QStringLiteral("Nullable(Int64)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Firebird, QStringLiteral("D_AMOUNT")),
                 QStringLiteral("D_AMOUNT"));
    }

    void mysqlAndSingleStoreSpecifics() {
        QVERIFY(columnTypeSupportsLength(DatabaseKind::MySQL, QStringLiteral("BIT")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::MySQL, QStringLiteral("BIT(8)")),
                 QStringLiteral("BIT(8)"));
        bool accepted = false;
        QCOMPARE(applyColumnTypeDimensionEdit(DatabaseKind::MySQL, QStringLiteral("BIT(8)"),
                                              QStringLiteral("16"), QString{}, false, &accepted),
                 QStringLiteral("BIT(16)"));
        QVERIFY(accepted);

        QVERIFY(columnTypeSupportsLength(DatabaseKind::MySQL, QStringLiteral("YEAR")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::MySQL, QStringLiteral("YEAR(4)")),
                 QStringLiteral("YEAR(4)"));

        QVERIFY(columnTypeSupportsLength(DatabaseKind::SingleStore, QStringLiteral("BIGINT")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SingleStore, QStringLiteral("BIGINT(20)")),
                 QStringLiteral("BIGINT(20)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SingleStore, QStringLiteral("INT UNSIGNED(11)")),
                 QStringLiteral("INT(11) UNSIGNED"));
    }

    void oracleDamengSqlServerAndPostgresDerivatives() {
        // Oracle & Dameng: CHAR/BYTE length unit extraction, display base, and edit preservation.
        const ColumnDimensionParts oraParts =
            extractColumnTypeDimensions(QStringLiteral("VARCHAR2(64 CHAR)"));
        QVERIFY(oraParts.hasDimensions);
        QCOMPARE(oraParts.length, QStringLiteral("64"));
        QCOMPARE(oraParts.unit, QStringLiteral("CHAR"));
        QCOMPARE(columnTypeDisplayBase(QStringLiteral("VARCHAR2(64 CHAR)")),
                 QStringLiteral("VARCHAR2"));

        bool accepted = false;
        QCOMPARE(applyColumnTypeDimensionEdit(DatabaseKind::Oracle, QStringLiteral("VARCHAR2(64 CHAR)"),
                                              QStringLiteral("128"), QString{}, false, &accepted),
                 QStringLiteral("VARCHAR2(128 CHAR)"));
        QVERIFY(accepted);
        QCOMPARE(applyColumnTypeDimensionEdit(DatabaseKind::Dameng, QStringLiteral("VARCHAR(32 BYTE)"),
                                              QStringLiteral("64"), QString{}, false, &accepted),
                 QStringLiteral("VARCHAR(64 BYTE)"));
        QVERIFY(accepted);

        QVERIFY(columnTypeSupportsLength(DatabaseKind::Oracle, QStringLiteral("FLOAT")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Oracle, QStringLiteral("FLOAT(126)")),
                 QStringLiteral("FLOAT(126)"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Dameng, QStringLiteral("FLOAT")));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Oracle, QStringLiteral("UROWID")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Oracle, QStringLiteral("UROWID(4000)")),
                 QStringLiteral("UROWID(4000)"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Dameng, QStringLiteral("UROWID")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Oracle, QStringLiteral("LONG RAW(100)")),
                 QStringLiteral("LONG RAW"));

        // SQL Server: DATETIME takes no precision; DATETIME2/TIME/DATETIMEOFFSET/FLOAT do.
        QVERIFY(!columnTypeSupportsLength(DatabaseKind::SQLServer, QStringLiteral("DATETIME")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SQLServer, QStringLiteral("DATETIME(3)")),
                 QStringLiteral("DATETIME"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::SQLServer, QStringLiteral("DATETIME2")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SQLServer, QStringLiteral("DATETIME2(7)")),
                 QStringLiteral("DATETIME2(7)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SQLServer, QStringLiteral("TIME(3)")),
                 QStringLiteral("TIME(3)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SQLServer, QStringLiteral("DATETIMEOFFSET(6)")),
                 QStringLiteral("DATETIMEOFFSET(6)"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::SQLServer, QStringLiteral("FLOAT")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SQLServer, QStringLiteral("FLOAT(53)")),
                 QStringLiteral("FLOAT(53)"));
        for (const QString &t : QStringList{
                 QStringLiteral("ROWVERSION"),
                 QStringLiteral("HIERARCHYID"),
                 QStringLiteral("SQL_VARIANT"),
                 QStringLiteral("GEOGRAPHY"),
             }) {
            QVERIFY2(!columnTypeSupportsLength(DatabaseKind::SQLServer, t), qPrintable(t));
        }

        // PostgreSQL derivatives: BIT(8) and FLOAT(24) preserved.
        const QVector<DatabaseKind> pgDerivs{
            DatabaseKind::Redshift,
            DatabaseKind::Hologres,
            DatabaseKind::RisingWave,
            DatabaseKind::Materialize,
            DatabaseKind::SpannerPostgres,
            DatabaseKind::KwDb,
        };
        for (int i = 0; i < int(pgDerivs.size()); ++i) {
            const DatabaseKind k = pgDerivs.at(i);
            QVERIFY2(columnTypeSupportsLength(k, QStringLiteral("BIT")), qPrintable(databaseKindName(k)));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BIT(8)")), QStringLiteral("BIT(8)"));
            QVERIFY2(columnTypeSupportsLength(k, QStringLiteral("FLOAT")), qPrintable(databaseKindName(k)));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("FLOAT(24)")), QStringLiteral("FLOAT(24)"));
        }
    }

    void db2AndSapHanaSpecifics() {
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Db2, QStringLiteral("CLOB")));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Db2, QStringLiteral("BLOB")));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Db2, QStringLiteral("VARGRAPHIC")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Db2, QStringLiteral("CLOB(1M)")),
                 QStringLiteral("CLOB(1M)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Db2, QStringLiteral("BLOB(64K)")),
                 QStringLiteral("BLOB(64K)"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Db2, QStringLiteral("VARGRAPHIC(128)")),
                 QStringLiteral("VARGRAPHIC(128)"));

        bool accepted = false;
        QCOMPARE(applyColumnTypeDimensionEdit(DatabaseKind::Db2, QStringLiteral("CLOB(1M)"),
                                              QStringLiteral("2M"), QString{}, false, &accepted),
                 QStringLiteral("CLOB(2M)"));
        QVERIFY(accepted);

        // Size unit suffixes rejected on non-Db2 string lengths.
        applyColumnTypeDimensionEdit(DatabaseKind::MySQL, QStringLiteral("VARCHAR(64)"),
                                     QStringLiteral("1M"), QString{}, false, &accepted);
        QVERIFY(!accepted);

        // SAP HANA: SMALLDECIMAL & SECONDDATE take no length; ALPHANUM/SHORTTEXT do.
        QVERIFY(!columnTypeSupportsLength(DatabaseKind::SapHana, QStringLiteral("SMALLDECIMAL")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SapHana, QStringLiteral("SMALLDECIMAL(18,2)")),
                 QStringLiteral("SMALLDECIMAL"));
        QVERIFY(!columnTypeSupportsLength(DatabaseKind::SapHana, QStringLiteral("SECONDDATE")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SapHana, QStringLiteral("SECONDDATE(3)")),
                 QStringLiteral("SECONDDATE"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::SapHana, QStringLiteral("ALPHANUM")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SapHana, QStringLiteral("ALPHANUM(32)")),
                 QStringLiteral("ALPHANUM(32)"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::SapHana, QStringLiteral("SHORTTEXT")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::SapHana, QStringLiteral("SHORTTEXT(128)")),
                 QStringLiteral("SHORTTEXT(128)"));
    }

    void olapCloudTimeSeriesEmbeddedAndCql() {
        // STRING(255) stripped on engines where STRING has no length.
        const QVector<DatabaseKind> noLenStringKinds{
            DatabaseKind::ClickHouse,
            DatabaseKind::Doris,
            DatabaseKind::StarRocks,
            DatabaseKind::Hive,
            DatabaseKind::SparkSql,
            DatabaseKind::DatabricksSql,
            DatabaseKind::Databend,
            DatabaseKind::QuestDb,
            DatabaseKind::CnosDb,
            DatabaseKind::IoTDb,
            DatabaseKind::ManticoreSearch,
        };
        for (int i = 0; i < int(noLenStringKinds.size()); ++i) {
            const DatabaseKind k = noLenStringKinds.at(i);
            QVERIFY2(!columnTypeSupportsLength(k, QStringLiteral("STRING")),
                     qPrintable(databaseKindName(k)));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("STRING(255)")),
                     QStringLiteral("STRING"));
        }
        // BigQuery STRING(L) and Spanner STRING(MAX) stay parameterized.
        QVERIFY(columnTypeSupportsLength(DatabaseKind::BigQuery, QStringLiteral("STRING")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::BigQuery, QStringLiteral("STRING(100)")),
                 QStringLiteral("STRING(100)"));
        QVERIFY(columnTypeAllowsMaxLength(DatabaseKind::Spanner, QStringLiteral("STRING")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Spanner, QStringLiteral("STRING(MAX)")),
                 QStringLiteral("STRING(MAX)"));

        // Temporal precision stripped on dialects that reject TIMESTAMP(p).
        const QVector<DatabaseKind> noTsPrecKinds{
            DatabaseKind::DuckDb,
            DatabaseKind::BigQuery,
            DatabaseKind::Spanner,
            DatabaseKind::Tdengine,
            DatabaseKind::QuestDb,
            DatabaseKind::Derby,
            DatabaseKind::Turso,
            DatabaseKind::CloudflareD1,
            DatabaseKind::Rqlite,
            DatabaseKind::IoTDb,
            DatabaseKind::CnosDb,
            DatabaseKind::ManticoreSearch,
        };
        for (int i = 0; i < int(noTsPrecKinds.size()); ++i) {
            const DatabaseKind k = noTsPrecKinds.at(i);
            QVERIFY2(!columnTypeSupportsLength(k, QStringLiteral("TIMESTAMP")),
                     qPrintable(databaseKindName(k)));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("TIMESTAMP(6)")),
                     QStringLiteral("TIMESTAMP"));
        }

        // DuckDB unsigned ints & high-res timestamps.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::DuckDb, QStringLiteral("UBIGINT(10)")),
                 QStringLiteral("UBIGINT"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::DuckDb, QStringLiteral("TIMESTAMP_NS(6)")),
                 QStringLiteral("TIMESTAMP_NS"));

        // QuestDB.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::QuestDb, QStringLiteral("VARCHAR(255)")),
                 QStringLiteral("VARCHAR"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::QuestDb, QStringLiteral("BINARY(16)")),
                 QStringLiteral("BINARY"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::QuestDb, QStringLiteral("SYMBOL(32)")),
                 QStringLiteral("SYMBOL"));
        QVERIFY(!columnTypeSupportsLength(DatabaseKind::QuestDb, QStringLiteral("GEOHASH(8c)")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::QuestDb, QStringLiteral("GEOHASH(8c)")),
                 QStringLiteral("GEOHASH(8c)"));
        QVERIFY(columnTypeSupportsScale(DatabaseKind::QuestDb, QStringLiteral("DECIMAL(18,2)")));

        // ClickHouse scalars vs wrappers / timezone args.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, QStringLiteral("String(255)")),
                 QStringLiteral("String"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, QStringLiteral("Float64(8)")),
                 QStringLiteral("Float64"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, QStringLiteral("DateTime(3)")),
                 QStringLiteral("DateTime"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, QStringLiteral("DateTime('UTC')")),
                 QStringLiteral("DateTime('UTC')"));
        for (const QString &wrapped : QStringList{
                 QStringLiteral("DateTime64(3, 'UTC')"),
                 QStringLiteral("Nullable(Int64)"),
                 QStringLiteral("FixedString(16)"),
             }) {
            QVERIFY2(!columnTypeSupportsLength(DatabaseKind::ClickHouse, wrapped), qPrintable(wrapped));
            QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::ClickHouse, wrapped), wrapped);
        }

        // BigQuery / Spanner compound generic types untouched & display base preserved.
        for (const QString &compound : QStringList{
                 QStringLiteral("ARRAY<STRING(MAX)>"),
                 QStringLiteral("STRUCT<a INT64>"),
             }) {
            QVERIFY2(!columnTypeSupportsLength(DatabaseKind::BigQuery, compound), qPrintable(compound));
            QCOMPARE(columnTypeDisplayBase(compound), compound);
        }

        // Access, Teradata, TDengine, Hive/Spark/Databricks/Databend BINARY.
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Access, QStringLiteral("MEMO(255)")),
                 QStringLiteral("MEMO"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Access, QStringLiteral("BYTE(4)")),
                 QStringLiteral("BYTE"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Access, QStringLiteral("OLE(16)")),
                 QStringLiteral("OLE"));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Access, QStringLiteral("TEXT(255)")),
                 QStringLiteral("TEXT(255)"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Teradata, QStringLiteral("BYTE")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Teradata, QStringLiteral("BYTE(16)")),
                 QStringLiteral("BYTE(16)"));
        QVERIFY(columnTypeSupportsLength(DatabaseKind::Tdengine, QStringLiteral("GEOMETRY")));
        QCOMPARE(normalizeColumnTypeDimensions(DatabaseKind::Tdengine, QStringLiteral("GEOMETRY(100)")),
                 QStringLiteral("GEOMETRY(100)"));
        for (const DatabaseKind k : QVector<DatabaseKind>{
                 DatabaseKind::Hive, DatabaseKind::SparkSql, DatabaseKind::DatabricksSql, DatabaseKind::Databend}) {
            QVERIFY2(!columnTypeSupportsLength(k, QStringLiteral("BINARY")),
                     qPrintable(databaseKindName(k)));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BINARY(16)")),
                     QStringLiteral("BINARY"));
        }

        // Cassandra / ScyllaDB (CQL).
        for (const DatabaseKind k : QVector<DatabaseKind>{DatabaseKind::Cassandra, DatabaseKind::ScyllaDb}) {
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("varchar(255)")),
                     QStringLiteral("varchar"));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("decimal(18,2)")),
                     QStringLiteral("decimal"));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("timestamp(3)")),
                     QStringLiteral("timestamp"));
            QVERIFY(!columnTypeSupportsLength(k, QStringLiteral("list<text>")));
            QVERIFY(!columnTypeSupportsLength(k, QStringLiteral("map<text, int>")));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("list<text>")),
                     QStringLiteral("list<text>"));
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("map<text, int>")),
                     QStringLiteral("map<text, int>"));
        }
    }

    void firebirdCreateTableRegression() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Firebird;
        profile.database = QStringLiteral("test.fdb");

        TableDefinition def;
        def.node.kind = QStringLiteral("table");
        def.node.object = QStringLiteral("ddddd");
        def.node.name = QStringLiteral("ddddd");
        def.comment = QStringLiteral("测试表");

        TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("BIGINT(18)");
        idCol.nullable = false;
        idCol.primaryKey = 1;
        idCol.comment = QStringLiteral("主键");
        def.columns.append(idCol);

        TableColumn vcCol;
        vcCol.name = QStringLiteral("column_2");
        vcCol.type = QStringLiteral("VARCHAR(255)");
        vcCol.nullable = true;
        def.columns.append(vcCol);

        const QStringList stmts = tableChangeSql(profile, {}, def);
        const QString joined = stmts.join(QLatin1Char('\n'));
        QVERIFY2(joined.contains(QStringLiteral("\"id\" BIGINT NOT NULL")), qPrintable(joined));
        QVERIFY2(!joined.contains(QStringLiteral("BIGINT(18)")), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("\"column_2\" VARCHAR(255)")), qPrintable(joined));
    }

    void defaultAndCommonColumnTypesAcrossDialects() {
        QCOMPARE(defaultColumnType(DatabaseKind::ClickHouse), QStringLiteral("String"));
        QCOMPARE(defaultColumnType(DatabaseKind::Cassandra), QStringLiteral("text"));
        QCOMPARE(defaultColumnType(DatabaseKind::ScyllaDb), QStringLiteral("text"));
        QCOMPARE(defaultColumnType(DatabaseKind::Oracle), QStringLiteral("VARCHAR2(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::YashanDb), QStringLiteral("VARCHAR2(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::SQLServer), QStringLiteral("NVARCHAR(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::SapHana), QStringLiteral("NVARCHAR(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::Spanner), QStringLiteral("STRING(MAX)"));
        QCOMPARE(defaultColumnType(DatabaseKind::BigQuery), QStringLiteral("STRING"));
        QCOMPARE(defaultColumnType(DatabaseKind::Hive), QStringLiteral("STRING"));
        QCOMPARE(defaultColumnType(DatabaseKind::Databend), QStringLiteral("STRING"));
        QCOMPARE(defaultColumnType(DatabaseKind::QuestDb), QStringLiteral("VARCHAR"));
        QCOMPARE(defaultColumnType(DatabaseKind::DuckDb), QStringLiteral("VARCHAR"));
        QCOMPARE(defaultColumnType(DatabaseKind::SQLite), QStringLiteral("TEXT"));
        QCOMPARE(defaultColumnType(DatabaseKind::Turso), QStringLiteral("TEXT"));
        QCOMPARE(defaultColumnType(DatabaseKind::ManticoreSearch), QStringLiteral("TEXT"));
        QCOMPARE(defaultColumnType(DatabaseKind::Access), QStringLiteral("TEXT(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::PostgreSQL), QStringLiteral("varchar(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::MySQL), QStringLiteral("VARCHAR(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::Doris), QStringLiteral("VARCHAR(255)"));
        QCOMPARE(defaultColumnType(DatabaseKind::Firebird), QStringLiteral("VARCHAR(255)"));

        const QVector<DatabaseKind> sampleKinds{
            DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::Firebird,
            DatabaseKind::PostgreSQL, DatabaseKind::Oracle, DatabaseKind::Dameng,
            DatabaseKind::SQLServer, DatabaseKind::Db2, DatabaseKind::SapHana,
            DatabaseKind::DuckDb, DatabaseKind::SQLite, DatabaseKind::ClickHouse,
            DatabaseKind::Doris, DatabaseKind::Databend, DatabaseKind::BigQuery,
            DatabaseKind::Spanner, DatabaseKind::QuestDb, DatabaseKind::Tdengine,
            DatabaseKind::Access, DatabaseKind::Cassandra,
        };
        for (int i = 0; i < int(sampleKinds.size()); ++i) {
            const DatabaseKind k = sampleKinds.at(i);
            const QStringList choices = commonColumnTypes(k);
            QVERIFY2(!choices.isEmpty(), qPrintable(databaseKindName(k)));
            for (const QString &t : choices) {
                QCOMPARE(normalizeColumnTypeDimensions(k, t), t);
            }
            const QString defType = defaultColumnType(k);
            QCOMPARE(normalizeColumnTypeDimensions(k, defType), defType);
        }
    }

    void dedicatedEnginesNormalizeViaTableChangeSql() {
        auto makeDef = [](DatabaseKind kind, const QString &db, const QString &schema,
                          const QString &table, const QVector<TableColumn> &cols,
                          const QString &engine = {}) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = db;
            TableDefinition def;
            def.node.kind = QStringLiteral("table");
            def.node.database = db;
            def.node.schema = schema;
            def.node.object = table;
            def.node.name = table;
            def.engine = engine;
            def.columns = cols;
            return qMakePair(p, def);
        };
        auto makeCol = [](const QString &name, const QString &type, bool nullable = true, int pk = 0) {
            TableColumn c;
            c.name = name;
            c.type = type;
            c.nullable = nullable;
            c.primaryKey = pk;
            return c;
        };

        // ClickHouse
        {
            const auto pair = makeDef(DatabaseKind::ClickHouse, QStringLiteral("analytics"), {},
                                      QStringLiteral("events"),
                                      {makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, 1),
                                       makeCol(QStringLiteral("name"), QStringLiteral("String(255)"))},
                                      QStringLiteral("MergeTree"));
            const QString sql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!sql.contains(QStringLiteral("String(255)")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("String")), qPrintable(sql));
        }
        // QuestDB
        {
            const auto pair = makeDef(DatabaseKind::QuestDb, QStringLiteral("qdb"), {},
                                      QStringLiteral("ticks"),
                                      {makeCol(QStringLiteral("ts"), QStringLiteral("TIMESTAMP(6)")),
                                       makeCol(QStringLiteral("sym"), QStringLiteral("VARCHAR(255)"))});
            const QString sql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!sql.contains(QStringLiteral("TIMESTAMP(6)")), qPrintable(sql));
            QVERIFY2(!sql.contains(QStringLiteral("VARCHAR(255)")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("VARCHAR")), qPrintable(sql));
        }
        // BigQuery
        {
            const auto pair = makeDef(DatabaseKind::BigQuery, QStringLiteral("proj"),
                                      QStringLiteral("ds"), QStringLiteral("logs"),
                                      {makeCol(QStringLiteral("ts"), QStringLiteral("TIMESTAMP(6)"))});
            const QString sql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!sql.contains(QStringLiteral("TIMESTAMP(6)")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("TIMESTAMP")), qPrintable(sql));
        }
        // Doris
        {
            const auto pair = makeDef(DatabaseKind::Doris, QStringLiteral("dw"), {},
                                      QStringLiteral("orders"),
                                      {makeCol(QStringLiteral("id"), QStringLiteral("BIGINT"), false, 1),
                                       makeCol(QStringLiteral("note"), QStringLiteral("STRING(255)"))});
            const QString sql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!sql.contains(QStringLiteral("STRING(255)")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("STRING")), qPrintable(sql));
        }
        // Databend
        {
            const auto pair = makeDef(DatabaseKind::Databend, QStringLiteral("default"), {},
                                      QStringLiteral("items"),
                                      {makeCol(QStringLiteral("note"), QStringLiteral("STRING(255)"))});
            const QString sql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!sql.contains(QStringLiteral("STRING(255)")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("STRING")), qPrintable(sql));
        }
        // DuckDB
        {
            const auto pair = makeDef(DatabaseKind::DuckDb, QStringLiteral("main"),
                                      QStringLiteral("main"), QStringLiteral("samples"),
                                      {makeCol(QStringLiteral("ts"), QStringLiteral("TIMESTAMP(6)"))});
            const QString sql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!sql.contains(QStringLiteral("TIMESTAMP(6)")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("TIMESTAMP")), qPrintable(sql));
        }
        // Hive (CREATE + ALTER ADD COLUMN)
        {
            const auto pair = makeDef(DatabaseKind::Hive, QStringLiteral("default"),
                                      QStringLiteral("default"), QStringLiteral("raw_events"),
                                      {makeCol(QStringLiteral("note"), QStringLiteral("STRING(255)"))});
            const QString createSql = tableChangeSql(pair.first, {}, pair.second).join(QLatin1Char('\n'));
            QVERIFY2(!createSql.contains(QStringLiteral("STRING(255)")), qPrintable(createSql));
            QVERIFY2(createSql.contains(QStringLiteral("STRING")), qPrintable(createSql));

            TableDefinition before = pair.second;
            before.exists = true;
            before.columns[0].originalName = QStringLiteral("note");
            TableDefinition after = before;
            TableColumn added = makeCol(QStringLiteral("extra"), QStringLiteral("STRING(128)"));
            after.columns.append(added);
            const QString alterSql = tableChangeSql(pair.first, before, after).join(QLatin1Char('\n'));
            QVERIFY2(!alterSql.contains(QStringLiteral("STRING(128)")), qPrintable(alterSql));
            QVERIFY2(alterSql.contains(QStringLiteral("STRING")), qPrintable(alterSql));
        }
    }

    void specDrivenScaleValidationInTableChangeSql() {
        auto run = [](DatabaseKind kind, const QString &type) {
            ConnectionProfile p;
            p.driver = kind;
            p.database = QStringLiteral("testdb");
            TableDefinition def;
            def.node.kind = QStringLiteral("table");
            def.node.database = p.database;
            def.node.schema = QStringLiteral("public");
            def.node.object = QStringLiteral("t1");
            def.node.name = QStringLiteral("t1");
            TableColumn col;
            col.name = QStringLiteral("c1");
            col.type = type;
            col.nullable = true;
            def.columns.append(col);
            return tableChangeSql(p, {}, def);
        };

        auto expectReject = [&](DatabaseKind kind, const QString &type) {
            bool threw = false;
            try {
                run(kind, type);
            } catch (const std::exception &) {
                threw = true;
            }
            QVERIFY2(threw, qPrintable(databaseKindName(kind) + QLatin1Char(' ') + type));
        };

        expectReject(DatabaseKind::MySQL, QStringLiteral("VARCHAR(10, 2)"));
        expectReject(DatabaseKind::PostgreSQL, QStringLiteral("BIT(8, 2)"));
        expectReject(DatabaseKind::MySQL, QStringLiteral("BIT(8, 2)"));
        expectReject(DatabaseKind::Oracle, QStringLiteral("RAW(16, 2)"));
        expectReject(DatabaseKind::PostgreSQL, QStringLiteral("TIMESTAMP(6, 2)"));

        // Precision+scale type continues to pass.
        const QStringList ok = run(DatabaseKind::PostgreSQL, QStringLiteral("DECIMAL(18, 2)"));
        QVERIFY(ok.join(QLatin1Char('\n')).contains(QStringLiteral("DECIMAL(18, 2)")));
    }
};

QTEST_MAIN(ColumnTypeSpecTest)
#include "column_type_spec_test.moc"
