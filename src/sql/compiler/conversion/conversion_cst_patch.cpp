// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "conversion_helpers_internal.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace conversion_detail {
namespace {

struct BytePatch {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string replacement;
};

struct FlatToken {
  TokenKind kind = TokenKind::End;
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string_view raw;
  std::vector<std::string_view> leadingComments;
  std::vector<std::string_view> trailingComments;
};

void collectGreenTokens(const cst::GreenNode &node, std::string_view src,
                        std::size_t &cursor, std::vector<FlatToken> &out) {
  for (const auto &child : node.children) {
    if (const auto *tp = std::get_if<std::shared_ptr<const cst::GreenToken>>(&child)) {
      if (!*tp) continue;
      const auto &tok = **tp;
      FlatToken ft;
      ft.kind = tok.tokenKind;
      std::size_t pos = cursor;
      for (const auto &tr : tok.leadingTrivia) {
        if (tr.kind == cst::SyntaxKind::LineCommentTrivia ||
            tr.kind == cst::SyntaxKind::BlockCommentTrivia) {
          ft.leadingComments.push_back(src.substr(pos, tr.text.size()));
        }
        pos += tr.text.size();
      }
      ft.begin = pos;
      ft.end = pos + tok.text.size();
      ft.raw = (ft.end <= src.size()) ? src.substr(ft.begin, tok.text.size()) : std::string_view{};
      pos = ft.end;
      for (const auto &tr : tok.trailingTrivia) {
        if (tr.kind == cst::SyntaxKind::LineCommentTrivia ||
            tr.kind == cst::SyntaxKind::BlockCommentTrivia) {
          ft.trailingComments.push_back(src.substr(pos, tr.text.size()));
        }
        pos += tr.text.size();
      }
      cursor = pos;
      if (tok.kind == cst::SyntaxKind::Token && tok.tokenKind != TokenKind::End) {
        out.push_back(std::move(ft));
      }
    } else if (const auto *np = std::get_if<std::shared_ptr<const cst::GreenNode>>(&child)) {
      if (*np) collectGreenTokens(**np, src, cursor, out);
    }
  }
}

std::string reQuoteIdentifier(std::string_view raw, Dialect target) {
  if (raw.size() < 2) return std::string(raw);
  std::string inner;
  const char open = raw.front();
  const char close = raw.back();
  if ((open == '`' && close == '`') || (open == '"' && close == '"')) {
    for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
      inner.push_back(raw[i]);
      if (raw[i] == open && i + 2 < raw.size() && raw[i + 1] == open) ++i;
    }
  } else if (open == '[' && close == ']') {
    for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
      inner.push_back(raw[i]);
      if (raw[i] == ']' && i + 2 < raw.size() && raw[i + 1] == ']') ++i;
    }
  } else {
    return std::string(raw);
  }
  if (mysqlFamily(target)) {
    std::string out = "`";
    for (char c : inner) {
      out.push_back(c);
      if (c == '`') out.push_back('`');
    }
    out.push_back('`');
    return out;
  }
  std::string out = "\"";
  for (char c : inner) {
    out.push_back(c);
    if (c == '"') out.push_back('"');
  }
  out.push_back('"');
  return out;
}

bool isDigits(std::string_view s) {
  if (s.empty()) return false;
  for (char c : s) {
    if (!std::isdigit(static_cast<unsigned char>(c))) return false;
  }
  return true;
}

std::string attachBoundaryComments(const std::vector<FlatToken> &tokens,
                                   const std::string &canonicalSql) {
  std::string prefix;
  if (!tokens.empty()) {
    for (const auto &c : tokens.front().leadingComments) {
      prefix.append(c);
      if (prefix.empty() || prefix.back() != '\n') prefix.push_back('\n');
    }
  }
  std::string suffix;
  if (!tokens.empty()) {
    for (const auto &c : tokens.back().trailingComments) {
      suffix.push_back(' ');
      suffix.append(c);
    }
  }
  if (prefix.empty() && suffix.empty()) return canonicalSql;
  if (!suffix.empty() && !canonicalSql.empty() && canonicalSql.back() == ';') {
    return prefix + canonicalSql + suffix;
  }
  return prefix + canonicalSql + suffix;
}

bool isSourceDialectOnlyFunc(Dialect source, Dialect target, std::string_view upper) {
  const bool targetOracle = dialectSpecFor(target).isFamily(DialectFamily::Oracle);
  const bool targetMySql = mysqlFamily(target);
  const bool targetMsSql = dialectSpecFor(target).isFamily(DialectFamily::SqlServer);
  const bool targetSqlite = dialectSpecFor(target).isFamily(DialectFamily::Sqlite);
  if (upper == "NVL" && !targetOracle) return true;
  if (upper == "IFNULL" && !targetMySql && !targetSqlite) return true;
  if (upper == "ISNULL" && !targetMsSql) return true;
  if (upper == "GETDATE" && !targetMsSql) return true;
  if (upper == "UCASE" && !targetMySql) return true;
  if (upper == "LCASE" && !targetMySql) return true;
  if (upper == "LOCATE" && !targetMySql) return true;
  if (upper == "CHARINDEX" && !targetMsSql) return true;
  if (upper == "STRPOS" && !dialectSpecFor(target).isFamily(DialectFamily::Postgres)) return true;
  if (upper == "IIF" && !targetMsSql && !targetSqlite) return true;
  if (upper == "IF" && source != target && !targetMySql && !targetSqlite) return true;
  if (upper == "DATEDIFF" && !targetMySql && !targetMsSql) return true;
  if (upper == "DATE_FORMAT" && !targetMySql) return true;
  if (upper == "DECODE" && !targetOracle) return true;
  return false;
}

bool hasCompatibleShape(const ModelProgram &patched, const ModelProgram &canonical) {
  if (patched.roots.size() != canonical.roots.size() || patched.roots.empty()) return false;
  for (std::size_t i = 0; i < patched.roots.size(); ++i) {
    const auto pr = patched.roots[i];
    const auto cr = canonical.roots[i];
    if (!pr || !cr || pr > patched.queries.size() || cr > canonical.queries.size()) return false;
    const auto &pq = patched.queries[pr - 1];
    const auto &cq = canonical.queries[cr - 1];
    if (pq.kind != cq.kind) return false;
    if (pq.kind == StatementKind::Select) {
      if (pq.projections.size() != cq.projections.size()) return false;
      if (pq.tables.size() != cq.tables.size()) return false;
    }
  }
  return true;
}

} // namespace

CstPatchOutcome applyCstLosslessPatch(
    Dialect source, Dialect target,
    const LanguageOptions &sourceLanguage,
    const LanguageOptions &targetLanguage,
    std::string_view rawSourceSlice,
    const std::string &canonicalSql,
    const ModelProgram &convertedProgram,
    const CatalogSnapshot *verifyCatalog,
    NameResolutionContext verifyNames) {
  if (rawSourceSlice.empty()) return {canonicalSql, false};

  const auto cst = cst::parseSqlCst(source, std::string(rawSourceSlice), sourceLanguage);
  if (!cst.green) return {canonicalSql, false};

  std::vector<FlatToken> tokens;
  std::size_t cursor = 0;
  collectGreenTokens(*cst.green, rawSourceSlice, cursor, tokens);
  if (tokens.empty()) return {canonicalSql, false};

  const bool targetOracle = dialectSpecFor(target).isFamily(DialectFamily::Oracle);
  const bool targetMySql = mysqlFamily(target);
  const bool targetMsSql = dialectSpecFor(target).isFamily(DialectFamily::SqlServer);
  const bool targetPg = dialectSpecFor(target).isFamily(DialectFamily::Postgres);
  const bool targetSqlite = dialectSpecFor(target).isFamily(DialectFamily::Sqlite);

  std::vector<BytePatch> patches;
  bool blocked = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &tok = tokens[i];
    const bool precededByDot = (i > 0 && tokens[i - 1].raw == ".");
    const bool followedByParen = (i + 1 < tokens.size() && tokens[i + 1].raw == "(");

    if (tok.kind == TokenKind::Identifier && source != target && !tok.raw.empty()) {
      const char ch = tok.raw.front();
      if (ch == '`' || ch == '[' || ch == '"') {
        const std::string requoted = reQuoteIdentifier(tok.raw, target);
        if (requoted != tok.raw) {
          patches.push_back({tok.begin, tok.end, requoted});
        }
      }
      continue;
    }

    if (tok.kind != TokenKind::Word || precededByDot) continue;
    const std::string up = asciiUpper(tok.raw);

    if (followedByParen) {
      if ((up == "NVL" && !targetOracle) ||
          (up == "IFNULL" && !targetMySql && !targetSqlite) ||
          (up == "ISNULL" && !targetMsSql)) {
        patches.push_back({tok.begin, tok.end, "COALESCE"});
        continue;
      }
      if (up == "GETDATE" && !targetMsSql && i + 2 < tokens.size() && tokens[i + 2].raw == ")") {
        patches.push_back({tok.begin, tokens[i + 2].end, "CURRENT_TIMESTAMP"});
        i += 2;
        continue;
      }
      if (up == "SUBSTR" && targetMsSql) {
        patches.push_back({tok.begin, tok.end, "SUBSTRING"});
        continue;
      }
      if (up == "LEN" && !targetMsSql) {
        patches.push_back({tok.begin, tok.end, "LENGTH"});
        continue;
      }
      if (up == "UCASE" && !targetMySql) {
        patches.push_back({tok.begin, tok.end, "UPPER"});
        continue;
      }
      if (up == "LCASE" && !targetMySql) {
        patches.push_back({tok.begin, tok.end, "LOWER"});
        continue;
      }
      if (isSourceDialectOnlyFunc(source, target, up)) {
        blocked = true;
        break;
      }
      continue;
    }

    if (up == "SYSDATE" && !targetOracle && dialectSpecFor(source).isFamily(DialectFamily::Oracle)) {
      patches.push_back({tok.begin, tok.end, "CURRENT_TIMESTAMP"});
      continue;
    }
    if (up == "VARCHAR2" && !targetOracle) {
      patches.push_back({tok.begin, tok.end, "VARCHAR"});
      continue;
    }
    if (up == "NVARCHAR2" && !targetOracle) {
      patches.push_back({tok.begin, tok.end, "NVARCHAR"});
      continue;
    }
    if (up == "NUMBER" && (targetPg || targetSqlite)) {
      patches.push_back({tok.begin, tok.end, "NUMERIC"});
      continue;
    }
    if (up == "CLOB" && (targetPg || targetMySql || targetSqlite)) {
      patches.push_back({tok.begin, tok.end, "TEXT"});
      continue;
    }
    if (up == "LIMIT" && (targetOracle || targetMsSql) && i + 1 < tokens.size() &&
        tokens[i + 1].kind == TokenKind::Number && isDigits(tokens[i + 1].raw)) {
      const bool hasExtra = (i + 2 < tokens.size() &&
                             (tokens[i + 2].raw == "," || asciiUpper(tokens[i + 2].raw) == "OFFSET"));
      if (!hasExtra) {
        std::string repl = "FETCH FIRST ";
        repl.append(tokens[i + 1].raw);
        repl += " ROWS ONLY";
        patches.push_back({tok.begin, tokens[i + 1].end, std::move(repl)});
        ++i;
        continue;
      }
    }
  }

  if (blocked) {
    return {attachBoundaryComments(tokens, canonicalSql), false};
  }

  std::sort(patches.begin(), patches.end(),
            [](const BytePatch &a, const BytePatch &b) { return a.begin < b.begin; });
  for (std::size_t i = 1; i < patches.size(); ++i) {
    if (patches[i].begin < patches[i - 1].end) {
      return {attachBoundaryComments(tokens, canonicalSql), false};
    }
  }

  std::string patched(rawSourceSlice);
  for (auto it = patches.rbegin(); it != patches.rend(); ++it) {
    patched.replace(it->begin, it->end - it->begin, it->replacement);
  }

  auto recheck = compile(target, patched, targetLanguage, verifyCatalog, std::move(verifyNames));
  if (recheck && recheck->ok() && hasCompatibleShape(recheck->model, convertedProgram)) {
    return {std::move(patched), true};
  }

  return {attachBoundaryComments(tokens, canonicalSql), false};
}

} // namespace conversion_detail
} // namespace quesail::sql::compiler
