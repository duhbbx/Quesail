// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct ProceduralLoweringNote {
  std::string feature;
  std::string code;
  std::string summary;
  bool requiresRuntimeExtension = false;
};

struct ProceduralDeepLoweringResult {
  bool ok = false;
  std::string loweredSql;
  std::vector<ProceduralLoweringNote> notes;
  std::vector<RvsdgStateAudit> audits;
  bool handledAutonomousTx = false;
  bool handledRowtypeOrBulk = false;
  bool handledPackageState = false;
  bool mappedErrorCodes = false;
};

/**
 * Deep semantic lowering layered on convertProceduralViaRvsdg for enterprise
 * procedural migration constructs: PRAGMA AUTONOMOUS_TRANSACTION, %ROWTYPE /
 * %TYPE / BULK COLLECT INTO, package session state variables, and ORA-xxxx <->
 * SQLSTATE / MySQL / SQL Server error code mappings.
 */
ProceduralDeepLoweringResult lowerProceduralDeepSemantics(
    DialectProfile source,
    DialectProfile target,
    std::string_view sql);

} // namespace quesail::sql::compiler
