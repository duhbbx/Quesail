// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include <memory>

namespace quesail {

std::unique_ptr<Database> connectMemcached(const ConnectionProfile &profile);

} // namespace quesail
