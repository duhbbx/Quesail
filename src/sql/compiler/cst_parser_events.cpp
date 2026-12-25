#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <unordered_map>

namespace quesail::sql::cst {
namespace {

using compiler::Compilation;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::NameResolutionContext;
using compiler::TokenKind;

bool asciiEqUpper(std::string_view a, const char *upperB) {
  const std::size_t len = std::strlen(upperB);
  if (a.size() != len) return false;
  for (std::size_t i = 0; i < len; ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

bool isWordEntry(const std::shared_ptr<const GreenToken> &tok, const char *upperWord) {
  if (!tok || tok->tokenKind != TokenKind::Word) return false;
  const std::string_view cand =
      tok->value.empty() ? std::string_view(tok->text) : std::string_view(tok->value);
  return asciiEqUpper(cand, upperWord);
}

bool isBeginsTxOnly(const std::vector<std::shared_ptr<const GreenToken>> &toks, std::size_t idx) {
  if (idx + 1 >= toks.size()) return true;
  const auto &next = toks[idx + 1];
  if (!next || next->kind == SyntaxKind::Semicolon || next->kind == SyntaxKind::EndOfFile)
    return true;
  return isWordEntry(next, "TRANSACTION") || isWordEntry(next, "WORK") ||
         isWordEntry(next, "DEFERRED") || isWordEntry(next, "IMMEDIATE") ||
         isWordEntry(next, "EXCLUSIVE") || isWordEntry(next, "TRY") ||
         isWordEntry(next, "CATCH");
}

int syntaxKindPriority(SyntaxKind kind) noexcept {
  switch (kind) {
  case SyntaxKind::Statement: return 0;
  case SyntaxKind::CreateClause:
  case SyntaxKind::AlterClause:
  case SyntaxKind::DropClause:
  case SyntaxKind::InsertClause:
  case SyntaxKind::UpdateClause:
  case SyntaxKind::DeleteClause:
  case SyntaxKind::MergeClause:
  case SyntaxKind::CreateTableClause:
  case SyntaxKind::ViewClause:
  case SyntaxKind::TriggerClause:
  case SyntaxKind::PackageSpec:
  case SyntaxKind::PackageBody:
  case SyntaxKind::DialectStatement:
  case SyntaxKind::TruncateClause:
  case SyntaxKind::TransactionClause:
  case SyntaxKind::BeginEndBlock: return 1;
  case SyntaxKind::WithClause:
  case SyntaxKind::SelectClause:
  case SyntaxKind::FromClause:
  case SyntaxKind::JoinClause:
  case SyntaxKind::WhereClause:
  case SyntaxKind::GroupByClause:
  case SyntaxKind::HavingClause:
  case SyntaxKind::WindowClause:
  case SyntaxKind::OrderByClause:
  case SyntaxKind::LimitClause:
  case SyntaxKind::ReturningClause:
  case SyntaxKind::SetOperationClause:
  case SyntaxKind::ValuesClause:
  case SyntaxKind::PartitionClause:
  case SyntaxKind::StorageClause:
  case SyntaxKind::IndexDef:
  case SyntaxKind::AlterAction:
  case SyntaxKind::RoutineHeader:
  case SyntaxKind::DeclareSection:
  case SyntaxKind::ExceptionBlock:
  case SyntaxKind::DialectClause:
  case SyntaxKind::ConflictClause:
  case SyntaxKind::MergeActionClause:
  case SyntaxKind::OptionClause:
  case SyntaxKind::SetClause: return 2;
  case SyntaxKind::CteDefinition:
  case SyntaxKind::ColumnDefList:
  case SyntaxKind::ParameterList:
  case SyntaxKind::CursorDecl:
  case SyntaxKind::IfStatement:
  case SyntaxKind::LoopStatement:
  case SyntaxKind::VarDecl:
  case SyntaxKind::ReturnStatement:
  case SyntaxKind::AssignStatement:
  case SyntaxKind::CallStatement:
  case SyntaxKind::EmbeddedSqlStatement:
  case SyntaxKind::InsertColumnList: return 3;
  case SyntaxKind::SelectItemList: return 4;
  case SyntaxKind::SelectItem:
  case SyntaxKind::ColumnDef:
  case SyntaxKind::ConstraintDef:
  case SyntaxKind::Assignment: return 5;
  case SyntaxKind::SubqueryExpression:
  case SyntaxKind::ParenthesizedGroup:
  case SyntaxKind::OverClause:
  case SyntaxKind::TypeSpec:
  case SyntaxKind::CastExpression:
  case SyntaxKind::LiteralExpression:
  case SyntaxKind::CaseExpression: return 6;
  case SyntaxKind::BinaryExpression:
  case SyntaxKind::UnaryExpression:
  case SyntaxKind::FunctionCall: return 7;
  case SyntaxKind::ArgumentList: return 8;
  case SyntaxKind::QualifiedName: return 9;
  case SyntaxKind::ErrorNode: return 10;
  case SyntaxKind::Missing: return 11;
  default: return 11;
  }
}

SyntaxKind classifyComment(std::string_view raw) {
  if (raw.size() >= 2 && raw[0] == '/' && raw[1] == '*') return SyntaxKind::BlockCommentTrivia;
  return SyntaxKind::LineCommentTrivia;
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

struct TokenSpanEntry {
  std::shared_ptr<const GreenToken> token;
  std::size_t textBegin = 0;
  std::size_t textEnd = 0;
};

struct MappedSpan {
  SyntaxKind kind = SyntaxKind::Statement;
  std::size_t loTok = 0;
  std::size_t hiTok = 0;
  std::size_t order = 0;
};

void emitSpanRangeEvents(
    CstEventStream &stream,
    const std::vector<TokenSpanEntry> &tokens,
    const std::vector<MappedSpan> &spans,
    const std::vector<ParserMissingSite> &missingSites,
    std::size_t &missingIdx,
    std::size_t rangeStartTok,
    std::size_t rangeEndTok,
    std::size_t &spanIdx,
    const std::vector<Diagnostic> &diagnostics,
    bool lexClean) {
  std::size_t tokPos = rangeStartTok;

  auto computeStmtCleanBoundary = [&](std::size_t lo, std::size_t hi) -> bool {
    int paren = 0;
    int bracket = 0;
    int caseDepth = 0;
    int beginDepth = 0;
    bool tokErr = false;
    for (std::size_t i = lo; i < hi; ++i) {
      const auto &tk = tokens[i].token;
      if (tk->hasError) tokErr = true;
      if (tk->tokenKind == TokenKind::Symbol) {
        if (tk->text == "(") ++paren;
        else if (tk->text == ")") { if (--paren < 0) return false; }
        else if (tk->text == "[") ++bracket;
        else if (tk->text == "]") { if (--bracket < 0) return false; }
      } else if (tk->tokenKind == TokenKind::Word) {
        if (isWordEntry(tk, "CASE")) {
          ++caseDepth;
        } else if (isWordEntry(tk, "BEGIN")) {
          bool txOnly = (i + 1 >= hi) ||
                        tokens[i + 1].token->kind == SyntaxKind::Semicolon ||
                        isWordEntry(tokens[i + 1].token, "TRANSACTION") ||
                        isWordEntry(tokens[i + 1].token, "WORK") ||
                        isWordEntry(tokens[i + 1].token, "DEFERRED") ||
                        isWordEntry(tokens[i + 1].token, "IMMEDIATE") ||
                        isWordEntry(tokens[i + 1].token, "EXCLUSIVE") ||
                        isWordEntry(tokens[i + 1].token, "TRY") ||
                        isWordEntry(tokens[i + 1].token, "CATCH");
          if (!txOnly) ++beginDepth;
        } else if (isWordEntry(tk, "END")) {
          const bool subEnd = (i + 1 < hi) &&
                              (isWordEntry(tokens[i + 1].token, "IF") ||
                               isWordEntry(tokens[i + 1].token, "LOOP") ||
                               isWordEntry(tokens[i + 1].token, "WHILE") ||
                               isWordEntry(tokens[i + 1].token, "REPEAT") ||
                               isWordEntry(tokens[i + 1].token, "FOR"));
          if (!subEnd) {
            if (caseDepth > 0) --caseDepth;
            else if (beginDepth > 0) --beginDepth;
            else return false;
          }
        }
      }
    }
    const bool endsSemi = hi > lo && tokens[hi - 1].token->kind == SyntaxKind::Semicolon;
    if (!lexClean && !endsSemi) return false;
    return paren == 0 && bracket == 0 && caseDepth == 0 && beginDepth == 0 && !tokErr;
  };

  auto emitMissingBefore = [&](std::size_t pos) {
    if (pos >= tokens.size()) return;
    const std::size_t bytePos = tokens[pos].textBegin;
    while (missingIdx < missingSites.size() && missingSites[missingIdx].at.begin <= bytePos) {
      stream.missingToken(missingSites[missingIdx].expected, missingSites[missingIdx].at);
      ++missingIdx;
    }
  };

  while (tokPos < rangeEndTok) {
    while (spanIdx < spans.size() && spans[spanIdx].loTok < tokPos) {
      ++spanIdx;
    }
    while (spanIdx < spans.size() && spans[spanIdx].loTok == tokPos &&
           spans[spanIdx].hiTok > rangeEndTok) {
      ++spanIdx;
    }
    emitMissingBefore(tokPos);
    if (spanIdx < spans.size() && spans[spanIdx].loTok == tokPos &&
        spans[spanIdx].hiTok <= rangeEndTok && spans[spanIdx].loTok < spans[spanIdx].hiTok) {
      const MappedSpan span = spans[spanIdx++];
      stream.startNode(span.kind);
      emitSpanRangeEvents(stream, tokens, spans, missingSites, missingIdx,
                          span.loTok, span.hiTok, spanIdx, diagnostics, lexClean);
      bool cleanBoundary = true;
      if (span.kind == SyntaxKind::Statement && span.loTok < span.hiTok) {
        const std::size_t stmtStartByte = tokens[span.loTok].textBegin;
        const std::size_t stmtEndByte = tokens[span.hiTok - 1].textEnd;
        cleanBoundary = computeStmtCleanBoundary(span.loTok, span.hiTok);
        const bool isLastStmtInStream = (span.hiTok == tokens.size());
        const bool isLeadingWholeStmt = (span.loTok == 0);
        if (isLastStmtInStream) {
          while (missingIdx < missingSites.size()) {
            stream.missingToken(missingSites[missingIdx].expected, missingSites[missingIdx].at);
            ++missingIdx;
          }
        }
        for (const auto &d : diagnostics) {
          const bool overlaps =
              d.range.end > d.range.begin
                  ? !(d.range.end <= stmtStartByte || d.range.begin >= stmtEndByte)
                  : ((d.range.begin >= stmtStartByte && d.range.begin < stmtEndByte) ||
                     (isLastStmtInStream && d.range.begin == stmtEndByte) ||
                     (isLeadingWholeStmt && d.range.begin < stmtStartByte));
          if (!overlaps) continue;
          Diagnostic rel = d;
          rel.range.begin = d.range.begin > stmtStartByte ? d.range.begin - stmtStartByte : 0;
          rel.range.end = d.range.end > stmtStartByte
                              ? std::min(d.range.end, stmtEndByte) - stmtStartByte
                              : rel.range.begin;
          stream.attachDiagnostic(std::move(rel));
        }
      }
      const bool endsSemi = span.kind == SyntaxKind::Statement &&
                            tokens[span.hiTok - 1].token->kind == SyntaxKind::Semicolon;
      stream.finishNodeWithMeta(cleanBoundary, endsSemi);
      tokPos = span.hiTok;
      continue;
    }
    stream.token(tokPos);
    ++tokPos;
  }
}

CstParseResult buildGreenCstFromTokenStream(
    std::string_view source,
    const std::vector<compiler::Token> &tokens,
    std::vector<Diagnostic> diagnostics,
    const ParserCstEventRecorder &recorder,
    GreenNodeCache *cache) {
  std::size_t cursor = 0;
  std::vector<GreenTrivia> pendingTrivia;
  bool pendingOpaque = false;
  bool lexClean = true;
  for (const auto &d : diagnostics) {
    if ((d.code == DiagnosticCode::LexicalError || d.code == DiagnosticCode::InvalidEncoding) &&
        d.severity == DiagnosticSeverity::Error) {
      lexClean = false;
    }
  }
  auto rangeHasLexError = [&](std::size_t begin, std::size_t end) {
    for (const auto &diag : diagnostics) {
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
  std::vector<TokenSpanEntry> entries;

  auto buildTok = [&](SyntaxKind kind, TokenKind tk, std::string_view text, std::string_view val,
                      std::vector<GreenTrivia> lead, std::vector<GreenTrivia> trail, bool err) {
    if (cache) {
      return cache->internToken(kind, tk, text, val, std::move(lead), std::move(trail), err);
    }
    return GreenToken::make(kind, tk, std::string(text), std::string(val), std::move(lead),
                            std::move(trail), err);
  };

  for (const auto &tok : tokens) {
    if (tok.kind == TokenKind::End) continue;
    const std::size_t tokBegin = std::max(cursor, std::min(tok.range.begin, source.size()));
    const std::size_t tokEnd = std::max(tokBegin, std::min(tok.range.end, source.size()));
    if (tokBegin > cursor) {
      appendGapTrivia(source.substr(cursor, tokBegin - cursor), pendingTrivia, pendingOpaque);
    }
    if (tok.kind == TokenKind::Comment) {
      const std::string_view raw = source.substr(tokBegin, tokEnd - tokBegin);
      pendingTrivia.push_back({classifyComment(raw), std::string(raw)});
      cursor = tokEnd;
      continue;
    }
    const std::string_view raw = source.substr(tokBegin, tokEnd - tokBegin);
    const SyntaxKind leafKind =
        (tok.kind == TokenKind::Symbol && raw == ";") ? SyntaxKind::Semicolon : SyntaxKind::Token;
    const bool tokErr = pendingOpaque || rangeHasLexError(tokBegin, tokEnd);
    if (pendingOpaque) lexClean = false;
    auto gt = buildTok(leafKind, tok.kind, raw, tok.value, std::move(pendingTrivia), {}, tokErr);
    pendingTrivia.clear();
    pendingOpaque = false;
    entries.push_back({std::move(gt), tokBegin, tokEnd});
    cursor = tokEnd;
  }

  if (cursor < source.size()) {
    appendGapTrivia(source.substr(cursor, source.size() - cursor), pendingTrivia, pendingOpaque);
  }
  if (pendingOpaque) lexClean = false;
  auto eofTok = buildTok(SyntaxKind::EndOfFile, TokenKind::End, "", "", {},
                         std::move(pendingTrivia), pendingOpaque);

  std::vector<MappedSpan> mapped;
  std::size_t nextOrder = recorder.spans().size() + 1;
  mapped.reserve(recorder.spans().size() + 16);
  if (!entries.empty()) {
    for (const auto &sp : recorder.spans()) {
      if (!sp.completed || sp.range.end <= sp.range.begin || sp.range.end > source.size()) {
        continue;
      }
      auto itLo = std::lower_bound(entries.begin(), entries.end(), sp.range.begin,
                                   [](const TokenSpanEntry &e, std::size_t pos) {
                                     return e.textEnd <= pos;
                                   });
      if (itLo == entries.end()) continue;
      auto itHi = std::lower_bound(itLo, entries.end(), sp.range.end,
                                   [](const TokenSpanEntry &e, std::size_t pos) {
                                     return e.textBegin < pos;
                                   });
      const std::size_t loIdx = static_cast<std::size_t>(itLo - entries.begin());
      const std::size_t hiIdx = static_cast<std::size_t>(itHi - entries.begin());
      if (loIdx < hiIdx) {
        mapped.push_back({sp.kind, loIdx, hiIdx, sp.order});
      }
    }

    // 1. Supplement Statement boundaries for any top-level tokens not covered by a recorded Statement
    // (e.g., bare semicolons or statements after Parser diagnostic limit).
    std::vector<std::pair<std::size_t, std::size_t>> topStatements;
    {
      std::vector<std::shared_ptr<const GreenToken>> rawToks;
      rawToks.reserve(entries.size());
      for (const auto &e : entries) rawToks.push_back(e.token);

      auto insideRecordedBlock = [&](std::size_t tokIdx) {
        for (const auto &m : mapped) {
          if ((m.kind == SyntaxKind::DeclareSection || m.kind == SyntaxKind::BeginEndBlock ||
               m.kind == SyntaxKind::PackageBody || m.kind == SyntaxKind::PackageSpec) &&
              m.loTok <= tokIdx && tokIdx + 1 < m.hiTok) {
            return true;
          }
        }
        return false;
      };
      std::size_t stmtStart = 0;
      int beginEndDepth = 0;
      int caseDepth = 0;
      for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto &tk = entries[i].token;
        if (tk->tokenKind == TokenKind::Word) {
          if (isWordEntry(tk, "CASE")) {
            ++caseDepth;
          } else if (isWordEntry(tk, "BEGIN") && !isBeginsTxOnly(rawToks, i)) {
            ++beginEndDepth;
          } else if (isWordEntry(tk, "END")) {
            const bool subEnd = (i + 1 < entries.size()) &&
                                (isWordEntry(rawToks[i + 1], "IF") ||
                                 isWordEntry(rawToks[i + 1], "LOOP") ||
                                 isWordEntry(rawToks[i + 1], "WHILE") ||
                                 isWordEntry(rawToks[i + 1], "REPEAT") ||
                                 isWordEntry(rawToks[i + 1], "FOR"));
            if (!subEnd) {
              if (caseDepth > 0) --caseDepth;
              else if (beginEndDepth > 0) --beginEndDepth;
            }
          }
        } else if (tk->kind == SyntaxKind::Semicolon && beginEndDepth == 0 &&
                   !insideRecordedBlock(i)) {
          topStatements.emplace_back(stmtStart, i + 1);
          stmtStart = i + 1;
          caseDepth = 0;
        }
      }
      if (stmtStart < entries.size()) {
        topStatements.emplace_back(stmtStart, entries.size());
      }

      // Remove any partial Statement span strictly inside a single top-level statement slice
      // (e.g. from ';' error recovery inside an unparsed BEGIN...END block) so inner
      // BeginEndBlocks are never sliced across boundaries.
      mapped.erase(
          std::remove_if(mapped.begin(), mapped.end(), [&](const MappedSpan &m) {
            if (m.kind != SyntaxKind::Statement) return false;
            for (const auto &topStmt : topStatements) {
              const std::size_t sLo = topStmt.first;
              const std::size_t sHi = topStmt.second;
              if (sLo <= m.loTok && m.hiTok <= sHi && (m.loTok != sLo || m.hiTok != sHi))
                return true;
            }
            return false;
          }),
          mapped.end());

      for (const auto &topStmt : topStatements) {
        const std::size_t sLo = topStmt.first;
        const std::size_t sHi = topStmt.second;
        const bool alreadyCovered = std::any_of(mapped.begin(), mapped.end(), [&](const MappedSpan &m) {
          return m.kind == SyntaxKind::Statement && m.loTok <= sLo && sHi <= m.hiTok;
        });
        if (!alreadyCovered) {
          mapped.push_back({SyntaxKind::Statement, sLo, sHi, nextOrder++});
        }
      }

      // 2. Supplement BeginEndBlock spans for procedural BEGIN ... END blocks not directly emitted.
      // NOTE (Coordinator integration / Subagent 3A): once RoutineParser::setCstEventRecorder
      // is merged, wire the 3-5 line hook in parser/routine dispatch to forward RoutineParser's
      // BEGIN...END and PACKAGE BODY member spans directly into ParserCstEventRecorder. Until
      // then, token-level balanced BEGIN...END scanning below provides lossless block boundaries
      // for both nested compound blocks and PACKAGE BODY member PROCEDURE/FUNCTION bodies.
      struct BlockFrame {
        bool isCase = false;
        std::size_t openTok = 0;
      };
      std::vector<BlockFrame> blockStack;
      for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto &tk = entries[i].token;
        if (tk->tokenKind != TokenKind::Word) continue;
        if (isWordEntry(tk, "CASE")) {
          blockStack.push_back({true, i});
        } else if (isWordEntry(tk, "BEGIN") && !isBeginsTxOnly(rawToks, i)) {
          blockStack.push_back({false, i});
        } else if (isWordEntry(tk, "END") && !blockStack.empty()) {
          const bool subEnd = (i + 1 < entries.size()) &&
                              (isWordEntry(rawToks[i + 1], "IF") ||
                               isWordEntry(rawToks[i + 1], "LOOP") ||
                               isWordEntry(rawToks[i + 1], "WHILE") ||
                               isWordEntry(rawToks[i + 1], "REPEAT") ||
                               isWordEntry(rawToks[i + 1], "FOR"));
          if (subEnd) continue;
          const auto top = blockStack.back();
          blockStack.pop_back();
          if (!top.isCase) {
            const std::size_t bLo = top.openTok;
            const std::size_t bHi = i + 1;
            const bool hasBlk = std::any_of(mapped.begin(), mapped.end(), [&](const MappedSpan &m) {
              return m.kind == SyntaxKind::BeginEndBlock && m.loTok == bLo && m.hiTok == bHi;
            });
            if (!hasBlk) {
              mapped.push_back({SyntaxKind::BeginEndBlock, bLo, bHi, nextOrder++});
            }
          }
        }
      }

      // 2b. Normalize ErrorNode and partial spans against BeginEndBlock boundaries so
      // BEGIN / END delimiter tokens stay direct GreenToken children of BeginEndBlock.
      std::vector<std::pair<std::size_t, std::size_t>> beginEndBlocks;
      for (const auto &m : mapped) {
        if (m.kind == SyntaxKind::BeginEndBlock && m.loTok + 1 < m.hiTok) {
          beginEndBlocks.emplace_back(m.loTok, m.hiTok);
        }
      }
      if (!beginEndBlocks.empty()) {
        for (auto &m : mapped) {
          if (m.kind == SyntaxKind::Statement || m.kind == SyntaxKind::BeginEndBlock) continue;
          if (m.kind == SyntaxKind::ErrorNode) {
            for (const auto &blk : beginEndBlocks) {
              const std::size_t bLo = blk.first;
              const std::size_t bHi = blk.second;
              if (m.loTok >= m.hiTok) break;
              if (m.loTok < bLo && m.hiTok > bLo && m.hiTok <= bHi) {
                m.hiTok = bLo;
              } else if (m.loTok >= bLo && m.loTok < bHi && m.hiTok > bHi) {
                m.loTok = bHi;
              } else if (m.loTok >= bLo && m.hiTok <= bHi) {
                if (m.loTok == bLo) m.loTok = bLo + 1;
                if (m.hiTok == bHi && m.hiTok > m.loTok) m.hiTok = bHi - 1;
              }
            }
          } else {
            for (const auto &blk : beginEndBlocks) {
              const std::size_t bLo = blk.first;
              const std::size_t bHi = blk.second;
              if ((m.loTok < bLo && m.hiTok > bLo && m.hiTok < bHi) ||
                  (m.loTok > bLo && m.loTok < bHi && m.hiTok > bHi)) {
                m.hiTok = m.loTok;
                break;
              }
            }
          }
        }
        mapped.erase(
            std::remove_if(mapped.begin(), mapped.end(),
                           [](const MappedSpan &m) { return m.loTok >= m.hiTok; }),
            mapped.end());
      }
    }

    // 3. Ensure every error token or diagnostic-failing Statement carries at least one ErrorNode.
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (!entries[i].token->hasError) continue;
      const bool hasErr = std::any_of(mapped.begin(), mapped.end(), [&](const MappedSpan &m) {
        return m.kind == SyntaxKind::ErrorNode && m.loTok <= i && i < m.hiTok;
      });
      if (!hasErr) {
        mapped.push_back({SyntaxKind::ErrorNode, i, i + 1, nextOrder++});
      }
    }
    const std::size_t curMappedCount = mapped.size();
    for (std::size_t mi = 0; mi < curMappedCount; ++mi) {
      const auto st = mapped[mi];
      if (st.kind != SyntaxKind::Statement || st.loTok >= st.hiTok) continue;
      const std::size_t sBegin = entries[st.loTok].textBegin;
      const std::size_t sEnd = entries[st.hiTok - 1].textEnd;
      std::optional<std::size_t> errByte;
      for (const auto &d : diagnostics) {
        if (d.severity != DiagnosticSeverity::Error) continue;
        const bool overlaps =
            d.range.end > d.range.begin
                ? !(d.range.end <= sBegin || d.range.begin >= sEnd)
                : (d.range.begin >= sBegin && d.range.begin <= sEnd);
        if (overlaps) {
          errByte = d.range.begin;
          break;
        }
      }
      if (!errByte) continue;
      const bool hasErrInside = std::any_of(mapped.begin(), mapped.end(), [&](const MappedSpan &m) {
        return m.kind == SyntaxKind::ErrorNode && m.loTok >= st.loTok && m.hiTok <= st.hiTok;
      });
      if (!hasErrInside) {
        std::size_t targetTok = st.hiTok - 1;
        if (targetTok > st.loTok && entries[targetTok].token->kind == SyntaxKind::Semicolon) {
          --targetTok;
        }
        for (std::size_t ti = st.loTok; ti < st.hiTok; ++ti) {
          if (entries[ti].textEnd > *errByte) {
            targetTok = ti;
            break;
          }
        }
        auto isBeginEndDelimiter = [&](std::size_t tokIdx) -> bool {
          for (const auto &m : mapped) {
            if (m.kind == SyntaxKind::BeginEndBlock && m.loTok + 1 < m.hiTok &&
                (tokIdx == m.loTok || tokIdx + 1 == m.hiTok)) {
              return true;
            }
          }
          return false;
        };
        if (isBeginEndDelimiter(targetTok)) {
          for (std::size_t dist = 1; dist < (st.hiTok - st.loTok); ++dist) {
            if (targetTok + dist < st.hiTok &&
                entries[targetTok + dist].token->kind != SyntaxKind::Semicolon &&
                !isBeginEndDelimiter(targetTok + dist)) {
              targetTok = targetTok + dist;
              break;
            }
            if (targetTok >= st.loTok + dist &&
                entries[targetTok - dist].token->kind != SyntaxKind::Semicolon &&
                !isBeginEndDelimiter(targetTok - dist)) {
              targetTok = targetTok - dist;
              break;
            }
          }
        }
        mapped.push_back({SyntaxKind::ErrorNode, targetTok, targetTok + 1, nextOrder++});
      }
    }
  }

  std::sort(mapped.begin(), mapped.end(), [](const MappedSpan &a, const MappedSpan &b) {
    if (a.loTok != b.loTok) return a.loTok < b.loTok;
    if (a.hiTok != b.hiTok) return a.hiTok > b.hiTok;
    const int pa = syntaxKindPriority(a.kind);
    const int pb = syntaxKindPriority(b.kind);
    if (pa != pb) return pa < pb;
    return a.order < b.order;
  });
  mapped.erase(std::unique(mapped.begin(), mapped.end(),
                           [](const MappedSpan &a, const MappedSpan &b) {
                             return a.loTok == b.loTok && a.hiTok == b.hiTok && a.kind == b.kind;
                           }),
               mapped.end());

  std::vector<ParserMissingSite> missingSites = recorder.missingSites();
  std::stable_sort(missingSites.begin(), missingSites.end(),
                   [](const ParserMissingSite &a, const ParserMissingSite &b) {
                     return a.at.begin < b.at.begin;
                   });
  missingSites.erase(
      std::unique(missingSites.begin(), missingSites.end(),
                  [](const ParserMissingSite &a, const ParserMissingSite &b) {
                    return a.at.begin == b.at.begin && a.expected == b.expected;
                  }),
      missingSites.end());

  std::vector<std::shared_ptr<const GreenToken>> allTokens;
  allTokens.reserve(entries.size() + 1);
  for (const auto &e : entries) allTokens.push_back(e.token);
  const std::size_t eofTokenIndex = allTokens.size();
  allTokens.push_back(std::move(eofTok));

  CstEventStream stream;
  stream.reserve(entries.size() + mapped.size() * 2 + missingSites.size() + diagnostics.size() + 4);
  stream.startNode(SyntaxKind::Script);

  std::size_t spanIdx = 0;
  std::size_t missingIdx = 0;
  emitSpanRangeEvents(stream, entries, mapped, missingSites, missingIdx, 0, entries.size(),
                      spanIdx, diagnostics, lexClean);
  while (missingIdx < missingSites.size()) {
    stream.missingToken(missingSites[missingIdx].expected, missingSites[missingIdx].at);
    ++missingIdx;
  }
  stream.token(eofTokenIndex);
  for (const auto &d : diagnostics) {
    stream.attachDiagnostic(d);
  }
  stream.finishNodeWithMeta(/*cleanBoundary=*/true, /*endsWithSemicolon=*/false);

  CstParseResult out = buildGreenTreeFromEvents(source, allTokens, stream, cache);
  out.diagnostics = std::move(diagnostics);
  return out;
}

} // namespace

std::size_t ParserCstEventRecorder::openSpan(SyntaxKind kind, std::size_t beginByte) {
  const std::size_t handle = spans_.size();
  spans_.push_back({kind, {beginByte, beginByte}, handle, false});
  return handle;
}

void ParserCstEventRecorder::finishSpan(std::size_t handle, std::size_t endByte) {
  if (handle >= spans_.size()) return;
  auto &s = spans_[handle];
  if (s.completed) return;
  if (endByte <= s.range.begin) return;
  s.range.end = endByte;
  s.completed = true;
  ++completedCount_;
}

void ParserCstEventRecorder::abandonSpan(std::size_t handle) {
  if (handle >= spans_.size()) return;
  auto &s = spans_[handle];
  if (s.completed && completedCount_ > 0) --completedCount_;
  s.completed = false;
  s.range.end = s.range.begin;
}

void ParserCstEventRecorder::recordSpan(SyntaxKind kind, compiler::SourceRange range) {
  if (range.end <= range.begin) return;
  const std::size_t handle = spans_.size();
  spans_.push_back({kind, range, handle, true});
  ++completedCount_;
}

void ParserCstEventRecorder::recordMissing(std::string expected, compiler::SourceRange at) {
  missingSites_.push_back({std::move(expected), at});
}

CstRecorderCheckpoint ParserCstEventRecorder::checkpoint() const noexcept {
  return {spans_.size(), missingSites_.size(), completedCount_};
}

void ParserCstEventRecorder::rollback(CstRecorderCheckpoint cp) noexcept {
  if (cp.spanCount < spans_.size()) spans_.resize(cp.spanCount);
  if (cp.missingCount < missingSites_.size()) missingSites_.resize(cp.missingCount);
  if (cp.completedCount <= completedCount_) completedCount_ = cp.completedCount;
}

CstParseResult buildGreenCstFromParserEvents(Dialect dialect,
                                             std::string_view source,
                                             const ParserCstEventRecorder &recorder,
                                             LanguageOptions options,
                                             GreenNodeCache *cache) {
  Compilation comp(dialect, std::string(source), options, "<cst-events>");
  try {
    lex(comp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &ex) {
    comp.diagnostics.push_back({DiagnosticCode::LexicalError, {0, source.size()}, ex.what()});
  }
  return buildGreenCstFromTokenStream(source, comp.tokens, std::move(comp.diagnostics), recorder,
                                      cache);
}

namespace {

bool isCstSyntaxDiagnostic(DiagnosticCode code) noexcept {
  return code == DiagnosticCode::InvalidEncoding ||
         code == DiagnosticCode::LexicalError ||
         code == DiagnosticCode::ExpectedToken ||
         code == DiagnosticCode::UnsupportedSyntax;
}

} // namespace

CstParseResult buildGreenCstFromParserEvents(Dialect dialect,
                                             std::string_view source,
                                             const compiler::Compilation &compiled,
                                             const ParserCstEventRecorder &recorder,
                                             GreenNodeCache *cache) {
  bool hasLexError = false;
  std::vector<Diagnostic> syntaxDiags;
  syntaxDiags.reserve(compiled.diagnostics.size());
  for (const auto &d : compiled.diagnostics) {
    if (d.code == DiagnosticCode::LexicalError) {
      hasLexError = true;
    }
    if (isCstSyntaxDiagnostic(d.code)) {
      syntaxDiags.push_back(d);
    }
  }
  if (!hasLexError && !compiled.tokens.empty() && compiled.tokens.back().kind == TokenKind::End &&
      source.size() == compiled.source.text().size()) {
    return buildGreenCstFromTokenStream(source, compiled.tokens, std::move(syntaxDiags), recorder,
                                        cache);
  }
  Compilation recComp(dialect, std::string(source), compiled.options, "<cst-events>");
  try {
    lex(recComp, /*opaqueComments=*/false, /*recoverSymbols=*/true);
  } catch (const std::exception &ex) {
    recComp.diagnostics.push_back({DiagnosticCode::LexicalError, {0, source.size()}, ex.what()});
  }
  for (const auto &d : recComp.diagnostics) {
    if (isCstSyntaxDiagnostic(d.code)) {
      syntaxDiags.push_back(d);
    }
  }
  return buildGreenCstFromTokenStream(source, recComp.tokens, std::move(syntaxDiags), recorder,
                                      cache);
}

} // namespace quesail::sql::cst
