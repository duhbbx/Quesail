// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlserver_corpus_extensions.hpp"
#include "../dialect_ast_parser.hpp"

namespace quesail::sql::compiler {

void SqlServerCorpusExtensions::tableRevision(Parser &p, TableSource &table, bool rowSource) {
  if (!rowSource || p.context_.options.extension != SqlExtension::None) return;
  if (!p.at("FOR") || !p.at("SYSTEM_TIME", 1)) return;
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
  table.range.end = p.previous().range.end;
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

BasicTableIndex<NamePart> SqlServerCorpusExtensions::inlineIndex(Parser &p, const DdlSyntax &) {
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
  BasicTableIndex<NamePart> index;
  index.origin.begin = p.current().range.begin;
  p.expect("INDEX");
  index.name = p.namePart(true);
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

bool SqlServerCorpusExtensions::extendedDdl(Parser &p, std::optional<Statement> &out) {
  if (p.at("ALTER") && p.at("AUTHORIZATION", 1)) {
    out = DialectAstParser::parseAdminDdl(p);
    return true;
  }
  if (p.at("CREATE") && p.at("TYPE", 1)) {
    for (std::size_t i = 2; p.cursor_ + i + 1 < p.tokens_.size() && !p.at(";", i); ++i) {
      if (p.at("EXTERNAL", i) && p.at("NAME", i + 1)) {
        out = DialectAstParser::parseAdminDdl(p);
        return true;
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
      for (std::size_t j = i + 1; p.cursor_ + j + 1 < p.tokens_.size() && !p.at(";", j); ++j) {
        if (p.at("WITH", j) && (p.at("(", j + 1) || p.at("FILLFACTOR", j + 1))) {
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

} // namespace quesail::sql::compiler
