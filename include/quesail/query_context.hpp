#pragma once
#include "database.hpp"
namespace quesail {
QString postgresSchemaSearchPathSql(DatabaseKind driver, const QString& schema);
// Apply only to this worker-owned query connection, before a user transaction.
void applyQuerySchema(Database&,const ConnectionProfile&,const QString&,const Cancellation&);

struct SessionContextState {
    QString database;
    QString schema;
};
struct SessionContextDrift {
    bool databaseChanged = false;
    bool schemaChanged = false;
    QString summary;
    bool hasDrift() const { return databaseChanged || schemaChanged; }
};
SessionContextDrift detectSessionContextDrift(const SessionContextState &expected,
                                              const SessionContextState &actual,
                                              DatabaseKind kind = DatabaseKind::Unknown);
}
