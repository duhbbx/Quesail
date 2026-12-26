// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

using ProceduralSymbolId = std::uint32_t;

enum class RoutineDefinitionAction {
  Create,
  CreateOrReplace,
  CreateOrAlter,
  Alter,
  Recreate
};

struct RoutineDeclMeta {
  RoutineDefinitionAction action = RoutineDefinitionAction::Create;
  SqlExtension extension = SqlExtension::None;
  std::vector<std::string> name;
  std::size_t scriptEnd = 0;
  std::vector<ProceduralSymbolId> parameters;
  bool function = false;
  bool ifNotExists = false;
  bool anonymousBlock = false;
  bool edbSpl = false;
  bool damengTrigger = false;
  bool sqlServerInlineTable = false;
  bool isTriggerOrEvent = false;
  bool isTrigger = false;
  bool isMySqlEvent = false;
  bool isFirebirdModule = false;
  bool isPlPgSqlBody = false;
  bool isSqlBody = false;
  bool hasSqlServerTrigger = false;
  bool hasDamengEncryption = false;
  bool hasDamengCalculate = false;
  bool hasDefiner = false;
  bool isSecurityDefiner = false;
  bool isSqlServerSchemaBound = false;
  bool isServerScopedSqlServerTrigger = false;
  bool hasFirebirdOutputs = false;
  bool isFirebirdRelationTrigger = false;
  bool hasSqlServerTriggerEvents = false;
  std::vector<std::string> mySqlTriggerTarget;
  std::vector<std::string> mySqlEventRenameTo;
  std::vector<std::string> damengTriggerRelation;
  std::shared_ptr<const TableDefinition> sqlServerTriggerSubjectTable;
  BasicTypeSpec<std::vector<std::string>> resultType;
};

} // namespace quesail::sql::compiler
