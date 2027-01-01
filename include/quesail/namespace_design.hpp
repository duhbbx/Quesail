// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "catalog.hpp"
#include <QJsonObject>
#include <optional>
namespace quesail {
enum class NamespaceKind { Database, Schema };
struct KeyspaceSettings {
    QJsonObject replication;
    bool durableWrites = true;
    bool operator==(const KeyspaceSettings& other) const {
        return replication == other.replication && durableWrites == other.durableWrites;
    }
};
struct NamespaceDraft {
    NamespaceKind kind=NamespaceKind::Database;
    QString name, owner, charset, collation, filePath;
    QString sqlCompatibility;
    // Runtime only. Never serialize this draft or include the password in previews.
    QString password, defaultTablespace, temporaryTablespace;
    int quotaMiB=0;
    bool grantSession=true, accountLocked=false;
    QString keyspaceReplication;
    bool keyspaceDurableWrites = true;
    std::optional<KeyspaceSettings> keyspaceBaseline;
    QString firstCollection;
};
struct NamespaceOptions {
    QStringList owners, charsets, collations;
    QStringList tablespaces, temporaryTablespaces;
    // Parallel list for filtering collations by character set.
    QStringList collationCharsets;
    QString error;
    QString keyspaceDatacenter;
    std::optional<KeyspaceSettings> keyspace;
};
struct NamespaceResult {
    QString error;
    bool applied=false, cancelled=false, partial=false;
    bool requiresUserDrop=false;
    QString boundOwnerUser;
};
struct NamespaceDropTargetInfo {
    bool checked=false;
    bool isUserBoundDefaultSchema=false;
    bool isCurrentSessionUser=false;
    QString ownerUser;
    QString blocker;
    QString error;
};
class Database;
bool supportsNamespace(DatabaseKind,NamespaceKind);
bool isSystemKeyspace(const QString& name);
// These engines support explicit schemas within the current connection.
constexpr bool supportsRestrictedSchemaDdl(DatabaseKind kind) {
    return kind == DatabaseKind::Db2 || kind == DatabaseKind::Dameng || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || isH2Family(kind);
}
bool protectedSchema(DatabaseKind, const QString& name);
bool supportsDb2SchemaCascade(const QString& name);
KeyspaceSettings readKeyspaceSettings(Database&, const QString& name, const Cancellation&);
std::optional<QString> editableKeyspaceReplication(const KeyspaceSettings&);
bool supportsNamespaceDrop(DatabaseKind,NamespaceKind);
bool supportsNamespaceRename(DatabaseKind,NamespaceKind);
bool supportsUserBoundDefaultSchema(DatabaseKind kind);
QString dropBoundUserSql(const ConnectionProfile& profile, const QString& username, bool cascade=false);
NamespaceDropTargetInfo inspectNamespaceDropTarget(Database& db, const ConnectionProfile& profile,
                                                   NamespaceKind kind, const QString& name,
                                                   const Cancellation& cancel);
NamespaceDropTargetInfo inspectNamespaceDropTarget(const ConnectionProfile& profile,
                                                   NamespaceKind kind, const QString& name,
                                                   const Cancellation& cancel);
// SQL preview only; credentials are always redacted.
QString namespaceSql(const ConnectionProfile&,const NamespaceDraft&);
QString dropNamespaceSql(const ConnectionProfile&,NamespaceKind,const QString& name,bool cascade=false);
NamespaceOptions loadNamespaceOptions(const ConnectionProfile&,NamespaceKind,const Cancellation&,
                                      const QString& keyspace = {});
// Independent connection: never commits a query tab's transaction.
NamespaceResult createNamespace(const ConnectionProfile&,const NamespaceDraft&,const Cancellation&);
NamespaceResult dropNamespaceWithDatabase(Database& db, const ConnectionProfile&, NamespaceKind,
                                          const QString& name, const Cancellation&,
                                          bool cascade=false, const QString& expectedIdentity={},
                                          bool allowDropBoundUser=false);
NamespaceResult dropNamespace(const ConnectionProfile&,NamespaceKind,const QString& name,const Cancellation&,
                              bool cascade=false,const QString& expectedIdentity={},bool allowDropBoundUser=false);

struct DefaultCharsetCollation {
    QString charset;
    QString collation;
};
DefaultCharsetCollation defaultCharsetAndCollationForVersion(DatabaseKind kind,
                                                             DatabaseVersion version = DatabaseVersion::Auto);

struct PostgresSubscriptionChanges {
    QString subscriptionName;
    QString newOwner;
    QStringList setPublications;
    QStringList setOptions;
    bool refreshPublication = false;
};
struct PostgresSubscriptionEditPlan {
    QStringList transactionalStatements;
    QStringList autocommitStatements;
    bool requiresAutocommitSplit = false;
};
PostgresSubscriptionEditPlan buildPostgresAlterSubscriptionPlan(
    const PostgresSubscriptionChanges& changes);
struct RenameSchemaPlan {
    bool supported = false;
    QString sql;
    QString error;
};
RenameSchemaPlan buildRenameSchemaSql(DatabaseKind kind,
                                      const QString& oldSchema,
                                      const QString& newSchema);
}
Q_DECLARE_METATYPE(quesail::NamespaceOptions)
Q_DECLARE_METATYPE(quesail::NamespaceResult)
