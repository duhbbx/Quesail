#pragma once

#include "quesail/database.hpp"
#include "quesail/server_dashboard.hpp"

namespace quesail {

ServerDashboardSnapshot collectFirebirdServerDashboard(Database &db,
                                                       const ConnectionProfile &profile,
                                                       const QString &version,
                                                       double latencyMs,
                                                       qint64 nowUtcMs,
                                                       const Cancellation &cancel);

} // namespace quesail
