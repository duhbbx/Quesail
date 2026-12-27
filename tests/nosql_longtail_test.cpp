// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "nosql_specialized_dialogs.hpp"
#include "quesail/nosql_specialized_ops.hpp"
#include "quesail/ui_theme.hpp"
#include "vector_workbench_dialog.hpp"

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTabWidget>
#include <QTreeWidget>
#include <QtTest>

using namespace quesail;

class NoSqlLongTailTest final : public QObject {
    Q_OBJECT

private slots:
    void parseVectorTextVariants();
    void vectorSearchCommandsAllEngines();
    void parseVectorSearchHitsAllEngines();
    void vectorBatchValidationAndUpsertCommands();
    void vectorCollectionIndexSummaries();
    void dynamoDbQueryBuilders();
    void hbaseScanAndVersionsParser();
    void meilisearchSettingsJsonBuilder();
    void timeSeriesParserStatsAndRetention();
    void vectorWorkbenchDialogSmoke();
    void specializedDialogsSmoke();
    void timeSeriesOverlayChartPaintAcrossThemes();
};

void NoSqlLongTailTest::parseVectorTextVariants() {
    QString err;
    const QVector<double> fromJson = parseVectorVectorText(QStringLiteral("[0.1, -0.25, 3]"), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(fromJson.size()), 3);
    QVERIFY(qFuzzyCompare(fromJson.at(0), 0.1));
    QVERIFY(qFuzzyCompare(fromJson.at(1), -0.25));
    QVERIFY(qFuzzyCompare(fromJson.at(2), 3.0));

    const QVector<double> fromCsv = parseVectorVectorText(QStringLiteral("1.5, 2.5; 3.5 4.5"), &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(fromCsv.size()), 4);
    QVERIFY(qFuzzyCompare(fromCsv.at(3), 4.5));

    const QVector<double> empty = parseVectorVectorText(QStringLiteral("   "), &err);
    QVERIFY(err.isEmpty());
    QVERIFY(empty.isEmpty());

    const QVector<double> badJson = parseVectorVectorText(QStringLiteral("[0.1, \"oops\"]"), &err);
    QVERIFY(!err.isEmpty());
    QVERIFY(badJson.isEmpty());

    const QVector<double> badCsv = parseVectorVectorText(QStringLiteral("0.1, nan"), &err);
    QVERIFY(!err.isEmpty());
    QVERIFY(badCsv.isEmpty());
}

void NoSqlLongTailTest::vectorSearchCommandsAllEngines() {
    VectorSearchRequest req;
    req.collection = QStringLiteral("articles");
    req.queryVector = QVector<double>{0.1, 0.2, 0.3, 0.4};
    req.topK = 5;
    req.metric = VectorMetric::Cosine;
    req.payloadFilterJson = QStringLiteral("{\"lang\":\"zh\"}");

    // Qdrant
    {
        const QString cmd = buildVectorSearchCommand(DatabaseKind::Qdrant, req);
        const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("operation")).toString(), QStringLiteral("searchPoints"));
        QCOMPARE(obj.value(QStringLiteral("path")).toString(), QStringLiteral("/collections/articles/points/search"));
        QCOMPARE(obj.value(QStringLiteral("metric")).toString(), QStringLiteral("Cosine"));
        QCOMPARE(obj.value(QStringLiteral("body")).toObject().value(QStringLiteral("limit")).toInt(), 5);
        QVERIFY(obj.value(QStringLiteral("body")).toObject().contains(QStringLiteral("filter")));
    }

    // Milvus
    {
        req.metric = VectorMetric::Dot;
        const QString cmd = buildVectorSearchCommand(DatabaseKind::Milvus, req);
        const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("operation")).toString(), QStringLiteral("search"));
        QCOMPARE(obj.value(QStringLiteral("path")).toString(), QStringLiteral("/v2/vectordb/entities/search"));
        const QJsonObject params = obj.value(QStringLiteral("body")).toObject().value(QStringLiteral("searchParams")).toObject();
        QCOMPARE(params.value(QStringLiteral("metric_type")).toString(), QStringLiteral("IP"));
    }

    // Weaviate (vector + text fallback)
    {
        req.metric = VectorMetric::L2;
        const QString vecCmd = buildVectorSearchCommand(DatabaseKind::Weaviate, req);
        QVERIFY(vecCmd.contains(QStringLiteral("nearVector")));
        QVERIFY(vecCmd.contains(QStringLiteral("l2-squared")));

        VectorSearchRequest textReq;
        textReq.collection = QStringLiteral("Article");
        textReq.queryText = QStringLiteral("semantic database");
        textReq.topK = 3;
        const QString textCmd = buildVectorSearchCommand(DatabaseKind::Weaviate, textReq);
        QVERIFY(textCmd.contains(QStringLiteral("nearText")));
        QVERIFY(textCmd.contains(QStringLiteral("semantic database")));
    }

    // ChromaDB
    {
        const QString cmd = buildVectorSearchCommand(DatabaseKind::ChromaDb, req);
        const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("operation")).toString(), QStringLiteral("query"));
        QCOMPARE(obj.value(QStringLiteral("body")).toObject().value(QStringLiteral("n_results")).toInt(), 5);
        QVERIFY(obj.value(QStringLiteral("body")).toObject().contains(QStringLiteral("query_embeddings")));
    }
}

void NoSqlLongTailTest::parseVectorSearchHitsAllEngines() {
    QString err;

    // Qdrant
    {
        const QByteArray json = R"({"result":[{"id":42,"score":0.9123,"payload":{"title":"alpha"},"vector":[0.1,0.2]}]})";
        const auto hits = parseVectorSearchHits(DatabaseKind::Qdrant, json, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(hits.size()), 1);
        QCOMPARE(hits.at(0).id, QStringLiteral("42"));
        QVERIFY(qAbs(hits.at(0).score - 0.9123) < 1e-4);
        QCOMPARE(hits.at(0).vectorDims, 2);
        QVERIFY(hits.at(0).payloadJson.contains(QStringLiteral("alpha")));
    }

    // Milvus
    {
        const QByteArray json = R"({"data":[{"id":"m1","distance":0.84,"title":"beta"}]})";
        const auto hits = parseVectorSearchHits(DatabaseKind::Milvus, json, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(hits.size()), 1);
        QCOMPARE(hits.at(0).id, QStringLiteral("m1"));
        QVERIFY(qAbs(hits.at(0).score - 0.84) < 1e-4);
    }

    // Weaviate
    {
        const QByteArray json = R"({"data":{"Get":{"Article":[{"title":"gamma","_additional":{"id":"w1","certainty":0.77,"vector":[1,2,3]}}]}}})";
        const auto hits = parseVectorSearchHits(DatabaseKind::Weaviate, json, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(hits.size()), 1);
        QCOMPARE(hits.at(0).id, QStringLiteral("w1"));
        QCOMPARE(hits.at(0).vectorDims, 3);
        QVERIFY(qAbs(hits.at(0).score - 0.77) < 1e-4);
    }

    // ChromaDB
    {
        const QByteArray json = R"({"ids":[["c1","c2"]],"distances":[[0.0,1.0]],"metadatas":[[{"k":"v1"},{"k":"v2"}]],"documents":[["d1","d2"]]})";
        const auto hits = parseVectorSearchHits(DatabaseKind::ChromaDb, json, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(hits.size()), 2);
        QCOMPARE(hits.at(0).id, QStringLiteral("c1"));
        QVERIFY(qAbs(hits.at(0).score - 1.0) < 1e-4);
        QVERIFY(qAbs(hits.at(1).score - 0.5) < 1e-4);
    }

    // Invalid JSON
    const auto bad = parseVectorSearchHits(DatabaseKind::Qdrant, "{bad", &err);
    QVERIFY(!err.isEmpty());
    QVERIFY(bad.isEmpty());
}

void NoSqlLongTailTest::vectorBatchValidationAndUpsertCommands() {
    const QString validPoints = QStringLiteral(
        "[{\"id\":\"1\",\"vector\":[0.1,0.2,0.3],\"payload\":{\"tag\":\"a\"}},"
        " {\"id\":\"2\",\"vector\":[0.4,0.5,0.6],\"payload\":{\"tag\":\"b\"}}]");

    const VectorBatchValidation okCheck = validateVectorPointsJson(validPoints);
    QVERIFY(okCheck.valid);
    QCOMPARE(okCheck.itemCount, 2);
    QCOMPARE(okCheck.vectorDims, 3);
    QVERIFY(okCheck.consistentDims);

    const QString mismatchedPoints = QStringLiteral(
        "[{\"id\":\"1\",\"vector\":[0.1,0.2]},{\"id\":\"2\",\"vector\":[0.1,0.2,0.3]}]");
    const VectorBatchValidation badCheck = validateVectorPointsJson(mismatchedPoints);
    QVERIFY(!badCheck.valid);
    QVERIFY(!badCheck.consistentDims);

    for (DatabaseKind kind : {DatabaseKind::Qdrant, DatabaseKind::Milvus,
                              DatabaseKind::Weaviate, DatabaseKind::ChromaDb}) {
        QString err;
        const QString cmd = buildVectorBatchUpsertCommand(kind, QStringLiteral("docs"), validPoints, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY(!cmd.isEmpty());
        const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
        QCOMPARE(obj.value(QStringLiteral("collection")).toString(), QStringLiteral("docs"));
    }
}

void NoSqlLongTailTest::vectorCollectionIndexSummaries() {
    for (DatabaseKind kind : {DatabaseKind::Qdrant, DatabaseKind::Milvus,
                              DatabaseKind::Weaviate, DatabaseKind::ChromaDb}) {
        const QString summary = buildVectorCollectionIndexSummary(
            kind, QStringLiteral("embeddings"), VectorMetric::Cosine, 768, 32, 200);
        QVERIFY(summary.contains(QStringLiteral("embeddings")));
        QVERIFY(summary.contains(QStringLiteral("768")));
    }
}

void NoSqlLongTailTest::dynamoDbQueryBuilders() {
    DynamoQuerySpec spec;
    spec.table = QStringLiteral("orders");
    spec.indexName = QStringLiteral("gsi_status");
    spec.partitionKey = QStringLiteral("tenant_id");
    spec.partitionValue = QStringLiteral("T#42");
    spec.sortKey = QStringLiteral("created_at");
    spec.sortOp = QStringLiteral("BETWEEN");
    spec.sortValue = QStringLiteral("100");
    spec.sortValueEnd = QStringLiteral("200");
    spec.limit = 25;
    spec.scanForward = false;

    const QString json = buildDynamoQueryJson(spec);
    const QJsonObject obj = QJsonDocument::fromJson(json.toUtf8()).object();
    QCOMPARE(obj.value(QStringLiteral("TableName")).toString(), QStringLiteral("orders"));
    QCOMPARE(obj.value(QStringLiteral("IndexName")).toString(), QStringLiteral("gsi_status"));
    QCOMPARE(obj.value(QStringLiteral("Limit")).toInt(), 25);
    QCOMPARE(obj.value(QStringLiteral("ScanIndexForward")).toBool(), false);
    QVERIFY(obj.value(QStringLiteral("KeyConditionExpression")).toString().contains(QStringLiteral("BETWEEN")));
    QVERIFY(obj.value(QStringLiteral("ExpressionAttributeValues")).toObject().value(QStringLiteral(":sk")).toObject().contains(QStringLiteral("N")));

    const QString pql = buildDynamoPartiQl(spec);
    QVERIFY(pql.contains(QStringLiteral("\"orders\".\"gsi_status\"")));
    QVERIFY(pql.contains(QStringLiteral("BETWEEN '100' AND '200'")));
    QVERIFY(pql.contains(QStringLiteral("ORDER BY \"created_at\" DESC")));

    spec.sortOp = QStringLiteral("BEGINS_WITH");
    QVERIFY(buildDynamoQueryJson(spec).contains(QStringLiteral("begins_with(#sk, :sk)")));
    QVERIFY(buildDynamoPartiQl(spec).contains(QStringLiteral("begins_with(\"created_at\"")));
}

void NoSqlLongTailTest::hbaseScanAndVersionsParser() {
    HBaseScanSpec spec;
    spec.table = QStringLiteral("ns:metrics");
    spec.rowPrefix = QStringLiteral("host01#");
    spec.columnFamily = QStringLiteral("cf");
    spec.maxVersions = 5;
    spec.limit = 200;

    const QString cmd = buildHBaseScanCommand(spec);
    const QJsonObject obj = QJsonDocument::fromJson(cmd.toUtf8()).object();
    QCOMPARE(obj.value(QStringLiteral("operation")).toString(), QStringLiteral("scan"));
    QCOMPARE(obj.value(QStringLiteral("table")).toString(), QStringLiteral("ns:metrics"));
    QCOMPARE(obj.value(QStringLiteral("maxVersions")).toInt(), 5);

    const QByteArray versionsJson = R"({
        "rows": [
            {
                "rowKey": "r1",
                "cells": [
                    {"column": "cf:val", "timestamp": 1000, "value": "old"},
                    {"column": "cf:val", "timestamp": 3000, "value": "newest"},
                    {"column": "cf:val", "timestamp": 2000, "value": "mid"}
                ]
            }
        ]
    })";
    QString err;
    const auto cells = parseHBaseVersionsJson(versionsJson, &err);
    QVERIFY(err.isEmpty());
    QCOMPARE(int(cells.size()), 3);
    // Sorted by timestamp descending within same row/cf/qualifier.
    QCOMPARE(cells.at(0).timestamp, 3000LL);
    QCOMPARE(cells.at(0).value, QStringLiteral("newest"));
    QCOMPARE(cells.at(1).timestamp, 2000LL);
    QCOMPARE(cells.at(2).timestamp, 1000LL);
}

void NoSqlLongTailTest::meilisearchSettingsJsonBuilder() {
    QString err;
    const QString json = buildMeilisearchSettingsJson(
        QStringList{QStringLiteral("words"), QStringLiteral("typo")},
        QStringLiteral("{\"js\": [\"javascript\"]}"),
        QStringList{QStringLiteral("category")},
        QStringList{QStringLiteral("title"), QStringLiteral("body")},
        QStringList{QStringLiteral("price")},
        &err);
    QVERIFY(err.isEmpty());
    const QJsonObject obj = QJsonDocument::fromJson(json.toUtf8()).object();
    QCOMPARE(int(obj.value(QStringLiteral("rankingRules")).toArray().size()), 2);
    QCOMPARE(int(obj.value(QStringLiteral("searchableAttributes")).toArray().size()), 2);
    QVERIFY(obj.value(QStringLiteral("synonyms")).toObject().contains(QStringLiteral("js")));

    const QString invalid = buildMeilisearchSettingsJson(
        QStringList{QStringLiteral("words")},
        QStringLiteral("{not-json"),
        QStringList(),
        QStringList(),
        QStringList(),
        &err);
    QVERIFY(invalid.isEmpty());
    QVERIFY(!err.isEmpty());
}

void NoSqlLongTailTest::timeSeriesParserStatsAndRetention() {
    const QVector<QString> cols{QStringLiteral("ts"), QStringLiteral("host"), QStringLiteral("cpu"), QStringLiteral("mem")};
    const QVector<QVector<QString>> rows{
        {QStringLiteral("2026-01-01T00:00:00Z"), QStringLiteral("a"), QStringLiteral("10"), QStringLiteral("50")},
        {QStringLiteral("2026-01-01T00:01:00Z"), QStringLiteral("a"), QStringLiteral("30"), QStringLiteral("70")},
        {QStringLiteral("2026-01-01T00:02:00Z"), QStringLiteral("a"), QStringLiteral("20"), QStringLiteral("60")}
    };

    const auto series = parseTimeSeriesMultiResult(cols, rows);
    QCOMPARE(int(series.size()), 2);
    const TsSeriesStats cpuStats = computeSeriesStats(series.at(0));
    QVERIFY(cpuStats.valid);
    QCOMPARE(cpuStats.count, 3);
    QVERIFY(qFuzzyCompare(cpuStats.minValue, 10.0));
    QVERIFY(qFuzzyCompare(cpuStats.maxValue, 30.0));
    QVERIFY(qFuzzyCompare(cpuStats.avgValue, 20.0));
    QVERIFY(qFuzzyCompare(cpuStats.lastValue, 20.0));

    QVERIFY(buildRetentionPolicySql(DatabaseKind::InfluxDb, QStringLiteral("telegraf"), 14).contains(QStringLiteral("14d")));
    QVERIFY(buildRetentionPolicySql(DatabaseKind::Tdengine, QStringLiteral("iot_db"), 30).contains(QStringLiteral("KEEP 30d")));
    QVERIFY(buildRetentionPolicySql(DatabaseKind::TimescaleDb, QStringLiteral("metrics"), 90).contains(QStringLiteral("add_retention_policy")));
    QVERIFY(buildRetentionPolicySql(DatabaseKind::QuestDb, QStringLiteral("trades"), 7).contains(QStringLiteral("SET TTL 7 DAYS")));
    QVERIFY(buildRetentionPolicySql(DatabaseKind::IoTDb, QStringLiteral("root.sg"), 10).contains(QStringLiteral("SET TTL TO root.sg")));
    QVERIFY(buildRetentionPolicySql(DatabaseKind::VictoriaMetrics, QStringLiteral("default"), 60).contains(QStringLiteral("-retentionPeriod=60d")));
}

void NoSqlLongTailTest::vectorWorkbenchDialogSmoke() {
    VectorWorkbenchDialog dlg(DatabaseKind::Qdrant, QStringLiteral("docs"));
    QCOMPARE(dlg.tabWidget()->count(), 3);
    QVERIFY(dlg.searchCommandPreview().contains(QStringLiteral("searchPoints")));
    QVERIFY(dlg.upsertCommandPreview().contains(QStringLiteral("upsertPoints")));
    QVERIFY(dlg.indexSummaryPreview().contains(QStringLiteral("Qdrant")));

    QString err;
    QVERIFY(dlg.setSearchResponseJson(
        R"({"result":[{"id":"p1","score":0.88,"payload":{"title":"hit1"}}]})", &err));
    QVERIFY(err.isEmpty());
    QCOMPARE(dlg.hitsTable()->rowCount(), 1);
    QCOMPARE(dlg.hitsTable()->item(0, 1)->text(), QStringLiteral("p1"));
}

void NoSqlLongTailTest::specializedDialogsSmoke() {
    DynamoDbQueryDialog dynDlg(QStringLiteral("orders"));
    QSignalSpy dynSpy(&dynDlg, &DynamoDbQueryDialog::executeCommandRequested);
    dynDlg.setTableAndKeys(QStringLiteral("users"), QStringLiteral("uid"), QStringLiteral("ts"));
    QVERIFY(dynDlg.awsJsonPreview().contains(QStringLiteral("users")));
    QVERIFY(dynDlg.partiQlPreview().contains(QStringLiteral("users")));
    QCOMPARE(dynSpy.count(), 0);

    HBaseScannerDialog hbDlg(QStringLiteral("default:logs"));
    QString err;
    QVERIFY(hbDlg.loadVersionsJson(
        R"([{"rowKey":"k1","columnFamily":"cf","qualifier":"a","timestamp":10,"value":"v1"}])", &err));
    QVERIFY(err.isEmpty());
    QCOMPARE(hbDlg.versionTree()->topLevelItemCount(), 1);

    MeilisearchTuningDialog meiliDlg(QStringLiteral("products"));
    QVERIFY(meiliDlg.isValidSynonyms());
    QVERIFY(meiliDlg.settingsJsonPreview().contains(QStringLiteral("rankingRules")));
}

void NoSqlLongTailTest::timeSeriesOverlayChartPaintAcrossThemes() {
    TimeSeriesOverlayDialog dlg(DatabaseKind::Tdengine, QStringLiteral("telemetry"));
    const QVector<QString> cols{QStringLiteral("ts"), QStringLiteral("temp"), QStringLiteral("humidity")};
    const QVector<QVector<QString>> rows{
        {QStringLiteral("1735689600000"), QStringLiteral("22.5"), QStringLiteral("45.0")},
        {QStringLiteral("1735689900000"), QStringLiteral("24.0"), QStringLiteral("48.5")},
        {QStringLiteral("1735690200000"), QStringLiteral("23.2"), QStringLiteral("46.0")}
    };
    dlg.loadFromTable(cols, rows);
    QCOMPARE(dlg.statsTable()->rowCount(), 2);
    QVERIFY(dlg.retentionSqlPreview().contains(QStringLiteral("KEEP")));

    auto *chart = dlg.chartWidget();
    QVERIFY(chart != nullptr);
    chart->resize(640, 320);

    const QString prevTheme = quesail::currentThemeId();
    for (const QString &themeId : QStringList{QStringLiteral("light"), QStringLiteral("dark")}) {
        quesail::setCurrentThemeId(themeId);
        chart->refreshTheme();
        QImage img(chart->size(), QImage::Format_ARGB32);
        chart->render(&img);
        QVERIFY(!img.isNull());
    }

    chart->setSeriesVisible(0, false);
    QVERIFY(!chart->isSeriesVisible(0));
    QImage toggled(chart->size(), QImage::Format_ARGB32);
    chart->render(&toggled);
    QVERIFY(!toggled.isNull());

    quesail::setCurrentThemeId(prevTheme);
}

QTEST_MAIN(NoSqlLongTailTest)
#include "nosql_longtail_test.moc"
