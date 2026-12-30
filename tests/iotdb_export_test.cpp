// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database_sql.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/iotdb.hpp"

#include <QBuffer>
#include <QTest>
#include <stdexcept>

using namespace quesail;

namespace {

class OfflineIoTDb2012 final : public Database {
public:
    bool tree = false;
    bool rejectShowCreateDatabase = false;
    bool reorderDescribeColumns = false;
    bool includePreDeleteObjects = false;
    bool includeEmptyDevice = false;
    QStringList executed;

    QStringList tables() override { return QStringList{QStringLiteral("readings")}; }
    QString serverVersion() override { return QStringLiteral("2.0.12"); }

    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        executed << sql;
        const auto make = [](QStringList columns, QVector<QVector<QVariant>> rows) {
            QueryResult result;
            result.columns = std::move(columns);
            result.rows = std::move(rows);
            return result;
        };

        if (sql == QLatin1String("SHOW CREATE DATABASE \"lab\"")) {
            if (rejectShowCreateDatabase) {
                QueryResult err;
                err.error = QStringLiteral("700: Error occurred while parsing SQL to physical plan: mismatched input 'CREATE'");
                return err;
            }
            return make(QStringList{QStringLiteral("Database"), QStringLiteral("Create Database")},
                        {{QStringLiteral("lab"), QStringLiteral("CREATE DATABASE \"lab\"")}});
        }

        if (sql == QLatin1String("SHOW DATABASES") || sql == QLatin1String("SHOW DATABASES DETAILS")) {
            return make(QStringList{QStringLiteral("Database"), QStringLiteral("TTL")},
                        {{tree ? QStringLiteral("root.lab") : QStringLiteral("lab"), QStringLiteral("INF")}});
        }

        if (sql.startsWith(QLatin1String("SHOW DATABASES DETAILS "))) {
            return make(QStringList{QStringLiteral("Database"), QStringLiteral("TimePartitionInterval")},
                        {{QStringLiteral("root.lab"), 604800000LL}});
        }

        if (sql.startsWith(QLatin1String("SHOW TABLES DETAILS FROM"))) {
            QVector<QVector<QVariant>> rows = {
                {QStringLiteral("readings"), QStringLiteral("INF"), QStringLiteral("USING"),
                 QStringLiteral("Telemetry"), QStringLiteral("TABLE")},
                {QStringLiteral("hourly"), QStringLiteral("INF"), QStringLiteral("USING"),
                 QVariant{}, QStringLiteral("VIEW")},
            };
            if (includePreDeleteObjects) {
                rows.append({QStringLiteral("stale_tbl"), QStringLiteral("INF"), QStringLiteral("PRE_DELETE"),
                             QStringLiteral("Deleting"), QStringLiteral("TABLE")});
            }
            return make(QStringList{QStringLiteral("TableName"), QStringLiteral("TTL"), QStringLiteral("Status"),
                                    QStringLiteral("Comment"), QStringLiteral("TableType")},
                        std::move(rows));
        }

        if (sql.startsWith(QLatin1String("DESCRIBE "))) {
            if (reorderDescribeColumns) {
                return make(
                    QStringList{QStringLiteral("Status"), QStringLiteral("Comment"), QStringLiteral("Category"),
                                QStringLiteral("DataType"), QStringLiteral("ColumnName")},
                    {
                        {QStringLiteral("USING"), QVariant{}, QStringLiteral("TIME"),
                         QStringLiteral("TIMESTAMP"), QStringLiteral("time")},
                        {QStringLiteral("USING"), QVariant{}, QStringLiteral("ID"),
                         QStringLiteral("STRING"), QStringLiteral("site")},
                        {QStringLiteral("USING"), QStringLiteral("Sensor value"), QStringLiteral("MEASUREMENT"),
                         QStringLiteral("INT64"), QStringLiteral("reading")},
                        {QStringLiteral("PRE_DELETE"), QStringLiteral("Dropped col"), QStringLiteral("FIELD"),
                         QStringLiteral("INT64"), QStringLiteral("old_col")},
                    });
            }
            return make(
                QStringList{QStringLiteral("ColumnName"), QStringLiteral("DataType"), QStringLiteral("Category"),
                            QStringLiteral("Status"), QStringLiteral("Comment")},
                {
                    {QStringLiteral("time"), QStringLiteral("TIMESTAMP"), QStringLiteral("TIME"),
                     QStringLiteral("USING"), QVariant{}},
                    {QStringLiteral("site"), QStringLiteral("STRING"), QStringLiteral("TAG"),
                     QStringLiteral("USING"), QVariant{}},
                    {QStringLiteral("reading"), QStringLiteral("INT64"), QStringLiteral("FIELD"),
                     QStringLiteral("USING"), QStringLiteral("Sensor value")},
                });
        }

        if (sql.startsWith(QLatin1String("SHOW CREATE TABLE "))) {
            return make(
                QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")},
                {{QStringLiteral("readings"),
                  QStringLiteral("CREATE TABLE \"readings\" (\"time\" TIMESTAMP TIME, \"site\" STRING TAG, \"reading\" INT64 FIELD)")}});
        }

        if (sql.startsWith(QLatin1String("SHOW CREATE VIEW "))) {
            return make(
                QStringList{QStringLiteral("View"), QStringLiteral("Create View")},
                {{QStringLiteral("hourly"),
                  QStringLiteral("CREATE VIEW \"hourly\" (\"site\" STRING TAG, \"reading\" INT64 FIELD) AS root.lab.*")}});
        }

        if (sql == QLatin1String("SHOW DEVICES root.lab.**")) {
            QVector<QVector<QVariant>> rows;
            if (includeEmptyDevice)
                rows.append({QStringLiteral("root.lab.empty_dev"), QStringLiteral("false")});
            rows.append({QStringLiteral("root.lab.d1"), QStringLiteral("true")});
            return make(QStringList{QStringLiteral("Device"), QStringLiteral("IsAligned")}, std::move(rows));
        }

        if (sql == QLatin1String("SHOW DEVICES root.lab.d1")) {
            return make(QStringList{QStringLiteral("Device"), QStringLiteral("IsAligned")},
                        {{QStringLiteral("root.lab.d1"), QStringLiteral("true")}});
        }

        if (sql == QLatin1String("SHOW DEVICES root.lab.empty_dev")) {
            return make(QStringList{QStringLiteral("Device"), QStringLiteral("IsAligned")},
                        {{QStringLiteral("root.lab.empty_dev"), QStringLiteral("false")}});
        }

        if (sql == QLatin1String("SHOW TIMESERIES root.lab.empty_dev.*")) {
            return make(QStringList{QStringLiteral("Timeseries"), QStringLiteral("Alias"), QStringLiteral("Database"),
                                    QStringLiteral("DataType"), QStringLiteral("Encoding"), QStringLiteral("Compression"),
                                    QStringLiteral("Tags"), QStringLiteral("Attributes")},
                        {});
        }

        if (sql == QLatin1String("SHOW TIMESERIES root.lab.d1.*")) {
            return make(QStringList{QStringLiteral("Timeseries"), QStringLiteral("Alias"), QStringLiteral("Database"),
                                    QStringLiteral("DataType"), QStringLiteral("Encoding"), QStringLiteral("Compression"),
                                    QStringLiteral("Tags"), QStringLiteral("Attributes")},
                        {{QStringLiteral("root.lab.d1.s1"), QVariant{}, QStringLiteral("root.lab"),
                          QStringLiteral("INT64"), QStringLiteral("RLE"), QStringLiteral("LZ4"),
                          QVariant{}, QVariant{}}});
        }

        if (sql.startsWith(QLatin1String("SHOW VIEW "))) {
            return make(QStringList{QStringLiteral("Timeseries"), QStringLiteral("Database"), QStringLiteral("DataType"),
                                    QStringLiteral("Tags"), QStringLiteral("Attributes"), QStringLiteral("ViewType"),
                                    QStringLiteral("Source")},
                        {{QStringLiteral("root.lab.v1"), QStringLiteral("root.lab"), QStringLiteral("DOUBLE"),
                          QVariant{}, QVariant{}, QStringLiteral("VIEW"), QStringLiteral("root.lab.d1.s1")}});
        }

        if (sql.startsWith(QLatin1String("SELECT "))) {
            if (tree) {
                return make(QStringList{QStringLiteral("Time"), QStringLiteral("root.lab.d1.s1")},
                            {
                                {1700000000000LL, QVariant{}},
                                {1700000001000LL, 42LL},
                            });
            }
            return make(QStringList{QStringLiteral("time"), QStringLiteral("site"), QStringLiteral("reading")},
                        {
                            {1700000000000LL, QStringLiteral("north"), QVariant{}},
                            {1700000001000LL, QStringLiteral("south"), 99LL},
                        });
        }

        throw std::runtime_error("Unexpected offline IoTDB 2.0.12 SQL: " + sql.toStdString());
    }
};

} // namespace

class IoTDbExportTest final : public QObject {
    Q_OBJECT

private slots:
    void tableModelWholeDatabaseExportEmitsUseAndFallsBackOnShowCreateDatabase() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::IoTDb;
        profile.iotdbTable = true;
        profile.database = QStringLiteral("lab");

        OfflineIoTDb2012 db;
        db.rejectShowCreateDatabase = true;
        db.reorderDescribeColumns = true;
        db.includePreDeleteObjects = true;

        CatalogNode scope;
        scope.kind = QStringLiteral("database");
        scope.database = QStringLiteral("lab");
        scope.name = scope.object = QStringLiteral("lab");

        const auto cancel = cancellation();
        QByteArray outBytes;
        QBuffer buffer(&outBytes);
        QVERIFY(buffer.open(QIODevice::WriteOnly));

        writeIoTDbSql(db, profile, scope, buffer, {cancel, {}}, true);
        const QString sql = QString::fromUtf8(outBytes);

        // Fallback CREATE DATABASE + explicit USE for replayable table-model SQL.
        const int createDbPos = sql.indexOf(QStringLiteral("CREATE DATABASE \"lab\";"));
        const int usePos = sql.indexOf(QStringLiteral("USE \"lab\";"));
        const int createTablePos = sql.indexOf(QStringLiteral("CREATE TABLE \"readings\""));
        QVERIFY2(createDbPos >= 0, qPrintable(sql));
        QVERIFY2(usePos > createDbPos, qPrintable(sql));
        QVERIFY2(createTablePos > usePos, qPrintable(sql));

        // PRE_DELETE table and column must be excluded; reordered DESCRIBE columns parsed by name.
        QVERIFY2(!sql.contains(QStringLiteral("stale_tbl")), qPrintable(sql));
        QVERIFY2(!sql.contains(QStringLiteral("old_col")), qPrintable(sql));

        // All-NULL-FIELD row with TAG emits valid INSERT, alongside normal row and view DDL.
        QVERIFY2(sql.contains(QStringLiteral("INSERT INTO \"lab\".\"readings\" (\"time\", \"site\") VALUES (1700000000000, 'north');")),
                 qPrintable(sql));
        QVERIFY2(sql.contains(QStringLiteral("INSERT INTO \"lab\".\"readings\" (\"time\", \"site\", \"reading\") VALUES (1700000001000, 'south', 99);")),
                 qPrintable(sql));
        QVERIFY2(sql.contains(QStringLiteral("CREATE VIEW \"hourly\"")), qPrintable(sql));

        // Verify catalog filtering skips PRE_DELETE tables and normalizes ID/MEASUREMENT categories.
        CatalogNode tablesNode;
        tablesNode.kind = QStringLiteral("tables");
        tablesNode.database = QStringLiteral("lab");
        const auto listed = loadIoTDbCatalog(db, profile, tablesNode, cancel);
        QVERIFY2(listed.error.isEmpty(), qPrintable(listed.error));
        QCOMPARE(int(listed.nodes.size()), 1);
        QCOMPARE(listed.nodes.at(0).object, QStringLiteral("readings"));

        const auto schema = readIoTDbTable(db, profile, listed.nodes.at(0), cancel, false);
        QCOMPARE(int(schema.columns.size()), 3);
        QCOMPARE(schema.columns.at(1).name, QStringLiteral("site"));
        QCOMPARE(schema.columns.at(1).attributes, QStringLiteral("TAG"));
        QCOMPARE(schema.columns.at(1).primaryKey, 2);
        QCOMPARE(schema.columns.at(2).name, QStringLiteral("reading"));
        QCOMPARE(schema.columns.at(2).attributes, QStringLiteral("FIELD"));
    }

    void treeModelWholeDatabaseExportSkipsEmptyDevicesAndAllNullFieldRows() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::IoTDb;
        profile.iotdbTable = false;
        profile.database = QStringLiteral("root.lab");

        OfflineIoTDb2012 db;
        db.tree = true;
        db.includeEmptyDevice = true;

        CatalogNode scope;
        scope.kind = QStringLiteral("database");
        scope.database = QStringLiteral("root.lab");
        scope.name = scope.object = QStringLiteral("root.lab");

        const auto cancel = cancellation();
        QByteArray outBytes;
        QBuffer buffer(&outBytes);
        QVERIFY(buffer.open(QIODevice::WriteOnly));

        writeIoTDbSql(db, profile, scope, buffer, {cancel, {}}, true);
        const QString sql = QString::fromUtf8(outBytes);

        QVERIFY2(sql.contains(QStringLiteral("CREATE DATABASE root.lab WITH TIME_PARTITION_INTERVAL=604800000;")),
                 qPrintable(sql));
        QVERIFY2(sql.contains(QStringLiteral("CREATE ALIGNED TIMESERIES root.lab.d1 (s1 WITH DATATYPE=INT64 ENCODING=RLE COMPRESSOR=LZ4);")),
                 qPrintable(sql));
        // All-NULL-FIELD row skipped cleanly; valid row exported.
        QVERIFY2(!sql.contains(QStringLiteral("1700000000000")), qPrintable(sql));
        QVERIFY2(sql.contains(QStringLiteral("INSERT INTO root.lab.d1 (time, `s1`) ALIGNED VALUES (1700000001000, 42);")),
                 qPrintable(sql));
        QVERIFY2(sql.contains(QStringLiteral("CREATE VIEW root.lab.v1 AS root.lab.d1.s1;")),
                 qPrintable(sql));

        // Direct UI read on an empty device still rejects with the expected error.
        CatalogNode emptyDev;
        emptyDev.kind = QStringLiteral("iotdbDevice");
        emptyDev.database = QStringLiteral("root.lab");
        emptyDev.name = emptyDev.object = QStringLiteral("root.lab.empty_dev");
        QVERIFY_EXCEPTION_THROWN(readIoTDbTable(db, profile, emptyDev, cancel, false), std::runtime_error);
    }

    void configurableDumpFilterPreservesIoTDbTableAndTreeStatements() {
        DumpContentOptions full;
        full.includeStructure = true;
        full.includeData = true;
        full.includeViews = true;
        full.cycleFreeOrder = true;

        DumpContentOptions schemaOnly = full;
        schemaOnly.includeData = false;

        // Table Model
        const QByteArray tableSql =
            "-- Quesail IoTDB table model\n"
            "CREATE DATABASE \"lab\";\n"
            "USE \"lab\";\n"
            "CREATE TABLE \"readings\" (\"time\" TIMESTAMP TIME, \"site\" STRING TAG, \"reading\" INT64 FIELD);\n"
            "CREATE VIEW \"hourly\" (\"site\" STRING TAG, \"reading\" INT64 FIELD) AS root.lab.*;\n"
            "INSERT INTO \"lab\".\"readings\" (\"time\", \"site\", \"reading\") VALUES (1700000001000, 'south', 99);\n";
        const auto tableBuckets = filterAndOrderDumpSql(tableSql, sql::Dialect::IoTDbTable, full, {}, {}, {});
        QVERIFY(tableBuckets.sections.value(DumpStatementBucket::Other).contains("CREATE DATABASE \"lab\""));
        QVERIFY(tableBuckets.sections.value(DumpStatementBucket::Other).contains("USE \"lab\""));
        QVERIFY(tableBuckets.sections.value(DumpStatementBucket::Tables).contains("CREATE TABLE \"readings\""));
        QVERIFY(tableBuckets.sections.value(DumpStatementBucket::Views).contains("CREATE VIEW \"hourly\""));
        QVERIFY(tableBuckets.sections.value(DumpStatementBucket::Data).contains("INSERT INTO \"lab\".\"readings\""));

        const QString tableCombined = QString::fromUtf8(tableBuckets.combinedSql(true));
        QVERIFY(tableCombined.indexOf(QStringLiteral("USE \"lab\"")) <
                tableCombined.indexOf(QStringLiteral("CREATE TABLE \"readings\"")));
        QVERIFY(tableCombined.indexOf(QStringLiteral("CREATE TABLE \"readings\"")) <
                tableCombined.indexOf(QStringLiteral("INSERT INTO \"lab\".\"readings\"")));

        const QByteArray tableSchemaOnly =
            filterAndOrderDumpSql(tableSql, sql::Dialect::IoTDbTable, schemaOnly, {}, {}, {}).combinedSql(true);
        QVERIFY(tableSchemaOnly.contains("CREATE TABLE \"readings\""));
        QVERIFY(!tableSchemaOnly.contains("INSERT INTO"));

        // Tree Model
        const QByteArray treeSql =
            "-- Quesail IoTDB tree model\n"
            "CREATE DATABASE root.lab;\n"
            "CREATE ALIGNED TIMESERIES root.lab.d1 (s1 WITH DATATYPE=INT64 ENCODING=RLE COMPRESSOR=LZ4);\n"
            "CREATE TIMESERIES root.lab.d2.s1 WITH DATATYPE=DOUBLE ENCODING=GORILLA COMPRESSOR=SNAPPY;\n"
            "CREATE VIEW root.lab.v1 AS root.lab.d1.s1;\n"
            "INSERT INTO root.lab.d1 (time, `s1`) ALIGNED VALUES (1700000001000, 42);\n";
        const auto treeBuckets = filterAndOrderDumpSql(treeSql, sql::Dialect::IoTDbTree, full, {}, {}, {});
        QVERIFY(treeBuckets.sections.value(DumpStatementBucket::Other).contains("CREATE DATABASE root.lab"));
        QVERIFY(treeBuckets.sections.value(DumpStatementBucket::Tables).contains("CREATE ALIGNED TIMESERIES root.lab.d1"));
        QVERIFY(treeBuckets.sections.value(DumpStatementBucket::Tables).contains("CREATE TIMESERIES root.lab.d2.s1"));
        QVERIFY(treeBuckets.sections.value(DumpStatementBucket::Views).contains("CREATE VIEW root.lab.v1"));
        QVERIFY(treeBuckets.sections.value(DumpStatementBucket::Data).contains("INSERT INTO root.lab.d1"));

        const QByteArray treeSchemaOnly =
            filterAndOrderDumpSql(treeSql, sql::Dialect::IoTDbTree, schemaOnly, {}, {}, {}).combinedSql(true);
        QVERIFY(treeSchemaOnly.contains("CREATE ALIGNED TIMESERIES root.lab.d1"));
        QVERIFY(treeSchemaOnly.contains("CREATE TIMESERIES root.lab.d2.s1"));
        QVERIFY(!treeSchemaOnly.contains("INSERT INTO"));
    }
};

QTEST_MAIN(IoTDbExportTest)
#include "iotdb_export_test.moc"
