// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

using CostEstimate = Cost;

struct EquiHeightBucket {
  double lower = 0.0;
  double upper = 0.0;
  double frequency = 0.0;
  double distinct = 1.0;
};

struct ColumnStats {
  std::string name;
  double ndv = 0.0;
  double nullFraction = 0.0;
  double averageBytes = 8.0;
  std::vector<McvEntry> mcv;
  std::vector<EquiHeightBucket> histogram;
  double minValue = 0.0;
  double maxValue = 0.0;
  bool hasMinMax = false;
};

struct IndexStats {
  std::string name;
  std::vector<std::string> columns;
  bool unique = false;
  double height = 0.0;
  double pages = 0.0;
  std::vector<std::string> includeColumns;
};

struct TableStats {
  std::string name;
  double rows = 0.0;
  double averageRowBytes = 64.0;
  std::vector<ColumnStats> columns;
  std::vector<IndexStats> indexes;

  const ColumnStats *findColumn(std::string_view columnName) const;
  const IndexStats *findIndex(std::string_view indexName) const;

  static TableStats fromTableStatistics(const TableStatistics &src);
  TableStatistics toTableStatistics() const;
};

// Selectivity & cardinality estimation helpers driven by TableStats/ColumnStats.
double estimateEqualitySelectivity(const ColumnStats &col,
                                   double tableRows,
                                   std::string_view literalValue = {});

double estimateRangeSelectivity(const ColumnStats &col,
                                std::optional<double> lower,
                                bool lowerInclusive,
                                std::optional<double> upper,
                                bool upperInclusive);

double estimateJoinCardinality(double leftRows,
                               double rightRows,
                               double leftNdv,
                               double rightNdv,
                               double fallbackSelectivity = 0.1);

double estimateIndexSelectivity(const TableStats &table,
                                const IndexStats &index,
                                std::size_t equalityPrefixCols,
                                bool hasRangeOnNextCol = false,
                                double rangeSelectivity = 0.3);

double estimateIndexAccessRows(const TableStats &table,
                               const IndexStats &index,
                               std::size_t equalityPrefixCols,
                               bool hasRangeOnNextCol = false,
                               double rangeSelectivity = 0.3);

// Bottom-up connected-subset DP (DPccp-style) join order solver for 2-10 relations.
constexpr std::size_t maxDpJoinRelations = 10;

struct JoinRelation {
  std::string name;
  double rows = 0.0;
  double rowBytes = 64.0;
  TableStats stats;
};

struct JoinEdge {
  std::size_t leftIndex = 0;
  std::size_t rightIndex = 0;
  std::string leftColumn;
  std::string rightColumn;
  // If > 0, overrides NDV-based selectivity estimation.
  double selectivity = 0.0;
};

struct JoinOrderNode {
  bool isLeaf = true;
  std::size_t relationIndex = 0;
  int left = -1;
  int right = -1;
  double rows = 0.0;
  double rowBytes = 0.0;
  double selfCost = 0.0;
  double totalCost = 0.0;
  bool cartesian = false;
  PhysicalKind physicalJoin = PhysicalKind::HashJoin;
  bool buildLeft = false;
};

struct JoinOrderPlan {
  std::vector<JoinOrderNode> nodes;
  int root = -1;
  double totalCost = 0.0;
  double estimatedRows = 0.0;
  unsigned cartesianCount = 0;
  bool leftDeep = false;
  std::vector<std::size_t> relationOrder;

  bool valid() const noexcept { return root >= 0 && static_cast<std::size_t>(root) < nodes.size(); }
};

JoinOrderPlan solveJoinOrderDP(const std::vector<JoinRelation> &relations,
                               const std::vector<JoinEdge> &edges,
                               const PlannerOptions &options = {},
                               bool leftDeep = false);

struct CostModelContext {
  double pageBytes = 8192.0;
  double memoryBytes = 64.0 * 1024.0 * 1024.0;
  double networkByteCost = 2.0;
  std::size_t parallelPartitions = 4;
  double scanIoMultiplier = 1.0;
  double hashJoinMultiplier = 1.0;
  bool supportsHashJoin = true;
  bool supportsMergeJoin = true;
  bool supportsBitmapOrIndexScan = true;
  std::string relationName;
  compiler::DialectProfile profile{};

  static CostModelContext fromOptions(const PlannerOptions &options,
                                      const OptimizerDialectPolicy &policy,
                                      std::string relation = {});
};

/**
 * Pluggable physical operator cost model interface. Implementations must be
 * immutable / thread-safe after registration in CostModelRegistry.
 */
class ICostModel {
public:
  virtual ~ICostModel() = default;
  virtual std::string_view name() const = 0;

  virtual CostEstimate estimateScan(const CostModelContext &ctx,
                                    double rows,
                                    double rowBytes,
                                    double partitionRatio = 1.0) const = 0;

  virtual CostEstimate estimateIndexLookup(const CostModelContext &ctx,
                                           double totalRows,
                                           double accessRows,
                                           std::size_t filterTerms,
                                           std::size_t residualCount,
                                           bool covering) const = 0;

  virtual CostEstimate estimateFilter(const CostModelContext &ctx,
                                      double inputRows,
                                      std::size_t predicateCount) const = 0;

  virtual CostEstimate estimateJoin(const CostModelContext &ctx,
                                    PhysicalKind joinKind,
                                    double leftRows,
                                    double leftRowBytes,
                                    double rightRows,
                                    double rightRowBytes,
                                    double outputRows,
                                    std::size_t predicateCount,
                                    bool buildLeft = false,
                                    double duplicateRunRows = 1.0) const = 0;

  virtual CostEstimate estimateAggregate(const CostModelContext &ctx,
                                         PhysicalKind aggKind,
                                         double inputRows,
                                         double outputRows,
                                         double rowBytes,
                                         std::size_t keyCount,
                                         std::size_t groupingSetCount,
                                         bool inputOrdered = false) const = 0;

  virtual CostEstimate estimateSort(const CostModelContext &ctx,
                                    double inputRows,
                                    double rowBytes,
                                    bool alreadyOrdered = false,
                                    double topNCapacity = 0.0) const = 0;

  virtual CostEstimate estimateLimit(const CostModelContext &ctx,
                                     double outputRows) const = 0;
};

/**
 * Built-in cost model reproducing Quesail's standard relative CPU / IO /
 * memory formulas with dialect-policy multipliers.
 */
class DefaultCostModel final : public ICostModel {
public:
  std::string_view name() const override { return "default"; }

  CostEstimate estimateScan(const CostModelContext &ctx,
                            double rows,
                            double rowBytes,
                            double partitionRatio = 1.0) const override;

  CostEstimate estimateIndexLookup(const CostModelContext &ctx,
                                   double totalRows,
                                   double accessRows,
                                   std::size_t filterTerms,
                                   std::size_t residualCount,
                                   bool covering) const override;

  CostEstimate estimateFilter(const CostModelContext &ctx,
                              double inputRows,
                              std::size_t predicateCount) const override;

  CostEstimate estimateJoin(const CostModelContext &ctx,
                            PhysicalKind joinKind,
                            double leftRows,
                            double leftRowBytes,
                            double rightRows,
                            double rightRowBytes,
                            double outputRows,
                            std::size_t predicateCount,
                            bool buildLeft = false,
                            double duplicateRunRows = 1.0) const override;

  CostEstimate estimateAggregate(const CostModelContext &ctx,
                                 PhysicalKind aggKind,
                                 double inputRows,
                                 double outputRows,
                                 double rowBytes,
                                 std::size_t keyCount,
                                 std::size_t groupingSetCount,
                                 bool inputOrdered = false) const override;

  CostEstimate estimateSort(const CostModelContext &ctx,
                            double inputRows,
                            double rowBytes,
                            bool alreadyOrdered = false,
                            double topNCapacity = 0.0) const override;

  CostEstimate estimateLimit(const CostModelContext &ctx,
                             double outputRows) const override;
};

/**
 * Decorator cost model applying per-relation, per-operator, and global
 * calibration multipliers (e.g. derived from live EXPLAIN ANALYZE feedback).
 */
struct CalibratedCostModelMultipliers {
  double globalCpu = 1.0;
  double globalIo = 1.0;
  double globalMemory = 1.0;
  std::unordered_map<std::string, double> byRelation;
  std::unordered_map<int, double> byOperator; // keyed by static_cast<int>(PhysicalKind)
};

class CalibratedCostModel final : public ICostModel {
public:
  using Multipliers = CalibratedCostModelMultipliers;

  explicit CalibratedCostModel(std::shared_ptr<const ICostModel> base = nullptr,
                               Multipliers multipliers = {});

  std::string_view name() const override { return "calibrated"; }
  const Multipliers &multipliers() const { return multipliers_; }
  void setRelationMultiplier(std::string relationName, double factor);
  void setOperatorMultiplier(PhysicalKind kind, double factor);

  static std::shared_ptr<CalibratedCostModel> fromExplainFeedback(
      const ExplainFeedback &feedback,
      std::shared_ptr<const ICostModel> base = nullptr);

  CostEstimate estimateScan(const CostModelContext &ctx,
                            double rows,
                            double rowBytes,
                            double partitionRatio = 1.0) const override;

  CostEstimate estimateIndexLookup(const CostModelContext &ctx,
                                   double totalRows,
                                   double accessRows,
                                   std::size_t filterTerms,
                                   std::size_t residualCount,
                                   bool covering) const override;

  CostEstimate estimateFilter(const CostModelContext &ctx,
                              double inputRows,
                              std::size_t predicateCount) const override;

  CostEstimate estimateJoin(const CostModelContext &ctx,
                            PhysicalKind joinKind,
                            double leftRows,
                            double leftRowBytes,
                            double rightRows,
                            double rightRowBytes,
                            double outputRows,
                            std::size_t predicateCount,
                            bool buildLeft = false,
                            double duplicateRunRows = 1.0) const override;

  CostEstimate estimateAggregate(const CostModelContext &ctx,
                                 PhysicalKind aggKind,
                                 double inputRows,
                                 double outputRows,
                                 double rowBytes,
                                 std::size_t keyCount,
                                 std::size_t groupingSetCount,
                                 bool inputOrdered = false) const override;

  CostEstimate estimateSort(const CostModelContext &ctx,
                            double inputRows,
                            double rowBytes,
                            bool alreadyOrdered = false,
                            double topNCapacity = 0.0) const override;

  CostEstimate estimateLimit(const CostModelContext &ctx,
                             double outputRows) const override;

private:
  CostEstimate applyScale(const CostModelContext &ctx,
                          PhysicalKind opKind,
                          CostEstimate raw) const;

  std::shared_ptr<const ICostModel> base_;
  Multipliers multipliers_;
};

/**
 * Thread-safe registry mapping DialectProfile -> ICostModel.
 * Falls back to (profile.dialect, None) and finally to DefaultCostModel.
 */
class CostModelRegistry {
public:
  static CostModelRegistry &instance();

  void registerCostModel(compiler::DialectProfile profile,
                         std::shared_ptr<const ICostModel> model);
  bool unregisterCostModel(compiler::DialectProfile profile);
  std::shared_ptr<const ICostModel> resolveCostModel(compiler::DialectProfile profile) const;
  std::size_t size() const;
  void clear();

private:
  CostModelRegistry();

  struct ProfileKey {
    int dialect = 0;
    int extension = 0;
    bool operator==(const ProfileKey &o) const {
      return dialect == o.dialect && extension == o.extension;
    }
  };
  struct ProfileKeyHash {
    std::size_t operator()(const ProfileKey &k) const noexcept {
      return (static_cast<std::size_t>(k.dialect) << 16) ^
             static_cast<std::size_t>(k.extension);
    }
  };

  mutable std::mutex mutex_;
  std::shared_ptr<const ICostModel> defaultModel_;
  std::unordered_map<ProfileKey, std::shared_ptr<const ICostModel>, ProfileKeyHash> models_;
};

} // namespace quesail::sql::optimizer
