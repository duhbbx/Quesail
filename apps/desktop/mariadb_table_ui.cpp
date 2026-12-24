// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mariadb_table_ui.hpp"
#include "quesail/column_type_spec.hpp"

QStringList mariaDbTableColumnTypeChoices() {
    return quesail::commonColumnTypes(quesail::DatabaseKind::MariaDB);
}
