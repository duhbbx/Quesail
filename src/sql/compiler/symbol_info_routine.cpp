// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "symbol_info_internal.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include <algorithm>
#include <cctype>
#include <set>

namespace quesail::sql::compiler::symbol_detail {

std::string foldUpper(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool sameName(std::string_view a, std::string_view b) {
  return foldUpper(std::string(a)) == foldUpper(std::string(b));
}

bool isIdentToken(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

bool isSymbolToken(const Token &t) {
  return isIdentToken(t) ||
         (t.kind == TokenKind::Parameter && t.value.size() >= 2 && t.value[0] == '@');
}

std::string_view tokenSymbolText(const Token &t) {
  if (t.kind == TokenKind::Parameter && t.value.size() >= 2 && t.value[0] == '@')
    return std::string_view(t.value).substr(1);
  return t.value;
}

std::string joinParts(const std::vector<std::string> &parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += ".";
    out += parts[i];
  }
  return out;
}

std::string trimSlice(std::string_view src, SourceRange r) {
  if (r.end <= r.begin || r.end > src.size()) return {};
  auto b = r.begin;
  auto e = r.end;
  while (b < e && std::isspace(static_cast<unsigned char>(src[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(src[e - 1]))) --e;
  return std::string(src.substr(b, e - b));
}

SourceRange shiftRange(SourceRange r, std::size_t base) {
  if (r.end <= r.begin) return {};
  return {r.begin + base, r.end + base};
}

const Token *findTokenAtOffset(const std::vector<Token> &tokens, std::size_t offset) {
  const Token *fallback = nullptr;
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::End || t.kind == TokenKind::Comment) continue;
    if (!isSymbolToken(t)) continue;
    if (t.range.begin <= offset && offset < t.range.end) return &t;
    if (offset == t.range.end) fallback = &t;
  }
  return fallback;
}

SourceRange findFirstIdentInRange(const std::vector<Token> &tokens,
                                  SourceRange range,
                                  std::string_view name) {
  if (range.end <= range.begin) return {};
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::Comment) continue;
    if (t.range.begin < range.begin) continue;
    if (t.range.end > range.end) break;
    if (isSymbolToken(t) && sameName(tokenSymbolText(t), name)) return t.range;
  }
  return {};
}

SourceRange findEndNameRange(const std::vector<Token> &tokens,
                             SourceRange searchRange,
                             std::string_view expectedName) {
  if (expectedName.empty() || searchRange.end <= searchRange.begin) return {};
  SourceRange found = {};
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
    if (t.range.begin < searchRange.begin) continue;
    if (t.range.begin >= searchRange.end) break;
    if (t.kind != TokenKind::Word || foldUpper(t.value) != "END") continue;
    std::size_t n = i + 1;
    while (n < tokens.size() && tokens[n].kind == TokenKind::Comment) ++n;
    if (n < tokens.size() && tokens[n].range.end <= searchRange.end &&
        isIdentToken(tokens[n]) && sameName(tokens[n].value, expectedName)) {
      found = tokens[n].range;
    }
  }
  return found;
}

void blankProceduralIntoClause(std::string &sql, const ProceduralAstNode &node) {
  if (!node.selectInto && !node.firebirdReturningInto) return;
  const auto into = node.selectInto ? node.selectInto->origin : node.firebirdReturningInto->origin;
  if (into.begin < node.expression.begin || into.end > node.expression.end) return;
  for (auto pos = into.begin; pos < into.end; ++pos) {
    const std::size_t idx = pos - node.expression.begin;
    if (idx < sql.size() && sql[idx] != '\n' && sql[idx] != '\r') sql[idx] = ' ';
  }
}

void expandDollarQuotedRoutineTokens(Dialect dialect,
                                     std::string_view text,
                                     const LanguageOptions &options,
                                     std::vector<Token> &tokens) {
  std::vector<Token> out;
  out.reserve(tokens.size());
  std::string lastWordUpper;
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::String &&
        (lastWordUpper == "AS" || lastWordUpper == "DO") &&
        t.range.end > t.range.begin + 3 && t.range.end <= text.size() &&
        text[t.range.begin] == '$') {
      const std::size_t tagEnd = text.find('$', t.range.begin + 1);
      if (tagEnd != std::string_view::npos && tagEnd < t.range.end) {
        const std::string_view delim = text.substr(t.range.begin, tagEnd - t.range.begin + 1);
        const std::size_t innerBegin = tagEnd + 1;
        if (delim.size() <= t.range.end - innerBegin &&
            text.substr(t.range.end - delim.size(), delim.size()) == delim) {
          const std::size_t innerEnd = t.range.end - delim.size();
          const std::string innerText(text.substr(innerBegin, innerEnd - innerBegin));
          Compilation innerLex(dialect, innerText, options, "<dollar body>");
          lex(innerLex, true);
          for (auto it : innerLex.tokens) {
            if (it.kind == TokenKind::End) continue;
            it.range.begin += innerBegin;
            it.range.end += innerBegin;
            out.push_back(std::move(it));
          }
          lastWordUpper.clear();
          continue;
        }
      }
    }
    if (t.kind == TokenKind::Word) lastWordUpper = foldUpper(t.value);
    else if (t.kind != TokenKind::Comment) lastWordUpper.clear();
    out.push_back(t);
  }
  tokens = std::move(out);
}

std::string formatSqlTypeName(const SqlType &st, ValueType fallback) {
  switch (st.family) {
  case TypeFamily::Null: return "NULL";
  case TypeFamily::Boolean: return "BOOLEAN";
  case TypeFamily::Integer: return "INTEGER";
  case TypeFamily::Numeric: return "NUMERIC";
  case TypeFamily::Decimal: return "DECIMAL";
  case TypeFamily::Floating: return "DOUBLE";
  case TypeFamily::String: return "TEXT";
  case TypeFamily::Bytes: return "BYTES";
  case TypeFamily::Character: return "CHAR";
  case TypeFamily::VarCharacter: return "VARCHAR";
  case TypeFamily::Binary: return "BINARY";
  case TypeFamily::VarBinary: return "VARBINARY";
  case TypeFamily::Date: return "DATE";
  case TypeFamily::Time: return "TIME";
  case TypeFamily::Timestamp: return "TIMESTAMP";
  case TypeFamily::Interval: return "INTERVAL";
  default:
    switch (fallback) {
    case ValueType::Null: return "NULL";
    case ValueType::Boolean: return "BOOLEAN";
    case ValueType::Integer: return "INTEGER";
    case ValueType::Decimal: return "DECIMAL";
    case ValueType::String: return "STRING";
    case ValueType::Binary: return "BINARY";
    default: return {};
    }
  }
}

namespace {

const char *parameterModeLabel(ParameterMode mode) {
  switch (mode) {
  case ParameterMode::Out: return "OUT";
  case ParameterMode::InOut: return "IN OUT";
  default: return "IN";
  }
}

std::string compactWhitespace(std::string s) {
  std::string out;
  out.reserve(s.size());
  bool prevSpace = false;
  for (char ch : s) {
    const bool sp = std::isspace(static_cast<unsigned char>(ch)) != 0;
    if (sp) {
      if (!prevSpace && !out.empty()) out += ' ';
      prevSpace = true;
    } else {
      out += ch;
      prevSpace = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

std::string formatPackageMemberSig(const BasicPackageDeclaration<std::string, std::vector<std::string>> &member, std::string_view src) {
  std::string out = member.kind == PackageDeclarationKind::Function ? "FUNCTION " : "PROCEDURE ";
  out += member.name + "(";
  for (std::size_t i = 0; i < member.parameters.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &p = member.parameters[i];
    out += p.name;
    out += " ";
    out += parameterModeLabel(p.mode);
    const std::string t = compactWhitespace(trimSlice(src, p.type.origin));
    if (!t.empty()) out += " " + t;
    else if (!p.type.name.empty()) out += " " + joinParts(p.type.name);
  }
  out += ")";
  if (member.kind == PackageDeclarationKind::Function) {
    const std::string ret = compactWhitespace(trimSlice(src, member.type.origin));
    if (!ret.empty()) out += " RETURN " + ret;
    else if (!member.type.name.empty()) out += " RETURN " + joinParts(member.type.name);
  }
  return out;
}

std::string formatBodyMemberSig(const RoutineAst &ast,
                                const OraclePackageMember &member,
                                std::string_view src) {
  std::string out = member.function ? "FUNCTION " : "PROCEDURE ";
  out += member.name + "(";
  for (std::size_t i = 0; i < member.parameters.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &p = ast.symbols.at(member.parameters[i]);
    out += p.name;
    out += " ";
    out += parameterModeLabel(p.mode);
    const std::string t = compactWhitespace(trimSlice(src, p.type.origin));
    if (!t.empty()) out += " " + t;
    else if (!p.type.name.empty()) out += " " + joinParts(p.type.name);
  }
  out += ")";
  if (member.function) {
    const std::string ret = compactWhitespace(trimSlice(src, member.result.origin));
    if (!ret.empty()) out += " RETURN " + ret;
    else if (!member.result.name.empty()) out += " RETURN " + joinParts(member.result.name);
  }
  return out;
}

std::string formatSymbolTypeText(const ProceduralSymbol &sym, std::string_view src) {
  std::string t = compactWhitespace(trimSlice(src, sym.type.origin));
  if (t.empty() && !sym.type.name.empty()) t = joinParts(sym.type.name);
  if (t.empty() && sym.kind == SymbolKind::CursorParameter) return "CURSOR";
  return t;
}

std::string packageMemberDocLine(const LocalPackageMemberDef &m) {
  if (m.isVariable || m.isConstant) {
    std::string line = m.name;
    if (m.isConstant) line += " CONSTANT";
    if (!m.typeText.empty()) line += " " + m.typeText;
    if (!m.defaultText.empty()) line += " := " + m.defaultText;
    return line;
  }
  return m.signature.empty() ? m.name : m.signature;
}

void fillRoutineSymbolInfo(SymbolInfo &info,
                           const ProceduralSymbol &sym,
                           std::string_view routineText,
                           std::size_t baseOffset,
                           SourceRange symbolRange,
                           const LocalPackageSpecDef *specDef,
                           const LocalPackageMemberDef *specMember) {
  info.symbolRange = symbolRange;
  const bool isAtParam = symbolRange.end > symbolRange.begin &&
      symbolRange.begin >= baseOffset &&
      (symbolRange.begin - baseOffset) < routineText.size() &&
      routineText[symbolRange.begin - baseOffset] == '@';
  info.name = isAtParam && !sym.name.empty() && sym.name[0] != '@' ? ("@" + sym.name) : sym.name;
  info.qualifiedName = specMember && specDef ? (specDef->name + "." + specMember->name) : info.name;
  if (sym.kind == SymbolKind::Parameter || sym.kind == SymbolKind::OutputParameter ||
      sym.kind == SymbolKind::CursorParameter) {
    info.kind = SqlSymbolKind::Parameter;
  } else if (sym.constant || (specMember && specMember->isConstant)) {
    info.kind = SqlSymbolKind::Constant;
  } else {
    info.kind = SqlSymbolKind::Variable;
  }
  info.typeName = specMember && !specMember->typeText.empty()
      ? specMember->typeText
      : formatSymbolTypeText(sym, routineText);
  if (specMember) {
    std::string det = specMember->isConstant ? "CONSTANT" : "VARIABLE";
    if (!specMember->typeText.empty()) det += " " + specMember->typeText;
    if (!specMember->defaultText.empty()) det += " := " + specMember->defaultText;
    if (specDef && !specDef->name.empty()) det += " · " + specDef->name;
    info.detail = det;
    info.definitionRange = specMember->nameRange;
    info.canJumpToDefinition = (info.definitionRange.end > info.definitionRange.begin &&
                                info.definitionRange.begin != symbolRange.begin);
    return;
  }
  std::string det;
  if (info.kind == SqlSymbolKind::Parameter) {
    det = parameterModeLabel(sym.mode);
    if (!info.typeName.empty()) det += " " + info.typeName;
  } else if (info.kind == SqlSymbolKind::Constant) {
    det = "CONSTANT";
    if (!info.typeName.empty()) det += " " + info.typeName;
  } else {
    det = info.typeName.empty() ? "variable" : info.typeName;
  }
  const std::string init = compactWhitespace(trimSlice(routineText, sym.initializer));
  if (!init.empty() && init != ":=") det += " := " + init;
  info.detail = det;
  info.definitionRange = shiftRange(sym.origin, baseOffset);
  info.canJumpToDefinition = (info.definitionRange.end > info.definitionRange.begin &&
                              info.definitionRange.begin != symbolRange.begin);
}

std::string formatSqlTypeFromCatalog(const RoutineDefinition &r) {
  if (r.sqlType) return formatSqlTypeName(*r.sqlType, r.resultType);
  return formatSqlTypeName(SqlType{}, r.resultType);
}

} // namespace

std::pair<SourceRange, SourceRange> findQualifiedHeaderRanges(
    const std::vector<Token> &tokens,
    SourceRange searchRange,
    const std::vector<std::string> &nameParts,
    std::string_view afterKeyword) {
  if (nameParts.empty()) return {};
  bool armed = afterKeyword.empty();
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
    if (t.range.begin < searchRange.begin) continue;
    if (searchRange.end > searchRange.begin && t.range.begin >= searchRange.end) break;
    if (!armed) {
      if (t.kind == TokenKind::Word && foldUpper(t.value) == afterKeyword) armed = true;
      continue;
    }
    if (!isIdentToken(t)) continue;
    if (nameParts.size() >= 2 && sameName(t.value, nameParts[nameParts.size() - 2])) {
      std::size_t dot = i + 1;
      while (dot < tokens.size() && tokens[dot].kind == TokenKind::Comment) ++dot;
      std::size_t obj = dot + 1;
      while (obj < tokens.size() && tokens[obj].kind == TokenKind::Comment) ++obj;
      if (dot < tokens.size() && tokens[dot].kind == TokenKind::Symbol && tokens[dot].value == "." &&
          obj < tokens.size() && isIdentToken(tokens[obj]) && sameName(tokens[obj].value, nameParts.back())) {
        return {t.range, tokens[obj].range};
      }
    }
    if (sameName(t.value, nameParts.back())) {
      return {{}, t.range};
    }
  }
  return {};
}

bool rangeHas(SourceRange outer, SourceRange inner) {
  return outer.end > outer.begin && inner.end >= inner.begin &&
         outer.begin <= inner.begin && inner.end <= outer.end;
}

bool symbolVisibleAt(const RoutineAst &ast,
                     ProceduralScopeId nodeScope,
                     const std::string &name,
                     ProceduralSymbolId &outId) {
  for (ProceduralScopeId s = nodeScope; s < ast.scopes.size();) {
    const auto &sc = ast.scopes[s];
    for (auto it = sc.symbols.rbegin(); it != sc.symbols.rend(); ++it) {
      if (*it < ast.symbols.size() && sameName(ast.symbols[*it].name, name)) {
        outId = *it;
        return true;
      }
    }
    if (s == 0 || sc.parent == s) break;
    s = sc.parent;
  }
  return false;
}

bool cursorVisibleAt(const RoutineAst &ast,
                     ProceduralScopeId nodeScope,
                     const std::string &name,
                     ProceduralCursorId &outId) {
  for (ProceduralScopeId s = nodeScope; s < ast.scopes.size();) {
    const auto &sc = ast.scopes[s];
    for (auto it = sc.cursors.rbegin(); it != sc.cursors.rend(); ++it) {
      if (*it < ast.cursors.size() && sameName(ast.cursors[*it].name, name)) {
        outId = *it;
        return true;
      }
    }
    if (s == 0 || sc.parent == s) break;
    s = sc.parent;
  }
  return false;
}

ProceduralScopeId scopeAtOffset(const RoutineAst &ast, std::size_t localOffset) {
  ProceduralScopeId best = 0;
  std::size_t bestLen = std::size_t(-1);
  for (std::size_t i = 0; i < ast.scopes.size(); ++i) {
    const auto &r = ast.scopes[i].origin;
    if (r.end <= r.begin) continue;
    if (r.begin <= localOffset && localOffset <= r.end && (r.end - r.begin) <= bestLen) {
      best = static_cast<ProceduralScopeId>(i);
      bestLen = r.end - r.begin;
    }
  }
  if (best == 0 && ast.oraclePackageBody) {
    for (const auto &entry : ast.oraclePackageBody->declarations) {
      const auto *m = std::get_if<OraclePackageMember>(&entry);
      if (m && m->origin.begin <= localOffset && localOffset <= m->origin.end) {
        if (m->scope < ast.scopes.size()) return m->scope;
      }
    }
    if (ast.oraclePackageBody->scope < ast.scopes.size())
      return ast.oraclePackageBody->scope;
  }
  return best;
}

std::string formatRoutineSignature(const RoutineDefinition &r) {
  std::string out = r.procedure ? "PROCEDURE " : "FUNCTION ";
  if (!r.packageName.empty()) out += r.packageName + ".";
  out += r.name + "(";
  if (r.parameters && !r.parameters->empty()) {
    for (std::size_t i = 0; i < r.parameters->size(); ++i) {
      if (i > 0) out += ", ";
      const auto &p = (*r.parameters)[i];
      out += p.name;
      if (p.damengMode) {
        out += " ";
        out += parameterModeLabel(*p.damengMode);
      }
      if (!p.typeName.empty()) out += " " + p.typeName;
      if (p.hasDefault) out += " = ...";
    }
  } else if (r.minArguments > 0 || r.maxArguments > 0) {
    out += std::to_string(r.minArguments);
    if (r.variadic) out += "+ args";
    else if (r.maxArguments > r.minArguments) out += ".." + std::to_string(r.maxArguments) + " args";
    else out += " args";
  }
  out += ")";
  if (!r.procedure) {
    const std::string ret = formatSqlTypeFromCatalog(r);
    if (!ret.empty()) out += " -> " + ret;
  }
  return out;
}

std::string summarizePackageSpec(const LocalPackageSpecDef &spec) {
  std::size_t vars = 0, funcs = 0, procs = 0;
  for (const auto &m : spec.members) {
    if (m.isVariable || m.isConstant) ++vars;
    else if (m.isFunction) ++funcs;
    else ++procs;
  }
  std::string d = "PACKAGE";
  if (vars) d += " · " + std::to_string(vars) + " vars";
  if (funcs) d += " · " + std::to_string(funcs) + " funcs";
  if (procs) d += " · " + std::to_string(procs) + " procs";
  return d;
}

std::string formatPackageSpecDoc(const LocalPackageSpecDef &spec) {
  std::string doc;
  std::size_t count = 0;
  for (const auto &m : spec.members) {
    if (count++ >= 12) { doc += "\n..."; break; }
    if (!doc.empty()) doc += '\n';
    doc += packageMemberDocLine(m);
  }
  return doc;
}

void extractPackageSpecDef(const Compilation &comp,
                           std::size_t baseOffset,
                           std::vector<LocalPackageSpecDef> &out) {
  const std::string_view src = comp.source.text();
  if (dialectSemanticTraits(comp.dialect).isFirebird) {
    const auto &toks = comp.tokens;
    const auto isWord = [&](std::size_t i, std::string_view kw) {
      return i < toks.size() && toks[i].kind == TokenKind::Word && asciiUpper(toks[i].value) == kw;
    };
    const auto isSym = [&](std::size_t i, std::string_view sym) {
      return i < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].value == sym;
    };
    std::size_t i = 0;
    while (i < toks.size() && toks[i].kind == TokenKind::Comment) ++i;
    bool ok = false;
    if (isWord(i, "CREATE")) {
      ++i;
      if (isWord(i, "OR") && isWord(i + 1, "ALTER")) i += 2;
      ok = isWord(i, "PACKAGE") && !isWord(i + 1, "BODY");
    } else if (isWord(i, "RECREATE")) {
      ++i;
      ok = isWord(i, "PACKAGE") && !isWord(i + 1, "BODY");
    }
    if (ok && i + 1 < toks.size() &&
        (toks[i + 1].kind == TokenKind::Word || toks[i + 1].kind == TokenKind::Identifier)) {
      const auto &nameTok = toks[i + 1];
      LocalPackageSpecDef spec;
      spec.name = nameTok.value;
      spec.qualifiedName = nameTok.value;
      spec.nameRange = shiftRange(nameTok.range, baseOffset);
      spec.endNameRange = shiftRange(findEndNameRange(toks, {0, src.size()}, spec.name), baseOffset);
      std::size_t j = i + 2;
      while (j < toks.size() && !isWord(j, "BEGIN")) ++j;
      for (++j; j < toks.size() && !isWord(j, "END"); ++j) {
        if (!isWord(j, "PROCEDURE") && !isWord(j, "FUNCTION")) continue;
        const bool isFn = isWord(j, "FUNCTION");
        if (j + 1 >= toks.size() ||
            (toks[j + 1].kind != TokenKind::Word && toks[j + 1].kind != TokenKind::Identifier))
          continue;
        LocalPackageMemberDef m;
        m.isFunction = isFn;
        m.name = toks[j + 1].value;
        m.nameRange = shiftRange(toks[j + 1].range, baseOffset);
        const std::size_t declBegin = toks[j].range.begin;
        std::size_t k = j + 2;
        if (isSym(k, "(")) {
          int depth = 1;
          for (++k; k < toks.size() && depth > 0; ++k) {
            if (isSym(k, "(")) ++depth;
            else if (isSym(k, ")")) --depth;
          }
        }
        while (k < toks.size() && !isSym(k, ";") && !isWord(k, "END")) ++k;
        const std::size_t declEnd = k < toks.size() ? toks[k].range.end : src.size();
        m.fullRange = shiftRange({declBegin, declEnd}, baseOffset);
        m.signature = compactWhitespace(trimSlice(src, {declBegin, declEnd}));
        if (!m.signature.empty() && m.signature.back() == ';') m.signature.pop_back();
        if (isFn) {
          for (std::size_t r = j + 2; r < k; ++r) {
            if (isWord(r, "RETURNS") && r + 1 < k) {
              m.typeText = compactWhitespace(trimSlice(src, {toks[r + 1].range.begin,
                                                             k < toks.size() ? toks[k].range.begin : declEnd}));
              break;
            }
          }
        }
        spec.members.push_back(std::move(m));
        j = k;
      }
      out.push_back(std::move(spec));
      return;
    }
  }
  for (auto rootId : comp.model.roots) {
    if (rootId < 1 || rootId > comp.model.size()) continue;
    const auto &stmt = comp.model.at(rootId - 1);
    if (!stmt.package || stmt.package->drop || stmt.package->name.empty()) continue;
    LocalPackageSpecDef spec;
    if (stmt.package->name.size() >= 2) spec.schema = stmt.package->name[stmt.package->name.size() - 2];
    spec.name = stmt.package->name.back();
    spec.qualifiedName = joinParts(stmt.package->name);
    const auto [sRange, nRange] = findQualifiedHeaderRanges(
        comp.tokens, stmt.origin, stmt.package->name, "PACKAGE");
    spec.schemaRange = shiftRange(sRange, baseOffset);
    spec.nameRange = shiftRange(nRange, baseOffset);
    spec.endNameRange = shiftRange(findEndNameRange(comp.tokens, stmt.origin, spec.name), baseOffset);
    for (const auto &member : stmt.package->declarations) {
      LocalPackageMemberDef m;
      m.name = member.name;
      m.fullRange = shiftRange(member.origin, baseOffset);
      m.nameRange = shiftRange(findFirstIdentInRange(comp.tokens, member.origin, member.name), baseOffset);
      if (member.kind == PackageDeclarationKind::Function ||
          member.kind == PackageDeclarationKind::Procedure) {
        m.isFunction = member.kind == PackageDeclarationKind::Function;
        m.signature = formatPackageMemberSig(member, src);
        if (m.isFunction) m.typeText = compactWhitespace(trimSlice(src, member.type.origin));
        SourceRange paramSearch = member.origin;
        for (const auto &t : comp.tokens) {
          if (t.range.begin < member.origin.begin) continue;
          if (t.range.begin >= member.origin.end) break;
          if (t.kind == TokenKind::Symbol && t.value == "(") { paramSearch.begin = t.range.end; break; }
        }
        for (const auto &p : member.parameters) {
          const auto pr = findFirstIdentInRange(comp.tokens, paramSearch, p.name);
          if (pr.end > pr.begin) {
            m.parameters.push_back({p.name, shiftRange(pr, baseOffset)});
            paramSearch.begin = pr.end;
          }
        }
      } else if (member.kind == PackageDeclarationKind::Variable ||
                 member.kind == PackageDeclarationKind::Constant) {
        m.isVariable = true;
        m.isConstant = member.kind == PackageDeclarationKind::Constant;
        m.typeText = compactWhitespace(trimSlice(src, member.type.origin));
        if (m.typeText.empty() && !member.type.name.empty()) m.typeText = joinParts(member.type.name);
        if (member.initializer && member.initializer < stmt.expressions.size()) {
          m.defaultText = compactWhitespace(trimSlice(src, stmt.expressions[member.initializer].origin));
        }
      } else {
        continue;
      }
      if (!m.name.empty()) spec.members.push_back(std::move(m));
    }
    out.push_back(std::move(spec));
  }
}

void extractScriptObjectDefs(const Compilation &comp,
                             std::size_t baseOffset,
                             std::vector<LocalScriptObjectDef> &out) {
  for (auto rootId : comp.model.roots) {
    if (rootId < 1 || rootId > comp.model.size()) continue;
    const auto &stmt = comp.model.at(rootId - 1);
    if (!stmt.ddl || stmt.ddl->name.empty() || stmt.kind != StatementKind::Create) continue;
    SqlSymbolKind kind = SqlSymbolKind::None;
    const char *kw = "";
    const char *label = "";
    switch (stmt.ddl->object) {
    case ObjectKind::View: kind = SqlSymbolKind::View; kw = "VIEW"; label = "view"; break;
    case ObjectKind::MaterializedView: kind = SqlSymbolKind::View; kw = "VIEW"; label = "materialized view"; break;
    case ObjectKind::Function: kind = SqlSymbolKind::Function; kw = "FUNCTION"; label = "function"; break;
    case ObjectKind::Procedure: kind = SqlSymbolKind::Procedure; kw = "PROCEDURE"; label = "procedure"; break;
    case ObjectKind::Schema: kind = SqlSymbolKind::Schema; kw = "SCHEMA"; label = "schema"; break;
    case ObjectKind::Database: kind = SqlSymbolKind::Database; kw = "DATABASE"; label = "database"; break;
    case ObjectKind::Sequence: kind = SqlSymbolKind::Sequence; kw = "SEQUENCE"; label = "sequence"; break;
    case ObjectKind::Index: kind = SqlSymbolKind::Index; kw = "INDEX"; label = "index"; break;
    case ObjectKind::Type: kind = SqlSymbolKind::Type; kw = "TYPE"; label = "type"; break;
    default: break;
    }
    if (kind == SqlSymbolKind::None) continue;
    LocalScriptObjectDef def;
    def.kind = kind;
    if (stmt.ddl->name.size() >= 2) def.schema = stmt.ddl->name[stmt.ddl->name.size() - 2];
    def.name = stmt.ddl->name.back();
    def.qualifiedName = joinParts(stmt.ddl->name);
    def.detail = label;
    const auto [sRange, nRange] = findQualifiedHeaderRanges(comp.tokens, stmt.origin, stmt.ddl->name, kw);
    def.schemaRange = shiftRange(sRange, baseOffset);
    def.nameRange = shiftRange(nRange, baseOffset);
    out.push_back(std::move(def));
  }
}

void extractRoutineObjectDef(const RoutineCompilation &rc,
                             const std::vector<Token> &routineTokens,
                             std::string_view /*routineText*/,
                             std::size_t baseOffset,
                             std::vector<LocalScriptObjectDef> &out) {
  if (rc.ast.anonymousBlock || rc.ast.name.empty()) return;
  LocalScriptObjectDef def;
  const bool isTrigger = rc.ast.damengTrigger || rc.ast.mySqlTrigger || rc.ast.sqlServerTrigger ||
                         (rc.ast.firebirdModule && rc.ast.firebirdModule->trigger);
  const char *kw = "";
  if (rc.ast.oraclePackageBody) {
    def.kind = SqlSymbolKind::Package; kw = "BODY"; def.detail = "PACKAGE BODY";
  } else if (isTrigger) {
    def.kind = SqlSymbolKind::Trigger; kw = "TRIGGER"; def.detail = "TRIGGER";
  } else if (rc.ast.mysqlEvent) {
    def.kind = SqlSymbolKind::Event; kw = "EVENT"; def.detail = "EVENT";
  } else if (rc.ast.function) {
    def.kind = SqlSymbolKind::Function; kw = "FUNCTION"; def.detail = "FUNCTION";
  } else {
    def.kind = SqlSymbolKind::Procedure; kw = "PROCEDURE"; def.detail = "PROCEDURE";
  }
  if (rc.ast.name.size() >= 2) def.schema = rc.ast.name[rc.ast.name.size() - 2];
  def.name = rc.ast.name.back();
  def.qualifiedName = joinParts(rc.ast.name);
  const auto [sRange, nRange] = findQualifiedHeaderRanges(routineTokens, {0, rc.ast.origin.end}, rc.ast.name, kw);
  def.schemaRange = shiftRange(sRange, baseOffset);
  def.nameRange = shiftRange(nRange, baseOffset);
  out.push_back(std::move(def));
}

const LocalPackageSpecDef *findPackageSpec(const std::vector<LocalPackageSpecDef> &specs,
                                           std::string_view schema,
                                           std::string_view name) {
  const LocalPackageSpecDef *fallback = nullptr;
  for (const auto &s : specs) {
    if (!sameName(s.name, name)) continue;
    if (!schema.empty() && !s.schema.empty() && sameName(s.schema, schema)) return &s;
    if (!fallback) fallback = &s;
  }
  return fallback;
}

const LocalPackageMemberDef *findPackageMember(const LocalPackageSpecDef &spec,
                                               std::string_view name) {
  for (const auto &m : spec.members)
    if (sameName(m.name, name)) return &m;
  return nullptr;
}

const LocalScriptObjectDef *findScriptObject(const std::vector<LocalScriptObjectDef> &objects,
                                             SqlSymbolKind kind,
                                             std::string_view name) {
  for (auto it = objects.rbegin(); it != objects.rend(); ++it) {
    if ((kind == SqlSymbolKind::None || it->kind == kind) && sameName(it->name, name))
      return &*it;
  }
  return nullptr;
}

void enrichCatalogNamespaceHover(Dialect /*dialect*/,
                                 const CatalogSnapshot *catalog,
                                 const NameResolutionContext &names,
                                 SymbolInfo &info) {
  if (!catalog || info.name.empty()) return;
  const bool isDb = info.kind == SqlSymbolKind::Database;
  NameResolutionContext lookup = names;
  if (isDb) lookup.database = info.name;
  else lookup.schema = info.name;
  const auto rels = catalog->matchingRelations(lookup, 64, [&](const std::string &db, const std::string &sc, const std::string &, ObjectKind) {
    return isDb ? sameName(db, info.name) : sameName(sc, info.name);
  });
  std::size_t tables = 0, views = 0;
  for (const auto &r : rels) {
    if (r.kind == ObjectKind::View || r.kind == ObjectKind::MaterializedView) ++views;
    else ++tables;
  }
  const auto funcs = catalog->matchingRoutines(lookup, false, 64, [&](const std::string &db, const std::string &sc, const std::string &, const std::string &) {
    return isDb ? sameName(db, info.name) : sameName(sc, info.name);
  });
  const auto procs = catalog->matchingRoutines(lookup, true, 64, [&](const std::string &db, const std::string &sc, const std::string &, const std::string &) {
    return isDb ? sameName(db, info.name) : sameName(sc, info.name);
  });
  std::string det = isDb ? "database" : "schema";
  if (tables) det += " · " + std::to_string(tables) + " tables";
  if (views) det += " · " + std::to_string(views) + " views";
  if (funcs.size() + procs.size()) det += " · " + std::to_string(funcs.size() + procs.size()) + " routines";
  info.detail = det;
  const auto objs = catalog->matchingObjects(lookup, isDb ? CatalogObjectKind::Database : CatalogObjectKind::Schema, 8,
      [&](const std::string &, const std::string &, const std::string &n, const std::string &) { return sameName(n, info.name); });
  if (!objs.empty() && info.documentation.empty()) info.documentation = objs.front().comment;
}

void enrichCatalogObjectHover(Dialect /*dialect*/,
                              const CatalogSnapshot *catalog,
                              const NameResolutionContext &names,
                              SymbolInfo &info) {
  if (!catalog || info.name.empty()) return;
  CatalogObjectKind ck = CatalogObjectKind::Table;
  switch (info.kind) {
  case SqlSymbolKind::Package: ck = CatalogObjectKind::Package; break;
  case SqlSymbolKind::Trigger: ck = CatalogObjectKind::Trigger; break;
  case SqlSymbolKind::Sequence: ck = CatalogObjectKind::Sequence; break;
  case SqlSymbolKind::Index: ck = CatalogObjectKind::Index; break;
  case SqlSymbolKind::Event: ck = CatalogObjectKind::Event; break;
  case SqlSymbolKind::Type: ck = CatalogObjectKind::Type; break;
  default: return;
  }
  const auto objs = catalog->matchingObjects(names, ck, 16,
      [&](const std::string &, const std::string &, const std::string &n, const std::string &) { return sameName(n, info.name); });
  if (!objs.empty()) {
    const auto &o = objs.front();
    if (!o.parent.empty() && info.kind == SqlSymbolKind::Trigger)
      info.detail = "trigger ON " + o.parent;
    else if (!o.detail.empty())
      info.detail = o.detail;
    if (info.documentation.empty()) info.documentation = o.comment;
  }
  if (info.kind == SqlSymbolKind::Package) {
    std::string members;
    std::size_t cnt = 0;
    for (bool proc : {false, true}) {
      const auto rs = catalog->matchingRoutines(names, proc, 32,
          [&](const std::string &, const std::string &, const std::string &pkg, const std::string &) { return sameName(pkg, info.name); });
      for (const auto &r : rs) {
        if (cnt++ >= 12) break;
        if (!members.empty()) members += '\n';
        members += formatRoutineSignature(r);
      }
    }
    if (!members.empty()) info.documentation = info.documentation.empty() ? members : (info.documentation + "\n" + members);
  }
}

bool inspectPackageSpecSymbol(Dialect dialect,
                              const Compilation &comp,
                              std::size_t baseOffset,
                              std::size_t localOffset,
                              const CatalogSnapshot *catalog,
                              const NameResolutionContext &names,
                              const std::vector<LocalPackageSpecDef> &specs,
                              SymbolInfo &out) {
  const auto *tok = findTokenAtOffset(comp.tokens, localOffset);
  if (!tok) return false;
  const SourceRange absTok = shiftRange(tok->range, baseOffset);
  std::vector<LocalPackageSpecDef> localSpecs;
  extractPackageSpecDef(comp, baseOffset, localSpecs);
  for (const auto &spec : localSpecs) {
    if (rangeHas(spec.schemaRange, absTok)) {
      out.kind = SqlSymbolKind::Schema;
      out.name = spec.schema;
      out.qualifiedName = spec.schema;
      out.symbolRange = absTok;
      out.definitionRange = spec.schemaRange;
      out.detail = "schema";
      enrichCatalogNamespaceHover(dialect, catalog, names, out);
      return true;
    }
    if (rangeHas(spec.nameRange, absTok)) {
      out.kind = SqlSymbolKind::Package;
      out.name = spec.name;
      out.qualifiedName = spec.qualifiedName;
      out.symbolRange = absTok;
      out.definitionRange = spec.nameRange;
      out.detail = summarizePackageSpec(spec);
      out.documentation = formatPackageSpecDoc(spec);
      return true;
    }
    for (const auto &m : spec.members) {
      if (rangeHas(m.nameRange, absTok)) {
        out.name = m.name;
        out.qualifiedName = spec.name + "." + m.name;
        out.symbolRange = absTok;
        out.definitionRange = m.nameRange;
        if (m.isVariable || m.isConstant) {
          out.kind = m.isConstant ? SqlSymbolKind::Constant : SqlSymbolKind::Variable;
          out.typeName = m.typeText;
          out.detail = (m.isConstant ? "CONSTANT" : "VARIABLE") +
              (m.typeText.empty() ? std::string{} : " " + m.typeText) +
              (m.defaultText.empty() ? std::string{} : " := " + m.defaultText);
        } else {
          out.kind = m.isFunction ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
          out.typeName = m.typeText;
          out.detail = m.signature;
        }
        return true;
      }
      for (const auto &p : m.parameters) {
        if (rangeHas(p.nameRange, absTok)) {
          out.kind = SqlSymbolKind::Parameter;
          out.name = p.name;
          out.qualifiedName = spec.name + "." + m.name + "." + p.name;
          out.symbolRange = absTok;
          out.definitionRange = p.nameRange;
          out.detail = "parameter · " + m.name;
          return true;
        }
      }
    }
    if (rangeHas(spec.endNameRange, absTok)) {
      out.kind = SqlSymbolKind::Package;
      out.name = spec.name;
      out.qualifiedName = spec.qualifiedName;
      out.symbolRange = absTok;
      out.definitionRange = spec.nameRange;
      out.canJumpToDefinition = (spec.nameRange.end > spec.nameRange.begin && spec.nameRange.begin != absTok.begin);
      out.detail = summarizePackageSpec(spec);
      out.documentation = formatPackageSpecDoc(spec);
      return true;
    }
  }
  (void)specs;
  return false;
}

bool inspectRoutineSymbol(Dialect dialect,
                          const RoutineCompilation &rc,
                          const std::vector<Token> &routineTokens,
                          std::string_view routineText,
                          std::size_t baseOffset,
                          std::size_t localOffset,
                          const CatalogSnapshot *catalog,
                          const NameResolutionContext &names,
                          const std::vector<LocalPackageSpecDef> &specs,
                          const std::vector<LocalScriptObjectDef> &objects,
                          SymbolInfo &out) {
  const auto *tok = findTokenAtOffset(routineTokens, localOffset);
  if (!tok) return false;
  const SourceRange absTok = shiftRange(tok->range, baseOffset);
  const std::string pkgSchema = rc.ast.name.size() >= 2 ? rc.ast.name[rc.ast.name.size() - 2] : std::string{};
  const std::string pkgName = rc.ast.oraclePackageBody && !rc.ast.name.empty() ? rc.ast.name.back() : std::string{};
  const LocalPackageSpecDef *specDef = !pkgName.empty() ? findPackageSpec(specs, pkgSchema, pkgName) : nullptr;

  // 1. Routine or package header / end name itself.
  if (!rc.ast.anonymousBlock && !rc.ast.name.empty()) {
    const bool isTrigger = rc.ast.damengTrigger || rc.ast.mySqlTrigger || rc.ast.sqlServerTrigger ||
                           (rc.ast.firebirdModule && rc.ast.firebirdModule->trigger);
    const char *kw = rc.ast.oraclePackageBody ? "BODY"
        : isTrigger ? "TRIGGER"
        : rc.ast.mysqlEvent ? "EVENT"
        : rc.ast.function ? "FUNCTION" : "PROCEDURE";
    const auto [sRange, nRange] = findQualifiedHeaderRanges(routineTokens, {0, rc.ast.origin.end}, rc.ast.name, kw);
    const auto endRange = findEndNameRange(routineTokens, {0, rc.ast.origin.end}, rc.ast.name.back());
    if (rangeHas(sRange, tok->range)) {
      out.kind = SqlSymbolKind::Schema;
      out.name = pkgSchema;
      out.qualifiedName = pkgSchema;
      out.symbolRange = absTok;
      out.definitionRange = shiftRange(sRange, baseOffset);
      out.detail = "schema";
      enrichCatalogNamespaceHover(dialect, catalog, names, out);
      return true;
    }
    if (rangeHas(nRange, tok->range) || rangeHas(endRange, tok->range)) {
      out.name = rc.ast.name.back();
      out.qualifiedName = joinParts(rc.ast.name);
      out.symbolRange = absTok;
      if (rc.ast.oraclePackageBody) {
        out.kind = SqlSymbolKind::Package;
        if (specDef) {
          out.detail = summarizePackageSpec(*specDef);
          out.documentation = formatPackageSpecDoc(*specDef);
          out.definitionRange = specDef->nameRange;
          out.canJumpToDefinition = (specDef->nameRange.end > specDef->nameRange.begin &&
                                     specDef->nameRange.begin != absTok.begin);
        } else {
          out.detail = "PACKAGE BODY";
          out.definitionRange = shiftRange(nRange, baseOffset);
          out.canJumpToDefinition = (out.definitionRange.end > out.definitionRange.begin &&
                                     out.definitionRange.begin != absTok.begin);
        }
      } else {
        out.kind = isTrigger ? SqlSymbolKind::Trigger
            : rc.ast.mysqlEvent ? SqlSymbolKind::Event
            : rc.ast.function ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        out.detail = isTrigger ? "TRIGGER" : rc.ast.mysqlEvent ? "EVENT" : rc.ast.function ? "FUNCTION" : "PROCEDURE";
        out.definitionRange = shiftRange(nRange, baseOffset);
        out.canJumpToDefinition = (out.definitionRange.end > out.definitionRange.begin &&
                                   out.definitionRange.begin != absTok.begin);
      }
      return true;
    }
  }

  // 2. Package body member declaration headers.
  if (rc.ast.oraclePackageBody) {
    for (const auto &entry : rc.ast.oraclePackageBody->declarations) {
      const auto *m = std::get_if<OraclePackageMember>(&entry);
      if (!m || m->name.empty()) continue;
      const auto mr = findFirstIdentInRange(routineTokens, m->header, m->name);
      if (rangeHas(mr, tok->range)) {
        out.kind = m->function ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        out.name = m->name;
        out.qualifiedName = pkgName.empty() ? m->name : (pkgName + "." + m->name);
        out.symbolRange = absTok;
        out.typeName = compactWhitespace(trimSlice(routineText, m->result.origin));
        out.detail = formatBodyMemberSig(rc.ast, *m, routineText);
        if (specDef) {
          if (const auto *sm = findPackageMember(*specDef, m->name); sm && sm->nameRange.end > sm->nameRange.begin) {
            out.definitionRange = sm->nameRange;
            out.canJumpToDefinition = (sm->nameRange.begin != absTok.begin);
            return true;
          }
        }
        out.definitionRange = shiftRange(mr, baseOffset);
        return true;
      }
    }
  }

  // 3. Direct cursor on any declared ProceduralSymbol (variable / constant / parameter).
  for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
    const auto &sym = rc.ast.symbols[i];
    if (sym.name.empty() || sym.origin.end <= sym.origin.begin) continue;
    if (rangeHas(sym.origin, tok->range)) {
      const auto *sm = specDef ? findPackageMember(*specDef, sym.name) : nullptr;
      const bool fromSpec = sm && (sm->isVariable || sm->isConstant) &&
                            sym.scope == (rc.ast.oraclePackageBody ? rc.ast.oraclePackageBody->scope : ProceduralScopeId(-1));
      fillRoutineSymbolInfo(out, sym, routineText, baseOffset, absTok,
                            fromSpec ? specDef : nullptr, fromSpec ? sm : nullptr);
      return true;
    }
  }

  // 3b. Cursor declaration hover/jump.
  for (std::size_t ci = 1; ci < rc.ast.cursors.size(); ++ci) {
    const auto &cur = rc.ast.cursors[ci];
    if (cur.name.empty() || cur.origin.end <= cur.origin.begin) continue;
    if (rangeHas(cur.origin, tok->range)) {
      out.kind = SqlSymbolKind::Cursor;
      out.name = cur.name;
      out.qualifiedName = cur.name;
      out.symbolRange = absTok;
      out.definitionRange = shiftRange(cur.origin, baseOffset);
      out.canJumpToDefinition = (out.definitionRange.end > out.definitionRange.begin &&
                                 out.definitionRange.begin != absTok.begin);
      out.detail = "CURSOR";
      return true;
    }
  }

  // 4. Cursor on a procedural variable/constant/parameter/cursor reference or package/local routine call.
  const std::string_view symText = tokenSymbolText(*tok);
  const ProceduralScopeId curScope = scopeAtOffset(rc.ast, localOffset);
  ProceduralSymbolId symId = 0;
  if (symbolVisibleAt(rc.ast, curScope, std::string(symText), symId)) {
    const auto &sym = rc.ast.symbols[symId];
    const auto *sm = specDef ? findPackageMember(*specDef, sym.name) : nullptr;
    const bool fromSpec = sm && (sm->isVariable || sm->isConstant) &&
                          rc.ast.oraclePackageBody && sym.scope == rc.ast.oraclePackageBody->scope;
    fillRoutineSymbolInfo(out, sym, routineText, baseOffset, absTok,
                          fromSpec ? specDef : nullptr, fromSpec ? sm : nullptr);
    return true;
  }
  ProceduralCursorId curId = 0;
  if (cursorVisibleAt(rc.ast, curScope, std::string(symText), curId)) {
    const auto &cur = rc.ast.cursors[curId];
    out.kind = SqlSymbolKind::Cursor;
    out.name = cur.name;
    out.qualifiedName = cur.name;
    out.symbolRange = absTok;
    out.definitionRange = shiftRange(cur.origin, baseOffset);
    out.canJumpToDefinition = (out.definitionRange.end > out.definitionRange.begin &&
                               out.definitionRange.begin != absTok.begin);
    out.detail = "CURSOR";
    return true;
  }

  // 4b. Package spec public constant/variable fallback (even if body failed semantic import).
  if (specDef) {
    if (const auto *sm = findPackageMember(*specDef, tok->value)) {
      out.name = sm->name;
      out.qualifiedName = specDef->name + "." + sm->name;
      out.symbolRange = absTok;
      out.definitionRange = sm->nameRange;
      out.canJumpToDefinition = (sm->nameRange.end > sm->nameRange.begin && sm->nameRange.begin != absTok.begin);
      if (sm->isVariable || sm->isConstant) {
        out.kind = sm->isConstant ? SqlSymbolKind::Constant : SqlSymbolKind::Variable;
        out.typeName = sm->typeText;
        out.detail = (sm->isConstant ? "CONSTANT" : "VARIABLE") +
            (sm->typeText.empty() ? std::string{} : " " + sm->typeText) +
            (sm->defaultText.empty() ? std::string{} : " := " + sm->defaultText) +
            " · " + specDef->name;
      } else {
        out.kind = sm->isFunction ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
        out.typeName = sm->typeText;
        out.detail = sm->signature;
      }
      return true;
    }
  }

  // 4c. Package body private/public member call (e.g. IF NOT F_IS_VALID_TRANSITION(...)).
  if (rc.ast.oraclePackageBody) {
    for (const auto &entry : rc.ast.oraclePackageBody->declarations) {
      const auto *m = std::get_if<OraclePackageMember>(&entry);
      if (!m || !sameName(m->name, tok->value)) continue;
      const auto mr = findFirstIdentInRange(routineTokens, m->header, m->name);
      out.kind = m->function ? SqlSymbolKind::Function : SqlSymbolKind::Procedure;
      out.name = m->name;
      out.qualifiedName = pkgName.empty() ? m->name : (pkgName + "." + m->name);
      out.symbolRange = absTok;
      out.typeName = compactWhitespace(trimSlice(routineText, m->result.origin));
      out.detail = formatBodyMemberSig(rc.ast, *m, routineText);
      out.definitionRange = shiftRange(mr, baseOffset);
      out.canJumpToDefinition = (out.definitionRange.end > out.definitionRange.begin &&
                                 out.definitionRange.begin != absTok.begin);
      return true;
    }
  }

  // 4d. Other script-defined or catalog-defined objects referenced in routine expressions.
  if (const auto *obj = findScriptObject(objects, SqlSymbolKind::None, tok->value)) {
    out.kind = obj->kind;
    out.name = obj->name;
    out.qualifiedName = obj->qualifiedName;
    out.symbolRange = absTok;
    out.definitionRange = obj->nameRange;
    out.canJumpToDefinition = (obj->nameRange.end > obj->nameRange.begin && obj->nameRange.begin != absTok.begin);
    out.detail = obj->detail;
    out.documentation = obj->documentation;
    return true;
  }
  if (catalog) {
    for (bool proc : {false, true}) {
      const auto rs = catalog->findRoutines(names, {tok->value}, proc);
      if (!rs.empty()) {
        out.kind = rs.front().procedure ? SqlSymbolKind::Procedure : SqlSymbolKind::Function;
        out.name = rs.front().name;
        out.qualifiedName = rs.front().packageName.empty() ? rs.front().name : (rs.front().packageName + "." + rs.front().name);
        out.symbolRange = absTok;
        out.detail = formatRoutineSignature(rs.front());
        out.documentation = rs.front().comment;
        return true;
      }
    }
  }
  return false;
}

} // namespace quesail::sql::compiler::symbol_detail
