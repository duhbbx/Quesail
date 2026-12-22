// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/metadata_cache.hpp"
#include <optional>

namespace quesail {

std::optional<MetadataSnapshot> collectSystemMetadata(Database &db,
                                                      const ConnectionProfile &p,
                                                      const QString &schema,
                                                      const Cancellation &cancel);

} // namespace quesail
