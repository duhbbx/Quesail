// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/jdbc_url_parser.hpp"

#include "quesail/sql_dialect_override.hpp"

#include <QHostAddress>
#include <QRegularExpression>
#include <QUrl>
#include <stdexcept>

namespace quesail {
namespace {

bool isSecretParamKey(const QString &lowerKey) {
    return lowerKey == QLatin1String("user") ||
           lowerKey == QLatin1String("username") ||
           lowerKey == QLatin1String("uid") ||
           lowerKey == QLatin1String("password") ||
           lowerKey == QLatin1String("pwd") ||
           lowerKey == QLatin1String("passwd") ||
           lowerKey == QLatin1String("token") ||
           lowerKey == QLatin1String("access_token") ||
           lowerKey == QLatin1String("accesstoken") ||
           lowerKey == QLatin1String("oauth_token") ||
           lowerKey == QLatin1String("oauthtoken") ||
           lowerKey == QLatin1String("auth_token") ||
           lowerKey == QLatin1String("authtoken") ||
           lowerKey == QLatin1String("refresh_token") ||
           lowerKey == QLatin1String("refreshtoken") ||
           lowerKey == QLatin1String("secret") ||
           lowerKey == QLatin1String("client_secret") ||
           lowerKey == QLatin1String("clientsecret") ||
           lowerKey == QLatin1String("api_key") ||
           lowerKey == QLatin1String("apikey") ||
           lowerKey == QLatin1String("private_key") ||
           lowerKey == QLatin1String("privatekey");
}

bool isUserParamKey(const QString &lowerKey) {
    return lowerKey == QLatin1String("user") ||
           lowerKey == QLatin1String("username") ||
           lowerKey == QLatin1String("uid");
}

bool isPasswordParamKey(const QString &lowerKey) {
    return lowerKey == QLatin1String("password") ||
           lowerKey == QLatin1String("pwd") ||
           lowerKey == QLatin1String("passwd") ||
           lowerKey == QLatin1String("token") ||
           lowerKey == QLatin1String("access_token") ||
           lowerKey == QLatin1String("accesstoken") ||
           lowerKey == QLatin1String("oauth_token") ||
           lowerKey == QLatin1String("oauthtoken") ||
           lowerKey == QLatin1String("auth_token") ||
           lowerKey == QLatin1String("authtoken");
}

DatabaseKind driverFromJdbcProtocol(const QString &protocol, DatabaseKind hintKind) {
    if (protocol == QLatin1String("kyuubi"))
        return DatabaseKind::Kyuubi;
    if (protocol == QLatin1String("hive2")) {
        if (hintKind == DatabaseKind::SparkSql || hintKind == DatabaseKind::Kyuubi)
            return hintKind;
        return DatabaseKind::Hive;
    }
    if (protocol == QLatin1String("mysql"))
        return DatabaseKind::MySQL;
    if (protocol == QLatin1String("mariadb"))
        return DatabaseKind::MariaDB;
    if (protocol == QLatin1String("postgresql") || protocol == QLatin1String("pgsql"))
        return DatabaseKind::PostgreSQL;
    if (protocol == QLatin1String("opengauss")) {
        if (hintKind == DatabaseKind::MogDb || hintKind == DatabaseKind::GaussDb ||
            hintKind == DatabaseKind::OpenGauss)
            return hintKind;
        return DatabaseKind::OpenGauss;
    }
    if (protocol == QLatin1String("kingbase8") || protocol == QLatin1String("kingbase"))
        return DatabaseKind::Kingbase;
    if (protocol == QLatin1String("dm"))
        return DatabaseKind::Dameng;
    if (protocol == QLatin1String("oracle"))
        return DatabaseKind::Oracle;
    if (protocol == QLatin1String("sqlserver") || protocol == QLatin1String("jtds"))
        return DatabaseKind::SQLServer;
    if (protocol == QLatin1String("clickhouse"))
        return DatabaseKind::ClickHouse;
    if (protocol == QLatin1String("trino"))
        return DatabaseKind::Trino;
    if (protocol == QLatin1String("presto"))
        return DatabaseKind::PrestoSql;
    if (protocol == QLatin1String("db2"))
        return DatabaseKind::Db2;
    if (protocol == QLatin1String("snowflake"))
        return DatabaseKind::Snowflake;
    if (protocol == QLatin1String("databricks"))
        return DatabaseKind::DatabricksSql;
    if (protocol == QLatin1String("impala"))
        return DatabaseKind::Impala;
    if (protocol == QLatin1String("kylin"))
        return DatabaseKind::Kylin;
    if (protocol == QLatin1String("yasdb"))
        return DatabaseKind::YashanDb;
    if (protocol == QLatin1String("xugu"))
        return DatabaseKind::XuguDb;
    if (protocol == QLatin1String("gbase"))
        return DatabaseKind::GBase8a;
    if (protocol == QLatin1String("gbasedbt-sqli"))
        return DatabaseKind::GBase8s;
    if (protocol == QLatin1String("informix-sqli"))
        return DatabaseKind::Informix;
    if (protocol == QLatin1String("sap"))
        return DatabaseKind::SapHana;
    if (protocol == QLatin1String("teradata"))
        return DatabaseKind::Teradata;
    if (protocol == QLatin1String("vertica"))
        return DatabaseKind::Vertica;
    if (protocol == QLatin1String("redshift"))
        return DatabaseKind::Redshift;
    if (protocol == QLatin1String("sqlite"))
        return DatabaseKind::SQLite;
    if (protocol == QLatin1String("duckdb"))
        return DatabaseKind::DuckDb;
    if (protocol == QLatin1String("h2"))
        return hintKind == DatabaseKind::H2Legacy ? DatabaseKind::H2Legacy : DatabaseKind::H2;
    if (protocol == QLatin1String("hsqldb"))
        return DatabaseKind::HsqlDb;
    if (protocol == QLatin1String("derby"))
        return DatabaseKind::Derby;
    if (protocol == QLatin1String("phoenix"))
        return DatabaseKind::Phoenix;
    if (protocol == QLatin1String("exa"))
        return DatabaseKind::Exasol;
    if (protocol == QLatin1String("sundb"))
        return DatabaseKind::SunDb;
    if (protocol == QLatin1String("oscar"))
        return DatabaseKind::Oscar;
    return DatabaseKind::Unknown;
}

std::optional<bool> parseBoolValue(const QString &value) {
    const QString lower = value.trimmed().toLower();
    if (lower == QLatin1String("true") || lower == QLatin1String("1") || lower == QLatin1String("yes"))
        return true;
    if (lower == QLatin1String("false") || lower == QLatin1String("0") || lower == QLatin1String("no"))
        return false;
    return std::nullopt;
}

void parseHostPortToken(const QString &token, QString &hostOut, int &portOut) {
    const QString trimmed = token.trimmed();
    if (trimmed.isEmpty())
        return;
    if (trimmed.startsWith(QLatin1Char('['))) {
        const int closeIdx = trimmed.indexOf(QLatin1Char(']'));
        if (closeIdx > 1) {
            hostOut = trimmed.mid(1, closeIdx - 1);
            if (closeIdx + 2 < int(trimmed.size()) && trimmed[closeIdx + 1] == QLatin1Char(':')) {
                bool ok = false;
                const int p = trimmed.mid(closeIdx + 2).toInt(&ok);
                if (ok && p >= 1 && p <= 65535)
                    portOut = p;
            }
            return;
        }
    }
    const int colonIdx = trimmed.lastIndexOf(QLatin1Char(':'));
    if (colonIdx > 0 && trimmed.indexOf(QLatin1Char(':')) == colonIdx) {
        hostOut = trimmed.left(colonIdx).trimmed();
        bool ok = false;
        const int p = trimmed.mid(colonIdx + 1).toInt(&ok);
        if (ok && p >= 1 && p <= 65535)
            portOut = p;
    } else {
        hostOut = trimmed;
    }
}

void stripAndCollectOptions(const QString &segment,
                            QChar sep,
                            QString &sanitizedOut,
                            ParsedJdbcUrl &parsed,
                            QString &kyuubiEngine,
                            QString &kyuubiJdbcType) {
    if (segment.isEmpty())
        return;
    const QStringList parts = segment.split(sep, Qt::KeepEmptyParts);
    QStringList kept;
    for (const QString &part : parts) {
        const int eq = part.indexOf(QLatin1Char('='));
        if (eq < 0) {
            if (!part.isEmpty())
                kept.append(part);
            continue;
        }
        const QString rawKey = part.left(eq).trimmed();
        const QString lowerKey = rawKey.toLower();
        const QString rawVal = part.mid(eq + 1);
        const QString val = QUrl::fromPercentEncoding(rawVal.toUtf8()).trimmed();

        if (isSecretParamKey(lowerKey)) {
            parsed.hadEmbeddedSecret = true;
            if (isUserParamKey(lowerKey) && parsed.user.isEmpty() && !val.isEmpty())
                parsed.user = val;
            else if (isPasswordParamKey(lowerKey) && parsed.password.isEmpty() && !val.isEmpty())
                parsed.password = val;
            continue;
        }

        kept.append(part);

        if (lowerKey == QLatin1String("kyuubi.engine.type")) {
            kyuubiEngine = val;
            continue;
        }
        if (lowerKey == QLatin1String("kyuubi.engine.jdbc.type")) {
            kyuubiJdbcType = val;
            continue;
        }
        if (lowerKey == QLatin1String("httppath")) {
            if (parsed.hiveHttpPath.isEmpty())
                parsed.hiveHttpPath = val;
            continue;
        }
        if (lowerKey == QLatin1String("principal")) {
            if (parsed.hivePrincipal.isEmpty())
                parsed.hivePrincipal = val;
            continue;
        }
        if (lowerKey == QLatin1String("databasename") || lowerKey == QLatin1String("db")) {
            if (parsed.database.isEmpty() && !val.isEmpty())
                parsed.database = val;
            continue;
        }
        if (lowerKey == QLatin1String("usessl") || lowerKey == QLatin1String("ssl") ||
            lowerKey == QLatin1String("encrypt") || lowerKey == QLatin1String("tls")) {
            if (const auto b = parseBoolValue(val))
                parsed.tls = *b;
            continue;
        }
        if (lowerKey == QLatin1String("sslmode")) {
            const QString mode = val.toLower();
            if (mode == QLatin1String("disable"))
                parsed.tls = false;
            else if (mode == QLatin1String("require") || mode == QLatin1String("verify-ca") ||
                     mode == QLatin1String("verify-full") || mode == QLatin1String("verify_ca") ||
                     mode == QLatin1String("verify_identity"))
                parsed.tls = true;
            continue;
        }
        if (lowerKey == QLatin1String("connecttimeout")) {
            bool ok = false;
            int n = val.toInt(&ok);
            if (ok && n > 0) {
                if (n >= 1000)
                    n = (n + 999) / 1000;
                parsed.connectTimeoutSec = qBound(1, n, 600);
            }
            continue;
        }
        if (lowerKey == QLatin1String("characterencoding") || lowerKey == QLatin1String("charset")) {
            if (parsed.charset.isEmpty() && !val.isEmpty())
                parsed.charset = val;
            continue;
        }
        if (!rawKey.isEmpty())
            parsed.extraProperties.append(qMakePair(rawKey, val));
    }
    sanitizedOut = kept.join(sep);
}

QString sanitizeAndParseTail(const QString &tail,
                             ParsedJdbcUrl &parsed,
                             QString &kyuubiEngine,
                             QString &kyuubiJdbcType) {
    // Split optional #fragment first.
    const int hashPos = tail.indexOf(QLatin1Char('#'));
    const QString beforeHash = hashPos >= 0 ? tail.left(hashPos) : tail;
    const QString fragment = hashPos >= 0 ? tail.mid(hashPos + 1) : QString{};

    // Find first ? or ; delimiter.
    const int qPos = beforeHash.indexOf(QLatin1Char('?'));
    const int sPos = beforeHash.indexOf(QLatin1Char(';'));
    int splitPos = -1;
    if (qPos >= 0 && sPos >= 0)
        splitPos = qMin(qPos, sPos);
    else if (qPos >= 0)
        splitPos = qPos;
    else if (sPos >= 0)
        splitPos = sPos;

    QString out;
    if (splitPos < 0) {
        out = beforeHash;
    } else {
        out = beforeHash.left(splitPos);
        const QChar delim = beforeHash[splitPos];
        const QString opts = beforeHash.mid(splitPos + 1);
        if (delim == QLatin1Char('?')) {
            const int semiInside = opts.indexOf(QLatin1Char(';'));
            if (semiInside >= 0 && !opts.contains(QLatin1Char('&'))) {
                QString cleanOpts;
                stripAndCollectOptions(opts, QLatin1Char(';'), cleanOpts, parsed, kyuubiEngine, kyuubiJdbcType);
                if (!cleanOpts.isEmpty())
                    out += QLatin1Char('?') + cleanOpts;
            } else {
                const int firstSemi = opts.indexOf(QLatin1Char(';'));
                const QString qPart = firstSemi >= 0 ? opts.left(firstSemi) : opts;
                const QString sPart = firstSemi >= 0 ? opts.mid(firstSemi + 1) : QString{};
                QString cleanQ, cleanS;
                stripAndCollectOptions(qPart, QLatin1Char('&'), cleanQ, parsed, kyuubiEngine, kyuubiJdbcType);
                if (!sPart.isEmpty())
                    stripAndCollectOptions(sPart, QLatin1Char(';'), cleanS, parsed, kyuubiEngine, kyuubiJdbcType);
                if (!cleanQ.isEmpty())
                    out += QLatin1Char('?') + cleanQ;
                if (!cleanS.isEmpty())
                    out += QLatin1Char(';') + cleanS;
            }
        } else {
            const int qInside = opts.indexOf(QLatin1Char('?'));
            const QString sPart = qInside >= 0 ? opts.left(qInside) : opts;
            const QString qPart = qInside >= 0 ? opts.mid(qInside + 1) : QString{};
            QString cleanS, cleanQ;
            stripAndCollectOptions(sPart, QLatin1Char(';'), cleanS, parsed, kyuubiEngine, kyuubiJdbcType);
            if (!qPart.isEmpty())
                stripAndCollectOptions(qPart, QLatin1Char('&'), cleanQ, parsed, kyuubiEngine, kyuubiJdbcType);
            if (!cleanS.isEmpty())
                out += QLatin1Char(';') + cleanS;
            if (!cleanQ.isEmpty())
                out += QLatin1Char('?') + cleanQ;
        }
    }

    if (hashPos >= 0) {
        QString cleanFrag;
        stripAndCollectOptions(fragment, QLatin1Char(';'), cleanFrag, parsed, kyuubiEngine, kyuubiJdbcType);
        if (!cleanFrag.isEmpty())
            out += QLatin1Char('#') + cleanFrag;
    }
    return out;
}

} // namespace

ParsedJdbcUrl parseJdbcConnectionUrl(const QString &rawUrl, DatabaseKind hintKind) {
    ParsedJdbcUrl result;
    const QString trimmed = rawUrl.trimmed();
    const QString decoded = QUrl::fromPercentEncoding(trimmed.toUtf8());
    if (!trimmed.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive) ||
        trimmed.size() < 7 || trimmed.size() > 4096 ||
        decoded.contains(QRegularExpression(QStringLiteral("[\\x00-\\x1f\\x7f]")))) {
        result.error = QStringLiteral("JDBC URL 格式无效，需要以 jdbc: 开头");
        return result;
    }

    const QString afterJdbc = trimmed.mid(5);
    const int colonPos = afterJdbc.indexOf(QLatin1Char(':'));
    if (colonPos <= 0) {
        result.error = QStringLiteral("JDBC URL 缺少协议名，例如 jdbc:kyuubi:// 或 jdbc:mysql://");
        return result;
    }

    result.valid = true;
    result.protocol = afterJdbc.left(colonPos).toLower();
    result.detectedDriver = driverFromJdbcProtocol(result.protocol, hintKind);
    QString rest = afterJdbc.mid(colonPos + 1);
    QString kyuubiEngine, kyuubiJdbcType;

    // SQLite / DuckDB file URLs
    if (result.protocol == QLatin1String("sqlite") || result.protocol == QLatin1String("duckdb")) {
        QString path = rest;
        const int qPos = path.indexOf(QLatin1Char('?'));
        if (qPos >= 0) {
            const QString cleanTail = sanitizeAndParseTail(path.mid(qPos), result, kyuubiEngine, kyuubiJdbcType);
            path = path.left(qPos);
            result.sanitizedUrl = trimmed.left(5 + colonPos + 1) + path + cleanTail;
        } else {
            result.sanitizedUrl = trimmed;
        }
        if (path.startsWith(QLatin1String("file:"), Qt::CaseInsensitive))
            path = path.mid(5);
        if (path.startsWith(QLatin1String("///")))
            path = path.mid(2);
        else if (path.startsWith(QLatin1String("//")))
            path = path.mid(2);
        result.database = path.trimmed();
        result.suggestedName = result.database;
        return result;
    }

    // Oracle thin / oci URLs
    if (result.protocol == QLatin1String("oracle")) {
        const int atPos = rest.indexOf(QLatin1Char('@'));
        QString prefix;
        QString target = rest;
        if (atPos >= 0) {
            const QString beforeAt = rest.left(atPos);
            const int subColon = beforeAt.indexOf(QLatin1Char(':'));
            const QString mode = subColon >= 0 ? beforeAt.left(subColon + 1) : QString{};
            const QString creds = subColon >= 0 ? beforeAt.mid(subColon + 1) : beforeAt;
            if (!creds.isEmpty()) {
                result.hadEmbeddedSecret = true;
                const int slash = creds.indexOf(QLatin1Char('/'));
                if (slash >= 0) {
                    result.user = creds.left(slash).trimmed();
                    result.password = creds.mid(slash + 1);
                } else {
                    result.user = creds.trimmed();
                }
            }
            prefix = mode;
            target = rest.mid(atPos + 1).trimmed();
        }
        result.sanitizedUrl = QStringLiteral("jdbc:oracle:") + prefix + QLatin1Char('@') + target;
        if (target.startsWith(QLatin1String("//"))) {
            const QString addr = target.mid(2);
            const int slash = addr.indexOf(QLatin1Char('/'));
            const QString authority = slash >= 0 ? addr.left(slash) : addr;
            result.multiHost = authority.contains(QLatin1Char(','));
            parseHostPortToken(authority.section(QLatin1Char(','), 0, 0), result.host, result.port);
            if (slash >= 0) {
                const QString tail = addr.mid(slash + 1);
                const QString cleanTail = sanitizeAndParseTail(tail, result, kyuubiEngine, kyuubiJdbcType);
                int endDb = cleanTail.size();
                for (int i = 0; i < int(cleanTail.size()); ++i) {
                    const QChar ch = cleanTail[i];
                    if (ch == QLatin1Char(';') || ch == QLatin1Char('?') || ch == QLatin1Char('#')) {
                        endDb = i;
                        break;
                    }
                }
                result.database = cleanTail.left(endDb).trimmed();
                result.sanitizedUrl = QStringLiteral("jdbc:oracle:") + prefix + QStringLiteral("@//") + authority + QLatin1Char('/') + cleanTail;
            }
        } else {
            static const QRegularExpression oraSid(QStringLiteral("^([^:/]+):(\\d+):([^/?;#]+)"));
            static const QRegularExpression oraSvc(QStringLiteral("^([^:/]+):(\\d+)/([^/?;#]+)"));
            if (const auto m = oraSid.match(target); m.hasMatch()) {
                result.host = m.captured(1);
                result.port = m.captured(2).toInt();
                result.database = m.captured(3);
            } else if (const auto m = oraSvc.match(target); m.hasMatch()) {
                result.host = m.captured(1);
                result.port = m.captured(2).toInt();
                result.database = m.captured(3);
            }
        }
        if (!result.host.isEmpty())
            result.suggestedName = result.database.isEmpty() ? result.host : (result.database + QStringLiteral(" · ") + result.host);
        return result;
    }

    // Standard jdbc:<protocol>://[user[:pass]@]host1[:port1][,host2[:port2]]/[db][;opts][?opts][#frag]
    if (rest.startsWith(QLatin1String("//"))) {
        QString body = rest.mid(2);
        // Find end of authority (first '/', ';', '?', or '#').
        int authEnd = body.size();
        for (int i = 0; i < int(body.size()); ++i) {
            const QChar ch = body[i];
            if (ch == QLatin1Char('/') || ch == QLatin1Char(';') ||
                ch == QLatin1Char('?') || ch == QLatin1Char('#')) {
                authEnd = i;
                break;
            }
        }
        QString authority = body.left(authEnd);
        QString tail = body.mid(authEnd);

        // Strip embedded user:pass@ from authority.
        const int atPos = authority.lastIndexOf(QLatin1Char('@'));
        if (atPos >= 0) {
            result.hadEmbeddedSecret = true;
            const QString userInfo = authority.left(atPos);
            authority = authority.mid(atPos + 1);
            const int colon = userInfo.indexOf(QLatin1Char(':'));
            if (colon >= 0) {
                result.user = QUrl::fromPercentEncoding(userInfo.left(colon).toUtf8());
                result.password = QUrl::fromPercentEncoding(userInfo.mid(colon + 1).toUtf8());
            } else {
                result.user = QUrl::fromPercentEncoding(userInfo.toUtf8());
            }
        }

        result.multiHost = authority.contains(QLatin1Char(','));
        parseHostPortToken(authority.section(QLatin1Char(','), 0, 0), result.host, result.port);

        QString dbPart;
        QString optsPart = tail;
        if (tail.startsWith(QLatin1Char('/'))) {
            const QString afterSlash = tail.mid(1);
            int dbEnd = afterSlash.size();
            for (int i = 0; i < int(afterSlash.size()); ++i) {
                const QChar ch = afterSlash[i];
                if (ch == QLatin1Char(';') || ch == QLatin1Char('?') || ch == QLatin1Char('#')) {
                    dbEnd = i;
                    break;
                }
            }
            dbPart = afterSlash.left(dbEnd);
            result.database = QUrl::fromPercentEncoding(dbPart.toUtf8()).trimmed();
            optsPart = afterSlash.mid(dbEnd);
        }

        const QString cleanOpts = sanitizeAndParseTail(optsPart, result, kyuubiEngine, kyuubiJdbcType);
        result.sanitizedUrl = QStringLiteral("jdbc:") + result.protocol + QStringLiteral("://") + authority;
        if (tail.startsWith(QLatin1Char('/')))
            result.sanitizedUrl += QLatin1Char('/') + dbPart;
        result.sanitizedUrl += cleanOpts;
    } else {
        // Fallback opaque URLs (e.g. jdbc:exa:host:8563, jdbc:phoenix:thin:url=...)
        const QString cleanRest = sanitizeAndParseTail(rest, result, kyuubiEngine, kyuubiJdbcType);
        result.sanitizedUrl = QStringLiteral("jdbc:") + result.protocol + QLatin1Char(':') + cleanRest;
    }

    if (!kyuubiEngine.isEmpty()) {
        const QString mapped = kyuubiDialectKeyFromEngine(kyuubiEngine, kyuubiJdbcType);
        if (!mapped.isEmpty())
            result.sqlDialectOverride = mapped;
    }
    if (!result.host.isEmpty()) {
        result.suggestedName = result.database.isEmpty()
                                   ? result.host
                                   : (result.database + QStringLiteral(" · ") + result.host);
    }
    return result;
}

bool supportsDirectJdbcUrlMode(DatabaseKind kind) {
    if (isManualJdbc(kind) || isHiveThrift(kind) || isTrinoFamily(kind) || isInterSystems(kind))
        return true;
    static constexpr DatabaseKind kDirectKinds[] = {
        DatabaseKind::Dameng, DatabaseKind::Db2, DatabaseKind::OpenGauss,
        DatabaseKind::GaussDb, DatabaseKind::Kingbase, DatabaseKind::UxDb,
        DatabaseKind::Ignite2,
    };
    for (int i = 0; i < int(sizeof(kDirectKinds) / sizeof(kDirectKinds[0])); ++i) {
        if (kDirectKinds[i] == kind)
            return true;
    }
    return false;
}

QString formatPostgresClusterEndpoints(const QString &rawHost, int defaultPort) {
    const auto failInvalid = [] {
        throw std::runtime_error("数据库主机名或 IP 地址无效");
    };
    if (defaultPort < 1 || defaultPort > 65535)
        failInvalid();
    const QString trimmedAll = rawHost.trimmed();
    if (trimmedAll.isEmpty())
        failInvalid();
    static const QRegularExpression validHostname(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    const QStringList rawTokens = trimmedAll.split(QLatin1Char(','), Qt::KeepEmptyParts);
    QStringList formatted;
    formatted.reserve(int(rawTokens.size()));
    for (const QString &rawToken : rawTokens) {
        const QString token = rawToken.trimmed();
        if (token.isEmpty())
            failInvalid();
        QString host;
        int port = defaultPort;
        bool isIpv6 = false;
        if (token.startsWith(QLatin1Char('['))) {
            const int closeIdx = token.indexOf(QLatin1Char(']'));
            if (closeIdx <= 1)
                failInvalid();
            host = token.mid(1, closeIdx - 1);
            if (QHostAddress(host).protocol() != QAbstractSocket::IPv6Protocol || host.contains(QLatin1Char('%')))
                failInvalid();
            isIpv6 = true;
            if (closeIdx + 1 < int(token.size())) {
                if (token[closeIdx + 1] != QLatin1Char(':'))
                    failInvalid();
                bool ok = false;
                port = token.mid(closeIdx + 2).toInt(&ok);
                if (!ok || port < 1 || port > 65535)
                    failInvalid();
            }
        } else if (int(rawTokens.size()) == 1 &&
                   QHostAddress(token).protocol() == QAbstractSocket::IPv6Protocol) {
            if (token.contains(QLatin1Char('%')))
                failInvalid();
            host = token;
            isIpv6 = true;
        } else {
            const int colonIdx = token.lastIndexOf(QLatin1Char(':'));
            if (colonIdx > 0 && token.indexOf(QLatin1Char(':')) == colonIdx) {
                host = token.left(colonIdx).trimmed();
                bool ok = false;
                port = token.mid(colonIdx + 1).toInt(&ok);
                if (!ok || port < 1 || port > 65535)
                    failInvalid();
            } else {
                host = token;
            }
            if (!validHostname.match(host).hasMatch())
                failInvalid();
        }
        formatted.append((isIpv6 ? (QLatin1Char('[') + host + QLatin1Char(']')) : host) +
                         QLatin1Char(':') + QString::number(port));
    }
    return formatted.join(QLatin1Char(','));
}

QString rewritePostgresJdbcUrlDatabase(const QString &jdbcUrl, const QString &database) {
    const QString trimmed = jdbcUrl.trimmed();
    if (trimmed.isEmpty() || database.isEmpty())
        return jdbcUrl;
    const int schemeSep = trimmed.indexOf(QLatin1String("://"));
    if (schemeSep < 0)
        return jdbcUrl;
    const int authorityStart = schemeSep + 3;
    int authorityEnd = int(trimmed.size());
    for (int i = authorityStart; i < int(trimmed.size()); ++i) {
        const QChar ch = trimmed[i];
        if (ch == QLatin1Char('/') || ch == QLatin1Char('?') ||
            ch == QLatin1Char(';') || ch == QLatin1Char('#')) {
            authorityEnd = i;
            break;
        }
    }
    const QString encoded = QString::fromLatin1(QUrl::toPercentEncoding(database));
    if (authorityEnd < int(trimmed.size()) && trimmed[authorityEnd] == QLatin1Char('/')) {
        int pathEnd = int(trimmed.size());
        for (int i = authorityEnd + 1; i < int(trimmed.size()); ++i) {
            const QChar ch = trimmed[i];
            if (ch == QLatin1Char('?') || ch == QLatin1Char(';') || ch == QLatin1Char('#')) {
                pathEnd = i;
                break;
            }
        }
        return trimmed.left(authorityEnd) + QLatin1Char('/') + encoded + trimmed.mid(pathEnd);
    }
    return trimmed.left(authorityEnd) + QLatin1Char('/') + encoded + trimmed.mid(authorityEnd);
}

QString validateDirectJdbcUrl(const QString &rawUrl) {
    const QString url = rawUrl.trimmed();
    const QString decoded = QUrl::fromPercentEncoding(url.toUtf8());
    if (!url.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive) ||
        url.size() < 7 || url.size() > 4096 ||
        decoded.contains(QRegularExpression(QStringLiteral("[\\x00-\\x1f\\x7f]")))) {
        return QStringLiteral("请填写 JDBC URL");
    }
    static const QRegularExpression secrets(
        R"((?i)(?:[?;&,:({\[]\s*(?:user(?:name)?|uid|pwd|password|passwd|(?:access|oauth|auth|refresh)[_-]?token|token|api[_-]?key|secret|client[_-]?secret|private[_-]?key)\s*=)|(?://[^/?#;]*@))");
    if (secrets.match(decoded).hasMatch())
        return QStringLiteral("请在独立的凭据字段填写账号、密码或令牌");
    return {};
}

} // namespace quesail
