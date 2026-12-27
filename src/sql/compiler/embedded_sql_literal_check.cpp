#include "sql_literal.hpp"
#include "sqlserver_dynamic.hpp"
#include "oracle_qualified_iterator.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

bool isCheckedSqlLiteralHead(const Token &token) {
  if (token.kind != TokenKind::Word) return false;
  const auto word = asciiUpper(token.value);
  return word == "SELECT" || word == "TABLE" || word == "VALUES" || word == "WITH" ||
         word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
         word == "REPLACE";
}

void checkSqlLiteral(Dialect dialect, const LanguageOptions &options, std::string_view source,
                     const ModelExpression &expression, std::vector<Diagnostic> &warnings,
                     bool singleStatement) {
  if (!options.checkEmbeddedSql || expression.kind != ExprKind::String ||
      warnings.size() >= options.limits.diagnostics || expression.value.empty())
    return;
  auto language = options;
  language.checkEmbeddedSql = false;
  language.limits.diagnostics = std::min<std::size_t>(language.limits.diagnostics, 8);
  auto parsed = compile(dialect, expression.value, language);
  const auto first = std::find_if(parsed->tokens.begin(), parsed->tokens.end(),
                                  [](const auto &token) { return token.kind != TokenKind::Comment; });
  if (first == parsed->tokens.end() || !isCheckedSqlLiteralHead(*first)) return;
  const auto map = SqlLiteralMap::create(dialect, options, source, expression.origin,
                                         expression.value.size());
  if (!map) return;
  const auto add = [&](SourceRange decoded, std::string message) {
    if (warnings.size() >= options.limits.diagnostics) return;
    if (const auto range = map->sourceRange(decoded))
      warnings.push_back({DiagnosticCode::DynamicSqlRuntime, *range, std::move(message)});
  };
  for (const auto &diagnostic : parsed->diagnostics) {
    if (diagnostic.code == DiagnosticCode::ExpectedToken ||
        diagnostic.code == DiagnosticCode::LexicalError ||
        diagnostic.code == DiagnosticCode::InvalidEncoding)
      add(diagnostic.range, diagnostic.message);
  }
  if (singleStatement && parsed->ok()) {
    if (parsed->model.roots.size() > 1) {
      add(parsed->model.at(parsed->model.roots[1] - 1).origin, "PREPARE accepts one SQL statement");
    } else if (parsed->model.roots.empty()) {
      const auto cstRes = cst::parseSqlCst(dialect, expression.value, language);
      if (cstRes.green) {
        const auto script = cst::ScriptRef::root(cstRes.green.get(), expression.value);
        std::size_t idx = 0;
        for (const auto stmtRef : script.statements()) {
          if (idx == 1) {
            add(stmtRef.fullRange(), "PREPARE accepts one SQL statement");
            break;
          }
          ++idx;
        }
      }
    }
  }
}

void checkStatementSqlLiterals(const Compilation &outer, std::vector<Diagnostic> &warnings,
                               const CatalogSnapshot *catalog) {
  if (!outer.options.checkEmbeddedSql) return;
  const auto check = [&](const ModelStatement &statement, ExprId id, bool single) {
    if (id)
      checkSqlLiteral(outer.dialect, outer.options, outer.source.text(),
                      statement.expressions.at(id), warnings, single);
  };
  auto remainingBytes = std::min<std::size_t>(outer.options.limits.sourceBytes, 192 * 1024);
  for (const auto id : outer.model.roots) {
    const auto &root = outer.model.at(id - 1);
    if (root.prepared && root.prepared->action == PreparedAction::Prepare)
      check(root, root.prepared->source, true);
    if (root.ext().tiDbIndexAdvisor)
      check(root, root.ext().tiDbIndexAdvisor->queryText, false);
    if (const auto &execute = root.ext().sqlServerExecute) {
      const auto batch = execute->embeddedBatch
                             ? execute->embeddedBatch
                             : analyzeSqlServerDynamicBatch(outer, root, catalog, remainingBytes);
      if (batch)
        for (const auto &advisory : batch->advisories) {
          if (warnings.size() >= outer.options.limits.diagnostics) break;
          warnings.push_back(advisory);
        }
    }
  }
}

std::vector<Diagnostic> oracleIteratorLiteralDiagnostics(const ModelExpression &text, std::size_t binds,
    std::optional<std::size_t> expectedWidth, const LanguageOptions &options, const CatalogSnapshot *catalog,
    NameResolutionContext names) {
  std::vector<Diagnostic> diagnostics;
  if (text.kind != ExprKind::String) return diagnostics;
  names.clearLocalSymbols();
  names.routines.erase(std::remove_if(names.routines.begin(), names.routines.end(),
      [](const auto &routine) { return routine.proceduralScope != 0; }), names.routines.end());
  names.environment = SemanticEnvironment::Sql;
  auto payloadOptions = options;
  payloadOptions.describeQueryOutput = true;
  payloadOptions.checkEmbeddedSql = false;
  const auto payload = compile(referenceEngineDialect(CoreReferenceEngine::Oracle), text.value, payloadOptions, catalog, std::move(names));
  if (!payload->syntaxValid || payload->model.roots.empty()) return diagnostics;
  if (payload->model.roots.size() != 1 || payload->model.front().kind != StatementKind::Select) {
    diagnostics.push_back({DiagnosticCode::InvalidQueryShape, text.origin, "dynamic iterator SQL must return a single row set"});
    return diagnostics;
  }
  const auto placeholders = static_cast<std::size_t>(std::count_if(payload->tokens.begin(), payload->tokens.end(),
      [](const auto &token) { return token.kind == TokenKind::Parameter; }));
  if (placeholders != binds)
    diagnostics.push_back({DiagnosticCode::RoutineArgumentCount, text.origin,
                           "dynamic iterator USING count differs from positional SQL placeholders"});
  if (expectedWidth && payload->queryOutput && payload->queryOutput->arityKnown &&
      payload->queryOutput->columns.size() != *expectedWidth)
    diagnostics.push_back({DiagnosticCode::InvalidQueryShape, text.origin,
                           "dynamic query output width differs from the iterator target width"});
  return diagnostics;
}

std::vector<Diagnostic> oracleAssociativeIteratorLiteralDiagnostics(const Compilation &compiled, const CatalogSnapshot *catalog) {
  std::vector<Diagnostic> diagnostics;
  const auto width = [](const std::shared_ptr<const TableDefinition> &shape) -> std::optional<std::size_t> {
    return shape && shape->arityKnown ? std::optional<std::size_t>(shape->columns.size()) : std::nullopt;
  };
  for (const auto &query : compiled.model.queries) {
    for (const auto &choice : query.expressions) {
      if (compiled.options.shouldStop && compiled.options.shouldStop()) throw CompilationAborted{};
      if (diagnostics.size() >= compiled.options.limits.diagnostics) return diagnostics;
      if (!choice.oracleOrEmpty().associativeIteration) continue;
      const auto &iterator = *choice.oracleOrEmpty().associativeIteration;
      const auto input = [&](const auto &control) -> const ModelExpression & {
        return query.expressions.at(choice.operands.at(control.first));
      };
      const auto &binding = iterator.valueIterand ? *iterator.valueIterand : iterator.iterand;
      const auto targetWidth = [&]() -> std::optional<std::size_t> {
        if (binding.declaredType) {
          if (const auto record = oracleIteratorDeclaredRecord(query.context, *binding.declaredType)) return width(record);
          const auto declared = resolveDeclaredType(*binding.declaredType, referenceEngineDialect(CoreReferenceEngine::Oracle)).type;
          return declared.family != TypeFamily::Unknown && !declared.arrayDimensions ?
              std::optional<std::size_t>(1) : std::nullopt;
        }
        const auto &first = iterator.controls.front();
        const auto &source = input(first);
        if (first.source == OracleIteratorSource::Indices) return 1;
        if (source.oracleOrEmpty().iteratorRow) return width(source.oracleOrEmpty().iteratorRow);
        if (const auto &collection = source.oracleOrEmpty().collectionValue) {
          if (collection->elementRecord) return width(collection->elementRecord);
          if (!collection->elementCollection && collection->element.family != TypeFamily::Unknown) return 1;
          return {};
        }
        return first.source == OracleIteratorSource::Scalar && !isOracleIteratorQuerySource(source) ?
            std::optional<std::size_t>(1) : std::nullopt;
      };
      for (const auto &control : iterator.controls) {
        const auto &source = input(control);
        if (source.kind != ExprKind::OracleIteratorDynamicQuery) continue;
        const auto &text = query.expressions.at(source.operands.front());
        auto local = oracleIteratorLiteralDiagnostics(text, source.operands.size() - 1, targetWidth(),
                                                      compiled.options, catalog, query.context);
        if (compiled.options.checkEmbeddedSql && local.empty())
          checkSqlLiteral(referenceEngineDialect(CoreReferenceEngine::Oracle), compiled.options, compiled.source.text(), text, local, true);
        for (auto &diagnostic : local) {
          if (diagnostics.size() >= compiled.options.limits.diagnostics) return diagnostics;
          diagnostics.push_back(std::move(diagnostic));
        }
      }
    }
  }
  return diagnostics;
}

} // namespace quesail::sql::compiler
