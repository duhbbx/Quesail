// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_direct_parser_internal.hpp"

namespace quesail::sql::cst::direct_detail {

const CstEventStream &DirectCstParser::parseScript() {
  stream_.startNode(SyntaxKind::Script);
  while (!eof()) {
    if (curKind() == SyntaxKind::EndOfFile) {
      emit();
      continue;
    }
    parseStatement(0);
  }
  stream_.finishNodeWithMeta(/*cleanBoundary=*/true, /*endsWithSemicolon=*/false);
  return stream_;
}

void DirectCstParser::parseSelectItemList(int depth) {
  stream_.startNode(SyntaxKind::SelectItemList);
  bool any = false;
  while (!atEofToken() && !atSemi() && !atSym(")")) {
    if (isClauseBoundary(tokText()) || isJoinStarter(tokText())) break;
    const std::size_t before = pos_;
    stream_.startNode(SyntaxKind::SelectItem);
    if (parseExpression(0, depth + 1)) {
      any = true;
      if (eatWord("AS")) {
        if (atIdent()) emit();
        else stream_.missingToken("alias", curRange());
      } else if (atIdent() && !isClauseBoundary(tokText()) && !isJoinStarter(tokText())) {
        emit();
      }
    } else {
      stream_.missingToken("expression", curRange());
    }
    stream_.finishNode();
    if (eatSym(",")) {
      if (atEofToken() || atSemi() || atSym(")") ||
          isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Trailing comma", curRange());
        stream_.finishNode();
        break;
      }
      continue;
    }
    if (pos_ == before) break;
  }
  if (!any) {
    stream_.missingToken("expression", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseSelectClause(int depth) {
  stream_.startNode(SyntaxKind::SelectClause);
  emit(); // SELECT
  if (eatWord("DISTINCT")) {
    if (atWord("ON") && atSym("(", 1)) {
      emit(); // ON
      parseParenGroup(depth + 1);
    }
  } else {
    eatWord("ALL");
  }
  if (atWord("TOP")) {
    emit(); // TOP
    parsePrimary(depth + 1);
  }
  parseSelectItemList(depth);
  stream_.finishNode();
}

void DirectCstParser::parseTableFactor(int depth) {
  eatWord("LATERAL");
  if (atSym("(")) {
    parseParenGroup(depth + 1);
  } else if (atIdent() && !isClauseBoundary(tokText()) && !isJoinStarter(tokText())) {
    parseQualifiedName();
  } else {
    return;
  }
  if (eatWord("AS")) {
    if (atIdent()) emit();
  } else if (atIdent() && !isClauseBoundary(tokText()) && !isJoinStarter(tokText()) &&
             !atWord("ON") && !atWord("USING")) {
    emit();
  }
}

void DirectCstParser::parseFromClause(int depth) {
  stream_.startNode(SyntaxKind::FromClause);
  emit(); // FROM
  bool any = false;
  while (!atEofToken() && !atSemi() && !atSym(")")) {
    if (isClauseBoundary(tokText()) || isJoinStarter(tokText()) || atWord("USING") ||
        (atWord("START") && atWord("WITH", 1)) ||
        (atWord("CONNECT") && atWord("BY", 1))) break;
    const std::size_t before = pos_;
    parseTableFactor(depth + 1);
    if (pos_ > before) any = true;
    if (eatSym(",")) {
      if (atEofToken() || atSemi() || atSym(")") ||
          isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Trailing comma", curRange());
        stream_.finishNode();
        break;
      }
      continue;
    }
    if (pos_ == before) break;
  }
  if (!any) {
    stream_.missingToken("table", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseJoinClause(int depth) {
  stream_.startNode(SyntaxKind::JoinClause);
  bool sawNatural = false;
  bool sawCross = false;
  bool sawInner = false;
  bool sawDirection = false;
  bool sawOuter = false;
  while (atWord("NATURAL") || atWord("INNER") || atWord("LEFT") || atWord("RIGHT") ||
         atWord("FULL") || atWord("CROSS") || atWord("OUTER")) {
    if (atWord("NATURAL")) sawNatural = true;
    else if (atWord("CROSS")) sawCross = true;
    else if (atWord("INNER")) sawInner = true;
    else if (atWord("LEFT") || atWord("RIGHT") || atWord("FULL")) sawDirection = true;
    else if (atWord("OUTER")) sawOuter = true;
    emit();
  }
  if ((sawOuter && !sawDirection && !atWord("APPLY")) ||
      (sawCross && (sawDirection || sawInner || sawOuter)) ||
      (sawInner && sawDirection)) {
    stream_.startNode(SyntaxKind::ErrorNode);
    stream_.error("Invalid join modifier combination", curRange());
    stream_.finishNode();
  }
  if (eatWord("JOIN") || eatWord("APPLY")) {
    const std::size_t tb = pos_;
    parseTableFactor(depth + 1);
    if (pos_ == tb) stream_.missingToken("table", curRange());
    if (eatWord("ON")) {
      if (sawNatural) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("NATURAL JOIN cannot have ON clause", curRange());
        stream_.finishNode();
      }
      if (!parseExpression(0, depth + 1)) {
        stream_.missingToken("condition", curRange());
      }
    } else if (eatWord("USING")) {
      if (sawNatural) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("NATURAL JOIN cannot have USING clause", curRange());
        stream_.finishNode();
      }
      if (atSym("(")) parseParenGroup(depth + 1);
      else stream_.missingToken("(", curRange());
    }
  } else {
    stream_.missingToken("JOIN", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseWhereLikeClause(SyntaxKind sk, int depth) {
  stream_.startNode(sk);
  emit(); // WHERE or HAVING
  if (!parseExpression(0, depth + 1)) {
    stream_.missingToken("expression", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseGroupByClause(int depth) {
  stream_.startNode(SyntaxKind::GroupByClause);
  emit(); // GROUP
  if (eatWord("BY")) {
    eatWord("ALL") || eatWord("DISTINCT");
    bool any = false;
    while (!atEofToken() && !atSemi() && !atSym(")")) {
      if (isClauseBoundary(tokText())) break;
      if (atWord("GROUPING") && atWord("SETS", 1)) {
        emit(); // GROUPING
        emit(); // SETS
        if (atSym("(")) parseParenGroup(depth + 1);
        else stream_.missingToken("(", curRange());
        any = true;
      } else if (!parseExpression(0, depth + 1)) {
        break;
      } else {
        any = true;
      }
      if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
      break;
    }
    if (!any) stream_.missingToken("expression", curRange());
  } else {
    stream_.missingToken("BY", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseWindowClause(int depth) {
  stream_.startNode(SyntaxKind::WindowClause);
  emit(); // WINDOW
  while (!atEofToken() && !atSemi() && !atSym(")")) {
    if (!atIdent() || isClauseBoundary(tokText())) break;
    emit(); // window name
    eatWord("AS");
    if (atSym("(")) parseWindowSpecBody(depth + 1);
    else stream_.missingToken("(", curRange());
    if (!eatSym(",")) break;
  }
  stream_.finishNode();
}

void DirectCstParser::parseOrderByClause(int depth) {
  stream_.startNode(SyntaxKind::OrderByClause);
  emit(); // ORDER
  if (eatWord("BY")) {
    bool any = false;
    while (!atEofToken() && !atSemi() && !atSym(")")) {
      if (isClauseBoundary(tokText())) break;
      if (!parseExpression(0, depth + 1)) break;
      any = true;
      eatWord("ASC") || eatWord("DESC");
      if (eatWord("NULLS")) eatWord("FIRST") || eatWord("LAST");
      if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
      break;
    }
    if (!any) stream_.missingToken("expression", curRange());
  } else {
    stream_.missingToken("BY", curRange());
  }
  stream_.finishNode();
}

void DirectCstParser::parseLimitClause(int depth) {
  stream_.startNode(SyntaxKind::LimitClause);
  const bool startedLimit = atWord("LIMIT");
  const bool startedOffset = atWord("OFFSET");
  emit(); // LIMIT / OFFSET / FETCH
  bool sawComma = false;
  if (startedLimit || startedOffset) {
    if (!parseExpression(0, depth + 1)) {
      stream_.missingToken("expression", curRange());
    } else if (startedLimit && eatSym(",")) {
      sawComma = true;
      if (!parseExpression(0, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
      if (atSym(",") || atWord("OFFSET")) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Unexpected extra limit clause", curRange());
        stream_.finishNode();
      }
    }
    if (startedLimit && !sawComma && eatWord("OFFSET")) {
      if (!parseExpression(0, depth + 1)) {
        stream_.missingToken("expression", curRange());
      }
    }
  }
  while (!atEofToken() && !atSemi() && !atSym(")")) {
    if (atWord("WITH") && atWord("TIES", 1)) {
      emit(); // WITH
      emit(); // TIES
      continue;
    }
    if (isClauseBoundary(tokText()) && !atWord("OFFSET") && !atWord("FETCH")) break;
    const std::size_t before = pos_;
    if (atWord("OFFSET") || atWord("FETCH") || atWord("FIRST") || atWord("NEXT") ||
        atWord("ROWS") || atWord("ROW") || atWord("ONLY") || atSym(",")) {
      emit();
      continue;
    }
    if (!parseExpression(0, depth + 1)) {
      if (pos_ == before) break;
    }
  }
  stream_.finishNode();
}

void DirectCstParser::parseWithClause(int depth) {
  stream_.startNode(SyntaxKind::WithClause);
  emit(); // WITH
  eatWord("RECURSIVE");
  while (!atEofToken() && !atSemi() && !atSym(")")) {
    if (!atIdent() || atWord("SELECT")) break;
    stream_.startNode(SyntaxKind::CteDefinition);
    emit(); // CTE name
    if (atSym("(")) parseParenGroup(depth + 1);
    eatWord("AS");
    eatWord("NOT");
    eatWord("MATERIALIZED");
    if (atSym("(")) parseParenGroup(depth + 1);
    else stream_.missingToken("(", curRange());
    stream_.finishNode();
    if (!eatSym(",")) break;
  }
  stream_.finishNode();
}

void DirectCstParser::parseReturningClause(int depth) {
  stream_.startNode(SyntaxKind::ReturningClause);
  emit(); // RETURNING
  parseSelectItemList(depth);
  stream_.finishNode();
}

void DirectCstParser::parseQueryClauses(int depth, bool stopAtCloseParen) {
  while (!atEofToken() && !atSemi()) {
    if (stopAtCloseParen && atSym(")")) break;
    const std::size_t before = pos_;
    if (atWord("WITH")) parseWithClause(depth);
    else if (atWord("SELECT")) parseSelectClause(depth);
    else if (atWord("FROM")) parseFromClause(depth);
    else if (isJoinStarter(tokText())) parseJoinClause(depth);
    else if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth);
    else if (atWord("GROUP")) parseGroupByClause(depth);
    else if (atWord("HAVING")) parseWhereLikeClause(SyntaxKind::HavingClause, depth);
    else if (atWord("WINDOW")) parseWindowClause(depth);
    else if (atWord("QUALIFY")) parseWhereLikeClause(SyntaxKind::WhereClause, depth);
    else if (atWord("ORDER")) parseOrderByClause(depth);
    else if (atWord("LIMIT") || atWord("OFFSET") || atWord("FETCH")) parseLimitClause(depth);
    else if (atWord("RETURNING")) parseReturningClause(depth);
    else if (atWord("UNION") || atWord("INTERSECT") || atWord("EXCEPT")) {
      stream_.startNode(SyntaxKind::SetOperationClause);
      emit();
      eatWord("ALL") || eatWord("DISTINCT");
      stream_.finishNode();
    } else {
      break;
    }
    if (pos_ == before) break;
  }
}

void DirectCstParser::parseInsertClause(int depth) {
  stream_.startNode(SyntaxKind::InsertClause);
  emit(); // INSERT
  eatWord("INTO");
  if (atIdent()) parseQualifiedName();
  else stream_.missingToken("table", curRange());
  if (atSym("(") && !atWord("SELECT", 1) && !atWord("WITH", 1)) {
    stream_.startNode(SyntaxKind::InsertColumnList);
    emit();
    while (!atEofToken() && !atSym(")") && !atSemi()) {
      if (atIdent()) emit();
      if (!eatSym(",")) break;
    }
    if (atSym(")")) emit();
    stream_.finishNode();
  }
  if (atWord("DEFAULT") && atWord("VALUES", 1)) {
    emit(); // DEFAULT
    emit(); // VALUES
  } else if (atWord("VALUES")) {
    stream_.startNode(SyntaxKind::ValuesClause);
    emit();
    while (atSym("(")) {
      if (atSym(")", 1)) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Empty VALUES tuple", curRange());
        emit();
        emit();
        stream_.finishNode();
      } else {
        parseParenGroup(depth + 1);
      }
      if (!eatSym(",")) break;
    }
    stream_.finishNode();
  } else if (atWord("SELECT") || atWord("WITH")) {
    parseQueryClauses(depth + 1, false);
  }
  if (atWord("ON") && atWord("CONFLICT", 1)) {
    emit(); // ON
    emit(); // CONFLICT
    if (atSym("(")) parseParenGroup(depth + 1);
    if (atWord("ON") && atWord("CONSTRAINT", 1)) {
      emit();
      emit();
      if (atIdent()) parseQualifiedName();
    }
    if (eatWord("DO")) {
      if (eatWord("NOTHING")) {
        // done
      } else if (eatWord("UPDATE")) {
        if (atWord("SET")) {
          stream_.startNode(SyntaxKind::SetClause);
          emit(); // SET
          while (!atEofToken() && !atSemi()) {
            if (atWord("WHERE") || atWord("RETURNING")) break;
            const std::size_t before = pos_;
            stream_.startNode(SyntaxKind::Assignment);
            if (atIdent()) parseQualifiedName();
            if (eatSym("=")) {
              if (!parseExpression(0, depth + 1)) {
                stream_.missingToken("expression", curRange());
              }
            }
            stream_.finishNode();
            if (eatSym(",")) {
      if (atEofToken() || atSemi() || atSym(")") ||
          isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Trailing comma", curRange());
        stream_.finishNode();
        break;
      }
      continue;
    }
            if (pos_ == before) break;
          }
          stream_.finishNode();
        }
        if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth + 1);
      }
    }
  } else if (atWord("ON") && atWord("DUPLICATE", 1) && atWord("KEY", 2) && atWord("UPDATE", 3)) {
    emit(); // ON
    emit(); // DUPLICATE
    emit(); // KEY
    emit(); // UPDATE
    stream_.startNode(SyntaxKind::SetClause);
    while (!atEofToken() && !atSemi()) {
      if (atWord("RETURNING")) break;
      const std::size_t before = pos_;
      stream_.startNode(SyntaxKind::Assignment);
      if (atIdent()) parseQualifiedName();
      if (eatSym("=")) {
        if (!parseExpression(0, depth + 1)) {
          stream_.missingToken("expression", curRange());
        }
      }
      stream_.finishNode();
      if (eatSym(",")) {
      if (atEofToken() || atSemi() || atSym(")") ||
          isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Trailing comma", curRange());
        stream_.finishNode();
        break;
      }
      continue;
    }
      if (pos_ == before) break;
    }
    stream_.finishNode();
  }
  if (atWord("RETURNING")) parseReturningClause(depth + 1);
  stream_.finishNode();
}

void DirectCstParser::parseUpdateClause(int depth) {
  stream_.startNode(SyntaxKind::UpdateClause);
  emit(); // UPDATE
  if (atIdent()) parseQualifiedName();
  if (eatWord("AS") && atIdent()) emit();
  else if (atIdent() && !atWord("SET")) emit();
  if (atWord("SET")) {
    stream_.startNode(SyntaxKind::SetClause);
    emit(); // SET
    bool any = false;
    while (!atEofToken() && !atSemi()) {
      if (atWord("WHERE") || atWord("RETURNING") || atWord("FROM")) break;
      const std::size_t before = pos_;
      stream_.startNode(SyntaxKind::Assignment);
      if (atIdent()) parseQualifiedName();
      if (eatSym("=")) {
        any = true;
        if (!parseExpression(0, depth + 1)) {
          stream_.missingToken("expression", curRange());
        }
      } else {
        stream_.missingToken("=", curRange());
      }
      stream_.finishNode();
      if (eatSym(",")) {
        if (atEofToken() || atSemi() || atSym(")") ||
            isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
          stream_.startNode(SyntaxKind::ErrorNode);
          stream_.error("Trailing comma", curRange());
          stream_.finishNode();
          break;
        }
        continue;
      }
      if (pos_ == before) break;
    }
    if (!any) stream_.missingToken("assignment", curRange());
    stream_.finishNode();
  }
  if (atWord("FROM")) {
    parseFromClause(depth + 1);
    while (isJoinStarter(tokText())) parseJoinClause(depth + 1);
  }
  if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth + 1);
  if (atWord("RETURNING")) parseReturningClause(depth + 1);
  stream_.finishNode();
}

void DirectCstParser::parseDeleteClause(int depth) {
  stream_.startNode(SyntaxKind::DeleteClause);
  emit(); // DELETE
  if (atWord("FROM")) {
    parseFromClause(depth + 1);
  }
  if (atWord("USING")) {
    emit(); // USING
    while (!atEofToken() && !atSemi()) {
      if (atWord("WHERE") || atWord("RETURNING") || isJoinStarter(tokText())) break;
      const std::size_t before = pos_;
      parseTableFactor(depth + 1);
      if (eatSym(",")) {
      if (atEofToken() || atSemi() || atSym(")") ||
          isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Trailing comma", curRange());
        stream_.finishNode();
        break;
      }
      continue;
    }
      if (pos_ == before) break;
    }
    while (isJoinStarter(tokText())) parseJoinClause(depth + 1);
  }
  if (atWord("WHERE")) parseWhereLikeClause(SyntaxKind::WhereClause, depth + 1);
  if (atWord("RETURNING")) parseReturningClause(depth + 1);
  stream_.finishNode();
}

void DirectCstParser::parseMergeClause(int depth) {
  stream_.startNode(SyntaxKind::MergeClause);
  emit(); // MERGE
  eatWord("INTO");
  parseTableFactor(depth + 1);
  if (eatWord("USING")) {
    parseTableFactor(depth + 1);
  }
  if (eatWord("ON")) {
    if (!parseExpression(0, depth + 1)) {
      stream_.missingToken("condition", curRange());
    }
  }
  while (atWord("WHEN") && !atEofToken() && !atSemi()) {
    emit(); // WHEN
    eatWord("NOT");
    eatWord("MATCHED");
    if (atWord("BY")) {
      emit();
      eatWord("SOURCE") || eatWord("TARGET");
    }
    if (eatWord("AND")) {
      if (!parseExpression(0, depth + 1)) {
        stream_.missingToken("condition", curRange());
      }
    }
    if (!eatWord("THEN")) {
      stream_.missingToken("THEN", curRange());
      break;
    }
    if (eatWord("UPDATE")) {
      if (atWord("SET")) {
        stream_.startNode(SyntaxKind::SetClause);
        emit(); // SET
        while (!atEofToken() && !atSemi() && !atWord("WHEN")) {
          const std::size_t before = pos_;
          stream_.startNode(SyntaxKind::Assignment);
          if (atIdent()) parseQualifiedName();
          if (eatSym("=")) {
            if (!parseExpression(0, depth + 1)) {
              stream_.missingToken("expression", curRange());
            }
          }
          stream_.finishNode();
          if (!eatSym(",")) break;
          if (pos_ == before) break;
        }
        stream_.finishNode();
      }
    } else if (eatWord("DELETE")) {
      // action done
    } else if (eatWord("INSERT")) {
      if (atSym("(") && !atWord("VALUES", 1)) {
        stream_.startNode(SyntaxKind::InsertColumnList);
        emit();
        while (!atEofToken() && !atSym(")") && !atSemi()) {
          if (atIdent()) parseQualifiedName();
          if (!eatSym(",")) break;
        }
        if (atSym(")")) emit();
        stream_.finishNode();
      }
      if (atWord("DEFAULT") && atWord("VALUES", 1)) {
        emit();
        emit();
      } else if (atWord("VALUES")) {
        stream_.startNode(SyntaxKind::ValuesClause);
        emit();
        if (atSym("(")) parseParenGroup(depth + 1);
        stream_.finishNode();
      }
    } else if (eatWord("DO")) {
      eatWord("NOTHING");
    } else {
      break;
    }
  }
  stream_.finishNode();
}

void DirectCstParser::parseCreateClause(int depth) {
  stream_.startNode(SyntaxKind::CreateClause);
  emit(); // CREATE
  if (atWord("OR") && atWord("REPLACE", 1)) { emit(); emit(); }
  eatWord("TEMP") || eatWord("TEMPORARY");
  eatWord("UNIQUE");
  if (atWord("TABLE")) {
    stream_.startNode(SyntaxKind::CreateTableClause);
    emit(); // TABLE
    if (atWord("IF") && atWord("NOT", 1) && atWord("EXISTS", 2)) {
      emit(); emit(); emit();
    }
    if (atIdent()) parseQualifiedName();
    if (atSym("(")) {
      stream_.startNode(SyntaxKind::ColumnDefList);
      emit(); // '('
      while (!atEofToken() && !atSym(")") && !atSemi()) {
        const std::size_t before = pos_;
        const bool isCon = atWord("PRIMARY") || atWord("UNIQUE") || atWord("FOREIGN") ||
                           atWord("CONSTRAINT") || atWord("CHECK");
        stream_.startNode(isCon ? SyntaxKind::ConstraintDef : SyntaxKind::ColumnDef);
        int pd = 0;
        while (!atEofToken() && !atSemi()) {
          if (pd == 0 && (atSym(",") || atSym(")"))) break;
          if (atSym("(")) ++pd;
          else if (atSym(")") && pd > 0) --pd;
          emit();
        }
        stream_.finishNode();
        if (eatSym(",")) {
          if (atSym(")")) {
            stream_.startNode(SyntaxKind::ErrorNode);
            stream_.error("Trailing comma in column definition list", curRange());
            stream_.finishNode();
            break;
          }
          continue;
        }
        if (pos_ == before) break;
      }
      if (atSym(")")) emit();
      else {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken(")", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
    }
    stream_.finishNode();
  } else if (atWord("VIEW")) {
    stream_.startNode(SyntaxKind::ViewClause);
    emit(); // VIEW
    if (atWord("IF") && atWord("NOT", 1) && atWord("EXISTS", 2)) {
      emit(); emit(); emit();
    }
    if (atIdent()) parseQualifiedName();
    if (atSym("(")) parseParenGroup(depth + 1);
    if (eatWord("AS") && (atWord("SELECT") || atWord("WITH"))) {
      parseQueryClauses(depth + 1, false);
    }
    stream_.finishNode();
  } else if (atWord("INDEX")) {
    stream_.startNode(SyntaxKind::IndexDef);
    emit(); // INDEX
    if (atWord("IF") && atWord("NOT", 1) && atWord("EXISTS", 2)) {
      emit(); emit(); emit();
    }
    if (atIdent()) parseQualifiedName();
    if (eatWord("ON") && atIdent()) parseQualifiedName();
    if (atSym("(")) parseParenGroup(depth + 1);
    stream_.finishNode();
  } else if (atWord("PROCEDURE") || atWord("FUNCTION")) {
    stream_.startNode(SyntaxKind::RoutineHeader);
    emit();
    if (atIdent()) parseQualifiedName();
    if (atSym("(")) {
      stream_.startNode(SyntaxKind::ParameterList);
      emit();
      int pd = 1;
      while (!atEofToken() && pd > 0) {
        if (atSym("(")) ++pd;
        else if (atSym(")")) --pd;
        emit();
      }
      stream_.finishNode();
    }
    stream_.finishNode();
    parseProceduralTail(depth + 1);
  }
  stream_.finishNode();
}

void DirectCstParser::parseAlterClause(int depth) {
  (void)depth;
  stream_.startNode(SyntaxKind::AlterClause);
  emit(); // ALTER
  if (eatWord("TABLE")) {
    if (atWord("IF") && atWord("EXISTS", 1)) { emit(); emit(); }
    if (atIdent()) parseQualifiedName();
    while (!atEofToken() && !atSemi()) {
      const std::size_t before = pos_;
      stream_.startNode(SyntaxKind::AlterAction);
      int pd = 0;
      while (!atEofToken() && !atSemi()) {
        if (pd == 0 && atSym(",")) break;
        if (atSym("(")) ++pd;
        else if (atSym(")") && pd > 0) --pd;
        emit();
      }
      stream_.finishNode();
      if (eatSym(",")) {
      if (atEofToken() || atSemi() || atSym(")") ||
          isClauseBoundary(tokText()) || isJoinStarter(tokText())) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Trailing comma", curRange());
        stream_.finishNode();
        break;
      }
      continue;
    }
      if (pos_ == before) break;
    }
  }
  stream_.finishNode();
}

void DirectCstParser::parseDropClause() {
  stream_.startNode(SyntaxKind::DropClause);
  emit(); // DROP
  while (!atEofToken() && !atSemi()) {
    if (atIdent() && !atWord("IF") && !atWord("EXISTS") && !atWord("CASCADE") &&
        !atWord("RESTRICT") && !atWord("TABLE") && !atWord("VIEW") &&
        !atWord("MATERIALIZED") && !atWord("INDEX") && !atWord("SCHEMA") &&
        !atWord("DATABASE")) {
      parseQualifiedName();
    } else {
      emit();
    }
  }
  stream_.finishNode();
}

void DirectCstParser::parseProceduralTail(int depth) {
  if (depth > kMaxParseDepth) return;
  while (!atEofToken() && !atSemi()) {
    if (atWord("DECLARE")) {
      stream_.startNode(SyntaxKind::DeclareSection);
      emit();
      while (!atEofToken() && !atWord("BEGIN") && !atWord("END")) {
        if (atWord("CURSOR")) {
          stream_.startNode(SyntaxKind::CursorDecl);
          while (!atEofToken() && !atSemi()) emit();
          if (atSemi()) emit();
          stream_.finishNode();
        } else {
          emit();
        }
      }
      stream_.finishNode();
      continue;
    }
    if (atWord("BEGIN") && !beginsTransactionOnly()) {
      parseBeginEndBlock(depth + 1);
      continue;
    }
    emit();
  }
}

void DirectCstParser::parseBeginEndBlock(int depth) {
  if (depth > kMaxParseDepth) return;
  stream_.startNode(SyntaxKind::BeginEndBlock);
  emit(); // BEGIN
  bool closedBegin = false;
  while (!atEofToken()) {
    if (atWord("END") && !isEndSubBlock()) {
      emit(); // END
      if (atIdent() && !atSemi()) emit();
      closedBegin = true;
      break;
    }
    if (atWord("IF")) {
      stream_.startNode(SyntaxKind::IfStatement);
      emit();
      bool closedIf = false;
      while (!atEofToken()) {
        if (atWord("END") && atWord("IF", 1)) {
          emit(); emit();
          if (atSemi()) emit();
          closedIf = true;
          break;
        }
        emit();
      }
      if (!closedIf) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken("END IF", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
      continue;
    }
    if (atWord("LOOP") || atWord("WHILE") || atWord("FOR")) {
      stream_.startNode(SyntaxKind::LoopStatement);
      emit();
      bool closedLoop = false;
      while (!atEofToken()) {
        if (atWord("END") && atWord("LOOP", 1)) {
          emit(); emit();
          if (atSemi()) emit();
          closedLoop = true;
          break;
        }
        emit();
      }
      if (!closedLoop) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.missingToken("END LOOP", curRange());
        stream_.finishNode();
      }
      stream_.finishNode();
      continue;
    }
    if (atWord("EXCEPTION")) {
      stream_.startNode(SyntaxKind::ExceptionBlock);
      emit();
      while (!atEofToken() && !(atWord("END") && !isEndSubBlock())) emit();
      stream_.finishNode();
      continue;
    }
    if (atWord("BEGIN") && !beginsTransactionOnly()) {
      parseBeginEndBlock(depth + 1);
      continue;
    }
    emit();
  }
  if (!closedBegin) {
    stream_.startNode(SyntaxKind::ErrorNode);
    stream_.missingToken("END", curRange());
    stream_.finishNode();
  }
  stream_.finishNode();
}

void DirectCstParser::parseStatement(int depth, bool stopAtCloseParen) {
  if (atEofToken()) return;
  stream_.startNode(SyntaxKind::Statement);
  const std::size_t stmtStart = pos_;
  if (depth <= kMaxParseDepth) {
    if (atWord("WITH") || atWord("SELECT")) {
      parseQueryClauses(depth + 1, stopAtCloseParen);
    } else if (atSym("(") && (atWord("SELECT", 1) || atWord("WITH", 1))) {
      parseParenGroup(depth + 1);
    } else if (atWord("VALUES")) {
      stream_.startNode(SyntaxKind::ValuesClause);
      emit(); // VALUES
      while (atSym("(")) {
        parseParenGroup(depth + 1);
        if (!eatSym(",")) break;
      }
      stream_.finishNode();
      while (!atEofToken() && !atSemi()) {
        if (stopAtCloseParen && atSym(")")) break;
        const std::size_t before = pos_;
        if (atWord("ORDER")) parseOrderByClause(depth + 1);
        else if (atWord("LIMIT") || atWord("OFFSET") || atWord("FETCH")) parseLimitClause(depth + 1);
        else break;
        if (pos_ == before) break;
      }
    } else if (atWord("INSERT")) {
      parseInsertClause(depth + 1);
    } else if (atWord("UPDATE")) {
      parseUpdateClause(depth + 1);
    } else if (atWord("DELETE")) {
      parseDeleteClause(depth + 1);
    } else if (atWord("MERGE")) {
      parseMergeClause(depth + 1);
    } else if (atWord("CREATE")) {
      parseCreateClause(depth + 1);
    } else if (atWord("ALTER")) {
      parseAlterClause(depth + 1);
    } else if (atWord("DROP")) {
      parseDropClause();
    } else if (atWord("DECLARE") || (atWord("BEGIN") && !beginsTransactionOnly())) {
      parseProceduralTail(depth + 1);
    }
  }

  // Lossless tail drain: guarantee every token before ';' or EOF (or ')') is emitted.
  int beginEndDepth = 0;
  int caseDepth = 0;
  int parenDepth = 0;
  bool endedWithSemi = false;
  while (!atEofToken()) {
    if (stopAtCloseParen && atSym(")") && parenDepth == 0) break;
    if (atSemi() && beginEndDepth == 0) {
      emit();
      endedWithSemi = true;
      break;
    }
    if (atWord("CASE")) ++caseDepth;
    else if (atWord("BEGIN") && !beginsTransactionOnly()) ++beginEndDepth;
    else if (atWord("END") && !isEndSubBlock()) {
      if (caseDepth > 0) --caseDepth;
      else if (beginEndDepth > 0) --beginEndDepth;
    }
    if (atSym("(")) {
      ++parenDepth;
      emit();
      continue;
    }
    if (atSym(")")) {
      if (parenDepth > 0) {
        --parenDepth;
        emit();
        continue;
      }
      if (!stopAtCloseParen) {
        stream_.startNode(SyntaxKind::ErrorNode);
        stream_.error("Unexpected ')'", curRange());
        emit();
        stream_.finishNode();
        continue;
      }
    }
    if (atSym("{") || atSym("}")) {
      stream_.startNode(SyntaxKind::ErrorNode);
      stream_.error("Unexpected brace token", curRange());
      emit();
      stream_.finishNode();
      continue;
    }
    emit();
  }
  const bool cleanBoundary = (beginEndDepth == 0 && caseDepth == 0);
  if (pos_ > stmtStart) {
    stream_.finishNodeWithMeta(cleanBoundary, endedWithSemi);
  } else {
    stream_.finishNode();
  }
}

} // namespace quesail::sql::cst::direct_detail
