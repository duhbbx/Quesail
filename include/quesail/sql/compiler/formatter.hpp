// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "language_options.hpp"
#include <map>
namespace quesail::sql::compiler {
enum class KeywordCase { Preserve, Upper, Lower, Capitalize };
enum class ListLayout { Inline, Fit, Vertical };
enum class CommaPosition { Trailing, Leading };
enum class AssignmentAlignment { None, Equals, EqualsAndValues };
enum class LineEnding { Preserve, LF, CRLF };
enum class ClauseAlignment { Left, RiverRight };
enum class ClauseBodyStyle { SameLine, NewLineIndented };
enum class BooleanOperatorPosition { Leading, Trailing };
enum class CaseWhenIndent { Indented, SameColumn };
enum class CaseThenStyle { Auto, SameLine, NewLine, NewLineIndented };
enum class FormatOptionType { Bool, UInt, Enum };
enum class FormatOptionCategory { Basic, Lists, WrappingAndAlignment, Routines };
struct FormatStyle {
  unsigned indentWidth = 2, continuationIndentWidth = 2, tabWidth = 4,
           columnLimit = 100;
  bool useTabs = false, breakBeforeClauses = true, breakBeforeJoin = true,
       breakBeforeBooleanOperators = true, indentSubqueries = true,
       indentCaseBranches = true, spacesAroundOperators = true,
       spaceAfterComma = true, spacesInParentheses = false,
       alignAliases = false, alignTrailingComments = false,
       formatRoutineBodies = true, finalNewline = false, breakBeforeSemicolon = false;
  unsigned blankLinesBetweenStatements = 1, maxEmptyLines = 1,
           routineMaxEmptyLines = 0;
  KeywordCase keywordCase = KeywordCase::Upper;
  ListLayout selectList = ListLayout::Fit, insertColumns = ListLayout::Fit,
             valuesRows = ListLayout::Vertical,
             updateAssignments = ListLayout::Vertical,
             ddlColumns = ListLayout::Vertical, ddlOptions = ListLayout::Fit,
             routineParameters = ListLayout::Vertical,
             functionArguments = ListLayout::Fit;
  AssignmentAlignment assignmentAlignment = AssignmentAlignment::Equals;
  CommaPosition commaPosition = CommaPosition::Trailing;
  LineEnding lineEnding = LineEnding::Preserve;
  // Layer 2 fine-grained options (defaults preserve legacy Readable/Compact/Expanded output).
  KeywordCase functionCase = KeywordCase::Preserve;
  KeywordCase dataTypeCase = KeywordCase::Preserve;
  KeywordCase identifierCase = KeywordCase::Preserve;
  ClauseAlignment clauseAlignment = ClauseAlignment::Left;
  unsigned riverWidth = 0; // 0 = auto, 1..24
  ClauseBodyStyle clauseBodyStyle = ClauseBodyStyle::SameLine;
  BooleanOperatorPosition booleanOperatorPosition = BooleanOperatorPosition::Leading;
  bool breakBeforeJoinOn = false;
  bool indentJoin = false;
  bool breakBeforeSetOperator = true;
  unsigned blankLinesAroundSetOperator = 0; // 0..2
  bool alignDdlColumns = false;
  unsigned shortStatementSingleLineLimit = 0; // 0 = off, else 20..240
  bool spaceBeforeFunctionParen = false;
  bool breakAfterOpeningParen = false;
  bool breakBeforeClosingParen = false;
  bool respectFormatDirectives = true;
  // Phase 2 semantic layout options (defaults preserve prior outputs).
  bool alignCaseWhen = false;
  CaseWhenIndent caseWhenIndent = CaseWhenIndent::Indented;
  CaseThenStyle caseThenStyle = CaseThenStyle::Auto;
  bool breakWindowClauses = false;
  unsigned inListItemsPerLine = 0; // 0 = off, 1..20
  bool alignDeclareVariables = false;
  bool breakBooleanGroups = false;
};
enum class CodeStringStyle { QuotedConcat, TripleQuoteBlock, BacktickTemplate };
std::string formatSqlAsCodeString(std::string_view sql, CodeStringStyle style);
struct FormatPresetInfo {
  std::string id;
  std::string displayName;
  std::string description;
};
const std::vector<FormatPresetInfo> &formatPresets();
struct FormatOptionEnumValue {
  std::string value;
  std::string label;
};
struct FormatOptionDescriptor {
  std::string key;
  std::string label;
  std::string tooltip;
  FormatOptionType type = FormatOptionType::Bool;
  FormatOptionCategory category = FormatOptionCategory::Basic;
  unsigned minVal = 0;
  unsigned maxVal = 0;
  std::vector<FormatOptionEnumValue> enumValues;
};
const std::vector<FormatOptionDescriptor> &formatStyleSchema();
FormatStyle
formatPreset(std::string_view name); // Readable / Compact / Expanded / River / Navicat / DataGrip / PgFormatter / OneLine
struct FormatStyleParseResult {
  FormatStyle style;
  std::vector<std::string> warnings;
  std::map<std::string, std::string> dialectOverrides;
};
FormatStyleParseResult parseFormatStyleConfig(std::string_view config,
                                              FormatStyle base = {},
                                              bool strict = false);
FormatStyle parseFormatStyle(std::string_view config, FormatStyle base = {});
std::string dumpFormatStyle(const FormatStyle &);
std::string dumpFormatStyleJson(const FormatStyle &style);
struct LayeredFormatConfig {
  FormatStyle base;
  std::map<std::string, std::string> dialectOverrideConfigs;
  bool discoverProjectFile = true;
};
std::optional<std::string> findProjectFormatConfig(std::string_view scriptOrDirPath);
FormatStyle resolveFormatStyle(Dialect dialect,
                               const LayeredFormatConfig &cfg,
                               std::string_view scriptPath = {},
                               std::vector<std::string> *warningsOut = nullptr);
FormatStyle resolveFormatStyleForUri(Dialect dialect,
                                     const FormatStyle &base,
                                     std::string_view fileUri);
struct FormatOptions {
  LanguageOptions language;
  std::size_t maxOutputBytes = 8 * 1024 * 1024, maxVisits = 1000000;
  std::function<bool()> shouldStop;
  // Editor drafts only. Never manufacture a closing token or cross a terminator.
  bool allowIncompleteParentheses = false;
  // Best-effort lossless formatting for malformed/incomplete SQL statements.
  bool bestEffortOnSyntaxError = false;
};
struct FormatTokenMapping {
  SourceRange before, after;
};
struct FormatResult {
  std::string sql;
  std::vector<Diagnostic> diagnostics;
  std::vector<FormatTokenMapping> mapping;
  bool syntaxSupported = false;
  bool ok() const { return diagnostics.empty(); }
};
// Source-preserving layout, distinct from canonical IR generation. Unsupported
// grammar can still be laid out; token identities and literals are verified.
FormatResult formatSql(Dialect, std::string source,
                       const FormatStyle &style = {},
                       FormatOptions options = {});
FormatResult formatSqlRange(Dialect, std::string source, SourceRange range,
                            const FormatStyle &style = {},
                            FormatOptions options = {});
} // namespace quesail::sql::compiler
