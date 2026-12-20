// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "types.hpp"

namespace quesail {

QueryOutcome testInfraConnection(const ConnectionProfile &profile, const Cancellation &cancel = {});
CatalogResult loadInfraCatalog(const ConnectionProfile &profile, const CatalogNode &node,
                               const Cancellation &cancel = {});

} // namespace quesail
