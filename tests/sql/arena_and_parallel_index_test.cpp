// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/workspace_index.hpp"
#include "quesail/sql/cst/green_arena.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#define AP_REQUIRE(cond)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      std::cerr << "AP_REQUIRE failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond << "\n";\
      std::exit(1);                                                                                \
    }                                                                                              \
  } while (0)

namespace {

using namespace quesail::sql;
using namespace quesail::sql::cst;
using compiler::Diagnostic;
using compiler::DiagnosticCode;
using compiler::DiagnosticSeverity;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::ParallelIndexBatchItem;
using compiler::SqlWorkspaceStubIndex;
using compiler::TextEdit;
using compiler::TokenKind;
using compiler::WorkspaceDocKind;
using compiler::WorkspaceImpactReport;
using compiler::WorkspaceRenamePlan;
using compiler::WorkspaceScanOptions;
using compiler::WorkspaceScanStats;

struct TempDirGuard {
  std::filesystem::path path;
  ~TempDirGuard() {
    if (!path.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    }
  }
};

std::filesystem::path makeUniqueTempDir(const char *prefix) {
  std::error_code ec;
  const auto base = std::filesystem::temp_directory_path(ec);
  AP_REQUIRE(!ec);
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  std::filesystem::path dir = base / (std::string(prefix) + "_" + std::to_string(stamp));
  std::filesystem::remove_all(dir, ec);
  ec.clear();
  std::filesystem::create_directories(dir, ec);
  AP_REQUIRE(!ec);
  return dir;
}

void writeFile(const std::filesystem::path &path, const std::string &content) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    AP_REQUIRE(!ec);
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  AP_REQUIRE(out.good());
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  AP_REQUIRE(out.good());
}

void assertTriviaEqual(const std::vector<GreenTrivia> &a, const std::vector<GreenTrivia> &b) {
  AP_REQUIRE(a.size() == b.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    AP_REQUIRE(a[i].kind == b[i].kind);
    AP_REQUIRE(a[i].text == b[i].text);
  }
}

void assertDiagnosticsEqual(const std::vector<Diagnostic> &a, const std::vector<Diagnostic> &b) {
  AP_REQUIRE(a.size() == b.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    AP_REQUIRE(a[i].code == b[i].code);
    AP_REQUIRE(a[i].range.begin == b[i].range.begin);
    AP_REQUIRE(a[i].range.end == b[i].range.end);
    AP_REQUIRE(a[i].message == b[i].message);
    AP_REQUIRE(a[i].expected == b[i].expected);
    AP_REQUIRE(a[i].found == b[i].found);
    AP_REQUIRE(a[i].severity == b[i].severity);
    AP_REQUIRE(a[i].ruleId == b[i].ruleId);
    AP_REQUIRE(a[i].related.size() == b[i].related.size());
    for (std::size_t r = 0; r < a[i].related.size(); ++r) {
      AP_REQUIRE(a[i].related[r].range.begin == b[i].related[r].range.begin);
      AP_REQUIRE(a[i].related[r].range.end == b[i].related[r].range.end);
      AP_REQUIRE(a[i].related[r].message == b[i].related[r].message);
    }
    AP_REQUIRE(a[i].quickFixes.size() == b[i].quickFixes.size());
    for (std::size_t q = 0; q < a[i].quickFixes.size(); ++q) {
      AP_REQUIRE(a[i].quickFixes[q].id == b[i].quickFixes[q].id);
      AP_REQUIRE(a[i].quickFixes[q].title == b[i].quickFixes[q].title);
      AP_REQUIRE(a[i].quickFixes[q].isPreferred == b[i].quickFixes[q].isPreferred);
      AP_REQUIRE(a[i].quickFixes[q].edits.size() == b[i].quickFixes[q].edits.size());
    }
  }
}

void assertTokensEqual(const GreenToken &a, const GreenToken &b) {
  AP_REQUIRE(a.kind == b.kind);
  AP_REQUIRE(a.tokenKind == b.tokenKind);
  AP_REQUIRE(a.text == b.text);
  AP_REQUIRE(a.value == b.value);
  AP_REQUIRE(a.hasError == b.hasError);
  AP_REQUIRE(a.contentHash == b.contentHash);
  AP_REQUIRE(a.textSymbol == b.textSymbol);
  AP_REQUIRE(a.valueSymbol == b.valueSymbol);
  assertTriviaEqual(a.leadingTrivia, b.leadingTrivia);
  assertTriviaEqual(a.trailingTrivia, b.trailingTrivia);
}

void assertNodesEqual(const GreenNode &a, const GreenNode &b) {
  AP_REQUIRE(a.kind == b.kind);
  AP_REQUIRE(a.widthBytes == b.widthBytes);
  AP_REQUIRE(a.contentHash == b.contentHash);
  AP_REQUIRE(a.hasErrors == b.hasErrors);
  AP_REQUIRE(a.endsWithSemicolon == b.endsWithSemicolon);
  AP_REQUIRE(a.cleanBoundary == b.cleanBoundary);
  assertDiagnosticsEqual(a.diagnostics, b.diagnostics);
  AP_REQUIRE(a.children.size() == b.children.size());

  for (std::size_t i = 0; i < a.children.size(); ++i) {
    const bool aIsTok = std::holds_alternative<std::shared_ptr<const GreenToken>>(a.children[i]);
    const bool bIsTok = std::holds_alternative<std::shared_ptr<const GreenToken>>(b.children[i]);
    AP_REQUIRE(aIsTok == bIsTok);
    if (aIsTok) {
      const auto &ta = std::get<std::shared_ptr<const GreenToken>>(a.children[i]);
      const auto &tb = std::get<std::shared_ptr<const GreenToken>>(b.children[i]);
      AP_REQUIRE(static_cast<bool>(ta) == static_cast<bool>(tb));
      if (ta) assertTokensEqual(*ta, *tb);
    } else {
      const auto &na = std::get<std::shared_ptr<const GreenNode>>(a.children[i]);
      const auto &nb = std::get<std::shared_ptr<const GreenNode>>(b.children[i]);
      AP_REQUIRE(static_cast<bool>(na) == static_cast<bool>(nb));
      if (na) assertNodesEqual(*na, *nb);
    }
  }
}

void testArenaLosslessAndRoundTrip() {
  static_assert(sizeof(FlatChildRef) == 4, "FlatChildRef must be 4 bytes");
  static_assert(sizeof(FlatTrivia) == 12, "FlatTrivia must be 12 bytes");
  static_assert(sizeof(FlatGreenToken) == 32, "FlatGreenToken must be 32 bytes");
  static_assert(sizeof(FlatGreenNode) == 32, "FlatGreenNode must be 32 bytes");

  struct Case {
    Dialect dialect;
    std::string sql;
  };
  const std::vector<Case> cases = {
      {Dialect::PostgreSQL, "SELECT id, name FROM users WHERE active = true ORDER BY id DESC;\n"},
      {Dialect::PostgreSQL,
       "-- Leading line comment\n"
       "/* Multi-line\n"
       "   block comment */\n"
       "WITH recent AS (\n"
       "  SELECT u.id, u.email -- inline\n"
       "  FROM public.users u\n"
       "  WHERE u.created_at >= '2026-01-01'\n"
       ")\n"
       "SELECT * FROM recent;\r\n"},
      {Dialect::MySQL,
       "SELECT `id`, '你好世界 🌍 café' AS greeting, \"Quoted\" AS label\n"
       "FROM `orders` WHERE `note` LIKE '%订单%'; -- UTF-8 注释\n"},
      {Dialect::PostgreSQL,
       "SELECT id, FROM users WHERE ((a = 1; /* unclosed block comment"},
      {Dialect::PostgreSQL, ""},
      {Dialect::PostgreSQL, "   \t\r\n-- only comments\n/* block */"},
  };

  GreenArena arena;
  AP_REQUIRE(arena.arenaToText(kInvalidArenaId).empty());
  AP_REQUIRE(arena.unpackGreenTree(kInvalidArenaId) == nullptr);

  for (const auto &c : cases) {
    const CstParseResult parsed = parseSqlCst(c.dialect, c.sql);
    AP_REQUIRE(parsed.green != nullptr);
    AP_REQUIRE(parsed.green->toText() == c.sql);

    arena.clear();
    const GreenArenaNodeId rootId = arena.packGreenTree(*parsed.green);
    AP_REQUIRE(rootId != kInvalidArenaId);
    AP_REQUIRE(arena.nodeCount() > 0U);
    AP_REQUIRE(arena.tokenCount() > 0U);

    // Byte-lossless reconstruction via arenaToText and appendArenaText.
    AP_REQUIRE(arena.arenaToText(rootId) == c.sql);
    std::string appended = "PREFIX:";
    arena.appendArenaText(rootId, appended);
    AP_REQUIRE(appended == std::string("PREFIX:") + c.sql);

    // Accessor sanity on root node.
    const FlatGreenNode &flatRoot = arena.node(rootId);
    AP_REQUIRE(flatRoot.syntaxKind() == parsed.green->kind);
    AP_REQUIRE(flatRoot.widthBytes == parsed.green->widthBytes);
    AP_REQUIRE(flatRoot.contentHash == parsed.green->contentHash);
    AP_REQUIRE(flatRoot.hasErrors() == parsed.green->hasErrors);
    AP_REQUIRE(flatRoot.endsWithSemicolon() == parsed.green->endsWithSemicolon);
    AP_REQUIRE(flatRoot.cleanBoundary() == parsed.green->cleanBoundary);
    AP_REQUIRE(arena.diagnosticsOf(flatRoot).size() == parsed.green->diagnostics.size());

    // Exact structural round-trip unpack.
    const auto unpacked = arena.unpackGreenTree(rootId);
    AP_REQUIRE(unpacked != nullptr);
    assertNodesEqual(*parsed.green, *unpacked);
    AP_REQUIRE(unpacked->toText() == c.sql);
  }

  // Explicitly verify sparse token symbols + diagnostic payload round-trip.
  Diagnostic diag;
  diag.code = DiagnosticCode::ExpectedToken;
  diag.range = {0, 5};
  diag.message = "Expected identifier after SELECT";
  diag.expected = "identifier";
  diag.found = "FROM";
  diag.severity = DiagnosticSeverity::Error;
  diag.ruleId = "SQL-E001";
  diag.related.push_back({{0, 6}, "Statement starts here"});
  diag.quickFixes.push_back({"fix-id", "Insert placeholder", true, {{{5, 5}, " 1"}}});

  auto tok = GreenToken::make(SyntaxKind::Token,
                              TokenKind::Identifier,
                              "\"col\"",
                              "col",
                              {GreenTrivia{SyntaxKind::WhitespaceTrivia, "  "}},
                              {GreenTrivia{SyntaxKind::LineCommentTrivia, "-- c\n"}},
                              /*hasError=*/true,
                              /*textSymbol=*/42U,
                              /*valueSymbol=*/7U);
  auto manualRoot = GreenNode::make(SyntaxKind::Statement,
                                    {tok},
                                    {diag},
                                    /*hasErrors=*/true,
                                    /*endsWithSemicolon=*/false,
                                    /*cleanBoundary=*/false);
  arena.clear();
  const GreenArenaNodeId manualId = arena.packGreenTree(*manualRoot);
  const auto manualUnpacked = arena.unpackGreenTree(manualId);
  AP_REQUIRE(manualUnpacked != nullptr);
  assertNodesEqual(*manualRoot, *manualUnpacked);
  AP_REQUIRE(arena.diagnosticCount() == 1U);
  AP_REQUIRE(arena.arenaToText(manualId) == manualRoot->toText());
}

void testArenaMemoryFootprint() {
  std::ostringstream sql;
  for (int i = 0; i < 500; ++i) {
    sql << "-- Query block " << i << " for arena footprint verification\n"
        << "SELECT o.id, o.customer_id, o.total_amount, c.display_name\n"
        << "FROM public.orders o INNER JOIN public.customers c ON c.id = o.customer_id\n"
        << "WHERE o.status = 'PAID' AND o.total_amount >= " << (i * 10 + 1) << ";\n";
  }
  const std::string script = sql.str();
  const CstParseResult parsed = parseSqlCst(Dialect::PostgreSQL, script);
  AP_REQUIRE(parsed.green != nullptr);
  AP_REQUIRE(parsed.green->toText() == script);

  GreenArena arena;
  const GreenArenaNodeId rootId = arena.packGreenTree(*parsed.green);
  AP_REQUIRE(arena.arenaToText(rootId) == script);

  const std::size_t arenaBytes = arena.arenaBytes();
  const std::size_t arenaCapBytes = arena.arenaCapacityBytes();
  const std::size_t heapBytes = estimateSharedPtrTreeBytes(*parsed.green);
  const double ratio =
      arenaBytes > 0U ? static_cast<double>(heapBytes) / static_cast<double>(arenaBytes) : 0.0;

  std::cout << "[GreenArena Footprint] scriptBytes=" << script.size()
            << " nodes=" << arena.nodeCount()
            << " tokens=" << arena.tokenCount()
            << " trivia=" << arena.triviaCount()
            << " uniqueStrings=" << arena.stringCount()
            << " stringBytes=" << arena.stringBytes()
            << " arenaBytes=" << arenaBytes
            << " arenaCapBytes=" << arenaCapBytes
            << " sharedPtrTreeBytes=" << heapBytes
            << " ratio=" << std::fixed << std::setprecision(2) << ratio << "x\n";

  AP_REQUIRE(heapBytes > 0U);
  AP_REQUIRE(arenaBytes > 0U);
  AP_REQUIRE(arenaBytes * 2U <= heapBytes);
}

void assertEditsEqual(const std::vector<TextEdit> &a, const std::vector<TextEdit> &b) {
  AP_REQUIRE(a.size() == b.size());
  for (std::size_t i = 0; i < a.size(); ++i) {
    AP_REQUIRE(a[i].range.begin == b[i].range.begin);
    AP_REQUIRE(a[i].range.end == b[i].range.end);
    AP_REQUIRE(a[i].replacement == b[i].replacement);
  }
}

void assertRenamePlanEqual(const WorkspaceRenamePlan &a, const WorkspaceRenamePlan &b) {
  AP_REQUIRE(a.ok == b.ok);
  AP_REQUIRE(a.error == b.error);
  AP_REQUIRE(a.oldName == b.oldName);
  AP_REQUIRE(a.newName == b.newName);
  AP_REQUIRE(a.totalReplacements == b.totalReplacements);
  AP_REQUIRE(a.conflicts == b.conflicts);
  AP_REQUIRE(a.fileEdits.size() == b.fileEdits.size());
  for (std::size_t i = 0; i < a.fileEdits.size(); ++i) {
    AP_REQUIRE(a.fileEdits[i].uri == b.fileEdits[i].uri);
    AP_REQUIRE(a.fileEdits[i].dialect == b.fileEdits[i].dialect);
    assertEditsEqual(a.fileEdits[i].edits, b.fileEdits[i].edits);
  }
}

void assertImpactEqual(const WorkspaceImpactReport &a, const WorkspaceImpactReport &b) {
  AP_REQUIRE(a.targetObject == b.targetObject);
  AP_REQUIRE(a.targetColumn == b.targetColumn);
  AP_REQUIRE(a.readCount == b.readCount);
  AP_REQUIRE(a.writeCount == b.writeCount);
  AP_REQUIRE(a.ddlCount == b.ddlCount);
  AP_REQUIRE(a.viewDependencyCount == b.viewDependencyCount);
  AP_REQUIRE(a.queryTabCount == b.queryTabCount);
  AP_REQUIRE(a.scriptFileCount == b.scriptFileCount);
  AP_REQUIRE(a.viewCount == b.viewCount);
  AP_REQUIRE(a.routineCount == b.routineCount);
  AP_REQUIRE(a.triggerCount == b.triggerCount);
  AP_REQUIRE(a.affectedUris == b.affectedUris);
  AP_REQUIRE(a.hits.size() == b.hits.size());
  for (std::size_t i = 0; i < a.hits.size(); ++i) {
    AP_REQUIRE(a.hits[i].uri == b.hits[i].uri);
    AP_REQUIRE(a.hits[i].docKind == b.hits[i].docKind);
    AP_REQUIRE(a.hits[i].role == b.hits[i].role);
    AP_REQUIRE(a.hits[i].range.begin == b.hits[i].range.begin);
    AP_REQUIRE(a.hits[i].range.end == b.hits[i].range.end);
    AP_REQUIRE(a.hits[i].objectName == b.hits[i].objectName);
    AP_REQUIRE(a.hits[i].columnName == b.hits[i].columnName);
    AP_REQUIRE(a.hits[i].quoted == b.hits[i].quoted);
  }
}

void testParallelWorkspaceIndexing() {
  TempDirGuard rootGuard{makeUniqueTempDir("quesail_par_idx_root")};
  TempDirGuard outsideGuard{makeUniqueTempDir("quesail_par_idx_outside")};

  constexpr std::size_t kFileCount = 64;
  for (std::size_t i = 0; i < kFileCount; ++i) {
    const std::filesystem::path subDir = rootGuard.path / ("bucket_" + std::to_string(i % 4));
    const std::string name = (i < 10 ? "q0" : "q") + std::to_string(i) + ".sql";
    std::ostringstream sql;
    if (i % 8 == 0) {
      sql << "UPDATE accounts SET balance = balance + " << (i + 1)
          << " WHERE id = " << (i + 100) << ";\n";
    } else if (i % 5 == 0) {
      sql << "INSERT INTO audit_log (account_id, amount) "
          << "SELECT a.id, a.balance FROM accounts a WHERE a.id = " << i << ";\n";
    } else {
      sql << "SELECT a.id, a.balance, a.owner_name "
          << "FROM accounts a WHERE a.balance > " << (i * 10) << " ORDER BY a.id;\n";
    }
    writeFile(subDir / name, sql.str());
  }

  // Create an outside file and try linking it inside root; symlink escape must be rejected.
  const std::filesystem::path outsideSql = outsideGuard.path / "secret_outside.sql";
  writeFile(outsideSql, "SELECT * FROM accounts WHERE id = 9999;\n");
  std::error_code symEc;
  std::filesystem::create_symlink(outsideSql, rootGuard.path / "escape_link.sql", symEc);
  // Ignore symEc if filesystem/OS forbids symlink creation.

  const LanguageOptions langOpts{};
  const WorkspaceScanOptions scanOpts{512, 512 * 1024, 8};

  SqlWorkspaceStubIndex idx1(512, 512 * 1024);
  const WorkspaceScanStats s1 =
      idx1.indexDirectoryParallel(rootGuard.path.string(), Dialect::PostgreSQL, langOpts, scanOpts, 1);

  SqlWorkspaceStubIndex idx4(512, 512 * 1024);
  const WorkspaceScanStats s4 =
      idx4.indexDirectoryParallel(rootGuard.path.string(), Dialect::PostgreSQL, langOpts, scanOpts, 4);

  AP_REQUIRE(s1.scannedFiles == kFileCount);
  AP_REQUIRE(s1.reparsedFiles == kFileCount);
  AP_REQUIRE(s1.cacheHitFiles == 0U);
  AP_REQUIRE(s4.scannedFiles == kFileCount);
  AP_REQUIRE(s4.reparsedFiles == kFileCount);
  AP_REQUIRE(s4.cacheHitFiles == 0U);
  AP_REQUIRE(idx1.documentCount() == kFileCount);
  AP_REQUIRE(idx4.documentCount() == kFileCount);

  const WorkspaceImpactReport imp1 = idx1.analyzeImpact("accounts");
  const WorkspaceImpactReport imp4 = idx4.analyzeImpact("accounts");
  AP_REQUIRE(imp1.hits.size() >= kFileCount);
  assertImpactEqual(imp1, imp4);

  const WorkspaceRenamePlan ren1 = idx1.computeWorkspaceRename("accounts", "ledger_accounts");
  const WorkspaceRenamePlan ren4 = idx4.computeWorkspaceRename("accounts", "ledger_accounts");
  AP_REQUIRE(ren1.ok);
  assertRenamePlanEqual(ren1, ren4);

  const WorkspaceRenamePlan col1 =
      idx1.computeWorkspaceColumnRename("accounts", "balance", "current_balance");
  const WorkspaceRenamePlan col4 =
      idx4.computeWorkspaceColumnRename("accounts", "balance", "current_balance");
  AP_REQUIRE(col1.ok);
  assertRenamePlanEqual(col1, col4);

  // Second parallel run on unchanged directory must report 100% cache hits.
  const WorkspaceScanStats s4Second =
      idx4.indexDirectoryParallel(rootGuard.path.string(), Dialect::PostgreSQL, langOpts, scanOpts, 4);
  AP_REQUIRE(s4Second.scannedFiles == kFileCount);
  AP_REQUIRE(s4Second.cacheHitFiles == kFileCount);
  AP_REQUIRE(s4Second.reparsedFiles == 0U);
  AP_REQUIRE(s4Second.removedFiles == 0U);

  // Also test upsertDocumentsParallel duplicate-URI last-wins and content-hash cache hits.
  std::vector<ParallelIndexBatchItem> batch;
  batch.push_back({"mem://dup.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                   "SELECT id FROM old_table;", langOpts, 0, 0});
  batch.push_back({"mem://dup.sql", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                   "SELECT id FROM new_table;", langOpts, 0, 0});
  batch.push_back({"", WorkspaceDocKind::QueryTab, Dialect::PostgreSQL,
                   "SELECT 1;", langOpts, 0, 0});
  const WorkspaceScanStats b1 = idx4.upsertDocumentsParallel(batch, 4);
  AP_REQUIRE(b1.scannedFiles == 1U);
  AP_REQUIRE(b1.reparsedFiles == 1U);
  AP_REQUIRE(b1.skippedFiles == 1U);
  AP_REQUIRE(idx4.findUsages("old_table").empty());
  AP_REQUIRE(idx4.findUsages("new_table").size() == 1U);

  const WorkspaceScanStats b2 = idx4.upsertDocumentsParallel(batch, 4);
  AP_REQUIRE(b2.scannedFiles == 1U);
  AP_REQUIRE(b2.cacheHitFiles == 1U);
  AP_REQUIRE(b2.reparsedFiles == 0U);

  std::cout << "[ParallelIndex] files=" << kFileCount
            << " accountsHits=" << imp1.hits.size()
            << " renameReplacements=" << ren1.totalReplacements
            << " colRenameReplacements=" << col1.totalReplacements
            << " secondRunCacheHits=" << s4Second.cacheHitFiles << "\n";
}

} // namespace

int main() {
  testArenaLosslessAndRoundTrip();
  testArenaMemoryFootprint();
  testParallelWorkspaceIndexing();
  std::cout << "arena_and_parallel_index_test: PASS\n";
  return 0;
}
