#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <utility>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::SourceRange;
using compiler::Token;
using compiler::TokenKind;

std::string toUpperAscii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char ch : text)
    out.push_back(static_cast<char>(std::toupper(ch)));
  return out;
}

bool asciiEqualUpper(std::string_view a, const char *upperB) {
  const std::size_t len = std::strlen(upperB);
  if (a.size() != len) return false;
  for (std::size_t i = 0; i < len; ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

bool containsCaseInsensitive(std::string_view haystack, const char *upperNeedle) {
  const std::size_t nLen = std::strlen(upperNeedle);
  if (nLen == 0 || haystack.size() < nLen) return false;
  for (std::size_t i = 0; i + nLen <= haystack.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < nLen; ++j) {
      if (static_cast<char>(std::toupper(static_cast<unsigned char>(haystack[i + j]))) !=
          upperNeedle[j]) {
        match = false;
        break;
      }
    }
    if (match) return true;
  }
  return false;
}

std::uint64_t fnv1aHashBytes(std::uint64_t seed, std::string_view bytes) {
  for (unsigned char b : bytes) {
    seed ^= b;
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::uint64_t fnv1aHashU64(std::uint64_t seed, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    seed ^= static_cast<unsigned char>((value >> (i * 8)) & 0xffU);
    seed *= 1099511628211ULL;
  }
  return seed;
}

void appendGapTrivia(std::string_view gap, std::vector<GreenTrivia> &out, bool &hadOpaque) {
  std::size_t i = 0;
  while (i < gap.size()) {
    const char ch = gap[i];
    if (ch == '\r' || ch == '\n') {
      const std::size_t start = i;
      while (i < gap.size() && (gap[i] == '\r' || gap[i] == '\n')) ++i;
      out.push_back({SyntaxKind::NewlineTrivia, std::string(gap.substr(start, i - start))});
    } else if (ch == ' ' || ch == '\t' || ch == '\f' || ch == '\v') {
      const std::size_t start = i;
      while (i < gap.size() &&
             (gap[i] == ' ' || gap[i] == '\t' || gap[i] == '\f' || gap[i] == '\v')) {
        ++i;
      }
      out.push_back({SyntaxKind::WhitespaceTrivia, std::string(gap.substr(start, i - start))});
    } else {
      const std::size_t start = i;
      while (i < gap.size() && gap[i] != '\r' && gap[i] != '\n' && gap[i] != ' ' &&
             gap[i] != '\t' && gap[i] != '\f' && gap[i] != '\v') {
        ++i;
      }
      out.push_back({SyntaxKind::OpaqueTrivia, std::string(gap.substr(start, i - start))});
      hadOpaque = true;
    }
  }
}

SyntaxKind classifyCommentTrivia(std::string_view raw) {
  if (raw.size() >= 2 && raw[0] == '/' && raw[1] == '*') return SyntaxKind::BlockCommentTrivia;
  return SyntaxKind::LineCommentTrivia;
}

struct TokenizedLeafStream {
  std::vector<std::shared_ptr<const GreenToken>> tokens;
  std::vector<Diagnostic> diagnostics;
  bool lexClean = true;
};

TokenizedLeafStream lexIntoGreenTokens(Dialect dialect,
                                         std::string_view source,
                                         const LanguageOptions &options,
                                         GreenNodeCache *cache) {
  TokenizedLeafStream stream;
  Compilation comp(dialect, std::string(source), options, "<cst>");
  try {
    lex(comp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &ex) {
    Diagnostic d{DiagnosticCode::LexicalError, {0, source.size()}, ex.what()};
    comp.diagnostics.push_back(std::move(d));
  }

  stream.diagnostics = comp.diagnostics;
  for (const auto &diag : comp.diagnostics) {
    if (diag.severity == DiagnosticSeverity::Error) stream.lexClean = false;
  }

  std::size_t cursor = 0;
  std::vector<GreenTrivia> pendingTrivia;
  bool pendingOpaque = false;

  auto rangeHasLexError = [&](std::size_t begin, std::size_t end) {
    for (const auto &diag : comp.diagnostics) {
      if (diag.code == DiagnosticCode::LexicalError || diag.code == DiagnosticCode::InvalidEncoding) {
        if (diag.range.begin < end && diag.range.end > begin) return true;
        if (diag.range.begin == diag.range.end && diag.range.begin >= begin &&
            diag.range.begin <= end) {
          return true;
        }
      }
    }
    return false;
  };

  auto buildToken = [&](SyntaxKind kind, TokenKind tokenKind, std::string_view text,
                        std::string_view value, std::vector<GreenTrivia> leading,
                        std::vector<GreenTrivia> trailing, bool hasError) {
    if (cache) {
      return cache->internToken(kind, tokenKind, text, value, std::move(leading),
                                std::move(trailing), hasError);
    }
    return GreenToken::make(kind, tokenKind, std::string(text), std::string(value),
                            std::move(leading), std::move(trailing), hasError);
  };

  for (const auto &tok : comp.tokens) {
    if (tok.kind == TokenKind::End) continue;

    const std::size_t tokBegin = std::max(cursor, std::min(tok.range.begin, source.size()));
    const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, source.size()));
    if (tokBegin > cursor) {
      appendGapTrivia(source.substr(cursor, tokBegin - cursor), pendingTrivia, pendingOpaque);
    }

    if (tok.kind == TokenKind::Comment) {
      const std::string_view commentRaw = source.substr(tokBegin, tokEnd - tokBegin);
      pendingTrivia.push_back({classifyCommentTrivia(commentRaw), std::string(commentRaw)});
      cursor = tokEnd;
      continue;
    }

    const std::string_view tokRaw = source.substr(tokBegin, tokEnd - tokBegin);
    const SyntaxKind leafKind =
        (tok.kind == TokenKind::Symbol && tokRaw == ";") ? SyntaxKind::Semicolon : SyntaxKind::Token;
    const bool tokErr = pendingOpaque || rangeHasLexError(tokBegin, tokEnd);
    auto greenTok = buildToken(leafKind, tok.kind, tokRaw, tok.value, std::move(pendingTrivia),
                               {}, tokErr);
    pendingTrivia.clear();
    if (pendingOpaque) {
      stream.lexClean = false;
      pendingOpaque = false;
    }
    stream.tokens.push_back(std::move(greenTok));
    cursor = tokEnd;
  }

  if (cursor < source.size()) {
    appendGapTrivia(source.substr(cursor, source.size() - cursor), pendingTrivia, pendingOpaque);
  }
  if (pendingOpaque) stream.lexClean = false;

  auto eofTok = buildToken(SyntaxKind::EndOfFile, TokenKind::End, "", "", {},
                           std::move(pendingTrivia), pendingOpaque);
  stream.tokens.push_back(std::move(eofTok));
  return stream;
}

bool isWord(const GreenNode::Child &child, const char *upperWord) {
  if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(child)) return false;
  const auto &tok = std::get<std::shared_ptr<const GreenToken>>(child);
  if (tok->tokenKind != TokenKind::Word) return false;
  const std::string_view candidate = tok->value.empty() ? std::string_view(tok->text)
                                                      : std::string_view(tok->value);
  return asciiEqualUpper(candidate, upperWord);
}

bool isSymbol(const GreenNode::Child &child, const char *sym) {
  if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(child)) return false;
  const auto &tok = std::get<std::shared_ptr<const GreenToken>>(child);
  return tok->tokenKind == TokenKind::Symbol && tok->text == sym;
}

bool isGreenToken(const std::shared_ptr<const GreenToken> &tok, TokenKind kind, const char *upperWord) {
  if (!tok || tok->tokenKind != kind) return false;
  if (!upperWord) return true;
  if (kind == TokenKind::Symbol) return tok->text == upperWord;
  const std::string_view candidate = tok->value.empty() ? std::string_view(tok->text)
                                                      : std::string_view(tok->value);
  return asciiEqualUpper(candidate, upperWord);
}

std::string childUpperWord(const GreenNode::Child &child) {
  if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(child)) return {};
  const auto &tok = std::get<std::shared_ptr<const GreenToken>>(child);
  if (tok->tokenKind != TokenKind::Word) return {};
  return toUpperAscii(tok->value.empty() ? std::string_view(tok->text)
                                         : std::string_view(tok->value));
}

bool beginsTransactionOnly(const std::vector<std::shared_ptr<const GreenToken>> &tokens,
                           std::size_t idx) {
  if (idx + 1 >= tokens.size()) return true;
  const auto &next = tokens[idx + 1];
  if (next->kind == SyntaxKind::Semicolon || next->kind == SyntaxKind::EndOfFile) return true;
  return isGreenToken(next, TokenKind::Word, "TRANSACTION") ||
         isGreenToken(next, TokenKind::Word, "WORK") ||
         isGreenToken(next, TokenKind::Word, "DEFERRED") ||
         isGreenToken(next, TokenKind::Word, "IMMEDIATE") ||
         isGreenToken(next, TokenKind::Word, "EXCLUSIVE") ||
         isGreenToken(next, TokenKind::Word, "TRY") ||
         isGreenToken(next, TokenKind::Word, "CATCH");
}

struct ParsedStatementBuilder {
  std::vector<Diagnostic> diagnostics;
  bool lexClean = true;
  GreenNodeCache *cache = nullptr;

  std::shared_ptr<const GreenNode> makeNode(
      SyntaxKind kind,
      std::vector<GreenNode::Child> children,
      std::vector<Diagnostic> diags = {},
      bool hasErrors = false,
      bool endsWithSemicolon = false,
      bool cleanBoundary = true) const {
    if (cache) {
      return cache->internNode(kind, std::move(children), std::move(diags), hasErrors,
                               endsWithSemicolon, cleanBoundary);
    }
    return GreenNode::make(kind, std::move(children), std::move(diags), hasErrors,
                           endsWithSemicolon, cleanBoundary);
  }

  // Build structural clauses inside an item vector of tokens/paren-groups/blocks.
  std::vector<GreenNode::Child> structureClauses(std::vector<GreenNode::Child> items,
                                                 bool insideParen = false) {
    if (items.empty()) return items;

    auto startsClauseAt = [&](std::size_t idx) -> std::optional<SyntaxKind> {
      const std::string w = childUpperWord(items[idx]);
      if (w.empty()) return std::nullopt;
      if (w == "WITH") return SyntaxKind::WithClause;
      if (w == "SELECT") return SyntaxKind::SelectClause;
      if (w == "FROM") return SyntaxKind::FromClause;
      if (w == "WHERE") return SyntaxKind::WhereClause;
      if (w == "GROUP" && idx + 1 < items.size() && isWord(items[idx + 1], "BY"))
        return SyntaxKind::GroupByClause;
      if (w == "HAVING") return SyntaxKind::HavingClause;
      if (w == "WINDOW") return SyntaxKind::WindowClause;
      if (w == "ORDER" && idx + 1 < items.size() && isWord(items[idx + 1], "BY"))
        return SyntaxKind::OrderByClause;
      if (w == "LIMIT" || w == "FETCH" || w == "OFFSET") return SyntaxKind::LimitClause;
      if (w == "RETURNING") return SyntaxKind::ReturningClause;
      if (w == "UNION" || w == "INTERSECT" || w == "EXCEPT") return SyntaxKind::SetOperationClause;
      if (!insideParen) {
        if (w == "INSERT") return SyntaxKind::InsertClause;
        if (w == "UPDATE") return SyntaxKind::UpdateClause;
        if (w == "DELETE") return SyntaxKind::DeleteClause;
        if (w == "MERGE") return SyntaxKind::MergeClause;
        if (w == "CREATE") return SyntaxKind::CreateClause;
        if (w == "ALTER") return SyntaxKind::AlterClause;
        if (w == "DROP") return SyntaxKind::DropClause;
      }
      return std::nullopt;
    };

    auto wrapJoinClauses = [&](std::vector<GreenNode::Child> &fromChildren) {
      std::vector<GreenNode::Child> grouped;
      std::size_t i = 0;
      auto joinLeadCount = [&](std::size_t pos) -> std::size_t {
        const std::string w = childUpperWord(fromChildren[pos]);
        if (w == "JOIN" || w == "STRAIGHT_JOIN") return 1;
        if ((w == "INNER" || w == "LEFT" || w == "RIGHT" || w == "FULL" || w == "CROSS" ||
             w == "NATURAL") &&
            pos + 1 < fromChildren.size()) {
          const std::string w2 = childUpperWord(fromChildren[pos + 1]);
          if (w2 == "JOIN") return 2;
          if (w2 == "OUTER" && pos + 2 < fromChildren.size() &&
              isWord(fromChildren[pos + 2], "JOIN")) {
            return 3;
          }
        }
        return 0;
      };
      while (i < fromChildren.size()) {
        if (const std::size_t lead = joinLeadCount(i); lead > 0) {
          std::vector<GreenNode::Child> joinItems;
          for (std::size_t k = 0; k < lead; ++k) {
            joinItems.push_back(std::move(fromChildren[i++]));
          }
          while (i < fromChildren.size() && joinLeadCount(i) == 0 &&
                 !isSymbol(fromChildren[i], ",")) {
            joinItems.push_back(std::move(fromChildren[i++]));
          }
          grouped.push_back(makeNode(SyntaxKind::JoinClause, std::move(joinItems)));
        } else {
          grouped.push_back(std::move(fromChildren[i++]));
        }
      }
      fromChildren = std::move(grouped);
    };

    auto wrapWithCtes = [&](std::vector<GreenNode::Child> &withChildren) {
      if (withChildren.size() < 2) return;
      std::vector<GreenNode::Child> grouped;
      std::size_t i = 0;
      grouped.push_back(std::move(withChildren[i++])); // WITH
      if (i < withChildren.size() && isWord(withChildren[i], "RECURSIVE")) {
        grouped.push_back(std::move(withChildren[i++]));
      }
      while (i < withChildren.size()) {
        std::vector<GreenNode::Child> cteItems;
        while (i < withChildren.size() && !isSymbol(withChildren[i], ",")) {
          cteItems.push_back(std::move(withChildren[i++]));
        }
        if (!cteItems.empty()) {
          grouped.push_back(makeNode(SyntaxKind::CteDefinition, std::move(cteItems)));
        }
        if (i < withChildren.size() && isSymbol(withChildren[i], ",")) {
          grouped.push_back(std::move(withChildren[i++]));
        }
      }
      withChildren = std::move(grouped);
    };

    std::vector<GreenNode::Child> out;
    std::size_t i = 0;
    while (i < items.size()) {
      const auto clauseKind = startsClauseAt(i);
      if (!clauseKind) {
        out.push_back(std::move(items[i++]));
        continue;
      }

      if (*clauseKind == SyntaxKind::SetOperationClause) {
        std::vector<GreenNode::Child> setChildren;
        setChildren.push_back(std::move(items[i++]));
        if (i < items.size() && (isWord(items[i], "ALL") || isWord(items[i], "DISTINCT"))) {
          setChildren.push_back(std::move(items[i++]));
        }
        out.push_back(makeNode(SyntaxKind::SetOperationClause, std::move(setChildren)));
        continue;
      }

      std::vector<GreenNode::Child> clauseItems;
      clauseItems.push_back(std::move(items[i++]));
      // Keep GROUP BY / ORDER BY pair intact before testing the next clause head.
      if ((*clauseKind == SyntaxKind::GroupByClause || *clauseKind == SyntaxKind::OrderByClause) &&
          i < items.size()) {
        clauseItems.push_back(std::move(items[i++]));
      }

      while (i < items.size()) {
        if (std::holds_alternative<std::shared_ptr<const GreenToken>>(items[i])) {
          const auto &tk = std::get<std::shared_ptr<const GreenToken>>(items[i]);
          if (tk->kind == SyntaxKind::Semicolon) break;
        }
        if (*clauseKind != SyntaxKind::WithClause && startsClauseAt(i)) break;
        if (*clauseKind == SyntaxKind::WithClause) {
          const std::string w = childUpperWord(items[i]);
          if (w == "SELECT" || w == "INSERT" || w == "UPDATE" || w == "DELETE" || w == "MERGE")
            break;
        }
        clauseItems.push_back(std::move(items[i++]));
      }

      if (*clauseKind == SyntaxKind::FromClause) wrapJoinClauses(clauseItems);
      if (*clauseKind == SyntaxKind::WithClause) wrapWithCtes(clauseItems);

      // Phase 34/37: Expression-level & DDL/DML CST refinement
      {
        auto isWordOrIdent = [](const GreenNode::Child &c) {
          if (!std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) return false;
          const auto &tk = std::get<std::shared_ptr<const GreenToken>>(c);
          return tk->tokenKind == TokenKind::Word || tk->tokenKind == TokenKind::Identifier;
        };

        auto isExprAtom = [](const GreenNode::Child &c) {
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
            const auto k = std::get<std::shared_ptr<const GreenNode>>(c)->kind;
            return k == SyntaxKind::FunctionCall || k == SyntaxKind::CaseExpression ||
                   k == SyntaxKind::ParenthesizedGroup || k == SyntaxKind::SubqueryExpression ||
                   k == SyntaxKind::BinaryExpression || k == SyntaxKind::UnaryExpression ||
                   k == SyntaxKind::QualifiedName;
          }
          const auto &tk = std::get<std::shared_ptr<const GreenToken>>(c);
          if (tk->tokenKind == TokenKind::Number || tk->tokenKind == TokenKind::String ||
              tk->tokenKind == TokenKind::Identifier || tk->tokenKind == TokenKind::Parameter ||
              tk->tokenKind == TokenKind::BinaryLiteral) {
            return true;
          }
          if (tk->tokenKind == TokenKind::Word) {
            const std::string w = toUpperAscii(tk->text);
            return w != "WHERE" && w != "HAVING" && w != "ON" && w != "USING" && w != "AND" &&
                   w != "OR" && w != "XOR" && w != "NOT" && w != "IN" && w != "IS" &&
                   w != "BETWEEN" && w != "LIKE" && w != "ILIKE" && w != "AS" &&
                   w != "THEN" && w != "ELSE" && w != "WHEN" && w != "CASE" && w != "END" &&
                   w != "FROM" && w != "GROUP" && w != "ORDER" && w != "SET" && w != "VALUES" &&
                   w != "INTO" && w != "OVER";
          }
          return false;
        };

        auto foldQualifiedNames = [&](std::vector<GreenNode::Child> &seq) {
          std::vector<GreenNode::Child> qOut;
          qOut.reserve(seq.size());
          for (std::size_t k = 0; k < seq.size();) {
            if (k + 2 < seq.size() && isWordOrIdent(seq[k]) && isSymbol(seq[k + 1], ".") &&
                isWordOrIdent(seq[k + 2])) {
              std::vector<GreenNode::Child> parts;
              parts.push_back(std::move(seq[k++]));
              while (k + 1 < seq.size() && isSymbol(seq[k], ".") && isWordOrIdent(seq[k + 1])) {
                parts.push_back(std::move(seq[k++]));
                parts.push_back(std::move(seq[k++]));
              }
              qOut.push_back(makeNode(SyntaxKind::QualifiedName, std::move(parts)));
            } else {
              qOut.push_back(std::move(seq[k++]));
            }
          }
          seq = std::move(qOut);
        };

        auto isNonCallKeyword = [](const std::string &w) {
          return w == "IN" || w == "NOT" || w == "EXISTS" || w == "ANY" || w == "ALL" ||
                 w == "SOME" || w == "AND" || w == "OR" || w == "ON" || w == "USING" ||
                 w == "AS" || w == "VALUES" || w == "OVER" || w == "FILTER" ||
                 w == "SELECT" || w == "FROM" || w == "WHERE" || w == "HAVING" ||
                 w == "WHEN" || w == "THEN" || w == "ELSE" || w == "CASE" || w == "SET";
        };

        auto foldCallsAndOver = [&](std::vector<GreenNode::Child> &seq) {
          std::vector<GreenNode::Child> foldedCalls;
          foldedCalls.reserve(seq.size());
          for (std::size_t k = 0; k < seq.size(); ++k) {
            bool isCallee = false;
            if (k + 1 < seq.size() &&
                std::holds_alternative<std::shared_ptr<const GreenNode>>(seq[k + 1])) {
              const auto &argNode = std::get<std::shared_ptr<const GreenNode>>(seq[k + 1]);
              if (argNode->kind == SyntaxKind::ParenthesizedGroup) {
                if (std::holds_alternative<std::shared_ptr<const GreenToken>>(seq[k])) {
                  const auto &fnTok = std::get<std::shared_ptr<const GreenToken>>(seq[k]);
                  if (fnTok->tokenKind == TokenKind::Word ||
                      fnTok->tokenKind == TokenKind::Identifier) {
                    const std::string w = fnTok->tokenKind == TokenKind::Word
                                              ? toUpperAscii(fnTok->value.empty()
                                                                 ? std::string_view(fnTok->text)
                                                                 : std::string_view(fnTok->value))
                                              : std::string{};
                    isCallee = w.empty() || !isNonCallKeyword(w);
                  }
                } else if (std::holds_alternative<std::shared_ptr<const GreenNode>>(seq[k])) {
                  const auto &calleeNode = std::get<std::shared_ptr<const GreenNode>>(seq[k]);
                  isCallee = calleeNode->kind == SyntaxKind::QualifiedName;
                }
                if (isCallee) {
                  auto argList = makeNode(SyntaxKind::ArgumentList, argNode->children, {},
                                          argNode->hasErrors);
                  foldedCalls.push_back(makeNode(SyntaxKind::FunctionCall,
                                                 {std::move(seq[k]), std::move(argList)}));
                  ++k;
                  continue;
                }
              }
            }
            foldedCalls.push_back(std::move(seq[k]));
          }
          seq = std::move(foldedCalls);

          std::vector<GreenNode::Child> overOut;
          overOut.reserve(seq.size());
          for (std::size_t k = 0; k < seq.size(); ++k) {
            if (k + 1 < seq.size() && isWord(seq[k], "OVER") &&
                (isWordOrIdent(seq[k + 1]) ||
                 (std::holds_alternative<std::shared_ptr<const GreenNode>>(seq[k + 1]) &&
                  std::get<std::shared_ptr<const GreenNode>>(seq[k + 1])->kind ==
                      SyntaxKind::ParenthesizedGroup))) {
              overOut.push_back(makeNode(SyntaxKind::OverClause,
                                         {std::move(seq[k]), std::move(seq[k + 1])}));
              ++k;
              continue;
            }
            overOut.push_back(std::move(seq[k]));
          }
          seq = std::move(overOut);
        };

        auto foldExpressionsByPrecedence = [&](std::vector<GreenNode::Child> &seq,
                                               std::size_t startIdx,
                                               std::size_t endIdx) {
          if (startIdx >= endIdx || endIdx > seq.size()) return;
          std::vector<GreenNode::Child> mid;
          mid.reserve(endIdx - startIdx);
          for (std::size_t k = startIdx; k < endIdx; ++k) mid.push_back(std::move(seq[k]));

          // Pass 1: unary prefix (right-to-left) for NOT / + / - when not preceded by an atom
          auto isUnaryOp = [](const GreenNode::Child &c) {
            return isWord(c, "NOT") || isSymbol(c, "-") || isSymbol(c, "+");
          };
          for (std::size_t k = mid.size(); k >= 2;) {
            --k;
            const std::size_t opIdx = k - 1;
            const bool unaryContext =
                opIdx == 0 ||
                (!isExprAtom(mid[opIdx - 1]) &&
                 !(std::holds_alternative<std::shared_ptr<const GreenNode>>(mid[opIdx - 1]) &&
                   std::get<std::shared_ptr<const GreenNode>>(mid[opIdx - 1])->kind ==
                       SyntaxKind::OverClause));
            if (unaryContext && isUnaryOp(mid[opIdx]) && isExprAtom(mid[opIdx + 1])) {
              auto unaryNode = makeNode(
                  SyntaxKind::UnaryExpression,
                  {std::move(mid[opIdx]), std::move(mid[opIdx + 1])});
              mid[opIdx] = std::move(unaryNode);
              mid.erase(mid.begin() + static_cast<std::ptrdiff_t>(opIdx + 1));
              if (k > mid.size()) k = mid.size();
            }
          }

          auto foldLeftAssoc = [&](auto &&isOpFn) {
            std::vector<GreenNode::Child> outExpr;
            outExpr.reserve(mid.size());
            for (std::size_t k = 0; k < mid.size(); ++k) {
              if (!outExpr.empty() && isExprAtom(outExpr.back()) &&
                  k + 1 < mid.size() && isOpFn(mid[k]) && isExprAtom(mid[k + 1])) {
                auto lhs = std::move(outExpr.back());
                outExpr.pop_back();
                outExpr.push_back(makeNode(
                    SyntaxKind::BinaryExpression,
                    {std::move(lhs), std::move(mid[k]), std::move(mid[k + 1])}));
                ++k;
                continue;
              }
              outExpr.push_back(std::move(mid[k]));
            }
            mid = std::move(outExpr);
          };

          // Pass 2: multiplicative (*, /, %)
          foldLeftAssoc([](const GreenNode::Child &c) {
            return isSymbol(c, "*") || isSymbol(c, "/") || isSymbol(c, "%");
          });
          // Pass 3: additive (+, -, ||)
          foldLeftAssoc([](const GreenNode::Child &c) {
            return isSymbol(c, "+") || isSymbol(c, "-") || isSymbol(c, "||");
          });
          // Pass 4: comparison (=, <>, !=, <, >, <=, >=, LIKE, ILIKE)
          foldLeftAssoc([](const GreenNode::Child &c) {
            if (isSymbol(c, "=") || isSymbol(c, "<>") || isSymbol(c, "!=") ||
                isSymbol(c, "<") || isSymbol(c, ">") || isSymbol(c, "<=") ||
                isSymbol(c, ">=")) {
              return true;
            }
            return isWord(c, "LIKE") || isWord(c, "ILIKE");
          });
          // Pass 5: logical AND
          foldLeftAssoc([](const GreenNode::Child &c) { return isWord(c, "AND"); });
          // Pass 6: logical OR
          foldLeftAssoc([](const GreenNode::Child &c) { return isWord(c, "OR"); });

          seq.erase(seq.begin() + static_cast<std::ptrdiff_t>(startIdx),
                    seq.begin() + static_cast<std::ptrdiff_t>(endIdx));
          seq.insert(seq.begin() + static_cast<std::ptrdiff_t>(startIdx),
                     std::make_move_iterator(mid.begin()),
                     std::make_move_iterator(mid.end()));
        };

        foldQualifiedNames(clauseItems);

        if (*clauseKind == SyntaxKind::CreateClause) {
          bool sawTable = false;
          for (std::size_t k = 0; k < clauseItems.size(); ++k) {
            if (!sawTable) {
              if (isWord(clauseItems[k], "TABLE")) sawTable = true;
              continue;
            }
            if (isWord(clauseItems[k], "AS") || isWord(clauseItems[k], "SELECT") ||
                isWord(clauseItems[k], "WITH")) {
              break;
            }
            if (std::holds_alternative<std::shared_ptr<const GreenNode>>(clauseItems[k])) {
              const auto &groupNode = std::get<std::shared_ptr<const GreenNode>>(clauseItems[k]);
              if (groupNode->kind == SyntaxKind::ParenthesizedGroup &&
                  groupNode->children.size() >= 2) {
                std::vector<GreenNode::Child> listChildren;
                listChildren.push_back(groupNode->children.front()); // '('
                std::size_t m = 1;
                const std::size_t innerEnd =
                    isSymbol(groupNode->children.back(), ")") ? groupNode->children.size() - 1
                                                              : groupNode->children.size();
                while (m < innerEnd) {
                  std::vector<GreenNode::Child> elem;
                  while (m < innerEnd && !isSymbol(groupNode->children[m], ",")) {
                    elem.push_back(groupNode->children[m++]);
                  }
                  if (!elem.empty()) {
                    foldQualifiedNames(elem);
                    foldCallsAndOver(elem);
                    const std::string leadW = childUpperWord(elem.front());
                    const bool isConstraint =
                        leadW == "CONSTRAINT" || leadW == "PRIMARY" || leadW == "FOREIGN" ||
                        leadW == "UNIQUE" || leadW == "CHECK" || leadW == "INDEX" ||
                        leadW == "KEY" || leadW == "FULLTEXT" || leadW == "SPATIAL" ||
                        leadW == "EXCLUDE";
                    listChildren.push_back(makeNode(
                        isConstraint ? SyntaxKind::ConstraintDef : SyntaxKind::ColumnDef,
                        std::move(elem)));
                  }
                  if (m < innerEnd && isSymbol(groupNode->children[m], ",")) {
                    listChildren.push_back(groupNode->children[m++]);
                  }
                }
                if (innerEnd < groupNode->children.size()) {
                  listChildren.push_back(groupNode->children.back()); // ')'
                }
                clauseItems[k] = makeNode(SyntaxKind::ColumnDefList, std::move(listChildren), {},
                                          groupNode->hasErrors);
                break;
              }
            }
          }
        }

        if (*clauseKind == SyntaxKind::InsertClause) {
          std::optional<std::size_t> valuesPos;
          for (std::size_t k = 1; k < clauseItems.size(); ++k) {
            if (!valuesPos && isWord(clauseItems[k], "VALUES")) {
              valuesPos = k;
              continue;
            }
            if (!valuesPos &&
                std::holds_alternative<std::shared_ptr<const GreenNode>>(clauseItems[k])) {
              const auto &grp = std::get<std::shared_ptr<const GreenNode>>(clauseItems[k]);
              if (grp->kind == SyntaxKind::ParenthesizedGroup) {
                clauseItems[k] =
                    makeNode(SyntaxKind::InsertColumnList, grp->children, {}, grp->hasErrors);
              }
            }
          }
          if (valuesPos && *valuesPos < clauseItems.size()) {
            std::vector<GreenNode::Child> valItems;
            for (std::size_t k = *valuesPos; k < clauseItems.size(); ++k) {
              valItems.push_back(std::move(clauseItems[k]));
            }
            clauseItems.resize(*valuesPos);
            clauseItems.push_back(makeNode(SyntaxKind::ValuesClause, std::move(valItems)));
          }
        }

        foldCallsAndOver(clauseItems);

        if (*clauseKind == SyntaxKind::FromClause) {
          for (auto &child : clauseItems) {
            if (std::holds_alternative<std::shared_ptr<const GreenNode>>(child)) {
              const auto &sub = std::get<std::shared_ptr<const GreenNode>>(child);
              if (sub->kind == SyntaxKind::JoinClause) {
                std::vector<GreenNode::Child> jItems = sub->children;
                foldQualifiedNames(jItems);
                foldCallsAndOver(jItems);
                std::size_t onPos = jItems.size();
                for (std::size_t k = 0; k < jItems.size(); ++k) {
                  if (isWord(jItems[k], "ON")) {
                    onPos = k + 1;
                    break;
                  }
                }
                if (onPos < jItems.size()) {
                  foldExpressionsByPrecedence(jItems, onPos, jItems.size());
                }
                child = makeNode(SyntaxKind::JoinClause, std::move(jItems), {}, sub->hasErrors);
              }
            }
          }
        }

        if (*clauseKind == SyntaxKind::WhereClause || *clauseKind == SyntaxKind::HavingClause) {
          foldExpressionsByPrecedence(clauseItems, 1, clauseItems.size());
        }

        if (*clauseKind == SyntaxKind::SelectClause && clauseItems.size() >= 2) {
          std::size_t headIdx = 1;
          while (headIdx < clauseItems.size() &&
                 (isWord(clauseItems[headIdx], "DISTINCT") || isWord(clauseItems[headIdx], "ALL"))) {
            ++headIdx;
          }
          if (headIdx < clauseItems.size()) {
            std::vector<GreenNode::Child> finalSelect;
            finalSelect.reserve(headIdx + 1);
            for (std::size_t k = 0; k < headIdx; ++k) {
              finalSelect.push_back(std::move(clauseItems[k]));
            }
            std::vector<GreenNode::Child> itemListChildren;
            std::size_t p = headIdx;
            while (p < clauseItems.size()) {
              std::vector<GreenNode::Child> singleItem;
              while (p < clauseItems.size() && !isSymbol(clauseItems[p], ",")) {
                singleItem.push_back(std::move(clauseItems[p++]));
              }
              if (!singleItem.empty()) {
                std::size_t exprEnd = singleItem.size();
                if (exprEnd >= 3 && isWord(singleItem[exprEnd - 2], "AS") &&
                    isWordOrIdent(singleItem[exprEnd - 1])) {
                  exprEnd -= 2;
                } else if (exprEnd >= 2 && isWordOrIdent(singleItem[exprEnd - 1]) &&
                           isExprAtom(singleItem[exprEnd - 2]) &&
                           !isWord(singleItem[exprEnd - 1], "ASC") &&
                           !isWord(singleItem[exprEnd - 1], "DESC") &&
                           !isWord(singleItem[exprEnd - 1], "NULL") &&
                           !isWord(singleItem[exprEnd - 1], "END")) {
                  exprEnd -= 1;
                }
                if (exprEnd > 1) {
                  foldExpressionsByPrecedence(singleItem, 0, exprEnd);
                }
                itemListChildren.push_back(
                    makeNode(SyntaxKind::SelectItem, std::move(singleItem)));
              }
              if (p < clauseItems.size() && isSymbol(clauseItems[p], ",")) {
                itemListChildren.push_back(std::move(clauseItems[p++]));
              }
            }
            if (!itemListChildren.empty()) {
              finalSelect.push_back(
                  makeNode(SyntaxKind::SelectItemList, std::move(itemListChildren)));
            }
            clauseItems = std::move(finalSelect);
          }
        }

        if (*clauseKind == SyntaxKind::UpdateClause) {
          std::optional<std::size_t> setPos;
          for (std::size_t k = 1; k < clauseItems.size(); ++k) {
            if (isWord(clauseItems[k], "SET")) {
              setPos = k;
              break;
            }
          }
          if (setPos) {
            std::vector<GreenNode::Child> setChildren;
            setChildren.push_back(std::move(clauseItems[*setPos]));
            std::size_t m = *setPos + 1;
            while (m < clauseItems.size()) {
              std::vector<GreenNode::Child> assign;
              while (m < clauseItems.size() && !isSymbol(clauseItems[m], ",")) {
                assign.push_back(std::move(clauseItems[m++]));
              }
              if (!assign.empty()) {
                bool hasEq = false;
                for (const auto &ac : assign) {
                  if (isSymbol(ac, "=")) {
                    hasEq = true;
                    break;
                  }
                }
                if (hasEq) {
                  setChildren.push_back(makeNode(SyntaxKind::Assignment, std::move(assign)));
                } else {
                  for (auto &ac : assign) setChildren.push_back(std::move(ac));
                }
              }
              if (m < clauseItems.size() && isSymbol(clauseItems[m], ",")) {
                setChildren.push_back(std::move(clauseItems[m++]));
              }
            }
            clauseItems.resize(*setPos);
            clauseItems.push_back(makeNode(SyntaxKind::SetClause, std::move(setChildren)));
          }
        }
      }

      out.push_back(makeNode(*clauseKind, std::move(clauseItems)));
    }
    return out;
  }

  std::shared_ptr<const GreenNode> parseSingleStatement(
      const std::vector<std::shared_ptr<const GreenToken>> &tokens,
      std::size_t &idx,
      std::size_t stmtStartByteOffset) {
    std::vector<GreenNode::Child> rootItems;
    std::vector<Diagnostic> stmtDiagnostics;
    bool stmtHasErrors = false;
    bool endsWithSemicolon = false;
    bool cleanBoundary = true;

    enum class FrameKind { Paren, BeginEnd, CaseExpr };
    struct Frame {
      FrameKind kind;
      std::shared_ptr<const GreenToken> opener;
      std::size_t openerOffset = 0;
      std::vector<GreenNode::Child> items;
    };
    std::vector<Frame> stack;

    auto currentContainer = [&]() -> std::vector<GreenNode::Child> & {
      return stack.empty() ? rootItems : stack.back().items;
    };

    std::size_t runningByteOffset = 0; // Relative to stmtStartByteOffset
    auto pushLeaf = [&](const std::shared_ptr<const GreenToken> &tok,
                        std::vector<GreenNode::Child> &dest) {
      if (tok->hasError) {
        stmtHasErrors = true;
        dest.push_back(makeNode(SyntaxKind::ErrorNode, {tok}, {}, true));
      } else {
        dest.push_back(tok);
      }
      runningByteOffset += tok->widthBytes();
    };

    auto closeTopParen = [&](const std::shared_ptr<const GreenToken> &closer) {
      Frame frame = std::move(stack.back());
      stack.pop_back();
      std::vector<GreenNode::Child> parenChildren;
      parenChildren.push_back(std::move(frame.opener));
      bool isSubquery = !frame.items.empty() &&
                        (isWord(frame.items.front(), "SELECT") ||
                         isWord(frame.items.front(), "WITH"));
      auto structured = structureClauses(std::move(frame.items), /*insideParen=*/true);
      for (auto &c : structured) parenChildren.push_back(std::move(c));
      if (closer) parenChildren.push_back(closer);
      auto node = makeNode(
          isSubquery ? SyntaxKind::SubqueryExpression : SyntaxKind::ParenthesizedGroup,
          std::move(parenChildren));
      currentContainer().push_back(std::move(node));
    };

    auto closeUnclosedFramesAtBoundary = [&](bool atSemicolon) {
      while (!stack.empty()) {
        Frame frame = std::move(stack.back());
        stack.pop_back();
        stmtHasErrors = true;
        std::vector<GreenNode::Child> errChildren;
        errChildren.push_back(frame.opener);
        for (auto &c : frame.items) errChildren.push_back(std::move(c));
        const char *msg = frame.kind == FrameKind::Paren
                              ? "Unclosed '(' before statement end"
                              : "Unclosed block before statement end";
        stmtDiagnostics.push_back(
            {DiagnosticCode::ExpectedToken,
             {frame.openerOffset, runningByteOffset},
             msg,
             frame.kind == FrameKind::Paren ? ")" : "END",
             atSemicolon ? ";" : "<eof>"});
        currentContainer().push_back(
            makeNode(SyntaxKind::ErrorNode, std::move(errChildren), {}, true));
      }
    };

    std::size_t topBlockDepth = 0;
    while (idx < tokens.size()) {
      const auto &tok = tokens[idx];
      if (tok->kind == SyntaxKind::EndOfFile) break;

      if (tok->tokenKind == TokenKind::Symbol && tok->text == "(") {
        const std::size_t openStart = runningByteOffset + tok->leadingWidthBytes();
        runningByteOffset += tok->widthBytes();
        stack.push_back({FrameKind::Paren, tok, openStart, {}});
        ++idx;
        continue;
      }

      if (tok->tokenKind == TokenKind::Symbol && tok->text == ")") {
        if (!stack.empty() && stack.back().kind == FrameKind::Paren) {
          runningByteOffset += tok->widthBytes();
          closeTopParen(tok);
        } else {
          const std::size_t errBegin = runningByteOffset + tok->leadingWidthBytes();
          const std::size_t errEnd = runningByteOffset + tok->leadingWidthBytes() + tok->text.size();
          runningByteOffset += tok->widthBytes();
          stmtHasErrors = true;
          stmtDiagnostics.push_back(
              {DiagnosticCode::ExpectedToken, {errBegin, errEnd}, "Unmatched ')'", "", ")"});
          currentContainer().push_back(
              makeNode(SyntaxKind::ErrorNode, {tok}, {}, true));
        }
        ++idx;
        continue;
      }

      if (isGreenToken(tok, TokenKind::Word, "CASE")) {
        const std::size_t openStart = runningByteOffset + tok->leadingWidthBytes();
        runningByteOffset += tok->widthBytes();
        stack.push_back({FrameKind::CaseExpr, tok, openStart, {}});
        ++idx;
        continue;
      }

      if (isGreenToken(tok, TokenKind::Word, "BEGIN") && !beginsTransactionOnly(tokens, idx)) {
        const std::size_t openStart = runningByteOffset + tok->leadingWidthBytes();
        runningByteOffset += tok->widthBytes();
        stack.push_back({FrameKind::BeginEnd, tok, openStart, {}});
        ++topBlockDepth;
        ++idx;
        continue;
      }

      if (isGreenToken(tok, TokenKind::Word, "END")) {
        const bool isSubBlockEnd =
            idx + 1 < tokens.size() &&
            (isGreenToken(tokens[idx + 1], TokenKind::Word, "IF") ||
             isGreenToken(tokens[idx + 1], TokenKind::Word, "LOOP") ||
             isGreenToken(tokens[idx + 1], TokenKind::Word, "WHILE") ||
             isGreenToken(tokens[idx + 1], TokenKind::Word, "REPEAT") ||
             isGreenToken(tokens[idx + 1], TokenKind::Word, "FOR"));
        if (!stack.empty() &&
            ((stack.back().kind == FrameKind::BeginEnd && !isSubBlockEnd) ||
             stack.back().kind == FrameKind::CaseExpr)) {
          const bool isBeginEnd = stack.back().kind == FrameKind::BeginEnd;
          Frame frame = std::move(stack.back());
          stack.pop_back();
          runningByteOffset += tok->widthBytes();
          if (isBeginEnd && topBlockDepth > 0) --topBlockDepth;
          std::vector<GreenNode::Child> blockChildren;
          blockChildren.push_back(std::move(frame.opener));
          for (auto &c : frame.items) blockChildren.push_back(std::move(c));
          blockChildren.push_back(tok);
          if (isBeginEnd) {
            currentContainer().push_back(
                makeNode(SyntaxKind::BeginEndBlock, std::move(blockChildren)));
          } else {
            currentContainer().push_back(
                makeNode(SyntaxKind::CaseExpression, std::move(blockChildren)));
          }
          ++idx;
          continue;
        }
      }

      if (tok->kind == SyntaxKind::Semicolon) {
        if (topBlockDepth == 0) {
          if (!stack.empty()) {
            closeUnclosedFramesAtBoundary(/*atSemicolon=*/true);
            cleanBoundary = false;
          }
          pushLeaf(tok, rootItems);
          endsWithSemicolon = true;
          ++idx;
          break;
        }
        // Inside BEGIN ... END block, keep semicolon within statement.
        pushLeaf(tok, currentContainer());
        ++idx;
        continue;
      }

      pushLeaf(tok, currentContainer());
      ++idx;
    }

    if (!stack.empty()) {
      closeUnclosedFramesAtBoundary(/*atSemicolon=*/false);
      cleanBoundary = false;
    }

    auto structuredRoot = structureClauses(std::move(rootItems), /*insideParen=*/false);

    // Attach lex diagnostics that fall inside this statement [0, runningByteOffset)
    const std::size_t stmtEndByteOffset = stmtStartByteOffset + runningByteOffset;
    for (const auto &d : diagnostics) {
      if (d.range.begin >= stmtStartByteOffset && d.range.begin < stmtEndByteOffset) {
        Diagnostic rel = d;
        rel.range.begin -= stmtStartByteOffset;
        rel.range.end = (d.range.end >= stmtStartByteOffset)
                            ? std::min(d.range.end - stmtStartByteOffset, runningByteOffset)
                            : 0;
        if (d.severity == DiagnosticSeverity::Error) stmtHasErrors = true;
        stmtDiagnostics.push_back(std::move(rel));
      }
    }
    if (!lexClean && !endsWithSemicolon) cleanBoundary = false;

    return makeNode(SyntaxKind::Statement, std::move(structuredRoot),
                    std::move(stmtDiagnostics), stmtHasErrors, endsWithSemicolon,
                    cleanBoundary);
  }
};

struct SliceParseOutput {
  std::vector<std::shared_ptr<const GreenNode>> statements;
  std::shared_ptr<const GreenToken> eofToken;
  std::vector<Diagnostic> unattributedDiagnostics;
  bool lexClean = true;
};

SliceParseOutput parseSlice(Dialect dialect,
                            std::string_view slice,
                            const LanguageOptions &options,
                            GreenNodeCache *cache,
                            bool preferMainParserEvents = false) {
  SliceParseOutput out;
  TokenizedLeafStream lexed = lexIntoGreenTokens(dialect, slice, options, cache);
  out.lexClean = lexed.lexClean;

  ParsedStatementBuilder builder;
  builder.diagnostics = std::move(lexed.diagnostics);
  builder.lexClean = lexed.lexClean;
  builder.cache = cache;

  std::size_t idx = 0;
  std::size_t stmtOffset = 0;
  while (idx < lexed.tokens.size()) {
    if (lexed.tokens[idx]->kind == SyntaxKind::EndOfFile) {
      out.eofToken = lexed.tokens[idx];
      break;
    }
    auto stmt = builder.parseSingleStatement(lexed.tokens, idx, stmtOffset);
    const std::size_t stmtLen = stmt->widthBytes;
    if (preferMainParserEvents && lexed.tokens.size() <= 8192 &&
        !stmt->hasErrors && stmtLen > 0 && stmtLen <= 65536 &&
        stmtOffset + stmtLen <= slice.size()) {
      const std::string_view stmtSlice = slice.substr(stmtOffset, stmtLen);
      auto mainOut =
          parseSqlCstWithMainParser(dialect, stmtSlice, options, nullptr, {}, cache);
      if (mainOut.compilation && mainOut.compilation->syntaxValid && mainOut.cst.green &&
          !mainOut.cst.green->hasErrors && mainOut.cst.green->widthBytes == stmtLen &&
          mainOut.cst.green->children.size() == 2 &&
          std::holds_alternative<std::shared_ptr<const GreenNode>>(
              mainOut.cst.green->children[0]) &&
          std::holds_alternative<std::shared_ptr<const GreenToken>>(
              mainOut.cst.green->children[1])) {
        const auto &candStmt =
            std::get<std::shared_ptr<const GreenNode>>(mainOut.cst.green->children[0]);
        const auto &candEof =
            std::get<std::shared_ptr<const GreenToken>>(mainOut.cst.green->children[1]);
        if (candStmt->kind == SyntaxKind::Statement && candEof->widthBytes() == 0 &&
            candStmt->widthBytes == stmtLen && candStmt->toText() == stmtSlice &&
            candStmt->endsWithSemicolon == stmt->endsWithSemicolon &&
            candStmt->cleanBoundary == stmt->cleanBoundary) {
          stmt = candStmt;
        }
      }
    }
    stmtOffset += stmtLen;
    out.statements.push_back(std::move(stmt));
  }
  if (!out.eofToken) {
    out.eofToken = cache
        ? cache->internToken(SyntaxKind::EndOfFile, TokenKind::End, "", "", {}, {}, false)
        : GreenToken::make(SyntaxKind::EndOfFile, TokenKind::End, "", "");
  }

  for (const auto &d : builder.diagnostics) {
    if (d.range.begin >= stmtOffset) {
      Diagnostic rel = d;
      rel.range.begin -= stmtOffset;
      rel.range.end = (d.range.end >= stmtOffset) ? (d.range.end - stmtOffset) : 0;
      out.unattributedDiagnostics.push_back(std::move(rel));
    }
  }
  return out;
}

std::shared_ptr<const GreenNode> assembleScriptRoot(
    std::vector<std::shared_ptr<const GreenNode>> statements,
    std::shared_ptr<const GreenToken> eofToken,
    std::vector<Diagnostic> tailDiagsRelativeToEof,
    std::vector<Diagnostic> &outAbsoluteDiagnostics) {
  outAbsoluteDiagnostics.clear();
  std::vector<GreenNode::Child> children;
  children.reserve(statements.size() + 1);
  bool anyError = false;
  std::size_t stmtOffset = 0;
  for (auto &stmt : statements) {
    for (const auto &d : stmt->diagnostics) {
      Diagnostic absD = d;
      absD.range.begin += stmtOffset;
      absD.range.end += stmtOffset;
      outAbsoluteDiagnostics.push_back(std::move(absD));
    }
    if (stmt->hasErrors) anyError = true;
    stmtOffset += stmt->widthBytes;
    children.push_back(std::move(stmt));
  }
  if (eofToken) {
    if (eofToken->hasError) anyError = true;
    children.push_back(std::move(eofToken));
  }
  for (const auto &d : tailDiagsRelativeToEof) {
    Diagnostic absD = d;
    absD.range.begin += stmtOffset;
    absD.range.end += stmtOffset;
    if (absD.severity == DiagnosticSeverity::Error) anyError = true;
    outAbsoluteDiagnostics.push_back(std::move(absD));
  }
  return GreenNode::make(SyntaxKind::Script, std::move(children),
                         std::move(tailDiagsRelativeToEof), anyError, false, true);
}

std::optional<std::pair<std::size_t, std::size_t>> firstAndLastNonTriviaRange(
    const GreenNode::Child &child, std::size_t offset) {
  if (std::holds_alternative<std::shared_ptr<const GreenToken>>(child)) {
    const auto &tok = std::get<std::shared_ptr<const GreenToken>>(child);
    if (tok->kind == SyntaxKind::EndOfFile || tok->text.empty()) return std::nullopt;
    const std::size_t begin = offset + tok->leadingWidthBytes();
    const std::size_t end = begin + tok->text.size();
    return std::make_pair(begin, end);
  }
  const auto &node = std::get<std::shared_ptr<const GreenNode>>(child);
  std::optional<std::pair<std::size_t, std::size_t>> result;
  std::size_t childOff = offset;
  for (const auto &c : node->children) {
    const std::size_t w = std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
                              ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
                              : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
    if (auto sub = firstAndLastNonTriviaRange(c, childOff)) {
      if (!result) result = sub;
      else result->second = sub->second;
    }
    childOff += w;
  }
  return result;
}

bool containsCrossBoundaryTrigger(std::string_view text, std::size_t begin, std::size_t end) {
  if (begin >= end || end > text.size()) return false;
  return containsCaseInsensitive(text.substr(begin, end - begin), "DELIMITER");
}

bool isValidUtf8Buffer(std::string_view input) {
  for (std::size_t i = 0; i < input.size();) {
    const unsigned char c0 = static_cast<unsigned char>(input[i]);
    if (c0 < 0x80) {
      if (c0 == 0) return false;
      ++i;
      continue;
    }
    std::size_t len = 0;
    std::uint32_t cp = 0;
    if (c0 >= 0xc2 && c0 <= 0xdf) {
      len = 2;
      cp = c0 & 0x1fu;
    } else if (c0 >= 0xe0 && c0 <= 0xef) {
      len = 3;
      cp = c0 & 0x0fu;
    } else if (c0 >= 0xf0 && c0 <= 0xf4) {
      len = 4;
      cp = c0 & 0x07u;
    } else {
      return false;
    }
    if (i + len > input.size()) return false;
    for (std::size_t k = 1; k < len; ++k) {
      const unsigned char ck = static_cast<unsigned char>(input[i + k]);
      if ((ck & 0xc0u) != 0x80u) return false;
      cp = (cp << 6) | (ck & 0x3fu);
    }
    if ((len == 2 && cp < 0x80u) || (len == 3 && (cp < 0x800u || (cp >= 0xd800u && cp <= 0xdfffu))) ||
        (len == 4 && (cp < 0x10000u || cp > 0x10ffffu))) {
      return false;
    }
    i += len;
  }
  return true;
}

std::size_t childWidthBytes(const GreenNode::Child &c) {
  return std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
}

bool hasSubBlockEditHazard(std::string_view s) {
  if (s.find('\'') != std::string::npos ||
      s.find('"') != std::string::npos ||
      s.find('`') != std::string::npos ||
      s.find('(') != std::string::npos ||
      s.find(')') != std::string::npos ||
      s.find(';') != std::string::npos ||
      s.find("--") != std::string::npos ||
      s.find("/*") != std::string::npos ||
      s.find("*/") != std::string::npos) {
    return true;
  }
  return containsCaseInsensitive(s, "BEGIN") ||
         containsCaseInsensitive(s, "END") ||
         containsCaseInsensitive(s, "DELIMITER");
}

struct SubBlockSpliceOutcome {
  bool matched = false;
  std::shared_ptr<const GreenNode> newNode;
  std::size_t reusedInnerBlocks = 0;
  std::size_t reparsedInnerBlocks = 0;
};

SubBlockSpliceOutcome trySpliceInnerContainer(
    const std::shared_ptr<const GreenNode> &node,
    std::size_t nodeAbsBegin,
    std::size_t editBegin,
    std::size_t editEnd,
    std::ptrdiff_t delta,
    Dialect dialect,
    const std::string &newText,
    const LanguageOptions &options,
    GreenNodeCache *cache) {
  if (!node) return {};

  auto makeRebuiltNode = [&](const GreenNode &orig,
                             std::vector<GreenNode::Child> children) {
    bool childErr = false;
    for (const auto &ch : children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
        const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
        if (sub && sub->hasErrors) {
          childErr = true;
          break;
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        if (tk && tk->hasError) {
          childErr = true;
          break;
        }
      }
    }
    return cache
               ? cache->internNode(orig.kind, std::move(children), {}, childErr,
                                   orig.endsWithSemicolon, orig.cleanBoundary)
               : GreenNode::make(orig.kind, std::move(children), {}, childErr,
                                 orig.endsWithSemicolon, orig.cleanBoundary);
  };

  // First try deepest child covering [editBegin, editEnd].
  std::size_t off = nodeAbsBegin;
  std::size_t enclosingIdx = std::size_t(-1);
  std::size_t enclosingBegin = 0;
  std::size_t enclosingEnd = 0;
  for (std::size_t i = 0; i < node->children.size(); ++i) {
    const std::size_t w = childWidthBytes(node->children[i]);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(node->children[i])) {
      if (off <= editBegin && editEnd <= off + w) {
        enclosingIdx = i;
        enclosingBegin = off;
        enclosingEnd = off + w;
        break;
      }
    }
    off += w;
  }

  if (enclosingIdx != std::size_t(-1)) {
    const auto &childNode =
        std::get<std::shared_ptr<const GreenNode>>(node->children[enclosingIdx]);
    auto deeper = trySpliceInnerContainer(childNode, enclosingBegin, editBegin, editEnd,
                                          delta, dialect, newText, options, cache);
    if (deeper.matched) {
      std::vector<GreenNode::Child> updated = node->children;
      updated[enclosingIdx] = std::move(deeper.newNode);
      deeper.newNode = makeRebuiltNode(*node, std::move(updated));
      return deeper;
    }

    // Case 1: WithClause containing >= 2 CteDefinitions -> reparse only inner subquery (...) of edited CTE.
    if (node->kind == SyntaxKind::WithClause &&
        childNode->kind == SyntaxKind::CteDefinition &&
        enclosingBegin < editBegin && editEnd < enclosingEnd) {
      std::size_t cteCount = 0;
      for (const auto &c : node->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
          const auto &g = std::get<std::shared_ptr<const GreenNode>>(c);
          if (g && g->kind == SyntaxKind::CteDefinition) ++cteCount;
        }
      }
      if (cteCount >= 2) {
        std::size_t pOff = enclosingBegin;
        for (std::size_t pi = 0; pi < childNode->children.size(); ++pi) {
          const std::size_t pw = childWidthBytes(childNode->children[pi]);
          if (std::holds_alternative<std::shared_ptr<const GreenNode>>(
                  childNode->children[pi])) {
            const auto &pNode =
                std::get<std::shared_ptr<const GreenNode>>(childNode->children[pi]);
            if (pNode &&
                (pNode->kind == SyntaxKind::SubqueryExpression ||
                 pNode->kind == SyntaxKind::ParenthesizedGroup) &&
                pOff < editBegin && editEnd < pOff + pw &&
                pNode->children.size() >= 2 &&
                std::holds_alternative<std::shared_ptr<const GreenToken>>(
                    pNode->children.front()) &&
                std::holds_alternative<std::shared_ptr<const GreenToken>>(
                    pNode->children.back())) {
              const auto &openTok =
                  std::get<std::shared_ptr<const GreenToken>>(pNode->children.front());
              const auto &closeTok =
                  std::get<std::shared_ptr<const GreenToken>>(pNode->children.back());
              const std::size_t innerSafeStart =
                  pOff + openTok->leadingWidthBytes() + openTok->text.size();
              const std::size_t innerSafeEnd =
                  pOff + pw - closeTok->trailingWidthBytes() - closeTok->text.size();
              const std::ptrdiff_t newParenLenS =
                  static_cast<std::ptrdiff_t>(pw) + delta;
              if (innerSafeStart <= editBegin && editEnd <= innerSafeEnd &&
                  newParenLenS > 0 && pOff + static_cast<std::size_t>(newParenLenS) <= newText.size()) {
                const std::size_t newParenLen = static_cast<std::size_t>(newParenLenS);
                const std::string_view slice(newText.data() + pOff, newParenLen);
                SliceParseOutput sub =
                    parseSlice(dialect, slice, options, cache, /*preferMainParserEvents=*/false);
                if (sub.lexClean && sub.statements.size() == 1 && sub.eofToken &&
                    sub.eofToken->widthBytes() == 0 &&
                    sub.unattributedDiagnostics.empty() &&
                    !sub.statements[0]->hasErrors &&
                    sub.statements[0]->children.size() == 1 &&
                    std::holds_alternative<std::shared_ptr<const GreenNode>>(
                        sub.statements[0]->children[0])) {
                  const auto &newParen =
                      std::get<std::shared_ptr<const GreenNode>>(sub.statements[0]->children[0]);
                  if (newParen &&
                      (newParen->kind == SyntaxKind::SubqueryExpression ||
                       newParen->kind == SyntaxKind::ParenthesizedGroup) &&
                      newParen->widthBytes == newParenLen) {
                    std::vector<GreenNode::Child> cteUpdated = childNode->children;
                    cteUpdated[pi] = newParen;
                    auto rebuiltCte = makeRebuiltNode(*childNode, std::move(cteUpdated));
                    std::vector<GreenNode::Child> withUpdated = node->children;
                    withUpdated[enclosingIdx] = std::move(rebuiltCte);
                    return SubBlockSpliceOutcome{
                        true, makeRebuiltNode(*node, std::move(withUpdated)),
                        cteCount - 1, 1};
                  }
                }
              }
              break;
            }
          }
          pOff += pw;
        }
      }
    }

    // Case 2: Container holding >= 2 BeginEndBlocks -> reparse only the edited BeginEndBlock.
    if (childNode->kind == SyntaxKind::BeginEndBlock &&
        enclosingBegin < editBegin && editEnd < enclosingEnd &&
        childNode->children.size() >= 2 &&
        std::holds_alternative<std::shared_ptr<const GreenToken>>(
            childNode->children.front()) &&
        std::holds_alternative<std::shared_ptr<const GreenToken>>(
            childNode->children.back())) {
      std::size_t blockCount = 0;
      for (const auto &c : node->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
          const auto &g = std::get<std::shared_ptr<const GreenNode>>(c);
          if (g && g->kind == SyntaxKind::BeginEndBlock) ++blockCount;
        }
      }
      if (blockCount >= 2) {
        const auto &openTok =
            std::get<std::shared_ptr<const GreenToken>>(childNode->children.front());
        const auto &closeTok =
            std::get<std::shared_ptr<const GreenToken>>(childNode->children.back());
        const std::size_t bodyStart =
            enclosingBegin + openTok->leadingWidthBytes() + openTok->text.size();
        const std::size_t bodyEnd =
            enclosingEnd - closeTok->trailingWidthBytes() - closeTok->text.size();
        const std::ptrdiff_t newBlkLenS =
            static_cast<std::ptrdiff_t>(enclosingEnd - enclosingBegin) + delta;
        if (bodyStart <= editBegin && editEnd <= bodyEnd && newBlkLenS > 0 &&
            enclosingBegin + static_cast<std::size_t>(newBlkLenS) <= newText.size()) {
          const std::size_t newBlkLen = static_cast<std::size_t>(newBlkLenS);
          const std::string_view slice(newText.data() + enclosingBegin, newBlkLen);
          SliceParseOutput sub =
              parseSlice(dialect, slice, options, cache, /*preferMainParserEvents=*/false);
          if (sub.lexClean && sub.statements.size() == 1 && sub.eofToken &&
              sub.eofToken->widthBytes() == 0 &&
              sub.unattributedDiagnostics.empty() &&
              !sub.statements[0]->hasErrors &&
              sub.statements[0]->children.size() == 1 &&
              std::holds_alternative<std::shared_ptr<const GreenNode>>(
                  sub.statements[0]->children[0])) {
            const auto &newBlk =
                std::get<std::shared_ptr<const GreenNode>>(sub.statements[0]->children[0]);
            if (newBlk && newBlk->kind == SyntaxKind::BeginEndBlock &&
                newBlk->widthBytes == newBlkLen) {
              std::vector<GreenNode::Child> updated = node->children;
              updated[enclosingIdx] = newBlk;
              return SubBlockSpliceOutcome{
                  true, makeRebuiltNode(*node, std::move(updated)), blockCount - 1, 1};
            }
          }
        }
      }
    }
  }

  return {};
}

} // namespace

const char *syntaxKindName(SyntaxKind kind) {
  switch (kind) {
  case SyntaxKind::WhitespaceTrivia: return "WhitespaceTrivia";
  case SyntaxKind::NewlineTrivia: return "NewlineTrivia";
  case SyntaxKind::LineCommentTrivia: return "LineCommentTrivia";
  case SyntaxKind::BlockCommentTrivia: return "BlockCommentTrivia";
  case SyntaxKind::OpaqueTrivia: return "OpaqueTrivia";
  case SyntaxKind::Token: return "Token";
  case SyntaxKind::Semicolon: return "Semicolon";
  case SyntaxKind::EndOfFile: return "EndOfFile";
  case SyntaxKind::Script: return "Script";
  case SyntaxKind::Statement: return "Statement";
  case SyntaxKind::WithClause: return "WithClause";
  case SyntaxKind::CteDefinition: return "CteDefinition";
  case SyntaxKind::SelectClause: return "SelectClause";
  case SyntaxKind::FromClause: return "FromClause";
  case SyntaxKind::JoinClause: return "JoinClause";
  case SyntaxKind::WhereClause: return "WhereClause";
  case SyntaxKind::GroupByClause: return "GroupByClause";
  case SyntaxKind::HavingClause: return "HavingClause";
  case SyntaxKind::WindowClause: return "WindowClause";
  case SyntaxKind::OrderByClause: return "OrderByClause";
  case SyntaxKind::LimitClause: return "LimitClause";
  case SyntaxKind::ReturningClause: return "ReturningClause";
  case SyntaxKind::SetOperationClause: return "SetOperationClause";
  case SyntaxKind::InsertClause: return "InsertClause";
  case SyntaxKind::UpdateClause: return "UpdateClause";
  case SyntaxKind::DeleteClause: return "DeleteClause";
  case SyntaxKind::MergeClause: return "MergeClause";
  case SyntaxKind::CreateClause: return "CreateClause";
  case SyntaxKind::AlterClause: return "AlterClause";
  case SyntaxKind::DropClause: return "DropClause";
  case SyntaxKind::BeginEndBlock: return "BeginEndBlock";
  case SyntaxKind::ParenthesizedGroup: return "ParenthesizedGroup";
  case SyntaxKind::SubqueryExpression: return "SubqueryExpression";
  case SyntaxKind::SelectItemList: return "SelectItemList";
  case SyntaxKind::SelectItem: return "SelectItem";
  case SyntaxKind::FunctionCall: return "FunctionCall";
  case SyntaxKind::ArgumentList: return "ArgumentList";
  case SyntaxKind::CaseExpression: return "CaseExpression";
  case SyntaxKind::BinaryExpression: return "BinaryExpression";
  case SyntaxKind::UnaryExpression: return "UnaryExpression";
  case SyntaxKind::QualifiedName: return "QualifiedName";
  case SyntaxKind::OverClause: return "OverClause";
  case SyntaxKind::ColumnDefList: return "ColumnDefList";
  case SyntaxKind::ColumnDef: return "ColumnDef";
  case SyntaxKind::ConstraintDef: return "ConstraintDef";
  case SyntaxKind::InsertColumnList: return "InsertColumnList";
  case SyntaxKind::ValuesClause: return "ValuesClause";
  case SyntaxKind::SetClause: return "SetClause";
  case SyntaxKind::Assignment: return "Assignment";
  case SyntaxKind::ErrorNode: return "ErrorNode";
  }
  return "Unknown";
}

std::shared_ptr<const GreenToken> GreenToken::make(
    SyntaxKind kind,
    compiler::TokenKind tokenKind,
    std::string text,
    std::string value,
    std::vector<GreenTrivia> leadingTrivia,
    std::vector<GreenTrivia> trailingTrivia,
    bool hasError,
    std::uint32_t textSymbol,
    std::uint32_t valueSymbol) {
  auto tok = std::make_shared<GreenToken>();
  tok->kind = kind;
  tok->tokenKind = tokenKind;
  tok->text = std::move(text);
  tok->value = std::move(value);
  tok->leadingTrivia = std::move(leadingTrivia);
  tok->trailingTrivia = std::move(trailingTrivia);
  tok->hasError = hasError;
  tok->textSymbol = textSymbol;
  tok->valueSymbol = valueSymbol;
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(tok->kind));
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(tok->tokenKind));
  h = fnv1aHashU64(h, tok->hasError ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, tok->text.size());
  h = fnv1aHashBytes(h, tok->text);
  h = fnv1aHashU64(h, tok->value.size());
  h = fnv1aHashBytes(h, tok->value);
  h = fnv1aHashU64(h, tok->leadingTrivia.size());
  for (const auto &t : tok->leadingTrivia) {
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(t.kind));
    h = fnv1aHashU64(h, t.text.size());
    h = fnv1aHashBytes(h, t.text);
  }
  h = fnv1aHashU64(h, tok->trailingTrivia.size());
  for (const auto &t : tok->trailingTrivia) {
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(t.kind));
    h = fnv1aHashU64(h, t.text.size());
    h = fnv1aHashBytes(h, t.text);
  }
  tok->contentHash = h;
  return tok;
}

std::size_t GreenToken::leadingWidthBytes() const {
  std::size_t sum = 0;
  for (const auto &t : leadingTrivia) sum += t.widthBytes();
  return sum;
}

std::size_t GreenToken::trailingWidthBytes() const {
  std::size_t sum = 0;
  for (const auto &t : trailingTrivia) sum += t.widthBytes();
  return sum;
}

std::size_t GreenToken::widthBytes() const {
  return leadingWidthBytes() + text.size() + trailingWidthBytes();
}

void GreenToken::appendText(std::string &out) const {
  for (const auto &t : leadingTrivia) out.append(t.text);
  out.append(text);
  for (const auto &t : trailingTrivia) out.append(t.text);
}

std::string GreenToken::toText() const {
  std::string out;
  out.reserve(widthBytes());
  appendText(out);
  return out;
}

std::shared_ptr<const GreenNode> GreenNode::make(SyntaxKind kind,
                                                 std::vector<Child> children,
                                                 std::vector<Diagnostic> diagnostics,
                                                 bool hasErrors,
                                                 bool endsWithSemicolon,
                                                 bool cleanBoundary) {
  auto node = std::make_shared<GreenNode>();
  node->kind = kind;
  node->children = std::move(children);
  node->diagnostics = std::move(diagnostics);
  node->endsWithSemicolon = endsWithSemicolon;
  node->cleanBoundary = cleanBoundary;
  bool err = hasErrors;
  std::size_t totalWidth = 0;
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(kind));
  for (const auto &c : node->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      const auto &tok = std::get<std::shared_ptr<const GreenToken>>(c);
      totalWidth += tok->widthBytes();
      if (tok->hasError) err = true;
      h = fnv1aHashU64(h, 0ULL);
      h = fnv1aHashU64(h, tok->contentHash);
    } else {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c);
      totalWidth += sub->widthBytes;
      if (sub->hasErrors) err = true;
      h = fnv1aHashU64(h, 1ULL);
      h = fnv1aHashU64(h, sub->contentHash);
    }
  }
  node->widthBytes = totalWidth;
  node->hasErrors = err;
  const std::uint64_t flags = (err ? 1ULL : 0ULL) |
                              ((endsWithSemicolon ? 1ULL : 0ULL) << 1) |
                              ((cleanBoundary ? 1ULL : 0ULL) << 2);
  node->contentHash = fnv1aHashU64(h, flags);
  return node;
}

void GreenNode::appendText(std::string &out) const {
  for (const auto &c : children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      std::get<std::shared_ptr<const GreenToken>>(c)->appendText(out);
    } else {
      std::get<std::shared_ptr<const GreenNode>>(c)->appendText(out);
    }
  }
}

std::string GreenNode::toText() const {
  std::string out;
  out.reserve(widthBytes);
  appendText(out);
  return out;
}

std::shared_ptr<const RedNode> RedNode::makeRoot(std::shared_ptr<const GreenNode> root) {
  auto red = std::make_shared<RedNode>();
  red->green = std::move(root);
  red->offset = 0;
  return red;
}

SyntaxKind RedNode::kind() const {
  if (token) return token->kind;
  if (green) return green->kind;
  return SyntaxKind::EndOfFile;
}

std::size_t RedNode::widthBytes() const {
  if (token) return token->widthBytes();
  if (green) return green->widthBytes;
  return 0;
}

SourceRange RedNode::fullRange() const { return {offset, offset + widthBytes()}; }

SourceRange RedNode::textRange() const {
  if (token) {
    const std::size_t begin = offset + token->leadingWidthBytes();
    return {begin, begin + token->text.size()};
  }
  if (!green) return {offset, offset};
  if (auto span = firstAndLastNonTriviaRange(green, offset)) {
    return {span->first, span->second};
  }
  return {offset, offset};
}

bool RedNode::containsError() const {
  if (token) return token->hasError || kind() == SyntaxKind::ErrorNode;
  if (green) return green->hasErrors || green->kind == SyntaxKind::ErrorNode;
  return false;
}

std::vector<std::shared_ptr<const RedNode>> RedNode::children() const {
  std::vector<std::shared_ptr<const RedNode>> out;
  if (!green) return out;
  out.reserve(green->children.size());
  std::size_t childOffset = offset;
  auto selfPtr = shared_from_this();
  for (const auto &c : green->children) {
    auto child = std::make_shared<RedNode>();
    child->parent = selfPtr;
    child->offset = childOffset;
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      child->token = std::get<std::shared_ptr<const GreenToken>>(c);
      childOffset += child->token->widthBytes();
    } else {
      child->green = std::get<std::shared_ptr<const GreenNode>>(c);
      childOffset += child->green->widthBytes;
    }
    out.push_back(std::move(child));
  }
  return out;
}

std::string RedNode::toText() const {
  if (token) return token->toText();
  if (green) return green->toText();
  return {};
}

std::shared_ptr<const RedNode> RedNode::deepestNodeAt(std::size_t byteOffset) const {
  const auto selfPtr = shared_from_this();
  for (const auto &c : children()) {
    const SourceRange full = c->fullRange();
    if (full.begin < full.end && byteOffset >= full.begin && byteOffset < full.end) {
      return c->deepestNodeAt(byteOffset);
    }
  }
  // If cursor sits right at EOF / end of node, prefer last non-EOF token if touching.
  if (byteOffset == offset + widthBytes()) {
    const auto kids = children();
    for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
      if ((*it)->kind() == SyntaxKind::EndOfFile) continue;
      if ((*it)->widthBytes() > 0) return (*it)->deepestNodeAt(byteOffset);
    }
  }
  return selfPtr;
}

std::shared_ptr<const RedNode> RedNode::deepestTokenAt(std::size_t byteOffset) const {
  auto node = deepestNodeAt(byteOffset);
  if (node && node->isToken()) return node;
  if (node) {
    const auto kids = node->children();
    if (!kids.empty()) return kids.front()->deepestTokenAt(byteOffset);
  }
  return node;
}

CstParseResult parseSqlCst(Dialect dialect,
                           std::string_view source,
                           LanguageOptions options,
                           GreenNodeCache *cache) {
  SliceParseOutput sliceOut = parseSlice(dialect, source, options, cache);
  CstParseResult result;
  result.green = assembleScriptRoot(std::move(sliceOut.statements),
                                    std::move(sliceOut.eofToken),
                                    std::move(sliceOut.unattributedDiagnostics),
                                    result.diagnostics);
  return result;
}

CstParseResult parseSqlCst(Dialect dialect,
                           std::string_view source,
                           LanguageOptions options) {
  GreenNodeCache localCache;
  return parseSqlCst(dialect, source, options, &localCache);
}

namespace {

bool hasNewlineInside(std::string_view text) {
  return text.find('\n') != std::string_view::npos || text.find('\r') != std::string_view::npos;
}

std::string foldPlaceholder(SyntaxKind kind, std::string_view slice) {
  if (kind == SyntaxKind::CteDefinition) {
    // Extract CTE name cleanly if possible
    std::size_t i = 0;
    while (i < slice.size() && std::isspace(static_cast<unsigned char>(slice[i]))) ++i;
    std::size_t j = i;
    while (j < slice.size() && !std::isspace(static_cast<unsigned char>(slice[j])) &&
           slice[j] != '(') {
      ++j;
    }
    if (j > i) return std::string(slice.substr(i, j - i)) + " (...)";
  }
  if (kind == SyntaxKind::BeginEndBlock) return "BEGIN ... END";
  if (kind == SyntaxKind::SubqueryExpression) return "(SELECT ...)";
  if (kind == SyntaxKind::WithClause) return "WITH ...";
  return "...";
}

void collectFoldRegions(const RedNode &node,
                        std::string_view source,
                        std::vector<CstFoldRegion> &out) {
  const SyntaxKind k = node.kind();
  const bool foldableKind = k == SyntaxKind::Statement || k == SyntaxKind::WithClause ||
                            k == SyntaxKind::CteDefinition || k == SyntaxKind::SubqueryExpression ||
                            k == SyntaxKind::BeginEndBlock || k == SyntaxKind::ParenthesizedGroup ||
                            k == SyntaxKind::ColumnDefList;
  if (foldableKind) {
    const SourceRange r = node.textRange();
    if (r.end > r.begin && r.end <= source.size()) {
      const std::string_view slice = source.substr(r.begin, r.end - r.begin);
      if (hasNewlineInside(slice) && slice.size() > 16) {
        out.push_back({k, r, foldPlaceholder(k, slice)});
      }
    }
  }
  for (const auto &c : node.children()) {
    if (!c->isToken()) collectFoldRegions(*c, source, out);
  }
}

std::string makeBreadcrumbLabel(const RedNode &node, std::string_view source) {
  const SourceRange r = node.textRange();
  std::string preview;
  if (r.end > r.begin && r.end <= source.size()) {
    std::string_view sv = source.substr(r.begin, std::min<std::size_t>(r.end - r.begin, 48));
    for (char ch : sv) {
      if (ch == '\r' || ch == '\n' || ch == '\t') {
        if (!preview.empty() && preview.back() != ' ') preview.push_back(' ');
      } else {
        preview.push_back(ch);
      }
    }
  }
  switch (node.kind()) {
  case SyntaxKind::Statement: return preview.empty() ? "Statement" : preview;
  case SyntaxKind::WithClause: return "WITH";
  case SyntaxKind::CteDefinition: {
    std::size_t sp = preview.find_first_of(" \t(");
    return sp != std::string::npos ? "CTE " + preview.substr(0, sp) : "CTE";
  }
  case SyntaxKind::SelectClause: return "SELECT";
  case SyntaxKind::FromClause: return "FROM";
  case SyntaxKind::JoinClause: return "JOIN";
  case SyntaxKind::WhereClause: return "WHERE";
  case SyntaxKind::GroupByClause: return "GROUP BY";
  case SyntaxKind::HavingClause: return "HAVING";
  case SyntaxKind::WindowClause: return "WINDOW";
  case SyntaxKind::OrderByClause: return "ORDER BY";
  case SyntaxKind::LimitClause: return "LIMIT";
  case SyntaxKind::ReturningClause: return "RETURNING";
  case SyntaxKind::SetOperationClause: return "SET OP";
  case SyntaxKind::BeginEndBlock: return "BEGIN ... END";
  case SyntaxKind::SubqueryExpression: return "(SELECT ...)";
  case SyntaxKind::ParenthesizedGroup: return "(...)";
  case SyntaxKind::SelectItemList: return "SelectItems";
  case SyntaxKind::SelectItem: return preview.empty() ? "SelectItem" : preview;
  case SyntaxKind::FunctionCall: return preview.empty() ? "Call" : preview;
  case SyntaxKind::ArgumentList: return "(args)";
  case SyntaxKind::CaseExpression: return "CASE ... END";
  case SyntaxKind::BinaryExpression: return preview.empty() ? "BinaryExpr" : preview;
  case SyntaxKind::UnaryExpression: return preview.empty() ? "UnaryExpr" : preview;
  case SyntaxKind::QualifiedName: return preview.empty() ? "Name" : preview;
  case SyntaxKind::OverClause: return "OVER";
  case SyntaxKind::ColumnDefList: return "(Columns)";
  case SyntaxKind::ColumnDef: {
    std::size_t sp = preview.find_first_of(" \t");
    return sp != std::string::npos ? "Column " + preview.substr(0, sp) : "Column";
  }
  case SyntaxKind::ConstraintDef: return "Constraint";
  case SyntaxKind::InsertColumnList: return "(Columns)";
  case SyntaxKind::ValuesClause: return "VALUES";
  case SyntaxKind::SetClause: return "SET";
  case SyntaxKind::Assignment: return preview.empty() ? "Assignment" : preview;
  case SyntaxKind::ErrorNode: return "Error";
  default: return syntaxKindName(node.kind());
  }
}

} // namespace

std::vector<CstFoldRegion> computeCstFoldRegions(const RedNode &root, std::string_view source) {
  std::vector<CstFoldRegion> regions;
  collectFoldRegions(root, source, regions);
  return regions;
}

std::vector<CstBreadcrumb> computeCstBreadcrumbs(const RedNode &root,
                                                 std::size_t byteOffset,
                                                 std::string_view source) {
  std::vector<CstBreadcrumb> crumbs;
  auto leaf = root.deepestNodeAt(byteOffset);
  std::vector<std::shared_ptr<const RedNode>> chain;
  for (auto cur = leaf; cur != nullptr; cur = cur->parentNode()) {
    if (cur->isToken() || cur->kind() == SyntaxKind::Script) continue;
    chain.push_back(cur);
  }
  std::reverse(chain.begin(), chain.end());
  for (const auto &n : chain) {
    const SourceRange r = n->textRange();
    if (r.begin < r.end) crumbs.push_back({n->kind(), r, makeBreadcrumbLabel(*n, source)});
  }
  return crumbs;
}

std::vector<SourceRange> computeCstSelectionChain(const RedNode &root, SourceRange selection) {
  std::vector<SourceRange> chain;
  auto pushUnique = [&](SourceRange r) {
    if (r.end <= r.begin) return;
    if (chain.empty() || chain.back().begin != r.begin || chain.back().end != r.end) {
      chain.push_back(r);
    }
  };
  auto leaf = root.deepestNodeAt(selection.begin);
  for (auto cur = leaf; cur != nullptr; cur = cur->parentNode()) {
    const SourceRange tr = cur->textRange();
    const SourceRange fr = cur->fullRange();
    if (tr.begin <= selection.begin && selection.end <= tr.end) pushUnique(tr);
    if (fr.begin <= selection.begin && selection.end <= fr.end &&
        cur->kind() == SyntaxKind::Statement) {
      pushUnique(fr);
    }
  }
  const SourceRange rootRange = root.fullRange();
  pushUnique(rootRange);
  return chain;
}

IncrementalCstSession::IncrementalCstSession(Dialect dialect,
                                             std::string initialSql,
                                             LanguageOptions options,
                                             bool preferMainParserEvents)
    : dialect_(dialect),
      options_(options),
      preferMainParserEvents_(preferMainParserEvents),
      cache_(std::make_shared<GreenNodeCache>()) {
  reset(std::move(initialSql));
}

void IncrementalCstSession::setPreferMainParserEvents(bool enabled) {
  if (preferMainParserEvents_ == enabled) return;
  preferMainParserEvents_ = enabled;
  reset(text_);
}

GreenCacheStats IncrementalCstSession::cacheStats() const {
  return cache_ ? cache_->stats() : GreenCacheStats{};
}

void IncrementalCstSession::reset(std::string sql) {
  text_ = std::move(sql);
  SliceParseOutput sliceOut =
      parseSlice(dialect_, text_, options_, cache_.get(), preferMainParserEvents_);
  green_ = assembleScriptRoot(std::move(sliceOut.statements),
                              std::move(sliceOut.eofToken),
                              std::move(sliceOut.unattributedDiagnostics),
                              diagnostics_);
  std::size_t stmts = 0;
  for (const auto &c : green_->children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) ++stmts;
  }
  stats_ = {stmts, 0, stmts};
}

IncrementalCstStats IncrementalCstSession::applyEdit(const TextChange &change) {
  const std::size_t clampedBegin = std::min(change.range.begin, text_.size());
  const std::size_t clampedEnd = std::max(clampedBegin, std::min(change.range.end, text_.size()));
  const std::string oldText = text_;
  text_.replace(clampedBegin, clampedEnd - clampedBegin, change.replacement);

  const std::ptrdiff_t delta = static_cast<std::ptrdiff_t>(change.replacement.size()) -
                               static_cast<std::ptrdiff_t>(clampedEnd - clampedBegin);

  // Extract old top-level statements + trailing EOF token.
  std::vector<std::shared_ptr<const GreenNode>> oldStmts;
  std::shared_ptr<const GreenToken> oldEof;
  if (green_) {
    for (const auto &c : green_->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
        oldStmts.push_back(std::get<std::shared_ptr<const GreenNode>>(c));
      } else {
        oldEof = std::get<std::shared_ptr<const GreenToken>>(c);
      }
    }
  }

  // Single-statement sub-block incremental path (multi-CTE / multi-BEGIN..END blocks).
  const bool hasDelimiter = containsCaseInsensitive(oldText, "DELIMITER") ||
                            containsCaseInsensitive(text_, "DELIMITER");
  if (oldStmts.size() == 1 && !hasDelimiter &&
      isValidUtf8Buffer(oldText) && isValidUtf8Buffer(text_) &&
      !hasSubBlockEditHazard(change.replacement) &&
      !hasSubBlockEditHazard(
          std::string_view(oldText).substr(clampedBegin, clampedEnd - clampedBegin))) {
    const std::size_t oldStmtWidth = oldStmts[0]->widthBytes;
    if (clampedEnd <= oldStmtWidth) {
      auto spliced = trySpliceInnerContainer(oldStmts[0], 0, clampedBegin, clampedEnd, delta,
                                             dialect_, text_, options_, cache_.get());
      const std::size_t oldEofWidth = oldEof ? oldEof->widthBytes() : 0;
      if (spliced.matched && spliced.newNode &&
          spliced.newNode->widthBytes + oldEofWidth == text_.size()) {
        std::vector<Diagnostic> nextDiags;
        std::vector<Diagnostic> tailDiags =
            green_ ? green_->diagnostics : std::vector<Diagnostic>{};
        auto candidateRoot = assembleScriptRoot(
            {spliced.newNode}, oldEof, std::move(tailDiags), nextDiags);
        if (candidateRoot && candidateRoot->toText() == text_) {
          green_ = std::move(candidateRoot);
          diagnostics_ = std::move(nextDiags);
          stats_ = {1, 0, 1, spliced.reusedInnerBlocks, spliced.reparsedInnerBlocks};
          return stats_;
        }
      }
    }
  }

  // Fallback to full reparse when empty, single statement, invalid UTF-8, or DELIMITER directive.
  if (oldStmts.size() <= 1 || hasDelimiter ||
      !isValidUtf8Buffer(oldText) || !isValidUtf8Buffer(text_)) {
    SliceParseOutput full =
        parseSlice(dialect_, text_, options_, cache_.get(), preferMainParserEvents_);
    green_ = assembleScriptRoot(std::move(full.statements),
                                std::move(full.eofToken),
                                std::move(full.unattributedDiagnostics),
                                diagnostics_);
    std::size_t stmts = 0;
    for (const auto &c : green_->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) ++stmts;
    }
    stats_ = {stmts, 0, stmts};
    return stats_;
  }

  // Compute statement byte start/end offsets in oldText.
  std::vector<std::size_t> oldStmtBegin(oldStmts.size(), 0);
  std::vector<std::size_t> oldStmtEnd(oldStmts.size(), 0);
  {
    std::size_t off = 0;
    for (std::size_t i = 0; i < oldStmts.size(); ++i) {
      oldStmtBegin[i] = off;
      off += oldStmts[i]->widthBytes;
      oldStmtEnd[i] = off;
    }
  }

  // Reuse clean prefix statements strictly before clampedBegin.
  std::size_t prefixCount = 0;
  while (prefixCount < oldStmts.size() &&
         oldStmtEnd[prefixCount] <= clampedBegin &&
         oldStmts[prefixCount]->endsWithSemicolon &&
         oldStmts[prefixCount]->cleanBoundary &&
         !containsCrossBoundaryTrigger(oldText, oldStmtBegin[prefixCount],
                                       oldStmtEnd[prefixCount])) {
    ++prefixCount;
  }

  const std::size_t reparseStart =
      prefixCount < oldStmts.size() ? oldStmtBegin[prefixCount] : oldStmtEnd.back();

  // Fast path: edit strictly inside trailing EOF whitespace/comments after all statements.
  if (prefixCount == oldStmts.size() && clampedBegin >= oldStmtEnd.back()) {
    SliceParseOutput tail = parseSlice(dialect_,
                                       std::string_view(text_).substr(reparseStart),
                                       options_,
                                       cache_.get(),
                                       preferMainParserEvents_);
    std::vector<std::shared_ptr<const GreenNode>> finalStmts = oldStmts;
    const std::size_t reparsedCount = tail.statements.size();
    for (auto &s : tail.statements) finalStmts.push_back(std::move(s));
    green_ = assembleScriptRoot(std::move(finalStmts), std::move(tail.eofToken),
                                std::move(tail.unattributedDiagnostics), diagnostics_);
    stats_ = {green_->children.size() - 1, oldStmts.size(), reparsedCount};
    return stats_;
  }

  // Find candidate suffix index >= prefixCount strictly starting at/after clampedEnd.
  std::size_t candidateSuffixIdx = prefixCount;
  while (candidateSuffixIdx < oldStmts.size() && oldStmtBegin[candidateSuffixIdx] < clampedEnd) {
    ++candidateSuffixIdx;
  }
  // Never start suffix on an unclosed/dirty previous boundary.
  while (candidateSuffixIdx < oldStmts.size() && candidateSuffixIdx > 0 &&
         (!oldStmts[candidateSuffixIdx - 1]->endsWithSemicolon ||
          !oldStmts[candidateSuffixIdx - 1]->cleanBoundary)) {
    ++candidateSuffixIdx;
  }

  while (candidateSuffixIdx <= oldStmts.size()) {
    const std::size_t newReparseEnd =
        candidateSuffixIdx < oldStmts.size()
            ? static_cast<std::size_t>(
                  static_cast<std::ptrdiff_t>(oldStmtBegin[candidateSuffixIdx]) + delta)
            : text_.size();

    if (newReparseEnd > text_.size() || newReparseEnd < reparseStart) {
      candidateSuffixIdx = oldStmts.size();
      continue;
    }

    const std::string_view midSlice(text_.data() + reparseStart, newReparseEnd - reparseStart);
    SliceParseOutput mid = parseSlice(
        dialect_, midSlice, options_, cache_.get(), preferMainParserEvents_);

    const bool atFullEof = (candidateSuffixIdx == oldStmts.size());
    const bool cleanSuffixSplice =
        !atFullEof && mid.lexClean && !mid.statements.empty() &&
        mid.statements.back()->endsWithSemicolon && mid.statements.back()->cleanBoundary &&
        mid.eofToken && mid.eofToken->widthBytes() == 0 && mid.unattributedDiagnostics.empty();

    if (atFullEof || cleanSuffixSplice) {
      std::vector<std::shared_ptr<const GreenNode>> finalStmts;
      const std::size_t suffixCount = atFullEof ? 0 : (oldStmts.size() - candidateSuffixIdx);
      finalStmts.reserve(prefixCount + mid.statements.size() + suffixCount);

      for (std::size_t i = 0; i < prefixCount; ++i) finalStmts.push_back(oldStmts[i]);
      for (auto &s : mid.statements) finalStmts.push_back(std::move(s));
      for (std::size_t i = candidateSuffixIdx; i < oldStmts.size(); ++i)
        finalStmts.push_back(oldStmts[i]);

      std::shared_ptr<const GreenToken> finalEof = atFullEof ? std::move(mid.eofToken) : oldEof;
      std::vector<Diagnostic> tailDiags =
          atFullEof ? std::move(mid.unattributedDiagnostics)
                    : (green_ ? green_->diagnostics : std::vector<Diagnostic>{});

      green_ = assembleScriptRoot(std::move(finalStmts), std::move(finalEof),
                                  std::move(tailDiags), diagnostics_);
      stats_ = {
          prefixCount + mid.statements.size() + suffixCount,
          prefixCount + suffixCount,
          mid.statements.size()};
      return stats_;
    }

    ++candidateSuffixIdx;
  }

  // Defensive fallback (unreachable because atFullEof always accepts).
  reset(text_);
  return stats_;
}

} // namespace quesail::sql::cst
