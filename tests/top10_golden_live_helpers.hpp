// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "top10_golden_live_extended.hpp"
#include "top10_golden_live_report.hpp"
#include "quesail/catalog.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/object_management.hpp"
#include "quesail/query_service.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"

#include <QBuffer>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>
#include <sqlite3.h>

namespace quesail::test::golden {

inline QString uniqueTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
}

inline QString qualifyTable(DatabaseKind kind, const QString& schema, const QString& table) {
    const QString qt = quoteIdentifier(table, kind);
    const QString s = schema.trimmed();
    return s.isEmpty() ? qt : quoteIdentifier(s, kind) + QLatin1Char('.') + qt;
}

inline QString resolveSchema(const GoldenEngineSpec& spec, const ConnectionProfile& profile) {
    const QString envSchema = envWithLegacy(spec.envPrefix, spec.legacyEnvPrefix, "_SCHEMA");
    if (!envSchema.trimmed().isEmpty())
        return envSchema.trimmed();
    if (usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng)
        return profile.user.trimmed().toUpper();
    if (isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver))
        return profile.database.trimmed();
    return QString::fromUtf8(spec.defaultSchema);
}

inline QueryLimits goldenLimits() {
    QueryLimits lim;
    lim.maxRows = 500;
    lim.maxBytes = 4 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

inline void execBestEffort(Database& db, const QString& sql, const Cancellation& cancel) {
    try {
        (void)db.execute(sql, goldenLimits(), cancel);
    } catch (const std::exception&) {
    }
}

inline QString createGoldenTableDdl(DatabaseKind kind, const QString& qTbl, bool withExtraTag = false) {
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qLabel = quoteIdentifier(QStringLiteral("label"), kind);
    const QString qAmount = quoteIdentifier(QStringLiteral("amount"), kind);
    const QString qNote = quoteIdentifier(QStringLiteral("note"), kind);
    const QString qExtra = quoteIdentifier(QStringLiteral("extra_tag"), kind);
    if (kind == DatabaseKind::ClickHouse) {
        const QString extra = withExtraTag
            ? QStringLiteral(", %1 Nullable(String)").arg(qExtra)
            : QString();
        return QStringLiteral(
            "CREATE TABLE %1 (%2 Int32, %3 String, %4 Nullable(Float64), %5 Nullable(String)%6) "
            "ENGINE = MergeTree() ORDER BY %2")
            .arg(qTbl, qId, qLabel, qAmount, qNote, extra);
    }
    if (isAnalyticalMySql(kind)) {
        const QString extra = withExtraTag
            ? QStringLiteral(", %1 VARCHAR(32)").arg(qExtra)
            : QString();
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INT NOT NULL, %3 VARCHAR(64), %4 DOUBLE, %5 VARCHAR(128)%6) "
            "UNIQUE KEY(%2) DISTRIBUTED BY HASH(%2) BUCKETS 1 "
            "PROPERTIES (\"replication_num\" = \"1\")")
            .arg(qTbl, qId, qLabel, qAmount, qNote, extra);
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        const QString extra = withExtraTag
            ? QStringLiteral(", %1 VARCHAR(32)").arg(qExtra)
            : QString();
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INTEGER PRIMARY KEY, %3 VARCHAR(64), %4 DOUBLE PRECISION, %5 VARCHAR(128)%6)")
            .arg(qTbl, qId, qLabel, qAmount, qNote, extra);
    }
    if (kind == DatabaseKind::SQLServer) {
        const QString extra = withExtraTag
            ? QStringLiteral(", %1 NVARCHAR(32)").arg(qExtra)
            : QString();
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INT PRIMARY KEY, %3 NVARCHAR(64), %4 FLOAT, %5 NVARCHAR(128)%6)")
            .arg(qTbl, qId, qLabel, qAmount, qNote, extra);
    }
    const QString extra = withExtraTag
        ? QStringLiteral(", %1 VARCHAR(32)").arg(qExtra)
        : QString();
    return QStringLiteral(
        "CREATE TABLE %1 (%2 INT PRIMARY KEY, %3 VARCHAR(64), %4 DOUBLE PRECISION, %5 VARCHAR(128)%6)")
        .arg(qTbl, qId, qLabel, qAmount, qNote, extra);
}

inline QString dropGoldenTableDdl(DatabaseKind kind, const QString& qTbl) {
    if (usesOracleSql(kind))
        return QStringLiteral("DROP TABLE %1 PURGE").arg(qTbl);
    if (kind == DatabaseKind::Dameng)
        return QStringLiteral("DROP TABLE %1").arg(qTbl);
    if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Kingbase || kind == DatabaseKind::OpenGauss)
        return QStringLiteral("DROP TABLE IF EXISTS %1 CASCADE").arg(qTbl);
    return QStringLiteral("DROP TABLE IF EXISTS %1").arg(qTbl);
}

inline QString createDisposableSqliteSource(const QString& dirPath) {
    const QString dbPath = QDir(dirPath).filePath(QStringLiteral("g10_mig_src.sqlite"));
    sqlite3* handle = nullptr;
    if (sqlite3_open(dbPath.toUtf8().constData(), &handle) != SQLITE_OK)
        return {};
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard(handle, sqlite3_close);
    const char* sql =
        "CREATE TABLE mig_orders ("
        "  id INTEGER PRIMARY KEY,"
        "  title TEXT NOT NULL,"
        "  amount REAL"
        ");"
        "INSERT INTO mig_orders (id, title, amount) VALUES"
        "  (1, '订单A', 12.5),"
        "  (2, 'order-b', 25.0),"
        "  (3, 'order-c', 99.75);";
    if (sqlite3_exec(guard.get(), sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        return {};
    return dbPath;
}

inline int findColumnIndex(const TableDefinition& def, const QString& name) {
    for (int i = 0; i < int(def.columns.size()); ++i) {
        if (def.columns.at(i).name.compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

inline void verifySqlGoldenJourneys(Database& db,
                                      const GoldenEngineSpec& spec,
                                      const ConnectionProfile& baseProfile,
                                      const QString& schemaOverride,
                                      GoldenReportGuard& guard) {
    const Cancellation cancel = cancellation();
    const DatabaseKind kind = baseProfile.driver;
    QString schema = schemaOverride.isEmpty() ? resolveSchema(spec, baseProfile) : schemaOverride;
    const QString tag = uniqueTag();
    const bool upper = usesOracleSql(kind) || kind == DatabaseKind::Dameng;
    const QString tblA = upper ? (QStringLiteral("Q_G10_") + tag.toUpper()) : (QStringLiteral("q_g10_") + tag);
    const QString tblB = upper ? (QStringLiteral("Q_G10_B_") + tag.toUpper()) : (QStringLiteral("q_g10_b_") + tag);
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qLabel = quoteIdentifier(QStringLiteral("label"), kind);
    const QString qAmount = quoteIdentifier(QStringLiteral("amount"), kind);
    const QString qNote = quoteIdentifier(QStringLiteral("note"), kind);

    ConnectionProfile scoped = baseProfile;
    QString activeDb = scoped.database;
    QString dropTempDbSql;
    if (isAnalyticalMySql(kind) && activeDb.isEmpty()) {
        activeDb = QStringLiteral("q_g10_db_") + tag;
        schema = activeDb;
        scoped.database = activeDb;
        execBestEffort(db, QStringLiteral("CREATE DATABASE IF NOT EXISTS %1").arg(quoteIdentifier(activeDb, kind)), cancel);
        execBestEffort(db, QStringLiteral("USE %1").arg(quoteIdentifier(activeDb, kind)), cancel);
        dropTempDbSql = QStringLiteral("DROP DATABASE IF EXISTS %1").arg(quoteIdentifier(activeDb, kind));
    }
    const QString qTblA = qualifyTable(kind, schema, tblA);
    const QString qTblB = qualifyTable(kind, schema, tblB);
    try {
        guard.report.serverVersion = db.serverVersion().trimmed();
    } catch (const std::exception&) {
    }

    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, dropGoldenTableDdl(kind, qTblB), cancel);
        execBestEffort(db, dropGoldenTableDdl(kind, qTblA), cancel);
        if (!dropTempDbSql.isEmpty())
            execBestEffort(db, dropTempDbSql, cancel);
    });

    QString createErr;
    const QString createDdl = createGoldenTableDdl(kind, qTblA, false);
    const int maxAttempts = isAnalyticalMySql(kind) ? 30 : 1;
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        try {
            createErr = db.execute(createDdl, goldenLimits(), cancel).error;
        } catch (const std::exception& ex) {
            createErr = QString::fromUtf8(ex.what());
        }
        if (createErr.isEmpty() || !isAnalyticalMySql(kind) ||
            !createErr.contains(QStringLiteral("available backend num is 0"), Qt::CaseInsensitive)) {
            break;
        }
        QThread::msleep(2000);
    }
    if (!createErr.isEmpty()) {
        guard.report.setJourney(QStringLiteral("catalog_metadata"), QStringLiteral("fail"), 0,
                                QStringLiteral("CREATE TABLE failed: ") + createErr);
        return;
    }

    CatalogNode nodeA;
    nodeA.kind = QStringLiteral("table");
    nodeA.database = activeDb;
    nodeA.schema = schema;
    nodeA.object = nodeA.name = tblA;

    CatalogNode nodeB;
    nodeB.kind = QStringLiteral("table");
    nodeB.database = activeDb;
    nodeB.schema = schema;
    nodeB.object = nodeB.name = tblB;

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

    // J1: catalog_metadata
    runStep(QStringLiteral("catalog_metadata"), [&]() -> QString {
        CatalogNode folder;
        folder.kind = QStringLiteral("tables");
        folder.database = activeDb;
        folder.schema = schema;
        const auto cat = loadCatalog(db, scoped, folder, cancel);
        if (!cat.error.isEmpty())
            return QStringLiteral("loadCatalog: ") + cat.error;
        bool found = false;
        for (int i = 0; i < int(cat.nodes.size()); ++i) {
            if (cat.nodes.at(i).object.compare(tblA, Qt::CaseInsensitive) == 0) {
                found = true;
                break;
            }
        }
        if (!found)
            return QStringLiteral("table %1 missing in loadCatalog(schema=%2)").arg(tblA, schema);

        const auto meta = collectMetadata(db, scoped, schema, cancel, false, false);
        if (!meta.objectWarning.isEmpty() && meta.objects.isEmpty())
            return QStringLiteral("collectMetadata empty: ") + meta.objectWarning;

        if (er::supportsReverse(kind)) {
            er::ImportOptions opts;
            opts.schema = schema;
            opts.exactNames = QStringList{tblA};
            opts.includeViews = false;
            const auto rev = er::reverse(db, scoped, opts, cancel);
            if (rev.project.entities.isEmpty())
                return QStringLiteral("er::reverse returned 0 entities for ") + tblA;
        }
        return {};
    });

    // J2: grid_query_edit
    runStep(QStringLiteral("grid_query_edit"), [&]() -> QString {
        const QString seedSql = QStringLiteral(
            "INSERT INTO %1 (%2, %3, %4, %5) VALUES (1, 'alpha', 10.5, 'note1')")
            .arg(qTblA, qId, qLabel, qAmount, qNote);
        QString e = db.execute(seedSql, goldenLimits(), cancel).error;
        if (!e.isEmpty()) return QStringLiteral("seed1: ") + e;
        e = db.execute(QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (2, 'beta', 20.0, NULL)")
                       .arg(qTblA, qId, qLabel, qAmount, qNote), goldenLimits(), cancel).error;
        if (!e.isEmpty()) return QStringLiteral("seed2: ") + e;
        e = db.execute(QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (3, 'gamma', 30.25, 'note3')")
                       .arg(qTblA, qId, qLabel, qAmount, qNote), goldenLimits(), cancel).error;
        if (!e.isEmpty()) return QStringLiteral("seed3: ") + e;

        DataPageRequest req;
        req.node = nodeA;
        req.pageSize = 50;
        req.refreshSchema = true;
        const auto page = readDataPage(scoped, req, cancel);
        if (!page.error.isEmpty())
            return QStringLiteral("readDataPage: ") + page.error;
        if (int(page.result.rows.size()) != 3)
            return QStringLiteral("expected 3 seeded rows, got %1").arg(int(page.result.rows.size()));

        if (!page.editable || !supportsDataEditing(kind))
            return {};

        const int idIdx = findColumnIndex(page.schema, QStringLiteral("id"));
        const int labelIdx = findColumnIndex(page.schema, QStringLiteral("label"));
        const int amountIdx = findColumnIndex(page.schema, QStringLiteral("amount"));
        const int noteIdx = findColumnIndex(page.schema, QStringLiteral("note"));
        if (idIdx < 0 || labelIdx < 0 || amountIdx < 0 || noteIdx < 0)
            return QStringLiteral("missing expected columns in DataPageResult schema");

        QVector<DataRowChange> changes;
        DataRowChange ins;
        ins.state = DataRowState::Inserted;
        ins.values.resize(int(page.schema.columns.size()));
        ins.values[idIdx] = 4;
        ins.values[labelIdx] = QStringLiteral("中文'引号");
        ins.values[amountIdx] = 42.5;
        ins.values[noteIdx] = QVariant();
        ins.touched.insert(idIdx);
        ins.touched.insert(labelIdx);
        ins.touched.insert(amountIdx);
        ins.touched.insert(noteIdx);
        changes.append(ins);

        for (int r = 0; r < int(page.result.rows.size()); ++r) {
            const QVector<QVariant> row = page.result.rows.at(r);
            const int rowId = row.value(idIdx).toInt();
            if (rowId == 2) {
                DataRowChange mod;
                mod.state = DataRowState::Modified;
                mod.original = row;
                mod.values = row;
                mod.values[labelIdx] = QStringLiteral("beta-edited");
                mod.touched.insert(labelIdx);
                if (r < int(page.versions.size()))
                    mod.version = page.versions.at(r);
                changes.append(mod);
            } else if (rowId == 3) {
                DataRowChange del;
                del.state = DataRowState::Deleted;
                del.original = row;
                del.values = row;
                if (r < int(page.versions.size()))
                    del.version = page.versions.at(r);
                changes.append(del);
            }
        }

        const auto commit = commitDataChanges(scoped, page.schema, changes, cancel);
        if (!commit.error.isEmpty())
            return QStringLiteral("commitDataChanges: ") + commit.error;

        const auto after = readDataPage(scoped, req, cancel);
        if (!after.error.isEmpty())
            return QStringLiteral("re-readDataPage: ") + after.error;
        if (int(after.result.rows.size()) != 3)
            return QStringLiteral("expected 3 rows after edit, got %1").arg(int(after.result.rows.size()));
        bool sawEdited = false;
        bool sawUnicode = false;
        bool sawDeleted = false;
        for (int r = 0; r < int(after.result.rows.size()); ++r) {
            const auto row = after.result.rows.at(r);
            const int rowId = row.value(idIdx).toInt();
            if (rowId == 2 && row.value(labelIdx).toString() == QStringLiteral("beta-edited"))
                sawEdited = true;
            if (rowId == 4 && row.value(labelIdx).toString() == QStringLiteral("中文'引号") &&
                row.value(noteIdx).isNull())
                sawUnicode = true;
            if (rowId == 3)
                sawDeleted = true;
        }
        if (!sawEdited || !sawUnicode || sawDeleted)
            return QStringLiteral("edit verification failed (edited=%1 unicode=%2 deletedPresent=%3)")
                .arg(sawEdited ? 1 : 0).arg(sawUnicode ? 1 : 0).arg(sawDeleted ? 1 : 0);
        return {};
    });

    // J3: table_designer_ddl
    bool extraTagAdded = false;
    runStep(QStringLiteral("table_designer_ddl"), [&]() -> QString {
        const auto before = readTableDefinition(db, scoped, nodeA, cancel, true);
        if (findColumnIndex(before, QStringLiteral("id")) < 0 ||
            findColumnIndex(before, QStringLiteral("label")) < 0) {
            return QStringLiteral("readTableDefinition missing base columns");
        }
        if (!spec.supportsTableAlter)
            return {};

        TableDefinition after = before;
        TableColumn col;
        col.name = upper ? QStringLiteral("EXTRA_TAG") : QStringLiteral("extra_tag");
        if (kind == DatabaseKind::ClickHouse)
            col.type = QStringLiteral("Nullable(String)");
        else if (kind == DatabaseKind::SQLServer)
            col.type = QStringLiteral("NVARCHAR(32)");
        else
            col.type = QStringLiteral("VARCHAR(32)");
        col.nullable = true;
        after.columns.append(col);

        const QStringList ddl = tableChangeSql(scoped, before, after);
        if (ddl.isEmpty())
            return QStringLiteral("tableChangeSql returned empty DDL for ADD COLUMN");
        for (int i = 0; i < int(ddl.size()); ++i) {
            const auto res = db.execute(ddl.at(i), goldenLimits(), cancel);
            if (!res.error.isEmpty())
                return QStringLiteral("ALTER failed (%1): %2").arg(ddl.at(i), res.error);
        }
        const auto reread = readTableDefinition(db, scoped, nodeA, cancel, true);
        if (findColumnIndex(reread, QStringLiteral("extra_tag")) < 0)
            return QStringLiteral("extra_tag column missing after ALTER");
        extraTagAdded = true;
        return {};
    });

    // J4: export_dump_datagen
    runStep(QStringLiteral("export_dump_datagen"), [&]() -> QString {
        QBuffer buf;
        if (!buf.open(QIODevice::WriteOnly))
            return QStringLiteral("QBuffer open failed");
        writeCatalogBatchSql(scoped, QVector<CatalogNode>{nodeA}, std::nullopt, buf, {cancel, {}});
        const QString sqlDump = QString::fromUtf8(buf.data());
        if (!sqlDump.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive))
            return QStringLiteral("writeCatalogBatchSql missing CREATE TABLE");

        QTemporaryDir dir;
        if (!dir.isValid())
            return QStringLiteral("QTemporaryDir invalid");

        if (spec.supportsExportCsv && supportsTableAction(kind, TableAction::ExportCsv)) {
            TableTask exp;
            exp.node = nodeA;
            exp.action = TableAction::ExportCsv;
            exp.path = dir.filePath(QStringLiteral("export.csv"));
            exp.maxRows = 100;
            const auto res = runTableTask(scoped, exp, cancel);
            if (!res.error.isEmpty())
                return QStringLiteral("ExportCsv: ") + res.error;
            if (!QFileInfo::exists(exp.path) || QFileInfo(exp.path).size() <= 0)
                return QStringLiteral("ExportCsv produced empty file");
        }

        if (spec.supportsGenerateData && supportsTableAction(kind, TableAction::GenerateData)) {
            const auto def = readTableDefinition(db, scoped, nodeA, cancel, true);
            TableTask gen;
            gen.node = nodeA;
            gen.action = TableAction::GenerateData;
            gen.generation.size = QStringLiteral("3");
            gen.generation.seed = 42;
            gen.generationRules = suggestedGenerationRules(def, kind);
            const auto res = runTableTask(scoped, gen, cancel);
            if (!res.error.isEmpty())
                return QStringLiteral("GenerateData: ") + res.error;
        }
        return {};
    });

    // J5: schema_data_compare
    runStep(QStringLiteral("schema_data_compare"), [&]() -> QString {
        const auto ce = db.execute(createGoldenTableDdl(kind, qTblB, extraTagAdded), goldenLimits(), cancel).error;
        if (!ce.isEmpty())
            return QStringLiteral("CREATE companion table failed: ") + ce;
        const auto ie = db.execute(QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (1, 'alpha', 10.5, 'note1')")
                                   .arg(qTblB, qId, qLabel, qAmount, qNote), goldenLimits(), cancel).error;
        if (!ie.isEmpty())
            return QStringLiteral("seed companion table failed: ") + ie;

        DataCompareOptions dOpts;
        dOpts.maxRows = 200;
        const auto cmp1 = compareTableData(scoped, nodeA, scoped, nodeB, dOpts, cancel);
        if (cmp1.cancelled)
            return QStringLiteral("compareTableData cancelled");
        if (cmp1.missingPrimaryKey)
            return QStringLiteral("compareTableData reported missingPrimaryKey");
        const int totalDiffs1 = cmp1.onlyInSourceCount + cmp1.onlyInTargetCount + cmp1.differentCount;
        if (totalDiffs1 <= 0)
            return QStringLiteral("compareTableData expected >0 diffs, got 0");

        if (spec.supportsCompareSync && !cmp1.diffs.isEmpty()) {
            QVector<int> idxs;
            for (int i = 0; i < int(cmp1.diffs.size()); ++i)
                idxs.append(i);
            const QStringList syncSql = generateDataSyncSql(scoped, nodeB, cmp1, idxs, false);
            if (syncSql.isEmpty())
                return QStringLiteral("generateDataSyncSql returned empty SQL");
            const auto applied = applyDataSyncSql(scoped, syncSql, 50, cancel);
            if (!applied.error.isEmpty())
                return QStringLiteral("applyDataSyncSql: ") + applied.error;
            const auto cmp2 = compareTableData(scoped, nodeA, scoped, nodeB, dOpts, cancel);
            const int totalDiffs2 = cmp2.onlyInSourceCount + cmp2.onlyInTargetCount + cmp2.differentCount;
            if (totalDiffs2 != 0)
                return QStringLiteral("expected 0 diffs after sync, got %1").arg(totalDiffs2);
        }

        SchemaCompareOptions sOpts;
        sOpts.includeViews = false;
        sOpts.comparePartitions = false;
        const auto scmp = compareSchemas(scoped, schema, scoped, schema, sOpts, cancel);
        if (scmp.cancelled)
            return QStringLiteral("compareSchemas cancelled");
        if (scmp.identicalCount < 2)
            return QStringLiteral("compareSchemas expected identicalCount >= 2, got %1").arg(scmp.identicalCount);
        return {};
    });

    // J6: migration_e2e
    runStep(QStringLiteral("migration_e2e"), [&]() -> QString {
        QTemporaryDir srcDir;
        if (!srcDir.isValid())
            return QStringLiteral("QTemporaryDir invalid");
        const QString srcSqlite = createDisposableSqliteSource(srcDir.path());
        if (srcSqlite.isEmpty())
            return QStringLiteral("failed to create disposable SQLite source");

        ConnectionProfile srcProfile;
        srcProfile.id = QStringLiteral("g10-mig-src");
        srcProfile.name = QStringLiteral("Golden10 Migration Source");
        srcProfile.driver = DatabaseKind::SQLite;
        srcProfile.database = srcSqlite;
        srcProfile.credentialSource = CredentialSource::Passwordless;

        ConnectionProfile dstProfile = scoped;
        QString targetSchema = schema;
        QString dropTargetSchemaSql;
        QString migTableName = upper ? QStringLiteral("MIG_ORDERS") : QStringLiteral("mig_orders");
        if (kind == DatabaseKind::SQLite) {
            const QString dstPath = srcDir.filePath(QStringLiteral("g10_mig_dst.sqlite"));
            sqlite3* h = nullptr;
            if (sqlite3_open(dstPath.toUtf8().constData(), &h) != SQLITE_OK || !h) {
                if (h) sqlite3_close(h);
                return QStringLiteral("failed to create disposable SQLite target");
            }
            sqlite3_close(h);
            dstProfile.database = dstPath;
            targetSchema = QStringLiteral("main");
        } else if (spec.supportsSchemaCreate) {
            targetSchema = QStringLiteral("q_mig_") + tag;
            if (isMySqlFamily(kind) || isAnalyticalMySql(kind)) {
                dropTargetSchemaSql = QStringLiteral("DROP DATABASE IF EXISTS %1")
                                          .arg(quoteIdentifier(targetSchema, kind));
            } else if (kind == DatabaseKind::SQLServer) {
                dropTargetSchemaSql = QStringLiteral("DROP SCHEMA IF EXISTS %1")
                                          .arg(quoteIdentifier(targetSchema, kind));
            } else {
                dropTargetSchemaSql = QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE")
                                          .arg(quoteIdentifier(targetSchema, kind));
            }
        }
        const auto migCleanup = qScopeGuard([&] {
            if (!dropTargetSchemaSql.isEmpty()) {
                if (kind == DatabaseKind::SQLServer)
                    execBestEffort(db, dropGoldenTableDdl(kind, qualifyTable(kind, targetSchema, migTableName)), cancel);
                execBestEffort(db, dropTargetSchemaSql, cancel);
            } else if (kind != DatabaseKind::SQLite) {
                execBestEffort(db, dropGoldenTableDdl(kind, qualifyTable(kind, targetSchema, migTableName)), cancel);
            }
        });

        const auto schemas = discoverMigrationSchemas(dstProfile, cancel);
        Q_UNUSED(schemas);
        const auto insp = inspectTargetSchema(dstProfile, targetSchema, cancel);
        Q_UNUSED(insp);

        const auto srcPortrait = collectSourcePortrait(srcProfile, QStringList{QStringLiteral("main")},
                                                       dstProfile.driver, cancel);
        const auto dstPortrait = collectTargetPortrait(dstProfile, targetSchema, &srcPortrait, 1.3, cancel);
        Q_UNUSED(dstPortrait);

        const auto checks = runMigrationPreChecks(srcProfile, QStringList{QStringLiteral("main")},
                                                  dstProfile, targetSchema, &srcPortrait, true, cancel);
        for (int i = 0; i < int(checks.size()); ++i) {
            if (checks.at(i).severity == PreCheckSeverity::Blocker) {
                return QStringLiteral("PreCheck blocker [%1]: %2")
                    .arg(checks.at(i).title, checks.at(i).summary);
            }
        }

        auto plan = planMigrationTask(srcProfile, QStringList{QStringLiteral("main")},
                                      dstProfile, targetSchema,
                                      ObjectSelectionMode::AllLive,
                                      ObjectConflictPolicy::Overwrite,
                                      DataConflictPolicy::TruncateAndInsert,
                                      cancel);
        if (plan.objects.isEmpty())
            return QStringLiteral("planMigrationTask returned 0 objects");

        MigrationExecutionOptions execOpts;
        execOpts.batchSize = 100;
        execOpts.workerThreads = 1;
        execOpts.autoCreateTargetSchema = true;
        execOpts.continueOnError = false;
        const auto report = runMigrationTask(srcProfile, dstProfile, plan, execOpts, nullptr, cancel);
        if (report.cancelled)
            return QStringLiteral("runMigrationTask cancelled");
        int failedCount = 0;
        QString firstErr;
        for (int i = 0; i < int(report.objects.size()); ++i) {
            if (report.objects.at(i).status == QStringLiteral("failed")) {
                ++failedCount;
                if (firstErr.isEmpty())
                    firstErr = report.objects.at(i).errorSummary;
            }
        }
        if (failedCount > 0)
            return QStringLiteral("migration failedObjects=%1 (%2)").arg(failedCount).arg(firstErr);
        if (firstErr.isEmpty() && !report.errors.isEmpty())
            firstErr = report.errors.first().rawMessage;
        if (report.totalMigratedRows < 3)
            return QStringLiteral("expected >=3 migrated rows, got %1%2")
                .arg(report.totalMigratedRows)
                .arg(firstErr.isEmpty() ? QString{} : (QStringLiteral(" (") + firstErr + QLatin1Char(')')));
        return {};
    });

    verifyExtendedSqlGoldenJourneys(db, spec, scoped, schema, tag, tblA, nodeA, guard);
}

inline void verifyRedisGoldenJourneys(Database& db, const ConnectionProfile& profile, GoldenReportGuard& guard) {
    const Cancellation cancel = cancellation();
    const QString prefix = QStringLiteral("quesail:g10:%1:").arg(uniqueTag());
    const QString strKey = prefix + QStringLiteral("str");
    const QString hashKey = prefix + QStringLiteral("hash");
    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, QStringLiteral("DEL %1 %2").arg(strKey, hashKey), cancel);
    });

    QElapsedTimer t1;
    t1.start();
    try {
        guard.report.serverVersion = db.serverVersion().trimmed();
    } catch (const std::exception&) {
    }
    CatalogNode root;
    const auto cat = loadCatalog(db, profile, root, cancel);
    const QString catErr = !cat.error.isEmpty()
        ? (QStringLiteral("loadCatalog: ") + cat.error)
        : (cat.nodes.isEmpty() ? QStringLiteral("loadCatalog returned 0 nodes") : QString());
    guard.report.setJourney(QStringLiteral("catalog_metadata"),
                            catErr.isEmpty() ? QStringLiteral("pass") : QStringLiteral("fail"),
                            t1.elapsed(), catErr);

    QElapsedTimer t2;
    t2.start();
    QString err;
    const auto sRes = db.execute(QStringLiteral("SET %1 hello EX 60").arg(strKey), goldenLimits(), cancel);
    if (!sRes.error.isEmpty()) err = QStringLiteral("SET: ") + sRes.error;
    if (err.isEmpty()) {
        const auto gRes = db.execute(QStringLiteral("GET %1").arg(strKey), goldenLimits(), cancel);
        if (!gRes.error.isEmpty() || gRes.rows.isEmpty())
            err = QStringLiteral("GET failed");
    }
    if (err.isEmpty()) {
        const auto hRes = db.execute(QStringLiteral("HSET %1 f1 v1").arg(hashKey), goldenLimits(), cancel);
        if (!hRes.error.isEmpty()) err = QStringLiteral("HSET: ") + hRes.error;
    }
    if (err.isEmpty()) {
        const auto haRes = db.execute(QStringLiteral("HGETALL %1").arg(hashKey), goldenLimits(), cancel);
        if (!haRes.error.isEmpty()) err = QStringLiteral("HGETALL: ") + haRes.error;
    }
    if (err.isEmpty()) {
        const auto ttlRes = db.execute(QStringLiteral("TTL %1").arg(strKey), goldenLimits(), cancel);
        if (!ttlRes.error.isEmpty()) err = QStringLiteral("TTL: ") + ttlRes.error;
    }
    guard.report.setJourney(QStringLiteral("grid_query_edit"),
                            err.isEmpty() ? QStringLiteral("pass") : QStringLiteral("fail"),
                            t2.elapsed(), err);

    guard.report.setJourney(QStringLiteral("table_designer_ddl"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("export_dump_datagen"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("schema_data_compare"), QStringLiteral("na"), 0);
    guard.report.setJourney(QStringLiteral("migration_e2e"), QStringLiteral("na"), 0);
    markExtendedJourneysNa(guard);
}

} // namespace quesail::test::golden
