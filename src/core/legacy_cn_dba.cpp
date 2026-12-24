// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/legacy_cn_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultLegacyCnMaxRows = 200;
constexpr qint64 kDefaultLegacyCnMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultLegacyCnMaxCellBytes = 32768;
constexpr int kMaxIdentifierLength = 128;
constexpr int kMaxTableParts = 3;

QueryLimits defaultLegacyCnLimits() {
    return QueryLimits{kDefaultLegacyCnMaxRows, kDefaultLegacyCnMaxBytes, kDefaultLegacyCnMaxCellBytes};
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

bool containsControlChars(const QString &text, bool allowNewlines) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0) return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t')) continue;
            return true;
        }
    }
    return false;
}

void ensureSingleLineValue(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty())
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    if (containsControlChars(value, false))
        throw std::runtime_error(trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
}

void ensureSupportedKind(DatabaseKind kind) {
    if (!isLegacyCnDbaKind(kind)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的国产企业级/Informix 引擎类型：%1"))
                .arg(databaseKindName(kind)).toStdString());
    }
}

QString sanitizeHost(const QString &host) {
    const QString h = host.trimmed();
    if (h.isEmpty()) return QStringLiteral("127.0.0.1");
    ensureSingleLineValue(h, trText(QStringLiteral("主机名")), true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9._:\[\]-]+$)re"));
    if (!re.match(h).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("主机名包含非法字符")).toStdString());
    return h;
}

QString sanitizeCliToken(const QString &token, const QString &label, const QString &fallback = {}) {
    const QString t = token.trimmed();
    if (t.isEmpty()) return fallback;
    ensureSingleLineValue(t, label, true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9._:/@-]+$)re"));
    if (!re.match(t).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("%1包含不安全的命令行字符")).arg(label).toStdString());
    return t;
}

QString sanitizeFilePath(const QString &path, const QString &label, const QString &fallback) {
    const QString p = path.trimmed();
    if (p.isEmpty()) return fallback;
    ensureSingleLineValue(p, label, true);
    if (p.contains(QLatin1Char(';')) || p.contains(QLatin1Char('|')) ||
        p.contains(QLatin1Char('`')) || p.contains(QStringLiteral("$("))) {
        throw std::runtime_error(trText(QStringLiteral("%1包含不安全的路径字符")).arg(label).toStdString());
    }
    return p;
}

QString sanitizeDigitsOnly(const QString &value, const QString &label, bool required) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty()) {
        if (required) throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
        return {};
    }
    static const QRegularExpression re(QStringLiteral(R"re(^\d+$)re"));
    if (!re.match(trimmed).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("%1仅允许纯数字")).arg(label).toStdString());
    return trimmed;
}

QString validateSafePattern(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) return {};
    ensureSingleLineValue(trimmed, label, true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9._$*-]+$)re"));
    if (int(trimmed.size()) > 128 || !re.match(trimmed).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("%1包含非法字符")).arg(label).toStdString());
    return trimmed;
}

QString validatePartitionSpec(const QString &spec) {
    const QString trimmed = spec.trimmed();
    if (trimmed.isEmpty()) return {};
    ensureSingleLineValue(trimmed, trText(QStringLiteral("分区条件")), true);
    if (trimmed.contains(QLatin1Char(';')) || trimmed.contains(QStringLiteral("--")) ||
        trimmed.contains(QStringLiteral("/*")) || trimmed.contains(QStringLiteral("*/"))) {
        throw std::runtime_error(trText(QStringLiteral("分区条件包含非法 SQL 片段")).toStdString());
    }
    return trimmed;
}

QStringList splitTablePathParts(const QString &rawPath, QChar quoteChar) {
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) throw std::runtime_error(trText(QStringLiteral("表名不能为空")).toStdString());
    if (containsControlChars(trimmed, false))
        throw std::runtime_error(trText(QStringLiteral("表名包含非法控制字符")).toStdString());

    QStringList parts;
    QString current;
    bool inQuote = false;
    const int len = int(trimmed.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = trimmed.at(i);
        const QChar next = (i + 1 < len) ? trimmed.at(i + 1) : QChar();
        if (inQuote) {
            if (ch == quoteChar) {
                if (next == quoteChar) { current.append(quoteChar); ++i; }
                else { inQuote = false; }
            } else { current.append(ch); }
            continue;
        }
        if (ch == quoteChar) inQuote = true;
        else if (ch == QLatin1Char('.')) { parts.append(current.trimmed()); current.clear(); }
        else current.append(ch);
    }
    if (inQuote) throw std::runtime_error(trText(QStringLiteral("表名引号未闭合")).toStdString());
    parts.append(current.trimmed());
    if (int(parts.size()) > kMaxTableParts)
        throw std::runtime_error(trText(QStringLiteral("表名最多支持三段式路径")).toStdString());
    for (int i = 0; i < int(parts.size()); ++i) {
        if (parts.at(i).isEmpty())
            throw std::runtime_error(trText(QStringLiteral("表名路径中包含空段")).toStdString());
    }
    return parts;
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0) return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    return (index < 0 || index >= int(row.size())) ? QVariant{} : row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    return (!v.isValid() || v.isNull()) ? QString{} : v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull()) return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    return ok ? n : static_cast<qint64>(v.toDouble());
}

QString joinExtraColumns(const QueryResult &result, const QVector<QVariant> &row,
                         const QVector<int> &usedIndices, bool redactSensitive = true) {
    QStringList pairs;
    for (int i = 0; i < int(result.columns.size()) && i < int(row.size()); ++i) {
        if (usedIndices.contains(i)) continue;
        const QString col = result.columns.at(i).trimmed();
        QString val = stringCell(row, i);
        if (val.isEmpty()) continue;
        if (redactSensitive && isLegacyCnDbaSensitiveKey(col)) val = QStringLiteral("<REDACTED>");
        pairs.append(QStringLiteral("%1=%2").arg(col, val));
    }
    return pairs.join(QStringLiteral(", "));
}

QueryResult runBoundedQuery(const ConnectionProfile &profile, const QString &sql,
                            const Cancellation &cancel, QueryLimits limits, QString *errorOut) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut) *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建数据库会话"));
            if (errorOut) *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty())
            *errorOut = trText(QStringLiteral("操作已取消"));
        else if (!res.error.isEmpty() && errorOut)
            *errorOut = redactLegacyCnDbaSecrets(res.error);
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = redactLegacyCnDbaSecrets(QString::fromUtf8(e.what()));
        if (errorOut) *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 DBA 命令时发生未知错误"));
        if (errorOut) *errorOut = err.error;
        return err;
    }
}

int defaultPortForKind(DatabaseKind kind) {
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar: return 2003;
    case LegacyCnDbaEngineFamily::SunDb: return 22581;
    case LegacyCnDbaEngineFamily::XuguDb: return 5138;
    case LegacyCnDbaEngineFamily::Informix: return 9088;
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb: return 10000;
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return 0;
}

QString defaultDbNameForKind(DatabaseKind kind) {
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar: return QStringLiteral("OSRDB");
    case LegacyCnDbaEngineFamily::SunDb: return QStringLiteral("SUNDB");
    case LegacyCnDbaEngineFamily::XuguDb: return QStringLiteral("SYSTEM");
    case LegacyCnDbaEngineFamily::Informix: return QStringLiteral("sysmaster");
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb: return QStringLiteral("default");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return QStringLiteral("default");
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Family & Identifier Validation / Quoting / Redaction
// ---------------------------------------------------------------------------

LegacyCnDbaEngineFamily legacyCnDbaEngineFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Oscar: return LegacyCnDbaEngineFamily::Oscar;
    case DatabaseKind::SunDb: return LegacyCnDbaEngineFamily::SunDb;
    case DatabaseKind::XuguDb: return LegacyCnDbaEngineFamily::XuguDb;
    case DatabaseKind::Informix: return LegacyCnDbaEngineFamily::Informix;
    case DatabaseKind::Inceptor: return LegacyCnDbaEngineFamily::Inceptor;
    case DatabaseKind::ArgoDb: return LegacyCnDbaEngineFamily::ArgoDb;
    default: return LegacyCnDbaEngineFamily::Unknown;
    }
}

bool isLegacyCnDbaKind(DatabaseKind kind) {
    return legacyCnDbaEngineFamily(kind) != LegacyCnDbaEngineFamily::Unknown;
}

bool isLegacyCnDbaTranswarp(DatabaseKind kind) {
    const LegacyCnDbaEngineFamily fam = legacyCnDbaEngineFamily(kind);
    return fam == LegacyCnDbaEngineFamily::Inceptor || fam == LegacyCnDbaEngineFamily::ArgoDb;
}

QString legacyCnDbaEngineLabel(DatabaseKind kind) {
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar: return QStringLiteral("Oscar (ShenTong)");
    case LegacyCnDbaEngineFamily::SunDb: return QStringLiteral("SunDB");
    case LegacyCnDbaEngineFamily::XuguDb: return QStringLiteral("XuguDB");
    case LegacyCnDbaEngineFamily::Informix: return QStringLiteral("IBM Informix");
    case LegacyCnDbaEngineFamily::Inceptor: return QStringLiteral("Transwarp Inceptor");
    case LegacyCnDbaEngineFamily::ArgoDb: return QStringLiteral("Transwarp ArgoDB");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return databaseKindName(kind);
}

QString quoteLegacyCnDbaIdentifier(const QString &identifier, DatabaseKind kind, const QString &label) {
    const QString effLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureSingleLineValue(trimmed, effLabel, true);
    if (int(trimmed.size()) > kMaxIdentifierLength) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 %2 个字符")).arg(effLabel).arg(kMaxIdentifierLength).toStdString());
    }
    if (isLegacyCnDbaTranswarp(kind)) {
        QString escaped = trimmed;
        escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + escaped + QLatin1Char('`');
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteLegacyCnDbaQualifiedTable(const QString &tablePath, DatabaseKind kind) {
    const QChar quoteChar = isLegacyCnDbaTranswarp(kind) ? QLatin1Char('`') : QLatin1Char('"');
    const QStringList parts = splitTablePathParts(tablePath, quoteChar);
    QStringList quoted;
    quoted.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i)
        quoted.append(quoteLegacyCnDbaIdentifier(parts.at(i), kind, trText(QStringLiteral("表名段"))));
    return quoted.join(QLatin1Char('.'));
}

QString quoteLegacyCnDbaStringLiteral(const QString &value, const QString &label) {
    const QString effLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (containsControlChars(value, false))
        throw std::runtime_error(trText(QStringLiteral("%1包含非法控制字符")).arg(effLabel).toStdString());
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool isLegacyCnDbaSensitiveKey(const QString &key) {
    static const QRegularExpression re(
        QStringLiteral(R"re((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|secret|token|apikey|api_key|access_key|secret_key|private_key|bearer|credential|kerberos_keytab|sasl_secret)(?:$|[^A-Za-z0-9]))re"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(key).hasMatch();
}

QString redactLegacyCnDbaSecrets(const QString &text) {
    if (text.isEmpty()) return text;
    QString out = text;
    static const QRegularExpression kvSecretRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|secret|token|apikey|api_key|access_key|secret_key|private_key|credential|sasl_secret)\s*[:=]\s*)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|[^\s;]+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kvSecretRe, QStringLiteral("\\1<REDACTED>"));

    static const QRegularExpression identifiedByRe(
        QStringLiteral(R"re((\bIDENTIFIED\s+BY\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(identifiedByRe, QStringLiteral("\\1'<REDACTED>'"));

    static const QRegularExpression bearerRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])Bearer\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s"']+)re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(bearerRe, QStringLiteral("\\1<REDACTED>"));

    static const QRegularExpression longFlagRe(
        QStringLiteral(R"re((--(?:password|passwd|token|secret|api[-_]?key)(?:\s+|=))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(longFlagRe, QStringLiteral("\\1<REDACTED>"));

    // Separate case-sensitive regexes for -p and -P (never CaseInsensitiveOption with -P).
    static const QRegularExpression kLowerPFlagRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9-])-p(?:\s+|=))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"));
    out.replace(kLowerPFlagRe, QStringLiteral("\\1<REDACTED>"));

    static const QRegularExpression kUpperPFlagRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9-])-P(?:\s+|=))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"));
    out.replace(kUpperPFlagRe, QStringLiteral("\\1<REDACTED>"));
    return out;
}

// ---------------------------------------------------------------------------
// 1. Instance, Nodes & High-Availability Topology
// ---------------------------------------------------------------------------

QString buildLegacyCnDbaInstanceInfoSql(DatabaseKind kind) {
    ensureSupportedKind(kind);
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb:
        return QStringLiteral("SELECT INSTANCE_NAME, HOST_NAME, VERSION, STATUS, DATABASE_STATUS FROM V$INSTANCE;");
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SELECT * FROM SYS_NODES;");
    case LegacyCnDbaEngineFamily::Informix:
        return QStringLiteral("SELECT FIRST 50 dbsnum, name, owner, is_mirrored, is_blobspace, is_temp, pagesize FROM sysmaster:sysdbspaces;");
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return QStringLiteral("SHOW DATABASES;");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaDatabaseListSql(DatabaseKind kind) {
    ensureSupportedKind(kind);
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
        return QStringLiteral("SELECT NAME, OPEN_MODE, LOG_MODE, CREATED FROM V$DATABASE;");
    case LegacyCnDbaEngineFamily::SunDb:
        return QStringLiteral("SELECT OWNER, TABLE_NAME, TABLESPACE_NAME, NUM_ROWS FROM ALL_TABLES WHERE ROWNUM <= 200;");
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SELECT * FROM SYS_DATABASES;");
    case LegacyCnDbaEngineFamily::Informix:
        return QStringLiteral("SELECT FIRST 50 uniqid, number, flags, size, used FROM sysmaster:syslogs ORDER BY number;");
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return QStringLiteral("SHOW DATABASES;");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaClusterTopologySql(DatabaseKind kind, const QString &schema) {
    ensureSupportedKind(kind);
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
        return QStringLiteral("SELECT TABLESPACE_NAME, STATUS, CONTENTS, BLOCK_SIZE, EXTENT_MANAGEMENT FROM DBA_TABLESPACES;");
    case LegacyCnDbaEngineFamily::SunDb:
        return QStringLiteral("SELECT OWNER, TABLE_NAME, TABLESPACE_NAME, NUM_ROWS FROM ALL_TABLES WHERE ROWNUM <= 200;");
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SHOW NODE;");
    case LegacyCnDbaEngineFamily::Informix:
        return QStringLiteral("SELECT FIRST 50 uniqid, number, flags, size, used FROM sysmaster:syslogs ORDER BY number;");
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb: {
        const QString s = schema.trimmed();
        if (s.isEmpty()) return QStringLiteral("SHOW TABLES;");
        return QStringLiteral("SHOW TABLES IN %1;").arg(quoteLegacyCnDbaIdentifier(s, kind, trText(QStringLiteral("数据库"))));
    }
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaStorageEngineCheckSql(DatabaseKind kind, const QString &tablePath) {
    ensureSupportedKind(kind);
    if (isLegacyCnDbaTranswarp(kind)) {
        const QString tbl = tablePath.trimmed();
        if (tbl.isEmpty()) return QStringLiteral("SET;");
        return QStringLiteral("DESCRIBE FORMATTED %1;").arg(quoteLegacyCnDbaQualifiedTable(tbl, kind));
    }
    return buildLegacyCnDbaClusterTopologySql(kind);
}

QString buildLegacyCnDbaRuntimeParamSql(DatabaseKind kind, const QString &filterKey) {
    ensureSupportedKind(kind);
    const QString key = validateSafePattern(filterKey, trText(QStringLiteral("参数名")));
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb:
        if (key.isEmpty()) return QStringLiteral("SELECT NAME, VALUE, DESCRIPTION FROM V$PARAMETER;");
        return QStringLiteral("SELECT NAME, VALUE, DESCRIPTION FROM V$PARAMETER WHERE UPPER(NAME) LIKE UPPER(%1);")
            .arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + key + QLatin1Char('%')));
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SHOW ALL;");
    case LegacyCnDbaEngineFamily::Informix:
        if (key.isEmpty()) return QStringLiteral("SELECT FIRST 100 cf_name, cf_effective, cf_default FROM sysmaster:sysconfig;");
        return QStringLiteral("SELECT FIRST 100 cf_name, cf_effective, cf_default FROM sysmaster:sysconfig WHERE LOWER(cf_name) LIKE LOWER(%1);")
            .arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + key + QLatin1Char('%')));
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return key.isEmpty() ? QStringLiteral("SET;") : QStringLiteral("SET %1;").arg(key);
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaTopologyCliPreview(DatabaseKind kind, const QString &host, int port,
                                           const QString &user, const QString &database) {
    ensureSupportedKind(kind);
    const QString h = sanitizeHost(host);
    const int p = port > 0 ? port : defaultPortForKind(kind);
    const QString u = sanitizeCliToken(user, trText(QStringLiteral("用户名")), QStringLiteral("dba"));
    const QString db = sanitizeCliToken(database, trText(QStringLiteral("数据库")), defaultDbNameForKind(kind));
    QString out;
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
        out = trText(QStringLiteral("-- 神通 Oscar 实例与集群拓扑巡检命令\nosql -h %1 -p %2 -U %3 -d %4 -W\n-- 连接后可执行：\nSELECT INSTANCE_NAME, HOST_NAME, VERSION, STATUS FROM V$INSTANCE;\nSELECT NAME, OPEN_MODE, LOG_MODE FROM V$DATABASE;\nSELECT TABLESPACE_NAME, STATUS, CONTENTS FROM DBA_TABLESPACES;")).arg(h).arg(p).arg(u, db);
        break;
    case LegacyCnDbaEngineFamily::SunDb:
        out = trText(QStringLiteral("-- 科蓝 SunDB 实例与会话巡检命令\ngsql %3@%1:%2/%4 --prompt\n-- 连接后可执行：\nSELECT INSTANCE_NAME, HOST_NAME, VERSION, STATUS FROM V$INSTANCE;\nSELECT OWNER, TABLE_NAME, TABLESPACE_NAME FROM ALL_TABLES WHERE ROWNUM <= 200;")).arg(h).arg(p).arg(u, db);
        break;
    case LegacyCnDbaEngineFamily::XuguDb:
        out = trText(QStringLiteral("-- 虚谷 XuguDB 集群节点与拓扑巡检命令\nSHOW NODE;\nSELECT * FROM SYS_NODES;\nSELECT * FROM SYS_DATABASES;\n-- 目标端点：%1:%2 / %4 (user=%3)")).arg(h).arg(p).arg(u, db);
        break;
    case LegacyCnDbaEngineFamily::Informix:
        out = trText(QStringLiteral("# IBM Informix 高可用与实例运行态诊断（在实例宿主机执行）\nonstat -g dis      # 查看服务状态与连接端口\nonstat -g ses      # 查看活动会话\nonstat -g sql      # 查看当前 SQL\nonstat -d          # 查看 dbspace 与 chunk\nonstat -l          # 查看物理与逻辑日志\n# 目标端点：%1:%2 / %4 (user=%3)")).arg(h).arg(p).arg(u, db);
        break;
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        out = trText(QStringLiteral("# Transwarp 星环 %1 连接与存储引擎检查\nbeeline -u \"jdbc:hive2://%2:%3/%5\" -n %4 -p <PASSWORD> -e \"SHOW DATABASES;\"\n-- 存储引擎检查（Holodesk / Hyperbase / ArgoDB）：\nDESCRIBE FORMATTED <db>.<table>;\nSHOW COMPACTIONS;")).arg(legacyCnDbaEngineLabel(kind), h).arg(p).arg(u, db);
        break;
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return redactLegacyCnDbaSecrets(out);
}

QVector<LegacyCnDbaInstanceInfo> parseLegacyCnDbaInstanceInfo(const QueryResult &result) {
    QVector<LegacyCnDbaInstanceInfo> out;
    const int nameIdx = findColumnIndex(result, QStringList{QStringLiteral("INSTANCE_NAME"), QStringLiteral("NODE_NAME"), QStringLiteral("name"), QStringLiteral("database_name"), QStringLiteral("DATABASE")});
    const int hostIdx = findColumnIndex(result, QStringList{QStringLiteral("HOST_NAME"), QStringLiteral("NODE_IP"), QStringLiteral("HOST"), QStringLiteral("IP"), QStringLiteral("owner")});
    const int statusIdx = findColumnIndex(result, QStringList{QStringLiteral("STATUS"), QStringLiteral("STATE"), QStringLiteral("NODE_STATE"), QStringLiteral("DATABASE_STATUS"), QStringLiteral("OPEN_MODE")});
    const int verIdx = findColumnIndex(result, QStringList{QStringLiteral("VERSION"), QStringLiteral("BANNER"), QStringLiteral("pagesize")});
    const int roleIdx = findColumnIndex(result, QStringList{QStringLiteral("ROLE"), QStringLiteral("NODE_TYPE"), QStringLiteral("TYPE"), QStringLiteral("is_mirrored")});
    QVector<int> used;
    for (int idx : {nameIdx, hostIdx, statusIdx, verIdx, roleIdx}) if (idx >= 0) used.append(idx);
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaInstanceInfo info;
        info.name = nameIdx >= 0 ? stringCell(row, nameIdx) : stringCell(row, 0);
        info.host = hostIdx >= 0 ? stringCell(row, hostIdx) : QString{};
        info.status = statusIdx >= 0 ? stringCell(row, statusIdx) : QString{};
        info.version = verIdx >= 0 ? stringCell(row, verIdx) : QString{};
        info.role = roleIdx >= 0 ? stringCell(row, roleIdx) : QString{};
        info.extra = joinExtraColumns(result, row, used);
        if (!info.name.isEmpty() || !info.extra.isEmpty()) out.append(info);
    }
    return out;
}

QVector<LegacyCnDbaTopologyEntry> parseLegacyCnDbaTopology(const QueryResult &result, const QString &categoryTag) {
    QVector<LegacyCnDbaTopologyEntry> out;
    const int nameIdx = findColumnIndex(result, QStringList{QStringLiteral("TABLESPACE_NAME"), QStringLiteral("NODE_NAME"), QStringLiteral("TABLE_NAME"), QStringLiteral("tabName"), QStringLiteral("name"), QStringLiteral("NAME"), QStringLiteral("database_name"), QStringLiteral("uniqid"), QStringLiteral("cf_name")});
    const int statusIdx = findColumnIndex(result, QStringList{QStringLiteral("STATUS"), QStringLiteral("STATE"), QStringLiteral("OPEN_MODE"), QStringLiteral("NODE_STATE"), QStringLiteral("flags"), QStringLiteral("VALUE"), QStringLiteral("cf_effective")});
    QVector<int> used;
    if (nameIdx >= 0) used.append(nameIdx);
    if (statusIdx >= 0) used.append(statusIdx);
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaTopologyEntry entry;
        entry.category = categoryTag;
        entry.name = nameIdx >= 0 ? stringCell(row, nameIdx) : stringCell(row, 0);
        entry.status = statusIdx >= 0 ? stringCell(row, statusIdx) : QString{};
        entry.detail = joinExtraColumns(result, row, used);
        if (!entry.name.isEmpty() || !entry.detail.isEmpty()) out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Tablespaces, Partitions, Storage & Compaction
// ---------------------------------------------------------------------------

QString buildLegacyCnDbaStorageUsageSql(DatabaseKind kind, const QString &filter, int limit) {
    ensureSupportedKind(kind);
    const int lim = clampLimit(limit, 1, 500);
    const QString pat = validateSafePattern(filter, trText(QStringLiteral("表空间过滤条件")));
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
        if (pat.isEmpty()) return QStringLiteral("SELECT TABLESPACE_NAME, STATUS, CONTENTS, BLOCK_SIZE, EXTENT_MANAGEMENT FROM DBA_TABLESPACES;");
        return QStringLiteral("SELECT TABLESPACE_NAME, STATUS, CONTENTS, BLOCK_SIZE, EXTENT_MANAGEMENT FROM DBA_TABLESPACES WHERE UPPER(TABLESPACE_NAME) LIKE UPPER(%1);")
            .arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + pat + QLatin1Char('%')));
    case LegacyCnDbaEngineFamily::SunDb:
        if (pat.isEmpty()) return QStringLiteral("SELECT TABLESPACE_NAME, FILE_NAME, BYTES / 1048576 AS TOTAL_MB, MAXBYTES / 1048576 AS MAX_MB, AUTOEXTENSIBLE FROM DBA_DATA_FILES;");
        return QStringLiteral("SELECT TABLESPACE_NAME, FILE_NAME, BYTES / 1048576 AS TOTAL_MB, MAXBYTES / 1048576 AS MAX_MB, AUTOEXTENSIBLE FROM DBA_DATA_FILES WHERE UPPER(TABLESPACE_NAME) LIKE UPPER(%1);")
            .arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + pat + QLatin1Char('%')));
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SELECT * FROM SYS_TABLESPACES;");
    case LegacyCnDbaEngineFamily::Informix:
        if (pat.isEmpty()) {
            return QStringLiteral("SELECT FIRST %1 d.dbsnum, d.name, SUM(c.chksize) AS total_pages, SUM(c.nfree) AS free_pages, d.pagesize, d.is_mirrored, d.is_temp FROM sysmaster:sysdbspaces d JOIN sysmaster:syschunks c ON d.dbsnum = c.dbsnum GROUP BY d.dbsnum, d.name, d.pagesize, d.is_mirrored, d.is_temp ORDER BY d.dbsnum;").arg(lim);
        }
        return QStringLiteral("SELECT FIRST %1 d.dbsnum, d.name, SUM(c.chksize) AS total_pages, SUM(c.nfree) AS free_pages, d.pagesize, d.is_mirrored, d.is_temp FROM sysmaster:sysdbspaces d JOIN sysmaster:syschunks c ON d.dbsnum = c.dbsnum WHERE LOWER(d.name) LIKE LOWER(%2) GROUP BY d.dbsnum, d.name, d.pagesize, d.is_mirrored, d.is_temp ORDER BY d.dbsnum;")
            .arg(lim).arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + pat + QLatin1Char('%')));
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return QStringLiteral("SHOW COMPACTIONS;");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaPartitionsSql(DatabaseKind kind, const QString &tablePath) {
    ensureSupportedKind(kind);
    const QString tbl = tablePath.trimmed();
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        if (tbl.isEmpty()) throw std::runtime_error(trText(QStringLiteral("Inceptor/ArgoDB 查看分区必须指定表名")).toStdString());
        return QStringLiteral("SHOW PARTITIONS %1;").arg(quoteLegacyCnDbaQualifiedTable(tbl, kind));
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb:
        if (tbl.isEmpty()) return QStringLiteral("SELECT TABLE_OWNER, TABLE_NAME, PARTITION_NAME, TABLESPACE_NAME, NUM_ROWS FROM ALL_TAB_PARTITIONS WHERE ROWNUM <= 200;");
        return QStringLiteral("SELECT TABLE_OWNER, TABLE_NAME, PARTITION_NAME, TABLESPACE_NAME, NUM_ROWS FROM ALL_TAB_PARTITIONS WHERE UPPER(TABLE_NAME) = UPPER(%1) AND ROWNUM <= 200;")
            .arg(quoteLegacyCnDbaStringLiteral(tbl));
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SELECT * FROM SYS_PARTIS;");
    case LegacyCnDbaEngineFamily::Informix:
        if (tbl.isEmpty()) return QStringLiteral("SELECT FIRST 200 tabname, partnum, npdata, nrows FROM systables WHERE tabid >= 100;");
        return QStringLiteral("SELECT FIRST 200 tabname, partnum, npdata, nrows FROM systables WHERE LOWER(tabname) = LOWER(%1);")
            .arg(quoteLegacyCnDbaStringLiteral(tbl));
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaTablespaceDdlPreview(DatabaseKind kind, const LegacyCnDbaDatafileOptions &options) {
    ensureSupportedKind(kind);
    const qint64 sizeMb = std::max<qint64>(1, std::min<qint64>(options.sizeMb, 1024 * 1024));
    const qint64 nextMb = std::max<qint64>(1, std::min<qint64>(options.nextMb, 65536));
    const QString path = sanitizeFilePath(options.datafilePath, trText(QStringLiteral("数据文件路径")), QStringLiteral("/data/db/data_01.dbf"));
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb: {
        if (options.resizeExisting)
            return QStringLiteral("ALTER DATABASE DATAFILE %1 RESIZE %2M;").arg(quoteLegacyCnDbaStringLiteral(path)).arg(sizeMb);
        const QString ts = quoteLegacyCnDbaIdentifier(options.tablespace, kind, trText(QStringLiteral("表空间")));
        QString sql = QStringLiteral("ALTER TABLESPACE %1 ADD DATAFILE %2 SIZE %3M").arg(ts, quoteLegacyCnDbaStringLiteral(path)).arg(sizeMb);
        if (options.autoExtend) {
            sql += QStringLiteral(" AUTOEXTEND ON NEXT %1M").arg(nextMb);
            if (options.maxSizeMb > 0) sql += QStringLiteral(" MAXSIZE %1M").arg(options.maxSizeMb);
        }
        return sql + QLatin1Char(';');
    }
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("ALTER TABLESPACE %1 ADD DATAFILE %2 SIZE %3M;")
            .arg(quoteLegacyCnDbaIdentifier(options.tablespace, kind, trText(QStringLiteral("表空间"))),
                 quoteLegacyCnDbaStringLiteral(path)).arg(sizeMb);
    case LegacyCnDbaEngineFamily::Informix: {
        const QString dbspace = sanitizeCliToken(options.tablespace, trText(QStringLiteral("dbspace 名称")), QStringLiteral("datadbs1"));
        return trText(QStringLiteral("# IBM Informix 为 dbspace 新增 chunk（在实例宿主机执行）\nonspaces -a %1 -p %2 -o 0 -s %3"))
            .arg(dbspace, path).arg(sizeMb * 1024);
    }
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb: {
        const QString tbl = options.tablespace.trimmed().isEmpty()
                                ? QStringLiteral("`default`.`target_table`")
                                : quoteLegacyCnDbaQualifiedTable(options.tablespace, kind);
        return trText(QStringLiteral("-- Transwarp 星环存储由 HDFS/Argodb 分布管理，无传统表空间数据文件\n-- 可通过以下 DDL 添加分区或查看存储属性：\nALTER TABLE %1 ADD IF NOT EXISTS PARTITION (dt='2026-01-01');\nDESCRIBE FORMATTED %1;")).arg(tbl);
    }
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaUpdateStatsPreview(DatabaseKind kind, const QString &tablePath, bool highPrecision) {
    ensureSupportedKind(kind);
    const QString tbl = quoteLegacyCnDbaQualifiedTable(tablePath, kind);
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Informix:
        return highPrecision ? QStringLiteral("UPDATE STATISTICS HIGH FOR TABLE %1;").arg(tbl)
                             : QStringLiteral("UPDATE STATISTICS MEDIUM FOR TABLE %1;").arg(tbl);
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return highPrecision ? QStringLiteral("ANALYZE TABLE %1 COMPUTE STATISTICS FOR COLUMNS;").arg(tbl)
                             : QStringLiteral("ANALYZE TABLE %1 COMPUTE STATISTICS;").arg(tbl);
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb:
        return QStringLiteral("ANALYZE TABLE %1 COMPUTE STATISTICS;").arg(tbl);
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("ANALYZE TABLE %1;").arg(tbl);
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaCompactionPreview(DatabaseKind kind, const QString &tablePath,
                                          const QString &partitionSpec, bool major) {
    ensureSupportedKind(kind);
    const QString tbl = quoteLegacyCnDbaQualifiedTable(tablePath, kind);
    const QString part = validatePartitionSpec(partitionSpec);
    if (isLegacyCnDbaTranswarp(kind)) {
        const QString mode = major ? QStringLiteral("major") : QStringLiteral("minor");
        return part.isEmpty()
                   ? QStringLiteral("ALTER TABLE %1 COMPACT '%2';").arg(tbl, mode)
                   : QStringLiteral("ALTER TABLE %1 PARTITION (%2) COMPACT '%3';").arg(tbl, part, mode);
    }
    if (legacyCnDbaEngineFamily(kind) == LegacyCnDbaEngineFamily::Informix)
        return trText(QStringLiteral("-- Informix 无事务 Compaction，建议更新统计信息并检查表碎片：\nUPDATE STATISTICS MEDIUM FOR TABLE %1;")).arg(tbl);
    return trText(QStringLiteral("-- %1 无 Hive/Transwarp 风格 Compaction，建议执行统计信息刷新：\nANALYZE TABLE %2 COMPUTE STATISTICS;"))
        .arg(legacyCnDbaEngineLabel(kind), tbl);
}

QString buildLegacyCnDbaPartitionCleanupPreview(DatabaseKind kind, const QString &tablePath, const QString &partitionSpec) {
    ensureSupportedKind(kind);
    const QString tbl = quoteLegacyCnDbaQualifiedTable(tablePath, kind);
    const QString part = validatePartitionSpec(partitionSpec);
    if (part.isEmpty()) throw std::runtime_error(trText(QStringLiteral("分区名或分区条件不能为空")).toStdString());
    if (isLegacyCnDbaTranswarp(kind))
        return QStringLiteral("ALTER TABLE %1 DROP IF EXISTS PARTITION (%2);").arg(tbl, part);
    if (legacyCnDbaEngineFamily(kind) == LegacyCnDbaEngineFamily::Informix)
        return QStringLiteral("ALTER FRAGMENT ON TABLE %1 DETACH %2 \"archive_detach_tbl\";")
            .arg(tbl, quoteLegacyCnDbaIdentifier(part, kind, trText(QStringLiteral("分片名"))));
    return QStringLiteral("ALTER TABLE %1 DROP PARTITION %2;")
        .arg(tbl, quoteLegacyCnDbaIdentifier(part, kind, trText(QStringLiteral("分区名"))));
}

QVector<LegacyCnDbaStorageUsageEntry> parseLegacyCnDbaStorageUsage(const QueryResult &result) {
    QVector<LegacyCnDbaStorageUsageEntry> out;
    const int nameIdx = findColumnIndex(result, QStringList{QStringLiteral("TABLESPACE_NAME"), QStringLiteral("name"), QStringLiteral("TS_NAME"), QStringLiteral("tabname"), QStringLiteral("COMPACTION_ID")});
    const int kindIdx = findColumnIndex(result, QStringList{QStringLiteral("CONTENTS"), QStringLiteral("TYPE"), QStringLiteral("is_temp"), QStringLiteral("EXTENT_MANAGEMENT"), QStringLiteral("FILE_NAME")});
    const int totalIdx = findColumnIndex(result, QStringList{QStringLiteral("total_pages"), QStringLiteral("TOTAL_MB"), QStringLiteral("TOTAL_SIZE"), QStringLiteral("MAX_MB")});
    const int freeIdx = findColumnIndex(result, QStringList{QStringLiteral("free_pages"), QStringLiteral("FREE_MB"), QStringLiteral("FREE_SIZE")});
    const int statusIdx = findColumnIndex(result, QStringList{QStringLiteral("STATUS"), QStringLiteral("STATE"), QStringLiteral("AUTOEXTENSIBLE"), QStringLiteral("is_mirrored")});
    QVector<int> used;
    for (int idx : {nameIdx, kindIdx, totalIdx, freeIdx, statusIdx}) if (idx >= 0) used.append(idx);
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaStorageUsageEntry e;
        e.name = nameIdx >= 0 ? stringCell(row, nameIdx) : stringCell(row, 0);
        e.kind = kindIdx >= 0 ? stringCell(row, kindIdx) : QString{};
        e.totalUnits = totalIdx >= 0 ? int64Cell(row, totalIdx) : 0;
        e.freeUnits = freeIdx >= 0 ? int64Cell(row, freeIdx) : 0;
        if (e.totalUnits > 0 && freeIdx >= 0)
            e.usagePct = (double(std::max<qint64>(0, e.totalUnits - e.freeUnits)) * 100.0) / double(e.totalUnits);
        e.status = statusIdx >= 0 ? stringCell(row, statusIdx) : QString{};
        e.extra = joinExtraColumns(result, row, used);
        if (!e.name.isEmpty() || !e.extra.isEmpty()) out.append(e);
    }
    return out;
}

QVector<LegacyCnDbaPartitionEntry> parseLegacyCnDbaPartitions(const QueryResult &result) {
    QVector<LegacyCnDbaPartitionEntry> out;
    const int nameIdx = findColumnIndex(result, QStringList{QStringLiteral("partition"), QStringLiteral("PARTITION_NAME"), QStringLiteral("PART_NAME"), QStringLiteral("tabname")});
    QVector<int> used;
    if (nameIdx >= 0) used.append(nameIdx);
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaPartitionEntry p;
        p.name = nameIdx >= 0 ? stringCell(row, nameIdx) : stringCell(row, 0);
        p.detail = joinExtraColumns(result, row, used);
        if (!p.name.isEmpty() || !p.detail.isEmpty()) out.append(p);
    }
    return out;
}

QVector<LegacyCnDbaCompactionEntry> parseLegacyCnDbaCompactions(const QueryResult &result) {
    QVector<LegacyCnDbaCompactionEntry> out;
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("compactionid"), QStringLiteral("ID")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("dbname"), QStringLiteral("database")});
    const int tblIdx = findColumnIndex(result, QStringList{QStringLiteral("tabname"), QStringLiteral("table")});
    const int partIdx = findColumnIndex(result, QStringList{QStringLiteral("partname"), QStringLiteral("partition")});
    const int typeIdx = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("state"), QStringLiteral("status")});
    const int workerIdx = findColumnIndex(result, QStringList{QStringLiteral("workerid"), QStringLiteral("worker")});
    const int startIdx = findColumnIndex(result, QStringList{QStringLiteral("starttime"), QStringLiteral("start_time")});
    const int durIdx = findColumnIndex(result, QStringList{QStringLiteral("duration")});
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaCompactionEntry e;
        e.compactionId = idIdx >= 0 ? stringCell(row, idIdx) : stringCell(row, 0);
        e.database = dbIdx >= 0 ? stringCell(row, dbIdx) : QString{};
        e.table = tblIdx >= 0 ? stringCell(row, tblIdx) : QString{};
        e.partition = partIdx >= 0 ? stringCell(row, partIdx) : QString{};
        e.type = typeIdx >= 0 ? stringCell(row, typeIdx) : QString{};
        e.state = stateIdx >= 0 ? stringCell(row, stateIdx) : QString{};
        e.worker = workerIdx >= 0 ? stringCell(row, workerIdx) : QString{};
        e.startTime = startIdx >= 0 ? stringCell(row, startIdx) : QString{};
        e.duration = durIdx >= 0 ? stringCell(row, durIdx) : QString{};
        out.append(e);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Sessions, Lock Waits, Slow Queries & Termination
// ---------------------------------------------------------------------------

QString buildLegacyCnDbaSessionsSql(DatabaseKind kind, const QString &userFilter, int limit) {
    ensureSupportedKind(kind);
    const int lim = clampLimit(limit, 1, 500);
    const QString user = validateSafePattern(userFilter, trText(QStringLiteral("用户名过滤条件")));
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
        if (user.isEmpty()) return QStringLiteral("SELECT SID, SERIAL#, USERNAME, STATUS, MACHINE, PROGRAM, SQL_TEXT FROM V$SESSION WHERE ROWNUM <= %1;").arg(lim);
        return QStringLiteral("SELECT SID, SERIAL#, USERNAME, STATUS, MACHINE, PROGRAM, SQL_TEXT FROM V$SESSION WHERE UPPER(USERNAME) LIKE UPPER(%1) AND ROWNUM <= %2;")
            .arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + user + QLatin1Char('%'))).arg(lim);
    case LegacyCnDbaEngineFamily::SunDb:
        if (user.isEmpty()) return QStringLiteral("SELECT * FROM V$SESSION WHERE ROWNUM <= %1;").arg(lim);
        return QStringLiteral("SELECT * FROM V$SESSION WHERE UPPER(USERNAME) LIKE UPPER(%1) AND ROWNUM <= %2;")
            .arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + user + QLatin1Char('%'))).arg(lim);
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SELECT * FROM SYS_SESSIONS;");
    case LegacyCnDbaEngineFamily::Informix:
        if (user.isEmpty()) return QStringLiteral("SELECT FIRST %1 sid, username, pid, hostname, tty, connected, state FROM sysmaster:syssessions ORDER BY connected;").arg(lim);
        return QStringLiteral("SELECT FIRST %1 sid, username, pid, hostname, tty, connected, state FROM sysmaster:syssessions WHERE LOWER(username) LIKE LOWER(%2) ORDER BY connected;")
            .arg(lim).arg(quoteLegacyCnDbaStringLiteral(QLatin1Char('%') + user + QLatin1Char('%')));
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return QStringLiteral("SHOW PROCESSLIST;");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaLockWaitsSql(DatabaseKind kind, int limit) {
    ensureSupportedKind(kind);
    const int lim = clampLimit(limit, 1, 500);
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb:
        return QStringLiteral("SELECT SID, TYPE, ID1, ID2, LMODE, REQUEST, BLOCK FROM V$LOCK WHERE (LMODE > 0 OR REQUEST > 0) AND ROWNUM <= %1;").arg(lim);
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("SELECT * FROM SYS_LOCKS;");
    case LegacyCnDbaEngineFamily::Informix:
        return QStringLiteral("SELECT FIRST %1 dbsname, tabname, rowidlk, keynum, type, owner, waiter FROM sysmaster:syslocks WHERE waiter IS NOT NULL OR type IN ('X', 'IX', 'SIX');").arg(lim);
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
        return QStringLiteral("SHOW LOCKS;");
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QString buildLegacyCnDbaKillSessionPreview(DatabaseKind kind, const QString &sessionId, const QString &serialOrPid) {
    ensureSupportedKind(kind);
    const QString trimmedSid = sessionId.trimmed();
    if (isLegacyCnDbaTranswarp(kind)) {
        const QString qid = sanitizeCliToken(trimmedSid, trText(QStringLiteral("查询 / 作业 ID")));
        if (qid.isEmpty()) throw std::runtime_error(trText(QStringLiteral("查询 / 作业 ID 不能为空")).toStdString());
        return trText(QStringLiteral("-- Transwarp 星环终止查询预览（确认目标后再执行）：\nKILL QUERY '%1';\n# 如为 YARN/Guardian 批处理任务：\n# yarn application -kill <application_id>")).arg(qid);
    }
    const QString sid = sanitizeDigitsOnly(trimmedSid, trText(QStringLiteral("会话 ID")), true);
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
    case LegacyCnDbaEngineFamily::SunDb: {
        const QString serial = sanitizeDigitsOnly(serialOrPid, trText(QStringLiteral("Serial#")), false);
        return serial.isEmpty() ? QStringLiteral("ALTER SYSTEM KILL SESSION '%1';").arg(sid)
                                : QStringLiteral("ALTER SYSTEM KILL SESSION '%1,%2';").arg(sid, serial);
    }
    case LegacyCnDbaEngineFamily::XuguDb:
        return QStringLiteral("KILL SESSION %1;").arg(sid);
    case LegacyCnDbaEngineFamily::Informix:
        return trText(QStringLiteral("# IBM Informix 终止会话（在实例宿主机以 informix 用户执行）\nonmode -z %1")).arg(sid);
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb:
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return {};
}

QVector<LegacyCnDbaSessionEntry> parseLegacyCnDbaSessions(const QueryResult &result) {
    QVector<LegacyCnDbaSessionEntry> out;
    const int sidIdx = findColumnIndex(result, QStringList{QStringLiteral("SID"), QStringLiteral("SESSION_ID"), QStringLiteral("SESS_ID"), QStringLiteral("id"), QStringLiteral("QUERY_ID")});
    const int serialIdx = findColumnIndex(result, QStringList{QStringLiteral("SERIAL#"), QStringLiteral("pid"), QStringLiteral("OS_PID")});
    const int userIdx = findColumnIndex(result, QStringList{QStringLiteral("USERNAME"), QStringLiteral("USER"), QStringLiteral("USER_NAME")});
    const int hostIdx = findColumnIndex(result, QStringList{QStringLiteral("MACHINE"), QStringLiteral("hostname"), QStringLiteral("HOST"), QStringLiteral("CLIENT_IP")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("STATUS"), QStringLiteral("state"), QStringLiteral("STATE")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("DATABASE"), QStringLiteral("DB_NAME"), QStringLiteral("SCHEMANAME"), QStringLiteral("db")});
    const int waitIdx = findColumnIndex(result, QStringList{QStringLiteral("WAIT_EVENT"), QStringLiteral("EVENT"), QStringLiteral("tty"), QStringLiteral("PROGRAM")});
    const int sqlIdx = findColumnIndex(result, QStringList{QStringLiteral("SQL_TEXT"), QStringLiteral("SQL"), QStringLiteral("CURRENT_SQL"), QStringLiteral("Info"), QStringLiteral("QUERY")});
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaSessionEntry s;
        s.sid = sidIdx >= 0 ? stringCell(row, sidIdx) : stringCell(row, 0);
        s.serialOrPid = serialIdx >= 0 ? stringCell(row, serialIdx) : QString{};
        s.user = userIdx >= 0 ? stringCell(row, userIdx) : QString{};
        s.host = hostIdx >= 0 ? stringCell(row, hostIdx) : QString{};
        s.state = stateIdx >= 0 ? stringCell(row, stateIdx) : QString{};
        s.database = dbIdx >= 0 ? stringCell(row, dbIdx) : QString{};
        s.waitEvent = waitIdx >= 0 ? stringCell(row, waitIdx) : QString{};
        s.sqlText = sqlIdx >= 0 ? redactLegacyCnDbaSecrets(stringCell(row, sqlIdx)) : QString{};
        out.append(s);
    }
    return out;
}

QVector<LegacyCnDbaLockEntry> parseLegacyCnDbaLocks(const QueryResult &result) {
    QVector<LegacyCnDbaLockEntry> out;
    const int sidIdx = findColumnIndex(result, QStringList{QStringLiteral("SID"), QStringLiteral("owner"), QStringLiteral("SESSION_ID"), QStringLiteral("lockid")});
    const int typeIdx = findColumnIndex(result, QStringList{QStringLiteral("TYPE"), QStringLiteral("locktype"), QStringLiteral("LOCK_TYPE")});
    const int modeIdx = findColumnIndex(result, QStringList{QStringLiteral("LMODE"), QStringLiteral("LOCK_MODE"), QStringLiteral("mode")});
    const int objIdx = findColumnIndex(result, QStringList{QStringLiteral("tabname"), QStringLiteral("table"), QStringLiteral("ID1"), QStringLiteral("OBJECT_NAME")});
    const int statusIdx = findColumnIndex(result, QStringList{QStringLiteral("STATUS"), QStringLiteral("state"), QStringLiteral("LOCK_STATE")});
    const int blockerIdx = findColumnIndex(result, QStringList{QStringLiteral("BLOCK"), QStringLiteral("waiter"), QStringLiteral("BLOCKER")});
    const int waitIdx = findColumnIndex(result, QStringList{QStringLiteral("REQUEST"), QStringLiteral("rowidlk"), QStringLiteral("ID2"), QStringLiteral("WAIT_INFO")});
    const int maxRows = std::min(int(result.rows.size()), kDefaultLegacyCnMaxRows);
    out.reserve(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const auto &row = result.rows.at(r);
        LegacyCnDbaLockEntry l;
        l.sessionId = sidIdx >= 0 ? stringCell(row, sidIdx) : stringCell(row, 0);
        l.lockType = typeIdx >= 0 ? stringCell(row, typeIdx) : QString{};
        l.lockMode = modeIdx >= 0 ? stringCell(row, modeIdx) : QString{};
        l.objectName = objIdx >= 0 ? stringCell(row, objIdx) : QString{};
        l.status = statusIdx >= 0 ? stringCell(row, statusIdx) : QString{};
        l.blocker = blockerIdx >= 0 ? stringCell(row, blockerIdx) : QString{};
        l.waitInfo = waitIdx >= 0 ? stringCell(row, waitIdx) : QString{};
        out.append(l);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. Maintenance, Archiving & Redacted Backup Wizard
// ---------------------------------------------------------------------------

QString buildLegacyCnDbaBackupCliPreview(DatabaseKind kind, const LegacyCnDbaBackupOptions &options) {
    ensureSupportedKind(kind);
    const QString h = sanitizeHost(options.host);
    const int p = options.port > 0 ? options.port : defaultPortForKind(kind);
    const QString u = sanitizeCliToken(options.user, trText(QStringLiteral("用户名")), QStringLiteral("dba"));
    const QString db = sanitizeCliToken(options.database, trText(QStringLiteral("数据库")), defaultDbNameForKind(kind));
    const QString target = sanitizeFilePath(options.targetPath, trText(QStringLiteral("备份路径")), QStringLiteral("/backup/db_backup"));
    const QString extra = redactLegacyCnDbaSecrets(options.extraArgs.trimmed());
    QString out;
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar: {
        QString cmd = QStringLiteral("exp %1/<PASSWORD>@%2:%3/%4 file=%5").arg(u, h).arg(p).arg(db, target);
        if (options.schemaOnly) cmd += QStringLiteral(" rows=n");
        if (!options.schema.trimmed().isEmpty())
            cmd += QStringLiteral(" owner=%1").arg(sanitizeCliToken(options.schema, trText(QStringLiteral("Schema"))));
        if (!extra.isEmpty()) cmd += QLatin1Char(' ') + extra;
        out = trText(QStringLiteral("# 神通 Oscar 备份与检查点向导（密码已脱敏）\nosql -h %1 -p %2 -U %3 -d %4 -W -c \"CHECKPOINT;\"\n%5")).arg(h).arg(p).arg(u, db, cmd);
        break;
    }
    case LegacyCnDbaEngineFamily::SunDb: {
        const QString mode = options.online ? QStringLiteral("ARCHIVELOG") : QStringLiteral("FULL");
        out = trText(QStringLiteral("-- 科蓝 SunDB 归档与备份 SQL 预览（密码已脱敏）\nALTER DATABASE %1;\nBACKUP DATABASE TO %2%3;\n# 如需命令行校验：\n# gsql %4@%5:%6/%7 --prompt"))
            .arg(mode, quoteLegacyCnDbaStringLiteral(target), options.compress ? QStringLiteral(" COMPRESS") : QString{}, u, h).arg(p).arg(db);
        break;
    }
    case LegacyCnDbaEngineFamily::XuguDb: {
        const QString sql = QStringLiteral("BACKUP DATABASE %1 TO %2;").arg(quoteLegacyCnDbaIdentifier(db, kind, trText(QStringLiteral("数据库"))), quoteLegacyCnDbaStringLiteral(target));
        QString cli = QStringLiteral("exp -h %1 -p %2 -u %3 -P <PASSWORD> -d %4 -f %5").arg(h).arg(p).arg(u, db, target);
        if (options.schemaOnly) cli += QStringLiteral(" --schema-only");
        if (!extra.isEmpty()) cli += QLatin1Char(' ') + extra;
        out = trText(QStringLiteral("-- 虚谷 XuguDB 备份与导出向导（密码已脱敏）\n%1\n# CLI 逻辑导出：\n%2")).arg(sql, cli);
        break;
    }
    case LegacyCnDbaEngineFamily::Informix: {
        QString expCmd = QStringLiteral("dbexport %1 -o %2").arg(db, target);
        if (options.schemaOnly) expCmd += QStringLiteral(" -ss");
        out = trText(QStringLiteral("# IBM Informix 备份、检查点与导出向导\nonmode -c                  # 强制触发检查点\nontape -s -L 0             # 零级全量备份（ontape）\nonbar -b -L 0              # 零级全量备份（onbar）\n%1%2")).arg(expCmd, extra.isEmpty() ? QString{} : (QLatin1Char(' ') + extra));
        break;
    }
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb: {
        const QString tbl = options.table.trimmed().isEmpty() ? QStringLiteral("`%1`.`sample_table`").arg(db) : quoteLegacyCnDbaQualifiedTable(options.table, kind);
        out = trText(QStringLiteral("# Transwarp 星环 %1 连接与脱敏导出向导\nbeeline -u \"jdbc:hive2://%2:%3/%4\" -n %5 -p <PASSWORD> -e \"SHOW TABLES;\"\n-- 导出表数据到 HDFS 目录：\nINSERT OVERWRITE DIRECTORY %6 SELECT * FROM %7;")).arg(legacyCnDbaEngineLabel(kind), h).arg(p).arg(db, u, quoteLegacyCnDbaStringLiteral(target), tbl);
        if (!extra.isEmpty()) out += trText(QStringLiteral("\n# 附加参数: %1")).arg(extra);
        break;
    }
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return redactLegacyCnDbaSecrets(out);
}

QString buildLegacyCnDbaRestoreCliPreview(DatabaseKind kind, const LegacyCnDbaBackupOptions &options) {
    ensureSupportedKind(kind);
    const QString h = sanitizeHost(options.host);
    const int p = options.port > 0 ? options.port : defaultPortForKind(kind);
    const QString u = sanitizeCliToken(options.user, trText(QStringLiteral("用户名")), QStringLiteral("dba"));
    const QString db = sanitizeCliToken(options.database, trText(QStringLiteral("数据库")), defaultDbNameForKind(kind));
    const QString target = sanitizeFilePath(options.targetPath, trText(QStringLiteral("恢复源路径")), QStringLiteral("/backup/db_backup"));
    const QString extra = redactLegacyCnDbaSecrets(options.extraArgs.trimmed());
    QString out;
    switch (legacyCnDbaEngineFamily(kind)) {
    case LegacyCnDbaEngineFamily::Oscar:
        out = trText(QStringLiteral("# 神通 Oscar 逻辑导入恢复向导（密码已脱敏）\nimp %1/<PASSWORD>@%2:%3/%4 file=%5%6")).arg(u, h).arg(p).arg(db, target, extra.isEmpty() ? QString{} : (QLatin1Char(' ') + extra));
        break;
    case LegacyCnDbaEngineFamily::SunDb:
        out = trText(QStringLiteral("-- 科蓝 SunDB 恢复预览（请先确认停库与归档日志完整）\nRESTORE DATABASE FROM %1;\nRECOVER DATABASE;")).arg(quoteLegacyCnDbaStringLiteral(target));
        break;
    case LegacyCnDbaEngineFamily::XuguDb:
        out = trText(QStringLiteral("-- 虚谷 XuguDB 恢复向导（请先在测试环境校验备份集）\nRESTORE DATABASE %1 FROM %2;")).arg(quoteLegacyCnDbaIdentifier(db, kind, trText(QStringLiteral("数据库"))), quoteLegacyCnDbaStringLiteral(target));
        break;
    case LegacyCnDbaEngineFamily::Informix:
        out = trText(QStringLiteral("# IBM Informix 恢复与导入向导\nontape -r                  # 交互式物理恢复\nonbar -r                   # 基于存储管理器恢复\ndbimport %1 -i %2")).arg(db, target);
        break;
    case LegacyCnDbaEngineFamily::Inceptor:
    case LegacyCnDbaEngineFamily::ArgoDb: {
        const QString tbl = options.table.trimmed().isEmpty() ? QStringLiteral("`%1`.`sample_table`").arg(db) : quoteLegacyCnDbaQualifiedTable(options.table, kind);
        out = trText(QStringLiteral("# Transwarp 星环 %1 数据装载向导（密码已脱敏）\nbeeline -u \"jdbc:hive2://%2:%3/%4\" -n %5 -p <PASSWORD> -e \"LOAD DATA INPATH %6 INTO TABLE %7;\"")).arg(legacyCnDbaEngineLabel(kind), h).arg(p).arg(db, u, quoteLegacyCnDbaStringLiteral(target), tbl);
        break;
    }
    case LegacyCnDbaEngineFamily::Unknown: break;
    }
    return redactLegacyCnDbaSecrets(out);
}

QString buildLegacyCnDbaMaintenanceSql(DatabaseKind kind, const QString &action, const QString &target) {
    ensureSupportedKind(kind);
    const QString act = action.trimmed().toLower();
    if (act == QLatin1String("checkpoint")) {
        switch (legacyCnDbaEngineFamily(kind)) {
        case LegacyCnDbaEngineFamily::Oscar:
        case LegacyCnDbaEngineFamily::SunDb:
        case LegacyCnDbaEngineFamily::XuguDb: return QStringLiteral("CHECKPOINT;");
        case LegacyCnDbaEngineFamily::Informix: return QStringLiteral("# onmode -c   (Informix checkpoint CLI)");
        case LegacyCnDbaEngineFamily::Inceptor:
        case LegacyCnDbaEngineFamily::ArgoDb: return QStringLiteral("SHOW COMPACTIONS;");
        case LegacyCnDbaEngineFamily::Unknown: break;
        }
    }
    if (act == QLatin1String("show_logs")) {
        switch (legacyCnDbaEngineFamily(kind)) {
        case LegacyCnDbaEngineFamily::Informix: return QStringLiteral("SELECT FIRST 50 uniqid, number, flags, size, used FROM sysmaster:syslogs ORDER BY number;");
        case LegacyCnDbaEngineFamily::Oscar:
        case LegacyCnDbaEngineFamily::SunDb: return QStringLiteral("SELECT NAME, OPEN_MODE, LOG_MODE FROM V$DATABASE;");
        case LegacyCnDbaEngineFamily::XuguDb: return QStringLiteral("SELECT * FROM SYS_DATABASES;");
        case LegacyCnDbaEngineFamily::Inceptor:
        case LegacyCnDbaEngineFamily::ArgoDb: return QStringLiteral("SHOW TRANSACTIONS;");
        case LegacyCnDbaEngineFamily::Unknown: break;
        }
    }
    if (act == QLatin1String("archive")) {
        switch (legacyCnDbaEngineFamily(kind)) {
        case LegacyCnDbaEngineFamily::Oscar:
        case LegacyCnDbaEngineFamily::SunDb: return QStringLiteral("ALTER SYSTEM SWITCH LOGFILE;");
        case LegacyCnDbaEngineFamily::XuguDb: return QStringLiteral("ARCHIVE LOG;");
        case LegacyCnDbaEngineFamily::Informix: return QStringLiteral("# ontape -a   (Informix logical log backup CLI)");
        case LegacyCnDbaEngineFamily::Inceptor:
        case LegacyCnDbaEngineFamily::ArgoDb: {
            const QString tbl = target.trimmed().isEmpty() ? QStringLiteral("`default`.`target_table`") : quoteLegacyCnDbaQualifiedTable(target, kind);
            return QStringLiteral("ALTER TABLE %1 COMPACT 'major';").arg(tbl);
        }
        case LegacyCnDbaEngineFamily::Unknown: break;
        }
    }
    throw std::runtime_error(trText(QStringLiteral("不支持的维护动作：%1")).arg(action).toStdString());
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult executeLegacyCnDbaSql(const ConnectionProfile &profile, const QString &sql,
                                  const Cancellation &cancel, QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<LegacyCnDbaInstanceInfo> fetchLegacyCnDbaInstanceInfo(const ConnectionProfile &profile,
                                                              const Cancellation &cancel, QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildLegacyCnDbaInstanceInfoSql(profile.driver), cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaInstanceInfo>{} : parseLegacyCnDbaInstanceInfo(res);
}

QVector<LegacyCnDbaTopologyEntry> fetchLegacyCnDbaTopology(const ConnectionProfile &profile, const QString &sql,
                                                           const QString &categoryTag, const Cancellation &cancel, QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaTopologyEntry>{} : parseLegacyCnDbaTopology(res, categoryTag);
}

QVector<LegacyCnDbaStorageUsageEntry> fetchLegacyCnDbaStorageUsage(const ConnectionProfile &profile, const QString &filter,
                                                                   int limit, const Cancellation &cancel, QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildLegacyCnDbaStorageUsageSql(profile.driver, filter, limit), cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaStorageUsageEntry>{} : parseLegacyCnDbaStorageUsage(res);
}

QVector<LegacyCnDbaPartitionEntry> fetchLegacyCnDbaPartitions(const ConnectionProfile &profile, const QString &tablePath,
                                                              const Cancellation &cancel, QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildLegacyCnDbaPartitionsSql(profile.driver, tablePath), cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaPartitionEntry>{} : parseLegacyCnDbaPartitions(res);
}

QVector<LegacyCnDbaCompactionEntry> fetchLegacyCnDbaCompactions(const ConnectionProfile &profile,
                                                                const Cancellation &cancel, QString *errorOut) {
    if (!isLegacyCnDbaTranswarp(profile.driver)) {
        if (errorOut) *errorOut = trText(QStringLiteral("%1 不支持 SHOW COMPACTIONS")).arg(legacyCnDbaEngineLabel(profile.driver));
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, QStringLiteral("SHOW COMPACTIONS;"), cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaCompactionEntry>{} : parseLegacyCnDbaCompactions(res);
}

QVector<LegacyCnDbaSessionEntry> fetchLegacyCnDbaSessions(const ConnectionProfile &profile, const QString &userFilter,
                                                          int limit, const Cancellation &cancel, QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildLegacyCnDbaSessionsSql(profile.driver, userFilter, limit), cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaSessionEntry>{} : parseLegacyCnDbaSessions(res);
}

QVector<LegacyCnDbaLockEntry> fetchLegacyCnDbaLocks(const ConnectionProfile &profile, int limit,
                                                    const Cancellation &cancel, QString *errorOut) {
    const QueryResult res = runBoundedQuery(profile, buildLegacyCnDbaLockWaitsSql(profile.driver, limit), cancel, defaultLegacyCnLimits(), errorOut);
    return (!res.error.isEmpty() || res.cancelled) ? QVector<LegacyCnDbaLockEntry>{} : parseLegacyCnDbaLocks(res);
}

} // namespace quesail
