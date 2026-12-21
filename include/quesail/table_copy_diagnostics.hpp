#pragma once

#include "quesail/table_design.hpp"

#include <QString>
#include <QStringList>
#include <functional>

namespace quesail {

bool isCopyableDamengIdentityColumn(DatabaseKind driver, const TableColumn &column);
bool hasCopyableDamengIdentityColumn(DatabaseKind driver, const TableDefinition &schema);
struct DamengIdentityInsertGuard {
    std::function<void()> cleanup;
    ~DamengIdentityInsertGuard() { if (cleanup) cleanup(); }
};
DamengIdentityInsertGuard enableDamengIdentityInsert(
    Database &db, const ConnectionProfile &profile, const CatalogNode &destination,
    const TableDefinition &schema, const std::function<void(const QString &)> &exec);
QString extractDamengIdentityClause(const QString &rawSql, const QString &columnName);
void prepareDamengCopyDefinition(TableDefinition &base);
QStringList explainCatalogTableCopyBlockers(DatabaseKind driver, const TableDefinition &base);
QString formatCatalogTableCopyBlockerError(DatabaseKind driver, const TableDefinition &base,
                                           bool db2DumpHint = false);

} // namespace quesail
