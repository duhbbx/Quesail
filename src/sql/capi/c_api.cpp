#include "quesail/sql/c_api.h"
#include "c_api_json.hpp"

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/conversion_matrix.hpp"
#include "quesail/sql/compiler/dialect_manifest.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/schema_migration_pipeline.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/rewrite_rule_dsl.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace {

using namespace quesail::sql;
namespace json = quesail::sql::capi::json;

char *dupJsonString(const std::string &s) {
  char *buf = static_cast<char *>(std::malloc(s.size() + 1));
  if (!buf) return nullptr;
  std::memcpy(buf, s.data(), s.size());
  buf[s.size()] = '\0';
  return buf;
}

std::string makeErrorJson(std::string_view msg) {
  json::Value obj = json::Value::object();
  obj.set("ok", false);
  obj.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  obj.set("error", std::string(msg));
  return json::dump(obj);
}

std::string lowerAscii(std::string s) {
  for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

const char *severityName(compiler::DiagnosticSeverity s) {
  switch (s) {
  case compiler::DiagnosticSeverity::Error: return "error";
  case compiler::DiagnosticSeverity::Warning: return "warning";
  case compiler::DiagnosticSeverity::Info: return "info";
  case compiler::DiagnosticSeverity::Hint: return "hint";
  }
  return "warning";
}

compiler::ValueType parseValueType(std::string_view typeStr) {
  const std::string t = lowerAscii(std::string(typeStr));
  if (t.find("int") != std::string::npos || t.find("serial") != std::string::npos) {
    return compiler::ValueType::Integer;
  }
  if (t.find("dec") != std::string::npos || t.find("num") != std::string::npos ||
      t.find("float") != std::string::npos || t.find("double") != std::string::npos ||
      t.find("real") != std::string::npos) {
    return compiler::ValueType::Decimal;
  }
  if (t.find("bool") != std::string::npos) return compiler::ValueType::Boolean;
  if (t.find("char") != std::string::npos || t.find("text") != std::string::npos ||
      t.find("clob") != std::string::npos || t.find("string") != std::string::npos ||
      t.find("json") != std::string::npos) {
    return compiler::ValueType::String;
  }
  if (t.find("blob") != std::string::npos || t.find("byte") != std::string::npos ||
      t.find("binary") != std::string::npos) {
    return compiler::ValueType::Binary;
  }
  return compiler::ValueType::Unknown;
}

struct RequestContext {
  compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
  compiler::SqlExtension extension = compiler::SqlExtension::None;
  compiler::LanguageOptions lang;
  compiler::NameResolutionContext names;
  compiler::MemoryCatalog catalog;
  optimizer::MemoryStatistics stats;
  bool hasCatalog = false;
  bool hasStats = false;
  std::string sql;
};

bool loadCommonContext(const json::Value &req, RequestContext &ctx, std::string &err) {
  if (!req.isObject()) {
    err = "request JSON must be an object";
    return false;
  }
  const std::string dialectStr = req.getString("dialect", req.getString("sourceDialect", "postgresql"));
  if (const auto prof = compiler::parseDialectProfile(dialectStr)) {
    ctx.dialect = prof->dialect;
    ctx.extension = prof->extension;
  } else if (const auto d = compiler::parseDialect(dialectStr)) {
    ctx.dialect = *d;
  } else {
    err = "unknown dialect: " + dialectStr;
    return false;
  }
  ctx.lang.extension = ctx.extension;
  ctx.sql = req.getString("sql");
  ctx.names.dialect = ctx.dialect;
  ctx.names.database = req.getString("defaultDatabase", req.getString("database"));
  ctx.names.schema = req.getString("defaultSchema", req.getString("schema"));

  if (const auto *catVal = req.find("catalog"); catVal && catVal->isObject()) {
    if (const auto *tablesVal = catVal->find("tables"); tablesVal && tablesVal->isArray()) {
      for (const auto &tv : *tablesVal->asArray()) {
        if (!tv.isObject()) continue;
        compiler::TableDefinition tbl;
        tbl.database = tv.getString("database", ctx.names.database);
        tbl.schema = tv.getString("schema", ctx.names.schema);
        tbl.name = tv.getString("name");
        if (tbl.name.empty()) continue;
        if (const auto *colsVal = tv.find("columns"); colsVal && colsVal->isArray()) {
          for (const auto &cv : *colsVal->asArray()) {
            if (!cv.isObject()) continue;
            compiler::ColumnDefinition col;
            col.name = cv.getString("name");
            if (col.name.empty()) continue;
            col.type = parseValueType(cv.getString("type"));
            if (const auto *nul = cv.find("nullable"); nul && nul->asBool()) {
              col.nonNullKnown = !(*nul->asBool());
            }
            tbl.columns.push_back(std::move(col));
          }
        }
        if (const auto rowsOpt = tv.getInt("rows"); rowsOpt && *rowsOpt >= 0) {
          optimizer::TableStatistics st;
          st.database = tbl.database;
          st.schema = tbl.schema;
          st.name = tbl.name;
          st.rows = static_cast<double>(*rowsOpt);
          st.source = optimizer::StatisticsSource::Manual;
          ctx.stats.tables.push_back(std::move(st));
          ctx.hasStats = true;
        }
        ctx.catalog.tables.push_back(std::move(tbl));
        ctx.hasCatalog = true;
      }
    }
  }
  return true;
}

json::Value serializeDiagnostic(const compiler::SourceBuffer &src,
                                const compiler::Diagnostic &d) {
  json::Value obj = json::Value::object();
  const auto p0 = src.position(std::min(d.range.begin, src.text().size()));
  const auto p1 = src.position(std::min(std::max(d.range.begin, d.range.end), src.text().size()));
  obj.set("code", static_cast<int>(d.code));
  obj.set("ruleId", d.ruleId);
  obj.set("severity", severityName(d.severity));
  obj.set("message", d.message);
  obj.set("line", p0.line);
  obj.set("column", p0.byteColumn);
  obj.set("endLine", p1.line);
  obj.set("endColumn", p1.byteColumn);
  json::Value rng = json::Value::object();
  rng.set("begin", d.range.begin);
  rng.set("end", d.range.end);
  obj.set("range", std::move(rng));
  if (d.ruleId == "lint.unused_cte_or_subquery_column" || d.ruleId == "lint.unused_cte") {
    obj.set("unnecessary", true);
    json::Value tags = json::Value::array();
    tags.push(1);
    obj.set("tags", std::move(tags));
  }
  json::Value fixes = json::Value::array();
  for (const auto &qf : d.quickFixes) {
    json::Value fo = json::Value::object();
    fo.set("id", qf.id);
    fo.set("title", qf.title);
    fo.set("isPreferred", qf.isPreferred);
    json::Value edits = json::Value::array();
    for (const auto &e : qf.edits) {
      json::Value eo = json::Value::object();
      eo.set("begin", e.range.begin);
      eo.set("end", e.range.end);
      eo.set("replacement", e.replacement);
      edits.push(std::move(eo));
    }
    fo.set("edits", std::move(edits));
    fixes.push(std::move(fo));
  }
  obj.set("quickFixes", std::move(fixes));
  return obj;
}

json::Value serializeCstNode(const cst::RedNode &node,
                             int depth,
                             int maxDepth,
                             std::size_t &budget,
                             bool includeTrivia) {
  json::Value obj = json::Value::object();
  obj.set("kind", cst::syntaxKindName(node.kind()));
  const auto rng = node.textRange();
  obj.set("begin", rng.begin);
  obj.set("end", rng.end);
  if (node.isToken()) {
    obj.set("isToken", true);
    if (node.token) obj.set("text", node.token->text);
    return obj;
  }
  if (depth >= maxDepth || budget == 0) return obj;
  json::Value children = json::Value::array();
  for (const auto &child : node.children()) {
    if (!child || budget == 0) break;
    if (!includeTrivia && child->isToken() &&
        (child->kind() == cst::SyntaxKind::WhitespaceTrivia ||
         child->kind() == cst::SyntaxKind::NewlineTrivia)) {
      continue;
    }
    --budget;
    children.push(serializeCstNode(*child, depth + 1, maxDepth, budget, includeTrivia));
  }
  obj.set("children", std::move(children));
  return obj;
}

std::string handleParseCst(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  if (ctx.lang.unreferencedOutputLimit == 0) ctx.lang.unreferencedOutputLimit = 256;
  const auto comp = compiler::compile(
      ctx.dialect, ctx.sql, ctx.lang, ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, "<capi>");
  const auto cstRes = cst::parseSqlCst(ctx.dialect, ctx.sql, ctx.lang);

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("syntaxValid", comp ? comp->syntaxValid : false);

  json::Value diags = json::Value::array();
  if (comp) {
    for (const auto &d : comp->diagnostics) diags.push(serializeDiagnostic(comp->source, d));
  }
  resp.set("diagnostics", std::move(diags));

  if (const auto root = cstRes.redRoot()) {
    const int maxDepth = static_cast<int>(std::clamp<std::int64_t>(
        req.getInt("maxDepth").value_or(32), 1, 64));
    std::size_t budget = static_cast<std::size_t>(std::clamp<std::int64_t>(
        req.getInt("maxNodes").value_or(4096), 16, 16384));
    const bool includeTrivia = req.getBool("includeTrivia", false);
    resp.set("cst", serializeCstNode(*root, 0, maxDepth, budget, includeTrivia));
  }
  if (req.getBool("includeTokens", false) && comp) {
    json::Value toks = json::Value::array();
    const std::size_t cap = std::min<std::size_t>(comp->tokens.size(), 4096);
    for (std::size_t i = 0; i < cap; ++i) {
      const auto &tk = comp->tokens[i];
      json::Value to = json::Value::object();
      to.set("begin", tk.range.begin);
      to.set("end", tk.range.end);
      to.set("value", tk.value);
      toks.push(std::move(to));
    }
    resp.set("tokens", std::move(toks));
  }
  return json::dump(resp);
}

const char *customMatchKindName(optimizer::CustomLintMatchKind mk) {
  switch (mk) {
  case optimizer::CustomLintMatchKind::CstNode: return "cst_node";
  case optimizer::CustomLintMatchKind::BannedFunction: return "banned_function";
  case optimizer::CustomLintMatchKind::BannedKeyword: return "banned_keyword";
  case optimizer::CustomLintMatchKind::NamingConvention: return "naming_convention";
  case optimizer::CustomLintMatchKind::RequireTableComment: return "require_table_comment";
  }
  return "cst_node";
}

const char *lintSeverityName(int sev) {
  switch (static_cast<optimizer::LintSeverity>(sev)) {
  case optimizer::LintSeverity::Off: return "off";
  case optimizer::LintSeverity::Hint: return "hint";
  case optimizer::LintSeverity::Info: return "info";
  case optimizer::LintSeverity::Warning: return "warning";
  case optimizer::LintSeverity::Error: return "error";
  }
  return "warning";
}

const char *planDiffKindName(optimizer::PlanDiffKind k) {
  switch (k) {
  case optimizer::PlanDiffKind::AccessPathMismatch: return "access_path_mismatch";
  case optimizer::PlanDiffKind::CardinalityDrift: return "cardinality_drift";
  case optimizer::PlanDiffKind::JoinAlgorithmMismatch: return "join_algorithm_mismatch";
  case optimizer::PlanDiffKind::MissingLiveIndexUsage: return "missing_live_index_usage";
  }
  return "cardinality_drift";
}

const char *planDiffSeverityName(optimizer::PlanDiffSeverity s) {
  switch (s) {
  case optimizer::PlanDiffSeverity::Info: return "info";
  case optimizer::PlanDiffSeverity::Warning: return "warning";
  case optimizer::PlanDiffSeverity::Critical: return "critical";
  }
  return "info";
}

const char *migrationStageName(compiler::MigrationStage st) {
  switch (st) {
  case compiler::MigrationStage::TypesAndSequences: return "types_and_sequences";
  case compiler::MigrationStage::Tables: return "tables";
  case compiler::MigrationStage::Views: return "views";
  case compiler::MigrationStage::IndexesAndDeferredForeignKeys: return "indexes_and_deferred_fks";
  case compiler::MigrationStage::RoutinesAndTriggers: return "routines_and_triggers";
  }
  return "tables";
}

const char *refactoringKindName(compiler::RefactoringKind k) {
  switch (k) {
  case compiler::RefactoringKind::ExtractCte: return "extract_cte";
  case compiler::RefactoringKind::InlineCte: return "inline_cte";
  case compiler::RefactoringKind::QualifyColumns: return "qualify_columns";
  case compiler::RefactoringKind::ImplicitJoinToExplicitJoin: return "implicit_join_to_explicit_join";
  case compiler::RefactoringKind::InToExists: return "in_to_exists";
  case compiler::RefactoringKind::SafeRenameSymbol: return "safe_rename_symbol";
  case compiler::RefactoringKind::SubqueryToCte: return "subquery_to_cte";
  case compiler::RefactoringKind::CteToSubquery: return "cte_to_subquery";
  case compiler::RefactoringKind::ExpandSelectStar: return "expand_select_star";
  case compiler::RefactoringKind::ExtractCommonPredicate: return "extract_common_predicate";
  }
  return "unknown";
}

std::optional<compiler::RefactoringKind> parseRefactoringKind(std::string_view name) {
  const std::string k = lowerAscii(std::string(name));
  if (k == "extract_cte" || k == "extract-cte") return compiler::RefactoringKind::ExtractCte;
  if (k == "inline_cte" || k == "inline-cte") return compiler::RefactoringKind::InlineCte;
  if (k == "qualify_columns" || k == "qualify-columns") return compiler::RefactoringKind::QualifyColumns;
  if (k == "implicit_join_to_explicit_join" || k == "implicit-join-to-explicit-join") {
    return compiler::RefactoringKind::ImplicitJoinToExplicitJoin;
  }
  if (k == "in_to_exists" || k == "in-to-exists") return compiler::RefactoringKind::InToExists;
  if (k == "safe_rename_symbol" || k == "safe-rename-symbol" || k == "rename") {
    return compiler::RefactoringKind::SafeRenameSymbol;
  }
  if (k == "subquery_to_cte" || k == "subquery-to-cte") return compiler::RefactoringKind::SubqueryToCte;
  if (k == "cte_to_subquery" || k == "cte-to-subquery") return compiler::RefactoringKind::CteToSubquery;
  if (k == "expand_select_star" || k == "expand-select-star") return compiler::RefactoringKind::ExpandSelectStar;
  if (k == "extract_common_predicate" || k == "extract-common-predicate") {
    return compiler::RefactoringKind::ExtractCommonPredicate;
  }
  return std::nullopt;
}

bool containsDdlKeyword(std::string_view sql) {
  const std::string low = lowerAscii(std::string(sql));
  return low.find("create ") != std::string::npos ||
         low.find("alter ") != std::string::npos ||
         low.find("drop ") != std::string::npos;
}

std::string computeFidelityGrade(const compiler::ConversionResult &res) {
  const auto &f = res.fidelity;
  if (!res.targetValidated && res.sql.empty()) return "D";
  if (f.unsupportedCount > 0 || !res.diagnostics.empty()) return "D";
  if (f.manualReviewCount > 0 || res.manualStatements > 0) return "C";
  if (f.approximateCount > 0 || res.degradedStatements > 0) return "B";
  return "A";
}

std::string handleLint(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  optimizer::LintOptions lintOpts;
  auto applyPack = [&](std::string_view packText) -> bool {
    std::string perr;
    auto parsed = optimizer::LintOptions::parseConfig(packText, &perr);
    if (!parsed) {
      err = "invalid lint config: " + perr;
      return false;
    }
    lintOpts = std::move(*parsed);
    return true;
  };
  if (const auto *cfgVal = req.find("lintConfig")) {
    if (cfgVal->isString()) {
      if (!applyPack(*cfgVal->asString())) return makeErrorJson(err);
    } else if (cfgVal->isObject()) {
      if (!applyPack(json::dump(*cfgVal))) return makeErrorJson(err);
    }
  }
  if (const auto *yamlVal = req.find("lintConfigYaml"); yamlVal && yamlVal->isString() && !yamlVal->asString()->empty()) {
    if (!applyPack(*yamlVal->asString())) return makeErrorJson(err);
  }
  if (const auto *crVal = req.find("customRules"); crVal && crVal->isArray()) {
    json::Value wrap = json::Value::object();
    wrap.set("customRules", *crVal);
    std::string perr;
    auto parsed = optimizer::LintOptions::parseConfig(json::dump(wrap), &perr);
    if (!parsed) return makeErrorJson("invalid customRules: " + perr);
    for (auto &r : parsed->customRules) lintOpts.customRules.push_back(std::move(r));
  }
  if (const auto *crSnake = req.find("custom_rules")) {
    auto mergePack = [&](std::string_view packText) -> bool {
      std::string perr;
      auto parsed = optimizer::parseLintRulePack(packText, &perr);
      if (!parsed) {
        err = "invalid custom_rules: " + perr;
        return false;
      }
      for (auto &r : parsed->customRules) lintOpts.customRules.push_back(std::move(r));
      for (const auto &kv : parsed->ruleSeverities) lintOpts.ruleSeverities[kv.first] = kv.second;
      for (const auto &d : parsed->disabledRules) lintOpts.disabledRules.insert(d);
      return true;
    };
    if (crSnake->isString() && !crSnake->asString()->empty()) {
      if (!mergePack(*crSnake->asString())) return makeErrorJson(err);
    } else if (crSnake->isArray()) {
      json::Value wrap = json::Value::object();
      wrap.set("customRules", *crSnake);
      if (!mergePack(json::dump(wrap))) return makeErrorJson(err);
    } else if (crSnake->isObject()) {
      if (!mergePack(json::dump(*crSnake))) return makeErrorJson(err);
    }
  }
  if (const auto *drVal = req.find("disabledRules"); drVal && drVal->isArray()) {
    for (const auto &rv : *drVal->asArray()) {
      if (const auto *s = rv.asString(); s && !s->empty()) lintOpts.disabledRules.insert(*s);
    }
  }

  if (ctx.lang.unreferencedOutputLimit == 0) ctx.lang.unreferencedOutputLimit = 256;
  const auto comp = compiler::compile(
      ctx.dialect, ctx.sql, ctx.lang, ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, "<capi>");
  std::vector<compiler::Diagnostic> allDiags;
  if (comp && req.getBool("includeCompilerDiagnostics", true)) {
    allDiags = comp->diagnostics;
  }
  if (comp && lintOpts.enabled) {
    auto lintDiags = optimizer::lintSql(
        ctx.dialect, comp->source.text(), *comp,
        ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, lintOpts);
    for (auto &d : lintDiags) allDiags.push_back(std::move(d));
  }

  int errorCount = 0, warningCount = 0, infoCount = 0, hintCount = 0;
  json::Value diagArr = json::Value::array();
  for (const auto &d : allDiags) {
    switch (d.severity) {
    case compiler::DiagnosticSeverity::Error: ++errorCount; break;
    case compiler::DiagnosticSeverity::Warning: ++warningCount; break;
    case compiler::DiagnosticSeverity::Info: ++infoCount; break;
    case compiler::DiagnosticSeverity::Hint: ++hintCount; break;
    }
    diagArr.push(serializeDiagnostic(comp->source, d));
  }

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("diagnostics", std::move(diagArr));
  resp.set("errorCount", errorCount);
  resp.set("warningCount", warningCount);
  resp.set("infoCount", infoCount);
  resp.set("hintCount", hintCount);
  resp.set("blocked", errorCount > 0);
  return json::dump(resp);
}

std::string handleValidateRulePack(const json::Value &req) {
  if (!req.isObject()) return makeErrorJson("request JSON must be an object");
  std::string packText;
  for (const char *key : {"rulePack", "content", "lintConfigYaml", "custom_rules", "lintConfig"}) {
    const auto *val = req.find(key);
    if (!val) continue;
    if (val->isString() && !val->asString()->empty()) {
      packText = *val->asString();
      break;
    }
    if (val->isObject()) {
      packText = json::dump(*val);
      break;
    }
    if (val->isArray() && (std::string_view(key) == "custom_rules")) {
      json::Value wrap = json::Value::object();
      wrap.set("customRules", *val);
      packText = json::dump(wrap);
      break;
    }
  }
  if (packText.empty()) {
    if (const auto *crVal = req.find("customRules"); crVal && crVal->isArray()) {
      json::Value wrap = json::Value::object();
      wrap.set("customRules", *crVal);
      packText = json::dump(wrap);
    }
  }
  if (packText.empty()) return makeErrorJson("'rulePack' or 'lintConfig' content is required");

  std::string perr;
  const auto parsed = optimizer::parseLintRulePack(packText, &perr);
  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  if (!parsed) {
    resp.set("valid", false);
    resp.set("error", perr);
    resp.set("ruleCount", 0);
    resp.set("rules", json::Value::array());
    return json::dump(resp);
  }
  json::Value rules = json::Value::array();
  for (const auto &r : parsed->customRules) {
    json::Value ro = json::Value::object();
    ro.set("id", r.id);
    ro.set("code", r.code);
    ro.set("title", r.title);
    ro.set("matchKind", customMatchKindName(r.matchKind));
    ro.set("severity", lintSeverityName(r.severity));
    ro.set("enabled", r.enabled);
    json::Value dialects = json::Value::array();
    for (const auto &d : r.dialects) dialects.push(d);
    ro.set("dialects", std::move(dialects));
    rules.push(std::move(ro));
  }
  resp.set("valid", true);
  resp.set("ruleCount", parsed->customRules.size());
  resp.set("disabledCount", parsed->disabledRules.size());
  resp.set("severityOverrideCount", parsed->ruleSeverities.size());
  resp.set("rules", std::move(rules));
  return json::dump(resp);
}

std::string handleFormat(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  compiler::LayeredFormatConfig layered;
  layered.base = compiler::formatPreset(req.getString("preset", "Readable"));
  std::vector<std::string> styleWarnings;
  if (const auto *styleText = req.find("style"); styleText && styleText->isString() && !styleText->asString()->empty()) {
    const auto parsed = compiler::parseFormatStyleConfig(*styleText->asString(), layered.base, /*strict=*/false);
    layered.base = parsed.style;
    layered.dialectOverrideConfigs = parsed.dialectOverrides;
    styleWarnings = parsed.warnings;
  }
  const std::string scriptPath = req.getString("scriptPath", "");
  layered.discoverProjectFile = !scriptPath.empty();
  auto style = compiler::resolveFormatStyle(ctx.dialect, layered, scriptPath, &styleWarnings);
  if (const auto v = req.getInt("blankLinesBetweenStatements"); v && *v >= 0)
    style.blankLinesBetweenStatements = static_cast<unsigned>(std::clamp<std::int64_t>(*v, 0, 3));
  if (const auto v = req.getInt("routineMaxEmptyLines"); v && *v >= 0)
    style.routineMaxEmptyLines = static_cast<unsigned>(std::clamp<std::int64_t>(*v, 0, 3));
  if (const auto v = req.getInt("indentWidth"); v && *v >= 1)
    style.indentWidth = static_cast<unsigned>(std::clamp<std::int64_t>(*v, 1, 16));
  if (const auto *kc = req.find("keywordCase"); kc && kc->isString()) {
    const std::string k = lowerAscii(*kc->asString());
    if (k == "upper") style.keywordCase = compiler::KeywordCase::Upper;
    else if (k == "lower") style.keywordCase = compiler::KeywordCase::Lower;
    else if (k == "capitalize") style.keywordCase = compiler::KeywordCase::Capitalize;
    else if (k == "preserve") style.keywordCase = compiler::KeywordCase::Preserve;
  }
  if (const auto *cp = req.find("commaPosition"); cp && cp->isString()) {
    const std::string c = lowerAscii(*cp->asString());
    if (c == "leading") style.commaPosition = compiler::CommaPosition::Leading;
    else if (c == "trailing") style.commaPosition = compiler::CommaPosition::Trailing;
  }
  compiler::FormatOptions fOpts;
  fOpts.language = ctx.lang;
  fOpts.bestEffortOnSyntaxError = req.getBool("bestEffortOnSyntaxError", true);
  compiler::FormatResult formatted;
  if (const auto cursorOpt = req.getInt("cursor"); cursorOpt && *cursorOpt >= 0) {
    const std::size_t off = std::min<std::size_t>(static_cast<std::size_t>(*cursorOpt), ctx.sql.size());
    const auto edRes = cst::formatStatementRangePreservingTrivia(
        ctx.dialect, ctx.sql, compiler::SourceRange{off, off}, style, fOpts);
    if (edRes.ok) {
      formatted.sql = edRes.newText;
      formatted.syntaxSupported = true;
    } else {
      formatted = cst::formatSqlPreferred(ctx.dialect, ctx.sql, style, fOpts);
    }
  } else if (const auto *rng = req.find("range"); rng && rng->isObject()) {
    const std::size_t b = std::min<std::size_t>(
        static_cast<std::size_t>(std::max<std::int64_t>(0, rng->getInt("begin").value_or(0))), ctx.sql.size());
    const std::size_t e = std::min<std::size_t>(
        std::max(b, static_cast<std::size_t>(std::max<std::int64_t>(0, rng->getInt("end").value_or(0)))), ctx.sql.size());
    formatted = cst::formatSqlRangePreferred(ctx.dialect, ctx.sql, compiler::SourceRange{b, e}, style, fOpts);
  } else {
    formatted = cst::formatSqlPreferred(ctx.dialect, ctx.sql, style, fOpts);
  }

  compiler::SourceBuffer src(ctx.sql, "<capi>");
  json::Value diags = json::Value::array();
  for (const auto &d : formatted.diagnostics) diags.push(serializeDiagnostic(src, d));

  json::Value resp = json::Value::object();
  resp.set("ok", formatted.ok());
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("sql", formatted.sql);
  resp.set("diagnostics", std::move(diags));
  if (!styleWarnings.empty()) {
    json::Value warns = json::Value::array();
    for (const auto &w : styleWarnings) warns.push(w);
    resp.set("warnings", std::move(warns));
  }
  if (req.getBool("includePresets", false)) {
    json::Value presetsArr = json::Value::array();
    for (const auto &p : compiler::formatPresets()) {
      json::Value po = json::Value::object();
      po.set("id", p.id);
      po.set("displayName", p.displayName);
      po.set("description", p.description);
      presetsArr.push(std::move(po));
    }
    resp.set("presets", std::move(presetsArr));
  }
  return json::dump(resp);
}

std::size_t resolveOffset(const std::string &sql, const json::Value &req) {
  if (const auto off = req.getInt("offset"); off && *off >= 0) {
    return std::min<std::size_t>(static_cast<std::size_t>(*off), sql.size());
  }
  const auto lineOpt = req.getInt("line");
  const auto colOpt = req.getInt("column");
  if (!lineOpt || *lineOpt <= 0) return sql.size();
  std::int64_t curLine = 1;
  std::size_t pos = 0;
  while (pos < sql.size() && curLine < *lineOpt) {
    if (sql[pos] == '\n') ++curLine;
    ++pos;
  }
  const std::size_t col = (colOpt && *colOpt > 0) ? static_cast<std::size_t>(*colOpt - 1) : 0;
  return std::min(pos + col, sql.size());
}

std::string handleComplete(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  const std::size_t cursor = resolveOffset(ctx.sql, req);
  compiler::CompletionOptions opts;
  opts.language = ctx.lang;
  opts.maxItems = static_cast<std::size_t>(std::clamp<std::int64_t>(
      req.getInt("limit").value_or(64), 1, 256));
  opts.enableTrace = req.getBool("trace", false);
  const std::string aliasMode = lowerAscii(req.getString("autoTableAlias", "off"));
  if (aliasMode == "join_only" || aliasMode == "joinonly") {
    opts.autoTableAlias = compiler::AutoTableAliasMode::JoinOnly;
  } else if (aliasMode == "always" || aliasMode == "always_dml_source") {
    opts.autoTableAlias = compiler::AutoTableAliasMode::AlwaysDmlSource;
  }
  const std::string aliasStyle = lowerAscii(req.getString("tableAliasStyle", "initials"));
  if (aliasStyle == "short_prefix" || aliasStyle == "shortprefix") {
    opts.tableAliasStyle = compiler::TableAliasStyle::ShortPrefix;
  }
  opts.tableAliasUseAs = req.getBool("tableAliasUseAs", false);
  opts.tableAliasUppercase = req.getBool("tableAliasUppercase", false);

  const auto res = compiler::completeSql(
      ctx.dialect, ctx.sql, cursor, ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, opts);

  json::Value items = json::Value::array();
  for (const auto &it : res.items) {
    json::Value io = json::Value::object();
    io.set("label", it.label);
    io.set("kind", compiler::completionKindName(it.kind));
    io.set("detail", it.detail);
    io.set("insertText", it.insertText);
    io.set("priority", it.priority);
    if (it.selection > 0) {
      io.set("cursor", static_cast<std::int64_t>(it.cursor));
      io.set("selection", static_cast<std::int64_t>(it.selection));
    }
    items.push(std::move(io));
  }

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("offset", cursor);
  resp.set("parsedScope", res.parsedScope);
  resp.set("items", std::move(items));
  return json::dump(resp);
}

std::string handleConvert(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  const std::string targetStr = req.getString("targetDialect", "postgresql");
  const auto targetProf = compiler::parseDialectProfile(targetStr);
  if (!targetProf) return makeErrorJson("unknown targetDialect: " + targetStr);

  compiler::ConversionOptions opts;
  opts.language = ctx.lang;
  opts.names = ctx.names;
  opts.catalog = ctx.hasCatalog ? &ctx.catalog : nullptr;
  opts.allowDdlTransactionChange = req.getBool("allowDdlTransactionChange", false);
  opts.maxModelBytes = 0;
  const std::string mode = lowerAscii(req.getString("mode", "strict"));
  const bool portableFlag = req.getBool("portable", false);
  if (portableFlag || mode == "portable") opts.mode = compiler::ConversionMode::Portable;
  else if (mode == "best_effort" || mode == "besteffort") {
    opts.mode = compiler::ConversionMode::BestEffortAnnotated;
  } else {
    opts.mode = compiler::ConversionMode::Strict;
  }
  const bool isPortable = (opts.mode == compiler::ConversionMode::Portable);
  opts.enableCanonicalFunctionMatrix = req.getBool("enableCanonicalFunctionMatrix", isPortable);
  if (targetProf->extension != compiler::SqlExtension::None) {
    opts.targetLanguage = ctx.lang;
    opts.targetLanguage->extension = targetProf->extension;
  }

  const auto res = compiler::convertSql(ctx.dialect, targetProf->dialect, ctx.sql, opts);
  compiler::SourceBuffer src(ctx.sql, "<capi>");
  json::Value diags = json::Value::array();
  for (const auto &d : res.diagnostics) diags.push(serializeDiagnostic(src, d));

  json::Value fidelityEntries = json::Value::array();
  json::Value semanticRisks = json::Value::array();
  json::Value manualReviewItems = json::Value::array();
  for (const auto &fe : res.fidelity.entries) {
    const std::string lvl = compiler::fidelityLevelName(fe.level);
    json::Value fo = json::Value::object();
    fo.set("level", lvl);
    fo.set("statement", fe.statement);
    fo.set("category", fe.category);
    fo.set("sourceConstruct", fe.sourceConstruct);
    fo.set("targetConstruct", fe.targetConstruct);
    fo.set("detail", fe.detail);
    fidelityEntries.push(fo);

    if (fe.level == compiler::FidelityLevel::Approximate ||
        fe.level == compiler::FidelityLevel::ManualReviewRequired ||
        fe.level == compiler::FidelityLevel::Unsupported) {
      semanticRisks.push(fo);
    }
    if (fe.level == compiler::FidelityLevel::ManualReviewRequired ||
        fe.level == compiler::FidelityLevel::Unsupported) {
      json::Value mo = json::Value::object();
      mo.set("statement", fe.statement);
      mo.set("category", fe.category);
      mo.set("sourceConstruct", fe.sourceConstruct);
      mo.set("detail", fe.detail);
      manualReviewItems.push(std::move(mo));
    }
  }
  for (const auto &so : res.statementOutcomes) {
    if (so.disposition == compiler::ConversionDisposition::ManualRequired) {
      json::Value mo = json::Value::object();
      mo.set("statement", so.statement);
      mo.set("category", "statement");
      mo.set("sourceConstruct", "statement_" + std::to_string(so.statement));
      mo.set("detail", so.diagnostics.empty() ? "manual review required" : so.diagnostics.front().message);
      manualReviewItems.push(std::move(mo));
    }
  }

  json::Value fidelityObj = json::Value::object();
  fidelityObj.set("overall", compiler::fidelityLevelName(res.fidelity.overall));
  fidelityObj.set("summary", res.fidelity.summary());
  fidelityObj.set("exactCount", res.fidelity.exactCount);
  fidelityObj.set("equivalentCount", res.fidelity.equivalentCount);
  fidelityObj.set("approximateCount", res.fidelity.approximateCount);
  fidelityObj.set("manualReviewCount", res.fidelity.manualReviewCount);
  fidelityObj.set("unsupportedCount", res.fidelity.unsupportedCount);
  fidelityObj.set("entries", std::move(fidelityEntries));

  json::Value objectOrder = json::Value::array();
  if (req.getBool("topological", false) || (isPortable && containsDdlKeyword(ctx.sql))) {
    const auto topo = compiler::planTopologicalSchemaConversion(ctx.dialect, targetProf->dialect, ctx.sql, opts);
    for (const auto &it : topo.items) {
      json::Value oo = json::Value::object();
      oo.set("stage", migrationStageName(it.stage));
      oo.set("objectName", it.objectName);
      oo.set("deferredForeignKey", it.deferredForeignKey);
      objectOrder.push(std::move(oo));
    }
  }

  json::Value notes = json::Value::array();
  for (const auto &n : res.notes) notes.push(n);

  const bool usedIrPipeline = isPortable || opts.enableCanonicalFunctionMatrix || !res.fidelity.entries.empty();

  json::Value resp = json::Value::object();
  resp.set("ok", res.ok());
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("sourceDialect", compiler::dialectName(ctx.dialect));
  resp.set("targetDialect", compiler::dialectName(targetProf->dialect));
  resp.set("sql", res.sql);
  resp.set("portable", isPortable);
  resp.set("fidelityGrade", computeFidelityGrade(res));
  resp.set("fidelity", std::move(fidelityObj));
  resp.set("semanticRisks", std::move(semanticRisks));
  resp.set("manualReviewItems", std::move(manualReviewItems));
  resp.set("usedIrPipeline", usedIrPipeline);
  resp.set("objectOrder", std::move(objectOrder));
  resp.set("equivalentStatements", res.equivalentStatements);
  resp.set("degradedStatements", res.degradedStatements);
  resp.set("manualStatements", res.manualStatements);
  resp.set("targetValidated", res.targetValidated);
  resp.set("notes", std::move(notes));
  resp.set("diagnostics", std::move(diags));
  return json::dump(resp);
}

json::Value serializeBestPlan(const optimizer::PhysicalPlan &plan, const optimizer::CostWeights &weights) {
  json::Value arr = json::Value::array();
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    const auto &n = plan.nodes[i];
    json::Value o = json::Value::object();
    o.set("id", i);
    o.set("operator", optimizer::physicalKindName(n.kind));
    o.set("object", n.object);
    o.set("rows", n.rows);
    o.set("cost", n.total.score(weights));
    o.set("calibrated", n.calibratedByFeedback);
    arr.push(std::move(o));
  }
  return arr;
}

std::string handleOptimize(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  if (ctx.lang.unreferencedOutputLimit == 0) ctx.lang.unreferencedOutputLimit = 256;
  const auto comp = compiler::compile(
      ctx.dialect, ctx.sql, ctx.lang, ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, "<capi>");
  if (!comp || !comp->ok()) {
    json::Value resp = json::Value::object();
    resp.set("ok", false);
    resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
    resp.set("dialect", compiler::dialectName(ctx.dialect));
    json::Value diags = json::Value::array();
    if (comp) {
      for (const auto &d : comp->diagnostics) diags.push(serializeDiagnostic(comp->source, d));
    }
    resp.set("diagnostics", std::move(diags));
    return json::dump(resp);
  }

  optimizer::PlannerOptions pOpts;
  const std::string explainText = req.getString("explainText");
  if (!explainText.empty()) {
    const auto livePlan = optimizer::parseLiveExplain(ctx.dialect, explainText);
    if (livePlan.parsed) {
      pOpts.explainFeedback = optimizer::extractExplainFeedback(livePlan, nullptr);
    }
  }
  const auto res = optimizer::optimize(
      comp->model, ctx.hasStats ? &ctx.stats : nullptr, pOpts);
  const auto planSql = optimizer::generatePlanSql(res, {ctx.dialect, ctx.extension});

  json::Value adviceArr = json::Value::array();
  for (const auto &a : res.advice) {
    json::Value ao = json::Value::object();
    ao.set("title", a.title);
    ao.set("detail", a.detail);
    adviceArr.push(std::move(ao));
  }
  json::Value diags = json::Value::array();
  for (const auto &d : res.diagnostics) diags.push(serializeDiagnostic(comp->source, d));

  json::Value resp = json::Value::object();
  resp.set("ok", res.ok());
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("cost", res.best.root ? res.best.nodes[res.best.root].total.score(res.weights) : 0.0);
  resp.set("calibratedNodes", res.feedbackCalibratedNodes);
  resp.set("planSql", planSql.sql);
  resp.set("bestPlan", serializeBestPlan(res.best, res.weights));
  resp.set("advice", std::move(adviceArr));
  resp.set("diagnostics", std::move(diags));
  return json::dump(resp);
}

std::string handleExplainFeedback(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  const std::string explainText = req.getString("explainText");
  if (explainText.empty()) return makeErrorJson("'explainText' is required");

  const auto livePlan = optimizer::parseLiveExplain(ctx.dialect, explainText);
  json::Value resp = json::Value::object();
  resp.set("ok", livePlan.parsed);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("parsed", livePlan.parsed);
  resp.set("analyzeData", livePlan.analyzeData);
  if (!livePlan.parsed) {
    resp.set("error", "unable to parse EXPLAIN output for dialect");
    return json::dump(resp);
  }

  std::optional<optimizer::OptimizationResult> beforeRes;
  if (!ctx.sql.empty()) {
    if (ctx.lang.unreferencedOutputLimit == 0) ctx.lang.unreferencedOutputLimit = 256;
  const auto comp = compiler::compile(
        ctx.dialect, ctx.sql, ctx.lang, ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, "<capi>");
    if (comp && comp->ok()) {
      beforeRes = optimizer::optimize(comp->model, ctx.hasStats ? &ctx.stats : nullptr, {});
      const auto fb = optimizer::extractExplainFeedback(livePlan, &beforeRes->best);
      optimizer::PlannerOptions afterOpts;
      afterOpts.explainFeedback = fb;
      const auto afterRes = optimizer::optimize(comp->model, ctx.hasStats ? &ctx.stats : nullptr, afterOpts);
      const auto report = optimizer::compareEstimatedAndLivePlan(beforeRes->best, livePlan);

      const double beforeTotalCost = beforeRes->best.root
          ? beforeRes->best.nodes[beforeRes->best.root].total.score(beforeRes->weights)
          : 0.0;
      const double afterTotalCost = afterRes.best.root
          ? afterRes.best.nodes[afterRes.best.root].total.score(afterRes.weights)
          : 0.0;
      resp.set("beforeCost", beforeTotalCost);
      resp.set("afterCost", afterTotalCost);
      resp.set("beforeTotalCost", beforeTotalCost);
      resp.set("afterTotalCost", afterTotalCost);
      resp.set("calibratedNodes", afterRes.feedbackCalibratedNodes);
      resp.set("compatible", report.compatible);
      resp.set("summary", report.summary);
      resp.set("beforePlan", serializeBestPlan(beforeRes->best, beforeRes->weights));
      resp.set("afterPlan", serializeBestPlan(afterRes.best, afterRes.weights));

      json::Value findings = json::Value::array();
      json::Value drifts = json::Value::array();
      json::Value suggestions = json::Value::array();
      std::unordered_set<std::string> seenSuggestions;
      auto pushSuggestion = [&](const std::string &s) {
        if (!s.empty() && seenSuggestions.insert(s).second) suggestions.push(s);
      };
      for (const auto &f : report.findings) {
        json::Value fo = json::Value::object();
        fo.set("object", f.object);
        fo.set("localDetail", f.localDetail);
        fo.set("liveDetail", f.liveDetail);
        fo.set("recommendation", f.recommendation);
        findings.push(std::move(fo));

        json::Value df = json::Value::object();
        df.set("node", f.object);
        df.set("object", f.object);
        df.set("kind", planDiffKindName(f.kind));
        df.set("severity", planDiffSeverityName(f.severity));
        df.set("localDetail", f.localDetail);
        df.set("liveDetail", f.liveDetail);
        df.set("recommendation", f.recommendation);
        drifts.push(std::move(df));
        pushSuggestion(f.recommendation);
      }
      for (const auto &a : afterRes.advice) {
        pushSuggestion(a.detail.empty() ? a.title : (a.title + ": " + a.detail));
      }
      resp.set("findings", std::move(findings));

      json::Value tables = json::Value::array();
      for (const auto &t : fb.tables) {
        json::Value to = json::Value::object();
        to.set("tableName", t.tableName);
        to.set("observedOutputRows", t.observedOutputRows);
        to.set("estimatedRows", t.estimatedRows);
        to.set("selectivityScale", t.selectivityScale);
        to.set("indexUsed", t.indexUsed);
        tables.push(std::move(to));

        if (t.hasActualRows && t.estimatedRows > 0.0 && t.observedOutputRows >= 0.0) {
          const double ratio = std::max(t.observedOutputRows, 1.0) / std::max(t.estimatedRows, 1.0);
          if (ratio >= 2.0 || ratio <= 0.5) {
            json::Value df = json::Value::object();
            df.set("node", t.tableName);
            df.set("object", t.tableName);
            df.set("kind", "cardinality_drift");
            df.set("severity", (ratio >= 10.0 || ratio <= 0.1) ? "critical" : "warning");
            df.set("estimatedRows", t.estimatedRows);
            df.set("actualRows", t.observedOutputRows);
            df.set("ratio", ratio);
            df.set("localDetail", "estimated=" + std::to_string(static_cast<std::int64_t>(t.estimatedRows)));
            df.set("liveDetail", "actual=" + std::to_string(static_cast<std::int64_t>(t.observedOutputRows)));
            df.set("recommendation", "Run ANALYZE on " + t.tableName + " to refresh table statistics");
            drifts.push(std::move(df));
            pushSuggestion("Run ANALYZE on " + t.tableName + " to refresh table statistics");
          }
        }
      }
      resp.set("drifts", std::move(drifts));
      resp.set("suggestions", std::move(suggestions));
      resp.set("calibratedTables", std::move(tables));
      resp.set("hasActualStats", fb.hasActualStats);
      resp.set("joinFeedbackCount", fb.joins.size());
      return json::dump(resp);
    }
  }

  const auto fb = optimizer::extractExplainFeedback(livePlan, nullptr);
  json::Value tables = json::Value::array();
  for (const auto &t : fb.tables) {
    json::Value to = json::Value::object();
    to.set("tableName", t.tableName);
    to.set("observedOutputRows", t.observedOutputRows);
    to.set("estimatedRows", t.estimatedRows);
    to.set("selectivityScale", t.selectivityScale);
    to.set("indexUsed", t.indexUsed);
    tables.push(std::move(to));
  }
  resp.set("calibratedTables", std::move(tables));
  resp.set("beforeTotalCost", 0.0);
  resp.set("afterTotalCost", 0.0);
  resp.set("calibratedNodes", 0);
  resp.set("drifts", json::Value::array());
  resp.set("beforePlan", json::Value::array());
  resp.set("afterPlan", json::Value::array());
  resp.set("suggestions", json::Value::array());
  resp.set("hasActualStats", fb.hasActualStats);
  resp.set("joinFeedbackCount", fb.joins.size());
  return json::dump(resp);
}

json::Value serializeRefactoringPlan(const compiler::RefactoringPlan &plan) {
  json::Value po = json::Value::object();
  po.set("id", plan.id);
  po.set("kind", refactoringKindName(plan.kind));
  po.set("title", plan.title);
  po.set("applicable", plan.applicable);
  po.set("safeToApply", plan.safeToApply);
  json::Value conflicts = json::Value::array();
  for (const auto &c : plan.conflicts) {
    json::Value co = json::Value::object();
    co.set("severity", c.severity == compiler::RefactoringConflictSeverity::Blocking ? "blocking" : "warning");
    co.set("code", c.code);
    co.set("message", c.message);
    co.set("begin", c.range.begin);
    co.set("end", c.range.end);
    co.set("uri", c.uri);
    conflicts.push(std::move(co));
  }
  po.set("conflicts", std::move(conflicts));
  json::Value fileEdits = json::Value::array();
  for (const auto &fe : plan.fileEdits) {
    json::Value fo = json::Value::object();
    fo.set("uri", fe.uri);
    fo.set("previewBefore", fe.previewBefore);
    fo.set("previewAfter", fe.previewAfter);
    json::Value edits = json::Value::array();
    for (const auto &e : fe.edits) {
      json::Value eo = json::Value::object();
      eo.set("begin", e.range.begin);
      eo.set("end", e.range.end);
      eo.set("replacement", e.replacement);
      edits.push(std::move(eo));
    }
    fo.set("edits", std::move(edits));
    fileEdits.push(std::move(fo));
  }
  po.set("fileEdits", std::move(fileEdits));
  json::Value ddls = json::Value::array();
  for (const auto &s : plan.ddlStatements) ddls.push(s);
  po.set("ddlStatements", std::move(ddls));
  return po;
}

std::string handleRefactor(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);
  if (ctx.sql.empty()) return makeErrorJson("'sql' is required");

  compiler::RefactoringRequest rreq;
  rreq.dialect = ctx.dialect;
  rreq.extension = ctx.extension;
  rreq.source = ctx.sql;
  rreq.uri = req.getString("uri", "file:///current.sql");
  rreq.schemaName = req.getString("schemaName", ctx.names.schema);
  rreq.objectName = req.getString("objectName");
  rreq.columnName = req.getString("columnName");
  rreq.newName = req.getString("newName");
  if (const auto *sel = req.find("selection"); sel && sel->isObject()) {
    const auto b = sel->getInt("begin").value_or(0);
    const auto e = sel->getInt("end").value_or(b);
    rreq.selection = {
        static_cast<std::size_t>(std::max<std::int64_t>(0, b)),
        static_cast<std::size_t>(std::max<std::int64_t>(b, e))};
  }

  const std::string action = lowerAscii(req.getString("action", "discover"));
  const std::string kindStr = req.getString("kind");
  json::Value plansArr = json::Value::array();

  if (action == "plan" || (!kindStr.empty() && lowerAscii(kindStr) != "discover")) {
    const auto kindOpt = parseRefactoringKind(kindStr);
    if (!kindOpt) {
      return makeErrorJson("unsupported refactoring kind: " + (kindStr.empty() ? std::string("<empty>") : kindStr));
    }
    rreq.kind = *kindOpt;
    const auto plan = compiler::planRefactoring(
        rreq, ctx.hasCatalog ? &ctx.catalog : nullptr, nullptr, ctx.names);
    plansArr.push(serializeRefactoringPlan(plan));
  } else {
    const auto plans = compiler::discoverRefactorings(
        rreq, ctx.hasCatalog ? &ctx.catalog : nullptr, nullptr, ctx.names);
    for (const auto &p : plans) plansArr.push(serializeRefactoringPlan(p));
  }

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("action", (action == "plan" || (!kindStr.empty() && lowerAscii(kindStr) != "discover")) ? "plan" : "discover");
  resp.set("plans", std::move(plansArr));
  return json::dump(resp);
}

char *runSafe(const char *requestJson, std::string (*fn)(const json::Value &)) {
  try {
    const std::string_view raw = requestJson ? std::string_view(requestJson) : std::string_view("{}");
    std::string perr;
    const auto parsed = json::parse(raw, &perr);
    if (!parsed) return dupJsonString(makeErrorJson("invalid request JSON: " + perr));
    return dupJsonString(fn(*parsed));
  } catch (const std::exception &e) {
    return dupJsonString(makeErrorJson(e.what()));
  } catch (...) {
    return dupJsonString(makeErrorJson("unknown internal exception"));
  }
}

} // namespace

namespace quesail::sql::capi {
bool tryHandleV16CapiOp(std::string_view opLower,
                        const char *requestJson,
                        std::string &responseJsonOut);
} // namespace quesail::sql::capi

extern "C" {

uint32_t quesail_sql_abi_version(void) {
  return QUESAIL_SQL_C_ABI_VERSION;
}

void quesail_sql_free(char *ptr) {
  std::free(ptr);
}

char *quesail_sql_parse_cst(const char *request_json) {
  return runSafe(request_json, handleParseCst);
}

char *quesail_sql_lint(const char *request_json) {
  return runSafe(request_json, handleLint);
}

char *quesail_sql_validate_rule_pack(const char *request_json) {
  return runSafe(request_json, handleValidateRulePack);
}

char *quesail_sql_format(const char *request_json) {
  return runSafe(request_json, handleFormat);
}

char *quesail_sql_complete(const char *request_json) {
  return runSafe(request_json, handleComplete);
}

char *quesail_sql_convert(const char *request_json) {
  return runSafe(request_json, handleConvert);
}

char *quesail_sql_optimize(const char *request_json) {
  return runSafe(request_json, handleOptimize);
}

char *quesail_sql_explain_feedback(const char *request_json) {
  return runSafe(request_json, handleExplainFeedback);
}

char *quesail_sql_refactor(const char *request_json) {
  return runSafe(request_json, handleRefactor);
}

char *quesail_sql_invoke(const char *op, const char *request_json) {
  if (!op || !*op) return dupJsonString(makeErrorJson("operation name is required"));
  const std::string k = lowerAscii(op);
  if (k == "parse_cst" || k == "parse/cst" || k == "parse" || k == "cst") {
    return quesail_sql_parse_cst(request_json);
  }
  if (k == "lint") return quesail_sql_lint(request_json);
  if (k == "validate_rule_pack" || k == "validate-rule-pack" || k == "validate_rules") {
    return quesail_sql_validate_rule_pack(request_json);
  }
  if (k == "format") return quesail_sql_format(request_json);
  if (k == "complete") return quesail_sql_complete(request_json);
  if (k == "convert") return quesail_sql_convert(request_json);
  if (k == "optimize") return quesail_sql_optimize(request_json);
  if (k == "explain_feedback" || k == "explain-feedback" || k == "explain") {
    return quesail_sql_explain_feedback(request_json);
  }
  if (k == "refactor") return quesail_sql_refactor(request_json);
  std::string v16Resp;
  if (quesail::sql::capi::tryHandleV16CapiOp(k, request_json, v16Resp)) {
    return dupJsonString(v16Resp);
  }
  return dupJsonString(makeErrorJson("unknown operation: " + k));
}

int quesail_sql_register_dialect_manifest(const char *manifest_json, char **out_json) {
  if (out_json) *out_json = nullptr;
  auto writeOut = [&](const std::string &payload) {
    if (out_json) *out_json = dupJsonString(payload);
  };
  try {
    if (!manifest_json || !*manifest_json) {
      writeOut(makeErrorJson("manifest_json must be non-empty"));
      return 1;
    }
    std::string registeredId;
    std::string err;
    if (!compiler::registerDialectManifestJson(manifest_json, &registeredId, &err)) {
      writeOut(makeErrorJson(err.empty() ? "failed to register dialect manifest" : err));
      return 3;
    }
    json::Value resp = json::Value::object();
    resp.set("ok", true);
    resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
    resp.set("id", registeredId);
    resp.set("registered", true);
    writeOut(json::dump(resp));
    return 0;
  } catch (const std::exception &e) {
    writeOut(makeErrorJson(e.what()));
    return 4;
  } catch (...) {
    writeOut(makeErrorJson("unknown internal exception"));
    return 4;
  }
}

int quesail_sql_apply_rewrite_pack(const char *source_dialect,
                                   const char *target_dialect,
                                   const char *sql,
                                   const char *rule_pack_json,
                                   char **out_json) {
  if (out_json) *out_json = nullptr;
  auto writeOut = [&](const std::string &payload) {
    if (out_json) *out_json = dupJsonString(payload);
  };
  try {
    if (!source_dialect || !target_dialect || !sql || !rule_pack_json) {
      writeOut(makeErrorJson("source_dialect, target_dialect, sql, and rule_pack_json are required"));
      return 1;
    }
    const auto srcProf = compiler::parseDialectProfile(source_dialect);
    if (!srcProf) {
      writeOut(makeErrorJson(std::string("unknown source_dialect: ") + source_dialect));
      return 2;
    }
    const auto dstProf = compiler::parseDialectProfile(target_dialect);
    if (!dstProf) {
      writeOut(makeErrorJson(std::string("unknown target_dialect: ") + target_dialect));
      return 2;
    }
    optimizer::RewriteRulePack pack;
    std::string err;
    if (!optimizer::parseRewriteRulePackJson(rule_pack_json, pack, &err)) {
      writeOut(makeErrorJson(err.empty() ? "invalid rewrite rule pack JSON" : err));
      return 3;
    }
    const auto res = optimizer::applyRewriteRulePack(
        srcProf->dialect, dstProf->dialect, sql, pack);

    compiler::SourceBuffer src(sql, "<capi>");
    json::Value applied = json::Value::array();
    for (const auto &ae : res.appliedEdits) {
      json::Value eo = json::Value::object();
      eo.set("begin", ae.edit.range.begin);
      eo.set("end", ae.edit.range.end);
      eo.set("replacement", ae.edit.replacement);
      eo.set("ruleId", ae.ruleId);
      eo.set("title", ae.title);
      eo.set("priority", ae.priority);
      eo.set("note", ae.note);
      applied.push(std::move(eo));
    }
    json::Value skipped = json::Value::array();
    for (const auto &sc : res.skippedConflicts) {
      json::Value co = json::Value::object();
      co.set("begin", sc.range.begin);
      co.set("end", sc.range.end);
      co.set("ruleId", sc.ruleId);
      co.set("title", sc.title);
      co.set("conflictingRuleId", sc.conflictingRuleId);
      co.set("reason", sc.reason);
      skipped.push(std::move(co));
    }
    json::Value diags = json::Value::array();
    for (const auto &d : res.diagnostics) diags.push(serializeDiagnostic(src, d));

    json::Value resp = json::Value::object();
    resp.set("ok", res.ok);
    resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
    resp.set("sourceDialect", compiler::dialectName(srcProf->dialect));
    resp.set("targetDialect", compiler::dialectName(dstProf->dialect));
    resp.set("rewrittenSql", res.rewrittenSql);
    resp.set("appliedEdits", std::move(applied));
    resp.set("skippedConflicts", std::move(skipped));
    resp.set("diagnostics", std::move(diags));
    writeOut(json::dump(resp));
    return res.ok ? 0 : 4;
  } catch (const std::exception &e) {
    writeOut(makeErrorJson(e.what()));
    return 4;
  } catch (...) {
    writeOut(makeErrorJson("unknown internal exception"));
    return 4;
  }
}

} // extern "C"
