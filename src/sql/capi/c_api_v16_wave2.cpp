// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "c_api_json.hpp"
#include "quesail/sql/c_api.h"
#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/compiler/procedural_deep_lowering.hpp"
#include "quesail/sql/optimizer/dialect_cost_extractor.hpp"
#include "quesail/sql/optimizer/differential_test_synth.hpp"
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/optimizer/semantic_query_opt.hpp"
#include "quesail/sql/optimizer/workload_index_advisor.hpp"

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

compiler::DialectProfile parseProfileOrDefault(std::string_view raw,
                                               compiler::DialectProfile fallback) {
  if (raw.empty()) return fallback;
  if (const auto prof = compiler::parseDialectProfile(raw)) return *prof;
  if (const auto d = compiler::parseDialect(raw)) {
    return compiler::DialectProfile{*d, compiler::SqlExtension::None};
  }
  return fallback;
}

json::Value makeErr(std::string_view msg) {
  json::Value obj = json::Value::object();
  obj.set("ok", false);
  obj.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  obj.set("error", std::string(msg));
  return obj;
}

std::vector<std::string> readStringArray(const json::Value &obj, std::string_view key) {
  std::vector<std::string> out;
  if (const auto *arrVal = obj.find(key); arrVal && arrVal->isArray()) {
    for (const auto &v : *arrVal->asArray()) {
      if (const auto *s = v.asString(); s && !s->empty()) out.push_back(*s);
    }
  }
  return out;
}

json::Value toStringArray(const std::vector<std::string> &items) {
  json::Value arr = json::Value::array();
  for (const auto &s : items) arr.push(s);
  return arr;
}

struct Wave2Ctx {
  compiler::DialectProfile profile{compiler::Dialect::PostgreSQL, compiler::SqlExtension::None};
  compiler::NameResolutionContext names;
  compiler::MemoryCatalog baseCatalog;
  std::string overlayScript;
};

bool loadWave2Ctx(const json::Value &req, Wave2Ctx &ctx, std::string &errOut) {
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
          td.primaryKey = readStringArray(tv, "primaryKey");
        }
        if (const auto *fksVal = tv.find("foreignKeys"); fksVal && fksVal->isArray()) {
          for (const auto &fv : *fksVal->asArray()) {
            if (!fv.isObject()) continue;
            compiler::ForeignKeyDefinition fk;
            fk.name = fv.getString("name");
            fk.refTable = fv.getString("refTable");
            fk.columns = readStringArray(fv, "columns");
            fk.refColumns = readStringArray(fv, "refColumns");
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

std::string handleWorkloadIndexPlan(const json::Value &req) {
  Wave2Ctx ctx;
  std::string err;
  if (!loadWave2Ctx(req, ctx, err)) return json::dump(makeErr(err));

  compiler::OverlayCatalog overlay(&ctx.baseCatalog, ctx.profile);
  if (!ctx.overlayScript.empty()) (void)overlay.applyScript(ctx.overlayScript);

  std::vector<optimizer::WorkloadQuery> workload;
  if (const auto *qArr = req.find("queries"); qArr && qArr->isArray()) {
    for (const auto &qv : *qArr->asArray()) {
      if (!qv.isObject()) continue;
      optimizer::WorkloadQuery wq;
      wq.sql = qv.getString("sql");
      wq.weight = qv.getDouble("weight", qv.getDouble("frequency", 1.0));
      if (!wq.sql.empty()) workload.push_back(std::move(wq));
    }
  }

  optimizer::WorkloadIndexSolverOptions opts;
  opts.writeAmplificationWeight = req.getDouble("writeAmplificationWeight", 0.15);
  opts.writeQueryFraction = req.getDouble("writeQueryFraction", 0.10);
  if (const auto maxIdx = req.getInt("maxIndexes")) {
    if (*maxIdx > 0) opts.budget.maxIndexes = static_cast<std::size_t>(*maxIdx);
  }
  if (const auto *exArr = req.find("existingIndexes"); exArr && exArr->isArray()) {
    for (const auto &ev : *exArr->asArray()) {
      if (!ev.isObject()) continue;
      optimizer::ExistingIndexSpec spec;
      spec.indexName = ev.getString("indexName");
      spec.tableName = ev.getString("tableName");
      spec.keyColumns = readStringArray(ev, "keyColumns");
      spec.includeColumns = readStringArray(ev, "includeColumns");
      if (!spec.indexName.empty() && !spec.tableName.empty()) {
        opts.existingIndexes.push_back(std::move(spec));
      }
    }
  }

  const auto plan = optimizer::solveWorkloadIndexPlan(ctx.profile, overlay, workload, opts);

  json::Value recs = json::Value::array();
  for (const auto &r : plan.consolidatedRecommendations) {
    json::Value ro = json::Value::object();
    ro.set("tableName", r.tableName);
    ro.set("keyColumns", toStringArray(r.keyColumns));
    ro.set("includeColumns", toStringArray(r.includeColumns));
    ro.set("covering", r.covering);
    ro.set("createIndexSql", r.createIndexDdl);
    ro.set("estimatedBenefit", r.costReduction);
    ro.set("benefitRatio", r.benefitRatio);
    ro.set("rationale", r.rationale);
    recs.push(std::move(ro));
  }
  json::Value redundant = json::Value::array();
  for (const auto &rf : plan.redundantExistingIndexes) {
    json::Value fo = json::Value::object();
    fo.set("indexName", rf.indexName);
    fo.set("tableName", rf.tableName);
    fo.set("coveredByIndex", rf.coveredByIndex);
    fo.set("reason", rf.reason);
    redundant.push(std::move(fo));
  }

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("consolidatedRecommendations", std::move(recs));
  resp.set("redundantExistingIndexes", std::move(redundant));
  resp.set("netWorkloadGain", plan.netWorkloadGain);
  resp.set("estimatedWritePenalty", plan.estimatedWritePenalty);
  resp.set("queriesImproved", plan.queriesImproved);
  resp.set("totalQueries", plan.totalQueries);
  return json::dump(resp);
}

std::string handleSemanticOptimize(const json::Value &req) {
  Wave2Ctx ctx;
  std::string err;
  if (!loadWave2Ctx(req, ctx, err)) return json::dump(makeErr(err));

  compiler::OverlayCatalog overlay(&ctx.baseCatalog, ctx.profile);
  if (!ctx.overlayScript.empty()) (void)overlay.applyScript(ctx.overlayScript);

  optimizer::SemanticOptConfig cfg;
  if (const auto *ccArr = req.find("checkConstraints"); ccArr && ccArr->isArray()) {
    for (const auto &cv : *ccArr->asArray()) {
      if (!cv.isObject()) continue;
      optimizer::TableCheckConstraint cc;
      cc.tableName = cv.getString("tableName");
      cc.columnName = cv.getString("columnName");
      cc.minInclusive = cv.getInt("minInclusive");
      cc.maxInclusive = cv.getInt("maxInclusive");
      cc.allowedStrings = readStringArray(cv, "allowedStrings");
      if (!cc.tableName.empty() && !cc.columnName.empty()) {
        cfg.checkConstraints.push_back(std::move(cc));
      }
    }
  }
  const std::string sql = req.getString("sql");
  const auto rep = optimizer::runSemanticQueryOptimization(ctx.profile, sql, overlay, ctx.names, cfg);

  json::Value transforms = json::Value::array();
  for (const auto &tr : rep.transformations) {
    json::Value to = json::Value::object();
    to.set("kind", optimizer::semanticOptRuleKindName(tr.kind));
    to.set("ruleName", tr.ruleName);
    to.set("explanation", tr.explanation);
    to.set("rewrittenSqlHint", tr.rewrittenSqlHint);
    transforms.push(std::move(to));
  }
  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("planChanged", rep.planChanged);
  resp.set("optimizedSql", rep.optimizedSql);
  resp.set("transformations", std::move(transforms));
  return json::dump(resp);
}

std::string handleMultiDialectExtract(const json::Value &req) {
  Wave2Ctx ctx;
  std::string err;
  if (!loadWave2Ctx(req, ctx, err)) return json::dump(makeErr(err));

  compiler::OverlayCatalog overlay(&ctx.baseCatalog, ctx.profile);
  if (!ctx.overlayScript.empty()) (void)overlay.applyScript(ctx.overlayScript);

  std::vector<compiler::DialectProfile> targets;
  for (const auto &tName : readStringArray(req, "targets")) {
    if (const auto prof = compiler::parseDialectProfile(tName)) {
      targets.push_back(*prof);
    } else if (const auto d = compiler::parseDialect(tName)) {
      targets.push_back(compiler::DialectProfile{*d, compiler::SqlExtension::None});
    }
  }
  if (targets.empty()) {
    targets = {
        {compiler::Dialect::PostgreSQL, compiler::SqlExtension::None},
        {compiler::Dialect::MySQL, compiler::SqlExtension::None},
        {compiler::Dialect::Oracle, compiler::SqlExtension::None},
        {compiler::Dialect::SQLServer, compiler::SqlExtension::None},
    };
  }
  const std::string sql = req.getString("sql");
  const auto rep = optimizer::extractBestSqlAcrossDialects(ctx.profile, sql, targets, &overlay, ctx.names);

  json::Value tArr = json::Value::array();
  for (const auto &e : rep.targets) {
    json::Value eo = json::Value::object();
    eo.set("dialect", compiler::dialectName(e.target.dialect));
    eo.set("bestCost", e.bestCost);
    eo.set("eClassesExplored", e.eClassesExplored);
    eo.set("selectedNodes", e.selectedNodes);
    eo.set("sql", e.sql);
    eo.set("idiomNotes", toStringArray(e.idiomNotes));
    eo.set("usedColoredEGraph", e.usedColoredEGraph);
    tArr.push(std::move(eo));
  }
  json::Value resp = json::Value::object();
  resp.set("ok", rep.ok);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("sharedBaseClasses", rep.sharedBaseClasses);
  resp.set("totalColoredNodes", rep.totalColoredNodes);
  resp.set("targets", std::move(tArr));
  if (!rep.error.empty()) resp.set("error", rep.error);
  return json::dump(resp);
}

std::string handleProceduralDeepLower(const json::Value &req) {
  if (!req.isObject()) return json::dump(makeErr("request JSON must be an object"));
  const auto src = parseProfileOrDefault(
      req.getString("sourceDialect", req.getString("dialect", "oracle")),
      {compiler::Dialect::Oracle, compiler::SqlExtension::None});
  const auto dst = parseProfileOrDefault(
      req.getString("targetDialect", "postgresql"),
      {compiler::Dialect::PostgreSQL, compiler::SqlExtension::None});
  const std::string sql = req.getString("sql");
  const auto res = compiler::lowerProceduralDeepSemantics(src, dst, sql);

  json::Value notes = json::Value::array();
  for (const auto &n : res.notes) {
    json::Value no = json::Value::object();
    no.set("feature", n.feature);
    no.set("code", n.code);
    no.set("summary", n.summary);
    no.set("requiresRuntimeExtension", n.requiresRuntimeExtension);
    notes.push(std::move(no));
  }
  json::Value audits = json::Value::array();
  for (const auto &a : res.audits) {
    json::Value ao = json::Value::object();
    ao.set("code", a.code);
    ao.set("message", a.message);
    ao.set("line", static_cast<std::int64_t>(a.line));
    ao.set("isWarning", a.isWarning);
    audits.push(std::move(ao));
  }
  json::Value resp = json::Value::object();
  resp.set("ok", res.ok);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("loweredSql", res.loweredSql);
  resp.set("handledAutonomousTx", res.handledAutonomousTx);
  resp.set("handledRowtypeOrBulk", res.handledRowtypeOrBulk);
  resp.set("handledPackageState", res.handledPackageState);
  resp.set("mappedErrorCodes", res.mappedErrorCodes);
  resp.set("notes", std::move(notes));
  resp.set("audits", std::move(audits));
  return json::dump(resp);
}

std::string handleDiffTestSynth(const json::Value &req) {
  Wave2Ctx ctx;
  std::string err;
  if (!loadWave2Ctx(req, ctx, err)) return json::dump(makeErr(err));

  compiler::OverlayCatalog overlay(&ctx.baseCatalog, ctx.profile);
  if (!ctx.overlayScript.empty()) (void)overlay.applyScript(ctx.overlayScript);

  const auto src = parseProfileOrDefault(
      req.getString("sourceDialect", req.getString("dialect", "oracle")),
      ctx.profile);
  const auto dst = parseProfileOrDefault(
      req.getString("targetDialect", "postgresql"),
      {compiler::Dialect::PostgreSQL, compiler::SqlExtension::None});
  const std::string srcSql = req.getString("sourceSql", req.getString("sql"));
  const std::string dstSql = req.getString("targetSql", srcSql);

  const auto suite = optimizer::synthesizeDifferentialTestSuite(
      src, dst, srcSql, dstSql, &overlay);

  json::Value hazards = json::Value::array();
  for (const auto &h : suite.hazards) {
    json::Value ho = json::Value::object();
    ho.set("code", h.code);
    ho.set("category", h.category);
    ho.set("description", h.description);
    ho.set("probeValueHint", h.probeValueHint);
    hazards.push(std::move(ho));
  }
  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("sourceSql", suite.sourceSql);
  resp.set("targetSql", suite.targetSql);
  resp.set("seedDdlSource", toStringArray(suite.seedDdlSource));
  resp.set("seedDdlTarget", toStringArray(suite.seedDdlTarget));
  resp.set("seedInserts", toStringArray(suite.seedInserts));
  resp.set("hazards", std::move(hazards));
  resp.set("verificationChecklist", suite.verificationChecklist);
  return json::dump(resp);
}

std::string handleProveMigrationSafety(const json::Value &req) {
  Wave2Ctx ctx;
  std::string err;
  if (!loadWave2Ctx(req, ctx, err)) return json::dump(makeErr(err));

  compiler::OverlayCatalog overlay(&ctx.baseCatalog, ctx.profile);
  if (!ctx.overlayScript.empty()) (void)overlay.applyScript(ctx.overlayScript);

  optimizer::MigrationSafetyOptions opts;
  opts.requireOnlineDdl = req.getBool("requireOnlineDdl", true);
  if (const std::string verStr = req.getString("engineVersion"); !verStr.empty()) {
    if (const auto ver = compiler::parseEngineVersion(verStr)) {
      opts.engineVersion = *ver;
    }
  }
  if (const auto *viewsArr = req.find("existingViews"); viewsArr && viewsArr->isArray()) {
    for (const auto &vv : *viewsArr->asArray()) {
      if (!vv.isObject()) continue;
      optimizer::MigrationViewDependency dep;
      dep.viewName = vv.getString("viewName");
      dep.definitionSql = vv.getString("definitionSql");
      if (!dep.viewName.empty() && !dep.definitionSql.empty()) {
        opts.existingViews.push_back(std::move(dep));
      }
    }
  }

  const std::string sql = req.getString("sql");
  const auto rep = optimizer::proveMigrationSafety(ctx.profile, sql, &overlay, opts);

  json::Value hazards = json::Value::array();
  for (const auto &h : rep.hazards) {
    json::Value ho = json::Value::object();
    ho.set("code", h.code);
    const char *sev = (h.severity == optimizer::MigrationHazardSeverity::Blocking)
                          ? "blocking"
                          : (h.severity == optimizer::MigrationHazardSeverity::Warning)
                                ? "warning"
                                : "info";
    ho.set("severity", sev);
    ho.set("statementIndex", static_cast<std::int64_t>(h.statementIndex));
    ho.set("objectName", h.objectName);
    ho.set("message", h.message);
    ho.set("remediationHint", h.remediationHint);
    hazards.push(std::move(ho));
  }

  json::Value resp = json::Value::object();
  resp.set("ok", true);
  resp.set("abiVersion", static_cast<std::int64_t>(QUESAIL_SQL_C_ABI_VERSION));
  resp.set("zeroDowntimeSafe", rep.zeroDowntimeSafe);
  resp.set("reversible", rep.reversible);
  resp.set("roundTripEquivalent", rep.roundTripEquivalent);
  resp.set("statementsAnalyzed", static_cast<std::int64_t>(rep.statementsAnalyzed));
  resp.set("hazards", std::move(hazards));
  resp.set("downMigrationStatements", toStringArray(rep.downMigrationStatements));
  resp.set("irreversibleReasons", toStringArray(rep.irreversibleReasons));
  resp.set("roundTripDiffs", toStringArray(rep.roundTripDiffs));
  return json::dump(resp);
}

} // namespace

bool tryHandleV16Wave2CapiOp(std::string_view opLower,
                             const char *requestJson,
                             std::string &responseJsonOut) {
  std::string (*handler)(const json::Value &) = nullptr;
  if (opLower == "workload_index_plan" || opLower == "workload-index-plan") {
    handler = handleWorkloadIndexPlan;
  } else if (opLower == "semantic_optimize" || opLower == "semantic-optimize") {
    handler = handleSemanticOptimize;
  } else if (opLower == "multi_dialect_extract" || opLower == "multi-dialect-extract") {
    handler = handleMultiDialectExtract;
  } else if (opLower == "procedural_deep_lower" || opLower == "procedural-deep-lower") {
    handler = handleProceduralDeepLower;
  } else if (opLower == "diff_test_synth" || opLower == "diff-test-synth") {
    handler = handleDiffTestSynth;
  } else if (opLower == "prove_migration_safety" || opLower == "prove-migration-safety") {
    handler = handleProveMigrationSafety;
  } else {
    return false;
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
