#include "quesail/table_design_impact.hpp"
#include "quesail/database_sql.hpp"
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

using namespace quesail;

TableDefinition makeBaseUsersTable(DatabaseKind driver, const QString &schema = QStringLiteral("public")) {
    TableDefinition def;
    def.exists = true;
    def.detailsLoaded = true;
    def.rawSql = QStringLiteral("CREATE TABLE users (id INT PRIMARY KEY, email VARCHAR(120) NOT NULL, manager_id INT)");
    def.node.database = QStringLiteral("app_db");
    def.node.schema = schema;
    def.node.object = QStringLiteral("users");
    def.node.name = QStringLiteral("users");

    TableColumn id;
    id.originalName = QStringLiteral("id");
    id.name = QStringLiteral("id");
    id.type = driver == DatabaseKind::Dameng || driver == DatabaseKind::Oracle
                  ? QStringLiteral("NUMBER(10)")
                  : QStringLiteral("INT");
    id.nullable = false;
    id.primaryKey = 1;

    TableColumn email;
    email.originalName = QStringLiteral("email");
    email.name = QStringLiteral("email");
    email.type = QStringLiteral("VARCHAR(120)");
    email.nullable = false;

    TableColumn managerId;
    managerId.originalName = QStringLiteral("manager_id");
    managerId.name = QStringLiteral("manager_id");
    managerId.type = id.type;
    managerId.nullable = true;

    TableColumn domainCopy;
    domainCopy.originalName = QStringLiteral("email_len");
    domainCopy.name = QStringLiteral("email_len");
    domainCopy.type = id.type;
    domainCopy.generatedExpression = QStringLiteral("LENGTH(email)");
    domainCopy.generation = QStringLiteral("STORED");

    def.columns = {id, email, managerId, domainCopy};

    TableObject singleIdx;
    singleIdx.kind = TableObjectKind::Index;
    singleIdx.originalName = QStringLiteral("idx_users_email");
    singleIdx.name = QStringLiteral("idx_users_email");
    singleIdx.columns = {QStringLiteral("email")};
    singleIdx.expression = QStringLiteral("email");
    singleIdx.unique = true;
    singleIdx.includedColumns = {QStringLiteral("email"), QStringLiteral("id")};
    singleIdx.predicate = QStringLiteral("email IS NOT NULL");

    TableObject compIdx;
    compIdx.kind = TableObjectKind::Index;
    compIdx.originalName = QStringLiteral("idx_users_mgr_email");
    compIdx.name = QStringLiteral("idx_users_mgr_email");
    compIdx.columns = {QStringLiteral("manager_id"), QStringLiteral("email")};
    compIdx.expression = QStringLiteral("manager_id, email");

    TableObject funcIdx;
    funcIdx.kind = TableObjectKind::Index;
    funcIdx.originalName = QStringLiteral("idx_users_lower_email");
    funcIdx.name = QStringLiteral("idx_users_lower_email");
    funcIdx.expression = QStringLiteral("LOWER(email)");

    TableObject selfFk;
    selfFk.kind = TableObjectKind::ForeignKey;
    selfFk.originalName = QStringLiteral("fk_users_manager");
    selfFk.name = QStringLiteral("fk_users_manager");
    selfFk.columns = {QStringLiteral("manager_id")};
    selfFk.referenceSchema = schema;
    selfFk.referenceTable = QStringLiteral("users");
    selfFk.referenceColumns = {QStringLiteral("id")};
    selfFk.constraint = true;

    TableObject chk;
    chk.kind = TableObjectKind::Check;
    chk.originalName = QStringLiteral("chk_users_email");
    chk.name = QStringLiteral("chk_users_email");
    chk.expression = QStringLiteral("email <> 'email' /* email comment */");
    chk.constraint = true;

    TableObject trg;
    trg.kind = TableObjectKind::Trigger;
    trg.originalName = QStringLiteral("trg_users_email");
    trg.name = QStringLiteral("trg_users_email");
    trg.sql = QStringLiteral("CREATE TRIGGER trg_users_email BEFORE UPDATE ON users FOR EACH ROW\n"
                             "BEGIN\n  SET NEW.email = LOWER(OLD.email);\nEND");

    def.objects = {singleIdx, compIdx, funcIdx, selfFk, chk, trg};
    return def;
}

} // namespace

class TableDesignImpactTest final : public QObject {
    Q_OBJECT
private slots:
    void renameColumnSyncsIndexesChecksTriggersAndGeneratedColumns();
    void dropColumnDropsDependentObjectsAndFlagsManualReview();
    void syncedDdlOrderingAcrossDialects();
    void queryExternalSqliteDependents();
};

void TableDesignImpactTest::renameColumnSyncsIndexesChecksTriggersAndGeneratedColumns() {
    const TableDefinition before = makeBaseUsersTable(DatabaseKind::PostgreSQL);
    TableDefinition after = before;
    after.columns[1].name = QStringLiteral("work_email"); // email -> work_email

    const auto report = analyzeTableColumnChangeImpacts(DatabaseKind::PostgreSQL, before, after);
    QVERIFY(!report.isEmpty());
    QVERIFY(report.hasAutoSyncItems());
    QVERIFY(!report.hasDestructiveChanges());

    bool sawIdx = false, sawFuncIdx = false, sawChk = false, sawTrg = false, sawGen = false;
    for (const auto &imp : report.impacts) {
        if (imp.objectName == QStringLiteral("idx_users_email")) sawIdx = true;
        if (imp.objectName == QStringLiteral("idx_users_lower_email")) sawFuncIdx = true;
        if (imp.objectName == QStringLiteral("chk_users_email")) {
            sawChk = true;
            QVERIFY(imp.afterSnippet.contains(QStringLiteral("work_email <> 'email'")));
            QVERIFY(imp.afterSnippet.contains(QStringLiteral("/* email comment */")));
        }
        if (imp.objectName == QStringLiteral("trg_users_email")) {
            sawTrg = true;
            QCOMPARE(imp.action, ColumnChangeImpactAction::AutoUpdateExpression);
        }
        if (imp.objectName == QStringLiteral("email_len")) sawGen = true;
    }
    QVERIFY(sawIdx && sawFuncIdx && sawChk && sawTrg && sawGen);

    const TableDefinition synced =
        applyTableColumnImpactSync(DatabaseKind::PostgreSQL, before, after, true, true);
    QCOMPARE(synced.columns[3].generatedExpression, QStringLiteral("LENGTH(work_email)"));
    QCOMPARE(synced.objects[0].columns, QStringList{QStringLiteral("work_email")});
    QCOMPARE(synced.objects[0].includedColumns,
             (QStringList{QStringLiteral("work_email"), QStringLiteral("id")}));
    QCOMPARE(synced.objects[0].predicate, QStringLiteral("work_email IS NOT NULL"));
    QCOMPARE(synced.objects[1].columns,
             (QStringList{QStringLiteral("manager_id"), QStringLiteral("work_email")}));
    QCOMPARE(synced.objects[1].expression, QStringLiteral("manager_id, work_email"));
    QCOMPARE(synced.objects[2].expression, QStringLiteral("LOWER(work_email)"));
    QCOMPARE(synced.objects[4].expression,
             QStringLiteral("work_email <> 'email' /* email comment */"));
    QVERIFY(synced.objects[5].sql.contains(QStringLiteral("NEW.work_email")));
    QVERIFY(synced.objects[5].sql.contains(QStringLiteral("OLD.work_email")));
}

void TableDesignImpactTest::dropColumnDropsDependentObjectsAndFlagsManualReview() {
    const TableDefinition before = makeBaseUsersTable(DatabaseKind::PostgreSQL);
    TableDefinition after = before;
    after.columns.removeAt(1); // drop email

    const auto report = analyzeTableColumnChangeImpacts(DatabaseKind::PostgreSQL, before, after);
    QVERIFY(report.hasDestructiveChanges());
    QVERIFY(report.hasManualReviewItems());

    auto findImpact = [&](const QString &objName) -> const ColumnChangeImpact * {
        for (const auto &imp : report.impacts) {
            if (imp.objectName == objName) return &imp;
        }
        return nullptr;
    };

    const auto *idxSingle = findImpact(QStringLiteral("idx_users_email"));
    const auto *idxComp = findImpact(QStringLiteral("idx_users_mgr_email"));
    const auto *idxFunc = findImpact(QStringLiteral("idx_users_lower_email"));
    const auto *chk = findImpact(QStringLiteral("chk_users_email"));
    const auto *trg = findImpact(QStringLiteral("trg_users_email"));
    const auto *gen = findImpact(QStringLiteral("email_len"));

    QVERIFY(idxSingle && idxSingle->action == ColumnChangeImpactAction::AutoDropObject);
    QVERIFY(idxComp && idxComp->action == ColumnChangeImpactAction::AutoUpdateColumn);
    QVERIFY(idxFunc && idxFunc->action == ColumnChangeImpactAction::AutoDropObject);
    QVERIFY(chk && chk->action == ColumnChangeImpactAction::AutoDropObject);
    QVERIFY(trg && trg->action == ColumnChangeImpactAction::ManualReviewRequired);
    QVERIFY(gen && gen->action == ColumnChangeImpactAction::ManualReviewRequired);

    const TableDefinition synced =
        applyTableColumnImpactSync(DatabaseKind::PostgreSQL, before, after, true, true);
    QStringList remainingNames;
    for (const auto &o : synced.objects) remainingNames << o.name;
    QVERIFY(!remainingNames.contains(QStringLiteral("idx_users_email")));
    QVERIFY(!remainingNames.contains(QStringLiteral("idx_users_lower_email")));
    QVERIFY(!remainingNames.contains(QStringLiteral("chk_users_email")));
    QVERIFY(remainingNames.contains(QStringLiteral("idx_users_mgr_email")));
    QVERIFY(remainingNames.contains(QStringLiteral("fk_users_manager")));
    QVERIFY(remainingNames.contains(QStringLiteral("trg_users_email")));
    for (const auto &o : synced.objects) {
        if (o.name == QStringLiteral("idx_users_mgr_email")) {
            QCOMPARE(o.columns, QStringList{QStringLiteral("manager_id")});
            QCOMPARE(o.expression, QStringLiteral("manager_id"));
        }
    }
}

void TableDesignImpactTest::syncedDdlOrderingAcrossDialects() {
    struct DialectCase {
        DatabaseKind kind;
        QString schema;
    };
    const QVector<DialectCase> cases = {
        {DatabaseKind::PostgreSQL, QStringLiteral("public")},
        {DatabaseKind::MySQL, QStringLiteral("app_db")},
        {DatabaseKind::Oracle, QStringLiteral("APP_USER")},
        {DatabaseKind::Dameng, QStringLiteral("APP_USER")},
        {DatabaseKind::SQLServer, QStringLiteral("dbo")},
        {DatabaseKind::SQLite, QString{}}};

    for (const auto &tc : cases) {
        ConnectionProfile profile;
        profile.driver = tc.kind;
        profile.database = QStringLiteral("app_db");

        TableDefinition before = makeBaseUsersTable(tc.kind, tc.schema);
        // Keep objects simple so every dialect generates clean drop + alter + create DDL.
        before.columns.removeLast(); // remove generated column for uniform dialect ALTER test
        before.objects.removeAt(2);  // remove expression index
        before.objects.removeLast(); // remove dialect-specific trigger syntax from core DDL gen
        before.objects[0].includedColumns.clear();
        before.objects[0].predicate.clear();
        before.objects[3].expression = QStringLiteral("email <> 'email'"); // CHECK DDL forbids comments

        TableDefinition after = before;
        if (tc.kind == DatabaseKind::SQLite) {
            after.columns.removeAt(1); // drop email triggers SQLite table rebuild + object sync
            const TableDefinition synced =
                applyTableColumnImpactSync(tc.kind, before, after, true, true);
            const QStringList stmts = tableChangeSql(profile, before, synced);
            QVERIFY2(!stmts.isEmpty(), qPrintable(databaseKindKey(tc.kind)));
            const QString joined = stmts.join(QLatin1String("\n"));
            QVERIFY(!joined.contains(QStringLiteral("idx_users_email")));
            QVERIFY(!joined.contains(QStringLiteral("chk_users_email")));
            QVERIFY(joined.contains(QStringLiteral("idx_users_mgr_email")));
            continue;
        }
        after.columns[1].name = QStringLiteral("work_email");
        const TableDefinition synced =
            applyTableColumnImpactSync(tc.kind, before, after, true, true);

        const QStringList stmts = tableChangeSql(profile, before, synced);
        QVERIFY2(!stmts.isEmpty(), qPrintable(databaseKindKey(tc.kind)));

        const QString joined = stmts.join(QStringLiteral("\n;\n"));
        const int alterColPos = [&]() {
            for (const auto &kw : {QStringLiteral("RENAME COLUMN"), QStringLiteral("CHANGE COLUMN"),
                                    QStringLiteral("sp_rename")}) {
                const int p = joined.indexOf(kw, 0, Qt::CaseInsensitive);
                if (p >= 0) return p;
            }
            return -1;
        }();
        QVERIFY2(alterColPos >= 0, qPrintable(joined));

        for (const auto &dropKw :
             {QStringLiteral("DROP CONSTRAINT"), QStringLiteral("DROP CHECK"), QStringLiteral("DROP INDEX")}) {
            const int p = joined.indexOf(dropKw, 0, Qt::CaseInsensitive);
            if (p >= 0) QVERIFY2(p < alterColPos, qPrintable(joined));
        }

        const int createIdxPos = [&]() {
            for (const auto &kw :
                 {QStringLiteral("CREATE UNIQUE INDEX"), QStringLiteral("ADD UNIQUE INDEX")}) {
                const int p = joined.lastIndexOf(kw, -1, Qt::CaseInsensitive);
                if (p >= 0) return p;
            }
            return -1;
        }();
        const int addChkPos = joined.lastIndexOf(QStringLiteral("ADD CONSTRAINT"), -1, Qt::CaseInsensitive);
        QVERIFY2(createIdxPos > alterColPos, qPrintable(joined));
        if (addChkPos >= 0) {
            QVERIFY2(addChkPos > alterColPos, qPrintable(joined));
            QVERIFY2(createIdxPos < addChkPos, qPrintable(joined));
        }
    }
}

void TableDesignImpactTest::queryExternalSqliteDependents() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = dir.path() + QStringLiteral("/impact_test.sqlite");
    {
        QFile touchFile(profile.database);
        QVERIFY(touchFile.open(QIODevice::WriteOnly));
    }

    const auto cancel = cancellation();
    auto db = connectDatabase(profile);
    QVERIFY(db);

    const auto execOk = [&](const QString &sql) {
        const auto res = db->execute(sql, {}, cancel);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
    };
    execOk(QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT NOT NULL UNIQUE)"));
    execOk(QStringLiteral("CREATE TABLE orders ("
                          "id INTEGER PRIMARY KEY, "
                          "user_id INTEGER REFERENCES users(id), "
                          "buyer_email TEXT REFERENCES users(email))"));
    execOk(QStringLiteral("CREATE VIEW v_user_emails AS SELECT id, email FROM users"));

    CatalogNode tableNode;
    tableNode.object = QStringLiteral("users");
    tableNode.name = QStringLiteral("users");

    const QVector<QPair<QString, QString>> changes = {{QStringLiteral("email"), QString{}}};
    const auto ext = queryExternalColumnDependents(*db, profile, tableNode, changes, cancel);

    bool sawExtFk = false;
    bool sawExtView = false;
    for (const auto &imp : ext) {
        if (imp.kind == ColumnChangeImpactKind::ExternalForeignKey &&
            imp.ownerTable == QStringLiteral("orders") &&
            imp.oldColumn == QStringLiteral("email")) {
            sawExtFk = true;
        }
        if (imp.kind == ColumnChangeImpactKind::ExternalView &&
            imp.ownerTable == QStringLiteral("v_user_emails") &&
            imp.oldColumn == QStringLiteral("email")) {
            sawExtView = true;
        }
    }
    QVERIFY(sawExtFk);
    QVERIFY(sawExtView);
}

QTEST_MAIN(TableDesignImpactTest)
#include "table_design_impact_test.moc"
