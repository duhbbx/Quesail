// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_governance.hpp"

#include "quesail/doris_dba.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMinAuditHours = 1;
constexpr int kMaxAuditHours = 720;
constexpr int kMinAuditLimit = 1;
constexpr int kMaxAuditLimit = 500;
constexpr int kMaxPolicyPriority = 100;

bool containsControlChars(const QString &text, bool allowNewlines = false) {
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

void ensureNoSemicolon(const QString &value, const QString &label) {
    if (value.contains(QLatin1Char(';'))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能包含分号")).arg(label).toStdString());
    }
}

QString quoteStringLiteral(const QString &value, const QString &label) {
    ensureValidSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString quotePropertyValue(const QString &value, const QString &label) {
    ensureValidSingleLine(value, label, false);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString validatePercentOrEmpty(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    ensureValidSingleLine(trimmed, label, false);
    static const QRegularExpression kPercentRe(
        QStringLiteral("^\\d+(?:\\.\\d+)?%$"));
    if (!kPercentRe.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1格式无效，请输入百分比（例如 30%）"))
                .arg(label)
                .toStdString());
    }
    const QString numPart = trimmed.left(int(trimmed.size()) - 1);
    bool ok = false;
    const double pct = numPart.toDouble(&ok);
    if (!ok || !std::isfinite(pct) || pct <= 0.0 || pct > 100.0) {
        throw std::runtime_error(
            trText(QStringLiteral("%1必须在 0% 到 100% 之间（不含 0%）"))
                .arg(label)
                .toStdString());
    }
    return trimmed;
}

QString stripOuterSingleQuotes(const QString &value) {
    const QString t = value.trimmed();
    if (int(t.size()) >= 2 && t.front() == QLatin1Char('\'') && t.back() == QLatin1Char('\'')) {
        QString inner = t.mid(1, int(t.size()) - 2);
        inner.replace(QStringLiteral("''"), QStringLiteral("'"));
        return inner;
    }
    return t;
}

QString formatDorisUserPrincipal(const QString &rawPrincipal, const QString &label) {
    ensureValidSingleLine(rawPrincipal, label, true);
    const QString trimmed = rawPrincipal.trimmed();
    const int atPos = trimmed.lastIndexOf(QLatin1Char('@'));
    if (atPos > 0 && atPos < int(trimmed.size()) - 1) {
        const QString userPart = stripOuterSingleQuotes(trimmed.left(atPos));
        const QString hostPart = stripOuterSingleQuotes(trimmed.mid(atPos + 1));
        if (userPart.isEmpty() || hostPart.isEmpty()) {
            throw std::runtime_error(
                trText(QStringLiteral("%1格式无效")).arg(label).toStdString());
        }
        return quoteStringLiteral(userPart, label) + QLatin1Char('@') +
               quoteStringLiteral(hostPart, label);
    }
    return quoteStringLiteral(stripOuterSingleQuotes(trimmed), label);
}

QString formatDorisPrincipal(const QString &principal, bool forRole) {
    if (forRole) {
        return QStringLiteral("ROLE ") +
               quoteDorisIdentifier(principal, trText(QStringLiteral("角色名")));
    }
    return formatDorisUserPrincipal(principal, trText(QStringLiteral("用户名")));
}

QStringList buildWorkloadGroupProperties(const DorisWorkloadGroupSpec &spec) {
    QStringList props;
    if (spec.cpuShare < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("CPU 权重不能为负数")).toStdString());
    }
    if (spec.cpuShare > 0) {
        props.append(QStringLiteral("\"cpu_share\" = \"%1\"").arg(spec.cpuShare));
    }

    const QString memLimit = validatePercentOrEmpty(
        spec.memoryLimit, trText(QStringLiteral("内存上限")));
    if (!memLimit.isEmpty()) {
        props.append(QStringLiteral("\"memory_limit\" = %1")
                         .arg(quotePropertyValue(memLimit, trText(QStringLiteral("内存上限")))));
    }

    props.append(QStringLiteral("\"enable_memory_overcommit\" = \"%1\"")
                     .arg(spec.enableMemoryOvercommit ? QStringLiteral("true")
                                                      : QStringLiteral("false")));

    if (spec.maxConcurrency < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("最大并发数不能为负数")).toStdString());
    }
    if (spec.maxConcurrency > 0) {
        props.append(QStringLiteral("\"max_concurrency\" = \"%1\"").arg(spec.maxConcurrency));
    }

    if (spec.maxQueueSize < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("最大队列长度不能为负数")).toStdString());
    }
    if (spec.maxQueueSize > 0) {
        props.append(QStringLiteral("\"max_queue_size\" = \"%1\"").arg(spec.maxQueueSize));
    }

    if (spec.queueTimeoutMs < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("队列超时时间不能为负数")).toStdString());
    }
    if (spec.queueTimeoutMs > 0) {
        props.append(QStringLiteral("\"queue_timeout\" = \"%1\"").arg(spec.queueTimeoutMs));
    }

    const QString cpuHard = validatePercentOrEmpty(
        spec.cpuHardLimit, trText(QStringLiteral("CPU 硬限")));
    if (!cpuHard.isEmpty()) {
        props.append(QStringLiteral("\"cpu_hard_limit\" = %1")
                         .arg(quotePropertyValue(cpuHard, trText(QStringLiteral("CPU 硬限")))));
    }

    if (spec.scanThreadNum < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("扫描线程数不能为负数")).toStdString());
    }
    if (spec.scanThreadNum > 0) {
        props.append(QStringLiteral("\"scan_thread_num\" = \"%1\"").arg(spec.scanThreadNum));
    }

    const QString tag = spec.tag.trimmed();
    if (!tag.isEmpty()) {
        props.append(QStringLiteral("\"tag\" = %1")
                         .arg(quotePropertyValue(tag, trText(QStringLiteral("标签")))));
    }
    return props;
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

qint64 int64Cell(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return static_cast<qint64>(d);
    return fallback;
}

int intCell(const QVector<QVariant> &row, int index, int fallback = 0) {
    return static_cast<int>(int64Cell(row, index, fallback));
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

int clampInt(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Workload Groups
// ---------------------------------------------------------------------------

QString buildDorisShowWorkloadGroupsSql() {
    return QStringLiteral("SHOW WORKLOAD GROUPS;");
}

QVector<DorisWorkloadGroupInfo> parseDorisWorkloadGroups(const QueryResult &result) {
    QVector<DorisWorkloadGroupInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iCpuShare = findColumnIndex(
        result, QStringList{QStringLiteral("cpu_share"), QStringLiteral("cpushare")});
    const int iMemLimit = findColumnIndex(
        result, QStringList{QStringLiteral("memory_limit"), QStringLiteral("memorylimit")});
    const int iOvercommit = findColumnIndex(
        result, QStringList{QStringLiteral("enable_memory_overcommit"),
                            QStringLiteral("enablememoryovercommit")});
    const int iMaxConc = findColumnIndex(
        result, QStringList{QStringLiteral("max_concurrency"), QStringLiteral("maxconcurrency")});
    const int iMaxQueue = findColumnIndex(
        result, QStringList{QStringLiteral("max_queue_size"), QStringLiteral("maxqueuesize")});
    const int iQueueTimeout = findColumnIndex(
        result, QStringList{QStringLiteral("queue_timeout"), QStringLiteral("queue_timeout_ms"),
                            QStringLiteral("queuetimeout")});
    const int iCpuHard = findColumnIndex(
        result, QStringList{QStringLiteral("cpu_hard_limit"), QStringLiteral("cpuhardlimit")});
    const int iScanThreads = findColumnIndex(
        result, QStringList{QStringLiteral("scan_thread_num"), QStringLiteral("scanthreadnum")});
    const int iTag = findColumnIndex(result, QStringList{QStringLiteral("tag")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisWorkloadGroupInfo info;
        info.id = stringCell(row, iId);
        info.name = stringCell(row, iName);
        info.cpuShare = stringCell(row, iCpuShare);
        info.memoryLimit = stringCell(row, iMemLimit);
        info.enableMemoryOvercommit = boolCell(row, iOvercommit);
        info.maxConcurrency = stringCell(row, iMaxConc);
        info.maxQueueSize = stringCell(row, iMaxQueue);
        info.queueTimeoutMs = stringCell(row, iQueueTimeout);
        info.cpuHardLimit = stringCell(row, iCpuHard);
        info.scanThreadNum = stringCell(row, iScanThreads);
        info.tag = stringCell(row, iTag);
        out.append(info);
    }
    return out;
}

QString buildDorisCreateWorkloadGroupSql(const DorisWorkloadGroupSpec &spec,
                                         bool ifNotExists) {
    const QString quotedName = quoteDorisIdentifier(
        spec.name, trText(QStringLiteral("工作负载组名称")));
    if (spec.cpuShare <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("CPU 权重必须大于 0")).toStdString());
    }
    const QStringList props = buildWorkloadGroupProperties(spec);
    if (props.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("工作负载组属性不能为空")).toStdString());
    }
    return QStringLiteral("CREATE WORKLOAD GROUP %1%2\nPROPERTIES (\n    %3\n);")
        .arg(ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString(),
             quotedName,
             props.join(QStringLiteral(",\n    ")));
}

QString buildDorisAlterWorkloadGroupSql(const DorisWorkloadGroupSpec &spec) {
    const QString quotedName = quoteDorisIdentifier(
        spec.name, trText(QStringLiteral("工作负载组名称")));
    const QStringList props = buildWorkloadGroupProperties(spec);
    if (props.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("工作负载组属性不能为空")).toStdString());
    }
    return QStringLiteral("ALTER WORKLOAD GROUP %1\nPROPERTIES (\n    %2\n);")
        .arg(quotedName, props.join(QStringLiteral(",\n    ")));
}

QString buildDorisDropWorkloadGroupSql(const QString &name, bool ifExists) {
    const QString quotedName = quoteDorisIdentifier(
        name, trText(QStringLiteral("工作负载组名称")));
    return QStringLiteral("DROP WORKLOAD GROUP %1%2;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString(), quotedName);
}

// ---------------------------------------------------------------------------
// 2. Workload Policies
// ---------------------------------------------------------------------------

QString buildDorisShowWorkloadPoliciesSql() {
    return QStringLiteral("SHOW WORKLOAD SCHED POLICIES;");
}

QVector<DorisWorkloadPolicyInfo> parseDorisWorkloadPolicies(const QueryResult &result) {
    QVector<DorisWorkloadPolicyInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iCond = findColumnIndex(
        result, QStringList{QStringLiteral("condition"), QStringLiteral("conditions")});
    const int iAct = findColumnIndex(
        result, QStringList{QStringLiteral("action"), QStringLiteral("actions")});
    const int iPriority = findColumnIndex(result, QStringList{QStringLiteral("priority")});
    const int iEnabled = findColumnIndex(result, QStringList{QStringLiteral("enabled")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iGroup = findColumnIndex(
        result, QStringList{QStringLiteral("workloadgroup"),
                            QStringLiteral("workload_group")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisWorkloadPolicyInfo info;
        info.id = stringCell(row, iId);
        info.name = stringCell(row, iName);
        info.conditions = stringCell(row, iCond);
        info.actions = stringCell(row, iAct);
        info.priority = intCell(row, iPriority);
        info.enabled = iEnabled >= 0 ? boolCell(row, iEnabled) : true;
        info.version = stringCell(row, iVersion);
        info.workloadGroup = stringCell(row, iGroup);
        out.append(info);
    }
    return out;
}

QString buildDorisCreateWorkloadPolicySql(const DorisWorkloadPolicySpec &spec,
                                          bool ifNotExists) {
    const QString quotedName = quoteDorisIdentifier(
        spec.name, trText(QStringLiteral("调度策略名称")));
    ensureValidSingleLine(spec.conditions, trText(QStringLiteral("策略条件")), true);
    ensureNoSemicolon(spec.conditions, trText(QStringLiteral("策略条件")));
    ensureValidSingleLine(spec.actions, trText(QStringLiteral("策略动作")), true);
    ensureNoSemicolon(spec.actions, trText(QStringLiteral("策略动作")));

    if (spec.priority < 0 || spec.priority > kMaxPolicyPriority) {
        throw std::runtime_error(
            trText(QStringLiteral("策略优先级必须在 0 到 100 之间")).toStdString());
    }

    QStringList props;
    props.append(QStringLiteral("\"enabled\" = \"%1\"")
                     .arg(spec.enabled ? QStringLiteral("true") : QStringLiteral("false")));
    props.append(QStringLiteral("\"priority\" = \"%1\"").arg(spec.priority));

    const QString group = spec.workloadGroup.trimmed();
    if (!group.isEmpty()) {
        props.append(QStringLiteral("\"workload_group\" = %1")
                         .arg(quotePropertyValue(group, trText(QStringLiteral("工作负载组名称")))));
    }

    return QStringLiteral(
               "CREATE WORKLOAD SCHED POLICY %1%2\nCONDITIONS(%3)\nACTIONS(%4)\nPROPERTIES (\n    %5\n);")
        .arg(ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString(),
             quotedName,
             spec.conditions.trimmed(),
             spec.actions.trimmed(),
             props.join(QStringLiteral(",\n    ")));
}

QString buildDorisDropWorkloadPolicySql(const QString &name, bool ifExists) {
    const QString quotedName = quoteDorisIdentifier(
        name, trText(QStringLiteral("调度策略名称")));
    return QStringLiteral("DROP WORKLOAD SCHED POLICY %1%2;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString(), quotedName);
}

// ---------------------------------------------------------------------------
// 3. Row Policies
// ---------------------------------------------------------------------------

QString buildDorisShowRowPoliciesSql(const QString &userOrRole) {
    const QString trimmed = userOrRole.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("SHOW ROW POLICY;");
    ensureValidSingleLine(trimmed, trText(QStringLiteral("用户或角色")), false);
    if (trimmed.startsWith(QStringLiteral("ROLE "), Qt::CaseInsensitive)) {
        const QString roleName = trimmed.mid(5).trimmed();
        return QStringLiteral("SHOW ROW POLICY FOR %1;")
            .arg(formatDorisPrincipal(roleName, true));
    }
    return QStringLiteral("SHOW ROW POLICY FOR %1;")
        .arg(formatDorisPrincipal(trimmed, false));
}

QVector<DorisRowPolicyInfo> parseDorisRowPolicies(const QueryResult &result) {
    QVector<DorisRowPolicyInfo> out;
    const int iPolicyName = findColumnIndex(
        result, QStringList{QStringLiteral("policyname"), QStringLiteral("policy_name")});
    const int iDb = findColumnIndex(
        result, QStringList{QStringLiteral("dbname"), QStringLiteral("db_name"),
                            QStringLiteral("database")});
    const int iTable = findColumnIndex(
        result, QStringList{QStringLiteral("tablename"), QStringLiteral("table_name"),
                            QStringLiteral("table")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iFilterType = findColumnIndex(
        result, QStringList{QStringLiteral("filtertype"), QStringLiteral("filter_type")});
    const int iWhere = findColumnIndex(
        result, QStringList{QStringLiteral("wherepredicate"), QStringLiteral("where_predicate"),
                            QStringLiteral("predicate")});
    const int iOrigin = findColumnIndex(
        result, QStringList{QStringLiteral("originstmt"), QStringLiteral("origin_stmt")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user")});
    const int iRole = findColumnIndex(
        result, QStringList{QStringLiteral("rolename"), QStringLiteral("role_name"),
                            QStringLiteral("role")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisRowPolicyInfo info;
        info.policyName = stringCell(row, iPolicyName);
        info.dbName = stringCell(row, iDb);
        info.tableName = stringCell(row, iTable);
        info.type = stringCell(row, iType);
        info.filterType = stringCell(row, iFilterType);
        info.wherePredicate = stringCell(row, iWhere);
        info.originStmt = stringCell(row, iOrigin);
        info.user = stringCell(row, iUser);
        info.roleName = stringCell(row, iRole);
        out.append(info);
    }
    return out;
}

QString buildDorisCreateRowPolicySql(const DorisRowPolicySpec &spec) {
    const QString policy = quoteDorisIdentifier(
        spec.policyName, trText(QStringLiteral("行策略名称")));
    const QString db = quoteDorisIdentifier(
        spec.dbName, trText(QStringLiteral("数据库名称")));
    const QString table = quoteDorisIdentifier(
        spec.tableName, trText(QStringLiteral("表名")));
    const QString principalSql = formatDorisPrincipal(spec.principal, spec.forRole);

    const QString filterType = spec.filterType.trimmed().toUpper();
    if (filterType != QLatin1String("PERMISSIVE") &&
        filterType != QLatin1String("RESTRICTIVE")) {
        throw std::runtime_error(
            trText(QStringLiteral("过滤类型必须为 PERMISSIVE 或 RESTRICTIVE"))
                .toStdString());
    }

    ensureValidSingleLine(spec.filterExpr, trText(QStringLiteral("过滤表达式")), true);
    ensureNoSemicolon(spec.filterExpr, trText(QStringLiteral("过滤表达式")));

    return QStringLiteral("CREATE ROW POLICY %1 ON %2.%3 AS %4 TO %5 USING (%6);")
        .arg(policy, db, table, filterType, principalSql, spec.filterExpr.trimmed());
}

QString buildDorisDropRowPolicySql(const QString &policyName,
                                   const QString &dbName,
                                   const QString &tableName,
                                   bool forRole,
                                   const QString &principal) {
    const QString policy = quoteDorisIdentifier(
        policyName, trText(QStringLiteral("行策略名称")));
    const QString db = quoteDorisIdentifier(
        dbName, trText(QStringLiteral("数据库名称")));
    const QString table = quoteDorisIdentifier(
        tableName, trText(QStringLiteral("表名")));
    const QString trimmedPrincipal = principal.trimmed();
    if (trimmedPrincipal.isEmpty()) {
        return QStringLiteral("DROP ROW POLICY %1 ON %2.%3;")
            .arg(policy, db, table);
    }
    return QStringLiteral("DROP ROW POLICY %1 ON %2.%3 FOR %4;")
        .arg(policy, db, table, formatDorisPrincipal(trimmedPrincipal, forRole));
}

// ---------------------------------------------------------------------------
// 4. Audit Log Top Queries
// ---------------------------------------------------------------------------

QString buildDorisAuditLogTopSql(const DorisAuditLogQuerySpec &spec) {
    const QString orderBy = spec.orderBy.trimmed().toLower();
    if (orderBy != QLatin1String("query_time") &&
        orderBy != QLatin1String("scan_bytes") &&
        orderBy != QLatin1String("scan_rows")) {
        throw std::runtime_error(
            trText(QStringLiteral("排序字段必须为 query_time、scan_bytes 或 scan_rows"))
                .toStdString());
    }

    const int hours = clampInt(spec.hoursBack, kMinAuditHours, kMaxAuditHours);
    const int limit = clampInt(spec.limit, kMinAuditLimit, kMaxAuditLimit);
    const qint64 minMs = std::max<qint64>(0, spec.minQueryTimeMs);

    QStringList conditions;
    conditions.append(
        QStringLiteral("`time` >= DATE_SUB(NOW(), INTERVAL %1 HOUR)").arg(hours));
    conditions.append(QStringLiteral("`query_time` >= %1").arg(minMs));

    const QString userFilter = spec.userFilter.trimmed();
    if (!userFilter.isEmpty()) {
        conditions.append(
            QStringLiteral("`user` = %1")
                .arg(quoteStringLiteral(userFilter, trText(QStringLiteral("用户过滤")))));
    }
    const QString dbFilter = spec.dbFilter.trimmed();
    if (!dbFilter.isEmpty()) {
        conditions.append(
            QStringLiteral("`db` = %1")
                .arg(quoteStringLiteral(dbFilter, trText(QStringLiteral("数据库过滤")))));
    }

    return QStringLiteral(
               "SELECT `query_id`, `time`, `user`, `db`, `state`, "
               "`query_time`, `scan_bytes`, `scan_rows`, `return_rows`, `stmt`\n"
               "FROM `__internal_schema`.`audit_log`\n"
               "WHERE %1\n"
               "ORDER BY `%2` DESC\n"
               "LIMIT %3;")
        .arg(conditions.join(QStringLiteral(" AND ")),
             orderBy,
             QString::number(limit));
}

QVector<DorisAuditLogEntry> parseDorisAuditLogEntries(const QueryResult &result) {
    QVector<DorisAuditLogEntry> out;
    const int iQueryId = findColumnIndex(
        result, QStringList{QStringLiteral("query_id"), QStringLiteral("queryid")});
    const int iTime = findColumnIndex(result, QStringList{QStringLiteral("time")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db")});
    const int iState = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int iQueryTime = findColumnIndex(
        result, QStringList{QStringLiteral("query_time"), QStringLiteral("querytime")});
    const int iScanBytes = findColumnIndex(
        result, QStringList{QStringLiteral("scan_bytes"), QStringLiteral("scanbytes")});
    const int iScanRows = findColumnIndex(
        result, QStringList{QStringLiteral("scan_rows"), QStringLiteral("scanrows")});
    const int iReturnRows = findColumnIndex(
        result, QStringList{QStringLiteral("return_rows"), QStringLiteral("returnrows")});
    const int iStmt = findColumnIndex(result, QStringList{QStringLiteral("stmt")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisAuditLogEntry entry;
        entry.queryId = stringCell(row, iQueryId);
        entry.time = stringCell(row, iTime);
        entry.user = stringCell(row, iUser);
        entry.db = stringCell(row, iDb);
        entry.state = stringCell(row, iState);
        entry.queryTimeMs = int64Cell(row, iQueryTime);
        entry.scanBytes = int64Cell(row, iScanBytes);
        entry.scanRows = int64Cell(row, iScanRows);
        entry.returnRows = int64Cell(row, iReturnRows);
        entry.stmt = stringCell(row, iStmt);
        out.append(entry);
    }
    return out;
}

} // namespace quesail
