// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sqlite_ops.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "sqlcipher_driver.hpp"
#include "sqlite_catalog.hpp"

#include <QByteArray>
#include <QFileInfo>
#include <QIODevice>
#include <QMetaType>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void failOps(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString quoteSqliteIdent(QString name) {
    name.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + name + QLatin1Char('"');
}

QString quoteSqliteText(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QString formatSqliteLiteral(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
    if (v.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = v.toByteArray();
        return QStringLiteral("X'") + QString::fromLatin1(bytes.toHex().toUpper()) + QLatin1Char('\'');
    }
    if (v.userType() == QMetaType::Bool)
        return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    if (v.userType() == QMetaType::Int || v.userType() == QMetaType::LongLong ||
        v.userType() == QMetaType::UInt || v.userType() == QMetaType::ULongLong) {
        return QString::number(v.toLongLong());
    }
    if (v.userType() == QMetaType::Double)
        return QString::number(v.toDouble(), 'g', 17);
    const QString text = v.toString();
    const QByteArray utf8 = text.toUtf8();
    if (utf8.contains('\0'))
        return QStringLiteral("CAST(X'") + QString::fromLatin1(utf8.toHex().toUpper()) + QStringLiteral("' AS TEXT)");
    return quoteSqliteText(text);
}

bool writeUtf8(QIODevice &out, const QString &text, QString *errOut) {
    const QByteArray bytes = text.toUtf8();
    if (out.write(bytes) != bytes.size()) {
        if (errOut) *errOut = out.errorString();
        return false;
    }
    return true;
}

QueryResult execChecked(Database &db,
                        const QString &sql,
                        const Cancellation &cancel,
                        QueryLimits limits = {5000, 16 * 1024 * 1024, 1024 * 1024}) {
    const auto r = db.execute(sql, limits, cancel);
    if (r.cancelled || (cancel && cancel->load()))
        failOps(quesail::trText(QStringLiteral("操作已停止")));
    if (!r.error.isEmpty())
        failOps(r.error);
    return r;
}

QString queryScalarText(Database &db, const QString &sql, const Cancellation &cancel) {
    const auto r = db.execute(sql, {1, 4096, 1024}, cancel);
    if (r.cancelled || (cancel && cancel->load()))
        failOps(quesail::trText(QStringLiteral("操作已停止")));
    if (!r.error.isEmpty() || r.rows.isEmpty() || r.rows.front().isEmpty())
        return {};
    return r.rows.front().value(0).toString();
}

QStringList syncModeNames() {
    return QStringList{
        QStringLiteral("OFF"), QStringLiteral("NORMAL"),
        QStringLiteral("FULL"), QStringLiteral("EXTRA")
    };
}

QStringList tempStoreNames() {
    return QStringList{
        QStringLiteral("DEFAULT"), QStringLiteral("FILE"), QStringLiteral("MEMORY")
    };
}

QStringList autoVacuumNames() {
    return QStringList{
        QStringLiteral("NONE"), QStringLiteral("FULL"), QStringLiteral("INCREMENTAL")
    };
}

QString mapEnumPragma(const QString &raw, const QStringList &names) {
    bool ok = false;
    const int idx = raw.trimmed().toInt(&ok);
    if (ok && idx >= 0 && idx < int(names.size()))
        return names.at(idx);
    const QString up = raw.trimmed().toUpper();
    return names.contains(up) ? up : raw.trimmed();
}

bool isVirtualShadowTable(const QString &tableName, const QSet<QString> &virtualBases) {
    static const QStringList kSuffixes = {
        QStringLiteral("_data"), QStringLiteral("_idx"), QStringLiteral("_content"),
        QStringLiteral("_docsize"), QStringLiteral("_config"), QStringLiteral("_segments"),
        QStringLiteral("_segdir"), QStringLiteral("_stat"),
        QStringLiteral("_node"), QStringLiteral("_parent"), QStringLiteral("_rowid")
    };
    const QString lower = tableName.toLower();
    for (auto it = virtualBases.cbegin(); it != virtualBases.cend(); ++it) {
        const QString base = it->toLower();
        for (int s = 0; s < int(kSuffixes.size()); ++s) {
            if (lower == base + kSuffixes.at(s))
                return true;
        }
    }
    return false;
}

QString formatRowsReport(const QueryResult &r, const QString &emptyFallback) {
    if (r.rows.isEmpty())
        return emptyFallback;
    QStringList lines;
    if (!r.columns.isEmpty())
        lines << r.columns.join(QStringLiteral(" | "));
    const int cap = qMin(int(r.rows.size()), 200);
    for (int i = 0; i < cap; ++i) {
        QStringList cells;
        const auto &row = r.rows.at(i);
        for (int c = 0; c < int(row.size()); ++c)
            cells << row.at(c).toString();
        lines << cells.join(QStringLiteral(" | "));
    }
    if (int(r.rows.size()) > cap || r.truncated)
        lines << quesail::trText(QStringLiteral("...（结果已截断）"));
    return lines.join(QLatin1Char('\n'));
}

QString sanitizeSchema(const QString &schema) {
    const QString s = schema.trimmed();
    return s.isEmpty() ? QStringLiteral("main") : s;
}

bool isAllowedJournalMode(const QString &mode) {
    static const QStringList kModes = {
        QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"),
        QStringLiteral("PERSIST"), QStringLiteral("MEMORY"),
        QStringLiteral("WAL"), QStringLiteral("OFF")
    };
    return kModes.contains(mode.trimmed().toUpper());
}

} // namespace

QString exportSqliteDatabaseSql(
    const ConnectionProfile &profile,
    const QString &schema,
    bool withData,
    QIODevice &out,
    const Cancellation &cancel,
    const std::function<void(int, int, const QString &)> &progress) {
    try {
        const QString sc = sanitizeSchema(schema);
        const QString qSchema = quoteSqliteIdent(sc);
        auto db = connectDatabase(profile);

        bool txOpen = false;
        try {
            (void)db->execute(QStringLiteral("BEGIN DEFERRED"), {1, 4096, 1024}, cancel);
            txOpen = true;
        } catch (...) {
        }
        auto rollbackIfOpen = [&]() {
            if (txOpen) {
                try { (void)db->execute(QStringLiteral("ROLLBACK"), {1, 4096, 1024}, cancellation()); }
                catch (...) {}
                txOpen = false;
            }
        };

        QString writeErr;
        const QString header =
            QStringLiteral("-- Quesail pure SQLite SQL dump (schema: %1)\n"
                           "PRAGMA foreign_keys=OFF;\n"
                           "BEGIN TRANSACTION;\n")
                .arg(sc);
        if (!writeUtf8(out, header, &writeErr)) {
            rollbackIfOpen();
            return writeErr;
        }

        const QString metaSql =
            QStringLiteral("SELECT type, name, tbl_name, sql FROM %1.sqlite_schema "
                           "WHERE name NOT LIKE 'sqlite_%' AND sql IS NOT NULL "
                           "ORDER BY CASE type WHEN 'table' THEN 1 WHEN 'index' THEN 2 "
                           "WHEN 'view' THEN 3 WHEN 'trigger' THEN 4 ELSE 5 END, rowid")
                .arg(qSchema);
        const auto metaRes = execChecked(*db, metaSql, cancel, {50000, 64 * 1024 * 1024, 1024 * 1024});

        struct SchemaEntry { QString type, name, tblName, sql; };
        QVector<SchemaEntry> tables, indexes, views, triggers;
        QSet<QString> virtualBases;
        static const QRegularExpression kVtabRe(
            QStringLiteral("^\\s*CREATE\\s+VIRTUAL\\s+TABLE\\b"), QRegularExpression::CaseInsensitiveOption);

        for (int i = 0; i < int(metaRes.rows.size()); ++i) {
            const auto &row = metaRes.rows.at(i);
            SchemaEntry e{row.value(0).toString(), row.value(1).toString(),
                          row.value(2).toString(), row.value(3).toString().trimmed()};
            if (e.type == QLatin1String("table")) {
                if (kVtabRe.match(e.sql).hasMatch())
                    virtualBases.insert(e.name);
                tables.push_back(std::move(e));
            } else if (e.type == QLatin1String("index")) {
                indexes.push_back(std::move(e));
            } else if (e.type == QLatin1String("view")) {
                views.push_back(std::move(e));
            } else if (e.type == QLatin1String("trigger")) {
                triggers.push_back(std::move(e));
            }
        }

        const int totalSteps = qMax(1, int(tables.size()));
        bool hasSequenceTable = false;
        if (withData) {
            const QString seqCheck = queryScalarText(
                *db,
                QStringLiteral("SELECT COUNT(*) FROM %1.sqlite_schema WHERE type='table' AND name='sqlite_sequence'")
                    .arg(qSchema),
                cancel);
            hasSequenceTable = (seqCheck.toInt() > 0);
        }

        for (int ti = 0; ti < int(tables.size()); ++ti) {
            if (cancel && cancel->load()) {
                rollbackIfOpen();
                return quesail::trText(QStringLiteral("操作已停止"));
            }
            const auto &tbl = tables.at(ti);
            if (isVirtualShadowTable(tbl.name, virtualBases))
                continue;
            if (progress)
                progress(ti + 1, totalSteps, tbl.name);

            QString ddl = tbl.sql;
            if (!ddl.endsWith(QLatin1Char(';')))
                ddl.append(QLatin1Char(';'));
            if (!writeUtf8(out, ddl + QLatin1Char('\n'), &writeErr)) {
                rollbackIfOpen();
                return writeErr;
            }

            if (!withData)
                continue;

            const QString qTable = quoteSqliteIdent(tbl.name);
            const QString infoSql = QStringLiteral("PRAGMA %1.table_info(%2)").arg(qSchema, qTable);
            const auto infoRes = db->execute(infoSql, {4096, 2 * 1024 * 1024, 65536}, cancel);
            if (!infoRes.error.isEmpty())
                continue;
            QStringList colNames;
            QStringList qCols;
            for (int c = 0; c < int(infoRes.rows.size()); ++c) {
                const QString col = infoRes.rows.at(c).value(1).toString();
                if (!col.isEmpty()) {
                    colNames.push_back(col);
                    qCols.push_back(quoteSqliteIdent(col));
                }
            }
            if (colNames.isEmpty())
                continue;

            const QString insertPrefix =
                QStringLiteral("INSERT INTO %1 (%2) VALUES(").arg(qTable, qCols.join(QStringLiteral(", ")));
            const qint64 pageSize = 500;
            qint64 offset = 0;
            while (true) {
                if (cancel && cancel->load()) {
                    rollbackIfOpen();
                    return quesail::trText(QStringLiteral("操作已停止"));
                }
                const QString dataSql = QStringLiteral("SELECT %1 FROM %2.%3 LIMIT %4 OFFSET %5")
                                            .arg(qCols.join(QStringLiteral(", ")), qSchema, qTable)
                                            .arg(pageSize)
                                            .arg(offset);
                const auto page = execChecked(*db, dataSql, cancel, {int(pageSize), 64 * 1024 * 1024, 1024 * 1024});
                if (page.rows.isEmpty())
                    break;
                QString chunk;
                chunk.reserve(int(page.rows.size()) * 96);
                for (int r = 0; r < int(page.rows.size()); ++r) {
                    const auto &row = page.rows.at(r);
                    QStringList vals;
                    vals.reserve(int(colNames.size()));
                    for (int c = 0; c < int(colNames.size()); ++c)
                        vals.push_back(formatSqliteLiteral(row.value(c)));
                    chunk.append(insertPrefix);
                    chunk.append(vals.join(QStringLiteral(", ")));
                    chunk.append(QStringLiteral(");\n"));
                }
                if (!writeUtf8(out, chunk, &writeErr)) {
                    rollbackIfOpen();
                    return writeErr;
                }
                if (int(page.rows.size()) < pageSize)
                    break;
                offset += page.rows.size();
            }
        }

        if (withData && hasSequenceTable) {
            const auto seqRes = db->execute(
                QStringLiteral("SELECT name, seq FROM %1.sqlite_sequence ORDER BY name").arg(qSchema),
                {5000, 1024 * 1024, 65536}, cancel);
            if (seqRes.error.isEmpty()) {
                for (int i = 0; i < int(seqRes.rows.size()); ++i) {
                    const auto &row = seqRes.rows.at(i);
                    const QString line = QStringLiteral("DELETE FROM sqlite_sequence WHERE name=%1;\n"
                                                        "INSERT INTO sqlite_sequence(name, seq) VALUES(%1, %2);\n")
                                             .arg(quoteSqliteText(row.value(0).toString()))
                                             .arg(row.value(1).toLongLong());
                    if (!writeUtf8(out, line, &writeErr)) {
                        rollbackIfOpen();
                        return writeErr;
                    }
                }
            }
        }

        auto writeDdlList = [&](const QVector<SchemaEntry> &list) -> bool {
            for (int i = 0; i < int(list.size()); ++i) {
                if (cancel && cancel->load()) {
                    writeErr = quesail::trText(QStringLiteral("操作已停止"));
                    return false;
                }
                QString ddl = list.at(i).sql;
                if (!ddl.endsWith(QLatin1Char(';')))
                    ddl.append(QLatin1Char(';'));
                if (!writeUtf8(out, ddl + QLatin1Char('\n'), &writeErr))
                    return false;
            }
            return true;
        };

        if (!writeDdlList(indexes) || !writeDdlList(views) || !writeDdlList(triggers)) {
            rollbackIfOpen();
            return writeErr;
        }
        if (!writeUtf8(out, QStringLiteral("COMMIT;\nPRAGMA foreign_keys=ON;\n"), &writeErr)) {
            rollbackIfOpen();
            return writeErr;
        }
        rollbackIfOpen();
        return {};
    } catch (const std::exception &e) {
        return QString::fromUtf8(e.what());
    }
}

QString sqliteVacuumInto(const ConnectionProfile &profile,
                         const QString &destinationPath,
                         const Cancellation &cancel) {
    const QString dest = destinationPath.trimmed();
    if (dest.isEmpty())
        failOps(quesail::trText(QStringLiteral("请选择 VACUUM INTO 目标文件路径。")));
    if (QFileInfo::exists(dest))
        failOps(quesail::trText(QStringLiteral("目标文件已存在，请选择一个新文件名。")));
    auto db = connectDatabase(profile);
    const QString sql = QStringLiteral("VACUUM INTO %1").arg(quoteSqliteText(dest));
    (void)execChecked(*db, sql, cancel, {1, 4096, 1024});
    return quesail::trText(QStringLiteral("已通过 VACUUM INTO 生成压缩热备：%1")).arg(dest);
}

SqlitePragmaConfig readSqlitePragmaConfig(const ConnectionProfile &profile,
                                          const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    SqlitePragmaConfig cfg;
    cfg.sqliteVersion = queryScalarText(*db, QStringLiteral("SELECT sqlite_version()"), cancel);
    cfg.journalMode = queryScalarText(*db, QStringLiteral("PRAGMA journal_mode"), cancel).toUpper();
    cfg.synchronous = mapEnumPragma(queryScalarText(*db, QStringLiteral("PRAGMA synchronous"), cancel), syncModeNames());
    cfg.tempStore = mapEnumPragma(queryScalarText(*db, QStringLiteral("PRAGMA temp_store"), cancel), tempStoreNames());
    cfg.autoVacuum = mapEnumPragma(queryScalarText(*db, QStringLiteral("PRAGMA auto_vacuum"), cancel), autoVacuumNames());
    cfg.encoding = queryScalarText(*db, QStringLiteral("PRAGMA encoding"), cancel);
    cfg.foreignKeys = (queryScalarText(*db, QStringLiteral("PRAGMA foreign_keys"), cancel).toInt() != 0);
    cfg.busyTimeoutMs = queryScalarText(*db, QStringLiteral("PRAGMA busy_timeout"), cancel).toInt();
    cfg.cacheSize = queryScalarText(*db, QStringLiteral("PRAGMA cache_size"), cancel).toInt();
    cfg.userVersion = queryScalarText(*db, QStringLiteral("PRAGMA user_version"), cancel).toInt();
    cfg.applicationId = queryScalarText(*db, QStringLiteral("PRAGMA application_id"), cancel).toInt();
    cfg.pageSize = queryScalarText(*db, QStringLiteral("PRAGMA page_size"), cancel).toInt();
    cfg.pageCount = queryScalarText(*db, QStringLiteral("PRAGMA page_count"), cancel).toLongLong();
    cfg.freelistCount = queryScalarText(*db, QStringLiteral("PRAGMA freelist_count"), cancel).toLongLong();
    return cfg;
}

QString applySqlitePragmaConfig(const ConnectionProfile &profile,
                                const SqlitePragmaConfig &desired,
                                const Cancellation &cancel) {
    if (profile.readOnly || profile.sqlite.immutable)
        failOps(quesail::trText(QStringLiteral("只读模式下无法修改 SQLite PRAGMA。")));
    auto db = connectDatabase(profile);
    QStringList applied;

    const QString jm = desired.journalMode.trimmed().toUpper();
    if (!jm.isEmpty()) {
        if (!isAllowedJournalMode(jm))
            failOps(quesail::trText(QStringLiteral("不支持的 journal_mode：%1")).arg(jm));
        const auto r = execChecked(*db, QStringLiteral("PRAGMA journal_mode = %1").arg(jm), cancel, {1, 4096, 1024});
        applied << QStringLiteral("journal_mode = %1").arg(r.rows.value(0).value(0).toString());
    }
    const QString sync = desired.synchronous.trimmed().toUpper();
    if (!sync.isEmpty() && syncModeNames().contains(sync)) {
        (void)execChecked(*db, QStringLiteral("PRAGMA synchronous = %1").arg(sync), cancel, {1, 4096, 1024});
        applied << QStringLiteral("synchronous = %1").arg(sync);
    }
    const QString ts = desired.tempStore.trimmed().toUpper();
    if (!ts.isEmpty() && tempStoreNames().contains(ts)) {
        (void)execChecked(*db, QStringLiteral("PRAGMA temp_store = %1").arg(ts), cancel, {1, 4096, 1024});
        applied << QStringLiteral("temp_store = %1").arg(ts);
    }
    const QString av = desired.autoVacuum.trimmed().toUpper();
    if (!av.isEmpty() && autoVacuumNames().contains(av)) {
        (void)execChecked(*db, QStringLiteral("PRAGMA auto_vacuum = %1").arg(av), cancel, {1, 4096, 1024});
        applied << QStringLiteral("auto_vacuum = %1").arg(av);
    }
    (void)execChecked(*db, desired.foreignKeys ? QStringLiteral("PRAGMA foreign_keys = ON") : QStringLiteral("PRAGMA foreign_keys = OFF"),
                      cancel, {1, 4096, 1024});
    applied << QStringLiteral("foreign_keys = %1").arg(desired.foreignKeys ? QStringLiteral("ON") : QStringLiteral("OFF"));

    const int bt = qBound(0, desired.busyTimeoutMs, 600000);
    (void)execChecked(*db, QStringLiteral("PRAGMA busy_timeout = %1").arg(bt), cancel, {1, 4096, 1024});
    applied << QStringLiteral("busy_timeout = %1").arg(bt);

    (void)execChecked(*db, QStringLiteral("PRAGMA cache_size = %1").arg(desired.cacheSize), cancel, {1, 4096, 1024});
    applied << QStringLiteral("cache_size = %1").arg(desired.cacheSize);

    (void)execChecked(*db, QStringLiteral("PRAGMA user_version = %1").arg(qMax(0, desired.userVersion)), cancel, {1, 4096, 1024});
    applied << QStringLiteral("user_version = %1").arg(qMax(0, desired.userVersion));

    (void)execChecked(*db, QStringLiteral("PRAGMA application_id = %1").arg(desired.applicationId), cancel, {1, 4096, 1024});
    applied << QStringLiteral("application_id = %1").arg(desired.applicationId);

    return quesail::trText(QStringLiteral("已应用 SQLite PRAGMA：\n%1")).arg(applied.join(QLatin1Char('\n')));
}

QString runSqliteMaintenanceOp(const ConnectionProfile &profile,
                               SqliteMaintenanceOp op,
                               const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    switch (op) {
    case SqliteMaintenanceOp::Vacuum:
        (void)execChecked(*db, QStringLiteral("VACUUM"), cancel, {1, 4096, 1024});
        return quesail::trText(QStringLiteral("VACUUM 完成。"));
    case SqliteMaintenanceOp::Reindex:
        (void)execChecked(*db, QStringLiteral("REINDEX"), cancel, {1, 4096, 1024});
        return quesail::trText(QStringLiteral("REINDEX 完成。"));
    case SqliteMaintenanceOp::Analyze:
        (void)execChecked(*db, QStringLiteral("ANALYZE"), cancel, {1, 4096, 1024});
        return quesail::trText(QStringLiteral("ANALYZE 完成。"));
    case SqliteMaintenanceOp::Optimize:
        (void)execChecked(*db, QStringLiteral("PRAGMA optimize"), cancel, {100, 1024 * 1024, 65536});
        return quesail::trText(QStringLiteral("PRAGMA optimize 完成。"));
    case SqliteMaintenanceOp::IntegrityCheck:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA integrity_check"), cancel, {500, 2 * 1024 * 1024, 65536}),
            QStringLiteral("ok"));
    case SqliteMaintenanceOp::QuickCheck:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA quick_check"), cancel, {500, 2 * 1024 * 1024, 65536}),
            QStringLiteral("ok"));
    case SqliteMaintenanceOp::ForeignKeyCheck:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA foreign_key_check"), cancel, {500, 2 * 1024 * 1024, 65536}),
            quesail::trText(QStringLiteral("未发现外键不一致。")));
    case SqliteMaintenanceOp::WalCheckpointPassive:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA wal_checkpoint(PASSIVE)"), cancel, {10, 4096, 1024}),
            QStringLiteral("OK"));
    case SqliteMaintenanceOp::WalCheckpointFull:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA wal_checkpoint(FULL)"), cancel, {10, 4096, 1024}),
            QStringLiteral("OK"));
    case SqliteMaintenanceOp::WalCheckpointRestart:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA wal_checkpoint(RESTART)"), cancel, {10, 4096, 1024}),
            QStringLiteral("OK"));
    case SqliteMaintenanceOp::WalCheckpointTruncate:
        return formatRowsReport(
            execChecked(*db, QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE)"), cancel, {10, 4096, 1024}),
            QStringLiteral("OK"));
    case SqliteMaintenanceOp::IncrementalVacuum:
        (void)execChecked(*db, QStringLiteral("PRAGMA incremental_vacuum"), cancel, {10, 4096, 1024});
        return quesail::trText(QStringLiteral("PRAGMA incremental_vacuum 完成。"));
    case SqliteMaintenanceOp::InvalidObjectsCheck: {
        const auto invalids = collectSqliteInvalidObjects(*db, {}, cancel);
        if (invalids.isEmpty())
            return quesail::trText(QStringLiteral("未发现无效视图或触发器。"));
        QStringList lines;
        lines << quesail::trText(QStringLiteral("发现 %1 个无效对象：")).arg(int(invalids.size()));
        for (int i = 0; i < int(invalids.size()); ++i) {
            const auto &it = invalids.at(i);
            const QString kindLabel = it.kind == QLatin1String("view")
                                          ? quesail::trText(QStringLiteral("视图"))
                                          : quesail::trText(QStringLiteral("触发器"));
            lines << quesail::trText(QStringLiteral("[%1] %2.%3：%4"))
                         .arg(kindLabel, it.schema, it.name, it.error);
        }
        return lines.join(QLatin1Char('\n'));
    }
    }
    return {};
}

QStringList readSqliteCompileOptions(const ConnectionProfile &profile,
                                     const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    const auto r = execChecked(*db, QStringLiteral("PRAGMA compile_options"), cancel, {1000, 1024 * 1024, 65536});
    QStringList out;
    for (int i = 0; i < int(r.rows.size()); ++i)
        out.push_back(r.rows.at(i).value(0).toString());
    return out;
}

SqliteStorageReport readSqliteStorageStats(const ConnectionProfile &profile,
                                           const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    SqliteStorageReport report;
    const qint64 pageSize = queryScalarText(*db, QStringLiteral("PRAGMA page_size"), cancel).toLongLong();
    const qint64 pageCount = queryScalarText(*db, QStringLiteral("PRAGMA page_count"), cancel).toLongLong();
    const qint64 freelist = queryScalarText(*db, QStringLiteral("PRAGMA freelist_count"), cancel).toLongLong();
    report.totalBytes = pageSize * pageCount;
    report.freelistBytes = pageSize * freelist;

    const auto dbstatRes = db->execute(
        QStringLiteral("SELECT name, COUNT(*) AS pages, SUM(pgsize) AS bytes, SUM(unused) AS unused_bytes "
                       "FROM dbstat WHERE schema = 'main' GROUP BY name ORDER BY bytes DESC LIMIT 200"),
        {200, 2 * 1024 * 1024, 65536}, cancel);
    if (dbstatRes.error.isEmpty() && !dbstatRes.cancelled) {
        report.usedDbstat = true;
        for (int i = 0; i < int(dbstatRes.rows.size()); ++i) {
            const auto &row = dbstatRes.rows.at(i);
            SqliteStorageEntry e;
            e.name = row.value(0).toString();
            e.pages = row.value(1).toLongLong();
            e.bytes = row.value(2).toLongLong();
            e.unusedBytes = row.value(3).toLongLong();
            report.entries.push_back(std::move(e));
        }
        return report;
    }

    report.usedDbstat = false;
    report.note = quesail::trText(
        QStringLiteral("当前 SQLite 未启用 dbstat 虚拟表，仅显示总体页大小与对象清单。"));
    const auto objectsRes = db->execute(
        QStringLiteral("SELECT name FROM main.sqlite_schema WHERE type IN ('table','index') ORDER BY name LIMIT 200"),
        {200, 1024 * 1024, 65536}, cancel);
    if (objectsRes.error.isEmpty()) {
        for (int i = 0; i < int(objectsRes.rows.size()); ++i) {
            SqliteStorageEntry e;
            e.name = objectsRes.rows.at(i).value(0).toString();
            report.entries.push_back(std::move(e));
        }
    }
    return report;
}

QVector<SqliteAttachedDatabase> listSqliteAttachedDatabases(const ConnectionProfile &profile,
                                                            const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    const auto r = execChecked(*db, QStringLiteral("PRAGMA database_list"), cancel, {64, 1024 * 1024, 65536});
    QVector<QStringList> rows;
    rows.reserve(int(r.rows.size()));
    for (int i = 0; i < int(r.rows.size()); ++i) {
        const auto &row = r.rows.at(i);
        rows.push_back(QStringList{
            row.value(0).toString(), row.value(1).toString(), row.value(2).toString()
        });
    }
    return parseSqliteDatabaseListRows(rows);
}

QString runSqliteFts5Command(const ConnectionProfile &profile,
                             const QString &schema,
                             const QString &tableName,
                             const QString &command,
                             const Cancellation &cancel) {
    const QString cmd = command.trimmed().toLower();
    static const QStringList kAllowed = {
        QStringLiteral("rebuild"), QStringLiteral("optimize"), QStringLiteral("integrity-check")
    };
    if (!kAllowed.contains(cmd))
        failOps(quesail::trText(QStringLiteral("不支持的 FTS5 维护命令：%1")).arg(command));
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty())
        failOps(quesail::trText(QStringLiteral("请选择 FTS5 虚拟表名称。")));
    auto db = connectDatabase(profile);
    const QString qSchema = quoteSqliteIdent(sanitizeSchema(schema));
    const QString qTbl = quoteSqliteIdent(tbl);
    const QString sql = QStringLiteral("INSERT INTO %1.%2(%2) VALUES(%3)")
                            .arg(qSchema, qTbl, quoteSqliteText(cmd));
    (void)execChecked(*db, sql, cancel, {1, 4096, 1024});
    return quesail::trText(QStringLiteral("已执行 FTS5 命令 %1（表：%2）。")).arg(cmd, tbl);
}

QString sqliteRekeyDatabase(const ConnectionProfile &profile,
                            const QString &newPassphrase,
                            const Cancellation &cancel) {
    return sqlCipherRekey(profile, newPassphrase, cancel);
}

QVector<SqliteSequenceEntry> readSqliteSequences(const ConnectionProfile &profile,
                                                 const QString &schema,
                                                 const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    const QString qSchema = quoteSqliteIdent(sanitizeSchema(schema));
    const QString exists = queryScalarText(
        *db,
        QStringLiteral("SELECT COUNT(*) FROM %1.sqlite_schema WHERE type='table' AND name='sqlite_sequence'")
            .arg(qSchema),
        cancel);
    if (exists.toInt() <= 0)
        return {};
    const auto r = execChecked(
        *db, QStringLiteral("SELECT name, seq FROM %1.sqlite_sequence ORDER BY name").arg(qSchema),
        cancel, {5000, 1024 * 1024, 65536});
    QVector<SqliteSequenceEntry> out;
    out.reserve(int(r.rows.size()));
    for (int i = 0; i < int(r.rows.size()); ++i) {
        SqliteSequenceEntry e;
        e.tableName = r.rows.at(i).value(0).toString();
        e.seq = r.rows.at(i).value(1).toLongLong();
        out.push_back(std::move(e));
    }
    return out;
}

QString resetSqliteSequence(const ConnectionProfile &profile,
                            const QString &schema,
                            const QString &tableName,
                            qint64 nextValue,
                            const Cancellation &cancel) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty())
        failOps(quesail::trText(QStringLiteral("请选择表名。")));
    if (nextValue < 0)
        failOps(quesail::trText(QStringLiteral("序列值必须为非负整数。")));
    auto db = connectDatabase(profile);
    const QString qSchema = quoteSqliteIdent(sanitizeSchema(schema));
    const QString qTblLit = quoteSqliteText(tbl);
    const QString upd = QStringLiteral("UPDATE %1.sqlite_sequence SET seq = %2 WHERE name = %3")
                            .arg(qSchema).arg(nextValue).arg(qTblLit);
    const auto ur = execChecked(*db, upd, cancel, {1, 4096, 1024});
    if (ur.affectedRows == 0) {
        const QString ins = QStringLiteral("INSERT INTO %1.sqlite_sequence(name, seq) VALUES(%2, %3)")
                                .arg(qSchema, qTblLit).arg(nextValue);
        (void)execChecked(*db, ins, cancel, {1, 4096, 1024});
    }
    return quesail::trText(QStringLiteral("已将表 %1 的自增序列更新为 %2。")).arg(tbl).arg(nextValue);
}

QString explainSqliteBytecode(const ConnectionProfile &profile,
                              const QString &sql,
                              const Cancellation &cancel) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        failOps(quesail::trText(QStringLiteral("请输入需要查看 VDBE 字节码的 SQL。")));
    auto db = connectDatabase(profile);
    const QString explainSql = QStringLiteral("EXPLAIN ") + trimmed;
    const auto r = execChecked(*db, explainSql, cancel, {1000, 4 * 1024 * 1024, 65536});
    return formatRowsReport(r, quesail::trText(QStringLiteral("（无字节码输出）")));
}

QString sqliteCipherProbeLibrary(const QString &customPath) {
    return probeSqlCipherLibraryPath(customPath);
}

QVector<SqliteInvalidObject> listSqliteInvalidObjects(const ConnectionProfile &profile,
                                                      const QString &schema,
                                                      const Cancellation &cancel) {
    auto db = connectDatabase(profile);
    return collectSqliteInvalidObjects(*db, schema, cancel);
}

} // namespace quesail
