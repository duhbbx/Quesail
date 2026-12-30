// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "conversion_internal.hpp"
#include "symbol_info_internal.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <utility>

namespace quesail::sql::compiler {
namespace {
using namespace symbol_detail;

std::string leadingVerb(std::string_view sql) {
  std::size_t i = 0;
  while (i < sql.size()) {
    while (i < sql.size() && std::isspace(static_cast<unsigned char>(sql[i]))) ++i;
    if (i + 1 < sql.size() && sql[i] == '-' && sql[i + 1] == '-') {
      while (i < sql.size() && sql[i] != '\n') ++i;
      continue;
    }
    if (i + 1 < sql.size() && sql[i] == '/' && sql[i + 1] == '*') {
      i += 2;
      while (i + 1 < sql.size() && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      if (i + 1 < sql.size()) i += 2;
      continue;
    }
    break;
  }
  std::string word;
  while (i < sql.size() && (std::isalpha(static_cast<unsigned char>(sql[i])) || sql[i] == '_')) {
    word.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(sql[i++]))));
  }
  return word;
}

bool isReservedRenameKeyword(std::string_view upper) {
  static constexpr std::array<std::string_view, 71> kKeywords{{"ALTER","AND","AS","BEGIN","BODY","CASE","CLOSE","COMMIT","CONSTANT","CONTINUE","CREATE","CURSOR","DATABASE","DECLARE","DEFAULT","DELETE","DO","DROP","ELSE","ELSEIF","ELSIF","END","EVENT","EXCEPTION","EXIT","FALSE","FETCH","FOR","FROM","FUNCTION","GRANT","IF","IN","INDEX","INOUT","INSERT","INTO","IS","LOOP","MERGE","NOT","NULL","OPEN","OR","OUT","PACKAGE","PROC","PROCEDURE","RECORD","REF","REPEAT","RETURN","RETURNS","REVOKE","ROLLBACK","SCHEMA","SELECT","SEQUENCE","SET","TABLE","THEN","TRIGGER","TRUE","TYPE","UNTIL","UPDATE","VALUES","VIEW","WHEN","WHERE","WHILE"}};
  static_assert(quesail::sql::compiler::isSortedWords(kKeywords));
  return quesail::sql::compiler::containsSortedWord(kKeywords, upper) > 0;
}

bool isValidBareIdentifier(std::string_view name, bool isAtParam) {
  if (name.empty()) return false;
  const unsigned char first = static_cast<unsigned char>(name[0]);
  if (!(std::isalpha(first) || first == '_' || (isAtParam && first == '#')))
    return false;
  for (std::size_t i = 1; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (!(std::isalnum(c) || c == '_' || c == '$' || c == '#' || (isAtParam && c == '@')))
      return false;
  }
  return true;
}

std::string stripQuotes(std::string_view s) {
  if (s.size() >= 2) {
    if ((s.front() == '"' && s.back() == '"') ||
        (s.front() == '`' && s.back() == '`') ||
        (s.front() == '[' && s.back() == ']'))
      return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

bool isQuotedText(std::string_view s) {
  return s.size() >= 2 &&
         ((s.front() == '"' && s.back() == '"') ||
          (s.front() == '`' && s.back() == '`') ||
          (s.front() == '[' && s.back() == ']'));
}

std::string formatReplacement(std::string_view origText,
                              std::string_view newInput,
                              bool isAtParam) {
  if (isAtParam) {
    std::string body = stripQuotes(newInput);
    if (!body.empty() && body[0] == '@') body.erase(body.begin());
    return "@" + body;
  }
  if (isQuotedText(newInput)) return std::string(newInput);
  if (isQuotedText(origText)) {
    const char open = origText.front();
    const char close = open == '[' ? ']' : open;
    return std::string(1, open) + std::string(newInput) + std::string(1, close);
  }
  return std::string(newInput);
}

struct ScriptPackageUnit {
  std::size_t begin = 0;
  std::size_t end = 0;
  LocalPackageSpecDef spec;
};

struct ScriptRoutineUnit {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string text;
  std::vector<Token> tokens;
  RoutineCompilation rc;
};

struct ScriptPlainUnit {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::string sql;
};

struct ScriptUnits {
  Dialect dialect;
  std::string normalized;
  ScriptContext ctx;
  std::vector<ScriptPackageUnit> packages;
  std::vector<ScriptRoutineUnit> routines;
  std::vector<ScriptPlainUnit> plain;
  std::vector<LocalPackageSpecDef> allSpecs;
  std::vector<LocalScriptObjectDef> allObjects;

  ScriptUnits(Dialect d, const CatalogSnapshot *cat, const NameResolutionContext &names)
      : dialect(d), ctx(d, cat, names) {}
};

void observeInto(ScriptContext &ctx, const Compilation &comp) {
  for (auto rootId : comp.model.roots) {
    if (rootId < 1 || rootId > comp.model.size()) continue;
    const auto &s = comp.model.at(rootId - 1);
    if (s.ddl || s.package) (void)ctx.observe(comp.model, rootId);
  }
}

void buildScriptUnits(ScriptUnits &u,
                      Dialect dialect,
                      const std::string &source,
                      const LanguageOptions &options,
                      const CatalogSnapshot *catalog,
                      const NameResolutionContext &names) {
  (void)catalog;
  std::vector<Diagnostic> normErrors;
  u.normalized = normalizeConversionScript(dialect, source, options, normErrors);
  if (!normErrors.empty()) u.normalized = source;

  Compilation scriptLex(dialect, u.normalized, options, "<script units>");
  lex(scriptLex, true);
  std::vector<Token> tokens;
  tokens.reserve(scriptLex.tokens.size());
  for (const auto &t : scriptLex.tokens)
    if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) tokens.push_back(t);
  if (tokens.empty()) return;

  auto isSep = [](const Token &t) { return t.kind == TokenKind::Symbol && t.value == ";"; };
  std::size_t i = 0;
  std::size_t stmtCount = 0;
  while (i < tokens.size() && stmtCount < options.limits.statements) {
    if (isSep(tokens[i])) {
      ++i;
      continue;
    }
    ++stmtCount;
    const std::size_t begin = tokens[i].range.begin;
    if (isRoutineStart(dialect, tokens, i, options)) {
      const std::string text = u.normalized.substr(begin);
      Compilation rLex(dialect, text, options, "<routine lex>");
      lex(rLex, true);
      expandDollarQuotedRoutineTokens(dialect, text, options, rLex.tokens);
      auto rc = compileRoutine(dialect, text, options, &u.ctx, names);
      const std::size_t scriptEnd = inspectIdeRoutineHeader(rc).scriptEnd;
      const std::size_t end = scriptEnd > 0 ? std::min(u.normalized.size(), begin + scriptEnd) : u.normalized.size();
      extractRoutineObjectDef(rc, rLex.tokens, text, begin, u.allObjects);
      ScriptRoutineUnit unit;
      unit.begin = begin;
      unit.end = end;
      unit.text = text.substr(0, std::min(text.size(), end - begin));
      for (const auto &t : rLex.tokens) {
        if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
        if (t.range.begin >= unit.end - begin) break;
        unit.tokens.push_back(t);
      }
      unit.rc = std::move(rc);
      u.routines.push_back(std::move(unit));
      if (scriptEnd == 0) break;
      while (i < tokens.size() && tokens[i].range.begin < end) ++i;
      continue;
    }

    const std::size_t next = statementEndIndex({dialect, options.extension}, tokens, i);
    const std::size_t last = std::min(next, tokens.size() - 1);
    const std::size_t end = tokens[last].range.end;
    const std::string stmtSql = u.normalized.substr(begin, end - begin);
    const std::string verb = leadingVerb(stmtSql);
    const bool isDdl = (verb == "CREATE" || verb == "DROP" || verb == "ALTER");
    if (isDdl) {
      if (auto stmtComp = compile(dialect, stmtSql, options, &u.ctx, names); stmtComp && stmtComp->syntaxValid) {
        std::vector<LocalPackageSpecDef> extracted;
        extractPackageSpecDef(*stmtComp, begin, extracted);
        for (auto &sp : extracted) {
          u.allSpecs.push_back(sp);
          u.packages.push_back({begin, end, std::move(sp)});
        }
        extractScriptObjectDefs(*stmtComp, begin, u.allObjects);
        observeInto(u.ctx, *stmtComp);
      }
    }
    u.plain.push_back({begin, end, stmtSql});
    i = last + 1;
  }
}

const Token *prevSignificantToken(const std::vector<Token> &tokens, std::size_t idx) {
  if (idx == 0) return nullptr;
  for (std::size_t j = idx; j > 0; --j) {
    const auto &t = tokens[j - 1];
    if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) return &t;
  }
  return nullptr;
}

const Token *nextSignificantToken(const std::vector<Token> &tokens, std::size_t idx) {
  for (std::size_t j = idx + 1; j < tokens.size(); ++j) {
    const auto &t = tokens[j];
    if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) return &t;
  }
  return nullptr;
}

void pushUniqueOccurrence(std::vector<SymbolOccurrence> &out, SourceRange r, bool isWrite) {
  if (r.end <= r.begin) return;
  for (auto &existing : out) {
    if (existing.range.begin == r.begin && existing.range.end == r.end) {
      existing.isWrite = existing.isWrite || isWrite;
      return;
    }
  }
  out.push_back({r, isWrite});
}

void sortAndDedupe(std::vector<SymbolOccurrence> &out) {
  std::sort(out.begin(), out.end(), [](const SymbolOccurrence &a, const SymbolOccurrence &b) {
    if (a.range.begin != b.range.begin) return a.range.begin < b.range.begin;
    return a.range.end < b.range.end;
  });
  std::vector<SymbolOccurrence> merged;
  for (const auto &o : out) {
    if (o.range.end <= o.range.begin) continue;
    if (!merged.empty() && merged.back().range.begin == o.range.begin &&
        merged.back().range.end == o.range.end) {
      merged.back().isWrite = merged.back().isWrite || o.isWrite;
    } else {
      merged.push_back(o);
    }
  }
  out = std::move(merged);
}

const ScriptPackageUnit *findMatchingPackageUnit(const ScriptUnits &u,
                                                 std::string_view schema,
                                                 std::string_view name) {
  const ScriptPackageUnit *fallback = nullptr;
  for (const auto &p : u.packages) {
    if (!sameName(p.spec.name, name)) continue;
    if (!schema.empty() && !p.spec.schema.empty() && sameName(p.spec.schema, schema)) return &p;
    if (!fallback) fallback = &p;
  }
  return fallback;
}

bool dotQualifierAllowed(const std::vector<Token> &tokens,
                         std::size_t idx,
                         std::string_view pkgName,
                         std::string_view scopeLabel) {
  const auto *dot = prevSignificantToken(tokens, idx);
  if (!dot || dot->kind != TokenKind::Symbol || dot->value != ".") return true;
  // Find index of `dot`.
  std::size_t dotIdx = idx;
  while (dotIdx > 0 && tokens[--dotIdx].range.begin != dot->range.begin) {}
  const auto *qual = prevSignificantToken(tokens, dotIdx);
  if (!qual || !isIdentToken(*qual)) return false;
  if (!pkgName.empty() && sameName(qual->value, pkgName)) return true;
  if (!scopeLabel.empty() && sameName(qual->value, scopeLabel)) return true;
  return false;
}

bool rangeContainsPos(SourceRange r, std::size_t pos) {
  return r.end > r.begin && r.begin <= pos && pos <= r.end;
}

bool inIntoClause(const IdeRoutineSqlNode &node, std::size_t localPos) {
  return node.intoRange && rangeContainsPos(*node.intoRange, localPos);
}

bool isWritePosition(const ScriptRoutineUnit &r,
                     std::size_t tokIdx,
                     IdeRoutineSymbolId targetSym,
                     IdeRoutineCursorId targetCursor) {
  const auto &tok = r.tokens[tokIdx];
  if (targetSym) {
    if (const auto *sym = ideRoutineSymbolAt(r.rc, targetSym);
        sym && rangeHas(sym->origin, tok.range))
      return true;
  }
  if (targetCursor) {
    if (const auto *cur = ideRoutineCursorAt(r.rc, targetCursor);
        cur && rangeHas(cur->origin, tok.range))
      return true;
  }
  const std::size_t pos = tok.range.begin;
  bool needsCursorFetchCheck = false;
  if (isIdeRoutineWritePosition(r.rc, pos, targetSym, needsCursorFetchCheck)) return true;
  if (needsCursorFetchCheck) {
    const auto *prev = prevSignificantToken(r.tokens, tokIdx);
    if (prev && ((prev->kind == TokenKind::Word && foldUpper(prev->value) == "INTO") ||
                 (prev->kind == TokenKind::Symbol && prev->value == ",")))
      return true;
  }
  // MySQL / T-SQL: SET v = ... or SET @v = ...
  const auto *prev = prevSignificantToken(r.tokens, tokIdx);
  const auto *next = nextSignificantToken(r.tokens, tokIdx);
  if (next && next->kind == TokenKind::Symbol && (next->value == "=" || next->value == ":=")) {
    if (prev && prev->kind == TokenKind::Word && foldUpper(prev->value) == "SET") return true;
    if (prev && prev->kind == TokenKind::Word && foldUpper(prev->value) == "DECLARE") return true;
  }
  return false;
}

bool embeddedSqlShadowsWithColumn(Dialect dialect,
                                  const LanguageOptions &options,
                                  const CatalogSnapshot *catalog,
                                  const NameResolutionContext &names,
                                  const ScriptRoutineUnit &r,
                                  const IdeRoutineSqlNode &node,
                                  std::size_t localPos,
                                  std::string *outTableName = nullptr,
                                  std::string *outColName = nullptr) {
  if (inIntoClause(node, localPos)) return false;
  if (node.expression.end <= node.expression.begin || node.expression.end > r.text.size()) return false;
  std::string sql = r.text.substr(node.expression.begin, node.expression.end - node.expression.begin);
  blankIdeSqlNodeIntoClause(sql, node);
  auto comp = compile(dialect, sql, options, catalog, names);
  if (!comp || comp->model.roots.empty()) return false;
  const auto info = inspectSqlSymbol(dialect, sql, *comp, catalog, names, localPos - node.expression.begin);
  if (info.kind == SqlSymbolKind::Table || info.kind == SqlSymbolKind::View ||
      info.kind == SqlSymbolKind::Schema || info.kind == SqlSymbolKind::Database ||
      info.kind == SqlSymbolKind::Function ||
      (info.kind == SqlSymbolKind::Column && info.detail.rfind("from ", 0) == 0)) {
    if (outColName) *outColName = info.name;
    if (outTableName && info.detail.rfind("from ", 0) == 0) *outTableName = info.detail.substr(5);
    return true;
  }
  return false;
}

bool embeddedSqlColumnCollides(Dialect dialect,
                               const LanguageOptions &options,
                               const CatalogSnapshot *catalog,
                               const NameResolutionContext &names,
                               const ScriptRoutineUnit &r,
                               const IdeRoutineSqlNode &node,
                               std::string_view bareNewName,
                               std::string &outTable,
                               std::string &outCol) {
  if (inIntoClause(node, node.expression.begin)) return false;
  if (node.expression.end <= node.expression.begin || node.expression.end > r.text.size()) return false;
  std::string sql = r.text.substr(node.expression.begin, node.expression.end - node.expression.begin);
  blankIdeSqlNodeIntoClause(sql, node);
  auto comp = compile(dialect, sql, options, catalog, names);
  if (!comp) return false;
  for (const auto &q : comp->model.queries) {
    for (const auto &tbl : q.tables) {
      if (!tbl.definition) continue;
      for (const auto &col : tbl.definition->columns) {
        if (sameName(col.name, bareNewName)) {
          outTable = tbl.name.empty() ? tbl.definition->name : joinParts(tbl.name);
          outCol = col.name;
          return true;
        }
      }
    }
  }
  return false;
}

bool tokenInPackageMemberHeader(const ScriptRoutineUnit &/*r*/,
                                const IdeRoutinePackageMember &m,
                                std::size_t localPos) {
  return m.header.end > m.header.begin && m.header.begin <= localPos && localPos <= m.header.end;
}

SourceRange symbolSearchSpan(const ScriptRoutineUnit &r, IdeRoutineScopeId declScope) {
  SourceRange span = ideRoutineScopeOrigin(r.rc, declScope);
  if (const auto m = findIdeRoutinePackageMemberForScope(r.rc, declScope)) {
    if (span.end <= span.begin) span = m->origin;
    else {
      span.begin = std::min(span.begin, m->origin.begin);
      span.end = std::max(span.end, m->origin.end);
    }
  }
  if (span.end <= span.begin && !inspectIdeRoutineHeader(r.rc).anonymousBlock) {
    span = {0, r.text.size()};
  }
  return span;
}

void collectQualifiedRefsInPlainStatements(const ScriptUnits &u,
                                           std::string_view pkgName,
                                           std::string_view memberName,
                                           std::vector<SymbolOccurrence> &out) {
  for (const auto &st : u.plain) {
    // Skip package spec itself unless caller adds spec range explicitly.
    bool isSpec = false;
    for (const auto &p : u.packages) {
      if (p.begin == st.begin && p.end == st.end) { isSpec = true; break; }
    }
    if (isSpec) continue;
    std::vector<Token> toks;
    LanguageOptions tmpOpts;
    Compilation c(u.dialect, st.sql, tmpOpts, "<plain ref>");
    lex(c, true);
    for (const auto &t : c.tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) toks.push_back(t);
    for (std::size_t i = 0; i < toks.size(); ++i) {
      if (!isIdentToken(toks[i]) || !sameName(toks[i].value, pkgName)) continue;
      if (memberName.empty()) {
        // Collecting package name itself when used as qualifier or target.
        const auto *nxt = nextSignificantToken(toks, i);
        if (nxt && nxt->kind == TokenKind::Symbol && nxt->value == ".") {
          pushUniqueOccurrence(out, shiftRange(toks[i].range, st.begin), false);
        }
      } else if (i + 2 < toks.size() &&
                 toks[i + 1].kind == TokenKind::Symbol && toks[i + 1].value == "." &&
                 isIdentToken(toks[i + 2]) && sameName(toks[i + 2].value, memberName)) {
        pushUniqueOccurrence(out, shiftRange(toks[i + 2].range, st.begin), false);
      }
    }
  }
}

void collectPackageNameOccurrences(const ScriptUnits &u,
                                   std::string_view schema,
                                   std::string_view pkgName,
                                   std::vector<SymbolOccurrence> &out) {
  if (const auto *pkg = findMatchingPackageUnit(u, schema, pkgName)) {
    pushUniqueOccurrence(out, pkg->spec.nameRange, true);
    pushUniqueOccurrence(out, pkg->spec.endNameRange, false);
  }
  for (const auto &r : u.routines) {
    const auto meta = inspectIdeRoutineHeader(r.rc);
    if (!meta.isPackageBody || meta.nameParts.empty()) continue;
    if (!sameName(meta.nameParts.back(), pkgName)) continue;
    const auto [sRange, nRange] = findQualifiedHeaderRanges(
        r.tokens, {0, meta.originEnd}, meta.nameParts, "BODY");
    (void)sRange;
    pushUniqueOccurrence(out, shiftRange(nRange, r.begin), true);
    pushUniqueOccurrence(out, shiftRange(findEndNameRange(r.tokens, {0, meta.originEnd}, pkgName), r.begin), false);
  }
  collectQualifiedRefsInPlainStatements(u, pkgName, {}, out);
}

void collectPackagePublicMemberOccurrences(Dialect dialect,
                                           const LanguageOptions &options,
                                           const CatalogSnapshot *catalog,
                                           const NameResolutionContext &names,
                                           const ScriptUnits &u,
                                           std::string_view schema,
                                           std::string_view pkgName,
                                           std::string_view memberName,
                                           bool isRoutineMember,
                                           std::vector<SymbolOccurrence> &out,
                                           std::vector<std::pair<const ScriptRoutineUnit *, std::size_t>> *bodyTokenHits = nullptr) {
  if (const auto *pkg = findMatchingPackageUnit(u, schema, pkgName)) {
    if (const auto *m = findPackageMember(pkg->spec, memberName)) {
      pushUniqueOccurrence(out, m->nameRange, true);
    }
  }
  for (const auto &r : u.routines) {
    const auto meta = inspectIdeRoutineHeader(r.rc);
    if (!meta.isPackageBody || meta.nameParts.empty()) continue;
    if (!sameName(meta.nameParts.back(), pkgName)) continue;
    const IdeRoutineScopeId pkgScope = meta.packageBodyScope;
    IdeRoutineSymbolId pkgSymId = 0;
    if (!isRoutineMember) {
      if (const auto *syms = ideRoutineScopeSymbols(r.rc, pkgScope)) {
        for (const auto id : *syms) {
          if (const auto *sym = ideRoutineSymbolAt(r.rc, id); sym && sameName(sym->name, memberName)) {
            pkgSymId = id;
            break;
          }
        }
      }
    }
    const auto bodyMember = isRoutineMember ? findIdeRoutinePackageMember(r.rc, memberName) : std::nullopt;
    const SourceRange bodyMemberHeaderRange = bodyMember
        ? findFirstIdentInRange(r.tokens, bodyMember->header, bodyMember->name)
        : SourceRange{};
    if (bodyMemberHeaderRange.end > bodyMemberHeaderRange.begin)
      pushUniqueOccurrence(out, shiftRange(bodyMemberHeaderRange, r.begin), true);

    for (std::size_t ti = 0; ti < r.tokens.size(); ++ti) {
      const auto &t = r.tokens[ti];
      if (!isIdentToken(t) || !sameName(t.value, memberName)) continue;
      if (bodyMemberHeaderRange.end > bodyMemberHeaderRange.begin &&
          rangeHas(bodyMemberHeaderRange, t.range))
        continue;
      if (!dotQualifierAllowed(r.tokens, ti, pkgName, {})) continue;
      const IdeRoutineScopeId tokScope = ideRoutineScopeAtOffset(r.rc, t.range.begin);
      if (!isRoutineMember && pkgSymId != 0) {
        IdeRoutineSymbolId resolved = 0;
        if (ideRoutineSymbolVisibleAt(r.rc, tokScope, memberName, resolved) &&
            resolved != pkgSymId) {
          continue; // Shadowed by inner local variable/parameter.
        }
      } else if (!isRoutineMember) {
        IdeRoutineSymbolId resolved = 0;
        if (ideRoutineSymbolVisibleAt(r.rc, tokScope, memberName, resolved)) {
          continue; // Shadowed when package import didn't occur.
        }
      }
      if (const auto sqlNode = findIdeEnclosingSqlNode(r.rc, t.range.begin)) {
        if (embeddedSqlShadowsWithColumn(dialect, options, catalog, names, r, *sqlNode, t.range.begin))
          continue;
      }
      const bool w = !isRoutineMember && isWritePosition(r, ti, pkgSymId, 0);
      pushUniqueOccurrence(out, shiftRange(t.range, r.begin), w);
      if (bodyTokenHits) bodyTokenHits->push_back({&r, ti});
    }
  }
  collectQualifiedRefsInPlainStatements(u, pkgName, memberName, out);
}

void collectLocalRoutineSymbolOccurrences(Dialect dialect,
                                          const LanguageOptions &options,
                                          const CatalogSnapshot *catalog,
                                          const NameResolutionContext &names,
                                          const ScriptUnits &u,
                                          const ScriptRoutineUnit &r,
                                          IdeRoutineSymbolId targetSym,
                                          IdeRoutineCursorId targetCursor,
                                          std::vector<SymbolOccurrence> &out,
                                          std::vector<std::size_t> *outTokIndices = nullptr) {
  std::string symName;
  IdeRoutineScopeId declScope = 0;
  bool isParam = false;
  if (const auto *sym = targetSym ? ideRoutineSymbolAt(r.rc, targetSym) : nullptr) {
    symName = sym->name;
    declScope = sym->scope;
    isParam = sym->kind == SymbolKind::Parameter || sym->kind == SymbolKind::OutputParameter ||
              sym->kind == SymbolKind::CursorParameter;
    if (sym->origin.end > sym->origin.begin) {
      const auto nameRange = findFirstIdentInRange(r.tokens, sym->origin, sym->name);
      if (nameRange.end > nameRange.begin) pushUniqueOccurrence(out, shiftRange(nameRange, r.begin), true);
    }
  } else if (const auto *cur = targetCursor ? ideRoutineCursorAt(r.rc, targetCursor) : nullptr) {
    symName = cur->name;
    declScope = cur->scope;
    if (cur->origin.end > cur->origin.begin) {
      const auto nameRange = findFirstIdentInRange(r.tokens, cur->origin, cur->name);
      if (nameRange.end > nameRange.begin) pushUniqueOccurrence(out, shiftRange(nameRange, r.begin), true);
    }
  } else {
    return;
  }

  const auto meta = inspectIdeRoutineHeader(r.rc);
  const std::string &pkgName = meta.packageName;
  const std::string &pkgSchema = meta.packageSchema;
  const std::string scopeLabel = ideRoutineScopeLabel(r.rc, declScope);
  const SourceRange span = symbolSearchSpan(r, declScope);

  // Sync public package-body member parameter with its package spec declaration.
  if (isParam && meta.isPackageBody && !pkgName.empty()) {
    if (const auto bodyM = findIdeRoutinePackageMemberForScope(r.rc, declScope)) {
      if (const auto *pkg = findMatchingPackageUnit(u, pkgSchema, pkgName)) {
        if (const auto *specM = findPackageMember(pkg->spec, bodyM->name)) {
          for (const auto &sp : specM->parameters) {
            if (sameName(sp.name, symName)) {
              pushUniqueOccurrence(out, sp.nameRange, true);
              break;
            }
          }
        }
      }
    }
  }

  for (std::size_t ti = 0; ti < r.tokens.size(); ++ti) {
    const auto &t = r.tokens[ti];
    if (!isSymbolToken(t) || !sameName(tokenSymbolText(t), symName)) continue;
    if (span.end > span.begin && (t.range.begin < span.begin || t.range.end > span.end)) continue;
    if (!dotQualifierAllowed(r.tokens, ti, pkgName, scopeLabel)) continue;

    IdeRoutineScopeId tokScope = ideRoutineScopeAtOffset(r.rc, t.range.begin);
    if (const auto bodyM = findIdeRoutinePackageMemberForScope(r.rc, declScope)) {
      if (tokenInPackageMemberHeader(r, *bodyM, t.range.begin)) tokScope = declScope;
    }
    if (targetSym) {
      IdeRoutineSymbolId resolved = 0;
      if (!ideRoutineSymbolVisibleAt(r.rc, tokScope, symName, resolved) || resolved != targetSym)
        continue;
    } else if (targetCursor) {
      IdeRoutineCursorId resolved = 0;
      if (!ideRoutineCursorVisibleAt(r.rc, tokScope, symName, resolved) || resolved != targetCursor)
        continue;
    }
    if (const auto sqlNode = findIdeEnclosingSqlNode(r.rc, t.range.begin)) {
      if (embeddedSqlShadowsWithColumn(dialect, options, catalog, names, r, *sqlNode, t.range.begin))
        continue;
    }
    const bool w = isWritePosition(r, ti, targetSym, targetCursor);
    pushUniqueOccurrence(out, shiftRange(t.range, r.begin), w);
    if (outTokIndices) outTokIndices->push_back(ti);
  }
}

void collectPlainSqlOccurrences(Dialect dialect,
                                const std::string &sql,
                                std::size_t baseOffset,
                                const LanguageOptions &options,
                                const CatalogSnapshot *catalog,
                                const NameResolutionContext &names,
                                std::size_t localOffset,
                                std::vector<SymbolOccurrence> &out) {
  auto comp = compile(dialect, sql, options, catalog, names);
  if (!comp) return;
  const auto graph = SqlSymbolGraph::build(dialect, sql, *comp);
  if (const auto *sym = graph.symbolAtOffset(localOffset)) {
    for (const auto &ref : graph.referencesFor(sym->id)) {
      const bool w = ref.role == SymbolRole::Declaration || ref.role == SymbolRole::Write;
      pushUniqueOccurrence(out, shiftRange(ref.range, baseOffset), w);
    }
    if (!out.empty()) return;
  }
  for (const auto &r : collectSymbolOccurrences(dialect, sql, *comp, localOffset)) {
    pushUniqueOccurrence(out, shiftRange(r, baseOffset), false);
  }
}

struct RenameTarget {
  SqlSymbolKind kind = SqlSymbolKind::None;
  std::string name;
  bool isAtParam = false;
  bool isPackageSpecSymbol = false;
  bool isPackageName = false;
  bool isPackageMemberRoutine = false;
  bool isPrivateBodyRoutine = false;
  std::string pkgSchema;
  std::string pkgName;
  const ScriptRoutineUnit *routine = nullptr;
  ProceduralScopeId declScope = 0;
  ProceduralSymbolId symId = 0;
  ProceduralCursorId cursorId = 0;
  std::vector<SymbolOccurrence> occurrences;
  std::vector<std::size_t> routineTokIndices;
  std::vector<std::pair<const ScriptRoutineUnit *, std::size_t>> pkgBodyTokHits;
};

bool resolveScriptTarget(Dialect dialect,
                         const LanguageOptions &options,
                         const CatalogSnapshot *catalog,
                         const NameResolutionContext &names,
                         const ScriptUnits &u,
                         std::size_t offset,
                         RenameTarget &tgt) {
  // 1. Inside a PACKAGE spec.
  for (const auto &pkg : u.packages) {
    if (offset < pkg.begin || offset > pkg.end) continue;
    if (rangeContainsPos(pkg.spec.nameRange, offset) ||
        rangeContainsPos(pkg.spec.endNameRange, offset)) {
      tgt.kind = SqlSymbolKind::Package;
      tgt.name = pkg.spec.name;
      tgt.isPackageName = true;
      tgt.pkgSchema = pkg.spec.schema;
      tgt.pkgName = pkg.spec.name;
      collectPackageNameOccurrences(u, pkg.spec.schema, pkg.spec.name, tgt.occurrences);
      sortAndDedupe(tgt.occurrences);
      return !tgt.occurrences.empty();
    }
    for (const auto &m : pkg.spec.members) {
      if (rangeContainsPos(m.nameRange, offset)) {
        tgt.name = m.name;
        tgt.pkgSchema = pkg.spec.schema;
        tgt.pkgName = pkg.spec.name;
        tgt.isPackageSpecSymbol = true;
        tgt.isPackageMemberRoutine = !(m.isVariable || m.isConstant);
        tgt.kind = m.isConstant ? SqlSymbolKind::Constant
            : m.isVariable ? SqlSymbolKind::Variable
            : m.isFunction ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        collectPackagePublicMemberOccurrences(dialect, options, catalog, names, u,
                                              pkg.spec.schema, pkg.spec.name, m.name,
                                              tgt.isPackageMemberRoutine,
                                              tgt.occurrences, &tgt.pkgBodyTokHits);
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
      for (const auto &p : m.parameters) {
        if (!rangeContainsPos(p.nameRange, offset)) continue;
        // Map spec parameter to matching body member parameter.
        for (const auto &r : u.routines) {
          const auto meta = inspectIdeRoutineHeader(r.rc);
          if (!meta.isPackageBody || meta.nameParts.empty() ||
              !sameName(meta.nameParts.back(), pkg.spec.name))
            continue;
          const auto bm = findIdeRoutinePackageMember(r.rc, m.name);
          if (!bm) continue;
          for (const auto pid : bm->parameters) {
            if (const auto *psym = ideRoutineSymbolAt(r.rc, pid); psym && sameName(psym->name, p.name)) {
              tgt.kind = SqlSymbolKind::Parameter;
              tgt.name = p.name;
              tgt.routine = &r;
              tgt.declScope = bm->scope;
              tgt.symId = pid;
              tgt.pkgSchema = pkg.spec.schema;
              tgt.pkgName = pkg.spec.name;
              collectLocalRoutineSymbolOccurrences(dialect, options, catalog, names, u, r,
                                                   pid, 0, tgt.occurrences, &tgt.routineTokIndices);
              sortAndDedupe(tgt.occurrences);
              return !tgt.occurrences.empty();
            }
          }
        }
        pushUniqueOccurrence(tgt.occurrences, p.nameRange, true);
        tgt.kind = SqlSymbolKind::Parameter;
        tgt.name = p.name;
        return true;
      }
    }
    return false;
  }

  // 2. Inside a routine / PACKAGE BODY.
  for (const auto &r : u.routines) {
    if (offset < r.begin || offset > r.end) continue;
    const std::size_t localOffset = offset - r.begin;
    const auto *tok = findTokenAtOffset(r.tokens, localOffset);
    if (!tok) return false;
    const std::string_view symText = tokenSymbolText(*tok);
    tgt.isAtParam = (tok->kind == TokenKind::Parameter && tok->value.size() >= 2 && tok->value[0] == '@');
    const auto meta = inspectIdeRoutineHeader(r.rc);
    const std::string &pkgSchema = meta.packageSchema;
    const std::string &pkgName = meta.packageName;
    const ScriptPackageUnit *specUnit = !pkgName.empty() ? findMatchingPackageUnit(u, pkgSchema, pkgName) : nullptr;

    // 2a. Package body header name or END pkg_name.
    if (meta.isPackageBody && !pkgName.empty()) {
      const auto [sRange, nRange] = findQualifiedHeaderRanges(
          r.tokens, {0, meta.originEnd}, meta.nameParts, "BODY");
      (void)sRange;
      const auto endRange = findEndNameRange(r.tokens, {0, meta.originEnd}, pkgName);
      if (rangeHas(nRange, tok->range) || rangeHas(endRange, tok->range)) {
        tgt.kind = SqlSymbolKind::Package;
        tgt.name = pkgName;
        tgt.isPackageName = true;
        tgt.pkgSchema = pkgSchema;
        tgt.pkgName = pkgName;
        collectPackageNameOccurrences(u, pkgSchema, pkgName, tgt.occurrences);
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
    }

    // 2b. Package body member header (public or private).
    if (meta.isPackageBody) {
      for (const auto &m : collectIdeRoutinePackageMembers(r.rc, {})) {
        const auto mr = findFirstIdentInRange(r.tokens, m.header, m.name);
        if (!rangeHas(mr, tok->range)) continue;
        tgt.name = m.name;
        tgt.kind = m.isFunction ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        tgt.pkgSchema = pkgSchema;
        tgt.pkgName = pkgName;
        tgt.routine = &r;
        const bool isPublic = specUnit && findPackageMember(specUnit->spec, m.name) != nullptr;
        if (isPublic) {
          tgt.isPackageSpecSymbol = true;
          tgt.isPackageMemberRoutine = true;
          collectPackagePublicMemberOccurrences(dialect, options, catalog, names, u,
                                                pkgSchema, pkgName, m.name, true,
                                                tgt.occurrences, &tgt.pkgBodyTokHits);
        } else {
          tgt.isPrivateBodyRoutine = true;
          pushUniqueOccurrence(tgt.occurrences, shiftRange(mr, r.begin), true);
          for (std::size_t ti = 0; ti < r.tokens.size(); ++ti) {
            const auto &rt = r.tokens[ti];
            if (!isIdentToken(rt) || !sameName(rt.value, m.name)) continue;
            if (rangeHas(mr, rt.range)) continue;
            if (!dotQualifierAllowed(r.tokens, ti, pkgName, {})) continue;
            pushUniqueOccurrence(tgt.occurrences, shiftRange(rt.range, r.begin), false);
          }
        }
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
    }

    // 2c. Embedded SQL relation/alias/CTE/bound column hit takes precedence over procedural symbols.
    if (const auto sqlNode = findIdeEnclosingSqlNode(r.rc, localOffset);
        sqlNode && !inIntoClause(*sqlNode, localOffset)) {
      std::string sql = r.text.substr(sqlNode->expression.begin, sqlNode->expression.end - sqlNode->expression.begin);
      blankIdeSqlNodeIntoClause(sql, *sqlNode);
      if (auto nc = compile(dialect, sql, options, catalog, names)) {
        const auto info = inspectSqlSymbol(dialect, sql, *nc, catalog, names, localOffset - sqlNode->expression.begin);
        if (info.kind == SqlSymbolKind::Table || info.kind == SqlSymbolKind::View ||
            info.kind == SqlSymbolKind::Cte || info.kind == SqlSymbolKind::Alias ||
            (info.kind == SqlSymbolKind::Column && info.detail.rfind("from ", 0) == 0)) {
          tgt.kind = info.kind;
          tgt.name = info.name;
          collectPlainSqlOccurrences(dialect, sql, r.begin + sqlNode->expression.begin,
                                     options, catalog, names, localOffset - sqlNode->expression.begin,
                                     tgt.occurrences);
          sortAndDedupe(tgt.occurrences);
          return !tgt.occurrences.empty();
        }
      }
    }

    // 2d. Direct cursor on a declared ProceduralSymbol or ProceduralCursor.
    const std::size_t symCount = ideRoutineSymbolCount(r.rc);
    for (std::size_t si = 1; si < symCount; ++si) {
      const auto *sym = ideRoutineSymbolAt(r.rc, static_cast<IdeRoutineSymbolId>(si));
      if (!sym || sym->name.empty() || sym->origin.end <= sym->origin.begin) continue;
      if (!rangeHas(sym->origin, tok->range)) continue;
      const bool fromPkgSpec = specUnit && meta.isPackageBody &&
                               sym->scope == meta.packageBodyScope &&
                               findPackageMember(specUnit->spec, sym->name) != nullptr;
      tgt.name = tgt.isAtParam ? ("@" + sym->name) : sym->name;
      tgt.routine = &r;
      tgt.declScope = sym->scope;
      tgt.symId = static_cast<IdeRoutineSymbolId>(si);
      tgt.pkgSchema = pkgSchema;
      tgt.pkgName = pkgName;
      if (sym->kind == SymbolKind::Parameter || sym->kind == SymbolKind::OutputParameter ||
          sym->kind == SymbolKind::CursorParameter)
        tgt.kind = SqlSymbolKind::Parameter;
      else if (sym->constant)
        tgt.kind = SqlSymbolKind::Constant;
      else
        tgt.kind = SqlSymbolKind::Variable;
      if (fromPkgSpec) {
        tgt.isPackageSpecSymbol = true;
        collectPackagePublicMemberOccurrences(dialect, options, catalog, names, u,
                                              pkgSchema, pkgName, sym->name, false,
                                              tgt.occurrences, &tgt.pkgBodyTokHits);
      } else {
        collectLocalRoutineSymbolOccurrences(dialect, options, catalog, names, u, r,
                                             tgt.symId, 0, tgt.occurrences, &tgt.routineTokIndices);
      }
      sortAndDedupe(tgt.occurrences);
      return !tgt.occurrences.empty();
    }
    const std::size_t curCount = ideRoutineCursorCount(r.rc);
    for (std::size_t ci = 1; ci < curCount; ++ci) {
      const auto *cur = ideRoutineCursorAt(r.rc, static_cast<IdeRoutineCursorId>(ci));
      if (!cur || cur->name.empty() || cur->origin.end <= cur->origin.begin) continue;
      if (!rangeHas(cur->origin, tok->range)) continue;
      tgt.kind = SqlSymbolKind::Cursor;
      tgt.name = cur->name;
      tgt.routine = &r;
      tgt.declScope = cur->scope;
      tgt.cursorId = static_cast<IdeRoutineCursorId>(ci);
      collectLocalRoutineSymbolOccurrences(dialect, options, catalog, names, u, r,
                                           0, tgt.cursorId, tgt.occurrences, &tgt.routineTokIndices);
      sortAndDedupe(tgt.occurrences);
      return !tgt.occurrences.empty();
    }

    // 2e. Reference to a visible procedural symbol / cursor / package public constant / private routine call.
    const IdeRoutineScopeId curScope = ideRoutineScopeAtOffset(r.rc, localOffset);
    IdeRoutineSymbolId symId = 0;
    if (ideRoutineSymbolVisibleAt(r.rc, curScope, symText, symId)) {
      const auto *sym = ideRoutineSymbolAt(r.rc, symId);
      if (sym) {
        const bool fromPkgSpec = specUnit && meta.isPackageBody &&
                                 sym->scope == meta.packageBodyScope &&
                                 findPackageMember(specUnit->spec, sym->name) != nullptr;
        tgt.name = tgt.isAtParam ? ("@" + sym->name) : sym->name;
        tgt.routine = &r;
        tgt.declScope = sym->scope;
        tgt.symId = symId;
        tgt.pkgSchema = pkgSchema;
        tgt.pkgName = pkgName;
        if (sym->kind == SymbolKind::Parameter || sym->kind == SymbolKind::OutputParameter ||
            sym->kind == SymbolKind::CursorParameter)
          tgt.kind = SqlSymbolKind::Parameter;
        else if (sym->constant)
          tgt.kind = SqlSymbolKind::Constant;
        else
          tgt.kind = SqlSymbolKind::Variable;
        if (fromPkgSpec) {
          tgt.isPackageSpecSymbol = true;
          collectPackagePublicMemberOccurrences(dialect, options, catalog, names, u,
                                                pkgSchema, pkgName, sym->name, false,
                                                tgt.occurrences, &tgt.pkgBodyTokHits);
        } else {
          collectLocalRoutineSymbolOccurrences(dialect, options, catalog, names, u, r,
                                               symId, 0, tgt.occurrences, &tgt.routineTokIndices);
        }
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
    }
    IdeRoutineCursorId curId = 0;
    if (ideRoutineCursorVisibleAt(r.rc, curScope, symText, curId)) {
      const auto *cur = ideRoutineCursorAt(r.rc, curId);
      if (cur) {
        tgt.kind = SqlSymbolKind::Cursor;
        tgt.name = cur->name;
        tgt.routine = &r;
        tgt.declScope = cur->scope;
        tgt.cursorId = curId;
        collectLocalRoutineSymbolOccurrences(dialect, options, catalog, names, u, r,
                                             0, curId, tgt.occurrences, &tgt.routineTokIndices);
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
    }
    if (specUnit) {
      if (const auto *sm = findPackageMember(specUnit->spec, symText)) {
        tgt.name = sm->name;
        tgt.pkgSchema = pkgSchema;
        tgt.pkgName = pkgName;
        tgt.isPackageSpecSymbol = true;
        tgt.isPackageMemberRoutine = !(sm->isVariable || sm->isConstant);
        tgt.kind = sm->isConstant ? SqlSymbolKind::Constant
            : sm->isVariable ? SqlSymbolKind::Variable
            : sm->isFunction ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        collectPackagePublicMemberOccurrences(dialect, options, catalog, names, u,
                                              pkgSchema, pkgName, sm->name,
                                              tgt.isPackageMemberRoutine,
                                              tgt.occurrences, &tgt.pkgBodyTokHits);
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
    }
    if (meta.isPackageBody) {
      if (const auto m = findIdeRoutinePackageMember(r.rc, symText)) {
        tgt.name = m->name;
        tgt.kind = m->isFunction ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        tgt.pkgSchema = pkgSchema;
        tgt.pkgName = pkgName;
        tgt.routine = &r;
        tgt.isPrivateBodyRoutine = true;
        const auto mr = findFirstIdentInRange(r.tokens, m->header, m->name);
        pushUniqueOccurrence(tgt.occurrences, shiftRange(mr, r.begin), true);
        for (std::size_t ti = 0; ti < r.tokens.size(); ++ti) {
          const auto &rt = r.tokens[ti];
          if (!isIdentToken(rt) || !sameName(rt.value, m->name)) continue;
          if (rangeHas(mr, rt.range)) continue;
          if (!dotQualifierAllowed(r.tokens, ti, pkgName, {})) continue;
          pushUniqueOccurrence(tgt.occurrences, shiftRange(rt.range, r.begin), false);
        }
        sortAndDedupe(tgt.occurrences);
        return !tgt.occurrences.empty();
      }
    }
    return false;
  }

  // 3. Plain SQL statement fallback.
  for (const auto &st : u.plain) {
    if (offset < st.begin || offset > st.end) continue;
    collectPlainSqlOccurrences(dialect, st.sql, st.begin, options, catalog, names,
                               offset - st.begin, tgt.occurrences);
    sortAndDedupe(tgt.occurrences);
    return !tgt.occurrences.empty();
  }
  return false;
}

bool preferColumnsDialect(Dialect dialect, const LanguageOptions &options) {
  return syntaxDialectTraits(dialect).isOracle || options.extension == SqlExtension::Dameng ||
         options.extension == SqlExtension::EdbAdvancedServer;
}

bool hasSameScopeCollision(const RenameTarget &tgt, const ScriptUnits &u, std::string_view bareNewName) {
  if (tgt.routine && (tgt.symId || tgt.cursorId) &&
      tgt.declScope < ideRoutineScopeCount(tgt.routine->rc)) {
    if (const auto *syms = ideRoutineScopeSymbols(tgt.routine->rc, tgt.declScope)) {
      for (const auto id : *syms) {
        if (id == tgt.symId) continue;
        if (const auto *sym = ideRoutineSymbolAt(tgt.routine->rc, id);
            sym && sameName(sym->name, bareNewName))
          return true;
      }
    }
    if (const auto *curs = ideRoutineScopeCursors(tgt.routine->rc, tgt.declScope)) {
      for (const auto cid : *curs) {
        if (cid == tgt.cursorId) continue;
        if (const auto *cur = ideRoutineCursorAt(tgt.routine->rc, cid);
            cur && sameName(cur->name, bareNewName))
          return true;
      }
    }
  }
  if ((tgt.isPackageSpecSymbol || tgt.isPrivateBodyRoutine) && !tgt.pkgName.empty()) {
    if (const auto *pkg = findMatchingPackageUnit(u, tgt.pkgSchema, tgt.pkgName)) {
      for (const auto &m : pkg->spec.members) {
        if (sameName(m.name, tgt.name)) continue;
        if (sameName(m.name, bareNewName)) return true;
      }
    }
    for (const auto &r : u.routines) {
      const auto meta = inspectIdeRoutineHeader(r.rc);
      if (!meta.isPackageBody || meta.nameParts.empty() ||
          !sameName(meta.nameParts.back(), tgt.pkgName))
        continue;
      for (const auto &m : collectIdeRoutinePackageMembers(r.rc, {})) {
        if (sameName(m.name, tgt.name)) continue;
        if (sameName(m.name, bareNewName)) return true;
      }
      if (const auto *pkgSyms = ideRoutineScopeSymbols(r.rc, meta.packageBodyScope)) {
        for (const auto id : *pkgSyms) {
          const auto *sym = ideRoutineSymbolAt(r.rc, id);
          if (!sym || sameName(sym->name, tgt.name)) continue;
          if (sameName(sym->name, bareNewName)) return true;
        }
      }
    }
  }
  return false;
}

bool hasInnerShadowingConflict(const ScriptRoutineUnit &r,
                               IdeRoutineScopeId outerScope,
                               const std::vector<std::size_t> &tokIndices,
                               std::string_view bareNewName) {
  const std::size_t scCount = ideRoutineScopeCount(r.rc);
  for (std::size_t ti : tokIndices) {
    const auto &t = r.tokens[ti];
    for (IdeRoutineScopeId s = ideRoutineScopeAtOffset(r.rc, t.range.begin);
         s < scCount && s != outerScope;) {
      if (const auto *syms = ideRoutineScopeSymbols(r.rc, s)) {
        for (const auto id : *syms) {
          if (const auto *sym = ideRoutineSymbolAt(r.rc, id);
              sym && sameName(sym->name, bareNewName))
            return true;
        }
      }
      const auto parent = ideRoutineScopeParent(r.rc, s);
      if (s == 0 || parent == s) break;
      s = parent;
    }
  }
  return false;
}

bool hasOuterCaptureConflict(const ScriptRoutineUnit &r,
                             IdeRoutineScopeId declScope,
                             std::string_view bareNewName) {
  const SourceRange span = symbolSearchSpan(r, declScope);
  for (const auto &t : r.tokens) {
    if (!isSymbolToken(t) || !sameName(tokenSymbolText(t), bareNewName)) continue;
    if (span.end > span.begin && (t.range.begin < span.begin || t.range.end > span.end)) continue;
    const IdeRoutineScopeId tokScope = ideRoutineScopeAtOffset(r.rc, t.range.begin);
    IdeRoutineSymbolId resolved = 0;
    if (ideRoutineSymbolVisibleAt(r.rc, tokScope, bareNewName, resolved)) {
      if (const auto *sym = ideRoutineSymbolAt(r.rc, resolved); sym && sym->scope != declScope)
        return true;
    }
  }
  return false;
}

} // namespace

std::vector<SymbolOccurrence> collectSymbolOccurrencesInScript(
    Dialect dialect,
    const std::string &source,
    const LanguageOptions &options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    std::size_t offset) {
  if (source.empty() || source.size() > options.limits.sourceBytes || offset > source.size())
    return {};
  ScriptUnits units(dialect, catalog, names);
  buildScriptUnits(units, dialect, source, options, catalog, names);
  RenameTarget tgt;
  if (!resolveScriptTarget(dialect, options, catalog, names, units, offset, tgt))
    return {};
  return tgt.occurrences;
}

RenamePlan computeSqlRenameEditsInScript(Dialect dialect,
                                         const std::string &source,
                                         const LanguageOptions &options,
                                         const CatalogSnapshot *catalog,
                                         const NameResolutionContext &names,
                                         std::size_t offset,
                                         const std::string &newName) {
  RenamePlan plan;
  plan.newName = newName;
  std::string trimmed = newName;
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) trimmed.erase(trimmed.begin());
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) trimmed.pop_back();
  if (trimmed.empty()) {
    plan.error = "New symbol name cannot be empty";
    return plan;
  }
  for (char c : trimmed) {
    if (c == '\r' || c == '\n' || c == '\0') {
      plan.error = "New symbol name cannot contain newlines or control characters";
      return plan;
    }
  }
  if (source.empty() || source.size() > options.limits.sourceBytes || offset > source.size()) {
    plan.error = "Source is empty or exceeds size limit";
    return plan;
  }

  ScriptUnits units(dialect, catalog, names);
  buildScriptUnits(units, dialect, source, options, catalog, names);
  // Check plain SQL statement first if not inside any package/routine.
  bool inPackageOrRoutine = false;
  for (const auto &p : units.packages)
    if (offset >= p.begin && offset <= p.end) { inPackageOrRoutine = true; break; }
  for (const auto &r : units.routines)
    if (offset >= r.begin && offset <= r.end) { inPackageOrRoutine = true; break; }
  if (!inPackageOrRoutine) {
    for (const auto &st : units.plain) {
      if (offset < st.begin || offset > st.end) continue;
      auto comp = compile(dialect, st.sql, options, catalog, names);
      if (!comp) break;
      auto sub = computeSqlRenameEdits(dialect, st.sql, *comp, offset - st.begin, trimmed, options.extension);
      for (auto &e : sub.edits) e.range = shiftRange(e.range, st.begin);
      return sub;
    }
    plan.error = "No renameable symbol at cursor";
    return plan;
  }

  RenameTarget tgt;
  if (!resolveScriptTarget(dialect, options, catalog, names, units, offset, tgt)) {
    plan.error = "No renameable symbol at cursor";
    return plan;
  }
  plan.kind = tgt.kind;
  plan.oldName = tgt.name;

  // Embedded SQL relation/alias/CTE inside a routine delegates to graph rename on that SQL node.
  if (tgt.kind == SqlSymbolKind::Table || tgt.kind == SqlSymbolKind::View ||
      tgt.kind == SqlSymbolKind::Cte || tgt.kind == SqlSymbolKind::Alias) {
    for (const auto &r : units.routines) {
      if (offset < r.begin || offset > r.end) continue;
      const auto sqlNode = findIdeEnclosingSqlNode(r.rc, offset - r.begin);
      if (!sqlNode) break;
      std::string sql = r.text.substr(sqlNode->expression.begin, sqlNode->expression.end - sqlNode->expression.begin);
      blankIdeSqlNodeIntoClause(sql, *sqlNode);
      if (auto nc = compile(dialect, sql, options, catalog, names)) {
        auto sub = computeSqlRenameEdits(dialect, sql, *nc, offset - r.begin - sqlNode->expression.begin,
                                         trimmed, options.extension);
        for (auto &e : sub.edits) e.range = shiftRange(e.range, r.begin + sqlNode->expression.begin);
        return sub;
      }
    }
  }

  if (tgt.kind != SqlSymbolKind::Variable && tgt.kind != SqlSymbolKind::Constant &&
      tgt.kind != SqlSymbolKind::Parameter && tgt.kind != SqlSymbolKind::Cursor &&
      tgt.kind != SqlSymbolKind::Function && tgt.kind != SqlSymbolKind::Procedure &&
      tgt.kind != SqlSymbolKind::Package) {
    plan.error = "Symbol kind is not supported for safe rename";
    return plan;
  }

  std::string bareNew = stripQuotes(trimmed);
  if (tgt.isAtParam && !bareNew.empty() && bareNew[0] == '@') bareNew.erase(bareNew.begin());
  if (!isQuotedText(trimmed) && !isValidBareIdentifier(bareNew, tgt.isAtParam)) {
    plan.error = "Invalid identifier name: '" + trimmed + "'";
    return plan;
  }
  if (!tgt.isAtParam && !isQuotedText(trimmed) && isReservedRenameKeyword(foldUpper(bareNew))) {
    plan.error = "New name '" + bareNew + "' is a reserved SQL keyword";
    return plan;
  }
  if (sameName(stripQuotes(tgt.isAtParam && !tgt.name.empty() && tgt.name[0] == '@' ? tgt.name.substr(1) : tgt.name),
               bareNew)) {
    plan.error = "New symbol name matches the current name";
    return plan;
  }

  // Safety check 1: same-scope name collision.
  if (hasSameScopeCollision(tgt, units, bareNew)) {
    plan.error = "Symbol '" + bareNew + "' already exists in the current scope";
    return plan;
  }

  // Safety check 2: inner-scope shadowing (for package public constants/vars & outer locals).
  if (tgt.isPackageSpecSymbol && !tgt.isPackageMemberRoutine) {
    for (const auto &hit : tgt.pkgBodyTokHits) {
      const IdeRoutineScopeId pkgScope = inspectIdeRoutineHeader(hit.first->rc).packageBodyScope;
      if (hasInnerShadowingConflict(*hit.first, pkgScope, {hit.second}, bareNew)) {
        plan.error = "Renaming to '" + bareNew + "' would be shadowed by a local declaration in scope";
        return plan;
      }
    }
  } else if (tgt.routine && (tgt.symId || tgt.cursorId)) {
    if (hasInnerShadowingConflict(*tgt.routine, tgt.declScope, tgt.routineTokIndices, bareNew)) {
      plan.error = "Renaming to '" + bareNew + "' would be shadowed by a local declaration in scope";
      return plan;
    }
    // Safety check 3: outer symbol capture in local scope.
    if (hasOuterCaptureConflict(*tgt.routine, tgt.declScope, bareNew)) {
      plan.error = "Renaming to '" + bareNew + "' would capture an outer symbol referenced in this scope";
      return plan;
    }
  }

  // Safety check 4: embedded SQL column collision for PreferColumns dialects (Oracle/Dameng/EDB).
  if (preferColumnsDialect(dialect, options) &&
      (tgt.kind == SqlSymbolKind::Variable || tgt.kind == SqlSymbolKind::Constant ||
       tgt.kind == SqlSymbolKind::Parameter)) {
    auto checkNode = [&](const ScriptRoutineUnit &r, std::size_t ti) -> bool {
      const auto pos = r.tokens[ti].range.begin;
      if (const auto sqlNode = findIdeEnclosingSqlNode(r.rc, pos);
          sqlNode && !inIntoClause(*sqlNode, pos)) {
        std::string tbl, col;
        if (embeddedSqlColumnCollides(dialect, options, catalog, names, r, *sqlNode, bareNew, tbl, col)) {
          plan.error = "Renaming to '" + bareNew + "' would collide with column '" + col +
                       "' of table '" + tbl + "' in embedded SQL";
          return true;
        }
      }
      return false;
    };
    if (tgt.routine) {
      for (std::size_t ti : tgt.routineTokIndices)
        if (checkNode(*tgt.routine, ti)) return plan;
    }
    for (const auto &hit : tgt.pkgBodyTokHits) {
      if (checkNode(*hit.first, hit.second)) return plan;
    }
  }

  for (const auto &occ : tgt.occurrences) {
    if (occ.range.end <= occ.range.begin || occ.range.end > units.normalized.size()) continue;
    const std::string_view orig = std::string_view(units.normalized).substr(
        occ.range.begin, occ.range.end - occ.range.begin);
    plan.edits.push_back({occ.range, formatReplacement(orig, trimmed, tgt.isAtParam)});
  }
  if (plan.edits.empty()) {
    plan.error = "No editable symbol references found";
    return plan;
  }
  std::sort(plan.edits.begin(), plan.edits.end(), [](const TextEdit &a, const TextEdit &b) {
    return a.range.begin != b.range.begin ? a.range.begin < b.range.begin : a.range.end < b.range.end;
  });
  plan.ok = true;
  return plan;
}

} // namespace quesail::sql::compiler
