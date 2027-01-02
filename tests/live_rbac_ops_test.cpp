// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/result_profiler.hpp"
#include "quesail/server_accounts.hpp"

#include <QScopeGuard>
#include <QTest>
#include <QThread>
#include <QUuid>
#include <optional>
#include <stdexcept>

using namespace quesail;

namespace {

QString randomTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
}

QString randomStrongPassword(const QString &tag) {
    // Satisfies Oracle, openGauss, PostgreSQL, MySQL, SQL Server, and Doris complexity policies.
    return QStringLiteral("Qr9!_%1Aa").arg(tag);
}

QueryLimits rbacLimits() {
    QueryLimits lim;
    lim.maxRows = 200;
    lim.maxBytes = 4 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

std::optional<ConnectionProfile> loadEnvProfile(const char *prefix,
                                                DatabaseKind kind,
                                                const QString &defaultUser,
                                                const QString &defaultDb) {
    bool ok = false;
    const QByteArray portVar = QByteArray(prefix) + "_PORT";
    const int port = qEnvironmentVariableIntValue(portVar.constData(), &ok);
    if (!ok || port <= 0)
        return std::nullopt;
    ConnectionProfile p;
    p.id = QStringLiteral("live-rbac-%1").arg(QString::fromLatin1(prefix).toLower());
    p.name = QStringLiteral("Live RBAC %1").arg(databaseKindKey(kind));
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = port;
    p.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    p.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    p.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData(), defaultDb);
    p.jdbcDriverJar = qEnvironmentVariable((QByteArray(prefix) + "_JAR").constData());
    p.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    p.secretsLoaded = true;
    p.advanced.connectTimeout = 10;
    p.advanced.readTimeout = 25;
    p.advanced.writeTimeout = 25;
    return p;
}

ConnectionProfile asUserProfile(const ConnectionProfile &admin,
                                const QString &user,
                                const QString &password,
                                const QString &databaseOverride = {}) {
    ConnectionProfile p = admin;
    p.id = admin.id + QLatin1Char('-') + user.toLower();
    p.user = user;
    p.password = password;
    if (!databaseOverride.isEmpty())
        p.database = databaseOverride;
    p.credentialSource = password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    p.secretsLoaded = true;
    return p;
}

void execBestEffort(Database &db, const QString &sql, const Cancellation &cancel) {
    try {
        (void)db.execute(sql, rbacLimits(), cancel);
    } catch (const std::exception &) {
    }
}

void execMustSucceed(Database &db, const QString &sql, const Cancellation &cancel, const QString &label = {}) {
    const auto res = db.execute(sql, rbacLimits(), cancel);
    if (!res.error.isEmpty()) {
        const QString msg = QStringLiteral("%1 failed: %2 | SQL: %3")
                                .arg(label.isEmpty() ? QStringLiteral("SQL") : label, res.error, sql);
        throw std::runtime_error(msg.toStdString());
    }
}

void execDefMustSucceed(Database &db, const QString &sql, const Cancellation &cancel, const QString &label = {}) {
    const auto res = db.executeDefinition(sql, rbacLimits(), cancel);
    if (!res.error.isEmpty()) {
        const QString msg = QStringLiteral("%1 failed: %2 | SQL: %3")
                                .arg(label.isEmpty() ? QStringLiteral("DDL") : label, res.error, sql);
        throw std::runtime_error(msg.toStdString());
    }
}

bool execWasDenied(Database &db, const QString &sql, const Cancellation &cancel, QString *errOut = nullptr) {
    try {
        const auto res = db.execute(sql, rbacLimits(), cancel);
        if (!res.error.isEmpty()) {
            if (errOut) *errOut = res.error;
            return true;
        }
        return false;
    } catch (const std::exception &ex) {
        if (errOut) *errOut = QString::fromUtf8(ex.what());
        return true;
    }
}

bool connectAndProbeFails(const ConnectionProfile &profile, const Cancellation &cancel, QString *errOut = nullptr) {
    try {
        auto db = connectDatabase(profile);
        if (!db || !db->healthy()) {
            if (errOut) *errOut = QStringLiteral("unhealthy");
            return true;
        }
        const auto qr = db->execute(QStringLiteral("SELECT 1"), rbacLimits(), cancel);
        if (!qr.error.isEmpty()) {
            if (errOut) *errOut = qr.error;
            return true;
        }
        return false;
    } catch (const std::exception &ex) {
        if (errOut) *errOut = QString::fromUtf8(ex.what());
        return true;
    }
}

ServerPrincipal findPrincipal(Database &db,
                              const ConnectionProfile &admin,
                              const QString &name,
                              PrincipalKind kind,
                              const Cancellation &cancel,
                              AccountRealm realm = AccountRealm::Database) {
    const auto cat = readServerAccounts(db, admin, cancel, realm);
    for (int i = 0; i < int(cat.principals.size()); ++i) {
        const auto &item = cat.principals.at(i);
        if (item.kind == kind && item.name.compare(name, Qt::CaseInsensitive) == 0)
            return item;
    }
    throw std::runtime_error(
        QStringLiteral("Principal %1 not found in readServerAccounts (notice=%2)")
            .arg(name, cat.notice)
            .toStdString());
}

void applyChange(Database &db,
                 const ConnectionProfile &admin,
                 const ServerAccountChange &change,
                 const Cancellation &cancel) {
    applyServerAccountChange(db, admin, change, cancel);
}

void dropPrincipalBestEffort(Database &db,
                             const ConnectionProfile &admin,
                             const QString &name,
                             PrincipalKind kind,
                             const QString &host,
                             const Cancellation &cancel,
                             AccountRealm realm = AccountRealm::Database) {
    try {
        ServerAccountChange c;
        c.action = AccountAction::Drop;
        c.realm = realm;
        c.principal.name = name;
        c.principal.host = host;
        c.principal.kind = kind;
        applyChange(db, admin, c, cancel);
    } catch (const std::exception &) {
    }
}

void runPostgresFamilyRbacSuite(const ConnectionProfile &admin, bool isOpenGauss) {
    const Cancellation cancel = cancellation();
    auto adminDb = connectDatabase(admin);
    QVERIFY2(adminDb && adminDb->healthy(), "admin connect unhealthy");

    const QString tag = randomTag();
    const QString schema = QStringLiteral("q_rbac_") + tag;
    const QString tbl = QStringLiteral("items");
    const QString qTbl = QStringLiteral("\"%1\".\"%2\"").arg(schema, tbl);
    const QString viewName = QStringLiteral("v_items");
    const QString qView = QStringLiteral("\"%1\".\"%2\"").arg(schema, viewName);
    const QString roleRo = QStringLiteral("q_r_ro_") + tag;
    const QString roleRw = QStringLiteral("q_r_rw_") + tag;
    const QString roleDdl = QStringLiteral("q_r_ddl_") + tag;
    const QString userRo = QStringLiteral("q_u_ro_") + tag;
    const QString userRw = QStringLiteral("q_u_rw_") + tag;
    const QString userDdl = QStringLiteral("q_u_ddl_") + tag;
    const QString pw1 = randomStrongPassword(tag);
    const QString pw2 = randomStrongPassword(tag + QStringLiteral("X"));

    const auto cleanup = qScopeGuard([&] {
        execBestEffort(*adminDb, QStringLiteral("DROP SCHEMA IF EXISTS \"%1\" CASCADE").arg(schema), cancel);
        dropPrincipalBestEffort(*adminDb, admin, userRo, PrincipalKind::User, {}, cancel);
        dropPrincipalBestEffort(*adminDb, admin, userRw, PrincipalKind::User, {}, cancel);
        dropPrincipalBestEffort(*adminDb, admin, userDdl, PrincipalKind::User, {}, cancel);
        dropPrincipalBestEffort(*adminDb, admin, roleRo, PrincipalKind::Role, {}, cancel);
        dropPrincipalBestEffort(*adminDb, admin, roleRw, PrincipalKind::Role, {}, cancel);
        dropPrincipalBestEffort(*adminDb, admin, roleDdl, PrincipalKind::Role, {}, cancel);
    });

    // 1. Admin creates schema, table, seed rows, and view.
    execMustSucceed(*adminDb, QStringLiteral("CREATE SCHEMA \"%1\"").arg(schema), cancel, QStringLiteral("CREATE SCHEMA"));
    execMustSucceed(*adminDb,
                    QStringLiteral("CREATE TABLE %1 (id INT PRIMARY KEY, label VARCHAR(64), owner_role VARCHAR(64))").arg(qTbl),
                    cancel, QStringLiteral("CREATE TABLE"));
    execMustSucceed(*adminDb,
                    QStringLiteral("INSERT INTO %1 (id, label, owner_role) VALUES (1, 'public-row', '%2'), (2, 'admin-secret', '%3')")
                        .arg(qTbl, userRo, admin.user),
                    cancel, QStringLiteral("seed rows"));
    execMustSucceed(*adminDb,
                    QStringLiteral("CREATE VIEW %1 AS SELECT id, label FROM %2").arg(qView, qTbl),
                    cancel, QStringLiteral("CREATE VIEW"));

    // 2. Create roles & login users via Quesail server_accounts API.
    const auto makeRole = [&](const QString &name) -> ServerPrincipal {
        ServerAccountChange c;
        c.action = AccountAction::Create;
        c.principal.name = name;
        c.principal.kind = PrincipalKind::Role;
        applyChange(*adminDb, admin, c, cancel);
        return findPrincipal(*adminDb, admin, name, PrincipalKind::Role, cancel);
    };
    const auto makeUser = [&](const QString &name, const QString &pw) -> ServerPrincipal {
        ServerAccountChange c;
        c.action = AccountAction::Create;
        c.principal.name = name;
        c.principal.kind = PrincipalKind::User;
        c.password = pw;
        applyChange(*adminDb, admin, c, cancel);
        return findPrincipal(*adminDb, admin, name, PrincipalKind::User, cancel);
    };
    const auto grantRoleMem = [&](const ServerPrincipal &u, const QString &r) {
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.scope = AccountScope::Membership;
        c.principal = u;
        c.object = r;
        applyChange(*adminDb, admin, c, cancel);
    };
    const auto grantSchemaPriv = [&](const ServerPrincipal &p, const QString &priv) {
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.scope = AccountScope::Schema;
        c.principal = p;
        c.schema = schema;
        c.privilege = priv;
        applyChange(*adminDb, admin, c, cancel);
    };
    const auto grantRelPriv = [&](const ServerPrincipal &p, const QString &obj, const QString &priv) {
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.scope = AccountScope::Relation;
        c.principal = p;
        c.schema = schema;
        c.object = obj;
        c.privilege = priv;
        applyChange(*adminDb, admin, c, cancel);
    };

    const ServerPrincipal rRo = makeRole(roleRo);
    const ServerPrincipal rRw = makeRole(roleRw);
    const ServerPrincipal rDdl = makeRole(roleDdl);
    const ServerPrincipal uRo = makeUser(userRo, pw1);
    const ServerPrincipal uRw = makeUser(userRw, pw1);
    const ServerPrincipal uDdl = makeUser(userDdl, pw1);

    grantSchemaPriv(rRo, QStringLiteral("USAGE"));
    grantRelPriv(rRo, tbl, QStringLiteral("SELECT"));
    grantRelPriv(rRo, viewName, QStringLiteral("SELECT"));

    grantSchemaPriv(rRw, QStringLiteral("USAGE"));
    grantRelPriv(rRw, tbl, QStringLiteral("SELECT"));
    grantRelPriv(rRw, tbl, QStringLiteral("INSERT"));
    grantRelPriv(rRw, tbl, QStringLiteral("UPDATE"));
    grantRelPriv(rRw, tbl, QStringLiteral("DELETE"));

    grantSchemaPriv(rDdl, QStringLiteral("USAGE"));
    grantSchemaPriv(rDdl, QStringLiteral("CREATE"));
    grantRelPriv(rDdl, tbl, QStringLiteral("SELECT"));

    grantRoleMem(uRo, roleRo);
    grantRoleMem(uRw, roleRw);
    grantRoleMem(uDdl, roleDdl);

    const auto roDetails = readServerAccountDetails(*adminDb, admin, uRo, cancel);
    QVERIFY2(roDetails.permissions.join(QLatin1Char('\n')).contains(roleRo, Qt::CaseInsensitive),
             qPrintable(roDetails.notice));

    // 3. Reconnect as RO analyst: SELECT/profile/catalog OK; write/DDL rejected.
    const ConnectionProfile pRo = asUserProfile(admin, userRo, pw1);
    {
        auto roDb = connectDatabase(pRo);
        QVERIFY2(roDb && roDb->healthy(), "RO user connect unhealthy");
        const auto qr = roDb->execute(QStringLiteral("SELECT id, label FROM %1 ORDER BY id").arg(qTbl), rbacLimits(), cancel);
        QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 2, qPrintable(qr.error));
        const auto prof = computeDatasetProfile(qr);
        QCOMPARE(prof.totalRows, 2);

        CatalogNode tblNode;
        tblNode.kind = QStringLiteral("table");
        tblNode.database = pRo.database;
        tblNode.schema = schema;
        tblNode.object = tblNode.name = tbl;
        DataPageRequest dreq;
        dreq.node = tblNode;
        dreq.pageSize = 20;
        const auto page = readDataPage(pRo, dreq, cancel);
        QVERIFY2(page.error.isEmpty() && int(page.result.rows.size()) == 2, qPrintable(page.error));

        QVERIFY(execWasDenied(*roDb, QStringLiteral("INSERT INTO %1 VALUES (9, 'bad', 'x')").arg(qTbl), cancel));
        QVERIFY(execWasDenied(*roDb, QStringLiteral("UPDATE %1 SET label='bad' WHERE id=1").arg(qTbl), cancel));
        QVERIFY(execWasDenied(*roDb, QStringLiteral("DELETE FROM %1 WHERE id=1").arg(qTbl), cancel));
        QVERIFY(execWasDenied(*roDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
    }

    // 4. Reconnect as RW app: CRUD + TX rollback OK; ALTER/DROP/CREATE ROLE rejected.
    const ConnectionProfile pRw = asUserProfile(admin, userRw, pw1);
    {
        auto rwDb = connectDatabase(pRw);
        QVERIFY2(rwDb && rwDb->healthy(), "RW user connect unhealthy");
        execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 VALUES (3, 'rw-ok', '%2')").arg(qTbl, userRw), cancel);
        execMustSucceed(*rwDb, QStringLiteral("UPDATE %1 SET label='rw-upd' WHERE id=3").arg(qTbl), cancel);
        execMustSucceed(*rwDb, QStringLiteral("DELETE FROM %1 WHERE id=3").arg(qTbl), cancel);
        execMustSucceed(*rwDb, QStringLiteral("BEGIN"), cancel);
        execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 VALUES (4, 'tx-rb', '%2')").arg(qTbl, userRw), cancel);
        execMustSucceed(*rwDb, QStringLiteral("ROLLBACK"), cancel);
        const auto chk = rwDb->execute(QStringLiteral("SELECT COUNT(*) FROM %1 WHERE id=4").arg(qTbl), rbacLimits(), cancel);
        QVERIFY(chk.error.isEmpty() && chk.rows.at(0).value(0).toInt() == 0);

        QVERIFY(execWasDenied(*rwDb, QStringLiteral("ALTER TABLE %1 ADD COLUMN extra_c INT").arg(qTbl), cancel));
        QVERIFY(execWasDenied(*rwDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        QVERIFY(execWasDenied(*rwDb, QStringLiteral("CREATE ROLE \"q_bad_%1\"").arg(tag), cancel));
    }

    // 5. Reconnect as DDL dev: CREATE/ALTER/CREATE VIEW/DROP own table OK; DROP admin table & CREATE USER rejected.
    const ConnectionProfile pDdl = asUserProfile(admin, userDdl, pw1);
    {
        auto ddlDb = connectDatabase(pDdl);
        QVERIFY2(ddlDb && ddlDb->healthy(), "DDL user connect unhealthy");
        const QString ownTbl = QStringLiteral("\"%1\".\"dev_tmp\"").arg(schema);
        const QString ownView = QStringLiteral("\"%1\".\"v_dev_tmp\"").arg(schema);
        execMustSucceed(*ddlDb, QStringLiteral("CREATE TABLE %1 (k INT PRIMARY KEY)").arg(ownTbl), cancel);
        execMustSucceed(*ddlDb, QStringLiteral("ALTER TABLE %1 ADD COLUMN v VARCHAR(16)").arg(ownTbl), cancel);
        execMustSucceed(*ddlDb, QStringLiteral("CREATE VIEW %1 AS SELECT k FROM %2").arg(ownView, ownTbl), cancel);
        execMustSucceed(*ddlDb, QStringLiteral("DROP VIEW %1").arg(ownView), cancel);
        execMustSucceed(*ddlDb, QStringLiteral("DROP TABLE %1").arg(ownTbl), cancel);

        QVERIFY(execWasDenied(*ddlDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        QVERIFY(execWasDenied(*ddlDb, QStringLiteral("CREATE USER \"q_evil_%1\" PASSWORD '%2'").arg(tag, pw2), cancel));
    }

    // 6. Row-Level Security (PostgreSQL & openGauss).
    execMustSucceed(*adminDb, buildPgToggleRlsSql(schema, tbl, true, false), cancel, QStringLiteral("ENABLE RLS"));
    PgRlsPolicyEntry policy;
    policy.policyName = QStringLiteral("p_owner_only");
    policy.command = QStringLiteral("SELECT");
    policy.permissive = true;
    policy.roles = QStringList{roleRo};
    policy.usingExpr = QStringLiteral("owner_role = current_user");
    execMustSucceed(*adminDb, buildPgCreateRlsPolicySql(schema, tbl, policy), cancel, QStringLiteral("CREATE RLS POLICY"));
    {
        auto roDb = connectDatabase(pRo);
        QVERIFY(roDb && roDb->healthy());
        const auto qr = roDb->execute(QStringLiteral("SELECT id FROM %1 ORDER BY id").arg(qTbl), rbacLimits(), cancel);
        QVERIFY2(qr.error.isEmpty(), qPrintable(qr.error));
        QCOMPARE(int(qr.rows.size()), 1);
        QCOMPARE(qr.rows.at(0).value(0).toInt(), 1);
    }
    execMustSucceed(*adminDb, buildPgDropRlsPolicySql(schema, tbl, policy.policyName, true), cancel);
    execMustSucceed(*adminDb, buildPgToggleRlsSql(schema, tbl, false, false), cancel);

    // 7. Lifecycle: Disable -> login fails -> Enable -> login succeeds -> Password rotate -> Revoke SELECT.
    {
        ServerAccountChange dis;
        dis.action = AccountAction::Disable;
        dis.principal = uRo;
        applyChange(*adminDb, admin, dis, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Disabled user should fail login");

        ServerAccountChange en;
        en.action = AccountAction::Enable;
        en.principal = uRo;
        applyChange(*adminDb, admin, en, cancel);
        auto roDb = connectDatabase(pRo);
        QVERIFY2(roDb && roDb->healthy(), "Re-enabled user should connect");

        ServerAccountChange pwd;
        pwd.action = AccountAction::Password;
        pwd.principal = uRo;
        pwd.password = pw2;
        applyChange(*adminDb, admin, pwd, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Old password should fail after rotation");
        const ConnectionProfile pRo2 = asUserProfile(admin, userRo, pw2);
        auto roDb2 = connectDatabase(pRo2);
        QVERIFY2(roDb2 && roDb2->healthy(), "New password should connect");

        ServerAccountChange rev;
        rev.action = AccountAction::Revoke;
        rev.scope = AccountScope::Relation;
        rev.principal = rRo;
        rev.schema = schema;
        rev.object = tbl;
        rev.privilege = QStringLiteral("SELECT");
        applyChange(*adminDb, admin, rev, cancel);
        QVERIFY2(execWasDenied(*roDb2, QStringLiteral("SELECT id FROM %1").arg(qTbl), cancel),
                 "Revoked SELECT should be denied");
    }

    Q_UNUSED(isOpenGauss);
}

} // namespace

class LiveRbacOpsTest final : public QObject {
    Q_OBJECT

private slots:
    void contractCoversRbacEngines() {
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::Oracle), AccountAction::Disable, {QStringLiteral("U"), {}, PrincipalKind::User}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::OpenGauss), AccountAction::Enable, {QStringLiteral("u"), {}, PrincipalKind::User}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::PostgreSQL), AccountAction::Grant, {QStringLiteral("r"), {}, PrincipalKind::Role}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::MySQL), AccountAction::Password, {QStringLiteral("u"), QStringLiteral("%"), PrincipalKind::User}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::SQLServer), AccountAction::Deny, {QStringLiteral("u"), {}, PrincipalKind::User}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::Doris), AccountAction::Grant, {QStringLiteral("r"), {}, PrincipalKind::Role}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::Dameng), AccountAction::Disable, {QStringLiteral("U"), {}, PrincipalKind::User}));
        QVERIFY(accountActionAvailable(accountEngine(DatabaseKind::Dameng), AccountAction::Password, {QStringLiteral("U"), {}, PrincipalKind::User}));
    }

    void rbac01Oracle() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle,
                                             QStringLiteral("quesail"), QStringLiteral("FREEPDB1"));
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_ORACLE_PORT not set");
        const ConnectionProfile admin = *adminOpt;
        const Cancellation cancel = cancellation();
        auto adminDb = connectDatabase(admin);
        QVERIFY2(adminDb && adminDb->healthy(), "Oracle admin connect unhealthy");

        const QString tag = randomTag().toUpper();
        const QString owner = admin.user.toUpper();
        const QString tbl = QStringLiteral("Q_RBAC_T_") + tag;
        const QString qTbl = QStringLiteral("\"%1\".\"%2\"").arg(owner, tbl);
        const QString proc = QStringLiteral("Q_RBAC_P_") + tag;
        const QString qProc = QStringLiteral("\"%1\".\"%2\"").arg(owner, proc);
        const QString roleRo = QStringLiteral("Q_R_RO_") + tag;
        const QString roleRw = QStringLiteral("Q_R_RW_") + tag;
        const QString roleDdl = QStringLiteral("Q_R_DDL_") + tag;
        const QString userRo = QStringLiteral("Q_U_RO_") + tag;
        const QString userRw = QStringLiteral("Q_U_RW_") + tag;
        const QString userDdl = QStringLiteral("Q_U_DDL_") + tag;
        const QString pw1 = randomStrongPassword(tag);
        const QString pw2 = randomStrongPassword(tag + QStringLiteral("Z"));

        const auto cleanup = qScopeGuard([&] {
            dropPrincipalBestEffort(*adminDb, admin, userRo, PrincipalKind::User, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, userRw, PrincipalKind::User, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, userDdl, PrincipalKind::User, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRo, PrincipalKind::Role, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRw, PrincipalKind::Role, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleDdl, PrincipalKind::Role, {}, cancel);
            execBestEffort(*adminDb, QStringLiteral("DROP PROCEDURE %1").arg(qProc), cancel);
            execBestEffort(*adminDb, QStringLiteral("DROP TABLE %1 PURGE").arg(qTbl), cancel);
        });

        execMustSucceed(*adminDb, QStringLiteral("CREATE TABLE %1 (ID NUMBER PRIMARY KEY, LABEL VARCHAR2(64))").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (1, 'ora-row-1')").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (2, 'ora-row-2')").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("COMMIT"), cancel);
        execDefMustSucceed(*adminDb,
                           QStringLiteral("CREATE PROCEDURE %1 (P_OUT OUT NUMBER) AS BEGIN SELECT COUNT(*) INTO P_OUT FROM %2; END;")
                               .arg(qProc, qTbl),
                           cancel, QStringLiteral("CREATE PROCEDURE"));

        const auto makeRole = [&](const QString &name) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal.name = name;
            c.principal.kind = PrincipalKind::Role;
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::Role, cancel);
        };
        const auto makeUser = [&](const QString &name, const QString &pw) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal.name = name;
            c.principal.kind = PrincipalKind::User;
            c.password = pw;
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::User, cancel);
        };
        const auto grantServer = [&](const ServerPrincipal &p, const QString &priv) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Server;
            c.principal = p;
            c.privilege = priv;
            applyChange(*adminDb, admin, c, cancel);
        };
        const auto grantObj = [&](const ServerPrincipal &p, AccountScope sc, const QString &obj, const QString &priv) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = sc;
            c.principal = p;
            c.schema = owner;
            c.object = obj;
            c.privilege = priv;
            applyChange(*adminDb, admin, c, cancel);
        };
        const auto grantMem = [&](const ServerPrincipal &u, const QString &r) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Membership;
            c.principal = u;
            c.object = r;
            applyChange(*adminDb, admin, c, cancel);
        };

        const ServerPrincipal rRo = makeRole(roleRo);
        const ServerPrincipal rRw = makeRole(roleRw);
        const ServerPrincipal rDdl = makeRole(roleDdl);
        const ServerPrincipal uRo = makeUser(userRo, pw1);
        const ServerPrincipal uRw = makeUser(userRw, pw1);
        const ServerPrincipal uDdl = makeUser(userDdl, pw1);

        grantServer(rRo, QStringLiteral("CREATE SESSION"));
        grantObj(rRo, AccountScope::Relation, tbl, QStringLiteral("SELECT"));

        grantServer(rRw, QStringLiteral("CREATE SESSION"));
        grantObj(rRw, AccountScope::Relation, tbl, QStringLiteral("SELECT"));
        grantObj(rRw, AccountScope::Relation, tbl, QStringLiteral("INSERT"));
        grantObj(rRw, AccountScope::Relation, tbl, QStringLiteral("UPDATE"));
        grantObj(rRw, AccountScope::Relation, tbl, QStringLiteral("DELETE"));
        grantObj(rRw, AccountScope::Routine, proc, QStringLiteral("EXECUTE"));

        grantServer(rDdl, QStringLiteral("CREATE SESSION"));
        grantServer(rDdl, QStringLiteral("CREATE TABLE"));
        grantServer(rDdl, QStringLiteral("CREATE VIEW"));
        execMustSucceed(*adminDb, QStringLiteral("ALTER USER \"%1\" QUOTA UNLIMITED ON USERS").arg(userDdl), cancel);

        grantMem(uRo, roleRo);
        grantMem(uRw, roleRw);
        grantMem(uDdl, roleDdl);

        // RO analyst reconnect.
        const ConnectionProfile pRo = asUserProfile(admin, userRo, pw1);
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY2(roDb && roDb->healthy(), "Oracle RO connect unhealthy");
            const auto qr = roDb->execute(QStringLiteral("SELECT ID, LABEL FROM %1 ORDER BY ID").arg(qTbl), rbacLimits(), cancel);
            QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 2, qPrintable(qr.error));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (9, 'bad')").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("DELETE FROM %1 WHERE ID = 1").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        // RW app reconnect (including EXECUTE procedure).
        const ConnectionProfile pRw = asUserProfile(admin, userRw, pw1);
        {
            auto rwDb = connectDatabase(pRw);
            QVERIFY2(rwDb && rwDb->healthy(), "Oracle RW connect unhealthy");
            execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (3, 'rw-ok')").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("UPDATE %1 SET LABEL='rw-upd' WHERE ID=3").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("DELETE FROM %1 WHERE ID=3").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("COMMIT"), cancel);
            execDefMustSucceed(*rwDb, QStringLiteral("DECLARE V NUMBER; BEGIN %1(V); END;").arg(qProc), cancel, QStringLiteral("CALL PROCEDURE"));

            QVERIFY(execWasDenied(*rwDb, QStringLiteral("ALTER TABLE %1 ADD (EXTRA_C NUMBER)").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*rwDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        // DDL dev reconnect.
        const ConnectionProfile pDdl = asUserProfile(admin, userDdl, pw1);
        {
            auto ddlDb = connectDatabase(pDdl);
            QVERIFY2(ddlDb && ddlDb->healthy(), "Oracle DDL connect unhealthy");
            const QString ownTbl = QStringLiteral("\"%1\".\"DEV_TMP\"").arg(userDdl);
            const QString ownView = QStringLiteral("\"%1\".\"V_DEV_TMP\"").arg(userDdl);
            execMustSucceed(*ddlDb, QStringLiteral("CREATE TABLE %1 (K NUMBER PRIMARY KEY)").arg(ownTbl), cancel);
            execMustSucceed(*ddlDb, QStringLiteral("ALTER TABLE %1 ADD (V VARCHAR2(16))").arg(ownTbl), cancel);
            execMustSucceed(*ddlDb, QStringLiteral("CREATE VIEW %1 AS SELECT K FROM %2").arg(ownView, ownTbl), cancel);
            execMustSucceed(*ddlDb, QStringLiteral("DROP VIEW %1").arg(ownView), cancel);
            execMustSucceed(*ddlDb, QStringLiteral("DROP TABLE %1 PURGE").arg(ownTbl), cancel);

            QVERIFY(execWasDenied(*ddlDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        // Disable -> Enable -> Password rotate -> Revoke SELECT.
        ServerAccountChange dis;
        dis.action = AccountAction::Disable;
        dis.principal = uRo;
        applyChange(*adminDb, admin, dis, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Locked Oracle user should fail login");

        ServerAccountChange en;
        en.action = AccountAction::Enable;
        en.principal = uRo;
        applyChange(*adminDb, admin, en, cancel);
        auto roDb = connectDatabase(pRo);
        QVERIFY2(roDb && roDb->healthy(), "Unlocked Oracle user should connect");

        ServerAccountChange pwd;
        pwd.action = AccountAction::Password;
        pwd.principal = uRo;
        pwd.password = pw2;
        applyChange(*adminDb, admin, pwd, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Old Oracle password should fail");
        const ConnectionProfile pRo2 = asUserProfile(admin, userRo, pw2);
        auto roDb2 = connectDatabase(pRo2);
        QVERIFY2(roDb2 && roDb2->healthy(), "New Oracle password should connect");

        ServerAccountChange rev;
        rev.action = AccountAction::Revoke;
        rev.scope = AccountScope::Relation;
        rev.principal = rRo;
        rev.schema = owner;
        rev.object = tbl;
        rev.privilege = QStringLiteral("SELECT");
        applyChange(*adminDb, admin, rev, cancel);
        QVERIFY2(execWasDenied(*roDb2, QStringLiteral("SELECT ID FROM %1").arg(qTbl), cancel),
                 "Revoked Oracle SELECT should be denied");
    }

    void rbac02OpenGauss() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_OPENGAUSS", DatabaseKind::OpenGauss,
                                             QStringLiteral("gaussdb"), QStringLiteral("postgres"));
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_OPENGAUSS_PORT not set");
        runPostgresFamilyRbacSuite(*adminOpt, true);
    }

    void rbac03PostgreSQL() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_PG", DatabaseKind::PostgreSQL,
                                             QStringLiteral("postgres"), QStringLiteral("postgres"));
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_PG_PORT not set");
        runPostgresFamilyRbacSuite(*adminOpt, false);
    }

    void rbac04MySQL() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_MYSQL", DatabaseKind::MySQL,
                                             QStringLiteral("root"), QStringLiteral("mysql"));
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_MYSQL_PORT not set");
        const ConnectionProfile admin = *adminOpt;
        const Cancellation cancel = cancellation();
        auto adminDb = connectDatabase(admin);
        QVERIFY2(adminDb && adminDb->healthy(), "MySQL admin connect unhealthy");

        const QString tag = randomTag();
        const QString dbName = QStringLiteral("q_rbac_") + tag;
        const QString tbl = QStringLiteral("items");
        const QString qTbl = QStringLiteral("`%1`.`%2`").arg(dbName, tbl);
        const QString roleRo = QStringLiteral("q_r_ro_") + tag;
        const QString roleRw = QStringLiteral("q_r_rw_") + tag;
        const QString userRo = QStringLiteral("q_u_ro_") + tag;
        const QString userRw = QStringLiteral("q_u_rw_") + tag;
        const QString pw1 = randomStrongPassword(tag);
        const QString pw2 = randomStrongPassword(tag + QStringLiteral("M"));

        const auto cleanup = qScopeGuard([&] {
            dropPrincipalBestEffort(*adminDb, admin, userRo, PrincipalKind::User, QStringLiteral("%"), cancel);
            dropPrincipalBestEffort(*adminDb, admin, userRw, PrincipalKind::User, QStringLiteral("%"), cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRo, PrincipalKind::Role, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRw, PrincipalKind::Role, {}, cancel);
            execBestEffort(*adminDb, QStringLiteral("DROP DATABASE IF EXISTS `%1`").arg(dbName), cancel);
        });

        execMustSucceed(*adminDb, QStringLiteral("CREATE DATABASE `%1`").arg(dbName), cancel);
        execMustSucceed(*adminDb, QStringLiteral("CREATE TABLE %1 (id INT PRIMARY KEY, label VARCHAR(64))").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 VALUES (1, 'a'), (2, 'b')").arg(qTbl), cancel);

        const auto makeRole = [&](const QString &name) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal = {name, {}, PrincipalKind::Role};
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::Role, cancel);
        };
        const auto makeUser = [&](const QString &name, const QString &pw) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal = {name, QStringLiteral("%"), PrincipalKind::User};
            c.password = pw;
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::User, cancel);
        };
        const auto grantTbl = [&](const ServerPrincipal &p, const QString &priv) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Relation;
            c.principal = p;
            c.schema = dbName;
            c.object = tbl;
            c.privilege = priv;
            applyChange(*adminDb, admin, c, cancel);
        };
        const auto grantMem = [&](const ServerPrincipal &u, const QString &r) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Membership;
            c.principal = u;
            c.object = r;
            c.extra = QStringLiteral("%");
            applyChange(*adminDb, admin, c, cancel);
        };

        const ServerPrincipal rRo = makeRole(roleRo);
        const ServerPrincipal rRw = makeRole(roleRw);
        const ServerPrincipal uRo = makeUser(userRo, pw1);
        const ServerPrincipal uRw = makeUser(userRw, pw1);

        grantTbl(rRo, QStringLiteral("SELECT"));
        grantTbl(rRw, QStringLiteral("SELECT"));
        grantTbl(rRw, QStringLiteral("INSERT"));
        grantTbl(rRw, QStringLiteral("UPDATE"));
        grantTbl(rRw, QStringLiteral("DELETE"));
        grantMem(uRo, roleRo);
        grantMem(uRw, roleRw);
        execMustSucceed(*adminDb, buildMysqlSetDefaultRoleSql(QStringLiteral("'%1'@'%'").arg(userRo), QStringList{}, true, false), cancel);
        execMustSucceed(*adminDb, buildMysqlSetDefaultRoleSql(QStringLiteral("'%1'@'%'").arg(userRw), QStringList{}, true, false), cancel);

        ConnectionProfile pRo = asUserProfile(admin, userRo, pw1, dbName);
        pRo.tls = true;
        pRo.ssl.verification = SslVerification::Encryption;
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY2(roDb && roDb->healthy(), "MySQL RO connect unhealthy");
            const auto qr = roDb->execute(QStringLiteral("SELECT id FROM %1").arg(qTbl), rbacLimits(), cancel);
            QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 2, qPrintable(qr.error));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("INSERT INTO %1 VALUES (9, 'bad')").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        ConnectionProfile pRw = asUserProfile(admin, userRw, pw1, dbName);
        pRw.tls = true;
        pRw.ssl.verification = SslVerification::Encryption;
        {
            auto rwDb = connectDatabase(pRw);
            QVERIFY2(rwDb && rwDb->healthy(), "MySQL RW connect unhealthy");
            execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 VALUES (3, 'ok')").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("DELETE FROM %1 WHERE id=3").arg(qTbl), cancel);
            QVERIFY(execWasDenied(*rwDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        ServerAccountChange pwd;
        pwd.action = AccountAction::Password;
        pwd.principal = uRo;
        pwd.password = pw2;
        applyChange(*adminDb, admin, pwd, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Old MySQL password should fail");
        ConnectionProfile pRo2 = asUserProfile(admin, userRo, pw2, dbName);
        pRo2.tls = true;
        pRo2.ssl.verification = SslVerification::Encryption;
        auto roDb2 = connectDatabase(pRo2);
        QVERIFY2(roDb2 && roDb2->healthy(), "New MySQL password should connect");

        ServerAccountChange rev;
        rev.action = AccountAction::Revoke;
        rev.scope = AccountScope::Relation;
        rev.principal = rRo;
        rev.schema = dbName;
        rev.object = tbl;
        rev.privilege = QStringLiteral("SELECT");
        applyChange(*adminDb, admin, rev, cancel);
        QVERIFY2(execWasDenied(*roDb2, QStringLiteral("SELECT id FROM %1").arg(qTbl), cancel),
                 "Revoked MySQL SELECT should be denied");
    }

    void rbac05SQLServer() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_SQLSERVER", DatabaseKind::SQLServer,
                                             QStringLiteral("sa"), QStringLiteral("master"));
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_SQLSERVER_PORT not set");
        const ConnectionProfile admin = *adminOpt;
        const Cancellation cancel = cancellation();
        auto adminDb = connectDatabase(admin);
        QVERIFY2(adminDb && adminDb->healthy(), "SQL Server admin connect unhealthy");

        const QString tag = randomTag();
        const QString schema = QStringLiteral("q_rbac_") + tag;
        const QString tbl = QStringLiteral("items");
        const QString qTbl = QStringLiteral("[%1].[%2]").arg(schema, tbl);
        const QString roleRo = QStringLiteral("q_r_ro_") + tag;
        const QString roleRw = QStringLiteral("q_r_rw_") + tag;
        const QString userRo = QStringLiteral("q_u_ro_") + tag;
        const QString userRw = QStringLiteral("q_u_rw_") + tag;
        const QString pw1 = randomStrongPassword(tag);

        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*adminDb, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTbl), cancel);
            dropPrincipalBestEffort(*adminDb, admin, userRo, PrincipalKind::User, {}, cancel, AccountRealm::Database);
            dropPrincipalBestEffort(*adminDb, admin, userRw, PrincipalKind::User, {}, cancel, AccountRealm::Database);
            dropPrincipalBestEffort(*adminDb, admin, roleRo, PrincipalKind::Role, {}, cancel, AccountRealm::Database);
            dropPrincipalBestEffort(*adminDb, admin, roleRw, PrincipalKind::Role, {}, cancel, AccountRealm::Database);
            dropPrincipalBestEffort(*adminDb, admin, userRo, PrincipalKind::User, {}, cancel, AccountRealm::Instance);
            dropPrincipalBestEffort(*adminDb, admin, userRw, PrincipalKind::User, {}, cancel, AccountRealm::Instance);
            execBestEffort(*adminDb, QStringLiteral("DROP SCHEMA IF EXISTS [%1]").arg(schema), cancel);
        });

        execMustSucceed(*adminDb, QStringLiteral("CREATE SCHEMA [%1]").arg(schema), cancel);
        execMustSucceed(*adminDb, QStringLiteral("CREATE TABLE %1 (id INT PRIMARY KEY, label NVARCHAR(64))").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 VALUES (1, N'a'), (2, N'b')").arg(qTbl), cancel);

        const auto makeLoginAndUser = [&](const QString &name) -> ServerPrincipal {
            ServerAccountChange login;
            login.action = AccountAction::Create;
            login.realm = AccountRealm::Instance;
            login.principal = {name, {}, PrincipalKind::User};
            login.password = pw1;
            applyChange(*adminDb, admin, login, cancel);

            ServerAccountChange dbUser;
            dbUser.action = AccountAction::Create;
            dbUser.realm = AccountRealm::Database;
            dbUser.principal = {name, {}, PrincipalKind::User};
            dbUser.extra = name;
            applyChange(*adminDb, admin, dbUser, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::User, cancel, AccountRealm::Database);
        };
        const auto makeRole = [&](const QString &name) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.realm = AccountRealm::Database;
            c.principal = {name, {}, PrincipalKind::Role};
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::Role, cancel, AccountRealm::Database);
        };
        const auto grantObj = [&](const ServerPrincipal &p, const QString &priv, AccountAction act = AccountAction::Grant) {
            ServerAccountChange c;
            c.action = act;
            c.realm = AccountRealm::Database;
            c.scope = AccountScope::Relation;
            c.principal = p;
            c.schema = schema;
            c.object = tbl;
            c.privilege = priv;
            applyChange(*adminDb, admin, c, cancel);
        };
        const auto grantMem = [&](const ServerPrincipal &u, const QString &r) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.realm = AccountRealm::Database;
            c.scope = AccountScope::Membership;
            c.principal = u;
            c.object = r;
            applyChange(*adminDb, admin, c, cancel);
        };

        const ServerPrincipal rRo = makeRole(roleRo);
        const ServerPrincipal rRw = makeRole(roleRw);
        const ServerPrincipal uRo = makeLoginAndUser(userRo);
        const ServerPrincipal uRw = makeLoginAndUser(userRw);

        grantObj(rRo, QStringLiteral("SELECT"));
        grantObj(rRw, QStringLiteral("SELECT"));
        grantObj(rRw, QStringLiteral("INSERT"));
        grantObj(rRw, QStringLiteral("UPDATE"));
        grantObj(rRw, QStringLiteral("DELETE"));
        grantMem(uRo, roleRo);
        grantMem(uRw, roleRw);

        const ConnectionProfile pRo = asUserProfile(admin, userRo, pw1);
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY2(roDb && roDb->healthy(), "SQL Server RO connect unhealthy");
            const auto qr = roDb->execute(QStringLiteral("SELECT id FROM %1").arg(qTbl), rbacLimits(), cancel);
            QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 2, qPrintable(qr.error));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("INSERT INTO %1 VALUES (9, N'bad')").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        // Explicit DENY SELECT overrides inherited role GRANT.
        grantObj(uRo, QStringLiteral("SELECT"), AccountAction::Deny);
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY(roDb && roDb->healthy());
            QVERIFY2(execWasDenied(*roDb, QStringLiteral("SELECT id FROM %1").arg(qTbl), cancel),
                     "SQL Server DENY SELECT must override role GRANT");
        }

        const ConnectionProfile pRw = asUserProfile(admin, userRw, pw1);
        {
            auto rwDb = connectDatabase(pRw);
            QVERIFY2(rwDb && rwDb->healthy(), "SQL Server RW connect unhealthy");
            execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 VALUES (3, N'ok')").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("DELETE FROM %1 WHERE id = 3").arg(qTbl), cancel);
            QVERIFY(execWasDenied(*rwDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }
    }

    void rbac06Doris() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_DORIS", DatabaseKind::Doris,
                                             QStringLiteral("root"), QString{});
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_DORIS_PORT not set");
        const ConnectionProfile admin = *adminOpt;
        const Cancellation cancel = cancellation();
        auto adminDb = connectDatabase(admin);
        QVERIFY2(adminDb && adminDb->healthy(), "Doris admin connect unhealthy");

        const QString tag = randomTag();
        const QString dbName = QStringLiteral("q_rbac_") + tag;
        const QString tbl = QStringLiteral("items");
        const QString qTbl = QStringLiteral("`%1`.`%2`").arg(dbName, tbl);
        const QString roleRo = QStringLiteral("q_r_ro_") + tag;
        const QString roleRw = QStringLiteral("q_r_rw_") + tag;
        const QString userRo = QStringLiteral("q_u_ro_") + tag;
        const QString userRw = QStringLiteral("q_u_rw_") + tag;
        const QString pw1 = randomStrongPassword(tag);
        const QString pw2 = randomStrongPassword(tag + QStringLiteral("D"));

        const auto cleanup = qScopeGuard([&] {
            dropPrincipalBestEffort(*adminDb, admin, userRo, PrincipalKind::User, QStringLiteral("%"), cancel);
            dropPrincipalBestEffort(*adminDb, admin, userRw, PrincipalKind::User, QStringLiteral("%"), cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRo, PrincipalKind::Role, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRw, PrincipalKind::Role, {}, cancel);
            execBestEffort(*adminDb, QStringLiteral("DROP DATABASE IF EXISTS `%1`").arg(dbName), cancel);
        });

        execMustSucceed(*adminDb, QStringLiteral("CREATE DATABASE `%1`").arg(dbName), cancel);
        const QString createDorisSql =
            QStringLiteral("CREATE TABLE %1 (id INT NOT NULL, label VARCHAR(64)) "
                           "UNIQUE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 1 "
                           "PROPERTIES (\"replication_num\" = \"1\")").arg(qTbl);
        for (int attempt = 0; attempt < 30; ++attempt) {
            QString err;
            try {
                const auto r = adminDb->execute(createDorisSql, rbacLimits(), cancel);
                err = r.error;
            } catch (const std::exception &ex) {
                err = QString::fromUtf8(ex.what());
            }
            if (err.isEmpty())
                break;
            if (!err.contains(QStringLiteral("available backend num is 0"), Qt::CaseInsensitive) || attempt == 29)
                throw std::runtime_error(err.toStdString());
            QThread::msleep(2000);
        }
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 VALUES (1, 'a'), (2, 'b')").arg(qTbl), cancel);

        const auto makeRole = [&](const QString &name) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal = {name, {}, PrincipalKind::Role};
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::Role, cancel);
        };
        const auto makeUser = [&](const QString &name, const QString &pw) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal = {name, QStringLiteral("%"), PrincipalKind::User};
            c.password = pw;
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::User, cancel);
        };
        const auto grantTbl = [&](const ServerPrincipal &p, const QString &priv) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Relation;
            c.principal = p;
            c.schema = dbName;
            c.object = tbl;
            c.privilege = priv;
            applyChange(*adminDb, admin, c, cancel);
        };
        const auto grantMem = [&](const ServerPrincipal &u, const QString &r) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Membership;
            c.principal = u;
            c.object = r;
            applyChange(*adminDb, admin, c, cancel);
        };

        const ServerPrincipal rRo = makeRole(roleRo);
        const ServerPrincipal rRw = makeRole(roleRw);
        const ServerPrincipal uRo = makeUser(userRo, pw1);
        const ServerPrincipal uRw = makeUser(userRw, pw1);

        grantTbl(rRo, QStringLiteral("SELECT_PRIV"));
        grantTbl(rRw, QStringLiteral("SELECT_PRIV"));
        grantTbl(rRw, QStringLiteral("LOAD_PRIV"));
        grantMem(uRo, roleRo);
        grantMem(uRw, roleRw);

        const ConnectionProfile pRo = asUserProfile(admin, userRo, pw1, dbName);
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY2(roDb && roDb->healthy(), "Doris RO connect unhealthy");
            const auto qr = roDb->execute(QStringLiteral("SELECT id FROM %1").arg(qTbl), rbacLimits(), cancel);
            QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 2, qPrintable(qr.error));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("INSERT INTO %1 VALUES (9, 'bad')").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        const ConnectionProfile pRw = asUserProfile(admin, userRw, pw1, dbName);
        {
            auto rwDb = connectDatabase(pRw);
            QVERIFY2(rwDb && rwDb->healthy(), "Doris RW connect unhealthy");
            execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 VALUES (3, 'ok')").arg(qTbl), cancel);
            QVERIFY(execWasDenied(*rwDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        ServerAccountChange pwd;
        pwd.action = AccountAction::Password;
        pwd.principal = uRo;
        pwd.password = pw2;
        applyChange(*adminDb, admin, pwd, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Old Doris password should fail");
        const ConnectionProfile pRo2 = asUserProfile(admin, userRo, pw2, dbName);
        auto roDb2 = connectDatabase(pRo2);
        QVERIFY2(roDb2 && roDb2->healthy(), "New Doris password should connect");

        ServerAccountChange rev;
        rev.action = AccountAction::Revoke;
        rev.scope = AccountScope::Relation;
        rev.principal = rRo;
        rev.schema = dbName;
        rev.object = tbl;
        rev.privilege = QStringLiteral("SELECT_PRIV");
        applyChange(*adminDb, admin, rev, cancel);
        QVERIFY2(execWasDenied(*roDb2, QStringLiteral("SELECT id FROM %1").arg(qTbl), cancel),
                 "Revoked Doris SELECT_PRIV should be denied");
    }

    void rbac07Dameng() {
        const auto adminOpt = loadEnvProfile("QUESAIL_LIVE_DAMENG", DatabaseKind::Dameng,
                                             QStringLiteral("SYSDBA"), QStringLiteral(""));
        if (!adminOpt.has_value())
            QSKIP("QUESAIL_LIVE_DAMENG_PORT not set");
        const ConnectionProfile admin = *adminOpt;
        const Cancellation cancel = cancellation();
        auto adminDb = connectDatabase(admin);
        QVERIFY2(adminDb && adminDb->healthy(), "Dameng admin connect unhealthy");

        const QString tag = randomTag().toUpper();
        const QString owner = admin.user.trimmed().toUpper();
        const QString tbl = QStringLiteral("QRBAC_TBL_") + tag;
        const QString qTbl = QStringLiteral("\"%1\".\"%2\"").arg(owner, tbl);
        const QString roleRo = QStringLiteral("QRBAC_RO_") + tag;
        const QString roleRw = QStringLiteral("QRBAC_RW_") + tag;
        const QString userRo = QStringLiteral("QRBAC_URO_") + tag;
        const QString userRw = QStringLiteral("QRBAC_URW_") + tag;
        const QString pw1 = randomStrongPassword(tag);
        const QString pw2 = randomStrongPassword(tag + QStringLiteral("D"));

        const auto cleanup = qScopeGuard([&] {
            execBestEffort(*adminDb, QStringLiteral("DROP USER \"%1\" CASCADE").arg(userRo), cancel);
            execBestEffort(*adminDb, QStringLiteral("DROP USER \"%1\" CASCADE").arg(userRw), cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRo, PrincipalKind::Role, {}, cancel);
            dropPrincipalBestEffort(*adminDb, admin, roleRw, PrincipalKind::Role, {}, cancel);
            execBestEffort(*adminDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel);
        });

        execMustSucceed(*adminDb, QStringLiteral("CREATE TABLE %1 (ID INT PRIMARY KEY, LABEL VARCHAR2(64))").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (1, 'dm-row-1')").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (2, 'dm-row-2')").arg(qTbl), cancel);
        execMustSucceed(*adminDb, QStringLiteral("COMMIT"), cancel);

        const auto makeRole = [&](const QString &name) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal.name = name;
            c.principal.kind = PrincipalKind::Role;
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::Role, cancel);
        };
        const auto makeUser = [&](const QString &name, const QString &pw) -> ServerPrincipal {
            ServerAccountChange c;
            c.action = AccountAction::Create;
            c.principal.name = name;
            c.principal.kind = PrincipalKind::User;
            c.password = pw;
            applyChange(*adminDb, admin, c, cancel);
            return findPrincipal(*adminDb, admin, name, PrincipalKind::User, cancel);
        };
        const auto grantObj = [&](const ServerPrincipal &p, const QString &priv) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Relation;
            c.principal = p;
            c.schema = owner;
            c.object = tbl;
            c.privilege = priv;
            applyChange(*adminDb, admin, c, cancel);
        };
        const auto grantMem = [&](const ServerPrincipal &u, const QString &r) {
            ServerAccountChange c;
            c.action = AccountAction::Grant;
            c.scope = AccountScope::Membership;
            c.principal = u;
            c.object = r;
            applyChange(*adminDb, admin, c, cancel);
        };

        const ServerPrincipal rRo = makeRole(roleRo);
        const ServerPrincipal rRw = makeRole(roleRw);
        const ServerPrincipal uRo = makeUser(userRo, pw1);
        const ServerPrincipal uRw = makeUser(userRw, pw1);

        grantObj(rRo, QStringLiteral("SELECT"));
        grantObj(rRw, QStringLiteral("SELECT"));
        grantObj(rRw, QStringLiteral("INSERT"));
        grantObj(rRw, QStringLiteral("UPDATE"));
        grantObj(rRw, QStringLiteral("DELETE"));
        grantMem(uRo, roleRo);
        grantMem(uRw, roleRw);

        const ConnectionProfile pRo = asUserProfile(admin, userRo, pw1);
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY2(roDb && roDb->healthy(), "Dameng RO connect unhealthy");
            const auto qr = roDb->execute(QStringLiteral("SELECT ID, LABEL FROM %1 ORDER BY ID").arg(qTbl), rbacLimits(), cancel);
            QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 2, qPrintable(qr.error));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (9, 'bad')").arg(qTbl), cancel));
            QVERIFY(execWasDenied(*roDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        const ConnectionProfile pRw = asUserProfile(admin, userRw, pw1);
        {
            auto rwDb = connectDatabase(pRw);
            QVERIFY2(rwDb && rwDb->healthy(), "Dameng RW connect unhealthy");
            execMustSucceed(*rwDb, QStringLiteral("INSERT INTO %1 (ID, LABEL) VALUES (3, 'rw-ok')").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("DELETE FROM %1 WHERE ID = 3").arg(qTbl), cancel);
            execMustSucceed(*rwDb, QStringLiteral("COMMIT"), cancel);
            QVERIFY(execWasDenied(*rwDb, QStringLiteral("DROP TABLE %1").arg(qTbl), cancel));
        }

        ServerAccountChange dis;
        dis.action = AccountAction::Disable;
        dis.principal = uRo;
        applyChange(*adminDb, admin, dis, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Locked Dameng user should fail login");

        ServerAccountChange en;
        en.action = AccountAction::Enable;
        en.principal = uRo;
        applyChange(*adminDb, admin, en, cancel);
        {
            auto roDb = connectDatabase(pRo);
            QVERIFY2(roDb && roDb->healthy(), "Unlocked Dameng user should connect");
        }

        ServerAccountChange pwd;
        pwd.action = AccountAction::Password;
        pwd.principal = uRo;
        pwd.password = pw2;
        applyChange(*adminDb, admin, pwd, cancel);
        QVERIFY2(connectAndProbeFails(pRo, cancel), "Old Dameng password should fail");
        const ConnectionProfile pRo2 = asUserProfile(admin, userRo, pw2);
        auto roDb2 = connectDatabase(pRo2);
        QVERIFY2(roDb2 && roDb2->healthy(), "New Dameng password should connect");

        ServerAccountChange rev;
        rev.action = AccountAction::Revoke;
        rev.scope = AccountScope::Relation;
        rev.principal = rRo;
        rev.schema = owner;
        rev.object = tbl;
        rev.privilege = QStringLiteral("SELECT");
        applyChange(*adminDb, admin, rev, cancel);
        QVERIFY2(execWasDenied(*roDb2, QStringLiteral("SELECT ID FROM %1").arg(qTbl), cancel),
                 "Revoked Dameng SELECT should be denied");
    }
};

QTEST_GUILESS_MAIN(LiveRbacOpsTest)
#include "live_rbac_ops_test.moc"
