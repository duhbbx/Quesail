#include "quesail/third_party_import.hpp"
#include "quesail/engine_registry.hpp"
#include "quesail/i18n.hpp"

#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <QXmlStreamReader>

#include <algorithm>
#include <utility>

namespace quesail {
namespace {

constexpr int maxImportBytes = 16 * 1024 * 1024;
constexpr int maxPlistDepth = 24;

void sanitizeImportedCredentials(ConnectionProfile &profile) {
    profile.password.clear();
    profile.savePassword = false;
    profile.secretsLoaded = false;
    profile.credentialSource = CredentialSource::Prompt;
    profile.credentialContainer.clear();
    profile.credentialVariable.clear();
    profile.ssh.password.clear();
    profile.ssh.passphrase.clear();
    profile.ssh.savePassword = false;
    profile.ssh.savePassphrase = false;
    profile.http.password.clear();
    profile.http.proxyPassword.clear();
    profile.http.savePassword = false;
    profile.ssl.damengKeystorePassword.clear();
    profile.ssl.saveDamengKeystorePassword = false;
    profile.redis.sentinelPassword.clear();
    profile.advanced.autoConnect = false;
    profile.ssh.runStartupCommand = false;
}

void appendWarning(QString &target, const QString &note) {
    if (note.isEmpty())
        return;
    if (target.isEmpty()) {
        target = note;
        return;
    }
    if (!target.contains(note))
        target = quesail::trText(QStringLiteral("%1；%2")).arg(target, note);
}

int defaultPortFor(DatabaseKind kind) {
    if (isFileDatabase(kind))
        return 0;
    const auto drivers = driverRegistry();
    for (const auto &info : drivers) { if (info.id == kind) return info.defaultPort; }
    if (const int regPort = EngineRegistry::instance().defaultPortFor(kind, 0); regPort > 0) return regPort;
    static constexpr struct { DatabaseKind kind; int port; } kFallbackPorts[] = {
        {DatabaseKind::MySQL, 3306}, {DatabaseKind::MariaDB, 3306},
        {DatabaseKind::CustomMySql, 3306}, {DatabaseKind::PolarDbMySql, 3306},
        {DatabaseKind::PostgreSQL, 5432}, {DatabaseKind::CustomPostgres, 5432},
        {DatabaseKind::PolarDbPostgres, 5432}, {DatabaseKind::OpenGauss, 5432},
        {DatabaseKind::TimescaleDb, 5432}, {DatabaseKind::Oracle, 1521},
        {DatabaseKind::SQLServer, 1433}, {DatabaseKind::Dameng, 5236},
        {DatabaseKind::OceanBase, 2881}, {DatabaseKind::OceanBaseOracle, 2881},
        {DatabaseKind::TiDB, 4000}, {DatabaseKind::Redis, 6379},
        {DatabaseKind::Valkey, 6379}, {DatabaseKind::AliyunTair, 6379},
        {DatabaseKind::Dragonfly, 6379}, {DatabaseKind::Garnet, 6379},
        {DatabaseKind::FalkorDb, 6379}, {DatabaseKind::MongoDb, 27017},
        {DatabaseKind::DocumentDb, 27017}, {DatabaseKind::ClickHouse, 9000},
        {DatabaseKind::Db2, 50000}, {DatabaseKind::H2, 9092},
        {DatabaseKind::Kingbase, 54321}, {DatabaseKind::GaussDb, 8000},
    };
    for (const auto &entry : kFallbackPorts) {
        if (entry.kind == kind)
            return entry.port;
    }
    return 5432;
}

bool parseBoolFlag(const QString &value, bool fallback) {
    const auto lower = value.trimmed().toLower();
    if (lower.isEmpty())
        return fallback;
    if (lower == QLatin1String("true") || lower == QLatin1String("1") || lower == QLatin1String("yes") ||
        lower == QLatin1String("on"))
        return true;
    if (lower == QLatin1String("false") || lower == QLatin1String("0") || lower == QLatin1String("no") ||
        lower == QLatin1String("off"))
        return false;
    return fallback;
}

int parsePortNumber(const QString &value) {
    bool ok = false;
    const int port = value.trimmed().toInt(&ok);
    return ok && port >= 1 && port <= 65535 ? port : 0;
}

int jsonPortNumber(const QJsonValue &value) {
    if (value.isDouble()) {
        const int port = value.toVariant().toInt();
        return port >= 1 && port <= 65535 ? port : 0;
    }
    if (value.isString())
        return parsePortNumber(value.toString());
    return 0;
}

DatabaseKind mapDriverToken(const QString &raw) {
    const auto token = raw.trimmed().toLower();
    if (token.isEmpty())
        return DatabaseKind::Unknown;

    const auto direct = databaseKindFromKey(token);
    if (direct != DatabaseKind::Unknown)
        return direct;

    static const QHash<QString, DatabaseKind> exact{
        {QStringLiteral("mysql"), DatabaseKind::MySQL},
        {QStringLiteral("mysql5"), DatabaseKind::MySQL},
        {QStringLiteral("mysql8"), DatabaseKind::MySQL},
        {QStringLiteral("mysql_jdbc"), DatabaseKind::MySQL},
        {QStringLiteral("mysql.8"), DatabaseKind::MySQL},
        {QStringLiteral("mariadb"), DatabaseKind::MariaDB},
        {QStringLiteral("pgsql"), DatabaseKind::PostgreSQL},
        {QStringLiteral("pg"), DatabaseKind::PostgreSQL},
        {QStringLiteral("postgres"), DatabaseKind::PostgreSQL},
        {QStringLiteral("postgresql"), DatabaseKind::PostgreSQL},
        {QStringLiteral("postgres-jdbc"), DatabaseKind::PostgreSQL},
        {QStringLiteral("sqlite"), DatabaseKind::SQLite},
        {QStringLiteral("sqlite3"), DatabaseKind::SQLite},
        {QStringLiteral("sqlite_jdbc"), DatabaseKind::SQLite},
        {QStringLiteral("sqlite.xerial"), DatabaseKind::SQLite},
        {QStringLiteral("oracle"), DatabaseKind::Oracle},
        {QStringLiteral("oracle_thin"), DatabaseKind::Oracle},
        {QStringLiteral("oracle_oci"), DatabaseKind::Oracle},
        {QStringLiteral("oci"), DatabaseKind::Oracle},
        {QStringLiteral("mssql"), DatabaseKind::SQLServer},
        {QStringLiteral("sqlserver"), DatabaseKind::SQLServer},
        {QStringLiteral("sql server"), DatabaseKind::SQLServer},
        {QStringLiteral("microsoft"), DatabaseKind::SQLServer},
        {QStringLiteral("sqlserver.ms"), DatabaseKind::SQLServer},
        {QStringLiteral("sqlserver_jdbc"), DatabaseKind::SQLServer},
        {QStringLiteral("jtds"), DatabaseKind::SQLServer},
        {QStringLiteral("azure"), DatabaseKind::SQLServer},
        {QStringLiteral("azuresql"), DatabaseKind::SQLServer},
        {QStringLiteral("dameng"), DatabaseKind::Dameng},
        {QStringLiteral("dm"), DatabaseKind::Dameng},
        {QStringLiteral("dm8"), DatabaseKind::Dameng},
        {QStringLiteral("dm7"), DatabaseKind::Dameng},
        {QStringLiteral("xugu"), DatabaseKind::XuguDb},
        {QStringLiteral("xugudb"), DatabaseKind::XuguDb},
        {QStringLiteral("xugu_jdbc"), DatabaseKind::XuguDb},
        {QStringLiteral("com.xugu.cloudjdbc.driver"), DatabaseKind::XuguDb},
        {QStringLiteral("oceanbase"), DatabaseKind::OceanBase},
        {QStringLiteral("oceanbase_mysql"), DatabaseKind::OceanBase},
        {QStringLiteral("oceanbase_oracle"), DatabaseKind::OceanBaseOracle},
        {QStringLiteral("oceanbase-oracle"), DatabaseKind::OceanBaseOracle},
        {QStringLiteral("tidb"), DatabaseKind::TiDB},
        {QStringLiteral("redis"), DatabaseKind::Redis},
        {QStringLiteral("valkey"), DatabaseKind::Valkey}, {QStringLiteral("aliyun_tair"), DatabaseKind::AliyunTair}, {QStringLiteral("tair"), DatabaseKind::AliyunTair}, {QStringLiteral("dragonfly"), DatabaseKind::Dragonfly}, {QStringLiteral("dragonflydb"), DatabaseKind::Dragonfly}, {QStringLiteral("garnet"), DatabaseKind::Garnet}, {QStringLiteral("falkordb"), DatabaseKind::FalkorDb}, {QStringLiteral("kvrocks"), DatabaseKind::Kvrocks}, {QStringLiteral("greptimedb"), DatabaseKind::GreptimeDb}, {QStringLiteral("greptime"), DatabaseKind::GreptimeDb}, {QStringLiteral("unity_catalog"), DatabaseKind::UnityCatalog}, {QStringLiteral("memgraph"), DatabaseKind::Memgraph}, {QStringLiteral("supabase"), DatabaseKind::Supabase}, {QStringLiteral("neon"), DatabaseKind::Neon}, {QStringLiteral("pocketbase"), DatabaseKind::PocketBase}, {QStringLiteral("google_sheets"), DatabaseKind::GoogleSheets}, {QStringLiteral("gsheets"), DatabaseKind::GoogleSheets}, {QStringLiteral("alertmanager"), DatabaseKind::Alertmanager}, {QStringLiteral("grafana"), DatabaseKind::Grafana}, {QStringLiteral("sentry"), DatabaseKind::Sentry}, {QStringLiteral("glitchtip"), DatabaseKind::Sentry}, {QStringLiteral("pyroscope"), DatabaseKind::Pyroscope}, {QStringLiteral("argocd"), DatabaseKind::ArgoCd}, {QStringLiteral("apisix"), DatabaseKind::Apisix}, {QStringLiteral("kong"), DatabaseKind::Kong}, {QStringLiteral("keycloak"), DatabaseKind::Keycloak}, {QStringLiteral("xxl_job"), DatabaseKind::XxlJob}, {QStringLiteral("vespa"), DatabaseKind::Vespa}, {QStringLiteral("dgraph"), DatabaseKind::Dgraph}, {QStringLiteral("tikv_pd"), DatabaseKind::TiKvPd}, {QStringLiteral("tikv"), DatabaseKind::TiKvPd}, {QStringLiteral("emqx"), DatabaseKind::Emqx}, {QStringLiteral("jenkins"), DatabaseKind::Jenkins}, {QStringLiteral("smb"), DatabaseKind::Smb}, {QStringLiteral("cifs"), DatabaseKind::Smb}, {QStringLiteral("sftp"), DatabaseKind::Sftp}, {QStringLiteral("jaeger"), DatabaseKind::Jaeger}, {QStringLiteral("tempo"), DatabaseKind::GrafanaTempo}, {QStringLiteral("harbor"), DatabaseKind::DockerRegistry}, {QStringLiteral("nessie"), DatabaseKind::Nessie}, {QStringLiteral("lancedb"), DatabaseKind::LanceDb}, {QStringLiteral("notion"), DatabaseKind::NotionDb}, {QStringLiteral("airtable"), DatabaseKind::Airtable}, {QStringLiteral("airflow"), DatabaseKind::Airflow}, {QStringLiteral("dolphinscheduler"), DatabaseKind::DolphinScheduler}, {QStringLiteral("temporal"), DatabaseKind::Temporal}, {QStringLiteral("b2"), DatabaseKind::BackblazeB2}, {QStringLiteral("wasabi"), DatabaseKind::Wasabi}, {QStringLiteral("bos"), DatabaseKind::BaiduBos}, {QStringLiteral("jd_oss"), DatabaseKind::JdOss},
        {QStringLiteral("mongodb"), DatabaseKind::MongoDb},
        {QStringLiteral("mongo"), DatabaseKind::MongoDb},
        {QStringLiteral("documentdb"), DatabaseKind::DocumentDb},
        {QStringLiteral("clickhouse"), DatabaseKind::ClickHouse},
        {QStringLiteral("ch"), DatabaseKind::ClickHouse},
        {QStringLiteral("doris"), DatabaseKind::Doris},
        {QStringLiteral("starrocks"), DatabaseKind::StarRocks},
        {QStringLiteral("cockroach"), DatabaseKind::CockroachDb},
        {QStringLiteral("cockroachdb"), DatabaseKind::CockroachDb},
        {QStringLiteral("yugabyte"), DatabaseKind::YugabyteDb},
        {QStringLiteral("yugabytedb"), DatabaseKind::YugabyteDb},
        {QStringLiteral("duckdb"), DatabaseKind::DuckDb},
        {QStringLiteral("db2"), DatabaseKind::Db2},
        {QStringLiteral("ibm_db2"), DatabaseKind::Db2},
        {QStringLiteral("db2luw"), DatabaseKind::Db2},
        {QStringLiteral("h2"), DatabaseKind::H2},
        {QStringLiteral("h2_embedded"), DatabaseKind::H2},
        {QStringLiteral("h2_server"), DatabaseKind::H2},
        {QStringLiteral("kingbase"), DatabaseKind::Kingbase},
        {QStringLiteral("kingbase8"), DatabaseKind::Kingbase},
        {QStringLiteral("kingbasees"), DatabaseKind::Kingbase},
        {QStringLiteral("opengauss"), DatabaseKind::OpenGauss},
        {QStringLiteral("gaussdb"), DatabaseKind::GaussDb},
        {QStringLiteral("polardb"), DatabaseKind::PolarDbMySql},
        {QStringLiteral("polardb_mysql"), DatabaseKind::PolarDbMySql},
        {QStringLiteral("polardb_postgres"), DatabaseKind::PolarDbPostgres},
        {QStringLiteral("cassandra"), DatabaseKind::Cassandra},
        {QStringLiteral("scylla"), DatabaseKind::ScyllaDb},
        {QStringLiteral("scylladb"), DatabaseKind::ScyllaDb},
        {QStringLiteral("trino"), DatabaseKind::Trino},
        {QStringLiteral("presto"), DatabaseKind::PrestoSql},
        {QStringLiteral("prestosql"), DatabaseKind::PrestoSql},
        {QStringLiteral("hive"), DatabaseKind::Hive},
        {QStringLiteral("hive2"), DatabaseKind::Hive},
        {QStringLiteral("spark"), DatabaseKind::SparkSql},
        {QStringLiteral("sparksql"), DatabaseKind::SparkSql},
        {QStringLiteral("snowflake"), DatabaseKind::Snowflake},
        {QStringLiteral("redshift"), DatabaseKind::Redshift},
        {QStringLiteral("vertica"), DatabaseKind::Vertica},
        {QStringLiteral("teradata"), DatabaseKind::Teradata},
        {QStringLiteral("saphana"), DatabaseKind::SapHana},
        {QStringLiteral("sap_hana"), DatabaseKind::SapHana},
        {QStringLiteral("hana"), DatabaseKind::SapHana},
        {QStringLiteral("firebird"), DatabaseKind::Firebird},
        {QStringLiteral("informix"), DatabaseKind::Informix},
        {QStringLiteral("bigquery"), DatabaseKind::BigQuery},
        {QStringLiteral("databricks"), DatabaseKind::DatabricksSql},
        {QStringLiteral("neo4j"), DatabaseKind::Neo4j},
        {QStringLiteral("access"), DatabaseKind::Access},
        {QStringLiteral("msaccess"), DatabaseKind::Access},
        {QStringLiteral("ucanaccess"), DatabaseKind::Access},
        {QStringLiteral("tdengine"), DatabaseKind::Tdengine},
        {QStringLiteral("libsql"), DatabaseKind::Turso},
        {QStringLiteral("turso"), DatabaseKind::Turso},
        {QStringLiteral("timescaledb"), DatabaseKind::TimescaleDb},
        {QStringLiteral("elasticsearch"), DatabaseKind::Elasticsearch},
        {QStringLiteral("opensearch"), DatabaseKind::OpenSearch},
    };
    const auto it = exact.constFind(token);
    if (it != exact.cend())
        return *it;

    if (token.contains(QLatin1String("mariadb")))
        return DatabaseKind::MariaDB;
    if (token.contains(QLatin1String("mysql")))
        return DatabaseKind::MySQL;
    if (token.contains(QLatin1String("postgres")) || token.contains(QLatin1String("pgsql")))
        return DatabaseKind::PostgreSQL;
    if (token.contains(QLatin1String("sqlite")))
        return DatabaseKind::SQLite;
    if (token.contains(QLatin1String("oracle")))
        return DatabaseKind::Oracle;
    if (token.contains(QLatin1String("sqlserver")) || token.contains(QLatin1String("mssql")) ||
        token.contains(QLatin1String("jtds")))
        return DatabaseKind::SQLServer;
    if (token.contains(QLatin1String("dameng")) || token.startsWith(QLatin1String("dm.")))
        return DatabaseKind::Dameng;
    if (token.contains(QLatin1String("xugu")))
        return DatabaseKind::XuguDb;
    if (token.contains(QLatin1String("oceanbase")))
        return DatabaseKind::OceanBase;
    if (token.contains(QLatin1String("tidb")))
        return DatabaseKind::TiDB;
    if (token.contains(QLatin1String("clickhouse")))
        return DatabaseKind::ClickHouse;
    if (token.contains(QLatin1String("opengauss")))
        return DatabaseKind::OpenGauss;
    if (token.contains(QLatin1String("gaussdb")))
        return DatabaseKind::GaussDb;
    if (token.contains(QLatin1String("kingbase")))
        return DatabaseKind::Kingbase;
    if (token.contains(QLatin1String("duckdb")))
        return DatabaseKind::DuckDb;
    if (token.contains(QLatin1String("snowflake")))
        return DatabaseKind::Snowflake;
    if (token.contains(QLatin1String("redshift")))
        return DatabaseKind::Redshift;
    if (token.contains(QLatin1String("mongo")))
        return DatabaseKind::MongoDb;
    if (token.contains(QLatin1String("redis")))
        return DatabaseKind::Redis;
    if (token.contains(QLatin1String("db2")))
        return DatabaseKind::Db2;
    if (token.contains(QLatin1String("trino")))
        return DatabaseKind::Trino;
    if (token.contains(QLatin1String("presto")))
        return DatabaseKind::PrestoSql;
    if (token.contains(QLatin1String("hive")))
        return DatabaseKind::Hive;
    if (token.contains(QLatin1String("cassandra")))
        return DatabaseKind::Cassandra;
    if (token.contains(QLatin1String("doris")))
        return DatabaseKind::Doris;
    if (token.contains(QLatin1String("starrocks")))
        return DatabaseKind::StarRocks;
    if (token.contains(QLatin1String("cockroach")))
        return DatabaseKind::CockroachDb;
    if (token.contains(QLatin1String("yugabyte")))
        return DatabaseKind::YugabyteDb;
    if (token.contains(QLatin1String("vertica")))
        return DatabaseKind::Vertica;
    if (token.contains(QLatin1String("teradata")))
        return DatabaseKind::Teradata;
    if (token.contains(QLatin1String("firebird")))
        return DatabaseKind::Firebird;
    if (token.contains(QLatin1String("sap")) && token.contains(QLatin1String("hana")))
        return DatabaseKind::SapHana;
    if (token.contains(QLatin1String("h2")))
        return DatabaseKind::H2;

    return DatabaseKind::Unknown;
}

void parseSemicolonParams(const QString &tail,
                          QMap<QString, QString> &outParams,
                          bool &hadEmbeddedSecret) {
    const auto parts = tail.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const auto &part : parts) {
        const int eq = part.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const auto k = part.left(eq).trimmed().toLower();
        const auto v = part.mid(eq + 1).trimmed();
        if (k == QLatin1String("password") || k == QLatin1String("pwd")) {
            if (!v.isEmpty())
                hadEmbeddedSecret = true;
            continue;
        }
        outParams.insert(k, v);
    }
}

void parseJdbcUrl(const QString &rawUrl,
                  ConnectionProfile &profile,
                  bool &hadEmbeddedSecret) {
    const auto trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return;

    QString work = trimmed;
    if (work.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive))
        work = work.mid(5);

    const int firstColon = work.indexOf(QLatin1Char(':'));
    if (firstColon <= 0)
        return;

    const auto scheme = work.left(firstColon).toLower();
    QString rest = work.mid(firstColon + 1);

    if (scheme == QLatin1String("xugu")) {
        profile.driver = DatabaseKind::XuguDb;
        if (profile.port <= 0)
            profile.port = 5138;
    }
    if (profile.driver == DatabaseKind::Unknown) {
        const auto mapped = mapDriverToken(scheme);
        if (mapped != DatabaseKind::Unknown)
            profile.driver = mapped;
    }

    // SQLite / DuckDB file URLs: jdbc:sqlite:/path/to/db.sqlite or jdbc:sqlite:relative.db
    if (scheme == QLatin1String("sqlite") || scheme == QLatin1String("duckdb")) {
        profile.driver = (scheme == QLatin1String("duckdb")) ? DatabaseKind::DuckDb : DatabaseKind::SQLite;
        const int queryPos = rest.indexOf(QLatin1Char('?'));
        if (queryPos >= 0)
            rest = rest.left(queryPos);
        if (rest.startsWith(QLatin1String("file:"), Qt::CaseInsensitive))
            rest = rest.mid(5);
        if (rest.startsWith(QLatin1String("///")))
            rest = rest.mid(2);
        else if (rest.startsWith(QLatin1String("//")))
            rest = rest.mid(2);
        if (profile.database.isEmpty())
            profile.database = rest.trimmed();
        profile.host.clear();
        profile.port = 0;
        profile.tls = false;
        return;
    }

    // Oracle thin / oci URLs
    if (scheme == QLatin1String("oracle")) {
        profile.driver = DatabaseKind::Oracle;
        const int atPos = rest.indexOf(QLatin1Char('@'));
        if (atPos >= 0) {
            const auto prefix = rest.left(atPos);
            const auto colonIdx = prefix.indexOf(QLatin1Char(':'));
            const auto creds = (colonIdx >= 0) ? prefix.mid(colonIdx + 1) : prefix;
            const int slash = creds.indexOf(QLatin1Char('/'));
            if (slash >= 0) {
                const auto u = creds.left(slash).trimmed();
                const auto p = creds.mid(slash + 1);
                if (!u.isEmpty() && profile.user.isEmpty())
                    profile.user = u;
                if (!p.isEmpty())
                    hadEmbeddedSecret = true;
            }
            rest = rest.mid(atPos + 1).trimmed();
        }
        if (rest.startsWith(QLatin1String("//"))) {
            const QUrl u(QStringLiteral("oracle:") + rest);
            if (!u.host().isEmpty() && profile.host.isEmpty())
                profile.host = u.host();
            if (u.port(0) > 0 && profile.port <= 0)
                profile.port = u.port(0);
            auto db = u.path();
            if (db.startsWith(QLatin1Char('/')))
                db.remove(0, 1);
            if (!db.isEmpty() && profile.database.isEmpty())
                profile.database = db;
            profile.oracle.addressKind = OracleAddressKind::ServiceName;
            return;
        }
        static const QRegularExpression oraSid(QStringLiteral("^([^:/]+):(\\d+):([^/?]+)$"));
        static const QRegularExpression oraSvc(QStringLiteral("^([^:/]+):(\\d+)/([^/?]+)$"));
        const auto mSid = oraSid.match(rest);
        if (mSid.hasMatch()) {
            if (profile.host.isEmpty())
                profile.host = mSid.captured(1);
            if (profile.port <= 0)
                profile.port = mSid.captured(2).toInt();
            if (profile.database.isEmpty())
                profile.database = mSid.captured(3);
            profile.oracle.addressKind = OracleAddressKind::SID;
            return;
        }
        const auto mSvc = oraSvc.match(rest);
        if (mSvc.hasMatch()) {
            if (profile.host.isEmpty())
                profile.host = mSvc.captured(1);
            if (profile.port <= 0)
                profile.port = mSvc.captured(2).toInt();
            if (profile.database.isEmpty())
                profile.database = mSvc.captured(3);
            profile.oracle.addressKind = OracleAddressKind::ServiceName;
            return;
        }
        if (rest.startsWith(QLatin1Char('('))) {
            static const QRegularExpression tnsHost(QStringLiteral("\\(\\s*HOST\\s*=\\s*([^)\\s]+)\\s*\\)"),
                                                    QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression tnsPort(QStringLiteral("\\(\\s*PORT\\s*=\\s*(\\d+)\\s*\\)"),
                                                    QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression tnsService(QStringLiteral("\\(\\s*SERVICE_NAME\\s*=\\s*([^)\\s]+)\\s*\\)"),
                                                       QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression tnsSid(QStringLiteral("\\(\\s*SID\\s*=\\s*([^)\\s]+)\\s*\\)"),
                                                   QRegularExpression::CaseInsensitiveOption);
            if (profile.host.isEmpty())
                profile.host = tnsHost.match(rest).captured(1);
            if (profile.port <= 0)
                profile.port = parsePortNumber(tnsPort.match(rest).captured(1));
            const auto svc = tnsService.match(rest).captured(1);
            const auto sid = tnsSid.match(rest).captured(1);
            if (!svc.isEmpty()) {
                if (profile.database.isEmpty())
                    profile.database = svc;
                profile.oracle.addressKind = OracleAddressKind::ServiceName;
            } else if (!sid.isEmpty()) {
                if (profile.database.isEmpty())
                    profile.database = sid;
                profile.oracle.addressKind = OracleAddressKind::SID;
            }
            return;
        }
        return;
    }

    // SQL Server: jdbc:sqlserver://host:1433;databaseName=db;...
    if (scheme == QLatin1String("sqlserver") || scheme == QLatin1String("jtds")) {
        profile.driver = DatabaseKind::SQLServer;
        if (scheme == QLatin1String("jtds") && rest.startsWith(QLatin1String("sqlserver:"), Qt::CaseInsensitive))
            rest = rest.mid(10);
        const int semiPos = rest.indexOf(QLatin1Char(';'));
        const auto authorityPart = (semiPos >= 0) ? rest.left(semiPos) : rest;
        const auto paramPart = (semiPos >= 0) ? rest.mid(semiPos + 1) : QString();
        const QUrl u(QStringLiteral("sqlserver:") + (authorityPart.startsWith(QLatin1String("//")) ? authorityPart : QStringLiteral("//") + authorityPart));
        if (!u.host().isEmpty() && profile.host.isEmpty()) {
            auto host = u.host();
            const int slash = host.indexOf(QLatin1Char('\\'));
            if (slash > 0)
                host = host.left(slash);
            profile.host = host;
        }
        if (u.port(0) > 0 && profile.port <= 0)
            profile.port = u.port(0);
        auto db = u.path();
        if (db.startsWith(QLatin1Char('/')))
            db.remove(0, 1);
        if (!db.isEmpty() && profile.database.isEmpty())
            profile.database = db;

        QMap<QString, QString> params;
        parseSemicolonParams(paramPart, params, hadEmbeddedSecret);
        if (profile.database.isEmpty()) {
            const auto dbName = params.value(QStringLiteral("databasename"), params.value(QStringLiteral("database")));
            if (!dbName.isEmpty())
                profile.database = dbName;
        }
        if (profile.user.isEmpty()) {
            const auto uName = params.value(QStringLiteral("user"), params.value(QStringLiteral("username")));
            if (!uName.isEmpty())
                profile.user = uName;
        }
        if (params.contains(QStringLiteral("encrypt")))
            profile.tls = parseBoolFlag(params.value(QStringLiteral("encrypt")), profile.tls);
        return;
    }

    // H2 URLs
    if (scheme == QLatin1String("h2")) {
        profile.driver = DatabaseKind::H2;
        const int semiPos = rest.indexOf(QLatin1Char(';'));
        const auto mainPart = (semiPos >= 0) ? rest.left(semiPos) : rest;
        if (mainPart.startsWith(QLatin1String("tcp://"), Qt::CaseInsensitive) ||
            mainPart.startsWith(QLatin1String("ssl://"), Qt::CaseInsensitive)) {
            const QUrl u(QStringLiteral("http://") + mainPart.mid(6));
            if (!u.host().isEmpty() && profile.host.isEmpty())
                profile.host = u.host();
            if (u.port(0) > 0 && profile.port <= 0)
                profile.port = u.port(0);
            auto db = u.path();
            if (db.startsWith(QLatin1Char('/')))
                db.remove(0, 1);
            if (!db.isEmpty() && profile.database.isEmpty())
                profile.database = db;
            profile.h2File = false;
        } else {
            auto path = mainPart;
            if (path.startsWith(QLatin1String("file:"), Qt::CaseInsensitive))
                path = path.mid(5);
            if (profile.database.isEmpty())
                profile.database = path.trimmed();
            profile.h2File = true;
            profile.host.clear();
            profile.port = 0;
        }
        return;
    }

    // Generic scheme://host:port/database?params (MySQL, PostgreSQL, ClickHouse, Dameng, MariaDB, etc.)
    const int semiPos = rest.indexOf(QLatin1Char(';'));
    QString urlStr = rest;
    QMap<QString, QString> semiParams;
    if (semiPos >= 0 && !rest.contains(QLatin1Char('?'))) {
        urlStr = rest.left(semiPos);
        parseSemicolonParams(rest.mid(semiPos + 1), semiParams, hadEmbeddedSecret);
    }

    if (scheme == QLatin1String("clickhouse") || scheme == QLatin1String("ch")) {
        // Strip optional :http: / :https: sub-scheme
        if (urlStr.startsWith(QLatin1String("http:"), Qt::CaseInsensitive))
            urlStr = urlStr.mid(5);
        else if (urlStr.startsWith(QLatin1String("https:"), Qt::CaseInsensitive))
            urlStr = urlStr.mid(6);
    }

    if (!urlStr.startsWith(QLatin1String("//"))) {
        if (urlStr.startsWith(QLatin1Char('/')))
            urlStr = QStringLiteral("/") + urlStr;
        else
            urlStr = QStringLiteral("//") + urlStr;
    }

    const QUrl parsed(QStringLiteral("http:") + urlStr);
    if (!parsed.isValid())
        return;

    if (!parsed.userName().isEmpty() && profile.user.isEmpty())
        profile.user = parsed.userName();
    if (!parsed.password().isEmpty())
        hadEmbeddedSecret = true;

    if (!parsed.host().isEmpty() && profile.host.isEmpty())
        profile.host = parsed.host();
    if (parsed.port(0) > 0 && profile.port <= 0)
        profile.port = parsed.port(0);

    auto dbPath = parsed.path();
    if (dbPath.startsWith(QLatin1Char('/')))
        dbPath.remove(0, 1);
    if (profile.database.isEmpty() && !dbPath.isEmpty()) {
        // Trino/Presto may use catalog/schema; keep clean segment or full path
        profile.database = dbPath;
    }

    const QUrlQuery query(parsed);
    const auto items = query.queryItems();
    for (const auto &pair : items) {
        const auto k = pair.first.trimmed().toLower();
        const auto v = pair.second.trimmed();
        if (k == QLatin1String("password") || k == QLatin1String("pwd")) {
            if (!v.isEmpty())
                hadEmbeddedSecret = true;
            continue;
        }
        if ((k == QLatin1String("user") || k == QLatin1String("username")) && profile.user.isEmpty() && !v.isEmpty())
            profile.user = v;
        else if ((k == QLatin1String("schema") || k == QLatin1String("db") || k == QLatin1String("database")) &&
                 profile.database.isEmpty() && !v.isEmpty())
            profile.database = v;
        else if (k == QLatin1String("usessl") || k == QLatin1String("ssl") || k == QLatin1String("encrypt"))
            profile.tls = parseBoolFlag(v, profile.tls);
        else if (k == QLatin1String("sslmode")) {
            const auto m = v.toLower();
            if (m == QLatin1String("disable") || m == QLatin1String("false"))
                profile.tls = false;
            else if (m == QLatin1String("require") || m == QLatin1String("verify-ca") ||
                     m == QLatin1String("verify-full"))
                profile.tls = true;
        }
    }
    if (profile.database.isEmpty()) {
        const auto dbVal = semiParams.value(QStringLiteral("database"), semiParams.value(QStringLiteral("databasename")));
        if (!dbVal.isEmpty())
            profile.database = dbVal;
    }
}

void finalizeProfile(ConnectionProfile &profile,
                     ThirdPartyImportItem &item,
                     ThirdPartyClientKind format,
                     bool hadSecretWarning) {
    sanitizeImportedCredentials(profile);
    if (profile.id.isEmpty())
        profile.id = QUuid::createUuid().toString(QUuid::Id128);

    if (isFileDatabase(profile.driver) || profile.h2File) {
        profile.host.clear();
        profile.port = 0;
        profile.tls = false;
    } else {
        if (profile.host.trimmed().isEmpty())
            profile.host = QStringLiteral("localhost");
        if (profile.port <= 0)
            profile.port = defaultPortFor(profile.driver);
    }

    if (profile.name.trimmed().isEmpty()) {
        const auto suffix = isFileDatabase(profile.driver)
            ? QFileInfo(profile.database).fileName()
            : (profile.host + (profile.port > 0 ? QStringLiteral(":") + QString::number(profile.port) : QString()));
        profile.name = suffix.isEmpty()
            ? databaseKindName(profile.driver)
            : QStringLiteral("%1 (%2)").arg(databaseKindName(profile.driver), suffix);
    } else {
        profile.name = profile.name.trimmed();
    }

    if (profile.ssh.enabled) {
        if (profile.ssh.host.trimmed().isEmpty())
            profile.ssh.enabled = false;
        else {
            if (profile.ssh.port <= 0 || profile.ssh.port > 65535)
                profile.ssh.port = 22;
            if (!profile.ssh.keyFile.trimmed().isEmpty() &&
                profile.ssh.authentication == SshAuthentication::Password)
                profile.ssh.authentication = SshAuthentication::PublicKey;
        }
    }

    item.sourceFormat = thirdPartyClientName(format);
    if (hadSecretWarning)
        appendWarning(item.warning, QStringLiteral("原配置包含密码/密钥口令，出于安全已剥离，导入后需手动重新输入"));
    if (profile.driver == DatabaseKind::Unknown) {
        appendWarning(item.warning, QStringLiteral("未识别数据库类型，请导入后确认驱动类型"));
        item.selected = false;
    }
    if (isFileDatabase(profile.driver) && profile.database.trimmed().isEmpty()) {
        appendWarning(item.warning, QStringLiteral("文件路径为空，请导入后补充数据库路径"));
    }
    item.profile = std::move(profile);
}

// ---------------------------------------------------------------------------
// Format detection
// ---------------------------------------------------------------------------

ThirdPartyClientKind detectXmlFormat(const QByteArray &bytes) {
    QXmlStreamReader xml(bytes);
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::DTD) {
            if (xml.dtdName().compare(QLatin1String("plist"), Qt::CaseInsensitive) == 0 ||
                xml.text().toString().contains(QLatin1String("PropertyList"), Qt::CaseInsensitive))
                return ThirdPartyClientKind::TablePlus;
        } else if (token == QXmlStreamReader::StartElement) {
            const auto name = xml.name();
            if (name.compare(QLatin1String("plist"), Qt::CaseInsensitive) == 0)
                return ThirdPartyClientKind::TablePlus;
            if (name.compare(QLatin1String("Connections"), Qt::CaseInsensitive) == 0 ||
                name.compare(QLatin1String("Connection"), Qt::CaseInsensitive) == 0)
                return ThirdPartyClientKind::Navicat;
            if (name.compare(QLatin1String("project"), Qt::CaseInsensitive) == 0 ||
                name.compare(QLatin1String("data-source"), Qt::CaseInsensitive) == 0)
                return ThirdPartyClientKind::DataGrip;
            if (name.compare(QLatin1String("component"), Qt::CaseInsensitive) == 0 &&
                xml.attributes().value(QLatin1String("name")) == QLatin1String("DataSourceManagerImpl"))
                return ThirdPartyClientKind::DataGrip;
        }
    }
    return ThirdPartyClientKind::Auto;
}

ThirdPartyClientKind detectClientFormat(const QByteArray &bytes, const QString &fileNameHint) {
    const auto looksLikeArdmEntry = [](const QJsonObject &entry) {
        return entry.contains(QStringLiteral("host")) &&
               (entry.contains(QStringLiteral("auth")) || entry.contains(QStringLiteral("connectionName")) ||
                entry.contains(QStringLiteral("sshOptions")) || entry.contains(QStringLiteral("sslOptions")) ||
                entry.contains(QStringLiteral("sentinelOptions")) || entry.contains(QStringLiteral("cluster")) ||
                entry.contains(QStringLiteral("separator")));
    };
    const auto trimmed = bytes.trimmed();
    if (trimmed.startsWith('{') || trimmed.startsWith('[')) {
        QJsonParseError err;
        const auto doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error == QJsonParseError::NoError) {
            if (doc.isObject()) {
                const auto obj = doc.object();
                if (obj.contains(QStringLiteral("connections")) || obj.contains(QStringLiteral("folders"))) {
                    const auto conns = obj.value(QStringLiteral("connections"));
                    if (conns.isArray() && !conns.toArray().isEmpty() &&
                        looksLikeArdmEntry(conns.toArray().first().toObject())) {
                        return ThirdPartyClientKind::AnotherRedisDesktop;
                    }
                    return ThirdPartyClientKind::DBeaver;
                }
                for (auto it = obj.begin(); it != obj.end(); ++it) {
                    if (it.value().isObject() && looksLikeArdmEntry(it.value().toObject()))
                        return ThirdPartyClientKind::AnotherRedisDesktop;
                }
            } else if (doc.isArray()) {
                for (const auto &v : doc.array()) {
                    if (v.isObject() && looksLikeArdmEntry(v.toObject()))
                        return ThirdPartyClientKind::AnotherRedisDesktop;
                }
            }
        }
    }

    if (trimmed.startsWith('<')) {
        const auto xmlKind = detectXmlFormat(trimmed);
        if (xmlKind != ThirdPartyClientKind::Auto)
            return xmlKind;
    }

    const auto hint = fileNameHint.trimmed().toLower();
    if (hint.endsWith(QLatin1String(".ncx")))
        return ThirdPartyClientKind::Navicat;
    if (hint.endsWith(QLatin1String(".plist")))
        return ThirdPartyClientKind::TablePlus;
    if (hint.contains(QLatin1String("another")) || hint.contains(QLatin1String("ardm")))
        return ThirdPartyClientKind::AnotherRedisDesktop;
    if (hint.endsWith(QLatin1String(".json")) || hint.contains(QLatin1String("data-sources")))
        return ThirdPartyClientKind::DBeaver;
    if (hint.endsWith(QLatin1String(".xml")) || hint.contains(QLatin1String("datasources")))
        return ThirdPartyClientKind::DataGrip;

    return ThirdPartyClientKind::Auto;
}

// ---------------------------------------------------------------------------
// 1. Navicat (.ncx)
// ---------------------------------------------------------------------------

void parseNavicat(const QByteArray &bytes, ThirdPartyImportPlan &plan) {
    QXmlStreamReader xml(bytes);
    QStringList groupStack;
    bool foundConnectionsRoot = false;

    const auto attr = [](const QXmlStreamAttributes &attrs, std::initializer_list<const char *> keys) -> QString {
        for (const auto *k : keys) {
            const auto key = QLatin1String(k);
            if (attrs.hasAttribute(key))
                return attrs.value(key).toString();
        }
        return {};
    };

    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const auto tag = xml.name();
            if (tag.compare(QLatin1String("Connections"), Qt::CaseInsensitive) == 0) {
                foundConnectionsRoot = true;
                continue;
            }
            if (tag.compare(QLatin1String("Group"), Qt::CaseInsensitive) == 0 ||
                tag.compare(QLatin1String("Folder"), Qt::CaseInsensitive) == 0) {
                const auto gName = attr(xml.attributes(), {"Name", "GroupName", "name"}).trimmed();
                groupStack.push_back(gName);
                continue;
            }
            if (tag.compare(QLatin1String("Connection"), Qt::CaseInsensitive) == 0) {
                foundConnectionsRoot = true;
                const auto attrs = xml.attributes();

                ConnectionProfile profile;
                profile.driver = mapDriverToken(attr(attrs, {"ConnType", "Type", "Driver", "ServerType"}));
                profile.name = attr(attrs, {"ConnectionName", "Name", "name"});
                profile.host = attr(attrs, {"Host", "Server", "Hostname"}).trimmed();
                profile.port = parsePortNumber(attr(attrs, {"Port"}));
                profile.database = attr(attrs, {"Database", "DatabaseFileName", "FileName", "DbName"}).trimmed();
                if (profile.database.isEmpty() && profile.driver == DatabaseKind::Oracle) {
                    profile.database = attr(attrs, {"OracleServiceName", "ServiceName", "SID"}).trimmed();
                    if (!attr(attrs, {"SID"}).isEmpty() && attr(attrs, {"OracleServiceName", "ServiceName"}).isEmpty())
                        profile.oracle.addressKind = OracleAddressKind::SID;
                }
                const auto oraConnType = attr(attrs, {"OraConnType"}).trimmed().toUpper();
                if (oraConnType == QLatin1String("SID"))
                    profile.oracle.addressKind = OracleAddressKind::SID;

                profile.user = attr(attrs, {"UserName", "User", "Username"}).trimmed();

                if (profile.driver == DatabaseKind::MongoDb || profile.driver == DatabaseKind::DocumentDb) {
                    const QString mongoUri = attr(attrs, {"Uri", "MongoUri", "URI", "ConnectionString"}).trimmed();
                    if (!mongoUri.isEmpty()) {
                        const MongoReplicaSetConfig parsed = parseMongoConnectionUri(mongoUri);
                        if (parsed.error.isEmpty()) {
                            if (profile.host.isEmpty() && !parsed.hosts.isEmpty()) {
                                const QString firstHost = parsed.hosts.first();
                                const int cPos = firstHost.lastIndexOf(QLatin1Char(':'));
                                if (cPos > 0 && !firstHost.startsWith(QLatin1Char('['))) {
                                    profile.host = firstHost.left(cPos);
                                    const int p = parsePortNumber(firstHost.mid(cPos + 1));
                                    if (p > 0)
                                        profile.port = p;
                                } else {
                                    profile.host = firstHost;
                                }
                            }
                            if (profile.user.isEmpty() && !parsed.username.isEmpty())
                                profile.user = parsed.username;
                            if (profile.database.isEmpty() && !parsed.database.isEmpty())
                                profile.database = parsed.database;
                            profile.tls = profile.tls || parsed.tls;
                            if (!parsed.replicaSet.isEmpty())
                                profile.advanced.extraOptions += (profile.advanced.extraOptions.isEmpty() ? QString() : QStringLiteral(";")) + QStringLiteral("replicaSet=") + parsed.replicaSet;
                            if (!parsed.authSource.isEmpty())
                                profile.advanced.extraOptions += (profile.advanced.extraOptions.isEmpty() ? QString() : QStringLiteral(";")) + QStringLiteral("authSource=") + parsed.authSource;
                        }
                    }
                    const QString xmlReplicaSet = attr(attrs, {"ReplicaSet", "ReplicaSetName"}).trimmed();
                    if (!xmlReplicaSet.isEmpty() && !profile.advanced.extraOptions.contains(QStringLiteral("replicaSet=")))
                        profile.advanced.extraOptions += (profile.advanced.extraOptions.isEmpty() ? QString() : QStringLiteral(";")) + QStringLiteral("replicaSet=") + xmlReplicaSet;
                    const QString xmlAuthDb = attr(attrs, {"AuthDatabase", "AuthSource"}).trimmed();
                    if (!xmlAuthDb.isEmpty() && !profile.advanced.extraOptions.contains(QStringLiteral("authSource=")))
                        profile.advanced.extraOptions += (profile.advanced.extraOptions.isEmpty() ? QString() : QStringLiteral(";")) + QStringLiteral("authSource=") + xmlAuthDb;
                }

                const auto envRaw = attr(attrs, {"Environment", "Enviroment"});
                if (!envRaw.isEmpty())
                    profile.environment = connectionEnvironmentFromKey(envRaw);

                const auto sslFlag = attr(attrs, {"SSL", "UseSSL", "SSL_Use"});
                if (!sslFlag.isEmpty())
                    profile.tls = parseBoolFlag(sslFlag, profile.tls);

                const auto sshHost = attr(attrs, {"SSH_Host", "SshHost"}).trimmed();
                const auto sshUse = attr(attrs, {"SSH", "UseSSH", "SshEnabled"});
                if (!sshHost.isEmpty() && parseBoolFlag(sshUse, true)) {
                    profile.ssh.enabled = true;
                    profile.ssh.host = sshHost;
                    const int sshPort = parsePortNumber(attr(attrs, {"SSH_Port", "SshPort"}));
                    profile.ssh.port = sshPort > 0 ? sshPort : 22;
                    profile.ssh.user = attr(attrs, {"SSH_UserName", "SSH_User", "SshUser"}).trimmed();
                    profile.ssh.keyFile = attr(attrs, {"SSH_PrivateKey", "SSH_KeyFile", "SshPrivateKey"}).trimmed();
                    const auto auth = attr(attrs, {"SSH_AuthenMethod", "SSH_AuthMethod"}).trimmed().toLower();
                    if (!profile.ssh.keyFile.isEmpty() || auth.contains(QLatin1String("key")))
                        profile.ssh.authentication = SshAuthentication::PublicKey;
                    else
                        profile.ssh.authentication = SshAuthentication::Password;
                }

                bool hadSecret = false;
                if (!attr(attrs, {"Password", "SSH_Password", "SSH_Passphrase"}).isEmpty() ||
                    parseBoolFlag(attr(attrs, {"SavePassword", "SSH_SavePassword"}), false)) {
                    hadSecret = true;
                }

                ThirdPartyImportItem item;
                auto explicitGroup = attr(attrs, {"GroupName", "Group", "Folder"}).trimmed();
                if (explicitGroup.isEmpty() && !groupStack.isEmpty()) {
                    QStringList nonEmpty;
                    for (const auto &g : std::as_const(groupStack)) {
                        if (!g.isEmpty())
                            nonEmpty.append(g);
                    }
                    explicitGroup = nonEmpty.join(QStringLiteral("/"));
                }
                item.groupName = explicitGroup;

                finalizeProfile(profile, item, ThirdPartyClientKind::Navicat, hadSecret);
                plan.items.push_back(std::move(item));
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const auto tag = xml.name();
            if ((tag.compare(QLatin1String("Group"), Qt::CaseInsensitive) == 0 ||
                 tag.compare(QLatin1String("Folder"), Qt::CaseInsensitive) == 0) &&
                !groupStack.isEmpty()) {
                groupStack.pop_back();
            }
        }
    }

    if (xml.hasError()) {
        plan.warnings << quesail::trText(QStringLiteral("Navicat XML 解析错误：%1")).arg(xml.errorString());
    } else if (!foundConnectionsRoot) {
        plan.warnings << QStringLiteral("未在文件中发现 Navicat <Connections> 或 <Connection> 节点");
    }
}

// ---------------------------------------------------------------------------
// 2. DBeaver (data-sources.json)
// ---------------------------------------------------------------------------

void parseDBeaverEntry(const QString &keyName, const QJsonObject &entry, ThirdPartyImportPlan &plan) {
    const auto cfg = entry.value(QStringLiteral("configuration")).toObject();
    const auto props = cfg.value(QStringLiteral("properties")).toObject();

    ConnectionProfile profile;
    profile.name = entry.value(QStringLiteral("name")).toString().trimmed();
    if (profile.name.isEmpty())
        profile.name = keyName.trimmed();

    const auto provider = entry.value(QStringLiteral("provider")).toString();
    const auto driver = entry.value(QStringLiteral("driver")).toString();
    profile.driver = mapDriverToken(driver);
    if (profile.driver == DatabaseKind::Unknown)
        profile.driver = mapDriverToken(provider);

    profile.host = cfg.value(QStringLiteral("host")).toString().trimmed();
    profile.port = jsonPortNumber(cfg.value(QStringLiteral("port")));
    profile.database = cfg.value(QStringLiteral("database")).toString().trimmed();
    profile.user = cfg.value(QStringLiteral("user")).toString().trimmed();

    const auto connType = cfg.value(QStringLiteral("type")).toString();
    if (!connType.isEmpty())
        profile.environment = connectionEnvironmentFromKey(connType);

    bool hadSecret = false;
    if (entry.value(QStringLiteral("save-password")).toBool(false) ||
        !entry.value(QStringLiteral("password")).toString().isEmpty() ||
        !cfg.value(QStringLiteral("password")).toString().isEmpty() ||
        !props.value(QStringLiteral("password")).toString().isEmpty()) {
        hadSecret = true;
    }

    const auto url = cfg.value(QStringLiteral("url")).toString().trimmed();
    if (!url.isEmpty()) {
        parseJdbcUrl(url, profile, hadSecret);
    }

    // DBeaver handlers.ssh_tunnel
    auto handlers = cfg.value(QStringLiteral("handlers")).toObject();
    if (handlers.isEmpty())
        handlers = entry.value(QStringLiteral("handlers")).toObject();
    auto sshTunnel = handlers.value(QStringLiteral("ssh_tunnel")).toObject();
    if (sshTunnel.isEmpty())
        sshTunnel = handlers.value(QStringLiteral("ssh")).toObject();
    if (!sshTunnel.isEmpty()) {
        const auto sshProps = sshTunnel.value(QStringLiteral("properties")).toObject();
        const auto sshHost = sshProps.value(QStringLiteral("host")).toString().trimmed();
        const bool enabled = sshTunnel.contains(QStringLiteral("enabled"))
            ? sshTunnel.value(QStringLiteral("enabled")).toBool(false)
            : !sshHost.isEmpty();
        if (enabled && !sshHost.isEmpty()) {
            profile.ssh.enabled = true;
            profile.ssh.host = sshHost;
            const int sshPort = jsonPortNumber(sshProps.value(QStringLiteral("port")));
            profile.ssh.port = sshPort > 0 ? sshPort : 22;
            profile.ssh.user = sshProps.value(QStringLiteral("user")).toString().trimmed();
            profile.ssh.keyFile = sshProps.value(QStringLiteral("keyPath")).toString().trimmed();
            if (profile.ssh.keyFile.isEmpty())
                profile.ssh.keyFile = sshProps.value(QStringLiteral("keyFile")).toString().trimmed();
            const auto authType = sshProps.value(QStringLiteral("authType")).toString().trimmed().toUpper();
            if (authType == QLatin1String("PUBLIC_KEY") || !profile.ssh.keyFile.isEmpty())
                profile.ssh.authentication = SshAuthentication::PublicKey;
            else if (authType == QLatin1String("AGENT"))
                profile.ssh.authentication = SshAuthentication::Agent;
            else
                profile.ssh.authentication = SshAuthentication::Password;
        }
        if (!sshProps.value(QStringLiteral("password")).toString().isEmpty() ||
            !sshProps.value(QStringLiteral("keyPassword")).toString().isEmpty() ||
            !sshProps.value(QStringLiteral("passphrase")).toString().isEmpty() ||
            sshTunnel.value(QStringLiteral("save-password")).toBool(false)) {
            hadSecret = true;
        }
    }

    if (props.contains(QStringLiteral("useSSL")))
        profile.tls = parseBoolFlag(props.value(QStringLiteral("useSSL")).toVariant().toString(), profile.tls);

    ThirdPartyImportItem item;
    item.groupName = entry.value(QStringLiteral("folder")).toString().trimmed();
    finalizeProfile(profile, item, ThirdPartyClientKind::DBeaver, hadSecret);
    plan.items.push_back(std::move(item));
}

void parseDBeaver(const QByteArray &bytes, ThirdPartyImportPlan &plan) {
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        plan.warnings << quesail::trText(QStringLiteral("DBeaver JSON 解析错误：%1")).arg(err.errorString());
        return;
    }
    const auto root = doc.object();
    const auto connectionsVal = root.value(QStringLiteral("connections"));
    if (connectionsVal.isObject()) {
        const auto connections = connectionsVal.toObject();
        for (auto it = connections.constBegin(); it != connections.constEnd(); ++it) {
            if (it.value().isObject())
                parseDBeaverEntry(it.key(), it.value().toObject(), plan);
        }
    } else if (connectionsVal.isArray()) {
        const auto arr = connectionsVal.toArray();
        for (const auto &v : arr) {
            if (v.isObject())
                parseDBeaverEntry(QString(), v.toObject(), plan);
        }
    } else {
        plan.warnings << QStringLiteral("未在 JSON 中发现 DBeaver \"connections\" 字段");
    }
}

// ---------------------------------------------------------------------------
// 3. JetBrains DataGrip (dataSources.xml)
// ---------------------------------------------------------------------------

void parseDataGrip(const QByteArray &bytes, ThirdPartyImportPlan &plan) {
    QXmlStreamReader xml(bytes);
    bool inDataSource = false;
    bool inSshProps = false;
    bool inSslConfig = false;
    bool sshExplicitlyDisabled = false;
    bool hadSecret = false;
    bool foundAnyTag = false;
    ConnectionProfile current;
    QString groupName;
    QString jdbcUrl;

    const auto resetCurrent = [&] {
        current = ConnectionProfile{};
        groupName.clear();
        jdbcUrl.clear();
        inSshProps = false;
        inSslConfig = false;
        sshExplicitlyDisabled = false;
        hadSecret = false;
    };

    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const auto tag = xml.name();
            if (tag.compare(QLatin1String("component"), Qt::CaseInsensitive) == 0 &&
                xml.attributes().value(QLatin1String("name")) == QLatin1String("DataSourceManagerImpl")) {
                foundAnyTag = true;
                continue;
            }
            if (tag.compare(QLatin1String("data-source"), Qt::CaseInsensitive) == 0) {
                foundAnyTag = true;
                resetCurrent();
                inDataSource = true;
                const auto attrs = xml.attributes();
                current.name = attrs.value(QLatin1String("name")).toString().trimmed();
                groupName = attrs.value(QLatin1String("group")).toString().trimmed();
                continue;
            }
            if (!inDataSource)
                continue;

            if (tag.compare(QLatin1String("ssh-properties"), Qt::CaseInsensitive) == 0 ||
                tag.compare(QLatin1String("ssh-tunnel"), Qt::CaseInsensitive) == 0) {
                inSshProps = true;
                const auto enabledAttr = xml.attributes().value(QLatin1String("enabled")).toString();
                if (!enabledAttr.isEmpty()) {
                    const bool enabled = parseBoolFlag(enabledAttr, false);
                    current.ssh.enabled = enabled;
                    sshExplicitlyDisabled = !enabled;
                }
                continue;
            }
            if (tag.compare(QLatin1String("ssl-config"), Qt::CaseInsensitive) == 0) {
                inSslConfig = true;
                const auto enabledAttr = xml.attributes().value(QLatin1String("enabled")).toString();
                if (!enabledAttr.isEmpty())
                    current.tls = parseBoolFlag(enabledAttr, current.tls);
                continue;
            }
            if (tag.compare(QLatin1String("property"), Qt::CaseInsensitive) == 0) {
                const auto pName = xml.attributes().value(QLatin1String("name")).toString().trimmed().toLower();
                const auto pVal = xml.attributes().value(QLatin1String("value")).toString();
                if (pName == QLatin1String("password") || pName == QLatin1String("pwd")) {
                    if (!pVal.isEmpty())
                        hadSecret = true;
                } else if (pName == QLatin1String("user") && current.user.isEmpty()) {
                    current.user = pVal.trimmed();
                } else if (pName == QLatin1String("usessl") || pName == QLatin1String("ssl")) {
                    current.tls = parseBoolFlag(pVal, current.tls);
                }
                continue;
            }

            const auto text = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
            if (inSshProps) {
                if (tag.compare(QLatin1String("enabled"), Qt::CaseInsensitive) == 0) {
                    const bool enabled = parseBoolFlag(text, false);
                    current.ssh.enabled = enabled;
                    sshExplicitlyDisabled = !enabled;
                } else if (tag.compare(QLatin1String("host"), Qt::CaseInsensitive) == 0) {
                    current.ssh.host = text;
                } else if (tag.compare(QLatin1String("port"), Qt::CaseInsensitive) == 0) {
                    const int p = parsePortNumber(text);
                    if (p > 0)
                        current.ssh.port = p;
                } else if (tag.compare(QLatin1String("user"), Qt::CaseInsensitive) == 0 ||
                           tag.compare(QLatin1String("username"), Qt::CaseInsensitive) == 0) {
                    current.ssh.user = text;
                } else if (tag.compare(QLatin1String("key-file"), Qt::CaseInsensitive) == 0 ||
                           tag.compare(QLatin1String("private-key-file"), Qt::CaseInsensitive) == 0) {
                    current.ssh.keyFile = text;
                } else if (tag.compare(QLatin1String("auth-type"), Qt::CaseInsensitive) == 0) {
                    const auto upper = text.toUpper();
                    if (upper.contains(QLatin1String("KEY")))
                        current.ssh.authentication = SshAuthentication::PublicKey;
                    else if (upper.contains(QLatin1String("OPEN_SSH")) || upper.contains(QLatin1String("AGENT")))
                        current.ssh.authentication = SshAuthentication::Agent;
                    else
                        current.ssh.authentication = SshAuthentication::Password;
                } else if (tag.compare(QLatin1String("password"), Qt::CaseInsensitive) == 0 ||
                           tag.compare(QLatin1String("passphrase"), Qt::CaseInsensitive) == 0) {
                    if (!text.isEmpty())
                        hadSecret = true;
                }
                continue;
            }

            if (inSslConfig) {
                if (tag.compare(QLatin1String("enabled"), Qt::CaseInsensitive) == 0)
                    current.tls = parseBoolFlag(text, current.tls);
                else if (tag.compare(QLatin1String("ca-certificate"), Qt::CaseInsensitive) == 0)
                    current.ssl.caFile = text;
                else if (tag.compare(QLatin1String("client-certificate"), Qt::CaseInsensitive) == 0)
                    current.ssl.certificateFile = text;
                else if (tag.compare(QLatin1String("client-key"), Qt::CaseInsensitive) == 0)
                    current.ssl.keyFile = text;
                continue;
            }

            if (tag.compare(QLatin1String("driver-ref"), Qt::CaseInsensitive) == 0) {
                if (current.driver == DatabaseKind::Unknown)
                    current.driver = mapDriverToken(text);
            } else if (tag.compare(QLatin1String("jdbc-driver"), Qt::CaseInsensitive) == 0) {
                current.jdbcDriverClass = text;
                if (current.driver == DatabaseKind::Unknown)
                    current.driver = mapDriverToken(text);
            } else if (tag.compare(QLatin1String("jdbc-url"), Qt::CaseInsensitive) == 0) {
                jdbcUrl = text;
            } else if (tag.compare(QLatin1String("user-name"), Qt::CaseInsensitive) == 0 ||
                       tag.compare(QLatin1String("username"), Qt::CaseInsensitive) == 0) {
                current.user = text;
            } else if (tag.compare(QLatin1String("password"), Qt::CaseInsensitive) == 0) {
                if (!text.isEmpty())
                    hadSecret = true;
            } else if (tag.compare(QLatin1String("secret-storage"), Qt::CaseInsensitive) == 0) {
                if (!text.isEmpty())
                    hadSecret = true;
            } else if (tag.compare(QLatin1String("group"), Qt::CaseInsensitive) == 0) {
                if (!text.isEmpty())
                    groupName = text;
            } else if (tag.compare(QLatin1String("comment"), Qt::CaseInsensitive) == 0) {
                current.notes = text;
            } else if (tag.compare(QLatin1String("environment"), Qt::CaseInsensitive) == 0) {
                current.environment = connectionEnvironmentFromKey(text);
            } else if (tag.compare(QLatin1String("read-only"), Qt::CaseInsensitive) == 0) {
                current.readOnly = parseBoolFlag(text, current.readOnly);
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const auto tag = xml.name();
            if (!inDataSource)
                continue;
            if (tag.compare(QLatin1String("ssh-properties"), Qt::CaseInsensitive) == 0 ||
                tag.compare(QLatin1String("ssh-tunnel"), Qt::CaseInsensitive) == 0) {
                inSshProps = false;
            } else if (tag.compare(QLatin1String("ssl-config"), Qt::CaseInsensitive) == 0) {
                inSslConfig = false;
            } else if (tag.compare(QLatin1String("data-source"), Qt::CaseInsensitive) == 0) {
                inDataSource = false;
                if (!jdbcUrl.isEmpty())
                    parseJdbcUrl(jdbcUrl, current, hadSecret);
                if (!sshExplicitlyDisabled && !current.ssh.host.trimmed().isEmpty())
                    current.ssh.enabled = true;
                ThirdPartyImportItem item;
                item.groupName = groupName;
                finalizeProfile(current, item, ThirdPartyClientKind::DataGrip, hadSecret);
                plan.items.push_back(std::move(item));
            }
        }
    }

    if (xml.hasError()) {
        plan.warnings << quesail::trText(QStringLiteral("DataGrip XML 解析错误：%1")).arg(xml.errorString());
    } else if (!foundAnyTag) {
        plan.warnings << QStringLiteral("未在文件中发现 DataGrip <data-source> 节点");
    }
}

// ---------------------------------------------------------------------------
// 4. TablePlus (Connections.plist XML)
// ---------------------------------------------------------------------------

struct PlistValue {
    enum class Kind { Null, Bool, Int, String, Array, Dict };
    Kind kind = Kind::Null;
    bool boolVal = false;
    int intVal = 0;
    QString strVal;
    QVector<PlistValue> arrayVal;
    QMap<QString, PlistValue> dictVal;

    QString asString() const {
        if (kind == Kind::String)
            return strVal;
        if (kind == Kind::Int)
            return QString::number(intVal);
        if (kind == Kind::Bool)
            return boolVal ? QStringLiteral("true") : QStringLiteral("false");
        return {};
    }
    int asInt(int fallback = 0) const {
        if (kind == Kind::Int)
            return intVal;
        if (kind == Kind::String) {
            bool ok = false;
            const int v = strVal.trimmed().toInt(&ok);
            return ok ? v : fallback;
        }
        if (kind == Kind::Bool)
            return boolVal ? 1 : 0;
        return fallback;
    }
    bool asBool(bool fallback = false) const {
        if (kind == Kind::Bool)
            return boolVal;
        if (kind == Kind::Int)
            return intVal != 0;
        if (kind == Kind::String)
            return parseBoolFlag(strVal, fallback);
        return fallback;
    }
};

PlistValue readPlistNode(QXmlStreamReader &xml, int depth) {
    PlistValue val;
    if (depth > maxPlistDepth) {
        xml.skipCurrentElement();
        return val;
    }
    const auto tag = xml.name().toString().toLower();
    if (tag == QLatin1String("true")) {
        xml.skipCurrentElement();
        val.kind = PlistValue::Kind::Bool;
        val.boolVal = true;
        return val;
    }
    if (tag == QLatin1String("false")) {
        xml.skipCurrentElement();
        val.kind = PlistValue::Kind::Bool;
        val.boolVal = false;
        return val;
    }
    if (tag == QLatin1String("integer")) {
        bool ok = false;
        const int parsed = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed().toInt(&ok);
        val.kind = PlistValue::Kind::Int;
        val.intVal = ok ? parsed : 0;
        return val;
    }
    if (tag == QLatin1String("string") || tag == QLatin1String("real") || tag == QLatin1String("date") ||
        tag == QLatin1String("data")) {
        val.kind = PlistValue::Kind::String;
        val.strVal = xml.readElementText(QXmlStreamReader::SkipChildElements);
        return val;
    }
    if (tag == QLatin1String("array")) {
        val.kind = PlistValue::Kind::Array;
        while (!xml.atEnd()) {
            const auto token = xml.readNext();
            if (token == QXmlStreamReader::EndElement)
                break;
            if (token == QXmlStreamReader::StartElement)
                val.arrayVal.push_back(readPlistNode(xml, depth + 1));
        }
        return val;
    }
    if (tag == QLatin1String("dict")) {
        val.kind = PlistValue::Kind::Dict;
        QString currentKey;
        bool hasKey = false;
        while (!xml.atEnd()) {
            const auto token = xml.readNext();
            if (token == QXmlStreamReader::EndElement)
                break;
            if (token == QXmlStreamReader::StartElement) {
                if (xml.name().compare(QLatin1String("key"), Qt::CaseInsensitive) == 0) {
                    currentKey = xml.readElementText(QXmlStreamReader::SkipChildElements);
                    hasKey = true;
                } else {
                    auto child = readPlistNode(xml, depth + 1);
                    if (hasKey) {
                        val.dictVal.insert(currentKey, std::move(child));
                        hasKey = false;
                    }
                }
            }
        }
        return val;
    }
    xml.skipCurrentElement();
    return val;
}

void parseTablePlusDict(const QMap<QString, PlistValue> &dict,
                        const QHash<QString, QString> &groupIdMap,
                        ThirdPartyImportPlan &plan) {
    const auto strField = [&](std::initializer_list<const char *> keys) -> QString {
        for (const auto *k : keys) {
            const auto it = dict.constFind(QLatin1String(k));
            if (it != dict.cend()) {
                const auto s = it->asString().trimmed();
                if (!s.isEmpty())
                    return s;
            }
        }
        return {};
    };

    ConnectionProfile profile;
    profile.name = strField({"ConnectionName", "Name"});
    profile.driver = mapDriverToken(strField({"Driver", "DatabaseType"}));
    profile.host = strField({"DatabaseHost", "Host"});
    profile.port = parsePortNumber(strField({"DatabasePort", "Port"}));
    profile.database = strField({"DatabaseName", "DatabasePath", "Database"});
    profile.user = strField({"DatabaseUser", "User"});

    // Note TablePlus's famous typo "Enviroment" alongside "Environment"
    const auto envStr = strField({"Enviroment", "Environment"});
    if (!envStr.isEmpty())
        profile.environment = connectionEnvironmentFromKey(envStr);

    const auto tlsMode = strField({"TlsMode", "UseSSL", "isUseSSL"}).toLower();
    if (!tlsMode.isEmpty()) {
        if (tlsMode == QLatin1String("disable") || tlsMode == QLatin1String("disabled") ||
            tlsMode == QLatin1String("false") || tlsMode == QLatin1String("0"))
            profile.tls = false;
        else if (tlsMode == QLatin1String("require") || tlsMode == QLatin1String("verify-ca") ||
                 tlsMode == QLatin1String("verify-full") || tlsMode == QLatin1String("true") ||
                 tlsMode == QLatin1String("1"))
            profile.tls = true;
    }

    const auto sshHost = strField({"ServerAddress", "SSHHost", "SshHost"});
    bool sshEnabled = !sshHost.isEmpty();
    const auto useSshIt = dict.constFind(QStringLiteral("isUseSSH"));
    if (useSshIt != dict.cend())
        sshEnabled = useSshIt->asBool(sshEnabled);
    if (sshEnabled && !sshHost.isEmpty()) {
        profile.ssh.enabled = true;
        profile.ssh.host = sshHost;
        const int sshPort = parsePortNumber(strField({"ServerPort", "SSHPort", "SshPort"}));
        profile.ssh.port = sshPort > 0 ? sshPort : 22;
        profile.ssh.user = strField({"ServerUser", "SSHUser", "SshUser"});
        profile.ssh.keyFile = strField({"ServerPrivateKeyName", "ServerKeyFile", "SSHKeyFile"});
        profile.ssh.authentication =
            profile.ssh.keyFile.isEmpty() ? SshAuthentication::Password : SshAuthentication::PublicKey;
    }

    bool hadSecret = false;
    if (!strField({"DatabasePassword", "Password", "ServerPassword", "ServerPrivateKeyPassphrase",
                   "DatabasePasswordKeychain", "ServerPasswordKeychain"})
             .isEmpty()) {
        hadSecret = true;
    }
    const auto savePwIt = dict.constFind(QStringLiteral("isSavePassword"));
    if (savePwIt != dict.cend() && savePwIt->asBool(false))
        hadSecret = true;

    ThirdPartyImportItem item;
    auto groupName = strField({"GroupName", "Group", "Folder"});
    if (groupName.isEmpty()) {
        const auto gid = strField({"GroupID", "GroupId"});
        if (!gid.isEmpty())
            groupName = groupIdMap.value(gid);
    }
    item.groupName = groupName;

    finalizeProfile(profile, item, ThirdPartyClientKind::TablePlus, hadSecret);
    plan.items.push_back(std::move(item));
}

void parseTablePlus(const QByteArray &bytes, ThirdPartyImportPlan &plan) {
    QXmlStreamReader xml(bytes);
    PlistValue rootValue;
    bool foundPlist = false;

    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            if (xml.name().compare(QLatin1String("plist"), Qt::CaseInsensitive) == 0) {
                foundPlist = true;
                while (!xml.atEnd()) {
                    const auto inner = xml.readNext();
                    if (inner == QXmlStreamReader::EndElement)
                        break;
                    if (inner == QXmlStreamReader::StartElement) {
                        rootValue = readPlistNode(xml, 0);
                        break;
                    }
                }
                break;
            }
        }
    }

    if (xml.hasError()) {
        plan.warnings << quesail::trText(QStringLiteral("TablePlus plist 解析错误：%1")).arg(xml.errorString());
        return;
    }
    if (!foundPlist) {
        plan.warnings << QStringLiteral("未在文件中发现 TablePlus <plist> 根节点");
        return;
    }

    QHash<QString, QString> groupIdMap;
    QVector<PlistValue> entries;

    if (rootValue.kind == PlistValue::Kind::Array) {
        entries = rootValue.arrayVal;
    } else if (rootValue.kind == PlistValue::Kind::Dict) {
        const auto groupsIt = rootValue.dictVal.constFind(QStringLiteral("Groups"));
        if (groupsIt != rootValue.dictVal.cend() && groupsIt->kind == PlistValue::Kind::Array) {
            for (const auto &g : groupsIt->arrayVal) {
                if (g.kind == PlistValue::Kind::Dict) {
                    const auto id = g.dictVal.value(QStringLiteral("ID")).asString().trimmed();
                    const auto name = g.dictVal.value(QStringLiteral("Name")).asString().trimmed();
                    if (!id.isEmpty() && !name.isEmpty())
                        groupIdMap.insert(id, name);
                }
            }
        }
        const auto connsIt = rootValue.dictVal.constFind(QStringLiteral("Connections"));
        if (connsIt != rootValue.dictVal.cend() && connsIt->kind == PlistValue::Kind::Array) {
            entries = connsIt->arrayVal;
        } else if (rootValue.dictVal.contains(QStringLiteral("ConnectionName")) ||
                   rootValue.dictVal.contains(QStringLiteral("Driver"))) {
            entries.push_back(rootValue);
        }
    }

    for (const auto &entry : std::as_const(entries)) {
        if (entry.kind == PlistValue::Kind::Dict)
            parseTablePlusDict(entry.dictVal, groupIdMap, plan);
    }
}

// ---------------------------------------------------------------------------
// Duplicate matching
// ---------------------------------------------------------------------------

QString normalizedDatabasePath(const QString &path) {
    const auto trimmed = path.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QFileInfo info(trimmed);
    const auto canonical = info.canonicalFilePath();
    return canonical.isEmpty() ? info.filePath() : canonical;
}

bool sameEndpoint(const ConnectionProfile &a, const ConnectionProfile &b) {
    if (a.driver != b.driver || a.driver == DatabaseKind::Unknown)
        return false;
    if (isFileDatabase(a.driver) || a.h2File || b.h2File) {
        const auto pa = normalizedDatabasePath(a.database);
        const auto pb = normalizedDatabasePath(b.database);
        return !pa.isEmpty() && pa == pb;
    }
    if (a.host.trimmed().isEmpty() || b.host.trimmed().isEmpty())
        return false;
    return a.host.trimmed().compare(b.host.trimmed(), Qt::CaseInsensitive) == 0 && a.port == b.port &&
           a.database.trimmed().compare(b.database.trimmed(), Qt::CaseInsensitive) == 0;
}

int findConflictIndex(const QVector<ConnectionProfile> &list,
                      const ThirdPartyImportItem &item,
                      bool &nameCollision) {
    nameCollision = false;
    const auto &candidate = item.profile;
    if (!item.duplicateOfId.isEmpty()) {
        for (int i = 0; i < list.size(); ++i) {
            if (list.at(i).id == item.duplicateOfId) {
                nameCollision = list.at(i).name.compare(candidate.name, Qt::CaseInsensitive) == 0;
                return i;
            }
        }
    }
    for (int i = 0; i < list.size(); ++i) {
        if (list.at(i).name.compare(candidate.name, Qt::CaseInsensitive) == 0) {
            nameCollision = true;
            return i;
        }
    }
    for (int i = 0; i < list.size(); ++i) {
        if (sameEndpoint(list.at(i), candidate))
            return i;
    }
    return -1;
}

} // namespace

void parseAnotherRedisDesktopEntry(const QString &keyName, const QJsonObject &entry,
                                   ThirdPartyImportPlan &plan) {
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Redis;
    profile.name = entry.value(QStringLiteral("connectionName")).toString().trimmed();
    if (profile.name.isEmpty())
        profile.name = entry.value(QStringLiteral("name")).toString().trimmed();
    if (profile.name.isEmpty())
        profile.name = keyName.trimmed();

    profile.host = entry.value(QStringLiteral("host")).toString().trimmed();
    const int port = jsonPortNumber(entry.value(QStringLiteral("port")));
    profile.port = port > 0 ? port : 6379;
    profile.user = entry.value(QStringLiteral("username")).toString().trimmed();
    const auto dbVal = entry.value(QStringLiteral("db"));
    if (dbVal.isDouble())
        profile.database = QString::number(dbVal.toInt());
    else if (dbVal.isString())
        profile.database = dbVal.toString().trimmed();
    profile.redis.mode = entry.value(QStringLiteral("cluster")).toBool(false) ? RedisMode::Cluster : RedisMode::Standalone;

    bool hadSecret = !entry.value(QStringLiteral("auth")).toString().isEmpty() ||
                     !entry.value(QStringLiteral("password")).toString().isEmpty();

    if (entry.value(QStringLiteral("sslOptions")).isObject()) {
        const auto ssl = entry.value(QStringLiteral("sslOptions")).toObject();
        profile.tls = true;
        if (!ssl.value(QStringLiteral("passphrase")).toString().isEmpty())
            hadSecret = true;
    } else if (entry.value(QStringLiteral("ssl")).toBool(false)) {
        profile.tls = true;
    }

    if (entry.value(QStringLiteral("sshOptions")).isObject()) {
        const auto ssh = entry.value(QStringLiteral("sshOptions")).toObject();
        const auto sshHost = ssh.value(QStringLiteral("host")).toString().trimmed();
        if (!sshHost.isEmpty()) {
            profile.ssh.enabled = true;
            profile.ssh.host = sshHost;
            const int sshPort = jsonPortNumber(ssh.value(QStringLiteral("port")));
            profile.ssh.port = sshPort > 0 ? sshPort : 22;
            profile.ssh.user = ssh.value(QStringLiteral("username")).toString().trimmed();
            profile.ssh.keyFile = ssh.value(QStringLiteral("privatekey")).toString().trimmed();
            profile.ssh.authentication = profile.ssh.keyFile.isEmpty()
                ? SshAuthentication::Password : SshAuthentication::PublicKey;
        }
        if (!ssh.value(QStringLiteral("password")).toString().isEmpty() ||
            !ssh.value(QStringLiteral("passphrase")).toString().isEmpty()) {
            hadSecret = true;
        }
    }

    ThirdPartyImportItem item;
    finalizeProfile(profile, item, ThirdPartyClientKind::AnotherRedisDesktop, hadSecret);
    plan.items.push_back(std::move(item));
}

void parseAnotherRedisDesktop(const QByteArray &bytes, ThirdPartyImportPlan &plan) {
    QJsonParseError err{};
    const auto doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        plan.warnings << quesail::trText(QStringLiteral("Another Redis Desktop JSON 解析错误：%1")).arg(err.errorString());
        return;
    }
    if (doc.isArray()) {
        const auto arr = doc.array();
        for (const auto &v : arr) {
            if (v.isObject())
                parseAnotherRedisDesktopEntry(QString(), v.toObject(), plan);
        }
        return;
    }
    if (doc.isObject()) {
        const auto root = doc.object();
        const auto conns = root.value(QStringLiteral("connections"));
        if (conns.isArray()) {
            for (const auto &v : conns.toArray()) {
                if (v.isObject())
                    parseAnotherRedisDesktopEntry(QString(), v.toObject(), plan);
            }
            return;
        }
        for (auto it = root.begin(); it != root.end(); ++it) {
            if (it.value().isObject())
                parseAnotherRedisDesktopEntry(it.key(), it.value().toObject(), plan);
        }
    }
}

QString thirdPartyClientName(ThirdPartyClientKind kind) {
    switch (kind) {
    case ThirdPartyClientKind::Auto:
        return QStringLiteral("自动识别");
    case ThirdPartyClientKind::Navicat:
        return QStringLiteral("Navicat (.ncx)");
    case ThirdPartyClientKind::DBeaver:
        return QStringLiteral("DBeaver (data-sources.json)");
    case ThirdPartyClientKind::DataGrip:
        return QStringLiteral("DataGrip (dataSources.xml)");
    case ThirdPartyClientKind::TablePlus:
        return QStringLiteral("TablePlus (Connections.plist)");
    case ThirdPartyClientKind::AnotherRedisDesktop:
        return QStringLiteral("Another Redis Desktop Manager (JSON)");
    }
    return QStringLiteral("自动识别");
}

ThirdPartyImportPlan parseThirdPartyConnections(const QByteArray &bytes,
                                                const QString &fileNameHint,
                                                const WorkspaceProfiles &existing,
                                                ThirdPartyClientKind forced) {
    ThirdPartyImportPlan plan;
    if (bytes.trimmed().isEmpty()) {
        plan.warnings << QStringLiteral("配置文件为空");
        return plan;
    }
    if (bytes.size() > maxImportBytes) {
        plan.warnings << QStringLiteral("配置文件超过 16 MiB 上限");
        return plan;
    }

    plan.detectedFormat =
        (forced == ThirdPartyClientKind::Auto) ? detectClientFormat(bytes, fileNameHint) : forced;

    switch (plan.detectedFormat) {
    case ThirdPartyClientKind::Navicat:
        parseNavicat(bytes, plan);
        break;
    case ThirdPartyClientKind::DBeaver:
        parseDBeaver(bytes, plan);
        break;
    case ThirdPartyClientKind::DataGrip:
        parseDataGrip(bytes, plan);
        break;
    case ThirdPartyClientKind::TablePlus:
        parseTablePlus(bytes, plan);
        break;
    case ThirdPartyClientKind::AnotherRedisDesktop:
        parseAnotherRedisDesktop(bytes, plan);
        break;
    case ThirdPartyClientKind::Auto:
        plan.warnings << QStringLiteral("无法自动识别此配置文件格式，请手动选择客户端类型");
        return plan;
    }

    for (auto &item : plan.items) {
        for (const auto &conn : existing.connections) {
            if (conn.name.compare(item.profile.name, Qt::CaseInsensitive) == 0) {
                item.duplicateOfId = conn.id;
                appendWarning(item.warning, quesail::trText(QStringLiteral("与已有连接「%1」同名")).arg(conn.name));
                break;
            }
        }
        if (item.duplicateOfId.isEmpty()) {
            for (const auto &conn : existing.connections) {
                if (sameEndpoint(conn, item.profile)) {
                    item.duplicateOfId = conn.id;
                    appendWarning(item.warning, quesail::trText(QStringLiteral("与已有连接「%1」目标地址相同")).arg(conn.name));
                    break;
                }
            }
        }
    }

    if (plan.items.isEmpty() && plan.warnings.isEmpty())
        plan.warnings << QStringLiteral("未在配置中找到可导入的连接条目");

    return plan;
}

WorkspaceProfiles applyThirdPartyImport(WorkspaceProfiles current,
                                          const ThirdPartyImportPlan &plan,
                                          ImportConflictPolicy policy) {
    QHash<QString, QString> groupByName;
    for (const auto &group : std::as_const(current.groups)) {
        const auto key = group.name.trimmed().toCaseFolded();
        if (!key.isEmpty() && !groupByName.contains(key))
            groupByName.insert(key, group.id);
    }

    const auto ensureGroupId = [&](const QString &groupName) -> QString {
        const auto trimmed = groupName.trimmed();
        if (trimmed.isEmpty())
            return {};
        const auto key = trimmed.toCaseFolded();
        const auto existing = groupByName.constFind(key);
        if (existing != groupByName.cend())
            return *existing;
        const auto id = QUuid::createUuid().toString(QUuid::Id128);
        current.groups.push_back({id, trimmed});
        groupByName.insert(key, id);
        return id;
    };

    QSet<QString> usedNames;
    QSet<QString> usedIds;
    for (const auto &conn : std::as_const(current.connections)) {
        usedNames.insert(conn.name.toCaseFolded());
        usedIds.insert(conn.id);
    }

    for (const auto &item : plan.items) {
        if (!item.selected)
            continue;

        ConnectionProfile profile = item.profile;
        sanitizeImportedCredentials(profile);

        bool nameCollision = false;
        const int conflictIdx = findConflictIndex(current.connections, item, nameCollision);

        if (conflictIdx >= 0) {
            if (policy == ImportConflictPolicy::Skip)
                continue;

            if (policy == ImportConflictPolicy::Overwrite) {
                profile.id = current.connections.at(conflictIdx).id;
                const auto resolvedGroup = ensureGroupId(item.groupName);
                profile.groupId =
                    resolvedGroup.isEmpty() ? current.connections.at(conflictIdx).groupId : resolvedGroup;
                const auto oldNameKey = current.connections.at(conflictIdx).name.toCaseFolded();
                usedNames.remove(oldNameKey);
                current.connections[conflictIdx] = profile;
                usedNames.insert(profile.name.toCaseFolded());
                continue;
            }

            // ImportConflictPolicy::Rename
            const auto baseName = profile.name.trimmed().isEmpty() ? QStringLiteral("连接") : profile.name.trimmed();
            QString candidate = quesail::trText(QStringLiteral("%1 (导入)")).arg(baseName);
            int suffix = 2;
            while (usedNames.contains(candidate.toCaseFolded())) {
                candidate = quesail::trText(QStringLiteral("%1 (导入 %2)")).arg(baseName).arg(suffix++);
            }
            profile.name = candidate;
        }

        if (profile.id.isEmpty() || usedIds.contains(profile.id))
            profile.id = QUuid::createUuid().toString(QUuid::Id128);
        profile.groupId = ensureGroupId(item.groupName);
        usedNames.insert(profile.name.toCaseFolded());
        usedIds.insert(profile.id);
        current.connections.push_back(std::move(profile));
    }

    return current;
}

namespace {

DatabaseKind mapSqlarkDriverKind(const QString &rawType) {
    const QString t = rawType.trimmed().toLower();
    if (t == QLatin1String("mysql") || t == QLatin1String("mariadb"))
        return DatabaseKind::MySQL;
    if (t == QLatin1String("postgresql") || t == QLatin1String("postgres") || t == QLatin1String("pg"))
        return DatabaseKind::PostgreSQL;
    if (t == QLatin1String("oracle"))
        return DatabaseKind::Oracle;
    if (t == QLatin1String("dm") || t == QLatin1String("dameng"))
        return DatabaseKind::Dameng;
    if (t == QLatin1String("kingbase") || t == QLatin1String("kingbasees"))
        return DatabaseKind::Kingbase;
    if (t == QLatin1String("oceanbase"))
        return DatabaseKind::OceanBase;
    if (t == QLatin1String("sqlserver") || t == QLatin1String("mssql"))
        return DatabaseKind::SQLServer;
    if (t == QLatin1String("sqlite"))
        return DatabaseKind::SQLite;
    if (t == QLatin1String("redis"))
        return DatabaseKind::Redis;
    return DatabaseKind::MySQL;
}

int defaultPortForSqlarkKind(DatabaseKind kind) {
    static constexpr struct { DatabaseKind kind; int port; } kSqlarkPorts[] = {
        {DatabaseKind::PostgreSQL, 5432}, {DatabaseKind::Kingbase, 5432},
        {DatabaseKind::Oracle, 1521}, {DatabaseKind::Dameng, 5236},
        {DatabaseKind::OceanBase, 2881}, {DatabaseKind::SQLServer, 1433},
        {DatabaseKind::Redis, 6379}, {DatabaseKind::SQLite, 0},
    };
    for (const auto &entry : kSqlarkPorts) {
        if (entry.kind == kind)
            return entry.port;
    }
    return 3306;
}

} // namespace

QVector<ThirdPartyImportItem> parseSqlarkConnectionsJson(const QByteArray &jsonBytes,
                                                         QStringList *warnings) {
    QVector<ThirdPartyImportItem> items;
    if (jsonBytes.trimmed().isEmpty()) {
        if (warnings) warnings->append(QStringLiteral("SQLark JSON payload is empty."));
        return items;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError) {
        if (warnings) warnings->append(QStringLiteral("Invalid SQLark JSON: %1").arg(err.errorString()));
        return items;
    }

    QJsonArray array;
    if (doc.isArray()) {
        array = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        for (const QString &key : {QStringLiteral("connections"), QStringLiteral("dataSources"), QStringLiteral("list")}) {
            if (root.value(key).isArray()) {
                array = root.value(key).toArray();
                break;
            }
        }
    }
    if (array.isEmpty()) {
        if (warnings) warnings->append(QStringLiteral("No connections array found in SQLark JSON."));
        return items;
    }

    for (const QJsonValue &val : array) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        auto pickStr = [&obj](std::initializer_list<const char *> keys) {
            for (const char *k : keys) {
                const QString v = obj.value(QLatin1String(k)).toString().trimmed();
                if (!v.isEmpty())
                    return v;
            }
            return QString();
        };

        const QString typeStr = pickStr({"type", "dbType", "driver"});
        const DatabaseKind kind = mapSqlarkDriverKind(typeStr);

        ConnectionProfile p;
        p.driver = kind;
        p.name = pickStr({"name", "connName", "title"});
        p.host = pickStr({"host", "ip", "server"});
        if (p.host.isEmpty() && kind != DatabaseKind::SQLite)
            p.host = QStringLiteral("localhost");
        const int parsedPort = obj.value(QStringLiteral("port")).toInt(0);
        p.port = parsedPort > 0 ? parsedPort : defaultPortForSqlarkKind(kind);
        p.database = pickStr({"database", "dbName", "serviceName", "schema", "filePath"});
        p.user = pickStr({"user", "username"});
        p.password.clear();
        p.savePassword = false;
        p.credentialSource = CredentialSource::Prompt;

        if (kind == DatabaseKind::SQLite && p.database.isEmpty()) {
            if (warnings) warnings->append(QStringLiteral("Skipped SQLark SQLite entry missing file/database path."));
            continue;
        }
        if (p.name.isEmpty())
            p.name = (kind == DatabaseKind::SQLite) ? QFileInfo(p.database).fileName() : QStringLiteral("%1@%2").arg(p.database, p.host);

        ThirdPartyImportItem item;
        item.profile = std::move(p);
        item.groupName = pickStr({"group", "folderName", "groupName"});
        item.sourceFormat = QStringLiteral("SQLark");
        if (!pickStr({"password", "pwd"}).isEmpty()) {
            item.warning = QStringLiteral("Imported passwords are excluded for security; re-enter credentials in connection settings.");
            if (warnings) warnings->append(QStringLiteral("%1: %2").arg(item.profile.name, item.warning));
        }
        items.push_back(std::move(item));
    }
    return items;
}

void normalizeImportedConnectionForSecretStorage(ConnectionProfile &profile,
                                                 bool wantsSavedPassword) {
    if (profile.id.trimmed().isEmpty())
        profile.id = QUuid::createUuid().toString(QUuid::Id128);

    if (profile.driver == DatabaseKind::SQLite || profile.driver == DatabaseKind::DuckDb) {
        profile.password.clear();
        profile.savePassword = false;
        profile.credentialSource = CredentialSource::Passwordless;
        return;
    }

    if (wantsSavedPassword) {
        profile.savePassword = true;
        if (profile.credentialSource == CredentialSource::Prompt ||
            profile.credentialSource == CredentialSource::LocalDocker) {
            profile.credentialSource = CredentialSource::SystemStore;
        }
    } else {
        profile.password.clear();
        profile.savePassword = false;
        if (profile.credentialSource == CredentialSource::SystemStore ||
            profile.credentialSource == CredentialSource::LocalEncrypted) {
            profile.credentialSource = CredentialSource::Prompt;
        }
    }
}

DatabaseKind resolveDbeaverImportedDatabaseKind(const QString& driverId, const QString& jdbcUrl) {
    const QString drv = driverId.trimmed().toLower();
    const QString url = jdbcUrl.trimmed().toLower();
    if (url.startsWith(QLatin1String("jdbc:db2:")) || drv.contains(QLatin1String("db2")) ||
        drv.contains(QLatin1String("ibm_db")) || drv == QLatin1String("ibm"))
        return DatabaseKind::Db2;
    if (url.startsWith(QLatin1String("jdbc:snowflake:")) || drv.contains(QLatin1String("snowflake")))
        return DatabaseKind::Snowflake;
    if (url.startsWith(QLatin1String("jdbc:bigquery:")) || drv.contains(QLatin1String("bigquery")))
        return DatabaseKind::BigQuery;
    if (url.startsWith(QLatin1String("jdbc:redshift:")) || drv.contains(QLatin1String("redshift")))
        return DatabaseKind::Redshift;
    if (url.startsWith(QLatin1String("jdbc:databricks:")) || drv.contains(QLatin1String("databricks")))
        return DatabaseKind::DatabricksSql;
    if (url.startsWith(QLatin1String("jdbc:postgresql:")) || drv.contains(QLatin1String("postgres")))
        return DatabaseKind::PostgreSQL;
    if (url.startsWith(QLatin1String("jdbc:mariadb:")) || drv.contains(QLatin1String("mariadb")))
        return DatabaseKind::MariaDB;
    if (url.startsWith(QLatin1String("jdbc:mysql:")) || drv.contains(QLatin1String("mysql")))
        return DatabaseKind::MySQL;
    if (url.startsWith(QLatin1String("jdbc:sqlserver:")) || drv.contains(QLatin1String("sqlserver")) ||
        drv.contains(QLatin1String("mssql")))
        return DatabaseKind::SQLServer;
    if (url.startsWith(QLatin1String("jdbc:oracle:")) || drv.contains(QLatin1String("oracle")))
        return DatabaseKind::Oracle;
    if (url.startsWith(QLatin1String("jdbc:clickhouse:")) || drv.contains(QLatin1String("clickhouse")))
        return DatabaseKind::ClickHouse;
    return DatabaseKind::PostgreSQL;
}

QVector<ThirdPartyImportItem> parseIdeaNonStandardDataSourcesXml(const QByteArray& xmlBytes,
                                                                 QStringList* warnings) {
    QVector<ThirdPartyImportItem> items;
    if (xmlBytes.trimmed().isEmpty())
        return items;

    QXmlStreamReader xml(xmlBytes);
    bool insideDataSource = false;
    QString currentName;
    QString currentDriver;
    QString currentUrl;
    QString currentUser;

    auto flushEntry = [&]() {
        if (!insideDataSource || currentUrl.isEmpty()) {
            insideDataSource = false;
            return;
        }
        const QString lowerUrl = currentUrl.toLower();
        const bool isNonStandard =
            lowerUrl.startsWith(QLatin1String("jdbc:snowflake:")) ||
            lowerUrl.startsWith(QLatin1String("jdbc:bigquery:")) ||
            lowerUrl.startsWith(QLatin1String("jdbc:redshift:")) ||
            lowerUrl.startsWith(QLatin1String("jdbc:databricks:"));
        if (!isNonStandard) {
            insideDataSource = false;
            return;
        }

        ThirdPartyImportItem item;
        item.sourceFormat = QStringLiteral("idea-datasource");
        item.profile.name = currentName.isEmpty() ? QStringLiteral("Imported IDEA Connection") : currentName;
        item.profile.driver = resolveDbeaverImportedDatabaseKind(currentDriver, currentUrl);
        item.profile.user = currentUser;
        item.profile.password.clear();
        item.profile.savePassword = false;
        item.profile.credentialSource = CredentialSource::Prompt;

        const QString stripped = currentUrl.mid(5); // strip "jdbc:"
        const QUrl parsed = QUrl::fromUserInput(stripped);
        if (parsed.isValid()) {
            item.profile.host = parsed.host();
            if (parsed.port() > 0)
                item.profile.port = parsed.port();
            QString dbPath = parsed.path();
            if (dbPath.startsWith(QLatin1Char('/')))
                dbPath.remove(0, 1);
            if (!dbPath.isEmpty())
                item.profile.database = dbPath;
            const QUrlQuery q(parsed);
            if (item.profile.database.isEmpty() && q.hasQueryItem(QStringLiteral("db")))
                item.profile.database = q.queryItemValue(QStringLiteral("db"));
            if (item.profile.database.isEmpty() && q.hasQueryItem(QStringLiteral("ProjectId")))
                item.profile.database = q.queryItemValue(QStringLiteral("ProjectId"));
        }
        if (item.profile.host.isEmpty()) {
            static const QRegularExpression hostRe(QStringLiteral("jdbc:[a-z]+://([^:/;?&]+)"));
            const auto hm = hostRe.match(currentUrl);
            if (hm.hasMatch())
                item.profile.host = hm.captured(1);
        }
        if (item.profile.host.isEmpty() && warnings) {
            warnings->append(quesail::trText(QStringLiteral("连接 \"%1\" 缺少有效主机地址。")).arg(item.profile.name));
        }
        items.append(item);
        insideDataSource = false;
    };

    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::DTD) {
            if (warnings)
                warnings->append(QStringLiteral("已拒绝包含 XML DTD 声明的导入内容。"));
            return {};
        }
        if (token == QXmlStreamReader::StartElement) {
            if (xml.name() == QLatin1String("data-source")) {
                flushEntry();
                insideDataSource = true;
                currentName = xml.attributes().value(QLatin1String("name")).toString().trimmed();
                currentDriver.clear();
                currentUrl.clear();
                currentUser.clear();
            } else if (insideDataSource) {
                if (xml.name() == QLatin1String("jdbc-driver"))
                    currentDriver = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
                else if (xml.name() == QLatin1String("jdbc-url"))
                    currentUrl = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
                else if (xml.name() == QLatin1String("user-name"))
                    currentUser = xml.readElementText(QXmlStreamReader::SkipChildElements).trimmed();
            }
        } else if (token == QXmlStreamReader::EndElement && xml.name() == QLatin1String("data-source")) {
            flushEntry();
        }
    }
    flushEntry();
    return items;
}

QString remapImportedCrossPlatformPath(const QString& rawPath,
                                       const QString& targetHomeDir,
                                       bool targetIsUnix) {
    QString path = rawPath.trimmed();
    if (path.isEmpty() || path.contains(QChar::Null))
        return {};
    QString home = targetHomeDir.trimmed();
    if (home.endsWith(QLatin1Char('/')) || home.endsWith(QLatin1Char('\\')))
        home.chop(1);

    QString normalized = path;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));

    if (!home.isEmpty()) {
        static const QRegularExpression winUserRe(
            QStringLiteral("^(?:[A-Za-z]:/Users/[^/]+|%USERPROFILE%)(/.*)?$"),
            QRegularExpression::CaseInsensitiveOption);
        const auto wm = winUserRe.match(normalized);
        if (wm.hasMatch()) {
            normalized = home + wm.captured(1);
        } else if (normalized == QLatin1String("~") || normalized.startsWith(QLatin1String("~/"))) {
            normalized = home + normalized.mid(1);
        } else if (normalized.startsWith(QLatin1String("$HOME/"))) {
            normalized = home + normalized.mid(5);
        }
    }

    if (targetIsUnix) {
        normalized = QDir::cleanPath(normalized);
        return normalized;
    }
    normalized.replace(QLatin1Char('/'), QLatin1Char('\\'));
    return normalized;
}

QByteArray normalizeNavicatConnectionFileContent(const QByteArray& rawBytes) {
    if (rawBytes.isEmpty())
        return {};
    QString text;
    if (rawBytes.startsWith("\xFF\xFE") || rawBytes.startsWith("\xFE\xFF")) {
        const bool bigEndian = rawBytes.startsWith("\xFE\xFF");
        const QByteArray payload = rawBytes.mid(2);
        QString decoded;
        decoded.reserve(payload.size() / 2);
        for (int i = 0; i + 1 < payload.size(); i += 2) {
            const uchar hi = static_cast<uchar>(bigEndian ? payload.at(i) : payload.at(i + 1));
            const uchar lo = static_cast<uchar>(bigEndian ? payload.at(i + 1) : payload.at(i));
            decoded.append(QChar((static_cast<ushort>(hi) << 8) | static_cast<ushort>(lo)));
        }
        text = decoded;
    } else if (rawBytes.startsWith("\xEF\xBB\xBF")) {
        text = QString::fromUtf8(rawBytes.mid(3));
    } else {
        text = QString::fromUtf8(rawBytes);
    }
    const int xmlIdx = text.indexOf(QLatin1String("<?xml"), 0, Qt::CaseInsensitive);
    const int connIdx = text.indexOf(QLatin1String("<Connections"), 0, Qt::CaseInsensitive);
    int start = -1;
    if (xmlIdx >= 0 && connIdx >= 0)
        start = qMin(xmlIdx, connIdx);
    else
        start = qMax(xmlIdx, connIdx);
    if (start > 0)
        text = text.mid(start);
    else
        text = text.trimmed();
    return text.toUtf8();
}

} // namespace quesail
