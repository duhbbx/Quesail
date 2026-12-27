#include "quesail/sql/optimizer/explain_feedback.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

namespace quesail::sql::optimizer {
namespace {

std::string bareLowerName(std::string_view name) {
  while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front())))
    name.remove_prefix(1);
  while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back())))
    name.remove_suffix(1);
  const auto dot = name.rfind('.');
  if (dot != std::string_view::npos) name = name.substr(dot + 1);
  while (!name.empty() && (name.front() == '"' || name.front() == '`' || name.front() == '['))
    name.remove_prefix(1);
  while (!name.empty() && (name.back() == '"' || name.back() == '`' || name.back() == ']'))
    name.remove_suffix(1);
  std::string out(name);
  for (char &ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}

bool isJoinNodeType(std::string_view nodeType) {
  std::string lower(nodeType);
  for (char &ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return lower.find("join") != std::string::npos || lower.find("nested loop") != std::string::npos;
}

void collectSubtreeTables(const LivePlanNode &node, std::vector<std::string> &out) {
  if (!node.relation.empty()) {
    const std::string bare = bareLowerName(node.relation);
    if (!bare.empty()) out.push_back(bare);
  }
  for (const auto &c : node.children) collectSubtreeTables(c, out);
}

void walkLiveNodeForFeedback(
    const LivePlanNode &node,
    const std::unordered_map<std::string, double> &localScanRows,
    ExplainFeedback &fb,
    std::vector<double> &ratios) {
  if (!node.relation.empty()) {
    const std::string bare = bareLowerName(node.relation);
    if (!bare.empty()) {
      TableCardinalityFeedback entry;
      entry.tableName = bare;
      entry.estimatedRows = std::max(0.0, node.estimatedRows);
      entry.observedOutputRows = std::max(0.0, node.actualRows.value_or(node.estimatedRows));
      entry.observedScanRows = entry.observedOutputRows + std::max(0.0, node.rowsRemovedByFilter.value_or(0.0));
      entry.hasActualRows = node.actualRows.has_value();
      entry.indexUsed = node.indexName;
      double refEst = std::max(1.0, entry.estimatedRows);
      if (auto it = localScanRows.find(bare); it != localScanRows.end() && it->second > 0.0) {
        refEst = std::max(1.0, it->second);
      }
      entry.selectivityScale = std::clamp(std::max(1.0, entry.observedOutputRows) / refEst, 1e-4, 1e4);
      if (entry.hasActualRows) {
        fb.hasActualStats = true;
        ratios.push_back(entry.selectivityScale);
      }
      auto existing = std::find_if(fb.tables.begin(), fb.tables.end(), [&](const auto &t) {
        return t.tableName == bare;
      });
      if (existing == fb.tables.end()) {
        fb.tables.push_back(std::move(entry));
      } else if (entry.hasActualRows && (!existing->hasActualRows || entry.observedScanRows > existing->observedScanRows)) {
        *existing = std::move(entry);
      }
    }
  }

  if (node.children.size() >= 2 || isJoinNodeType(node.nodeType)) {
    std::vector<std::string> tables;
    collectSubtreeTables(node, tables);
    std::sort(tables.begin(), tables.end());
    tables.erase(std::unique(tables.begin(), tables.end()), tables.end());
    if (tables.size() >= 2) {
      JoinCardinalityFeedback jfb;
      jfb.tables = std::move(tables);
      jfb.estimatedRows = std::max(0.0, node.estimatedRows);
      jfb.observedRows = std::max(0.0, node.actualRows.value_or(node.estimatedRows));
      jfb.hasActualRows = node.actualRows.has_value();
      jfb.liveJoinAlgorithm = node.nodeType;
      jfb.scaleFactor = std::clamp(std::max(1.0, jfb.observedRows) / std::max(1.0, jfb.estimatedRows), 1e-4, 1e4);
      if (jfb.hasActualRows) fb.hasActualStats = true;
      fb.joins.push_back(std::move(jfb));
    }
  }

  for (const auto &child : node.children) {
    walkLiveNodeForFeedback(child, localScanRows, fb, ratios);
  }
}

} // namespace

ExplainFeedback extractExplainFeedback(
    const LiveExplainPlan &livePlan,
    const PhysicalPlan *localPlan) {
  ExplainFeedback fb;
  fb.dialect = livePlan.dialect;
  std::unordered_map<std::string, double> localScanRows;
  if (localPlan) {
    for (const auto &pn : localPlan->nodes) {
      if ((pn.kind == PhysicalKind::TableScan || pn.kind == PhysicalKind::IndexScan) &&
          !pn.object.empty()) {
        localScanRows[bareLowerName(pn.object)] = pn.rows;
      }
    }
  }
  std::vector<double> ratios;
  for (const auto &root : livePlan.roots) {
    walkLiveNodeForFeedback(root, localScanRows, fb, ratios);
  }
  if (!ratios.empty()) {
    double logSum = 0.0;
    for (double r : ratios) logSum += std::log(std::max(1e-4, r));
    fb.globalSelectivityCalibration = std::clamp(std::exp(logSum / double(ratios.size())), 1e-4, 1e4);
  }
  fb.provenance = fb.hasActualStats
                      ? "calibrated from live EXPLAIN ANALYZE actual rows"
                      : "calibrated from live EXPLAIN estimated rows";
  fb.misestimates = detectCardinalityMisestimates(fb, 10.0);
  return fb;
}

std::vector<CardinalityMisestimate> detectCardinalityMisestimates(
    const ExplainFeedback &feedback,
    double thresholdRatio) {
  std::vector<CardinalityMisestimate> out;
  const double threshold = (std::isfinite(thresholdRatio) && thresholdRatio > 1.0)
                               ? thresholdRatio
                               : 10.0;

  for (const auto &tf : feedback.tables) {
    if (!tf.hasActualRows) continue;
    const double est = std::max(1.0, tf.estimatedRows);
    const double act = std::max(1.0, tf.observedOutputRows);
    const bool under = act >= est;
    const double ratio = under ? (act / est) : (est / act);
    if (ratio > threshold) {
      CardinalityMisestimate m;
      m.object = tf.tableName;
      m.nodeType = tf.indexUsed.empty() ? "Scan" : ("Index Scan (" + tf.indexUsed + ")");
      m.estimatedRows = tf.estimatedRows;
      m.actualRows = tf.observedOutputRows;
      m.ratio = ratio;
      m.underestimated = under;
      m.isJoin = false;
      m.recommendation =
          under
              ? ("Cardinality underestimated on " + tf.tableName +
                 "; run ANALYZE " + tf.tableName +
                 " and check skewed values or missing histograms.")
              : ("Cardinality overestimated on " + tf.tableName +
                 "; refresh table statistics with ANALYZE " + tf.tableName + ".");
      out.push_back(std::move(m));
    }
  }

  for (const auto &jf : feedback.joins) {
    if (!jf.hasActualRows) continue;
    const double est = std::max(1.0, jf.estimatedRows);
    const double act = std::max(1.0, jf.observedRows);
    const bool under = act >= est;
    const double ratio = under ? (act / est) : (est / act);
    if (ratio > threshold) {
      CardinalityMisestimate m;
      std::string joined;
      for (std::size_t i = 0; i < jf.tables.size(); ++i) {
        if (i > 0) joined += ", ";
        joined += jf.tables[i];
      }
      m.object = std::move(joined);
      m.nodeType = jf.liveJoinAlgorithm.empty() ? "Join" : jf.liveJoinAlgorithm;
      m.estimatedRows = jf.estimatedRows;
      m.actualRows = jf.observedRows;
      m.ratio = ratio;
      m.underestimated = under;
      m.isJoin = true;
      m.recommendation =
          "Join cardinality misestimate across (" + m.object +
          "); consider extended multi-column statistics, updated NDV, or verifying join skew.";
      out.push_back(std::move(m));
    }
  }

  std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
    return a.ratio > b.ratio;
  });
  return out;
}

MemoryStatistics applyFeedbackToStatistics(
    const MemoryStatistics &base,
    const ExplainFeedback &feedback) {
  MemoryStatistics out = base;
  for (const auto &tf : feedback.tables) {
    const double targetRows = tf.observedScanRows > 0.0 ? tf.observedScanRows : tf.observedOutputRows;
    if (targetRows <= 0.0 || !std::isfinite(targetRows)) continue;
    auto it = std::find_if(out.tables.begin(), out.tables.end(), [&](const auto &t) {
      return bareLowerName(t.name) == tf.tableName;
    });
    if (it != out.tables.end()) {
      it->rows = targetRows;
      it->source = StatisticsSource::ExplainFeedback;
      it->provenance = feedback.provenance;
      for (auto &col : it->columns) {
        if (col.distinct) col.distinct = std::min(*col.distinct, targetRows);
      }
    } else {
      TableStatistics added;
      added.name = tf.tableName;
      added.rows = targetRows;
      added.averageRowBytes = 64.0;
      added.rowBytesAssumed = true;
      added.source = StatisticsSource::ExplainFeedback;
      added.provenance = feedback.provenance;
      out.tables.push_back(std::move(added));
    }
  }
  return out;
}

bool calibrateTableStatsFromFeedback(
    const ExplainFeedback &feedback,
    TableStatistics &stats) {
  const std::string bare = bareLowerName(stats.name);
  if (bare.empty()) return false;
  for (const auto &tf : feedback.tables) {
    if (tf.tableName != bare) continue;
    const double targetRows = tf.observedScanRows > 0.0 ? tf.observedScanRows : tf.observedOutputRows;
    if (!std::isfinite(targetRows) || targetRows < 0.0) return false;
    if (tf.hasActualRows || stats.source == StatisticsSource::Assumed) {
      stats.rows = targetRows;
      stats.source = StatisticsSource::ExplainFeedback;
      stats.provenance = "calibrated from EXPLAIN ANALYZE actual rows";
      for (auto &col : stats.columns) {
        if (col.distinct) col.distinct = std::min(*col.distinct, targetRows);
      }
      return true;
    }
  }
  return false;
}

std::optional<double> matchFilterFeedbackRows(
    const ExplainFeedback &feedback,
    std::string_view tableName,
    double inputRows) {
  const std::string bare = bareLowerName(tableName);
  if (bare.empty()) return std::nullopt;
  for (const auto &tf : feedback.tables) {
    if (tf.tableName == bare && tf.hasActualRows && std::isfinite(tf.observedOutputRows) &&
        tf.observedOutputRows >= 0.0) {
      return std::min(std::max(0.0, inputRows), tf.observedOutputRows);
    }
  }
  return std::nullopt;
}

std::optional<double> matchJoinFeedbackRows(
    const ExplainFeedback &feedback,
    const std::vector<std::string> &tableNames) {
  if (tableNames.size() < 2 || feedback.joins.empty()) return std::nullopt;
  std::vector<std::string> sorted;
  sorted.reserve(tableNames.size());
  for (const auto &n : tableNames) {
    const std::string b = bareLowerName(n);
    if (!b.empty()) sorted.push_back(b);
  }
  std::sort(sorted.begin(), sorted.end());
  sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
  for (const auto &jfb : feedback.joins) {
    if (jfb.hasActualRows && jfb.tables == sorted && std::isfinite(jfb.observedRows) &&
        jfb.observedRows >= 0.0) {
      return jfb.observedRows;
    }
  }
  return std::nullopt;
}

std::size_t markCalibratedPlanNodes(
    const ExplainFeedback &feedback,
    const LogicalPlan &logical,
    PhysicalPlan &best) {
  auto collectLogicalTables = [&](auto &self, RelId id, std::vector<std::string> &out) -> void {
    if (!id || id >= logical.nodes.size()) return;
    const auto &rel = logical.nodes[id];
    if (rel.kind == RelKind::Scan && rel.table && rel.query > 0 &&
        rel.query <= logical.program.queries.size()) {
      const auto &q = logical.program.queries[rel.query - 1];
      if (*rel.table < q.tables.size()) {
        const auto &tbl = q.tables[*rel.table];
        const auto &def = tbl.rowMatch ? tbl.matchInput : (tbl.pivot ? tbl.pivotInput : (tbl.unpivot ? tbl.unpivotInput : tbl.definition));
        if (def && !def->name.empty()) out.push_back(def->name);
        else if (!tbl.name.empty()) out.push_back(tbl.name.back());
      }
      return;
    }
    for (const RelId ch : rel.inputs) self(self, ch, out);
  };

  std::size_t count = 0;
  if (!best.root || best.root >= best.nodes.size()) return 0;
  std::vector<bool> visited(best.nodes.size(), false);
  std::vector<PlanId> work{best.root};
  while (!work.empty()) {
    const PlanId pid = work.back();
    work.pop_back();
    if (!pid || pid >= best.nodes.size() || visited[pid]) continue;
    visited[pid] = true;
    auto &pn = best.nodes[pid];
    if ((pn.kind == PhysicalKind::TableScan || pn.kind == PhysicalKind::IndexScan) &&
        matchFilterFeedbackRows(feedback, pn.object, 1e15).has_value()) {
      pn.calibratedByFeedback = true;
      ++count;
    } else if (pn.logical && pn.logical < logical.nodes.size() &&
               logical.nodes[pn.logical].kind == RelKind::Join) {
      std::vector<std::string> names;
      collectLogicalTables(collectLogicalTables, pn.logical, names);
      if (matchJoinFeedbackRows(feedback, names).has_value()) {
        pn.calibratedByFeedback = true;
        ++count;
      }
    }
    for (const PlanId ch : pn.inputs) work.push_back(ch);
  }
  return count;
}

} // namespace quesail::sql::optimizer
