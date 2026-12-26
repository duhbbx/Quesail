// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/language_options.hpp"
#include <string_view>

namespace quesail::sql::cst {
class CstEventStream;
} // namespace quesail::sql::cst

namespace quesail::sql::compiler {

/**
 * Pratt / TDOP binding power descriptor for an infix or prefix operator.
 */
struct PrattBindingPower {
  int lbp = -1;
  int rbp = -1;
  bool rightAssoc = false;
  std::string_view canonicalOp;

  constexpr bool valid() const noexcept { return lbp >= 0; }
};

/**
 * Dynamic session-level SQL flags that alter operator binding power at parse time.
 */
struct PrattSessionFlags {
  bool pipesAsConcat = false;
  bool ansiQuotes = false;

  static PrattSessionFlags fromOptions(const LanguageOptions &options) noexcept {
    PrattSessionFlags flags;
    flags.pipesAsConcat = options.mysqlPipesAsConcat;
    flags.ansiQuotes = options.mysqlAnsiQuotes;
    return flags;
  }
};

/**
 * Table-driven infix operator binding power lookup parameterized by
 * (DialectProfile, PrattSessionFlags).
 */
PrattBindingPower lookupInfixBindingPower(DialectProfile profile,
                                          PrattSessionFlags flags,
                                          std::string_view opUpper) noexcept;

/**
 * Table-driven prefix operator binding power lookup parameterized by
 * DialectProfile. Returns -1 when opUpper is not a recognized prefix operator.
 */
int lookupPrefixBindingPower(DialectProfile profile,
                             std::string_view opUpper) noexcept;

/**
 * Returns the active thread-local expression CST event sink, if any.
 * Avoids modifying parser.hpp when attaching event-driven expression emission.
 */
cst::CstEventStream *currentExprEventSink() noexcept;

/**
 * RAII guard installing a thread-local CstEventStream for expression emission.
 */
class ScopedExprEventSink {
public:
  explicit ScopedExprEventSink(cst::CstEventStream *sink) noexcept;
  ~ScopedExprEventSink();
  ScopedExprEventSink(const ScopedExprEventSink &) = delete;
  ScopedExprEventSink &operator=(const ScopedExprEventSink &) = delete;

private:
  cst::CstEventStream *previous_ = nullptr;
};

} // namespace quesail::sql::compiler
