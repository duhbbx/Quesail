// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "chrome_buttons.hpp"
#include "editor_hover_preview.hpp"
#include "navigation_locate.hpp"
#include "navigation_pane_roles.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QDir>
#include <QTemporaryFile>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QtTest/QtTest>
#include <memory>

using namespace quesail;

namespace {

MetadataSnapshotPtr makeTestSnapshot(DatabaseKind driver, const QString &db, const QString &schema) {
    auto snap = std::make_shared<MetadataSnapshot>();
    snap->driver = driver;
    snap->database = db;
    snap->schema = schema;
    MetadataObject users;
    users.database = db;
    users.schema = schema;
    users.kind = QStringLiteral("table");
    users.name = QStringLiteral("users");
    users.key = QStringLiteral("users");
    MetadataColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = QStringLiteral("int4");
    users.columns.push_back(idCol);
    snap->objects.push_back(users);

    MetadataObject activeView;
    activeView.database = db;
    activeView.schema = schema;
    activeView.kind = QStringLiteral("view");
    activeView.name = QStringLiteral("v_active_users");
    snap->objects.push_back(activeView);
    return snap;
}

QTreeWidgetItem *addNode(QTreeWidgetItem *parent, const QString &kind, const QString &name,
                         const QString &db = {}, const QString &schema = {}, bool expandable = false) {
    auto *item = new QTreeWidgetItem(parent, QStringList{name});
    CatalogNode node;
    node.kind = kind;
    node.name = name;
    node.object = name;
    node.database = db;
    node.schema = schema;
    node.expandable = expandable;
    item->setData(0, CatalogRole, QVariant::fromValue(node));
    return item;
}

} // namespace

class HoverLocateAndIndexDdlTest final : public QObject {
    Q_OBJECT

private slots:
    void diagnosticCardLocateButtonLifecycleAndThemes() {
        QWidget owner;
        ui::DiagnosticCard card(&owner);
        auto *btn = card.findChild<QToolButton *>(QStringLiteral("locateSqlObject"));
        QVERIFY(btn != nullptr);

        // Hidden when no locate callback is provided.
        card.present(QStringLiteral("Error"), QStringLiteral("syntax error"),
                     QStringLiteral("Line 1"), true, QRect(10, 10, 20, 20));
        QVERIFY(btn->isHidden());

        // Shown when onLocate is attached via presentObject; click invokes callback and hides card.
        int clicks = 0;
        ui::DiagnosticCard::ObjectPreview pv;
        pv.title = QStringLiteral("public.users (表)");
        pv.body = QStringLiteral("id int4");
        pv.onLocate = [&] { ++clicks; };
        card.presentObject(pv, QRect(10, 10, 20, 20));
        QVERIFY(!btn->isHidden());
        btn->click();
        QCOMPARE(clicks, 1);
        QVERIFY(card.isHidden());

        // Shown via present(..., onLocate) as well, with crisp icon & adaptive width.
        card.present(QStringLiteral("orders (表)"), QStringLiteral("table"),
                     QStringLiteral("第 1 行 · 第 18 列"), false, QRect(10, 10, 20, 20), {}, [&] { ++clicks; });
        QVERIFY(!btn->isHidden());
        QVERIFY(btn->iconSize().width() >= 16 && btn->iconSize().height() >= 16);
        QCOMPARE(btn->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
        QVERIFY(!btn->text().isEmpty());
        auto *copyBtn = card.findChild<QPushButton *>(QStringLiteral("copySqlDiagnostic"));
        QVERIFY(copyBtn != nullptr);
        QVERIFY(!copyBtn->icon().isNull());
        QVERIFY(card.width() >= 280 && card.width() < 420);
        btn->click();
        QCOMPARE(clicks, 2);

        // Refresh across all 4 built-in themes.
        const QString saved = currentThemeId();
        for (const QString &t : QStringList{QStringLiteral("light"), QStringLiteral("dark"),
                                            QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            setCurrentThemeId(t);
            ui::notifyThemeRefreshes();
            card.applyCardTheme();
            QVERIFY(!btn->icon().isNull());
        }
        setCurrentThemeId(saved);
        ui::notifyThemeRefreshes();
    }

    void hoverLocateTargetExtractionAndExclusions() {
        using SK = sql::compiler::SqlSymbolKind;
        const auto snap = makeTestSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));

        // Metadata objects
        const auto tblTarget = ui::buildLocateTargetForMetadataObject(snap->objects.at(0), QStringLiteral("app"), QStringLiteral("public"));
        QVERIFY(tblTarget.has_value());
        QCOMPARE(tblTarget->kind, QStringLiteral("table"));
        QCOMPARE(tblTarget->name, QStringLiteral("users"));
        QCOMPARE(tblTarget->schema, QStringLiteral("public"));
        QCOMPARE(tblTarget->database, QStringLiteral("app"));

        MetadataObject tempObj = snap->objects.at(0);
        tempObj.kind = QStringLiteral("tempTable");
        QVERIFY(!ui::buildLocateTargetForMetadataObject(tempObj).has_value());

        // Column resolves to parent relation
        sql::compiler::SymbolInfo col;
        col.kind = SK::Column;
        col.name = "id";
        col.ownerDatabase = "app";
        col.ownerSchema = "public";
        col.ownerRelation = "users";
        const auto colTarget = ui::buildLocateTargetForSymbol(col, snap, {}, QStringLiteral("app"), QStringLiteral("public"));
        QVERIFY(colTarget.has_value());
        QCOMPARE(colTarget->kind, QStringLiteral("column"));
        QCOMPARE(colTarget->name, QStringLiteral("id"));
        QCOMPARE(colTarget->parent, QStringLiteral("users"));
        QCOMPARE(colTarget->parentKind, QStringLiteral("table"));

        // Alias pointing to real table resolves to underlying table
        sql::compiler::SymbolInfo alias;
        alias.kind = SK::Alias;
        alias.name = "u";
        alias.qualifiedName = "public.users";
        alias.detail = "alias for public.users";
        const auto aliasTarget = ui::buildLocateTargetForSymbol(alias, snap, {}, QStringLiteral("app"), QStringLiteral("public"));
        QVERIFY(aliasTarget.has_value());
        QCOMPARE(aliasTarget->kind, QStringLiteral("table"));
        QCOMPARE(aliasTarget->name, QStringLiteral("users"));
        QCOMPARE(aliasTarget->schema, QStringLiteral("public"));

        // Alias pointing to CTE is excluded
        sql::compiler::SymbolInfo cteAlias;
        cteAlias.kind = SK::Alias;
        cteAlias.name = "c";
        cteAlias.qualifiedName = "my_cte";
        cteAlias.detail = "CTE";
        QVERIFY(!ui::buildLocateTargetForSymbol(cteAlias, snap).has_value());

        // Schema, function, procedure, sequence
        for (const auto pair : QVector<QPair<SK, QString>>{
                 {SK::Schema, QStringLiteral("schema")},
                 {SK::Function, QStringLiteral("function")},
                 {SK::Procedure, QStringLiteral("procedure")},
                 {SK::Sequence, QStringLiteral("sequence")}}) {
            sql::compiler::SymbolInfo sym;
            sym.kind = pair.first;
            sym.name = "obj_x";
            sym.qualifiedName = pair.first == SK::Schema ? "analytics" : "public.obj_x";
            const auto t = ui::buildLocateTargetForSymbol(sym, snap, {}, QStringLiteral("app"), QStringLiteral("public"));
            QVERIFY(t.has_value());
            QCOMPARE(t->kind, pair.second);
        }

        // Non-locatable exclusions
        for (const SK bad : {SK::Cte, SK::Variable, SK::Constant, SK::Parameter, SK::Cursor, SK::None}) {
            sql::compiler::SymbolInfo sym;
            sym.kind = bad;
            sym.name = "x";
            QVERIFY(!ui::buildLocateTargetForSymbol(sym, snap).has_value());
        }
    }

    void navigationLocatePathsAcrossRelationalLayouts() {
        auto makeProf = [](DatabaseKind kind, const QString &db) {
            ConnectionProfile p;
            p.id = QStringLiteral("p1");
            p.driver = kind;
            p.database = db;
            return p;
        };
        auto kindsOf = [](const QVector<CatalogNode> &path) {
            QStringList out;
            for (const auto &n : path) out << n.kind;
            return out;
        };

        // 3-level: PG, openGauss, SQL Server
        CachedObjectName colMatch;
        colMatch.database = QStringLiteral("app");
        colMatch.schema = QStringLiteral("public");
        colMatch.parentKind = QStringLiteral("table");
        colMatch.parent = QStringLiteral("users");
        colMatch.kind = QStringLiteral("column");
        colMatch.name = QStringLiteral("id");

        for (const DatabaseKind k : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss, DatabaseKind::SQLServer}) {
            const auto path = ui::buildNavigationLocatePath(makeProf(k, QStringLiteral("app")), colMatch, {});
            QCOMPARE(kindsOf(path), (QStringList{QStringLiteral("database"), QStringLiteral("schema"),
                                                 QStringLiteral("tables"), QStringLiteral("table"),
                                                 QStringLiteral("columns"), QStringLiteral("column")}));
        }

        // 2-level: MySQL, MariaDB, ClickHouse, SQLite
        CachedObjectName tblMatch;
        tblMatch.database = QStringLiteral("shop");
        tblMatch.kind = QStringLiteral("table");
        tblMatch.name = QStringLiteral("orders");
        for (const DatabaseKind k : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::ClickHouse, DatabaseKind::SQLite}) {
            const auto path = ui::buildNavigationLocatePath(makeProf(k, QStringLiteral("shop")), tblMatch, {});
            QCOMPARE(kindsOf(path), (QStringList{QStringLiteral("database"), QStringLiteral("tables"), QStringLiteral("table")}));
        }

        // Root-schema: Oracle, Dameng
        CachedObjectName oraMatch;
        oraMatch.schema = QStringLiteral("HR");
        oraMatch.kind = QStringLiteral("table");
        oraMatch.name = QStringLiteral("EMP");
        for (const DatabaseKind k : {DatabaseKind::Oracle, DatabaseKind::Dameng}) {
            const auto path = ui::buildNavigationLocatePath(makeProf(k, {}), oraMatch, {});
            QCOMPARE(kindsOf(path), (QStringList{QStringLiteral("schema"), QStringLiteral("tables"), QStringLiteral("table")}));
        }
    }

    void pathChildExactAndCaseInsensitiveFallback() {
        QTreeWidget tree;
        auto *root = new QTreeWidgetItem(&tree, QStringList{QStringLiteral("tables")});
        auto *empUpper = addNode(root, QStringLiteral("table"), QStringLiteral("EMP"));
        auto *deptUpper = addNode(root, QStringLiteral("table"), QStringLiteral("DEPT"));
        auto *mixedA = addNode(root, QStringLiteral("table"), QStringLiteral("Item"));
        auto *mixedB = addNode(root, QStringLiteral("table"), QStringLiteral("ITEM"));
        Q_UNUSED(deptUpper);
        Q_UNUSED(mixedA);
        Q_UNUSED(mixedB);

        CatalogNode target;
        target.kind = QStringLiteral("table");
        target.expandable = false;
        target.name = QStringLiteral("emp");
        QCOMPARE(ui::matchNavigationPathChild(root, target), empUpper);

        target.name = QStringLiteral("Item");
        QCOMPARE(ui::matchNavigationPathChild(root, target), mixedA);

        // Ambiguous case-insensitive match returns nullptr.
        target.name = QStringLiteral("item");
        QVERIFY(ui::matchNavigationPathChild(root, target) == nullptr);
    }

    void openGaussJdbcReadOnlyPolicyCheck() {
        QTemporaryFile dummyJar(QDir::tempPath() + QStringLiteral("/quesail-test-XXXXXX.jar"));
        QVERIFY(dummyJar.open());
        dummyJar.write("stub");
        dummyJar.flush();
        auto makeJdbc = [&](DatabaseKind kind, int port, bool readOnly) {
            ConnectionProfile p;
            p.driver = kind;
            p.host = QStringLiteral("127.0.0.1");
            p.port = port;
            p.user = QStringLiteral("u");
            p.database = QStringLiteral("db");
            p.tls = false;
            p.readOnly = readOnly;
            p.jdbcDriverJar = dummyJar.fileName();
            return p;
        };
        // Non-readOnly sessions must validate cleanly for JDBC catalog engines.
        for (const auto pair : QVector<QPair<DatabaseKind, int>>{
                 {DatabaseKind::OpenGauss, 5432},
                 {DatabaseKind::Kingbase, 54321},
                 {DatabaseKind::Db2, 50000}}) {
            QString err;
            try {
                validateConnectionOptions(makeJdbc(pair.first, pair.second, false));
            } catch (const std::exception &e) {
                err = QString::fromUtf8(e.what());
            }
            QVERIFY2(!err.contains(QStringLiteral("只读账号")), qPrintable(err));

            QString roErr;
            try {
                validateConnectionOptions(makeJdbc(pair.first, pair.second, true));
            } catch (const std::exception &e) {
                roErr = QString::fromUtf8(e.what());
            }
            QVERIFY2(roErr.contains(QStringLiteral("只读账号")), qPrintable(roErr));
        }

        // OpenGauss index menu still provides ManageTablespace (labeled "迁移表空间" in UI).
        CatalogNode idx;
        idx.kind = QStringLiteral("index");
        idx.name = QStringLiteral("idx_users_name");
        idx.object = idx.name;
        idx.schema = QStringLiteral("public");
        idx.database = QStringLiteral("opengauss");
        QVERIFY(nodeActions(idx, true, DatabaseKind::OpenGauss).contains(NodeAction::ManageTablespace));
    }
};

QTEST_MAIN(HoverLocateAndIndexDdlTest)
#include "hover_locate_and_index_ddl_test.moc"
