// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_edit_policy.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

TableDefinition makeNoPkTable(DatabaseKind kind, const QString &tableName,
                              const QStringList &colNames = {QStringLiteral("title"), QStringLiteral("body")}) {
    TableDefinition def;
    def.exists = true;
    def.node.kind = QStringLiteral("table");
    def.node.name = def.node.object = tableName;
    if (kind == DatabaseKind::Dameng || kind == DatabaseKind::Oracle)
        def.node.schema = QStringLiteral("APP");
    else if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::OpenGauss ||
             kind == DatabaseKind::GaussDb || kind == DatabaseKind::Kingbase ||
             kind == DatabaseKind::Vastbase || kind == DatabaseKind::HighGo)
        def.node.schema = QStringLiteral("public");
    else if (kind == DatabaseKind::SQLite)
        def.node.schema = QStringLiteral("main");
    for (int i = 0; i < int(colNames.size()); ++i) {
        TableColumn col;
        col.name = colNames.at(i);
        col.type = QStringLiteral("TEXT");
        col.nullable = true;
        def.columns.append(col);
    }
    return def;
}

ConnectionProfile makeSqliteProfile(const QString &path) {
    ConnectionProfile p;
    p.id = QStringLiteral("sqlite-edit-coverage");
    p.name = QStringLiteral("SQLite Edit Coverage");
    p.driver = DatabaseKind::SQLite;
    p.database = path;
    p.credentialSource = CredentialSource::Passwordless;
    return p;
}

} // namespace

class DataEditCoverageTest final : public QObject {
    Q_OBJECT

private slots:
    void dialectPolicyMatrix() {
        const QVector<DatabaseKind> editableKinds{
            DatabaseKind::Dameng,
            DatabaseKind::SQLServer,
            DatabaseKind::OpenGauss,
            DatabaseKind::GaussDb,
            DatabaseKind::Kingbase,
            DatabaseKind::Vastbase,
            DatabaseKind::HighGo,
            DatabaseKind::DuckDb,
            DatabaseKind::H2,
            DatabaseKind::Firebird,
            DatabaseKind::Db2,
            DatabaseKind::SQLite,
            DatabaseKind::PostgreSQL,
            DatabaseKind::MySQL,
            DatabaseKind::Oracle
        };
        for (int i = 0; i < int(editableKinds.size()); ++i) {
            const DatabaseKind k = editableKinds.at(i);
            const auto &policy = dataEditDialectPolicy(k);
            QVERIFY2(policy.supportsDirectTableEditing, qPrintable(QString::number(int(k))));
            QVERIFY2(supportsDataEditing(k), qPrintable(QString::number(int(k))));
        }

        // Default-on-update coverage (strictly false for SQLite).
        QVERIFY(!supportsDataEditDefaultOnUpdate(DatabaseKind::SQLite));
        const QVector<DatabaseKind> defaultUpdateKinds{
            DatabaseKind::Dameng,
            DatabaseKind::SQLServer,
            DatabaseKind::OpenGauss,
            DatabaseKind::GaussDb,
            DatabaseKind::Kingbase,
            DatabaseKind::Vastbase,
            DatabaseKind::HighGo,
            DatabaseKind::DuckDb,
            DatabaseKind::H2,
            DatabaseKind::Firebird,
            DatabaseKind::Db2,
            DatabaseKind::PostgreSQL,
            DatabaseKind::MySQL,
            DatabaseKind::Oracle
        };
        for (int i = 0; i < int(defaultUpdateKinds.size()); ++i) {
            QVERIFY2(supportsDataEditDefaultOnUpdate(defaultUpdateKinds.at(i)),
                     qPrintable(QString::number(int(defaultUpdateKinds.at(i)))));
        }

        // Physical row identity modes.
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::Oracle), DataRowIdentityMode::OracleRowId);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::Dameng), DataRowIdentityMode::DamengRowId);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::SQLite), DataRowIdentityMode::SqliteRowId);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::DuckDb), DataRowIdentityMode::DuckDbRowId);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::PostgreSQL), DataRowIdentityMode::PostgresCtid);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::OpenGauss), DataRowIdentityMode::PostgresCtid);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::GaussDb), DataRowIdentityMode::PostgresCtid);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::Kingbase), DataRowIdentityMode::PostgresCtid);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::Vastbase), DataRowIdentityMode::PostgresCtid);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::HighGo), DataRowIdentityMode::PostgresCtid);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::CockroachDb), DataRowIdentityMode::None);
        QCOMPARE(dataEditNoPkRowIdentityMode(DatabaseKind::YugabyteDb), DataRowIdentityMode::None);

        // Lock hints.
        QCOMPARE(dataEditDialectPolicy(DatabaseKind::SQLServer).tableLockHint,
                 QStringLiteral(" WITH (UPDLOCK, HOLDLOCK)"));
        QVERIFY(!dataEditDialectPolicy(DatabaseKind::Firebird).rowLockSuffix.isEmpty());
        QVERIFY(!dataEditDialectPolicy(DatabaseKind::Db2).rowLockSuffix.isEmpty());
        QVERIFY(dataEditDialectPolicy(DatabaseKind::H2).rowLockSuffix.contains(QStringLiteral("FOR UPDATE")));
    }

    void physicalRowIdentityValidationAndPredicates() {
        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::DamengRowId, QStringLiteral("42")));
        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::DamengRowId, QStringLiteral("-1")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::DamengRowId, QStringLiteral("42; DROP TABLE t")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::DamengRowId, QStringLiteral("042")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::DamengRowId, QString()));

        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::SqliteRowId, QStringLiteral("1")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::SqliteRowId, QStringLiteral("abc")));

        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::DuckDbRowId, QStringLiteral("0")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::DuckDbRowId, QStringLiteral("-1")));

        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::PostgresCtid, QStringLiteral("(0,1)")));
        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::PostgresCtid, QStringLiteral("(1234,56)")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::PostgresCtid, QStringLiteral("0,1")));
        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::PostgresCtid, QStringLiteral("(0,1) OR 1=1")));

        QVERIFY(!isValidPhysicalRowIdentity(DataRowIdentityMode::None, QStringLiteral("1")));

        // Verify generated WHERE predicates.
        {
            QVector<QVariant> args;
            const auto dmSchema = makeNoPkTable(DatabaseKind::Dameng, QStringLiteral("notes"));
            const QString where = data_edit_detail::keyWhere(dmSchema, {}, args, DatabaseKind::Dameng, QStringLiteral("7"));
            QCOMPARE(where, QStringLiteral("ROWID = ?"));
            QCOMPARE(args.size(), 1);
            QCOMPARE(args.first().toLongLong(), 7LL);
        }
        {
            QVector<QVariant> args;
            const auto pgSchema = makeNoPkTable(DatabaseKind::PostgreSQL, QStringLiteral("notes"));
            const QString where = data_edit_detail::keyWhere(pgSchema, {}, args, DatabaseKind::PostgreSQL, QStringLiteral("(0,3)"));
            QCOMPARE(where, QStringLiteral("ctid = CAST($1 AS tid)"));
            QCOMPARE(args.size(), 1);
            QCOMPARE(args.first().toString(), QStringLiteral("(0,3)"));
        }
        {
            QVector<QVariant> args;
            const auto ogSchema = makeNoPkTable(DatabaseKind::OpenGauss, QStringLiteral("notes"));
            const QString where = data_edit_detail::keyWhere(ogSchema, {}, args, DatabaseKind::OpenGauss, QStringLiteral("(2,9)"));
            QCOMPARE(where, QStringLiteral("ctid = CAST(? AS tid)"));
            QCOMPARE(args.size(), 1);
        }
        {
            QVector<QVariant> args;
            const auto duckSchema = makeNoPkTable(DatabaseKind::DuckDb, QStringLiteral("notes"));
            const QString where = data_edit_detail::keyWhere(duckSchema, {}, args, DatabaseKind::DuckDb, QStringLiteral("15"));
            QCOMPARE(where, QStringLiteral("rowid = $1"));
            QCOMPARE(args.size(), 1);
            QCOMPARE(args.first().toLongLong(), 15LL);
        }

        // Column collision disables physical row ID fallback.
        const auto collidedPg = makeNoPkTable(DatabaseKind::PostgreSQL, QStringLiteral("notes"), {QStringLiteral("ctid"), QStringLiteral("val")});
        QVERIFY(!data_edit_detail::canUseNoPkRowIdentity(DatabaseKind::PostgreSQL, collidedPg));
        const auto collidedDm = makeNoPkTable(DatabaseKind::Dameng, QStringLiteral("notes"), {QStringLiteral("rowid"), QStringLiteral("val")});
        QVERIFY(!data_edit_detail::canUseNoPkRowIdentity(DatabaseKind::Dameng, collidedDm));
        const auto collidedDuck = makeNoPkTable(DatabaseKind::DuckDb, QStringLiteral("notes"), {QStringLiteral("ROWID"), QStringLiteral("val")});
        QVERIFY(!data_edit_detail::canUseNoPkRowIdentity(DatabaseKind::DuckDb, collidedDuck));
    }

    void sqliteNoPkRowIdInlineEditAndConflictRollback() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("nopk.sqlite"));
        {
            QFile seed(dbPath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }

        const ConnectionProfile profile = makeSqliteProfile(dbPath);
        const Cancellation cancel = cancellation();
        {
            auto db = connectDatabase(profile);
            QVERIFY(db);
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE notes (title TEXT, body TEXT)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("INSERT INTO notes VALUES ('a', 'first'), ('b', 'second')"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE kv (k TEXT PRIMARY KEY, v TEXT) WITHOUT ROWID"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("INSERT INTO kv VALUES ('x', '1')"), {}, cancel).error.isEmpty());
        }

        DataPageReader reader;
        DataPageRequest req;
        req.node.kind = QStringLiteral("table");
        req.node.schema = QStringLiteral("main");
        req.node.name = req.node.object = QStringLiteral("notes");
        req.pageSize = 50;

        DataPageResult page = reader.read(profile, req, cancel);
        QVERIFY2(page.error.isEmpty(), qPrintable(page.error));
        QVERIFY2(page.editable, qPrintable(page.readOnlyReason));
        QCOMPARE(page.result.rows.size(), 2);
        QCOMPARE(page.versions.size(), 2);
        QVERIFY(isValidPhysicalRowIdentity(DataRowIdentityMode::SqliteRowId, page.versions.at(0)));
        QVERIFY(page.versions.at(0) != page.versions.at(1));

        // Insert + Modify + Delete in one transaction.
        DataRowChange mod;
        mod.state = DataRowState::Modified;
        mod.original = page.result.rows.at(0);
        mod.values = page.result.rows.at(0);
        mod.values[1] = QStringLiteral("first-updated");
        mod.touched.insert(1);
        mod.version = page.versions.at(0);

        DataRowChange del;
        del.state = DataRowState::Deleted;
        del.original = page.result.rows.at(1);
        del.values = page.result.rows.at(1);
        del.version = page.versions.at(1);

        DataRowChange ins;
        ins.state = DataRowState::Inserted;
        ins.values = QVector<QVariant>{QStringLiteral("c"), QStringLiteral("third")};
        ins.touched.insert(0);
        ins.touched.insert(1);

        const DataCommitResult committed = commitDataChanges(profile, page.schema, {mod, del, ins}, cancel);
        QVERIFY2(committed.error.isEmpty(), qPrintable(committed.error));
        QCOMPARE(committed.updated, 1);
        QCOMPARE(committed.deleted, 1);
        QCOMPARE(committed.inserted, 1);

        // Reload and verify out-of-band modification triggers optimistic conflict rollback.
        DataPageResult reloaded = reader.read(profile, req, cancel);
        QVERIFY2(reloaded.error.isEmpty(), qPrintable(reloaded.error));
        QVERIFY(reloaded.editable);
        QCOMPARE(reloaded.result.rows.size(), 2);
        QCOMPARE(reloaded.result.rows.at(0).at(1).toString(), QStringLiteral("first-updated"));
        QCOMPARE(reloaded.result.rows.at(1).at(0).toString(), QStringLiteral("c"));

        {
            auto db = connectDatabase(profile);
            QVERIFY(db->execute(QStringLiteral("UPDATE notes SET body = 'external' WHERE title = 'a'"), {}, cancel).error.isEmpty());
        }

        DataRowChange staleMod;
        staleMod.state = DataRowState::Modified;
        staleMod.original = reloaded.result.rows.at(0);
        staleMod.values = reloaded.result.rows.at(0);
        staleMod.values[1] = QStringLiteral("stale-overwrite");
        staleMod.touched.insert(1);
        staleMod.version = reloaded.versions.at(0);

        const DataCommitResult conflict = commitDataChanges(profile, reloaded.schema, {staleMod}, cancel);
        QVERIFY(!conflict.error.isEmpty());
        QVERIFY(conflict.rolledBack);
        QCOMPARE(conflict.updated, 0);

        // WITHOUT ROWID with PK remains editable.
        DataPageRequest kvReq;
        kvReq.node.kind = QStringLiteral("table");
        kvReq.node.schema = QStringLiteral("main");
        kvReq.node.name = kvReq.node.object = QStringLiteral("kv");
        DataPageResult kvPage = reader.read(profile, kvReq, cancel);
        QVERIFY2(kvPage.error.isEmpty(), qPrintable(kvPage.error));
        QVERIFY2(kvPage.editable, qPrintable(kvPage.readOnlyReason));

        // WITHOUT ROWID table without PK cannot use SQLite rowid fallback.
        TableDefinition noRowidNoPk = makeNoPkTable(DatabaseKind::SQLite, QStringLiteral("kv_nopk"));
        noRowidNoPk.withoutRowid = true;
        QVERIFY(!data_edit_detail::canUseNoPkRowIdentity(DatabaseKind::SQLite, noRowidNoPk));
    }
};

QTEST_MAIN(DataEditCoverageTest)
#include "data_edit_coverage_test.moc"
