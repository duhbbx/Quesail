// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dameng_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>

#include <memory>
#include <stdexcept>

namespace quesail {
namespace {

constexpr QueryLimits kDamengDbaLimits{200, 4 * 1024 * 1024, 32768};

QString validateIdentifier(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (int(trimmed.size()) > 128) {
        throw std::runtime_error(trText(QStringLiteral("%1长度不能超过 128 个字符")).arg(label).toStdString());
    }
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$#]*$"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(trText(QStringLiteral("%1包含非法字符：%2")).arg(label, trimmed).toStdString());
    }
    return trimmed;
}

QString quoteIdent(const QString &ident) {
    QString escaped = ident;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(escaped);
}

QString validateSafeText(const QString &raw, const QString &label, bool allowEmpty = false) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        if (allowEmpty)
            return {};
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    for (int i = 0; i < int(trimmed.size()); ++i) {
        const ushort ch = trimmed.at(i).unicode();
        if (ch == 0 || ch == '\r' || ch == '\n' || ch == ';') {
            throw std::runtime_error(trText(QStringLiteral("%1包含不安全字符")).arg(label).toStdString());
        }
    }
    return trimmed;
}

QString escapeSqlStringLiteral(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

QString formatLimitValue(int value) {
    return value <= 0 ? QStringLiteral("UNLIMITED") : QString::number(value);
}

void validatePolicyBounds(const DamengProfilePolicy &policy) {
    if (policy.failedLoginAttempts < 0 || policy.failedLoginAttempts > 1000) {
        throw std::runtime_error(trText(QStringLiteral("登录失败次数阈值必须在 0 到 1000 之间")).toStdString());
    }
    if (policy.passwordLifeTime < 0 || policy.passwordLifeTime > 3650) {
        throw std::runtime_error(trText(QStringLiteral("口令有效期必须在 0 到 3650 天之间")).toStdString());
    }
    if (policy.passwordReuseTime < 0 || policy.passwordReuseTime > 3650) {
        throw std::runtime_error(trText(QStringLiteral("口令复用间隔必须在 0 到 3650 天之间")).toStdString());
    }
    if (policy.passwordLockTime < 0 || policy.passwordLockTime > 3650) {
        throw std::runtime_error(trText(QStringLiteral("账户锁定时间必须在 0 到 3650 分钟之间")).toStdString());
    }
    if (policy.sessionPerUser < 0 || policy.sessionPerUser > 100000) {
        throw std::runtime_error(trText(QStringLiteral("单用户最大会话数必须在 0 到 100000 之间")).toStdString());
    }
}

QString buildLimitClauses(const DamengProfilePolicy &policy) {
    validatePolicyBounds(policy);
    return QStringLiteral(
               "    FAILED_LOGIN_ATTEMPTS %1,\n"
               "    PASSWORD_LIFE_TIME %2,\n"
               "    PASSWORD_REUSE_TIME %3,\n"
               "    PASSWORD_LOCK_TIME %4,\n"
               "    SESSION_PER_USER %5")
        .arg(formatLimitValue(policy.failedLoginAttempts),
             formatLimitValue(policy.passwordLifeTime),
             formatLimitValue(policy.passwordReuseTime),
             formatLimitValue(policy.passwordLockTime),
             formatLimitValue(policy.sessionPerUser));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates, int fallbackIndex) {
    for (int c = 0; c < int(result.columns.size()); ++c) {
        const QString col = result.columns.at(c).trimmed().toUpper();
        for (int k = 0; k < int(candidates.size()); ++k) {
            if (col == candidates.at(k))
                return c;
        }
    }
    return fallbackIndex;
}

QString cellString(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return 0;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 direct = v.toLongLong(&ok);
    if (ok)
        return direct;
    const QString text = v.toString().trimmed();
    if (text.isEmpty() || text.compare(QStringLiteral("UNLIMITED"), Qt::CaseInsensitive) == 0 ||
        text.compare(QStringLiteral("DEFAULT"), Qt::CaseInsensitive) == 0) {
        return 0;
    }
    const qint64 parsed = text.toLongLong(&ok);
    return ok ? parsed : 0;
}

void checkCancelled(const Cancellation &cancel) {
    if (cancel && cancel->load()) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
}

QString quoteCliValue(const QString &value) {
    QString escaped = value;
    bool needsQuote = false;
    for (int i = 0; i < int(escaped.size()); ++i) {
        const QChar ch = escaped.at(i);
        if (ch.isSpace() || ch == QLatin1Char('"') || ch == QLatin1Char('\'') ||
            ch == QLatin1Char('&') || ch == QLatin1Char('|') || ch == QLatin1Char('$') ||
            ch == QLatin1Char('(') || ch == QLatin1Char(')')) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return escaped;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QStringLiteral("\"%1\"").arg(escaped);
}

QString validateCommaList(const QString &raw, const QString &label) {
    const QString trimmed = validateSafeText(raw, label, true);
    if (trimmed.isEmpty())
        return {};
    const QStringList parts = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList cleaned;
    cleaned.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString item = parts.at(i).trimmed();
        if (!item.isEmpty()) {
            cleaned.append(item);
        }
    }
    return cleaned.join(QLatin1Char(','));
}

QString buildLogicalCommand(const QString &tool, const DamengLogicalExportOptions &opt) {
    const QString host = validateSafeText(opt.host.isEmpty() ? QStringLiteral("127.0.0.1") : opt.host,
                                          trText(QStringLiteral("主机地址")));
    if (opt.port <= 0 || opt.port > 65535) {
        throw std::runtime_error(trText(QStringLiteral("端口必须在 1 到 65535 之间")).toStdString());
    }
    const QString user = validateIdentifier(opt.user, trText(QStringLiteral("用户名")));
    const QString dumpFile = validateSafeText(opt.dumpFile, trText(QStringLiteral("导出文件名")));
    const QString directory = validateSafeText(opt.directory, trText(QStringLiteral("目录路径")), true);
    const QString logFile = validateSafeText(opt.logFile, trText(QStringLiteral("日志文件名")), true);
    const QString schemas = validateCommaList(opt.schemas, trText(QStringLiteral("模式列表")));
    const QString tables = validateCommaList(opt.tables, trText(QStringLiteral("表列表")));
    if (opt.parallel && (opt.parallelThreads < 1 || opt.parallelThreads > 64)) {
        throw std::runtime_error(trText(QStringLiteral("并行线程数必须在 1 到 64 之间")).toStdString());
    }

    // Never embed a raw password in generated CLI commands.
    QStringList args;
    args.append(tool);
    args.append(QStringLiteral("USERID=%1/\"<PASSWORD>\"@%2:%3").arg(user, host).arg(opt.port));
    if (!directory.isEmpty())
        args.append(QStringLiteral("DIRECTORY=%1").arg(quoteCliValue(directory)));
    args.append(QStringLiteral("FILE=%1").arg(quoteCliValue(dumpFile)));
    if (!logFile.isEmpty())
        args.append(QStringLiteral("LOG=%1").arg(quoteCliValue(logFile)));
    if (!schemas.isEmpty())
        args.append(QStringLiteral("SCHEMAS=(%1)").arg(schemas));
    if (!tables.isEmpty())
        args.append(QStringLiteral("TABLES=(%1)").arg(tables));
    if (!opt.withData)
        args.append(QStringLiteral("ROWS=N"));
    if (opt.parallel)
        args.append(QStringLiteral("PARALLEL=%1").arg(opt.parallelThreads));
    return args.join(QLatin1Char(' '));
}

QueryResult runBoundedQuery(const ConnectionProfile &profile,
                            const QString &sql,
                            const Cancellation &cancel) {
    const Cancellation token = cancel ? cancel : cancellation();
    checkCancelled(token);
    std::unique_ptr<Database> db = connectDatabase(profile);
    if (!db) {
        throw std::runtime_error(trText(QStringLiteral("无法建立达梦数据库连接")).toStdString());
    }
    QueryResult res = db->execute(sql, kDamengDbaLimits, token);
    if (res.cancelled) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
    if (!res.error.isEmpty()) {
        throw std::runtime_error(res.error.toStdString());
    }
    return res;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Three-Way Privilege Separation & Security Policies
// ---------------------------------------------------------------------------

QString damengSecurityRoleLabel(DamengSecurityRole role) {
    switch (role) {
    case DamengSecurityRole::SysDba:
        return trText(QStringLiteral("SYSDBA（系统管理员）"));
    case DamengSecurityRole::SysSso:
        return trText(QStringLiteral("SYSSSO（安全管理员）"));
    case DamengSecurityRole::SysAuditor:
        return trText(QStringLiteral("SYSAUDITOR（审计管理员）"));
    case DamengSecurityRole::NormalUser:
        return trText(QStringLiteral("普通用户"));
    case DamengSecurityRole::Unknown:
        break;
    }
    return trText(QStringLiteral("未知角色"));
}

DamengSecurityRole classifyDamengSecurityRole(const QString &username, const QStringList &grantedRoles) {
    const QString upperUser = username.trimmed().toUpper();
    if (upperUser == QLatin1String("SYSDBA"))
        return DamengSecurityRole::SysDba;
    if (upperUser == QLatin1String("SYSSSO"))
        return DamengSecurityRole::SysSso;
    if (upperUser == QLatin1String("SYSAUDITOR"))
        return DamengSecurityRole::SysAuditor;

    bool hasDba = false;
    bool hasSso = false;
    bool hasAuditor = false;
    for (int i = 0; i < int(grantedRoles.size()); ++i) {
        const QString role = grantedRoles.at(i).trimmed().toUpper();
        if (role == QLatin1String("DBA") || role == QLatin1String("SYSDBA"))
            hasDba = true;
        else if (role == QLatin1String("SSO") || role == QLatin1String("SYSSSO"))
            hasSso = true;
        else if (role == QLatin1String("AUDITOR") || role == QLatin1String("SYSAUDITOR"))
            hasAuditor = true;
    }
    if (hasSso)
        return DamengSecurityRole::SysSso;
    if (hasAuditor)
        return DamengSecurityRole::SysAuditor;
    if (hasDba)
        return DamengSecurityRole::SysDba;
    if (upperUser.isEmpty() && grantedRoles.isEmpty())
        return DamengSecurityRole::Unknown;
    return DamengSecurityRole::NormalUser;
}

QString buildDamengSessionRolesSql() {
    return QStringLiteral("SELECT ROLE FROM SESSION_ROLES ORDER BY ROLE");
}

QString buildDamengUsersSecuritySql() {
    return QStringLiteral(
        "SELECT U.USERNAME, U.ACCOUNT_STATUS, U.DEFAULT_TABLESPACE, U.PROFILE,\n"
        "       COALESCE(LISTAGG(R.GRANTED_ROLE, ', ') WITHIN GROUP (ORDER BY R.GRANTED_ROLE), '') AS ROLES_SUMMARY,\n"
        "       COALESCE(MAX(CASE WHEN P.RESOURCE_NAME = 'FAILED_LOGIN_ATTEMPTS' THEN P.LIMIT END), '0') AS FAILED_LOGIN_ATTEMPTS,\n"
        "       COALESCE(MAX(CASE WHEN P.RESOURCE_NAME = 'PASSWORD_LIFE_TIME' THEN P.LIMIT END), '0') AS PASSWORD_LIFE_TIME\n"
        "FROM DBA_USERS U\n"
        "LEFT JOIN DBA_ROLE_PRIVS R ON R.GRANTEE = U.USERNAME\n"
        "LEFT JOIN DBA_PROFILES P ON P.PROFILE = U.PROFILE\n"
        "GROUP BY U.USERNAME, U.ACCOUNT_STATUS, U.DEFAULT_TABLESPACE, U.PROFILE\n"
        "ORDER BY U.USERNAME");
}

QVector<DamengUserSecurityEntry> parseDamengUsersSecurity(const QueryResult &result) {
    QVector<DamengUserSecurityEntry> out;
    const int userCol = findColumnIndex(result, QStringList{QStringLiteral("USERNAME")}, 0);
    const int statusCol = findColumnIndex(result, QStringList{QStringLiteral("ACCOUNT_STATUS"), QStringLiteral("STATUS")}, 1);
    const int tsCol = findColumnIndex(result, QStringList{QStringLiteral("DEFAULT_TABLESPACE"), QStringLiteral("TABLESPACE")}, 2);
    const int profileCol = findColumnIndex(result, QStringList{QStringLiteral("PROFILE"), QStringLiteral("PROFILE_NAME")}, 3);
    const int rolesCol = findColumnIndex(result, QStringList{QStringLiteral("ROLES_SUMMARY"), QStringLiteral("ROLES")}, 4);
    const int failedCol = findColumnIndex(result, QStringList{QStringLiteral("FAILED_LOGIN_ATTEMPTS")}, 5);
    const int lifeCol = findColumnIndex(result, QStringList{QStringLiteral("PASSWORD_LIFE_TIME")}, 6);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengUserSecurityEntry entry;
        entry.username = cellString(row, userCol);
        entry.accountStatus = cellString(row, statusCol);
        entry.defaultTablespace = cellString(row, tsCol);
        entry.profileName = cellString(row, profileCol);
        entry.rolesSummary = cellString(row, rolesCol);
        entry.failedLoginAttempts = int(cellInt64(row, failedCol));
        entry.passwordLifeTime = int(cellInt64(row, lifeCol));
        if (!entry.username.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildDamengProfilesSql() {
    return QStringLiteral(
        "SELECT PROFILE, RESOURCE_NAME, RESOURCE_TYPE, LIMIT\n"
        "FROM DBA_PROFILES\n"
        "ORDER BY PROFILE, RESOURCE_NAME");
}

QString buildDamengCreateProfileSql(const DamengProfilePolicy &policy) {
    const QString name = validateIdentifier(policy.name, trText(QStringLiteral("安全策略名称")));
    return QStringLiteral("CREATE PROFILE %1 LIMIT\n%2")
        .arg(quoteIdent(name), buildLimitClauses(policy));
}

QString buildDamengAlterUserLimitSql(const QString &username, const DamengProfilePolicy &policy) {
    const QString user = validateIdentifier(username, trText(QStringLiteral("用户名")));
    return QStringLiteral("ALTER USER %1 LIMIT\n%2")
        .arg(quoteIdent(user), buildLimitClauses(policy));
}

// ---------------------------------------------------------------------------
// 2. DM8 Enterprise Objects (DB Links, Directories, External Tables)
// ---------------------------------------------------------------------------

QString buildDamengDbLinksSql(const QString &ownerSchema) {
    const QString schema = ownerSchema.trimmed();
    if (!schema.isEmpty()) {
        return QStringLiteral(
                   "SELECT OWNER, DB_LINK, USERNAME, HOST, CAST(CREATED AS VARCHAR(64)) AS CREATED\n"
                   "FROM DBA_DB_LINKS\n"
                   "WHERE OWNER = '%1'\n"
                   "ORDER BY OWNER, DB_LINK")
            .arg(escapeSqlStringLiteral(schema));
    }
    return QStringLiteral(
        "SELECT OWNER, DB_LINK, USERNAME, HOST, CAST(CREATED AS VARCHAR(64)) AS CREATED\n"
        "FROM DBA_DB_LINKS\n"
        "ORDER BY OWNER, DB_LINK");
}

QVector<DamengDbLinkEntry> parseDamengDbLinks(const QueryResult &result) {
    QVector<DamengDbLinkEntry> out;
    const int ownerCol = findColumnIndex(result, QStringList{QStringLiteral("OWNER")}, 0);
    const int nameCol = findColumnIndex(result, QStringList{QStringLiteral("DB_LINK"), QStringLiteral("NAME")}, 1);
    const int userCol = findColumnIndex(result, QStringList{QStringLiteral("USERNAME")}, 2);
    const int hostCol = findColumnIndex(result, QStringList{QStringLiteral("HOST")}, 3);
    const int createdCol = findColumnIndex(result, QStringList{QStringLiteral("CREATED")}, 4);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengDbLinkEntry entry;
        entry.owner = cellString(row, ownerCol);
        entry.name = cellString(row, nameCol);
        entry.username = cellString(row, userCol);
        entry.host = cellString(row, hostCol);
        entry.created = cellString(row, createdCol);
        if (!entry.name.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildDamengCreateDbLinkSql(const QString &name,
                                   const QString &username,
                                   const QString &host,
                                   bool isPublic) {
    const QString linkName = validateIdentifier(name, trText(QStringLiteral("DB Link 名称")));
    const QString remoteUser = validateIdentifier(username, trText(QStringLiteral("远端用户名")));
    const QString remoteHost = validateSafeText(host, trText(QStringLiteral("远端连接串")));
    // Security rule: never embed raw passwords in generated DDL.
    return trText(QStringLiteral(
               "/* 请在执行前将 <PASSWORD> 替换为远端用户密码 */\n"
               "CREATE %1LINK %2 CONNECT 'DAMENG' WITH %3 IDENTIFIED BY '<PASSWORD>' USING '%4'"))
        .arg(isPublic ? QStringLiteral("PUBLIC ") : QString(),
             quoteIdent(linkName),
             quoteIdent(remoteUser),
             escapeSqlStringLiteral(remoteHost));
}

QString buildDamengDropDbLinkSql(const QString &name, bool isPublic) {
    const QString linkName = validateIdentifier(name, trText(QStringLiteral("DB Link 名称")));
    return QStringLiteral("DROP %1LINK %2")
        .arg(isPublic ? QStringLiteral("PUBLIC ") : QString(), quoteIdent(linkName));
}

QString buildDamengDirectoriesSql() {
    return QStringLiteral(
        "SELECT OWNER, DIRECTORY_NAME, DIRECTORY_PATH\n"
        "FROM DBA_DIRECTORIES\n"
        "ORDER BY OWNER, DIRECTORY_NAME");
}

QVector<DamengDirectoryEntry> parseDamengDirectories(const QueryResult &result) {
    QVector<DamengDirectoryEntry> out;
    const int ownerCol = findColumnIndex(result, QStringList{QStringLiteral("OWNER")}, 0);
    const int nameCol = findColumnIndex(result, QStringList{QStringLiteral("DIRECTORY_NAME"), QStringLiteral("NAME")}, 1);
    const int pathCol = findColumnIndex(result, QStringList{QStringLiteral("DIRECTORY_PATH"), QStringLiteral("PATH")}, 2);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengDirectoryEntry entry;
        entry.owner = cellString(row, ownerCol);
        entry.name = cellString(row, nameCol);
        entry.path = cellString(row, pathCol);
        if (!entry.name.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildDamengCreateDirectorySql(const QString &name, const QString &osPath) {
    const QString dirName = validateIdentifier(name, trText(QStringLiteral("目录对象名称")));
    const QString path = validateSafeText(osPath, trText(QStringLiteral("服务器路径")));
    return QStringLiteral("CREATE OR REPLACE DIRECTORY %1 AS '%2'")
        .arg(quoteIdent(dirName), escapeSqlStringLiteral(path));
}

QString buildDamengDropDirectorySql(const QString &name) {
    const QString dirName = validateIdentifier(name, trText(QStringLiteral("目录对象名称")));
    return QStringLiteral("DROP DIRECTORY %1").arg(quoteIdent(dirName));
}

QString buildDamengExternalTablesSql(const QString &ownerSchema) {
    const QString schema = ownerSchema.trimmed();
    if (!schema.isEmpty()) {
        return QStringLiteral(
                   "SELECT OWNER, TABLE_NAME, TYPE_NAME, LOCATION, DEFAULT_DIRECTORY_NAME\n"
                   "FROM DBA_EXTERNAL_TABLES\n"
                   "WHERE OWNER = '%1'\n"
                   "ORDER BY OWNER, TABLE_NAME")
            .arg(escapeSqlStringLiteral(schema));
    }
    return QStringLiteral(
        "SELECT OWNER, TABLE_NAME, TYPE_NAME, LOCATION, DEFAULT_DIRECTORY_NAME\n"
        "FROM DBA_EXTERNAL_TABLES\n"
        "ORDER BY OWNER, TABLE_NAME");
}

QVector<DamengExternalTableEntry> parseDamengExternalTables(const QueryResult &result) {
    QVector<DamengExternalTableEntry> out;
    const int ownerCol = findColumnIndex(result, QStringList{QStringLiteral("OWNER")}, 0);
    const int tableCol = findColumnIndex(result, QStringList{QStringLiteral("TABLE_NAME")}, 1);
    const int typeCol = findColumnIndex(result, QStringList{QStringLiteral("TYPE_NAME")}, 2);
    const int locCol = findColumnIndex(result, QStringList{QStringLiteral("LOCATION")}, 3);
    const int dirCol = findColumnIndex(
        result, QStringList{QStringLiteral("DEFAULT_DIRECTORY_NAME"), QStringLiteral("DEFAULT_DIRECTORY")}, 4);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengExternalTableEntry entry;
        entry.owner = cellString(row, ownerCol);
        entry.tableName = cellString(row, tableCol);
        entry.typeName = cellString(row, typeCol);
        entry.location = cellString(row, locCol);
        entry.defaultDirectory = cellString(row, dirCol);
        if (!entry.tableName.isEmpty())
            out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Online Hot Backup & dexp/dimp Command Wizard
// ---------------------------------------------------------------------------

QString buildDamengArchiveModeSql() {
    return QStringLiteral("SELECT ARCH_MODE, STATUS$ FROM V$DATABASE");
}

QString buildDamengHotBackupSql(const DamengBackupOptions &opt) {
    const QString backupDir = validateSafeText(opt.backupSetDir, trText(QStringLiteral("备份集目录")));
    if (opt.compressLevel < 0 || opt.compressLevel > 9) {
        throw std::runtime_error(trText(QStringLiteral("压缩级别必须在 0 到 9 之间")).toStdString());
    }
    if (opt.parallel < 1 || opt.parallel > 64) {
        throw std::runtime_error(trText(QStringLiteral("并行度必须在 1 到 64 之间")).toStdString());
    }

    QString sql = opt.full
                      ? QStringLiteral("BACKUP DATABASE FULL")
                      : QStringLiteral("BACKUP DATABASE INCREMENTAL");
    if (!opt.full) {
        const QString baseDir = validateSafeText(opt.baseBackupSetDir, trText(QStringLiteral("基备份集目录")), true);
        if (!baseDir.isEmpty()) {
            sql += QStringLiteral(" BASE ON BACKUPSET '%1'").arg(escapeSqlStringLiteral(baseDir));
        }
    }
    sql += QStringLiteral(" BACKUPSET '%1'").arg(escapeSqlStringLiteral(backupDir));
    if (opt.compressLevel > 0) {
        sql += QStringLiteral(" COMPRESSED LEVEL %1").arg(opt.compressLevel);
    }
    sql += QStringLiteral(" PARALLEL %1").arg(opt.parallel);

    if (opt.withArchiveLog) {
        const QString archDir = backupDir + QStringLiteral("_arch");
        sql += QStringLiteral(";\nBACKUP ARCHIVE LOG ALL BACKUPSET '%1'").arg(escapeSqlStringLiteral(archDir));
    }
    if (opt.verifyCheck) {
        sql += QStringLiteral(";\nSELECT SF_BAKSET_CHECK('DISK', '%1')").arg(escapeSqlStringLiteral(backupDir));
    }
    return sql;
}

QString buildDamengDexpCommand(const DamengLogicalExportOptions &opt) {
    return buildLogicalCommand(QStringLiteral("dexp"), opt);
}

QString buildDamengDimpCommand(const DamengLogicalExportOptions &opt) {
    return buildLogicalCommand(QStringLiteral("dimp"), opt);
}

// ---------------------------------------------------------------------------
// 4. DMDataWatch Cluster, V$TRXWAIT Lock Chain & V$SQL_HISTORY
// ---------------------------------------------------------------------------

QString buildDamengClusterStatusSql() {
    return QStringLiteral(
        "SELECT I.INSTANCE_NAME, I.STATUS$, I.MODE$, I.HOST_NAME,\n"
        "       COALESCE(A.ARCH_STATUS, '') AS ARCH_STATUS,\n"
        "       COALESCE(CAST(R.FILE_LSN AS VARCHAR(64)), '') AS RLOG_LSN\n"
        "FROM V$INSTANCE I\n"
        "LEFT JOIN V$ARCH_STATUS A ON 1 = 1\n"
        "LEFT JOIN V$RLOG R ON 1 = 1");
}

QVector<DamengClusterNodeStatus> parseDamengClusterStatus(const QueryResult &result) {
    QVector<DamengClusterNodeStatus> out;
    const int instCol = findColumnIndex(result, QStringList{QStringLiteral("INSTANCE_NAME"), QStringLiteral("NAME")}, 0);
    const int statusCol = findColumnIndex(result, QStringList{QStringLiteral("STATUS$"), QStringLiteral("STATUS")}, 1);
    const int modeCol = findColumnIndex(result, QStringList{QStringLiteral("MODE$"), QStringLiteral("MODE")}, 2);
    const int hostCol = findColumnIndex(result, QStringList{QStringLiteral("HOST_NAME"), QStringLiteral("HOST")}, 3);
    const int archCol = findColumnIndex(result, QStringList{QStringLiteral("ARCH_STATUS")}, 4);
    const int lsnCol = findColumnIndex(result, QStringList{QStringLiteral("RLOG_LSN"), QStringLiteral("FILE_LSN")}, 5);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengClusterNodeStatus entry;
        entry.instanceName = cellString(row, instCol);
        entry.status = cellString(row, statusCol);
        entry.mode = cellString(row, modeCol);
        entry.hostName = cellString(row, hostCol);
        entry.archStatus = cellString(row, archCol);
        entry.rlogLsn = cellString(row, lsnCol);
        if (!entry.instanceName.isEmpty() || !entry.hostName.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildDamengTrxWaitSql() {
    return QStringLiteral(
        "SELECT CAST(W.ID AS VARCHAR(64)) AS WAITING_TRX_ID,\n"
        "       CAST(W.WAIT_FOR_ID AS VARCHAR(64)) AS BLOCKING_TRX_ID,\n"
        "       CAST(S1.SESS_ID AS VARCHAR(64)) AS WAITING_SESSION,\n"
        "       CAST(S2.SESS_ID AS VARCHAR(64)) AS BLOCKING_SESSION,\n"
        "       COALESCE(W.WAIT_TIME, 0) AS WAIT_TIME_MS,\n"
        "       COALESCE(S2.SQL_TEXT, S1.SQL_TEXT, '') AS SQL_TEXT\n"
        "FROM V$TRXWAIT W\n"
        "LEFT JOIN V$SESSIONS S1 ON S1.TRX_ID = W.ID\n"
        "LEFT JOIN V$SESSIONS S2 ON S2.TRX_ID = W.WAIT_FOR_ID\n"
        "ORDER BY W.WAIT_TIME DESC");
}

QVector<DamengTrxWaitEntry> parseDamengTrxWait(const QueryResult &result) {
    QVector<DamengTrxWaitEntry> out;
    const int waitTrxCol = findColumnIndex(result, QStringList{QStringLiteral("WAITING_TRX_ID"), QStringLiteral("ID")}, 0);
    const int blockTrxCol = findColumnIndex(result, QStringList{QStringLiteral("BLOCKING_TRX_ID"), QStringLiteral("WAIT_FOR_ID")}, 1);
    const int waitSessCol = findColumnIndex(result, QStringList{QStringLiteral("WAITING_SESSION")}, 2);
    const int blockSessCol = findColumnIndex(result, QStringList{QStringLiteral("BLOCKING_SESSION")}, 3);
    const int waitMsCol = findColumnIndex(result, QStringList{QStringLiteral("WAIT_TIME_MS"), QStringLiteral("WAIT_TIME")}, 4);
    const int sqlCol = findColumnIndex(result, QStringList{QStringLiteral("SQL_TEXT")}, 5);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengTrxWaitEntry entry;
        entry.waitingTrxId = cellString(row, waitTrxCol);
        entry.blockingTrxId = cellString(row, blockTrxCol);
        entry.waitingSession = cellString(row, waitSessCol);
        entry.blockingSession = cellString(row, blockSessCol);
        entry.waitTimeMs = cellInt64(row, waitMsCol);
        entry.sqlText = cellString(row, sqlCol);
        if (!entry.waitingTrxId.isEmpty() || !entry.blockingTrxId.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildDamengSqlHistorySql(int limit, qint64 minTimeMs) {
    const int safeLimit = qBound(1, limit, 500);
    const qint64 safeMinMs = qMax<qint64>(0, minTimeMs);
    return QStringLiteral(
               "SELECT TOP %1 CAST(SESS_ID AS VARCHAR(64)) AS SESS_ID,\n"
               "       SQL_TEXT,\n"
               "       EXEC_TIME,\n"
               "       LOGIC_READ_CNT,\n"
               "       CAST(START_TIME AS VARCHAR(64)) AS START_TIME\n"
               "FROM V$SQL_HISTORY\n"
               "WHERE EXEC_TIME >= %2\n"
               "ORDER BY EXEC_TIME DESC")
        .arg(safeLimit)
        .arg(safeMinMs);
}

QVector<DamengSlowSqlEntry> parseDamengSqlHistory(const QueryResult &result) {
    QVector<DamengSlowSqlEntry> out;
    const int sessCol = findColumnIndex(result, QStringList{QStringLiteral("SESS_ID"), QStringLiteral("SESSION_ID")}, 0);
    const int sqlCol = findColumnIndex(result, QStringList{QStringLiteral("SQL_TEXT")}, 1);
    const int timeCol = findColumnIndex(result, QStringList{QStringLiteral("EXEC_TIME"), QStringLiteral("EXEC_TIME_MS")}, 2);
    const int readsCol = findColumnIndex(result, QStringList{QStringLiteral("LOGIC_READ_CNT"), QStringLiteral("LOGICAL_READS")}, 3);
    const int startCol = findColumnIndex(result, QStringList{QStringLiteral("START_TIME")}, 4);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengSlowSqlEntry entry;
        entry.sessionId = cellString(row, sessCol);
        entry.sqlText = cellString(row, sqlCol);
        entry.execTimeMs = cellInt64(row, timeCol);
        entry.logicalReads = cellInt64(row, readsCol);
        entry.startTime = cellString(row, startCol);
        if (!entry.sqlText.isEmpty() || !entry.sessionId.isEmpty())
            out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 5. Bounded live fetch & execution helpers
// ---------------------------------------------------------------------------

DamengServerStatus fetchDamengServerStatus(const ConnectionProfile &profile,
                                           const Cancellation &cancel) {
    const Cancellation token = cancel ? cancel : cancellation();
    checkCancelled(token);
    std::unique_ptr<Database> db = connectDatabase(profile);
    if (!db) {
        throw std::runtime_error(trText(QStringLiteral("无法建立达梦数据库连接")).toStdString());
    }

    DamengServerStatus status;
    const QueryResult rolesRes = db->execute(buildDamengSessionRolesSql(), kDamengDbaLimits, token);
    if (rolesRes.cancelled) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
    if (rolesRes.error.isEmpty()) {
        for (int i = 0; i < int(rolesRes.rows.size()); ++i) {
            const QString roleName = cellString(rolesRes.rows.at(i), 0);
            if (!roleName.isEmpty())
                status.sessionRoles.append(roleName);
        }
    }
    status.role = classifyDamengSecurityRole(profile.user, status.sessionRoles);

    checkCancelled(token);
    const QueryResult archRes = db->execute(buildDamengArchiveModeSql(), kDamengDbaLimits, token);
    if (archRes.cancelled) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
    if (archRes.error.isEmpty() && !archRes.rows.isEmpty()) {
        const auto &row = archRes.rows.at(0);
        const int archCol = findColumnIndex(archRes, QStringList{QStringLiteral("ARCH_MODE")}, 0);
        const int statusCol = findColumnIndex(archRes, QStringList{QStringLiteral("STATUS$"), QStringLiteral("STATUS")}, 1);
        status.archiveMode = cellString(row, archCol);
        status.databaseStatus = cellString(row, statusCol);
    }
    return status;
}

QVector<DamengUserSecurityEntry> fetchDamengUsersSecurity(const ConnectionProfile &profile,
                                                          const Cancellation &cancel) {
    return parseDamengUsersSecurity(runBoundedQuery(profile, buildDamengUsersSecuritySql(), cancel));
}

QVector<DamengDbLinkEntry> fetchDamengDbLinks(const ConnectionProfile &profile,
                                              const QString &ownerSchema,
                                              const Cancellation &cancel) {
    return parseDamengDbLinks(runBoundedQuery(profile, buildDamengDbLinksSql(ownerSchema), cancel));
}

QVector<DamengDirectoryEntry> fetchDamengDirectories(const ConnectionProfile &profile,
                                                     const Cancellation &cancel) {
    return parseDamengDirectories(runBoundedQuery(profile, buildDamengDirectoriesSql(), cancel));
}

QVector<DamengExternalTableEntry> fetchDamengExternalTables(const ConnectionProfile &profile,
                                                            const QString &ownerSchema,
                                                            const Cancellation &cancel) {
    return parseDamengExternalTables(runBoundedQuery(profile, buildDamengExternalTablesSql(ownerSchema), cancel));
}

QVector<DamengClusterNodeStatus> fetchDamengClusterStatus(const ConnectionProfile &profile,
                                                          const Cancellation &cancel) {
    return parseDamengClusterStatus(runBoundedQuery(profile, buildDamengClusterStatusSql(), cancel));
}

QVector<DamengTrxWaitEntry> fetchDamengTrxWaits(const ConnectionProfile &profile,
                                                const Cancellation &cancel) {
    return parseDamengTrxWait(runBoundedQuery(profile, buildDamengTrxWaitSql(), cancel));
}

QVector<DamengSlowSqlEntry> fetchDamengSqlHistory(const ConnectionProfile &profile,
                                                  int limit,
                                                  qint64 minTimeMs,
                                                  const Cancellation &cancel) {
    return parseDamengSqlHistory(runBoundedQuery(profile, buildDamengSqlHistorySql(limit, minTimeMs), cancel));
}

QueryResult executeDamengDbaSql(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("待执行的 SQL 不能为空")).toStdString());
    }
    return runBoundedQuery(profile, trimmed, cancel);
}

} // namespace quesail
