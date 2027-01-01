#include "quesail/migration_assessment.hpp"
#include "migration_assessment_internal.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/er_model.hpp"
#include "quesail/database.hpp"
#include "quesail/table_design.hpp"
#include "quesail/tablespaces.hpp"

#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QLatin1Char>
#include <QRegularExpression>
#include <QSet>
#include <QStorageInfo>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

using K = DatabaseKind;

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

bool isSqliteFamily(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool isPostgresFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
           usesPostgresCatalogDdl(kind) || kind == K::Doltgres;
}

bool isOracleFamily(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == K::YashanDb;
}

bool isOracleOrDameng(DatabaseKind kind) {
    return isOracleFamily(kind) || kind == K::Dameng;
}

ConnectionProfile scopedProfile(const ConnectionProfile &profile, const QString &schema) {
    ConnectionProfile scoped = profile;
    scoped.advanced.initialSql.clear();
    if ((isMySqlFamily(scoped.driver) || isAnalyticalMySql(scoped.driver)) && !schema.trimmed().isEmpty())
        scoped.database = schema.trimmed();
    return scoped;
}

QString effectiveSchemaName(const ConnectionProfile &profile, const QString &schema) {
    const QString trimmed = schema.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    if (isSqliteFamily(profile.driver))
        return QStringLiteral("main");
    if (isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver))
        return profile.database.trimmed();
    if (isPostgresFamily(profile.driver))
        return QStringLiteral("public");
    if (profile.driver == K::SQLServer)
        return QStringLiteral("dbo");
    if (isOracleOrDameng(profile.driver))
        return profile.user.trimmed().isEmpty() ? profile.database.trimmed() : profile.user.trimmed().toUpper();
    return profile.database.trimmed();
}

QString sqlSingleLiteral(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("'") + value + QStringLiteral("'");
}

QString sqlDoubleQuoted(QString identifier) {
    identifier.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"") + identifier + QStringLiteral("\"");
}

QueryResult safeExecute(Database &db, const QString &sql, const Cancellation &cancel,
                        QueryLimits limits = {2000, 8 * 1024 * 1024, 64 * 1024}) {
    QueryResult out;
    if (isCancelled(cancel)) {
        out.cancelled = true;
        return out;
    }
    try {
        out = db.execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
    }
    if (isCancelled(cancel))
        out.cancelled = true;
    return out;
}

QueryResult safeExecuteBoundOrLiteral(Database &db, const QString &boundSql, const QVector<QVariant> &args,
                                      const QString &literalSql, const Cancellation &cancel,
                                      QueryLimits limits = {2000, 8 * 1024 * 1024, 64 * 1024}) {
    if (isCancelled(cancel)) { QueryResult out; out.cancelled = true; return out; }
    if (!args.isEmpty()) {
        try {
            QueryResult out = db.executeBound(boundSql, args, limits, cancel);
            if (isCancelled(cancel)) out.cancelled = true;
            if (out.error.isEmpty() || out.cancelled || literalSql.isEmpty()) return out;
        } catch (const std::exception &e) {
            if (isCancelled(cancel)) { QueryResult out; out.cancelled = true; return out; }
            if (literalSql.isEmpty()) { QueryResult err; err.error = QString::fromUtf8(e.what()); return err; }
        }
    }
    return safeExecute(db, literalSql, cancel, limits);
}

QString scalarString(Database &db, const QString &sql, const Cancellation &cancel) {
    const QueryResult res = safeExecute(db, sql, cancel, {4, 65536, 8192});
    if (!res.error.isEmpty() || res.cancelled || res.rows.isEmpty() || res.rows.front().isEmpty())
        return {};
    return res.rows.front().front().toString().trimmed();
}

qint64 scalarInt64(Database &db, const QString &sql, const Cancellation &cancel, qint64 fallback = -1) {
    const QueryResult res = safeExecute(db, sql, cancel, {4, 65536, 4096});
    if (!res.error.isEmpty() || res.cancelled || res.rows.isEmpty() || res.rows.front().isEmpty())
        return fallback;
    bool ok = false;
    const qint64 val = res.rows.front().front().toLongLong(&ok);
    return ok ? val : fallback;
}

bool isExcludedSystemSchema(DatabaseKind kind, const QString &name) {
    const QString upper = name.trimmed().toUpper();
    if (upper.isEmpty()) return true;

    if (isMySqlFamily(kind)) {
        return upper == QLatin1String("INFORMATION_SCHEMA") || upper == QLatin1String("MYSQL") ||
               upper == QLatin1String("PERFORMANCE_SCHEMA") || upper == QLatin1String("SYS") ||
               upper == QLatin1String("__RECYCLE_BIN__");
    }
    if (isPostgresFamily(kind)) {
        static const QSet<QString> kGaussSys = {QStringLiteral("BLOCKCHAIN"), QStringLiteral("CSTORE"), QStringLiteral("DB4AI"), QStringLiteral("DBE_PERF"), QStringLiteral("DBE_PLDEBUGGER"), QStringLiteral("DBE_PLDEVELOPER"), QStringLiteral("DBE_SQL_UTIL"), QStringLiteral("PKG_SERVICE"), QStringLiteral("SNAPSHOT"), QStringLiteral("SQLADVISOR")};
        return upper == QLatin1String("INFORMATION_SCHEMA") || upper.startsWith(QStringLiteral("PG_")) || (usesGaussCatalog(kind) && kGaussSys.contains(upper));
    }
    if (kind == K::SQLServer) {
        return upper == QLatin1String("SYS") || upper == QLatin1String("INFORMATION_SCHEMA") ||
               upper == QLatin1String("GUEST") || upper.startsWith(QStringLiteral("DB_"));
    }
    if (isOracleOrDameng(kind)) {
        static const QSet<QString> kOracleSys = {
            QStringLiteral("SYS"), QStringLiteral("SYSTEM"), QStringLiteral("XDB"),
            QStringLiteral("MDSYS"), QStringLiteral("CTXSYS"), QStringLiteral("OUTLN"),
            QStringLiteral("DBSNMP"), QStringLiteral("WMSYS"), QStringLiteral("ORDSYS"),
            QStringLiteral("APPQOSSYS"), QStringLiteral("DBSFWUSER"), QStringLiteral("GGSYS"),
            QStringLiteral("GSMADMIN_INTERNAL"), QStringLiteral("LBACSYS"), QStringLiteral("OLAPSYS"),
            QStringLiteral("ORDDATA"), QStringLiteral("ORDPLUGINS"), QStringLiteral("SI_INFORMTN_SCHEMA"),
            QStringLiteral("AUDSYS"), QStringLiteral("DVSYS"), QStringLiteral("OJVMSYS"),
            QStringLiteral("REMOTE_SCHEDULER_AGENT"), QStringLiteral("SYS$UMF"),
            QStringLiteral("SYSBACKUP"), QStringLiteral("SYSDG"), QStringLiteral("SYSKM"),
            QStringLiteral("SYSRAC"), QStringLiteral("SYSAUX"), QStringLiteral("SYSDBA"),
            QStringLiteral("SYSSSO"), QStringLiteral("SYSAUDITOR"), QStringLiteral("CTISYS")
        };
        return kOracleSys.contains(upper);
    }
    return false;
}

QVector<MigrationSchemaSummary> discoverViaLoadCatalog(Database &db, const ConnectionProfile &profile,
                                                       const Cancellation &cancel) {
    QVector<MigrationSchemaSummary> out;
    CatalogNode root;
    root.kind = QStringLiteral("connection");
    const CatalogResult res = loadCatalog(db, profile, root, cancel);
    if (res.cancelled || isCancelled(cancel) || !res.error.isEmpty())
        return out;

    auto summarizeContainer = [&](const CatalogNode &container) {
        MigrationSchemaSummary summary;
        summary.name = container.name;
        summary.exists = true;

        const CatalogResult folders = loadCatalog(db, profile, container, cancel);
        if (!folders.cancelled && folders.error.isEmpty()) {
            for (const auto &folder : folders.nodes) {
                if (isCancelled(cancel))
                    break;
                if (folder.kind == QLatin1String("tables")) {
                    const CatalogResult tables = loadCatalog(db, profile, folder, cancel);
                    for (const auto &t : tables.nodes) {
                        if (t.kind != QLatin1String("table"))
                            continue;
                        ++summary.tableCount;
                        ++summary.objectCount;
                        const qint64 dataLen = t.tableProperties.value(QStringLiteral("DATA_LENGTH")).toLongLong();
                        const qint64 idxLen = t.tableProperties.value(QStringLiteral("INDEX_LENGTH")).toLongLong();
                        const qint64 sizeProp = t.tableProperties.value(QStringLiteral("sizeBytes")).toLongLong();
                        summary.estimatedBytes += qMax<qint64>(sizeProp, dataLen + idxLen);
                    }
                } else if (folder.kind == QLatin1String("views") ||
                           folder.kind == QLatin1String("materializedViews") ||
                           folder.kind == QLatin1String("functions") ||
                           folder.kind == QLatin1String("procedures") ||
                           folder.kind == QLatin1String("triggers") ||
                           folder.kind == QLatin1String("sequences") ||
                           folder.kind == QLatin1String("types") ||
                           folder.kind == QLatin1String("packages")) {
                    const CatalogResult objs = loadCatalog(db, profile, folder, cancel);
                    for (const auto &o : objs.nodes) {
                        if (o.kind != QLatin1String("builtin") && o.kind != QLatin1String("note"))
                            ++summary.objectCount;
                    }
                }
            }
        }
        return summary;
    };

    const bool singleLevelDbAsSchema = isSqliteFamily(profile.driver) || isMySqlFamily(profile.driver) ||
                                       isAnalyticalMySql(profile.driver) || profile.driver == K::ClickHouse ||
                                       profile.driver == K::Databend;
    const bool filterToActiveDb = !singleLevelDbAsSchema;
    QString activeDb = profile.database.trimmed();
    if (isPostgresFamily(profile.driver) && activeDb.isEmpty())
        activeDb = scalarString(db, QStringLiteral("SELECT current_database()"), cancel);
    for (const auto &node : res.nodes) {
        if (isCancelled(cancel)) break;
        if (isSystemCatalogNode(profile.driver, node) || isExcludedSystemSchema(profile.driver, node.name)) continue;
        if (node.kind == QLatin1String("schema")) {
            out.push_back(summarizeContainer(node));
        } else if (node.kind == QLatin1String("database")) {
            const QString nodeDb = !node.database.trimmed().isEmpty() ? node.database.trimmed() : node.name.trimmed();
            if (filterToActiveDb && !activeDb.isEmpty() && nodeDb.compare(activeDb, Qt::CaseInsensitive) != 0) continue;
            CatalogResult children;
            try { children = loadCatalog(db, profile, node, cancel); } catch (const std::exception &) { continue; }
            if (children.cancelled || isCancelled(cancel) || !children.error.isEmpty()) continue;
            bool hasSchemaChildren = false;
            for (const auto &child : children.nodes) {
                if (child.kind == QLatin1String("schema")) {
                    hasSchemaChildren = true;
                    if (!isSystemCatalogNode(profile.driver, child) && !isExcludedSystemSchema(profile.driver, child.name))
                        out.push_back(summarizeContainer(child));
                }
            }
            if (!hasSchemaChildren) out.push_back(summarizeContainer(node));
        }
    }
    return out;
}

CatalogNode makeSchemaNode(const ConnectionProfile &profile, const QString &schemaName) {
    CatalogNode node;
    node.name = schemaName;
    if (isSqliteFamily(profile.driver)) {
        node.kind = QStringLiteral("database");
        node.database = schemaName.isEmpty() ? QStringLiteral("main") : schemaName;
        node.schema = node.database;
    } else if (isMySqlFamily(profile.driver)) {
        node.kind = QStringLiteral("database");
        node.database = schemaName;
        node.schema.clear();
    } else {
        node.kind = QStringLiteral("schema");
        node.database = profile.database;
        node.schema = schemaName;
    }
    return node;
}

CatalogNode makeFolderNode(const CatalogNode &schemaNode, const QString &folderKind) {
    CatalogNode folder = schemaNode;
    folder.kind = folderKind;
    folder.name = folderKind;
    folder.object.clear();
    folder.key.clear();
    return folder;
}

bool isLobColumnType(const QString &rawType) {
    const QString upper = rawType.simplified().toUpper();
    if (upper.isEmpty())
        return false;

    static const QStringList kLobTokens = {
        QStringLiteral("BLOB"), QStringLiteral("CLOB"), QStringLiteral("NCLOB"),
        QStringLiteral("BYTEA"), QStringLiteral("LONG RAW"), QStringLiteral("LONGBLOB"),
        QStringLiteral("MEDIUMBLOB"), QStringLiteral("TINYBLOB"), QStringLiteral("LONGTEXT"),
        QStringLiteral("MEDIUMTEXT"), QStringLiteral("IMAGE"), QStringLiteral("NTEXT"),
        QStringLiteral("BFILE"), QStringLiteral("XMLTYPE"), QStringLiteral("VARBINARY(MAX)"),
        QStringLiteral("VARCHAR(MAX)"), QStringLiteral("NVARCHAR(MAX)")
    };
    for (const QString &token : kLobTokens) {
        if (upper.contains(token))
            return true;
    }
    if (upper == QLatin1String("TEXT") || upper.startsWith(QStringLiteral("TEXT(")) ||
        upper.startsWith(QStringLiteral("TEXT "))) {
        return true;
    }

    static const QRegularExpression varcharLenRe(
        QStringLiteral("\\b(?:N?VARCHAR2?|CHARACTER\\s+VARYING)\\s*\\(\\s*(\\d+)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = varcharLenRe.match(upper);
    if (m.hasMatch() && m.captured(1).toInt() > 2000)
        return true;

    return false;
}

int parseTypeLength(const QString &rawType) {
    static const QRegularExpression lenRe(QStringLiteral("\\(\\s*(\\d+)"));
    const QRegularExpressionMatch m = lenRe.match(rawType);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

QString extractPrimaryTypeKeyword(const QString &rawType) {
    QString clean = rawType.simplified().toUpper();
    const int paren = clean.indexOf(QLatin1Char('('));
    if (paren >= 0)
        clean = clean.left(paren).trimmed();
    const int space = clean.indexOf(QLatin1Char(' '));
    if (space > 0 && clean != QLatin1String("LONG RAW") && clean != QLatin1String("DOUBLE PRECISION"))
        clean = clean.left(space).trimmed();
    return clean;
}

bool targetSupportsJsonNatively(DatabaseKind targetKind) {
    return isMySqlFamily(targetKind) || isPostgresFamily(targetKind) || targetKind == K::DuckDb ||
           targetKind == K::ClickHouse;
}

bool targetSupportsSequencesNatively(DatabaseKind targetKind) {
    return isPostgresFamily(targetKind) || isOracleOrDameng(targetKind) || targetKind == K::SQLServer ||
           targetKind == K::Db2 || targetKind == K::Firebird || targetKind == K::MariaDB ||
           targetKind == K::DuckDb;
}

QString normalizeCharsetFamily(const QString &charsetRaw) {
    const QString u = charsetRaw.trimmed().toUpper();
    if (u.isEmpty())
        return QStringLiteral("UNKNOWN");
    if (u.contains(QStringLiteral("UTF8MB4")) || u == QLatin1String("UTF-8") || u == QLatin1String("UTF8") ||
        u == QLatin1String("AL32UTF8") || u.contains(QStringLiteral("UTF8")) || u.contains(QStringLiteral("UNICODE"))) {
        if (u == QLatin1String("UTF8MB3"))
            return QStringLiteral("UTF8MB3");
        return QStringLiteral("UTF8");
    }
    if (u.contains(QStringLiteral("GBK")) || u.contains(QStringLiteral("GB18030")) ||
        u.contains(QStringLiteral("GB2312")) || u.contains(QStringLiteral("ZHS16GBK")) ||
        u.contains(QStringLiteral("CHINESE_PRC"))) {
        return QStringLiteral("GBK");
    }
    if (u.contains(QStringLiteral("LATIN1")) || u.contains(QStringLiteral("ISO-8859")) ||
        u.contains(QStringLiteral("ISO8859")) || u.contains(QStringLiteral("WE8")) ||
        u.contains(QStringLiteral("WIN1252")) || u.contains(QStringLiteral("CP1252"))) {
        return QStringLiteral("LATIN1");
    }
    if (u.contains(QStringLiteral("ASCII")) || u.contains(QStringLiteral("US7ASCII")))
        return QStringLiteral("ASCII");
    return u;
}

struct ServerMeta {
    QString version;
    QString charset;
    QString collation;
    QString instanceName;
};

ServerMeta readServerMetadata(Database &db, const ConnectionProfile &profile, const Cancellation &cancel) {
    ServerMeta meta;
    try {
        meta.version = db.serverVersion().trimmed();
    } catch (const std::exception &) {
    }

    const K k = profile.driver;
    if (isSqliteFamily(k)) {
        if (meta.version.isEmpty())
            meta.version = scalarString(db, QStringLiteral("SELECT sqlite_version()"), cancel);
        meta.charset = scalarString(db, QStringLiteral("PRAGMA encoding"), cancel);
        if (meta.charset.isEmpty())
            meta.charset = QStringLiteral("UTF-8");
        meta.collation = QStringLiteral("BINARY");
        const QString dbFile = profile.database.trimmed();
        meta.instanceName = dbFile.isEmpty() || dbFile == QLatin1String(":memory:")
                                ? QStringLiteral("SQLite (main)")
                                : QFileInfo(dbFile).fileName();
        return meta;
    }

    if (isMySqlFamily(k)) {
        if (meta.version.isEmpty())
            meta.version = scalarString(db, QStringLiteral("SELECT VERSION()"), cancel);
        meta.charset = scalarString(
            db, QStringLiteral("SELECT COALESCE(@@character_set_database, @@character_set_server)"), cancel);
        meta.collation = scalarString(
            db, QStringLiteral("SELECT COALESCE(@@collation_database, @@collation_server)"), cancel);
        meta.instanceName = scalarString(db, QStringLiteral("SELECT @@hostname"), cancel);
        if (meta.instanceName.isEmpty())
            meta.instanceName = profile.host.trimmed();
        return meta;
    }

    if (isPostgresFamily(k)) {
        if (meta.version.isEmpty())
            meta.version = scalarString(db, QStringLiteral("SELECT version()"), cancel);
        meta.charset = scalarString(db, QStringLiteral("SHOW server_encoding"), cancel);
        if (meta.charset.isEmpty())
            meta.charset = scalarString(db, QStringLiteral("SELECT pg_encoding_to_char(encoding) FROM pg_database WHERE datname = current_database()"), cancel);
        meta.collation = scalarString(
            db, QStringLiteral("SELECT datcollate FROM pg_database WHERE datname = current_database()"), cancel);
        meta.instanceName = scalarString(db, QStringLiteral("SELECT current_database()"), cancel);
        if (meta.instanceName.isEmpty())
            meta.instanceName = profile.database.trimmed();
        return meta;
    }

    if (isOracleFamily(k)) {
        if (meta.version.isEmpty())
            meta.version = scalarString(db, QStringLiteral("SELECT BANNER FROM V$VERSION WHERE ROWNUM = 1"), cancel);
        meta.charset = scalarString(
            db, QStringLiteral("SELECT VALUE FROM NLS_DATABASE_PARAMETERS WHERE PARAMETER = 'NLS_CHARACTERSET'"),
            cancel);
        meta.collation = scalarString(
            db, QStringLiteral("SELECT VALUE FROM NLS_DATABASE_PARAMETERS WHERE PARAMETER = 'NLS_SORT'"),
            cancel);
        meta.instanceName = scalarString(db, QStringLiteral("SELECT SYS_CONTEXT('USERENV', 'DB_NAME') FROM DUAL"), cancel);
        if (meta.instanceName.isEmpty())
            meta.instanceName = profile.database.trimmed();
        return meta;
    }

    if (k == K::Dameng) {
        if (meta.version.isEmpty())
            meta.version = scalarString(db, QStringLiteral("SELECT BANNER FROM V$VERSION WHERE ROWNUM = 1"), cancel);
        const qint64 unicodeFlag = scalarInt64(db, QStringLiteral("SELECT SF_GET_UNICODE_FLAG()"), cancel, -1);
        if (unicodeFlag == 1)
            meta.charset = QStringLiteral("UTF-8");
        else if (unicodeFlag == 0)
            meta.charset = QStringLiteral("GB18030");
        else if (unicodeFlag == 2)
            meta.charset = QStringLiteral("EUC-KR");
        meta.collation = scalarInt64(db, QStringLiteral("SELECT SF_GET_CASE_SENSITIVE_FLAG()"), cancel, 1) == 0
                             ? QStringLiteral("CASE_INSENSITIVE")
                             : QStringLiteral("CASE_SENSITIVE");
        meta.instanceName = scalarString(db, QStringLiteral("SELECT INSTANCE_NAME FROM V$INSTANCE"), cancel);
        if (meta.instanceName.isEmpty())
            meta.instanceName = profile.host.trimmed();
        return meta;
    }

    if (k == K::SQLServer) {
        if (meta.version.isEmpty())
            meta.version = scalarString(db, QStringLiteral("SELECT @@VERSION"), cancel);
        meta.collation = scalarString(db, QStringLiteral("SELECT CONVERT(nvarchar(128), SERVERPROPERTY('Collation'))"), cancel);
        if (meta.collation.contains(QStringLiteral("_UTF8"), Qt::CaseInsensitive))
            meta.charset = QStringLiteral("UTF-8");
        else if (!meta.collation.isEmpty())
            meta.charset = meta.collation;
        meta.instanceName = scalarString(db, QStringLiteral("SELECT @@SERVERNAME"), cancel);
        if (meta.instanceName.isEmpty())
            meta.instanceName = profile.host.trimmed();
        return meta;
    }

    if (meta.charset.isEmpty())
        meta.charset = QStringLiteral("UTF-8");
    if (meta.instanceName.isEmpty())
        meta.instanceName = profile.database.isEmpty() ? profile.host : profile.database;
    return meta;
}

qint64 estimateSqliteBytes(Database &db, const ConnectionProfile &profile, const Cancellation &cancel) {
    const qint64 pages = scalarInt64(db, QStringLiteral("PRAGMA main.page_count"), cancel, -1);
    const qint64 pageSize = scalarInt64(db, QStringLiteral("PRAGMA main.page_size"), cancel, -1);
    if (pages > 0 && pageSize > 0)
        return pages * pageSize;
    const QFileInfo fi(profile.database.trimmed());
    return fi.exists() ? fi.size() : 0;
}

QStringList collectQuickSchemaObjectNames(Database &db, const ConnectionProfile &profile, const QString &schema,
                                          const Cancellation &cancel) {
    QStringList names;
    QSet<QString> seen;
    auto addName = [&](const QString &n) {
        const QString trimmed = n.trimmed();
        if (trimmed.isEmpty())
            return;
        if (!seen.contains(trimmed)) {
            seen.insert(trimmed);
            names.append(trimmed);
        }
    };

    const CatalogNode schemaNode = makeSchemaNode(profile, schema);
    const QStringList folderKinds = {QStringLiteral("tables"), QStringLiteral("views"),
                                     QStringLiteral("materializedViews"), QStringLiteral("functions"),
                                     QStringLiteral("procedures"), QStringLiteral("sequences")};
    for (const QString &fk : folderKinds) {
        if (isCancelled(cancel))
            break;
        const CatalogResult res = loadCatalog(db, profile, makeFolderNode(schemaNode, fk), cancel);
        if (!res.error.isEmpty() || res.cancelled)
            continue;
        for (const auto &node : res.nodes) {
            if (node.kind != QLatin1String("builtin") && node.kind != QLatin1String("note"))
                addName(node.name);
        }
    }
    return names;
}

QString severityBadgeHtml(PreCheckSeverity sev) {
    switch (sev) {
    case PreCheckSeverity::Pass:
        return QStringLiteral("<span class=\"badge pass\">%1</span>").arg(quesail::trText(QStringLiteral("通过")).toHtmlEscaped());
    case PreCheckSeverity::Warning:
        return QStringLiteral("<span class=\"badge warn\">%1</span>").arg(quesail::trText(QStringLiteral("警告")).toHtmlEscaped());
    case PreCheckSeverity::Blocker:
        return QStringLiteral("<span class=\"badge block\">%1</span>").arg(quesail::trText(QStringLiteral("阻塞")).toHtmlEscaped());
    }
    return {};
}

QString handlingBadgeHtml(const QString &handling) {
    const QString shown = quesail::trText(handling).toHtmlEscaped();
    if (handling.startsWith(QStringLiteral("自动转换")))
        return QStringLiteral("<span class=\"badge pass\">%1</span>").arg(shown);
    if (handling == QStringLiteral("AI 辅助"))
        return QStringLiteral("<span class=\"badge ai\">%1</span>").arg(shown);
    return QStringLiteral("<span class=\"badge warn\">%1</span>").arg(shown);
}

int parseMajorVersion(const QString &versionText) {
    static const QRegularExpression re(QStringLiteral("(\\d+)"));
    const QRegularExpressionMatch m = re.match(versionText);
    return m.hasMatch() ? m.captured(1).toInt() : -1;
}

struct TargetCaseRule {
    bool foldsOrCaseInsensitive = true;
    QString description;
};

TargetCaseRule describeTargetCaseRule(DatabaseKind kind, Database *dstDb, const Cancellation &cancel) {
    if (isPostgresFamily(kind)) {
        return {true,
                QStringLiteral("PostgreSQL/兼容方言对未加引号标识符默认折叠为小写，加引号保留大小写")};
    }
    if (isOracleOrDameng(kind)) {
        return {true,
                quesail::trText(QStringLiteral("%1 对未加引号标识符默认折叠为大写，加引号保留大小写"))
                    .arg(kind == K::Dameng ? QStringLiteral("达梦") : QStringLiteral("Oracle/兼容方言"))};
    }
    if (isMySqlFamily(kind)) {
        const qint64 lctn = dstDb
                                ? scalarInt64(*dstDb, QStringLiteral("SELECT @@lower_case_table_names"), cancel, -1)
                                : -1;
        if (lctn == 0) {
            return {false,
                    QStringLiteral("MySQL/兼容方言当前 lower_case_table_names=0（区分大小写，依文件系统而定）")};
        }
        if (lctn == 1) {
            return {true,
                    QStringLiteral("MySQL/兼容方言当前 lower_case_table_names=1（表名统一折叠为小写且不区分大小写）")};
        }
        if (lctn == 2) {
            return {true,
                    QStringLiteral("MySQL/兼容方言当前 lower_case_table_names=2（保留大小写但查找不区分大小写）")};
        }
        return {true,
                QStringLiteral("MySQL/兼容方言表名大小写敏感性取决于 lower_case_table_names 配置及底层操作系统")};
    }
    if (isSqliteFamily(kind)) {
        return {true, QStringLiteral("SQLite 保留标识符大小写，但表名与对象名查找默认不区分大小写")};
    }
    if (kind == K::SQLServer) {
        return {true, QStringLiteral("SQL Server 标识符大小写敏感性取决于数据库排序规则（默认不区分大小写）")};
    }
    return {true,
            quesail::trText(QStringLiteral("目标方言 %1 标识符大小写规则取决于引擎及排序规则设置")).arg(databaseKindName(kind))};
}

} // namespace

struct MigrationObjectKindMeta {
    MigrationObjectKind kind;
    const char *key;
    const char *label;
};

constexpr MigrationObjectKindMeta kMigrationObjectKindMeta[] = {
    {MigrationObjectKind::Table, "table", "表"},
    {MigrationObjectKind::View, "view", "视图"},
    {MigrationObjectKind::MaterializedView, "materializedView", "物化视图"},
    {MigrationObjectKind::Function, "function", "函数"},
    {MigrationObjectKind::Procedure, "procedure", "存储过程"},
    {MigrationObjectKind::Trigger, "trigger", "触发器"},
    {MigrationObjectKind::Sequence, "sequence", "序列"},
    {MigrationObjectKind::Type, "type", "自定义类型"},
    {MigrationObjectKind::Package, "package", "包"},
    {MigrationObjectKind::DbLink, "dbLink", "DBLink"},
    {MigrationObjectKind::TableData, "table_data", "表数据"},
    {MigrationObjectKind::Index, "index", "二级索引"},
    {MigrationObjectKind::Constraint, "constraint", "表约束"},
    {MigrationObjectKind::ForeignKey, "foreign_key", "外键约束"},
};

const MigrationObjectKindMeta &findMigrationObjectKindMeta(MigrationObjectKind kind) {
    for (int i = 0; i < int(sizeof(kMigrationObjectKindMeta) / sizeof(kMigrationObjectKindMeta[0])); ++i) {
        if (kMigrationObjectKindMeta[i].kind == kind)
            return kMigrationObjectKindMeta[i];
    }
    return kMigrationObjectKindMeta[0];
}

QString migrationObjectKindKey(MigrationObjectKind kind) {
    return QString::fromLatin1(findMigrationObjectKindMeta(kind).key);
}

QString migrationObjectKindLabel(MigrationObjectKind kind) {
    return quesail::trText(QString::fromUtf8(findMigrationObjectKindMeta(kind).label));
}

MigrationObjectKind migrationObjectKindFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("view"))
        return MigrationObjectKind::View;
    if (k == QLatin1String("materializedview") || k == QLatin1String("materialized_view"))
        return MigrationObjectKind::MaterializedView;
    if (k == QLatin1String("function"))
        return MigrationObjectKind::Function;
    if (k == QLatin1String("procedure"))
        return MigrationObjectKind::Procedure;
    if (k == QLatin1String("trigger"))
        return MigrationObjectKind::Trigger;
    if (k == QLatin1String("sequence"))
        return MigrationObjectKind::Sequence;
    if (k == QLatin1String("type"))
        return MigrationObjectKind::Type;
    if (k == QLatin1String("package"))
        return MigrationObjectKind::Package;
    if (k == QLatin1String("dblink") || k == QLatin1String("db_link"))
        return MigrationObjectKind::DbLink;
    if (k == QLatin1String("tabledata") || k == QLatin1String("table_data"))
        return MigrationObjectKind::TableData;
    if (k == QLatin1String("index"))
        return MigrationObjectKind::Index;
    if (k == QLatin1String("constraint"))
        return MigrationObjectKind::Constraint;
    if (k == QLatin1String("foreignkey") || k == QLatin1String("foreign_key"))
        return MigrationObjectKind::ForeignKey;
    return MigrationObjectKind::Table;
}

MigrationStage migrationStageForKind(MigrationObjectKind kind) {
    switch (kind) {
    case MigrationObjectKind::Sequence:
    case MigrationObjectKind::Type:
        return MigrationStage::SequencesAndTypes;
    case MigrationObjectKind::Table:
        return MigrationStage::TablesAndPrimaryKeys;
    case MigrationObjectKind::TableData:
        return MigrationStage::TableData;
    case MigrationObjectKind::ForeignKey:
    case MigrationObjectKind::Index:
    case MigrationObjectKind::Constraint:
        return MigrationStage::ForeignKeysAndIndexes;
    case MigrationObjectKind::View:
    case MigrationObjectKind::MaterializedView:
        return MigrationStage::ViewsAndMaterialized;
    case MigrationObjectKind::Function:
    case MigrationObjectKind::Procedure:
    case MigrationObjectKind::Package:
        return MigrationStage::RoutinesAndPackages;
    case MigrationObjectKind::Trigger:
    case MigrationObjectKind::DbLink:
        return MigrationStage::TriggersAndDbLinks;
    }
    return MigrationStage::TablesAndPrimaryKeys;
}

int migrationStageOrder(MigrationObjectKind kind) {
    return static_cast<int>(migrationStageForKind(kind));
}

QString migrationStageLabel(MigrationStage stage) {
    switch (stage) {
    case MigrationStage::SequencesAndTypes:
        return quesail::trText(QStringLiteral("1. 序列与自定义类型"));
    case MigrationStage::TablesAndPrimaryKeys:
        return quesail::trText(QStringLiteral("2. 基础表结构与主键"));
    case MigrationStage::TableData:
        return quesail::trText(QStringLiteral("3. 表数据批量迁移"));
    case MigrationStage::ForeignKeysAndIndexes:
        return quesail::trText(QStringLiteral("4. 外键约束与二级索引"));
    case MigrationStage::ViewsAndMaterialized:
        return quesail::trText(QStringLiteral("5. 视图与物化视图"));
    case MigrationStage::RoutinesAndPackages:
        return quesail::trText(QStringLiteral("6. 函数、存储过程与程序包"));
    case MigrationStage::TriggersAndDbLinks:
        return quesail::trText(QStringLiteral("7. 触发器与 DBLink"));
    }
    return quesail::trText(QStringLiteral("2. 基础表结构与主键"));
}

QString migrationStageShortLabel(MigrationStage stage) {
    switch (stage) {
    case MigrationStage::SequencesAndTypes:
        return quesail::trText(QStringLiteral("1. 序列与类型"));
    case MigrationStage::TablesAndPrimaryKeys:
        return quesail::trText(QStringLiteral("2. 基础表与主键"));
    case MigrationStage::TableData:
        return quesail::trText(QStringLiteral("3. 表数据迁移"));
    case MigrationStage::ForeignKeysAndIndexes:
        return quesail::trText(QStringLiteral("4. 外键与索引"));
    case MigrationStage::ViewsAndMaterialized:
        return quesail::trText(QStringLiteral("5. 视图与物化视图"));
    case MigrationStage::RoutinesAndPackages:
        return quesail::trText(QStringLiteral("6. 例程与程序包"));
    case MigrationStage::TriggersAndDbLinks:
        return quesail::trText(QStringLiteral("7. 触发器与链接"));
    }
    return quesail::trText(QStringLiteral("2. 基础表与主键"));
}

bool isTargetSqlReservedWord(const QString &identifier, DatabaseKind targetKind) {
    const QString upper = identifier.trimmed().toUpper();
    if (upper.isEmpty())
        return false;

    static const QSet<QString> kCommonReserved = {
        QStringLiteral("ADD"), QStringLiteral("ALL"), QStringLiteral("ALTER"), QStringLiteral("AND"),
        QStringLiteral("ANY"), QStringLiteral("AS"), QStringLiteral("ASC"), QStringLiteral("BETWEEN"),
        QStringLiteral("BY"), QStringLiteral("CASE"), QStringLiteral("CHECK"), QStringLiteral("COLUMN"),
        QStringLiteral("CONSTRAINT"), QStringLiteral("CREATE"), QStringLiteral("CROSS"),
        QStringLiteral("CURRENT_DATE"), QStringLiteral("CURRENT_TIME"), QStringLiteral("CURRENT_TIMESTAMP"),
        QStringLiteral("CURRENT_USER"), QStringLiteral("DEFAULT"), QStringLiteral("DELETE"),
        QStringLiteral("DESC"), QStringLiteral("DISTINCT"), QStringLiteral("DROP"), QStringLiteral("ELSE"),
        QStringLiteral("END"), QStringLiteral("EXCEPT"), QStringLiteral("EXISTS"), QStringLiteral("FALSE"),
        QStringLiteral("FETCH"), QStringLiteral("FOR"), QStringLiteral("FOREIGN"), QStringLiteral("FROM"),
        QStringLiteral("FULL"), QStringLiteral("GRANT"), QStringLiteral("GROUP"), QStringLiteral("HAVING"),
        QStringLiteral("IN"), QStringLiteral("INDEX"), QStringLiteral("INNER"), QStringLiteral("INSERT"),
        QStringLiteral("INTERSECT"), QStringLiteral("INTO"), QStringLiteral("IS"), QStringLiteral("JOIN"),
        QStringLiteral("KEY"), QStringLiteral("LEFT"), QStringLiteral("LIKE"), QStringLiteral("LIMIT"),
        QStringLiteral("NOT"), QStringLiteral("NULL"), QStringLiteral("ON"), QStringLiteral("OR"),
        QStringLiteral("ORDER"), QStringLiteral("OUTER"), QStringLiteral("PRIMARY"), QStringLiteral("REFERENCES"),
        QStringLiteral("REVOKE"), QStringLiteral("RIGHT"), QStringLiteral("SELECT"), QStringLiteral("SET"),
        QStringLiteral("TABLE"), QStringLiteral("THEN"), QStringLiteral("TO"), QStringLiteral("TRUE"),
        QStringLiteral("UNION"), QStringLiteral("UNIQUE"), QStringLiteral("UPDATE"), QStringLiteral("USER"),
        QStringLiteral("USING"), QStringLiteral("VALUES"), QStringLiteral("WHEN"), QStringLiteral("WHERE"),
        QStringLiteral("WITH")
    };
    if (kCommonReserved.contains(upper))
        return true;

    if (isMySqlFamily(targetKind)) {
        static const QSet<QString> kMySqlReserved = {
            QStringLiteral("ACCESSIBLE"), QStringLiteral("ANALYZE"), QStringLiteral("BEFORE"),
            QStringLiteral("BOTH"), QStringLiteral("CALL"), QStringLiteral("CASCADE"),
            QStringLiteral("CHANGE"), QStringLiteral("CHAR"), QStringLiteral("CHARACTER"),
            QStringLiteral("COLLATE"), QStringLiteral("CONDITION"), QStringLiteral("CONTINUE"),
            QStringLiteral("CONVERT"), QStringLiteral("CURSOR"), QStringLiteral("DATABASE"),
            QStringLiteral("DATABASES"), QStringLiteral("DECIMAL"), QStringLiteral("DECLARE"),
            QStringLiteral("DELAYED"), QStringLiteral("DESCRIBE"), QStringLiteral("DETERMINISTIC"),
            QStringLiteral("DIV"), QStringLiteral("DUAL"), QStringLiteral("EACH"),
            QStringLiteral("ELSEIF"), QStringLiteral("ENCLOSED"), QStringLiteral("ESCAPED"),
            QStringLiteral("EXPLAIN"), QStringLiteral("FORCE"), QStringLiteral("FULLTEXT"),
            QStringLiteral("GENERATED"), QStringLiteral("GROUPS"), QStringLiteral("HIGH_PRIORITY"),
            QStringLiteral("IGNORE"), QStringLiteral("INFILE"), QStringLiteral("INSENSITIVE"),
            QStringLiteral("INTERVAL"), QStringLiteral("ITERATE"), QStringLiteral("KEYS"),
            QStringLiteral("KILL"), QStringLiteral("LATERAL"), QStringLiteral("LEADING"),
            QStringLiteral("LEAVE"), QStringLiteral("LINES"), QStringLiteral("LOAD"),
            QStringLiteral("LOCK"), QStringLiteral("LOOP"), QStringLiteral("LOW_PRIORITY"),
            QStringLiteral("MATCH"), QStringLiteral("MOD"), QStringLiteral("NATURAL"),
            QStringLiteral("OPTIMIZE"), QStringLiteral("OPTION"), QStringLiteral("OPTIONALLY"),
            QStringLiteral("OUT"), QStringLiteral("OUTFILE"), QStringLiteral("OVER"),
            QStringLiteral("PARTITION"), QStringLiteral("PRECISION"), QStringLiteral("PROCEDURE"),
            QStringLiteral("PURGE"), QStringLiteral("RANGE"), QStringLiteral("READ"),
            QStringLiteral("RECURSIVE"), QStringLiteral("REGEXP"), QStringLiteral("RELEASE"),
            QStringLiteral("RENAME"), QStringLiteral("REPEAT"), QStringLiteral("REPLACE"),
            QStringLiteral("REQUIRE"), QStringLiteral("RESIGNAL"), QStringLiteral("RESTRICT"),
            QStringLiteral("RETURN"), QStringLiteral("RLIKE"), QStringLiteral("ROW"),
            QStringLiteral("ROWS"), QStringLiteral("SCHEMA"), QStringLiteral("SCHEMAS"),
            QStringLiteral("SEPARATOR"), QStringLiteral("SHOW"), QStringLiteral("SIGNAL"),
            QStringLiteral("SPATIAL"), QStringLiteral("SPECIFIC"), QStringLiteral("SQL"),
            QStringLiteral("SQLSTATE"), QStringLiteral("STARTING"), QStringLiteral("STORED"),
            QStringLiteral("STRAIGHT_JOIN"), QStringLiteral("SYSTEM"), QStringLiteral("TERMINATED"),
            QStringLiteral("TRAILING"), QStringLiteral("TRIGGER"), QStringLiteral("UNDO"),
            QStringLiteral("UNLOCK"), QStringLiteral("UNSIGNED"), QStringLiteral("USAGE"),
            QStringLiteral("USE"), QStringLiteral("VIRTUAL"), QStringLiteral("WHILE"),
            QStringLiteral("WINDOW"), QStringLiteral("WRITE"), QStringLiteral("XOR"),
            QStringLiteral("ZEROFILL")
        };
        return kMySqlReserved.contains(upper);
    }

    if (isPostgresFamily(targetKind)) {
        static const QSet<QString> kPgReserved = {
            QStringLiteral("ANALYSE"), QStringLiteral("ANALYZE"), QStringLiteral("ARRAY"),
            QStringLiteral("ASYMMETRIC"), QStringLiteral("AUTHORIZATION"), QStringLiteral("BOTH"),
            QStringLiteral("CAST"), QStringLiteral("COLLATE"), QStringLiteral("CONCURRENTLY"),
            QStringLiteral("CURRENT_CATALOG"), QStringLiteral("CURRENT_ROLE"),
            QStringLiteral("CURRENT_SCHEMA"), QStringLiteral("DEFERRABLE"), QStringLiteral("DO"),
            QStringLiteral("FREEZE"), QStringLiteral("ILIKE"), QStringLiteral("INITIALLY"),
            QStringLiteral("ISNULL"), QStringLiteral("LATERAL"), QStringLiteral("LEADING"),
            QStringLiteral("LOCALTIME"), QStringLiteral("LOCALTIMESTAMP"), QStringLiteral("NATURAL"),
            QStringLiteral("NOTNULL"), QStringLiteral("OFFSET"), QStringLiteral("ONLY"),
            QStringLiteral("PLACING"), QStringLiteral("RETURNING"), QStringLiteral("SESSION_USER"),
            QStringLiteral("SIMILAR"), QStringLiteral("SOME"), QStringLiteral("SYMMETRIC"),
            QStringLiteral("TRAILING"), QStringLiteral("VARIADIC"), QStringLiteral("VERBOSE"),
            QStringLiteral("WINDOW")
        };
        return kPgReserved.contains(upper);
    }

    if (isOracleOrDameng(targetKind)) {
        static const QSet<QString> kOracleReserved = {
            QStringLiteral("ACCESS"), QStringLiteral("AUDIT"), QStringLiteral("CLUSTER"),
            QStringLiteral("COMMENT"), QStringLiteral("COMPRESS"), QStringLiteral("CONNECT"),
            QStringLiteral("DATE"), QStringLiteral("EXCLUSIVE"), QStringLiteral("FILE"),
            QStringLiteral("IDENTIFIED"), QStringLiteral("IMMEDIATE"), QStringLiteral("INCREMENT"),
            QStringLiteral("INITIAL"), QStringLiteral("LEVEL"), QStringLiteral("LOCK"),
            QStringLiteral("LONG"), QStringLiteral("MAXEXTENTS"), QStringLiteral("MINUS"),
            QStringLiteral("MODE"), QStringLiteral("NOAUDIT"), QStringLiteral("NOCOMPRESS"),
            QStringLiteral("NOWAIT"), QStringLiteral("NUMBER"), QStringLiteral("OFFLINE"),
            QStringLiteral("ONLINE"), QStringLiteral("OPTION"), QStringLiteral("PCTFREE"),
            QStringLiteral("PRIOR"), QStringLiteral("PUBLIC"), QStringLiteral("RAW"),
            QStringLiteral("RENAME"), QStringLiteral("RESOURCE"), QStringLiteral("ROW"),
            QStringLiteral("ROWID"), QStringLiteral("ROWNUM"), QStringLiteral("SHARE"),
            QStringLiteral("SIZE"), QStringLiteral("START"), QStringLiteral("SUCCESSFUL"),
            QStringLiteral("SYNONYM"), QStringLiteral("SYSDATE"), QStringLiteral("TRIGGER"),
            QStringLiteral("UID"), QStringLiteral("VALIDATE"), QStringLiteral("VARCHAR2"),
            QStringLiteral("VIEW"), QStringLiteral("WHENEVER")
        };
        if (kOracleReserved.contains(upper))
            return true;
        if (targetKind == K::Dameng) {
            static const QSet<QString> kDmReserved = {
                QStringLiteral("ADMIN"), QStringLiteral("CONTEXT"), QStringLiteral("CRYPT"),
                QStringLiteral("CRYPTO"), QStringLiteral("DOMAIN"), QStringLiteral("EXTERNNAME"),
                QStringLiteral("PERCENT"), QStringLiteral("TOP"), QStringLiteral("VERIFY")
            };
            return kDmReserved.contains(upper);
        }
        return false;
    }

    if (targetKind == K::SQLServer) {
        static const QSet<QString> kSqlServerReserved = {
            QStringLiteral("BACKUP"), QStringLiteral("BEGIN"), QStringLiteral("BREAK"),
            QStringLiteral("BROWSE"), QStringLiteral("BULK"), QStringLiteral("CASCADE"),
            QStringLiteral("CHECKPOINT"), QStringLiteral("CLOSE"), QStringLiteral("CLUSTERED"),
            QStringLiteral("COALESCE"), QStringLiteral("COMMIT"), QStringLiteral("COMPUTE"),
            QStringLiteral("CONTAINS"), QStringLiteral("CONTINUE"), QStringLiteral("CONVERT"),
            QStringLiteral("CURRENT"), QStringLiteral("CURSOR"), QStringLiteral("DATABASE"),
            QStringLiteral("DBCC"), QStringLiteral("DEALLOCATE"), QStringLiteral("DECLARE"),
            QStringLiteral("DENY"), QStringLiteral("DISK"), QStringLiteral("DISTRIBUTED"),
            QStringLiteral("DUMP"), QStringLiteral("ERRLVL"), QStringLiteral("ESCAPE"),
            QStringLiteral("EXEC"), QStringLiteral("EXECUTE"), QStringLiteral("EXIT"),
            QStringLiteral("EXTERNAL"), QStringLiteral("FILE"), QStringLiteral("FILLFACTOR"),
            QStringLiteral("FREETEXT"), QStringLiteral("FUNCTION"), QStringLiteral("GOTO"),
            QStringLiteral("HOLDLOCK"), QStringLiteral("IDENTITY"), QStringLiteral("IDENTITYCOL"),
            QStringLiteral("IDENTITY_INSERT"), QStringLiteral("IF"), QStringLiteral("KILL"),
            QStringLiteral("LINENO"), QStringLiteral("MERGE"), QStringLiteral("NATIONAL"),
            QStringLiteral("NOCHECK"), QStringLiteral("NONCLUSTERED"), QStringLiteral("NULLIF"),
            QStringLiteral("OF"), QStringLiteral("OFF"), QStringLiteral("OFFSETS"),
            QStringLiteral("OPEN"), QStringLiteral("OVER"), QStringLiteral("PERCENT"),
            QStringLiteral("PIVOT"), QStringLiteral("PLAN"), QStringLiteral("PRECISION"),
            QStringLiteral("PRINT"), QStringLiteral("PROC"), QStringLiteral("PROCEDURE"),
            QStringLiteral("PUBLIC"), QStringLiteral("RAISERROR"), QStringLiteral("READ"),
            QStringLiteral("READTEXT"), QStringLiteral("RECONFIGURE"), QStringLiteral("REPLICATION"),
            QStringLiteral("RESTORE"), QStringLiteral("RESTRICT"), QStringLiteral("RETURN"),
            QStringLiteral("REVERT"), QStringLiteral("ROLLBACK"), QStringLiteral("ROWCOUNT"),
            QStringLiteral("ROWGUIDCOL"), QStringLiteral("RULE"), QStringLiteral("SAVE"),
            QStringLiteral("SCHEMA"), QStringLiteral("SECURITYAUDIT"), QStringLiteral("SETUSER"),
            QStringLiteral("SHUTDOWN"), QStringLiteral("SOME"), QStringLiteral("STATISTICS"),
            QStringLiteral("TABLESAMPLE"), QStringLiteral("TEXTSIZE"), QStringLiteral("TOP"),
            QStringLiteral("TRAN"), QStringLiteral("TRANSACTION"), QStringLiteral("TRIGGER"),
            QStringLiteral("TRUNCATE"), QStringLiteral("TRY_CONVERT"), QStringLiteral("TSEQUAL"),
            QStringLiteral("UNPIVOT"), QStringLiteral("UPDATETEXT"), QStringLiteral("VIEW"),
            QStringLiteral("WAITFOR"), QStringLiteral("WHILE"), QStringLiteral("WRITETEXT")
        };
        return kSqlServerReserved.contains(upper);
    }

    if (isSqliteFamily(targetKind)) {
        static const QSet<QString> kSqliteReserved = {
            QStringLiteral("ABORT"), QStringLiteral("ACTION"), QStringLiteral("AFTER"),
            QStringLiteral("ANALYZE"), QStringLiteral("ATTACH"), QStringLiteral("AUTOINCREMENT"),
            QStringLiteral("BEFORE"), QStringLiteral("CASCADE"), QStringLiteral("CAST"),
            QStringLiteral("COLLATE"), QStringLiteral("CONFLICT"), QStringLiteral("DATABASE"),
            QStringLiteral("DEFERRABLE"), QStringLiteral("DEFERRED"), QStringLiteral("DETACH"),
            QStringLiteral("EACH"), QStringLiteral("ESCAPE"), QStringLiteral("EXCLUSIVE"),
            QStringLiteral("EXPLAIN"), QStringLiteral("FAIL"), QStringLiteral("GLOB"),
            QStringLiteral("IF"), QStringLiteral("IGNORE"), QStringLiteral("IMMEDIATE"),
            QStringLiteral("INDEXED"), QStringLiteral("INITIALLY"), QStringLiteral("INSTEAD"),
            QStringLiteral("ISNULL"), QStringLiteral("MATCH"), QStringLiteral("NATURAL"),
            QStringLiteral("NO"), QStringLiteral("NOTNULL"), QStringLiteral("OF"),
            QStringLiteral("OFFSET"), QStringLiteral("PLAN"), QStringLiteral("PRAGMA"),
            QStringLiteral("QUERY"), QStringLiteral("RAISE"), QStringLiteral("RECURSIVE"),
            QStringLiteral("REGEXP"), QStringLiteral("REINDEX"), QStringLiteral("RELEASE"),
            QStringLiteral("RENAME"), QStringLiteral("REPLACE"), QStringLiteral("RESTRICT"),
            QStringLiteral("RETURNING"), QStringLiteral("ROW"), QStringLiteral("SAVEPOINT"),
            QStringLiteral("TEMP"), QStringLiteral("TEMPORARY"), QStringLiteral("TRIGGER"),
            QStringLiteral("VACUUM"), QStringLiteral("VIEW"), QStringLiteral("VIRTUAL"),
            QStringLiteral("WITHOUT")
        };
        return kSqliteReserved.contains(upper);
    }

    return false;
}

QString formatMigrationBytes(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    static const char *const kUnits[] = {"B", "KB", "MB", "GB", "TB"};
    double val = static_cast<double>(bytes);
    int unit = 0;
    while (val >= 1024.0 && unit < 4) {
        val /= 1024.0;
        ++unit;
    }
    if (unit == 0)
        return QStringLiteral("%1 B").arg(bytes);
    return QStringLiteral("%1 %2").arg(QString::number(val, 'f', val >= 100.0 ? 1 : 2),
                                       QLatin1String(kUnits[unit]));
}

QVector<MigrationSchemaSummary> discoverMigrationSchemas(const ConnectionProfile &profile,
                                                         const Cancellation &cancel) {
    QVector<MigrationSchemaSummary> schemas;
    if (isCancelled(cancel))
        return schemas;

    auto db = connectDatabase(scopedProfile(profile, {}));
    const K k = profile.driver;

    if (isSqliteFamily(k)) {
        MigrationSchemaSummary mainSummary;
        mainSummary.name = QStringLiteral("main");
        mainSummary.exists = true;

        const QueryResult res = safeExecute(
            *db,
            QStringLiteral("SELECT type, COUNT(*) FROM main.sqlite_master "
                           "WHERE name NOT LIKE 'sqlite_%' GROUP BY type"),
            cancel);
        if (res.cancelled || isCancelled(cancel))
            return {};
        if (res.error.isEmpty()) {
            for (const auto &row : res.rows) {
                const QString type = row.value(0).toString().toLower();
                const int cnt = row.value(1).toInt();
                if (type == QLatin1String("table")) {
                    mainSummary.tableCount += cnt;
                    mainSummary.objectCount += cnt;
                } else if (type == QLatin1String("view") || type == QLatin1String("trigger")) {
                    mainSummary.objectCount += cnt;
                }
            }
            mainSummary.estimatedBytes = estimateSqliteBytes(*db, profile, cancel);
            schemas.push_back(mainSummary);
            return schemas;
        }
    } else if (isMySqlFamily(k)) {
        const QueryResult schemaRows = safeExecute(
            *db,
            QStringLiteral("SELECT SCHEMA_NAME FROM information_schema.SCHEMATA ORDER BY SCHEMA_NAME"),
            cancel);
        if (schemaRows.cancelled || isCancelled(cancel))
            return {};
        if (schemaRows.error.isEmpty() && !schemaRows.rows.isEmpty()) {
            QHash<QString, MigrationSchemaSummary> map;
            QStringList orderedNames;
            for (const auto &row : schemaRows.rows) {
                const QString name = row.value(0).toString().trimmed();
                if (name.isEmpty() || isExcludedSystemSchema(k, name))
                    continue;
                MigrationSchemaSummary s;
                s.name = name;
                s.exists = true;
                map.insert(name, s);
                orderedNames.append(name);
            }

            const QueryResult tblRows = safeExecute(
                *db,
                QStringLiteral("SELECT TABLE_SCHEMA, "
                               "SUM(CASE WHEN TABLE_TYPE = 'BASE TABLE' THEN 1 ELSE 0 END), "
                               "COUNT(*), "
                               "SUM(COALESCE(DATA_LENGTH, 0) + COALESCE(INDEX_LENGTH, 0)) "
                               "FROM information_schema.TABLES GROUP BY TABLE_SCHEMA"),
                cancel);
            if (tblRows.error.isEmpty()) {
                for (const auto &row : tblRows.rows) {
                    const QString schema = row.value(0).toString();
                    if (!map.contains(schema))
                        continue;
                    map[schema].tableCount += row.value(1).toInt();
                    map[schema].objectCount += row.value(2).toInt();
                    map[schema].estimatedBytes += row.value(3).toLongLong();
                }
            }

            const QueryResult routineRows = safeExecute(
                *db,
                QStringLiteral("SELECT ROUTINE_SCHEMA, COUNT(*) FROM information_schema.ROUTINES GROUP BY ROUTINE_SCHEMA"),
                cancel);
            if (routineRows.error.isEmpty()) {
                for (const auto &row : routineRows.rows) {
                    const QString schema = row.value(0).toString();
                    if (map.contains(schema))
                        map[schema].objectCount += row.value(1).toInt();
                }
            }

            const QueryResult trigRows = safeExecute(
                *db,
                QStringLiteral("SELECT TRIGGER_SCHEMA, COUNT(*) FROM information_schema.TRIGGERS GROUP BY TRIGGER_SCHEMA"),
                cancel);
            if (trigRows.error.isEmpty()) {
                for (const auto &row : trigRows.rows) {
                    const QString schema = row.value(0).toString();
                    if (map.contains(schema))
                        map[schema].objectCount += row.value(1).toInt();
                }
            }

            for (const QString &name : orderedNames)
                schemas.push_back(map.value(name));
            if (!schemas.isEmpty())
                return schemas;
        }
    } else if (isPostgresFamily(k)) {
        const QueryResult nsRows = safeExecute(
            *db,
            QStringLiteral("SELECT nspname FROM pg_catalog.pg_namespace "
                           "WHERE nspname NOT LIKE 'pg\\_%' ESCAPE '\\' "
                           "AND nspname <> 'information_schema' ORDER BY nspname"),
            cancel);
        if (nsRows.cancelled || isCancelled(cancel))
            return {};
        if (nsRows.error.isEmpty() && !nsRows.rows.isEmpty()) {
            QHash<QString, MigrationSchemaSummary> map;
            QStringList orderedNames;
            for (const auto &row : nsRows.rows) {
                const QString name = row.value(0).toString().trimmed();
                if (name.isEmpty() || isExcludedSystemSchema(k, name))
                    continue;
                MigrationSchemaSummary s;
                s.name = name;
                s.exists = true;
                map.insert(name, s);
                orderedNames.append(name);
            }

            QueryResult clsRows = safeExecute(
                *db,
                QStringLiteral("SELECT n.nspname, "
                               "SUM(CASE WHEN c.relkind IN ('r','p') THEN 1 ELSE 0 END), "
                               "SUM(CASE WHEN c.relkind IN ('r','p','v','m','f') THEN 1 ELSE 0 END), "
                               "COALESCE(SUM(CASE WHEN c.relkind IN ('r','p','m') THEN pg_total_relation_size(c.oid) ELSE 0 END), 0) "
                               "FROM pg_catalog.pg_class c "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE c.relkind IN ('r','p','v','m','f','S') "
                               "GROUP BY n.nspname"),
                cancel);
            if (!clsRows.error.isEmpty()) {
                clsRows = safeExecute(
                    *db,
                    QStringLiteral("SELECT n.nspname, "
                                   "SUM(CASE WHEN c.relkind IN ('r','p') THEN 1 ELSE 0 END), "
                                   "COUNT(*), 0 "
                                   "FROM pg_catalog.pg_class c "
                                   "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                   "WHERE c.relkind IN ('r','p','v','m','f','S') "
                                   "GROUP BY n.nspname"),
                    cancel);
            }
            if (clsRows.error.isEmpty()) {
                for (const auto &row : clsRows.rows) {
                    const QString name = row.value(0).toString();
                    if (!map.contains(name))
                        continue;
                    map[name].tableCount += row.value(1).toInt();
                    map[name].objectCount += row.value(2).toInt();
                    map[name].estimatedBytes += row.value(3).toLongLong();
                }
            }

            const QueryResult procRows = safeExecute(
                *db,
                QStringLiteral("SELECT n.nspname, COUNT(*) FROM pg_catalog.pg_proc p "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
                               "GROUP BY n.nspname"),
                cancel);
            if (procRows.error.isEmpty()) {
                for (const auto &row : procRows.rows) {
                    const QString name = row.value(0).toString();
                    if (map.contains(name))
                        map[name].objectCount += row.value(1).toInt();
                }
            }

            for (const QString &name : orderedNames)
                schemas.push_back(map.value(name));
            if (!schemas.isEmpty())
                return schemas;
        }
    } else if (isOracleOrDameng(k)) {
        const QString userSql = (k == K::Dameng)
                                    ? QStringLiteral("SELECT NAME FROM SYS.VSYSOBJECTS WHERE TYPE$='SCH' ORDER BY NAME")
                                    : QStringLiteral("SELECT USERNAME FROM ALL_USERS ORDER BY USERNAME");
        const QueryResult userRows = safeExecute(*db, userSql, cancel);
        if (userRows.cancelled || isCancelled(cancel))
            return {};
        if (userRows.error.isEmpty() && !userRows.rows.isEmpty()) {
            QHash<QString, MigrationSchemaSummary> map;
            QStringList orderedNames;
            for (const auto &row : userRows.rows) {
                const QString name = row.value(0).toString().trimmed();
                if (name.isEmpty() || isExcludedSystemSchema(k, name))
                    continue;
                MigrationSchemaSummary s;
                s.name = name;
                s.exists = true;
                map.insert(name, s);
                orderedNames.append(name);
            }

            const QueryResult objRows = safeExecute(
                *db,
                QStringLiteral("SELECT OWNER, "
                               "SUM(CASE WHEN OBJECT_TYPE = 'TABLE' THEN 1 ELSE 0 END), "
                               "COUNT(*) "
                               "FROM ALL_OBJECTS "
                               "WHERE OBJECT_TYPE IN ('TABLE','VIEW','MATERIALIZED VIEW','FUNCTION','PROCEDURE','TRIGGER','SEQUENCE','TYPE','PACKAGE') "
                               "GROUP BY OWNER"),
                cancel);
            if (objRows.error.isEmpty()) {
                for (const auto &row : objRows.rows) {
                    const QString owner = row.value(0).toString();
                    if (!map.contains(owner))
                        continue;
                    map[owner].tableCount += row.value(1).toInt();
                    map[owner].objectCount += row.value(2).toInt();
                }
            }

            QueryResult segRows = safeExecute(
                *db, QStringLiteral("SELECT OWNER, SUM(BYTES) FROM DBA_SEGMENTS GROUP BY OWNER"), cancel);
            if (!segRows.error.isEmpty()) {
                const QString currentUser = effectiveSchemaName(profile, {});
                const qint64 userBytes = scalarInt64(*db, QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM USER_SEGMENTS"), cancel, 0);
                if (userBytes > 0 && map.contains(currentUser))
                    map[currentUser].estimatedBytes = userBytes;
            } else {
                for (const auto &row : segRows.rows) {
                    const QString owner = row.value(0).toString();
                    if (map.contains(owner))
                        map[owner].estimatedBytes = row.value(1).toLongLong();
                }
            }

            for (const QString &name : orderedNames)
                schemas.push_back(map.value(name));
            if (!schemas.isEmpty())
                return schemas;
        }
    } else if (k == K::SQLServer) {
        const QueryResult schRows = safeExecute(*db, QStringLiteral("SELECT name FROM sys.schemas ORDER BY name"), cancel);
        if (schRows.cancelled || isCancelled(cancel))
            return {};
        if (schRows.error.isEmpty() && !schRows.rows.isEmpty()) {
            QHash<QString, MigrationSchemaSummary> map;
            QStringList orderedNames;
            for (const auto &row : schRows.rows) {
                const QString name = row.value(0).toString().trimmed();
                if (name.isEmpty() || isExcludedSystemSchema(k, name))
                    continue;
                MigrationSchemaSummary s;
                s.name = name;
                s.exists = true;
                map.insert(name, s);
                orderedNames.append(name);
            }

            const QueryResult objRows = safeExecute(
                *db,
                QStringLiteral("SELECT s.name, "
                               "SUM(CASE WHEN o.type = 'U' THEN 1 ELSE 0 END), "
                               "COUNT(*) "
                               "FROM sys.objects o JOIN sys.schemas s ON s.schema_id = o.schema_id "
                               "WHERE o.is_ms_shipped = 0 AND o.type IN ('U','V','FN','IF','TF','P','TR','SO') "
                               "GROUP BY s.name"),
                cancel);
            if (objRows.error.isEmpty()) {
                for (const auto &row : objRows.rows) {
                    const QString name = row.value(0).toString();
                    if (!map.contains(name))
                        continue;
                    map[name].tableCount += row.value(1).toInt();
                    map[name].objectCount += row.value(2).toInt();
                }
            }

            const QueryResult sizeRows = safeExecute(
                *db,
                QStringLiteral("SELECT s.name, COALESCE(SUM(a.total_pages) * 8192, 0) "
                               "FROM sys.tables t "
                               "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                               "JOIN sys.indexes i ON t.object_id = i.object_id "
                               "JOIN sys.partitions p ON i.object_id = p.object_id AND i.index_id = p.index_id "
                               "JOIN sys.allocation_units a ON p.partition_id = a.container_id "
                               "GROUP BY s.name"),
                cancel);
            if (sizeRows.error.isEmpty()) {
                for (const auto &row : sizeRows.rows) {
                    const QString name = row.value(0).toString();
                    if (map.contains(name))
                        map[name].estimatedBytes = row.value(1).toLongLong();
                }
            }

            for (const QString &name : orderedNames)
                schemas.push_back(map.value(name));
            if (!schemas.isEmpty())
                return schemas;
        }
    }

    return discoverViaLoadCatalog(*db, profile, cancel);
}

TargetSchemaInspection inspectTargetSchema(const ConnectionProfile &target, const QString &schema,
                                           const Cancellation &cancel) {
    if (isCancelled(cancel)) {
        TargetSchemaInspection inspection;
        inspection.schemaName = effectiveSchemaName(target, schema);
        return inspection;
    }
    // Connect without scoping to missing MySQL database so existence check succeeds even when DB doesn't exist.
    auto dbPtr = connectDatabase(scopedProfile(target, {}));
    return migration_detail::inspectTargetSchemaWithDb(*dbPtr, target, schema, cancel);
}

namespace migration_detail {
TargetSchemaInspection inspectTargetSchemaWithDb(Database &dbRef, const ConnectionProfile &target,
                                                 const QString &schema, const Cancellation &cancel) {
    TargetSchemaInspection inspection;
    const QString effective = effectiveSchemaName(target, schema);
    inspection.schemaName = effective;
    if (isCancelled(cancel))
        return inspection;

    const K k = target.driver;
    Database *db = &dbRef;

    if (isSqliteFamily(k)) {
        inspection.schemaName = effective.isEmpty() ? QStringLiteral("main") : effective;
        inspection.exists = true;
        inspection.canAutoCreate = false;
        const QueryResult res = safeExecute(
            *db,
            QStringLiteral("SELECT name FROM main.sqlite_master "
                           "WHERE name NOT LIKE 'sqlite_%' AND type IN ('table','view','trigger') ORDER BY name"),
            cancel);
        if (res.error.isEmpty()) {
            for (const auto &row : res.rows)
                inspection.existingObjects.append(row.value(0).toString());
        } else {
            inspection.existingObjects = collectQuickSchemaObjectNames(*db, target, inspection.schemaName, cancel);
        }
        inspection.existingObjectCount = inspection.existingObjects.size();
        inspection.detail = quesail::trText(QStringLiteral("SQLite 默认库 %1 已就绪，当前包含 %2 个对象"))
                                .arg(inspection.schemaName)
                                .arg(inspection.existingObjectCount);
        return inspection;
    }

    if (isMySqlFamily(k) || isAnalyticalMySql(k)) {
        inspection.canAutoCreate = !effective.isEmpty();
        if (!effective.isEmpty()) {
            inspection.createSchemaSql = QStringLiteral("CREATE DATABASE IF NOT EXISTS %1")
                                             .arg(quoteIdentifier(effective, k));
        }

        const QueryResult check = safeExecuteBoundOrLiteral(
            *db,
            QStringLiteral("SELECT SCHEMA_NAME FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = ?"),
            {effective},
            QStringLiteral("SELECT SCHEMA_NAME FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = %1")
                .arg(sqlSingleLiteral(effective)),
            cancel,
            {4, 16384, 1024});
        if (check.error.isEmpty()) {
            inspection.exists = !check.rows.isEmpty();
            if (inspection.exists) {
                const QueryResult tbls = safeExecuteBoundOrLiteral(
                    *db,
                    QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? ORDER BY TABLE_NAME"),
                    {effective},
                    QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE TABLE_SCHEMA = %1 ORDER BY TABLE_NAME")
                        .arg(sqlSingleLiteral(effective)),
                    cancel);
                if (tbls.error.isEmpty()) {
                    for (const auto &row : tbls.rows)
                        inspection.existingObjects.append(row.value(0).toString());
                }
                const QueryResult routines = safeExecuteBoundOrLiteral(
                    *db,
                    QStringLiteral("SELECT ROUTINE_NAME FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = ? ORDER BY ROUTINE_NAME"),
                    {effective},
                    QStringLiteral("SELECT ROUTINE_NAME FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = %1 ORDER BY ROUTINE_NAME")
                        .arg(sqlSingleLiteral(effective)),
                    cancel);
                if (routines.error.isEmpty()) {
                    for (const auto &row : routines.rows)
                        inspection.existingObjects.append(row.value(0).toString());
                }
                inspection.existingObjectCount = inspection.existingObjects.size();
                inspection.detail = quesail::trText(QStringLiteral("目标数据库 %1 已存在，包含 %2 个已有对象"))
                                        .arg(effective)
                                        .arg(inspection.existingObjectCount);
            } else {
                inspection.detail = quesail::trText(QStringLiteral("目标数据库 %1 尚不存在，可自动创建")).arg(effective);
            }
            return inspection;
        }
    } else if (isPostgresFamily(k)) {
        inspection.canAutoCreate = !effective.isEmpty();
        if (!effective.isEmpty()) {
            inspection.createSchemaSql = QStringLiteral("CREATE SCHEMA %1").arg(sqlDoubleQuoted(effective));
        }

        const QString ph = usesNativePostgres(k) ? QStringLiteral("$1") : QStringLiteral("?");
        const QueryResult check = safeExecuteBoundOrLiteral(
            *db, QStringLiteral("SELECT nspname FROM pg_catalog.pg_namespace WHERE nspname = %1").arg(ph), {effective},
            QStringLiteral("SELECT nspname FROM pg_catalog.pg_namespace WHERE nspname = %1").arg(sqlSingleLiteral(effective)),
            cancel, {4, 16384, 1024});
        if (check.error.isEmpty()) {
            inspection.exists = !check.rows.isEmpty();
            if (inspection.exists) {
                const QueryResult objs = safeExecuteBoundOrLiteral(
                    *db, QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace WHERE n.nspname = %1 AND c.relkind IN ('r','p','v','m','f','S') ORDER BY c.relname").arg(ph), {effective},
                    QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace WHERE n.nspname = %1 AND c.relkind IN ('r','p','v','m','f','S') ORDER BY c.relname").arg(sqlSingleLiteral(effective)), cancel);
                if (objs.error.isEmpty())
                    for (const auto &row : objs.rows) inspection.existingObjects.append(row.value(0).toString());
                const QueryResult procs = safeExecuteBoundOrLiteral(
                    *db, QStringLiteral("SELECT DISTINCT p.proname FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace WHERE n.nspname = %1 ORDER BY p.proname").arg(ph), {effective},
                    QStringLiteral("SELECT DISTINCT p.proname FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace WHERE n.nspname = %1 ORDER BY p.proname").arg(sqlSingleLiteral(effective)), cancel);
                if (procs.error.isEmpty()) {
                    for (const auto &row : procs.rows)
                        inspection.existingObjects.append(row.value(0).toString());
                }
                inspection.existingObjectCount = inspection.existingObjects.size();
                inspection.detail = quesail::trText(QStringLiteral("目标 Schema %1 已存在，包含 %2 个已有对象"))
                                        .arg(effective)
                                        .arg(inspection.existingObjectCount);
            } else {
                inspection.detail = quesail::trText(QStringLiteral("目标 Schema %1 尚不存在，可执行 CREATE SCHEMA 自动创建")).arg(effective);
            }
            return inspection;
        }
    } else if (k == K::SQLServer) {
        inspection.canAutoCreate = !effective.isEmpty();
        if (!effective.isEmpty()) {
            QString escapedForExec = quoteIdentifier(effective, K::SQLServer);
            escapedForExec.replace(QLatin1Char('\''), QStringLiteral("''"));
            inspection.createSchemaSql =
                QStringLiteral("IF NOT EXISTS (SELECT 1 FROM sys.schemas WHERE name = N%1) EXEC(N'CREATE SCHEMA %2')")
                    .arg(sqlSingleLiteral(effective), escapedForExec);
        }

        const QueryResult check = safeExecute(
            *db,
            QStringLiteral("SELECT name FROM sys.schemas WHERE name = N%1").arg(sqlSingleLiteral(effective)),
            cancel,
            {4, 16384, 1024});
        if (check.error.isEmpty()) {
            inspection.exists = !check.rows.isEmpty();
            if (inspection.exists) {
                const QueryResult objs = safeExecute(
                    *db,
                    QStringLiteral("SELECT o.name FROM sys.objects o JOIN sys.schemas s ON s.schema_id = o.schema_id "
                                   "WHERE s.name = N%1 AND o.is_ms_shipped = 0 AND o.type IN ('U','V','FN','IF','TF','P','TR','SO') "
                                   "ORDER BY o.name")
                        .arg(sqlSingleLiteral(effective)),
                    cancel);
                if (objs.error.isEmpty()) {
                    for (const auto &row : objs.rows)
                        inspection.existingObjects.append(row.value(0).toString());
                }
                inspection.existingObjectCount = inspection.existingObjects.size();
                inspection.detail = quesail::trText(QStringLiteral("目标 Schema %1 已存在，包含 %2 个已有对象"))
                                        .arg(effective)
                                        .arg(inspection.existingObjectCount);
            } else {
                inspection.detail = quesail::trText(QStringLiteral("目标 Schema %1 尚不存在，可自动创建")).arg(effective);
            }
            return inspection;
        }
    } else if (isOracleOrDameng(k)) {
        const bool isDm = (k == K::Dameng);
        inspection.canAutoCreate = isDm && !effective.isEmpty();
        if (isDm && !effective.isEmpty()) {
            inspection.createSchemaSql = QStringLiteral("CREATE SCHEMA %1").arg(sqlDoubleQuoted(effective));
        }

        const QString checkSql = isDm
                                     ? QStringLiteral("SELECT NAME FROM SYS.VSYSOBJECTS WHERE TYPE$='SCH' AND UPPER(NAME) = UPPER(%1)")
                                           .arg(sqlSingleLiteral(effective))
                                     : QStringLiteral("SELECT USERNAME FROM ALL_USERS WHERE USERNAME = UPPER(%1)")
                                           .arg(sqlSingleLiteral(effective));
        const QueryResult check = safeExecute(*db, checkSql, cancel, {4, 16384, 1024});
        if (check.error.isEmpty()) {
            inspection.exists = !check.rows.isEmpty();
            if (inspection.exists) {
                const QueryResult objs = safeExecute(
                    *db,
                    QStringLiteral("SELECT OBJECT_NAME FROM ALL_OBJECTS WHERE UPPER(OWNER) = UPPER(%1) "
                                   "AND OBJECT_TYPE IN ('TABLE','VIEW','MATERIALIZED VIEW','FUNCTION','PROCEDURE','SEQUENCE','PACKAGE','TYPE') "
                                   "ORDER BY OBJECT_NAME")
                        .arg(sqlSingleLiteral(effective)),
                    cancel);
                if (objs.error.isEmpty()) {
                    for (const auto &row : objs.rows)
                        inspection.existingObjects.append(row.value(0).toString());
                }
                inspection.existingObjectCount = inspection.existingObjects.size();
                inspection.detail = quesail::trText(QStringLiteral("目标模式 %1 已存在，包含 %2 个已有对象"))
                                        .arg(effective)
                                        .arg(inspection.existingObjectCount);
            } else {
                inspection.detail = isDm
                                        ? quesail::trText(QStringLiteral("目标模式 %1 尚不存在，可执行 CREATE SCHEMA 自动创建")).arg(effective)
                                        : quesail::trText(QStringLiteral("目标用户/模式 %1 不存在，Oracle 需由管理员预先创建用户并授权")).arg(effective);
            }
            return inspection;
        }
    }

    // Fallback via loadCatalog.
    const auto discovered = discoverViaLoadCatalog(*db, target, cancel);
    for (const auto &s : discovered) {
        if (s.name.compare(effective, Qt::CaseInsensitive) == 0) {
            inspection.exists = true;
            break;
        }
    }
    if (inspection.exists) {
        inspection.existingObjects = collectQuickSchemaObjectNames(*db, target, effective, cancel);
        inspection.existingObjectCount = inspection.existingObjects.size();
        inspection.detail = quesail::trText(QStringLiteral("目标 Schema %1 已存在，包含 %2 个已有对象"))
                                .arg(effective)
                                .arg(inspection.existingObjectCount);
    } else {
        inspection.canAutoCreate = !effective.isEmpty() && !isOracleFamily(k);
        if (inspection.canAutoCreate)
            inspection.createSchemaSql = QStringLiteral("CREATE SCHEMA %1").arg(sqlDoubleQuoted(effective));
        inspection.detail = quesail::trText(QStringLiteral("目标 Schema %1 尚不存在")).arg(effective);
    }
    return inspection;
}
} // namespace migration_detail

QString ensureTargetSchemaExists(const ConnectionProfile &target, const QString &schema,
                                 const Cancellation &cancel) {
    if (isCancelled(cancel))
        return QStringLiteral("操作已取消");

    const TargetSchemaInspection inspection = inspectTargetSchema(target, schema, cancel);
    if (isCancelled(cancel))
        return QStringLiteral("操作已取消");
    if (inspection.exists)
        return {};

    if (!inspection.canAutoCreate || inspection.createSchemaSql.trimmed().isEmpty()) {
        return inspection.detail.isEmpty()
                   ? quesail::trText(QStringLiteral("目标 Schema %1 不存在且当前方言不支持自动创建")).arg(inspection.schemaName)
                   : inspection.detail;
    }

    try {
        auto db = connectDatabase(scopedProfile(target, {}));
        const QueryResult res = db->executeDefinition(inspection.createSchemaSql, {}, cancel);
        if (res.cancelled || isCancelled(cancel))
            return QStringLiteral("操作已取消");
        if (!res.error.isEmpty())
            return res.error;
    } catch (const std::exception &e) {
        return QString::fromUtf8(e.what());
    }
    return {};
}

QVector<CircularDependencyCycle> detectCircularForeignKeys(const QVector<TableDefinition> &tables) {
    QVector<CircularDependencyCycle> cycles;
    if (tables.size() < 2)
        return cycles;

    QHash<QString, QString> keyToDisplay;
    for (const TableDefinition &tbl : tables) {
        const QString rawName =
            tbl.node.object.trimmed().isEmpty() ? tbl.node.name.trimmed() : tbl.node.object.trimmed();
        if (rawName.isEmpty())
            continue;
        const QString key = rawName.toCaseFolded();
        if (!keyToDisplay.contains(key))
            keyToDisplay.insert(key, rawName);
    }
    if (keyToDisplay.size() < 2)
        return cycles;

    QStringList nodeKeys = keyToDisplay.keys();
    std::sort(nodeKeys.begin(), nodeKeys.end());

    const int n = nodeKeys.size();
    QHash<QString, int> keyToIndex;
    keyToIndex.reserve(n);
    for (int i = 0; i < n; ++i)
        keyToIndex.insert(nodeKeys[i], i);

    QVector<QVector<int>> adj(n);
    for (const TableDefinition &tbl : tables) {
        const QString rawName =
            tbl.node.object.trimmed().isEmpty() ? tbl.node.name.trimmed() : tbl.node.object.trimmed();
        const int u = keyToIndex.value(rawName.toCaseFolded(), -1);
        if (u < 0)
            continue;
        for (const TableObject &obj : tbl.objects) {
            if (obj.kind != TableObjectKind::ForeignKey)
                continue;
            const QString refName = obj.referenceTable.trimmed();
            if (refName.isEmpty())
                continue;
            const int v = keyToIndex.value(refName.toCaseFolded(), -1);
            if (v >= 0 && v != u && !adj[u].contains(v))
                adj[u].push_back(v);
        }
    }
    for (int u = 0; u < n; ++u)
        std::sort(adj[u].begin(), adj[u].end());

    QVector<int> color(n, 0);
    QVector<int> stack;
    QVector<int> posInStack(n, -1);
    QSet<QString> seenCycleKeys;

    struct CycleRecord {
        QVector<int> nodes;
        QString sortKey;
    };
    QVector<CycleRecord> found;

    auto dfs = [&](auto &self, int u) -> void {
        color[u] = 1;
        posInStack[u] = stack.size();
        stack.push_back(u);

        for (int v : adj[u]) {
            if (color[v] == 1) {
                const int startPos = posInStack[v];
                if (startPos >= 0 && startPos < stack.size()) {
                    const int len = stack.size() - startPos;
                    if (len >= 2) {
                        int minOffset = 0;
                        for (int i = 1; i < len; ++i) {
                            if (stack[startPos + i] < stack[startPos + minOffset])
                                minOffset = i;
                        }
                        QVector<int> rotated;
                        rotated.reserve(len);
                        QStringList keyParts;
                        keyParts.reserve(len);
                        for (int i = 0; i < len; ++i) {
                            const int nodeIdx = stack[startPos + ((minOffset + i) % len)];
                            rotated.push_back(nodeIdx);
                            keyParts.push_back(nodeKeys[nodeIdx]);
                        }
                        const QString canonicalKey = keyParts.join(QChar(0x1f));
                        if (!seenCycleKeys.contains(canonicalKey)) {
                            seenCycleKeys.insert(canonicalKey);
                            found.push_back({rotated, canonicalKey});
                        }
                    }
                }
            } else if (color[v] == 0) {
                self(self, v);
            }
        }

        stack.pop_back();
        posInStack[u] = -1;
        color[u] = 2;
    };

    for (int i = 0; i < n; ++i) {
        if (color[i] == 0 && !adj[i].isEmpty())
            dfs(dfs, i);
    }

    std::sort(found.begin(), found.end(), [](const CycleRecord &a, const CycleRecord &b) {
        if (a.nodes.size() != b.nodes.size())
            return a.nodes.size() < b.nodes.size();
        return a.sortKey < b.sortKey;
    });

    cycles.reserve(found.size());
    for (const CycleRecord &rec : found) {
        CircularDependencyCycle cycle;
        cycle.tables.reserve(rec.nodes.size());
        for (int nodeIdx : rec.nodes)
            cycle.tables.push_back(keyToDisplay.value(nodeKeys[nodeIdx]));
        if (!cycle.tables.isEmpty()) {
            QStringList chain = cycle.tables;
            chain.push_back(cycle.tables.first());
            cycle.detail = quesail::trText(QStringLiteral("循环外键链: %1")).arg(chain.join(QStringLiteral(" -> ")));
        }
        cycles.push_back(std::move(cycle));
    }

    return cycles;
}

SourceDatabasePortrait collectSourcePortrait(const ConnectionProfile &source, const QStringList &schemas,
                                             DatabaseKind targetKind, const Cancellation &cancel) {
    SourceDatabasePortrait portrait;
    portrait.databaseKind = source.driver;
    if (isCancelled(cancel))
        return portrait;

    const ConnectionProfile baseProfile = scopedProfile(source, {});
    auto baseDb = connectDatabase(baseProfile);

    const ServerMeta meta = readServerMetadata(*baseDb, baseProfile, cancel);
    portrait.version = meta.version;
    portrait.charset = meta.charset;
    portrait.collation = meta.collation;
    portrait.instanceName = meta.instanceName;

    QStringList selectedSchemas;
    for (const QString &s : schemas) {
        const QString trimmed = s.trimmed();
        if (!trimmed.isEmpty() && !selectedSchemas.contains(trimmed, Qt::CaseInsensitive))
            selectedSchemas.append(trimmed);
    }
    if (selectedSchemas.isEmpty()) {
        const auto discovered = discoverMigrationSchemas(source, cancel);
        for (const auto &s : discovered)
            selectedSchemas.append(s.name);
        if (selectedSchemas.isEmpty()) {
            const QString defSchema = effectiveSchemaName(source, {});
            if (!defSchema.isEmpty())
                selectedSchemas.append(defSchema);
        }
    }

    QVector<SourceTablePortrait> allTables;
    QVector<TableDefinition> inspectedDefs;
    QHash<QString, QString> tableSchemaByFoldedName;
    QSet<QString> triggeredTableKeys;
    QSet<QString> seenRiskKeys;

    auto addRisk = [&](const CompatibilityRiskItem &item) {
        const QString key = item.schema.toCaseFolded() + QLatin1Char('|') +
                            QString::number(static_cast<int>(item.kind)) + QLatin1Char('|') +
                            item.objectName.toCaseFolded() + QLatin1Char('|') + item.riskCategory;
        if (!seenRiskKeys.contains(key)) {
            seenRiskKeys.insert(key);
            portrait.compatibilityRisks.push_back(item);
        }
    };

    const bool heterogeneous = (targetKind != K::Unknown && targetKind != source.driver);

    for (const QString &schemaName : selectedSchemas) {
        if (isCancelled(cancel))
            break;

        const ConnectionProfile schemaProfile = scopedProfile(source, schemaName);
        std::unique_ptr<Database> scopedHolder;
        Database *activeDb = baseDb.get();
        if (isMySqlFamily(source.driver) && schemaName != baseProfile.database) {
            scopedHolder = connectDatabase(schemaProfile);
            activeDb = scopedHolder.get();
        }

        MigrationSchemaSummary schemaSummary;
        schemaSummary.name = schemaName;
        schemaSummary.exists = true;

        const CatalogNode schemaNode = makeSchemaNode(schemaProfile, schemaName);

        // Discover tables via loadCatalog (and verify sqlite_master for SQLite).
        const CatalogResult tableCat = loadCatalog(*activeDb, schemaProfile,
                                                   makeFolderNode(schemaNode, QStringLiteral("tables")), cancel);
        if (tableCat.cancelled || isCancelled(cancel))
            break;
        if (!tableCat.error.isEmpty())
            portrait.warnings << quesail::trText(QStringLiteral("读取 Schema %1 表目录失败：%2")).arg(schemaName, tableCat.error);
        if (tableCat.truncated)
            portrait.warnings << quesail::trText(QStringLiteral("Schema %1 表目录超出单次读取上限，部分表可能未统计")).arg(schemaName);

        QVector<CatalogNode> tableNodes;
        QSet<QString> seenTableNames;
        for (const auto &node : tableCat.nodes) {
            if (node.kind == QLatin1String("table")) {
                tableNodes.push_back(node);
                seenTableNames.insert(node.object.toCaseFolded());
            }
        }

        // For SQLite, supplement table list directly from sqlite_master if needed.
        QHash<QString, QString> sqliteTableSql;
        QHash<QString, QString> sqliteTriggerToTable;
        QStringList sqliteExtraViews;
        QStringList sqliteExtraTriggers;
        if (isSqliteFamily(source.driver)) {
            const QueryResult masterRows = safeExecute(
                *activeDb,
                QStringLiteral("SELECT type, name, tbl_name, sql FROM main.sqlite_master "
                               "WHERE name NOT LIKE 'sqlite_%' ORDER BY type, name"),
                cancel);
            if (masterRows.error.isEmpty()) {
                for (const auto &row : masterRows.rows) {
                    const QString type = row.value(0).toString().toLower();
                    const QString objName = row.value(1).toString();
                    const QString tblName = row.value(2).toString();
                    const QString sql = row.value(3).toString();
                    if (type == QLatin1String("table")) {
                        sqliteTableSql.insert(objName.toCaseFolded(), sql);
                        if (!seenTableNames.contains(objName.toCaseFolded())) {
                            CatalogNode extra = schemaNode;
                            extra.kind = QStringLiteral("table");
                            extra.name = objName;
                            extra.object = objName;
                            tableNodes.push_back(extra);
                            seenTableNames.insert(objName.toCaseFolded());
                        }
                    } else if (type == QLatin1String("view")) {
                        sqliteExtraViews.append(objName);
                    } else if (type == QLatin1String("trigger")) {
                        sqliteExtraTriggers.append(objName);
                        if (!tblName.isEmpty())
                            sqliteTriggerToTable.insert(objName, tblName);
                    }
                }
            }
        }

        // Collect triggers first / alongside so triggeredTables is completely accurate.
        QSet<QString> tableNamesWithTriggers;
        for (auto it = sqliteTriggerToTable.cbegin(); it != sqliteTriggerToTable.cend(); ++it)
            tableNamesWithTriggers.insert(it.value().toCaseFolded());

        auto recordTriggersFromSql = [&](const QString &sql) {
            const QueryResult trRows = safeExecute(*activeDb, sql, cancel);
            if (trRows.error.isEmpty()) {
                int count = 0;
                for (const auto &row : trRows.rows) {
                    const QString trigName = row.value(0).toString().trimmed();
                    const QString tblName = row.value(1).toString().trimmed();
                    if (trigName.isEmpty())
                        continue;
                    ++count;
                    if (!tblName.isEmpty())
                        tableNamesWithTriggers.insert(tblName.toCaseFolded());
                    if (heterogeneous) {
                        addRisk({schemaName, trigName, MigrationObjectKind::Trigger,
                                 QStringLiteral("触发器跨库语法差异"),
                                 quesail::trText(QStringLiteral("触发器 %1 的事件绑定与过程脚本在目标方言 %2 中需调整语法"))
                                     .arg(trigName, databaseKindName(targetKind)),
                                 QStringLiteral("AI 辅助")});
                    }
                }
                return count;
            }
            return -1;
        };

        int schemaTriggerCount = 0;
        if (isSqliteFamily(source.driver)) {
            schemaTriggerCount = sqliteExtraTriggers.size();
            if (heterogeneous) {
                for (const QString &trigName : sqliteExtraTriggers) {
                    addRisk({schemaName, trigName, MigrationObjectKind::Trigger,
                             QStringLiteral("触发器跨库语法差异"),
                             quesail::trText(QStringLiteral("SQLite 触发器 %1 需重写为 %2 触发器语法"))
                                 .arg(trigName, databaseKindName(targetKind)),
                             QStringLiteral("AI 辅助")});
                }
            }
        } else if (isMySqlFamily(source.driver)) {
            const int cnt = recordTriggersFromSql(
                QStringLiteral("SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE FROM information_schema.TRIGGERS "
                               "WHERE TRIGGER_SCHEMA = %1 ORDER BY TRIGGER_NAME")
                    .arg(sqlSingleLiteral(schemaName)));
            if (cnt >= 0)
                schemaTriggerCount = cnt;
        } else if (isPostgresFamily(source.driver)) {
            const int cnt = recordTriggersFromSql(
                QStringLiteral("SELECT t.tgname, c.relname FROM pg_catalog.pg_trigger t "
                               "JOIN pg_catalog.pg_class c ON c.oid = t.tgrelid "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = %1 AND NOT t.tgisinternal ORDER BY t.tgname")
                    .arg(sqlSingleLiteral(schemaName)));
            if (cnt >= 0)
                schemaTriggerCount = cnt;
        } else if (source.driver == K::SQLServer) {
            const int cnt = recordTriggersFromSql(
                QStringLiteral("SELECT tr.name, OBJECT_NAME(tr.parent_id) FROM sys.triggers tr "
                               "JOIN sys.objects o ON o.object_id = tr.parent_id "
                               "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                               "WHERE s.name = N%1 AND tr.is_ms_shipped = 0 ORDER BY tr.name")
                    .arg(sqlSingleLiteral(schemaName)));
            if (cnt >= 0)
                schemaTriggerCount = cnt;
        } else if (isOracleOrDameng(source.driver)) {
            const int cnt = recordTriggersFromSql(
                QStringLiteral("SELECT TRIGGER_NAME, TABLE_NAME FROM ALL_TRIGGERS WHERE UPPER(OWNER) = UPPER(%1) ORDER BY TRIGGER_NAME")
                    .arg(sqlSingleLiteral(schemaName)));
            if (cnt >= 0)
                schemaTriggerCount = cnt;
        }

        if (schemaTriggerCount == 0 && !isSqliteFamily(source.driver)) {
            const CatalogResult trigCat = loadCatalog(*activeDb, schemaProfile,
                                                      makeFolderNode(schemaNode, QStringLiteral("triggers")), cancel);
            if (trigCat.error.isEmpty() && !trigCat.cancelled) {
                for (const auto &tr : trigCat.nodes) {
                    if (tr.kind != QLatin1String("trigger"))
                        continue;
                    ++schemaTriggerCount;
                    if (!tr.key.isEmpty())
                        tableNamesWithTriggers.insert(tr.key.toCaseFolded());
                    if (heterogeneous) {
                        addRisk({schemaName, tr.name, MigrationObjectKind::Trigger,
                                 QStringLiteral("触发器跨库语法差异"),
                                 quesail::trText(QStringLiteral("触发器 %1 跨方言迁移需验证目标触发语法")).arg(tr.name),
                                 QStringLiteral("AI 辅助")});
                    }
                }
            }
        }
        portrait.objectCounts[MigrationObjectKind::Trigger] += schemaTriggerCount;
        schemaSummary.objectCount += schemaTriggerCount;

        // Inspect each table thoroughly (prefetch via batched er::reverse when available).
        const auto prefetchedDefs = er::prefetchTableDefinitionsByName(*activeDb, schemaProfile, schemaName, tableNodes, cancel);
        for (const auto &tblNode : tableNodes) {
            if (isCancelled(cancel)) break;
            TableDefinition def;
            const auto pfIt = prefetchedDefs.constFind(tblNode.object);
            if (pfIt != prefetchedDefs.cend()) { def = pfIt.value(); def.node = tblNode; }
            else try { def = readTableDefinition(*activeDb, schemaProfile, tblNode, cancel, true); }
            catch (const std::exception &e) { portrait.warnings << quesail::trText(QStringLiteral("读取表 %1.%2 定义失败：%3")).arg(schemaName, tblNode.object, QString::fromUtf8(e.what())); }
            if (def.node.object.isEmpty()) def.node = tblNode;
            inspectedDefs.push_back(def);

            SourceTablePortrait tp;
            tp.schema = schemaName;
            tp.name = tblNode.object.isEmpty() ? tblNode.name : tblNode.object;
            if (!tp.name.isEmpty() && !tableSchemaByFoldedName.contains(tp.name.toCaseFolded()))
                tableSchemaByFoldedName.insert(tp.name.toCaseFolded(), schemaName);

            // Row count via SELECT COUNT(*), falling back to catalog metadata.
            const QString qualified = tableQualifiedName(schemaProfile, tblNode);
            qint64 exactRows = scalarInt64(*activeDb, QStringLiteral("SELECT COUNT(*) FROM ") + qualified, cancel, -1);
            if (exactRows < 0)
                exactRows = tblNode.tableProperties.value(QStringLiteral("TABLE_ROWS")).toLongLong();
            tp.rowCount = qMax<qint64>(0, exactRows);

            // Size estimate from engine metadata or row * width heuristic.
            qint64 metaBytes = tblNode.tableProperties.value(QStringLiteral("sizeBytes")).toLongLong();
            if (metaBytes <= 0)
                metaBytes = tblNode.tableProperties.value(QStringLiteral("dataLength")).toLongLong();
            if (metaBytes <= 0) {
                const qint64 dataLen = tblNode.tableProperties.value(QStringLiteral("DATA_LENGTH")).toLongLong();
                const qint64 idxLen = tblNode.tableProperties.value(QStringLiteral("INDEX_LENGTH")).toLongLong();
                metaBytes = dataLen + idxLen;
            }
            if (metaBytes <= 0 && isPostgresFamily(source.driver)) {
                metaBytes = scalarInt64(
                    *activeDb,
                    QStringLiteral("SELECT pg_total_relation_size(c.oid) FROM pg_catalog.pg_class c "
                                   "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                   "WHERE n.nspname = %1 AND c.relname = %2")
                        .arg(sqlSingleLiteral(schemaName), sqlSingleLiteral(tp.name)),
                    cancel, 0);
            }
            if (metaBytes <= 0 && tp.rowCount > 0) {
                const qint64 rowBytes = qMax<qint64>(32, static_cast<qint64>(def.columns.size()) * 24);
                metaBytes = tp.rowCount * rowBytes;
            }
            tp.sizeBytes = qMax<qint64>(0, metaBytes);

            // Primary key detection.
            bool hasPk = !def.primaryKeyName.trimmed().isEmpty();
            if (!hasPk) {
                for (const auto &col : def.columns) {
                    if (col.primaryKey > 0) {
                        hasPk = true;
                        break;
                    }
                }
            }
            tp.hasPrimaryKey = hasPk;

            // LOB columns detection.
            for (const auto &col : def.columns) {
                if (isLobColumnType(col.type)) {
                    tp.hasLob = true;
                    tp.lobColumns.append(col.name);
                }
            }

            // Partitioned table detection.
            const QString rawSqlForCheck = !def.rawSql.isEmpty()
                                               ? def.rawSql
                                               : sqliteTableSql.value(tp.name.toCaseFolded());
            const QString createOpts = tblNode.tableProperties.value(QStringLiteral("CREATE_OPTIONS")).toString();
            if (tblNode.tableProperties.value(QStringLiteral("partitioned")).toBool() ||
                createOpts.contains(QStringLiteral("partitioned"), Qt::CaseInsensitive) ||
                rawSqlForCheck.contains(QRegularExpression(QStringLiteral("\\bPARTITION\\s+BY\\b"),
                                                           QRegularExpression::CaseInsensitiveOption))) {
                tp.isPartitioned = true;
            }

            // Trigger detection (table objects + schema trigger map).
            bool hasTrig = tableNamesWithTriggers.contains(tp.name.toCaseFolded());
            if (!hasTrig) {
                for (const auto &obj : def.objects) {
                    if (obj.kind == TableObjectKind::Trigger) {
                        hasTrig = true;
                        break;
                    }
                }
            }
            tp.hasTrigger = hasTrig;

            // Compatibility risks on table & column identifiers / types.
            if (targetKind != K::Unknown && isTargetSqlReservedWord(tp.name, targetKind)) {
                addRisk({schemaName, tp.name, MigrationObjectKind::Table,
                         QStringLiteral("表名保留字冲突"),
                         quesail::trText(QStringLiteral("表名 %1 为目标数据库 %2 的 SQL 保留字，迁移 DDL 需加引号或重命名"))
                             .arg(tp.name, databaseKindName(targetKind)),
                         QStringLiteral("需人工")});
            }

            for (const auto &col : def.columns) {
                if (targetKind != K::Unknown && isTargetSqlReservedWord(col.name, targetKind)) {
                    addRisk({schemaName, tp.name + QLatin1Char('.') + col.name, MigrationObjectKind::Table,
                             QStringLiteral("字段保留字冲突"),
                             quesail::trText(QStringLiteral("字段 %1.%2 为目标数据库 %3 的 SQL 保留字"))
                                 .arg(tp.name, col.name, databaseKindName(targetKind)),
                             QStringLiteral("需人工")});
                }

                if (heterogeneous && !col.type.trimmed().isEmpty()) {
                    const QString mapped = mapColumnTypeBetweenDialects(col.type, source.driver, targetKind);
                    const QString primaryKw = extractPrimaryTypeKeyword(col.type);
                    const int len = parseTypeLength(col.type);

                    if (primaryKw == QLatin1String("ENUM") || primaryKw == QLatin1String("SET") ||
                        col.type.contains(QStringLiteral("[]")) || primaryKw == QLatin1String("ARRAY") ||
                        primaryKw == QLatin1String("HSTORE") || primaryKw == QLatin1String("TSVECTOR") ||
                        primaryKw == QLatin1String("GEOMETRY") || primaryKw == QLatin1String("GEOGRAPHY") ||
                        primaryKw == QLatin1String("HIERARCHYID") || primaryKw == QLatin1String("SQL_VARIANT") ||
                        primaryKw == QLatin1String("ANYDATA") || primaryKw == QLatin1String("BFILE") ||
                        primaryKw == QLatin1String("LONG RAW") || primaryKw == QLatin1String("INET") ||
                        primaryKw == QLatin1String("CIDR") || primaryKw == QLatin1String("MACADDR") ||
                        primaryKw == QLatin1String("MONEY") || primaryKw == QLatin1String("SMALLMONEY") ||
                        primaryKw == QLatin1String("XML") || primaryKw == QLatin1String("XMLTYPE")) {
                        addRisk({schemaName, tp.name + QLatin1Char('.') + col.name, MigrationObjectKind::Table,
                                 QStringLiteral("专有/复杂数据类型"),
                                 quesail::trText(QStringLiteral("字段类型 %1 在 %2 中无完全等价类型（映射建议：%3）"))
                                     .arg(col.type, databaseKindName(targetKind), mapped),
                                 QStringLiteral("需人工")});
                    } else if ((primaryKw == QLatin1String("JSON") || primaryKw == QLatin1String("JSONB")) &&
                               !targetSupportsJsonNatively(targetKind)) {
                        addRisk({schemaName, tp.name + QLatin1Char('.') + col.name, MigrationObjectKind::Table,
                                 QStringLiteral("JSON 类型降级映射"),
                                 quesail::trText(QStringLiteral("目标方言 %1 不支持原生 JSON/JSONB，将转换为 %2"))
                                     .arg(databaseKindName(targetKind), mapped),
                                 QStringLiteral("自动转换")});
                    } else if (len > 4000 && (primaryKw == QLatin1String("VARCHAR") ||
                                              primaryKw == QLatin1String("NVARCHAR") ||
                                              primaryKw == QLatin1String("VARCHAR2"))) {
                        addRisk({schemaName, tp.name + QLatin1Char('.') + col.name, MigrationObjectKind::Table,
                                 QStringLiteral("超长字符串截断风险"),
                                 quesail::trText(QStringLiteral("源类型 %1 超过 4000 长度限制，目标 %2 将自动映射为 %3"))
                                     .arg(col.type, databaseKindName(targetKind), mapped),
                                 QStringLiteral("自动转换")});
                    } else if (isLobColumnType(col.type) &&
                               mapped.compare(col.type.trimmed(), Qt::CaseInsensitive) != 0) {
                        addRisk({schemaName, tp.name + QLatin1Char('.') + col.name, MigrationObjectKind::Table,
                                 QStringLiteral("大对象 LOB 类型映射"),
                                 quesail::trText(QStringLiteral("大对象字段 %1 将自动映射为 %2")).arg(col.type, mapped),
                                 QStringLiteral("自动转换")});
                    }
                }

                if (heterogeneous && !col.generatedExpression.trimmed().isEmpty()) {
                    addRisk({schemaName, tp.name + QLatin1Char('.') + col.name, MigrationObjectKind::Table,
                             QStringLiteral("生成列表达式差异"),
                             quesail::trText(QStringLiteral("虚拟/生成列表达式（%1）在目标库将转为普通列或需改写表达式"))
                                 .arg(col.generatedExpression.left(80)),
                             QStringLiteral("自动转换")});
                }
            }

            // Accumulate totals and specialized lists.
            portrait.objectCounts[MigrationObjectKind::Table] += 1;
            schemaSummary.tableCount += 1;
            schemaSummary.objectCount += 1;
            schemaSummary.estimatedBytes += tp.sizeBytes;
            portrait.totalEstimatedBytes += tp.sizeBytes;
            portrait.totalEstimatedRows += tp.rowCount;

            allTables.push_back(tp);
            if (tp.hasLob)
                portrait.lobTables.push_back(tp);
            if (tp.isPartitioned)
                portrait.partitionedTables.push_back(tp);
            if (!tp.hasPrimaryKey)
                portrait.noPrimaryKeyTables.push_back(tp);
            if (tp.hasTrigger) {
                const QString key = schemaName.toCaseFolded() + QLatin1Char('|') + tp.name.toCaseFolded();
                if (!triggeredTableKeys.contains(key)) {
                    triggeredTableKeys.insert(key);
                    portrait.triggeredTables.push_back(tp);
                }
            }
        }

        // Helper for remaining schema-level object folders.
        auto scanFolder = [&](const QString &folderKind, MigrationObjectKind mKind,
                              const QString &riskCat, const QString &handling) {
            if (isCancelled(cancel))
                return;
            const CatalogResult cat = loadCatalog(*activeDb, schemaProfile,
                                                  makeFolderNode(schemaNode, folderKind), cancel);
            if (cat.cancelled || isCancelled(cancel) || !cat.error.isEmpty())
                return;
            int cnt = 0;
            for (const auto &node : cat.nodes) {
                if (node.kind == QLatin1String("builtin") || node.kind == QLatin1String("note"))
                    continue;
                ++cnt;
                if (heterogeneous) {
                    QString effectiveHandling = handling;
                    if (mKind == MigrationObjectKind::Sequence && !targetSupportsSequencesNatively(targetKind))
                        effectiveHandling = QStringLiteral("需人工");
                    addRisk({schemaName, node.name, mKind, riskCat,
                             quesail::trText(QStringLiteral("%1 %2 从 %3 迁移至 %4 时可能涉及语法或语义差异"))
                                 .arg(migrationObjectKindLabel(mKind), node.name,
                                      databaseKindName(source.driver), databaseKindName(targetKind)),
                             effectiveHandling});
                }
            }
            portrait.objectCounts[mKind] += cnt;
            schemaSummary.objectCount += cnt;
        };

        // Views (use sqlite_master count if loadCatalog returned none or to avoid missing views).
        if (isSqliteFamily(source.driver) && !sqliteExtraViews.isEmpty()) {
            portrait.objectCounts[MigrationObjectKind::View] += sqliteExtraViews.size();
            schemaSummary.objectCount += sqliteExtraViews.size();
            if (heterogeneous) {
                for (const QString &vName : sqliteExtraViews) {
                    addRisk({schemaName, vName, MigrationObjectKind::View,
                             QStringLiteral("视图方言函数差异"),
                             quesail::trText(QStringLiteral("视图 %1 的查询表达式在目标方言 %2 中可能需要调整函数或引号"))
                                 .arg(vName, databaseKindName(targetKind)),
                             QStringLiteral("自动转换")});
                }
            }
        } else {
            scanFolder(QStringLiteral("views"), MigrationObjectKind::View,
                       QStringLiteral("视图方言函数差异"), QStringLiteral("自动转换"));
        }

        scanFolder(QStringLiteral("materializedViews"), MigrationObjectKind::MaterializedView,
                   QStringLiteral("物化视图刷新机制差异"), QStringLiteral("AI 辅助"));
        scanFolder(QStringLiteral("functions"), MigrationObjectKind::Function,
                   QStringLiteral("函数过程式语法差异"), QStringLiteral("AI 辅助"));
        scanFolder(QStringLiteral("procedures"), MigrationObjectKind::Procedure,
                   QStringLiteral("存储过程语法差异"), QStringLiteral("AI 辅助"));
        scanFolder(QStringLiteral("sequences"), MigrationObjectKind::Sequence,
                   QStringLiteral("序列语法差异"), QStringLiteral("自动转换"));
        scanFolder(QStringLiteral("types"), MigrationObjectKind::Type,
                   QStringLiteral("自定义类型兼容性"), QStringLiteral("需人工"));
        scanFolder(QStringLiteral("packages"), MigrationObjectKind::Package,
                   QStringLiteral("程序包结构兼容"), QStringLiteral("AI 辅助"));

        // DBLink discovery for Oracle/Dameng or PG foreign servers.
        int dbLinkCount = 0;
        if (isOracleOrDameng(source.driver)) {
            const QueryResult linkRows = safeExecute(
                *activeDb,
                QStringLiteral("SELECT DB_LINK FROM ALL_DB_LINKS WHERE UPPER(OWNER) IN (UPPER(%1), 'PUBLIC') ORDER BY DB_LINK")
                    .arg(sqlSingleLiteral(schemaName)),
                cancel);
            if (linkRows.error.isEmpty()) {
                for (const auto &row : linkRows.rows) {
                    const QString linkName = row.value(0).toString().trimmed();
                    if (linkName.isEmpty())
                        continue;
                    ++dbLinkCount;
                    if (heterogeneous) {
                        addRisk({schemaName, linkName, MigrationObjectKind::DbLink,
                                 QStringLiteral("外部数据库链接重构"),
                                 quesail::trText(QStringLiteral("DBLink %1 在目标库 %2 中需人工重建为对应外部连接/FDW"))
                                     .arg(linkName, databaseKindName(targetKind)),
                                 QStringLiteral("需人工")});
                    }
                }
            }
        } else if (isPostgresFamily(source.driver)) {
            const QueryResult fdwRows = safeExecute(
                *activeDb, QStringLiteral("SELECT srvname FROM pg_catalog.pg_foreign_server ORDER BY srvname"), cancel);
            if (fdwRows.error.isEmpty()) {
                for (const auto &row : fdwRows.rows) {
                    const QString srvName = row.value(0).toString().trimmed();
                    if (srvName.isEmpty())
                        continue;
                    ++dbLinkCount;
                    if (heterogeneous) {
                        addRisk({schemaName, srvName, MigrationObjectKind::DbLink,
                                 QStringLiteral("外部服务器连接重构"),
                                 quesail::trText(QStringLiteral("FDW 外部服务器 %1 需在目标库人工重新配置")).arg(srvName),
                                 QStringLiteral("需人工")});
                    }
                }
            }
        }
        portrait.objectCounts[MigrationObjectKind::DbLink] += dbLinkCount;
        schemaSummary.objectCount += dbLinkCount;

        portrait.schemas.push_back(schemaSummary);
    }

    auto sortBySizeDesc = [](const SourceTablePortrait &a, const SourceTablePortrait &b) {
        if (a.sizeBytes != b.sizeBytes)
            return a.sizeBytes > b.sizeBytes;
        if (a.rowCount != b.rowCount)
            return a.rowCount > b.rowCount;
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    };

    std::sort(allTables.begin(), allTables.end(), sortBySizeDesc);
    const int topCount = qMin(10, allTables.size());
    portrait.topLargestTables.reserve(topCount);
    for (int i = 0; i < topCount; ++i)
        portrait.topLargestTables.push_back(allTables[i]);

    std::sort(portrait.lobTables.begin(), portrait.lobTables.end(), sortBySizeDesc);
    std::sort(portrait.partitionedTables.begin(), portrait.partitionedTables.end(), sortBySizeDesc);
    std::sort(portrait.noPrimaryKeyTables.begin(), portrait.noPrimaryKeyTables.end(), sortBySizeDesc);
    std::sort(portrait.triggeredTables.begin(), portrait.triggeredTables.end(), sortBySizeDesc);

    portrait.circularFkTables = detectCircularForeignKeys(inspectedDefs);
    for (const CircularDependencyCycle &cycle : portrait.circularFkTables) {
        const QString firstSchema =
            !cycle.tables.isEmpty()
                ? tableSchemaByFoldedName.value(cycle.tables.first().toCaseFolded(), selectedSchemas.value(0))
                : selectedSchemas.value(0);
        addRisk({firstSchema,
                 cycle.tables.join(QStringLiteral(" -> ")),
                 MigrationObjectKind::Table,
                 QStringLiteral("外键循环依赖"),
                 cycle.detail,
                 QStringLiteral("自动转换（S4/S6 拆分延后加外键）")});
    }

    return portrait;
}

TargetDatabasePortrait collectTargetPortrait(const ConnectionProfile &target, const QString &targetSchema,
                                             const SourceDatabasePortrait *sourcePortrait,
                                             double indexOverheadFactor, const Cancellation &cancel) {
    TargetDatabasePortrait out;
    out.databaseKind = target.driver;
    const double effectiveFactor = qMax(1.0, indexOverheadFactor);
    out.indexOverheadFactor = effectiveFactor;
    out.sourceEstimatedBytes = sourcePortrait ? qMax<qint64>(0, sourcePortrait->totalEstimatedBytes) : 0;
    out.estimatedRequiredBytes = qRound64(static_cast<double>(out.sourceEstimatedBytes) * effectiveFactor);

    if (isCancelled(cancel)) {
        out.spaceStatus = QStringLiteral("警告");
        out.detail = QStringLiteral("目标库画像采集已取消");
        return out;
    }

    QString connectErr;
    try {
        const TargetSchemaInspection inspection = inspectTargetSchema(target, targetSchema, cancel);
        out.schemaName = inspection.schemaName;
        out.exists = inspection.exists;
        out.existingObjectCount = inspection.existingObjectCount;
        out.existingObjects = inspection.existingObjects;

        if (isCancelled(cancel)) {
            out.spaceStatus = QStringLiteral("警告");
            out.detail = QStringLiteral("目标库画像采集已取消");
            return out;
        }

        const ConnectionProfile baseProfile = scopedProfile(target, {});
        auto db = connectDatabase(baseProfile);
        const ServerMeta meta = readServerMetadata(*db, baseProfile, cancel);
        out.version = meta.version;
        out.charset = meta.charset;
        out.collation = meta.collation;

        const K k = target.driver;
        if (isMySqlFamily(k) && out.exists && !out.schemaName.isEmpty()) {
            const QueryResult schMeta = safeExecuteBoundOrLiteral(
                *db,
                QStringLiteral("SELECT DEFAULT_CHARACTER_SET_NAME, DEFAULT_COLLATION_NAME "
                               "FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = ?"),
                {out.schemaName},
                QStringLiteral("SELECT DEFAULT_CHARACTER_SET_NAME, DEFAULT_COLLATION_NAME "
                               "FROM information_schema.SCHEMATA WHERE SCHEMA_NAME = %1")
                    .arg(sqlSingleLiteral(out.schemaName)),
                cancel,
                {4, 16384, 1024});
            if (schMeta.error.isEmpty() && !schMeta.rows.isEmpty()) {
                const QString schCharset = schMeta.rows.front().value(0).toString().trimmed();
                const QString schCollation = schMeta.rows.front().value(1).toString().trimmed();
                if (!schCharset.isEmpty())
                    out.charset = schCharset;
                if (!schCollation.isEmpty())
                    out.collation = schCollation;
            }
        }

        if (isFileDatabase(k)) {
            const QString dbPath = target.database.trimmed();
            if (!dbPath.isEmpty() && dbPath != QLatin1String(":memory:")) {
                const QFileInfo fi(dbPath);
                QString probePath = fi.exists() ? fi.absoluteFilePath() : fi.absolutePath();
                while (!probePath.isEmpty() && !QFileInfo::exists(probePath)) {
                    const QString parent = QFileInfo(probePath).absolutePath();
                    if (parent == probePath)
                        break;
                    probePath = parent;
                }
                if (probePath.isEmpty() || !QFileInfo::exists(probePath))
                    probePath = QStorageInfo::root().rootPath();
                const QStorageInfo storage(probePath);
                if (storage.isValid()) {
                    out.availableBytes = storage.bytesAvailable();
                    out.tablespaceCapacityBytes = storage.bytesTotal();
                }
            }
        } else if (isOracleFamily(k)) {
            out.availableBytes = scalarInt64(
                *db, QStringLiteral("SELECT COALESCE(SUM(BYTES), -1) FROM USER_FREE_SPACE"), cancel, -1);
            out.tablespaceCapacityBytes = scalarInt64(
                *db,
                QStringLiteral("SELECT COALESCE(SUM(CASE WHEN AUTOEXTENSIBLE = 'YES' AND MAXBYTES > BYTES "
                               "THEN MAXBYTES ELSE BYTES END), -1) FROM DBA_DATA_FILES"),
                cancel, -1);
            if (out.tablespaceCapacityBytes < 0) {
                out.tablespaceCapacityBytes = scalarInt64(
                    *db,
                    QStringLiteral("SELECT COALESCE(SUM(MAX_BYTES), -1) FROM USER_TS_QUOTAS WHERE MAX_BYTES > 0"),
                    cancel, -1);
            }
        } else if (k == K::Dameng) {
            out.availableBytes = scalarInt64(
                *db,
                QStringLiteral("SELECT COALESCE(SUM(CAST(FREE_SIZE AS BIGINT) * CAST(PAGE_SIZE AS BIGINT)), -1) "
                               "FROM SYS.V$DATAFILE"),
                cancel, -1);
            if (out.availableBytes < 0) {
                out.availableBytes = scalarInt64(
                    *db, QStringLiteral("SELECT COALESCE(SUM(BYTES), -1) FROM USER_FREE_SPACE"), cancel, -1);
            }
            out.tablespaceCapacityBytes = scalarInt64(
                *db,
                QStringLiteral("SELECT COALESCE(SUM(CASE WHEN MAX_SIZE > 0 "
                               "THEN CAST(MAX_SIZE AS BIGINT) * 1048576 "
                               "ELSE CAST(TOTAL_SIZE AS BIGINT) * CAST(PAGE_SIZE AS BIGINT) END), -1) "
                               "FROM SYS.V$DATAFILE"),
                cancel, -1);
        } else if (k == K::SQLServer) {
            out.availableBytes = scalarInt64(
                *db,
                QStringLiteral("SELECT TOP 1 CONVERT(bigint, available_bytes) FROM sys.dm_os_volume_stats(DB_ID(), 1)"),
                cancel, -1);
            out.tablespaceCapacityBytes = scalarInt64(
                *db,
                QStringLiteral("SELECT TOP 1 CONVERT(bigint, total_bytes) FROM sys.dm_os_volume_stats(DB_ID(), 1)"),
                cancel, -1);
        } else if (isPostgresFamily(k)) {
            out.tablespaceCapacityBytes = scalarInt64(
                *db, QStringLiteral("SELECT pg_tablespace_size('pg_default')"), cancel, -1);
        } else if (isMySqlFamily(k)) {
            const qint64 innodbTotal = scalarInt64(
                *db,
                QStringLiteral("SELECT COALESCE(SUM(CAST(TOTAL_EXTENTS AS SIGNED) * CAST(EXTENT_SIZE AS SIGNED)), -1) "
                               "FROM information_schema.FILES WHERE ENGINE = 'InnoDB'"),
                cancel, -1);
            if (innodbTotal > 0)
                out.tablespaceCapacityBytes = innodbTotal;
        }
    } catch (const std::exception &e) {
        connectErr = QString::fromUtf8(e.what());
    }

    if (!connectErr.isEmpty()) {
        out.spaceStatus = QStringLiteral("警告");
        out.detail = quesail::trText(QStringLiteral("目标库连接或空间探测失败：%1")).arg(connectErr);
        return out;
    }

    if (isFileDatabase(target.driver) && target.database.trimmed() == QLatin1String(":memory:")) {
        out.spaceStatus = QStringLiteral("充足");
        out.detail = quesail::trText(QStringLiteral("目标为内存数据库；预计迁移需 %1（含 %2x 索引冗余）"))
                         .arg(formatMigrationBytes(out.estimatedRequiredBytes),
                              QString::number(effectiveFactor, 'g', 4));
        return out;
    }

    if (out.availableBytes >= 0 && out.availableBytes < out.estimatedRequiredBytes) {
        out.spaceStatus = QStringLiteral("不足");
        out.detail = quesail::trText(QStringLiteral("目标可用空间 %1 小于预估所需 %2（源库 %3 × %4）"))
                         .arg(formatMigrationBytes(out.availableBytes),
                              formatMigrationBytes(out.estimatedRequiredBytes),
                              formatMigrationBytes(out.sourceEstimatedBytes),
                              QString::number(effectiveFactor, 'g', 4));
    } else if (out.availableBytes < 0) {
        out.spaceStatus = QStringLiteral("警告");
        out.detail = quesail::trText(QStringLiteral("未能远程获取目标剩余磁盘空间（预计至少需 %1，含 %2x 索引冗余）"))
                         .arg(formatMigrationBytes(out.estimatedRequiredBytes),
                              QString::number(effectiveFactor, 'g', 4));
        if (out.tablespaceCapacityBytes > 0) {
            out.detail += quesail::trText(QStringLiteral("；表空间容量/已分配 %1"))
                              .arg(formatMigrationBytes(out.tablespaceCapacityBytes));
        }
    } else if (out.estimatedRequiredBytes > 0 &&
               static_cast<double>(out.availableBytes) < static_cast<double>(out.estimatedRequiredBytes) * 1.1) {
        out.spaceStatus = QStringLiteral("警告");
        out.detail = quesail::trText(QStringLiteral("目标可用空间 %1 接近预估所需 %2（余量不足 10%，建议预留更多空间）"))
                         .arg(formatMigrationBytes(out.availableBytes),
                              formatMigrationBytes(out.estimatedRequiredBytes));
    } else {
        out.spaceStatus = QStringLiteral("充足");
        out.detail = quesail::trText(QStringLiteral("目标可用空间 %1，满足预估所需 %2（源库 %3 × %4）"))
                         .arg(formatMigrationBytes(out.availableBytes),
                              formatMigrationBytes(out.estimatedRequiredBytes),
                              formatMigrationBytes(out.sourceEstimatedBytes),
                              QString::number(effectiveFactor, 'g', 4));
    }

    return out;
}

MigrationStrategy generateMigrationStrategy(const SourceDatabasePortrait &portrait, DatabaseKind targetKind) {
    MigrationStrategy strategy;
    strategy.incompatibleObjects = portrait.compatibilityRisks;
    strategy.totalEstimatedBytes = portrait.totalEstimatedBytes;

    int totalObjs = 0;
    for (auto it = portrait.objectCounts.cbegin(); it != portrait.objectCounts.cend(); ++it)
        totalObjs += it.value();
    strategy.totalObjects = totalObjs;

    // Target initialization recommendations.
    if (targetKind == K::Dameng) {
        strategy.targetInitRecommendations
            << QStringLiteral("初始化达梦实例建议：设置 UTF-8 字符集 (UNICODE_FLAG=1)、页大小 32KB (PAGE_SIZE=32) 及 LENGTH_IN_CHAR=1");
        if (isOracleFamily(portrait.databaseKind))
            strategy.targetInitRecommendations << QStringLiteral("建议配置 COMPATIBLE_MODE=2（Oracle 兼容模式）以减少过程语法改写");
        else if (isMySqlFamily(portrait.databaseKind))
            strategy.targetInitRecommendations << QStringLiteral("建议配置 COMPATIBLE_MODE=4（MySQL 兼容模式）并检查大小写敏感参数 CASE_SENSITIVE");
        else if (portrait.databaseKind == K::SQLServer)
            strategy.targetInitRecommendations << QStringLiteral("建议配置 COMPATIBLE_MODE=3（SQL Server 兼容模式）");
    } else if (isPostgresFamily(targetKind)) {
        strategy.targetInitRecommendations
            << QStringLiteral("初始化 PostgreSQL 系列建议：创建数据库时指定 ENCODING='UTF8'，LC_COLLATE/LC_CTYPE 与目标排序语义匹配，标准页大小 8KB");
        strategy.targetInitRecommendations
            << QStringLiteral("导入前建议确认 standard_conforming_strings=on，大批量导入期间可适当调大 maintenance_work_mem 与 max_wal_size");
    } else if (isMySqlFamily(targetKind)) {
        strategy.targetInitRecommendations
            << QStringLiteral("初始化 MySQL 系列建议：默认字符集设为 utf8mb4、排序规则 utf8mb4_unicode_ci，InnoDB 页大小 16KB，开启 innodb_strict_mode=ON");
        if (!portrait.lobTables.isEmpty())
            strategy.targetInitRecommendations << QStringLiteral("源库含大对象表，建议将目标 max_allowed_packet 调至 128M 以上并适当增大 innodb_log_file_size");
        if (isOracleOrDameng(portrait.databaseKind))
            strategy.targetInitRecommendations << QStringLiteral("建议核查目标实例 lower_case_table_names 设置，确保跨库表名大小写策略一致");
    } else if (isOracleFamily(targetKind)) {
        strategy.targetInitRecommendations
            << QStringLiteral("初始化 Oracle 系列建议：字符集选择 AL32UTF8，设置 NLS_LENGTH_SEMANTICS=CHAR 以兼容按字符长度定义的源表字段");
        strategy.targetInitRecommendations
            << QStringLiteral("导入前确认为目标用户分配足够默认表空间配额 (UNLIMITED TABLESPACE) 以及充足的 UNDO/TEMP 表空间");
    } else if (targetKind == K::SQLServer) {
        strategy.targetInitRecommendations
            << QStringLiteral("初始化 SQL Server 建议：选用支持 UTF-8 的排序规则（如 Chinese_PRC_CI_AS 或 Latin1_General_100_CI_AS_SC_UTF8），并开启 READ_COMMITTED_SNAPSHOT");
    } else if (isSqliteFamily(targetKind)) {
        strategy.targetInitRecommendations
            << QStringLiteral("SQLite 目标初始化建议：导入阶段先关闭外键检查、启用 PRAGMA journal_mode=WAL 与 PRAGMA synchronous=NORMAL，导入结束后开启 PRAGMA foreign_keys=ON");
    } else {
        strategy.targetInitRecommendations
            << QStringLiteral("目标库初始化建议：优先使用 UTF-8 字符集，并在大批量导入阶段适当放宽事务日志与连接超时限制");
    }

    if (!portrait.noPrimaryKeyTables.isEmpty()) {
        strategy.targetInitRecommendations
            << quesail::trText(QStringLiteral("检测到 %1 张无主键表，建议迁移期间避免源端并发写操作，或提前补充代理主键以支持高效断点续传与校验"))
                   .arg(portrait.noPrimaryKeyTables.size());
    }
    if (!portrait.partitionedTables.isEmpty()) {
        strategy.targetInitRecommendations
            << quesail::trText(QStringLiteral("检测到 %1 张分区表，跨异构方言迁移建议核对分区键类型与目标分区语法，必要时按普通表先导数据再建分区"))
                   .arg(portrait.partitionedTables.size());
    }

    strategy.recommendedOrder = QStringList{
        QStringLiteral("1. 序列与自定义类型 (Sequences / Types)"),
        QStringLiteral("2. 基础表结构与主键 (Tables & Primary Keys)"),
        QStringLiteral("3. 表数据批量迁移 (Table Data)"),
        QStringLiteral("4. 外键约束与二级索引 (Foreign Keys & Indexes)"),
        QStringLiteral("5. 视图与物化视图 (Views & Materialized Views)"),
        QStringLiteral("6. 函数、存储过程与程序包 (Functions / Procedures / Packages)"),
        QStringLiteral("7. 触发器与 DBLink (Triggers & DBLinks)")
    };

    // Estimate realistic migration duration range (seconds).
    const double dataMb = static_cast<double>(portrait.totalEstimatedBytes) / (1024.0 * 1024.0);
    const double rowFactorMin = static_cast<double>(portrait.totalEstimatedRows) / 100000.0;
    const double rowFactorMax = static_cast<double>(portrait.totalEstimatedRows) / 30000.0;

    const double minSecD = 1.0 + dataMb / 25.0 + rowFactorMin +
                           static_cast<double>(totalObjs) * 0.15 +
                           static_cast<double>(strategy.incompatibleObjects.size()) * 0.25;
    const double maxSecD = 2.0 + dataMb / 6.0 + rowFactorMax +
                           static_cast<double>(totalObjs) * 0.45 +
                           static_cast<double>(strategy.incompatibleObjects.size()) * 1.0;

    strategy.estimatedMinSeconds = qMax(1, static_cast<int>(std::ceil(minSecD)));
    strategy.estimatedMaxSeconds = qMax(strategy.estimatedMinSeconds + 1, static_cast<int>(std::ceil(maxSecD)));

    return strategy;
}

QVector<PreCheckItem> runMigrationPreChecks(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                            const ConnectionProfile &target, const QString &targetSchema,
                                            const SourceDatabasePortrait *portrait, bool autoCreateTargetSchema,
                                            const Cancellation &cancel, double indexOverheadFactor,
                                            bool caseSensitive) {
    QVector<PreCheckItem> checks;
    if (isCancelled(cancel))
        return checks;

    const ConnectionProfile scopedSrc = scopedProfile(source, sourceSchemas.value(0));
    const ConnectionProfile scopedDst = scopedProfile(target, {});

    std::unique_ptr<Database> srcDb;
    std::unique_ptr<Database> dstDb;
    QString srcConnErr;
    QString dstConnErr;

    // 1. Connection check.
    PreCheckItem connItem;
    connItem.id = QStringLiteral("connection");
    connItem.category = QStringLiteral("连接连通性");
    connItem.title = QStringLiteral("源库与目标库连通性检查");
    connItem.canForceOverride = false;

    try {
        srcDb = connectDatabase(scopedSrc);
        const QueryResult ping = safeExecute(*srcDb, QStringLiteral("SELECT 1"), cancel, {1, 4096, 1024});
        if (!ping.error.isEmpty()) {
            // Some dialects (e.g. Oracle) require FROM DUAL for SELECT 1.
            const QueryResult dualPing = safeExecute(*srcDb, QStringLiteral("SELECT 1 FROM DUAL"), cancel, {1, 4096, 1024});
            if (!dualPing.error.isEmpty() && srcDb->serverVersion().isEmpty())
                srcConnErr = ping.error;
        }
    } catch (const std::exception &e) {
        srcConnErr = QString::fromUtf8(e.what());
        srcDb.reset();
    }

    try {
        dstDb = connectDatabase(scopedDst);
        const QueryResult ping = safeExecute(*dstDb, QStringLiteral("SELECT 1"), cancel, {1, 4096, 1024});
        if (!ping.error.isEmpty()) {
            const QueryResult dualPing = safeExecute(*dstDb, QStringLiteral("SELECT 1 FROM DUAL"), cancel, {1, 4096, 1024});
            if (!dualPing.error.isEmpty() && dstDb->serverVersion().isEmpty())
                dstConnErr = ping.error;
        }
    } catch (const std::exception &e) {
        dstConnErr = QString::fromUtf8(e.what());
        dstDb.reset();
    }

    if (!srcConnErr.isEmpty() || !dstConnErr.isEmpty()) {
        connItem.severity = PreCheckSeverity::Blocker;
        connItem.summary = QStringLiteral("数据库连接失败，无法继续迁移");
        QStringList errs;
        if (!srcConnErr.isEmpty())
            errs << quesail::trText(QStringLiteral("源库连接失败：%1")).arg(srcConnErr);
        if (!dstConnErr.isEmpty())
            errs << quesail::trText(QStringLiteral("目标库连接失败：%1")).arg(dstConnErr);
        connItem.detail = errs.join(QStringLiteral("；"));
    } else {
        connItem.severity = PreCheckSeverity::Pass;
        connItem.summary = QStringLiteral("源库与目标库均已成功建立连接并响应探针查询");
        connItem.detail = quesail::trText(QStringLiteral("源方言：%1；目标方言：%2"))
                              .arg(databaseKindName(source.driver), databaseKindName(target.driver));
    }
    checks.push_back(connItem);

    // 2. Permissions check.
    PreCheckItem permItem;
    permItem.id = QStringLiteral("permissions");
    permItem.category = QStringLiteral("读写权限");
    permItem.title = QStringLiteral("源库读权限与目标库写权限检查");
    permItem.canForceOverride = false;

    if (!srcDb || !dstDb) {
        permItem.severity = PreCheckSeverity::Blocker;
        permItem.summary = QStringLiteral("因连接未就绪，无法验证源库读权限与目标库写权限");
        permItem.detail = connItem.detail;
    } else if (target.readOnly) {
        permItem.severity = PreCheckSeverity::Blocker;
        permItem.summary = QStringLiteral("目标连接当前配置为只读模式");
        permItem.detail = QStringLiteral("请取消目标连接的只读限制或更换具备 DDL/DML 写入权限的目标连接配置");
    } else {
        QString srcPermErr;
        QString dstPermErr;

        // Verify source read permission via catalog/table probe.
        const QString firstSrcSchema = !sourceSchemas.isEmpty() ? sourceSchemas.front() : effectiveSchemaName(source, {});
        const CatalogNode srcSchemaNode = makeSchemaNode(scopedSrc, firstSrcSchema);
        const CatalogResult srcTables = loadCatalog(*srcDb, scopedSrc,
                                                    makeFolderNode(srcSchemaNode, QStringLiteral("tables")), cancel);
        if (!srcTables.error.isEmpty()) {
            srcPermErr = srcTables.error;
        } else {
            for (const auto &node : srcTables.nodes) {
                if (node.kind == QLatin1String("table")) {
                    const QString qName = tableQualifiedName(scopedSrc, node);
                    const QueryResult readProbe = safeExecute(
                        *srcDb, QStringLiteral("SELECT * FROM ") + qName + QStringLiteral(" WHERE 1=0"),
                        cancel, {1, 4096, 1024});
                    if (!readProbe.error.isEmpty())
                        srcPermErr = quesail::trText(QStringLiteral("读取源表 %1 失败：%2")).arg(node.object, readProbe.error);
                    break;
                }
            }
        }

        // Verify target DDL/write permission using a uniquely-named temporary probe table that is always dropped.
        const TargetSchemaInspection dstInspection = inspectTargetSchema(target, targetSchema, cancel);
        const QString probeTable = QStringLiteral("__quesail_precheck_probe_%1__")
                                       .arg(QDateTime::currentMSecsSinceEpoch());
        if (dstInspection.exists) {
            const ConnectionProfile targetScoped = scopedProfile(target, dstInspection.schemaName);
            std::unique_ptr<Database> targetWriteDb;
            try {
                targetWriteDb = connectDatabase(targetScoped);
            } catch (const std::exception &e) {
                dstPermErr = QString::fromUtf8(e.what());
            }
            if (targetWriteDb) {
                CatalogNode probeNode;
                probeNode.kind = QStringLiteral("table");
                probeNode.name = probeTable;
                probeNode.object = probeTable;
                if (isSqliteFamily(target.driver)) {
                    probeNode.database = dstInspection.schemaName;
                    probeNode.schema = dstInspection.schemaName;
                } else if (isMySqlFamily(target.driver)) {
                    probeNode.database = dstInspection.schemaName;
                } else {
                    probeNode.database = targetScoped.database;
                    probeNode.schema = dstInspection.schemaName;
                }
                const QString qProbe = tableQualifiedName(targetScoped, probeNode);
                const QString createSql = target.driver == DatabaseKind::ClickHouse
                    ? QStringLiteral("CREATE TABLE ") + qProbe + QStringLiteral(" (id Int32) ENGINE = Memory")
                    : (isAnalyticalMySql(target.driver)
                        ? QStringLiteral("CREATE TABLE ") + qProbe + QStringLiteral(" (id INT) DUPLICATE KEY(id) DISTRIBUTED BY HASH(id) BUCKETS 1 PROPERTIES (\"replication_num\" = \"1\")")
                        : QStringLiteral("CREATE TABLE ") + qProbe + QStringLiteral(" (id INTEGER)"));
                const QString dropSql = QStringLiteral("DROP TABLE ") + qProbe;
                try {
                    const QueryResult createRes = targetWriteDb->executeDefinition(createSql, {}, cancel);
                    if (!createRes.error.isEmpty()) {
                        dstPermErr = createRes.error;
                    } else {
                        const QueryResult dropRes = targetWriteDb->executeDefinition(dropSql, {}, cancel);
                        if (!dropRes.error.isEmpty())
                            dstPermErr = quesail::trText(QStringLiteral("清理探针表失败：%1")).arg(dropRes.error);
                    }
                } catch (const std::exception &e) {
                    dstPermErr = QString::fromUtf8(e.what());
                    safeExecute(*targetWriteDb, dropSql, cancel, {1, 4096, 1024});
                }
            }
        } else if (!autoCreateTargetSchema || !dstInspection.canAutoCreate) {
            dstPermErr = dstInspection.canAutoCreate
                             ? quesail::trText(QStringLiteral("目标 Schema %1 不存在且未启用自动创建")).arg(dstInspection.schemaName)
                             : dstInspection.detail;
        }

        if (!srcPermErr.isEmpty() || !dstPermErr.isEmpty()) {
            permItem.severity = PreCheckSeverity::Blocker;
            permItem.summary = QStringLiteral("源库读权限或目标库建表写权限不足");
            QStringList details;
            if (!srcPermErr.isEmpty())
                details << quesail::trText(QStringLiteral("源库读取校验异常：%1")).arg(srcPermErr);
            if (!dstPermErr.isEmpty())
                details << quesail::trText(QStringLiteral("目标库写入探测异常：%1")).arg(dstPermErr);
            permItem.detail = details.join(QStringLiteral("；"));
        } else {
            permItem.severity = PreCheckSeverity::Pass;
            permItem.summary = dstInspection.exists
                                   ? QStringLiteral("已通过源库只读采样与目标库 DDL 建表/删表探针校验")
                                   : QStringLiteral("源库可读，目标库将在迁移时自动创建目标 Schema");
            permItem.detail = QStringLiteral("探针表已安全清理，未触及任何业务表数据");
        }
    }
    checks.push_back(permItem);

    // 3. Charset compatibility check.
    PreCheckItem charsetItem;
    charsetItem.id = QStringLiteral("charset");
    charsetItem.category = QStringLiteral("字符集兼容");
    charsetItem.title = QStringLiteral("源库与目标库字符集兼容性检查");
    charsetItem.canForceOverride = true;

    const ServerMeta srcMeta = srcDb ? readServerMetadata(*srcDb, scopedSrc, cancel) : ServerMeta{};
    const ServerMeta dstMeta = dstDb ? readServerMetadata(*dstDb, scopedDst, cancel) : ServerMeta{};
    const QString srcCharset = (portrait && !portrait->charset.isEmpty()) ? portrait->charset : srcMeta.charset;
    const QString dstCharset = dstMeta.charset;
    const QString srcFam = normalizeCharsetFamily(srcCharset);
    const QString dstFam = normalizeCharsetFamily(dstCharset);

    if (!srcDb || !dstDb) {
        charsetItem.severity = PreCheckSeverity::Warning;
        charsetItem.summary = QStringLiteral("连接未就绪，无法完整比对两端字符集");
        charsetItem.detail = QStringLiteral("请先恢复源库与目标库连接后重新检查");
    } else if (dstFam == QLatin1String("UTF8")) {
        charsetItem.severity = PreCheckSeverity::Pass;
        charsetItem.summary = quesail::trText(QStringLiteral("目标库字符集为 %1，完整兼容源库字符集 %2"))
                                  .arg(dstCharset.isEmpty() ? QStringLiteral("UTF-8") : dstCharset,
                                       srcCharset.isEmpty() ? QStringLiteral("未知") : srcCharset);
        charsetItem.detail = QStringLiteral("UTF-8/UTF8MB4/AL32UTF8 可无损承接 Unicode 与多语言字符");
    } else if (srcFam == dstFam && srcFam != QLatin1String("UNKNOWN")) {
        charsetItem.severity = PreCheckSeverity::Pass;
        charsetItem.summary = quesail::trText(QStringLiteral("源库与目标库字符集一致（%1）")).arg(dstCharset);
        charsetItem.detail = quesail::trText(QStringLiteral("源端字符集：%1；目标端字符集：%2")).arg(srcCharset, dstCharset);
    } else if (srcFam == QLatin1String("UTF8") &&
               (dstFam == QLatin1String("UTF8MB3") || dstFam == QLatin1String("GBK") ||
                dstFam == QLatin1String("LATIN1") || dstFam == QLatin1String("ASCII"))) {
        charsetItem.severity = PreCheckSeverity::Warning;
        charsetItem.summary = quesail::trText(QStringLiteral("目标字符集 %1 覆盖范围窄于源字符集 %2，存在字符截断或乱码风险"))
                                  .arg(dstCharset, srcCharset);
        charsetItem.detail = QStringLiteral("如源表包含生僻字或 4 字节 Emoji 字符，建议将目标字符集升级为 UTF8MB4 / AL32UTF8");
    } else {
        charsetItem.severity = PreCheckSeverity::Warning;
        charsetItem.summary = quesail::trText(QStringLiteral("源库字符集（%1）与目标库字符集（%2）可能存在编码差异"))
                                  .arg(srcCharset.isEmpty() ? QStringLiteral("未知") : srcCharset,
                                       dstCharset.isEmpty() ? QStringLiteral("未知") : dstCharset);
        charsetItem.detail = QStringLiteral("如目标字段含多语言文本，建议在目标端确认编码转换策略");
    }
    checks.push_back(charsetItem);

    // 4. Capacity check.
    PreCheckItem capItem;
    capItem.id = QStringLiteral("capacity");
    capItem.category = QStringLiteral("磁盘空间");
    capItem.title = QStringLiteral("目标库可用存储容量检查");
    capItem.canForceOverride = true;

    const double effectiveFactor = qMax(1.0, indexOverheadFactor);
    const qint64 estimatedBytes = portrait ? portrait->totalEstimatedBytes : 0;
    const qint64 requiredBytes = qRound64(static_cast<double>(estimatedBytes) * effectiveFactor);
    qint64 availableBytes = -1;
    QString capacitySourceDesc;

    if (isFileDatabase(target.driver)) {
        const QString dbPath = target.database.trimmed();
        if (dbPath.isEmpty() || dbPath == QLatin1String(":memory:")) {
            capItem.severity = PreCheckSeverity::Pass;
            capItem.summary = QStringLiteral("目标为内存数据库，无需检查本地磁盘剩余空间");
            capItem.detail = quesail::trText(QStringLiteral("预计迁移数据量 %1")).arg(formatMigrationBytes(estimatedBytes));
        } else {
            QFileInfo fi(dbPath);
            QString checkDir = fi.absolutePath();
            if (!QFileInfo::exists(checkDir))
                checkDir = QStorageInfo::root().rootPath();
            const QStorageInfo storage(checkDir);
            if (storage.isValid()) {
                availableBytes = storage.bytesAvailable();
                capacitySourceDesc = quesail::trText(QStringLiteral("磁盘挂载点 %1 可用空间 %2"))
                                         .arg(storage.rootPath(), formatMigrationBytes(availableBytes));
            }
        }
    } else if (dstDb) {
        if (isOracleFamily(target.driver)) {
            availableBytes = scalarInt64(
                *dstDb, QStringLiteral("SELECT COALESCE(SUM(BYTES), -1) FROM USER_FREE_SPACE"), cancel, -1);
            if (availableBytes >= 0)
                capacitySourceDesc = quesail::trText(QStringLiteral("Oracle 表空间可用空间 %1")).arg(formatMigrationBytes(availableBytes));
        } else if (target.driver == K::Dameng) {
            availableBytes = scalarInt64(
                *dstDb,
                QStringLiteral("SELECT COALESCE(SUM(CAST(FREE_SIZE AS BIGINT) * CAST(PAGE_SIZE AS BIGINT)), -1) "
                               "FROM SYS.V$DATAFILE"),
                cancel, -1);
            if (availableBytes < 0) {
                availableBytes = scalarInt64(
                    *dstDb, QStringLiteral("SELECT COALESCE(SUM(BYTES), -1) FROM USER_FREE_SPACE"), cancel, -1);
            }
            if (availableBytes >= 0)
                capacitySourceDesc = quesail::trText(QStringLiteral("达梦表空间可用空间 %1")).arg(formatMigrationBytes(availableBytes));
        } else if (target.driver == K::SQLServer) {
            availableBytes = scalarInt64(
                *dstDb,
                QStringLiteral("SELECT TOP 1 CONVERT(bigint, available_bytes) FROM sys.dm_os_volume_stats(DB_ID(), 1)"),
                cancel, -1);
            if (availableBytes >= 0)
                capacitySourceDesc = quesail::trText(QStringLiteral("SQL Server 卷可用空间 %1")).arg(formatMigrationBytes(availableBytes));
        }
    }

    if (capItem.summary.isEmpty()) {
        if (availableBytes >= 0) {
            if (requiredBytes > availableBytes) {
                capItem.severity = PreCheckSeverity::Blocker;
                capItem.summary = quesail::trText(QStringLiteral("目标剩余空间不足（需 %1，可用 %2）"))
                                      .arg(formatMigrationBytes(requiredBytes), formatMigrationBytes(availableBytes));
                capItem.detail = quesail::trText(QStringLiteral("按源库预估体积 %1 的 %2 倍安全冗余计算；%3"))
                                     .arg(formatMigrationBytes(estimatedBytes),
                                          QString::number(effectiveFactor, 'g', 4),
                                          capacitySourceDesc);
            } else {
                capItem.severity = PreCheckSeverity::Pass;
                capItem.summary = quesail::trText(QStringLiteral("目标剩余空间充足（可用 %1，需 %2）"))
                                      .arg(formatMigrationBytes(availableBytes), formatMigrationBytes(requiredBytes));
                capItem.detail = capacitySourceDesc;
            }
        } else {
            capItem.severity = PreCheckSeverity::Warning;
            capItem.summary = quesail::trText(QStringLiteral("无法远程获取目标服务器磁盘剩余空间（预计至少需 %1）"))
                                  .arg(formatMigrationBytes(requiredBytes));
            capItem.detail = quesail::trText(QStringLiteral("当前按源库数据体积的 %1 倍估算空间需求，请在目标宿主机人工确认磁盘余量"))
                                 .arg(QString::number(effectiveFactor, 'g', 4));
        }
    }
    checks.push_back(capItem);

    // 5. Version compatibility check.
    PreCheckItem verItem;
    verItem.id = QStringLiteral("version");
    verItem.category = QStringLiteral("版本兼容");
    verItem.title = QStringLiteral("源库与目标库版本兼容性检查");
    verItem.canForceOverride = true;

    const QString srcVer = (portrait && !portrait->version.isEmpty()) ? portrait->version : srcMeta.version;
    const QString dstVer = dstMeta.version;
    if (!srcDb || !dstDb) {
        verItem.severity = PreCheckSeverity::Blocker;
        verItem.canForceOverride = false;
        verItem.summary = QStringLiteral("无法读取目标或源数据库版本信息");
        verItem.detail = connItem.detail;
    } else if (dstVer.isEmpty()) {
        verItem.severity = PreCheckSeverity::Warning;
        verItem.summary = QStringLiteral("目标库未返回明确版本号，建议确认目标版本特性兼容");
        verItem.detail = quesail::trText(QStringLiteral("源版本：%1；目标版本：未知")).arg(srcVer.isEmpty() ? QStringLiteral("未知") : srcVer);
    } else {
        const int dstMajor = parseMajorVersion(dstVer);
        bool legacyWarning = false;
        if (isMySqlFamily(target.driver) && target.driver != K::MariaDB && dstMajor > 0 && dstMajor < 5)
            legacyWarning = true;
        else if (isPostgresFamily(target.driver) && dstMajor > 0 && dstMajor < 12)
            legacyWarning = true;
        else if (isOracleFamily(target.driver) && dstMajor > 0 && dstMajor < 12)
            legacyWarning = true;

        if (legacyWarning) {
            verItem.severity = PreCheckSeverity::Warning;
            verItem.summary = quesail::trText(QStringLiteral("目标版本（%1）较旧，部分新语法与窗口函数可能受限")).arg(dstVer);
            verItem.detail = quesail::trText(QStringLiteral("源版本：%1；目标版本：%2")).arg(srcVer, dstVer);
        } else {
            verItem.severity = PreCheckSeverity::Pass;
            verItem.summary = quesail::trText(QStringLiteral("源库与目标库版本兼容（目标：%1）")).arg(dstVer.left(64));
            verItem.detail = quesail::trText(QStringLiteral("源版本：%1；目标版本：%2"))
                                 .arg(srcVer.isEmpty() ? QStringLiteral("未知") : srcVer, dstVer);
        }
    }
    checks.push_back(verItem);

    // 6. Tablespace check.
    PreCheckItem tsItem;
    tsItem.id = QStringLiteral("tablespace");
    tsItem.category = QStringLiteral("表空间");
    tsItem.title = QStringLiteral("目标库表空间检查");
    tsItem.canForceOverride = true;

    const TablespaceFamily tsFamily = tablespaceFamily(target.driver);
    const bool needsTablespaceCheck =
        (tsFamily == TablespaceFamily::Oracle || tsFamily == TablespaceFamily::Dameng ||
         tsFamily == TablespaceFamily::PostgreSql || tsFamily == TablespaceFamily::Db2 ||
         tsFamily == TablespaceFamily::OceanBaseOracle || tsFamily == TablespaceFamily::YashanDb);

    if (!needsTablespaceCheck) {
        tsItem.severity = PreCheckSeverity::Pass;
        tsItem.summary = QStringLiteral("目标库无需独立表空间配置");
        tsItem.detail = quesail::trText(QStringLiteral("目标方言 %1 默认使用库级存储管理")).arg(databaseKindName(target.driver));
    } else if (!dstDb) {
        tsItem.severity = PreCheckSeverity::Warning;
        tsItem.summary = QStringLiteral("目标连接未就绪，无法读取表空间配置");
        tsItem.detail = dstConnErr;
    } else {
        const CatalogResult tsCat = loadTablespaces(*dstDb, scopedDst, cancel);
        if (tsCat.error.isEmpty() && !tsCat.nodes.isEmpty()) {
            QStringList tsNames;
            for (int i = 0; i < qMin(6, tsCat.nodes.size()); ++i)
                tsNames.append(tsCat.nodes[i].name);
            tsItem.severity = PreCheckSeverity::Pass;
            tsItem.summary = quesail::trText(QStringLiteral("检测到 %1 个可用目标表空间")).arg(tsCat.nodes.size());
            tsItem.detail = quesail::trText(QStringLiteral("可用表空间示例：%1")).arg(tsNames.join(QStringLiteral(", ")));
        } else {
            tsItem.severity = PreCheckSeverity::Warning;
            tsItem.summary = QStringLiteral("未能列举目标表空间，将使用目标用户默认表空间");
            tsItem.detail = tsCat.error.isEmpty() ? QStringLiteral("未查询到显式表空间列表") : tsCat.error;
        }
    }
    checks.push_back(tsItem);

    // Collect source object names across effective schemas and portrait once for name_conflict and case_collision.
    QStringList effectiveSrcSchemas = sourceSchemas;
    if (effectiveSrcSchemas.isEmpty()) {
        const QString def = effectiveSchemaName(source, {});
        if (!def.isEmpty())
            effectiveSrcSchemas.append(def);
    }

    struct SourceNamedObject {
        QString schema;
        QString name;
    };
    QVector<SourceNamedObject> sourceObjects;
    QSet<QString> seenSourceObjectKeys;
    auto recordSourceObject = [&](const QString &schema, const QString &name) {
        const QString trimmedName = name.trimmed();
        if (trimmedName.isEmpty())
            return;
        const QString trimmedSchema = schema.trimmed();
        const QString dedupKey = trimmedSchema.toCaseFolded() + QLatin1Char('\0') + trimmedName;
        if (!seenSourceObjectKeys.contains(dedupKey)) {
            seenSourceObjectKeys.insert(dedupKey);
            sourceObjects.push_back({trimmedSchema, trimmedName});
        }
    };

    if (srcDb) {
        for (const QString &s : effectiveSrcSchemas) {
            const ConnectionProfile sProf = scopedProfile(source, s);
            const QStringList srcNames = collectQuickSchemaObjectNames(*srcDb, sProf, s, cancel);
            for (const QString &obj : srcNames)
                recordSourceObject(s, obj);
        }
    }
    if (portrait) {
        const QString fallbackSchema = effectiveSrcSchemas.value(0);
        auto recordPortraitTables = [&](const QVector<SourceTablePortrait> &tables) {
            for (const auto &t : tables) {
                const QString effSchema = t.schema.trimmed().isEmpty() ? fallbackSchema : t.schema.trimmed();
                recordSourceObject(effSchema, t.name);
            }
        };
        recordPortraitTables(portrait->topLargestTables);
        recordPortraitTables(portrait->lobTables);
        recordPortraitTables(portrait->partitionedTables);
        recordPortraitTables(portrait->noPrimaryKeyTables);
        recordPortraitTables(portrait->triggeredTables);
    }

    // 7. Name conflict check.
    PreCheckItem conflictItem;
    conflictItem.id = QStringLiteral("name_conflict");
    conflictItem.category = QStringLiteral("对象重名");
    conflictItem.title = QStringLiteral("目标 Schema 对象重名冲突检查");
    conflictItem.canForceOverride = true;

    if (!dstDb) {
        conflictItem.severity = PreCheckSeverity::Warning;
        conflictItem.summary = QStringLiteral("目标库未连接，无法检查对象重名冲突");
        conflictItem.detail = dstConnErr;
    } else {
        const TargetSchemaInspection dstInspection = inspectTargetSchema(target, targetSchema, cancel);
        if (!dstInspection.exists || dstInspection.existingObjects.isEmpty()) {
            conflictItem.severity = PreCheckSeverity::Pass;
            conflictItem.summary = dstInspection.exists
                                       ? quesail::trText(QStringLiteral("目标 Schema %1 为空，无对象重名冲突")).arg(dstInspection.schemaName)
                                       : quesail::trText(QStringLiteral("目标 Schema %1 尚不存在，无对象重名冲突")).arg(dstInspection.schemaName);
            conflictItem.detail = dstInspection.detail;
        } else {
            const Qt::CaseSensitivity matchCs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
            auto normalizeName = [caseSensitive](const QString &name) -> QString {
                const QString trimmed = name.trimmed();
                return caseSensitive ? trimmed : trimmed.toCaseFolded();
            };

            QSet<QString> dstNames;
            for (const QString &name : dstInspection.existingObjects) {
                const QString key = normalizeName(name);
                if (!key.isEmpty())
                    dstNames.insert(key);
            }

            QStringList collisions;
            for (const auto &obj : sourceObjects) {
                const QString key = normalizeName(obj.name);
                if (!key.isEmpty() && dstNames.contains(key) && !collisions.contains(obj.name, matchCs))
                    collisions.append(obj.name);
            }

            if (!collisions.isEmpty()) {
                QStringList preview = collisions.mid(0, 10);
                conflictItem.severity = PreCheckSeverity::Warning;
                conflictItem.summary = quesail::trText(QStringLiteral("目标 Schema %1 中存在 %2 个同名对象冲突"))
                                           .arg(dstInspection.schemaName)
                                           .arg(collisions.size());
                conflictItem.detail = quesail::trText(QStringLiteral("冲突对象（%1）：%2%3；迁移时请确认冲突策略（覆盖/跳过/重命名）"))
                                          .arg(caseSensitive ? QStringLiteral("区分大小写") : QStringLiteral("忽略大小写"),
                                               preview.join(QStringLiteral(", ")),
                                               collisions.size() > 10 ? QStringLiteral(" ...") : QString{});
            } else {
                conflictItem.severity = PreCheckSeverity::Pass;
                conflictItem.summary = quesail::trText(QStringLiteral("未发现与目标 Schema %1 已有对象的重名冲突"))
                                           .arg(dstInspection.schemaName);
                conflictItem.detail = quesail::trText(QStringLiteral("目标 Schema 现有 %1 个对象，均未与源端选中对象重名（匹配规则：%2）"))
                                          .arg(dstInspection.existingObjectCount)
                                          .arg(caseSensitive ? QStringLiteral("区分大小写") : QStringLiteral("忽略大小写"));
            }
        }
    }
    checks.push_back(conflictItem);

    // 8. Circular foreign-key check.
    PreCheckItem circularFkItem;
    circularFkItem.id = QStringLiteral("circular_fk");
    circularFkItem.category = QStringLiteral("外键循环依赖");
    circularFkItem.title = QStringLiteral("外键循环引用检查");
    circularFkItem.canForceOverride = true;
    if (portrait && !portrait->circularFkTables.isEmpty()) {
        circularFkItem.severity = PreCheckSeverity::Warning;
        circularFkItem.summary = quesail::trText(QStringLiteral("检测到 %1 组外键循环引用，迁移时将通过 S4/S6 拆分延后加外键处理"))
                                     .arg(portrait->circularFkTables.size());
        QStringList cycleDetails;
        const int previewCount = qMin(5, portrait->circularFkTables.size());
        for (int i = 0; i < previewCount; ++i) {
            const CircularDependencyCycle &c = portrait->circularFkTables[i];
            cycleDetails << (c.detail.isEmpty() ? c.tables.join(QStringLiteral(" -> ")) : c.detail);
        }
        if (portrait->circularFkTables.size() > previewCount)
            cycleDetails << quesail::trText(QStringLiteral("等共 %1 组")).arg(portrait->circularFkTables.size());
        circularFkItem.detail = cycleDetails.join(QStringLiteral("；"));
    } else {
        circularFkItem.severity = PreCheckSeverity::Pass;
        circularFkItem.summary = QStringLiteral("无外键循环引用；如有循环引用将通过 S4/S6 拆分解决");
        circularFkItem.detail = QStringLiteral("所有表外键依赖可按拓扑顺序直接创建或无循环引用");
    }
    checks.push_back(circularFkItem);

    // 9. No-primary-key table check.
    PreCheckItem noPkItem;
    noPkItem.id = QStringLiteral("no_primary_key");
    noPkItem.category = QStringLiteral("主键完整性");
    noPkItem.title = QStringLiteral("无主键表检查");
    noPkItem.canForceOverride = true;
    if (portrait && !portrait->noPrimaryKeyTables.isEmpty()) {
        noPkItem.severity = PreCheckSeverity::Warning;
        noPkItem.summary = quesail::trText(QStringLiteral("检测到 %1 张无主键表，断点续传与增量一致性校验受限"))
                               .arg(portrait->noPrimaryKeyTables.size());
        QStringList tableNames;
        const int previewCount = qMin(10, portrait->noPrimaryKeyTables.size());
        for (int i = 0; i < previewCount; ++i) {
            const SourceTablePortrait &t = portrait->noPrimaryKeyTables[i];
            tableNames << (t.schema.isEmpty() ? t.name : (t.schema + QLatin1Char('.') + t.name));
        }
        noPkItem.detail = quesail::trText(QStringLiteral("涉及表：%1%2；建议迁移期间避免源端并发写或提前补充主键"))
                              .arg(tableNames.join(QStringLiteral(", ")),
                                   portrait->noPrimaryKeyTables.size() > previewCount ? QStringLiteral(" ...")
                                                                                     : QString{});
    } else {
        noPkItem.severity = PreCheckSeverity::Pass;
        noPkItem.summary = QStringLiteral("所有待迁移表均具备主键");
        noPkItem.detail = portrait ? QStringLiteral("已检出所有表均含主键，可支持高效数据切分与行校验")
                                   : QStringLiteral("未提供源库画像或无无主键表");
    }
    checks.push_back(noPkItem);

    // 10. Case-folding collision check.
    PreCheckItem caseItem;
    caseItem.id = QStringLiteral("case_collision");
    caseItem.category = QStringLiteral("大小写与命名规则");
    caseItem.title = QStringLiteral("对象大小写重名冲突检查");
    caseItem.canForceOverride = true;

    const TargetCaseRule targetCaseRule = describeTargetCaseRule(target.driver, dstDb.get(), cancel);

    QHash<QString, QVector<SourceNamedObject>> foldedGroups;
    QStringList foldedOrder;
    for (const auto &obj : sourceObjects) {
        const QString folded = obj.name.toCaseFolded();
        if (!foldedGroups.contains(folded))
            foldedOrder.append(folded);
        foldedGroups[folded].push_back(obj);
    }

    QStringList collisionSummaries;
    int collidingObjectCount = 0;
    for (const QString &folded : foldedOrder) {
        const QVector<SourceNamedObject> &group = foldedGroups[folded];
        if (group.size() <= 1)
            continue;
        bool multiSchemaGroup = false;
        const QString &firstSchema = group.first().schema;
        for (int i = 1; i < group.size(); ++i) {
            if (group[i].schema.compare(firstSchema, Qt::CaseInsensitive) != 0) {
                multiSchemaGroup = true;
                break;
            }
        }
        QStringList labels;
        for (const auto &entry : group) {
            const QString label = (multiSchemaGroup && !entry.schema.isEmpty())
                                      ? (entry.schema + QLatin1Char('.') + entry.name)
                                      : entry.name;
            labels.append(label);
            ++collidingObjectCount;
        }
        collisionSummaries.append(labels.join(QStringLiteral(" / ")));
    }

    if (!collisionSummaries.isEmpty()) {
        const QStringList previewGroups = collisionSummaries.mid(0, 10);
        caseItem.severity = PreCheckSeverity::Warning;
        caseItem.summary = quesail::trText(QStringLiteral("检测到 %1 组对象存在大小写折叠重名冲突（共 %2 个对象）"))
                               .arg(collisionSummaries.size())
                               .arg(collidingObjectCount);
        const QString modeDesc = (!caseSensitive || targetCaseRule.foldsOrCaseInsensitive)
                                     ? QStringLiteral("当前目标或匹配规则不区分大小写/存在折叠行为，迁移时极易发生覆盖或重名报错")
                                     : QStringLiteral("跨 Schema 或大小写折叠场景下仍存在冲突风险");
        caseItem.detail = quesail::trText(QStringLiteral("冲突对象组：%1%2；%3；目标端规则：%4；建议在迁移前重命名或分 Schema 映射"))
                              .arg(previewGroups.join(QStringLiteral("；")),
                                   collisionSummaries.size() > 10 ? QStringLiteral(" ...") : QString{},
                                   modeDesc,
                                   targetCaseRule.description);
    } else {
        caseItem.severity = PreCheckSeverity::Pass;
        caseItem.summary = QStringLiteral("未发现大小写折叠重名冲突");
        caseItem.detail = quesail::trText(QStringLiteral("已检查 %1 个源对象（匹配规则：%2），无大小写折叠重名；目标端规则：%3"))
                              .arg(sourceObjects.size())
                              .arg(caseSensitive ? QStringLiteral("区分大小写") : QStringLiteral("忽略大小写"),
                                   targetCaseRule.description);
    }
    checks.push_back(caseItem);

    return checks;
}

QString renderAssessmentReportHtml(const SourceDatabasePortrait &portrait, const MigrationStrategy &strategy,
                                   const QVector<PreCheckItem> &preChecks, const QString &sourceName,
                                   const QString &targetName) {
    QString html;
    html.reserve(16384);

    html += QStringLiteral(
        "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"UTF-8\">"
        "<title>数据库迁移评估报告</title>"
        "<style>"
        "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI','PingFang SC','Microsoft YaHei',sans-serif;"
        "color:#1f2937;background:#ffffff;margin:24px;line-height:1.55;font-size:13px;}"
        "h1{font-size:20px;margin:0 0 6px 0;color:#111827;}"
        "h2{font-size:15px;margin:22px 0 8px 0;padding-bottom:4px;border-bottom:1px solid #e5e7eb;color:#111827;}"
        ".meta{color:#4b5563;margin-bottom:16px;}"
        ".grid{display:flex;flex-wrap:wrap;gap:10px;margin:10px 0 14px 0;}"
        ".card{border:1px solid #e5e7eb;border-radius:6px;padding:10px 14px;min-width:150px;background:#f9fafb;}"
        ".card .k{font-size:11px;color:#6b7280;}"
        ".card .v{font-size:15px;font-weight:600;color:#111827;margin-top:2px;}"
        "table{width:100%;border-collapse:collapse;margin:8px 0 14px 0;font-size:12px;}"
        "th,td{border:1px solid #e5e7eb;padding:6px 8px;text-align:left;vertical-align:top;}"
        "th{background:#f3f4f6;font-weight:600;color:#374151;}"
        ".num{text-align:right;font-variant-numeric:tabular-nums;}"
        ".badge{display:inline-block;padding:1px 7px;border-radius:10px;font-size:11px;font-weight:600;}"
        ".pass{background:#dcfce7;color:#166534;}"
        ".warn{background:#fef3c7;color:#92400e;}"
        ".block{background:#fee2e2;color:#991b1b;}"
        ".ai{background:#dbeafe;color:#1e40af;}"
        "ul,ol{margin:6px 0 12px 20px;padding:0;}"
        "li{margin-bottom:4px;}"
        "</style></head><body>");

    const auto trH = [](const QString &s) { return quesail::trText(s).toHtmlEscaped(); };
    html += QStringLiteral("<h1>%1</h1>").arg(trH(QStringLiteral("数据库迁移评估报告")));
    html += QStringLiteral("<div class=\"meta\">%1</div>")
                .arg(quesail::trText(QStringLiteral("源数据库：%1 → 目标数据库：%2"))
                         .arg(QStringLiteral("<strong>%1</strong>").arg(sourceName.toHtmlEscaped()),
                              QStringLiteral("<strong>%1</strong>").arg(targetName.toHtmlEscaped())));

    // 1. Source basic info.
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("1. 源库基本信息")));
    html += QStringLiteral("<div class=\"grid\">");
    auto addCard = [&](const QString &k, const QString &v) {
        html += QStringLiteral("<div class=\"card\"><div class=\"k\">%1</div><div class=\"v\">%2</div></div>")
                    .arg(trH(k), v.toHtmlEscaped());
    };
    addCard(QStringLiteral("数据库类型"), databaseKindName(portrait.databaseKind));
    addCard(QStringLiteral("版本"), portrait.version.isEmpty() ? quesail::trText(QStringLiteral("未知")) : portrait.version);
    addCard(QStringLiteral("字符集 / 排序规则"),
            QStringLiteral("%1 / %2")
                .arg(portrait.charset.isEmpty() ? quesail::trText(QStringLiteral("未知")) : portrait.charset,
                     portrait.collation.isEmpty() ? quesail::trText(QStringLiteral("默认")) : portrait.collation));
    addCard(QStringLiteral("实例名称"), portrait.instanceName.isEmpty() ? QStringLiteral("-") : portrait.instanceName);
    addCard(QStringLiteral("对象总数"), QString::number(strategy.totalObjects));
    addCard(QStringLiteral("预估总行数"), QString::number(portrait.totalEstimatedRows));
    addCard(QStringLiteral("预估总体积"), formatMigrationBytes(portrait.totalEstimatedBytes));
    html += QStringLiteral("</div>");

    // 2. Schema summary.
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("2. Schema 概览")));
    if (portrait.schemas.isEmpty()) {
        html += QStringLiteral("<p>%1</p>").arg(trH(QStringLiteral("暂无 Schema 统计数据。")));
    } else {
        html += QStringLiteral("<table><tr><th>Schema</th><th class=\"num\">%1</th>"
                               "<th class=\"num\">%2</th><th class=\"num\">%3</th></tr>")
                    .arg(trH(QStringLiteral("表数量")),
                         trH(QStringLiteral("对象总数")),
                         trH(QStringLiteral("预估体积")));
        for (const auto &s : portrait.schemas) {
            html += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td><td class=\"num\">%3</td>"
                                   "<td class=\"num\">%4</td></tr>")
                        .arg(s.name.toHtmlEscaped())
                        .arg(s.tableCount)
                        .arg(s.objectCount)
                        .arg(formatMigrationBytes(s.estimatedBytes).toHtmlEscaped());
        }
        html += QStringLiteral("</table>");
    }

    // 3. Object counts.
    html += QStringLiteral("<h2>%1</h2><table><tr><th>%2</th><th class=\"num\">%3</th></tr>")
                .arg(trH(QStringLiteral("3. 对象分类统计")),
                     trH(QStringLiteral("对象类型")),
                     trH(QStringLiteral("数量")));
    static const MigrationObjectKind kOrder[] = {
        MigrationObjectKind::Table, MigrationObjectKind::View, MigrationObjectKind::MaterializedView,
        MigrationObjectKind::Function, MigrationObjectKind::Procedure, MigrationObjectKind::Trigger,
        MigrationObjectKind::Sequence, MigrationObjectKind::Type, MigrationObjectKind::Package,
        MigrationObjectKind::DbLink
    };
    for (MigrationObjectKind kind : kOrder) {
        const int count = portrait.objectCounts.value(kind, 0);
        if (count > 0 || kind == MigrationObjectKind::Table || kind == MigrationObjectKind::View) {
            html += QStringLiteral("<tr><td>%1</td><td class=\"num\">%2</td></tr>")
                        .arg(trH(migrationObjectKindLabel(kind)))
                        .arg(count);
        }
    }
    html += QStringLiteral("</table>");

    // 4. Top 10 largest tables.
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("4. Top 10 大表清单")));
    if (portrait.topLargestTables.isEmpty()) {
        html += QStringLiteral("<p>%1</p>").arg(trH(QStringLiteral("未发现用户表。")));
    } else {
        html += QStringLiteral("<table><tr><th>Schema</th><th>%1</th><th class=\"num\">%2</th>"
                               "<th class=\"num\">%3</th><th>%4</th></tr>")
                    .arg(trH(QStringLiteral("表名")),
                         trH(QStringLiteral("行数")),
                         trH(QStringLiteral("预估体积")),
                         trH(QStringLiteral("特征标记")));
        for (const auto &t : portrait.topLargestTables) {
            QStringList flags;
            if (!t.hasPrimaryKey)
                flags << quesail::trText(QStringLiteral("无主键"));
            if (t.hasLob)
                flags << quesail::trText(QStringLiteral("含 LOB"));
            if (t.isPartitioned)
                flags << quesail::trText(QStringLiteral("分区表"));
            if (t.hasTrigger)
                flags << quesail::trText(QStringLiteral("含触发器"));
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"num\">%3</td>"
                                   "<td class=\"num\">%4</td><td>%5</td></tr>")
                        .arg(t.schema.toHtmlEscaped(), t.name.toHtmlEscaped())
                        .arg(t.rowCount)
                        .arg(formatMigrationBytes(t.sizeBytes).toHtmlEscaped(),
                             flags.isEmpty() ? trH(QStringLiteral("标准表")) : flags.join(QStringLiteral("、")).toHtmlEscaped());
        }
        html += QStringLiteral("</table>");
    }

    // 5. Focus lists (LOB / Partitioned / No-PK / Triggered).
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("5. 重点关注对象清单")));
    auto appendFocusSection = [&](const QString &label, const QVector<SourceTablePortrait> &list, bool showLobCols) {
        html += QStringLiteral("<p><strong>%1</strong> ")
                    .arg(quesail::trText(QStringLiteral("%1（%2 张）：")).arg(trH(label)).arg(list.size()));
        if (list.isEmpty()) {
            html += trH(QStringLiteral("无")) + QStringLiteral("</p>");
            return;
        }
        QStringList items;
        for (const auto &t : list) {
            QString entry = t.schema.isEmpty() ? t.name : (t.schema + QLatin1Char('.') + t.name);
            if (showLobCols && !t.lobColumns.isEmpty())
                entry += QStringLiteral(" [%1]").arg(t.lobColumns.join(QStringLiteral(", ")));
            items.append(entry.toHtmlEscaped());
        }
        html += items.join(QStringLiteral("、")) + QStringLiteral("</p>");
    };
    appendFocusSection(QStringLiteral("大对象 LOB 表"), portrait.lobTables, true);
    appendFocusSection(QStringLiteral("分区表"), portrait.partitionedTables, false);
    appendFocusSection(QStringLiteral("无主键表"), portrait.noPrimaryKeyTables, false);
    appendFocusSection(QStringLiteral("含触发器表"), portrait.triggeredTables, false);

    html += QStringLiteral("<p><strong>%1</strong> ")
                .arg(quesail::trText(QStringLiteral("外键循环依赖（%1 组）：")).arg(portrait.circularFkTables.size()));
    if (portrait.circularFkTables.isEmpty()) {
        html += trH(QStringLiteral("无")) + QStringLiteral("</p>");
    } else {
        QStringList cycleItems;
        for (const CircularDependencyCycle &cycle : portrait.circularFkTables) {
            const QString text =
                cycle.detail.isEmpty()
                    ? (cycle.tables.isEmpty()
                           ? QString{}
                           : (cycle.tables + QStringList{cycle.tables.first()}).join(QStringLiteral(" -> ")))
                    : cycle.detail;
            if (!text.isEmpty())
                cycleItems.append(text.toHtmlEscaped());
        }
        html += cycleItems.join(QStringLiteral("；")) + QStringLiteral("</p>");
    }

    // 6. Compatibility risks.
    html += QStringLiteral("<h2>%1</h2>")
                .arg(quesail::trText(QStringLiteral("6. 兼容性风险项（%1 项）")).arg(portrait.compatibilityRisks.size()).toHtmlEscaped());
    if (portrait.compatibilityRisks.isEmpty()) {
        html += QStringLiteral("<p>%1</p>").arg(trH(QStringLiteral("未检测到跨库兼容性风险。")));
    } else {
        html += QStringLiteral("<table><tr><th>Schema</th><th>%1</th><th>%2</th>"
                               "<th>%3</th><th>%4</th><th>%5</th></tr>")
                    .arg(trH(QStringLiteral("对象")),
                         trH(QStringLiteral("类型")),
                         trH(QStringLiteral("风险分类")),
                         trH(QStringLiteral("详情")),
                         trH(QStringLiteral("建议处理")));
        for (const auto &r : portrait.compatibilityRisks) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td></tr>")
                        .arg(r.schema.toHtmlEscaped(),
                             r.objectName.toHtmlEscaped(),
                             trH(migrationObjectKindLabel(r.kind)),
                             trH(r.riskCategory),
                             trH(r.detail),
                             handlingBadgeHtml(r.recommendedHandling));
        }
        html += QStringLiteral("</table>");
    }

    // 7. Migration strategy.
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("7. 迁移策略与耗时预估")));
    html += QStringLiteral("<p>%1</p>")
                .arg(quesail::trText(QStringLiteral("预估迁移总耗时：%1"))
                         .arg(quesail::trText(QStringLiteral("%1 ~ %2 秒"))
                                  .arg(strategy.estimatedMinSeconds)
                                  .arg(strategy.estimatedMaxSeconds))
                         .toHtmlEscaped());
    if (!strategy.targetInitRecommendations.isEmpty()) {
        html += QStringLiteral("<p><strong>%1</strong></p><ul>").arg(trH(QStringLiteral("目标库初始化建议：")));
        for (const QString &rec : strategy.targetInitRecommendations)
            html += QStringLiteral("<li>%1</li>").arg(trH(rec));
        html += QStringLiteral("</ul>");
    }
    if (!strategy.recommendedOrder.isEmpty()) {
        html += QStringLiteral("<p><strong>%1</strong></p><ol>").arg(trH(QStringLiteral("推荐迁移顺序：")));
        for (const QString &step : strategy.recommendedOrder)
            html += QStringLiteral("<li>%1</li>").arg(trH(step));
        html += QStringLiteral("</ol>");
    }

    // 8. 10-dimension pre-checks.
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("8. 十维度迁移前预检结果")));
    if (preChecks.isEmpty()) {
        html += QStringLiteral("<p>%1</p>").arg(trH(QStringLiteral("尚未执行迁移前预检。")));
    } else {
        html += QStringLiteral("<table><tr><th>%1</th><th>%2</th><th>%3</th>"
                               "<th>%4</th><th>%5</th><th>%6</th></tr>")
                    .arg(trH(QStringLiteral("检查维度")),
                         trH(QStringLiteral("检查项")),
                         trH(QStringLiteral("状态")),
                         trH(QStringLiteral("摘要")),
                         trH(QStringLiteral("详细说明")),
                         trH(QStringLiteral("可强制跳过")));
        for (const auto &c : preChecks) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td></tr>")
                        .arg(trH(c.category),
                             trH(c.title),
                             severityBadgeHtml(c.severity),
                             trH(c.summary),
                             trH(c.detail),
                             trH(c.canForceOverride ? QStringLiteral("是") : QStringLiteral("否")));
        }
        html += QStringLiteral("</table>");
    }

    html += QStringLiteral("</body></html>");
    return html;
}

} // namespace quesail
