// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "completion_cst_context.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace quesail::sql::compiler::completion_detail {
namespace {

char toUpperChar(char ch) noexcept {
  return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - ('a' - 'A')) : ch;
}

std::string upperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char ch : s) out.push_back(toUpperChar(ch));
  return out;
}

bool eqUpper(std::string_view s, std::string_view upper) noexcept {
  if (s.size() != upper.size()) return false;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (toUpperChar(s[i]) != upper[i]) return false;
  }
  return true;
}

bool isHorizSpace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool isIdentByte(unsigned char ch) noexcept {
  return ch >= 128 || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
         (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' || ch == '#';
}

std::string unquoteIdent(std::string_view text) {
  if (text.size() >= 2) {
    const char f = text.front();
    const char b = text.back();
    if ((f == '"' && b == '"') || (f == '`' && b == '`') || (f == '[' && b == ']')) {
      return std::string(text.substr(1, text.size() - 2));
    }
  }
  return std::string(text);
}

bool isComparisonOp(std::string_view tok) noexcept {
  return tok == "=" || tok == "<>" || tok == "!=" || tok == "<" ||
         tok == "<=" || tok == ">" || tok == ">=" || tok == "<=>";
}

bool isClauseStopWordUpper(const std::string &u) {
  static constexpr std::array<std::string_view, 35> kStops{{"APPLY","CROSS","EXCEPT","FETCH","FOR","FORMAT","FROM","FULL","GROUP","HAVING","INNER","INTERSECT","INTO","JOIN","LATERAL","LEFT","LIMIT","MINUS","NATURAL","OFFSET","ON","ORDER","OUTER","PREWHERE","QUALIFY","RETURNING","RIGHT","SELECT","SET","SETTINGS","UNION","USING","VALUES","WHERE","WINDOW"}};
  static_assert(quesail::sql::compiler::isSortedWords(kStops));
  return quesail::sql::compiler::containsSortedWord(kStops, u) != 0;
}

std::size_t childWidth(const cst::GreenNode::Child &child) noexcept {
  if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(child)) {
    const auto &tok = std::get<std::shared_ptr<const cst::GreenToken>>(child);
    return tok ? tok->widthBytes() : 0;
  }
  const auto &node = std::get<std::shared_ptr<const cst::GreenNode>>(child);
  return node ? node->widthBytes : 0;
}

struct FlatToken {
  compiler::TokenKind kind = compiler::TokenKind::Word;
  std::string_view text;
  std::string unquoted;
  std::string upper;
  SourceRange textRange{0, 0};
  bool isMissing = false;
};

void collectGreenTokens(const cst::GreenNode &node,
                        std::size_t nodeOffset,
                        std::vector<FlatToken> &out,
                        bool &sawError,
                        std::size_t depth = 0) {
  if (depth > 96) return;
  if (node.kind == cst::SyntaxKind::ErrorNode) sawError = true;
  if (node.kind == cst::SyntaxKind::Missing) {
    out.push_back({compiler::TokenKind::Word, {}, {}, {}, {nodeOffset, nodeOffset}, true});
    return;
  }
  std::size_t cur = nodeOffset;
  for (const auto &child : node.children) {
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(child)) {
      const auto &tok = std::get<std::shared_ptr<const cst::GreenToken>>(child);
      if (!tok) continue;
      const std::size_t lead = tok->leadingWidthBytes();
      const std::size_t width = tok->widthBytes();
      if (tok->hasError) sawError = true;
      if (tok->tokenKind != compiler::TokenKind::Comment &&
          tok->tokenKind != compiler::TokenKind::End &&
          tok->kind != cst::SyntaxKind::EndOfFile &&
          !tok->text.empty()) {
        const std::string_view raw = tok->text;
        const std::string_view valSrc = tok->value.empty() ? raw : std::string_view(tok->value);
        std::string unq = unquoteIdent(valSrc);
        std::string up = upperAscii(unq);
        out.push_back({tok->tokenKind, raw, std::move(unq), std::move(up),
                       {cur + lead, cur + lead + tok->text.size()}, false});
      }
      cur += width;
    } else {
      const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(child);
      if (!sub) continue;
      collectGreenTokens(*sub, cur, out, sawError, depth + 1);
      cur += sub->widthBytes;
    }
  }
}

bool isIdentToken(const FlatToken &t) noexcept {
  return !t.isMissing &&
         (t.kind == compiler::TokenKind::Word || t.kind == compiler::TokenKind::Identifier) &&
         !t.unquoted.empty();
}

bool isSymbolTok(const FlatToken &t, std::string_view sym) noexcept {
  return !t.isMissing && t.kind == compiler::TokenKind::Symbol && t.text == sym;
}

bool isWordTok(const FlatToken &t, std::string_view upper) noexcept {
  return !t.isMissing && t.kind == compiler::TokenKind::Word && t.upper == upper;
}

bool statementMatchesSource(const cst::GreenNode &node,
                            std::string_view source,
                            std::size_t offset) {
  if (offset + node.widthBytes > source.size()) return false;
  std::size_t pos = offset;
  std::vector<const cst::GreenNode::Child *> stack;
  stack.reserve(64);
  for (auto it = node.children.rbegin(); it != node.children.rend(); ++it)
    stack.push_back(&*it);
  while (!stack.empty()) {
    const auto *item = stack.back();
    stack.pop_back();
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(*item)) {
      const auto &tok = std::get<std::shared_ptr<const cst::GreenToken>>(*item);
      if (!tok) continue;
      for (const auto &tr : tok->leadingTrivia) {
        if (source.compare(pos, tr.text.size(), tr.text) != 0) return false;
        pos += tr.text.size();
      }
      if (source.compare(pos, tok->text.size(), tok->text) != 0) return false;
      pos += tok->text.size();
      for (const auto &tr : tok->trailingTrivia) {
        if (source.compare(pos, tr.text.size(), tr.text) != 0) return false;
        pos += tr.text.size();
      }
    } else {
      const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(*item);
      if (!sub) continue;
      for (auto it = sub->children.rbegin(); it != sub->children.rend(); ++it)
        stack.push_back(&*it);
    }
  }
  return pos == offset + node.widthBytes;
}

// Fast structural check that a prior Statement node cannot mutate session
// state, catalog definitions, or declared variables/temp tables.
bool isSafeReadOnlyStatement(const cst::GreenNode &stmt) {
  if (stmt.kind != cst::SyntaxKind::Statement || stmt.hasErrors ||
      !stmt.cleanBoundary || !stmt.endsWithSemicolon) {
    return false;
  }
  std::vector<const cst::GreenNode *> stack;
  stack.reserve(16);
  stack.push_back(&stmt);
  bool sawSelect = false;
  std::size_t visited = 0;
  int parenDepth = 0;
  while (!stack.empty()) {
    const auto *cur = stack.back();
    stack.pop_back();
    if (++visited > 4096) return false;
    switch (cur->kind) {
    case cst::SyntaxKind::Statement:
    case cst::SyntaxKind::WithClause:
    case cst::SyntaxKind::CteDefinition:
    case cst::SyntaxKind::SelectClause:
    case cst::SyntaxKind::FromClause:
    case cst::SyntaxKind::JoinClause:
    case cst::SyntaxKind::WhereClause:
    case cst::SyntaxKind::GroupByClause:
    case cst::SyntaxKind::HavingClause:
    case cst::SyntaxKind::WindowClause:
    case cst::SyntaxKind::OrderByClause:
    case cst::SyntaxKind::LimitClause:
    case cst::SyntaxKind::SetOperationClause:
    case cst::SyntaxKind::ParenthesizedGroup:
    case cst::SyntaxKind::SubqueryExpression:
    case cst::SyntaxKind::SelectItemList:
    case cst::SyntaxKind::SelectItem:
    case cst::SyntaxKind::FunctionCall:
    case cst::SyntaxKind::ArgumentList:
    case cst::SyntaxKind::CaseExpression:
    case cst::SyntaxKind::BinaryExpression:
    case cst::SyntaxKind::UnaryExpression:
    case cst::SyntaxKind::QualifiedName:
    case cst::SyntaxKind::OverClause:
    case cst::SyntaxKind::TypeSpec:
    case cst::SyntaxKind::CastExpression:
    case cst::SyntaxKind::LiteralExpression:
    case cst::SyntaxKind::TableSourceNode:
    case cst::SyntaxKind::TableAliasClause:
    case cst::SyntaxKind::OnClause:
    case cst::SyntaxKind::UsingClause:
    case cst::SyntaxKind::OrderItem:
    case cst::SyntaxKind::AliasClause:
    case cst::SyntaxKind::WhenClause:
    case cst::SyntaxKind::ElseClause:
    case cst::SyntaxKind::WindowFrameClause:
    case cst::SyntaxKind::WindowBoundClause:
    case cst::SyntaxKind::GroupingSetsClause:
    case cst::SyntaxKind::WildcardModifierClause:
    case cst::SyntaxKind::DistinctOnClause:
    case cst::SyntaxKind::QualifyClause:
    case cst::SyntaxKind::PrewhereClause:
    case cst::SyntaxKind::LimitByClause:
    case cst::SyntaxKind::BetweenExpr:
    case cst::SyntaxKind::InExpr:
    case cst::SyntaxKind::IsNullExpr:
    case cst::SyntaxKind::ExistsExpr:
    case cst::SyntaxKind::RowExpr:
    case cst::SyntaxKind::QuantifiedExpr:
    case cst::SyntaxKind::WindowExpr:
    case cst::SyntaxKind::AggregateFilterExpr:
    case cst::SyntaxKind::TypedLiteralExpr:
    case cst::SyntaxKind::IntervalExpr:
    case cst::SyntaxKind::ExtractExpr:
    case cst::SyntaxKind::TruthTestExpr:
    case cst::SyntaxKind::ArrayConstructorExpr:
    case cst::SyntaxKind::SubscriptExpr:
    case cst::SyntaxKind::LikeEscapeExpr:
    case cst::SyntaxKind::ConvertExpr:
    case cst::SyntaxKind::CollateExpr:
    case cst::SyntaxKind::SqlTrimExpr:
    case cst::SyntaxKind::AtTimeZoneExpr:
    case cst::SyntaxKind::TypeAnnotationExpr:
    case cst::SyntaxKind::NameExpr:
    case cst::SyntaxKind::NumberLiteral:
    case cst::SyntaxKind::StringLiteral:
    case cst::SyntaxKind::NullLiteral:
    case cst::SyntaxKind::BooleanLiteral:
    case cst::SyntaxKind::ParameterExpr:
    case cst::SyntaxKind::StarExpr:
    case cst::SyntaxKind::BinaryLiteralExpr:
    case cst::SyntaxKind::IndexHintClause:
    case cst::SyntaxKind::TableHintClause:
    case cst::SyntaxKind::TableSamplingClause:
    case cst::SyntaxKind::PostgresSubstringExpr:
    case cst::SyntaxKind::PostgresJsonPredicateExpr:
    case cst::SyntaxKind::PostgresJsonCallExpr:
      break;
    default:
      return false;
    }
    if (cur->kind == cst::SyntaxKind::SelectClause) sawSelect = true;
    for (const auto &ch : cur->children) {
      if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(ch)) {
        const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch);
        if (sub) stack.push_back(sub.get());
      } else {
        const auto &tok = std::get<std::shared_ptr<const cst::GreenToken>>(ch);
        if (!tok) continue;
        if (tok->tokenKind == compiler::TokenKind::Variable ||
            tok->tokenKind == compiler::TokenKind::Parameter) {
          return false;
        }
        if (tok->tokenKind == compiler::TokenKind::Symbol) {
          if (tok->text == "(") ++parenDepth;
          else if (tok->text == ")" && parenDepth > 0) --parenDepth;
          else if (tok->text == ":=" || tok->text == ":") return false;
          continue;
        }
        if (tok->tokenKind == compiler::TokenKind::Word) {
          const std::string &w = tok->value.empty() ? tok->text : tok->value;
          if (eqUpper(w, "SELECT")) sawSelect = true;
          if (eqUpper(w, "INTO") || eqUpper(w, "FOR") || eqUpper(w, "LOCK") ||
              eqUpper(w, "SET") || eqUpper(w, "USE") || eqUpper(w, "CALL") ||
              eqUpper(w, "EXEC") || eqUpper(w, "EXECUTE") || eqUpper(w, "BEGIN") ||
              eqUpper(w, "DECLARE") || eqUpper(w, "CREATE") || eqUpper(w, "DROP") ||
              eqUpper(w, "ALTER") || eqUpper(w, "TRUNCATE") || eqUpper(w, "INSERT") ||
              eqUpper(w, "UPDATE") || eqUpper(w, "DELETE") || eqUpper(w, "MERGE") ||
              eqUpper(w, "GO") || eqUpper(w, "DELIMITER")) {
            return false;
          }
        }
      }
    }
  }
  return sawSelect;
}

std::string_view stripTrailingSpaces(std::string_view text) noexcept {
  while (!text.empty() && isHorizSpace(text.back())) text.remove_suffix(1);
  return text;
}

std::string_view trimSpaces(std::string_view text) noexcept {
  while (!text.empty() && isHorizSpace(text.front())) text.remove_prefix(1);
  return stripTrailingSpaces(text);
}

std::string redTokenUnquoted(const std::shared_ptr<const cst::RedNode> &node) {
  if (!node) return {};
  if (node->token) {
    const std::string_view raw =
        node->token->value.empty() ? std::string_view(node->token->text)
                                   : std::string_view(node->token->value);
    return unquoteIdent(trimSpaces(raw));
  }
  return unquoteIdent(trimSpaces(node->toText()));
}

void extractCtesFromTokens(const std::vector<FlatToken> &toks,
                           std::size_t cursorOffset,
                           std::vector<std::string> &outCtes) {
  std::size_t i = 0;
  if (i >= toks.size() || !isWordTok(toks[i], "WITH")) return;
  ++i;
  if (i < toks.size() && isWordTok(toks[i], "RECURSIVE")) ++i;
  while (i < toks.size() && isIdentToken(toks[i]) && !isClauseStopWordUpper(toks[i].upper)) {
    const std::string cteName = toks[i].unquoted;
    const std::string cteUp = toks[i].upper;
    const std::size_t declEnd = toks[i].textRange.end;
    ++i;
    if (declEnd < cursorOffset &&
        std::find_if(outCtes.begin(), outCtes.end(),
                     [&](const std::string &e) { return upperAscii(e) == cteUp; }) == outCtes.end()) {
      outCtes.push_back(cteName);
    }
    if (i < toks.size() && isSymbolTok(toks[i], "(")) {
      int d = 1;
      ++i;
      while (i < toks.size() && d > 0) {
        if (isSymbolTok(toks[i], "(")) ++d;
        else if (isSymbolTok(toks[i], ")")) --d;
        ++i;
      }
    }
    if (i < toks.size() && isWordTok(toks[i], "AS")) ++i;
    if (i < toks.size() && isWordTok(toks[i], "NOT")) ++i;
    if (i < toks.size() && isWordTok(toks[i], "MATERIALIZED")) ++i;
    if (i < toks.size() && isSymbolTok(toks[i], "(")) {
      int d = 1;
      ++i;
      while (i < toks.size() && d > 0) {
        if (isSymbolTok(toks[i], "(")) ++d;
        else if (isSymbolTok(toks[i], ")")) --d;
        ++i;
      }
    } else {
      break;
    }
    if (i < toks.size() && isSymbolTok(toks[i], ",")) ++i;
    else break;
  }
}

void extractRelationsFromTokens(const std::vector<FlatToken> &toks,
                                const std::vector<std::string> &ctes,
                                std::vector<CstRelationBinding> &outRels) {
  auto isCteName = [&](const std::vector<std::string> &parts) {
    if (parts.size() != 1) return false;
    const std::string want = upperAscii(parts.front());
    return std::any_of(ctes.begin(), ctes.end(),
                       [&](const std::string &c) { return upperAscii(c) == want; });
  };
  int parenDepth = 0;
  for (std::size_t i = 0; i < toks.size();) {
    const auto &t = toks[i];
    if (t.isMissing) { ++i; continue; }
    if (isSymbolTok(t, "(")) { ++parenDepth; ++i; continue; }
    if (isSymbolTok(t, ")")) { if (parenDepth > 0) --parenDepth; ++i; continue; }
    if (parenDepth == 0 && (isWordTok(t, "FROM") || isWordTok(t, "JOIN") || isWordTok(t, "UPDATE"))) {
      ++i;
      while (i < toks.size()) {
        if (toks[i].isMissing) break;
        if (isWordTok(toks[i], "ONLY") || isWordTok(toks[i], "LATERAL")) { ++i; continue; }
        if (isSymbolTok(toks[i], "(")) {
          int d = 1;
          ++i;
          while (i < toks.size() && d > 0) {
            if (isSymbolTok(toks[i], "(")) ++d;
            else if (isSymbolTok(toks[i], ")")) --d;
            ++i;
          }
          if (i < toks.size() && isWordTok(toks[i], "AS")) ++i;
          if (i < toks.size() && isIdentToken(toks[i]) && !isClauseStopWordUpper(toks[i].upper)) ++i;
          if (i < toks.size() && isSymbolTok(toks[i], ",")) { ++i; continue; }
          break;
        }
        if (!isIdentToken(toks[i]) || isClauseStopWordUpper(toks[i].upper)) break;
        const std::size_t relBegin = toks[i].textRange.begin;
        std::vector<std::string> parts{toks[i].unquoted};
        std::size_t relEnd = toks[i].textRange.end;
        ++i;
        while (i + 1 < toks.size() && isSymbolTok(toks[i], ".") && isIdentToken(toks[i + 1])) {
          parts.push_back(toks[i + 1].unquoted);
          relEnd = toks[i + 1].textRange.end;
          i += 2;
        }
        std::string alias;
        if (i < toks.size() && isWordTok(toks[i], "AS")) {
          if (i + 1 < toks.size() && isIdentToken(toks[i + 1]) &&
              !isClauseStopWordUpper(toks[i + 1].upper)) {
            alias = toks[i + 1].unquoted;
            relEnd = toks[i + 1].textRange.end;
            i += 2;
          } else {
            ++i;
          }
        } else if (i < toks.size() && isIdentToken(toks[i]) &&
                   !isClauseStopWordUpper(toks[i].upper)) {
          alias = toks[i].unquoted;
          relEnd = toks[i].textRange.end;
          ++i;
        }
        if (alias.empty() && !parts.empty()) alias = parts.back();
        const std::string aliasUp = upperAscii(alias);
        const bool dup = std::any_of(outRels.begin(), outRels.end(),
            [&](const CstRelationBinding &r) { return upperAscii(r.alias) == aliasUp; });
        if (!dup) {
          CstRelationBinding binding;
          binding.alias = std::move(alias);
          binding.isCte = isCteName(parts);
          binding.tableName = std::move(parts);
          binding.range = {relBegin, relEnd};
          outRels.push_back(std::move(binding));
        }
        if (i < toks.size() && isSymbolTok(toks[i], ",")) { ++i; continue; }
        break;
      }
      continue;
    }
    ++i;
  }
}

std::optional<std::size_t> prevTokIndex(const std::vector<FlatToken> &toks,
                                        std::size_t cursorOffset) {
  std::size_t i = toks.size();
  while (i > 0) {
    --i;
    if (toks[i].isMissing) continue;
    if (toks[i].textRange.begin < cursorOffset) return i;
  }
  return std::nullopt;
}

CompletionCstSyntaxContext clauseFromPrecedingTokens(const std::vector<FlatToken> &toks,
                                                       std::size_t cursorOffset) {
  const auto lastOpt = prevTokIndex(toks, cursorOffset);
  if (!lastOpt) return CompletionCstSyntaxContext::Unknown;
  int pDepth = 0;
  for (std::size_t i = *lastOpt + 1; i > 0;) {
    --i;
    const auto &t = toks[i];
    if (t.isMissing) continue;
    if (isSymbolTok(t, ")")) { ++pDepth; continue; }
    if (isSymbolTok(t, "(")) {
      if (pDepth == 0) {
        if (i > 0 && isWordTok(toks[i - 1], "TABLE")) return CompletionCstSyntaxContext::DdlColumnType;
        if (i > 0 && isIdentToken(toks[i - 1]) && !isClauseStopWordUpper(toks[i - 1].upper)) {
          if (i >= 2 && isWordTok(toks[i - 2], "INTO")) return CompletionCstSyntaxContext::InsertColumns;
          if (i >= 3 && isWordTok(toks[i - 3], "CREATE") && isWordTok(toks[i - 2], "TABLE"))
            return CompletionCstSyntaxContext::DdlColumnType;
          return CompletionCstSyntaxContext::FunctionArgs;
        }
        break;
      }
      --pDepth;
      continue;
    }
    if (pDepth > 0 || t.kind != compiler::TokenKind::Word) continue;
    if (t.upper == "ON") return CompletionCstSyntaxContext::JoinOn;
    if (t.upper == "WHERE") return CompletionCstSyntaxContext::WhereExpr;
    if (t.upper == "SET") return CompletionCstSyntaxContext::UpdateSet;
    if (t.upper == "SELECT") return CompletionCstSyntaxContext::SelectProjection;
    if (t.upper == "FROM" || t.upper == "JOIN" || t.upper == "USING" || t.upper == "APPLY")
      return CompletionCstSyntaxContext::FromRelation;
    if (t.upper == "BY" && i > 0 && toks[i - 1].kind == compiler::TokenKind::Word) {
      if (toks[i - 1].upper == "ORDER") return CompletionCstSyntaxContext::OrderBy;
      if (toks[i - 1].upper == "GROUP") return CompletionCstSyntaxContext::GroupBy;
    }
  }
  return CompletionCstSyntaxContext::Unknown;
}

void detectFunctionCallBeforeCursor(const std::vector<FlatToken> &toks,
                                    std::size_t cursorOffset,
                                    CstCursorContext &ctx) {
  if (!ctx.callName.empty()) return;
  const auto lastOpt = prevTokIndex(toks, cursorOffset);
  if (!lastOpt) return;
  int pDepth = 0;
  std::size_t commas = 0;
  for (std::size_t i = *lastOpt + 1; i > 0;) {
    --i;
    const auto &t = toks[i];
    if (t.isMissing) continue;
    if (isSymbolTok(t, ")")) { ++pDepth; continue; }
    if (isSymbolTok(t, "(")) {
      if (pDepth == 0) {
        if (i > 0 && isIdentToken(toks[i - 1]) && !isClauseStopWordUpper(toks[i - 1].upper)) {
          if (i >= 2 && isWordTok(toks[i - 2], "INTO")) return;
          if (i >= 2 && isWordTok(toks[i - 2], "TABLE")) return;
          ctx.callName = toks[i - 1].unquoted;
          ctx.callArgIndex = commas;
          if (ctx.kind == CompletionCstSyntaxContext::Unknown) {
            ctx.kind = CompletionCstSyntaxContext::FunctionArgs;
          }
        }
        return;
      }
      --pDepth;
      continue;
    }
    if (pDepth == 0 && isSymbolTok(t, ",")) ++commas;
    if (pDepth == 0 && isSymbolTok(t, ";")) return;
  }
}

void detectQualifierBeforeCursor(const std::vector<FlatToken> &toks,
                                 std::size_t cursorOffset,
                                 std::vector<std::string> &outParts) {
  outParts.clear();
  auto idxOpt = prevTokIndex(toks, cursorOffset);
  if (!idxOpt) return;
  std::size_t i = *idxOpt;
  // Handle partial identifier touching the caret: `u.na|` -> step back to `.`
  if (isIdentToken(toks[i]) && toks[i].textRange.end >= cursorOffset) {
    if (i == 0) return;
    --i;
  }
  if (!isSymbolTok(toks[i], ".")) return;
  // Collect dot-separated identifier chain to the left of `.`.
  std::vector<std::string> rev;
  while (i > 0) {
    --i;
    while (i > 0 && toks[i].isMissing) --i;
    if (!isIdentToken(toks[i])) break;
    rev.push_back(toks[i].unquoted);
    if (i >= 1 && isSymbolTok(toks[i - 1], ".")) {
      --i;
      continue;
    }
    break;
  }
  if (rev.empty()) return;
  std::reverse(rev.begin(), rev.end());
  outParts = std::move(rev);
}

void detectComparisonBeforeCursor(const std::vector<FlatToken> &toks,
                                  std::size_t cursorOffset,
                                  std::string &outQual,
                                  std::string &outCol) {
  if (!outCol.empty()) return;
  auto idxOpt = prevTokIndex(toks, cursorOffset);
  if (!idxOpt) return;
  std::size_t i = *idxOpt;
  if (isIdentToken(toks[i]) && toks[i].textRange.end >= cursorOffset && i > 0) {
    --i;
  }
  if (toks[i].kind != compiler::TokenKind::Symbol || !isComparisonOp(toks[i].text)) {
    if (i >= 1 && isSymbolTok(toks[i], "(") && isWordTok(toks[i - 1], "IN")) {
      i -= 1;
    } else {
      return;
    }
  }
  if (i == 0) return;
  std::size_t colIdx = i - 1;
  while (colIdx > 0 && toks[colIdx].isMissing) --colIdx;
  if (!isIdentToken(toks[colIdx])) return;
  outCol = toks[colIdx].unquoted;
  if (colIdx >= 2 && isSymbolTok(toks[colIdx - 1], ".") && isIdentToken(toks[colIdx - 2])) {
    outQual = toks[colIdx - 2].unquoted;
  }
}

void detectDdlColumnType(const std::vector<FlatToken> &toks,
                         std::size_t cursorOffset,
                         CstCursorContext &ctx) {
  if (toks.size() < 3 || !isWordTok(toks[0], "CREATE")) return;
  bool sawTable = false;
  std::size_t openIdx = toks.size();
  for (std::size_t i = 1; i < toks.size() && toks[i].textRange.begin < cursorOffset; ++i) {
    if (isWordTok(toks[i], "TABLE")) { sawTable = true; continue; }
    if (sawTable && isSymbolTok(toks[i], "(")) { openIdx = i; break; }
  }
  if (!sawTable || openIdx >= toks.size()) return;
  // Walk tokens inside the CREATE TABLE (...) column list up to cursorOffset.
  int depth = 1;
  std::size_t tokensInCurrentDef = 0;
  for (std::size_t i = openIdx + 1; i < toks.size() && toks[i].textRange.begin < cursorOffset; ++i) {
    if (toks[i].isMissing) continue;
    if (isSymbolTok(toks[i], "(")) { ++depth; continue; }
    if (isSymbolTok(toks[i], ")")) {
      if (depth > 0) --depth;
      if (depth == 0) return;
      continue;
    }
    if (depth == 1 && isSymbolTok(toks[i], ",")) {
      tokensInCurrentDef = 0;
      continue;
    }
    if (depth == 1) ++tokensInCurrentDef;
  }
  if (depth == 1 && tokensInCurrentDef >= 1) {
    ctx.enclosingClause = CompletionCstSyntaxContext::DdlColumnType;
    if (ctx.kind == CompletionCstSyntaxContext::Unknown)
      ctx.kind = CompletionCstSyntaxContext::DdlColumnType;
  }
}

} // namespace

const char *completionCstSyntaxContextName(CompletionCstSyntaxContext kind) noexcept {
  switch (kind) {
  case CompletionCstSyntaxContext::Unknown: return "Unknown";
  case CompletionCstSyntaxContext::SelectProjection: return "SelectProjection";
  case CompletionCstSyntaxContext::FromRelation: return "FromRelation";
  case CompletionCstSyntaxContext::JoinOn: return "JoinOn";
  case CompletionCstSyntaxContext::WhereExpr: return "WhereExpr";
  case CompletionCstSyntaxContext::GroupBy: return "GroupBy";
  case CompletionCstSyntaxContext::OrderBy: return "OrderBy";
  case CompletionCstSyntaxContext::InsertColumns: return "InsertColumns";
  case CompletionCstSyntaxContext::UpdateSet: return "UpdateSet";
  case CompletionCstSyntaxContext::DdlColumnType: return "DdlColumnType";
  case CompletionCstSyntaxContext::QualifiedMember: return "QualifiedMember";
  case CompletionCstSyntaxContext::FunctionArgs: return "FunctionArgs";
  }
  return "Unknown";
}

CstClauseKind toScopeClauseKind(CompletionCstSyntaxContext kind) noexcept {
  switch (kind) {
  case CompletionCstSyntaxContext::SelectProjection: return CstClauseKind::SelectList;
  case CompletionCstSyntaxContext::FromRelation: return CstClauseKind::FromClause;
  case CompletionCstSyntaxContext::JoinOn: return CstClauseKind::JoinCondition;
  case CompletionCstSyntaxContext::WhereExpr: return CstClauseKind::WhereClause;
  case CompletionCstSyntaxContext::GroupBy: return CstClauseKind::GroupByClause;
  case CompletionCstSyntaxContext::OrderBy: return CstClauseKind::OrderByClause;
  case CompletionCstSyntaxContext::InsertColumns: return CstClauseKind::InsertColumns;
  case CompletionCstSyntaxContext::UpdateSet: return CstClauseKind::UpdateSet;
  case CompletionCstSyntaxContext::FunctionArgs: return CstClauseKind::CallArgument;
  default: return CstClauseKind::Unknown;
  }
}

bool cachedCstCoversCursor(const std::shared_ptr<const cst::GreenNode> &cstRoot,
                           std::size_t cursorOffset,
                           std::string_view source,
                           std::string_view cachedSource) {
  if (!cstRoot || cursorOffset > source.size()) return false;
  if (!cachedSource.empty()) {
    return cachedSource == source && cstRoot->widthBytes == source.size();
  }
  if (cstRoot->widthBytes != source.size()) return false;
  const auto stmtRange = locateEnclosingStatementRange(cstRoot, cursorOffset);
  if (!stmtRange) return false;
  if (stmtRange->end > source.size()) return false;
  // Verify the enclosing statement matches the live source text in O(stmt_len).
  const auto chain = buildRedChainAtOffset(cstRoot, stmtRange->begin < stmtRange->end
                                                        ? stmtRange->begin
                                                        : cursorOffset);
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (*it && (*it)->green && (*it)->green->kind == cst::SyntaxKind::Statement) {
      return statementMatchesSource(*(*it)->green, source, (*it)->offset);
    }
  }
  return statementMatchesSource(*cstRoot, source, 0);
}

std::vector<std::shared_ptr<const cst::RedNode>> buildRedChainAtOffset(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t byteOffset) {
  std::vector<std::shared_ptr<const cst::RedNode>> chain;
  if (!cstRoot) return chain;
  const std::size_t clamped = std::min(byteOffset, cstRoot->widthBytes);
  auto current = cst::RedNode::makeRoot(cstRoot);
  chain.push_back(current);

  while (current && current->green) {
    const auto &children = current->green->children;
    if (children.empty()) break;
    std::size_t pos = current->offset;
    bool descended = false;
    for (const auto &ch : children) {
      const std::size_t w = childWidth(ch);
      const std::size_t next = pos + w;
      const bool hit = (clamped >= pos && clamped < next) ||
                       (clamped == next && &ch == &children.back());
      if (hit) {
        if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(ch)) {
          const auto &tok = std::get<std::shared_ptr<const cst::GreenToken>>(ch);
          auto leaf = std::make_shared<cst::RedNode>();
          leaf->token = tok;
          leaf->parent = current;
          leaf->offset = pos;
          chain.push_back(std::move(leaf));
          return chain;
        }
        const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch);
        if (!sub) return chain;
        auto node = std::make_shared<cst::RedNode>();
        node->green = sub;
        node->parent = current;
        node->offset = pos;
        chain.push_back(node);
        current = std::move(node);
        descended = true;
        break;
      }
      pos = next;
    }
    if (!descended) break;
  }
  return chain;
}

std::optional<SourceRange> locateEnclosingStatementRange(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t cursorOffset) {
  if (!cstRoot) return std::nullopt;
  if (cstRoot->kind == cst::SyntaxKind::Statement) {
    return SourceRange{0, cstRoot->widthBytes};
  }
  if (cstRoot->kind != cst::SyntaxKind::Script) {
    return SourceRange{0, cstRoot->widthBytes};
  }
  std::size_t pos = 0;
  std::optional<SourceRange> lastRange;
  for (const auto &ch : cstRoot->children) {
    const std::size_t w = childWidth(ch);
    const std::size_t end = pos + w;
    if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch);
      if (sub && sub->kind == cst::SyntaxKind::Statement) {
        const SourceRange r{pos, end};
        lastRange = r;
        if (cursorOffset >= pos && cursorOffset <= end) {
          return r;
        }
      }
    }
    pos = end;
  }
  return lastRange;
}

CachedCstSlice trySliceReadOnlyScriptFromCst(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t cursorOffset,
    std::string_view source,
    std::string_view cachedSource) {
  CachedCstSlice out;
  if (!cstRoot || cstRoot->kind != cst::SyntaxKind::Script ||
      cursorOffset > source.size() || cstRoot->widthBytes != source.size()) {
    return out;
  }
  const bool exactSource = !cachedSource.empty() && cachedSource == source;
  std::size_t pos = 0;
  std::size_t stmtCount = 0;
  for (const auto &ch : cstRoot->children) {
    const std::size_t w = childWidth(ch);
    const std::size_t end = pos + w;
    if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch);
      if (sub && sub->kind == cst::SyntaxKind::Statement) {
        ++stmtCount;
        if (cursorOffset >= pos && cursorOffset <= end) {
          if (stmtCount <= 1 && pos == 0 && end == source.size()) {
            return out; // Single-statement script needs no slicing.
          }
          if (!exactSource && !statementMatchesSource(*sub, source, pos)) {
            return out;
          }
          out.statementGreen = sub;
          out.range = {pos, end};
          out.valid = true;
          return out;
        }
        // Every statement strictly before the cursor must be a clean read-only query.
        if (!isSafeReadOnlyStatement(*sub)) {
          return out;
        }
      }
    }
    pos = end;
  }
  return out;
}

CstCursorContext classifyCompletionCstContext(
    const std::shared_ptr<const cst::GreenNode> &cstRoot,
    std::size_t cursorOffset,
    std::string_view source) {
  CstCursorContext ctx;
  if (!cstRoot || cursorOffset > source.size() || cstRoot->widthBytes != source.size()) {
    return ctx;
  }
  ctx.valid = true;
  const std::size_t probeOffset = cursorOffset > 0 ? cursorOffset - 1 : 0;
  const auto chain = buildRedChainAtOffset(cstRoot, probeOffset);
  if (chain.empty()) return ctx;

  // Walk from deepest RedNode up to root in O(depth).
  std::shared_ptr<const cst::RedNode> stmtNode;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    const auto &node = *it;
    if (!node || !node->green) continue;
    const auto k = node->kind();
    if (k == cst::SyntaxKind::ErrorNode) ctx.hasErrorNodes = true;
    if (k == cst::SyntaxKind::Statement && !stmtNode) {
      stmtNode = node;
      ctx.statementRange = node->fullRange();
    }
    switch (k) {
    case cst::SyntaxKind::QualifiedName: {
      if (ctx.qualifier.empty()) {
        cst::QualifiedNameView qv(node);
        const auto parts = qv.parts();
        if (parts.size() >= 2) {
          std::vector<std::string> collected;
          for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
            if (parts[i]->textRange().end <= cursorOffset) {
              collected.push_back(redTokenUnquoted(parts[i]));
            }
          }
          if (!collected.empty()) {
            ctx.qualifierParts = std::move(collected);
            ctx.qualifier = ctx.qualifierParts.back();
            ctx.kind = CompletionCstSyntaxContext::QualifiedMember;
            ctx.clauseRange = node->fullRange();
          }
        }
      }
      break;
    }
    case cst::SyntaxKind::FunctionCall: {
      if (ctx.callName.empty()) {
        cst::FunctionCallView fv(node);
        if (const auto callee = fv.calleeToken()) {
          ctx.callName = redTokenUnquoted(callee);
        }
        if (const auto args = fv.argumentList()) {
          const auto ranges = args->argumentRanges();
          for (std::size_t idx = 0; idx < ranges.size(); ++idx) {
            if (cursorOffset >= ranges[idx].begin && cursorOffset <= ranges[idx].end) {
              ctx.callArgIndex = idx;
              break;
            }
          }
        }
        if (ctx.kind == CompletionCstSyntaxContext::Unknown) {
          ctx.kind = CompletionCstSyntaxContext::FunctionArgs;
          ctx.clauseRange = node->fullRange();
        }
      }
      break;
    }
    case cst::SyntaxKind::BinaryExpression: {
      if (ctx.comparisonColumn.empty()) {
        cst::BinaryExpressionView bv(node);
        const auto lhs = bv.lhs();
        const auto rhs = bv.rhs();
        if (lhs && rhs) {
          const auto rhsRange = rhs->fullRange();
          const auto lhsRange = lhs->fullRange();
          const std::shared_ptr<const cst::RedNode> other =
              (cursorOffset >= rhsRange.begin && cursorOffset <= rhsRange.end) ? lhs
              : (cursorOffset >= lhsRange.begin && cursorOffset <= lhsRange.end) ? rhs
                                                                                 : nullptr;
          if (other) {
            std::string_view raw = trimSpaces(other->toText());
            const auto dot = raw.rfind('.');
            if (dot == std::string_view::npos) {
              ctx.comparisonColumn = unquoteIdent(raw);
            } else {
              ctx.comparisonQualifier = unquoteIdent(trimSpaces(raw.substr(0, dot)));
              ctx.comparisonColumn = unquoteIdent(trimSpaces(raw.substr(dot + 1)));
            }
          }
        }
      }
      break;
    }
    case cst::SyntaxKind::Assignment: {
      if (ctx.comparisonColumn.empty()) {
        cst::AssignmentView av(node);
        if (const auto lhs = av.lhs()) {
          std::string_view raw = trimSpaces(lhs->toText());
          const auto dot = raw.rfind('.');
          if (dot == std::string_view::npos) {
            ctx.comparisonColumn = unquoteIdent(raw);
          } else {
            ctx.comparisonQualifier = unquoteIdent(trimSpaces(raw.substr(0, dot)));
            ctx.comparisonColumn = unquoteIdent(trimSpaces(raw.substr(dot + 1)));
          }
        }
      }
      break;
    }
    case cst::SyntaxKind::ColumnDef:
    case cst::SyntaxKind::ColumnDefList:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::DdlColumnType;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::SelectClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::SelectProjection;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::JoinClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        cst::JoinClauseView jv(node);
        const auto onTok = jv.onToken();
        ctx.enclosingClause = (onTok && onTok->textRange().end <= cursorOffset)
                                  ? CompletionCstSyntaxContext::JoinOn
                                  : CompletionCstSyntaxContext::FromRelation;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::FromClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::FromRelation;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::WhereClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::WhereExpr;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::GroupByClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::GroupBy;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::OrderByClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::OrderBy;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::InsertColumnList:
    case cst::SyntaxKind::InsertClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::InsertColumns;
        ctx.clauseRange = node->fullRange();
      }
      break;
    case cst::SyntaxKind::SetClause:
    case cst::SyntaxKind::UpdateClause:
      if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown) {
        ctx.enclosingClause = CompletionCstSyntaxContext::UpdateSet;
        ctx.clauseRange = node->fullRange();
      }
      break;
    default:
      break;
    }
  }

  if (ctx.statementRange.end == 0) {
    ctx.statementRange = {0, cstRoot->widthBytes};
  }

  // Extract token-level metadata from the single enclosing Statement green node
  // so broken SQL (trailing `u.`, `JOIN ... ON o.`, `WHERE col = `, `CREATE TABLE t (c `)
  // resolves cleanly without reparsing.
  const cst::GreenNode &stmtGreen = stmtNode && stmtNode->green ? *stmtNode->green : *cstRoot;
  const std::size_t stmtOffset = stmtNode ? stmtNode->offset : 0;
  std::vector<FlatToken> stmtToks;
  stmtToks.reserve(32);
  collectGreenTokens(stmtGreen, stmtOffset, stmtToks, ctx.hasErrorNodes);

  extractCtesFromTokens(stmtToks, cursorOffset, ctx.ctes);
  extractRelationsFromTokens(stmtToks, ctx.ctes, ctx.relations);

  // Refine qualifier directly from preceding tokens if CST recovery dropped QualifiedName.
  if (ctx.qualifier.empty()) {
    std::vector<std::string> parts;
    detectQualifierBeforeCursor(stmtToks, cursorOffset, parts);
    if (!parts.empty()) {
      ctx.qualifier = parts.back();
      ctx.qualifierParts = std::move(parts);
      ctx.kind = CompletionCstSyntaxContext::QualifiedMember;
    }
  }

  detectComparisonBeforeCursor(stmtToks, cursorOffset, ctx.comparisonQualifier, ctx.comparisonColumn);
  detectFunctionCallBeforeCursor(stmtToks, cursorOffset, ctx);
  detectDdlColumnType(stmtToks, cursorOffset, ctx);

  // Refine enclosing clause when error recovery kept cursor outside a typed clause node.
  if (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown ||
      ctx.enclosingClause == CompletionCstSyntaxContext::FromRelation) {
    const auto inferred = clauseFromPrecedingTokens(stmtToks, cursorOffset);
    if (inferred != CompletionCstSyntaxContext::Unknown &&
        (ctx.enclosingClause == CompletionCstSyntaxContext::Unknown ||
         inferred == CompletionCstSyntaxContext::JoinOn ||
         inferred == CompletionCstSyntaxContext::WhereExpr)) {
      ctx.enclosingClause = inferred;
    }
  }

  // Final syntax context priority: QualifiedMember > FunctionArgs > enclosingClause.
  if (ctx.kind == CompletionCstSyntaxContext::Unknown) {
    ctx.kind = ctx.enclosingClause;
  }

  // If the cursor sits directly on a trailing identifier inside a qualified expression,
  // e.g. `SELECT u.id` where `id` is partially typed, ensure qualifier is still populated
  // even when source text has whitespace or comment right after the caret.
  if (ctx.qualifier.empty() && cursorOffset > 0 && cursorOffset <= source.size()) {
    std::size_t back = cursorOffset;
    while (back > 0 && isIdentByte(static_cast<unsigned char>(source[back - 1]))) --back;
    if (back > 0 && source[back - 1] == '.') {
      std::size_t qEnd = back - 1;
      std::size_t qBegin = qEnd;
      while (qBegin > 0 && isIdentByte(static_cast<unsigned char>(source[qBegin - 1]))) --qBegin;
      if (qBegin < qEnd) {
        std::string q = std::string(source.substr(qBegin, qEnd - qBegin));
        ctx.qualifier = q;
        ctx.qualifierParts = {std::move(q)};
        ctx.kind = CompletionCstSyntaxContext::QualifiedMember;
      }
    }
  }

  return ctx;
}

} // namespace quesail::sql::compiler::completion_detail
