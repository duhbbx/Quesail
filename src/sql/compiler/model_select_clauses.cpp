// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <cctype>
#include <functional>

namespace quesail::sql::compiler::model_detail {
namespace {

bool cstAsciiEqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

bool cstIsSkippable(cst::SyntaxRef ref) noexcept {
  if (!ref || ref.isMissing()) return true;
  if (ref.isToken()) {
    const auto *gt = ref.greenToken();
    return !gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End;
  }
  return false;
}

bool cstIsIdentToken(cst::SyntaxRef ref) noexcept {
  if (!ref || !ref.isToken()) return false;
  const auto *gt = ref.greenToken();
  return gt && (gt->tokenKind == TokenKind::Word || gt->tokenKind == TokenKind::Identifier);
}

void collectCstQualifiedParts(cst::SyntaxRef ref, std::string_view *out,
                              std::size_t maxParts, std::size_t &count) noexcept {
  if (!ref || count >= maxParts) return;
  if (ref.isToken()) {
    if (cstIsIdentToken(ref)) out[count++] = ref.unquotedText();
    return;
  }
  if (ref.kind() != cst::SyntaxKind::QualifiedName) return;
  for (const auto child : ref.children()) {
    if (count >= maxParts) break;
    if (cstIsSkippable(child)) continue;
    if (child.isToken() && cstIsIdentToken(child)) {
      out[count++] = child.unquotedText();
    } else if (child.isNode() && child.kind() == cst::SyntaxKind::QualifiedName) {
      collectCstQualifiedParts(child, out, maxParts, count);
    }
  }
}

std::optional<StatementKind> classifyCstLeadKeyword(std::string_view lead) noexcept {
  if (cstAsciiEqUpper(lead, "SELECT") || cstAsciiEqUpper(lead, "WITH") ||
      cstAsciiEqUpper(lead, "VALUES") || cstAsciiEqUpper(lead, "TABLE"))
    return StatementKind::Select;
  if (cstAsciiEqUpper(lead, "INSERT") || cstAsciiEqUpper(lead, "REPLACE"))
    return StatementKind::Insert;
  if (cstAsciiEqUpper(lead, "UPDATE")) return StatementKind::Update;
  if (cstAsciiEqUpper(lead, "DELETE")) return StatementKind::Delete;
  if (cstAsciiEqUpper(lead, "MERGE")) return StatementKind::Merge;
  if (cstAsciiEqUpper(lead, "TRUNCATE")) return StatementKind::Truncate;
  if (cstAsciiEqUpper(lead, "CREATE")) return StatementKind::Create;
  if (cstAsciiEqUpper(lead, "ALTER")) return StatementKind::Alter;
  if (cstAsciiEqUpper(lead, "DROP")) return StatementKind::Drop;
  if (cstAsciiEqUpper(lead, "BEGIN") || cstAsciiEqUpper(lead, "START") ||
      cstAsciiEqUpper(lead, "COMMIT") || cstAsciiEqUpper(lead, "ROLLBACK") ||
      cstAsciiEqUpper(lead, "SAVEPOINT") || cstAsciiEqUpper(lead, "RELEASE"))
    return StatementKind::Transaction;
  if (cstAsciiEqUpper(lead, "USE")) return StatementKind::UseSchema;
  if (cstAsciiEqUpper(lead, "CALL")) return StatementKind::Call;
  return std::nullopt;
}

cst::SyntaxRef findCstDmlTarget(cst::SyntaxRef clause, std::string_view skipA,
                                std::string_view skipB = {}) noexcept {
  if (!clause) return cst::SyntaxRef{};
  if (auto qn = clause.firstChildOfKind(cst::SyntaxKind::QualifiedName)) return qn;
  for (const auto child : clause.children()) {
    if (cstIsSkippable(child)) continue;
    if (child.isToken()) {
      const std::string_view t = child.text();
      if (cstAsciiEqUpper(t, skipA) || (!skipB.empty() && cstAsciiEqUpper(t, skipB)) ||
          cstAsciiEqUpper(t, "IGNORE") || cstAsciiEqUpper(t, "OR") ||
          cstAsciiEqUpper(t, "ONLY") || cstAsciiEqUpper(t, "LOW_PRIORITY") ||
          cstAsciiEqUpper(t, "QUICK") || cstAsciiEqUpper(t, "TABLE"))
        continue;
      if (cstIsIdentToken(child)) return child;
    }
    if (child.kind() == cst::SyntaxKind::QualifiedName) return child;
  }
  return cst::SyntaxRef{};
}

std::optional<StatementKind> mapCstSpecializedStatementKind(cst::SyntaxKind kind) noexcept {
  switch (kind) {
  case cst::SyntaxKind::RenameStatement: return StatementKind::Rename;
  case cst::SyntaxKind::CommentStatement: return StatementKind::Comment;
  case cst::SyntaxKind::InspectStatement: return StatementKind::Inspect;
  case cst::SyntaxKind::PreparedStatement: return StatementKind::Prepared;
  case cst::SyntaxKind::RoleStatement: return StatementKind::Role;
  case cst::SyntaxKind::PragmaStatement: return StatementKind::Pragma;
  case cst::SyntaxKind::VacuumStatement: return StatementKind::Vacuum;
  case cst::SyntaxKind::TriggerSetStatement: return StatementKind::TriggerSet;
  case cst::SyntaxKind::CopyStatement: return StatementKind::Copy;
  case cst::SyntaxKind::SqliteMaintenanceStatement: return StatementKind::SqliteMaintenance;
  case cst::SyntaxKind::LockTableStatement: return StatementKind::LockTable;
  case cst::SyntaxKind::UnlockTablesStatement: return StatementKind::UnlockTables;
  case cst::SyntaxKind::RowPolicyStatement: return StatementKind::RowPolicy;
  case cst::SyntaxKind::ExplainStatement: return StatementKind::Explain;
  case cst::SyntaxKind::CursorStatement: return StatementKind::Cursor;
  case cst::SyntaxKind::MultiInsertStatement: return StatementKind::MultiInsert;
  case cst::SyntaxKind::DeclareTableVarStatement: return StatementKind::DeclareTableVariable;
  case cst::SyntaxKind::SpannerChangeStreamStatement: return StatementKind::SpannerChangeStream;
  case cst::SyntaxKind::DialectAdminDdlStatement: return StatementKind::DialectAdminDdl;
  case cst::SyntaxKind::DialectGrantStatement: return StatementKind::DialectGrant;
  case cst::SyntaxKind::DialectMaintenanceStatement: return StatementKind::DialectMaintenance;
  case cst::SyntaxKind::DialectSessionStatement: return StatementKind::DialectSession;
  case cst::SyntaxKind::DialectDataTransferStatement: return StatementKind::DialectDataTransfer;
  case cst::SyntaxKind::DialectDmlStatement: return StatementKind::DialectDml;
  case cst::SyntaxKind::DialectDynamicExecStatement: return StatementKind::DialectDynamicExec;
  case cst::SyntaxKind::DialectExplainStatement: return StatementKind::DialectExplain;
  case cst::SyntaxKind::RoutineBlockStatement: return StatementKind::RoutineBlock;
  default: return std::nullopt;
  }
}

SourceRange cstTrimmedRange(cst::SyntaxRef ref, bool stripTrailingSemicolon) noexcept {
  if (!ref) return {};
  const auto first = ref.firstToken();
  if (!first) return ref.textRange();
  auto last = ref.lastToken();
  if (!last) return first.textRange();
  if (stripTrailingSemicolon && last.kind() == cst::SyntaxKind::Semicolon) {
    cst::SyntaxRef prev;
    if (ref.isNode()) {
      for (const auto ch : ref.children()) {
        if (!ch || cstIsSkippable(ch)) continue;
        if (ch.kind() == cst::SyntaxKind::Semicolon) break;
        if (auto lt = ch.lastToken()) prev = lt;
      }
    }
    if (prev) last = prev;
  }
  const auto fr = first.textRange();
  const auto lr = last.textRange();
  return lr.end >= fr.begin ? SourceRange{fr.begin, lr.end} : ref.textRange();
}

bool cstSameRange(SourceRange a, SourceRange b) noexcept {
  return a.begin == b.begin && a.end == b.end;
}

bool cstRangeMatches(cst::SyntaxRef ref, SourceRange target) noexcept {
  if (!ref) return false;
  if (cstSameRange(ref.fullRange(), target) || cstSameRange(ref.textRange(), target)) return true;
  if (cstSameRange(cstTrimmedRange(ref, false), target)) return true;
  return cstSameRange(cstTrimmedRange(ref, true), target);
}

bool cstRangeEncloses(cst::SyntaxRef ref, SourceRange target) noexcept {
  if (!ref) return false;
  const auto r = ref.fullRange();
  return r.begin <= target.begin && target.end <= r.end;
}

cst::StatementRef findNestedCstStatementMatch(cst::SyntaxRef node, SourceRange target,
                                              std::size_t depth) noexcept {
  if (!node || !node.isNode() || depth == 0) return {};
  for (const auto ch : node.children()) {
    if (!ch || !ch.isNode()) continue;
    if (ch.kind() == cst::SyntaxKind::Statement && cstRangeMatches(ch, target))
      return cst::StatementRef(ch);
    if (cstRangeEncloses(ch, target)) {
      if (auto nested = findNestedCstStatementMatch(ch, target, depth - 1)) return nested;
    }
  }
  return {};
}

cst::JoinClauseRef findCstJoinMatch(cst::SyntaxRef node, SourceRange target,
                                    std::size_t depth) noexcept {
  if (!node || !node.isNode() || depth == 0) return {};
  for (const auto ch : node.children()) {
    if (!ch || !ch.isNode()) continue;
    if (ch.kind() == cst::SyntaxKind::JoinClause && cstRangeMatches(ch, target))
      return cst::JoinClauseRef(ch);
    if (cstRangeEncloses(ch, target)) {
      if (auto nested = findCstJoinMatch(ch, target, depth - 1)) return nested;
    }
  }
  return {};
}

struct CstClauseCounts {
  std::size_t tableSource = 0;
  std::size_t onClause = 0;
  std::size_t usingClause = 0;
  std::size_t whenClause = 0;
  std::size_t elseClause = 0;
  std::size_t windowFrame = 0;
  std::size_t groupingSets = 0;
};

void collectCstClauseCounts(cst::SyntaxRef node, CstClauseCounts &out,
                            std::size_t depth, bool isRoot) noexcept {
  if (!node || !node.isNode() || depth == 0) return;
  for (const auto ch : node.children()) {
    if (!ch || !ch.isNode()) continue;
    const auto k = ch.kind();
    if (!isRoot && (k == cst::SyntaxKind::Statement || k == cst::SyntaxKind::SubqueryExpression))
      continue;
    switch (k) {
    case cst::SyntaxKind::TableSourceNode: ++out.tableSource; break;
    case cst::SyntaxKind::OnClause: ++out.onClause; break;
    case cst::SyntaxKind::UsingClause: ++out.usingClause; break;
    case cst::SyntaxKind::WhenClause: ++out.whenClause; break;
    case cst::SyntaxKind::ElseClause: ++out.elseClause; break;
    case cst::SyntaxKind::WindowFrameClause: ++out.windowFrame; break;
    case cst::SyntaxKind::GroupingSetsClause: ++out.groupingSets; break;
    default: break;
    }
    collectCstClauseCounts(ch, out, depth - 1, false);
  }
}

cst::SyntaxRef firstNonSkippableChild(cst::SyntaxRef node) noexcept {
  if (!node || !node.isNode()) return {};
  for (const auto ch : node.children()) {
    if (!cstIsSkippable(ch)) return ch;
  }
  return {};
}

} // namespace

cst::StatementRef findCstStatementByRange(const Compilation &c, SourceRange range) noexcept {
  if (!c.cstRoot || range.end <= range.begin) return {};
  const auto root = cst::SyntaxRef::root(c.cstRoot.get(), c.source.text());
  for (const auto s : root.childrenAs<cst::StatementRef>()) {
    if (cstSameRange(s.fullRange(), range) || cstSameRange(s.textRange(), range)) return s;
  }
  for (const auto s : root.childrenAs<cst::StatementRef>()) {
    if (cstSameRange(cstTrimmedRange(s, false), range) ||
        cstSameRange(cstTrimmedRange(s, true), range)) return s;
  }
  return findNestedCstStatementMatch(root, range, 32);
}

cst::JoinClauseRef findCstJoinByRange(const Compilation &c, SourceRange range) noexcept {
  if (!c.cstRoot || range.end <= range.begin) return {};
  const auto root = cst::SyntaxRef::root(c.cstRoot.get(), c.source.text());
  cst::StatementRef bestStmt{};
  std::size_t bestWidth = std::numeric_limits<std::size_t>::max();
  for (const auto s : root.childrenAs<cst::StatementRef>()) {
    if (cstRangeEncloses(s, range)) {
      const std::size_t w = s.widthBytes();
      if (w < bestWidth) {
        bestWidth = w;
        bestStmt = s;
      }
    }
  }
  if (bestStmt) {
    if (auto j = findCstJoinMatch(bestStmt, range, 64)) return j;
  }
  return findCstJoinMatch(root, range, 64);
}

std::optional<StatementKind> classifyCstStatementKind(cst::StatementRef stmt) noexcept {
  if (!stmt) return std::nullopt;
  if (auto k = mapCstSpecializedStatementKind(stmt.kind())) return k;
  if (stmt.isNode()) {
    for (const auto ch : stmt.children()) {
      if (!ch || !ch.isNode()) continue;
      if (auto k = mapCstSpecializedStatementKind(ch.kind())) return k;
    }
  }
  if (stmt.insertClause()) return StatementKind::Insert;
  if (stmt.updateClause()) return StatementKind::Update;
  if (stmt.deleteClause()) return StatementKind::Delete;
  if (stmt.mergeClause()) return StatementKind::Merge;
  if (stmt.truncateClause()) return StatementKind::Truncate;
  if (stmt.transactionClause()) return StatementKind::Transaction;
  if (stmt.selectClause() || stmt.setOperationClause()) return StatementKind::Select;
  if (stmt.createClause() || stmt.createTableClause()) return StatementKind::Create;
  if (stmt.alterClause()) return StatementKind::Alter;
  if (stmt.dropClause()) return StatementKind::Drop;
  if (auto ds = stmt.dialectStatement()) {
    if (auto head = ds->headKeyword()) return classifyCstLeadKeyword(head.text());
  }
  if (auto tok = stmt.firstToken()) return classifyCstLeadKeyword(tok.text());
  return std::nullopt;
}

std::optional<StatementKind> cstSourceStatementKind(cst::StatementRef stmt) noexcept {
  if (!stmt) return std::nullopt;
  for (const auto child : stmt.children()) {
    if (!child || !child.isNode()) continue;
    if (child.kind() == cst::SyntaxKind::Statement) {
      return classifyCstStatementKind(cst::StatementRef(child));
    }
    if (child.kind() == cst::SyntaxKind::MergeClause) return StatementKind::Merge;
    if (child.kind() == cst::SyntaxKind::InsertClause) return StatementKind::Insert;
    if (child.kind() == cst::SyntaxKind::UpdateClause) return StatementKind::Update;
    if (child.kind() == cst::SyntaxKind::DeleteClause) return StatementKind::Delete;
    if (child.kind() == cst::SyntaxKind::SelectClause) return StatementKind::Select;
  }
  return std::nullopt;
}

std::optional<SourceRange> cstStarProjectionRange(cst::StatementRef stmt) noexcept {
  if (!stmt) return std::nullopt;
  const auto sel = stmt.selectClause();
  if (!sel) return std::nullopt;
  const auto items = sel->itemList();
  if (!items) return std::nullopt;
  for (const auto item : items.childrenAs<cst::SelectItemRef>()) {
    if (item.isStar()) return item.fullRange();
    if (auto star = item.firstChildOfKind(cst::SyntaxKind::StarExpr)) return star.textRange();
  }
  return std::nullopt;
}

bool cstSelectHasStarProjection(cst::StatementRef stmt) noexcept {
  return cstStarProjectionRange(stmt).has_value();
}

bool cstHasNonNullLimit(cst::StatementRef stmt) noexcept {
  if (!stmt) return false;
  const auto lim = stmt.limitClause();
  if (!lim || !lim->leadToken()) return false;
  bool sawNull = false;
  bool sawOtherValue = false;
  bool skippedLead = false;
  for (const auto ch : lim->children()) {
    if (cstIsSkippable(ch)) continue;
    if (!skippedLead) {
      skippedLead = true;
      continue;
    }
    const auto k = ch.kind();
    if (k == cst::SyntaxKind::NullLiteral ||
        (ch.isToken() && cstAsciiEqUpper(ch.text(), "NULL"))) {
      sawNull = true;
    } else if (k == cst::SyntaxKind::NumberLiteral || k == cst::SyntaxKind::ParameterExpr ||
               k == cst::SyntaxKind::LiteralExpression || ch.isNode()) {
      sawOtherValue = true;
    } else if (ch.isToken() && !cstAsciiEqUpper(ch.text(), "ALL") &&
               !cstAsciiEqUpper(ch.text(), "ROWS") && !cstAsciiEqUpper(ch.text(), "ROW") &&
               !cstAsciiEqUpper(ch.text(), "ONLY") && !cstAsciiEqUpper(ch.text(), "NEXT") &&
               !cstAsciiEqUpper(ch.text(), "FIRST") && !cstAsciiEqUpper(ch.text(), "FETCH")) {
      sawOtherValue = true;
    }
  }
  return !(sawNull && !sawOtherValue);
}

std::optional<bool> cstTrinoUnnestJoinIsOnTrue(cst::JoinClauseRef join,
                                               SourceRange *outRange) noexcept {
  if (!join) return std::nullopt;
  const auto onTok = join.onToken();
  if (!onTok) return std::nullopt;
  cst::SyntaxRef firstCond{};
  std::size_t sigCount = 0;
  const auto inspectCondChild = [&](cst::SyntaxRef child) {
    if (cstIsSkippable(child)) return;
    if (child.isNode() &&
        (child.kind() == cst::SyntaxKind::LiteralExpression ||
         child.kind() == cst::SyntaxKind::BooleanLiteral ||
         child.kind() == cst::SyntaxKind::NameExpr)) {
      if (auto head = child.firstToken()) {
        if (!firstCond) firstCond = head;
        ++sigCount;
      }
      return;
    }
    if (!firstCond) firstCond = child;
    ++sigCount;
  };
  if (auto oc = join.firstChildOfKind(cst::SyntaxKind::OnClause)) {
    bool afterOn = false;
    for (const auto child : oc.children()) {
      if (cstIsSkippable(child)) continue;
      if (!afterOn) {
        if (child.isToken() && cstAsciiEqUpper(child.text(), "ON")) afterOn = true;
        continue;
      }
      inspectCondChild(child);
    }
  } else {
    bool afterOn = false;
    for (const auto child : join.children()) {
      if (cstIsSkippable(child)) continue;
      if (!afterOn) {
        if (child.isToken() && child.offset() == onTok.offset()) afterOn = true;
        continue;
      }
      inspectCondChild(child);
    }
  }
  if (!firstCond) return std::nullopt;
  if (outRange) *outRange = firstCond.textRange();
  return sigCount == 1 && firstCond.isToken() && cstAsciiEqUpper(firstCond.text(), "TRUE");
}

std::string_view cstQualifiedNameLast(cst::SyntaxRef ref) noexcept {
  if (!ref) return {};
  if (auto qn = ref.as<cst::QualifiedNameRef>()) {
    if (auto last = qn->lastPart()) return last.unquotedText();
    return {};
  }
  return ref.isToken() ? ref.unquotedText() : std::string_view{};
}

std::size_t cstQualifiedNameParts(cst::SyntaxRef ref, std::string_view *out,
                                  std::size_t maxParts) noexcept {
  if (!ref || !out || maxParts == 0) return 0;
  std::size_t count = 0;
  collectCstQualifiedParts(ref, out, maxParts, count);
  return count;
}

CstExprLoweringInfo inspectCstExpr(cst::SyntaxRef expr) noexcept {
  CstExprLoweringInfo info;
  if (!expr) return info;
  info.kind = expr.kind();
  info.range = expr.textRange();
  info.text = expr.text();
  switch (expr.kind()) {
  case cst::SyntaxKind::BinaryExpression: {
    const auto bin = cst::BinaryExprRef(expr);
    info.primary = bin.lhs();
    info.secondary = bin.rhs();
    if (auto op = bin.operatorToken()) info.opText = op.text();
    break;
  }
  case cst::SyntaxKind::UnaryExpression: {
    const auto un = cst::UnaryExprRef(expr);
    if (auto op = un.operatorToken()) info.opText = op.text();
    info.primary = un.operand();
    break;
  }
  case cst::SyntaxKind::WindowExpr: {
    if (auto fnNode = expr.firstChildOfKind(cst::SyntaxKind::FunctionCall)) {
      const auto fn = cst::FunctionCallRef(fnNode);
      info.primary = fn.nameNode();
      info.secondary = fn.argumentList();
    }
    info.overClause = expr.firstChildOfKind(cst::SyntaxKind::OverClause);
    info.isWindowedCall = static_cast<bool>(info.overClause);
    break;
  }
  case cst::SyntaxKind::FunctionCall: {
    const auto fn = cst::FunctionCallRef(expr);
    info.primary = fn.nameNode();
    info.secondary = fn.argumentList();
    info.overClause = fn.overClause();
    info.isWindowedCall = static_cast<bool>(info.overClause);
    break;
  }
  case cst::SyntaxKind::CaseExpression: {
    const auto cs = cst::CaseExprRef(expr);
    info.primary = cs.caseToken();
    info.secondary = cs.elseToken();
    break;
  }
  case cst::SyntaxKind::CastExpression: {
    const auto cast = cst::CastExprRef(expr);
    info.primary = cast.inputExpr();
    if (auto ts = cast.typeSpec()) {
      info.typeSpec = *ts;
      info.hasTypeSpec = true;
    }
    break;
  }
  case cst::SyntaxKind::LiteralExpression:
  case cst::SyntaxKind::NumberLiteral:
  case cst::SyntaxKind::StringLiteral:
  case cst::SyntaxKind::BooleanLiteral:
  case cst::SyntaxKind::NullLiteral: {
    if (auto lit = expr.as<cst::LiteralExprRef>()) {
      if (auto head = lit->headToken()) {
        info.primary = head;
        info.text = head.text();
        info.range = head.textRange();
      }
    } else if (auto head = expr.firstToken()) {
      info.primary = head;
      info.text = head.text();
      info.range = head.textRange();
    }
    break;
  }
  case cst::SyntaxKind::SubqueryExpression: {
    const auto sub = cst::SubqueryExprRef(expr);
    info.isSubquery = true;
    if (auto inner = sub.innerStatement()) info.primary = *inner;
    break;
  }
  case cst::SyntaxKind::NameExpr: {
    if (auto qn = expr.firstChildOfKind(cst::SyntaxKind::QualifiedName)) {
      const auto qr = cst::QualifiedNameRef(qn);
      info.primary = qr.firstPart();
      info.secondary = qr.lastPart();
      if (info.secondary && info.secondary.isToken() && info.secondary.text() == "*")
        info.isStar = true;
    } else {
      info.primary = expr.firstToken();
      info.secondary = expr.lastToken();
      if (info.secondary && info.secondary.isToken() && info.secondary.text() == "*")
        info.isStar = true;
    }
    break;
  }
  case cst::SyntaxKind::StarExpr:
    info.isStar = true;
    info.primary = expr.firstToken();
    break;
  case cst::SyntaxKind::BetweenExpr: {
    info.primary = firstNonSkippableChild(expr);
    info.opText = expr.firstWordToken("NOT") ? "NOT BETWEEN" : "BETWEEN";
    break;
  }
  case cst::SyntaxKind::InExpr: {
    info.primary = firstNonSkippableChild(expr);
    info.opText = expr.firstWordToken("NOT") ? "NOT IN" : "IN";
    if (auto sub = expr.firstChildOfKind(cst::SyntaxKind::SubqueryExpression)) {
      info.secondary = sub;
      info.isSubquery = true;
    } else if (auto grp = expr.firstChildOfKind(cst::SyntaxKind::ParenthesizedGroup)) {
      info.secondary = grp;
    }
    break;
  }
  case cst::SyntaxKind::IsNullExpr: {
    info.primary = firstNonSkippableChild(expr);
    info.opText = expr.firstWordToken("NOT") ? "IS NOT NULL" : "IS NULL";
    break;
  }
  case cst::SyntaxKind::ExistsExpr: {
    info.isSubquery = true;
    info.opText = expr.firstWordToken("NOT") ? "NOT EXISTS" : "EXISTS";
    if (auto sub = expr.firstChildOfKind(cst::SyntaxKind::SubqueryExpression))
      info.primary = sub;
    else if (auto inner = expr.firstChildOfKindRecursive(cst::SyntaxKind::Statement, 4))
      info.primary = inner;
    break;
  }
  case cst::SyntaxKind::TruthTestExpr: {
    info.primary = firstNonSkippableChild(expr);
    if (auto tok = expr.lastToken()) info.opText = tok.text();
    break;
  }
  case cst::SyntaxKind::IntervalExpr:
    info.primary = firstNonSkippableChild(expr);
    info.secondary = expr.lastToken();
    break;
  case cst::SyntaxKind::ExtractExpr:
    info.primary = firstNonSkippableChild(expr);
    info.secondary = expr.firstChildOfKind(cst::SyntaxKind::ParenthesizedGroup);
    break;
  case cst::SyntaxKind::AtTimeZoneExpr: {
    info.primary = firstNonSkippableChild(expr);
    info.secondary = expr.lastToken();
    info.opText = "AT TIME ZONE";
    break;
  }
  case cst::SyntaxKind::SubscriptExpr: {
    info.primary = firstNonSkippableChild(expr);
    if (auto tok = expr.lastToken()) info.secondary = tok;
    break;
  }
  case cst::SyntaxKind::RowExpr:
  case cst::SyntaxKind::ArrayConstructorExpr:
  case cst::SyntaxKind::DuckDbLambdaExpr:
    info.primary = firstNonSkippableChild(expr);
    break;
  case cst::SyntaxKind::AggregateFilterExpr: {
    info.primary = firstNonSkippableChild(expr);
    info.secondary = expr.firstChildOfKind(cst::SyntaxKind::WhereClause);
    info.opText = "FILTER";
    break;
  }
  case cst::SyntaxKind::TypedLiteralExpr:
    info.primary = expr.firstToken();
    info.secondary = expr.lastToken();
    break;
  case cst::SyntaxKind::ParameterExpr:
    info.primary = expr.firstToken();
    break;
  case cst::SyntaxKind::QualifiedName: {
    const auto qn = cst::QualifiedNameRef(expr);
    info.primary = qn.firstPart();
    info.secondary = qn.lastPart();
    if (info.secondary && info.secondary.isToken() && info.secondary.text() == "*")
      info.isStar = true;
    break;
  }
  case cst::SyntaxKind::TypeSpec: {
    const auto ts = cst::TypeSpecRef(expr);
    info.typeSpec = expr;
    info.hasTypeSpec = true;
    info.primary = ts.nameNode();
    info.secondary = ts.arguments();
    break;
  }
  case cst::SyntaxKind::Token:
    info.isStar = (expr.text() == "*");
    break;
  default:
    break;
  }
  return info;
}

CstDmlLoweringInfo inspectCstDml(cst::StatementRef stmt) {
  CstDmlLoweringInfo info;
  if (!stmt) return info;
  info.kind = classifyCstStatementKind(stmt);
  info.origin = stmt.fullRange();
  if (auto ret = stmt.returningClause()) {
    info.returningClause = *ret;
    info.hasReturning = true;
  }
  if (auto wh = stmt.whereClause()) {
    info.whereClause = *wh;
    info.hasWhere = true;
  }
  if (auto ins = stmt.insertClause()) {
    info.targetName = findCstDmlTarget(*ins, "INSERT", "INTO");
    info.hasColumnList = static_cast<bool>(ins->columnList());
    info.hasValues = ins->valuesClause().has_value();
    if (auto sc = ins->setClause()) {
      info.hasSet = true;
      for (const auto a : sc->assignments()) info.assignments.push_back(a);
    }
    if (!info.hasReturning) {
      if (auto ret = ins->returningClause()) {
        info.returningClause = *ret;
        info.hasReturning = true;
      }
    }
    for (const auto cf : ins->childrenAs<cst::ConflictClauseRef>()) {
      info.conflicts.push_back(cf);
      for (const auto a : cf.assignments()) info.assignments.push_back(a);
    }
    for (const auto cf : stmt.childrenAs<cst::ConflictClauseRef>()) {
      info.conflicts.push_back(cf);
      for (const auto a : cf.assignments()) info.assignments.push_back(a);
    }
  } else if (auto upd = stmt.updateClause()) {
    info.targetName = findCstDmlTarget(*upd, "UPDATE");
    if (auto sc = upd->setClause()) {
      info.hasSet = true;
      for (const auto a : sc->assignments()) info.assignments.push_back(a);
    }
    if (!info.hasWhere) {
      if (auto wh = upd->whereClause()) {
        info.whereClause = *wh;
        info.hasWhere = true;
      }
    }
    if (!info.hasReturning) {
      if (auto ret = upd->returningClause()) {
        info.returningClause = *ret;
        info.hasReturning = true;
      }
    }
  } else if (auto del = stmt.deleteClause()) {
    info.targetName = findCstDmlTarget(*del, "DELETE", "FROM");
    if (!info.hasWhere) {
      if (auto wh = del->whereClause()) {
        info.whereClause = *wh;
        info.hasWhere = true;
      }
    }
    if (!info.hasReturning) {
      if (auto ret = del->returningClause()) {
        info.returningClause = *ret;
        info.hasReturning = true;
      }
    }
  } else if (auto mrg = stmt.mergeClause()) {
    info.targetName = findCstDmlTarget(*mrg, "MERGE", "INTO");
    for (const auto act : mrg->childrenAs<cst::MergeActionClauseRef>())
      info.mergeActions.push_back(act);
    for (const auto act : stmt.childrenAs<cst::MergeActionClauseRef>())
      info.mergeActions.push_back(act);
  } else if (auto tr = stmt.truncateClause()) {
    info.targetName = tr->targetName();
    if (!info.targetName) info.targetName = findCstDmlTarget(*tr, "TRUNCATE", "TABLE");
  } else if (auto tx = stmt.transactionClause()) {
    if (auto act = tx->actionToken()) info.transactionAction = act.text();
    if (auto sp = tx->savepointName()) info.savepointName = sp.unquotedText();
  }
  CstClauseCounts counts;
  collectCstClauseCounts(stmt, counts, 32, true);
  info.whenClauseCount = counts.whenClause;
  info.elseClauseCount = counts.elseClause;
  return info;
}

CstSelectLoweringInfo inspectCstSelect(cst::StatementRef stmt) {
  CstSelectLoweringInfo info;
  if (!stmt) return info;
  info.kind = classifyCstStatementKind(stmt);
  info.origin = stmt.fullRange();
  info.withClause = stmt.withClause();
  info.selectClause = stmt.selectClause();
  info.fromClause = stmt.fromClause();
  info.whereClause = stmt.whereClause();
  info.groupByClause = stmt.groupByClause();
  info.havingClause = stmt.havingClause();
  info.windowClause = stmt.windowClause();
  info.orderByClause = stmt.orderByClause();
  info.limitClause = stmt.limitClause();
  info.returningClause = stmt.returningClause();
  info.setOperationClause = stmt.setOperationClause();
  if (info.withClause) {
    for (const auto cte : info.withClause->ctes()) {
      (void)cte;
      ++info.cteCount;
    }
  }
  if (info.fromClause) {
    for (const auto j : info.fromClause->joins()) {
      (void)j;
      ++info.joinCount;
    }
  }
  for (const auto j : stmt.joinClauses()) {
    (void)j;
    ++info.joinCount;
  }
  for (const auto dc : stmt.dialectClauses()) {
    ++info.dialectClauseCount;
    for (const auto opt : dc.optionClauses()) {
      (void)opt;
      ++info.optionClauseCount;
    }
  }
  if (info.setOperationClause) {
    if (auto op = info.setOperationClause->operatorToken()) info.setOpText = op.text();
  }
  CstClauseCounts counts;
  collectCstClauseCounts(stmt, counts, 32, true);
  info.tableSourceCount = counts.tableSource;
  info.onClauseCount = counts.onClause;
  info.usingClauseCount = counts.usingClause;
  info.whenClauseCount = counts.whenClause;
  info.elseClauseCount = counts.elseClause;
  info.windowFrameCount = counts.windowFrame;
  info.groupingSetsCount = counts.groupingSets;
  info.hasStarProjection = cstSelectHasStarProjection(stmt);
  return info;
}

bool lowerCstStatementHeader(Compilation &c, cst::StatementRef stmt, ModelSelect &m,
                             std::size_t loweringDepth) {
  if (!stmt) return false;
  (void)loweringDepth;
  const auto kind = classifyCstStatementKind(stmt);
  if (!kind) return false;
  m.kind = *kind;
  m.origin = stmt.fullRange();
  m.sourceFile = c.source.name();
  if (*kind == StatementKind::Transaction) {
    m.transactionEffect = TransactionEffect::ExplicitControl;
    if (auto tx = stmt.transactionClause()) {
      auto &control = m.transaction.emplace();
      if (auto sp = tx->savepointName()) control.name = std::string(sp.unquotedText());
      if (auto act = tx->actionToken()) {
        const std::string_view word = act.text();
        if (cstAsciiEqUpper(word, "BEGIN") || cstAsciiEqUpper(word, "START"))
          control.action = TransactionAction::Begin;
        else if (cstAsciiEqUpper(word, "COMMIT"))
          control.action = TransactionAction::Commit;
        else if (cstAsciiEqUpper(word, "ROLLBACK"))
          control.action = TransactionAction::Rollback;
        else if (cstAsciiEqUpper(word, "SAVEPOINT"))
          control.action = TransactionAction::Savepoint;
        else if (cstAsciiEqUpper(word, "RELEASE"))
          control.action = TransactionAction::Release;
      }
    }
  }
  if (auto with = stmt.withClause()) {
    if (with->firstWordToken("RECURSIVE")) m.recursiveWith = true;
  }
  return true;
}

std::optional<SourceRange> selectStarProjectionRange(
    const Compilation &c, const SelectStatement &s, cst::StatementRef cstStmt) {
  if (!cstStmt) cstStmt = findCstStatementByRange(c, s.range);
  if (cstStmt) {
    if (auto r = cstStarProjectionRange(cstStmt)) return r;
    if (cstStmt.selectClause() && cstStmt.selectClause()->itemList()) return std::nullopt;
  }
  for (const auto &projection : s.projections) {
    const auto &value = syntaxExpr(c, projection.expression);
    if (value.kind == ExprKind::Star) return value.range;
  }
  return std::nullopt;
}

std::optional<StatementKind> sourceStatementKind(
    const Compilation &c, const SelectStatement &s, cst::StatementRef cstStmt) {
  if (!cstStmt) cstStmt = findCstStatementByRange(c, s.range);
  if (cstStmt) {
    if (auto k = cstSourceStatementKind(cstStmt)) return k;
  }
  if (!s.source) return std::nullopt;
  return syntaxQuery(c, s.source).kind;
}

bool trinoUnnestConditionIsTrue(
    const Compilation &c, ExprId condition, SourceRange *outRange,
    cst::JoinClauseRef cstJoin) {
  if (cstJoin) {
    if (auto ok = cstTrinoUnnestJoinIsOnTrue(cstJoin, outRange)) return *ok;
  }
  const auto &on = syntaxExpr(c, condition);
  if (outRange) *outRange = on.range;
  return on.kind == ExprKind::Boolean && asciiUpper(on.value) == "TRUE";
}

std::optional<SourceRange> directLimitCountRange(
    const Compilation &c, QueryId queryId, cst::StatementRef cstStmt) {
  if (!cstStmt) cstStmt = findCstStatementByRange(c, syntaxQuery(c, queryId).range);
  if (cstStmt) {
    if (auto lim = cstStmt.limitClause()) {
      bool skippedLead = false;
      for (const auto ch : lim->children()) {
        if (cstIsSkippable(ch)) continue;
        if (!skippedLead) {
          skippedLead = true;
          continue;
        }
        if (ch.kind() == cst::SyntaxKind::NumberLiteral ||
            ch.kind() == cst::SyntaxKind::ParameterExpr ||
            ch.kind() == cst::SyntaxKind::LiteralExpression)
          return ch.textRange();
        if (ch.isToken() && ch.greenToken()->tokenKind == TokenKind::Number)
          return ch.textRange();
      }
      if (auto lead = lim->leadToken()) return lead.textRange();
    }
  }
  if (const auto limit = syntaxQuery(c, queryId).limit.count)
    return syntaxExpr(c, limit).range;
  return std::nullopt;
}

void lowerSelectStatementHeader(
    Compilation &c, const SelectStatement &s, ModelSelect &m,
    const CatalogSnapshot *catalog, const NameResolutionContext &names,
    std::size_t loweringDepth,
    const std::function<const ExternalSymbol *(const std::vector<std::string> &)> &findLocal) {
  lowerSelectStatementHeader(c, s, m, catalog, names, loweringDepth, findLocal,
                             cst::StatementRef{});
}

void lowerSelectStatementHeader(
    Compilation &c, const SelectStatement &s, ModelSelect &m,
    const CatalogSnapshot *catalog, const NameResolutionContext &names,
    std::size_t loweringDepth,
    const std::function<const ExternalSymbol *(const std::vector<std::string> &)> &findLocal,
    cst::StatementRef cstStmt) {
    m.kind = s.kind;
    if (const auto *compat = s.ext<SynapseCompatibility>())
      m.setExt<SynapseCompatibility>(*compat);
    if (const auto *pinotOpts = s.ext<PinotQueryOptions>())
      m.setExt<PinotQueryOptions>(*pinotOpts);
    m.clickHouseSettings = s.clickHouseSettings;
    m.clickHouseOutput = s.clickHouseOutput;
    if (s.drillCommand) {
      const auto &command = *s.drillCommand;
      auto workspace = qualified(c, command.workspace);
      for (auto &part : workspace)
        part = canonicalIdentifier(referenceEngineDialect(CoreReferenceEngine::Postgres), std::move(part), false);
      m.drillCommand = BasicDrillCommand<std::vector<std::string>>{
          command.kind, std::move(workspace), command.pattern, command.origin, command.quoting};
    }
    if (s.ydbDeclaration) {
      const auto &declaration = *s.ydbDeclaration;
      m.ydbDeclaration = BasicYdbDeclaration<std::vector<std::string>>{
          declaration.name, lowerTypeSpec(c, declaration.type), declaration.optional,
          declaration.origin, declaration.nameOrigin};
    }
    m.mySqlQueryGroup = s.mySqlQueryGroup;
    m.mariaDbDual = s.mariaDbDual;
    if (m.mariaDbDual) {
      if (const auto starRange = selectStarProjectionRange(c, s, cstStmt))
        c.report(DiagnosticCode::InvalidQueryShape, *starRange, "MariaDB DUAL does not expose table columns");
    }
    m.iotDbRead = s.iotDbRead;
    m.iotDbAlignedWrite = s.iotDbAlignedWrite;
    if (s.iotDbCommand) {
      auto native = std::make_shared<BasicIoTDbTreeCommand<std::string>>();
      native->kind = s.iotDbCommand->kind;
      native->withDatabase = s.iotDbCommand->withDatabase;
      for (const auto &path : s.iotDbCommand->paths)
        native->paths.push_back({qualified(c, path.parts), path.wildcards});
      m.iotDbCommand = std::move(native);
    }
    m.h2Explain = s.h2Explain;
    if (dialectSemanticTraits(c.dialect).isH2) {
      m.h2ActiveMode = c.options.extension;
      m.h2SetMode = s.h2SetMode;
      if (s.h2SetMode) m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.mysqlNdbDisk) {
      const auto &source = *s.mysqlNdbDisk;
      auto command = std::make_shared<BasicMySqlNdbDiskCommand<std::string>>();
      command->object = source.object;
      command->operation = source.operation;
      command->name = identifier(c, source.name);
      if (source.logfileGroup) command->logfileGroup = identifier(c, *source.logfileGroup);
      command->file = source.file;
      command->engine = source.engine;
      command->comment = source.comment;
      command->parameters = source.parameters;
      command->dropFile = source.dropFile;
      command->wait = source.wait;
      command->nameOrigin = source.nameOrigin;
      command->fileOrigin = source.fileOrigin;
      command->logfileGroupOrigin = source.logfileGroupOrigin;
      m.mysqlNdbDisk = std::move(command);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    m.db2Explain = s.db2Explain;
    m.mysqlExplain = s.mysqlExplain;
    m.vitessExplain = s.vitessExplain;
    m.tiDbExplain = s.tiDbExplain;
    m.trinoExplain = s.trinoExplain;
    if (m.trinoExplain) {
      if (const auto error = trinoExplainError(*m.trinoExplain, c.options.extension); !error.empty())
        c.report(DiagnosticCode::InvalidQueryShape, m.trinoExplain->origin, std::string(error));
    }
    m.damengReadOnly = s.damengReadOnly;
    if (s.damengIdentityInsert) {
      const auto &command = *s.damengIdentityInsert;
      const auto table = qualified(c, command.table);
      const auto found = catalog ? catalog->findTable(names, table) : std::nullopt;
      if (found && (found->kind != ObjectKind::Table ||
                    (found->damengGeneratedColumn && found->damengGeneratedColumn->kind != IdentityKind::Identity)))
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "SET IDENTITY_INSERT requires a table with an identity column");
      if (!found && catalog && catalog->tableLookupComplete(names, table))
        c.report(DiagnosticCode::UnknownTable, command.origin, "IDENTITY_INSERT target is not in the catalog");
      const SourceRange tblOrigin = !command.table.empty()
          ? SourceRange{command.table.front().range.begin, command.table.back().range.end} : SourceRange{};
      m.damengIdentityInsert = BasicDamengIdentityInsert<std::vector<std::string>>{
          table, command.enabled, command.replaceNull, command.origin, tblOrigin};
    }
    if (s.damengExplain) {
      const auto &command = *s.damengExplain;
      auto &lowered = m.damengExplain.emplace();
      lowered.structured = command.structured;
      lowered.origin = command.origin;
      if (command.planName) lowered.planName = identifier(c, *command.planName);
      if (s.source && command.structured && sourceStatementKind(c, s, cstStmt) == StatementKind::Merge)
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "Dameng MERGE requires the text EXPLAIN form");
    }
    if (s.oceanBaseExplain) {
      const auto &command = *s.oceanBaseExplain;
      m.oceanBaseExplain = BasicOceanBaseExplain<std::vector<std::string>>{
          command.mode, command.pretty, qualified(c, command.into), command.statementId, command.origin};
    }
    m.cockroachExplain = s.cockroachExplain;
    m.h2TableCall = s.h2TableCall;
    m.postgresExplain = s.postgresExplain;
    if (s.postgresCursor) {
      const auto &syntax = *s.postgresCursor;
      auto cursor = std::make_shared<ModelPgCursor>();
      cursor->action = syntax.action;
      if (syntax.action != PgCursorAction::Close || !syntax.all)
        cursor->name = identifier(c, syntax.name);
      cursor->sensitivity = syntax.sensitivity;
      cursor->scroll = syntax.scroll;
      cursor->direction = syntax.direction;
      cursor->hold = syntax.hold;
      cursor->count = syntax.count;
      cursor->all = syntax.all;
      cursor->binary = syntax.binary;
      m.postgresCursor = std::move(cursor);
    }
    if (const auto &syntax = s.sqlServerCursor) {
      auto target = std::make_shared<ModelSqlServerCursor>();
      target->action = syntax->action;
      target->reference = syntax->reference;
      target->name = identifier(c, syntax->name);
      target->nameOrigin = syntax->name.range;
      target->scope = syntax->scope;
      target->scroll = syntax->scroll;
      target->storage = syntax->storage;
      target->access = syntax->access;
      target->tail = syntax->tail;
      target->insensitive = syntax->insensitive;
      target->isoScroll = syntax->isoScroll;
      target->typeWarning = syntax->typeWarning;
      target->fetch = syntax->fetch;
      target->offset = syntax->offset;
      const auto local = [&](std::string_view spelling) -> std::uint32_t {
        for (const auto &symbol : c.names.localSymbols())
          if (symbol.name.size() == 1 && asciiUpper(symbol.name.front()) == asciiUpper(spelling))
            return symbol.symbol;
        return 0;
      };
      if (target->reference == CursorReferenceKind::Variable) target->localSymbol = local(target->name);
      if (syntax->offsetVariable) {
        target->offsetVariable = identifier(c, *syntax->offsetVariable);
        target->offsetSymbol = local(*target->offsetVariable);
        target->offsetOrigin = syntax->offsetVariable->range;
      }
      for (const auto &destination : syntax->destinations) {
        target->destinations.push_back(identifier(c, destination));
        target->destinationSymbols.push_back(local(target->destinations.back()));
        target->destinationOrigins.push_back(destination.range);
      }
      for (const auto &column : syntax->updateColumns) {
        target->updateColumns.push_back(qualified(c, column));
        target->updateOrigins.push_back({column.front().range.begin, column.back().range.end});
      }
      m.sqlServerCursor = std::move(target);
    }
    m.fixedJoinOrder = s.fixedJoinOrder;
    m.oracleSession = s.oracleSession;
    m.oracleCloseLink = s.oracleCloseLink;
    m.sqlServerSet = s.sqlServerSet;
    if (m.sqlServerSet) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.db2Schema = s.db2Schema;
    m.db2zStorage = s.db2zStorage;
    if (m.db2Schema && isDb2ForI(c.options.extension) &&
        m.db2Schema->kind != Db2SchemaValueKind::Default && m.db2Schema->value == "*LIBL")
      c.report(DiagnosticCode::InvalidQueryShape, m.db2Schema->origin,
               "SET SCHEMA DEFAULT selects the IBM i library list");
    m.postgresSearchPath = s.postgresSearchPath;
    m.informixDatabaseSession = s.informixDatabaseSession;
    if (m.informixDatabaseSession) m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    if (s.olapRefresh) {
      const auto &input = *s.olapRefresh;
      auto refresh = std::make_shared<BasicOlapRefresh<std::vector<std::string>>>();
      refresh->kind = input.kind;
      refresh->target = qualified(c, input.target);
      refresh->invalidCache = input.invalidCache;
      refresh->policyRange = input.policyRange;
      refresh->partitions = input.partitions;
      refresh->origin = input.origin;
      m.olapRefresh = std::move(refresh);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.olapNamespace = s.olapNamespace;
    if (m.olapNamespace) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.useSchema) {
      m.useSchema = identifier(c, *s.useSchema);
      if (dialectSemanticTraits(c.dialect).isH2 || dialectSemanticTraits(c.dialect).isMonetDb || dialectSemanticTraits(c.dialect).isSqlServer ||
          dialectSemanticTraits({c.dialect, c.options.extension}).isNativeMySql)
        m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    if (s.kind == StatementKind::UseSchema && dialectSemanticTraits(c.dialect).isDerby)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.vitessTarget) m.vitessTarget = lowerVitessTarget(c, *s.vitessTarget);
    if (s.vitessVSchema) {
      m.vitessVSchema = lowerVitessVSchema(c, *s.vitessVSchema);
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    }
    m.postgresRuntimeSetting = s.postgresRuntimeSetting;
    if (m.postgresRuntimeSetting && m.postgresRuntimeSetting->system)
      m.transactionEffect = TransactionEffect::ForbiddenInTransaction;
    if (s.postgresNotification) {
      const auto &syntax = *s.postgresNotification;
      auto notification = std::make_shared<BasicPgNotification<std::string>>();
      if (syntax.channel) notification->channel = identifier(c, *syntax.channel);
      notification->payload = syntax.payload;
      notification->payloadOrigin = syntax.payloadOrigin;
      m.postgresNotification = std::move(notification);
    }
    if (s.postgresRole) {
      m.postgresRole = std::make_shared<const ModelPgRole>(lowerPostgresRole(c, *s.postgresRole));
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleStorage) {
      const auto &source = *s.oracleStorage;
      auto storage = std::make_shared<ModelOracleStorage>();
      static_cast<OracleStorageOptions &>(*storage) = source;
      if (source.name) { storage->name = identifier(c, *source.name); storage->nameOrigin = source.name->range; }
      if (source.rename) storage->rename = identifier(c, *source.rename);
      if (source.group) storage->group = identifier(c, *source.group);
      m.oracleStorage = std::move(storage);
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    }
    if (s.postgresEventTrigger) {
      const auto &source = *s.postgresEventTrigger;
      auto trigger = std::make_shared<ModelPgEventTrigger>();
      static_cast<PgEventTriggerOptions &>(*trigger) = source;
      trigger->name = identifier(c, source.name);
      trigger->function = qualified(c, source.function);
      if (source.rename) trigger->rename = identifier(c, *source.rename);
      if (source.owner) {
        const auto &role = *source.owner;
        trigger->owner = BasicPgRoleReference<std::string>{role.kind, {}, role.origin};
        if (role.name) trigger->owner->name = identifier(c, *role.name);
      }
      if (!trigger->function.empty() && catalog) {
        const auto routines = catalog->findRoutines(names, trigger->function, false);
        if (!routines.empty() && std::none_of(routines.begin(), routines.end(), [](const auto &routine) {
              return routine.maxArguments == 0 &&
                  (routine.kind == RoutineKind::EventTriggerFunction || routine.kind == RoutineKind::Unknown);
            }))
          c.report(DiagnosticCode::InvalidQueryShape, trigger->functionOrigin,
                   "event trigger callback must take no arguments and return event_trigger");
        if (routines.empty() && catalog->routineLookupComplete(names, trigger->function, false))
          c.report(DiagnosticCode::UnknownRoutine, trigger->functionOrigin,
                   "event trigger callback not found in the supplied catalog");
      }
      m.postgresEventTrigger = std::move(trigger);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.postgresForeignData) {
      const auto &source = *s.postgresForeignData;
      auto data = std::make_shared<ModelPgForeignData>();
      static_cast<PgForeignDataOptions &>(*data) = source;
      const auto name = [&](const auto &value) -> std::optional<std::string> {
        return value ? std::optional<std::string>{identifier(c, *value)} : std::nullopt;
      };
      const auto role = [&](const auto &value) -> std::optional<BasicPgRoleReference<std::string>> {
        return value ? std::optional{BasicPgRoleReference<std::string>{value->kind, name(value->name), value->origin}}
                     : std::nullopt;
      };
      const auto callback = [&](const auto &value) -> std::optional<std::vector<std::string>> {
        return value ? std::optional{qualified(c, *value)} : std::nullopt;
      };
      data->name = name(source.name);
      data->server = name(source.server);
      data->wrapper = name(source.wrapper);
      data->namespaceTarget = name(source.namespaceTarget);
      data->rename = name(source.rename);
      data->principal = role(source.principal);
      data->owner = role(source.owner);
      data->handler = callback(source.handler);
      data->validator = callback(source.validator);
      data->connection = callback(source.connection);
      for (const auto &table : source.tables) data->tables.push_back(identifier(c, table));
      m.postgresForeignData = std::move(data);
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleDatabaseLink) {
      const auto &syntax = *s.oracleDatabaseLink;
      auto link = std::make_shared<ModelOracleDatabaseLink>();
      static_cast<OracleDatabaseLinkOptions &>(*link) = syntax;
      const auto lower = [&](const auto &identity) -> std::optional<ModelOracleDatabaseLink::Identity> {
        if (!identity) return {};
        return ModelOracleDatabaseLink::Identity{
            identity->password ? identifier(c, identity->user) : std::string{},
            identity->password, qualified(c, identity->credential), identity->origin};
      };
      link->connection = lower(syntax.connection);
      link->authentication = lower(syntax.authentication);
      if (syntax.edbOwner) {
        const auto &owner = *syntax.edbOwner;
        link->edbOwner = ModelOracleDatabaseLink::Owner{owner.kind,
            owner.name ? std::optional{identifier(c, *owner.name)} : std::nullopt, owner.origin};
      }
      m.oracleDatabaseLink = std::move(link);
      m.transactionEffect = c.options.extension == SqlExtension::EdbAdvancedServer
          ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    if (s.oracleSynonym) {
      const auto &syntax = *s.oracleSynonym;
      auto synonym = std::make_shared<ModelOracleSynonym>();
      synonym->action = syntax.action;
      synonym->name = qualified(c, syntax.name);
      synonym->target = qualified(c, syntax.target);
      synonym->databaseLink = qualified(c, syntax.databaseLink);
      const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
      if (!edb) for (auto &part : synonym->databaseLink) part = asciiUpper(part);
      synonym->newOwner = qualified(c, syntax.newOwner);
      synonym->nameOrigin = syntax.nameOrigin;
      synonym->targetOrigin = syntax.targetOrigin;
      synonym->sharing = syntax.sharing;
      synonym->editionable = syntax.editionable;
      synonym->publicSynonym = syntax.publicSynonym;
      synonym->replace = syntax.replace;
      synonym->guarded = syntax.guarded;
      synonym->force = syntax.force;
      if (!edb && synonym->action == OracleSynonymAction::Create && !synonym->publicSynonym &&
          synonym->databaseLink.empty() && !synonym->name.empty() && !synonym->target.empty()) {
        const auto owner = [&](const auto &parts) -> const std::string & {
          return parts.size() == 2 ? parts.front() : names.schema;
        };
        if (synonym->name.back() == synonym->target.back() && owner(synonym->name) == owner(synonym->target))
          c.report(DiagnosticCode::InvalidQueryShape, synonym->targetOrigin,
                   "an Oracle private synonym cannot name itself as its target");
      }
      m.oracleSynonym = std::move(synonym);
      m.transactionEffect = edb ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    }
    m.postgresWalWait = s.postgresWalWait;
    m.mysqlSignal = s.mysqlSignal;
    if (m.mysqlSignal) m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.mysqlSetTargets = s.mysqlSetTargets;
    m.mysqlLoadData = s.mysqlLoadData;
    if (m.mysqlLoadData) m.transactionEffect = TransactionEffect::Dynamic;
    m.mysqlFileOutput = s.mysqlFileOutput;
    if (m.mysqlFileOutput || s.mysqlSelectInto)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    if (s.mysqlSelectInto) {
      auto into = std::make_shared<MySqlSelectInto>(*s.mysqlSelectInto);
      for (auto &target : into->targets) {
        checkStop(c);
        if (target.userVariable) continue;
        const auto *symbol = findLocal(canonicalLocalName({target.name}, {c.dialect, c.options.extension}));
        if (!symbol || !symbol->symbol)
          c.report(DiagnosticCode::UnknownColumn, target.origin,
                   "undeclared procedural variable: " + target.name);
        else if (!symbol->writable || symbol->record)
          c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                   "SELECT INTO requires a writable scalar variable: " + target.name);
        else target.localSymbol = symbol->symbol;
      }
      m.mysqlSelectInto = std::move(into);
    }
    if (m.mysqlSetTargets) {
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
      for (const auto &target : *m.mysqlSetTargets)
        if (target.kind != MySqlSetTargetKind::UserVariable && target.name.size() == 1 &&
            asciiUpper(target.name.front()) == "AUTOCOMMIT" &&
            (target.scope == MySqlSetScope::Implicit || target.scope == MySqlSetScope::Session))
          m.transactionEffect = TransactionEffect::Dynamic;
    }
    m.db2SetPath = s.db2SetPath;
    m.db2SetIsolation = s.db2SetIsolation;
    m.db2SetLockTimeout = s.db2SetLockTimeout;
    if (m.db2Schema || m.db2SetPath || m.db2SetIsolation || m.db2SetLockTimeout)
      m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    m.firebirdSession = s.firebirdSession;
    if (m.firebirdSession)
      m.transactionEffect = std::holds_alternative<FirebirdSessionReset>(m.firebirdSession->action)
          ? TransactionEffect::Dynamic : TransactionEffect::NonTransactionalWithoutCommit;
    if (s.sqlServerTriggerMode) {
      const auto &syntax = *s.sqlServerTriggerMode;
      auto &mode = m.sqlServerTriggerMode.emplace();
      mode.enabled = syntax.enabled;
      mode.scope = syntax.scope;
      mode.relation = qualified(c, syntax.relation);
      if (catalog && !mode.relation.empty() && catalog->current() &&
          catalog->tableLookupComplete(names, mode.relation) && !catalog->findTable(names, mode.relation))
        c.report(DiagnosticCode::UnknownTable, {syntax.relation.front().range.begin, syntax.relation.back().range.end},
                 "SQL Server trigger target was not found in the supplied catalog");
      for (const auto &name : syntax.names) mode.names.push_back(qualified(c, name));
      m.transactionEffect = TransactionEffect::TransactionalDdl;
    }
    if (s.oracleRoutineAlter) {
      const auto &syntax = *s.oracleRoutineAlter;
      auto &alter = m.oracleRoutineAlter.emplace();
      alter.object = syntax.object;
      alter.name = qualified(c, syntax.name);
      alter.nameOrigin = syntax.nameOrigin;
      alter.ifExists = syntax.ifExists;
      alter.compile = syntax.compile;
      alter.debug = syntax.debug;
      alter.reuseSettings = syntax.reuseSettings;
      alter.part = syntax.part;
      alter.editionable = syntax.editionable;
      alter.triggerEnabled = syntax.triggerEnabled;
      alter.settings = syntax.settings;
      m.transactionEffect = TransactionEffect::ImplicitCommit;
      if (!alter.ifExists && (alter.object == OracleRoutineObject::Function || alter.object == OracleRoutineObject::Procedure) &&
          catalog && catalog->current()) {
        const bool procedure = alter.object == OracleRoutineObject::Procedure;
        if (catalog->routineLookupComplete(names, alter.name, procedure) &&
            catalog->findRoutines(names, alter.name, procedure).empty())
          c.report(DiagnosticCode::UnknownRoutine, alter.nameOrigin, "standalone Oracle routine does not exist");
      }
    }
    if (s.transaction) {
      const auto &syntax = *s.transaction;
      auto &control = m.transaction.emplace();
      control.action = syntax.action;
      control.mode = syntax.mode;
      control.isolation = syntax.isolation;
      control.access = syntax.access;
      control.chain = syntax.chain;
      control.release = syntax.release;
      control.deferrable = syntax.deferrable;
      control.consistentSnapshot = syntax.consistentSnapshot;
      control.snapshotAtBegin = syntax.snapshotAtBegin;
      control.constraintsDeferred = syntax.constraintsDeferred;
      for (const auto &name : syntax.constraintNames) control.constraintNames.push_back(qualified(c, name));
      control.tiDbSnapshot = syntax.tiDbSnapshot;
      control.tiDbExplicitSession = syntax.tiDbExplicitSession;
      control.cockroachPriority = syntax.cockroachPriority;
      control.cockroachTimestamp = syntax.cockroachTimestamp;
      control.cockroachSnapshotOrigin = syntax.cockroachSnapshotOrigin;
      if (syntax.oracleRollbackSegment) control.oracleRollbackSegment = identifier(c, *syntax.oracleRollbackSegment);
      control.oracleTransactionName = syntax.oracleTransactionName;
      control.oracleNationalName = syntax.oracleNationalName;
      control.oracleOptionsRange = syntax.oracleOptionsRange;
      control.oracleTransactionNameRange = syntax.oracleTransactionNameRange;
      if (syntax.name) control.name = identifier(c, *syntax.name);
      if (dialectSemanticTraits(c.dialect).isMonetDb && control.access == TransactionAccess::ReadOnly)
        c.report(DiagnosticCode::InvalidQueryShape, s.range, "MonetDB does not support read-only transactions");
      m.transactionEffect = TransactionEffect::ExplicitControl;
    }
    m.role = s.role;
    if (m.role && m.role->scope == RoleScope::AccountDefault)
      m.transactionEffect = TransactionEffect::ImplicitCommit;
    m.recursiveWith = s.recursiveWith;
    m.tableQuery = s.tableQuery;
    m.valuesQuery = s.valuesQuery;
    m.db2Read = s.db2Read;
    if (s.derbyCursor) {
      const auto &written = *s.derbyCursor;
      auto &cursor = m.derbyCursor.emplace();
      cursor.mode = written.mode;
      cursor.isolation = written.isolation;
      cursor.origin = written.origin;
      for (const auto &column : written.columns) cursor.columns.push_back(identifier(c, column));
    }
    m.sapAseIsolation = s.sapAseIsolation;
    if (m.sapAseIsolation && (loweringDepth != 1 || s.sqlServerOutput))
      c.report(DiagnosticCode::InvalidQueryShape, m.sapAseIsolation->origin,
               "SAP ASE AT ISOLATION requires an outer SELECT without FOR BROWSE");
    m.db2WriteIsolation = s.db2WriteIsolation;
    for (const auto &lock : s.rowLocks) {
      ModelRowLock out{lock.strength, lock.wait, {}, lock.legacyShare, lock.origin,
                       lock.waitSeconds, lock.explicitWait, lock.checkAtCommit};
      for (const auto &target : lock.targets)
        out.targets.push_back(qualified(c, target));
      const auto *interval = lock.explicitWait ? &lock.explicitWait->interval :
          lock.waitSeconds ? &*lock.waitSeconds : nullptr;
      if (dialectSemanticTraits(c.dialect).isOracle && interval &&
          (interval->size() > 10 || (interval->size() == 10 && *interval > "4294967295")))
        c.report(DiagnosticCode::InvalidQueryShape, lock.origin, "Oracle WAIT interval exceeds the unsigned 32-bit range");
      m.rowLocks.push_back(std::move(out));
    }
    if (!m.rowLocks.empty() &&
        ((s.valuesQuery && !dialectSemanticTraits(c.dialect).isMySql) ||
         (s.setOperation && !dialectSemanticTraits(c.dialect).isMySqlFamily && !dialectSemanticTraits(c.dialect).isH2)))
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "row locking cannot be applied to a set operation or VALUES");
    if (!m.rowLocks.empty() && dialectSemanticTraits(c.dialect).isOracle &&
        c.options.extension != SqlExtension::Dameng && s.limit.syntax != LimitSyntax::None)
      c.report(DiagnosticCode::InvalidQueryShape, m.rowLocks.front().origin,
               "Oracle FOR UPDATE cannot be combined with OFFSET or FETCH in the 19c baseline");
    m.sqlServerValueConstructor = s.sqlServerValueConstructor;
    m.sqlServerQueryHints = s.sqlServerQueryHints;
    m.routine = qualified(c, s.routine);
    m.damengCall = s.damengCall;
    m.oracleRoutineLink = s.oracleRoutineLink;
    m.sourceFile = c.source.name();
    m.origin = s.range;
    m.insertSource = s.insertSource;
    m.identityOverride = s.identityOverride;
    if (s.firebirdUpsert)
      m.firebirdUpsert = BasicFirebirdUpsert<std::string>{
          qualified(c, s.firebirdUpsert->matching), s.firebirdUpsert->origin, s.firebirdUpsert->matchingOrigin};
    m.firebirdReturning = s.firebirdReturning;
    m.modifiers = s.modifiers;
    for (const auto &col : s.columns)
      m.columns.push_back(identifier(c, col));
    m.h2Replace = s.h2Replace;
    if (s.h2MergeKeys) {
      auto &keys = m.h2MergeKeys.emplace();
      for (const auto &key : *s.h2MergeKeys) keys.push_back(identifier(c, key));
    }
    for (const auto &target : s.deleteTargets)
      m.deleteTargets.push_back(qualified(c, target));
}

} // namespace quesail::sql::compiler::model_detail
