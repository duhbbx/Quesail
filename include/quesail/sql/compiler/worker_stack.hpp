// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

namespace quesail::sql::compiler {
// Qt workers can receive a 512 KiB stack on macOS. Recursive SQL parsing and
// lowering need room for their bounded syntax depth on every Qt worker.
inline constexpr unsigned workerStackBytes = 8 * 1024 * 1024;
}
