// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "top10_golden_live_report.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/namespace_rename.hpp"
#include "quesail/object_management.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_service.hpp"
#include "quesail/result_profiler.hpp"
#include "quesail/server_dashboard.hpp"
#include "quesail/table_design.hpp"

#include <QBuffer>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QThread>
#include <cmath>
#include <thread>

namespace quesail::test::golden {

inline void markExtendedJourneysNa(GoldenReportGuard& guard) {
    guard.report.setJourney(QStringLiteral("objects_programmable"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("tx_cancel_limits"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("types_identifiers"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("dump_restore_ops"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("rename_preflight_cross_mig"), QStringLiteral("na"), 0);
}

inline QString createTypedTableDdl(DatabaseKind kind, const QString& qTbl) {
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qDec = quoteIdentifier(QStringLiteral("dec_val"), kind);
    const QString qTxt = quoteIdentifier(QStringLiteral("txt_utf8"), kind);
    const QString qJson = quoteIdentifier(QStringLiteral("json_txt"), kind);
    if (kind == DatabaseKind::ClickHouse) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 Int32, %3 Decimal(18, 6), %4 String, %5 String) "
            "ENGINE = MergeTree() ORDER BY %2")
            .arg(qTbl, qId, qDec, qTxt, qJson);
    }
    if (isAnalyticalMySql(kind)) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INT NOT NULL, %3 DECIMAL(18,6), %4 VARCHAR(128), %5 VARCHAR(256)) "
            "UNIQUE KEY(%2) DISTRIBUTED BY HASH(%2) BUCKETS 1 "
            "PROPERTIES (\"replication_num\" = \"1\")")
            .arg(qTbl, qId, qDec, qTxt, qJson);
    }
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INT PRIMARY KEY, %3 DECIMAL(18,6), %4 NVARCHAR(128), %5 NVARCHAR(256))")
            .arg(qTbl, qId, qDec, qTxt, qJson);
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INTEGER PRIMARY KEY, %3 DECIMAL(18,6), %4 VARCHAR2(128), %5 VARCHAR2(256))")
            .arg(qTbl, qId, qDec, qTxt, qJson);
    }
    return QStringLiteral(
        "CREATE TABLE %1 (%2 INT PRIMARY KEY, %3 DECIMAL(18,6), %4 VARCHAR(128), %5 TEXT)")
        .arg(qTbl, qId, qDec, qTxt, qJson);
}

inline void verifyExtendedSqlGoldenJourneys(Database& db,
                                              const GoldenEngineSpec& spec,
                                              const ConnectionProfile& scoped,
                                              const QString& schema,
                                              const QString& tag,
                                              const QString& tblA,
                                              const CatalogNode& nodeA,
                                              GoldenReportGuard& guard) {
    Q_UNUSED(spec);
    const Cancellation cancel = cancellation();
    const DatabaseKind kind = scoped.driver;
    const bool upper = usesOracleSql(kind) || kind == DatabaseKind::Dameng;
    const QString qTblA = nodeA.schema.trimmed().isEmpty()
        ? quoteIdentifier(tblA, kind)
        : quoteIdentifier(nodeA.schema.trimmed(), kind) + QLatin1Char('.') + quoteIdentifier(tblA, kind);
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qLabel = quoteIdentifier(QStringLiteral("label"), kind);
    const QString qAmount = quoteIdentifier(QStringLiteral("amount"), kind);
    const QString qNote = quoteIdentifier(QStringLiteral("note"), kind);

    QueryLimits lim;
    lim.maxRows = 500;
    lim.maxBytes = 4 * 1024 * 1024;
    lim.maxCellBytes = 65536;

    auto execSafe = [&](const QString& sql) {
        try {
            (void)db.execute(sql, lim, cancel);
        } catch (const std::exception&) {
        }
    };

    auto runStep = [&](const QString& key, const std::function<QString()>& fn) {
        QElapsedTimer t;
        t.start();
        QString err;
        try {
            err = fn();
        } catch (const std::exception& ex) {
            err = QString::fromUtf8(ex.what());
        }
        guard.report.setJourney(key, err.isEmpty() ? QStringLiteral("pass") : QStringLiteral("fail"),
                                t.elapsed(), err);
    };

    // J7: objects_programmable (View + catalog/DDL + secondary Index on relational engines)
    runStep(QStringLiteral("objects_programmable"), [&]() -> QString {
        const QString viewName = upper ? (QStringLiteral("V_G10_") + tag.toUpper())
                                       : (QStringLiteral("v_g10_") + tag);
        const QString qView = schema.trimmed().isEmpty()
            ? quoteIdentifier(viewName, kind)
            : quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + quoteIdentifier(viewName, kind);
        const QString idxName = upper ? (QStringLiteral("IDX_G10_") + tag.toUpper())
                                      : (QStringLiteral("idx_g10_") + tag);
        const QString qIdx = quoteIdentifier(idxName, kind);
        const bool testIndex = kind != DatabaseKind::ClickHouse && !isAnalyticalMySql(kind);

        const auto cleanup = qScopeGuard([&] {
            execSafe(QStringLiteral("DROP VIEW %1").arg(qView));
            if (testIndex) {
                if (isMySqlFamily(kind) || kind == DatabaseKind::OceanBase || kind == DatabaseKind::SQLServer)
                    execSafe(QStringLiteral("DROP INDEX %1 ON %2").arg(qIdx, qTblA));
                else
                    execSafe(QStringLiteral("DROP INDEX %1").arg(
                        schema.trimmed().isEmpty()
                            ? qIdx
                            : quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + qIdx));
            }
        });

        const QString createViewSql = QStringLiteral("CREATE VIEW %1 AS SELECT %2, %3 FROM %4 WHERE %5 > 0")
                                          .arg(qView, qId, qLabel, qTblA, qAmount);
        const auto cv = db.execute(createViewSql, lim, cancel);
        if (!cv.error.isEmpty())
            return QStringLiteral("CREATE VIEW: ") + cv.error;

        CatalogNode viewsFolder;
        viewsFolder.kind = QStringLiteral("views");
        viewsFolder.database = scoped.database;
        viewsFolder.schema = schema;
        const auto cat = loadCatalog(db, scoped, viewsFolder, cancel);
        if (!cat.error.isEmpty())
            return QStringLiteral("loadCatalog(views): ") + cat.error;
        bool foundView = false;
        for (int i = 0; i < int(cat.nodes.size()); ++i) {
            if (cat.nodes.at(i).object.compare(viewName, Qt::CaseInsensitive) == 0) {
                foundView = true;
                break;
            }
        }
        if (!foundView)
            return QStringLiteral("view %1 missing in loadCatalog").arg(viewName);

        CatalogNode viewNode;
        viewNode.kind = QStringLiteral("view");
        viewNode.database = scoped.database;
        viewNode.schema = schema;
        viewNode.object = viewNode.name = viewName;
        const QString viewDdl = readCatalogDdl(db, scoped, viewNode, CatalogDdl::Create, cancel);
        if (!viewDdl.contains(QStringLiteral("SELECT"), Qt::CaseInsensitive))
            return QStringLiteral("readCatalogDdl(view) missing SELECT");

        const auto vc = db.execute(QStringLiteral("SELECT COUNT(*) FROM %1").arg(qView), lim, cancel);
        if (!vc.error.isEmpty() || vc.rows.isEmpty())
            return QStringLiteral("SELECT COUNT(*) FROM view failed: ") + vc.error;

        if (testIndex) {
            const QString idxTbl = (kind == DatabaseKind::SQLite) ? quoteIdentifier(tblA, kind) : qTblA;
            const QString createIdxSql = QStringLiteral("CREATE INDEX %1 ON %2 (%3)").arg(qIdx, idxTbl, qLabel);
            const auto ci = db.execute(createIdxSql, lim, cancel);
            if (!ci.error.isEmpty())
                return QStringLiteral("CREATE INDEX: ") + ci.error;
        }
        return {};
    });

    // J8: tx_cancel_limits (Rollback + QueryLimits + Cancellation on MySQL/PG)
    runStep(QStringLiteral("tx_cancel_limits"), [&]() -> QString {
        const bool supportsTx = kind != DatabaseKind::ClickHouse && !isAnalyticalMySql(kind);
        const auto cleanup = qScopeGuard([&] {
            if (supportsTx)
                execSafe(QStringLiteral("DELETE FROM %1 WHERE %2 = 9999").arg(qTblA, qId));
        });

        if (supportsTx) {
            QString beginSql;
            if (isMySqlFamily(kind) || kind == DatabaseKind::OceanBase)
                beginSql = QStringLiteral("START TRANSACTION");
            else if (kind == DatabaseKind::SQLServer)
                beginSql = QStringLiteral("BEGIN TRANSACTION");
            else if (!usesOracleSql(kind) && kind != DatabaseKind::Dameng)
                beginSql = QStringLiteral("BEGIN");

            bool txStarted = false;
            if (!beginSql.isEmpty()) {
                const auto br = db.execute(beginSql, lim, cancel);
                if (!br.error.isEmpty())
                    return QStringLiteral("BEGIN failed: ") + br.error;
                txStarted = true;
            }
            if (txStarted) {
                const auto ir = db.execute(
                    QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (9999, 'tx_rb', 1.0, 'tmp')")
                        .arg(qTblA, qId, qLabel, qAmount, qNote),
                    lim, cancel);
                if (!ir.error.isEmpty()) {
                    execSafe(QStringLiteral("ROLLBACK"));
                    return QStringLiteral("TX INSERT failed: ") + ir.error;
                }
                const auto rr = db.execute(QStringLiteral("ROLLBACK"), lim, cancel);
                if (!rr.error.isEmpty())
                    return QStringLiteral("ROLLBACK failed: ") + rr.error;
                const auto chk = db.execute(
                    QStringLiteral("SELECT COUNT(*) FROM %1 WHERE %2 = 9999").arg(qTblA, qId),
                    lim, cancel);
                if (!chk.error.isEmpty() || chk.rows.isEmpty())
                    return QStringLiteral("rollback verify query failed: ") + chk.error;
                if (chk.rows.at(0).value(0).toInt() != 0)
                    return QStringLiteral("ROLLBACK did not revert inserted row 9999");
            }
        }

        QueryLimits tight;
        tight.maxRows = 1;
        tight.maxBytes = 65536;
        tight.maxCellBytes = 16;
        const auto lr = db.execute(QStringLiteral("SELECT * FROM %1").arg(qTblA), tight, cancel);
        if (!lr.error.isEmpty())
            return QStringLiteral("QueryLimits probe failed: ") + lr.error;
        if (int(lr.rows.size()) > 1)
            return QStringLiteral("QueryLimits maxRows=1 returned %1 rows").arg(int(lr.rows.size()));

        if (kind == DatabaseKind::MySQL || kind == DatabaseKind::PostgreSQL) {
            const Cancellation bgCancel = cancellation();
            const QString sleepSql = kind == DatabaseKind::MySQL
                ? QStringLiteral("SELECT SLEEP(5)")
                : QStringLiteral("SELECT pg_sleep(5)");
            QElapsedTimer ct;
            ct.start();
            bool finished = false;
            bool wasCancelled = false;
            QString bgErr;
            std::thread worker([&] {
                try {
                    auto bgDb = connectDatabase(scoped);
                    if (!bgDb || !bgDb->healthy()) {
                        bgErr = QStringLiteral("cancel worker connect unhealthy");
                        return;
                    }
                    const auto sr = bgDb->execute(sleepSql, lim, bgCancel);
                    wasCancelled = sr.cancelled;
                    bgErr = sr.error;
                    finished = true;
                } catch (const std::exception& ex) {
                    bgErr = QString::fromUtf8(ex.what());
                    finished = true;
                }
            });
            QThread::msleep(250);
            bgCancel->store(true);
            worker.join();
            const qint64 elapsed = ct.elapsed();
            if (!finished || elapsed > 3800)
                return QStringLiteral("cancel probe took %1ms (finished=%2)").arg(elapsed).arg(finished ? 1 : 0);
            if (!wasCancelled && bgErr.isEmpty())
                return QStringLiteral("sleep query was not cancelled");
        }
        return {};
    });

    // J9: types_identifiers (Decimal precision, UTF-8/quotes, JSON string round-trip)
    runStep(QStringLiteral("types_identifiers"), [&]() -> QString {
        const QString tName = upper ? (QStringLiteral("Q_G10_T_") + tag.toUpper())
                                    : (QStringLiteral("q_g10_t_") + tag);
        const QString qT = schema.trimmed().isEmpty()
            ? quoteIdentifier(tName, kind)
            : quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + quoteIdentifier(tName, kind);
        const auto cleanup = qScopeGuard([&] {
            execSafe(QStringLiteral("DROP TABLE %1").arg(qT));
        });

        const auto ct = db.execute(createTypedTableDdl(kind, qT), lim, cancel);
        if (!ct.error.isEmpty())
            return QStringLiteral("CREATE typed table: ") + ct.error;

        const QString txtLit = (kind == DatabaseKind::SQLServer)
            ? QStringLiteral("N'中文''引号_UTF8'")
            : QStringLiteral("'中文''引号_UTF8'");
        const QString insSql = QStringLiteral(
            "INSERT INTO %1 (%2, %3, %4, %5) VALUES (1, 1234567890.123456, %6, '{\"k\":\"v\",\"n\":1}')")
            .arg(qT,
                 quoteIdentifier(QStringLiteral("id"), kind),
                 quoteIdentifier(QStringLiteral("dec_val"), kind),
                 quoteIdentifier(QStringLiteral("txt_utf8"), kind),
                 quoteIdentifier(QStringLiteral("json_txt"), kind),
                 txtLit);
        const auto ir = db.execute(insSql, lim, cancel);
        if (!ir.error.isEmpty())
            return QStringLiteral("INSERT typed row: ") + ir.error;

        CatalogNode tNode;
        tNode.kind = QStringLiteral("table");
        tNode.database = scoped.database;
        tNode.schema = schema;
        tNode.object = tNode.name = tName;
        DataPageRequest req;
        req.node = tNode;
        req.pageSize = 20;
        req.refreshSchema = true;
        const auto page = readDataPage(scoped, req, cancel);
        if (!page.error.isEmpty())
            return QStringLiteral("readDataPage(typed): ") + page.error;
        if (int(page.result.rows.size()) != 1)
            return QStringLiteral("expected 1 typed row, got %1").arg(int(page.result.rows.size()));

        int decIdx = -1, txtIdx = -1, jsonIdx = -1;
        for (int i = 0; i < int(page.schema.columns.size()); ++i) {
            const QString cn = page.schema.columns.at(i).name;
            if (cn.compare(QStringLiteral("dec_val"), Qt::CaseInsensitive) == 0) decIdx = i;
            else if (cn.compare(QStringLiteral("txt_utf8"), Qt::CaseInsensitive) == 0) txtIdx = i;
            else if (cn.compare(QStringLiteral("json_txt"), Qt::CaseInsensitive) == 0) jsonIdx = i;
        }
        if (decIdx < 0 || txtIdx < 0 || jsonIdx < 0)
            return QStringLiteral("typed columns missing in schema");
        const auto row = page.result.rows.at(0);
        const double dv = row.value(decIdx).toDouble();
        if (std::abs(dv - 1234567890.123456) > 1e-4)
            return QStringLiteral("DECIMAL precision mismatch: %1").arg(row.value(decIdx).toString());
        if (row.value(txtIdx).toString() != QStringLiteral("中文'引号_UTF8"))
            return QStringLiteral("UTF-8/quote mismatch: %1").arg(row.value(txtIdx).toString());
        if (!row.value(jsonIdx).toString().contains(QStringLiteral("\"k\"")))
            return QStringLiteral("JSON text mismatch: %1").arg(row.value(jsonIdx).toString());
        return {};
    });

    // J10: dump_restore_ops (Dump->Restore + Explain + Dashboard + ResultProfiler)
    runStep(QStringLiteral("dump_restore_ops"), [&]() -> QString {
        QBuffer buf;
        if (!buf.open(QIODevice::WriteOnly))
            return QStringLiteral("QBuffer open failed");
        writeCatalogBatchSql(scoped, QVector<CatalogNode>{nodeA}, std::nullopt, buf, {cancel, {}});
        QString dumped = QString::fromUtf8(buf.data());
        if (!dumped.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive))
            return QStringLiteral("dump missing CREATE TABLE");

        const QString rName = upper ? (QStringLiteral("Q_G10_R_") + tag.toUpper())
                                    : (QStringLiteral("q_g10_r_") + tag);
        const QString qR = schema.trimmed().isEmpty()
            ? quoteIdentifier(rName, kind)
            : quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + quoteIdentifier(rName, kind);
        const auto cleanup = qScopeGuard([&] {
            execSafe(QStringLiteral("DROP TABLE %1").arg(qR));
        });

        QString restoreSql = dumped;
        restoreSql.replace(tblA, rName, Qt::CaseInsensitive);
        if (kind == DatabaseKind::SQLServer) {
            restoreSql.remove(QRegularExpression(
                QStringLiteral("\\bCONSTRAINT\\s+\\[PK__[^\\]]+\\]\\s+"),
                QRegularExpression::CaseInsensitiveOption));
        }
        const QStringList stmts = restoreSql.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        int executedCreate = 0;
        for (int i = 0; i < int(stmts.size()); ++i) {
            const QString s = stmts.at(i).trimmed();
            if (s.isEmpty() || !s.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive))
                continue;
            const auto rr = db.execute(s, lim, cancel);
            if (!rr.error.isEmpty())
                return QStringLiteral("restore CREATE TABLE failed: ") + rr.error;
            ++executedCreate;
        }
        if (executedCreate == 0)
            return QStringLiteral("no CREATE TABLE statement executed during restore");

        CatalogNode rNode = nodeA;
        rNode.object = rNode.name = rName;
        const auto origDef = readTableDefinition(db, scoped, nodeA, cancel, false);
        const auto restDef = readTableDefinition(db, scoped, rNode, cancel, false);
        if (int(origDef.columns.size()) != int(restDef.columns.size()))
            return QStringLiteral("restored column count mismatch (%1 vs %2)")
                .arg(int(restDef.columns.size())).arg(int(origDef.columns.size()));

        const QString selSql = QStringLiteral("SELECT * FROM %1").arg(qTblA);
        if (statementSupportsExecutionPlan(kind, selSql)) {
            const QString planSchema = (isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
                                        kind == DatabaseKind::SQLite || kind == DatabaseKind::ClickHouse ||
                                        kind == DatabaseKind::SQLServer)
                ? QString()
                : schema;
            const auto planRes = readQueryPlan(scoped, selSql, lim, cancel, {}, planSchema);
            if (!planRes.error.isEmpty() || planRes.rows.isEmpty())
                return QStringLiteral("readQueryPlan failed: ") + planRes.error;
        }

        if (supportsServerDashboard(kind) && kind != DatabaseKind::SQLite) {
            const auto dash = collectServerDashboardSnapshot(scoped, {}, cancel);
            if (!dash.error.isEmpty())
                return QStringLiteral("collectServerDashboardSnapshot: ") + dash.error;
            if (dash.kpiCards.isEmpty() && dash.statusVariables.isEmpty())
                return QStringLiteral("dashboard snapshot returned empty KPIs and vars");
        }

        const auto sample = db.execute(selSql, lim, cancel);
        if (!sample.error.isEmpty())
            return QStringLiteral("profiler sample query failed: ") + sample.error;
        const auto prof = computeDatasetProfile(sample);
        if (prof.columnCount < 4 || prof.totalRows <= 0 || prof.avgFillRatePercent <= 0.0)
            return QStringLiteral("computeDatasetProfile unexpected metrics (cols=%1 rows=%2 fill=%3)")
                .arg(prof.columnCount).arg(prof.totalRows).arg(prof.avgFillRatePercent);
        return {};
    });

    // J11: rename_preflight_cross_mig (dry-run namespace rename preflight)
    runStep(QStringLiteral("rename_preflight_cross_mig"), [&]() -> QString {
        const NamespaceKind nsKind = (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::SQLite)
            ? NamespaceKind::Database
            : NamespaceKind::Schema;
        const auto strategies = supportedNamespaceRenameStrategies(kind, nsKind);
        if (strategies.isEmpty())
            return {};
        const QString oldNs = (nsKind == NamespaceKind::Database) ? scoped.database : schema;
        if (oldNs.trimmed().isEmpty())
            return {};
        NamespaceRenameRequest req;
        req.profile = scoped;
        req.kind = nsKind;
        req.oldName = oldNs;
        req.newName = upper ? (QStringLiteral("Q_REN_") + tag.toUpper())
                            : (QStringLiteral("q_ren_") + tag);
        req.strategy = strategies.at(0);
        const auto pf = inspectNamespaceRenamePreflight(req, cancel);
        if (!pf.error.isEmpty())
            return QStringLiteral("inspectNamespaceRenamePreflight: ") + pf.error;
        return {};
    });
}

} // namespace quesail::test::golden
