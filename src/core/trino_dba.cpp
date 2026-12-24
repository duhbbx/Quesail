// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/trino_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;
constexpr int kMaxIdentifierLength = 128;
constexpr int kMaxReasonLength = 256;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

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

void ensureValidSingleLine(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

bool hasUnquotedSemicolon(const QString &sql) {
    bool inSingle = false;
    bool inDouble = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    const int len = int(sql.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < len) ? sql.at(i + 1) : QChar();

        if (inLineComment) {
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"'))
                    ++i;
                else
                    inDouble = false;
            }
            continue;
        }

        if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char(';')) {
            return true;
        }
    }
    return false;
}

bool hasUnquotedCommentMarker(const QString &text) {
    bool inSingle = false;
    const int len = int(text.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = text.at(i);
        const QChar next = (i + 1 < len) ? text.at(i + 1) : QChar();
        if (inSingle) {
            if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
            return true;
        } else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
            return true;
        }
    }
    return false;
}

QString stripSingleTrailingSemicolon(const QString &input) {
    QString trimmed = input.trimmed();
    if (trimmed.endsWith(QLatin1Char(';')))
        trimmed.chop(1);
    return trimmed.trimmed();
}

QStringList splitTableRefParts(const QString &tableRef) {
    const QString trimmed = tableRef.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("表名不能为空")).toStdString());
    }
    if (containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("表名包含非法控制字符")).toStdString());
    }

    QStringList parts;
    QString current;
    bool inQuote = false;
    const int len = int(trimmed.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = trimmed.at(i);
        const QChar next = (i + 1 < len) ? trimmed.at(i + 1) : QChar();
        if (inQuote) {
            if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"')) {
                    current.append(QLatin1Char('"'));
                    ++i;
                } else {
                    inQuote = false;
                }
            } else {
                current.append(ch);
            }
            continue;
        }
        if (ch == QLatin1Char('"')) {
            if (!current.trimmed().isEmpty()) {
                throw std::runtime_error(
                    trText(QStringLiteral("表名引用格式无效")).toStdString());
            }
            inQuote = true;
        } else if (ch == QLatin1Char('.')) {
            parts.append(current.trimmed());
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (inQuote) {
        throw std::runtime_error(
            trText(QStringLiteral("表名存在未闭合的双引号")).toStdString());
    }
    parts.append(current.trimmed());
    return parts;
}

bool isValidSessionValueNumber(const QString &value) {
    static const QRegularExpression re(QStringLiteral(R"re(^[+-]?(?:\d+(?:\.\d+)?|\.\d+)$)re"));
    return re.match(value).hasMatch();
}

bool isProperSingleQuotedLiteral(const QString &value) {
    if (int(value.size()) < 2)
        return false;
    if (value.at(0) != QLatin1Char('\'') || value.at(int(value.size()) - 1) != QLatin1Char('\''))
        return false;
    const int len = int(value.size());
    for (int i = 1; i < len - 1; ++i) {
        if (value.at(i) == QLatin1Char('\'')) {
            if (i + 1 < len - 1 && value.at(i + 1) == QLatin1Char('\'')) {
                ++i;
            } else {
                return false;
            }
        }
    }
    return true;
}

bool isCredentialLikeSessionKey(const QString &key) {
    static const QRegularExpression re(
        QStringLiteral(R"re((?:^|[^A-Za-z0-9])(?:password|passwd|secret|token|api_key|access_key|private_key|credential)(?:$|[^A-Za-z0-9]))re"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(key).hasMatch();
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

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? static_cast<qint64>(d) : 0;
}

int intCell(const QVector<QVariant> &row, int index) {
    return static_cast<int>(int64Cell(row, index));
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n != 0;
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("yes") ||
           s == QLatin1String("1") || s == QLatin1String("on");
}

QString formatByteCount(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QStringLiteral("%1 KB").arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', 2));
    return QStringLiteral("%1 GB").arg(QString::number(mb / 1024.0, 'f', 2));
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runBoundedQuery(const ConnectionProfile &profile,
                            const QString &sql,
                            const Cancellation &cancel,
                            QueryLimits limits,
                            QString *errorOut) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建查询引擎数据库会话"));
            if (errorOut)
                *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty()) {
            *errorOut = trText(QStringLiteral("操作已取消"));
        } else if (!res.error.isEmpty() && errorOut) {
            *errorOut = res.error;
        }
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        if (errorOut)
            *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 Trino/Presto/Dremio DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

QString normalizeStateFilter(const QString &raw,
                             const QStringList &allowed,
                             const QString &label) {
    const QString upper = raw.trimmed().toUpper();
    if (upper.isEmpty() || upper == QLatin1String("ALL"))
        return {};
    if (!allowed.contains(upper)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的%1：%2")).arg(label, raw.trimmed()).toStdString());
    }
    return upper;
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Family Helpers
// ---------------------------------------------------------------------------

TrinoDbaEngine resolveTrinoDbaEngine(DatabaseKind kind) {
    if (kind == DatabaseKind::Dremio)
        return TrinoDbaEngine::Dremio;
    if (kind == DatabaseKind::PrestoSql)
        return TrinoDbaEngine::PrestoSql;
    return TrinoDbaEngine::Trino;
}

QString formatTrinoDbaEngineLabel(TrinoDbaEngine engine) {
    switch (engine) {
    case TrinoDbaEngine::Dremio:
        return QStringLiteral("Dremio");
    case TrinoDbaEngine::PrestoSql:
        return QStringLiteral("PrestoSQL");
    case TrinoDbaEngine::Trino:
        break;
    }
    return QStringLiteral("Trino");
}

// ---------------------------------------------------------------------------
// Identifier, Literal & Parameter Validation / Quoting
// ---------------------------------------------------------------------------

QString quoteTrinoDbaIdentifier(const QString &identifier, const QString &label) {
    const QString displayLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureValidSingleLine(trimmed, displayLabel, true);
    if (int(trimmed.size()) > kMaxIdentifierLength) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 %2 个字符"))
                .arg(displayLabel)
                .arg(kMaxIdentifierLength)
                .toStdString());
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteTrinoDbaTableRef(const QString &tableRef) {
    const QStringList parts = splitTableRefParts(tableRef);
    if (parts.isEmpty() || int(parts.size()) > 3) {
        throw std::runtime_error(
            trText(QStringLiteral("表名最多支持三段限定（catalog.schema.table）")).toStdString());
    }
    QStringList quoted;
    quoted.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i) {
        quoted.append(quoteTrinoDbaIdentifier(parts.at(i), trText(QStringLiteral("表名片段"))));
    }
    return quoted.join(QLatin1Char('.'));
}

QString quoteTrinoDbaLiteral(const QString &value, const QString &label, bool allowNewlines) {
    const QString displayLabel = label.isEmpty() ? trText(QStringLiteral("参数")) : label;
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(displayLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString validateTrinoDbaQueryId(const QString &queryId) {
    const QString trimmed = queryId.trimmed();
    ensureValidSingleLine(trimmed, trText(QStringLiteral("查询 ID")), true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9][A-Za-z0-9_.\-]{0,127}$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("查询 ID 格式无效，仅允许字母、数字、下划线、点或连字符"))
                .toStdString());
    }
    return trimmed;
}

QString validateTrinoDbaSessionKey(const QString &key) {
    const QString trimmed = key.trimmed();
    ensureValidSingleLine(trimmed, trText(QStringLiteral("会话参数名")), true);
    if (int(trimmed.size()) > kMaxIdentifierLength) {
        throw std::runtime_error(
            trText(QStringLiteral("会话参数名长度不能超过 %1 个字符"))
                .arg(kMaxIdentifierLength)
                .toStdString());
    }
    static const QRegularExpression re(
        QStringLiteral(R"re(^[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)?$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("会话参数名格式无效，应为 key 或 catalog.key"))
                .toStdString());
    }
    if (isCredentialLikeSessionKey(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("出于安全考虑，禁止通过 DBA 工具设置包含凭据关键词的会话参数"))
                .toStdString());
    }
    return trimmed;
}

QString formatTrinoDbaSessionValue(const QString &rawValue) {
    const QString trimmed = rawValue.trimmed();
    ensureValidSingleLine(trimmed, trText(QStringLiteral("会话参数值")), true);
    if (hasUnquotedSemicolon(trimmed) || hasUnquotedCommentMarker(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("会话参数值不能包含未引用的分号或 SQL 注释符"))
                .toStdString());
    }
    const QString lower = trimmed.toLower();
    if (lower == QLatin1String("true") || lower == QLatin1String("false"))
        return lower;
    if (isValidSessionValueNumber(trimmed))
        return trimmed;
    if (isProperSingleQuotedLiteral(trimmed))
        return trimmed;
    return quoteTrinoDbaLiteral(trimmed, trText(QStringLiteral("会话参数值")));
}

// ---------------------------------------------------------------------------
// 1. Worker Nodes, Tasks & Memory Pools
// ---------------------------------------------------------------------------

QString buildTrinoDbaNodesSql(TrinoDbaEngine engine, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    if (engine == TrinoDbaEngine::Dremio) {
        return QStringLiteral(
                   "SELECT hostname, ip_address, fabric_port, user_port, status, "
                   "is_coordinator, is_executor, is_master, max_direct_memory, available_cores "
                   "FROM sys.nodes "
                   "ORDER BY is_coordinator DESC, hostname ASC "
                   "LIMIT %1")
            .arg(bounded);
    }
    return QStringLiteral(
               "SELECT node_id, http_uri, node_version, coordinator, state "
               "FROM system.runtime.nodes "
               "ORDER BY coordinator DESC, node_id ASC "
               "LIMIT %1")
        .arg(bounded);
}

QVector<TrinoDbaNodeInfo> parseTrinoDbaNodes(const QueryResult &result) {
    const int iNodeId = findColumnIndex(result, QStringList{
        QStringLiteral("node_id"), QStringLiteral("hostname")});
    const int iHttpUri = findColumnIndex(result, QStringList{
        QStringLiteral("http_uri"), QStringLiteral("ip_address")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("node_version")});
    const int iCoord = findColumnIndex(result, QStringList{
        QStringLiteral("coordinator"), QStringLiteral("is_coordinator")});
    const int iExec = findColumnIndex(result, QStringList{QStringLiteral("is_executor")});
    const int iMaster = findColumnIndex(result, QStringList{QStringLiteral("is_master")});
    const int iState = findColumnIndex(result, QStringList{
        QStringLiteral("state"), QStringLiteral("status")});
    const int iMem = findColumnIndex(result, QStringList{QStringLiteral("max_direct_memory")});
    const int iCores = findColumnIndex(result, QStringList{QStringLiteral("available_cores")});
    const int iPort = findColumnIndex(result, QStringList{QStringLiteral("user_port")});

    QVector<TrinoDbaNodeInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TrinoDbaNodeInfo info;
        info.nodeId = stringCell(row, iNodeId);
        info.httpUri = stringCell(row, iHttpUri);
        if (iPort >= 0 && !info.httpUri.isEmpty()) {
            const int port = intCell(row, iPort);
            if (port > 0)
                info.httpUri = QStringLiteral("%1:%2").arg(info.httpUri).arg(port);
        }
        info.nodeVersion = stringCell(row, iVersion);
        info.coordinator = boolCell(row, iCoord);
        info.state = stringCell(row, iState);
        info.maxDirectMemory = int64Cell(row, iMem);
        info.availableCores = intCell(row, iCores);

        QStringList roles;
        if (info.coordinator)
            roles.append(QStringLiteral("Coordinator"));
        if (iExec >= 0 && boolCell(row, iExec))
            roles.append(QStringLiteral("Executor"));
        if (iMaster >= 0 && boolCell(row, iMaster))
            roles.append(QStringLiteral("Master"));
        if (roles.isEmpty())
            roles.append(QStringLiteral("Worker"));
        info.role = roles.join(QStringLiteral("/"));
        out.append(info);
    }
    return out;
}

QString buildTrinoDbaTasksSql(TrinoDbaEngine engine,
                              const QString &stateFilter,
                              int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    if (engine == TrinoDbaEngine::Dremio) {
        return QStringLiteral(
                   "SELECT hostname, fabric_port, user_port, direct_current, direct_max "
                   "FROM sys.memory "
                   "ORDER BY direct_current DESC, hostname ASC "
                   "LIMIT %1")
            .arg(bounded);
    }
    const QString state = normalizeStateFilter(
        stateFilter,
        QStringList{QStringLiteral("PLANNED"), QStringLiteral("RUNNING"),
                    QStringLiteral("FINISHED"), QStringLiteral("CANCELED"),
                    QStringLiteral("ABORTED"), QStringLiteral("FAILED")},
        trText(QStringLiteral("任务状态")));
    QString sql = QStringLiteral(
        "SELECT node_id, task_id, stage_id, state, splits, queued_drivers, "
        "running_drivers, completed_drivers, raw_input_rows, raw_input_bytes, "
        "output_rows, output_bytes "
        "FROM system.runtime.tasks");
    if (!state.isEmpty()) {
        sql += QStringLiteral(" WHERE upper(state) = %1")
                   .arg(quoteTrinoDbaLiteral(state, trText(QStringLiteral("任务状态"))));
    }
    sql += QStringLiteral(" ORDER BY raw_input_bytes DESC LIMIT %1").arg(bounded);
    return sql;
}

QVector<TrinoDbaTaskInfo> parseTrinoDbaTasks(const QueryResult &result) {
    const int iNodeId = findColumnIndex(result, QStringList{
        QStringLiteral("node_id"), QStringLiteral("hostname")});
    const int iTaskId = findColumnIndex(result, QStringList{QStringLiteral("task_id")});
    const int iStageId = findColumnIndex(result, QStringList{QStringLiteral("stage_id")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iSplits = findColumnIndex(result, QStringList{QStringLiteral("splits")});
    const int iQueued = findColumnIndex(result, QStringList{QStringLiteral("queued_drivers")});
    const int iRunning = findColumnIndex(result, QStringList{QStringLiteral("running_drivers")});
    const int iCompleted = findColumnIndex(result, QStringList{QStringLiteral("completed_drivers")});
    const int iInRows = findColumnIndex(result, QStringList{QStringLiteral("raw_input_rows")});
    const int iInBytes = findColumnIndex(result, QStringList{
        QStringLiteral("raw_input_bytes"), QStringLiteral("direct_current")});
    const int iOutRows = findColumnIndex(result, QStringList{QStringLiteral("output_rows")});
    const int iOutBytes = findColumnIndex(result, QStringList{
        QStringLiteral("output_bytes"), QStringLiteral("direct_max")});
    const int iDirectCur = findColumnIndex(result, QStringList{QStringLiteral("direct_current")});
    const int iDirectMax = findColumnIndex(result, QStringList{QStringLiteral("direct_max")});

    QVector<TrinoDbaTaskInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TrinoDbaTaskInfo info;
        info.nodeId = stringCell(row, iNodeId);
        info.taskId = iTaskId >= 0 ? stringCell(row, iTaskId) : QStringLiteral("memory_pool");
        info.stageId = stringCell(row, iStageId);
        info.state = iState >= 0 ? stringCell(row, iState) : QStringLiteral("ACTIVE");
        info.splits = int64Cell(row, iSplits);
        info.queuedDrivers = int64Cell(row, iQueued);
        info.runningDrivers = int64Cell(row, iRunning);
        info.completedDrivers = int64Cell(row, iCompleted);
        info.rawInputRows = int64Cell(row, iInRows);
        info.rawInputBytes = int64Cell(row, iInBytes);
        info.outputRows = int64Cell(row, iOutRows);
        info.outputBytes = int64Cell(row, iOutBytes);
        if (iDirectCur >= 0 && iDirectMax >= 0) {
            info.memorySummary = QStringLiteral("%1 / %2")
                                     .arg(formatByteCount(int64Cell(row, iDirectCur)),
                                          formatByteCount(int64Cell(row, iDirectMax)));
        }
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Active Queries & Cancellation / Kill
// ---------------------------------------------------------------------------

QString buildTrinoDbaQueriesSql(TrinoDbaEngine engine,
                                const QString &stateFilter,
                                const QString &userFilter,
                                int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    const QString state = normalizeStateFilter(
        stateFilter,
        QStringList{QStringLiteral("QUEUED"), QStringLiteral("WAITING_FOR_RESOURCES"),
                    QStringLiteral("DISPATCHING"), QStringLiteral("PLANNING"),
                    QStringLiteral("STARTING"), QStringLiteral("RUNNING"),
                    QStringLiteral("FINISHING"), QStringLiteral("FINISHED"),
                    QStringLiteral("FAILED"), QStringLiteral("CANCELED"),
                    QStringLiteral("CANCELLING"), QStringLiteral("PENDING"),
                    QStringLiteral("ENQUEUED"), QStringLiteral("COMPLETED")},
        trText(QStringLiteral("查询状态")));
    const QString user = userFilter.trimmed();
    if (!user.isEmpty())
        ensureValidSingleLine(user, trText(QStringLiteral("用户名")), false);

    QStringList clauses;
    if (engine == TrinoDbaEngine::Dremio) {
        if (!state.isEmpty()) {
            clauses.append(QStringLiteral("upper(status) = %1")
                               .arg(quoteTrinoDbaLiteral(state, trText(QStringLiteral("查询状态")))));
        }
        if (!user.isEmpty()) {
            clauses.append(QStringLiteral("\"user\" = %1")
                               .arg(quoteTrinoDbaLiteral(user, trText(QStringLiteral("用户名")))));
        }
        QString sql = QStringLiteral(
            "SELECT query_id, status, \"user\", query_type, queue_name, "
            "start_time, finish_time, memory_allocated, error_msg, query "
            "FROM sys.queries");
        if (!clauses.isEmpty())
            sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
        sql += QStringLiteral(" ORDER BY start_time DESC LIMIT %1").arg(bounded);
        return sql;
    }

    if (!state.isEmpty()) {
        clauses.append(QStringLiteral("upper(state) = %1")
                           .arg(quoteTrinoDbaLiteral(state, trText(QStringLiteral("查询状态")))));
    }
    if (!user.isEmpty()) {
        clauses.append(QStringLiteral("\"user\" = %1")
                           .arg(quoteTrinoDbaLiteral(user, trText(QStringLiteral("用户名")))));
    }
    QString sql = QStringLiteral(
        "SELECT query_id, state, \"user\", source, resource_group_id, "
        "queued_time_ms, analysis_time_ms, planning_time_ms, "
        "created, started, last_heartbeat, \"end\", error_type, error_code, query "
        "FROM system.runtime.queries");
    if (!clauses.isEmpty())
        sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
    sql += QStringLiteral(" ORDER BY created DESC LIMIT %1").arg(bounded);
    return sql;
}

QVector<TrinoDbaQueryInfo> parseTrinoDbaQueries(const QueryResult &result) {
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("query_id")});
    const int iState = findColumnIndex(result, QStringList{
        QStringLiteral("state"), QStringLiteral("status")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user")});
    const int iSource = findColumnIndex(result, QStringList{
        QStringLiteral("source"), QStringLiteral("query_type")});
    const int iRg = findColumnIndex(result, QStringList{
        QStringLiteral("resource_group_id"), QStringLiteral("queue_name")});
    const int iQueued = findColumnIndex(result, QStringList{QStringLiteral("queued_time_ms")});
    const int iAnalysis = findColumnIndex(result, QStringList{QStringLiteral("analysis_time_ms")});
    const int iPlan = findColumnIndex(result, QStringList{QStringLiteral("planning_time_ms")});
    const int iCreated = findColumnIndex(result, QStringList{
        QStringLiteral("created"), QStringLiteral("start_time")});
    const int iStarted = findColumnIndex(result, QStringList{QStringLiteral("started")});
    const int iHeartbeat = findColumnIndex(result, QStringList{QStringLiteral("last_heartbeat")});
    const int iEnd = findColumnIndex(result, QStringList{
        QStringLiteral("end"), QStringLiteral("finish_time")});
    const int iErrType = findColumnIndex(result, QStringList{QStringLiteral("error_type")});
    const int iErrCode = findColumnIndex(result, QStringList{
        QStringLiteral("error_code"), QStringLiteral("error_msg")});
    const int iMem = findColumnIndex(result, QStringList{QStringLiteral("memory_allocated")});
    const int iQuery = findColumnIndex(result, QStringList{QStringLiteral("query")});

    QVector<TrinoDbaQueryInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TrinoDbaQueryInfo info;
        info.queryId = stringCell(row, iId);
        info.state = stringCell(row, iState);
        info.user = stringCell(row, iUser);
        info.source = stringCell(row, iSource);
        info.resourceGroupId = stringCell(row, iRg);
        info.queuedTimeMs = int64Cell(row, iQueued);
        info.analysisTimeMs = int64Cell(row, iAnalysis);
        info.planningTimeMs = int64Cell(row, iPlan);
        info.created = stringCell(row, iCreated);
        info.started = stringCell(row, iStarted);
        info.lastHeartbeat = stringCell(row, iHeartbeat);
        info.endTime = stringCell(row, iEnd);
        info.errorType = stringCell(row, iErrType);
        info.errorCode = stringCell(row, iErrCode);
        info.memoryAllocated = int64Cell(row, iMem);
        info.query = stringCell(row, iQuery);
        out.append(info);
    }
    return out;
}

QString buildTrinoDbaKillQuerySql(const QString &queryId,
                                  const QString &reason,
                                  TrinoDbaEngine engine) {
    const QString safeId = validateTrinoDbaQueryId(queryId);
    QString effectiveReason = reason.trimmed();
    if (!effectiveReason.isEmpty()) {
        ensureValidSingleLine(effectiveReason, trText(QStringLiteral("查杀原因")), false);
        if (int(effectiveReason.size()) > kMaxReasonLength) {
            throw std::runtime_error(
                trText(QStringLiteral("查杀原因长度不能超过 %1 个字符"))
                    .arg(kMaxReasonLength)
                    .toStdString());
        }
    }
    if (engine == TrinoDbaEngine::Dremio) {
        return QStringLiteral("CANCEL JOB %1")
            .arg(quoteTrinoDbaLiteral(safeId, trText(QStringLiteral("查询 ID"))));
    }
    if (effectiveReason.isEmpty())
        effectiveReason = QStringLiteral("Cancelled by Quesail DBA");
    return QStringLiteral("CALL system.runtime.kill_query(%1, %2)")
        .arg(quoteTrinoDbaLiteral(safeId, trText(QStringLiteral("查询 ID"))),
             quoteTrinoDbaLiteral(effectiveReason, trText(QStringLiteral("查杀原因"))));
}

// ---------------------------------------------------------------------------
// 3. Catalogs, Connectors & Session Properties
// ---------------------------------------------------------------------------

QString buildTrinoDbaShowCatalogsSql(TrinoDbaEngine engine) {
    if (engine == TrinoDbaEngine::Dremio)
        return QStringLiteral("SHOW SCHEMAS");
    return QStringLiteral("SHOW CATALOGS");
}

QString buildTrinoDbaCatalogMetadataSql(TrinoDbaEngine engine, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    if (engine == TrinoDbaEngine::Dremio) {
        return QStringLiteral(
                   "SELECT catalog_name, schema_name, schema_owner "
                   "FROM INFORMATION_SCHEMA.SCHEMATA "
                   "ORDER BY catalog_name ASC, schema_name ASC "
                   "LIMIT %1")
            .arg(bounded);
    }
    return QStringLiteral(
               "SELECT catalog_name, connector_id, connector_name "
               "FROM system.metadata.catalogs "
               "ORDER BY catalog_name ASC "
               "LIMIT %1")
        .arg(bounded);
}

QVector<TrinoDbaCatalogInfo> parseTrinoDbaCatalogs(const QueryResult &result) {
    const int iCat = findColumnIndex(result, QStringList{
        QStringLiteral("catalog_name"), QStringLiteral("catalog"), QStringLiteral("schema_name")});
    const int iConnId = findColumnIndex(result, QStringList{QStringLiteral("connector_id")});
    const int iConnName = findColumnIndex(result, QStringList{QStringLiteral("connector_name")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("schema_name")});
    const int iOwner = findColumnIndex(result, QStringList{QStringLiteral("schema_owner")});

    QVector<TrinoDbaCatalogInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TrinoDbaCatalogInfo info;
        info.catalogName = stringCell(row, iCat);
        info.connectorId = stringCell(row, iConnId);
        info.connectorName = stringCell(row, iConnName);
        info.schemaName = stringCell(row, iSchema);
        info.schemaOwner = stringCell(row, iOwner);
        out.append(info);
    }
    return out;
}

QString buildTrinoDbaShowSessionSql(const QString &patternFilter) {
    const QString trimmed = patternFilter.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW SESSION");
    ensureValidSingleLine(trimmed, trText(QStringLiteral("会话过滤模式")), false);
    if (hasUnquotedSemicolon(trimmed) || hasUnquotedCommentMarker(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("会话过滤模式不能包含分号或 SQL 注释符")).toStdString());
    }
    return QStringLiteral("SHOW SESSION LIKE %1")
        .arg(quoteTrinoDbaLiteral(trimmed, trText(QStringLiteral("会话过滤模式"))));
}

QVector<TrinoDbaSessionPropInfo> parseTrinoDbaSessionProps(const QueryResult &result) {
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iVal = findColumnIndex(result, QStringList{QStringLiteral("value")});
    const int iDef = findColumnIndex(result, QStringList{QStringLiteral("default")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iDesc = findColumnIndex(result, QStringList{QStringLiteral("description")});

    QVector<TrinoDbaSessionPropInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TrinoDbaSessionPropInfo info;
        info.name = stringCell(row, iName);
        info.value = stringCell(row, iVal);
        info.defaultValue = stringCell(row, iDef);
        info.type = stringCell(row, iType);
        info.description = stringCell(row, iDesc);
        out.append(info);
    }
    return out;
}

QString buildTrinoDbaSetSessionSql(const QString &key, const QString &rawValue) {
    const QString safeKey = validateTrinoDbaSessionKey(key);
    const QString safeVal = formatTrinoDbaSessionValue(rawValue);
    return QStringLiteral("SET SESSION %1 = %2").arg(safeKey, safeVal);
}

// ---------------------------------------------------------------------------
// 4. Execution Plans, Statistics & Dremio Reflections
// ---------------------------------------------------------------------------

QString buildTrinoDbaExplainSql(const QString &sql,
                                const QString &explainType,
                                const QString &format) {
    if (containsControlChars(sql, true)) {
        throw std::runtime_error(
            trText(QStringLiteral("SQL 语句包含非法控制字符")).toStdString());
    }
    const QString body = stripSingleTrailingSemicolon(sql);
    if (body.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("待分析的 SQL 语句不能为空")).toStdString());
    }
    if (hasUnquotedSemicolon(body)) {
        throw std::runtime_error(
            trText(QStringLiteral("EXPLAIN 仅支持单条 SQL 语句")).toStdString());
    }
    const QString typeUpper = explainType.trimmed().isEmpty()
                                  ? QStringLiteral("DISTRIBUTED")
                                  : explainType.trimmed().toUpper();
    const QStringList allowedTypes = QStringList{
        QStringLiteral("DISTRIBUTED"),
        QStringLiteral("IO"),
        QStringLiteral("VALIDATE"),
        QStringLiteral("LOGICAL")
    };
    if (!allowedTypes.contains(typeUpper)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 EXPLAIN 类型：%1")).arg(explainType.trimmed()).toStdString());
    }
    QStringList options;
    options.append(QStringLiteral("TYPE %1").arg(typeUpper));

    const QString fmtUpper = format.trimmed().toUpper();
    if (!fmtUpper.isEmpty()) {
        const QStringList allowedFormats = QStringList{
            QStringLiteral("TEXT"),
            QStringLiteral("GRAPHVIZ"),
            QStringLiteral("JSON")
        };
        if (!allowedFormats.contains(fmtUpper)) {
            throw std::runtime_error(
                trText(QStringLiteral("不支持的 EXPLAIN 输出格式：%1")).arg(format.trimmed()).toStdString());
        }
        options.append(QStringLiteral("FORMAT %1").arg(fmtUpper));
    }
    return QStringLiteral("EXPLAIN (%1) %2").arg(options.join(QStringLiteral(", ")), body);
}

QString buildTrinoDbaAnalyzeTableSql(const QString &tableRef) {
    return QStringLiteral("ANALYZE %1").arg(quoteTrinoDbaTableRef(tableRef));
}

QString buildTrinoDbaReflectionsSql(const QString &datasetFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    const QString filter = datasetFilter.trimmed();
    if (!filter.isEmpty())
        ensureValidSingleLine(filter, trText(QStringLiteral("数据集过滤条件")), false);

    QString sql = QStringLiteral(
        "SELECT reflection_id, reflection_name, dataset_name, type, status, "
        "num_failures, total_size_bytes, last_refresh_from_pds, last_successful_refresh "
        "FROM sys.reflections");
    if (!filter.isEmpty()) {
        sql += QStringLiteral(" WHERE dataset_name LIKE %1")
                   .arg(quoteTrinoDbaLiteral(
                       QStringLiteral("%") + filter + QStringLiteral("%"),
                       trText(QStringLiteral("数据集过滤条件"))));
    }
    sql += QStringLiteral(" ORDER BY dataset_name ASC, reflection_name ASC LIMIT %1").arg(bounded);
    return sql;
}

QVector<TrinoDbaReflectionInfo> parseTrinoDbaReflections(const QueryResult &result) {
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("reflection_id")});
    const int iName = findColumnIndex(result, QStringList{
        QStringLiteral("reflection_name"), QStringLiteral("name")});
    const int iDataset = findColumnIndex(result, QStringList{QStringLiteral("dataset_name")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int iFailures = findColumnIndex(result, QStringList{QStringLiteral("num_failures")});
    const int iSize = findColumnIndex(result, QStringList{QStringLiteral("total_size_bytes")});
    const int iLastPds = findColumnIndex(result, QStringList{QStringLiteral("last_refresh_from_pds")});
    const int iLastOk = findColumnIndex(result, QStringList{QStringLiteral("last_successful_refresh")});

    QVector<TrinoDbaReflectionInfo> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TrinoDbaReflectionInfo info;
        info.reflectionId = stringCell(row, iId);
        info.name = stringCell(row, iName);
        info.datasetName = stringCell(row, iDataset);
        info.type = stringCell(row, iType);
        info.status = stringCell(row, iStatus);
        info.numFailures = int64Cell(row, iFailures);
        info.totalSizeBytes = int64Cell(row, iSize);
        info.lastRefreshFromPds = stringCell(row, iLastPds);
        info.lastSuccessfulRefresh = stringCell(row, iLastOk);
        out.append(info);
    }
    return out;
}

QString buildTrinoDbaRefreshReflectionsSql(const QString &tableRef) {
    return QStringLiteral("ALTER PDS %1 REFRESH REFLECTIONS")
        .arg(quoteTrinoDbaTableRef(tableRef));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeTrinoDbaSql(const ConnectionProfile &profile,
                               const QString &sql,
                               const Cancellation &cancel,
                               QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<TrinoDbaNodeInfo> fetchTrinoDbaNodes(const ConnectionProfile &profile,
                                             int limit,
                                             const Cancellation &cancel,
                                             QString *errorOut) {
    const TrinoDbaEngine engine = resolveTrinoDbaEngine(profile.driver);
    const QueryResult res = runBoundedQuery(
        profile, buildTrinoDbaNodesSql(engine, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTrinoDbaNodes(res);
}

QVector<TrinoDbaTaskInfo> fetchTrinoDbaTasks(const ConnectionProfile &profile,
                                             const QString &stateFilter,
                                             int limit,
                                             const Cancellation &cancel,
                                             QString *errorOut) {
    const TrinoDbaEngine engine = resolveTrinoDbaEngine(profile.driver);
    QString sql;
    try {
        sql = buildTrinoDbaTasksSql(engine, stateFilter, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTrinoDbaTasks(res);
}

QVector<TrinoDbaQueryInfo> fetchTrinoDbaQueries(const ConnectionProfile &profile,
                                                const QString &stateFilter,
                                                const QString &userFilter,
                                                int limit,
                                                const Cancellation &cancel,
                                                QString *errorOut) {
    const TrinoDbaEngine engine = resolveTrinoDbaEngine(profile.driver);
    QString sql;
    try {
        sql = buildTrinoDbaQueriesSql(engine, stateFilter, userFilter, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTrinoDbaQueries(res);
}

QVector<TrinoDbaCatalogInfo> fetchTrinoDbaCatalogs(const ConnectionProfile &profile,
                                                   int limit,
                                                   const Cancellation &cancel,
                                                   QString *errorOut) {
    const TrinoDbaEngine engine = resolveTrinoDbaEngine(profile.driver);
    const QueryResult res = runBoundedQuery(
        profile, buildTrinoDbaCatalogMetadataSql(engine, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTrinoDbaCatalogs(res);
}

QVector<TrinoDbaSessionPropInfo> fetchTrinoDbaSessionProps(const ConnectionProfile &profile,
                                                           const QString &patternFilter,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    QString sql;
    try {
        sql = buildTrinoDbaShowSessionSql(patternFilter);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTrinoDbaSessionProps(res);
}

QVector<TrinoDbaReflectionInfo> fetchTrinoDbaReflections(const ConnectionProfile &profile,
                                                         const QString &datasetFilter,
                                                         int limit,
                                                         const Cancellation &cancel,
                                                         QString *errorOut) {
    QString sql;
    try {
        sql = buildTrinoDbaReflectionsSql(datasetFilter, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseTrinoDbaReflections(res);
}

} // namespace quesail
