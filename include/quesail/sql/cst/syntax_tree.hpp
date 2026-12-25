// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace quesail::sql::cst {

class GreenNodeCache;
struct GreenCacheStats;

/**
 * Lossless Concrete Syntax Tree (CST) node and trivia kinds.
 * Every byte of the original SQL buffer (whitespace, newlines, comments,
 * literals, delimiters, and invalid/unparsed spans) is represented without loss.
 */
enum class SyntaxKind {
  // Trivia leaves (not standalone CST nodes; attached to tokens as leading/trailing trivia)
  WhitespaceTrivia,
  NewlineTrivia,
  LineCommentTrivia,
  BlockCommentTrivia,
  OpaqueTrivia,

  // Token leaves
  Token,
  Semicolon,
  EndOfFile,

  // Top-level structure
  Script,
  Statement,

  // Statement specialization wrappers
  WithClause,
  CteDefinition,
  SelectClause,
  FromClause,
  JoinClause,
  WhereClause,
  GroupByClause,
  HavingClause,
  WindowClause,
  OrderByClause,
  LimitClause,
  ReturningClause,
  SetOperationClause,
  InsertClause,
  UpdateClause,
  DeleteClause,
  MergeClause,
  CreateClause,
  AlterClause,
  DropClause,
  BeginEndBlock,
  ParenthesizedGroup,
  SubqueryExpression,

  // Expression-level CST nodes
  SelectItemList,
  SelectItem,
  FunctionCall,
  ArgumentList,
  CaseExpression,
  BinaryExpression,
  UnaryExpression,
  QualifiedName,
  OverClause,

  // DDL / DML structural CST nodes
  ColumnDefList,
  ColumnDef,
  ConstraintDef,
  InsertColumnList,
  ValuesClause,
  SetClause,
  Assignment,
  CreateTableClause,
  PartitionClause,
  StorageClause,
  IndexDef,
  AlterAction,
  ViewClause,
  TriggerClause,
  PackageSpec,

  // Routine / Procedural CST nodes
  RoutineHeader,
  ParameterList,
  DeclareSection,
  IfStatement,
  LoopStatement,
  ExceptionBlock,
  CursorDecl,
  PackageBody,

  // Wave 1 frozen universal dialect, command, expression/type, and routine nodes
  DialectClause,
  DialectStatement,
  TruncateClause,
  TransactionClause,
  ConflictClause,
  MergeActionClause,
  OptionClause,
  TypeSpec,
  CastExpression,
  LiteralExpression,
  VarDecl,
  ReturnStatement,
  AssignStatement,
  CallStatement,
  EmbeddedSqlStatement,

  // Local error recovery node preserving unexpected/unclosed spans
  ErrorNode,

  // Zero-width placeholder inserted during resilient parsing (preserves byte losslessness)
  Missing
};

const char *syntaxKindName(SyntaxKind kind);

struct GreenTrivia {
  SyntaxKind kind = SyntaxKind::WhitespaceTrivia;
  std::string text;

  std::size_t widthBytes() const { return text.size(); }
};

struct GreenToken {
  SyntaxKind kind = SyntaxKind::Token;
  compiler::TokenKind tokenKind = compiler::TokenKind::Word;
  std::string text;
  std::string value;
  std::vector<GreenTrivia> leadingTrivia;
  std::vector<GreenTrivia> trailingTrivia;
  bool hasError = false;
  std::uint64_t contentHash = 0;
  std::uint32_t textSymbol = 0;
  std::uint32_t valueSymbol = 0;

  static std::shared_ptr<const GreenToken> make(
      SyntaxKind kind,
      compiler::TokenKind tokenKind,
      std::string text,
      std::string value,
      std::vector<GreenTrivia> leadingTrivia = {},
      std::vector<GreenTrivia> trailingTrivia = {},
      bool hasError = false,
      std::uint32_t textSymbol = 0,
      std::uint32_t valueSymbol = 0);

  std::size_t leadingWidthBytes() const;
  std::size_t trailingWidthBytes() const;
  std::size_t widthBytes() const;
  std::string toText() const;
  void appendText(std::string &out) const;
};

struct GreenNode : std::enable_shared_from_this<GreenNode> {
  using Child = std::variant<std::shared_ptr<const GreenToken>, std::shared_ptr<const GreenNode>>;

  SyntaxKind kind = SyntaxKind::Script;
  std::vector<Child> children;
  std::vector<compiler::Diagnostic> diagnostics; // Offset-relative to this node's start
  std::size_t widthBytes = 0;
  std::uint64_t contentHash = 0;
  bool hasErrors = false;
  bool endsWithSemicolon = false;
  bool cleanBoundary = true;

  static std::shared_ptr<const GreenNode> make(
      SyntaxKind kind,
      std::vector<Child> children,
      std::vector<compiler::Diagnostic> diagnostics = {},
      bool hasErrors = false,
      bool endsWithSemicolon = false,
      bool cleanBoundary = true);

  std::string toText() const;
  void appendText(std::string &out) const;
};

struct RedNode : std::enable_shared_from_this<RedNode> {
  std::shared_ptr<const GreenNode> green;
  std::shared_ptr<const GreenToken> token;
  std::shared_ptr<const RedNode> parent;
  std::size_t offset = 0;

  static std::shared_ptr<const RedNode> makeRoot(std::shared_ptr<const GreenNode> root);

  SyntaxKind kind() const;
  std::size_t widthBytes() const;
  compiler::SourceRange fullRange() const;
  compiler::SourceRange textRange() const;
  bool isToken() const { return token != nullptr; }
  bool containsError() const;

  std::vector<std::shared_ptr<const RedNode>> children() const;
  std::shared_ptr<const RedNode> parentNode() const { return parent; }
  std::string toText() const;

  std::shared_ptr<const RedNode> deepestNodeAt(std::size_t byteOffset) const;
  std::shared_ptr<const RedNode> deepestTokenAt(std::size_t byteOffset) const;
};

struct CstParseResult {
  std::shared_ptr<const GreenNode> green;
  std::vector<compiler::Diagnostic> diagnostics;

  std::shared_ptr<const RedNode> redRoot() const {
    return green ? RedNode::makeRoot(green) : nullptr;
  }
};

/**
 * Parses raw SQL text into a completely lossless Green CST and diagnostics.
 * Invariant: result.green->toText() == source for every dialect and input.
 */
CstParseResult parseSqlCst(compiler::Dialect dialect,
                           std::string_view source,
                           compiler::LanguageOptions options = {});

CstParseResult parseSqlCst(compiler::Dialect dialect,
                           std::string_view source,
                           compiler::LanguageOptions options,
                           GreenNodeCache *cache,
                           bool preferMainParserEvents = false);

struct CstFoldRegion {
  SyntaxKind kind = SyntaxKind::Statement;
  compiler::SourceRange range;
  std::string placeholder = "...";
};

struct CstBreadcrumb {
  SyntaxKind kind = SyntaxKind::Statement;
  compiler::SourceRange range;
  std::string label;
};

std::vector<CstFoldRegion> computeCstFoldRegions(const RedNode &root, std::string_view source);
std::vector<CstBreadcrumb> computeCstBreadcrumbs(const RedNode &root,
                                                 std::size_t byteOffset,
                                                 std::string_view source);
std::vector<compiler::SourceRange> computeCstSelectionChain(const RedNode &root,
                                                          compiler::SourceRange selection);

struct TextChange {
  compiler::SourceRange range;
  std::string replacement;
};

struct IncrementalCstStats {
  std::size_t totalStatements = 0;
  std::size_t reusedSubtrees = 0;
  std::size_t reparsedSubtrees = 0;
  std::size_t reusedInnerBlocks = 0;
  std::size_t reparsedInnerBlocks = 0;
};

/**
 * Stateful sub-statement incremental CST session.
 * Maintains an immutable GreenNode root and splices unaffected prefix/suffix
 * Statement subtrees on each edit, falling back cleanly whenever a delimiter,
 * comment, quote, or block boundary spills across statement borders.
 */
class IncrementalCstSession {
public:
  explicit IncrementalCstSession(compiler::Dialect dialect,
                                 std::string initialSql = {},
                                 compiler::LanguageOptions options = {},
                                 bool preferMainParserEvents = false);

  void setPreferMainParserEvents(bool enabled);
  bool preferMainParserEvents() const noexcept { return preferMainParserEvents_; }

  void reset(std::string sql);
  IncrementalCstStats applyEdit(const TextChange &change);

  const std::string &text() const { return text_; }
  std::shared_ptr<const GreenNode> greenRoot() const { return green_; }
  std::shared_ptr<const RedNode> redRoot() const { return RedNode::makeRoot(green_); }
  const std::vector<compiler::Diagnostic> &diagnostics() const { return diagnostics_; }
  const IncrementalCstStats &lastStats() const { return stats_; }
  GreenCacheStats cacheStats() const;

private:
  compiler::Dialect dialect_;
  compiler::LanguageOptions options_;
  bool preferMainParserEvents_ = false;
  std::shared_ptr<GreenNodeCache> cache_;
  std::string text_;
  std::shared_ptr<const GreenNode> green_;
  std::vector<compiler::Diagnostic> diagnostics_;
  IncrementalCstStats stats_;
};

} // namespace quesail::sql::cst
