#include "model_internal.hpp"
#include "postgres_routine_inputs.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"

namespace quesail::sql::compiler {
std::vector<std::string> CatalogSnapshot::matchingTableObjects(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, CatalogObjectKind kind, std::size_t limit,
    const TableObjectNameFilter &accept) const {
  if (!limit || (kind != CatalogObjectKind::Index && kind != CatalogObjectKind::Statistic)) return {};
  // Legacy providers expose only a bounded prefix. Keep some lookahead for
  // script tombstones without requesting an unbounded catalog dump.
  const auto count = accept ? std::max<std::size_t>(limit, 4096) : limit;
  auto candidates = kind == CatalogObjectKind::Index ? listTableIndexes(ctx, name, count)
                                                     : listTableStatistics(ctx, name, count);
  if (!accept) return candidates;
  std::vector<std::string> out;
  for (auto &candidate : candidates) {
    if (!accept(candidate)) continue;
    out.push_back(std::move(candidate));
    if (out.size() == limit) break;
  }
  return out;
}
std::vector<std::string> MemoryCatalog::listTableIndexes(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  return matchingTableObjects(ctx, name, CatalogObjectKind::Index, limit, {});
}
std::vector<std::string> MemoryCatalog::listTableStatistics(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::size_t limit) const {
  return matchingTableObjects(ctx, name, CatalogObjectKind::Statistic, limit, {});
}
std::vector<std::string> MemoryCatalog::matchingTableObjects(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, CatalogObjectKind kind, std::size_t limit,
    const TableObjectNameFilter &accept) const {
  if (!limit || (kind != CatalogObjectKind::Index && kind != CatalogObjectKind::Statistic)) return {};
  const auto table = findTable(ctx, name);
  if (!table || (kind == CatalogObjectKind::Index && table->kind != ObjectKind::Table &&
                 !dialectSemanticTraits(ctx.dialect).isSqlServer)) return {};
  std::vector<std::string> out;
  for (const auto &object : objects) {
    if (object.kind != kind || object.database != table->database || object.schema != table->schema ||
        object.parent != table->name || (accept && !accept(object.name))) continue;
    out.push_back(object.name);
    if (out.size() == limit) break;
  }
  return out;
}
std::vector<std::string> MemoryCatalog::tableIndexKeys(const NameResolutionContext &ctx,
    const std::vector<std::string> &name, std::string_view index) const {
  const auto table = findTable(ctx, name);
  if (!table) return {};
  for (const auto &object : objects)
    if (object.kind == CatalogObjectKind::Index && object.database == table->database &&
        object.schema == table->schema && object.parent == table->name && object.name == index)
      return object.indexKeys;
  return {};
}
std::vector<CatalogObjectDefinition> CatalogSnapshot::matchingObjects(
    const NameResolutionContext &context, CatalogObjectKind kind, std::size_t limit,
    const CatalogObjectNameFilter &accept) const {
  // Compatibility with providers implementing only the bounded list API.
  auto out = listObjects(context, kind, limit);
  if (accept)
    out.erase(std::remove_if(out.begin(), out.end(), [&](const auto &object) {
      return !accept(object.database, object.schema, object.name, object.parent);
    }), out.end());
  return out;
}
std::vector<std::string> CatalogSnapshot::matchingNamespaces(
    const NameResolutionContext &context, CatalogObjectKind kind, std::size_t limit,
    const NamespaceNameFilter &accept) const {
  if (!limit || (kind != CatalogObjectKind::Database && kind != CatalogObjectKind::Schema)) return {};
  std::vector<std::string> names;
  std::set<std::string> seen;
  const auto eligible = [&](const auto &name) {
    return !name.empty() && !seen.count(name) && (!accept || accept(name)) && seen.insert(name).second;
  };
  auto matches = matchingObjects(context, kind, limit,
      [&](const auto &, const auto &, const auto &name, const auto &) { return eligible(name); });
  for (auto &object : matches) names.push_back(std::move(object.name));
  if (dialectSemanticTraits(context.dialect).isSqlServer && kind == CatalogObjectKind::Schema && names.size() < limit) {
    // Some providers expose owner names only on their relation entries.
    const auto owners = matchingRelations(context, limit - names.size(),
        [&](const auto &database, const auto &schema, const auto &, ObjectKind) {
          return (context.database.empty() || database == context.database) && eligible(schema);
        });
    for (const auto &owner : owners) names.push_back(owner.schema);
  }
  return names;
}
std::vector<std::string> MemoryCatalog::matchingNamespaces(
    const NameResolutionContext &context, CatalogObjectKind kind, std::size_t limit,
    const NamespaceNameFilter &accept) const {
  const bool databases = kind == CatalogObjectKind::Database;
  if (!limit || (!databases && kind != CatalogObjectKind::Schema)) return {};
  std::vector<std::string> names;
  std::set<std::string> seen;
  const auto offer = [&](const std::string &name) {
    if (!name.empty() && !seen.count(name) && (!accept || accept(name))) {
      seen.insert(name);
      names.push_back(name);
    }
  };
  const auto local = [&](const std::string &db) {
    return context.database.empty() || context.database == db;
  };
  for (const auto &o : objects) {
    if (names.size() == limit) break;
    if (o.kind == kind && (databases || local(o.database))) offer(o.name);
  }
  // Offline completion snapshots may have routine/table records only.
  // Never infer a foreign database where the dialect cannot address it.
  if (dialectSemanticTraits(context.dialect).isSqlServer || context.olapCatalogs ||
      (databases && dialectSemanticTraits(context.dialect).isMySqlFamily && !context.separateMySqlSchema)) {
    const auto visit = [&](const auto &entries) {
      for (const auto &entry : entries) {
        if (names.size() == limit) break;
        if (databases && context.olapCatalogs && context.separateMySqlSchema && context.database.empty() &&
            (entry.schema.empty() || entry.database == entry.schema)) continue;
        if (databases) offer(entry.database);
        else if (local(entry.database)) offer(entry.schema);
      }
    };
    visit(tables);
    visit(routines);
  }
  return names;
}
std::vector<CatalogObjectDefinition>
MemoryCatalog::listObjects(const NameResolutionContext &ctx,CatalogObjectKind kind,std::size_t limit) const {
  return matchingObjects(ctx, kind, limit, {});
}
std::vector<CatalogObjectDefinition> MemoryCatalog::matchingObjects(
    const NameResolutionContext &ctx, CatalogObjectKind kind, std::size_t limit,
    const CatalogObjectNameFilter &accept) const {
  std::vector<CatalogObjectDefinition> out;
  for(const auto &o:objects) {
    if(out.size()>=limit)break;
    if (o.kind == kind && (kind == CatalogObjectKind::Database || kind == CatalogObjectKind::Role ||
                           ctx.database.empty() || o.database == ctx.database) &&
        (!accept || accept(o.database, o.schema, o.name, o.parent))) out.push_back(o);
  }
  return out;
}
std::optional<SqlType> MemoryCatalog::findMariaDbSequenceType(const NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (!dialectSemanticTraits(ctx.dialect).isMariaDb || name.empty() || name.size() > 2) return {};
  const auto &database = name.size() == 2 ? name.front() : ctx.database;
  for (const auto &object : objects)
    if (object.kind == CatalogObjectKind::Sequence && relationNameEquals(object.database, database) &&
        relationNameEquals(object.name, name.back()) && !object.detail.empty())
      return catalogTypeFromText(referenceEngineDialect(CoreReferenceEngine::MariaDb), object.detail);
  return {};
}
std::optional<CatalogObjectDefinition> MemoryCatalog::findOracleSynonym(
    const NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 2) return {};
  const auto &owner = name.size() == 2 ? name.front() : ctx.schema;
  for (const auto &object : objects)
    if (object.kind == CatalogObjectKind::Synonym && object.database == ctx.database &&
        object.schema == owner && object.name == name.back()) return object;
  return {};
}
std::vector<TableDefinition>
CatalogSnapshot::matchingRelations(const NameResolutionContext &context,std::size_t limit,
                                   const RelationNameFilter &accept) const {
  auto out=listRelations(context,limit);
  if (accept)
    out.erase(std::remove_if(out.begin(),out.end(),[&](const auto &table) {
      return !accept(table.database,table.schema,table.name,table.kind);
    }),out.end());
  return out;
}
bool oraclePackagedRoutineMatches(const NameResolutionContext &context,
                                  const RoutineDefinition &routine,
                                  const std::vector<std::string> &name) {
  if ((!dialectSemanticTraits(context.dialect).isOracle && !context.edbCompatibility) || routine.packageName.empty() ||
      name.size() < 2 || name.size() > 3 || routine.database != context.database)
    return false;
  const auto &owner = name.size() == 3 ? name.front() : context.schema;
  return routine.schema == owner && routine.packageName == name[name.size() - 2] &&
         routine.name == name.back();
}
std::vector<RoutineDefinition>
CatalogSnapshot::matchingRoutines(const NameResolutionContext &context,bool procedure,std::size_t limit,
                                  const RoutineNameFilter &accept) const {
  auto out=listRoutines(context,procedure,limit);
  if (accept)
    out.erase(std::remove_if(out.begin(),out.end(),[&](const auto &routine) {
      return !accept(routine.database,routine.schema,routine.packageName,routine.name);
    }),out.end());
  return out;
}
std::vector<TableDefinition>
MemoryCatalog::listRelations(const NameResolutionContext &context,
                             std::size_t limit) const {
  return matchingRelations(context,limit,{});
}
std::vector<TableDefinition>
MemoryCatalog::matchingRelations(const NameResolutionContext &context,std::size_t limit,
                                 const RelationNameFilter &accept) const {
  std::vector<TableDefinition> out;
  for (const auto &t : tables) {
    if (out.size() >= limit)
      break;
    if ((context.database.empty() || t.database == context.database) &&
        (!accept || accept(t.database,t.schema,t.name,t.kind)))
      out.push_back(t);
  }
  return out;
}
std::vector<RoutineDefinition>
MemoryCatalog::listRoutines(const NameResolutionContext &context,
                            bool procedure, std::size_t limit) const {
  return matchingRoutines(context,procedure,limit,{});
}
std::vector<RoutineDefinition>
MemoryCatalog::matchingRoutines(const NameResolutionContext &context,bool procedure,std::size_t limit,
                                const RoutineNameFilter &accept) const {
  std::vector<RoutineDefinition> out;
  for (const auto &t : routines) {
    if (out.size() >= limit)
      break;
    if ((context.database.empty() || t.database == context.database) &&
        t.procedure == procedure && (!accept || accept(t.database,t.schema,t.packageName,t.name)))
      out.push_back(t);
  }
  return out;
}

std::optional<TableDefinition>
MemoryCatalog::findTable(const NameResolutionContext &ctx,
                         const std::vector<std::string> &name) const {
  if (name.empty() || name.size() > 3)
    return {};
  std::string database = ctx.database, schema = ctx.schema;
  if (name.size() == 3) {
    database = name[0];
    schema = name[1];
  } else if (name.size() == 2) {
    if (dialectSemanticTraits(ctx.dialect).isMySqlFamily && !ctx.separateMySqlSchema) {
      database = name[0];
      if (!ctx.database.empty() && ctx.schema == ctx.database) schema = database;
    } else if (dialectSemanticTraits(ctx.dialect).isCnosDb) database = name[0];
    else schema = name[0];
  }
  // A SQLite qualifier denotes a schema (main/temp/attached), not a
  // different connection. Keep the database identity exact.
  const auto matches = [&](const std::string &a, const std::string &b) {
    return a == b || (dialectSemanticTraits(ctx.dialect).isSqlite && asciiUpper(a) == asciiUpper(b));
  };
  for (const auto &t : tables)
    if (t.database == database && matches(t.schema, schema) && matches(t.name, name.back()))
      return t;
  return {};
}
std::vector<std::string> NameResolutionContext::postgresRoutinePath() const {
  if (!dialectSemanticTraits(dialect).isPostgres || postgresSearchPathUnknown ||
      !postgresSearchPath || postgresSearchPath->size() > 64) return {};
  std::vector<std::string> owners;
  owners.reserve(postgresSearchPath->size() + 1);
  if (std::none_of(postgresSearchPath->begin(), postgresSearchPath->end(),
                   [](const auto &entry) { return entry.name == "pg_catalog"; }))
    owners.emplace_back("pg_catalog");
  for (const auto &entry : *postgresSearchPath) {
    if (entry.name == "$user") return {}; // No verified effective role.
    // Temporary relations are visible on the path, temporary routines are not.
    if (entry.name.empty() || entry.name == "pg_temp") continue;
    if (std::find(owners.begin(), owners.end(), entry.name) == owners.end())
      owners.push_back(entry.name);
  }
  return owners;
}

std::vector<RoutineDefinition> CatalogSnapshot::postgresPathRoutines(
    const NameResolutionContext &ctx, const std::string &name, bool procedure) const {
  std::vector<RoutineDefinition> result;
  std::set<PostgresRoutineInputs> earlier;
  for (const auto &owner : ctx.postgresRoutinePath()) {
    auto candidates = findRoutines(ctx, {owner, name}, procedure);
    std::set<PostgresRoutineInputs> current;
    for (auto &routine : candidates) {
      // In EDB compatibility mode owner.name can also denote a package
      // member. That interpretation requires a written qualifier.
      if (!routine.packageName.empty()) continue;
      // A preceding schema hides only the identical input signature.
      // Keep same-owner duplicates and incomplete descriptors ambiguous.
      if (auto inputs = postgresRoutineInputs(routine)) {
        if (earlier.count(*inputs)) continue;
        current.insert(std::move(*inputs));
      }
      result.push_back(std::move(routine));
    }
    earlier.merge(current);
  }
  return result;
}

std::vector<RoutineDefinition>
MemoryCatalog::findRoutines(const NameResolutionContext &ctx,
                            const std::vector<std::string> &name,
                            bool procedure) const {
  if (dialectSemanticTraits(ctx.dialect).isPostgres && name.size() == 1 &&
      (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRoutines(ctx, name.front(), procedure);
  std::vector<RoutineDefinition> found;
  if (name.empty() || name.size() > 3)
    return found;
  const bool mysqlOwner = dialectSemanticTraits(ctx.dialect).isMySqlFamily && !ctx.separateMySqlSchema && name.size() == 2;
  const auto database = name.size() == 3 || mysqlOwner ? name[0] : ctx.database;
  const auto schema = mysqlOwner ? (!ctx.database.empty() && ctx.schema == ctx.database ? database : ctx.schema)
                                 : name.size() > 1 ? name[name.size() - 2] : ctx.schema;
  for (const auto &routine : routines)
    if (routine.procedure == procedure && (routine.packageName.empty()
        ? routine.database == database && routine.schema == schema && routine.name == name.back()
        : oraclePackagedRoutineMatches(ctx, routine, name)))
      found.push_back(routine);
  return found;
}
} // namespace quesail::sql::compiler

namespace quesail::sql::compiler::model_detail {

std::string identifier(const Compilation &c, const NamePart &name) {
  const bool preserveQuotedCase = name.quoted && (c.options.extension != SqlExtension::Redshift ||
      (c.names.redshiftSuperSettings && c.names.redshiftSuperSettings->caseSensitiveIdentifiers));
  return canonicalIdentifier(c.dialect, name.text,
                             preserveQuotedCase);
}
std::vector<std::string> qualified(const Compilation &c,
                                   const QualifiedName &name) {
  std::vector<std::string> result;
  for (const auto &p : name)
    result.push_back(identifier(c, p));
  return result;
}
std::optional<bool> mySqlTransitionRow(const NameResolutionContext &context, const ModelExpression &value) {
  if (!context.mySqlTriggerRows || value.kind != ExprKind::Name || value.name.size() != 2) return {};
  const auto qualifier = asciiUpper(value.name.front());
  if (qualifier == "NEW") return true;
  if (qualifier == "OLD") return false;
  return {};
}
ValueType literalType(const ModelExpression &e) {
  switch (e.kind) {
  case ExprKind::Null:
    return ValueType::Null;
  case ExprKind::BinaryLiteral:
    return ValueType::Binary;
  case ExprKind::MergeAction:
  case ExprKind::String:
    return ValueType::String;
  case ExprKind::Boolean:
  case ExprKind::Exists:
    return ValueType::Boolean;
  case ExprKind::VitessSequenceValue:
  case ExprKind::SqlServerPartitionValue:
    return ValueType::Integer;
  case ExprKind::Db2iRelativeRecordNumber:
    return ValueType::Decimal;
  case ExprKind::HierarchyValue:
  case ExprKind::OracleSequenceValue:
    return ValueType::Decimal;
  case ExprKind::OracleCursorAttribute:
    return e.value == "ROWCOUNT" || oracleBulkCursorAttribute(e.value) ? ValueType::Integer : ValueType::Boolean;
  case ExprKind::Number:
    return e.value.find_first_of(".eE") == std::string::npos
               ? ValueType::Integer
               : ValueType::Decimal;
  default:
    return ValueType::Unknown;
  }
}
std::optional<SourceRange> trinoColumnOrQuery(const ParsedProgram &parsed, ExprId root) {
  if (!root) return {};
  auto pending = std::vector<ExprId>{root};
  while (!pending.empty()) {
    const auto &expression = parsed.expression(pending.back());
    pending.pop_back();
    if (expression.kind == ExprKind::Name || expression.kind == ExprKind::Star || expression.query)
      return expression.origin;
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  return {};
}
void inspectPreparedSource(const Compilation &owner, const ModelExpression &source, ModelPrepared &prepared) {
  if (source.kind != ExprKind::String)
    return;
  Compilation text(owner.dialect, source.value, owner.options, "<prepared statement>");
  lex(text);
  if (!text.diagnostics.empty())
    return;
  bool statement = false, terminated = false;
  std::size_t parameters = 0;
  bool preservesHandles = false;
  for (const auto &token : text.tokens) {
    if (token.kind == TokenKind::Comment || token.kind == TokenKind::End)
      continue;
    if (terminated)
      return; // Compound or multiple statements require full parsing.
    if (token.kind == TokenKind::Symbol && token.value == ";") {
      if (!statement) return;
      terminated = true;
      continue;
    }
    if (!statement && token.kind == TokenKind::Word) {
      const auto first = asciiUpper(token.value);
      preservesHandles = first == "SELECT" || first == "INSERT" || first == "UPDATE" ||
                         first == "DELETE" || first == "REPLACE";
    }
    statement = true;
    parameters += token.kind == TokenKind::Parameter && token.value == "?";
  }
  if (statement) {
    prepared.parameterCount = parameters;
    prepared.preservesHandles = preservesHandles;
  }
}

} // namespace quesail::sql::compiler::model_detail

namespace quesail::sql::compiler {
using model_detail::Lowering;
void lowerAndAnalyze(Compilation &c, ParsedProgram &&parsed,
                     const CatalogSnapshot *catalog,
                     const NameResolutionContext &initialNames) {
  if (c.options.extension == SqlExtension::PolarDbPostgres) {
    for (const auto &token : c.tokens)
      if (token.kind == TokenKind::Comment && polarDbHintAt(c, token.range.begin))
        c.model.polarDbHints.push_back(token.range);
  }
  auto names = initialNames;
  names.configureMySqlNamespaces(c.options.extension);
  if (c.options.extension == SqlExtension::Db2ForISystem && names.schema.empty() && !names.db2SchemaUnknown)
    names.db2iLibraryLookup = true;
  const auto traits = dialectSemanticTraits({c.dialect, c.options.extension});
  if (traits.isDruid && names.schema.empty()) names.schema = "druid";
  if (c.options.extension == SqlExtension::SpannerPostgres && names.schema.empty()) names.schema = "public";
  ScriptContext script(c.dialect, catalog, names);
  std::vector<QueryId> bindingOrder;
  Lowering lower(c, parsed, &script, names, bindingOrder);
  const bool describeEmbedded = traits.isSqlServer &&
      c.options.sqlServerResultAnalysis == SqlServerResultAnalysis::EmbeddedBatches;
  auto remainingEmbeddedBytes = std::min<std::size_t>(c.options.limits.sourceBytes, 192 * 1024);
  const auto initialExtension = c.options.extension;
  std::size_t inferredQueries = 0;
  std::size_t inferredBindings = 0;
  for (const auto &statement : parsed.items) {
    const auto errors = c.diagnostics.size();
    const auto root = [&] {
      struct RestoreExtension {
        SqlExtension &active;
        SqlExtension initial;
        std::optional<RedshiftSuperSettings> &settings, initialSettings;
        ~RestoreExtension() {
          active = initial;
          settings = initialSettings;
        }
      } restoreExtension{c.options.extension, initialExtension, c.names.redshiftSuperSettings,
                         c.names.redshiftSuperSettings};
      c.options.extension = statement.ext().h2ActiveMode.value_or(initialExtension);
      if (initialExtension == SqlExtension::Redshift)
        c.names.redshiftSuperSettings = script.namesAtStatement(names).redshiftSuperSettings;
      return lower.run(statement);
    }();
    c.model.roots.push_back(root);
    if (traits.isCubrid && c.diagnostics.size() == errors)
      validateCubrid(c, root, script);
    if (traits.isCnosDb)
      validateCnosDbDdl(c, c.model.at(root - 1));
    if (traits.isSqlAnywhere && c.diagnostics.size() == errors)
      validateSqlAnywhere(c, root, script);
    if (traits.isKsqlDb && c.diagnostics.size() == errors)
      validateKsqlDb(c, root, script);
    if (dialectSemanticTraits(c.model.sourceProfile()).isNativePostgres && c.diagnostics.size() == errors)
      validatePostgresVectorIndex(c, c.model.at(root - 1));
    if (c.options.extension == SqlExtension::CockroachDb && c.diagnostics.size() == errors)
      validateCockroachIndex(c, c.model.at(root - 1));
    if (c.options.extension == SqlExtension::AlloyDb && c.diagnostics.size() == errors)
      validateAlloyDbIndex(c, c.model.queries.at(root - 1));
    if (c.options.extension == SqlExtension::MySqlNdb && c.diagnostics.size() == errors)
      validateMySqlNdbDdl(c, c.model.queries.at(root - 1), script);
    if (traits.isNetezza && c.diagnostics.size() == errors)
      validateNetezza(c, c.model.at(root - 1), script);
    if (dialectSemanticTraits(DialectProfile{c.dialect, c.options.extension}).isTimesTenExt && c.diagnostics.size() == errors)
      validateTimesTen(c, c.model.at(root - 1));
    if (traits.isVoltDb && c.diagnostics.size() == errors)
      validateVoltDb(c, root, script);
    if (traits.isPinot) {
      if (c.diagnostics.size() == errors) validatePinotRequest(c, root);
      if (c.diagnostics.size() != errors) script.endPinotRequest();
    }
    if (auto writes = lower.takeMySqlExpressionWrites()) {
      auto &query = c.model.queries.at(root - 1);
      if (query.ddl && query.ddl->object == ObjectKind::View)
        c.report(DiagnosticCode::InvalidQueryShape, writes->front().origin,
                 "a MySQL view definition cannot assign a user variable");
      query.mutExt().mysqlExpressionWrites = std::move(writes);
    }
    if (c.options.describeSelectArity && parsed.items.size() == 1 &&
        c.diagnostics.size() == errors)
      c.selectArity = lower.selectArity(root);
    if (traits.isTiDb && c.diagnostics.size() == errors)
      validateTiDbTtlAmount(c, c.model.at(root - 1));
    if (traits.isIoTDbTree && c.diagnostics.size() == errors)
      validateIoTDbTree(c, statement, c.model.at(root - 1));
    if (describeEmbedded && c.diagnostics.size() == errors) {
      auto &query = c.model.queries.at(root - 1);
      if (query.ext().sqlServerExecute)
        query.mutExt().sqlServerExecute->embeddedBatch = analyzeSqlServerDynamicBatch(c, query, &script, remainingEmbeddedBytes);
    }
    const bool observeOk = c.diagnostics.size() == errors;
    inferSqlTypes(c, bindingOrder, inferredQueries, inferredBindings);
    inferredQueries = c.model.queries.size();
    inferredBindings = bindingOrder.size();
    lower.refreshDerivedTableDefinition(root);
    if (observeOk)
      if (auto error = script.observe(c.model, root)) {
        c.report(error->code, error->range, error->message);
        if (error->code == DiagnosticCode::ResourceLimit)
          throw CompilationAborted{};
      }
  }
  validateModelSemantics(c, bindingOrder);
  if (traits.isSqlServer) validateSqlServerSwitchPartitions(c);
  if (traits.isQuestDb) validateQuestDbTimeJoins(c, bindingOrder);
  if (traits.isNativeDb2)
    validateDb2BusinessPortionTypes(c);
  if (c.options.extension == SqlExtension::FabricWarehouse)
    for (auto &query : c.model.queries) {
      checkStop(c);
      if (!query.source || !query.ddl || !query.ddl->fabricWarehouseTable) continue;
      auto source = lower.queryOutput(query.source);
      if (source) {
        validateFabricWarehouseTable(c, query, source.get());
        query.derivedTableDefinition = std::move(source);
      }
    }
  if (traits.isCouchbaseSql) validateCouchbaseInserts(c);
  if (traits.isNetezza) validateNetezzaTimeTravel(c);
  if (traits.isSnowflake) validateSnowflakeSnapshotTypes(c);
  if (traits.isNativeOracle || c.options.extension == SqlExtension::Dameng) {
    std::size_t visited = 0;
    for (const auto &query : c.model.queries) {
      if (query.context.localSymbols().empty() && query.context.routines.empty()) continue;
      std::optional<std::unordered_map<std::uint32_t, const SqlType *>> collectionKeys;
      const auto checkIndexType = [&](const SqlType &key, ExprId argument) {
        const auto &index = query.expressions.at(argument);
        if (incompatibleOracleCollectionKey(key, c.model.types.get(index.sqlType)))
          c.report(DiagnosticCode::InvalidQueryShape, index.origin,
                   "index expression is incompatible with the Oracle collection index type");
      };
      const auto checkIndex = [&](std::uint32_t receiver, ExprId argument) {
        if (!collectionKeys) {
          auto &keys = collectionKeys.emplace();
          for (const auto &symbol : query.context.localSymbols()) {
            if ((++visited & 255u) == 0) checkStop(c);
            if (symbol.oracleCollection)
              keys.try_emplace(symbol.symbol, &symbol.oracleCollection->index);
          }
        }
        const auto key = collectionKeys->find(receiver);
        if (key != collectionKeys->end()) checkIndexType(*key->second, argument);
      };
      for (const auto &value : query.expressions) {
        if ((++visited & 255u) == 0) checkStop(c);
        if (value.oracleOrEmpty().subscriptReceiver)
          checkIndexType(value.oracleOrEmpty().subscriptReceiver->index, value.operands.back());
        else if (value.oracleOrEmpty().collectionMethod && !value.operands.empty())
          checkIndex(value.localSymbol, value.operands.front());
        if (value.oracleOrEmpty().associativeIndex)
          for (const auto choice : value.operands) {
            const auto &element = query.expressions.at(choice);
            if (element.kind == ExprKind::OracleAssociativeChoice)
              checkIndexType(*value.oracleOrEmpty().associativeIndex, element.operands.front());
            else if (element.oracleOrEmpty().associativeIteration)
              validateOracleAssociativeIteration(c, query, element, value.oracleOrEmpty().associativeIndex.get());
          }
      }
      if (query.ext().oracleCollectionProcedure)
        for (auto argument : query.arguments) checkIndex(query.ext().oracleCollectionProcedure->receiver, argument);
    }
  }
  if (c.options.describeQueryOutput && c.model.roots.size() == 1 && c.diagnostics.empty())
    c.queryOutput = lower.queryOutput(c.model.roots.front());
  if (traits.isSqlServer && c.options.sqlServerResultAnalysis == SqlServerResultAnalysis::Batch &&
      c.diagnostics.empty())
    c.sqlServerBatch = lower.sqlServerBatchResults();
  lower.finishOutputUsage();
}

std::optional<TableDefinition> resolveQueryableSequenceRelation(
    const CatalogSnapshot *catalog,
    const NameResolutionContext &ctx,
    const std::vector<std::string> &name) {
  if (!catalog || name.empty() || name.size() > 3) return {};
  const auto traits = dialectSemanticTraits(ctx.dialect);
  if (!traits.isPostgres && !traits.isMariaDb) return {};
  if (traits.isPostgres) {
    const auto accept = [&](const std::string &db, const std::string &schema,
                            const std::string &obj, const std::string &) {
      if (!catalog->relationNameEquals(obj, name.back())) return false;
      if (name.size() == 3)
        return (db.empty() || catalog->relationNameEquals(db, name[0])) &&
               catalog->relationNameEquals(schema, name[1]);
      if (name.size() == 2)
        return catalog->relationNameEquals(schema, name[0]);
      if (!ctx.schema.empty() && catalog->relationNameEquals(schema, ctx.schema))
        return true;
      if (ctx.postgresSearchPath) {
        for (const auto &entry : *ctx.postgresSearchPath) {
          if (catalog->relationNameEquals(schema, entry.name)) return true;
        }
        return false;
      }
      return ctx.schema.empty();
    };
    const auto hits = catalog->matchingObjects(ctx, CatalogObjectKind::Sequence, 1, accept);
    if (hits.empty()) return {};
    TableDefinition def;
    def.database = hits.front().database;
    def.schema = hits.front().schema;
    def.name = hits.front().name;
    def.comment = hits.front().comment;
    def.kind = ObjectKind::Sequence;
    def.kindKnown = true;
    def.complete = false;
    def.arityKnown = false;
    def.columns = {
        {"last_value", ValueType::Integer},
        {"log_cnt", ValueType::Integer},
        {"is_called", ValueType::Boolean},
        {"sequence_name", ValueType::String},
        {"start_value", ValueType::Integer},
        {"increment_by", ValueType::Integer},
        {"max_value", ValueType::Integer},
        {"min_value", ValueType::Integer},
        {"cache_value", ValueType::Integer},
        {"is_cycled", ValueType::Boolean},
    };
    return def;
  }
  if (name.size() > 2) return {};
  const std::string owner = name.size() == 2 ? name[0] : ctx.database;
  const auto accept = [&](const std::string &db, const std::string &schema,
                          const std::string &obj, const std::string &) {
    if (!catalog->relationNameEquals(obj, name.back())) return false;
    return owner.empty() || catalog->relationNameEquals(db, owner) ||
           catalog->relationNameEquals(schema, owner);
  };
  const auto hits = catalog->matchingObjects(ctx, CatalogObjectKind::Sequence, 1, accept);
  if (hits.empty()) return {};
  TableDefinition def;
  def.database = hits.front().database;
  def.schema = hits.front().schema;
  def.name = hits.front().name;
  def.comment = hits.front().comment;
  def.kind = ObjectKind::Sequence;
  def.kindKnown = true;
  def.complete = true;
  def.arityKnown = true;
  def.columns = {
      {"next_not_cached_value", ValueType::Integer},
      {"minimum_value", ValueType::Integer},
      {"maximum_value", ValueType::Integer},
      {"start_value", ValueType::Integer},
      {"increment", ValueType::Integer},
      {"cache_size", ValueType::Integer},
      {"cycle_option", ValueType::Integer},
      {"cycle_count", ValueType::Integer},
  };
  return def;
}

std::optional<TableDefinition> resolveQueryableSynonymRelation(
    const CatalogSnapshot *catalog,
    const NameResolutionContext &ctx,
    const std::vector<std::string> &name) {
  if (!catalog || name.empty() || name.size() > 3) return {};
  const auto accept = [&](const std::string &db, const std::string &schema,
                          const std::string &obj, const std::string &) {
    if (!catalog->relationNameEquals(obj, name.back())) return false;
    if (name.size() == 3)
      return (db.empty() || catalog->relationNameEquals(db, name[0])) &&
             catalog->relationNameEquals(schema, name[1]);
    if (name.size() == 2)
      return catalog->relationNameEquals(schema, name[0]) ||
             (schema.empty() && catalog->relationNameEquals(db, name[0]));
    if (!ctx.schema.empty() && catalog->relationNameEquals(schema, ctx.schema))
      return true;
    if (catalog->relationNameEquals(schema, "PUBLIC"))
      return true;
    if (ctx.postgresSearchPath) {
      for (const auto &entry : *ctx.postgresSearchPath) {
        if (catalog->relationNameEquals(schema, entry.name)) return true;
      }
      return false;
    }
    return ctx.schema.empty() || schema.empty();
  };
  const auto hits = catalog->matchingObjects(ctx, CatalogObjectKind::Synonym, 1, accept);
  if (hits.empty()) return {};
  const auto &hit = hits.front();
  if (hit.oracleSynonym && !hit.oracleSynonym->remote && !hit.oracleSynonym->target.empty()) {
    std::vector<std::string> targetName;
    for (const auto &part : hit.oracleSynonym->target) {
      if (!part.empty()) targetName.push_back(part);
    }
    if (!targetName.empty() && targetName != name) {
      if (auto resolved = catalog->findTable(ctx, targetName)) return resolved;
      if (auto seq = resolveQueryableSequenceRelation(catalog, ctx, targetName)) return seq;
    }
  }
  TableDefinition def;
  def.database = hit.database;
  def.schema = hit.schema;
  def.name = hit.name;
  def.comment = hit.comment;
  def.kind = ObjectKind::Table;
  def.kindKnown = false;
  def.complete = false;
  def.arityKnown = false;
  return def;
}
} // namespace quesail::sql::compiler
