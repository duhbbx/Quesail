// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class ConversionChangeKind {
  Qualifier, Type, NullOrdering, Pagination, TableShorthand, DerivedValues,
  CteSyntax, WindowExclusion, SymmetricBounds, DateLiteral, OneRowSource,
  UpdateTarget, DdlCommit, RoutineBody, AggregateFilter, GroupingQuantifier,
  WindowNullTreatment, WindowValuePosition, WindowDeclaration, CopyOption,
  NullSafeComparison, GroupingAlias, GroupingPosition, GroupingAll, SequenceCache, DeleteTarget,
  InspectionSyntax, ReplicationTerminology, IntegerSeries, DistinctSelection, LegacyInsertDelayed, TriggerCallbackSyntax,
  TrimSyntax, ArrayUnnest, WideCount, ConditionalExpression
};

struct ConversionChange {
  ConversionChangeKind kind;
  std::size_t statement; // One-based script statement number.
  SourceRange origin;
  std::string before, after;
};

enum class FidelityLevel {
  Exact,
  SemanticallyEquivalent,
  Approximate,
  ManualReviewRequired,
  Unsupported
};

struct FidelityEntry {
  FidelityLevel level = FidelityLevel::Exact;
  std::size_t statement = 0;
  std::string category;
  std::string sourceConstruct;
  std::string targetConstruct;
  std::string detail;
  SourceRange range{};
};

struct ConversionFidelityReport {
  FidelityLevel overall = FidelityLevel::Exact;
  std::size_t exactCount = 0;
  std::size_t equivalentCount = 0;
  std::size_t approximateCount = 0;
  std::size_t manualReviewCount = 0;
  std::size_t unsupportedCount = 0;
  std::vector<FidelityEntry> entries;
  std::string summary() const;
};

} // namespace quesail::sql::compiler
