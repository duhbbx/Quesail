// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile makeProfile(DatabaseKind kind, const QString& user = QStringLiteral("SYSDBA"),
                              const QString& database = {}) {
    ConnectionProfile p;
    p.id = QStringLiteral("ns-drop-policy-test");
    p.name = QStringLiteral("NS Drop Policy Test");
    p.driver = kind;
    p.user = user;
    p.database = database;
    return p;
}

class MockNamespaceDropDb final : public Database {
public:
    QStringList executedSql;
    QVector<QVector<QVariant>> ownerRows;
    QString currentDb = QStringLiteral("app_db");

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits, const Cancellation&) override {
        executedSql.append(sql);
        QueryResult res;
        if (sql.contains(QLatin1String("current_database()"), Qt::CaseInsensitive)) {
            res.columns = QStringList{QStringLiteral("current_database")};
            res.rows = {{currentDb}};
            return res;
        }
        if (sql.contains(QLatin1String("SYS.VSYSOBJECTS"), Qt::CaseInsensitive) ||
            sql.contains(QLatin1String("pg_catalog.pg_namespace"), Qt::CaseInsensitive) ||
            sql.contains(QLatin1String("SYS.SCHEMAS"), Qt::CaseInsensitive)) {
            res.columns = QStringList{QStringLiteral("SCHEMA_NAME"), QStringLiteral("OWNER_NAME")};
            res.rows = ownerRows;
            return res;
        }
        return res;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("DM Database Server 64 V8"); }
};

void assertValidDamengSql(const QString& sql) {
    sql::compiler::LanguageOptions options;
    options.extension = sql::compiler::SqlExtension::Dameng;
    const auto compiled = sql::compiler::compile(sql::compiler::Dialect::Oracle, sql.toStdString(), options);
    QVERIFY(compiled != nullptr);
    QStringList errors;
    for (const auto& d : compiled->diagnostics) {
        if (d.severity == sql::compiler::DiagnosticSeverity::Error)
            errors.append(QString::fromStdString(d.message));
    }
    QVERIFY2(errors.isEmpty(),
             qPrintable(QStringLiteral("DM8 SQL compiler rejected: %1\nErrors: %2")
                            .arg(sql, errors.join(QLatin1String("; ")))));
}

bool hasDdl(const QStringList& sqls, const QString& prefix) {
    for (const auto& s : sqls) {
        if (s.startsWith(prefix, Qt::CaseInsensitive)) return true;
    }
    return false;
}

} // namespace

class NamespaceDropPolicyTest final : public QObject {
    Q_OBJECT

private slots:
    void damengStandaloneSchemaDropsViaDropSchema() {
        const auto p = makeProfile(DatabaseKind::Dameng, QStringLiteral("SYSDBA"));
        MockNamespaceDropDb db;
        // Standalone schema DM_DEMO owned by SYSDBA (not bound to user DM_DEMO)
        db.ownerRows = {{QStringLiteral("DM_DEMO"), QStringLiteral("SYSDBA")}};

        const auto info = inspectNamespaceDropTarget(db, p, NamespaceKind::Schema, QStringLiteral("DM_DEMO"), cancellation());
        QVERIFY(info.checked);
        QVERIFY(info.error.isEmpty());
        QVERIFY(!info.isUserBoundDefaultSchema);
        QVERIFY(info.blocker.isEmpty());

        const auto res = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("DM_DEMO"),
                                                   cancellation(), false, {}, false);
        QVERIFY2(res.applied, qPrintable(res.error));
        QVERIFY(!res.requiresUserDrop);
        QVERIFY(db.executedSql.contains(QStringLiteral("DROP SCHEMA \"DM_DEMO\" RESTRICT;")));
    }

    void damengUserBoundDefaultSchemaRequiresAndExecutesDropUser() {
        const auto p = makeProfile(DatabaseKind::Dameng, QStringLiteral("SYSDBA"));
        // 1. Without confirmation -> requiresUserDrop = true, NO DDL executed.
        {
            MockNamespaceDropDb db;
            db.ownerRows = {{QStringLiteral("DM_DEMO"), QStringLiteral("DM_DEMO")}};
            const auto res = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("DM_DEMO"),
                                                       cancellation(), false, {}, false);
            QVERIFY(!res.applied);
            QVERIFY(res.requiresUserDrop);
            QCOMPARE(res.boundOwnerUser, QStringLiteral("DM_DEMO"));
            QVERIFY(!hasDdl(db.executedSql, QStringLiteral("DROP ")));
        }
        // 2. Confirmed RESTRICT -> DROP USER "DM_DEMO" RESTRICT; (DM8 valid syntax)
        {
            MockNamespaceDropDb db;
            db.ownerRows = {{QStringLiteral("DM_DEMO"), QStringLiteral("DM_DEMO")}};
            const auto res = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("DM_DEMO"),
                                                       cancellation(), false, {}, true);
            QVERIFY2(res.applied, qPrintable(res.error));
            const QString expected = QStringLiteral("DROP USER \"DM_DEMO\" RESTRICT;");
            QVERIFY(db.executedSql.contains(expected));
            assertValidDamengSql(expected);
        }
        // 3. Confirmed CASCADE -> DROP USER "DM_DEMO" CASCADE; (DM8 valid syntax)
        {
            MockNamespaceDropDb db;
            db.ownerRows = {{QStringLiteral("DM_DEMO"), QStringLiteral("DM_DEMO")}};
            const auto res = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("DM_DEMO"),
                                                       cancellation(), true, {}, true);
            QVERIFY2(res.applied, qPrintable(res.error));
            const QString expected = QStringLiteral("DROP USER \"DM_DEMO\" CASCADE;");
            QVERIFY(db.executedSql.contains(expected));
            assertValidDamengSql(expected);
        }
        // 4. Current session user -> blocked regardless of allowDropBoundUser.
        {
            const auto selfProfile = makeProfile(DatabaseKind::Dameng, QStringLiteral("dm_demo"));
            MockNamespaceDropDb db;
            db.ownerRows = {{QStringLiteral("DM_DEMO"), QStringLiteral("DM_DEMO")}};
            const auto info = inspectNamespaceDropTarget(db, selfProfile, NamespaceKind::Schema,
                                                         QStringLiteral("DM_DEMO"), cancellation());
            QVERIFY(info.isUserBoundDefaultSchema);
            QVERIFY(info.isCurrentSessionUser);
            QVERIFY(!info.blocker.isEmpty());
            const auto res = dropNamespaceWithDatabase(db, selfProfile, NamespaceKind::Schema,
                                                       QStringLiteral("DM_DEMO"), cancellation(), true, {}, true);
            QVERIFY(!res.applied);
            QVERIFY(!res.requiresUserDrop);
            QVERIFY(!hasDdl(db.executedSql, QStringLiteral("DROP ")));
        }
    }

    void openGaussAndSapHanaUserBoundDefaultSchemas() {
        // openGauss family
        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb, DatabaseKind::Vastbase}) {
            const auto p = makeProfile(kind, QStringLiteral("omm"), QStringLiteral("app_db"));
            // Standalone schema
            {
                MockNamespaceDropDb db;
                db.ownerRows = {{QStringLiteral("biz_schema"), QStringLiteral("omm")}};
                const auto res = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("biz_schema"),
                                                           cancellation(), false, {}, false);
                QVERIFY2(res.applied, qPrintable(res.error));
                QVERIFY(db.executedSql.contains(QStringLiteral("DROP SCHEMA \"biz_schema\";")));
            }
            // User-bound default schema: first blocked with requiresUserDrop, then DROP USER
            {
                MockNamespaceDropDb db;
                db.ownerRows = {{QStringLiteral("app_user"), QStringLiteral("app_user")}};
                const auto blocked = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("app_user"),
                                                               cancellation(), false, {}, false);
                QVERIFY(!blocked.applied);
                QVERIFY(blocked.requiresUserDrop);
                QCOMPARE(blocked.boundOwnerUser, QStringLiteral("app_user"));
                QVERIFY(!hasDdl(db.executedSql, QStringLiteral("DROP ")));

                const auto dropped = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("app_user"),
                                                               cancellation(), true, {}, true);
                QVERIFY2(dropped.applied, qPrintable(dropped.error));
                QVERIFY(db.executedSql.contains(QStringLiteral("DROP USER \"app_user\" CASCADE;")));
            }
            // Current session user blocked
            {
                const auto selfProfile = makeProfile(kind, QStringLiteral("app_user"), QStringLiteral("app_db"));
                MockNamespaceDropDb db;
                db.ownerRows = {{QStringLiteral("app_user"), QStringLiteral("app_user")}};
                const auto res = dropNamespaceWithDatabase(db, selfProfile, NamespaceKind::Schema,
                                                           QStringLiteral("app_user"), cancellation(), true, {}, true);
                QVERIFY(!res.applied);
                QVERIFY(!hasDdl(db.executedSql, QStringLiteral("DROP ")));
            }
        }

        // SAP HANA
        {
            const auto p = makeProfile(DatabaseKind::SapHana, QStringLiteral("SYSTEM"), QStringLiteral("HXE"));
            MockNamespaceDropDb db;
            db.ownerRows = {{QStringLiteral("APP_USER"), QStringLiteral("APP_USER")}};
            const auto blocked = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("APP_USER"),
                                                           cancellation(), false, {}, false);
            QVERIFY(!blocked.applied);
            QVERIFY(blocked.requiresUserDrop);
            QVERIFY(!hasDdl(db.executedSql, QStringLiteral("DROP ")));

            const auto dropped = dropNamespaceWithDatabase(db, p, NamespaceKind::Schema, QStringLiteral("APP_USER"),
                                                           cancellation(), false, {}, true);
            QVERIFY2(dropped.applied, qPrintable(dropped.error));
            QVERIFY(db.executedSql.contains(QStringLiteral("DROP USER \"APP_USER\" RESTRICT;")));
        }
    }

    void oracleBlocksCurrentSessionUserAndAllowsOtherUsers() {
        const auto selfProfile = makeProfile(DatabaseKind::Oracle, QStringLiteral("HR"));
        {
            MockNamespaceDropDb db;
            const auto res = dropNamespaceWithDatabase(db, selfProfile, NamespaceKind::Schema, QStringLiteral("hr"),
                                                       cancellation(), true, {}, false);
            QVERIFY(!res.applied);
            QVERIFY(!hasDdl(db.executedSql, QStringLiteral("DROP ")));
        }
        const auto adminProfile = makeProfile(DatabaseKind::Oracle, QStringLiteral("SYSTEM"));
        {
            MockNamespaceDropDb db;
            const auto res = dropNamespaceWithDatabase(db, adminProfile, NamespaceKind::Schema, QStringLiteral("APP_USER"),
                                                       cancellation(), true, {}, false);
            QVERIFY2(res.applied, qPrintable(res.error));
            QVERIFY(db.executedSql.contains(QStringLiteral("DROP USER \"APP_USER\" CASCADE;")));
        }
    }

    void protectedSystemUsersRejectedByDropBoundUserSql() {
        const auto dm = makeProfile(DatabaseKind::Dameng, QStringLiteral("SYSDBA"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropBoundUserSql(dm, QStringLiteral("SYSDBA"), false));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropBoundUserSql(dm, QStringLiteral("SYS"), true));
        QCOMPARE(dropBoundUserSql(dm, QStringLiteral("DM_DEMO"), false), QStringLiteral("DROP USER \"DM_DEMO\" RESTRICT;"));
        QCOMPARE(dropBoundUserSql(dm, QStringLiteral("DM_DEMO"), true), QStringLiteral("DROP USER \"DM_DEMO\" CASCADE;"));
    }
};

QTEST_MAIN(NamespaceDropPolicyTest)
#include "namespace_drop_policy_test.moc"
