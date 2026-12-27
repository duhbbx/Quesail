// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "model_ir.hpp"
#include <memory>

namespace quesail::sql::compiler {
struct RoutineCompilation;
// One analysis operation owns one context. It overlays declarations made by a
// hypothetical script on an immutable catalog; it never changes that catalog,
// persists state, opens a connection, or assumes the script has been executed.
class ScriptContext final : public CatalogSnapshot {
public:
  ScriptContext(Dialect, const CatalogSnapshot *, NameResolutionContext = {});
  ~ScriptContext();
  ScriptContext(const ScriptContext &) = delete;
  ScriptContext &operator=(const ScriptContext &) = delete;
  std::unique_ptr<ScriptContext> clone() const;

  std::optional<Diagnostic> observe(const ModelProgram &, QueryId);
  std::optional<Diagnostic> observe(const RoutineCompilation &);
  std::optional<Diagnostic> declareRoutine(const std::vector<std::string> &,
                                           RoutineDefinition, SourceRange = {},
                                           bool ifNotExists = false);
  // Unmodeled namespace or transaction changes remove assumptions.
  void invalidate();
  void markUnparsedRelation(const NameResolutionContext &, const std::vector<std::string> &);
  // Only visible handles consume the caller's suggestion budget.
  using NameFilter = std::function<bool(const std::string &)>;
  std::vector<std::string> preparedNames(std::size_t limit, const NameFilter &accept = {}) const;
  const SqlType *ydbParameterType(std::string_view) const;
  std::vector<std::string> cursorNames(std::size_t limit, const NameFilter &accept = {}) const;
  struct MySqlHandlerBinding {
    std::string alias;
    std::vector<std::string> table;
    bool open = false;
  };
  std::optional<MySqlHandlerBinding> mysqlHandler(std::string_view alias) const;
  std::shared_ptr<const RoutineDefinition> duckDbMacro(const NameResolutionContext &,
      const std::vector<std::string> &, bool table) const;
  std::vector<MySqlHandlerBinding> mysqlHandlers(std::size_t limit, const NameFilter &accept = {}) const;
  std::vector<std::string> mysqlUserVariables(std::size_t limit, const NameFilter &accept = {}) const;
  std::vector<std::string> postgresNotificationChannels(std::size_t limit, const NameFilter &accept = {}) const;
  std::vector<std::string> sqlServerCursorNames(bool globalOnly, std::size_t limit, const NameFilter &accept = {}) const;
  void sqlServerBatchBoundary();
  void endPinotRequest();
  std::optional<bool> cubridSerialPresence(const NameResolutionContext &,
                                          const std::vector<std::string> &) const;
  struct H2SequenceBinding {
    std::shared_ptr<const SqlType> type;
    bool dropped = false;
  };
  H2SequenceBinding findH2Sequence(const NameResolutionContext &, const std::vector<std::string> &) const;
  bool sqlAnywhereVariableWasDropped(const NameResolutionContext &,
                                     const std::vector<std::string> &) const;
  void applyLanguageOptions(LanguageOptions &) const;
  NameResolutionContext namesAtStatement(NameResolutionContext) const;
  bool current() const override;
  std::vector<std::string> sqlServerRelationPath(const NameResolutionContext &) const override;
  bool relationNameEquals(std::string_view, std::string_view) const override;
  bool columnNameEquals(std::string_view, std::string_view) const override;
  std::optional<TableDefinition>
  findTable(const NameResolutionContext &,
            const std::vector<std::string> &) const override;
  bool mayListOracleMembers(std::string_view) const override;
  void visitCachedColumnNames(const NameResolutionContext &, const std::vector<std::string> &,
                              const std::function<bool(std::string)> &) const override;
  bool tableLookupComplete(const NameResolutionContext &,
                           const std::vector<std::string> &) const override;
  struct OracleRelation {
    std::optional<TableDefinition> table;
    OracleSynonymResolution synonym = OracleSynonymResolution::None;
  };
  // Use identical resolution for single-statement snapshots and script overlays.
  static OracleRelation resolveOracleRelationIn(const CatalogSnapshot &, const NameResolutionContext &,
                                                 const std::vector<std::string> &);
  OracleRelation resolveOracleRelation(const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
    return resolveOracleRelationIn(*this, ctx, name);
  }
  OracleRelation resolveEdbRelation(const NameResolutionContext &, const std::vector<std::string> &) const;
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<CatalogObjectDefinition> findPostgresType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<CatalogObjectDefinition> findSqlServerType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<SqlType> findMariaDbSequenceType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  bool hasSpannerChangeStream(const NameResolutionContext &, const std::vector<std::string> &) const override;
  std::optional<bool> spannerChangeStreamPresence(const NameResolutionContext &,
                                                  const std::vector<std::string> &) const override;
  std::vector<PackageVariableDefinition> findEdbPackageVariables(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::vector<PackageTypeDefinition> findEdbPackageTypes(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &,
                                              const std::vector<std::string> &,
                                              bool) const override;
  bool routineLookupComplete(const NameResolutionContext &,
                             const std::vector<std::string> &,
                             bool) const override;
  std::vector<std::string> matchingNamespaces(const NameResolutionContext &, CatalogObjectKind,
      std::size_t, const NamespaceNameFilter &) const override;
  std::vector<CatalogObjectDefinition> matchingObjects(const NameResolutionContext &, CatalogObjectKind,
      std::size_t, const CatalogObjectNameFilter &) const override;
  std::vector<CatalogObjectDefinition> listObjects(const NameResolutionContext&,CatalogObjectKind,std::size_t) const override;
  // Negative evidence from an explicit earlier statement, not a cache miss.
  bool cockroachIndexRemoved(const NameResolutionContext &, const std::vector<std::string> &,
                             std::string_view index) const;
  std::vector<std::string> listTableIndexes(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> listTableStatistics(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> listDorisIndexPolicies(InspectionKind, std::size_t) const override;
  bool dorisIndexPolicyRemoved(std::string_view) const override;
  std::optional<InspectionKind> dorisIndexPolicyKind(std::string_view) const override;
  std::vector<std::string> matchingTableObjects(const NameResolutionContext &,
      const std::vector<std::string> &, CatalogObjectKind, std::size_t,
      const TableObjectNameFilter &) const override;
  std::vector<std::string> tableIndexKeys(const NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const override;
  // Only for the completion menu. A prelude of SELECT/USE statements
  // should not suppress the same cached names offered in statement one.
  std::vector<TableDefinition> completionRelations(const NameResolutionContext &, std::size_t,
                                                   const RelationNameFilter &) const;
  std::vector<TableDefinition> listRelations(const NameResolutionContext &,
                                             std::size_t) const override;
  std::vector<RoutineDefinition> listRoutines(const NameResolutionContext &,
                                              bool, std::size_t) const override;
  std::vector<TableDefinition> matchingRelations(const NameResolutionContext &,std::size_t,
                                                 const RelationNameFilter &) const override;
  std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext &,bool,std::size_t,
                                                  const RoutineNameFilter &) const override;

private:
  std::optional<Diagnostic> declareRoutineImpl(const std::vector<std::string> &, RoutineDefinition,
                                               SourceRange, bool ifNotExists, bool replaceFunction);
  std::optional<Diagnostic> observeDorisPolicy(const ModelStatement &, SqlExtension);
  std::optional<Diagnostic> observeStatement(const ModelProgram &, QueryId);
  std::pair<std::optional<TableDefinition>, bool>
  postgresPathRelation(const NameResolutionContext &, const std::string &) const;
  std::pair<std::optional<TableDefinition>, bool>
  db2iLibraryRelation(const NameResolutionContext &, const std::string &) const;
  std::vector<std::string> sqlServerOwners(const NameResolutionContext &,
                                           const std::vector<std::string> &, bool overlayOnly = true) const;
  std::pair<std::optional<TableDefinition>, bool>
  sqlServerPathRelation(const NameResolutionContext &, const std::string &,
                        const std::vector<std::string> &) const;
  struct Impl;
  std::unique_ptr<Impl> d;
};
} // namespace quesail::sql::compiler
