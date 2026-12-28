#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {

struct LintOptions;

namespace lint_detail {

std::string upperFold(std::string s);
std::string lowerFold(std::string s);
bool validRange(const std::string &source, compiler::SourceRange r);
compiler::SourceRange firstTokenRange(const std::vector<compiler::Token> &tokens,
                                      compiler::SourceRange origin);
std::string sliceSource(const std::string &source, compiler::SourceRange r);
bool asciiSame(std::string_view a, std::string_view b);

struct StatementRexEnv {
  LogicalPlan plan;
  RexArena arena;
  RexSimplifyContext ctx;
  std::vector<ColumnRef> inputs;
  std::vector<std::string> inputTexts;
  std::unordered_map<std::string, std::size_t> fallbackOrdinals;
  OptimizerDialectPolicy policy;

  StatementRexEnv(compiler::DialectProfile profile, const compiler::ModelProgram &prog,
                  const compiler::ModelStatement &stmt, const std::string &source);
  RexId lowerWithFallback(const compiler::ModelStatement &stmt, compiler::ExprId id,
                          const std::string &source, std::size_t depth = 0);
  std::string renderRex(RexId id) const;
};

bool isComparisonOp(const std::string &op);
void collectExprsInTree(const compiler::ModelStatement &stmt, compiler::ExprId root,
                        std::vector<compiler::ExprId> &out, std::size_t depth = 0);
void flattenOrTerms(const compiler::ModelStatement &stmt, compiler::ExprId id,
                    std::vector<compiler::ExprId> &terms, std::size_t depth = 0);
bool isLiteralLike(compiler::ModelExprKind k);
bool containsNonPureScalarCallOrColumn(const compiler::ModelStatement &stmt,
                                       compiler::ExprId id, std::size_t depth = 0);
std::optional<compiler::SourceRange> findWhereKeywordAndExprRange(
    const compiler::Compilation &comp, compiler::SourceRange exprOrigin);
std::optional<compiler::SourceRange> findCteNameToken(
    const compiler::Compilation &comp, const compiler::ModelStatement &stmt,
    const compiler::ModelStatement::CTE &cte);
bool isCleanNumericLiteral(std::string_view s);
std::vector<std::size_t> buildLineStarts(const std::string &source);
std::size_t lineOfOffset(const std::vector<std::size_t> &starts, std::size_t offset);

using SuppressionMap = std::unordered_map<std::size_t, std::unordered_set<std::string>>;
struct SuppressionBlockSpan {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::unordered_set<std::string> rules;
};
struct SuppressionInfo {
  SuppressionMap lines;
  std::vector<SuppressionBlockSpan> blocks;
};
SuppressionInfo buildSuppressionInfo(const compiler::Compilation &comp,
                                     const std::string &source,
                                     const std::vector<std::size_t> &lineStarts);
compiler::DiagnosticSeverity toDiagnosticSeverity(LintSeverity s);
compiler::TypeFamily resolveExprTypeFamily(const compiler::ModelStatement &stmt,
                                           const compiler::ModelProgram &prog,
                                           compiler::ExprId id);
bool isKnownAggregateName(std::string_view raw);
void collectUngroupedColumns(const compiler::ModelStatement &stmt, compiler::ExprId eid,
                             std::vector<compiler::ExprId> &out, std::size_t depth = 0);
std::optional<compiler::SourceRange> findCteRemovalRange(
    const compiler::Compilation &comp, const compiler::ModelStatement &stmt,
    const std::vector<compiler::ModelStatement::CTE> &ctes, std::size_t cteIdx,
    const std::string &source);

} // namespace lint_detail

void collectOptimizerRewriteQuickFixes(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names,
    std::vector<compiler::Diagnostic> &out);

void collectSemanticTrapDiagnostics(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    std::vector<compiler::Diagnostic> &out);

void collectDorisOptimizerDiagnostics(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::Compilation &compilation,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names,
    const LintOptions &options,
    std::vector<compiler::Diagnostic> &out);

void collectExtendedDdlTokenDiagnostics(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    std::vector<compiler::Diagnostic> &out);

void collectExtendedLintDiagnostics(
    compiler::Dialect dialect,
    const std::string &source,
    const compiler::Compilation &compilation,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names,
    const LintOptions &options,
    const std::function<void(compiler::Diagnostic)> &emit,
    const std::function<bool(const std::string &)> &allow);

} // namespace quesail::sql::optimizer
