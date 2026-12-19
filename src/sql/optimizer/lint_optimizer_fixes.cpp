#include "lint_internal.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::optimizer {
namespace {

using namespace compiler;

SourceRange trimRangeWhitespace(const std::string &source, SourceRange range) {
  std::size_t b = std::min(range.begin, source.size());
  std::size_t e = std::min(range.end, source.size());
  while (b < e && std::isspace(static_cast<unsigned char>(source[b])))
    ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(source[e - 1])))
    --e;
  return {b, e};
}

std::string matchTrailingSemicolon(const std::string &source, SourceRange editRange,
                                   std::string sql) {
  while (!sql.empty() && std::isspace(static_cast<unsigned char>(sql.back())))
    sql.pop_back();
  const bool origEndsWithSemi =
      editRange.end > editRange.begin && editRange.end <= source.size() &&
      source[editRange.end - 1] == ';';
  if (!origEndsWithSemi && !sql.empty() && sql.back() == ';') {
    sql.pop_back();
    while (!sql.empty() && std::isspace(static_cast<unsigned char>(sql.back())))
      sql.pop_back();
  } else if (origEndsWithSemi && !sql.empty() && sql.back() != ';') {
    sql.push_back(';');
  }
  return sql;
}

} // namespace

void collectOptimizerRewriteQuickFixes(
    Dialect dialect,
    const std::string &source,
    const Compilation &compilation,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    std::vector<Diagnostic> &out) {
  if (!compilation.ok() || !catalog || source.empty() || source.size() > 32768)
    return;
  const auto &model = compilation.model;
  if (model.roots.size() != 1 || model.queries.size() < 2)
    return;
  const QueryId rootId = model.roots.front();
  if (!rootId || rootId > model.queries.size())
    return;
  const auto &rootQuery = model.queries[rootId - 1];
  if (rootQuery.kind != StatementKind::Select || rootQuery.selectInto)
    return;

  const DialectProfile profile = model.sourceProfile();
  if (!supportsPlanSqlGeneration(profile))
    return;

  PlannerOptions opts;
  opts.maxTimeMs = 40;
  opts.maxGroups = 256;
  opts.maxExpressions = 1024;
  opts.maxRuleMatches = 256;
  opts.maxNodes = 1024;
  opts.heuristic.enabled = true;
  opts.heuristic.maxPasses = 2;
  opts.heuristic.maxMatches = 128;
  opts.heuristic.rules = {
      HepRule::UnnestScalarProjection,
      HepRule::DecorrelateOrSubquery,
  };

  const OptimizationResult optRes = optimize(model, nullptr, opts);
  if (!optRes.ok() || !optRes.heuristicRoot)
    return;

  bool unnestFired = false;
  bool orMarkFired = false;
  for (const auto &ev : optRes.rules) {
    if (ev.rule == "HepUnnestScalarProjection")
      unnestFired = true;
    else if (ev.rule == "HepDecorrelateOrSubquery")
      orMarkFired = true;
  }
  if (!unnestFired && !orMarkFired)
    return;

  auto tryRenderCandidate = [&](bool preferFlat) -> std::string {
    GenerationOptions genOpts;
    genOpts.maxBytes = 64 * 1024;
    GeneratedSql rendered = preferFlat
        ? renderMultiBlockRelSql(optRes.logical, optRes.heuristicRoot, profile, genOpts)
        : generatePlanSql(optRes.logical, optRes.heuristicRoot, profile, genOpts);
    if (!rendered.ok() || rendered.sql.empty())
      return {};
    std::string sql = rendered.sql;
    FormatOptions fmtOpts;
    fmtOpts.language = compilation.options;
    fmtOpts.language.limits.sourceBytes = genOpts.maxBytes;
    fmtOpts.maxOutputBytes = genOpts.maxBytes;
    const auto formatted = formatSql(dialect, sql, {}, fmtOpts);
    if (formatted.ok() && !formatted.sql.empty())
      sql = formatted.sql;
    return sql;
  };

  auto verifiesCleanly = [&](const std::string &candidate) {
    if (candidate.empty())
      return false;
    const auto check = compile(dialect, candidate, compilation.options, catalog, names);
    return check && check->ok();
  };

  std::string rewritten = tryRenderCandidate(true);
  if (!verifiesCleanly(rewritten)) {
    rewritten = tryRenderCandidate(false);
    if (!verifiesCleanly(rewritten))
      return;
  }

  SourceRange editRange = trimRangeWhitespace(source, rootQuery.origin);
  if (editRange.begin >= editRange.end) {
    // Fallback to whole trimmed source when single-statement origin is degenerate.
    editRange = trimRangeWhitespace(source, {0, source.size()});
  }
  if (editRange.begin >= editRange.end || editRange.end > source.size())
    return;
  rewritten = matchTrailingSemicolon(source, editRange, std::move(rewritten));
  if (rewritten.empty())
    return;

  Diagnostic diag;
  diag.code = DiagnosticCode::InvalidQueryShape;
  diag.range = editRange;
  diag.severity = DiagnosticSeverity::Hint;
  diag.ruleId = "lint.optimizer_rewrite_available";
  diag.message = unnestFired
                     ? "相关标量聚合子查询可去关联改写为 LEFT JOIN 分组聚合"
                     : "OR 分支中的子查询可改写为 MarkJoin 等价计划";
  QuickFix fix;
  fix.id = unnestFired ? "optimizer.unnest_scalar_projection"
                       : "optimizer.decorrelate_or_subquery";
  fix.title = unnestFired ? "改写为 LEFT JOIN 分组聚合"
                          : "改写 OR 子查询为等价计划 SQL";
  fix.isPreferred = true;
  fix.edits.push_back({editRange, std::move(rewritten)});
  diag.quickFixes.push_back(std::move(fix));
  out.push_back(std::move(diag));
}

} // namespace quesail::sql::optimizer
