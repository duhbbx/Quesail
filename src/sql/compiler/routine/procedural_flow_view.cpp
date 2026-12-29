// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_flow_view.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

bool flowIsTrackedLocalVar(const ProceduralSymbol &sym) {
  if (sym.id == 0 || sym.kind != SymbolKind::Variable) return false;
  if (sym.constant || sym.record || sym.sqlServerTableVariable) return false;
  if (sym.oracleCollectionType != 0 || sym.oracleRecordType != 0 || sym.oracleRefCursorType != 0)
    return false;
  if (!sym.name.empty() && sym.name.front() == '_') return false;
  return true;
}

bool flowStartsInitialized(const ProceduralSymbol &sym) {
  if (!flowIsTrackedLocalVar(sym)) return true;
  return sym.initializer.end > sym.initializer.begin;
}

ProceduralFlowNodeKind mapNodeKind(ProceduralKind kind) {
  switch (kind) {
  case ProceduralKind::Null: return ProceduralFlowNodeKind::Null;
  case ProceduralKind::Block: return ProceduralFlowNodeKind::Block;
  case ProceduralKind::If: return ProceduralFlowNodeKind::If;
  case ProceduralKind::Case: return ProceduralFlowNodeKind::Case;
  case ProceduralKind::CaseWhen: return ProceduralFlowNodeKind::CaseWhen;
  case ProceduralKind::While: return ProceduralFlowNodeKind::While;
  case ProceduralKind::Loop: return ProceduralFlowNodeKind::Loop;
  case ProceduralKind::Repeat: return ProceduralFlowNodeKind::Repeat;
  case ProceduralKind::NumericFor: return ProceduralFlowNodeKind::NumericFor;
  case ProceduralKind::QueryFor: return ProceduralFlowNodeKind::QueryFor;
  case ProceduralKind::ArrayFor: return ProceduralFlowNodeKind::ArrayFor;
  case ProceduralKind::MySqlSetAssignments: return ProceduralFlowNodeKind::MySqlSetAssignments;
  case ProceduralKind::ExceptionHandler: return ProceduralFlowNodeKind::ExceptionHandler;
  case ProceduralKind::TsqlTryCatch: return ProceduralFlowNodeKind::TsqlTryCatch;
  case ProceduralKind::CursorOpen: return ProceduralFlowNodeKind::CursorOpen;
  case ProceduralKind::CursorClose: return ProceduralFlowNodeKind::CursorClose;
  case ProceduralKind::Sql: return ProceduralFlowNodeKind::Sql;
  default: return ProceduralFlowNodeKind::Other;
  }
}

bool isDirectFlowTerminator(const ProceduralAstNode &node) {
  switch (node.kind) {
  case ProceduralKind::Return:
  case ProceduralKind::Rethrow:
  case ProceduralKind::TsqlThrow:
  case ProceduralKind::FirebirdExit:
  case ProceduralKind::FirebirdRaise:
    return true;
  case ProceduralKind::PostgresRaise:
    return !node.pgRaise || !node.pgRaise->level ||
           *node.pgRaise->level == PgRaiseLevel::Exception;
  case ProceduralKind::Exit:
  case ProceduralKind::Continue:
    return node.expression.end <= node.expression.begin;
  default:
    return false;
  }
}

void pushUnique(std::vector<std::uint32_t> &vec, std::uint32_t id) {
  if (id == 0) return;
  if (std::find(vec.begin(), vec.end(), id) == vec.end()) vec.push_back(id);
}

bool isLoopLikeKind(ProceduralFlowNodeKind k) {
  return k == ProceduralFlowNodeKind::While ||
         k == ProceduralFlowNodeKind::Loop ||
         k == ProceduralFlowNodeKind::Repeat ||
         k == ProceduralFlowNodeKind::NumericFor ||
         k == ProceduralFlowNodeKind::QueryFor ||
         k == ProceduralFlowNodeKind::ArrayFor ||
         k == ProceduralFlowNodeKind::MySqlSetAssignments;
}

void collectSubtreeWrites(const RoutineModel &model,
                          std::uint32_t nodeId,
                          std::unordered_set<std::uint32_t> &written,
                          int depth = 0) {
  if (nodeId == 0 || nodeId >= model.nodes.size() || depth > 48) return;
  const auto &node = model.nodes[nodeId].syntax;
  if (node.target != 0 &&
      (node.kind == ProceduralKind::Assign || node.kind == ProceduralKind::NumericFor ||
       node.kind == ProceduralKind::QueryForSource || node.kind == ProceduralKind::ArrayForSource)) {
    written.insert(node.target);
  }
  if (node.selectInto) {
    for (const auto sid : node.selectInto->targets) written.insert(sid);
  }
  if (node.cursor) {
    for (const auto sid : node.cursor->targets) written.insert(sid);
    for (const auto &d : node.cursor->destinations) written.insert(d.symbol);
  }
  for (const auto cid : node.children) collectSubtreeWrites(model, cid, written, depth + 1);
  for (const auto oid : node.otherwise) collectSubtreeWrites(model, oid, written, depth + 1);
}

} // namespace

ProceduralFlowProgram extractProceduralFlowProgram(const RoutineCompilation &rc) {
  ProceduralFlowProgram out;
  const auto &model = rc.model;
  out.origin = model.origin;
  out.rootBody = model.rootBody;
  const auto &spec = dialectSpecFor(model.dialect);
  out.checkSelectIntoNoHandler =
      spec.isFamily(DialectFamily::Oracle) || spec.isFamily(DialectFamily::Postgres);

  out.symbols.reserve(model.symbols.size());
  for (const auto &sym : model.symbols) {
    ProceduralFlowSymbol fs;
    fs.name = sym.name;
    fs.origin = sym.origin;
    fs.initializer = sym.initializer;
    fs.isTrackedLocalVar = flowIsTrackedLocalVar(sym);
    fs.startsInitialized = flowStartsInitialized(sym);
    fs.isLocalVarOrParam =
        !sym.name.empty() &&
        (sym.kind == SymbolKind::Variable || sym.kind == SymbolKind::Parameter);
    out.symbols.push_back(std::move(fs));
  }

  out.cursors.reserve(model.cursors.size());
  for (const auto &cur : model.cursors) {
    out.cursors.push_back({cur.name, cur.origin});
  }

  out.nodes.reserve(model.nodes.size());
  for (std::size_t idx = 0; idx < model.nodes.size(); ++idx) {
    const auto &node = model.nodes[idx].syntax;
    ProceduralFlowNode fn;
    fn.kind = mapNodeKind(node.kind);
    fn.origin = node.origin;
    fn.expression = node.expression;
    fn.target = node.target;
    fn.isPlainAssign = (node.kind == ProceduralKind::Assign &&
                        node.target > 0 && node.target < model.symbols.size() &&
                        !node.targetField &&
                        node.sqlServerOperation == SqlServerScalarOperator::Assign);
    fn.isDirectTerminator = isDirectFlowTerminator(node);
    fn.hasSelectInto = node.selectInto.has_value();
    fn.hasElse = node.hasElse;
    fn.children = node.children;
    fn.otherwise = node.otherwise;
    fn.handlers = node.handlers;

    if (node.cursor) {
      fn.cursorId = node.cursor->cursor;
      fn.cursorVariable = node.cursor->variable;
      for (const auto &arg : node.cursor->arguments) {
        if (arg.expression) fn.cursorArgNodes.push_back(arg.expression);
      }
      for (const auto sid : node.cursor->targets) {
        pushUnique(fn.initTargets, sid);
        pushUnique(fn.constEraseTargets, sid);
      }
      for (const auto &d : node.cursor->destinations) {
        pushUnique(fn.initTargets, d.symbol);
        pushUnique(fn.constEraseTargets, d.symbol);
      }
    }

    const bool isWriteTarget =
        (node.kind == ProceduralKind::Assign || node.kind == ProceduralKind::NumericFor ||
         node.kind == ProceduralKind::QueryForSource || node.kind == ProceduralKind::ArrayForSource);
    if (isWriteTarget && node.target != 0) {
      pushUnique(fn.initTargets, node.target);
      pushUnique(fn.constEraseTargets, node.target);
    } else if (node.kind == ProceduralKind::Declare &&
               node.target > 0 && node.target < model.symbols.size() &&
               model.symbols[node.target].initializer.end >
                   model.symbols[node.target].initializer.begin) {
      pushUnique(fn.initTargets, node.target);
    }

    if (node.selectInto) {
      for (const auto sid : node.selectInto->targets) {
        pushUnique(fn.initTargets, sid);
        pushUnique(fn.constEraseTargets, sid);
      }
    }
    if (node.postgresDynamicInto) {
      for (const auto &t : node.postgresDynamicInto->targets) {
        pushUnique(fn.initTargets, t.symbol);
        pushUnique(fn.constEraseTargets, t.symbol);
      }
    }
    if (node.firebirdReturningInto) {
      for (const auto &t : node.firebirdReturningInto->targets) {
        pushUnique(fn.initTargets, t.symbol);
        pushUnique(fn.constEraseTargets, t.symbol);
      }
    }
    if (node.oracleDynamicSql) {
      for (const auto &t : node.oracleDynamicSql->targets) pushUnique(fn.initTargets, t.symbol);
      for (const auto &b : node.oracleDynamicSql->binds) {
        if (b.mode == ParameterMode::In || b.mode == ParameterMode::InOut) {
          if (const auto *wt = std::get_if<ProceduralWriteTarget>(&b.value)) {
            pushUnique(fn.readTargets, wt->symbol);
          }
        }
        if (b.mode == ParameterMode::Out || b.mode == ParameterMode::InOut) {
          if (const auto *wt = std::get_if<ProceduralWriteTarget>(&b.value)) {
            pushUnique(fn.initTargets, wt->symbol);
          }
        }
      }
    }
    if (node.pgDiagnostics) {
      for (const auto &t : node.pgDiagnostics->targets) pushUnique(fn.initTargets, t.symbol);
    }
    if (node.mysqlDiagnostics) {
      for (const auto &t : node.mysqlDiagnostics->targets) {
        if (const auto *sid = std::get_if<ProceduralSymbolId>(&t.destination)) {
          pushUnique(fn.initTargets, *sid);
        }
      }
    }
    if (node.arrayFor) {
      for (const auto &t : node.arrayFor->targets) pushUnique(fn.initTargets, t.symbol);
    }
    if (node.queryFor) {
      for (const auto &t : node.queryFor->targets) pushUnique(fn.initTargets, t.symbol);
    }

    if (isLoopLikeKind(fn.kind)) {
      std::unordered_set<std::uint32_t> written;
      collectSubtreeWrites(model, static_cast<std::uint32_t>(idx), written);
      fn.subtreeWriteTargets.assign(written.begin(), written.end());
    }

    out.nodes.push_back(std::move(fn));
  }

  if (model.oraclePackageBody) {
    const auto &decls = model.oraclePackageBody->declarations;
    for (std::size_t i = 0; i < decls.size(); ++i) {
      if (const auto *member = std::get_if<OraclePackageMember>(&decls[i])) {
        if (member->body != 0) {
          out.oraclePackageMembers.push_back({i, member->body, member->origin});
        }
      }
    }
  }

  return out;
}

} // namespace quesail::sql::compiler
