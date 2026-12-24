// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_profile_analyzer.hpp"

#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxQueryIdLength = 128;
constexpr qint64 kLargeBroadcastRowsThreshold = 100000;
constexpr qint64 kCriticalBroadcastRowsThreshold = 1000000;
constexpr double kBeSkewWarningRatio = 3.0;
constexpr double kBeSkewCriticalRatio = 5.0;

bool containsControlChars(const QString &text, bool allowNewlines) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

bool isValidQueryIdChar(QChar ch) {
    const ushort u = ch.unicode();
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
           (u >= '0' && u <= '9') || u == '-' || u == '_';
}

QString validateQueryId(const QString &raw) {
    const QString id = raw.trimmed();
    if (id.isEmpty())
        throw std::runtime_error(trText(QStringLiteral("Query ID 不能为空")).toStdString());
    if (int(id.size()) > kMaxQueryIdLength) {
        throw std::runtime_error(
            trText(QStringLiteral("Query ID 长度超出限制（最多 %1 个字符）")).arg(kMaxQueryIdLength).toStdString());
    }
    for (int i = 0; i < int(id.size()); ++i) {
        if (!isValidQueryIdChar(id.at(i))) {
            throw std::runtime_error(
                trText(QStringLiteral("Query ID 包含非法字符，仅允许字母、数字、连字符和下划线")).toStdString());
        }
    }
    return id;
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QString stringCell(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant &v = row.at(index);
    return (!v.isValid() || v.isNull()) ? QString{} : v.toString();
}

double parseDurationMs(const QString &rawText, bool *okOut = nullptr) {
    if (okOut) *okOut = false;
    QString text = rawText.trimmed();
    if (text.isEmpty()) return 0.0;
    text.replace(QChar(0x00B5), QLatin1Char('u'));
    text.replace(QChar(0x03BC), QLatin1Char('u'));
    static const QRegularExpression tokenRe(
        QStringLiteral(R"((\d+(?:\.\d+)?)\s*(ns|us|ms|s|m|h))"), QRegularExpression::CaseInsensitiveOption);
    auto it = tokenRe.globalMatch(text);
    double totalMs = 0.0;
    bool found = false;
    while (it.hasNext()) {
        const auto m = it.next();
        bool numOk = false;
        const double val = m.captured(1).toDouble(&numOk);
        if (!numOk || !std::isfinite(val)) continue;
        const QString u = m.captured(2).toLower();
        if (u == QLatin1String("ns")) totalMs += val / 1000000.0;
        else if (u == QLatin1String("us")) totalMs += val / 1000.0;
        else if (u == QLatin1String("ms")) totalMs += val;
        else if (u == QLatin1String("s")) totalMs += val * 1000.0;
        else if (u == QLatin1String("m")) totalMs += val * 60000.0;
        else if (u == QLatin1String("h")) totalMs += val * 3600000.0;
        found = true;
    }
    if (found && okOut) *okOut = true;
    return found ? totalMs : 0.0;
}

qint64 parseCountValue(const QString &rawText, bool *okOut = nullptr) {
    if (okOut) *okOut = false;
    const QString text = rawText.trimmed();
    if (text.isEmpty()) return 0;
    static const QRegularExpression parenRe(QStringLiteral(R"(\(\s*([\d,]+)\s*\))"));
    const auto pm = parenRe.match(text);
    if (pm.hasMatch()) {
        QString digits = pm.captured(1);
        digits.remove(QLatin1Char(','));
        bool ok = false;
        const qint64 n = digits.toLongLong(&ok);
        if (ok) {
            if (okOut) *okOut = true;
            return n;
        }
    }
    static const QRegularExpression numRe(
        QStringLiteral(R"(^([\d,]+(?:\.\d+)?)\s*([KMBT]?)\b)"), QRegularExpression::CaseInsensitiveOption);
    const auto m = numRe.match(text);
    if (!m.hasMatch()) return 0;
    QString numStr = m.captured(1);
    numStr.remove(QLatin1Char(','));
    bool ok = false;
    const double base = numStr.toDouble(&ok);
    if (!ok || !std::isfinite(base)) return 0;
    const QString s = m.captured(2).toUpper();
    double mult = 1.0;
    if (s == QLatin1String("K")) mult = 1000.0;
    else if (s == QLatin1String("M")) mult = 1000000.0;
    else if (s == QLatin1String("B")) mult = 1000000000.0;
    else if (s == QLatin1String("T")) mult = 1000000000000.0;
    if (okOut) *okOut = true;
    return static_cast<qint64>(std::llround(base * mult));
}

double parseBytesValue(const QString &rawText, bool *okOut = nullptr) {
    if (okOut) *okOut = false;
    static const QRegularExpression byteRe(
        QStringLiteral(R"(([\d,]+(?:\.\d+)?)\s*(PiB|TiB|GiB|MiB|KiB|PB|TB|GB|MB|KB|B)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = byteRe.match(rawText);
    if (!m.hasMatch()) return 0.0;
    QString numStr = m.captured(1);
    numStr.remove(QLatin1Char(','));
    bool ok = false;
    const double val = numStr.toDouble(&ok);
    if (!ok || !std::isfinite(val)) return 0.0;
    const QString u = m.captured(2).toUpper();
    double mult = 1.0;
    if (u == QLatin1String("KB") || u == QLatin1String("KIB")) mult = 1024.0;
    else if (u == QLatin1String("MB") || u == QLatin1String("MIB")) mult = 1024.0 * 1024.0;
    else if (u == QLatin1String("GB") || u == QLatin1String("GIB")) mult = 1024.0 * 1024.0 * 1024.0;
    else if (u == QLatin1String("TB") || u == QLatin1String("TIB")) mult = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    else if (u == QLatin1String("PB") || u == QLatin1String("PIB")) mult = 1024.0 * 1024.0 * 1024.0 * 1024.0 * 1024.0;
    if (okOut) *okOut = true;
    return val * mult;
}

int severityRank(const QString &severity) {
    if (severity == QLatin1String("critical")) return 3;
    if (severity == QLatin1String("warning")) return 2;
    return 1;
}

void upsertDiagnostic(QVector<DorisProfileDiagnostic> &diags,
                      const QString &code, const QString &severity,
                      const QString &title, const QString &detail,
                      const QString &suggestion) {
    for (int i = 0; i < int(diags.size()); ++i) {
        if (diags.at(i).code == code) {
            DorisProfileDiagnostic &ex = diags[i];
            if (severityRank(severity) > severityRank(ex.severity))
                ex.severity = severity;
            if (!detail.isEmpty() && !ex.detail.contains(detail) && int(ex.detail.size()) < 480)
                ex.detail += QStringLiteral("；") + detail;
            return;
        }
    }
    DorisProfileDiagnostic d;
    d.severity = severity;
    d.code = code;
    d.title = title;
    d.detail = detail;
    d.suggestion = suggestion;
    diags.append(d);
}

QString formatDurationBrief(double ms) {
    return ms >= 1000.0
        ? QString::number(ms / 1000.0, 'f', 2) + QStringLiteral(" s")
        : QString::number(ms, 'f', 2) + QStringLiteral(" ms");
}

struct OperatorScanState {
    bool isScan = false, isJoin = false, hasPredicates = false, hasKeyRange = false;
    bool preAggOff = false, noKeyRange = false, hasRowCountFromMetric = false;
    QString rollupText, tableText;
    qint64 cardinality = 0;
};

void appendDetailSnippet(DorisProfileOperator &op, const QString &snippet) {
    const QString clean = snippet.trimmed();
    if (clean.isEmpty() || int(op.detail.size()) >= 240) return;
    if (op.detail.isEmpty()) op.detail = clean;
    else if (!op.detail.contains(clean)) op.detail += QStringLiteral(" | ") + clean;
}

bool isMeaningfulKeyRange(const QString &value) {
    const QString t = value.trimmed();
    const QString u = t.toUpper();
    if (t.isEmpty() || u == QLatin1String("NONE") || u == QLatin1String("<NONE>") ||
        u == QLatin1String("[]") || u == QLatin1String("NO_KEY_RANGE") || u == QLatin1String("NULL"))
        return false;
    return !(t.contains(QChar(0x221E)) && t.contains(QLatin1Char('-')) && t.contains(QLatin1Char('+')));
}

bool isMeaningfulPredicates(const QString &value) {
    const QString u = value.trimmed().toUpper();
    return !u.isEmpty() && u != QLatin1String("NONE") && u != QLatin1String("<NONE>") &&
           u != QLatin1String("[]") && u != QLatin1String("NULL");
}

void finalizeOperatorDiagnostics(const DorisProfileOperator &op,
                                 const OperatorScanState &st,
                                 DorisProfileReport &report) {
    const QString opLabel = op.id.isEmpty() ? op.name : QStringLiteral("%1 (id=%2)").arg(op.name, op.id);
    if (op.partitionsTotal > 1 && op.partitionsSelected == op.partitionsTotal) {
        const QString sev = (op.partitionsTotal >= 32 || op.rowsRead >= 10000000)
            ? QStringLiteral("critical") : QStringLiteral("warning");
        upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_FULL_PARTITION_SCAN"), sev,
            trText(QStringLiteral("全分区扫描")),
            trText(QStringLiteral("算子 %1 扫描了全部 %2/%3 个分区")).arg(opLabel).arg(op.partitionsSelected).arg(op.partitionsTotal),
            trText(QStringLiteral("在 WHERE 条件中增加分区列过滤，避免对分区列使用函数或隐式类型转换。")));
    }
    if (st.preAggOff || st.noKeyRange || (st.isScan && st.hasPredicates && !st.hasKeyRange)) {
        QString reason;
        if (st.preAggOff && !st.rollupText.isEmpty())
            reason = trText(QStringLiteral("算子 %1 (rollup=%2) PREAGGREGATION 为 OFF")).arg(opLabel, st.rollupText);
        else if (st.preAggOff)
            reason = trText(QStringLiteral("算子 %1 PREAGGREGATION 为 OFF")).arg(opLabel);
        else if (st.noKeyRange)
            reason = trText(QStringLiteral("算子 %1 未命中前缀索引范围 (NO_KEY_RANGE)")).arg(opLabel);
        else
            reason = trText(QStringLiteral("算子 %1 存在过滤谓词但未命中前缀索引键范围")).arg(opLabel);
        upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_PREFIX_INDEX_MISS"), QStringLiteral("warning"),
            trText(QStringLiteral("未命中前缀索引或关闭预聚合")), reason,
            trText(QStringLiteral("检查过滤条件是否包含表的前导 Sort Key 列，避免使用 OR/前导模糊匹配或非等值打断前缀索引。")));
    }
    if (op.joinDistribution.contains(QStringLiteral("BROADCAST"), Qt::CaseInsensitive)) {
        report.hasBroadcastJoin = true;
        const qint64 rows = std::max({op.rowsReturned, op.rowsRead, st.cardinality});
        if (rows >= kLargeBroadcastRowsThreshold) {
            upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_LARGE_BROADCAST_JOIN"),
                rows >= kCriticalBroadcastRowsThreshold ? QStringLiteral("critical") : QStringLiteral("warning"),
                trText(QStringLiteral("大表 Broadcast Join")),
                trText(QStringLiteral("算子 %1 使用 BROADCAST 分发，涉及行数约 %2")).arg(opLabel).arg(rows),
                trText(QStringLiteral("将小表放到右侧并更新统计信息 (ANALYZE TABLE)，或改用 SHUFFLE/COLOCATE Join。")));
        }
    }
}

struct AnalyzerRegexes {
    QRegularExpression fragment{QStringLiteral(R"(^\s*(?:PLAN\s+)?FRAGMENT\s+([A-Za-z0-9_-]+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression profileOp{QStringLiteral(R"(^\s*(?:[-+|*│├└─\s]*)([A-Za-z][A-Za-z0-9_]*(?:_NODE|_OPERATOR|Operator|Node|SCAN|JOIN))\s*\(\s*(?:(?:id|plan_node_id)\s*=\s*)?(\d+)\s*\)(.*)$)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression explainOp{QStringLiteral(R"(^\s*(?:[|│├└─+\-\s]*)(\d+)\s*:\s*([A-Za-z][A-Za-z0-9_ /()=-]*))")};
    QRegularExpression trailingId{QStringLiteral(R"(\s*\(\s*(?:id|plan_node_id)\s*=\s*\d+\s*\)\s*$)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression activeTime{QStringLiteral(R"(\b(?:Active|actual\s+time|TotalTime|ExecTime)\s*[:=]\s*((?:\d+(?:\.\d+)?\s*(?:ns|us|\x{00B5}s|\x{03BC}s|ms|s|m|h)\s*)+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression nonChildPct{QStringLiteral(R"((?:%\s*)?non-child\s*:\s*([\d.]+)\s*%)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression topTotalTime{QStringLiteral(R"(^\s*(?:Total|TotalTime|Execution\s+Time|Query\s+Execution\s+Time)\s*[:=]\s*((?:\d+(?:\.\d+)?\s*(?:ns|us|\x{00B5}s|\x{03BC}s|ms|s|m|h)\s*)+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression rowsReturned{QStringLiteral(R"(\b(?:RowsReturned|rows\s+returned|actual\s+rows|rows)\s*[:=]\s*([\d,]+(?:\.\d+)?\s*[KMBT]?(?:\s*\([\d,]+\))?))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression rowsRead{QStringLiteral(R"(\b(?:RowsRead|rows\s+read|RawRowsRead|ScannerRowsRead)\s*[:=]\s*([\d,]+(?:\.\d+)?\s*[KMBT]?(?:\s*\([\d,]+\))?))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression cardinality{QStringLiteral(R"(\bcardinality\s*[:=]\s*([\d,]+(?:\.\d+)?\s*[KMBT]?))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression bytesRead{QStringLiteral(R"(\b(?:BytesRead|bytes\s+read|ScannerBytesRead|ReadBytes)\s*[:=]\s*([\d,]+(?:\.\d+)?\s*(?:PiB|TiB|GiB|MiB|KiB|PB|TB|GB|MB|KB|B))\b)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression partitions{QStringLiteral(R"(\bpartitions\s*=\s*(\d+)\s*/\s*(\d+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression tablets{QStringLiteral(R"(\btablets?\s*=\s*(\d+)\s*/\s*(\d+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression joinOp{QStringLiteral(R"(\b(?:join\s+op|join\s+distribution|distribution\s+type)\s*[:=]\s*([A-Z_]+(?:\s*\[\s*[A-Z_]+\s*\])?))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression broadcastTag{QStringLiteral(R"(\bBROADCAST\b)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression preAggOff{QStringLiteral(R"(\bPREAGGREGATION\s*:\s*OFF\b)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression noKeyRange{QStringLiteral(R"(\bNO[\s_]+KEY[\s_]+RANGE\b)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression predicates{QStringLiteral(R"(\bPREDICATES\s*:\s*(.+)$)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression keyRange{QStringLiteral(R"(\b(?:key|key\s+range|short\s+key|prefix\s+key)\s*:\s*(.*)$)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression table{QStringLiteral(R"(\bTABLE\s*:\s*([^\s,;(]+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression rollup{QStringLiteral(R"(\brollup\s*:\s*([^\s,;()]+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression skewStats{QStringLiteral(R"(\b(max|min|avg)\s*[:=]?\s*(\d+(?:\.\d+)?\s*(?:ns|us|ms|s|m|h)))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression instanceHeader{QStringLiteral(R"(^\s*(?:[-+|│├└─\s]*)(?:Instance|Backend|BE)\s+([A-Za-z0-9_.:-]+)(.*)$)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression spillMetric{QStringLiteral(R"(\b(SpillWriteBytes|SpillReadBytes|SpillBytes|SpillFileCount|SpillTotalTime|RevocableMemBytes|RevocableMemory|Spill)\s*[:=]\s*([^\n,;)]+))"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression mvMention{QStringLiteral(R"(\b(?:MaterializedView|materialized\s+view|sync_mv|async_mv|MaterializedViewRewrite\w*)\b)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression mvFail{QStringLiteral(R"(\b(?:chosen\s*[:=]\s*false|NOT_CHOSEN|not\s+chosen|failed|rejected|miss|rewrite\s+fail(?:ed)?)\b)"), QRegularExpression::CaseInsensitiveOption};
    QRegularExpression mvHit{QStringLiteral(R"(\b(?:chosen\s*[:=]\s*true|rewrite\s*[:=]\s*success|rewritten|\bhit\b|\bCHOSEN\b)\b)"), QRegularExpression::CaseInsensitiveOption};
};

const AnalyzerRegexes &regexes() {
    static const AnalyzerRegexes rx;
    return rx;
}

bool isNonEmptyMvSummary(const QString &line) {
    const int colon = line.indexOf(QLatin1Char(':'));
    const QString rhs = (colon >= 0) ? line.mid(colon + 1).trimmed().toLower() : QString{};
    return !rhs.isEmpty() && rhs != QLatin1String("none") &&
           rhs != QLatin1String("empty") && rhs != QLatin1String("[]") && rhs != QLatin1String("0");
}

void checkSpillMetric(const QString &line, const QString &lowerLine, DorisProfileReport &report) {
    if (lowerLine.contains(QLatin1String("enable_spill")) ||
        lowerLine.contains(QLatin1String("spill_mode")) ||
        lowerLine.contains(QLatin1String("spill_storage"))) {
        return;
    }
    const auto spm = regexes().spillMetric.match(line);
    if (!spm.hasMatch()) return;
    const QString key = spm.captured(1);
    const QString val = spm.captured(2).trimmed();
    const QString kl = key.toLower();
    bool ok = false;
    bool triggered = false;
    if (kl.contains(QLatin1String("bytes")) || kl == QLatin1String("revocablememory")) {
        triggered = parseBytesValue(val, &ok) > 0.0 && ok;
    } else if (kl.contains(QLatin1String("time"))) {
        triggered = parseDurationMs(val, &ok) > 0.0 && ok;
    } else if (kl.contains(QLatin1String("count"))) {
        triggered = parseCountValue(val, &ok) > 0 && ok;
    } else {
        const QString vl = val.toLower();
        if (vl != QLatin1String("false") && vl != QLatin1String("0") &&
            vl != QLatin1String("none") && vl != QLatin1String("off")) {
            bool okB = false, okC = false;
            triggered = (parseBytesValue(val, &okB) > 0.0 && okB) || (parseCountValue(val, &okC) > 0 && okC);
        }
    }
    if (triggered) {
        upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_SPILL_TO_DISK"), QStringLiteral("critical"),
            trText(QStringLiteral("查询发生磁盘落盘 (Spill)")),
            trText(QStringLiteral("检测到 %1: %2")).arg(key, val),
            trText(QStringLiteral("提高 exec_mem_limit、优化 Join/Aggregate 顺序或减少单次扫描数据量以降低内存压力。")));
    }
}

void updateSkewStatsFromLine(const QString &line, double &maxRatio, QString &worstDetail) {
    double sMax = 0.0, sMin = 0.0, sAvg = 0.0;
    int hits = 0;
    auto it = regexes().skewStats.globalMatch(line);
    while (it.hasNext()) {
        const auto m = it.next();
        bool ok = false;
        const double ms = parseDurationMs(m.captured(2), &ok);
        if (!ok) continue;
        const QString k = m.captured(1).toLower();
        if (k == QLatin1String("max")) { sMax = std::max(sMax, ms); ++hits; }
        else if (k == QLatin1String("avg")) { sAvg = ms; ++hits; }
        else if (k == QLatin1String("min")) { sMin = ms; ++hits; }
    }
    if (hits >= 2 && sMax > 0.0) {
        const double ratio = (sAvg > 0.0) ? (sMax / sAvg) : (sMin > 0.0 ? sMax / sMin : 1.0);
        if (ratio > maxRatio) {
            maxRatio = ratio;
            worstDetail = trText(QStringLiteral("max=%1, avg=%2, min=%3（倾斜比 %4x）"))
                .arg(formatDurationBrief(sMax),
                     sAvg > 0.0 ? formatDurationBrief(sAvg) : QStringLiteral("-"),
                     sMin > 0.0 ? formatDurationBrief(sMin) : QStringLiteral("-"),
                     QString::number(ratio, 'f', 2));
        }
    }
}

void parseOperatorLine(const QString &line, const QString &lowerLine,
                       DorisProfileOperator &op, OperatorScanState &st) {
    const auto &rx = regexes();
    bool ok = false;
    if (const auto m = rx.activeTime.match(line); m.hasMatch()) {
        const double ms = parseDurationMs(m.captured(1), &ok);
        if (ok && ms > op.timeMs) op.timeMs = ms;
    }
    if (const auto m = rx.nonChildPct.match(line); m.hasMatch()) {
        const double pct = m.captured(1).toDouble(&ok);
        if (ok && std::isfinite(pct)) op.timePct = pct;
    }
    if (const auto m = rx.rowsReturned.match(line); m.hasMatch()) {
        const qint64 n = parseCountValue(m.captured(1), &ok);
        if (ok && n >= 0 && (n > op.rowsReturned || !st.hasRowCountFromMetric)) {
            op.rowsReturned = n;
            st.hasRowCountFromMetric = true;
        }
    }
    if (const auto m = rx.rowsRead.match(line); m.hasMatch()) {
        const qint64 n = parseCountValue(m.captured(1), &ok);
        if (ok && n > op.rowsRead) op.rowsRead = n;
    }
    if (const auto m = rx.cardinality.match(line); m.hasMatch()) {
        const qint64 n = parseCountValue(m.captured(1), &ok);
        if (ok && n > st.cardinality) {
            st.cardinality = n;
            if (!st.hasRowCountFromMetric && op.rowsReturned == 0) op.rowsReturned = n;
        }
    }
    if (const auto m = rx.bytesRead.match(line); m.hasMatch() && op.bytesRead.isEmpty())
        op.bytesRead = m.captured(1).trimmed();
    if (const auto m = rx.partitions.match(line); m.hasMatch()) {
        op.partitionsSelected = m.captured(1).toInt();
        op.partitionsTotal = m.captured(2).toInt();
    }
    if (const auto m = rx.tablets.match(line); m.hasMatch()) {
        op.tabletsSelected = m.captured(1).toInt();
        op.tabletsTotal = m.captured(2).toInt();
    }
    if (const auto m = rx.joinOp.match(line); m.hasMatch()) {
        op.joinDistribution = m.captured(1).trimmed().toUpper();
        st.isJoin = true;
    }
    if ((st.isJoin || lowerLine.contains(QLatin1String("join"))) && rx.broadcastTag.match(line).hasMatch()) {
        if (op.joinDistribution.isEmpty()) op.joinDistribution = QStringLiteral("BROADCAST");
        else if (!op.joinDistribution.contains(QStringLiteral("BROADCAST"), Qt::CaseInsensitive))
            op.joinDistribution += QStringLiteral(" (BROADCAST)");
        st.isJoin = true;
    }
    if (rx.preAggOff.match(line).hasMatch()) {
        st.preAggOff = true;
        appendDetailSnippet(op, QStringLiteral("PREAGGREGATION: OFF"));
    }
    if (rx.noKeyRange.match(line).hasMatch()) {
        st.noKeyRange = true;
        appendDetailSnippet(op, QStringLiteral("NO_KEY_RANGE"));
    }
    if (const auto m = rx.predicates.match(line); m.hasMatch() && isMeaningfulPredicates(m.captured(1)))
        st.hasPredicates = true;
    if (const auto m = rx.keyRange.match(line); m.hasMatch() && isMeaningfulKeyRange(m.captured(1)))
        st.hasKeyRange = true;
    if (const auto m = rx.table.match(line); m.hasMatch()) {
        st.tableText = m.captured(1).trimmed();
        appendDetailSnippet(op, QStringLiteral("TABLE: ") + st.tableText);
    }
    if (const auto m = rx.rollup.match(line); m.hasMatch()) {
        st.rollupText = m.captured(1).trimmed();
        appendDetailSnippet(op, QStringLiteral("rollup: ") + st.rollupText);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Explain & Query Profile SQL Builders
// ---------------------------------------------------------------------------

QString buildDorisExplainSql(const QString &sql, DorisExplainMode mode) {
    if (containsControlChars(sql, true))
        throw std::runtime_error(trText(QStringLiteral("SQL 包含非法控制字符")).toStdString());
    QString body = sql.trimmed();
    while (body.endsWith(QLatin1Char(';'))) {
        body.chop(1);
        body = body.trimmed();
    }
    if (body.isEmpty())
        throw std::runtime_error(trText(QStringLiteral("Explain SQL 不能为空")).toStdString());
    QString prefix = QStringLiteral("EXPLAIN ");
    if (mode == DorisExplainMode::Verbose) prefix = QStringLiteral("EXPLAIN VERBOSE ");
    else if (mode == DorisExplainMode::Graph) prefix = QStringLiteral("EXPLAIN GRAPH ");
    else if (mode == DorisExplainMode::Analyze) prefix = QStringLiteral("EXPLAIN ANALYZE ");
    return prefix + body + QLatin1Char(';');
}

QString buildDorisShowQueryProfileSql(const QString &queryId) {
    if (queryId.trimmed().isEmpty())
        return QStringLiteral("SHOW QUERY PROFILE '/';");
    return QStringLiteral("SHOW QUERY PROFILE '/%1';").arg(validateQueryId(queryId));
}

QString buildDorisEnableProfileSessionSql(bool enable) {
    return enable ? QStringLiteral("SET enable_profile = true;") : QStringLiteral("SET enable_profile = false;");
}

// ---------------------------------------------------------------------------
// 2. Query Profile List Parser
// ---------------------------------------------------------------------------

QVector<DorisQueryProfileSummary> parseDorisQueryProfileList(const QueryResult &result) {
    const int idCol = findColumnIndex(result, QStringList{QStringLiteral("QueryId"), QStringLiteral("Query ID"), QStringLiteral("Id")});
    const int userCol = findColumnIndex(result, QStringList{QStringLiteral("User")});
    const int dbCol = findColumnIndex(result, QStringList{QStringLiteral("DefaultDb"), QStringLiteral("Database"), QStringLiteral("Db")});
    const int sqlCol = findColumnIndex(result, QStringList{QStringLiteral("SqlStatement"), QStringLiteral("Sql"), QStringLiteral("SqlStmt"), QStringLiteral("Query")});
    const int stateCol = findColumnIndex(result, QStringList{QStringLiteral("QueryState"), QStringLiteral("State"), QStringLiteral("Status")});
    const int startCol = findColumnIndex(result, QStringList{QStringLiteral("StartTime"), QStringLiteral("Start Time")});
    const int endCol = findColumnIndex(result, QStringList{QStringLiteral("EndTime"), QStringLiteral("End Time")});
    const int timeCol = findColumnIndex(result, QStringList{QStringLiteral("TotalTime"), QStringLiteral("TotalTimeMs"), QStringLiteral("Total Time"), QStringLiteral("Duration"), QStringLiteral("Time")});

    QVector<DorisQueryProfileSummary> list;
    list.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DorisQueryProfileSummary s;
        s.queryId = stringCell(row, idCol);
        s.user = stringCell(row, userCol);
        s.defaultDb = stringCell(row, dbCol);
        s.sqlStmt = stringCell(row, sqlCol);
        s.queryState = stringCell(row, stateCol);
        s.startTime = stringCell(row, startCol);
        s.endTime = stringCell(row, endCol);
        s.totalTimeMs = stringCell(row, timeCol);
        list.append(s);
    }
    return list;
}

// ---------------------------------------------------------------------------
// 3. Explain / Profile Operator & Diagnostics Analyzer
// ---------------------------------------------------------------------------

DorisProfileReport analyzeDorisExplainOrProfileText(const QString &rawText) {
    DorisProfileReport report;
    if (rawText.trimmed().isEmpty()) {
        report.summaryText = trText(QStringLiteral("未提供 Explain 或 Profile 文本。"));
        return report;
    }

    const auto &rx = regexes();
    const QStringList lines = rawText.split(QLatin1Char('\n'));

    QString currentFragment, pendingInstanceLabel, worstSkewDetail, mvMissDetail;
    int currentOpIdx = -1;
    OperatorScanState currentState;
    double explicitTopTotalMs = 0.0, maxObservedSkewRatio = 1.0;
    QVector<double> instanceTimesMs;
    QStringList instanceLabels;
    bool pendingInstanceRecorded = false, mvMissDetected = false, mvHitDetected = false;
    bool standalonePreAggOff = false, standaloneNoKeyRange = false;
    bool standaloneHasPredicates = false, standaloneHasKeyRange = false, standaloneBroadcast = false;
    qint64 standaloneBroadcastRows = 0;

    auto flushCurrentOp = [&]() {
        if (currentOpIdx >= 0 && currentOpIdx < int(report.operators.size()))
            finalizeOperatorDiagnostics(report.operators.at(currentOpIdx), currentState, report);
        currentOpIdx = -1;
        currentState = OperatorScanState{};
    };

    for (int i = 0; i < int(lines.size()); ++i) {
        const QString &line = lines.at(i);
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) continue;
        const QString lowerLine = line.toLower();

        if (currentOpIdx < 0) {
            if (const auto m = rx.topTotalTime.match(line); m.hasMatch()) {
                bool ok = false;
                const double ms = parseDurationMs(m.captured(1), &ok);
                if (ok && ms > explicitTopTotalMs) explicitTopTotalMs = ms;
            }
        }
        if (const auto m = rx.fragment.match(line); m.hasMatch()) {
            flushCurrentOp();
            currentFragment = QStringLiteral("F%1").arg(m.captured(1));
            pendingInstanceLabel.clear();
            pendingInstanceRecorded = false;
            continue;
        }
        if (const auto m = rx.instanceHeader.match(line); m.hasMatch()) {
            pendingInstanceLabel = m.captured(1);
            pendingInstanceRecorded = false;
            if (const auto tm = rx.activeTime.match(m.captured(2)); tm.hasMatch()) {
                bool ok = false;
                const double ms = parseDurationMs(tm.captured(1), &ok);
                if (ok && ms > 0.0) {
                    instanceTimesMs.append(ms);
                    instanceLabels.append(pendingInstanceLabel);
                    pendingInstanceRecorded = true;
                }
            }
            continue;
        }

        updateSkewStatsFromLine(line, maxObservedSkewRatio, worstSkewDetail);
        if (!pendingInstanceLabel.isEmpty() && !pendingInstanceRecorded) {
            if (const auto tm = rx.activeTime.match(line); tm.hasMatch()) {
                bool ok = false;
                const double ms = parseDurationMs(tm.captured(1), &ok);
                if (ok && ms > 0.0) {
                    instanceTimesMs.append(ms);
                    instanceLabels.append(pendingInstanceLabel);
                    pendingInstanceRecorded = true;
                }
            }
        }

        checkSpillMetric(line, lowerLine, report);

        if (rx.mvMention.match(line).hasMatch()) {
            if (lowerLine.contains(QLatin1String("materializedviewrewritesuccess"))) {
                if (isNonEmptyMvSummary(line)) mvHitDetected = true;
            } else if (lowerLine.contains(QLatin1String("materializedviewrewritefail"))) {
                if (isNonEmptyMvSummary(line)) {
                    mvMissDetected = true;
                    if (mvMissDetail.isEmpty()) mvMissDetail = trimmed.left(180);
                }
            } else if (rx.mvFail.match(line).hasMatch()) {
                mvMissDetected = true;
                if (mvMissDetail.isEmpty()) mvMissDetail = trimmed.left(180);
            } else if (rx.mvHit.match(line).hasMatch()) {
                mvHitDetected = true;
            }
        }

        if (const auto m = rx.profileOp.match(line); m.hasMatch()) {
            flushCurrentOp();
            DorisProfileOperator op;
            op.name = m.captured(1).trimmed();
            op.id = m.captured(2).trimmed();
            op.fragment = currentFragment;
            report.operators.append(op);
            currentOpIdx = int(report.operators.size()) - 1;
            const QString upper = op.name.toUpper();
            currentState.isScan = upper.contains(QLatin1String("SCAN"));
            currentState.isJoin = upper.contains(QLatin1String("JOIN"));
        } else if (const auto em = rx.explainOp.match(line); em.hasMatch()) {
            QString namePart = em.captured(2).trimmed();
            const int bracketPos = namePart.indexOf(QLatin1Char('['));
            if (bracketPos > 0) namePart = namePart.left(bracketPos).trimmed();
            namePart.remove(rx.trailingId);
            namePart = namePart.trimmed();
            if (!namePart.isEmpty() && !namePart.at(0).isDigit()) {
                flushCurrentOp();
                DorisProfileOperator op;
                op.id = em.captured(1).trimmed();
                op.name = namePart;
                op.fragment = currentFragment;
                report.operators.append(op);
                currentOpIdx = int(report.operators.size()) - 1;
                const QString upper = op.name.toUpper();
                currentState.isScan = upper.contains(QLatin1String("SCAN"));
                currentState.isJoin = upper.contains(QLatin1String("JOIN"));
            }
        }

        if (currentOpIdx >= 0) {
            parseOperatorLine(line, lowerLine, report.operators[currentOpIdx], currentState);
        } else {
            if (const auto m = rx.partitions.match(line); m.hasMatch()) {
                const int sel = m.captured(1).toInt(), tot = m.captured(2).toInt();
                if (tot > 1 && sel == tot) {
                    upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_FULL_PARTITION_SCAN"),
                        tot >= 32 ? QStringLiteral("critical") : QStringLiteral("warning"),
                        trText(QStringLiteral("全分区扫描")),
                        trText(QStringLiteral("检测到扫描了全部 %1/%2 个分区")).arg(sel).arg(tot),
                        trText(QStringLiteral("在 WHERE 条件中增加分区列过滤，避免对分区列使用函数或隐式类型转换。")));
                }
            }
            if (rx.preAggOff.match(line).hasMatch()) standalonePreAggOff = true;
            if (rx.noKeyRange.match(line).hasMatch()) standaloneNoKeyRange = true;
            if (const auto m = rx.predicates.match(line); m.hasMatch() && isMeaningfulPredicates(m.captured(1)))
                standaloneHasPredicates = true;
            if (const auto m = rx.keyRange.match(line); m.hasMatch() && isMeaningfulKeyRange(m.captured(1)))
                standaloneHasKeyRange = true;
            if (rx.broadcastTag.match(line).hasMatch() && lowerLine.contains(QLatin1String("join")))
                standaloneBroadcast = true;
            bool ok = false;
            if (const auto m = rx.rowsReturned.match(line); m.hasMatch())
                standaloneBroadcastRows = std::max(standaloneBroadcastRows, parseCountValue(m.captured(1), &ok));
            if (const auto m = rx.cardinality.match(line); m.hasMatch())
                standaloneBroadcastRows = std::max(standaloneBroadcastRows, parseCountValue(m.captured(1), &ok));
        }
    }

    flushCurrentOp();

    if (standalonePreAggOff || standaloneNoKeyRange || (standaloneHasPredicates && !standaloneHasKeyRange)) {
        upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_PREFIX_INDEX_MISS"), QStringLiteral("warning"),
            trText(QStringLiteral("未命中前缀索引或关闭预聚合")),
            standalonePreAggOff ? trText(QStringLiteral("检测到 PREAGGREGATION 为 OFF"))
                : (standaloneNoKeyRange ? trText(QStringLiteral("检测到 NO_KEY_RANGE"))
                                        : trText(QStringLiteral("检测到过滤谓词但未命中前缀索引键范围"))),
            trText(QStringLiteral("检查过滤条件是否包含表的前导 Sort Key 列，避免使用 OR/前导模糊匹配或非等值打断前缀索引。")));
    }
    if (standaloneBroadcast) {
        report.hasBroadcastJoin = true;
        if (standaloneBroadcastRows >= kLargeBroadcastRowsThreshold) {
            upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_LARGE_BROADCAST_JOIN"),
                standaloneBroadcastRows >= kCriticalBroadcastRowsThreshold ? QStringLiteral("critical") : QStringLiteral("warning"),
                trText(QStringLiteral("大表 Broadcast Join")),
                trText(QStringLiteral("检测到 BROADCAST Join，涉及行数约 %1")).arg(standaloneBroadcastRows),
                trText(QStringLiteral("将小表放到右侧并更新统计信息 (ANALYZE TABLE)，或改用 SHUFFLE/COLOCATE Join。")));
        }
    }

    report.hasMvRewrite = mvHitDetected;
    if (mvMissDetected) {
        upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_MV_REWRITE_MISS"),
            mvHitDetected ? QStringLiteral("info") : QStringLiteral("warning"),
            trText(QStringLiteral("物化视图透明改写未命中")),
            mvMissDetail.isEmpty() ? trText(QStringLiteral("存在未被选中的物化视图候选"))
                                   : trText(QStringLiteral("未命中详情: %1")).arg(mvMissDetail),
            trText(QStringLiteral("检查物化视图定义、分区同步状态及查询聚合表达式是否与物化视图完全匹配。")));
    }

    if (int(instanceTimesMs.size()) >= 2) {
        double sum = 0.0, maxVal = instanceTimesMs.at(0), minVal = instanceTimesMs.at(0);
        int maxIdx = 0;
        for (int i = 0; i < int(instanceTimesMs.size()); ++i) {
            const double v = instanceTimesMs.at(i);
            sum += v;
            if (v > maxVal) { maxVal = v; maxIdx = i; }
            if (v < minVal) minVal = v;
        }
        const double avgVal = sum / double(instanceTimesMs.size());
        const double ratio = avgVal > 0.0 ? maxVal / avgVal : (minVal > 0.0 ? maxVal / minVal : 1.0);
        if (ratio > maxObservedSkewRatio) {
            maxObservedSkewRatio = ratio;
            worstSkewDetail = trText(QStringLiteral("最慢实例 %1 耗时 %2，平均 %3，最小 %4（倾斜比 %5x）"))
                .arg(instanceLabels.at(maxIdx), formatDurationBrief(maxVal),
                     formatDurationBrief(avgVal), formatDurationBrief(minVal), QString::number(ratio, 'f', 2));
        }
    }

    report.beSkewRatio = maxObservedSkewRatio;
    if (report.beSkewRatio >= kBeSkewWarningRatio) {
        upsertDiagnostic(report.diagnostics, QStringLiteral("PROF_BE_SKEW"),
            report.beSkewRatio >= kBeSkewCriticalRatio ? QStringLiteral("critical") : QStringLiteral("warning"),
            trText(QStringLiteral("BE / Instance 执行倾斜")),
            worstSkewDetail.isEmpty()
                ? trText(QStringLiteral("检测到实例耗时倾斜比 %1x")).arg(QString::number(report.beSkewRatio, 'f', 2))
                : worstSkewDetail,
            trText(QStringLiteral("检查分桶键分布是否均匀、是否存在热点 Key 或 Join 数据倾斜。")));
    }

    double sumOpTimeMs = 0.0;
    qint64 sumRowsRead = 0;
    for (int i = 0; i < int(report.operators.size()); ++i) {
        sumOpTimeMs += report.operators.at(i).timeMs;
        sumRowsRead += report.operators.at(i).rowsRead;
    }
    report.totalTimeMs = std::max(sumOpTimeMs, explicitTopTotalMs);
    report.totalRowsRead = sumRowsRead;
    if (report.totalTimeMs > 0.0) {
        for (int i = 0; i < int(report.operators.size()); ++i) {
            if (report.operators.at(i).timePct <= 0.0 && report.operators.at(i).timeMs > 0.0)
                report.operators[i].timePct = (report.operators.at(i).timeMs / report.totalTimeMs) * 100.0;
        }
    }

    std::stable_sort(report.diagnostics.begin(), report.diagnostics.end(),
                     [](const DorisProfileDiagnostic &a, const DorisProfileDiagnostic &b) {
                         return severityRank(a.severity) > severityRank(b.severity);
                     });

    const QString mvText = report.hasMvRewrite ? trText(QStringLiteral("已命中")) : trText(QStringLiteral("未命中/未知"));
    report.summaryText = report.diagnostics.isEmpty()
        ? trText(QStringLiteral("解析到 %1 个算子，总耗时 %2，总读取行数 %3，物化视图改写：%4，未发现明显性能瓶颈。"))
              .arg(int(report.operators.size())).arg(formatDurationBrief(report.totalTimeMs)).arg(report.totalRowsRead).arg(mvText)
        : trText(QStringLiteral("解析到 %1 个算子，总耗时 %2，总读取行数 %3，物化视图改写：%4，发现 %5 项诊断问题。"))
              .arg(int(report.operators.size())).arg(formatDurationBrief(report.totalTimeMs)).arg(report.totalRowsRead).arg(mvText).arg(int(report.diagnostics.size()));
    return report;
}

} // namespace quesail
