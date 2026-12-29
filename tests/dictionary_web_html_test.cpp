// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dictionary_web_html.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

DatabaseDictionary sampleDictionary() {
    DatabaseDictionary dict;
    dict.scope = QStringLiteral("TEST");
    dict.serverVersion = QStringLiteral("DM8 8.1.3.162");
    dict.sections.push_back({0, QStringLiteral("skylerx-dm8"), QStringLiteral("达梦 DM8 8.1.3.162")});
    dict.sections.push_back({0, QStringLiteral("TEST"), QStringLiteral("Schema")});

    DatabaseDictionaryTable users;
    users.name = QStringLiteral("\"TEST\".\"users\"");
    users.object = QStringLiteral("users");
    users.kind = QStringLiteral("table");
    users.comment = QStringLiteral("用户主表");
    TableColumn uid;
    uid.name = QStringLiteral("id");
    uid.type = QStringLiteral("BIGINT");
    uid.primaryKey = 1;
    uid.nullable = false;
    uid.comment = QStringLiteral("主键ID");
    TableColumn uname;
    uname.name = QStringLiteral("username");
    uname.type = QStringLiteral("VARCHAR2(64)");
    uname.nullable = false;
    uname.defaultExpression = QStringLiteral("''");
    uname.comment = QStringLiteral("登录名");
    users.columns = {uid, uname};
    TableObject idx;
    idx.kind = TableObjectKind::Index;
    idx.name = QStringLiteral("idx_users_name");
    idx.columns = QStringList{QStringLiteral("username")};
    idx.unique = true;
    users.objects.push_back(idx);
    users.partitionSpec.enabled = true;
    users.partitionSpec.strategy = PartitionStrategy::Range;
    users.partitionSpec.keyColumns = QStringList{QStringLiteral("id")};
    TablePartitionItem p1;
    p1.name = QStringLiteral("p0");
    p1.boundKind = PartitionBoundKind::LessThan;
    p1.upperBound = QStringLiteral("10000");
    users.partitionSpec.partitions.push_back(p1);
    dict.tables.push_back(users);

    DatabaseDictionaryTable orders;
    orders.name = QStringLiteral("\"TEST\".\"orders\"");
    orders.object = QStringLiteral("orders");
    orders.kind = QStringLiteral("table");
    orders.comment = QStringLiteral("订单表");
    TableColumn oid;
    oid.name = QStringLiteral("order_id");
    oid.type = QStringLiteral("BIGINT");
    oid.primaryKey = 1;
    oid.nullable = false;
    TableColumn ouid;
    ouid.name = QStringLiteral("user_id");
    ouid.type = QStringLiteral("BIGINT");
    ouid.nullable = false;
    ouid.comment = QStringLiteral("下单用户");
    orders.columns = {oid, ouid};
    TableObject fk;
    fk.kind = TableObjectKind::ForeignKey;
    fk.name = QStringLiteral("fk_orders_user");
    fk.columns = QStringList{QStringLiteral("user_id")};
    fk.referenceSchema = QStringLiteral("TEST");
    fk.referenceTable = QStringLiteral("users");
    fk.referenceColumns = QStringList{QStringLiteral("id")};
    fk.onDelete = QStringLiteral("CASCADE");
    fk.onUpdate = QStringLiteral("NO ACTION");
    orders.objects.push_back(fk);
    TableObject chk;
    chk.kind = TableObjectKind::Check;
    chk.name = QStringLiteral("chk_user_pos");
    chk.expression = QStringLiteral("user_id > 0");
    orders.objects.push_back(chk);
    TableObject trg;
    trg.kind = TableObjectKind::Trigger;
    trg.name = QStringLiteral("trg_orders_bi");
    trg.expression = QStringLiteral("BEFORE INSERT");
    orders.objects.push_back(trg);
    dict.tables.push_back(orders);

    DatabaseDictionaryTable v;
    v.name = QStringLiteral("\"TEST\".\"v_orders\"");
    v.object = QStringLiteral("v_orders");
    v.kind = QStringLiteral("view");
    TableColumn vc;
    vc.name = QStringLiteral("order_id");
    vc.type = QStringLiteral("BIGINT");
    vc.nullable = true;
    v.columns = {vc};
    dict.tables.push_back(v);

    DatabaseDictionaryTable mv;
    mv.name = QStringLiteral("\"TEST\".\"mv_summary\"");
    mv.object = QStringLiteral("mv_summary");
    mv.kind = QStringLiteral("materializedView");
    mv.columns = {vc};
    dict.tables.push_back(mv);

    return dict;
}

} // namespace

class DictionaryWebHtmlTest final : public QObject {
    Q_OBJECT

private slots:
    void generatesSidebarOverviewAndObjectCards() {
        const auto dict = sampleDictionary();
        ui::DictionaryLayout layout;
        layout.theme = ui::DictionaryTheme::Lake;
        layout.comments = true;
        layout.details = true;

        const QString html = ui::dictionaryWebHtml(dict, layout, cancellation());
        QVERIFY(html.contains(QStringLiteral("class='sidebar'")));
        QVERIFY(html.contains(QStringLiteral("id='searchTrigger'")));
        QVERIFY(html.contains(QStringLiteral("id='searchModal'")));
        QVERIFY(html.contains(QStringLiteral("id='themeToggle'")));
        QVERIFY(html.contains(QStringLiteral("id='overview'")));
        QVERIFY(html.contains(QStringLiteral("id='contents'")));
        QVERIFY(html.contains(QStringLiteral("id='object-0'")));
        QVERIFY(html.contains(QStringLiteral("id='object-1'")));
        QVERIFY(html.contains(QStringLiteral("id='object-2'")));
        QVERIFY(html.contains(QStringLiteral("id='object-3'")));
        QVERIFY(html.contains(QStringLiteral("kind-mview")));
        QVERIFY(html.contains(QStringLiteral("DM8 8.1.3.162")));
        QVERIFY(html.contains(QStringLiteral("idx_users_name")));
        QVERIFY(html.contains(QStringLiteral("UNIQUE")));
        QVERIFY(html.contains(QStringLiteral("chk_user_pos")));
        QVERIFY(html.contains(QStringLiteral("trg_orders_bi")));
        QVERIFY(html.contains(QStringLiteral("p0")));

        // Verify bi-directional FK jumping
        QVERIFY(html.contains(QStringLiteral("data-jump='object-0' data-push-back='1' data-from='object-1'")));
        QVERIFY(html.contains(QStringLiteral("data-jump='object-1' data-push-back='1' data-from='object-0'")));

        // Verify embedded JSON search index parses cleanly
        const int jsonStart = html.indexOf(QStringLiteral("<script id='dict-search-data' type='application/json'>"));
        QVERIFY(jsonStart >= 0);
        const int dataBegin = html.indexOf(QLatin1Char('>'), jsonStart) + 1;
        const int dataEnd = html.indexOf(QStringLiteral("</script>"), dataBegin);
        QVERIFY(dataEnd > dataBegin);
        const QByteArray rawJson = html.mid(dataBegin, dataEnd - dataBegin).toUtf8();
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(rawJson, &err);
        QCOMPARE(err.error, QJsonParseError::NoError);
        QVERIFY(doc.isArray());
        QCOMPARE(doc.array().size(), 4);
    }

    void respectsCommentsDetailsFlagsAndThemes() {
        const auto dict = sampleDictionary();
        ui::DictionaryLayout layout;
        layout.comments = false;
        layout.details = false;
        layout.introduction = false;
        layout.contents = false;

        const QString html = ui::dictionaryWebHtml(dict, layout, cancellation());
        QVERIFY(!html.contains(QStringLiteral("用户主表")));
        QVERIFY(!html.contains(QStringLiteral("idx_users_name")));
        QVERIFY(!html.contains(QStringLiteral("trg_orders_bi")));
        QVERIFY(!html.contains(QStringLiteral("id='introduction'")));
        QVERIFY(!html.contains(QStringLiteral("id='contents'")));

        for (int i = 0; i < 5; ++i) {
            ui::DictionaryLayout themed;
            themed.theme = ui::DictionaryTheme(i);
            const QString out = ui::dictionaryWebHtml(dict, themed, cancellation());
            const auto accent = ui::dictionaryColors(themed.theme).accent.name();
            QVERIFY(out.contains(accent));
        }
    }

    void escapesXssAndScriptBreakoutPayloads() {
        DatabaseDictionary dict;
        dict.scope = QStringLiteral("XSS");
        DatabaseDictionaryTable t;
        t.name = QStringLiteral("evil</script><img src=x onerror=alert(1)>");
        t.comment = QStringLiteral("<!-- comment --><b>bold</b>");
        TableColumn col;
        col.name = QStringLiteral("c1<script>alert(2)</script>");
        col.type = QStringLiteral("TEXT");
        col.comment = QStringLiteral("</script><svg onload=alert(3)>");
        t.columns.push_back(col);
        dict.tables.push_back(t);

        ui::DictionaryLayout layout;
        const QString html = ui::dictionaryWebHtml(dict, layout, cancellation());
        QVERIFY(!html.contains(QStringLiteral("<img src=x onerror=alert(1)>")));
        QVERIFY(!html.contains(QStringLiteral("<script>alert(2)</script>")));
        QVERIFY(!html.contains(QStringLiteral("<svg onload=alert(3)>")));
        QVERIFY(html.contains(QStringLiteral("&lt;script&gt;")));
        QVERIFY(html.contains(QStringLiteral("\\u003c/script\\u003e")));
    }

    void supportsCancellation() {
        const auto dict = sampleDictionary();
        ui::DictionaryLayout layout;
        auto token = cancellation();
        token->store(true);
        bool threw = false;
        try {
            (void)ui::dictionaryWebHtml(dict, layout, token);
        } catch (const std::exception&) {
            threw = true;
        }
        QVERIFY(threw);
    }

    void inlineJavaScriptPassesSyntaxCheckIfNodeAvailable() {
        const QString node = QStandardPaths::findExecutable(QStringLiteral("node"));
        if (node.isEmpty())
            QSKIP("node not installed");

        const auto dict = sampleDictionary();
        ui::DictionaryLayout layout;
        const QString html = ui::dictionaryWebHtml(dict, layout, cancellation());
        const int idx = html.lastIndexOf(QStringLiteral("<script>"));
        QVERIFY(idx >= 0);
        const int end = html.indexOf(QStringLiteral("</script>"), idx);
        QVERIFY(end > idx);
        const QString js = html.mid(idx + 8, end - idx - 8);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString jsPath = dir.filePath(QStringLiteral("dict.js"));
        QFile f(jsPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(js.toUtf8());
        f.close();

        QProcess proc;
        proc.start(node, QStringList{QStringLiteral("--check"), jsPath});
        QVERIFY(proc.waitForFinished(5000));
        QCOMPARE(proc.exitCode(), 0);
    }
};

QTEST_MAIN(DictionaryWebHtmlTest)
#include "dictionary_web_html_test.moc"
