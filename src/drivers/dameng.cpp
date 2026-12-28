#include "quesail/driver_packages.hpp"
#include "jdbc_bridge.hpp"
#include <QFileInfo>
#include <QHostAddress>
#include <QRegularExpression>

namespace quesail {

std::unique_ptr<Database> connectDameng(const ConnectionProfile& profile) {
    const QString directUrl = profile.jdbcConnectionUrl.trimmed();
    QString host;
    int port = profile.transportPort ? profile.transportPort : profile.port;
    if (directUrl.isEmpty()) {
        host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        if (host.startsWith('[') && host.endsWith(']'))
            host = host.mid(1, host.size() - 2);
        if (QHostAddress(host).protocol() == QAbstractSocket::IPv6Protocol && !host.contains('%')) {
            host = "[" + host + "]";
        } else {
            static const QRegularExpression hostName(QStringLiteral("^[A-Za-z0-9_.-]+$"));
            if (!hostName.match(host).hasMatch())
                throw std::runtime_error("达梦主机名或 IP 地址无效");
        }
    }
    JdbcConnectionSpec spec;
    spec.driverJar = QFileInfo(jdbcJarPath(profile.driver, profile.jdbcDriverJar)).absoluteFilePath();
    spec.driverClass = "dm.jdbc.driver.DmDriver";
    // A timed-out vendor cancellation may require terminating the JDBC helper.
    spec.isolatedProcess = true;
    spec.url = directUrl.isEmpty() ? QString("jdbc:dm://%1:%2").arg(host).arg(port) : directUrl;
    spec.properties = {{"user", profile.user}, {"password", profile.password},
                       {"connectTimeout", QString::number(profile.advanced.connectTimeout * 1000)},
                       {"socketTimeout", QString::number(profile.advanced.readTimeout * 1000)},
                       {"appName", "Quesail"},
                       {"autoReconnect", "0"}};
    if (profile.tls) {
        spec.properties.insert("sslFilesPath", QFileInfo(profile.ssl.damengKeystoreDirectory).absoluteFilePath());
        spec.properties.insert("sslKeystorePass", profile.ssl.damengKeystorePassword.isEmpty()
            ? QStringLiteral("changeit") : profile.ssl.damengKeystorePassword);
        spec.verification = profile.readOnly
            ? JdbcTransportVerification::DamengTlsReadOnly
            : JdbcTransportVerification::DamengTls;
    } else if (profile.readOnly) {
        spec.verification = JdbcTransportVerification::DamengReadOnly;
    }
    spec.scriptDialect = sql::Dialect::Oracle;
    spec.connectTimeout = profile.advanced.connectTimeout;
    spec.readTimeout = profile.advanced.readTimeout;
    if (!profile.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(profile.advanced.extraOptions)) {
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
        }
    }
    applyJdbcProxyOptions(spec, profile);
    return connectJdbc(spec);
}

}
