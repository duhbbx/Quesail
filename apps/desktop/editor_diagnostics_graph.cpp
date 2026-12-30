#include "editor_diagnostics_graph.hpp"
#include "editor_v16_live_bridge.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::desktop {

std::string editorDocumentUri(const void *editorPtr) {
  return QStringLiteral("editor://%1")
      .arg(reinterpret_cast<quintptr>(editorPtr), 0, 16)
      .toStdString();
}

std::uint64_t computeEditorCatalogTag(
    const quesail::MetadataSnapshotPtr &snapshot,
    const QVector<quesail::MetadataSnapshotPtr> &related) {
  if (!snapshot) return 0;
  std::uint64_t catalogTag = 14695981039346656037ULL;
  const auto mix = [&](std::uint64_t v) {
    catalogTag ^= v;
    catalogTag *= 1099511628211ULL;
  };
  mix(static_cast<std::uint64_t>(snapshot->refreshedMs));
  mix(static_cast<std::uint64_t>(snapshot->objects.size()));
  mix(static_cast<std::uint64_t>(related.size()));
  for (const QChar ch : snapshot->key) mix(static_cast<std::uint64_t>(ch.unicode()));
  for (const auto &relSnap : related) {
    if (relSnap) {
      mix(static_cast<std::uint64_t>(relSnap->refreshedMs));
      mix(static_cast<std::uint64_t>(relSnap->objects.size()));
    }
  }
  return catalogTag == 0 ? 1ULL : catalogTag;
}

std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> createEditorQueryGraph(
    std::size_t maxEntries) {
  auto graph = std::make_shared<quesail::sql::optimizer::SqlQueryGraph>(
      quesail::sql::optimizer::StatementCompilationCacheConfig{maxEntries});
  return graph;
}

std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> ensureEditorQueryGraph(
    std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> graph) {
  if (graph) return graph;
  return createEditorQueryGraph(64);
}

quesail::sql::optimizer::CancelToken beginEditorGraphEpoch(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri) {
  if (!graph || uri.empty()) return {};
  return graph->beginEpoch(uri);
}

void cancelEditorGraphEpoch(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri) {
  if (!graph || uri.empty()) return;
  graph->cancelActiveEpoch(uri);
}

quesail::sql::cst::BlockCstReuseStats syncEditorGraphEdit(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &options,
    std::string_view previousText,
    std::size_t byteBegin,
    std::size_t byteEnd,
    std::string_view replacement) {
  if (!graph || uri.empty()) return {};
  graph->cancelActiveEpoch(uri);
  graph->setDocumentDialect(uri, dialect, options);
  graph->setDocumentText(uri, std::string(previousText));
  return graph->applyIncrementalEdit(uri, byteBegin, byteEnd, replacement);
}

void warmEditorGraphCst(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &options,
    const std::shared_ptr<const quesail::sql::cst::GreenNode> &greenRoot,
    std::string_view text) {
  if (!graph || uri.empty() || !greenRoot) return;
  graph->storeExternalCst(uri, greenRoot, text, dialect, options);
}

quesail::sql::optimizer::CachedScriptContextAnalysis analyzeEditorScriptWithGraph(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    const std::string &uri,
    std::string_view source,
    quesail::sql::compiler::Dialect dialect,
    const quesail::sql::compiler::LanguageOptions &options,
    const quesail::sql::compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const quesail::sql::compiler::NameResolutionContext &names,
    const quesail::sql::optimizer::LintOptions &lintOpts,
    bool procedural,
    bool runScriptContext,
    bool computeQuickFixes,
    quesail::sql::optimizer::CancelToken cancel) {
  auto active = ensureEditorQueryGraph(graph);
  if (catalog) {
    active->setCatalogSnapshot(catalogVersion, catalog, names);
  }
  if (!cancel && !uri.empty()) cancel = active->beginEpoch(uri);
  auto effectiveOpts = options;
  if (effectiveOpts.unreferencedOutputLimit == 0) effectiveOpts.unreferencedOutputLimit = 256;
  return active->analyzeScriptContext(uri, source, dialect, effectiveOpts, catalog,
                                      catalogVersion, names, lintOpts, procedural,
                                      runScriptContext, computeQuickFixes, std::move(cancel));
}

quesail::sql::optimizer::LintOptions buildEditorLintOptions(
    bool staticLint,
    const QString &lintRuleConfigJson,
    const QStringList &disabledLintRules) {
  quesail::sql::optimizer::LintOptions lintOpts;
  if (!staticLint) {
    lintOpts.enabled = false;
    return lintOpts;
  }
  if (!lintRuleConfigJson.trimmed().isEmpty()) {
    if (const auto parsed = quesail::sql::optimizer::LintOptions::parseJsonConfig(
            lintRuleConfigJson.toStdString())) {
      lintOpts = *parsed;
    }
  }
  for (const QString &rule : disabledLintRules) {
    const QString trimmed = rule.trimmed();
    if (!trimmed.isEmpty())
      lintOpts.disabledRules.insert(trimmed.toStdString());
  }
  return lintOpts;
}

bool isEditorCatalogDiagnostic(const quesail::sql::compiler::Diagnostic &d) {
  using quesail::sql::compiler::DiagnosticCode;
  return d.code == DiagnosticCode::UnknownTable ||
         d.code == DiagnosticCode::UnknownRoutine ||
         d.code == DiagnosticCode::AmbiguousColumn ||
         d.code == DiagnosticCode::RoutineArgumentCount ||
         d.code == DiagnosticCode::RoutineArgumentName ||
         (d.code == DiagnosticCode::UnknownColumn &&
          d.message.find("procedural variable") == std::string::npos);
}

IsolatedScriptDiagnostics analyzeIsolatedBrokenScript(
    const std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> &graph,
    std::string_view source,
    quesail::sql::compiler::Dialect dialect,
    quesail::sql::Dialect lexicalKind,
    const quesail::sql::compiler::LanguageOptions &options,
    const quesail::sql::compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const quesail::sql::compiler::NameResolutionContext &names,
    const quesail::sql::optimizer::LintOptions &lintOpts,
    std::size_t maxDiagnostics) {
  using quesail::sql::compiler::Diagnostic;
  using quesail::sql::compiler::DiagnosticCode;

  IsolatedScriptDiagnostics out;
  const auto segments = quesail::sql::cst::splitSqlAroundMalformedLexLines(source);

  struct Slice {
    std::size_t absBegin = 0;
    std::size_t absEnd = 0;
    bool hasMalformedLex = false;
  };
  auto hasStatementContent = [&](std::size_t b, std::size_t e) {
    for (std::size_t k = b; k < e; ++k) {
      const unsigned char ch = static_cast<unsigned char>(source[k]);
      if (!std::isspace(ch) && ch != ';') return true;
    }
    return false;
  };

  std::vector<Slice> slices;
  for (const auto &seg : segments) {
    if (seg.end <= seg.begin || seg.end > source.size()) continue;
    if (seg.hasMalformedLex) {
      slices.push_back({seg.begin, seg.end, true});
      continue;
    }
    const std::string_view segView = source.substr(seg.begin, seg.end - seg.begin);
    std::vector<quesail::sql::StatementSpan> spans;
    try {
      spans = quesail::sql::splitStatements(segView, lexicalKind);
    } catch (const std::exception &) {
      slices.push_back({seg.begin, seg.end, true});
      continue;
    }
    for (const auto &sp : spans) {
      const std::size_t b = seg.begin + sp.begin;
      const std::size_t e = seg.begin + sp.end;
      if (e > b && e <= source.size() && hasStatementContent(b, e)) {
        slices.push_back({b, e, false});
      }
    }
  }
  if (slices.size() < 2) return out;

  out.ran = true;
  auto activeGraph = ensureEditorQueryGraph(graph);
  const auto appendDiag = [&](Diagnostic d, std::size_t absBegin, bool isLint) {
    if (d.code == DiagnosticCode::Stopped || d.code == DiagnosticCode::ResourceLimit)
      return;
    d.range.begin += absBegin;
    d.range.end += absBegin;
    for (auto &f : d.quickFixes) {
      for (auto &ed : f.edits) {
        ed.range.begin += absBegin;
        ed.range.end += absBegin;
      }
    }
    const bool duplicate = std::any_of(
        out.diagnostics.begin(), out.diagnostics.end(), [&](const Diagnostic &old) {
          return old.code == d.code && old.ruleId == d.ruleId &&
                 old.range.begin == d.range.begin && old.range.end == d.range.end &&
                 old.message == d.message;
        });
    if (!duplicate && out.diagnostics.size() < maxDiagnostics) {
      const bool isCat = !isLint && catalog != nullptr && isEditorCatalogDiagnostic(d);
      out.diagnostics.push_back(std::move(d));
      out.catalogMarks.push_back(isCat);
    }
  };

  const auto appendCstLint = [&](const std::string &stmtSql, std::size_t absBegin,
                                 const quesail::sql::compiler::LanguageOptions &langOpts) {
    if (!lintOpts.enabled || stmtSql.size() > 32768) return;
    const auto parsed = quesail::sql::cst::parseSqlCst(dialect, stmtSql, langOpts);
    if (!parsed.green) return;
    for (const auto &d : quesail::sql::optimizer::lintSqlCst(*parsed.green, stmtSql, lintOpts)) {
      appendDiag(d, absBegin, true);
    }
    for (const auto &qf : quesail::sql::optimizer::computeCstLintQuickFixes(*parsed.green, stmtSql, lintOpts)) {
      out.quickFixes.emplace_back(absBegin, qf);
    }
  };
  quesail::sql::compiler::LanguageOptions malformedOpts = options;
  malformedOpts.limits.diagnostics = 8;
  quesail::sql::compiler::LanguageOptions cacheLangOpts = options;
  cacheLangOpts.shouldStop = {};
  cacheLangOpts.limits.diagnostics = 16;

  const std::size_t maxStatements = std::max<std::size_t>(1, options.limits.statements);
  bool catalogBarrier = false;
  bool scriptDirty = false;
  std::optional<quesail::sql::compiler::ScriptContext> scriptCtx;
  if (catalog) scriptCtx.emplace(dialect, catalog, names);
  const auto markUnparsedCreate = [&](std::string_view sqlText,
                                      const quesail::sql::compiler::NameResolutionContext &ctx) {
    if (!scriptCtx) return;
    const auto lx = quesail::sql::lex(sqlText, lexicalKind);
    std::vector<quesail::sql::Token> toks;
    for (const auto &tk : lx.tokens)
      if (tk.kind != quesail::sql::TokenKind::Comment) toks.push_back(tk);
    auto tokText = [&](const quesail::sql::Token &tk) {
      return std::string(sqlText.substr(tk.begin, tk.end - tk.begin));
    };
    auto kw = [&](std::size_t idx, std::string_view w) {
      if (idx >= toks.size() || toks[idx].kind != quesail::sql::TokenKind::Word) return false;
      std::string up = tokText(toks[idx]);
      std::transform(up.begin(), up.end(), up.begin(), [](unsigned char c) { return char(std::toupper(c)); });
      return up == w;
    };
    std::size_t k = 0;
    if (!kw(k, "CREATE")) return;
    ++k;
    if (kw(k, "OR") && kw(k + 1, "REPLACE")) k += 2;
    if (kw(k, "TEMPORARY") || kw(k, "TEMP")) ++k;
    if (kw(k, "MATERIALIZED")) ++k;
    if (!kw(k, "TABLE") && !kw(k, "VIEW")) return;
    ++k;
    if (kw(k, "IF") && kw(k + 1, "NOT") && kw(k + 2, "EXISTS")) k += 3;
    std::vector<std::string> relName;
    while (k < toks.size() && relName.size() < 3 &&
           (toks[k].kind == quesail::sql::TokenKind::Word ||
            toks[k].kind == quesail::sql::TokenKind::Identifier)) {
      std::string part = tokText(toks[k]);
      if (toks[k].kind == quesail::sql::TokenKind::Identifier && part.size() >= 2 &&
          (part.front() == '`' || part.front() == '"' || part.front() == '[') &&
          (part.back() == '`' || part.back() == '"' || part.back() == ']'))
        part = part.substr(1, part.size() - 2);
      relName.push_back(std::move(part));
      ++k;
      if (k < toks.size() && toks[k].kind == quesail::sql::TokenKind::Symbol &&
          tokText(toks[k]) == ".")
        ++k;
      else
        break;
    }
    if (!relName.empty()) {
      scriptCtx->markUnparsedRelation(ctx, relName);
      scriptDirty = true;
    }
  };
  const auto observeSliceModel = [&](const quesail::sql::compiler::Compilation &comp) {
    if (!scriptCtx || !comp.syntaxValid) return;
    for (const auto root : comp.model.roots) {
      if (!root || root > comp.model.queries.size()) continue;
      const auto &q = comp.model.queries[root - 1];
      const bool isDdl = q.ddl && (q.kind == quesail::sql::compiler::StatementKind::Create ||
                                   q.kind == quesail::sql::compiler::StatementKind::Alter ||
                                   q.kind == quesail::sql::compiler::StatementKind::Drop ||
                                   q.kind == quesail::sql::compiler::StatementKind::Rename);
      if (isDdl || q.useSchema.has_value()) {
        (void)scriptCtx->observe(comp.model, root);
        scriptDirty = true;
      }
    }
  };
  for (std::size_t i = 0; i < slices.size() && i < maxStatements; ++i) {
    if (options.shouldStop && options.shouldStop()) break;
    const Slice &sl = slices[i];
    // Preserve exact leading bytes from sl.absBegin so offsets map 1:1.
    const std::string stmtSql(source.substr(sl.absBegin, sl.absEnd - sl.absBegin));
    const auto activeNames = scriptCtx ? scriptCtx->namesAtStatement(names) : names;
    if (sl.hasMalformedLex) {
      catalogBarrier = true;
      auto comp = quesail::sql::compiler::compile(dialect, stmtSql, malformedOpts, nullptr, activeNames);
      if (comp) {
        for (const auto &d : comp->diagnostics) appendDiag(d, sl.absBegin, false);
        if (lintOpts.enabled) {
          auto lds = quesail::sql::optimizer::lintSql(
              comp->dialect, stmtSql, *comp, nullptr, {activeNames.database, activeNames.schema}, lintOpts);
          for (const auto &ld : lds) appendDiag(ld, sl.absBegin, true);
          appendCstLint(stmtSql, sl.absBegin, malformedOpts);
        }
      }
      markUnparsedCreate(stmtSql, activeNames);
      continue;
    }

    const quesail::sql::compiler::CatalogSnapshot *activeCatalog =
        catalogBarrier ? nullptr : (scriptCtx ? static_cast<const quesail::sql::compiler::CatalogSnapshot *>(&*scriptCtx) : catalog);
    if (!scriptDirty && stmtSql.size() <= 32768) {
      auto cached = activeGraph->analyzeSingleStatement(
          stmtSql, dialect, cacheLangOpts, catalogBarrier ? nullptr : catalog, catalogVersion, activeNames, lintOpts,
          /*prefixStateHash=*/0, /*computeInlayHints=*/false, /*computeQuickFixes=*/true,
          "<desktop-editor>");
      if (cached && cached->compilation) {
        if (activeCatalog && cached->compilation->syntaxValid) out.metadataUsed = true;
        if (!cached->compilation->syntaxValid) {
          markUnparsedCreate(stmtSql, activeNames);
          catalogBarrier = true;
        } else {
          observeSliceModel(*cached->compilation);
        }
        for (const auto &d : cached->compilation->diagnostics) appendDiag(d, sl.absBegin, false);
        if (lintOpts.enabled) {
          for (const auto &ld : cached->lintDiagnostics) appendDiag(ld, sl.absBegin, true);
          if (!cached->compilation->syntaxValid) appendCstLint(stmtSql, sl.absBegin, cacheLangOpts);
          else augmentDesktopDiagnosticsV16(dialect, cacheLangOpts.extension, stmtSql, sl.absBegin, activeCatalog, activeNames, appendDiag, out.quickFixes);
        }
        for (const auto &qf : cached->quickFixes) out.quickFixes.emplace_back(sl.absBegin, qf);
      } else {
        markUnparsedCreate(stmtSql, activeNames);
        catalogBarrier = true;
      }
    } else {
      auto comp = quesail::sql::compiler::compile(dialect, stmtSql, cacheLangOpts, activeCatalog, activeNames);
      if (comp) {
        if (activeCatalog && comp->syntaxValid) out.metadataUsed = true;
        if (!comp->syntaxValid) {
          markUnparsedCreate(stmtSql, activeNames);
          catalogBarrier = true;
        } else {
          observeSliceModel(*comp);
        }
        for (const auto &d : comp->diagnostics) appendDiag(d, sl.absBegin, false);
        if (lintOpts.enabled) {
          auto lds = quesail::sql::optimizer::lintSql(
              comp->dialect, stmtSql, *comp, comp->syntaxValid ? activeCatalog : nullptr, {activeNames.database, activeNames.schema}, lintOpts);
          for (const auto &ld : lds) appendDiag(ld, sl.absBegin, true);
          if (!comp->syntaxValid) appendCstLint(stmtSql, sl.absBegin, cacheLangOpts);
          else augmentDesktopDiagnosticsV16(dialect, cacheLangOpts.extension, stmtSql, sl.absBegin, activeCatalog, activeNames, appendDiag, out.quickFixes);
        }
      } else {
        markUnparsedCreate(stmtSql, activeNames);
        catalogBarrier = true;
      }
    }
  }
  return out;
}

void mergeIsolatedScriptDiagnostics(
    IsolatedScriptDiagnostics &&isolated,
    std::vector<quesail::sql::compiler::Diagnostic> &diagnostics,
    std::vector<bool> &catalogMarks,
    std::vector<bool> &recoveredMarks,
    std::vector<std::pair<std::size_t, quesail::sql::compiler::QuickFix>> &rawFixes,
    bool &metadataUsed,
    std::size_t maxDiagnostics) {
  std::vector<quesail::sql::compiler::Diagnostic> merged;
  std::vector<bool> mergedCatalog;
  for (const auto &d : diagnostics) {
    if (d.message.rfind("疑似中文", 0) == 0 && merged.size() < maxDiagnostics) {
      merged.push_back(d);
      mergedCatalog.push_back(false);
    }
  }
  for (std::size_t i = 0; i < isolated.diagnostics.size(); ++i) {
    const auto &d = isolated.diagnostics[i];
    const bool dup = std::any_of(merged.begin(), merged.end(), [&](const auto &old) {
      return old.code == d.code && old.ruleId == d.ruleId &&
             old.range.begin == d.range.begin && old.range.end == d.range.end &&
             old.message == d.message;
    });
    if (!dup && merged.size() < maxDiagnostics) {
      merged.push_back(std::move(isolated.diagnostics[i]));
      mergedCatalog.push_back(i < isolated.catalogMarks.size() ? isolated.catalogMarks[i] : false);
    }
  }
  diagnostics = std::move(merged);
  catalogMarks = std::move(mergedCatalog);
  recoveredMarks.assign(diagnostics.size(), false);
  for (auto &qf : isolated.quickFixes) rawFixes.push_back(std::move(qf));
  metadataUsed = metadataUsed || isolated.metadataUsed;
}

} // namespace quesail::desktop
