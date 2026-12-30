// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/workload_index_advisor.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

bool isPrefixOf(const std::vector<std::string> &shorter,
                const std::vector<std::string> &longer) {
  if (shorter.empty() || shorter.size() > longer.size()) return false;
  for (std::size_t i = 0; i < shorter.size(); ++i) {
    if (toLowerAscii(shorter[i]) != toLowerAscii(longer[i])) return false;
  }
  return true;
}

std::string joinCols(const std::vector<std::string> &cols, std::string_view sep) {
  std::string out;
  for (std::size_t i = 0; i < cols.size(); ++i) {
    if (i > 0) out += sep;
    out += cols[i];
  }
  return out;
}

std::string buildCreateIndexDdl(const VirtualIndexCandidate &cand) {
  std::ostringstream os;
  os << "CREATE INDEX idx_" << cand.tableName << "_" << joinCols(cand.keyColumns, "_")
     << " ON " << cand.tableName << " (" << joinCols(cand.keyColumns, ", ") << ")";
  if (!cand.includeColumns.empty()) {
    os << " INCLUDE (" << joinCols(cand.includeColumns, ", ") << ")";
  }
  os << ";";
  return os.str();
}

} // namespace

ConsolidatedIndexPlan solveWorkloadIndexPlan(
    compiler::DialectProfile profile,
    const compiler::CatalogSnapshot &catalog,
    const std::vector<WorkloadQuery> &workload,
    const WorkloadIndexSolverOptions &options,
    const PlannerOptions &plannerOpts) {
  ConsolidatedIndexPlan plan;
  plan.totalQueries = workload.size();

  // 1. Detect redundant existing indexes on the same table (exact duplicate,
  //    strict prefix of a wider existing index, or duplicating table PK).
  std::map<std::string, std::vector<const ExistingIndexSpec *>> existingByTable;
  for (const auto &idx : options.existingIndexes) {
    existingByTable[toLowerAscii(idx.tableName)].push_back(&idx);
  }
  compiler::NameResolutionContext ctx;
  ctx.dialect = profile.dialect;

  for (const auto &entry : existingByTable) {
    const auto &list = entry.second;
    const auto tblOpt = list.empty() ? std::nullopt
                                     : catalog.findTable(ctx, {list.front()->tableName});
    for (std::size_t i = 0; i < list.size(); ++i) {
      const auto *a = list[i];
      // Check against table PK.
      if (tblOpt && tblOpt->primaryKeyKnown && !tblOpt->primaryKey.empty() &&
          isPrefixOf(a->keyColumns, tblOpt->primaryKey)) {
        plan.redundantExistingIndexes.push_back(RedundantIndexFinding{
            a->indexName, a->tableName, "PRIMARY KEY(" + joinCols(tblOpt->primaryKey, ", ") + ")",
            "Existing index key is a prefix of (or identical to) the table PRIMARY KEY."});
        continue;
      }
      for (std::size_t j = 0; j < list.size(); ++j) {
        if (i == j) continue;
        const auto *b = list[j];
        if (!isPrefixOf(a->keyColumns, b->keyColumns)) continue;
        // Exact duplicate: report only the later one deterministically.
        if (a->keyColumns.size() == b->keyColumns.size() && i < j) continue;
        // Strictly narrower prefix is redundant if includeColumns are already covered by b.
        std::set<std::string> bAll;
        for (const auto &c : b->keyColumns) bAll.insert(toLowerAscii(c));
        for (const auto &c : b->includeColumns) bAll.insert(toLowerAscii(c));
        bool includesCovered = true;
        for (const auto &c : a->includeColumns) {
          if (bAll.count(toLowerAscii(c)) == 0) {
            includesCovered = false;
            break;
          }
        }
        if (includesCovered) {
          const bool exact = (a->keyColumns.size() == b->keyColumns.size());
          plan.redundantExistingIndexes.push_back(RedundantIndexFinding{
              a->indexName, a->tableName, b->indexName,
              exact ? "Duplicate key definition of existing index '" + b->indexName + "'."
                    : "Key prefix (" + joinCols(a->keyColumns, ", ") + ") is covered by '" +
                          b->indexName + "' (" + joinCols(b->keyColumns, ", ") + ")."});
          break;
        }
      }
    }
  }

  // 2. Run virtual index advisor for base workload recommendations.
  plan.baseReport = recommendVirtualIndexes(profile, catalog, workload, options.budget, plannerOpts);

  // 3. Prefix consolidation across proposed candidates on the same table.
  std::vector<VirtualIndexCandidate> candidates = plan.baseReport.recommendations;
  if (options.mergePrefixRedundantCandidates && candidates.size() > 1) {
    // Sort widest key first per table so narrower prefixes merge into wider indexes.
    std::sort(candidates.begin(), candidates.end(),
              [](const VirtualIndexCandidate &a, const VirtualIndexCandidate &b) {
                const std::string ta = toLowerAscii(a.tableName);
                const std::string tb = toLowerAscii(b.tableName);
                if (ta != tb) return ta < tb;
                return a.keyColumns.size() > b.keyColumns.size();
              });
    std::vector<VirtualIndexCandidate> merged;
    for (auto &cand : candidates) {
      bool absorbed = false;
      for (auto &wide : merged) {
        if (toLowerAscii(wide.tableName) != toLowerAscii(cand.tableName)) continue;
        if (isPrefixOf(cand.keyColumns, wide.keyColumns)) {
          // Merge include columns (capped at maxIncludeColumns) and benefited query indices.
          std::set<std::string> wideKeys;
          for (const auto &k : wide.keyColumns) wideKeys.insert(toLowerAscii(k));
          std::set<std::string> wideInc;
          for (const auto &inc : wide.includeColumns) wideInc.insert(toLowerAscii(inc));
          for (const auto &inc : cand.includeColumns) {
            const std::string l = toLowerAscii(inc);
            if (wideKeys.count(l) == 0 && wideInc.count(l) == 0 &&
                wide.includeColumns.size() < options.budget.maxIncludeColumns) {
              wide.includeColumns.push_back(inc);
              wideInc.insert(l);
            }
          }
          std::set<std::size_t> qSet(wide.benefitedQueryIndices.begin(),
                                     wide.benefitedQueryIndices.end());
          for (std::size_t qi : cand.benefitedQueryIndices) {
            if (qSet.insert(qi).second) wide.benefitedQueryIndices.push_back(qi);
          }
          wide.costReduction = std::max(wide.costReduction, cand.costReduction);
          wide.covering = wide.covering || cand.covering;
          wide.createIndexDdl = buildCreateIndexDdl(wide);
          wide.rationale += " [Consolidated prefix (" + joinCols(cand.keyColumns, ", ") + ")]";
          absorbed = true;
          break;
        }
      }
      if (!absorbed) {
        merged.push_back(std::move(cand));
      }
    }
    candidates = std::move(merged);
  }

  // 4. Write-amplification pruning.
  const double perIndexWritePenalty =
      options.writeAmplificationWeight * options.writeQueryFraction *
      std::max(1.0, plan.baseReport.totalBaselineCost) * 0.05;
  double totalReadReduction = 0.0;
  std::set<std::size_t> improvedQueries;
  for (auto &cand : candidates) {
    if (cand.costReduction > perIndexWritePenalty) {
      totalReadReduction += cand.costReduction;
      plan.estimatedWritePenalty += perIndexWritePenalty;
      for (std::size_t qi : cand.benefitedQueryIndices) improvedQueries.insert(qi);
      if (cand.createIndexDdl.empty()) cand.createIndexDdl = buildCreateIndexDdl(cand);
      plan.consolidatedRecommendations.push_back(std::move(cand));
    }
  }
  plan.netWorkloadGain = std::max(0.0, totalReadReduction - plan.estimatedWritePenalty);
  plan.queriesImproved = improvedQueries.size();
  return plan;
}

} // namespace quesail::sql::optimizer
