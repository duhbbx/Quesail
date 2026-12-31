#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"
#include "postgres_type_metadata.hpp"
#include "sqlserver_type_metadata.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <unordered_set>
#include <utility>
namespace quesail {
sql::compiler::ServerVersionOptions compilerVersionsWithMetadata(
    sql::compiler::ServerVersionOptions versions, DatabaseKind kind, const QString &database,
    const MetadataSnapshotPtr &snapshot) {
  if (!snapshot || (snapshot->driver != kind && !isGenericJdbc(snapshot->driver)) ||
      snapshot->database != database || !snapshot->usable())
    return versions;
  if (kind == DatabaseKind::SQLServer) {
    if (!versions.sqlServerCompatibilityLevel)
      versions.sqlServerCompatibilityLevel = snapshot->sqlServerCompatibilityLevel;
    if (!versions.sqlServerCaseSensitiveIdentifiers)
      versions.sqlServerCaseSensitiveIdentifiers = snapshot->caseSensitive;
  } else if (kind == DatabaseKind::Db2) {
    if (!versions.db2Aggregates.largeAggregation)
      versions.db2Aggregates.largeAggregation = snapshot->db2Aggregates.largeAggregation;
    if (!versions.db2Aggregates.decimalMode)
      versions.db2Aggregates.decimalMode = snapshot->db2Aggregates.decimalMode;
  } else if (kind == DatabaseKind::H2 || kind == DatabaseKind::Trino || kind == DatabaseKind::Firebird ||
             kind == DatabaseKind::OpenGauss || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || kind == DatabaseKind::Exasol ||
             isDistributedPostgres(kind)) {
    if (kind == DatabaseKind::OpenGauss && !versions.openGaussMode)
      versions.openGaussMode = snapshot->openGaussMode;
    auto &selected = kind == DatabaseKind::OpenGauss ? versions.openGaussVersion : versions.nativeProductVersion;
    if (!selected || !selected->minor) {
      const auto actual = snapshot->compilerVersion ? snapshot->compilerVersion->release :
          compilerProductVersion(kind, snapshot->serverVersion);
      if (actual && (!selected || selected->major == actual->major)) selected = actual;
    }
  }
  return versions;
}
namespace {
std::optional<sql::compiler::Dialect> compilerDialect(DatabaseKind kind) {
  return compilerDialectFor(kind);
}
std::string indexKey(const std::string &kind, const std::string &schema,
                     const std::string &name) {
  return kind + std::to_string(schema.size()) + ":" + schema +
         std::to_string(name.size()) + ":" + name;
}
std::string packagedRoutineKey(const std::string &kind, const std::string &schema,
                               const std::string &package, const std::string &member) {
  return indexKey(kind, schema, indexKey("package", package, member));
}
bool ascii(std::string_view name) {
  for (unsigned char c : name)
    if (c >= 128)
      return false;
  return true;
}
std::string folded(std::string value) {
  for (auto &c : value)
    if (c >= 'A' && c <= 'Z')
      c += 32;
  return value;
}
sql::compiler::ValueType valueType(const QString &text, DatabaseKind kind) {
  using namespace sql::compiler;
  auto type = text.trimmed();
  // Do not match type fragments: point/interval are not integer types, and
  // an array of integers is not a scalar integer.
  if (type.contains('[') || type.contains(']'))
    return ValueType::Unknown;
  const auto parameters = type.indexOf('(');
  if (parameters >= 0)
    type = type.left(parameters).trimmed();
  // A widthless integer can have both suffixes. Strip from right to left
  // only for this coarse category fallback, keeping native type facts intact.
  for (const auto &suffix :
       {QStringLiteral(" zerofill"), QStringLiteral(" unsigned")})
    if (type.endsWith(suffix, Qt::CaseInsensitive))
      type = type.left(type.size() - suffix.size()).trimmed();
  return typeCategory({type.trimmed().toStdString()},
                      compilerDialect(kind).value_or(Dialect::PostgreSQL));
}
} // namespace
void prepareMetadataTypeFacts(MetadataSnapshot &snapshot,const Cancellation &cancel) {
  snapshot.lookup.reset();
  snapshot.typeFacts.clear();
  snapshot.compilerVersion.reset();
  if (snapshot.driver == DatabaseKind::H2 || snapshot.driver == DatabaseKind::Trino ||
      snapshot.driver == DatabaseKind::Firebird ||
      snapshot.driver == DatabaseKind::OpenGauss || isDistributedPostgres(snapshot.driver))
    snapshot.compilerVersion = MetadataProductVersion{compilerProductVersion(snapshot.driver, snapshot.serverVersion)};
  const auto profile = compilerProfileFor(snapshot.driver);
  if (!profile) return;
  std::set<std::string> attempted;
  std::size_t bytes = 0;
  const auto prepare = [&](const QString &nativeType) {
    if (cancel && cancel->load()) return false;
    const auto name = nativeType.toStdString();
    if (name.empty() || name.size() > 4096 || attempted.count(name)) return true;
    if (attempted.size() >= 512) return false;
    attempted.insert(name);
    try {
      if (auto type = sql::compiler::catalogTypeFromText(*profile, name)) {
        sql::compiler::TypeContext measure;
        measure.intern(*type);
        bytes += 2 * name.size() + measure.accountedBytes();
        if (bytes > 2 * 1024 * 1024) return false;
        snapshot.typeFacts.emplace(name, std::move(*type));
      }
    } catch (const std::exception &) { /* Optional type enrichment never disables names/columns. */ }
    return true;
  };
  for (const auto &object : snapshot.objects)
    for (const auto &column : object.columns)
      if (!prepare(column.type)) return;
  for (const auto &object : snapshot.objects)
    for (const auto &column : object.resultColumns)
      if (!prepare(column.type)) return;
  // Table/parameter types have priority within the same bounded dictionary.
  for (const auto &object : snapshot.objects)
    if ((object.kind == "function" || object.kind == "package_function") && !prepare(object.type)) return;
}
using PgCatalogFormals = std::vector<sql::compiler::RoutineFormalParameter>;

// PostgreSQL function identity excludes OUT slots. The order in metadata is
// declaration order, but defaults are counted from the final input slot.
static std::shared_ptr<const PgCatalogFormals> pgCatalogFormals(const MetadataObject &object,
                                                               bool procedure) {
  if (object.minArgs < 0 || object.maxArgs < object.minArgs || object.maxArgs > object.columns.size())
    return {};
  auto formals = std::make_shared<PgCatalogFormals>();
  formals->reserve(std::size_t(object.maxArgs));
  int defaults = std::max(0, object.maxArgs - object.minArgs - int(object.variadic));
  for (auto column = object.columns.crbegin(); column != object.columns.crend(); ++column) {
    if (!procedure && !column->input) continue;
    if (formals->size() == std::size_t(object.maxArgs)) return {};
    const bool trailingDefault = column->input && !column->variadic && defaults > 0;
    if (trailingDefault) --defaults;
    formals->push_back({column->name.toStdString(), column->hasDefault || trailingDefault, column->variadic,
                        true, column->type.toStdString(), !column->input});
  }
  if (formals->size() != std::size_t(object.maxArgs) || defaults) return {};
  std::reverse(formals->begin(), formals->end());
  return formals;
}

struct MetadataLookupIndex {
  QVector<MetadataObject> objects;
  DatabaseKind driver;
  bool caseSensitive;
  std::map<std::string,std::shared_ptr<const sql::compiler::SqlType>> types;
  // Distinct completion spellings shared by readers of this snapshot.
  // Preserve snapshot order without revisiting every routine, index and
  // other non-relation object on each completion keystroke.
  std::vector<int> relationRows, functionRows, procedureRows;
  // A bounded prefix aligned with relationRows. Keep the original UTF-8
  // spelling (not the normalized lookup key) for incremental OLAP searches.
  // Never cache a context-dependent fallback catalog or any column data.
  struct RelationSpelling {
    std::string database, schema, name;
  };
  std::vector<RelationSpelling> olapSpellings;
  std::unordered_map<std::size_t, std::shared_ptr<const PgCatalogFormals>> pgFunctionInputs;
  std::unordered_map<std::string, std::vector<int>> objectRows;
  std::vector<std::string> databaseNames, schemaNames;
  // A schema descriptor alone says nothing about enumeration of its relations.
  std::set<std::string> relationOwners;
  // A table alias almost never names a package, schema or sequence. Keep
  // this distinct set with the immutable index, not in each completion task.
  std::unordered_set<std::string> oracleMemberPrefixes;
  std::unordered_map<std::string,std::vector<std::size_t>> names;
  std::unordered_map<std::string,std::vector<std::size_t>> relationObjects;
  std::unordered_map<std::size_t, std::shared_ptr<const sql::compiler::PostgresTypeDefinition>> postgresTypes;
  std::unordered_map<std::size_t, std::shared_ptr<const sql::compiler::TableDefinition>> sqlServerTableTypes;
};
static bool isMySqlInformationSchema(DatabaseKind driver, std::string_view database) {
  return isMySqlFamily(driver) && folded(std::string(database)) == "information_schema";
}
static bool effectiveCaseSensitive(const MetadataSnapshot &snapshot) {
  return snapshot.caseSensitive &&
         !isMySqlInformationSchema(snapshot.driver, snapshot.database.toStdString());
}
static bool matchesSnapshot(const std::shared_ptr<const MetadataLookupIndex> &index,
                            const MetadataSnapshot &snapshot) {
  return index && index->driver == snapshot.driver && index->caseSensitive == effectiveCaseSensitive(snapshot) &&
         index->objects.constData() == snapshot.objects.constData() &&
         index->objects.size() == snapshot.objects.size();
}

std::optional<MetadataObject> MetadataCatalog::exactCachedRelation(
    const MetadataSnapshot &snapshot, const QStringList &owners, const QString &name) {
  if (snapshot.invalidated || owners.isEmpty() || name.isEmpty()) return {};
  // Hover runs on the GUI thread. Reuse a published index but never build
  // type facts or a full catalog index in response to a pointer movement.
  const auto index = std::atomic_load(&snapshot.lookup.index_);
  const MetadataObject *hit = nullptr;
  bool ambiguous = false;
  auto best = owners.size();
  const auto consider = [&](const MetadataObject &object) {
    if (object.name != name || !object.packageName.isEmpty() ||
        (!object.database.isEmpty() && object.database != snapshot.database) ||
        (object.kind != "table" && object.kind != "view" && object.kind != "materializedView")) return;
    const auto rank = owners.indexOf(object.schema);
    if (rank < 0 || rank > best) return;
    ambiguous = rank == best;
    best = rank;
    hit = &object;
  };
  if (effectiveCaseSensitive(snapshot) && matchesSnapshot(index, snapshot)) {
    const auto key = name.toStdString();
    for (const auto &owner : owners) {
      const auto it = index->names.find(indexKey("table", owner.toStdString(), key));
      if (it == index->names.end()) continue;
      for (const auto row : it->second) consider(snapshot.objects.at(int(row)));
      if (hit) break;
    }
  } else {
    for (const auto &object : snapshot.objects) consider(object);
  }
  if (!hit || ambiguous) return {};
  return *hit;
}

std::optional<MetadataObject> MetadataCatalog::exactCachedRelation(
    const MetadataSnapshot &primary, const QVector<MetadataSnapshotPtr> &related,
    const QStringList &owners, const QString &name, bool explicitSchema) {
  if (auto direct = exactCachedRelation(primary, owners, name))
    return direct;
  if (primary.invalidated || name.isEmpty() || related.isEmpty())
    return {};
  const auto findCaseInsensitive = [](const MetadataSnapshot &snap, const QString &owner,
                                      const QString &target) -> std::optional<MetadataObject> {
    const MetadataObject *hit = nullptr;
    bool ambiguous = false;
    for (const auto &obj : snap.objects) {
      if (!obj.packageName.isEmpty() ||
          (!obj.database.isEmpty() && obj.database != snap.database) ||
          (obj.kind != "table" && obj.kind != "view" && obj.kind != "materializedView"))
        continue;
      if (obj.schema.compare(owner, Qt::CaseInsensitive) != 0 ||
          obj.name.compare(target, Qt::CaseInsensitive) != 0)
        continue;
      if (hit) { ambiguous = true; break; }
      hit = &obj;
    }
    if (!hit || ambiguous) return {};
    return *hit;
  };
  for (const auto &peer : related) {
    if (!peer || peer->invalidated || peer->driver != primary.driver ||
        peer->profileId != primary.profileId || peer->identity != primary.identity)
      continue;
    if (explicitSchema) {
      if (peer->database != primary.database) {
        const bool fold = !effectiveCaseSensitive(*peer) ||
                          isMySqlInformationSchema(peer->driver, peer->database.toStdString());
        const bool matchDb = std::any_of(owners.cbegin(), owners.cend(), [&](const QString &o) {
          return o.compare(peer->database, fold ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
        });
        if (!matchDb) continue;
        if (auto hit = exactCachedRelation(*peer, {peer->database}, name)) return hit;
        if (fold) {
          if (auto hit = findCaseInsensitive(*peer, peer->database, name)) return hit;
        }
        continue;
      }
      if (!peer->isSystemSchemaSnapshot()) continue;
      const bool matchSchema = std::any_of(owners.cbegin(), owners.cend(), [&](const QString &o) {
        return o.compare(peer->schema, Qt::CaseInsensitive) == 0;
      });
      if (!matchSchema) continue;
      if (auto hit = exactCachedRelation(*peer, {peer->schema}, name)) return hit;
      if (!effectiveCaseSensitive(*peer) || peer->driver == DatabaseKind::Dameng) {
        if (auto hit = findCaseInsensitive(*peer, peer->schema, name)) return hit;
      }
    } else if (peer->database == primary.database && peer->isSystemSchemaSnapshot() &&
               (peer->driver == DatabaseKind::Dameng || usesOracleSql(peer->driver)) &&
               peer->schema.compare(QLatin1String("SYS"), Qt::CaseInsensitive) == 0 &&
               isUnqualifiedSystemRelationName(primary.driver, name)) {
      if (auto hit = exactCachedRelation(*peer, {peer->schema}, name)) return hit;
      if (auto hit = findCaseInsensitive(*peer, peer->schema, name)) return hit;
    }
  }
  return {};
}

MetadataCatalog::MetadataCatalog(MetadataSnapshotPtr snapshot, QVector<MetadataSnapshotPtr> related)
    : snapshot_(std::move(snapshot)), related_(std::move(related)) {
  if (!snapshot_ || snapshot_->invalidated)
    return;
  lookup_=std::atomic_load(&snapshot_->lookup.index_);
  if (matchesSnapshot(lookup_, *snapshot_)) return;
  auto lookup=std::make_shared<MetadataLookupIndex>();
  // Sharing the Qt array keeps its identity alive. Editing the snapshot
  // before republication detaches it, so a new reader sees a new index.
  lookup->objects=snapshot_->objects;
  lookup->driver=snapshot_->driver;
  lookup->caseSensitive=effectiveCaseSensitive(*snapshot_);
  for (const auto &type:snapshot_->typeFacts)
    lookup->types.emplace(type.first,std::make_shared<const sql::compiler::SqlType>(type.second));
  const bool sqlServer = snapshot_->driver == DatabaseKind::SQLServer;
  const bool olap = isAnalyticalMySql(snapshot_->driver);
  const bool peers = sqlServer || olap || isMySqlFamily(snapshot_->driver);
  std::set<std::string> databases, schemas;
  // Completion and exact lookup share the same immutable descriptors. Bound
  // the optional index independently of the metadata snapshot. Larger lists
  // keep name-only suggestions and construct formals on exact lookup.
  std::size_t pgInputBudget = 4 * 1024 * 1024;
  std::size_t spellingBudget = olap ? 4 * 1024 * 1024 : 0;
  lookup->names.reserve(std::size_t(snapshot_->objects.size()));
  for (int i = 0; i < snapshot_->objects.size(); ++i) {
    const auto &o = snapshot_->objects[i];
    const auto kind = o.kind == "view" || o.kind=="materializedView" ? "table" : o.kind.toStdString();
    if (kind == "table") lookup->relationRows.push_back(i);
    else if (kind == "function" || kind == "package_function") lookup->functionRows.push_back(i);
    else if (kind == "procedure" || kind == "package_procedure") lookup->procedureRows.push_back(i);
    else lookup->objectRows[kind].push_back(i);
    if (kind == "function" && usesNativePostgres(snapshot_->driver) && pgInputBudget &&
        o.maxArgs > 0 && o.maxArgs <= 100 && o.columns.size() <= 128) {
      std::size_t charge = 128 + std::size_t(o.maxArgs) * sizeof(sql::compiler::RoutineFormalParameter);
      for (const auto &column : o.columns) {
        if (!column.input) continue;
        if (column.name.size() > 256 || column.type.size() > 256) {
          charge = pgInputBudget + 1;
          break;
        }
        charge += 3 * std::size_t(column.name.size() + column.type.size());
      }
      if (charge <= pgInputBudget) {
        if (auto formals = pgCatalogFormals(o, false)) {
          lookup->pgFunctionInputs.emplace(std::size_t(i), std::move(formals));
          pgInputBudget -= charge;
        }
      }
    }
    if (peers && kind == "database" && !o.name.isEmpty()) {
      const auto name = o.name.toStdString();
      if (databases.insert(name).second) lookup->databaseNames.push_back(name);
    }
    const auto rawSchema = o.schema.toStdString();
    if (usesOracleSql(snapshot_->driver) &&
        (kind == "function" || kind == "package_function" || kind == "procedure" ||
         kind == "package_procedure" || kind == "sequence")) {
      if (!rawSchema.empty()) lookup->oracleMemberPrefixes.insert(folded(rawSchema));
      if (!o.packageName.isEmpty()) lookup->oracleMemberPrefixes.insert(folded(o.packageName.toStdString()));
      if (kind == "sequence") lookup->oracleMemberPrefixes.insert(folded(o.name.toStdString()));
    }
    if (kind == "table" && (usesNativePostgres(snapshot_->driver) || snapshot_->driver == DatabaseKind::Db2))
      lookup->relationOwners.insert(rawSchema);
    if ((sqlServer || olap) && (kind == "schema" || kind == "table" || kind == "function" || kind == "procedure") &&
        (o.database.isEmpty() || o.database == snapshot_->database)) {
      const auto &owner = kind == "schema" ? o.name.toStdString() : rawSchema;
      if (!owner.empty() && schemas.insert(owner).second) lookup->schemaNames.push_back(owner);
    }
    const auto schema = normalized(rawSchema);
    const auto rawName = o.name.toStdString();
    if (spellingBudget && kind == "table") {
      const auto database = o.database.toStdString();
      const auto charge = 2 * sizeof(MetadataLookupIndex::RelationSpelling) + 64 +
                          database.size() + rawSchema.size() + rawName.size();
      if (charge <= spellingBudget) {
        lookup->olapSpellings.push_back({database, rawSchema, rawName});
        spellingBudget -= charge;
      } else {
        // Stop at the first miss so positions remain valid without a map.
        spellingBudget = 0;
      }
    }
    const auto name = kind != "table" && kind != "sequence" && isMySqlFamily(snapshot_->driver)
        ? folded(rawName) : normalized(rawName);
    const auto key = o.packageName.isEmpty() ? indexKey(kind, schema, name)
        : packagedRoutineKey(kind, schema, normalized(o.packageName.toStdString()), name);
    lookup->names[key].push_back(std::size_t(i));
    if ((kind == "index" || kind == "statistic") && !o.type.isEmpty())
      lookup->relationObjects[indexKey(kind, schema, normalized(o.type.toStdString()))].push_back(std::size_t(i));
    if (!snapshot_->verified || kind != "type") continue;
    using namespace sql::compiler;
    if (lookup->driver == DatabaseKind::SQLServer && o.type == metadata_detail::sqlServerTableType) {
      auto table = std::make_shared<TableDefinition>();
      table->kind = ObjectKind::Type;
      table->database = o.database.toStdString();
      table->schema = o.schema.toStdString();
      table->name = o.name.toStdString();
      table->complete = table->arityKnown = !o.columns.isEmpty();
      table->columns.reserve(o.columns.size());
      for (const auto &column : o.columns) {
        ColumnDefinition field{column.name.toStdString(), valueType(column.type, lookup->driver)};
        if (const auto type = lookup->types.find(column.type.toStdString()); type != lookup->types.end()) {
          auto fact = std::make_shared<SqlType>(*type->second);
          if (column.mode == metadata_detail::sqlServerTableTypeNotNull)
            fact->nullability = Nullability::NotNull;
          else if (column.mode == metadata_detail::sqlServerTableTypeNullable)
            fact->nullability = Nullability::Nullable;
          field.sqlType = std::move(fact);
        }
        field.nonNullKnown = column.mode == metadata_detail::sqlServerTableTypeNotNull;
        table->columns.push_back(std::move(field));
      }
      lookup->sqlServerTableTypes.emplace(i, std::move(table));
    } else if (o.type == metadata_detail::postgresComposite) {
      auto record = std::make_shared<TableDefinition>();
      record->kind = ObjectKind::Type;
      record->database = o.database.toStdString();
      record->schema = o.schema.toStdString();
      record->name = o.name.toStdString();
      record->columns.reserve(o.columns.size());
      for (const auto &column : o.columns) {
        ColumnDefinition field{column.name.toStdString(), valueType(column.type, snapshot_->driver)};
        if (const auto type = lookup->types.find(column.type.toStdString()); type != lookup->types.end())
          field.sqlType = type->second;
        record->columns.push_back(std::move(field));
      }
      auto type = std::make_shared<PostgresTypeDefinition>();
      type->composite = std::move(record);
      lookup->postgresTypes.emplace(i, std::move(type));
    } else if (o.type == metadata_detail::postgresEnum) {
      auto labels = std::make_shared<std::vector<PostgresEnumLabel>>();
      labels->reserve(o.columns.size());
      auto type = std::make_shared<PostgresTypeDefinition>();
      type->enumValues.reserve(o.columns.size());
      for (const auto &column : o.columns) {
        labels->push_back({column.name.toStdString(), {}});
        type->enumValues.insert(labels->back().value);
      }
      type->enumeration = std::move(labels);
      lookup->postgresTypes.emplace(i, std::move(type));
    }
  }
  if (usesNativePostgres(snapshot_->driver)) {
    if (auto it = lookup->objectRows.find("type"); it != lookup->objectRows.end()) {
      std::unordered_set<std::size_t> pruned;
      for (int rowIdx : it->second) {
        const auto &o = snapshot_->objects.at(rowIdx);
        if (!o.type.isEmpty()) continue;
        const auto sc = normalized(o.schema.toStdString()), nm = normalized(o.name.toStdString());
        if (lookup->names.count(indexKey("table", sc, nm)) || lookup->names.count(indexKey("sequence", sc, nm)))
          pruned.insert(std::size_t(rowIdx));
      }
      if (!pruned.empty()) {
        auto drop = [&](auto &ids) { ids.erase(std::remove_if(ids.begin(), ids.end(), [&](auto id) { return pruned.count(std::size_t(id)) > 0; }), ids.end()); };
        drop(it->second);
        for (auto nit = lookup->names.begin(); nit != lookup->names.end(); ) {
          if (nit->first.compare(0, 4, "type") == 0) drop(nit->second);
          nit = nit->second.empty() ? lookup->names.erase(nit) : std::next(nit);
        }
      }
    }
  }
  // Publish the entire immutable index together. Concurrent workers use
  // the one that wins publication and never observe partially built names.
  std::shared_ptr<const MetadataLookupIndex> built=std::move(lookup);
  if (!std::atomic_compare_exchange_strong(&snapshot_->lookup.index_,&lookup_,built) && matchesSnapshot(lookup_, *snapshot_))
    return;
  lookup_=std::move(built);
}
// USE and database-qualified routines can move the active context to a
// related snapshot. An explicit reference can still point back to the editor.
static const std::string &lookupDatabase(const sql::compiler::NameResolutionContext &ctx,
                                         const std::vector<std::string> &name) {
  if ((sql::compiler::isMySqlDialect(ctx.dialect) && !ctx.separateMySqlSchema && name.size() == 2) ||
      ((ctx.dialect == sql::compiler::Dialect::SQLServer || ctx.olapCatalogs) && name.size() == 3))
    return name.front();
  return ctx.database;
}
static bool compatibleSnapshot(const MetadataSnapshotPtr &current, const MetadataSnapshotPtr &candidate) {
  return candidate && !candidate->invalidated &&
         (!current || (current->profileId == candidate->profileId && current->identity == candidate->identity &&
                       current->driver == candidate->driver));
}
// MySQL lower_case_table_names applies to database qualifiers as well as
// tables. A SQL Server database collation does not tell us the server collation.
static bool matchesDatabase(const MetadataSnapshot &snapshot, std::string_view requested,
                            bool allowFolding = true) {
  const auto stored = snapshot.database.toStdString();
  const bool foldInfoSchema = isMySqlInformationSchema(snapshot.driver, stored);
  return requested == stored ||
         (((allowFolding && !effectiveCaseSensitive(snapshot) && isMySqlFamily(snapshot.driver)) || foldInfoSchema) &&
          folded(std::string(requested)) == folded(stored));
}
MetadataSnapshotPtr MetadataCatalog::relatedSnapshot(std::string_view database) const {
  if (database.empty() || (snapshot_ && matchesDatabase(*snapshot_, database)))
    return {};
  for (const auto &alternate : related_)
    if (compatibleSnapshot(snapshot_, alternate) &&
        matchesDatabase(*alternate, database, snapshot_ && !snapshot_->caseSensitive))
      return alternate;
  return {};
}
MetadataSnapshotPtr MetadataCatalog::relatedSystemSchemaSnapshot(std::string_view schema) const {
  if (!snapshot_ || schema.empty()) return {};
  const auto want = QString::fromUtf8(schema.data(), int(schema.size()));
  if (snapshot_->isSystemSchemaSnapshot() &&
      snapshot_->schema.compare(want, Qt::CaseInsensitive) == 0)
    return {};
  for (const auto &candidate : related_) {
    if (!compatibleSnapshot(snapshot_, candidate) || !candidate->isSystemSchemaSnapshot())
      continue;
    if (candidate->database != snapshot_->database) continue;
    if (candidate->schema.compare(want, Qt::CaseInsensitive) == 0)
      return candidate;
  }
  return {};
}
MetadataSnapshotPtr MetadataCatalog::defaultUnqualifiedSystemSnapshot() const {
  if (!snapshot_) return {};
  if (snapshot_->driver != DatabaseKind::Dameng && !usesOracleSql(snapshot_->driver))
    return {};
  if (snapshot_->isSystemSchemaSnapshot()) return {};
  return relatedSystemSchemaSnapshot("SYS");
}
MetadataSnapshotPtr MetadataCatalog::relatedSnapshot(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (isMySqlDialect(ctx.dialect) && !ctx.separateMySqlSchema && (name.size() == 1 || name.size() == 2))
    return relatedSnapshot(lookupDatabase(ctx, name));
  if ((ctx.dialect == Dialect::SQLServer || ctx.olapCatalogs) && !name.empty() && name.size() <= 3) {
    if (auto byDb = relatedSnapshot(lookupDatabase(ctx, name)))
      return byDb;
  }
  if (ctx.dialect == Dialect::Informix)
    return relatedSnapshot(ctx.database);
  if (snapshot_ && !name.empty() &&
      (name.size() == 2 || (name.size() == 3 && matchesDatabase(*snapshot_, name.front())))) {
    if (auto bySchema = relatedSystemSchemaSnapshot(name[name.size() - 2]))
      return bySchema;
  }
  return {};
}
const std::vector<std::size_t> *MetadataCatalog::relationObjectsFor(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    const std::string &kind) const {
  if (!lookup_ || !current()) return nullptr;
  for (const auto &schema : resolvedSchemas(ctx, name)) {
    const auto schemaKey = normalized(schema);
    const auto tableKey = normalized(name.back());
    const auto relation = lookup_->names.find(indexKey("table", schemaKey, tableKey));
    if (relation == lookup_->names.end()) continue;
    const auto &object = snapshot_->objects[int(relation->second.front())];
    if (object.kind != "table" && !(snapshot_->driver == DatabaseKind::SQLServer && object.kind == "view") &&
        !(snapshot_->driver == DatabaseKind::StarRocks && kind == "index" && object.kind == "materializedView")) break;
    const auto found = lookup_->relationObjects.find(indexKey(kind, schemaKey, tableKey));
    return found == lookup_->relationObjects.end() ? nullptr : &found->second;
  }
  return nullptr;
}
std::vector<std::string> MetadataCatalog::listTableIndexes(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    std::size_t limit) const {
  return matchingTableObjects(ctx, name, sql::compiler::CatalogObjectKind::Index, limit, {});
}
std::vector<std::string> MetadataCatalog::listTableStatistics(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    std::size_t limit) const {
  return matchingTableObjects(ctx, name, sql::compiler::CatalogObjectKind::Statistic, limit, {});
}
std::vector<std::string> MetadataCatalog::matchingTableObjects(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name,
    sql::compiler::CatalogObjectKind kind, std::size_t limit,
    const sql::compiler::TableObjectNameFilter &accept) const {
  using sql::compiler::CatalogObjectKind;
  if (!limit || (kind != CatalogObjectKind::Index && kind != CatalogObjectKind::Statistic)) return {};
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).matchingTableObjects(scope, name, kind, limit, accept);
  }
  std::vector<std::string> objects;
  const auto type = kind == CatalogObjectKind::Index ? "index" : "statistic";
  if (const auto *ids = relationObjectsFor(ctx, name, type))
    for (const auto id : *ids) {
      auto candidate = snapshot_->objects[int(id)].name.toStdString();
      if (accept && !accept(candidate)) continue;
      objects.push_back(std::move(candidate));
      if (objects.size() == limit) break;
    }
  return objects;
}
std::vector<std::string> MetadataCatalog::tableIndexKeys(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name, std::string_view index) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).tableIndexKeys(scope, name, index);
  }
  if (const auto *ids = relationObjectsFor(ctx, name, "index"))
    for (const auto id : *ids) {
      const auto &object = snapshot_->objects[int(id)];
      if (!columnNameEquals(object.name.toStdString(), index)) continue;
      std::vector<std::string> keys;
      for (const auto &column : object.columns) {
        if (column.ordinal != int(keys.size()) + 1 || column.name.isEmpty()) return {};
        keys.push_back(column.name.toStdString());
      }
      return keys;
    }
  return {};
}
std::vector<std::string> MetadataCatalog::matchingNamespaces(
    const sql::compiler::NameResolutionContext &ctx, sql::compiler::CatalogObjectKind kind,
    std::size_t limit, const sql::compiler::NamespaceNameFilter &accept) const {
  using namespace sql::compiler;
  const bool databases = kind == CatalogObjectKind::Database;
  if (!limit || (!databases && kind != CatalogObjectKind::Schema)) return {};
  if (ctx.dialect != Dialect::SQLServer && !ctx.olapCatalogs &&
      !(databases && isMySqlDialect(ctx.dialect) && !ctx.separateMySqlSchema)) {
    auto out = CatalogSnapshot::matchingNamespaces(ctx, kind, limit, accept);
    if (kind == CatalogObjectKind::Schema && snapshot_ && !snapshot_->invalidated && !related_.isEmpty()) {
      std::set<std::string> seen(out.begin(), out.end());
      for (const auto &peer : related_) {
        if (out.size() >= limit) break;
        if (!compatibleSnapshot(snapshot_, peer) || !peer->isSystemSchemaSnapshot() ||
            peer->database != snapshot_->database) continue;
        const auto name = peer->schema.toStdString();
        if (!name.empty() && (!accept || accept(name)) && seen.insert(name).second)
          out.push_back(name);
      }
    }
    return out;
  }
  // While the active snapshot is pending, the editor may already have
  // sibling snapshots. Only expose an unambiguous connection identity.
  auto identity = snapshot_;
  if (!identity) {
    for (const auto &peer : related_) {
      if (!peer || peer->invalidated) continue;
      if (!compatibleSnapshot(identity, peer)) return {};
      if (!identity) identity = peer;
    }
  }
  if (!identity) return {};
  // A compatible SQL frontend can be supplied by other native and JDBC
  // drivers. Preserve their own catalog semantics without inferring peers.
  if (ctx.dialect == Dialect::SQLServer ? identity->driver != DatabaseKind::SQLServer
                                       : !isMySqlFamily(identity->driver) &&
                                         !(ctx.olapCatalogs && isAnalyticalMySql(identity->driver)))
    return CatalogSnapshot::matchingNamespaces(ctx, kind, limit, accept);
  const bool active = snapshot_ && !snapshot_->invalidated && lookup_;
  if (!databases && (!active || !matchesDatabase(*snapshot_, ctx.database))) {
    // Never substitute the active database's schemas for a missing peer.
    const auto peer = relatedSnapshot(ctx.database);
    if (!peer) return {};
    return MetadataCatalog(peer).matchingNamespaces(ctx, kind, limit, accept);
  }
  std::vector<std::string> names;
  std::set<std::string> seen;
  const auto offer = [&](const std::string &name) {
    if (names.size() < limit && !name.empty() && !seen.count(name) &&
        (!accept || accept(name)) && seen.insert(name).second)
      names.push_back(name);
  };
  const bool discoverCatalogs = databases && ctx.olapCatalogs && ctx.separateMySqlSchema &&
                                ctx.database.empty() && isAnalyticalMySql(identity->driver);
  if (active) {
    if (databases) {
      const auto current = snapshot_->database.toStdString();
      // Owner spellings are distinct. Two or more guarantee at least
      // one non-legacy owner without scanning the cache per keystroke.
      const auto &owners = lookup_->schemaNames;
      if (!discoverCatalogs || owners.size() > 1 || (!owners.empty() && owners.front() != current))
        offer(current);
    }
    // On an OLAP catalog snapshot, database records name the children
    // of the catalog. They must not become peer catalog suggestions.
    const bool olap = ctx.olapCatalogs && ctx.separateMySqlSchema && isAnalyticalMySql(identity->driver);
    if (olap && !databases) {
      for (const auto &name : lookup_->databaseNames) {
        if (names.size() == limit) break;
        offer(name);
      }
    }
    if (!olap || !databases) {
      for (const auto &name : databases ? lookup_->databaseNames : lookup_->schemaNames) {
        if (names.size() == limit) break;
        offer(name);
      }
    }
  }
  // Peer names are sufficient. Do not build indexes for every database
  // just to serve a qualifier completion on the active connection.
  if (databases && !discoverCatalogs) {
    for (const auto &peer : related_) {
      if (names.size() == limit) break;
      if (compatibleSnapshot(identity, peer)) offer(peer->database.toStdString());
    }
  } else if (!databases && identity && !related_.isEmpty()) {
    for (const auto &peer : related_) {
      if (names.size() == limit) break;
      if (compatibleSnapshot(identity, peer) && peer->isSystemSchemaSnapshot() &&
          peer->database == identity->database)
        offer(peer->schema.toStdString());
    }
  }
  return names;
}
std::vector<sql::compiler::CatalogObjectDefinition>
MetadataCatalog::listObjects(const sql::compiler::NameResolutionContext &ctx,
    sql::compiler::CatalogObjectKind kind,std::size_t limit) const {
  return matchingObjects(ctx, kind, limit, {});
}
std::vector<sql::compiler::CatalogObjectDefinition>
MetadataCatalog::matchingObjects(const sql::compiler::NameResolutionContext &ctx,
    sql::compiler::CatalogObjectKind kind, std::size_t limit,
    const sql::compiler::CatalogObjectNameFilter &accept) const {
  if (!limit) return {};
  using K=sql::compiler::CatalogObjectKind;
  const bool peerDatabases = kind == K::Database &&
      ((sql::compiler::isMySqlDialect(ctx.dialect) && !ctx.separateMySqlSchema) ||
       ctx.dialect == sql::compiler::Dialect::SQLServer);
  if (auto alternate = relatedSnapshot(ctx.database)) {
    // USE changes the active database, but the original and its peers
    // remain valid qualifiers for the next statement.
    if (peerDatabases) {
      auto peers = related_;
      peers.prepend(snapshot_);
      return MetadataCatalog(std::move(alternate), std::move(peers)).matchingObjects(ctx, kind, limit, accept);
    }
    return MetadataCatalog(std::move(alternate)).matchingObjects(ctx, kind, limit, accept);
  }
  static const std::map<K,std::string> kinds={{K::Database,"database"},{K::Schema,"schema"},{K::Index,"index"},
    {K::Sequence,"sequence"},{K::Trigger,"trigger"},{K::Type,"type"},{K::Synonym,"synonym"},
    {K::Package,"package"},{K::Event,"event"},{K::Statistic,"statistic"},{K::DatabaseLink,"databaseLink"},
    {K::ForeignDataWrapper,"foreignDataWrapper"},{K::ForeignServer,"foreignServer"},{K::EventTrigger,"eventTrigger"},
    {K::TableGroup,"tableGroup"},{K::Role,"role"},{K::MySqlAccount,"mysqlAccount"},{K::Publication,"publication"},{K::Subscription,"subscription"},{K::Projection,"projection"},{K::PartitionFunction,"partitionFunction"},{K::PartitionScheme,"partitionScheme"},{K::Tablespace,"tablespace"},{K::ChangeStream,"changeStream"}};
  std::vector<sql::compiler::CatalogObjectDefinition> out;
  if (!lookup_ || !snapshot_ || snapshot_->invalidated) return out;
  const bool trinoCatalogs = isTrinoFamily(snapshot_->driver) && kind == K::Database;
  if (!trinoCatalogs && !matchesDatabase(*snapshot_, ctx.database)) return out;
  auto found=kinds.find(kind);if(found==kinds.end())return out;
  const auto rows = lookup_->objectRows.find(found->second);
  if (rows != lookup_->objectRows.end()) for (const auto row : rows->second) {
    if (out.size() >= limit) break;
    const auto &o = snapshot_->objects[row];
    const bool composite = kind == K::Type && o.type == metadata_detail::postgresComposite;
    const bool enumeration = kind == K::Type && o.type == metadata_detail::postgresEnum;
    const bool tableType = kind == K::Type && o.type == metadata_detail::sqlServerTableType;
    auto database = o.database.toStdString();
    auto schema = o.schema.toStdString();
    auto name = o.name.toStdString();
    auto parent = composite || enumeration || tableType || kind == K::Sequence ? std::string{} : o.type.toStdString();
    if (accept && !accept(database, schema, name, parent)) continue;
    out.push_back({kind, std::move(database), std::move(schema), std::move(name), std::move(parent),
                   composite ? "composite type" : enumeration ? "enumeration" :
                   tableType ? "SQL Server table type" : kind == K::Sequence ? o.type.toStdString() : ""});
    if (tableType && current()) {
      const auto shape = lookup_->sqlServerTableTypes.find(std::size_t(row));
      if (shape != lookup_->sqlServerTableTypes.end()) out.back().sqlServerTableType = shape->second;
    }
    if (kind == K::Synonym && o.oracleSynonym && current()) {
      const auto &target = *o.oracleSynonym;
      out.back().oracleSynonym = std::make_shared<sql::compiler::OracleSynonymReference>(
          sql::compiler::OracleSynonymReference{{target.schema.toStdString(), target.name.toStdString()}, target.remote});
    }
    out.back().comment = o.comments.toStdString();
  }
  // The connection can have per-database snapshots without an explicit
  // database listing. Use the same identity checks as qualified lookups.
  if (peerDatabases && out.size() < limit && !related_.isEmpty()) {
    std::set<std::string> seen;
    for (const auto &entry : out) seen.insert(entry.name);
    for (const auto &candidate : related_) {
      if (out.size() >= limit) break;
      if (!compatibleSnapshot(snapshot_, candidate) || candidate->database.isEmpty() ||
          candidate->database == snapshot_->database) continue;
      const auto name = candidate->database.toStdString();
      if (seen.insert(name).second && (!accept || accept(name, {}, name, {})))
        out.push_back({kind, name, {}, name, {}, {}});
    }
  } else if (kind == K::Schema && out.size() < limit && !related_.isEmpty()) {
    std::set<std::string> seen;
    for (const auto &entry : out) seen.insert(entry.name);
    for (const auto &candidate : related_) {
      if (out.size() >= limit) break;
      if (!compatibleSnapshot(snapshot_, candidate) || !candidate->isSystemSchemaSnapshot() ||
          candidate->database != snapshot_->database) continue;
      const auto name = candidate->schema.toStdString();
      const auto db = candidate->database.toStdString();
      if (!name.empty() && seen.insert(name).second && (!accept || accept(db, name, name, {})))
        out.push_back({kind, db, name, name, {}, {}});
    }
  }
  return out;
}
std::optional<sql::compiler::SqlType> MetadataCatalog::findMariaDbSequenceType(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (ctx.dialect != Dialect::MariaDB || name.empty() || name.size() > 2) return {};
  const auto &database = name.size() == 2 ? name.front() : ctx.database;
  if (auto alternate = relatedSnapshot(database))
    return MetadataCatalog(std::move(alternate)).findMariaDbSequenceType(ctx, name);
  if (!lookup_ || !current() || snapshot_->driver != DatabaseKind::MariaDB ||
      normalized(database) != normalized(snapshot_->database.toStdString())) return {};
  const auto found = lookup_->names.find(indexKey("sequence", normalized(database), normalized(name.back())));
  if (found == lookup_->names.end()) return {};
  const auto &object = snapshot_->objects[int(found->second.front())];
  if (object.type.isEmpty()) return {};
  return catalogTypeFromText(Dialect::MariaDB, object.type.toStdString());
}
std::optional<sql::compiler::CatalogObjectDefinition> MetadataCatalog::findOracleSynonym(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (!lookup_ || !current() ||
      !(usesOracleSql(snapshot_->driver) || snapshot_->driver == DatabaseKind::Dameng || usesPostgresCompatibleSql(snapshot_->driver)) ||
      ctx.database != snapshot_->database.toStdString() || name.empty() || name.size() > 2) return {};
  const auto owners = resolvedSchemas(ctx, name);
  if (owners.empty()) return {};
  const auto &owner = owners.front();
  const auto found = lookup_->names.find(indexKey("synonym", normalized(owner), normalized(name.back())));
  if (found == lookup_->names.end() || found->second.size() != 1) return {};
  const auto &object = snapshot_->objects[int(found->second.front())];
  CatalogObjectDefinition result{CatalogObjectKind::Synonym, ctx.database, owner, name.back(), {}, "Oracle synonym"};
  if (object.oracleSynonym) {
    const auto &target = *object.oracleSynonym;
    result.oracleSynonym = std::make_shared<OracleSynonymReference>(OracleSynonymReference{
        {target.schema.toStdString(), target.name.toStdString()}, target.remote});
  }
  return result;
}
std::optional<sql::compiler::CatalogObjectDefinition> MetadataCatalog::findPostgresType(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (!lookup_ || !current() || ctx.dialect != Dialect::PostgreSQL ||
      (ctx.postgresSearchPathUnknown && name.size() == 1)) return {};
  for (const auto &schema : resolvedSchemas(ctx, name)) {
    const auto found = lookup_->names.find(indexKey("type", normalized(schema), normalized(name.back())));
    if (found == lookup_->names.end()) continue;
    const auto id = found->second.front();
    const auto &object = snapshot_->objects[int(id)];
    CatalogObjectDefinition result{CatalogObjectKind::Type, ctx.database, schema, object.name.toStdString(),
                                   {}, {}};
    if (const auto shape = lookup_->postgresTypes.find(id); shape != lookup_->postgresTypes.end()) {
      result.postgresType = shape->second;
      result.detail = result.postgresType->composite ? "composite type" : "enumeration";
    }
    return result;
  }
  return {};
}
std::optional<sql::compiler::CatalogObjectDefinition> MetadataCatalog::findSqlServerType(
    const sql::compiler::NameResolutionContext &ctx, const std::vector<std::string> &name) const {
  using namespace sql::compiler;
  if (ctx.dialect != Dialect::SQLServer || name.empty() || name.size() > 2) return {};
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).findSqlServerType(ctx, name);
  if (!lookup_ || !current() || snapshot_->driver != DatabaseKind::SQLServer ||
      normalized(ctx.database) != normalized(snapshot_->database.toStdString())) return {};
  const auto find = [&](const std::string &schema) -> const std::vector<std::size_t> * {
    const auto entry = lookup_->names.find(indexKey("type", normalized(schema), normalized(name.back())));
    return entry == lookup_->names.end() ? nullptr : &entry->second;
  };
  const auto object = [&](const std::vector<std::size_t> &ids) {
    const auto id = ids.front();
    const auto &source = snapshot_->objects[int(id)];
    CatalogObjectDefinition result{CatalogObjectKind::Type, source.database.toStdString(),
                                   source.schema.toStdString(), source.name.toStdString()};
    if (const auto found = lookup_->sqlServerTableTypes.find(id); found != lookup_->sqlServerTableTypes.end())
      result.sqlServerTableType = found->second;
    return result;
  };
  if (name.size() == 2) {
    const auto *ids = find(name.front());
    return ids ? std::optional{object(*ids)} : std::nullopt;
  }
  for (const auto &schema : snapshot_->searchPath)
    if (const auto *ids = find(schema.toStdString())) return object(*ids);
  return {};
}
std::vector<sql::compiler::TableDefinition>
MetadataCatalog::listRelations(const sql::compiler::NameResolutionContext &ctx,
                               std::size_t limit) const {
  return matchingRelations(ctx,limit,{});
}
std::vector<sql::compiler::TableDefinition>
MetadataCatalog::matchingRelations(const sql::compiler::NameResolutionContext &ctx,std::size_t limit,
                                   const sql::compiler::RelationNameFilter &accept) const {
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).matchingRelations(ctx, limit, accept);
  std::vector<sql::compiler::TableDefinition> out;
  if (!lookup_ || !snapshot_ || snapshot_->invalidated || !matchesDatabase(*snapshot_, ctx.database))
    return out;
  const bool olap = ctx.olapCatalogs && isAnalyticalMySql(snapshot_->driver);
  const auto fallback = olap ? snapshot_->database.toStdString() : std::string{};
  const bool postgres = usesNativePostgres(snapshot_->driver);
  out.reserve(std::min({limit, lookup_->relationRows.size(), std::size_t{128}}));
  const bool byDatabase = isMySqlFamily(snapshot_->driver);
  const auto activeScope = byDatabase ? ctx.database : ctx.schema;
  const bool prioritizeActive = !activeScope.empty();
  const auto activeQ = prioritizeActive ? QString::fromStdString(activeScope) : QString{};
  const auto visitRow = [&](std::size_t i, bool wantActive) {
    const auto &o = lookup_->objects.at(lookup_->relationRows[i]);
    if (olap && !o.database.isEmpty() && o.database != snapshot_->database) return;
    if (prioritizeActive) {
      const auto &owner = byDatabase ? (o.database.isEmpty() ? snapshot_->database : o.database) : o.schema;
      if ((owner.compare(activeQ, Qt::CaseInsensitive) == 0) != wantActive) return;
    }
    const auto kind = o.kind == "table" ? sql::compiler::ObjectKind::Table
                    : o.kind == "view" ? sql::compiler::ObjectKind::View : sql::compiler::ObjectKind::MaterializedView;
    const auto append = [&](auto &&db, auto &&schema, auto &&name) {
      const bool useFallback = olap && db.empty();
      const auto &database = useFallback ? fallback : db;
      if (accept && !accept(database, schema, name, kind)) return;
      auto &t = out.emplace_back();
      if (useFallback) t.database = fallback;
      else t.database = std::forward<decltype(db)>(db);
      t.schema = std::forward<decltype(schema)>(schema);
      t.name = std::forward<decltype(name)>(name);
      t.kind = kind;
      t.comment = o.comments.toStdString();
      t.complete = snapshot_->columnsComplete;
      t.arityKnown = t.complete;
      if (postgres && o.kind == "table" && o.type == "foreign table") t.postgresForeignServer = std::string{};
    };
    if (i < lookup_->olapSpellings.size()) {
      const auto &spelling = lookup_->olapSpellings[i];
      append(spelling.database, spelling.schema, spelling.name);
    } else append(o.database.toStdString(), o.schema.toStdString(), o.name.toStdString());
  };
  for (int pass = 0; pass < (prioritizeActive ? 2 : 1) && out.size() < limit; ++pass)
    for (std::size_t i = 0; i < lookup_->relationRows.size() && out.size() < limit; ++i)
      visitRow(i, pass == 0);
  if (out.size() < limit && !related_.isEmpty()) {
    std::set<std::pair<std::string, std::string>> seen;
    for (const auto &entry : out) seen.emplace(entry.schema, entry.name);
    for (const auto &peer : related_) {
      if (out.size() >= limit) break;
      if (!compatibleSnapshot(snapshot_, peer) || !peer->isSystemSchemaSnapshot() ||
          peer->database != snapshot_->database) continue;
      auto sysScope = ctx;
      sysScope.database = peer->database.toStdString();
      sysScope.schema = peer->schema.toStdString();
      const auto extra = MetadataCatalog(peer).matchingRelations(sysScope, limit - out.size(), accept);
      for (const auto &entry : extra) {
        if (out.size() >= limit) break;
        if (seen.emplace(entry.schema, entry.name).second) out.push_back(entry);
      }
    }
  }
  return out;
}
std::vector<sql::compiler::RoutineDefinition>
MetadataCatalog::listRoutines(const sql::compiler::NameResolutionContext &ctx,
                              bool procedure, std::size_t limit) const {
  return matchingRoutines(ctx,procedure,limit,{});
}
std::vector<sql::compiler::RoutineDefinition>
MetadataCatalog::matchingRoutines(const sql::compiler::NameResolutionContext &ctx,
                                  bool procedure,std::size_t limit,
                                  const sql::compiler::RoutineNameFilter &accept) const {
  if (auto alternate = relatedSnapshot(ctx.database))
    return MetadataCatalog(std::move(alternate)).matchingRoutines(ctx, procedure, limit, accept);
  std::vector<sql::compiler::RoutineDefinition> out;
  if (!lookup_ || !snapshot_ || snapshot_->invalidated || !matchesDatabase(*snapshot_, ctx.database))
    return out;
  const bool olap = ctx.olapCatalogs && isAnalyticalMySql(snapshot_->driver);
  const auto &rows = procedure ? lookup_->procedureRows : lookup_->functionRows;
  for (const auto row : rows) {
    if (out.size() >= limit) break;
    const auto &o = lookup_->objects.at(row);
    if (olap && !o.database.isEmpty() && o.database != snapshot_->database) continue;
    auto database = (olap && o.database.isEmpty() ? snapshot_->database : o.database).toStdString();
    auto schema = o.schema.toStdString(), name = o.name.toStdString();
    auto package = o.packageName.toStdString();
    if (accept && !accept(database, schema, package, name)) continue;
    auto &routine = out.emplace_back(sql::compiler::RoutineDefinition{std::move(database), std::move(schema),
                   std::move(name), std::size_t(o.minArgs),
                   std::size_t(o.maxArgs), procedure, o.variadic,
                   valueType(o.type, snapshot_->driver),o.routineKind,o.volatility});
    routine.packageName = std::move(package);
    routine.comment = o.comments.toStdString();
    if (!procedure && !lookup_->pgFunctionInputs.empty()) {
      const auto signature = lookup_->pgFunctionInputs.find(std::size_t(row));
      if (signature != lookup_->pgFunctionInputs.end()) routine.parameters = signature->second;
    }
    routine.oracleSqlMacro = o.oracleSqlMacro;
  }
  return out;
}
std::string MetadataCatalog::normalized(const std::string &value) const {
  return snapshot_ && !effectiveCaseSensitive(*snapshot_) ? folded(value) : value;
}
bool MetadataCatalog::relationNameEquals(std::string_view a,
                                         std::string_view b) const {
  return normalized(std::string(a)) == normalized(std::string(b));
}
bool MetadataCatalog::columnNameEquals(std::string_view a,
                                       std::string_view b) const {
  const bool insensitive = snapshot_ && (isMySqlFamily(snapshot_->driver) ||
                                         !snapshot_->caseSensitive);
  return insensitive ? folded(std::string(a)) == folded(std::string(b))
                     : a == b;
}
std::vector<std::string> MetadataCatalog::sqlServerRelationPath(
    const sql::compiler::NameResolutionContext &ctx) const {
  if (ctx.dialect != sql::compiler::Dialect::SQLServer) return {};
  auto source = relatedSnapshot(ctx.database);
  // A sibling tab's explicit schema selection need not be the default
  // for this session after switching databases.
  if (source && !source->schema.isEmpty()) return {};
  if (!source) source = snapshot_;
  // A USE statement may have changed databases. The previous database's
  // default owner is not evidence for an unobserved target database.
  if (!source || source->driver != DatabaseKind::SQLServer || !source->usable() ||
      !matchesDatabase(*source, ctx.database) || source->searchPath.isEmpty() ||
      source->searchPath.size() > 2 || source->searchPath.front().isEmpty()) return {};
  std::vector<std::string> owners;
  for (const auto &owner : source->searchPath)
    if (!owner.isEmpty()) owners.push_back(owner.toStdString());
  return owners;
}

std::vector<std::string> MetadataCatalog::resolvedSchemas(
    const sql::compiler::NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (!snapshot_ || name.empty() || name.size() > 3 ||
      !matchesDatabase(*snapshot_, lookupDatabase(ctx, name)))
    return {};
  if (name.size() == 3 && name[0] != snapshot_->database.toStdString())
    return {};
  if (ctx.olapCatalogs && (ctx.separateMySqlSchema || name.size() == 3)) {
    // A selected catalog without a database has no trustworthy search
    // path. In particular, do not bind to an identically named table in
    // the database that happened to be selected when the cache was built.
    const auto &owner = name.size() == 1 ? ctx.schema : name[name.size() - 2];
    if (owner.empty()) return {};
    return {owner};
  }
  if (name.size() > 1) {
    const auto schema = name[name.size() - 2];
    if (isMySqlFamily(snapshot_->driver)) {
      if (!matchesDatabase(*snapshot_, schema)) return {};
      return {snapshot_->database.toStdString()};
    }
    return {schema};
  }
  if (ctx.dialect == sql::compiler::Dialect::PostgreSQL && usesPostgresCompatibleSql(snapshot_->driver)) {
    if (ctx.postgresSearchPathUnknown) return {};
    if (ctx.postgresSearchPath) {
      // ScriptContext probes individual qualified owners for relations. Direct
      // type and relation consumers must not reuse the pre-SET search path.
      const auto &path = *ctx.postgresSearchPath;
      if (path.size() > 64) return {};
      std::vector<std::string> owners;
      if (snapshot_->searchPath.contains("pg_catalog") &&
          std::none_of(path.begin(), path.end(), [](const auto &entry) { return entry.name == "pg_catalog"; }))
        owners.emplace_back("pg_catalog");
      for (const auto &entry : path) {
        if (entry.name == "$user") return {}; // The effective role is not part of this snapshot.
        if (!entry.name.empty() && std::find(owners.begin(), owners.end(), entry.name) == owners.end())
          owners.push_back(entry.name);
      }
      return owners;
    }
    if (!ctx.schema.empty()) {
      // applyQuerySchema installs just this schema. Preserve implicit system
      // precedence when covered, without falling back to a previous selection.
      if (ctx.schema != "pg_catalog" && snapshot_->searchPath.contains("pg_catalog"))
        return {"pg_catalog", ctx.schema};
      return {ctx.schema};
    }
  }
  if (ctx.dialect == sql::compiler::Dialect::Db2) {
    if (ctx.db2SchemaUnknown) return {};
    if (!ctx.schema.empty()) return {ctx.schema};
  }
  if ((ctx.dialect == sql::compiler::Dialect::Oracle || ctx.dialect == sql::compiler::Dialect::SapHana) &&
      !ctx.schema.empty()) return {ctx.schema};
  std::vector<std::string> result;
  for (const auto &p : snapshot_->searchPath)
    result.push_back(p.toStdString());
  return result;
}
std::optional<int> MetadataCatalog::relationRow(const sql::compiler::TableDefinition &table) const {
  if (!lookup_ || !current() || table.name.empty() || table.sessionTemporary ||
      (!table.database.empty() && !matchesDatabase(*snapshot_, table.database))) return {};
  if (!table.catalogOrdinal || *table.catalogOrdinal >= std::size_t(snapshot_->objects.size())) return {};
  const auto row = int(*table.catalogOrdinal);
  const auto &object = snapshot_->objects.at(row);
  if ((!object.database.isEmpty() && object.database != snapshot_->database) ||
      object.name.toStdString() != table.name || object.schema.toStdString() != table.schema) return {};
  const auto found = lookup_->names.find(indexKey("table", normalized(table.schema), normalized(table.name)));
  if (found == lookup_->names.end() || found->second.size() != 1 || found->second.front() != *table.catalogOrdinal)
    return {};
  using sql::compiler::ObjectKind;
  if ((table.kind == ObjectKind::Table && object.kind == "table") ||
      (table.kind == ObjectKind::View && object.kind == "view") ||
      (table.kind == ObjectKind::MaterializedView && object.kind == "materializedView"))
    return row;
  return {};
}
bool MetadataCatalog::mayListOracleMembers(std::string_view qualifier) const {
  // Folding is deliberately permissive here. A positive match must still
  // pass the normal quoted-name, owner and package visibility filters.
  return !lookup_ || !usesOracleSql(lookup_->driver) || qualifier.empty() ||
         lookup_->oracleMemberPrefixes.count(folded(std::string(qualifier))) != 0;
}

void MetadataCatalog::visitCachedColumnNames(const sql::compiler::NameResolutionContext &ctx,
                                             const std::vector<std::string> &name,
                                             const std::function<bool(std::string)> &visit) const {
  const bool oracle = ctx.dialect == sql::compiler::Dialect::Oracle;
  if ((!oracle && !sql::compiler::isMySqlDialect(ctx.dialect)) || ctx.separateMySqlSchema || ctx.olapCatalogs ||
      name.empty() || name.size() > 2 || name.back().empty() || (!oracle && lookupDatabase(ctx, name).empty())) return;
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    MetadataCatalog(std::move(alternate)).visitCachedColumnNames(scope, name, visit);
    return;
  }
  // Allow one extra TTL for a background scan or a retry. Never reinterpret
  // an invalidated cache, a clock jump or a verified miss as a known table.
  const auto now = QDateTime::currentMSecsSinceEpoch();
  if (!lookup_ || !snapshot_ || snapshot_->invalidated || snapshot_->usable(now) ||
      snapshot_->refreshedMs > now || snapshot_->refreshedMs <= now - 2 * snapshot_->effectiveTtlMs() ||
      !matchesDatabase(*snapshot_, lookupDatabase(ctx, name))) return;
  std::string owner;
  if (oracle) {
    // The Oracle snapshot is scoped to exactly one owner. No search-path
    // guessing, peer schema lookup, synonym traversal or case folding.
    if (snapshot_->driver != DatabaseKind::Oracle || snapshot_->searchPath.size() != 1) return;
    owner = snapshot_->searchPath.front().toStdString();
    const auto &requested = name.size() == 2 ? name.front() : ctx.schema;
    if (owner.empty() || (!requested.empty() && requested != owner)) return;
  } else {
    if (!isMySqlFamily(snapshot_->driver) || isAnalyticalMySql(snapshot_->driver)) return;
    owner = snapshot_->database.toStdString();
  }
  owner = normalized(owner);
  const auto found = lookup_->names.find(indexKey("table", owner, normalized(name.back())));
  if (found == lookup_->names.end() || found->second.size() != 1) return;
  const auto &object = snapshot_->objects.at(int(found->second.front()));
  if (!object.database.isEmpty() && object.database != snapshot_->database) return;
  if (oracle && (object.schema != snapshot_->searchPath.front() || object.name.toStdString() != name.back())) return;
  for (const auto &column : object.columns)
    if (!column.hidden && !column.name.isEmpty() && !visit(column.name.toStdString())) break;
}

std::optional<sql::compiler::TableDefinition>
MetadataCatalog::findTable(const sql::compiler::NameResolutionContext &ctx,
                           const std::vector<std::string> &name) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    if (alternate->isSystemSchemaSnapshot() && snapshot_ && alternate->database == snapshot_->database)
      scope.schema = alternate->schema.toStdString();
    auto table = MetadataCatalog(std::move(alternate)).findTable(scope, name);
    if (table) table->catalogOrdinal.reset();
    return table;
  }
  if (!snapshot_ || !snapshot_->usable())
    return {};
  for (const auto &schema : resolvedSchemas(ctx, name)) {
    const auto found = lookup_->names.find(
        indexKey("table", normalized(schema), normalized(name.back())));
    if (found == lookup_->names.end())
      continue;
    const bool olap = ctx.olapCatalogs && isAnalyticalMySql(snapshot_->driver);
    auto row = found->second.begin();
    if (olap) {
      row = std::find_if(row, found->second.end(), [&](const auto index) {
        const auto &owner = snapshot_->objects.at(int(index)).database;
        return owner.isEmpty() || owner == snapshot_->database;
      });
    }
    if (row == found->second.end()) continue;
    const auto &object = snapshot_->objects.at(int(*row));
    sql::compiler::TableDefinition table;
    table.catalogOrdinal = *row;
    table.database = (olap && object.database.isEmpty() ? snapshot_->database : object.database).toStdString();
    table.schema = object.schema.toStdString();
    table.name = object.name.toStdString();
    table.comment = object.comments.toStdString();
    table.kind = object.kind == "view" ? sql::compiler::ObjectKind::View
                 : object.kind == "materializedView"
                     ? sql::compiler::ObjectKind::MaterializedView
                     : sql::compiler::ObjectKind::Table;
    table.kindKnown = !isTrinoFamily(snapshot_->driver) || table.kind != sql::compiler::ObjectKind::Table ||
                      !object.type.isEmpty();
    if (snapshot_->driver == DatabaseKind::Dameng && !object.damengGeneratedColumn.isEmpty())
      table.damengGeneratedColumn = {object.damengGeneratedColumn.toStdString(), object.damengGeneratedKind};
    if (snapshot_->driver == DatabaseKind::HsqlDb && table.kind == sql::compiler::ObjectKind::Table &&
        object.hsqlDbPeriod) {
      using namespace sql::compiler;
      const auto &period = *object.hsqlDbPeriod;
      auto temporal = std::make_shared<HsqlDbTemporalCatalog>();
      temporal->versioned = period.versioned;
      temporal->periodKnown = !period.versioned || !period.start.isEmpty();
      if (!period.start.isEmpty())
        temporal->period = BasicHsqlDbPeriod<std::string>{period.start.toStdString(), period.end.toStdString(), {}, {}, {}};
      table.hsqlDbTemporal = std::move(temporal);
    }
    const bool unresolvedView = object.kind == "view" && object.columns.isEmpty();
    table.complete = snapshot_->columnsComplete && !unresolvedView;
    table.arityKnown = snapshot_->columnsComplete && !unresolvedView;
    if (usesNativePostgres(snapshot_->driver) && object.kind == "table" && object.type == "foreign table")
      table.postgresForeignServer = std::string{};
    table.noDescendantsKnown = object.noDescendantsKnown && object.kind == "table";
    table.rowSecurityDisabledKnown = object.rowSecurityDisabledKnown && object.kind == "table";
    for (const auto &column : object.columns) {
      sql::compiler::ColumnDefinition definition{column.name.toStdString(),valueType(column.type,snapshot_->driver)};
      definition.comment = column.comments.toStdString();
      definition.nonNullKnown = object.kind == "table" && (column.nonNullKnown ||
          (table.damengGeneratedColumn && definition.name == table.damengGeneratedColumn->name));
      if (isMySqlFamily(snapshot_->driver) && object.kind == "table") {
        definition.mysqlGenerated = column.mysqlGenerated;
        definition.mysqlAutoIncrement = column.mysqlAutoIncrement;
      }
      definition.postgresGenerated = column.postgresGenerated;
      if (snapshot_->driver == DatabaseKind::SQLServer && object.kind == "table")
        definition.sqlServerComputed = column.sqlServerComputedPersisted.has_value();
      if (snapshot_->driver == DatabaseKind::Derby && object.kind == "table") {
        definition.derbyGeneratedExpression = column.derbyGeneration == DerbyColumnGeneration::Expression;
        definition.derbyIdentityAlways = column.derbyGeneration == DerbyColumnGeneration::IdentityAlways;
      }
      definition.hidden = column.hidden;
      if(auto type=lookup_->types.find(column.type.toStdString());type!=lookup_->types.end())definition.sqlType=type->second;
      if (table.hsqlDbTemporal && table.hsqlDbTemporal->period) {
        using sql::compiler::HsqlDbRowBoundary;
        const auto &period = *table.hsqlDbTemporal->period;
        if (definition.name == period.start) definition.hsqlDbBoundary = HsqlDbRowBoundary::Start;
        else if (definition.name == period.end) definition.hsqlDbBoundary = HsqlDbRowBoundary::End;
      }
      table.columns.push_back(std::move(definition));
      if ((isMySqlFamily(snapshot_->driver) || !snapshot_->caseSensitive) &&
          !ascii(column.name.toStdString()))
        table.complete = false;
    }
    if (table.complete && object.kind == "table") {
      for (const auto &name : object.primaryKey) {
        const auto spelling = name.toStdString();
        const auto field = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &column) {
          return column.nonNullKnown && column.name == spelling;
        });
        if (field == table.columns.end()) break;
        table.primaryKey.push_back(field->name);
      }
      table.primaryKeyKnown = !table.primaryKey.empty() && table.primaryKey.size() == std::size_t(object.primaryKey.size());
      if (!table.primaryKeyKnown) table.primaryKey.clear();
      if (snapshot_->driver==DatabaseKind::PostgreSQL) {
        for (const auto &key:object.strictUniqueKeys) {
          std::vector<std::string> columns;
          for (const auto &name:key) {
            const auto spelling=name.toStdString();
            const auto column=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto &candidate) {
              return candidate.name==spelling && candidate.nonNullKnown;
            });
            if (column==table.columns.end()) break;
            columns.push_back(column->name);
          }
          if (!columns.empty() && columns.size()==std::size_t(key.size()))
            table.strictUniqueKeys.push_back(std::move(columns));
        }
      }
    }
    if (object.kind == "table") {
      for (const auto &fk : object.foreignKeys) {
        if (fk.columns.isEmpty() || fk.refTable.isEmpty() ||
            fk.columns.size() != fk.refColumns.size())
          continue;
        sql::compiler::ForeignKeyDefinition mapped;
        mapped.name = fk.name.toStdString();
        mapped.refDatabase = fk.refDatabase.toStdString();
        mapped.refSchema = fk.refSchema.toStdString();
        mapped.refTable = fk.refTable.toStdString();
        mapped.columns.reserve(std::size_t(fk.columns.size()));
        for (const auto &col : fk.columns) mapped.columns.push_back(col.toStdString());
        mapped.refColumns.reserve(std::size_t(fk.refColumns.size()));
        for (const auto &col : fk.refColumns) mapped.refColumns.push_back(col.toStdString());
        table.foreignKeys.push_back(std::move(mapped));
      }
      if (snapshot_->statistics) {
        auto sameId = [&](const std::string &a, const QString &b) {
          const auto bs = b.toStdString();
          return effectiveCaseSensitive(*snapshot_) ? a == bs : folded(a) == folded(bs);
        };
        for (const auto &ts : snapshot_->statistics->tables) {
          if (!sameId(ts.name, object.name)) continue;
          if (!ts.schema.empty() && !object.schema.isEmpty() && !sameId(ts.schema, object.schema)) continue;
          if (!ts.database.empty() && !object.database.isEmpty() && !sameId(ts.database, object.database)) continue;
          for (const auto &idx : ts.indexes) {
            if (!idx.columns.empty()) table.indexPrefixes.push_back(idx.columns);
          }
          break;
        }
      }
    }
    return table;
  }
  if (name.size() == 1) {
    if (auto sys = defaultUnqualifiedSystemSnapshot()) {
      auto scope = ctx;
      scope.database = sys->database.toStdString();
      scope.schema = sys->schema.toStdString();
      auto table = MetadataCatalog(std::move(sys)).findTable(scope, name);
      if (table) table->catalogOrdinal.reset();
      return table;
    }
  }
  return {};
}
bool MetadataCatalog::tableLookupComplete(
    const sql::compiler::NameResolutionContext &ctx,
    const std::vector<std::string> &name) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    if (alternate->isSystemSchemaSnapshot() && snapshot_ && alternate->database == snapshot_->database)
      scope.schema = alternate->schema.toStdString();
    return MetadataCatalog(std::move(alternate)).tableLookupComplete(scope, name);
  }
  if (snapshot_ && snapshot_->driver == DatabaseKind::Dameng && name.size() == 1 &&
      isUnqualifiedSystemRelationName(snapshot_->driver, QString::fromStdString(name.back()))) {
    auto sys = defaultUnqualifiedSystemSnapshot();
    if (!sys || !sys->usable() || !sys->tablesComplete) return false;
  }
  if (snapshot_ && usesOracleSql(snapshot_->driver))
    return false; // Synonyms / database links need their own resolution layer.
  if (!snapshot_ || !snapshot_->usable() || !snapshot_->tablesComplete)
    return false;
  if (!effectiveCaseSensitive(*snapshot_))
    for (const auto &part : name)
      if (!ascii(part))
        return false;
  // With no explicit selection JDBC supplies CURRENT_SCHEMA, not the
  // remaining search path. A positive hit is useful, a miss is not final.
  if (usesPostgresJdbcBindings(snapshot_->driver) && name.size() == 1 &&
      ctx.schema.empty() && snapshot_->schema.isEmpty() && !ctx.postgresSearchPath)
    return false;
  const auto schemas = resolvedSchemas(ctx, name);
  if (schemas.empty())
    return false;
  for (const auto &schema : schemas) {
    // Native collection deliberately omits session-local temporary schemas.
    if (usesNativePostgres(snapshot_->driver) && schema.compare(0, 8, "pg_temp_") == 0)
      return false;
    const QString schemaQ = QString::fromStdString(schema);
    const auto cs = (effectiveCaseSensitive(*snapshot_) && snapshot_->driver != DatabaseKind::Dameng) ? Qt::CaseSensitive : Qt::CaseInsensitive;
    bool known = snapshot_->searchPath.contains(schemaQ, cs) || (!snapshot_->schema.isEmpty() && snapshot_->schema.compare(schemaQ, cs) == 0);
    if (!known && ctx.olapCatalogs && isAnalyticalMySql(snapshot_->driver)) return false;
    // Schema-scoped JDBC reads may enumerate owners or pattern matches outside the requested schema.
    if (!known && (usesPostgresJdbcBindings(snapshot_->driver) || snapshot_->driver == DatabaseKind::SapHana)) return false;
    if (!known && (usesNativePostgres(snapshot_->driver) || snapshot_->driver == DatabaseKind::Db2)) {
      if (!lookup_ || !lookup_->relationOwners.count(schema)) return false;
      continue;
    }
    if (!known)
      for (const auto &object : snapshot_->objects)
        if (object.schema.toStdString() == schema &&
            (ctx.dialect != sql::compiler::Dialect::Db2 || object.kind == "table" ||
             object.kind == "view" || object.kind == "materializedView")) {
          known = true;
          break;
        }
    if (!known)
      return false;
  }
  return true;
}
std::vector<sql::compiler::RoutineDefinition>
MetadataCatalog::findRoutines(const sql::compiler::NameResolutionContext &ctx,
                              const std::vector<std::string> &name,
                              bool procedure) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).findRoutines(scope, name, procedure);
  }
  std::vector<sql::compiler::RoutineDefinition> result;
  if (!lookup_ || !snapshot_ || !snapshot_->usable() || name.empty() ||
      !matchesDatabase(*snapshot_, lookupDatabase(ctx, name)))
    return result;
  if (ctx.dialect == sql::compiler::Dialect::PostgreSQL && usesPostgresCompatibleSql(snapshot_->driver) &&
      name.size() == 1 && (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown))
    return postgresPathRoutines(ctx, name.front(), procedure);
  const bool olap = ctx.olapCatalogs && isAnalyticalMySql(snapshot_->driver);
  const auto append = [&](const std::string &key) {
    const auto found = lookup_->names.find(key);
    if (found == lookup_->names.end()) return;
    for (auto id : found->second) {
      using namespace sql::compiler;
      const auto &o = lookup_->objects.at(int(id));
      if (olap && !o.database.isEmpty() && o.database != snapshot_->database) continue;
      RoutineDefinition routine{(olap && o.database.isEmpty() ? snapshot_->database : o.database).toStdString(),
                                o.schema.toStdString(),
                                o.name.toStdString(),
                                std::size_t(std::max(0, o.minArgs)),
                                std::size_t(std::max(0, o.maxArgs)), procedure,
                                o.variadic, valueType(o.type, snapshot_->driver), o.routineKind, o.volatility};
      routine.packageName = o.packageName.toStdString();
      routine.comment = o.comments.toStdString();
      routine.oracleSqlMacro = o.oracleSqlMacro;
      const auto driver = snapshot_->driver;
      if (usesNativePostgres(driver)) {
        const auto cached = lookup_->pgFunctionInputs.find(id);
        routine.parameters = cached != lookup_->pgFunctionInputs.end() ? cached->second
                                                                     : pgCatalogFormals(o, procedure);
      } else if (usesOracleSql(driver) || driver == DatabaseKind::SQLServer || driver == DatabaseKind::Firebird) {
        auto formals = std::make_shared<std::vector<RoutineFormalParameter>>();
        for (auto column = o.columns.crbegin(); column != o.columns.crend(); ++column) {
          const bool readOnly = driver == DatabaseKind::SQLServer && column->mode == "READONLY";
          const bool hasDefault = column->hasDefault || (procedure && readOnly);
          auto name = column->name.toStdString();
          if (driver == DatabaseKind::SQLServer && !name.empty() && name.front() == '@')
            name.erase(0, 1);
          auto &formal = formals->emplace_back(RoutineFormalParameter{std::move(name), hasDefault, column->variadic,
                              driver != DatabaseKind::SQLServer || hasDefault,
                              column->type.toStdString(), !column->input});
          if (readOnly) {
            formal.sqlServerReadOnly = true;
            const auto native = lookup_->types.find(formal.typeName);
            if (native != lookup_->types.end())
              if (const auto type = findSqlServerType(ctx, native->second->opaqueName))
                formal.sqlServerTableType = type->sqlServerTableType;
          }
          if (routine.oracleSqlMacro) {
            if (formal.typeName == "DBMS_TF.TABLE_T") formal.oracleMacroOperand = OracleMacroOperandKind::Relation;
            if (formal.typeName == "DBMS_TF.COLUMNS_T") formal.oracleMacroOperand = OracleMacroOperandKind::ColumnNames;
          }
        }
        if (formals->size() == routine.maxArguments) {
          std::reverse(formals->begin(), formals->end());
          routine.parameters = std::move(formals);
        }
      }
      if (!procedure && (o.routineKind != RoutineKind::TableFunction || usesNativePostgres(driver))) {
        auto type = lookup_->types.find(o.type.toStdString());
        if (type != lookup_->types.end() && type->second->family != TypeFamily::Unknown &&
            type->second->opaqueName.empty())
          routine.sqlType = type->second;
      }
      const bool firebirdProcedure = procedure && driver == DatabaseKind::Firebird;
      if (firebirdProcedure || (!procedure && !o.resultColumns.isEmpty() &&
          (o.routineKind == RoutineKind::TableFunction || usesNativePostgres(driver)))) {
        auto output = std::make_shared<TableDefinition>();
        output->database = routine.database;
        output->schema = routine.schema;
        output->name = routine.name;
        for (const auto &column : o.resultColumns) {
          auto &field = output->columns.emplace_back(ColumnDefinition{
              column.name.toStdString(), valueType(column.type, snapshot_->driver)});
          if (const auto type = lookup_->types.find(column.type.toStdString()); type != lookup_->types.end())
            field.sqlType = type->second;
          if (!snapshot_->caseSensitive && !ascii(field.name)) output->complete = false;
        }
        routine.tableResult = std::move(output);
      }
      result.push_back(std::move(routine));
    }
  };
  if (snapshot_->driver == DatabaseKind::Firebird) {
    if (name.size() == 1)
      append(indexKey(procedure ? "procedure" : "function", {}, normalized(name.back())));
    else if (name.size() == 2)
      append(packagedRoutineKey(procedure ? "package_procedure" : "package_function", {},
                               normalized(name.front()), normalized(name.back())));
    return result;
  }
  if (snapshot_->routinesComplete)
    for (const auto &schema : resolvedSchemas(ctx, name))
      append(indexKey(procedure ? "procedure" : "function", normalized(schema),
               isMySqlFamily(snapshot_->driver) ? folded(name.back()) : normalized(name.back())));
  if ((usesOracleSql(snapshot_->driver) || snapshot_->driver == DatabaseKind::OpenGauss || snapshot_->driver == DatabaseKind::GaussDb || snapshot_->driver == DatabaseKind::Kingbase) && (name.size() == 2 || name.size() == 3)) {
    auto owner = name.size() == 3 ? name[0] : ctx.schema;
    if (owner.empty() && !snapshot_->searchPath.isEmpty()) owner = snapshot_->searchPath.front().toStdString();
    if (!owner.empty())
      append(packagedRoutineKey(procedure ? "package_procedure" : "package_function", normalized(owner),
                           normalized(name[name.size() - 2]), normalized(name.back())));
  }
  return result;
}
bool MetadataCatalog::routineLookupComplete(
    const sql::compiler::NameResolutionContext &ctx,
    const std::vector<std::string> &name, bool procedure) const {
  if (auto alternate = relatedSnapshot(ctx, name)) {
    auto scope = ctx;
    scope.database = alternate->database.toStdString();
    return MetadataCatalog(std::move(alternate)).routineLookupComplete(scope, name, procedure);
  }
  if (snapshot_ && snapshot_->driver == DatabaseKind::Firebird)
    return snapshot_->usable() && snapshot_->routinesComplete && ctx.database == snapshot_->database.toStdString() &&
           !name.empty() && name.size() <= 2 && (procedure || name.size() == 2);
  if (snapshot_ && usesPostgresCompatibleSql(snapshot_->driver) &&
      ctx.dialect == sql::compiler::Dialect::PostgreSQL && name.size() == 1 &&
      (ctx.postgresSearchPath || ctx.postgresSearchPathUnknown)) {
    const auto owners = ctx.postgresRoutinePath();
    if (owners.empty() || !snapshot_->routinesComplete) return false;
    for (const auto &owner : owners)
      if (!tableLookupComplete(ctx, {owner, name.front()})) return false;
    return procedure || !findRoutines(ctx, name, false).empty();
  }
  // An unqualified unknown function may be built in, an extension or a synonym.
  return snapshot_ && snapshot_->routinesComplete &&
         (procedure || name.size() > 1) && tableLookupComplete(ctx, name);
}
} // namespace quesail
