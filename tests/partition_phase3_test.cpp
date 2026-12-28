// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dump_config.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/mysql_fast_dump.hpp"
#include "quesail/sql_file_task.hpp"
#include "database_clone_internal.hpp"
#include "dump_partition_helpers.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

class PartitionPhase3Test : public QObject {
    Q_OBJECT

private slots:
    void dumpConfigIncludePartitionsRoundTrip() {
        DumpConfig cfg;
        QVERIFY(cfg.content.includePartitions);
        cfg.content.includePartitions = false;
        const QJsonObject json = dumpConfigToJson(cfg);
        const DumpConfig loaded = dumpConfigFromJson(json);
        QVERIFY(!loaded.content.includePartitions);

        // Legacy JSON without includePartitions defaults to true.
        QJsonObject legacy = json;
        QJsonObject content = legacy.value(QStringLiteral("content")).toObject();
        content.remove(QStringLiteral("includePartitions"));
        legacy.insert(QStringLiteral("content"), content);
        QVERIFY(dumpConfigFromJson(legacy).content.includePartitions);
    }

    void dumpSqlServerPartitionObjectsInPreTables() {
        const QByteArray rawSql =
            "CREATE TABLE [dbo].[Orders] ([id] INT NOT NULL, [created_at] DATETIME2 NOT NULL) ON [ps_orders]([created_at]);\n"
            "CREATE PARTITION SCHEME [ps_orders] AS PARTITION [pf_orders] TO ([PRIMARY], [FG_2025]);\n"
            "CREATE PARTITION FUNCTION [pf_orders](DATETIME2) AS RANGE RIGHT FOR VALUES (N'2025-01-01');\n"
            "INSERT INTO [dbo].[Orders] ([id], [created_at]) VALUES (1, N'2025-06-01');\n";

        DumpContentOptions opts;
        opts.omitSchemaQualifier = false;
        const auto buckets = filterAndOrderDumpSql(rawSql, sql::Dialect::SQLServer, opts);
        QVERIFY(!buckets.sections.value(DumpStatementBucket::PreTables).isEmpty());
        QVERIFY(buckets.sections.value(DumpStatementBucket::Routines).isEmpty());

        const QByteArray cycleFree = buckets.combinedSql(true);
        const int pfPos = cycleFree.indexOf("CREATE PARTITION FUNCTION");
        const int psPos = cycleFree.indexOf("CREATE PARTITION SCHEME");
        const int tblPos = cycleFree.indexOf("CREATE TABLE");
        QVERIFY(pfPos >= 0 && psPos >= 0 && tblPos >= 0);
        QVERIFY(pfPos < tblPos);
        QVERIFY(psPos < tblPos);

        const QByteArray nonCycle = buckets.combinedSql(false);
        QVERIFY(nonCycle.indexOf("CREATE PARTITION FUNCTION") < nonCycle.indexOf("CREATE TABLE"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString err;
        const QStringList written = writeSplitObjectDirectory(
            dir.filePath(QStringLiteral("split_out")), buckets, opts, false, 0, true, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        bool foundPreTablesFile = false;
        for (const QString& f : written) {
            if (f.endsWith(QStringLiteral("00b_partition_objects.sql")))
                foundPreTablesFile = true;
        }
        QVERIFY(foundPreTablesFile);
    }

    void dumpPostgresPartitionOrderingAndFiltering() {
        const QByteArray rawSql =
            "INSERT INTO public.orders_2025_q1 (id, created_at) VALUES (1, '2025-02-01');\n"
            "CREATE TABLE public.orders_2025_q1 PARTITION OF public.orders_2025 FOR VALUES FROM ('2025-01-01') TO ('2025-04-01');\n"
            "ALTER TABLE public.orders ATTACH PARTITION public.orders_archive FOR VALUES FROM ('2020-01-01') TO ('2021-01-01');\n"
            "CREATE TABLE public.orders_2025 PARTITION OF public.orders FOR VALUES FROM ('2025-01-01') TO ('2026-01-01') PARTITION BY RANGE (created_at);\n"
            "CREATE TABLE public.orders (id int NOT NULL, created_at date NOT NULL) PARTITION BY RANGE (created_at);\n"
            "CREATE TABLE public.audit_log (id int NOT NULL);\n";

        DumpContentOptions opts;
        opts.omitSchemaQualifier = false;
        const auto kept = filterAndOrderDumpSql(
            rawSql, sql::Dialect::PostgreSQL, opts, {}, QStringList{QStringLiteral("orders")});
        const QByteArray sqlOut = kept.combinedSql(true);
        const int rootPos = sqlOut.indexOf("CREATE TABLE public.orders (");
        const int childPos = sqlOut.indexOf("CREATE TABLE public.orders_2025 PARTITION OF");
        const int grandPos = sqlOut.indexOf("CREATE TABLE public.orders_2025_q1 PARTITION OF");
        const int attachPos = sqlOut.indexOf("ATTACH PARTITION public.orders_archive");
        const int insertPos = sqlOut.indexOf("INSERT INTO public.orders_2025_q1");
        QVERIFY(rootPos >= 0 && childPos >= 0 && grandPos >= 0 && attachPos >= 0 && insertPos >= 0);
        QVERIFY(rootPos < childPos);
        QVERIFY(childPos < grandPos);
        QVERIFY(grandPos < attachPos);
        QVERIFY(attachPos < insertPos);
        QVERIFY(!sqlOut.contains("audit_log"));

        const auto excluded = filterAndOrderDumpSql(
            rawSql, sql::Dialect::PostgreSQL, opts, QStringList{QStringLiteral("orders")});
        const QByteArray exclOut = excluded.combinedSql(true);
        QVERIFY(!exclOut.contains("orders_2025"));
        QVERIFY(!exclOut.contains("orders_2025_q1"));
        QVERIFY(exclOut.contains("audit_log"));
    }

    void dumpOmitQualifierAndStripPartitions() {
        const QByteArray pgSql =
            "CREATE TABLE app.orders (id int, dt date) PARTITION BY RANGE (dt);\n"
            "CREATE TABLE app.orders_2025 PARTITION OF app.orders FOR VALUES FROM ('2025-01-01') TO ('2026-01-01');\n"
            "ALTER TABLE app.orders ATTACH PARTITION app.orders_2024 FOR VALUES FROM ('2024-01-01') TO ('2025-01-01');\n";

        DumpContentOptions omitOpts;
        omitOpts.omitSchemaQualifier = true;
        const QByteArray rewritten = filterAndOrderDumpSql(
            pgSql, sql::Dialect::PostgreSQL, omitOpts, {}, {}, QStringLiteral("app")).combinedSql(true);
        QVERIFY(!rewritten.contains("app.orders"));
        QVERIFY(rewritten.contains("PARTITION OF orders"));
        QVERIFY(rewritten.contains("ATTACH PARTITION orders_2024"));

        DumpContentOptions stripOpts;
        stripOpts.omitSchemaQualifier = false;
        stripOpts.includePartitions = false;
        const QByteArray stripped = filterAndOrderDumpSql(
            pgSql, sql::Dialect::PostgreSQL, stripOpts).combinedSql(true);
        QVERIFY(!stripped.contains("PARTITION BY"));
        QVERIFY(!stripped.contains("PARTITION OF"));
        QVERIFY(!stripped.contains("ATTACH PARTITION"));
        QVERIFY(stripped.contains("CREATE TABLE app.orders (id int, dt date)"));
    }

    void mysqlStripPartitionClause() {
        const QByteArray ddl =
            "CREATE TABLE `events` (`id` int NOT NULL, `yr` int NOT NULL) ENGINE=InnoDB\n"
            "/*!50100 PARTITION BY RANGE (`yr`)\n"
            "(PARTITION p2024 VALUES LESS THAN (2025) ENGINE = InnoDB,\n"
            " PARTITION p2025 VALUES LESS THAN (2026) ENGINE = InnoDB) */;";
        const QByteArray stripped = stripMysqlCreateTablePartitionClause(ddl);
        QVERIFY(!stripped.contains("PARTITION BY"));
        QVERIFY(stripped.contains("ENGINE=InnoDB"));
        QVERIFY(stripped.trimmed().endsWith(';'));

        const QByteArray plain = "CREATE TABLE `users` (`id` int NOT NULL) ENGINE=InnoDB;";
        QCOMPARE(stripMysqlCreateTablePartitionClause(plain), plain);
    }

    void sqlFileNonTransactionalAndInsertCoalesce() {
        QVERIFY(requiresNonTransactionalSqlFileDdl(
            "CREATE PARTITION FUNCTION pf_yr(int) AS RANGE RIGHT FOR VALUES (2025)", sql::Dialect::SQLServer));
        QVERIFY(requiresNonTransactionalSqlFileDdl(
            "ALTER PARTITION SCHEME ps_yr NEXT USED [FG_2026]", sql::Dialect::SQLServer));
        QVERIFY(requiresNonTransactionalSqlFileDdl(
            "DROP PARTITION FUNCTION pf_yr", sql::Dialect::SQLServer));
        QVERIFY(requiresNonTransactionalSqlFileDdl(
            "ALTER DATABASE [Sales] ADD FILEGROUP [FG_2026]", sql::Dialect::SQLServer));
        QVERIFY(requiresNonTransactionalSqlFileDdl(
            "ALTER TABLE public.orders DETACH PARTITION public.orders_2024 CONCURRENTLY", sql::Dialect::PostgreSQL));
        QVERIFY(!requiresNonTransactionalSqlFileDdl(
            "ALTER TABLE public.orders DETACH PARTITION public.orders_2024", sql::Dialect::PostgreSQL));
        QVERIFY(!requiresNonTransactionalSqlFileDdl(
            "CREATE TABLE orders (id int)", sql::Dialect::PostgreSQL));

        const QStringList stmts{
            QStringLiteral("INSERT INTO orders PARTITION (p0) (id) VALUES (1)"),
            QStringLiteral("INSERT INTO orders PARTITION (p0) (id) VALUES (2)"),
            QStringLiteral("INSERT INTO orders PARTITION (p1) (id) VALUES (3)")
        };
        const QStringList merged = coalesceSingleRowInserts(stmts, sql::Dialect::MySQL, 100, 64 * 1024);
        QCOMPARE(int(merged.size()), 2);
        QVERIFY(merged.at(0).contains(QStringLiteral("PARTITION (p0)")));
        QVERIFY(!merged.at(0).contains(QStringLiteral("PARTITION (p1)")));
        QVERIFY(merged.at(1).contains(QStringLiteral("PARTITION (p1)")));
    }

    void sqlFilePartitionErrorDiagnostics() {
        QVERIFY(!diagnosePartitionSqlError(
            QStringLiteral("ERROR: no partition of relation \"orders\" found for row")).isEmpty());
        QVERIFY(!diagnosePartitionSqlError(
            QStringLiteral("ERROR 1526 (HY000): Table has no partition for value 2030")).isEmpty());
        QVERIFY(!diagnosePartitionSqlError(
            QStringLiteral("ORA-14400: inserted partition key does not map to any partition")).isEmpty());
        QVERIFY(!diagnosePartitionSqlError(
            QStringLiteral("A PRIMARY KEY must include all columns in the table's partitioning function")).isEmpty());
        QVERIFY(!diagnosePartitionSqlError(
            QStringLiteral("Invalid partition scheme 'ps_missing'")).isEmpty());
        QVERIFY(!diagnosePartitionSqlError(
            QStringLiteral("ERROR: ALTER TABLE ... DETACH PARTITION CONCURRENTLY cannot run inside a transaction block")).isEmpty());

        const QString formatted = formatSqlFileErrorEntry(
            QStringLiteral("import.sql"),
            QStringLiteral("ERROR: no partition of relation \"orders\" found for row"),
            12,
            QStringLiteral("INSERT INTO orders VALUES (1, '2099-01-01');"));
        QVERIFY(formatted.contains(QStringLiteral("DEFAULT")));
    }

    void postgresCloneChildPartitionRewrite() {
        const QString raw = QStringLiteral(
            "CREATE TABLE \"src\".\"orders_2025\" PARTITION OF \"src\".\"orders\" "
            "FOR VALUES FROM ('2025-01-01') TO ('2026-01-01')");
        const QString moved = clone_internal::rewritePostgresPartitionChildDdl(
            raw, DatabaseKind::PostgreSQL,
            QStringLiteral("src"), QStringLiteral("dst"),
            QStringLiteral("orders"), QStringLiteral("orders"),
            true);
        QVERIFY(moved.contains(QStringLiteral("IF NOT EXISTS")));
        QVERIFY(moved.contains(QStringLiteral("\"dst\".\"orders_2025\"")));
        QVERIFY(moved.contains(QStringLiteral("PARTITION OF \"dst\".\"orders\"")));

        const QString renamed = clone_internal::rewritePostgresPartitionChildDdl(
            raw, DatabaseKind::PostgreSQL,
            QStringLiteral("src"), QStringLiteral("src"),
            QStringLiteral("orders"), QStringLiteral("orders_v2"),
            false);
        QVERIFY(renamed.contains(QStringLiteral("\"src\".\"orders_v2_2025\"")));
        QVERIFY(renamed.contains(QStringLiteral("PARTITION OF \"src\".\"orders_v2\"")));
    }
};

QTEST_MAIN(PartitionPhase3Test)
#include "partition_phase3_test.moc"
