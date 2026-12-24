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
    std::size_t queryIndex) {
  std::vector<ExpectedExprType> out;
  if (queryIndex >= program.queries.size()) return out;
  const auto &stmt = program.queries[queryIndex];
  const DialectFamily family = dialectFamily(program.sourceProfile(stmt));

  for (std::size_t id = 1; id < stmt.expressions.size(); ++id) {
    const auto &ex = stmt.expressions[id];
    if (ex.kind == ExprKind::Binary && ex.operands.size() == 2) {
      const ExprId lid = ex.operands[0];
      const ExprId rid = ex.operands[1];
      if (lid == 0 || rid == 0 || lid >= stmt.expressions.size() || rid >= stmt.expressions.size()) {
        continue;
      }
      const auto &lhs = stmt.expressions[lid];
      const auto &rhs = stmt.expressions[rid];
      const SqlType lt = program.types.get(lhs.sqlType);
      const SqlType rt = program.types.get(rhs.sqlType);
      if (isPlaceholderExpr(rhs) && lt.family != TypeFamily::Unknown && lt.family != TypeFamily::Null) {
        out.push_back(ExpectedExprType{rid, lt, "comparison operand matches lhs type"});
      } else if (isPlaceholderExpr(lhs) && rt.family != TypeFamily::Unknown && rt.family != TypeFamily::Null) {
        out.push_back(ExpectedExprType{lid, rt, "comparison operand matches rhs type"});
      }
    } else if (ex.kind == ExprKind::Case && ex.operands.size() >= 2) {
      SqlType boolT;
      boolT.family = TypeFamily::Boolean;
      SqlType armType;
      for (std::size_t i = 0; i + 1 < ex.operands.size(); i += 2) {
        const ExprId condId = ex.operands[i];
        const ExprId valId = ex.operands[i + 1];
        if (condId != 0 && condId < stmt.expressions.size() &&
            isPlaceholderExpr(stmt.expressions[condId])) {
          out.push_back(ExpectedExprType{condId, boolT, "CASE WHEN condition expects BOOLEAN"});
        }
        if (valId != 0 && valId < stmt.expressions.size() && armType.family == TypeFamily::Unknown) {
          const auto t = program.types.get(stmt.expressions[valId].sqlType);
          if (t.family != TypeFamily::Unknown && t.family != TypeFamily::Null) armType = t;
        }
      }
      if (armType.family != TypeFamily::Unknown) {
        for (std::size_t i = 1; i < ex.operands.size(); i += 2) {
          const ExprId valId = ex.operands[i];
          if (valId != 0 && valId < stmt.expressions.size() &&
              isPlaceholderExpr(stmt.expressions[valId])) {
            out.push_back(ExpectedExprType{valId, armType, "CASE THEN branch matches sibling arm type"});
          }
        }
        if (ex.operands.size() % 2 == 1) {
          const ExprId elseId = ex.operands.back();
          if (elseId != 0 && elseId < stmt.expressions.size() &&
              isPlaceholderExpr(stmt.expressions[elseId])) {
            out.push_back(ExpectedExprType{elseId, armType, "CASE ELSE branch matches THEN arm type"});
          }
        }
      }
    } else if (ex.kind == ExprKind::Call && !ex.name.empty()) {
      const std::string upName = upperAscii(ex.name.back());
      const FunctionSignatureEntry *sig = findFunctionSignature(upName, family);
      if (!sig) continue;
      for (std::size_t i = 0; i < ex.operands.size() && i < sig->params.size(); ++i) {
        const ExprId argId = ex.operands[i];
        if (argId == 0 || argId >= stmt.expressions.size()) continue;
        if (!isPlaceholderExpr(stmt.expressions[argId])) continue;
        const SqlType expected = paramLabelToType(sig->params[i].type);
        if (expected.family != TypeFamily::Unknown) {
          out.push_back(ExpectedExprType{argId, expected, upName + " parameter " + sig->params[i].name});
        }
      }
    }
  }
  return out;
}

} // namespace quesail::sql::compiler
