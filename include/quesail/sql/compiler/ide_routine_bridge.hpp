// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/model_ir.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct RoutineCompilation;
struct ProceduralSymbol;
struct ProceduralCursor;

using IdeRoutineScopeId = std::uint32_t;
using IdeRoutineSymbolId = std::uint32_t;
using IdeRoutineCursorId = std::uint32_t;

// Read-only facade keeping quesail_sql_ide decoupled from RoutineModel and ProceduralAstNode.

struct IdeRoutineHeaderMeta {
  bool anonymousBlock = false;
  bool isTrigger = false;
  bool isPackageBody = false;
  bool isMySqlEvent = false;
  bool isFunction = false;
  bool isDamengTrigger = false;
  bool isFirebirdModule = false;
  const char *headerKeyword = "PROCEDURE";
  std::vector<std::string> nameParts;
  std::string packageSchema;
  std::string packageName;
  std::size_t originEnd = 0;
  std::size_t scriptEnd = 0;
  IdeRoutineScopeId packageBodyScope = 0;
  std::uint32_t mySqlTriggerEventMask = 0;
};

IdeRoutineHeaderMeta inspectIdeRoutineHeader(const RoutineCompilation &rc);

std::size_t ideRoutineSymbolCount(const RoutineCompilation &rc);
const ProceduralSymbol *ideRoutineSymbolAt(const RoutineCompilation &rc, IdeRoutineSymbolId id);
std::size_t ideRoutineCursorCount(const RoutineCompilation &rc);
const ProceduralCursor *ideRoutineCursorAt(const RoutineCompilation &rc, IdeRoutineCursorId id);
std::size_t ideRoutineScopeCount(const RoutineCompilation &rc);
IdeRoutineScopeId ideRoutineScopeParent(const RoutineCompilation &rc, IdeRoutineScopeId scope);
SourceRange ideRoutineScopeOrigin(const RoutineCompilation &rc, IdeRoutineScopeId scope);
std::string ideRoutineScopeLabel(const RoutineCompilation &rc, IdeRoutineScopeId scope);
const std::vector<IdeRoutineSymbolId> *ideRoutineScopeSymbols(const RoutineCompilation &rc,
                                                              IdeRoutineScopeId scope);
const std::vector<IdeRoutineCursorId> *ideRoutineScopeCursors(const RoutineCompilation &rc,
                                                              IdeRoutineScopeId scope);

bool ideRoutineSymbolVisibleAt(const RoutineCompilation &rc,
                               IdeRoutineScopeId nodeScope,
                               std::string_view name,
                               IdeRoutineSymbolId &outId);
bool ideRoutineCursorVisibleAt(const RoutineCompilation &rc,
                               IdeRoutineScopeId nodeScope,
                               std::string_view name,
                               IdeRoutineCursorId &outId);
IdeRoutineScopeId ideRoutineScopeAtOffset(const RoutineCompilation &rc,
                                          std::size_t localOffset);

struct IdeRoutinePackageMember {
  std::string name;
  bool isFunction = false;
  IdeRoutineScopeId scope = 0;
  SourceRange header{};
  SourceRange origin{};
  std::vector<IdeRoutineSymbolId> parameters;
  std::string resultTypeText;
  std::string signature;
};

std::vector<IdeRoutinePackageMember> collectIdeRoutinePackageMembers(
    const RoutineCompilation &rc, std::string_view routineText);
std::optional<IdeRoutinePackageMember> findIdeRoutinePackageMember(
    const RoutineCompilation &rc, std::string_view name, std::string_view routineText = {});
std::optional<IdeRoutinePackageMember> findIdeRoutinePackageMemberForScope(
    const RoutineCompilation &rc, IdeRoutineScopeId scope);

struct IdeRoutineSqlNode {
  SourceRange origin{};
  SourceRange expression{};
  std::optional<SourceRange> intoRange;
};

std::optional<IdeRoutineSqlNode> findIdeEnclosingSqlNode(const RoutineCompilation &rc,
                                                         std::size_t localPos);
void blankIdeSqlNodeIntoClause(std::string &sql, const IdeRoutineSqlNode &node);
bool isIdeRoutineWritePosition(const RoutineCompilation &rc,
                               std::size_t pos,
                               IdeRoutineSymbolId targetSym,
                               bool &outNeedsCursorFetchIntoCheck);

// --- Completion helpers ---

struct IdeOracleLocalTypeEntry {
  enum class Kind : std::uint8_t { RefCursor, Record, Collection };
  Kind kind = Kind::Record;
  std::string name;
  SourceRange origin{};
  bool isStrongRefCursor = false;
};

struct IdeOracleScopeLocalTypes {
  std::vector<IdeOracleLocalTypeEntry> types;
  std::vector<std::string> shadowNames;
};

IdeOracleScopeLocalTypes inspectIdeOracleScopeLocalTypes(const RoutineCompilation &rc,
                                                         IdeRoutineScopeId scope,
                                                         std::size_t cursorByte,
                                                         std::size_t replacementBegin);

struct IdeRoutineCursorEntry {
  std::string name;
  SourceRange origin{};
  bool firebirdImplicit = false;
  bool isOracleRefCursorVar = false;
  bool isStrongOracleRefCursor = false;
};

struct IdeRoutineScopeCursorsResult {
  std::string scopeLabel;
  std::vector<IdeRoutineCursorEntry> entries;
};

IdeRoutineScopeCursorsResult inspectIdeRoutineScopeCursors(const RoutineCompilation &rc,
                                                           IdeRoutineScopeId scope,
                                                           std::size_t cursorByte,
                                                           bool includeOracleVariables);

struct IdeRoutineSymbolFacts {
  bool visibleInSql = false;
  bool visibleAtCursor = false;
  bool isMySqlTriggerRow = false;
  bool isPostgresTriggerRow = false;
  bool isDamengTriggerRow = false;
  bool isOracleRefCursor = false;
  bool isPostgresRefCursor = false;
  bool isWritable = false;
  std::string scopeLabel;
};

IdeRoutineSymbolFacts inspectIdeRoutineSymbolFacts(const RoutineCompilation &rc,
                                                   IdeRoutineSymbolId id,
                                                   std::size_t cursorByte,
                                                   DialectProfile profile);

void forEachIdePostgresParameterOrdinal(
    const RoutineCompilation &rc,
    const std::function<void(std::size_t ordinal, IdeRoutineSymbolId id)> &visit);

std::optional<OracleCollectionKind> resolveIdeOracleCollectionKind(
    const RoutineCompilation &rc,
    IdeRoutineSymbolId id,
    std::function<bool(const std::vector<std::string> &)> isSystemVarray);

bool ideRoutineIsMessagesOnly(const RoutineCompilation &rc);
bool ideRoutineIsPostgresStringOrPlPgSql(const RoutineCompilation &rc);
bool ideRoutineHasSqlServerTrigger(const RoutineCompilation &rc);
std::shared_ptr<const TableDefinition> ideRoutineSqlServerTriggerSubject(const RoutineCompilation &rc);
std::optional<IdeRoutineSymbolId> ideRoutineMySqlTriggerRow(const RoutineCompilation &rc, bool isNew);
IdeRoutineScopeId ideRoutineVisibleScopeAt(const RoutineCompilation &rc, std::size_t cursor);
const ModelExpression &unwrapIdeNamedArgument(const ModelStatement &query, ExprId id);

} // namespace quesail::sql::compiler
