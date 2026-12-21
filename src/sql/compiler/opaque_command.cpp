// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "parser.hpp"

namespace quesail::sql::compiler {

void Parser::consumeOpaqueDialectCommandInto(Statement &statement,
                                             bool trackBeginEndBlocks,
                                             bool isPackageBlock) {
  statement.kind = StatementKind::OpaqueDialectCommand;
  statement.ddl.reset();
  statement.inspection.reset();
  if (!trackBeginEndBlocks) {
    int depth = 0;
    while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
      if (at("(")) ++depth;
      else if (at(")") && depth > 0) --depth;
      take();
    }
    return;
  }

  bool hasBegin = false;
  for (std::size_t i = 0; cursor_ + i < tokens_.size(); ++i) {
    if (at("BEGIN", i)) { hasBegin = true; break; }
    if (i > 0 && (at("CREATE", i) || at("DROP", i))) break;
  }
  int parenDepth = 0;
  int blockDepth = isPackageBlock ? 1 : 0;
  int caseDepth = 0;
  bool sawEnd = false;
  while (current().kind != TokenKind::End) {
    if (at("(")) ++parenDepth;
    else if (at(")") && parenDepth > 0) --parenDepth;
    else if (parenDepth == 0) {
      if (at("BEGIN")) {
        ++blockDepth;
      } else if (at("CASE")) {
        ++caseDepth;
      } else if (at("END")) {
        if (at("CASE", 1)) {
          if (caseDepth > 0) --caseDepth;
          take();
        } else if (!at("IF", 1) && !at("LOOP", 1) && !at("WHILE", 1) && !at("FOR", 1)) {
          if (caseDepth > 0) {
            --caseDepth;
          } else {
            if (blockDepth > 0) --blockDepth;
            if (blockDepth == 0) sawEnd = true;
          }
        }
      } else if (at(";") && blockDepth == 0 && ((!hasBegin && !isPackageBlock) || sawEnd)) {
        break;
      }
    }
    take();
  }
}

Statement Parser::consumeOpaqueDialectCommand(bool trackBeginEndBlocks,
                                              bool isPackageBlock) {
  Statement statement;
  consumeOpaqueDialectCommandInto(statement, trackBeginEndBlocks, isPackageBlock);
  return statement;
}

} // namespace quesail::sql::compiler
