// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "account_surface_spec.hpp"

#include "quesail/i18n.hpp"

#include <QStringList>

namespace quesail {
namespace {

bool isPgRlsCapable(DatabaseKind driver, AccountEngine engine) {
    if (engine == AccountEngine::Postgres)
        return true;
    return driver == DatabaseKind::PostgreSQL ||
           driver == DatabaseKind::TimescaleDb ||
           driver == DatabaseKind::CockroachDb ||
           driver == DatabaseKind::YugabyteDb ||
           driver == DatabaseKind::PolarDbPostgres ||
           driver == DatabaseKind::IvorySql ||
           driver == DatabaseKind::HighGo ||
           driver == DatabaseKind::Kingbase ||
           driver == DatabaseKind::OpenGauss ||
           driver == DatabaseKind::MogDb ||
           driver == DatabaseKind::GaussDb ||
           driver == DatabaseKind::Vastbase ||
           driver == DatabaseKind::CustomPostgres;
}

} // namespace

QVector<AccountEngine> allAccountEngines() {
    return QVector<AccountEngine>{
        AccountEngine::None, AccountEngine::File, AccountEngine::Postgres, AccountEngine::Cockroach,
        AccountEngine::SqlServer, AccountEngine::SqlServerInstance, AccountEngine::Oracle,
        AccountEngine::MySql, AccountEngine::Doris, AccountEngine::StarRocks, AccountEngine::ClickHouse,
        AccountEngine::H2, AccountEngine::Db2, AccountEngine::Mongo, AccountEngine::Redis,
        AccountEngine::Firebird, AccountEngine::Cassandra, AccountEngine::Snowflake,
        AccountEngine::Databricks, AccountEngine::Hive, AccountEngine::Impala, AccountEngine::Manticore,
        AccountEngine::Spanner, AccountEngine::Hana, AccountEngine::Databend, AccountEngine::Vertica,
        AccountEngine::Teradata, AccountEngine::Exasol, AccountEngine::GBase8a, AccountEngine::QuestDb,
        AccountEngine::Tdengine, AccountEngine::IoTDb, AccountEngine::CnosDb, AccountEngine::Informix,
        AccountEngine::SunDb, AccountEngine::Oscar, AccountEngine::XuguDb, AccountEngine::Redshift,
        AccountEngine::Trino, AccountEngine::Dremio, AccountEngine::HsqlDb, AccountEngine::Derby,
        AccountEngine::Milvus, AccountEngine::Weaviate, AccountEngine::Etcd, AccountEngine::Nacos,
        AccountEngine::RisingWave, AccountEngine::Materialize, AccountEngine::InterSystems,
        AccountEngine::Ignite3, AccountEngine::Ignite2,
    };
}

AccountSurfaceSpec accountSurfaceSpec(AccountEngine engine,
                                      DatabaseKind driver,
                                      AccountRealm realm) {
    using E = AccountEngine;
    AccountSurfaceSpec s;

    if (engine == E::None || engine == E::File) {
        s.family = AccountModelFamily::FileOrExternalIam;
        s.familyBadgeKey = QStringLiteral("本地 / 云端托管");
        s.showTypeFilter = false;
        s.showPermissionEditor = false;
        s.supportsBatchPrivilegeMatrix = false;
        s.supportsClonePermissions = false;
        s.supportsPermissionDiff = false;
    } else if (engine == E::Redis) {
        s.family = AccountModelFamily::RedisAcl;
        s.familyBadgeKey = QStringLiteral("Redis ACL 规则");
        s.supportsBatchPrivilegeMatrix = false;
        s.supportsClonePermissions = false;
        s.isRedis = true;
    } else if (engine == E::Etcd || engine == E::Nacos) {
        s.family = AccountModelFamily::KvConfigAcl;
        s.familyBadgeKey = QStringLiteral("KV / 配置中心 ACL");
        s.supportsBatchPrivilegeMatrix = false;
        s.supportsClonePermissions = false;
        s.isEtcdV2 = (driver == DatabaseKind::EtcdV2);
        s.isNacos = (engine == E::Nacos);
    } else if (engine == E::Mongo || engine == E::Cassandra) {
        s.family = AccountModelFamily::DocumentWideColumnRbac;
        s.familyBadgeKey = QStringLiteral("文档 / 宽列 RBAC");
        s.supportsBatchPrivilegeMatrix = true;
        s.supportsClonePermissions = true;
        s.isMongo = (engine == E::Mongo);
        s.includeUsersInRolePicker = (engine == E::Cassandra);
    } else {
        s.family = AccountModelFamily::RelationalRbac;
        s.familyBadgeKey = QStringLiteral("关系型 RBAC");
        s.supportsBatchPrivilegeMatrix = true;
        s.supportsClonePermissions = true;
    }

    s.descriptionText = (driver == DatabaseKind::DocumentDb)
        ? quesail::trText(QStringLiteral("用户和角色在 admin 管理。集合和数据库授权使用所选的资源范围。"))
        : accountEngineDescription(engine);

    s.isIgnite3 = (engine == E::Ignite3);
    s.isIgnite2 = (engine == E::Ignite2);
    s.isOracle = (engine == E::Oracle);
    s.isWeaviate = (engine == E::Weaviate);
    s.isDremio = (engine == E::Dremio);
    s.isInformix = (engine == E::Informix);
    s.isSqlServerDb = (engine == E::SqlServer);
    s.isSqlServerInstance = (engine == E::SqlServerInstance);
    s.isTeradata = (engine == E::Teradata);
    s.isCockroach = (engine == E::Cockroach);
    s.isImpala = (engine == E::Impala);
    s.isMySqlFamilyEngine = (engine == E::MySql);

    if (s.isIgnite3 || s.isIgnite2) {
        s.permissionsSectionTitleKey = QStringLiteral("认证信息");
        s.showTypeFilter = false;
        s.showPermissionEditor = false;
        s.supportsBatchPrivilegeMatrix = false;
        s.supportsClonePermissions = false;
        s.supportsPermissionDiff = false;
        s.readDetailsFromCatalogStatus = s.isIgnite2;
        s.isIgnite3Details = s.isIgnite3;
        s.isIgnite2Known = s.isIgnite2;
    } else {
        s.permissionsSectionTitleKey = QStringLiteral("角色与权限");
    }

    s.enableActionLabelKey = s.isOracle ? QStringLiteral("解锁") : QStringLiteral("允许登录");
    s.disableActionLabelKey = s.isOracle ? QStringLiteral("锁定") : QStringLiteral("禁止登录");
    s.passwordActionLabelKey = s.isWeaviate ? QStringLiteral("轮换 API 密钥") : QStringLiteral("修改密码");
    s.externalActionLabelKey = s.isIgnite2 ? QStringLiteral("输入账号") : QStringLiteral("选择外部用户");
    s.roleQualifierPlaceholderKey = s.isMongo
        ? QStringLiteral("角色所在数据库（选填）")
        : QStringLiteral("角色 Host（选填）");
    s.createUserLabelKey = (realm == AccountRealm::Instance || s.isSqlServerInstance)
        ? QStringLiteral("新建登录")
        : QStringLiteral("新建用户");
    s.principalUserKindLabelKey = (realm == AccountRealm::Instance || s.isSqlServerInstance)
        ? QStringLiteral("登录")
        : QStringLiteral("用户");
    s.roleInputPlaceholderKey = s.isImpala
        ? QStringLiteral("输入外部组名称")
        : QStringLiteral("选择或输入角色");

    s.showExternalButton = (engine == E::Db2 || engine == E::Ignite2);
    s.showRealmSwitcher = (engine == E::SqlServer || engine == E::SqlServerInstance);
    s.showIgniteManagementBar = s.isIgnite3;
    s.supportsDenyAction = (engine == E::SqlServer || engine == E::SqlServerInstance);
    s.supportsPgRls = (s.family == AccountModelFamily::RelationalRbac) && isPgRlsCapable(driver, engine);

    s.supportsHostOnCreate = (engine == E::MySql || engine == E::GBase8a ||
                              engine == E::Doris || engine == E::StarRocks ||
                              engine == E::Databend);
    s.usesPasswordOnCreate = (engine != E::Informix && engine != E::Dremio && engine != E::Weaviate);
    s.requiresOldPasswordOnChange = (engine == E::Milvus);
    s.usesPermanentSpaceOnCreate = (engine == E::Teradata);

    s.isYashanTablespace = (driver == DatabaseKind::YashanDb);
    s.hasPermanentQuota = hasGaussDatabaseNode(driver) || usesGaussWireCatalog(driver);
    s.roleTablespaces = (driver == DatabaseKind::PolarDbPostgres ||
                         driver == DatabaseKind::IvorySql ||
                         driver == DatabaseKind::HighGo ||
                         driver == DatabaseKind::CustomPostgres ||
                         usesPostgresCoordinator(driver) ||
                         s.hasPermanentQuota ||
                         usesPostgresJdbcBindings(driver));
    s.supportsTablespaceQuotaOnCreate = (usesSchemaOnlyJdbc(driver) || s.roleTablespaces);

    s.lowercaseOnRename = s.isCockroach;
    s.objectLoadAllowsEmptySchema = (engine == E::Mongo || engine == E::Spanner || engine == E::Weaviate);
    s.supportsRoleQualifier = (engine == E::Mongo || engine == E::MySql);
    return s;
}

QString accountScopeObjectPlaceholderKey(AccountScope scope) {
    switch (scope) {
    case AccountScope::RedisCommand: return QStringLiteral("命令或 @命令类别");
    case AccountScope::RedisKeys:
    case AccountScope::RedisChannels: return QStringLiteral("模式，例如 app:*");
    case AccountScope::EtcdKey: return QStringLiteral("输入完整键，例如 /app/config");
    case AccountScope::EtcdPrefix: return QStringLiteral("输入前缀，例如 /app/");
    case AccountScope::NacosResource: return QStringLiteral("例如 public:DEFAULT_GROUP:config/app.yaml");
    default: return QStringLiteral("选择或输入对象");
    }
}

QString accountGrantOptionLabelKey(AccountEngine engine, AccountScope scope) {
    if (scope == AccountScope::Membership ||
        ((engine == AccountEngine::Oracle || engine == AccountEngine::Exasol) &&
         scope == AccountScope::Server)) {
        return QStringLiteral("允许管理该授权（ADMIN OPTION）");
    }
    return QStringLiteral("允许转授（GRANT OPTION）");
}

QString accountRevokeButtonLabelKey(AccountEngine engine, AccountScope scope) {
    if (engine == AccountEngine::Redis && scope != AccountScope::RedisCommand)
        return QStringLiteral("重置全部模式");
    return QStringLiteral("撤权");
}

bool accountDelegationAllowedForPrincipal(AccountEngine engine,
                                          AccountScope scope,
                                          PrincipalKind principalKind) {
    if (!accountDelegationAvailable(engine, scope))
        return false;
    if (principalKind == PrincipalKind::Role) {
        if (engine == AccountEngine::Oracle &&
            scope != AccountScope::Membership && scope != AccountScope::Server) {
            return false;
        }
        if (engine == AccountEngine::Teradata && scope != AccountScope::Membership)
            return false;
    }
    return true;
}

QString buildBatchAccountChangePreview(const ConnectionProfile &profile,
                                       const QVector<ServerAccountChange> &changes) {
    QStringList parts;
    parts.reserve(int(changes.size()));
    for (const auto &change : changes) {
        const QString cmd = previewServerAccountChange(profile, change).trimmed();
        if (!cmd.isEmpty())
            parts << cmd;
    }
    return parts.join(QStringLiteral("\n\n"));
}

} // namespace quesail
