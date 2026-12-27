// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_dialog.hpp"
#include "read_only_guard_dialog.hpp"
#include "quesail/query_service.hpp"
#include "quesail/read_only_guard.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QStandardItemModel>
#include <QTableView>
#include <QTableWidget>
#include <QTest>
#include <QVariant>

using namespace quesail;

class ReadOnlyGuardTest final : public QObject {
    Q_OBJECT
private slots:
    void connectionDialogReadOnlyViewPreservesReadOnlyAndParams() {
        QueryService service;

        // 1. MySQL profile with readOnly = true and multiple boolean flags enabled.
        {
            ConnectionProfile p;
            p.id = QStringLiteral("ro-mysql");
            p.name = QStringLiteral("RO MySQL");
            p.driver = DatabaseKind::MySQL;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 3306;
            p.database = QStringLiteral("shop");
            p.user = QStringLiteral("viewer");
            p.environment = ConnectionEnvironment::Production;
            p.readOnly = true;
            p.tls = true;
            p.advanced.restrictDdl = true;
            p.advanced.compression = true;
            p.advanced.autoConnect = true;
            p.advanced.keepAlive = true;
            p.advanced.extraOptions = QStringLiteral("useSSL=true");
            p.notes = QStringLiteral("prod note");

            ConnectionDialog dialog(p, true, {}, service, nullptr, false, true);
            dialog.show();
            QApplication::processEvents();

            auto *ro = dialog.findChild<QCheckBox *>(QStringLiteral("connectionReadOnly"));
            QVERIFY(ro != nullptr);
            QVERIFY2(ro->isChecked(), "readOnly checkbox must remain checked in View mode");
            QVERIFY(!ro->isEnabled());
            QVERIFY2(dialog.profile().readOnly, "dialog.profile().readOnly must stay true in View mode");

            for (const char *name : {
                     "connectionTls",
                     "connection_restrictDdl",
                     "connection_compression",
                     "connection_autoConnect",
                     "connection_keepAlive",
                 }) {
                auto *cb = dialog.findChild<QCheckBox *>(QLatin1String(name));
                QVERIFY2(cb != nullptr, name);
                QVERIFY2(cb->isChecked(), name);
                QVERIFY2(!cb->isEnabled(), name);
            }

            auto *env = dialog.findChild<QComboBox *>(QStringLiteral("connectionEnvironment"));
            QVERIFY(env != nullptr);
            QCOMPARE(env->currentData().toInt(), int(ConnectionEnvironment::Production));
            QVERIFY(!env->isEnabled());

            auto *jdbcTable = dialog.findChild<QTableWidget *>(QStringLiteral("connection_jdbcPropertiesTable"));
            if (jdbcTable)
                QCOMPARE(jdbcTable->editTriggers(), QAbstractItemView::NoEditTriggers);
        }

        // 2. MySQL profile with readOnly = false stays unchecked.
        {
            ConnectionProfile p;
            p.id = QStringLiteral("rw-mysql");
            p.name = QStringLiteral("RW MySQL");
            p.driver = DatabaseKind::MySQL;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 3306;
            p.readOnly = false;

            ConnectionDialog dialog(p, true, {}, service, nullptr, false, true);
            auto *ro = dialog.findChild<QCheckBox *>(QStringLiteral("connectionReadOnly"));
            QVERIFY(ro != nullptr);
            QVERIFY(!ro->isChecked());
            QVERIFY(!ro->isEnabled());
            QVERIFY(!dialog.profile().readOnly);
        }

        // 3. LDAP flags preserved and disabled in View mode.
        {
            ConnectionProfile p;
            p.id = QStringLiteral("ro-ldap");
            p.name = QStringLiteral("Corp LDAP");
            p.driver = DatabaseKind::Ldap;
            p.host = QStringLiteral("ldap.example.com");
            p.port = 389;
            p.tls = false;
            p.ldap.startTls = true;
            p.ldap.maskSecrets = true;

            ConnectionDialog dialog(p, true, {}, service, nullptr, false, true);
            auto *startTls = dialog.findChild<QCheckBox *>(QStringLiteral("ldapStartTls"));
            auto *mask = dialog.findChild<QCheckBox *>(QStringLiteral("ldapMaskSecrets"));
            QVERIFY(startTls != nullptr && mask != nullptr);
            QVERIFY(startTls->isChecked() && !startTls->isEnabled());
            QVERIFY(mask->isChecked() && !mask->isEnabled());
        }

        // 4. Object storage flags preserved and disabled in View mode.
        {
            ConnectionProfile p;
            p.id = QStringLiteral("ro-s3");
            p.name = QStringLiteral("Archive S3");
            p.driver = DatabaseKind::AmazonS3;
            p.host = QStringLiteral("s3.amazonaws.com");
            p.port = 443;
            p.tls = true;
            p.objectStorage.pathStyle = true;
            p.objectStorage.ignoreSslErrors = true;

            ConnectionDialog dialog(p, true, {}, service, nullptr, false, true);
            auto *sTls = dialog.findChild<QCheckBox *>(QStringLiteral("storageUseTls"));
            auto *pathStyle = dialog.findChild<QCheckBox *>(QStringLiteral("storagePathStyle"));
            auto *ignoreSsl = dialog.findChild<QCheckBox *>(QStringLiteral("storageIgnoreSsl"));
            QVERIFY(sTls != nullptr && pathStyle != nullptr && ignoreSsl != nullptr);
            QVERIFY(sTls->isChecked() && !sTls->isEnabled());
            QVERIFY(pathStyle->isChecked() && !pathStyle->isEnabled());
            QVERIFY(ignoreSsl->isChecked() && !ignoreSsl->isEnabled());
        }
    }

    void inspectReadOnlyBlockedSqlClassifiesDdlDmlAndAllowsReads() {
        // Pure read statements should not be blocked.
        const QString reads = QStringLiteral(
            "SELECT * FROM users;\n"
            "WITH cte AS (SELECT id FROM orders) SELECT * FROM cte;\n"
            "SHOW TABLES;\n"
            "DESCRIBE users;\n"
            "EXPLAIN SELECT 1;\n"
            "PRAGMA table_info(users);\n"
            "USE app_db;\n"
            "SET NAMES utf8mb4;");
        QVERIFY(inspectReadOnlyBlockedSql(DatabaseKind::MySQL, reads).isEmpty());
        QVERIFY(inspectReadOnlyBlockedSql(DatabaseKind::SQLite, QStringLiteral("PRAGMA table_info(users);")).isEmpty());

        // DDL classification
        const auto ddl = inspectReadOnlyBlockedSql(
            DatabaseKind::MySQL,
            QStringLiteral("CREATE TABLE logs (id INT);\nALTER TABLE users ADD COLUMN a INT;\n"
                           "DROP TABLE temp_t;\nTRUNCATE TABLE logs;\nRENAME TABLE a TO b;"));
        QCOMPARE(ddl.size(), 5);
        for (const auto &item : ddl)
            QCOMPARE(item.category, ReadOnlyBlockCategory::Ddl);
        QCOMPARE(ddl.at(0).verb, QStringLiteral("CREATE TABLE"));
        QCOMPARE(ddl.at(0).target, QStringLiteral("logs"));
        QCOMPARE(ddl.at(1).line, 2);

        // DML classification including CTE write
        const auto dml = inspectReadOnlyBlockedSql(
            DatabaseKind::PostgreSQL,
            QStringLiteral("INSERT INTO users(name) VALUES ('x');\n"
                           "UPDATE users SET name='y' WHERE id=1;\n"
                           "DELETE FROM users WHERE id=1;\n"
                           "MERGE INTO dst USING src ON dst.id=src.id WHEN MATCHED THEN DELETE;\n"
                           "WITH d AS (SELECT 1 AS id) DELETE FROM users WHERE id IN (SELECT id FROM d);"));
        QCOMPARE(dml.size(), 5);
        for (const auto &item : dml)
            QCOMPARE(item.category, ReadOnlyBlockCategory::Dml);
        QVERIFY(dml.at(4).verb.contains(QStringLiteral("DELETE")));

        // DCL / Admin writes
        const auto admin = inspectReadOnlyBlockedSql(
            DatabaseKind::MySQL,
            QStringLiteral("GRANT SELECT ON db.* TO 'u'@'%';\n"
                           "REVOKE SELECT ON db.* FROM 'u'@'%';\n"
                           "CALL rebuild_cache();\n"
                           "SELECT * INTO OUTFILE '/tmp/a.csv' FROM users;"));
        QCOMPARE(admin.size(), 4);
        for (const auto &item : admin)
            QCOMPARE(item.category, ReadOnlyBlockCategory::DclOrAdmin);
        QCOMPARE(inspectReadOnlyBlockedSql(DatabaseKind::SQLite, QStringLiteral("PRAGMA journal_mode=WAL;")).size(), 1);

        // Mixed script line & index tracking
        const auto mixed = inspectReadOnlyBlockedSql(
            DatabaseKind::MySQL,
            QStringLiteral("SELECT 1;\n\nUPDATE users SET a = 1;\nDROP TABLE tmp;"));
        QCOMPARE(mixed.size(), 2);
        QCOMPARE(mixed.at(0).statementIndex, 2);
        QCOMPARE(mixed.at(0).line, 3);
        QCOMPARE(mixed.at(0).category, ReadOnlyBlockCategory::Dml);
        QCOMPARE(mixed.at(1).statementIndex, 3);
        QCOMPARE(mixed.at(1).line, 4);
        QCOMPARE(mixed.at(1).category, ReadOnlyBlockCategory::Ddl);

        // Command databases bypass SQL analyzer
        QVERIFY(inspectReadOnlyBlockedSql(DatabaseKind::Redis, QStringLiteral("DELETE foo")).isEmpty());
    }

    void readOnlyGuardDialogRendersAcrossAllThemes() {
        const auto restoreTheme = [] { ui::applyTheme(nullptr, themeSpecById(QStringLiteral("light"))); };
        ConnectionProfile p;
        p.name = QStringLiteral("Prod DB");
        p.driver = DatabaseKind::PostgreSQL;
        p.database = QStringLiteral("billing");
        p.environment = ConnectionEnvironment::Production;
        p.readOnly = true;

        ui::ReadOnlyCellEditContext ctx;
        ctx.connectionName = p.name;
        ctx.driver = p.driver;
        ctx.environment = p.environment;
        ctx.database = p.database;
        ctx.schema = QStringLiteral("public");
        ctx.tableName = QStringLiteral("invoices");
        ctx.columnName = QStringLiteral("amount");
        ctx.rowNumber = 7;
        ctx.attemptedAction = QStringLiteral("双击编辑单元格");

        const QString rawSql = QStringLiteral("UPDATE invoices SET amount = 0;\nDROP TABLE old_invoices;");
        const auto blocked = inspectReadOnlyBlockedSql(p.driver, rawSql);
        QCOMPARE(blocked.size(), 2);

        for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            const auto spec = themeSpecById(themeId);
            ui::applyTheme(nullptr, spec);

            std::unique_ptr<ui::ReadOnlyGuardDialog> cellDlg(ui::ReadOnlyGuardDialog::createCellEditBlocked(nullptr, ctx));
            QVERIFY(cellDlg->isProduction());
            QVERIFY(cellDlg->findChild<QLabel *>(QStringLiteral("readOnlyHeroTitle")) != nullptr);
            cellDlg->show();
            QApplication::processEvents();

            std::unique_ptr<ui::ReadOnlyGuardDialog> sqlDlg(
                ui::ReadOnlyGuardDialog::createSqlBlocked(nullptr, p, QStringLiteral("public"), blocked, rawSql));
            QVERIFY(sqlDlg->isProduction());
            QCOMPARE(sqlDlg->statementCardCount(), 2);
            QVERIFY(sqlDlg->findChild<QPushButton *>(QStringLiteral("copyBlockedSqlBtn")) != nullptr);
            sqlDlg->show();
            QApplication::processEvents();
        }
        restoreTheme();
    }

    void readOnlyGridGuardInterceptsEditAttemptsWithoutBlockingCopy() {
        QStandardItemModel model(2, 2);
        model.setHorizontalHeaderLabels({QStringLiteral("id"), QStringLiteral("name")});
        auto *it0 = new QStandardItem(QStringLiteral("1"));
        it0->setEditable(false);
        auto *it1 = new QStandardItem(QStringLiteral("alice"));
        it1->setEditable(false);
        model.setItem(0, 0, it0);
        model.setItem(0, 1, it1);

        QTableView view;
        view.setModel(&model);
        view.setEditTriggers(QAbstractItemView::NoEditTriggers);
        view.resize(400, 200);
        view.show();
        QApplication::processEvents();

        QStringList triggered;
        ui::installReadOnlyGridGuard(
            &view,
            [](const QModelIndex &idx, const QString &action) -> std::optional<ui::ReadOnlyCellEditContext> {
                ui::ReadOnlyCellEditContext ctx;
                ctx.rowNumber = idx.row() + 1;
                ctx.attemptedAction = action;
                return ctx;
            },
            [&triggered](QWidget *, const ui::ReadOnlyCellEditContext &ctx) {
                triggered << ctx.attemptedAction;
            });

        view.setCurrentIndex(model.index(0, 1));
        const QPoint cellCenter = view.visualRect(model.index(0, 1)).center();

        // Double click triggers guard
        QMouseEvent dbl(QEvent::MouseButtonDblClick, cellCenter, view.viewport()->mapToGlobal(cellCenter),
                        Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view.viewport(), &dbl);
        QCOMPARE(triggered.size(), 1);

        // F2 and Delete trigger guard
        QKeyEvent f2(QEvent::KeyPress, Qt::Key_F2, Qt::NoModifier);
        QApplication::sendEvent(&view, &f2);
        QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        QApplication::sendEvent(&view, &del);
        QCOMPARE(triggered.size(), 3);

        // Ctrl/Cmd+V triggers guard
        QKeyEvent paste(QEvent::KeyPress, Qt::Key_V, Qt::ControlModifier, QStringLiteral("v"));
        QApplication::sendEvent(&view, &paste);
        QCOMPARE(triggered.size(), 4);

        // Arrow navigation and Copy must NOT trigger guard
        QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QApplication::sendEvent(&view, &right);
        QKeyEvent copy(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier, QStringLiteral("c"));
        QApplication::sendEvent(&view, &copy);
        QCOMPARE(triggered.size(), 4);
    }
};

QTEST_MAIN(ReadOnlyGuardTest)
#include "read_only_guard_test.moc"
