// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "planner_statistics.hpp"
#include "quesail/sql/compiler/catalog.hpp"
#include <QDateTime>
#include <QStringList>
#include <memory>
#include <unordered_map>
#include <map>
namespace quesail {
enum class DerbyColumnGeneration { Unknown = 0, Expression = 1, IdentityAlways = 2, IdentityByDefault = 3 };
enum class ColumnNullability : quint8 { Unknown = 0, Nullable = 1, NotNull = 2 };
struct MetadataColumn {
  QString name, type, mode;
  int ordinal = 0;
  bool input = true, hasDefault = false, variadic = false;
  bool nonNullKnown=false; // Verified immediate constraint on an ordinary table column.
  ColumnNullability nullability = ColumnNullability::Unknown;
  sql::compiler::PostgresGeneratedStorage postgresGenerated = sql::compiler::PostgresGeneratedStorage::Unknown;
  bool hidden = false;
  QString comments{};
  DerbyColumnGeneration derbyGeneration = DerbyColumnGeneration::Unknown;
  sql::compiler::MySqlGeneratedStorage mysqlGenerated = sql::compiler::MySqlGeneratedStorage::Ordinary;
  bool mysqlAutoIncrement = false;
  // Present only for a computed SQL Server column. False means non-persisted.
  std::optional<bool> sqlServerComputedPersisted = {};
};
inline void setMetadataColumnNullability(MetadataColumn &column, bool isNotNull, bool isBaseTable) {
  column.nullability = isNotNull ? ColumnNullability::NotNull : ColumnNullability::Nullable;
  column.nonNullKnown = isBaseTable && isNotNull;
}
struct MetadataOracleSynonym {
  QString schema, name;
  bool remote = false;
};
struct MetadataHsqlDbPeriod {
  QString start, end;
  bool versioned = false;
};
struct MetadataForeignKey {
  QString name;
  QStringList columns;
  QString refDatabase, refSchema, refTable;
  QStringList refColumns;
};
struct MetadataObject {
  QString key, kind, database, schema, name, type;
  QVector<MetadataColumn> columns;
  int minArgs = 0, maxArgs = 0;
  bool variadic = false;
  sql::compiler::RoutineKind routineKind=sql::compiler::RoutineKind::Unknown;
  sql::compiler::FunctionVolatility volatility=sql::compiler::FunctionVolatility::Unknown;
  QStringList primaryKey;
  bool noDescendantsKnown = false;
  bool rowSecurityDisabledKnown = false;
  QVector<QStringList> strictUniqueKeys; // Verified secondary keys with immediate integer equality.
  QString definition;
  QVector<MetadataColumn> resultColumns; // Separate from routine parameters.
  QString packageName;
  QString comments;
  std::optional<MetadataOracleSynonym> oracleSynonym;
  std::optional<sql::compiler::OracleSqlMacroKind> oracleSqlMacro;
  QString damengGeneratedColumn;
  sql::compiler::IdentityKind damengGeneratedKind = sql::compiler::IdentityKind::None;
  std::optional<MetadataHsqlDbPeriod> hsqlDbPeriod;
  QVector<MetadataForeignKey> foreignKeys;
};
QString metadataObjectFingerprint(const QString &kind, const QString &schema, const QString &identity);
struct MetadataLookupIndex;
class MetadataLookupSlot {
  friend class MetadataCatalog;
  mutable std::shared_ptr<const MetadataLookupIndex> index_;

public:
  MetadataLookupSlot() = default;
  // A copied snapshot can be invalidated or rebuilt before publication.
  MetadataLookupSlot(const MetadataLookupSlot &) noexcept {}
  MetadataLookupSlot &operator=(const MetadataLookupSlot &) noexcept {
    reset();
    return *this;
  }
  void reset() noexcept {
    std::atomic_store(&index_,std::shared_ptr<const MetadataLookupIndex>{});
  }
};
struct MetadataProductVersion {
  std::optional<sql::compiler::EngineVersion> release;
};
struct SystemMetadataScope {
  QString database; // empty => same database as active primary snapshot
  QString schema;   // empty => database-scoped system snapshot
  bool preloadByDefault = false;
  bool allowUnqualifiedLookup = false;
};
QVector<SystemMetadataScope> systemMetadataScopesForDriver(DatabaseKind driver);
bool isSystemSchemaForDriver(DatabaseKind driver, const QString &schema);
bool isSystemMetadataScope(DatabaseKind driver, const QString &database, const QString &schema);
bool isUnqualifiedSystemRelationName(DatabaseKind driver, const QString &name);
bool supportsRelatedMetadata(DatabaseKind driver);

struct SessionLanguageState {
  QString mysqlSqlMode;
  std::optional<bool> mysqlAnsiQuotes, mysqlNoBackslashEscapes, mysqlPipesAsConcat;
  std::optional<bool> mysqlIgnoreSpace, mysqlNoUnsignedSubtraction, mariaDbStrictMode;
  std::optional<bool> sqlServerQuotedIdentifier, sqlServerAnsiNulls;
  std::optional<int> sqlServerCompatibilityLevel, damengCompatibleMode;
  std::optional<sql::compiler::OpenGaussMode> openGaussMode;
  QStringList installedExtensions;
  bool hasAny() const noexcept;
  bool operator==(const SessionLanguageState &other) const;
  bool operator!=(const SessionLanguageState &other) const { return !(*this == other); }
};
struct MetadataSnapshot {
  QString key, profileId, identity, database, schema, serverVersion;
  DatabaseKind driver = DatabaseKind::Unknown;
  std::optional<int> sqlServerCompatibilityLevel;
  std::optional<sql::compiler::OpenGaussMode> openGaussMode;
  SessionLanguageState sessionLanguageState;
  // Absent until metadata preparation. An empty release records an unrecognized version string.
  std::optional<MetadataProductVersion> compilerVersion;
  sql::compiler::Db2AggregateOptions db2Aggregates; // Current server settings, only used from a live snapshot.
  QStringList searchPath;
  QVector<MetadataObject> objects;
  std::shared_ptr<const PlannerStatisticsSnapshot> statistics;
  // Derived once on the worker from native type strings; not persisted or rebuilt per keystroke.
  std::map<std::string,sql::compiler::SqlType> typeFacts;
  MetadataLookupSlot lookup;
  QString statisticsWarning,objectWarning;
  qint64 refreshedMs = 0;
  bool tablesComplete = false, columnsComplete = false,
       routinesComplete = false;
  bool definitionsRead = false, definitionsComplete = false;
  bool commentsRead = false, commentsComplete = false;
  bool caseSensitive = true, invalidated = false, verified = false;
  static constexpr qint64 ttlMs = 5 * 60 * 1000;
  static constexpr qint64 systemTtlMs = 60 * 60 * 1000;
  bool isSystemDatabaseSnapshot() const {
    if (isMySqlFamily(driver))
      return database.compare(QLatin1String("information_schema"), Qt::CaseInsensitive) == 0 ||
             database.compare(QLatin1String("performance_schema"), Qt::CaseInsensitive) == 0 ||
             database.compare(QLatin1String("sys"), Qt::CaseInsensitive) == 0 ||
             database.compare(QLatin1String("mysql"), Qt::CaseInsensitive) == 0;
    if (driver == DatabaseKind::SQLServer)
      return database.compare(QLatin1String("master"), Qt::CaseInsensitive) == 0 ||
             database.compare(QLatin1String("msdb"), Qt::CaseInsensitive) == 0 ||
             database.compare(QLatin1String("model"), Qt::CaseInsensitive) == 0 ||
             database.compare(QLatin1String("tempdb"), Qt::CaseInsensitive) == 0;
    return false;
  }
  bool isSystemSchemaSnapshot() const {
    return isSystemSchemaForDriver(driver, schema);
  }
  bool isSystemMetadataSnapshot() const {
    return isSystemDatabaseSnapshot() || isSystemSchemaSnapshot();
  }
  qint64 effectiveTtlMs() const {
    return isSystemMetadataSnapshot() ? systemTtlMs : ttlMs;
  }
  bool usable(qint64 now = QDateTime::currentMSecsSinceEpoch()) const {
    return verified && !invalidated && refreshedMs <= now &&
           now - refreshedMs < effectiveTtlMs();
  }
};
using MetadataSnapshotPtr = std::shared_ptr<const MetadataSnapshot>;
QString effectiveCompletionSchema(const MetadataSnapshot &snapshot);
bool metadataSnapshotCoversSchema(const MetadataSnapshot &snapshot, const QString &schema);
QString defaultMetadataSchemaForDriver(DatabaseKind driver);
// Database and collation facts are scoped to the selected database and a
// verified snapshot. Explicit compiler overrides retain precedence.
sql::compiler::ServerVersionOptions compilerVersionsWithMetadata(
    sql::compiler::ServerVersionOptions, DatabaseKind, const QString &database, const MetadataSnapshotPtr &);
void prepareMetadataTypeFacts(MetadataSnapshot &,const Cancellation & = {});
struct MetadataResult {
  MetadataSnapshotPtr snapshot;
  QString error;
  bool cancelled = false, fromDisk = false;
  bool superseded = false;
};
struct CachedObjectName {
  QString database, schema, kind, name, parent, parentKind, fingerprint;
};
QString metadataIdentity(const ConnectionProfile &);
QString metadataDatabase(const ConnectionProfile &, const QString &selected);
QString metadataKey(const ConnectionProfile &, const QString &database,
                    const QString &schema);
MetadataSnapshot collectMetadata(Database &, const ConnectionProfile &,
                                 const QString &schema, const Cancellation &, bool searchOnly = false,
                                 bool includeSystemObjects = false);
// Each instance belongs to its caller's worker thread. SQLite handles never
// cross threads.
class MetadataStore {
public:
  explicit MetadataStore(const QString &path);
  ~MetadataStore();
  MetadataStore(const MetadataStore &) = delete;
  MetadataSnapshotPtr load(const QString &key, bool pendingInvalidation = false);
  QVector<QPair<QString, QString>> searchScopes(const ConnectionProfile&);
  QVector<CachedObjectName> searchObjectNames(const QString &profileId,
                                              const QString &identity,
                                              const QString &term, int limit);
  qint64 generation(const QString& profileId);
  void replace(const MetadataSnapshot &, qint64 expectedGeneration = -1);
  void invalidate(const QString &profileId, const QString &database = {});
  void removeProfile(const QString &profileId);

private:
  struct Impl;
  std::unique_ptr<Impl> d;
};
class MetadataCatalog final : public sql::compiler::CatalogSnapshot {
public:
  explicit MetadataCatalog(MetadataSnapshotPtr, QVector<MetadataSnapshotPtr> related = {});
  // For lexical editor navigation before binding finishes. Input names have
  // already been folded according to the dialect and identifier delimiters.
  static std::optional<MetadataObject> exactCachedRelation(
      const MetadataSnapshot &, const QStringList &owners, const QString &name);
  static std::optional<MetadataObject> exactCachedRelation(
      const MetadataSnapshot &primary, const QVector<MetadataSnapshotPtr> &related,
      const QStringList &owners, const QString &name, bool explicitSchema = false);
  // Index into this exact snapshot, never into a peer database's array.
  std::optional<int> relationRow(const sql::compiler::TableDefinition &) const;
  std::vector<sql::compiler::TableDefinition> listRelations(const sql::compiler::NameResolutionContext&,std::size_t)const override;
  std::vector<sql::compiler::RoutineDefinition> listRoutines(const sql::compiler::NameResolutionContext&,bool,std::size_t)const override;
  std::vector<sql::compiler::TableDefinition> matchingRelations(const sql::compiler::NameResolutionContext&,
      std::size_t,const sql::compiler::RelationNameFilter &) const override;
  std::vector<sql::compiler::RoutineDefinition> matchingRoutines(const sql::compiler::NameResolutionContext&,
      bool,std::size_t,const sql::compiler::RoutineNameFilter &) const override;
  std::vector<std::string> matchingNamespaces(const sql::compiler::NameResolutionContext &,
      sql::compiler::CatalogObjectKind, std::size_t, const sql::compiler::NamespaceNameFilter &) const override;
  std::vector<sql::compiler::CatalogObjectDefinition> matchingObjects(const sql::compiler::NameResolutionContext &,
      sql::compiler::CatalogObjectKind, std::size_t, const sql::compiler::CatalogObjectNameFilter &) const override;
  std::vector<sql::compiler::CatalogObjectDefinition> listObjects(const sql::compiler::NameResolutionContext&,sql::compiler::CatalogObjectKind,std::size_t) const override;
  std::optional<sql::compiler::CatalogObjectDefinition> findOracleSynonym(
      const sql::compiler::NameResolutionContext &, const std::vector<std::string> &) const override;
  std::optional<sql::compiler::CatalogObjectDefinition> findPostgresType(
      const sql::compiler::NameResolutionContext &, const std::vector<std::string> &) const override;
  std::optional<sql::compiler::CatalogObjectDefinition> findSqlServerType(
      const sql::compiler::NameResolutionContext &, const std::vector<std::string> &) const override;
  std::optional<sql::compiler::SqlType> findMariaDbSequenceType(
      const sql::compiler::NameResolutionContext &, const std::vector<std::string> &) const override;
  std::vector<std::string> listTableIndexes(const sql::compiler::NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> listTableStatistics(const sql::compiler::NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> matchingTableObjects(const sql::compiler::NameResolutionContext &,
      const std::vector<std::string> &, sql::compiler::CatalogObjectKind, std::size_t,
      const sql::compiler::TableObjectNameFilter &) const override;
  std::vector<std::string> tableIndexKeys(const sql::compiler::NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const override;
  std::vector<std::string> sqlServerRelationPath(const sql::compiler::NameResolutionContext &) const override;
  bool current()const override {return snapshot_ && snapshot_->usable();}
  std::optional<sql::compiler::TableDefinition>
  findTable(const sql::compiler::NameResolutionContext &,
            const std::vector<std::string> &) const override;
  bool mayListOracleMembers(std::string_view) const override;
  void visitCachedColumnNames(const sql::compiler::NameResolutionContext &,
                              const std::vector<std::string> &,
                              const std::function<bool(std::string)> &) const override;
  bool relationNameEquals(std::string_view, std::string_view) const override;
  bool columnNameEquals(std::string_view, std::string_view) const override;
  bool tableLookupComplete(const sql::compiler::NameResolutionContext &,
                           const std::vector<std::string> &) const override;
  std::vector<sql::compiler::RoutineDefinition>
  findRoutines(const sql::compiler::NameResolutionContext &,
               const std::vector<std::string> &, bool procedure) const override;
  bool routineLookupComplete(const sql::compiler::NameResolutionContext &,
                             const std::vector<std::string> &,
                             bool procedure) const override;

private:
  MetadataSnapshotPtr snapshot_;
  QVector<MetadataSnapshotPtr> related_;
  std::shared_ptr<const MetadataLookupIndex> lookup_;
  MetadataSnapshotPtr relatedSnapshot(std::string_view database) const;
  MetadataSnapshotPtr relatedSystemSchemaSnapshot(std::string_view schema) const;
  MetadataSnapshotPtr defaultUnqualifiedSystemSnapshot() const;
  MetadataSnapshotPtr relatedSnapshot(const sql::compiler::NameResolutionContext &,
                                      const std::vector<std::string> &name) const;
  const std::vector<std::size_t> *relationObjectsFor(const sql::compiler::NameResolutionContext &,
      const std::vector<std::string> &, const std::string &kind) const;
  std::vector<std::string>
  resolvedSchemas(const sql::compiler::NameResolutionContext &,
                  const std::vector<std::string> &) const;
  std::string normalized(const std::string &) const;
};

QVector<MetadataObject> extractSessionTempTablesFromSql(const QString &scriptSql,
                                                        DatabaseKind kind,
                                                        const QString &database = {},
                                                        const QString &schema = {});
bool upsertMetadataObjectIncrementally(MetadataSnapshot &snapshot,
                                       const MetadataObject &object);
bool removeMetadataObjectIncrementally(MetadataSnapshot &snapshot,
                                       const QString &schema,
                                       const QString &name,
                                       const QString &kind = {});
QVector<MetadataObject> deduplicatePostgresCatalogObjects(const QVector<MetadataObject> &objects);
bool catalogObjectExistsNormalized(const QVector<MetadataObject> &objects,
                                   const QString &schema,
                                   const QString &name,
                                   const QString &kind = {});
} // namespace quesail
Q_DECLARE_METATYPE(quesail::MetadataSnapshotPtr)
Q_DECLARE_METATYPE(quesail::MetadataResult)
