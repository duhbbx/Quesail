// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/background_tasks.hpp"
#include "quesail/catalog.hpp"
#include "quesail/compare_runtime.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/database.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/dba_live_monitor.hpp"
#include "quesail/federated_query.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/result_export.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/server_dashboard.hpp"
#include "quesail/session_language_sync.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql_file_task.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QUuid>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <variant>
#include <vector>

using namespace quesail;
namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

QString uniqueTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
}

QueryLimits liveLimits() {
    QueryLimits lim;
    lim.maxRows = 500;
    lim.maxBytes = 4 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

std::optional<ConnectionProfile> loadEnvProfile(const char *prefix,
                                                DatabaseKind kind,
                                                const QString &defaultUser,
                                                const QString &defaultDb) {
    bool ok = false;
    const QByteArray portVar = QByteArray(prefix) + "_PORT";
    const int port = qEnvironmentVariableIntValue(portVar.constData(), &ok);
    if (!ok || port <= 0)
        return std::nullopt;
    ConnectionProfile p;
    p.id = QStringLiteral("live-biz-%1").arg(QString::fromLatin1(prefix).toLower());
    p.name = QStringLiteral("Live Biz %1").arg(databaseKindKey(kind));
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(prefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = port;
    p.user = qEnvironmentVariable((QByteArray(prefix) + "_USER").constData(), defaultUser);
    p.password = qEnvironmentVariable((QByteArray(prefix) + "_PASSWORD").constData());
    p.database = qEnvironmentVariable((QByteArray(prefix) + "_DB").constData(), defaultDb);
    p.jdbcDriverJar = qEnvironmentVariable((QByteArray(prefix) + "_JAR").constData());
    p.tls = qEnvironmentVariableIntValue((QByteArray(prefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty() ? CredentialSource::Passwordless : CredentialSource::Prompt;
    p.secretsLoaded = true;
    p.advanced.connectTimeout = 12;
    p.advanced.readTimeout = 30;
    p.advanced.writeTimeout = 30;
    return p;
}

struct LiveEngineSet {
    QString label;
    ConnectionProfile profile;
};

QVector<LiveEngineSet> collectConfiguredEngines() {
    QVector<LiveEngineSet> list;
    const auto add = [&](const char *prefix, DatabaseKind kind, const char *user, const char *db, const char *label) {
        if (auto p = loadEnvProfile(prefix, kind, QString::fromLatin1(user), QString::fromLatin1(db)))
            list.push_back({QString::fromLatin1(label), *p});
    };
    add("QUESAIL_LIVE_MYSQL", DatabaseKind::MySQL, "root", "quesail", "MySQL");
    add("QUESAIL_LIVE_PG", DatabaseKind::PostgreSQL, "postgres", "postgres", "PostgreSQL");
    add("QUESAIL_LIVE_OPENGAUSS", DatabaseKind::OpenGauss, "gaussdb", "postgres", "openGauss");
    add("QUESAIL_LIVE_ORACLE", DatabaseKind::Oracle, "quesail", "FREEPDB1", "Oracle");
    add("QUESAIL_LIVE_DAMENG", DatabaseKind::Dameng, "SYSDBA", "", "Dameng");
    add("QUESAIL_LIVE_SQLSERVER", DatabaseKind::SQLServer, "sa", "master", "SQLServer");
    return list;
}

void execBestEffort(Database &db, const QString &sql, const Cancellation &cancel) {
    try {
        (void)db.execute(sql, liveLimits(), cancel);
    } catch (const std::exception &) {
    }
}

void execMustSucceed(Database &db, const QString &sql, const Cancellation &cancel, const QString &label = {}) {
    const auto res = db.execute(sql, liveLimits(), cancel);
    if (!res.error.isEmpty()) {
        throw std::runtime_error(
            QStringLiteral("%1 failed: %2 | SQL: %3")
                .arg(label.isEmpty() ? QStringLiteral("SQL") : label, res.error, sql)
                .toStdString());
    }
}

qint64 queryCount(Database &db, const QString &sql, const Cancellation &cancel) {
    const auto res = db.execute(sql, liveLimits(), cancel);
    if (!res.error.isEmpty() || res.rows.isEmpty()) {
        throw std::runtime_error(
            QStringLiteral("COUNT failed: %1 | SQL: %2").arg(res.error, sql).toStdString());
    }
    return res.rows.at(0).value(0).toLongLong();
}

bool isUpperCaseDialect(DatabaseKind kind) {
    return kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng;
}

QString qIdent(DatabaseKind kind, const QString &name) {
    return quoteIdentifier(name, kind);
}

QString qTable(DatabaseKind kind, const QString &schema, const QString &table) {
    if (schema.isEmpty())
        return qIdent(kind, table);
    return qIdent(kind, schema) + QLatin1Char('.') + qIdent(kind, table);
}

QString createBizTableSql(DatabaseKind kind, const QString &qualifiedName, bool extraNoteColumn = false) {
    if (isUpperCaseDialect(kind)) {
        const QString notePart = extraNoteColumn ? QStringLiteral(", NOTE VARCHAR2(64)") : QString{};
        return QStringLiteral("CREATE TABLE %1 (ID INT PRIMARY KEY, TITLE VARCHAR2(64), AMOUNT INT%2)")
            .arg(qualifiedName, notePart);
    }
    const QString notePart = extraNoteColumn ? QStringLiteral(", note VARCHAR(64)") : QString{};
    return QStringLiteral("CREATE TABLE %1 (id INT PRIMARY KEY, title VARCHAR(64), amount INT%2)")
        .arg(qualifiedName, notePart);
}

QString createAuditTableSql(DatabaseKind kind, const QString &qualifiedName) {
    if (isUpperCaseDialect(kind))
        return QStringLiteral("CREATE TABLE %1 (ID INT PRIMARY KEY, MSG VARCHAR2(64))").arg(qualifiedName);
    return QStringLiteral("CREATE TABLE %1 (id INT PRIMARY KEY, msg VARCHAR(64))").arg(qualifiedName);
}

void createSchemaSimple(Database &db, DatabaseKind kind, const QString &schema, const Cancellation &cancel) {
    if (kind == DatabaseKind::MySQL) {
        execMustSucceed(db, QStringLiteral("CREATE DATABASE %1").arg(qIdent(kind, schema)), cancel, QStringLiteral("CREATE DATABASE"));
    } else if (kind == DatabaseKind::SQLServer) {
        execMustSucceed(db, QStringLiteral("CREATE SCHEMA %1").arg(qIdent(kind, schema)), cancel, QStringLiteral("CREATE SCHEMA"));
    } else if (kind == DatabaseKind::Dameng) {
        execMustSucceed(db, QStringLiteral("CREATE SCHEMA %1 AUTHORIZATION SYSDBA").arg(qIdent(kind, schema)), cancel, QStringLiteral("CREATE SCHEMA"));
    } else {
        execMustSucceed(db, QStringLiteral("CREATE SCHEMA %1").arg(qIdent(kind, schema)), cancel, QStringLiteral("CREATE SCHEMA"));
    }
}

void dropSchemaBestEffort(Database &db, DatabaseKind kind, const QString &schema, const Cancellation &cancel) {
    if (kind == DatabaseKind::MySQL) {
        execBestEffort(db, QStringLiteral("DROP DATABASE IF EXISTS %1").arg(qIdent(kind, schema)), cancel);
    } else if (kind == DatabaseKind::SQLServer) {
        execBestEffort(db, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTable(kind, schema, QStringLiteral("items"))), cancel);
        execBestEffort(db, QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTable(kind, schema, QStringLiteral("audit_log"))), cancel);
        execBestEffort(db, QStringLiteral("DROP SCHEMA IF EXISTS %1").arg(qIdent(kind, schema)), cancel);
    } else if (kind == DatabaseKind::Dameng) {
        execBestEffort(db, QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE").arg(qIdent(kind, schema)), cancel);
    } else {
        execBestEffort(db, QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE").arg(qIdent(kind, schema)), cancel);
    }
}

void commitIfManualTx(Database &db, DatabaseKind kind, const Cancellation &cancel) {
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng)
        execBestEffort(db, QStringLiteral("COMMIT"), cancel);
}

QString defaultWorkSchema(const ConnectionProfile &profile) {
    switch (profile.driver) {
    case DatabaseKind::MySQL: return profile.database;
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::OpenGauss: return QStringLiteral("public");
    case DatabaseKind::Oracle:
    case DatabaseKind::Dameng: return profile.user.trimmed().toUpper();
    case DatabaseKind::SQLServer: return QStringLiteral("dbo");
    default: return {};
    }
}

void runSchemaAndDataSyncForEngine(const LiveEngineSet &entry) {
    const DatabaseKind kind = entry.profile.driver;
    const Cancellation cancel = cancellation();
    auto db = connectDatabase(entry.profile);
    QVERIFY2(db && db->healthy(), qPrintable(entry.label + QStringLiteral(" connect unhealthy")));

    const QString tag = uniqueTag();
    const bool upper = isUpperCaseDialect(kind);

    // 1. Schema Diff -> Sync DDL -> Apply -> 0-Diff Re-compare (skip Oracle PDB single-schema user).
    if (kind != DatabaseKind::Oracle) {
        const QString srcSchema = upper ? (QStringLiteral("QBIZ_S_") + tag.toUpper()) : (QStringLiteral("qbiz_s_") + tag);
        const QString dstSchema = upper ? (QStringLiteral("QBIZ_T_") + tag.toUpper()) : (QStringLiteral("qbiz_t_") + tag);
        const QString itemsTbl = upper ? QStringLiteral("ITEMS") : QStringLiteral("items");
        const QString auditTbl = upper ? QStringLiteral("AUDIT_LOG") : QStringLiteral("audit_log");

        const auto schemaCleanup = qScopeGuard([&] {
            dropSchemaBestEffort(*db, kind, srcSchema, cancel);
            dropSchemaBestEffort(*db, kind, dstSchema, cancel);
        });

        createSchemaSimple(*db, kind, srcSchema, cancel);
        createSchemaSimple(*db, kind, dstSchema, cancel);
        execMustSucceed(*db, createBizTableSql(kind, qTable(kind, srcSchema, itemsTbl), true), cancel, entry.label + QStringLiteral(" src items"));
        execMustSucceed(*db, createAuditTableSql(kind, qTable(kind, srcSchema, auditTbl)), cancel, entry.label + QStringLiteral(" src audit"));
        execMustSucceed(*db, createBizTableSql(kind, qTable(kind, dstSchema, itemsTbl), false), cancel, entry.label + QStringLiteral(" dst items"));

        ConnectionProfile srcProf = entry.profile;
        ConnectionProfile dstProf = entry.profile;
        if (kind == DatabaseKind::MySQL) {
            srcProf.database = srcSchema;
            dstProf.database = dstSchema;
        }

        const auto diff = compareSchemas(srcProf, srcSchema, dstProf, dstSchema, {}, cancel);
        QVERIFY2(diff.onlyInSourceCount >= 1 || diff.modifiedCount >= 1,
                 qPrintable(QStringLiteral("%1 expected schema diffs (srcOnly=%2 mod=%3 warnings=%4)")
                                .arg(entry.label)
                                .arg(diff.onlyInSourceCount)
                                .arg(diff.modifiedCount)
                                .arg(diff.warnings.join(QStringLiteral("; ")))));

        QStringList selected;
        for (int i = 0; i < int(diff.diffs.size()); ++i) {
            if (diff.diffs.at(i).kind != SchemaDiffKind::Identical)
                selected.push_back(diff.diffs.at(i).objectName);
        }
        const QStringList syncSql = generateSchemaSyncSql(dstProf, diff, selected, false);
        QVERIFY2(!syncSql.isEmpty(), qPrintable(entry.label + QStringLiteral(" generated empty schema sync SQL")));

        const auto applied = applySchemaSyncSql(dstProf, syncSql, cancel, false);
        QVERIFY2(applied.failedStatements == 0 && applied.error.isEmpty(),
                 qPrintable(QStringLiteral("%1 applySchemaSyncSql failed: %2 | SQL: %3")
                                .arg(entry.label, applied.error, syncSql.join(QStringLiteral(";\n")))));

        const auto after = compareSchemas(srcProf, srcSchema, dstProf, dstSchema, {}, cancel);
        QVERIFY2(after.onlyInSourceCount == 0 && after.onlyInTargetCount == 0 && after.modifiedCount == 0,
                 qPrintable(QStringLiteral("%1 expected 0 schema diff after sync (srcOnly=%2 dstOnly=%3 mod=%4)")
                                .arg(entry.label)
                                .arg(after.onlyInSourceCount)
                                .arg(after.onlyInTargetCount)
                                .arg(after.modifiedCount)));
        qInfo().noquote() << QStringLiteral("[BIZ-SCHEMA-SYNC PASS] %1 (%2 statements applied -> 0 diff)")
                                 .arg(entry.label)
                                 .arg(applied.appliedStatements);
    }

    // 2. Data Compare -> Sync DML -> Apply -> 0-Diff Re-compare (all engines including Oracle).
    const QString workSchema = defaultWorkSchema(entry.profile);
    const QString srcTbl = upper ? (QStringLiteral("QBIZ_DS_") + tag.toUpper()) : (QStringLiteral("qbiz_ds_") + tag);
    const QString dstTbl = upper ? (QStringLiteral("QBIZ_DT_") + tag.toUpper()) : (QStringLiteral("qbiz_dt_") + tag);
    const QString qSrc = qTable(kind, workSchema, srcTbl);
    const QString qDst = qTable(kind, workSchema, dstTbl);

    const auto dataCleanup = qScopeGuard([&] {
        const QString purge = (kind == DatabaseKind::Oracle) ? QStringLiteral(" PURGE") : QString{};
        execBestEffort(*db, QStringLiteral("DROP TABLE %1%2").arg(qSrc, purge), cancel);
        execBestEffort(*db, QStringLiteral("DROP TABLE %1%2").arg(qDst, purge), cancel);
    });

    execMustSucceed(*db, createBizTableSql(kind, qSrc, false), cancel, entry.label + QStringLiteral(" data src tbl"));
    execMustSucceed(*db, createBizTableSql(kind, qDst, false), cancel, entry.label + QStringLiteral(" data dst tbl"));

    if (kind == DatabaseKind::Oracle) {
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (1, 'alpha', 100)").arg(qSrc), cancel);
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (2, 'beta', 200)").arg(qSrc), cancel);
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (3, 'gamma', 300)").arg(qSrc), cancel);
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (1, 'alpha', 100)").arg(qDst), cancel);
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (2, 'beta_old', 250)").arg(qDst), cancel);
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (4, 'stale', 400)").arg(qDst), cancel);
    } else {
        const QString cId = upper ? QStringLiteral("ID") : QStringLiteral("id");
        const QString cTitle = upper ? QStringLiteral("TITLE") : QStringLiteral("title");
        const QString cAmt = upper ? QStringLiteral("AMOUNT") : QStringLiteral("amount");
        execMustSucceed(*db,
                        QStringLiteral("INSERT INTO %1 (%2, %3, %4) VALUES (1, 'alpha', 100), (2, 'beta', 200), (3, 'gamma', 300)")
                            .arg(qSrc, cId, cTitle, cAmt),
                        cancel);
        execMustSucceed(*db,
                        QStringLiteral("INSERT INTO %1 (%2, %3, %4) VALUES (1, 'alpha', 100), (2, 'beta_old', 250), (4, 'stale', 400)")
                            .arg(qDst, cId, cTitle, cAmt),
                        cancel);
    }
    commitIfManualTx(*db, kind, cancel);

    CatalogNode srcNode;
    srcNode.kind = QStringLiteral("table");
    srcNode.database = entry.profile.database;
    srcNode.schema = workSchema;
    srcNode.object = srcNode.name = srcTbl;

    CatalogNode dstNode;
    dstNode.kind = QStringLiteral("table");
    dstNode.database = entry.profile.database;
    dstNode.schema = workSchema;
    dstNode.object = dstNode.name = dstTbl;

    const auto cmp = compareTableData(entry.profile, srcNode, entry.profile, dstNode, {}, cancel);
    QVERIFY2(cmp.onlyInSourceCount == 1 && cmp.onlyInTargetCount == 1 && cmp.differentCount == 1 && cmp.identicalCount == 1,
             qPrintable(QStringLiteral("%1 unexpected data diff (src=%2 dst=%3 diff=%4 same=%5 warnings=%6)")
                            .arg(entry.label)
                            .arg(cmp.onlyInSourceCount)
                            .arg(cmp.onlyInTargetCount)
                            .arg(cmp.differentCount)
                            .arg(cmp.identicalCount)
                            .arg(cmp.warnings.join(QStringLiteral("; ")))));

    QVector<int> indexes;
    for (int i = 0; i < int(cmp.diffs.size()); ++i) {
        if (cmp.diffs.at(i).kind != DataRowDiffKind::Identical)
            indexes.push_back(i);
    }
    const QStringList dml = generateDataSyncSql(entry.profile, dstNode, cmp, indexes, false);
    QVERIFY2(!dml.isEmpty(), qPrintable(entry.label + QStringLiteral(" generated empty data sync SQL")));
    const auto dmlRes = applyDataSyncSql(entry.profile, dml, 200, cancel);
    QVERIFY2(dmlRes.error.isEmpty(),
             qPrintable(QStringLiteral("%1 applyDataSyncSql failed: %2 | SQL: %3")
                            .arg(entry.label, dmlRes.error, dml.join(QStringLiteral(";\n")))));

    const auto cmpAfter = compareTableData(entry.profile, srcNode, entry.profile, dstNode, {}, cancel);
    QVERIFY2(cmpAfter.onlyInSourceCount == 0 && cmpAfter.onlyInTargetCount == 0 &&
                 cmpAfter.differentCount == 0 && cmpAfter.identicalCount == 3,
             qPrintable(QStringLiteral("%1 expected 0 data diff after sync (src=%2 dst=%3 diff=%4 same=%5)")
                            .arg(entry.label)
                            .arg(cmpAfter.onlyInSourceCount)
                            .arg(cmpAfter.onlyInTargetCount)
                            .arg(cmpAfter.differentCount)
                            .arg(cmpAfter.identicalCount)));
    qInfo().noquote() << QStringLiteral("[BIZ-DATA-SYNC PASS] %1 (%2 statements applied -> 0 diff)")
                             .arg(entry.label)
                             .arg(dmlRes.appliedStatements);
}

QString querySelfSessionId(Database &db, DatabaseKind kind, const Cancellation &cancel) {
    QString sql;
    switch (kind) {
    case DatabaseKind::MySQL:
        sql = QStringLiteral("SELECT CONNECTION_ID()");
        break;
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::OpenGauss:
        sql = QStringLiteral("SELECT pg_backend_pid()");
        break;
    case DatabaseKind::SQLServer:
        sql = QStringLiteral("SELECT @@SPID");
        break;
    case DatabaseKind::Dameng:
        sql = QStringLiteral("SELECT SYS_CONTEXT('USERENV', 'SID') FROM DUAL");
        break;
    case DatabaseKind::Oracle:
        sql = QStringLiteral("SELECT SID || ',' || SERIAL# FROM V$SESSION WHERE AUDSID = SYS_CONTEXT('USERENV','SESSIONID')");
        break;
    default:
        return {};
    }
    try {
        const auto qr = db.execute(sql, liveLimits(), cancel);
        if (!qr.error.isEmpty() || qr.rows.isEmpty())
            return {};
        return qr.rows.at(0).value(0).toString().trimmed();
    } catch (const std::exception &) {
        return {};
    }
}

void runDbaMonitorLocksExplainForEngine(const LiveEngineSet &entry) {
    const DatabaseKind kind = entry.profile.driver;
    const Cancellation cancel = cancellation();
    auto db = connectDatabase(entry.profile);
    QVERIFY2(db && db->healthy(), qPrintable(entry.label + QStringLiteral(" connect unhealthy")));

    // 1. Monitor snapshot, Server Dashboard & Telemetry.
    const auto snap = collectDbMonitorSnapshot(entry.profile, cancel);
    QVERIFY2(!snap.cancelled, qPrintable(entry.label + QStringLiteral(" monitor cancelled")));
    if (kind != DatabaseKind::Oracle) {
        QVERIFY2(!snap.sessions.isEmpty(),
                 qPrintable(QStringLiteral("%1 monitor returned 0 sessions (warnings=%2)")
                                .arg(entry.label, snap.warnings.join(QStringLiteral("; ")))));
    }

    const auto dash = collectServerDashboardSnapshot(entry.profile, {}, cancel);
    QVERIFY2(dash.error.isEmpty() && !dash.kpiCards.isEmpty(),
             qPrintable(QStringLiteral("%1 dashboard error=%2 cards=%3")
                            .arg(entry.label, dash.error)
                            .arg(dash.kpiCards.size())));

    if (supportsDbaTelemetry(kind)) {
        DbaTelemetryCounters counters;
        const auto s1 = sampleDbaTelemetry(entry.profile, counters, cancel);
        QThread::msleep(120);
        const auto s2 = sampleDbaTelemetry(entry.profile, counters, cancel);
        QVERIFY2(s1.activeConnections >= 0 && s2.activeConnections >= 0,
                 qPrintable(entry.label + QStringLiteral(" telemetry negative activeConnections")));
        if (kind != DatabaseKind::Oracle) {
            QVERIFY2(s2.activeConnections >= 1,
                     qPrintable(QStringLiteral("%1 expected telemetry activeConnections>=1, got %2 (note=%3)")
                                    .arg(entry.label)
                                    .arg(s2.activeConnections)
                                    .arg(s2.note)));
        }
    }

    // 2. EXPLAIN & Live Explain Calibration.
    const QString tag = uniqueTag();
    const bool upper = isUpperCaseDialect(kind);
    const QString workSchema = defaultWorkSchema(entry.profile);
    const QString tbl = upper ? (QStringLiteral("QBIZ_EXP_") + tag.toUpper()) : (QStringLiteral("qbiz_exp_") + tag);
    const QString qTbl = qTable(kind, workSchema, tbl);
    const QString cId = upper ? QStringLiteral("ID") : QStringLiteral("id");
    const QString cTitle = upper ? QStringLiteral("TITLE") : QStringLiteral("title");

    const auto cleanup = qScopeGuard([&] {
        const QString purge = (kind == DatabaseKind::Oracle) ? QStringLiteral(" PURGE") : QString{};
        execBestEffort(*db, QStringLiteral("DROP TABLE %1%2").arg(qTbl, purge), cancel);
    });

    execMustSucceed(*db, createBizTableSql(kind, qTbl, false), cancel, entry.label + QStringLiteral(" explain tbl"));
    if (kind == DatabaseKind::Oracle) {
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (1, 'a', 10)").arg(qTbl), cancel);
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (ID, TITLE, AMOUNT) VALUES (2, 'b', 20)").arg(qTbl), cancel);
    } else {
        execMustSucceed(*db, QStringLiteral("INSERT INTO %1 (%2, %3, amount) VALUES (1, 'a', 10), (2, 'b', 20)")
                                 .arg(qTbl, cId, cTitle),
                        cancel);
    }
    commitIfManualTx(*db, kind, cancel);

    const QString planSchema = (kind == DatabaseKind::MySQL) ? QString{} : workSchema;
    const QString selectSql = QStringLiteral("SELECT %1, %2 FROM %3 WHERE %1 = 1").arg(cId, cTitle, qTbl);
    const auto planQr = readQueryPlan(entry.profile, selectSql, liveLimits(), cancel, {}, planSchema);
    QVERIFY2(planQr.error.isEmpty() && !planQr.rows.isEmpty(),
             qPrintable(QStringLiteral("%1 readQueryPlan failed: %2 (rows=%3)")
                            .arg(entry.label, planQr.error)
                            .arg(planQr.rows.size())));

    LiveExplainRequest expReq;
    expReq.profile = entry.profile;
    expReq.sql = selectSql;
    expReq.schema = planSchema;
    expReq.analyze = true;
    expReq.limits = liveLimits();
    const auto expResp = runLiveExplainForCalibration(expReq, cancel);
    QVERIFY2(expResp.ok && !expResp.planText.trimmed().isEmpty(),
             qPrintable(QStringLiteral("%1 runLiveExplainForCalibration failed: %2")
                            .arg(entry.label, expResp.error)));

    // 3. Safe Lock Contention Snapshot (PG, openGauss, MySQL, SQLServer).
    int observedLocks = 0;
    if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::OpenGauss ||
        kind == DatabaseKind::MySQL || kind == DatabaseKind::SQLServer) {
        auto holder = connectDatabase(entry.profile);
        auto waiter = connectDatabase(entry.profile);
        QVERIFY2(holder && holder->healthy() && waiter && waiter->healthy(),
                 qPrintable(entry.label + QStringLiteral(" lock test connect unhealthy")));

        if (kind == DatabaseKind::MySQL) {
            execMustSucceed(*holder, QStringLiteral("SET autocommit = 0"), cancel);
            execMustSucceed(*holder, QStringLiteral("BEGIN"), cancel);
            execMustSucceed(*waiter, QStringLiteral("SET innodb_lock_wait_timeout = 4"), cancel);
        } else if (kind == DatabaseKind::SQLServer) {
            execMustSucceed(*holder, QStringLiteral("BEGIN TRANSACTION"), cancel);
            execMustSucceed(*waiter, QStringLiteral("SET LOCK_TIMEOUT 4000"), cancel);
        } else if (kind == DatabaseKind::OpenGauss) {
            execMustSucceed(*holder, QStringLiteral("BEGIN"), cancel);
            execMustSucceed(*waiter, QStringLiteral("SET lockwait_timeout = 4000"), cancel);
        } else {
            execMustSucceed(*holder, QStringLiteral("BEGIN"), cancel);
            execMustSucceed(*waiter, QStringLiteral("SET lock_timeout = '4000ms'"), cancel);
        }
        execMustSucceed(*holder, QStringLiteral("UPDATE %1 SET %2 = 'hold' WHERE %3 = 1").arg(qTbl, cTitle, cId), cancel);

        std::atomic<bool> waiterDone{false};
        std::thread waiterThread([&] {
            try {
                (void)waiter->execute(QStringLiteral("UPDATE %1 SET %2 = 'wait' WHERE %3 = 1").arg(qTbl, cTitle, cId),
                                      liveLimits(), cancel);
            } catch (const std::exception &) {
            }
            waiterDone.store(true);
        });
        const auto lockGuard = qScopeGuard([&] {
            execBestEffort(*holder, QStringLiteral("ROLLBACK"), cancel);
            if (waiterThread.joinable())
                waiterThread.join();
        });

        QThread::msleep(500);
        const auto lockSnap = collectDbMonitorSnapshot(entry.profile, cancel);
        observedLocks = int(lockSnap.locks.size());
        execBestEffort(*holder, QStringLiteral("ROLLBACK"), cancel);
        if (waiterThread.joinable())
            waiterThread.join();
        Q_UNUSED(waiterDone);
        if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::SQLServer) {
            QVERIFY2(observedLocks >= 1,
                     qPrintable(QStringLiteral("%1 expected lock wait edge >= 1, got %2 (warnings=%3)")
                                    .arg(entry.label)
                                    .arg(observedLocks)
                                    .arg(lockSnap.warnings.join(QStringLiteral("; ")))));
        }
    }

    // 4. Safe Self-Session Termination (dedicated throwaway victim session only).
    auto victim = connectDatabase(entry.profile);
    QVERIFY2(victim && victim->healthy(), qPrintable(entry.label + QStringLiteral(" victim connect unhealthy")));
    const QString victimSid = querySelfSessionId(*victim, kind, cancel);
    if (!victimSid.isEmpty()) {
        const QString killSql = killSessionSql(kind, victimSid, false);
        QVERIFY2(!killSql.isEmpty(), qPrintable(entry.label + QStringLiteral(" killSessionSql empty")));
        const QString killErr = terminateDbSession(entry.profile, victimSid, false, cancel);
        if (kind == DatabaseKind::Oracle) {
            if (!killErr.isEmpty()) {
                QVERIFY2(killErr.contains(QStringLiteral("ORA-01031"), Qt::CaseInsensitive) ||
                             killErr.contains(QStringLiteral("insufficient privileges"), Qt::CaseInsensitive) ||
                             killErr.contains(QStringLiteral("ORA-00031"), Qt::CaseInsensitive),
                         qPrintable(QStringLiteral("Oracle unexpected kill error: %1").arg(killErr)));
            }
        } else if (kind == DatabaseKind::Dameng) {
            Q_UNUSED(killErr);
        } else {
            QVERIFY2(killErr.isEmpty(),
                     qPrintable(QStringLiteral("%1 terminateDbSession(%2) failed: %3")
                                    .arg(entry.label, victimSid, killErr)));
        }
    }

    qInfo().noquote() << QStringLiteral("[BIZ-DBA-MONITOR PASS] %1 (sessions=%2 kpi=%3 locks=%4 explainBytes=%5 victimSid=%6)")
                             .arg(entry.label)
                             .arg(snap.sessions.size())
                             .arg(dash.kpiCards.size())
                             .arg(observedLocks)
                             .arg(expResp.planText.size())
                             .arg(victimSid.isEmpty() ? QStringLiteral("n/a") : victimSid);
}

void runDumpExportImportDataGenForEngine(const LiveEngineSet &entry) {
    const DatabaseKind kind = entry.profile.driver;
    const Cancellation cancel = cancellation();
    auto db = connectDatabase(entry.profile);
    QVERIFY2(db && db->healthy(), qPrintable(entry.label + QStringLiteral(" connect unhealthy")));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString tag = uniqueTag();
    const bool upper = isUpperCaseDialect(kind);
    const bool tempDamengSchema = (kind == DatabaseKind::Dameng);
    const QString workSchema = tempDamengSchema ? (QStringLiteral("QBIZ_W_") + tag.toUpper()) : defaultWorkSchema(entry.profile);
    const QString tblDg = upper ? (QStringLiteral("QBIZ_DG_") + tag.toUpper()) : (QStringLiteral("qbiz_dg_") + tag);
    const QString tblCsv = upper ? (QStringLiteral("QBIZ_CSV_") + tag.toUpper()) : (QStringLiteral("qbiz_csv_") + tag);
    const QString tblSql = upper ? (QStringLiteral("QBIZ_SQL_") + tag.toUpper()) : (QStringLiteral("qbiz_sql_") + tag);
    const QString qDg = qTable(kind, workSchema, tblDg);
    const QString qCsv = qTable(kind, workSchema, tblCsv);
    const QString qSql = qTable(kind, workSchema, tblSql);
    const QString cId = upper ? QStringLiteral("ID") : QStringLiteral("id");
    const QString cName = upper ? QStringLiteral("NAME") : QStringLiteral("name");
    const QString cScore = upper ? QStringLiteral("SCORE") : QStringLiteral("score");

    const auto cleanup = qScopeGuard([&] {
        if (tempDamengSchema) {
            dropSchemaBestEffort(*db, kind, workSchema, cancel);
            return;
        }
        const QString purge = (kind == DatabaseKind::Oracle) ? QStringLiteral(" PURGE") : QString{};
        execBestEffort(*db, QStringLiteral("DROP TABLE %1%2").arg(qDg, purge), cancel);
        execBestEffort(*db, QStringLiteral("DROP TABLE %1%2").arg(qCsv, purge), cancel);
        execBestEffort(*db, QStringLiteral("DROP TABLE %1%2").arg(qSql, purge), cancel);
    });

    if (tempDamengSchema)
        createSchemaSimple(*db, kind, workSchema, cancel);

    const auto makeDdl = [&](const QString &qn) {
        if (upper)
            return QStringLiteral("CREATE TABLE %1 (ID INT PRIMARY KEY, NAME VARCHAR2(64), SCORE INT)").arg(qn);
        return QStringLiteral("CREATE TABLE %1 (id INT PRIMARY KEY, name VARCHAR(64), score INT)").arg(qn);
    };
    execMustSucceed(*db, makeDdl(qDg), cancel);
    execMustSucceed(*db, makeDdl(qCsv), cancel);
    execMustSucceed(*db, makeDdl(qSql), cancel);
    commitIfManualTx(*db, kind, cancel);

    auto makeNode = [&](const QString &tblName) {
        CatalogNode n;
        n.kind = QStringLiteral("table");
        n.database = entry.profile.database;
        n.schema = workSchema;
        n.object = n.name = tblName;
        return n;
    };

    const CatalogNode dgNode = makeNode(tblDg);
    const CatalogNode csvNode = makeNode(tblCsv);

    // 1. DataGen 12 rows.
    const auto def = readTableDefinition(*db, entry.profile, dgNode, cancel, true);
    TableTask genTask;
    genTask.node = dgNode;
    genTask.action = TableAction::GenerateData;
    genTask.generation.sizeMode = GenerationSizeMode::Rows;
    genTask.generation.size = QStringLiteral("12");
    genTask.generation.seed = 42;
    genTask.generationRules = suggestedGenerationRules(def, kind);
    const auto genRes = runTableTask(entry.profile, genTask, cancel);
    QVERIFY2(genRes.error.isEmpty(),
             qPrintable(QStringLiteral("%1 GenerateData failed: %2").arg(entry.label, genRes.error)));
    QCOMPARE(queryCount(*db, QStringLiteral("SELECT COUNT(*) FROM %1").arg(qDg), cancel), qint64{12});

    // 2. JSON Export check.
    const auto qr = db->execute(
        QStringLiteral("SELECT %1, %2, %3 FROM %4 ORDER BY %1").arg(cId, cName, cScore, qDg),
        liveLimits(), cancel);
    QVERIFY2(qr.error.isEmpty() && int(qr.rows.size()) == 12, qPrintable(qr.error));
    const QByteArray jsonBytes = exportResult(qr, ResultExportFormat::Json, kind, tblDg);
    const QJsonDocument jsonDoc = QJsonDocument::fromJson(jsonBytes);
    QVERIFY2(jsonDoc.isObject() &&
                 int(jsonDoc.object().value(QStringLiteral("rows")).toArray().size()) == 12,
             qPrintable(entry.label + QStringLiteral(" JSON export did not contain 12 rows")));

    // 3. CSV Export + CSV Import round-trip.
    const QString csvPath = dir.filePath(QStringLiteral("roundtrip.csv"));
    TableTask expCsv;
    expCsv.node = dgNode;
    expCsv.action = TableAction::ExportCsv;
    expCsv.path = csvPath;
    expCsv.maxRows = 200;
    const auto expRes = runTableTask(entry.profile, expCsv, cancel);
    QVERIFY2(expRes.error.isEmpty() && QFileInfo(csvPath).size() > 0,
             qPrintable(QStringLiteral("%1 ExportCsv failed: %2").arg(entry.label, expRes.error)));

    TableTask impCsv;
    impCsv.node = csvNode;
    impCsv.action = TableAction::ImportCsv;
    impCsv.path = csvPath;
    impCsv.maxRows = 200;
    const auto impRes = runTableTask(entry.profile, impCsv, cancel);
    QVERIFY2(impRes.error.isEmpty(),
             qPrintable(QStringLiteral("%1 ImportCsv failed: %2").arg(entry.label, impRes.error)));
    QCOMPARE(queryCount(*db, QStringLiteral("SELECT COUNT(*) FROM %1").arg(qCsv), cancel), qint64{12});

    // 4. SQL INSERT Export + executeSqlFileTask Restore round-trip.
    const QByteArray sqlBytes = exportInsertRows(qr, kind, workSchema, tblSql, cancel);
    QVERIFY2(!sqlBytes.trimmed().isEmpty(), qPrintable(entry.label + QStringLiteral(" exportInsertRows empty")));
    const QString sqlPath = dir.filePath(QStringLiteral("restore.sql"));
    QFile sqlFile(sqlPath);
    QVERIFY(sqlFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(sqlFile.write(sqlBytes), qint64(sqlBytes.size()));
    sqlFile.close();

    SqlFileTask sqlTask;
    sqlTask.files = QStringList{sqlPath};
    sqlTask.schema = (kind == DatabaseKind::MySQL) ? QString{} : workSchema;
    const auto restoreRes = executeSqlFileTask(entry.profile, sqlTask, {cancel, {}});
    QVERIFY2(restoreRes.error.isEmpty(),
             qPrintable(QStringLiteral("%1 executeSqlFileTask restore failed: %2").arg(entry.label, restoreRes.error)));
    QCOMPARE(queryCount(*db, QStringLiteral("SELECT COUNT(*) FROM %1").arg(qSql), cancel), qint64{12});

    qInfo().noquote() << QStringLiteral("[BIZ-EXPORT-RESTORE PASS] %1 (datagen=12 json=12 csv_rt=12 sql_rt=12)")
                             .arg(entry.label);
}

} // namespace

class LiveBusinessOpsTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        installCompareRuntimeHooks();
        installDatagenRuntimeHooks();
    }

    void business01SchemaAndDataSync() {
        const auto engines = collectConfiguredEngines();
        if (engines.isEmpty())
            QSKIP("No live-db ports configured for business01SchemaAndDataSync");
        for (int i = 0; i < int(engines.size()); ++i)
            runSchemaAndDataSyncForEngine(engines.at(i));
    }

    void business02DbaMonitorLocksExplain() {
        const auto engines = collectConfiguredEngines();
        if (engines.isEmpty())
            QSKIP("No live-db ports configured for business02DbaMonitorLocksExplain");
        for (int i = 0; i < int(engines.size()); ++i)
            runDbaMonitorLocksExplainForEngine(engines.at(i));
    }

    void business03DumpExportImportDataGen() {
        const auto engines = collectConfiguredEngines();
        if (engines.isEmpty())
            QSKIP("No live-db ports configured for business03DumpExportImportDataGen");
        for (int i = 0; i < int(engines.size()); ++i)
            runDumpExportImportDataGenForEngine(engines.at(i));
    }

    void business04CrossDbFederatedJoin() {
        const auto pgOpt = loadEnvProfile("QUESAIL_LIVE_PG", DatabaseKind::PostgreSQL,
                                          QStringLiteral("postgres"), QStringLiteral("postgres"));
        const auto myOpt = loadEnvProfile("QUESAIL_LIVE_MYSQL", DatabaseKind::MySQL,
                                          QStringLiteral("root"), QStringLiteral("quesail"));
        if (!pgOpt.has_value() && !myOpt.has_value())
            QSKIP("Set QUESAIL_LIVE_PG_PORT or QUESAIL_LIVE_MYSQL_PORT for live federated query test");

        const Cancellation cancel = cancellation();
        const QString tag = uniqueTag();
        const QString usersTbl = QStringLiteral("qfed_users_") + tag;
        const QString ordersTbl = QStringLiteral("qfed_orders_") + tag;

        const auto bigIntType = std::make_shared<const sc::SqlType>(
            *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "BIGINT"));
        const auto textType = std::make_shared<const sc::SqlType>(
            *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "TEXT"));

        if (pgOpt.has_value() && myOpt.has_value()) {
            auto pgDb = connectDatabase(*pgOpt);
            auto myDb = connectDatabase(*myOpt);
            QVERIFY2(pgDb && pgDb->healthy() && myDb && myDb->healthy(),
                     "PostgreSQL or MySQL federated connect unhealthy");

            const auto cleanup = qScopeGuard([&] {
                execBestEffort(*pgDb, QStringLiteral("DROP TABLE IF EXISTS \"public\".\"%1\"").arg(usersTbl), cancel);
                execBestEffort(*myDb, QStringLiteral("DROP TABLE IF EXISTS `%1`.`%2`").arg(myOpt->database, ordersTbl), cancel);
            });

            execMustSucceed(*pgDb,
                            QStringLiteral("CREATE TABLE \"public\".\"%1\" (id BIGINT PRIMARY KEY, name TEXT)").arg(usersTbl),
                            cancel);
            execMustSucceed(*pgDb,
                            QStringLiteral("INSERT INTO \"public\".\"%1\" VALUES (1, 'Alice'), (2, 'Bob'), (3, 'Carol')").arg(usersTbl),
                            cancel);
            execMustSucceed(*myDb,
                            QStringLiteral("CREATE TABLE `%1`.`%2` (id BIGINT PRIMARY KEY, user_id BIGINT, amount BIGINT)")
                                .arg(myOpt->database, ordersTbl),
                            cancel);
            execMustSucceed(*myDb,
                            QStringLiteral("INSERT INTO `%1`.`%2` VALUES (10, 1, 100), (11, 1, 250), (12, 2, 75)")
                                .arg(myOpt->database, ordersTbl),
                            cancel);

            sc::MemoryCatalog catalog;
            sc::TableDefinition uDef;
            uDef.database = "src_pg";
            uDef.schema = "public";
            uDef.name = usersTbl.toStdString();
            uDef.columns = {
                {"id", sc::ValueType::Integer, bigIntType},
                {"name", sc::ValueType::String, textType},
            };
            catalog.tables.push_back(std::move(uDef));

            sc::TableDefinition oDef;
            oDef.database = "src_my";
            oDef.schema = myOpt->database.toStdString();
            oDef.name = ordersTbl.toStdString();
            oDef.columns = {
                {"id", sc::ValueType::Integer, bigIntType},
                {"user_id", sc::ValueType::Integer, bigIntType},
                {"amount", sc::ValueType::Integer, bigIntType},
            };
            catalog.tables.push_back(std::move(oDef));

            const std::string sql = QStringLiteral(
                "SELECT u.name, o.amount AS total "
                "FROM src_pg.public.%1 u "
                "JOIN src_my.%2.%3 o ON u.id = o.user_id "
                "ORDER BY total DESC")
                                        .arg(usersTbl, myOpt->database, ordersTbl)
                                        .toStdString();

            const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &catalog,
                                              {"", "", sc::Dialect::PostgreSQL});
            QVERIFY2(compiled->ok(), "PostgreSQL x MySQL federated SQL compile failed");

            const std::vector<FederatedTableBinding> bindings = {
                {"src_pg", "public", usersTbl.toStdString(), DatabaseKind::PostgreSQL, pgDb.get(), QStringLiteral("public"), usersTbl},
                {"src_my", myOpt->database.toStdString(), ordersTbl.toStdString(), DatabaseKind::MySQL, myDb.get(), myOpt->database, ordersTbl},
            };
            const auto interp = executeFederatedQuery(compiled->model, bindings, cancel);
            QVERIFY2(interp.ok(), opt::dumpInterpretation(interp).c_str());
            QCOMPARE(interp.rows.size(), std::size_t{3});
            QCOMPARE(std::string(std::get<opt::LocalText>(interp.rows[0][0]).utf8()), std::string("Alice"));
            QCOMPARE(std::get<std::int64_t>(interp.rows[0][1]), std::int64_t{250});
            QCOMPARE(std::string(std::get<opt::LocalText>(interp.rows[1][0]).utf8()), std::string("Alice"));
            QCOMPARE(std::get<std::int64_t>(interp.rows[1][1]), std::int64_t{100});
            QCOMPARE(std::string(std::get<opt::LocalText>(interp.rows[2][0]).utf8()), std::string("Bob"));
            QCOMPARE(std::get<std::int64_t>(interp.rows[2][1]), std::int64_t{75});
            qInfo().noquote() << QStringLiteral("[BIZ-FEDERATED PASS] PostgreSQL x MySQL (3 joined rows verified)");
            return;
        }

        // Fallback: pair the single configured server with an ephemeral SQLite DB.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqlitePath = dir.filePath(QStringLiteral("fed.sqlite"));
        {
            QFile f(sqlitePath);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        ConnectionProfile sqProf;
        sqProf.driver = DatabaseKind::SQLite;
        sqProf.database = sqlitePath;
        auto sqDb = connectDatabase(sqProf);
        QVERIFY(sqDb && sqDb->healthy());

        if (pgOpt.has_value()) {
            auto pgDb = connectDatabase(*pgOpt);
            QVERIFY(pgDb && pgDb->healthy());
            const auto cleanup = qScopeGuard([&] {
                execBestEffort(*pgDb, QStringLiteral("DROP TABLE IF EXISTS \"public\".\"%1\"").arg(usersTbl), cancel);
            });
            execMustSucceed(*pgDb, QStringLiteral("CREATE TABLE \"public\".\"%1\" (id BIGINT PRIMARY KEY, name TEXT)").arg(usersTbl), cancel);
            execMustSucceed(*pgDb, QStringLiteral("INSERT INTO \"public\".\"%1\" VALUES (1, 'Alice'), (2, 'Bob')").arg(usersTbl), cancel);
            execMustSucceed(*sqDb, QStringLiteral("CREATE TABLE %1 (id INTEGER PRIMARY KEY, user_id INTEGER, amount INTEGER)").arg(ordersTbl), cancel);
            execMustSucceed(*sqDb, QStringLiteral("INSERT INTO %1 VALUES (10, 1, 100), (11, 1, 250), (12, 2, 75)").arg(ordersTbl), cancel);

            sc::MemoryCatalog catalog;
            sc::TableDefinition uDef;
            uDef.database = "src_pg";
            uDef.schema = "public";
            uDef.name = usersTbl.toStdString();
            uDef.columns = {{"id", sc::ValueType::Integer, bigIntType}, {"name", sc::ValueType::String, textType}};
            catalog.tables.push_back(std::move(uDef));
            sc::TableDefinition oDef;
            oDef.database = "src_sq";
            oDef.schema = "main";
            oDef.name = ordersTbl.toStdString();
            oDef.columns = {{"id", sc::ValueType::Integer, bigIntType}, {"user_id", sc::ValueType::Integer, bigIntType}, {"amount", sc::ValueType::Integer, bigIntType}};
            catalog.tables.push_back(std::move(oDef));

            const std::string sql = QStringLiteral("SELECT u.name, o.amount AS total FROM src_pg.public.%1 u JOIN src_sq.main.%2 o ON u.id = o.user_id ORDER BY total DESC")
                                        .arg(usersTbl, ordersTbl).toStdString();
            const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &catalog, {"", "", sc::Dialect::PostgreSQL});
            QVERIFY(compiled->ok());
            const std::vector<FederatedTableBinding> bindings = {
                {"src_pg", "public", usersTbl.toStdString(), DatabaseKind::PostgreSQL, pgDb.get(), QStringLiteral("public"), usersTbl},
                {"src_sq", "main", ordersTbl.toStdString(), DatabaseKind::SQLite, sqDb.get(), QStringLiteral("main"), ordersTbl},
            };
            const auto interp = executeFederatedQuery(compiled->model, bindings, cancel);
            QVERIFY2(interp.ok(), opt::dumpInterpretation(interp).c_str());
            QCOMPARE(interp.rows.size(), std::size_t{3});
            QCOMPARE(std::get<std::int64_t>(interp.rows[0][1]), std::int64_t{250});
        } else {
            auto myDb = connectDatabase(*myOpt);
            QVERIFY(myDb && myDb->healthy());
            const auto cleanup = qScopeGuard([&] {
                execBestEffort(*myDb, QStringLiteral("DROP TABLE IF EXISTS `%1`.`%2`").arg(myOpt->database, ordersTbl), cancel);
            });
            execMustSucceed(*sqDb, QStringLiteral("CREATE TABLE %1 (id INTEGER PRIMARY KEY, name TEXT)").arg(usersTbl), cancel);
            execMustSucceed(*sqDb, QStringLiteral("INSERT INTO %1 VALUES (1, 'Alice'), (2, 'Bob')").arg(usersTbl), cancel);
            execMustSucceed(*myDb, QStringLiteral("CREATE TABLE `%1`.`%2` (id BIGINT PRIMARY KEY, user_id BIGINT, amount BIGINT)").arg(myOpt->database, ordersTbl), cancel);
            execMustSucceed(*myDb, QStringLiteral("INSERT INTO `%1`.`%2` VALUES (10, 1, 100), (11, 1, 250), (12, 2, 75)").arg(myOpt->database, ordersTbl), cancel);

            sc::MemoryCatalog catalog;
            sc::TableDefinition uDef;
            uDef.database = "src_sq";
            uDef.schema = "main";
            uDef.name = usersTbl.toStdString();
            uDef.columns = {{"id", sc::ValueType::Integer, bigIntType}, {"name", sc::ValueType::String, textType}};
            catalog.tables.push_back(std::move(uDef));
            sc::TableDefinition oDef;
            oDef.database = "src_my";
            oDef.schema = myOpt->database.toStdString();
            oDef.name = ordersTbl.toStdString();
            oDef.columns = {{"id", sc::ValueType::Integer, bigIntType}, {"user_id", sc::ValueType::Integer, bigIntType}, {"amount", sc::ValueType::Integer, bigIntType}};
            catalog.tables.push_back(std::move(oDef));

            const std::string sql = QStringLiteral("SELECT u.name, o.amount AS total FROM src_sq.main.%1 u JOIN src_my.%2.%3 o ON u.id = o.user_id ORDER BY total DESC")
                                        .arg(usersTbl, myOpt->database, ordersTbl).toStdString();
            const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &catalog, {"", "", sc::Dialect::PostgreSQL});
            QVERIFY(compiled->ok());
            const std::vector<FederatedTableBinding> bindings = {
                {"src_sq", "main", usersTbl.toStdString(), DatabaseKind::SQLite, sqDb.get(), QStringLiteral("main"), usersTbl},
                {"src_my", myOpt->database.toStdString(), ordersTbl.toStdString(), DatabaseKind::MySQL, myDb.get(), myOpt->database, ordersTbl},
            };
            const auto interp = executeFederatedQuery(compiled->model, bindings, cancel);
            QVERIFY2(interp.ok(), opt::dumpInterpretation(interp).c_str());
            QCOMPARE(interp.rows.size(), std::size_t{3});
            QCOMPARE(std::get<std::int64_t>(interp.rows[0][1]), std::int64_t{250});
        }
    }

    void business05SessionLanguageStateSync() {
        const auto engines = collectConfiguredEngines();
        if (engines.isEmpty())
            QSKIP("No live-db ports configured for business05SessionLanguageStateSync");
        const Cancellation cancel = cancellation();
        for (int i = 0; i < int(engines.size()); ++i) {
            const auto &entry = engines.at(i);
            const DatabaseKind kind = entry.profile.driver;
            auto db = connectDatabase(entry.profile);
            QVERIFY2(db && db->healthy(), qPrintable(entry.label + QStringLiteral(" connect unhealthy")));

            if (kind == DatabaseKind::MySQL) {
                execMustSucceed(*db,
                                QStringLiteral("SET SESSION sql_mode = CONCAT_WS(',', NULLIF(@@sql_mode, ''), 'ANSI_QUOTES', 'PIPES_AS_CONCAT')"),
                                cancel);
                const auto st = probeSessionLanguageState(*db, kind, cancel);
                QCOMPARE(st.mysqlAnsiQuotes, std::optional<bool>(true));
                QCOMPARE(st.mysqlPipesAsConcat, std::optional<bool>(true));
                sc::LanguageOptions opts;
                applySessionLanguageState(opts, st, kind);
                const auto compiled = sc::compile(sc::Dialect::MySQL, "SELECT \"a\" || \"b\" FROM \"t\"", opts);
                QVERIFY2(compiled->ok(), "MySQL live-synced ANSI_QUOTES + PIPES_AS_CONCAT compile failed");
                qInfo().noquote() << QStringLiteral("[BIZ-SESSION-SYNC PASS] MySQL (sql_mode=%1)").arg(st.mysqlSqlMode);
            } else if (kind == DatabaseKind::PostgreSQL) {
                const auto st = probeSessionLanguageState(*db, kind, cancel);
                QVERIFY2(st.installedExtensions.contains(QStringLiteral("plpgsql")),
                         "PostgreSQL live session probe missing plpgsql extension");
                qInfo().noquote() << QStringLiteral("[BIZ-SESSION-SYNC PASS] PostgreSQL (extensions=%1)")
                                         .arg(st.installedExtensions.join(QLatin1Char(',')));
            } else if (kind == DatabaseKind::OpenGauss) {
                const auto st = probeSessionLanguageState(*db, kind, cancel);
                QVERIFY2(st.openGaussMode.has_value(), "openGauss live session probe missing openGaussMode");
                qInfo().noquote() << QStringLiteral("[BIZ-SESSION-SYNC PASS] openGauss (mode=%1)")
                                         .arg(QString::fromUtf8(sc::openGaussModeName(*st.openGaussMode).data()));
            } else if (kind == DatabaseKind::Dameng) {
                const auto st = probeSessionLanguageState(*db, kind, cancel);
                QVERIFY2(st.damengCompatibleMode.has_value(), "Dameng live session probe missing COMPATIBLE_MODE");
                qInfo().noquote() << QStringLiteral("[BIZ-SESSION-SYNC PASS] Dameng (COMPATIBLE_MODE=%1)")
                                         .arg(*st.damengCompatibleMode);
            }
        }
    }
};

QTEST_GUILESS_MAIN(LiveBusinessOpsTest)
#include "live_business_ops_test.moc"
