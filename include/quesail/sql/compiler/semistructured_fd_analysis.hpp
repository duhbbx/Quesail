// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct SemiStructuredPathField {
  std::string rootColumn;
  std::vector<std::string> pathSegments;
  ValueType inferredType = ValueType::Unknown;
  bool nullable = true;
  std::string sourceHint;
};

struct SemiStructuredIssue {
  std::string code;
  std::string message;
  std::string rootColumn;
  std::string path;
  bool isError = false;
};

struct SemiStructuredAnalysisResult {
  std::vector<SemiStructuredPathField> inferredSchema;
  std::vector<SemiStructuredIssue> issues;
};

SemiStructuredAnalysisResult analyzeSemiStructuredPaths(
    DialectProfile profile,
    std::string_view sql,
    const CatalogSnapshot *catalog = nullptr);

enum class JoinFanoutKind {
  OneToOne,
  ManyToOne,
  OneToMany,
  ManyToMany,
  Unknown
};

struct FunctionalDepReport {
  bool onlyFullGroupByValid = true;
  std::vector<std::string> groupByViolations;
  bool outerJoinDowngradableToInner = false;
  std::vector<std::string> nullRejectingPredicates;
  JoinFanoutKind joinFanout = JoinFanoutKind::Unknown;
  std::vector<std::string> provenUniqueOutputColumns;
  std::vector<std::string> fdExplanations;
};

FunctionalDepReport analyzeFunctionalDependencies(
    DialectProfile profile,
    std::string_view sql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx = {});

const char *joinFanoutKindName(JoinFanoutKind kind) noexcept;

} // namespace quesail::sql::compiler
