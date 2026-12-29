// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/query_service.hpp"
#include "quesail/result_profiler.hpp"
#include "sqlite_fixture.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <optional>

using namespace quesail;

namespace {

enum class EngineCategory {
    EmbeddedSql,
    RelationalSql,
    OlapSql,
    NoSqlKv,
    NoSqlDocument,
    NoSqlSearch,
    NoSqlWideColumn,
    NoSqlGraph
};

QString categoryKey(EngineCategory cat) {
    switch (cat) {
    case EngineCategory::EmbeddedSql: return QStringLiteral("embedded-sql");
    case EngineCategory::RelationalSql: return QStringLiteral("relational-sql");
    case EngineCategory::OlapSql: return QStringLiteral("olap-sql");
    case EngineCategory::NoSqlKv: return QStringLiteral("nosql-kv");
    case EngineCategory::NoSqlDocument: return QStringLiteral("nosql-document");
    case EngineCategory::NoSqlSearch: return QStringLiteral("nosql-search");
    case EngineCategory::NoSqlWideColumn: return QStringLiteral("nosql-wide-column");
    case EngineCategory::NoSqlGraph: return QStringLiteral("nosql-graph");
    }
    return QStringLiteral("unknown");
}

bool isSqlCategory(EngineCategory cat) {
    return cat == EngineCategory::EmbeddedSql ||
           cat == EngineCategory::RelationalSql ||
           cat == EngineCategory::OlapSql;
}

struct EngineDescriptor {
    int rank;
    DatabaseKind kind;
    const char* name;
    const char* kindKey;
    const char* envPrefix;
    const char* legacyEnvPrefix;
    const char* tier;
    EngineCategory category;
    int defaultPort;
    int composePort;
    const char* defaultUser;
    const char* defaultDatabase;
    const char* defaultSchema;
    bool supportsTransactions;
    bool supportsStandardUpdateDelete;
};

constexpr EngineDescriptor kTop20Engines[] = {
    {1,  DatabaseKind::SQLite,        "SQLite",        "sqlite",        "QUESAIL_LIVE_SQLITE",     nullptr,                 "embedded", EngineCategory::EmbeddedSql,     0,     0,     "",        "",         "main",    true,  true},
    {2,  DatabaseKind::DuckDb,        "DuckDB",        "duckdb",        "QUESAIL_LIVE_DUCKDB",     nullptr,                 "embedded", EngineCategory::EmbeddedSql,     0,     0,     "",        "",         "main",    true,  true},
    {3,  DatabaseKind::MySQL,         "MySQL",         "mysql",         "QUESAIL_LIVE_MYSQL",      nullptr,                 "core",     EngineCategory::RelationalSql,   3306,  33106, "root",    "quesail",  "",        true,  true},
    {4,  DatabaseKind::PostgreSQL,    "PostgreSQL",    "postgres",      "QUESAIL_LIVE_PG",         nullptr,                 "core",     EngineCategory::RelationalSql,   5432,  54432, "postgres","postgres", "public",  true,  true},
    {5,  DatabaseKind::Oracle,        "Oracle",        "oracle",        "QUESAIL_LIVE_ORACLE",     nullptr,                 "external", EngineCategory::RelationalSql,   1521,  0,     "",        "",         "",        true,  true},
    {6,  DatabaseKind::SQLServer,     "SQLServer",     "sqlserver",     "QUESAIL_LIVE_SQLSERVER",  "QUESAIL_LIVE_MSSQL",    "extended", EngineCategory::RelationalSql,   1433,  14433, "sa",      "master",   "dbo",     true,  true},
    {7,  DatabaseKind::Dameng,        "Dameng",        "dameng",        "QUESAIL_LIVE_DAMENG",     nullptr,                 "external", EngineCategory::RelationalSql,   5236,  0,     "SYSDBA",  "",         "SYSDBA",  true,  true},
    {8,  DatabaseKind::Kingbase,      "Kingbase",      "kingbase",      "QUESAIL_LIVE_KINGBASE",   nullptr,                 "external", EngineCategory::RelationalSql,   54321, 0,     "system",  "test",     "public",  true,  true},
    {9,  DatabaseKind::OceanBase,     "OceanBase",     "oceanbase",     "QUESAIL_LIVE_OB",         "QUESAIL_LIVE_OCEANBASE","external", EngineCategory::RelationalSql,   2881,  0,     "root",    "test",     "",        true,  true},
    {10, DatabaseKind::ClickHouse,    "ClickHouse",    "clickhouse",    "QUESAIL_LIVE_CLICKHOUSE", nullptr,                 "core",     EngineCategory::OlapSql,         9000,  19000, "default", "default",  "",        false, false},
    {11, DatabaseKind::Doris,         "Doris",         "doris",         "QUESAIL_LIVE_DORIS",      nullptr,                 "olap",     EngineCategory::OlapSql,         9030,  39030, "root",    "",         "",        false, true},
    {12, DatabaseKind::Redis,         "Redis",         "redis",         "QUESAIL_LIVE_REDIS",      nullptr,                 "core",     EngineCategory::NoSqlKv,         6379,  16379, "",        "",         "",        false, false},
    {13, DatabaseKind::MongoDb,       "MongoDb",       "mongodb",       "QUESAIL_LIVE_MONGO",      nullptr,                 "core",     EngineCategory::NoSqlDocument,   27017, 27117, "",        "admin",    "",        false, false},
    {14, DatabaseKind::Elasticsearch, "Elasticsearch", "elasticsearch", "QUESAIL_LIVE_ES",         nullptr,                 "extended", EngineCategory::NoSqlSearch,     9200,  19200, "",        "",         "",        false, false},
    {15, DatabaseKind::MariaDB,       "MariaDB",       "mariadb",       "QUESAIL_LIVE_MARIADB",    nullptr,                 "core",     EngineCategory::RelationalSql,   3306,  33107, "root",    "quesail",  "",        true,  true},
    {16, DatabaseKind::TiDB,          "TiDB",          "tidb",          "QUESAIL_LIVE_TIDB",       nullptr,                 "olap",     EngineCategory::RelationalSql,   4000,  34000, "root",    "test",     "",        true,  true},
    {17, DatabaseKind::StarRocks,     "StarRocks",     "starrocks",     "QUESAIL_LIVE_STARROCKS",  nullptr,                 "olap",     EngineCategory::OlapSql,         9030,  0,     "root",    "",         "",        false, true},
    {18, DatabaseKind::OpenGauss,     "OpenGauss",     "opengauss",     "QUESAIL_LIVE_OPENGAUSS",  nullptr,                 "olap",     EngineCategory::RelationalSql,   5432,  55432, "gaussdb", "postgres", "public",  true,  true},
    {19, DatabaseKind::Cassandra,     "Cassandra",     "cassandra",     "QUESAIL_LIVE_CASSANDRA",  nullptr,                 "extended", EngineCategory::NoSqlWideColumn, 9042,  19042, "",        "",         "",        false, false},
    {20, DatabaseKind::Neo4j,         "Neo4j",         "neo4j",         "QUESAIL_LIVE_NEO4J",      nullptr,                 "extended", EngineCategory::NoSqlGraph,      7687,  17687, "neo4j",   "neo4j",    "",        false, false},
};

constexpr int kTop20Count = int(sizeof(kTop20Engines) / sizeof(kTop20Engines[0]));

const EngineDescriptor* findDescriptor(DatabaseKind kind) {
    for (int i = 0; i < kTop20Count; ++i) {
        if (kTop20Engines[i].kind == kind)
            return &kTop20Engines[i];
    }
    return nullptr;
}

QSet<QString> skippedEngineTokens() {
    QSet<QString> tokens;
    const QString raw = qEnvironmentVariable("QUESAIL_LIVE_SKIP_ENGINES");
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString normalized = parts.at(i).trimmed().toLower();
        if (!normalized.isEmpty())
            tokens.insert(normalized);
    }
    return tokens;
}

bool isEngineExplicitlySkipped(const EngineDescriptor& desc) {
    if (desc.kind == DatabaseKind::SQLite)
        return false; // SQLite always runs locally and never skips.
    const QSet<QString> skip = skippedEngineTokens();
    return skip.contains(QString::fromLatin1(desc.name).toLower()) ||
           skip.contains(QString::fromLatin1(desc.kindKey).toLower());
}

QString envWithLegacy(const char* prefix, const char* legacyPrefix, const char* suffix, const QString& fallback = {}) {
    const QByteArray primaryKey = QByteArray(prefix) + suffix;
    if (qEnvironmentVariableIsSet(primaryKey.constData()))
        return qEnvironmentVariable(primaryKey.constData());
    if (legacyPrefix) {
        const QByteArray legacyKey = QByteArray(legacyPrefix) + suffix;
        if (qEnvironmentVariableIsSet(legacyKey.constData()))
            return qEnvironmentVariable(legacyKey.constData());
    }
    return fallback;
}

std::optional<int> parseValidPort(const QByteArray& varName) {
    if (!qEnvironmentVariableIsSet(varName.constData()))
        return std::nullopt;
    bool ok = false;
    const int port = qEnvironmentVariableIntValue(varName.constData(), &ok);
    if (!ok || port <= 0 || port > 65535)
        return std::nullopt;
    return port;
}

std::optional<ConnectionProfile> loadLiveProfile(const EngineDescriptor& desc,
                                                 DatabaseKind effectiveKindOverride = DatabaseKind::Unknown,
                                                 const char* overridePrefix = nullptr) {
    const char* prefix = overridePrefix ? overridePrefix : desc.envPrefix;
    const char* legacy = overridePrefix ? nullptr : desc.legacyEnvPrefix;

    std::optional<int> portOpt = parseValidPort(QByteArray(prefix) + "_PORT");
    const char* activePrefix = prefix;
    if (!portOpt.has_value() && legacy) {
        portOpt = parseValidPort(QByteArray(legacy) + "_PORT");
        if (portOpt.has_value())
            activePrefix = legacy;
    }
    if (!portOpt.has_value())
        return std::nullopt;

    const DatabaseKind kind = (effectiveKindOverride == DatabaseKind::Unknown)
        ? desc.kind
        : effectiveKindOverride;

    ConnectionProfile p;
    p.id = QStringLiteral("top20-%1").arg(QString::fromLatin1(desc.kindKey));
    p.name = QStringLiteral("Top20 Live %1").arg(QString::fromLatin1(desc.name));
    p.driver = kind;
    p.host = qEnvironmentVariable((QByteArray(activePrefix) + "_HOST").constData(), QStringLiteral("127.0.0.1"));
    p.port = *portOpt;
    p.user = envWithLegacy(activePrefix, nullptr, "_USER", QString::fromUtf8(desc.defaultUser));
    p.password = envWithLegacy(activePrefix, nullptr, "_PASSWORD");
    p.database = envWithLegacy(activePrefix, nullptr, "_DB", QString::fromUtf8(desc.defaultDatabase));
    p.jdbcDriverJar = envWithLegacy(activePrefix, nullptr, "_JAR");
    p.tls = qEnvironmentVariableIntValue((QByteArray(activePrefix) + "_TLS").constData()) == 1;
    p.credentialSource = p.password.isEmpty()
        ? CredentialSource::Passwordless
        : CredentialSource::Prompt;
    p.advanced.connectTimeout = 8;
    p.advanced.readTimeout = 25;
    p.advanced.writeTimeout = 20;
    return p;
}

QString uniqueTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(8).toLower();
}

QString uniqueTableName(DatabaseKind kind) {
    const QString tag = uniqueTag();
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
        return QStringLiteral("Q_TOP20_") + tag.toUpper();
    return QStringLiteral("q_top20_") + tag;
}

QString qualifyName(DatabaseKind kind, const QString& schema, const QString& table) {
    const QString qTbl = quoteIdentifier(table, kind);
    const QString s = schema.trimmed();
    return s.isEmpty() ? qTbl : quoteIdentifier(s, kind) + QLatin1Char('.') + qTbl;
}

QString resolveActiveSchema(const EngineDescriptor& desc, const ConnectionProfile& profile) {
    const QString envSchema = envWithLegacy(desc.envPrefix, desc.legacyEnvPrefix, "_SCHEMA");
    if (!envSchema.trimmed().isEmpty())
        return envSchema.trimmed();
    if (usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng)
        return profile.user.trimmed().toUpper();
    if (isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver))
        return profile.database.trimmed();
    return QString::fromUtf8(desc.defaultSchema);
}

QString createTableDdl(DatabaseKind kind, const QString& qualifiedTable) {
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qLabel = quoteIdentifier(QStringLiteral("label"), kind);
    const QString qAmount = quoteIdentifier(QStringLiteral("amount"), kind);
    const QString qNote = quoteIdentifier(QStringLiteral("note"), kind);

    if (kind == DatabaseKind::ClickHouse) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 Int32, %3 String, %4 Nullable(Float64), %5 Nullable(String)) "
            "ENGINE = MergeTree() ORDER BY %2")
            .arg(qualifiedTable, qId, qLabel, qAmount, qNote);
    }
    if (isAnalyticalMySql(kind)) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INT NOT NULL, %3 VARCHAR(64), %4 DOUBLE, %5 VARCHAR(128)) "
            "UNIQUE KEY(%2) DISTRIBUTED BY HASH(%2) BUCKETS 1 "
            "PROPERTIES (\"replication_num\" = \"1\")")
            .arg(qualifiedTable, qId, qLabel, qAmount, qNote);
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INTEGER PRIMARY KEY, %3 VARCHAR(64), %4 DOUBLE PRECISION, %5 VARCHAR(128))")
            .arg(qualifiedTable, qId, qLabel, qAmount, qNote);
    }
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral(
            "CREATE TABLE %1 (%2 INT PRIMARY KEY, %3 NVARCHAR(64), %4 FLOAT, %5 NVARCHAR(128))")
            .arg(qualifiedTable, qId, qLabel, qAmount, qNote);
    }
    return QStringLiteral(
        "CREATE TABLE %1 (%2 INT PRIMARY KEY, %3 VARCHAR(64), %4 DOUBLE PRECISION, %5 VARCHAR(128))")
        .arg(qualifiedTable, qId, qLabel, qAmount, qNote);
}

QString dropTableDdl(DatabaseKind kind, const QString& qualifiedTable) {
    if (usesOracleSql(kind))
        return QStringLiteral("DROP TABLE %1 PURGE").arg(qualifiedTable);
    if (kind == DatabaseKind::Dameng)
        return QStringLiteral("DROP TABLE %1").arg(qualifiedTable);
    if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Kingbase || kind == DatabaseKind::OpenGauss)
        return QStringLiteral("DROP TABLE IF EXISTS %1 CASCADE").arg(qualifiedTable);
    return QStringLiteral("DROP TABLE IF EXISTS %1").arg(qualifiedTable);
}

QueryLimits defaultLimits() {
    QueryLimits lim;
    lim.maxRows = 200;
    lim.maxBytes = 2 * 1024 * 1024;
    lim.maxCellBytes = 65536;
    return lim;
}

void execBestEffort(Database& db, const QString& sql, const Cancellation& cancel) {
    try {
        (void)db.execute(sql, defaultLimits(), cancel);
    } catch (const std::exception&) {
    }
}

struct EngineReport {
    int rank = 0;
    QString engine;
    QString kindKey;
    QString tier;
    QString category;
    QString status = QStringLiteral("skip");
    qint64 elapsedMs = 0;
    int checksPassed = 0;
    int checksTotal = 0;
    QString serverVersion;
    QString detail;

    void addCheck(bool ok, const QString& failHint = {}) {
        ++checksTotal;
        if (ok) {
            ++checksPassed;
        } else if (detail.isEmpty() && !failHint.isEmpty()) {
            detail = failHint;
        }
    }

    QJsonObject toJson() const {
        QJsonObject obj;
        obj.insert(QStringLiteral("rank"), rank);
        obj.insert(QStringLiteral("engine"), engine);
        obj.insert(QStringLiteral("kindKey"), kindKey);
        obj.insert(QStringLiteral("tier"), tier);
        obj.insert(QStringLiteral("category"), category);
        obj.insert(QStringLiteral("status"), status);
        obj.insert(QStringLiteral("elapsedMs"), elapsedMs);
        obj.insert(QStringLiteral("checksPassed"), checksPassed);
        obj.insert(QStringLiteral("checksTotal"), checksTotal);
        obj.insert(QStringLiteral("serverVersion"), serverVersion);
        obj.insert(QStringLiteral("detail"), detail);
        return obj;
    }
};

struct ReportGuard {
    EngineReport report;
    QElapsedTimer timer;
    QVector<EngineReport>* sink = nullptr;
    bool finalized = false;

    ReportGuard(const EngineDescriptor& desc, QVector<EngineReport>* target)
        : sink(target) {
        report.rank = desc.rank;
        report.engine = QString::fromLatin1(desc.name);
        report.kindKey = QString::fromLatin1(desc.kindKey);
        report.tier = QString::fromLatin1(desc.tier);
        report.category = categoryKey(desc.category);
        timer.start();
    }

    void addCheck(bool ok, const QString& failHint = {}) {
        report.addCheck(ok, failHint);
    }

    void markSkip(const QString& reason) {
        report.status = QStringLiteral("skip");
        report.detail = reason;
        finalize();
    }

    void markPass(const QString& note = {}) {
        report.status = QStringLiteral("pass");
        if (!note.isEmpty())
            report.detail = note;
        finalize();
    }

    void markFail(const QString& reason) {
        report.status = QStringLiteral("fail");
        if (!reason.isEmpty())
            report.detail = reason;
        finalize();
    }

    void finalize() {
        if (finalized)
            return;
        finalized = true;
        report.elapsedMs = timer.elapsed();
        if (sink) {
            bool updated = false;
            for (int i = 0; i < int(sink->size()); ++i) {
                if (sink->at(i).kindKey == report.kindKey) {
                    (*sink)[i] = report;
                    updated = true;
                    break;
                }
            }
            if (!updated)
                sink->append(report);
        }
    }

    ~ReportGuard() {
        if (!finalized) {
            if (report.status == QStringLiteral("skip") && report.checksTotal > 0 && report.checksPassed < report.checksTotal) {
                report.status = QStringLiteral("fail");
            }
            finalize();
        }
    }
};

void writeReportJsonIfRequested(const QVector<EngineReport>& reports) {
    const QString outPath = qEnvironmentVariable("QUESAIL_TOP20_REPORT_JSON").trimmed();
    if (outPath.isEmpty())
        return;

    QJsonArray arr;
    QFile readFile(outPath);
    if (readFile.exists() && readFile.open(QIODevice::ReadOnly)) {
        const QJsonDocument existingDoc = QJsonDocument::fromJson(readFile.readAll());
        if (existingDoc.isArray())
            arr = existingDoc.array();
        readFile.close();
    }

    // Merge by kindKey so selective re-runs update prior rows cleanly.
    for (int i = 0; i < int(reports.size()); ++i) {
        const QJsonObject incoming = reports.at(i).toJson();
        const QString key = incoming.value(QStringLiteral("kindKey")).toString();
        bool replaced = false;
        for (int j = 0; j < int(arr.size()); ++j) {
            if (arr.at(j).toObject().value(QStringLiteral("kindKey")).toString() == key) {
                arr.replace(j, incoming);
                replaced = true;
                break;
            }
        }
        if (!replaced)
            arr.append(incoming);
    }

    const QFileInfo fi(outPath);
    QDir().mkpath(fi.absolutePath());
    QFile outFile(outPath);
    if (outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        outFile.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        outFile.close();
    }
}

void verifySqlEngineChecks(Database& db,
                           const EngineDescriptor& desc,
                           const ConnectionProfile& profile,
                           ReportGuard& rec,
                           QString* failureOut) {
    const DatabaseKind kind = profile.driver;
    const auto cancel = cancellation();
    const QueryLimits lim = defaultLimits();

    // 1. Ping via connectionTestProbe
    const QString probeSql = connectionTestProbe(kind);
    const QueryResult probeRes = db.execute(probeSql, lim, cancel);
    rec.addCheck(probeRes.error.isEmpty() && !probeRes.cancelled,
                 QStringLiteral("probe failed: ") + probeRes.error);
    if (!probeRes.error.isEmpty() || probeRes.cancelled) {
        *failureOut = QStringLiteral("connectionTestProbe(%1) failed: %2").arg(probeSql, probeRes.error);
        return;
    }

    // 2. Server version
    const QString ver = db.serverVersion().trimmed();
    rec.report.serverVersion = ver;
    rec.addCheck(!ver.isEmpty(), QStringLiteral("empty serverVersion"));

    // 3. Create isolated temporary table + cleanup guard
    const QString schema = resolveActiveSchema(desc, profile);
    const QString tblName = uniqueTableName(kind);
    const QString qTbl = qualifyName(kind, schema, tblName);
    const QString qId = quoteIdentifier(QStringLiteral("id"), kind);
    const QString qLabel = quoteIdentifier(QStringLiteral("label"), kind);
    const QString qAmount = quoteIdentifier(QStringLiteral("amount"), kind);
    const QString qNote = quoteIdentifier(QStringLiteral("note"), kind);

    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, dropTableDdl(kind, qTbl), cancellation());
    });

    const QueryResult createRes = db.execute(createTableDdl(kind, qTbl), lim, cancel);
    rec.addCheck(createRes.error.isEmpty() && !createRes.cancelled,
                 QStringLiteral("CREATE TABLE failed: ") + createRes.error);
    if (!createRes.error.isEmpty()) {
        *failureOut = QStringLiteral("CREATE TABLE failed: %1").arg(createRes.error);
        return;
    }

    // 4. INSERT 4 rows (including NULL and empty string for profiling)
    const QStringList inserts = QStringList{
        QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (1, 'alpha', 10.5, 'ok')").arg(qTbl, qId, qLabel, qAmount, qNote),
        QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (2, 'beta', 20.0, NULL)").arg(qTbl, qId, qLabel, qAmount, qNote),
        QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (3, 'alpha', 0.0, '')").arg(qTbl, qId, qLabel, qAmount, qNote),
        QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (4, 'gamma', -5.5, 'neg')").arg(qTbl, qId, qLabel, qAmount, qNote)
    };
    bool insertOk = true;
    QString insertErr;
    for (int i = 0; i < int(inserts.size()); ++i) {
        const QueryResult ir = db.execute(inserts.at(i), lim, cancel);
        if (!ir.error.isEmpty() || ir.cancelled) {
            insertOk = false;
            insertErr = ir.error;
            break;
        }
    }
    rec.addCheck(insertOk, QStringLiteral("INSERT failed: ") + insertErr);
    if (!insertOk) {
        *failureOut = QStringLiteral("INSERT failed: %1").arg(insertErr);
        return;
    }

    // 5. SELECT round-trip
    const QString selSql = QStringLiteral("SELECT %1, %2, %3, %4 FROM %5 ORDER BY %1")
                               .arg(qId, qLabel, qAmount, qNote, qTbl);
    const QueryResult selRes = db.execute(selSql, lim, cancel);
    const bool selOk = selRes.error.isEmpty() && !selRes.cancelled && int(selRes.rows.size()) == 4;
    rec.addCheck(selOk, QStringLiteral("SELECT failed or row count != 4: ") + selRes.error);
    if (!selOk) {
        *failureOut = QStringLiteral("SELECT failed (rows=%1): %2").arg(int(selRes.rows.size())).arg(selRes.error);
        return;
    }

    // 6. UPDATE + DELETE round-trip (where standard DML UPDATE/DELETE is supported)
    if (desc.supportsStandardUpdateDelete) {
        const QueryResult updRes = db.execute(
            QStringLiteral("UPDATE %1 SET %2 = 'beta-2' WHERE %3 = 2").arg(qTbl, qLabel, qId),
            lim, cancel);
        const QueryResult chkUpd = db.execute(
            QStringLiteral("SELECT %1 FROM %2 WHERE %3 = 2").arg(qLabel, qTbl, qId),
            lim, cancel);
        const bool updOk = updRes.error.isEmpty() && chkUpd.error.isEmpty() &&
                           int(chkUpd.rows.size()) == 1 &&
                           chkUpd.rows.at(0).value(0).toString() == QStringLiteral("beta-2");
        rec.addCheck(updOk, QStringLiteral("UPDATE round-trip failed: ") + updRes.error + chkUpd.error);
        if (!updOk) {
            *failureOut = QStringLiteral("UPDATE round-trip failed");
            return;
        }

        const QueryResult insTmp = db.execute(
            QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (99, 'tmp', 1.0, 'del')")
                .arg(qTbl, qId, qLabel, qAmount, qNote),
            lim, cancel);
        const QueryResult delRes = db.execute(
            QStringLiteral("DELETE FROM %1 WHERE %2 = 99").arg(qTbl, qId),
            lim, cancel);
        const QueryResult chkDel = db.execute(
            QStringLiteral("SELECT COUNT(*) FROM %1").arg(qTbl),
            lim, cancel);
        const bool delOk = insTmp.error.isEmpty() && delRes.error.isEmpty() && chkDel.error.isEmpty() &&
                           int(chkDel.rows.size()) == 1 && chkDel.rows.at(0).value(0).toLongLong() == 4;
        rec.addCheck(delOk, QStringLiteral("DELETE round-trip failed: ") + delRes.error + chkDel.error);
        if (!delOk) {
            *failureOut = QStringLiteral("DELETE round-trip failed");
            return;
        }
    }

    // 7. Transaction rollback + commit check (where supported)
    if (desc.supportsTransactions) {
        bool txOk = false;
        const QueryResult beginRb = db.transaction(TransactionAction::Begin, cancel);
        if (beginRb.error.isEmpty()) {
            const QueryResult insRb = db.execute(
                QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (201, 'rb', 1.0, 'rb')")
                    .arg(qTbl, qId, qLabel, qAmount, qNote),
                lim, cancel);
            const QueryResult rbRes = db.transaction(TransactionAction::Rollback, cancel);
            const QueryResult afterRb = db.execute(
                QStringLiteral("SELECT COUNT(*) FROM %1 WHERE %2 = 201").arg(qTbl, qId),
                lim, cancel);
            const bool rollbackWorked = insRb.error.isEmpty() && rbRes.error.isEmpty() &&
                                        afterRb.error.isEmpty() && int(afterRb.rows.size()) == 1 &&
                                        afterRb.rows.at(0).value(0).toLongLong() == 0;

            bool commitWorked = false;
            const QueryResult beginCm = db.transaction(TransactionAction::Begin, cancel);
            if (beginCm.error.isEmpty()) {
                const QueryResult insCm = db.execute(
                    QStringLiteral("INSERT INTO %1 (%2, %3, %4, %5) VALUES (202, 'cm', 2.0, 'cm')")
                        .arg(qTbl, qId, qLabel, qAmount, qNote),
                    lim, cancel);
                const QueryResult cmRes = db.transaction(TransactionAction::Commit, cancel);
                const QueryResult afterCm = db.execute(
                    QStringLiteral("SELECT COUNT(*) FROM %1 WHERE %2 = 202").arg(qTbl, qId),
                    lim, cancel);
                commitWorked = insCm.error.isEmpty() && cmRes.error.isEmpty() &&
                               afterCm.error.isEmpty() && int(afterCm.rows.size()) == 1 &&
                               afterCm.rows.at(0).value(0).toLongLong() == 1;
                execBestEffort(db, QStringLiteral("DELETE FROM %1 WHERE %2 = 202").arg(qTbl, qId), cancel);
            }
            txOk = rollbackWorked && commitWorked;
        }
        rec.addCheck(txOk, QStringLiteral("transaction rollback/commit check failed"));
        if (!txOk) {
            *failureOut = QStringLiteral("transaction rollback/commit verification failed");
            return;
        }
    }

    // 8. Client-side computeDatasetProfile + server-side plan/merge round-trip
    const DatasetProfileReport clientProf = computeDatasetProfile(selRes, {}, cancel);
    const bool clientProfOk = !clientProf.cancelled && clientProf.totalRows == 4 && clientProf.columnCount == 4;
    rec.addCheck(clientProfOk, QStringLiteral("computeDatasetProfile mismatch"));
    if (!clientProfOk) {
        *failureOut = QStringLiteral("computeDatasetProfile returned unexpected stats");
        return;
    }

    const bool profSupported = supportsServerSideDatasetProfiling(kind);
    rec.addCheck(profSupported, QStringLiteral("expected supportsServerSideDatasetProfiling == true"));
    if (!profSupported) {
        *failureOut = QStringLiteral("supportsServerSideDatasetProfiling returned false for SQL engine");
        return;
    }

    ServerProfileTarget target;
    target.driver = kind;
    target.database = profile.database;
    target.schema = schema;
    target.tableName = tblName;
    target.columns = QStringList{
        QStringLiteral("id"), QStringLiteral("label"), QStringLiteral("amount"), QStringLiteral("note")
    };
    target.columnTypes = QStringList{
        QStringLiteral("int"), QStringLiteral("varchar(64)"), QStringLiteral("double"), QStringLiteral("varchar(128)")
    };

    const ServerProfilePlan plan = buildServerProfilePlan(target, 4);
    rec.addCheck(plan.supported && !plan.batches.isEmpty(),
                 QStringLiteral("buildServerProfilePlan failed: ") + plan.error);
    if (!plan.supported || plan.batches.isEmpty()) {
        *failureOut = QStringLiteral("buildServerProfilePlan failed: %1").arg(plan.error);
        return;
    }

    DatasetProfileReport serverReport;
    serverReport.columnCount = int(target.columns.size());
    for (int i = 0; i < int(target.columns.size()); ++i) {
        ColumnProfile col;
        col.columnIndex = i;
        col.columnName = target.columns.at(i);
        col.declaredType = target.columnTypes.at(i);
        serverReport.columns.append(col);
    }

    bool mergeOk = true;
    QString mergeErr;
    for (int i = 0; i < int(plan.batches.size()); ++i) {
        const ServerProfileBatchPlan& batch = plan.batches.at(i);
        const QueryResult batchRes = db.execute(batch.sql, lim, cancel);
        if (!batchRes.error.isEmpty() || batchRes.cancelled || batchRes.rows.isEmpty()) {
            mergeOk = false;
            mergeErr = batchRes.error.isEmpty() ? QStringLiteral("empty batch result") : batchRes.error;
            break;
        }
        mergeServerProfileBatchResult(serverReport, batch, batchRes);
    }
    const bool serverProfOk = mergeOk && serverReport.serverExact && serverReport.totalRows == 4;
    rec.addCheck(serverProfOk, QStringLiteral("server profile batch failed: ") + mergeErr);
    if (!serverProfOk) {
        *failureOut = QStringLiteral("server profile batch failed: %1").arg(mergeErr);
        return;
    }

    // 9. Pre-cancelled token check
    const Cancellation preCancelled = cancellation();
    preCancelled->store(true);
    const QueryResult cancelRes = db.execute(probeSql, lim, preCancelled);
    const bool cancelOk = cancelRes.cancelled || !cancelRes.error.isEmpty();
    rec.addCheck(cancelOk, QStringLiteral("pre-cancelled token was ignored"));
    if (!cancelOk) {
        *failureOut = QStringLiteral("pre-cancelled execution neither set cancelled nor failed");
        return;
    }
}

void verifyRedisChecks(Database& db, ReportGuard& rec, QString* failureOut) {
    const auto cancel = cancellation();
    const QueryLimits lim = defaultLimits();

    const QueryResult ping = db.execute(connectionTestProbe(DatabaseKind::Redis), lim, cancel);
    rec.addCheck(ping.error.isEmpty() && !ping.cancelled, QStringLiteral("PING failed: ") + ping.error);
    if (!ping.error.isEmpty()) {
        *failureOut = ping.error;
        return;
    }
    rec.report.serverVersion = db.serverVersion().trimmed();
    rec.addCheck(!rec.report.serverVersion.isEmpty(), QStringLiteral("empty Redis version"));

    const QString key = QStringLiteral("quesail:top20:%1").arg(uniqueTag());
    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, QStringLiteral("DEL %1").arg(key), cancellation());
    });

    const QueryResult setRes = db.execute(QStringLiteral("SET %1 top20_value").arg(key), lim, cancel);
    const QueryResult getRes = db.execute(QStringLiteral("GET %1").arg(key), lim, cancel);
    const bool roundTripOk = setRes.error.isEmpty() && getRes.error.isEmpty() &&
                             !getRes.rows.isEmpty() &&
                             getRes.rows.first().value(1).toString() == QStringLiteral("top20_value");
    rec.addCheck(roundTripOk, QStringLiteral("SET/GET round-trip failed"));
    if (!roundTripOk) {
        *failureOut = QStringLiteral("Redis SET/GET round-trip failed");
        return;
    }

    const QueryResult delRes = db.execute(QStringLiteral("DEL %1").arg(key), lim, cancel);
    rec.addCheck(delRes.error.isEmpty(), QStringLiteral("DEL failed: ") + delRes.error);
    if (!delRes.error.isEmpty())
        *failureOut = delRes.error;
}

void verifyMongoChecks(Database& db, ReportGuard& rec, QString* failureOut) {
    const auto cancel = cancellation();
    const QueryLimits lim = defaultLimits();

    const QueryResult ping = db.execute(connectionTestProbe(DatabaseKind::MongoDb), lim, cancel);
    rec.addCheck(ping.error.isEmpty() && !ping.cancelled, QStringLiteral("ping failed: ") + ping.error);
    if (!ping.error.isEmpty()) {
        *failureOut = ping.error;
        return;
    }
    rec.report.serverVersion = db.serverVersion().trimmed();
    rec.addCheck(!rec.report.serverVersion.isEmpty(), QStringLiteral("empty MongoDB version"));

    const QString coll = QStringLiteral("quesail_top20_%1").arg(uniqueTag());
    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, QStringLiteral(R"({"drop":"%1"})").arg(coll), cancellation());
    });

    const QueryResult ins = db.execute(
        QStringLiteral(R"({"insert":"%1","documents":[{"k":"top20","v":1}]})").arg(coll), lim, cancel);
    const QueryResult found = db.execute(
        QStringLiteral(R"({"find":"%1","filter":{"k":"top20"}})").arg(coll), lim, cancel);
    const bool roundTripOk = ins.error.isEmpty() && found.error.isEmpty() && !found.rows.isEmpty();
    rec.addCheck(roundTripOk, QStringLiteral("insert/find round-trip failed"));
    if (!roundTripOk) {
        *failureOut = QStringLiteral("MongoDB insert/find failed: %1 %2").arg(ins.error, found.error);
        return;
    }

    const QueryResult del = db.execute(
        QStringLiteral(R"({"delete":"%1","deletes":[{"q":{"k":"top20"},"limit":1}]})").arg(coll), lim, cancel);
    rec.addCheck(del.error.isEmpty(), QStringLiteral("delete failed: ") + del.error);
    if (!del.error.isEmpty())
        *failureOut = del.error;
}

void verifyElasticsearchChecks(Database& db, ReportGuard& rec, QString* failureOut) {
    const auto cancel = cancellation();
    const QueryLimits lim = defaultLimits();

    const QueryResult info = db.execute(connectionTestProbe(DatabaseKind::Elasticsearch), lim, cancel);
    rec.addCheck(info.error.isEmpty() && !info.cancelled, QStringLiteral("info probe failed: ") + info.error);
    if (!info.error.isEmpty()) {
        *failureOut = info.error;
        return;
    }
    rec.report.serverVersion = db.serverVersion().trimmed();

    const QString idx = QStringLiteral("quesail_top20_%1").arg(uniqueTag());
    const QueryResult createRes = db.execute(
        QStringLiteral(R"({"operation":"createIndex","index":"%1","body":{"settings":{"number_of_shards":1,"number_of_replicas":0},"mappings":{"properties":{"title":{"type":"text"},"status":{"type":"keyword"}}}}})").arg(idx),
        lim, cancel);
    rec.addCheck(createRes.error.isEmpty(), QStringLiteral("createIndex failed: ") + createRes.error);
    if (!createRes.error.isEmpty()) {
        *failureOut = createRes.error;
        return;
    }

    QString createdUuid;
    const QueryResult indices = db.execute(QStringLiteral(R"({"operation":"indices"})"), lim, cancel);
    if (indices.error.isEmpty()) {
        for (int i = 0; i < int(indices.rows.size()); ++i) {
            const auto& row = indices.rows.at(i);
            if (int(row.size()) >= 2 && row.first().toString() == idx) {
                const QJsonObject doc = QJsonDocument::fromJson(row.at(1).toString().toUtf8()).object();
                createdUuid = doc.value(QStringLiteral("uuid")).toString();
                break;
            }
        }
    }
    const auto cleanup = qScopeGuard([&] {
        if (!createdUuid.isEmpty()) {
            execBestEffort(db,
                QStringLiteral(R"({"operation":"deleteIndex","index":"%1","uuid":"%2","confirm":"%1"})")
                    .arg(idx, createdUuid),
                cancellation());
        }
    });

    const QueryResult putDoc = db.execute(
        QStringLiteral(R"({"operation":"indexDocument","index":"%1","id":"d1","body":{"title":"top20","status":"ok"}})").arg(idx),
        lim, cancel);
    const QueryResult getDoc = db.execute(
        QStringLiteral(R"({"operation":"getDocument","index":"%1","id":"d1"})").arg(idx),
        lim, cancel);
    const QueryResult delDoc = db.execute(
        QStringLiteral(R"({"operation":"deleteDocument","index":"%1","id":"d1"})").arg(idx),
        lim, cancel);
    const bool ok = putDoc.error.isEmpty() && getDoc.error.isEmpty() && delDoc.error.isEmpty() &&
                    !getDoc.rows.isEmpty();
    rec.addCheck(ok, QStringLiteral("index/get/delete document failed"));
    if (!ok) {
        *failureOut = QStringLiteral("Elasticsearch document CRUD failed: %1 %2 %3")
                          .arg(putDoc.error, getDoc.error, delDoc.error);
    }
}

void verifyCassandraChecks(Database& db, ReportGuard& rec, QString* failureOut) {
    const auto cancel = cancellation();
    const QueryLimits lim = defaultLimits();

    const QueryResult probe = db.execute(connectionTestProbe(DatabaseKind::Cassandra), lim, cancel);
    rec.addCheck(probe.error.isEmpty() && !probe.cancelled, QStringLiteral("probe failed: ") + probe.error);
    if (!probe.error.isEmpty()) {
        *failureOut = probe.error;
        return;
    }
    rec.report.serverVersion = db.serverVersion().trimmed();

    const QString ks = QStringLiteral("quesail_top20_%1").arg(uniqueTag());
    const QString tbl = ks + QStringLiteral(".smoke");
    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, QStringLiteral("DROP KEYSPACE IF EXISTS %1").arg(ks), cancellation());
    });

    const QueryResult mkKs = db.execute(
        QStringLiteral("CREATE KEYSPACE IF NOT EXISTS %1 WITH replication = {'class': 'SimpleStrategy', 'replication_factor': 1}").arg(ks),
        lim, cancel);
    const QueryResult mkTbl = db.execute(
        QStringLiteral("CREATE TABLE %1 (id int PRIMARY KEY, payload text)").arg(tbl),
        lim, cancel);
    const QueryResult ins = db.execute(
        QStringLiteral("INSERT INTO %1 (id, payload) VALUES (1, 'alpha')").arg(tbl),
        lim, cancel);
    const QueryResult sel = db.execute(
        QStringLiteral("SELECT id, payload FROM %1 WHERE id = 1").arg(tbl),
        lim, cancel);
    const QueryResult del = db.execute(
        QStringLiteral("DELETE FROM %1 WHERE id = 1").arg(tbl),
        lim, cancel);
    const bool ok = mkKs.error.isEmpty() && mkTbl.error.isEmpty() && ins.error.isEmpty() &&
                    sel.error.isEmpty() && del.error.isEmpty() && int(sel.rows.size()) == 1;
    rec.addCheck(ok, QStringLiteral("CQL keyspace/table CRUD round-trip failed"));
    if (!ok) {
        *failureOut = QStringLiteral("Cassandra smoke failed: %1 %2 %3 %4 %5")
                          .arg(mkKs.error, mkTbl.error, ins.error, sel.error, del.error);
    }
}

void verifyNeo4jChecks(Database& db, ReportGuard& rec, QString* failureOut) {
    const auto cancel = cancellation();
    const QueryLimits lim = defaultLimits();

    const QueryResult probe = db.execute(connectionTestProbe(DatabaseKind::Neo4j), lim, cancel);
    rec.addCheck(probe.error.isEmpty() && !probe.cancelled, QStringLiteral("probe failed: ") + probe.error);
    if (!probe.error.isEmpty()) {
        *failureOut = probe.error;
        return;
    }
    rec.report.serverVersion = db.serverVersion().trimmed();

    const QString tag = uniqueTag();
    const auto cleanup = qScopeGuard([&] {
        execBestEffort(db, QStringLiteral("MATCH (n:QuesailTop20 {tag: '%1'}) DETACH DELETE n").arg(tag), cancellation());
    });

    const QueryResult createNode = db.execute(
        QStringLiteral("CREATE (n:QuesailTop20 {tag: '%1', payload: 'alpha'}) RETURN n.tag").arg(tag),
        lim, cancel);
    const QueryResult matchNode = db.execute(
        QStringLiteral("MATCH (n:QuesailTop20 {tag: '%1'}) RETURN n.payload").arg(tag),
        lim, cancel);
    const QueryResult delNode = db.execute(
        QStringLiteral("MATCH (n:QuesailTop20 {tag: '%1'}) DELETE n").arg(tag),
        lim, cancel);
    const bool ok = createNode.error.isEmpty() && matchNode.error.isEmpty() &&
                    delNode.error.isEmpty() && int(matchNode.rows.size()) == 1;
    rec.addCheck(ok, QStringLiteral("Cypher CREATE/MATCH/DELETE failed"));
    if (!ok) {
        *failureOut = QStringLiteral("Neo4j smoke failed: %1 %2 %3")
                          .arg(createNode.error, matchNode.error, delNode.error);
    }
}

} // namespace

class Top20LiveRegressionTest final : public QObject {
    Q_OBJECT

private:
    QVector<EngineReport> reports_;

    void runNetworkedEngine(DatabaseKind kind) {
        const EngineDescriptor* desc = findDescriptor(kind);
        QVERIFY(desc != nullptr);
        ReportGuard rec(*desc, &reports_);

        if (isEngineExplicitlySkipped(*desc)) {
            rec.markSkip(QStringLiteral("skipped via QUESAIL_LIVE_SKIP_ENGINES"));
            QSKIP("Engine skipped via QUESAIL_LIVE_SKIP_ENGINES");
        }

        DatabaseKind effectiveKind = kind;
        if (kind == DatabaseKind::OceanBase &&
            qEnvironmentVariable("QUESAIL_LIVE_OB_MODE").compare(QStringLiteral("oracle"), Qt::CaseInsensitive) == 0) {
            effectiveKind = DatabaseKind::OceanBaseOracle;
        }

        const std::optional<ConnectionProfile> opt = loadLiveProfile(*desc, effectiveKind);
        if (!opt.has_value()) {
            const QString msg = QStringLiteral("%1_PORT not set").arg(QString::fromLatin1(desc->envPrefix));
            rec.markSkip(msg);
            QSKIP(qPrintable(msg));
        }

        const ConnectionProfile profile = *opt;
        if (!availableDrivers().contains(profile.driver)) {
            const QString msg = QStringLiteral("%1 driver not compiled/available in this build").arg(QString::fromLatin1(desc->name));
            rec.markSkip(msg);
            QSKIP(qPrintable(msg));
        }

        std::unique_ptr<Database> db;
        try {
            db = connectDatabase(profile);
        } catch (const std::exception& ex) {
            const QString err = QStringLiteral("connect failed: %1").arg(QString::fromUtf8(ex.what()));
            rec.markFail(err);
            QFAIL(qPrintable(err));
        }

        if (!db || !db->healthy()) {
            const QString err = QStringLiteral("connected database handle is null or unhealthy");
            rec.markFail(err);
            QFAIL(qPrintable(err));
        }

        QString failure;
        if (isSqlCategory(desc->category)) {
            verifySqlEngineChecks(*db, *desc, profile, rec, &failure);
        } else if (kind == DatabaseKind::Redis) {
            verifyRedisChecks(*db, rec, &failure);
        } else if (kind == DatabaseKind::MongoDb) {
            verifyMongoChecks(*db, rec, &failure);
        } else if (kind == DatabaseKind::Elasticsearch) {
            verifyElasticsearchChecks(*db, rec, &failure);
        } else if (kind == DatabaseKind::Cassandra) {
            verifyCassandraChecks(*db, rec, &failure);
        } else if (kind == DatabaseKind::Neo4j) {
            verifyNeo4jChecks(*db, rec, &failure);
        } else {
            failure = QStringLiteral("no live verifier registered for engine");
        }

        if (!failure.isEmpty()) {
            rec.markFail(failure);
            QFAIL(qPrintable(failure));
        }
        rec.markPass(QStringLiteral("ok"));
    }

private slots:
    void cleanupTestCase() {
        writeReportJsonIfRequested(reports_);
    }

    void matrixCoverageAndConfigContracts() {
        QCOMPARE(kTop20Count, 20);

        QSet<DatabaseKind> seenKinds;
        QSet<QString> seenPrefixes;
        QSet<QString> seenKindKeys;
        QSet<int> seenComposePorts;

        for (int i = 0; i < kTop20Count; ++i) {
            const EngineDescriptor& d = kTop20Engines[i];
            QVERIFY2(!seenKinds.contains(d.kind), d.name);
            seenKinds.insert(d.kind);

            const QString prefix = QString::fromLatin1(d.envPrefix);
            QVERIFY2(!prefix.isEmpty() && !seenPrefixes.contains(prefix), d.envPrefix);
            seenPrefixes.insert(prefix);

            const QString key = QString::fromLatin1(d.kindKey);
            QVERIFY2(!seenKindKeys.contains(key), d.kindKey);
            seenKindKeys.insert(key);
            QCOMPARE(databaseKindKey(d.kind), key);

            if (d.category == EngineCategory::EmbeddedSql) {
                QCOMPARE(d.defaultPort, 0);
            } else {
                QVERIFY2(d.defaultPort > 0 && d.defaultPort <= 65535, d.name);
            }

            if (d.composePort > 0) {
                QVERIFY2(!seenComposePorts.contains(d.composePort), d.name);
                seenComposePorts.insert(d.composePort);
            }

            const bool expectSqlProfiling = isSqlCategory(d.category);
            QCOMPARE(supportsServerSideDatasetProfiling(d.kind), expectSqlProfiling);
        }

        // Verify missing or invalid port always returns std::nullopt.
        const char* probeVar = "QUESAIL_TOP20_UNIT_TEST_PORT";
        qunsetenv(probeVar);
        QVERIFY(!parseValidPort(QByteArray(probeVar)).has_value());

        qputenv(probeVar, QByteArray("0"));
        QVERIFY(!parseValidPort(QByteArray(probeVar)).has_value());

        qputenv(probeVar, QByteArray("-1"));
        QVERIFY(!parseValidPort(QByteArray(probeVar)).has_value());

        qputenv(probeVar, QByteArray("not-a-number"));
        QVERIFY(!parseValidPort(QByteArray(probeVar)).has_value());

        qputenv(probeVar, QByteArray("70000"));
        QVERIFY(!parseValidPort(QByteArray(probeVar)).has_value());

        qputenv(probeVar, QByteArray("15432"));
        const auto validPort = parseValidPort(QByteArray(probeVar));
        QVERIFY(validPort.has_value());
        QCOMPARE(*validPort, 15432);
        qunsetenv(probeVar);
    }

    void live01SQLite() {
        const EngineDescriptor* desc = findDescriptor(DatabaseKind::SQLite);
        QVERIFY(desc != nullptr);
        ReportGuard rec(*desc, &reports_);

        QTemporaryDir dir;
        if (!dir.isValid()) {
            rec.markFail(QStringLiteral("failed to create temporary directory"));
            QFAIL("QTemporaryDir failed");
        }

        ConnectionProfile p;
        p.id = QStringLiteral("top20-sqlite");
        p.name = QStringLiteral("Top20 Live SQLite");
        p.driver = DatabaseKind::SQLite;
        p.database = quesail::test::sqliteFixture(dir.path());
        p.credentialSource = CredentialSource::Passwordless;

        auto db = connectDatabase(p);
        if (!db || !db->healthy()) {
            rec.markFail(QStringLiteral("SQLite local open failed"));
            QFAIL("SQLite local open failed");
        }

        QString failure;
        verifySqlEngineChecks(*db, *desc, p, rec, &failure);
        if (!failure.isEmpty()) {
            rec.markFail(failure);
            QFAIL(qPrintable(failure));
        }
        rec.markPass(QStringLiteral("embedded temp fixture"));
    }

    void live02DuckDb() {
        const EngineDescriptor* desc = findDescriptor(DatabaseKind::DuckDb);
        QVERIFY(desc != nullptr);
        ReportGuard rec(*desc, &reports_);

        if (isEngineExplicitlySkipped(*desc)) {
            rec.markSkip(QStringLiteral("skipped via QUESAIL_LIVE_SKIP_ENGINES"));
            QSKIP("DuckDB skipped via QUESAIL_LIVE_SKIP_ENGINES");
        }
        if (!availableDrivers().contains(DatabaseKind::DuckDb)) {
            const QString msg = QStringLiteral("DuckDB driver not compiled/available in this build");
            rec.markSkip(msg);
            QSKIP(qPrintable(msg));
        }

        QTemporaryDir dir;
        if (!dir.isValid()) {
            rec.markFail(QStringLiteral("failed to create temporary directory"));
            QFAIL("QTemporaryDir failed");
        }

        ConnectionProfile p;
        p.id = QStringLiteral("top20-duckdb");
        p.name = QStringLiteral("Top20 Live DuckDB");
        p.driver = DatabaseKind::DuckDb;
        p.database = dir.filePath(QStringLiteral("top20_smoke.duckdb"));
        p.credentialSource = CredentialSource::Passwordless;

        std::unique_ptr<Database> db;
        try {
            db = connectDatabase(p);
        } catch (const std::exception& ex) {
            const QString msg = QStringLiteral("DuckDB open unavailable: %1").arg(QString::fromUtf8(ex.what()));
            rec.markSkip(msg);
            QSKIP(qPrintable(msg));
        }
        if (!db || !db->healthy()) {
            const QString msg = QStringLiteral("DuckDB driver returned unhealthy handle");
            rec.markSkip(msg);
            QSKIP(qPrintable(msg));
        }

        QString failure;
        verifySqlEngineChecks(*db, *desc, p, rec, &failure);
        if (!failure.isEmpty()) {
            rec.markFail(failure);
            QFAIL(qPrintable(failure));
        }
        rec.markPass(QStringLiteral("embedded temp file"));
    }

    void live03MySQL()         { runNetworkedEngine(DatabaseKind::MySQL); }
    void live04PostgreSQL()    { runNetworkedEngine(DatabaseKind::PostgreSQL); }
    void live05Oracle()        { runNetworkedEngine(DatabaseKind::Oracle); }
    void live06SQLServer()     { runNetworkedEngine(DatabaseKind::SQLServer); }
    void live07Dameng()        { runNetworkedEngine(DatabaseKind::Dameng); }
    void live08Kingbase()      { runNetworkedEngine(DatabaseKind::Kingbase); }
    void live09OceanBase()     { runNetworkedEngine(DatabaseKind::OceanBase); }
    void live10ClickHouse()    { runNetworkedEngine(DatabaseKind::ClickHouse); }
    void live11Doris()         { runNetworkedEngine(DatabaseKind::Doris); }
    void live12Redis()         { runNetworkedEngine(DatabaseKind::Redis); }
    void live13MongoDb()       { runNetworkedEngine(DatabaseKind::MongoDb); }
    void live14Elasticsearch() { runNetworkedEngine(DatabaseKind::Elasticsearch); }
    void live15MariaDB()       { runNetworkedEngine(DatabaseKind::MariaDB); }
    void live16TiDB()          { runNetworkedEngine(DatabaseKind::TiDB); }
    void live17StarRocks()     { runNetworkedEngine(DatabaseKind::StarRocks); }
    void live18OpenGauss()     { runNetworkedEngine(DatabaseKind::OpenGauss); }
    void live19Cassandra()     { runNetworkedEngine(DatabaseKind::Cassandra); }
    void live20Neo4j()         { runNetworkedEngine(DatabaseKind::Neo4j); }
};

QTEST_GUILESS_MAIN(Top20LiveRegressionTest)
#include "top20_live_regression_test.moc"
