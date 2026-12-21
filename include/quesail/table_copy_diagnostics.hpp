#pragma once

#include "quesail/table_design.hpp"

#include <QString>
#include <QStringList>

namespace quesail {

QStringList explainCatalogTableCopyBlockers(DatabaseKind driver, const TableDefinition &base);
QString formatCatalogTableCopyBlockerError(DatabaseKind driver, const TableDefinition &base,
                                           bool db2DumpHint = false);

} // namespace quesail
