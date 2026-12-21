#include "completion_test_common.hpp"

int main() {
  try {
    sqlServerRoutinePrefixes();
    sqlServerDatabaseSelection();
    sqlServerDeclaredVariableSpelling();
    completionCallBoundaries();
    sqlServerInlineTableFunctions();
    mysqlQuotedSessionVariables();
    routineBlockEdits();
    mysqlRoutineCompletionScopes();
    fullTextColumnScopes();
    wideColumnPrefixes();
    truncatedCatalogPrefixes();
    incompleteCteScopes();
    relationQualifierBoundaries();
    catalogIdentifierRoundTrips();
    highGoSchemaCompletions();
    oracleCrossSchemaCompletion();
    sameNameJoinCompletions();
    dashedRelationCompletion();
    caseSensitiveRelationCompletion();
    caseAndDerivedScopes();
    mergedJoinReferences();
    outputNameDeclarations();
    mysqlOutputAliasScopes();
    postgresRoutineAttributeCompletion();
    quotedExpressionCompletion();
    explicitAliasColumnCompletion();
    catalogIdentifierDelimiters();
    clickHouseLambdaCompletion();
    clickHouseWithCompletion();
    sqlServerModuleOwnerEdits();
    schemaCallQualifierEdits();
    oracleCallQualifierEdits();
    incompleteUpdateTargets();
    joinedUpdateTargets();
    showCreateTargets();
    expressionQualifierEdits();
    bindingCaseCompletion();
    unfinishedPredicateCteScopes();
    spannerTableCompletions();
    olapViewNameCompletion();
    recursiveMemberCompletion();
    statementSnippetBoundaries();
    identifierInitials();
    groupingExpansion();
    derivedColumnComments();
    projectionExpansion();
    sqlServerDeclarationCompletion();
    sqlServerConversionCompletion();
    sqlServerPhysicalTemporaryNames();
    mySqlConversionCompletion();
    interSystemsPredicateCompletion();
    automaticAliasCompletion();
    replacementAndAliasSites();
    correlatedJoinTailCompletion();
    incompleteQueryScopes();
    runCompletionSuitePart03();
    runCompletionSuitePart04();
    runCompletionSuitePart05();
    runCompletionSuitePart06();
    runCompletionSuitePart07();
    runCompletionSuitePart08();
    runCompletionSuitePart09();
  } catch (const std::exception &e) {
    std::cerr << "FAIL completion: " << e.what() << '\n';
    return 1;
  }
}
