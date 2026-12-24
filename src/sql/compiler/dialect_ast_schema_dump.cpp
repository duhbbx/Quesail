// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_ast_schema_dump.hpp"
#include "dialect_ast_schema_gen.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>
#include <unordered_map>

namespace quesail::sql::compiler {
namespace {

using namespace schema_gen;

std::string toUpperAscii(std::string_view s) {
  std::string out(s);
  for (char &c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return out;
}

bool tokenEqualsWord(const Token &tok, std::string_view upperWord) {
  if (tok.kind != TokenKind::Word) return false;
  return toUpperAscii(tok.value) == upperWord;
}

bool tokenEqualsSym(const Token &tok, std::string_view sym) {
  return tok.kind == TokenKind::Symbol && tok.value == sym;
}

std::vector<std::string_view> splitWords(std::string_view phrase) {
  std::vector<std::string_view> out;
  std::size_t pos = 0;
  while (pos < phrase.size()) {
    while (pos < phrase.size() && phrase[pos] == ' ') ++pos;
    if (pos >= phrase.size()) break;
    std::size_t end = phrase.find(' ', pos);
    if (end == std::string_view::npos) end = phrase.size();
    out.push_back(phrase.substr(pos, end - pos));
    pos = end;
  }
  return out;
}

bool matchPhrase(const std::vector<Token> &tokens, std::size_t &idx, std::string_view phrase) {
  const auto words = splitWords(phrase);
  if (words.empty() || idx + words.size() > tokens.size()) return false;
  for (std::size_t i = 0; i < words.size(); ++i) {
    if (!tokenEqualsWord(tokens[idx + i], words[i])) return false;
  }
  idx += words.size();
  return true;
}

bool isEndOrSemicolon(const std::vector<Token> &tokens, std::size_t idx) {
  return idx >= tokens.size() || tokens[idx].kind == TokenKind::End ||
         tokenEqualsSym(tokens[idx], ";");
}

std::string formatRawToken(const Token &tok) {
  if (tok.kind == TokenKind::String) return "'" + tok.value + "'";
  if (tok.kind == TokenKind::Identifier) return "\"" + tok.value + "\"";
  return tok.value;
}

std::string_view findSlotType(const DialectAstStatementDescriptor &desc, std::string_view slotName) {
  for (std::size_t i = 0; i < desc.slotCount; ++i) {
    const auto &sl = kDialectAstSlots[desc.slotOffset + i];
    if (sl.name == slotName) return sl.type;
  }
  return {};
}

bool isSlotOptional(const DialectAstStatementDescriptor &desc, std::string_view slotName) {
  for (std::size_t i = 0; i < desc.slotCount; ++i) {
    const auto &sl = kDialectAstSlots[desc.slotOffset + i];
    if (sl.name == slotName) return sl.optional;
  }
  return false;
}

bool captureSlotValue(const std::vector<Token> &tokens, std::size_t &idx,
                      std::string_view slotType,
                      const std::vector<std::string_view> &stopKeywords,
                      std::string &outVal) {
  if (isEndOrSemicolon(tokens, idx)) return false;
  auto isStop = [&](const Token &tok) {
    if (tok.kind != TokenKind::Word) return false;
    const std::string u = toUpperAscii(tok.value);
    for (const auto kw : stopKeywords) {
      if (u == kw) return true;
    }
    return false;
  };

  if (slotType == "qualified_name") {
    std::string buf;
    if (tokens[idx].kind != TokenKind::Word && tokens[idx].kind != TokenKind::Identifier)
      return false;
    buf += formatRawToken(tokens[idx++]);
    while (idx + 1 < tokens.size() && tokenEqualsSym(tokens[idx], ".") &&
           (tokens[idx + 1].kind == TokenKind::Word ||
            tokens[idx + 1].kind == TokenKind::Identifier)) {
      buf.push_back('.');
      ++idx;
      buf += formatRawToken(tokens[idx++]);
    }
    outVal = std::move(buf);
    return true;
  }
  if (slotType == "identifier") {
    if (tokens[idx].kind != TokenKind::Word && tokens[idx].kind != TokenKind::Identifier)
      return false;
    outVal = formatRawToken(tokens[idx++]);
    return true;
  }
  if (slotType == "string_literal") {
    if (tokens[idx].kind != TokenKind::String) return false;
    outVal = formatRawToken(tokens[idx++]);
    return true;
  }
  if (slotType == "expr_or_literal") {
    std::string buf;
    while (!isEndOrSemicolon(tokens, idx) && !isStop(tokens[idx])) {
      if (!buf.empty()) buf.push_back(' ');
      buf += formatRawToken(tokens[idx++]);
    }
    if (buf.empty()) return false;
    outVal = std::move(buf);
    return true;
  }
  if (slotType == "name_list") {
    std::string buf;
    bool gotName = false;
    while (!isEndOrSemicolon(tokens, idx) && !isStop(tokens[idx])) {
      if (tokens[idx].kind == TokenKind::Word || tokens[idx].kind == TokenKind::Identifier) {
        if (gotName) break;
        std::string part = formatRawToken(tokens[idx++]);
        while (idx + 1 < tokens.size() && tokenEqualsSym(tokens[idx], ".") &&
               (tokens[idx + 1].kind == TokenKind::Word ||
                tokens[idx + 1].kind == TokenKind::Identifier)) {
          part.push_back('.');
          ++idx;
          part += formatRawToken(tokens[idx++]);
        }
        buf += part;
        gotName = true;
      } else if (tokenEqualsSym(tokens[idx], ",") && gotName) {
        buf += ", ";
        ++idx;
        gotName = false;
      } else {
        break;
      }
    }
    if (buf.empty()) return false;
    outVal = std::move(buf);
    return true;
  }
  if (slotType == "keyword_sequence") {
    std::string buf;
    while (!isEndOrSemicolon(tokens, idx) && !isStop(tokens[idx])) {
      if (!buf.empty()) buf.push_back(' ');
      buf += formatRawToken(tokens[idx++]);
    }
    if (buf.empty()) return false;
    outVal = std::move(buf);
    return true;
  }
  if (slotType == "option_list") {
    std::string buf;
    int depth = 0;
    while (!isEndOrSemicolon(tokens, idx)) {
      if (tokenEqualsSym(tokens[idx], "(")) ++depth;
      else if (tokenEqualsSym(tokens[idx], ")")) {
        if (depth > 0) --depth;
      } else if (depth == 0 && isStop(tokens[idx])) {
        break;
      }
      const std::string t = formatRawToken(tokens[idx]);
      if (!buf.empty() && t != "," && t != ")" && buf.back() != '(') buf.push_back(' ');
      buf += t;
      ++idx;
    }
    if (buf.empty()) return false;
    outVal = std::move(buf);
    return true;
  }
  return false;
}

std::string maybeQuoteSingleIdent(std::string_view value, Dialect dialect) {
  if (value.empty() || value.front() == '"' || value.front() == '`' || value.front() == '[')
    return std::string(value);
  if (value.find('.') != std::string_view::npos || value.find(',') != std::string_view::npos ||
      value.find(' ') != std::string_view::npos) {
    return std::string(value);
  }
  if (keywordNeedsDelimiterInDialect(dialect, toUpperAscii(value))) {
    if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB)
      return "`" + std::string(value) + "`";
    if (dialect == Dialect::SQLServer)
      return "[" + std::string(value) + "]";
    return "\"" + std::string(value) + "\"";
  }
  return std::string(value);
}

bool matchSinglePattern(const DialectAstStatementDescriptor &desc,
                        const std::vector<Token> &tokens,
                        std::size_t startIdx,
                        SchemaParseResult &out) {
  std::size_t idx = startIdx;
  out = {};
  out.statementName = std::string(desc.name);
  out.dumpTag = std::string(desc.dumpTag);

  const std::size_t pEnd = desc.patternOffset + desc.patternCount;
  for (std::size_t p = desc.patternOffset; p < pEnd; ++p) {
    const auto &op = kDialectAstPatternOps[p];
    // Collect next keyword phrase starters so greedy slots stop cleanly.
    std::vector<std::string_view> stops;
    for (std::size_t q = p + 1; q < pEnd; ++q) {
      const auto &nextOp = kDialectAstPatternOps[q];
      if (nextOp.kind == SchemaPatternOpKind::Keyword ||
          nextOp.kind == SchemaPatternOpKind::OptionalKeyword ||
          nextOp.kind == SchemaPatternOpKind::OptionalKeywordValue ||
          nextOp.kind == SchemaPatternOpKind::OptionalTail) {
        const auto words = splitWords(nextOp.keyword);
        if (!words.empty()) stops.push_back(words.front());
        if (nextOp.kind == SchemaPatternOpKind::Keyword) break;
      } else if (nextOp.kind == SchemaPatternOpKind::Slot && !isSlotOptional(desc, nextOp.slot)) {
        break;
      }
    }

    switch (op.kind) {
    case SchemaPatternOpKind::Keyword:
      if (!matchPhrase(tokens, idx, op.keyword)) {
        out.errors.push_back("expected keyword '" + std::string(op.keyword) + "'");
        return false;
      }
      break;
    case SchemaPatternOpKind::Symbol:
      if (isEndOrSemicolon(tokens, idx) || !tokenEqualsSym(tokens[idx], op.keyword)) {
        out.errors.push_back("expected symbol '" + std::string(op.keyword) + "'");
        return false;
      }
      ++idx;
      break;
    case SchemaPatternOpKind::OptionalKeyword: {
      std::size_t probe = idx;
      if (matchPhrase(tokens, probe, op.keyword)) {
        idx = probe;
        out.slots.emplace_back(std::string(op.slot), "true");
      }
      break;
    }
    case SchemaPatternOpKind::Slot: {
      std::string val;
      if (!captureSlotValue(tokens, idx, findSlotType(desc, op.slot), stops, val)) {
        if (!isSlotOptional(desc, op.slot)) {
          out.errors.push_back("missing slot '" + std::string(op.slot) + "'");
          return false;
        }
      } else {
        out.slots.emplace_back(std::string(op.slot), std::move(val));
      }
      break;
    }
    case SchemaPatternOpKind::OptionalKeywordValue:
    case SchemaPatternOpKind::OptionalTail: {
      std::size_t probe = idx;
      if (matchPhrase(tokens, probe, op.keyword)) {
        idx = probe;
        std::string val;
        if (!captureSlotValue(tokens, idx, findSlotType(desc, op.slot), stops, val)) {
          out.errors.push_back("missing value for '" + std::string(op.keyword) + "'");
          return false;
        }
        out.slots.emplace_back(std::string(op.slot), std::move(val));
      }
      break;
    }
    }
  }
  out.ok = true;
  out.consumedTokens = idx - startIdx;
  return true;
}

} // namespace

SchemaDumpResult dumpDialectAstBySchema(
    std::string_view nameOrTag,
    const std::vector<std::pair<std::string, std::string>> &slots) {
  SchemaDumpResult out;
  const DialectAstStatementDescriptor *desc = findDialectAstStatement(nameOrTag);
  if (!desc) {
    out.errors.push_back("unknown DialectAst schema statement: " + std::string(nameOrTag));
    return out;
  }

  std::unordered_map<std::string_view, std::string_view> provided;
  provided.reserve(slots.size());
  for (const auto &[k, v] : slots) {
    bool known = false;
    for (std::size_t i = 0; i < desc->slotCount; ++i) {
      if (kDialectAstSlots[desc->slotOffset + i].name == k) {
        known = true;
        break;
      }
    }
    if (!known) {
      out.errors.push_back("unknown slot '" + k + "' for " + std::string(desc->name));
    } else {
      provided[k] = v;
    }
  }

  std::ostringstream os;
  os << desc->dumpTag << '(';
  bool first = true;
  for (std::size_t i = 0; i < desc->slotCount; ++i) {
    const auto &slot = kDialectAstSlots[desc->slotOffset + i];
    const auto it = provided.find(slot.name);
    if (it == provided.end() || it->second.empty()) {
      if (!slot.optional) {
        out.errors.push_back("missing required slot '" + std::string(slot.name) +
                             "' for " + std::string(desc->name));
      }
      continue;
    }
    if (!first) os << ", ";
    first = false;
    os << slot.name << '=' << it->second;
  }
  os << ')';

  out.ok = out.errors.empty();
  if (out.ok) out.dump = os.str();
  return out;
}

SchemaParseResult parseDialectAstBySchema(const std::vector<Token> &tokens,
                                          std::size_t startIdx) {
  SchemaParseResult out;
  if (startIdx >= tokens.size()) return out;
  for (const auto &desc : kDialectAstStatements) {
    if (desc.patternCount == 0 || desc.keywordCount == 0) continue;
    if (startIdx + desc.keywordCount > tokens.size()) continue;
    bool prefixMatch = true;
    for (std::size_t k = 0; k < desc.keywordCount; ++k) {
      if (!tokenEqualsWord(tokens[startIdx + k], kDialectAstKeywords[desc.keywordOffset + k])) {
        prefixMatch = false;
        break;
      }
    }
    if (!prefixMatch) continue;
    SchemaParseResult candidate;
    if (matchSinglePattern(desc, tokens, startIdx, candidate)) return candidate;
    if (out.errors.empty()) out = std::move(candidate);
  }
  return out;
}

SchemaPrintResult printDialectAstBySchema(
    std::string_view nameOrTag,
    const std::vector<std::pair<std::string, std::string>> &slots,
    Dialect targetDialect) {
  SchemaPrintResult out;
  const DialectAstStatementDescriptor *desc = findDialectAstStatement(nameOrTag);
  if (!desc) {
    out.errors.push_back("unknown DialectAst schema statement: " + std::string(nameOrTag));
    return out;
  }

  std::unordered_map<std::string_view, std::string_view> provided;
  provided.reserve(slots.size());
  for (const auto &[k, v] : slots) provided[k] = v;

  std::string sql;
  auto appendToken = [&](std::string_view piece) {
    if (piece.empty()) return;
    if (!sql.empty()) sql.push_back(' ');
    sql += piece;
  };

  for (std::size_t p = desc->patternOffset; p < desc->patternOffset + desc->patternCount; ++p) {
    const auto &op = kDialectAstPatternOps[p];
    switch (op.kind) {
    case SchemaPatternOpKind::Keyword:
    case SchemaPatternOpKind::Symbol:
      appendToken(op.keyword);
      break;
    case SchemaPatternOpKind::OptionalKeyword: {
      const auto it = provided.find(op.slot);
      if (it != provided.end() && (it->second == "true" || it->second == "1")) {
        appendToken(op.keyword);
      }
      break;
    }
    case SchemaPatternOpKind::Slot: {
      const auto it = provided.find(op.slot);
      if (it == provided.end() || it->second.empty()) {
        if (!isSlotOptional(*desc, op.slot)) {
          out.errors.push_back("missing required slot '" + std::string(op.slot) + "'");
        }
        break;
      }
      const auto stype = findSlotType(*desc, op.slot);
      if (stype == "identifier") {
        appendToken(maybeQuoteSingleIdent(it->second, targetDialect));
      } else {
        appendToken(it->second);
      }
      break;
    }
    case SchemaPatternOpKind::OptionalKeywordValue:
    case SchemaPatternOpKind::OptionalTail: {
      const auto it = provided.find(op.slot);
      if (it != provided.end() && !it->second.empty()) {
        appendToken(op.keyword);
        appendToken(it->second);
      }
      break;
    }
    }
  }

  out.ok = out.errors.empty();
  if (out.ok) out.sql = std::move(sql);
  return out;
}

std::vector<std::string_view> expectedKeywordsForSchemaPrefix(
    const std::vector<std::string_view> &upperPrefix) {
  std::vector<std::string_view> result;
  if (upperPrefix.empty()) return result;

  auto pushUnique = [&](std::string_view kw) {
    if (kw.empty()) return;
    if (std::find(result.begin(), result.end(), kw) == result.end()) result.push_back(kw);
  };

  for (const auto &desc : kDialectAstStatements) {
    if (desc.patternCount == 0) continue;
    // Walk the pattern against upperPrefix with simple greedy slot skipping.
    std::size_t ti = 0;
    const std::size_t pEnd = desc.patternOffset + desc.patternCount;
    for (std::size_t p = desc.patternOffset; p < pEnd; ++p) {
      const auto &op = kDialectAstPatternOps[p];
      if (ti >= upperPrefix.size()) {
        if (op.kind == SchemaPatternOpKind::Keyword ||
            op.kind == SchemaPatternOpKind::OptionalKeyword ||
            op.kind == SchemaPatternOpKind::OptionalKeywordValue ||
            op.kind == SchemaPatternOpKind::OptionalTail) {
          const auto words = splitWords(op.keyword);
          if (!words.empty()) pushUnique(words.front());
        }
        if (op.kind == SchemaPatternOpKind::Keyword || op.kind == SchemaPatternOpKind::Slot) break;
        continue;
      }

      if (op.kind == SchemaPatternOpKind::Keyword) {
        const auto words = splitWords(op.keyword);
        bool matched = true;
        for (std::size_t w = 0; w < words.size(); ++w) {
          if (ti + w >= upperPrefix.size()) {
            pushUnique(words[w]);
            matched = false;
            ti = upperPrefix.size();
            break;
          }
          if (upperPrefix[ti + w] != words[w]) {
            matched = false;
            p = pEnd; // mismatch
            break;
          }
        }
        if (!matched) break;
        ti += words.size();
      } else if (op.kind == SchemaPatternOpKind::Symbol) {
        if (upperPrefix[ti] != op.keyword) break;
        ++ti;
      } else if (op.kind == SchemaPatternOpKind::OptionalKeyword) {
        const auto words = splitWords(op.keyword);
        if (!words.empty() && upperPrefix[ti] == words.front()) {
          bool ok = true;
          for (std::size_t w = 0; w < words.size(); ++w) {
            if (ti + w >= upperPrefix.size()) {
              pushUnique(words[w]);
              ti = upperPrefix.size();
              ok = false;
              break;
            }
            if (upperPrefix[ti + w] != words[w]) {
              ok = false;
              break;
            }
          }
          if (!ok) {
            if (ti >= upperPrefix.size()) break;
            continue;
          }
          ti += words.size();
        }
      } else if (op.kind == SchemaPatternOpKind::Slot) {
        // Consume one token for the slot name/value.
        ++ti;
      } else if (op.kind == SchemaPatternOpKind::OptionalKeywordValue ||
                 op.kind == SchemaPatternOpKind::OptionalTail) {
        const auto words = splitWords(op.keyword);
        if (!words.empty() && upperPrefix[ti] == words.front()) {
          bool ok = true;
          for (std::size_t w = 0; w < words.size(); ++w) {
            if (ti + w >= upperPrefix.size()) {
              pushUnique(words[w]);
              ti = upperPrefix.size();
              ok = false;
              break;
            }
            if (upperPrefix[ti + w] != words[w]) {
              ok = false;
              break;
            }
          }
          if (!ok) {
            if (ti >= upperPrefix.size()) break;
            continue;
          }
          ti += words.size();
          if (ti < upperPrefix.size()) ++ti; // skip value token
        }
      }
    }
  }
  return result;
}

} // namespace quesail::sql::compiler
