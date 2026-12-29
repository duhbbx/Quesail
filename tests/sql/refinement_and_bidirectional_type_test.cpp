// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/flow_type_analysis.hpp"
#include "quesail/sql/compiler/refinement_type_analysis.hpp"
#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include <cassert>
#include <iostream>
#include <string>

using namespace quesail::sql::compiler;
using namespace quesail::sql::lsp;
using namespace quesail::sql::optimizer;

static std::string applySingleEdit(const std::string &sql, const TextEdit &ed) {
  assert(ed.range.begin <= ed.range.end && ed.range.end <= sql.size());
  std::string out = sql;
  out.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
  return out;
}

static MemoryCatalog makeTestCatalog() {
  MemoryCatalog cat;
  TableDefinition users;
  users.database = "testdb";
  users.schema = "public";
  users.name = "users";

  auto makeCol = [](const char *name,
                    ValueType vt,
                    SqlType st,
                    bool nonNull) {
    ColumnDefinition c;
    c.name = name;
    c.type = vt;
    c.nonNullKnown = nonNull;
    st.nullability = nonNull ? Nullability::NotNull : Nullability::Nullable;
    c.sqlType = std::make_shared<SqlType>(std::move(st));
    return c;
  };

  SqlType intT;
  intT.family = TypeFamily::Integer;
  intT.bits = 32;

  SqlType codeT;
  codeT.family = TypeFamily::VarCharacter;
  codeT.length = 5;
  codeT.lengthUnit = LengthUnit::Characters;

  SqlType phoneT;
  phoneT.family = TypeFamily::VarCharacter;
  phoneT.length = 20;

  SqlType nameT;
  nameT.family = TypeFamily::VarCharacter;
  nameT.length = 50;

  SqlType statusT;
  statusT.family = TypeFamily::VarCharacter;
  statusT.length = 16;

  SqlType priceT;
  priceT.family = TypeFamily::Decimal;
  priceT.precision = 5;
  priceT.scale = 2;

  SqlType dateT;
  dateT.family = TypeFamily::Date;

  users.columns = {
      makeCol("id", ValueType::Integer, intT, true),
      makeCol("name", ValueType::String, nameT, false),
      makeCol("code", ValueType::String, codeT, false),
      makeCol("phone", ValueType::String, phoneT, false),
      makeCol("status", ValueType::String, statusT, false),
      makeCol("age", ValueType::Integer, intT, false),
      makeCol("price", ValueType::Decimal, priceT, false),
      makeCol("denom", ValueType::Integer, intT, false),
      makeCol("created_date", ValueType::String, dateT, false),
  };
  cat.tables.push_back(std::move(users));
  return cat;
}

static bool hasIssue(const RefinementAnalysisResult &res,
                     RefinementIssueKind kind) {
  for (const auto &it : res.issues) {
    if (it.kind == kind) return true;
  }
  return false;
}

static const RefinementIssue *findIssue(const RefinementAnalysisResult &res,
                                        RefinementIssueKind kind) {
  for (const auto &it : res.issues) {
    if (it.kind == kind) return &it;
  }
  return nullptr;
}

static bool hasRule(const std::vector<Diagnostic> &diags,
                    const std::string &ruleId) {
  for (const auto &d : diags) {
    if (d.ruleId == ruleId) return true;
  }
  return false;
}

int main() {
  const auto pgOpt = parseDialect("postgresql");
  assert(pgOpt.has_value());
  const Dialect pg = *pgOpt;

  const auto cat = makeTestCatalog();
  NameResolutionContext names;
  names.dialect = pg;
  names.database = "testdb";
  names.schema = "public";

  // 1. Bidirectional expected types: INSERT VALUES
  {
    const std::string sql = "INSERT INTO users(id, name) VALUES ($1, $2)";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto expected = inferBidirectionalExpectedTypes(comp->model, 0, false);
    bool sawInt = false;
    bool sawStr = false;
    for (const auto &e : expected) {
      if (e.expectedType.family == TypeFamily::Integer) sawInt = true;
      if (e.expectedType.family == TypeFamily::VarCharacter ||
          e.expectedType.family == TypeFamily::String) {
        sawStr = true;
      }
    }
    assert(sawInt && sawStr);
  }
  // 1b. Bidirectional expected types: INSERT literals with includeNonPlaceholders
  {
    const std::string sql = "INSERT INTO users(id, code) VALUES (1, 'ok')";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto defaultOnly = inferBidirectionalExpectedTypes(comp->model, 0, false);
    assert(defaultOnly.empty());
    const auto withNon = inferBidirectionalExpectedTypes(comp->model, 0, true);
    bool sawInt = false;
    bool sawCode = false;
    for (const auto &e : withNon) {
      if (e.expectedType.family == TypeFamily::Integer) sawInt = true;
      if (e.expectedType.family == TypeFamily::VarCharacter && e.expectedType.length == 5) {
        sawCode = true;
      }
    }
    assert(sawInt && sawCode);
  }
  // 2. Bidirectional expected types: UPDATE SET
  {
    const std::string sql = "UPDATE users SET age = $1, name = $2 WHERE id = 1";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto expected = inferBidirectionalExpectedTypes(comp->model, 0, false);
    bool sawInt = false;
    bool sawStr = false;
    for (const auto &e : expected) {
      if (e.expectedType.family == TypeFamily::Integer) sawInt = true;
      if (e.expectedType.family == TypeFamily::VarCharacter) sawStr = true;
    }
    assert(sawInt && sawStr);
  }
  // 3. Bidirectional expected types: UNION branch propagation
  {
    const std::string sql = "SELECT id FROM users UNION SELECT $1 FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    bool sawUnionInt = false;
    for (std::size_t qi = 0; qi < comp->model.queries.size(); ++qi) {
      const auto expected = inferBidirectionalExpectedTypes(comp->model, qi, false);
      for (const auto &e : expected) {
        if (e.expectedType.family == TypeFamily::Integer &&
            e.reason.find("set operation") != std::string::npos) {
          sawUnionInt = true;
        }
      }
    }
    assert(sawUnionInt);
  }
  // 4. Bidirectional expected types: COALESCE siblings
  {
    const std::string sql = "SELECT COALESCE(NULL, $1, name) FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto expected = inferBidirectionalExpectedTypes(comp->model, 0, false);
    int strCount = 0;
    for (const auto &e : expected) {
      if (e.expectedType.family == TypeFamily::VarCharacter &&
          e.reason.find("COALESCE") != std::string::npos) {
        ++strCount;
      }
    }
    assert(strCount >= 2);
  }
  // 5. Bidirectional expected types: CASE arms
  {
    const std::string sql = "SELECT CASE WHEN $1 THEN name ELSE $2 END FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto expected = inferBidirectionalExpectedTypes(comp->model, 0, false);
    bool sawBool = false;
    bool sawStr = false;
    for (const auto &e : expected) {
      if (e.expectedType.family == TypeFamily::Boolean) sawBool = true;
      if (e.expectedType.family == TypeFamily::VarCharacter) sawStr = true;
    }
    assert(sawBool && sawStr);
  }

  // 6. Refinement: ImplicitCastIndexKill + suggestedFix (string col vs number)
  {
    const std::string sql = "SELECT id FROM users WHERE phone = 13800138000";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    const auto *issue = findIssue(res, RefinementIssueKind::ImplicitCastIndexKill);
    assert(issue != nullptr);
    assert(issue->severity == DiagnosticSeverity::Warning);
    assert(issue->suggestedFix.has_value());
    const std::string fixed = applySingleEdit(sql, *issue->suggestedFix);
    assert(fixed == "SELECT id FROM users WHERE phone = '13800138000'");
  }
  // 6b. Refinement: ImplicitCastIndexKill + suggestedFix (int col vs quoted int)
  {
    const std::string sql = "SELECT name FROM users WHERE id = '42'";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    const auto *issue = findIssue(res, RefinementIssueKind::ImplicitCastIndexKill);
    assert(issue != nullptr);
    assert(issue->suggestedFix.has_value());
    const std::string fixed = applySingleEdit(sql, *issue->suggestedFix);
    assert(fixed == "SELECT name FROM users WHERE id = 42");
  }
  // 6c. Refinement: ImplicitCastIndexKill (date col vs integer)
  {
    const std::string sql = "SELECT id FROM users WHERE created_date = 20260101";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    const auto *issue = findIssue(res, RefinementIssueKind::ImplicitCastIndexKill);
    assert(issue != nullptr);
    assert(issue->suggestedFix.has_value());
    const std::string fixed = applySingleEdit(sql, *issue->suggestedFix);
    assert(fixed == "SELECT id FROM users WHERE created_date = '2026-01-01'");
  }

  // 7. Refinement: DivisionByZeroRisk (literal 0, unguarded col, guarded, NULLIF, MOD)
  {
    const std::string sql = "SELECT age / 0 FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    const auto *issue = findIssue(res, RefinementIssueKind::DivisionByZeroRisk);
    assert(issue != nullptr);
    assert(issue->severity == DiagnosticSeverity::Warning);
  }
  {
    const std::string sql = "SELECT age / denom FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    const auto *issue = findIssue(res, RefinementIssueKind::DivisionByZeroRisk);
    assert(issue != nullptr);
    assert(issue->severity == DiagnosticSeverity::Hint);
    assert(issue->suggestedFix.has_value());
    const std::string fixed = applySingleEdit(sql, *issue->suggestedFix);
    assert(fixed == "SELECT age / NULLIF(denom, 0) FROM users");
  }
  {
    const std::string sql = "SELECT age / denom FROM users WHERE denom <> 0";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(!hasIssue(res, RefinementIssueKind::DivisionByZeroRisk));
  }
  {
    const std::string sql = "SELECT age / NULLIF(denom, 0) FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(!hasIssue(res, RefinementIssueKind::DivisionByZeroRisk));
  }
  {
    const std::string sql = "SELECT CASE WHEN denom > 0 THEN age / denom ELSE 0 END FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(!hasIssue(res, RefinementIssueKind::DivisionByZeroRisk));
  }
  {
    const std::string sql = "SELECT MOD(age, 0) FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::DivisionByZeroRisk));
  }

  // 8. Refinement: StringTruncationRisk
  {
    const std::string sql = "INSERT INTO users(id, code) VALUES (1, 'ABCDEFG')";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::StringTruncationRisk));
  }
  {
    const std::string sql = "UPDATE users SET code = 'TOOLONG' WHERE id = 1";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::StringTruncationRisk));
  }

  // 9. Refinement: DecimalPrecisionOverflow (int digits and frac digits)
  {
    const std::string sql = "INSERT INTO users(id, price) VALUES (1, 1234.56)";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::DecimalPrecisionOverflow));
  }
  {
    const std::string sql = "UPDATE users SET price = 12.345 WHERE id = 1";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::DecimalPrecisionOverflow));
  }

  // 10. Refinement: NotNullViolation
  {
    const std::string sql = "INSERT INTO users(id, name) VALUES (NULL, 'alice')";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::NotNullViolation));
  }
  {
    const std::string sql = "UPDATE users SET id = NULL WHERE age = 20";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::NotNullViolation));
  }

  // 11. Refinement: DeadBranchOrTautology
  {
    const std::string sql =
        "SELECT CASE WHEN status = 'C' THEN 1 ELSE 0 END FROM users WHERE status IN ('A', 'B')";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::DeadBranchOrTautology));
    assert(res.refinedColumns >= 1);
  }
  {
    const std::string sql =
        "SELECT CASE WHEN age < 5 THEN 1 WHEN age > 5 THEN 2 ELSE 0 END FROM users WHERE age > 10";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    int deadOrTaut = 0;
    for (const auto &it : res.issues) {
      if (it.kind == RefinementIssueKind::DeadBranchOrTautology) ++deadOrTaut;
    }
    assert(deadOrTaut >= 2);
  }

  // 12. Refinement: UnionBranchTypeMismatch
  {
    const std::string sql = "SELECT id FROM users UNION SELECT name FROM users";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    const auto res = analyzeRefinementTypes(comp->model, &cat, sql);
    assert(hasIssue(res, RefinementIssueKind::UnionBranchTypeMismatch));
  }

  // 13. End-to-end via lintSql(...)
  {
    const std::string sql = "SELECT id FROM users WHERE phone = 13800138000";
    const auto comp = compile(pg, sql, {}, &cat, names);
    assert(comp && comp->ok());
    LintOptions opts;
    const auto diags = lintSql(pg, sql, *comp, &cat, names, opts);
    assert(hasRule(diags, "refinement.implicit_cast_index_kill"));
  }

  // 14. End-to-end via SqlLspServer::diagnosticsAndFixes(...)
  {
    LspServerOptions srvOpts;
    srvOpts.defaultDialect = pg;
    srvOpts.names = names;
    srvOpts.catalog = cat;
    SqlLspServer server(std::move(srvOpts));
    const std::string uri = "file:///test_refinement.sql";
    const std::string sql = "SELECT age / denom FROM users WHERE phone = 13800138000";
    server.openOrUpdateDocument(uri, pg, 1, sql);
    const auto bundle = server.diagnosticsAndFixes(uri, false);
    assert(hasRule(bundle.diagnostics, "refinement.implicit_cast_index_kill"));
    assert(hasRule(bundle.diagnostics, "refinement.division_by_zero"));
    assert(!bundle.quickFixes.empty());
  }

  std::cout << "quesail-sql-refinement-and-bidirectional-type passed\n";
  return 0;
}
