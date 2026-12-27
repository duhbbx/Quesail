#include "quesail/sql/optimizer/query_graph.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/optimizer/lint_cst_rules.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

inline void fnvStep(std::uint64_t &h, unsigned char byte) {
  h ^= byte;
  h *= 1099511628211ULL;
}

inline void fnvU64(std::uint64_t &h, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    fnvStep(h, static_cast<unsigned char>((v >> (i * 8)) & 0xffU));
}

inline void fnvStr(std::uint64_t &h, std::string_view s) {
  fnvU64(h, s.size());
  for (unsigned char c : s) fnvStep(h, c);
}

// Compute a normalized semantic fingerprint ignoring whitespace and comments
// so formatting/comment-only edits preserve identical semantic identity.
std::uint64_t semanticTokenFingerprint(std::string_view src) {
  std::uint64_t h = 14695981039346656037ULL;
  std::size_t i = 0;
  while (i < src.size()) {
    const unsigned char c = static_cast<unsigned char>(src[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (c == '-' && i + 1 < src.size() && src[i + 1] == '-') {
      i += 2;
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
      i = (i + 1 < src.size()) ? i + 2 : src.size();
      continue;
    }
    if (c == '\'' || c == '"' || c == '`') {
      const char quote = static_cast<char>(c);
      fnvStep(h, c);
      ++i;
      while (i < src.size()) {
        const char ch = src[i++];
        fnvStep(h, static_cast<unsigned char>(ch));
        if (ch == quote) {
          if (i < src.size() && src[i] == quote) {
            fnvStep(h, static_cast<unsigned char>(quote));
            ++i;
          } else {
            break;
          }
        }
      }
      fnvStep(h, 0x1e);
      continue;
    }
    if (std::isalnum(c) || c == '_' || c == '$') {
      while (i < src.size()) {
        const unsigned char ch = static_cast<unsigned char>(src[i]);
        if (!std::isalnum(ch) && ch != '_' && ch != '$') break;
        fnvStep(h, static_cast<unsigned char>(std::toupper(ch)));
        ++i;
      }
      fnvStep(h, 0x1f);
      continue;
    }
    fnvStep(h, c);
    fnvStep(h, 0x1d);
    ++i;
  }
  return h;
}

std::vector<compiler::SourceRange> collectSemanticTokenSpans(std::string_view src) {
  std::vector<compiler::SourceRange> spans;
  std::size_t i = 0;
  while (i < src.size()) {
    const unsigned char c = static_cast<unsigned char>(src[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (c == '-' && i + 1 < src.size() && src[i + 1] == '-') {
      i += 2;
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
      i = (i + 1 < src.size()) ? i + 2 : src.size();
      continue;
    }
    const std::size_t begin = i;
    if (c == '\'' || c == '"' || c == '`') {
      const char quote = static_cast<char>(c);
      ++i;
      while (i < src.size()) {
        const char ch = src[i++];
        if (ch == quote) {
          if (i < src.size() && src[i] == quote) {
            ++i;
          } else {
            break;
          }
        }
      }
      spans.push_back({begin, i});
      continue;
    }
    if (std::isalnum(c) || c == '_' || c == '$') {
      while (i < src.size()) {
        const unsigned char ch = static_cast<unsigned char>(src[i]);
        if (!std::isalnum(ch) && ch != '_' && ch != '$') break;
        ++i;
      }
      spans.push_back({begin, i});
      continue;
    }
    ++i;
    spans.push_back({begin, i});
  }
  return spans;
}

std::size_t remapOffsetViaTokens(const std::vector<compiler::SourceRange> &oldSpans,
                                 const std::vector<compiler::SourceRange> &newSpans,
                                 std::size_t off,
                                 bool isEnd,
                                 std::size_t newLen) {
  if (oldSpans.empty() || newSpans.size() != oldSpans.size())
    return std::min(off, newLen);
  if (isEnd) {
    auto it = std::lower_bound(
        oldSpans.begin(), oldSpans.end(), off,
        [](const compiler::SourceRange &s, std::size_t v) { return s.end < v; });
    if (it != oldSpans.end()) {
      const std::size_t idx = static_cast<std::size_t>(it - oldSpans.begin());
      if (off > it->begin && off <= it->end) {
        const std::size_t delta = off - it->begin;
        return std::min(newSpans[idx].end, newSpans[idx].begin + delta);
      }
      if (off <= it->begin) {
        return idx > 0 ? newSpans[idx - 1].end : std::min(off, newSpans[0].begin);
      }
    }
    return newSpans.back().end;
  }
  auto it = std::lower_bound(
      oldSpans.begin(), oldSpans.end(), off,
      [](const compiler::SourceRange &s, std::size_t v) { return s.end <= v; });
  if (it == oldSpans.end()) return newSpans.back().end;
  const std::size_t idx = static_cast<std::size_t>(it - oldSpans.begin());
  if (off >= it->begin && off < it->end) {
    const std::size_t delta = off - it->begin;
    return std::min(newSpans[idx].end, newSpans[idx].begin + delta);
  }
  return newSpans[idx].begin;
}

bool remapDiagnosticsAndFixes(std::string_view oldText,
                              std::string_view newText,
                              std::vector<compiler::Diagnostic> &diags,
                              std::vector<compiler::QuickFix> *fixes) {
  if (oldText == newText) return true;
  if (diags.empty() && (!fixes || fixes->empty())) return true;
  const auto oldSpans = collectSemanticTokenSpans(oldText);
  const auto newSpans = collectSemanticTokenSpans(newText);
  if (oldSpans.size() != newSpans.size()) return false;
  const std::size_t newLen = newText.size();
  auto remapRange = [&](compiler::SourceRange &r) {
    if (r.begin == 0 && r.end == 0) return;
    if (r.end < r.begin) r.end = r.begin;
    const std::size_t nb = remapOffsetViaTokens(oldSpans, newSpans, r.begin, false, newLen);
    const std::size_t ne = (r.end == r.begin)
                               ? nb
                               : remapOffsetViaTokens(oldSpans, newSpans, r.end, true, newLen);
    r.begin = nb;
    r.end = std::max(nb, ne);
  };
  for (auto &d : diags) {
    remapRange(d.range);
    for (auto &qf : d.quickFixes) {
      for (auto &ed : qf.edits) remapRange(ed.range);
    }
  }
  if (fixes) {
    for (auto &qf : *fixes) {
      for (auto &ed : qf.edits) remapRange(ed.range);
    }
  }
  return true;
}

enum class SigTokKind : std::uint8_t { Word, Quoted, Punct, DollarQuote, End };

struct SigTok {
  SigTokKind kind = SigTokKind::End;
  std::string_view raw;
};

bool isIdentStartCh(unsigned char c) {
  return std::isalpha(c) || c == '_';
}

bool isIdentCharCh(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$';
}

bool kwEq(const SigTok &tok, std::string_view upperKw) {
  if (tok.kind != SigTokKind::Word || tok.raw.size() != upperKw.size()) return false;
  for (std::size_t i = 0; i < upperKw.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(tok.raw[i]))) != upperKw[i])
      return false;
  }
  return true;
}

SigTok nextSigTok(std::string_view src, std::size_t &pos) {
  while (pos < src.size()) {
    const unsigned char c = static_cast<unsigned char>(src[pos]);
    if (std::isspace(c)) {
      ++pos;
      continue;
    }
    if (c == '-' && pos + 1 < src.size() && src[pos + 1] == '-') {
      pos += 2;
      while (pos < src.size() && src[pos] != '\n') ++pos;
      continue;
    }
    if (c == '/' && pos + 1 < src.size() && src[pos + 1] == '*') {
      pos += 2;
      while (pos + 1 < src.size() && !(src[pos] == '*' && src[pos + 1] == '/')) ++pos;
      pos = (pos + 1 < src.size()) ? pos + 2 : src.size();
      continue;
    }
    if (c == '\'' || c == '"' || c == '`') {
      const std::size_t start = pos;
      const char quote = static_cast<char>(c);
      ++pos;
      while (pos < src.size()) {
        const char ch = src[pos++];
        if (ch == quote) {
          if (pos < src.size() && src[pos] == quote) {
            ++pos;
          } else {
            break;
          }
        }
      }
      return {SigTokKind::Quoted, src.substr(start, pos - start)};
    }
    if (c == '$') {
      std::size_t tagEnd = pos + 1;
      if (tagEnd < src.size() && src[tagEnd] == '$') {
        tagEnd += 1;
      } else if (tagEnd < src.size() && isIdentStartCh(static_cast<unsigned char>(src[tagEnd]))) {
        ++tagEnd;
        while (tagEnd < src.size() && isIdentCharCh(static_cast<unsigned char>(src[tagEnd])))
          ++tagEnd;
        if (tagEnd < src.size() && src[tagEnd] == '$') ++tagEnd;
        else tagEnd = pos;
      } else {
        tagEnd = pos;
      }
      if (tagEnd > pos) {
        const std::string_view tag = src.substr(pos, tagEnd - pos);
        const std::size_t closePos = src.find(tag, tagEnd);
        const std::size_t start = pos;
        pos = (closePos == std::string_view::npos) ? src.size() : (closePos + tag.size());
        return {SigTokKind::DollarQuote, src.substr(start, pos - start)};
      }
    }
    if (std::isalnum(c) || c == '_' || c == '$') {
      const std::size_t start = pos;
      while (pos < src.size() && isIdentCharCh(static_cast<unsigned char>(src[pos]))) ++pos;
      return {SigTokKind::Word, src.substr(start, pos - start)};
    }
    return {SigTokKind::Punct, src.substr(pos++, 1)};
  }
  return {SigTokKind::End, {}};
}

SigTok peekSigTok(std::string_view src, std::size_t pos) {
  std::size_t copy = pos;
  return nextSigTok(src, copy);
}

void hashSigTok(std::uint64_t &h, const SigTok &tok) {
  if (tok.kind == SigTokKind::Word) {
    for (unsigned char c : tok.raw)
      fnvStep(h, static_cast<unsigned char>(std::toupper(c)));
    fnvStep(h, 0x1f);
  } else if (tok.kind == SigTokKind::Quoted || tok.kind == SigTokKind::DollarQuote) {
    for (unsigned char c : tok.raw) fnvStep(h, c);
    fnvStep(h, 0x1e);
  } else if (tok.kind == SigTokKind::Punct) {
    for (unsigned char c : tok.raw) fnvStep(h, c);
    fnvStep(h, 0x1d);
  }
}

bool isCreateModifierKw(const SigTok &tok) {
  return kwEq(tok, "OR") || kwEq(tok, "REPLACE") || kwEq(tok, "ALTER") ||
         kwEq(tok, "EDITIONABLE") || kwEq(tok, "NONEDITIONABLE") ||
         kwEq(tok, "TEMPORARY") || kwEq(tok, "TEMP") ||
         kwEq(tok, "GLOBAL") || kwEq(tok, "LOCAL") ||
         kwEq(tok, "AGGREGATE") || kwEq(tok, "WINDOW") ||
         kwEq(tok, "SQL") || kwEq(tok, "SECURITY") ||
         kwEq(tok, "DEFINER") || kwEq(tok, "INVOKER") ||
         kwEq(tok, "EXTERNAL") || kwEq(tok, "PUBLIC") || kwEq(tok, "PRIVATE");
}

bool isEndCompoundQualifier(const SigTok &tok) {
  return kwEq(tok, "IF") || kwEq(tok, "LOOP") || kwEq(tok, "REPEAT") ||
         kwEq(tok, "WHILE") || kwEq(tok, "FOR") || kwEq(tok, "TRY") ||
         kwEq(tok, "CATCH");
}

bool isPackageMemberStartKw(const SigTok &tok) {
  return kwEq(tok, "PROCEDURE") || kwEq(tok, "FUNCTION") || kwEq(tok, "BEGIN") ||
         kwEq(tok, "END") || kwEq(tok, "CREATE") || kwEq(tok, "TYPE") ||
         kwEq(tok, "SUBTYPE") || kwEq(tok, "CURSOR") || kwEq(tok, "PRAGMA") ||
         kwEq(tok, "CONSTANT");
}

// Level-2 signature digest: hashes all semantic tokens outside routine/package
// implementation bodies, preserving CREATE [OR REPLACE] PROCEDURE/FUNCTION/PACKAGE
// headers, parameter lists, return types, and package member signatures while
// ignoring edits strictly inside BEGIN..END or dollar-quoted routine bodies.
std::uint64_t computeSignatureDigest(std::string_view src) {
  std::uint64_t h = 14695981039346656037ULL;
  enum class Mode {
    Normal,
    RoutineHeader,
    PackageBodyHeader,
    PackageBodyMembers,
    PackageMemberHeader,
    RoutineBody
  };

  Mode mode = Mode::Normal;
  Mode bodyReturnMode = Mode::Normal;
  bool sawCreate = false;
  int headerParenDepth = 0;
  int pendingBegins = 0;
  int bodyDepth = 0;
  bool sawNestedRoutine = false;
  int nestedParenDepth = 0;
  std::size_t pos = 0;

  while (true) {
    const SigTok tok = nextSigTok(src, pos);
    if (tok.kind == SigTokKind::End) break;

    if (mode == Mode::Normal) {
      hashSigTok(h, tok);
      if (kwEq(tok, "CREATE")) {
        sawCreate = true;
      } else if (sawCreate) {
        if (kwEq(tok, "PROCEDURE") || kwEq(tok, "FUNCTION") || kwEq(tok, "TRIGGER")) {
          sawCreate = false;
          headerParenDepth = 0;
          mode = Mode::RoutineHeader;
        } else if (kwEq(tok, "PACKAGE")) {
          sawCreate = false;
          const SigTok next = peekSigTok(src, pos);
          if (kwEq(next, "BODY")) {
            mode = Mode::PackageBodyHeader;
          }
        } else if (!isCreateModifierKw(tok) && tok.kind != SigTokKind::Punct) {
          sawCreate = false;
        }
      }
      if (tok.kind == SigTokKind::Punct && tok.raw == ";") sawCreate = false;
      continue;
    }

    if (mode == Mode::PackageBodyHeader) {
      hashSigTok(h, tok);
      if (kwEq(tok, "IS") || kwEq(tok, "AS")) {
        mode = Mode::PackageBodyMembers;
      } else if (tok.kind == SigTokKind::Punct && tok.raw == ";") {
        mode = Mode::Normal;
      }
      continue;
    }

    if (mode == Mode::PackageBodyMembers) {
      if (kwEq(tok, "PROCEDURE") || kwEq(tok, "FUNCTION")) {
        hashSigTok(h, tok);
        headerParenDepth = 0;
        mode = Mode::PackageMemberHeader;
      } else if (kwEq(tok, "BEGIN")) {
        bodyReturnMode = Mode::PackageBodyMembers;
        pendingBegins = 0;
        bodyDepth = 1;
        sawNestedRoutine = false;
        mode = Mode::RoutineBody;
      } else if (kwEq(tok, "END")) {
        hashSigTok(h, tok);
        const SigTok next = peekSigTok(src, pos);
        if (next.kind == SigTokKind::Word && !isPackageMemberStartKw(next))
          nextSigTok(src, pos);
        const SigTok semi = peekSigTok(src, pos);
        if (semi.kind == SigTokKind::Punct && semi.raw == ";")
          nextSigTok(src, pos);
        mode = Mode::Normal;
      } else {
        hashSigTok(h, tok);
      }
      continue;
    }

    if (mode == Mode::RoutineHeader || mode == Mode::PackageMemberHeader) {
      const bool isPkgMember = (mode == Mode::PackageMemberHeader);
      if (tok.kind == SigTokKind::Punct && tok.raw == "(") {
        ++headerParenDepth;
        hashSigTok(h, tok);
        continue;
      }
      if (tok.kind == SigTokKind::Punct && tok.raw == ")") {
        if (headerParenDepth > 0) --headerParenDepth;
        hashSigTok(h, tok);
        continue;
      }
      if (headerParenDepth == 0) {
        if (kwEq(tok, "IS") || kwEq(tok, "AS")) {
          hashSigTok(h, tok);
          const SigTok next = peekSigTok(src, pos);
          if (!isPkgMember &&
              (next.kind == SigTokKind::DollarQuote || next.kind == SigTokKind::Quoted)) {
            nextSigTok(src, pos); // skip dollar/string-quoted routine body
            mode = Mode::Normal;
          } else {
            bodyReturnMode = isPkgMember ? Mode::PackageBodyMembers : Mode::Normal;
            pendingBegins = 1;
            bodyDepth = 0;
            sawNestedRoutine = false;
            mode = Mode::RoutineBody;
          }
          continue;
        }
        if (kwEq(tok, "BEGIN")) {
          bodyReturnMode = isPkgMember ? Mode::PackageBodyMembers : Mode::Normal;
          pendingBegins = 0;
          bodyDepth = 1;
          sawNestedRoutine = false;
          mode = Mode::RoutineBody;
          continue;
        }
        if (tok.kind == SigTokKind::Punct && tok.raw == ";") {
          hashSigTok(h, tok);
          mode = isPkgMember ? Mode::PackageBodyMembers : Mode::Normal;
          continue;
        }
      }
      hashSigTok(h, tok);
      continue;
    }

    // Mode::RoutineBody: skip implementation tokens while matching BEGIN/CASE..END
    if (bodyDepth == 0) {
      if (kwEq(tok, "BEGIN")) {
        bodyDepth = 1;
        if (pendingBegins > 0) --pendingBegins;
      } else if (kwEq(tok, "PROCEDURE") || kwEq(tok, "FUNCTION")) {
        sawNestedRoutine = true;
        nestedParenDepth = 0;
      } else if (sawNestedRoutine) {
        if (tok.kind == SigTokKind::Punct && tok.raw == "(") {
          ++nestedParenDepth;
        } else if (tok.kind == SigTokKind::Punct && tok.raw == ")") {
          if (nestedParenDepth > 0) --nestedParenDepth;
        } else if (nestedParenDepth == 0) {
          if (kwEq(tok, "IS") || kwEq(tok, "AS")) {
            ++pendingBegins;
            sawNestedRoutine = false;
          } else if (tok.kind == SigTokKind::Punct && tok.raw == ";") {
            sawNestedRoutine = false;
          }
        }
      } else if (kwEq(tok, "END")) {
        mode = (bodyReturnMode == Mode::PackageBodyMembers) ? Mode::Normal : bodyReturnMode;
      }
      continue;
    }

    if (kwEq(tok, "BEGIN") || kwEq(tok, "CASE")) {
      ++bodyDepth;
    } else if (kwEq(tok, "END")) {
      const SigTok next = peekSigTok(src, pos);
      if (isEndCompoundQualifier(next)) {
        nextSigTok(src, pos);
        continue;
      }
      if (kwEq(next, "CASE")) nextSigTok(src, pos);
      --bodyDepth;
      if (bodyDepth == 0 && pendingBegins == 0) {
        const SigTok trailing = peekSigTok(src, pos);
        if (trailing.kind == SigTokKind::Word && !isPackageMemberStartKw(trailing))
          nextSigTok(src, pos);
        const SigTok semi = peekSigTok(src, pos);
        if (semi.kind == SigTokKind::Punct && semi.raw == ";")
          nextSigTok(src, pos);
        mode = bodyReturnMode;
      }
    }
  }
  return h;
}

std::uint64_t computeExternalOptionsHash(compiler::Dialect dialect,
                                         const compiler::LanguageOptions &lang,
                                         std::uint64_t catalogVersion,
                                         std::uint64_t workspaceRevision,
                                         const compiler::NameResolutionContext &names,
                                         const LintOptions &lint,
                                         std::uint64_t extraFlags = 0) {
  std::uint64_t h = 14695981039346656037ULL;
  fnvU64(h, extraFlags);
  fnvU64(h, static_cast<std::uint64_t>(dialect));
  fnvU64(h, static_cast<std::uint64_t>(lang.extension));
  fnvU64(h, lang.mysqlNoBackslashEscapes ? 1ULL : 0ULL);
  fnvU64(h, lang.mysqlPipesAsConcat ? 1ULL : 0ULL);
  fnvU64(h, lang.calciteExtensions ? 1ULL : 0ULL);
  fnvU64(h, catalogVersion);
  fnvU64(h, workspaceRevision);
  fnvStr(h, names.database);
  fnvStr(h, names.schema);
  fnvU64(h, lint.enabled ? 1ULL : 0ULL);
  fnvU64(h, lint.respectInlineSuppressions ? 1ULL : 0ULL);
  fnvU64(h, lint.maxDiagnostics);
  std::vector<std::string> disabled(lint.disabledRules.begin(), lint.disabledRules.end());
  std::sort(disabled.begin(), disabled.end());
  fnvU64(h, disabled.size());
  for (const auto &r : disabled) fnvStr(h, r);
  std::vector<std::pair<std::string, LintSeverity>> sev(
      lint.ruleSeverities.begin(), lint.ruleSeverities.end());
  std::sort(sev.begin(), sev.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
  fnvU64(h, sev.size());
  for (const auto &kv : sev) {
    fnvStr(h, kv.first);
    fnvU64(h, static_cast<std::uint64_t>(kv.second));
  }
  return h;
}

} // namespace

SqlQueryGraph::SqlQueryGraph(StatementCompilationCacheConfig cacheConfig)
    : cache_(cacheConfig) {}

void SqlQueryGraph::setDocumentText(std::string uri, std::string text) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = std::move(uri);
  if (doc.text == text && doc.cstRoot) return;
  doc.text = std::move(text);
  doc.inputRev = revision_;
  ++durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::Low)];
  if (!doc.producedObjects.empty()) {
    syncProducerSignatureLocked(doc, computeSignatureDigest(doc.text), true);
  }
}

cst::BlockCstReuseStats SqlQueryGraph::applyIncrementalEdit(
    const std::string &uri,
    std::size_t oldBegin,
    std::size_t oldEnd,
    std::string_view replacement) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;

  const bool hadPrior = (doc.cstRoot != nullptr || !doc.text.empty());
  const bool needEngineInit =
      (!doc.blockEngine || doc.blockEngineDialect != doc.dialect ||
       doc.blockEngineExtension != doc.langOptions.extension ||
       doc.blockEngine->text() != doc.text);
  if (needEngineInit) {
    doc.blockEngine = std::make_unique<cst::IncrementalBlockCstEngine>(
        doc.dialect, doc.text, doc.langOptions, cst::GreenNodeCacheConfig{}, blockCacheConfig_);
    doc.blockEngineDialect = doc.dialect;
    doc.blockEngineExtension = doc.langOptions.extension;
    doc.cstRoot = doc.blockEngine->greenRoot();
    if (!doc.hasSemanticFp && !doc.text.empty()) {
      doc.lastSemanticFingerprint = semanticTokenFingerprint(doc.text);
      doc.hasSemanticFp = true;
    }
    if (!doc.hasSignatureDigest && !doc.text.empty()) {
      doc.signatureDigest = computeSignatureDigest(doc.text);
      doc.hasSignatureDigest = true;
    }
  }

  const std::uint64_t prevFp = doc.lastSemanticFingerprint;
  const bool hadPrevFp = doc.hasSemanticFp;
  const std::uint64_t prevSig = doc.signatureDigest;
  const bool hadPrevSig = doc.hasSignatureDigest;

  const std::size_t clampedBegin = std::min(oldBegin, doc.text.size());
  const std::size_t clampedEnd = std::max(clampedBegin, std::min(oldEnd, doc.text.size()));
  const cst::BlockCstReuseStats reuse = doc.blockEngine->applyEdit(
      clampedBegin, clampedEnd, std::string(replacement));

  ++stats_.incrementalBlockEdits;
  stats_.incrementalBlockReusedNodes += reuse.reusedGreenNodes;
  stats_.incrementalBlockTotalNodes += reuse.totalGreenNodes;
  stats_.incrementalBlockReusedBlocks += reuse.reusedBlocks;

  const bool sameDialect = (doc.dialectRev <= doc.cstVerifiedAt);
  doc.text = doc.blockEngine->text();
  doc.cstRoot = doc.blockEngine->greenRoot();
  doc.inputRev = revision_;
  doc.cstVerifiedAt = revision_;
  ++durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::Low)];

  const std::uint64_t newFp = semanticTokenFingerprint(doc.text);
  const std::uint64_t newSig = computeSignatureDigest(doc.text);
  const bool level1Cutoff = (hadPrior && hadPrevFp && newFp == prevFp && sameDialect);
  const bool level2Cutoff =
      (!level1Cutoff && hadPrior && hadPrevSig && newSig == prevSig && sameDialect);

  doc.lastSemanticFingerprint = newFp;
  doc.hasSemanticFp = true;
  doc.signatureDigest = newSig;
  doc.hasSignatureDigest = true;

  if (level1Cutoff) {
    ++stats_.cstEarlyCutoffs;
  } else {
    if (level2Cutoff) ++stats_.signatureEarlyCutoffs;
    doc.cstChangedAt = revision_;
    ++stats_.cstRecomputes;
  }
  if (!doc.producedObjects.empty()) {
    syncProducerSignatureLocked(doc, newSig, true);
  }
  return reuse;
}

void SqlQueryGraph::setDocumentDialect(std::string uri, compiler::Dialect dialect,
                                       compiler::LanguageOptions lang) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = std::move(uri);
  const bool same = (doc.dialect == dialect && doc.langOptions.extension == lang.extension &&
                     doc.langOptions.mysqlNoBackslashEscapes == lang.mysqlNoBackslashEscapes &&
                     doc.langOptions.mysqlPipesAsConcat == lang.mysqlPipesAsConcat &&
                     doc.langOptions.calciteExtensions == lang.calciteExtensions);
  doc.dialect = dialect;
  doc.langOptions = std::move(lang);
  if (!same || !doc.cstRoot) {
    doc.inputRev = revision_;
    doc.dialectRev = revision_;
    doc.cstChangedAt = revision_;
    if (!same) ++durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::High)];
  }
}

void SqlQueryGraph::setCatalogSnapshot(std::uint64_t catalogVersion,
                                       const compiler::CatalogSnapshot *catalog,
                                       compiler::NameResolutionContext names) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  const auto diff = catalogTracker_.sync(revision_, catalog, names);
  stats_.catalogTrackedTables = diff.trackedTables;
  catalogVersion_ = catalogVersion;
  catalog_ = catalog;
  names_ = std::move(names);
  if (!diff.catalogContentChanged && !diff.fullReset) {
    ++stats_.catalogEarlyCutoffs;
    return;
  }
  ++durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::Medium)];
  catalogChangedAt_ = revision_;
}

void SqlQueryGraph::registerDocumentProducers(const std::string &uri,
                                              std::vector<std::string> objectNames) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  for (const auto &oldObj : doc.producedObjects) {
    auto pit = objectProducers_.find(oldObj);
    if (pit != objectProducers_.end() && pit->second == uri) objectProducers_.erase(pit);
  }
  doc.producedObjects.clear();
  for (const auto &raw : objectNames) {
    for (const auto &key : normalizeCatalogLookupKeys(raw)) {
      if (std::find(doc.producedObjects.begin(), doc.producedObjects.end(), key) ==
          doc.producedObjects.end()) {
        doc.producedObjects.push_back(key);
        objectProducers_[key] = uri;
      }
    }
  }
  if (!doc.text.empty()) {
    doc.lastProducerSig = (doc.hasSignatureDigest && doc.cstVerifiedAt >= doc.inputRev)
                              ? doc.signatureDigest
                              : computeSignatureDigest(doc.text);
    doc.hasProducerSig = true;
  }
}

void SqlQueryGraph::invalidateCatalogObjects(const std::vector<std::string> &objectNames) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  catalogTracker_.invalidateObjects(revision_, objectNames);
  catalogChangedAt_ = revision_;
  ++durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::Medium)];
}

void SqlQueryGraph::setLintOptions(LintOptions opts) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  lintOptions_ = std::move(opts);
  lintOptsChangedAt_ = revision_;
}

std::uint64_t SqlQueryGraph::bumpWorkspaceRevision() {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  ++workspaceRevision_;
  workspaceChangedAt_ = revision_;
  return workspaceRevision_;
}

void SqlQueryGraph::setWorkspaceRevision(std::uint64_t rev) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (rev == workspaceRevision_) return;
  ++revision_;
  workspaceRevision_ = rev;
  workspaceChangedAt_ = revision_;
}

std::uint64_t SqlQueryGraph::workspaceRevision() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return workspaceRevision_;
}

std::uint64_t SqlQueryGraph::bumpDurability(compiler::InputDurability durability) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  return ++durabilityRevs_[static_cast<std::size_t>(durability)];
}

std::uint64_t SqlQueryGraph::durabilityRevision(compiler::InputDurability durability) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return durabilityRevs_[static_cast<std::size_t>(durability)];
}

void SqlQueryGraph::setBlockCacheConfig(cst::BlockGreenCacheConfig config) {
  std::lock_guard<std::mutex> lock(mutex_);
  blockCacheConfig_ = config;
}

void SqlQueryGraph::removeDocument(std::string_view uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(std::string(uri));
  if (it != docs_.end()) {
    for (const auto &obj : it->second.producedObjects) {
      auto pit = objectProducers_.find(obj);
      if (pit != objectProducers_.end() && pit->second == it->first) objectProducers_.erase(pit);
    }
    if (it->second.activeCancel && !it->second.activeCancel->isCancelled()) {
      it->second.activeCancel->cancel();
      ++stats_.cancelledTasks;
    }
    docs_.erase(it);
  }
}

CancelToken SqlQueryGraph::beginEpoch(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  if (doc.activeCancel && !doc.activeCancel->isCancelled()) {
    doc.activeCancel->cancel();
    ++stats_.cancelledTasks;
  }
  ++doc.activeEpoch;
  doc.activeCancel = std::make_shared<CancelSource>(doc.activeEpoch);
  return doc.activeCancel->token();
}

void SqlQueryGraph::cancelActiveEpoch(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return;
  if (it->second.activeCancel && !it->second.activeCancel->isCancelled()) {
    it->second.activeCancel->cancel();
    ++stats_.cancelledTasks;
  }
}

bool SqlQueryGraph::isEpochCancelled(const CancelToken &token) const noexcept {
  return token.isCancelled();
}

void SqlQueryGraph::ensureCstLocked(DocumentState &doc) {
  if (doc.cstRoot && doc.cstVerifiedAt >= doc.inputRev) return;
  const bool hadPrior = (doc.cstRoot != nullptr || !doc.text.empty());
  const std::uint64_t prevFp = doc.lastSemanticFingerprint;
  const bool hadPrevFp = doc.hasSemanticFp;
  const std::uint64_t prevSig = doc.signatureDigest;
  const bool hadPrevSig = doc.hasSignatureDigest;
  const bool sameDialect = (doc.dialectRev <= doc.cstVerifiedAt);

  if (!doc.blockEngine || doc.blockEngineDialect != doc.dialect ||
      doc.blockEngineExtension != doc.langOptions.extension) {
    doc.blockEngine = std::make_unique<cst::IncrementalBlockCstEngine>(
        doc.dialect, doc.text, doc.langOptions, cst::GreenNodeCacheConfig{}, blockCacheConfig_);
    doc.blockEngineDialect = doc.dialect;
    doc.blockEngineExtension = doc.langOptions.extension;
  } else {
    doc.blockEngine->update(doc.text);
  }
  const std::uint64_t fp = semanticTokenFingerprint(doc.text);
  const std::uint64_t sig = computeSignatureDigest(doc.text);
  const bool unchangedSemantics = (hadPrior && hadPrevFp && fp == prevFp && sameDialect);
  const bool unchangedSignature =
      (!unchangedSemantics && hadPrior && hadPrevSig && sig == prevSig && sameDialect);
  doc.cstRoot = doc.blockEngine->greenRoot();
  doc.cstVerifiedAt = revision_;
  doc.lastSemanticFingerprint = fp;
  doc.hasSemanticFp = true;
  doc.signatureDigest = sig;
  doc.hasSignatureDigest = true;
  if (unchangedSemantics) {
    ++stats_.cstEarlyCutoffs;
  } else {
    if (unchangedSignature) ++stats_.signatureEarlyCutoffs;
    doc.cstChangedAt = revision_;
    ++stats_.cstRecomputes;
  }
  if (!doc.producedObjects.empty()) syncProducerSignatureLocked(doc, sig, false);
}

std::uint64_t SqlQueryGraph::effectiveProducerChangeRevLocked(
    const compiler::StatementDependencySet &deps) const {
  if (producerSigChangedAt_.empty()) return 0;
  std::uint64_t effective = 0;
  for (const auto &t : deps.tables) {
    const auto it = producerSigChangedAt_.find(t);
    if (it != producerSigChangedAt_.end() && it->second > effective) effective = it->second;
  }
  for (const auto &r : deps.routines) {
    const auto it = producerSigChangedAt_.find(r);
    if (it != producerSigChangedAt_.end() && it->second > effective) effective = it->second;
  }
  return effective;
}

void SqlQueryGraph::syncProducerSignatureLocked(DocumentState &doc,
                                                std::uint64_t newSig,
                                                bool countCutoff) {
  if (!doc.hasProducerSig) {
    doc.lastProducerSig = newSig;
    doc.hasProducerSig = true;
    return;
  }
  if (newSig == doc.lastProducerSig) {
    if (countCutoff) ++stats_.crossDocEarlyCutoffs;
    return;
  }
  doc.lastProducerSig = newSig;
  doc.producerChangedAt = revision_;
  for (const auto &obj : doc.producedObjects) producerSigChangedAt_[obj] = revision_;
}

void SqlQueryGraph::ensureAnalysisLocked(DocumentState &doc) {
  ensureCstLocked(doc);
  const std::uint64_t effectiveCatRev =
      doc.hasCatalogDeps ? catalogTracker_.effectiveCatalogChangeRev(doc.catalogDeps)
                         : catalogChangedAt_;
  const std::uint64_t effectiveProdRev =
      doc.hasCatalogDeps ? effectiveProducerChangeRevLocked(doc.catalogDeps) : 0;
  const std::uint64_t depRev = std::max(
      std::max(doc.cstChangedAt, effectiveCatRev),
      std::max(effectiveProdRev, std::max(lintOptsChangedAt_, workspaceChangedAt_)));
  if (doc.diagVerifiedAt >= depRev &&
      (!doc.text.empty() || doc.cachedAnalysis.totalStatements == 0)) {
    if (catalogChangedAt_ > doc.diagVerifiedAt && effectiveCatRev <= doc.diagVerifiedAt) {
      ++stats_.tableGranularCatalogSkips;
      ++stats_.durabilityFastSkips;
    }
    ++stats_.lintEarlyCutoffs;
    return;
  }
  doc.cachedAnalysis = cache_.analyzeScript(
      doc.cstRoot, doc.text, doc.dialect, doc.langOptions, catalog_, catalogVersion_,
      names_, lintOptions_, doc.uri.empty() ? std::string_view("<graph>") : std::string_view(doc.uri));
  doc.catalogDeps = collectDocumentDependencies(doc.cachedAnalysis, doc.cstRoot.get(), doc.text);
  doc.hasCatalogDeps = true;
  doc.diagVerifiedAt = revision_;
  doc.inlayVerifiedAt = revision_;
  ++stats_.compileRecomputes;
  ++stats_.lintRecomputes;
}

std::shared_ptr<const cst::GreenNode> SqlQueryGraph::parseCst(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return nullptr;
  ensureCstLocked(it->second);
  return it->second.cstRoot;
}

std::shared_ptr<const cst::GreenNode> SqlQueryGraph::cachedCst(
    const std::string &uri,
    std::string_view expectedText,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(uri);
  if (it == docs_.end()) return nullptr;
  const auto &doc = it->second;
  if (!doc.cstRoot || doc.text != expectedText || doc.dialect != dialect ||
      doc.langOptions.extension != lang.extension) {
    return nullptr;
  }
  return doc.cstRoot;
}

std::shared_ptr<const compiler::Compilation> SqlQueryGraph::cachedCompilation(
    const std::string &uri) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(uri);
  if (it == docs_.end()) return nullptr;
  const auto &doc = it->second;
  const std::uint64_t effectiveCatRev =
      doc.hasCatalogDeps ? catalogTracker_.effectiveCatalogChangeRev(doc.catalogDeps)
                         : catalogChangedAt_;
  const std::uint64_t effectiveProdRev =
      doc.hasCatalogDeps ? effectiveProducerChangeRevLocked(doc.catalogDeps) : 0;
  const std::uint64_t depRev =
      std::max(doc.cstChangedAt, std::max(effectiveCatRev, effectiveProdRev));
  if (!doc.cachedCompilationPtr || doc.compilationVerifiedAt < depRev ||
      doc.inputRev > doc.cstVerifiedAt) {
    return nullptr;
  }
  return doc.cachedCompilationPtr;
}

void SqlQueryGraph::storeCompilation(
    const std::string &uri,
    std::shared_ptr<const compiler::Compilation> compilation) {
  if (uri.empty() || !compilation) return;
  std::lock_guard<std::mutex> lock(mutex_);
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  doc.catalogDeps = compiler::extractStatementDependencies(*compilation);
  doc.hasCatalogDeps = true;
  doc.cachedCompilationPtr = std::move(compilation);
  doc.compilationVerifiedAt = revision_;
}

std::optional<compiler::SqlOutline> SqlQueryGraph::cachedOutline(
    const std::string &uri) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(uri);
  if (it == docs_.end()) return std::nullopt;
  const auto &doc = it->second;
  if (!doc.cachedOutlineData.has_value() || doc.outlineVerifiedAt < doc.inputRev ||
      doc.outlineDialect != doc.dialect ||
      doc.outlineExtension != doc.langOptions.extension) {
    return std::nullopt;
  }
  return doc.cachedOutlineData;
}

compiler::SqlOutline SqlQueryGraph::outline(const std::string &uri) {
  compiler::Dialect dialect{};
  std::string text;
  compiler::LanguageOptions lang;
  std::uint64_t expectedRev = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = docs_.find(uri);
    if (it == docs_.end()) return {};
    const auto &doc = it->second;
    if (doc.cachedOutlineData.has_value() && doc.outlineVerifiedAt >= doc.inputRev &&
        doc.outlineDialect == doc.dialect &&
        doc.outlineExtension == doc.langOptions.extension) {
      return *doc.cachedOutlineData;
    }
    dialect = doc.dialect;
    text = doc.text;
    lang = doc.langOptions;
    expectedRev = doc.inputRev;
  }
  compiler::SqlOutline built = compiler::outlineSql(dialect, text, lang);
  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = docs_.find(uri);
    if (it != docs_.end() && it->second.inputRev == expectedRev &&
        it->second.dialect == dialect &&
        it->second.langOptions.extension == lang.extension) {
      it->second.cachedOutlineData = built;
      it->second.outlineVerifiedAt = expectedRev;
      it->second.outlineDialect = dialect;
      it->second.outlineExtension = lang.extension;
    }
  }
  return built;
}

void SqlQueryGraph::storeOutline(
    const std::string &uri,
    compiler::SqlOutline outlineData,
    std::string_view text,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang) {
  if (uri.empty()) return;
  std::lock_guard<std::mutex> lock(mutex_);
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  if (doc.text != text) {
    ++revision_;
    doc.text.assign(text.data(), text.size());
    doc.inputRev = revision_;
  }
  doc.dialect = dialect;
  doc.langOptions = lang;
  doc.cachedOutlineData = std::move(outlineData);
  doc.outlineVerifiedAt = doc.inputRev;
  doc.outlineDialect = dialect;
  doc.outlineExtension = lang.extension;
}

std::uint64_t SqlQueryGraph::semanticTokenDigest(const std::string &uri) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(uri);
  if (it == docs_.end()) return 0;
  if (it->second.hasSemanticFp && it->second.cstVerifiedAt >= it->second.inputRev)
    return it->second.lastSemanticFingerprint;
  return semanticTokenFingerprint(it->second.text);
}

std::uint64_t SqlQueryGraph::signatureDigest(const std::string &uri) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = docs_.find(uri);
  if (it == docs_.end()) return 0;
  if (it->second.hasSignatureDigest && it->second.cstVerifiedAt >= it->second.inputRev)
    return it->second.signatureDigest;
  return computeSignatureDigest(it->second.text);
}

void SqlQueryGraph::storeExternalCst(
    const std::string &uri,
    const std::shared_ptr<const cst::GreenNode> &greenRoot,
    std::string_view text,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang) {
  if (uri.empty() || !greenRoot) return;
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  const std::uint64_t fp = semanticTokenFingerprint(text);
  const std::uint64_t sig = computeSignatureDigest(text);
  const bool sameSem = (doc.cstRoot != nullptr && doc.hasSemanticFp &&
                        fp == doc.lastSemanticFingerprint &&
                        doc.dialect == dialect && doc.langOptions.extension == lang.extension);
  doc.text.assign(text.data(), text.size());
  doc.dialect = dialect;
  doc.langOptions = lang;
  doc.cstRoot = greenRoot;
  doc.cstVerifiedAt = revision_;
  doc.signatureDigest = sig;
  doc.hasSignatureDigest = true;
  if (!sameSem) {
    doc.lastSemanticFingerprint = fp;
    doc.hasSemanticFp = true;
    doc.cstChangedAt = revision_;
  }
}

std::vector<compiler::Diagnostic> SqlQueryGraph::diagnostics(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return {};
  ensureAnalysisLocked(it->second);
  return it->second.cachedAnalysis.diagnostics;
}

std::vector<compiler::Diagnostic> SqlQueryGraph::cstDiagnostics(const std::string &uri) {
  LintOptions opts;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    opts = lintOptions_;
  }
  return cstDiagnostics(uri, opts);
}

std::vector<compiler::Diagnostic> SqlQueryGraph::cstDiagnostics(const std::string &uri,
                                                                const LintOptions &opts) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return {};
  auto &doc = it->second;
  ensureCstLocked(doc);
  if (!doc.cstRoot) return {};
  const std::uint64_t optHash = computeExternalOptionsHash(
      doc.dialect, doc.langOptions, 0, 0, {}, opts, 0xC571ULL);
  if (doc.cstLintVerifiedAt > 0 && doc.cstLintVerifiedAt >= doc.cstChangedAt &&
      doc.cstLintOptsHash == optHash) {
    ++stats_.cstLintEarlyCutoffs;
    return doc.cachedCstLintDiags;
  }
  doc.cachedCstLintDiags = opts.enabled ? lintSqlCst(*doc.cstRoot, doc.text, opts)
                                        : std::vector<compiler::Diagnostic>{};
  doc.cstLintVerifiedAt = revision_;
  doc.cstLintOptsHash = optHash;
  ++stats_.cstLintRecomputes;
  return doc.cachedCstLintDiags;
}

std::vector<compiler::SqlInlayHint> SqlQueryGraph::inlayHints(const std::string &uri) {
  std::lock_guard<std::mutex> lock(mutex_);
  auto it = docs_.find(uri);
  if (it == docs_.end()) return {};
  ensureAnalysisLocked(it->second);
  return it->second.cachedAnalysis.inlayHints;
}

ScriptCacheAnalysis SqlQueryGraph::analyzeWithExternalCst(
    const std::string &uri,
    const std::shared_ptr<const cst::GreenNode> &greenRoot,
    std::string_view text,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    const compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const compiler::NameResolutionContext &names,
    const LintOptions &lintOpts) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  auto &doc = docs_[uri];
  if (doc.uri.empty()) doc.uri = uri;
  const std::uint64_t fp = semanticTokenFingerprint(text);
  const std::uint64_t sig = computeSignatureDigest(text);
  const std::uint64_t optHash = computeExternalOptionsHash(
      dialect, lang, catalogVersion, workspaceRevision_, names, lintOpts, 0ULL);
  const bool earlyCutoffBase =
      (doc.cstRoot != nullptr && doc.diagVerifiedAt > 0 &&
       doc.diagVerifiedAt >= doc.cstChangedAt &&
       doc.hasSemanticFp && fp == doc.lastSemanticFingerprint &&
       optHash == doc.lastExternalOptionsHash);
  ScriptCacheAnalysis remappedHit;
  bool earlyCutoff = earlyCutoffBase;
  if (earlyCutoff) {
    remappedHit = doc.cachedAnalysis;
    if (!remapDiagnosticsAndFixes(doc.text, text, remappedHit.diagnostics, nullptr))
      earlyCutoff = false;
  }
  const bool signatureCutoff =
      (!earlyCutoff && doc.cstRoot != nullptr && doc.hasSignatureDigest &&
       sig == doc.signatureDigest && doc.dialect == dialect &&
       doc.langOptions.extension == lang.extension);
  doc.text.assign(text.data(), text.size());
  doc.dialect = dialect;
  doc.langOptions = lang;
  if (greenRoot) doc.cstRoot = greenRoot;
  doc.cstVerifiedAt = revision_;
  doc.signatureDigest = sig;
  doc.hasSignatureDigest = true;
  if (earlyCutoff) {
    ++stats_.cstEarlyCutoffs;
    ++stats_.lintEarlyCutoffs;
    doc.cachedAnalysis = remappedHit;
    remappedHit.usedEarlyCutoff = true;
    return remappedHit;
  }
  if (signatureCutoff) ++stats_.signatureEarlyCutoffs;
  doc.lastSemanticFingerprint = fp;
  doc.hasSemanticFp = true;
  doc.lastExternalOptionsHash = optHash;
  doc.cstChangedAt = revision_;
  ++stats_.cstRecomputes;
  doc.cachedAnalysis = cache_.analyzeScript(
      greenRoot, text, dialect, lang, catalog, catalogVersion, names, lintOpts, uri);
  doc.catalogDeps = collectDocumentDependencies(doc.cachedAnalysis, greenRoot.get(), text);
  doc.hasCatalogDeps = true;
  doc.diagVerifiedAt = revision_;
  doc.inlayVerifiedAt = revision_;
  ++stats_.compileRecomputes;
  ++stats_.lintRecomputes;
  return doc.cachedAnalysis;
}

std::shared_ptr<const CachedStatementAnalysis> SqlQueryGraph::analyzeSingleStatement(
    std::string_view statementText,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    const compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const compiler::NameResolutionContext &names,
    const LintOptions &lintOpts,
    std::uint64_t prefixStateHash,
    bool computeInlayHints,
    bool computeQuickFixes,
    std::string_view file) {
  const auto before = cache_.stats();
  auto res = cache_.analyzeSingleStatement(
      statementText, dialect, lang, catalog, catalogVersion, names, lintOpts,
      prefixStateHash, computeInlayHints, computeQuickFixes, file);
  const auto after = cache_.stats();
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  if (after.hits > before.hits) {
    ++stats_.lintEarlyCutoffs;
  } else {
    ++stats_.compileRecomputes;
    ++stats_.lintRecomputes;
  }
  return res;
}

CachedScriptContextAnalysis SqlQueryGraph::analyzeScriptContext(
    const std::string &uri,
    std::string_view text,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &lang,
    const compiler::CatalogSnapshot *catalog,
    std::uint64_t catalogVersion,
    const compiler::NameResolutionContext &names,
    const LintOptions &lintOpts,
    bool procedural,
    bool runScriptContext,
    bool computeQuickFixes,
    CancelToken cancel) {
  auto noteCancelled = [&]() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.cancelledTasks;
  };
  if (cancel.isCancelled()) {
    noteCancelled();
    return {};
  }
  const std::uint64_t fp = semanticTokenFingerprint(text);
  const std::uint64_t sig = computeSignatureDigest(text);
  const std::uint64_t flags = (procedural ? 1ULL : 0ULL) |
                              (runScriptContext ? 2ULL : 0ULL) |
                              (computeQuickFixes ? 4ULL : 0ULL);
  std::uint64_t optHash = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    optHash = computeExternalOptionsHash(dialect, lang, catalogVersion, workspaceRevision_,
                                         names, lintOpts, flags);
    if (!uri.empty()) {
      auto it = docs_.find(uri);
      if (it != docs_.end() && it->second.scriptCtxVerifiedAt > 0 &&
          it->second.scriptCtxFingerprint == fp && it->second.scriptCtxOptionsHash == optHash) {
        CachedScriptContextAnalysis hit = it->second.cachedScriptContext;
        if (remapDiagnosticsAndFixes(it->second.text, text, hit.diagnostics, &hit.quickFixes)) {
          it->second.text.assign(text.data(), text.size());
          it->second.cachedScriptContext = hit;
          ++stats_.cstEarlyCutoffs;
          ++stats_.lintEarlyCutoffs;
          if (it->second.scriptCtxMediumRev == durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::Medium)] &&
              it->second.scriptCtxHighRev == durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::High)]) {
            ++stats_.durabilityFastSkips;
          }
          hit.usedEarlyCutoff = true;
          return hit;
        }
      }
    }
  }

  // Compute outside mutex so concurrent readers (completion, inlay hints) stay lock-free.
  CachedScriptContextAnalysis out;
  const std::string source(text);
  compiler::LanguageOptions workLang = lang;
  if (cancel) {
    auto prevStop = lang.shouldStop;
    workLang.shouldStop = [cancel, prevStop]() {
      return cancel.isCancelled() || (prevStop && prevStop());
    };
  } else {
    workLang.shouldStop = {};
  }

  auto appendUnique = [&](std::vector<compiler::Diagnostic> &dest,
                          std::vector<compiler::Diagnostic> incoming) {
    for (auto &d : incoming) {
      if (dest.size() >= workLang.limits.diagnostics) break;
      const bool dup = std::any_of(dest.begin(), dest.end(), [&](const auto &old) {
        return old.code == d.code && old.ruleId == d.ruleId &&
               old.range.begin == d.range.begin && old.range.end == d.range.end &&
               old.message == d.message;
      });
      if (!dup) dest.push_back(std::move(d));
    }
  };

  cst::CstParseResult cstParsed;
  if (runScriptContext) {
    compiler::NameResolutionContext scope = names;
    scope.dialect = dialect;
    scope.sqlServerScalarsComplete = optimizerDialectPolicy({dialect, compiler::SqlExtension::None}).usesSqlServerAnsiNullsContext;
    const auto procScope = scope;
    auto checked = compiler::checkSqlScript(
        dialect, source, workLang, catalog, std::move(scope),
        [&](const compiler::ModelProgram &model, std::size_t base) {
          out.observedModels.emplace_back(
              base, std::make_shared<const compiler::ModelProgram>(model));
        });
    if (cancel.isCancelled()) {
      noteCancelled();
      return {};
    }
    out.diagnostics = std::move(checked.diagnostics);
    out.diagnostics.insert(out.diagnostics.end(), checked.runtimeDiagnostics.begin(),
                           checked.runtimeDiagnostics.end());
    out.metadataUsed = checked.metadataUsed;
    if (lintOpts.enabled && procedural) {
      appendUnique(out.diagnostics,
                   analyzeProceduralSql(dialect, source, workLang, catalog, procScope, lintOpts));
    }
    if (cancel.isCancelled()) {
      noteCancelled();
      return {};
    }
    auto singlePass = cst::parseSqlCstWithMainParser(dialect, source, workLang, catalog, names);
    out.compilation = std::shared_ptr<const compiler::Compilation>(std::move(singlePass.compilation));
    cstParsed = std::move(singlePass.cst);
  } else {
    auto singlePass = cst::parseSqlCstWithMainParser(dialect, source, workLang, catalog, names);
    if (singlePass.compilation) {
      out.diagnostics = singlePass.compilation->diagnostics;
    }
    out.compilation = std::shared_ptr<const compiler::Compilation>(std::move(singlePass.compilation));
    cstParsed = std::move(singlePass.cst);
  }
  if (!cstParsed.green) {
    cstParsed = cst::parseSqlCst(dialect, source, workLang);
  }
  if (cancel.isCancelled()) {
    noteCancelled();
    return {};
  }

  if (out.compilation && out.compilation->syntaxValid) {
    if (computeQuickFixes) {
      out.quickFixes = compiler::computeSqlQuickFixes(
          dialect, source, *out.compilation, catalog, names, std::string::npos);
    }
    if (lintOpts.enabled && !cancel.isCancelled()) {
      appendUnique(out.diagnostics,
                   lintSql(dialect, source, *out.compilation, catalog, names, lintOpts));
    }
  } else if (lintOpts.enabled && cstParsed.green && !cancel.isCancelled()) {
    appendUnique(out.diagnostics, lintSqlCst(*cstParsed.green, source, lintOpts));
  }
  if (cancel.isCancelled()) {
    noteCancelled();
    return {};
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++revision_;
    ++stats_.cstRecomputes;
    ++stats_.compileRecomputes;
    ++stats_.lintRecomputes;
    ++stats_.singlePassCstParses;
    if (!uri.empty()) {
      auto &doc = docs_[uri];
      if (doc.uri.empty()) doc.uri = uri;
      const bool sigMatch = (doc.hasSignatureDigest && sig == doc.signatureDigest);
      if (doc.hasSemanticFp && fp != doc.lastSemanticFingerprint && sigMatch)
        ++stats_.signatureEarlyCutoffs;
      doc.text = source;
      doc.dialect = dialect;
      doc.langOptions = lang;
      if (cstParsed.green) {
        doc.cstRoot = cstParsed.green;
        doc.cstVerifiedAt = revision_;
        doc.lastSemanticFingerprint = fp;
        doc.hasSemanticFp = true;
      }
      doc.signatureDigest = sig;
      doc.hasSignatureDigest = true;
      doc.scriptCtxFingerprint = fp;
      doc.scriptCtxOptionsHash = optHash;
      doc.scriptCtxVerifiedAt = revision_;
      doc.scriptCtxMediumRev = durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::Medium)];
      doc.scriptCtxHighRev = durabilityRevs_[static_cast<std::size_t>(compiler::InputDurability::High)];
      doc.cachedScriptContext = out;
      if (out.compilation) {
        doc.cachedCompilationPtr = out.compilation;
        doc.compilationVerifiedAt = revision_;
      }
    }
  }
  return out;
}

QueryGraphStats SqlQueryGraph::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  QueryGraphStats out = stats_;
  out.revision = revision_;
  for (const auto &[uri, doc] : docs_) {
    (void)uri;
    if (doc.blockEngine) {
      const auto bs = doc.blockEngine->blockCacheStats();
      out.coldCompactedBlocks += bs.coldCompactedBlocks;
      out.coldBlockHits += bs.coldHits;
      out.coldArenaBytes += bs.coldArenaBytes;
    }
  }
  return out;
}

} // namespace quesail::sql::optimizer
