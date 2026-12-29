// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/flow_type_analysis.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/function_signatures.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::compiler {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool isStrictComparisonOp(std::string_view op) noexcept {
  return op == "=" || op == "<>" || op == "!=" || op == "<" ||
         op == "<=" || op == ">" || op == ">=" || op == "LIKE" || op == "ILIKE";
}

bool isPlaceholderExpr(const ModelExpression &ex) noexcept {
  return ex.kind == ExprKind::Parameter || ex.kind == ExprKind::Null;
}

bool shouldEmitExpected(const ModelExpression &ex, bool includeNonPlaceholders) noexcept {
  return includeNonPlaceholders || isPlaceholderExpr(ex);
}

bool isKnownType(const SqlType &t) noexcept {
  return t.family != TypeFamily::Unknown && t.family != TypeFamily::Null;
}

bool isComparisonOperator(std::string_view op) noexcept {
  return op == "=" || op == "<>" || op == "!=" || op == "<" ||
         op == "<=" || op == ">" || op == ">=";
}

bool asciiEqualIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

SqlType columnDefinitionType(const ColumnDefinition &col) {
  if (col.sqlType && isKnownType(*col.sqlType)) {
    SqlType t = *col.sqlType;
    if (col.nonNullKnown && t.nullability == Nullability::Unknown) {
      t.nullability = Nullability::NotNull;
    }
    return t;
  }
  if (col.type != ValueType::Unknown) {
    return categoryType(col.type, col.nonNullKnown ? Nullability::NotNull : Nullability::Unknown);
  }
  return SqlType{};
}

const TableDefinition *resolveTargetTableDef(const ModelStatement &stmt) noexcept {
  if (stmt.targetTable && *stmt.targetTable < stmt.tables.size() &&
      stmt.tables[*stmt.targetTable].definition) {
    return stmt.tables[*stmt.targetTable].definition.get();
  }
  if (stmt.target && stmt.target->definition) {
    return stmt.target->definition.get();
  }
  return nullptr;
}

const ColumnDefinition *findTargetColumn(const TableDefinition &table,
                                         std::string_view name) noexcept {
  for (const auto &col : table.columns) {
    if (col.name == name) return &col;
  }
  for (const auto &col : table.columns) {
    if (asciiEqualIgnoreCase(col.name, name)) return &col;
  }
  return nullptr;
}

SqlType resolveBoundExprType(const ModelProgram &program,
                             const ModelStatement &stmt,
                             const ModelExpression &ex) {
  const SqlType direct = program.types.get(ex.sqlType);
  if (isKnownType(direct)) return direct;
  if (ex.binding && ex.binding->table < stmt.tables.size()) {
    const auto &def = stmt.tables[ex.binding->table].definition;
    if (def && ex.binding->column < def->columns.size()) {
      return columnDefinitionType(def->columns[ex.binding->column]);
    }
  }
  return SqlType{};
}

void collectSetOperationLeaves(const ModelProgram &program,
                               QueryId qid,
                               std::vector<std::size_t> &leaves,
                               std::vector<bool> &visited,
                               std::size_t depth) {
  if (depth > 64 || qid == 0 || qid > program.queries.size()) return;
  const std::size_t idx = qid - 1;
  if (visited[idx]) return;
  visited[idx] = true;
  const auto &q = program.queries[idx];
  if (q.setOperation) {
    collectSetOperationLeaves(program, q.setOperation->left, leaves, visited, depth + 1);
    collectSetOperationLeaves(program, q.setOperation->right, leaves, visited, depth + 1);
    return;
  }
  leaves.push_back(idx);
}

void emitRowExpectedTypes(const ModelStatement &stmt,
                          const TableDefinition &target,
                          const std::vector<std::string> &colNames,
                          const std::vector<ExprId> &values,
                          bool includeNonPlaceholders,
                          std::vector<ExpectedExprType> &out) {
  std::vector<std::size_t> implicitOrdinals;
  if (colNames.empty()) {
    implicitOrdinals.reserve(target.columns.size());
    for (std::size_t i = 0; i < target.columns.size(); ++i) {
      if (!target.columns[i].hidden) implicitOrdinals.push_back(i);
    }
  }
  for (std::size_t i = 0; i < values.size(); ++i) {
    const ExprId valId = values[i];
    if (valId == 0 || valId >= stmt.expressions.size()) continue;
    if (!shouldEmitExpected(stmt.expressions[valId], includeNonPlaceholders)) continue;
    const ColumnDefinition *col = nullptr;
    if (colNames.empty()) {
      if (i < implicitOrdinals.size()) col = &target.columns[implicitOrdinals[i]];
    } else if (i < colNames.size()) {
      col = findTargetColumn(target, colNames[i]);
    }
    if (!col) continue;
    const SqlType expected = columnDefinitionType(*col);
    if (isKnownType(expected)) {
      out.push_back(ExpectedExprType{
          valId, expected, "INSERT target column " + col->name, stmt.id});
    }
  }
}

void emitAssignmentExpectedTypes(const ModelProgram &program,
                                 const ModelStatement &stmt,
                                 const std::vector<Assignment> &assignments,
                                 bool includeNonPlaceholders,
                                 std::vector<ExpectedExprType> &out) {
  auto emitPair = [&](ExprId lhsId, ExprId rhsId) {
    if (lhsId == 0 || rhsId == 0 ||
        lhsId >= stmt.expressions.size() || rhsId >= stmt.expressions.size()) {
      return;
    }
    const auto &rhs = stmt.expressions[rhsId];
    if (!shouldEmitExpected(rhs, includeNonPlaceholders)) return;
    const auto &lhs = stmt.expressions[lhsId];
    const SqlType expected = resolveBoundExprType(program, stmt, lhs);
    if (!isKnownType(expected)) return;
    std::string colLabel = lhs.name.empty() ? lhs.value : lhs.name.back();
    out.push_back(ExpectedExprType{
        rhsId, expected,
        colLabel.empty() ? "UPDATE assignment matches target column type"
                         : ("UPDATE target column " + colLabel),
        stmt.id});
  };

  for (const auto &assignment : assignments) {
    if (assignment.value == 0 || assignment.value >= stmt.expressions.size()) continue;
    if (assignment.targets.size() == 1) {
      emitPair(assignment.targets.front(), assignment.value);
    } else if (assignment.targets.size() > 1) {
      const auto &tuple = stmt.expressions[assignment.value];
      if (tuple.kind == ExprKind::Row && tuple.operands.size() == assignment.targets.size()) {
        for (std::size_t i = 0; i < tuple.operands.size(); ++i) {
          emitPair(assignment.targets[i], tuple.operands[i]);
        }
      }
    }
  }
}

void recordNonNull(FlowNullabilityResult &res, const ModelExpression &ex) {
  if (ex.kind == ExprKind::Name && ex.binding) {
    const NarrowedColumnKey key{ex.binding->table, ex.binding->column};
    if (!res.isProvenNonNull(key.table, key.column)) {
      res.provenNonNullColumns.push_back(key);
    }
  }
}

void collectProvenNonNullConjuncts(const ModelStatement &stmt,
                                   ExprId eid,
                                   FlowNullabilityResult &res) {
  if (eid == 0 || eid >= stmt.expressions.size()) return;
  const auto &ex = stmt.expressions[eid];

  if (ex.kind == ExprKind::Binary && upperAscii(ex.value) == "AND" && ex.operands.size() == 2) {
    collectProvenNonNullConjuncts(stmt, ex.operands[0], res);
    collectProvenNonNullConjuncts(stmt, ex.operands[1], res);
    return;
  }
  if (ex.kind == ExprKind::IsNull && ex.operands.size() == 1) {
    const std::string up = upperAscii(ex.value);
    if (up.find("NOT") != std::string::npos) {
      recordNonNull(res, stmt.expressions[ex.operands[0]]);
    }
    return;
  }
  if (ex.kind == ExprKind::Unary && upperAscii(ex.value) == "NOT" && ex.operands.size() == 1) {
    const auto &inner = stmt.expressions[ex.operands[0]];
    if (inner.kind == ExprKind::IsNull && inner.operands.size() == 1 &&
        upperAscii(inner.value).find("NOT") == std::string::npos) {
      recordNonNull(res, stmt.expressions[inner.operands[0]]);
    }
    return;
  }
  if (ex.kind == ExprKind::Binary && isStrictComparisonOp(upperAscii(ex.value)) &&
      ex.operands.size() == 2) {
    recordNonNull(res, stmt.expressions[ex.operands[0]]);
    recordNonNull(res, stmt.expressions[ex.operands[1]]);
    return;
  }
  if ((ex.kind == ExprKind::In || ex.kind == ExprKind::Between) && !ex.operands.empty()) {
    recordNonNull(res, stmt.expressions[ex.operands[0]]);
    return;
  }
}

bool isNonNullLiteral(const ModelExpression &ex) noexcept {
  return ex.kind == ExprKind::Number || ex.kind == ExprKind::String ||
         ex.kind == ExprKind::Boolean;
}

SqlType paramLabelToType(std::string_view label) {
  SqlType t;
  const std::string up = upperAscii(label);
  if (up.find("INT") != std::string::npos) {
    t.family = TypeFamily::Integer;
    t.unsignedInteger = false;
    t.bits = 32;
  } else if (up.find("NUM") != std::string::npos || up.find("DEC") != std::string::npos) {
    t.family = TypeFamily::Decimal;
  } else if (up.find("BOOL") != std::string::npos) {
    t.family = TypeFamily::Boolean;
  } else if (up.find("STR") != std::string::npos || up.find("CHAR") != std::string::npos ||
             up.find("TEXT") != std::string::npos) {
    t.family = TypeFamily::VarCharacter;
  } else if (up.find("TIMESTAMP") != std::string::npos) {
    t.family = TypeFamily::Timestamp;
  } else if (up.find("DATE") != std::string::npos) {
    t.family = TypeFamily::Date;
  }
  return t;
}

} // namespace

FlowNullabilityResult analyzeFlowNullability(const ModelProgram &program,
                                             std::size_t queryIndex) {
  FlowNullabilityResult res;
  if (queryIndex >= program.queries.size()) return res;
  const auto &stmt = program.queries[queryIndex];

  if (stmt.where != 0) {
    collectProvenNonNullConjuncts(stmt, stmt.where, res);
  }
  for (const auto &rel : stmt.relations) {
    if (rel.join == JoinKind::Inner && rel.condition != 0) {
      collectProvenNonNullConjuncts(stmt, rel.condition, res);
    }
  }

  res.narrowedProjectionNullability.reserve(stmt.projections.size());
  for (const auto &proj : stmt.projections) {
    Nullability nul = Nullability::Unknown;
    if (proj.expression != 0 && proj.expression < stmt.expressions.size()) {
      const auto &ex = stmt.expressions[proj.expression];
      nul = program.types.get(ex.sqlType).nullability;
      if (ex.kind == ExprKind::Name && ex.binding &&
          res.isProvenNonNull(ex.binding->table, ex.binding->column)) {
        nul = Nullability::NotNull;
      } else if (ex.kind == ExprKind::Call && !ex.name.empty() &&
                 upperAscii(ex.name.back()) == "COALESCE") {
        for (ExprId op : ex.operands) {
          if (op == 0 || op >= stmt.expressions.size()) continue;
          const auto &arg = stmt.expressions[op];
          if (isNonNullLiteral(arg) ||
              program.types.get(arg.sqlType).nullability == Nullability::NotNull ||
              (arg.kind == ExprKind::Name && arg.binding &&
               res.isProvenNonNull(arg.binding->table, arg.binding->column))) {
            nul = Nullability::NotNull;
            break;
          }
        }
      }
    }
    res.narrowedProjectionNullability.push_back(nul);
  }
  return res;
}

std::vector<ExpectedExprType> inferBidirectionalExpectedTypes(
    const ModelProgram &program,
    std::size_t queryIndex,
    bool includeNonPlaceholders) {
  std::vector<ExpectedExprType> out;
  if (queryIndex >= program.queries.size()) return out;
  const auto &stmt = program.queries[queryIndex];
  const DialectFamily family = dialectFamily(program.sourceProfile(stmt));

  // 1. INSERT INTO ... VALUES / MERGE INSERT target column types -> value expressions.
  if (const TableDefinition *target = resolveTargetTableDef(stmt)) {
    if (stmt.insertSource == InsertSource::Values || !stmt.rows.empty()) {
      for (const auto &row : stmt.rows) {
        emitRowExpectedTypes(stmt, *target, stmt.columns, row, includeNonPlaceholders, out);
      }
    }
    for (const auto &clause : stmt.mergeClauses) {
      if (clause.action == MergeAction::Insert) {
        emitRowExpectedTypes(stmt, *target, clause.columns, clause.values, includeNonPlaceholders, out);
      }
    }
  }

  // 2. UPDATE / ON CONFLICT / MERGE SET col = expr -> RHS expected type.
  emitAssignmentExpectedTypes(program, stmt, stmt.assignments, includeNonPlaceholders, out);
  for (const auto &conflict : stmt.conflicts) {
    emitAssignmentExpectedTypes(program, stmt, conflict.assignments, includeNonPlaceholders, out);
  }
  for (const auto &clause : stmt.mergeClauses) {
    emitAssignmentExpectedTypes(program, stmt, clause.assignments, includeNonPlaceholders, out);
  }

  // 3. UNION / INTERSECT / EXCEPT first-branch projection types -> sibling branches.
  if (stmt.setOperation) {
    std::vector<std::size_t> leaves;
    std::vector<bool> visited(program.queries.size(), false);
    collectSetOperationLeaves(program, stmt.id != 0 ? stmt.id : static_cast<QueryId>(queryIndex + 1),
                              leaves, visited, 0);
    if (leaves.size() >= 2) {
      const auto &firstBranch = program.queries[leaves[0]];
      for (std::size_t b = 1; b < leaves.size(); ++b) {
        const auto &sibling = program.queries[leaves[b]];
        const std::size_t cols = std::min(firstBranch.projections.size(), sibling.projections.size());
        for (std::size_t c = 0; c < cols; ++c) {
          const ExprId srcId = firstBranch.projections[c].expression;
          const ExprId dstId = sibling.projections[c].expression;
          if (srcId == 0 || srcId >= firstBranch.expressions.size() ||
              dstId == 0 || dstId >= sibling.expressions.size()) {
            continue;
          }
          const SqlType firstType = resolveBoundExprType(program, firstBranch, firstBranch.expressions[srcId]);
          if (!isKnownType(firstType)) continue;
          if (shouldEmitExpected(sibling.expressions[dstId], includeNonPlaceholders)) {
            out.push_back(ExpectedExprType{
                dstId, firstType, "set operation branch matches first branch projection", sibling.id});
          }
        }
      }
    }
  } else {
    // When invoked directly on a non-first branch of a set operation, propagate from branch 0.
    for (std::size_t qi = 0; qi < program.queries.size(); ++qi) {
      const auto &cand = program.queries[qi];
      if (!cand.setOperation) continue;
      std::vector<std::size_t> leaves;
      std::vector<bool> visited(program.queries.size(), false);
      collectSetOperationLeaves(program, cand.id != 0 ? cand.id : static_cast<QueryId>(qi + 1),
                                leaves, visited, 0);
      if (leaves.size() < 2 || leaves[0] == queryIndex) continue;
      bool isSibling = false;
      for (std::size_t b = 1; b < leaves.size(); ++b) {
        if (leaves[b] == queryIndex) {
          isSibling = true;
          break;
        }
      }
      if (!isSibling) continue;
      const auto &firstBranch = program.queries[leaves[0]];
      const std::size_t cols = std::min(firstBranch.projections.size(), stmt.projections.size());
      for (std::size_t c = 0; c < cols; ++c) {
        const ExprId srcId = firstBranch.projections[c].expression;
        const ExprId dstId = stmt.projections[c].expression;
        if (srcId == 0 || srcId >= firstBranch.expressions.size() ||
            dstId == 0 || dstId >= stmt.expressions.size()) {
          continue;
        }
        const SqlType firstType = resolveBoundExprType(program, firstBranch, firstBranch.expressions[srcId]);
        if (!isKnownType(firstType)) continue;
        if (shouldEmitExpected(stmt.expressions[dstId], includeNonPlaceholders)) {
          out.push_back(ExpectedExprType{
              dstId, firstType, "set operation branch matches first branch projection", stmt.id});
        }
      }
      break;
    }
  }

  // 4. Expression-level bidirectional rules (comparisons, CASE, COALESCE/IFNULL/NVL, calls).
  for (std::size_t id = 1; id < stmt.expressions.size(); ++id) {
    const auto &ex = stmt.expressions[id];
    if (ex.kind == ExprKind::Binary && ex.operands.size() == 2) {
      const std::string upOp = upperAscii(ex.value);
      if (!isComparisonOperator(upOp) && upOp != "LIKE" && upOp != "ILIKE") continue;
      const ExprId lid = ex.operands[0];
      const ExprId rid = ex.operands[1];
      if (lid == 0 || rid == 0 || lid >= stmt.expressions.size() || rid >= stmt.expressions.size()) {
        continue;
      }
      const auto &lhs = stmt.expressions[lid];
      const auto &rhs = stmt.expressions[rid];
      const SqlType lt = resolveBoundExprType(program, stmt, lhs);
      const SqlType rt = resolveBoundExprType(program, stmt, rhs);
      if (isKnownType(lt) && shouldEmitExpected(rhs, includeNonPlaceholders)) {
        out.push_back(ExpectedExprType{rid, lt, "comparison operand matches lhs type", stmt.id});
      }
      if (isKnownType(rt) && shouldEmitExpected(lhs, includeNonPlaceholders)) {
        out.push_back(ExpectedExprType{lid, rt, "comparison operand matches rhs type", stmt.id});
      }
    } else if (ex.kind == ExprKind::Case && ex.operands.size() >= 2) {
      const bool simpleCase = (ex.value == "simple");
      const std::size_t firstPair = simpleCase ? 1 : 0;
      SqlType subjectType;
      if (simpleCase) {
        const ExprId subjId = ex.operands[0];
        if (subjId != 0 && subjId < stmt.expressions.size()) {
          subjectType = resolveBoundExprType(program, stmt, stmt.expressions[subjId]);
        }
      }
      SqlType boolT;
      boolT.family = TypeFamily::Boolean;
      SqlType armType;
      for (std::size_t i = firstPair; i + 1 < ex.operands.size(); i += 2) {
        const ExprId condId = ex.operands[i];
        const ExprId valId = ex.operands[i + 1];
        if (condId != 0 && condId < stmt.expressions.size() &&
            shouldEmitExpected(stmt.expressions[condId], includeNonPlaceholders)) {
          if (simpleCase && isKnownType(subjectType)) {
            out.push_back(ExpectedExprType{
                condId, subjectType, "simple CASE WHEN operand matches subject type", stmt.id});
          } else if (!simpleCase) {
            out.push_back(ExpectedExprType{
                condId, boolT, "CASE WHEN condition expects BOOLEAN", stmt.id});
          }
        }
        if (valId != 0 && valId < stmt.expressions.size() && !isKnownType(armType)) {
          const SqlType t = resolveBoundExprType(program, stmt, stmt.expressions[valId]);
          if (isKnownType(t)) armType = t;
        }
      }
      const bool hasElse = simpleCase ? (ex.operands.size() % 2 == 0)
                                      : (ex.operands.size() % 2 == 1);
      if (!isKnownType(armType) && hasElse) {
        const ExprId elseId = ex.operands.back();
        if (elseId != 0 && elseId < stmt.expressions.size()) {
          const SqlType t = resolveBoundExprType(program, stmt, stmt.expressions[elseId]);
          if (isKnownType(t)) armType = t;
        }
      }
      if (isKnownType(armType)) {
        for (std::size_t i = firstPair + 1; i < ex.operands.size(); i += 2) {
          const ExprId valId = ex.operands[i];
          if (valId != 0 && valId < stmt.expressions.size() &&
              shouldEmitExpected(stmt.expressions[valId], includeNonPlaceholders)) {
            out.push_back(ExpectedExprType{
                valId, armType, "CASE THEN branch matches sibling arm type", stmt.id});
          }
        }
        if (hasElse) {
          const ExprId elseId = ex.operands.back();
          if (elseId != 0 && elseId < stmt.expressions.size() &&
              shouldEmitExpected(stmt.expressions[elseId], includeNonPlaceholders)) {
            out.push_back(ExpectedExprType{
                elseId, armType, "CASE ELSE branch matches THEN arm type", stmt.id});
          }
        }
      }
    } else if (ex.kind == ExprKind::Call && !ex.name.empty()) {
      const std::string upName = upperAscii(ex.name.back());
      if (upName == "COALESCE" || upName == "IFNULL" || upName == "NVL") {
        SqlType siblingType;
        ExprId sourceId = 0;
        for (ExprId argId : ex.operands) {
          if (argId == 0 || argId >= stmt.expressions.size()) continue;
          const SqlType t = resolveBoundExprType(program, stmt, stmt.expressions[argId]);
          if (isKnownType(t)) {
            siblingType = t;
            sourceId = argId;
            break;
          }
        }
        if (isKnownType(siblingType)) {
          for (ExprId argId : ex.operands) {
            if (argId == 0 || argId >= stmt.expressions.size() || argId == sourceId) continue;
            if (shouldEmitExpected(stmt.expressions[argId], includeNonPlaceholders)) {
              out.push_back(ExpectedExprType{
                  argId, siblingType, upName + " argument matches sibling type", stmt.id});
            }
          }
        }
        continue;
      }
      const FunctionSignatureEntry *sig = findFunctionSignature(upName, family);
      if (!sig) continue;
      for (std::size_t i = 0; i < ex.operands.size() && i < sig->params.size(); ++i) {
        const ExprId argId = ex.operands[i];
        if (argId == 0 || argId >= stmt.expressions.size()) continue;
        if (!shouldEmitExpected(stmt.expressions[argId], includeNonPlaceholders)) continue;
        const SqlType expected = paramLabelToType(sig->params[i].type);
        if (expected.family != TypeFamily::Unknown) {
          out.push_back(ExpectedExprType{
              argId, expected, upName + " parameter " + sig->params[i].name, stmt.id});
        }
      }
    }
  }
  return out;
}

} // namespace quesail::sql::compiler
