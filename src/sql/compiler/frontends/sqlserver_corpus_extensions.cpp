// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlserver_corpus_extensions.hpp"
#include "../dialects/dialect_ast_parser.hpp"

namespace quesail::sql::compiler {

void SqlServerCorpusExtensions::tableRevision(Parser &p, ModelTable &table, bool rowSource) {
  if (!rowSource || p.context_.options.extension != SqlExtension::None) return;
  if (p.at("TABLESAMPLE") && (p.at("(", 1) || p.at("SYSTEM", 1))) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::TableSamplingClause, p.current().range.begin);
    p.take(); // TABLESAMPLE
    (void)p.eat("SYSTEM");
    p.expect("(");
    (void)p.expression();
    (void)(p.eat("PERCENT") || p.eat("ROWS"));
    p.expect(")");
    if (p.eat("REPEATABLE")) {
      p.expect("(");
      (void)p.expression();
      p.expect(")");
    }
    table.sourceRange.end = p.previous().range.end;
    return;
  }
  if (p.at("FOR") && p.at("PATH", 1)) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::DialectClause, p.current().range.begin);
    p.take();
    p.take();
    table.sourceRange.end = p.previous().range.end;
    return;
  }
  if (!p.at("FOR") || !p.at("SYSTEM_TIME", 1)) return;
  Parser::CstSpanGuard cst(p, cst::SyntaxKind::DialectClause, p.current().range.begin);
  p.take(); // FOR
  p.take(); // SYSTEM_TIME
  if (p.eat("AS")) {
    p.expect("OF");
    (void)p.expression();
  } else if (p.eat("FROM")) {
    (void)p.expression();
    p.expect("TO");
    (void)p.expression();
  } else if (p.eat("BETWEEN")) {
    (void)p.expression(p.precedence("AND") + 1);
    p.expect("AND");
    (void)p.expression();
  } else if (p.eat("CONTAINED")) {
    p.expect("IN");
    p.expect("(");
    (void)p.expression();
    p.expect(",");
    (void)p.expression();
    p.expect(")");
  } else if (p.eat("ALL")) {
    // FOR SYSTEM_TIME ALL
  } else {
    p.fail("SQL Server FOR SYSTEM_TIME requires AS OF, FROM ... TO, BETWEEN ... AND, CONTAINED IN, or ALL");
  }
  table.sourceRange.end = p.previous().range.end;
}

bool SqlServerCorpusExtensions::inlineIndexAhead(const Parser &p, std::size_t offset) {
  if (p.context_.options.extension != SqlExtension::None) return false;
  if (!p.at("INDEX", offset)) return false;
  for (std::size_t i = offset + 1; i <= offset + 5 && p.cursor_ + i < p.tokens_.size(); ++i) {
    if (p.at("(", i)) return true;
    if (p.at(",", i) || p.at(")", i) || p.at(";", i)) return false;
  }
  return false;
}

BasicTableIndex<std::string> SqlServerCorpusExtensions::inlineIndex(Parser &p, const ModelDdl &) {
  auto skipBalancedParens = [&] {
    if (!p.eat("(")) return;
    int depth = 1;
    while (depth > 0 && p.current().kind != TokenKind::End) {
      if (p.at("(")) ++depth;
      else if (p.at(")")) {
        if (--depth == 0) break;
      }
      p.take();
    }
    p.expect(")");
  };
  auto skipFilteredPredicate = [&] {
    while (p.current().kind != TokenKind::End && !p.at(",") && !p.at(")") &&
           !p.at(";") && !p.at("WITH") && !p.at("ON")) {
      if (p.at("(")) skipBalancedParens();
      else p.take();
    }
  };
  p.syntaxNode();
  BasicTableIndex<std::string> index;
  index.origin.begin = p.current().range.begin;
  Parser::CstSpanGuard cst(p, cst::SyntaxKind::IndexDef, index.origin.begin);
  p.expect("INDEX");
  index.name = p.canon(p.namePart(true));
  (void)(p.eat("CLUSTERED") || p.eat("NONCLUSTERED"));
  (void)p.eat("HASH");
  skipBalancedParens();
  if (p.eat("INCLUDE")) skipBalancedParens();
  if (p.eat("WHERE")) skipFilteredPredicate();
  if (p.eat("WITH")) skipBalancedParens();
  if (p.eat("ON") && p.current().kind != TokenKind::End &&
      !p.at(",") && !p.at(")") && !p.at(";")) {
    (void)p.take();
    if (p.at("(")) skipBalancedParens();
  }
  index.origin.end = p.previous().range.end;
  return index;
}

bool SqlServerCorpusExtensions::extendedDdl(Parser &p, std::optional<ModelStatement> &out) {
  if (p.at("DBCC") || p.at("CHECKPOINT") || p.at("RECONFIGURE") || p.at("SHUTDOWN")) {
    out = DialectAstParser::parseMaintenance(p);
    return true;
  }
  if (p.at("COPY") && p.at("INTO", 1)) {
    out = DialectAstParser::parseDataTransfer(p);
    return true;
  }
  if (p.at("WAITFOR") && (p.at("DELAY", 1) || p.at("TIME", 1))) {
    out = DialectAstParser::parseSession(p);
    return true;
  }
  if (p.at("BEGIN") && p.at("DIALOG", 1)) {
    out = DialectAstParser::parseSession(p);
    return true;
  }
  if (p.context_.options.extension == SqlExtension::None) {
    if (p.at("ALTER") && p.at("TABLE", 1)) {
      for (std::size_t i = 2; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
        if (p.at("REBUILD", i)) {
          out = DialectAstParser::parseAdminDdl(p);
          return true;
        }
        if (p.at("DROP", i) && p.at("CONSTRAINT", i + 1)) {
          for (std::size_t j = i + 2; p.cursor_ + j + 1 < p.tokens_.size() && !p.at(";", j); ++j) {
            if (p.at("WITH", j) && p.at("(", j + 1)) {
              out = DialectAstParser::parseAdminDdl(p);
              return true;
            }
          }
        }
      }
    }
    if (!p.nameCompletionProbe_ && p.at("UPDATE")) {
      bool hasFrom = false;
      int fd = 0;
      for (std::size_t k = 1; p.cursor_ + k < p.tokens_.size() && !p.at(";", k); ++k) {
        if (p.at("(", k)) ++fd;
        else if (p.at(")", k) && fd > 0) --fd;
        else if (fd == 0 && p.at("FROM", k)) { hasFrom = true; break; }
      }
      std::size_t tIdx = 1;
      if (p.at("TOP", tIdx)) {
        ++tIdx;
        if (p.at("(", tIdx)) {
          int td = 1;
          ++tIdx;
          while (td > 0 && p.cursor_ + tIdx < p.tokens_.size()) {
            if (p.at("(", tIdx)) ++td;
            else if (p.at(")", tIdx)) --td;
            ++tIdx;
          }
        } else if (p.cursor_ + tIdx < p.tokens_.size()) {
          ++tIdx;
        }
        if (p.at("PERCENT", tIdx)) ++tIdx;
      }
      while (p.cursor_ + tIdx + 1 < p.tokens_.size() && p.at(".", tIdx + 1)) tIdx += 2;
      const std::string targetName = p.cursor_ + tIdx < p.tokens_.size()
          ? asciiUpper(p.tokens_[p.cursor_ + tIdx].value) : std::string{};
      bool seenSet = false;
      for (std::size_t i = 1; p.cursor_ + i + 2 < p.tokens_.size() && !p.at(";", i); ++i) {
        if (p.at("WHERE", i) || p.at("FROM", i) || p.at("OUTPUT", i)) break;
        if (!seenSet) { if (p.at("SET", i)) seenSet = true; continue; }
        if (p.at(".", i) &&
            (p.tokens_[p.cursor_ + i + 1].kind == TokenKind::Word ||
             p.tokens_[p.cursor_ + i + 1].kind == TokenKind::Identifier)) {
          if (asciiUpper(p.tokens_[p.cursor_ + i + 1].value) != "MODIFY" && p.at("(", i + 2)) {
            out = DialectAstParser::parseExtendedUpdate(p);
            return true;
          }
          if (!hasFrom && i > 1 &&
              (p.tokens_[p.cursor_ + i - 1].kind == TokenKind::Word ||
               p.tokens_[p.cursor_ + i - 1].kind == TokenKind::Identifier) &&
              asciiUpper(p.tokens_[p.cursor_ + i - 1].value) != targetName &&
              p.at("=", i + 2)) {
            out = DialectAstParser::parseExtendedUpdate(p);
            return true;
          }
        }
      }
    }
    if (!p.nameCompletionProbe_ && (p.at("SELECT") || p.at("WITH"))) {
      int pDepth = 0;
      bool hasIdentityCall = false, hasInto = false;
      for (std::size_t i = 1; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
        if (p.at("(", i)) ++pDepth;
        else if (p.at(")", i) && pDepth > 0) --pDepth;
        if (p.at("OPENXML", i) && p.at("(", i + 1)) {
          out = DialectAstParser::parseSession(p);
          return true;
        }
        if (p.at("IDENTITY", i) && p.at("(", i + 1)) hasIdentityCall = true;
        if (pDepth == 0 && p.at("INTO", i)) hasInto = true;
      }
      if (hasIdentityCall && hasInto) {
        out = DialectAstParser::parseSession(p);
        return true;
      }
    }
  }
  if (p.at("RAISERROR") && p.at("(", 1)) {
    out = DialectAstParser::parseSession(p);
    return true;
  }
  if (p.at("KILL")) {
    out = DialectAstParser::parseMaintenance(p);
    return true;
  }
  if (p.at("DROP") && p.at("SIGNATURE", 1)) {
    out = DialectAstParser::parseAdminDdl(p);
    return true;
  }
  if (p.at("DROP") && p.at("INDEX", 1)) {
    bool hasDot = false;
    bool hasOn = false;
    for (std::size_t i = 2; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
      if (p.at(".", i)) hasDot = true;
      if (p.at("ON", i)) hasOn = true;
    }
    if (hasDot && !hasOn) {
      out = DialectAstParser::parseAdminDdl(p);
      return true;
    }
  }
  if (!p.nameCompletionProbe_) {
    if (p.at("SELECT")) {
      for (std::size_t i = 1; p.cursor_ + i + 2 < p.tokens_.size() && !p.at(";", i) && !p.at("GO", i); ++i) {
        if (p.at("INTO", i) && p.at("OUTPUT", i + 1) && p.at("FROM", i + 2)) {
          out = DialectAstParser::parseSession(p);
          return true;
        }
      }
    }
    const std::size_t procOff = (p.at("CREATE") && p.at("OR", 1) && p.at("ALTER", 2)) ? 3 : 1;
    if ((p.at("CREATE") || p.at("ALTER")) && (p.at("PROCEDURE", procOff) || p.at("PROC", procOff))) {
      for (std::size_t i = procOff + 1; p.cursor_ + i + 1 < p.tokens_.size() && !p.at("GO", i); ++i) {
        if ((p.at("AS", i) && p.at("CREATE", i + 1)) ||
            (p.cursor_ + i + 2 < p.tokens_.size() && p.at("WINDOW", i) && p.at("AS", i + 2))) {
          out = DialectAstParser::parseRoutineBlock(p, false);
          return true;
        }
      }
    }
  }
  if (p.at("INSERT")) {
    std::size_t off = 1;
    (void)(p.at("INTO", off) && (++off, true));
    while (p.cursor_ + off + 1 < p.tokens_.size() && p.at(".", off + 1)) off += 2;
    if (p.cursor_ + off < p.tokens_.size()) ++off;
    auto skipGroup = [&](std::size_t &idx) {
      if (!p.at("(", idx)) return false;
      int d = 1;
      ++idx;
      while (d > 0 && p.cursor_ + idx < p.tokens_.size()) {
        if (p.at("(", idx)) ++d;
        else if (p.at(")", idx)) --d;
        ++idx;
      }
      return d == 0;
    };
    if (p.at("WITH", off) && p.at("(", off + 1)) { ++off; skipGroup(off); }
    if (p.at("(", off)) skipGroup(off);
    if (p.cursor_ + off < p.tokens_.size() && (p.at("EXEC", off) || p.at("EXECUTE", off))) {
      out = DialectAstParser::parseDynamicExec(p);
      return true;
    }
  }
  if (p.at("ALTER") && p.at("SERVER", 1) && p.at("CONFIGURATION", 2)) {
    out = DialectAstParser::parseAdminDdl(p);
    return true;
  }
  if (p.at("ALTER") && p.at("TABLE", 1)) {
    std::size_t off = 2;
    while (p.cursor_ + off + 1 < p.tokens_.size() && p.at(".", off + 1)) off += 2;
    ++off;
    if (p.cursor_ + off + 1 < p.tokens_.size() && p.at("SET", off) && p.at("(", off + 1)) {
      out = DialectAstParser::parseAdminDdl(p);
      return true;
    }
    if (p.cursor_ + off + 3 < p.tokens_.size() && p.at("ALTER", off) && p.at("COLUMN", off + 1)) {
      std::size_t colOff = off + 3;
      if ((p.at("ADD", colOff) || p.at("DROP", colOff)) &&
          (p.at("ROWGUIDCOL", colOff + 1) || p.at("PERSISTED", colOff + 1) ||
           p.at("SPARSE", colOff + 1) || p.at("HIDDEN", colOff + 1) ||
           p.at("MASKED", colOff + 1) ||
           (p.at("NOT", colOff + 1) && p.at("FOR", colOff + 2) && p.at("REPLICATION", colOff + 3)))) {
        out = DialectAstParser::parseAdminDdl(p);
        return true;
      }
    }
  }
  if (p.at("ALTER") && p.at("AUTHORIZATION", 1)) {
    out = DialectAstParser::parseAdminDdl(p);
    return true;
  }
  if (p.at("CREATE") && p.at("TABLE", 1)) {
    int pDepth = 0;
    for (std::size_t i = 2; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
      if (p.at("(", i)) ++pDepth;
      else if (p.at(")", i) && pDepth > 0) --pDepth;
      else if (pDepth == 1 &&
               ((p.at("CONSTRAINT", i) && p.cursor_ + i + 2 < p.tokens_.size() &&
                 (p.at("NULL", i + 2) ||
                  (p.cursor_ + i + 3 < p.tokens_.size() && p.at("NOT", i + 2) && p.at("NULL", i + 3)))) ||
                (p.at("ON", i) && i > 2 &&
                 (p.at("CLUSTERED", i - 1) || p.at("NONCLUSTERED", i - 1) ||
                  p.at("KEY", i - 1) || p.at("UNIQUE", i - 1))))) {
        out = DialectAstParser::parseAdminDdl(p);
        return true;
      }
    }
  }
  if (p.at("CREATE") && p.at("TYPE", 1)) {
    for (std::size_t i = 2; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
      if (p.at("AS", i) && p.at("TABLE", i + 1)) break;
      if ((p.at("EXTERNAL", i) && p.at("NAME", i + 1)) || p.at("FROM", i)) {
        out = DialectAstParser::parseAdminDdl(p);
        return true;
      }
    }
  }
  if (p.at("CREATE")) {
    const std::size_t fnOff = (p.at("OR", 1) && p.at("ALTER", 2)) ? 3 : 1;
    if (p.at("SELECTIVE", fnOff) && p.at("XML", fnOff + 1) && p.at("INDEX", fnOff + 2)) {
      out = DialectAstParser::parseAdminDdl(p);
      return true;
    }
    if (p.at("FUNCTION", fnOff)) {
      bool external = false;
      bool nativeAtomic = false;
      for (std::size_t i = fnOff + 1; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
        if (p.at("EXTERNAL", i) && (p.at("FUNCTION", i + 1) || p.at("NAME", i + 1))) {
          external = true;
          break;
        }
        if (p.at("NATIVE_COMPILATION", i) || (p.at("BEGIN", i) && p.at("ATOMIC", i + 1)) ||
            (!p.nameCompletionProbe_ &&
             ((p.at("INLINE", i) && p.at("=", i + 1)) ||
              (p.at("RETURNS", i) && p.at("NULL", i + 1) && p.at("ON", i + 2)) ||
              (p.at("RETURNS", i) && p.cursor_ + i + 2 < p.tokens_.size() &&
               (((p.tokens_[p.cursor_ + i + 1].kind == TokenKind::Variable ||
                  p.tokens_[p.cursor_ + i + 1].kind == TokenKind::Parameter) && p.at("TABLE", i + 2)) ||
                (p.at("@", i + 1) && p.cursor_ + i + 3 < p.tokens_.size() && p.at("TABLE", i + 3)))) ||
              (p.at("CALLED", i) && p.at("ON", i + 1) && p.at("NULL", i + 2)))))
          nativeAtomic = true;
      }
      if (external) {
        out = DialectAstParser::parseAdminDdl(p);
        return true;
      }
      if (nativeAtomic) {
        out = DialectAstParser::parseRoutineBlock(p, false);
        return true;
      }
    }
  }
  if (p.at("CREATE") && p.at("STATISTICS", 1)) {
    for (std::size_t i = 2; p.cursor_ + i < p.tokens_.size() && !p.at(";", i); ++i) {
      const auto &tok = p.tokens_[p.cursor_ + i];
      if (!tok.value.empty() && tok.value.front() == '$') {
        const auto u = asciiUpper(tok.value);
        if (u == "$NODE_ID" || u == "$EDGE_ID" || u == "$FROM_ID" || u == "$TO_ID") {
          out = DialectAstParser::parseAdminDdl(p);
          return true;
        }
      }
    }
  }
  if (p.at("CREATE")) {
    std::size_t i = 1;
    if (p.at("UNIQUE", i)) ++i;
    const bool explicitCluster = p.at("CLUSTERED", i) || p.at("NONCLUSTERED", i);
    if (explicitCluster) ++i;
    if (p.at("INDEX", i)) {
      if (explicitCluster) {
        out = DialectAstParser::parseAdminDdl(p);
        return true;
      }
      int pDepth = 0;
      int onCount = 0;
      for (std::size_t j = i + 1; p.cursor_ + j < p.tokens_.size() && !p.at(";", j); ++j) {
        if (p.at("(", j)) ++pDepth;
        else if (p.at(")", j) && pDepth > 0) --pDepth;
        else if (pDepth == 0 && p.at("ON", j)) {
          if (++onCount >= 2) {
            out = DialectAstParser::parseAdminDdl(p);
            return true;
          }
        }
        if (p.cursor_ + j + 1 < p.tokens_.size() && p.at("WITH", j) && (p.at("(", j + 1) || p.at("FILLFACTOR", j + 1))) {
          out = DialectAstParser::parseAdminDdl(p);
          return true;
        }
        const auto &tok = p.tokens_[p.cursor_ + j];
        if (!tok.value.empty() && tok.value.front() == '$' &&
            (asciiUpper(tok.value) == "$NODE_ID" || asciiUpper(tok.value) == "$EDGE_ID" ||
             asciiUpper(tok.value) == "$FROM_ID" || asciiUpper(tok.value) == "$TO_ID")) {
          out = DialectAstParser::parseAdminDdl(p);
          return true;
        }
      }
    }
  }
  return false;
}

void SqlServerCorpusExtensions::constraintTail(Parser &p, BasicConstraint<std::string, std::vector<std::string>> &) {
  auto isIndexWithOption = [](std::string_view word) {
    const auto u = asciiUpper(word);
    return u == "FILLFACTOR" || u == "SORTED_DATA" || u == "SORTED_DATA_REORG" ||
           u == "PAD_INDEX" || u == "IGNORE_DUP_KEY" || u == "STATISTICS_NORECOMPUTE" ||
           u == "ALLOW_ROW_LOCKS" || u == "ALLOW_PAGE_LOCKS" || u == "STATISTICS_INCREMENTAL" ||
           u == "OPTIMIZE_FOR_SEQUENTIAL_KEY" || u == "RESUMABLE" || u == "MAXDOP" ||
           u == "ONLINE" || u == "COMPRESSION_DELAY" || u == "DATA_COMPRESSION" ||
           u == "XML_COMPRESSION";
  };
  if (p.at("WITH") && p.at("(", 1)) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::OptionClause, p.current().range.begin);
    p.take();
    p.expect("(");
    int depth = 1;
    while (depth > 0 && p.current().kind != TokenKind::End) {
      if (p.at("(")) ++depth;
      else if (p.at(")")) --depth;
      p.take();
    }
  } else if (p.at("WITH") && p.cursor_ + 1 < p.tokens_.size() &&
             p.tokens_[p.cursor_ + 1].kind == TokenKind::Word &&
             isIndexWithOption(p.tokens_[p.cursor_ + 1].value)) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::OptionClause, p.current().range.begin);
    p.take(); // WITH
    while (p.current().kind == TokenKind::Word && isIndexWithOption(p.current().value)) {
      p.take();
      if (p.eat("=")) {
        if (p.current().kind == TokenKind::Number || p.current().kind == TokenKind::Word ||
            p.current().kind == TokenKind::String)
          p.take();
      }
      (void)p.eat(",");
    }
  }
  if (p.eat("ON") && p.current().kind != TokenKind::End &&
      !p.at(",") && !p.at(")") && !p.at(";")) {
    p.take();
    if (p.eat("(")) {
      int depth = 1;
      while (depth > 0 && p.current().kind != TokenKind::End) {
        if (p.at("(")) ++depth;
        else if (p.at(")")) --depth;
        p.take();
      }
    }
  }
}

bool SqlServerCorpusExtensions::tableOption(Parser &p, ModelDdl &) {
  bool consumed = false;
  while (p.eat("TEXTIMAGE_ON") || p.eat("FILESTREAM_ON")) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::StorageClause, p.previous().range.begin);
    if (p.current().kind != TokenKind::End && !p.at(";")) {
      if (p.current().kind == TokenKind::String) (void)p.take();
      else (void)p.namePart(true);
    }
    consumed = true;
  }
  return consumed;
}

bool SqlServerCorpusExtensions::extraQueryHint(Parser &p) {
  if ((p.at("KEEP") && p.at("UNION", 1)) ||
      (p.at("CHECKCONSTRAINTS") && p.at("PLAN", 1)) ||
      (p.at("BYPASS") && p.at("OPTIMIZER_QUEUE", 1)) ||
      (p.at("SHRINKDB") && p.at("PLAN", 1))) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::SqlServerQueryHintClause, p.current().range.begin);
    p.take(); p.take();
    return true;
  }
  if (p.at("USEPLAN") && p.cursor_ + 1 < p.tokens_.size() && p.tokens_[p.cursor_ + 1].kind == TokenKind::Number) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::SqlServerQueryHintClause, p.current().range.begin);
    p.take(); p.take();
    return true;
  }
  if (p.at("OPTIMIZE") && p.at("CORRELATED", 1) && p.at("UNION", 2) && p.at("ALL", 3)) {
    Parser::CstSpanGuard cst(p, cst::SyntaxKind::SqlServerQueryHintClause, p.current().range.begin);
    p.take(); p.take(); p.take(); p.take();
    return true;
  }
  return false;
}

} // namespace quesail::sql::compiler
