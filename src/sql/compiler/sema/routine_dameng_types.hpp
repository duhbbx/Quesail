// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <functional>

namespace quesail::sql::compiler {

class CatalogSnapshot;
struct Diagnostic;
struct NameResolutionContext;
struct RoutineCompilation;

// Validates declared types/base classes inside Dameng PL/SQL routines,
// packages, and triggers against built-in types, local TYPE declarations,
// enclosing/catalog packages, and catalog user-defined types when a complete
// catalog snapshot is available.
void validateDamengRoutineDeclaredTypes(
    const RoutineCompilation &out,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    bool completionAt,
    const std::function<void(Diagnostic)> &report);

} // namespace quesail::sql::compiler
