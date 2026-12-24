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
            QCOMPARE(normalizeColumnTypeDimensions(k, QStringLiteral("BLOB(64) SUB_TYPE TEXT")),
                     QStringLiteral("BLOB SUB_TYPE TEXT"));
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
};

QTEST_MAIN(ColumnTypeSpecTest)
#include "column_type_spec_test.moc"
