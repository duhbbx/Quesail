// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "source_design.hpp"
namespace quesail {
CatalogResult loadDatabendRoutines(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
SourceDefinition readDatabendRoutine(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString databendRoutineTemplate(const CatalogNode&);
QString databendRoutineDropSql(const CatalogNode&);
QString databendRoutineCallSql(const SourceDefinition&);
QString rewriteDatabendRoutine(const QString&, const CatalogNode&);
SourceDesignResult applyDatabendRoutine(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                       const QString&, bool, const Cancellation&);
}
