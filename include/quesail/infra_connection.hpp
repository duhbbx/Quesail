#pragma once

#include "catalog.hpp"
#include "types.hpp"

namespace quesail {

QueryOutcome testInfraConnection(const ConnectionProfile &profile, const Cancellation &cancel = {});
CatalogResult loadInfraCatalog(const ConnectionProfile &profile, const CatalogNode &node,
                               const Cancellation &cancel = {});

} // namespace quesail
