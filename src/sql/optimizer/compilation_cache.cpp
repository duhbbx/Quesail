#include "quesail/sql/optimizer/compilation_cache.hpp"
#include "quesail/sql/compiler/cst_model_lowering.hpp"
#include "quesail/sql/cst/direct_parser.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include <algorithm>
#include <cctype>
#include <functional>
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
  h = fnv1aHashU64(h, lang.cstDirectModelLowering ? 1ULL : 0ULL);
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
    bool computeQuickFixes,
    const cst::GreenNode *stmtGreen) {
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
  std::shared_ptr<const Compilation> comp;
  if (langOptions.cstDirectModelLowering && stmtGreen &&
      !stmtGreen->hasErrors && stmtGreen->diagnostics.empty() &&
      langOptions.unreferencedOutputLimit == 0 &&
      !langOptions.describeSelectArity && !langOptions.describeQueryOutput &&
      langOptions.sqlServerResultAnalysis == compiler::SqlServerResultAnalysis::None &&
      !langOptions.expectedTokensCursor) {
    auto direct = compiler::compileCstDirectFromGreen(
        dialect, stmtCopy, *stmtGreen, langOptions, catalog, names);
    if (direct && direct->syntaxValid) comp = std::move(direct);
  }
  if (!comp) {
    comp = compiler::compile(dialect, stmtCopy, langOptions, catalog, names, std::string(file));
  }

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
    } else if (lintOptions.enabled && !comp->syntaxValid && stmtGreen) {
      auto cstDiags = lintSqlCst(*stmtGreen, stmtCopy, lintOptions);
      for (auto &d : cstDiags) {
        const bool dup = std::any_of(entry->compileDiagnostics.begin(),
                                     entry->compileDiagnostics.end(),
                                     [&](const auto &old) {
                                       return old.code == d.code && old.ruleId == d.ruleId &&
                                              old.range.begin == d.range.begin &&
                                              old.range.end == d.range.end &&
                                              old.message == d.message;
                                     });
        if (!dup) entry->lintDiagnostics.push_back(std::move(d));
      }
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
                                           /*computeQuickFixes=*/false, s);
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
                                       catalogVersion, names, lintOptions, file,
                                       /*prefixStateHash=*/0, /*computeInlayHints=*/true,
                                       /*computeQuickFixes=*/false, cstRoot.get());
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
  routineMemberEntries_.clear();
  routineMemberOrder_.clear();
  stats_ = {};
}

namespace {

const GreenNode *findFirstWithClause(const GreenNode &node) {
  if (node.kind == SyntaxKind::WithClause) return &node;
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      if (sub) {
        if (const auto *w = findFirstWithClause(*sub)) return w;
      }
    }
  }
  return nullptr;
}

std::size_t greenChildWidth(const GreenNode::Child &c) {
  return std::holds_alternative<std::shared_ptr<const GreenToken>>(c)
             ? std::get<std::shared_ptr<const GreenToken>>(c)->widthBytes()
             : std::get<std::shared_ptr<const GreenNode>>(c)->widthBytes;
}

struct CteSpanInfo {
  const GreenNode *cteNode = nullptr;
  std::string cteName;
  std::vector<std::string> explicitCols;
  std::size_t innerSqlBegin = 0;
  std::size_t innerSqlEnd = 0;
  std::uint64_t bodyHash = 0;
};

void collectTokensInNode(const GreenNode &node, std::vector<const GreenToken *> &out) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        out.push_back(tk.get());
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      if (sub) collectTokensInNode(*sub, out);
    }
  }
}

bool extractCteSpanInfo(const GreenNode &cteNode,
                        std::size_t cteAbsBegin,
                        CteSpanInfo &out) {
  out.cteNode = &cteNode;
  std::vector<const GreenToken *> toks;
  collectTokensInNode(cteNode, toks);
  for (const auto *tk : toks) {
    if (tk->tokenKind == TokenKind::Word || tk->tokenKind == TokenKind::Identifier) {
      out.cteName = tk->value.empty() ? tk->text : tk->value;
      break;
    }
  }
  if (out.cteName.empty()) return false;

  // Locate explicit optional column list "(c1, c2)" before "AS" and subquery "(...)" after "AS".
  std::size_t off = cteAbsBegin;
  bool seenAs = false;
  for (const auto &ch : cteNode.children) {
    const std::size_t w = greenChildWidth(ch);
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      if (tk && tk->tokenKind == TokenKind::Word && upperAscii(tk->text) == "AS") {
        seenAs = true;
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      if (!seenAs && sub->kind == SyntaxKind::ParenthesizedGroup) {
        std::vector<const GreenToken *> cToks;
        collectTokensInNode(*sub, cToks);
        for (const auto *tk : cToks) {
          if (tk->tokenKind == TokenKind::Word || tk->tokenKind == TokenKind::Identifier) {
            out.explicitCols.push_back(tk->value.empty() ? tk->text : tk->value);
          }
        }
      } else if (sub->kind == SyntaxKind::SubqueryExpression ||
                 sub->kind == SyntaxKind::ParenthesizedGroup) {
        if (sub->children.size() >= 2 &&
            std::holds_alternative<std::shared_ptr<const GreenToken>>(sub->children.front()) &&
            std::holds_alternative<std::shared_ptr<const GreenToken>>(sub->children.back())) {
          const auto &openTok =
              std::get<std::shared_ptr<const GreenToken>>(sub->children.front());
          const auto &closeTok =
              std::get<std::shared_ptr<const GreenToken>>(sub->children.back());
          out.innerSqlBegin = off + openTok->widthBytes();
          out.innerSqlEnd = off + w - closeTok->widthBytes();
          out.bodyHash = sub->contentHash;
          return out.innerSqlEnd > out.innerSqlBegin;
        }
      }
    }
    off += w;
  }
  return false;
}

std::uint64_t hashCteOutputSignature(const std::string &cteName,
                                     const std::vector<compiler::ColumnDefinition> &cols) {
  std::uint64_t h = 14695981039346656037ULL;
  const std::string upName = upperAscii(cteName);
  h = fnv1aHashU64(h, upName.size());
  h = fnv1aHashBytes(h, upName);
  h = fnv1aHashU64(h, cols.size());
  for (const auto &col : cols) {
    const std::string upCol = upperAscii(col.name);
    h = fnv1aHashU64(h, upCol.size());
    h = fnv1aHashBytes(h, upCol);
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(col.type));
  }
  return h;
}

} // namespace

ScriptCacheAnalysis StatementCompilationCache::analyzeMultiCteStatement(
    const std::shared_ptr<const GreenNode> &stmtNode,
    std::string_view statementText,
    Dialect dialect,
    const LanguageOptions &langOptions,
    const CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const NameResolutionContext &names,
    const LintOptions &lintOptions,
    std::uint64_t prefixStateHash,
    std::string_view file) {
  ScriptCacheAnalysis out;
  if (!stmtNode || stmtNode->widthBytes > statementText.size()) {
    return analyzeScript(stmtNode, statementText, dialect, langOptions, catalog,
                         catalogVersion, names, lintOptions, file);
  }

  const GreenNode *withNode = findFirstWithClause(*stmtNode);
  if (!withNode) {
    return analyzeSingleStatement(statementText, dialect, langOptions, catalog,
                                  catalogVersion, names, lintOptions, prefixStateHash,
                                  true, false, file)
               ? ScriptCacheAnalysis{}
               : out;
  }

  // Compute byte offset of withNode inside stmtNode and extract its CteDefinitions.
  std::size_t withBegin = 0;
  {
    bool found = false;
    std::function<void(const GreenNode &, std::size_t)> locate =
        [&](const GreenNode &n, std::size_t base) {
          if (found) return;
          if (&n == withNode) {
            withBegin = base;
            found = true;
            return;
          }
          std::size_t off = base;
          for (const auto &c : n.children) {
            const std::size_t w = greenChildWidth(c);
            if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
              if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
                locate(*sub, off);
                if (found) return;
              }
            }
            off += w;
          }
        };
    locate(*stmtNode, 0);
  }

  std::vector<CteSpanInfo> ctes;
  std::size_t curOff = withBegin;
  for (const auto &c : withNode->children) {
    const std::size_t w = greenChildWidth(c);
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c);
      if (sub && sub->kind == SyntaxKind::CteDefinition) {
        CteSpanInfo info;
        if (extractCteSpanInfo(*sub, curOff, info) &&
            info.innerSqlEnd <= statementText.size()) {
          ctes.push_back(std::move(info));
        }
      }
    }
    curOff += w;
  }

  if (ctes.size() < 2) {
    const auto whole = analyzeSingleStatement(
        statementText, dialect, langOptions, catalog, catalogVersion, names, lintOptions,
        prefixStateHash, true, false, file);
    out.totalStatements = 1;
    out.usedEarlyCutoff = false;
    out.cacheMisses = 1;
    if (whole) {
      out.diagnostics = whole->compileDiagnostics;
      out.diagnostics.insert(out.diagnostics.end(), whole->lintDiagnostics.begin(),
                             whole->lintDiagnostics.end());
      out.inlayHints = whole->inlayHints;
    }
    return out;
  }

  out.usedEarlyCutoff = true;
  out.totalStatements = 1;

  // Virtual catalog accumulating upstream CTE schemas as virtual tables.
  compiler::MemoryCatalog cteCatalog;
  if (catalog) {
    for (const auto &rel : catalog->listRelations(names, 512)) {
      cteCatalog.tables.push_back(rel);
    }
  }

  compiler::LanguageOptions cteLangOpts = langOptions;
  cteLangOpts.describeQueryOutput = true;

  std::uint64_t sigPrefixHash = prefixStateHash;

  for (const auto &cte : ctes) {
    const std::string_view innerSlice =
        statementText.substr(cte.innerSqlBegin, cte.innerSqlEnd - cte.innerSqlBegin);
    const std::uint64_t beforeHits = stats().hits;
    const auto cached = analyzeStatement(
        cte.bodyHash, innerSlice, dialect, cteLangOpts, &cteCatalog, catalogVersion,
        names, lintOptions, file, sigPrefixHash, /*computeInlayHints=*/true,
        /*computeQuickFixes=*/false);
    if (stats().hits > beforeHits) ++out.cteCacheHits;
    else ++out.cteCacheMisses;

    compiler::TableDefinition virtualTbl;
    virtualTbl.database = names.database;
    virtualTbl.schema = names.schema;
    virtualTbl.name = cte.cteName;
    virtualTbl.complete = true;
    if (!cte.explicitCols.empty()) {
      for (const auto &cn : cte.explicitCols) {
        virtualTbl.columns.push_back({cn, compiler::ValueType::Unknown});
      }
    } else if (cached && cached->compilation && cached->compilation->queryOutput) {
      virtualTbl.columns = cached->compilation->queryOutput->columns;
    } else if (cached && cached->compilation && !cached->compilation->model.roots.empty()) {
      const auto rootId = cached->compilation->model.roots.front();
      if (rootId >= 1 && rootId <= cached->compilation->model.queries.size()) {
        const auto &rootStmt = cached->compilation->model.queries[rootId - 1];
        for (const auto &proj : rootStmt.projections) {
          std::string colName = proj.alias;
          compiler::ValueType vt = compiler::ValueType::Unknown;
          if (proj.expression >= 1 && proj.expression < rootStmt.expressions.size()) {
            const auto &ex = rootStmt.expressions[proj.expression];
            vt = ex.type;
            if (colName.empty() && !ex.name.empty()) colName = ex.name.back();
          }
          if (!colName.empty()) virtualTbl.columns.push_back({colName, vt});
        }
      }
    }

    // Fold ONLY CTE's output signature (never its WHERE predicates) into downstream prefix hash.
    const std::uint64_t cteSigHash = hashCteOutputSignature(cte.cteName, virtualTbl.columns);
    const std::uint64_t seed =
        sigPrefixHash == 0 ? 14695981039346656037ULL : sigPrefixHash;
    sigPrefixHash = fnv1aHashU64(seed, cteSigHash);

    bool replaced = false;
    for (auto &existing : cteCatalog.tables) {
      if (upperAscii(existing.name) == upperAscii(virtualTbl.name)) {
        existing = virtualTbl;
        replaced = true;
        break;
      }
    }
    if (!replaced) cteCatalog.tables.push_back(std::move(virtualTbl));

    if (cached) {
      for (const auto &d : cached->compileDiagnostics) {
        out.diagnostics.push_back(offsetDiagnostic(d, cte.innerSqlBegin));
      }
      for (const auto &d : cached->lintDiagnostics) {
        out.diagnostics.push_back(offsetDiagnostic(d, cte.innerSqlBegin));
      }
      for (const auto &h : cached->inlayHints) {
        SqlInlayHint shifted = h;
        shifted.offset += cte.innerSqlBegin;
        out.inlayHints.push_back(std::move(shifted));
      }
    }
  }

  std::lock_guard<std::mutex> lock(mutex_);
  ++stats_.scriptEarlyCutoffs;
  return out;
}

RoutineFlowCacheResult StatementCompilationCache::analyzeProceduralRoutineCached(
    Dialect dialect,
    std::string_view source,
    const LanguageOptions &langOptions,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    const LintOptions &lintOptions) {
  RoutineFlowCacheResult res;
  if (!lintOptions.enabled || source.empty()) return res;

  const auto rc = compiler::compileRoutine(
      dialect, std::string(source), langOptions, catalog, names);
  const auto bodyInfo = compiler::inspectRoutineBodyCacheInfo(rc);
  if (!bodyInfo.hasBody) {
    const auto parsed = cst::parseSqlCstDirect(dialect, source, langOptions, nullptr);
    if (parsed.green) {
      res.diagnostics = analyzeProceduralCst(*parsed.green, source, lintOptions);
    }
    return res;
  }

  const std::uint64_t optHash = computeOptionsHash(dialect, langOptions, names, lintOptions, 0);
  if (bodyInfo.oraclePackageMembers.empty()) {
    res.usedCache = false;
    res.blockMisses = 1;
    res.diagnostics = analyzeProceduralFlow(rc, source, lintOptions);
    return res;
  }

  // Package body: cache individual OraclePackageMember flow analysis keyed by member body + header prefix.
  std::size_t firstMemberBegin = source.size();
  std::vector<compiler::RoutinePackageMemberSpan> members;
  for (const auto &m : bodyInfo.oraclePackageMembers) {
    if (m.origin.end > m.origin.begin && m.origin.end <= source.size()) {
      firstMemberBegin = std::min(firstMemberBegin, m.origin.begin);
      members.push_back(m);
    }
  }

  if (members.size() < 2) {
    res.usedCache = false;
    res.blockMisses = 1;
    res.diagnostics = analyzeProceduralFlow(rc, source, lintOptions);
    return res;
  }

  res.usedCache = true;
  const std::string_view headerPrefix = source.substr(0, firstMemberBegin);
  const std::uint64_t headerHash = fnv1aHashBytes(14695981039346656037ULL, headerPrefix);

  for (const auto &m : members) {
    const std::size_t declIdx = m.declarationIndex;
    const std::string_view memberSlice =
        source.substr(m.origin.begin, m.origin.end - m.origin.begin);
    const std::uint64_t mHash = fnv1aHashBytes(14695981039346656037ULL, memberSlice);
    const CacheKey mKey{mHash, optHash, 0, headerHash};

    bool hit = false;
    CachedMemberFlow cachedEntry;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      const auto it = routineMemberEntries_.find(mKey);
      if (it != routineMemberEntries_.end() && it->second.memberText == memberSlice) {
        hit = true;
        cachedEntry = it->second;
      }
    }

    if (hit) {
      ++res.blockHits;
      for (const auto &relD : cachedEntry.relativeDiagnostics) {
        res.diagnostics.push_back(offsetDiagnostic(relD, m.origin.begin));
      }
      continue;
    }

    ++res.blockMisses;
    auto memberDiags = analyzeProceduralMemberFlow(rc, declIdx, source, lintOptions);
    CachedMemberFlow store;
    store.memberText = std::string(memberSlice);
    for (const auto &d : memberDiags) {
      Diagnostic rel = d;
      if (rel.range.begin >= m.origin.begin && rel.range.end <= m.origin.end) {
        rel.range.begin -= m.origin.begin;
        rel.range.end -= m.origin.begin;
      }
      store.relativeDiagnostics.push_back(std::move(rel));
      res.diagnostics.push_back(d);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (config_.maxEntries > 0) {
      while (routineMemberEntries_.size() >= config_.maxEntries &&
             !routineMemberOrder_.empty()) {
        routineMemberEntries_.erase(routineMemberOrder_.front());
        routineMemberOrder_.pop_front();
      }
      if (routineMemberEntries_.find(mKey) == routineMemberEntries_.end()) {
        routineMemberOrder_.push_back(mKey);
      }
      routineMemberEntries_[mKey] = std::move(store);
    }
  }

  return res;
}

} // namespace quesail::sql::optimizer
