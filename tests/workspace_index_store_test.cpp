#include "quesail/database.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/workspace_index_store.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

using namespace quesail;
namespace sc = quesail::sql::compiler;

class WorkspaceIndexStoreTest final : public QObject {
  Q_OBJECT
private slots:
  void sqlitePersistenceAndUnifiedImpactGraph() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString scriptDir = tmp.filePath(QStringLiteral("scripts"));
    QVERIFY(QDir().mkpath(scriptDir));
    const QString scriptPath = QDir(scriptDir).filePath(QStringLiteral("report.sql"));
    {
      QFile f(scriptPath);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("SELECT o.total_amt FROM orders o WHERE o.total_amt > 10;\n");
    }

    auto meta = std::make_shared<MetadataSnapshot>();
    meta->profileId = QStringLiteral("prof1");
    meta->database = QStringLiteral("app");
    meta->schema = QStringLiteral("public");
    meta->driver = DatabaseKind::PostgreSQL;

    MetadataObject viewObj;
    viewObj.kind = QStringLiteral("view");
    viewObj.database = QStringLiteral("app");
    viewObj.schema = QStringLiteral("public");
    viewObj.name = QStringLiteral("v_orders");
    viewObj.definition = QStringLiteral(
        "CREATE VIEW v_orders AS SELECT o.id, o.total_amt FROM orders o;");
    meta->objects.push_back(viewObj);

    MetadataObject procObj;
    procObj.kind = QStringLiteral("procedure");
    procObj.database = QStringLiteral("app");
    procObj.schema = QStringLiteral("public");
    procObj.name = QStringLiteral("sp_recalc");
    procObj.definition = QStringLiteral(
        "CREATE PROCEDURE sp_recalc() LANGUAGE plpgsql AS $$ BEGIN UPDATE orders SET total_amt = 0; END; $$;");
    meta->objects.push_back(procObj);

    MetadataObject trgObj;
    trgObj.kind = QStringLiteral("trigger");
    trgObj.database = QStringLiteral("app");
    trgObj.schema = QStringLiteral("public");
    trgObj.name = QStringLiteral("trg_orders_audit");
    trgObj.definition = QStringLiteral(
        "CREATE TRIGGER trg_orders_audit AFTER INSERT ON orders FOR EACH ROW EXECUTE FUNCTION fn_audit();");
    meta->objects.push_back(trgObj);

    sc::SqlWorkspaceStubIndex idx;
    const auto scanStats = idx.scanDirectory(scriptDir.toStdString(), sc::Dialect::PostgreSQL);
    QCOMPARE(scanStats.scannedFiles, std::size_t(1));
    const int ingested = ingestMetadataObjectsIntoWorkspaceIndex(
        idx, meta, sc::Dialect::PostgreSQL, QStringLiteral("prof1"));
    QCOMPARE(ingested, 3);
    QVERIFY(idx.upsertDocument("tab://active", sc::WorkspaceDocKind::QueryTab,
                               sc::Dialect::PostgreSQL,
                               "SELECT o.total_amt FROM orders o;"));

    const QString dbPath = WorkspaceIndexSqliteStore::defaultPath(
        tmp.path(), QStringLiteral("prof1|app"));
    WorkspaceIndexSqliteStore store(dbPath);
    QString err;
    QVERIFY2(store.save(idx, &err), qPrintable(err));
    QVERIFY(QFileInfo::exists(dbPath));

    // Incremental re-save should remain valid.
    QVERIFY2(store.save(idx, &err), qPrintable(err));

    // Indexed direct SQLite query for table `orders`
    const auto dbTableHits = store.queryReferences(QStringLiteral("orders"));
    QVERIFY(dbTableHits.size() >= 4);

    // Cold reload into a fresh index
    sc::SqlWorkspaceStubIndex reloaded;
    QVERIFY2(store.load(reloaded, &err), qPrintable(err));
    QCOMPARE(reloaded.documentCount(), std::size_t(5));

    const auto impact = reloaded.analyzeImpact("orders");
    bool sawView = false, sawRoutine = false, sawTrigger = false, sawScript = false, sawTab = false;
    for (const auto &h : impact.hits) {
      if (h.docKind == sc::WorkspaceDocKind::DatabaseView) sawView = true;
      if (h.docKind == sc::WorkspaceDocKind::DatabaseRoutine) sawRoutine = true;
      if (h.docKind == sc::WorkspaceDocKind::DatabaseTrigger) sawTrigger = true;
      if (h.docKind == sc::WorkspaceDocKind::ScriptFile) sawScript = true;
      if (h.docKind == sc::WorkspaceDocKind::QueryTab) sawTab = true;
    }
    QVERIFY(sawView);
    QVERIFY(sawRoutine);
    QVERIFY(sawTrigger);
    QVERIFY(sawScript);
    QVERIFY(sawTab);

    const auto colRename = reloaded.computeWorkspaceColumnRename("orders", "total_amt", "net_amt");
    QVERIFY(colRename.ok);
    QVERIFY(!colRename.hasConflicts());
    QVERIFY(colRename.totalReplacements >= 3);
  }

  void liveExplainCalibrationReadOnlySafetyOnSqlite() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString sqlitePath = tmp.filePath(QStringLiteral("calib.sqlite"));

    ConnectionProfile profile;
    profile.id = QStringLiteral("tmp-sqlite");
    profile.name = QStringLiteral("Tmp SQLite");
    profile.driver = DatabaseKind::SQLite;
    profile.database = sqlitePath;
    {
      QFile placeholder(sqlitePath);
      QVERIFY(placeholder.open(QIODevice::WriteOnly));
      placeholder.close();
    }

    {
      auto db = connectDatabase(profile);
      QVERIFY(db->execute("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT);", {}, cancellation()).error.isEmpty());
      QVERIFY(db->execute("INSERT INTO items (id, name) VALUES (1, 'alpha'), (2, 'beta');", {}, cancellation()).error.isEmpty());
    }

    // 1. Read-only SELECT returns a valid execution plan.
    LiveExplainRequest selReq;
    selReq.profile = profile;
    selReq.sql = QStringLiteral("SELECT id, name FROM items WHERE id = 1");
    selReq.analyze = true;
    const auto selResp = runLiveExplainForCalibration(selReq, cancellation());
    QVERIFY2(selResp.ok, qPrintable(selResp.error));
    QVERIFY(!selResp.planText.trimmed().isEmpty());

    // 2. DML (DELETE) must NEVER execute or mutate rows even when analyze == true!
    LiveExplainRequest delReq;
    delReq.profile = profile;
    delReq.sql = QStringLiteral("DELETE FROM items WHERE id = 1");
    delReq.analyze = true;
    const auto delResp = runLiveExplainForCalibration(delReq, cancellation());
    QVERIFY2(delResp.ok, qPrintable(delResp.error));
    QVERIFY(!delResp.usedAnalyze);

    auto db = connectDatabase(profile);
    const auto countRes = db->execute("SELECT COUNT(*) FROM items;", {}, cancellation());
    QVERIFY(countRes.error.isEmpty());
    QCOMPARE(countRes.rows.size(), 1);
    QCOMPARE(countRes.rows.first().first().toInt(), 2);
  }
};

QTEST_MAIN(WorkspaceIndexStoreTest)
#include "workspace_index_store_test.moc"
