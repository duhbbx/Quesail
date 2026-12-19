#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

// Returns true when both profiles belong to the 5-dialect procedural migration matrix:
// Oracle, Dameng (Oracle + SqlExtension::Dameng), PostgreSQL, MySQL family, SQL Server.
bool supportsProceduralPortableConversion(DialectProfile source, DialectProfile target);

// Detects whether tokens starting at `cursor` begin a CREATE [OR REPLACE | OR ALTER]
// PROCEDURE | FUNCTION | TRIGGER statement (skipping leading modifiers like DEFINER).
bool isProceduralDdlStart(const std::vector<Token> &tokens, std::size_t cursor);

// Computes the end byte offset of a procedural DDL statement when strict routine parsing
// could not determine the boundary (handles BEGIN..END nesting, $$ dollar-quotes,
// Oracle trailing '/', and SQL Server batch separators).
std::size_t findProceduralPortableEnd(DialectProfile source,
                                      const std::string &normalized,
                                      const std::vector<Token> &tokens,
                                      std::size_t cursor,
                                      std::optional<std::size_t> nextBatch);

// Best-effort / portable cross-dialect converter for procedural DDL across
// Oracle, Dameng, PostgreSQL, MySQL, and SQL Server.
// Returns false if mode == ConversionMode::Strict, dialects are outside the matrix,
// or the input is not a recognized procedural DDL statement.
bool tryConvertProceduralPortable(DialectProfile source,
                                  DialectProfile target,
                                  const std::string &sql,
                                  const ConversionOptions &options,
                                  ConversionResult &out);

namespace procedural_portable_detail {

enum class ProcFamily { Unsupported, Oracle, Dameng, PostgreSQL, MySQL, SQLServer };

struct FidelityTracker {
  std::vector<FidelityEntry> entries;
  std::vector<std::string> notes;
  void add(FidelityLevel level, std::string category, std::string src, std::string dst, std::string detail);
};

struct ExceptionHandlerItem {
  std::string condition;
  std::string body;
};

bool isOracleLike(ProcFamily f);
char toUpperChar(char c);
char toLowerChar(char c);
std::string upperStr(std::string_view sv);
std::string trim(std::string_view sv);
bool startsWithNoCase(std::string_view haystack, std::size_t pos, std::string_view needle);
bool isIdentChar(char c);
bool isWordBoundaryAfter(std::string_view s, std::size_t pos);
bool matchKeywordAt(std::string_view s, std::size_t pos, std::string_view kw);
std::size_t skipWsAndComments(std::string_view s, std::size_t pos);
std::size_t skipProtectedSpan(std::string_view s, std::size_t pos, bool allowDollarQuote);
std::size_t findMatchingParen(std::string_view s, std::size_t openPos);
std::string readQualifiedIdent(std::string_view s, std::size_t &pos);
std::vector<std::string> splitTopLevelArgs(std::string_view s);
std::string rewriteOutsideStrings(
    std::string_view src,
    const std::function<std::optional<std::string>(std::string_view, std::size_t, std::size_t &)> &replacer,
    bool allowDollarQuote = false);

// Construct-level rewrites implemented in procedural_portable_transforms.cpp
std::size_t findStatementSemi(std::string_view s, std::size_t pos);
std::string mapDataTypes(std::string_view text, ProcFamily target);
std::string rewriteTriggerRefs(std::string_view text, ProcFamily source, ProcFamily target, FidelityTracker &ft);
std::string mapExceptionName(std::string_view rawName, ProcFamily target);
std::string rewriteErrorRaising(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft);
std::string rewriteDiagnosticsAndRowcount(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft);
std::string rewriteDynamicSql(std::string_view body, ProcFamily source, ProcFamily target, FidelityTracker &ft);
std::string rewriteCursorForLoops(std::string_view body, ProcFamily target, std::string &extraDecls, FidelityTracker &ft);
bool splitExceptionBlock(std::string_view body, std::string &mainOut, std::vector<ExceptionHandlerItem> &handlers);
std::string rewriteControlFlowSyntax(std::string_view body, ProcFamily target);
std::string rewriteAssignments(std::string_view body, ProcFamily target);
bool extractMySqlHandlers(std::string &declSection, std::string &bodySection, std::vector<ExceptionHandlerItem> &out);
bool extractTsqlTryCatch(std::string_view body, std::string &tryBodyOut, std::string &catchBodyOut);

// Deepened cross-dialect transforms implemented in procedural_advanced_transforms.cpp
struct CursorContext {
  std::vector<std::string> declaredCursors;
  std::string mysqlCursorDecls;
  std::string mysqlCursorHandlers;
  std::string mysqlDoneVarDecls;
};

bool isPackageDdlText(std::string_view sql);
bool convertPackagePortable(DialectProfile source,
                            DialectProfile target,
                            ProcFamily srcFam,
                            ProcFamily dstFam,
                            const std::string &sql,
                            const ConversionOptions &options,
                            ConversionResult &out);
void extractAndRewriteCursorDecls(std::string &declSection,
                                  ProcFamily source,
                                  ProcFamily target,
                                  CursorContext &ctx,
                                  FidelityTracker &ft);
std::string rewriteCursorForNamedLoops(std::string_view body,
                                       ProcFamily target,
                                       CursorContext &ctx,
                                       std::string &extraDecls,
                                       FidelityTracker &ft);
std::string rewriteCursorOperationsAndAttrs(std::string_view body,
                                            ProcFamily source,
                                            ProcFamily target,
                                            CursorContext &ctx,
                                            FidelityTracker &ft);
std::string rewriteExceptionInspection(std::string_view body,
                                       ProcFamily source,
                                       ProcFamily target,
                                       FidelityTracker &ft);
std::string mapExceptionConditionList(std::string_view rawCond,
                                      ProcFamily target,
                                      FidelityTracker &ft);
std::string rewriteDynamicSqlAdvanced(std::string_view body,
                                      ProcFamily source,
                                      ProcFamily target,
                                      FidelityTracker &ft);
std::string rewriteTriggerPredicates(std::string_view text,
                                     ProcFamily source,
                                     ProcFamily target,
                                     FidelityTracker &ft);
void recordTriggerCompatibilityWarnings(const std::string &triggerTiming,
                                        const std::string &triggerEvents,
                                        bool forEachRow,
                                        ProcFamily source,
                                        ProcFamily target,
                                        std::string &extraHeaderComment,
                                        FidelityTracker &ft);
void rewriteTransactionBoundaries(std::string &declSection,
                                  std::string &bodySection,
                                  ProcFamily source,
                                  ProcFamily target,
                                  bool isTrigger,
                                  bool isFunction,
                                  FidelityTracker &ft);
std::string rewriteLoopExitAndWhile(std::string_view body, ProcFamily target, FidelityTracker &ft);

} // namespace procedural_portable_detail
} // namespace quesail::sql::compiler
