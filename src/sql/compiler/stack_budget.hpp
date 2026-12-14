#pragma once

namespace quesail::sql::compiler::detail {
// SQL depth alone does not bound stack use. Both parsing and IR lowering
// can run on workers with less stack space than the main thread.
bool lowCompilerStack() noexcept;
} // namespace quesail::sql::compiler::detail
