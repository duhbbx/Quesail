// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/storage_waste_advisor.hpp"

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kScanMaxRows = 500;
constexpr qint64 kScanMaxBytes = 2 * 1024 * 1024;
constexpr int kScanMaxCellBytes = 8192;
constexpr qint64 kOneMiB = 1024LL * 1024LL;
constexpr qint64 kOneGiB = 1024LL * 1024LL * 1024LL;

QueryLimits scanQueryLimits(int maxRows = kScanMaxRows) {
    return QueryLimits{std::clamp(maxRows, 1, kScanMaxRows), kScanMaxBytes, kScanMaxCellBytes};
}

bool isCancelled(const Cancellation &cancel) { return cancel && cancel->load(); }
QString nowIsoUtc() { return QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-ddTHH:mm:ssZ")); }
QString sqlLiteral(const QString &value) { QString out = value; out.replace(QLatin1Char('\''), QStringLiteral("''")); return QLatin1Char('\'') + out + QLatin1Char('\''); }
bool isPgCompatEngine(DatabaseKind kind) { return usesPostgresCompatibleSql(kind); }
bool isOracleOrDameng(DatabaseKind kind) { return usesOracleSql(kind) || kind == DatabaseKind::Dameng; }

QString qualifiedObject(const QString &schema, const QString &name, DatabaseKind kind) {
    const QString qName = quoteIdentifier(name.trimmed(), kind);
    const QString cleanSchema = schema.trimmed();
    return cleanSchema.isEmpty() ? qName : quoteIdentifier(cleanSchema, kind) + QLatin1Char('.') + qName;
}

QString normalizeIdent(const QString &raw) {
    QString s = raw.trimmed();
    if (s.size() >= 2) {
        const QChar f = s.at(0), l = s.at(int(s.size()) - 1);
        if ((f == QLatin1Char('"') && l == QLatin1Char('"')) || (f == QLatin1Char('`') && l == QLatin1Char('`')) || (f == QLatin1Char('[') && l == QLatin1Char(']')))
            s = s.mid(1, int(s.size()) - 2).trimmed();
    }
    return s.toLower();
}

QString normalizeAccessMethod(const QString &raw) {
    const QString m = raw.trimmed().toLower();
    return m.isEmpty() ? QStringLiteral("btree") : m;
}

bool isBtreeCompatible(const QString &method) {
    const QString m = normalizeAccessMethod(method);
    return m == QLatin1String("btree") || m == QLatin1String("b-tree") || m == QLatin1String("normal") ||
           m == QLatin1String("clustered") || m == QLatin1String("nonclustered");
}

QString normalizeFilterPredicate(const QString &raw) {
    QString s = raw.trimmed();
    if (s.isEmpty()) return {};
    s.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
    while (s.size() >= 2 && s.at(0) == QLatin1Char('(') && s.at(int(s.size()) - 1) == QLatin1Char(')')) {
        int depth = 0;
        bool wrapsAll = true;
        for (int i = 0; i < int(s.size()); ++i) {
            if (s.at(i) == QLatin1Char('(')) ++depth;
            else if (s.at(i) == QLatin1Char(')')) --depth;
            if (depth == 0 && i < int(s.size()) - 1) { wrapsAll = false; break; }
        }
        if (!wrapsAll) break;
        s = s.mid(1, int(s.size()) - 2).trimmed();
    }
    return s.toLower();
}

QStringList normalizeColumnList(const QStringList &cols) {
    QStringList out;
    for (int i = 0; i < int(cols.size()); ++i) {
        const QString c = normalizeIdent(cols.at(i));
        if (!c.isEmpty()) out.append(c);
    }
    return out;
}

QStringList splitColumnList(const QString &raw) {
    QString s = raw.trimmed();
    if (s.isEmpty()) return {};
    if (s.startsWith(QLatin1Char('{')) && s.endsWith(QLatin1Char('}'))) s = s.mid(1, int(s.size()) - 2);
    const QStringList parts = s.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList out;
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString item = parts.at(i).trimmed();
        if (!item.isEmpty()) out.append(item);
    }
    return out;
}

qint64 cellToInt64(const QVector<QVariant> &row, int col, qint64 fallback = 0) {
    if (col < 0 || col >= int(row.size()) || row.at(col).isNull()) return fallback;
    bool ok = false;
    const qint64 iv = row.at(col).toLongLong(&ok);
    if (ok) return iv;
    const double dv = row.at(col).toDouble(&ok);
    return ok ? static_cast<qint64>(dv) : fallback;
}

double cellToDouble(const QVector<QVariant> &row, int col, double fallback = 0.0) {
    if (col < 0 || col >= int(row.size()) || row.at(col).isNull()) return fallback;
    bool ok = false;
    const double dv = row.at(col).toDouble(&ok);
    return ok ? dv : fallback;
}

QString cellToString(const QVector<QVariant> &row, int col) {
    return (col < 0 || col >= int(row.size()) || row.at(col).isNull()) ? QString{} : row.at(col).toString().trimmed();
}

bool cellToBool(const QVector<QVariant> &row, int col) {
    if (col < 0 || col >= int(row.size()) || row.at(col).isNull()) return false;
    const QVariant &v = row.at(col);
    if (v.userType() == QMetaType::Bool) return v.toBool();
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("t") || s == QLatin1String("1") || s == QLatin1String("yes") || s == QLatin1String("y");
}

QString mdEscapeCell(const QString &raw) {
    QString out = raw;
    out.replace(QLatin1Char('\r'), QString{});
    out.replace(QLatin1Char('\n'), QStringLiteral(" "));
    out.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    return out;
}

int severityRank(StorageWasteSeverity s) {
    return s == StorageWasteSeverity::High ? 3 : s == StorageWasteSeverity::Warn ? 2 : 1;
}

StorageWasteFinding makeFinding(StorageWasteCategory cat, StorageWasteSeverity sev,
                                const QString &schema, const QString &table, const QString &objName,
                                qint64 reclaimBytes, const QString &summary, const QString &detail,
                                const QString &sql, const QString &lowLockNote) {
    StorageWasteFinding f;
    f.category = cat;
    f.severity = sev;
    f.schema = schema;
    f.table = table;
    f.objectName = objName;
    f.estimatedReclaimBytes = reclaimBytes;
    f.metricSummary = summary;
    f.detail = detail;
    f.remediationSql = sql;
    f.lowLockNote = lowLockNote;
    return f;
}

QueryResult execReadSafe(Database &db, const QString &sql, const Cancellation &cancel,
                         const QString &stepLabel, StorageWasteReport &report, int maxRows = kScanMaxRows) {
    if (isCancelled(cancel)) { report.cancelled = true; return {}; }
    QueryResult res;
    try {
        res = db.execute(sql, scanQueryLimits(maxRows), cancel);
    } catch (const std::exception &ex) {
        report.warnings.append(trText(QStringLiteral("%1 失败：%2")).arg(stepLabel, QString::fromUtf8(ex.what())));
        return {};
    } catch (...) {
        report.warnings.append(trText(QStringLiteral("%1 失败：未知异常")).arg(stepLabel));
        return {};
    }
    if (!res.error.trimmed().isEmpty())
        report.warnings.append(trText(QStringLiteral("%1 跳过：%2")).arg(stepLabel, res.error.trimmed()));
    return res;
}

void reportProgress(const std::function<void(int, int, const QString &)> &cb, int step, int total, const QString &msg) {
    if (cb) cb(step, total, msg);
}

QString effectiveSchema(const QString &schemaFilter, const ConnectionProfile &profile) {
    return schemaFilter.trimmed().isEmpty() ? profile.database.trimmed() : schemaFilter.trimmed();
}

bool isStringLengthType(const QString &typeLower, qint64 declaredMaxLen, bool *isFixedCharOut = nullptr) {
    const bool fixedChar = typeLower == QLatin1String("char") || typeLower == QLatin1String("character") ||
                           typeLower == QLatin1String("nchar") || typeLower == QLatin1String("bpchar") ||
                           typeLower.startsWith(QStringLiteral("char(")) || typeLower.startsWith(QStringLiteral("nchar(")) ||
                           typeLower.startsWith(QStringLiteral("character("));
    const bool varChar = typeLower.contains(QStringLiteral("varchar")) || typeLower.contains(QStringLiteral("character varying")) ||
                         typeLower.contains(QStringLiteral("nvarchar"));
    if (isFixedCharOut) *isFixedCharOut = fixedChar && !varChar;
    return (fixedChar || varChar) && declaredMaxLen >= 128;
}

bool isBigIntType(const QString &typeLower) {
    return typeLower == QLatin1String("bigint") || typeLower == QLatin1String("int8") ||
           typeLower == QLatin1String("int64") || typeLower == QLatin1String("bigint signed") ||
           typeLower.startsWith(QStringLiteral("bigint("));
}

bool isNumericDateOlderThan(const QString &raw, int coldDays, int *ageDaysOut = nullptr) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return false;
    QDate parsed;
    const QDateTime dtIso = QDateTime::fromString(trimmed, Qt::ISODate);
    if (dtIso.isValid()) parsed = dtIso.date();
    if (!parsed.isValid()) parsed = QDate::fromString(trimmed.left(10), QStringLiteral("yyyy-MM-dd"));
    if (!parsed.isValid() && trimmed.size() == 8) parsed = QDate::fromString(trimmed, QStringLiteral("yyyyMMdd"));
    if (!parsed.isValid() && trimmed.size() == 6) parsed = QDate::fromString(trimmed + QStringLiteral("01"), QStringLiteral("yyyyMMdd"));
    if (!parsed.isValid()) return false;
    const int age = int(parsed.daysTo(QDateTime::currentDateTimeUtc().date()));
    if (ageDaysOut) *ageDaysOut = age;
    return age >= coldDays;
}

struct ColumnSampleCandidate {
    QString schema, table, column, declaredType;
    qint64 declaredMaxLen = 0, rowEstimate = 0;
};

void runBoundedColumnSampling(Database &db, DatabaseKind kind, const QVector<ColumnSampleCandidate> &candidates,
                              int sampleRowsPerTable, const Cancellation &cancel, StorageWasteReport &report) {
    if (candidates.isEmpty() || sampleRowsPerTable <= 0) return;
    const int limitRows = std::clamp(sampleRowsPerTable, 100, 10000);
    for (int i = 0; i < int(candidates.size()); ++i) {
        if (isCancelled(cancel)) { report.cancelled = true; return; }
        const ColumnSampleCandidate &cand = candidates.at(i);
        const QString typeLow = cand.declaredType.trimmed().toLower();
        const bool checkStr = isStringLengthType(typeLow, cand.declaredMaxLen);
        const bool checkBigInt = isBigIntType(typeLow);
        if (!checkStr && !checkBigInt) continue;

        const QString tbl = qualifiedObject(cand.schema, cand.table, kind);
        const QString col = quoteIdentifier(cand.column, kind);
        const QString lenFn = kind == DatabaseKind::SQLServer ? QStringLiteral("LEN")
                            : kind == DatabaseKind::ClickHouse ? QStringLiteral("lengthUTF8")
                            : isMySqlFamily(kind) ? QStringLiteral("CHAR_LENGTH") : QStringLiteral("LENGTH");
        const QString inner = kind == DatabaseKind::SQLServer
                                  ? QStringLiteral("SELECT TOP %1 %2 FROM %3").arg(limitRows).arg(col, tbl)
                                  : isOracleOrDameng(kind)
                                        ? QStringLiteral("SELECT %1 FROM %2 FETCH FIRST %3 ROWS ONLY").arg(col, tbl).arg(limitRows)
                                        : QStringLiteral("SELECT %1 FROM %2 LIMIT %3").arg(col, tbl).arg(limitRows);
        const QString alias = isOracleOrDameng(kind) ? QString{} : QStringLiteral(" AS _q");

        if (checkStr) {
            const QString sql = QStringLiteral("SELECT MAX(%1(%2)) AS max_len FROM (%3)%4").arg(lenFn, col, inner, alias);
            const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("字段采样 %1.%2")).arg(cand.table, cand.column), report, 5);
            if (!res.error.isEmpty() || res.rows.isEmpty() || res.rows.at(0).isEmpty() || res.rows.at(0).at(0).isNull()) continue;
            const auto finding = evaluateOversizedColumn(cand.schema, cand.table, cand.column, cand.declaredType,
                                                         cand.declaredMaxLen, cellToInt64(res.rows.at(0), 0, -1), false, 0, 0, cand.rowEstimate, kind);
            if (finding.has_value()) report.findings.append(*finding);
        } else if (checkBigInt) {
            const QString sql = QStringLiteral("SELECT MIN(%1) AS min_v, MAX(%1) AS max_v FROM (%2)%3").arg(col, inner, alias);
            const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("整型范围采样 %1.%2")).arg(cand.table, cand.column), report, 5);
            if (!res.error.isEmpty() || res.rows.isEmpty() || int(res.rows.at(0).size()) < 2 || res.rows.at(0).at(0).isNull() || res.rows.at(0).at(1).isNull()) continue;
            const auto finding = evaluateOversizedColumn(cand.schema, cand.table, cand.column, cand.declaredType,
                                                         0, 0, true, cellToInt64(res.rows.at(0), 0, 0), cellToInt64(res.rows.at(0), 1, 0), cand.rowEstimate, kind);
            if (finding.has_value()) report.findings.append(*finding);
        }
    }
}

void appendUnusedIndexFinding(StorageWasteReport &report, const QString &schema, const QString &table,
                              const QString &indexName, qint64 bytes, const QString &summary,
                              const QString &detail, DatabaseKind kind, StorageWasteSeverity sev) {
    QString note;
    const QString sql = buildStorageWasteLowLockDropIndexSql(schema, table, indexName, kind, &note);
    report.findings.append(makeFinding(StorageWasteCategory::UnusedIndex, sev, schema, table, indexName, bytes, summary, detail, sql, note));
}

void scanPostgres(Database &db, const ConnectionProfile &profile, const QString &schemaFilter,
                  const StorageWasteScanOptions &options, const Cancellation &cancel,
                  const std::function<void(int, int, const QString &)> &progress, StorageWasteReport &report) {
    const DatabaseKind kind = profile.driver;
    const QString cleanSchema = schemaFilter.trimmed();
    const QString nspPred = cleanSchema.isEmpty() ? QStringLiteral("n.nspname NOT IN ('pg_catalog', 'information_schema', 'pg_toast')") : QStringLiteral("n.nspname = %1").arg(sqlLiteral(cleanSchema));
    const QString statPred = cleanSchema.isEmpty() ? QStringLiteral("schemaname NOT IN ('pg_catalog', 'information_schema', 'pg_toast')") : QStringLiteral("schemaname = %1").arg(sqlLiteral(cleanSchema));

    reportProgress(progress, 1, 4, trText(QStringLiteral("扫描 PostgreSQL 索引使用与布局")));
    if (options.checkUnusedIndexes || options.checkRedundantIndexes) {
        const QString idxSql = QStringLiteral(
            "SELECT n.nspname, t.relname, i.relname, COALESCE(s.idx_scan, 0), COALESCE(pg_relation_size(i.oid), 0), "
            "ix.indisunique, ix.indisprimary, am.amname, COALESCE(pg_get_expr(ix.indpred, ix.indrelid), ''), "
            "ARRAY_TO_STRING(ARRAY(SELECT a.attname FROM unnest(ix.indkey) WITH ORDINALITY AS k(attnum, ord) "
            "JOIN pg_attribute a ON a.attrelid = t.oid AND a.attnum = k.attnum ORDER BY k.ord), ',') "
            "FROM pg_index ix JOIN pg_class t ON t.oid = ix.indrelid JOIN pg_class i ON i.oid = ix.indexrelid "
            "JOIN pg_namespace n ON n.oid = t.relnamespace JOIN pg_am am ON am.oid = i.relam "
            "LEFT JOIN pg_stat_user_indexes s ON s.indexrelid = ix.indexrelid "
            "WHERE %1 AND t.relkind IN ('r', 'm', 'p') ORDER BY 5 DESC LIMIT 500").arg(nspPred);
        const QueryResult res = execReadSafe(db, idxSql, cancel, trText(QStringLiteral("索引统计采集")), report);
        if (report.cancelled) return;
        QVector<IndexLayoutInfo> layouts;
        if (res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                IndexLayoutInfo info{cellToString(row, 0), cellToString(row, 1), cellToString(row, 2),
                                     splitColumnList(cellToString(row, 9)), cellToBool(row, 5), cellToBool(row, 6),
                                     cellToString(row, 7), cellToString(row, 8), cellToInt64(row, 4, 0), cellToInt64(row, 3, 0)};
                layouts.append(info);
                if (options.checkUnusedIndexes && !info.isPrimary && !info.isUnique && info.scanCount == 0 && info.sizeBytes >= 64 * 1024) {
                    const StorageWasteSeverity sev = info.sizeBytes >= 100 * kOneMiB ? StorageWasteSeverity::High
                                                   : info.sizeBytes >= 10 * kOneMiB ? StorageWasteSeverity::Warn : StorageWasteSeverity::Info;
                    appendUnusedIndexFinding(report, info.schema, info.table, info.indexName, info.sizeBytes,
                                             trText(QStringLiteral("idx_scan=0, 大小=%1")).arg(formatStorageBytes(info.sizeBytes)),
                                             trText(QStringLiteral("自上次统计重置以来未被扫描，且非主键/唯一约束索引，持续放大写入与 WAL 开销。")), kind, sev);
                }
            }
        }
        if (options.checkRedundantIndexes && !layouts.isEmpty()) report.findings += analyzeRedundantIndexes(layouts, kind);
    }

    reportProgress(progress, 2, 4, trText(QStringLiteral("扫描表死元组膨胀")));
    if (options.checkTableBloat) {
        const QString sql = QStringLiteral("SELECT schemaname, relname, COALESCE(n_live_tup, 0), COALESCE(n_dead_tup, 0), COALESCE(pg_total_relation_size(relid), 0) "
                                           "FROM pg_stat_user_tables WHERE %1 ORDER BY 4 DESC LIMIT 100").arg(statPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("表膨胀采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString schema = cellToString(row, 0), table = cellToString(row, 1);
                const qint64 liveTup = cellToInt64(row, 2, 0), deadTup = cellToInt64(row, 3, 0), totalBytes = cellToInt64(row, 4, 0);
                const qint64 denom = liveTup + deadTup;
                const double deadRatio = denom > 0 ? (100.0 * double(deadTup) / double(denom)) : 0.0;
                if (deadTup >= 10000 && deadRatio >= 20.0) {
                    QString note;
                    const QString remSql = buildStorageWasteBloatRemediationSql(schema, table, kind, &note);
                    const StorageWasteSeverity sev = (deadRatio >= 40.0 || totalBytes >= 512 * kOneMiB) ? StorageWasteSeverity::High : StorageWasteSeverity::Warn;
                    report.findings.append(makeFinding(StorageWasteCategory::TableBloat, sev, schema, table, table,
                        denom > 0 ? static_cast<qint64>(double(totalBytes) * (deadRatio / 100.0) * 0.7) : 0,
                        trText(QStringLiteral("死元组=%1 (%2%), 表体积=%3")).arg(deadTup).arg(QString::number(deadRatio, 'f', 1), formatStorageBytes(totalBytes)),
                        trText(QStringLiteral("死元组占比过高会导致顺序扫描变慢、索引膨胀与 I/O 浪费。")), remSql, note));
                }
            }
        }
    }

    reportProgress(progress, 3, 4, trText(QStringLiteral("检查冷分区继承关系")));
    if (options.checkColdPartitions) {
        const QString pPred = cleanSchema.isEmpty() ? QStringLiteral("pn.nspname NOT IN ('pg_catalog', 'information_schema')") : QStringLiteral("pn.nspname = %1").arg(sqlLiteral(cleanSchema));
        const QString sql = QStringLiteral(
            "SELECT pn.nspname, p.relname, cn.nspname, c.relname, COALESCE(pg_total_relation_size(c.oid), 0), "
            "COALESCE(s.seq_scan, 0) + COALESCE(s.idx_scan, 0) FROM pg_inherits inh "
            "JOIN pg_class p ON p.oid = inh.inhparent JOIN pg_namespace pn ON pn.oid = p.relnamespace "
            "JOIN pg_class c ON c.oid = inh.inhrelid JOIN pg_namespace cn ON cn.oid = c.relnamespace "
            "LEFT JOIN pg_stat_user_tables s ON s.relid = c.oid WHERE %1 ORDER BY 5 DESC LIMIT 100").arg(pPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("分区继承采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            const QRegularExpression yyyymmRe(QStringLiteral("(20\\d{2})[_-]?(0[1-9]|1[0-2])(?:[_-]?([0-2]\\d|3[01]))?"));
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString pSchema = cellToString(row, 0), pTable = cellToString(row, 1), cTable = cellToString(row, 3);
                const qint64 partBytes = cellToInt64(row, 4, 0), scans = cellToInt64(row, 5, 0);
                const QRegularExpressionMatch m = yyyymmRe.match(cTable);
                if (!m.hasMatch()) continue;
                const QString tag = m.captured(3).isEmpty() ? QStringLiteral("%1%2").arg(m.captured(1), m.captured(2)) : QStringLiteral("%1%2%3").arg(m.captured(1), m.captured(2), m.captured(3));
                int ageDays = 0;
                if (isNumericDateOlderThan(tag, options.coldPartitionDays, &ageDays) && scans <= 5) {
                    QString note;
                    const QString remSql = buildColdPartitionRemediationSql(pSchema, pTable, cTable, kind, &note);
                    report.findings.append(makeFinding(StorageWasteCategory::ColdPartition, partBytes >= 512 * kOneMiB ? StorageWasteSeverity::High : StorageWasteSeverity::Info,
                        pSchema, pTable, cTable, partBytes,
                        trText(QStringLiteral("估算账龄=%1 天, 扫描=%2, 大小=%3")).arg(ageDays).arg(scans).arg(formatStorageBytes(partBytes)),
                        trText(QStringLiteral("分区命名日期超过阈值且访问极少，建议解绑归档至对象存储或冷盘。")), remSql, note));
                }
            }
        }
    }

    reportProgress(progress, 4, 4, trText(QStringLiteral("有界采样过宽字段")));
    if (options.checkOversizedColumns && options.maxTablesToSample > 0) {
        const QString cPred = cleanSchema.isEmpty() ? QStringLiteral("c.table_schema NOT IN ('pg_catalog', 'information_schema')") : QStringLiteral("c.table_schema = %1").arg(sqlLiteral(cleanSchema));
        const QString sql = QStringLiteral(
            "SELECT c.table_schema, c.table_name, c.column_name, c.data_type, COALESCE(c.character_maximum_length, 0), COALESCE(s.n_live_tup, 0) "
            "FROM information_schema.columns c LEFT JOIN pg_stat_user_tables s ON s.schemaname = c.table_schema AND s.relname = c.table_name "
            "WHERE %1 AND ((c.data_type IN ('character varying', 'character') AND COALESCE(c.character_maximum_length, 0) >= 128) OR c.data_type = 'bigint') "
            "ORDER BY 6 DESC LIMIT %2").arg(cPred).arg(std::clamp(options.maxTablesToSample, 1, 100));
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("字段元数据采集")), report, 100);
        if (!report.cancelled && res.error.isEmpty()) {
            QVector<ColumnSampleCandidate> cands;
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const qint64 estRows = cellToInt64(row, 5, 0);
                if (estRows > 0) cands.append(ColumnSampleCandidate{cellToString(row, 0), cellToString(row, 1), cellToString(row, 2), cellToString(row, 3), cellToInt64(row, 4, 0), estRows});
            }
            runBoundedColumnSampling(db, kind, cands, options.sampleRowsPerTable, cancel, report);
        }
    }
}

void scanMySql(Database &db, const ConnectionProfile &profile, const QString &schemaFilter,
               const StorageWasteScanOptions &options, const Cancellation &cancel,
               const std::function<void(int, int, const QString &)> &progress, StorageWasteReport &report) {
    const DatabaseKind kind = profile.driver;
    const QString targetSchema = effectiveSchema(schemaFilter, profile);
    const QString schemaPred = targetSchema.isEmpty() ? QStringLiteral("TABLE_SCHEMA NOT IN ('mysql', 'information_schema', 'performance_schema', 'sys')") : QStringLiteral("TABLE_SCHEMA = %1").arg(sqlLiteral(targetSchema));
    const QString sysPred = targetSchema.isEmpty() ? QStringLiteral("object_schema NOT IN ('mysql', 'information_schema', 'performance_schema', 'sys')") : QStringLiteral("object_schema = %1").arg(sqlLiteral(targetSchema));

    reportProgress(progress, 1, 5, trText(QStringLiteral("检查 MySQL 未使用索引")));
    if (options.checkUnusedIndexes) {
        const QueryResult res = execReadSafe(db, QStringLiteral("SELECT object_schema, object_name, index_name FROM sys.schema_unused_indexes WHERE %1 LIMIT 300").arg(sysPred),
                                             cancel, trText(QStringLiteral("sys.schema_unused_indexes 采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString idxName = cellToString(row, 2);
                if (idxName.compare(QStringLiteral("PRIMARY"), Qt::CaseInsensitive) == 0) continue;
                appendUnusedIndexFinding(report, cellToString(row, 0), cellToString(row, 1), idxName, 0,
                                         trText(QStringLiteral("sys 视图报告未命中查询")),
                                         trText(QStringLiteral("自 performance_schema 统计启动以来未被读取，建议结合业务周期确认后低锁移除。")), kind, StorageWasteSeverity::Warn);
            }
        }
    }

    reportProgress(progress, 2, 5, trText(QStringLiteral("分析 MySQL 冗余与前缀索引")));
    if (options.checkRedundantIndexes) {
        const QString sql = QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, INDEX_NAME, NON_UNIQUE, INDEX_TYPE, GROUP_CONCAT(COLUMN_NAME ORDER BY SEQ_IN_INDEX SEPARATOR ',') "
                                           "FROM information_schema.STATISTICS WHERE %1 GROUP BY TABLE_SCHEMA, TABLE_NAME, INDEX_NAME, NON_UNIQUE, INDEX_TYPE LIMIT 500").arg(schemaPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("索引结构采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            QVector<IndexLayoutInfo> layouts;
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString idxName = cellToString(row, 2);
                layouts.append(IndexLayoutInfo{cellToString(row, 0), cellToString(row, 1), idxName, splitColumnList(cellToString(row, 5)),
                                               cellToInt64(row, 3, 1) == 0, idxName.compare(QStringLiteral("PRIMARY"), Qt::CaseInsensitive) == 0,
                                               cellToString(row, 4), {}, 0, 0});
            }
            report.findings += analyzeRedundantIndexes(layouts, kind);
        }
    }

    reportProgress(progress, 3, 5, trText(QStringLiteral("检查 InnoDB 表碎片 (DATA_FREE)")));
    if (options.checkTableBloat) {
        const QString sql = QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, COALESCE(DATA_LENGTH, 0), COALESCE(INDEX_LENGTH, 0), COALESCE(DATA_FREE, 0) "
                                           "FROM information_schema.TABLES WHERE %1 AND TABLE_TYPE = 'BASE TABLE' ORDER BY DATA_FREE DESC LIMIT 100").arg(schemaPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("表碎片采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString schema = cellToString(row, 0), table = cellToString(row, 1);
                const qint64 dataFree = cellToInt64(row, 4, 0), totalBytes = cellToInt64(row, 2, 0) + cellToInt64(row, 3, 0) + dataFree;
                const double fragPct = totalBytes > 0 ? (100.0 * double(dataFree) / double(totalBytes)) : 0.0;
                if (dataFree >= 64 * kOneMiB && fragPct >= 15.0) {
                    QString note;
                    const QString remSql = buildStorageWasteBloatRemediationSql(schema, table, kind, &note);
                    report.findings.append(makeFinding(StorageWasteCategory::TableBloat, (fragPct >= 35.0 || dataFree >= kOneGiB) ? StorageWasteSeverity::High : StorageWasteSeverity::Warn,
                        schema, table, table, dataFree,
                        trText(QStringLiteral("DATA_FREE=%1 (碎片率 %2%)")).arg(formatStorageBytes(dataFree), QString::number(fragPct, 'f', 1)),
                        trText(QStringLiteral("表存在显著空闲碎片空间，建议通过在线重建回收磁盘与缓冲池开销。")), remSql, note));
                }
            }
        }
    }

    reportProgress(progress, 4, 5, trText(QStringLiteral("检查冷分区")));
    if (options.checkColdPartitions) {
        const QString sql = QStringLiteral("SELECT TABLE_SCHEMA, TABLE_NAME, PARTITION_NAME, PARTITION_DESCRIPTION, COALESCE(DATA_LENGTH, 0) + COALESCE(INDEX_LENGTH, 0) "
                                           "FROM information_schema.PARTITIONS WHERE %1 AND PARTITION_NAME IS NOT NULL ORDER BY 5 DESC LIMIT 100").arg(schemaPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("分区元数据采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString schema = cellToString(row, 0), table = cellToString(row, 1), partName = cellToString(row, 2);
                const QString desc = cellToString(row, 3).remove(QLatin1Char('\''));
                const qint64 partBytes = cellToInt64(row, 4, 0);
                int ageDays = 0;
                if (isNumericDateOlderThan(desc, options.coldPartitionDays, &ageDays) || isNumericDateOlderThan(partName.mid(1), options.coldPartitionDays, &ageDays)) {
                    QString note;
                    const QString remSql = buildColdPartitionRemediationSql(schema, table, partName, kind, &note);
                    report.findings.append(makeFinding(StorageWasteCategory::ColdPartition, partBytes >= 512 * kOneMiB ? StorageWasteSeverity::High : StorageWasteSeverity::Info,
                        schema, table, partName, partBytes,
                        trText(QStringLiteral("分区账龄=%1 天, 大小=%2")).arg(ageDays).arg(formatStorageBytes(partBytes)),
                        trText(QStringLiteral("分区边界日期早于冷数据阈值，建议归档备份后移除以降低维护成本。")), remSql, note));
                }
            }
        }
    }

    reportProgress(progress, 5, 5, trText(QStringLiteral("有界采样过宽字段")));
    if (options.checkOversizedColumns && options.maxTablesToSample > 0) {
        const QString sql = QStringLiteral(
            "SELECT c.TABLE_SCHEMA, c.TABLE_NAME, c.COLUMN_NAME, c.DATA_TYPE, COALESCE(c.CHARACTER_MAXIMUM_LENGTH, 0), COALESCE(t.TABLE_ROWS, 0) "
            "FROM information_schema.COLUMNS c JOIN information_schema.TABLES t ON t.TABLE_SCHEMA = c.TABLE_SCHEMA AND t.TABLE_NAME = c.TABLE_NAME "
            "WHERE c.%1 AND t.TABLE_TYPE = 'BASE TABLE' AND COALESCE(t.TABLE_ROWS, 0) > 0 "
            "AND ((c.DATA_TYPE IN ('varchar', 'char') AND COALESCE(c.CHARACTER_MAXIMUM_LENGTH, 0) >= 128) OR c.DATA_TYPE = 'bigint') "
            "ORDER BY t.TABLE_ROWS DESC LIMIT %2").arg(schemaPred).arg(std::clamp(options.maxTablesToSample, 1, 100));
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("字段元数据采集")), report, 100);
        if (!report.cancelled && res.error.isEmpty()) {
            QVector<ColumnSampleCandidate> cands;
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                cands.append(ColumnSampleCandidate{cellToString(row, 0), cellToString(row, 1), cellToString(row, 2), cellToString(row, 3), cellToInt64(row, 4, 0), cellToInt64(row, 5, 0)});
            }
            runBoundedColumnSampling(db, kind, cands, options.sampleRowsPerTable, cancel, report);
        }
    }
}

void scanClickHouse(Database &db, const ConnectionProfile &profile, const QString &schemaFilter,
                    const StorageWasteScanOptions &options, const Cancellation &cancel,
                    const std::function<void(int, int, const QString &)> &progress, StorageWasteReport &report) {
    const DatabaseKind kind = profile.driver;
    const QString targetDb = effectiveSchema(schemaFilter, profile);
    const QString dbPred = targetDb.isEmpty() ? QStringLiteral("database NOT IN ('system', 'INFORMATION_SCHEMA', 'information_schema')") : QStringLiteral("database = %1").arg(sqlLiteral(targetDb));

    reportProgress(progress, 1, 2, trText(QStringLiteral("检查 ClickHouse 活跃分片与冷分区")));
    if (options.checkTableBloat || options.checkColdPartitions) {
        const QString sql = QStringLiteral("SELECT database, table, partition, count(), sum(bytes_on_disk), sum(rows), toString(max(max_time)) "
                                           "FROM system.parts WHERE active = 1 AND %1 GROUP BY database, table, partition ORDER BY 5 DESC LIMIT 200").arg(dbPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("system.parts 采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString schema = cellToString(row, 0), table = cellToString(row, 1), part = cellToString(row, 2);
                const qint64 activeParts = cellToInt64(row, 3, 0), diskBytes = cellToInt64(row, 4, 0);
                const QString maxTimeStr = cellToString(row, 6);
                if (options.checkTableBloat && activeParts >= 100) {
                    QString note;
                    const QString remSql = buildStorageWasteBloatRemediationSql(schema, table, kind, &note);
                    report.findings.append(makeFinding(StorageWasteCategory::TableBloat, activeParts >= 300 ? StorageWasteSeverity::High : StorageWasteSeverity::Warn,
                        schema, table, part.isEmpty() ? table : part, diskBytes / 10,
                        trText(QStringLiteral("active_parts=%1, 磁盘=%2")).arg(activeParts).arg(formatStorageBytes(diskBytes)),
                        trText(QStringLiteral("活跃分片数量过多会导致查询打开句柄激增与合并压力上升。")), remSql, note));
                }
                int ageDays = 0;
                if (options.checkColdPartitions && isNumericDateOlderThan(maxTimeStr, options.coldPartitionDays, &ageDays)) {
                    QString note;
                    const QString remSql = buildColdPartitionRemediationSql(schema, table, part, kind, &note);
                    report.findings.append(makeFinding(StorageWasteCategory::ColdPartition, diskBytes >= kOneGiB ? StorageWasteSeverity::High : StorageWasteSeverity::Info,
                        schema, table, part, diskBytes,
                        trText(QStringLiteral("max_time=%1 (%2 天), 磁盘=%3")).arg(maxTimeStr.left(10)).arg(ageDays).arg(formatStorageBytes(diskBytes)),
                        trText(QStringLiteral("分区数据时间已超过冷数据阈值，建议迁移至冷存卷或按保留策略清理。")), remSql, note));
                }
            }
        }
    }

    reportProgress(progress, 2, 2, trText(QStringLiteral("检查 ClickHouse 列压缩元数据")));
    if (options.checkOversizedColumns && options.maxTablesToSample > 0) {
        const QString sql = QStringLiteral("SELECT database, table, name, type, data_compressed_bytes, data_uncompressed_bytes "
                                           "FROM system.columns WHERE %1 AND data_uncompressed_bytes > %2 ORDER BY data_compressed_bytes DESC LIMIT %3")
                                .arg(dbPred).arg(50 * kOneMiB).arg(std::clamp(options.maxTablesToSample, 1, 100));
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("system.columns 采集")), report, 100);
        if (!report.cancelled && res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString schema = cellToString(row, 0), table = cellToString(row, 1), colName = cellToString(row, 2), typeName = cellToString(row, 3);
                const qint64 compBytes = cellToInt64(row, 4, 0), uncompBytes = cellToInt64(row, 5, 0);
                const double ratio = compBytes > 0 ? double(uncompBytes) / double(compBytes) : 0.0;
                if (compBytes >= 100 * kOneMiB && ratio < 1.5 && typeName.contains(QStringLiteral("String"))) {
                    const QString remSql = trText(QStringLiteral("-- 请在低峰期验证基数后修改列编码\nALTER TABLE %1 MODIFY COLUMN %2 LowCardinality(%3);"))
                                               .arg(qualifiedObject(schema, table, kind), quoteIdentifier(colName, kind), typeName);
                    report.findings.append(makeFinding(StorageWasteCategory::OverSizedColumn, StorageWasteSeverity::Info,
                        schema, table, table + QLatin1Char('.') + colName, compBytes / 3,
                        trText(QStringLiteral("类型=%1, 压缩比=%2x, 磁盘=%3")).arg(typeName, QString::number(ratio, 'f', 2), formatStorageBytes(compBytes)),
                        trText(QStringLiteral("低压缩比 String 列可评估是否改为 LowCardinality(String) 或显式 CODEC(ZSTD)。")),
                        remSql, trText(QStringLiteral("ClickHouse 修改列类型可能触发后台重写，请先在小分区验证。"))));
                }
            }
        }
    }
}

void scanSqlServer(Database &db, const ConnectionProfile &profile, const QString &schemaFilter,
                   const StorageWasteScanOptions &options, const Cancellation &cancel,
                   const std::function<void(int, int, const QString &)> &progress, StorageWasteReport &report) {
    const DatabaseKind kind = profile.driver;
    const QString schemaPred = schemaFilter.trimmed().isEmpty() ? QStringLiteral("s.name NOT IN ('sys', 'INFORMATION_SCHEMA')") : QStringLiteral("s.name = %1").arg(sqlLiteral(schemaFilter.trimmed()));

    reportProgress(progress, 1, 2, trText(QStringLiteral("检查 SQL Server 未使用与冗余索引")));
    if (options.checkUnusedIndexes || options.checkRedundantIndexes) {
        const QString sql = QStringLiteral(
            "SELECT TOP 300 s.name, t.name, i.name, i.is_unique, i.is_primary_key, i.type_desc, "
            "COALESCE(u.user_seeks, 0) + COALESCE(u.user_scans, 0) + COALESCE(u.user_lookups, 0), "
            "COALESCE(ps.used_page_count, 0) * 8192, "
            "STUFF((SELECT ',' + c.name FROM sys.index_columns ic JOIN sys.columns c ON c.object_id = ic.object_id AND c.column_id = ic.column_id "
            "WHERE ic.object_id = i.object_id AND ic.index_id = i.index_id AND ic.is_included_column = 0 ORDER BY ic.key_ordinal FOR XML PATH('')), 1, 1, ''), "
            "COALESCE(i.filter_definition, '') FROM sys.indexes i JOIN sys.tables t ON t.object_id = i.object_id "
            "JOIN sys.schemas s ON s.schema_id = t.schema_id "
            "LEFT JOIN sys.dm_db_index_usage_stats u ON u.object_id = i.object_id AND u.index_id = i.index_id AND u.database_id = DB_ID() "
            "LEFT JOIN sys.dm_db_partition_stats ps ON ps.object_id = i.object_id AND ps.index_id = i.index_id "
            "WHERE %1 AND i.name IS NOT NULL AND i.type IN (1, 2) ORDER BY 8 DESC").arg(schemaPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("sys.dm_db_index_usage_stats 采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            QVector<IndexLayoutInfo> layouts;
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                IndexLayoutInfo info{cellToString(row, 0), cellToString(row, 1), cellToString(row, 2), splitColumnList(cellToString(row, 8)),
                                     cellToBool(row, 3), cellToBool(row, 4), cellToString(row, 5), cellToString(row, 9), cellToInt64(row, 7, 0), cellToInt64(row, 6, 0)};
                layouts.append(info);
                if (options.checkUnusedIndexes && !info.isPrimary && !info.isUnique && info.scanCount == 0 && info.sizeBytes >= 64 * 1024) {
                    appendUnusedIndexFinding(report, info.schema, info.table, info.indexName, info.sizeBytes,
                                             trText(QStringLiteral("reads=0, 大小=%1")).arg(formatStorageBytes(info.sizeBytes)),
                                             trText(QStringLiteral("自实例重启后未发生 Seek/Scan/Lookup，建议核对业务报表任务后移除。")), kind,
                                             info.sizeBytes >= 100 * kOneMiB ? StorageWasteSeverity::High : StorageWasteSeverity::Warn);
                }
            }
            if (options.checkRedundantIndexes && !layouts.isEmpty()) report.findings += analyzeRedundantIndexes(layouts, kind);
        }
    }

    reportProgress(progress, 2, 2, trText(QStringLiteral("检查 SQL Server 索引物理碎片")));
    if (options.checkTableBloat) {
        const QString sql = QStringLiteral(
            "SELECT TOP 100 s.name, t.name, i.name, ips.avg_fragmentation_in_percent, ips.page_count "
            "FROM sys.dm_db_index_physical_stats(DB_ID(), NULL, NULL, NULL, 'LIMITED') ips "
            "JOIN sys.tables t ON t.object_id = ips.object_id JOIN sys.schemas s ON s.schema_id = t.schema_id "
            "JOIN sys.indexes i ON i.object_id = ips.object_id AND i.index_id = ips.index_id "
            "WHERE %1 AND ips.avg_fragmentation_in_percent >= 30 AND ips.page_count >= 1000 ORDER BY ips.page_count DESC").arg(schemaPred);
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("dm_db_index_physical_stats 采集")), report);
        if (!report.cancelled && res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString schema = cellToString(row, 0), table = cellToString(row, 1), idxName = cellToString(row, 2);
                const double fragPct = cellToDouble(row, 3, 0.0);
                const qint64 pageCount = cellToInt64(row, 4, 0);
                QString note;
                const QString remSql = buildStorageWasteBloatRemediationSql(schema, table, kind, &note);
                report.findings.append(makeFinding(StorageWasteCategory::TableBloat, fragPct >= 50.0 ? StorageWasteSeverity::High : StorageWasteSeverity::Warn,
                    schema, table, idxName.isEmpty() ? table : idxName, static_cast<qint64>(double(pageCount * 8192) * (fragPct / 100.0) * 0.5),
                    trText(QStringLiteral("碎片率=%1%, 页数=%2")).arg(QString::number(fragPct, 'f', 1)).arg(pageCount),
                    trText(QStringLiteral("索引逻辑碎片率偏高，会导致范围扫描产生额外随机 I/O。")), remSql, note));
            }
        }
    }
}

void scanOracleLike(Database &db, const ConnectionProfile &profile, const QString &schemaFilter,
                    const StorageWasteScanOptions &options, const Cancellation &cancel,
                    const std::function<void(int, int, const QString &)> &progress, StorageWasteReport &report) {
    const DatabaseKind kind = profile.driver;
    const QString schemaName = effectiveSchema(schemaFilter, profile);

    reportProgress(progress, 1, 2, trText(QStringLiteral("分析 Oracle/达梦 索引布局")));
    if (options.checkRedundantIndexes) {
        const QString sql = QStringLiteral("SELECT i.table_name, i.index_name, i.uniqueness, i.index_type, LISTAGG(c.column_name, ',') WITHIN GROUP (ORDER BY c.column_position) "
                                           "FROM user_indexes i JOIN user_ind_columns c ON c.index_name = i.index_name AND c.table_name = i.table_name "
                                           "GROUP BY i.table_name, i.index_name, i.uniqueness, i.index_type FETCH FIRST 300 ROWS ONLY");
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("user_indexes 采集")), report);
        if (report.cancelled) return;
        if (res.error.isEmpty()) {
            QVector<IndexLayoutInfo> layouts;
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                layouts.append(IndexLayoutInfo{schemaName, cellToString(row, 0), cellToString(row, 1), splitColumnList(cellToString(row, 4)),
                                               cellToString(row, 2).compare(QStringLiteral("UNIQUE"), Qt::CaseInsensitive) == 0, false, cellToString(row, 3), {}, 0, 0});
            }
            report.findings += analyzeRedundantIndexes(layouts, kind);
        }
    }

    reportProgress(progress, 2, 2, trText(QStringLiteral("检查表统计与空洞块估算")));
    if (options.checkTableBloat) {
        const QString sql = QStringLiteral("SELECT table_name, NVL(num_rows, 0), NVL(blocks, 0), NVL(avg_row_len, 0) FROM user_tables "
                                           "WHERE NVL(blocks, 0) > 1000 ORDER BY blocks DESC FETCH FIRST 100 ROWS ONLY");
        const QueryResult res = execReadSafe(db, sql, cancel, trText(QStringLiteral("user_tables 采集")), report);
        if (!report.cancelled && res.error.isEmpty()) {
            for (int r = 0; r < int(res.rows.size()); ++r) {
                const QVector<QVariant> &row = res.rows.at(r);
                const QString table = cellToString(row, 0);
                const qint64 allocBytes = cellToInt64(row, 2, 0) * 8192, usedBytes = cellToInt64(row, 1, 0) * cellToInt64(row, 3, 0);
                if (allocBytes >= 64 * kOneMiB && usedBytes > 0 && allocBytes > usedBytes * 2) {
                    QString note;
                    const QString remSql = buildStorageWasteBloatRemediationSql(schemaName, table, kind, &note);
                    report.findings.append(makeFinding(StorageWasteCategory::TableBloat, (allocBytes - usedBytes) >= kOneGiB ? StorageWasteSeverity::High : StorageWasteSeverity::Warn,
                        schemaName, table, table, allocBytes - usedBytes,
                        trText(QStringLiteral("blocks=%1 (分配 %2 vs 有效 %3)")).arg(cellToInt64(row, 2, 0)).arg(formatStorageBytes(allocBytes), formatStorageBytes(usedBytes)),
                        trText(QStringLiteral("高水位线显著高于有效数据估算体积，可能存在大量删除/更新后的空闲块。")), remSql, note));
                }
            }
        }
    }
}

} // namespace

QString storageWasteCategoryKey(StorageWasteCategory c) {
    switch (c) {
    case StorageWasteCategory::UnusedIndex: return QStringLiteral("unused_index");
    case StorageWasteCategory::RedundantIndex: return QStringLiteral("redundant_index");
    case StorageWasteCategory::TableBloat: return QStringLiteral("table_bloat");
    case StorageWasteCategory::OverSizedColumn: return QStringLiteral("oversized_column");
    case StorageWasteCategory::ColdPartition: return QStringLiteral("cold_partition");
    }
    return QStringLiteral("unused_index");
}

QString storageWasteCategoryLabel(StorageWasteCategory c) {
    switch (c) {
    case StorageWasteCategory::UnusedIndex: return trText(QStringLiteral("未使用索引"));
    case StorageWasteCategory::RedundantIndex: return trText(QStringLiteral("冗余索引"));
    case StorageWasteCategory::TableBloat: return trText(QStringLiteral("表膨胀与碎片"));
    case StorageWasteCategory::OverSizedColumn: return trText(QStringLiteral("过宽字段"));
    case StorageWasteCategory::ColdPartition: return trText(QStringLiteral("冷分区"));
    }
    return trText(QStringLiteral("未知"));
}

QString storageWasteSeverityKey(StorageWasteSeverity s) {
    return s == StorageWasteSeverity::High ? QStringLiteral("high") : s == StorageWasteSeverity::Warn ? QStringLiteral("warn") : QStringLiteral("info");
}

QString storageWasteSeverityLabel(StorageWasteSeverity s) {
    return s == StorageWasteSeverity::High ? trText(QStringLiteral("高")) : s == StorageWasteSeverity::Warn ? trText(QStringLiteral("中")) : trText(QStringLiteral("提示"));
}

QString formatStorageBytes(qint64 bytes) {
    if (bytes <= 0) return QStringLiteral("0 B");
    const double d = double(bytes);
    if (bytes >= kOneGiB) return QStringLiteral("%1 GiB").arg(QString::number(d / double(kOneGiB), 'f', 2));
    if (bytes >= kOneMiB) return QStringLiteral("%1 MiB").arg(QString::number(d / double(kOneMiB), 'f', 1));
    if (bytes >= 1024LL) return QStringLiteral("%1 KiB").arg(QString::number(d / 1024.0, 'f', 1));
    return QStringLiteral("%1 B").arg(bytes);
}

QString sanitizeStorageConnectionLabel(const ConnectionProfile &profile) {
    if (!profile.name.trimmed().isEmpty()) return profile.name.trimmed();
    if (!profile.host.trimmed().isEmpty() && !profile.database.trimmed().isEmpty())
        return QStringLiteral("%1:%2/%3").arg(profile.host.trimmed()).arg(profile.port).arg(profile.database.trimmed());
    if (!profile.host.trimmed().isEmpty()) return QStringLiteral("%1:%2").arg(profile.host.trimmed()).arg(profile.port);
    return databaseKindName(profile.driver);
}

void finalizeStorageWasteReport(StorageWasteReport &report) {
    report.totalReclaimableBytes = 0;
    report.unusedIndexCount = report.redundantIndexCount = report.bloatCount = report.oversizedColumnCount = report.coldPartitionCount = 0;
    std::stable_sort(report.findings.begin(), report.findings.end(), [](const StorageWasteFinding &a, const StorageWasteFinding &b) {
        if (severityRank(a.severity) != severityRank(b.severity)) return severityRank(a.severity) > severityRank(b.severity);
        if (a.estimatedReclaimBytes != b.estimatedReclaimBytes) return a.estimatedReclaimBytes > b.estimatedReclaimBytes;
        return a.objectName < b.objectName;
    });
    for (int i = 0; i < int(report.findings.size()); ++i) {
        const StorageWasteFinding &f = report.findings.at(i);
        if (f.estimatedReclaimBytes > 0) report.totalReclaimableBytes += f.estimatedReclaimBytes;
        switch (f.category) {
        case StorageWasteCategory::UnusedIndex: ++report.unusedIndexCount; break;
        case StorageWasteCategory::RedundantIndex: ++report.redundantIndexCount; break;
        case StorageWasteCategory::TableBloat: ++report.bloatCount; break;
        case StorageWasteCategory::OverSizedColumn: ++report.oversizedColumnCount; break;
        case StorageWasteCategory::ColdPartition: ++report.coldPartitionCount; break;
        }
    }
}

QVector<StorageWasteFinding> analyzeRedundantIndexes(const QVector<IndexLayoutInfo> &indexes, DatabaseKind kind) {
    QVector<StorageWasteFinding> findings;
    if (int(indexes.size()) < 2) return findings;
    struct NormalizedEntry {
        const IndexLayoutInfo *raw = nullptr;
        QStringList normCols;
        QString normMethod, normPred;
        bool btreeCompat = false;
    };
    QHash<QString, QVector<NormalizedEntry>> byTable;
    for (int i = 0; i < int(indexes.size()); ++i) {
        const IndexLayoutInfo &idx = indexes.at(i);
        const QStringList cols = normalizeColumnList(idx.columns);
        if (cols.isEmpty() || idx.indexName.trimmed().isEmpty()) continue;
        const QString key = normalizeIdent(idx.schema) + QLatin1Char('.') + normalizeIdent(idx.table);
        byTable[key].append(NormalizedEntry{&idx, cols, normalizeAccessMethod(idx.accessMethod),
                                            normalizeFilterPredicate(idx.filterPredicate), isBtreeCompatible(idx.accessMethod)});
    }
    const QList<QString> keys = byTable.keys();
    for (int k = 0; k < int(keys.size()); ++k) {
        const QVector<NormalizedEntry> &group = byTable[keys.at(k)];
        const int n = int(group.size());
        QSet<int> dropped;
        for (int i = 0; i < n; ++i) {
            if (dropped.contains(i) || group.at(i).raw->isPrimary) continue;
            const NormalizedEntry &victim = group.at(i);
            int bestKeeper = -1;
            bool bestIsExact = false;
            for (int j = 0; j < n; ++j) {
                if (i == j || dropped.contains(j)) continue;
                const NormalizedEntry &keeper = group.at(j);
                if (victim.normPred != keeper.normPred) continue;
                const bool exactCols = (victim.normCols == keeper.normCols);
                bool isLeftPrefix = false;
                if (!exactCols && victim.btreeCompat && keeper.btreeCompat && int(victim.normCols.size()) < int(keeper.normCols.size())) {
                    isLeftPrefix = true;
                    for (int c = 0; c < int(victim.normCols.size()); ++c) {
                        if (victim.normCols.at(c) != keeper.normCols.at(c)) { isLeftPrefix = false; break; }
                    }
                }
                if (!victim.btreeCompat || !keeper.btreeCompat) {
                    if (!exactCols || victim.normMethod != keeper.normMethod) continue;
                } else if (!exactCols && !isLeftPrefix) {
                    continue;
                }
                // Never drop a UNIQUE index unless covered by an exact duplicate UNIQUE/PRIMARY index.
                if (victim.raw->isUnique && (!exactCols || (!keeper.raw->isUnique && !keeper.raw->isPrimary))) continue;
                if (exactCols && victim.raw->isUnique == keeper.raw->isUnique && !keeper.raw->isPrimary) {
                    if (keeper.raw->scanCount < victim.raw->scanCount) continue;
                    if (keeper.raw->scanCount == victim.raw->scanCount && keeper.raw->indexName > victim.raw->indexName) continue;
                }
                bestKeeper = j;
                bestIsExact = exactCols;
                if (exactCols) break;
            }
            if (bestKeeper >= 0) {
                dropped.insert(i);
                const IndexLayoutInfo &vRaw = *victim.raw, &kRaw = *group.at(bestKeeper).raw;
                QString note;
                const QString sql = buildStorageWasteLowLockDropIndexSql(vRaw.schema, vRaw.table, vRaw.indexName, kind, &note);
                const StorageWasteSeverity sev = vRaw.sizeBytes >= 50 * kOneMiB ? StorageWasteSeverity::High
                                               : bestIsExact ? StorageWasteSeverity::Warn : StorageWasteSeverity::Info;
                findings.append(makeFinding(StorageWasteCategory::RedundantIndex, sev, vRaw.schema, vRaw.table, vRaw.indexName, vRaw.sizeBytes,
                    trText(QStringLiteral("%1，被 %2 覆盖 (%3)")).arg(bestIsExact ? trText(QStringLiteral("完全重复")) : trText(QStringLiteral("左前缀覆盖")), kRaw.indexName, formatStorageBytes(vRaw.sizeBytes)),
                    trText(QStringLiteral("索引列 (%1) 已被同表索引 %2 (%3) 覆盖，保留两者会重复占用内存与写入 I/O。")).arg(vRaw.columns.join(QStringLiteral(", ")), kRaw.indexName, kRaw.columns.join(QStringLiteral(", "))),
                    sql, note));
            }
        }
    }
    return findings;
}

std::optional<StorageWasteFinding> evaluateOversizedColumn(const QString &schema, const QString &table, const QString &columnName,
                                                           const QString &declaredType, qint64 declaredMaxLen, qint64 actualMaxLen,
                                                           bool hasIntStats, qint64 minIntValue, qint64 maxIntValue,
                                                           qint64 rowEstimate, DatabaseKind kind) {
    if (rowEstimate <= 0 || columnName.trimmed().isEmpty()) return std::nullopt;
    const QString typeLow = declaredType.trimmed().toLower();
    const QString tbl = qualifiedObject(schema, table, kind);
    const QString col = quoteIdentifier(columnName, kind);

    bool isFixedChar = false;
    if (isStringLengthType(typeLow, declaredMaxLen, &isFixedChar)) {
        if (actualMaxLen < 0 || actualMaxLen * 4 > declaredMaxLen) return std::nullopt;
        const qint64 suggestedLen = std::max<qint64>(32, std::min<qint64>(declaredMaxLen / 2, ((actualMaxLen * 2 + 31) / 32) * 32));
        if (suggestedLen >= declaredMaxLen) return std::nullopt;
        const qint64 delta = declaredMaxLen - suggestedLen;
        const qint64 estBytes = isFixedChar ? (delta * rowEstimate) : ((delta * rowEstimate) / 4);
        const QString newType = (isFixedChar ? QStringLiteral("CHAR(%1)") : QStringLiteral("VARCHAR(%1)")).arg(suggestedLen);
        const QString sql = isPgCompatEngine(kind) ? QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 TYPE %3;").arg(tbl, col, newType)
                          : kind == DatabaseKind::SQLServer ? QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 %3;").arg(tbl, col, newType)
                          : isOracleOrDameng(kind) ? QStringLiteral("ALTER TABLE %1 MODIFY (%2 %3);").arg(tbl, col, newType)
                                                   : QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 %3;").arg(tbl, col, newType);
        const QString note = isPgCompatEngine(kind) ? trText(QStringLiteral("PostgreSQL 缩短 VARCHAR 长度通常仅改元数据，建议先在备库验证。"))
                           : kind == DatabaseKind::SQLServer ? trText(QStringLiteral("SQL Server 缩短列宽可能短暂加 SCH-M 锁，请在低峰期执行。"))
                           : isOracleOrDameng(kind) ? trText(QStringLiteral("Oracle/达梦 缩短列宽仅在无超长行时成功，请在维护窗口评估锁表。"))
                                                    : trText(QStringLiteral("MySQL 跨长度桶变更可能触发 COPY 重建，大表建议使用 gh-ost / pt-osc。"));
        const StorageWasteSeverity sev = (declaredMaxLen >= 512 && estBytes >= 10 * kOneMiB) ? StorageWasteSeverity::High
                                       : (estBytes >= kOneMiB || declaredMaxLen >= 256) ? StorageWasteSeverity::Warn : StorageWasteSeverity::Info;
        return makeFinding(StorageWasteCategory::OverSizedColumn, sev, schema, table, table + QLatin1Char('.') + columnName, estBytes,
                           trText(QStringLiteral("声明=%1, 采样最大=%2, 建议=%3")).arg(declaredMaxLen).arg(actualMaxLen).arg(suggestedLen),
                           trText(QStringLiteral("声明宽度远大于样本最大长度，过宽列定义会抬高排序内存估算与行宽风险。")), sql, note);
    }

    if (hasIntStats && isBigIntType(typeLow)) {
        const bool fitsSmall = (minIntValue >= -16384 && maxIntValue <= 16383);
        const bool fitsInt = (minIntValue >= -1073741824LL && maxIntValue <= 1073741823LL);
        if (!fitsSmall && !fitsInt) return std::nullopt;
        const QString targetType = fitsSmall ? QStringLiteral("SMALLINT") : QStringLiteral("INT");
        const qint64 estBytes = (fitsSmall ? 6 : 4) * rowEstimate;
        const QString sql = isPgCompatEngine(kind) ? QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 TYPE %3;").arg(tbl, col, targetType)
                          : kind == DatabaseKind::SQLServer ? QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 %3;").arg(tbl, col, targetType)
                                                            : QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 %3;").arg(tbl, col, targetType);
        const QString note = isPgCompatEngine(kind) ? trText(QStringLiteral("PostgreSQL 缩小整数类型会重写整表并持有排他锁，大表请用 pg_repack。"))
                           : kind == DatabaseKind::SQLServer ? trText(QStringLiteral("SQL Server 整数类型收缩需重写数据页，请在低峰期变更。"))
                                                             : trText(QStringLiteral("MySQL 变更整数宽度通常需要重建表，大表建议使用 gh-ost / pt-osc。"));
        const StorageWasteSeverity sev = estBytes >= 50 * kOneMiB ? StorageWasteSeverity::High
                                       : estBytes >= 5 * kOneMiB ? StorageWasteSeverity::Warn : StorageWasteSeverity::Info;
        return makeFinding(StorageWasteCategory::OverSizedColumn, sev, schema, table, table + QLatin1Char('.') + columnName, estBytes,
                           trText(QStringLiteral("BIGINT 采样=[%1, %2], 可收敛为 %3")).arg(minIntValue).arg(maxIntValue).arg(targetType),
                           trText(QStringLiteral("采样值域远小于 64 位整数上限（已预留 50% 安全余量），收敛类型可降低每行及二级索引宽度。")), sql, note);
    }
    return std::nullopt;
}

QString buildStorageWasteLowLockDropIndexSql(const QString &schema, const QString &table, const QString &indexName,
                                             DatabaseKind kind, QString *lowLockNoteOut) {
    const QString qIdx = quoteIdentifier(indexName.trimmed(), kind), qTbl = qualifiedObject(schema, table, kind);
    if (isPgCompatEngine(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("使用 CONCURRENTLY 在线删除，不阻塞读写（需在事务块外执行）。"));
        return QStringLiteral("DROP INDEX CONCURRENTLY IF EXISTS %1;").arg(qualifiedObject(schema, indexName, kind));
    }
    if (isMySqlFamily(kind)) {
        if (kind == DatabaseKind::TiDB) {
            if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("TiDB 默认在线异步执行 DDL 删除索引，不阻塞业务读写。"));
            return QStringLiteral("DROP INDEX %1 ON %2;").arg(qIdx, qTbl);
        }
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("InnoDB 通过 INPLACE + LOCK=NONE 仅变更元数据，无表级写锁。"));
        return QStringLiteral("ALTER TABLE %1 DROP INDEX %2, ALGORITHM=INPLACE, LOCK=NONE;").arg(qTbl, qIdx);
    }
    if (kind == DatabaseKind::SQLServer) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("非聚集索引删除通常为轻量元数据操作，请在低峰期确认依赖查询。"));
        return QStringLiteral("DROP INDEX %1 ON %2;").arg(qIdx, qTbl);
    }
    if (isOracleOrDameng(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("使用 ONLINE 降低锁表影响；建议先设置为 INVISIBLE 观察一个业务周期。"));
        return QStringLiteral("DROP INDEX %1 ONLINE;").arg(qualifiedObject(schema, indexName, kind));
    }
    if (kind == DatabaseKind::ClickHouse) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("ClickHouse 删除跳数索引会触发异步元数据变更。"));
        return QStringLiteral("ALTER TABLE %1 DROP INDEX %2;").arg(qTbl, qIdx);
    }
    if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("请审阅索引依赖并在低峰期执行。"));
    return QStringLiteral("DROP INDEX IF EXISTS %1;").arg(qualifiedObject(schema, indexName, kind));
}

QString buildStorageWasteBloatRemediationSql(const QString &schema, const QString &table, DatabaseKind kind, QString *lowLockNoteOut) {
    const QString qTbl = qualifiedObject(schema, table, kind);
    if (isPgCompatEngine(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("VACUUM (ANALYZE) 不阻塞读写；若需回收磁盘请优先使用 pg_repack 而非 VACUUM FULL。"));
        return trText(QStringLiteral("VACUUM (ANALYZE, VERBOSE) %1;\n-- 如需在线回收磁盘空间（避免 VACUUM FULL 锁表）：\n-- pg_repack -t %1")).arg(qTbl);
    }
    if (isMySqlFamily(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("OPTIMIZE TABLE 会重建表空间，大表建议用 gh-ost / pt-online-schema-change 低锁执行。"));
        return trText(QStringLiteral("OPTIMIZE NO_WRITE_TO_BINLOG TABLE %1;\n-- 大表推荐：gh-ost / pt-online-schema-change --alter=\"ENGINE=InnoDB\" --execute")).arg(qTbl);
    }
    if (kind == DatabaseKind::ClickHouse) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("OPTIMIZE FINAL 会产生较高 I/O，建议在低峰期按分区执行。"));
        return QStringLiteral("OPTIMIZE TABLE %1 FINAL;").arg(qTbl);
    }
    if (kind == DatabaseKind::SQLServer) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("ONLINE=ON 仅在企业版/Azure SQL 可用；低碎片率可先用 REORGANIZE。"));
        return QStringLiteral("ALTER INDEX ALL ON %1 REBUILD WITH (ONLINE = ON);").arg(qTbl);
    }
    if (isOracleOrDameng(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("SHRINK SPACE COMPACT 低锁回收空闲块，需要表启用 ROW MOVEMENT。"));
        return QStringLiteral("ALTER TABLE %1 SHRINK SPACE COMPACT;").arg(qTbl);
    }
    if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("请在低峰期审阅表维护影响后执行。"));
    return QStringLiteral("VACUUM;");
}

QString buildColdPartitionRemediationSql(const QString &schema, const QString &table, const QString &partitionName,
                                         DatabaseKind kind, QString *lowLockNoteOut) {
    const QString qTbl = qualifiedObject(schema, table, kind), cleanPart = partitionName.trimmed();
    if (kind == DatabaseKind::ClickHouse) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("推荐先 MOVE 至冷存卷或备份对象存储，确认无查询后再 DROP PARTITION。"));
        return trText(QStringLiteral("ALTER TABLE %1 MOVE PARTITION %2 TO VOLUME 'cold';\n-- 确认过期后可执行：\n-- ALTER TABLE %1 DROP PARTITION %2;")).arg(qTbl, sqlLiteral(cleanPart));
    }
    if (isPgCompatEngine(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("DETACH PARTITION CONCURRENTLY 仅持轻量锁，解绑后可离线归档。"));
        return QStringLiteral("ALTER TABLE %1 DETACH PARTITION %2 CONCURRENTLY;").arg(qTbl, qualifiedObject(schema, cleanPart, kind));
    }
    if (isMySqlFamily(kind)) {
        if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("DROP PARTITION 为元数据操作且不可回滚，请先导出冷数据归档。"));
        return trText(QStringLiteral("-- 请先确认备份已完成\nALTER TABLE %1 DROP PARTITION %2;")).arg(qTbl, quoteIdentifier(cleanPart, kind));
    }
    if (lowLockNoteOut) *lowLockNoteOut = trText(QStringLiteral("请先导出冷分区备份并确认保留期策略。"));
    return trText(QStringLiteral("-- 建议归档冷分区 %1（表 %2）")).arg(cleanPart, qTbl);
}

StorageWasteReport runStorageWasteAnalysis(Database &db, const ConnectionProfile &profile, const QString &schemaFilter,
                                           const StorageWasteScanOptions &options, const Cancellation &cancel,
                                           std::function<void(int, int, const QString &)> progress) {
    StorageWasteReport report;
    report.engineName = databaseKindName(profile.driver);
    report.connectionLabel = sanitizeStorageConnectionLabel(profile);
    report.generatedAtIso = nowIsoUtc();
    if (isCancelled(cancel)) { report.cancelled = true; return report; }
    const DatabaseKind kind = profile.driver;
    if (isPgCompatEngine(kind)) scanPostgres(db, profile, schemaFilter, options, cancel, progress, report);
    else if (isMySqlFamily(kind)) scanMySql(db, profile, schemaFilter, options, cancel, progress, report);
    else if (kind == DatabaseKind::ClickHouse) scanClickHouse(db, profile, schemaFilter, options, cancel, progress, report);
    else if (kind == DatabaseKind::SQLServer) scanSqlServer(db, profile, schemaFilter, options, cancel, progress, report);
    else if (isOracleOrDameng(kind)) scanOracleLike(db, profile, schemaFilter, options, cancel, progress, report);
    else report.warnings.append(trText(QStringLiteral("当前引擎 (%1) 暂不支持自动存储瘦身采集，已返回空报告。")).arg(databaseKindName(kind)));
    finalizeStorageWasteReport(report);
    return report;
}

QString renderStorageWasteMarkdown(const StorageWasteReport &report) {
    QString out;
    out += QStringLiteral("# %1\n\n").arg(trText(QStringLiteral("数据库存储瘦身与成本评估报告")));
    out += QStringLiteral("- **%1**: %2\n- **%3**: %4\n- **%5**: %6\n- **%7**: %8\n")
               .arg(trText(QStringLiteral("引擎")), report.engineName, trText(QStringLiteral("连接")), report.connectionLabel,
                    trText(QStringLiteral("生成时间")), report.generatedAtIso, trText(QStringLiteral("预计可释放空间")), formatStorageBytes(report.totalReclaimableBytes));
    out += QStringLiteral("- **%1**: %2 / %3 / %4 / %5 / %6\n\n")
               .arg(trText(QStringLiteral("发现统计 (未使用/冗余/膨胀/过宽字段/冷分区)")))
               .arg(report.unusedIndexCount).arg(report.redundantIndexCount).arg(report.bloatCount).arg(report.oversizedColumnCount).arg(report.coldPartitionCount);
    if (report.findings.isEmpty()) {
        out += trText(QStringLiteral("> 未发现明显的存储与索引浪费项。\n\n"));
    } else {
        out += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 |\n| --- | --- | --- | ---: | --- | --- |\n")
                   .arg(trText(QStringLiteral("严重度")), trText(QStringLiteral("类别")), trText(QStringLiteral("对象")),
                        trText(QStringLiteral("预计释放")), trText(QStringLiteral("指标摘要")), trText(QStringLiteral("低锁提示")));
        for (int i = 0; i < int(report.findings.size()); ++i) {
            const StorageWasteFinding &f = report.findings.at(i);
            const QString obj = f.schema.isEmpty() ? f.objectName : f.schema + QLatin1Char('.') + f.objectName;
            out += QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 |\n")
                       .arg(mdEscapeCell(storageWasteSeverityLabel(f.severity)), mdEscapeCell(storageWasteCategoryLabel(f.category)),
                            mdEscapeCell(obj), mdEscapeCell(formatStorageBytes(f.estimatedReclaimBytes)),
                            mdEscapeCell(f.metricSummary), mdEscapeCell(f.lowLockNote));
        }
        out += QStringLiteral("\n## %1\n\n").arg(trText(QStringLiteral("审阅 SQL 建议")));
        for (int i = 0; i < int(report.findings.size()); ++i) {
            const StorageWasteFinding &f = report.findings.at(i);
            if (f.remediationSql.trimmed().isEmpty()) continue;
            const QString obj = f.schema.isEmpty() ? f.objectName : f.schema + QLatin1Char('.') + f.objectName;
            out += QStringLiteral("### %1. [%2] %3\n\n").arg(i + 1).arg(storageWasteCategoryLabel(f.category), obj);
            if (!f.lowLockNote.isEmpty()) out += QStringLiteral("> %1\n\n").arg(f.lowLockNote);
            out += QStringLiteral("```sql\n%1\n```\n\n").arg(f.remediationSql.trimmed());
        }
    }
    if (!report.warnings.isEmpty()) {
        out += QStringLiteral("## %1\n\n").arg(trText(QStringLiteral("采集告警")));
        for (int i = 0; i < int(report.warnings.size()); ++i) out += QStringLiteral("- %1\n").arg(report.warnings.at(i));
    }
    return out;
}

QString renderStorageWasteSql(const StorageWasteReport &report) {
    QString out;
    out += QStringLiteral("-- %1\n-- %2: %3 | %4: %5 | %6: %7\n\n")
               .arg(trText(QStringLiteral("Quesail 存储瘦身建议脚本（仅审阅，不会自动执行）")),
                    trText(QStringLiteral("引擎")), report.engineName, trText(QStringLiteral("连接")), report.connectionLabel,
                    trText(QStringLiteral("预计可释放")), formatStorageBytes(report.totalReclaimableBytes));
    for (int i = 0; i < int(report.findings.size()); ++i) {
        const StorageWasteFinding &f = report.findings.at(i);
        if (f.remediationSql.trimmed().isEmpty()) continue;
        const QString obj = f.schema.isEmpty() ? f.objectName : f.schema + QLatin1Char('.') + f.objectName;
        out += QStringLiteral("-- [%1/%2] %3 | %4\n").arg(storageWasteSeverityLabel(f.severity), storageWasteCategoryLabel(f.category), obj, f.metricSummary);
        if (!f.lowLockNote.isEmpty()) out += QStringLiteral("-- %1: %2\n").arg(trText(QStringLiteral("低锁提示")), f.lowLockNote);
        out += f.remediationSql.trimmed() + QStringLiteral("\n\n");
    }
    return out;
}

} // namespace quesail
