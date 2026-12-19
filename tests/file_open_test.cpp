#include "application_settings.hpp"
#include "editor.hpp"
#include "er_pane.hpp"
#include "file_analytics_pane.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/file_open_routing.hpp"
#include "quesail/local_store.hpp"

#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QXmlStreamReader>

class FileOpenTest final : public QObject {
    Q_OBJECT

private slots:
    void classifyOpenFilePaths() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString sqlPath = dir.filePath(QStringLiteral("demo.sql"));
        const QString qmodelPath = dir.filePath(QStringLiteral("schema.qmodel"));
        const QString qerPath = dir.filePath(QStringLiteral("schema.qer"));
        const QString legacyErPath = dir.filePath(QStringLiteral("legacy.naver.json"));
        const QString jsonErPath = dir.filePath(QStringLiteral("diagram.json"));
        const QString jsonDataPath = dir.filePath(QStringLiteral("records.json"));
        const QString sqlitePath = dir.filePath(QStringLiteral("app.sqlite"));
        const QString db3Path = dir.filePath(QStringLiteral("legacy.db3"));
        const QString h2MvDbPath = dir.filePath(QStringLiteral("embedded.mv.db"));
        const QString magicH2Path = dir.filePath(QStringLiteral("magic_h2.dat"));
        const QString duckdbPath = dir.filePath(QStringLiteral("analytics.duckdb"));
        const QString accdbPath = dir.filePath(QStringLiteral("office.accdb"));
        const QString csvPath = dir.filePath(QStringLiteral("sales.csv"));
        const QString parquetPath = dir.filePath(QStringLiteral("events.parquet"));
        const QString txtPath = dir.filePath(QStringLiteral("notes.txt"));
        const QString sniffedSqlitePath = dir.filePath(QStringLiteral("mystery.dat"));

        {
            QFile f(txtPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("hello, world\nsecond line\n");
        }
        {
            QFile f(jsonDataPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("[{\"id\":1,\"name\":\"a\"}]");
        }
        {
            quesail::er::Project project;
            project.title = QStringLiteral("TestER");
            project.driver = quesail::DatabaseKind::PostgreSQL;
            quesail::er::save(project, jsonErPath);
        }
        {
            QFile f(sniffedSqlitePath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray("SQLite format 3\0", 16));
            f.write(QByteArray(84, '\0'));
        }
        {
            QFile f(magicH2Path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("H:2,blockSize:4096\n");
        }

        const auto sqlRoute = quesail::classifyOpenFilePath(sqlPath);
        QCOMPARE(sqlRoute.action, quesail::OpenFileAction::SqlScript);

        QCOMPARE(quesail::classifyOpenFilePath(qmodelPath).action, quesail::OpenFileAction::ErModel);
        QCOMPARE(quesail::classifyOpenFilePath(qerPath).action, quesail::OpenFileAction::ErModel);
        QCOMPARE(quesail::classifyOpenFilePath(legacyErPath).action, quesail::OpenFileAction::ErModel);
        QCOMPARE(quesail::classifyOpenFilePath(jsonErPath).action, quesail::OpenFileAction::ErModel);

        const auto jsonDataRoute = quesail::classifyOpenFilePath(jsonDataPath);
        QCOMPARE(jsonDataRoute.action, quesail::OpenFileAction::TabularSqlFile);
        QCOMPARE(jsonDataRoute.tabularFormat, quesail::LocalFileFormat::Json);

        const auto sqliteRoute = quesail::classifyOpenFilePath(sqlitePath);
        QCOMPARE(sqliteRoute.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(sqliteRoute.databaseKind, quesail::DatabaseKind::SQLite);

        const auto db3Route = quesail::classifyOpenFilePath(db3Path);
        QCOMPARE(db3Route.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(db3Route.databaseKind, quesail::DatabaseKind::SQLite);

        const auto magicSqliteRoute = quesail::classifyOpenFilePath(sniffedSqlitePath);
        QCOMPARE(magicSqliteRoute.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(magicSqliteRoute.databaseKind, quesail::DatabaseKind::SQLite);

        const auto h2MvRoute = quesail::classifyOpenFilePath(h2MvDbPath);
        QCOMPARE(h2MvRoute.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(h2MvRoute.databaseKind, quesail::DatabaseKind::H2);

        const auto magicH2Route = quesail::classifyOpenFilePath(magicH2Path);
        QCOMPARE(magicH2Route.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(magicH2Route.databaseKind, quesail::DatabaseKind::H2);

        const auto duckRoute = quesail::classifyOpenFilePath(duckdbPath);
        QCOMPARE(duckRoute.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(duckRoute.databaseKind, quesail::DatabaseKind::DuckDb);

        const auto accdbRoute = quesail::classifyOpenFilePath(accdbPath);
        QCOMPARE(accdbRoute.action, quesail::OpenFileAction::FileDatabase);
        QCOMPARE(accdbRoute.databaseKind, quesail::DatabaseKind::Access);

        const auto csvRoute = quesail::classifyOpenFilePath(csvPath);
        QCOMPARE(csvRoute.action, quesail::OpenFileAction::TabularSqlFile);
        QCOMPARE(csvRoute.tabularFormat, quesail::LocalFileFormat::Csv);

        const auto parquetRoute = quesail::classifyOpenFilePath(parquetPath);
        QCOMPARE(parquetRoute.action, quesail::OpenFileAction::TabularSqlFile);
        QCOMPARE(parquetRoute.tabularFormat, quesail::LocalFileFormat::Parquet);

        QCOMPARE(quesail::classifyOpenFilePath(txtPath).action, quesail::OpenFileAction::Unsupported);
    }

    void suggestUniqueDatabaseNames() {
        const QStringList existing{QStringLiteral("sales"), QStringLiteral("sales (archive)")};
        const QString uniqueFirst = quesail::suggestFileDatabaseConnectionName(
            QStringLiteral("/tmp/orders.sqlite"), existing);
        QCOMPARE(uniqueFirst, QStringLiteral("orders"));

        const QString withDir = quesail::suggestFileDatabaseConnectionName(
            QStringLiteral("/tmp/staging/sales.sqlite"), existing);
        QCOMPARE(withDir, QStringLiteral("sales (staging)"));

        const QString numbered = quesail::suggestFileDatabaseConnectionName(
            QStringLiteral("/tmp/archive/sales.sqlite"), existing);
        QCOMPARE(numbered, QStringLiteral("sales (2)"));

        const QString h2Name = quesail::suggestFileDatabaseConnectionName(
            QStringLiteral("/tmp/inventory.mv.db"), existing);
        QCOMPARE(h2Name, QStringLiteral("inventory"));
    }

    void mainWindowOpensSqlErSqliteAndCsv() {
        QTemporaryDir dataDir;
        QTemporaryDir filesDir;
        QVERIFY(dataDir.isValid() && filesDir.isValid());
        quesail::removeRetiredDemo(dataDir.path());

        const QString sqlPath = filesDir.filePath(QStringLiteral("hello.sql"));
        {
            QFile f(sqlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT 42 AS answer;\n");
        }

        const QString modelPath = filesDir.filePath(QStringLiteral("orders.qmodel"));
        {
            quesail::er::Project project;
            project.title = QStringLiteral("OrdersER");
            project.driver = quesail::DatabaseKind::SQLite;
            quesail::er::Entity entity;
            entity.id = 1;
            entity.table.node.kind = QStringLiteral("table");
            entity.table.node.name = QStringLiteral("orders");
            entity.table.node.object = QStringLiteral("orders");
            quesail::TableColumn pk;
            pk.name = QStringLiteral("id");
            pk.type = QStringLiteral("INTEGER");
            pk.primaryKey = true;
            entity.table.columns.append(pk);
            project.entities.push_back(entity);
            quesail::er::save(project, modelPath);
        }

        const QString sqlitePath = filesDir.filePath(QStringLiteral("local_app.sqlite"));
        {
            QFile seed(sqlitePath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
            seed.close();
            quesail::ConnectionProfile initProfile;
            initProfile.id = QStringLiteral("seed-sqlite");
            initProfile.driver = quesail::DatabaseKind::SQLite;
            initProfile.database = sqlitePath;
            const auto cancel = quesail::cancellation();
            auto db = quesail::connectDatabase(initProfile);
            QVERIFY(db);
            QVERIFY(db->execute("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT)", {}, cancel).error.isEmpty());
        }

        const QString csvPath = filesDir.filePath(QStringLiteral("metrics.csv"));
        {
            QFile f(csvPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("id,city,score\n1,Shanghai,98\n2,Beijing,95\n");
        }

        const QString h2Path = filesDir.filePath(QStringLiteral("demo.mv.db"));
        {
            QFile f(h2Path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("H:2,blockSize:4096\n");
        }

        MainWindow window(dataDir.path(), nullptr, nullptr, false, false);
        window.resize(1100, 720);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QVERIFY(window.findChild<QAction *>(QStringLiteral("menuOpenLocalDatabaseFile")) != nullptr);
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);

        QVERIFY(window.openExternalFiles({sqlPath}));
        auto *sqlPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(sqlPane);
        QTRY_VERIFY_WITH_TIMEOUT(sqlPane->editor->toPlainText().contains(QStringLiteral("SELECT 42 AS answer;")), 5000);

        QVERIFY(window.openExternalFiles({modelPath}));
        auto *erPane = qobject_cast<ErPane *>(tabs->currentWidget());
        QVERIFY(erPane);
        QTRY_VERIFY_WITH_TIMEOUT(!erPane->busy() && erPane->project().title == QStringLiteral("OrdersER"), 5000);

        QVERIFY(window.openExternalFiles({sqlitePath}));
        QCOMPARE(window.profiles_.size(), 1);
        const QString createdProfileId = window.profiles_.first().id;
        QCOMPARE(window.profiles_.first().driver, quesail::DatabaseKind::SQLite);
        QCOMPARE(QFileInfo(window.profiles_.first().database).canonicalFilePath(),
                 QFileInfo(sqlitePath).canonicalFilePath());
        auto *sqliteQueryPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(sqliteQueryPane);
        QCOMPARE(sqliteQueryPane->profileId, createdProfileId);

        // Re-opening the same SQLite file reuses the existing connection instead of duplicating it.
        QVERIFY(window.openExternalFiles({sqlitePath}));
        QCOMPARE(window.profiles_.size(), 1);
        QCOMPARE(window.profiles_.first().id, createdProfileId);

        // Verify persisted on disk too.
        const auto reloaded = window.store_.load();
        QCOMPARE(reloaded.size(), 1);
        QCOMPARE(reloaded.first().id, createdProfileId);

        // Opening CSV opens FileAnalyticsPane, inspects schema, and auto-executes a SQL query.
        QVERIFY(window.openExternalFiles({csvPath}));
        auto *analytics = qobject_cast<FileAnalyticsPane *>(tabs->currentWidget());
        QVERIFY(analytics);
        auto *analyticsEditor = analytics->findChild<QPlainTextEdit *>();
        auto *analyticsTable = analytics->findChild<QTableView *>();
        QVERIFY(analyticsEditor && analyticsTable);
        QTRY_VERIFY_WITH_TIMEOUT(analyticsEditor->toPlainText().contains(QStringLiteral("SELECT * FROM")), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(analyticsTable->model() && analyticsTable->model()->rowCount() == 2, 10000);

        // Opening H2 .mv.db creates an embedded H2 profile (h2File=true, user=sa) and reuses it on reopen.
        QObject::disconnect(window.navigation_, &NavigationPane::missingDriverDetected, &window, nullptr);
        QTimer dismissModals;
        dismissModals.setInterval(20);
        QObject::connect(&dismissModals, &QTimer::timeout, &window, [] {
            if (auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget()))
                dlg->reject();
        });
        dismissModals.start();
        QVERIFY(window.openExternalFiles({h2Path}));
        QCOMPARE(window.profiles_.size(), 2);
        const auto &h2Profile = window.profiles_.last();
        QCOMPARE(h2Profile.driver, quesail::DatabaseKind::H2);
        QVERIFY(h2Profile.h2File);
        QCOMPARE(h2Profile.user, QStringLiteral("sa"));
        QCOMPARE(h2Profile.name, QStringLiteral("demo"));
        QCOMPARE(QFileInfo(h2Profile.database).canonicalFilePath(),
                 QFileInfo(h2Path).canonicalFilePath());
        auto *h2QueryPane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(h2QueryPane);
        QCOMPARE(h2QueryPane->profileId, h2Profile.id);

        QVERIFY(window.openExternalFiles({h2Path}));
        QCOMPARE(window.profiles_.size(), 2);
        dismissModals.stop();

        QVERIFY(!window.openExternalFiles({filesDir.filePath(QStringLiteral("missing.sql"))}));
    }

    void installerManifestsCoverExpectedAssociations() {
        const QString srcRoot = QStringLiteral(QUESAIL_SOURCE_DIR);
        const QDir root(srcRoot);

        {
            QFile plist(root.filePath(QStringLiteral("packaging/macos/Info.plist.in")));
            QVERIFY(plist.open(QIODevice::ReadOnly));
            const QByteArray bytes = plist.readAll();
            QXmlStreamReader xml(bytes);
            while (!xml.atEnd())
                xml.readNext();
            QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
            const QString text = QString::fromUtf8(bytes);
            for (const QString &ext : {QStringLiteral("sql"), QStringLiteral("qmodel"), QStringLiteral("qer"),
                                       QStringLiteral("sqlite"), QStringLiteral("duckdb"), QStringLiteral("csv"),
                                       QStringLiteral("parquet")}) {
                QVERIFY(text.contains(QStringLiteral("<string>%1</string>").arg(ext)));
            }
        }

        {
            QFile desktop(root.filePath(QStringLiteral("packaging/linux/quesail.desktop")));
            QVERIFY(desktop.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(desktop.readAll());
            QVERIFY(text.contains(QStringLiteral("Exec=quesail %F")));
            QVERIFY(text.contains(QStringLiteral("application/x-quesail-model")));
            QVERIFY(text.contains(QStringLiteral("application/vnd.sqlite3")));
            QVERIFY(text.contains(QStringLiteral("text/csv")));
        }

        {
            QFile mime(root.filePath(QStringLiteral("packaging/linux/quesail-mime.xml")));
            QVERIFY(mime.open(QIODevice::ReadOnly));
            const QByteArray bytes = mime.readAll();
            QXmlStreamReader xml(bytes);
            while (!xml.atEnd())
                xml.readNext();
            QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
            const QString text = QString::fromUtf8(bytes);
            QVERIFY(text.contains(QStringLiteral("*.qmodel")));
            QVERIFY(text.contains(QStringLiteral("*.sqlite")));
            QVERIFY(text.contains(QStringLiteral("*.duckdb")));
            QVERIFY(text.contains(QStringLiteral("*.parquet")));
        }

        {
            QFile nsi(root.filePath(QStringLiteral("packaging/windows/quesail.nsi")));
            QVERIFY(nsi.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(nsi.readAll());
            for (const QString &token : {QStringLiteral("Quesail.SQL"), QStringLiteral("Quesail.ERModel"),
                                         QStringLiteral("Quesail.SQLite"), QStringLiteral("Quesail.DuckDB"),
                                         QStringLiteral("Quesail.DataFile"), QStringLiteral(".qmodel"),
                                         QStringLiteral(".sqlite"), QStringLiteral(".duckdb"),
                                         QStringLiteral(".csv"), QStringLiteral("UnregisterQuesailExtension")}) {
                QVERIFY(text.contains(token));
            }
        }
    }
};

QTEST_MAIN(FileOpenTest)
#include "file_open_test.moc"
