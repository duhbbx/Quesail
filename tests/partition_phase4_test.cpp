// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/data_generation.hpp"
#include "quesail/database_dictionary.hpp"
#include "quesail/er_model.hpp"
#include "quesail/migration_partition.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/table_partition_ddl.hpp"
#include "dictionary_document.hpp"

#include <QtTest>

using namespace quesail;

namespace {

TableDefinition makeRangeTable(const QString& name,
                               const QStringList& pkCols,
                               DatabaseKind driver,
                               bool withMaxValue = false) {
    TableDefinition tbl;
    tbl.node.kind = QStringLiteral("table");
    tbl.node.object = tbl.node.name = name;
    tbl.node.schema = isMySqlFamily(driver) ? QString() : QStringLiteral("public");
    tbl.node.database = isMySqlFamily(driver) ? QStringLiteral("app") : QString();

    TableColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = QStringLiteral("bigint");
    idCol.nullable = false;
    idCol.primaryKey = pkCols.indexOf(QStringLiteral("id")) + 1;
    tbl.columns.append(idCol);

    TableColumn yrCol;
    yrCol.name = QStringLiteral("yr");
    yrCol.type = QStringLiteral("int");
    yrCol.nullable = false;
    yrCol.primaryKey = pkCols.indexOf(QStringLiteral("yr")) + 1;
    tbl.columns.append(yrCol);

    tbl.partitionSpec.enabled = true;
    tbl.partitionSpec.strategy = PartitionStrategy::Range;
    tbl.partitionSpec.keyColumns = QStringList{QStringLiteral("yr")};

    TablePartitionItem p1;
    p1.name = QStringLiteral("p2024");
    p1.boundKind = isMySqlFamily(driver) ? PartitionBoundKind::LessThan : PartitionBoundKind::RangeFromTo;
    p1.lowerBound = isMySqlFamily(driver) ? QString() : QStringLiteral("2024");
    p1.upperBound = QStringLiteral("2025");
    p1.ordinalPosition = 1;
    tbl.partitionSpec.partitions.append(p1);

    TablePartitionItem p2;
    p2.name = QStringLiteral("p2025");
    p2.boundKind = isMySqlFamily(driver) ? PartitionBoundKind::LessThan : PartitionBoundKind::RangeFromTo;
    p2.lowerBound = isMySqlFamily(driver) ? QString() : QStringLiteral("2025");
    p2.upperBound = QStringLiteral("2026");
    p2.ordinalPosition = 2;
    tbl.partitionSpec.partitions.append(p2);

    if (withMaxValue) {
        TablePartitionItem pmax;
        pmax.name = QStringLiteral("pmax");
        pmax.boundKind = PartitionBoundKind::Default;
        pmax.upperBound = QStringLiteral("MAXVALUE");
        pmax.ordinalPosition = 3;
        tbl.partitionSpec.partitions.append(pmax);
    }
    return tbl;
}

} // namespace

class PartitionPhase4Test : public QObject {
    Q_OBJECT

private slots:
    void parsePartitionDdlVariants() {
        const QString mysqlDdl = QStringLiteral(
            "CREATE TABLE `orders` (`id` bigint NOT NULL, `yr` int NOT NULL, PRIMARY KEY (`id`,`yr`)) ENGINE=InnoDB\n"
            "/*!50100 PARTITION BY RANGE (`yr`)\n"
            "(PARTITION p2024 VALUES LESS THAN (2025) ENGINE = InnoDB,\n"
            " PARTITION p2025 VALUES LESS THAN (2026) ENGINE = InnoDB,\n"
            " PARTITION pmax VALUES LESS THAN (MAXVALUE) ENGINE = InnoDB) */");
        const PartitionSpecIR mysqlIr = parsePartitionDdlToIr(mysqlDdl, DatabaseKind::MySQL);
        QVERIFY(mysqlIr.parsed);
        QCOMPARE(mysqlIr.spec.strategy, PartitionStrategy::Range);
        QCOMPARE(mysqlIr.spec.keyColumns, QStringList{QStringLiteral("yr")});
        QCOMPARE(int(mysqlIr.spec.partitions.size()), 3);
        QCOMPARE(mysqlIr.spec.partitions.at(0).boundKind, PartitionBoundKind::LessThan);
        QCOMPARE(mysqlIr.spec.partitions.at(2).boundKind, PartitionBoundKind::Default);

        const QString pgDdl = QStringLiteral(
            "CREATE TABLE public.logs (id bigint, region text) PARTITION BY LIST (region)");
        const PartitionSpecIR pgIr = parsePartitionDdlToIr(pgDdl, DatabaseKind::PostgreSQL);
        QVERIFY(pgIr.parsed);
        QCOMPARE(pgIr.spec.strategy, PartitionStrategy::List);
        QCOMPARE(pgIr.spec.keyColumns, QStringList{QStringLiteral("region")});

        const QString oraDdl = QStringLiteral(
            "CREATE TABLE SALES (id NUMBER, dt DATE) "
            "PARTITION BY RANGE (dt) INTERVAL (NUMTOYMINTERVAL(1,'MONTH')) "
            "(PARTITION p0 VALUES LESS THAN (DATE '2025-01-01'))");
        const PartitionSpecIR oraIr = parsePartitionDdlToIr(oraDdl, DatabaseKind::Oracle);
        QVERIFY(oraIr.parsed);
        QCOMPARE(oraIr.spec.strategy, PartitionStrategy::Range);
        QCOMPARE(oraIr.spec.intervalExpression, QStringLiteral("NUMTOYMINTERVAL(1,'MONTH')"));
        QCOMPARE(int(oraIr.spec.partitions.size()), 1);
    }

    void evaluatePartitionMigrationPoliciesAndConversions() {
        const TableDefinition mysqlTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id"), QStringLiteral("yr")}, DatabaseKind::MySQL, true);
        const PartitionSpecIR ir = parseTablePartitionToIr(mysqlTbl, DatabaseKind::MySQL);
        QVERIFY(ir.parsed);

        // Same engine: Equivalent / AutoSuccess
        const auto same = evaluatePartitionMigration(
            ir, DatabaseKind::MySQL, DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("orders"),
            mysqlTbl.columns, PartitionMigrationPolicy::PreserveEquivalent);
        QCOMPARE(same.disposition, ConversionDisposition::Equivalent);
        QCOMPARE(same.conversionStatus, DdlConversionStatus::AutoSuccess);
        QVERIFY(same.createTablePartitionClause.contains(QStringLiteral("PARTITION BY RANGE")));

        // MySQL RANGE -> PostgreSQL: converts to FROM..TO + postTableSqls
        const auto toPg = evaluatePartitionMigration(
            ir, DatabaseKind::MySQL, DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("orders"),
            mysqlTbl.columns, PartitionMigrationPolicy::PreserveEquivalent);
        QVERIFY(!toPg.downgradedToPlainTable);
        QVERIFY(toPg.createTablePartitionClause.contains(QStringLiteral("PARTITION BY RANGE")));
        QCOMPARE(int(toPg.postTableSqls.size()), 3);
        QVERIFY(toPg.postTableSqls.at(0).contains(QStringLiteral("FOR VALUES FROM (MINVALUE) TO (2025)")));
        QVERIFY(toPg.postTableSqls.at(1).contains(QStringLiteral("FOR VALUES FROM (2025) TO (2026)")));
        QVERIFY(toPg.postTableSqls.at(2).contains(QStringLiteral("DEFAULT")));

        // MySQL KEY -> PostgreSQL HASH: Compatible / Warning
        PartitionSpecIR keyIr;
        keyIr.parsed = true;
        keyIr.sourceKind = DatabaseKind::MySQL;
        keyIr.spec.enabled = true;
        keyIr.spec.strategy = PartitionStrategy::Key;
        keyIr.spec.keyColumns = QStringList{QStringLiteral("id")};
        keyIr.spec.hashPartitionCount = 4;
        const auto keyToPg = evaluatePartitionMigration(
            keyIr, DatabaseKind::MySQL, DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("orders"),
            mysqlTbl.columns, PartitionMigrationPolicy::PreserveEquivalent);
        QCOMPARE(keyToPg.targetSpec.strategy, PartitionStrategy::Hash);
        QCOMPARE(keyToPg.conversionStatus, DdlConversionStatus::Warning);
        QCOMPARE(int(keyToPg.postTableSqls.size()), 4);

        // MySQL -> SQLite: auto-downgrades to plain table
        const auto toSqlite = evaluatePartitionMigration(
            ir, DatabaseKind::MySQL, DatabaseKind::SQLite, QStringLiteral("main"), QStringLiteral("orders"),
            mysqlTbl.columns, PartitionMigrationPolicy::PreserveEquivalent);
        QVERIFY(toSqlite.downgradedToPlainTable);
        QCOMPARE(toSqlite.disposition, ConversionDisposition::Degradable);
        QCOMPARE(toSqlite.conversionStatus, DdlConversionStatus::Warning);

        // Explicit policies
        const auto downgraded = evaluatePartitionMigration(
            ir, DatabaseKind::MySQL, DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("orders"),
            mysqlTbl.columns, PartitionMigrationPolicy::DowngradeToPlainTable);
        QVERIFY(downgraded.downgradedToPlainTable);

        const auto manual = evaluatePartitionMigration(
            ir, DatabaseKind::MySQL, DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("orders"),
            mysqlTbl.columns, PartitionMigrationPolicy::ManualReview);
        QCOMPARE(manual.conversionStatus, DdlConversionStatus::ManualRequired);

        // PK missing partition key detection & alignment suggestion
        const TableDefinition missingPkTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id")}, DatabaseKind::MySQL);
        const auto pkAligned = evaluatePartitionMigration(
            ir, DatabaseKind::MySQL, DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("orders"),
            missingPkTbl.columns, PartitionMigrationPolicy::PreserveEquivalent);
        QCOMPARE(pkAligned.missingPrimaryKeyColumns, QStringList{QStringLiteral("yr")});
        QCOMPARE(pkAligned.alignedPrimaryKeyColumns, (QStringList{QStringLiteral("id"), QStringLiteral("yr")}));
    }

    void readSplitsAndSplitTableDdl() {
        const TableDefinition mysqlTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id"), QStringLiteral("yr")}, DatabaseKind::MySQL);
        const auto mysqlSplits = planPartitionedReadSplits(
            DatabaseKind::MySQL, QStringLiteral("`app`.`orders`"), QStringLiteral("`id`, `yr`"),
            mysqlTbl.partitionSpec);
        QCOMPARE(int(mysqlSplits.size()), 2);
        QVERIFY(mysqlSplits.at(0).selectSql.contains(QStringLiteral("PARTITION (`p2024`)")));

        const TableDefinition pgTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id"), QStringLiteral("yr")}, DatabaseKind::PostgreSQL);
        const auto pgSplits = planPartitionedReadSplits(
            DatabaseKind::PostgreSQL, QStringLiteral("\"public\".\"orders\""), QStringLiteral("*"),
            pgTbl.partitionSpec);
        QCOMPARE(int(pgSplits.size()), 2);
        QVERIFY(pgSplits.at(0).selectSql.contains(QStringLiteral("\"public\".\"p2024\"")));

        ConnectionProfile pgProfile;
        pgProfile.driver = DatabaseKind::PostgreSQL;
        const TableSplitDdl pgSplitDdl = buildSplitTableDdl(pgProfile, pgTbl);
        QVERIFY(pgSplitDdl.baseTableSql.contains(QStringLiteral("PARTITION BY RANGE")));
        QCOMPARE(int(pgSplitDdl.postTableSqls.size()), 2);
    }

    void schemaComparePartitionDiffAndSync() {
        er::Project srcProj;
        srcProj.driver = DatabaseKind::MySQL;
        srcProj.database = QStringLiteral("src_db");
        TableDefinition srcTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id"), QStringLiteral("yr")}, DatabaseKind::MySQL, true);
        srcProj.add(srcTbl, true);

        er::Project dstProj;
        dstProj.driver = DatabaseKind::MySQL;
        dstProj.database = QStringLiteral("dst_db");
        TableDefinition dstTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id"), QStringLiteral("yr")}, DatabaseKind::MySQL, false);
        dstTbl.partitionSpec.partitions[1].upperBound = QStringLiteral("2027");
        dstProj.add(dstTbl, true);

        SchemaCompareOptions optsOn;
        optsOn.comparePartitions = true;
        const auto diffOn = compareSchemaProjects(srcProj, dstProj, optsOn);
        QCOMPARE(diffOn.modifiedCount, 1);
        QVERIFY(!diffOn.diffs.at(0).properties.isEmpty());

        SchemaCompareOptions optsOff;
        optsOff.comparePartitions = false;
        const auto diffOff = compareSchemaProjects(srcProj, dstProj, optsOff);
        QCOMPARE(diffOff.identicalCount, 1);

        ConnectionProfile mysqlTarget;
        mysqlTarget.driver = DatabaseKind::MySQL;
        mysqlTarget.database = QStringLiteral("dst_db");
        const QStringList syncSql = generateSchemaSyncSql(mysqlTarget, diffOn, QStringList{QStringLiteral("orders")});
        const QString joined = syncSql.join(QLatin1Char('\n'));
        QVERIFY(joined.contains(QStringLiteral("ADD PARTITION"), Qt::CaseInsensitive) ||
                joined.contains(QStringLiteral("DROP PARTITION"), Qt::CaseInsensitive));

        // PG new partitioned table emits CREATE TABLE ... PARTITION OF in sync SQL
        er::Project pgSrc;
        pgSrc.driver = DatabaseKind::PostgreSQL;
        pgSrc.schema = QStringLiteral("public");
        pgSrc.add(makeRangeTable(QStringLiteral("events"), QStringList{QStringLiteral("id"), QStringLiteral("yr")},
                                 DatabaseKind::PostgreSQL), true);
        er::Project pgDst;
        pgDst.driver = DatabaseKind::PostgreSQL;
        pgDst.schema = QStringLiteral("public");
        const auto pgDiff = compareSchemaProjects(pgSrc, pgDst, optsOn);
        ConnectionProfile pgTarget;
        pgTarget.driver = DatabaseKind::PostgreSQL;
        const QStringList pgSync = generateSchemaSyncSql(pgTarget, pgDiff, QStringList{QStringLiteral("events")});
        QVERIFY(pgSync.join(QLatin1Char('\n')).contains(QStringLiteral("PARTITION OF")));
    }

    void secondaryIntegrationsErDictionaryAndGenerator() {
        const TableDefinition rangeTbl = makeRangeTable(
            QStringLiteral("orders"), QStringList{QStringLiteral("id"), QStringLiteral("yr")}, DatabaseKind::MySQL);
        const QString badge = er::formatErPartitionBadge(rangeTbl.partitionSpec);
        QVERIFY(badge.contains(QStringLiteral("yr")));
        QVERIFY(badge.contains(QStringLiteral("2")));

        // Data dictionary HTML includes partition section
        DatabaseDictionary dict;
        dict.scope = QStringLiteral("app");
        DatabaseDictionaryTable dt;
        dt.name = QStringLiteral("orders");
        dt.columns = rangeTbl.columns;
        dt.partitionSpec = rangeTbl.partitionSpec;
        dict.tables.append(dt);
        ui::DictionaryLayout layout;
        layout.details = true;
        const QString html = ui::dictionaryHtml(dict, layout, ui::DictionaryPreviewSection::Full, cancellation());
        QVERIFY(html.contains(QStringLiteral("分区定义")));
        QVERIFY(html.contains(QStringLiteral("p2024")));
        QVERIFY(html.contains(QStringLiteral("p2025")));

        // Data generator clamps RANGE integer partition key to [2025, 2025]
        const QJsonObject rangeRules = suggestedGenerationRules(rangeTbl, DatabaseKind::MySQL);
        const QJsonObject yrRule = rangeRules.value(QStringLiteral("yr")).toObject();
        QCOMPARE(yrRule.value(QStringLiteral("kind")).toString(), QStringLiteral("number"));
        QCOMPARE(yrRule.value(QStringLiteral("value")).toString(), QStringLiteral("2025..2025"));

        // Data generator constrains LIST partition key to defined values
        TableDefinition listTbl = rangeTbl;
        listTbl.columns[1].name = QStringLiteral("region");
        listTbl.columns[1].type = QStringLiteral("varchar(16)");
        listTbl.partitionSpec.strategy = PartitionStrategy::ListColumns;
        listTbl.partitionSpec.keyColumns = QStringList{QStringLiteral("region")};
        listTbl.partitionSpec.partitions.clear();
        TablePartitionItem lp;
        lp.name = QStringLiteral("p_cn");
        lp.boundKind = PartitionBoundKind::ListValues;
        lp.listValues = QStringLiteral("'CN','SG'");
        listTbl.partitionSpec.partitions.append(lp);
        const QJsonObject listRules = suggestedGenerationRules(listTbl, DatabaseKind::MySQL);
        const QJsonObject regionRule = listRules.value(QStringLiteral("region")).toObject();
        QCOMPARE(regionRule.value(QStringLiteral("kind")).toString(), QStringLiteral("choice"));
        QVERIFY(regionRule.value(QStringLiteral("value")).toString().contains(QStringLiteral("CN@")));
        QVERIFY(regionRule.value(QStringLiteral("value")).toString().contains(QStringLiteral("SG@")));

        // Data generator constrains DATE RANGE partition key
        TableDefinition dateTbl = rangeTbl;
        dateTbl.columns[1].name = QStringLiteral("dt");
        dateTbl.columns[1].type = QStringLiteral("date");
        dateTbl.partitionSpec.keyColumns = QStringList{QStringLiteral("dt")};
        dateTbl.partitionSpec.partitions[0].lowerBound = QStringLiteral("'2025-01-01'");
        dateTbl.partitionSpec.partitions[0].upperBound = QStringLiteral("'2025-02-01'");
        dateTbl.partitionSpec.partitions[1].lowerBound = QStringLiteral("'2025-02-01'");
        dateTbl.partitionSpec.partitions[1].upperBound = QStringLiteral("'2025-03-01'");
        const QJsonObject dateRules = suggestedGenerationRules(dateTbl, DatabaseKind::PostgreSQL);
        const QJsonObject dtRule = dateRules.value(QStringLiteral("dt")).toObject();
        QCOMPARE(dtRule.value(QStringLiteral("kind")).toString(), QStringLiteral("temporal"));
        QCOMPARE(dtRule.value(QStringLiteral("value")).toString(), QStringLiteral("2025-01-01..2025-02-28"));
    }
};

QTEST_MAIN(PartitionPhase4Test)
#include "partition_phase4_test.moc"
