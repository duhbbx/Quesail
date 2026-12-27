// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/incremental_script_cache.hpp"
#include "parser.hpp"
#include "script_context_internal.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {

std::uint64_t fnv1a(std::string_view s, std::uint64_t h = 14695981039346656037ULL) noexcept {
  for (unsigned char ch : s) {
    h ^= ch;
    h *= 1099511628211ULL;
  }
  return h;
}

std::uint64_t mixU64(std::uint64_t h, std::uint64_t v) noexcept {
  h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
  return h;
}

std::uint64_t computeSessionKey(Dialect dialect,
                                const LanguageOptions &opts,
                                const NameResolutionContext &names) noexcept {
  std::uint64_t h = 14695981039346656037ULL;
  h = mixU64(h, static_cast<std::uint64_t>(dialect));
  h = mixU64(h, static_cast<std::uint64_t>(opts.extension));
  h = mixU64(h, static_cast<std::uint64_t>(opts.postgresMajor.value_or(-1)));
  h = mixU64(h, static_cast<std::uint64_t>(opts.sqliteVersionNumber.value_or(-1)));
  h = mixU64(h, static_cast<std::uint64_t>(opts.sqlServerMajor.value_or(-1)));
  h = mixU64(h, static_cast<std::uint64_t>(opts.oracleMajor.value_or(-1)));
  h = mixU64(h, opts.mysqlAnsiQuotes ? 1u : 0u);
  h = mixU64(h, opts.mysqlNoBackslashEscapes ? 1u : 0u);
  h = mixU64(h, opts.mysqlPipesAsConcat ? 1u : 0u);
  h = mixU64(h, opts.sqlServerQuotedIdentifier ? 1u : 0u);
  h = fnv1a(names.database, h);
  h = fnv1a("\x1f", h);
  h = fnv1a(names.schema, h);
  return h;
}

struct StatementSlice {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string_view text;
  std::uint64_t hash = 0;
};

std::vector<StatementSlice> splitScriptStatements(Dialect dialect,
                                                  std::string_view source,
                                                  const LanguageOptions &options,
                                                  std::vector<Diagnostic> &outDiagnostics) {
  std::vector<StatementSlice> slices;
  Compilation lexed(dialect, std::string(source), options, "<incremental-script>");
  try {
    lex(lexed, true);
  } catch (const CompilationAborted &) {
    outDiagnostics = std::move(lexed.diagnostics);
    return slices;
  }
  if (!lexed.diagnostics.empty()) {
    outDiagnostics = std::move(lexed.diagnostics);
    return slices;
  }

  std::size_t stmtBegin = 0;
  std::size_t stmtEnd = 0;
  bool hasTokens = false;
  auto flush = [&]() {
    if (!hasTokens || stmtEnd <= stmtBegin) {
      hasTokens = false;
      return;
    }
    const std::string_view text = source.substr(stmtBegin, stmtEnd - stmtBegin);
    StatementSlice s;
    s.begin = stmtBegin;
    s.end = stmtEnd;
    s.text = text;
    s.hash = fnv1a(text);
    slices.push_back(s);
    hasTokens = false;
  };

  for (const auto &tok : lexed.tokens) {
    if (tok.kind == TokenKind::End) break;
    if (tok.kind == TokenKind::Comment) continue;
    if (tok.kind == TokenKind::Symbol && tok.value == ";") {
      flush();
      continue;
    }
    if (!hasTokens) {
      stmtBegin = tok.range.begin;
      stmtEnd = tok.range.end;
      hasTokens = true;
    } else {
      stmtEnd = tok.range.end;
    }
  }
  flush();
  return slices;
}

std::vector<Diagnostic> shiftDiagnostics(std::vector<Diagnostic> diags, std::size_t baseOffset) {
  for (auto &d : diags) {
    d.range.begin += baseOffset;
    d.range.end += baseOffset;
  }
  return diags;
}

} // namespace

std::unique_ptr<ScriptContext> ScriptContext::clone() const {
  auto copy = std::make_unique<ScriptContext>(d->dialect, d->base, d->names);
  *copy->d = *d;
  return copy;
}

void IncrementalScriptSession::clear() noexcept {
  sessionKey_ = 0;
  cachedCatalog_ = nullptr;
  entries_.clear();
}

IncrementalScriptResult IncrementalScriptSession::analyze(
    Dialect dialect,
    std::string_view source,
    LanguageOptions options,
    const CatalogSnapshot *catalog,
    NameResolutionContext names) {
  IncrementalScriptResult out;
  names.configureSqlServerQueryNames(dialect, options);

  const std::uint64_t key = computeSessionKey(dialect, options, names);
  const bool keyMatches = (key == sessionKey_ && dialect == cachedDialect_ && catalog == cachedCatalog_);
  if (!keyMatches) {
    entries_.clear();
    sessionKey_ = key;
    cachedDialect_ = dialect;
    cachedCatalog_ = catalog;
  }

  std::vector<Diagnostic> lexDiags;
  const auto slices = splitScriptStatements(dialect, source, options, lexDiags);
  if (!lexDiags.empty()) {
    out.result.diagnostics = std::move(lexDiags);
    out.result.complete = false;
    entries_.clear();
    return out;
  }

  out.stats.totalStatements = slices.size();
  out.result.statements = slices.size();
  if (slices.empty()) {
    entries_.clear();
    return out;
  }

  // Find longest matching prefix where both hash and exact statement text match.
  std::size_t reuseLen = 0;
  const std::size_t maxPrefix = std::min(entries_.size(), slices.size());
  while (reuseLen < maxPrefix &&
         entries_[reuseLen].hash == slices[reuseLen].hash &&
         entries_[reuseLen].text == slices[reuseLen].text &&
         entries_[reuseLen].snapshot != nullptr) {
    ++reuseLen;
  }

  out.stats.reusedStatements = reuseLen;
  out.stats.analyzedStatements = slices.size() - reuseLen;

  // Replay cached diagnostics for reused prefix.
  for (std::size_t i = 0; i < reuseLen; ++i) {
    auto shifted = shiftDiagnostics(entries_[i].diagnostics, slices[i].begin);
    for (auto &d : shifted) out.result.diagnostics.push_back(std::move(d));
  }

  // Start working ScriptContext from the last reused snapshot (or fresh context).
  std::unique_ptr<ScriptContext> ctx;
  if (reuseLen > 0) {
    ctx = entries_[reuseLen - 1].snapshot->clone();
  } else {
    ctx = std::make_unique<ScriptContext>(dialect, catalog, names);
  }

  entries_.resize(reuseLen);
  entries_.reserve(slices.size());

  for (std::size_t i = reuseLen; i < slices.size(); ++i) {
    const auto &slice = slices[i];
    std::vector<Diagnostic> localDiags;
    auto compiled = compile(dialect, std::string(slice.text), options, ctx.get(), names);
    if (compiled) {
      localDiags = compiled->diagnostics;
      if (compiled->ok() && !compiled->model.roots.empty()) {
        for (const auto rootId : compiled->model.roots) {
          if (auto obsDiag = ctx->observe(compiled->model, rootId))
            localDiags.push_back(std::move(*obsDiag));
        }
      }
    }
    auto shifted = shiftDiagnostics(localDiags, slice.begin);
    for (auto &d : shifted) out.result.diagnostics.push_back(std::move(d));

    CachedStatementEntry entry;
    entry.hash = slice.hash;
    entry.text = std::string(slice.text);
    entry.diagnostics = std::move(localDiags);
    entry.snapshot = ctx->clone();
    entries_.push_back(std::move(entry));
  }

  return out;
}

} // namespace quesail::sql::compiler
