// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "navigation_file_drop.hpp"
#include "quesail/relational_quick_ops.hpp"
#include "quesail/ui_theme.hpp"
#include "save_result_as_table_dialog.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QLineEdit>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryFile>
#include <QUrl>
#include <QtTest>

using namespace quesail;

class RelationalQuickOpsTest : public QObject {
    Q_OBJECT

private:
    static QueryResult makeSampleResult() {
        QueryResult r;
        r.columns = QStringList{
            QStringLiteral("id"),
            QStringLiteral("score"),
            QStringLiteral("active"),
            QStringLiteral("created_at"),
            QStringLiteral("name"),
            QStringLiteral("notes"),
        };
        const QString longNote(4500, QLatin1Char('a'));
        r.rows.append(QVector<QVariant>{
            1,
            98.5,
            true,
            QDateTime(QDate(2026, 3, 10), QTime(9, 30, 0)),
            QStringLiteral("O'Brien"),
            QStringLiteral("short"),
        });
        r.rows.append(QVector<QVariant>{
            2,
            72.0,
            false,
            QDateTime(QDate(2026, 3, 11), QTime(14, 0, 0)),
            QStringLiteral("Alice"),
            longNote,
        });
        return r;
    }

private slots:
    void fileDropClassificationAndAcceptance() {
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/init.sql")), NavDropFileKind::SqlScript);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/data.SQL")), NavDropFileKind::SqlScript);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/orders.csv")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/orders.tsv")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/orders.xlsx")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/events.json")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/events.jsonl")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/events.ndjson")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/metrics.parquet")), NavDropFileKind::TabularImport);
        QCOMPARE(classifyNavDropFileKind(QStringLiteral("/tmp/readme.md")), NavDropFileKind::Unknown);

        const QStringList paths = QStringList{
            QStringLiteral("/tmp/a.sql"),
            QStringLiteral("/tmp/b.csv"),
            QStringLiteral("/tmp/c.parquet"),
            QStringLiteral("/tmp/d.txt"),
        };
        const ClassifiedNavDropFiles classified = classifyNavDroppedFiles(paths);
        QCOMPARE(int(classified.sqlFiles.size()), 1);
        QCOMPARE(int(classified.tabularFiles.size()), 2);
        QCOMPARE(int(classified.unsupportedFiles.size()), 1);
        QVERIFY(classified.hasDuckDbFiles);

        QVERIFY(isRelationalDropTargetNodeKind(QStringLiteral("database")));
        QVERIFY(isRelationalDropTargetNodeKind(QStringLiteral("schema")));
        QVERIFY(isRelationalDropTargetNodeKind(QStringLiteral("tables")));
        QVERIFY(isRelationalDropTargetNodeKind(QStringLiteral("table")));
        QVERIFY(isRelationalDropTargetNodeKind(QStringLiteral("connection")));
        QVERIFY(!isRelationalDropTargetNodeKind(QStringLiteral("redis_key")));
        QVERIFY(!isRelationalDropTargetNodeKind(QStringLiteral("procedure")));

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        CatalogNode keyNode;
        keyNode.kind = QStringLiteral("redis_key");

        QVERIFY(canAcceptNavFileDrop(DatabaseKind::MySQL, dbNode, QStringList{QStringLiteral("/tmp/a.sql")}));
        QVERIFY(canAcceptNavFileDrop(DatabaseKind::PostgreSQL, dbNode, QStringList{QStringLiteral("/tmp/b.csv")}));
        QVERIFY(canAcceptNavFileDrop(DatabaseKind::DuckDb, dbNode, QStringList{QStringLiteral("/tmp/c.parquet")}));
        QVERIFY(canAcceptNavFileDrop(DatabaseKind::DuckDb, dbNode, QStringList{QStringLiteral("/tmp/e.xlsx")}));
        QVERIFY(!canAcceptNavFileDrop(DatabaseKind::MySQL, dbNode, QStringList{QStringLiteral("/tmp/readme.txt")}));
        QVERIFY(!canAcceptNavFileDrop(DatabaseKind::MySQL, keyNode, QStringList{QStringLiteral("/tmp/a.sql")}));
        QVERIFY(!canAcceptNavFileDrop(DatabaseKind::Redis, dbNode, QStringList{QStringLiteral("/tmp/a.sql")}));
        QVERIFY(!canAcceptNavFileDrop(DatabaseKind::AmazonS3, dbNode, QStringList{QStringLiteral("/tmp/a.sql")}));

        const QString hint = ui::formatNavDropHint(classified);
        QVERIFY(!hint.isEmpty());
        QVERIFY(hint.contains(QStringLiteral("1")));
        QVERIFY(hint.contains(QStringLiteral("2")));
    }

    void extractNavDropFilesFromMimeData() {
        QTemporaryFile sqlFile(QStringLiteral("XXXXXX.sql"));
        QTemporaryFile txtFile(QStringLiteral("XXXXXX.txt"));
        QVERIFY(sqlFile.open());
        QVERIFY(txtFile.open());

        QMimeData mime;
        mime.setUrls(QList<QUrl>{
            QUrl::fromLocalFile(sqlFile.fileName()),
            QUrl::fromLocalFile(txtFile.fileName()),
        });
        QStringList extracted;
        QVERIFY(ui::extractSupportedNavDropFiles(&mime, &extracted));
        QCOMPARE(int(extracted.size()), 1);
        QCOMPARE(extracted.at(0), sqlFile.fileName());
    }

    void dialectTypeInferenceAcrossEngines() {
        const QueryResult r = makeSampleResult();

        // MySQL
        QCOMPARE(inferSqlColumnTypeForResult(r, 0, DatabaseKind::MySQL), QStringLiteral("BIGINT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 1, DatabaseKind::MySQL), QStringLiteral("DOUBLE"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 2, DatabaseKind::MySQL), QStringLiteral("TINYINT(1)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 3, DatabaseKind::MySQL), QStringLiteral("DATETIME"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 4, DatabaseKind::MySQL), QStringLiteral("VARCHAR(64)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 5, DatabaseKind::MySQL), QStringLiteral("TEXT"));

        // PostgreSQL & Kingbase / openGauss / CockroachDB
        QCOMPARE(inferSqlColumnTypeForResult(r, 0, DatabaseKind::PostgreSQL), QStringLiteral("BIGINT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 1, DatabaseKind::PostgreSQL), QStringLiteral("DOUBLE PRECISION"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 2, DatabaseKind::Kingbase), QStringLiteral("BOOLEAN"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 3, DatabaseKind::OpenGauss), QStringLiteral("TIMESTAMP"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 4, DatabaseKind::CockroachDb), QStringLiteral("VARCHAR(64)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 5, DatabaseKind::YugabyteDb), QStringLiteral("TEXT"));

        // Oracle & Dameng
        QCOMPARE(inferSqlColumnTypeForResult(r, 0, DatabaseKind::Oracle), QStringLiteral("NUMBER(19)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 1, DatabaseKind::Oracle), QStringLiteral("BINARY_DOUBLE"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 2, DatabaseKind::Dameng), QStringLiteral("NUMBER(1)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 3, DatabaseKind::YashanDb), QStringLiteral("TIMESTAMP"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 4, DatabaseKind::Oracle), QStringLiteral("VARCHAR2(64)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 5, DatabaseKind::Oracle), QStringLiteral("CLOB"));

        // SQL Server
        QCOMPARE(inferSqlColumnTypeForResult(r, 0, DatabaseKind::SQLServer), QStringLiteral("BIGINT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 1, DatabaseKind::SQLServer), QStringLiteral("FLOAT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 2, DatabaseKind::SQLServer), QStringLiteral("BIT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 3, DatabaseKind::SQLServer), QStringLiteral("DATETIME2"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 4, DatabaseKind::SQLServer), QStringLiteral("NVARCHAR(64)"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 5, DatabaseKind::SQLServer), QStringLiteral("NVARCHAR(MAX)"));

        // SQLite & DuckDB
        QCOMPARE(inferSqlColumnTypeForResult(r, 0, DatabaseKind::SQLite), QStringLiteral("INTEGER"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 1, DatabaseKind::SQLite), QStringLiteral("REAL"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 2, DatabaseKind::SQLite), QStringLiteral("BOOLEAN"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 3, DatabaseKind::SQLite), QStringLiteral("TEXT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 4, DatabaseKind::SQLite), QStringLiteral("TEXT"));

        QCOMPARE(inferSqlColumnTypeForResult(r, 0, DatabaseKind::DuckDb), QStringLiteral("BIGINT"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 1, DatabaseKind::DuckDb), QStringLiteral("DOUBLE"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 2, DatabaseKind::DuckDb), QStringLiteral("BOOLEAN"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 3, DatabaseKind::DuckDb), QStringLiteral("TIMESTAMP"));
        QCOMPARE(inferSqlColumnTypeForResult(r, 4, DatabaseKind::DuckDb), QStringLiteral("VARCHAR"));
    }

    void ctasAndSavePlanGeneration() {
        const QueryResult r = makeSampleResult();
        const QString srcSql = QStringLiteral("SELECT id, name FROM users WHERE active = 1;");

        const QString mssqlCtas = buildCtasSql(srcSql, DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("users_copy"));
        QVERIFY(mssqlCtas.startsWith(QStringLiteral("SELECT * INTO")));
        QVERIFY(mssqlCtas.contains(QStringLiteral(") AS q;")));

        const QString oracleCtas = buildCtasSql(srcSql, DatabaseKind::Oracle, QStringLiteral("APP"), QStringLiteral("USERS_COPY"));
        QVERIFY(oracleCtas.startsWith(QStringLiteral("CREATE TABLE")));
        QVERIFY(oracleCtas.contains(QStringLiteral(") q;")));
        QVERIFY(!oracleCtas.contains(QStringLiteral(") AS q;")));

        const QString pgCtas = buildCtasSql(srcSql, DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users_copy"));
        QVERIFY(pgCtas.startsWith(QStringLiteral("CREATE TABLE")));
        QVERIFY(pgCtas.contains(QStringLiteral(") AS q;")));

        SaveResultTableOptions opts;
        opts.mode = SaveResultTableMode::CreateAndInsertCached;
        opts.schema = QStringLiteral("public");
        opts.tableName = QStringLiteral("saved_users");
        opts.includeData = true;
        opts.maxInsertRows = 1;
        opts.dropIfExists = true;
        opts.wrapInTransaction = true;

        const SaveResultTablePlan pgPlan = buildSaveResultTablePlan(r, srcSql, DatabaseKind::PostgreSQL, opts);
        QVERIFY(pgPlan.valid);
        QCOMPARE(pgPlan.rowCount, 1);
        QVERIFY(pgPlan.truncated);
        QVERIFY(pgPlan.fullScript.contains(QStringLiteral("BEGIN;")));
        QVERIFY(pgPlan.fullScript.contains(QStringLiteral("DROP TABLE IF EXISTS")));
        QVERIFY(pgPlan.fullScript.contains(QStringLiteral("CREATE TABLE")));
        QVERIFY(pgPlan.fullScript.contains(QStringLiteral("INSERT INTO")));
        QVERIFY(pgPlan.fullScript.contains(QStringLiteral("O''Brien")));
        QVERIFY(pgPlan.fullScript.contains(QStringLiteral("COMMIT;")));

        // Oracle omits bare BEGIN; and encodes booleans as 1/0
        opts.maxInsertRows = 10;
        const SaveResultTablePlan oraPlan = buildSaveResultTablePlan(r, srcSql, DatabaseKind::Oracle, opts);
        QVERIFY(oraPlan.valid);
        QVERIFY(!oraPlan.fullScript.contains(QStringLiteral("BEGIN;")));
        QVERIFY(oraPlan.insertSql.contains(QStringLiteral(", 1,")));
        QVERIFY(oraPlan.fullScript.contains(QStringLiteral("COMMIT;")));

        // Empty table name fails validation
        opts.tableName = QStringLiteral("   ");
        const SaveResultTablePlan badPlan = buildSaveResultTablePlan(r, srcSql, DatabaseKind::MySQL, opts);
        QVERIFY(!badPlan.valid);
        QVERIFY(!badPlan.error.isEmpty());
    }

    void exportPresetJsonStoreRoundTrip() {
        SavedExportPreset p1;
        p1.name = QStringLiteral("Daily CSV");
        p1.format = QStringLiteral("csv");
        p1.outputDirectory = QStringLiteral("/tmp/exports");
        p1.encoding = QStringLiteral("UTF-8");
        p1.includeHeaders = true;

        SavedExportPreset p2;
        p2.name = QStringLiteral("Full SQL");
        p2.format = QStringLiteral("sql");
        p2.includeCreateDatabase = true;
        p2.singleFilePerDatabase = true;

        QVector<SavedExportPreset> store;
        store = upsertExportPreset(store, p1);
        store = upsertExportPreset(store, p2);
        QCOMPARE(int(store.size()), 2);

        // Case-insensitive upsert replaces existing preset
        SavedExportPreset updated = p1;
        updated.name = QStringLiteral("daily csv");
        updated.format = QStringLiteral("xlsx");
        store = upsertExportPreset(store, updated);
        QCOMPARE(int(store.size()), 2);
        QCOMPARE(store.at(0).format, QStringLiteral("xlsx"));

        const QByteArray json = saveExportPresetsToJson(store);
        const QVector<SavedExportPreset> loaded = loadExportPresetsFromJson(json);
        QCOMPARE(int(loaded.size()), 2);
        QCOMPARE(loaded.at(0).format, QStringLiteral("xlsx"));
        QCOMPARE(loaded.at(1).name, QStringLiteral("Full SQL"));
        QVERIFY(loaded.at(1).includeCreateDatabase);

        const QVector<SavedExportPreset> afterRemove = removeExportPreset(loaded, QStringLiteral("DAILY CSV"));
        QCOMPARE(int(afterRemove.size()), 1);
        QCOMPARE(afterRemove.at(0).name, QStringLiteral("Full SQL"));

        QVERIFY(loadExportPresetsFromJson(QByteArrayLiteral("{bad json")).isEmpty());
    }

    void saveResultDialogSmokeAndFourThemeRefresh() {
        const QueryResult r = makeSampleResult();
        const QString srcSql = QStringLiteral("SELECT * FROM demo_table");
        ui::SaveResultAsTableDialog dlg(DatabaseKind::PostgreSQL,
                                        QStringLiteral("local-pg / app"),
                                        r,
                                        srcSql,
                                        QStringLiteral("public"),
                                        QStringLiteral("snapshot_demo"));
        dlg.setAttribute(Qt::WA_DeleteOnClose, false);
        dlg.show();
        QApplication::processEvents();

        QVERIFY(dlg.currentPlan().valid);
        QVERIFY(dlg.previewSql().contains(QStringLiteral("CREATE TABLE")));
        QVERIFY(dlg.previewSql().contains(QStringLiteral("INSERT INTO")));

        // Verify mode switch to CTAS updates preview
        auto *modeCombo = dlg.findChild<QComboBox *>(QStringLiteral("saveResultModeSelect"));
        QVERIFY(modeCombo != nullptr);
        modeCombo->setCurrentIndex(1);
        QApplication::processEvents();
        QVERIFY(dlg.previewSql().contains(QStringLiteral("AS SELECT * FROM")));

        // Cycle all 4 built-in themes cleanly
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green"),
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            quesail::setCurrentThemeId(themes.at(i));
            ui::applyTheme(&dlg);
            ui::notifyThemeRefreshes();
            QApplication::processEvents();
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));
        dlg.close();
        QApplication::processEvents();
    }
};

QTEST_MAIN(RelationalQuickOpsTest)
#include "relational_quick_ops_test.moc"
