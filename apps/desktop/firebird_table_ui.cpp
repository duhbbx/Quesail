// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_table_ui.hpp"
#include "quesail/column_type_spec.hpp"

QStringList firebirdTableColumnTypeChoices(const QStringList &userDomains) {
    QStringList out = quesail::commonColumnTypes(quesail::DatabaseKind::Firebird);
    for (const QString &domain : userDomains) {
        const QString trimmed = domain.trimmed();
        if (!trimmed.isEmpty() && !out.contains(trimmed, Qt::CaseInsensitive))
            out << trimmed;
    }
    return out;
}
