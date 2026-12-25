// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ide_outline_bridge.hpp"
#include "conversion_internal.hpp"
#include "parse_arena.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

using Kind = ProceduralKind;

std::string outlineAsciiUpper(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char ch : s) {
    unsigned char uc = static_cast<unsigned char>(ch);
    if (uc >= 'a' && uc <= 'z') uc = static_cast<unsigned char>(uc - ('a' - 'A'));
    out.push_back(static_cast<char>(uc));
  }
  return out;
}

SourceRange outlineShifted(SourceRange range, std::size_t offset) {
  return {range.begin + offset, range.end + offset};
}

std::string outlineWithName(std::string label, const std::string &name) {
  if (!name.empty()) label += " " + name;
  return label;
}

SourceRange spanning(const RoutineModel &model, const std::vector<std::uint32_t> &ids) {
  if (ids.empty()) return {};
  return {model.nodes.at(ids.front()).syntax.origin.begin, model.nodes.at(ids.back()).syntax.origin.end};
}

std::string originalCaseSegment(std::string_view source,
                                SourceRange range,
                                std::string_view fallback) {
  if (fallback.empty() || range.end > source.size() || range.begin >= range.end)
    return std::string(fallback);
  const auto upperTarget = outlineAsciiUpper(fallback);
  const auto slice = source.substr(range.begin, range.end - range.begin);
  if (upperTarget.size() > slice.size()) return std::string(fallback);
  for (std::size_t i = 0; i + upperTarget.size() <= slice.size(); ++i) {
    bool match = true;
    for (std::size_t j = 0; j < upperTarget.size(); ++j) {
      unsigned char ch = static_cast<unsigned char>(slice[i + j]);
      if (ch >= 'a' && ch <= 'z') ch = static_cast<unsigned char>(ch - ('a' - 'A'));
      if (static_cast<char>(ch) != upperTarget[j]) {
        match = false;
        break;
      }
    }
    if (!match) continue;
    const auto isIdent = [](unsigned char c) {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
             (c >= '0' && c <= '9') || c == '_' || c == '$';
    };
    const bool leftOk = (i == 0) || !isIdent(static_cast<unsigned char>(slice[i - 1]));
    const bool rightOk = (i + upperTarget.size() == slice.size()) ||
                         !isIdent(static_cast<unsigned char>(slice[i + upperTarget.size()]));
    if (leftOk && rightOk) return std::string(slice.substr(i, upperTarget.size()));
  }
  return std::string(fallback);
}

RoutineOutlineNode *addOutlineNode(std::vector<RoutineOutlineNode> &nodes,
                                   std::string label,
                                   SourceRange range,
                                   std::size_t depth,
                                   const RoutineOutlineCallbacks &cb) {
  if (range.begin >= range.end || range.end > cb.source.size() || !cb.hasRoom(depth))
    return nullptr;
  nodes.push_back({std::move(label), range, {}});
  return &nodes.back();
}

void buildRoutineNodes(std::vector<RoutineOutlineNode> &nodes,
                       const RoutineModel &model,
                       std::uint32_t id,
                       std::size_t offset,
                       std::size_t depth,
                       const RoutineOutlineCallbacks &cb,
                       bool routineBody = false) {
  const auto &syntax = model;
  if (!id || id >= syntax.nodes.size() || !cb.hasRoom(depth)) return;
  const auto &entry = syntax.nodes[id].syntax;
  const auto range = outlineShifted(entry.origin, offset);
  std::string label;
  switch (entry.kind) {
  case Kind::Block: label = "BEGIN … END"; break;
  case Kind::TsqlTryCatch: label = "TRY … CATCH"; break;
  case Kind::FirebirdAutonomousTransaction: label = "IN AUTONOMOUS TRANSACTION DO"; break;
  case Kind::OracleLocalSubprogram:
    label = cb.excerpt(outlineShifted(
        syntax.oracleSubprograms.at(entry.oracleSubprogram).declaration.header, offset));
    break;
  case Kind::QueryFor:
    label = entry.queryFor
                ? cb.excerpt({range.begin, offset + syntax.nodes.at(entry.queryFor->source).syntax.origin.end})
                : cb.excerpt(range);
    break;
  case Kind::ArrayFor:
    label = entry.arrayForSource
                ? cb.excerpt({range.begin, offset + syntax.nodes.at(entry.arrayForSource).syntax.origin.end})
                : cb.excerpt(range);
    break;
  case Kind::If: case Kind::While: case Kind::NumericFor: case Kind::OracleForall:
  case Kind::Case: case Kind::CaseWhen: case Kind::ExceptionHandler:
    if (entry.expression.end > entry.expression.begin) {
      label = cb.excerpt({range.begin, offset + entry.expression.end});
    } else {
      const auto beforeBody = spanning(model, entry.children).begin;
      label = cb.excerpt({range.begin, beforeBody > entry.origin.begin
                                           ? offset + beforeBody
                                           : range.end});
    }
    break;
  case Kind::Loop: label = "LOOP"; break;
  case Kind::Repeat: label = "REPEAT"; break;
  default:
    label = cb.excerpt(range);
    break;
  }
  if (routineBody) label.insert(0, "BODY · ");
  auto *node = addOutlineNode(nodes, std::move(label), cb.throughSemicolon(range), depth, cb);
  if (!node) return;
  if (entry.edbAutonomousPragma) {
    addOutlineNode(node->children, "PRAGMA AUTONOMOUS_TRANSACTION",
                   outlineShifted(*entry.edbAutonomousPragma, offset), depth + 1, cb);
  }
  if (entry.queryFor)
    buildRoutineNodes(node->children, model, entry.queryFor->source, offset, depth + 1, cb);
  if (entry.arrayForSource)
    buildRoutineNodes(node->children, model, entry.arrayForSource, offset, depth + 1, cb);
  if (entry.oracleCollectionIndex) {
    addOutlineNode(node->children, "INDEX",
                   outlineShifted(syntax.nodes.at(entry.oracleCollectionIndex).syntax.origin, offset),
                   depth + 1, cb);
  }
  if (entry.oracleAssignmentTarget) {
    addOutlineNode(node->children, "TARGET",
                   outlineShifted(syntax.nodes.at(entry.oracleAssignmentTarget).syntax.origin, offset),
                   depth + 1, cb);
  }
  if (entry.cursor && entry.cursor->oracleBulkFetch) {
    const auto &bulk = *entry.cursor->oracleBulkFetch;
    if (auto *outputs = addOutlineNode(node->children, "BULK COLLECT INTO",
                                       outlineShifted(bulk.origin, offset), depth + 1, cb)) {
      for (const auto target : bulk.targets) {
        addOutlineNode(outputs->children, "TARGET",
                       outlineShifted(syntax.nodes.at(target).syntax.origin, offset), depth + 2, cb);
      }
      if (bulk.limit) {
        addOutlineNode(outputs->children, "LIMIT",
                       outlineShifted(syntax.nodes.at(bulk.limit).syntax.origin, offset), depth + 2, cb);
      }
    }
  }
  if (const auto &bulk = entry.oracleForall) {
    if (bulk->collection) {
      addOutlineNode(node->children,
                     bulk->kind == OracleForallKind::Indices ? "INDICES OF" : "VALUES OF",
                     outlineShifted(syntax.nodes.at(bulk->collection).syntax.origin, offset), depth + 1, cb);
    }
    if (bulk->lower) {
      addOutlineNode(node->children, "LOWER BOUND",
                     outlineShifted(syntax.nodes.at(bulk->lower).syntax.origin, offset), depth + 1, cb);
    }
    if (bulk->upper) {
      addOutlineNode(node->children, "UPPER BOUND",
                     outlineShifted(syntax.nodes.at(bulk->upper).syntax.origin, offset), depth + 1, cb);
    }
  }
  for (const auto &control : entry.iterationControls) {
    const auto addControl = [&](std::string_view ctrlLabel, std::uint32_t ctrlId) {
      if (ctrlId) {
        addOutlineNode(node->children, std::string(ctrlLabel),
                       outlineShifted(syntax.nodes.at(ctrlId).syntax.origin, offset), depth + 1, cb);
      }
    };
    if (control.kind == ForIterationKind::Expression) addControl("VALUE", control.first);
    if (control.kind == ForIterationKind::RepeatExpression) addControl("REPEAT", control.first);
    if (control.kind == ForIterationKind::Cursor) addControl("CURSOR SOURCE", control.first);
    if (const auto clause = forCollectionClause(control.kind); !clause.empty())
      addControl(clause, control.first);
    addControl("BY", control.step);
    addControl("WHILE", control.stoppingPredicate);
    addControl("WHEN", control.skippingPredicate);
  }
  if (entry.oracleRecord) {
    for (const auto &field : syntax.oracleRecordTypes.at(entry.oracleRecord).fields) {
      auto *item = addOutlineNode(node->children, field.name,
                                  outlineShifted(field.origin, offset), depth + 1, cb);
      if (item && field.initializer)
        buildRoutineNodes(item->children, model, field.initializer, offset, depth + 2, cb);
    }
  }
  if (entry.oracleSubprogram) {
    const auto &local = syntax.oracleSubprograms.at(entry.oracleSubprogram);
    for (const auto defId : local.defaults) {
      if (defId) buildRoutineNodes(node->children, model, defId, offset, depth + 1, cb);
    }
    if (local.declaration.body)
      buildRoutineNodes(node->children, model, local.declaration.body, offset, depth + 1, cb, true);
  }
  if (entry.pgRaise) {
    for (const auto argId : entry.pgRaise->arguments)
      buildRoutineNodes(node->children, model, argId, offset, depth + 1, cb);
    for (const auto &option : entry.pgRaise->options)
      buildRoutineNodes(node->children, model, option.second, offset, depth + 1, cb);
  }
  auto append = [&](std::vector<RoutineOutlineNode> &parent,
                    const std::vector<std::uint32_t> &children,
                    std::size_t childDepth) {
    for (auto child : children) buildRoutineNodes(parent, model, child, offset, childDepth, cb);
  };
  if (entry.kind == Kind::If || entry.kind == Kind::TsqlTryCatch || entry.kind == Kind::Case) {
    auto branches = [&](const std::vector<std::uint32_t> &children, const char *branchLabel) {
      if (children.empty()) return;
      if (auto *branch = addOutlineNode(node->children, branchLabel,
                                        outlineShifted(spanning(model, children), offset),
                                        depth + 1, cb)) {
        append(branch->children, children, depth + 2);
      }
    };
    if (entry.kind == Kind::Case) append(node->children, entry.children, depth + 1);
    else branches(entry.children, entry.kind == Kind::If ? "THEN" : "TRY");
    const bool elsif = !entry.otherwise.empty() &&
        syntax.nodes[entry.otherwise.front()].syntax.kind == Kind::If &&
        (cb.source.compare(offset + syntax.nodes[entry.otherwise.front()].syntax.origin.begin, 5, "ELSIF") == 0 ||
         cb.source.compare(offset + syntax.nodes[entry.otherwise.front()].syntax.origin.begin, 6, "ELSEIF") == 0 ||
         outlineAsciiUpper(cb.source.substr(offset + syntax.nodes[entry.otherwise.front()].syntax.origin.begin, 5)) == "ELSIF" ||
         outlineAsciiUpper(cb.source.substr(offset + syntax.nodes[entry.otherwise.front()].syntax.origin.begin, 6)) == "ELSEIF");
    if (elsif) append(node->children, entry.otherwise, depth + 1);
    else branches(entry.otherwise, entry.kind == Kind::TsqlTryCatch ? "CATCH" : "ELSE");
  } else {
    append(node->children, entry.children, depth + 1);
  }
  if (auto *handlers = addOutlineNode(node->children, "EXCEPTION",
                                      outlineShifted(spanning(model, entry.handlers), offset),
                                      depth + 1, cb)) {
    append(handlers->children, entry.handlers, depth + 2);
  }
}

bool buildOraclePackageBodyOutline(const RoutineModel &model,
                                   std::size_t offset,
                                   const RoutineOutlineCallbacks &cb,
                                   RoutineOutlineNode &outRoot) {
  const auto &syntax = model;
  const auto &package = *model.oraclePackageBody;
  const auto rootRange = outlineShifted(model.origin, offset);
  if (rootRange.begin >= rootRange.end || rootRange.end > cb.source.size() || !cb.hasRoom(0))
    return true;
  const auto rawName = cb.joinName(model.decl.name);
  std::string displayPkgName = rawName;
  if (rootRange.end <= cb.source.size() && rootRange.begin < rootRange.end) {
    const auto bodyPos = outlineAsciiUpper(
        cb.source.substr(rootRange.begin, rootRange.end - rootRange.begin)).find("BODY");
    const auto searchStart = bodyPos == std::string::npos ? rootRange.begin : rootRange.begin + bodyPos + 4;
    displayPkgName = originalCaseSegment(cb.source, {searchStart, rootRange.end}, rawName);
  }
  outRoot.label = outlineWithName("CREATE PACKAGE BODY", displayPkgName);
  outRoot.range = rootRange;
  std::size_t headerEnd = model.origin.end;
  if (!package.declarations.empty()) {
    const auto &front = package.declarations.front();
    if (const auto *decl = std::get_if<std::uint32_t>(&front)) {
      if (*decl && *decl < syntax.nodes.size()) headerEnd = syntax.nodes[*decl].syntax.origin.begin;
    } else {
      headerEnd = std::get<OraclePackageMember>(front).origin.begin;
    }
  } else if (package.initialization && *package.initialization &&
             *package.initialization < syntax.nodes.size()) {
    headerEnd = syntax.nodes[*package.initialization].syntax.origin.begin;
  }
  if (headerEnd > model.origin.begin) {
    addOutlineNode(outRoot.children, "HEADER", outlineShifted({model.origin.begin, headerEnd}, offset),
                   1, cb);
  }
  for (const auto &entry : package.declarations) {
    if (const auto *declaration = std::get_if<std::uint32_t>(&entry)) {
      buildRoutineNodes(outRoot.children, model, *declaration, offset, 1, cb);
    } else {
      const auto &member = std::get<OraclePackageMember>(entry);
      const auto memberHeader = outlineShifted(member.header, offset);
      const auto memberLabelName = originalCaseSegment(cb.source, memberHeader, member.name);
      auto *node = addOutlineNode(
          outRoot.children,
          outlineWithName(member.function ? "FUNCTION" : "PROCEDURE", memberLabelName),
          outlineShifted(member.origin, offset), 1, cb);
      if (!node) continue;
      addOutlineNode(node->children, "HEADER", memberHeader, 2, cb);
      for (const auto paramId : member.parameters) {
        if (paramId && paramId < model.symbols.size()) {
          const auto &param = model.symbols[paramId];
          const auto paramRange = outlineShifted(param.origin, offset);
          const auto paramLabelName = originalCaseSegment(cb.source, paramRange, param.name);
          addOutlineNode(node->children, outlineWithName("PARAM", paramLabelName),
                         paramRange, 2, cb);
        }
      }
      if (member.body) buildRoutineNodes(node->children, model, member.body, offset, 2, cb);
    }
  }
  if (package.initialization)
    buildRoutineNodes(outRoot.children, model, *package.initialization, offset, 1, cb);
  return true;
}

} // namespace

std::string outlineAstIdentifier(const Compilation &comp, IdentifierId id) {
  return model_detail::syntaxIdent(comp, id);
}

std::string outlineAstQualifiedName(const Compilation &comp, const QualifiedName &parts) {
  std::string out;
  for (const auto &part : parts) {
    if (!out.empty()) out += '.';
    out += model_detail::syntaxIdent(comp, part.identifier);
  }
  return out;
}

const Statement *outlineAstQueryAt(const Compilation &comp, QueryId id) {
  const auto *arena = tryParseArena(comp);
  if (!arena || !id || id > arena->queryCount()) return nullptr;
  return &arena->query(id);
}

const Statement *outlineAstSingleStatement(const Compilation &comp) {
  const auto *arena = tryParseArena(comp);
  if (!arena) return nullptr;
  const auto &stmts = arena->statements;
  return (comp.diagnostics.empty() && stmts.size() == 1) ? &stmts.front() : nullptr;
}

SourceRange outlineAstExpressionRange(const Compilation &comp, ExprId id) {
  if (!id) return {};
  return model_detail::syntaxExpr(comp, id).range;
}

bool outlineAstExpressionInspect(const Compilation &comp,
                               ExprId id,
                               QueryId &outQuery,
                               std::vector<ExprId> &outOperands) {
  if (!id) return false;
  const auto &expr = model_detail::syntaxExpr(comp, id);
  outQuery = expr.query;
  outOperands = expr.operands;
  return true;
}

bool outlineAstMysqlArrayCastRanges(const Compilation &comp,
                                    ExprId id,
                                    SourceRange &outInputRange,
                                    SourceRange &outCastTypeOrigin) {
  if (!id) return false;
  const auto &cast = model_detail::syntaxExpr(comp, id);
  if (cast.operands.size() != 1 || !cast.castType) return false;
  outInputRange = model_detail::syntaxExpr(comp, cast.operands.front()).range;
  outCastTypeOrigin = cast.castType->origin;
  return true;
}

std::size_t outlineRoutineOriginEnd(const RoutineCompilation &rc) {
  return rc.model.origin.end;
}

std::size_t outlineRoutineScriptEnd(const RoutineCompilation &rc) {
  return rc.model.decl.scriptEnd;
}

bool buildRoutineOutlineNode(const RoutineCompilation &rc,
                             std::size_t offset,
                             const std::string &normalized,
                             const std::vector<Token> &tokens,
                             std::size_t tokenIndex,
                             const RoutineOutlineCallbacks &cb,
                             RoutineOutlineNode &outRoot) {
  outRoot = {};
  const auto &model = rc.model;
  const auto &syntax = model;
  if (model.oraclePackageBody && model.origin.end && !model.decl.name.empty() &&
      model.origin.end <= normalized.size() - offset) {
    return buildOraclePackageBodyOutline(model, offset, cb, outRoot);
  }
  const bool trigger = model.decl.isTrigger || model.decl.damengTrigger ||
                       (syntax.firebirdModule && syntax.firebirdModule->trigger);
  if (model.oraclePackageBody || (!model.rootBody && !model.decl.isMySqlEvent && !trigger) ||
      (!model.decl.anonymousBlock && model.decl.name.empty()) || !model.origin.end) {
    return false;
  }
  const auto verb = model.decl.action == RoutineDefinitionAction::Alter ? "ALTER" :
      model.decl.action == RoutineDefinitionAction::Recreate ? "RECREATE" :
      model.decl.action == RoutineDefinitionAction::CreateOrAlter ? "CREATE OR ALTER" : "CREATE";
  auto range = outlineShifted(model.origin, offset);
  if (range.end > normalized.size() || range.end <= range.begin) return false;
  if (normalized[range.end - 1] == ';' && cb.source[range.end - 1] != ';') --range.end;
  const bool isPg = dialectSpecFor(model.dialect).isFamily(DialectFamily::Postgres);
  const bool isTs = dialectSpecFor(model.dialect).isFamily(DialectFamily::SqlServer);
  const auto anonymous = syntax.firebirdModule ? "EXECUTE BLOCK" :
      syntax.gaussProcedure ? (syntax.gaussProcedure->explicitDeclare ? "DECLARE" : "BEGIN") :
      isPg ? "DO" :
      isTs ? "T-SQL batch" : "PL/SQL block";
  outRoot.label = model.decl.anonymousBlock
                      ? anonymous
                      : outlineWithName(
                            std::string(verb) +
                                (model.decl.isMySqlEvent ? " EVENT"
                                 : trigger               ? " TRIGGER"
                                 : model.decl.function   ? " FUNCTION"
                                                         : " PROCEDURE"),
                            cb.joinName(model.decl.name));
  outRoot.range = range;
  if (!model.rootBody || range.end > cb.source.size() || !cb.hasRoom(0)) return true;

  const auto &body = syntax.nodes.at(model.rootBody).syntax;
  auto headerEnd = offset + body.origin.begin;
  if (isPg) {
    for (auto i = tokenIndex; i < tokens.size() && tokens[i].range.begin < headerEnd; ++i) {
      if (tokens[i].kind == TokenKind::String && tokens[i].range.end > headerEnd) {
        headerEnd = tokens[i].range.begin;
        break;
      }
    }
  }
  if (auto *header = addOutlineNode(outRoot.children, "HEADER", {offset, headerEnd}, 1, cb)) {
    if (syntax.mySqlTrigger) {
      addOutlineNode(header->children, outlineWithName("ON", cb.joinName(syntax.mySqlTrigger->header.target)),
                     outlineShifted(syntax.mySqlTrigger->header.targetOrigin, offset), 2, cb);
    }
    if (syntax.damengTrigger && syntax.damengTrigger->condition) {
      addOutlineNode(header->children, "WHEN",
                     outlineShifted(syntax.nodes.at(syntax.damengTrigger->condition).syntax.origin, offset),
                     2, cb);
    }
    for (auto paramId : model.decl.parameters) {
      const auto &param = model.symbols.at(paramId);
      addOutlineNode(header->children, outlineWithName("PARAM", param.name),
                     outlineShifted(param.origin, offset), 2, cb);
    }
    if (syntax.firebirdModule) {
      for (const auto outId : syntax.firebirdModule->outputs) {
        const auto &param = model.symbols.at(outId);
        addOutlineNode(header->children, outlineWithName("OUTPUT", param.name),
                       outlineShifted(param.origin, offset), 2, cb);
      }
    }
  }
  for (const auto &directive : syntax.postgresDirectives) {
    const auto [key, value] = pgDirectiveSpelling(directive);
    addOutlineNode(outRoot.children, "#" + std::string(key) + " " + std::string(value),
                   outlineShifted(directive.origin, offset), 1, cb);
  }
  buildRoutineNodes(outRoot.children, model, model.rootBody, offset, 1, cb, true);
  return true;
}

} // namespace quesail::sql::compiler
