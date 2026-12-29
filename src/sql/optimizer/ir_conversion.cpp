#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/optimizer/colored_egraph.hpp"
#include "quesail/sql/optimizer/dialect_progressive_ir.hpp"
#include "quesail/sql/optimizer/egglog_lattice.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <cmath>
#include <string>

namespace quesail::sql::optimizer {
namespace {

bool hasCompilationError(const compiler::Compilation &comp) {
  for (const auto &d : comp.diagnostics) {
    if (d.severity == compiler::DiagnosticSeverity::Error)
      return true;
  }
  return false;
}

} // namespace

IrQueryConversionResult convertQueryViaIr(compiler::DialectProfile source,
                                          compiler::DialectProfile target,
                                          std::string_view sql,
                                          const IrQueryConversionOptions &options) {
  IrQueryConversionResult out;
  out.conversion.source = source.dialect;
  out.conversion.target = target.dialect;

  auto fallbackWith = [&](std::string reason) -> IrQueryConversionResult {
    out.usedIrPipeline = false;
    out.usedRelEGraph = false;
    out.fallbackReason = std::move(reason);
    if (options.fallbackToAstConverter) {
      compiler::ConversionOptions convOpts = options.conversion;
      convOpts.language.extension = source.extension;
      if (!convOpts.targetLanguage) {
        convOpts.targetLanguage = convOpts.language;
        convOpts.targetLanguage->extension = target.extension;
      }
      out.conversion = compiler::convertSql(source.dialect, target.dialect, std::string(sql), std::move(convOpts));
    }
    return out;
  };

  if (!supportsPlanSqlGeneration(target))
    return fallbackWith("target dialect is outside the Rel/Rex plan-SQL emitter");
  if (!options.conversion.qualifiers.empty())
    return fallbackWith("qualifier remapping uses AST schema conversion");
  if (options.conversion.mode == compiler::ConversionMode::BestEffortAnnotated)
    return fallbackWith("best-effort annotated mode uses AST converter");

  const ProgressiveConversionResult progressive =
      applyProgressiveLoweringAndLifting(source, target, sql);
  const bool useProgressive = progressive.changed && progressive.validated;
  const compiler::DialectProfile compileProfile = useProgressive ? target : source;
  const std::string_view effectiveSql = useProgressive ? std::string_view(progressive.sql) : sql;

  compiler::LanguageOptions srcLang = options.conversion.language;
  srcLang.extension = compileProfile.extension;
  compiler::NameResolutionContext srcNames = options.conversion.names;
  srcNames.dialect = compileProfile.dialect;
  const compiler::CatalogSnapshot *srcCatalog =
      (useProgressive && source.dialect != target.dialect) ? nullptr : options.conversion.catalog;

  const auto compiled = compiler::compile(
      compileProfile.dialect, std::string(effectiveSql), srcLang, srcCatalog, srcNames);
  if (!compiled || !compiled->ok() || compiled->model.roots.size() != 1 ||
      compiled->model.queries.empty()) {
    return fallbackWith("source SQL did not compile to a single query model");
  }

  for (const auto &q : compiled->model.queries) {
    if (q.kind != compiler::StatementKind::Select || q.selectInto)
      return fallbackWith("non-SELECT or SELECT INTO statement uses AST converter");
    if (q.tables.size() > 0) {
      for (const auto &t : q.tables) {
        if (t.rowMatch || t.pivot || t.unpivot)
          return fallbackWith("MATCH_RECOGNIZE/PIVOT/UNPIVOT uses AST converter");
      }
    }
  }

  PlannerOptions plannerOpts;
  plannerOpts.shouldStop = options.conversion.language.shouldStop;
  plannerOpts.joinCommutation = false;
  plannerOpts.joinAssociation = false;
  plannerOpts.alternateSetAlgorithms = false;
  plannerOpts.heuristic.enabled = options.enableAlgebraicSimplification;
  if (options.enableAlgebraicSimplification) {
    plannerOpts.heuristic.rules = {
        HepRule::FilterNullability,
        HepRule::FilterMerge,
        HepRule::FilterDuplicatePredicates,
        HepRule::FilterIntegerBounds,
        HepRule::FilterIntegerPointSets,
        HepRule::RexSimplify,
        HepRule::ProjectRemove,
    };
  } else {
    plannerOpts.heuristic.rules.clear();
  }

  OptimizationResult optRes = optimize(compiled->model, nullptr, plannerOpts);
  if (!optRes.ok())
    return fallbackWith(optRes.diagnostics.empty()
                            ? std::string("optimizer declined query shape")
                            : optRes.diagnostics.front().message);

  const RexLoweringSummary lowerSummary =
      lowerAllRelExpressionsToRex(optRes.logical, plannerOpts.maxExpressions, false, true);

  compiler::GenerationOptions genOpts = options.conversion.generation;
  genOpts.compactExpressions = true;
  compiler::GeneratedSql rendered;
  if (options.enableRelEGraphExtraction) {
    const RelId egraphSourceRoot =
        optRes.heuristicRoot ? optRes.heuristicRoot : optRes.logical.root;
    ColoredRelEGraph cg;
    const ColorId tgtColor = cg.registerColor(
        std::string(compiler::dialectProfileName(target)),
        ColorKind::TargetDialect,
        "target_dialect",
        target);
    const EClassId rootClass =
        cg.addPlan(optRes.logical, egraphSourceRoot, options.conversion.catalog);
    if (tgtColor != kInvalidColor && rootClass != kInvalidEClass) {
      EgglogEngine engine(cg.baseEGraph(), options.conversion.catalog);
      EgglogLimits eggLimits;
      eggLimits.maxIterations = 4;
      eggLimits.maxFacts = 1024;
      eggLimits.maxDerivedNodes = 128;
      (void)engine.runFixpoint(rootClass, eggLimits);

      RelEGraphLimits relLimits;
      relLimits.maxIterations = 6;
      relLimits.maxENodes = 1024;
      relLimits.maxEClasses = 512;
      (void)cg.saturateBaseAndColors(relLimits);

      const auto outcome =
          cg.extractBestForColor(rootClass, optRes.logical, tgtColor, target);
      if (outcome.selectedNodes > 0 && outcome.plan.root != 0 &&
          std::isfinite(outcome.bestCost)) {
        compiler::GeneratedSql egRendered =
            optimizer::generatePlanSql(outcome.plan, outcome.plan.root, target, genOpts);
        if (egRendered.ok() && !egRendered.sql.empty()) {
          rendered = std::move(egRendered);
          out.usedRelEGraph = true;
        }
      }
    }
  }
  if (rendered.sql.empty()) {
    rendered = optimizer::generatePlanSql(optRes, target, genOpts);
  }
  if (!rendered.ok() || rendered.sql.empty())
    return fallbackWith(rendered.diagnostics.empty()
                            ? std::string("plan-SQL emitter declined query shape")
                            : rendered.diagnostics.front().message);

  compiler::LanguageOptions tgtLang = options.conversion.targetLanguage.value_or(srcLang);
  tgtLang.extension = target.extension;
  compiler::NameResolutionContext tgtNames = srcNames;
  tgtNames.dialect = target.dialect;
  const compiler::CatalogSnapshot *tgtCatalog =
      (source.dialect == target.dialect) ? options.conversion.catalog : nullptr;
  const auto revalidated = compiler::compile(
      target.dialect, rendered.sql, tgtLang, tgtCatalog, tgtNames);
  if ((!revalidated || !revalidated->ok() || hasCompilationError(*revalidated)) &&
      out.usedRelEGraph) {
    out.usedRelEGraph = false;
    compiler::GeneratedSql plain = optimizer::generatePlanSql(optRes, target, genOpts);
    if (plain.ok() && !plain.sql.empty()) {
      const auto plainCheck = compiler::compile(
          target.dialect, plain.sql, tgtLang, tgtCatalog, tgtNames);
      if (plainCheck && plainCheck->ok() && !hasCompilationError(*plainCheck)) {
        rendered = std::move(plain);
      } else {
        std::string detail = revalidated && !revalidated->diagnostics.empty()
                                 ? revalidated->diagnostics.front().message
                                 : "unknown compile failure";
        return fallbackWith("target dialect revalidation failed (" + detail + "): " + rendered.sql);
      }
    } else {
      std::string detail = revalidated && !revalidated->diagnostics.empty()
                               ? revalidated->diagnostics.front().message
                               : "unknown compile failure";
      return fallbackWith("target dialect revalidation failed (" + detail + "): " + rendered.sql);
    }
  } else if (!revalidated || !revalidated->ok() || hasCompilationError(*revalidated)) {
    std::string detail = revalidated && !revalidated->diagnostics.empty()
                             ? revalidated->diagnostics.front().message
                             : "unknown compile failure";
    return fallbackWith("target dialect revalidation failed (" + detail + "): " + rendered.sql);
  }

  out.usedIrPipeline = true;
  out.simplifiedPredicates = optRes.rules.size();
  out.selfContainedRexExprs = lowerSummary.selfContainedExprs;
  out.conversion.sql = rendered.sql;
  out.conversion.targetValidated = true;
  out.conversion.equivalentStatements = 1;
  out.conversion.fidelity.overall = compiler::FidelityLevel::Exact;
  out.conversion.fidelity.exactCount = 1;
  return out;
}

} // namespace quesail::sql::optimizer
