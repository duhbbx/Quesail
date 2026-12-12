#include "quesail/ai_rag_advisor.hpp"
#include "quesail/mq_ssh_advanced.hpp"

#include <QElapsedTimer>
#include <QTest>

using namespace quesail;

namespace {

bool hasSuggestionTitleContaining(const QVector<SlowSqlSuggestion> &list, const QString &needle) {
    for (const SlowSqlSuggestion &s : list) {
        if (s.title.contains(needle, Qt::CaseInsensitive) ||
            s.rationale.contains(needle, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

} // namespace

class AiRagMqSshTest final : public QObject {
    Q_OBJECT

private slots:
    void schemaRagScaleAndRanking() {
        SchemaRagIndex index;

        for (int i = 0; i < 1198; ++i) {
            SchemaRagEntry entry;
            entry.schema = QStringLiteral("archive");
            entry.tableName = QStringLiteral("metric_bucket_%1").arg(i, 4, 10, QLatin1Char('0'));
            entry.qualifiedName = entry.schema + QLatin1Char('.') + entry.tableName;
            entry.comment = QStringLiteral("合成时序指标分桶记录");
            entry.columns = {QStringLiteral("id"), QStringLiteral("bucket_ts"), QStringLiteral("sample_value")};
            index.addTable(entry);
        }

        // Targeted entry via addTable
        {
            SchemaRagEntry payments;
            payments.schema = QStringLiteral("sales");
            payments.tableName = QStringLiteral("order_payments");
            payments.qualifiedName = QStringLiteral("sales.order_payments");
            payments.comment = QStringLiteral("订单支付流水与退款记录表");
            payments.columns = {
                QStringLiteral("payment_id"),
                QStringLiteral("order_id"),
                QStringLiteral("payment_amount"),
                QStringLiteral("refund_status"),
                QStringLiteral("paid_at")
            };
            payments.foreignKeyTargets = {QStringLiteral("sales.orders")};
            index.addTable(payments);
        }

        // Targeted entry via addTableDefinition (tests camelCase + FK extraction)
        {
            TableDefinition def;
            def.node.schema = QStringLiteral("crm");
            def.node.name = QStringLiteral("customerInvoiceLedger");
            def.comment = QStringLiteral("客户发票台账");

            TableColumn c1;
            c1.name = QStringLiteral("invoiceId");
            TableColumn c2;
            c2.name = QStringLiteral("billingCycleCode");
            def.columns = {c1, c2};

            TableObject fk;
            fk.kind = TableObjectKind::ForeignKey;
            fk.referenceSchema = QStringLiteral("crm");
            fk.referenceTable = QStringLiteral("customers");
            def.objects.append(fk);

            index.addTableDefinition(def);
        }

        QCOMPARE(index.size(), qsizetype(1200));

        QElapsedTimer timer;
        timer.start();
        const QVector<SchemaRagHit> hits = index.search(QStringLiteral("订单支付退款 order payment"), 8);
        const qint64 elapsedMs = timer.elapsed();

        QVERIFY2(elapsedMs < 50, qPrintable(QStringLiteral("RAG search took %1 ms").arg(elapsedMs)));
        QVERIFY(!hits.isEmpty());
        QCOMPARE(hits.first().entry.qualifiedName, QStringLiteral("sales.order_payments"));
        QVERIFY(hits.first().score > 0.0);

        const QVector<SchemaRagHit> camelHits = index.search(QStringLiteral("invoice billing cycle"), 5);
        QVERIFY(!camelHits.isEmpty());
        QCOMPARE(camelHits.first().entry.qualifiedName, QStringLiteral("crm.customerInvoiceLedger"));

        const QString formatted = formatRagContextForPrompt(hits, 120);
        QVERIFY(!formatted.isEmpty());
        QVERIFY(formatted.size() <= 120);
    }

    void slowSqlAdvisorDetectsAntiPatterns() {
        const QString sql = QStringLiteral(
            "SELECT * FROM orders "
            "WHERE DATE(created_at) = '2026-01-15' "
            "AND customer_note LIKE '%urgent%' "
            "OR status = 'pending' "
            "ORDER BY total_amount DESC");
        const QString explain = QStringLiteral(
            "Seq Scan on orders (cost=0.00..45210.00 rows=120000 width=128)\n"
            "  Using filesort");

        const QVector<SlowSqlSuggestion> suggestions =
            analyzeSlowSql(sql, explain, 1850, DatabaseKind::PostgreSQL);

        QVERIFY(suggestions.size() >= 5);
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("SELECT *")));
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("Seq Scan")));
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("LIKE")));
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("LIMIT")));
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("filesort")));
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("函数")));
        QVERIFY(hasSuggestionTitleContaining(suggestions, QStringLiteral("OR")));

        for (const SlowSqlSuggestion &s : suggestions) {
            QVERIFY(!s.severity.isEmpty());
            QVERIFY(!s.title.isEmpty());
            QVERIFY(!s.rationale.isEmpty());
            QVERIFY(!s.recommendedSql.isEmpty());
        }

        // Also verify MySQL ALL scan detection
        const auto mysqlPlan = analyzeSlowSql(
            QStringLiteral("SELECT id FROM orders WHERE code = 'A' LIMIT 10"),
            QStringLiteral("| 1 | SIMPLE | orders | ALL | NULL | NULL | NULL | NULL | 900000 | Using where |"),
            900,
            DatabaseKind::MySQL);
        QVERIFY(hasSuggestionTitleContaining(mysqlPlan, QStringLiteral("Seq Scan")));
    }

    void nlToChartSpecInference() {
        const QStringList cols = {
            QStringLiteral("id"),
            QStringLiteral("order_date"),
            QStringLiteral("region"),
            QStringLiteral("revenue")
        };
        const QVector<QVector<QVariant>> rows = {
            {1, QStringLiteral("2026-01-01"), QStringLiteral("East"), 1200.5},
            {2, QStringLiteral("2026-01-02"), QStringLiteral("West"), 980.0},
            {3, QStringLiteral("2026-01-03"), QStringLiteral("North"), 1540.25},
        };

        const ChartSpec lineSpec = inferChartSpecFromPrompt(
            QStringLiteral("展示每日销售额趋势折线图"), cols, rows);
        QCOMPARE(lineSpec.kind, ChartKind::Line);
        QCOMPARE(lineSpec.xColumn, 1); // order_date
        QCOMPARE(lineSpec.yColumn, 3); // revenue (not id!)

        const ChartSpec pieSpec = inferChartSpecFromPrompt(
            QStringLiteral("按 region 统计销售额占比饼图"), cols, rows);
        QCOMPARE(pieSpec.kind, ChartKind::Pie);
        QCOMPARE(pieSpec.xColumn, 2); // region
        QCOMPARE(pieSpec.yColumn, 3); // revenue

        const ChartSpec areaSpec = inferChartSpecFromPrompt(
            QStringLiteral("每日收入面积图"), cols, rows);
        QCOMPARE(areaSpec.kind, ChartKind::Area);
        QCOMPARE(areaSpec.xColumn, 1);
        QCOMPARE(areaSpec.yColumn, 3);

        const ChartSpec scatterSpec = inferChartSpecFromPrompt(
            QStringLiteral("相关性散点图"),
            {QStringLiteral("latency_ms"), QStringLiteral("throughput")},
            {{12.5, 400}, {24.0, 280}});
        QCOMPARE(scatterSpec.kind, ChartKind::Scatter);
        QCOMPARE(scatterSpec.aggregation, ChartAggregation::Raw);
        QCOMPARE(scatterSpec.xColumn, 0);
        QCOMPARE(scatterSpec.yColumn, 1);

        const ChartSpec barSpec = inferChartSpecFromPrompt(
            QStringLiteral("各地区平均销售额对比"), cols, rows);
        QCOMPARE(barSpec.kind, ChartKind::Bar);
        QCOMPARE(barSpec.aggregation, ChartAggregation::Avg);
        QCOMPARE(barSpec.xColumn, 2);
        QCOMPARE(barSpec.yColumn, 3);
    }

    void protobufWireDecoderAndErrors() {
        // Field 1: varint 42 (08 2a)
        // Field 2: string "quesail" (12 07 71 75 65 73 61 69 6c)
        // Field 3: nested message { field 1 = varint 7 (08 07), field 2 = "ok" (12 02 6f 6b) }
        const QByteArray wire = QByteArray::fromHex("082a12077175657361696c1a06080712026f6b");
        QString err;
        const QVector<ProtobufFieldNode> nodes = decodeProtobufWire(wire, 4, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(nodes.size(), 3);

        QCOMPARE(nodes[0].fieldNumber, 1);
        QCOMPARE(nodes[0].wireType, 0);
        QCOMPARE(nodes[0].decodedPreview, QStringLiteral("42"));

        QCOMPARE(nodes[1].fieldNumber, 2);
        QCOMPARE(nodes[1].wireType, 2);
        QCOMPARE(nodes[1].decodedPreview, QStringLiteral("quesail"));

        QCOMPARE(nodes[2].fieldNumber, 3);
        QCOMPARE(nodes[2].wireType, 2);
        QCOMPARE(nodes[2].children.size(), 2);
        QCOMPARE(nodes[2].children[0].fieldNumber, 1);
        QCOMPARE(nodes[2].children[0].decodedPreview, QStringLiteral("7"));
        QCOMPARE(nodes[2].children[1].fieldNumber, 2);
        QCOMPARE(nodes[2].children[1].decodedPreview, QStringLiteral("ok"));

        const QString formatted = formatProtobufTree(nodes);
        QVERIFY(formatted.contains(QStringLiteral("#1 [varint]: 42")));
        QVERIFY(formatted.contains(QStringLiteral("#2 [length-delimited]: quesail")));
        QVERIFY(formatted.contains(QStringLiteral("  #2 [length-delimited]: ok")));

        // Malformed: truncated varint
        {
            QString badErr;
            const auto bad = decodeProtobufWire(QByteArray::fromHex("0880"), 4, &badErr);
            QVERIFY(bad.isEmpty());
            QVERIFY(!badErr.isEmpty());
        }

        // Malformed: 10+ byte varint overflow
        {
            QString overflowErr;
            const auto bad = decodeProtobufWire(QByteArray::fromHex("088080808080808080808001"), 4, &overflowErr);
            QVERIFY(bad.isEmpty());
            QVERIFY(!overflowErr.isEmpty());
        }

        // Malformed: truncated length-delimited field
        {
            QString truncErr;
            const auto bad = decodeProtobufWire(QByteArray::fromHex("120a6162"), 4, &truncErr);
            QVERIFY(bad.isEmpty());
            QVERIFY(!truncErr.isEmpty());
        }
    }

    void mqSafeResetCommandValidation() {
        QString warning;
        const QString kafkaCmd = buildMqSafeResetCommand(
            MqBrokerKind::Kafka,
            QStringLiteral("orders.events"),
            QStringLiteral("billing-consumer"),
            QStringLiteral("earliest"),
            &warning);
        QVERIFY(kafkaCmd.contains(QStringLiteral("kafka-consumer-groups.sh")));
        QVERIFY(kafkaCmd.contains(QStringLiteral("--to-earliest")));
        QVERIFY(kafkaCmd.contains(QStringLiteral("--dry-run")));
        QVERIFY(!warning.isEmpty());

        const QString rocketCmd = buildMqSafeResetCommand(
            MqBrokerKind::RocketMq,
            QStringLiteral("TOPIC_ORDER"),
            QStringLiteral("GID_ORDER"),
            QStringLiteral("1735689600000"),
            &warning);
        QVERIFY(rocketCmd.contains(QStringLiteral("mqadmin resetOffsetByTime")));

        const QString pulsarCmd = buildMqSafeResetCommand(
            MqBrokerKind::Pulsar,
            QStringLiteral("persistent://public/default/orders"),
            QStringLiteral("sub-worker"),
            QStringLiteral("2026-01-01T00:00:00Z"),
            &warning);
        QVERIFY(pulsarCmd.contains(QStringLiteral("pulsar-admin topics reset-cursor")));

        // Shell metacharacter injection rejection
        for (const QString &badTopic : {
                 QStringLiteral("orders; rm -rf /"),
                 QStringLiteral("orders|cat /etc/passwd"),
                 QStringLiteral("$(whoami)"),
                 QStringLiteral("`id`"),
                 QStringLiteral("--help")}) {
            QString rejectWarn;
            const QString rejected = buildMqSafeResetCommand(
                MqBrokerKind::Kafka, badTopic, QStringLiteral("grp"), QStringLiteral("latest"), &rejectWarn);
            QVERIFY(rejected.isEmpty());
            QVERIFY(!rejectWarn.isEmpty());
        }
    }

    void sshCommandPaletteAndTransferPlan() {
        const QVector<SshCommandPreset> presets = builtinSshCommandPalette();
        QVERIFY(presets.size() >= 12);
        for (const SshCommandPreset &p : presets) {
            QVERIFY(!p.category.isEmpty());
            QVERIFY(!p.name.isEmpty());
            QVERIFY(!p.command.isEmpty());
            QVERIFY(!p.description.isEmpty());
        }

        const QStringList plan = buildServerTransferPlan(
            QStringLiteral("ops@10.0.1.10"),
            QStringLiteral("/var/backups/dump.sql.zst"),
            QStringLiteral("ops@10.0.1.20"),
            QStringLiteral("/data/restore/"),
            2222);
        QCOMPARE(plan, (QStringList{
            QStringLiteral("scp"),
            QStringLiteral("-3"),
            QStringLiteral("-P"),
            QStringLiteral("2222"),
            QStringLiteral("ops@10.0.1.10:/var/backups/dump.sql.zst"),
            QStringLiteral("ops@10.0.1.20:/data/restore/")
        }));

        // Reject shell injection, option injection, and invalid ports
        QVERIFY(buildServerTransferPlan(
            QStringLiteral("ops@host;id"), QStringLiteral("/a"),
            QStringLiteral("ops@dst"), QStringLiteral("/b"), 22).isEmpty());
        QVERIFY(buildServerTransferPlan(
            QStringLiteral("-oProxyCommand=evil"), QStringLiteral("/a"),
            QStringLiteral("ops@dst"), QStringLiteral("/b"), 22).isEmpty());
        QVERIFY(buildServerTransferPlan(
            QStringLiteral("ops@src"), QStringLiteral("/a && rm -rf /"),
            QStringLiteral("ops@dst"), QStringLiteral("/b"), 22).isEmpty());
        QVERIFY(buildServerTransferPlan(
            QStringLiteral("ops@src"), QStringLiteral("/a"),
            QStringLiteral("ops@dst"), QStringLiteral("/b"), 0).isEmpty());
        QVERIFY(buildServerTransferPlan(
            QStringLiteral("ops@src"), QStringLiteral("/a"),
            QStringLiteral("ops@dst"), QStringLiteral("/b"), 70000).isEmpty());
    }
};

QTEST_GUILESS_MAIN(AiRagMqSshTest)
#include "ai_rag_mq_ssh_test.moc"
