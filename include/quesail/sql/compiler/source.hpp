// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct SourceRange {
  std::size_t begin = 0, end = 0;
};
struct SourcePosition {
  std::size_t line = 1, byteColumn = 1;
};
class SourceBuffer {
public:
  explicit SourceBuffer(std::string text, std::string name = "<input>");
  const std::string &text() const { return text_; }
  const std::string &name() const { return name_; }
  std::string_view slice(SourceRange range) const;
  SourcePosition position(std::size_t offset) const;

private:
  std::string text_, name_;
  std::vector<std::size_t> lines_;
};

// Stable diagnostic codes with half-open UTF-8 byte ranges. The editor adapter
// maps these to UTF-16 positions without coupling the compiler to Qt.
enum class DiagnosticCode {
  InvalidEncoding,
  LexicalError,
  ExpectedToken,
  UnsupportedSyntax,
  ResourceLimit,
  DuplicateAlias,
  UnknownTable,
  UnknownColumn,
  AmbiguousColumn,
  InvalidQueryShape,
  Stopped,
  UnknownRoutine,
  RoutineArgumentCount,
  RoutineArgumentName,
  CursorRuntime, PreparedRuntime, UnsupportedVersion, DynamicSqlRuntime, UnknownParameter
};
enum class DiagnosticSeverity { Error, Warning, Info, Hint };
struct DiagnosticRelated {
  SourceRange range;
  std::string message;
};
struct TextEdit {
  SourceRange range;
  std::string replacement;
};
struct QuickFix {
  std::string id;
  std::string title;
  bool isPreferred = false;
  std::vector<TextEdit> edits;
};
struct Diagnostic {
  DiagnosticCode code;
  SourceRange range;
  std::string message;
  // Optional syntax detail. Never retain a string literal's payload.
  std::string expected = {}, found = {};
  DiagnosticSeverity severity = DiagnosticSeverity::Error;
  std::string ruleId = {};
  std::vector<DiagnosticRelated> related = {};
  std::vector<QuickFix> quickFixes = {};
};
struct Limits {
  std::size_t sourceBytes = 4 * 1024 * 1024, tokens = 250000, nodes = 100000;
  std::size_t nesting = 128, statements = 200, diagnostics = 100;
  std::size_t queries = 1000, columnsPerQuery = 4096, inferredColumns = 32768;
  std::size_t groupingSets=256,groupingReferences=8192,types=8192;
};

enum class TokenKind {
  Word,
  Identifier,
  Number,
  String,
  BinaryLiteral,
  Parameter,
  Symbol,
  Comment,
  End,
  Variable,
  Window,
  AggregateFilter, // operands: [aggregate call, boolean predicate].
  Duration,
  AccessDateTime,
  IoTDbTreeDateTime,
  CqlUuid,
  YdbNumber,
  Db2zGigabytes
};
struct Token {
  TokenKind kind;
  SourceRange range;
  std::string value;
};

using IdentifierId = std::uint32_t;
using ExprId =
    std::uint32_t; // 0 is invalid; ASTContext owns all expression nodes.
using QueryId = std::uint32_t; // 1-based arena index, 0 means no nested query.

} // namespace quesail::sql::compiler
