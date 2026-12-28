// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/result_profiler.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

using namespace quesail;

class ResultProfilerTest final : public QObject {
    Q_OBJECT
private slots:
    void clientProfilingCompletenessNumericAndStrings();
    void cancellationStopsEarly();
    void exportsAndAiPrompt();
    void serverSqlGenerationDialectsAndSafety();
    void serverBatchMergeAndTopN();
    void profileDiffDetectsDrift();
};

void ResultProfilerTest::clientProfilingCompletenessNumericAndStrings() {
    QueryResult res;
    res.title = QStringLiteral("orders");
    res.columns = QStringList{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("email"), QStringLiteral("status"), QStringLiteral("empty_col"), QStringLiteral("created_at")};
    res.columnTypes = QStringList{QStringLiteral("bigint"), QStringLiteral("decimal"), QStringLiteral("varchar"), QStringLiteral("varchar"), QStringLiteral("varchar"), QStringLiteral("datetime")};

    for (int i = 1; i <= 20; ++i) {
        const QVariant amount = (i == 20) ? QVariant(10000.0) : (i == 1 ? QVariant(0.0) : QVariant(double(i * 10)));
        const QVariant email = (i % 5 == 0) ? QVariant()
            : (i == 2 ? QVariant(QStringLiteral("")) : (i == 3 ? QVariant(QStringLiteral("   ")) : QVariant(QStringLiteral("user%1@example.com").arg(i))));
        const QVariant status = (i % 2 == 0) ? QVariant(QStringLiteral("paid")) : QVariant(QStringLiteral("pending"));
        const QVariant ts = QVariant(QStringLiteral("2026-01-%1 10:00:00").arg(i, 2, 10, QLatin1Char('0')));
        res.rows.push_back({i, amount, email, status, QVariant(), ts});
    }

    const auto rep = computeDatasetProfile(res);
    QVERIFY(!rep.cancelled);
    QCOMPARE(rep.totalRows, 20LL);
    QCOMPARE(rep.columnCount, 6);
    QCOMPARE(int(rep.columns.size()), 6);

    // id: primary key candidate
    const auto &idCol = rep.columns.at(0);
    QCOMPARE(idCol.nullCount, 0LL);
    QCOMPARE(idCol.distinctCount, 20LL);
    QCOMPARE(idCol.inferredKind, ColumnProfileKind::Numeric);

    // amount: zero count, quantiles, outlier detection (10000 is outlier)
    const auto &amt = rep.columns.at(1);
    QVERIFY(amt.hasNumeric);
    QVERIFY(amt.hasQuantiles);
    QCOMPARE(amt.zeroCount, 1LL);
    QCOMPARE(amt.highOutlierCount, 1LL);
    QVERIFY(!amt.histogram.isEmpty());
    QVERIFY(amt.hasQualityWarning);

    // email: NULL + empty string + whitespace + email semantic pattern
    const auto &em = rep.columns.at(2);
    QCOMPARE(em.nullCount, 4LL);
    QCOMPARE(em.emptyStringCount, 1LL);
    QCOMPARE(em.whitespaceOnlyCount, 1LL);
    QVERIFY(!em.semanticPatterns.isEmpty());
    QCOMPARE(em.semanticPatterns.first().patternKey, QStringLiteral("email"));
    bool foundMix = false;
    for (const auto &f : em.qualityFlags)
        if (f.code == QStringLiteral("empty_null_mix")) foundMix = true;
    QVERIFY(foundMix);

    // status: 2 distinct values
    const auto &st = rep.columns.at(3);
    QCOMPARE(st.distinctCount, 2LL);
    QCOMPARE(int(st.topValues.size()), 2);

    // empty_col: all NULL critical flag
    const auto &ec = rep.columns.at(4);
    QCOMPARE(ec.inferredKind, ColumnProfileKind::AllNull);
    QCOMPARE(ec.maxSeverity, ProfileQualitySeverity::Critical);

    // created_at: temporal range & buckets
    const auto &tc = rep.columns.at(5);
    QVERIFY(tc.hasTemporal);
    QVERIFY(!tc.temporalBuckets.isEmpty());
    QVERIFY(!tc.temporalSpanText.isEmpty());
}

void ResultProfilerTest::cancellationStopsEarly() {
    QueryResult res;
    res.columns = QStringList{QStringLiteral("a"), QStringLiteral("b")};
    for (int i = 0; i < 100; ++i)
        res.rows.push_back({i, QStringLiteral("v%1").arg(i)});
    auto cancel = std::make_shared<std::atomic<bool>>(true);
    const auto rep = computeDatasetProfile(res, {}, cancel);
    QVERIFY(rep.cancelled);
}

void ResultProfilerTest::exportsAndAiPrompt() {
    QueryResult res;
    res.title = QStringLiteral("users");
    res.columns = QStringList{QStringLiteral("id"), QStringLiteral("score")};
    for (int i = 0; i < 10; ++i)
        res.rows.push_back({i, i * 10});
    const auto rep = computeDatasetProfile(res);

    const QString md = exportDatasetProfileMarkdown(rep);
    QVERIFY(md.contains(QStringLiteral("# users")));
    QVERIFY(md.contains(QStringLiteral("score")));

    const QString csv = exportDatasetProfileCsv(rep);
    QVERIFY(csv.startsWith(QStringLiteral("index,column,")));
    QVERIFY(csv.contains(QStringLiteral("score")));

    const QString json = exportDatasetProfileJson(rep);
    QJsonParseError err{};
    const auto doc = QJsonDocument::fromJson(json.toUtf8(), &err);
    QCOMPARE(err.error, QJsonParseError::NoError);
    QCOMPARE(doc.object().value(QStringLiteral("columnCount")).toInt(), 2);

    const QString prompt = buildDatasetProfileAiPrompt(rep, QStringLiteral("public.users"));
    QVERIFY(prompt.contains(QStringLiteral("public.users")));
    QVERIFY(prompt.contains(QStringLiteral("score")));
}

void ResultProfilerTest::serverSqlGenerationDialectsAndSafety() {
    QVERIFY(supportsServerSideDatasetProfiling(DatabaseKind::MySQL));
    QVERIFY(supportsServerSideDatasetProfiling(DatabaseKind::PostgreSQL));
    QVERIFY(supportsServerSideDatasetProfiling(DatabaseKind::Oracle));
    QVERIFY(supportsServerSideDatasetProfiling(DatabaseKind::SQLServer));
    QVERIFY(supportsServerSideDatasetProfiling(DatabaseKind::SQLite));
    QVERIFY(!supportsServerSideDatasetProfiling(DatabaseKind::Redis));
    QVERIFY(!supportsServerSideDatasetProfiling(DatabaseKind::MongoDb));
    QVERIFY(!supportsServerSideDatasetProfiling(DatabaseKind::AmazonS3));

    QString sanitized;
    QVERIFY(isSafeReadOnlySelectForProfiling(QStringLiteral("SELECT id, name FROM users LIMIT 100;"), &sanitized));
    QVERIFY(!sanitized.endsWith(QLatin1Char(';')));
    QVERIFY(!isSafeReadOnlySelectForProfiling(QStringLiteral("DELETE FROM users")));
    QVERIFY(!isSafeReadOnlySelectForProfiling(QStringLiteral("SELECT 1; DROP TABLE users")));
    QVERIFY(isSafeReadOnlySelectForProfiling(QStringLiteral("WITH cte AS (SELECT 1 AS a) SELECT * FROM cte")));

    ServerProfileTarget t;
    t.driver = DatabaseKind::PostgreSQL;
    t.schema = QStringLiteral("public");
    t.tableName = QStringLiteral("orders");
    t.whereClause = QStringLiteral("status = 'paid'");
    t.columns = QStringList{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("note")};
    t.columnTypes = QStringList{QStringLiteral("bigint"), QStringLiteral("numeric"), QStringLiteral("text")};

    const auto pgPlan = buildServerProfilePlan(t, 2);
    QVERIFY(pgPlan.supported);
    QCOMPARE(int(pgPlan.batches.size()), 2);
    QVERIFY(pgPlan.batches.first().sql.contains(QStringLiteral("COUNT(DISTINCT")));
    QVERIFY(pgPlan.batches.first().sql.contains(QStringLiteral("WHERE status = 'paid'")));
    QVERIFY(pgPlan.batches.at(1).sql.contains(QStringLiteral("LENGTH(")));

    // SQL Server Top-N uses TOP N and LEN()
    t.driver = DatabaseKind::SQLServer;
    const auto ssTop = buildServerColumnTopValuesSql(t, 2, 15);
    QVERIFY(ssTop.contains(QStringLiteral("SELECT TOP 15")));
    const auto ssPlan = buildServerProfilePlan(t, 10);
    QVERIFY(ssPlan.batches.first().sql.contains(QStringLiteral("LEN(")));

    // Oracle Top-N uses FETCH FIRST ... ROWS ONLY and omits '' check
    t.driver = DatabaseKind::Oracle;
    const auto oraTop = buildServerColumnTopValuesSql(t, 2, 10);
    QVERIFY(oraTop.contains(QStringLiteral("FETCH FIRST 10 ROWS ONLY")));
    const auto oraPlan = buildServerProfilePlan(t, 10);
    QVERIFY(!oraPlan.batches.first().sql.contains(QStringLiteral("= ''")));

    // Derived subquery mode
    ServerProfileTarget qTarget;
    qTarget.driver = DatabaseKind::MySQL;
    qTarget.sourceSelectSql = QStringLiteral("SELECT id, name FROM t1");
    qTarget.columns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
    qTarget.columnTypes = QStringList{QStringLiteral("int"), QStringLiteral("varchar")};
    const auto qPlan = buildServerProfilePlan(qTarget, 10);
    QVERIFY(qPlan.supported);
    QVERIFY(qPlan.isDerivedSubquery);
    QVERIFY(qPlan.batches.first().sql.contains(QStringLiteral("FROM (SELECT id, name FROM t1)")));
}

void ResultProfilerTest::serverBatchMergeAndTopN() {
    ServerProfileTarget t;
    t.driver = DatabaseKind::SQLite;
    t.tableName = QStringLiteral("items");
    t.columns = QStringList{QStringLiteral("price"), QStringLiteral("label")};
    t.columnTypes = QStringList{QStringLiteral("double"), QStringLiteral("text")};

    const auto plan = buildServerProfilePlan(t, 10);
    QCOMPARE(int(plan.batches.size()), 1);

    DatasetProfileReport rep;
    rep.columnCount = 2;
    for (int i = 0; i < 2; ++i) {
        ColumnProfile c;
        c.columnIndex = i;
        c.columnName = t.columns.at(i);
        rep.columns.push_back(c);
    }

    QueryResult batchRes;
    // total, price(nn, dist, zero, neg, min, max, avg), label(nn, dist, emp, minl, maxl, min, max)
    batchRes.rows.push_back({100, 90, 50, 5, 2, -10.0, 999.0, 42.5, 80, 10, 4, 1, 20, QStringLiteral("a"), QStringLiteral("zzz")});
    mergeServerProfileBatchResult(rep, plan.batches.first(), batchRes);

    QVERIFY(rep.serverExact);
    QCOMPARE(rep.totalRows, 100LL);
    QCOMPARE(rep.columns.at(0).nonNullCount, 90LL);
    QCOMPARE(rep.columns.at(0).nullCount, 10LL);
    QCOMPARE(rep.columns.at(0).zeroCount, 5LL);
    QCOMPARE(rep.columns.at(0).negativeCount, 2LL);
    QCOMPARE(rep.columns.at(0).mean, 42.5);
    QCOMPARE(rep.columns.at(1).emptyStringCount, 4LL);
    QCOMPARE(rep.columns.at(1).minLength, 1);
    QCOMPARE(rep.columns.at(1).maxLength, 20);

    QueryResult topRes;
    topRes.rows.push_back({QStringLiteral("ok"), 70});
    topRes.rows.push_back({QVariant(), 30});
    const auto tops = parseServerColumnTopValuesResult(topRes, 100);
    QCOMPARE(int(tops.size()), 2);
    QVERIFY(tops.at(1).isNull);
    QCOMPARE(tops.at(0).percent, 70.0);
}

void ResultProfilerTest::profileDiffDetectsDrift() {
    QueryResult left;
    left.title = QStringLiteral("before");
    left.columns = QStringList{QStringLiteral("id"), QStringLiteral("score"), QStringLiteral("old_only")};
    for (int i = 0; i < 10; ++i)
        left.rows.push_back({i, 10.0, QStringLiteral("x")});

    QueryResult right;
    right.title = QStringLiteral("after");
    right.columns = QStringList{QStringLiteral("id"), QStringLiteral("score"), QStringLiteral("new_only")};
    for (int i = 0; i < 10; ++i)
        right.rows.push_back({i, (i < 5) ? QVariant() : QVariant(100.0), QStringLiteral("y")});

    const auto lp = computeDatasetProfile(left);
    const auto rp = computeDatasetProfile(right);
    const auto diff = compareDatasetProfiles(lp, rp);

    QCOMPARE(diff.addedCount, 1);
    QCOMPARE(diff.removedCount, 1);
    QVERIFY(diff.driftedCount >= 1);

    const QString md = exportDatasetProfileDiffMarkdown(diff);
    QVERIFY(md.contains(QStringLiteral("score")));
    QVERIFY(md.contains(QStringLiteral("new_only")));
}

QTEST_MAIN(ResultProfilerTest)
#include "result_profiler_test.moc"
