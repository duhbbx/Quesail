#include "quesail/cluster_endpoints.hpp"
#include "quesail/driver_packages.hpp"
#include "jdbc_bridge.hpp"
#include <QFileInfo>

namespace quesail {

std::unique_ptr<Database> connectDameng(const ConnectionProfile& profile) {
    JdbcConnectionSpec spec;
    spec.driverJar = QFileInfo(jdbcJarPath(profile.driver, profile.jdbcDriverJar)).absoluteFilePath();
    spec.driverClass = "dm.jdbc.driver.DmDriver";
    // A timed-out vendor cancellation may require terminating the JDBC helper.
    spec.isolatedProcess = true;
    spec.url = buildDamengJdbcUrl(profile);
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
