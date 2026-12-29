#include "quesail/sql/compiler/schema_migration_pipeline.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <queue>
#include <set>
#include <sstream>

namespace quesail::sql::compiler {
namespace {

std::string upperStr(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string trimStr(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return std::string(s);
}

std::string joinQualified(const std::vector<std::string> &parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i) out += '.';
    out += parts[i];
  }
  return out;
}

std::string stripSchemaIfNeeded(const std::vector<std::string> &parts) {
  if (parts.empty()) return {};
  return upperStr(parts.back());
}

std::string fullObjectKey(const std::vector<std::string> &parts) {
  if (parts.empty()) return {};
  return upperStr(joinQualified(parts));
}

std::vector<std::string> splitScriptStatements(Dialect dialect,
                                               const std::string &sql,
                                               LanguageOptions options) {
  std::vector<std::string> stmts;
  const auto cstRes = cst::parseSqlCst(dialect, sql, options);
  const auto root = cstRes.redRoot();
  if (root) {
    for (const auto &ch : root->children()) {
      if (ch->kind() == cst::SyntaxKind::Statement) {
        const std::string text = trimStr(ch->toText());
        if (!text.empty() && text != ";") stmts.push_back(text);
      }
    }
  }
  if (!stmts.empty()) return stmts;
  const std::string trimmed = trimStr(sql);
  if (!trimmed.empty()) stmts.push_back(trimmed);
  return stmts;
}

enum class RawStmtKind {
  TypeOrSequence,
  Table,
  View,
  IndexOrAlterFk,
  RoutineOrTrigger,
  Other
};

bool containsRoutineKeyword(const std::string &sql) {
  std::string head = upperStr(sql.substr(0, std::min<std::size_t>(sql.size(), 256)));
  auto hasWord = [&](std::string_view w) {
    std::size_t pos = 0;
    while ((pos = head.find(w, pos)) != std::string::npos) {
      const bool leftOk = pos == 0 || !std::isalnum(static_cast<unsigned char>(head[pos - 1]));
      const std::size_t end = pos + w.size();
      const bool rightOk = end >= head.size() || !std::isalnum(static_cast<unsigned char>(head[end]));
      if (leftOk && rightOk) return true;
      pos = end;
    }
    return false;
  };
  return (hasWord("CREATE") || hasWord("ALTER") || hasWord("REPLACE")) &&
         (hasWord("PROCEDURE") || hasWord("FUNCTION") || hasWord("TRIGGER") || hasWord("PACKAGE"));
}

struct ClassifiedObject {
  std::size_t originalIndex = 0;
  MigrationStage stage = MigrationStage::Tables;
  std::string objectName;
  std::string shortKey;
  std::string fullKey;
  std::string sourceSql;
  std::set<std::string> dependencies; // referenced object shortKeys/fullKeys
  std::vector<BasicConstraint<std::string, std::vector<std::string>>> foreignKeys;
};

struct DeferredFkEdge {
  std::string sourceTableSql;
  std::string constraintName;
  std::vector<std::string> columns;
  std::string targetTableSql;
  std::vector<std::string> targetColumns;
};

std::string buildAlterAddFkSql(const DeferredFkEdge &fk, Dialect dialect) {
  const char qOpen = syntaxDialectTraits(dialect).isMySql ? '`' : (syntaxDialectTraits(dialect).isSqlServer ? '[' : '"');
  const char qClose = syntaxDialectTraits(dialect).isSqlServer ? ']' : qOpen;
  auto quotePart = [&](const std::string &s) -> std::string {
    if (s.find(qOpen) != std::string::npos || s.find('.') != std::string::npos) return s;
    return std::string(1, qOpen) + s + std::string(1, qClose);
  };
  auto joinCols = [&](const std::vector<std::string> &cols) {
    std::string out;
    for (std::size_t i = 0; i < cols.size(); ++i) {
      if (i) out += ", ";
      out += quotePart(cols[i]);
    }
    return out;
  };
  std::ostringstream oss;
  oss << "ALTER TABLE " << fk.sourceTableSql << " ADD ";
  if (!fk.constraintName.empty())
    oss << "CONSTRAINT " << quotePart(fk.constraintName) << " ";
  oss << "FOREIGN KEY (" << joinCols(fk.columns) << ") REFERENCES " << fk.targetTableSql
      << " (" << joinCols(fk.targetColumns) << ");";
  return oss.str();
}

std::string stripNamedFkConstraintFromCreateTable(const std::string &sql,
                                                  const BasicConstraint<std::string, std::vector<std::string>> &fk,
                                                  const Compilation *comp) {
  if (fk.origin.begin >= fk.origin.end || fk.origin.end > sql.size())
    return sql;
  std::size_t cutBegin = fk.origin.begin;
  std::size_t cutEnd = fk.origin.end;
  // Walk left across preceding comma and whitespace/newlines cleanly
  while (cutBegin > 0 && std::isspace(static_cast<unsigned char>(sql[cutBegin - 1])))
    --cutBegin;
  if (cutBegin > 0 && sql[cutBegin - 1] == ',') {
    --cutBegin;
  } else {
    // FK might be first item followed by comma
    std::size_t nextPos = cutEnd;
    while (nextPos < sql.size() && std::isspace(static_cast<unsigned char>(sql[nextPos])))
      ++nextPos;
    if (nextPos < sql.size() && sql[nextPos] == ',')
      cutEnd = nextPos + 1;
  }
  (void)comp;
  if (cutBegin >= cutEnd || cutEnd > sql.size()) return sql;
  std::string out = sql;
  out.erase(cutBegin, cutEnd - cutBegin);
  return out;
}

std::vector<std::size_t> topologicalSortGroup(const std::vector<ClassifiedObject> &objs,
                                              const std::vector<std::size_t> &indices,
                                              std::set<std::pair<std::size_t, std::size_t>> *cycleBackEdges = nullptr) {
  const std::size_t n = indices.size();
  std::map<std::string, std::size_t> nameToLocal;
  for (std::size_t li = 0; li < n; ++li) {
    const auto &obj = objs[indices[li]];
    if (!obj.fullKey.empty()) nameToLocal.emplace(obj.fullKey, li);
    if (!obj.shortKey.empty()) nameToLocal.emplace(obj.shortKey, li);
  }
  std::vector<std::vector<std::size_t>> adj(n);
  std::vector<std::size_t> indeg(n, 0);
  std::set<std::pair<std::size_t, std::size_t>> edges;
  for (std::size_t li = 0; li < n; ++li) {
    for (const auto &dep : objs[indices[li]].dependencies) {
      const auto it = nameToLocal.find(dep);
      if (it == nameToLocal.end() || it->second == li) continue;
      if (edges.insert({it->second, li}).second) {
        adj[it->second].push_back(li);
        ++indeg[li];
      }
    }
  }

  std::priority_queue<std::size_t, std::vector<std::size_t>, std::greater<std::size_t>> q;
  for (std::size_t li = 0; li < n; ++li) {
    if (indeg[li] == 0) q.push(li);
  }
  std::vector<std::size_t> order;
  std::vector<bool> placed(n, false);
  while (order.size() < n) {
    if (q.empty()) {
      // Pick earliest unplaced node to break dependency cycle deterministically
      std::size_t pick = 0;
      while (pick < n && placed[pick]) ++pick;
      if (cycleBackEdges) {
        for (const auto &[u, v] : edges) {
          if (v == pick && !placed[u])
            cycleBackEdges->insert({indices[u], indices[v]});
        }
      }
      placed[pick] = true;
      order.push_back(indices[pick]);
      for (const std::size_t nxt : adj[pick]) {
        if (--indeg[nxt] == 0 && !placed[nxt]) q.push(nxt);
      }
      continue;
    }
    const std::size_t cur = q.top();
    q.pop();
    if (placed[cur]) continue;
    placed[cur] = true;
    order.push_back(indices[cur]);
    for (const std::size_t nxt : adj[cur]) {
      if (--indeg[nxt] == 0 && !placed[nxt]) q.push(nxt);
    }
  }
  return order;
}

void mergeFidelity(ConversionFidelityReport &dst, const ConversionFidelityReport &src,
                   std::size_t stmtIndex) {
  dst.exactCount += src.exactCount;
  dst.equivalentCount += src.equivalentCount;
  dst.approximateCount += src.approximateCount;
  dst.manualReviewCount += src.manualReviewCount;
  dst.unsupportedCount += src.unsupportedCount;
  for (auto entry : src.entries) {
    entry.statement = stmtIndex;
    dst.entries.push_back(std::move(entry));
  }
  auto rank = [](FidelityLevel l) {
    switch (l) {
    case FidelityLevel::Exact: return 0;
    case FidelityLevel::SemanticallyEquivalent: return 1;
    case FidelityLevel::Approximate: return 2;
    case FidelityLevel::ManualReviewRequired: return 3;
    case FidelityLevel::Unsupported: return 4;
    }
    return 0;
  };
  if (rank(src.overall) > rank(dst.overall))
    dst.overall = src.overall;
}

const char *stageBanner(MigrationStage s) {
  switch (s) {
  case MigrationStage::TypesAndSequences: return "-- === Stage 1: Types & Sequences ===";
  case MigrationStage::Tables: return "-- === Stage 2: Tables ===";
  case MigrationStage::Views: return "-- === Stage 3: Views ===";
  case MigrationStage::IndexesAndDeferredForeignKeys: return "-- === Stage 4: Indexes & Deferred Foreign Keys ===";
  case MigrationStage::RoutinesAndTriggers: return "-- === Stage 5: Routines & Triggers ===";
  }
  return "";
}

} // namespace

TopologicalMigrationResult planTopologicalSchemaConversion(
    Dialect source,
    Dialect target,
    const std::string &scriptSql,
    ConversionOptions options) {
  TopologicalMigrationResult result;
  result.source = source;
  result.target = target;

  ConversionOptions effective = options;
  if (effective.mode == ConversionMode::Strict)
    effective.mode = ConversionMode::Portable;

  const auto rawStatements = splitScriptStatements(source, scriptSql, effective.language);
  std::vector<ClassifiedObject> objects;
  std::vector<std::shared_ptr<Compilation>> compilations;

  for (std::size_t idx = 0; idx < rawStatements.size(); ++idx) {
    const std::string &stmtSql = rawStatements[idx];
    ClassifiedObject obj;
    obj.originalIndex = idx;
    obj.sourceSql = stmtSql;

    if (containsRoutineKeyword(stmtSql)) {
      obj.stage = MigrationStage::RoutinesAndTriggers;
      auto rc = compileRoutine(source, stmtSql, effective.language, effective.catalog, effective.names);
      const auto rSummary = inspectRoutineSummary(rc);
      obj.objectName = joinQualified(rSummary.name);
      obj.fullKey = fullObjectKey(rSummary.name);
      obj.shortKey = stripSchemaIfNeeded(rSummary.name);
      objects.push_back(std::move(obj));
      compilations.push_back(nullptr);
      continue;
    }

    auto comp = compile(source, stmtSql, effective.language, effective.catalog, effective.names);
    if (comp && !comp->model.empty()) {
      const auto &m = comp->model.queries.front();
      if (m.ddl) {
        const auto &d = *m.ddl;
        obj.objectName = joinQualified(d.name);
        obj.fullKey = fullObjectKey(d.name);
        obj.shortKey = stripSchemaIfNeeded(d.name);
        switch (d.object) {
        case ObjectKind::Type:
        case ObjectKind::Sequence:
          obj.stage = MigrationStage::TypesAndSequences;
          break;
        case ObjectKind::Table:
          obj.stage = MigrationStage::Tables;
          for (const auto &k : d.constraints) {
            if (k.kind == ConstraintKind::ForeignKey && !k.referencedTable.empty()) {
              obj.dependencies.insert(fullObjectKey(k.referencedTable));
              obj.dependencies.insert(stripSchemaIfNeeded(k.referencedTable));
              obj.foreignKeys.push_back(k);
            }
          }
          for (const auto &col : d.definitions) {
            for (const auto &k : col.constraints) {
              if (k.kind == ConstraintKind::ForeignKey && !k.referencedTable.empty()) {
                obj.dependencies.insert(fullObjectKey(k.referencedTable));
                obj.dependencies.insert(stripSchemaIfNeeded(k.referencedTable));
                obj.foreignKeys.push_back(k);
              }
            }
          }
          break;
        case ObjectKind::View:
        case ObjectKind::MaterializedView:
          obj.stage = MigrationStage::Views;
          for (const auto &mq : comp->model.queries) {
            for (const auto &t : mq.tables) {
              if (!t.name.empty()) {
                obj.dependencies.insert(fullObjectKey(t.name));
                obj.dependencies.insert(stripSchemaIfNeeded(t.name));
              }
            }
          }
          break;
        case ObjectKind::Index:
          obj.stage = MigrationStage::IndexesAndDeferredForeignKeys;
          if (!d.indexedTable.empty()) {
            obj.dependencies.insert(fullObjectKey(d.indexedTable));
            obj.dependencies.insert(stripSchemaIfNeeded(d.indexedTable));
          }
          break;
        default:
          if (m.kind == StatementKind::Alter) {
            obj.stage = MigrationStage::IndexesAndDeferredForeignKeys;
          } else {
            obj.stage = MigrationStage::Tables;
          }
          break;
        }
      } else {
        obj.stage = MigrationStage::IndexesAndDeferredForeignKeys;
      }
    } else {
      obj.stage = MigrationStage::Tables;
    }
    objects.push_back(std::move(obj));
    compilations.push_back(std::move(comp));
  }

  std::vector<std::size_t> stageBuckets[5];
  for (std::size_t i = 0; i < objects.size(); ++i)
    stageBuckets[static_cast<int>(objects[i].stage)].push_back(i);

  std::set<std::pair<std::size_t, std::size_t>> cyclicPairs;
  std::vector<std::size_t> orderedTables =
      topologicalSortGroup(objects, stageBuckets[static_cast<int>(MigrationStage::Tables)], &cyclicPairs);
  std::vector<std::size_t> orderedViews =
      topologicalSortGroup(objects, stageBuckets[static_cast<int>(MigrationStage::Views)]);

  std::vector<std::string> deferredFkSourceSqls;
  if (!cyclicPairs.empty()) {
    std::map<std::size_t, std::size_t> tablePos;
    for (std::size_t pos = 0; pos < orderedTables.size(); ++pos)
      tablePos[orderedTables[pos]] = pos;

    for (const std::size_t ti : orderedTables) {
      auto &obj = objects[ti];
      if (obj.foreignKeys.empty()) continue;
      // If an FK references a table placed later (cycle broken), defer that FK to Stage 4!
      for (const auto &fk : obj.foreignKeys) {
        const std::string refFull = fullObjectKey(fk.referencedTable);
        const std::string refShort = stripSchemaIfNeeded(fk.referencedTable);
        bool pointsForward = false;
        for (const std::size_t otherIdx : orderedTables) {
          if (otherIdx == ti) continue;
          const auto &other = objects[otherIdx];
          if (other.fullKey == refFull || other.shortKey == refShort) {
            if (tablePos[otherIdx] > tablePos[ti]) pointsForward = true;
            break;
          }
        }
        if (pointsForward && !fk.columns.empty() && !fk.referencedColumns.empty()) {
          const std::string stripped =
              stripNamedFkConstraintFromCreateTable(obj.sourceSql, fk, compilations[ti].get());
          if (stripped != obj.sourceSql) {
            obj.sourceSql = stripped;
            DeferredFkEdge edge;
            edge.sourceTableSql = obj.objectName;
            edge.constraintName = fk.name.value_or("");
            edge.columns = fk.columns;
            edge.targetTableSql = joinQualified(fk.referencedTable);
            edge.targetColumns = fk.referencedColumns;
            deferredFkSourceSqls.push_back(buildAlterAddFkSql(edge, source));
            ++result.cyclicForeignKeysDeferred;
          }
        }
      }
    }
  }

  std::ostringstream combined;
  bool anyFailed = false;
  std::size_t stmtCounter = 0;

  auto convertAndAppend = [&](MigrationStage stage, const std::string &objName,
                              const std::string &srcSql, bool isDeferredFk,
                              bool &printedStageHeader) {
    ConversionResult cr = convertSql(source, target, srcSql, effective);
    MigrationStageItem item;
    item.stage = stage;
    item.objectName = objName;
    item.sourceSql = srcSql;
    item.targetSql = cr.sql;
    item.deferredForeignKey = isDeferredFk;
    item.diagnostics = cr.diagnostics;
    item.fidelity = cr.fidelity;
    ++stmtCounter;
    mergeFidelity(result.fidelity, cr.fidelity, stmtCounter);
    if (!cr.diagnostics.empty() || !cr.targetValidated) {
      anyFailed = true;
      for (const auto &d : cr.diagnostics)
        result.diagnostics.push_back(d);
    }
    if (!item.targetSql.empty()) {
      if (!printedStageHeader) {
        if (combined.tellp() > 0) combined << "\n";
        combined << stageBanner(stage) << "\n";
        printedStageHeader = true;
      }
      combined << trimStr(item.targetSql) << "\n";
    }
    result.items.push_back(std::move(item));
  };

  auto runStage = [&](MigrationStage stage, const std::vector<std::size_t> &indices) {
    bool header = false;
    for (const std::size_t idx : indices) {
      convertAndAppend(stage, objects[idx].objectName, objects[idx].sourceSql, false, header);
    }
    if (stage == MigrationStage::IndexesAndDeferredForeignKeys) {
      for (const auto &fkSql : deferredFkSourceSqls) {
        convertAndAppend(stage, "FOREIGN KEY", fkSql, true, header);
      }
    }
  };

  runStage(MigrationStage::TypesAndSequences, stageBuckets[0]);
  runStage(MigrationStage::Tables, orderedTables);
  runStage(MigrationStage::Views, orderedViews);
  runStage(MigrationStage::IndexesAndDeferredForeignKeys, stageBuckets[3]);
  runStage(MigrationStage::RoutinesAndTriggers, stageBuckets[4]);

  result.combinedSql = combined.str();
  result.targetValidated = !anyFailed && !result.items.empty();
  return result;
}

} // namespace quesail::sql::compiler
