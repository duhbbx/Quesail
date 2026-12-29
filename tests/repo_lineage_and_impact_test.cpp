// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cli_ci_commands.hpp"
#include "quesail/repo_lineage_coordinator.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

class RepoLineageAndImpactTest final : public QObject {
    Q_OBJECT
private:
    static void writeText(const QString &path, const QByteArray &data) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(f.write(data), qint64(data.size()));
    }

    static QByteArray readText(const QString &path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
            return {};
        return f.readAll();
    }

private slots:
    void coordinatorSnapshotRepoAndCacheRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cacheFile = dir.filePath(QStringLiteral("cache/lineage.qlin"));
        const QString sqlFile = dir.filePath(QStringLiteral("repo/queries/orders.sql"));
        const QString xmlFile = dir.filePath(QStringLiteral("repo/mappers/OrderMapper.xml"));

        writeText(sqlFile, "SELECT v.contact_email FROM v_user_emails v;\n");
        writeText(xmlFile,
                  "<mapper namespace=\"Order\">\n"
                  "  <select id=\"byEmail\">SELECT u.email FROM users u <where><if test=\"e\">AND u.email = #{email}</if></where></select>\n"
                  "</mapper>\n");

        auto snap = std::make_shared<quesail::MetadataSnapshot>();
        snap->profileId = QStringLiteral("prof1");
        snap->database = QStringLiteral("app");
        snap->schema = QStringLiteral("public");
        snap->driver = quesail::DatabaseKind::PostgreSQL;
        quesail::MetadataObject viewObj;
        viewObj.kind = QStringLiteral("view");
        viewObj.schema = QStringLiteral("public");
        viewObj.name = QStringLiteral("v_user_emails");
        viewObj.definition = QStringLiteral("CREATE VIEW public.v_user_emails AS SELECT u.email AS contact_email FROM public.users u;");
        snap->objects.append(viewObj);

        quesail::RepoLineageCoordinator coord;
        coord.loadCacheIfPresent(cacheFile);
        const auto snapStats = coord.indexMetadataSnapshot(snap, quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(snapStats.updatedFiles, std::size_t(1));
        const auto repoStats = coord.indexGitRepository(dir.filePath(QStringLiteral("repo")), quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(repoStats.updatedFiles, std::size_t(2));
        coord.saveCacheIfConfigured();
        QVERIFY(QFileInfo::exists(cacheFile));

        const auto report = coord.analyzeColumnChange(
            QStringLiteral("public"),
            QStringLiteral("users"),
            QStringLiteral("email"),
            quesail::sql::compiler::ColumnSchemaChangeKind::Rename,
            QStringLiteral("primary_email"));
        QCOMPARE(report.viewCount, std::size_t(1));
        QCOMPARE(report.repoSqlFileCount, std::size_t(1));
        QCOMPARE(report.mapperXmlFileCount, std::size_t(1));
        QVERIFY(report.renamePlan.ok);
        QVERIFY(!report.renamePlan.hasConflicts());

        // Reload cache in a fresh coordinator and verify incremental skip
        quesail::RepoLineageCoordinator coord2;
        coord2.loadCacheIfPresent(cacheFile);
        const auto rescanStats = coord2.indexGitRepository(dir.filePath(QStringLiteral("repo")), quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(rescanStats.updatedFiles, std::size_t(0));
        QCOMPARE(rescanStats.skippedUnchanged, std::size_t(2));

        QStringList modified;
        QString err;
        QVERIFY(coord.applyCrossFileRename(report.renamePlan, true, &modified, &err));
        QVERIFY(!modified.isEmpty());
        QVERIFY(readText(xmlFile).contains("u.email"));
    }

    void cliImpactFormatsCacheAndApply() {
        QVERIFY(quesail::cli::isCiCommand(QStringLiteral("impact")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString repoDir = dir.filePath(QStringLiteral("repo"));
        const QString cacheFile = dir.filePath(QStringLiteral("lineage.qlin"));
        const QString sqlPath = repoDir + QStringLiteral("/users.sql");
        const QString xmlPath = repoDir + QStringLiteral("/UserMapper.xml");

        writeText(sqlPath, "SELECT u.id, u.email FROM users u WHERE u.email <> '';\n");
        writeText(xmlPath,
                  "<mapper namespace=\"User\">\n"
                  "  <select id=\"find\">SELECT u.email FROM users u <if test=\"email != null\">AND u.email = #{email}</if></select>\n"
                  "</mapper>\n");

        QByteArray out, err;
        int rc = quesail::cli::runCiCommand(
            QStringLiteral("impact"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("impact"),
                        QStringLiteral("--table"), QStringLiteral("users"),
                        QStringLiteral("--column"), QStringLiteral("email"),
                        QStringLiteral("--change"), QStringLiteral("rename"),
                        QStringLiteral("--new-column"), QStringLiteral("work_email"),
                        QStringLiteral("--path"), repoDir,
                        QStringLiteral("--dialect"), QStringLiteral("postgresql"),
                        QStringLiteral("--format"), QStringLiteral("json"),
                        QStringLiteral("--cache"), cacheFile},
            &out, &err);
        QCOMPARE(rc, 0);
        const QJsonObject json = QJsonDocument::fromJson(out).object();
        QVERIFY(json.value(QStringLiteral("ok")).toBool());
        QCOMPARE(json.value(QStringLiteral("counts")).toObject().value(QStringLiteral("repoSqlFiles")).toInt(), 1);
        QCOMPARE(json.value(QStringLiteral("counts")).toObject().value(QStringLiteral("mapperXmlFiles")).toInt(), 1);
        QVERIFY(json.value(QStringLiteral("totalReplacements")).toInt() >= 4);
        QVERIFY(QFileInfo::exists(cacheFile));

        // Second run with cache should skip unchanged files
        out.clear(); err.clear();
        rc = quesail::cli::runCiCommand(
            QStringLiteral("impact"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("impact"),
                        QStringLiteral("--table"), QStringLiteral("users"),
                        QStringLiteral("--column"), QStringLiteral("email"),
                        QStringLiteral("--change"), QStringLiteral("drop"),
                        QStringLiteral("--path"), repoDir,
                        QStringLiteral("--format"), QStringLiteral("markdown"),
                        QStringLiteral("--cache"), cacheFile},
            &out, &err);
        QCOMPARE(rc, 0);
        QVERIFY(QString::fromUtf8(out).contains(QStringLiteral("Column Impact Report")));

        out.clear(); err.clear();
        rc = quesail::cli::runCiCommand(
            QStringLiteral("impact"),
            QStringList{QStringLiteral("quesail-cli"), QStringLiteral("impact"),
                        QStringLiteral("--table"), QStringLiteral("users"),
                        QStringLiteral("--column"), QStringLiteral("email"),
                        QStringLiteral("--change"), QStringLiteral("rename"),
                        QStringLiteral("--new-column"), QStringLiteral("work_email"),
                        QStringLiteral("--path"), repoDir,
                        QStringLiteral("--format"), QStringLiteral("text"),
                        QStringLiteral("--cache"), cacheFile,
                        QStringLiteral("--apply")},
            &out, &err);
        QCOMPARE(rc, 0);
        QVERIFY(QString::fromUtf8(out).contains(QStringLiteral("Applied rename")));

        const QByteArray sqlAfter = readText(sqlPath);
        const QByteArray xmlAfter = readText(xmlPath);
        QVERIFY(sqlAfter.contains("u.work_email"));
        QVERIFY(!sqlAfter.contains("u.email"));
        QVERIFY(xmlAfter.contains("u.work_email"));
        QVERIFY(!xmlAfter.contains("u.email"));
        QVERIFY(xmlAfter.contains("#{email}"));
    }
};

QTEST_MAIN(RepoLineageAndImpactTest)
#include "repo_lineage_and_impact_test.moc"
