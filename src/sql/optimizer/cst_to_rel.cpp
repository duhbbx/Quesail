// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/cst_to_rel.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using compiler::CatalogSnapshot;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::TokenKind;

bool eqAsciiUpper(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != b[i]) {
      return false;
    }
  }
  return true;
}

void collectMissingDiagnostics(cst::SyntaxRef ref, std::vector<std::string> &out,
                               std::size_t depth = 0) {
  if (!ref || depth > 96 || out.size() >= 32) return;
  if (ref.isMissing() || ref.kind() == cst::SyntaxKind::ErrorNode) {
    out.push_back(ref.isMissing() ? "missing syntax in CST" : "syntax error in CST");
    return;
  }
  if (!ref.isNode()) return;
  for (const auto child : ref.children()) {
    if (child.isNode()) collectMissingDiagnostics(child, out, depth + 1);
  }
}

void collectScanTables(const LogicalPlan &plan, std::vector<std::string> &out) {
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    const auto &n = plan.nodes[i];
    if ((n.kind != RelKind::Scan && n.kind != RelKind::Modify) || !n.table ||
        n.query == 0 || n.query > plan.program.queries.size()) {
      continue;
    }
    const auto &q = plan.program.queries[n.query - 1];
    if (*n.table >= q.tables.size()) continue;
    const auto &t = q.tables[*n.table];
    if (!t.name.empty()) {
      const std::string &name = t.name.back();
      if (std::find(out.begin(), out.end(), name) == out.end()) {
        out.push_back(name);
      }
    }
  }
}

struct CstClauseInfo {
  compiler::StatementKind stmtKind = compiler::StatementKind::Select;
  compiler::SourceRange statementRange{};
  std::vector<std::string> cteNames;
  std::vector<compiler::SourceRange> cteRanges;
  bool hasRecursiveCte = false;
  bool hasWindow = false;
  bool hasSetOperation = false;
  std::vector<std::pair<cst::SyntaxKind, compiler::SourceRange>> clauseRanges;
  std::string dmlTargetTable;
  compiler::SourceRange dmlTargetRange{};
  compiler::SourceRange whereRange{};
  compiler::SourceRange valuesRange{};
  std::size_t valuesRowCount = 0;
};

bool validRange(const compiler::SourceRange &r, std::size_t sourceLen) noexcept {
  return r.end > r.begin && r.end <= sourceLen;
}

void inspectCstClauses(cst::SyntaxRef ref,
                       std::string_view source,
                       CstClauseInfo &info,
                       std::size_t depth = 0) {
  if (!ref || depth > 96) return;
  if (!ref.isNode()) return;

  const auto k = ref.kind();
  const auto range = ref.textRange();
  const compiler::SourceRange sr{range.begin, range.end};

  if (k == cst::SyntaxKind::Statement && !validRange(info.statementRange, source.size()) &&
      validRange(sr, source.size())) {
    info.statementRange = sr;
  }

  switch (k) {
  case cst::SyntaxKind::WithClause:
    info.clauseRanges.emplace_back(k, sr);
    for (const auto ch : ref.children()) {
      if (ch.isToken() && ch.greenToken() &&
          ch.greenToken()->tokenKind == TokenKind::Word &&
          eqAsciiUpper(ch.text(), "RECURSIVE")) {
        info.hasRecursiveCte = true;
      }
    }
    break;
  case cst::SyntaxKind::CteDefinition: {
    info.cteRanges.push_back(sr);
    for (const auto ch : ref.children()) {
      if (ch.isToken() && ch.greenToken() &&
          ch.greenToken()->tokenKind == TokenKind::Word) {
        if (eqAsciiUpper(ch.text(), "AS") || eqAsciiUpper(ch.text(), "NOT") ||
            eqAsciiUpper(ch.text(), "MATERIALIZED")) {
          break;
        }
        info.cteNames.push_back(std::string(ch.text()));
        break;
      }
      if (ch.isNode() && ch.kind() == cst::SyntaxKind::QualifiedName) {
        info.cteNames.push_back(std::string(ch.text()));
        break;
      }
    }
    break;
  }
  case cst::SyntaxKind::InsertClause:
    if (info.stmtKind == compiler::StatementKind::Select) {
      info.stmtKind = compiler::StatementKind::Insert;
    }
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::UpdateClause:
    if (info.stmtKind == compiler::StatementKind::Select) {
      info.stmtKind = compiler::StatementKind::Update;
    }
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::DeleteClause:
    if (info.stmtKind == compiler::StatementKind::Select) {
      info.stmtKind = compiler::StatementKind::Delete;
    }
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::OverClause:
    info.hasWindow = true;
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::SetOperationClause:
    info.hasSetOperation = true;
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::SelectClause:
  case cst::SyntaxKind::FromClause:
  case cst::SyntaxKind::JoinClause:
  case cst::SyntaxKind::GroupByClause:
  case cst::SyntaxKind::HavingClause:
  case cst::SyntaxKind::OrderByClause:
  case cst::SyntaxKind::LimitClause:
  case cst::SyntaxKind::SetClause:
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::WhereClause:
    if (!validRange(info.whereRange, source.size())) info.whereRange = sr;
    info.clauseRanges.emplace_back(k, sr);
    break;
  case cst::SyntaxKind::ValuesClause: {
    if (!validRange(info.valuesRange, source.size())) info.valuesRange = sr;
    info.clauseRanges.emplace_back(k, sr);
    std::size_t rows = 0;
    for (const auto ch : ref.children()) {
      if (ch.isNode() && ch.kind() == cst::SyntaxKind::ParenthesizedGroup) {
        ++rows;
      }
    }
    if (rows > 0) info.valuesRowCount = std::max(info.valuesRowCount, rows);
    break;
  }
  default:
    break;
  }

  for (const auto ch : ref.children()) {
    if (ch.isNode()) inspectCstClauses(ch, source, info, depth + 1);
  }
}

void extractDmlTargetFromTokens(const cst::GreenNode &root,
                                std::string_view source,
                                CstClauseInfo &info) {
  struct Tok {
    TokenKind kind;
    std::string_view text;
    compiler::SourceRange range;
  };
  std::vector<Tok> toks;
  const auto walk = [&](auto &&self, cst::SyntaxRef ref) -> void {
    if (!ref) return;
    if (ref.isToken()) {
      const auto *gt = ref.greenToken();
      if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
      const auto r = ref.textRange();
      toks.push_back({gt->tokenKind, ref.text(), {r.begin, r.end}});
      return;
    }
    for (const auto ch : ref.children()) self(self, ch);
  };
  walk(walk, cst::SyntaxRef::root(&root, source));

  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Word) continue;
    if (info.stmtKind == compiler::StatementKind::Insert && eqAsciiUpper(toks[i].text, "INTO")) {
      std::size_t j = i + 1;
      while (j < toks.size() && toks[j].kind == TokenKind::Word &&
             (eqAsciiUpper(toks[j].text, "OR") || eqAsciiUpper(toks[j].text, "IGNORE") ||
              eqAsciiUpper(toks[j].text, "REPLACE"))) {
        ++j;
      }
      if (j < toks.size() && toks[j].kind == TokenKind::Word) {
        std::size_t last = j;
        while (last + 2 < toks.size() && toks[last + 1].text == "." &&
               toks[last + 2].kind == TokenKind::Word) {
          last += 2;
        }
        info.dmlTargetTable = std::string(toks[last].text);
        info.dmlTargetRange = {toks[j].range.begin, toks[last].range.end};
        return;
      }
    } else if (info.stmtKind == compiler::StatementKind::Update &&
               eqAsciiUpper(toks[i].text, "UPDATE")) {
      std::size_t j = i + 1;
      while (j < toks.size() && toks[j].kind == TokenKind::Word &&
             eqAsciiUpper(toks[j].text, "ONLY")) {
        ++j;
      }
      if (j < toks.size() && toks[j].kind == TokenKind::Word) {
        std::size_t last = j;
        while (last + 2 < toks.size() && toks[last + 1].text == "." &&
               toks[last + 2].kind == TokenKind::Word) {
          last += 2;
        }
        info.dmlTargetTable = std::string(toks[last].text);
        info.dmlTargetRange = {toks[j].range.begin, toks[last].range.end};
        return;
      }
    } else if (info.stmtKind == compiler::StatementKind::Delete &&
               eqAsciiUpper(toks[i].text, "FROM")) {
      std::size_t j = i + 1;
      while (j < toks.size() && toks[j].kind == TokenKind::Word &&
             eqAsciiUpper(toks[j].text, "ONLY")) {
        ++j;
      }
      if (j < toks.size() && toks[j].kind == TokenKind::Word) {
        std::size_t last = j;
        while (last + 2 < toks.size() && toks[last + 1].text == "." &&
               toks[last + 2].kind == TokenKind::Word) {
          last += 2;
        }
        info.dmlTargetTable = std::string(toks[last].text);
        info.dmlTargetRange = {toks[j].range.begin, toks[last].range.end};
        return;
      }
    }
  }
}

cst::SyntaxKind defaultCstKindForRel(RelKind rk, compiler::StatementKind stmtKind) noexcept {
  switch (rk) {
  case RelKind::Scan:
    return stmtKind == compiler::StatementKind::Select ? cst::SyntaxKind::FromClause
                                                       : cst::SyntaxKind::Statement;
  case RelKind::Filter:
    return cst::SyntaxKind::WhereClause;
  case RelKind::Join:
    return cst::SyntaxKind::JoinClause;
  case RelKind::SetOperation:
  case RelKind::RepeatUnion:
    return cst::SyntaxKind::SetOperationClause;
  case RelKind::Aggregate:
    return cst::SyntaxKind::GroupByClause;
  case RelKind::Project:
    return cst::SyntaxKind::SelectClause;
  case RelKind::Sort:
    return cst::SyntaxKind::OrderByClause;
  case RelKind::Limit:
    return cst::SyntaxKind::LimitClause;
  case RelKind::Window:
    return cst::SyntaxKind::OverClause;
  case RelKind::Subquery:
    return cst::SyntaxKind::CteDefinition;
  case RelKind::Values:
    return cst::SyntaxKind::ValuesClause;
  case RelKind::Modify:
    if (stmtKind == compiler::StatementKind::Insert) return cst::SyntaxKind::InsertClause;
    if (stmtKind == compiler::StatementKind::Update) return cst::SyntaxKind::UpdateClause;
    if (stmtKind == compiler::StatementKind::Delete) return cst::SyntaxKind::DeleteClause;
    return cst::SyntaxKind::Statement;
  default:
    return cst::SyntaxKind::Statement;
  }
}

compiler::SourceRange findBestClauseRange(const CstClauseInfo &info,
                                          cst::SyntaxKind preferred,
                                          std::size_t sourceLen) {
  for (const auto &entry : info.clauseRanges) {
    if (entry.first == preferred && validRange(entry.second, sourceLen)) {
      return entry.second;
    }
  }
  if (validRange(info.statementRange, sourceLen)) return info.statementRange;
  return {0, sourceLen};
}

void attachProvenance(CstToRelResult &result,
                      const CstClauseInfo &info,
                      std::string_view source) {
  result.statementKind = info.stmtKind;
  result.cteNames = info.cteNames;
  result.hasRecursiveCte = info.hasRecursiveCte;
  result.hasWindow = info.hasWindow;
  result.hasSetOperation = info.hasSetOperation;
  result.provenance.clear();
  for (std::size_t i = 1; i < result.plan.nodes.size(); ++i) {
    auto &node = result.plan.nodes[i];
    const cst::SyntaxKind ck = defaultCstKindForRel(node.kind, info.stmtKind);
    compiler::SourceRange range = node.origin;
    if (!validRange(range, source.size())) {
      range = findBestClauseRange(info, ck, source.size());
      node.origin = range;
    }
    CstRelProvenance prov;
    prov.relId = static_cast<RelId>(i);
    prov.relKind = node.kind;
    prov.cstKind = ck;
    prov.range = range;
    result.provenance.push_back(prov);
  }
}

bool tryDirectDmlFromCst(const cst::GreenNode &root,
                         std::string_view source,
                         Dialect dialect,
                         const CstClauseInfo &info,
                         CstToRelResult &result) {
  if (info.stmtKind != compiler::StatementKind::Insert &&
      info.stmtKind != compiler::StatementKind::Update &&
      info.stmtKind != compiler::StatementKind::Delete) {
    return false;
  }
  if (info.dmlTargetTable.empty()) return false;

  LogicalPlan plan;
  plan.program.sourceDialect = dialect;
  plan.nodes.emplace_back(); // slot 0 reserved

  compiler::ModelSelect q;
  q.id = 1;
  q.kind = info.stmtKind;
  q.origin = validRange(info.statementRange, source.size())
                 ? info.statementRange
                 : compiler::SourceRange{0, source.size()};
  compiler::ModelTable tbl;
  tbl.name.push_back(info.dmlTargetTable);
  q.tables.push_back(std::move(tbl));
  q.targetTable = 0;
  plan.program.queries.push_back(std::move(q));
  plan.program.roots.push_back(1);

  RelId inputId = 0;
  if (info.stmtKind == compiler::StatementKind::Insert) {
    RelNode vals;
    vals.kind = RelKind::Values;
    vals.query = 1;
    vals.valueCount = std::max<std::size_t>(1, info.valuesRowCount);
    vals.origin = validRange(info.valuesRange, source.size()) ? info.valuesRange : plan.program.queries[0].origin;
    inputId = static_cast<RelId>(plan.nodes.size());
    plan.nodes.push_back(std::move(vals));
  } else {
    RelNode scan;
    scan.kind = RelKind::Scan;
    scan.query = 1;
    scan.table = 0;
    scan.origin = validRange(info.dmlTargetRange, source.size()) ? info.dmlTargetRange : plan.program.queries[0].origin;
    inputId = static_cast<RelId>(plan.nodes.size());
    plan.nodes.push_back(std::move(scan));
    if (validRange(info.whereRange, source.size())) {
      RelNode flt;
      flt.kind = RelKind::Filter;
      flt.query = 1;
      flt.inputs = {inputId};
      flt.origin = info.whereRange;
      inputId = static_cast<RelId>(plan.nodes.size());
      plan.nodes.push_back(std::move(flt));
    }
  }

  RelNode mod;
  mod.kind = RelKind::Modify;
  mod.query = 1;
  mod.table = 0;
  mod.inputs = {inputId};
  mod.origin = findBestClauseRange(info, defaultCstKindForRel(RelKind::Modify, info.stmtKind), source.size());
  plan.root = static_cast<RelId>(plan.nodes.size());
  plan.nodes.push_back(std::move(mod));

  result.plan = std::move(plan);
  result.loweredFromCst = true;
  result.scanTables = {info.dmlTargetTable};
  result.diagnostics.clear();
  (void)root;
  return true;
}

std::string stripStrayCommasBeforeClause(const cst::GreenNode &root, std::string_view source) {
  struct TokSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    TokenKind kind = TokenKind::End;
    std::string_view text;
  };
  std::vector<TokSpan> toks;
  const auto walk = [&](auto &&self, cst::SyntaxRef ref) -> void {
    if (!ref) return;
    if (ref.isToken()) {
      const auto *gt = ref.greenToken();
      if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
      const auto r = ref.textRange();
      toks.push_back({r.begin, r.end, gt->tokenKind, ref.text()});
      return;
    }
    for (const auto ch : ref.children()) self(self, ch);
  };
  walk(walk, cst::SyntaxRef::root(&root, source));

  std::vector<std::pair<std::size_t, std::size_t>> removals;
  for (std::size_t i = 0; i + 1 < toks.size(); ++i) {
    if (toks[i].kind != TokenKind::Symbol || toks[i].text != ",") continue;
    const auto &next = toks[i + 1];
    if ((next.kind == TokenKind::Symbol && (next.text == ";" || next.text == ")")) ||
        (next.kind == TokenKind::Word &&
         (eqAsciiUpper(next.text, "FROM") || eqAsciiUpper(next.text, "WHERE") ||
          eqAsciiUpper(next.text, "GROUP") || eqAsciiUpper(next.text, "HAVING") ||
          eqAsciiUpper(next.text, "ORDER") || eqAsciiUpper(next.text, "LIMIT") ||
          eqAsciiUpper(next.text, "UNION") || eqAsciiUpper(next.text, "INTERSECT") ||
          eqAsciiUpper(next.text, "EXCEPT")))) {
      removals.emplace_back(toks[i].begin, toks[i].end);
    }
  }
  if (removals.empty()) return {};
  std::string out(source);
  for (auto it = removals.rbegin(); it != removals.rend(); ++it) {
    if (it->second <= out.size() && it->first <= it->second) {
      out.erase(it->first, it->second - it->first);
    }
  }
  return out;
}

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string formatCastTypeFallback(
    const compiler::BasicTypeSpec<std::vector<std::string>> &spec) {
  std::string out;
  for (std::size_t i = 0; i < spec.name.size(); ++i) {
    if (i > 0) out.push_back('.');
    out += upperAscii(spec.name[i]);
  }
  if (!spec.arguments.empty()) {
    out.push_back('(');
    for (std::size_t i = 0; i < spec.arguments.size(); ++i) {
      if (i > 0) out += ", ";
      out += spec.arguments[i].value;
    }
    out.push_back(')');
  }
  return out;
}

std::optional<std::size_t> findColOrd(const std::vector<ColumnRef> &cols,
                                      const compiler::ColumnBinding &b,
                                      std::string_view colName) {
  for (std::size_t i = 0; i < cols.size(); ++i) {
    if (cols[i].query == b.scope && cols[i].table == b.table &&
        (colName.empty() || upperAscii(cols[i].name) == upperAscii(colName))) {
      return i;
    }
  }
  if (!colName.empty()) {
    for (std::size_t i = 0; i < cols.size(); ++i) {
      if (upperAscii(cols[i].name) == upperAscii(colName)) return i;
    }
  }
  return std::nullopt;
}

RexId lowerModelExprFallback(LogicalPlan &plan,
                             compiler::QueryId queryId,
                             compiler::ExprId exprId,
                             const std::vector<ColumnRef> &inputCols,
                             int depth) {
  if (depth > 48 || queryId == 0 || queryId > plan.program.queries.size()) return 0;
  const auto &q = plan.program.queries[queryId - 1];
  if (exprId == 0 || exprId >= q.expressions.size()) return 0;
  const auto &e = q.expressions[exprId];
  using EK = compiler::ModelExprKind;

  auto emit = [&](RexNode n) -> RexId {
    n.modelRef.query = queryId;
    n.modelRef.expression = exprId;
    n.sqlType = e.sqlType;
    n.origin = e.origin;
    n.typeFamily = plan.program.types.get(e.sqlType).family;
    n.outputColumn = e.outputColumn;
    return plan.rex.add(std::move(n));
  };

  if (e.outputColumn && *e.outputColumn < inputCols.size() && e.kind == EK::Name) {
    RexNode n;
    n.kind = RexKind::InputRef;
    n.inputOrdinal = *e.outputColumn;
    n.column = inputCols[*e.outputColumn];
    return emit(std::move(n));
  }

  switch (e.kind) {
  case EK::Null: {
    RexNode n; n.kind = RexKind::Null; return emit(std::move(n));
  }
  case EK::Parameter: {
    RexNode n; n.kind = RexKind::Parameter; n.text = e.value.empty() ? "?" : e.value;
    return emit(std::move(n));
  }
  case EK::Boolean: {
    RexNode n; n.kind = RexKind::Boolean; n.boolValue = (upperAscii(e.value) == "TRUE");
    return emit(std::move(n));
  }
  case EK::Number: {
    RexNode n;
    char *end = nullptr;
    const long long iv = std::strtoll(e.value.c_str(), &end, 10);
    if (end && *end == '\0' && !e.value.empty()) {
      n.kind = RexKind::Int64; n.intValue = iv; n.text = e.value;
    } else {
      n.kind = RexKind::Double; n.doubleValue = std::strtod(e.value.c_str(), nullptr); n.text = e.value;
    }
    return emit(std::move(n));
  }
  case EK::String: {
    RexNode n; n.kind = RexKind::String; n.text = e.value; return emit(std::move(n));
  }
  case EK::Name: {
    const std::string_view cname = e.name.empty() ? std::string_view(e.value) : std::string_view(e.name.back());
    if (e.binding) {
      if (const auto ord = findColOrd(inputCols, *e.binding, cname)) {
        RexNode n;
        n.kind = RexKind::InputRef;
        n.inputOrdinal = *ord;
        n.column = inputCols[*ord];
        return emit(std::move(n));
      }
    }
    RexNode n;
    n.kind = RexKind::InputRef;
    n.column = ColumnRef{queryId, 0, e.name.empty() ? e.value : e.name.back()};
    return emit(std::move(n));
  }
  case EK::Unary: {
    if (e.operands.size() != 1) return 0;
    const RexId arg = lowerModelExprFallback(plan, queryId, e.operands[0], inputCols, depth + 1);
    if (!arg) return 0;
    const std::string op = upperAscii(e.value);
    RexNode n;
    n.kind = (op == "NOT") ? RexKind::Not : RexKind::Unary;
    n.text = op;
    n.args = {arg};
    return emit(std::move(n));
  }
  case EK::IsNull: {
    if (e.operands.size() != 1) return 0;
    const RexId arg = lowerModelExprFallback(plan, queryId, e.operands[0], inputCols, depth + 1);
    if (!arg) return 0;
    RexNode n;
    n.kind = (upperAscii(e.value) == "IS NOT NULL") ? RexKind::IsNotNull : RexKind::IsNull;
    n.args = {arg};
    return emit(std::move(n));
  }
  case EK::Binary: {
    if (e.operands.size() != 2) return 0;
    const RexId l = lowerModelExprFallback(plan, queryId, e.operands[0], inputCols, depth + 1);
    const RexId r = lowerModelExprFallback(plan, queryId, e.operands[1], inputCols, depth + 1);
    if (!l || !r) return 0;
    const std::string op = upperAscii(e.value);
    RexNode n;
    n.kind = (op == "AND") ? RexKind::And : (op == "OR" ? RexKind::Or : RexKind::Binary);
    n.text = (op == "!=") ? "<>" : op;
    n.args = {l, r};
    return emit(std::move(n));
  }
  case EK::Between: {
    if (e.operands.size() != 3) return 0;
    const RexId v = lowerModelExprFallback(plan, queryId, e.operands[0], inputCols, depth + 1);
    const RexId lo = lowerModelExprFallback(plan, queryId, e.operands[1], inputCols, depth + 1);
    const RexId hi = lowerModelExprFallback(plan, queryId, e.operands[2], inputCols, depth + 1);
    if (!v || !lo || !hi) return 0;
    RexNode ge; ge.kind = RexKind::Binary; ge.text = ">="; ge.args = {v, lo};
    RexNode le; le.kind = RexKind::Binary; le.text = "<="; le.args = {v, hi};
    const RexId geId = plan.rex.add(std::move(ge));
    const RexId leId = plan.rex.add(std::move(le));
    RexNode conj; conj.kind = RexKind::And; conj.args = {geId, leId};
    if (upperAscii(e.value).find("NOT") != std::string::npos) {
      const RexId cid = plan.rex.add(std::move(conj));
      RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {cid};
      return emit(std::move(neg));
    }
    return emit(std::move(conj));
  }
  case EK::In: {
    std::vector<RexId> args;
    for (const auto aid : e.operands) {
      const RexId la = lowerModelExprFallback(plan, queryId, aid, inputCols, depth + 1);
      if (!la) return 0;
      args.push_back(la);
    }
    RexNode list; list.kind = RexKind::InList; list.args = std::move(args);
    if (upperAscii(e.value).find("NOT") != std::string::npos) {
      const RexId lid = plan.rex.add(std::move(list));
      RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {lid};
      return emit(std::move(neg));
    }
    return emit(std::move(list));
  }
  case EK::Cast: {
    if (e.operands.empty()) return 0;
    const RexId inner = lowerModelExprFallback(plan, queryId, e.operands[0], inputCols, depth + 1);
    if (!inner) return 0;
    RexNode n;
    n.kind = RexKind::Cast;
    n.text = e.castType ? formatCastTypeFallback(*e.castType) : upperAscii(e.value);
    n.args = {inner};
    return emit(std::move(n));
  }
  case EK::Case: {
    if (e.operands.size() < 2) return 0;
    RexNode n;
    n.kind = RexKind::Case;
    if (e.value == "simple" && e.operands.size() >= 3) {
      const RexId subj = lowerModelExprFallback(plan, queryId, e.operands[0], inputCols, depth + 1);
      if (!subj) return 0;
      std::size_t i = 1;
      for (; i + 1 < e.operands.size(); i += 2) {
        const RexId w = lowerModelExprFallback(plan, queryId, e.operands[i], inputCols, depth + 1);
        const RexId t = lowerModelExprFallback(plan, queryId, e.operands[i + 1], inputCols, depth + 1);
        if (!w || !t) return 0;
        RexNode eq; eq.kind = RexKind::Binary; eq.text = "="; eq.args = {subj, w};
        n.args.push_back(plan.rex.add(std::move(eq)));
        n.args.push_back(t);
      }
      if (i < e.operands.size()) {
        const RexId els = lowerModelExprFallback(plan, queryId, e.operands[i], inputCols, depth + 1);
        if (!els) return 0;
        n.args.push_back(els);
      }
    } else {
      for (const auto oid : e.operands) {
        const RexId a = lowerModelExprFallback(plan, queryId, oid, inputCols, depth + 1);
        if (!a) return 0;
        n.args.push_back(a);
      }
    }
    return emit(std::move(n));
  }
  case EK::Call: {
    RexNode n;
    n.kind = RexKind::Call;
    n.text = upperAscii(e.name.empty() ? e.value : e.name.back());
    n.distinct = e.distinct;
    n.isAggregateCall = (n.text == "COUNT" || n.text == "SUM" || n.text == "AVG" ||
                         n.text == "MIN" || n.text == "MAX");
    n.isWindowCall = static_cast<bool>(e.extraOrEmpty().window);
    for (const auto oid : e.operands) {
      if (oid && oid < q.expressions.size() && q.expressions[oid].kind == EK::Star) continue;
      const RexId a = lowerModelExprFallback(plan, queryId, oid, inputCols, depth + 1);
      if (!a) return 0;
      n.args.push_back(a);
    }
    return emit(std::move(n));
  }
  case EK::Window: {
    if (e.operands.empty()) return 0;
    const auto &inner = q.expressions[e.operands[0]];
    RexNode n;
    n.kind = RexKind::Call;
    n.text = upperAscii(inner.name.empty() ? inner.value : inner.name.back());
    n.distinct = inner.distinct;
    n.isWindowCall = true;
    for (const auto oid : inner.operands) {
      if (oid && oid < q.expressions.size() && q.expressions[oid].kind == EK::Star) continue;
      const RexId a = lowerModelExprFallback(plan, queryId, oid, inputCols, depth + 1);
      if (!a) return 0;
      n.args.push_back(a);
    }
    return emit(std::move(n));
  }
  default:
    return 0;
  }
}

void resolveRemainingModelRefs(LogicalPlan &plan) {
  auto childCols = [&](const RelNode &node) -> std::vector<ColumnRef> {
    std::vector<ColumnRef> cols;
    for (const RelId cid : node.inputs) {
      if (cid > 0 && cid < plan.nodes.size()) {
        const auto &out = plan.nodes[cid].outputs;
        cols.insert(cols.end(), out.begin(), out.end());
      }
    }
    return cols;
  };
  auto resolveId = [&](RexId rid, const std::vector<ColumnRef> &cols, auto &self, int depth) -> RexId {
    if (!rid || rid >= plan.rex.nodes.size() || depth > 48) return rid;
    const RexNode &rn = plan.rex.nodes[rid];
    if (rn.kind == RexKind::ModelRef && rn.modelRef.query != 0 && rn.modelRef.expression != 0) {
      const RexId lowered = lowerModelExprFallback(plan, rn.modelRef.query, rn.modelRef.expression, cols, depth + 1);
      if (lowered) return lowered;
      return rid;
    }
    if (!rn.args.empty()) {
      std::vector<RexId> newArgs;
      newArgs.reserve(rn.args.size());
      bool changed = false;
      for (const RexId a : rn.args) {
        const RexId na = self(a, cols, self, depth + 1);
        if (na != a) changed = true;
        newArgs.push_back(na);
      }
      if (changed) {
        RexNode copy = plan.rex.nodes[rid];
        copy.args = std::move(newArgs);
        return plan.rex.add(std::move(copy));
      }
    }
    return rid;
  };
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    auto &node = plan.nodes[i];
    const auto cols = childCols(node);
    for (auto &rid : node.rexPredicates) rid = resolveId(rid, cols, resolveId, 0);
    for (auto &rid : node.rexKeys) rid = resolveId(rid, cols, resolveId, 0);
    for (auto &gs : node.rexGroupingSets) {
      for (auto &rid : gs) rid = resolveId(rid, cols, resolveId, 0);
    }
  }
}

void compactRexArena(LogicalPlan &plan) {
  RexArena fresh;
  fresh.nodes.emplace_back();
  std::unordered_map<RexId, RexId> memo;
  auto clone = [&](RexId oldId, auto &self) -> RexId {
    if (!oldId || oldId >= plan.rex.nodes.size()) return 0;
    if (const auto it = memo.find(oldId); it != memo.end()) return it->second;
    RexNode node = plan.rex.nodes[oldId];
    for (auto &a : node.args) a = self(a, self);
    const RexId newId = fresh.add(std::move(node));
    memo[oldId] = newId;
    return newId;
  };
  for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
    auto &node = plan.nodes[i];
    for (auto &rid : node.rexPredicates) rid = clone(rid, clone);
    for (auto &rid : node.rexKeys) rid = clone(rid, clone);
    for (auto &gs : node.rexGroupingSets) {
      for (auto &rid : gs) rid = clone(rid, clone);
    }
  }
  plan.rex = std::move(fresh);
}

bool tryCompileAndPlan(std::string_view source,
                       Dialect dialect,
                       const CatalogSnapshot *catalog,
                       const LanguageOptions &options,
                       CstToRelResult &result) {
  auto comp = compiler::compile(dialect, std::string(source), options, catalog, {});
  if (!comp || comp->model.roots.empty()) return false;
  try {
    OptimizationResult tmp;
    tmp.logical.program = comp->model;
    tmp.logical.nodes.emplace_back();
    PlannerOptions po;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(po.maxTimeMs);
    PlannerContext ctx{tmp, nullptr, po, deadline};
    buildLogical(ctx);
    result.plan = std::move(tmp.logical);
    if (result.plan.root != 0) {
      lowerAllRelExpressionsToRex(result.plan, 32768, /*forceRefresh=*/true,
                                  /*refreshKeysAndGroups=*/true);
      resolveRemainingModelRefs(result.plan);
      // Flatten top-level AND conjuncts on Filter nodes (standard CNF form).
      for (std::size_t i = 1; i < result.plan.nodes.size(); ++i) {
        auto &node = result.plan.nodes[i];
        if (node.kind != RelKind::Filter || node.rexPredicates.empty()) continue;
        std::vector<RexId> flat;
        const auto pushConjunct = [&](RexId rid, auto &self) -> void {
          if (rid > 0 && rid < result.plan.rex.nodes.size() &&
              result.plan.rex.nodes[rid].kind == RexKind::And &&
              result.plan.rex.nodes[rid].args.size() == 2) {
            self(result.plan.rex.nodes[rid].args[0], self);
            self(result.plan.rex.nodes[rid].args[1], self);
            return;
          }
          flat.push_back(rid);
        };
        for (const RexId rid : node.rexPredicates) pushConjunct(rid, pushConjunct);
        node.rexPredicates = std::move(flat);
      }
      compactRexArena(result.plan);
    }
    result.loweredFromCst = (result.plan.root != 0);
    if (result.loweredFromCst) {
      collectScanTables(result.plan, result.scanTables);
    }
    return result.loweredFromCst;
  } catch (const std::exception &ex) {
    result.diagnostics.push_back(ex.what());
    return false;
  }
}

} // namespace

CstToRelResult lowerCstToRel(const cst::GreenNode &root,
                             std::string_view source,
                             Dialect dialect,
                             const CatalogSnapshot *catalog) {
  CstToRelResult result;
  result.plan.program.sourceDialect = dialect;
  const cst::SyntaxRef rootRef = cst::SyntaxRef::root(&root, source);
  collectMissingDiagnostics(rootRef, result.diagnostics);

  CstClauseInfo info;
  inspectCstClauses(rootRef, source, info);
  if (info.stmtKind != compiler::StatementKind::Select) {
    extractDmlTargetFromTokens(root, source, info);
  }
  result.statementKind = info.stmtKind;
  result.cteNames = info.cteNames;
  result.hasRecursiveCte = info.hasRecursiveCte;
  result.hasWindow = info.hasWindow;
  result.hasSetOperation = info.hasSetOperation;

  LanguageOptions opts;
  if (tryCompileAndPlan(source, dialect, catalog, opts, result)) {
    attachProvenance(result, info, source);
    return result;
  }

  // Resilient fallback for malformed SQL (e.g. trailing comma before FROM/WHERE).
  const std::string repaired = stripStrayCommasBeforeClause(root, source);
  if (!repaired.empty() &&
      tryCompileAndPlan(repaired, dialect, catalog, opts, result)) {
    attachProvenance(result, info, source);
    return result;
  }

  // Direct CST lowering fallback for DML (INSERT / UPDATE / DELETE).
  if (tryDirectDmlFromCst(root, source, dialect, info, result)) {
    attachProvenance(result, info, source);
    return result;
  }

  if (result.diagnostics.empty()) {
    result.diagnostics.push_back("no SELECT or DML statement lowered from CST");
  }
  return result;
}

CstToRelResult lowerCstToRel(Dialect dialect,
                             std::string_view source,
                             const CatalogSnapshot *catalog,
                             LanguageOptions options) {
  const auto parsed = cst::parseSqlCst(dialect, source, options);
  if (!parsed.green) {
    CstToRelResult fail;
    fail.plan.program.sourceDialect = dialect;
    fail.diagnostics.push_back("failed to parse SQL CST");
    return fail;
  }
  return lowerCstToRel(*parsed.green, source, dialect, catalog);
}

} // namespace quesail::sql::optimizer
