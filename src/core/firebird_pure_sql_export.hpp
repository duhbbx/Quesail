#pragma once

#include "quesail/database.hpp"
#include "quesail/firebird_schema_export.hpp"

#include <QByteArray>

namespace quesail {

QByteArray extractFirebirdPureSqlSchema(Database &db,
                                        const ConnectionProfile &profile,
                                        const TaskContext &task);

} // namespace quesail
