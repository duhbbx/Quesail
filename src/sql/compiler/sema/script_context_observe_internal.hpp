// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "script_context_internal.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

namespace quesail::sql::compiler::script_context_detail {

struct ObserveStepResult {
  bool handled = false;
  std::optional<Diagnostic> error;
  static ObserveStepResult next() { return {false, std::nullopt}; }
  static ObserveStepResult done(std::optional<Diagnostic> diag = {}) {
    return {true, std::move(diag)};
  }
};

struct CursorEntry {
  std::size_t generation = 0;
  bool open = false;
  bool held = false;
  PgCursorScroll scroll = PgCursorScroll::Default;
};

struct PreparedEntry {
  bool allocated = true;
  std::optional<std::size_t> parameters;
  bool preservesHandles = false;
};

enum class OracleTxState { Current, Active, ReadOnly };

struct OracleTablespaceState {
  OracleStorageKind kind;
  std::optional<bool> bigfile;
};

struct PackageDeclarationData {
  std::vector<RoutineDefinition> routines;
  std::vector<PackageVariableDefinition> variables;
  std::vector<PackageTypeDefinition> types;
};

using ObserveObjectKey = std::tuple<CatalogObjectKind, Key, std::string>;
using ObserveObjects = std::map<ObserveObjectKey, std::optional<CatalogObjectDefinition>>;
using ObserveRelations = std::map<Key, DeclaredRelation>;

struct ObserveSessionsHost {
  ScriptContext &context;
  Dialect dialect;
  const CatalogSnapshot *base;
  NameResolutionContext &names;
  std::size_t &bytes;
  bool &inherited;
  ObserveRelations &relations;
  std::map<std::string, ScriptContext::MySqlHandlerBinding> &mysqlHandlers;
  std::map<std::string, std::string> &mysqlUserVariables;
  std::set<std::string> &postgresNotificationChannels;
  std::map<std::pair<bool, std::string>, std::string> &sqlServerCursors;
  std::map<std::string, SqlType, std::less<>> &ydbParameters;
  bool &ydbDeclarationsOpen;
  std::optional<SqlExtension> &h2Mode;
  std::optional<bool> &sqlAnywhereQuotedIdentifier;
  std::optional<bool> &sqlAnywhereLimitKeyword;
  std::optional<bool> &sqlAnywhereLimitNonKeyword;
  std::optional<bool> &sqlServerQuotedIdentifier;
  std::optional<bool> &sqlServerAnsiNulls;
  std::optional<bool> &babelfishPendingQuotedIdentifier;
  std::optional<BabelfishRowversionMode> &babelfishPendingRowversion;
  bool &babelfishEstimatedPlan;
  std::optional<bool> &crateObjectKeyOverride;
  std::optional<bool> &synapseMultiColumnDistribution;
  std::optional<bool> &polarSessionSkipPartitionValidation;
  std::optional<bool> &polarEffectiveSkipPartitionValidation;
  LocalNamePolicy &pgDefaultRoutinePolicy;
  LocalNamePolicy &pgSessionRoutinePolicy;
  LocalNamePolicy &pgEffectiveRoutinePolicy;
  IvorySqlMode &ivoryDefaultMode;
  IvorySqlMode &ivorySessionMode;
  IvorySqlMode &ivoryEffectiveMode;
  std::optional<EdbCompatibility> &edbDefaults;
  std::optional<EdbCompatibility> &edbSession;
  std::optional<EdbCompatibility> &edbEffective;
  std::optional<RedshiftSuperSettings> &redshiftDefaults;
  std::optional<RedshiftSuperSettings> &redshiftSession;
  std::optional<RedshiftSuperSettings> &redshiftEffective;
  bool &pgSessionPrincipalUnknown;
  bool &pgEffectivePrincipalUnknown;
  std::optional<std::string> &selectedSchema;
  std::optional<std::string> &drillPlugin;
  std::optional<std::string> &sqlServerDatabase;
  std::optional<std::string> &trinoCatalog;
  std::optional<std::string> &trinoSchema;
  std::optional<std::string> &olapCatalog;
  std::optional<std::string> &oracleSessionSchema;
  std::optional<bool> &oracleGroupByPosition;
  std::shared_ptr<const VitessRoutingTarget> &vitessTarget;
  bool &vitessInTransaction;
  CloneableUniquePtr<VitessScriptVSchema> &vitessVSchema;
  CloneableUniquePtr<MySqlNdbDiskCatalog> &mysqlNdbDisk;
  std::map<Key, bool> &olapRefreshes;
  std::size_t &olapRefreshBytes;
  bool &olapRefreshOverflow;
  std::map<std::string, std::string> &dorisDatabases;
  std::size_t &dorisDatabaseBytes;
  bool &cursorNamespaceComplete;
  bool &preparedNamespaceComplete;
  std::size_t &cursorGeneration;
  bool &auroraDsqlRejected;

  std::function<bool()> inTransaction;
  std::function<bool()> baseCurrent;
  std::function<void(bool)> begin;
  std::function<void()> finish;
  std::function<void(bool)> rewindToStart;
  std::function<std::size_t()> savepointCount;
  std::function<void(const std::string &)> pushSavepoint;
  std::function<bool(const std::string &, bool, bool)> restoreSavepoint;
  std::function<void(bool)> clearDeclarations;
  std::function<std::string(std::string)> canonical;
  std::function<Key(const NameResolutionContext &, const std::vector<std::string> &)> key;
  std::function<Key(const NameResolutionContext &, const std::vector<std::string> &)> olapRefreshKey;
  std::function<std::optional<std::string>(const std::string &)> findDorisDatabase;
  std::function<std::optional<Diagnostic>(Key, DeclaredRelation, SourceRange)> put;
  std::function<std::optional<State>(std::string_view)> cqlKeyspaceState;
  std::function<State(const Key &)> h2SchemaState;
  std::function<const MySqlNdbDiskCatalog *()> visibleNdbDisk;
  std::function<std::optional<Diagnostic>(const ModelProgram &, const ModelStatement &)> observeIoTDbTree;
  std::function<std::optional<Diagnostic>(const ModelProgram &, const ModelStatement &)> observeSqlAnywhereVariable;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observePinotTable;
  std::function<std::optional<Diagnostic>(const ModelStatement &, SqlExtension)> observeDorisPolicy;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observeCouchbaseNamespace;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observeCouchbaseIndex;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observeCqlKeyspace;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observeDb2zStorage;
  std::function<std::optional<Diagnostic>(const ModelPgPublication &, const NameResolutionContext &)> observePostgresPublication;
  std::function<std::optional<Diagnostic>(const ModelSpannerStream &, const NameResolutionContext &)> observeSpannerChangeStream;
  std::function<std::optional<Diagnostic>(const ModelPgSubscription &, const NameResolutionContext &)> observePostgresSubscription;
  std::function<void(bool, std::shared_ptr<const std::vector<PgSearchPathEntry>>, bool)> setPgSearchPath;
  std::function<void(const DrillQuotingChange &)> setDrillQuoting;
  std::function<OracleTxState()> oracleTransaction;
  std::function<void(OracleTxState)> setOracleTransaction;
  std::function<std::optional<CursorEntry>(const std::string &)> findCursor;
  std::function<void(const std::string &, CursorEntry)> setCursor;
  std::function<std::size_t()> cursorCount;
  std::function<void()> clearCursors;
  std::function<void()> closeUnheldCursors;
  std::function<std::optional<PreparedEntry>(const std::string &)> findPrepared;
  std::function<void(const std::string &, PreparedEntry)> setPrepared;
  std::function<std::size_t()> preparedCount;
  std::function<void()> clearPrepared;
};

struct ObserveQueriesHost {
  ScriptContext &context;
  Dialect dialect;
  const CatalogSnapshot *base;
  NameResolutionContext &names;
  std::size_t &bytes;
  bool &inherited;
  bool &olapIndexes;
  bool &cockroachIndexes;
  ObserveRelations &relations;
  ObserveObjects &objects;
  std::map<std::string, ScriptContext::MySqlHandlerBinding> &mysqlHandlers;
  std::set<std::pair<Key, OracleRoutineObject>> &staleOracleSignatures;
  std::optional<std::string> &oracleSessionSchema;
  std::optional<bool> &polarEffectiveSkipPartitionValidation;

  std::function<bool()> inTransaction;
  std::function<bool()> baseCurrent;
  std::function<void()> finish;
  std::function<void()> clearDeclarations;
  std::function<std::optional<Diagnostic>(const std::function<std::optional<Diagnostic>()> &)> runAtomic;
  std::function<std::string(std::string)> canonical;
  std::function<Key(const NameResolutionContext &, const std::vector<std::string> &)> key;
  std::function<Key(const std::string &, const std::string &, const std::string &)> packageKey;
  std::function<ObserveObjectKey(CatalogObjectKind, const NameResolutionContext &, const std::vector<std::string> &, const std::string &)> objectKey;
  std::function<std::optional<Diagnostic>(Key, DeclaredRelation, SourceRange)> put;
  std::function<void(ObserveObjectKey, std::optional<CatalogObjectDefinition>)> putObject;
  std::function<std::size_t(const Key &, const DeclaredRelation &)> relationCharge;
  std::function<TableDefinition(const ModelProgram &, QueryId)> output;
  std::function<std::optional<Diagnostic>(RoutineDefinition, bool, SourceRange)> recordRoutine;
  std::function<State(const Key &)> h2SchemaState;
  std::function<std::optional<State>(std::string_view)> cqlKeyspaceState;
  std::function<bool(std::string_view)> cqlShadowsBase;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> spannerStreamDependency;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observePostgresForeignData;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observeMySqlTablespace;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observePostgresType;
  std::function<std::optional<Diagnostic>(const ModelProgram &, const ModelStatement &)> observeDuckDbMacro;
  std::function<std::optional<Diagnostic>(const ModelStatement &)> observePostgresNamespace;
  std::function<std::pair<bool, std::optional<OracleTablespaceState>>(const std::string &)> findOracleTablespace;
  std::function<std::size_t()> oracleTablespaceCount;
  std::function<void(const std::string &, std::optional<OracleTablespaceState>)> setOracleTablespace;
  std::function<void(const std::string &)> eraseOracleTablespace;
  std::function<bool(const Key &)> packageExists;
  std::function<std::size_t()> packageCount;
  std::function<void(const Key &, PackageDeclarationData)> storePackage;
  std::function<void(const Key &, bool)> eraseOracleRoutine;
};

ObserveStepResult observeSessionStatement(
    const ModelProgram &program, QueryId id, const ModelStatement &q,
    ObserveSessionsHost &host);

ObserveStepResult observeCatalogOrNonRelationDdl(
    const ModelProgram &program, const ModelStatement &q,
    ObserveQueriesHost &host);

} // namespace quesail::sql::compiler::script_context_detail
