// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "c_api_json.hpp"
#include "quesail/sql/c_api.h"
#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/sql/compiler/ide_v16_intellisense.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/optimizer/sql_pattern_dsl.hpp"
#include <cctype>
#include <cstdint>
#include <exception>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::capi {
namespace {

std::string lowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

compiler::ValueType parseVt(std::string_view raw) {
  const std::string t = lowerAscii(raw);
  if (t.find("int") != std::string::npos || t.find("serial") != std::string::npos) {
    return compiler::ValueType::Integer;
  }
  if (t.find("dec") != std::string::npos || t.find("num") != std::string::npos ||
      t.find("float") != std::string::npos || t.find("double") != std::string::npos) {
    return compiler::ValueType::Decimal;
  }
  if (t.find("bool") != std::string::npos) return compiler::ValueType::Boolean;
  if (t.find("char") != std::string::npos || t.find("text") != std::string::npos ||
      t.find("string") != std::string::npos || t.find("json") != std::string::npos ||
      t.find("date") != std::string::npos || t.find("time") != std::string::npos) {
    return compiler::ValueType::String;
  }
  if (t.find("blob") != std::string::npos || t.find("byte") != std::string::npos) {
    return compiler::ValueType::Binary;
  }
  return compiler::ValueType::Unknown;
}

const char *sevStr(compiler::DiagnosticSeverity s) {
  switch (s) {
  case compiler::DiagnosticSeverity::Error: return "error";
  case compiler::DiagnosticSeverity::Warning: return "warning";
  case compiler::DiagnosticSeverity::Info: return "info";
  case compiler::DiagnosticSeverity::Hint: return "hint";
  }
  return "warning";
}

const char *aiKindStr(compiler::AiHallucinationKind k) {
  switch (k) {
  case compiler::AiHallucinationKind::UnknownTable: return "unknown_table";
  case compiler::AiHallucinationKind::UnknownColumn: return "unknown_column";
  case compiler::AiHallucinationKind::SyntaxError: return "syntax_error";
  case compiler::AiHallucinationKind::DialectMismatch: return "dialect_mismatch";
  }
  return "unknown_column";
}

struct V16ReqCtx {
  compiler::DialectProfile profile{compiler::Dialect::PostgreSQL, compiler::SqlExtension::None};
  compiler::NameResolutionContext names;
  compiler::MemoryCatalog baseCatalog;
  std::string overlayScript;
};

bool loadV16Ctx(const json::Value &req, V16ReqCtx &ctx, std::string &errOut) {
  if (!req.isObject()) {
    errOut = "request JSON must be an object";
    return false;
  }
  const std::string dStr = req.getString("dialect", req.getString("sourceDialect", "postgresql"));
  if (const auto prof = compiler::parseDialectProfile(dStr)) {
    ctx.profile = *prof;
  } else if (const auto d = compiler::parseDialect(dStr)) {
    ctx.profile = compiler::DialectProfile{*d, compiler::SqlExtension::None};
  } else {
    errOut = "unknown dialect: " + dStr;
    return false;
  }
  ctx.names.dialect = ctx.profile.dialect;
  ctx.names.database = req.getString("defaultDatabase", req.getString("database"));
  ctx.names.schema = req.getString("defaultSchema", req.getString("schema"));
  ctx.overlayScript = req.getString("overlayScript");

  if (const auto *catVal = req.find("catalog"); catVal && catVal->isObject()) {
    if (const auto *tablesVal = catVal->find("tables"); tablesVal && tablesVal->isArray()) {
      for (const auto &tv : *tablesVal->asArray()) {
        if (!tv.isObject()) continue;
        compiler::TableDefinition td;
        td.database = tv.getString("database", ctx.names.database);
        td.schema = tv.getString("schema", ctx.names.schema);
        td.name = tv.getString("name");
        if (td.name.empty()) continue;

        if (const auto *colsVal = tv.find("columns"); colsVal && colsVal->isArray()) {
          for (const auto &cv : *colsVal->asArray()) {
            if (!cv.isObject()) continue;
            compiler::ColumnDefinition cd;
            cd.name = cv.getString("name");
            if (cd.name.empty()) continue;
            cd.type = parseVt(cv.getString("type"));
            const bool nullable = cv.getBool("nullable", true);
            cd.nonNullKnown = !nullable;
            auto st = std::make_shared<compiler::SqlType>();
            st->nullability = nullable ? compiler::Nullability::Nullable : compiler::Nullability::NotNull;
            switch (cd.type) {
            case compiler::ValueType::Integer: st->family = compiler::TypeFamily::Integer; st->bits = 64; break;
            case compiler::ValueType::Decimal: st->family = compiler::TypeFamily::Decimal; break;
            case compiler::ValueType::Boolean: st->family = compiler::TypeFamily::Boolean; break;
            case compiler::ValueType::String: st->family = compiler::TypeFamily::VarCharacter; break;
            case compiler::ValueType::Binary: st->family = compiler::TypeFamily::Binary; break;
            default: st->family = compiler::TypeFamily::Unknown; break;
            }
            cd.sqlType = std::move(st);
            td.columns.push_back(std::move(cd));
          }
        }
        if (const auto *pkVal = tv.find("primaryKey"); pkVal && pkVal->isArray()) {
          td.primaryKeyKnown = true;
          for (const auto &kv : *pkVal->asArray()) {
            if (const auto *s = kv.asString(); s && !s->empty()) td.primaryKey.push_back(*s);
          }
        }
        if (const auto *fksVal = tv.find("foreignKeys"); fksVal && fksVal->isArray()) {
          for (const auto &fv : *fksVal->asArray()) {
            if (!fv.isObject()) continue;
            compiler::ForeignKeyDefinition fk;
            fk.name = fv.getString("name");
            fk.refTable = fv.getString("refTable");
            if (const auto *fc = fv.find("columns"); fc && fc->isArray()) {
              for (const auto &s : *fc->asArray()) {
                if (const auto *str = s.asString()) fk.columns.push_back(*str);
              }
            }
            if (const auto *rc = fv.find("refColumns"); rc && rc->isArray()) {
              for (const auto &s : *rc->asArray()) {
                if (const auto *str = s.asString()) fk.refColumns.push_back(*str);
              }
            }
            if (!fk.columns.empty() && !fk.refTable.empty() && !fk.refColumns.empty()) {
              td.foreignKeys.push_back(std::move(fk));
            }
          }
        }
        ctx.baseCatalog.tables.push_back(std::move(td));
      }
    }
  }
  return true;
}

json::Value makeErr(std::string_view msg) {
  json::Value obj = json::Value::object();
  obj.set("ok", false);
  obj.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  obj.set("error", std::string(msg));
  return obj;
}

std::string handleValidateAiSql(const json::Value &req) {
  V16ReqCtx ctx;
  std::string err;
  if (!loadV16Ctx(req, ctx, err)) return json::dump(makeErr(err));
  const std::string sql = req.getString("sql");
  compiler::OverlayCatalog overlay(&ctx.baseCatalog, ctx.profile);
  if (!ctx.overlayScript.empty()) (void)overlay.applyScript(ctx.overlayScript);
  const auto rep = compiler::validateAiSqlCandidate(ctx.profile, sql, overlay, ctx.names);

  json::Value issues = json::Value::array();
  for (const auto &iss : rep.issues) {
    json::Value o = json::Value::object();
    o.set("kind", aiKindStr(iss.kind));
    o.set("identifier", iss.identifier);
    o.set("suggestedReplacement", iss.suggestedReplacement);
    o.set("message", iss.message);
    o.set("begin", iss.range.begin);
    o.set("end", iss.range.end);
    issues.push(std::move(o));
  }
  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("valid", rep.valid);
  resp.set("autoRepaired", rep.autoRepaired);
  resp.set("originalSql", rep.originalSql);
  resp.set("repairedSql", rep.repairedSql);
  resp.set("issues", std::move(issues));
  return json::dump(resp);
}

std::string handleCheckEquivalence(const json::Value &req) {
  V16ReqCtx ctx;
  std::string err;
  if (!loadV16Ctx(req, ctx, err)) return json::dump(makeErr(err));
  const std::string lhsSql = req.getString("lhsSql");
  const std::string rhsSql = req.getString("rhsSql");
  const auto rep = optimizer::checkEquivalenceWithCounterexample(
      ctx.profile, lhsSql, rhsSql, ctx.baseCatalog, ctx.names);

  json::Value ce = json::Value::object();
  ce.set("found", rep.counterexample.found);
  ce.set("category", rep.counterexample.divergenceCategory);
  ce.set("explanation", rep.counterexample.explanation);
  json::Value tables = json::Value::array();
  for (const auto &tbl : rep.counterexample.inputTables) {
    json::Value to = json::Value::object();
    to.set("tableName", tbl.tableName);
    json::Value cols = json::Value::array();
    for (const auto &c : tbl.columns) cols.push(c);
    to.set("columns", std::move(cols));
    json::Value rows = json::Value::array();
    for (const auto &r : tbl.rows) {
      json::Value ra = json::Value::array();
      for (const auto &cell : r) ra.push(cell.isNull ? json::Value(nullptr) : json::Value(cell.value));
      rows.push(std::move(ra));
    }
    to.set("rows", std::move(rows));
    tables.push(std::move(to));
  }
  ce.set("inputTables", std::move(tables));
  json::Value lhsOut = json::Value::array();
  for (const auto &r : rep.counterexample.lhsOutputRows) lhsOut.push(r);
  ce.set("lhsOutputRows", std::move(lhsOut));
  json::Value rhsOut = json::Value::array();
  for (const auto &r : rep.counterexample.rhsOutputRows) rhsOut.push(r);
  ce.set("rhsOutputRows", std::move(rhsOut));

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("status", optimizer::uSemiringStatusName(rep.verdict.status));
  resp.set("proofSummary", rep.verdict.proofSummary);
  resp.set("divergenceReason", rep.verdict.divergenceReason);
  resp.set("counterexample", std::move(ce));
  return json::dump(resp);
}

std::string handleDeepLint(const json::Value &req) {
  V16ReqCtx ctx;
  std::string err;
  if (!loadV16Ctx(req, ctx, err)) return json::dump(makeErr(err));
  const std::string sql = req.getString("sql");
  const std::string patternDsl = req.getString("patternDsl");

  optimizer::DeepLintOptions opts;
  if (const auto *v = req.find("engineVersion"); v && v->isObject()) {
    opts.engineVersion.major = static_cast<int>(v->getInt("major").value_or(8));
    opts.engineVersion.minor = static_cast<int>(v->getInt("minor").value_or(0));
    opts.engineVersion.patch = static_cast<int>(v->getInt("patch").value_or(36));
  }

  auto diags = optimizer::runDeepSemanticLint(
      ctx.profile, sql, ctx.baseCatalog.tables.empty() ? nullptr : &ctx.baseCatalog, ctx.names, opts);
  if (!patternDsl.empty()) {
    std::string perr;
    const auto rules = optimizer::parseSqlPatternRulePack(patternDsl, &perr);
    if (!rules.empty()) {
      auto pDiags = optimizer::lintWithPatternRules(ctx.profile, sql, rules);
      for (auto &d : pDiags) diags.push_back(std::move(d));
    }
  }

  json::Value arr = json::Value::array();
  for (const auto &d : diags) {
    json::Value o = json::Value::object();
    o.set("ruleId", d.ruleId);
    o.set("severity", sevStr(d.severity));
    o.set("message", d.message);
    o.set("begin", d.range.begin);
    o.set("end", d.range.end);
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
    o.set("quickFixes", std::move(fixes));
    arr.push(std::move(o));
  }

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("diagnostics", std::move(arr));
  return json::dump(resp);
}

std::string handleInferFormatStyle(const json::Value &req) {
  V16ReqCtx ctx;
  std::string err;
  if (!loadV16Ctx(req, ctx, err)) return json::dump(makeErr(err));
  std::vector<std::string> owned;
  std::vector<std::string_view> views;
  if (const auto *sArr = req.find("samples"); sArr && sArr->isArray()) {
    for (const auto &item : *sArr->asArray()) {
      if (const auto *s = item.asString()) owned.push_back(*s);
    }
  }
  views.reserve(owned.size());
  for (const auto &s : owned) views.push_back(s);
  const auto rep = compiler::inferFormatStyleFromCorpus(ctx.profile, views);

  json::Value stats = json::Value::object();
  stats.set("samplesAnalyzed", rep.stats.samplesAnalyzed);
  stats.set("upperKeywords", rep.stats.upperKeywords);
  stats.set("lowerKeywords", rep.stats.lowerKeywords);
  stats.set("leadingCommas", rep.stats.leadingCommas);
  stats.set("trailingCommas", rep.stats.trailingCommas);
  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("confidence", rep.confidence);
  resp.set("styleJson", rep.jsonConfig);
  resp.set("stats", std::move(stats));
  return json::dump(resp);
}

std::string handleFkJoinSuggestions(const json::Value &req) {
  V16ReqCtx ctx;
  std::string err;
  if (!loadV16Ctx(req, ctx, err)) return json::dump(makeErr(err));
  const std::string sql = req.getString("sql");
  const std::size_t maxHops = static_cast<std::size_t>(req.getInt("maxHops").value_or(3));
  const auto sugs = compiler::suggestFkGraphJoins(ctx.profile, sql, ctx.baseCatalog, ctx.names, maxHops);

  json::Value arr = json::Value::array();
  for (const auto &s : sugs) {
    json::Value o = json::Value::object();
    o.set("targetTable", s.targetTable);
    o.set("hopCount", s.hopCount);
    o.set("joinClauseSql", s.joinClauseSql);
    o.set("score", s.score);
    arr.push(std::move(o));
  }
  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("suggestions", std::move(arr));
  return json::dump(resp);
}

std::string handleDirtyFormat(const json::Value &req) {
  V16ReqCtx ctx;
  std::string err;
  if (!loadV16Ctx(req, ctx, err)) return json::dump(makeErr(err));
  const std::string sql = req.getString("sql");
  std::vector<compiler::SourceRange> dirty;
  if (const auto *rArr = req.find("dirtyRanges"); rArr && rArr->isArray()) {
    for (const auto &item : *rArr->asArray()) {
      if (!item.isObject()) continue;
      const std::size_t b = static_cast<std::size_t>(item.getInt("begin").value_or(0));
      const std::size_t e = static_cast<std::size_t>(item.getInt("end").value_or(static_cast<std::int64_t>(b)));
      dirty.push_back(compiler::SourceRange{b, e});
    }
  }
  const auto rep = compiler::formatDirtyStatementsOnly(ctx.profile.dialect, sql, dirty);

  json::Value idxs = json::Value::array();
  for (std::size_t i : rep.dirtyStatementIndices) idxs.push(i);
  json::Value resp = json::Value::object();
  resp.set("ok", rep.ok);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("sql", rep.sql);
  resp.set("formattedStatementCount", rep.formattedStatementCount);
  resp.set("untouchedStatementCount", rep.untouchedStatementCount);
  resp.set("dirtyStatementIndices", std::move(idxs));
  return json::dump(resp);
}

} // namespace

bool tryHandleV16Wave2CapiOp(std::string_view opLower,
                             const char *requestJson,
                             std::string &responseJsonOut);

bool tryHandleV16CapiOp(std::string_view opLower,
                        const char *requestJson,
                        std::string &responseJsonOut) {
  std::string (*handler)(const json::Value &) = nullptr;
  if (opLower == "validate_ai_sql" || opLower == "validate-ai-sql") {
    handler = handleValidateAiSql;
  } else if (opLower == "check_equivalence" || opLower == "check-equivalence") {
    handler = handleCheckEquivalence;
  } else if (opLower == "deep_lint" || opLower == "deep-lint") {
    handler = handleDeepLint;
  } else if (opLower == "infer_format_style" || opLower == "infer-format-style") {
    handler = handleInferFormatStyle;
  } else if (opLower == "fk_join_suggestions" || opLower == "fk-join-suggestions") {
    handler = handleFkJoinSuggestions;
  } else if (opLower == "dirty_format" || opLower == "dirty-format") {
    handler = handleDirtyFormat;
  } else {
    return tryHandleV16Wave2CapiOp(opLower, requestJson, responseJsonOut);
  }

  try {
    const std::string_view raw = requestJson ? std::string_view(requestJson) : std::string_view("{}");
    std::string perr;
    const auto parsed = json::parse(raw, &perr);
    if (!parsed) {
      responseJsonOut = json::dump(makeErr("invalid request JSON: " + perr));
    } else {
      responseJsonOut = handler(*parsed);
    }
  } catch (const std::exception &e) {
    responseJsonOut = json::dump(makeErr(e.what()));
  } catch (...) {
    responseJsonOut = json::dump(makeErr("unknown internal exception"));
  }
  return true;
}

} // namespace quesail::sql::capi
