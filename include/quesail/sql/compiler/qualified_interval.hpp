// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/types.hpp"
#include <array>
#include <string_view>

namespace quesail::sql::compiler {
struct DialectProfile;
struct IntervalSpec;
struct ModelExpression;

// Oracle and DM use a single sign over all components. Keep subsecond
// precision separate, since nine digits of days cannot fit in int64 nanos.
struct QualifiedInterval {
  // Storage fields after expanding Oracle shorthand. The IR keeps the
  // original literal qualifier for diagnostics and same-dialect printing.
  IntervalField leading = IntervalField::None, trailing = IntervalField::None;
  std::array<int, 7> components{}; // year, month, day, hour, minute, second, nanosecond
  std::string_view error;
  bool exact = false;
};
std::string validateDamengInterval(const IntervalSpec &);
SqlType damengIntervalType(const IntervalSpec &, bool literal);
QualifiedInterval inspectQualifiedInterval(DialectProfile, const IntervalSpec &, std::string_view);
// Fold and lower only when no server rounding or coercion is necessary.
std::optional<QualifiedInterval> exactQualifiedInterval(DialectProfile, const ModelExpression &);
} // namespace quesail::sql::compiler
