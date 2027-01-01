// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_assessment.hpp"

namespace quesail {

class Database;

namespace migration_detail {

TargetSchemaInspection inspectTargetSchemaWithDb(Database &db,
                                                 const ConnectionProfile &target,
                                                 const QString &schema,
                                                 const Cancellation &cancel = cancellation());

} // namespace migration_detail
} // namespace quesail
