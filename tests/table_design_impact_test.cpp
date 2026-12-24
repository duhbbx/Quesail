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
    void swapCycleChainAndDropReuseAcrossDialects();
    void swapWithDependenciesAndGuardrailImpact();
    void swapWithTypeAndNullabilityChanges();
    void swapColumnsExecutesCleanlyOnSqlite();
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
    execOk(QStringLiteral("CREATE TABLE unrelated_logs (id INTEGER PRIMARY KEY, message TEXT)"));
    execOk(QStringLiteral("CREATE TABLE other_parent (id INTEGER PRIMARY KEY)"));
    execOk(QStringLiteral("CREATE TABLE other_child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES other_parent(id))"));
    execOk(QStringLiteral("CREATE TABLE orders ("
                          "id INTEGER PRIMARY KEY, "
                          "user_id INTEGER REFERENCES users(id), "
                          "buyer_email TEXT REFERENCES users(email))"));
    execOk(QStringLiteral("CREATE VIEW v_user_emails AS SELECT id, email FROM users"));
    execOk(QStringLiteral("CREATE VIEW v_unrelated AS SELECT id, message FROM unrelated_logs"));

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
    QCOMPARE(ext.size(), 2);
    QVERIFY(sawExtFk);
    QVERIFY(sawExtView);
}

void TableDesignImpactTest::swapCycleChainAndDropReuseAcrossDialects() {
    auto makeCol = [](const QString &name, const QString &type, int pk = 0) {
        TableColumn c;
        c.name = c.originalName = name;
        c.type = type;
        c.nullable = (pk == 0);
        c.primaryKey = pk;
        return c;
    };
    auto makeTable = [&](DatabaseKind kind) {
        TableDefinition t;
        t.exists = true;
        t.detailsLoaded = true;
        t.node.object = t.node.name = QStringLiteral("items");
        if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::SQLServer ||
            usesOracleSql(kind)) {
            t.node.schema = (kind == DatabaseKind::SQLServer) ? QStringLiteral("dbo") : QStringLiteral("public");
        } else {
            t.node.database = QStringLiteral("shop");
        }
        t.columns = QVector<TableColumn>{makeCol(QStringLiteral("id"), QStringLiteral("INT"), 1),
                                         makeCol(QStringLiteral("a"), QStringLiteral("VARCHAR(32)")),
                                         makeCol(QStringLiteral("b"), QStringLiteral("VARCHAR(32)")),
                                         makeCol(QStringLiteral("c"), QStringLiteral("VARCHAR(32)"))};
        return t;
    };

    // 1. Two-column swap across dialects (PG, MySQL, Oracle, Dameng, SQL Server, SQLite)
    for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL,
                              DatabaseKind::Oracle, DatabaseKind::Dameng,
                              DatabaseKind::SQLServer, DatabaseKind::SQLite}) {
        ConnectionProfile p;
        p.driver = kind;
        p.database = QStringLiteral("shop");
        const auto before = makeTable(kind);
        auto after = before;
        after.columns[1].name = QStringLiteral("b");
        after.columns[2].name = QStringLiteral("a");
        const auto stmts = tableChangeSql(p, before, after);
        QCOMPARE(stmts.size(), 3);
        QVERIFY2(stmts[0].contains(QStringLiteral("__qs_rn_1")), qPrintable(stmts.join('\n')));
        QVERIFY2(stmts[2].contains(QStringLiteral("__qs_rn_1")), qPrintable(stmts.join('\n')));
        if (kind == DatabaseKind::SQLServer)
            QVERIFY2(stmts[0].contains(QStringLiteral("sp_rename")), qPrintable(stmts.join('\n')));
        if (kind == DatabaseKind::MySQL) {
            QVERIFY2(!stmts[0].contains(QLatin1Char(',')), qPrintable(stmts.join('\n')));
            QVERIFY2(stmts[0].contains(QStringLiteral("CHANGE COLUMN `a` `__qs_rn_1`")), qPrintable(stmts.join('\n')));
            QVERIFY2(stmts[1].contains(QStringLiteral("CHANGE COLUMN `b` `a`")), qPrintable(stmts.join('\n')));
            QVERIFY2(stmts[2].contains(QStringLiteral("CHANGE COLUMN `__qs_rn_1` `b`")), qPrintable(stmts.join('\n')));
        }
    }

    // 2. Temp name collision avoidance when __qs_rn_1 already exists
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        auto before = makeTable(DatabaseKind::PostgreSQL);
        before.columns.push_back(makeCol(QStringLiteral("__qs_rn_1"), QStringLiteral("INT")));
        auto after = before;
        after.columns[1].name = QStringLiteral("b");
        after.columns[2].name = QStringLiteral("a");
        const auto stmts = tableChangeSql(p, before, after);
        QCOMPARE(stmts.size(), 3);
        QVERIFY2(stmts[0].contains(QStringLiteral("__qs_rn_2")), qPrintable(stmts.join('\n')));
    }

    // 3. 3-column cycle a -> b -> c -> a (4 steps)
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        const auto before = makeTable(DatabaseKind::PostgreSQL);
        auto after = before;
        after.columns[1].name = QStringLiteral("b");
        after.columns[2].name = QStringLiteral("c");
        after.columns[3].name = QStringLiteral("a");
        const auto stmts = tableChangeSql(p, before, after);
        QCOMPARE(stmts.size(), 4);
        QVERIFY2(stmts[0].contains(QStringLiteral("__qs_rn_1")), qPrintable(stmts.join('\n')));
        QVERIFY2(stmts[3].contains(QStringLiteral("__qs_rn_1")), qPrintable(stmts.join('\n')));
    }

    // 4. Chain rename a -> b, b -> c (c dropped) -> NO temp column, reverse order
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        const auto before = makeTable(DatabaseKind::PostgreSQL);
        auto after = before;
        after.columns.removeAt(3); // drop c
        after.columns[1].name = QStringLiteral("b");
        after.columns[2].name = QStringLiteral("c");
        const auto stmts = tableChangeSql(p, before, after);
        QVERIFY2(stmts.size() == 3, qPrintable(stmts.join('\n')));
        QVERIFY2(!stmts.join('\n').contains(QStringLiteral("__qs_rn_")), qPrintable(stmts.join('\n')));
        QVERIFY2(stmts[0].contains(QStringLiteral("DROP COLUMN \"c\"")), qPrintable(stmts.join('\n')));
        QVERIFY2(stmts[1].contains(QStringLiteral("RENAME COLUMN \"b\" TO \"c\"")), qPrintable(stmts.join('\n')));
        QVERIFY2(stmts[2].contains(QStringLiteral("RENAME COLUMN \"a\" TO \"b\"")), qPrintable(stmts.join('\n')));
    }

    // 5. Single-DDL engine guardrail (XuguDB) rejects multi-statement swap
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::XuguDb;
        auto before = makeTable(DatabaseKind::XuguDb);
        before.node.schema = QStringLiteral("SYSDBA");
        auto after = before;
        after.columns[1].name = QStringLiteral("b");
        after.columns[2].name = QStringLiteral("a");
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(p, before, after), std::runtime_error);
    }
}

void TableDesignImpactTest::swapWithDependenciesAndGuardrailImpact() {
    auto makeTable = [](DatabaseKind kind) {
        TableDefinition t;
        t.exists = true;
        t.detailsLoaded = true;
        t.node.object = t.node.name = QStringLiteral("nodes");
        if (kind == DatabaseKind::PostgreSQL) {
            t.node.schema = QStringLiteral("public");
        } else {
            t.node.database = QStringLiteral("app");
        }
        TableColumn id;
        id.name = id.originalName = QStringLiteral("id");
        id.type = QStringLiteral("INT");
        id.primaryKey = 1;
        id.nullable = false;

        TableColumn a;
        a.name = a.originalName = QStringLiteral("a");
        a.type = QStringLiteral("INT");
        a.nullable = true;

        TableColumn b;
        b.name = b.originalName = QStringLiteral("b");
        b.type = QStringLiteral("INT");
        b.nullable = true;

        TableColumn diff;
        diff.name = diff.originalName = QStringLiteral("diff_val");
        diff.type = QStringLiteral("INT");
        diff.generatedExpression = QStringLiteral("a - b");

        t.columns = QVector<TableColumn>{id, a, b, diff};

        TableObject idx;
        idx.kind = TableObjectKind::Index;
        idx.name = idx.originalName = QStringLiteral("idx_ab");
        idx.columns = QStringList{QStringLiteral("a"), QStringLiteral("b")};
        idx.expression = QStringLiteral("a, b");
        t.objects.push_back(idx);

        TableObject selfFk;
        selfFk.kind = TableObjectKind::ForeignKey;
        selfFk.name = selfFk.originalName = QStringLiteral("fk_self_ab");
        selfFk.columns = QStringList{QStringLiteral("a")};
        selfFk.referenceSchema = t.node.schema;
        selfFk.referenceTable = t.node.object;
        selfFk.referenceColumns = QStringList{QStringLiteral("b")};
        t.objects.push_back(selfFk);

        TableObject chk;
        chk.kind = TableObjectKind::Check;
        chk.name = chk.originalName = QStringLiteral("chk_ab");
        chk.expression = QStringLiteral("a > b");
        t.objects.push_back(chk);

        TableObject trg;
        trg.kind = TableObjectKind::Trigger;
        trg.name = trg.originalName = QStringLiteral("trg_ab");
        trg.sql = QStringLiteral("CREATE TRIGGER trg_ab BEFORE INSERT ON nodes FOR EACH ROW BEGIN NEW.a := NEW.b; END");
        t.objects.push_back(trg);
        return t;
    };

    // Guardrail warning distinguishes transactional (PG) vs non-transactional (MySQL) DDL
    const auto pgBefore = makeTable(DatabaseKind::PostgreSQL);
    auto pgAfter = pgBefore;
    pgAfter.columns[1].name = QStringLiteral("b");
    pgAfter.columns[2].name = QStringLiteral("a");
    const auto pgReport = analyzeTableColumnChangeImpacts(DatabaseKind::PostgreSQL, pgBefore, pgAfter);
    QVERIFY(!pgReport.impacts.isEmpty());
    QCOMPARE(pgReport.impacts.first().kind, ColumnChangeImpactKind::ColumnRenamePlan);
    QCOMPARE(pgReport.impacts.first().action, ColumnChangeImpactAction::ManualReviewRequired);
    QVERIFY(pgReport.impacts.first().summary.contains(QStringLiteral("回滚")));

    const auto myBefore = makeTable(DatabaseKind::MySQL);
    auto myAfter = myBefore;
    myAfter.columns[1].name = QStringLiteral("b");
    myAfter.columns[2].name = QStringLiteral("a");
    const auto myReport = analyzeTableColumnChangeImpacts(DatabaseKind::MySQL, myBefore, myAfter);
    QCOMPARE(myReport.impacts.first().kind, ColumnChangeImpactKind::ColumnRenamePlan);
    QVERIFY(myReport.impacts.first().summary.contains(QStringLiteral("不支持 DDL 事务")));

    // Syncing swaps references cleanly without clobbering
    const auto synced = applyTableColumnImpactSync(DatabaseKind::PostgreSQL, pgBefore, pgAfter, true, true);
    QCOMPARE(synced.columns[3].generatedExpression, QStringLiteral("b - a"));
    QCOMPARE(synced.objects[0].columns, (QStringList{QStringLiteral("b"), QStringLiteral("a")}));
    QCOMPARE(synced.objects[1].columns, QStringList{QStringLiteral("b")});
    QCOMPARE(synced.objects[1].referenceColumns, QStringList{QStringLiteral("a")});
    QCOMPARE(synced.objects[2].expression, QStringLiteral("b > a"));
    QVERIFY(synced.objects[3].sql.contains(QStringLiteral("NEW.b := NEW.a")));

    // Generated DDL drops dependent objects -> runs 3-step swap -> recreates objects
    ConnectionProfile pgProfile;
    pgProfile.driver = DatabaseKind::PostgreSQL;
    auto ddlNoGen = synced;
    ddlNoGen.columns[3].generatedExpression.clear();
    auto beforeNoGen = pgBefore;
    beforeNoGen.columns[3].generatedExpression.clear();
    const auto stmts = tableChangeSql(pgProfile, beforeNoGen, ddlNoGen);
    const QString joined = stmts.join('\n');
    const int dropFk = joined.indexOf(QStringLiteral("DROP CONSTRAINT \"fk_self_ab\""));
    const int tmpRename = joined.indexOf(QStringLiteral("__qs_rn_1"));
    const int addFk = joined.indexOf(QStringLiteral("ADD CONSTRAINT \"fk_self_ab\""));
    QVERIFY2(dropFk >= 0 && tmpRename > dropFk && addFk > tmpRename, qPrintable(joined));
}

void TableDesignImpactTest::swapWithTypeAndNullabilityChanges() {
    auto makeTable = [](DatabaseKind kind) {
        TableDefinition t;
        t.exists = true;
        t.detailsLoaded = true;
        t.node.object = t.node.name = QStringLiteral("metrics");
        if (kind == DatabaseKind::PostgreSQL) {
            t.node.schema = QStringLiteral("public");
        } else {
            t.node.database = QStringLiteral("shop");
        }
        TableColumn id;
        id.name = id.originalName = QStringLiteral("id");
        id.type = QStringLiteral("INT");
        id.primaryKey = 1;
        id.nullable = false;

        TableColumn a;
        a.name = a.originalName = QStringLiteral("a");
        a.type = QStringLiteral("INT");
        a.nullable = true;

        TableColumn b;
        b.name = b.originalName = QStringLiteral("b");
        b.type = QStringLiteral("VARCHAR(32)");
        b.nullable = false;

        t.columns = QVector<TableColumn>{id, a, b};
        return t;
    };

    // 1. PostgreSQL: all 3 RENAME COLUMN statements run before TYPE / SET|DROP NOT NULL alters.
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        const auto before = makeTable(DatabaseKind::PostgreSQL);
        auto after = before;
        after.columns[1].name = QStringLiteral("b");
        after.columns[1].type = QStringLiteral("BIGINT");
        after.columns[1].nullable = false;
        after.columns[2].name = QStringLiteral("a");
        after.columns[2].type = QStringLiteral("VARCHAR(64)");
        after.columns[2].nullable = true;

        const auto stmts = tableChangeSql(p, before, after);
        const QString joined = stmts.join(QLatin1Char('\n'));
        QVERIFY2(stmts.size() == 7, qPrintable(joined));
        QVERIFY2(stmts[0].contains(QStringLiteral("RENAME COLUMN \"a\" TO \"__qs_rn_1\"")), qPrintable(joined));
        QVERIFY2(stmts[1].contains(QStringLiteral("RENAME COLUMN \"b\" TO \"a\"")), qPrintable(joined));
        QVERIFY2(stmts[2].contains(QStringLiteral("RENAME COLUMN \"__qs_rn_1\" TO \"b\"")), qPrintable(joined));
        QVERIFY2(joined.indexOf(QStringLiteral("ALTER COLUMN \"b\" TYPE BIGINT")) > joined.indexOf(stmts[2]), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("ALTER COLUMN \"b\" SET NOT NULL")), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("ALTER COLUMN \"a\" TYPE VARCHAR(64)")), qPrintable(joined));
        QVERIFY2(joined.contains(QStringLiteral("ALTER COLUMN \"a\" DROP NOT NULL")), qPrintable(joined));
    }

    // 2. MySQL: all 3 Phase 2 swap steps keep ORIGINAL definitions (pure metadata renames),
    // and type / nullability edits move into Phase 3 MODIFY COLUMN on final names.
    {
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = QStringLiteral("shop");
        const auto before = makeTable(DatabaseKind::MySQL);
        auto after = before;
        after.columns[1].name = QStringLiteral("b");
        after.columns[1].type = QStringLiteral("BIGINT");
        after.columns[1].nullable = false;
        after.columns[2].name = QStringLiteral("a");
        after.columns[2].type = QStringLiteral("VARCHAR(64)");
        after.columns[2].nullable = true;

        const auto stmts = tableChangeSql(p, before, after);
        const QString joined = stmts.join(QLatin1Char('\n'));
        QCOMPARE(stmts.size(), 4);
        QVERIFY2(stmts[0].contains(QStringLiteral("CHANGE COLUMN `a` `__qs_rn_1` INT NULL")), qPrintable(joined));
        QVERIFY2(stmts[1].contains(QStringLiteral("CHANGE COLUMN `b` `a` VARCHAR(32) NOT NULL")), qPrintable(joined));
        QVERIFY2(stmts[2].contains(QStringLiteral("CHANGE COLUMN `__qs_rn_1` `b` INT NULL")), qPrintable(joined));
        QVERIFY2(!stmts[3].contains(QStringLiteral("__qs_rn_1")), qPrintable(joined));
        QVERIFY2(stmts[3].contains(QStringLiteral("MODIFY COLUMN `b` BIGINT NOT NULL")), qPrintable(joined));
        QVERIFY2(stmts[3].contains(QStringLiteral("MODIFY COLUMN `a` VARCHAR(64) NULL")), qPrintable(joined));
    }
}

void TableDesignImpactTest::swapColumnsExecutesCleanlyOnSqlite() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = dir.path() + QStringLiteral("/swap_test.sqlite");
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
    execOk(QStringLiteral("CREATE TABLE pairs (id INTEGER PRIMARY KEY, a TEXT, b TEXT)"));
    execOk(QStringLiteral("CREATE INDEX idx_pairs_a ON pairs(a)"));
    execOk(QStringLiteral("INSERT INTO pairs (id, a, b) VALUES (1, 'alpha', 'beta')"));

    CatalogNode node;
    node.object = node.name = QStringLiteral("pairs");
    const auto before = readTableDefinition(*db, profile, node, cancel);
    QVERIFY(before.exists);
    auto after = before;
    for (auto &col : after.columns) {
        if (col.originalName == QStringLiteral("a")) col.name = QStringLiteral("b");
        else if (col.originalName == QStringLiteral("b")) col.name = QStringLiteral("a");
    }
    const auto synced = applyTableColumnImpactSync(DatabaseKind::SQLite, before, after, true, true);
    const auto stmts = tableChangeSql(profile, before, synced);
    for (const auto &sql : stmts) {
        execOk(sql);
    }

    const auto verify = db->execute(QStringLiteral("SELECT a, b FROM pairs WHERE id = 1"), {}, cancel);
    QVERIFY2(verify.error.isEmpty(), qPrintable(verify.error));
    QCOMPARE(verify.rows.size(), 1);
    QCOMPARE(verify.rows[0][0].toString(), QStringLiteral("beta"));
    QCOMPARE(verify.rows[0][1].toString(), QStringLiteral("alpha"));
}

QTEST_MAIN(TableDesignImpactTest)
#include "table_design_impact_test.moc"
