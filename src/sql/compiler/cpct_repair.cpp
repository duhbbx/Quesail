// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/cpct_repair.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/recovery_set.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <string>

namespace quesail::sql::compiler {
namespace {

std::string toUpperWord(std::string_view s) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

bool isSym(const Token &tok, std::string_view sym) {
  return tok.kind == TokenKind::Symbol && tok.value == sym;
}

bool isValueLike(const Token &tok) {
  return tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier ||
         tok.kind == TokenKind::Number || tok.kind == TokenKind::String;
}

std::string applySingleEdit(std::string_view source, const TextEdit &edit) {
  std::string out;
  const std::size_t b = std::min(edit.range.begin, source.size());
  const std::size_t e = std::min(std::max(edit.range.end, b), source.size());
  out.reserve(source.size() + edit.replacement.size());
  out.append(source.data(), b);
  out.append(edit.replacement);
  out.append(source.data() + e, source.size() - e);
  return out;
}

std::size_t errorCountOf(const Compilation &comp) {
  std::size_t count = 0;
  for (const auto &d : comp.diagnostics) {
    if (d.severity == DiagnosticSeverity::Error) ++count;
  }
  return count;
}

struct CandidateRepair {
  std::string id;
  std::string title;
  int cost = 1;
  TextEdit edit;
};

} // namespace

std::vector<QuickFix> suggestLocalSyntaxRepairs(
    Dialect dialect,
    std::string_view source,
    const std::vector<Token> &tokens,
    const Diagnostic &diag,
    std::size_t baselineErrorCount,
    const LanguageOptions &options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names) {
  std::vector<QuickFix> fixes;
  if (tokens.empty() || source.empty()) return fixes;

  // Build non-comment token slice and locate the token nearest diag.range.begin.
  std::vector<const Token *> toks;
  toks.reserve(tokens.size());
  for (const auto &t : tokens) {
    if (t.kind != TokenKind::Comment) toks.push_back(&t);
  }
  if (toks.empty()) return fixes;

  std::size_t center = 0;
  while (center + 1 < toks.size() && toks[center]->kind != TokenKind::End &&
         toks[center]->range.end < diag.range.begin) {
    ++center;
  }

  const std::size_t winBegin = center > 8 ? center - 8 : 0;
  const std::size_t winEnd = std::min(toks.size(), center + 9);

  std::vector<CandidateRepair> candidates;
  candidates.reserve(20);

  // 1. Delete stray comma before clause anchor or closing paren (cost 1).
  for (std::size_t i = winBegin; i + 1 < winEnd; ++i) {
    if (isSym(*toks[i], ",")) {
      const auto nextUpper = toUpperWord(toks[i + 1]->value);
      if (toks[i + 1]->kind == TokenKind::End ||
          RecoverySet::queryClauseBoundary().matches(nextUpper)) {
        candidates.push_back({
            "cpct.delete_trailing_comma",
            "Delete stray trailing comma",
            1,
            {toks[i]->range, ""},
        });
      }
    }
  }

  // 2. Delete redundant/misplaced semicolon (cost 1).
  for (std::size_t i = winBegin; i < winEnd; ++i) {
    if (!isSym(*toks[i], ";")) continue;
    const bool dupSemi = (i + 1 < toks.size() && isSym(*toks[i + 1], ";"));
    const bool beforeClause =
        (i + 1 < toks.size() && toks[i + 1]->kind == TokenKind::Word &&
         RecoverySet::queryClauseBoundary().matches(toUpperWord(toks[i + 1]->value)) &&
         toUpperWord(toks[i + 1]->value) != "SELECT");
    if (dupSemi || beforeClause) {
      candidates.push_back({
          "cpct.delete_stray_semicolon",
          "Delete stray semicolon",
          1,
          {toks[i]->range, ""},
      });
    }
  }

  // 3. Insert missing closing parenthesis when paren balance > 0 (cost 1).
  int balance = 0;
  for (const auto *t : toks) {
    if (isSym(*t, "(")) ++balance;
    else if (isSym(*t, ")")) --balance;
  }
  if (balance > 0) {
    // Prefer inserting right before a clause boundary or EOF in the local window.
    std::size_t insertPos = toks.back()->range.begin;
    for (std::size_t i = center; i < winEnd; ++i) {
      if (toks[i]->kind == TokenKind::End ||
          (toks[i]->kind == TokenKind::Word &&
           RecoverySet::queryClauseBoundary().matches(toUpperWord(toks[i]->value))) ||
          isSym(*toks[i], ";")) {
        insertPos = toks[i]->range.begin;
        break;
      }
    }
    const bool needLeadingSpace =
        insertPos > 0 && insertPos <= source.size() && source[insertPos - 1] == ' ';
    const std::size_t atPos = needLeadingSpace ? insertPos - 1 : insertPos;
    candidates.push_back({
        "cpct.insert_close_paren",
        "Insert missing ')'",
        1,
        {{atPos, atPos}, ")"},
    });
  }

  // 4. Insert missing comma between adjacent value-like tokens inside window (cost 1).
  for (std::size_t i = winBegin; i + 1 < winEnd; ++i) {
    if (isValueLike(*toks[i]) && isValueLike(*toks[i + 1])) {
      const std::string u1 = toUpperWord(toks[i]->value);
      const std::string u2 = toUpperWord(toks[i + 1]->value);
      if (RecoverySet::queryClauseBoundary().matches(u1) ||
          RecoverySet::queryClauseBoundary().matches(u2) ||
          u1 == "SELECT" || u1 == "AS" || u2 == "AS" ||
          u1 == "AND" || u1 == "OR" || u2 == "AND" || u2 == "OR" ||
          u1 == "NOT" || u1 == "IS" || u2 == "IS" || u2 == "IN" || u1 == "IN") {
        continue;
      }
      const std::size_t pos = toks[i]->range.end;
      candidates.push_back({
          "cpct.insert_missing_comma",
          "Insert missing ','",
          1,
          {{pos, pos}, ","},
      });
    }
  }

  // Bounded BFS verification (max 16 probes).
  std::sort(candidates.begin(), candidates.end(),
            [](const CandidateRepair &a, const CandidateRepair &b) {
              return a.cost < b.cost;
            });

  std::set<std::string> seenEdits;
  std::size_t probes = 0;
  constexpr std::size_t kMaxProbes = 16;
  const std::size_t targetErrors = baselineErrorCount > 0 ? baselineErrorCount : 1;

  for (const auto &cand : candidates) {
    if (probes >= kMaxProbes) break;
    const std::string key = std::to_string(cand.edit.range.begin) + ":" +
                            std::to_string(cand.edit.range.end) + ":" +
                            cand.edit.replacement;
    if (!seenEdits.insert(key).second) continue;
    ++probes;
    const std::string patched = applySingleEdit(source, cand.edit);
    const auto recomp = compile(dialect, patched, options, catalog, names);
    if (!recomp) continue;
    const std::size_t afterErrors = errorCountOf(*recomp);
    if (afterErrors < targetErrors || (recomp->syntaxValid && afterErrors == 0)) {
      QuickFix fix;
      fix.id = cand.id;
      fix.title = cand.title;
      fix.isPreferred = fixes.empty() && afterErrors == 0;
      fix.edits.push_back(cand.edit);
      fixes.push_back(std::move(fix));
      if (fixes.size() >= 4) break;
    }
  }

  return fixes;
}

} // namespace quesail::sql::compiler
