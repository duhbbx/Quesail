// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "catalog.hpp"

namespace quesail {
QString sqlServerCascadePreview(const ConnectionProfile&, const CatalogNode&);
QStringList sqlServerCascadeStatements(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void executeSqlServerCascade(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
