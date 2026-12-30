// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/optimizer/colored_egraph.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct DialectIdiomaticProfile {
  compiler::DialectProfile target{};
  RelDialectCostModel costModel;
  bool preferJoinOverCorrelatedSubquery = true;
  bool preferQualifyForTopN = false;
  bool supportsNullsFirstLast = true;
  bool supportsFullOuterJoin = true;
  bool supportsDistinctOn = false;
  std::string profileNotes;
};

struct MultiDialectExtractionEntry {
  compiler::DialectProfile target{};
  double bestCost = 0.0;
  std::size_t eClassesExplored = 0;
  std::size_t selectedNodes = 0;
  std::string sql;
  std::vector<std::string> idiomNotes;
  bool usedColoredEGraph = false;
};

struct MultiDialectExtractionReport {
  bool ok = false;
  std::size_t sharedBaseClasses = 0;
  std::size_t totalColoredNodes = 0;
  std::vector<MultiDialectExtractionEntry> targets;
  std::string error;
};

DialectIdiomaticProfile dialectIdiomaticProfile(compiler::DialectProfile target);

/**
 * Single-graph multi-dialect cost-driven SQL extractor over ColoredRelEGraph.
 * Saturates a shared relational E-Graph once across all target dialect colors
 * and extracts each target's lowest-cost idiomatic SQL plan.
 */
MultiDialectExtractionReport extractBestSqlAcrossDialects(
    compiler::DialectProfile source,
    std::string_view sql,
    const std::vector<compiler::DialectProfile> &targets,
    const compiler::CatalogSnapshot *catalog = nullptr,
    const compiler::NameResolutionContext &ctx = {});

} // namespace quesail::sql::optimizer
