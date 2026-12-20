// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace quesail {
QString exportCqlSchema(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                        const TaskContext&);
QString cqlCopyDefinition(const ConnectionProfile&, const CatalogNode&, const QString& ddl, const QString& target);
}
