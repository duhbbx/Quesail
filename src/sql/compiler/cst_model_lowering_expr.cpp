// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::compiler::cst_model_detail {

std::string upperCopy(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

std::string stripIdentQuotes(std::string_view raw, bool *quoted) {
  if (quoted) *quoted = false;
  if (raw.size() >= 2) {
    const char head = raw.front();
    const char tail = raw.back();
    if ((head == '"' && tail == '"') ||
        (head == '`' && tail == '`') ||
        (head == '[' && tail == ']')) {
      if (quoted) *quoted = true;
      std::string out;
      out.reserve(raw.size() - 2);
      const std::string_view inner = raw.substr(1, raw.size() - 2);
      for (std::size_t i = 0; i < inner.size(); ++i) {
        if ((head == '"' || head == '`') && inner[i] == head &&
            i + 1 < inner.size() && inner[i + 1] == head) {
          out.push_back(head);
          ++i;
        } else {
          out.push_back(inner[i]);
        }
      }
      return out;
    }
  }
  return std::string(raw);
}

std::string canonicalCstIdent(Dialect dialect, std::string_view raw, bool *quoted) {
  bool isQuoted = false;
  std::string out = stripIdentQuotes(raw, &isQuoted);
  if (quoted) *quoted = isQuoted;
  if (!isQuoted && dialectParserTraits(dialect).unquotedIdentFoldsUpper) {
    return upperCopy(out);
  }
  return out;
}

std::string unescapeStringLiteral(std::string_view raw) {
  if (raw.size() >= 2 && raw.front() == '\'' && raw.back() == '\'') {
    std::string out;
    out.reserve(raw.size() - 2);
    const std::string_view inner = raw.substr(1, raw.size() - 2);
    for (std::size_t i = 0; i < inner.size(); ++i) {
      if (inner[i] == '\'' && i + 1 < inner.size() && inner[i + 1] == '\'') {
        out.push_back('\'');
        ++i;
      } else {
        out.push_back(inner[i]);
      }
    }
    return out;
  }
  return std::string(raw);
}

bool isIdentToken(const TokenSlice &t) noexcept {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

bool isIdentRef(cst::SyntaxRef ref) noexcept {
  if (!ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && (gt->tokenKind == TokenKind::Word || gt->tokenKind == TokenKind::Identifier);
}

bool isWordRef(cst::SyntaxRef ref, std::string_view upperW) noexcept {
  if (!ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && gt->tokenKind == TokenKind::Word && eqUpper(ref.text(), upperW);
}

bool isSymRef(cst::SyntaxRef ref, std::string_view sym) noexcept {
  if (!ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && gt->tokenKind == TokenKind::Symbol && ref.text() == sym;
}

bool isClauseBoundaryWord(std::string_view w) noexcept {
  return eqUpper(w, "SELECT") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "GROUP") || eqUpper(w, "HAVING") || eqUpper(w, "ORDER") ||
         eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") ||
         eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT") ||
         eqUpper(w, "WINDOW") || eqUpper(w, "RETURNING") || eqUpper(w, "VALUES") ||
         eqUpper(w, "SET") || eqUpper(w, "INTO");
}

bool isJoinStarterWord(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "NATURAL");
}

bool isSetOpWord(std::string_view w) noexcept {
  return eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT");
}

bool isTypeTerminatorWord(std::string_view w) noexcept {
  return eqUpper(w, "NOT") || eqUpper(w, "NULL") || eqUpper(w, "PRIMARY") ||
         eqUpper(w, "UNIQUE") || eqUpper(w, "DEFAULT") || eqUpper(w, "CHECK") ||
         eqUpper(w, "REFERENCES") || eqUpper(w, "CONSTRAINT") || eqUpper(w, "GENERATED") ||
         eqUpper(w, "COLLATE") || eqUpper(w, "AUTO_INCREMENT") || eqUpper(w, "COMMENT") ||
         eqUpper(w, "THEN") || eqUpper(w, "ELSE") || eqUpper(w, "END") ||
         eqUpper(w, "WHEN") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "AS") || eqUpper(w, "AND") || eqUpper(w, "OR") ||
         eqUpper(w, "ORDER") || eqUpper(w, "GROUP") || eqUpper(w, "HAVING") ||
         eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") ||
         eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT") ||
         eqUpper(w, "RETURNING") || eqUpper(w, "ON") || eqUpper(w, "USING");
}

void collectTokensFromRef(cst::SyntaxRef ref,
                          std::vector<TokenSlice> &out,
                          std::size_t baseOffset,
                          std::size_t depth) {
  if (!ref || depth > 96) return;
  if (ref.isToken()) {
    const auto k = ref.kind();
    if (k == cst::SyntaxKind::Semicolon || k == cst::SyntaxKind::EndOfFile) return;
    const auto *gt = ref.greenToken();
    if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
    const std::string_view txt = ref.text();
    if (!txt.empty()) {
      const auto r = ref.textRange();
      out.push_back({gt->tokenKind, txt, {baseOffset + r.begin, baseOffset + r.end}});
    }
    return;
  }
  for (const auto child : ref.children()) {
    collectTokensFromRef(child, out, baseOffset, depth + 1);
  }
}

std::vector<TokenSlice> extractBalancedParens(TokenCursor &cur) {
  std::vector<TokenSlice> out;
  if (!cur.eatSym("(")) return out;
  int depth = 1;
  while (!cur.eof() && depth > 0) {
    const auto tok = cur.take();
    if (tok.kind == TokenKind::Symbol && tok.text == "(") {
      ++depth;
      out.push_back(tok);
    } else if (tok.kind == TokenKind::Symbol && tok.text == ")") {
      --depth;
      if (depth > 0) out.push_back(tok);
    } else {
      out.push_back(tok);
    }
  }
  return out;
}

std::vector<std::vector<TokenSlice>> splitTopLevelCommas(const std::vector<TokenSlice> &tokens,
                                                         std::size_t startIdx) {
  std::vector<std::vector<TokenSlice>> parts;
  std::vector<TokenSlice> current;
  int depth = 0;
  for (std::size_t i = startIdx; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++depth;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && depth > 0) --depth;
    else if (depth == 0 && t.kind == TokenKind::Symbol && t.text == ",") {
      if (!current.empty()) parts.push_back(std::move(current));
      current.clear();
      continue;
    }
    current.push_back(t);
  }
  if (!current.empty()) parts.push_back(std::move(current));
  return parts;
}

void readQualifiedNameRef(cst::QualifiedNameRef qn,
                          std::vector<std::string> &parts,
                          std::vector<bool> &quoted,
                          bool &hasTrailingStar) {
  hasTrailingStar = false;
  for (const auto child : qn.children()) {
    if (!child.isToken()) continue;
    if (isSymRef(child, ".")) continue;
    if (isSymRef(child, "*")) {
      hasTrailingStar = true;
      break;
    }
    if (isIdentRef(child)) {
      bool q = false;
      parts.push_back(stripIdentQuotes(child.text(), &q));
      quoted.push_back(q);
    }
  }
}

std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> parseTypeSpec(TokenCursor &cur) {
  if (cur.eof() || !isIdentToken(cur.peek())) return {};
  auto spec = std::make_shared<BasicTypeSpec<std::vector<std::string>>>();
  spec->origin = cur.peek().range;

  bool quoted = false;
  spec->name.push_back(stripIdentQuotes(cur.peek().text, &quoted));
  spec->nameQuoted.push_back(quoted);
  cur.take();
  while (cur.eatSym(".") && isIdentToken(cur.peek())) {
    bool pq = false;
    spec->name.push_back(stripIdentQuotes(cur.peek().text, &pq));
    spec->nameQuoted.push_back(pq);
    spec->origin.end = cur.peek().range.end;
    cur.take();
  }

  if (spec->name.size() == 1 && !spec->nameQuoted.front()) {
    const std::string lead = upperCopy(spec->name.front());
    if (lead == "DOUBLE" && cur.atWord("PRECISION")) {
      spec->name.push_back("PRECISION");
      spec->nameQuoted.push_back(false);
      spec->origin.end = cur.take().range.end;
    } else if ((lead == "CHARACTER" || lead == "CHAR") && cur.atWord("VARYING")) {
      spec->name.push_back("VARYING");
      spec->nameQuoted.push_back(false);
      spec->origin.end = cur.take().range.end;
    } else if ((lead == "TIMESTAMP" || lead == "TIME") &&
               (cur.atWord("WITH") || cur.atWord("WITHOUT")) &&
               cur.atWord("TIME", 1) && cur.atWord("ZONE", 2)) {
      spec->modifiers.push_back(upperCopy(cur.take().text));
      spec->modifiers.push_back(upperCopy(cur.take().text));
      spec->modifiers.push_back(upperCopy(cur.take().text));
      spec->origin.end = cur.previous().range.end;
    }
  }

  if (cur.atSym("(")) {
    const auto args = extractBalancedParens(cur);
    for (const auto &part : splitTopLevelCommas(args)) {
      if (part.empty()) continue;
      TypeArgument arg;
      arg.kind = part.front().kind;
      arg.value = std::string(part.front().text);
      spec->arguments.push_back(std::move(arg));
    }
    spec->origin.end = cur.previous().range.end;
  }

  while (cur.eatSym("[")) {
    cur.eatSym("]");
    ++spec->arrayDimensions;
    spec->origin.end = cur.previous().range.end;
  }
  return spec;
}

SourceRange ModelLoweringCtx::shiftedRange(cst::SyntaxRef ref) const noexcept {
  if (ref.isToken()) {
    const auto r = ref.textRange();
    return {baseOffset + r.begin, baseOffset + r.end};
  }
  const auto ft = ref.firstToken();
  const auto lt = ref.lastToken();
  if (ft && lt) {
    return {baseOffset + ft.textRange().begin, baseOffset + lt.textRange().end};
  }
  const auto r = ref.fullRange();
  return {baseOffset + r.begin, baseOffset + r.end};
}

SourceRange ModelLoweringCtx::shiftedSpan(std::size_t begin, std::size_t end) const noexcept {
  return {baseOffset + begin, baseOffset + end};
}

ExprId ModelLoweringCtx::addExpr(ModelStatement &q, ModelExpression e) {
  if (q.expressions.empty()) q.expressions.emplace_back();
  q.expressions.push_back(std::move(e));
  return static_cast<ExprId>(q.expressions.size() - 1);
}

ExprId ModelLoweringCtx::addExpr(QueryId qid, ModelExpression e) {
  return addExpr(program.queries[qid - 1], std::move(e));
}

namespace {

bool isSkippableChild(cst::SyntaxRef c) noexcept {
  if (!c) return true;
  if (c.isMissing()) return true;
  if (c.kind() == cst::SyntaxKind::Semicolon || c.kind() == cst::SyntaxKind::EndOfFile) {
    return true;
  }
  if (c.isToken()) {
    const auto *gt = c.greenToken();
    return !gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End;
  }
  return false;
}

SmallRefVec<16> collectChildren(cst::SyntaxRef node) {
  SmallRefVec<16> out;
  if (!node.isNode()) return out;
  for (const auto c : node.children()) {
    if (!isSkippableChild(c)) out.push_back(c);
  }
  return out;
}

} // namespace

ExprId ModelLoweringCtx::lowerBinaryExprRef(QueryId qid,
                                            cst::BinaryExprRef bin,
                                            const CteMap &ctes,
                                            const std::vector<ScopeFrame> &outerFrames,
                                            int depth) {
  const auto kids = collectChildren(bin);
  if (kids.empty()) return 0;
  const ExprId lhs = lowerExprRef(qid, kids[0], ctes, outerFrames, depth + 1);
  if (!lhs || kids.size() < 2) return lhs;

  std::size_t idx = 1;
  const auto opOriginStart = program.queries[qid - 1].expressions[lhs].origin.begin;

  // Postfix :: type cast
  if (isSymRef(kids[idx], "::")) {
    std::vector<TokenSlice> typeToks;
    for (std::size_t i = idx + 1; i < kids.size(); ++i) {
      collectTokensFromRef(kids[i], typeToks, baseOffset);
    }
    TokenCursor tc{typeToks, 0};
    auto spec = parseTypeSpec(tc);
    if (!spec) return lhs;
    ModelExpression e;
    e.kind = ModelExprKind::Cast;
    e.origin = {opOriginStart, spec->origin.end};
    e.operands = {lhs};
    e.castType = std::move(spec);
    return addExpr(qid, std::move(e));
  }

  // Postfix COLLATE <name>
  if (isWordRef(kids[idx], "COLLATE")) {
    const auto spec = dialectSpecFor(dialect);
    if (!spec.isFamily(DialectFamily::Postgres) && !spec.isFamily(DialectFamily::MySql) &&
        !spec.isFamily(DialectFamily::Sqlite) && !spec.isFamily(DialectFamily::SqlServer)) {
      hadUnsupportedFeature = true;
      return 0;
    }
    if (idx + 1 >= kids.size()) { hadUnsupportedFeature = true; return 0; }
    ModelExpression e;
    e.kind = ModelExprKind::Collate;
    if (auto qn = kids[idx + 1].as<cst::QualifiedNameRef>()) {
      std::vector<bool> quoted;
      bool star = false;
      readQualifiedNameRef(*qn, e.name, quoted, star);
      e.nameQuoted = std::move(quoted);
    } else if (kids[idx + 1].isToken() &&
               (isIdentRef(kids[idx + 1]) ||
                kids[idx + 1].greenToken()->tokenKind == TokenKind::String)) {
      bool q = false;
      const std::string raw = kids[idx + 1].greenToken()->tokenKind == TokenKind::String
                                  ? unescapeStringLiteral(kids[idx + 1].text())
                                  : stripIdentQuotes(kids[idx + 1].text(), &q);
      if (kids[idx + 1].greenToken()->tokenKind == TokenKind::String) q = true;
      e.name.push_back(raw);
      e.nameQuoted.push_back(q);
    } else {
      hadUnsupportedFeature = true;
      return 0;
    }
    if (e.name.empty()) { hadUnsupportedFeature = true; return 0; }
    e.origin = {opOriginStart, shiftedRange(kids[idx + 1]).end};
    e.operands = {lhs};
    return addExpr(qid, std::move(e));
  }

  // AT LOCAL | AT TIME ZONE <rhs>
  if (isWordRef(kids[idx], "AT")) {
    if (featureStatus(dialect, {}, SqlFeature::AtTimeZone) != FeatureStatus::Available) {
      hadUnsupportedFeature = true;
      return 0;
    }
    if (idx + 1 < kids.size() && isWordRef(kids[idx + 1], "LOCAL")) {
      ModelExpression e;
      e.kind = ModelExprKind::AtTimeZone;
      e.value = "AT LOCAL";
      e.origin = {opOriginStart, shiftedRange(kids[idx + 1]).end};
      e.operands = {lhs};
      return addExpr(qid, std::move(e));
    }
    if (idx + 3 < kids.size() && isWordRef(kids[idx + 1], "TIME") &&
        isWordRef(kids[idx + 2], "ZONE")) {
      const ExprId rhs = lowerExprRef(qid, kids[idx + 3], ctes, outerFrames, depth + 1);
      if (!rhs) { hadUnsupportedFeature = true; return 0; }
      ModelExpression e;
      e.kind = ModelExprKind::AtTimeZone;
      e.value = "AT TIME ZONE";
      e.origin = {opOriginStart, program.queries[qid - 1].expressions[rhs].origin.end};
      e.operands = {lhs, rhs};
      return addExpr(qid, std::move(e));
    }
    hadUnsupportedFeature = true;
    return 0;
  }

  // IS [NOT] NULL | TRUE | FALSE | DISTINCT FROM <rhs>
  if (isWordRef(kids[idx], "IS")) {
    ++idx;
    bool neg = false;
    if (idx < kids.size() && isWordRef(kids[idx], "NOT")) {
      neg = true;
      ++idx;
    }
    if (idx < kids.size() && isWordRef(kids[idx], "NULL")) {
      ModelExpression e;
      e.kind = ModelExprKind::IsNull;
      e.value = neg ? "IS NOT NULL" : "IS NULL";
      e.origin = {opOriginStart, shiftedRange(kids[idx]).end};
      e.operands = {lhs};
      return addExpr(qid, std::move(e));
    }
    if (idx < kids.size() && (isWordRef(kids[idx], "TRUE") || isWordRef(kids[idx], "FALSE"))) {
      const bool val = isWordRef(kids[idx], "TRUE");
      ModelExpression e;
      e.kind = ModelExprKind::TruthTest;
      e.value = std::string(neg ? "IS NOT " : "IS ") + (val ? "TRUE" : "FALSE");
      e.origin = {opOriginStart, shiftedRange(kids[idx]).end};
      e.operands = {lhs};
      return addExpr(qid, std::move(e));
    }
    if (idx < kids.size() && isWordRef(kids[idx], "DISTINCT")) {
      ++idx;
      if (idx < kids.size() && isWordRef(kids[idx], "FROM")) ++idx;
      if (idx < kids.size()) {
        const ExprId rhs = lowerExprRef(qid, kids[idx], ctes, outerFrames, depth + 1);
        if (rhs) {
          ModelExpression e;
          e.kind = ModelExprKind::Binary;
          e.value = neg ? "IS NOT DISTINCT FROM" : "IS DISTINCT FROM";
          e.origin = {opOriginStart, program.queries[qid - 1].expressions[rhs].origin.end};
          e.operands = {lhs, rhs};
          return addExpr(qid, std::move(e));
        }
      }
    }
    hadUnsupportedFeature = true;
    return 0;
  }

  bool negated = false;
  if (idx + 1 < kids.size() && isWordRef(kids[idx], "NOT") &&
      (isWordRef(kids[idx + 1], "IN") || isWordRef(kids[idx + 1], "BETWEEN") ||
       isWordRef(kids[idx + 1], "LIKE") || isWordRef(kids[idx + 1], "ILIKE") ||
       isWordRef(kids[idx + 1], "GLOB") || isWordRef(kids[idx + 1], "SIMILAR"))) {
    negated = true;
    ++idx;
  }

  // [NOT] IN (...)
  if (isWordRef(kids[idx], "IN")) {
    ++idx;
    ModelExpression e;
    e.kind = ModelExprKind::In;
    e.value = negated ? "NOT IN" : "IN";
    e.operands.push_back(lhs);
    if (idx < kids.size()) {
      const auto rhsNode = kids[idx];
      if (auto sub = rhsNode.as<cst::SubqueryExprRef>()) {
        const auto frames = snapshotFrames(outerFrames, program.queries[qid - 1]);
        e.query = lowerSubqueryExprRef(*sub, ctes, frames, depth + 1);
      } else if (rhsNode.kind() == cst::SyntaxKind::ParenthesizedGroup) {
        for (const auto item : rhsNode.children()) {
          if (isSkippableChild(item) || isSymRef(item, "(") ||
              isSymRef(item, ")") || isSymRef(item, ",")) {
            continue;
          }
          if (const ExprId aid = lowerExprRef(qid, item, ctes, outerFrames, depth + 1)) {
            e.operands.push_back(aid);
          }
        }
      } else {
        // Non-parenthesized IN RHS (e.g. SQLite table/function IN form) falls back to legacy.
        hadUnsupportedFeature = true;
        return 0;
      }
    }
    e.origin = {opOriginStart, shiftedRange(bin).end};
    return addExpr(qid, std::move(e));
  }

  // [NOT] BETWEEN low AND high
  if (isWordRef(kids[idx], "BETWEEN")) {
    ++idx;
    const ExprId low = idx < kids.size()
                           ? lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)
                           : 0;
    if (idx < kids.size() && isWordRef(kids[idx], "AND")) ++idx;
    const ExprId high = idx < kids.size()
                            ? lowerExprRef(qid, kids[idx], ctes, outerFrames, depth + 1)
                            : 0;
    if (low && high) {
      ModelExpression e;
      e.kind = ModelExprKind::Between;
      e.value = negated ? "NOT BETWEEN" : "BETWEEN";
      e.origin = {opOriginStart, program.queries[qid - 1].expressions[high].origin.end};
      e.operands = {lhs, low, high};
      return addExpr(qid, std::move(e));
    }
    return lhs;
  }

  // [NOT] SIMILAR TO / LIKE / ILIKE [ESCAPE <esc>] or standard binary operator
  std::string op;
  bool isPatternOp = false;
  if (idx + 1 < kids.size() && isWordRef(kids[idx], "SIMILAR") && isWordRef(kids[idx + 1], "TO")) {
    const auto spec = dialectSpecFor(dialect);
    if (!spec.supportsSimilarTo || !spec.isFamily(DialectFamily::Postgres)) {
      hadUnsupportedFeature = true;
      return 0;
    }
    op = negated ? "NOT SIMILAR TO" : "SIMILAR TO";
    isPatternOp = true;
    idx += 2;
  } else {
    if (kids[idx].isToken()) {
      const auto *gt = kids[idx].greenToken();
      if (gt && gt->tokenKind == TokenKind::Word) {
        op = std::string(negated ? "NOT " : "") + upperCopy(kids[idx].text());
        isPatternOp = (eqUpper(kids[idx].text(), "LIKE") || eqUpper(kids[idx].text(), "ILIKE"));
      } else {
        op = std::string(kids[idx].text());
      }
    }
    ++idx;
  }
  if (idx >= kids.size()) return lhs;
  const ExprId rhs = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  if (!rhs) return lhs;
  ExprId esc = 0;
  if (isPatternOp && idx < kids.size() && isWordRef(kids[idx], "ESCAPE")) {
    ++idx;
    if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
    esc = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
    if (!esc) { hadUnsupportedFeature = true; return 0; }
  }
  ModelExpression e;
  e.kind = esc ? ModelExprKind::LikeEscape : ModelExprKind::Binary;
  e.value = std::move(op);
  e.origin = {opOriginStart, program.queries[qid - 1].expressions[esc ? esc : rhs].origin.end};
  e.operands = esc ? std::vector<ExprId>{lhs, rhs, esc} : std::vector<ExprId>{lhs, rhs};
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerUnaryExprRef(QueryId qid,
                                           cst::UnaryExprRef un,
                                           const CteMap &ctes,
                                           const std::vector<ScopeFrame> &outerFrames,
                                           int depth) {
  const auto kids = collectChildren(un);
  if (kids.size() < 2) return 0;
  const auto opTok = kids[0];
  const auto operandNode = kids[1];

  if (isWordRef(opTok, "INTERVAL")) {
    return lowerIntervalRef(qid, un, ctes, outerFrames, depth);
  }

  if (isWordRef(opTok, "EXISTS")) {
    QueryId subId = 0;
    if (auto sub = operandNode.as<cst::SubqueryExprRef>()) {
      const auto frames = snapshotFrames(outerFrames, program.queries[qid - 1]);
      subId = lowerSubqueryExprRef(*sub, ctes, frames, depth + 1);
    }
    ModelExpression e;
    e.kind = ModelExprKind::Exists;
    e.origin = shiftedRange(un);
    e.query = subId;
    return addExpr(qid, std::move(e));
  }

  const ExprId operand = lowerExprRef(qid, operandNode, ctes, outerFrames, depth + 1);
  if (!operand) return 0;
  ModelExpression e;
  e.kind = ModelExprKind::Unary;
  e.value = isWordRef(opTok, "NOT") ? "NOT" : std::string(opTok.text());
  e.origin = {shiftedRange(opTok).begin, program.queries[qid - 1].expressions[operand].origin.end};
  e.operands = {operand};
  return addExpr(qid, std::move(e));
}

namespace {

IntervalField parseIntervalFieldWord(std::string_view text) noexcept {
  if (eqUpper(text, "YEAR") || eqUpper(text, "YEARS")) return IntervalField::Year;
  if (eqUpper(text, "MONTH") || eqUpper(text, "MONTHS")) return IntervalField::Month;
  if (eqUpper(text, "DAY") || eqUpper(text, "DAYS")) return IntervalField::Day;
  if (eqUpper(text, "HOUR") || eqUpper(text, "HOURS")) return IntervalField::Hour;
  if (eqUpper(text, "MINUTE") || eqUpper(text, "MINUTES")) return IntervalField::Minute;
  if (eqUpper(text, "SECOND") || eqUpper(text, "SECONDS")) return IntervalField::Second;
  return IntervalField::None;
}

IntervalUnit parseMySqlIntervalUnitWord(std::string_view text) noexcept {
  if (eqUpper(text, "YEAR")) return IntervalUnit::Year;
  if (eqUpper(text, "QUARTER")) return IntervalUnit::Quarter;
  if (eqUpper(text, "MONTH")) return IntervalUnit::Month;
  if (eqUpper(text, "WEEK")) return IntervalUnit::Week;
  if (eqUpper(text, "DAY")) return IntervalUnit::Day;
  if (eqUpper(text, "HOUR")) return IntervalUnit::Hour;
  if (eqUpper(text, "MINUTE")) return IntervalUnit::Minute;
  if (eqUpper(text, "SECOND")) return IntervalUnit::Second;
  if (eqUpper(text, "MICROSECOND")) return IntervalUnit::Microsecond;
  if (eqUpper(text, "YEAR_MONTH")) return IntervalUnit::YearMonth;
  if (eqUpper(text, "DAY_HOUR")) return IntervalUnit::DayHour;
  if (eqUpper(text, "DAY_MINUTE")) return IntervalUnit::DayMinute;
  if (eqUpper(text, "DAY_SECOND")) return IntervalUnit::DaySecond;
  if (eqUpper(text, "HOUR_MINUTE")) return IntervalUnit::HourMinute;
  if (eqUpper(text, "HOUR_SECOND")) return IntervalUnit::HourSecond;
  if (eqUpper(text, "MINUTE_SECOND")) return IntervalUnit::MinuteSecond;
  if (eqUpper(text, "DAY_MICROSECOND")) return IntervalUnit::DayMicrosecond;
  if (eqUpper(text, "HOUR_MICROSECOND")) return IntervalUnit::HourMicrosecond;
  if (eqUpper(text, "MINUTE_MICROSECOND")) return IntervalUnit::MinuteMicrosecond;
  if (eqUpper(text, "SECOND_MICROSECOND")) return IntervalUnit::SecondMicrosecond;
  return IntervalUnit::None;
}

} // namespace

ExprId ModelLoweringCtx::lowerIntervalRef(QueryId qid,
                                          cst::UnaryExprRef un,
                                          const CteMap &ctes,
                                          const std::vector<ScopeFrame> &outerFrames,
                                          int depth) {
  const auto kids = collectChildren(un);
  if (kids.size() < 2) {
    hadUnsupportedFeature = true;
    return 0;
  }
  const auto tt = dialectTemporalTraits(dialect);
  const bool isMySql = dialectSpecFor(dialect).isFamily(DialectFamily::MySql);
  if (!isMySql && !tt.supportsStandardIntervalSpec) {
    hadUnsupportedFeature = true;
    return 0;
  }
  ModelExpression e;
  e.kind = ModelExprKind::Interval;
  e.origin = shiftedRange(un);
  IntervalSpec spec;
  std::size_t idx = 1;
  if (isMySql) {
    const ExprId val = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
    if (!val || idx >= kids.size()) {
      hadUnsupportedFeature = true;
      return 0;
    }
    spec.mysqlUnit = parseMySqlIntervalUnitWord(kids[idx].text());
    if (spec.mysqlUnit == IntervalUnit::None) {
      hadUnsupportedFeature = true;
      return 0;
    }
    e.operands.push_back(val);
    e.interval = std::make_shared<const IntervalSpec>(std::move(spec));
    return addExpr(qid, std::move(e));
  }
  bool negative = false;
  if (idx < kids.size() && (isSymRef(kids[idx], "-") || isSymRef(kids[idx], "+"))) {
    negative = isSymRef(kids[idx], "-");
    ++idx;
  }
  if (idx >= kids.size() || !kids[idx].isToken() ||
      kids[idx].greenToken()->tokenKind != TokenKind::String) {
    hadUnsupportedFeature = true;
    return 0;
  }
  e.value = unescapeStringLiteral(kids[idx++].text());
  if (negative) {
    if (!e.value.empty() && e.value.front() == '-') e.value.erase(0, 1);
    else if (!e.value.empty() && e.value.front() == '+') e.value.front() = '-';
    else e.value.insert(e.value.begin(), '-');
  }
  if (idx < kids.size() && kids[idx].isToken() &&
      kids[idx].greenToken()->tokenKind == TokenKind::Word) {
    spec.leading = parseIntervalFieldWord(kids[idx].text());
    if (spec.leading != IntervalField::None) {
      ++idx;
      if (idx + 1 < kids.size() && isWordRef(kids[idx], "TO")) {
        ++idx;
        spec.trailing = parseIntervalFieldWord(kids[idx++].text());
      }
    }
  }
  if (!validateIntervalSpec(spec, dialect).empty()) {
    hadUnsupportedFeature = true;
    return 0;
  }
  e.interval = std::make_shared<const IntervalSpec>(std::move(spec));
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerExtractRef(QueryId qid,
                                         cst::FunctionCallRef fn,
                                         const CteMap &ctes,
                                         const std::vector<ScopeFrame> &outerFrames,
                                         int depth) {
  const auto st = syntaxDialectTraits(dialect);
  if (st.isSqlServer || st.isSqlite) {
    hadUnsupportedFeature = true;
    return 0;
  }
  const auto argList = fn.argumentList();
  if (!argList) { hadUnsupportedFeature = true; return 0; }
  const auto kids = collectChildren(argList);
  std::size_t idx = 0;
  if (idx < kids.size() && isSymRef(kids[idx], "(")) ++idx;
  if (idx >= kids.size() || !kids[idx].isToken()) { hadUnsupportedFeature = true; return 0; }
  std::string fieldName = kids[idx].greenToken()->tokenKind == TokenKind::String
                              ? upperCopy(unescapeStringLiteral(kids[idx].text()))
                              : upperCopy(kids[idx].text());
  ++idx;
  if (!validExtractField(fieldName, dialect)) { hadUnsupportedFeature = true; return 0; }
  if (idx >= kids.size() || !isWordRef(kids[idx], "FROM")) { hadUnsupportedFeature = true; return 0; }
  ++idx;
  if (idx >= kids.size() || isSymRef(kids[idx], ")")) { hadUnsupportedFeature = true; return 0; }
  const ExprId val = lowerExprRef(qid, kids[idx], ctes, outerFrames, depth + 1);
  if (!val) { hadUnsupportedFeature = true; return 0; }
  ModelExpression e;
  e.kind = ModelExprKind::Extract;
  e.origin = shiftedRange(fn);
  e.value = std::move(fieldName);
  e.operands = {val};
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerSubstringRef(QueryId qid,
                                           cst::FunctionCallRef fn,
                                           const CteMap &ctes,
                                           const std::vector<ScopeFrame> &outerFrames,
                                           int depth) {
  const auto argList = fn.argumentList();
  if (!argList) return 0;
  const auto kids = collectChildren(argList);
  std::size_t idx = 0;
  if (idx < kids.size() && isSymRef(kids[idx], "(")) ++idx;
  if (idx >= kids.size() || isSymRef(kids[idx], ")")) return 0;
  bool hasFromFor = false;
  for (std::size_t k = idx; k < kids.size(); ++k) {
    if (isWordRef(kids[k], "FROM") || isWordRef(kids[k], "FOR")) { hasFromFor = true; break; }
  }
  if (!hasFromFor) return 0; // caller handles comma-form as normal Call
  const ExprId src = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  if (!src) { hadUnsupportedFeature = true; return 0; }
  ExprId start = 0, count = 0;
  while (idx < kids.size() && !isSymRef(kids[idx], ")")) {
    if (isWordRef(kids[idx], "FROM")) {
      ++idx;
      if (idx < kids.size()) start = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
    } else if (isWordRef(kids[idx], "FOR")) {
      ++idx;
      if (idx < kids.size()) count = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
    } else {
      hadUnsupportedFeature = true;
      return 0;
    }
  }
  if (!start && !count) { hadUnsupportedFeature = true; return 0; }
  ModelExpression e;
  e.kind = ModelExprKind::PostgresSubstring;
  e.origin = shiftedRange(fn);
  e.value = (start && count) ? "FROM FOR" : (start ? "FROM" : "FOR");
  e.name = {"substring"};
  e.nameQuoted = {false};
  e.operands.push_back(src);
  if (start) e.operands.push_back(start);
  if (count) e.operands.push_back(count);
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerTrimRef(QueryId qid,
                                      cst::FunctionCallRef fn,
                                      const CteMap &ctes,
                                      const std::vector<ScopeFrame> &outerFrames,
                                      int depth) {
  const auto argList = fn.argumentList();
  if (!argList) { hadUnsupportedFeature = true; return 0; }
  const auto kids = collectChildren(argList);
  std::size_t idx = 0;
  if (idx < kids.size() && isSymRef(kids[idx], "(")) ++idx;
  std::string dir = "BOTH";
  bool explicitDir = false;
  if (idx < kids.size() && (isWordRef(kids[idx], "LEADING") ||
                            isWordRef(kids[idx], "TRAILING") ||
                            isWordRef(kids[idx], "BOTH"))) {
    dir = upperCopy(kids[idx++].text());
    explicitDir = true;
  }
  ExprId first = 0, chars = 0, input = 0;
  if (idx < kids.size() && !isWordRef(kids[idx], "FROM") && !isSymRef(kids[idx], ")")) {
    first = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  }
  if (idx < kids.size() && isWordRef(kids[idx], "FROM")) {
    ++idx;
    chars = first;
    if (idx < kids.size() && !isSymRef(kids[idx], ")")) {
      input = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
    }
  } else {
    if (explicitDir) { hadUnsupportedFeature = true; return 0; }
    input = first;
    if (idx < kids.size() && isSymRef(kids[idx], ",")) {
      ++idx;
      if (idx < kids.size() && !isSymRef(kids[idx], ")")) {
        chars = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
      }
    }
  }
  if (!input) { hadUnsupportedFeature = true; return 0; }
  ModelExpression e;
  e.kind = ModelExprKind::SqlTrim;
  e.origin = shiftedRange(fn);
  e.value = std::move(dir);
  e.operands.push_back(input);
  if (chars) e.operands.push_back(chars);
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerPositionRef(QueryId qid,
                                          cst::FunctionCallRef fn,
                                          const CteMap &ctes,
                                          const std::vector<ScopeFrame> &outerFrames,
                                          int depth) {
  const auto argList = fn.argumentList();
  if (!argList) { hadUnsupportedFeature = true; return 0; }
  const auto kids = collectChildren(argList);
  std::size_t idx = 0;
  if (idx < kids.size() && isSymRef(kids[idx], "(")) ++idx;
  if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
  const ExprId needle = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  if (!needle || idx >= kids.size() || !isWordRef(kids[idx], "IN")) {
    hadUnsupportedFeature = true;
    return 0;
  }
  ++idx;
  if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
  const ExprId haystack = lowerExprRef(qid, kids[idx], ctes, outerFrames, depth + 1);
  if (!haystack) { hadUnsupportedFeature = true; return 0; }
  ModelExpression e;
  e.kind = ModelExprKind::Call;
  e.origin = shiftedRange(fn);
  e.name = {"POSITION"};
  e.nameQuoted = {false};
  e.value = "POSITION";
  e.operands = {needle, haystack};
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerOverlayRef(QueryId qid,
                                         cst::FunctionCallRef fn,
                                         const CteMap &ctes,
                                         const std::vector<ScopeFrame> &outerFrames,
                                         int depth) {
  const auto argList = fn.argumentList();
  if (!argList) { hadUnsupportedFeature = true; return 0; }
  const auto kids = collectChildren(argList);
  std::size_t idx = 0;
  if (idx < kids.size() && isSymRef(kids[idx], "(")) ++idx;
  if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
  const ExprId src = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  if (!src || idx >= kids.size() || !isWordRef(kids[idx], "PLACING")) {
    hadUnsupportedFeature = true;
    return 0;
  }
  ++idx;
  if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
  const ExprId repl = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  if (!repl || idx >= kids.size() || !isWordRef(kids[idx], "FROM")) {
    hadUnsupportedFeature = true;
    return 0;
  }
  ++idx;
  if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
  const ExprId start = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
  if (!start) { hadUnsupportedFeature = true; return 0; }
  ModelExpression e;
  e.kind = ModelExprKind::Call;
  e.origin = shiftedRange(fn);
  e.name = {"OVERLAY"};
  e.nameQuoted = {false};
  e.value = "OVERLAY";
  e.operands = {src, repl, start};
  if (idx < kids.size() && isWordRef(kids[idx], "FOR")) {
    ++idx;
    if (idx >= kids.size()) { hadUnsupportedFeature = true; return 0; }
    const ExprId len = lowerExprRef(qid, kids[idx], ctes, outerFrames, depth + 1);
    if (!len) { hadUnsupportedFeature = true; return 0; }
    e.operands.push_back(len);
  }
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerExprTokens(QueryId qid, const std::vector<TokenSlice> &toks) {
  if (toks.empty()) return 0;
  std::string sql = "SELECT ";
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (i > 0) sql.push_back(' ');
    sql.append(toks[i].text);
  }
  const auto parsed = cst::parseSqlCst(dialect, sql, {}, nullptr);
  if (!parsed.green || !parsed.diagnostics.empty()) return 0;
  const auto root = cst::ScriptRef::root(parsed.green.get(), sql);
  for (const auto st : root.statements()) {
    for (const auto ch : st.children()) {
      if (ch.kind() != cst::SyntaxKind::SelectClause) continue;
      if (auto items = cst::SelectClauseRef(ch).itemList()) {
        for (const auto item : items.childrenAs<cst::SelectItemRef>()) {
          const auto kids = directChildren(item);
          if (!kids.empty()) {
            const std::size_t savedOffset = baseOffset;
            baseOffset = 0;
            const ExprId eid = lowerExprRef(qid, kids[0], {}, {}, 1);
            baseOffset = savedOffset;
            return eid;
          }
        }
      }
    }
  }
  return 0;
}

ExprId ModelLoweringCtx::lowerFunctionCallRef(QueryId qid,
                                              cst::FunctionCallRef fn,
                                              const CteMap &ctes,
                                              const std::vector<ScopeFrame> &outerFrames,
                                              int depth) {
  // Unwrap nested FunctionCall wrappers emitted by main Parser for OVER / FILTER / WITHIN GROUP.
  SmallRefVec<16> fnLayers;
  cst::FunctionCallRef baseFn = fn;
  for (int guard = 0; guard < 8; ++guard) {
    fnLayers.push_back(baseFn);
    cst::SyntaxRef first;
    for (const auto c : baseFn.children()) {
      if (!isSkippableChild(c)) { first = c; break; }
    }
    if (first && first.kind() == cst::SyntaxKind::FunctionCall) {
      baseFn = cst::FunctionCallRef(first);
      continue;
    }
    break;
  }
  fn = baseFn;
  std::vector<std::string> parts;
  std::vector<bool> partQuoted;
  SourceRange nameRange{};
  for (const auto c : fn.children()) {
    if (isSkippableChild(c)) continue;
    if (auto qn = c.as<cst::QualifiedNameRef>()) {
      bool star = false;
      readQualifiedNameRef(*qn, parts, partQuoted, star);
      nameRange = shiftedRange(*qn);
      break;
    }
    if (isIdentRef(c)) {
      bool q = false;
      parts.push_back(stripIdentQuotes(c.text(), &q));
      partQuoted.push_back(q);
      nameRange = shiftedRange(c);
      break;
    }
    break;
  }
  if (parts.empty()) return 0;

  const auto argList = fn.argumentList();
  // CAST(expr AS type)
  if (parts.size() == 1 && !partQuoted.front() && eqUpper(parts.front(), "CAST") && argList) {
    const auto argKids = collectChildren(argList);
    std::size_t idx = 0;
    if (idx < argKids.size() && isSymRef(argKids[idx], "(")) ++idx;
    if (idx >= argKids.size()) return 0;
    const ExprId valId = lowerExprRef(qid, argKids[idx++], ctes, outerFrames, depth + 1);
    if (idx < argKids.size() && isWordRef(argKids[idx], "AS")) ++idx;
    std::vector<TokenSlice> typeToks;
    while (idx < argKids.size() && !isSymRef(argKids[idx], ")")) {
      collectTokensFromRef(argKids[idx++], typeToks, baseOffset);
    }
    TokenCursor tc{typeToks, 0};
    auto spec = parseTypeSpec(tc);
    if (!valId || !spec) return 0;
    ModelExpression e;
    e.kind = ModelExprKind::Cast;
    e.origin = {nameRange.begin, shiftedRange(fn).end};
    e.operands = {valId};
    e.castType = std::move(spec);
    return addExpr(qid, std::move(e));
  }
  if (parts.size() == 1 && !partQuoted.front() && eqUpper(parts.front(), "EXTRACT") && argList) {
    return lowerExtractRef(qid, fn, ctes, outerFrames, depth);
  }
  if (parts.size() == 1 && !partQuoted.front() && eqUpper(parts.front(), "SUBSTRING") && argList) {
    if (const ExprId sub = lowerSubstringRef(qid, fn, ctes, outerFrames, depth)) return sub;
    if (hadUnsupportedFeature) return 0;
  }
  if (parts.size() == 1 && !partQuoted.front() && eqUpper(parts.front(), "TRIM") && argList) {
    return lowerTrimRef(qid, fn, ctes, outerFrames, depth);
  }
  if (parts.size() == 1 && !partQuoted.front() && eqUpper(parts.front(), "POSITION") && argList) {
    return lowerPositionRef(qid, fn, ctes, outerFrames, depth);
  }
  if (parts.size() == 1 && !partQuoted.front() && eqUpper(parts.front(), "OVERLAY") && argList) {
    return lowerOverlayRef(qid, fn, ctes, outerFrames, depth);
  }

  ModelExpression call;
  call.kind = ModelExprKind::Call;
  call.name = std::move(parts);
  call.nameQuoted = std::move(partQuoted);
  call.value = call.name.back();
  call.origin = {nameRange.begin, argList ? shiftedRange(argList).end : shiftedRange(fn).end};

  if (argList) {
    const auto argKids = collectChildren(argList);
    bool checkedMod = false;
    for (const auto c : argKids) {
      if (isSymRef(c, "(") || isSymRef(c, ")") || isSymRef(c, ",")) continue;
      if (c.kind() == cst::SyntaxKind::OrderByClause || isWordRef(c, "ORDER")) {
        hadUnsupportedFeature = true;
        return 0;
      }
      if (!checkedMod) {
        checkedMod = true;
        if (isWordRef(c, "DISTINCT")) { call.distinct = true; continue; }
        if (isWordRef(c, "ALL")) { continue; }
      }
      if (const ExprId aid = lowerExprRef(qid, c, ctes, outerFrames, depth + 1)) {
        call.operands.push_back(aid);
      }
    }
  }

  ExprId callId = addExpr(qid, std::move(call));
  // Optional ordered-set aggregate WITHIN GROUP, FILTER (WHERE ...), and OVER (...)
  // across innermost -> outermost FunctionCall layers.
  auto applyFilterKids = [&](const SmallRefVec<16> &fk, std::size_t fi) -> bool {
    if (fi >= fk.size() || !isWordRef(fk[fi], "FILTER")) return false;
    ++fi;
    if (fi < fk.size() && isSymRef(fk[fi], "(")) ++fi;
    if (fi < fk.size() && isWordRef(fk[fi], "WHERE")) ++fi;
    if (fi < fk.size() && !isSymRef(fk[fi], ")")) {
      const ExprId predId = lowerExprRef(qid, fk[fi], ctes, outerFrames, depth + 1);
      std::size_t endPos = shiftedRange(fk[fi]).end;
      if (fi + 1 < fk.size() && isSymRef(fk[fi + 1], ")")) endPos = shiftedRange(fk[fi + 1]).end;
      if (predId) {
        ModelExpression flt;
        flt.kind = ModelExprKind::AggregateFilter;
        flt.origin = {nameRange.begin, endPos};
        flt.operands = {callId, predId};
        callId = addExpr(qid, std::move(flt));
        return true;
      }
    }
    return false;
  };
  auto applyWithinGroupKids = [&](const SmallRefVec<16> &fk, std::size_t fi) -> std::size_t {
    if (fi + 2 >= fk.size() || !isWordRef(fk[fi], "WITHIN") ||
        !isWordRef(fk[fi + 1], "GROUP") || !isSymRef(fk[fi + 2], "(")) return 0;
    const auto spec = dialectSpecFor(dialect);
    auto &cm = program.queries[qid - 1].expressions[callId];
    const std::string upperFn = cm.name.size() == 1 ? upperCopy(cm.name.front()) : std::string{};
    const bool isMode = (upperFn == "MODE");
    const bool isPct = (upperFn == "PERCENTILE_CONT" || upperFn == "PERCENTILE_DISC");
    if (!spec.isFamily(DialectFamily::Postgres) || (!isMode && !isPct) || cm.distinct ||
        (isMode && !cm.operands.empty()) || (isPct && cm.operands.size() != 1)) {
      hadUnsupportedFeature = true;
      return std::size_t(-1);
    }
    std::size_t wi = fi + 3;
    if (wi + 1 < fk.size() && isWordRef(fk[wi], "ORDER") && isWordRef(fk[wi + 1], "BY")) wi += 2;
    else { hadUnsupportedFeature = true; return std::size_t(-1); }
    if (wi >= fk.size() || isSymRef(fk[wi], ")")) { hadUnsupportedFeature = true; return std::size_t(-1); }
    const ExprId keyId = lowerExprRef(qid, fk[wi++], ctes, outerFrames, depth + 1);
    if (!keyId) { hadUnsupportedFeature = true; return std::size_t(-1); }
    WindowOrdering ord;
    if (wi < fk.size()) {
      if (isWordRef(fk[wi], "DESC")) { ord.descending = true; ++wi; }
      else if (isWordRef(fk[wi], "ASC")) { ord.explicitAscending = true; ++wi; }
    }
    if (wi + 1 < fk.size() && isWordRef(fk[wi], "NULLS")) {
      ord.nulls = upperCopy(fk[wi + 1].text());
      wi += 2;
    }
    if (wi >= fk.size() || !isSymRef(fk[wi], ")")) { hadUnsupportedFeature = true; return std::size_t(-1); }
    auto &cm2 = program.queries[qid - 1].expressions[callId];
    cm2.operands.push_back(keyId);
    cm2.extraMut().withinGroup = std::make_shared<const WindowOrdering>(std::move(ord));
    cm2.origin.end = shiftedRange(fk[wi]).end;
    return wi;
  };
  std::optional<cst::OverClauseRef> outerOver;
  for (std::size_t li = fnLayers.size(); li-- > 0;) {
    const cst::FunctionCallRef layerFn(fnLayers[li]);
    if (const auto ov = layerFn.overClause().as<cst::OverClauseRef>()) outerOver = ov;
    const auto fnKids = collectChildren(layerFn);
    for (std::size_t fi = 0; fi < fnKids.size(); ++fi) {
      if (fnKids[fi].kind() == cst::SyntaxKind::OptionClause) {
        const auto optKids = collectChildren(fnKids[fi]);
        const std::size_t wr = applyWithinGroupKids(optKids, 0);
        if (wr == std::size_t(-1)) return 0;
        if (wr > 0 || applyFilterKids(optKids, 0)) break;
        continue;
      }
      const std::size_t wr = applyWithinGroupKids(fnKids, fi);
      if (wr == std::size_t(-1)) return 0;
      if (wr > 0) { fi = wr; continue; }
      if (applyFilterKids(fnKids, fi)) break;
    }
  }
  if (outerOver) {
    return wrapWindowOverRef(callId, *outerOver, qid, ctes, outerFrames, depth + 1);
  }
  return callId;
}

ExprId ModelLoweringCtx::lowerCaseExprRef(QueryId qid,
                                          cst::CaseExprRef cs,
                                          const CteMap &ctes,
                                          const std::vector<ScopeFrame> &outerFrames,
                                          int depth) {
  const auto kids = collectChildren(cs);
  if (kids.empty()) return 0;
  std::size_t idx = 0;
  if (isWordRef(kids[idx], "CASE")) ++idx;

  ModelExpression e;
  e.kind = ModelExprKind::Case;
  const bool simple = idx < kids.size() && !isWordRef(kids[idx], "WHEN") &&
                      !isWordRef(kids[idx], "END");
  e.value = simple ? "simple" : "searched";
  if (simple) {
    if (const ExprId sw = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)) {
      e.operands.push_back(sw);
    }
  }
  while (idx < kids.size() && isWordRef(kids[idx], "WHEN")) {
    ++idx;
    if (idx < kids.size() && !isWordRef(kids[idx], "THEN")) {
      if (const ExprId w = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)) {
        e.operands.push_back(w);
      }
    }
    if (idx < kids.size() && isWordRef(kids[idx], "THEN")) ++idx;
    if (idx < kids.size() && !isWordRef(kids[idx], "WHEN") &&
        !isWordRef(kids[idx], "ELSE") && !isWordRef(kids[idx], "END")) {
      if (const ExprId t = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)) {
        e.operands.push_back(t);
      }
    }
  }
  if (idx < kids.size() && isWordRef(kids[idx], "ELSE")) {
    ++idx;
    if (idx < kids.size() && !isWordRef(kids[idx], "END")) {
      if (const ExprId el = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)) {
        e.operands.push_back(el);
      }
    }
  } else {
    ModelExpression nullElse;
    nullElse.kind = ModelExprKind::Null;
    nullElse.type = ValueType::Null;
    nullElse.origin = {shiftedRange(cs).end, shiftedRange(cs).end};
    e.operands.push_back(addExpr(qid, std::move(nullElse)));
    e.extraMut().implicitCaseElse = true;
  }
  e.origin = shiftedRange(cs);
  return addExpr(qid, std::move(e));
}

ExprId ModelLoweringCtx::lowerExprRef(QueryId qid,
                                      cst::SyntaxRef ref,
                                      const CteMap &ctes,
                                      const std::vector<ScopeFrame> &outerFrames,
                                      int depth) {
  if (!ref || ref.isMissing() || depth > 48) return 0;

  switch (ref.kind()) {
  case cst::SyntaxKind::BinaryExpression:
    return lowerBinaryExprRef(qid, cst::BinaryExprRef(ref), ctes, outerFrames, depth);
  case cst::SyntaxKind::UnaryExpression:
    return lowerUnaryExprRef(qid, cst::UnaryExprRef(ref), ctes, outerFrames, depth);
  case cst::SyntaxKind::FunctionCall:
    return lowerFunctionCallRef(qid, cst::FunctionCallRef(ref), ctes, outerFrames, depth);
  case cst::SyntaxKind::CaseExpression:
    return lowerCaseExprRef(qid, cst::CaseExprRef(ref), ctes, outerFrames, depth);
  case cst::SyntaxKind::CastExpression: {
    const auto kids = collectChildren(ref);
    if (kids.empty()) return 0;
    // Postfix: <expr> :: <TypeSpec|tokens>
    if (kids.size() >= 3 && isSymRef(kids[1], "::")) {
      const ExprId lhs = lowerExprRef(qid, kids[0], ctes, outerFrames, depth + 1);
      if (!lhs) return 0;
      std::vector<TokenSlice> typeToks;
      for (std::size_t i = 2; i < kids.size(); ++i) {
        collectTokensFromRef(kids[i], typeToks, baseOffset);
      }
      TokenCursor tc{typeToks, 0};
      auto spec = parseTypeSpec(tc);
      if (!spec) { hadUnsupportedFeature = true; return 0; }
      ModelExpression e;
      e.kind = ModelExprKind::Cast;
      e.origin = shiftedRange(ref);
      e.operands = {lhs};
      e.castType = std::move(spec);
      return addExpr(qid, std::move(e));
    }
    // Prefix: CAST ( <expr> AS <type> )
    if (isWordRef(kids[0], "CAST")) {
      const bool grouped = kids.size() == 2 && kids[1].kind() == cst::SyntaxKind::ParenthesizedGroup;
      const auto groupKids = grouped ? collectChildren(kids[1]) : decltype(kids){};
      const auto &src = grouped ? groupKids : kids;
      const std::size_t base = grouped ? 0 : 1;
      std::size_t idx = base;
      if (idx < src.size() && isSymRef(src[idx], "(")) ++idx;
      if (idx >= src.size()) { hadUnsupportedFeature = true; return 0; }
      const ExprId valId = lowerExprRef(qid, src[idx++], ctes, outerFrames, depth + 1);
      if (idx >= src.size() || !isWordRef(src[idx], "AS")) {
        hadUnsupportedFeature = true;
        return 0;
      }
      ++idx;
      std::vector<TokenSlice> typeToks;
      while (idx < src.size() && !isSymRef(src[idx], ")")) {
        collectTokensFromRef(src[idx++], typeToks, baseOffset);
      }
      TokenCursor tc{typeToks, 0};
      auto spec = parseTypeSpec(tc);
      if (!valId || !spec) { hadUnsupportedFeature = true; return 0; }
      ModelExpression e;
      e.kind = ModelExprKind::Cast;
      e.origin = shiftedRange(ref);
      e.operands = {valId};
      e.castType = std::move(spec);
      return addExpr(qid, std::move(e));
    }
    hadUnsupportedFeature = true;
    return 0;
  }
  case cst::SyntaxKind::LiteralExpression: {
    const auto kids = collectChildren(ref);
    if (kids.size() == 1) {
      return lowerExprRef(qid, kids[0], ctes, outerFrames, depth + 1);
    }
    hadUnsupportedFeature = true;
    return 0;
  }
  case cst::SyntaxKind::SubqueryExpression: {
    const auto sub = cst::SubqueryExprRef(ref);
    const auto frames = snapshotFrames(outerFrames, program.queries[qid - 1]);
    if (const QueryId subId = lowerSubqueryExprRef(sub, ctes, frames, depth + 1)) {
      ModelExpression e;
      e.kind = ModelExprKind::Subquery;
      e.origin = shiftedRange(ref);
      e.query = subId;
      return addExpr(qid, std::move(e));
    }
    return 0;
  }
  case cst::SyntaxKind::ParenthesizedGroup: {
    std::vector<cst::SyntaxRef> items;
    for (const auto c : ref.children()) {
      if (isSkippableChild(c) || isSymRef(c, "(") || isSymRef(c, ")") || isSymRef(c, ",")) {
        continue;
      }
      items.push_back(c);
    }
    if (items.empty()) return 0;
    if (items.size() == 1) {
      return lowerExprRef(qid, items[0], ctes, outerFrames, depth + 1);
    }
    ModelExpression row;
    row.kind = ModelExprKind::Row;
    row.origin = shiftedRange(ref);
    for (const auto item : items) {
      if (const ExprId eid = lowerExprRef(qid, item, ctes, outerFrames, depth + 1)) {
        row.operands.push_back(eid);
      }
    }
    return addExpr(qid, std::move(row));
  }
  case cst::SyntaxKind::QualifiedName: {
    std::vector<std::string> parts;
    std::vector<bool> partQuoted;
    bool hasStar = false;
    readQualifiedNameRef(cst::QualifiedNameRef(ref), parts, partQuoted, hasStar);
    if (parts.empty()) return 0;
    if (hasStar) {
      ModelExpression star;
      star.kind = ModelExprKind::Star;
      star.value = "*";
      star.name = std::move(parts);
      star.nameQuoted = std::move(partQuoted);
      star.origin = shiftedRange(ref);
      bindColumnName(program.queries[qid - 1], star, outerFrames);
      return addExpr(qid, std::move(star));
    }
    ModelExpression name;
    name.kind = ModelExprKind::Name;
    name.value = parts.back();
    name.name = std::move(parts);
    name.nameQuoted = std::move(partQuoted);
    name.origin = shiftedRange(ref);
    bindColumnName(program.queries[qid - 1], name, outerFrames);
    return addExpr(qid, std::move(name));
  }
  default:
    break;
  }

  if (!ref.isToken()) return 0;
  const auto *gt = ref.greenToken();
  if (!gt) return 0;
  const std::string_view txt = ref.text();
  const SourceRange range = shiftedRange(ref);

  if (gt->tokenKind == TokenKind::Symbol && txt == "*") {
    ModelExpression e;
    e.kind = ModelExprKind::Star;
    e.value = "*";
    e.origin = range;
    return addExpr(qid, std::move(e));
  }
  if (gt->tokenKind == TokenKind::Number) {
    ModelExpression e;
    e.kind = ModelExprKind::Number;
    e.value = std::string(txt);
    const bool isFrac = txt.find('.') != std::string_view::npos ||
                        txt.find('e') != std::string_view::npos ||
                        txt.find('E') != std::string_view::npos;
    e.type = isFrac ? ValueType::Decimal : ValueType::Integer;
    e.origin = range;
    return addExpr(qid, std::move(e));
  }
  if (gt->tokenKind == TokenKind::String) {
    ModelExpression e;
    e.kind = ModelExprKind::String;
    e.value = unescapeStringLiteral(txt);
    e.type = ValueType::String;
    e.origin = range;
    return addExpr(qid, std::move(e));
  }
  if (gt->tokenKind == TokenKind::Parameter ||
      (gt->tokenKind == TokenKind::Symbol && txt == "?")) {
    ModelExpression e;
    e.kind = ModelExprKind::Parameter;
    e.value = std::string(txt);
    e.origin = range;
    return addExpr(qid, std::move(e));
  }
  if (gt->tokenKind == TokenKind::Word) {
    if (eqUpper(txt, "NULL")) {
      ModelExpression e;
      e.kind = ModelExprKind::Null;
      e.value = "NULL";
      e.type = ValueType::Null;
      e.origin = range;
      return addExpr(qid, std::move(e));
    }
    if (eqUpper(txt, "DEFAULT")) {
      ModelExpression e;
      e.kind = ModelExprKind::Default;
      e.value = "DEFAULT";
      e.origin = range;
      return addExpr(qid, std::move(e));
    }
    if (eqUpper(txt, "TRUE") || eqUpper(txt, "FALSE")) {
      ModelExpression e;
      e.kind = ModelExprKind::Boolean;
      e.value = eqUpper(txt, "TRUE") ? "true" : "false";
      e.type = ValueType::Boolean;
      e.origin = range;
      return addExpr(qid, std::move(e));
    }
  }
  if (gt->tokenKind == TokenKind::Word || gt->tokenKind == TokenKind::Identifier) {
    bool q = false;
    ModelExpression name;
    name.kind = ModelExprKind::Name;
    name.name.push_back(canonicalCstIdent(dialect, txt, &q));
    name.nameQuoted.push_back(q);
    name.value = name.name.back();
    name.origin = range;
    bindColumnName(program.queries[qid - 1], name, outerFrames);
    return addExpr(qid, std::move(name));
  }
  return 0;
}

} // namespace quesail::sql::compiler::cst_model_detail
