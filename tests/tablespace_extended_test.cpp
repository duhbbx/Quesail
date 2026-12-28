// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_action_dialog.hpp"
#include "tablespace_pane.hpp"

#include "quesail/database.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/tablespaces.hpp"

#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QtTest/QtTest>

#include <functional>
#include <stdexcept>

using namespace quesail;

namespace {

bool throwsRuntimeError(const std::function<void()> &fn) {
    try {
        fn();
        return false;
    } catch (const std::runtime_error &) {
        return true;
    }
}

QueryResult makeRows(const QVector<QVector<QVariant>> &rows) {
    QueryResult out;
    out.rows = rows;
    return out;
}

class MockTablespaceDb final : public Database {
public:
    std::function<QueryResult(const QString &)> handler;
    QStringList executedSql;

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executedSql.append(sql);
        if (handler)
            return handler(sql);
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return {}; }
};

ConnectionProfile makeProfile(DatabaseKind driver, const QString &name, const QString &db = {}) {
    ConnectionProfile p;
    p.id = QStringLiteral("test-") + name;
    p.name = name;
    p.driver = driver;
    p.database = db;
    return p;
}

} // namespace

class TablespaceExtendedTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlServerFilegroupsLifecycleAndSql() {
        const auto p = makeProfile(DatabaseKind::SQLServer, QStringLiteral("mssql"), QStringLiteral("appdb"));
        QCOMPARE(tablespaceFamily(p.driver), TablespaceFamily::SqlServer);
        const auto meta = tablespaceSurfaceMeta(p.driver);
        QCOMPARE(meta.folderKind, QStringLiteral("filegroups"));
        QCOMPARE(meta.itemKind, QStringLiteral("filegroup"));
        QVERIFY(meta.databaseScoped);
        QVERIFY(!meta.readOnlySurface);
        QCOMPARE(meta.newActionLabel, QStringLiteral("新建文件组"));

        // Node actions keep SQL Server filegroups unified
        CatalogNode folder;
        folder.kind = QStringLiteral("filegroups");
        folder.database = QStringLiteral("appdb");
        const auto folderActs = nodeActions(folder, false, p.driver);
        QVERIFY(folderActs.contains(NodeAction::NewTablespace));
        QVERIFY(folderActs.contains(NodeAction::ManageTablespace));

        MockTablespaceDb db;
        db.handler = [](const QString &sql) -> QueryResult {
            if (sql.contains(QLatin1String("sys.filegroups"))) {
                return makeRows({
                    {QStringLiteral("PRIMARY"), QStringLiteral("1"), QStringLiteral("ROWS_FILEGROUP"), true, false},
                    {QStringLiteral("FG_ARCHIVE"), QStringLiteral("2"), QStringLiteral("ROWS_FILEGROUP"), false, false},
                });
            }
            if (sql.contains(QLatin1String("sys.database_files"))) {
                return makeRows({
                    {QStringLiteral("D:\\Data\\appdb_arch1.ndf"), qint64(128) * 1048576, QStringLiteral("YES"),
                     QStringLiteral("appdb_arch1"), qint64(64) * 1024, qint64(1024) * 1048576, QStringLiteral("ONLINE")},
                });
            }
            return {};
        };

        const auto cancel = cancellation();
        const auto loaded = loadTablespaces(db, p, cancel);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(int(loaded.nodes.size()), 2);
        const CatalogNode primary = loaded.nodes.at(0);
        const CatalogNode archive = loaded.nodes.at(1);

        const auto primaryActs = tablespaceActions(p, primary);
        QVERIFY(!primaryActs.contains(TablespaceAction::Drop));
        QVERIFY(!primaryActs.contains(TablespaceAction::Rename));
        QVERIFY(primaryActs.contains(TablespaceAction::AddFile));

        const auto archiveActs = tablespaceActions(p, archive);
        QVERIFY(archiveActs.contains(TablespaceAction::Drop));
        QVERIFY(archiveActs.contains(TablespaceAction::Rename));
        QVERIFY(archiveActs.contains(TablespaceAction::ReadOnly));
        QVERIFY(archiveActs.contains(TablespaceAction::SetDatabaseDefault));

        const auto details = readTablespaceDetails(db, p, archive, cancel);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        const auto files = details.settings.value(QStringLiteral("files")).toList();
        QCOMPARE(int(files.size()), 1);
        QCOMPARE(files.at(0).toMap().value(QStringLiteral("logicalName")).toString(), QStringLiteral("appdb_arch1"));

        TablespaceRequest req;
        req.action = TablespaceAction::Create;
        req.name = QStringLiteral("FG_HOT");
        QCOMPARE(tablespaceSql(p, folder, req), QStringLiteral("ALTER DATABASE [appdb] ADD FILEGROUP [FG_HOT]"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::Rename;
        req.name = QStringLiteral("FG_COLD");
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] MODIFY FILEGROUP [FG_ARCHIVE] NAME = [FG_COLD]"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::SetDatabaseDefault;
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] MODIFY FILEGROUP [FG_ARCHIVE] DEFAULT"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::ReadOnly;
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] MODIFY FILEGROUP [FG_ARCHIVE] READ_ONLY"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::AddFile;
        req.logicalFileName = QStringLiteral("appdb_arch2");
        req.location = QStringLiteral("D:\\Data\\appdb_arch2.ndf");
        req.sizeMiB = 256;
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] ADD FILE (NAME = N'appdb_arch2', FILENAME = N'D:\\Data\\appdb_arch2.ndf', SIZE = 256MB) TO FILEGROUP [FG_ARCHIVE]"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::ResizeFile;
        req.fileIdentity = QStringLiteral("appdb_arch1");
        req.sizeMiB = 512;
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] MODIFY FILE (NAME = N'appdb_arch1', SIZE = 512MB)"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::ConfigureFileGrowth;
        req.fileIdentity = QStringLiteral("appdb_arch1");
        req.autoExtend = true;
        req.growthStepKiB = 1024;
        req.growthUnlimited = true;
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] MODIFY FILE (NAME = N'appdb_arch1', FILEGROWTH = 1024KB, MAXSIZE = UNLIMITED)"));

        req.autoExtend = false;
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] MODIFY FILE (NAME = N'appdb_arch1', FILEGROWTH = 0)"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::DropFile;
        req.fileIdentity = QStringLiteral("appdb_arch1");
        req.confirmation = QStringLiteral("wrong");
        QVERIFY(throwsRuntimeError([&] { tablespaceSql(p, archive, req); }));
        req.confirmation = QStringLiteral("appdb_arch1");
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] REMOVE FILE [appdb_arch1]"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::Drop;
        req.confirmation = QStringLiteral("FG_ARCHIVE");
        QCOMPARE(tablespaceSql(p, archive, req),
                 QStringLiteral("ALTER DATABASE [appdb] REMOVE FILEGROUP [FG_ARCHIVE]"));
    }

    void informixAndGbase8sDbspacesLifecycle() {
        QCOMPARE(tablespaceFamily(DatabaseKind::Informix), TablespaceFamily::Informix);
        QCOMPARE(tablespaceFamily(DatabaseKind::GBase8s), TablespaceFamily::Informix);
        const auto p = makeProfile(DatabaseKind::Informix, QStringLiteral("ifx"));
        const auto meta = tablespaceSurfaceMeta(p.driver);
        QCOMPARE(meta.entityLabel, QStringLiteral("Dbspace"));

        MockTablespaceDb db;
        db.handler = [](const QString &sql) -> QueryResult {
            if (sql.contains(QLatin1String("sysdbspaces"))) {
                return makeRows({
                    {QStringLiteral("rootdbs"), QStringLiteral("1"), QStringLiteral("DBSPACE"), 2048, 1},
                    {QStringLiteral("datadbs1"), QStringLiteral("2"), QStringLiteral("DBSPACE"), 4096, 2},
                });
            }
            if (sql.contains(QLatin1String("syschunks"))) {
                return makeRows({
                    {QStringLiteral("/opt/informix/chunks/data1.chk"), qint64(200) * 1048576, QStringLiteral("YES"),
                     QStringLiteral("2"), qint64(150) * 1048576},
                });
            }
            return {};
        };

        const auto cancel = cancellation();
        const auto loaded = loadTablespaces(db, p, cancel);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(int(loaded.nodes.size()), 2);
        QVERIFY(tablespaceActions(p, loaded.nodes.at(0)).isEmpty()); // rootdbs reserved
        const CatalogNode data = loaded.nodes.at(1);
        QVERIFY(tablespaceActions(p, data).contains(TablespaceAction::AddFile));
        QVERIFY(tablespaceActions(p, data).contains(TablespaceAction::Drop));

        const auto details = readTablespaceDetails(db, p, data, cancel);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        QCOMPARE(int(details.settings.value(QStringLiteral("files")).toList().size()), 1);

        CatalogNode folder;
        folder.kind = QStringLiteral("tablespaces");
        TablespaceRequest req;
        req.action = TablespaceAction::Create;
        req.name = QStringLiteral("tmpdbs1");
        req.location = QStringLiteral("/opt/informix/chunks/tmp1.chk");
        req.sizeMiB = 500;
        req.temporary = true;
        QCOMPARE(tablespaceSql(p, folder, req),
                 QStringLiteral("EXECUTE FUNCTION sysadmin:task('create tempdbspace', 'tmpdbs1', '/opt/informix/chunks/tmp1.chk', '500M', '0')"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::AddFile;
        req.location = QStringLiteral("/opt/informix/chunks/data2.chk");
        req.sizeMiB = 1024;
        QCOMPARE(tablespaceSql(p, data, req),
                 QStringLiteral("EXECUTE FUNCTION sysadmin:task('add chunk', 'datadbs1', '/opt/informix/chunks/data2.chk', '1024M', '0')"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::Drop;
        req.confirmation = QStringLiteral("datadbs1");
        QCOMPARE(tablespaceSql(p, data, req),
                 QStringLiteral("EXECUTE FUNCTION sysadmin:task('drop dbspace', 'datadbs1')"));
    }

    void oscarAndXuguTablespacesLifecycle() {
        QCOMPARE(tablespaceFamily(DatabaseKind::Oscar), TablespaceFamily::Oscar);
        QCOMPARE(tablespaceFamily(DatabaseKind::XuguDb), TablespaceFamily::XuguDb);

        // Oscar
        const auto oscar = makeProfile(DatabaseKind::Oscar, QStringLiteral("oscar"));
        MockTablespaceDb oscarDb;
        oscarDb.handler = [](const QString &sql) -> QueryResult {
            if (sql.contains(QLatin1String("DBA_TABLESPACES")))
                throw std::runtime_error("no dba privilege");
            if (sql.contains(QLatin1String("USER_TABLESPACES"))) {
                return makeRows({
                    {QStringLiteral("APP_TS"), QStringLiteral("PERMANENT"), QStringLiteral("ONLINE"), 8192},
                });
            }
            return {};
        };
        const auto cancel = cancellation();
        const auto oLoaded = loadTablespaces(oscarDb, oscar, cancel);
        QVERIFY2(oLoaded.error.isEmpty(), qPrintable(oLoaded.error));
        QCOMPARE(int(oLoaded.nodes.size()), 1);
        const CatalogNode oSpace = oLoaded.nodes.at(0);
        const auto oActs = tablespaceActions(oscar, oSpace);
        QVERIFY(oActs.contains(TablespaceAction::Offline));
        QVERIFY(oActs.contains(TablespaceAction::ResizeFile));

        CatalogNode folder;
        folder.kind = QStringLiteral("tablespaces");
        TablespaceRequest req;
        req.action = TablespaceAction::Create;
        req.name = QStringLiteral("APP_TS2");
        req.location = QStringLiteral("/data/oscar/app2.dbf");
        req.sizeMiB = 128;
        req.growthExplicit = true;
        req.autoExtend = true;
        req.growthStepKiB = 1024;
        req.growthUnlimited = true;
        QCOMPARE(tablespaceSql(oscar, folder, req),
                 QStringLiteral("CREATE TABLESPACE \"APP_TS2\" DATAFILE '/data/oscar/app2.dbf' SIZE 128M AUTOEXTEND ON NEXT 1024K MAXSIZE UNLIMITED"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::Offline;
        QCOMPARE(tablespaceSql(oscar, oSpace, req), QStringLiteral("ALTER TABLESPACE \"APP_TS\" OFFLINE"));

        req = TablespaceRequest{};
        req.action = TablespaceAction::Drop;
        req.confirmation = QStringLiteral("APP_TS");
        QCOMPARE(tablespaceSql(oscar, oSpace, req),
                 QStringLiteral("DROP TABLESPACE \"APP_TS\" INCLUDING CONTENTS AND DATAFILES"));

        // XuguDB
        const auto xugu = makeProfile(DatabaseKind::XuguDb, QStringLiteral("xugu"));
        MockTablespaceDb xuguDb;
        xuguDb.handler = [](const QString &sql) -> QueryResult {
            if (sql.contains(QLatin1String("SYS_TABLESPACES"))) {
                return makeRows({
                    {QStringLiteral("XUGU_DATA"), QStringLiteral("10"), QStringLiteral("DISK"), QStringLiteral("/xugu/data")},
                });
            }
            return {};
        };
        const auto xLoaded = loadTablespaces(xuguDb, xugu, cancel);
        QVERIFY2(xLoaded.error.isEmpty(), qPrintable(xLoaded.error));
        const CatalogNode xSpace = xLoaded.nodes.at(0);
        req = TablespaceRequest{};
        req.action = TablespaceAction::Rename;
        req.name = QStringLiteral("XUGU_DATA_NEW");
        QCOMPARE(tablespaceSql(xugu, xSpace, req),
                 QStringLiteral("ALTER TABLESPACE \"XUGU_DATA\" RENAME TO \"XUGU_DATA_NEW\""));
    }

    void clickHouseStoragePoliciesReadOnly() {
        const auto ch = makeProfile(DatabaseKind::ClickHouse, QStringLiteral("ch"));
        QCOMPARE(tablespaceFamily(ch.driver), TablespaceFamily::ClickHouse);
        const auto meta = tablespaceSurfaceMeta(ch.driver);
        QVERIFY(meta.readOnlySurface);
        QVERIFY(meta.newActionLabel.isEmpty());

        MockTablespaceDb db;
        db.handler = [](const QString &sql) -> QueryResult {
            if (sql.contains(QLatin1String("system.storage_policies"))) {
                return makeRows({
                    {QStringLiteral("hot_cold"), QStringLiteral("hot"), 1, QStringList{QStringLiteral("nvme0")}, QStringLiteral("JBOD"), qint64(0), 0.1},
                    {QStringLiteral("hot_cold"), QStringLiteral("cold"), 2, QStringList{QStringLiteral("s3_cold")}, QStringLiteral("JBOD"), qint64(0), 0.1},
                });
            }
            if (sql.contains(QLatin1String("system.disks"))) {
                return makeRows({
                    {QStringLiteral("nvme0"), QStringLiteral("/var/lib/clickhouse/"), qint64(1000) * 1073741824, qint64(600) * 1073741824, qint64(580) * 1073741824, QStringLiteral("local"), 0},
                    {QStringLiteral("s3_cold"), QStringLiteral("s3://bucket/"), qint64(5000) * 1073741824, qint64(4500) * 1073741824, qint64(4500) * 1073741824, QStringLiteral("s3"), 0},
                    {QStringLiteral("other_disk"), QStringLiteral("/mnt/other/"), qint64(200) * 1073741824, qint64(100) * 1073741824, qint64(100) * 1073741824, QStringLiteral("local"), 1},
                });
            }
            return {};
        };

        const auto cancel = cancellation();
        const auto loaded = loadTablespaces(db, ch, cancel);
        QVERIFY2(loaded.error.isEmpty(), qPrintable(loaded.error));
        QCOMPARE(int(loaded.nodes.size()), 1);
        const CatalogNode policy = loaded.nodes.at(0);
        QCOMPARE(policy.object, QStringLiteral("hot_cold"));
        QVERIFY(tablespaceActions(ch, policy).isEmpty());

        const auto details = readTablespaceDetails(db, ch, policy, cancel);
        QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
        const auto disks = details.settings.value(QStringLiteral("files")).toList();
        QCOMPARE(int(disks.size()), 2);
        QVERIFY(details.sql.contains(QLatin1String("system.storage_policies")));
    }

    void tablespacePaneAdaptsAcrossEngines() {
        const auto noConnect = [](const CatalogNode &) -> std::optional<ConnectionProfile> {
            return std::nullopt;
        };
        // SQL Server AddFile via unified TablespaceActionDialog shows logical file input and generates ADD FILE SQL
        {
            auto p = makeProfile(DatabaseKind::SQLServer, QStringLiteral("mssql"), QStringLiteral("appdb"));
            CatalogNode fg;
            fg.kind = QStringLiteral("filegroup");
            fg.database = QStringLiteral("appdb");
            fg.name = fg.object = QStringLiteral("FG_ARCHIVE");
            quesail::ui::TablespaceActionDialog dlg(p, fg, TablespaceAction::AddFile);
            auto *logical = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionLogicalFile"));
            auto *location = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionPath"));
            auto *sql = dlg.findChild<QPlainTextEdit *>(QStringLiteral("tablespaceSqlPreview"));
            auto *execBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionExecuteBtn"));
            QVERIFY(logical && location && sql && execBtn);
            QVERIFY(!logical->isHidden());
            logical->setText(QStringLiteral("arch_f2"));
            location->setText(QStringLiteral("D:\\Data\\arch_f2.ndf"));
            QVERIFY(sql->toPlainText().contains(QLatin1String("ADD FILE (NAME = N'arch_f2'")));
            QVERIFY(execBtn->isEnabled());
        }

        // Informix Create preview (via unified TablespaceActionDialog)
        {
            auto p = makeProfile(DatabaseKind::Informix, QStringLiteral("ifx"));
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            quesail::ui::TablespaceActionDialog dlg(p, folder, TablespaceAction::Create);
            auto *name = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionName"));
            auto *location = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionPath"));
            QVERIFY(name && location);
            name->setText(QStringLiteral("datadbs2"));
            location->setText(QStringLiteral("/opt/informix/data2.chk"));
            QVERIFY(dlg.generatedSql().contains(QLatin1String("sysadmin:task('create dbspace', 'datadbs2'")));
        }

        // ClickHouse read-only overview
        {
            auto p = makeProfile(DatabaseKind::ClickHouse, QStringLiteral("ch"));
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            TablespacePane pane(p, folder, std::nullopt, noConnect, {});
            auto *newBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespacePaneNewBtn"));
            auto *dropBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespacePaneDropBtn"));
            QVERIFY(newBtn && dropBtn);
            QVERIFY(newBtn->isHidden());
            QVERIFY(dropBtn->isHidden());
        }

        // Database-kind-aware action labels
        QCOMPARE(tablespaceActionName(TablespaceAction::Create, DatabaseKind::SQLServer),
                 QStringLiteral("新建文件组"));
        QCOMPARE(tablespaceActionName(TablespaceAction::Rename, DatabaseKind::SQLServer),
                 QStringLiteral("重命名文件组"));
        QCOMPARE(tablespaceActionName(TablespaceAction::Drop, DatabaseKind::SQLServer),
                 QStringLiteral("删除文件组"));
        QCOMPARE(tablespaceActionName(TablespaceAction::SetDatabaseDefault, DatabaseKind::SQLServer),
                 QStringLiteral("设为默认文件组"));
        QCOMPARE(tablespaceActionName(TablespaceAction::Create, DatabaseKind::Informix),
                 QStringLiteral("新建 Dbspace"));
        QCOMPARE(tablespaceActionName(TablespaceAction::Drop, DatabaseKind::Informix),
                 QStringLiteral("删除 Dbspace"));
        {
            auto p = makeProfile(DatabaseKind::SQLServer, QStringLiteral("ms"));
            CatalogNode folder;
            folder.kind = QStringLiteral("filegroups");
            folder.database = QStringLiteral("hrdb");
            quesail::ui::TablespaceActionDialog dlg(p, folder, TablespaceAction::Create);
            auto *execBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionExecuteBtn"));
            QVERIFY(execBtn);
            QCOMPARE(dlg.windowTitle(), QStringLiteral("新建文件组"));
            QCOMPARE(execBtn->text(), QStringLiteral("新建文件组"));
        }
    }
};

QTEST_MAIN(TablespaceExtendedTest)
#include "tablespace_extended_test.moc"
