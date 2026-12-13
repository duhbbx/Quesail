#pragma once

#include <atomic>
#include <memory>

namespace quesail {

using Cancellation = std::shared_ptr<std::atomic_bool>;

inline Cancellation cancellation() {
    return std::make_shared<std::atomic_bool>(false);
}

} // namespace quesail
