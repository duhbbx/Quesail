#include "quesail/sql/compiler/refactoring_migration.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::compiler {

namespace {

bool iequals(std::string_view a, std::string_view b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

enum class MigrationQuoteStyle { DoubleQuote, Backtick, Bracket };

MigrationQuoteStyle quoteStyleForDialect(Dialect dialect) {
  if (isMySqlDialect(dialect) || dialect == Dialect::SparkSql ||
      dialect == Dialect::GoogleSql || dialect == Dialect::Flink ||
      dialect == Dialect::Impala) {
    return MigrationQuoteStyle::Backtick;
  }
  if (dialect == Dialect::SQLServer || dialect == Dialect::Access ||
      dialect == Dialect::SqlAnywhere) {
    return MigrationQuoteStyle::Bracket;
  }
  return MigrationQuoteStyle::DoubleQuote;
}

std::string quoteIdentifier(std::string_view ident, MigrationQuoteStyle style) {
  std::string out;
  switch (style) {
  case MigrationQuoteStyle::Backtick:
    out.push_back('`');
    for (char c : ident) {
      if (c == '`')
        out.push_back('`');
      out.push_back(c);
    }
    out.push_back('`');
    return out;
  case MigrationQuoteStyle::Bracket:
    out.push_back('[');
    for (char c : ident) {
      if (c == ']')
        out.push_back(']');
      out.push_back(c);
    }
    out.push_back(']');
    return out;
  case MigrationQuoteStyle::DoubleQuote:
  default:
    out.push_back('"');
    for (char c : ident) {
      if (c == '"')
        out.push_back('"');
      out.push_back(c);
    }
    out.push_back('"');
    return out;
  }
}

std::string qualifyTable(std::string_view schema,
                         std::string_view table,
                         MigrationQuoteStyle style) {
  if (schema.empty())
    return quoteIdentifier(table, style);
  return quoteIdentifier(schema, style) + "." + quoteIdentifier(table, style);
}

std::string escapeSingleQuoted(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    if (c == '\'')
      out.push_back('\'');
    out.push_back(c);
  }
  return out;
}

void pushUnique(std::vector<std::string> &vec, const std::string &val) {
  if (val.empty())
    return;
  if (std::find(vec.begin(), vec.end(), val) == vec.end())
    vec.push_back(val);
}

bool containsColumn(const std::vector<std::string> &cols, std::string_view target) {
  for (const auto &c : cols) {
    if (iequals(c, target))
      return true;
  }
  return false;
}

struct FkCascadeEntry {
  std::string childSchema;
  std::string childTable;
  ForeignKeyDefinition fk;
  bool isOutgoingFromTarget = false;
};

std::string joinQuotedColumns(const std::vector<std::string> &cols,
                              std::string_view renameFrom,
                              std::string_view renameTo,
                              MigrationQuoteStyle style) {
  std::string out;
  for (std::size_t i = 0; i < cols.size(); ++i) {
    if (i > 0)
      out += ", ";
    const std::string_view name =
        (!renameFrom.empty() && !renameTo.empty() && iequals(cols[i], renameFrom))
            ? renameTo
            : std::string_view(cols[i]);
    out += quoteIdentifier(name, style);
  }
  return out;
}

std::string lowerAsciiStr(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string upperAsciiStr(std::string_view s) {
  std::string out(s);
  for (char &c : out)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

std::string trimCopy(std::string_view s) {
  std::size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return std::string(s.substr(b, e - b));
}

std::string applyTextEditsDescending(const std::string &src, const std::vector<TextEdit> &edits) {
  std::vector<TextEdit> sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const TextEdit &a, const TextEdit &b) {
    if (a.range.begin != b.range.begin) return a.range.begin > b.range.begin;
    return a.range.end > b.range.end;
  });
  std::string out = src;
  for (const auto &ed : sorted) {
    if (ed.range.begin <= ed.range.end && ed.range.end <= out.size())
      out.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
  }
  return out;
}

std::string ensureCreateOrReplace(std::string ddl, Dialect dialect) {
  ddl = trimCopy(ddl);
  if (ddl.empty()) return ddl;
  const std::string up = upperAsciiStr(ddl);
  const bool useCreateOrAlter = (dialect == Dialect::SQLServer);
  const bool supportsOrReplace =
      (dialect != Dialect::SQLite && dialect != Dialect::SQLServer);

  if (up.rfind("CREATE OR REPLACE ", 0) == 0 || up.rfind("CREATE OR ALTER ", 0) == 0) {
    if (ddl.back() != ';') ddl.push_back(';');
    return ddl;
  }
  if (up.rfind("CREATE ", 0) == 0) {
    static const char *const kPrefixes[] = {
        "CREATE MATERIALIZED VIEW ",
        "CREATE VIEW ",
        "CREATE PROCEDURE ",
        "CREATE FUNCTION ",
        "CREATE TRIGGER "
    };
    for (const char *pfx : kPrefixes) {
      if (up.rfind(pfx, 0) == 0) {
        if (useCreateOrAlter) {
          ddl = "CREATE OR ALTER " + ddl.substr(7);
        } else if (supportsOrReplace && std::string_view(pfx).find("MATERIALIZED") == std::string_view::npos) {
          ddl = "CREATE OR REPLACE " + ddl.substr(7);
        }
        break;
      }
    }
  }
  if (ddl.back() != ';') ddl.push_back(';');
  return ddl;
}

const char *docKindLabel(WorkspaceDocKind kind) {
  switch (kind) {
  case WorkspaceDocKind::DatabaseView: return "view";
  case WorkspaceDocKind::DatabaseRoutine: return "routine";
  case WorkspaceDocKind::DatabaseTrigger: return "trigger";
  case WorkspaceDocKind::ScriptFile: return "script";
  case WorkspaceDocKind::QueryTab:
  default: return "query_tab";
  }
}

int docKindTier(WorkspaceDocKind kind) {
  switch (kind) {
  case WorkspaceDocKind::DatabaseView: return 0;
  case WorkspaceDocKind::DatabaseRoutine: return 1;
  case WorkspaceDocKind::DatabaseTrigger: return 2;
  default: return 3;
  }
}

struct LiveDependentNode {
  std::string uri;
  WorkspaceDocKind docKind = WorkspaceDocKind::DatabaseView;
  std::string objectName;
  std::string objectKind;
  std::string definition;
  bool directHit = false;
  std::vector<TextEdit> edits;
};

} // namespace

SchemaMigrationPlan planSchemaMigration(const SchemaMigrationRequest &request,
                                        const CatalogSnapshot *catalog,
                                        const SqlWorkspaceStubIndex *workspaceIndex,
                                        const NameResolutionContext &nameContext) {
  SchemaMigrationPlan plan;

  if (request.tableName.empty()) {
    plan.blockingErrors.push_back("Target table name must not be empty.");
  }
  if (request.kind != SchemaMigrationKind::RenameTable && request.columnName.empty()) {
    plan.blockingErrors.push_back("Target column name must not be empty.");
  }
  if (request.kind != SchemaMigrationKind::DropColumn) {
    if (request.newName.empty()) {
      plan.blockingErrors.push_back("New identifier name must not be empty.");
    } else {
      const std::string_view currentName =
          request.kind == SchemaMigrationKind::RenameTable ? std::string_view(request.tableName)
                                                           : std::string_view(request.columnName);
      if (!currentName.empty() && iequals(currentName, request.newName)) {
        plan.blockingErrors.push_back("New name matches the existing name.");
      }
    }
  }

  std::vector<FkCascadeEntry> fkCascades;
  auto pushCascade = [&](const FkCascadeEntry &entry) {
    if (entry.fk.name.empty())
      return;
    for (const auto &existing : fkCascades) {
      if (iequals(existing.childSchema, entry.childSchema) &&
          iequals(existing.childTable, entry.childTable) &&
          iequals(existing.fk.name, entry.fk.name)) {
        return;
      }
    }
    fkCascades.push_back(entry);
  };

  // 1. Catalog collision, primary-key, and foreign-key dependency inspection
  if (catalog != nullptr && !request.tableName.empty()) {
    const auto relations = catalog->listRelations(nameContext, 2048);
    const TableDefinition *targetTable = nullptr;
    for (const auto &rel : relations) {
      if (!iequals(rel.name, request.tableName))
        continue;
      if (!request.schemaName.empty() && !rel.schema.empty() &&
          !iequals(rel.schema, request.schemaName))
        continue;
      targetTable = &rel;
      break;
    }

    if (request.kind == SchemaMigrationKind::RenameTable && !request.newName.empty()) {
      for (const auto &rel : relations) {
        if (!iequals(rel.name, request.newName))
          continue;
        if (!request.schemaName.empty() && !rel.schema.empty() &&
            !iequals(rel.schema, request.schemaName))
          continue;
        plan.blockingErrors.push_back(
            "Target table '" + request.newName + "' already exists in catalog.");
        break;
      }
    }

    if (targetTable != nullptr && request.kind != SchemaMigrationKind::RenameTable &&
        !request.columnName.empty()) {
      bool foundOldCol = false;
      bool foundNewCol = false;
      for (const auto &col : targetTable->columns) {
        if (iequals(col.name, request.columnName))
          foundOldCol = true;
        if (request.kind == SchemaMigrationKind::RenameColumn && !request.newName.empty() &&
            iequals(col.name, request.newName))
          foundNewCol = true;
      }
      if (!targetTable->columns.empty() && !foundOldCol) {
        plan.warnings.push_back("Column '" + request.columnName +
                                "' was not found in cached metadata for table '" +
                                request.tableName + "'.");
      }
      if (foundNewCol) {
        plan.blockingErrors.push_back("Column '" + request.newName +
                                      "' already exists on table '" + request.tableName + "'.");
      }
      if (containsColumn(targetTable->primaryKey, request.columnName)) {
        plan.warnings.push_back("Column '" + request.columnName +
                                "' participates in the PRIMARY KEY of '" + request.tableName + "'.");
      }
      for (const auto &fk : targetTable->foreignKeys) {
        if (containsColumn(fk.columns, request.columnName)) {
          const std::string fkLabel =
              targetTable->name + "." + (fk.name.empty() ? std::string("<unnamed_fk>") : fk.name);
          pushUnique(plan.dependentForeignKeys, fkLabel);
          plan.warnings.push_back("Local foreign key constraint '" + fkLabel +
                                  "' uses column '" + request.columnName + "'.");
          pushCascade({targetTable->schema.empty() ? request.schemaName : targetTable->schema,
                       targetTable->name,
                       fk,
                       true});
        }
      }
    }

    // Incoming foreign keys from all catalog tables referencing target table/column
    for (const auto &rel : relations) {
      for (const auto &fk : rel.foreignKeys) {
        if (!iequals(fk.refTable, request.tableName))
          continue;
        if (!request.schemaName.empty() && !fk.refSchema.empty() &&
            !iequals(fk.refSchema, request.schemaName))
          continue;
        bool relevant = (request.kind == SchemaMigrationKind::RenameTable);
        if (!relevant && !request.columnName.empty()) {
          relevant = containsColumn(fk.refColumns, request.columnName);
        }
        if (relevant) {
          const std::string fkLabel =
              rel.name + "." + (fk.name.empty() ? std::string("<unnamed_fk>") : fk.name);
          pushUnique(plan.dependentForeignKeys, fkLabel);
          plan.warnings.push_back("Foreign key constraint '" + fkLabel + "' references '" +
                                  request.tableName + "'.");
          pushCascade({rel.schema, rel.name, fk, false});
        }
      }
    }
  }

  // 2. Unified workspace + live DB object impact analysis & topological dependency discovery
  std::vector<LiveDependentNode> liveDependents;
  bool hasDependencyCycle = false;
  if (workspaceIndex != nullptr && !request.tableName.empty()) {
    const WorkspaceImpactReport report =
        request.kind == SchemaMigrationKind::RenameTable
            ? workspaceIndex->analyzeImpact(request.tableName)
            : workspaceIndex->analyzeImpact(request.tableName, request.columnName);
    plan.affectedUris = report.affectedUris;
    plan.impactSummary.scriptFileCount = report.scriptFileCount;
    plan.impactSummary.queryTabCount = report.queryTabCount;
    plan.impactSummary.viewCount = report.viewCount;
    plan.impactSummary.routineCount = report.routineCount;
    plan.impactSummary.triggerCount = report.triggerCount;

    std::unordered_map<std::string, LiveDependentNode> liveMap;
    std::unordered_set<std::string> seenLiveUris;
    auto registerLiveUri = [&](const std::string &uri, WorkspaceDocKind kind, bool direct) {
      if (kind != WorkspaceDocKind::DatabaseView &&
          kind != WorkspaceDocKind::DatabaseRoutine &&
          kind != WorkspaceDocKind::DatabaseTrigger) {
        return false;
      }
      if (!seenLiveUris.insert(uri).second) return false;
      LiveDependentNode node;
      node.uri = uri;
      node.docKind = kind;
      node.directHit = direct;
      node.objectKind = docKindLabel(kind);
      WorkspaceStubRecord rec;
      if (workspaceIndex->getRecord(uri, rec)) {
        node.objectName = rec.metadata.objectName;
        if (!rec.metadata.objectKind.empty()) node.objectKind = rec.metadata.objectKind;
        node.definition = rec.metadata.definition;
      }
      if (node.objectName.empty()) {
        const auto slash = uri.rfind('/');
        node.objectName = (slash != std::string::npos) ? uri.substr(slash + 1) : uri;
      }
      liveMap[uri] = std::move(node);
      return true;
    };

    for (const auto &hit : report.hits) {
      if (hit.role == WorkspaceRefRole::ViewDependency ||
          hit.docKind == WorkspaceDocKind::DatabaseView) {
        pushUnique(plan.dependentViews, hit.uri);
        registerLiveUri(hit.uri, WorkspaceDocKind::DatabaseView, true);
      } else if (hit.docKind == WorkspaceDocKind::DatabaseRoutine) {
        pushUnique(plan.dependentRoutines, hit.uri);
        registerLiveUri(hit.uri, WorkspaceDocKind::DatabaseRoutine, true);
      } else if (hit.docKind == WorkspaceDocKind::DatabaseTrigger) {
        pushUnique(plan.dependentTriggers, hit.uri);
        registerLiveUri(hit.uri, WorkspaceDocKind::DatabaseTrigger, true);
      }
    }

    // Transitively discover dependent live DB objects (e.g., view v_top selecting from view v_base).
    std::queue<std::string> bfs;
    for (const auto &kv : liveMap) {
      if (!kv.second.objectName.empty()) bfs.push(kv.second.objectName);
    }
    std::unordered_set<std::string> expandedNames;
    while (!bfs.empty() && liveMap.size() < 256) {
      const std::string depObjName = bfs.front();
      bfs.pop();
      if (!expandedNames.insert(lowerAsciiStr(depObjName)).second) continue;
      const auto nextHits = workspaceIndex->findUsages(depObjName);
      for (const auto &nh : nextHits) {
        if (nh.role == WorkspaceRefRole::DdlDefinition) continue;
        if (registerLiveUri(nh.uri, nh.docKind, false)) {
          if (nh.docKind == WorkspaceDocKind::DatabaseView) {
            pushUnique(plan.dependentViews, nh.uri);
            ++plan.impactSummary.viewCount;
          } else if (nh.docKind == WorkspaceDocKind::DatabaseRoutine) {
            pushUnique(plan.dependentRoutines, nh.uri);
            ++plan.impactSummary.routineCount;
          } else if (nh.docKind == WorkspaceDocKind::DatabaseTrigger) {
            pushUnique(plan.dependentTriggers, nh.uri);
            ++plan.impactSummary.triggerCount;
          }
          pushUnique(plan.affectedUris, nh.uri);
          const auto &added = liveMap.at(nh.uri);
          if (!added.objectName.empty()) bfs.push(added.objectName);
        }
      }
    }

    // Attach rename text edits for direct live DB object hits.
    if (request.kind != SchemaMigrationKind::DropColumn && !request.newName.empty()) {
      const WorkspaceRenamePlan wsRename =
          request.kind == SchemaMigrationKind::RenameTable
              ? workspaceIndex->computeWorkspaceRename(request.tableName, request.newName)
              : workspaceIndex->computeWorkspaceColumnRename(
                    request.tableName, request.columnName, request.newName);
      for (const auto &fe : wsRename.fileEdits) {
        if (const auto it = liveMap.find(fe.uri); it != liveMap.end())
          it->second.edits = fe.edits;
      }
    }

    // Topological sort of live DB objects: if B references A's object name, A comes before B.
    std::vector<std::string> liveUris;
    liveUris.reserve(liveMap.size());
    for (const auto &kv : liveMap) liveUris.push_back(kv.first);
    std::sort(liveUris.begin(), liveUris.end(), [&](const std::string &a, const std::string &b) {
      const int ta = docKindTier(liveMap.at(a).docKind);
      const int tb = docKindTier(liveMap.at(b).docKind);
      if (ta != tb) return ta < tb;
      return a < b;
    });

    std::unordered_map<std::string, std::size_t> idxByUri;
    std::unordered_map<std::string, std::vector<std::size_t>> urisByObjName;
    for (std::size_t i = 0; i < liveUris.size(); ++i) {
      idxByUri[liveUris[i]] = i;
      const std::string key = lowerAsciiStr(liveMap.at(liveUris[i]).objectName);
      if (!key.empty()) urisByObjName[key].push_back(i);
    }

    const std::size_t n = liveUris.size();
    std::vector<std::vector<std::size_t>> adj(n);
    std::vector<std::size_t> indeg(n, 0);
    for (std::size_t b = 0; b < n; ++b) {
      WorkspaceStubRecord rec;
      if (!workspaceIndex->getRecord(liveUris[b], rec)) continue;
      std::unordered_set<std::size_t> seenParents;
      for (const auto &hit : rec.hits) {
        if (hit.role == WorkspaceRefRole::DdlDefinition) continue;
        const auto pit = urisByObjName.find(lowerAsciiStr(hit.objectName));
        if (pit == urisByObjName.end()) continue;
        for (const std::size_t a : pit->second) {
          if (a == b || !seenParents.insert(a).second) continue;
          adj[a].push_back(b);
          ++indeg[b];
        }
      }
    }

    auto cmpQueue = [&](std::size_t a, std::size_t b) {
      const int ta = docKindTier(liveMap.at(liveUris[a]).docKind);
      const int tb = docKindTier(liveMap.at(liveUris[b]).docKind);
      if (ta != tb) return ta > tb;
      return liveUris[a] > liveUris[b];
    };
    std::priority_queue<std::size_t, std::vector<std::size_t>, decltype(cmpQueue)> ready(cmpQueue);
    for (std::size_t i = 0; i < n; ++i) {
      if (indeg[i] == 0) ready.push(i);
    }

    std::vector<std::size_t> topoOrder;
    topoOrder.reserve(n);
    while (!ready.empty()) {
      const std::size_t u = ready.top();
      ready.pop();
      topoOrder.push_back(u);
      for (const std::size_t v : adj[u]) {
        if (--indeg[v] == 0) ready.push(v);
      }
    }
    if (topoOrder.size() < n) {
      hasDependencyCycle = true;
      std::vector<bool> placed(n, false);
      for (const std::size_t u : topoOrder) placed[u] = true;
      for (std::size_t i = 0; i < n; ++i) {
        if (!placed[i]) topoOrder.push_back(i);
      }
    }

    liveDependents.reserve(n);
    for (const std::size_t i : topoOrder) {
      liveDependents.push_back(std::move(liveMap.at(liveUris[i])));
    }

    if (hasDependencyCycle) {
      plan.warnings.push_back("Detected circular dependency among database views/routines/triggers; verify migration order manually.");
    }
    if (report.viewDependencyCount > 0 || !plan.dependentViews.empty()) {
      plan.warnings.push_back("Found " + std::to_string(plan.dependentViews.size()) +
                              " dependent view(s) referencing target object.");
    }
    if (!plan.dependentRoutines.empty()) {
      plan.warnings.push_back("Found " + std::to_string(plan.dependentRoutines.size()) +
                              " dependent routine(s) referencing target object.");
    }
    if (!plan.dependentTriggers.empty()) {
      plan.warnings.push_back("Found " + std::to_string(plan.dependentTriggers.size()) +
                              " dependent trigger(s) referencing target object.");
    }
    if (report.readCount + report.writeCount > 0) {
      plan.warnings.push_back("Found " + std::to_string(report.readCount + report.writeCount) +
                              " active query/DML reference(s) across " +
                              std::to_string(report.affectedUris.size()) +
                              " workspace document(s).");
    }
  }

  plan.safeToApply = plan.blockingErrors.empty();

  // 3. Emit dialect-specific DDL script when minimum structural inputs exist
  if (!request.tableName.empty() &&
      (request.kind == SchemaMigrationKind::RenameTable || !request.columnName.empty()) &&
      (request.kind == SchemaMigrationKind::DropColumn || !request.newName.empty())) {
    const auto style = quoteStyleForDialect(request.dialect);
    const std::string qualifiedTable = qualifyTable(request.schemaName, request.tableName, style);
    const std::string quotedTableNew = quoteIdentifier(request.newName, style);
    const std::string qualifiedTableNew = qualifyTable(request.schemaName, request.newName, style);
    const std::string quotedColumn = quoteIdentifier(request.columnName, style);
    const std::string quotedColumnNew = quoteIdentifier(request.newName, style);

    std::ostringstream sql;
    sql << "-- Quesail Schema Migration Plan\n";
    if (plan.impactSummary.scriptFileCount + plan.impactSummary.queryTabCount +
            plan.impactSummary.viewCount + plan.impactSummary.routineCount +
            plan.impactSummary.triggerCount > 0) {
      sql << "-- Impact Summary: "
          << plan.impactSummary.scriptFileCount << " script(s), "
          << plan.impactSummary.queryTabCount << " tab(s), "
          << plan.impactSummary.viewCount << " view(s), "
          << plan.impactSummary.routineCount << " routine(s), "
          << plan.impactSummary.triggerCount << " trigger(s)\n";
    }
    if (!plan.blockingErrors.empty()) {
      sql << "-- BLOCKED (" << plan.blockingErrors.size() << " error(s)):\n";
      for (const auto &err : plan.blockingErrors)
        sql << "--   * " << err << "\n";
    }
    if (!plan.warnings.empty()) {
      sql << "-- WARNINGS (" << plan.warnings.size() << "):\n";
      for (const auto &w : plan.warnings)
        sql << "--   * " << w << "\n";
    }

    const bool transactionalDdl =
        request.wrapInTransaction &&
        (request.dialect == Dialect::PostgreSQL || request.dialect == Dialect::SQLite ||
         request.extension == SqlExtension::DuckDb || request.dialect == Dialect::SQLServer);
    if (request.wrapInTransaction && !transactionalDdl) {
      sql << "-- Note: DDL executes with implicit commit in target dialect.\n";
    }
    if (transactionalDdl) {
      sql << (request.dialect == Dialect::SQLServer ? "BEGIN TRANSACTION;\n" : "BEGIN;\n");
    }

    std::size_t stepOrder = 1;
    auto pushStep = [&](std::string objectKind,
                        std::string uri,
                        std::string objectName,
                        std::string statement,
                        MigrationConflictSeverity severity,
                        std::string note) {
      plan.orderedSteps.push_back({stepOrder++, std::move(objectKind), std::move(uri),
                                   std::move(objectName), std::move(statement),
                                   severity, std::move(note)});
    };

    if (request.emitExecutableCascadeDdl && !fkCascades.empty() &&
        request.dialect != Dialect::SQLite) {
      const bool mysqlDropFk =
          (request.dialect == Dialect::MySQL || request.dialect == Dialect::MariaDB);
      for (const auto &entry : fkCascades) {
        const std::string effSchema =
            entry.isOutgoingFromTarget
                ? (entry.childSchema.empty() ? request.schemaName : entry.childSchema)
                : entry.childSchema;
        const std::string effTable =
            (entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameTable)
                ? request.newName
                : entry.childTable;
        const std::string dropChildQual = qualifyTable(effSchema, entry.childTable, style);
        const std::string addChildQual = qualifyTable(effSchema, effTable, style);
        const std::string fkIdent = quoteIdentifier(entry.fk.name, style);
        const std::string dropStmt =
            "ALTER TABLE " + dropChildQual +
            (mysqlDropFk ? " DROP FOREIGN KEY " : " DROP CONSTRAINT ") + fkIdent + ";";
        plan.cascadeDropStatements.push_back(dropStmt);
        pushStep("foreign_key", {}, entry.fk.name, dropStmt,
                 plan.safeToApply ? MigrationConflictSeverity::Safe : MigrationConflictSeverity::Blocking,
                 "Drop dependent foreign key before altering target object");
        sql << "-- Step " << (stepOrder - 1) << " [foreign_key]: drop " << entry.fk.name << "\n";
        sql << dropStmt << "\n";

        if (request.kind != SchemaMigrationKind::DropColumn && !entry.fk.columns.empty() &&
            !entry.fk.refColumns.empty()) {
          const std::string childCols = joinQuotedColumns(
              entry.fk.columns,
              (entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameColumn)
                  ? std::string_view(request.columnName)
                  : std::string_view{},
              request.newName,
              style);
          const std::string refSchemaEff =
              entry.fk.refSchema.empty() ? request.schemaName : entry.fk.refSchema;
          const std::string refTableEff =
              (!entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameTable)
                  ? request.newName
                  : entry.fk.refTable;
          const std::string refCols = joinQuotedColumns(
              entry.fk.refColumns,
              (!entry.isOutgoingFromTarget && request.kind == SchemaMigrationKind::RenameColumn)
                  ? std::string_view(request.columnName)
                  : std::string_view{},
              request.newName,
              style);
          const std::string addStmt =
              "ALTER TABLE " + addChildQual + " ADD CONSTRAINT " + fkIdent +
              " FOREIGN KEY (" + childCols + ") REFERENCES " +
              qualifyTable(refSchemaEff, refTableEff, style) + " (" + refCols + ");";
          plan.cascadeRecreateStatements.push_back(addStmt);
        }
      }
    }

    std::string primaryStmt;
    switch (request.kind) {
    case SchemaMigrationKind::RenameTable:
      if (request.dialect == Dialect::MySQL || request.dialect == Dialect::MariaDB) {
        primaryStmt = "RENAME TABLE " + qualifiedTable + " TO " + qualifiedTableNew + ";";
      } else if (request.dialect == Dialect::SQLServer) {
        const std::string oldTarget =
            request.schemaName.empty() ? request.tableName
                                       : (request.schemaName + "." + request.tableName);
        primaryStmt = "EXEC sp_rename N'" + escapeSingleQuoted(oldTarget) + "', N'" +
                      escapeSingleQuoted(request.newName) + "';";
      } else {
        primaryStmt = "ALTER TABLE " + qualifiedTable + " RENAME TO " + quotedTableNew + ";";
      }
      break;

    case SchemaMigrationKind::RenameColumn:
      if (request.dialect == Dialect::SQLServer) {
        const std::string oldTarget =
            (request.schemaName.empty() ? request.tableName
                                        : (request.schemaName + "." + request.tableName)) +
            "." + request.columnName;
        primaryStmt = "EXEC sp_rename N'" + escapeSingleQuoted(oldTarget) + "', N'" +
                      escapeSingleQuoted(request.newName) + "', N'COLUMN';";
      } else {
        primaryStmt = "ALTER TABLE " + qualifiedTable + " RENAME COLUMN " + quotedColumn +
                      " TO " + quotedColumnNew + ";";
      }
      break;

    case SchemaMigrationKind::DropColumn:
      primaryStmt = "ALTER TABLE " + qualifiedTable + " DROP COLUMN " + quotedColumn + ";";
      break;
    }

    pushStep("table", {}, request.tableName, primaryStmt,
             plan.safeToApply ? MigrationConflictSeverity::Safe : MigrationConflictSeverity::Blocking,
             plan.safeToApply ? "Primary schema change" : "Blocked by schema conflicts");
    sql << "-- Step " << (stepOrder - 1) << " [table]: " << request.tableName << "\n";
    sql << primaryStmt << "\n";

    for (const auto &recreateStmt : plan.cascadeRecreateStatements) {
      pushStep("foreign_key", {}, {}, recreateStmt,
               plan.safeToApply ? MigrationConflictSeverity::Safe : MigrationConflictSeverity::Blocking,
               "Recreate dependent foreign key after altering target object");
      sql << "-- Step " << (stepOrder - 1) << " [foreign_key]: recreate constraint\n";
      sql << recreateStmt << "\n";
    }

    // Topologically ordered rewritten live DB objects (views -> routines -> triggers)
    if (request.includeDependentViewDrafts && !liveDependents.empty()) {
      sql << "\n-- Dependent Database Objects (topologically ordered):\n";
      for (const auto &dep : liveDependents) {
        std::string stmt;
        MigrationConflictSeverity sev = MigrationConflictSeverity::Safe;
        std::string note;
        if (!plan.safeToApply) {
          sev = MigrationConflictSeverity::Blocking;
        }
        if (dep.definition.empty()) {
          stmt = "-- Missing source DDL for " + dep.objectKind + " " + dep.objectName +
                 " (" + dep.uri + "); refresh/recreate manually.";
          if (sev == MigrationConflictSeverity::Safe) sev = MigrationConflictSeverity::Warning;
          note = "Source definition unavailable; manual review required";
        } else {
          std::string rewrittenDef = dep.edits.empty()
                                         ? dep.definition
                                         : applyTextEditsDescending(dep.definition, dep.edits);
          stmt = ensureCreateOrReplace(rewrittenDef, request.dialect);
          if (dep.definition.find('*') != std::string::npos &&
              request.kind == SchemaMigrationKind::RenameColumn) {
            if (sev == MigrationConflictSeverity::Safe) sev = MigrationConflictSeverity::Warning;
            note = "Contains wildcard '*'; verify downstream projection compatibility";
          } else if (hasDependencyCycle) {
            if (sev == MigrationConflictSeverity::Safe) sev = MigrationConflictSeverity::Warning;
            note = "Part of a dependency cycle; verify recreation order";
          } else if (!dep.directHit) {
            note = "Transitive dependent object; verify/revalidate after upstream change";
          } else if (request.kind == SchemaMigrationKind::DropColumn) {
            if (sev == MigrationConflictSeverity::Safe) sev = MigrationConflictSeverity::Warning;
            note = "Dropped column referenced; update definition manually";
          } else {
            note = "Rewritten definition in topological dependency order";
          }
          plan.rewrittenObjectStatements.push_back(stmt);
        }
        pushStep(dep.objectKind, dep.uri, dep.objectName, stmt, sev, note);
        sql << "-- Step " << (stepOrder - 1) << " [" << dep.objectKind << "] "
            << dep.objectName;
        if (sev == MigrationConflictSeverity::Blocking) sql << " [BLOCKING]";
        else if (sev == MigrationConflictSeverity::Warning) sql << " [WARNING]";
        else sql << " [SAFE]";
        sql << "\n" << stmt << "\n";
      }
    }

    if (request.includeDependentViewDrafts &&
        (!plan.dependentForeignKeys.empty() || !plan.dependentViews.empty() ||
         !plan.dependentRoutines.empty() || !plan.dependentTriggers.empty())) {
      sql << "\n-- Follow-up checklist:\n";
      for (const auto &fk : plan.dependentForeignKeys) {
        sql << "--   [FK] Verify constraint " << fk << "\n";
      }
      for (const auto &v : plan.dependentViews) {
        sql << "--   [VIEW] Refresh or recreate dependent view " << v << "\n";
      }
      for (const auto &r : plan.dependentRoutines) {
        sql << "--   [ROUTINE] Recompile or verify dependent routine " << r << "\n";
      }
      for (const auto &t : plan.dependentTriggers) {
        sql << "--   [TRIGGER] Verify dependent trigger " << t << "\n";
      }
    }

    if (transactionalDdl) {
      sql << (request.dialect == Dialect::SQLServer ? "COMMIT TRANSACTION;\n" : "COMMIT;\n");
    }

    plan.migrationSql = sql.str();
  }

  return plan;
}

} // namespace quesail::sql::compiler
