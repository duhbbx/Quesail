// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/compiler/semistructured_fd_analysis.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

struct Tok {
  compiler::lexer_bridge::BridgeTokenKind kind = compiler::lexer_bridge::BridgeTokenKind::Symbol;
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string raw;
  std::string unquoted;
  std::string upper;
  std::string lower;
};

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string unquoteIdent(std::string_view s) {
  if (s.size() >= 2 &&
      ((s.front() == '"' && s.back() == '"') ||
       (s.front() == '`' && s.back() == '`') ||
       (s.front() == '[' && s.back() == ']'))) {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::string unquoteSingle(std::string_view s) {
  if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
    return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::vector<Tok> lexTokens(std::string_view sql, compiler::DialectProfile profile) {
  const auto res = compiler::lexer_bridge::lexForClient(sql, profile);
  std::vector<Tok> out;
  out.reserve(res.tokens.size());
  for (const auto &t : res.tokens) {
    if (t.kind == compiler::lexer_bridge::BridgeTokenKind::Comment) continue;
    Tok v;
    v.kind = t.kind;
    v.begin = t.begin;
    v.end = t.end;
    v.raw = std::string(sql.substr(t.begin, t.end - t.begin));
    if (t.kind == compiler::lexer_bridge::BridgeTokenKind::Identifier) {
      v.unquoted = unquoteIdent(v.raw);
    } else if (t.kind == compiler::lexer_bridge::BridgeTokenKind::String) {
      v.unquoted = unquoteSingle(v.raw);
    } else {
      v.unquoted = v.raw;
    }
    v.upper = compiler::lexer_bridge::toAsciiUpper(v.unquoted);
    v.lower = toLowerAscii(v.unquoted);
    out.push_back(std::move(v));
  }
  return out;
}

bool isIdent(const Tok &t) {
  return t.kind == compiler::lexer_bridge::BridgeTokenKind::Word ||
         t.kind == compiler::lexer_bridge::BridgeTokenKind::Identifier;
}

bool isAllDigits(std::string_view s) {
  if (s.empty()) return false;
  for (unsigned char c : s) {
    if (std::isdigit(c) == 0) return false;
  }
  return true;
}

std::string nextIsoDate(std::string_view yyyyMmDd) {
  int y = 0, m = 0, d = 0;
  if (yyyyMmDd.size() != 10 || std::sscanf(std::string(yyyyMmDd).c_str(), "%4d-%2d-%2d", &y, &m, &d) != 3) {
    return std::string(yyyyMmDd);
  }
  static const int kDays[13] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
  int maxD = (m == 2 && leap) ? 29 : (m >= 1 && m <= 12 ? kDays[m] : 31);
  ++d;
  if (d > maxD) {
    d = 1;
    ++m;
    if (m > 12) {
      m = 1;
      ++y;
    }
  }
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
  return std::string(buf);
}

std::vector<std::string> extractReferencedTables(const std::vector<Tok> &toks) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].upper == "FROM" || toks[i].upper == "JOIN") {
      std::size_t k = i + 1;
      if (toks[k].raw == "(") continue;
      if (isIdent(toks[k])) {
        std::string name = toks[k].unquoted;
        while (k + 2 < toks.size() && toks[k + 1].raw == "." && isIdent(toks[k + 2])) {
          name = toks[k + 2].unquoted;
          k += 2;
        }
        out.push_back(std::move(name));
      }
    }
  }
  return out;
}

bool containsWord(const std::vector<Tok> &toks, std::string_view upperWord) {
  for (const auto &t : toks) {
    if (t.upper == upperWord) return true;
  }
  return false;
}

bool mysqlSupportsInstantAdd(const TargetEngineVersion &v) {
  if (v.major > 8) return true;
  if (v.major < 8) return false;
  if (v.minor > 0) return true;
  return v.patch >= 12;
}

} // namespace

std::vector<compiler::Diagnostic> runDeepSemanticLint(
    compiler::DialectProfile profile,
    std::string_view sql,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &ctx,
    const DeepLintOptions &options) {
  std::vector<compiler::Diagnostic> diags;
  const auto toks = lexTokens(sql, profile);

  // Build column type map from catalog for implicit cast check.
  std::map<std::string, compiler::ValueType> colTypes;
  if (catalog) {
    for (const auto &tname : extractReferencedTables(toks)) {
      if (auto tbl = catalog->findTable(ctx, {tname})) {
        for (const auto &c : tbl->columns) {
          colTypes[toLowerAscii(c.name)] = c.type;
        }
      }
    }
  }

  // 1. V16_LINT_IMPLICIT_CAST_INDEX_KILL
  if (options.checkImplicitCastIndexKill && catalog && !colTypes.empty()) {
    for (std::size_t i = 0; i + 2 < toks.size(); ++i) {
      if (!isIdent(toks[i])) continue;
      const std::string &op = toks[i + 1].raw;
      if (op != "=" && op != "!=" && op != "<>" && op != "<" && op != ">" && op != "<=" && op != ">=") {
        continue;
      }
      auto it = colTypes.find(toks[i].lower);
      if (it == colTypes.end()) continue;
      const auto vt = it->second;
      const Tok &rhs = toks[i + 2];
      if (vt == compiler::ValueType::String &&
          rhs.kind == compiler::lexer_bridge::BridgeTokenKind::Number) {
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_IMPLICIT_CAST_INDEX_KILL";
        d.range = compiler::SourceRange{toks[i].begin, rhs.end};
        d.message = "Comparing string column '" + toks[i].unquoted +
                    "' with numeric literal '" + rhs.raw +
                    "' triggers implicit cast and may disable B-Tree index lookup.";
        compiler::QuickFix fix;
        fix.id = "quote-numeric-literal";
        fix.title = "Quote literal as string '" + rhs.raw + "'";
        fix.isPreferred = true;
        fix.edits.push_back(compiler::TextEdit{compiler::SourceRange{rhs.begin, rhs.end},
                                               "'" + rhs.raw + "'"});
        d.quickFixes.push_back(std::move(fix));
        diags.push_back(std::move(d));
      } else if ((vt == compiler::ValueType::Integer || vt == compiler::ValueType::Decimal) &&
                 rhs.kind == compiler::lexer_bridge::BridgeTokenKind::String &&
                 isAllDigits(rhs.unquoted)) {
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_IMPLICIT_CAST_INDEX_KILL";
        d.range = compiler::SourceRange{toks[i].begin, rhs.end};
        d.message = "Comparing numeric column '" + toks[i].unquoted +
                    "' with quoted numeric string " + rhs.raw +
                    " triggers implicit cast.";
        compiler::QuickFix fix;
        fix.id = "unquote-numeric-literal";
        fix.title = "Remove quotes around numeric literal " + rhs.unquoted;
        fix.isPreferred = true;
        fix.edits.push_back(compiler::TextEdit{compiler::SourceRange{rhs.begin, rhs.end},
                                               rhs.unquoted});
        d.quickFixes.push_back(std::move(fix));
        diags.push_back(std::move(d));
      }
    }
  }

  // 2. V16_LINT_NONSARGABLE_RANGE
  if (options.checkNonSargableRange) {
    for (std::size_t i = 0; i < toks.size(); ++i) {
      // YEAR(col) = 2025
      if (toks[i].upper == "YEAR" && i + 5 < toks.size() &&
          toks[i + 1].raw == "(" && isIdent(toks[i + 2]) &&
          toks[i + 3].raw == ")" && toks[i + 4].raw == "=" &&
          toks[i + 5].kind == compiler::lexer_bridge::BridgeTokenKind::Number &&
          isAllDigits(toks[i + 5].raw)) {
        const int yr = std::stoi(toks[i + 5].raw);
        const std::string repl = toks[i + 2].raw + " >= '" + std::to_string(yr) +
                                 "-01-01' AND " + toks[i + 2].raw + " < '" +
                                 std::to_string(yr + 1) + "-01-01'";
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_NONSARGABLE_RANGE";
        d.range = compiler::SourceRange{toks[i].begin, toks[i + 5].end};
        d.message = "YEAR(" + toks[i + 2].raw + ") prevents index range scan; rewrite as half-open date range.";
        compiler::QuickFix fix;
        fix.id = "rewrite-year-range";
        fix.title = "Rewrite YEAR(...) to SARGable range";
        fix.isPreferred = true;
        fix.edits.push_back(compiler::TextEdit{d.range, repl});
        d.quickFixes.push_back(std::move(fix));
        diags.push_back(std::move(d));
        i += 5;
        continue;
      }

      // DATE(col) = '2025-05-01'
      if (toks[i].upper == "DATE" && i + 5 < toks.size() &&
          toks[i + 1].raw == "(" && isIdent(toks[i + 2]) &&
          toks[i + 3].raw == ")" && toks[i + 4].raw == "=" &&
          toks[i + 5].kind == compiler::lexer_bridge::BridgeTokenKind::String &&
          toks[i + 5].unquoted.size() == 10) {
        const std::string day = toks[i + 5].unquoted;
        const std::string nextDay = nextIsoDate(day);
        const std::string repl = toks[i + 2].raw + " >= '" + day + " 00:00:00' AND " +
                                 toks[i + 2].raw + " < '" + nextDay + " 00:00:00'";
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_NONSARGABLE_RANGE";
        d.range = compiler::SourceRange{toks[i].begin, toks[i + 5].end};
        d.message = "DATE(" + toks[i + 2].raw + ") prevents index range scan; rewrite as half-open timestamp range.";
        compiler::QuickFix fix;
        fix.id = "rewrite-date-range";
        fix.title = "Rewrite DATE(...) to SARGable range";
        fix.isPreferred = true;
        fix.edits.push_back(compiler::TextEdit{d.range, repl});
        d.quickFixes.push_back(std::move(fix));
        diags.push_back(std::move(d));
        i += 5;
        continue;
      }

      // col + N > M  /  col - N > M
      if (i + 4 < toks.size() && isIdent(toks[i]) &&
          (toks[i + 1].raw == "+" || toks[i + 1].raw == "-") &&
          toks[i + 2].kind == compiler::lexer_bridge::BridgeTokenKind::Number &&
          (toks[i + 3].raw == ">" || toks[i + 3].raw == "<" || toks[i + 3].raw == ">=" ||
           toks[i + 3].raw == "<=" || toks[i + 3].raw == "=") &&
          toks[i + 4].kind == compiler::lexer_bridge::BridgeTokenKind::Number &&
          isAllDigits(toks[i + 2].raw) && isAllDigits(toks[i + 4].raw)) {
        const long long n = std::stoll(toks[i + 2].raw);
        const long long m = std::stoll(toks[i + 4].raw);
        const long long rhsVal = (toks[i + 1].raw == "+") ? (m - n) : (m + n);
        const std::string repl = toks[i].raw + " " + toks[i + 3].raw + " " + std::to_string(rhsVal);
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_NONSARGABLE_RANGE";
        d.range = compiler::SourceRange{toks[i].begin, toks[i + 4].end};
        d.message = "Arithmetic on column '" + toks[i].raw + "' prevents index seek; move constant to RHS.";
        compiler::QuickFix fix;
        fix.id = "isolate-indexed-column";
        fix.title = "Rewrite to " + repl;
        fix.isPreferred = true;
        fix.edits.push_back(compiler::TextEdit{d.range, repl});
        d.quickFixes.push_back(std::move(fix));
        diags.push_back(std::move(d));
        i += 4;
      }
    }
  }

  // 3. V16_LINT_JOIN_FANOUT
  if (options.checkJoinFanout && catalog) {
    const bool hasAgg = containsWord(toks, "SUM") || containsWord(toks, "COUNT") ||
                        containsWord(toks, "AVG");
    if (hasAgg && containsWord(toks, "JOIN")) {
      const auto fd = compiler::analyzeFunctionalDependencies(profile, sql, *catalog, ctx);
      if (fd.joinFanout == compiler::JoinFanoutKind::OneToMany ||
          fd.joinFanout == compiler::JoinFanoutKind::ManyToMany) {
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_JOIN_FANOUT";
        d.range = compiler::SourceRange{0, sql.size()};
        d.message = std::string("Join fan-out risk (") +
                    compiler::joinFanoutKindName(fd.joinFanout) +
                    ") combined with aggregate functions may inflate SUM/COUNT/AVG results.";
        compiler::QuickFix fix;
        fix.id = "pre-aggregate-cte";
        fix.title = "Pre-aggregate child table in CTE before JOIN";
        fix.edits.push_back(compiler::TextEdit{
            compiler::SourceRange{0, 0},
            "-- TODO: pre-aggregate the many-side table in a CTE before joining\n"});
        d.quickFixes.push_back(std::move(fix));
        diags.push_back(std::move(d));
      }
    }
  }

  // 4. V16_LINT_DDL_TABLE_LOCK (dialect + engine version sensitive)
  if (options.checkDdlTableLock) {
    const auto &spec = compiler::dialectSpecFor(profile.dialect);
    if (spec.isFamily(compiler::DialectFamily::Postgres)) {
      // CREATE [UNIQUE] INDEX without CONCURRENTLY
      for (std::size_t i = 0; i + 2 < toks.size(); ++i) {
        if (toks[i].upper == "CREATE") {
          std::size_t idxPos = i + 1;
          if (idxPos < toks.size() && toks[idxPos].upper == "UNIQUE") ++idxPos;
          if (idxPos < toks.size() && toks[idxPos].upper == "INDEX") {
            const bool hasConcurrently = (idxPos + 1 < toks.size() && toks[idxPos + 1].upper == "CONCURRENTLY");
            if (!hasConcurrently) {
              compiler::Diagnostic d;
              d.code = compiler::DiagnosticCode::InvalidQueryShape;
              d.severity = compiler::DiagnosticSeverity::Warning;
              d.ruleId = "V16_LINT_DDL_TABLE_LOCK";
              d.range = compiler::SourceRange{toks[i].begin, toks[idxPos].end};
              d.message = "PostgreSQL CREATE INDEX blocks writes; add CONCURRENTLY for online index builds.";
              compiler::QuickFix fix;
              fix.id = "add-concurrently";
              fix.title = "Insert CONCURRENTLY after INDEX";
              fix.isPreferred = true;
              fix.edits.push_back(compiler::TextEdit{
                  compiler::SourceRange{toks[idxPos].end, toks[idxPos].end},
                  " CONCURRENTLY"});
              d.quickFixes.push_back(std::move(fix));
              diags.push_back(std::move(d));
            }
          }
        }
      }
      // ALTER TABLE ... ALTER COLUMN ... TYPE
      if (containsWord(toks, "ALTER") && containsWord(toks, "TABLE") &&
          containsWord(toks, "COLUMN") && containsWord(toks, "TYPE")) {
        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "V16_LINT_DDL_TABLE_LOCK";
        d.range = compiler::SourceRange{0, sql.size()};
        d.message = "PostgreSQL ALTER COLUMN TYPE typically acquires ACCESS EXCLUSIVE lock and rewrites the table.";
        diags.push_back(std::move(d));
      }
    } else if (spec.isFamily(compiler::DialectFamily::MySql)) {
      const bool isAlter = containsWord(toks, "ALTER") && containsWord(toks, "TABLE");
      const bool hasAlgo = containsWord(toks, "ALGORITHM");
      if (isAlter && !hasAlgo) {
        const bool isAddCol = containsWord(toks, "ADD");
        const bool isModify = containsWord(toks, "MODIFY");
        const bool instantOk = isAddCol && !isModify && mysqlSupportsInstantAdd(options.engineVersion);
        if (isModify || (isAddCol && !instantOk)) {
          std::size_t insertAt = sql.size();
          if (!toks.empty() && toks.back().raw == ";") insertAt = toks.back().begin;
          const std::string clause = instantOk ? ", ALGORITHM=INSTANT"
                                               : ", ALGORITHM=INPLACE, LOCK=NONE";
          compiler::Diagnostic d;
          d.code = compiler::DiagnosticCode::InvalidQueryShape;
          d.severity = compiler::DiagnosticSeverity::Warning;
          d.ruleId = "V16_LINT_DDL_TABLE_LOCK";
          d.range = compiler::SourceRange{0, sql.size()};
          d.message = isModify
                          ? "MySQL MODIFY COLUMN may fall back to ALGORITHM=COPY table lock; specify ALGORITHM/LOCK explicitly."
                          : "MySQL " + std::to_string(options.engineVersion.major) + "." +
                                std::to_string(options.engineVersion.minor) + "." +
                                std::to_string(options.engineVersion.patch) +
                                " lacks ALGORITHM=INSTANT for ADD COLUMN (< 8.0.12); specify ALGORITHM=INPLACE, LOCK=NONE.";
          compiler::QuickFix fix;
          fix.id = "add-mysql-online-ddl";
          fix.title = "Append online DDL clause: " + clause;
          fix.isPreferred = true;
          fix.edits.push_back(compiler::TextEdit{compiler::SourceRange{insertAt, insertAt}, clause});
          d.quickFixes.push_back(std::move(fix));
          diags.push_back(std::move(d));
        }
      }
    }
  }

  return diags;
}

} // namespace quesail::sql::optimizer
