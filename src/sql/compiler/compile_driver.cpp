#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/compiler/pratt_precedence.hpp"
#include "quesail/sql/compiler/script_context.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

namespace {

bool isStrictCstGraduated(Dialect d, const LanguageOptions &options) noexcept {
  if (options.extension != SqlExtension::None) return false;
  const std::string_view name = dialectSpecFor(d).canonicalName;
  return name == "sqlite" || name == "postgresql";
}

bool eqAsciiUpper(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const char ca = (a[i] >= 'a' && a[i] <= 'z') ? static_cast<char>(a[i] - 32) : a[i];
    if (ca != b[i]) return false;
  }
  return true;
}

void collectGreenTokens(const cst::GreenNode &node, std::vector<const cst::GreenToken *> &out) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const cst::GreenToken>>(ch);
      if (tk && tk->tokenKind != TokenKind::Comment && tk->tokenKind != TokenKind::End) {
        out.push_back(tk.get());
      }
    } else if (const auto &nd = std::get<std::shared_ptr<const cst::GreenNode>>(ch)) {
      collectGreenTokens(*nd, out);
    }
  }
}

bool isPostgresGraduatedEligible(Dialect d,
                                 const cst::GreenNode &green,
                                 const CatalogSnapshot *catalog) {
  std::vector<const cst::GreenToken *> toks;
  toks.reserve(64);
  collectGreenTokens(green, toks);
  if (toks.empty()) return false;
  const std::string_view head = toks.front()->text;
  if (toks.front()->tokenKind != TokenKind::Word) return false;
  if (!(eqAsciiUpper(head, "SELECT") ||
        eqAsciiUpper(head, "INSERT") || eqAsciiUpper(head, "UPDATE") ||
        eqAsciiUpper(head, "DELETE"))) {
    return false;
  }
  int parenDepth = 0;
  bool inFrom = false;
  bool sawCommaInFrom = false;
  bool inLimit = false;
  bool inWhereOrOrder = false;
  bool inOrderBy = false;
  bool pendingJoinCond = false;
  bool sawJoinModifierNoCond = false;
  bool sawCmpInGroup = false;
  int parenCmpCount[16] = {};
  for (std::size_t i = 0; i < toks.size(); ++i) {
    const auto *t = toks[i];
    const std::string_view tx = t->text;
    // Preserve exact PG case-sensitivity & quoted-keyword rules via legacy frontend.
    if (t->tokenKind == TokenKind::Identifier || (!tx.empty() && tx.front() == '"')) {
      return false;
    }
    if (t->tokenKind == TokenKind::Symbol) {
      if (tx.size() >= 2 && tx != "<=" && tx != ">=" && tx != "<>" && tx != "!=") {
        return false;
      }
      if (tx == "~" || tx == "[" || (tx == "." && (i + 1 >= toks.size() ||
          (toks[i + 1]->tokenKind != TokenKind::Word &&
           toks[i + 1]->tokenKind != TokenKind::Identifier &&
           toks[i + 1]->text != "*") ||
          (toks[i + 1]->tokenKind == TokenKind::Word &&
           (eqAsciiUpper(toks[i + 1]->text, "SELECT") ||
            eqAsciiUpper(toks[i + 1]->text, "FROM")))))) {
        return false;
      }
      if (tx == "*" && (inWhereOrOrder ||
          (i > 0 && toks[i - 1]->text == ".") ||
          (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Symbol &&
           (toks[i + 1]->text == "+" || toks[i + 1]->text == "-" ||
            toks[i + 1]->text == "*" || toks[i + 1]->text == "/")) ||
          (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
           eqAsciiUpper(toks[i + 1]->text, "AS")))) {
        return false;
      }
      if (inFrom && parenDepth == 0 && tx == ",") {
        sawCommaInFrom = true;
      }
      if (inFrom && parenDepth == 0 && tx == "-") return false;
      if (inOrderBy && parenDepth == 0 && tx == "-") return false;
      if (tx == "(") {
        if (!inFrom && i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "SELECT")) {
          return false;
        }
        if (catalog && i > 0 && toks[i - 1]->tokenKind == TokenKind::Word &&
            !(eqAsciiUpper(toks[i - 1]->text, "FROM") ||
              eqAsciiUpper(toks[i - 1]->text, "JOIN") ||
              eqAsciiUpper(toks[i - 1]->text, "ON") ||
              eqAsciiUpper(toks[i - 1]->text, "AND") ||
              eqAsciiUpper(toks[i - 1]->text, "OR") ||
              eqAsciiUpper(toks[i - 1]->text, "IN") ||
              eqAsciiUpper(toks[i - 1]->text, "EXISTS") ||
              eqAsciiUpper(toks[i - 1]->text, "NOT") ||
              eqAsciiUpper(toks[i - 1]->text, "WHEN") ||
              eqAsciiUpper(toks[i - 1]->text, "THEN") ||
              eqAsciiUpper(toks[i - 1]->text, "ELSE") ||
              eqAsciiUpper(toks[i - 1]->text, "CASE"))) {
          return false;
        }
        // Function call or column-alias list inside FROM/JOIN or CTE header (e.g., orders x(k), WITH s(a) AS ...)
        if (parenDepth == 0 && i > 0 && eqAsciiUpper(head, "WITH") &&
            toks[i - 1]->tokenKind == TokenKind::Word &&
            !eqAsciiUpper(toks[i - 1]->text, "AS")) {
          return false;
        }
        if (inFrom && parenDepth == 0 && i > 0 &&
            (toks[i - 1]->text == ")" ||
             (toks[i - 1]->tokenKind == TokenKind::Word &&
              !eqAsciiUpper(toks[i - 1]->text, "FROM") &&
              !eqAsciiUpper(toks[i - 1]->text, "JOIN") &&
              !eqAsciiUpper(toks[i - 1]->text, "ON") &&
              !eqAsciiUpper(toks[i - 1]->text, "AND") &&
              !eqAsciiUpper(toks[i - 1]->text, "OR") &&
              !eqAsciiUpper(toks[i - 1]->text, "IN") &&
              !eqAsciiUpper(toks[i - 1]->text, "EXISTS") &&
              !eqAsciiUpper(toks[i - 1]->text, "NOT") &&
              !eqAsciiUpper(toks[i - 1]->text, "WHEN") &&
              !eqAsciiUpper(toks[i - 1]->text, "THEN") &&
              !eqAsciiUpper(toks[i - 1]->text, "ELSE") &&
              !eqAsciiUpper(toks[i - 1]->text, "CASE")))) {
          return false;
        }
        if (parenDepth < 15) parenCmpCount[++parenDepth] = 0;
        else return false;
        continue;
      }
      if (tx == ")") {
        if (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
          return false;
        }
        if (parenDepth > 0) --parenDepth;
        continue;
      }
      if (tx == ";" && parenDepth == 0 && pendingJoinCond) return false;
      if (inLimit && parenDepth == 0 && tx == ",") return false;
      if (tx == "=" || tx == "<>" || tx == "!=" || tx == "<" || tx == ">" || tx == "<=" || tx == ">=") {
        if (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::Word &&
            eqAsciiUpper(toks[i + 1]->text, "NOT")) {
          return false;
        }
        if (parenDepth == 0 && sawCmpInGroup) return false;
        if (parenDepth == 0) sawCmpInGroup = true;
        else if (parenCmpCount[parenDepth] > 0) return false;
        else parenCmpCount[parenDepth] = 1;
      }
      continue;
    }
    if (inOrderBy && parenDepth == 0 && t->tokenKind == TokenKind::Number) return false;
    if (t->tokenKind != TokenKind::Word) continue;
    if (inLimit && parenDepth == 0 &&
        !(eqAsciiUpper(tx, "LIMIT") || eqAsciiUpper(tx, "NULL") ||
          eqAsciiUpper(tx, "ALL") || eqAsciiUpper(tx, "OFFSET") ||
          eqAsciiUpper(tx, "ORDER") || eqAsciiUpper(tx, "ASC") ||
          eqAsciiUpper(tx, "DESC") || eqAsciiUpper(tx, "AND") ||
          eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "SELECT"))) {
      return false;
    }
    if (t->tokenKind == TokenKind::Word) {
      const auto kwTier = classifyDialectKeyword(d, tx);
      if (kwTier == KeywordTier::Reserved || kwTier == KeywordTier::TypeFuncNameKeyword) {
        if (!(eqAsciiUpper(tx, "SELECT") || eqAsciiUpper(tx, "FROM") || eqAsciiUpper(tx, "WHERE") ||
              eqAsciiUpper(tx, "ORDER") || eqAsciiUpper(tx, "LIMIT") || eqAsciiUpper(tx, "AS") ||
              eqAsciiUpper(tx, "AND") || eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "NOT") ||
              eqAsciiUpper(tx, "JOIN") || eqAsciiUpper(tx, "ON") || eqAsciiUpper(tx, "LEFT") ||
              eqAsciiUpper(tx, "RIGHT") || eqAsciiUpper(tx, "INNER") || eqAsciiUpper(tx, "OUTER") ||
              eqAsciiUpper(tx, "FULL") || eqAsciiUpper(tx, "CROSS") || eqAsciiUpper(tx, "CASE") ||
              eqAsciiUpper(tx, "WHEN") || eqAsciiUpper(tx, "THEN") || eqAsciiUpper(tx, "ELSE") ||
              eqAsciiUpper(tx, "END") || eqAsciiUpper(tx, "ASC") || eqAsciiUpper(tx, "DESC") ||
              eqAsciiUpper(tx, "NULLS") || eqAsciiUpper(tx, "FIRST") || eqAsciiUpper(tx, "LAST") ||
              eqAsciiUpper(tx, "DISTINCT") || eqAsciiUpper(tx, "ALL") || eqAsciiUpper(tx, "WITH"))) {
          return false;
        }
      }
      // PG typed literal syntax: type_name 'literal' (including quoted or qualified type names).
      if (i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
        return false;
      }
      if (eqAsciiUpper(tx, "LIMIT") && i + 1 < toks.size() &&
          toks[i + 1]->tokenKind == TokenKind::Word &&
          !eqAsciiUpper(toks[i + 1]->text, "NULL") &&
          !eqAsciiUpper(toks[i + 1]->text, "ALL")) {
        return false;
      }
    }
    if (parenDepth == 0) {
      if (eqAsciiUpper(tx, "CROSS") || eqAsciiUpper(tx, "NATURAL")) {
        sawJoinModifierNoCond = true;
      } else if (eqAsciiUpper(tx, "JOIN")) {
        if (pendingJoinCond || sawCommaInFrom) return false;
        inFrom = true;
        inLimit = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
        pendingJoinCond = !sawJoinModifierNoCond;
        sawJoinModifierNoCond = false;
      } else if (eqAsciiUpper(tx, "ON") || eqAsciiUpper(tx, "USING")) {
        pendingJoinCond = false;
      } else if (eqAsciiUpper(tx, "FROM")) {
        inFrom = true;
        sawCommaInFrom = false;
        inLimit = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
        sawJoinModifierNoCond = false;
      } else if (eqAsciiUpper(tx, "WHERE") || eqAsciiUpper(tx, "ORDER")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = false;
        inWhereOrOrder = true;
        inOrderBy = eqAsciiUpper(tx, "ORDER");
        sawCmpInGroup = false;
      } else if (eqAsciiUpper(tx, "SELECT") || eqAsciiUpper(tx, "SET") ||
                 eqAsciiUpper(tx, "VALUES")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = false;
        inWhereOrOrder = false;
        inOrderBy = false;
        sawCmpInGroup = false;
      } else if (eqAsciiUpper(tx, "LIMIT")) {
        if (pendingJoinCond) return false;
        inFrom = false;
        sawCommaInFrom = false;
        inLimit = true;
        inWhereOrOrder = false;
        inOrderBy = false;
      } else if (eqAsciiUpper(tx, "AND") || eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "WHEN") ||
                 eqAsciiUpper(tx, "THEN") || eqAsciiUpper(tx, "ELSE")) {
        sawCmpInGroup = false;
      }
    } else if (eqAsciiUpper(tx, "AND") || eqAsciiUpper(tx, "OR") || eqAsciiUpper(tx, "WHEN") ||
               eqAsciiUpper(tx, "THEN") || eqAsciiUpper(tx, "ELSE")) {
      parenCmpCount[parenDepth] = 0;
    }
    if (eqAsciiUpper(tx, "LIKE") || eqAsciiUpper(tx, "ILIKE") || eqAsciiUpper(tx, "BETWEEN")) {
      if (parenDepth == 0 && sawCmpInGroup) return false;
      if (parenDepth == 0) sawCmpInGroup = true;
      else if (parenCmpCount[parenDepth] > 0) return false;
      else parenCmpCount[parenDepth] = 1;
    }
    if (eqAsciiUpper(tx, "RECURSIVE") || eqAsciiUpper(tx, "UNION") ||
        eqAsciiUpper(tx, "TABLE") ||
        eqAsciiUpper(tx, "INTERSECT") || eqAsciiUpper(tx, "EXCEPT") ||
        eqAsciiUpper(tx, "GROUP") || eqAsciiUpper(tx, "HAVING") ||
        eqAsciiUpper(tx, "OVER") || eqAsciiUpper(tx, "FILTER") ||
        eqAsciiUpper(tx, "WINDOW") || eqAsciiUpper(tx, "USING") ||
        eqAsciiUpper(tx, "NATURAL") || eqAsciiUpper(tx, "LATERAL") ||
        eqAsciiUpper(tx, "ONLY") || eqAsciiUpper(tx, "FETCH") ||
        eqAsciiUpper(tx, "OFFSET") || eqAsciiUpper(tx, "FOR") ||
        eqAsciiUpper(tx, "AT") || eqAsciiUpper(tx, "COLLATE") ||
        eqAsciiUpper(tx, "SIMILAR") || eqAsciiUpper(tx, "ESCAPE") ||
        eqAsciiUpper(tx, "NULLIF") || eqAsciiUpper(tx, "GREATEST") ||
        eqAsciiUpper(tx, "LEAST") || eqAsciiUpper(tx, "DATE_PART") ||
        eqAsciiUpper(tx, "DATE_TRUNC") || eqAsciiUpper(tx, "DATE_BIN") ||
        eqAsciiUpper(tx, "OVERRIDING") || eqAsciiUpper(tx, "CONFLICT") ||
        eqAsciiUpper(tx, "RETURNING") || eqAsciiUpper(tx, "ARRAY") ||
        eqAsciiUpper(tx, "UNKNOWN") || eqAsciiUpper(tx, "ROWS") ||
        eqAsciiUpper(tx, "ORDINALITY") || eqAsciiUpper(tx, "CURRENT") ||
        eqAsciiUpper(tx, "DEFAULT") || eqAsciiUpper(tx, "VALUES") ||
        eqAsciiUpper(tx, "INTO") || eqAsciiUpper(tx, "VARIADIC") ||
        eqAsciiUpper(tx, "TABLESAMPLE") || eqAsciiUpper(tx, "UNNEST") ||
        eqAsciiUpper(tx, "JSON_TABLE") || eqAsciiUpper(tx, "JSON_OBJECT") ||
        eqAsciiUpper(tx, "JSON_ARRAY") || eqAsciiUpper(tx, "JSON_VALUE") ||
        eqAsciiUpper(tx, "JSON_QUERY") || eqAsciiUpper(tx, "JSON_EXISTS") ||
        eqAsciiUpper(tx, "CAST") || eqAsciiUpper(tx, "EXTRACT") ||
        eqAsciiUpper(tx, "IS") || eqAsciiUpper(tx, "DAY") ||
        eqAsciiUpper(tx, "COLLATION") || eqAsciiUpper(tx, "SESSION_USER") ||
        eqAsciiUpper(tx, "CURRENT_USER") || eqAsciiUpper(tx, "CURRENT_DATE") ||
        eqAsciiUpper(tx, "CURRENT_TIME") || eqAsciiUpper(tx, "CURRENT_TIMESTAMP") ||
        eqAsciiUpper(tx, "LOCALTIME") || eqAsciiUpper(tx, "LOCALTIMESTAMP") ||
        eqAsciiUpper(tx, "XMLPARSE") || eqAsciiUpper(tx, "XMLSERIALIZE") ||
        eqAsciiUpper(tx, "XMLELEMENT") || eqAsciiUpper(tx, "XMLFOREST") ||
        eqAsciiUpper(tx, "XMLPI") || eqAsciiUpper(tx, "XMLROOT") ||
        eqAsciiUpper(tx, "XMLCONCAT") || eqAsciiUpper(tx, "XML") ||
        eqAsciiUpper(tx, "TRUE") || eqAsciiUpper(tx, "FALSE") ||
        eqAsciiUpper(tx, "NULL") || eqAsciiUpper(tx, "BETWEEN") ||
        eqAsciiUpper(tx, "LIKE") || eqAsciiUpper(tx, "ILIKE") ||
        eqAsciiUpper(tx, "IN") || eqAsciiUpper(tx, "EXISTS") ||
        eqAsciiUpper(tx, "SUBSTRING") || eqAsciiUpper(tx, "POSITION") ||
        eqAsciiUpper(tx, "TRIM") || eqAsciiUpper(tx, "OVERLAY") ||
        eqAsciiUpper(tx, "GREATEST") || eqAsciiUpper(tx, "LEAST") ||
        eqAsciiUpper(tx, "COALESCE") || eqAsciiUpper(tx, "TREAT")) {
      return false;
    }
    if (eqAsciiUpper(tx, "DISTINCT")) {
      return false;
    }
    if (eqAsciiUpper(tx, "LIMIT") && i + 1 < toks.size() &&
        toks[i + 1]->tokenKind == TokenKind::Word &&
        eqAsciiUpper(toks[i + 1]->text, "ALL")) {
      return false;
    }
    if ((eqAsciiUpper(tx, "DATE") || eqAsciiUpper(tx, "TIME") ||
         eqAsciiUpper(tx, "TIMESTAMP") || eqAsciiUpper(tx, "INTERVAL")) &&
        i + 1 < toks.size() && toks[i + 1]->tokenKind == TokenKind::String) {
      return false;
    }
    if (eqAsciiUpper(tx, "COUNT") || eqAsciiUpper(tx, "SUM") ||
        eqAsciiUpper(tx, "AVG") || eqAsciiUpper(tx, "MIN") ||
        eqAsciiUpper(tx, "MAX")) {
      if (i + 1 < toks.size() && toks[i + 1]->text == "(") {
        return false;
      }
    }
    if (eqAsciiUpper(tx, "NORMALIZE") || eqAsciiUpper(tx, "OVERLAPS") ||
        eqAsciiUpper(tx, "NFC") || eqAsciiUpper(tx, "NFD") ||
        eqAsciiUpper(tx, "NFKC") || eqAsciiUpper(tx, "NFKD") ||
        eqAsciiUpper(tx, "MATERIALIZED") || eqAsciiUpper(tx, "NULLS") ||
        eqAsciiUpper(tx, "ANALYSE") || eqAsciiUpper(tx, "AUTHORIZATION") ||
        eqAsciiUpper(tx, "BINARY") || eqAsciiUpper(tx, "TIMESTAMP") ||
        eqAsciiUpper(tx, "TIMESTAMPTZ") || eqAsciiUpper(tx, "TIMETZ") ||
        eqAsciiUpper(tx, "INTERVAL")) {
      return false;
    }
  }
  if (pendingJoinCond) return false;
  return true;
}

} // namespace

static std::unique_ptr<Compilation> compileSource(
    Dialect d, std::string sql, LanguageOptions options,
    const CatalogSnapshot *catalog, NameResolutionContext names,
    std::string file, NameCompletionProbe *probe,
    cst::ParserCstEventRecorder *cstRecorder = nullptr) {
  if (sql.size() > options.limits.sourceBytes) {
    auto out = std::make_unique<Compilation>(d, "", options, std::move(file));
    out->report(DiagnosticCode::ResourceLimit, {}, "source byte limit exceeded");
    return out;
  }
  if (syntaxDialectTraits(d).isSqlServer || syntaxDialectTraits(d).isH2 || lexerDialectTraits(d).isDrill)
    if (const auto *script = dynamic_cast<const ScriptContext *>(catalog))
      script->applyLanguageOptions(options);
  auto out = std::make_unique<Compilation>(d, std::move(sql), options, std::move(file));
  names.dialect = d;
  names.configureSqlServerQueryNames(d, options);
  setFabricWarehouseNamePolicy(names, options, catalog);
  if (options.extension == SqlExtension::EdbAdvancedServer && !names.edbCompatibility)
    names.edbCompatibility.emplace();
  if (options.extension == SqlExtension::Redshift && !names.redshiftSuperSettings)
    names.redshiftSuperSettings.emplace();
  out->names = names;
  try {
    checkStop(*out);
    if (!options.forceLegacyParser &&
        (options.cstDirectModelLowering || isStrictCstGraduated(d, options)) &&
        !probe && !cstRecorder && !currentExprEventSink() &&
        !options.describeSelectArity && !options.describeQueryOutput &&
        options.unreferencedOutputLimit == 0 &&
        options.sqlServerResultAnalysis == SqlServerResultAnalysis::None &&
        !options.expectedTokensCursor &&
        (options.cstDirectModelLowering ||
         (names.locals.empty() && !names.localScope &&
          names.environment == SemanticEnvironment::Sql &&
          !names.postgresPreparedParameters &&
          options.limits.queries == decltype(options.limits){}.queries &&
          options.limits.columnsPerQuery == decltype(options.limits){}.columnsPerQuery &&
          options.limits.inferredColumns == decltype(options.limits){}.inferredColumns))) {
      auto cstParsed = cst::parseSqlCst(d, out->source.text(), options, /*cache=*/nullptr,
                                        /*preferMainParserEvents=*/false);
      if (cstParsed.green && cstParsed.diagnostics.empty() &&
          (options.cstDirectModelLowering ||
           dialectSpecFor(d).canonicalName != "postgresql" ||
           (!dynamic_cast<const ScriptContext *>(catalog) &&
            isPostgresGraduatedEligible(d, *cstParsed.green, catalog)))) {
        auto lowered = lowerCstToModel(*cstParsed.green, out->source.text(), d, catalog, names, options);
        if (lowered.supported) {
          out->model = std::move(lowered.program);
          out->syntaxValid = true;
          populateCompilationFromGreen(*cstParsed.green, *out);
          if (!lowered.diagnostics.empty()) {
            for (const auto &diag : lowered.diagnostics) {
              if (diag.code == DiagnosticCode::ExpectedToken ||
                  diag.code == DiagnosticCode::LexicalError ||
                  diag.code == DiagnosticCode::UnsupportedSyntax ||
                  diag.code == DiagnosticCode::UnsupportedVersion) {
                out->syntaxValid = false;
                break;
              }
            }
            out->diagnostics = std::move(lowered.diagnostics);
            return out;
          }
          inferSqlTypes(*out, lowered.bindingOrder, 0, 0);
          validateModelSemantics(*out, lowered.bindingOrder);
          validateTypedDialectSemantics(*out);
          return out;
        }
      }
    }
    lex(*out);
    std::unique_ptr<Parser> parser;
    if (out->diagnostics.empty()) {
      parser = createParser(*out);
      parser->setNameCompletionProbe(probe);
      parser->setCstEventRecorder(cstRecorder);
      parser->parse();
    }
    out->syntaxValid = out->diagnostics.empty();
    if (out->syntaxValid && parser && !parser->analysisDiagnostics().empty()) {
      out->diagnostics = parser->analysisDiagnostics();
      return out;
    }
    if (out->syntaxValid) {
      lowerAndAnalyze(*out, catalog, names);
      validateTypedDialectSemantics(*out);
      const auto exactSignedDomain = [](const SqlType &type, int dimensions) {
        return type.family == TypeFamily::Integer && type.unsignedInteger == false &&
               (type.bits == 16 || type.bits == 32 || type.bits == 64) &&
               type.arrayDimensions == dimensions && type.opaqueName.empty() &&
               type.flavor.empty();
      };
      if (out->diagnostics.empty() && syntaxDialectTraits(d).isPostgres) {
        for (const auto &query : out->model) {
          checkStop(*out);
          for (const auto &table : query.tables) {
            if (table.postgresFunction != PostgresRowFunction::Unnest)
              continue;
            const auto &source = out->model.at(table.query - 1);
            const auto &call = source.expressions.at(source.projections.front().expression);
            const auto &argument = source.expressions.at(call.operands.front());
            const auto &type = out->model.types.get(argument.sqlType);
            const bool otherScalar =
                type.arrayDimensions == 1 && !type.structured &&
                ((type.family == TypeFamily::Boolean && type.flavor.empty()) ||
                 (type.family == TypeFamily::VarBinary && type.flavor == "BYTEA") ||
                 (type.family == TypeFamily::VarCharacter && type.flavor == "TEXT") ||
                 (out->options.extension == SqlExtension::TimescaleDb &&
                  (type.family == TypeFamily::Timestamp || type.family == TypeFamily::Date ||
                   type.family == TypeFamily::Interval || type.family == TypeFamily::Decimal)));
            if ((type.family != TypeFamily::Unknown && !exactSignedDomain(type, 1) && !otherScalar) ||
                !type.opaqueName.empty() ||
                (call.routineResolved && (call.extraOrEmpty().routineSchema != "pg_catalog" ||
                                          call.routineKind != RoutineKind::TableFunction)))
              out->report(DiagnosticCode::UnsupportedSyntax, argument.origin,
                          "native UNNEST relation supports one signed integer, Boolean, BYTEA or TEXT array");
          }
          if (!out->options.calciteExtensions)
            continue;
          for (const auto &call : query.expressions) {
            if (call.kind != ExprKind::Call || call.value != "withinDistinct")
              continue;
            const auto &row = query.expressions.at(call.operands.front());
            for (const auto key : row.operands) {
              const auto &expression = query.expressions.at(key);
              const auto &type = out->model.types.get(expression.sqlType);
              if (!exactSignedDomain(type, 0))
                out->report(DiagnosticCode::UnsupportedSyntax, expression.origin,
                            "WITHIN DISTINCT requires verified signed integer keys");
            }
          }
        }
      }
    }
  } catch (const CompilationAborted &) {
    out->syntaxValid = false;
    out->model.queries.clear();
    out->model.roots.clear();
  }
  return out;
}

std::unique_ptr<Compilation> compile(Dialect dialect, std::string sql,
                                     LanguageOptions options, const CatalogSnapshot *catalog,
                                     NameResolutionContext names, std::string file) {
  return compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                       std::move(file), nullptr);
}

std::unique_ptr<Compilation> compileWithCstEvents(
    Dialect dialect, std::string sql, LanguageOptions options, const CatalogSnapshot *catalog,
    NameResolutionContext names, cst::ParserCstEventRecorder *cstRecorder) {
  return compileSource(dialect, std::move(sql), std::move(options), catalog, std::move(names),
                       "<cst-events>", nullptr, cstRecorder);
}

std::unique_ptr<Compilation> compileWithNameCompletion(
    Dialect dialect, std::string sql, LanguageOptions options, const CatalogSnapshot *catalog,
    NameResolutionContext names, NameCompletionProbe &probe) {
  auto compiled = compileSource(dialect, std::move(sql), std::move(options), catalog,
                                std::move(names), "<completion>", &probe);
  const auto range = probe.oracleIteratorQuerySource;
  if (range.end > range.begin && range.end <= compiled->source.text().size()) {
    auto context = compiled->names;
    context.environment = SemanticEnvironment::Sql;
    context.localPolicy = LocalNamePolicy::PreferColumns;
    auto rowOptions = compiled->options;
    rowOptions.describeQueryOutput = true;
    auto row = compile(dialect, std::string(compiled->source.slice(range)), rowOptions, catalog,
                       std::move(context));
    const auto &path = probe.oracleIteratorRecordPath;
    if (row->queryOutput)
      probe.oracleIteratorRecord =
          path.empty() ? row->queryOutput
                       : findProceduralRecordField(row->queryOutput, path.begin(), path.end()).nested;
  }
  return compiled;
}

ExpectedTokenSet expectedTokensAtCursor(Dialect dialect, std::string sql,
                                        std::size_t byteOffset, LanguageOptions options) {
  options.expectedTokensCursor = byteOffset;
  auto comp = compile(dialect, std::move(sql), std::move(options), nullptr, {});
  return comp ? comp->expectedTokens : ExpectedTokenSet{byteOffset, {}, {}};
}

std::optional<char> convertFullwidthSqlPunctuation(Dialect dialect,
                                                   std::string_view prefixSql,
                                                   std::string_view fullwidthUtf8,
                                                   LanguageOptions options) {
  auto mapFullwidth = [](std::string_view u8) -> std::optional<char> {
    if (u8 == "\xEF\xBC\x9B") return ';';
    if (u8 == "\xEF\xBC\x8C") return ',';
    if (u8 == "\xEF\xBC\x88") return '(';
    if (u8 == "\xEF\xBC\x89") return ')';
    if (u8 == "\xEF\xBC\x9D") return '=';
    if (u8 == "\xEF\xBC\x9C") return '<';
    if (u8 == "\xEF\xBC\x9E") return '>';
    if (u8 == "\xEF\xBC\x9A") return ':';
    if (u8 == "\xE2\x80\x98" || u8 == "\xE2\x80\x99") return '\'';
    if (u8 == "\xE2\x80\x9C" || u8 == "\xE2\x80\x9D") return '"';
    return std::nullopt;
  };
  const auto asciiOpt = mapFullwidth(fullwidthUtf8);
  if (!asciiOpt || prefixSql.empty() || prefixSql.size() > 512 * 1024)
    return std::nullopt;
  const char ascii = *asciiOpt;

  if (ascii == '\'' || ascii == '"') {
    auto asciiUpperWord = [](std::string_view v) {
      std::string out(v);
      for (char &ch : out)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      return out;
    };
    auto isAsciiWord = [](const Token &t) {
      if (t.kind != TokenKind::Word || t.value.empty())
        return false;
      const unsigned char head = static_cast<unsigned char>(t.value.front());
      if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z')))
        return false;
      return std::all_of(t.value.begin(), t.value.end(),
                         [](unsigned char ch) { return ch < 128; });
    };
    auto isStarterWord = [&](const Token &t) {
      if (t.kind == TokenKind::Symbol && t.value == "(") return true;
      if (!isAsciiWord(t)) return false;
      const std::string up = asciiUpperWord(t.value);
      static const std::array<std::string_view, 18> starters{
          "SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER",
          "DROP", "SHOW", "EXPLAIN", "SET", "CALL", "EXEC", "EXECUTE", "VALUES",
          "WHERE", "CASE"};
      return std::find(starters.begin(), starters.end(), std::string_view(up)) != starters.end();
    };
    std::string openProbe;
    openProbe.reserve(prefixSql.size() + 1);
    openProbe.append(prefixSql);
    openProbe.push_back(';');
    LanguageOptions lexOpts = options;
    lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, openProbe.size() + 64);
    Compilation openComp(dialect, openProbe, lexOpts, "<input>");
    if (!lex(openComp, true).has_value() && !openComp.tokens.empty()) {
      std::optional<std::size_t> endIdx;
      for (std::size_t i = openComp.tokens.size(); i > 0; --i) {
        if (openComp.tokens[i - 1].kind != TokenKind::End) {
          endIdx = i - 1;
          break;
        }
      }
      if (endIdx && openComp.tokens[*endIdx].kind == TokenKind::Symbol &&
          openComp.tokens[*endIdx].value == ";" &&
          openComp.tokens[*endIdx].range.begin == prefixSql.size()) {
        std::size_t stmtStart = 0;
        for (std::size_t i = *endIdx; i > 0; --i) {
          if (openComp.tokens[i - 1].kind == TokenKind::Symbol && openComp.tokens[i - 1].value == ";") {
            stmtStart = i;
            break;
          }
        }
        for (std::size_t i = stmtStart; i < *endIdx; ++i) {
          if (openComp.tokens[i].kind == TokenKind::Comment) continue;
          if (isStarterWord(openComp.tokens[i])) return ascii;
          break;
        }
        return std::nullopt;
      }
    }
    std::string closeProbe;
    closeProbe.reserve(prefixSql.size() + 2);
    closeProbe.append(prefixSql);
    closeProbe.push_back(ascii);
    closeProbe.push_back(';');
    LanguageOptions closeOpts = options;
    closeOpts.limits.sourceBytes = std::max<std::size_t>(closeOpts.limits.sourceBytes, closeProbe.size() + 64);
    Compilation closeComp(dialect, closeProbe, closeOpts, "<input>");
    if (!lex(closeComp, true).has_value() && !closeComp.tokens.empty()) {
      std::optional<std::size_t> endIdx;
      for (std::size_t i = closeComp.tokens.size(); i > 0; --i) {
        if (closeComp.tokens[i - 1].kind != TokenKind::End) {
          endIdx = i - 1;
          break;
        }
      }
      if (endIdx && closeComp.tokens[*endIdx].kind == TokenKind::Symbol &&
          closeComp.tokens[*endIdx].value == ";" &&
          closeComp.tokens[*endIdx].range.begin == prefixSql.size() + 1 &&
          closeComp.tokens[*endIdx].range.end == prefixSql.size() + 2) {
        return ascii;
      }
    }
    return std::nullopt;
  }

  std::string probe;
  probe.reserve(prefixSql.size() + 1);
  probe.append(prefixSql);
  probe.push_back(ascii);

  LanguageOptions lexOpts = options;
  lexOpts.limits.sourceBytes = std::max<std::size_t>(lexOpts.limits.sourceBytes, probe.size() + 64);
  Compilation probeComp(dialect, probe, lexOpts, "<input>");
  if (lex(probeComp, true).has_value() || probeComp.tokens.empty())
    return std::nullopt;

  std::optional<std::size_t> lastIdx;
  for (std::size_t idx = probeComp.tokens.size(); idx > 0; --idx) {
    if (probeComp.tokens[idx - 1].kind != TokenKind::End) {
      lastIdx = idx - 1;
      break;
    }
  }
  if (!lastIdx)
    return std::nullopt;
  const auto &lastTok = probeComp.tokens[*lastIdx];
  if (lastTok.kind != TokenKind::Symbol ||
      lastTok.range.end != prefixSql.size() + 1 ||
      lastTok.value.empty() ||
      lastTok.value.back() != ascii)
    return std::nullopt;
  if (ascii == ';' && lastTok.range.begin != prefixSql.size())
    return std::nullopt;

  std::size_t stmtStartIdx = 0;
  for (std::size_t idx = *lastIdx; idx > 0; --idx) {
    const auto &tok = probeComp.tokens[idx - 1];
    if (tok.kind == TokenKind::Symbol && tok.value == ";") {
      stmtStartIdx = idx;
      break;
    }
  }

  std::optional<std::size_t> firstNonCommentIdx;
  std::optional<std::size_t> prevNonCommentIdx;
  std::size_t parenDepth = 0;
  std::size_t bracketDepth = 0;
  for (std::size_t idx = stmtStartIdx; idx < *lastIdx; ++idx) {
    const auto &tok = probeComp.tokens[idx];
    if (tok.kind == TokenKind::Comment)
      continue;
    if (!firstNonCommentIdx)
      firstNonCommentIdx = idx;
    prevNonCommentIdx = idx;
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      ++parenDepth;
      ++bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      if (parenDepth > 0) --parenDepth;
      if (bracketDepth > 0) --bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "[") {
      ++bracketDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "]" && bracketDepth > 0) {
      --bracketDepth;
    }
  }
  if (!firstNonCommentIdx)
    return std::nullopt;

  auto asciiUpperWord = [](std::string_view v) {
    std::string out(v);
    for (char &ch : out)
      ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return out;
  };
  auto isAsciiWord = [](const Token &t) {
    if (t.kind != TokenKind::Word || t.value.empty())
      return false;
    const unsigned char head = static_cast<unsigned char>(t.value.front());
    if (!((head >= 'A' && head <= 'Z') || (head >= 'a' && head <= 'z')))
      return false;
    return std::all_of(t.value.begin(), t.value.end(),
                       [](unsigned char ch) { return ch < 128; });
  };
  auto isRecognizedSqlStarter = [&](const Token &t) {
    if (t.kind == TokenKind::Symbol && t.value == "(")
      return true;
    if (!isAsciiWord(t))
      return false;
    const std::string up = asciiUpperWord(t.value);
    static const std::array<std::string_view, 48> starters{
        "SELECT", "WITH", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER",
        "DROP", "TRUNCATE", "REPLACE", "SHOW", "DESCRIBE", "DESC", "EXPLAIN", "USE",
        "SET", "CALL", "EXEC", "EXECUTE", "BEGIN", "DECLARE", "GRANT", "REVOKE",
        "PRAGMA", "VACUUM", "ANALYZE", "OPTIMIZE", "FLUSH", "VALUES", "TABLE", "COPY",
        "LOAD", "IMPORT", "EXPORT", "LOCK", "UNLOCK", "COMMIT", "ROLLBACK", "SAVEPOINT",
        "PREPARE", "DEALLOCATE", "DO", "RETURN", "IF", "WHILE", "LOOP", "FOR"};
    if (std::find(starters.begin(), starters.end(), std::string_view(up)) != starters.end())
      return true;
    return up == "CASE" || up == "UPSERT" || up == "COMMENT" || up == "RENAME" ||
           up == "REFRESH" || up == "ATTACH" || up == "DETACH";
  };

  const Token &firstTok = probeComp.tokens[*firstNonCommentIdx];
  if (ascii == ';') {
    if (bracketDepth > 0)
      return std::nullopt;
    const auto firstTokenByte = firstTok.range.begin;
    if (firstTokenByte >= prefixSql.size())
      return std::nullopt;
    std::string stmtText;
    stmtText.reserve(prefixSql.size() - firstTokenByte + 1);
    stmtText.append(prefixSql.substr(firstTokenByte));
    stmtText.push_back(';');
    if (stmtText.size() > 64 * 1024)
      return std::nullopt;

    LanguageOptions parseOpts = options;
    parseOpts.limits.sourceBytes = 64 * 1024;
    parseOpts.limits.tokens = 8192;
    parseOpts.limits.nodes = 8192;
    parseOpts.limits.statements = 8;
    parseOpts.limits.diagnostics = 16;

    auto comp = compile(dialect, stmtText, std::move(parseOpts), nullptr, {});
    if (!comp)
      return std::nullopt;
    if (comp->syntaxValid)
      return ';';
    if (!isAsciiWord(firstTok) || comp->diagnostics.empty())
      return std::nullopt;
    const bool ok = std::all_of(comp->diagnostics.begin(), comp->diagnostics.end(), [&](const Diagnostic &d) {
      return d.code == DiagnosticCode::UnsupportedSyntax ||
             d.code == DiagnosticCode::UnsupportedVersion ||
             d.range.begin >= stmtText.size();
    });
    return ok ? std::optional<char>(';') : std::nullopt;
  }

  if (!isRecognizedSqlStarter(firstTok))
    return std::nullopt;
  if (ascii == ')')
    return parenDepth > 0 ? std::optional<char>(')') : std::nullopt;
  if (ascii == ':') {
    if (lastTok.value == "::")
      return ':';
    if (prevNonCommentIdx) {
      const Token &prev = probeComp.tokens[*prevNonCommentIdx];
      if ((prev.kind == TokenKind::Word || prev.kind == TokenKind::Identifier ||
           (prev.kind == TokenKind::Symbol && prev.value == ")")) &&
          prev.range.end == prefixSql.size())
        return ':';
      if (prev.kind == TokenKind::Symbol) {
        const std::string_view sv = prev.value;
        if (sv == "=" || sv == "(" || sv == "," || sv == "+" || sv == "-" ||
            sv == "*" || sv == "/" || sv == "<" || sv == ">" || sv == "<=" ||
            sv == ">=" || sv == "<>" || sv == "!=" || sv == ":=")
          return ':';
      } else if (prev.kind == TokenKind::Word) {
        const std::string up = asciiUpperWord(prev.value);
        if (up == "WHERE" || up == "AND" || up == "OR" || up == "VALUES" ||
            up == "SET" || up == "IN" || up == "LIKE" || up == "ILIKE" ||
            up == "LIMIT" || up == "OFFSET" || up == "HAVING" || up == "ON" ||
            up == "WHEN" || up == "THEN" || up == "ELSE" || up == "RETURN")
          return ':';
      }
    }
    return std::nullopt;
  }
  return ascii;
}

bool shouldConvertFullwidthSemicolon(Dialect dialect,
                                     std::string_view prefixSql,
                                     LanguageOptions options) {
  return convertFullwidthSqlPunctuation(dialect, prefixSql, "\xEF\xBC\x9B", std::move(options)) == ';';
}

std::vector<SourceRange> computeAstSelectionChain(Dialect dialect,
                                                  const std::string &sql,
                                                  SourceRange selection,
                                                  LanguageOptions options) {
  if (sql.empty()) return {};
  selection.begin = std::min(selection.begin, sql.size());
  selection.end = std::min(selection.end, sql.size());
  if (selection.end < selection.begin) std::swap(selection.begin, selection.end);

  options.limits.sourceBytes = std::max<std::size_t>(options.limits.sourceBytes, sql.size() + 64);
  options.limits.tokens = std::max<std::size_t>(options.limits.tokens, 32768);
  options.limits.statements = std::max<std::size_t>(options.limits.statements, 64);
  auto comp = compile(dialect, sql, std::move(options), nullptr, {});
  if (!comp) return {{0, sql.size()}};

  std::vector<SourceRange> candidates;
  auto pushRange = [&](SourceRange r) {
    if (r.begin < r.end && r.end <= sql.size() &&
        r.begin <= selection.begin && selection.end <= r.end) {
      candidates.push_back(r);
    }
  };

  for (const auto &tok : comp->tokens) {
    if (tok.kind != TokenKind::End)
      pushRange(tok.range);
  }

  std::vector<std::size_t> parenStack;
  for (const auto &tok : comp->tokens) {
    if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      parenStack.push_back(tok.range.begin);
    } else if (tok.kind == TokenKind::Symbol && tok.value == ")" && !parenStack.empty()) {
      const std::size_t openPos = parenStack.back();
      parenStack.pop_back();
      pushRange({openPos, tok.range.end});
      if (openPos + 1 < tok.range.begin)
        pushRange({openPos + 1, tok.range.begin});
    }
  }

  {
    std::size_t stmtBegin = 0;
    std::size_t stmtEnd = sql.size();
    bool sawBegin = false;
    for (const auto &tok : comp->tokens) {
      if (tok.kind == TokenKind::End) break;
      if (tok.kind == TokenKind::Symbol && tok.value == ";") {
        if (tok.range.end <= selection.begin) {
          stmtBegin = tok.range.end;
          sawBegin = true;
        } else if (tok.range.begin >= selection.end) {
          stmtEnd = tok.range.end;
          break;
        }
      }
    }
    (void)sawBegin;
    while (stmtBegin < stmtEnd && std::isspace(static_cast<unsigned char>(sql[stmtBegin])))
      ++stmtBegin;
    while (stmtEnd > stmtBegin && std::isspace(static_cast<unsigned char>(sql[stmtEnd - 1])))
      --stmtEnd;
    pushRange({stmtBegin, stmtEnd});
  }

  for (const auto &q : comp->model.queries) {
    pushRange(q.origin);
    for (const auto &e : q.expressions)
      pushRange(e.origin);
    for (const auto &t : q.tables)
      pushRange(t.sourceNameOrigin);
    for (const auto &w : q.namedWindows)
      pushRange(w.origin);
  }
  pushRange({0, sql.size()});

  std::sort(candidates.begin(), candidates.end(), [](const SourceRange &a, const SourceRange &b) {
    const auto la = a.end - a.begin;
    const auto lb = b.end - b.begin;
    if (la != lb) return la < lb;
    return a.begin < b.begin;
  });
  candidates.erase(std::unique(candidates.begin(), candidates.end(),
                               [](const SourceRange &a, const SourceRange &b) {
                                 return a.begin == b.begin && a.end == b.end;
                               }),
                   candidates.end());

  const std::size_t selLen = selection.end - selection.begin;
  std::vector<SourceRange> chain;
  for (const auto &r : candidates) {
    if ((r.end - r.begin) > selLen)
      chain.push_back(r);
  }
  return chain;
}

} // namespace quesail::sql::compiler

namespace quesail::sql::cst {

MainParserCstOutput parseSqlCstWithMainParser(compiler::Dialect dialect,
                                              std::string_view source,
                                              compiler::LanguageOptions options,
                                              const compiler::CatalogSnapshot *catalog,
                                              compiler::NameResolutionContext names,
                                              GreenNodeCache *cache) {
  ParserCstEventRecorder recorder;
  MainParserCstOutput out;
  out.compilation = compiler::compileWithCstEvents(
      dialect, std::string(source), std::move(options), catalog, std::move(names), &recorder);
  out.parserEventCount = recorder.recordedCount();
  if (out.compilation) {
    out.cst = buildGreenCstFromParserEvents(dialect, source, *out.compilation, recorder, cache);
  } else {
    out.cst = buildGreenCstFromParserEvents(dialect, source, recorder, options, cache);
  }
  return out;
}

} // namespace quesail::sql::cst
