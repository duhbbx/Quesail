// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cluster_endpoints.hpp"

#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QHostAddress>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>
#include <stdexcept>

namespace quesail {
namespace {

void throwMsg(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

bool isValidHostToken(const QString &host) {
    if (host.isEmpty() || host.contains(QLatin1Char(' ')) || host.contains(QLatin1Char('\t')) ||
        host.contains(QLatin1Char(';')) || host.contains(QLatin1Char('/')) ||
        host.contains(QLatin1Char('?')) || host.contains(QLatin1Char('@')))
        return false;
    for (const QChar ch : host) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            return false;
    }
    if (QHostAddress(host).protocol() == QAbstractSocket::IPv6Protocol)
        return true;
    static const QRegularExpression validName(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    return validName.match(host).hasMatch();
}

bool parseSingleEndpointToken(const QString &raw, int defaultPort, ClusterEndpoint &out) {
    const QString t = raw.trimmed();
    if (t.isEmpty())
        return false;
    const int fallback = (defaultPort >= 1 && defaultPort <= 65535) ? defaultPort : 0;
    QString host;
    int port = fallback;

    if (t.startsWith(QLatin1Char('['))) {
        const int closeIdx = t.indexOf(QLatin1Char(']'));
        if (closeIdx <= 1)
            return false;
        host = t.mid(1, closeIdx - 1).trimmed();
        if (closeIdx + 1 < int(t.size())) {
            if (t.at(closeIdx + 1) != QLatin1Char(':'))
                return false;
            bool ok = false;
            const int parsed = t.mid(closeIdx + 2).trimmed().toInt(&ok);
            if (!ok || parsed < 1 || parsed > 65535)
                return false;
            port = parsed;
        }
    } else if (t.count(QLatin1Char(':')) > 1) {
        // Bare IPv6 address without port.
        if (QHostAddress(t).protocol() != QAbstractSocket::IPv6Protocol)
            return false;
        host = t;
    } else {
        const int colonIdx = t.lastIndexOf(QLatin1Char(':'));
        if (colonIdx > 0) {
            host = t.left(colonIdx).trimmed();
            bool ok = false;
            const int parsed = t.mid(colonIdx + 1).trimmed().toInt(&ok);
            if (!ok || parsed < 1 || parsed > 65535)
                return false;
            port = parsed;
        } else {
            host = t;
        }
    }
    if (!isValidHostToken(host))
        return false;
    if (port < 1 || port > 65535)
        port = fallback;
    out.host = host;
    out.port = port;
    return true;
}

QString formatHostBracketed(const QString &host) {
    if (QHostAddress(host).protocol() == QAbstractSocket::IPv6Protocol && !host.startsWith(QLatin1Char('[')))
        return QLatin1Char('[') + host + QLatin1Char(']');
    return host;
}

bool parseBoolFlag(const QString &raw, bool fallback = false) {
    const QString v = raw.trimmed().toLower();
    if (v == QLatin1String("1") || v == QLatin1String("true") || v == QLatin1String("yes") ||
        v == QLatin1String("on"))
        return true;
    if (v == QLatin1String("0") || v == QLatin1String("false") || v == QLatin1String("no") ||
        v == QLatin1String("off"))
        return false;
    return fallback;
}

} // namespace

int defaultClusterPortFor(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::GreatSql:
    case DatabaseKind::Dolt:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
        return 3306;
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
        return 2881;
    case DatabaseKind::TiDB:
        return 4000;
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return 9030;
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
        return 8527;
    case DatabaseKind::Dameng:
        return 5236;
    case DatabaseKind::Oracle:
        return 1521;
    case DatabaseKind::SQLServer:
        return 1433;
    case DatabaseKind::ClickHouse:
        return 8123;
    case DatabaseKind::CockroachDb:
        return 26257;
    case DatabaseKind::YugabyteDb:
        return 5433;
    case DatabaseKind::YashanDb:
        return 1688;
    case DatabaseKind::Db2:
        return 50000;
    case DatabaseKind::SapHana:
        return 30015;
    case DatabaseKind::Tdengine:
        return 6041;
    case DatabaseKind::Trino:
    case DatabaseKind::PrestoSql:
        return 8080;
    case DatabaseKind::RisingWave:
        return 4566;
    case DatabaseKind::Redis:
    case DatabaseKind::Valkey:
    case DatabaseKind::AliyunTair:
        return 6379;
    case DatabaseKind::Kingbase:
        return 54321;
    case DatabaseKind::MongoDb:
    case DatabaseKind::DocumentDb:
        return 27017;
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::MogDb:
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::Vastbase:
    case DatabaseKind::HighGo:
    case DatabaseKind::UxDb:
    case DatabaseKind::IvorySql:
    case DatabaseKind::Cloudberry:
    case DatabaseKind::OpenTenBase:
    case DatabaseKind::GBase8c:
    default:
        return 5432;
    }
}

QVector<ClusterEndpoint> parseClusterEndpoints(const QString &rawHost, int defaultPort) {
    QVector<ClusterEndpoint> out;
    QSet<QString> seen;
    const QStringList parts = rawHost.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        ClusterEndpoint ep;
        if (!parseSingleEndpointToken(part, defaultPort, ep))
            continue;
        const QString key = ep.host.toLower() + QLatin1Char(':') + QString::number(ep.port);
        if (seen.contains(key))
            continue;
        seen.insert(key);
        out.push_back(std::move(ep));
    }
    return out;
}

QString formatClusterEndpointsCsv(const QString &rawHost, int defaultPort) {
    const auto endpoints = parseClusterEndpoints(rawHost, defaultPort);
    if (endpoints.isEmpty())
        return rawHost.trimmed();
    QStringList formatted;
    formatted.reserve(int(endpoints.size()));
    for (const auto &ep : endpoints) {
        const QString h = formatHostBracketed(ep.host);
        if (ep.port > 0)
            formatted.append(h + QLatin1Char(':') + QString::number(ep.port));
        else
            formatted.append(h);
    }
    return formatted.join(QLatin1Char(','));
}

PostgresLibpqMultiHost resolvePostgresLibpqMultiHost(const ConnectionProfile &p) {
    PostgresLibpqMultiHost out;
    if (!p.transportHost.isEmpty() || !p.host.contains(QLatin1Char(',')))
        return out;
    const int defPort = p.port > 0 ? p.port : defaultClusterPortFor(p.driver);
    const auto endpoints = parseClusterEndpoints(p.host, defPort);
    if (int(endpoints.size()) < 2)
        return out;
    QStringList hosts;
    QStringList ports;
    hosts.reserve(int(endpoints.size()));
    ports.reserve(int(endpoints.size()));
    for (const auto &ep : endpoints) {
        hosts.append(ep.host);
        ports.append(QString::number(ep.port > 0 ? ep.port : defPort));
    }
    out.hostsCsv = hosts.join(QLatin1Char(','));
    out.portsCsv = ports.join(QLatin1Char(','));
    out.isMultiHost = true;
    return out;
}

QStringList postgresClusterExtraOptionKeys() {
    return QStringList{QStringLiteral("target_session_attrs"), QStringLiteral("load_balance_hosts")};
}

QString buildDamengJdbcUrl(const ConnectionProfile &p) {
    const QString directUrl = p.jdbcConnectionUrl.trimmed();
    if (!directUrl.isEmpty())
        return directUrl;

    const int port = p.transportPort ? p.transportPort : (p.port > 0 ? p.port : 5236);
    QString rawHost = p.transportHost.isEmpty() ? p.host : p.transportHost;
    rawHost = rawHost.trimmed();

    if (p.transportHost.isEmpty() && rawHost.contains(QLatin1Char(','))) {
        const auto endpoints = parseClusterEndpoints(rawHost, port);
        if (endpoints.isEmpty())
            throwMsg(trText(QStringLiteral("达梦主机名或 IP 地址无效")));
        QStringList items;
        items.reserve(int(endpoints.size()));
        for (const auto &ep : endpoints) {
            QString h = ep.host;
            if (QHostAddress(h).protocol() == QAbstractSocket::IPv6Protocol && !h.contains(QLatin1Char('%')))
                h = QLatin1Char('[') + h + QLatin1Char(']');
            else if (!isValidHostToken(h))
                throwMsg(trText(QStringLiteral("达梦主机名或 IP 地址无效")));
            const int epPort = (ep.port >= 1 && ep.port <= 65535) ? ep.port : port;
            items.append(h + QLatin1Char(':') + QString::number(epPort));
        }
        return QStringLiteral("jdbc:dm://") + items.join(QLatin1Char(','));
    }

    if (rawHost.startsWith(QLatin1Char('[')) && rawHost.endsWith(QLatin1Char(']')))
        rawHost = rawHost.mid(1, int(rawHost.size()) - 2);
    if (QHostAddress(rawHost).protocol() == QAbstractSocket::IPv6Protocol && !rawHost.contains(QLatin1Char('%'))) {
        rawHost = QLatin1Char('[') + rawHost + QLatin1Char(']');
    } else {
        static const QRegularExpression hostName(QStringLiteral("^[A-Za-z0-9_.-]+$"));
        if (!hostName.match(rawHost).hasMatch())
            throwMsg(trText(QStringLiteral("达梦主机名或 IP 地址无效")));
    }
    return QStringLiteral("jdbc:dm://%1:%2").arg(rawHost).arg(port);
}

QString buildOracleClusterConnectDescriptor(const ConnectionProfile &p) {
    static const QRegularExpression identifier(QStringLiteral("^[A-Za-z0-9_.:-]+$"));
    if (p.oracle.addressKind == OracleAddressKind::TNS) {
        if (p.ssh.enabled)
            throwMsg(trText(QStringLiteral("TNS 别名请在 TNS 配置中设置隧道地址；应用 SSH 隧道请使用基本连接")));
        if (!identifier.match(p.database).hasMatch())
            throwMsg(trText(QStringLiteral("TNS 网络服务名包含无效字符")));
        return p.database;
    }

    const QString rawHost = (p.transportHost.isEmpty() ? p.host : p.transportHost).trimmed();
    const int effectivePort = p.transportPort ? p.transportPort : (p.port > 0 ? p.port : 1521);
    if (!identifier.match(p.database).hasMatch())
        throwMsg(trText(QStringLiteral("Oracle 主机或服务名包含无效字符")));

    const QString protocol = p.tls ? QStringLiteral("TCPS") : QStringLiteral("TCP");
    const QString connectKey = (p.oracle.addressKind == OracleAddressKind::SID)
                                   ? QStringLiteral("SID")
                                   : QStringLiteral("SERVICE_NAME");

    bool explicitLoadBalance = false;
    bool explicitFailover = false;
    bool loadBalanceVal = true;
    bool failoverVal = true;
    for (const auto &entry : parseConnectionExtraOptions(p.advanced.extraOptions)) {
        const QString k = entry.first.trimmed();
        if (k.compare(QLatin1String("loadBalance"), Qt::CaseInsensitive) == 0 ||
            k.compare(QLatin1String("LOAD_BALANCE"), Qt::CaseInsensitive) == 0) {
            explicitLoadBalance = true;
            loadBalanceVal = parseBoolFlag(entry.second, true);
        } else if (k.compare(QLatin1String("failover"), Qt::CaseInsensitive) == 0) {
            explicitFailover = true;
            failoverVal = parseBoolFlag(entry.second, true);
        }
    }

    QString addressSection;
    if (p.transportHost.isEmpty() && rawHost.contains(QLatin1Char(','))) {
        const auto endpoints = parseClusterEndpoints(rawHost, effectivePort);
        if (endpoints.isEmpty())
            throwMsg(trText(QStringLiteral("Oracle 主机或服务名包含无效字符")));
        if (int(endpoints.size()) > 1 || explicitLoadBalance || explicitFailover) {
            QString list = QStringLiteral("(ADDRESS_LIST=(LOAD_BALANCE=%1)(FAILOVER=%2)")
                               .arg(loadBalanceVal ? QStringLiteral("ON") : QStringLiteral("OFF"),
                                    failoverVal ? QStringLiteral("ON") : QStringLiteral("OFF"));
            for (const auto &ep : endpoints) {
                QString h = ep.host;
                h.remove(QLatin1Char('['));
                h.remove(QLatin1Char(']'));
                if (!identifier.match(h).hasMatch())
                    throwMsg(trText(QStringLiteral("Oracle 主机或服务名包含无效字符")));
                list += QStringLiteral("(ADDRESS=(PROTOCOL=%1)(HOST=%2)(PORT=%3))")
                            .arg(protocol, h)
                            .arg(ep.port > 0 ? ep.port : effectivePort);
            }
            list += QLatin1Char(')');
            addressSection = list;
        } else {
            QString h = endpoints.first().host;
            h.remove(QLatin1Char('['));
            h.remove(QLatin1Char(']'));
            if (!identifier.match(h).hasMatch())
                throwMsg(trText(QStringLiteral("Oracle 主机或服务名包含无效字符")));
            addressSection = QStringLiteral("(ADDRESS=(PROTOCOL=%1)(HOST=%2)(PORT=%3))")
                                 .arg(protocol, h)
                                 .arg(endpoints.first().port > 0 ? endpoints.first().port : effectivePort);
        }
    } else {
        QString host = rawHost;
        host.remove(QLatin1Char('['));
        host.remove(QLatin1Char(']'));
        if (!identifier.match(host).hasMatch())
            throwMsg(trText(QStringLiteral("Oracle 主机或服务名包含无效字符")));
        addressSection = QStringLiteral("(ADDRESS=(PROTOCOL=%1)(HOST=%2)(PORT=%3))")
                             .arg(protocol, host)
                             .arg(effectivePort);
    }

    QString text = QStringLiteral("(DESCRIPTION=(CONNECT_TIMEOUT=%1)(TRANSPORT_CONNECT_TIMEOUT=%1)%2(CONNECT_DATA=(%3=%4))")
                       .arg(p.advanced.connectTimeout)
                       .arg(addressSection, connectKey, p.database);
    if (p.tls) {
        auto quote = [](QString value) {
            if (value.contains(QLatin1Char('"')) || value.contains(QLatin1Char('\n')) ||
                value.contains(QLatin1Char('\r')) || value.contains(QLatin1Char('(')) ||
                value.contains(QLatin1Char(')')))
                throwMsg(trText(QStringLiteral("Oracle SSL 参数包含不支持的字符")));
            return QLatin1Char('"') + value + QLatin1Char('"');
        };
        if (p.ssh.enabled && p.ssl.verification == SslVerification::Identity && p.ssl.serverDN.isEmpty())
            throwMsg(trText(QStringLiteral("通过 SSH 验证 Oracle 服务器身份时，请填写服务器证书 DN")));
        text += QStringLiteral("(SECURITY=(SSL_SERVER_DN_MATCH=%1)")
                    .arg(p.ssl.verification == SslVerification::Identity ? QStringLiteral("YES") : QStringLiteral("NO"));
        if (!p.ssl.walletDirectory.isEmpty())
            text += QStringLiteral("(MY_WALLET_DIRECTORY=%1)").arg(quote(p.ssl.walletDirectory));
        if (!p.ssl.serverDN.isEmpty())
            text += QStringLiteral("(SSL_SERVER_CERT_DN=%1)").arg(quote(p.ssl.serverDN));
        text += QLatin1Char(')');
    }
    return text + QLatin1Char(')');
}

SqlServerHaOptions parseSqlServerHaOptions(const QString &extraOptions) {
    SqlServerHaOptions out;
    for (const auto &entry : parseConnectionExtraOptions(extraOptions)) {
        const QString k = entry.first.trimmed();
        if (k.compare(QLatin1String("MultiSubnetFailover"), Qt::CaseInsensitive) == 0) {
            out.multiSubnetFailover = parseBoolFlag(entry.second, false);
        } else if (k.compare(QLatin1String("ApplicationIntent"), Qt::CaseInsensitive) == 0) {
            const QString v = entry.second.trimmed();
            if (v.compare(QLatin1String("ReadOnly"), Qt::CaseInsensitive) == 0)
                out.applicationIntent = QStringLiteral("ReadOnly");
            else if (v.compare(QLatin1String("ReadWrite"), Qt::CaseInsensitive) == 0)
                out.applicationIntent = QStringLiteral("ReadWrite");
        }
    }
    return out;
}

QString buildSqlServerOdbcHaSuffix(const ConnectionProfile &p) {
    const auto ha = parseSqlServerHaOptions(p.advanced.extraOptions);
    QString suffix;
    if (ha.multiSubnetFailover)
        suffix += QStringLiteral("MultiSubnetFailover=Yes;");
    if (!ha.applicationIntent.isEmpty())
        suffix += QStringLiteral("ApplicationIntent=%1;").arg(ha.applicationIntent);
    return suffix;
}

void applySqlServerHaJdbcProperties(QMap<QString, QString> &props, const ConnectionProfile &p) {
    const auto ha = parseSqlServerHaOptions(p.advanced.extraOptions);
    if (ha.multiSubnetFailover)
        props.insert(QStringLiteral("multiSubnetFailover"), QStringLiteral("true"));
    if (!ha.applicationIntent.isEmpty())
        props.insert(QStringLiteral("applicationIntent"), ha.applicationIntent);
}

ClusterRoutingMode parseClusterRoutingMode(const QString &extraOptions) {
    for (const auto &entry : parseConnectionExtraOptions(extraOptions)) {
        const QString k = entry.first.trimmed();
        if (k.compare(QLatin1String("clusterRouting"), Qt::CaseInsensitive) == 0 ||
            k.compare(QLatin1String("targetServerType"), Qt::CaseInsensitive) == 0 ||
            k.compare(QLatin1String("target_session_attrs"), Qt::CaseInsensitive) == 0) {
            const QString v = entry.second.trimmed().toLower();
            if (v == QLatin1String("primary") || v == QLatin1String("master") ||
                v == QLatin1String("read-write") || v == QLatin1String("readwrite"))
                return ClusterRoutingMode::PrimaryOnly;
            if (v == QLatin1String("preferreplica") || v == QLatin1String("prefer-replica") ||
                v == QLatin1String("preferslave") || v == QLatin1String("prefer-standby") ||
                v == QLatin1String("prefer_standby"))
                return ClusterRoutingMode::PreferReplica;
            if (v == QLatin1String("replica") || v == QLatin1String("slave") ||
                v == QLatin1String("standby") || v == QLatin1String("read-only") ||
                v == QLatin1String("readonly"))
                return ClusterRoutingMode::ReplicaOnly;
            return ClusterRoutingMode::Auto;
        }
    }
    return ClusterRoutingMode::Auto;
}

bool isClientSideClusterExtraOptionKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    return k == QLatin1String("clusterrouting") ||
           k == QLatin1String("targetservertype") ||
           k == QLatin1String("autobalance") ||
           k == QLatin1String("hostrecheckseconds") ||
           k == QLatin1String("loadbalancehosts") ||
           k == QLatin1String("loadbalance") ||
           k == QLatin1String("load_balance") ||
           k == QLatin1String("failover") ||
           k == QLatin1String("multisubnetfailover") ||
           k == QLatin1String("applicationintent") ||
           k == QLatin1String("replicaset") ||
           k == QLatin1String("readpreference");
}

QString stripClientSideClusterOptions(const QString &extraOptions) {
    QStringList kept;
    for (const auto &entry : parseConnectionExtraOptions(extraOptions)) {
        if (isClientSideClusterExtraOptionKey(entry.first))
            continue;
        const QString k = entry.first.trimmed();
        if (k.compare(QLatin1String("target_session_attrs"), Qt::CaseInsensitive) == 0 ||
            k.compare(QLatin1String("load_balance_hosts"), Qt::CaseInsensitive) == 0)
            continue;
        kept.append(entry.first + QLatin1Char('=') + entry.second);
    }
    return kept.join(QLatin1Char('\n'));
}

QVector<ConnectionProfile> expandSeedProfiles(const ConnectionProfile &p, int defaultPort) {
    if (!p.transportHost.isEmpty() || !p.host.contains(QLatin1Char(',')))
        return QVector<ConnectionProfile>{p};
    const int fallbackPort = p.port > 0 ? p.port : defaultPort;
    const auto endpoints = parseClusterEndpoints(p.host, fallbackPort);
    if (endpoints.isEmpty())
        return QVector<ConnectionProfile>{p};
    QVector<ConnectionProfile> seeds;
    seeds.reserve(int(endpoints.size()));
    for (const auto &ep : endpoints) {
        ConnectionProfile copy = p;
        copy.host = ep.host;
        copy.port = ep.port > 0 ? ep.port : fallbackPort;
        seeds.push_back(std::move(copy));
    }
    return seeds;
}

bool isClusterReadOnlyDemotionError(const QString &errorMessage) {
    const QString lower = errorMessage.trimmed().toLower();
    if (lower.isEmpty())
        return false;
    // PostgreSQL / openGauss / Kingbase
    if ((lower.contains(QLatin1String("cannot execute")) &&
         lower.contains(QLatin1String("in a read-only transaction"))) ||
        lower.contains(QLatin1String("cannot set transaction read-write mode during recovery")) ||
        lower.contains(QLatin1String("recovery is in progress")) ||
        (lower.contains(QLatin1String("read-only transaction")) && lower.contains(QLatin1String("standby"))))
        return true;
    // MySQL / MariaDB
    if (lower.contains(QLatin1String("running with the --read-only")) ||
        lower.contains(QLatin1String("--super-read-only")))
        return true;
    // Oracle Data Guard
    if (lower.contains(QLatin1String("ora-16000")) ||
        lower.contains(QLatin1String("ora-01033")) ||
        lower.contains(QLatin1String("ora-16002")) ||
        lower.contains(QLatin1String("ora-01219")) ||
        lower.contains(QLatin1String("ora-25153")))
        return true;
    // SQL Server Always On AG
    if ((lower.contains(QLatin1String("failed to update database")) && lower.contains(QLatin1String("read-only"))) ||
        lower.contains(QLatin1String("participating in an availability group")) ||
        lower.contains(QLatin1String("not accessible for queries")) ||
        lower.contains(QLatin1String("error 3906")) ||
        lower.contains(QLatin1String("error 976")) ||
        lower.contains(QLatin1String("error 978")) ||
        lower.contains(QLatin1String("error 983")))
        return true;
    // Dameng DM8 DW / DSC
    if (lower.contains(QStringLiteral("[-710]")) ||
        (lower.contains(QLatin1String("standby")) &&
         (lower.contains(QLatin1String("read-only")) || errorMessage.contains(QStringLiteral("只读")))) ||
        errorMessage.contains(QStringLiteral("备库不允许")) ||
        errorMessage.contains(QStringLiteral("系统处于只读模式")))
        return true;
    return false;
}

std::unique_ptr<Database> openWithClusterSeedFailover(
    const ConnectionProfile &base,
    int defaultPort,
    bool checkMySqlReadOnlyRole,
    const std::function<std::unique_ptr<Database>(const ConnectionProfile &)> &opener) {
    const auto seeds = expandSeedProfiles(base, defaultPort);
    if (int(seeds.size()) <= 1)
        return opener(seeds.first());

    const auto mode = checkMySqlReadOnlyRole ? parseClusterRoutingMode(base.advanced.extraOptions)
                                             : ClusterRoutingMode::Auto;
    std::unique_ptr<Database> fallback;
    QStringList errs;
    for (const auto &seed : seeds) {
        try {
            auto conn = opener(seed);
            if (!checkMySqlReadOnlyRole || mode == ClusterRoutingMode::Auto)
                return conn;
            const auto ro = conn->execute(
                QStringLiteral("SELECT @@read_only, @@super_read_only"), {1, 1024}, cancellation());
            const bool isRo = !ro.rows.isEmpty() &&
                              (ro.rows.first().value(0).toInt() != 0 || ro.rows.first().value(1).toInt() != 0);
            if (mode == ClusterRoutingMode::PrimaryOnly) {
                if (!isRo)
                    return conn;
                errs.append(QStringLiteral("%1:%2 (read-only)").arg(seed.host).arg(seed.port));
                continue;
            }
            if (mode == ClusterRoutingMode::ReplicaOnly) {
                if (isRo)
                    return conn;
                errs.append(QStringLiteral("%1:%2 (primary)").arg(seed.host).arg(seed.port));
                continue;
            }
            // PreferReplica
            if (isRo)
                return conn;
            if (!fallback)
                fallback = std::move(conn);
        } catch (const std::exception &ex) {
            errs.append(QStringLiteral("%1:%2: %3").arg(seed.host).arg(seed.port).arg(QString::fromUtf8(ex.what())));
        }
    }
    if (fallback)
        return fallback;
    throwMsg(errs.isEmpty() ? trText(QStringLiteral("无法连接任何集群节点")) : errs.join(QStringLiteral("; ")));
    return nullptr;
}

MongoClusterOptions parseMongoClusterOptions(const QString &extraOptions) {
    MongoClusterOptions out;
    for (const auto &entry : parseConnectionExtraOptions(extraOptions)) {
        const QString k = entry.first.trimmed();
        if (k.compare(QLatin1String("replicaSet"), Qt::CaseInsensitive) == 0)
            out.replicaSet = entry.second.trimmed();
        else if (k.compare(QLatin1String("readPreference"), Qt::CaseInsensitive) == 0)
            out.readPreference = entry.second.trimmed();
    }
    return out;
}

QString buildMongoClusterUriString(const ConnectionProfile &p) {
    const int defaultPort = p.transportPort ? p.transportPort : (p.port > 0 ? p.port : 27017);
    const QString rawHost = (p.transportHost.isEmpty() ? p.host : p.transportHost).trimmed();

    QVector<ClusterEndpoint> endpoints;
    if (p.transportHost.isEmpty() && rawHost.contains(QLatin1Char(','))) {
        endpoints = parseClusterEndpoints(rawHost, defaultPort);
        if (endpoints.isEmpty())
            throwMsg(trText(QStringLiteral("MongoDB 主机名或 IP 地址无效")));
    } else {
        ClusterEndpoint single;
        QString cleaned = rawHost;
        if (cleaned.startsWith(QLatin1Char('[')) && cleaned.endsWith(QLatin1Char(']')))
            cleaned = cleaned.mid(1, int(cleaned.size()) - 2);
        if (!isValidHostToken(cleaned))
            throwMsg(trText(QStringLiteral("MongoDB 主机名或 IP 地址无效")));
        single.host = cleaned;
        single.port = defaultPort;
        endpoints.push_back(single);
    }

    QStringList authorityParts;
    authorityParts.reserve(int(endpoints.size()));
    for (const auto &ep : endpoints) {
        if (!isValidHostToken(ep.host))
            throwMsg(trText(QStringLiteral("MongoDB 主机名或 IP 地址无效")));
        const QString h = formatHostBracketed(ep.host);
        const int epPort = (ep.port >= 1 && ep.port <= 65535) ? ep.port : defaultPort;
        authorityParts.append(h + QLatin1Char(':') + QString::number(epPort));
    }

    QString uri = QStringLiteral("mongodb://") + authorityParts.join(QLatin1Char(','));
    const auto opts = parseMongoClusterOptions(p.advanced.extraOptions);
    QUrlQuery query;
    if (!opts.replicaSet.isEmpty())
        query.addQueryItem(QStringLiteral("replicaSet"), opts.replicaSet);
    if (!opts.readPreference.isEmpty())
        query.addQueryItem(QStringLiteral("readPreference"), opts.readPreference);
    const QString qs = query.toString(QUrl::FullyEncoded);
    if (!qs.isEmpty())
        uri += QStringLiteral("/?") + qs;
    return uri;
}

} // namespace quesail
