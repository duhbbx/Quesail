#include <QHostAddress>
#include "quesail/driver_packages.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/http_services.hpp"
#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/types.hpp"
#include <QFileInfo>
#include <QDir>
#include <QUrl>
#include <QRegularExpression>
#include <QJsonArray>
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
    return {{"notes",p.notes},{"jdbcDriverJar",p.jdbcDriverJar},{"jdbcDriverClass",p.jdbcDriverClass},{"jdbcConnectionUrl",p.jdbcConnectionUrl},{"cacheJava",p.cacheJava},{"bigQueryLocation",p.bigQueryLocation},{"bigQueryMaxBilled",p.bigQueryMaxBilled},{"mongoAuthDatabase",p.mongoAuthDatabase},{"databendWarehouse",p.databendWarehouse},{"kafkaSasl",p.kafkaSasl},{"cnosTenant",p.cnosTenant},{"tdWsLibrary",p.tdWsLibrary},{"hiveHttpPath",p.hiveHttpPath},{"hivePrincipal",p.hivePrincipal},{"hiveJava",p.hiveJava},{"hiveKrb5Config",p.hiveKrb5Config},{"cassandraConsistency",p.cassandraConsistency},{"h2File",p.h2File},{"iotdbTable",p.iotdbTable},{"savePassword",p.savePassword},{"advanced",QJsonObject{{"connectTimeout",a.connectTimeout},{"readTimeout",a.readTimeout},{"writeTimeout",a.writeTimeout},{"keepAlive",a.keepAlive},{"keepAliveSeconds",a.keepAliveSeconds},{"maxSessions",a.maxSessions},{"compression",a.compression},{"autoConnect",a.autoConnect},{"charset",a.charset},{"socketFile",a.socketFile},{"initialSql",a.initialSql},{"applicationName",a.applicationName},{"extraOptions",a.extraOptions},{"sqlServerOdbcDriver",int(a.sqlServerOdbcDriver)},{"sqlServerAuthMode",int(a.sqlServerAuthMode)},{"snowflakeAuthMode",int(a.snowflakeAuthMode)},{"snowflakePrivateKeyFile",a.snowflakePrivateKeyFile},{"clientTextEncoding",a.clientTextEncoding},{"restrictDdl",a.restrictDdl},{"catalogObjectLimit",a.catalogObjectLimit}}},
    {"ssl",QJsonObject{{"verification",int(s.verification)},{"caFile",s.caFile},{"certificateFile",s.certificateFile},{"keyFile",s.keyFile},{"ciphers",s.ciphers},{"tlsVersions",s.tlsVersions},{"serverName",s.serverName},{"walletDirectory",s.walletDirectory},{"serverDN",s.serverDN},{"damengKeystoreDirectory",s.damengKeystoreDirectory},{"saveDamengKeystorePassword",s.saveDamengKeystorePassword}}},
    {"ssh",QJsonObject{{"enabled",t.enabled},{"host",t.host},{"port",t.port},{"user",t.user},{"authentication",int(t.authentication)},{"keyFile",t.keyFile},{"knownHostsFile",t.knownHostsFile},{"hostKey",t.hostKey},{"savePassword",t.savePassword},{"savePassphrase",t.savePassphrase},{"jumpIds",QJsonArray::fromStringList(t.jumpIds)},{"environment",int(t.environment)},{"sessionOptions",t.sessionOptions ? QJsonValue(sshSessionOptionsJson(*t.sessionOptions)) : QJsonValue(QJsonValue::Null)},{"startupCommand",t.startupCommand},{"runStartupCommand",t.runStartupCommand},{"x11Forwarding",t.x11Forwarding},{"x11Screen",t.x11Screen},{"x11Display",t.x11Display},{"x11SingleConnection",t.x11SingleConnection},{"portForwards",forwardArray}}},
    {"http",QJsonObject{{"enabled",h.enabled},{"url",h.url},{"authentication",h.authentication},{"user",h.user},{"savePassword",h.savePassword},{"base64",h.base64},{"proxyEnabled",h.proxyEnabled},{"proxyHost",h.proxyHost},{"proxyPort",h.proxyPort},{"proxyUser",h.proxyUser}}},
    {"proxy",QJsonObject{{"type",int(px.type)},{"host",px.host},{"port",px.port},{"user",px.user},{"savePassword",px.savePassword}}},
    {"cloudAuth",cloudAuthSpecToJson(p.cloudAuth)},
    {"secretReference",secretReferenceToJson(p.secretReference)},
    {"interSystemsAtelierPort",p.interSystemsAtelierPort},{"interSystemsAtelierTls",p.interSystemsAtelierTls},
    {"redis",QJsonObject{{"mode",int(p.redis.mode)},{"extraSeeds",QJsonArray::fromStringList(p.redis.extraSeeds)},
                         {"sentinelMaster",p.redis.sentinelMaster},{"sentinelUser",p.redis.sentinelUser},
                         {"sentinelAuthentication",p.redis.sentinelAuthentication}}},
    {"oracle",QJsonObject{{"addressKind",int(o.addressKind)},{"role",int(o.role)},{"clientDirectory",o.clientDirectory},{"configDirectory",o.configDirectory},{"externalAuthentication",o.externalAuthentication}}},
    {"objectStorage",QJsonObject{{"region",p.objectStorage.region},{"bucket",p.objectStorage.bucket},{"pathStyle",p.objectStorage.pathStyle}}},
    {"comm",QJsonObject{{"mode",p.comm.mode},{"baudRate",p.comm.baudRate},{"dataBits",p.comm.dataBits},{"stopBits",p.comm.stopBits},{"parity",p.comm.parity},{"lineEnding",p.comm.lineEnding},{"hexDisplay",p.comm.hexDisplay}}},
    {"kubernetes",QJsonObject{{"kubeconfigPath",p.kubernetes.kubeconfigPath},{"context",p.kubernetes.context},{"defaultNamespace",p.kubernetes.defaultNamespace},{"insecureSkipTlsVerify",p.kubernetes.insecureSkipTlsVerify}}},
    {"ldap",QJsonObject{{"baseDn",p.ldap.baseDn},{"defaultFilter",p.ldap.defaultFilter},{"startTls",p.ldap.startTls},{"maskSecrets",p.ldap.maskSecrets}}}};
}
void readConnectionOptions(ConnectionProfile& p,const QJsonObject& value){auto a=value["advanced"].toObject(),s=value["ssl"].toObject(),t=value["ssh"].toObject(),h=value["http"].toObject(),o=value["oracle"].toObject();p.notes=value["notes"].toString();p.jdbcDriverJar=value["jdbcDriverJar"].toString();p.jdbcDriverClass=value["jdbcDriverClass"].toString();p.jdbcConnectionUrl=value["jdbcConnectionUrl"].toString();p.cacheJava=value["cacheJava"].toString();p.bigQueryLocation=value["bigQueryLocation"].toString();p.bigQueryMaxBilled=value["bigQueryMaxBilled"].toString();p.mongoAuthDatabase=value["mongoAuthDatabase"].toString();p.databendWarehouse=value["databendWarehouse"].toString();p.kafkaSasl=value["kafkaSasl"].toString();p.cnosTenant=value["cnosTenant"].toString();p.tdWsLibrary=value["tdWsLibrary"].toString();p.hiveHttpPath=value["hiveHttpPath"].toString();p.hivePrincipal=value["hivePrincipal"].toString();p.hiveJava=value["hiveJava"].toString();p.hiveKrb5Config=value["hiveKrb5Config"].toString();p.cassandraConsistency=value["cassandraConsistency"].toString();p.h2File=value["h2File"].toBool();p.iotdbTable=value["iotdbTable"].toBool();p.savePassword=value["savePassword"].toBool();
    p.interSystemsAtelierPort=isInterSystems(p.driver)?qBound(0,value["interSystemsAtelierPort"].toInt(0),65535):0;
    p.interSystemsAtelierTls=!isInterSystems(p.driver) || value["interSystemsAtelierTls"].toBool(true);
    const auto redis = value["redis"].toObject();
    p.redis = {};
    p.redis.mode = RedisMode(qBound(0, redis["mode"].toInt(), 2));
    for (const auto &seed : redis["extraSeeds"].toArray())
        if (p.redis.extraSeeds.size() < 8) p.redis.extraSeeds << seed.toString();
    p.redis.sentinelMaster = redis["sentinelMaster"].toString();
    p.redis.sentinelUser = redis["sentinelUser"].toString();
    p.redis.sentinelAuthentication = redis["sentinelAuthentication"].toBool();
    p.advanced.connectTimeout=qBound(1,a["connectTimeout"].toInt(5),600);p.advanced.readTimeout=qBound(0,a["readTimeout"].toInt(0),86400);p.advanced.writeTimeout=qBound(0,a["writeTimeout"].toInt(30),86400);p.advanced.keepAlive=a["keepAlive"].toBool();p.advanced.keepAliveSeconds=qBound(1,a["keepAliveSeconds"].toInt(240),86400);p.advanced.maxSessions=qBound(0,a["maxSessions"].toInt(),16);p.advanced.compression=a["compression"].toBool();p.advanced.autoConnect=a["autoConnect"].toBool();p.advanced.charset=a["charset"].toString();p.advanced.socketFile=a["socketFile"].toString();p.advanced.initialSql=a["initialSql"].toString();p.advanced.applicationName=a["applicationName"].toString("Quesail");p.advanced.extraOptions=a["extraOptions"].toString();p.advanced.sqlServerOdbcDriver=SqlServerOdbcDriver(a["sqlServerOdbcDriver"].toInt());p.advanced.sqlServerAuthMode=SqlServerAuthMode(qBound(0,a["sqlServerAuthMode"].toInt(),4));p.advanced.snowflakeAuthMode=SnowflakeAuthMode(qBound(0,a["snowflakeAuthMode"].toInt(),2));p.advanced.snowflakePrivateKeyFile=a["snowflakePrivateKeyFile"].toString();p.advanced.clientTextEncoding=a["clientTextEncoding"].toString().trimmed();p.advanced.restrictDdl=a["restrictDdl"].toBool();{const int lim=a["catalogObjectLimit"].toInt(0);p.advanced.catalogObjectLimit=lim<=0?0:qBound(100,lim,50000);}
    const int fallback=p.driver==DatabaseKind::SQLServer || p.driver==DatabaseKind::Oracle?int(SslVerification::Identity):0;p.ssl.verification=SslVerification(qBound(0,s["verification"].toInt(fallback),2));p.ssl.caFile=s["caFile"].toString();p.ssl.certificateFile=s["certificateFile"].toString();p.ssl.keyFile=s["keyFile"].toString();p.ssl.ciphers=s["ciphers"].toString();p.ssl.tlsVersions=s["tlsVersions"].toString();p.ssl.serverName=s["serverName"].toString();p.ssl.walletDirectory=s["walletDirectory"].toString();p.ssl.serverDN=s["serverDN"].toString();p.ssl.damengKeystoreDirectory=s["damengKeystoreDirectory"].toString();p.ssl.saveDamengKeystorePassword=s["saveDamengKeystorePassword"].toBool();
    p.ssh.enabled=t["enabled"].toBool();p.ssh.host=t["host"].toString();p.ssh.port=qBound(1,t["port"].toInt(22),65535);p.ssh.user=t["user"].toString();p.ssh.authentication=SshAuthentication(qBound(0,t["authentication"].toInt(),3));p.ssh.keyFile=t["keyFile"].toString();p.ssh.knownHostsFile=t["knownHostsFile"].toString();p.ssh.hostKey=t["hostKey"].toString();p.ssh.savePassword=t["savePassword"].toBool();p.ssh.savePassphrase=t["savePassphrase"].toBool();
    p.ssh.jumpIds.clear();
    for (const auto &id : t["jumpIds"].toArray()) p.ssh.jumpIds << id.toString();
    p.ssh.environment=SshEnvironment(qBound(0,t["environment"].toInt(),3));
    p.ssh.sessionOptions.reset();
    if (t["sessionOptions"].isObject()) p.ssh.sessionOptions=readSshSessionOptions(t["sessionOptions"].toObject());
    else if (p.driver==DatabaseKind::Ssh && !t.contains("sessionOptions")) {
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
    const auto osObj = value["objectStorage"].toObject();
    p.objectStorage = {};
    p.objectStorage.region = osObj["region"].toString();
    p.objectStorage.bucket = osObj["bucket"].toString();
    p.objectStorage.pathStyle = osObj["pathStyle"].toBool(false);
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
            fail("附加连接选项名称无效：" + key);
        if (value.contains(QChar::Null))
            fail("附加连接选项值包含无效字符：" + key);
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
            fail("指定的 Kubeconfig 文件不存在：" + p.kubernetes.kubeconfigPath.trimmed());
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
            fail("LDAP 默认过滤器无效：" + filterErr);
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
        if (ssh.jumpIds.size() > maxSshJumpHosts) fail("SSH 最多允许 8 个跳板");
        QSet<QString> visited;
        for (const auto &id : ssh.jumpIds) {
            if (id.isEmpty() || id == p.id || visited.contains(id)) fail("SSH 跳板链路包含重复连接");
            visited.insert(id);
        }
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
        const auto driver = p.advanced.sqlServerOdbcDriver;
        if (driver != SqlServerOdbcDriver::Automatic && driver != SqlServerOdbcDriver::Driver18 &&
            driver != SqlServerOdbcDriver::Driver17)
            fail("SQL Server ODBC 驱动选择无效");
        if (p.tls && !p.ssl.serverName.isEmpty() && driver == SqlServerOdbcDriver::Driver17)
            fail("自定义证书主机名需要 Microsoft ODBC Driver 18");
    }
    if(p.ssh.enabled && p.http.enabled)fail("SSH 和 HTTP 隧道不能同时启用");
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
        static const QRegularExpression hostName(R"(^[A-Za-z0-9._-]+$)");
        if ((!hostName.match(p.host).hasMatch() && QHostAddress(p.host).isNull()) || p.port < 1 || p.port > 65535)
            fail("Firebird 主机或端口无效");
        if (p.database.isEmpty() || p.database.contains(QRegularExpression("[\\x00-\\x1f?#]")))
            fail("请填写 Firebird 服务端数据库别名或文件路径");
        if (p.user.isEmpty()) fail("请填写 Firebird 用户名");
        if (p.tls) fail("Firebird 使用原生 WireCrypt 加密");
        if (!p.advanced.socketFile.isEmpty()) fail("Firebird 使用远程 TCP 连接");
    }
    if (p.driver==DatabaseKind::DuckDb) {
        if (!QFileInfo(p.database).isFile()) fail("请选择已存在的 DuckDB 文件");
        if (p.ssh.enabled || p.tls) fail("DuckDB 本地文件不使用 SSH 或 TLS");
    }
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
        if(p.host.isEmpty() || p.port<1 || p.port>65535)fail(name + " 主机或端口无效");
        if(!p.database.isEmpty() && (!numeric || index<0))fail(name + " 数据库编号须为非负整数");
        if(p.tls && (!p.ssl.keyFile.isEmpty() || !p.ssl.certificateFile.isEmpty() ||
                      !p.ssl.ciphers.isEmpty() || !p.ssl.tlsVersions.isEmpty()))
            fail(name + " TLS 使用系统或指定 CA 和服务器身份校验");
        if(!p.advanced.socketFile.isEmpty())fail(name + " 使用 TCP 主机与端口");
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
    if (p.driver == DatabaseKind::Snowflake && p.advanced.snowflakeAuthMode == SnowflakeAuthMode::KeyPair) {
        const QFileInfo keyFile(p.advanced.snowflakePrivateKeyFile);
        if (p.advanced.snowflakePrivateKeyFile.trimmed().isEmpty() || !keyFile.isFile() || !keyFile.isReadable())
            fail("Snowflake 密钥对认证需要选择可读取的私钥文件");
    }
    validateConnectionProxy(p);
    if(usesJdbcDriver(p.driver)) {
        const QFileInfo jar(jdbcJarPath(p.driver,p.jdbcDriverJar));
        if(!jar.isFile() || !jar.isReadable() || jar.suffix().compare("jar",Qt::CaseInsensitive)!=0)
            fail("请选择数据库官方 JDBC JAR 文件");
    }
    if (isTrinoFamily(p.driver)) {
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535 || p.user.isEmpty()) fail("请填写协调器主机、端口和用户名");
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
    if (isCqlFamily(p.driver)) {
        auto host = p.host;
        if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1,host.size()-2);
        static const QRegularExpression dns("^[A-Za-z0-9_.-]+$");
        const auto ip = QHostAddress(host);
        if (host.contains('%') || (ip.isNull() && !dns.match(host).hasMatch()) || p.port < 1 || p.port > 65535)
            fail("请输入单个有效的 Cassandra 主机和端口");
        if (!p.cassandraConsistency.isEmpty() &&
            !QStringList{"LOCAL_ONE","ONE","QUORUM","LOCAL_QUORUM","ALL"}.contains(p.cassandraConsistency))
            fail("Cassandra 一致性级别无效");
        if (p.tls && (ip.isNull() || p.ssl.caFile.isEmpty() || p.ssh.enabled || !p.ssl.serverName.isEmpty() ||
                      !p.ssl.certificateFile.isEmpty() || !p.ssl.keyFile.isEmpty() || !p.ssl.ciphers.isEmpty() ||
                      !p.ssl.tlsVersions.isEmpty()))
            fail("Cassandra TLS 请填写证书中的服务 IP 和 CA 文件，SSH 使用独立的隧道配置");
        if (p.readOnly) fail("请使用 Cassandra 授权的只读角色");
    }
    if (isHiveThrift(p.driver)) {
        static const QRegularExpression schema("^[A-Za-z0-9_]+$");
        static const QRegularExpression httpPath("^[A-Za-z0-9_-]+(?:/[A-Za-z0-9_-]+)*$");
        static const QRegularExpression principal("^[A-Za-z0-9_-]+/[A-Za-z0-9_.-]+@[A-Za-z0-9_.-]+$");
        if (p.host.isEmpty() || p.port < 1 || p.port > 65535) fail("请填写 Thrift Server 主机和端口");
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
            if(p.host.isEmpty() || p.port<1 || p.port>65535)fail("主机或端口无效");
            if(p.database.isEmpty())fail("请填写数据库名称");
        }
        if(p.readOnly)fail("请使用服务器授权的只读账号");
    }
    if(p.driver==DatabaseKind::Dameng) {
        if(p.host.isEmpty() || p.port<1 || p.port>65535)fail("达梦主机或端口无效");
        if(p.user.isEmpty())fail("请填写达梦用户名");
        if(p.tls) {
            const QFileInfo directory(p.ssl.damengKeystoreDirectory);
            const QFileInfo keystore(QDir(directory.absoluteFilePath()).filePath(".keystore"));
            if(!directory.isDir() || !keystore.isFile() || !keystore.isReadable())
                fail("请选择包含 .keystore 的达梦 SSL 证书目录");
        }
    }
    if(p.advanced.connectTimeout<1 || p.advanced.connectTimeout>600)fail("连接超时须在 1 至 600 秒之间");
    if(p.ssh.enabled){if(!p.advanced.socketFile.isEmpty())fail("SSH 隧道使用数据库主机和端口，请取消本地 Socket 文件");if(p.ssh.host.isEmpty() || p.ssh.user.isEmpty())fail("请填写 SSH 主机和用户名");if(p.ssh.port<1 || p.ssh.port>65535)fail("SSH 端口无效");if((p.ssh.authentication==SshAuthentication::PublicKey || p.ssh.authentication==SshAuthentication::PasswordAndKey) && !QFileInfo(p.ssh.keyFile).isFile())fail("请选择可读取的 SSH 私钥文件");}
    if(p.http.enabled){if(!quesail::isMySqlFamily(p.driver) && !usesNativePostgres(p.driver) && p.driver!=DatabaseKind::SQLite)fail("该引擎不支持 HTTP 脚本隧道");QUrl url(p.http.url);if(!url.isValid() || url.host().isEmpty() || (url.scheme()!="http" && url.scheme()!="https"))fail("HTTP 隧道需要完整的 http / https 地址");if(!url.userInfo().isEmpty())fail("请在验证区域填写 HTTP 凭据，不要把密码写入网址");}
    if(p.tls && p.driver!=DatabaseKind::Dameng && !p.http.enabled)for(const auto& path:{p.ssl.caFile,p.ssl.certificateFile,p.ssl.keyFile})if(!path.isEmpty() && !QFileInfo(path).isFile())fail("证书或密钥文件不存在："+path);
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
    if (profile.driver == DatabaseKind::SQLite)
        return 1;
    if (profile.advanced.maxSessions <= 0)
        return qMin(8, boundedCap);
    return qBound(1, profile.advanced.maxSessions, boundedCap);
}

bool allowsConcurrentReadOnlyQueries(const ConnectionProfile &profile, int activeSessions) {
    if (profile.driver == DatabaseKind::SQLite)
        return false;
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
    if (kind == DatabaseKind::DuckDB)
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

}
