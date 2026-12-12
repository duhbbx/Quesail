#include "quesail/schema_compare.hpp"
#include "quesail/database.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

namespace {

quesail::ConnectionProfile sqliteFixture(const QString &path) {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::SQLite;
    p.database = path;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());
    return p;
}

void execSql(quesail::Database &db, const QString &sql) {
    const auto res = db.executeDefinition(sql, {}, quesail::cancellation());
    if (!res.error.isEmpty())
        throw std::runtime_error((res.error + QStringLiteral("\n") + sql).toStdString());
}

quesail::TableDefinition makeTable(const QString &name, const QList<QPair<QString, QString>> &cols) {
    quesail::TableDefinition tbl;
    tbl.node.kind = QStringLiteral("table");
    tbl.node.name = tbl.node.object = name;
    tbl.node.schema = QStringLiteral("main");
    tbl.exists = true;
    tbl.detailsLoaded = true;
    for (int i = 0; i < cols.size(); ++i) {
        quesail::TableColumn c;
        c.name = c.originalName = cols[i].first;
        c.type = cols[i].second;
        if (i == 0) {
            c.primaryKey = 1;
            c.nullable = false;
        }
        tbl.columns.push_back(c);
    }
    return tbl;
}

int findStatementIndex(const QStringList &statements, const QString &needle) {
    for (int i = 0; i < statements.size(); ++i) {
        if (statements[i].contains(needle, Qt::CaseInsensitive))
            return i;
    }
    return -1;
}

} // namespace

class SchemaCompareTest : public QObject {
    Q_OBJECT

private slots:
    void endToEndSqliteCompareGenerateApplyAndRecompare() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto source = sqliteFixture(dir.filePath(QStringLiteral("source.sqlite")));
        const auto target = sqliteFixture(dir.filePath(QStringLiteral("target.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(source);
            execSql(*srcDb, QStringLiteral("CREATE TABLE parent_orgs (id INTEGER PRIMARY KEY, org_name TEXT NOT NULL)"));
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE child_members ("
                "id INTEGER PRIMARY KEY, "
                "org_id INTEGER NOT NULL, "
                "member_name TEXT NOT NULL, "
                "CONSTRAINT fk_member_org FOREIGN KEY (org_id) REFERENCES parent_orgs(id) ON DELETE CASCADE)"));
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT NOT NULL, qty INTEGER NOT NULL DEFAULT 0, note TEXT)"));
            execSql(*srcDb, QStringLiteral("CREATE INDEX idx_items_title ON items(title)"));
            execSql(*srcDb, QStringLiteral("CREATE TABLE same_tbl (id INTEGER PRIMARY KEY, code TEXT)"));
            execSql(*srcDb, QStringLiteral("CREATE VIEW active_items AS SELECT id, title FROM items"));
        }

        {
            auto dstDb = quesail::connectDatabase(target);
            execSql(*dstDb, QStringLiteral("CREATE TABLE obsolete_tbl (id INTEGER PRIMARY KEY, old_val TEXT)"));
            execSql(*dstDb, QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, title TEXT NOT NULL, qty TEXT)"));
            execSql(*dstDb, QStringLiteral("CREATE TABLE same_tbl (id INTEGER PRIMARY KEY, code TEXT)"));
        }

        const auto result = quesail::compareSchemas(source, QStringLiteral("main"), target, QStringLiteral("main"));
        QVERIFY(!result.cancelled);
        QCOMPARE(result.onlyInSourceCount, 3);
        QCOMPARE(result.onlyInTargetCount, 1);
        QCOMPARE(result.modifiedCount, 1);
        QCOMPARE(result.identicalCount, 1);

        QStringList selected;
        for (const auto &diff : result.diffs) {
            if (diff.kind != quesail::SchemaDiffKind::Identical)
                selected.append(diff.objectName);
        }

        const QStringList statements = quesail::generateSchemaSyncSql(target, result, selected, false);
        QVERIFY(!statements.isEmpty());

        const int parentIdx = findStatementIndex(statements, QStringLiteral("CREATE TABLE \"main\".\"parent_orgs\""));
        const int childIdx = findStatementIndex(statements, QStringLiteral("CREATE TABLE \"main\".\"child_members\""));
        QVERIFY(parentIdx >= 0);
        QVERIFY(childIdx >= 0);
        QVERIFY(parentIdx < childIdx);

        QVERIFY(findStatementIndex(statements, QStringLiteral("DROP TABLE \"main\".\"obsolete_tbl\"")) >= 0);
        QVERIFY(findStatementIndex(statements, QStringLiteral("CREATE VIEW \"main\".\"active_items\"")) >= 0);
        QVERIFY(findStatementIndex(statements, QStringLiteral("idx_items_title")) >= 0);

        const auto applied = quesail::applySchemaSyncSql(target, statements);
        QVERIFY2(applied.error.isEmpty(), qPrintable(applied.error));
        QVERIFY(!applied.cancelled);
        QCOMPARE(applied.appliedStatements, statements.size());

        const auto after = quesail::compareSchemas(source, QStringLiteral("main"), target, QStringLiteral("main"));
        QVERIFY(!after.cancelled);
        QCOMPARE(after.onlyInSourceCount, 0);
        QCOMPARE(after.onlyInTargetCount, 0);
        QCOMPARE(after.modifiedCount, 0);
        QCOMPARE(after.identicalCount, 5);
    }

    void topologicalOrderHandlesCreatesAndReverseDrops() {
        quesail::er::Project source;
        source.driver = quesail::DatabaseKind::SQLite;
        source.schema = QStringLiteral("main");

        auto grandParent = makeTable(QStringLiteral("a_grandparent"), {{QStringLiteral("id"), QStringLiteral("INTEGER")}});
        auto parent = makeTable(QStringLiteral("z_parent"), {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                            {QStringLiteral("gp_id"), QStringLiteral("INTEGER")}});
        quesail::TableObject fkParent;
        fkParent.kind = quesail::TableObjectKind::ForeignKey;
        fkParent.name = fkParent.originalName = QStringLiteral("fk_gp");
        fkParent.columns = {QStringLiteral("gp_id")};
        fkParent.referenceTable = QStringLiteral("a_grandparent");
        fkParent.referenceColumns = {QStringLiteral("id")};
        parent.objects.push_back(fkParent);

        auto child = makeTable(QStringLiteral("b_child"), {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                           {QStringLiteral("p_id"), QStringLiteral("INTEGER")}});
        quesail::TableObject fkChild;
        fkChild.kind = quesail::TableObjectKind::ForeignKey;
        fkChild.name = fkChild.originalName = QStringLiteral("fk_p");
        fkChild.columns = {QStringLiteral("p_id")};
        fkChild.referenceTable = QStringLiteral("z_parent");
        fkChild.referenceColumns = {QStringLiteral("id")};
        child.objects.push_back(fkChild);

        // Add in reverse alphabetical / child-first order to ensure topological sort drives ordering.
        source.add(child, true);
        source.add(parent, true);
        source.add(grandParent, true);

        quesail::er::Project target;
        target.driver = quesail::DatabaseKind::SQLite;
        target.schema = QStringLiteral("main");

        auto dropParent = makeTable(QStringLiteral("drop_parent"), {{QStringLiteral("id"), QStringLiteral("INTEGER")}});
        auto dropChild = makeTable(QStringLiteral("drop_child"), {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                                  {QStringLiteral("dp_id"), QStringLiteral("INTEGER")}});
        quesail::TableObject fkDrop;
        fkDrop.kind = quesail::TableObjectKind::ForeignKey;
        fkDrop.name = fkDrop.originalName = QStringLiteral("fk_dp");
        fkDrop.columns = {QStringLiteral("dp_id")};
        fkDrop.referenceTable = QStringLiteral("drop_parent");
        fkDrop.referenceColumns = {QStringLiteral("id")};
        dropChild.objects.push_back(fkDrop);
        target.add(dropParent, true);
        target.add(dropChild, true);

        const auto cmp = quesail::compareSchemaProjects(source, target);
        QCOMPARE(cmp.onlyInSourceCount, 3);
        QCOMPARE(cmp.onlyInTargetCount, 2);

        quesail::ConnectionProfile targetProfile;
        targetProfile.driver = quesail::DatabaseKind::SQLite;

        QStringList all;
        for (const auto &d : cmp.diffs)
            all.append(d.objectName);

        const QStringList sql = quesail::generateSchemaSyncSql(targetProfile, cmp, all, false);

        const int dropChildIdx = findStatementIndex(sql, QStringLiteral("DROP TABLE \"main\".\"drop_child\""));
        const int dropParentIdx = findStatementIndex(sql, QStringLiteral("DROP TABLE \"main\".\"drop_parent\""));
        QVERIFY(dropChildIdx >= 0);
        QVERIFY(dropParentIdx >= 0);
        QVERIFY(dropChildIdx < dropParentIdx);

        const int gpIdx = findStatementIndex(sql, QStringLiteral("CREATE TABLE \"main\".\"a_grandparent\""));
        const int pIdx = findStatementIndex(sql, QStringLiteral("CREATE TABLE \"main\".\"z_parent\""));
        const int cIdx = findStatementIndex(sql, QStringLiteral("CREATE TABLE \"main\".\"b_child\""));
        QVERIFY(gpIdx >= 0 && pIdx >= 0 && cIdx >= 0);
        QVERIFY(gpIdx < pIdx);
        QVERIFY(pIdx < cIdx);
    }

    void renameDetectionAndOptionsWorkAsExpected() {
        quesail::er::Project source;
        source.driver = quesail::DatabaseKind::SQLite;
        source.schema = QStringLiteral("main");
        auto srcTbl = makeTable(QStringLiteral("users_v2"), {
            {QStringLiteral("id"), QStringLiteral("INTEGER")},
            {QStringLiteral("email"), QStringLiteral("TEXT")},
            {QStringLiteral("created_at"), QStringLiteral("TEXT")}
        });
        srcTbl.comment = QStringLiteral("new comment");
        source.add(srcTbl, true);

        quesail::er::Project target;
        target.driver = quesail::DatabaseKind::SQLite;
        target.schema = QStringLiteral("main");
        auto dstTbl = makeTable(QStringLiteral("users"), {
            {QStringLiteral("id"), QStringLiteral("INTEGER")},
            {QStringLiteral("email"), QStringLiteral("TEXT")},
            {QStringLiteral("created_at"), QStringLiteral("TEXT")}
        });
        target.add(dstTbl, true);

        quesail::SchemaCompareOptions opts;
        opts.detectRenames = true;
        opts.ignoreComments = true;
        const auto renamed = quesail::compareSchemaProjects(source, target, opts);
        QCOMPARE(renamed.modifiedCount, 1);
        QCOMPARE(renamed.onlyInSourceCount, 0);
        QCOMPARE(renamed.onlyInTargetCount, 0);
        QCOMPARE(renamed.diffs.first().objectName, QStringLiteral("users"));
        QCOMPARE(renamed.diffs.first().sourceMatchedName, QStringLiteral("users_v2"));
        QCOMPARE(renamed.diffs.first().properties.size(), 1);
        QCOMPARE(renamed.diffs.first().properties.first().property, QStringLiteral("表名"));

        opts.detectRenames = false;
        const auto separate = quesail::compareSchemaProjects(source, target, opts);
        QCOMPARE(separate.onlyInSourceCount, 1);
        QCOMPARE(separate.onlyInTargetCount, 1);
        QCOMPARE(separate.modifiedCount, 0);
    }

    void applySyncRollsBackOnErrorAndSupportsCancellation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto target = sqliteFixture(dir.filePath(QStringLiteral("rollback.sqlite")));

        const QStringList badBatch{
            QStringLiteral("CREATE TABLE keep_test (id INTEGER PRIMARY KEY)"),
            QStringLiteral("THIS IS INVALID SQL SYNTAX")
        };
        const auto failed = quesail::applySchemaSyncSql(target, badBatch);
        QVERIFY(!failed.error.isEmpty());
        QVERIFY(failed.rolledBack);
        QCOMPARE(failed.appliedStatements, 1);

        auto db = quesail::connectDatabase(target);
        const auto check = db->execute(
            QStringLiteral("SELECT name FROM sqlite_schema WHERE type='table' AND name='keep_test'"),
            {}, quesail::cancellation());
        QVERIFY(check.error.isEmpty());
        QVERIFY(check.rows.isEmpty());

        auto cancel = quesail::cancellation();
        cancel->store(true);
        const auto cancelled = quesail::applySchemaSyncSql(target, {QStringLiteral("CREATE TABLE t (id INT)")}, cancel);
        QVERIFY(cancelled.cancelled);
        QCOMPARE(cancelled.appliedStatements, 0);
    }
};

QTEST_GUILESS_MAIN(SchemaCompareTest)
#include "schema_compare_test.moc"
