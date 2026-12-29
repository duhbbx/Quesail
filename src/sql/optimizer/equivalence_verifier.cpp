// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/optimizer/colored_egraph.hpp"
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/usemiring_equivalence.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <sstream>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string formatValue(const LocalValue &v) {
  if (std::holds_alternative<std::monostate>(v)) return "NULL";
  if (const auto *i = std::get_if<std::int64_t>(&v)) return std::to_string(*i);
  if (const auto *b = std::get_if<bool>(&v)) return *b ? "TRUE" : "FALSE";
  if (const auto *t = std::get_if<LocalText>(&v)) return "'" + std::string(t->utf8()) + "'";
  if (const auto *n = std::get_if<LocalNumeric>(&v)) return n->decimal();
  return "?";
}

std::string formatRow(const LocalRow &row) {
  std::string out = "(";
  for (std::size_t i = 0; i < row.size(); ++i) {
    if (i > 0) out += ", ";
    out += formatValue(row[i]);
  }
  out.push_back(')');
  return out;
}

struct GuidedConstants {
  std::vector<std::int64_t> ints;
  std::vector<std::string> strings;
};

void extractGuidedConstants(const compiler::ModelProgram &program, GuidedConstants &out) {
  std::unordered_set<std::int64_t> seenInts(out.ints.begin(), out.ints.end());
  std::unordered_set<std::string> seenStrings(out.strings.begin(), out.strings.end());
  auto addInt = [&](std::int64_t v) {
    if (out.ints.size() < 24 && seenInts.insert(v).second) out.ints.push_back(v);
  };
  auto addStr = [&](const std::string &s) {
    if (out.strings.size() < 16 && seenStrings.insert(s).second) out.strings.push_back(s);
  };
  for (const auto &stmt : program.queries) {
    for (const auto &ex : stmt.expressions) {
      if (compiler::isModelNumberExpr(ex) && !ex.value.empty()) {
        if (ex.value.find('.') == std::string::npos && ex.value.find('e') == std::string::npos &&
            ex.value.find('E') == std::string::npos) {
          try {
            std::size_t idx = 0;
            const long long v = std::stoll(ex.value, &idx, 10);
            if (idx == ex.value.size()) {
              if (v > std::numeric_limits<std::int64_t>::min()) addInt(v - 1);
              addInt(v);
              if (v < std::numeric_limits<std::int64_t>::max()) addInt(v + 1);
            }
          } catch (...) {
          }
        }
      } else if (compiler::isModelStringExpr(ex)) {
        addStr(ex.value);
      }
    }
  }
}

LocalValue synthesizeCell(const compiler::ColumnDefinition &col,
                          std::size_t rowIdx,
                          std::size_t tableIdx,
                          bool oracleEmptyStringIsNull,
                          const GuidedConstants &guided,
                          bool omitNulls = false) {
  // Deterministic edge-case pattern with NULLs, zeros, negatives, duplicates,
  // AST-extracted boundary constants, and overlapping join keys across tables.
  const compiler::TypeFamily fam = col.sqlType ? col.sqlType->family : compiler::TypeFamily::Unknown;
  const bool nullable = !col.nonNullKnown && !omitNulls;
  if (nullable && (rowIdx == 0 || (rowIdx == 5 && (tableIdx % 2 == 0)))) {
    return std::monostate{};
  }
  const bool isInt = col.type == compiler::ValueType::Integer ||
                     fam == compiler::TypeFamily::Integer;
  const bool isDec = col.type == compiler::ValueType::Decimal ||
                     fam == compiler::TypeFamily::Decimal ||
                     fam == compiler::TypeFamily::Numeric ||
                     fam == compiler::TypeFamily::Floating;
  const bool isBool = col.type == compiler::ValueType::Boolean ||
                      fam == compiler::TypeFamily::Boolean;
  const bool isStr = col.type == compiler::ValueType::String ||
                     fam == compiler::TypeFamily::String ||
                     fam == compiler::TypeFamily::Character ||
                     fam == compiler::TypeFamily::VarCharacter;

  if (isInt || (!isDec && !isBool && !isStr)) {
    static constexpr std::int64_t kIntPool[] = {
        1, 0, -1, 1, 2, 10, 2, 100, 3, 0, 5, 7};
    constexpr std::size_t kPoolSize = sizeof(kIntPool) / sizeof(kIntPool[0]);
    if (rowIdx == 7 && tableIdx == 0) return std::int64_t{999};
    if (rowIdx == 7 && tableIdx == 1) return std::int64_t{888};
    if (!guided.ints.empty() && rowIdx >= 8) {
      const std::size_t gi = rowIdx - 8;
      if (gi < guided.ints.size()) return guided.ints[gi];
    }
    return kIntPool[rowIdx % kPoolSize];
  }
  if (isDec) {
    static const char *kDecPool[] = {
        "0.00", "1.50", "-2.25", "1.50", "10.00", "0.00", "3.75", "-1.00"};
    const auto parsed = LocalNumeric::parse(kDecPool[rowIdx % 8]);
    return parsed ? LocalValue(*parsed) : LocalValue(LocalNumeric(static_cast<std::int64_t>(rowIdx)));
  }
  if (isBool) {
    if (rowIdx % 3 == 1) return true;
    return false;
  }
  static const char *kStrPool[] = {
      "", "a", "b", "a", " ", "alpha", "beta", "z"};
  if (!guided.strings.empty() && rowIdx >= 8) {
    const std::size_t gs = rowIdx - 8;
    if (gs < guided.strings.size()) {
      if (oracleEmptyStringIsNull && !omitNulls && guided.strings[gs].empty()) {
        return std::monostate{};
      }
      return LocalValue(LocalText(guided.strings[gs]));
    }
  }
  const std::string_view chosen = kStrPool[rowIdx % 8];
  if (oracleEmptyStringIsNull && !omitNulls && chosen.empty()) {
    return std::monostate{};
  }
  return LocalValue(LocalText(std::string(chosen)));
}

class WitnessCursor final : public RelationCursor {
public:
  WitnessCursor(std::vector<LocalRow> rows, std::vector<std::size_t> ordinals)
      : rows_(std::move(rows)), ordinals_(std::move(ordinals)) {}

  std::optional<LocalRow> next() override {
    if (pos_ >= rows_.size()) return std::nullopt;
    const auto &src = rows_[pos_++];
    LocalRow out;
    out.reserve(ordinals_.size());
    for (std::size_t ord : ordinals_) {
      if (ord < src.size()) out.push_back(src[ord]);
      else out.push_back(std::monostate{});
    }
    return out;
  }

private:
  std::vector<LocalRow> rows_;
  std::vector<std::size_t> ordinals_;
  std::size_t pos_ = 0;
};

class SyntheticWitnessProvider final : public RelationProvider {
public:
  SyntheticWitnessProvider(const compiler::CatalogSnapshot *catalog,
                           const compiler::NameResolutionContext &names,
                           std::size_t rowsPerTable,
                           bool oracleEmptyStringIsNull,
                           GuidedConstants guided,
                           bool omitNulls = false)
      : catalog_(catalog),
        names_(names),
        rowsPerTable_(std::max<std::size_t>(rowsPerTable, 1)),
        oracleEmptyStringIsNull_(oracleEmptyStringIsNull),
        guided_(std::move(guided)),
        omitNulls_(omitNulls) {}

  std::unique_ptr<RelationCursor> open(const RelationScanRequest &req) override {
    const std::string key = lowerAscii(req.table.schema + "." + req.table.name);
    auto it = cache_.find(key);
    if (it == cache_.end()) {
      const std::size_t tableIdx = tableOrder_++;
      std::vector<LocalRow> rows;
      rows.reserve(rowsPerTable_);
      for (std::size_t r = 0; r < rowsPerTable_; ++r) {
        LocalRow row;
        row.reserve(req.table.columns.size());
        for (const auto &col : req.table.columns) {
          row.push_back(synthesizeCell(
              col, r, tableIdx, oracleEmptyStringIsNull_, guided_, omitNulls_));
        }
        rows.push_back(std::move(row));
      }
      totalRows_ += rows.size();
      if (summaryCount_ < 4) {
        if (!summary_.empty()) summary_ += "; ";
        summary_ += req.table.name + "(" + std::to_string(rows.size()) + " rows)";
        ++summaryCount_;
      }
      it = cache_.emplace(key, std::move(rows)).first;
    }
    (void)catalog_;
    (void)names_;
    return std::make_unique<WitnessCursor>(it->second, req.columns);
  }

  std::size_t totalRows() const noexcept { return totalRows_; }
  const std::string &summary() const noexcept { return summary_; }

private:
  const compiler::CatalogSnapshot *catalog_;
  const compiler::NameResolutionContext &names_;
  std::size_t rowsPerTable_;
  bool oracleEmptyStringIsNull_;
  GuidedConstants guided_;
  bool omitNulls_ = false;
  std::size_t tableOrder_ = 0;
  std::size_t totalRows_ = 0;
  std::size_t summaryCount_ = 0;
  std::string summary_;
  std::map<std::string, std::vector<LocalRow>> cache_;
};

bool hasOuterOrderBy(const compiler::ModelProgram &program) {
  if (program.queries.empty()) return false;
  return !program.queries.front().orderBy.empty();
}

bool hasResourceLimitDiag(const std::vector<compiler::Diagnostic> &diags) {
  return std::any_of(diags.begin(), diags.end(), [](const compiler::Diagnostic &d) {
    return d.code == compiler::DiagnosticCode::ResourceLimit ||
           d.code == compiler::DiagnosticCode::Stopped;
  });
}

bool hasCompileError(const compiler::Compilation &comp) {
  return !comp.syntaxValid || comp.model.queries.empty() ||
         std::any_of(comp.diagnostics.begin(), comp.diagnostics.end(),
                     [](const compiler::Diagnostic &d) {
                       return d.severity == compiler::DiagnosticSeverity::Error;
                     });
}

bool checkConditionalNonNullEquivalence(
    const compiler::Compilation &origComp,
    const compiler::Compilation &rewrComp,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &origNames,
    std::size_t effectiveRows,
    bool oracleEmptyStringIsNull,
    const GuidedConstants &guided,
    bool orderSensitive,
    const InterpreterLimits &limits) {
  if (!catalog) return false;
  SyntheticWitnessProvider nonNullProvider(
      catalog, origNames, effectiveRows, oracleEmptyStringIsNull, guided, true);
  const Interpretation origNN =
      interpretWithRelations(origComp.model, nonNullProvider, limits);
  if (!origNN.ok()) return false;
  const Interpretation rewrNN =
      interpretWithRelations(rewrComp.model, nonNullProvider, limits);
  if (!rewrNN.ok()) return false;
  if (origNN.columns.size() != rewrNN.columns.size() ||
      origNN.rows.size() != rewrNN.rows.size()) {
    return false;
  }

  std::vector<std::string> origRows;
  std::vector<std::string> rewrRows;
  origRows.reserve(origNN.rows.size());
  rewrRows.reserve(rewrNN.rows.size());
  for (const auto &r : origNN.rows) origRows.push_back(formatRow(r));
  for (const auto &r : rewrNN.rows) rewrRows.push_back(formatRow(r));
  if (!orderSensitive) {
    std::sort(origRows.begin(), origRows.end());
    std::sort(rewrRows.begin(), rewrRows.end());
  }
  if (origRows != rewrRows) return false;

  // Record the conditional assumption inside a tiny ColoredRelEGraph overlay.
  if (origComp.model.roots.size() == 1 && rewrComp.model.roots.size() == 1) {
    LogicalPlan planA = buildLogicalPlan(origComp.model);
    LogicalPlan planB = buildLogicalPlan(rewrComp.model);
    if (planA.root != 0 && planB.root != 0) {
      ColoredRelEGraph cg;
      const ColorId nonNullColor = cg.registerColor(
          "assume_non_null",
          ColorKind::Assumption,
          "Assume nullable columns contain no NULL values");
      const EClassId cA = cg.addPlan(planA, planA.root, catalog);
      const EClassId cB = cg.addPlan(planB, planB.root, catalog);
      if (nonNullColor != kInvalidColor &&
          cA != kInvalidEClass && cB != kInvalidEClass) {
        cg.mergeInColor(cA, cB, nonNullColor);
      }
    }
  }
  return true;
}

} // namespace

const char *equivalenceStatusName(EquivalenceStatus status) noexcept {
  switch (status) {
  case EquivalenceStatus::Equivalent: return "equivalent";
  case EquivalenceStatus::NotEquivalent: return "not_equivalent";
  case EquivalenceStatus::Unsupported: return "unsupported";
  case EquivalenceStatus::CompileError: return "compile_error";
  case EquivalenceStatus::ResourceLimit: return "resource_limit";
  }
  return "unsupported";
}

const char *equivalenceProofMethodName(EquivalenceProofMethod method) noexcept {
  switch (method) {
  case EquivalenceProofMethod::None: return "none";
  case EquivalenceProofMethod::USemiringAlgebraic: return "usemiring_algebraic";
  case EquivalenceProofMethod::RelEGraphSaturation: return "rel_egraph_saturation";
  case EquivalenceProofMethod::WitnessDifferential: return "witness_differential";
  }
  return "none";
}

EquivalenceVerdict verifySqlEquivalence(
    compiler::Dialect sourceDialect,
    std::string_view originalSql,
    compiler::Dialect targetDialect,
    std::string_view rewrittenSql,
    const compiler::CatalogSnapshot *catalog,
    const EquivalenceOptions &options) {
  EquivalenceVerdict verdict;

  auto origNames = options.names;
  origNames.dialect = sourceDialect;
  auto rewrNames = options.names;
  rewrNames.dialect = targetDialect;

  const auto origComp = compiler::compile(
      sourceDialect, std::string(originalSql), options.sourceOptions, catalog, origNames);
  const auto rewrComp = compiler::compile(
      targetDialect, std::string(rewrittenSql), options.targetOptions, catalog, rewrNames);

  if (!origComp || hasCompileError(*origComp)) {
    verdict.status = EquivalenceStatus::CompileError;
    if (origComp) verdict.diagnostics = origComp->diagnostics;
    return verdict;
  }
  if (!rewrComp || hasCompileError(*rewrComp)) {
    verdict.status = EquivalenceStatus::CompileError;
    if (rewrComp) verdict.diagnostics = rewrComp->diagnostics;
    return verdict;
  }

  const bool orderSensitive =
      options.orderSensitive || hasOuterOrderBy(origComp->model) || hasOuterOrderBy(rewrComp->model);

  // Algebraic fast path: U-Semiring proof -> RelEGraph equality saturation.
  if (options.enableAlgebraicFastPath && !options.oracleEmptyStringIsNull && !orderSensitive &&
      origComp->model.roots.size() == 1 && rewrComp->model.roots.size() == 1) {
    LogicalPlan planA = buildLogicalPlan(origComp->model);
    LogicalPlan planB = buildLogicalPlan(rewrComp->model);
    if (planA.root != 0 && planB.root != 0) {
      lowerAllRelExpressionsToRex(planA, 32768, false, true);
      lowerAllRelExpressionsToRex(planB, 32768, false, true);

      const USemiringVerdict uVerdict =
          verifyUSemiringEquivalence(planA, planB, catalog);
      if (uVerdict.provenEquivalent()) {
        verdict.status = EquivalenceStatus::Equivalent;
        verdict.proofMethod = EquivalenceProofMethod::USemiringAlgebraic;
        verdict.proofSummary = uVerdict.proofSummary;
        return verdict;
      }
      if (uVerdict.provenNotEquivalent()) {
        verdict.status = EquivalenceStatus::NotEquivalent;
        verdict.proofMethod = EquivalenceProofMethod::USemiringAlgebraic;
        verdict.proofSummary = uVerdict.divergenceReason;
        verdict.counterexample = EquivalenceCounterexample{
            uVerdict.divergenceReason, 0, "", "", "algebraic U-Semiring proof"};
        return verdict;
      }

      std::string egSummary;
      if (arePlansEquivalentInRelEGraph(planA, planB, catalog, {}, &egSummary)) {
        verdict.status = EquivalenceStatus::Equivalent;
        verdict.proofMethod = EquivalenceProofMethod::RelEGraphSaturation;
        verdict.proofSummary = std::move(egSummary);
        return verdict;
      }

      RelEGraph sharedGraph;
      const EClassId rootA = sharedGraph.addPlan(planA, planA.root, catalog);
      const EClassId rootB = sharedGraph.addPlan(planB, planB.root, catalog);
      if (rootA != kInvalidEClass && rootB != kInvalidEClass) {
        RelEGraphLimits relLimits;
        relLimits.maxIterations = 4;
        relLimits.maxENodes = 512;
        relLimits.maxEClasses = 256;
        (void)sharedGraph.saturate(relLimits);

        EgglogEngine engine(sharedGraph, catalog);
        EgglogLimits eggLimits;
        eggLimits.maxIterations = 6;
        eggLimits.maxFacts = 2048;
        eggLimits.maxDerivedNodes = 256;
        (void)engine.runFixpoint(rootA, eggLimits);

        const bool bothEmpty =
            engine.factsFor(rootA).isEmpty && engine.factsFor(rootB).isEmpty;
        if (bothEmpty || sharedGraph.areEquivalent(rootA, rootB)) {
          verdict.status = EquivalenceStatus::Equivalent;
          verdict.proofMethod = EquivalenceProofMethod::RelEGraphSaturation;
          verdict.proofSummary = bothEmpty
                                     ? "both queries provably empty via Egglog"
                                     : "Egglog fixpoint proof";
          return verdict;
        }
      }
    }
  }

  GuidedConstants guided;
  extractGuidedConstants(origComp->model, guided);
  extractGuidedConstants(rewrComp->model, guided);
  const std::size_t guidedNeeded = 8 + std::max(guided.ints.size(), guided.strings.size());
  const std::size_t effectiveRows = std::min<std::size_t>(64, std::max(options.rowsPerTable, guidedNeeded));

  SyntheticWitnessProvider witnessProvider(
      catalog, origNames, effectiveRows, options.oracleEmptyStringIsNull, guided);

  const Interpretation origOut =
      catalog ? interpretWithRelations(origComp->model, witnessProvider, options.limits)
              : interpret(origComp->model, options.limits);
  if (!origOut.ok()) {
    verdict.diagnostics = origOut.diagnostics;
    verdict.status = hasResourceLimitDiag(origOut.diagnostics)
                         ? EquivalenceStatus::ResourceLimit
                         : EquivalenceStatus::Unsupported;
    return verdict;
  }

  const Interpretation rewrOut =
      catalog ? interpretWithRelations(rewrComp->model, witnessProvider, options.limits)
              : interpret(rewrComp->model, options.limits);
  if (!rewrOut.ok()) {
    verdict.diagnostics = rewrOut.diagnostics;
    verdict.status = hasResourceLimitDiag(rewrOut.diagnostics)
                         ? EquivalenceStatus::ResourceLimit
                         : EquivalenceStatus::Unsupported;
    return verdict;
  }

  verdict.witnessRowCount = witnessProvider.totalRows();
  verdict.originalRowCount = origOut.rows.size();
  verdict.rewrittenRowCount = rewrOut.rows.size();

  if (origOut.columns.size() != rewrOut.columns.size()) {
    verdict.status = EquivalenceStatus::NotEquivalent;
    verdict.proofMethod = EquivalenceProofMethod::WitnessDifferential;
    verdict.counterexample = EquivalenceCounterexample{
        "column count mismatch: original has " + std::to_string(origOut.columns.size()) +
            ", rewritten has " + std::to_string(rewrOut.columns.size()),
        0,
        "",
        "",
        witnessProvider.summary()};
    return verdict;
  }

  std::vector<std::string> origRows;
  std::vector<std::string> rewrRows;
  origRows.reserve(origOut.rows.size());
  rewrRows.reserve(rewrOut.rows.size());
  for (const auto &r : origOut.rows) origRows.push_back(formatRow(r));
  for (const auto &r : rewrOut.rows) rewrRows.push_back(formatRow(r));

  if (!orderSensitive) {
    std::sort(origRows.begin(), origRows.end());
    std::sort(rewrRows.begin(), rewrRows.end());
  }

  const std::size_t common = std::min(origRows.size(), rewrRows.size());
  for (std::size_t i = 0; i < common; ++i) {
    if (origRows[i] != rewrRows[i]) {
      verdict.status = EquivalenceStatus::NotEquivalent;
      verdict.proofMethod = EquivalenceProofMethod::WitnessDifferential;
      verdict.counterexample = EquivalenceCounterexample{
          orderSensitive ? "ordered row mismatch" : "multiset row mismatch",
          i,
          origRows[i],
          rewrRows[i],
          witnessProvider.summary()};
      if (checkConditionalNonNullEquivalence(
              *origComp, *rewrComp, catalog, origNames, effectiveRows,
              options.oracleEmptyStringIsNull, guided, orderSensitive, options.limits)) {
        verdict.conditionalEquivalenceHint =
            "Queries are equivalent under a NOT NULL column assumption (colored assumption check).";
      }
      return verdict;
    }
  }
  if (origRows.size() != rewrRows.size()) {
    verdict.status = EquivalenceStatus::NotEquivalent;
    verdict.proofMethod = EquivalenceProofMethod::WitnessDifferential;
    verdict.counterexample = EquivalenceCounterexample{
        "row count mismatch: original returned " + std::to_string(origRows.size()) +
            ", rewritten returned " + std::to_string(rewrRows.size()),
        common,
        common < origRows.size() ? origRows[common] : "<missing>",
        common < rewrRows.size() ? rewrRows[common] : "<missing>",
        witnessProvider.summary()};
    if (checkConditionalNonNullEquivalence(
            *origComp, *rewrComp, catalog, origNames, effectiveRows,
            options.oracleEmptyStringIsNull, guided, orderSensitive, options.limits)) {
      verdict.conditionalEquivalenceHint =
          "Queries are equivalent under a NOT NULL column assumption (colored assumption check).";
    }
    return verdict;
  }

  verdict.status = EquivalenceStatus::Equivalent;
  verdict.proofMethod = EquivalenceProofMethod::WitnessDifferential;
  return verdict;
}

} // namespace quesail::sql::optimizer
