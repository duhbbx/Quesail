#include "server_accounts_internal.hpp"
#include "quesail/catalog.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {

using E = AccountEngine;
using A = AccountAction;
using S = AccountScope;
using P = PrincipalKind;

AccountEngine accountEngine(DatabaseKind kind, AccountRealm realm) {
    using K = DatabaseKind;
    switch (kind) {
    case K::Ignite3: return realm==AccountRealm::Database ? E::Ignite3 : E::None;
    case K::Ignite2: return realm==AccountRealm::Database ? E::Ignite2 : E::None;
    case K::Iris: case K::Cache: return realm==AccountRealm::Database ? E::InterSystems : E::None;
    case K::Materialize: return realm==AccountRealm::Database ? E::Materialize : E::None;
    case K::RisingWave: return realm==AccountRealm::Database ? E::RisingWave : E::None;
    case K::PostgreSQL: case K::CustomPostgres: case K::PolarDbPostgres: case K::IvorySql: case K::YugabyteDb: case K::TimescaleDb:
    case K::HighGo: case K::Vastbase: case K::GBase8c: case K::Doltgres: case K::OpenTenBase: case K::Cloudberry: case K::Kingbase: case K::UxDb: case K::OpenGauss: case K::GaussDb: case K::MogDb:
        return E::Postgres;
    case K::CockroachDb: case K::KwDb: return E::Cockroach;
    case K::SQLServer: return realm==AccountRealm::Instance ? E::SqlServerInstance : E::SqlServer;
    case K::Oracle: case K::OceanBaseOracle: case K::Dameng: case K::YashanDb: return E::Oracle;
    case K::MySQL: case K::CustomMySql: case K::MariaDB: case K::OceanBase: case K::TiDB:
    case K::PolarDbMySql: case K::PolarDbX: case K::PolarDbXStandard: case K::GreatSql: case K::Dolt: case K::TdSql: case K::GoldenDb: return E::MySql;
    case K::Doris: case K::SelectDb: return E::Doris;
    case K::StarRocks: return E::StarRocks;
    case K::ClickHouse: return E::ClickHouse;
    case K::H2: case K::H2Legacy: return E::H2;
    case K::HsqlDb: return realm==AccountRealm::Database ? E::HsqlDb : E::None;
    case K::Derby: return realm==AccountRealm::Database ? E::Derby : E::None;
    case K::Db2: return E::Db2;
    case K::Firebird: return E::Firebird;
    case K::Dremio: return realm==AccountRealm::Database ? E::Dremio : E::None;
    case K::PrestoSql: case K::Trino: return realm==AccountRealm::Database ? E::Trino : E::None;
    case K::Redshift: return realm==AccountRealm::Database ? E::Redshift : E::None;
    case K::XuguDb: return realm==AccountRealm::Database ? E::XuguDb : E::None;
    case K::Oscar: return realm==AccountRealm::Database ? E::Oscar : E::None;
    case K::SunDb: return realm==AccountRealm::Database ? E::SunDb : E::None;
    case K::Informix: case K::GBase8s: return realm==AccountRealm::Database ? E::Informix : E::None;
    case K::MongoDb: case K::DocumentDb: return E::Mongo;
    case K::Milvus: return realm==AccountRealm::Database ? E::Milvus : E::None;
    case K::Weaviate: return realm==AccountRealm::Database ? E::Weaviate : E::None;
    case K::Nacos: return realm==AccountRealm::Database ? E::Nacos : E::None;
    case K::Etcd: case K::EtcdV2: return realm==AccountRealm::Database ? E::Etcd : E::None;
    case K::Redis: case K::Valkey: case K::AliyunTair: case K::Dragonfly: case K::Garnet: case K::FalkorDb: case K::Kvrocks: return E::Redis;
    case K::Cassandra: case K::ScyllaDb: return E::Cassandra;
    case K::Snowflake: return E::Snowflake;
    case K::DatabricksSql: return E::Databricks;
    case K::Hive: case K::Inceptor: case K::ArgoDb: return E::Hive;
    case K::Impala: return E::Impala;
    case K::ManticoreSearch: return E::Manticore;
    case K::QuestDb: return E::QuestDb;
    case K::Tdengine: return E::Tdengine;
    case K::IoTDb: return E::IoTDb;
    case K::CnosDb: return E::CnosDb;
    case K::Spanner: case K::SpannerPostgres: return E::Spanner;
    case K::SapHana: return E::Hana;
    case K::Vertica: return E::Vertica;
    case K::Teradata: return E::Teradata;
    case K::Exasol: return E::Exasol;
    case K::GBase8a: return E::GBase8a;
    case K::Databend: return E::Databend;
    case K::Nats: case K::Ssh: return E::None;
    case K::SQLite: case K::DuckDb: return E::File;
    default: return E::None;
    }
}

QString accountEngineDescription(E engine) {
    switch (engine) {
    case E::Cockroach:
        return "用户和角色在实例级定义。账号名统一为小写。对象权限使用当前数据库。";
    case E::Postgres:
        return "登录用户和组角色在实例级定义。对象权限显示当前数据库中的直接授权。";
    case E::SqlServer:
        return "管理当前数据库的用户和角色。关联现有登录时，请填写实例登录名。";
    case E::SqlServerInstance:
        return "管理 SQL Server 实例的登录、服务器角色和实例级权限。新建登录使用 SQL Server 身份验证。";
    case E::Oracle:
        return "管理当前服务或容器中的用户和角色。新用户连接数据库需要 CREATE SESSION。";
    case E::Derby: return "在当前 Derby 数据库管理角色和对象授权。用户操作需要已启用的本地 NATIVE 认证。";
    case E::Milvus: return "管理 Milvus 用户、角色和集合权限。账号由当前实例管理，修改密码需要验证原密码。";
    case E::Weaviate: return "管理 Weaviate 数据库用户和角色。创建用户或轮换密钥后，服务器仅返回一次新密钥。";
    case E::Nacos: return "管理默认鉴权插件的本地用户、角色和资源权限。新角色需要至少绑定一个用户。";
    case E::Ignite3: return "通过集群管理端点浏览 Basic 认证账号，支持新建用户、修改密码和删除用户。";
    case E::Ignite2: return "浏览当前节点活跃客户端的账号，也可按准确名称管理已知用户。需要启用 Ignite 认证。";
    case E::InterSystems: return "管理实例用户、角色与成员关系，以及当前命名空间的表和例程权限。";
    case E::Materialize: return "管理 Materialize SQL 角色、成员关系及数据库、Schema 和表授权。登录角色需要自托管服务。";
    case E::RisingWave: return "管理 RisingWave 用户、登录密码及数据库、Schema 和表的直接权限。";
    case E::Etcd: return "管理 etcd 用户、角色，以及单个键或键前缀的读写权限。";
    case E::HsqlDb: return "管理 HyperSQL 当前数据库的用户、角色、成员和表权限。";
    case E::Dremio: return "管理 Dremio Enterprise 用户、角色和表授权。外部账号的登录密码由身份提供方管理。";
    case E::Trino: return "管理当前 Catalog 的角色和表授权。用户身份由外部认证服务管理。";
    case E::Redshift: return "管理 Redshift 集群用户、角色及当前数据库的直接授权。";
    case E::XuguDb: return "管理当前虚谷数据库的用户、角色、角色成员和对象授权。";
    case E::Oscar:
        return "管理神通用户、角色、成员与表授权。";
    case E::SunDb:
        return "管理 SUNDB 用户、登录状态及数据库和表权限。新用户需单独获得 CREATE SESSION。";
    case E::Informix:
        return "在当前数据库授予现有认证用户访问权限，管理数据库角色、成员与表授权。用户密码由外部认证系统管理。";
    case E::Firebird:
        return "用户由 Firebird 安全数据库管理。密码和启用状态按认证插件修改。角色及对象权限作用于当前数据库。";
    case E::Db2:
        return "Db2 用户由操作系统或目录服务管理。这里管理数据库角色及其授权。";
    case E::Cassandra:
        return "CQL 使用角色管理登录和继承权限。表单支持配置登录、密码、所属角色及键空间和表权限。";
    case E::Impala:
        return "通过 Ranger 管理 Impala 角色、用户和角色的授权，以及外部组的角色成员资格。";
    case E::Databend: return "管理当前 Databend 租户的 SQL 用户、角色及对象授权。";
    case E::Exasol: return "管理 Exasol 用户、角色、成员关系、系统权限和对象授权。新建账号可单独授予 CREATE SESSION。";
    case E::GBase8a: return "管理 GBase 8a 用户、用户组、所含成员及直接数据库和表权限。";
    case E::QuestDb: return "通过 QuestDB Enterprise 管理用户、用户组和表权限。";
    case E::CnosDb: return "管理 CnosDB 用户、当前租户的成员和数据库授权。";
    case E::IoTDb: return "管理 IoTDB 用户、角色和数据权限。";
    case E::Tdengine: return "管理 TDengine 用户和对象授权。角色及成员关系需要 Enterprise。";
    case E::Teradata: return "管理 Teradata 用户、角色、成员关系及数据库和表授权。";
    case E::Vertica: return "管理当前 Vertica 数据库的用户、角色、成员关系及对象授权。";
    case E::Hana:
        return "管理 SAP HANA 用户、数据库角色及对象授权。";
    case E::Spanner:
        return "管理当前 Spanner 数据库内的角色、成员关系及对象权限。云账号由 IAM 管理。";
    case E::Manticore:
        return "在启用认证的 Manticore 服务上管理用户及服务器和搜索表权限。";
    case E::Hive:
        return "管理 Hive 角色、成员及表授权。用户身份由 HiveServer2 的认证系统管理。";
    case E::Databricks:
        return "管理 Unity Catalog 授权和工作区本地组。账号身份由 Databricks 账号或身份提供方管理。";
    case E::Snowflake:
        return "用户和账号角色在实例级管理。数据库、Schema 和表权限授予账号角色。";
    case E::Mongo:
        return "当前数据库定义用户和角色。用户通过所属角色获得权限，自定义角色可直接授权。";
    case E::Redis:
        return "Redis 使用服务器级 ACL。规则在当前实例生效，重启后的持久化由服务器配置决定。";
    case E::None:
        return "当前连接没有可用的用户和权限适配器。";
    case E::File:
        return "此文件数据库没有服务端用户、角色或 GRANT。请通过文件和目录的访问权限控制读写。";
    default:
        return "选择用户或角色，查看直接授权并预览要提交的变更。";
    }
}

QString principalLabel(const ServerPrincipal &principal) {
    return principal.host.isEmpty() ? principal.name
                                    : principal.name + "@" + principal.host;
}

QString accountScopeLabel(E engine, S scope) {
    switch (scope) {
    case S::Membership: return engine==E::Impala ? "外部组成员资格" : "所属角色";
    case S::Server: return engine == E::Cassandra ? "全部键空间" : engine == E::Oracle ? "系统权限" : engine == E::SqlServerInstance ? "实例权限" : "全局";
    case S::Database: return engine==E::Databricks ? "Catalog" : "数据库";
    case S::Schema: return engine==E::Teradata || engine==E::GBase8a || engine==E::Tdengine || engine==E::IoTDb || engine==E::CnosDb || engine==E::Milvus ? "数据库" : engine == E::Cassandra ? "键空间" : engine == E::Doris || engine == E::StarRocks ? "数据库" : "架构";
    case S::Relation: return engine == E::Mongo || engine == E::Milvus || engine == E::Weaviate ? "集合" : engine==E::Spanner ? "表" : "表 / 视图";
    case S::Sequence: return "序列";
    case S::Routine: return engine == E::Firebird ? "存储过程" : "例程";
    case S::Function: return "函数";
    case S::Package: return "程序包";
    case S::RedisCommand: return "命令 / 命令类别";
    case S::RedisKeys: return "键模式";
    case S::RedisChannels: return "频道模式";
    case S::EtcdKey: return "单个键";
    case S::EtcdPrefix: return "键前缀";
    case S::NacosResource: return "Nacos 资源";
    }
    return {};
}

bool accountActionAvailable(E engine, A action, const ServerPrincipal &principal, DatabaseKind driver) {
    if (driver == DatabaseKind::GoldenDb && principal.kind == P::Role) return false;
    if (driver == DatabaseKind::TdSql && (principal.kind == P::Role || action == A::Rename ||
        action == A::Enable || action == A::Disable))
        return false;
    if (driver == DatabaseKind::Dolt && (action == A::Rename || action == A::Password ||
        action == A::Enable || action == A::Disable))
        return false;
    if (engine == E::None || engine == E::File)
        return false;
    if (engine==E::Ignite3) return principal.kind==P::User && !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Password);
    if (engine==E::Ignite2) return principal.kind==P::User &&
        (action==A::Create || action==A::Password || (action==A::Drop && principal.name!="ignite"));
    if (engine==E::InterSystems) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (principal.kind==P::User && action==A::Password));
    if (engine==E::Materialize) return !principal.fixed &&
        (action==A::Drop || action==A::Grant || action==A::Revoke || action==A::Create ||
         (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::RisingWave) return principal.kind==P::User && !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Rename || action==A::Password || action==A::Grant || action==A::Revoke);
    if (engine==E::Milvus)
        return (principal.kind==P::User && action==A::Password) || (!principal.fixed &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke));
    if (engine==E::Weaviate)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Nacos)
        return (principal.kind==P::User && action==A::Password) || (!principal.fixed &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke));
    if (engine==E::Etcd)
        return (principal.kind==P::User && action==A::Password) || (!principal.fixed &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke));
    if (engine==E::Dremio) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (action==A::Password && principal.kind==P::User && principal.status=="LOCAL"));
    if (engine==E::Trino) return !principal.fixed && principal.kind==P::Role &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke);
    if (engine==E::Redshift) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (principal.kind==P::User && action==A::Password));
    if (engine==E::XuguDb) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
         (principal.kind==P::User && (action==A::Password || action==A::Rename ||
             action==A::Enable || action==A::Disable)));
    if (engine==E::Oscar) return !principal.fixed &&
        (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && action==A::Password));
    if (engine==E::SunDb) return !principal.fixed && principal.kind==P::User &&
        action!=A::Rename && action!=A::Deny;
    if (engine==E::Informix)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke);
    if (engine==E::CnosDb)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && action==A::Password));
    if (engine==E::IoTDb)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && action==A::Password));
    if (engine==E::Tdengine)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::QuestDb)
        return action==A::Create || (!principal.fixed && (action==A::Drop || action==A::Grant ||
            action==A::Revoke || (principal.kind==P::User && action==A::Password)));
    if (engine==E::GBase8a)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Rename || action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Exasol || engine==E::Teradata)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (engine==E::Exasol && action==A::Rename) || (principal.kind==P::User && action==A::Password));
    if (engine==E::Vertica)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Rename ||
            action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Hana || engine==E::Databend)
        return !principal.fixed && (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke ||
            (principal.kind==P::User && (action==A::Password || action==A::Enable || action==A::Disable)));
    if (engine==E::Spanner)
        return !principal.fixed && principal.kind==P::Role &&
            (action==A::Create || action==A::Drop || action==A::Grant || action==A::Revoke);
    if (engine==E::Manticore)
        return !principal.fixed && principal.kind==P::User && (action==A::Create || action==A::Drop ||
            action==A::Password || action==A::Grant || action==A::Revoke || action==A::Deny);
    if (engine==E::Databricks || engine==E::Hive || engine==E::Impala)
        return !principal.fixed && (action==A::Grant || action==A::Revoke ||
            (principal.kind==P::Role && (action==A::Create || action==A::Drop)));
    if (action == A::Grant || action == A::Revoke || action == A::Deny)
        return !principal.fixed && (action != A::Deny || engine == E::SqlServer || engine == E::SqlServerInstance);
    if (principal.fixed)
        return false;
    const bool user = principal.kind == P::User;
    switch (action) {
    case A::Create: return !(user && engine == E::Db2) && !(!user && engine == E::Redis);
    case A::Drop: return !(user && engine == E::Db2);
    case A::Rename:
        return engine == E::Postgres || engine == E::SqlServer || engine == E::SqlServerInstance ||
               engine == E::ClickHouse || engine==E::Snowflake || (user && (engine == E::H2 || engine == E::MySql));
    case A::Password:
        return (user || engine == E::Cassandra) && engine != E::Db2 &&
               (engine != E::SqlServer || principal.status == "DATABASE") &&
               (engine != E::SqlServerInstance || principal.status.startsWith("SQL_LOGIN"));
    case A::Enable: case A::Disable:
        return (engine == E::Postgres || engine == E::Cockroach || engine == E::Cassandra) ||
               (user && (engine == E::Oracle || engine == E::Redis || engine == E::SqlServerInstance || engine==E::Snowflake ||
                         (engine == E::Firebird && principal.host.compare("Legacy_UserManager", Qt::CaseInsensitive) != 0)));
    default: return false;
    }
}

QVector<S> accountScopes(E engine, P kind) {
    switch (engine) {
    case E::Ignite3: case E::Ignite2: return {};
    case E::Postgres: return {S::Membership, S::Database, S::Schema, S::Relation, S::Sequence};
    case E::Cockroach: return {S::Membership, S::Database, S::Schema, S::Relation, S::Sequence};
    case E::SqlServer: return {S::Membership, S::Database, S::Schema, S::Relation, S::Routine};
    case E::SqlServerInstance: return {S::Membership,S::Server};
    case E::Oracle: return {S::Membership, S::Server, S::Relation, S::Sequence, S::Routine};
    case E::Dremio: return {S::Membership,S::Relation};
    case E::Milvus: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::Relation,S::Schema,S::Server};
    case E::Weaviate: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::Relation};
    case E::Nacos: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::NacosResource};
    case E::Etcd: return kind==P::User ? QVector<S>{S::Membership} : QVector<S>{S::EtcdKey,S::EtcdPrefix};
    case E::Trino: case E::Redshift: return {S::Membership,S::Schema,S::Relation};
    case E::XuguDb: return {S::Membership,S::Relation};
    case E::Oscar: return kind==P::User ? QVector<S>{S::Membership,S::Relation} : QVector<S>{S::Relation};
    case E::SunDb: return kind==P::User ? QVector<S>{S::Server,S::Relation} : QVector<S>{};
    case E::MySql: return {S::Membership, S::Server, S::Schema, S::Relation};
    case E::CnosDb: return kind==P::User ? QVector<S>{S::Membership}:QVector<S>{S::Schema};
    case E::IoTDb: return kind==P::User ? QVector<S>{S::Membership,S::Schema,S::Relation} : QVector<S>{S::Schema,S::Relation};
    case E::Tdengine: return {S::Membership,S::Schema,S::Relation};
    case E::QuestDb: return kind==P::User ? QVector<S>{S::Membership,S::Server,S::Relation} :
        QVector<S>{S::Server,S::Relation};
    case E::GBase8a: return kind==P::User ? QVector<S>{S::Membership,S::Server,S::Schema,S::Relation} :
        QVector<S>{S::Server,S::Schema,S::Relation};
    case E::Doris:
        return kind == P::User ? QVector<S>{S::Membership, S::Schema, S::Relation} : QVector<S>{S::Schema,S::Relation};
    case E::StarRocks: return {S::Membership, S::Schema, S::Relation};
    case E::ClickHouse: return {S::Membership, S::Server, S::Schema, S::Relation};
    case E::H2: return {S::Membership, S::Schema, S::Relation};
    case E::HsqlDb: case E::Derby: return {S::Membership,S::Relation};
    case E::Db2: return {S::Membership, S::Database, S::Schema, S::Relation};
    case E::Informix: return kind==P::User ? QVector<S>{S::Membership,S::Database,S::Relation} :
        QVector<S>{S::Membership,S::Relation};
    case E::Cassandra: return {S::Membership, S::Server, S::Schema, S::Relation};
    case E::Firebird:
        return kind == P::Role ? QVector<S>{S::Relation, S::Sequence, S::Routine, S::Function, S::Package}
                               : QVector<S>{S::Membership, S::Relation, S::Sequence, S::Routine, S::Function, S::Package};
    case E::Mongo:
        return kind == P::Role ? QVector<S>{S::Membership, S::Database, S::Relation}
                               : QVector<S>{S::Membership};
    case E::Databricks: return {S::Membership,S::Database,S::Schema,S::Relation};
    case E::Hive: return {S::Membership,S::Relation};
    case E::Databend: return kind==P::Role ? QVector<S>{S::Membership,S::Server,S::Schema,S::Relation} : QVector<S>{S::Membership};
    case E::Teradata: return {S::Membership,S::Schema,S::Relation};
    case E::Exasol: return {S::Membership,S::Server,S::Schema,S::Relation,S::Routine};
    case E::Vertica: return {S::Membership,S::Schema,S::Relation,S::Sequence};
    case E::Hana: return {S::Membership,S::Server,S::Schema,S::Relation,S::Sequence,S::Routine};
    case E::Spanner: return kind==P::Role ? QVector<S>{S::Membership,S::Schema,S::Relation,S::Sequence} : QVector<S>{};
    case E::InterSystems: return {S::Membership,S::Relation,S::Routine};
    case E::Materialize: return {S::Membership,S::Database,S::Schema,S::Relation};
    case E::RisingWave: return kind==P::User ? QVector<S>{S::Database,S::Schema,S::Relation} : QVector<S>{};
    case E::Manticore: return kind==P::User ? QVector<S>{S::Server,S::Relation} : QVector<S>{};
    case E::Impala:
        return kind==P::Role ? QVector<S>{S::Membership,S::Server,S::Database,S::Relation} :
            QVector<S>{S::Server,S::Database,S::Relation};
    case E::Snowflake:
        return kind==P::Role ? QVector<S>{S::Membership,S::Database,S::Schema,S::Relation,S::Sequence}
                             : QVector<S>{S::Membership};
    case E::Redis: return {S::RedisCommand, S::RedisKeys, S::RedisChannels};
    default: return {};
    }
}

QStringList accountPrivileges(E engine, S scope) {
    if (engine==E::InterSystems) {
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","%ALTER"};
        return scope==S::Routine?QStringList{"EXECUTE"}:QStringList{};
    }
    if (engine==E::Materialize) {
        if (scope==S::Database || scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE"};
        return {};
    }
    if (engine==E::RisingWave) {
        if (scope==S::Database) return {"CONNECT","CREATE"};
        if (scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE"};
        return {};
    }
    if (engine==E::Nacos) return scope==S::NacosResource ? QStringList{"r","w","rw"} : QStringList{};
    if (engine==E::Etcd) return scope==S::Membership ? QStringList{} : QStringList{"READ","WRITE","READWRITE"};
    if (engine==E::Weaviate && scope==S::Relation)
        return {"read_data","create_data","update_data","delete_data","read_collections","update_collections",
            "delete_collections","read_tenants","create_tenants","update_tenants","delete_tenants"};
    if (engine==E::Milvus) {
        if (scope==S::Relation) return {"Query","Search","Insert","Upsert","Delete","DescribeCollection","Load","Release",
            "GetStatistics","IndexDetail","CreateIndex","DropIndex","ShowPartitions","CreatePartition","DropPartition"};
        if (scope==S::Schema) return {"ShowCollections","DescribeDatabase","AlterDatabase","CreateCollection","DropCollection"};
        if (scope==S::Server) return {"ListDatabases","CreateDatabase","DropDatabase","SelectOwnership","ManageOwnership",
            "CreateOwnership","DropOwnership","SelectUser","UpdateUser"};
        return {};
    }
    if (engine==E::Dremio && scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","ALTER","TRUNCATE","DROP"};
    if (engine==E::Derby && scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","TRIGGER"};
    if (engine==E::Trino && (scope==S::Schema || scope==S::Relation))
        return {"SELECT","INSERT","UPDATE","DELETE"};
    if (scope == S::Membership)
        return {};
    if (engine==E::Informix) {
        if (scope==S::Database) return {"CONNECT","RESOURCE","DBA"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","INDEX","ALTER","REFERENCES"};
        return {};
    }
    if (engine==E::CnosDb && scope==S::Schema) return {"READ","WRITE","ALL"};
    if (engine==E::IoTDb && (scope==S::Schema || scope==S::Relation)) return {"READ_DATA","WRITE_DATA"};
    if (engine==E::Tdengine) {
        if (scope==S::Schema) return {"READ","WRITE","ALL"};
        if (scope==S::Relation) return {"READ","WRITE","ALTER","ALL"};
        return {};
    }
    if (engine==E::QuestDb) {
        if (scope==S::Server) return {"PGWIRE","HTTP","LIST USERS","USER DETAILS","CREATE TABLE","CREATE VIEW","CREATE MATERIALIZED VIEW"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","TRUNCATE TABLE","DROP TABLE","ADD COLUMN","DROP COLUMN","VACUUM TABLE"};
        return {};
    }
    if (engine==E::GBase8a) {
        if (scope==S::Server) return {"SELECT","INSERT","UPDATE","DELETE","CREATE USER","PROCESS","EVENT"};
        if (scope==S::Schema) return {"SELECT","INSERT","UPDATE","DELETE","CREATE","ALTER","DROP","CREATE VIEW","SHOW VIEW","EVENT"};
        return {"SELECT","INSERT","UPDATE","DELETE","ALTER","INDEX","DROP","SHOW VIEW"};
    }
    if (engine==E::Hive) return {"SELECT","INSERT","UPDATE","DELETE","ALL"};
    if (engine==E::Databend) {
        if (scope==S::Server) return {"CREATE USER","CREATE ROLE","CREATE DATABASE","SELECT"};
        if (scope==S::Schema) return {"SELECT","INSERT","CREATE","ALTER","DROP"};
        return {"SELECT","INSERT"};
    }
    if (engine==E::Exasol) {
        if (scope==S::Server) return {"CREATE SESSION","CREATE SCHEMA","USE ANY SCHEMA","CREATE TABLE","CREATE VIEW","CREATE FUNCTION"};
        if (scope==S::Schema) return {"USAGE","SELECT","INSERT","UPDATE","DELETE","ALTER","EXECUTE"};
        if (scope==S::Routine) return {"EXECUTE"};
        return {"SELECT","INSERT","UPDATE","DELETE","ALTER","REFERENCES"};
    }
    if (engine==E::Teradata) {
        if (scope==S::Schema) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","CREATE TABLE","DROP TABLE","CREATE VIEW","DROP VIEW","EXECUTE PROCEDURE","EXECUTE FUNCTION"};
        return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
    }
    if (engine==E::Vertica) {
        if (scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Sequence) return {"SELECT","ALTER","DROP"};
        return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","DROP","TRUNCATE"};
    }
    if (engine==E::Hana) {
        if (scope==S::Server) return {"CATALOG READ","CREATE SCHEMA","USER ADMIN","ROLE ADMIN"};
        if (scope==S::Schema) return {"SELECT","INSERT","UPDATE","DELETE","CREATE ANY","ALTER","DROP","EXECUTE"};
        if (scope==S::Routine) return {"EXECUTE"};
        if (scope==S::Sequence) return {"SELECT","ALTER","DROP"};
        return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","DROP"};
    }
    if (engine==E::Spanner) {
        if (scope==S::Schema) return {"USAGE"};
        if (scope==S::Sequence) return {"SELECT","UPDATE"};
        return {"SELECT","INSERT","UPDATE","DELETE"};
    }
    if (engine==E::Manticore) return scope==S::Server ? QStringList{"read","write","schema","admin","backup","replication"} :
        scope==S::Relation ? QStringList{"read","write","schema"} : QStringList{};
    if (engine==E::Impala) return scope==S::Relation ? QStringList{"SELECT","INSERT","REFRESH","ALTER","DROP","ALL"} :
        QStringList{"SELECT","INSERT","REFRESH","CREATE","ALTER","DROP","ALL"};
    if (engine==E::Databricks) {
        if (scope==S::Database) return {"USE CATALOG","CREATE SCHEMA","BROWSE","MANAGE"};
        if (scope==S::Schema) return {"USE SCHEMA","CREATE TABLE","CREATE FUNCTION","MANAGE"};
        return {"SELECT","MODIFY","REFERENCES","MANAGE"};
    }
    if (engine==E::Snowflake) {
        if (scope==S::Database) return {"USAGE","CREATE SCHEMA","MONITOR"};
        if (scope==S::Schema) return {"USAGE","CREATE TABLE","CREATE VIEW","CREATE SEQUENCE","MONITOR"};
        if (scope==S::Sequence) return {"USAGE"};
        return {"SELECT","INSERT","UPDATE","DELETE","TRUNCATE","REFERENCES"};
    }
    if (engine == E::Mongo)
        return {"find", "insert", "update", "remove", "createIndex", "dropIndex",
                "listIndexes", "listCollections"};
    if (engine == E::Redis)
        return {};
    if (engine == E::Cassandra) {
        QStringList permissions{"SELECT", "MODIFY", "ALTER", "DROP", "AUTHORIZE"};
        if (scope != S::Relation)
            permissions << "CREATE";
        return permissions;
    }
    if (engine == E::SqlServerInstance && scope == S::Server)
        return {"CONNECT SQL","VIEW ANY DATABASE","VIEW SERVER STATE","VIEW ANY DEFINITION",
                "ALTER ANY LOGIN","ALTER ANY SERVER ROLE","CREATE ANY DATABASE","CONTROL SERVER"};
    if (engine==E::Redshift) {
        if (scope==S::Schema) return {"USAGE","CREATE"};
        if (scope==S::Relation) return {"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
        return {};
    }
    if (engine==E::Oscar || engine==E::XuguDb) return scope==S::Membership ? QStringList{} :
        QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES"};
    if (engine==E::SunDb) return scope==S::Server ?
        QStringList{"CREATE SESSION","CREATE SCHEMA","CREATE USER","ALTER USER","DROP USER"} :
        QStringList{"SELECT","INSERT","UPDATE","DELETE","REFERENCES","ALTER","INDEX","LOCK"};
    if (engine == E::Oracle && scope == S::Server)
        return {"CREATE SESSION", "CREATE TABLE", "CREATE VIEW", "CREATE SEQUENCE",
                "CREATE PROCEDURE", "CREATE TRIGGER", "CREATE SYNONYM"};
    if (scope == S::Routine || (engine==E::Firebird && (scope==S::Function || scope==S::Package)))
        return {"EXECUTE"};
    if (scope == S::Sequence && engine == E::Firebird)
        return {"USAGE"};
    if (scope == S::Sequence)
        return engine == E::Oracle ? QStringList{"SELECT", "ALTER"} :
               QStringList{"USAGE", "SELECT", "UPDATE"};
    if (scope == S::Database) {
        if (engine == E::SqlServer)
            return {"CONNECT", "CREATE TABLE", "CREATE VIEW", "CREATE PROCEDURE",
                    "SELECT", "INSERT", "UPDATE", "DELETE", "EXECUTE", "VIEW DEFINITION"};
        if (engine == E::Db2)
            return {"CONNECT", "CREATETAB", "BINDADD", "IMPLICIT_SCHEMA"};
        return {"CONNECT", "CREATE", "TEMPORARY"};
    }
    if (scope == S::Schema) {
        if (engine == E::SqlServer)
            return {"SELECT", "INSERT", "UPDATE", "DELETE", "EXECUTE", "ALTER", "REFERENCES", "VIEW DEFINITION"};
        if (engine == E::Db2)
            return {"CREATEIN", "ALTERIN", "DROPIN"};
        if (engine == E::Postgres || engine == E::Cockroach)
            return {"USAGE", "CREATE"};
    }
    if (engine == E::Doris)
        return {"SELECT_PRIV", "LOAD_PRIV", "ALTER_PRIV", "DROP_PRIV"};
    if (engine == E::StarRocks)
        return {"SELECT", "INSERT", "UPDATE", "DELETE", "ALTER", "DROP"};
    if (engine == E::ClickHouse)
        return {"SELECT", "INSERT", "ALTER", "TRUNCATE", "DROP TABLE", "SHOW TABLES"};
    QStringList privileges{"SELECT", "INSERT", "UPDATE", "DELETE"};
    if (engine != E::H2)
        privileges << "REFERENCES";
    if (engine == E::MySql)
        privileges << "CREATE" << "DROP" << "INDEX" << "ALTER" << "SHOW VIEW";
    if (engine == E::Postgres)
        privileges << "TRUNCATE" << "TRIGGER";
    if (engine == E::Oracle)
        privileges << "ALTER" << "INDEX";
    if (engine == E::SqlServer)
        privileges << "ALTER" << "VIEW DEFINITION";
    return privileges;
}

bool accountDelegationAvailable(E engine, S scope) {
    if (engine==E::InterSystems) return scope==S::Membership || scope==S::Relation || scope==S::Routine;
    if (engine==E::Materialize) return false;
    if (engine==E::Milvus || engine==E::Weaviate || engine==E::Etcd || engine==E::Nacos) return false;
    if (engine==E::Trino) return scope==S::Membership || scope==S::Schema || scope==S::Relation;
    if (engine==E::Oscar || engine==E::XuguDb || engine==E::Redshift || engine==E::Dremio || engine==E::HsqlDb || engine==E::Derby) return false;
    if (engine==E::Informix) return scope==S::Membership || scope==S::Relation;
    if (engine==E::Manticore || engine==E::Spanner || engine==E::Databend) return false;
    if (engine==E::Databricks) return false;
    if (engine==E::Tdengine || engine==E::IoTDb || engine==E::CnosDb) return false;
    if (engine==E::QuestDb) return scope==S::Server || scope==S::Relation;
    if (engine==E::Exasol) return scope==S::Membership || scope==S::Server;
    if (engine==E::Impala) return scope!=S::Membership;
    if (engine==E::Snowflake) return scope!=S::Membership;
    if (engine == E::Mongo || engine == E::Redis || engine == E::H2 ||
        engine == E::Doris || engine == E::Db2 || engine == E::Cassandra)
        return false;
    return scope != S::Membership || (engine != E::SqlServer && engine != E::SqlServerInstance && engine != E::StarRocks);
}

bool accountScopeUsesSchema(E engine, S scope) {
    return scope == S::Schema || (engine==E::Impala && scope==S::Database) ||
        (accountScopeUsesObject(scope) && engine!=E::Mongo && engine!=E::Firebird && engine!=E::Manticore &&
         engine!=E::QuestDb && engine!=E::Weaviate && engine!=E::Etcd && engine!=E::Nacos);
}

bool accountScopeUsesObject(S scope) {
    return scope == S::Relation || scope == S::Sequence || scope == S::Routine || scope==S::Function || scope==S::Package ||
        scope==S::EtcdKey || scope==S::EtcdPrefix || scope==S::NacosResource;
}

namespace accounts {

bool verticaBuiltInPrincipal(const QString& name) {
    static const QStringList builtIn{"public","dbadmin","dbduser","pseudosuperuser","sysmonitor","logreader","logwriter","logadmin"};
    return builtIn.contains(name,Qt::CaseInsensitive);
}

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}
void checkName(const QString &name, int max, bool empty) {
    if ((!empty && name.isEmpty()) || name.size() > max)
        fail("名称为空或超出长度限制。");
    for (auto c : name)
        if (c.category() == QChar::Other_Control)
            fail("名称含控制字符。");
}

QString identifier(const QString &value, DatabaseKind kind) {
    checkName(value);
    if ((accountEngine(kind) == E::Postgres || accountEngine(kind) == E::Cockroach) &&
        value.toUtf8().size() > 63)
        fail("此名称超过 63 个 UTF-8 字节。");
    if (kind == DatabaseKind::YashanDb && value.toUtf8().size() > 64)
        fail("崖山名称不能超过 64 个 UTF-8 字节。");
    if (kind == DatabaseKind::ClickHouse) {
        auto escaped = value;
        escaped.replace("\\", "\\\\");
        escaped.replace("`", "\\`");
        return "`" + escaped + "`";
    }
    return quoteIdentifier(value, kind);
}

QString literal(QString value) {
    value.replace("'", "''");
    return "'" + value + "'";
}

QString backslashLiteral(QString value) {
    value.replace("\\", "\\\\");
    return literal(value);
}

QString pgLiteral(QString value) { return "E" + backslashLiteral(value); }

QString redisArg(const QString &value) { return quoteRedisArgument(value.toUtf8()); }

QString jsonCommand(const QString &verb, const QJsonValue &argument, const QJsonObject &options) {
    const auto encoded = QJsonDocument(QJsonArray{argument}).toJson(QJsonDocument::Compact);
    const auto fields = QJsonDocument(options).toJson(QJsonDocument::Compact);
    auto result = "{\"" + verb + "\":" + QString::fromUtf8(encoded.mid(1, encoded.size() - 2));
    if (!options.isEmpty())
        result += "," + QString::fromUtf8(fields.mid(1, fields.size() - 2));
    return result + "}";
}

QString gbasePrincipal(const ServerPrincipal &p) {
    if (p.kind==P::Role) return identifier(p.name,DatabaseKind::GBase8a);
    const auto host=p.host.isEmpty() ? QString("%") : p.host;
    checkName(host,255);
    return identifier(p.name,DatabaseKind::GBase8a)+"@"+identifier(host,DatabaseKind::GBase8a);
}

QString mysqlPrincipal(const ServerPrincipal &p, E engine) {
    checkName(p.name, 128, p.kind == P::User);
    if (p.kind == P::Role && p.host.isEmpty()) {
        if (engine == E::Doris) {
            if (p.name.contains('\\')) fail("此角色名含反斜杠，请使用原生 SQL。");
            return literal(p.name);
        }
        return quoteIdentifier(p.name, DatabaseKind::MySQL);
    }
    const auto host = p.host.isEmpty() ? QString("%") : p.host;
    checkName(host, 255);
    if (engine == E::StarRocks || engine == E::Doris) {
        // Both engines expose user identities as SQL strings. Avoid dependence
        // on their session backslash-escaping modes when rebuilding them.
        if (p.name.contains('\\') || host.contains('\\'))
            fail("该用户名或主机含反斜杠，请使用服务器原生命令。");
        return literal(p.name) + "@" + literal(host);
    }
    return quoteIdentifier(p.name, DatabaseKind::MySQL) + "@" +
           quoteIdentifier(host, DatabaseKind::MySQL);
}

QueryResult read(Database &db, const QString &source, const Cancellation &cancel, QueryLimits limits) {
    if (cancel->load())
        fail("操作已取消。");
    auto result = db.executeDefinition(source, limits, cancel);
    if (result.cancelled || cancel->load())
        fail("操作已取消。");
    if (!result.error.isEmpty())
        fail(result.error);
    if (result.truncated || result.cellTruncated || result.rows.size() >= 5001)
        fail("目录超过 5000 条或返回值过大，请缩小访问范围。");
    return result;
}

QStringList firstColumn(const QueryResult &result) {
    QStringList names;
    for (const auto &row : result.rows)
        names << row.value(0).toString();
    return names;
}

QJsonObject mongoResponse(Database &db, const QString &command, const Cancellation &cancel) {
    const auto result = read(db, command, cancel, {1, 4 * 1024 * 1024, 1024 * 1024});
    const auto document = QJsonDocument::fromJson(result.rows.value(0).value(0).toString().toUtf8());
    if (!document.isObject())
        fail("MongoDB 返回的信息超出读取上限或格式无效。");
    return document.object();
}

} // namespace accounts

bool isAccountPasswordExpiredError(DatabaseKind kind, const QString &errorMessage) {
    const QString trimmed = errorMessage.trimmed();
    if (trimmed.isEmpty())
        return false;
    Q_UNUSED(kind);
    return trimmed.contains(QStringLiteral("ORA-28001"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("1820"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("18487"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("18488"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("password has expired"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("password of the account has expired"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("reset your password"), Qt::CaseInsensitive) ||
           trimmed.contains(QStringLiteral("must change password"), Qt::CaseInsensitive);
}

QString buildPasswordChangePreviewSql(DatabaseKind kind, const QString &userName,
                                      const QString &host) {
    const QString user = userName.trimmed();
    if (user.isEmpty())
        return {};
    if (isMySqlFamily(kind) || kind == DatabaseKind::TiDB || kind == DatabaseKind::OceanBase ||
        kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks) {
        QString escUser = user;
        QString escHost = host.trimmed().isEmpty() ? QStringLiteral("%") : host.trimmed();
        escUser.replace(QLatin1Char('\''), QStringLiteral("''"));
        escHost.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("ALTER USER '%1'@'%2' IDENTIFIED BY '<new_password>';")
            .arg(escUser, escHost);
    }
    if (kind == DatabaseKind::SQLServer) {
        QString escUser = user;
        escUser.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QStringLiteral("ALTER LOGIN [%1] WITH PASSWORD = N'<new_password>';").arg(escUser);
    }
    const QString quotedUser = quoteIdentifier(user, kind);
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb ||
        kind == DatabaseKind::OceanBaseOracle) {
        return QStringLiteral("ALTER USER %1 IDENTIFIED BY \"<new_password>\";").arg(quotedUser);
    }
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::OpenGauss ||
        kind == DatabaseKind::GaussDb || kind == DatabaseKind::Kingbase ||
        kind == DatabaseKind::Vastbase || kind == DatabaseKind::MogDb) {
        return QStringLiteral("ALTER USER %1 WITH PASSWORD '<new_password>';").arg(quotedUser);
    }
    return QStringLiteral("ALTER USER %1 IDENTIFIED BY '<new_password>';").arg(quotedUser);
}

QVector<MysqlPrivilegeDescriptor> describeAndSortMysqlPrivileges(
    const QStringList &privileges) {
    struct CatalogEntry {
        bool dynamic;
        const char *desc;
    };
    static const QHash<QString, CatalogEntry> kCatalog = {
        {QStringLiteral("ALL PRIVILEGES"), {false, "授予指定作用域内的全部静态权限"}},
        {QStringLiteral("ALTER"), {false, "修改表结构（ALTER TABLE）"}},
        {QStringLiteral("ALTER ROUTINE"), {false, "修改或删除存储过程与函数"}},
        {QStringLiteral("CREATE"), {false, "创建数据库或数据表"}},
        {QStringLiteral("CREATE ROUTINE"), {false, "创建存储过程与函数"}},
        {QStringLiteral("CREATE TEMPORARY TABLES"), {false, "创建临时表"}},
        {QStringLiteral("CREATE USER"), {false, "创建、修改与删除数据库账户"}},
        {QStringLiteral("CREATE VIEW"), {false, "创建或替换视图"}},
        {QStringLiteral("DELETE"), {false, "删除表中的数据行"}},
        {QStringLiteral("DROP"), {false, "删除数据库、表或视图"}},
        {QStringLiteral("EVENT"), {false, "创建、修改或删除事件调度器任务"}},
        {QStringLiteral("EXECUTE"), {false, "调用存储过程与函数"}},
        {QStringLiteral("FILE"), {false, "在服务端读写文件（LOAD DATA / INTO OUTFILE）"}},
        {QStringLiteral("GRANT OPTION"), {false, "将自身权限转授给其他账户"}},
        {QStringLiteral("INDEX"), {false, "创建或删除表索引"}},
        {QStringLiteral("INSERT"), {false, "向表中插入数据行"}},
        {QStringLiteral("LOCK TABLES"), {false, "对拥有 SELECT 权限的表加 LOCK TABLES 锁"}},
        {QStringLiteral("PROCESS"), {false, "查看当前所有连接线程（SHOW PROCESSLIST）"}},
        {QStringLiteral("REFERENCES"), {false, "创建引用目标表的外键约束"}},
        {QStringLiteral("RELOAD"), {false, "执行 FLUSH 与缓存重载操作"}},
        {QStringLiteral("REPLICATION CLIENT"), {false, "查询主从复制状态与 Binlog 位置"}},
        {QStringLiteral("REPLICATION SLAVE"), {false, "从主库拉取 Binlog 复制事件"}},
        {QStringLiteral("SELECT"), {false, "读取表或视图数据"}},
        {QStringLiteral("SHOW DATABASES"), {false, "列出所有可见数据库（SHOW DATABASES）"}},
        {QStringLiteral("SHOW VIEW"), {false, "查看视图定义（SHOW CREATE VIEW）"}},
        {QStringLiteral("SHUTDOWN"), {false, "关闭数据库服务实例"}},
        {QStringLiteral("SUPER"), {false, "传统超级管理员权限（MySQL 8.0+ 建议改用动态权限）"}},
        {QStringLiteral("TRIGGER"), {false, "创建、修改或触发触发器"}},
        {QStringLiteral("UPDATE"), {false, "更新表中的数据行"}},
        {QStringLiteral("USAGE"), {false, "仅允许连接登录，不含任何操作权限"}},
        // MySQL 8.0+ dynamic privileges
        {QStringLiteral("BACKUP_ADMIN"), {true, "MySQL 8.0+ 动态权限：执行在线一致性实例备份与 LOCK INSTANCE FOR BACKUP"}},
        {QStringLiteral("BINLOG_ADMIN"), {true, "MySQL 8.0+ 动态权限：管理二进制日志（PURGE BINARY LOGS 等）"}},
        {QStringLiteral("CLONE_ADMIN"), {true, "MySQL 8.0+ 动态权限：执行服务端远程或本地数据克隆（CLONE）"}},
        {QStringLiteral("CONNECTION_ADMIN"), {true, "MySQL 8.0+ 动态权限：连接管理、KILL 连接及绕过 max_connections"}},
        {QStringLiteral("ENCRYPTION_KEY_ADMIN"), {true, "MySQL 8.0+ 动态权限：轮换 InnoDB/Binlog 主加密密钥"}},
        {QStringLiteral("FLUSH_OPTIMIZER_COSTS"), {true, "MySQL 8.0+ 动态权限：重载优化器成本模型表"}},
        {QStringLiteral("FLUSH_STATUS"), {true, "MySQL 8.0+ 动态权限：执行 FLUSH STATUS"}},
        {QStringLiteral("FLUSH_TABLES"), {true, "MySQL 8.0+ 动态权限：执行 FLUSH TABLES"}},
        {QStringLiteral("FLUSH_USER_RESOURCES"), {true, "MySQL 8.0+ 动态权限：重置用户资源配额计数"}},
        {QStringLiteral("GROUP_REPLICATION_ADMIN"), {true, "MySQL 8.0+ 动态权限：启停并配置组复制"}},
        {QStringLiteral("INNODB_REDO_LOG_ARCHIVE"), {true, "MySQL 8.0+ 动态权限：管理 InnoDB Redo Log 归档"}},
        {QStringLiteral("PERSIST_RO_VARIABLES_ADMIN"), {true, "MySQL 8.0+ 动态权限：持久化只读系统变量（SET PERSIST_ONLY）"}},
        {QStringLiteral("REPLICATION_APPLIER"), {true, "MySQL 8.0+ 动态权限：作为复制通道 PRIVILEGE_CHECKS_USER 执行事件"}},
        {QStringLiteral("REPLICATION_SLAVE_ADMIN"), {true, "MySQL 8.0+ 动态权限：管理从库复制通道（CHANGE REPLICATION SOURCE 等）"}},
        {QStringLiteral("RESOURCE_GROUP_ADMIN"), {true, "MySQL 8.0+ 动态权限：创建/修改/删除资源组"}},
        {QStringLiteral("ROLE_ADMIN"), {true, "MySQL 8.0+ 动态权限：无 WITH ADMIN OPTION 即可授予或回收角色"}},
        {QStringLiteral("SESSION_VARIABLES_ADMIN"), {true, "MySQL 8.0+ 动态权限：修改受限会话级系统变量"}},
        {QStringLiteral("SET_USER_ID"), {true, "MySQL 8.0+ 动态权限：以任意有效 DEFINER 账户创建存储对象"}},
        {QStringLiteral("SHOW_ROUTINE"), {true, "MySQL 8.0+ 动态权限：只读查看所有存储过程与函数定义"}},
        {QStringLiteral("SYSTEM_USER"), {true, "MySQL 8.0+ 动态权限：保护高权限系统账户免受普通账户修改或终止"}},
        {QStringLiteral("SYSTEM_VARIABLES_ADMIN"), {true, "MySQL 8.0+ 动态权限：在线修改全局系统变量（SET GLOBAL/PERSIST）"}},
        {QStringLiteral("XA_RECOVER_ADMIN"), {true, "MySQL 8.0+ 动态权限：恢复或回滚未决分布式 XA 事务"}},
    };

    QSet<QString> seen;
    QStringList normalized;
    normalized.reserve(privileges.size());
    for (const QString &raw : privileges) {
        const QString name = raw.trimmed().toUpper();
        if (name.isEmpty() || seen.contains(name))
            continue;
        seen.insert(name);
        normalized.append(name);
    }

    std::sort(normalized.begin(), normalized.end(), [](const QString &a, const QString &b) {
        return QString::compare(a, b, Qt::CaseInsensitive) < 0;
    });

    QVector<MysqlPrivilegeDescriptor> result;
    result.reserve(normalized.size());
    for (const QString &name : normalized) {
        MysqlPrivilegeDescriptor desc;
        desc.name = name;
        const auto it = kCatalog.constFind(name);
        if (it != kCatalog.cend()) {
            desc.dynamicPrivilege = it->dynamic;
            desc.description = QString::fromUtf8(it->desc);
        } else if (name.endsWith(QLatin1String("_ADMIN")) ||
                   name.endsWith(QLatin1String("_OPERATOR")) ||
                   name.startsWith(QLatin1String("FIREWALL_")) ||
                   name.startsWith(QLatin1String("AUDIT_")) ||
                   name.startsWith(QLatin1String("TELEMETRY_"))) {
            desc.dynamicPrivilege = true;
            desc.description = QStringLiteral("MySQL 8.0+ / 组件动态权限");
        } else {
            desc.dynamicPrivilege = false;
            desc.description = QStringLiteral("数据库对象与系统静态权限");
        }
        result.append(desc);
    }
    return result;
}

namespace {
QString pgIdentRequired(const QString &value, const char *label) {
    if (value.isEmpty() || value.contains(QChar::Null) || value.toUtf8().size() > 63)
        throw std::runtime_error(std::string("PostgreSQL 无效标识符: ") + label);
    return quoteIdentifier(value, DatabaseKind::PostgreSQL);
}

QString pgLiteralRequired(const QString &value, const char *label) {
    if (value.isEmpty() || value.contains(QChar::Null))
        throw std::runtime_error(std::string("PostgreSQL 无效字符串参数: ") + label);
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}
} // namespace

QString buildPgListPoliciesSql(const QString &schema, const QString &table) {
    const QString sLit = pgLiteralRequired(schema.trimmed(), "schema");
    const QString tLit = pgLiteralRequired(table.trimmed(), "table");
    return QStringLiteral(
        "SELECT policyname, permissive, roles, cmd, qual, with_check "
        "FROM pg_catalog.pg_policies "
        "WHERE schemaname = %1 AND tablename = %2 "
        "ORDER BY policyname;")
        .arg(sLit, tLit);
}

QString buildPgToggleRlsSql(const QString &schema,
                              const QString &table,
                              bool enable,
                              bool force) {
    const QString qualified = pgIdentRequired(schema.trimmed(), "schema") +
                              QLatin1Char('.') +
                              pgIdentRequired(table.trimmed(), "table");
    QStringList stmts;
    stmts.append(QStringLiteral("ALTER TABLE %1 %2 ROW LEVEL SECURITY;")
                     .arg(qualified, enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE")));
    if (force) {
        stmts.append(QStringLiteral("ALTER TABLE %1 %2 ROW LEVEL SECURITY;")
                         .arg(qualified, enable ? QStringLiteral("FORCE") : QStringLiteral("NO FORCE")));
    }
    return stmts.join(QLatin1Char('\n'));
}

QString buildPgCreateRlsPolicySql(const QString &schema,
                                  const QString &table,
                                  const PgRlsPolicyEntry &policy) {
    const QString policyIdent = pgIdentRequired(policy.policyName.trimmed(), "policyName");
    const QString qualified = pgIdentRequired(schema.trimmed(), "schema") +
                              QLatin1Char('.') +
                              pgIdentRequired(table.trimmed(), "table");
    const QString cmd = policy.command.trimmed().isEmpty()
                            ? QStringLiteral("ALL")
                            : policy.command.trimmed().toUpper();
    static const QSet<QString> kValidCmds{
        QStringLiteral("ALL"), QStringLiteral("SELECT"),
        QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE")
    };
    if (!kValidCmds.contains(cmd))
        throw std::runtime_error("PostgreSQL RLS 策略命令无效。");

    QStringList roleSql;
    for (const QString &role : policy.roles) {
        const QString r = role.trimmed();
        if (r.isEmpty())
            continue;
        if (r.compare(QLatin1String("PUBLIC"), Qt::CaseInsensitive) == 0)
            roleSql.append(QStringLiteral("PUBLIC"));
        else
            roleSql.append(pgIdentRequired(r, "role"));
    }
    if (roleSql.isEmpty())
        roleSql.append(QStringLiteral("PUBLIC"));

    QString sql = QStringLiteral("CREATE POLICY %1 ON %2 AS %3 FOR %4 TO %5")
                      .arg(policyIdent,
                           qualified,
                           policy.permissive ? QStringLiteral("PERMISSIVE")
                                             : QStringLiteral("RESTRICTIVE"),
                           cmd,
                           roleSql.join(QStringLiteral(", ")));
    const QString usingExpr = policy.usingExpr.trimmed();
    if (!usingExpr.isEmpty()) {
        if (usingExpr.contains(QChar::Null))
            throw std::runtime_error("PostgreSQL USING 表达式包含非法字符。");
        sql += QStringLiteral(" USING (") + usingExpr + QLatin1Char(')');
    }
    const QString checkExpr = policy.withCheckExpr.trimmed();
    if (!checkExpr.isEmpty()) {
        if (checkExpr.contains(QChar::Null))
            throw std::runtime_error("PostgreSQL WITH CHECK 表达式包含非法字符。");
        sql += QStringLiteral(" WITH CHECK (") + checkExpr + QLatin1Char(')');
    }
    sql += QLatin1Char(';');
    return sql;
}

QString buildPgDropRlsPolicySql(const QString &schema,
                                const QString &table,
                                const QString &policyName,
                                bool ifExists) {
    const QString policyIdent = pgIdentRequired(policyName.trimmed(), "policyName");
    const QString qualified = pgIdentRequired(schema.trimmed(), "schema") +
                              QLatin1Char('.') +
                              pgIdentRequired(table.trimmed(), "table");
    return QStringLiteral("DROP POLICY %1%2 ON %3;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString(), policyIdent, qualified);
}

QString escapeMysqlGrantSchemaPattern(const QString &schemaName) {
    QString escaped;
    escaped.reserve(schemaName.size() + 8);
    for (const QChar ch : schemaName) {
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('_') || ch == QLatin1Char('%'))
            escaped.append(QLatin1Char('\\'));
        escaped.append(ch);
    }
    return escaped;
}

QString buildMysqlSchemaGrantSql(const QString &accountLiteral,
                                 const QString &schemaName,
                                 const QStringList &privileges,
                                 bool grantOption,
                                 bool escapeWildcards) {
    const QString trimmedAccount = accountLiteral.trimmed();
    const QString trimmedSchema = schemaName.trimmed();
    if (trimmedAccount.isEmpty() || trimmedAccount.contains(QChar::Null) ||
        trimmedAccount.contains(QLatin1Char(';')))
        throw std::runtime_error("MySQL 授权账号表达式无效。");
    if (trimmedSchema.isEmpty() || trimmedSchema.contains(QChar::Null))
        throw std::runtime_error("MySQL 授权库名不能为空。");

    const QVector<MysqlPrivilegeDescriptor> sorted = describeAndSortMysqlPrivileges(privileges);
    if (sorted.isEmpty())
        throw std::runtime_error("MySQL 授权至少需要指定一项有效权限。");

    static const QRegularExpression kPrivRe(QStringLiteral("^[A-Z0-9_ ]+$"));
    QStringList privNames;
    privNames.reserve(sorted.size());
    for (const MysqlPrivilegeDescriptor &desc : sorted) {
        if (!kPrivRe.match(desc.name).hasMatch())
            throw std::runtime_error("MySQL 授权包含非法权限名称。");
        privNames.append(desc.name);
    }

    QString targetSchema = escapeWildcards ? escapeMysqlGrantSchemaPattern(trimmedSchema) : trimmedSchema;
    targetSchema.replace(QLatin1Char('`'), QStringLiteral("``"));
    QString sql = QStringLiteral("GRANT %1 ON `%2`.* TO %3")
                      .arg(privNames.join(QStringLiteral(", ")), targetSchema, trimmedAccount);
    if (grantOption)
        sql += QStringLiteral(" WITH GRANT OPTION");
    sql += QLatin1Char(';');
    return sql;
}

QString redactPgUserMappingOptions(const QStringList &rawOptions) {
    QStringList redacted;
    redacted.reserve(rawOptions.size());
    for (const QString &entry : rawOptions) {
        const QString trimmed = entry.trimmed();
        if (trimmed.isEmpty())
            continue;
        const int eqPos = trimmed.indexOf(QLatin1Char('='));
        if (eqPos > 0) {
            const QString key = trimmed.left(eqPos).trimmed();
            const QString val = trimmed.mid(eqPos + 1).trimmed();
            const QString lowerKey = key.toLower();
            if (lowerKey.contains(QLatin1String("password")) ||
                lowerKey.contains(QLatin1String("passwd")) ||
                lowerKey.contains(QLatin1String("secret")) ||
                lowerKey.contains(QLatin1String("token")) ||
                lowerKey.contains(QLatin1String("apikey")) ||
                lowerKey.contains(QLatin1String("access_key"))) {
                redacted << QStringLiteral("%1='******'").arg(key);
            } else {
                redacted << QStringLiteral("%1=%2").arg(key, val);
            }
        } else {
            redacted << trimmed;
        }
    }
    return redacted.join(QStringLiteral(", "));
}

QString buildPgTablePrivilegeSql(const QString &schema,
                                 const QString &table,
                                 const QString &granteeRole,
                                 const QStringList &privileges,
                                 bool grant,
                                 bool withGrantOption,
                                 bool cascade) {
    const QString qualified = pgIdentRequired(schema.trimmed(), "schema") +
                              QLatin1Char('.') +
                              pgIdentRequired(table.trimmed(), "table");
    const QString rawGrantee = granteeRole.trimmed();
    if (rawGrantee.isEmpty() || rawGrantee.contains(QChar::Null))
        throw std::runtime_error("PostgreSQL 授权角色不能为空。");
    const QString grantee = (rawGrantee.compare(QLatin1String("PUBLIC"), Qt::CaseInsensitive) == 0)
                                ? QStringLiteral("PUBLIC")
                                : pgIdentRequired(rawGrantee, "granteeRole");

    static const QSet<QString> kValidTablePrivs{
        QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"),
        QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"), QStringLiteral("REFERENCES"),
        QStringLiteral("TRIGGER"), QStringLiteral("MAINTAIN"),
        QStringLiteral("ALL"), QStringLiteral("ALL PRIVILEGES")
    };

    QStringList privs;
    QSet<QString> seen;
    for (const QString &p : privileges) {
        const QString upper = p.trimmed().toUpper();
        if (upper.isEmpty())
            continue;
        if (!kValidTablePrivs.contains(upper))
            throw std::runtime_error("PostgreSQL 表级授权包含无效权限关键字。");
        if (!seen.contains(upper)) {
            seen.insert(upper);
            privs << upper;
        }
    }
    if (privs.isEmpty())
        throw std::runtime_error("PostgreSQL 表级授权至少需要一项权限。");

    if (grant) {
        QString sql = QStringLiteral("GRANT %1 ON TABLE %2 TO %3")
                          .arg(privs.join(QStringLiteral(", ")), qualified, grantee);
        if (withGrantOption)
            sql += QStringLiteral(" WITH GRANT OPTION");
        sql += QLatin1Char(';');
        return sql;
    }

    QString sql = QStringLiteral("REVOKE %1 ON TABLE %2 FROM %3")
                      .arg(privs.join(QStringLiteral(", ")), qualified, grantee);
    if (cascade)
        sql += QStringLiteral(" CASCADE");
    sql += QLatin1Char(';');
    return sql;
}

QString buildMysqlListRolesSql(DatabaseKind kind) {
    if (kind == DatabaseKind::MariaDB) {
        return QStringLiteral(
            "SELECT User AS role_name, Host AS host_name, 'Y' AS is_role "
            "FROM mysql.user WHERE is_role = 'Y' ORDER BY User, Host;");
    }
    return QStringLiteral(
        "SELECT u.User AS role_name, u.Host AS host_name, u.account_locked, "
        "EXISTS(SELECT 1 FROM mysql.role_edges e WHERE e.FROM_USER = u.User AND e.FROM_HOST = u.Host) AS has_members "
        "FROM mysql.user u "
        "WHERE (u.account_locked = 'Y' AND COALESCE(u.authentication_string, '') = '') "
        "OR EXISTS(SELECT 1 FROM mysql.role_edges e WHERE e.FROM_USER = u.User AND e.FROM_HOST = u.Host) "
        "ORDER BY u.User, u.Host;");
}

QString buildMysqlRoleMembershipSql(const QString &roleLiteral,
                                    const QString &granteeLiteral,
                                    bool grant,
                                    bool withAdminOption) {
    const QString role = roleLiteral.trimmed();
    const QString grantee = granteeLiteral.trimmed();
    if (role.isEmpty() || grantee.isEmpty() ||
        role.contains(QChar::Null) || grantee.contains(QChar::Null) ||
        role.contains(QLatin1Char(';')) || grantee.contains(QLatin1Char(';'))) {
        throw std::runtime_error("MySQL 角色或被授权账号格式无效。");
    }
    if (grant) {
        QString sql = QStringLiteral("GRANT %1 TO %2").arg(role, grantee);
        if (withAdminOption)
            sql += QStringLiteral(" WITH ADMIN OPTION");
        sql += QLatin1Char(';');
        return sql;
    }
    return QStringLiteral("REVOKE %1 FROM %2;").arg(role, grantee);
}

QString buildMysqlSetDefaultRoleSql(const QString &granteeLiteral,
                                    const QStringList &roleLiterals,
                                    bool allRoles,
                                    bool none) {
    const QString grantee = granteeLiteral.trimmed();
    if (grantee.isEmpty() || grantee.contains(QChar::Null) || grantee.contains(QLatin1Char(';')))
        throw std::runtime_error("MySQL 目标账号表达式无效。");
    if (none)
        return QStringLiteral("SET DEFAULT ROLE NONE TO %1;").arg(grantee);
    if (allRoles)
        return QStringLiteral("SET DEFAULT ROLE ALL TO %1;").arg(grantee);

    QStringList cleanRoles;
    for (const QString &r : roleLiterals) {
        const QString tr = r.trimmed();
        if (tr.isEmpty())
            continue;
        if (tr.contains(QChar::Null) || tr.contains(QLatin1Char(';')))
            throw std::runtime_error("MySQL 默认角色名包含非法字符。");
        cleanRoles << tr;
    }
    if (cleanRoles.isEmpty())
        throw std::runtime_error("至少需要指定一个默认角色。");
    return QStringLiteral("SET DEFAULT ROLE %1 TO %2;")
        .arg(cleanRoles.join(QStringLiteral(", ")), grantee);
}

QString buildPgDefaultPrivilegesCatalogSql(const QString &schema) {
    QString s = schema.trimmed();
    QString whereClause;
    if (!s.isEmpty() && !s.contains(QChar::Null)) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        whereClause = QStringLiteral("WHERE n.nspname = '%1' ").arg(s);
    }
    return QStringLiteral(
               "SELECT r.rolname AS grantor_role, COALESCE(n.nspname, '<ALL>') AS schema_name, "
               "d.defaclobjtype AS object_type, d.defaclacl::text AS acl_spec "
               "FROM pg_default_acl d "
               "JOIN pg_roles r ON r.oid = d.defaclrole "
               "LEFT JOIN pg_namespace n ON n.oid = d.defaclnamespace "
               "%1"
               "ORDER BY r.rolname, schema_name, d.defaclobjtype;")
        .arg(whereClause);
}

QStringList includePostgresPublicMetaRole(const QStringList &roles) {
    QStringList out;
    out.reserve(roles.size() + 1);
    bool hasPublic = false;
    for (const QString &raw : roles) {
        const QString r = raw.trimmed();
        if (r.isEmpty())
            continue;
        if (r.compare(QLatin1String("PUBLIC"), Qt::CaseInsensitive) == 0) {
            if (!hasPublic) {
                hasPublic = true;
                out.append(QStringLiteral("PUBLIC"));
            }
        } else if (!out.contains(r)) {
            out.append(r);
        }
    }
    if (!hasPublic)
        out.append(QStringLiteral("PUBLIC"));
    return out;
}

QString formatPostgresPolicyRolesDisplay(const QStringList &policyRoles) {
    QStringList cleaned;
    for (const QString &raw : policyRoles) {
        const QString r = raw.trimmed();
        if (!r.isEmpty() && !cleaned.contains(r))
            cleaned.append(r);
    }
    if (cleaned.isEmpty())
        return QStringLiteral("PUBLIC");
    return cleaned.join(QStringLiteral(", "));
}

bool shouldShowPostgresRoleMembersTab(bool isGroupOrLoginRole) {
    Q_UNUSED(isGroupOrLoginRole);
    return true;
}

QString buildOracleTablePrivilegesCatalogSql(const QString &owner,
                                             const QString &tableName,
                                             bool fallbackToUserTabPrivs) {
    QString o = owner.trimmed();
    QString t = tableName.trimmed();
    if (t.isEmpty() || t.contains(QChar::Null) || o.contains(QChar::Null))
        return {};
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    o.replace(QLatin1Char('\''), QStringLiteral("''"));

    if (o.isEmpty() || fallbackToUserTabPrivs) {
        return QStringLiteral(
                   "SELECT GRANTEE, PRIVILEGE, GRANTABLE, GRANTOR "
                   "FROM ALL_TAB_PRIVS "
                   "WHERE TABLE_NAME = '%1'%2 "
                   "ORDER BY GRANTEE, PRIVILEGE")
            .arg(t, o.isEmpty() ? QString() : QStringLiteral(" AND TABLE_SCHEMA = '%1'").arg(o));
    }
    return QStringLiteral(
               "SELECT GRANTEE, PRIVILEGE, GRANTABLE, GRANTOR "
               "FROM DBA_TAB_PRIVS "
               "WHERE OWNER = '%1' AND TABLE_NAME = '%2' "
               "ORDER BY GRANTEE, PRIVILEGE")
        .arg(o, t);
}

QString buildMariaDbCreateRoleSql(const QString &roleName, const QString &adminRole) {
    QString r = roleName.trimmed();
    if (r.isEmpty() || r.contains(QChar::Null) || r.contains(QLatin1Char(';')))
        return {};
    r.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString sql = QStringLiteral("CREATE ROLE IF NOT EXISTS '%1'").arg(r);
    QString adm = adminRole.trimmed();
    if (!adm.isEmpty() && !adm.contains(QChar::Null) && !adm.contains(QLatin1Char(';'))) {
        adm.replace(QLatin1Char('\''), QStringLiteral("''"));
        sql += QStringLiteral(" WITH ADMIN '%1'").arg(adm);
    }
    sql += QLatin1Char(';');
    return sql;
}

bool isForcedPasswordChangeLoginError(DatabaseKind kind, const QString &serverError) {
    const QString err = serverError.trimmed().toLower();
    if (err.isEmpty())
        return false;
    if (kind == DatabaseKind::SapHana && err.contains(QLatin1String("password must be changed")))
        return true;
    return err.contains(QLatin1String("1820")) ||
           err.contains(QLatin1String("must reset your password")) ||
           err.contains(QLatin1String("ora-28001")) ||
           err.contains(QLatin1String("password has expired")) ||
           err.contains(QLatin1String("password must be changed"));
}

QStringList buildOracleRolePrivilegeDiffSql(const QString &grantee,
                                            const QStringList &beforeGrants,
                                            const QStringList &afterGrants) {
    QString g = grantee.trimmed();
    if (g.isEmpty() || g.contains(QChar::Null))
        return {};
    g.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    const QString quotedGrantee = QLatin1Char('"') + g + QLatin1Char('"');

    QSet<QString> beforeSet;
    for (const QString &b : beforeGrants) {
        if (!b.trimmed().isEmpty())
            beforeSet.insert(b.trimmed().toUpper());
    }
    QSet<QString> afterSet;
    for (const QString &a : afterGrants) {
        if (!a.trimmed().isEmpty())
            afterSet.insert(a.trimmed().toUpper());
    }

    QStringList stmts;
    QStringList toRevoke = beforeSet.values();
    std::sort(toRevoke.begin(), toRevoke.end());
    for (const QString &priv : toRevoke) {
        if (!afterSet.contains(priv))
            stmts << QStringLiteral("REVOKE %1 FROM %2;").arg(priv, quotedGrantee);
    }
    QStringList toGrant = afterSet.values();
    std::sort(toGrant.begin(), toGrant.end());
    for (const QString &priv : toGrant) {
        if (!beforeSet.contains(priv))
            stmts << QStringLiteral("GRANT %1 TO %2;").arg(priv, quotedGrantee);
    }
    return stmts;
}

QString buildOracleAlterUserPreviewSql(const OracleUserAlterSpec &spec) {
    QString user = spec.username.trimmed();
    if (user.isEmpty() || user.contains(QChar::Null))
        return {};
    auto qDouble = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    QStringList clauses;
    if (!spec.defaultTablespace.trimmed().isEmpty())
        clauses << QStringLiteral("DEFAULT TABLESPACE %1").arg(qDouble(spec.defaultTablespace));
    if (!spec.temporaryTablespace.trimmed().isEmpty())
        clauses << QStringLiteral("TEMPORARY TABLESPACE %1").arg(qDouble(spec.temporaryTablespace));
    if (!spec.quotaTablespace.trimmed().isEmpty() && !spec.quotaSpec.trimmed().isEmpty()) {
        const QString qSpec = spec.quotaSpec.trimmed().toUpper();
        clauses << QStringLiteral("QUOTA %1 ON %2").arg(qSpec, qDouble(spec.quotaTablespace));
    }
    if (!spec.profile.trimmed().isEmpty())
        clauses << QStringLiteral("PROFILE %1").arg(qDouble(spec.profile));
    if (spec.changeAccountLock)
        clauses << QStringLiteral("ACCOUNT %1").arg(spec.lockAccount ? QStringLiteral("LOCK") : QStringLiteral("UNLOCK"));
    if (spec.expirePassword)
        clauses << QStringLiteral("PASSWORD EXPIRE");
    if (clauses.isEmpty())
        return {};
    return QStringLiteral("ALTER USER %1 %2;").arg(qDouble(user), clauses.join(QLatin1Char(' ')));
}

bool canManageServerConnections(const QString &userRole, bool explicitManageServersPrivilege) {
    if (explicitManageServersPrivilege)
        return true;
    const QString role = userRole.trimmed().toLower();
    return role == QLatin1String("admin") || role == QLatin1String("administrator") ||
           role == QLatin1String("owner");
}

bool canAccessSharedServerSavedCredentials(const QString &ownerUserId,
                                           const QString &currentUserId,
                                           bool isSharedServer) {
    const QString cur = currentUserId.trimmed();
    const QString own = ownerUserId.trimmed();
    if (cur.isEmpty())
        return false;
    if (!isSharedServer)
        return own.isEmpty() || own == cur;
    return !own.isEmpty() && own == cur;
}

} // namespace quesail
