#include <QHostAddress>
#include "quesail/i18n.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/http_services.hpp"
#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/types.hpp"
#include "sqlite_connection_options.hpp"
#include "duckdb_connection_options.hpp"
#include "cassandra_connection_options.hpp"
#include <QFileInfo>
#include <QDir>
#include <QUrl>
#include <QUrlQuery>
#include <QRegularExpression>
#include <QJsonArray>
#include <QHash>
#include <QSet>
#include <stdexcept>
namespace quesail {
namespace {[[noreturn]] void fail(const QString& s){throw std::runtime_error(s.toStdString());}}
QJsonObject sshSessionOptionsJson(const SshSessionOptions &options) {
    return {{"keepAliveSeconds",options.keepAliveSeconds},{"connectTimeout",options.connectTimeout},
            {"operationTimeout",options.operationTimeout},{"compression",options.compression}};
}
SshSessionOptions readSshSessionOptions(const QJsonObject &json) {
    SshSessionOptions options;
    options.keepAliveSeconds=qBound(0,json["keepAliveSeconds"].toInt(options.keepAliveSeconds),3600);
    options.connectTimeout=qBound(1,json["connectTimeout"].toInt(options.connectTimeout),60);
    options.operationTimeout=qBound(1,json["operationTimeout"].toInt(options.operationTimeout),300);
    options.compression=json["compression"].toBool();
    return options;
}
SshSessionOptions effectiveSshSessionOptions(const ConnectionProfile &profile) {
    if (profile.ssh.sessionOptions) return *profile.ssh.sessionOptions;
    const auto &legacy=profile.advanced;
    return {legacy.keepAlive?legacy.keepAliveSeconds:30,legacy.connectTimeout,
            qBound(1,legacy.readTimeout>0?legacy.readTimeout:30,300),false};
}
QString sshEnvironmentLabel(SshEnvironment environment){
    switch (environment) {
    case SshEnvironment::Development: return QStringLiteral("开发");
    case SshEnvironment::Test: return QStringLiteral("测试");
    case SshEnvironment::Production: return QStringLiteral("生产");
    case SshEnvironment::Inherit: return {};
    }
    return {};
}
QString connectionCharset(const ConnectionProfile& p){if(!p.advanced.charset.isEmpty())return p.advanced.charset;return (isMySqlFamily(p.driver) || isAnalyticalMySql(p.driver))?"utf8mb4":"UTF8";}
QJsonObject connectionOptionsJson(const ConnectionProfile& p){const auto& a=p.advanced;const auto& s=p.ssl;const auto& t=p.ssh;const auto& h=p.http;const auto& px=p.proxy;const auto& o=p.oracle;
    QJsonArray forwardArray;
    for (const auto &rule : t.portForwards) {
        forwardArray.append(QJsonObject{
            {QStringLiteral("id"), rule.id},
            {QStringLiteral("name"), rule.name},
            {QStringLiteral("mode"), int(rule.mode)},
            {QStringLiteral("bindHost"), rule.bindHost},
            {QStringLiteral("bindPort"), rule.bindPort},
            {QStringLiteral("targetHost"), rule.targetHost},
            {QStringLiteral("targetPort"), rule.targetPort},
            {QStringLiteral("autoStart"), rule.autoStart}});
    }
    QJsonObject out{{"notes",p.notes},{"jdbcDriverJar",p.jdbcDriverJar},{"jdbcDriverClass",p.jdbcDriverClass},{"jdbcConnectionUrl",p.jdbcConnectionUrl},{"sqlDialectOverride",p.sqlDialectOverride},{"cacheJava",p.cacheJava},{"bigQueryLocation",p.bigQueryLocation},{"bigQueryMaxBilled",p.bigQueryMaxBilled},{"mongoAuthDatabase",p.mongoAuthDatabase},{"databendWarehouse",p.databendWarehouse},{"kafkaSasl",p.kafkaSasl},{"cnosTenant",p.cnosTenant},{"tdWsLibrary",p.tdWsLibrary},{"hiveHttpPath",p.hiveHttpPath},{"hivePrincipal",p.hivePrincipal},{"hiveJava",p.hiveJava},{"hiveKrb5Config",p.hiveKrb5Config},{"cassandraConsistency",p.cassandraConsistency},{"h2File",p.h2File},{"firebirdEmbedded",p.firebirdEmbedded},{"firebirdEmbeddedRoot",p.firebirdEmbeddedRoot},{"iotdbTable",p.iotdbTable},{"savePassword",p.savePassword},{"advanced",QJsonObject{{"connectTimeout",a.connectTimeout},{"readTimeout",a.readTimeout},{"writeTimeout",a.writeTimeout},{"keepAlive",a.keepAlive},{"keepAliveSeconds",a.keepAliveSeconds},{"maxSessions",a.maxSessions},{"compression",a.compression},{"autoConnect",a.autoConnect},{"charset",a.charset},{"socketFile",a.socketFile},{"initialSql",a.initialSql},{"applicationName",a.applicationName},{"extraOptions",a.extraOptions},{"sqlServerDriverMode",int(a.sqlServerDriverMode)},{"sqlServerOdbcDriver",int(a.sqlServerOdbcDriver)},{"sqlServerAuthMode",int(a.sqlServerAuthMode)},{"snowflakeAuthMode",int(a.snowflakeAuthMode)},{"snowflakePrivateKeyFile",a.snowflakePrivateKeyFile},{"clientTextEncoding",a.clientTextEncoding},{"restrictDdl",a.restrictDdl},{"catalogObjectLimit",a.catalogObjectLimit}}},
    {"ssl",QJsonObject{{"verification",int(s.verification)},{"caFile",s.caFile},{"certificateFile",s.certificateFile},{"keyFile",s.keyFile},{"ciphers",s.ciphers},{"tlsVersions",s.tlsVersions},{"serverName",s.serverName},{"walletDirectory",s.walletDirectory},{"serverDN",s.serverDN},{"damengKeystoreDirectory",s.damengKeystoreDirectory},{"keystoreSecretUri",s.keystoreSecretUri},{"saveDamengKeystorePassword",s.saveDamengKeystorePassword}}},
    {"ssh",QJsonObject{{"enabled",t.enabled},{"host",t.host},{"port",t.port},{"user",t.user},{"authentication",int(t.authentication)},{"keyFile",t.keyFile},{"knownHostsFile",t.knownHostsFile},{"hostKey",t.hostKey},{"passwordSecretUri",t.passwordSecretUri},{"passphraseSecretUri",t.passphraseSecretUri},{"savePassword",t.savePassword},{"savePassphrase",t.savePassphrase},{"jumpIds",QJsonArray::fromStringList(t.jumpIds)},{"inlineJumps",sshInlineJumpsToJson(t.inlineJumps)},{"environment",int(t.environment)},{"sessionOptions",t.sessionOptions ? QJsonValue(sshSessionOptionsJson(*t.sessionOptions)) : QJsonValue(QJsonValue::Null)},{"startupCommand",t.startupCommand},{"runStartupCommand",t.runStartupCommand},{"x11Forwarding",t.x11Forwarding},{"x11Screen",t.x11Screen},{"x11Display",t.x11Display},{"x11SingleConnection",t.x11SingleConnection},{"portForwards",forwardArray}}},
    {"http",QJsonObject{{"enabled",h.enabled},{"url",h.url},{"authentication",h.authentication},{"user",h.user},{"savePassword",h.savePassword},{"base64",h.base64},{"proxyEnabled",h.proxyEnabled},{"proxyHost",h.proxyHost},{"proxyPort",h.proxyPort},{"proxyUser",h.proxyUser}}},
    {"proxy",QJsonObject{{"type",int(px.type)},{"host",px.host},{"port",px.port},{"user",px.user},{"savePassword",px.savePassword}}},
    {"cloudAuth",cloudAuthSpecToJson(p.cloudAuth)},
    {"secretReference",secretReferenceToJson(p.secretReference)},
    {"interSystemsAtelierPort",p.interSystemsAtelierPort},{"interSystemsAtelierTls",p.interSystemsAtelierTls},
    {"redis",QJsonObject{{"mode",int(p.redis.mode)},{"extraSeeds",QJsonArray::fromStringList(p.redis.extraSeeds)},{"sentinelMaster",p.redis.sentinelMaster},{"sentinelUser",p.redis.sentinelUser},{"sentinelAuthentication",p.redis.sentinelAuthentication}}},{"sqlite",sqliteConnectionOptionsToJson(p.sqlite)},{"duckdb",duckDbConnectionOptionsToJson(p.duckdb)},
    {"oracle",QJsonObject{{"addressKind",int(o.addressKind)},{"driverMode",int(o.driverMode)},{"role",int(o.role)},{"clientDirectory",o.clientDirectory},{"configDirectory",o.configDirectory},{"externalAuthentication",o.externalAuthentication}}},
    {"objectStorage",QJsonObject{{"region",p.objectStorage.region},{"bucket",p.objectStorage.bucket},{"customDomain",p.objectStorage.customDomain},{"pathStyle",p.objectStorage.pathStyle},{"ignoreSslErrors",p.objectStorage.ignoreSslErrors}}},
    {"comm",QJsonObject{{"mode",p.comm.mode},{"baudRate",p.comm.baudRate},{"dataBits",p.comm.dataBits},{"stopBits",p.comm.stopBits},{"parity",p.comm.parity},{"lineEnding",p.comm.lineEnding},{"hexDisplay",p.comm.hexDisplay}}},
    {"kubernetes",QJsonObject{{"kubeconfigPath",p.kubernetes.kubeconfigPath},{"context",p.kubernetes.context},{"defaultNamespace",p.kubernetes.defaultNamespace},{"insecureSkipTlsVerify",p.kubernetes.insecureSkipTlsVerify}}},
    {"ldap",QJsonObject{{"baseDn",p.ldap.baseDn},{"defaultFilter",p.ldap.defaultFilter},{"startTls",p.ldap.startTls},{"maskSecrets",p.ldap.maskSecrets}}}};
    writeCassandraConnectionOptions(p, out);
    return out;
}
void readConnectionOptions(ConnectionProfile& p,const QJsonObject& value){auto a=value["advanced"].toObject(),s=value["ssl"].toObject(),t=value["ssh"].toObject(),h=value["http"].toObject(),o=value["oracle"].toObject();p.notes=value["notes"].toString();p.jdbcDriverJar=value["jdbcDriverJar"].toString();p.jdbcDriverClass=value["jdbcDriverClass"].toString();p.jdbcConnectionUrl=value["jdbcConnectionUrl"].toString();p.sqlDialectOverride=value["sqlDialectOverride"].toString().trimmed().toLower();p.cacheJava=value["cacheJava"].toString();p.bigQueryLocation=value["bigQueryLocation"].toString();p.bigQueryMaxBilled=value["bigQueryMaxBilled"].toString();p.mongoAuthDatabase=value["mongoAuthDatabase"].toString();p.databendWarehouse=value["databendWarehouse"].toString();p.kafkaSasl=value["kafkaSasl"].toString();p.cnosTenant=value["cnosTenant"].toString();p.tdWsLibrary=value["tdWsLibrary"].toString();p.hiveHttpPath=value["hiveHttpPath"].toString();p.hivePrincipal=value["hivePrincipal"].toString();p.hiveJava=value["hiveJava"].toString();p.hiveKrb5Config=value["hiveKrb5Config"].toString();p.cassandraConsistency=value["cassandraConsistency"].toString();p.h2File=value["h2File"].toBool();
    readCassandraConnectionOptions(p, value);p.firebirdEmbedded=value["firebirdEmbedded"].toBool();p.firebirdEmbeddedRoot=value["firebirdEmbeddedRoot"].toString();p.iotdbTable=value["iotdbTable"].toBool();p.savePassword=value["savePassword"].toBool();
    p.interSystemsAtelierPort=isInterSystems(p.driver)?qBound(0,value["interSystemsAtelierPort"].toInt(0),65535):0;
    p.interSystemsAtelierTls=!isInterSystems(p.driver) || value["interSystemsAtelierTls"].toBool(true);
    const auto redis = value["redis"].toObject();
    p.redis = {};
    p.redis.mode = RedisMode(qBound(0, redis["mode"].toInt(), 2));
    for (const auto &seed : redis["extraSeeds"].toArray())
        if (p.redis.extraSeeds.size() < 8) p.redis.extraSeeds << seed.toString();
    p.redis.sentinelMaster = redis["sentinelMaster"].toString();
    p.redis.sentinelUser = redis["sentinelUser"].toString();
    p.redis.sentinelAuthentication = redis["sentinelAuthentication"].toBool(); readSqliteConnectionOptions(p.sqlite, value["sqlite"].toObject()); readDuckDbConnectionOptions(p.duckdb, value["duckdb"].toObject());
    p.advanced.connectTimeout=qBound(1,a["connectTimeout"].toInt(10),600);p.advanced.readTimeout=qBound(0,a["readTimeout"].toInt(0),86400);p.advanced.writeTimeout=qBound(0,a["writeTimeout"].toInt(30),86400);p.advanced.keepAlive=a["keepAlive"].toBool(true);p.advanced.keepAliveSeconds=qBound(1,a["keepAliveSeconds"].toInt(60),86400);p.advanced.maxSessions=qBound(0,a["maxSessions"].toInt(),16);p.advanced.compression=a["compression"].toBool();p.advanced.autoConnect=a["autoConnect"].toBool();p.advanced.charset=a["charset"].toString();p.advanced.socketFile=a["socketFile"].toString();p.advanced.initialSql=a["initialSql"].toString();p.advanced.applicationName=a["applicationName"].toString("Quesail");p.advanced.extraOptions=a["extraOptions"].toString();p.advanced.sqlServerDriverMode=SqlServerDriverMode(qBound(0,a["sqlServerDriverMode"].toInt(0),2));p.advanced.sqlServerOdbcDriver=SqlServerOdbcDriver(a["sqlServerOdbcDriver"].toInt());p.advanced.sqlServerAuthMode=SqlServerAuthMode(qBound(0,a["sqlServerAuthMode"].toInt(),4));p.advanced.snowflakeAuthMode=SnowflakeAuthMode(qBound(0,a["snowflakeAuthMode"].toInt(),2));p.advanced.snowflakePrivateKeyFile=a["snowflakePrivateKeyFile"].toString();p.advanced.clientTextEncoding=a["clientTextEncoding"].toString().trimmed();p.advanced.restrictDdl=a["restrictDdl"].toBool();{const int lim=a["catalogObjectLimit"].toInt(0);p.advanced.catalogObjectLimit=lim<=0?0:qBound(100,lim,50000);}
    const int fallback=p.driver==DatabaseKind::SQLServer || p.driver==DatabaseKind::Oracle?int(SslVerification::Identity):0;p.ssl.verification=SslVerification(qBound(0,s["verification"].toInt(fallback),2));p.ssl.caFile=s["caFile"].toString();p.ssl.certificateFile=s["certificateFile"].toString();p.ssl.keyFile=s["keyFile"].toString();p.ssl.ciphers=s["ciphers"].toString();p.ssl.tlsVersions=s["tlsVersions"].toString();p.ssl.serverName=s["serverName"].toString();p.ssl.walletDirectory=s["walletDirectory"].toString();p.ssl.serverDN=s["serverDN"].toString();p.ssl.damengKeystoreDirectory=s["damengKeystoreDirectory"].toString();p.ssl.keystoreSecretUri=s["keystoreSecretUri"].toString();p.ssl.saveDamengKeystorePassword=s["saveDamengKeystorePassword"].toBool();
    p.ssh.enabled=t["enabled"].toBool();p.ssh.host=t["host"].toString();p.ssh.port=qBound(1,t["port"].toInt(22),65535);p.ssh.user=t["user"].toString();p.ssh.authentication=SshAuthentication(qBound(0,t["authentication"].toInt(),3));p.ssh.keyFile=t["keyFile"].toString();p.ssh.knownHostsFile=t["knownHostsFile"].toString();p.ssh.hostKey=t["hostKey"].toString();p.ssh.passwordSecretUri=t["passwordSecretUri"].toString();p.ssh.passphraseSecretUri=t["passphraseSecretUri"].toString();p.ssh.savePassword=t["savePassword"].toBool();p.ssh.savePassphrase=t["savePassphrase"].toBool();
    p.ssh.jumpIds.clear(); for (const auto &id : t["jumpIds"].toArray()) p.ssh.jumpIds << id.toString(); p.ssh.inlineJumps = readSshInlineJumps(t["inlineJumps"].toArray());
    p.ssh.environment=SshEnvironment(qBound(0,t["environment"].toInt(),3));
    p.ssh.sessionOptions.reset();
    if (t["sessionOptions"].isObject()) p.ssh.sessionOptions=readSshSessionOptions(t["sessionOptions"].toObject());
    else if (p.driver==DatabaseKind::Ssh && !t.contains("sessionOptions") && (a.contains("connectTimeout") || a.contains("keepAlive") || a.contains("keepAliveSeconds") || a.contains("readTimeout"))) {
        auto legacy=effectiveSshSessionOptions(p);
        legacy.connectTimeout=qBound(1,legacy.connectTimeout,60);
        legacy.keepAliveSeconds=qBound(0,legacy.keepAliveSeconds,3600);
        if (!(legacy==SshSessionOptions{})) p.ssh.sessionOptions=legacy;
    }
    p.ssh.startupCommand=t["startupCommand"].toString();
    p.ssh.runStartupCommand=t["runStartupCommand"].toBool();
    p.ssh.x11Forwarding = t["x11Forwarding"].toBool();
    p.ssh.x11Screen = qBound(0, t["x11Screen"].toInt(0), 63);
    p.ssh.x11Display = t["x11Display"].toString();
    p.ssh.x11SingleConnection = t["x11SingleConnection"].toBool();
    p.ssh.portForwards.clear();
    for (const auto &entry : t["portForwards"].toArray()) {
        const auto obj = entry.toObject();
        SshPortForwardRule rule;
        rule.id = obj["id"].toString();
        rule.name = obj["name"].toString();
        rule.mode = SshForwardMode(qBound(0, obj["mode"].toInt(0), 2));
        rule.bindHost = obj["bindHost"].toString(QStringLiteral("127.0.0.1")).trimmed();
        rule.bindPort = obj["bindPort"].toInt(0);
        rule.targetHost = obj["targetHost"].toString(QStringLiteral("127.0.0.1")).trimmed();
        rule.targetPort = obj["targetPort"].toInt(0);
        rule.autoStart = obj["autoStart"].toBool();
        p.ssh.portForwards.push_back(std::move(rule));
    }
    p.http.enabled=h["enabled"].toBool();p.http.url=h["url"].toString();p.http.authentication=h["authentication"].toBool();p.http.user=h["user"].toString();p.http.savePassword=h["savePassword"].toBool();p.http.base64=h["base64"].toBool();p.http.proxyEnabled=h["proxyEnabled"].toBool();p.http.proxyHost=h["proxyHost"].toString();p.http.proxyPort=qBound(1,h["proxyPort"].toInt(8080),65535);p.http.proxyUser=h["proxyUser"].toString();
    const auto px=value["proxy"].toObject();
    p.proxy={};
    p.proxy.type=ConnectionProxyType(qBound(0,px["type"].toInt(0),2));
    p.proxy.host=px["host"].toString();
    p.proxy.port=qBound(1,px["port"].toInt(8080),65535);
    p.proxy.user=px["user"].toString();
    p.proxy.savePassword=px["savePassword"].toBool();
    p.cloudAuth=cloudAuthSpecFromJson(value["cloudAuth"].toObject());
    p.secretReference=secretReferenceFromJson(value["secretReference"].toObject());
    p.oracle.addressKind=OracleAddressKind(qBound(0,o["addressKind"].toInt(),2));p.oracle.role=OracleRole(qBound(0,o["role"].toInt(),2));p.oracle.clientDirectory=o["clientDirectory"].toString();p.oracle.configDirectory=o["configDirectory"].toString();p.oracle.externalAuthentication=o["externalAuthentication"].toBool();
    if (o.contains("driverMode")) {
        p.oracle.driverMode = OracleDriverMode(qBound(0, o["driverMode"].toInt(0), 1));
    } else {
        const bool legacyOci = !p.oracle.clientDirectory.isEmpty() || !p.oracle.configDirectory.isEmpty() ||
            p.oracle.addressKind == OracleAddressKind::TNS || p.oracle.externalAuthentication;
        p.oracle.driverMode = legacyOci ? OracleDriverMode::Oci : OracleDriverMode::Thin;
    }
    const auto osObj = value["objectStorage"].toObject(); p.objectStorage = {};
    p.objectStorage.region = osObj["region"].toString(); p.objectStorage.bucket = osObj["bucket"].toString();
    p.objectStorage.customDomain = osObj["customDomain"].toString();
    p.objectStorage.pathStyle = osObj["pathStyle"].toBool(false); p.objectStorage.ignoreSslErrors = osObj["ignoreSslErrors"].toBool(false);
    const auto commObj = value["comm"].toObject();
    p.comm = {};
    p.comm.mode = commObj["mode"].toString(QStringLiteral("client"));
    p.comm.baudRate = commObj["baudRate"].toInt(115200);
    p.comm.dataBits = qBound(5, commObj["dataBits"].toInt(8), 8);
    p.comm.stopBits = qBound(1, commObj["stopBits"].toInt(1), 2);
    p.comm.parity = commObj["parity"].toString(QStringLiteral("N"));
    p.comm.lineEnding = qBound(0, commObj["lineEnding"].toInt(1), 2);
    p.comm.hexDisplay = commObj["hexDisplay"].toBool(false);
    const auto k8sObj = value["kubernetes"].toObject();
    p.kubernetes = {};
    p.kubernetes.kubeconfigPath = k8sObj["kubeconfigPath"].toString();
    p.kubernetes.context = k8sObj["context"].toString();
    p.kubernetes.defaultNamespace = k8sObj["defaultNamespace"].toString(QStringLiteral("default"));
    p.kubernetes.insecureSkipTlsVerify = k8sObj["insecureSkipTlsVerify"].toBool(false);
    const auto ldapObj = value["ldap"].toObject();
    p.ldap = {};
    p.ldap.baseDn = ldapObj["baseDn"].toString();
    p.ldap.defaultFilter = ldapObj["defaultFilter"].toString(QStringLiteral("(objectClass=*)"));
    p.ldap.startTls = ldapObj["startTls"].toBool(false);
    p.ldap.maskSecrets = ldapObj["maskSecrets"].toBool(true);
}
QVector<QPair<QString, QString>> parseConnectionExtraOptions(const QString &text) {
    QVector<QPair<QString, QString>> result;
    static const QRegularExpression validKey(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.-]{0,63}$"));
    static const QRegularExpression forbiddenKey(
        QStringLiteral("(?:password|passwd|pwd|passphrase|secret|token|apikey|api_key)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto normalized = QString(text).replace("\r\n", "\n").replace('\r', '\n');
    for (const auto &rawLine : normalized.split('\n')) {
        const auto line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        const auto eq = line.indexOf('=');
        if (eq <= 0)
            fail("附加连接选项格式无效，每行请使用 key=value 形式。");
        const auto key = line.left(eq).trimmed();
        const auto value = line.mid(eq + 1).trimmed();
        if (!validKey.match(key).hasMatch())
            fail(quesail::trText(QStringLiteral("附加连接选项名称无效：%1")).arg(key));
        if (value.contains(QChar::Null))
            fail(quesail::trText(QStringLiteral("附加连接选项值包含无效字符：%1")).arg(key));
        if (forbiddenKey.match(key).hasMatch())
            fail("附加连接选项不允许包含密码或密钥参数，请使用连接凭据栏。");
        if (result.size() >= 32)
            fail("附加连接选项最多支持 32 项。");
        result.append({key, value});
    }
    return result;
}
void validateConnectionOptions(const ConnectionProfile& p){
    if (isObjectStorage(p.driver)) {
        if (p.host.trimmed().isEmpty() || p.host.contains(QChar(0)))
            fail("请填写对象存储 Endpoint 地址");
        if (p.user.contains(QChar(0)) || p.password.contains(QChar(0)))
            fail("AccessKey 凭据包含无效字符");
        if (p.port < 1 || p.port > 65535)
            fail("对象存储端口无效");
        return;
    }
    if (isCommProtocol(p.driver)) {
        if (p.driver == DatabaseKind::SerialPort) {
            if (p.host.trimmed().isEmpty() || p.host.contains(QChar(0)))
                fail("请选择或填写串口设备路径");
            if (p.comm.baudRate < 110 || p.comm.baudRate > 4000000)
                fail("串口波特率超出支持范围");
            if (p.comm.dataBits < 5 || p.comm.dataBits > 8)
                fail("串口数据位仅支持 5–8");
            if (p.comm.stopBits != 1 && p.comm.stopBits != 2)
                fail("串口停止位仅支持 1 或 2");
            if (p.comm.parity != QLatin1String("N") && p.comm.parity != QLatin1String("E") &&
                p.comm.parity != QLatin1String("O"))
                fail("串口校验位仅支持 N / E / O");
            return;
        }
        const bool serverMode = p.driver == DatabaseKind::TcpSocket && p.comm.mode == QLatin1String("server");
        if (!serverMode && (p.host.trimmed().isEmpty() || p.host.contains(QChar(0))))
            fail("请填写目标主机或地址");
        if (p.port < 1 || p.port > 65535)
            fail("通信端口必须在 1 至 65535 之间");
        return;
    }
    if (p.driver == DatabaseKind::Kubernetes) {
        if (p.kubernetes.kubeconfigPath.trimmed().isEmpty() && p.host.trimmed().isEmpty())
            fail("请选择 Kubeconfig 文件或填写 Kubernetes API Server 地址");
        if (p.kubernetes.kubeconfigPath.contains(QChar(0)) || p.host.contains(QChar(0)) ||
            p.kubernetes.defaultNamespace.contains(QChar(0)))
            fail("Kubernetes 配置包含无效字符");
        if (!p.kubernetes.kubeconfigPath.trimmed().isEmpty() &&
            !QFileInfo(p.kubernetes.kubeconfigPath.trimmed()).isFile())
            fail(quesail::trText(QStringLiteral("指定的 Kubeconfig 文件不存在：%1")).arg(p.kubernetes.kubeconfigPath.trimmed()));
        return;
    }
    if (p.driver == DatabaseKind::Ldap) {
        if (p.host.trimmed().isEmpty() || p.host.contains(QChar(0)))
            fail("请填写 LDAP 服务器主机");
        if (p.port < 1 || p.port > 65535)
            fail("LDAP 端口必须在 1 至 65535 之间");
        const auto filter = p.ldap.defaultFilter.trimmed();
        QString filterErr;
        if (!filter.isEmpty() && !validateLdapFilter(filter, &filterErr))
            fail(quesail::trText(QStringLiteral("LDAP 默认过滤器无效：%1")).arg(filterErr));
        return;
    }
    if (!p.advanced.extraOptions.trimmed().isEmpty())
        (void)parseConnectionExtraOptions(p.advanced.extraOptions);
    if (!p.advanced.clientTextEncoding.isEmpty()) {
        static const QRegularExpression validCodec(QStringLiteral("^[A-Za-z0-9._-]{1,32}$"));
        if (!validCodec.match(p.advanced.clientTextEncoding).hasMatch())
            fail("客户端文本编码名称无效。");
    }
    if (p.advanced.catalogObjectLimit != 0 &&
        (p.advanced.catalogObjectLimit < 100 || p.advanced.catalogObjectLimit > 50000))
        fail("对象树单目录加载上限须为 0（跟随全局）或 100 至 50000。");
    if (isInterSystems(p.driver) && p.interSystemsAtelierPort!=0 &&
        (p.interSystemsAtelierPort<1 || p.interSystemsAtelierPort>65535 || p.port==p.interSystemsAtelierPort))
        fail("Atelier 端口必须是与 JDBC 不同的有效 Web 端口。");
    if (p.driver == DatabaseKind::Ssh) {
        const auto &ssh = p.ssh;
        validateSshInlineJumps(ssh, p.id);
        if (ssh.host.isEmpty() || ssh.user.isEmpty() || ssh.host.contains(QChar(0)) || ssh.user.contains(QChar(0)))
            fail("请填写有效的 SSH 主机和用户名");
        if (ssh.port < 1 || ssh.port > 65535) fail("SSH 端口无效");
        const auto session=effectiveSshSessionOptions(p);
        if (session.connectTimeout<1 || session.connectTimeout>60 || session.operationTimeout<1 ||
            session.operationTimeout>300 || session.keepAliveSeconds<0 || session.keepAliveSeconds>3600)
            fail("SSH 超时或保活间隔超出允许范围");
        if (ssh.startupCommand.size()>maxSshStartupCommand || ssh.startupCommand.contains(QChar(0)))
            fail("SSH 登录后命令无效或超过 4096 字符");
        if (ssh.x11Screen < 0 || ssh.x11Screen > 63 || ssh.x11Display.contains(QChar(0)))
            fail("SSH X11 转发屏幕号或 DISPLAY 配置无效");
        if (ssh.portForwards.size() > 32)
            fail("单个 SSH 连接最多配置 32 条端口转发规则");
        for (const auto &rule : ssh.portForwards) {
            if (rule.bindHost.contains(QChar(0)) || rule.targetHost.contains(QChar(0)) || rule.name.contains(QChar(0)))
                fail("SSH 端口转发规则包含无效字符");
            if (rule.bindPort < 1 || rule.bindPort > 65535)
                fail("SSH 端口转发监听端口必须在 1 至 65535 之间");
            if (rule.mode != SshForwardMode::Dynamic) {
                if (rule.targetHost.trimmed().isEmpty() || rule.targetPort < 1 || rule.targetPort > 65535)
                    fail("本地/远程端口转发必须填写有效目标主机与端口");
            }
        }
        switch (ssh.authentication) {
        case SshAuthentication::Password:
        case SshAuthentication::Agent:
            return;
        case SshAuthentication::PublicKey:
        case SshAuthentication::PasswordAndKey: {
            const QFileInfo key(ssh.keyFile);
            if (!key.isFile() || !key.isReadable()) fail("请选择可读取的 SSH 私钥文件");
            return;
        }
        }
        fail("SSH 验证方式无效");
    }
    if (p.driver == DatabaseKind::SQLServer) {
        const int modeValue = int(p.advanced.sqlServerDriverMode);
        if (modeValue < int(SqlServerDriverMode::Automatic) || modeValue > int(SqlServerDriverMode::Odbc))
            fail("SQL Server 驱动模式选择无效");
        const auto driver = p.advanced.sqlServerOdbcDriver;
        if (driver != SqlServerOdbcDriver::Automatic && driver != SqlServerOdbcDriver::Driver18 &&
            driver != SqlServerOdbcDriver::Driver17)
            fail("SQL Server ODBC 驱动选择无效");
        if (!sqlServerUsesJdbcThin(p) && p.tls && !p.ssl.serverName.isEmpty() && driver == SqlServerOdbcDriver::Driver17)
            fail("自定义证书主机名需要 Microsoft ODBC Driver 18");
    }
    if(p.ssh.enabled && p.http.enabled)fail("SSH 和 HTTP 隧道不能同时启用");
    if (p.driver==DatabaseKind::SQLite) { const QString sqlErr = validateSqliteConnectionOptions(p); if (!sqlErr.isEmpty()) fail(sqlErr); }
    if (p.driver==DatabaseKind::SQLite && p.ssh.enabled &&
        (!p.database.startsWith('/') || p.database.contains(QChar(0))))
        fail("请填写远端 SQLite 文件的绝对路径");
    if(p.driver==DatabaseKind::OceanBaseOracle) {
        static const QRegularExpression login(R"(^[^@#\s\x00]+@[^@#\s\x00]+(?:#[^@#\s\x00]+)?$)");
        if(!login.match(p.user).hasMatch())fail("请填写用户@租户，使用代理集群时可填写用户@租户#集群");
        if(p.host.isEmpty() || p.port<1 || p.port>65535)fail("OceanBase 主机或端口无效");
        if(p.readOnly)fail("此模式请使用服务端只读账号");
        if(!p.advanced.socketFile.isEmpty())fail("OceanBase Oracle 模式使用 TCP 主机与端口");
        if(p.tls && p.ssl.verification!=SslVerification::Encryption && p.ssl.caFile.isEmpty())
            fail("校验证书时需要提供 CA 证书文件");
        if(p.tls && (!p.ssl.serverName.isEmpty() || (p.ssh.enabled && p.ssl.verification==SslVerification::Identity)))
            fail("OceanBase Connector/C 当前仅支持对直连主机验证证书身份");
    }
    if (p.driver == DatabaseKind::ZooKeeper) {
        auto host = p.host;
        if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1,host.size()-2);
        static const QRegularExpression hostname(R"(^[A-Za-z0-9_.-]+$)");
        if ((!hostname.match(host).hasMatch() && QHostAddress(host).isNull()) || p.port<1 || p.port>65535)
            fail("请填写 ZooKeeper 服务器主机和端口");
        if (p.tls) fail("此 ZooKeeper 客户端路径使用普通 TCP 或 SSH 隧道");
        if (p.user.contains(':') || p.user.contains(QChar(0)) || p.password.contains(QChar(0)))
            fail("ZooKeeper Digest 凭据格式无效");
    }
    if (p.driver == DatabaseKind::RocketMq) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535)
            fail("请填写 RocketMQ NameServer 主机和端口");
        if (p.tls || p.ssh.enabled || p.http.enabled || !p.user.isEmpty() || !p.password.isEmpty())
            fail("此 RocketMQ 配置使用可信网络内的 NameServer / Broker 直连，无 TLS 或 ACL 凭据");
    }
    if (p.driver == DatabaseKind::Kafka) {
        auto host = p.host;
        if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1,host.size()-2);
        static const QRegularExpression hostname(R"(^[A-Za-z0-9_.-]+$)");
        if ((!hostname.match(host).hasMatch() && QHostAddress(host).isNull()) || p.port<1 || p.port>65535)
            fail("请填写 Kafka Broker 主机和端口");
        if (p.ssh.enabled || p.http.enabled) fail("Kafka 客户端需能直接访问 Broker 公告的地址");
        if (!QStringList{"","PLAIN","SCRAM-SHA-256","SCRAM-SHA-512"}.contains(p.kafkaSasl) ||
            p.user.contains(QChar(0)) || p.password.contains(QChar(0))) fail("Kafka SASL 配置无效");
        if (!p.user.isEmpty() && !p.tls && (p.kafkaSasl.isEmpty() || p.kafkaSasl=="PLAIN"))
            fail("Kafka SASL/PLAIN 需要 TLS");
        if (p.tls && (p.ssl.certificateFile.isEmpty() != p.ssl.keyFile.isEmpty() ||
                      !p.ssl.serverName.isEmpty() || !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("Kafka TLS 使用 Broker 地址校验证书，客户端证书与私钥需一起提供");
    }
    if (p.driver == DatabaseKind::Ignite3) {
        auto host=p.host;
        if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
        static const QRegularExpression hostname(R"(^[A-Za-z0-9_.-]+$)");
        if ((!hostname.match(host).hasMatch() && QHostAddress(host).isNull()) || p.port<1 || p.port>65535)
            fail("请填写有效的 Ignite 3 客户端地址");
        if (p.database.size()>128 || p.database.contains(QChar(0))) fail("Ignite 3 Schema 名称无效");
        if (p.tls || p.readOnly) fail("此 Ignite 3 路径使用 TCP 或 SSH 隧道及服务端权限");
    }
    if (p.driver == DatabaseKind::Tdengine) {
        const QFileInfo sdk(p.tdWsLibrary);
        if (!sdk.isAbsolute() || !sdk.isFile() || !sdk.isReadable()) fail("请选择官方 libtaosws 或 libtaos 客户端库");
        if (p.host.isEmpty() || p.port<1 || p.port>65535 || p.user.isEmpty() || p.user.contains(QChar(0)) ||
            p.password.contains(QChar(0))) fail("请填写有效的 TDengine 地址和凭据");
        static const QRegularExpression database(R"(^[A-Za-z0-9_]{0,64}$)");
        if (!database.match(p.database).hasMatch()) fail("TDengine 初始数据库名称无效");
        if (p.tls && (p.ssh.enabled || !p.ssl.caFile.isEmpty() || !p.ssl.serverName.isEmpty() ||
                      !p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty()))
            fail("此 TDengine WSS 客户端使用直连及系统证书");
        if (p.readOnly) fail("请使用服务端授权的只读账号");
    }
    if (p.driver == DatabaseKind::Access) {
        const QFileInfo file(p.database);
        if (!file.isFile() || !file.isReadable() ||
            !QStringList{"mdb","accdb"}.contains(file.suffix().toLower()))
            fail("请选择可读取的 Access MDB 或 ACCDB 文件");
        if (QDir::fromNativeSeparators(file.absoluteFilePath()).startsWith("//") ||
            file.absoluteFilePath().contains(';') || file.absoluteFilePath().contains(QChar(0)))
            fail("Access 连接需要本地数据库文件路径");
        if (p.ssh.enabled || p.http.enabled || p.tls) fail("Access 文件连接使用本地 JDBC");
        if (!p.readOnly && (!file.isWritable() || !QFileInfo(file.absolutePath()).isWritable()))
            fail("请为 Access 文件及其所在目录提供写入权限，或使用只读连接。");
    }
    if (p.driver == DatabaseKind::BigQuery) {
        const QHostAddress address(p.host);
        static const QRegularExpression resource(R"(^[a-z][a-z0-9-]{0,62}(?:\.[A-Za-z0-9_]{1,1024})?$)");
        static const QRegularExpression region(R"(^[A-Za-z0-9-]{1,63}$)");
        static const QRegularExpression token(R"(^[!-~]{1,8192}$)");
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535 || !resource.match(p.database).hasMatch())
            fail("请填写 BigQuery 端点和项目，数据库可用 项目.数据集 格式");
        if (!p.bigQueryLocation.isEmpty() && !region.match(p.bigQueryLocation).hasMatch())
            fail("BigQuery 作业区域格式无效");
        if (!p.bigQueryMaxBilled.isEmpty()) {
            bool ok = false;
            const auto budget = p.bigQueryMaxBilled.toLongLong(&ok);
            if (!ok || budget < 1 || QString::number(budget) != p.bigQueryMaxBilled)
                fail("扫描预算须为正整数字节数");
        }
        if (p.ssh.enabled || p.http.enabled || !p.user.isEmpty())
            fail("请使用 BigQuery REST 端点与 Google IAM 授权");
        if (p.tls && !p.password.isEmpty() && !token.match(p.password).hasMatch())
            fail("BigQuery OAuth 访问令牌格式无效");
        if (!p.tls && ((p.host.compare("localhost",Qt::CaseInsensitive) != 0 && !address.isLoopback()) ||
                      !p.password.isEmpty()))
            fail("BigQuery 明文连接仅用于本机模拟器，且不携带 OAuth 令牌");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("BigQuery HTTPS 使用服务器证书验证和可选 CA 文件");
    }
    if (p.driver == DatabaseKind::CnosDb) {
        if (p.host.isEmpty() || p.port<1 || p.port>65535 || p.user.isEmpty() || p.user.contains(':') ||
            p.user.contains(QChar(0)) || p.password.contains(QChar(0))) fail("请填写有效的 CnosDB 主机、端口和用户名");
        if (p.database.size()>256 || p.cnosTenant.size()>256 ||
            p.database.contains(QChar(0)) || p.cnosTenant.contains(QChar(0))) fail("CnosDB 租户或数据库名称无效");
        if (!p.advanced.initialSql.trimmed().isEmpty()) fail("CnosDB HTTP 使用每次请求的租户与数据库设置");
        if (p.readOnly) fail("请使用服务端授权的只读账号");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("CnosDB HTTPS 使用服务器证书验证和可选 CA 文件");
    }
    if (p.driver == DatabaseKind::Databend) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535 || p.user.isEmpty() || p.user.contains(':'))
            fail("请填写 Databend HTTP 服务主机、端口和用户名");
        static const QRegularExpression warehouse(R"(^[A-Za-z0-9_.-]{0,128}$)");
        if (!warehouse.match(p.databendWarehouse).hasMatch()) fail("Databend Warehouse 名称无效");
        if (p.readOnly) fail("请使用服务端授权的只读账号");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("Databend HTTPS 使用服务器证书验证和可选 CA 文件");
    }
    if (isEtcd(p.driver)) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535) fail("请填写 etcd 服务主机和端口");
        if (p.database.toUtf8().size() > 4096 || p.database.contains(QChar(0)) ||
            (p.driver == DatabaseKind::EtcdV2 && !p.database.isEmpty() && !p.database.startsWith('/')))
            fail("etcd 起始键前缀无效");
        if (p.user.contains(QChar(0)) || p.password.contains(QChar(0)) ||
            (p.driver == DatabaseKind::EtcdV2 && p.user.contains(':')))
            fail("etcd 凭据格式无效");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("etcd HTTPS 使用服务器证书验证和可选 CA 文件");
    }
    if (p.driver == DatabaseKind::RabbitMq) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535) fail("请填写 RabbitMQ 管理主机和端口");
        if (p.user.isEmpty() || p.user.contains(':') || p.user.contains(QChar(0)) || p.password.contains(QChar(0)))
            fail("请填写有效的 RabbitMQ 管理账号");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("RabbitMQ HTTPS 使用服务器证书验证和可选 CA 文件");
    }
    if (p.driver == DatabaseKind::Firebird) {
        const QString fbErr = validateFirebirdConnectionOptions(p);
        if (!fbErr.isEmpty()) fail(fbErr);
    }
    if (p.driver==DatabaseKind::DuckDb) { const QString duckErr = validateDuckDbConnectionOptions(p); if (!duckErr.isEmpty()) fail(duckErr); }
    if (p.driver == DatabaseKind::DocumentDb && !p.tls && !p.ssh.enabled &&
        !QHostAddress(p.host).isLoopback() && p.host.compare("localhost", Qt::CaseInsensitive) != 0)
        fail("Amazon DocumentDB 远程连接需要 TLS");
    if (p.driver==DatabaseKind::ClickHouse || isMongoFamily(p.driver)) {
        if (p.host.isEmpty() || p.port<1 || p.port>65535) fail("请填写有效的主机和端口");
        if (p.readOnly) fail("请使用服务端授权的只读账号");
        if (p.tls && (p.ssh.enabled || !p.ssl.serverName.isEmpty() || !p.ssl.certificateFile.isEmpty() ||
                      !p.ssl.keyFile.isEmpty() || !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("此驱动的 TLS 使用直连主机和系统或自选 CA，暂不支持以上自定义参数");
    }
    if(isRedisFamily(p.driver)) {
        bool numeric=false;
        const auto index=p.database.toInt(&numeric);
        const auto name = databaseKindName(p.driver);
        if(p.host.isEmpty() || p.port<1 || p.port>65535)fail(quesail::trText(QStringLiteral("%1 主机或端口无效")).arg(name));
        if(!p.database.isEmpty() && (!numeric || index<0))fail(quesail::trText(QStringLiteral("%1 数据库编号须为非负整数")).arg(name));
        if(p.tls && (!p.ssl.keyFile.isEmpty() || !p.ssl.certificateFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail(quesail::trText(QStringLiteral("%1 TLS 使用系统或指定 CA 和服务器身份校验")).arg(name));
        if(!p.advanced.socketFile.isEmpty())fail(quesail::trText(QStringLiteral("%1 使用 TCP 主机与端口")).arg(name));
        if (p.driver==DatabaseKind::Redis && p.redis.mode==RedisMode::Cluster && index!=0)
            fail("Redis Cluster 仅支持 db0");
        if (p.redis.mode == RedisMode::Sentinel &&
            (p.redis.sentinelMaster.trimmed().isEmpty() || p.redis.sentinelMaster.size() > 255))
            fail("请填写 Sentinel 监控的主节点名称");
        if (p.redis.extraSeeds.size() > 8) fail("最多配置 8 个备用 Redis 节点");
    }
    if (nativeWireProfile(p.driver)) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535 || p.user.isEmpty())
            fail("请填写服务主机、端口和账号");
        if (p.readOnly && !isMySqlFamily(p.driver) && !usesPostgresCatalogDdl(p.driver) && !isStreamingSql(p.driver))
            fail("请使用服务端授权的只读账号");
    }
    if(isManualJdbc(p.driver)) validateManualJdbc(p);
    else if(supportsDirectJdbcUrlMode(p.driver) && !p.jdbcConnectionUrl.trimmed().isEmpty()) { if(const auto err=validateDirectJdbcUrl(p.jdbcConnectionUrl); !err.isEmpty()) fail(err); }
    if (p.driver == DatabaseKind::Snowflake && p.advanced.snowflakeAuthMode == SnowflakeAuthMode::KeyPair) {
        const QString resolvedKey = expandLocalPath(p.advanced.snowflakePrivateKeyFile);
        const QFileInfo keyFile(resolvedKey);
        if (resolvedKey.isEmpty() || !keyFile.isFile() || !keyFile.isReadable())
            fail("Snowflake 密钥对认证需要选择可读取的私钥文件");
    }
    validateConnectionProxy(p);
    if(usesJdbcDriver(p.driver)) {
        const QFileInfo jar(jdbcJarPath(p.driver,p.jdbcDriverJar));
        if(!jar.isFile() || !jar.isReadable() || jar.suffix().compare("jar",Qt::CaseInsensitive)!=0)
            fail("请选择数据库官方 JDBC JAR 文件");
    }
    if (isTrinoFamily(p.driver)) {
        if (p.jdbcConnectionUrl.trimmed().isEmpty() && (p.host.isEmpty() || p.port < 1 || p.port > 65535)) fail("请填写协调器主机、端口和用户名");
        if (p.user.isEmpty()) fail("请填写协调器主机、端口和用户名");
        if (!p.tls && !p.password.isEmpty()) fail("Trino 和 PrestoSQL 的密码认证需要 HTTPS");
        if (p.tls && (p.ssh.enabled || !p.ssl.serverName.isEmpty() || !p.ssl.certificateFile.isEmpty() ||
                      !p.ssl.keyFile.isEmpty() || !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("此 JDBC 配置的 HTTPS 使用直连主机和系统或自选信任库");
        if (p.readOnly) fail("请使用服务端授权的只读账号");
    }
    if (isHttpMetadataService(p.driver)) validateHttpService(p);
    if (p.driver == DatabaseKind::Nats) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535) fail("请填写 NATS 服务地址与端口");
        if (p.user.contains(QChar(0)) || p.password.contains(QChar(0))) fail("NATS 凭据格式无效");
        if ((!p.user.isEmpty() || !p.password.isEmpty()) && !p.tls && !p.ssh.enabled &&
            !QHostAddress(p.host).isLoopback() && p.host.compare("localhost", Qt::CaseInsensitive) != 0)
            fail("远程 NATS 凭据需要 TLS 或 SSH 隧道");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("NATS TLS 使用 CA 证书与主机名验证");
    }
    if (p.driver == DatabaseKind::Mqtt) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535) fail("请填写 MQTT Broker 服务地址与端口");
        if (p.user.toUtf8().size() > 4096 || p.password.toUtf8().size() > 4096 ||
            p.user.contains(QChar(0)) || (!p.password.isEmpty() && p.user.isEmpty()))
            fail("MQTT 凭据格式无效");
        if ((!p.user.isEmpty() || !p.password.isEmpty()) && !p.tls && !p.ssh.enabled &&
            !QHostAddress(p.host).isLoopback() && p.host.compare("localhost",Qt::CaseInsensitive)!=0)
            fail("远程 MQTT 凭据需要 TLS 或 SSH 隧道");
        if (p.tls && (!p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("MQTT TLS 使用 CA 证书与主机名验证");
    }
    if (p.driver == DatabaseKind::NebulaGraph) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535 || p.user.isEmpty())
            fail("请填写 NebulaGraph Graph Service 主机、端口和账号");
        if (p.database.toUtf8().size() > 256 || p.database.contains('`') ||
            p.database.contains(QRegularExpression("[\\x00-\\x1f\\x7f]")))
            fail("NebulaGraph 图空间名称无效");
        if (p.tls && (p.ssh.enabled || !p.ssl.serverName.isEmpty() || !p.ssl.certificateFile.isEmpty() ||
                      !p.ssl.keyFile.isEmpty() || !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail("NebulaGraph TLS 验证服务端主机名，可配置 CA 证书。SSH 隧道请单独使用");
        if (p.readOnly) fail("请使用 NebulaGraph 服务端授予 GUEST 角色的账号");
    }
    if (p.driver == DatabaseKind::Neo4j) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535) fail("请填写 Neo4j Bolt 主机和端口");
        if (!p.password.isEmpty() && p.user.isEmpty()) fail("请填写 Neo4j 账号");
        if (p.tls && (p.ssh.enabled || !p.ssl.caFile.isEmpty() || !p.ssl.serverName.isEmpty() ||
                      !p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() || !p.ssl.ciphers.isEmpty() ||
                      !p.ssl.tlsVersions.isEmpty()))
            fail("Neo4j Bolt TLS 使用 Java 系统信任库和连接主机名，可另选 SSH 隧道");
    }
    if (p.driver == DatabaseKind::IoTDb) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535 || p.user.isEmpty()) fail("请填写 IoTDB 主机、端口和账号");
        if (p.tls) fail("当前 IoTDB RPC 连接支持 SSH 加密隧道");
        if (p.readOnly) fail("请使用 IoTDB 服务端授权的只读账号");
        if (p.database.size() > 512 || p.database.contains(QChar(0))) fail("IoTDB 数据库名称无效");
    }
    if (isCqlFamily(p.driver)) validateCassandraConnectionProfile(p);
    if (isHiveThrift(p.driver)) {
        static const QRegularExpression schema("^[A-Za-z0-9_]+$");
        static const QRegularExpression httpPath("^[A-Za-z0-9_-]+(?:/[A-Za-z0-9_-]+)*$");
        static const QRegularExpression principal("^[A-Za-z0-9_-]+/[A-Za-z0-9_.-]+@[A-Za-z0-9_.-]+$");
        if (p.jdbcConnectionUrl.trimmed().isEmpty() && (p.host.isEmpty() || p.port < 1 || p.port > 65535)) fail("请填写 Thrift Server 主机和端口");
        const auto jdbcSchema=p.driver==DatabaseKind::SparkSql && !p.sparkJdbcSchema.isNull() ? p.sparkJdbcSchema : p.database;
        if (!jdbcSchema.isEmpty() && !schema.match(jdbcSchema).hasMatch()) fail("初始 Schema 仅支持字母、数字和下划线");
        if (!p.hiveHttpPath.isEmpty() && !httpPath.match(p.hiveHttpPath).hasMatch()) fail("请输入有效的 Thrift HTTP 路径，如 cliservice");
        if (!p.hivePrincipal.isEmpty()) {
            if (!principal.match(p.hivePrincipal).hasMatch()) fail("Kerberos 服务主体格式应为 service/host@REALM");
            const QFileInfo java(p.hiveJava);
            if (!java.isAbsolute() || !java.isFile() || !java.isExecutable() ||
                (java.fileName() != "java" && java.fileName().compare("java.exe",Qt::CaseInsensitive) != 0))
                fail("Hive Kerberos 需要选择 Java 17 的 bin/java 可执行文件");
            if (!p.hiveKrb5Config.isEmpty() && !QFileInfo(p.hiveKrb5Config).isReadable())
                fail("请选择可读取的 krb5.conf 文件");
        }
        if (p.tls) fail("当前 Thrift 直连配置支持 binary 或 HTTP。加密传输请选择 SSH 隧道");
        if (p.readOnly) fail("请使用服务端授权的只读账号");
    }
    if (isSpanner(p.driver)) {
        static const QRegularExpression resource(
            R"(^projects/[A-Za-z0-9-]{1,63}/instances/[a-z0-9-]{1,63}/databases/[a-z0-9_-]{1,63}$)");
        if (!resource.match(p.database).hasMatch())
            fail("请输入 projects/项目/instances/实例/databases/数据库 格式的资源名称");
        const auto address = QHostAddress(p.host);
        if (!p.tls && p.host.compare("localhost",Qt::CaseInsensitive) != 0 && !address.isLoopback())
            fail("Spanner 明文连接仅用于本机模拟器，请使用回环地址");
        if (p.ssh.enabled || !p.user.isEmpty() || !p.password.isEmpty() ||
            (p.tls && (!p.ssl.caFile.isEmpty() || !p.ssl.serverName.isEmpty() ||
                       !p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() ||
                       !p.ssl.tlsVersions.isEmpty() || !p.ssl.ciphers.isEmpty())))
            fail("Spanner 云端连接使用系统证书和 Google 应用默认凭据");
    }
    if (isInterSystems(p.driver)) {
        static const QRegularExpression namespaceName("^[%A-Za-z0-9][A-Za-z0-9_-]{0,127}$");
        if (!namespaceName.match(p.database).hasMatch())
            fail("请填写有效的 Namespace，例如 USER 或 %SYS");
        if (p.user.isEmpty()) fail("请填写 InterSystems 数据库用户名");
        if (p.driver == DatabaseKind::Cache && !p.cacheJava.isEmpty()) {
            const QFileInfo java(p.cacheJava);
            if (!java.isAbsolute() || !java.isFile() || !java.isExecutable() ||
                (java.fileName() != "java" && java.fileName().compare("java.exe",Qt::CaseInsensitive) != 0))
                fail("请选择 Java 17 的 bin/java 可执行文件");
        }
    }
    if(usesJdbcCatalog(p.driver)) {
        if(p.tls && !isSpanner(p.driver))fail("此 JDBC 类型的图形连接配置暂未提供原生 SSL；可选择 SSH 隧道");
        if(p.driver==DatabaseKind::H2 && p.h2File) {
            if(p.ssh.enabled)fail("H2 本地数据库文件不使用 SSH 隧道");
            const QFileInfo file(p.database);
            if(!file.isFile() || !file.fileName().endsWith(".mv.db",Qt::CaseInsensitive))
                fail("请选择已存在的 H2 .mv.db 文件");
        } else {
            if(p.jdbcConnectionUrl.trimmed().isEmpty() && (p.host.isEmpty() || p.port<1 || p.port>65535))fail("主机或端口无效");
            if(p.jdbcConnectionUrl.trimmed().isEmpty() && p.database.isEmpty())fail("请填写数据库名称");
        }
        if(p.readOnly)fail("请使用服务器授权的只读账号");
    }
    if(p.driver==DatabaseKind::Dameng) {
        if(p.jdbcConnectionUrl.trimmed().isEmpty() && (p.host.isEmpty() || p.port<1 || p.port>65535))fail("达梦主机或端口无效");
        if(p.user.isEmpty())fail("请填写达梦用户名");
        if(p.tls) {
            const QFileInfo directory(p.ssl.damengKeystoreDirectory);
            const QFileInfo keystore(QDir(directory.absoluteFilePath()).filePath(".keystore"));
            if(!directory.isDir() || !keystore.isFile() || !keystore.isReadable())
                fail("请选择包含 .keystore 的达梦 SSL 证书目录");
        }
    }
    if(p.advanced.connectTimeout<1 || p.advanced.connectTimeout>600)fail("连接超时须在 1 至 600 秒之间");
    if(p.ssh.enabled){if(!p.advanced.socketFile.isEmpty())fail("SSH 隧道使用数据库主机和端口，请取消本地 Socket 文件");if(p.ssh.host.isEmpty() || p.ssh.user.isEmpty())fail("请填写 SSH 主机和用户名");if(p.ssh.port<1 || p.ssh.port>65535)fail("SSH 端口无效");if((p.ssh.authentication==SshAuthentication::PublicKey || p.ssh.authentication==SshAuthentication::PasswordAndKey) && !QFileInfo(expandLocalPath(p.ssh.keyFile)).isFile())fail("请选择可读取的 SSH 私钥文件");validateSshInlineJumps(p.ssh,p.id);}
    if(p.http.enabled){if(!quesail::isMySqlFamily(p.driver) && !usesNativePostgres(p.driver) && p.driver!=DatabaseKind::SQLite)fail("该引擎不支持 HTTP 脚本隧道");QUrl url(p.http.url);if(!url.isValid() || url.host().isEmpty() || (url.scheme()!="http" && url.scheme()!="https"))fail("HTTP 隧道需要完整的 http / https 地址");if(!url.userInfo().isEmpty())fail("请在验证区域填写 HTTP 凭据，不要把密码写入网址");}
    if(p.tls && p.driver!=DatabaseKind::Dameng && !p.http.enabled)for(const auto& path:{p.ssl.caFile,p.ssl.certificateFile,p.ssl.keyFile})if(!path.trimmed().isEmpty() && !QFileInfo(expandLocalPath(path)).isFile())fail(quesail::trText(QStringLiteral("证书或密钥文件不存在：%1")).arg(path));
    if(p.tls && p.driver!=DatabaseKind::Dameng && !p.http.enabled && (!p.ssl.certificateFile.isEmpty() != !p.ssl.keyFile.isEmpty()))fail("客户端证书与私钥需要同时提供");
}
QString oracleConnectDescriptor(const ConnectionProfile& p){
    static const QRegularExpression identifier("^[A-Za-z0-9_.:-]+$");
    if(p.oracle.addressKind==OracleAddressKind::TNS){if(p.ssh.enabled)fail("TNS 别名请在 TNS 配置中设置隧道地址；应用 SSH 隧道请使用基本连接");if(!identifier.match(p.database).hasMatch())fail("TNS 网络服务名包含无效字符");return p.database;}
    auto host=p.transportHost.isEmpty()?p.host:p.transportHost;host.remove('[');host.remove(']');
    if(!identifier.match(host).hasMatch() || !identifier.match(p.database).hasMatch())fail("Oracle 主机或服务名包含无效字符");
    auto text=QString("(DESCRIPTION=(CONNECT_TIMEOUT=%1)(TRANSPORT_CONNECT_TIMEOUT=%1)(ADDRESS=(PROTOCOL=%2)(HOST=%3)(PORT=%4))(CONNECT_DATA=(%5=%6))")
        .arg(p.advanced.connectTimeout).arg(p.tls?"TCPS":"TCP",host).arg(p.transportPort?p.transportPort:p.port).arg(p.oracle.addressKind==OracleAddressKind::SID?"SID":"SERVICE_NAME",p.database);
    if(p.tls){auto quote=[](QString value){if(value.contains('"') || value.contains('\n') || value.contains('\r') || value.contains('(') || value.contains(')'))fail("Oracle SSL 参数包含不支持的字符");return "\""+value+"\"";};
        if(p.ssh.enabled && p.ssl.verification==SslVerification::Identity && p.ssl.serverDN.isEmpty())fail("通过 SSH 验证 Oracle 服务器身份时，请填写服务器证书 DN");
        text+="(SECURITY=(SSL_SERVER_DN_MATCH="+QString(p.ssl.verification==SslVerification::Identity?"YES":"NO")+")";
        if(!p.ssl.walletDirectory.isEmpty())text+="(MY_WALLET_DIRECTORY="+quote(p.ssl.walletDirectory)+")";
        if(!p.ssl.serverDN.isEmpty())text+="(SSL_SERVER_CERT_DN="+quote(p.ssl.serverDN)+")";text+=")";
    }return text+")";
}

bool oracleUsesJdbcThin(const ConnectionProfile &p) {
    return p.driver == DatabaseKind::Oracle && p.oracle.driverMode == OracleDriverMode::Thin &&
           jdbcBridgeSupported();
}

bool sqlServerUsesJdbcThin(const ConnectionProfile &p) {
    if (p.driver != DatabaseKind::SQLServer || !jdbcBridgeSupported())
        return false;
    if (p.advanced.sqlServerDriverMode == SqlServerDriverMode::JdbcThin)
        return true;
    if (p.advanced.sqlServerDriverMode == SqlServerDriverMode::Odbc)
        return false;
    return p.advanced.sqlServerOdbcDriver == SqlServerOdbcDriver::Automatic &&
           (!p.jdbcDriverJar.trimmed().isEmpty() || !managedJdbcJar(DatabaseKind::SQLServer).isEmpty());
}

QString buildOracleJdbcUrl(const ConnectionProfile &p) {
    return QStringLiteral("jdbc:oracle:thin:@") + oracleConnectDescriptor(p);
}

QString buildSqlServerJdbcUrl(const ConnectionProfile &p) {
    auto effectiveHost = (p.transportHost.isEmpty() ? p.host : p.transportHost).trimmed();
    if (effectiveHost.startsWith('[') && effectiveHost.endsWith(']'))
        effectiveHost = effectiveHost.mid(1, effectiveHost.size() - 2);
    if (effectiveHost.isEmpty() || effectiveHost.contains(';') || effectiveHost.contains('{') ||
        effectiveHost.contains('}') || effectiveHost.contains(QChar(0)))
        fail("SQL Server 主机地址无效");
    for (const QChar ch : effectiveHost) {
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7f)
            fail("SQL Server 主机地址无效");
    }
    const int effectivePort = p.transportPort ? p.transportPort : p.port;
    if (effectivePort < 1 || effectivePort > 65535)
        fail("SQL Server 端口必须在 1 至 65535 之间");
    if (QHostAddress(effectiveHost).protocol() == QAbstractSocket::IPv6Protocol && !effectiveHost.contains('%'))
        effectiveHost = '[' + effectiveHost + ']';
    return QStringLiteral("jdbc:sqlserver://%1:%2").arg(effectiveHost).arg(effectivePort);
}

bool sqlServerUsesExternalAuth(const ConnectionProfile& p) {
    if (p.driver != DatabaseKind::SQLServer)
        return false;
    switch (p.advanced.sqlServerAuthMode) {
    case SqlServerAuthMode::WindowsIntegrated:
    case SqlServerAuthMode::AzureEntraInteractive:
    case SqlServerAuthMode::AzureEntraDefault:
        return true;
    case SqlServerAuthMode::SqlPassword:
    case SqlServerAuthMode::AzureEntraPassword:
        return false;
    }
    return false;
}

QString buildSqlServerOdbcConnectionString(const ConnectionProfile& p, const QString& driver) {
    auto escaped = [](QString s) {
        s.replace('}', "}}");
        return '{' + s + '}';
    };
    if (p.host.contains(';') || p.host.contains('{') || p.host.contains('}'))
        fail("主机名不能包含 ODBC 分隔符");
    const auto effectiveHost = p.transportHost.isEmpty() ? p.host : p.transportHost;
    const int effectivePort = p.transportPort ? p.transportPort : p.port;
    QString text = "DRIVER=" + escaped(driver) + ";SERVER=" +
                   escaped(effectiveHost + "," + QString::number(effectivePort));
    if (!p.database.isEmpty())
        text += ";DATABASE=" + escaped(p.database);
    switch (p.advanced.sqlServerAuthMode) {
    case SqlServerAuthMode::SqlPassword:
        text += ";UID=" + escaped(p.user) + ";PWD=" + escaped(p.password);
        break;
    case SqlServerAuthMode::WindowsIntegrated:
        text += ";Trusted_Connection=yes";
        break;
    case SqlServerAuthMode::AzureEntraPassword:
        text += ";Authentication=ActiveDirectoryPassword;UID=" + escaped(p.user) + ";PWD=" + escaped(p.password);
        break;
    case SqlServerAuthMode::AzureEntraInteractive:
        text += ";Authentication=ActiveDirectoryInteractive";
        if (!p.user.isEmpty())
            text += ";UID=" + escaped(p.user);
        break;
    case SqlServerAuthMode::AzureEntraDefault:
        text += ";Authentication=ActiveDirectoryDefault";
        if (!p.user.isEmpty())
            text += ";UID=" + escaped(p.user);
        break;
    }
    text += ";Encrypt=" + QString(p.tls ? "yes" : "no") +
            ";TrustServerCertificate=" + QString(p.ssl.verification == SslVerification::Encryption ? "yes" : "no") +
            ";APP=" + escaped(p.advanced.applicationName) + ";";
    if (p.tls && !p.ssl.serverName.isEmpty()) {
        if (!driver.contains("18"))
            fail("服务器主机名验证需要 Microsoft ODBC Driver 18");
        text += "HostNameInCertificate=" + escaped(p.ssl.serverName) + ";";
    }
    return text;
}

bool usesDynamicCredentials(const ConnectionProfile& p) {
    return p.cloudAuth.provider != CloudAuthProvider::None ||
           p.secretReference.kind != SecretManagerKind::None;
}

bool snowflakeUsesExternalAuth(const ConnectionProfile& p) {
    return p.driver == DatabaseKind::Snowflake &&
           (p.advanced.snowflakeAuthMode == SnowflakeAuthMode::ExternalBrowserSso ||
            p.advanced.snowflakeAuthMode == SnowflakeAuthMode::KeyPair);
}

bool usesExternalDatabaseAuth(const ConnectionProfile& p) {
    return sqlServerUsesExternalAuth(p) ||
           snowflakeUsesExternalAuth(p) ||
           usesDynamicCredentials(p) ||
           (p.driver == DatabaseKind::Oracle && p.oracle.externalAuthentication);
}

QVector<QPair<QString, QString>> buildSnowflakeJdbcAuthProperties(const ConnectionProfile& p) {
    if (p.driver != DatabaseKind::Snowflake)
        return {};
    switch (p.advanced.snowflakeAuthMode) {
    case SnowflakeAuthMode::Password:
        return {};
    case SnowflakeAuthMode::ExternalBrowserSso:
        return {{QStringLiteral("authenticator"), QStringLiteral("externalbrowser")}};
    case SnowflakeAuthMode::KeyPair: {
        QVector<QPair<QString, QString>> props{
            {QStringLiteral("authenticator"), QStringLiteral("SNOWFLAKE_JWT")},
            {QStringLiteral("private_key_file"), p.advanced.snowflakePrivateKeyFile},
        };
        if (!p.password.isEmpty())
            props.append({QStringLiteral("private_key_file_pwd"), p.password});
        return props;
    }
    }
    return {};
}

bool supportsConnectionProxy(DatabaseKind kind) {
    return isHttpMetadataService(kind) ||
           kind == DatabaseKind::Databend ||
           kind == DatabaseKind::CnosDb ||
           isEtcd(kind) ||
           kind == DatabaseKind::RabbitMq ||
           kind == DatabaseKind::BigQuery ||
           (usesJdbcDriver(kind) && kind != DatabaseKind::Access);
}

void validateConnectionProxy(const ConnectionProfile& p) {
    if (p.proxy.type == ConnectionProxyType::None)
        return;
    if (!supportsConnectionProxy(p.driver))
        fail("当前数据库类型不支持应用级网络代理，请使用 SSH 隧道");
    if (p.ssh.enabled || p.http.enabled)
        fail("网络代理不能与 SSH 隧道或 HTTP 隧道同时启用");
    const QString host = p.proxy.host.trimmed();
    if (host.isEmpty() || host.contains(QRegularExpression(QStringLiteral("[\\s\\x00-\\x1f\\x7f]"))))
        fail("请填写有效的代理服务器主机地址");
    if (p.proxy.port < 1 || p.proxy.port > 65535)
        fail("代理服务器端口须在 1 至 65535 之间");
    if (p.proxy.user.contains(QChar::Null) || p.proxy.password.contains(QChar::Null))
        fail("代理认证凭据包含无效字符");
}

bool inspectJdbcUrlSecurity(const QString &jdbcUrl, QStringList *findings) {
    if (findings)
        findings->clear();
    const QString decoded = QUrl::fromPercentEncoding(jdbcUrl.toUtf8());
    const QString lower = decoded.toLower();

    struct DangerousToken {
        const char *needle;
        const char *label;
    };
    static constexpr DangerousToken kForbidden[] = {
        {"allowloadlocalinfile=true", "allowLoadLocalInfile=true"},
        {"allowurlinlocalinfile=true", "allowUrlInLocalInfile=true"},
        {"autodeserialize=true", "autoDeserialize=true"},
        {"queryinterceptors=", "queryInterceptors"},
        {"statementinterceptors=", "statementInterceptors"},
        {"socketfactory=", "socketFactory"},
        {"socketfactoryarg=", "socketFactoryArg"},
        {"init=runscript", "INIT=RUNSCRIPT"},
        {"loggerfile=", "loggerFile"},
        {"authenticationpluginclassname=", "authenticationPluginClassName"}
    };

    QStringList hits;
    for (const auto &entry : kForbidden) {
        if (lower.contains(QLatin1String(entry.needle)))
            hits.append(QString::fromLatin1(entry.label));
    }
    if (findings)
        *findings = hits;
    return hits.isEmpty();
}

QString effectiveTlsSniHost(const QString &host, const QString &configuredSni) {
    QString candidate = configuredSni.trimmed().isEmpty() ? host.trimmed() : configuredSni.trimmed();
    if (candidate.startsWith(QLatin1Char('[')) && candidate.endsWith(QLatin1Char(']')) && candidate.size() > 2)
        candidate = candidate.mid(1, candidate.size() - 2).trimmed();
    if (candidate.isEmpty())
        return {};
    for (const QChar ch : candidate) {
        if (ch.isSpace() || ch.unicode() < 32)
            return {};
    }
    QHostAddress addr;
    if (addr.setAddress(candidate))
        return {};
    return candidate;
}

int effectiveConnectionMaxSessions(const ConnectionProfile &profile, int hardCap) {
    const int boundedCap = qBound(1, hardCap, 256);
    if (profile.driver == DatabaseKind::SQLite) return sqliteAllowsWalReadConcurrency(profile) ? qMin(4, boundedCap) : 1;
    if (profile.advanced.maxSessions <= 0)
        return qMin(8, boundedCap);
    return qBound(1, profile.advanced.maxSessions, boundedCap);
}

bool allowsConcurrentReadOnlyQueries(const ConnectionProfile &profile, int activeSessions) {
    if (profile.driver == DatabaseKind::SQLite) return sqliteAllowsWalReadConcurrency(profile) && activeSessions < effectiveConnectionMaxSessions(profile);
    const int cap = effectiveConnectionMaxSessions(profile);
    return activeSessions < cap;
}

bool validateAthenaQueryResultsConfig(const AthenaQueryResultsConfig &config, QString *errorReason) {
    const QString s3 = config.s3OutputLocation.trimmed();
    const QString wg = config.workgroup.trimmed();
    auto hasBadChars = [](const QString &s) {
        for (const QChar ch : s) {
            if (ch.isSpace() || ch.unicode() < 32)
                return true;
        }
        return false;
    };

    if (config.managedQueryResults) {
        if (wg.isEmpty()) {
            if (errorReason)
                *errorReason = QStringLiteral("Athena Managed Query Results requires a workgroup name.");
            return false;
        }
        if (!s3.isEmpty() && (!s3.startsWith(QLatin1String("s3://"), Qt::CaseInsensitive) || hasBadChars(s3) || s3.size() <= 5)) {
            if (errorReason)
                *errorReason = QStringLiteral("Optional S3 output location must be a valid s3://bucket/ path.");
            return false;
        }
        return true;
    }

    if (s3.isEmpty() || !s3.startsWith(QLatin1String("s3://"), Qt::CaseInsensitive) ||
        hasBadChars(s3) || s3.size() <= 5) {
        if (errorReason) {
            *errorReason = QStringLiteral(
                "Athena S3 output location (s3://bucket/prefix/) is required when Managed Query Results is disabled.");
        }
        return false;
    }
    return true;
}

QVector<PgServiceEntry> parsePgServiceConfigText(const QString &iniText) {
    QVector<PgServiceEntry> entries;
    int currentIdx = -1;
    const QStringList lines = iniText.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString trimmed = rawLine.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char(';')))
            continue;
        if (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))) {
            const QString name = trimmed.mid(1, trimmed.size() - 2).trimmed();
            if (name.isEmpty() || entries.size() >= 512) {
                currentIdx = -1;
                continue;
            }
            PgServiceEntry entry;
            entry.serviceName = name;
            currentIdx = entries.size();
            entries.push_back(std::move(entry));
            continue;
        }
        if (currentIdx < 0)
            continue;
        const int eq = trimmed.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString key = trimmed.left(eq).trimmed().toLower();
        const QString val = trimmed.mid(eq + 1).trimmed();
        if (val.isEmpty() || key == QLatin1String("password"))
            continue;

        auto &e = entries[currentIdx];
        if (key == QLatin1String("host"))
            e.host = val;
        else if (key == QLatin1String("port")) {
            bool ok = false;
            const int parsed = val.toInt(&ok);
            if (ok && parsed >= 1 && parsed <= 65535)
                e.port = parsed;
        } else if (key == QLatin1String("dbname"))
            e.dbname = val;
        else if (key == QLatin1String("user"))
            e.user = val;
        else if (key == QLatin1String("sslmode"))
            e.sslMode = val;
        else if (key == QLatin1String("sslnegotiation"))
            e.sslNegotiation = val;
    }
    return entries;
}

QString formatPostgresSslNegotiationOption(bool directSslNegotiation, int serverMajorVersion) {
    if (directSslNegotiation && (serverMajorVersion <= 0 || serverMajorVersion >= 17))
        return QStringLiteral("sslnegotiation=direct");
    return QStringLiteral("sslnegotiation=postgres");
}

int recommendedIdleDisconnectSeconds(DatabaseKind kind, int configuredIdleSeconds) {
    if (configuredIdleSeconds > 0)
        return qBound(10, configuredIdleSeconds, 86400);
    if (kind == DatabaseKind::DuckDb)
        return 120;
    if (kind == DatabaseKind::SQLite)
        return 300;
    return 0;
}

WindowsDomainCredential splitWindowsDomainUser(const QString &rawUser) {
    const QString trimmed = rawUser.trimmed();
    if (trimmed.isEmpty())
        return {};
    const int slashIdx = trimmed.indexOf(QLatin1Char('\\'));
    if (slashIdx > 0 && slashIdx + 1 < trimmed.size()) {
        return {trimmed.left(slashIdx).trimmed(), trimmed.mid(slashIdx + 1).trimmed()};
    }
    const int atIdx = trimmed.indexOf(QLatin1Char('@'));
    if (atIdx > 0 && atIdx + 1 < trimmed.size()) {
        return {trimmed.mid(atIdx + 1).trimmed(), trimmed.left(atIdx).trimmed()};
    }
    return {{}, trimmed};
}

bool isSqlServerUntrustedDomainError(const QString &errorMessage) {
    const QString s = errorMessage.trimmed();
    return s.contains(QStringLiteral("untrusted domain"), Qt::CaseInsensitive) ||
           s.contains(QStringLiteral("18452")) ||
           s.contains(QStringLiteral("Cannot generate SSPI context"), Qt::CaseInsensitive);
}

bool allowsPasswordlessIntegratedAuth(const ConnectionProfile &profile, QString *hint) {
    if (profile.driver != DatabaseKind::SQLServer)
        return false;
    const auto mode = profile.advanced.sqlServerAuthMode;
    if (mode == SqlServerAuthMode::WindowsIntegrated ||
        mode == SqlServerAuthMode::AzureEntraDefault ||
        mode == SqlServerAuthMode::AzureEntraInteractive) {
        if (hint) {
            *hint = QStringLiteral(
                "Using OS/SSO integrated pass-through authentication; manual password entry is not required.");
        }
        return true;
    }
    return false;
}

MysqlCleartextAuthCheck validateMysqlCleartextAuth(const ConnectionProfile &profile,
                                                   bool enableCleartextPlugin) {
    if (!enableCleartextPlugin)
        return {true, {}};
    if (!isMySqlFamily(profile.driver)) {
        return {false, QStringLiteral("mysql_clear_password plugin applies only to MySQL-compatible connections.")};
    }
    if (!profile.tls && !profile.ssh.enabled) {
        return {false, QStringLiteral("Cleartext authentication (IAM/PAM/LDAP) requires TLS or an SSH tunnel.")};
    }
    return {true, {}};
}

bool validateSqlServerAzureEntraAuth(const ConnectionProfile &profile, QString *errorReason) {
    if (profile.driver != DatabaseKind::SQLServer)
        return true;
    const auto mode = profile.advanced.sqlServerAuthMode;
    if (mode != SqlServerAuthMode::AzureEntraPassword &&
        mode != SqlServerAuthMode::AzureEntraInteractive &&
        mode != SqlServerAuthMode::AzureEntraDefault) {
        return true;
    }
    if (!profile.tls) {
        if (errorReason)
            *errorReason = QStringLiteral("Azure Entra ID authentication requires TLS encryption enabled.");
        return false;
    }
    if (mode == SqlServerAuthMode::AzureEntraPassword) {
        const QString u = profile.user.trimmed();
        if (u.isEmpty() || !u.contains(QLatin1Char('@'))) {
            if (errorReason)
                *errorReason = QStringLiteral("Azure Entra Password authentication requires a UPN username (user@domain).");
            return false;
        }
        if (profile.password.isEmpty()) {
            if (errorReason)
                *errorReason = QStringLiteral("Azure Entra Password authentication requires a non-empty password.");
            return false;
        }
    }
    return true;
}

bool requiresSeparateConnectionPerDatabase(DatabaseKind kind, const QString &host) {
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL)
        return true;
    if (kind == DatabaseKind::SQLServer) {
        const QString h = host.trimmed().toLower();
        return h.endsWith(QLatin1String(".database.windows.net")) ||
               h.endsWith(QLatin1String(".database.chinacloudapi.cn")) ||
               h.endsWith(QLatin1String(".database.usgovcloudapi.net")) ||
               h.endsWith(QLatin1String(".database.cloudapi.de"));
    }
    return false;
}

bool isAzureSqlUseDatabaseUnsupportedError(const QString &errorMessage) {
    const QString lower = errorMessage.toLower();
    if (lower.contains(QLatin1String("use statement is not supported to switch between databases")))
        return true;
    return lower.contains(QLatin1String("40508")) &&
           (lower.contains(QLatin1String("use")) || lower.contains(QLatin1String("database")));
}

QPair<QString, QString> clientApplicationNameProperty(DatabaseKind kind, const QString &appName) {
    QString safe;
    safe.reserve(appName.size());
    for (const QChar ch : appName) {
        if (ch.unicode() >= 0x20 && ch != QLatin1Char(';') && ch != QLatin1Char('\r') && ch != QLatin1Char('\n'))
            safe.append(ch);
    }
    safe = safe.trimmed();
    if (safe.isEmpty())
        safe = QStringLiteral("Quesail");
    if (safe.size() > 63)
        safe.truncate(63);

    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Redshift)
        return {QStringLiteral("application_name"), safe};
    if (isMySqlFamily(kind) || kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks)
        return {QStringLiteral("program_name"), safe};
    if (kind == DatabaseKind::SQLServer)
        return {QStringLiteral("Application Name"), safe};
    if (usesOracleSql(kind))
        return {QStringLiteral("v$session.program"), safe};
    return {QStringLiteral("application_name"), safe};
}

QString rewritePostgresUrlDatabase(const QString &rawUrl,
                                   const QString &targetDatabase,
                                   QString *error) {
    const QString db = targetDatabase.trimmed();
    if (db.isEmpty() || db.contains(QLatin1Char('/')) || db.contains(QLatin1Char('?')) ||
        db.contains(QLatin1Char('#')) || db.contains(QLatin1Char('\r')) || db.contains(QLatin1Char('\n'))) {
        if (error)
            *error = QStringLiteral("目标数据库名称不能为空或包含非法 URL 分隔字符。");
        return {};
    }

    QString trimmed = rawUrl.trimmed();
    const bool hasJdbcPrefix = trimmed.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive);
    if (hasJdbcPrefix)
        trimmed = trimmed.mid(5);

    const QUrl parsed(trimmed, QUrl::StrictMode);
    const QString schemeLower = parsed.scheme().toLower();
    if (!parsed.isValid() ||
        (schemeLower != QLatin1String("postgresql") && schemeLower != QLatin1String("postgres")) ||
        parsed.host().trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("连接串不是有效的 PostgreSQL URL。");
        return {};
    }

    QUrl rewritten(parsed);
    rewritten.setPassword(QString()); // Never persist or echo credentials in rewritten URLs.
    rewritten.setPath(QLatin1Char('/') + QString::fromUtf8(QUrl::toPercentEncoding(db)));

    const QString encoded = rewritten.toString(QUrl::FullyEncoded);
    return hasJdbcPrefix ? (QStringLiteral("jdbc:") + encoded) : encoded;
}

StaleConnectionDiagnosis diagnoseStaleConnectionError(DatabaseKind kind,
                                                      const QString &sqlState,
                                                      const QString &errorMessage) {
    Q_UNUSED(kind);
    StaleConnectionDiagnosis diag;
    const QString state = sqlState.trimmed().toUpper();
    const QString lower = errorMessage.trimmed().toLower();

    if (lower.contains(QLatin1String("ssh tunnel")) ||
        lower.contains(QLatin1String("tunnel closed")) ||
        lower.contains(QLatin1String("channel closed")) ||
        lower.contains(QLatin1String("broken pipe")) ||
        lower.contains(QLatin1String("eof while reading"))) {
        diag.isStaleConnection = true;
        diag.shouldInvalidateMetadata = true;
        diag.category = QStringLiteral("tunnel_closed");
        diag.suggestedAction = QStringLiteral("SSH 隧道或传输通道已关闭，请重新建立连接并刷新对象元数据。");
        return diag;
    }

    if (state == QLatin1String("08S01") ||
        state == QLatin1String("ORA-02396") ||
        lower.contains(QLatin1String("wait_timeout")) ||
        lower.contains(QLatin1String("idle_in_transaction_session_timeout")) ||
        lower.contains(QLatin1String("ora-02396")) ||
        lower.contains(QLatin1String("exceeded maximum idle time")) ||
        lower.contains(QLatin1String("connection timed out")) ||
        lower.contains(QLatin1String("session has expired"))) {
        diag.isStaleConnection = true;
        diag.shouldInvalidateMetadata = true;
        diag.category = QStringLiteral("idle_timeout");
        diag.suggestedAction = QStringLiteral("连接空闲超时或会话已过期，建议重新连接并刷新对象状态。");
        return diag;
    }

    if (state == QLatin1String("2006") ||
        state == QLatin1String("2013") ||
        state == QLatin1String("57P01") ||
        state == QLatin1String("57P02") ||
        state == QLatin1String("57P03") ||
        state == QLatin1String("08006") ||
        state == QLatin1String("08003") ||
        state == QLatin1String("ORA-03113") ||
        state == QLatin1String("ORA-03114") ||
        state == QLatin1String("ORA-03135") ||
        lower.contains(QLatin1String("mysql server has gone away")) ||
        lower.contains(QLatin1String("lost connection to mysql server")) ||
        lower.contains(QLatin1String("error 2006")) ||
        lower.contains(QLatin1String("error 2013")) ||
        lower.contains(QLatin1String("server closed the connection unexpectedly")) ||
        lower.contains(QLatin1String("terminating connection due to administrator command")) ||
        lower.contains(QLatin1String("ora-03113")) ||
        lower.contains(QLatin1String("ora-03114")) ||
        lower.contains(QLatin1String("ora-03135"))) {
        diag.isStaleConnection = true;
        diag.shouldInvalidateMetadata = true;
        diag.category = QStringLiteral("server_gone");
        diag.suggestedAction = QStringLiteral("数据库服务端已断开当前会话，请重新连接后重新加载节点元数据。");
        return diag;
    }

    if (lower.contains(QLatin1String("connection reset by peer")) ||
        lower.contains(QLatin1String("communication link failure")) ||
        lower.contains(QLatin1String("tcp provider")) ||
        lower.contains(QLatin1String("10054")) ||
        lower.contains(QLatin1String("socket closed")) ||
        lower.contains(QLatin1String("broken connection")) ||
        lower.contains(QLatin1String("connection is closed"))) {
        diag.isStaleConnection = true;
        diag.shouldInvalidateMetadata = true;
        diag.category = QStringLiteral("network_reset");
        diag.suggestedAction = QStringLiteral("网络连接已重置或中断，请重新连接并刷新节点视图。");
        return diag;
    }

    return diag;
}

OracleNlsMapping mapUiLocaleToOracleNls(const QString &uiLocale) {
    QString loc = uiLocale.trimmed().toLower();
    loc.replace(QLatin1Char('-'), QLatin1Char('_'));
    if (loc.startsWith(QLatin1String("zh_tw")) || loc.startsWith(QLatin1String("zh_hant"))) {
        return {QStringLiteral("TRADITIONAL CHINESE"), QStringLiteral("TAIWAN"),
                QStringLiteral("TRADITIONAL CHINESE_TAIWAN.AL32UTF8")};
    }
    if (loc.startsWith(QLatin1String("zh_hk")) || loc.startsWith(QLatin1String("zh_mo"))) {
        return {QStringLiteral("TRADITIONAL CHINESE"), QStringLiteral("HONG KONG"),
                QStringLiteral("TRADITIONAL CHINESE_HONG KONG.AL32UTF8")};
    }
    if (loc == QLatin1String("zh") || loc.startsWith(QLatin1String("zh_cn")) ||
        loc.startsWith(QLatin1String("zh_hans"))) {
        return {QStringLiteral("SIMPLIFIED CHINESE"), QStringLiteral("CHINA"),
                QStringLiteral("SIMPLIFIED CHINESE_CHINA.AL32UTF8")};
    }
    if (loc.startsWith(QLatin1String("ja"))) {
        return {QStringLiteral("JAPANESE"), QStringLiteral("JAPAN"),
                QStringLiteral("JAPANESE_JAPAN.AL32UTF8")};
    }
    if (loc.startsWith(QLatin1String("ko"))) {
        return {QStringLiteral("KOREAN"), QStringLiteral("KOREA"),
                QStringLiteral("KOREAN_KOREA.AL32UTF8")};
    }
    return {QStringLiteral("AMERICAN"), QStringLiteral("AMERICA"),
            QStringLiteral("AMERICAN_AMERICA.AL32UTF8")};
}

ConnectionEnvVarParseResult parseConnectionEnvVars(const QString &rawText) {
    ConnectionEnvVarParseResult res;
    static const QRegularExpression keyRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,127}$"));
    static const QSet<QString> blockedLoaderKeys{
        QStringLiteral("LD_PRELOAD"),
        QStringLiteral("LD_LIBRARY_PATH"),
        QStringLiteral("DYLD_INSERT_LIBRARIES"),
        QStringLiteral("DYLD_LIBRARY_PATH"),
        QStringLiteral("DYLD_FRAMEWORK_PATH"),
        QStringLiteral("IFS"),
        QStringLiteral("BASH_ENV"),
        QStringLiteral("ENV"),
        QStringLiteral("PATH"),
    };

    const QStringList lines = rawText.split(QLatin1Char('\n'));
    QHash<QString, int> indexByKey;
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) {
            res.warnings << quesail::trText(QStringLiteral("忽略格式无效的环境变量行：%1")).arg(line.left(48));
            continue;
        }
        const QString key = line.left(eq).trimmed();
        QString val = line.mid(eq + 1).trimmed();
        if (val.size() >= 2 &&
            ((val.startsWith(QLatin1Char('"')) && val.endsWith(QLatin1Char('"'))) ||
             (val.startsWith(QLatin1Char('\'')) && val.endsWith(QLatin1Char('\''))))) {
            val = val.mid(1, val.size() - 2);
        }
        if (!keyRe.match(key).hasMatch()) {
            res.warnings << quesail::trText(QStringLiteral("环境变量名不合法，已跳过：%1")).arg(key.left(48));
            continue;
        }
        const QString upperKey = key.toUpper();
        if (blockedLoaderKeys.contains(upperKey)) {
            if (!res.blockedKeys.contains(key))
                res.blockedKeys << key;
            res.warnings << quesail::trText(QStringLiteral("已阻止危险的加载器/路径环境变量：%1")).arg(key);
            continue;
        }
        if (upperKey.contains(QLatin1String("PASSWORD")) ||
            upperKey.contains(QLatin1String("SECRET")) ||
            upperKey.contains(QLatin1String("TOKEN"))) {
            res.warnings << quesail::trText(QStringLiteral("连接环境变量 %1 可能包含敏感凭据，不应持久化保存明文。"))
                                .arg(key);
        }
        if (indexByKey.contains(key)) {
            res.entries[indexByKey.value(key)].second = val;
        } else {
            indexByKey.insert(key, res.entries.size());
            res.entries.append({key, val});
        }
    }
    return res;
}

QString extractPostgresSchemaFromUrl(const QString &rawUrl) {
    QString trimmed = rawUrl.trimmed();
    if (trimmed.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive))
        trimmed = trimmed.mid(5);
    const QUrl parsed(trimmed, QUrl::StrictMode);
    const QString scheme = parsed.scheme().toLower();
    if (!parsed.isValid() ||
        (scheme != QLatin1String("postgresql") && scheme != QLatin1String("postgres"))) {
        return {};
    }

    const QUrlQuery query(parsed);
    for (const auto &item : query.queryItems(QUrl::FullyDecoded)) {
        if (item.first.compare(QLatin1String("currentSchema"), Qt::CaseInsensitive) == 0) {
            const QString candidate = item.second.trimmed();
            if (!candidate.isEmpty())
                return candidate.section(QLatin1Char(','), 0, 0).trimmed();
        }
    }

    const QString options = query.queryItemValue(QStringLiteral("options"), QUrl::FullyDecoded);
    if (!options.isEmpty()) {
        static const QRegularExpression spRe(
            QStringLiteral("(?:^|\\s)-c\\s*search_path\\s*=\\s*([^\\s]+)"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch m = spRe.match(options);
        if (m.hasMatch()) {
            QString firstSchema = m.captured(1).section(QLatin1Char(','), 0, 0).trimmed();
            if (firstSchema.size() >= 2 &&
                ((firstSchema.startsWith(QLatin1Char('"')) && firstSchema.endsWith(QLatin1Char('"'))) ||
                 (firstSchema.startsWith(QLatin1Char('\'')) && firstSchema.endsWith(QLatin1Char('\''))))) {
                firstSchema = firstSchema.mid(1, firstSchema.size() - 2).trimmed();
            }
            return firstSchema;
        }
    }
    return {};
}

QString rewritePostgresUrlSchema(const QString &rawUrl,
                                 const QString &targetSchema,
                                 QString *error) {
    const QString schema = targetSchema.trimmed();
    static const QRegularExpression schemaRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$]{0,62}$"));
    if (!schemaRe.match(schema).hasMatch()) {
        if (error)
            *error = QStringLiteral("PostgreSQL 目标 Schema 名称无效。");
        return {};
    }

    QString trimmed = rawUrl.trimmed();
    const bool hasJdbcPrefix = trimmed.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive);
    if (hasJdbcPrefix)
        trimmed = trimmed.mid(5);

    const QUrl parsed(trimmed, QUrl::StrictMode);
    const QString schemeLower = parsed.scheme().toLower();
    if (!parsed.isValid() ||
        (schemeLower != QLatin1String("postgresql") && schemeLower != QLatin1String("postgres")) ||
        parsed.host().trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("连接串不是有效的 PostgreSQL URL。");
        return {};
    }

    QUrl rewritten(parsed);
    rewritten.setPassword(QString()); // Strip embedded password.
    QUrlQuery query(rewritten);
    query.removeAllQueryItems(QStringLiteral("currentSchema"));
    query.addQueryItem(QStringLiteral("currentSchema"), schema);
    rewritten.setQuery(query);

    const QString encoded = rewritten.toString(QUrl::FullyEncoded);
    return hasJdbcPrefix ? (QStringLiteral("jdbc:") + encoded) : encoded;
}

QString buildOracleTcpsDescriptor(const OracleTcpsConfig &config, QString *error) {
    auto isSafeTnsField = [](const QString &val) {
        for (const QChar ch : val) {
            if (ch.unicode() < 32 || ch == QLatin1Char('(') || ch == QLatin1Char(')') ||
                ch == QLatin1Char('\0')) {
                return false;
            }
        }
        return true;
    };

    const QString host = config.host.trimmed();
    const QString svc = config.serviceName.trimmed();
    const QString sid = config.sid.trimmed();
    const QString dn = config.serverCertDn.trimmed();

    if (host.isEmpty() || !isSafeTnsField(host)) {
        if (error) *error = QStringLiteral("Oracle TCPS 主机地址不能为空或包含非法括号字符。");
        return {};
    }
    if (config.port < 1 || config.port > 65535) {
        if (error) *error = QStringLiteral("Oracle TCPS 端口号必须在 1..65535 之间。");
        return {};
    }
    if (svc.isEmpty() && sid.isEmpty()) {
        if (error) *error = QStringLiteral("Oracle TCPS 连接描述符需要 Service Name 或 SID。");
        return {};
    }
    if (!isSafeTnsField(svc) || !isSafeTnsField(sid) || !isSafeTnsField(dn)) {
        if (error) *error = QStringLiteral("Oracle 服务名或证书 DN 包含非法控制/括号字符。");
        return {};
    }

    const QString connectData = !svc.isEmpty()
        ? QStringLiteral("(SERVICE_NAME=%1)").arg(svc)
        : QStringLiteral("(SID=%1)").arg(sid);

    QString secBlock;
    if (config.matchServerDn && !dn.isEmpty()) {
        QString escapedDn = dn;
        escapedDn.replace(QLatin1Char('"'), QString());
        secBlock = QStringLiteral("(SECURITY=(SSL_SERVER_CERT_DN=\"%1\")(SSL_SERVER_DN_MATCH=yes))")
                       .arg(escapedDn);
    }

    return QStringLiteral("(DESCRIPTION=(ADDRESS=(PROTOCOL=TCPS)(HOST=%1)(PORT=%2))(CONNECT_DATA=%3)%4)")
        .arg(host)
        .arg(config.port)
        .arg(connectData, secBlock);
}

QString diagnoseOracleTcpsError(const QString &errorMessage) {
    const QString lower = errorMessage.trimmed().toLower();
    if (lower.isEmpty())
        return {};
    if (lower.contains(QLatin1String("connection reset by peer")) ||
        lower.contains(QLatin1String("io exception: connection reset"))) {
        return QStringLiteral("Oracle TCPS 握手阶段连接被对端重置（Connection reset by peer）：请确认目标端口确为 TCPS TLS 端口（通常为 2484 而非明文 1521），且本机信任库已导入服务端/CA 证书或匹配允许的 TLS 版本。");
    }
    if (lower.contains(QLatin1String("ora-28759")) || lower.contains(QLatin1String("wallet"))) {
        return QStringLiteral("Oracle 无法打开 SSL Wallet 或加载客户端/CA 证书（ORA-28759），请检查证书路径与可读权限。");
    }
    if (lower.contains(QLatin1String("ora-29024")) || lower.contains(QLatin1String("certificate validation"))) {
        return QStringLiteral("Oracle 服务端证书校验失败（ORA-29024），请导入根 CA 证书或核对 SSL_SERVER_CERT_DN。");
    }
    if (lower.contains(QLatin1String("ora-28860")) || lower.contains(QLatin1String("fatal ssl alert"))) {
        return QStringLiteral("Oracle SSL/TLS 握手发生致命警报（ORA-28860），请检查密码套件或服务端是否开启双向 mTLS 校验。");
    }
    return {};
}

bool shouldEnumerateSqlServerLinkedServers(const ConnectionProfile &profile,
                                           bool skipLinkedServersSetting) {
    if (profile.driver != DatabaseKind::SQLServer)
        return false;
    if (skipLinkedServersSetting)
        return false;
    // Azure SQL Database single-db PaaS endpoints do not support linked servers either.
    if (requiresSeparateConnectionPerDatabase(profile.driver, profile.host))
        return false;
    return true;
}

bool canAutoConnectProfileOnStartup(const ConnectionProfile &profile,
                                    bool autoConnectEnabled,
                                    bool hasStoredOrSessionCredential) {
    if (!autoConnectEnabled || profile.driver == DatabaseKind::Unknown)
        return false;
    if (profile.driver == DatabaseKind::SQLite ||
        profile.driver == DatabaseKind::DuckDb ||
        profile.driver == DatabaseKind::Access) {
        return true;
    }
    if (allowsPasswordlessIntegratedAuth(profile))
        return true;
    return hasStoredOrSessionCredential;
}

TimeoutEscalationAdvice recommendTimeoutAdjustment(int currentTimeoutSeconds,
                                                   const QString &errorMessage) {
    TimeoutEscalationAdvice advice;
    advice.currentTimeoutSeconds = currentTimeoutSeconds;
    const QString lower = errorMessage.trimmed().toLower();
    if (lower.isEmpty())
        return advice;

    if (lower.contains(QLatin1String("timed out")) ||
        lower.contains(QLatin1String("timeout expired")) ||
        lower.contains(QLatin1String("connect timeout")) ||
        lower.contains(QLatin1String("read timed out")) ||
        lower.contains(QLatin1String("etimedout")) ||
        lower.contains(QLatin1String("ora-12170")) ||
        lower.contains(QLatin1String("hyt00")) ||
        lower.contains(QLatin1String("08001"))) {
        advice.isTimeoutError = true;
        const int base = currentTimeoutSeconds > 0 ? currentTimeoutSeconds : 15;
        advice.recommendedTimeoutSeconds = qBound(30, base * 2, 300);
        advice.guidance = quesail::trText(QStringLiteral("检测到连接或读取超时（当前 %1 秒），建议在连接高级设置中将超时提升至 %2 秒并核查网络或 SSH 链路。"))
                              .arg(base)
                              .arg(advice.recommendedTimeoutSeconds);
    }
    return advice;
}

QString formatHostPortAuthority(const QString &host, int port) {
    QString h = host.trimmed();
    if (h.isEmpty())
        return {};
    if (h.startsWith(QLatin1Char('[')) && h.endsWith(QLatin1Char(']')))
        h = h.mid(1, h.size() - 2).trimmed();

    const bool isIpv6 = h.contains(QLatin1Char(':'));
    if (port > 0) {
        return isIpv6 ? QStringLiteral("[%1]:%2").arg(h).arg(port)
                      : QStringLiteral("%1:%2").arg(h).arg(port);
    }
    return isIpv6 ? QStringLiteral("[%1]").arg(h) : h;
}

bool parseHostPortAuthority(const QString &authority,
                            QString &hostOut,
                            int &portOut,
                            int defaultPort) {
    hostOut.clear();
    portOut = defaultPort;
    const QString raw = authority.trimmed();
    if (raw.isEmpty())
        return false;

    if (raw.startsWith(QLatin1Char('['))) {
        const int closeBracket = raw.indexOf(QLatin1Char(']'));
        if (closeBracket <= 1)
            return false;
        hostOut = raw.mid(1, closeBracket - 1).trimmed();
        const QString tail = raw.mid(closeBracket + 1).trimmed();
        if (tail.isEmpty())
            return !hostOut.isEmpty();
        if (!tail.startsWith(QLatin1Char(':')))
            return false;
        bool ok = false;
        const int p = tail.mid(1).toInt(&ok);
        if (!ok || p < 1 || p > 65535)
            return false;
        portOut = p;
        return !hostOut.isEmpty();
    }

    const int firstColon = raw.indexOf(QLatin1Char(':'));
    const int lastColon = raw.lastIndexOf(QLatin1Char(':'));
    if (firstColon >= 0 && firstColon != lastColon) {
        // Bare unbracketed IPv6 address (e.g. "2001:db8::1" or "::1")
        hostOut = raw;
        portOut = defaultPort;
        return true;
    }
    if (lastColon > 0) {
        bool ok = false;
        const int p = raw.mid(lastColon + 1).toInt(&ok);
        if (!ok || p < 1 || p > 65535)
            return false;
        hostOut = raw.left(lastColon).trimmed();
        portOut = p;
        return !hostOut.isEmpty();
    }
    hostOut = raw;
    return !hostOut.isEmpty();
}

CliConnectTarget parseCliConnectArguments(const QStringList &arguments) {
    CliConnectTarget target;
    QString uri;
    QString dbOverride;
    QString schemaOverride;

    for (int i = 0; i < arguments.size(); ++i) {
        const QString arg = arguments.at(i).trimmed();
        if (arg == QLatin1String("--read-only") || arg == QLatin1String("--readonly")) {
            target.readOnly = true;
        } else if ((arg == QLatin1String("--connect") || arg == QLatin1String("--url")) &&
                   i + 1 < arguments.size()) {
            uri = arguments.at(++i).trimmed();
        } else if (arg.startsWith(QLatin1String("--connect="))) {
            uri = arg.mid(10).trimmed();
        } else if (arg.startsWith(QLatin1String("--url="))) {
            uri = arg.mid(6).trimmed();
        } else if (arg == QLatin1String("--database") && i + 1 < arguments.size()) {
            dbOverride = arguments.at(++i).trimmed();
        } else if (arg.startsWith(QLatin1String("--database="))) {
            dbOverride = arg.mid(11).trimmed();
        } else if (arg == QLatin1String("--schema") && i + 1 < arguments.size()) {
            schemaOverride = arguments.at(++i).trimmed();
        } else if (arg.startsWith(QLatin1String("--schema="))) {
            schemaOverride = arg.mid(9).trimmed();
        }
    }

    if (uri.isEmpty()) {
        target.error = QStringLiteral("未提供 --connect / --url 连接参数。");
        return target;
    }

    const QUrl url(uri, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || scheme.isEmpty()) {
        target.error = QStringLiteral("命令行连接 URI 无效。");
        return target;
    }

    if (scheme == QLatin1String("postgresql") || scheme == QLatin1String("postgres")) {
        target.driver = DatabaseKind::PostgreSQL;
        target.port = 5432;
    } else if (scheme == QLatin1String("mysql") || scheme == QLatin1String("mariadb")) {
        target.driver = (scheme == QLatin1String("mariadb")) ? DatabaseKind::MariaDB : DatabaseKind::MySQL;
        target.port = 3306;
    } else if (scheme == QLatin1String("sqlite")) {
        target.driver = DatabaseKind::SQLite;
    } else if (scheme == QLatin1String("duckdb")) {
        target.driver = DatabaseKind::DuckDb;
    } else if (scheme == QLatin1String("sqlserver") || scheme == QLatin1String("mssql")) {
        target.driver = DatabaseKind::SQLServer;
        target.port = 1433;
    } else if (scheme == QLatin1String("oracle")) {
        target.driver = DatabaseKind::Oracle;
        target.port = 1521;
    } else if (scheme == QLatin1String("mongodb")) {
        target.driver = DatabaseKind::MongoDb;
        target.port = 27017;
    } else if (scheme == QLatin1String("redis") || scheme == QLatin1String("rediss")) {
        target.driver = DatabaseKind::Redis;
        target.port = 6379;
    } else if (scheme == QLatin1String("clickhouse")) {
        target.driver = DatabaseKind::ClickHouse;
        target.port = 8123;
    } else {
        target.error = quesail::trText(QStringLiteral("不支持的命令行 URI 协议：%1")).arg(scheme);
        return target;
    }

    if (!url.password().isEmpty())
        target.strippedEmbeddedPassword = true; // Never retain or log password

    target.username = url.userName();
    if (target.driver == DatabaseKind::SQLite || target.driver == DatabaseKind::DuckDb) {
        target.database = normalizeSqliteDatabasePath(url.path());
        if (target.database.isEmpty() && !url.host().isEmpty())
            target.database = url.host() + url.path();
    } else {
        target.host = url.host().trimmed();
        if (url.port() > 0)
            target.port = url.port();
        QString pathDb = url.path();
        if (pathDb.startsWith(QLatin1Char('/')))
            pathDb.remove(0, 1);
        target.database = QUrl::fromPercentEncoding(pathDb.toUtf8()).trimmed();
        if (target.host.isEmpty()) {
            target.error = QStringLiteral("命令行 URI 缺少主机地址。");
            return target;
        }
    }

    const QUrlQuery q(url);
    const QString urlSchema = q.queryItemValue(QStringLiteral("currentSchema"), QUrl::FullyDecoded).trimmed();
    if (!urlSchema.isEmpty())
        target.schema = urlSchema;
    if (!dbOverride.isEmpty())
        target.database = dbOverride;
    if (!schemaOverride.isEmpty())
        target.schema = schemaOverride;

    target.valid = true;
    return target;
}

SupavisorPoolCheckResult evaluateSupabaseSupavisorPooler(
    const QString &host,
    int port,
    const QString &username,
    SupavisorPoolMode configuredMode) {
    SupavisorPoolCheckResult res;
    const QString cleanHost = host.trimmed().toLower();
    const QString cleanUser = username.trimmed();

    res.isSupabasePooler = cleanHost.endsWith(QLatin1String(".pooler.supabase.com")) ||
                           cleanHost.endsWith(QLatin1String(".pooler.supabase.co")) ||
                           cleanHost == QLatin1String("pooler.supabase.com");

    SupavisorPoolMode effectiveMode = configuredMode;
    if (effectiveMode == SupavisorPoolMode::None && res.isSupabasePooler) {
        effectiveMode = (port == 5432) ? SupavisorPoolMode::Session : SupavisorPoolMode::Transaction;
    }
    res.mode = effectiveMode;
    res.recommendedPort = (effectiveMode == SupavisorPoolMode::Session) ? 5432 : 6543;

    if (!res.isSupabasePooler)
        return res;

    const int dotPos = cleanUser.indexOf(QLatin1Char('.'));
    res.usernameHasProjectRef = dotPos > 0 && dotPos + 1 < cleanUser.size();
    if (!res.usernameHasProjectRef) {
        res.warnings << QStringLiteral(
            "Supabase Supavisor 连接池要求用户名采用 `<role>.<project-ref>` 格式以识别租户。");
    }

    if (port > 0 && port != res.recommendedPort) {
        const QString modeName = (effectiveMode == SupavisorPoolMode::Session)
                                     ? QStringLiteral("Session")
                                     : QStringLiteral("Transaction");
        res.warnings << quesail::trText(QStringLiteral(
            "Supabase Supavisor 的 %1 模式建议使用端口 %2，当前配置为 %3。"))
                            .arg(modeName)
                            .arg(res.recommendedPort)
                            .arg(port);
    }
    return res;
}

CleartextAuthGuardResult evaluateMysqlCleartextAuthPlugin(bool enableCleartextPlugin,
                                                          bool tlsEnabled,
                                                          bool isLoopbackHost) {
    CleartextAuthGuardResult res;
    res.requiresTls = !isLoopbackHost;
    if (!enableCleartextPlugin) {
        res.allowed = true;
        return res;
    }
    if (!tlsEnabled && !isLoopbackHost) {
        res.allowed = false;
        res.warning = QStringLiteral(
            "MySQL mysql_clear_password 插件将以明文发送口令，非本机连接必须先开启 TLS 加密。");
        return res;
    }
    res.allowed = true;
    return res;
}

TlsProtocolAudit auditConnectionTlsMinVersion(DatabaseKind /*kind*/,
                                              const QString &minTlsVersion) {
    TlsProtocolAudit audit;
    const QString norm = minTlsVersion.trimmed().toLower();
    if (norm.isEmpty() || norm == QLatin1String("1.2") || norm == QLatin1String("tlsv1.2") ||
        norm == QLatin1String("tls1.2")) {
        audit.normalizedMinVersion = QStringLiteral("TLSv1.2");
        audit.secure = true;
        return audit;
    }
    if (norm == QLatin1String("1.3") || norm == QLatin1String("tlsv1.3") ||
        norm == QLatin1String("tls1.3")) {
        audit.normalizedMinVersion = QStringLiteral("TLSv1.3");
        audit.secure = true;
        return audit;
    }
    if (norm == QLatin1String("1.1") || norm == QLatin1String("tlsv1.1") ||
        norm == QLatin1String("tls1.1")) {
        audit.normalizedMinVersion = QStringLiteral("TLSv1.1");
        audit.secure = false;
        audit.warning = QStringLiteral("TLSv1.1 已属老旧协议，仅建议在兼容遗留数据库服务端时临时开启。");
        return audit;
    }
    if (norm == QLatin1String("1.0") || norm == QLatin1String("tlsv1") ||
        norm == QLatin1String("tlsv1.0") || norm == QLatin1String("tls1.0")) {
        audit.normalizedMinVersion = QStringLiteral("TLSv1.0");
        audit.secure = false;
        audit.warning = QStringLiteral("TLSv1.0 存在已知安全弱点，建议尽快升级数据库服务端的 TLS 支持。");
        return audit;
    }

    audit.normalizedMinVersion = QStringLiteral("TLSv1.2");
    audit.secure = true;
    audit.warning = quesail::trText(QStringLiteral("未识别的 TLS 版本号“%1”，已自动回退至安全的 TLSv1.2。")).arg(minTlsVersion.trimmed());
    return audit;
}

ConnectionTimeoutBounds normalizeDriverTimeoutBounds(DatabaseKind /*kind*/,
                                                     int connectTimeoutMs,
                                                     int socketTimeoutMs) {
    ConnectionTimeoutBounds bounds;
    const int boundedConn = qBound(1000, connectTimeoutMs, 300000);
    const int boundedSock = qBound(1000, socketTimeoutMs, 3600000);
    bounds.connectTimeoutMs = boundedConn;
    bounds.socketTimeoutMs = boundedSock;
    bounds.clamped = (boundedConn != connectTimeoutMs || boundedSock != socketTimeoutMs);
    return bounds;
}

bool shouldPreserveLocalhostHost(DatabaseKind kind,
                                 const QString &host,
                                 bool useUnixSocket) {
    if (host.trimmed().compare(QLatin1String("localhost"), Qt::CaseInsensitive) != 0)
        return false;
    return useUnixSocket || isMySqlFamily(kind) || kind == DatabaseKind::PostgreSQL ||
           usesPostgresCompatibleSql(kind);
}

SnowflakeParamsValidation validateSnowflakeConnectionParams(const QString &accountOrHost,
                                                            const QString &warehouse,
                                                            const QString &role,
                                                            const QString &database,
                                                            const QString &schema) {
    SnowflakeParamsValidation res;
    QString acct = accountOrHost.trimmed();
    if (acct.isEmpty() || acct.contains(QChar::Null)) {
        res.error = QStringLiteral("Snowflake 账号标识或主机地址不能为空。");
        return res;
    }

    static const QString kSuffix = QStringLiteral(".snowflakecomputing.com");
    if (acct.endsWith(kSuffix, Qt::CaseInsensitive))
        acct.chop(kSuffix.size());

    static const QRegularExpression kAcctRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_.-]{0,127}$"));
    if (!kAcctRe.match(acct).hasMatch()) {
        res.error = QStringLiteral("Snowflake 账号标识格式无效。");
        return res;
    }

    res.normalizedAccount = acct;
    res.normalizedHost = acct + kSuffix;
    if (warehouse.trimmed().isEmpty())
        res.warnings << QStringLiteral("未配置 Snowflake Warehouse，执行分析查询前需先指定计算仓库。");
    if (role.trimmed().isEmpty())
        res.warnings << QStringLiteral("未指定 Snowflake Role，将使用用户默认角色。");
    if (database.trimmed().isEmpty() && !schema.trimmed().isEmpty())
        res.warnings << QStringLiteral("已填写 Schema 但未选择 Database，请确认完整命名空间上下文。");

    res.valid = true;
    return res;
}

PgPassMatchResult matchPgPassRuleMetadata(const QString &pgPassContent,
                                          const QString &host,
                                          int port,
                                          const QString &database,
                                          const QString &username) {
    PgPassMatchResult result;
    const QString targetHost = host.trimmed();
    const QString targetPort = port > 0 ? QString::number(port) : QString();
    const QString targetDb = database.trimmed();
    const QString targetUser = username.trimmed();

    auto splitPgPassFields = [](const QString &line) -> QStringList {
        QStringList fields;
        QString cur;
        for (int i = 0; i < line.size(); ++i) {
            const QChar ch = line.at(i);
            if (ch == QLatin1Char('\\') && i + 1 < line.size()) {
                const QChar next = line.at(i + 1);
                if (next == QLatin1Char(':') || next == QLatin1Char('\\')) {
                    cur.append(next);
                    ++i;
                    continue;
                }
            }
            if (ch == QLatin1Char(':')) {
                fields.append(cur);
                cur.clear();
                continue;
            }
            cur.append(ch);
        }
        fields.append(cur);
        return fields;
    };

    auto fieldMatches = [](const QString &ruleField, const QString &targetVal, bool caseInsensitive) {
        if (ruleField == QLatin1String("*"))
            return true;
        return QString::compare(ruleField, targetVal,
                                caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
    };

    const QStringList lines = pgPassContent.split(QLatin1Char('\n'));
    for (int idx = 0; idx < lines.size(); ++idx) {
        QString line = lines.at(idx);
        if (line.endsWith(QLatin1Char('\r')))
            line.chop(1);
        const QString stripped = line.trimmed();
        if (stripped.isEmpty() || stripped.startsWith(QLatin1Char('#')))
            continue;

        const QStringList fields = splitPgPassFields(line);
        if (fields.size() != 5)
            continue;

        const QString &fHost = fields.at(0);
        const QString &fPort = fields.at(1);
        const QString &fDb = fields.at(2);
        const QString &fUser = fields.at(3);
        // Never copy or expose fields.at(4) (secret password) in result metadata
        if (fieldMatches(fHost, targetHost, true) &&
            fieldMatches(fPort, targetPort, false) &&
            fieldMatches(fDb, targetDb, false) &&
            fieldMatches(fUser, targetUser, false)) {
            result.matched = true;
            result.matchedHost = fHost;
            result.matchedPort = fPort;
            result.matchedDatabase = fDb;
            result.matchedUsername = fUser;
            result.matchedLine = idx + 1;
            return result;
        }
    }
    return result;
}

SqlServerAuthPlan evaluateSqlServerAuthOptions(bool windowsIntegratedAuth,
                                                 bool azureEntraMfa,
                                                 const QString &instanceName,
                                                 int serverMajorVersion) {
    SqlServerAuthPlan plan;
    if (windowsIntegratedAuth) {
        plan.requiresUserPassword = false;
        if (!instanceName.trimmed().isEmpty()) {
            plan.requiresExplicitPort = false;
            plan.hints << QStringLiteral(
                "已指定 SQL Server 命名实例并启用 Windows 集成认证，无需手工填写端口号或密码。");
        } else {
            plan.hints << QStringLiteral("Windows 集成认证将使用当前系统登录凭证，无需输入数据库密码。");
        }
    } else if (azureEntraMfa) {
        plan.requiresUserPassword = false;
        plan.reuseMfaBrowserTokenCache = true;
        plan.hints << QStringLiteral(
            "已启用 Azure Entra ID MFA 令牌会话复用，避免打开多个对象或标签页时重复弹出浏览器登录窗口。");
    }

    if (serverMajorVersion > 0 && serverMajorVersion <= 10) {
        plan.hints << QStringLiteral(
            "检测到 SQL Server 2008 或更早版本，如握手失败请核对兼容 TLS 版本设置。");
    }
    return plan;
}

QString expandConnectionTemplateVariables(const QString &templateText,
                                          const QString &host,
                                          int port,
                                          const QString &database,
                                          const QString &schema,
                                          const QString &username) {
    QString out = templateText;
    out.replace(QStringLiteral("${host}"), host.trimmed());
    out.replace(QStringLiteral("${port}"), port > 0 ? QString::number(port) : QString());
    out.replace(QStringLiteral("${database}"), database.trimmed());
    out.replace(QStringLiteral("${schema}"), schema.trimmed());
    out.replace(QStringLiteral("${user}"), username.trimmed());
    // Intentionally never expands credential variables such as password or secret
    return out;
}

bool isValidIanaTimezoneSetting(const QString &tzId) {
    const QString tz = tzId.trimmed();
    if (tz.isEmpty() || tz.contains(QChar::Null))
        return false;
    if (QString::compare(tz, QLatin1String("System"), Qt::CaseInsensitive) == 0 ||
        QString::compare(tz, QLatin1String("UTC"), Qt::CaseInsensitive) == 0 ||
        QString::compare(tz, QLatin1String("GMT"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    static const QRegularExpression kIanaRe(
        QStringLiteral("^(?:[A-Za-z_]+(?:/[A-Za-z0-9_+.-]+){1,2}|(?:UTC|GMT)[+-](?:0\\d|1\\d|2[0-3]):[0-5]\\d)$"));
    return kIanaRe.match(tz).hasMatch();
}

QString diagnoseOracleConnectionDescriptorError(const QString &errorMessage) {
    const QString err = errorMessage.trimmed();
    if (err.isEmpty())
        return {};
    if (err.contains(QLatin1String("ORA-17820"), Qt::CaseInsensitive) ||
        err.contains(QLatin1String("ORA-12514"), Qt::CaseInsensitive)) {
        return quesail::trText(QStringLiteral(
            "Oracle 监听器未识别所配置的 Service Name（%1），请确认连接设置中的服务名或切换为 SID 模式后重试。"))
            .arg(err.contains(QLatin1String("ORA-17820"), Qt::CaseInsensitive) ? QStringLiteral("ORA-17820")
                                                                                : QStringLiteral("ORA-12514"));
    }
    if (err.contains(QLatin1String("ORA-12505"), Qt::CaseInsensitive)) {
        return QStringLiteral(
            "Oracle 监听器未识别当前 SID（ORA-12505），请核对实例 SID 拼写或改为 Service Name 连接。");
    }
    if (err.contains(QLatin1String("ORA-12154"), Qt::CaseInsensitive)) {
        return QStringLiteral(
            "无法解析 Oracle TNS 连接标识符（ORA-12154），请检查主机/端口/服务名或 tnsnames.ora 配置。");
    }
    return {};
}

QByteArray extractPemCertificateDerBytes(const QString &pemText, QString *error) {
    static const QString kBegin = QStringLiteral("-----BEGIN CERTIFICATE-----");
    static const QString kEnd = QStringLiteral("-----END CERTIFICATE-----");

    const int beginPos = pemText.indexOf(kBegin);
    const int endPos = (beginPos >= 0) ? pemText.indexOf(kEnd, beginPos + kBegin.size()) : -1;
    if (beginPos < 0 || endPos < 0) {
        if (error)
            *error = QStringLiteral("未找到有效的 PEM 证书 BEGIN/END 边界。");
        return {};
    }

    const QString rawBody = pemText.mid(beginPos + kBegin.size(), endPos - (beginPos + kBegin.size()));
    QByteArray cleanBase64;
    cleanBase64.reserve(rawBody.size());
    for (const QChar ch : rawBody) {
        if (ch.isSpace())
            continue;
        const char c = ch.toLatin1();
        const bool okB64 = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                           (c >= '0' && c <= '9') || c == '+' || c == '/' || c == '=';
        if (!okB64) {
            if (error)
                *error = quesail::trText(QStringLiteral("PEM 证书内容包含非法 Base64 字符（0x%1）。"))
                             .arg(int(ch.unicode()), 2, 16, QLatin1Char('0'));
            return {};
        }
        cleanBase64.append(c);
    }

    if (cleanBase64.isEmpty() || (cleanBase64.size() % 4) != 0) {
        if (error)
            *error = QStringLiteral("PEM 证书 Base64 编码长度无效。");
        return {};
    }

    const QByteArray der = QByteArray::fromBase64(cleanBase64);
    if (der.isEmpty()) {
        if (error)
            *error = QStringLiteral("PEM 证书 Base64 解码结果为空。");
    }
    return der;
}

QString normalizePostgresSslMode(const QString &rawMode) {
    const QString m = rawMode.trimmed().toLower();
    if (m == QLatin1String("disable") || m == QLatin1String("allow") ||
        m == QLatin1String("prefer") || m == QLatin1String("require") ||
        m == QLatin1String("verify-ca") || m == QLatin1String("verify-full")) {
        return m;
    }
    return QStringLiteral("prefer");
}

LocalSocketEndpointCheck validateMysqlUnixSocketEndpoint(const QString &socketPath,
                                                          bool allowEmptyPassword) {
    LocalSocketEndpointCheck out;
    out.passwordlessAllowed = allowEmptyPassword;

    const QString raw = socketPath.trimmed();
    if (raw.isEmpty()) {
        out.error = QStringLiteral("Unix Socket 路径不能为空。");
        return out;
    }
    if (raw.contains(QChar::Null) || raw.contains(QLatin1Char('\r')) || raw.contains(QLatin1Char('\n'))) {
        out.error = QStringLiteral("Unix Socket 路径包含非法控制字符。");
        return out;
    }
    if (!raw.startsWith(QLatin1Char('/'))) {
        out.error = QStringLiteral("Unix Socket 路径必须是绝对路径。");
        return out;
    }
    if (raw.split(QLatin1Char('/')).contains(QStringLiteral(".."))) {
        out.error = QStringLiteral("Unix Socket 路径不能包含目录穿越。");
        return out;
    }
    const QString cleaned = QDir::cleanPath(raw);
    if (cleaned.contains(QStringLiteral("/../")) || cleaned.endsWith(QStringLiteral("/.."))) {
        out.error = QStringLiteral("Unix Socket 路径不能包含目录穿越。");
        return out;
    }

    out.valid = true;
    out.normalizedSocketPath = cleaned;
    return out;
}

QStringList defaultMysqlUnixSocketCandidates() {
    return {
        QStringLiteral("/tmp/mysql.sock"),
        QStringLiteral("/opt/homebrew/var/mysql/mysql.sock"),
        QStringLiteral("/usr/local/var/mysql/mysql.sock"),
        QStringLiteral("/var/run/mysqld/mysqld.sock"),
        QStringLiteral("/run/mysqld/mysqld.sock"),
        QStringLiteral("/var/lib/mysql/mysql.sock"),
    };
}

QString buildMongoTlsCaUriQuery(const QString &caFilePath,
                                bool allowInvalidHostnames,
                                QString *error) {
    const QString ca = caFilePath.trimmed();
    if (ca.isEmpty() || ca.contains(QChar::Null) ||
        ca.contains(QLatin1Char('\r')) || ca.contains(QLatin1Char('\n'))) {
        if (error)
            *error = QStringLiteral("CA 证书文件路径无效。");
        return {};
    }
    const QByteArray encodedPath = QUrl::toPercentEncoding(ca);
    QString query = QStringLiteral("tls=true&tlsCAFile=%1").arg(QString::fromLatin1(encodedPath));
    if (allowInvalidHostnames)
        query += QStringLiteral("&tlsAllowInvalidHostnames=true");
    return query;
}

SnowflakeKeyPairValidation validateSnowflakeKeyPairAuthOptions(const QString &account,
                                                                 const QString &username,
                                                                 const QString &privateKeyPath) {
    SnowflakeKeyPairValidation out;
    const QString acc = account.trimmed();
    const QString usr = username.trimmed();
    const QString keyPath = privateKeyPath.trimmed();
    if (acc.isEmpty()) {
        out.error = QStringLiteral("Snowflake 账户标识不能为空。");
        return out;
    }
    if (usr.isEmpty()) {
        out.error = QStringLiteral("Snowflake 用户名不能为空。");
        return out;
    }
    if (keyPath.isEmpty() || keyPath.contains(QChar::Null) ||
        keyPath.contains(QLatin1Char('\r')) || keyPath.contains(QLatin1Char('\n')) ||
        keyPath.contains(QStringLiteral(".."))) {
        out.error = QStringLiteral("Snowflake 私钥文件路径无效。");
        return out;
    }
    const QString lower = keyPath.toLower();
    if (!lower.endsWith(QLatin1String(".p8")) &&
        !lower.endsWith(QLatin1String(".pem")) &&
        !lower.endsWith(QLatin1String(".key"))) {
        out.error = QStringLiteral("Snowflake 私钥文件应为 .p8、.pem 或 .key 格式。");
        return out;
    }
    out.valid = true;
    out.authenticator = QStringLiteral("SNOWFLAKE_JWT");
    return out;
}

int normalizeKeepAliveIntervalSeconds(int rawSeconds) {
    if (rawSeconds <= 0)
        return 0;
    return qBound(10, rawSeconds, 3600);
}

QHash<QString, QString> parseEscapedCliConnectionParams(const QString &rawParamString) {
    QHash<QString, QString> out;
    QStringList tokens;
    QString current;
    bool escaped = false;
    for (int i = 0; i < rawParamString.size(); ++i) {
        const QChar ch = rawParamString.at(i);
        if (escaped) {
            current.append(QLatin1Char('\\'));
            current.append(ch);
            escaped = false;
        } else if (ch == QLatin1Char('\\')) {
            escaped = true;
        } else if (ch == QLatin1Char('|')) {
            tokens.append(current);
            current.clear();
        } else {
            current.append(ch);
        }
    }
    if (escaped)
        current.append(QLatin1Char('\\'));
    if (!current.isEmpty() || !tokens.isEmpty())
        tokens.append(current);

    auto unescapeField = [](const QString &s) -> QString {
        QString res;
        res.reserve(s.size());
        bool esc = false;
        for (int i = 0; i < s.size(); ++i) {
            const QChar ch = s.at(i);
            if (esc) {
                res.append(ch);
                esc = false;
            } else if (ch == QLatin1Char('\\')) {
                esc = true;
            } else {
                res.append(ch);
            }
        }
        if (esc)
            res.append(QLatin1Char('\\'));
        return res;
    };

    for (const QString &tok : tokens) {
        int eqPos = -1;
        bool esc = false;
        for (int i = 0; i < tok.size(); ++i) {
            const QChar ch = tok.at(i);
            if (esc) {
                esc = false;
            } else if (ch == QLatin1Char('\\')) {
                esc = true;
            } else if (ch == QLatin1Char('=')) {
                eqPos = i;
                break;
            }
        }
        if (eqPos <= 0)
            continue;
        const QString key = unescapeField(tok.left(eqPos)).trimmed();
        const QString val = unescapeField(tok.mid(eqPos + 1));
        if (!key.isEmpty())
            out.insert(key, val);
    }
    return out;
}

QString formatEscapedCliConnectionParamValue(const QString &rawValue) {
    QString out;
    out.reserve(rawValue.size() * 2);
    for (const QChar ch : rawValue) {
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('|') || ch == QLatin1Char('='))
            out.append(QLatin1Char('\\'));
        out.append(ch);
    }
    return out;
}

SqlServerEncryptionConfig normalizeSqlServerEncryptionConfig(const QString &rawEncryptMode,
                                                             bool trustServerCert,
                                                             const QString &hostNameInCert) {
    SqlServerEncryptionConfig cfg;
    const QString mode = rawEncryptMode.trimmed().toLower();
    if (mode == QLatin1String("strict")) {
        cfg.encryptMode = QStringLiteral("strict");
        cfg.trustServerCertificate = false; // TDS 8.0 strict mandates CA validation
    } else if (mode == QLatin1String("optional") || mode == QLatin1String("false") ||
               mode == QLatin1String("no") || mode == QLatin1String("0")) {
        cfg.encryptMode = QStringLiteral("optional");
        cfg.trustServerCertificate = trustServerCert;
    } else {
        cfg.encryptMode = QStringLiteral("mandatory");
        cfg.trustServerCertificate = trustServerCert;
    }
    cfg.hostNameInCertificate = hostNameInCert.trimmed();
    return cfg;
}

bool needsLegacyMysqlNativeAuthFallback(const QString &serverVersionOrError) {
    const QString s = serverVersionOrError.trimmed().toLower();
    if (s.isEmpty())
        return false;
    if (s.contains(QLatin1String("client_plugin_auth")) ||
        s.contains(QLatin1String("mysql_native_password"))) {
        return true;
    }
    static const QRegularExpression kLegacyMysql5Re(
        QStringLiteral("(?:^|\\b)5\\.[01567]\\.\\d+"));
    return kLegacyMysql5Re.match(s).hasMatch();
}

CliDatabaseFileOpenPlan planCliDatabaseFileOpen(const QString &filePath,
                                                 bool anotherInstanceRunning) {
    CliDatabaseFileOpenPlan plan;
    const QString raw = filePath.trimmed();
    if (raw.isEmpty() || raw.contains(QChar::Null))
        return plan;

    const QString cleaned = QDir::cleanPath(raw);
    const QString lower = cleaned.toLower();
    if (lower.endsWith(QLatin1String(".db")) ||
        lower.endsWith(QLatin1String(".sqlite")) ||
        lower.endsWith(QLatin1String(".sqlite3")) ||
        lower.endsWith(QLatin1String(".db3"))) {
        plan.inferredKind = DatabaseKind::SQLite;
    } else if (lower.endsWith(QLatin1String(".duckdb")) ||
               lower.endsWith(QLatin1String(".ddb"))) {
        plan.inferredKind = DatabaseKind::DuckDb;
    }
    plan.normalizedFilePath = cleaned;
    plan.delegateToExistingInstance =
        (anotherInstanceRunning && plan.inferredKind != DatabaseKind::Unknown);
    return plan;
}

QVector<QByteArray> extractAllPemCertificatesDer(const QString &pemBundleText,
                                                 QString *error) {
    static const QString kBeginMarker = QStringLiteral("-----BEGIN CERTIFICATE-----");
    static const QString kEndMarker = QStringLiteral("-----END CERTIFICATE-----");

    QVector<QByteArray> certs;
    int pos = 0;
    while (true) {
        const int beginIdx = pemBundleText.indexOf(kBeginMarker, pos);
        if (beginIdx < 0)
            break;
        const int endIdx = pemBundleText.indexOf(kEndMarker, beginIdx + kBeginMarker.size());
        if (endIdx < 0) {
            if (error)
                *error = QStringLiteral("PEM 证书链缺少结束标记。");
            return {};
        }
        const QString block = pemBundleText.mid(beginIdx, endIdx + kEndMarker.size() - beginIdx);
        QString certErr;
        const QByteArray der = extractPemCertificateDerBytes(block, &certErr);
        if (der.isEmpty()) {
            if (error)
                *error = certErr;
            return {};
        }
        certs.append(der);
        pos = endIdx + kEndMarker.size();
    }

    if (certs.isEmpty() && error && error->isEmpty())
        *error = QStringLiteral("PEM 证书包中未包含有效证书块。");
    return certs;
}

QStringList orderDualStackConnectAddresses(const QStringList &resolvedAddresses,
                                           bool preferIpv4Fallback) {
    QStringList ipv4;
    QStringList ipv6;
    QStringList other;
    QSet<QString> seen;

    for (const QString &raw : resolvedAddresses) {
        const QString a = raw.trimmed();
        if (a.isEmpty() || seen.contains(a))
            continue;
        seen.insert(a);

        QHostAddress parsed;
        if (parsed.setAddress(a)) {
            if (parsed.protocol() == QAbstractSocket::IPv4Protocol)
                ipv4.append(a);
            else if (parsed.protocol() == QAbstractSocket::IPv6Protocol)
                ipv6.append(a);
            else
                other.append(a);
        } else {
            other.append(a);
        }
    }

    QStringList ordered;
    if (preferIpv4Fallback) {
        ordered << ipv4 << ipv6 << other;
    } else {
        ordered << ipv6 << ipv4 << other;
    }
    return ordered;
}

bool isAzureMysqlFlexibleServerHost(const QString &host) {
    const QString h = host.trimmed().toLower();
    return h.endsWith(QLatin1String(".mysql.database.azure.com"));
}

QString recommendedAzureMysqlSslMode(const QString &host) {
    return isAzureMysqlFlexibleServerHost(host)
               ? QStringLiteral("verify-ca")
               : QStringLiteral("prefer");
}

QString formatConnectionTimeoutDiagnostic(const QString &host,
                                          int port,
                                          int timeoutSeconds) {
    const int sec = qMax(1, timeoutSeconds);
    const QString h = host.trimmed().isEmpty() ? QStringLiteral("<unknown>") : host.trimmed();
    return quesail::trText(QStringLiteral("连接 %1:%2 超时（已等待 %3 秒），请检查网络连通性、防火墙规则或超时设置。"))
        .arg(h)
        .arg(port)
        .arg(sec);
}

QString formatOceanBaseUserWithTenant(const QString &username,
                                      const QString &tenant,
                                      const QString &cluster) {
    const QString u = username.trimmed();
    const QString t = tenant.trimmed();
    const QString c = cluster.trimmed();
    if (u.isEmpty())
        return {};
    if (t.isEmpty() || u.contains(QLatin1Char('@')))
        return u;
    QString out = u + QLatin1Char('@') + t;
    if (!c.isEmpty())
        out += QLatin1Char('#') + c;
    return out;
}

bool requiresGaussDbSm3AuthDriver(const QString &serverErrorOrMethod) {
    const QString s = serverErrorOrMethod.trimmed().toLower();
    return s.contains(QLatin1String("sm3")) ||
           s.contains(QLatin1String("authentication type 13")) ||
           s.contains(QLatin1String("password_encryption_type"));
}

bool isValidSnowflakeOktaAuthenticatorUrl(const QString &authenticator) {
    const QString a = authenticator.trimmed();
    if (a.isEmpty())
        return false;
    const QString lower = a.toLower();
    if (lower == QLatin1String("snowflake") ||
        lower == QLatin1String("externalbrowser") ||
        lower == QLatin1String("snowflake_jwt")) {
        return true;
    }
    if (!lower.startsWith(QLatin1String("https://")))
        return false;
    const QUrl url(a);
    const QString host = url.host().toLower();
    return url.isValid() && !host.isEmpty() &&
           (host.endsWith(QLatin1String(".okta.com")) ||
            host.endsWith(QLatin1String(".oktapreview.com")) ||
            host.endsWith(QLatin1String(".okta-emea.com")));
}

CassandraSocketOptions normalizeCassandraSocketOptions(const CassandraSocketOptions &raw) {
    CassandraSocketOptions out = raw;
    out.connectTimeoutMs = qBound(500, raw.connectTimeoutMs, 120000);
    out.readTimeoutMs = qBound(500, raw.readTimeoutMs, 120000);
    return out;
}

QString buildPostgresUtf8ClientEncodingSql() {
    return QStringLiteral("SET client_encoding TO 'UTF8';");
}

QString diagnoseSqliteDatabaseLockedError(const QString &errorText,
                                          const QString &dbPath) {
    const QString e = errorText.trimmed().toLower();
    if (e.contains(QLatin1String("database is locked")) ||
        e.contains(QLatin1String("sqlite_busy")) ||
        e.contains(QLatin1String("sqlite_locked"))) {
        const QString name = dbPath.trimmed().isEmpty() ? QStringLiteral("SQLite 数据库") : dbPath.trimmed();
        return quesail::trText(QStringLiteral("%1 当前正被其他进程写入锁定（SQLITE_BUSY），请关闭占用程序或开启只读模式后重试。"))
            .arg(name);
    }
    return {};
}

QString redactCliConnectionArgForLogging(const QString &rawCliArg) {
    QString redacted = rawCliArg;
    static const QRegularExpression kSecretKvRe(
        QStringLiteral("((?:password|pwd|passphrase|secret|token|apikey)\\s*=\\s*)(\"(?:[^\"\\\\]|\\\\.)*\"|'(?:[^'\\\\]|\\\\.)*'|[^|\\s&;]+)"),
        QRegularExpression::CaseInsensitiveOption);
    redacted.replace(kSecretKvRe, QStringLiteral("\\1******"));
    return redacted;
}

int requiredPrivateKeyFilePosixMode() {
    return 0600;
}

bool shouldMaskPasswordFieldInput(bool isCommandLinePasswordSource) {
    return !isCommandLinePasswordSource;
}

QString normalizeWindowsUncProfilePath(const QString &rawPath) {
    const QString s = rawPath.trimmed();
    if (s.startsWith(QStringLiteral("\\\\")) || s.startsWith(QStringLiteral("//"))) {
        QString rest = s.mid(2);
        rest.replace(QLatin1Char('/'), QLatin1Char('\\'));
        while (rest.contains(QStringLiteral("\\\\")))
            rest.replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
        return QStringLiteral("\\\\") + rest;
    }
    return QDir::cleanPath(s);
}

bool supportsSocksProxyForDatabase(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::MySQL:
    case DatabaseKind::MariaDB:
    case DatabaseKind::SQLServer:
    case DatabaseKind::Oracle:
    case DatabaseKind::Redshift:
    case DatabaseKind::ClickHouse:
    case DatabaseKind::Snowflake:
    case DatabaseKind::Kingbase:
    case DatabaseKind::OpenGauss:
    case DatabaseKind::GaussDb:
    case DatabaseKind::Dameng:
    case DatabaseKind::OceanBase:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::Redis:
    case DatabaseKind::MongoDb:
    case DatabaseKind::Db2:
    case DatabaseKind::SapHana:
    case DatabaseKind::Teradata:
    case DatabaseKind::Vertica:
    case DatabaseKind::Exasol:
        return true;
    default:
        return false;
    }
}

QString formatSocks5ProxyEndpoint(const QString &host, int port) {
    const QString h = host.trimmed();
    if (h.isEmpty() || h.contains(QChar::Null) || h.contains(QLatin1Char('@')) ||
        h.contains(QLatin1Char('/')) || h.contains(QLatin1Char(' ')) ||
        port <= 0 || port > 65535)
        return {};
    if (h.contains(QLatin1Char(':')) && !h.startsWith(QLatin1Char('[')))
        return QStringLiteral("socks5://[%1]:%2").arg(h).arg(port);
    return QStringLiteral("socks5://%1:%2").arg(h).arg(port);
}

QString resolvePostgresDefaultSslMode(DatabaseKind kind, const QString &configuredSslMode) {
    const bool isPgFamily = (kind == DatabaseKind::PostgreSQL ||
                             kind == DatabaseKind::Kingbase ||
                             kind == DatabaseKind::OpenGauss ||
                             kind == DatabaseKind::GaussDb ||
                             kind == DatabaseKind::PolarDbPostgres ||
                             kind == DatabaseKind::CockroachDb ||
                             kind == DatabaseKind::YugabyteDb ||
                             kind == DatabaseKind::TimescaleDb ||
                             kind == DatabaseKind::Redshift);
    if (!isPgFamily)
        return configuredSslMode.trimmed();
    const QString mode = configuredSslMode.trimmed().toLower();
    if (mode == QLatin1String("disable") || mode == QLatin1String("allow") ||
        mode == QLatin1String("prefer") || mode == QLatin1String("require") ||
        mode == QLatin1String("verify-ca") || mode == QLatin1String("verify-full"))
        return mode;
    return QStringLiteral("prefer");
}

SqlServerReconnectDecision evaluateSqlServerAutoReconnect(const QString &errorText,
                                                          int attemptCount,
                                                          int maxAttempts) {
    SqlServerReconnectDecision out;
    const int cappedMax = qBound(1, maxAttempts, 10);
    if (attemptCount < 0 || attemptCount >= cappedMax)
        return out;
    const QString lower = errorText.toLower();
    const bool transient = lower.contains(QLatin1String("communication link failure")) ||
                           lower.contains(QLatin1String("connection reset")) ||
                           lower.contains(QLatin1String("broken pipe")) ||
                           lower.contains(QLatin1String("transport-level error")) ||
                           lower.contains(QLatin1String("tcp provider")) ||
                           lower.contains(QLatin1String("login timeout")) ||
                           lower.contains(QLatin1String("08s01")) ||
                           lower.contains(QLatin1String("10054"));
    if (!transient) {
        out.reason = QStringLiteral("非瞬断错误，不触发自动重连。");
        return out;
    }
    out.shouldReconnect = true;
    const int shift = qBound(0, attemptCount, 4);
    out.delayMs = qMin(16000, 500 * (1 << shift));
    out.reason = quesail::trText(QStringLiteral("检测到 SQL Server 网络瞬断，将在 %1 ms 后重连。")).arg(out.delayMs);
    return out;
}

bool shouldOverrideMysqlGroupConcatMaxLen(int userRequestedBytes) {
    return userRequestedBytes > 0;
}

QString buildIsolatedConnectionPoolKey(const QString &profileId,
                                       const QString &host,
                                       int port,
                                       const QString &user,
                                       const QString &database,
                                       const QString &credentialFingerprint) {
    return QStringLiteral("%1|%2:%3|%4|%5|%6")
        .arg(profileId.trimmed(),
             host.trimmed().toLower())
        .arg(port)
        .arg(user.trimmed(),
             database.trimmed(),
             credentialFingerprint.trimmed());
}

TlsProfileValidation validateTlsCertificateAndProtocol(const QString &sslMode,
                                                       const QString &caOrTruststorePath,
                                                       const QString &minTlsVersion) {
    TlsProfileValidation res;
    const QString mode = sslMode.trimmed().toLower();
    const QString ca = caOrTruststorePath.trimmed();
    const QString ver = minTlsVersion.trimmed().toUpper();

    if ((mode == QLatin1String("verify-ca") || mode == QLatin1String("verify-full") ||
         mode == QLatin1String("verify_ca") || mode == QLatin1String("verify_identity") ||
         mode == QLatin1String("truststore")) &&
        ca.isEmpty()) {
        res.error = quesail::trText(QStringLiteral("启用 %1 证书校验模式时必须指定 CA 证书或 Truststore 路径。")).arg(sslMode.trimmed());
        return res;
    }
    if (ver == QLatin1String("TLSV1") || ver == QLatin1String("TLSV1.0") ||
        ver == QLatin1String("TLSV1.1")) {
        res.legacyProtocolWarning = true;
        res.warning = quesail::trText(QStringLiteral("检测到弱加密协议版本 %1，建议升级服务端并使用 TLSv1.2 或 TLSv1.3。")).arg(ver);
    } else if (!ver.isEmpty() && ver != QLatin1String("TLSV1.2") && ver != QLatin1String("TLSV1.3")) {
        res.error = quesail::trText(QStringLiteral("不支持的最低 TLS 协议版本：%1。")).arg(minTlsVersion);
        return res;
    }
    res.valid = true;
    return res;
}

namespace {
bool isSensitiveJsonFieldName(const QString &key) {
    const QString lower = key.trimmed().toLower();
    return lower.contains(QLatin1String("password")) ||
           lower.contains(QLatin1String("passwd")) ||
           lower.contains(QLatin1String("secret")) ||
           lower.contains(QLatin1String("token")) ||
           lower.contains(QLatin1String("apikey")) ||
           lower.contains(QLatin1String("api_key")) ||
           lower.contains(QLatin1String("passphrase")) ||
           lower.contains(QLatin1String("privatekey")) ||
           lower.contains(QLatin1String("private_key"));
}

QJsonValue redactJsonValueRecursive(const QJsonValue &val);

QJsonObject redactJsonObjectInternal(const QJsonObject &obj) {
    QJsonObject out;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (isSensitiveJsonFieldName(it.key())) {
            out.insert(it.key(), QStringLiteral("******"));
        } else {
            out.insert(it.key(), redactJsonValueRecursive(it.value()));
        }
    }
    return out;
}

QJsonValue redactJsonValueRecursive(const QJsonValue &val) {
    if (val.isObject())
        return redactJsonObjectInternal(val.toObject());
    if (val.isArray()) {
        QJsonArray arr;
        for (const QJsonValue &elem : val.toArray())
            arr.append(redactJsonValueRecursive(elem));
        return arr;
    }
    return val;
}
} // namespace

QJsonObject redactSensitiveFieldsFromJsonObject(const QJsonObject &obj) {
    return redactJsonObjectInternal(obj);
}

bool clickHouseRequiresExternalBrowserAuth(const QString &authMethod) {
    const QString m = authMethod.trimmed().toLower();
    return m == QLatin1String("externalbrowser") ||
           m == QLatin1String("sso_browser") ||
           m == QLatin1String("oauth_browser");
}

QString normalizeServerImportSslMode(const QString &rawSslMode) {
    const QString m = rawSslMode.trimmed().toLower();
    if (m == QLatin1String("verify-full") || m == QLatin1String("verify_identity"))
        return QStringLiteral("verify-full");
    if (m == QLatin1String("verify-ca") || m == QLatin1String("verify_ca"))
        return QStringLiteral("verify-ca");
    if (m == QLatin1String("require"))
        return QStringLiteral("require");
    if (m == QLatin1String("allow"))
        return QStringLiteral("allow");
    if (m == QLatin1String("disable"))
        return QStringLiteral("disable");
    return QStringLiteral("prefer");
}

QStringList addSchemaIncludeFilterRule(QStringList existingRules,
                                       const QString &newRule,
                                       int maxRules) {
    const QString rule = newRule.trimmed();
    if (rule.isEmpty() || existingRules.size() >= qBound(1, maxRules, 5000))
        return existingRules;
    for (const QString &r : existingRules) {
        if (r.compare(rule, Qt::CaseInsensitive) == 0)
            return existingRules;
    }
    existingRules.append(rule);
    return existingRules;
}

QString encodePostgresConnStringComponent(const QString &rawComponent) {
    return QString::fromUtf8(QUrl::toPercentEncoding(rawComponent));
}

MysqlSocketUriParts parseMysqlSocketUri(const QString &rawUri) {
    MysqlSocketUriParts parts;
    const QString trimmed = rawUri.trimmed();
    if (!trimmed.startsWith(QLatin1String("mysql://"), Qt::CaseInsensitive))
        return parts;
    const QUrl url(trimmed);
    if (!url.isValid())
        return parts;
    const QUrlQuery q(url);
    QString sock = q.queryItemValue(QStringLiteral("socket"));
    if (sock.isEmpty())
        sock = q.queryItemValue(QStringLiteral("unix_socket"));
    if (sock.trimmed().isEmpty())
        return parts;
    parts.valid = true;
    parts.user = url.userName();
    QString db = url.path();
    while (db.startsWith(QLatin1Char('/')))
        db.remove(0, 1);
    parts.database = db;
    parts.socketPath = QDir::cleanPath(sock.trimmed());
    return parts;
}

QString diagnoseDockerPostgresConnectionError(const QString &errorText,
                                              const QString &host,
                                              int port) {
    const QString err = errorText.trimmed().toLower();
    if (err.contains(QLatin1String("connection refused")) ||
        err.contains(QLatin1String("could not connect to server")) ||
        err.contains(QLatin1String("timeout expired"))) {
        const QString h = host.trimmed().toLower();
        if (h == QLatin1String("localhost") || h == QLatin1String("127.0.0.1")) {
            return quesail::trText(QStringLiteral("无法连接到本地 PostgreSQL（端口 %1）：若服务运行在 Docker 容器中，请确认已映射 `-p %1:5432`；在容器内互连请使用 `host.docker.internal`。"))
                .arg(port > 0 ? port : 5432);
        }
        return quesail::trText(QStringLiteral("连接 PostgreSQL 容器（%1:%2）超时或被拒绝：请检查 Docker 端口映射与 pg_hba.conf 监听配置。"))
            .arg(host.trimmed())
            .arg(port > 0 ? port : 5432);
    }
    return {};
}

QString quoteSqlServerIdentifierAlways(const QString &identifier) {
    QString s = identifier.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char(']'), QStringLiteral("]]"));
    return QLatin1Char('[') + s + QLatin1Char(']');
}

QString keepAlivePingQueryForKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Oracle:
    case DatabaseKind::OceanBaseOracle:
    case DatabaseKind::Dameng:
        return QStringLiteral("SELECT 1 FROM DUAL");
    case DatabaseKind::Db2:
        return QStringLiteral("SELECT 1 FROM SYSIBM.SYSDUMMY1");
    case DatabaseKind::Informix:
        return QStringLiteral("SELECT 1 FROM systables WHERE tabid = 1");
    case DatabaseKind::Firebird:
        return QStringLiteral("SELECT 1 FROM RDB$DATABASE");
    case DatabaseKind::SapHana:
        return QStringLiteral("SELECT 1 FROM DUMMY");
    case DatabaseKind::Redis:
        return QStringLiteral("PING");
    default:
        return QStringLiteral("SELECT 1");
    }
}

QString buildGaussDbMultiNodeJdbcParams(const QStringList &hostPorts,
                                        const QString &database,
                                        bool mCompatibilityMode,
                                        const QString &targetServerType) {
    QStringList hosts;
    for (QString hp : hostPorts) {
        hp = hp.trimmed();
        if (!hp.isEmpty() && !hp.contains(QChar::Null))
            hosts << hp;
    }
    const QString db = database.trimmed();
    if (hosts.isEmpty() || db.isEmpty() || db.contains(QChar::Null))
        return {};
    QUrlQuery q;
    const QString serverType = targetServerType.trimmed().isEmpty()
        ? QStringLiteral("master")
        : targetServerType.trimmed();
    q.addQueryItem(QStringLiteral("targetServerType"), serverType);
    q.addQueryItem(QStringLiteral("loadBalanceHosts"), QStringLiteral("true"));
    if (mCompatibilityMode) {
        q.addQueryItem(QStringLiteral("compatibleMode"), QStringLiteral("M"));
        q.addQueryItem(QStringLiteral("allowEncodingChanges"), QStringLiteral("true"));
    }
    return QStringLiteral("jdbc:opengauss://%1/%2?%3")
        .arg(hosts.join(QLatin1Char(',')),
             QString::fromUtf8(QUrl::toPercentEncoding(db)),
             q.toString(QUrl::FullyEncoded));
}

QVector<QPair<QString, QString>> normalizeMariaDb106SslOptions(const QString &serverVersion,
                                                             const QString &sslMode,
                                                             bool allowSelfSigned) {
    Q_UNUSED(serverVersion);
    const QString mode = sslMode.trimmed().toLower();
    if (mode.isEmpty() || mode == QLatin1String("disable") || mode == QLatin1String("disabled"))
        return {{QStringLiteral("sslMode"), QStringLiteral("disable")}};
    if (allowSelfSigned || mode == QLatin1String("trust") || mode == QLatin1String("trust-ca")) {
        return {
            {QStringLiteral("sslMode"), QStringLiteral("trust")},
            {QStringLiteral("trustServerCertificate"), QStringLiteral("true")},
            {QStringLiteral("enabledSslProtocolSuites"), QStringLiteral("TLSv1.2,TLSv1.3")}
        };
    }
    return {
        {QStringLiteral("sslMode"), mode == QLatin1String("verify-full") ? QStringLiteral("verify-full") : QStringLiteral("verify-ca")},
        {QStringLiteral("enabledSslProtocolSuites"), QStringLiteral("TLSv1.2,TLSv1.3")}
    };
}

ParsedMySqlConnectionUrl parseMySqlConnectionUrlSafe(const QString &url) {
    ParsedMySqlConnectionUrl out;
    QString raw = url.trimmed();
    if (raw.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive))
        raw = raw.mid(5);
    const QUrl parsed(raw, QUrl::TolerantMode);
    if (!parsed.isValid() ||
        (parsed.scheme().compare(QLatin1String("mysql"), Qt::CaseInsensitive) != 0 &&
         parsed.scheme().compare(QLatin1String("mariadb"), Qt::CaseInsensitive) != 0)) {
        out.error = QStringLiteral("无效的 MySQL/MariaDB 连接 URL。");
        return out;
    }
    out.host = parsed.host().trimmed();
    if (out.host.isEmpty()) {
        out.error = QStringLiteral("MySQL 连接 URL 缺少主机名。");
        return out;
    }
    out.port = parsed.port(3306);
    QString path = parsed.path();
    if (path.startsWith(QLatin1Char('/')))
        path.remove(0, 1);
    const int slash = path.indexOf(QLatin1Char('/'));
    out.database = (slash >= 0) ? path.left(slash).trimmed() : path.trimmed();
    const QUrlQuery q(parsed);
    const auto items = q.queryItems(QUrl::FullyDecoded);
    for (const auto &kv : items) {
        const QString k = kv.first.trimmed();
        // Never retain credentials embedded inside URL query/userinfo.
        if (k.compare(QLatin1String("password"), Qt::CaseInsensitive) == 0 ||
            k.compare(QLatin1String("pwd"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        out.queryParams.insert(k, kv.second);
    }
    out.valid = true;
    return out;
}

bool evaluateConnectionHealthAfterResume(qint64 idleSecondsSinceLastQuery,
                                         bool systemSlept,
                                         int serverWaitTimeoutSec) {
    if (systemSlept)
        return false;
    const int limit = qMax(30, serverWaitTimeoutSec);
    return idleSecondsSinceLastQuery < limit;
}

bool canForceCloseUnreachableConnection(bool isConnecting, bool isUnreachable, qint64 waitMs) {
    if (isUnreachable)
        return true;
    return isConnecting && waitMs >= 1500;
}

QString diagnoseMalformedPacketError(DatabaseKind kind, const QString &errorText) {
    const QString l = errorText.trimmed().toLower();
    if (!l.contains(QLatin1String("malformed packet")) &&
        !l.contains(QLatin1String("packets out of order")) &&
        !l.contains(QLatin1String("incomplete message"))) {
        return {};
    }
    return quesail::trText(QStringLiteral("[%1] 检测到协议报文格式异常（Malformed packet）：请核对端口与协议是否匹配、SSL/TLS 开关或服务端版本兼容性。"))
        .arg(databaseKindName(kind));
}

bool validatePreConnectCommandHook(const QString &commandLine, QString *warningOut) {
    const QString cmd = commandLine.trimmed();
    if (cmd.isEmpty() || cmd.contains(QChar::Null)) {
        if (warningOut) *warningOut = QStringLiteral("连接前脚本命令不能为空。");
        return false;
    }
    return true;
}

QString formatCopyableRedactedConnectionUrl(DatabaseKind kind,
                                            const QString &host,
                                            int port,
                                            const QString &database,
                                            const QString &username) {
    const QString h = host.trimmed().isEmpty() ? QStringLiteral("localhost") : host.trimmed();
    const QString db = database.trimmed();
    const QString user = username.trimmed();
    const QString scheme = isMySqlFamily(kind) ? QStringLiteral("mysql")
        : (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Kingbase ||
           kind == DatabaseKind::GaussDb || kind == DatabaseKind::OpenGauss)
            ? QStringLiteral("postgres")
            : databaseKindKey(kind);
    const QString authPart = user.isEmpty()
        ? QString()
        : (QString::fromUtf8(QUrl::toPercentEncoding(user)) + QLatin1Char('@'));
    const QString portPart = (port > 0) ? (QLatin1Char(':') + QString::number(port)) : QString();
    const QString pathPart = db.isEmpty()
        ? QString()
        : (QLatin1Char('/') + QString::fromUtf8(QUrl::toPercentEncoding(db)));
    return QStringLiteral("%1://%2%3%4%5").arg(scheme, authPart, h, portPart, pathPart);
}

QString formatMissingDriverLibraryHint(DatabaseKind kind) {
    return quesail::trText(QStringLiteral("未找到 %1 所需的客户端库或 JDBC 驱动，请打开“驱动管理”安装或指定驱动包。"))
        .arg(databaseKindName(kind));
}

QString expandLocalPath(const QString &path) {
    const QString trimmed = path.trimmed();
    if (trimmed == QLatin1String("~"))
        return QDir::homePath();
    if (trimmed.startsWith(QStringLiteral("~/")) || trimmed.startsWith(QStringLiteral("~\\")))
        return QDir::home().filePath(trimmed.mid(2));
    return trimmed;
}

}
