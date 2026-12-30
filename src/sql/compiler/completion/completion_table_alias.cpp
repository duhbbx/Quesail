// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "completion_table_alias.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace quesail::sql::compiler::completion_detail {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::toupper(c)));
  return out;
}

std::string lowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

bool isWordEq(const Token &t, std::string_view upper) {
  return t.kind == TokenKind::Word && upperAscii(t.value) == upper;
}

bool isIdentLike(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

std::string stripQuotesAndQualifier(std::string_view raw) {
  std::string_view s = raw;
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())) != 0) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())) != 0) s.remove_suffix(1);
  if (const auto dot = s.rfind('.'); dot != std::string_view::npos) {
    s = s.substr(dot + 1);
  }
  if (s.size() >= 2 &&
      ((s.front() == '"' && s.back() == '"') ||
       (s.front() == '`' && s.back() == '`') ||
       (s.front() == '[' && s.back() == ']'))) {
    s = s.substr(1, s.size() - 2);
  }
  return std::string(s);
}

bool isForbiddenStatementHead(std::string_view upper) {
  static constexpr std::array<std::string_view, 28> kForbidden{{"ALTER","ANALYZE","CALL","CHECK","COMMENT","COPY","CREATE","DESC","DESCRIBE","DROP","EXEC","EXECUTE","FLUSH","GRANT","INSERT","LOAD","LOCK","OPTIMIZE","RENAME","REPAIR","REPLACE","REVOKE","SET","SHOW","TABLE","TRUNCATE","UNLOCK","USE"}};
  static_assert(quesail::sql::compiler::isSortedWords(kForbidden));
  return quesail::sql::compiler::containsSortedWord(kForbidden, upper) != 0;
}

bool isClauseFollowingKeyword(std::string_view upper) {
  static constexpr std::array<std::string_view, 52> kClauses{{"AND","APPLY","CLUSTER","CROSS","DISTRIBUTE","ELSE","END","EXCEPT","FETCH","FOR","FORMAT","FROM","FULL","GO","GROUP","HAVING","IN","INNER","INTERSECT","INTO","JOIN","LATERAL","LEFT","LIKE","LIMIT","LOCK","MATCHED","NATURAL","OFFSET","ON","OPTION","OR","ORDER","OUTER","PIVOT","PREWHERE","QUALIFY","RETURNING","RIGHT","SET","SETTINGS","SORT","STRAIGHT_JOIN","THEN","UNION","UNPIVOT","USING","VALUES","WHEN","WHERE","WINDOW","WITH"}};
  static_assert(quesail::sql::compiler::isSortedWords(kClauses));
  return quesail::sql::compiler::containsSortedWord(kClauses, upper) != 0;
}

bool isReservedAliasCandidate(std::string_view upper) {
  if (isCoreReservedKeyword(upper)) return true;
  static constexpr std::array<std::string_view, 34> kShort{{"ALL","AND","ANY","AS","ASC","AT","AVG","BY","DIV","DO","END","FOR","IF","IN","IS","KEY","MAX","MIN","MOD","NEW","NO","NOT","OF","OLD","ON","OR","OUT","ROW","SET","SUM","TO","TOP","USE","XOR"}};
  static_assert(quesail::sql::compiler::isSortedWords(kShort));
  return quesail::sql::compiler::containsSortedWord(kShort, upper) != 0;
}

std::size_t skipLeadingStatementPrefix(const std::vector<Token> &before, std::size_t start) {
  std::size_t i = start;
  while (i < before.size() && (isWordEq(before[i], "EXPLAIN") || isWordEq(before[i], "ANALYZE"))) {
    ++i;
    if (i < before.size() && before[i].kind == TokenKind::Symbol && before[i].value == "(") {
      int depth = 1;
      ++i;
      while (i < before.size() && depth > 0) {
        if (before[i].kind == TokenKind::Symbol && before[i].value == "(") ++depth;
        else if (before[i].kind == TokenKind::Symbol && before[i].value == ")") --depth;
        ++i;
      }
    }
  }
  if (i < before.size() && isWordEq(before[i], "WITH")) {
    ++i;
    if (i < before.size() && isWordEq(before[i], "RECURSIVE")) ++i;
    int depth = 0;
    while (i < before.size()) {
      const auto &tok = before[i];
      if (tok.kind == TokenKind::Symbol && tok.value == "(") {
        ++depth;
        ++i;
        continue;
      }
      if (tok.kind == TokenKind::Symbol && tok.value == ")" && depth > 0) {
        --depth;
        ++i;
        continue;
      }
      if (depth == 0 && (isWordEq(tok, "SELECT") || isWordEq(tok, "INSERT") ||
                         isWordEq(tok, "UPDATE") || isWordEq(tok, "DELETE") ||
                         isWordEq(tok, "MERGE"))) {
        break;
      }
      ++i;
    }
  }
  return i;
}

std::size_t findActiveQueryStart(const std::vector<Token> &before) {
  std::size_t stmtStart = 0;
  for (std::size_t i = 0; i < before.size(); ++i) {
    if (before[i].kind == TokenKind::Symbol && before[i].value == ";") {
      stmtStart = i + 1;
    }
  }
  int unmatchedDepth = 0;
  for (std::size_t i = before.size(); i > stmtStart; --i) {
    const auto &tok = before[i - 1];
    if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      ++unmatchedDepth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      if (unmatchedDepth == 0) {
        stmtStart = i;
        break;
      }
      --unmatchedDepth;
    }
  }
  return skipLeadingStatementPrefix(before, stmtStart);
}

bool fromInsideScalarFunction(const std::vector<Token> &before, std::size_t fromIdx) {
  int depth = 0;
  for (std::size_t i = fromIdx; i > 0; --i) {
    const auto &tok = before[i - 1];
    if (tok.kind == TokenKind::Symbol && tok.value == ")") {
      ++depth;
    } else if (tok.kind == TokenKind::Symbol && tok.value == "(") {
      if (depth == 0) {
        if (i >= 2 && (isWordEq(before[i - 2], "EXTRACT") ||
                       isWordEq(before[i - 2], "SUBSTRING") ||
                       isWordEq(before[i - 2], "TRIM") ||
                       isWordEq(before[i - 2], "OVERLAY") ||
                       isWordEq(before[i - 2], "POSITION"))) {
          return true;
        }
        return false;
      }
      --depth;
    }
  }
  return false;
}

bool deleteFromSupportsAlias(Dialect dialect) {
  const auto &spec = dialectSpecFor(dialect);
  return spec.isFamily(DialectFamily::Postgres) ||
         spec.isFamily(DialectFamily::Oracle) ||
         spec.isFamily(DialectFamily::Db2);
}

bool allowedNameSiteKind(NameCompletionKind kind) noexcept {
  return kind == NameCompletionKind::None ||
         kind == NameCompletionKind::RowSource ||
         kind == NameCompletionKind::Relation ||
         kind == NameCompletionKind::Table;
}

} // namespace

bool autoTableAliasActive(TableAliasSite site, AutoTableAliasMode mode) noexcept {
  if (site == TableAliasSite::None || mode == AutoTableAliasMode::Off) return false;
  if (mode == AutoTableAliasMode::JoinOnly) return site == TableAliasSite::MultiSourceJoin;
  return true;
}

TableAliasSite classifyTableAliasSite(const TableAliasSiteContext &ctx) {
  if (!ctx.options || ctx.options->autoTableAlias == AutoTableAliasMode::Off) {
    return TableAliasSite::None;
  }
  if (ctx.privilegeRelation || ctx.routineHeader || ctx.parameterPrefix || ctx.followingDot ||
      !allowedNameSiteKind(ctx.nameSiteKind) || !ctx.before || ctx.before->empty()) {
    return TableAliasSite::None;
  }

  // Guard against adding a second alias when the token immediately right of the caret already names one.
  if (ctx.nextToken && ctx.nextToken->kind != TokenKind::End) {
    const auto &nt = *ctx.nextToken;
    if (nt.kind == TokenKind::Symbol && nt.value == ".") return TableAliasSite::None;
    if (nt.kind == TokenKind::Identifier) return TableAliasSite::None;
    if (nt.kind == TokenKind::Word) {
      const std::string nu = upperAscii(nt.value);
      if (nu == "AS" || !isClauseFollowingKeyword(nu)) {
        return TableAliasSite::None;
      }
    }
  }

  const auto &before = *ctx.before;
  const std::size_t qStart = findActiveQueryStart(before);
  if (qStart >= before.size()) return TableAliasSite::None;
  const std::string headUpper = (before[qStart].kind == TokenKind::Word)
                                    ? upperAscii(before[qStart].value)
                                    : std::string{};
  if (isForbiddenStatementHead(headUpper)) return TableAliasSite::None;
  // Also guard SHOW/DESCRIBE even if an earlier clause shifted qStart.
  if (headUpper != "SELECT" && headUpper != "UPDATE" && headUpper != "DELETE" &&
      headUpper != "MERGE" && headUpper != "VALUES") {
    return TableAliasSite::None;
  }

  // Walk backwards past any qualifier chain (id . id .) immediately left of the caret.
  std::size_t introIdx = before.size();
  while (introIdx >= 2 && before[introIdx - 1].kind == TokenKind::Symbol &&
         before[introIdx - 1].value == "." && isIdentLike(before[introIdx - 2])) {
    introIdx -= 2;
  }
  if (introIdx == 0) return TableAliasSite::None;
  const auto &intro = before[introIdx - 1];
  const std::string introUpper = (intro.kind == TokenKind::Word) ? upperAscii(intro.value) : std::string{};

  if (introUpper == "JOIN" || introUpper == "STRAIGHT_JOIN") {
    return TableAliasSite::MultiSourceJoin;
  }
  if (intro.kind == TokenKind::Symbol && intro.value == ",") {
    // Only treat comma as a multi-source join when we are inside a FROM clause at the current depth.
    int depth = 0;
    for (std::size_t i = introIdx - 1; i > qStart; --i) {
      const auto &tok = before[i - 1];
      if (tok.kind == TokenKind::Symbol && tok.value == ")") ++depth;
      else if (tok.kind == TokenKind::Symbol && tok.value == "(") {
        if (depth == 0) break;
        --depth;
      } else if (depth == 0) {
        if (isWordEq(tok, "FROM")) {
          if (!fromInsideScalarFunction(before, i - 1)) return TableAliasSite::MultiSourceJoin;
          return TableAliasSite::None;
        }
        if (isWordEq(tok, "SELECT") || isWordEq(tok, "SET") || isWordEq(tok, "WHERE") ||
            isWordEq(tok, "GROUP") || isWordEq(tok, "ORDER") || isWordEq(tok, "HAVING") ||
            isWordEq(tok, "VALUES")) {
          return TableAliasSite::None;
        }
      }
    }
    return TableAliasSite::None;
  }
  if (introUpper == "USING" && headUpper == "MERGE") {
    return TableAliasSite::MultiSourceJoin;
  }
  if (introUpper == "INTO" && introIdx >= 2 && isWordEq(before[introIdx - 2], "MERGE")) {
    return TableAliasSite::SingleSource;
  }
  if (introUpper == "UPDATE" && headUpper == "UPDATE") {
    return TableAliasSite::SingleSource;
  }
  if (introUpper == "FROM") {
    if (fromInsideScalarFunction(before, introIdx - 1)) return TableAliasSite::None;
    if (headUpper == "DELETE") {
      return deleteFromSupportsAlias(ctx.dialect) ? TableAliasSite::SingleSource : TableAliasSite::None;
    }
    if (headUpper == "SELECT") {
      if (ctx.visible) {
        for (const auto &rel : *ctx.visible) {
          if (rel.depth == 0 && !rel.table.pseudo) return TableAliasSite::MultiSourceJoin;
        }
      }
      return TableAliasSite::SingleSource;
    }
    return TableAliasSite::None;
  }

  return TableAliasSite::None;
}

std::unordered_set<std::string> collectUsedTableAliasesLower(
    const std::vector<VisibleRelation> &visible) {
  std::unordered_set<std::string> used;
  for (const auto &rel : visible) {
    if (!rel.alias.empty()) used.insert(lowerAscii(rel.alias));
    if (!rel.table.name.empty()) {
      used.insert(lowerAscii(stripQuotesAndQualifier(rel.table.name.back())));
    }
  }
  return used;
}

std::string generateTableAlias(Dialect dialect,
                               std::string_view tableName,
                               const std::unordered_set<std::string> &usedLower,
                               const CompletionOptions &options) {
  (void)dialect;
  const std::string clean = stripQuotesAndQualifier(tableName);
  std::string base;
  if (options.tableAliasStyle == TableAliasStyle::ShortPrefix) {
    for (unsigned char ch : clean) {
      if (std::isalpha(ch) != 0) {
        base.push_back(static_cast<char>(std::tolower(ch)));
        if (base.size() >= 2) break;
      }
    }
  } else {
    bool takeNext = true;
    unsigned char prev = 0;
    for (unsigned char ch : clean) {
      if (ch == '_' || ch == '-' || ch == ' ') {
        takeNext = true;
      } else if (std::isalpha(ch) != 0) {
        const bool camelBoundary = (std::islower(prev) != 0 && std::isupper(ch) != 0);
        if (takeNext || camelBoundary) {
          base.push_back(static_cast<char>(std::tolower(ch)));
          takeNext = false;
        }
      }
      prev = ch;
    }
  }
  if (base.empty()) {
    for (unsigned char ch : clean) {
      if (std::isalpha(ch) != 0) {
        base.push_back(static_cast<char>(std::tolower(ch)));
        break;
      }
    }
  }
  if (base.empty()) base = "t";

  if (isReservedAliasCandidate(upperAscii(base))) {
    std::string fallback;
    for (unsigned char ch : clean) {
      if (std::isalpha(ch) != 0) {
        fallback.push_back(static_cast<char>(std::tolower(ch)));
        if (fallback.size() >= 3) break;
      }
    }
    if (!fallback.empty() && !isReservedAliasCandidate(upperAscii(fallback))) {
      base = std::move(fallback);
    } else {
      base += "1";
    }
  }

  std::string candidate = base;
  if (usedLower.count(candidate) != 0) {
    for (int i = 2; i < 1000; ++i) {
      std::string next = base + std::to_string(i);
      if (usedLower.count(next) == 0) {
        candidate = std::move(next);
        break;
      }
    }
  }
  return options.tableAliasUppercase ? upperAscii(candidate) : candidate;
}

void appendAutoTableAlias(Dialect dialect,
                          std::string_view tableName,
                          const std::unordered_set<std::string> &usedLower,
                          const CompletionOptions &options,
                          std::string &insertText,
                          std::size_t &cursorPos,
                          std::size_t &selectionLen) {
  const std::string alias = generateTableAlias(dialect, tableName, usedLower, options);
  if (alias.empty()) return;
  const bool emitAs = options.tableAliasUseAs &&
                      !dialectSpecFor(dialect).isFamily(DialectFamily::Oracle);
  const std::string_view sep = emitAs
                                   ? (options.keywordCase == KeywordCase::Lower ? " as " : " AS ")
                                   : " ";
  cursorPos = insertText.size() + sep.size();
  selectionLen = alias.size();
  insertText.append(sep);
  insertText.append(alias);
}

} // namespace quesail::sql::compiler::completion_detail
