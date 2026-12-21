// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_match.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/incremental.hpp"
#include <algorithm>
#include <cctype>
#include <iostream>
#include <stdexcept>
using namespace quesail::sql::compiler;

inline std::string &lastCompletionInputStorage() {
  static std::string s;
  return s;
}
#define lastCompletionInput (lastCompletionInputStorage())
inline void check(bool b, const std::string &s) {
  if (!b)
    throw std::runtime_error(s);
}
inline MemoryCatalog fixture() {
  MemoryCatalog c;
  c.tables.push_back({"app",
                      "public",
                      "users",
                      {{"id", ValueType::Integer},
                       {"name", ValueType::String},
                       {"DisplayName", ValueType::String}},
                      true,
                      true});
  c.tables.push_back({"app",
                      "public",
                      "orders",
                      {{"id", ValueType::Integer},
                       {"user_id", ValueType::Integer},
                       {"amount", ValueType::Decimal}},
                      true,
                      true});
  c.tables.push_back({"other",
                      "public",
                      "secret",
                      {{"password", ValueType::String}},
                      true,
                      true});
  c.routines.push_back({"app", "public", "calculate", 1, 2, false, false});
  c.routines.push_back({"app", "public", "process_order", 1, 1, true, false});
  return c;
}
inline MemoryCatalog extendedFixture() {
  auto c = fixture();
  c.objects = {
      {CatalogObjectKind::Index, "app", "public", "idx_users_name", "users", {}},
      {CatalogObjectKind::Sequence, "app", "public", "order_seq", {}, {}},
      {CatalogObjectKind::Trigger, "app", "public", "users_audit", "users", {}},
      {CatalogObjectKind::Type, "app", "public", "order_state", {}, {}},
      {CatalogObjectKind::Schema, "app", {}, "public", {}, {}},
      {CatalogObjectKind::Database, "", {}, "app", {}, {}},
      {CatalogObjectKind::Index, "other", "public", "secret_index", {}, {}}};
  auto materialized = c.tables.front();
  materialized.name = "users_summary";
  materialized.kind = ObjectKind::MaterializedView;
  c.tables.push_back(materialized);
  auto view = c.tables.front();
  view.name = "user_view";
  view.kind = ObjectKind::View;
  c.tables.push_back(view);
  return c;
}
inline CompletionResult complete(Dialect d, std::string s,
                          const CatalogSnapshot *c = nullptr,
                          const std::string &schema = "public") {
  lastCompletionInput = s;
  auto at = s.find('|');
  check(at != std::string::npos, "missing test cursor");
  s.erase(at, 1);
  return completeSql(d, s, at, c, {"app", schema, d});
}
inline const CompletionItem *find(const CompletionResult &r, const std::string &label,
                           CompletionKind kind) {
  for (const auto &i : r.items)
    if (i.label == label && i.kind == kind)
      return &i;
  return nullptr;
}
inline void expect(const CompletionResult &r, const std::string &label,
            CompletionKind kind) {
  check(find(r, label, kind),
        "missing " + label + " after " + lastCompletionInput + "; " +
            (r.diagnostics.empty() ? "" : r.diagnostics.front().message));
}

void postgresRoutineAttributeCompletion();
void quotedExpressionCompletion();
void explicitAliasColumnCompletion();
void catalogIdentifierDelimiters();
void clickHouseLambdaCompletion();
void clickHouseWithCompletion();
void sqlServerModuleOwnerEdits();
void schemaCallQualifierEdits();
void oracleCallQualifierEdits();
void incompleteUpdateTargets();
void joinedUpdateTargets();
void showCreateTargets();
void expressionQualifierEdits();
void bindingCaseCompletion();
void unfinishedPredicateCteScopes();
void spannerTableCompletions();
void olapViewNameCompletion();
void recursiveMemberCompletion();
void statementSnippetBoundaries();
void identifierInitials();
void groupingExpansion();
void derivedColumnComments();
void projectionExpansion();
void sqlServerDeclarationCompletion();
void sqlServerConversionCompletion();
void sqlServerPhysicalTemporaryNames();
void mySqlConversionCompletion();
void interSystemsPredicateCompletion();
void automaticAliasCompletion();
void replacementAndAliasSites();
void correlatedJoinTailCompletion();
void incompleteQueryScopes();
void truncatedCatalogPrefixes();
void fullTextColumnScopes();
void wideColumnPrefixes();
void incompleteCteScopes();
void relationQualifierBoundaries();
void catalogIdentifierRoundTrips();
void highGoSchemaCompletions();
void oracleCrossSchemaCompletion();
void sameNameJoinCompletions();
void dashedRelationCompletion();
void caseSensitiveRelationCompletion();
void caseAndDerivedScopes();
void mergedJoinReferences();
void outputNameDeclarations();
void mysqlOutputAliasScopes();
void sqlServerRoutinePrefixes();
void sqlServerDatabaseSelection();
void sqlServerDeclaredVariableSpelling();
void completionCallBoundaries();
void sqlServerInlineTableFunctions();
void mysqlQuotedSessionVariables();
void routineBlockEdits();
void mysqlRoutineCompletionScopes();
void runCompletionSuitePart03();
void runCompletionSuitePart04();
void runCompletionSuitePart05();
void runCompletionSuitePart06();
void runCompletionSuitePart07();
void runCompletionSuitePart08();
void runCompletionSuitePart09();
