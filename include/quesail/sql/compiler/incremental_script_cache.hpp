// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct IncrementalScriptStats {
  std::size_t totalStatements = 0;
  std::size_t reusedStatements = 0;
  std::size_t analyzedStatements = 0;
};

struct IncrementalScriptResult {
  ScriptCheckResult result;
  IncrementalScriptStats stats;
};

// Statement-level incremental script analyzer caching ScriptContext snapshots
// after each clean top-level statement. Editing statement N reuses snapshots
// 0..N-2 and only re-analyzes statements from N-1 onward.
class IncrementalScriptSession {
public:
  IncrementalScriptSession() = default;
  ~IncrementalScriptSession() = default;
  IncrementalScriptSession(const IncrementalScriptSession &) = delete;
  IncrementalScriptSession &operator=(const IncrementalScriptSession &) = delete;

  void clear() noexcept;

  IncrementalScriptResult analyze(Dialect dialect,
                                  std::string_view source,
                                  LanguageOptions options = {},
                                  const CatalogSnapshot *catalog = nullptr,
                                  NameResolutionContext names = {});

  std::size_t cachedStatementCount() const noexcept { return entries_.size(); }

private:
  struct CachedStatementEntry {
    std::uint64_t hash = 0;
    std::string text;
    std::vector<Diagnostic> diagnostics;
    std::unique_ptr<ScriptContext> snapshot;
  };

  std::uint64_t sessionKey_ = 0;
  Dialect cachedDialect_ = Dialect::PostgreSQL;
  const CatalogSnapshot *cachedCatalog_ = nullptr;
  std::vector<CachedStatementEntry> entries_;
};

} // namespace quesail::sql::compiler
