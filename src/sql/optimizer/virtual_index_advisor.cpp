// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/virtual_index_advisor.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>

namespace quesail::sql::optimizer {
namespace {

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool supportsIncludeClause(compiler::DialectFamily fam) noexcept {
  return fam == compiler::DialectFamily::Postgres ||
         fam == compiler::DialectFamily::SqlServer ||
         fam == compiler::DialectFamily::Db2;
}

struct TableAccessProfile {
  std::size_t queryIndex = 0;
  double weight = 1.0;
  std::string tableName;
  std::vector<std::string> qualifiedName;
  std::vector<std::string> eqCols;
  std::vector<std::string> rangeCols;
  std::vector<std::string> orderCols;
  std::vector<std::string> selectCols;
};

void appendUnique(std::vector<std::string> &vec, std::string col) {
  const std::string low = lowerAscii(col);
  for (const auto &existing : vec) {
    if (lowerAscii(existing) == low) return;
  }
  vec.push_back(std::move(col));
}

bool isPrefixCovered(const std::vector<std::string> &existingKey,
                     const std::vector<std::string> &candidateKey) {
  if (existingKey.empty() || candidateKey.empty()) return false;
  if (candidateKey.size() > existingKey.size()) return false;
  for (std::size_t i = 0; i < candidateKey.size(); ++i) {
    if (lowerAscii(existingKey[i]) != lowerAscii(candidateKey[i])) return false;
  }
  return true;
}

void collectColumnRefsInExpr(const compiler::ModelStatement &stmt,
                             compiler::ExprId id,
                             const std::map<std::size_t, std::size_t> &tableToAccessIdx,
                             const std::map<std::size_t, const compiler::TableDefinition *> &tableDefs,
                             std::vector<TableAccessProfile> &accesses,
                             bool isRange,
                             bool isOrder,
                             bool isSelect) {
  if (id == 0 || id >= stmt.expressions.size()) return;
  const auto &expr = stmt.expressions[id];
  if (compiler::isModelNameExpr(expr)) {
    std::size_t accessIdx = accesses.size();
    std::string colName;
    if (expr.binding) {
      const auto it = tableToAccessIdx.find(expr.binding->table);
      if (it != tableToAccessIdx.end()) {
        accessIdx = it->second;
        const auto defIt = tableDefs.find(expr.binding->table);
        if (defIt != tableDefs.end() && expr.binding->column < defIt->second->columns.size()) {
          colName = defIt->second->columns[expr.binding->column].name;
        } else if (!expr.name.empty()) {
          colName = expr.name.back();
        }
      }
    } else if (tableToAccessIdx.size() == 1 && !expr.name.empty()) {
      accessIdx = tableToAccessIdx.begin()->second;
      colName = expr.name.back();
    }
    if (accessIdx < accesses.size() && !colName.empty()) {
      auto &acc = accesses[accessIdx];
      if (isOrder) appendUnique(acc.orderCols, std::move(colName));
      else if (isSelect) appendUnique(acc.selectCols, std::move(colName));
      else if (isRange) appendUnique(acc.rangeCols, std::move(colName));
      else appendUnique(acc.eqCols, std::move(colName));
    }
    return;
  }
  bool childRange = isRange;
  if (compiler::isModelBinaryExpr(expr)) {
    if (expr.value == "<" || expr.value == "<=" || expr.value == ">" ||
        expr.value == ">=" || expr.value == "<>" || expr.value == "!=" ||
        expr.value == "LIKE" || expr.value == "BETWEEN") {
      childRange = true;
    }
  }
  for (compiler::ExprId op : expr.operands) {
    collectColumnRefsInExpr(stmt, op, tableToAccessIdx, tableDefs, accesses,
                            childRange, isOrder, isSelect);
  }
}

std::string buildIndexDdl(const compiler::DialectSpec &spec,
                          const std::string &tableName,
                          const std::vector<std::string> &keyCols,
                          const std::vector<std::string> &includeCols) {
  std::string idxName = "idx_" + lowerAscii(tableName);
  for (const auto &c : keyCols) idxName += "_" + lowerAscii(c);
  if (idxName.size() > 60) idxName.resize(60);

  std::string ddl = "CREATE INDEX " + idxName + " ON " + tableName + " (";
  for (std::size_t i = 0; i < keyCols.size(); ++i) {
    if (i > 0) ddl += ", ";
    ddl += keyCols[i];
  }
  ddl += ")";
  if (!includeCols.empty() && supportsIncludeClause(spec.family)) {
    ddl += " INCLUDE (";
    for (std::size_t i = 0; i < includeCols.size(); ++i) {
      if (i > 0) ddl += ", ";
      ddl += includeCols[i];
    }
    ddl += ")";
  }
  ddl += ";";
  return ddl;
}

double estimateTableRows(const PlannerOptions &opts, const std::string &tableName) {
  (void)tableName;
  return opts.assumedRows > 0.0 ? opts.assumedRows : 100000.0;
}

double estimateRowBytes(const compiler::TableDefinition &tbl) {
  double bytes = 16.0;
  for (const auto &col : tbl.columns) {
    switch (col.type) {
    case compiler::ValueType::Integer: bytes += 8.0; break;
    case compiler::ValueType::Decimal: bytes += 16.0; break;
    case compiler::ValueType::Boolean: bytes += 1.0; break;
    case compiler::ValueType::String: bytes += 32.0; break;
    case compiler::ValueType::Binary: bytes += 64.0; break;
    default: bytes += 16.0; break;
    }
  }
  return bytes;
}

std::string indexSignatureKey(const std::string &tableName,
                              const std::vector<std::string> &keyCols,
                              const std::vector<std::string> &includeCols) {
  std::string k = lowerAscii(tableName) + "(";
  for (std::size_t i = 0; i < keyCols.size(); ++i) {
    if (i > 0) k += ",";
    k += lowerAscii(keyCols[i]);
  }
  k += ")|";
  for (std::size_t i = 0; i < includeCols.size(); ++i) {
    if (i > 0) k += ",";
    k += lowerAscii(includeCols[i]);
  }
  return k;
}

} // namespace

VirtualIndexAdviceReport recommendVirtualIndexes(
    compiler::DialectProfile profile,
    const compiler::CatalogSnapshot &catalog,
    const std::vector<WorkloadQuery> &workload,
    const VirtualIndexBudget &budget,
    const PlannerOptions &plannerOpts) {
  VirtualIndexAdviceReport report;
  const auto &spec = compiler::dialectSpecFor(profile);
  const auto policy = optimizerDialectPolicy(profile);
  const CostModelContext baseCtx = CostModelContext::fromOptions(plannerOpts, policy);
  DefaultCostModel costModel;

  compiler::NameResolutionContext names;
  names.dialect = profile.dialect;
  compiler::LanguageOptions langOpts;
  langOpts.extension = profile.extension;

  std::vector<TableAccessProfile> accesses;
  std::map<std::string, compiler::TableDefinition> resolvedTables;

  for (std::size_t qi = 0; qi < workload.size(); ++qi) {
    const auto &wq = workload[qi];
    if (wq.sql.empty() || wq.weight <= 0.0) continue;
    const auto comp = compiler::compile(profile.dialect, wq.sql, langOpts, &catalog, names);
    if (!comp || !comp->syntaxValid || comp->model.queries.empty()) {
      if (comp) {
        report.diagnostics.insert(report.diagnostics.end(),
                                  comp->diagnostics.begin(), comp->diagnostics.end());
      }
      continue;
    }
    const auto &stmt = comp->model.queries.front();
    std::map<std::size_t, std::size_t> tableToAccessIdx;
    std::map<std::size_t, const compiler::TableDefinition *> tableDefs;
    for (std::size_t ti = 0; ti < stmt.tables.size(); ++ti) {
      const auto &tbl = stmt.tables[ti];
      if (tbl.pseudo || tbl.query != 0 || tbl.name.empty()) continue;
      const auto def = catalog.findTable(names, tbl.name);
      if (!def) continue;
      TableAccessProfile acc;
      acc.queryIndex = qi;
      acc.weight = wq.weight;
      acc.tableName = def->name;
      acc.qualifiedName = tbl.name;
      tableToAccessIdx[ti] = accesses.size();
      auto itDef = resolvedTables.emplace(lowerAscii(def->name), *def).first;
      tableDefs[ti] = &itDef->second;
      accesses.push_back(std::move(acc));
    }
    if (stmt.where != 0) {
      collectColumnRefsInExpr(stmt, stmt.where, tableToAccessIdx, tableDefs, accesses,
                              false, false, false);
    }
    for (const auto &rel : stmt.relations) {
      if (rel.condition != 0) {
        collectColumnRefsInExpr(stmt, rel.condition, tableToAccessIdx, tableDefs, accesses,
                                false, false, false);
      }
    }
    for (const auto &ob : stmt.orderBy) {
      collectColumnRefsInExpr(stmt, ob.expression, tableToAccessIdx, tableDefs, accesses,
                              false, true, false);
    }
    for (const auto &gb : stmt.groupBy) {
      collectColumnRefsInExpr(stmt, gb, tableToAccessIdx, tableDefs, accesses,
                              false, true, false);
    }
    for (const auto &proj : stmt.projections) {
      collectColumnRefsInExpr(stmt, proj.expression, tableToAccessIdx, tableDefs, accesses,
                              false, false, true);
    }
  }

  // Baseline cost per table access (full scan + optional sort).
  std::vector<double> accessBaseline(accesses.size(), 0.0);
  for (std::size_t ai = 0; ai < accesses.size(); ++ai) {
    const auto &acc = accesses[ai];
    const auto &def = resolvedTables[lowerAscii(acc.tableName)];
    const double rows = estimateTableRows(plannerOpts, acc.tableName);
    const double rowBytes = estimateRowBytes(def);
    CostEstimate scan = costModel.estimateScan(baseCtx, rows, rowBytes);
    double total = scan.score(plannerOpts.weights) +
                   (acc.orderCols.empty()
                        ? 0.0
                        : costModel.estimateSort(baseCtx, rows * 0.1, rowBytes)
                              .score(plannerOpts.weights));
    accessBaseline[ai] = total * acc.weight;
    report.totalBaselineCost += accessBaseline[ai];
  }

  // Collect existing index key prefixes per table so we never recommend duplicates.
  std::map<std::string, std::vector<std::vector<std::string>>> existingIndexes;
  for (const auto &kv : resolvedTables) {
    auto &list = existingIndexes[kv.first];
    if (!kv.second.primaryKey.empty()) list.push_back(kv.second.primaryKey);
    for (const auto &uk : kv.second.strictUniqueKeys) {
      if (!uk.empty()) list.push_back(uk);
    }
    const auto idxNames = catalog.listTableIndexes(names, {kv.second.name}, 64);
    for (const auto &iname : idxNames) {
      auto keys = catalog.tableIndexKeys(names, {kv.second.name}, iname);
      if (!keys.empty()) list.push_back(std::move(keys));
    }
  }

  // Enumerate candidate composite (+ optional INCLUDE) indexes.
  std::map<std::string, VirtualIndexCandidate> uniqueCandidates;
  for (const auto &acc : accesses) {
    if (acc.eqCols.empty() && acc.rangeCols.empty() && acc.orderCols.empty()) continue;
    std::vector<std::string> keyCols;
    for (const auto &c : acc.eqCols) {
      if (keyCols.size() >= budget.maxKeyColumns) break;
      appendUnique(keyCols, c);
    }
    for (const auto &c : acc.rangeCols) {
      if (keyCols.size() >= budget.maxKeyColumns) break;
      appendUnique(keyCols, c);
    }
    for (const auto &c : acc.orderCols) {
      if (keyCols.size() >= budget.maxKeyColumns) break;
      appendUnique(keyCols, c);
    }
    if (keyCols.empty()) continue;

    // Skip if already covered by an existing PK/index prefix.
    const auto &existing = existingIndexes[lowerAscii(acc.tableName)];
    const bool coveredByExisting = std::any_of(existing.begin(), existing.end(),
                                               [&](const auto &ex) { return isPrefixCovered(ex, keyCols); });
    if (coveredByExisting) continue;

    std::vector<std::string> incCols;
    if (supportsIncludeClause(spec.family)) {
      for (const auto &sc : acc.selectCols) {
        if (incCols.size() >= budget.maxIncludeColumns) break;
        const std::string low = lowerAscii(sc);
        const bool inKey = std::any_of(keyCols.begin(), keyCols.end(),
                                       [&](const auto &k) { return lowerAscii(k) == low; });
        if (!inKey) appendUnique(incCols, sc);
      }
    }

    const std::string sig = indexSignatureKey(acc.tableName, keyCols, incCols);
    if (uniqueCandidates.count(sig)) continue;

    VirtualIndexCandidate cand;
    cand.tableName = acc.tableName;
    cand.keyColumns = keyCols;
    cand.includeColumns = incCols;
    const std::size_t colBytes = (keyCols.size() * 12u) + (incCols.size() * 16u) + 8u;
    const double rows = estimateTableRows(plannerOpts, acc.tableName);
    cand.estimatedSizeBytes = static_cast<std::uint64_t>(rows * static_cast<double>(colBytes) * 1.2);
    cand.createIndexDdl = buildIndexDdl(spec, acc.tableName, keyCols, incCols);
    cand.covering = !incCols.empty() || acc.selectCols.empty();
    uniqueCandidates.emplace(sig, std::move(cand));
  }

  // Evaluate candidate cost impact for each access.
  auto evalWithCandidate = [&](const VirtualIndexCandidate &cand,
                               const TableAccessProfile &acc) -> double {
    if (lowerAscii(cand.tableName) != lowerAscii(acc.tableName)) {
      return -1.0;
    }
    std::size_t matchedPrefix = 0;
    for (const auto &kc : cand.keyColumns) {
      const std::string low = lowerAscii(kc);
      const bool isEq = std::any_of(acc.eqCols.begin(), acc.eqCols.end(),
                                    [&](const auto &c) { return lowerAscii(c) == low; });
      const bool isRange = std::any_of(acc.rangeCols.begin(), acc.rangeCols.end(),
                                       [&](const auto &c) { return lowerAscii(c) == low; });
      if (isEq || isRange) {
        ++matchedPrefix;
        if (isRange) break;
      } else {
        break;
      }
    }
    if (matchedPrefix == 0) return -1.0;
    const auto &def = resolvedTables[lowerAscii(acc.tableName)];
    const double rows = estimateTableRows(plannerOpts, acc.tableName);
    const double rowBytes = estimateRowBytes(def);
    const double selectivity = std::pow(0.05, static_cast<double>(matchedPrefix));
    const double accessRows = std::max(1.0, rows * selectivity);
    const std::size_t residuals = acc.eqCols.size() + acc.rangeCols.size() -
                                  std::min(matchedPrefix, acc.eqCols.size() + acc.rangeCols.size());
    CostEstimate lookup = costModel.estimateIndexLookup(
        baseCtx, rows, accessRows, matchedPrefix, residuals, cand.covering);
    double cost = lookup.score(plannerOpts.weights);
    // Avoid sort cost if index keys cover ORDER BY prefix.
    if (!acc.orderCols.empty() && !isPrefixCovered(cand.keyColumns, acc.orderCols)) {
      cost += costModel.estimateSort(baseCtx, accessRows, rowBytes).score(plannerOpts.weights);
    }
    return cost * acc.weight;
  };

  std::vector<double> currentAccessCost = accessBaseline;
  std::uint64_t usedBytes = 0;
  std::set<std::string> selectedKeys;

  while (report.recommendations.size() < budget.maxIndexes) {
    VirtualIndexCandidate *bestCand = nullptr;
    std::string bestSig;
    double bestGain = 0.0;
    std::vector<double> bestNewCosts;
    std::vector<std::size_t> bestQueries;

    for (auto &kv : uniqueCandidates) {
      if (selectedKeys.count(kv.first)) continue;
      auto &cand = kv.second;
      if (usedBytes + cand.estimatedSizeBytes > budget.maxStorageBytes) continue;

      double gain = 0.0;
      double totalBase = 0.0;
      double totalWhatIf = 0.0;
      std::vector<double> trialCosts = currentAccessCost;
      std::set<std::size_t> benefited;

      for (std::size_t ai = 0; ai < accesses.size(); ++ai) {
        const double whatIf = evalWithCandidate(cand, accesses[ai]);
        if (whatIf >= 0.0 && whatIf < currentAccessCost[ai]) {
          gain += currentAccessCost[ai] - whatIf;
          totalBase += currentAccessCost[ai];
          totalWhatIf += whatIf;
          trialCosts[ai] = whatIf;
          benefited.insert(accesses[ai].queryIndex);
        }
      }

      if (totalBase <= 0.0 || (gain / totalBase) < budget.minBenefitRatio) continue;
      const double score = gain;
      if (score > bestGain) {
        bestGain = score;
        bestCand = &cand;
        bestSig = kv.first;
        cand.baselineCost = totalBase;
        cand.whatIfCost = totalWhatIf;
        cand.costReduction = gain;
        cand.benefitRatio = gain / totalBase;
        bestNewCosts = std::move(trialCosts);
        bestQueries.assign(benefited.begin(), benefited.end());
      }
    }

    if (!bestCand) break;
    bestCand->benefitedQueryIndices = std::move(bestQueries);
    bestCand->rationale = "Equality-first composite index reduces estimated cost by " +
                          std::to_string(static_cast<int>(std::round(bestCand->benefitRatio * 100.0))) +
                          "% across " + std::to_string(bestCand->benefitedQueryIndices.size()) +
                          " workload query(ies).";
    usedBytes += bestCand->estimatedSizeBytes;
    selectedKeys.insert(bestSig);
    currentAccessCost = std::move(bestNewCosts);
    report.recommendations.push_back(*bestCand);
  }

  double projected = 0.0;
  for (double c : currentAccessCost) projected += c;
  report.totalProjectedCost = projected;
  if (report.totalBaselineCost > 0.0) {
    report.totalReductionRatio =
        (report.totalBaselineCost - report.totalProjectedCost) / report.totalBaselineCost;
  }
  return report;
}

} // namespace quesail::sql::optimizer
