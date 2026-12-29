#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/object_management.hpp"

namespace quesail {

bool populateFirebirdExtendedObjectDetails(Database &db,
                                           const ConnectionProfile &profile,
                                           const CatalogNode &node,
                                           const Cancellation &cancel,
                                           CatalogObjectDetails &details);

QString decodeFirebirdTriggerEvent(int type);
QString buildFirebirdSetStatisticsIndexSql(const QString &indexName);

} // namespace quesail
