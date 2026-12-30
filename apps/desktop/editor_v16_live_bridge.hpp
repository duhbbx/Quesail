// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include <QString>
#include <cstddef>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::desktop {

struct DesktopAiGuardSummary {
  bool checked = false;
  bool valid = true;
  bool autoRepaired = false;
  QString repairedSql;
  QString badgeText;
};

void augmentDesktopCompletionsV16(
    sql::compiler::Dialect dialect,
    sql::compiler::SqlExtension extension,
    std::string_view utf8Sql,
    std::size_t byteCursor,
    const sql::compiler::CatalogSnapshot *catalog,
    const sql::compiler::NameResolutionContext &ctx,
    sql::compiler::CompletionResult &completed);

void augmentDesktopDiagnosticsV16(
    sql::compiler::Dialect dialect,
    sql::compiler::SqlExtension extension,
    std::string_view stmtSql,
    std::size_t absBegin,
    const sql::compiler::CatalogSnapshot *activeCatalog,
    const sql::compiler::NameResolutionContext &activeNames,
    const std::function<void(const sql::compiler::Diagnostic &, std::size_t, bool)> &appendDiag,
    std::vector<std::pair<std::size_t, sql::compiler::QuickFix>> &quickFixes);

std::vector<sql::compiler::SqlInlayHint> collectSemanticInlayHintsV16(
    sql::compiler::Dialect dialect,
    sql::compiler::SqlExtension extension,
    std::string_view utf8Sql,
    const sql::compiler::CatalogSnapshot *catalog,
    const sql::compiler::NameResolutionContext &ctx);

DesktopAiGuardSummary guardAiSqlBlockV16(
    sql::compiler::Dialect dialect,
    const QString &candidateSql);

} // namespace quesail::desktop
