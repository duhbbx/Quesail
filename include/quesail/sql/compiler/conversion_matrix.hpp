// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class CanonicalFunction {
  Coalesce,
  CurrentTimestamp,
  CurrentDate,
  StringLength,
  Substring,
  StringPosition,
  Lower,
  Upper,
  Trim,
  LeftStr,
  RightStr,
  Replace,
  Concat,
  Ceiling,
  Floor,
  Mod,
  Abs,
  Power,
  Round,
  Random,
  DateTrunc,
  DateAdd,
  DateDiff,
  DateFormat,
  ExtractPart,
  ConcatWs,
  Ltrim,
  Rtrim,
  Lpad,
  Rpad,
  Reverse,
  Repeat,
  RegexpLike,
  RegexpReplace,
  NullIf,
  Greatest,
  Least,
  ConditionalIf,
  JsonExtract
};

struct CanonicalFunctionMapping {
  CanonicalFunction canonical = CanonicalFunction::Coalesce;
  std::string targetName;
  std::vector<std::size_t> argOrder;
  bool emitAsCaseWhen = false;
  bool emitAsKeyword = false;
  FidelityLevel fidelity = FidelityLevel::SemanticallyEquivalent;
  std::string note;
};

struct CanonicalFunctionDescriptor {
  CanonicalFunction canonical = CanonicalFunction::Coalesce;
  const char *canonicalName = "";
  std::size_t minArgs = 0;
  std::size_t maxArgs = 0;
};

std::optional<CanonicalFunctionMapping> lookupCanonicalFunctionMapping(
    DialectProfile source,
    DialectProfile target,
    std::string_view funcName,
    std::size_t arity);

std::vector<CanonicalFunctionDescriptor> listCanonicalFunctionMatrix();

std::string fidelityLevelName(FidelityLevel level);

} // namespace quesail::sql::compiler
