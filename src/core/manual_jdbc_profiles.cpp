#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/informix.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/types.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

const QVector<ManualJdbcProfile> presets{
    {K::CustomJdbc,"custom-jdbc","自定义 JDBC","","jdbc:<protocol>:<connection>",0},
    {K::JdbcX,"jdbcx","JDBCX","","jdbc:<protocol>:<connection>",0},
    {K::H2Legacy,"h2-legacy","H2 2.1 Legacy","org.h2.Driver","jdbc:h2:tcp://host:9092/database;IFEXISTS=TRUE",9092},
    {K::MogDb,"mogdb","云和恩墨 MogDB","org.opengauss.Driver","jdbc:opengauss://host:5432/database",5432},
    {K::HsqlDb,"hsqldb","HSQLDB / HyperSQL","org.hsqldb.jdbc.JDBCDriver","jdbc:hsqldb:hsql://host:9001/database",9001},
    {K::Derby,"derby","Apache Derby","org.apache.derby.jdbc.ClientDriver","jdbc:derby://host:1527/database",1527},
    {K::Informix,"informix","IBM Informix","com.informix.jdbc.IfxDriver",
     "jdbc:informix-sqli://host:9088/database:INFORMIXSERVER=instance",9088},
    {K::DatabricksSql,"databricks-sql","Databricks SQL","com.databricks.client.jdbc.Driver",
     "jdbc:databricks://host:443/default;httpPath=/sql/1.0/warehouses/id;AuthMech=3",443},
    {K::SapHana,"sap-hana","SAP HANA","com.sap.db.jdbc.Driver","jdbc:sap://host:30015/?encrypt=true",30015},
    {K::Teradata,"teradata","Teradata","com.teradata.jdbc.TeraDriver","jdbc:teradata://host/DATABASE=database",1025},
    {K::Vertica,"vertica","Vertica","com.vertica.jdbc.Driver","jdbc:vertica://host:5433/database",5433},
    {K::Exasol,"exasol","Exasol","com.exasol.jdbc.EXADriver","jdbc:exa:host:8563",8563},
    {K::Snowflake,"snowflake","Snowflake","net.snowflake.client.jdbc.SnowflakeDriver",
     "jdbc:snowflake://account.snowflakecomputing.com/?warehouse=warehouse",443},
    {K::Redshift,"redshift","Amazon Redshift","com.amazon.redshift.jdbc.Driver",
     "jdbc:redshift://host:5439/database?sslmode=verify-full",5439},
    {K::Kylin,"kylin","Apache Kylin","org.apache.kylin.jdbc.Driver","jdbc:kylin://host:7070/project",7070},
    {K::Kyuubi,"kyuubi","Apache Kyuubi","org.apache.kyuubi.jdbc.KyuubiHiveDriver","jdbc:kyuubi://host:10009/default",10009},
    {K::Impala,"impala","Apache Impala","com.cloudera.impala.jdbc.Driver","jdbc:impala://host:21050/default",21050},
    {K::Dremio,"dremio","Dremio","org.apache.arrow.driver.jdbc.ArrowFlightJdbcDriver",
     "jdbc:arrow-flight-sql://host:32010?useEncryption=true",32010},
    {K::Phoenix,"phoenix","Apache Phoenix","org.apache.phoenix.queryserver.client.Driver",
     "jdbc:phoenix:thin:url=https://host:8765;serialization=PROTOBUF",8765},
    {K::GBase8a,"gbase8a","南大通用 GBase 8a","com.gbase.jdbc.Driver","jdbc:gbase://host:5258/database",5258},
    {K::GBase8s,"gbase8s","南大通用 GBase 8s","com.gbasedbt.jdbc.Driver",
     "jdbc:gbasedbt-sqli://host:9088/database:GBASEDBTSERVER=instance",9088},
    {K::YashanDb,"yashandb","崖山 YashanDB","com.yashandb.jdbc.Driver","jdbc:yasdb://host:1688/",1688},
    {K::SunDb,"sundb","科蓝 SUNDB","csii.sundb.jdbc.SundbDriver","jdbc:sundb://host:22581/database",22581},
    {K::Oscar,"oscar","神通 OSCAR","com.oscar.Driver","jdbc:oscar://host:2003/OSRDB",2003},
    {K::XuguDb,"xugudb","虚谷 XuguDB","com.xugu.cloudjdbc.Driver","jdbc:xugu://host:5138/SYSTEM",5138},
    {K::Inceptor,"inceptor","星环 Inceptor","","",0},
    {K::ArgoDb,"argodb","星环 ArgoDB","","",0},
    {K::Athena,"athena","Amazon Athena","com.amazon.athena.jdbc.AthenaDriver","jdbc:awsathena://AwsRegion=us-east-1;S3OutputLocation=s3://bucket/out/",443},
    {K::Synapse,"synapse","Azure Synapse","com.microsoft.sqlserver.jdbc.SQLServerDriver","jdbc:sqlserver://workspace.sql.azuresynapse.net:1433;database=db;encrypt=true",1433},
    {K::FabricWarehouse,"fabric-warehouse","Microsoft Fabric","com.microsoft.sqlserver.jdbc.SQLServerDriver","jdbc:sqlserver://endpoint.datawarehouse.fabric.microsoft.com:1433;database=db;encrypt=true",1433},
    {K::Druid,"druid","Apache Druid","org.apache.calcite.avatica.remote.Driver","jdbc:avatica:remote:url=http://host:8888/druid/v2/sql/avatica/",8888},
    {K::Pinot,"pinot","Apache Pinot","org.apache.pinot.client.PinotDriver","jdbc:pinot://host:9000?brokers=host:8099",9000},
    {K::SapAse,"sap-ase","SAP Sybase ASE","com.sybase.jdbc4.jdbc.SybDriver","jdbc:sybase:Tds:host:5000/database",5000},
    {K::SapIq,"sap-iq","SAP IQ","com.sybase.jdbc4.jdbc.SybDriver","jdbc:sybase:Tds:host:2638/database",2638},
    {K::TimesTen,"timesten","Oracle TimesTen","com.timesten.jdbc.TimesTenClientDriver","jdbc:timesten:client:dsn=sampledb",53397},
    {K::Netezza,"netezza","IBM Netezza","org.netezza.Driver","jdbc:netezza://host:5480/database",5480},
    {K::MonetDb,"monetdb","MonetDB","org.monetdb.jdbc.MonetDriver","jdbc:monetdb://host:50000/database",50000},
    {K::Firebolt,"firebolt","Firebolt","com.firebolt.FireboltDriver","jdbc:firebolt://api.app.firebolt.io/database",443},
    {K::MaxCompute,"maxcompute","阿里云 MaxCompute","com.aliyun.odps.jdbc.OdpsDriver","jdbc:odps:https://service.cn-hangzhou.maxcompute.aliyun.com/api?project=proj",443},
    {K::DolphinDb,"dolphindb","DolphinDB","com.dolphindb.jdbc.Driver","jdbc:dolphindb://host:8848",8848}
};
}

const QVector<ManualJdbcProfile> &manualJdbcProfiles() { return presets; }

const ManualJdbcProfile *manualJdbcProfile(DatabaseKind kind) {
    const auto entry = std::find_if(presets.cbegin(),presets.cend(),[kind](const auto &preset) {
        return preset.kind == kind;
    });
    return entry == presets.cend() ? nullptr : &*entry;
}

std::optional<sql::compiler::DialectProfile> kyuubiQueryProfile(const QString &jdbcUrl) {
    using sql::compiler::parseDialectProfile;
    const auto url = QStringView(jdbcUrl).trimmed();
    if (url.size() > 4096 ||
        (!url.startsWith(u"jdbc:hive2://", Qt::CaseInsensitive) &&
         !url.startsWith(u"jdbc:kyuubi://", Qt::CaseInsensitive)))
        return {};
    const auto schemeEnd = url.indexOf(u"://") + 3;
    const auto fragment = url.indexOf(u'#', schemeEnd);
    const auto beforeFragment = fragment < 0 ? url.mid(schemeEnd) : url.mid(schemeEnd, fragment - schemeEnd);
    int optStart = -1;
    for (int i = 0; i < int(beforeFragment.size()); ++i) {
        const QChar ch = beforeFragment[i];
        if (ch == u';' || ch == u'?') {
            optStart = i + 1;
            break;
        }
    }
    if (optStart < 0 || optStart >= int(beforeFragment.size()))
        return {};
    static const QRegularExpression engineRe(
        R"((?:^|[;?&])kyuubi\.engine\.type=([^;?&]*))", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression jdbcTypeRe(
        R"((?:^|[;?&])kyuubi\.engine\.jdbc\.type=([^;?&]*))", QRegularExpression::CaseInsensitiveOption);
    const QString options = beforeFragment.mid(optStart).toString();
    QString engine, jdbcType;
    bool foundEngine = false;
    auto matches = engineRe.globalMatch(options);
    while (matches.hasNext()) {
        const auto current = QUrl::fromPercentEncoding(matches.next().captured(1).toUtf8()).trimmed().toUpper();
        if (current.isEmpty() || (foundEngine && engine != current))
            return {};
        foundEngine = true;
        engine = current;
    }
    bool foundJdbc = false;
    auto jdbcMatches = jdbcTypeRe.globalMatch(options);
    while (jdbcMatches.hasNext()) {
        const auto current = QUrl::fromPercentEncoding(jdbcMatches.next().captured(1).toUtf8()).trimmed().toLower();
        if (current.isEmpty() || (foundJdbc && jdbcType != current))
            return {};
        foundJdbc = true;
        jdbcType = current;
    }
    const QString key = kyuubiDialectKeyFromEngine(engine, jdbcType);
    if (key.isEmpty())
        return {};
    return parseDialectProfile(key.toStdString());
}

namespace {
std::optional<sql::compiler::DialectProfile> h2QueryProfile(QStringView url) {
    const auto options = url.indexOf(u';');
    if (!url.startsWith(u"jdbc:h2:") || options < 0) return {};

    // H2 escapes semicolons in option values with a backslash (not URL encoding).
    QString option;
    std::optional<QString> mode;
    for (auto i = options + 1; i <= url.size(); ++i) {
        if (i < url.size() && url[i] != u';') {
            if (url[i] == u'\\' && i + 1 < url.size()) ++i;
            option += url[i];
            continue;
        }
        const auto equals = option.indexOf(u'=');
        if (equals >= 0 && QStringView(option).left(equals).compare(u"MODE", Qt::CaseInsensitive) == 0) {
            const auto value = option.mid(equals + 1);
            if (mode && *mode != value) return {};
            mode = value;
        }
        option.clear();
    }
    using namespace sql::compiler;
    if (mode) {
        if (const auto extension = h2ModeExtension(mode->toStdString()))
            return DialectProfile{Dialect::H2, *extension};
    }
    return {};
}
}

sql::compiler::ServerVersionOptions compilerServerVersions(const ConnectionProfile &profile) {
    auto versions = compilerServerVersions(profile.driver, profile.version, profile.detectedVersion,
                                          profile.serverVersion);
    versions.iotdbTable = profile.iotdbTable;
    if (supportsUserDialectSelection(profile.driver) && !profile.sqlDialectOverride.trimmed().isEmpty()) {
        if (const auto overridden = sql::compiler::parseDialectProfile(profile.sqlDialectOverride.trimmed().toStdString()))
            versions.queryEngine = overridden;
    } else if (profile.driver == K::Kyuubi) {
        versions.queryEngine = kyuubiQueryProfile(profile.jdbcConnectionUrl);
    } else if (profile.driver == K::H2Legacy) {
        versions.queryEngine = h2QueryProfile(QStringView(profile.jdbcConnectionUrl).trimmed());
    } else if (profile.driver == K::GBase8s && gbase8sMySqlMode(profile)) {
        versions.queryEngine = sql::compiler::parseDialectProfile("mysql");
    }
    return versions;
}

QUrl mogDbJdbcAddress(const ConnectionProfile &profile) {
    const auto raw=profile.jdbcConnectionUrl.trimmed();
    const auto url=QUrl::fromEncoded(raw.mid(5).toUtf8(),QUrl::StrictMode);
    if (profile.driver!=K::MogDb || !raw.startsWith("jdbc:") || !url.isValid() ||
        !QStringList{"opengauss","postgresql","mogdb"}.contains(url.scheme()) ||
        url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment() ||
        url.path().size()<2 || url.path().count('/')!=1 ||
        url.port(5432)<1 || url.port(5432)>65535)
        throw std::runtime_error("此操作需要包含单个主机与数据库名的 MogDB JDBC URL。");
    return url;
}

void validateManualJdbc(const ConnectionProfile &profile) {
    const auto url = profile.jdbcConnectionUrl.trimmed();
    const auto decoded = QUrl::fromPercentEncoding(url.toUtf8());
    if (!url.startsWith("jdbc:") || url.size() < 7 || url.size() > 4096 ||
        decoded.contains(QRegularExpression("[\\x00-\\x1f\\x7f]")))
        throw std::runtime_error("请填写 JDBC URL");
    static const QRegularExpression secrets(
        R"((?i)(?:[?;&,:({\[]\s*(?:user(?:name)?|uid|pwd|password|passwd|(?:access|oauth|auth|refresh)[_-]?token|token|api[_-]?key|secret|client[_-]?secret|private[_-]?key)\s*=)|(?://[^/?#;]*@))");
    if (secrets.match(decoded).hasMatch())
        throw std::runtime_error("请在独立的凭据字段填写账号、密码或令牌");
    static const QRegularExpression qualifiedClass(R"(^[A-Za-z_$][A-Za-z0-9_$]*(?:\.[A-Za-z_$][A-Za-z0-9_$]*)+$)");
    if (!qualifiedClass.match(profile.jdbcDriverClass).hasMatch() || profile.jdbcDriverClass.size() > 256)
        throw std::runtime_error("请填写 JDBC 驱动类的完整名称");
    if (profile.http.enabled || profile.ssh.enabled || profile.tls || profile.readOnly)
        throw std::runtime_error("此 JDBC 连接由驱动 URL 和服务端账号控制传输与访问权限");
}

sql::Dialect connectionScriptDialect(const ConnectionProfile &profile) {
    const auto kind = profile.driver;
    if (supportsUserDialectSelection(kind)) {
        if (const auto qe = compilerServerVersions(profile).queryEngine) {
            using D = sql::compiler::Dialect;
            using E = sql::compiler::SqlExtension;
            if (qe->extension == E::ClickHouse) return sql::Dialect::ClickHouse;
            if (qe->extension == E::Hive) return sql::Dialect::SparkSql;
            switch (qe->dialect) {
            case D::MySQL: return sql::Dialect::MySQL;
            case D::PostgreSQL: return sql::Dialect::PostgreSQL;
            case D::Oracle: return sql::Dialect::Oracle;
            case D::SQLServer: return sql::Dialect::SQLServer;
            case D::SparkSql: return sql::Dialect::SparkSql;
            case D::Trino: return sql::Dialect::Trino;
            case D::Impala: return sql::Dialect::Impala;
            case D::Phoenix: return sql::Dialect::Phoenix;
            default: break;
            }
        }
    }
    if (kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy)
        return scriptDialect(kind, compilerServerVersions(profile));
    if (isGenericJdbc(kind)) {
        const auto protocol = profile.jdbcConnectionUrl.trimmed().section(':', 1, 1).toLower();
        if (protocol=="postgresql") return sql::Dialect::PostgreSQL;
        if (protocol=="mysql" || protocol=="mariadb") return sql::Dialect::MySQL;
        if (protocol=="sqlserver" || protocol=="jtds") return sql::Dialect::SQLServer;
        if (protocol=="oracle" || protocol=="db2") return sql::Dialect::Oracle;
        if (protocol=="h2") return sql::Dialect::H2;
        if (protocol=="hsqldb") return sql::Dialect::HsqlDb;
        if (protocol=="derby") return sql::Dialect::PostgreSQL;
        if (protocol=="firebirdsql") return sql::Dialect::Firebird;
    }
    return scriptDialect(kind);
}

QStringList parseJdbcDriverServiceManifest(const QByteArray &serviceFileBytes) {
    static const QRegularExpression qualifiedClassRe(
        QStringLiteral("\\A[A-Za-z_$][A-Za-z0-9_$]*(?:\\.[A-Za-z_$][A-Za-z0-9_$]*)+\\z"));
    QStringList classes;
    QSet<QString> seen;
    const QString text = QString::fromUtf8(serviceFileBytes);
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const int commentIdx = rawLine.indexOf(QLatin1Char('#'));
        const QString entry = (commentIdx >= 0 ? rawLine.left(commentIdx) : rawLine).trimmed();
        if (entry.isEmpty() || seen.contains(entry))
            continue;
        if (!qualifiedClassRe.match(entry).hasMatch())
            continue;
        seen.insert(entry);
        classes.append(entry);
    }
    return classes;
}

}
