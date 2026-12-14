#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace quesail {
void writeDamengSchemaSql(Database&, const QString& schema, QIODevice&, const TaskContext&);
QString exportDamengSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&);

struct DamengCliUserIdSpec {
    QString username;
    QString password; // transient runtime-only, never persisted
    QString host;
    int port = 5236;
};
struct DamengCliUserIdResult {
    bool valid = false;
    QString cliArgument;     // Never log this field
    QString redactedPreview; // Safe for UI and logs
    QString error;
};
DamengCliUserIdResult formatDamengDexpUserIdArg(const DamengCliUserIdSpec& spec);
}
