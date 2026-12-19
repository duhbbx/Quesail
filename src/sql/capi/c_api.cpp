#include "quesail/sql/c_api.h"
#include "c_api_json.hpp"

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>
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
  if (const auto *drVal = req.find("disabledRules"); drVal && drVal->isArray()) {
    for (const auto &rv : *drVal->asArray()) {
      if (const auto *s = rv.asString(); s && !s->empty()) lintOpts.disabledRules.insert(*s);
    }
  }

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

std::string handleFormat(const json::Value &req) {
  RequestContext ctx;
  std::string err;
  if (!loadCommonContext(req, ctx, err)) return makeErrorJson(err);

  compiler::FormatStyle style = compiler::formatPreset(req.getString("preset", "Readable"));
  if (const auto *styleText = req.find("style"); styleText && styleText->isString() && !styleText->asString()->empty()) {
    style = compiler::parseFormatStyle(*styleText->asString(), style);
  }
  compiler::FormatOptions fOpts;
  fOpts.language = ctx.lang;
  const auto formatted = cst::formatSqlPreferred(ctx.dialect, ctx.sql, style, fOpts);

  compiler::SourceBuffer src(ctx.sql, "<capi>");
  json::Value diags = json::Value::array();
  for (const auto &d : formatted.diagnostics) diags.push(serializeDiagnostic(src, d));

  json::Value resp = json::Value::object();
  resp.set("ok", formatted.ok());
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("dialect", compiler::dialectName(ctx.dialect));
  resp.set("sql", formatted.sql);
  resp.set("diagnostics", std::move(diags));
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
  if (mode == "portable") opts.mode = compiler::ConversionMode::Portable;
  else if (mode == "best_effort" || mode == "besteffort") {
    opts.mode = compiler::ConversionMode::BestEffortAnnotated;
  } else {
    opts.mode = compiler::ConversionMode::Strict;
  }
  if (targetProf->extension != compiler::SqlExtension::None) {
    opts.targetLanguage = ctx.lang;
    opts.targetLanguage->extension = targetProf->extension;
  }

  const auto res = compiler::convertSql(ctx.dialect, targetProf->dialect, ctx.sql, opts);
  compiler::SourceBuffer src(ctx.sql, "<capi>");
  json::Value diags = json::Value::array();
  for (const auto &d : res.diagnostics) diags.push(serializeDiagnostic(src, d));

  json::Value resp = json::Value::object();
  resp.set("ok", res.ok());
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("sourceDialect", compiler::dialectName(ctx.dialect));
  resp.set("targetDialect", compiler::dialectName(targetProf->dialect));
  resp.set("sql", res.sql);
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
    const auto comp = compiler::compile(
        ctx.dialect, ctx.sql, ctx.lang, ctx.hasCatalog ? &ctx.catalog : nullptr, ctx.names, "<capi>");
    if (comp && comp->ok()) {
      beforeRes = optimizer::optimize(comp->model, ctx.hasStats ? &ctx.stats : nullptr, {});
      const auto fb = optimizer::extractExplainFeedback(livePlan, &beforeRes->best);
      optimizer::PlannerOptions afterOpts;
      afterOpts.explainFeedback = fb;
      const auto afterRes = optimizer::optimize(comp->model, ctx.hasStats ? &ctx.stats : nullptr, afterOpts);
      const auto report = optimizer::compareEstimatedAndLivePlan(beforeRes->best, livePlan);

      resp.set("beforeCost", beforeRes->best.root
                                 ? beforeRes->best.nodes[beforeRes->best.root].total.score(beforeRes->weights)
                                 : 0.0);
      resp.set("afterCost", afterRes.best.root
                                ? afterRes.best.nodes[afterRes.best.root].total.score(afterRes.weights)
                                : 0.0);
      resp.set("calibratedNodes", afterRes.feedbackCalibratedNodes);
      resp.set("compatible", report.compatible);
      resp.set("summary", report.summary);
      json::Value findings = json::Value::array();
      for (const auto &f : report.findings) {
        json::Value fo = json::Value::object();
        fo.set("object", f.object);
        fo.set("localDetail", f.localDetail);
        fo.set("liveDetail", f.liveDetail);
        fo.set("recommendation", f.recommendation);
        findings.push(std::move(fo));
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
      }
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
  resp.set("hasActualStats", fb.hasActualStats);
  resp.set("joinFeedbackCount", fb.joins.size());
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

char *quesail_sql_invoke(const char *op, const char *request_json) {
  if (!op || !*op) return dupJsonString(makeErrorJson("operation name is required"));
  const std::string k = lowerAscii(op);
  if (k == "parse_cst" || k == "parse/cst" || k == "parse" || k == "cst") {
    return quesail_sql_parse_cst(request_json);
  }
  if (k == "lint") return quesail_sql_lint(request_json);
  if (k == "format") return quesail_sql_format(request_json);
  if (k == "complete") return quesail_sql_complete(request_json);
  if (k == "convert") return quesail_sql_convert(request_json);
  if (k == "optimize") return quesail_sql_optimize(request_json);
  if (k == "explain_feedback" || k == "explain-feedback" || k == "explain") {
    return quesail_sql_explain_feedback(request_json);
  }
  return dupJsonString(makeErrorJson("unknown operation: " + k));
}

} // extern "C"
