#include "quesail/cluster_endpoints.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/catalog.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/session_reconnect.hpp"
#include "jdbc_bridge.hpp"
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QRegularExpression>
#include <QUrl>
#include <stdexcept>

namespace quesail {
namespace {
struct VendorDriver {
    DatabaseKind kind;
    const char* name;
    const char* protocol;
};
constexpr VendorDriver vendors[] = {
    {DatabaseKind::Spanner, "com.google.cloud.spanner.jdbc.JdbcDriver", "cloudspanner"},
    {DatabaseKind::SpannerPostgres, "com.google.cloud.spanner.jdbc.JdbcDriver", "cloudspanner"},
    {DatabaseKind::Iris, "com.intersystems.jdbc.IRISDriver", "IRIS"},
    {DatabaseKind::Cache, "com.intersys.jdbc.CacheDriver", "Cache"},
    {DatabaseKind::Neo4j, "org.neo4j.jdbc.Neo4jDriver", "neo4j"},
    {DatabaseKind::Memgraph, "org.neo4j.jdbc.Neo4jDriver", "neo4j"},
    {DatabaseKind::OpenGauss, "org.opengauss.Driver", "opengauss"},
    {DatabaseKind::Hive, "org.apache.hive.jdbc.HiveDriver", "hive2"},
    {DatabaseKind::SparkSql, "org.apache.hive.jdbc.HiveDriver", "hive2"},
    {DatabaseKind::Ignite2, "org.apache.ignite.IgniteJdbcThinDriver", "ignite:thin"},
    {DatabaseKind::Access, "net.ucanaccess.jdbc.UcanaccessDriver", "ucanaccess"},
    {DatabaseKind::H2, "org.h2.Driver", "h2:tcp"},
    {DatabaseKind::Kingbase, "com.kingbase8.Driver", "kingbase8"},
    {DatabaseKind::UxDb, "com.uxsino.uxdb.Driver", "uxdb"},
    {DatabaseKind::GaussDb, "com.huawei.gaussdb.jdbc.Driver", "gaussdb"},
    {DatabaseKind::Trino, "io.trino.jdbc.TrinoDriver", "trino"},
    {DatabaseKind::PrestoSql, "io.prestosql.jdbc.PrestoDriver", "presto"},
    {DatabaseKind::Db2, "com.ibm.db2.jcc.DB2Driver", "db2"},
};

QString serverEndpoint(const ConnectionProfile& p) {
    auto host = p.transportHost.isEmpty() ? p.host : p.transportHost;
    if (host.startsWith('[') && host.endsWith(']'))
        host = host.mid(1, host.size() - 2);
    if (QHostAddress(host).protocol() == QAbstractSocket::IPv6Protocol && !host.contains('%'))
        host = '[' + host + ']';
    else if (!QRegularExpression("^[A-Za-z0-9_.-]+$").match(host).hasMatch())
        throw std::runtime_error("数据库主机名或 IP 地址无效");
    return host + ':' + QString::number(p.transportPort ? p.transportPort : p.port);
}
}

void applyJdbcProxyOptions(JdbcConnectionSpec& spec, const ConnectionProfile& p) {
    if (p.proxy.type == ConnectionProxyType::None)
        return;
    validateConnectionProxy(p);
    spec.isolatedProcess = true;
    const QString host = p.proxy.host.trimmed();
    const QString port = QString::number(p.proxy.port);
    if (p.proxy.type == ConnectionProxyType::Http) {
        spec.vmOptions << ("-Dhttp.proxyHost=" + host)
                       << ("-Dhttp.proxyPort=" + port)
                       << ("-Dhttps.proxyHost=" + host)
                       << ("-Dhttps.proxyPort=" + port);
        if (p.driver == DatabaseKind::Snowflake) {
            spec.properties.insert(QStringLiteral("useProxy"), QStringLiteral("true"));
            spec.properties.insert(QStringLiteral("proxyHost"), host);
            spec.properties.insert(QStringLiteral("proxyPort"), port);
            if (!p.proxy.user.isEmpty())
                spec.properties.insert(QStringLiteral("proxyUser"), p.proxy.user);
            if (!p.proxy.password.isEmpty())
                spec.properties.insert(QStringLiteral("proxyPassword"), p.proxy.password);
        }
    } else if (p.proxy.type == ConnectionProxyType::Socks5) {
        spec.vmOptions << ("-DsocksProxyHost=" + host)
                       << ("-DsocksProxyPort=" + port);
    }
    if (!p.proxy.user.isEmpty() || !p.proxy.password.isEmpty()) {
        spec.properties.insert(QStringLiteral("__quesail.proxyUser"), p.proxy.user);
        spec.properties.insert(QStringLiteral("__quesail.proxyPassword"), p.proxy.password);
    }
}

void applyCloudKerberosProperties(JdbcConnectionSpec& spec, const ConnectionProfile& p) {
    if (p.cloudAuth.provider != CloudAuthProvider::KerberosGssapi)
        return;
    spec.isolatedProcess = true;
    spec.properties.insert(QStringLiteral("cloudAuthProvider"), QStringLiteral("kerberos-gssapi"));
    if (!p.cloudAuth.krb5ConfigPath.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("krb5ConfigPath"), p.cloudAuth.krb5ConfigPath.trimmed());
    if (!p.cloudAuth.kerberosPrincipal.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("kerberosPrincipal"), p.cloudAuth.kerberosPrincipal.trimmed());
    if (!p.cloudAuth.kerberosKeytabPath.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("kerberosKeytab"), p.cloudAuth.kerberosKeytabPath.trimmed());
    if (!p.cloudAuth.kerberosServiceName.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("kerberosServiceName"), p.cloudAuth.kerberosServiceName.trimmed());
    spec.properties.insert(QStringLiteral("useTicketCache"),
        p.cloudAuth.kerberosUseTicketCache ? QStringLiteral("true") : QStringLiteral("false"));
    if (p.password.isEmpty())
        spec.properties.remove(QStringLiteral("password"));
}

static std::unique_ptr<Database> connectJdbcProductImpl(const ConnectionProfile& p,
                                                        bool isolatedProcess,
                                                        const QMap<QString, QString>& extraProps) {
    if (isManualJdbc(p.driver)) {
        JdbcConnectionSpec spec;
        spec.isolatedProcess = true;
        spec.genericJdbc = isGenericJdbc(p.driver);
        const auto resolvedJar = jdbcJarPath(p.driver, p.jdbcDriverJar);
        spec.driverJar = resolvedJar.isEmpty() ? QString{} : QFileInfo(resolvedJar).absoluteFilePath();
        spec.driverClass = p.jdbcDriverClass;
        if (p.driver == DatabaseKind::Kyuubi &&
            (spec.driverClass.isEmpty() || spec.driverClass == QStringLiteral("org.apache.hive.jdbc.HiveDriver")) &&
            QFileInfo(spec.driverJar).fileName().startsWith(QStringLiteral("kyuubi-hive-jdbc-shaded"), Qt::CaseInsensitive)) {
            spec.driverClass = QStringLiteral("org.apache.kyuubi.jdbc.KyuubiHiveDriver");
        }
        spec.url = p.jdbcConnectionUrl.trimmed();
        spec.properties = {{"user",p.user},{"password",p.password}};
        if (p.driver == DatabaseKind::DatabricksSql && !p.password.isEmpty()) {
            spec.properties["UID"] = p.user.isEmpty() ? QString("token") : p.user;
            spec.properties["PWD"] = p.password;
        }
        if(p.driver==DatabaseKind::Derby && spec.url.startsWith("jdbc:derby://",Qt::CaseInsensitive) && !spec.url.contains("retrieveMessageText=",Qt::CaseInsensitive))
            spec.properties["retrieveMessageText"]="false";
        if (p.driver == DatabaseKind::Snowflake) {
            for (const auto& prop : buildSnowflakeJdbcAuthProperties(p))
                spec.properties.insert(prop.first, prop.second);
            if (snowflakeUsesExternalAuth(p))
                spec.properties.remove(QStringLiteral("password"));
        }
        applyJdbcProxyOptions(spec, p);
        applyCloudKerberosProperties(spec, p);
        spec.scriptDialect = connectionScriptDialect(p);
        spec.connectTimeout = p.advanced.connectTimeout;
        spec.readTimeout = p.advanced.readTimeout;
        spec.supportsTransactions = p.driver==DatabaseKind::H2Legacy || p.driver==DatabaseKind::XuguDb || p.driver==DatabaseKind::SunDb || p.driver==DatabaseKind::Oscar || p.driver==DatabaseKind::SapHana || p.driver==DatabaseKind::Redshift || p.driver==DatabaseKind::MogDb ||
            p.driver==DatabaseKind::Informix || p.driver==DatabaseKind::GBase8s || p.driver==DatabaseKind::HsqlDb ||
            p.driver==DatabaseKind::Derby || p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql ||
            p.driver==DatabaseKind::Exasol || p.driver==DatabaseKind::Teradata || p.driver==DatabaseKind::Vertica ||
            p.driver==DatabaseKind::Phoenix;
        auto mergeExtra = [&] {
            applyJdbcKeepAliveProperties(p.driver, p, spec.properties, spec.url);
            if (!p.advanced.extraOptions.trimmed().isEmpty()) {
                for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
                    if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                        entry.first.compare("password", Qt::CaseInsensitive) != 0)
                        spec.properties.insert(entry.first, entry.second);
            }
        };
        if (p.driver==DatabaseKind::GBase8a && !p.database.isEmpty()) {
            const QRegularExpression address(R"(^(jdbc:gbase://[^/?]+)(?:/[^?]*)?(\?.*)?$)",
                QRegularExpression::CaseInsensitiveOption);
            const auto match=address.match(spec.url);
            if (!match.hasMatch() || p.database.contains(QChar::Null) || p.database.size()>128)
                throw std::runtime_error("无法在 GBase 8a JDBC 地址中安全切换数据库。");
            spec.url=match.captured(1)+"/"+QString::fromLatin1(QUrl::toPercentEncoding(p.database))+match.captured(2);
            mergeExtra();
            auto db=connectJdbc(spec);
            const auto actual=db->execute("SELECT DATABASE()",{2,8192,2048},cancellation());
            if (!actual.error.isEmpty()) throw std::runtime_error(actual.error.toStdString());
            if (actual.rows.size()!=1 || actual.rows.front().value(0).toString()!=p.database)
                throw std::runtime_error("GBase 8a JDBC 会话未进入所选数据库。");
            return db;
        }
        if (p.driver==DatabaseKind::Teradata && !p.database.isEmpty()) {
            if (p.database.size()>128 || p.database.contains(QChar::Null))
                throw std::runtime_error("数据库名称无效。");
            mergeExtra();
            auto db=connectJdbc(spec);
            const auto selected=db->execute("DATABASE "+quoteIdentifier(p.database,p.driver),{},cancellation());
            if (!selected.error.isEmpty()) throw std::runtime_error(selected.error.toStdString());
            return db;
        }
        if ((p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql) && !p.database.isEmpty()) {
            const bool databricks=p.driver==DatabaseKind::DatabricksSql;
            if (p.database.size()>255 || p.database.contains(QChar(0)))
                throw std::runtime_error("数据库或 Catalog 名称无效。");
            mergeExtra();
            auto db=connectJdbc(spec);
            const auto token=cancellation();
            const auto selected=db->execute(QString(databricks ? "USE CATALOG " : "USE DATABASE ")+quoteIdentifier(p.database,p.driver),{},token);
            if (!selected.error.isEmpty()) throw std::runtime_error(selected.error.toStdString());
            const auto actual=db->execute(databricks ? "SELECT current_catalog()" : "SELECT CURRENT_DATABASE()",{2,8192,2048},token);
            if (!actual.error.isEmpty()) throw std::runtime_error(actual.error.toStdString());
            if (actual.rows.size()!=1 || actual.rows.value(0).value(0).toString().compare(
                    p.database,databricks ? Qt::CaseInsensitive : Qt::CaseSensitive)!=0)
                throw std::runtime_error("当前会话连接到了不同的数据库或 Catalog。");
            return db;
        }
        mergeExtra();
        return connectJdbc(spec);
    }
    const VendorDriver* vendor = nullptr;
    for (const auto& candidate : vendors)
        if (candidate.kind == p.driver)
            vendor = &candidate;
    if (!vendor)
        throw std::runtime_error("此数据库未配置 JDBC 驱动");
    JdbcConnectionSpec spec;
    spec.isolatedProcess=isolatedProcess || isTrinoFamily(p.driver);
    spec.driverJar = QFileInfo(jdbcJarPath(p.driver,p.jdbcDriverJar)).absoluteFilePath();
    const bool gaussOpenDriver = p.driver == DatabaseKind::GaussDb &&
        QFileInfo(jdbcJarPath(p.driver,p.jdbcDriverJar)).fileName().startsWith("opengaussjdbc", Qt::CaseInsensitive);
    spec.driverClass = QString::fromLatin1(gaussOpenDriver ? "com.huawei.opengauss.jdbc.Driver" : vendor->name);
    spec.properties = {{"user", p.user}, {"password", p.password}};
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    // UXDB's extended-query JDBC parser splits package members at semicolons.
    // Let its server parse complete PL/SQL definitions as the vendor CLI does.
    if (p.driver == DatabaseKind::UxDb)
        spec.properties.insert("preferQueryMode", "simple");

    const QString directUrl = supportsDirectJdbcUrlMode(p.driver) ? p.jdbcConnectionUrl.trimmed() : QString{};
    if (!directUrl.isEmpty()) {
        spec.isolatedProcess = true;
        spec.url = (usesPostgresCompatibleSql(p.driver) && !p.database.isEmpty())
            ? rewritePostgresJdbcUrlDatabase(directUrl, p.database) : directUrl;
        spec.supportsTransactions = !isHiveThrift(p.driver) && !isTrinoFamily(p.driver) && p.driver != DatabaseKind::Neo4j && p.driver != DatabaseKind::Memgraph;
        if (usesPostgresCompatibleSql(p.driver)) {
            spec.properties.insert("connectTimeout", QString::number(p.advanced.connectTimeout));
            spec.properties.insert("socketTimeout", QString::number(p.advanced.readTimeout));
        }
        if (isHiveThrift(p.driver)) {
            spec.cancelGraceMs = 8000;
            spec.expectedProduct = p.driver == DatabaseKind::Hive ? "Apache Hive" : "Spark SQL";
            if (!p.hivePrincipal.isEmpty()) {
                spec.javaExecutable = p.hiveJava;
                spec.vmOptions = QStringList{QStringLiteral("-Djavax.security.auth.useSubjectCredsOnly=false")};
                if (!p.hiveKrb5Config.isEmpty())
                    spec.vmOptions << "-Djava.security.krb5.conf=" + QFileInfo(p.hiveKrb5Config).absoluteFilePath();
            }
        } else if (isTrinoFamily(p.driver)) {
            if (p.password.isEmpty()) spec.properties.remove("password");
            spec.properties.insert("source", "Quesail");
        }
    } else if (isSpanner(p.driver)) {
        spec.isolatedProcess = true;
        spec.url = "jdbc:cloudspanner://" + serverEndpoint(p) + '/' + p.database;
        spec.properties = {{"usePlainText",p.tls ? "false" : "true"},{"autoConfigEmulator","false"}};
        spec.verification = p.driver == DatabaseKind::SpannerPostgres
            ? JdbcTransportVerification::SpannerPostgres : JdbcTransportVerification::SpannerGoogleSql;
    } else if (isInterSystems(p.driver)) {
        spec.isolatedProcess = true;
        spec.url = QString("jdbc:%1://%2/%3").arg(QString::fromLatin1(vendor->protocol),serverEndpoint(p),p.database);
        spec.expectedProduct = p.driver == DatabaseKind::Iris ? "InterSystems IRIS" : "Caché";
        spec.javaExecutable = p.driver == DatabaseKind::Cache ? p.cacheJava : QString{};
    } else if (p.driver == DatabaseKind::Neo4j || p.driver == DatabaseKind::Memgraph) {
        spec.isolatedProcess = true;
        spec.supportsTransactions = false;
        spec.url = (p.tls ? "jdbc:neo4j+s://" : "jdbc:neo4j://") + serverEndpoint(p);
        if (!p.database.isEmpty()) spec.url += '/' + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
        if (p.user.isEmpty()) spec.properties = {{"authScheme","none"}};
        spec.properties.insert("enableSQLTranslation","false");
        if (p.readOnly) spec.verification = JdbcTransportVerification::Neo4jReadOnly;
    } else if (isHiveThrift(p.driver)) {
        spec.isolatedProcess = true;
        spec.supportsTransactions = false;
        // Hive JDBC dispatches cancellation after the active Thrift status poll returns.
        spec.cancelGraceMs = 8000;
        spec.expectedProduct = p.driver == DatabaseKind::Hive ? "Apache Hive" : "Spark SQL";
        const auto schema=p.driver==DatabaseKind::SparkSql && !p.sparkJdbcSchema.isNull() ? p.sparkJdbcSchema : p.database;
        spec.url = "jdbc:hive2://" + serverEndpoint(p) + '/' + (schema.isEmpty() ? QString("default") : schema);
        if (!p.hiveHttpPath.isEmpty()) spec.url += ";transportMode=http;httpPath=" + p.hiveHttpPath;
        if (!p.hivePrincipal.isEmpty()) {
            spec.url += ";principal=" + p.hivePrincipal;
            spec.javaExecutable = p.hiveJava;
            spec.vmOptions = QStringList{QStringLiteral("-Djavax.security.auth.useSubjectCredsOnly=false")};
            if (!p.hiveKrb5Config.isEmpty())
                spec.vmOptions << "-Djava.security.krb5.conf=" + QFileInfo(p.hiveKrb5Config).absoluteFilePath();
        }
    } else if (p.driver == DatabaseKind::Ignite2) {
        spec.isolatedProcess = true;
        spec.url = "jdbc:ignite:thin://" + serverEndpoint(p);
        if (!p.database.isEmpty()) spec.url += '/' + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
        if (p.user.isEmpty()) spec.properties.remove("user");
        if (p.password.isEmpty()) spec.properties.remove("password");
        spec.properties.insert("connectionTimeout",QString::number(1000*p.advanced.connectTimeout));
    } else if (p.driver == DatabaseKind::Access) {
        const auto path=QFileInfo(p.database).canonicalFilePath();
        if (path.isEmpty() || path.contains(';') || path.contains(QChar(0)) || path.startsWith("//"))
            throw std::runtime_error("需选择有效的本地 Access 文件路径。");
        spec.url = "jdbc:ucanaccess://" + path;
        spec.isolatedProcess = true;
        spec.verification = p.readOnly ? JdbcTransportVerification::AccessReadOnly : JdbcTransportVerification::AccessWritable;
        spec.properties = {{"immediatelyRelease","true"},{"allowRemoteLinks","false"}};
    } else if (isTrinoFamily(p.driver)) {
        spec.url = QString("jdbc:%1://%2").arg(QString::fromLatin1(vendor->protocol),serverEndpoint(p));
        if (!p.database.isEmpty()) spec.url += '/' + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
        if (p.password.isEmpty()) spec.properties.remove("password");
        spec.properties.insert("SSL", p.tls ? "true" : "false");
        spec.properties.insert("source", "Quesail");
        if (p.tls) {
            spec.properties.insert("SSLVerification", "FULL");
            if (!p.ssl.caFile.isEmpty()) spec.properties.insert("SSLTrustStorePath", p.ssl.caFile);
        }
    } else if (p.driver == DatabaseKind::H2 && p.h2File) {
        const auto path = QFileInfo(p.database).absoluteFilePath();
        if (path.contains(QChar(0)) || path.contains(';') || path.contains('\\'))
            throw std::runtime_error("H2 文件路径不能包含 JDBC 选项分隔符");
        spec.url = "jdbc:h2:file:" + path.left(path.size() - 6) + ";IFEXISTS=TRUE;AUTO_SERVER=TRUE";
    } else {
        const bool clusterHost = (p.driver == DatabaseKind::OpenGauss || p.driver == DatabaseKind::GaussDb ||
                                  p.driver == DatabaseKind::MogDb || p.driver == DatabaseKind::Kingbase ||
                                  p.driver == DatabaseKind::Vastbase || p.driver == DatabaseKind::HighGo ||
                                  p.driver == DatabaseKind::UxDb || p.driver == DatabaseKind::IvorySql ||
                                  p.driver == DatabaseKind::Cloudberry || p.driver == DatabaseKind::OpenTenBase ||
                                  p.driver == DatabaseKind::GBase8c || p.driver == DatabaseKind::YashanDb) &&
            p.transportHost.isEmpty() && p.host.contains(QLatin1Char(','));
        const auto endpoint = clusterHost
            ? formatPostgresClusterEndpoints(p.host, p.transportPort ? p.transportPort : p.port)
            : serverEndpoint(p);
        if (p.driver == DatabaseKind::H2) {
            const auto name = p.database;
            if (name.contains(QChar(0)) || name.contains(';') || name.contains('\\'))
                throw std::runtime_error("H2 数据库路径不能包含 JDBC 选项分隔符");
            spec.url = "jdbc:h2:tcp://" + endpoint + '/' + name + ";IFEXISTS=TRUE";
        } else {
            const auto encoded = QUrl::toPercentEncoding(p.database);
            if (p.driver == DatabaseKind::Db2 && encoded != p.database.toUtf8())
                throw std::runtime_error("Db2 数据库名称包含不支持的字符");
            spec.url = QString("jdbc:%1://%2/%3").arg(QString::fromLatin1(gaussOpenDriver ? "opengauss" : vendor->protocol), endpoint,
                                                       QString::fromLatin1(encoded));
            if (usesPostgresCompatibleSql(p.driver)) {
                spec.properties.insert("connectTimeout", QString::number(p.advanced.connectTimeout));
                spec.properties.insert("socketTimeout", QString::number(p.advanced.readTimeout));
                if (!p.tls) {
                    spec.properties.insert("sslmode", "disable");
                } else {
                    const char* sslMode = p.ssl.verification == SslVerification::Identity ? "verify-full"
                        : p.ssl.verification == SslVerification::CertificateAuthority ? "verify-ca" : "require";
                    spec.properties.insert("sslmode", QString::fromLatin1(sslMode));
                    if (!p.ssl.caFile.isEmpty()) spec.properties.insert("sslrootcert", p.ssl.caFile);
                    if (!p.ssl.certificateFile.isEmpty()) spec.properties.insert("sslcert", p.ssl.certificateFile);
                    if (!p.ssl.keyFile.isEmpty()) spec.properties.insert("sslkey", p.ssl.keyFile);
                }
            }
        }
    }
    applyJdbcKeepAliveProperties(p.driver, p, spec.properties, spec.url);
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    if (p.driver != DatabaseKind::Access)
        applyJdbcProxyOptions(spec, p);
        applyCloudKerberosProperties(spec, p);
    for (auto it = extraProps.cbegin(); it != extraProps.cend(); ++it)
        spec.properties.insert(it.key(), it.value());
    return connectJdbc(spec);
}

std::unique_ptr<Database> connectJdbcProduct(const ConnectionProfile& p, bool isolatedProcess) {
    return connectJdbcProductImpl(p, isolatedProcess, {});
}

std::unique_ptr<Database> connectDb2JdbcWithNewPassword(const ConnectionProfile& p,
                                                        const QString& newPassword,
                                                        bool isolatedProcess) {
    QMap<QString, QString> extra;
    extra.insert(QStringLiteral("newPassword"), newPassword);
    return connectJdbcProductImpl(p, isolatedProcess, extra);
}

std::unique_ptr<Database> connectPostgresJdbc(const ConnectionProfile& p, bool isolatedProcess) {
    const auto jarPath = jdbcJarPath(DatabaseKind::PostgreSQL, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("请先在驱动管理中下载或导入 PostgreSQL JDBC 驱动。");

    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.postgresql.Driver");
    const auto db = p.database.trimmed().isEmpty() ? QStringLiteral("postgres") : p.database.trimmed();
    const int effectivePort = p.transportPort ? p.transportPort : (p.port > 0 ? p.port : 5432);
    const QString endpoint = (p.transportHost.isEmpty() && p.host.contains(QLatin1Char(',')))
        ? formatClusterEndpointsCsv(p.host, effectivePort)
        : serverEndpoint(p);
    spec.url = QStringLiteral("jdbc:postgresql://%1/%2").arg(endpoint, db);
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = true;
    spec.properties.insert(QStringLiteral("user"), p.user);
    spec.properties.insert(QStringLiteral("password"), p.password);
    if (p.readOnly)
        spec.properties.insert(QStringLiteral("readOnly"), QStringLiteral("true"));
    if (p.advanced.connectTimeout > 0)
        spec.properties.insert(QStringLiteral("connectTimeout"), QString::number(p.advanced.connectTimeout));
    if (p.advanced.readTimeout > 0)
        spec.properties.insert(QStringLiteral("socketTimeout"), QString::number(p.advanced.readTimeout));
    if (!p.advanced.applicationName.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("ApplicationName"), p.advanced.applicationName.trimmed());
    if (p.tls) {
        spec.properties.insert(QStringLiteral("ssl"), QStringLiteral("true"));
        const QString sslMode = [&] {
            switch (p.ssl.verification) {
            case SslVerification::Encryption: return QStringLiteral("require");
            case SslVerification::CertificateAuthority: return QStringLiteral("verify-ca");
            case SslVerification::Identity: return QStringLiteral("verify-full");
            }
            return QStringLiteral("require");
        }();
        spec.properties.insert(QStringLiteral("sslmode"), sslMode);
        if (!p.ssl.caFile.trimmed().isEmpty())
            spec.properties.insert(QStringLiteral("sslrootcert"), QFileInfo(p.ssl.caFile.trimmed()).absoluteFilePath());
        if (!p.ssl.certificateFile.trimmed().isEmpty())
            spec.properties.insert(QStringLiteral("sslcert"), QFileInfo(p.ssl.certificateFile.trimmed()).absoluteFilePath());
        if (!p.ssl.keyFile.trimmed().isEmpty())
            spec.properties.insert(QStringLiteral("sslkey"), QFileInfo(p.ssl.keyFile.trimmed()).absoluteFilePath());
    }
    applyJdbcKeepAliveProperties(p.driver, p, spec.properties, spec.url);
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    applyCloudKerberosProperties(spec, p);
    return connectJdbc(spec);
}

static std::unique_ptr<Database> connectOracleJdbcImpl(const ConnectionProfile& p,
                                                       bool isolatedProcess,
                                                       bool allowReadOnlyBypass,
                                                       const QMap<QString, QString>& extraProps) {
    if (p.readOnly && !allowReadOnlyBypass)
        throw std::runtime_error("Oracle 只读事务不会自动覆盖后续事务，请使用服务器只读账号并取消只读会话选项。");
    const auto jarPath = jdbcJarPath(DatabaseKind::Oracle, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("未找到 Oracle JDBC 驱动（ojdbc11）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR / 切换本地 OCI 模式。");
    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("oracle.jdbc.OracleDriver");
    spec.url = buildOracleJdbcUrl(p);
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = true;
    if (!p.oracle.externalAuthentication) {
        spec.properties.insert(QStringLiteral("user"), p.user);
        spec.properties.insert(QStringLiteral("password"), p.password);
    } else {
        if (!p.user.isEmpty())
            spec.properties.insert(QStringLiteral("user"), p.user);
        if (!p.password.isEmpty())
            spec.properties.insert(QStringLiteral("password"), p.password);
    }
    if (p.oracle.role == OracleRole::SysDBA)
        spec.properties.insert(QStringLiteral("internal_logon"), QStringLiteral("sysdba"));
    else if (p.oracle.role == OracleRole::SysOPER)
        spec.properties.insert(QStringLiteral("internal_logon"), QStringLiteral("sysoper"));
    spec.properties.insert(QStringLiteral("oracle.net.CONNECT_TIMEOUT"), QString::number(p.advanced.connectTimeout * 1000));
    if (p.advanced.readTimeout > 0)
        spec.properties.insert(QStringLiteral("oracle.jdbc.ReadTimeout"), QString::number(p.advanced.readTimeout * 1000));
    if (!p.oracle.configDirectory.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("oracle.net.tns_admin"),
                               QFileInfo(p.oracle.configDirectory.trimmed()).absoluteFilePath());
    if (p.tls && !p.ssl.walletDirectory.trimmed().isEmpty())
        spec.properties.insert(QStringLiteral("oracle.net.wallet_location"),
                               QFileInfo(p.ssl.walletDirectory.trimmed()).absoluteFilePath());
    applyJdbcKeepAliveProperties(p.driver, p, spec.properties, spec.url);
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("loadBalance", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("LOAD_BALANCE", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("failover", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    applyCloudKerberosProperties(spec, p);
    for (auto it = extraProps.cbegin(); it != extraProps.cend(); ++it)
        spec.properties.insert(it.key(), it.value());
    return connectJdbc(spec);
}

std::unique_ptr<Database> connectOracleJdbc(const ConnectionProfile& p, bool isolatedProcess) {
    return connectOracleJdbcImpl(p, isolatedProcess, false, {});
}

std::unique_ptr<Database> connectOracleJdbcWithNewPassword(const ConnectionProfile& p,
                                                           const QString& newPassword,
                                                           bool isolatedProcess) {
    QMap<QString, QString> extra;
    extra.insert(QStringLiteral("oracle.jdbc.newPassword"), newPassword);
    return connectOracleJdbcImpl(p, isolatedProcess, true, extra);
}

std::unique_ptr<Database> connectSqlServerJdbc(const ConnectionProfile& p, bool isolatedProcess) {
    const auto jarPath = jdbcJarPath(DatabaseKind::SQLServer, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("未找到 SQL Server JDBC 驱动（mssql-jdbc）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR / 切换本地 ODBC 模式。");
    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("com.microsoft.sqlserver.jdbc.SQLServerDriver");
    spec.url = buildSqlServerJdbcUrl(p);
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = true;
    if (!p.database.isEmpty())
        spec.properties.insert(QStringLiteral("databaseName"), p.database);
    spec.properties.insert(QStringLiteral("applicationName"),
                           p.advanced.applicationName.isEmpty() ? QStringLiteral("Quesail") : p.advanced.applicationName);
    spec.properties.insert(QStringLiteral("loginTimeout"), QString::number(p.advanced.connectTimeout));
    spec.properties.insert(QStringLiteral("encrypt"), p.tls ? QStringLiteral("true") : QStringLiteral("false"));
    spec.properties.insert(QStringLiteral("trustServerCertificate"),
                           (p.tls && p.ssl.verification == SslVerification::Encryption)
                               ? QStringLiteral("true") : QStringLiteral("false"));
    if (p.tls && !p.ssl.serverName.isEmpty())
        spec.properties.insert(QStringLiteral("hostNameInCertificate"), p.ssl.serverName);
    applySqlServerHaJdbcProperties(spec.properties, p);
    switch (p.advanced.sqlServerAuthMode) {
    case SqlServerAuthMode::SqlPassword:
        spec.properties.insert(QStringLiteral("user"), p.user);
        spec.properties.insert(QStringLiteral("password"), p.password);
        break;
    case SqlServerAuthMode::WindowsIntegrated:
        spec.properties.insert(QStringLiteral("integratedSecurity"), QStringLiteral("true"));
        break;
    case SqlServerAuthMode::AzureEntraPassword:
        spec.properties.insert(QStringLiteral("authentication"), QStringLiteral("ActiveDirectoryPassword"));
        spec.properties.insert(QStringLiteral("user"), p.user);
        spec.properties.insert(QStringLiteral("password"), p.password);
        break;
    case SqlServerAuthMode::AzureEntraInteractive:
        spec.properties.insert(QStringLiteral("authentication"), QStringLiteral("ActiveDirectoryInteractive"));
        if (!p.user.isEmpty())
            spec.properties.insert(QStringLiteral("user"), p.user);
        break;
    case SqlServerAuthMode::AzureEntraDefault:
        spec.properties.insert(QStringLiteral("authentication"), QStringLiteral("ActiveDirectoryDefault"));
        if (!p.user.isEmpty())
            spec.properties.insert(QStringLiteral("user"), p.user);
        break;
    }
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    applyCloudKerberosProperties(spec, p);
    return connectJdbc(spec);
}

std::unique_ptr<Database> connectOceanBaseOracleJdbc(const ConnectionProfile& p, bool isolatedProcess) {
    const auto jarPath = jdbcJarPath(DatabaseKind::OceanBaseOracle, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("未找到 OceanBase JDBC 驱动（oceanbase-client）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR。");
    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("com.oceanbase.jdbc.Driver");
    const int obPort = p.transportPort ? p.transportPort : (p.port > 0 ? p.port : 2881);
    const auto endpoint = (p.transportHost.isEmpty() && p.host.contains(QLatin1Char(',')))
        ? formatClusterEndpointsCsv(p.host, obPort)
        : serverEndpoint(p);
    spec.url = QStringLiteral("jdbc:oceanbase://") + endpoint;
    if (!p.database.isEmpty())
        spec.url += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = true;
    spec.properties = {{QStringLiteral("user"), p.user}, {QStringLiteral("password"), p.password}};
    spec.properties.insert(QStringLiteral("connectTimeout"), QString::number(p.advanced.connectTimeout * 1000));
    if (p.advanced.readTimeout > 0)
        spec.properties.insert(QStringLiteral("socketTimeout"), QString::number(p.advanced.readTimeout * 1000));
    spec.properties.insert(QStringLiteral("useSSL"), p.tls ? QStringLiteral("true") : QStringLiteral("false"));
    applyJdbcKeepAliveProperties(p.driver, p, spec.properties, spec.url);
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    applyCloudKerberosProperties(spec, p);
    return connectJdbc(spec);
}

std::unique_ptr<Database> connectFirebirdJdbc(const ConnectionProfile& p, bool isolatedProcess) {
    const auto jarPath = jdbcJarPath(DatabaseKind::Firebird, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("未找到 Firebird JDBC 驱动（jaybird）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR。");
    if (p.database.trimmed().isEmpty())
        throw std::runtime_error("请填写 Firebird 数据库文件路径或别名");
    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.firebirdsql.jdbc.FBDriver");
    const auto endpoint = serverEndpoint(p);
    QString dbPath = p.database.trimmed();
    if (!dbPath.startsWith(QLatin1String("//")))
        dbPath.prepend(QLatin1Char('/'));
    spec.url = QStringLiteral("jdbc:firebirdsql://") + endpoint + dbPath;
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = true;
    spec.properties = {
        {QStringLiteral("user"), p.user},
        {QStringLiteral("password"), p.password},
        {QStringLiteral("encoding"), QStringLiteral("UTF8")},
        {QStringLiteral("connectTimeout"), QString::number(p.advanced.connectTimeout)},
    };
    if (p.advanced.readTimeout > 0)
        spec.properties.insert(QStringLiteral("soTimeout"), QString::number(p.advanced.readTimeout * 1000));
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    return connectJdbc(spec);
}

std::unique_ptr<Database> connectIgnite3Jdbc(const ConnectionProfile& p, bool isolatedProcess) {
    const auto jarPath = jdbcJarPath(DatabaseKind::Ignite3, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("未找到 Apache Ignite 3 JDBC 驱动。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR。");
    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.apache.ignite.jdbc.IgniteJdbcDriver");
    spec.url = QStringLiteral("jdbc:ignite:thin://") + serverEndpoint(p);
    if (!p.database.isEmpty())
        spec.url += QStringLiteral("?schema=") + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = true;
    if (!p.user.isEmpty())
        spec.properties.insert(QStringLiteral("user"), p.user);
    if (!p.password.isEmpty())
        spec.properties.insert(QStringLiteral("password"), p.password);
    spec.properties.insert(QStringLiteral("connectionTimeZone"), QStringLiteral("UTC"));
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    return connectJdbc(spec);
}

std::unique_ptr<Database> connectIoTDbJdbc(const ConnectionProfile& p, bool isolatedProcess) {
    const auto jarPath = jdbcJarPath(DatabaseKind::IoTDb, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("未找到 Apache IoTDB JDBC 驱动。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR。");
    JdbcConnectionSpec spec;
    spec.isolatedProcess = isolatedProcess;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.apache.iotdb.jdbc.IoTDBDriver");
    spec.url = QStringLiteral("jdbc:iotdb://") + serverEndpoint(p) + QLatin1Char('/');
    if (!p.database.isEmpty())
        spec.url += QString::fromLatin1(QUrl::toPercentEncoding(p.database));
    spec.scriptDialect = scriptDialect(p.driver, p.iotdbTable);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    spec.supportsTransactions = false;
    spec.properties = {{QStringLiteral("user"), p.user}, {QStringLiteral("password"), p.password}};
    if (p.iotdbTable)
        spec.properties.insert(QStringLiteral("sql_dialect"), QStringLiteral("table"));
    if (p.tls)
        spec.properties.insert(QStringLiteral("use_ssl"), QStringLiteral("true"));
    if (!p.advanced.extraOptions.trimmed().isEmpty()) {
        for (const auto& entry : parseConnectionExtraOptions(p.advanced.extraOptions))
            if (entry.first.compare("user", Qt::CaseInsensitive) != 0 &&
                entry.first.compare("password", Qt::CaseInsensitive) != 0)
                spec.properties.insert(entry.first, entry.second);
    }
    applyJdbcProxyOptions(spec, p);
    return connectJdbc(spec);
}

void createH2LocalDatabaseFile(const ConnectionProfile& p,
                               const QString& compatibilityMode,
                               const Cancellation& cancel) {
    const DatabaseKind h2Kind = (p.driver == DatabaseKind::H2Legacy) ? DatabaseKind::H2Legacy : DatabaseKind::H2;
    const QString jarPath = jdbcJarPath(h2Kind, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile()) {
        throw std::runtime_error(
            h2Kind == DatabaseKind::H2Legacy
                ? "请先在驱动管理中下载或导入 H2 2.1 Legacy JDBC 驱动。"
                : "请先在驱动管理中下载或导入 H2 JDBC 驱动。");
    }
    const QString path = QFileInfo(p.database).absoluteFilePath();
    if (!path.endsWith(QStringLiteral(".mv.db"), Qt::CaseInsensitive) ||
        path.contains(QChar(0)) || path.contains(QLatin1Char(';')) || path.contains(QLatin1Char('\\')))
        throw std::runtime_error("H2 文件路径无效或包含 JDBC 选项分隔符");
    const QString mode = compatibilityMode.trimmed();
    if (!mode.isEmpty() && mode != QLatin1String("LEGACY") && mode != QLatin1String("MySQL") &&
        mode != QLatin1String("PostgreSQL") && mode != QLatin1String("Oracle"))
        throw std::runtime_error("不支持的 H2 兼容模式");

    JdbcConnectionSpec spec;
    spec.isolatedProcess = true;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.h2.Driver");
    spec.properties = {
        {QStringLiteral("user"), p.user.isEmpty() ? QStringLiteral("sa") : p.user},
        {QStringLiteral("password"), p.password},
    };
    spec.scriptDialect = scriptDialect(h2Kind);
    spec.connectTimeout = qBound(1, p.advanced.connectTimeout > 0 ? p.advanced.connectTimeout : 10, 60);
    spec.readTimeout = qBound(1, p.advanced.readTimeout > 0 ? p.advanced.readTimeout : 10, 60);
    const QString base = path.left(path.size() - 6);
    const QString modeClause = mode.isEmpty() ? QString{} : (QStringLiteral(";MODE=") + mode);
    spec.url = QStringLiteral("jdbc:h2:file:") + base + modeClause + QStringLiteral(";AUTO_SERVER=FALSE");

    auto db = connectJdbc(spec);
    const auto res = db->execute(QStringLiteral("SELECT 1"), {16, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("操作已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    db.reset();
    if (!QFileInfo(path).isFile())
        throw std::runtime_error("未能生成 H2 数据库文件");
}

void createAccessLocalDatabaseFile(const ConnectionProfile& p,
                                   const QString& formatVersion,
                                   const Cancellation& cancel) {
    const QString jarPath = jdbcJarPath(DatabaseKind::Access, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("请先在驱动管理中下载或导入 Microsoft Access (UCanAccess) JDBC 驱动。");
    const QString absPath = QFileInfo(p.database).absoluteFilePath();
    if (absPath.isEmpty() || absPath.contains(QChar(0)) ||
        absPath.contains(QLatin1Char(';')) || absPath.contains(QLatin1Char('\\')) ||
        absPath.startsWith(QStringLiteral("//")))
        throw std::runtime_error("Access 文件路径无效或包含 JDBC 选项分隔符");

    const QString ver = formatVersion.trimmed().isEmpty()
                            ? QStringLiteral("V2010")
                            : formatVersion.trimmed().toUpper();
    const bool isMdbVer = (ver == QLatin1String("V2003") || ver == QLatin1String("V2000"));
    const bool isAccdbVer = (ver == QLatin1String("V2010") || ver == QLatin1String("V2007"));
    if (!isMdbVer && !isAccdbVer)
        throw std::runtime_error("不支持的 Access 数据库文件版本。");
    if (isMdbVer && !absPath.endsWith(QStringLiteral(".mdb"), Qt::CaseInsensitive))
        throw std::runtime_error("Access 2000/2003 格式需使用 .mdb 扩展名。");
    if (isAccdbVer && !absPath.endsWith(QStringLiteral(".accdb"), Qt::CaseInsensitive))
        throw std::runtime_error("Access 2007/2010+ 格式需使用 .accdb 扩展名。");

    JdbcConnectionSpec spec;
    spec.isolatedProcess = true;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("net.ucanaccess.jdbc.UcanaccessDriver");
    spec.url = QStringLiteral("jdbc:ucanaccess://") + absPath + QStringLiteral(";newDatabaseVersion=") + ver;
    spec.verification = JdbcTransportVerification::AccessWritable;
    spec.properties = {
        {QStringLiteral("immediatelyRelease"), QStringLiteral("true")},
        {QStringLiteral("allowRemoteLinks"), QStringLiteral("false")},
    };
    spec.scriptDialect = scriptDialect(DatabaseKind::Access);
    spec.connectTimeout = qBound(1, p.advanced.connectTimeout > 0 ? p.advanced.connectTimeout : 10, 60);
    spec.readTimeout = qBound(1, p.advanced.readTimeout > 0 ? p.advanced.readTimeout : 10, 60);

    auto db = connectJdbc(spec);
    const auto res = db->execute(QStringLiteral("SELECT 1"), {16, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("操作已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    db.reset();
    const QFileInfo info(absPath);
    if (!info.isFile() || info.size() <= 0)
        throw std::runtime_error("未能生成 Access 数据库文件");
}

void createHsqlDbLocalDatabaseFiles(const ConnectionProfile& p,
                                    const QString& dbDir,
                                    const QString& dbName,
                                    const Cancellation& cancel) {
    const QString jarPath = jdbcJarPath(DatabaseKind::HsqlDb, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("请先在驱动管理中下载或导入 HSQLDB JDBC 驱动。");
    const QString absDir = QFileInfo(dbDir).absoluteFilePath();
    if (absDir.contains(QChar(0)) || absDir.contains(QLatin1Char(';')) || absDir.contains(QLatin1Char('\\')) ||
        dbName.isEmpty() || dbName.contains(QChar(0)) || dbName.contains(QLatin1Char(';')) || dbName.contains(QLatin1Char('\\')))
        throw std::runtime_error("HSQLDB 数据库路径无效或包含非法字符");
    if (!QDir().mkpath(absDir))
        throw std::runtime_error("无法创建 HSQLDB 数据库目录。");

    const QString prefix = QDir(absDir).filePath(dbName);
    JdbcConnectionSpec spec;
    spec.isolatedProcess = true;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.hsqldb.jdbc.JDBCDriver");
    spec.properties = {
        {QStringLiteral("user"), p.user.isEmpty() ? QStringLiteral("SA") : p.user},
        {QStringLiteral("password"), p.password},
    };
    spec.scriptDialect = scriptDialect(DatabaseKind::HsqlDb);
    spec.connectTimeout = qBound(1, p.advanced.connectTimeout > 0 ? p.advanced.connectTimeout : 10, 60);
    spec.readTimeout = qBound(1, p.advanced.readTimeout > 0 ? p.advanced.readTimeout : 10, 60);
    spec.url = QStringLiteral("jdbc:hsqldb:file:") + prefix + QStringLiteral(";shutdown=true");

    auto db = connectJdbc(spec);
    const auto res = db->execute(QStringLiteral("SELECT 1 FROM INFORMATION_SCHEMA.SYSTEM_USERS"), {16, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("操作已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    db->execute(QStringLiteral("SHUTDOWN"), {16, 4096, 1024}, cancel);
    db.reset();
    if (!QFileInfo(prefix + QStringLiteral(".properties")).isFile() &&
        !QFileInfo(prefix + QStringLiteral(".script")).isFile())
        throw std::runtime_error("未能生成 HSQLDB 数据库文件");
}

void createDerbyLocalDatabaseDir(const ConnectionProfile& p,
                                 const QString& dbDir,
                                 const Cancellation& cancel) {
    const QString jarPath = jdbcJarPath(DatabaseKind::Derby, p.jdbcDriverJar);
    if (jarPath.isEmpty() || !QFileInfo(jarPath).isFile())
        throw std::runtime_error("请先在驱动管理中下载或导入 Apache Derby JDBC 驱动。");
    const QString absDir = QFileInfo(dbDir).absoluteFilePath();
    if (absDir.contains(QChar(0)) || absDir.contains(QLatin1Char(';')) || absDir.contains(QLatin1Char('\\')))
        throw std::runtime_error("Derby 数据库路径无效或包含非法字符");

    JdbcConnectionSpec spec;
    spec.isolatedProcess = true;
    spec.driverJar = QFileInfo(jarPath).absoluteFilePath();
    spec.driverClass = QStringLiteral("org.apache.derby.jdbc.EmbeddedDriver");
    if (!p.user.isEmpty())
        spec.properties.insert(QStringLiteral("user"), p.user);
    if (!p.password.isEmpty())
        spec.properties.insert(QStringLiteral("password"), p.password);
    spec.scriptDialect = scriptDialect(DatabaseKind::Derby);
    spec.connectTimeout = qBound(1, p.advanced.connectTimeout > 0 ? p.advanced.connectTimeout : 10, 60);
    spec.readTimeout = qBound(1, p.advanced.readTimeout > 0 ? p.advanced.readTimeout : 10, 60);
    spec.url = QStringLiteral("jdbc:derby:") + absDir + QStringLiteral(";create=true");

    auto db = connectJdbc(spec);
    const auto res = db->execute(QStringLiteral("VALUES 1"), {16, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("操作已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    db.reset();
    if (!QFileInfo(QDir(absDir).filePath(QStringLiteral("service.properties"))).isFile())
        throw std::runtime_error("未能生成 Apache Derby 数据库目录");
}

}
