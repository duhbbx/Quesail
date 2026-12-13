#pragma once
#include "database.hpp"
namespace quesail {
QString postgresSchemaSearchPathSql(DatabaseKind driver, const QString& schema);
// Apply only to this worker-owned query connection, before a user transaction.
void applyQuerySchema(Database&,const ConnectionProfile&,const QString&,const Cancellation&);
}
