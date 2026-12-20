// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"

namespace quesail {

enum class AccountEngine {
    None, File, Postgres, Cockroach, SqlServer, SqlServerInstance, Oracle, MySql, Doris, StarRocks,
    ClickHouse, H2, Db2, Mongo, Redis, Firebird, Cassandra, Snowflake, Databricks, Hive, Impala, Manticore, Spanner, Hana, Databend, Vertica, Teradata, Exasol, GBase8a, QuestDb, Tdengine, IoTDb, CnosDb, Informix, SunDb, Oscar, XuguDb, Redshift, Trino, Dremio, HsqlDb, Derby, Milvus, Weaviate, Etcd, Nacos, RisingWave, Materialize, InterSystems, Ignite3, Ignite2
};
enum class AccountRealm { Database, Instance };
enum class PrincipalKind { User, Role };
enum class AccountAction {
    Create, Drop, Rename, Password, Enable, Disable, Grant, Revoke, Deny
};
enum class AccountScope {
    Membership, Server, Database, Schema, Relation, Sequence, Routine,
    RedisCommand, RedisKeys, RedisChannels, Function, Package, EtcdKey, EtcdPrefix, NacosResource
};

struct ServerPrincipal {
    QString name;
    QString host;
    PrincipalKind kind = PrincipalKind::User;
    QString status;
    bool fixed = false;
    bool current = false;
};
struct ServerAccountCatalog {
    QVector<ServerPrincipal> principals;
    QString database;
    QString notice;
    QStringList providers;
};
struct ServerAccountDetails {
    QStringList permissions;
    QString notice;
};
struct ServerAccountChange {
    AccountAction action = AccountAction::Create;
    ServerPrincipal principal;
    AccountScope scope = AccountScope::Membership;
    QString privilege, schema, object, extra, password;
    QString expectedDatabase;
    bool option = false;
    AccountRealm realm = AccountRealm::Database;
    QString defaultTablespace, defaultIndexTablespace, temporaryTablespace;
    std::optional<int> tablespaceQuotaMiB;
    int permanentSpaceMiB = 0;
    QString currentPassword;
};

std::unique_ptr<Database> connectIgnite3AccountManagement(const ConnectionProfile&);
AccountEngine accountEngine(DatabaseKind, AccountRealm = AccountRealm::Database);
QString accountEngineDescription(AccountEngine);
QString accountScopeLabel(AccountEngine, AccountScope);
QString principalLabel(const ServerPrincipal &);
bool accountActionAvailable(AccountEngine, AccountAction, const ServerPrincipal &,
                            DatabaseKind = DatabaseKind::Unknown);
QVector<AccountScope> accountScopes(AccountEngine, PrincipalKind);
QStringList accountPrivileges(AccountEngine, AccountScope);
bool accountDelegationAvailable(AccountEngine, AccountScope);
bool accountScopeUsesSchema(AccountEngine, AccountScope);
bool accountScopeUsesObject(AccountScope);
QStringList serverAccountSchemas(Database &, const ConnectionProfile &, const Cancellation &);
QStringList serverAccountObjects(Database &, const ConnectionProfile &, AccountScope, const QString &, const Cancellation &);
ServerAccountCatalog readServerAccounts(Database &, const ConnectionProfile &, const Cancellation &, AccountRealm = AccountRealm::Database);
ServerAccountDetails readServerAccountDetails(Database &, const ConnectionProfile &, const ServerPrincipal &, const Cancellation &, AccountRealm = AccountRealm::Database);
struct AccountTablespaces {
    QStringList data, index, temporary;
};
AccountTablespaces accountTablespaces(Database&, const ConnectionProfile&, const Cancellation&);
QString previewServerAccountChange(const ConnectionProfile &, const ServerAccountChange &);
void applyServerAccountChange(Database &, const ConnectionProfile &, const ServerAccountChange &, const Cancellation &,
                              QString* issuedCredential = nullptr);

bool isAccountPasswordExpiredError(DatabaseKind kind, const QString &errorMessage);
QString buildPasswordChangePreviewSql(DatabaseKind kind, const QString &userName,
                                      const QString &host = {});
struct MysqlPrivilegeDescriptor {
    QString name;
    bool dynamicPrivilege = false;
    QString description;
};
QVector<MysqlPrivilegeDescriptor> describeAndSortMysqlPrivileges(
    const QStringList &privileges);

/// PostgreSQL row-level security policy definition and SQL helpers.
struct PgRlsPolicyEntry {
    QString policyName;
    QString command = QStringLiteral("ALL"); // ALL, SELECT, INSERT, UPDATE, DELETE
    bool permissive = true;
    QStringList roles;
    QString usingExpr;
    QString withCheckExpr;
};

QString buildPgListPoliciesSql(const QString &schema, const QString &table);
QString buildPgToggleRlsSql(const QString &schema,
                              const QString &table,
                              bool enable,
                              bool force = false);
QString buildPgCreateRlsPolicySql(const QString &schema,
                                  const QString &table,
                                  const PgRlsPolicyEntry &policy);
QString buildPgDropRlsPolicySql(const QString &schema,
                                const QString &table,
                                const QString &policyName,
                                bool ifExists = true);

/// Escapes SQL LIKE wildcards (`\` / `_` / `%`) for MySQL schema-level GRANT targets.
QString escapeMysqlGrantSchemaPattern(const QString &schemaName);
QString buildMysqlSchemaGrantSql(const QString &accountLiteral,
                                 const QString &schemaName,
                                 const QStringList &privileges,
                                 bool grantOption = false,
                                 bool escapeWildcards = true);

QString redactPgUserMappingOptions(const QStringList &rawOptions);
QString buildPgTablePrivilegeSql(const QString &schema,
                                 const QString &table,
                                 const QString &granteeRole,
                                 const QStringList &privileges,
                                 bool grant,
                                 bool withGrantOption = false,
                                 bool cascade = false);
QString buildMysqlListRolesSql(DatabaseKind kind);
QString buildMysqlRoleMembershipSql(const QString &roleLiteral,
                                    const QString &granteeLiteral,
                                    bool grant,
                                    bool withAdminOption = false);
QString buildMysqlSetDefaultRoleSql(const QString &granteeLiteral,
                                    const QStringList &roleLiterals,
                                    bool allRoles = false,
                                    bool none = false);

QString buildPgDefaultPrivilegesCatalogSql(const QString &schema = {});
QStringList includePostgresPublicMetaRole(const QStringList &roles);
QString formatPostgresPolicyRolesDisplay(const QStringList &policyRoles);
bool shouldShowPostgresRoleMembersTab(bool isGroupOrLoginRole);
QString buildOracleTablePrivilegesCatalogSql(const QString &owner,
                                             const QString &tableName,
                                             bool fallbackToUserTabPrivs = true);
QString buildMariaDbCreateRoleSql(const QString &roleName, const QString &adminRole = {});
bool isForcedPasswordChangeLoginError(DatabaseKind kind, const QString &serverError);
QStringList buildOracleRolePrivilegeDiffSql(const QString &grantee,
                                            const QStringList &beforeGrants,
                                            const QStringList &afterGrants);
struct OracleUserAlterSpec {
    QString username;
    QString defaultTablespace;
    QString temporaryTablespace;
    QString profile;
    bool changeAccountLock = false;
    bool lockAccount = false;
    bool expirePassword = false;
    QString quotaTablespace;
    QString quotaSpec;
};
QString buildOracleAlterUserPreviewSql(const OracleUserAlterSpec &spec);
bool canManageServerConnections(const QString &userRole, bool explicitManageServersPrivilege);
bool canAccessSharedServerSavedCredentials(const QString &ownerUserId,
                                           const QString &currentUserId,
                                           bool isSharedServer);

} // namespace quesail
