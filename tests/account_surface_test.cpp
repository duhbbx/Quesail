// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "account_paradigm_views.hpp"
#include "account_security_tools.hpp"
#include "account_surface_spec.hpp"
#include "mysql_accounts_pane.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/ui_theme.hpp"
#include "server_accounts_pane.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>

using namespace quesail;

class AccountSurfaceTest final : public QObject {
    Q_OBJECT
private slots:
    void exhaustiveAccountEngineSurfaceInvariants();
    void batchMatrixPoolsAndReadOnlyPreset();
    void redisAclBuilderGeneratesValidRulesAndPreview();
    void kvAclBuilderEtcdAndNacosChanges();
    void clonePermissionSqlAndDiffTools();
    void permissionSearchBarHighlightsAndSteps();
    void compactStackedWidgetMatchesActivePageHeight();
    void serverAccountsPaneParadigmsAndAntiFlicker();
    void accountBannerTonesAcrossThemesAndMySqlReadOnlyBadge();
    void accountBannerExpandsForMultilineErrorsWithoutClipping();
};

void AccountSurfaceTest::exhaustiveAccountEngineSurfaceInvariants() {
    const auto engines = allAccountEngines();
    QVERIFY(engines.size() >= 45);
    for (AccountEngine engine : engines) {
        const auto spec = accountSurfaceSpec(engine, DatabaseKind::Unknown, AccountRealm::Database);
        QVERIFY(!spec.familyBadgeKey.isEmpty());
        QVERIFY(!spec.permissionsSectionTitleKey.isEmpty());
        QVERIFY(!spec.enableActionLabelKey.isEmpty());
        QVERIFY(!spec.disableActionLabelKey.isEmpty());
        QVERIFY(!spec.passwordActionLabelKey.isEmpty());
        if (engine == AccountEngine::None || engine == AccountEngine::File) {
            QCOMPARE(spec.family, AccountModelFamily::FileOrExternalIam);
            QVERIFY(!spec.showPermissionEditor);
        } else if (engine == AccountEngine::Redis) {
            QCOMPARE(spec.family, AccountModelFamily::RedisAcl);
            QVERIFY(!spec.supportsBatchPrivilegeMatrix);
        } else if (engine == AccountEngine::Etcd || engine == AccountEngine::Nacos) {
            QCOMPARE(spec.family, AccountModelFamily::KvConfigAcl);
            QVERIFY(!spec.supportsBatchPrivilegeMatrix);
        } else if (engine == AccountEngine::Mongo || engine == AccountEngine::Cassandra) {
            QCOMPARE(spec.family, AccountModelFamily::DocumentWideColumnRbac);
            QVERIFY(spec.supportsBatchPrivilegeMatrix);
            QVERIFY(spec.supportsClonePermissions);
        } else {
            QCOMPARE(spec.family, AccountModelFamily::RelationalRbac);
            if (!spec.isIgnite2 && !spec.isIgnite3)
                QVERIFY(spec.supportsBatchPrivilegeMatrix);
        }
    }

    const auto pgSpec = accountSurfaceSpec(AccountEngine::Postgres, DatabaseKind::PostgreSQL);
    QVERIFY(pgSpec.supportsPgRls);
    const auto oracleSpec = accountSurfaceSpec(AccountEngine::Oracle, DatabaseKind::Oracle);
    QCOMPARE(oracleSpec.enableActionLabelKey, QStringLiteral("解锁"));
    QCOMPARE(oracleSpec.disableActionLabelKey, QStringLiteral("锁定"));
    const auto ssInst = accountSurfaceSpec(AccountEngine::SqlServerInstance, DatabaseKind::SQLServer, AccountRealm::Instance);
    QCOMPARE(ssInst.createUserLabelKey, QStringLiteral("新建登录"));
    QVERIFY(ssInst.supportsDenyAction);
}

void AccountSurfaceTest::batchMatrixPoolsAndReadOnlyPreset() {
    AccountBatchMatrixWidget matrix;
    matrix.setPrivileges(QStringList{QStringLiteral("SELECT"), QStringLiteral("INSERT"),
                                     QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
                                     QStringLiteral("USAGE")});
    QCOMPARE(matrix.pooledCheckboxCount(), 5);
    QCOMPARE(matrix.selectedPrivileges(), QStringList{QStringLiteral("SELECT")});

    matrix.selectReadOnlyPreset();
    QCOMPARE(matrix.selectedPrivileges(), QStringList({QStringLiteral("SELECT"), QStringLiteral("USAGE")}));

    // Shrinking reuses pooled checkboxes without deleting them.
    matrix.setPrivileges(QStringList{QStringLiteral("SELECT"), QStringLiteral("DELETE")});
    QCOMPARE(matrix.pooledCheckboxCount(), 5);
    QCOMPARE(matrix.selectedPrivileges(), QStringList{QStringLiteral("SELECT")});

    ConnectionProfile pg;
    pg.driver = DatabaseKind::PostgreSQL;
    pg.database = QStringLiteral("app");
    ServerPrincipal user;
    user.name = QStringLiteral("analyst");
    user.kind = PrincipalKind::User;
    QVector<ServerAccountChange> batch;
    for (const QString &priv : QStringList{QStringLiteral("SELECT"), QStringLiteral("INSERT")}) {
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.principal = user;
        c.scope = AccountScope::Relation;
        c.schema = QStringLiteral("public");
        c.object = QStringLiteral("orders");
        c.privilege = priv;
        batch.push_back(c);
    }
    const QString preview = buildBatchAccountChangePreview(pg, batch);
    QVERIFY(preview.contains(QStringLiteral("SELECT")));
    QVERIFY(preview.contains(QStringLiteral("INSERT")));
}

void AccountSurfaceTest::redisAclBuilderGeneratesValidRulesAndPreview() {
    ServerPrincipal user;
    user.name = QStringLiteral("app_ro");
    user.kind = PrincipalKind::User;

    const auto changes = buildRedisAclChanges(
        user,
        QStringList{QStringLiteral("+@read"), QStringLiteral("-@dangerous")},
        QStringLiteral("app:*"),
        QStringLiteral("events:*"));
    QCOMPARE(changes.size(), 4);
    QCOMPARE(changes.at(0).scope, AccountScope::RedisCommand);
    QCOMPARE(changes.at(0).object, QStringLiteral("+@read"));
    QCOMPARE(changes.at(2).scope, AccountScope::RedisKeys);
    QCOMPARE(changes.at(2).object, QStringLiteral("app:*"));
    QCOMPARE(changes.at(3).scope, AccountScope::RedisChannels);
    QCOMPARE(changes.at(3).object, QStringLiteral("events:*"));

    RedisAclBuilderWidget widget;
    widget.setPrincipal(user, true);
    auto *readChip = widget.findChild<QToolButton *>(QStringLiteral("redisAclChip_+@read"));
    auto *keyEdit = widget.findChild<QLineEdit *>(QStringLiteral("redisAclKeyPatternInput"));
    QVERIFY(readChip && keyEdit);
    readChip->setChecked(true);
    keyEdit->setText(QStringLiteral("cache:*"));
    QVERIFY(widget.livePreviewText().contains(QStringLiteral("ACL SETUSER app_ro")));
    QVERIFY(widget.livePreviewText().contains(QStringLiteral("+@read")));
    QVERIFY(widget.livePreviewText().contains(QStringLiteral("~cache:*")));
}

void AccountSurfaceTest::kvAclBuilderEtcdAndNacosChanges() {
    ServerPrincipal role;
    role.name = QStringLiteral("reader");
    role.kind = PrincipalKind::Role;

    KvAclBuilderWidget etcd(AccountEngine::Etcd);
    etcd.setPrincipal(role, true);
    auto *pathInput = etcd.findChild<QLineEdit *>(QStringLiteral("kvAclPathInput"));
    auto *grantBtn = etcd.findChild<QToolButton *>(QStringLiteral("kvAclGrantBtn"));
    QVERIFY(pathInput && grantBtn);
    pathInput->setText(QStringLiteral("/app/"));
    ServerAccountChange captured;
    bool fired = false;
    QObject::connect(&etcd, &KvAclBuilderWidget::applyChangeRequested, [&](const ServerAccountChange &c) {
        captured = c;
        fired = true;
    });
    grantBtn->click();
    QVERIFY(fired);
    QCOMPARE(captured.scope, AccountScope::EtcdPrefix);
    QCOMPARE(captured.privilege, QStringLiteral("READ"));
    QCOMPARE(captured.object, QStringLiteral("/app/"));

    KvAclBuilderWidget nacos(AccountEngine::Nacos);
    nacos.setPrincipal(role, true);
    auto *resInput = nacos.findChild<QLineEdit *>(QStringLiteral("kvAclResourceInput"));
    QVERIFY(resInput);
    resInput->setText(QStringLiteral("public:DEFAULT_GROUP:app.yaml"));
    QVERIFY(nacos.livePreviewText().contains(QStringLiteral("public:DEFAULT_GROUP:app.yaml")));
}

void AccountSurfaceTest::clonePermissionSqlAndDiffTools() {
    ConnectionProfile pg;
    pg.driver = DatabaseKind::PostgreSQL;
    ServerPrincipal src;
    src.name = QStringLiteral("alice");
    const QString sql = buildClonePermissionSql(
        pg, src, QStringLiteral("bob"),
        QStringList{
            QStringLiteral("GRANT SELECT ON TABLE \"public\".\"orders\" TO \"alice\";"),
            QStringLiteral("MEMBER OF: reporting_role"),
        });
    QVERIFY(sql.contains(QStringLiteral("TO \"bob\";")));
    QVERIFY(sql.contains(QStringLiteral("GRANT \"reporting_role\" TO \"bob\";")));

    // Check Pg RLS SQL builders remain wired and valid.
    QVERIFY(buildPgToggleRlsSql(QStringLiteral("public"), QStringLiteral("orders"), true, false)
                .contains(QStringLiteral("ENABLE ROW LEVEL SECURITY")));
    QVERIFY(buildPgListPoliciesSql(QStringLiteral("public"), QStringLiteral("orders"))
                .contains(QStringLiteral("pg_policies")));
}

void AccountSurfaceTest::permissionSearchBarHighlightsAndSteps() {
    QPlainTextEdit editor;
    editor.setPlainText(QStringLiteral("角色 · PUBLIC\n系统 · CREATE TABLE\n系统 · CREATE VIEW\n系统 · CREATE TRIGGER"));
    AccountPermissionSearchBar bar(&editor, QStringLiteral("testPermSearch"));
    QVERIFY(bar.input());
    QCOMPARE(bar.matchCount(), 0);
    QCOMPARE(editor.extraSelections().size(), 0);

    bar.input()->setText(QStringLiteral("CREATE"));
    QCOMPARE(bar.matchCount(), 3);
    QCOMPARE(bar.activeMatchIndex(), 0);
    QCOMPARE(editor.extraSelections().size(), 3);

    bar.stepNext();
    QCOMPARE(bar.activeMatchIndex(), 1);
    bar.stepPrevious();
    QCOMPARE(bar.activeMatchIndex(), 0);
    bar.stepPrevious();
    QCOMPARE(bar.activeMatchIndex(), 2);

    bar.input()->clear();
    QCOMPARE(bar.matchCount(), 0);
    QCOMPARE(editor.extraSelections().size(), 0);
}

void AccountSurfaceTest::compactStackedWidgetMatchesActivePageHeight() {
    CompactStackedWidget stack;
    auto *compactPage = new QWidget(&stack);
    compactPage->setFixedHeight(32);
    auto *tallPage = new QWidget(&stack);
    tallPage->setFixedHeight(160);
    stack.addWidget(compactPage);
    stack.addWidget(tallPage);

    stack.setCurrentWidget(compactPage);
    QCOMPARE(stack.sizeHint().height(), 32);
    stack.setCurrentWidget(tallPage);
    QCOMPARE(stack.sizeHint().height(), 160);
    stack.setCurrentWidget(compactPage);
    QCOMPARE(stack.sizeHint().height(), 32);
}

void AccountSurfaceTest::serverAccountsPaneParadigmsAndAntiFlicker() {
    // 1. PostgreSQL: Relational RBAC + RLS button + fixed status bar + header polish
    ConnectionProfile pg;
    pg.id = QStringLiteral("pg1");
    pg.name = QStringLiteral("PG Test");
    pg.driver = DatabaseKind::PostgreSQL;
    ServerAccountsPane pgPane(pg, QStringLiteral("app"), [&] { return std::optional<ConnectionProfile>(pg); });
    auto *rlsBtn = pgPane.findChild<QToolButton *>(QStringLiteral("serverAccountPgRls"));
    auto *cloneBtn = pgPane.findChild<QToolButton *>(QStringLiteral("serverAccountClone"));
    auto *status = pgPane.findChild<QLabel *>(QStringLiteral("serverAccountsStatus"));
    auto *driverIcon = pgPane.findChild<QLabel *>(QStringLiteral("serverAccountDriverIcon"));
    auto *permSearch = pgPane.findChild<QLineEdit *>(QStringLiteral("serverAccountPermSearch"));
    auto *dupCopy = pgPane.findChild<QToolButton *>(QStringLiteral("serverAccountCopyDetailStatus"));
    auto *grantBtn = pgPane.findChild<QToolButton *>(QStringLiteral("serverAccountGrant"));
    auto *newUserBtn = pgPane.findChild<QToolButton *>(QStringLiteral("serverAccountNewUser"));
    QVERIFY(rlsBtn && cloneBtn && status && driverIcon && permSearch && dupCopy && grantBtn && newUserBtn);
    QVERIFY(!rlsBtn->isHidden());
    QVERIFY(!cloneBtn->isHidden());
    QVERIFY(!status->parentWidget()->isHidden());
    QVERIFY(!driverIcon->pixmap(Qt::ReturnByValue).isNull());
    QVERIFY(dupCopy->isHidden());
    QVERIFY(!grantBtn->icon().isNull());
    QVERIFY(!newUserBtn->icon().isNull());

    // 2. Redis: Redis ACL builder active
    ConnectionProfile redis;
    redis.id = QStringLiteral("r1");
    redis.name = QStringLiteral("Redis Test");
    redis.driver = DatabaseKind::Redis;
    ServerAccountsPane redisPane(redis, {}, [&] { return std::optional<ConnectionProfile>(redis); });
    auto *redisStack = redisPane.findChild<QStackedWidget *>(QStringLiteral("serverAccountEditorStack"));
    QVERIFY(redisStack);
    QCOMPARE(redisStack->currentWidget()->objectName(), QStringLiteral("redisAclBuilder"));

    // 3. Etcd: KV ACL builder active
    ConnectionProfile etcd;
    etcd.id = QStringLiteral("e1");
    etcd.name = QStringLiteral("Etcd Test");
    etcd.driver = DatabaseKind::Etcd;
    ServerAccountsPane etcdPane(etcd, {}, [&] { return std::optional<ConnectionProfile>(etcd); });
    auto *etcdStack = etcdPane.findChild<QStackedWidget *>(QStringLiteral("serverAccountEditorStack"));
    QVERIFY(etcdStack);
    QCOMPARE(etcdStack->currentWidget()->objectName(), QStringLiteral("kvAclBuilder"));

    // 4. SQLite: File / External IAM info card, NO refresh button
    ConnectionProfile sqlite;
    sqlite.id = QStringLiteral("s1");
    sqlite.name = QStringLiteral("Local SQLite");
    sqlite.driver = DatabaseKind::SQLite;
    ServerAccountsPane filePane(sqlite, QStringLiteral("local.db"), [&] { return std::optional<ConnectionProfile>(sqlite); });
    QVERIFY(filePane.findChild<ExternalIamInfoCard *>(QStringLiteral("externalIamInfoCard")));
    QVERIFY(!filePane.findChild<QToolButton *>(QStringLiteral("serverAccountsRefresh")));
}

void AccountSurfaceTest::accountBannerTonesAcrossThemesAndMySqlReadOnlyBadge() {
    // 1. Semantic tone inference for notices / errors.
    QCOMPARE(inferAccountNoticeTone({}), AccountBannerTone::Normal);
    QCOMPARE(inferAccountNoticeTone(QStringLiteral("账号目录读取失败，仅显示当前账号。 SELECT command denied to user 'golf_rw'@'117.154.88.227' for table 'user'")),
             AccountBannerTone::Error);
    QCOMPARE(inferAccountNoticeTone(QStringLiteral("Access denied for user")), AccountBannerTone::Error);
    QCOMPARE(inferAccountNoticeTone(QStringLiteral("服务器未提供完整账号状态。")), AccountBannerTone::Warning);

    // 2. Banner row tone + leading icon + copy button across all 4 built-in themes.
    QWidget host;
    QLabel *lbl = nullptr;
    auto *row = createAccountBannerRow(lbl, "testAccountBanner", "testAccountBannerCopy", &host);
    auto *copyBtn = row->findChild<QToolButton *>(QStringLiteral("testAccountBannerCopy"));
    QVERIFY(row && lbl && copyBtn);
    host.show();
    QCOMPARE(row->objectName(), QStringLiteral("accountBannerRow"));
    QCOMPARE(row->property("accountBannerTone").toString(), QStringLiteral("normal"));
    QVERIFY(copyBtn->isHidden());

    setAccountBannerText(lbl, QStringLiteral("账号目录读取失败，仅显示当前账号。 SELECT command denied"),
                         AccountBannerTone::Error);
    QCOMPARE(row->property("accountBannerTone").toString(), QStringLiteral("error"));
    QVERIFY(!copyBtn->isHidden());
    auto *iconLbl = qobject_cast<QLabel *>(lbl->property("_iconLbl").value<QObject *>());
    QVERIFY(iconLbl && !iconLbl->isHidden() && !iconLbl->pixmap(Qt::ReturnByValue).isNull());

    const QString prevTheme = quesail::currentThemeId();
    for (const QString &themeId : quesail::builtinThemeIds()) {
        quesail::setCurrentThemeId(themeId);
        const auto spec = quesail::activeThemeSpec();
        quesail::ui::applyTheme(&host, spec);
        QCOMPARE(row->property("accountBannerTone").toString(), QStringLiteral("error"));
        QVERIFY(!iconLbl->pixmap(Qt::ReturnByValue).isNull());
        QVERIFY2(quesail::verifyThemeContrastAccessibility(
                     QColor(spec.colors.badgeProdFg), QColor(spec.colors.badgeProdBg), 4.5),
                 qPrintable(QStringLiteral("Low error banner contrast in theme %1").arg(themeId)));
    }
    quesail::setCurrentThemeId(prevTheme);

    setAccountBannerText(lbl, QStringLiteral("当前连接为只读，或使用 HTTP 隧道。"), AccountBannerTone::Warning);
    QCOMPARE(row->property("accountBannerTone").toString(), QStringLiteral("warning"));
    QVERIFY(!copyBtn->isHidden());

    setAccountBannerText(lbl, {}, AccountBannerTone::Error);
    QCOMPARE(row->property("accountBannerTone").toString(), QStringLiteral("normal"));
    QVERIFY(iconLbl->isHidden());
    QVERIFY(copyBtn->isHidden());

    // 3. MySqlAccountsPane shows read-only badge and stays interactive when auth fails.
    ConnectionProfile ro;
    ro.id = QStringLiteral("mysql-ro");
    ro.name = QStringLiteral("Prod RO");
    ro.driver = DatabaseKind::MySQL;
    ro.readOnly = true;
    MySqlAccountsPane roPane(ro, [] { return std::optional<ConnectionProfile>{}; });
    auto *roBadge = roPane.findChild<QLabel *>(QStringLiteral("mysqlAccountReadOnlyBadge"));
    auto *roStatus = roPane.findChild<QLabel *>(QStringLiteral("mysqlAccountsStatus"));
    auto *roRefresh = roPane.findChild<QToolButton *>(QStringLiteral("mysqlAccountsRefresh"));
    QVERIFY(roBadge && roStatus && roRefresh);
    QVERIFY(!roBadge->isHidden());
    roPane.refresh();
    QVERIFY(roRefresh->isEnabled());
    QCOMPARE(roStatus->parentWidget()->property("accountBannerTone").toString(), QStringLiteral("warning"));

    ConnectionProfile rw = ro;
    rw.id = QStringLiteral("mysql-rw");
    rw.readOnly = false;
    MySqlAccountsPane rwPane(rw, [] { return std::optional<ConnectionProfile>{}; });
    auto *rwBadge = rwPane.findChild<QLabel *>(QStringLiteral("mysqlAccountReadOnlyBadge"));
    QVERIFY(rwBadge && rwBadge->isHidden());
}

void AccountSurfaceTest::accountBannerExpandsForMultilineErrorsWithoutClipping() {
    QWidget host;
    auto *layout = new QVBoxLayout(&host);
    QLabel *lbl = nullptr;
    auto *row = createAccountBannerRow(lbl, "multilineBanner", "multilineBannerCopy", &host);
    auto *copyBtn = row->findChild<QToolButton *>(QStringLiteral("multilineBannerCopy"));
    QVERIFY(row && lbl && copyBtn);
    layout->addWidget(row);
    layout->addStretch(1);
    host.resize(640, 240);
    host.show();
    QApplication::processEvents();

    const QString firebirdErr = QStringLiteral(
        "用户目录 · find/display record error\n"
        "Install incomplete. To complete security database initialization, please CREATE USER. "
        "For details, see doc/README.security_database.txt");
    setAccountBannerText(lbl, firebirdErr, AccountBannerTone::Error);
    QApplication::processEvents();

    QVERIFY(lbl->wordWrap());
    QVERIFY(lbl->text().contains(QStringLiteral("find/display record error")));
    QVERIFY(lbl->text().contains(QStringLiteral("CREATE USER")));
    QVERIFY2(row->height() > 36,
             qPrintable(QStringLiteral("Expected banner height > 36, got %1").arg(row->height())));
    QVERIFY2(row->height() >= lbl->heightForWidth(lbl->width()) + 8,
             qPrintable(QStringLiteral("Banner height %1 < needed %2")
                            .arg(row->height())
                            .arg(lbl->heightForWidth(lbl->width()) + 8)));

    const QString sixLineErr = QStringLiteral(
        "line 1: failure header\n"
        "line 2: detail alpha\n"
        "line 3: detail beta\n"
        "line 4: detail gamma\n"
        "line 5: detail delta\n"
        "line 6: detail epsilon");
    setAccountBannerText(lbl, sixLineErr, AccountBannerTone::Error);
    QApplication::processEvents();
    QVERIFY(lbl->text().split(QLatin1Char('\n')).size() <= 4);
    QVERIFY(lbl->text().endsWith(QStringLiteral("…")));
    copyBtn->click();
    QCOMPARE(QApplication::clipboard()->text(), sixLineErr);

    setAccountBannerText(lbl, {}, AccountBannerTone::Error);
    QApplication::processEvents();
    QVERIFY2(row->height() <= 34,
             qPrintable(QStringLiteral("Expected cleared banner height <= 34, got %1").arg(row->height())));
}

QTEST_MAIN(AccountSurfaceTest)
#include "account_surface_test.moc"
