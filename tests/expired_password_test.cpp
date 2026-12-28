// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "expired_password_dialog.hpp"
#include "quesail/app_logger.hpp"
#include "quesail/expired_password.hpp"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTest>
#include <QtTest>
#include <atomic>

using namespace quesail;

class ExpiredPasswordTest final : public QObject {
    Q_OBJECT

  private slots:
    void detectSupportAcrossAllEngines();
    void validateInputsAndSandboxSqlBuilders();
    void loggerRedactsNewPasswordProperties();
    void expiredPasswordDialogUxAndRetry();
};

void ExpiredPasswordTest::detectSupportAcrossAllEngines() {
    ConnectionProfile p;

    // 1. Oracle OCI & JDBC Thin
    p.driver = DatabaseKind::Oracle;
    p.oracle.externalAuthentication = false;
    auto res = detectExpiredPasswordSupport(p, QStringLiteral("ORA-28001: the password has expired"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::Handshake);

    p.oracle.driverMode = OracleDriverMode::Thin;
    res = detectExpiredPasswordSupport(p, QStringLiteral("ORA-28001: the password has expired"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::Handshake);

    p.oracle.externalAuthentication = true;
    res = detectExpiredPasswordSupport(p, QStringLiteral("ORA-28001: the password has expired"));
    QVERIFY(!res.supported);
    QVERIFY(!res.reason.isEmpty());
    p.oracle.externalAuthentication = false;

    // Non-expired Oracle error
    res = detectExpiredPasswordSupport(p, QStringLiteral("ORA-01017: invalid username/password; logon denied"));
    QVERIFY(!res.supported);

    // 2. MySQL family
    for (DatabaseKind kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB,
                              DatabaseKind::OceanBase, DatabaseKind::Doris, DatabaseKind::StarRocks}) {
        p = ConnectionProfile{};
        p.driver = kind;
        res = detectExpiredPasswordSupport(p, QStringLiteral("ERROR 1820 (HY000): You must reset your password"));
        QVERIFY(res.supported);
        QCOMPARE(res.strategy, ExpiredPasswordStrategy::SandboxSql);
        res = detectExpiredPasswordSupport(p, QStringLiteral("ERROR 1862 (HY000): Your password has expired"));
        QVERIFY(res.supported);
        res = detectExpiredPasswordSupport(p, QStringLiteral("ERROR 1045 (28000): Access denied for user"));
        QVERIFY(!res.supported);
    }

    // 3. OceanBase Oracle
    p = ConnectionProfile{};
    p.driver = DatabaseKind::OceanBaseOracle;
    res = detectExpiredPasswordSupport(p, QStringLiteral("ORA-28001: the password has expired"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::SandboxSql);

    // 4. SQL Server ODBC vs JDBC Thin vs Integrated Auth
    p = ConnectionProfile{};
    p.driver = DatabaseKind::SQLServer;
    p.advanced.sqlServerDriverMode = SqlServerDriverMode::Odbc;
    p.advanced.sqlServerAuthMode = SqlServerAuthMode::SqlPassword;
    res = detectExpiredPasswordSupport(p, QStringLiteral("Login failed for user 'sa'. Reason: The password of the account has expired. (18487)"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::Handshake);
    res = detectExpiredPasswordSupport(p, QStringLiteral("Error 18488: user must change password"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::Handshake);

    p.advanced.sqlServerDriverMode = SqlServerDriverMode::JdbcThin;
    res = detectExpiredPasswordSupport(p, QStringLiteral("Error 18487: password of the account has expired"));
    QVERIFY(!res.supported);
    QVERIFY(res.reason.contains(QStringLiteral("ODBC")));

    p.advanced.sqlServerDriverMode = SqlServerDriverMode::Odbc;
    p.advanced.sqlServerAuthMode = SqlServerAuthMode::WindowsIntegrated;
    res = detectExpiredPasswordSupport(p, QStringLiteral("Error 18487: password has expired"));
    QVERIFY(!res.supported);
    QVERIFY(!res.reason.isEmpty());

    // 5. IBM Db2
    p = ConnectionProfile{};
    p.driver = DatabaseKind::Db2;
    res = detectExpiredPasswordSupport(p, QStringLiteral("SQL30082N  Security processing failed with reason \"1\" (\"PASSWORD EXPIRED\")."));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::Handshake);

    // 6. SAP HANA
    p = ConnectionProfile{};
    p.driver = DatabaseKind::SapHana;
    res = detectExpiredPasswordSupport(p, QStringLiteral("SQL error 414: user is forced to change password"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::SandboxSql);

    // 7. Dameng DM8
    p = ConnectionProfile{};
    p.driver = DatabaseKind::Dameng;
    res = detectExpiredPasswordSupport(p, QStringLiteral("[-2505]: 口令已过期"));
    QVERIFY(res.supported);
    QCOMPARE(res.strategy, ExpiredPasswordStrategy::SandboxSql);

    // 8. openGauss / GaussDB / Kingbase / Vastbase / HighGo
    for (DatabaseKind kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                              DatabaseKind::Kingbase, DatabaseKind::Vastbase, DatabaseKind::HighGo}) {
        p = ConnectionProfile{};
        p.driver = kind;
        res = detectExpiredPasswordSupport(p, QStringLiteral("FATAL: The password has expired, please change it."));
        QVERIFY(res.supported);
        QCOMPARE(res.strategy, ExpiredPasswordStrategy::SandboxSql);
        res = detectExpiredPasswordSupport(p, QStringLiteral("FATAL: initial password must be changed"));
        QVERIFY(res.supported);
    }

    // 9. Native PostgreSQL / Redis / MongoDB / SQLite unsupported
    for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::Redis,
                              DatabaseKind::MongoDb, DatabaseKind::SQLite}) {
        p = ConnectionProfile{};
        p.driver = kind;
        res = detectExpiredPasswordSupport(p, QStringLiteral("password authentication failed for user"));
        QVERIFY(!res.supported);
    }

    // 10. HTTP tunnel rejected cleanly
    p = ConnectionProfile{};
    p.driver = DatabaseKind::MySQL;
    p.http.enabled = true;
    res = detectExpiredPasswordSupport(p, QStringLiteral("ERROR 1820: must reset your password"));
    QVERIFY(!res.supported);
    QVERIFY(!res.reason.isEmpty());
}

void ExpiredPasswordTest::validateInputsAndSandboxSqlBuilders() {
    QString err;
    QVERIFY(!validateExpiredPasswordInputs(QStringLiteral("old"), QString{}, QString{}, &err));
    QVERIFY(!validateExpiredPasswordInputs(QStringLiteral("old"), QStringLiteral("a"), QStringLiteral("b"), &err));
    QVERIFY(!validateExpiredPasswordInputs(QStringLiteral("same"), QStringLiteral("same"), QStringLiteral("same"), &err));
    QVERIFY(!validateExpiredPasswordInputs(QStringLiteral("old"), QString::fromLatin1("a\0b", 3), QString::fromLatin1("a\0b", 3), &err));
    QVERIFY(validateExpiredPasswordInputs(QStringLiteral("old1"), QStringLiteral("new2"), QStringLiteral("new2"), &err));

    // MySQL escaping
    const QString mysqlSql = buildSandboxExpiredPasswordSql(
        DatabaseKind::MySQL, QStringLiteral("root"), QStringLiteral("old"), QStringLiteral("p'a\\ss"));
    QCOMPARE(mysqlSql, QStringLiteral("ALTER USER USER() IDENTIFIED BY 'p''a\\\\ss'"));

    // OceanBase Oracle
    const QString obSql = buildSandboxExpiredPasswordSql(
        DatabaseKind::OceanBaseOracle, QStringLiteral("SCOTT"), QStringLiteral("old"), QStringLiteral("NewPass#1"));
    QCOMPARE(obSql, QStringLiteral("ALTER USER \"SCOTT\" IDENTIFIED BY \"NewPass#1\""));
    QVERIFY_THROWS_EXCEPTION(std::runtime_error, buildSandboxExpiredPasswordSql(
        DatabaseKind::OceanBaseOracle, QStringLiteral("SCOTT"), QStringLiteral("old"), QStringLiteral("bad\"pwd")));

    // SAP HANA
    const QString hanaSql = buildSandboxExpiredPasswordSql(
        DatabaseKind::SapHana, QStringLiteral("SYSTEM"), QStringLiteral("old"), QStringLiteral("NewHana1!"));
    QCOMPARE(hanaSql, QStringLiteral("ALTER USER \"SYSTEM\" PASSWORD \"NewHana1!\""));

    // Dameng
    const QString dmSql = buildSandboxExpiredPasswordSql(
        DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("OldDm1"), QStringLiteral("NewDm2"));
    QCOMPARE(dmSql, QStringLiteral("ALTER USER \"SYSDBA\" IDENTIFIED BY \"NewDm2\" REPLACE \"OldDm1\""));
    const QString dmNoOld = buildSandboxExpiredPasswordSql(
        DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QString{}, QStringLiteral("NewDm2"));
    QCOMPARE(dmNoOld, QStringLiteral("ALTER USER \"SYSDBA\" IDENTIFIED BY \"NewDm2\""));

    // openGauss / Kingbase single-quote escaping
    const QString ogSql = buildSandboxExpiredPasswordSql(
        DatabaseKind::OpenGauss, QStringLiteral("app_user"), QStringLiteral("o'ld"), QStringLiteral("n'ew"));
    QCOMPARE(ogSql, QStringLiteral("ALTER USER \"app_user\" IDENTIFIED BY 'n''ew' REPLACE 'o''ld'"));
}

void ExpiredPasswordTest::loggerRedactsNewPasswordProperties() {
    const QString raw = QStringLiteral("oracle.jdbc.newPassword=TopSecret123;OLDPWD=OldPass456;newPassword=Another789");
    const QString redacted = redactSecrets(raw);
    QVERIFY(!redacted.contains(QStringLiteral("TopSecret123")));
    QVERIFY(!redacted.contains(QStringLiteral("OldPass456")));
    QVERIFY(!redacted.contains(QStringLiteral("Another789")));
}

void ExpiredPasswordTest::expiredPasswordDialogUxAndRetry() {
    ConnectionProfile p;
    p.id = QStringLiteral("ora-1");
    p.name = QStringLiteral("Oracle Prod");
    p.driver = DatabaseKind::Oracle;
    p.host = QStringLiteral("10.0.0.10");
    p.port = 1521;
    p.user = QStringLiteral("APP_USER");
    p.environment = ConnectionEnvironment::Production;

    std::atomic<int> calls{0};
    ui::ExpiredPasswordDialog dlg(
        p, QStringLiteral("OldPwd1"), QStringLiteral("ORA-28001: the password has expired"), nullptr,
        [&calls](const ConnectionProfile &, const QString &, const QString &newPwd, const Cancellation &) {
            calls.fetch_add(1);
            PasswordChangeResult r;
            if (newPwd == QStringLiteral("weak")) {
                r.succeeded = false;
                r.error = QStringLiteral("ORA-28003: password verification for the specified password failed");
                return r;
            }
            r.succeeded = true;
            return r;
        });

    auto *badge = dlg.findChild<QLabel *>(QStringLiteral("expiredPasswordEnvBadge"));
    auto *oldEdit = dlg.findChild<QLineEdit *>(QStringLiteral("expiredCurrentPassword"));
    auto *newEdit = dlg.findChild<QLineEdit *>(QStringLiteral("expiredNewPassword"));
    auto *cfmEdit = dlg.findChild<QLineEdit *>(QStringLiteral("expiredConfirmPassword"));
    auto *statusLbl = dlg.findChild<QLabel *>(QStringLiteral("expiredPasswordStatus"));
    auto *submitBtn = dlg.findChild<QPushButton *>(QStringLiteral("expiredPasswordSubmit"));
    QVERIFY(badge && oldEdit && newEdit && cfmEdit && statusLbl && submitBtn);
    QCOMPARE(oldEdit->text(), QStringLiteral("OldPwd1"));

    // 1. Mismatch caught locally without calling executor
    newEdit->setText(QStringLiteral("weak"));
    cfmEdit->setText(QStringLiteral("different"));
    submitBtn->click();
    QCOMPARE(calls.load(), 0);
    QVERIFY(!statusLbl->text().isEmpty());

    // 2. Server policy failure (ORA-28003) keeps dialog open with inline error
    cfmEdit->setText(QStringLiteral("weak"));
    submitBtn->click();
    QTRY_COMPARE_WITH_TIMEOUT(calls.load(), 1, 3000);
    QTRY_VERIFY_WITH_TIMEOUT(statusLbl->text().contains(QStringLiteral("ORA-28003")), 3000);
    QCOMPARE(dlg.result(), int(QDialog::Rejected));

    // 3. Compliant retry succeeds and accepts dialog
    newEdit->setText(QStringLiteral("StrongPwd#2026"));
    cfmEdit->setText(QStringLiteral("StrongPwd#2026"));
    submitBtn->click();
    QTRY_COMPARE_WITH_TIMEOUT(calls.load(), 2, 3000);
    QTRY_COMPARE_WITH_TIMEOUT(dlg.result(), int(QDialog::Accepted), 3000);
    QCOMPARE(dlg.updatedPassword(), QStringLiteral("StrongPwd#2026"));
}

QTEST_MAIN(ExpiredPasswordTest)
#include "expired_password_test.moc"
