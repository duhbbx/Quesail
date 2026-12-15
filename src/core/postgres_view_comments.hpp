#pragma once

#include "table_design_internal.hpp"
#include <QHash>

namespace quesail::design {

inline bool supportsPostgresViewComments(DatabaseKind kind) {
    return usesPostgresCatalogDdl(kind) || usesPostgresJdbcBindings(kind);
}

// Empty comments in a diff mean removal. Never emit a reset for an
// unannotated field when exporting a new view.
inline QStringList postgresViewComments(const ConnectionProfile &profile,
                                        const TableDefinition &view,
                                        const TableDefinition *previous = nullptr) {
    if (!supportsPostgresViewComments(profile.driver)) return {};
    const QString relation = tableQualifiedName(profile, view.node);
    QStringList statements;
    const auto append = [&](const QString &target, const QString &value, const QString &old) {
        if (value != old)
            statements << "COMMENT ON " + target + " IS " +
                (value.isEmpty() ? QStringLiteral("NULL") : lit(value, profile.driver));
    };
    append("VIEW " + relation, view.comment, previous ? previous->comment : QString{});
    QHash<QString, QString> existing;
    if (previous)
        for (const auto &column : previous->columns)
            if (!column.comment.isEmpty()) existing.insert(column.name, column.comment);
    for (const auto &column : view.columns) {
        if (column.comment.isEmpty() && !existing.contains(column.name)) continue;
        append("COLUMN " + relation + "." + quoteIdentifier(column.name, profile.driver),
               column.comment, existing.value(column.name));
    }
    return statements;
}

} // namespace quesail::design
