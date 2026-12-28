// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_hover_preview.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/view_column_trace.hpp"
#include <QTemporaryDir>
#include <QtTest>

namespace {

using quesail::ColumnNullability;
using quesail::DatabaseKind;
using quesail::MetadataCatalog;
using quesail::MetadataColumn;
using quesail::MetadataForeignKey;
using quesail::MetadataObject;
using quesail::MetadataSnapshot;
using quesail::MetadataSnapshotPtr;
using quesail::ViewTraceStatus;

MetadataColumn makeCol(const QString &name, const QString &type, int ordinal,
                       ColumnNullability nullability, bool nonNullKnown,
                       const QString &comment = {}) {
    MetadataColumn col;
    col.name = name;
    col.type = type;
    col.ordinal = ordinal;
    col.nullability = nullability;
    col.nonNullKnown = nonNullKnown;
    col.comments = comment;
    return col;
}

MetadataObject makeTable(const QString &db, const QString &schema, const QString &name,
                         const QString &comment, const QVector<MetadataColumn> &cols,
                         const QStringList &pks = {}, const QVector<MetadataForeignKey> &fks = {}) {
    MetadataObject obj;
    obj.kind = QStringLiteral("table");
    obj.database = db;
    obj.schema = schema;
    obj.name = name;
    obj.comments = comment;
    obj.columns = cols;
    obj.primaryKey = pks;
    obj.foreignKeys = fks;
    obj.key = quesail::metadataObjectFingerprint(obj.kind, obj.schema, obj.name);
    return obj;
}

MetadataObject makeView(const QString &db, const QString &schema, const QString &name,
                        const QString &definition, const QVector<MetadataColumn> &cols,
                        const QString &comment = {}, const QString &kind = QStringLiteral("view")) {
    MetadataObject obj;
    obj.kind = kind;
    obj.database = db;
    obj.schema = schema;
    obj.name = name;
    obj.definition = definition;
    obj.comments = comment;
    obj.columns = cols;
    obj.key = quesail::metadataObjectFingerprint(obj.kind, obj.schema, obj.name);
    return obj;
}

std::shared_ptr<MetadataSnapshot> makeSnapshot(DatabaseKind driver, const QString &db, const QString &schema) {
    auto snap = std::make_shared<MetadataSnapshot>();
    snap->driver = driver;
    snap->database = db;
    snap->schema = schema;
    snap->key = QStringLiteral("test:%1:%2:%3").arg(int(driver)).arg(db, schema);
    snap->searchPath = schema.isEmpty() ? QStringList{db} : QStringList{schema};
    snap->tablesComplete = true;
    snap->columnsComplete = true;
    snap->definitionsRead = true;
    snap->definitionsComplete = true;
    snap->commentsRead = true;
    snap->commentsComplete = true;
    snap->caseSensitive = false;
    snap->verified = true;
    snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    return snap;
}

} // namespace

class ColumnHoverViewTraceTest final : public QObject {
    Q_OBJECT

private slots:
    void init() {
        quesail::clearViewColumnTraceCache();
    }

    void metadataStoreNullabilityRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cachePath = dir.filePath(QStringLiteral("meta.sqlite"));

        auto snap = makeSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        snap->profileId = QStringLiteral("p1");
        snap->identity = QStringLiteral("id1");
        snap->objects.push_back(makeTable(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("订单表"),
            {
                makeCol(QStringLiteral("id"), QStringLiteral("bigint"), 1, ColumnNullability::NotNull, true, QStringLiteral("订单ID")),
                makeCol(QStringLiteral("note"), QStringLiteral("text"), 2, ColumnNullability::Nullable, false, QStringLiteral("备注")),
                makeCol(QStringLiteral("legacy"), QStringLiteral("text"), 3, ColumnNullability::Unknown, false, QString{}),
            },
            {QStringLiteral("id")}));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_orders"),
            QStringLiteral("SELECT id, note FROM public.orders"),
            {
                makeCol(QStringLiteral("id"), QStringLiteral("bigint"), 1, ColumnNullability::NotNull, false),
                makeCol(QStringLiteral("note"), QStringLiteral("text"), 2, ColumnNullability::Nullable, false),
            }));

        quesail::MetadataStore store(cachePath);
        store.replace(*snap);
        const auto loaded = store.load(snap->key);
        QVERIFY(loaded != nullptr);
        QCOMPARE(loaded->objects.size(), 2);

        const MetadataObject *orders = nullptr;
        const MetadataObject *view = nullptr;
        for (const auto &o : loaded->objects) {
            if (o.name == QLatin1String("orders")) orders = &o;
            else if (o.name == QLatin1String("v_orders")) view = &o;
        }
        QVERIFY(orders && view);
        QCOMPARE(orders->columns.at(0).nullability, ColumnNullability::NotNull);
        QVERIFY(orders->columns.at(0).nonNullKnown);
        QCOMPARE(orders->columns.at(1).nullability, ColumnNullability::Nullable);
        QVERIFY(!orders->columns.at(1).nonNullKnown);
        QCOMPARE(orders->columns.at(2).nullability, ColumnNullability::Unknown);
        QVERIFY(!orders->columns.at(2).nonNullKnown);
        // View columns must preserve 3-state nullability without setting base-table nonNullKnown.
        QCOMPARE(view->columns.at(0).nullability, ColumnNullability::NotNull);
        QVERIFY(!view->columns.at(0).nonNullKnown);
        QCOMPARE(view->columns.at(1).nullability, ColumnNullability::Nullable);

        // user_version must stay 1.
        quesail::ConnectionProfile p;
        p.driver = DatabaseKind::SQLite;
        p.database = cachePath;
        auto raw = quesail::connectDatabase(p);
        auto ver = raw->execute(QStringLiteral("PRAGMA user_version"), {}, quesail::cancellation());
        QVERIFY(ver.error.isEmpty());
        QCOMPARE(ver.rows.value(0).value(0).toInt(), 1);
    }

    void multiHopViewPassThrough() {
        auto snap = makeSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        snap->objects.push_back(makeTable(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("订单主表"),
            {
                makeCol(QStringLiteral("order_id"), QStringLiteral("bigint"), 1, ColumnNullability::NotNull, true, QStringLiteral("主键订单号")),
                makeCol(QStringLiteral("amount"), QStringLiteral("numeric(12,2)"), 2, ColumnNullability::NotNull, true, QStringLiteral("订单金额")),
            },
            {QStringLiteral("order_id")}));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_l1"),
            QStringLiteral("SELECT o.order_id, o.amount AS amt FROM public.orders o"),
            {
                makeCol(QStringLiteral("order_id"), QStringLiteral("bigint"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("amt"), QStringLiteral("numeric(12,2)"), 2, ColumnNullability::Unknown, false),
            }));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_l2"),
            QStringLiteral("SELECT order_id, amt AS total_amt FROM public.v_l1"),
            {
                makeCol(QStringLiteral("order_id"), QStringLiteral("bigint"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("total_amt"), QStringLiteral("numeric(12,2)"), 2, ColumnNullability::Unknown, false),
            }));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_l3"),
            QStringLiteral("SELECT order_id, total_amt FROM public.v_l2"),
            {
                makeCol(QStringLiteral("order_id"), QStringLiteral("bigint"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("total_amt"), QStringLiteral("numeric(12,2)"), 2, ColumnNullability::Unknown, false),
            }));

        const auto res = quesail::traceViewColumn(
            snap, {}, QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_l3"), QStringLiteral("total_amt"));
        QCOMPARE(res.status, ViewTraceStatus::Direct);
        QCOMPARE(res.directBase.table, QStringLiteral("orders"));
        QCOMPARE(res.directBase.column, QStringLiteral("amount"));
        QCOMPARE(res.directBase.comment, QStringLiteral("订单金额"));
        QCOMPARE(res.directBase.nullability, ColumnNullability::NotNull);
        QCOMPARE(res.hopChain.size(), 4);
        QCOMPARE(res.hopChain.front(), QStringLiteral("v_l3.total_amt"));
        QCOMPARE(res.hopChain.back(), QStringLiteral("orders.amount"));

        const auto pkRes = quesail::traceViewColumn(
            snap, {}, QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_l3"), QStringLiteral("order_id"));
        QCOMPARE(pkRes.status, ViewTraceStatus::Direct);
        QVERIFY(pkRes.directBase.isPrimaryKey);
    }

    void explicitColumnListAndWildcard() {
        auto snap = makeSnapshot(DatabaseKind::SQLite, QStringLiteral("main"), QStringLiteral("main"));
        snap->objects.push_back(makeTable(
            QStringLiteral("main"), QStringLiteral("main"), QStringLiteral("users"), QStringLiteral("用户表"),
            {
                makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1, ColumnNullability::NotNull, true, QStringLiteral("用户ID")),
                makeCol(QStringLiteral("email"), QStringLiteral("TEXT"), 2, ColumnNullability::Nullable, false, QStringLiteral("邮箱地址")),
            },
            {QStringLiteral("id")}));
        snap->objects.push_back(makeView(
            QStringLiteral("main"), QStringLiteral("main"), QStringLiteral("v_renamed"),
            QStringLiteral("CREATE VIEW v_renamed (uid, mail_addr) AS SELECT id, email FROM users"),
            {
                makeCol(QStringLiteral("uid"), QStringLiteral("INTEGER"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("mail_addr"), QStringLiteral("TEXT"), 2, ColumnNullability::Unknown, false),
            }));
        snap->objects.push_back(makeView(
            QStringLiteral("main"), QStringLiteral("main"), QStringLiteral("v_star"),
            QStringLiteral("CREATE VIEW v_star AS SELECT * FROM users"),
            {
                makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("email"), QStringLiteral("TEXT"), 2, ColumnNullability::Unknown, false),
            }));

        const auto renamed = quesail::traceViewColumn(
            snap, {}, QStringLiteral("main"), QStringLiteral("main"), QStringLiteral("v_renamed"), QStringLiteral("mail_addr"));
        QCOMPARE(renamed.status, ViewTraceStatus::Direct);
        QCOMPARE(renamed.directBase.table, QStringLiteral("users"));
        QCOMPARE(renamed.directBase.column, QStringLiteral("email"));
        QCOMPARE(renamed.directBase.comment, QStringLiteral("邮箱地址"));
        QCOMPARE(renamed.directBase.nullability, ColumnNullability::Nullable);

        const auto star = quesail::traceViewColumn(
            snap, {}, QStringLiteral("main"), QStringLiteral("main"), QStringLiteral("v_star"), QStringLiteral("email"));
        QCOMPARE(star.status, ViewTraceStatus::Direct);
        QCOMPARE(star.directBase.table, QStringLiteral("users"));
        QCOMPARE(star.directBase.column, QStringLiteral("email"));
        QCOMPARE(star.directBase.comment, QStringLiteral("邮箱地址"));
    }

    void cteInsideViewAndExpression() {
        auto snap = makeSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        snap->objects.push_back(makeTable(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("items"), QStringLiteral("商品表"),
            {
                makeCol(QStringLiteral("price"), QStringLiteral("numeric"), 1, ColumnNullability::NotNull, true, QStringLiteral("单价")),
                makeCol(QStringLiteral("qty"), QStringLiteral("integer"), 2, ColumnNullability::NotNull, true, QStringLiteral("数量")),
                makeCol(QStringLiteral("sku"), QStringLiteral("varchar(64)"), 3, ColumnNullability::NotNull, true, QStringLiteral("SKU编码")),
            }));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_sales"),
            QStringLiteral("WITH base AS (SELECT sku, price, qty FROM public.items) "
                           "SELECT sku, price * qty AS total_amount FROM base"),
            {
                makeCol(QStringLiteral("sku"), QStringLiteral("varchar(64)"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("total_amount"), QStringLiteral("numeric"), 2, ColumnNullability::Unknown, false),
            }));

        const auto ctePass = quesail::traceViewColumn(
            snap, {}, QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_sales"), QStringLiteral("sku"));
        QCOMPARE(ctePass.status, ViewTraceStatus::Direct);
        QCOMPARE(ctePass.directBase.table, QStringLiteral("items"));
        QCOMPARE(ctePass.directBase.column, QStringLiteral("sku"));
        QCOMPARE(ctePass.directBase.comment, QStringLiteral("SKU编码"));

        const auto exprRes = quesail::traceViewColumn(
            snap, {}, QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_sales"), QStringLiteral("total_amount"));
        QCOMPARE(exprRes.status, ViewTraceStatus::Expression);
        QVERIFY(exprRes.expressionSql.contains(QStringLiteral("price")));
        QVERIFY(exprRes.expressionSql.contains(QStringLiteral("qty")));
        QCOMPARE(exprRes.sources.size(), 2);
    }

    void cycleSafety() {
        auto snap = makeSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_a"),
            QStringLiteral("SELECT x FROM public.v_b"),
            {makeCol(QStringLiteral("x"), QStringLiteral("int"), 1, ColumnNullability::Unknown, false)}));
        snap->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_b"),
            QStringLiteral("SELECT x FROM public.v_a"),
            {makeCol(QStringLiteral("x"), QStringLiteral("int"), 1, ColumnNullability::Unknown, false)}));

        const auto res = quesail::traceViewColumn(
            snap, {}, QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_a"), QStringLiteral("x"));
        QCOMPARE(res.status, ViewTraceStatus::Unresolved);
        QCOMPARE(res.truncatedReason, QStringLiteral("cycle"));
    }

    void crossDialectViewDefinitions() {
        struct Case {
            DatabaseKind driver;
            QString db;
            QString schema;
            QString ddl;
        };
        const QVector<Case> cases = {
            {DatabaseKind::MySQL, QStringLiteral("app"), QString{}, QStringLiteral("select `t`.`name` AS `name` from `app`.`t`")},
            {DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("SELECT t.name FROM public.t;")},
            {DatabaseKind::Oracle, QStringLiteral("ORCL"), QStringLiteral("HR"), QStringLiteral("SELECT \"T\".\"NAME\" FROM \"HR\".\"T\" WITH READ ONLY")},
            {DatabaseKind::SQLServer, QStringLiteral("app"), QStringLiteral("dbo"), QStringLiteral("CREATE VIEW [dbo].[v_t] AS SELECT [name] FROM [dbo].[t]")},
            {DatabaseKind::SQLite, QStringLiteral("main"), QStringLiteral("main"), QStringLiteral("CREATE VIEW v_t AS SELECT name FROM t")},
        };
        for (const auto &c : cases) {
            auto snap = makeSnapshot(c.driver, c.db, c.schema);
            snap->objects.push_back(makeTable(
                c.db, c.schema, QStringLiteral("t"), QStringLiteral("测试表"),
                {makeCol(QStringLiteral("name"), QStringLiteral("varchar(100)"), 1, ColumnNullability::NotNull, true, QStringLiteral("名称字段"))}));
            snap->objects.push_back(makeView(
                c.db, c.schema, QStringLiteral("v_t"), c.ddl,
                {makeCol(QStringLiteral("name"), QStringLiteral("varchar(100)"), 1, ColumnNullability::Unknown, false)}));
            const auto res = quesail::traceViewColumn(snap, {}, c.db, c.schema, QStringLiteral("v_t"), QStringLiteral("name"));
            QCOMPARE(res.status, ViewTraceStatus::Direct);
            QCOMPARE(res.directBase.table, QStringLiteral("t"));
            QCOMPARE(res.directBase.column, QStringLiteral("name"));
            QCOMPARE(res.directBase.comment, QStringLiteral("名称字段"));
        }
    }

    void columnHoverPreviewFormattingAndRelatedSnapshot() {
        auto primary = makeSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("public"));
        MetadataForeignKey fk;
        fk.name = QStringLiteral("fk_orders_user");
        fk.columns = QStringList{QStringLiteral("user_id")};
        fk.refTable = QStringLiteral("users");
        fk.refColumns = QStringList{QStringLiteral("id")};
        primary->objects.push_back(makeTable(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("订单表"),
            {
                makeCol(QStringLiteral("id"), QStringLiteral("bigint"), 1, ColumnNullability::NotNull, true, QStringLiteral("订单主键")),
                makeCol(QStringLiteral("user_id"), QStringLiteral("bigint"), 2, ColumnNullability::NotNull, true, QStringLiteral("下单用户")),
                makeCol(QStringLiteral("memo"), QStringLiteral("text"), 3, ColumnNullability::Nullable, false, QStringLiteral("客户备注")),
            },
            {QStringLiteral("id")}, {fk}));
        primary->objects.push_back(makeView(
            QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("v_orders"),
            QStringLiteral("SELECT id, user_id, memo FROM public.orders"),
            {
                makeCol(QStringLiteral("id"), QStringLiteral("bigint"), 1, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("user_id"), QStringLiteral("bigint"), 2, ColumnNullability::Unknown, false),
                makeCol(QStringLiteral("memo"), QStringLiteral("text"), 3, ColumnNullability::Unknown, false),
            },
            QStringLiteral("订单视图")));

        auto related = makeSnapshot(DatabaseKind::PostgreSQL, QStringLiteral("app"), QStringLiteral("audit"));
        related->objects.push_back(makeTable(
            QStringLiteral("app"), QStringLiteral("audit"), QStringLiteral("events"), QStringLiteral("审计事件表"),
            {makeCol(QStringLiteral("event_code"), QStringLiteral("varchar(32)"), 1, ColumnNullability::NotNull, true, QStringLiteral("事件编码"))}));

        // 1. Base table column with PK/FK/NOT NULL/comment
        {
            const std::string sql = "SELECT o.user_id FROM public.orders o";
            MetadataCatalog cat(primary, {related});
            quesail::sql::compiler::LanguageOptions lang;
            quesail::sql::compiler::NameResolutionContext ctx{"app", "public", quesail::sql::compiler::Dialect::PostgreSQL};
            const auto info = quesail::sql::compiler::inspectSqlSymbolInScript(
                quesail::sql::compiler::Dialect::PostgreSQL, sql, lang, &cat, ctx, sql.find("user_id"));
            const auto preview = quesail::ui::buildColumnHoverPreview(info, primary, {related}, 1, 10);
            QVERIFY(preview.metaLine.contains(QStringLiteral("bigint")));
            QVERIFY(preview.metaLine.contains(QStringLiteral("NOT NULL")));
            QVERIFY(preview.metaLine.contains(QStringLiteral("FK")));
            QVERIFY(preview.metaLine.contains(QStringLiteral("users.id")));
            QCOMPARE(preview.comment, QStringLiteral("下单用户"));
        }

        // 2. CTE wrapping a view inherits base comment & hop chain
        {
            const std::string sql = "WITH w AS (SELECT memo FROM public.v_orders) SELECT w.memo FROM w";
            MetadataCatalog cat(primary, {related});
            quesail::sql::compiler::LanguageOptions lang;
            quesail::sql::compiler::NameResolutionContext ctx{"app", "public", quesail::sql::compiler::Dialect::PostgreSQL};
            const auto info = quesail::sql::compiler::inspectSqlSymbolInScript(
                quesail::sql::compiler::Dialect::PostgreSQL, sql, lang, &cat, ctx, sql.rfind("memo"));
            const auto preview = quesail::ui::buildColumnHoverPreview(info, primary, {related}, 1, 50);
            QVERIFY(preview.comment.contains(QStringLiteral("客户备注")));
            QVERIFY(preview.body.contains(QStringLiteral("v_orders.memo")));
            QVERIFY(preview.body.contains(QStringLiteral("orders.memo")));
        }

        // 3. Cross-database related snapshot column (matches MetadataCatalog peer rules)
        {
            auto mysqlPrimary = makeSnapshot(DatabaseKind::MySQL, QStringLiteral("app"), QString{});
            mysqlPrimary->profileId = QStringLiteral("p-mysql");
            mysqlPrimary->identity = QStringLiteral("id-mysql");
            auto mysqlRelated = makeSnapshot(DatabaseKind::MySQL, QStringLiteral("audit"), QString{});
            mysqlRelated->profileId = QStringLiteral("p-mysql");
            mysqlRelated->identity = QStringLiteral("id-mysql");
            mysqlRelated->objects.push_back(makeTable(
                QStringLiteral("audit"), QStringLiteral("audit"), QStringLiteral("events"), QStringLiteral("审计事件表"),
                {makeCol(QStringLiteral("event_code"), QStringLiteral("varchar(32)"), 1, ColumnNullability::NotNull, true, QStringLiteral("事件编码"))}));

            const std::string sql = "SELECT e.event_code FROM audit.events e";
            MetadataCatalog cat(mysqlPrimary, {mysqlRelated});
            quesail::sql::compiler::LanguageOptions lang;
            quesail::sql::compiler::NameResolutionContext ctx{"app", "", quesail::sql::compiler::Dialect::MySQL};
            const auto info = quesail::sql::compiler::inspectSqlSymbolInScript(
                quesail::sql::compiler::Dialect::MySQL, sql, lang, &cat, ctx, sql.find("event_code"));
            const auto preview = quesail::ui::buildColumnHoverPreview(info, mysqlPrimary, {mysqlRelated}, 1, 10);
            QVERIFY(preview.comment.contains(QStringLiteral("事件编码")));
            QVERIFY(preview.metaLine.contains(QStringLiteral("NOT NULL")));
        }
    }
};

QTEST_MAIN(ColumnHoverViewTraceTest)
#include "column_hover_view_trace_test.moc"
