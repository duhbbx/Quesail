// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include <algorithm>

namespace quesail::sql::compiler {

bool Parser::expectRecoverable(std::string_view spelling) {
  if (eat(spelling)) return true;
  if (!recoveryEnabled_ || !recoveryBudgetRemaining())
    fail("expected '" + std::string(spelling) + "'", DiagnosticCode::ExpectedToken, std::string(spelling));
  reportDiagnostic(DiagnosticCode::ExpectedToken, current().range,
                   "expected '" + std::string(spelling) + "'", std::string(spelling));
  if (cstRecorder_) cstRecorder_->recordMissing(std::string(spelling), current().range);
  statementRecovered_ = true;
  return false;
}

bool Parser::atJoinBoundary() const {
  return at("JOIN") || at("INNER") || at("LEFT") || at("RIGHT") || at("FULL") ||
         at("CROSS") || at("NATURAL") || at("STRAIGHT_JOIN") || at("APPLY") || at("OUTER");
}

bool Parser::atSelectClauseBoundary() const {
  if (current().kind == TokenKind::End || at(";") || at(")")) return true;
  return at("FROM") || at("PREWHERE") || at("WHERE") || at("GROUP") || at("HAVING") ||
         at("WINDOW") || at("QUALIFY") || at("ORDER") || at("LIMIT") ||
         at("OFFSET") || at("FETCH") || at("SETTINGS") || at("ROWS") ||
         at("UNION") || at("INTERSECT") || at("EXCEPT") || at("MINUS") ||
         at("FOR") || at("LOCK") || at("INTO") ||
         (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("MODEL") &&
          (at("PARTITION", 1) || at("DIMENSION", 1) || at("REFERENCE", 1) || at("MAIN", 1) ||
           at("RETURN", 1) || at("IGNORE", 1) || at("KEEP", 1) || at("UNIQUE", 1) || at("RULES", 1)));
}

void Parser::syncToClauseBoundary(bool stopAtComma, bool stopAtCloseParen) {
  std::size_t parenDepth = 0;
  while (current().kind != TokenKind::End) {
    if ((cursor_ & 63u) == 0) checkStop(context_);
    if (at(";")) break;
    if (at("(")) { ++parenDepth; take(); continue; }
    if (at(")")) {
      if (parenDepth == 0) {
        if (stopAtCloseParen) break;
        take();
        continue;
      }
      --parenDepth;
      take();
      continue;
    }
    if (parenDepth == 0) {
      if (stopAtComma && at(",")) break;
      if (atSelectClauseBoundary()) break;
    }
    take();
  }
}

void Parser::syncToJoinOrClauseBoundary(bool stopAtComma) {
  std::size_t parenDepth = 0;
  while (current().kind != TokenKind::End) {
    if ((cursor_ & 63u) == 0) checkStop(context_);
    if (at(";")) break;
    if (at("(")) { ++parenDepth; take(); continue; }
    if (at(")")) {
      if (parenDepth == 0) break;
      --parenDepth;
      take();
      continue;
    }
    if (parenDepth == 0) {
      if (stopAtComma && at(",")) break;
      if (atJoinBoundary() || atSelectClauseBoundary()) break;
    }
    take();
  }
}

void Parser::syncInsideParens(bool stopAtComma) {
  std::size_t parenDepth = 0;
  while (current().kind != TokenKind::End) {
    if ((cursor_ & 63u) == 0) checkStop(context_);
    if (at(";")) break;
    if (at("(")) { ++parenDepth; take(); continue; }
    if (at(")")) {
      if (parenDepth == 0) break;
      --parenDepth;
      take();
      continue;
    }
    if (parenDepth == 0 && stopAtComma && at(",")) break;
    take();
  }
}

void Parser::syncDmlAssignmentBoundary() {
  std::size_t parenDepth = 0;
  while (current().kind != TokenKind::End) {
    if ((cursor_ & 63u) == 0) checkStop(context_);
    if (at(";")) break;
    if (at("(")) { ++parenDepth; take(); continue; }
    if (at(")")) { if (parenDepth == 0) break; --parenDepth; take(); continue; }
    if (parenDepth == 0 && (at(",") || at("FROM") || at("WHERE") || at("RETURNING") ||
                            at("OUTPUT") || at("ORDER") || at("LIMIT"))) {
      break;
    }
    take();
  }
}

std::optional<ExprId> Parser::recoverMissingExpression(std::size_t begin, bool stopAtComma,
                                                       bool stopAtCloseParen) {
  if (recordingExpected_ && cursor_ == expectedTokenIndex_) {
    recordExpectedExpression();
    recordExpectedIdentifier();
  }
  if (!recoveryEnabled_ || !recoveryBudgetRemaining()) return std::nullopt;
  if (nameToken() || (current().kind == TokenKind::Word && at("(", 1)))
    return std::nullopt;
  const bool boundary = current().kind == TokenKind::End || at(";") ||
                        (stopAtComma && at(",")) || (stopAtCloseParen && at(")")) ||
                        atSelectClauseBoundary() || atJoinBoundary();
  if (!boundary) return std::nullopt;
  reportDiagnostic(DiagnosticCode::ExpectedToken, current().range,
                   "expected expression", "expression");
  if (cstRecorder_) cstRecorder_->recordMissing("expression", current().range);
  return makeErrorExpr({begin, current().range.begin});
}

ExprId Parser::parseRecoverableBinaryRhs(std::size_t begin, int operandMinimum,
                                         bool postgresqlRestricted) {
  if (auto err = recoverMissingExpression(begin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) {
    return *err;
  }
  return expression(operandMinimum, postgresqlRestricted);
}

ExprId Parser::parseRecoverableCaseBranchExpr(std::size_t begin) {
  if (recoveryEnabled_ && recoveryBudgetRemaining() &&
      (at("WHEN") || at("ELSE") || at("END") || atSelectClauseBoundary() || atJoinBoundary())) {
    reportDiagnostic(DiagnosticCode::ExpectedToken, current().range,
                     "expected expression", "expression");
    if (cstRecorder_) cstRecorder_->recordMissing("expression", current().range);
    return makeErrorExpr({begin, current().range.begin});
  }
  return expression();
}

} // namespace quesail::sql::compiler
