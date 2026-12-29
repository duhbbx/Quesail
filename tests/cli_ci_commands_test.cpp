// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cli_ci_commands.hpp"
#include "quesail/er_model.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

class CliCiCommandsTest final : public QObject {
    Q_OBJECT
private slots:
    void lintSarifAndJsonGates() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cleanPath = dir.filePath(QStringLiteral("clean.sql"));
        const QString badPath = dir.filePath(QStringLiteral("bad.sql"));

        {
            QFile f(cleanPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT id, name FROM users WHERE id = 1;\n");
        }
        {
            QFile f(badPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT FROM ;\n");
        }

        QByteArray out, err;
        int rc = quesail::cli::runCiCommand(
            QStringLiteral("lint"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("lint"),
                        QStringLiteral("--dialect"), QStringLiteral("postgresql"),
                        QStringLiteral("--file"), cleanPath,
                        QStringLiteral("--format"), QStringLiteral("json"),
                        QStringLiteral("--fail-on"), QStringLiteral("error")},
            &out, &err);
        QCOMPARE(rc, 0);
        const QJsonObject cleanObj = QJsonDocument::fromJson(out).object();
        QCOMPARE(cleanObj.value(QStringLiteral("errorCount")).toInt(), 0);
        QCOMPARE(cleanObj.value(QStringLiteral("filesChecked")).toInt(), 1);

        out.clear();
        err.clear();
        rc = quesail::cli::runCiCommand(
            QStringLiteral("lint"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("lint"),
                        QStringLiteral("--dialect"), QStringLiteral("postgresql"),
                        QStringLiteral("--path"), dir.path(),
                        QStringLiteral("--format"), QStringLiteral("sarif"),
                        QStringLiteral("--fail-on"), QStringLiteral("error")},
            &out, &err);
        QCOMPARE(rc, 2);
        const QJsonObject sarif = QJsonDocument::fromJson(out).object();
        QCOMPARE(sarif.value(QStringLiteral("version")).toString(), QStringLiteral("2.1.0"));
        QVERIFY(sarif.value(QStringLiteral("$schema")).toString().contains(QStringLiteral("sarif")));
        const QJsonArray runs = sarif.value(QStringLiteral("runs")).toArray();
        QCOMPARE(int(runs.size()), 1);
        const QJsonObject driver = runs.at(0).toObject().value(QStringLiteral("tool")).toObject().value(QStringLiteral("driver")).toObject();
        QVERIFY(!driver.value(QStringLiteral("name")).toString().isEmpty());
        QVERIFY(!runs.at(0).toObject().value(QStringLiteral("results")).toArray().isEmpty());
    }

    void profileCsvAndNullGate() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString csvPath = dir.filePath(QStringLiteral("sample.csv"));
        {
            QFile f(csvPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("id,score,note\n1,10,ok\n2,20,\n3,30,NULL\n4,40,NULL\n");
        }

        QByteArray out, err;
        int rc = quesail::cli::runCiCommand(
            QStringLiteral("profile"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("profile"),
                        QStringLiteral("--csv"), csvPath,
                        QStringLiteral("--format"), QStringLiteral("json"),
                        QStringLiteral("--max-null-rate"), QStringLiteral("40")},
            &out, &err);
        QCOMPARE(rc, 2);
        const QJsonObject obj = QJsonDocument::fromJson(out).object();
        QCOMPARE(obj.value(QStringLiteral("sampledRows")).toInt(), 4);

        out.clear();
        err.clear();
        rc = quesail::cli::runCiCommand(
            QStringLiteral("profile"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("profile"),
                        QStringLiteral("--csv"), csvPath,
                        QStringLiteral("--format"), QStringLiteral("markdown"),
                        QStringLiteral("--max-null-rate"), QStringLiteral("80")},
            &out, &err);
        QCOMPARE(rc, 0);
        QVERIFY(QString::fromUtf8(out).contains(QStringLiteral("score")));
    }

    void schemaDiffErModels() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString leftPath = dir.filePath(QStringLiteral("left.qer"));
        const QString rightPath = dir.filePath(QStringLiteral("right.qer"));

        quesail::er::Project left;
        left.driver = quesail::DatabaseKind::SQLite;
        quesail::TableDefinition t;
        t.node.kind = QStringLiteral("table");
        t.node.schema = QStringLiteral("main");
        t.node.name = t.node.object = QStringLiteral("users");
        t.detailsLoaded = true;
        quesail::TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("INTEGER");
        idCol.primaryKey = 1;
        idCol.nullable = false;
        t.columns.append(idCol);
        left.add(t);
        quesail::er::save(left, leftPath);

        // Identical
        quesail::er::save(left, rightPath);
        QByteArray out, err;
        int rc = quesail::cli::runCiCommand(
            QStringLiteral("schema-diff"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("schema-diff"),
                        QStringLiteral("--left"), leftPath,
                        QStringLiteral("--right"), rightPath,
                        QStringLiteral("--format"), QStringLiteral("json"),
                        QStringLiteral("--fail-on-drift")},
            &out, &err);
        QCOMPARE(rc, 0);
        QVERIFY(QJsonDocument::fromJson(out).object().value(QStringLiteral("identical")).toBool());

        // Drift
        quesail::er::Project right = left;
        quesail::TableColumn emailCol;
        emailCol.name = QStringLiteral("email");
        emailCol.type = QStringLiteral("TEXT");
        emailCol.nullable = true;
        right.entities[0].table.columns.append(emailCol);
        quesail::er::save(right, rightPath);

        out.clear();
        err.clear();
        rc = quesail::cli::runCiCommand(
            QStringLiteral("schema-diff"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("schema-diff"),
                        QStringLiteral("--left"), leftPath,
                        QStringLiteral("--right"), rightPath,
                        QStringLiteral("--format"), QStringLiteral("markdown"),
                        QStringLiteral("--fail-on-drift")},
            &out, &err);
        QCOMPARE(rc, 2);
        QVERIFY(QString::fromUtf8(out).contains(QStringLiteral("users")));
    }

    void migrationPreflightReport() {
        QByteArray out, err;
        const int rc = quesail::cli::runCiCommand(
            QStringLiteral("migration-preflight"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("migration-preflight"),
                        QStringLiteral("--source-dialect"), QStringLiteral("postgresql"),
                        QStringLiteral("--target-dialect"), QStringLiteral("mysql"),
                        QStringLiteral("--sql"), QStringLiteral("SELECT id FROM users LIMIT 10;"),
                        QStringLiteral("--format"), QStringLiteral("json")},
            &out, &err);
        QCOMPARE(rc, 0);
        const QJsonObject obj = QJsonDocument::fromJson(out).object();
        QVERIFY(obj.contains(QStringLiteral("compatibilityScore")));
        QVERIFY(obj.contains(QStringLiteral("convertedSql")));
    }

    void lintEgglogEmptyPredicateAndOptOut() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqlPath = dir.filePath(QStringLiteral("empty_pred.sql"));
        {
            QFile f(sqlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            // Derived table exposes column metadata without requiring an external catalog.
            f.write("SELECT x.id FROM (SELECT id, age FROM users) x WHERE x.age > 100 AND x.age < 10;\n");
        }

        QByteArray out, err;
        int rc = quesail::cli::runCiCommand(
            QStringLiteral("lint"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("lint"),
                        QStringLiteral("--dialect"), QStringLiteral("postgresql"),
                        QStringLiteral("--file"), sqlPath,
                        QStringLiteral("--format"), QStringLiteral("json"),
                        QStringLiteral("--fail-on"), QStringLiteral("warning")},
            &out, &err);
        QCOMPARE(rc, 2);
        const QJsonObject obj = QJsonDocument::fromJson(out).object();
        const QJsonArray findings = obj.value(QStringLiteral("findings")).toArray();
        bool foundEmptyPred = false;
        for (int i = 0; i < int(findings.size()); ++i) {
            if (findings.at(i).toObject().value(QStringLiteral("ruleId")).toString() ==
                QStringLiteral("egglog.empty_predicate")) {
                foundEmptyPred = true;
            }
        }
        QVERIFY(foundEmptyPred);

        out.clear();
        err.clear();
        rc = quesail::cli::runCiCommand(
            QStringLiteral("lint"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("lint"),
                        QStringLiteral("--dialect"), QStringLiteral("postgresql"),
                        QStringLiteral("--file"), sqlPath,
                        QStringLiteral("--format"), QStringLiteral("json"),
                        QStringLiteral("--fail-on"), QStringLiteral("warning"),
                        QStringLiteral("--no-egglog")},
            &out, &err);
        // lint.constant_filter still reports the contradiction as a warning,
        // while egglog.empty_predicate must be suppressed by --no-egglog.
        QCOMPARE(rc, 2);
        const QJsonObject noEggObj = QJsonDocument::fromJson(out).object();
        const QJsonArray noEggFindings = noEggObj.value(QStringLiteral("findings")).toArray();
        bool foundWithFlagOff = false;
        for (int i = 0; i < int(noEggFindings.size()); ++i) {
            if (noEggFindings.at(i).toObject().value(QStringLiteral("ruleId")).toString() ==
                QStringLiteral("egglog.empty_predicate")) {
                foundWithFlagOff = true;
            }
        }
        QVERIFY(!foundWithFlagOff);
    }

    void lintEgglogExtractSharedCteSarif() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqlPath = dir.filePath(QStringLiteral("dup_cte.sql"));
        {
            QFile f(sqlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(
                "SELECT a.id, b.id FROM "
                "(SELECT id, total FROM orders WHERE status = 'paid') a "
                "JOIN "
                "(SELECT id, total FROM orders WHERE status = 'paid') b "
                "ON a.id = b.id;\n");
        }

        QByteArray out, err;
        const int rc = quesail::cli::runCiCommand(
            QStringLiteral("lint"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("lint"),
                        QStringLiteral("--dialect"), QStringLiteral("sqlite"),
                        QStringLiteral("--file"), sqlPath,
                        QStringLiteral("--format"), QStringLiteral("sarif")},
            &out, &err);
        QCOMPARE(rc, 0);
        const QJsonObject sarif = QJsonDocument::fromJson(out).object();
        const QJsonArray runs = sarif.value(QStringLiteral("runs")).toArray();
        QCOMPARE(int(runs.size()), 1);
        const QJsonArray results = runs.at(0).toObject().value(QStringLiteral("results")).toArray();
        bool foundCteRule = false;
        for (int i = 0; i < int(results.size()); ++i) {
            if (results.at(i).toObject().value(QStringLiteral("ruleId")).toString() ==
                QStringLiteral("egglog.extract_shared_cte")) {
                foundCteRule = true;
            }
        }
        QVERIFY(foundCteRule);
    }
};

QTEST_MAIN(CliCiCommandsTest)
#include "cli_ci_commands_test.moc"
