// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cassandra_connection_options.hpp"

#include "quesail/i18n.hpp"
#include <QHostAddress>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QString stripIpv6Brackets(const QString &raw) {
    QString host = raw.trimmed();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() >= 2)
        host = host.mid(1, host.size() - 2);
    return host;
}

bool isValidCassandraHost(const QString &raw) {
    const QString host = stripIpv6Brackets(raw);
    if (host.isEmpty() || host.contains(QLatin1Char('%')) || host.size() > 255)
        return false;
    const QHostAddress ip(host);
    if (!ip.isNull())
        return true;
    static const QRegularExpression dns(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    return dns.match(host).hasMatch();
}

} // namespace

QStringList cassandraConsistencyLevels() {
    return QStringList{
        QStringLiteral("LOCAL_ONE"),
        QStringLiteral("ONE"),
        QStringLiteral("TWO"),
        QStringLiteral("THREE"),
        QStringLiteral("QUORUM"),
        QStringLiteral("ALL"),
        QStringLiteral("LOCAL_QUORUM"),
        QStringLiteral("EACH_QUORUM"),
        QStringLiteral("SERIAL"),
        QStringLiteral("LOCAL_SERIAL"),
        QStringLiteral("ANY"),
    };
}

bool isValidCassandraConsistency(const QString &value) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty())
        return true;
    return cassandraConsistencyLevels().contains(trimmed, Qt::CaseInsensitive);
}

QStringList parseCassandraContactPoints(const QString &primaryHost, const QString &extraHosts) {
    static const QRegularExpression sep(QStringLiteral("[,;\\r\\n]+"));
    QStringList out;
    QSet<QString> seen;
    const auto addRaw = [&](const QString &raw) {
        const QStringList parts = raw.split(sep, Qt::SkipEmptyParts);
        for (const QString &part : parts) {
            const QString cleaned = stripIpv6Brackets(part);
            if (cleaned.isEmpty() || seen.contains(cleaned))
                continue;
            seen.insert(cleaned);
            out.append(cleaned);
        }
    };
    addRaw(primaryHost);
    addRaw(extraHosts);
    return out;
}

void writeCassandraConnectionOptions(const ConnectionProfile &profile, QJsonObject &out) {
    if (!profile.cassandraContactPoints.isEmpty())
        out.insert(QStringLiteral("cassandraContactPoints"), profile.cassandraContactPoints);
    if (!profile.cassandraLocalDc.isEmpty())
        out.insert(QStringLiteral("cassandraLocalDc"), profile.cassandraLocalDc);
    if (!profile.cassandraSecureBundle.isEmpty())
        out.insert(QStringLiteral("cassandraSecureBundle"), profile.cassandraSecureBundle);
}

void readCassandraConnectionOptions(ConnectionProfile &profile, const QJsonObject &value) {
    profile.cassandraContactPoints = value.value(QStringLiteral("cassandraContactPoints")).toString().trimmed();
    profile.cassandraLocalDc = value.value(QStringLiteral("cassandraLocalDc")).toString().trimmed();
    profile.cassandraSecureBundle = value.value(QStringLiteral("cassandraSecureBundle")).toString().trimmed();
}

void validateCassandraConnectionProfile(const ConnectionProfile &p) {
    const QString bundle = p.cassandraSecureBundle.trimmed();
    if (!bundle.isEmpty()) {
        if (bundle.size() > 4096 || bundle.contains(QChar(0)) ||
            !bundle.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive))
            fail(QStringLiteral("Cassandra 安全连接包须为有效的 .zip 文件路径"));
    } else {
        if (!isValidCassandraHost(p.host) || p.port < 1 || p.port > 65535)
            fail(QStringLiteral("请输入有效的 Cassandra 主机和端口"));
    }
    if (p.cassandraContactPoints.size() > 4096 || p.cassandraContactPoints.contains(QChar(0)))
        fail(QStringLiteral("Cassandra 节点列表无效"));
    if (bundle.isEmpty() && !p.cassandraContactPoints.trimmed().isEmpty()) {
        const QStringList hosts = parseCassandraContactPoints(p.host, p.cassandraContactPoints);
        if (hosts.isEmpty() || hosts.size() > 64)
            fail(QStringLiteral("Cassandra 联系节点数量须在 1 到 64 个之间"));
        for (const QString &entry : hosts) {
            if (!isValidCassandraHost(entry))
                fail(quesail::trText(QStringLiteral("Cassandra 节点地址无效: %1")).arg(entry));
        }
    }
    if (p.cassandraLocalDc.size() > 128 || p.cassandraLocalDc.contains(QChar(0)))
        fail(QStringLiteral("Cassandra LocalDC 名称无效"));
    if (!isValidCassandraConsistency(p.cassandraConsistency))
        fail(QStringLiteral("Cassandra 一致性级别无效"));
    if (p.tls) {
        const bool hasCert = !p.ssl.certificateFile.trimmed().isEmpty();
        const bool hasKey = !p.ssl.keyFile.trimmed().isEmpty();
        if (hasCert != hasKey)
            fail(QStringLiteral("Cassandra mTLS 需要同时提供客户端证书和私钥文件"));
        if (p.ssh.enabled || !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty())
            fail(QStringLiteral("Cassandra TLS 不支持同时启用 SSH 隧道或自定义加密套件/协议版本"));
    }
    if (p.readOnly)
        fail(QStringLiteral("请使用 Cassandra 授权的只读角色"));
}

} // namespace quesail
