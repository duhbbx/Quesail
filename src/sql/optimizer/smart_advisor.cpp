// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/smart_advisor.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/optimizer/cst_to_rel.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <chrono>
#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

bool rangeValid(std::string_view sql, compiler::SourceRange r) noexcept {
  return r.begin <= r.end && r.end <= sql.size();
}

bool rangesOverlap(compiler::SourceRange a, compiler::SourceRange b) noexcept {
  if (a.begin == a.end && b.begin == b.end) return a.begin == b.begin;
  if (a.begin == a.end) return a.begin > b.begin && a.begin < b.end;
  if (b.begin == b.end) return b.begin > a.begin && b.begin < a.end;
  return a.begin < b.end && b.begin < a.end;
}

std::string spliceEdit(std::string_view sql, const compiler::TextEdit &edit) {
  if (!rangeValid(sql, edit.range)) return {};
  std::string out;
  out.reserve(sql.size() + edit.replacement.size());
  out.append(sql.substr(0, edit.range.begin));
  out.append(edit.replacement);
  out.append(sql.substr(edit.range.end));
  return out;
}

bool isCommentOrStringRange(const std::vector<compiler::SourceRange> &protectedRanges,
                            compiler::SourceRange range) noexcept {
  for (const auto &pr : protectedRanges) {
    if (range.begin >= pr.begin && range.begin < pr.end) return true;
  }
  return false;
}

std::vector<compiler::SourceRange> collectProtectedLiteralRanges(
    compiler::Dialect dialect,
    const std::string &sql,
    const compiler::LanguageOptions &langOpts,
    const compiler::NameResolutionContext &names) {
  std::vector<compiler::SourceRange> ranges;
  try {
    auto comp = compiler::compile(dialect, sql, langOpts, nullptr, names);
    if (!comp) return ranges;
    for (const auto &tk : comp->tokens) {
      if (tk.kind == compiler::TokenKind::String ||
          tk.kind == compiler::TokenKind::Comment) {
        ranges.push_back(tk.range);
      }
    }
  } catch (const std::exception &) {
    // Non-fatal pass failure; downstream verifier guards rewritten SQL.
  } catch (...) {
    // Unexpected non-std exception during optional range scan.
  }
  return ranges;
}

bool isDuplicateRewrite(const std::vector<SmartRewriteItem> &existing,
                        const SmartRewriteItem &candidate) noexcept {
  for (const auto &item : existing) {
    if (item.range.begin == candidate.range.begin &&
        item.range.end == candidate.range.end &&
        item.rewrittenSql == candidate.rewrittenSql) {
      return true;
    }
    if (rangesOverlap(item.range, candidate.range) &&
        !candidate.fullRewrittenSql.empty() &&
        item.fullRewrittenSql == candidate.fullRewrittenSql) {
      return true;
    }
  }
  return false;
}

void collectPackItems(compiler::Dialect sourceDialect,
                      compiler::Dialect targetDialect,
                      const SmartAdvisorRequest &request,
                      const RewriteRulePack &pack,
                      const compiler::LanguageOptions &langOpts,
                      const std::vector<compiler::SourceRange> &protectedRanges,
                      SmartAdvisorReport &report) {
  if (pack.rules.empty()) return;

  RewritePackResult packResult;
  try {
    packResult = applyRewriteRulePackWithContext(
        sourceDialect, targetDialect, request.sql, pack, request.catalog, langOpts);
  } catch (const std::exception &e) {
    report.diagnostics.push_back(compiler::Diagnostic{
        compiler::DiagnosticCode::InvalidQueryShape,
        {0, 0},
        std::string("SmartAdvisor rewrite pack '") + pack.name + "' failed: " + e.what(),
        {},
        {},
        compiler::DiagnosticSeverity::Warning,
        pack.name});
    return;
  } catch (...) {
    return;
  }

  for (const auto &diag : packResult.diagnostics) {
    report.diagnostics.push_back(diag);
  }

  for (const auto &applied : packResult.appliedEdits) {
    const auto &rng = applied.edit.range;
    if (!rangeValid(request.sql, rng)) continue;
    if (isCommentOrStringRange(protectedRanges, rng)) continue;

    SmartRewriteItem item;
    item.id = applied.ruleId;
    item.title = applied.title.empty() ? applied.ruleId : applied.title;
    item.rationale = applied.note.empty() ? item.title : applied.note;
    item.source = "rewrite-dsl";
    item.range = rng;
    item.originalSql = request.sql.substr(rng.begin, rng.end - rng.begin);
    item.rewrittenSql = applied.edit.replacement;
    if (item.originalSql == item.rewrittenSql) continue;

    item.fullRewrittenSql = spliceEdit(request.sql, applied.edit);
    item.fidelity = applied.fidelity;
    item.severity = (applied.fidelity == FidelityRiskLevel::ManualReview)
                        ? "warning"
                        : "info";

    if (!isDuplicateRewrite(report.rewrites, item)) {
      report.rewrites.push_back(std::move(item));
    }
  }
}

bool looksLikeCommentOnlyReplacement(std::string_view repl) {
  std::size_t i = 0;
  while (i < repl.size() &&
         (repl[i] == ' ' || repl[i] == '\t' || repl[i] == '\r' || repl[i] == '\n')) {
    ++i;
  }
  return i + 1 < repl.size() && repl[i] == '/' && repl[i + 1] == '*';
}

} // namespace

SmartAdvisorReport analyzeSqlWithAdvisor(const SmartAdvisorRequest &request) {
  SmartAdvisorReport report;
  if (request.sql.empty()) {
    return report;
  }

  const compiler::Dialect sourceDialect = request.profile.dialect;
  const compiler::Dialect targetDialect = request.targetDialect.value_or(sourceDialect);

  compiler::LanguageOptions langOpts;
  langOpts.extension = request.profile.extension;
  langOpts.limits.sourceBytes = 512u * 1024u;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  langOpts.shouldStop = [deadline] { return std::chrono::steady_clock::now() > deadline; };

  compiler::NameResolutionContext names = request.names;
  names.dialect = sourceDialect;

  // Stage 1: CST anti-pattern detection.
  try {
    const auto patches = detectSqlAntiPatterns(
        sourceDialect, request.sql, request.catalog, request.deepOffsetThreshold);
    for (const auto &patch : patches) {
      SmartRewriteItem item;
      item.id = patch.ruleCode;
      item.title = patch.title;
      item.rationale = patch.rationale;
      item.source = "cst-anti-pattern";
      item.range = compiler::SourceRange{patch.byteBegin, patch.byteEnd};
      item.originalSql = patch.originalText;
      item.rewrittenSql = patch.replacementSql;

      const bool hasUsableReplacement =
          !patch.replacementSql.empty() &&
          patch.replacementSql != patch.originalText &&
          patch.byteEnd > patch.byteBegin &&
          patch.byteEnd <= request.sql.size() &&
          !looksLikeCommentOnlyReplacement(patch.replacementSql);
      if (hasUsableReplacement) {
        std::vector<RewritePatchSuggestion> single = {patch};
        item.fullRewrittenSql = applyRewritePatches(request.sql, single);
      }

      item.fidelity = patch.safeAutoFix ? FidelityRiskLevel::Exact
                                        : FidelityRiskLevel::ManualReview;
      item.severity = patch.safeAutoFix ? "info" : "warning";

      if (!isDuplicateRewrite(report.rewrites, item)) {
        report.rewrites.push_back(std::move(item));
      }
    }
  } catch (const std::exception &e) {
    report.diagnostics.push_back(compiler::Diagnostic{
        compiler::DiagnosticCode::InvalidQueryShape,
        {0, 0},
        std::string("SmartAdvisor anti-pattern scan failed: ") + e.what(),
        {},
        {},
        compiler::DiagnosticSeverity::Warning,
        "cst-anti-pattern"});
  } catch (...) {
    // Unexpected non-std exception during CST anti-pattern pass.
  }

  // Stage 2: Declarative rewrite rule packs (optimization + optional cross-dialect).
  const auto protectedRanges =
      collectProtectedLiteralRanges(sourceDialect, request.sql, langOpts, names);

  collectPackItems(sourceDialect,
                   targetDialect,
                   request,
                   builtinOptimizationRewritePack(sourceDialect),
                   langOpts,
                   protectedRanges,
                   report);

  if (request.includeCrossDialectPack && request.targetDialect.has_value()) {
    collectPackItems(sourceDialect,
                     *request.targetDialect,
                     request,
                     builtinCrossDialectRewritePack(sourceDialect, *request.targetDialect),
                     langOpts,
                     protectedRanges,
                     report);
  }

  // Stage 2.5: Egglog unified fact/lattice fixpoint + DAG-aware auto-CTE discovery.
  if (request.enableEgglogAdvisor) {
    try {
      const auto comp = compiler::compile(
          sourceDialect, request.sql, langOpts, request.catalog, names);
      if (comp && comp->ok()) {
        LogicalPlan plan = buildLogicalPlan(comp->model);
        if (plan.root != 0) {
          lowerAllRelExpressionsToRex(plan, 16384, false, true);
          RelEGraph egraph;
          const EClassId rootClass = egraph.addPlan(plan, plan.root, request.catalog);
          if (rootClass != kInvalidEClass) {
            RelEGraphLimits relLimits;
            relLimits.maxIterations = 4;
            relLimits.maxENodes = 512;
            relLimits.maxEClasses = 256;
            egraph.saturate(relLimits);

            EgglogEngine engine(egraph, request.catalog);
            EgglogLimits eggLimits;
            eggLimits.maxIterations = 6;
            eggLimits.maxFacts = 2048;
            eggLimits.maxDerivedNodes = 256;
            EgglogFixpointReport eggReport = engine.runFixpoint(rootClass, eggLimits);

            if (eggReport.emptyClassesDetected > 0) {
              SmartRewriteItem item;
              item.id = "egglog.empty_predicate";
              item.title = "检测到恒假/矛盾谓词（空结果集）";
              item.rationale =
                  "Egglog 值域区间与等价闭包分析推导出查询必然返回空集，可检查过滤条件或直接短路。";
              item.source = "egglog-lattice";
              item.range = {0, request.sql.size()};
              item.originalSql = request.sql;
              item.fidelity = FidelityRiskLevel::ManualReview;
              item.severity = "warning";
              if (!isDuplicateRewrite(report.rewrites, item)) {
                report.rewrites.push_back(std::move(item));
              }
            }
            if (eggReport.redundantDistinctsEliminated > 0 ||
                eggReport.redundantGroupByKeysDetected > 0) {
              SmartRewriteItem item;
              item.id = "egglog.redundant_distinct_or_groupby";
              item.title = "检测到可消除的冗余 DISTINCT 或 GROUP BY 列";
              item.rationale =
                  "Egglog 函数依赖（PK/UK）闭包证明当前结果已唯一或包含冗余分组键，移除可降低排序/哈希开销。";
              item.source = "egglog-lattice";
              item.range = {0, request.sql.size()};
              item.originalSql = request.sql;
              item.fidelity = FidelityRiskLevel::ManualReview;
              item.severity = "info";
              if (!isDuplicateRewrite(report.rewrites, item)) {
                report.rewrites.push_back(std::move(item));
              }
            }
            report.egglogReport = std::move(eggReport);
          }
        }
      }
    } catch (const std::exception &e) {
      report.diagnostics.push_back(compiler::Diagnostic{
          compiler::DiagnosticCode::InvalidQueryShape,
          {0, 0},
          std::string("SmartAdvisor egglog analysis failed: ") + e.what(),
          {},
          {},
          compiler::DiagnosticSeverity::Warning,
          "egglog-lattice"});
    } catch (...) {
      // Unexpected non-std exception in optional advisor pass.
    }

    try {
      DagExtractionOptions dagOpts;
      DagExtractionResult dagRes =
          extractDagWithCtesForSql(request.profile, request.sql, request.catalog, dagOpts);
      if (!dagRes.rewrittenWithCteSql.empty() &&
          dagRes.rewrittenWithCteSql != request.sql &&
          dagRes.savingRatio >= dagOpts.minSavingRatio) {
        SmartRewriteItem item;
        item.id = "egglog.extract_shared_cte";
        item.title = "建议将重复子查询提取为公共 CTE (WITH)";
        item.rationale =
            "DAG 感知提取检测到可共享的高代价公共子查询，抽为 CTE 可避免重复计算。";
        item.source = "egglog-cte";
        item.range = {0, request.sql.size()};
        item.originalSql = request.sql;
        item.rewrittenSql = dagRes.rewrittenWithCteSql;
        item.fullRewrittenSql = dagRes.rewrittenWithCteSql;
        item.fidelity = FidelityRiskLevel::Exact;
        item.severity = "info";
        if (!isDuplicateRewrite(report.rewrites, item)) {
          report.rewrites.push_back(std::move(item));
        }
      }
      report.dagCteResult = std::move(dagRes);
    } catch (const std::exception &e) {
      report.diagnostics.push_back(compiler::Diagnostic{
          compiler::DiagnosticCode::InvalidQueryShape,
          {0, 0},
          std::string("SmartAdvisor DAG CTE analysis failed: ") + e.what(),
          {},
          {},
          compiler::DiagnosticSeverity::Warning,
          "egglog-cte"});
    } catch (...) {
      // Unexpected non-std exception in optional advisor pass.
    }
  }

  std::sort(report.rewrites.begin(), report.rewrites.end(),
            [](const SmartRewriteItem &a, const SmartRewriteItem &b) {
              if (a.range.begin != b.range.begin) return a.range.begin < b.range.begin;
              if (a.range.end != b.range.end) return a.range.end < b.range.end;
              return a.id < b.id;
            });

  // Stage 3: Bounded equivalence verification on candidate rewrites.
  if (request.verifyEquivalence) {
    EquivalenceOptions eqOpts;
    eqOpts.rowsPerTable = 8;
    eqOpts.oracleEmptyStringIsNull = compiler::dialectSpecFor(request.profile).emptyStringIsNull;
    eqOpts.enableAlgebraicFastPath = true;
    eqOpts.limits.maxRows = 512;
    eqOpts.limits.maxSteps = 50000;
    eqOpts.limits.maxBytes = 2u * 1024u * 1024u;
    eqOpts.limits.maxDepth = 32;
    eqOpts.limits.maxTimeMs = 250;
    eqOpts.limits.binaryTextComparison = true;
    eqOpts.names = names;
    eqOpts.sourceOptions = langOpts;
    eqOpts.targetOptions = langOpts;
    eqOpts.targetOptions.extension =
        (targetDialect == sourceDialect) ? request.profile.extension
                                         : compiler::SqlExtension::None;

    for (auto &item : report.rewrites) {
      if (item.fullRewrittenSql.empty() || item.fullRewrittenSql == request.sql) {
        continue;
      }
      if (item.fidelity == FidelityRiskLevel::ManualReview) {
        continue;
      }
      try {
        auto verdict = verifySqlEquivalence(sourceDialect,
                                            request.sql,
                                            targetDialect,
                                            item.fullRewrittenSql,
                                            request.catalog,
                                            eqOpts);
        if (verdict.status == EquivalenceStatus::NotEquivalent) {
          item.severity = "warning";
        }
        item.equivalence = std::move(verdict);
      } catch (const std::exception &e) {
        EquivalenceVerdict fallback;
        fallback.status = EquivalenceStatus::Unsupported;
        fallback.proofSummary = e.what();
        item.equivalence = std::move(fallback);
      } catch (...) {
        EquivalenceVerdict fallback;
        fallback.status = EquivalenceStatus::Unsupported;
        fallback.proofSummary = "verification aborted with non-standard exception";
        item.equivalence = std::move(fallback);
      }
    }
  }

  // Stage 4: Live EXPLAIN cardinality feedback & calibration.
  PlannerOptions calibratedOpts = request.plannerOptions;
  if (request.liveExplain.has_value() && request.liveExplain->parsed) {
    try {
      ExplainFeedback fb = extractExplainFeedback(*request.liveExplain, request.localPlan);
      report.misestimates =
          detectCardinalityMisestimates(fb, request.misestimateThresholdRatio);
      report.statsCalibrated = fb.hasActualStats || !fb.tables.empty();
      if (report.statsCalibrated) {
        calibratedOpts.explainFeedback = fb;
      }
      report.explainFeedback = std::move(fb);
    } catch (const std::exception &e) {
      report.diagnostics.push_back(compiler::Diagnostic{
          compiler::DiagnosticCode::InvalidQueryShape,
          {0, 0},
          std::string("SmartAdvisor EXPLAIN calibration failed: ") + e.what(),
          {},
          {},
          compiler::DiagnosticSeverity::Warning,
          "explain-feedback"});
    } catch (...) {
      // Unexpected non-std exception during explain feedback pass.
    }
  }

  // Stage 5: Budgeted What-If virtual index recommendation.
  if (request.catalog != nullptr) {
    std::vector<WorkloadQuery> workload;
    workload.reserve(1u + request.extraWorkload.size());
    WorkloadQuery primary;
    primary.sql = request.sql;
    primary.weight = 1.0;
    workload.push_back(std::move(primary));
    for (const auto &q : request.extraWorkload) {
      if (!q.sql.empty()) workload.push_back(q);
    }
    try {
      report.indexAdvice = recommendVirtualIndexes(
          request.profile, *request.catalog, workload, request.indexBudget, calibratedOpts);
    } catch (const std::exception &e) {
      report.diagnostics.push_back(compiler::Diagnostic{
          compiler::DiagnosticCode::InvalidQueryShape,
          {0, 0},
          std::string("SmartAdvisor virtual index analysis failed: ") + e.what(),
          {},
          {},
          compiler::DiagnosticSeverity::Warning,
          "virtual-index-advisor"});
    } catch (...) {
      // Unexpected non-std exception in optional advisor pass.
    }
  }

  return report;
}

} // namespace quesail::sql::optimizer
