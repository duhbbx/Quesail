// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ide_routine_bridge.hpp"
#include "conversion_internal.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::compiler {
namespace {

bool bridgeSameName(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i])))
      return false;
  }
  return true;
}

std::string bridgeTrimSlice(std::string_view src, SourceRange r) {
  if (r.end <= r.begin || r.end > src.size()) return {};
  auto b = r.begin;
  auto e = r.end;
  while (b < e && std::isspace(static_cast<unsigned char>(src[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(src[e - 1]))) --e;
  return std::string(src.substr(b, e - b));
}

std::string bridgeCompactWhitespace(std::string s) {
  std::string out;
  out.reserve(s.size());
  bool prevSpace = false;
  for (char ch : s) {
    const bool sp = std::isspace(static_cast<unsigned char>(ch)) != 0;
    if (sp) {
      if (!prevSpace && !out.empty()) out += ' ';
      prevSpace = true;
    } else {
      out += ch;
      prevSpace = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string bridgeJoinParts(const std::vector<std::string> &parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += '.';
    out += parts[i];
  }
  return out;
}

const char *bridgeParamModeLabel(ParameterMode mode) {
  switch (mode) {
  case ParameterMode::Out: return "OUT";
  case ParameterMode::InOut: return "IN OUT";
  default: return "IN";
  }
}

std::string bridgeFormatBodyMemberSig(const RoutineModel &model,
                                      const OraclePackageMember &member,
                                      std::string_view src) {
  std::string out = member.function ? "FUNCTION " : "PROCEDURE ";
  out += member.name + "(";
  for (std::size_t i = 0; i < member.parameters.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &p = model.symbols.at(member.parameters[i]);
    out += p.name;
    out += " ";
    out += bridgeParamModeLabel(p.mode);
    const std::string t = bridgeCompactWhitespace(bridgeTrimSlice(src, p.type.origin));
    if (!t.empty()) out += " " + t;
    else if (!p.type.name.empty()) out += " " + bridgeJoinParts(p.type.name);
  }
  out += ")";
  if (member.function) {
    const std::string ret = bridgeCompactWhitespace(bridgeTrimSlice(src, member.result.origin));
    if (!ret.empty()) out += " RETURN " + ret;
    else if (!member.result.name.empty()) out += " RETURN " + bridgeJoinParts(member.result.name);
  }
  return out;
}

bool bridgeRangeContainsPos(SourceRange r, std::size_t pos) {
  return r.end > r.begin && r.begin <= pos && pos <= r.end;
}

bool bridgeIsSqlNodeKind(ProceduralKind k) {
  return k == ProceduralKind::Sql ||
         k == ProceduralKind::QueryForSource ||
         k == ProceduralKind::ReturnQuery;
}

IdeRoutinePackageMember convertPackageMember(const RoutineModel &model,
                                             const OraclePackageMember &m,
                                             std::string_view routineText) {
  IdeRoutinePackageMember out;
  out.name = m.name;
  out.isFunction = m.function;
  out.scope = m.scope;
  out.header = m.header;
  out.origin = m.origin;
  out.parameters = m.parameters;
  if (!routineText.empty()) {
    out.resultTypeText = bridgeCompactWhitespace(bridgeTrimSlice(routineText, m.result.origin));
    out.signature = bridgeFormatBodyMemberSig(model, m, routineText);
  }
  return out;
}

} // namespace

IdeRoutineHeaderMeta inspectIdeRoutineHeader(const RoutineCompilation &rc) {
  IdeRoutineHeaderMeta meta;
  const auto &m = rc.model;
  const auto &d = m.decl;
  meta.anonymousBlock = d.anonymousBlock;
  meta.isTrigger = d.isTriggerOrEvent && !d.isMySqlEvent;
  meta.isPackageBody = m.oraclePackageBody.has_value();
  meta.isMySqlEvent = d.isMySqlEvent;
  meta.isFunction = d.function;
  meta.isDamengTrigger = d.damengTrigger;
  meta.isFirebirdModule = d.isFirebirdModule;
  meta.headerKeyword = meta.isPackageBody ? "BODY"
      : meta.isTrigger ? "TRIGGER"
      : meta.isMySqlEvent ? "EVENT"
      : meta.isFunction ? "FUNCTION"
      : "PROCEDURE";
  meta.nameParts = d.name;
  if (d.name.size() >= 2) meta.packageSchema = d.name[d.name.size() - 2];
  if (meta.isPackageBody && !d.name.empty()) meta.packageName = d.name.back();
  meta.originEnd = m.origin.end;
  meta.scriptEnd = d.scriptEnd;
  if (m.oraclePackageBody) meta.packageBodyScope = m.oraclePackageBody->scope;
  if (rc.model.mySqlTrigger) meta.mySqlTriggerEventMask = rc.model.mySqlTrigger->header.eventMask();
  return meta;
}

std::size_t ideRoutineSymbolCount(const RoutineCompilation &rc) {
  return rc.model.symbols.size();
}

const ProceduralSymbol *ideRoutineSymbolAt(const RoutineCompilation &rc, IdeRoutineSymbolId id) {
  if (id >= rc.model.symbols.size()) return nullptr;
  return &rc.model.symbols[id];
}

std::size_t ideRoutineCursorCount(const RoutineCompilation &rc) {
  return rc.model.cursors.size();
}

const ProceduralCursor *ideRoutineCursorAt(const RoutineCompilation &rc, IdeRoutineCursorId id) {
  if (id >= rc.model.cursors.size()) return nullptr;
  return &rc.model.cursors[id];
}

std::size_t ideRoutineScopeCount(const RoutineCompilation &rc) {
  return rc.model.scopes.size();
}

IdeRoutineScopeId ideRoutineScopeParent(const RoutineCompilation &rc, IdeRoutineScopeId scope) {
  if (scope >= rc.model.scopes.size()) return 0;
  return rc.model.scopes[scope].parent;
}

SourceRange ideRoutineScopeOrigin(const RoutineCompilation &rc, IdeRoutineScopeId scope) {
  if (scope >= rc.model.scopes.size()) return {};
  return rc.model.scopes[scope].origin;
}

std::string ideRoutineScopeLabel(const RoutineCompilation &rc, IdeRoutineScopeId scope) {
  if (scope >= rc.model.scopes.size()) return {};
  return rc.model.scopes[scope].label;
}

const std::vector<IdeRoutineSymbolId> *ideRoutineScopeSymbols(const RoutineCompilation &rc,
                                                              IdeRoutineScopeId scope) {
  if (scope >= rc.model.scopes.size()) return nullptr;
  return &rc.model.scopes[scope].symbols;
}

const std::vector<IdeRoutineCursorId> *ideRoutineScopeCursors(const RoutineCompilation &rc,
                                                              IdeRoutineScopeId scope) {
  if (scope >= rc.model.scopes.size()) return nullptr;
  return &rc.model.scopes[scope].cursors;
}

bool ideRoutineSymbolVisibleAt(const RoutineCompilation &rc,
                               IdeRoutineScopeId nodeScope,
                               std::string_view name,
                               IdeRoutineSymbolId &outId) {
  const auto &ast = rc.model;
  for (IdeRoutineScopeId s = nodeScope; s < ast.scopes.size();) {
    const auto &sc = ast.scopes[s];
    for (auto it = sc.symbols.rbegin(); it != sc.symbols.rend(); ++it) {
      if (*it < rc.model.symbols.size() && bridgeSameName(rc.model.symbols[*it].name, name)) {
        outId = *it;
        return true;
      }
    }
    if (s == 0 || sc.parent == s) break;
    s = sc.parent;
  }
  return false;
}

bool ideRoutineCursorVisibleAt(const RoutineCompilation &rc,
                               IdeRoutineScopeId nodeScope,
                               std::string_view name,
                               IdeRoutineCursorId &outId) {
  const auto &ast = rc.model;
  for (IdeRoutineScopeId s = nodeScope; s < ast.scopes.size();) {
    const auto &sc = ast.scopes[s];
    for (auto it = sc.cursors.rbegin(); it != sc.cursors.rend(); ++it) {
      if (*it < rc.model.cursors.size() && bridgeSameName(rc.model.cursors[*it].name, name)) {
        outId = *it;
        return true;
      }
    }
    if (s == 0 || sc.parent == s) break;
    s = sc.parent;
  }
  return false;
}

IdeRoutineScopeId ideRoutineScopeAtOffset(const RoutineCompilation &rc, std::size_t localOffset) {
  const auto &ast = rc.model;
  IdeRoutineScopeId best = 0;
  std::size_t bestLen = std::size_t(-1);
  for (std::size_t i = 0; i < ast.scopes.size(); ++i) {
    const auto &r = ast.scopes[i].origin;
    if (r.end <= r.begin) continue;
    if (r.begin <= localOffset && localOffset <= r.end && (r.end - r.begin) <= bestLen) {
      best = static_cast<IdeRoutineScopeId>(i);
      bestLen = r.end - r.begin;
    }
  }
  if (best == 0 && rc.model.oraclePackageBody) {
    for (const auto &entry : rc.model.oraclePackageBody->declarations) {
      const auto *m = std::get_if<OraclePackageMember>(&entry);
      if (m && m->origin.begin <= localOffset && localOffset <= m->origin.end) {
        if (m->scope < ast.scopes.size()) return m->scope;
      }
    }
    if (rc.model.oraclePackageBody->scope < ast.scopes.size())
      return rc.model.oraclePackageBody->scope;
  }
  return best;
}

std::vector<IdeRoutinePackageMember> collectIdeRoutinePackageMembers(
    const RoutineCompilation &rc, std::string_view routineText) {
  std::vector<IdeRoutinePackageMember> out;
  if (!rc.model.oraclePackageBody) return out;
  for (const auto &entry : rc.model.oraclePackageBody->declarations) {
    const auto *m = std::get_if<OraclePackageMember>(&entry);
    if (!m || m->name.empty()) continue;
    out.push_back(convertPackageMember(rc.model, *m, routineText));
  }
  return out;
}

std::optional<IdeRoutinePackageMember> findIdeRoutinePackageMember(
    const RoutineCompilation &rc, std::string_view name, std::string_view routineText) {
  if (!rc.model.oraclePackageBody) return std::nullopt;
  for (const auto &entry : rc.model.oraclePackageBody->declarations) {
    const auto *m = std::get_if<OraclePackageMember>(&entry);
    if (m && bridgeSameName(m->name, name))
      return convertPackageMember(rc.model, *m, routineText);
  }
  return std::nullopt;
}

std::optional<IdeRoutinePackageMember> findIdeRoutinePackageMemberForScope(
    const RoutineCompilation &rc, IdeRoutineScopeId scope) {
  if (!rc.model.oraclePackageBody) return std::nullopt;
  for (const auto &entry : rc.model.oraclePackageBody->declarations) {
    const auto *m = std::get_if<OraclePackageMember>(&entry);
    if (m && m->scope == scope)
      return convertPackageMember(rc.model, *m, {});
  }
  return std::nullopt;
}

std::optional<IdeRoutineSqlNode> findIdeEnclosingSqlNode(const RoutineCompilation &rc,
                                                         std::size_t localPos) {
  for (const auto &entry : rc.model.nodes) {
    const auto &node = entry.syntax;
    if (!bridgeIsSqlNodeKind(node.kind)) continue;
    if (node.expression.end > node.expression.begin &&
        node.expression.begin <= localPos && localPos < node.expression.end) {
      IdeRoutineSqlNode out;
      out.origin = node.origin;
      out.expression = node.expression;
      if (node.selectInto) out.intoRange = node.selectInto->origin;
      else if (node.firebirdReturningInto) out.intoRange = node.firebirdReturningInto->origin;
      return out;
    }
  }
  return std::nullopt;
}

void blankIdeSqlNodeIntoClause(std::string &sql, const IdeRoutineSqlNode &node) {
  if (!node.intoRange) return;
  const auto into = *node.intoRange;
  if (into.begin < node.expression.begin || into.end > node.expression.end) return;
  for (auto pos = into.begin; pos < into.end; ++pos) {
    const std::size_t idx = pos - node.expression.begin;
    if (idx < sql.size() && sql[idx] != '\n' && sql[idx] != '\r') sql[idx] = ' ';
  }
}

bool isIdeRoutineWritePosition(const RoutineCompilation &rc,
                               std::size_t pos,
                               IdeRoutineSymbolId targetSym,
                               bool &outNeedsCursorFetchIntoCheck) {
  outNeedsCursorFetchIntoCheck = false;
  for (const auto &entry : rc.model.nodes) {
    const auto &node = entry.syntax;
    if (targetSym && node.kind == ProceduralKind::Assign && node.target == targetSym &&
        pos >= node.origin.begin && pos < node.expression.begin)
      return true;
    if (targetSym && node.kind == ProceduralKind::QueryForSource && node.target == targetSym &&
        pos >= node.origin.begin && (node.expression.begin == 0 || pos < node.expression.begin))
      return true;
    if (node.selectInto && bridgeRangeContainsPos(node.selectInto->origin, pos)) return true;
    if (node.firebirdReturningInto && bridgeRangeContainsPos(node.firebirdReturningInto->origin, pos)) return true;
    if (targetSym && node.kind == ProceduralKind::CursorFetch && node.cursor &&
        bridgeRangeContainsPos(node.cursor->origin, pos)) {
      outNeedsCursorFetchIntoCheck = true;
    }
  }
  return false;
}

IdeOracleScopeLocalTypes inspectIdeOracleScopeLocalTypes(const RoutineCompilation &rc,
                                                         IdeRoutineScopeId scope,
                                                         std::size_t cursorByte,
                                                         std::size_t replacementBegin) {
  IdeOracleScopeLocalTypes out;
  if (scope >= rc.model.scopes.size()) return out;
  const auto &ast = rc.model;
  const auto &block = ast.scopes[scope];
  for (auto id : block.oracleRefCursorTypes) {
    const auto &type = ast.oracleRefCursorTypes[id];
    if (type.origin.end > replacementBegin) continue;
    out.types.push_back({IdeOracleLocalTypeEntry::Kind::RefCursor,
                         type.name,
                         type.origin,
                         static_cast<bool>(type.result)});
  }
  for (auto id : block.oracleRecordTypes) {
    const auto &type = ast.oracleRecordTypes[id];
    if (type.origin.end > replacementBegin) continue;
    out.types.push_back({IdeOracleLocalTypeEntry::Kind::Record,
                         type.name,
                         type.origin,
                         false});
  }
  for (auto id : block.oracleCollectionTypes) {
    const auto &type = ast.oracleCollectionTypes.at(id);
    if (type.origin.end > replacementBegin) continue;
    out.types.push_back({IdeOracleLocalTypeEntry::Kind::Collection,
                         type.name,
                         type.origin,
                         false});
  }
  for (auto id : block.symbols) {
    const auto &symbol = rc.model.symbols[id];
    if (routineSymbolVisible(symbol, cursorByte)) out.shadowNames.push_back(symbol.name);
  }
  for (auto id : block.cursors) {
    const auto &cur = rc.model.cursors[id];
    if (cur.origin.end <= replacementBegin) out.shadowNames.push_back(cur.name);
  }
  return out;
}

IdeRoutineScopeCursorsResult inspectIdeRoutineScopeCursors(const RoutineCompilation &rc,
                                                           IdeRoutineScopeId scope,
                                                           std::size_t cursorByte,
                                                           bool includeOracleVariables) {
  IdeRoutineScopeCursorsResult out;
  if (scope >= rc.model.scopes.size()) return out;
  const auto &ast = rc.model;
  out.scopeLabel = ast.scopes[scope].label;
  for (auto id : ast.scopes[scope].cursors) {
    const auto &cur = rc.model.cursors[id];
    out.entries.push_back({cur.name, cur.origin, cur.firebirdImplicit, false, false});
  }
  if (includeOracleVariables) {
    for (auto id : ast.scopes[scope].symbols) {
      const auto &sym = rc.model.symbols[id];
      if (!routineSymbolVisible(sym, cursorByte)) continue;
      if (!oracleRefcursor(sym)) continue;
      const bool strong = sym.oracleRefCursorType &&
                          ast.oracleRefCursorTypes[sym.oracleRefCursorType].result;
      out.entries.push_back({sym.name, sym.origin, false, true, strong});
    }
  }
  return out;
}

IdeRoutineSymbolFacts inspectIdeRoutineSymbolFacts(const RoutineCompilation &rc,
                                                   IdeRoutineSymbolId id,
                                                   std::size_t cursorByte,
                                                   DialectProfile profile) {
  IdeRoutineSymbolFacts f;
  if (id >= rc.model.symbols.size()) return f;
  const auto &ast = rc.model;
  const auto &symbol = rc.model.symbols[id];
  f.visibleInSql = sqlRoutineSymbolVisible(ast, symbol);
  f.visibleAtCursor = routineSymbolVisible(symbol, cursorByte);
  f.isMySqlTriggerRow = isMySqlTriggerRow(ast, id);
  f.isPostgresTriggerRow = isPostgresTriggerRow(ast, symbol);
  f.isDamengTriggerRow = rc.model.decl.damengTrigger && symbol.kind == SymbolKind::Implicit &&
                         !symbol.name.empty() && symbol.name.front() == ':';
  f.isOracleRefCursor = oracleRefcursor(symbol);
  f.isPostgresRefCursor = postgresRefcursor(symbol);
  f.isWritable = routineSymbolWritable(profile, symbol);
  f.scopeLabel = routineSymbolLabel(ast, symbol);
  return f;
}

void forEachIdePostgresParameterOrdinal(
    const RoutineCompilation &rc,
    const std::function<void(std::size_t ordinal, IdeRoutineSymbolId id)> &visit) {
  forEachPostgresParameter(rc.model, visit);
}

std::optional<OracleCollectionKind> resolveIdeOracleCollectionKind(
    const RoutineCompilation &rc,
    IdeRoutineSymbolId id,
    std::function<bool(const std::vector<std::string> &)> isSystemVarray) {
  if (id >= rc.model.symbols.size()) return std::nullopt;
  const auto *base = &rc.model.symbols[id];
  while (!base->oracleCollectionType && base->typeSource && base->typeSourceFields.empty())
    base = &rc.model.symbols.at(base->typeSource);
  if (base->oracleCollectionType) {
    const auto &type = rc.model.oracleCollectionTypes.at(base->oracleCollectionType);
    if (type.index) return OracleCollectionKind::AssociativeArray;
    if (type.varrayLimit) return OracleCollectionKind::Varray;
    return OracleCollectionKind::NestedTable;
  }
  if (isSystemVarray && isSystemVarray(base->type.name))
    return OracleCollectionKind::Varray;
  return std::nullopt;
}

bool ideRoutineIsMessagesOnly(const RoutineCompilation &rc) {
  const auto &nodes = rc.model.nodes;
  return rc.ok() && rc.model.rootBody && std::all_of(nodes.begin() + 1, nodes.end(),
      [](const auto &node) {
        return node.syntax.kind == ProceduralKind::Block || node.syntax.kind == ProceduralKind::If ||
               node.syntax.kind == ProceduralKind::TsqlPrint;
      });
}

bool ideRoutineIsPostgresStringOrPlPgSql(const RoutineCompilation &rc) {
  return !rc.model.decl.edbSpl &&
         (rc.model.decl.isPlPgSqlBody ||
          rc.model.postgresBody == PostgresRoutineBody::SqlString);
}

bool ideRoutineHasSqlServerTrigger(const RoutineCompilation &rc) {
  return rc.model.sqlServerTrigger && !rc.model.sqlServerTrigger->relation.empty();
}

std::shared_ptr<const TableDefinition> ideRoutineSqlServerTriggerSubject(const RoutineCompilation &rc) {
  return ideRoutineHasSqlServerTrigger(rc) ? rc.model.decl.sqlServerTriggerSubjectTable : nullptr;
}

std::optional<IdeRoutineSymbolId> ideRoutineMySqlTriggerRow(const RoutineCompilation &rc, bool isNew) {
  if (!rc.model.mySqlTrigger) return std::nullopt;
  return isNew ? rc.model.mySqlTrigger->newRow : rc.model.mySqlTrigger->oldRow;
}

IdeRoutineScopeId ideRoutineVisibleScopeAt(const RoutineCompilation &rc, std::size_t cursor) {
  if (rc.model.scopes.size() < 2) return 0;
  IdeRoutineScopeId scope = 0;
  for (const auto &s : rc.model.scopes) {
    if (s.id && s.origin.begin <= cursor &&
        (s.origin.end <= s.origin.begin || s.origin.end >= cursor)) {
      if (!scope || s.origin.begin >= rc.model.scopes[scope].origin.begin) scope = s.id;
    }
  }
  return scope;
}

const ModelExpression &unwrapIdeNamedArgument(const ModelStatement &query, ExprId id) {
  const auto &argument = query.expressions.at(id);
  return argument.kind == ExprKind::NamedArgument
             ? query.expressions.at(argument.operands.front())
             : argument;
}

} // namespace quesail::sql::compiler
