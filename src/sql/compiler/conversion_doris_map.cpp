// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "conversion_internal.hpp"

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_ext.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace quesail::sql::compiler::detail {
namespace {

std::string upperStr(std::string_view sv) {
  std::string out(sv);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string trimCopy(std::string_view sv) {
  std::size_t a = 0, b = sv.size();
  while (a < b && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
  return std::string(sv.substr(a, b - a));
}

std::string mapDorisTypeToTarget(std::string_view rawType, Dialect target, SqlExtension targetExt) {
  const std::string trimmed = trimCopy(rawType);
  const std::size_t paren = trimmed.find('(');
  const std::string base = upperStr(paren == std::string::npos ? std::string_view(trimmed)
                                                               : std::string_view(trimmed).substr(0, paren));
  const std::string args = paren == std::string::npos ? std::string{} : trimmed.substr(paren);
  if (targetExt == SqlExtension::StarRocks)
    return trimmed;
  if (targetExt == SqlExtension::ClickHouse) {
    if (base == "TINYINT") return "Int8";
    if (base == "SMALLINT") return "Int16";
    if (base == "INT" || base == "INTEGER") return "Int32";
    if (base == "BIGINT") return "Int64";
    if (base == "LARGEINT") return "Int128";
    if (base == "FLOAT") return "Float32";
    if (base == "DOUBLE") return "Float64";
    if (base == "DECIMAL" || base == "DECIMALV2" || base == "DECIMALV3" || base == "NUMERIC")
      return "Decimal" + (args.empty() ? std::string("(18, 2)") : args);
    if (base == "VARCHAR" || base == "CHAR" || base == "STRING" || base == "TEXT") return "String";
    if (base == "DATE" || base == "DATEV2") return "Date32";
    if (base == "DATETIME" || base == "DATETIMEV1" || base == "DATETIMEV2") return "DateTime64(3)";
    if (base == "BOOLEAN" || base == "BOOL") return "Bool";
    if (base == "JSON" || base == "JSONB") return "String";
    return trimmed;
  }
  if (target == Dialect::PostgreSQL) {
    if (base == "TINYINT") return "SMALLINT";
    if (base == "LARGEINT") return "NUMERIC(39, 0)";
    if (base == "FLOAT") return "REAL";
    if (base == "DOUBLE") return "DOUBLE PRECISION";
    if (base == "DECIMALV2" || base == "DECIMALV3") return "DECIMAL" + args;
    if (base == "STRING") return "TEXT";
    if (base == "DATEV2") return "DATE";
    if (base == "DATETIME" || base == "DATETIMEV1" || base == "DATETIMEV2") return "TIMESTAMP" + args;
    if (base == "BOOL") return "BOOLEAN";
    if (base == "JSON" || base == "JSONB") return "JSONB";
    return trimmed;
  }
  if (target == Dialect::MySQL || target == Dialect::MariaDB || target == Dialect::TiDB) {
    if (base == "LARGEINT") return "DECIMAL(39, 0)";
    if (base == "STRING") return "TEXT";
    if (base == "DATEV2") return "DATE";
    if (base == "DATETIMEV1" || base == "DATETIMEV2") return "DATETIME" + args;
    if (base == "DECIMALV2" || base == "DECIMALV3") return "DECIMAL" + args;
    return trimmed;
  }
  if (target == Dialect::SQLServer) {
    if (base == "LARGEINT") return "DECIMAL(38, 0)";
    if (base == "STRING" || base == "TEXT") return "NVARCHAR(MAX)";
    if (base == "VARCHAR") return "NVARCHAR" + args;
    if (base == "BOOLEAN" || base == "BOOL") return "BIT";
    if (base == "DATETIME" || base == "DATETIMEV1" || base == "DATETIMEV2") return "DATETIME2";
    if (base == "DATEV2") return "DATE";
    return trimmed;
  }
  if ((target == Dialect::GoogleSql || targetExt == SqlExtension::BigQuery)) {
    if (base == "TINYINT" || base == "SMALLINT" || base == "INT" || base == "INTEGER" || base == "BIGINT") return "INT64";
    if (base == "FLOAT" || base == "DOUBLE") return "FLOAT64";
    if (base == "LARGEINT" || base == "DECIMALV2" || base == "DECIMALV3") return "NUMERIC";
    if (base == "VARCHAR" || base == "CHAR" || base == "STRING" || base == "TEXT") return "STRING";
    if (base == "DATEV2") return "DATE";
    if (base == "DATETIMEV1" || base == "DATETIMEV2") return "DATETIME";
    if (base == "BOOLEAN" || base == "BOOL") return "BOOL";
    return trimmed;
  }
  return trimmed;
}

std::string formatIdentForTarget(const std::string &name, Dialect target, SqlExtension targetExt) {
  if (targetExt == SqlExtension::StarRocks || target == Dialect::MySQL || target == Dialect::MariaDB ||
      target == Dialect::TiDB || targetExt == SqlExtension::ClickHouse || (target == Dialect::GoogleSql || targetExt == SqlExtension::BigQuery))
    return "`" + name + "`";
  if (target == Dialect::SQLServer) return "[" + name + "]";
  return "\"" + name + "\"";
}

std::string formatDorisTypeSpec(const BasicTypeSpec<std::vector<std::string>> &spec) {
  std::string out;
  for (std::size_t i = 0; i < spec.name.size(); ++i) {
    if (i > 0) out += ".";
    out += spec.name[i];
  }
  if (!spec.arguments.empty()) {
    out += "(";
    for (std::size_t i = 0; i < spec.arguments.size(); ++i) {
      if (i > 0) out += ", ";
      out += spec.arguments[i].value;
    }
    out += ")";
  }
  return out;
}

std::string formatQualifiedTable(const std::vector<std::string> &parts, Dialect target, SqlExtension targetExt) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += ".";
    out += formatIdentForTarget(parts[i], target, targetExt);
  }
  return out;
}

struct TextReplacement {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string replacement;
  FidelityEntry fidelity;
};

std::string applyReplacements(std::string_view src, std::vector<TextReplacement> &reps) {
  std::sort(reps.begin(), reps.end(), [](const TextReplacement &a, const TextReplacement &b) {
    if (a.begin != b.begin) return a.begin < b.begin;
    return a.end > b.end;
  });
  std::string out;
  std::size_t cursor = 0;
  for (const auto &r : reps) {
    if (r.begin < cursor || r.end > src.size() || r.begin > r.end) continue;
    out.append(src.data() + cursor, r.begin - cursor);
    out.append(r.replacement);
    cursor = r.end;
  }
  out.append(src.data() + cursor, src.size() - cursor);
  return out;
}

std::string mapTryCastCall(std::string_view innerExpr,
                           std::string_view rawType,
                           Dialect target,
                           SqlExtension targetExt,
                           FidelityLevel &level,
                           std::string &detail) {
  const std::string mappedType = mapDorisTypeToTarget(rawType, target, targetExt);
  if ((target == Dialect::GoogleSql || targetExt == SqlExtension::BigQuery)) {
    level = FidelityLevel::SemanticallyEquivalent;
    detail = "Mapped Doris TRY_CAST to BigQuery SAFE_CAST.";
    return "SAFE_CAST(" + std::string(innerExpr) + " AS " + mappedType + ")";
  }
  if (targetExt == SqlExtension::ClickHouse) {
    level = FidelityLevel::SemanticallyEquivalent;
    detail = "Mapped Doris TRY_CAST to ClickHouse accurateCastOrNull.";
    return "accurateCastOrNull(" + std::string(innerExpr) + ", '" + mappedType + "')";
  }
  if (target == Dialect::SQLServer || target == Dialect::Snowflake || targetExt == SqlExtension::DuckDb ||
      target == Dialect::Trino || target == Dialect::SparkSql || targetExt == SqlExtension::DatabricksSql) {
    level = FidelityLevel::SemanticallyEquivalent;
    detail = "Preserved TRY_CAST with target-mapped scalar type.";
    return "TRY_CAST(" + std::string(innerExpr) + " AS " + mappedType + ")";
  }
  level = FidelityLevel::Approximate;
  detail = "Target dialect lacks TRY_CAST; downgraded to CAST (invalid inputs may raise an error instead of returning NULL).";
  return "CAST(" + std::string(innerExpr) + " AS " + mappedType + ")";
}

bool tryBuildDorisCreateTable(const ModelStatement &stmt,
                              Dialect target,
                              SqlExtension targetExt,
                              std::string &sqlOut,
                              std::vector<FidelityEntry> &fidelity) {
  if (stmt.kind != StatementKind::Create || !stmt.ddl ||
      stmt.ddl->object != ObjectKind::Table || stmt.ddl->name.empty() ||
      stmt.ddl->definitions.empty()) {
    return false;
  }
  const auto &d = *stmt.ddl;
  if (targetExt == SqlExtension::StarRocks)
    return false; // Let caller keep StarRocks native or handle cleanly below.

  std::string out = "CREATE TABLE " + formatQualifiedTable(d.name, target, targetExt) + " (\n";
  for (std::size_t i = 0; i < d.definitions.size(); ++i) {
    const auto &col = d.definitions[i];
    if (i > 0) out += ",\n";
    const std::string srcType = formatDorisTypeSpec(col.type);
    out += "  " + formatIdentForTarget(col.name, target, targetExt) + " " +
           mapDorisTypeToTarget(srcType, target, targetExt);
    if (col.nullable && !*col.nullable) out += " NOT NULL";
  }

  std::vector<std::string> keyCols;
  OlapKeyKind keyKind = OlapKeyKind::Unspecified;
  if (d.olap) {
    keyKind = d.olap->key;
    keyCols = d.olap->keyColumns;
  }
  const bool emitPgMyPk = (target == Dialect::PostgreSQL || target == Dialect::MySQL ||
                           target == Dialect::MariaDB || target == Dialect::TiDB ||
                           target == Dialect::SQLServer);
  if (emitPgMyPk && keyKind == OlapKeyKind::Unique && !keyCols.empty()) {
    out += ",\n  PRIMARY KEY (";
    for (std::size_t i = 0; i < keyCols.size(); ++i) {
      if (i > 0) out += ", ";
      out += formatIdentForTarget(keyCols[i], target, targetExt);
    }
    out += ")";
  }
  out += "\n)";

  if (targetExt == SqlExtension::ClickHouse) {
    const char *engine = keyKind == OlapKeyKind::Unique ? "ReplacingMergeTree()"
                       : keyKind == OlapKeyKind::Aggregate ? "AggregatingMergeTree()"
                       : "MergeTree()";
    out += "\nENGINE = " + std::string(engine) + "\nORDER BY (";
    if (!keyCols.empty()) {
      for (std::size_t i = 0; i < keyCols.size(); ++i) {
        if (i > 0) out += ", ";
        out += formatIdentForTarget(keyCols[i], target, targetExt);
      }
    } else {
      out += formatIdentForTarget(d.definitions.front().name, target, targetExt);
    }
    out += ")";
    fidelity.push_back({FidelityLevel::Approximate, 1, "olap-ddl", "Doris OLAP CREATE TABLE",
                        std::string("ClickHouse ") + engine,
                        "Mapped Doris storage model to ClickHouse MergeTree family; verify bucketing/partitioning.", stmt.origin});
  } else {
    fidelity.push_back({FidelityLevel::Approximate, 1, "olap-ddl", "Doris OLAP CREATE TABLE",
                        "Relational CREATE TABLE",
                        "Doris-specific DISTRIBUTED BY / PROPERTIES / DUPLICATE|AGGREGATE KEY clauses were omitted; UNIQUE KEY mapped to PRIMARY KEY where applicable.", stmt.origin});
  }

  sqlOut = std::move(out);
  return true;
}

} // namespace

bool dorisCrossDialectMappingActive(const ConversionOptions &options) {
  return options.enableDorisCrossDialectMapping || options.mode == ConversionMode::Portable;
}

std::optional<ConversionResult> tryConvertDorisCrossDialect(
    Dialect source,
    Dialect target,
    std::string_view text,
    const ConversionOptions &options,
    const LanguageOptions &targetLanguage) {
  if (!isDorisGrammar(options.language.extension)) return std::nullopt;
  if (!dorisCrossDialectMappingActive(options)) return std::nullopt;
  if (source == target && options.language.extension == targetLanguage.extension) return std::nullopt;

  LanguageOptions srcOpts = options.language;
  auto compiled = compile(source, std::string(text), srcOpts, options.catalog, options.names);
  if (!compiled || !compiled->diagnostics.empty() || compiled->model.queries.empty())
    return std::nullopt;

  const auto targetExt = targetLanguage.extension;
  std::vector<TextReplacement> reps;
  std::vector<FidelityEntry> fidelity;

  // 1. Single-statement OLAP CREATE TABLE DDL mapping
  if (compiled->model.queries.size() == 1) {
    std::string ddlSql;
    if (tryBuildDorisCreateTable(compiled->model.queries.front(), target, targetExt, ddlSql, fidelity)) {
      ConversionResult res;
      res.source = source;
      res.target = target;
      res.sql = std::move(ddlSql);
      finalizeConversionFidelity(res, std::move(fidelity));
      res.targetValidated = false;
      return res;
    }
  }

  // 2. Expression-level TRY_CAST and collection function mapping
  for (const auto &stmt : compiled->model.queries) {
    for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
      const auto &e = stmt.expressions[ei];
      if (e.origin.end <= e.origin.begin || e.origin.end > text.size()) continue;

      if (e.kind == ExprKind::Convert && e.value == "TRY_CAST" && e.castType && e.operands.size() == 1) {
        const auto &inner = stmt.expressions.at(e.operands.front());
        if (inner.origin.end <= text.size() && inner.origin.end >= inner.origin.begin) {
          const std::string_view innerText = text.substr(inner.origin.begin, inner.origin.end - inner.origin.begin);
          const std::string typeText = formatDorisTypeSpec(*e.castType);
          FidelityLevel lvl = FidelityLevel::Approximate;
          std::string detail;
          std::string mapped = mapTryCastCall(innerText, typeText, target, targetExt, lvl, detail);
          reps.push_back({e.origin.begin, e.origin.end, std::move(mapped),
                          {lvl, 1, "try-cast", "TRY_CAST", (target == Dialect::GoogleSql || targetExt == SqlExtension::BigQuery) ? "SAFE_CAST" : targetExt == SqlExtension::ClickHouse ? "accurateCastOrNull" : "CAST/TRY_CAST", detail, e.origin}});
        }
        continue;
      }

      if (e.kind == ExprKind::Call && !e.name.empty()) {
        const std::string fn = upperStr(e.name.back());
        auto argText = [&](std::size_t idx) -> std::string {
          const auto &arg = stmt.expressions.at(e.operands.at(idx));
          return std::string(text.substr(arg.origin.begin, arg.origin.end - arg.origin.begin));
        };
        if (target == Dialect::PostgreSQL) {
          if (fn == "ARRAY_CONTAINS" && e.operands.size() == 2) {
            reps.push_back({e.origin.begin, e.origin.end,
                            "(" + argText(1) + " = ANY(" + argText(0) + "))",
                            {FidelityLevel::SemanticallyEquivalent, 1, "collection", "ARRAY_CONTAINS", "= ANY(...)",
                             "Mapped Doris ARRAY_CONTAINS(arr, val) to PostgreSQL (val = ANY(arr)).", e.origin}});
          } else if ((fn == "ARRAY_SIZE" || fn == "SIZE") && e.operands.size() == 1) {
            reps.push_back({e.origin.begin, e.origin.end,
                            "COALESCE(CARDINALITY(" + argText(0) + "), 0)",
                            {FidelityLevel::SemanticallyEquivalent, 1, "collection", fn, "CARDINALITY",
                             "Mapped Doris array/map size function to PostgreSQL CARDINALITY.", e.origin}});
          } else if (fn == "ELEMENT_AT" && e.operands.size() == 2) {
            reps.push_back({e.origin.begin, e.origin.end,
                            "(" + argText(0) + ")[" + argText(1) + "]",
                            {FidelityLevel::Approximate, 1, "collection", "ELEMENT_AT", "arr[idx]",
                             "Mapped Doris ELEMENT_AT to PostgreSQL subscript; verify 1-based vs 0-based indexing.", e.origin}});
          }
        } else if (targetExt == SqlExtension::ClickHouse) {
          const char *chFn = fn == "ARRAY_CONTAINS" ? "has"
                           : (fn == "ARRAY_SIZE" || fn == "SIZE") ? "length"
                           : fn == "ELEMENT_AT" ? "arrayElement"
                           : fn == "ARRAY_DISTINCT" ? "arrayDistinct"
                           : fn == "MAP_KEYS" ? "mapKeys"
                           : fn == "MAP_VALUES" ? "mapValues" : nullptr;
          if (chFn && !e.operands.empty()) {
            std::string args;
            for (std::size_t k = 0; k < e.operands.size(); ++k) {
              if (k > 0) args += ", ";
              args += argText(k);
            }
            reps.push_back({e.origin.begin, e.origin.end, std::string(chFn) + "(" + args + ")",
                            {FidelityLevel::SemanticallyEquivalent, 1, "collection", fn, chFn,
                             "Mapped Doris collection function to ClickHouse native equivalent.", e.origin}});
          }
        } else if (targetExt == SqlExtension::StarRocks) {
          if ((fn == "ARRAY_SIZE" || fn == "SIZE") && e.operands.size() == 1) {
            reps.push_back({e.origin.begin, e.origin.end, "ARRAY_LENGTH(" + argText(0) + ")",
                            {FidelityLevel::SemanticallyEquivalent, 1, "collection", fn, "ARRAY_LENGTH",
                             "Mapped Doris array size function to StarRocks ARRAY_LENGTH.", e.origin}});
          }
        } else if (targetExt == SqlExtension::DuckDb) {
          if ((fn == "ARRAY_SIZE" || fn == "SIZE") && e.operands.size() == 1) {
            reps.push_back({e.origin.begin, e.origin.end, "LEN(" + argText(0) + ")",
                            {FidelityLevel::SemanticallyEquivalent, 1, "collection", fn, "LEN",
                             "Mapped Doris array size function to DuckDB LEN.", e.origin}});
          } else if (fn == "ARRAY_CONTAINS" && e.operands.size() == 2) {
            reps.push_back({e.origin.begin, e.origin.end, "LIST_CONTAINS(" + argText(0) + ", " + argText(1) + ")",
                            {FidelityLevel::SemanticallyEquivalent, 1, "collection", fn, "LIST_CONTAINS",
                             "Mapped Doris ARRAY_CONTAINS to DuckDB LIST_CONTAINS.", e.origin}});
          }
        }
      }
    }
  }

  if (reps.empty()) return std::nullopt;
  for (const auto &r : reps) fidelity.push_back(r.fidelity);
  ConversionResult res;
  res.source = source;
  res.target = target;
  res.sql = applyReplacements(text, reps);
  finalizeConversionFidelity(res, std::move(fidelity));
  res.targetValidated = false;
  return res;
}

} // namespace quesail::sql::compiler::detail
