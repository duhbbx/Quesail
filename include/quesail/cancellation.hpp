// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <atomic>
#include <memory>

namespace quesail {

using Cancellation = std::shared_ptr<std::atomic_bool>;

inline Cancellation cancellation() {
    return std::make_shared<std::atomic_bool>(false);
}

} // namespace quesail
