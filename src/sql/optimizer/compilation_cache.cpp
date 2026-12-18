#include "quesail/sql/optimizer/compilation_cache.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

using compiler::CatalogSnapshot;
using compiler::Compilation;
using compiler::Diagnostic;
using compiler::Dialect;
using compiler::LanguageOptions;
using compiler::NameResolutionContext;
using compiler::SqlInlayHint;
using compiler::TokenKind;
using cst::GreenNode;
using cst::GreenToken;
using cst::SyntaxKind;

std::uint64_t fnv1aHashBytes(std::uint64_t seed, std::string_view bytes) {
  for (unsigned char b : bytes) {
    seed ^= b;
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::uint64_t fnv1aHashU64(std::uint64_t seed, std::uint64_t val) {
  for (int i = 0; i < 8; ++i) {
    seed ^= static_cast<unsigned char>((val >> (i * 8)) & 0xffU);
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::uint64_t computeOptionsHash(Dialect dialect,
                                 const LanguageOptions &lang,
                                 const NameResolutionContext &names,
                                 const LintOptions &lint,
                                 std::uint64_t featureFlags) {
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, featureFlags);
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(dialect));
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(lang.extension));
  h = fnv1aHashU64(h, lang.mysqlNoBackslashEscapes ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, lang.mysqlPipesAsConcat ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, lang.calciteExtensions ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, names.database.size());
  h = fnv1aHashBytes(h, names.database);
  h = fnv1aHashU64(h, names.schema.size());
  h = fnv1aHashBytes(h, names.schema);

  h = fnv1aHashU64(h, lint.enabled ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, lint.respectInlineSuppressions ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, lint.maxDiagnostics);

  std::vector<std::string> disabled(lint.disabledRules.begin(), lint.disabledRules.end());
  std::sort(disabled.begin(), disabled.end());
  h = fnv1aHashU64(h, disabled.size());
  for (const auto &r : disabled) {
    h = fnv1aHashU64(h, r.size());
    h = fnv1aHashBytes(h, r);
  }

  std::vector<std::pair<std::string, LintSeverity>> sev(
      lint.ruleSeverities.begin(), lint.ruleSeverities.end());
  std::sort(sev.begin(), sev.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  h = fnv1aHashU64(h, sev.size());
  for (const auto &kv : sev) {
    h = fnv1aHashU64(h, kv.first.size());
    h = fnv1aHashBytes(h, kv.first);
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(kv.second));
  }
  return h;
}

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

const GreenToken *firstWordToken(const GreenNode &node) {
  for (const auto &child : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(child)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(child);
      if (tk && tk->kind != SyntaxKind::EndOfFile && !tk->text.empty()) {
        return tk.get();
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(child)) {
      if (const auto *found = firstWordToken(*sub)) return found;
    }
  }
  return nullptr;
}

bool containsBeginEndBlock(const GreenNode &node) {
  if (node.kind == SyntaxKind::BeginEndBlock) {
    return true;
  }
  for (const auto &child : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(child)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(child);
      if (sub && containsBeginEndBlock(*sub)) return true;
    }
  }
  return false;
}

bool containsSchemaDdlClause(const GreenNode &node) {
  if (node.kind == SyntaxKind::CreateClause || node.kind == SyntaxKind::AlterClause ||
      node.kind == SyntaxKind::DropClause) {
    return true;
  }
  for (const auto &child : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(child)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(child);
      if (sub && containsSchemaDdlClause(*sub)) return true;
    }
  }
  return false;
}

bool isNonSplittableScriptStatement(const GreenNode &stmt) {
  if (containsBeginEndBlock(stmt)) return true;
  const GreenToken *lead = firstWordToken(stmt);
  if (!lead || lead->tokenKind != TokenKind::Word) return false;
  const std::string w = upperAscii(lead->value.empty() ? std::string_view(lead->text)
                                                       : std::string_view(lead->value));
  return w == "DECLARE" || w == "DELIMITER" || w == "BEGIN" || w == "ATTACH" ||
         w == "DETACH" || w == "PRAGMA" || w == "SAVEPOINT" || w == "COMMIT" ||
         w == "ROLLBACK" || w == "GO" || w == "PREPARE" || w == "DEALLOCATE";
}

bool isSchemaDdlStatement(const GreenNode &stmt) {
  if (containsSchemaDdlClause(stmt)) return true;
  const GreenToken *lead = firstWordToken(stmt);
  if (!lead || lead->tokenKind != TokenKind::Word) return false;
  const std::string w = upperAscii(lead->value.empty() ? std::string_view(lead->text)
                                                       : std::string_view(lead->value));
  return w == "CREATE" || w == "ALTER" || w == "DROP";
}

bool isSessionDirectiveStatement(const GreenNode &stmt) {
  const GreenToken *lead = firstWordToken(stmt);
  if (!lead || lead->tokenKind != TokenKind::Word) return false;
  const std::string w = upperAscii(lead->value.empty() ? std::string_view(lead->text)
                                                       : std::string_view(lead->value));
  return w == "SET" || w == "USE" || w == "SEARCH_PATH";
}

Diagnostic offsetDiagnostic(Diagnostic d, std::size_t baseOffset) {
  d.range.begin += baseOffset;
  d.range.end += baseOffset;
  for (auto &qf : d.quickFixes) {
    for (auto &ed : qf.edits) {
      ed.range.begin += baseOffset;
      ed.range.end += baseOffset;
    }
  }
  return d;
}

} // namespace

StatementCompilationCache::StatementCompilationCache(StatementCompilationCacheConfig config)
    : config_(config) {}

std::shared_ptr<const CachedStatementAnalysis> StatementCompilationCache::analyzeStatement(
    std::uint64_t statementHash,
    std::string_view statementText,
    Dialect dialect,
    const LanguageOptions &langOptions,
    const CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const NameResolutionContext &names,
    const LintOptions &lintOptions,
    std::string_view file,
    std::uint64_t prefixStateHash,
    bool computeInlayHints,
    bool computeQuickFixes) {
  const std::uint64_t featureFlags =
      (computeInlayHints ? 1ULL : 0ULL) | (computeQuickFixes ? 2ULL : 0ULL);
  const std::uint64_t optHash =
      computeOptionsHash(dialect, langOptions, names, lintOptions, featureFlags);
  const CacheKey key{statementHash, optHash, catalogVersion, prefixStateHash};

  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(key);
    if (it != entries_.end() && it->second && it->second->statementText == statementText) {
      ++stats_.hits;
      return it->second;
    }
  }

  std::string stmtCopy(statementText);
  std::shared_ptr<const Compilation> comp =
      compiler::compile(dialect, stmtCopy, langOptions, catalog, names, std::string(file));

  auto entry = std::make_shared<CachedStatementAnalysis>();
  entry->statementHash = statementHash;
  entry->statementText = stmtCopy;
  entry->compilation = comp;
  if (comp) {
    entry->syntaxValid = comp->syntaxValid;
    entry->compileDiagnostics = comp->diagnostics;
    if (lintOptions.enabled && comp->syntaxValid) {
      entry->lintDiagnostics =
          lintSql(dialect, stmtCopy, *comp, catalog, names, lintOptions);
    }
    if (comp->syntaxValid && computeQuickFixes) {
      entry->quickFixes = compiler::computeSqlQuickFixes(
          dialect, stmtCopy, *comp, catalog, names, std::string::npos);
    }
    if (comp->syntaxValid && computeInlayHints) {
      entry->inlayHints = compiler::computeSqlInlayHints(dialect, stmtCopy, *comp, catalog);
    }
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const auto existingIt = entries_.find(key);
  if (existingIt != entries_.end() && existingIt->second &&
      existingIt->second->statementText == statementText) {
    ++stats_.hits;
    return existingIt->second;
  }

  ++stats_.misses;
  if (config_.maxEntries > 0) {
    while (entries_.size() >= config_.maxEntries && !insertionOrder_.empty()) {
      entries_.erase(insertionOrder_.front());
      insertionOrder_.pop_front();
    }
    if (entries_.find(key) == entries_.end()) {
      insertionOrder_.push_back(key);
    }
    entries_[key] = entry;
    stats_.entries = entries_.size();
  }
  return entry;
}

std::shared_ptr<const CachedStatementAnalysis> StatementCompilationCache::analyzeSingleStatement(
    std::string_view statementText,
    Dialect dialect,
    const LanguageOptions &langOptions,
    const CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const NameResolutionContext &names,
    const LintOptions &lintOptions,
    std::uint64_t prefixStateHash,
    bool computeInlayHints,
    bool computeQuickFixes,
    std::string_view file) {
  const std::uint64_t stmtHash = fnv1aHashBytes(14695981039346656037ULL, statementText);
  return analyzeStatement(stmtHash, statementText, dialect, langOptions, catalog,
                          catalogVersion, names, lintOptions, file, prefixStateHash,
                          computeInlayHints, computeQuickFixes);
}

ScriptCacheAnalysis StatementCompilationCache::analyzeScript(
    const std::shared_ptr<const GreenNode> &cstRoot,
    std::string_view source,
    Dialect dialect,
    const LanguageOptions &langOptions,
    const CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const NameResolutionContext &names,
    const LintOptions &lintOptions,
    std::string_view file) {
  ScriptCacheAnalysis out;

  std::vector<const GreenNode *> stmts;
  if (cstRoot && cstRoot->kind == SyntaxKind::Script && cstRoot->widthBytes == source.size()) {
    for (const auto &c : cstRoot->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
        const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c);
        if (sub && sub->kind == SyntaxKind::Statement) stmts.push_back(sub.get());
      }
    }
  }

  bool canUseStatementEarlyCutoff = !stmts.empty();
  bool hasSchemaDdl = false;
  if (canUseStatementEarlyCutoff) {
    for (std::size_t i = 0; i < stmts.size(); ++i) {
      const GreenNode *s = stmts[i];
      if (i + 1 < stmts.size() && (!s->endsWithSemicolon || !s->cleanBoundary)) {
        canUseStatementEarlyCutoff = false;
        break;
      }
      if (isNonSplittableScriptStatement(*s)) {
        canUseStatementEarlyCutoff = false;
        break;
      }
      if (isSchemaDdlStatement(*s)) {
        hasSchemaDdl = true;
      }
    }
  }

  if (canUseStatementEarlyCutoff) {
    out.totalStatements = stmts.size();
    out.usedEarlyCutoff = true;

    std::unique_ptr<compiler::ScriptContext> scriptOverlay;
    bool hasActiveOverlay = false;
    if (hasSchemaDdl) {
      scriptOverlay = std::make_unique<compiler::ScriptContext>(dialect, catalog, names);
    }

    const std::uint64_t beforeHits = stats().hits;
    std::size_t byteOffset = 0;
    std::uint64_t prefixStateHash = 0;
    for (const GreenNode *s : stmts) {
      const std::size_t stmtWidth = s->widthBytes;
      const std::string_view stmtSlice =
          byteOffset + stmtWidth <= source.size() ? source.substr(byteOffset, stmtWidth)
                                                  : std::string_view{};
      const std::uint64_t beforeStmtHits = stats().hits;
      const CatalogSnapshot *stmtCatalog =
          (scriptOverlay && hasActiveOverlay)
              ? static_cast<const CatalogSnapshot *>(scriptOverlay.get())
              : catalog;
      const auto cached = analyzeStatement(s->contentHash, stmtSlice, dialect, langOptions,
                                           stmtCatalog, catalogVersion, names, lintOptions, file,
                                           prefixStateHash, /*computeInlayHints=*/true,
                                           /*computeQuickFixes=*/false);
      if (isSchemaDdlStatement(*s)) {
        if (scriptOverlay && cached && cached->compilation) {
          for (const auto &q : cached->compilation->model) {
            (void)scriptOverlay->observe(cached->compilation->model, q.id);
          }
          hasActiveOverlay = true;
        }
        const std::uint64_t seed =
            prefixStateHash == 0 ? 14695981039346656037ULL : prefixStateHash;
        prefixStateHash = fnv1aHashU64(seed, s->contentHash);
      } else if (isSessionDirectiveStatement(*s)) {
        const std::uint64_t seed =
            prefixStateHash == 0 ? 14695981039346656037ULL : prefixStateHash;
        prefixStateHash = fnv1aHashU64(seed, s->contentHash);
      }
      if (stats().hits > beforeStmtHits) ++out.cacheHits;
      else ++out.cacheMisses;

      if (cached) {
        for (const auto &d : cached->compileDiagnostics) {
          out.diagnostics.push_back(offsetDiagnostic(d, byteOffset));
        }
        for (const auto &d : cached->lintDiagnostics) {
          out.diagnostics.push_back(offsetDiagnostic(d, byteOffset));
        }
        for (const auto &h : cached->inlayHints) {
          SqlInlayHint shifted = h;
          shifted.offset += byteOffset;
          out.inlayHints.push_back(std::move(shifted));
        }
      }
      byteOffset += stmtWidth;
    }
    (void)beforeHits;

    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.scriptEarlyCutoffs;
    return out;
  }

  // Fallback for stateful scripts (CREATE/SET/USE/etc.), empty/unmatched buffers, or dirty borders.
  const std::uint64_t wholeHash =
      cstRoot ? cstRoot->contentHash : fnv1aHashBytes(14695981039346656037ULL, source);
  const std::uint64_t beforeHits = stats().hits;
  const auto cached = analyzeStatement(wholeHash, source, dialect, langOptions, catalog,
                                       catalogVersion, names, lintOptions, file);
  out.totalStatements = std::max<std::size_t>(1, stmts.size());
  out.usedEarlyCutoff = false;
  if (stats().hits > beforeHits) {
    out.cacheHits = 1;
  } else {
    out.cacheMisses = 1;
  }
  if (cached) {
    out.diagnostics = cached->compileDiagnostics;
    out.diagnostics.insert(out.diagnostics.end(), cached->lintDiagnostics.begin(),
                           cached->lintDiagnostics.end());
    out.inlayHints = cached->inlayHints;
  }

  std::lock_guard<std::mutex> lock(mutex_);
  ++stats_.scriptFallbacks;
  return out;
}

CompilationCacheStats StatementCompilationCache::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return stats_;
}

void StatementCompilationCache::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  entries_.clear();
  insertionOrder_.clear();
  stats_ = {};
}

} // namespace quesail::sql::optimizer
