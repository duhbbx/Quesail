// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/sql/compiler/model_ir.hpp"
#include <string_view>

namespace quesail::sql::compiler {
// Names from the operator catalog and normalized parser tokens are upper case.
constexpr bool extremumName(std::string_view name) {
  return name == "GREATEST" || name == "LEAST";
}

inline bool extremumName(DialectProfile profile, std::string_view name) {
  return extremumName(name) || (profile.dialect == Dialect::Oracle &&
      profile.extension == SqlExtension::Dameng && name == "GREAT");
}

enum class ExtremumNulls { Unspecified, Ignore, Propagate, NonNullOnly };

// Only profiles with verified semantics participate in portable rewrites.
// In particular, PostgreSQL extensions can have session-dependent NULL rules.
inline ExtremumNulls extremumNulls(DialectProfile profile) {
  // A DM profile does not tell us which compatibility settings are active.
  if (profile.dialect == Dialect::Oracle && profile.extension == SqlExtension::Dameng)
    return ExtremumNulls::NonNullOnly;
  if (profile.extension != SqlExtension::None) return ExtremumNulls::Unspecified;
  switch (profile.dialect) {
  case Dialect::Oracle:
  case Dialect::MySQL: return ExtremumNulls::Propagate;
  case Dialect::PostgreSQL:
  case Dialect::SQLServer: return ExtremumNulls::Ignore;
  default: return ExtremumNulls::Unspecified;
  }
}
struct IntegerExtremum {
  bool hasValue = false;
  bool resultIsNull = false;
  // Set only for a fully literal, non-NULL result. A column is never a
  // constant even if its data type is safe to translate.
  std::optional<std::int64_t> constant;
};

// Without a type table the proof accepts only literals. A converter can
// also retain bound integer columns if both profiles ignore NULLs.
std::optional<IntegerExtremum> integerExtremum(DialectProfile, const ModelStatement &, const ModelExpression &,
                                              const ModelProgram * = nullptr);
} // namespace quesail::sql::compiler
