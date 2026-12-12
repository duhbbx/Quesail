#include <QtTest>

#include "quesail/er_model.hpp"
#include "quesail/er_svg_export.hpp"
#include "quesail/visual_query_builder.hpp"

#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QXmlStreamReader>

namespace {

quesail::TableColumn makeColumn(const QString &name, const QString &type,
                                bool nullable = true, int pk = 0) {
    quesail::TableColumn col;
    col.name = name;
    col.type = type;
    col.nullable = nullable;
    col.primaryKey = pk;
    return col;
}

quesail::TableObject makeForeignKey(const QString &name, const QStringList &cols,
                                    const QString &refSchema, const QString &refTable,
                                    const QStringList &refCols, bool enabled = true) {
    quesail::TableObject fk;
    fk.kind = quesail::TableObjectKind::ForeignKey;
    fk.name = name;
    fk.columns = cols;
    fk.referenceSchema = refSchema;
    fk.referenceTable = refTable;
    fk.referenceColumns = refCols;
    fk.enabled = enabled;
    return fk;
}

struct SvgStats {
    bool validXml = false;
    QString errorString;
    QString rootName;
    int rectCount = 0;
    int ellipseCount = 0;
    int polygonCount = 0;
    int pathCount = 0;
    int lineCount = 0;
    QString allText;
};

SvgStats inspectSvg(const QByteArray &svgBytes) {
    SvgStats stats;
    QXmlStreamReader xml(svgBytes);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString tag = xml.name().toString();
            if (stats.rootName.isEmpty())
                stats.rootName = tag;
            if (tag == QLatin1String("rect"))
                ++stats.rectCount;
            else if (tag == QLatin1String("ellipse"))
                ++stats.ellipseCount;
            else if (tag == QLatin1String("polygon"))
                ++stats.polygonCount;
            else if (tag == QLatin1String("path"))
                ++stats.pathCount;
            else if (tag == QLatin1String("line"))
                ++stats.lineCount;
        } else if (token == QXmlStreamReader::Characters) {
            stats.allText += xml.text().toString() + QLatin1Char('\n');
        }
    }
    stats.validXml = !xml.hasError();
    if (xml.hasError())
        stats.errorString = xml.errorString();
    return stats;
}

quesail::er::Project buildSampleErProject() {
    quesail::er::Project project;
    project.title = QStringLiteral("电商核心模型");
    project.driver = quesail::DatabaseKind::PostgreSQL;
    project.schema = QStringLiteral("public");

    quesail::TableDefinition users;
    users.node.kind = QStringLiteral("table");
    users.node.schema = QStringLiteral("public");
    users.node.name = users.node.object = QStringLiteral("users");
    users.columns = {
        makeColumn(QStringLiteral("id"), QStringLiteral("bigint"), false, 1),
        makeColumn(QStringLiteral("email"), QStringLiteral("varchar(255)"), false, 0),
        makeColumn(QStringLiteral("created_at"), QStringLiteral("timestamp"), false, 0),
    };
    project.add(std::move(users), true);

    quesail::TableDefinition orders;
    orders.node.kind = QStringLiteral("table");
    orders.node.schema = QStringLiteral("public");
    orders.node.name = orders.node.object = QStringLiteral("orders");
    orders.columns = {
        makeColumn(QStringLiteral("id"), QStringLiteral("bigint"), false, 1),
        makeColumn(QStringLiteral("user_id"), QStringLiteral("bigint"), false, 0),
        makeColumn(QStringLiteral("total_amount"), QStringLiteral("numeric(12,2)"), false, 0),
        makeColumn(QStringLiteral("status"), QStringLiteral("varchar(32)"), true, 0),
    };
    orders.objects = {
        makeForeignKey(QStringLiteral("fk_orders_user"), {QStringLiteral("user_id")},
                       QStringLiteral("public"), QStringLiteral("users"), {QStringLiteral("id")})
    };
    project.add(std::move(orders), true);

    quesail::TableDefinition orderItems;
    orderItems.node.kind = QStringLiteral("table");
    orderItems.node.schema = QStringLiteral("public");
    orderItems.node.name = orderItems.node.object = QStringLiteral("order_items");
    orderItems.columns = {
        makeColumn(QStringLiteral("id"), QStringLiteral("bigint"), false, 1),
        makeColumn(QStringLiteral("order_id"), QStringLiteral("bigint"), false, 0),
        makeColumn(QStringLiteral("sku"), QStringLiteral("varchar(64)"), false, 0),
        makeColumn(QStringLiteral("qty"), QStringLiteral("integer"), false, 0),
    };
    orderItems.objects = {
        makeForeignKey(QStringLiteral("fk_items_order"), {QStringLiteral("order_id")},
                       QStringLiteral("public"), QStringLiteral("orders"), {QStringLiteral("id")})
    };
    project.add(std::move(orderItems), true);

    return project;
}

} // namespace

class VisualQueryBuilderTest final : public QObject {
    Q_OBJECT

private slots:
    void inferForeignKeyJoinsMatchesCaseInsensitively() {
        quesail::VisualTableNode users;
        users.tableId = QStringLiteral("t_users");
        users.schema = QStringLiteral("Public");
        users.tableName = QStringLiteral("Users");
        users.columns = {
            makeColumn(QStringLiteral("id"), QStringLiteral("bigint"), false, 1),
            makeColumn(QStringLiteral("email"), QStringLiteral("text"), false, 0),
        };

        quesail::VisualTableNode orders;
        orders.tableId = QStringLiteral("t_orders");
        orders.schema = QStringLiteral("public");
        orders.tableName = QStringLiteral("orders");
        orders.columns = {
            makeColumn(QStringLiteral("id"), QStringLiteral("bigint"), false, 1),
            makeColumn(QStringLiteral("user_id"), QStringLiteral("bigint"), false, 0),
        };
        orders.objects = {
            makeForeignKey(QStringLiteral("fk_orders_users"), {QStringLiteral("user_id")},
                           QStringLiteral("PUBLIC"), QStringLiteral("USERS"), {QStringLiteral("id")}, true),
            makeForeignKey(QStringLiteral("fk_orders_users_dup"), {QStringLiteral("user_id")},
                           QStringLiteral("public"), QStringLiteral("users"), {QStringLiteral("id")}, true),
            makeForeignKey(QStringLiteral("fk_disabled"), {QStringLiteral("user_id")},
                           QStringLiteral("public"), QStringLiteral("users"), {QStringLiteral("id")}, false),
        };

        const auto joins = quesail::inferForeignKeyJoins({users, orders});
        QCOMPARE(joins.size(), 1);
        QCOMPARE(joins[0].leftTableId, QStringLiteral("t_orders"));
        QCOMPARE(joins[0].leftColumn, QStringLiteral("user_id"));
        QCOMPARE(joins[0].rightTableId, QStringLiteral("t_users"));
        QCOMPARE(joins[0].rightColumn, QStringLiteral("id"));
        QCOMPARE(joins[0].joinKind, quesail::VisualJoinKind::Inner);
    }

    void buildSqlEmptyReturnsHelpfulComment() {
        quesail::VisualQueryModel empty;
        const QString sql = quesail::buildVisualQuerySql(empty, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(sql.startsWith(QStringLiteral("-- ")));
        QVERIFY(sql.contains(QStringLiteral("请先拖入或添加数据表")));
    }

    void buildSqlHandlesJoinsAggregatesGroupByWhereOrderAcrossDialects() {
        quesail::VisualQueryModel model;
        model.distinct = true;
        model.limit = 50;

        quesail::VisualTableNode users;
        users.tableId = QStringLiteral("t1");
        users.schema = QStringLiteral("app");
        users.tableName = QStringLiteral("users");
        users.alias = QStringLiteral("u");
        model.tables.push_back(users);

        quesail::VisualTableNode orders;
        orders.tableId = QStringLiteral("t2");
        orders.schema = QStringLiteral("app");
        orders.tableName = QStringLiteral("orders");
        orders.alias = QStringLiteral("o");
        model.tables.push_back(orders);

        quesail::VisualTableNode payments;
        payments.tableId = QStringLiteral("t3");
        payments.schema = QStringLiteral("app");
        payments.tableName = QStringLiteral("payments");
        payments.alias = QStringLiteral("p");
        model.tables.push_back(payments);

        model.joins.push_back({QStringLiteral("t1"), QStringLiteral("id"),
                               QStringLiteral("t2"), QStringLiteral("user_id"),
                               quesail::VisualJoinKind::Inner});
        model.joins.push_back({QStringLiteral("t2"), QStringLiteral("id"),
                               QStringLiteral("t3"), QStringLiteral("order_id"),
                               quesail::VisualJoinKind::Left});

        model.columns.push_back({QStringLiteral("t1"), QStringLiteral("id"), QString(), QStringLiteral("user_id")});
        model.columns.push_back({QStringLiteral("t1"), QStringLiteral("email"), QString(), QString()});
        model.columns.push_back({QStringLiteral("t2"), QStringLiteral("id"), QStringLiteral("COUNT"), QStringLiteral("order_count")});
        model.columns.push_back({QStringLiteral("t3"), QStringLiteral("amount"), QStringLiteral("SUM"), QStringLiteral("paid_total")});

        model.filters.push_back({QStringLiteral("t2"), QStringLiteral("status"), QStringLiteral("="), QStringLiteral("'paid'"), false});
        model.filters.push_back({QStringLiteral("t3"), QStringLiteral("refunded_at"), QStringLiteral("IS NULL"), QString(), true});

        model.orders.push_back({QStringLiteral("t1"), QStringLiteral("id"), false});
        model.orders.push_back({QStringLiteral("t2"), QStringLiteral("created_at"), true});

        // PostgreSQL
        const QString pgSql = quesail::buildVisualQuerySql(model, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(pgSql.contains(QStringLiteral("SELECT DISTINCT")));
        QVERIFY(pgSql.contains(QStringLiteral("COUNT(\"o\".\"id\") AS \"order_count\"")));
        QVERIFY(pgSql.contains(QStringLiteral("SUM(\"p\".\"amount\") AS \"paid_total\"")));
        QVERIFY(pgSql.contains(QStringLiteral("FROM \"app\".\"users\" AS \"u\"")));
        QVERIFY(pgSql.contains(QStringLiteral("INNER JOIN \"app\".\"orders\" AS \"o\" ON \"u\".\"id\" = \"o\".\"user_id\"")));
        QVERIFY(pgSql.contains(QStringLiteral("LEFT JOIN \"app\".\"payments\" AS \"p\" ON \"o\".\"id\" = \"p\".\"order_id\"")));
        QVERIFY(pgSql.contains(QStringLiteral("WHERE \"o\".\"status\" = 'paid' OR \"p\".\"refunded_at\" IS NULL")));
        QVERIFY(pgSql.contains(QStringLiteral("GROUP BY \"u\".\"id\", \"u\".\"email\"")));
        QVERIFY(pgSql.contains(QStringLiteral("ORDER BY \"u\".\"id\" ASC, \"o\".\"created_at\" DESC")));
        QVERIFY(pgSql.contains(QStringLiteral("LIMIT 50")));

        // MySQL
        const QString mysqlSql = quesail::buildVisualQuerySql(model, quesail::DatabaseKind::MySQL);
        QVERIFY(mysqlSql.contains(QStringLiteral("FROM `app`.`users` AS `u`")));
        QVERIFY(mysqlSql.contains(QStringLiteral("COUNT(`o`.`id`) AS `order_count`")));
        QVERIFY(mysqlSql.contains(QStringLiteral("GROUP BY `u`.`id`, `u`.`email`")));
        QVERIFY(mysqlSql.contains(QStringLiteral("LIMIT 50")));

        // SQL Server
        const QString mssqlSql = quesail::buildVisualQuerySql(model, quesail::DatabaseKind::SQLServer);
        QVERIFY(mssqlSql.contains(QStringLiteral("SELECT DISTINCT TOP 50")));
        QVERIFY(mssqlSql.contains(QStringLiteral("FROM [app].[users] AS [u]")));
        QVERIFY(mssqlSql.contains(QStringLiteral("COUNT([o].[id]) AS [order_count]")));
        QVERIFY(!mssqlSql.contains(QStringLiteral("LIMIT 50")));

        // Oracle
        const QString oraSql = quesail::buildVisualQuerySql(model, quesail::DatabaseKind::Oracle);
        QVERIFY(oraSql.contains(QStringLiteral("FROM \"app\".\"users\" \"u\"")));
        QVERIFY(oraSql.contains(QStringLiteral("FETCH FIRST 50 ROWS ONLY")));
        QVERIFY(!oraSql.contains(QStringLiteral("LIMIT 50")));
    }

    void erSvgExportCrowFootAndChenValidXml() {
        const auto project = buildSampleErProject();
        const auto graph = quesail::er::makeGraph(project);
        const auto arrangement = quesail::er::arrange(project, graph);

        // 1. CrowFootTable notation (light & dark)
        for (bool dark : {false, true}) {
            quesail::er::ErSvgOptions opts;
            opts.notation = quesail::er::ErSvgNotation::CrowFootTable;
            opts.darkTheme = dark;
            const QByteArray svg = quesail::er::renderErProjectSvg(project, graph, arrangement, opts);
            const SvgStats stats = inspectSvg(svg);
            QVERIFY2(stats.validXml, qPrintable(stats.errorString));
            QCOMPARE(stats.rootName, QStringLiteral("svg"));
            QVERIFY(stats.rectCount >= 6);
            QVERIFY(stats.pathCount >= 2);
            QVERIFY(stats.allText.contains(QStringLiteral("users")));
            QVERIFY(stats.allText.contains(QStringLiteral("orders")));
            QVERIFY(stats.allText.contains(QStringLiteral("order_items")));
            QVERIFY(stats.allText.contains(QStringLiteral("email")));
            QVERIFY(stats.allText.contains(QStringLiteral("total_amount")));
            QVERIFY(stats.allText.contains(QStringLiteral("PK")));
        }

        // 2. Chen notation (light & dark)
        for (bool dark : {false, true}) {
            quesail::er::ErSvgOptions opts;
            opts.notation = quesail::er::ErSvgNotation::Chen;
            opts.darkTheme = dark;
            const QByteArray svg = quesail::er::renderErProjectSvg(project, graph, arrangement, opts);
            const SvgStats stats = inspectSvg(svg);
            QVERIFY2(stats.validXml, qPrintable(stats.errorString));
            QCOMPARE(stats.rootName, QStringLiteral("svg"));
            QVERIFY(stats.rectCount >= 4);
            QVERIFY(stats.ellipseCount >= 11);
            QVERIFY(stats.polygonCount >= 2);
            QVERIFY(stats.lineCount >= 15);
            QVERIFY(stats.allText.contains(QStringLiteral("users")));
            QVERIFY(stats.allText.contains(QStringLiteral("orders")));
            QVERIFY(stats.allText.contains(QStringLiteral("order_items")));
            QVERIFY(stats.allText.contains(QStringLiteral("email")));
            QVERIFY(stats.allText.contains(QStringLiteral("user_id")));
            QVERIFY(stats.allText.contains(QStringLiteral("1")));
            QVERIFY(stats.allText.contains(QStringLiteral("N")));
            QVERIFY(svg.contains("text-decoration=\"underline\""));
        }

        // 3. Bound check (maxEntities = 2)
        {
            quesail::er::ErSvgOptions opts;
            opts.notation = quesail::er::ErSvgNotation::Chen;
            opts.maxEntities = 2;
            const QByteArray boundedSvg = quesail::er::renderErProjectSvg(project, graph, arrangement, opts);
            const SvgStats stats = inspectSvg(boundedSvg);
            QVERIFY2(stats.validXml, qPrintable(stats.errorString));
            QVERIFY(stats.allText.contains(QStringLiteral("users")));
            QVERIFY(stats.allText.contains(QStringLiteral("orders")));
            QVERIFY(!stats.allText.contains(QStringLiteral("order_items")));
        }

        // 4. File export via exportErProjectSvgFile
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString crowFile = dir.filePath(QStringLiteral("crow.svg"));
        quesail::er::ErSvgOptions crowOpts;
        crowOpts.notation = quesail::er::ErSvgNotation::CrowFootTable;
        quesail::er::exportErProjectSvgFile(crowFile, project, crowOpts);

        QFile fCrow(crowFile);
        QVERIFY(fCrow.open(QIODevice::ReadOnly));
        const SvgStats crowFileStats = inspectSvg(fCrow.readAll());
        QVERIFY2(crowFileStats.validXml, qPrintable(crowFileStats.errorString));
        QVERIFY(crowFileStats.allText.contains(QStringLiteral("order_items")));

        const QString chenFile = dir.filePath(QStringLiteral("chen.svg"));
        quesail::er::ErSvgOptions chenOpts;
        chenOpts.notation = quesail::er::ErSvgNotation::Chen;
        quesail::er::exportErProjectSvgFile(chenFile, project, chenOpts);

        QFile fChen(chenFile);
        QVERIFY(fChen.open(QIODevice::ReadOnly));
        const SvgStats chenFileStats = inspectSvg(fChen.readAll());
        QVERIFY2(chenFileStats.validXml, qPrintable(chenFileStats.errorString));
        QVERIFY(chenFileStats.ellipseCount >= 11);
        QVERIFY(chenFileStats.polygonCount >= 2);
    }
};

QTEST_GUILESS_MAIN(VisualQueryBuilderTest)

#include "visual_query_builder_test.moc"
