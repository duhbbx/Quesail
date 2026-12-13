#pragma once

#include "quesail/agent_access.hpp"

namespace quesail {
class Database;

constexpr bool agentUsesPostgresSql(DatabaseKind kind) {
    return kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::HighGo;
}

constexpr bool agentUsesStrictServerSelect(DatabaseKind kind) {
    return kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
           kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::HighGo ||
           kind == DatabaseKind::OceanBase;
}

bool agentPostgresUserSchema(DatabaseKind kind, const QString &schema);
QString quoteAgentCatalogIdentifier(const QString &name, DatabaseKind kind);
bool agentSupportsSample(DatabaseKind kind);
AgentToolResult readAgentSchemaCatalog(Database &db, DatabaseKind driver, const QString &schema,
                                       const QString &filter, int limit, const Cancellation &cancel);
AgentToolResult readAgentGenericSchemaCatalog(Database &db, const ConnectionProfile &profile, const QString &schema,
                                              const QString &filter, int limit, const Cancellation &cancel);
AgentToolResult sampleAgentTable(Database &database, const ConnectionProfile &profile,
                                 const QJsonObject &arguments, const Cancellation &cancel,
                                 bool inSession = false);
QJsonObject agentSelectProperties();
bool verifyAgentBaseTable(Database &database, const ConnectionProfile &profile, const QString &schema,
                          const QString &table, const Cancellation &cancel);
AgentToolResult queryAgentServer(Database &database, const ConnectionProfile &profile, const QString &schema,
                                 const QString &sql, int limit, const Cancellation &cancel, bool inSession);
AgentToolResult queryGenericSqlServer(Database &database, const ConnectionProfile &profile, const QString &schema,
                                      const QString &sql, int limit, const Cancellation &cancel, bool inSession);
AgentToolResult executeAgentSql(Database &database, const ConnectionProfile &profile, const QString &schema,
                                const QString &sql, int limit, bool transactional, AgentPermission permission,
                                int statementLimit, const Cancellation &cancel);
QString agentSqlFirstKeyword(const QString &sql, sql::Dialect dialect, bool *isReadOnlyPragma = nullptr);
bool isAgentReadOnlySql(DatabaseKind kind, const QString &sql, sql::Dialect dialect);
}
