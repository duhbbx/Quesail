// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_endpoints.hpp"
#include "quesail/connection_uri_format.hpp"
#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/secret_store.hpp"
#include <QHostAddress>
#include <QRegularExpression>
#include <QUrl>

namespace quesail {
namespace {

QString urlEncode(const QString &value) {
    return QString::fromUtf8(QUrl::toPercentEncoding(value));
}

QString formatHost(QString host) {
    host = host.trimmed();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')))
        return host;
    if (QHostAddress(host).protocol() == QAbstractSocket::IPv6Protocol ||
        host.count(QLatin1Char(':')) > 1) {
        return QLatin1Char('[') + host + QLatin1Char(']');
    }
    return host;
}

QString formatSingleHostPort(const QString &rawToken, int defaultPort) {
    const QString token = rawToken.trimmed();
    if (token.isEmpty())
        return {};
    if (token.startsWith(QLatin1Char('['))) {
        const int closeIdx = token.indexOf(QLatin1Char(']'));
        if (closeIdx > 1) {
            if (closeIdx + 1 < int(token.size()) && token.at(closeIdx + 1) == QLatin1Char(':'))
                return token;
            if (closeIdx + 1 == int(token.size()))
                return defaultPort > 0 ? (token + QLatin1Char(':') + QString::number(defaultPort)) : token;
        }
        return token;
    }
    if (QHostAddress(token).protocol() == QAbstractSocket::IPv6Protocol ||
        token.count(QLatin1Char(':')) > 1) {
        const QString bracketed = QLatin1Char('[') + token + QLatin1Char(']');
        return defaultPort > 0 ? (bracketed + QLatin1Char(':') + QString::number(defaultPort)) : bracketed;
    }
    const int colonIdx = token.indexOf(QLatin1Char(':'));
    if (colonIdx > 0) {
        const QString hostPart = token.left(colonIdx).trimmed();
        const QString portPart = token.mid(colonIdx + 1).trimmed();
        bool ok = false;
        const int parsedPort = portPart.toInt(&ok);
        if (!hostPart.isEmpty() && ok && parsedPort >= 1 && parsedPort <= 65535)
            return hostPart + QLatin1Char(':') + QString::number(parsedPort);
    }
    return defaultPort > 0 ? (token + QLatin1Char(':') + QString::number(defaultPort)) : token;
}

bool isFileOnlyProfile(const ConnectionProfile &p) {
    if (p.http.enabled)
        return false;
    if (p.driver == DatabaseKind::SQLite || p.driver == DatabaseKind::DuckDb || p.driver == DatabaseKind::Access)
        return true;
    if (p.driver == DatabaseKind::H2 || p.driver == DatabaseKind::H2Legacy)
        return p.h2File;
    if (p.driver == DatabaseKind::Firebird)
        return p.firebirdEmbedded;
    return false;
}

QString extractAuthorityHostPortFromUrl(const QString &rawUrl) {
    QString trimmed = rawUrl.trimmed();
    if (trimmed.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive))
        trimmed = trimmed.mid(5);
    const int schemeSep = trimmed.indexOf(QStringLiteral("://"));
    if (schemeSep < 0)
        return {};
    const QString rest = trimmed.mid(schemeSep + 3);
    int authorityEnd = rest.size();
    for (int i = 0; i < rest.size(); ++i) {
        const QChar ch = rest.at(i);
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char(';')) {
            authorityEnd = i;
            break;
        }
    }
    QString authority = rest.left(authorityEnd);
    const int atPos = authority.lastIndexOf(QLatin1Char('@'));
    if (atPos >= 0)
        authority = authority.mid(atPos + 1);
    return authority.trimmed();
}

QString buildAuthPrefix(const QString &user, const QString &password,
                        bool includePassword, bool allowPasswordOnly = false) {
    if (!user.isEmpty()) {
        QString out = urlEncode(user);
        if (includePassword && !password.isEmpty())
            out += QLatin1Char(':') + urlEncode(password);
        return out + QLatin1Char('@');
    }
    if (allowPasswordOnly && includePassword && !password.isEmpty())
        return QLatin1Char(':') + urlEncode(password) + QLatin1Char('@');
    return {};
}

QString injectCredentialsIntoUrl(const QString &rawUrl, const QString &user,
                                 const QString &password, bool includePassword,
                                 bool allowPasswordOnly = false) {
    const QString auth = buildAuthPrefix(user, password, includePassword, allowPasswordOnly);
    if (auth.isEmpty())
        return rawUrl;
    const int schemeSep = rawUrl.indexOf(QStringLiteral("://"));
    if (schemeSep < 0)
        return rawUrl;
    const QString prefix = rawUrl.left(schemeSep + 3);
    QString rest = rawUrl.mid(schemeSep + 3);
    int authorityEnd = rest.size();
    for (int i = 0; i < rest.size(); ++i) {
        const QChar ch = rest.at(i);
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') || ch == QLatin1Char(';')) {
            authorityEnd = i;
            break;
        }
    }
    const QString authority = rest.left(authorityEnd);
    const QString tail = rest.mid(authorityEnd);
    const int atPos = authority.lastIndexOf(QLatin1Char('@'));
    const QString hostPort = atPos >= 0 ? authority.mid(atPos + 1) : authority;
    return prefix + auth + hostPort + tail;
}

QString appendQueryCredentials(QString url, const QString &user,
                               const QString &password, bool includeCredentials) {
    if (!includeCredentials)
        return url;
    const QRegularExpression hasUser(QStringLiteral("([?&;])user="),
                                     QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression hasPassword(QStringLiteral("([?&;])password="),
                                         QRegularExpression::CaseInsensitiveOption);
    QStringList parts;
    if (!user.isEmpty() && !hasUser.match(url).hasMatch())
        parts << (QStringLiteral("user=") + urlEncode(user));
    if (!password.isEmpty() && !hasPassword.match(url).hasMatch())
        parts << (QStringLiteral("password=") + urlEncode(password));
    if (parts.isEmpty())
        return url;
    const QLatin1Char sep = url.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?');
    return url + sep + parts.join(QLatin1Char('&'));
}

QString appendSemicolonCredentials(QString url, const QString &user,
                                   const QString &password, bool includeCredentials,
                                   bool db2Style = false) {
    if (!includeCredentials)
        return url;
    const QRegularExpression hasUser(QStringLiteral("([:;])user="),
                                     QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression hasPassword(QStringLiteral("([:;])password="),
                                         QRegularExpression::CaseInsensitiveOption);
    QStringList parts;
    if (!user.isEmpty() && !hasUser.match(url).hasMatch())
        parts << (QStringLiteral("user=") + user);
    if (!password.isEmpty() && !hasPassword.match(url).hasMatch())
        parts << (QStringLiteral("password=") + password);
    if (parts.isEmpty())
        return url;
    const QLatin1Char sep = db2Style && !url.contains(QLatin1Char(':'))
        ? QLatin1Char(':')
        : QLatin1Char(';');
    QString result = url;
    if (result.endsWith(QLatin1Char(';')))
        result.chop(1);
    if (db2Style && !result.mid(11).contains(QLatin1Char(':')))
        return result + QLatin1Char(':') + parts.join(QLatin1Char(';')) + QLatin1Char(';');
    return result + sep + parts.join(QLatin1Char(';')) + (db2Style ? QStringLiteral(";") : QString{});
}

QString normalizedFilePath(const QString &path, bool allowMemory) {
    const QString trimmed = path.trimmed();
    if (allowMemory && (trimmed.isEmpty() || trimmed == QLatin1String(":memory:")))
        return QStringLiteral(":memory:");
    return trimmed;
}

QString hostPortOrDefault(const ConnectionProfile &p) {
    const QString trimmed = p.host.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (trimmed.contains(QLatin1Char(','))) {
        const QStringList rawNodes = trimmed.split(QLatin1Char(','), Qt::KeepEmptyParts);
        QStringList nodes;
        nodes.reserve(int(rawNodes.size()));
        for (const QString &node : rawNodes) {
            const QString formatted = formatSingleHostPort(node, p.port);
            if (!formatted.isEmpty())
                nodes << formatted;
        }
        return nodes.join(QLatin1Char(','));
    }
    return formatSingleHostPort(trimmed, p.port);
}

QString databaseSuffix(const QString &db) {
    const QString trimmed = db.trimmed();
    if (trimmed.isEmpty())
        return {};
    return trimmed.startsWith(QLatin1Char('/')) ? trimmed : (QLatin1Char('/') + trimmed);
}

QString standardSchemeUrl(const QString &scheme, const ConnectionProfile &p,
                          bool includePassword, bool includeDb = true,
                          bool allowPasswordOnly = false) {
    const QString hostPort = hostPortOrDefault(p);
    if (hostPort.isEmpty())
        return {};
    QString url = scheme + QStringLiteral("://")
        + buildAuthPrefix(p.user, p.password, includePassword, allowPasswordOnly)
        + hostPort;
    if (includeDb)
        url += databaseSuffix(p.database);
    return url;
}

QString normalizedJdbcCustomUrl(const ConnectionProfile &p) {
    const QString raw = p.jdbcConnectionUrl.trimmed();
    if (raw.isEmpty())
        return {};
    return raw.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive)
        ? raw
        : (QStringLiteral("jdbc:") + raw);
}

QString appendQueryParam(QString url, const QString &key, const QString &value, bool encodeValue = true) {
    if (url.isEmpty() || key.isEmpty() || value.isEmpty())
        return url;
    const QLatin1Char sep = url.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?');
    return url + sep + key + QLatin1Char('=') + (encodeValue ? urlEncode(value) : value);
}

bool usesDatabasePathAsSchema(DatabaseKind k) {
    return k == DatabaseKind::Hive || k == DatabaseKind::SparkSql ||
           k == DatabaseKind::Kyuubi || k == DatabaseKind::Impala ||
           k == DatabaseKind::DatabricksSql || usesTranswarpWarehouse(k);
}

ConnectionProfile applyCopyScope(const ConnectionProfile &profile,
                                 const ConnectionCopyScope &scope,
                                 QString *effectiveSchemaOut) {
    ConnectionProfile scoped = profile;
    const QString schema = scope.schema.trimmed();
    if (effectiveSchemaOut)
        *effectiveSchemaOut = schema;
    if (isFileOnlyProfile(profile))
        return scoped;
    const QString scopedDb = scope.database.trimmed();
    if (usesDatabasePathAsSchema(profile.driver) && !schema.isEmpty()) {
        scoped.database = schema;
    } else if (!scopedDb.isEmpty()) {
        if (profile.driver == DatabaseKind::BigQuery && !schema.isEmpty() && !scopedDb.contains(QLatin1Char('.')))
            scoped.database = scopedDb + QLatin1Char('.') + schema;
        else
            scoped.database = scopedDb;
    } else if (profile.driver == DatabaseKind::BigQuery && !schema.isEmpty()) {
        const QString project = profile.database.trimmed().section(QLatin1Char('.'), 0, 0);
        if (!project.isEmpty())
            scoped.database = project + QLatin1Char('.') + schema;
    }
    return scoped;
}

bool isPostgresFamilyUrl(DatabaseKind k) {
    return k == DatabaseKind::PostgreSQL || k == DatabaseKind::CustomPostgres ||
           k == DatabaseKind::PolarDbPostgres || k == DatabaseKind::CockroachDb ||
           k == DatabaseKind::YugabyteDb || k == DatabaseKind::TimescaleDb ||
           k == DatabaseKind::RisingWave || k == DatabaseKind::Materialize ||
           k == DatabaseKind::Doltgres || k == DatabaseKind::IvorySql ||
           k == DatabaseKind::Hologres || k == DatabaseKind::Cloudberry ||
           k == DatabaseKind::OpenTenBase || k == DatabaseKind::GBase8c ||
           k == DatabaseKind::HighGo || k == DatabaseKind::Vastbase ||
           k == DatabaseKind::QuestDb;
}

} // namespace

ConnectionCopyScope connectionCopyScopeForNode(const ConnectionProfile &profile, const CatalogNode &node) {
    if (node.kind == QLatin1String("connection"))
        return {};
    if (node.kind == QLatin1String("database") || node.kind == QLatin1String("redisDatabase")) {
        QString db = node.database.trimmed().isEmpty() ? node.name.trimmed() : node.database.trimmed();
        if (isRedisFamily(profile.driver)) {
            const QRegularExpression rx(QStringLiteral("^db(\\d+)$"),
                                        QRegularExpression::CaseInsensitiveOption);
            const auto match = rx.match(db);
            if (match.hasMatch())
                db = match.captured(1);
        }
        return {db, {}};
    }
    if (node.kind == QLatin1String("schema")) {
        const QString sch = node.schema.trimmed().isEmpty() ? node.name.trimmed() : node.schema.trimmed();
        return {node.database.trimmed(), sch};
    }
    return {};
}

bool connectionSupportsJdbcUrl(const ConnectionProfile &profile) {
    if (!profile.jdbcConnectionUrl.trimmed().isEmpty())
        return true;
    const DatabaseKind k = profile.driver;
    if (k == DatabaseKind::Unknown || k == DatabaseKind::Ssh ||
        isObjectStorage(k) || isCommProtocol(k) || isInfraService(k) ||
        isRedisFamily(k) || isMongoFamily(k) || isCqlFamily(k) ||
        isEtcd(k) || isSearchService(k) || isHttpMessageBrowser(k))
        return false;
    switch (k) {
    case DatabaseKind::RabbitMq:
    case DatabaseKind::Kafka:
    case DatabaseKind::RocketMq:
    case DatabaseKind::Pulsar:
    case DatabaseKind::ZooKeeper:
    case DatabaseKind::Consul:
    case DatabaseKind::Nacos:
    case DatabaseKind::Apollo:
    case DatabaseKind::Mqtt:
    case DatabaseKind::Nats:
    case DatabaseKind::Solr:
    case DatabaseKind::Milvus:
    case DatabaseKind::Qdrant:
    case DatabaseKind::Weaviate:
    case DatabaseKind::ChromaDb:
    case DatabaseKind::CouchDb:
    case DatabaseKind::Meilisearch:
    case DatabaseKind::Couchbase:
    case DatabaseKind::Firestore:
    case DatabaseKind::CosmosDb:
    case DatabaseKind::RavenDb:
    case DatabaseKind::DynamoDb:
    case DatabaseKind::InfluxDb:
    case DatabaseKind::InfluxDb3:
    case DatabaseKind::VictoriaMetrics:
    case DatabaseKind::NebulaGraph:
    case DatabaseKind::HBase:
    case DatabaseKind::Turso:
    case DatabaseKind::CloudflareD1:
    case DatabaseKind::Rqlite:
    case DatabaseKind::Salesforce:
        return false;
    default:
        return true;
    }
}

QString formatConnectionHostPort(const ConnectionProfile &profile) {
    if (profile.driver == DatabaseKind::SerialPort)
        return profile.host.trimmed();
    if (isFileOnlyProfile(profile))
        return {};
    const QString trimmedHost = profile.host.trimmed();
    if (trimmedHost.isEmpty() && !profile.jdbcConnectionUrl.trimmed().isEmpty())
        return extractAuthorityHostPortFromUrl(profile.jdbcConnectionUrl);
    return hostPortOrDefault(profile);
}

QString formatConnectionUrl(const ConnectionProfile &rawProfile, bool includePassword,
                            const ConnectionCopyScope &scope) {
    QString effectiveSchema;
    const ConnectionProfile profile = applyCopyScope(rawProfile, scope, &effectiveSchema);
    const DatabaseKind k = profile.driver;
    const QString db = profile.database.trimmed();

    // File / embedded databases
    if (k == DatabaseKind::SQLite)
        return QStringLiteral("sqlite:///") + normalizedFilePath(db, true);
    if (k == DatabaseKind::DuckDb)
        return QStringLiteral("duckdb:///") + normalizedFilePath(db, true);
    if (k == DatabaseKind::Access)
        return db.isEmpty() ? QString{} : (QStringLiteral("access:///") + db);
    if ((k == DatabaseKind::H2 || k == DatabaseKind::H2Legacy) && profile.h2File)
        return db.isEmpty() ? QString{} : (QStringLiteral("h2:file:") + db);
    if (k == DatabaseKind::Firebird && profile.firebirdEmbedded)
        return db.isEmpty() ? QString{} : (QStringLiteral("firebird:///") + db);

    // Comm / Infra
    if (k == DatabaseKind::SerialPort) {
        const QString dev = profile.host.trimmed();
        return dev.isEmpty() ? QString{} : (QStringLiteral("serial://") + dev);
    }
    if (k == DatabaseKind::Telnet)
        return standardSchemeUrl(QStringLiteral("telnet"), profile, false, false);
    if (k == DatabaseKind::TcpSocket)
        return standardSchemeUrl(QStringLiteral("tcp"), profile, false, false);
    if (k == DatabaseKind::Ssh)
        return standardSchemeUrl(QStringLiteral("ssh"), profile, includePassword, false);
    if (k == DatabaseKind::Ldap)
        return standardSchemeUrl(profile.tls ? QStringLiteral("ldaps") : QStringLiteral("ldap"),
                                 profile, includePassword, false);

    // Object storage & WebDAV
    if (isObjectStorage(k)) {
        const QString trimmedHost = profile.host.trimmed();
        QString url;
        if (trimmedHost.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
            trimmedHost.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
            url = injectCredentialsIntoUrl(trimmedHost, profile.user, profile.password, includePassword);
        } else {
            const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
            url = standardSchemeUrl(scheme, profile, includePassword, false);
        }
        if (!url.isEmpty()) {
            const QString bucket = profile.objectStorage.bucket.trimmed();
            if (!bucket.isEmpty() && !url.endsWith(QLatin1Char('/') + bucket))
                url += (url.endsWith(QLatin1Char('/')) ? QString{} : QStringLiteral("/")) + bucket;
        }
        return url;
    }

    // Custom JDBC URL override on manual JDBC drivers
    if (!profile.jdbcConnectionUrl.trimmed().isEmpty() &&
        isManualJdbc(k) && profile.host.trimmed().isEmpty()) {
        QString stripped = profile.jdbcConnectionUrl.trimmed();
        if (stripped.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive))
            stripped = stripped.mid(5);
        return injectCredentialsIntoUrl(stripped, profile.user, profile.password, includePassword);
    }

    // Redis / Valkey / Aliyun Tair (supports password-only URI auth)
    if (k == DatabaseKind::Redis || k == DatabaseKind::AliyunTair)
        return standardSchemeUrl(profile.tls ? QStringLiteral("rediss") : QStringLiteral("redis"),
                                 profile, includePassword, true, true);
    if (k == DatabaseKind::Valkey)
        return standardSchemeUrl(profile.tls ? QStringLiteral("valkeys") : QStringLiteral("valkey"),
                                 profile, includePassword, true, true);

    // MongoDB / DocumentDB
    if (isMongoFamily(k)) {
        QString url = standardSchemeUrl(QStringLiteral("mongodb"), profile, includePassword, true);
        const QString authDb = profile.mongoAuthDatabase.trimmed();
        if (!url.isEmpty() && !authDb.isEmpty())
            url = appendQueryParam(url, QStringLiteral("authSource"), authDb);
        const auto mOpts = parseMongoClusterOptions(profile.advanced.extraOptions);
        if (!url.isEmpty() && !mOpts.replicaSet.isEmpty())
            url = appendQueryParam(url, QStringLiteral("replicaSet"), mOpts.replicaSet);
        if (!url.isEmpty() && !mOpts.readPreference.isEmpty())
            url = appendQueryParam(url, QStringLiteral("readPreference"), mOpts.readPreference);
        return url;
    }

    // Oracle family (use clean EZConnect form for connection URL; full descriptor in JDBC URL)
    if (usesOracleSql(k)) {
        const QString endpoint = hostPortOrDefault(profile) + databaseSuffix(db);
        const QString descriptor = endpoint.isEmpty() ? oracleConnectDescriptor(profile) : endpoint;
        if (descriptor.isEmpty())
            return {};
        QString url = QStringLiteral("oracle://")
            + buildAuthPrefix(profile.user, profile.password, includePassword)
            + descriptor;
        if (!effectiveSchema.isEmpty() && effectiveSchema.compare(profile.user, Qt::CaseInsensitive) != 0)
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }

    // SQL Server
    if (k == DatabaseKind::SQLServer) {
        QString url = standardSchemeUrl(QStringLiteral("sqlserver"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }

    // MySQL family & analytical MySQL
    if (k == DatabaseKind::MariaDB)
        return standardSchemeUrl(QStringLiteral("mariadb"), profile, includePassword, true);
    if (isMySqlFamily(k) || isAnalyticalMySql(k) ||
        k == DatabaseKind::SingleStore || k == DatabaseKind::ManticoreSearch)
        return standardSchemeUrl(QStringLiteral("mysql"), profile, includePassword, true);

    // PostgreSQL family
    if (isPostgresFamilyUrl(k)) {
        QString url = standardSchemeUrl(QStringLiteral("postgresql"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }

    // Dedicated database & service schemes
    if (k == DatabaseKind::Dameng) {
        ConnectionProfile dmProfile = profile;
        if (!effectiveSchema.isEmpty())
            dmProfile.database = effectiveSchema;
        return standardSchemeUrl(QStringLiteral("dm"), dmProfile, includePassword, true);
    }
    if (k == DatabaseKind::OpenGauss || k == DatabaseKind::MogDb) {
        QString url = standardSchemeUrl(QStringLiteral("opengauss"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }
    if (k == DatabaseKind::Kingbase) {
        QString url = standardSchemeUrl(QStringLiteral("kingbase8"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }
    if (k == DatabaseKind::GaussDb) {
        QString url = standardSchemeUrl(QStringLiteral("gaussdb"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }
    if (k == DatabaseKind::UxDb) {
        QString url = standardSchemeUrl(QStringLiteral("uxdb"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }
    if (k == DatabaseKind::Db2) {
        QString url = standardSchemeUrl(QStringLiteral("db2"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("currentSchema"), effectiveSchema);
        return url;
    }
    if (k == DatabaseKind::ClickHouse)
        return standardSchemeUrl(profile.tls ? QStringLiteral("clickhouses") : QStringLiteral("clickhouse"),
                                 profile, includePassword, true);
    if (k == DatabaseKind::Firebird)
        return standardSchemeUrl(QStringLiteral("firebird"), profile, includePassword, true);
    if (k == DatabaseKind::Trino) {
        QString url = standardSchemeUrl(QStringLiteral("trino"), profile, includePassword, true);
        if (!url.isEmpty() && !db.isEmpty() && !effectiveSchema.isEmpty())
            url += QLatin1Char('/') + effectiveSchema;
        return url;
    }
    if (k == DatabaseKind::PrestoSql) {
        QString url = standardSchemeUrl(QStringLiteral("presto"), profile, includePassword, true);
        if (!url.isEmpty() && !db.isEmpty() && !effectiveSchema.isEmpty())
            url += QLatin1Char('/') + effectiveSchema;
        return url;
    }
    if (k == DatabaseKind::Hive || k == DatabaseKind::SparkSql ||
        k == DatabaseKind::Kyuubi || usesTranswarpWarehouse(k))
        return standardSchemeUrl(QStringLiteral("hive2"), profile, includePassword, true);
    if (k == DatabaseKind::Impala)
        return standardSchemeUrl(QStringLiteral("impala"), profile, includePassword, true);
    if (isCqlFamily(k))
        return standardSchemeUrl(QStringLiteral("cassandra"), profile, includePassword, true);
    if (k == DatabaseKind::Neo4j)
        return standardSchemeUrl(profile.tls ? QStringLiteral("neo4j+s") : QStringLiteral("neo4j"),
                                 profile, includePassword, false);
    if (k == DatabaseKind::NebulaGraph)
        return standardSchemeUrl(QStringLiteral("nebula"), profile, includePassword, true);
    if (k == DatabaseKind::Kafka)
        return standardSchemeUrl(QStringLiteral("kafka"), profile, includePassword, false);
    if (k == DatabaseKind::RabbitMq)
        return standardSchemeUrl(profile.tls ? QStringLiteral("amqps") : QStringLiteral("amqp"),
                                 profile, includePassword, true);
    if (k == DatabaseKind::ZooKeeper)
        return standardSchemeUrl(QStringLiteral("zookeeper"), profile, includePassword, true);
    if (k == DatabaseKind::Snowflake) {
        QString url = standardSchemeUrl(QStringLiteral("snowflake"), profile, includePassword, true);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("schema"), effectiveSchema);
        return url;
    }
    if (k == DatabaseKind::BigQuery)
        return standardSchemeUrl(QStringLiteral("bigquery"), profile, includePassword, true);
    if (isSpanner(k))
        return standardSchemeUrl(QStringLiteral("spanner"), profile, includePassword, true);
    if (k == DatabaseKind::DatabricksSql)
        return standardSchemeUrl(QStringLiteral("databricks"), profile, includePassword, true);
    if (isHttpMetadataService(k) || isEtcd(k))
        return standardSchemeUrl(profile.tls ? QStringLiteral("https") : QStringLiteral("http"),
                                 profile, includePassword, true);

    return standardSchemeUrl(databaseKindKey(k), profile, includePassword, true);
}

QString formatConnectionJdbcUrl(const ConnectionProfile &rawProfile, bool includeCredentials,
                                const ConnectionCopyScope &scope) {
    QString effectiveSchema;
    const ConnectionProfile profile = applyCopyScope(rawProfile, scope, &effectiveSchema);
    if (!connectionSupportsJdbcUrl(profile))
        return {};
    const DatabaseKind k = profile.driver;
    const QString db = profile.database.trimmed();
    const QString hostPort = hostPortOrDefault(profile);

    // Explicit custom JDBC URL always wins.
    const QString customUrl = normalizedJdbcCustomUrl(profile);
    if (!customUrl.isEmpty()) {
        if (k == DatabaseKind::SQLServer ||
            customUrl.startsWith(QLatin1String("jdbc:sqlserver:"), Qt::CaseInsensitive))
            return appendSemicolonCredentials(customUrl, profile.user, profile.password, includeCredentials, false);
        if (k == DatabaseKind::Db2 ||
            customUrl.startsWith(QLatin1String("jdbc:db2:"), Qt::CaseInsensitive))
            return appendSemicolonCredentials(customUrl, profile.user, profile.password, includeCredentials, true);
        if (usesOracleSql(k) &&
            customUrl.startsWith(QLatin1String("jdbc:oracle:thin:@"), Qt::CaseInsensitive) &&
            includeCredentials && !profile.user.isEmpty()) {
            const QString creds = profile.user +
                (!profile.password.isEmpty() ? (QLatin1Char('/') + profile.password) : QString{});
            return QStringLiteral("jdbc:oracle:thin:") + creds + QLatin1Char('@') +
                   customUrl.mid(18);
        }
        return appendQueryCredentials(customUrl, profile.user, profile.password, includeCredentials);
    }

    // Oracle family
    if (usesOracleSql(k)) {
        const QString descriptor = oracleConnectDescriptor(profile);
        if (descriptor.isEmpty())
            return {};
        if (includeCredentials && !profile.user.isEmpty()) {
            const QString creds = profile.user +
                (!profile.password.isEmpty() ? (QLatin1Char('/') + profile.password) : QString{});
            return QStringLiteral("jdbc:oracle:thin:") + creds + QLatin1Char('@') + descriptor;
        }
        return QStringLiteral("jdbc:oracle:thin:@") + descriptor;
    }

    // SQL Server
    if (k == DatabaseKind::SQLServer) {
        if (hostPort.isEmpty())
            return {};
        QString url = QStringLiteral("jdbc:sqlserver://") + hostPort;
        if (!db.isEmpty())
            url += QStringLiteral(";databaseName=") + db;
        return appendSemicolonCredentials(url, profile.user, profile.password, includeCredentials, false);
    }

    // IBM Db2
    if (k == DatabaseKind::Db2) {
        if (hostPort.isEmpty())
            return {};
        QString url = QStringLiteral("jdbc:db2://") + hostPort + databaseSuffix(db);
        if (!effectiveSchema.isEmpty())
            url += QStringLiteral(":currentSchema=") + effectiveSchema + QLatin1Char(';');
        return appendSemicolonCredentials(url, profile.user, profile.password, includeCredentials, true);
    }

    // File / embedded databases
    if (k == DatabaseKind::SQLite)
        return QStringLiteral("jdbc:sqlite:") + normalizedFilePath(db, true);
    if (k == DatabaseKind::DuckDb)
        return QStringLiteral("jdbc:duckdb:") + normalizedFilePath(db, true);
    if (k == DatabaseKind::Access)
        return db.isEmpty() ? QString{} : (QStringLiteral("jdbc:ucanaccess://") + db);
    if (k == DatabaseKind::H2 || k == DatabaseKind::H2Legacy) {
        const QString base = profile.h2File
            ? (db.isEmpty() ? QString{} : (QStringLiteral("jdbc:h2:file:") + db))
            : (hostPort.isEmpty() ? QString{} : (QStringLiteral("jdbc:h2:tcp://") + hostPort + databaseSuffix(db)));
        return appendSemicolonCredentials(base, profile.user, profile.password, includeCredentials, false);
    }
    if (k == DatabaseKind::Firebird) {
        const QString base = profile.firebirdEmbedded
            ? (db.isEmpty() ? QString{} : (QStringLiteral("jdbc:firebirdsql:embedded:") + db))
            : (hostPort.isEmpty() ? QString{} : (QStringLiteral("jdbc:firebirdsql://") + hostPort + databaseSuffix(db)));
        return appendQueryCredentials(base, profile.user, profile.password, includeCredentials);
    }

    // Cloud / special JDBC protocols
    if (k == DatabaseKind::BigQuery) {
        const QString project = db.section(QLatin1Char('.'), 0, 0);
        if (project.isEmpty())
            return {};
        const QString dataset = !effectiveSchema.isEmpty()
            ? effectiveSchema
            : db.section(QLatin1Char('.'), 1, 1);
        QString url = QStringLiteral("jdbc:bigquery://https://www.googleapis.com/bigquery/v2:443;ProjectId=") + project;
        if (!dataset.isEmpty())
            url += QStringLiteral(";DefaultDataset=") + dataset;
        return url;
    }
    if (k == DatabaseKind::Snowflake) {
        const QString host = formatHost(profile.host);
        if (host.isEmpty())
            return {};
        QString url = QStringLiteral("jdbc:snowflake://") +
            (profile.port > 0 ? (host + QLatin1Char(':') + QString::number(profile.port)) : host) +
            QLatin1Char('/');
        if (!db.isEmpty())
            url = appendQueryParam(url, QStringLiteral("db"), db);
        if (!effectiveSchema.isEmpty())
            url = appendQueryParam(url, QStringLiteral("schema"), effectiveSchema);
        return appendQueryCredentials(url, profile.user, profile.password, includeCredentials);
    }
    if (k == DatabaseKind::Teradata) {
        const QString host = formatHost(profile.host);
        if (host.isEmpty())
            return {};
        QString url = QStringLiteral("jdbc:teradata://") + host;
        if (!db.isEmpty())
            url += QStringLiteral("/DATABASE=") + db;
        return appendQueryCredentials(url, profile.user, profile.password, includeCredentials);
    }
    if (k == DatabaseKind::Exasol) {
        if (hostPort.isEmpty())
            return {};
        return appendQueryCredentials(QStringLiteral("jdbc:exa:") + hostPort,
                                      profile.user, profile.password, includeCredentials);
    }
    if (k == DatabaseKind::Dremio) {
        if (hostPort.isEmpty())
            return {};
        return appendQueryCredentials(QStringLiteral("jdbc:dremio:direct=") + hostPort,
                                      profile.user, profile.password, includeCredentials);
    }
    if (k == DatabaseKind::Phoenix) {
        if (hostPort.isEmpty())
            return {};
        const QString httpScheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
        const QString url = QStringLiteral("jdbc:phoenix:thin:url=%1://%2;serialization=PROTOBUF")
                                .arg(httpScheme, hostPort);
        return appendQueryCredentials(url, profile.user, profile.password, includeCredentials);
    }

    if (hostPort.isEmpty())
        return {};

    // Standard jdbc:<scheme>://host:port[/db] families
    QString scheme;
    bool withDb = true;
    if (k == DatabaseKind::MariaDB) scheme = QStringLiteral("mariadb");
    else if (k == DatabaseKind::OceanBase) scheme = QStringLiteral("oceanbase");
    else if (isMySqlFamily(k) || isAnalyticalMySql(k) ||
             k == DatabaseKind::SingleStore || k == DatabaseKind::ManticoreSearch)
        scheme = QStringLiteral("mysql");
    else if (isPostgresFamilyUrl(k)) scheme = QStringLiteral("postgresql");
    else if (k == DatabaseKind::Redshift) scheme = QStringLiteral("redshift");
    else if (k == DatabaseKind::Dameng) scheme = QStringLiteral("dm");
    else if (k == DatabaseKind::Kingbase) scheme = QStringLiteral("kingbase8");
    else if (k == DatabaseKind::OpenGauss || k == DatabaseKind::MogDb) scheme = QStringLiteral("opengauss");
    else if (k == DatabaseKind::GaussDb) scheme = QStringLiteral("gaussdb");
    else if (k == DatabaseKind::UxDb) scheme = QStringLiteral("uxdb");
    else if (k == DatabaseKind::ClickHouse) scheme = QStringLiteral("clickhouse");
    else if (k == DatabaseKind::Trino) scheme = QStringLiteral("trino");
    else if (k == DatabaseKind::PrestoSql) scheme = QStringLiteral("presto");
    else if (k == DatabaseKind::Hive || k == DatabaseKind::SparkSql ||
             k == DatabaseKind::Kyuubi || usesTranswarpWarehouse(k))
        scheme = QStringLiteral("hive2");
    else if (k == DatabaseKind::Impala) scheme = QStringLiteral("impala");
    else if (k == DatabaseKind::DatabricksSql) scheme = QStringLiteral("databricks");
    else if (isSpanner(k)) scheme = QStringLiteral("cloudspanner");
    else if (k == DatabaseKind::Ignite2 || k == DatabaseKind::Ignite3) {
        scheme = QStringLiteral("ignite:thin");
        withDb = false;
    } else if (k == DatabaseKind::IoTDb) {
        scheme = QStringLiteral("iotdb");
        withDb = false;
    } else if (k == DatabaseKind::Iris) scheme = QStringLiteral("IRIS");
    else if (k == DatabaseKind::Cache) scheme = QStringLiteral("Cache");
    else if (k == DatabaseKind::Neo4j) {
        scheme = profile.tls ? QStringLiteral("neo4j+s") : QStringLiteral("neo4j");
        withDb = false;
    } else if (k == DatabaseKind::HsqlDb) scheme = QStringLiteral("hsqldb:hsql");
    else if (k == DatabaseKind::Derby) scheme = QStringLiteral("derby");
    else if (k == DatabaseKind::SapHana) {
        scheme = QStringLiteral("sap");
        withDb = false;
    } else if (k == DatabaseKind::Vertica) scheme = QStringLiteral("vertica");
    else if (k == DatabaseKind::Informix) scheme = QStringLiteral("informix-sqli");
    else if (k == DatabaseKind::GBase8a) scheme = QStringLiteral("gbase");
    else if (k == DatabaseKind::GBase8s) scheme = QStringLiteral("gbasedbt-sqli");
    else if (k == DatabaseKind::YashanDb) scheme = QStringLiteral("yasdb");
    else if (k == DatabaseKind::SunDb) scheme = QStringLiteral("sundb");
    else if (k == DatabaseKind::Oscar) scheme = QStringLiteral("oscar");
    else if (k == DatabaseKind::XuguDb) scheme = QStringLiteral("xugu");
    else if (k == DatabaseKind::Kylin) scheme = QStringLiteral("kylin");
    else if (k == DatabaseKind::Tdengine) scheme = QStringLiteral("TAOS-WS");
    else if (k == DatabaseKind::Databend) scheme = QStringLiteral("databend");
    else return {};

    QString base = QStringLiteral("jdbc:") + scheme + QStringLiteral("://") +
        hostPort + (withDb ? databaseSuffix(db) : QString{});
    if (!effectiveSchema.isEmpty()) {
        if ((k == DatabaseKind::Trino || k == DatabaseKind::PrestoSql) && !db.isEmpty()) {
            base += QLatin1Char('/') + effectiveSchema;
        } else if (k == DatabaseKind::Dameng) {
            base = appendQueryParam(base, QStringLiteral("schema"), effectiveSchema);
        } else if (isPostgresFamilyUrl(k) || k == DatabaseKind::Redshift ||
                   k == DatabaseKind::OpenGauss || k == DatabaseKind::MogDb ||
                   k == DatabaseKind::Kingbase || k == DatabaseKind::GaussDb ||
                   k == DatabaseKind::UxDb) {
            base = appendQueryParam(base, QStringLiteral("currentSchema"), effectiveSchema);
        }
    }
    if ((isPostgresFamilyUrl(k) || k == DatabaseKind::Redshift ||
         k == DatabaseKind::OpenGauss || k == DatabaseKind::MogDb ||
         k == DatabaseKind::Kingbase || k == DatabaseKind::GaussDb ||
         k == DatabaseKind::UxDb) &&
        !profile.advanced.extraOptions.trimmed().isEmpty()) {
        try {
            const auto extraOpts = parseConnectionExtraOptions(profile.advanced.extraOptions);
            for (const auto &entry : extraOpts) {
                const QString key = entry.first.trimmed();
                const QString val = entry.second.trimmed();
                if (key.isEmpty() || val.isEmpty())
                    continue;
                if (key.compare(QLatin1String("user"), Qt::CaseInsensitive) == 0 ||
                    key.compare(QLatin1String("password"), Qt::CaseInsensitive) == 0) {
                    continue;
                }
                if (!effectiveSchema.isEmpty() &&
                    key.compare(QLatin1String("currentSchema"), Qt::CaseInsensitive) == 0) {
                    continue;
                }
                base = appendQueryParam(base, key, val);
            }
        } catch (...) {
            // Leave malformed extra options out of copied URLs.
        }
    }
    return appendQueryCredentials(base, profile.user, profile.password, includeCredentials);
}

ConnectionCopyText formatConnectionCopyText(const ConnectionProfile &profile, ConnectionCopyKind kind,
                                            const ConnectionCopyScope &scope) {
    const bool mayLoadSecret = profile.credentialSource != CredentialSource::Passwordless &&
                               profile.password.isEmpty() &&
                               hasRememberedSecrets(profile);
    ConnectionCopyText out;
    if (kind == ConnectionCopyKind::ConnectionUrl) {
        out.text = formatConnectionUrl(profile, false, scope);
        out.available = !out.text.isEmpty();
        return out;
    }
    if (kind == ConnectionCopyKind::ConnectionUrlWithPassword) {
        out.text = formatConnectionUrl(profile, true, scope);
        out.available = !out.text.isEmpty();
        out.requiresSecret = mayLoadSecret;
        return out;
    }
    if (kind == ConnectionCopyKind::JdbcUrl) {
        out.text = formatConnectionJdbcUrl(profile, false, scope);
        out.available = !out.text.isEmpty();
        return out;
    }
    if (kind == ConnectionCopyKind::JdbcUrlWithCredentials) {
        out.text = formatConnectionJdbcUrl(profile, true, scope);
        out.available = !out.text.isEmpty();
        out.requiresSecret = mayLoadSecret;
        return out;
    }
    if (kind == ConnectionCopyKind::HostPort) {
        out.text = formatConnectionHostPort(profile);
        out.available = !out.text.isEmpty();
        return out;
    }
    if (kind == ConnectionCopyKind::PasswordPlaintext) {
        out.text = profile.password;
        out.requiresSecret = true;
        out.available = !profile.password.isEmpty() ||
                        (profile.credentialSource != CredentialSource::Passwordless &&
                         hasRememberedSecrets(profile));
        return out;
    }
    return out;
}

} // namespace quesail
