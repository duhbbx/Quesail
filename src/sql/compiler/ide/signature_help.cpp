#include "quesail/sql/compiler/signature_help.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/function_signatures.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "parser.hpp"
#include <algorithm>
#include <cctype>
#include <set>

namespace quesail::sql::compiler {
namespace {

std::string foldAscii(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool wordIs(const Token &tok, std::string_view upperWord) {
  return tok.kind == TokenKind::Word && foldAscii(tok.value) == upperWord;
}

bool isIdentToken(const Token &tok) {
  return tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier;
}

bool symIs(const Token &tok, std::string_view s) {
  return tok.kind == TokenKind::Symbol && tok.value == s;
}

const char *valueTypeText(ValueType t) {
  switch (t) {
  case ValueType::Null: return "NULL";
  case ValueType::Boolean: return "BOOLEAN";
  case ValueType::Integer: return "INTEGER";
  case ValueType::Decimal: return "DECIMAL";
  case ValueType::String: return "STRING";
  case ValueType::Binary: return "BINARY";
  default: return "ANY";
  }
}

std::string sqlTypeText(const SqlType *st, ValueType fallback) {
  if (!st || st->family == TypeFamily::Unknown) return valueTypeText(fallback);
  switch (st->family) {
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
  default: return valueTypeText(fallback);
  }
}

std::string formatSignatureLabel(const std::string &name,
                                 const std::vector<ParameterHelp> &params,
                                 const std::string &returnType) {
  std::string out = name + "(";
  for (std::size_t i = 0; i < params.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &p = params[i];
    if (p.variadic) out += "...";
    if (p.optional) out += "[";
    out += p.label;
    if (!p.type.empty()) out += ": " + p.type;
    if (p.optional) out += "]";
  }
  out += ")";
  if (!returnType.empty()) out += " -> " + returnType;
  return out;
}

bool isClauseKeywordBeforeParen(const std::string &upper) {
  static constexpr std::array<std::string_view, 40> nonCallWords{{"ALL","AND","ANY","AS","BY","CASE","CHECK","ELSE","EXISTS","FILTER","FOREIGN","FROM","GROUP","HAVING","IN","INDEX","INTO","JOIN","KEY","NOT","ON","OR","ORDER","OUTPUT","OVER","PARTITION","PRIMARY","REFERENCES","RETURNING","SELECT","SET","SOME","TABLE","THEN","UNIQUE","USING","VALUES","WHEN","WHERE","WITH"}};
  static_assert(quesail::sql::compiler::isSortedWords(nonCallWords));
  return quesail::sql::compiler::containsSortedWord(nonCallWords, upper) != 0;
}

struct BuiltinSigSpec {
  const char *name;
  const char *returnType;
  const char *doc;
  std::vector<ParameterHelp> params;
};

std::vector<SignatureHelpItem> lookupBuiltinSignatures(const std::string &upperName) {
  const auto entries = findFunctionSignatures(upperName);
  if (entries.empty()) return {};
  std::vector<SignatureHelpItem> out;
  out.reserve(entries.size());
  for (const FunctionSignatureEntry *entry : entries) {
    SignatureHelpItem item;
    item.documentation = std::string(entry->documentation);
    item.returnType = std::string(entry->returnTypeLabel);
    item.parameters.reserve(entry->params.size());
    for (const auto &p : entry->params) {
      item.parameters.push_back(
          ParameterHelp{p.name, p.type, p.doc, p.optional, p.variadic});
    }
    item.label = formatSignatureLabel(std::string(entry->name), item.parameters, item.returnType);
    out.push_back(std::move(item));
  }
  return out;
}

std::optional<SignatureHelpResult> tryInsertValuesHelp(
    const std::vector<Token> &sigTokens,
    std::size_t openIdx,
    std::size_t commas,
    std::size_t cursor,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names) {
  auto skipTupleBackward = [&](std::size_t idx) -> std::optional<std::size_t> {
    if (idx == 0) return std::nullopt;
    std::size_t cur = idx - 1;
    // Skip previous comma-separated value tuples: ...), (...), (
    while (true) {
      if (wordIs(sigTokens[cur], "VALUES")) return cur;
      if (!symIs(sigTokens[cur], ",")) return std::nullopt;
      if (cur == 0) return std::nullopt;
      --cur;
      if (!symIs(sigTokens[cur], ")")) return std::nullopt;
      int depth = 1;
      while (cur > 0 && depth > 0) {
        --cur;
        if (symIs(sigTokens[cur], ")")) ++depth;
        else if (symIs(sigTokens[cur], "(")) --depth;
      }
      if (depth != 0 || cur == 0) return std::nullopt;
      --cur;
    }
  };

  const auto valuesIdxOpt = skipTupleBackward(openIdx);
  if (!valuesIdxOpt || *valuesIdxOpt == 0) return std::nullopt;
  std::size_t pos = *valuesIdxOpt - 1;

  // Optional explicit column list: INSERT INTO tbl (c1, c2) VALUES (...)
  std::vector<std::string> explicitCols;
  bool hasExplicitCols = false;
  if (symIs(sigTokens[pos], ")")) {
    hasExplicitCols = true;
    std::size_t closeColIdx = pos;
    int depth = 1;
    while (pos > 0 && depth > 0) {
      --pos;
      if (symIs(sigTokens[pos], ")")) ++depth;
      else if (symIs(sigTokens[pos], "(")) --depth;
    }
    if (depth != 0 || pos == 0) return std::nullopt;
    for (std::size_t k = pos + 1; k < closeColIdx; ++k) {
      if (isIdentToken(sigTokens[k]))
        explicitCols.push_back(canonicalIdentifier(names.dialect, sigTokens[k].value,
                                                   sigTokens[k].kind == TokenKind::Identifier));
    }
    --pos;
  }

  // Expect [db.][schema.]table before optional column list / VALUES.
  if (!isIdentToken(sigTokens[pos])) return std::nullopt;
  std::vector<std::string> tableName;
  tableName.push_back(canonicalIdentifier(names.dialect, sigTokens[pos].value,
                                          sigTokens[pos].kind == TokenKind::Identifier));
  while (pos >= 2 && symIs(sigTokens[pos - 1], ".") && isIdentToken(sigTokens[pos - 2])) {
    pos -= 2;
    tableName.push_back(canonicalIdentifier(names.dialect, sigTokens[pos].value,
                                            sigTokens[pos].kind == TokenKind::Identifier));
  }
  std::reverse(tableName.begin(), tableName.end());
  if (pos == 0) return std::nullopt;
  --pos;
  if (!wordIs(sigTokens[pos], "INTO")) return std::nullopt;

  // Verify INSERT or REPLACE precedes INTO (allow OR IGNORE / IGNORE / LOW_PRIORITY / DELAYED / HIGH_PRIORITY).
  bool sawInsert = false;
  for (std::size_t back = pos; back > 0;) {
    --back;
    if (symIs(sigTokens[back], ";")) break;
    if (wordIs(sigTokens[back], "INSERT") || wordIs(sigTokens[back], "REPLACE")) {
      sawInsert = true;
      break;
    }
    if (sigTokens[back].kind != TokenKind::Word) break;
  }
  if (!sawInsert) return std::nullopt;

  std::optional<TableDefinition> tableDef;
  if (catalog) tableDef = catalog->findTable(names, tableName);

  auto findColumnDef = [&](const std::string &colName) -> const ColumnDefinition * {
    if (!tableDef) return nullptr;
    const auto wanted = foldAscii(colName);
    for (const auto &c : tableDef->columns) {
      if (foldAscii(c.name) == wanted) return &c;
    }
    return nullptr;
  };

  SignatureHelpItem sig;
  std::string tableDisplay;
  for (std::size_t i = 0; i < tableName.size(); ++i) {
    if (i > 0) tableDisplay += ".";
    tableDisplay += tableName[i];
  }
  if (hasExplicitCols) {
    for (const auto &colName : explicitCols) {
      ParameterHelp p;
      p.label = colName;
      if (const auto *def = findColumnDef(colName)) {
        p.type = sqlTypeText(def->sqlType.get(), def->type);
        p.documentation = def->comment;
        p.optional = !def->nonNullKnown;
      }
      sig.parameters.push_back(std::move(p));
    }
  } else if (tableDef) {
    for (const auto &col : tableDef->columns) {
      if (col.hidden) continue;
      ParameterHelp p;
      p.label = col.name;
      p.type = sqlTypeText(col.sqlType.get(), col.type);
      p.documentation = col.comment;
      p.optional = !col.nonNullKnown;
      sig.parameters.push_back(std::move(p));
    }
  }
  if (sig.parameters.empty()) return std::nullopt;
  sig.documentation = "INSERT INTO " + tableDisplay + " VALUES (...)";
  if (tableDef && !tableDef->comment.empty())
    sig.documentation += " — " + tableDef->comment;
  sig.label = formatSignatureLabel(tableDisplay + " VALUES", sig.parameters, "");

  SignatureHelpResult out;
  out.signatures.push_back(std::move(sig));
  out.activeSignature = 0;
  out.activeParameter = commas;
  out.callRange = {sigTokens[openIdx].range.begin, cursor};
  return out;
}

} // namespace

SignatureHelpResult sqlSignatureHelp(Dialect dialect,
                                     const std::string &source,
                                     std::size_t cursor,
                                     const CatalogSnapshot *catalog,
                                     NameResolutionContext names,
                                     LanguageOptions options) {
  cursor = std::min(cursor, source.size());
  if (source.empty() || source.size() > options.limits.sourceBytes) return {};

  names.dialect = dialect;
  Compilation comp(dialect, source, options, "<signature>");
  lex(comp, false, true);

  // Stop if cursor falls strictly inside a comment or non-trivial token that swallows parens.
  for (const auto &tok : comp.tokens) {
    if (tok.kind == TokenKind::Comment && tok.range.begin < cursor && cursor <= tok.range.end)
      return {};
  }

  std::vector<Token> sigTokens;
  sigTokens.reserve(comp.tokens.size());
  for (const auto &tok : comp.tokens) {
    if (tok.kind == TokenKind::Comment || tok.kind == TokenKind::End) continue;
    if (tok.range.begin >= cursor) break;
    sigTokens.push_back(tok);
  }
  if (sigTokens.empty()) return {};

  struct OpenFrame {
    std::size_t openTokenIndex = 0;
    std::size_t commas = 0;
  };
  std::vector<OpenFrame> frames;
  for (std::size_t i = 0; i < sigTokens.size(); ++i) {
    const auto &tok = sigTokens[i];
    if (symIs(tok, "(")) {
      frames.push_back({i, 0});
    } else if (symIs(tok, ")")) {
      if (!frames.empty() && tok.range.end <= cursor) frames.pop_back();
    } else if (symIs(tok, ",") && !frames.empty()) {
      if (tok.range.end <= cursor) ++frames.back().commas;
    } else if (symIs(tok, ";") && tok.range.end <= cursor) {
      frames.clear();
    }
  }
  if (frames.empty()) return {};

  const auto &innermost = frames.back();
  const std::size_t openIdx = innermost.openTokenIndex;
  const std::size_t commas = innermost.commas;

  if (auto insertHelp = tryInsertValuesHelp(sigTokens, openIdx, commas, cursor, catalog, names))
    return *insertHelp;

  if (openIdx == 0) return {};
  std::size_t nameIdx = openIdx - 1;
  if (!isIdentToken(sigTokens[nameIdx])) return {};

  std::vector<std::string> callParts;
  callParts.push_back(canonicalIdentifier(dialect, sigTokens[nameIdx].value,
                                          sigTokens[nameIdx].kind == TokenKind::Identifier));
  while (nameIdx >= 2 && callParts.size() < 4 && symIs(sigTokens[nameIdx - 1], ".") &&
         isIdentToken(sigTokens[nameIdx - 2])) {
    nameIdx -= 2;
    callParts.push_back(canonicalIdentifier(dialect, sigTokens[nameIdx].value,
                                            sigTokens[nameIdx].kind == TokenKind::Identifier));
  }
  std::reverse(callParts.begin(), callParts.end());

  const auto upperCall = foldAscii(callParts.back());
  if (callParts.size() == 1 && isClauseKeywordBeforeParen(upperCall)) return {};

  // Avoid mistaking INSERT INTO tbl (col1, col2) VALUES (...) target column list for a function call.
  if (nameIdx >= 1 && wordIs(sigTokens[nameIdx - 1], "INTO")) {
    for (std::size_t back = nameIdx - 1; back > 0;) {
      --back;
      if (symIs(sigTokens[back], ";")) break;
      if (wordIs(sigTokens[back], "INSERT") || wordIs(sigTokens[back], "REPLACE"))
        return {};
      if (sigTokens[back].kind != TokenKind::Word) break;
    }
  }

  SignatureHelpResult result;
  result.callRange = {sigTokens[nameIdx].range.begin, cursor};

  std::string displayCallName;
  for (std::size_t i = 0; i < callParts.size(); ++i) {
    if (i > 0) displayCallName += ".";
    displayCallName += callParts[i];
  }

  if (catalog) {
    auto routines = catalog->findRoutines(names, callParts, false);
    if (routines.empty()) routines = catalog->findRoutines(names, callParts, true);
    for (const auto &r : routines) {
      SignatureHelpItem item;
      item.documentation = r.comment;
      item.returnType = r.procedure ? "PROCEDURE" : sqlTypeText(r.sqlType.get(), r.resultType);
      if (r.parameters && !r.parameters->empty()) {
        for (const auto &p : *r.parameters) {
          item.parameters.push_back({p.name.empty() ? "arg" : p.name, p.typeName, {},
                                     p.hasDefault, p.variadic});
        }
      } else {
        const std::size_t fixedCount = std::min<std::size_t>(r.minArguments, 16);
        for (std::size_t i = 0; i < fixedCount; ++i)
          item.parameters.push_back({"arg" + std::to_string(i + 1), "", "", false, false});
        if (r.variadic) {
          item.parameters.push_back({"args", "", "", true, true});
        } else if (r.maxArguments > fixedCount && r.maxArguments <= 16) {
          for (std::size_t i = fixedCount; i < r.maxArguments; ++i)
            item.parameters.push_back({"arg" + std::to_string(i + 1), "", "", true, false});
        }
      }
      item.label = formatSignatureLabel(displayCallName, item.parameters, item.returnType);
      result.signatures.push_back(std::move(item));
    }
  }

  if (result.signatures.empty() && callParts.size() == 1) {
    result.signatures = lookupBuiltinSignatures(upperCall);
  }

  if (result.signatures.empty()) {
    // Fallback to dialect builtinOperator catalog across common arities.
    std::vector<bool> quoted(callParts.size(), false);
    std::vector<std::size_t> arities = {commas + 1, 0, 1, 2, 3, 4};
    std::set<std::pair<std::size_t, std::size_t>> seenArities;
    for (const auto arity : arities) {
      if (auto op = builtinOperator(dialect, callParts, quoted, arity)) {
        if (!seenArities.insert({op->minArguments, op->maxArguments}).second) continue;
        SignatureHelpItem item;
        item.returnType = sqlTypeText(op->nativeResult.get(), op->fixedResult);
        if (op->nativeFormals && !op->nativeFormals->empty()) {
          for (const auto &f : *op->nativeFormals)
            item.parameters.push_back({f.name.empty() ? "arg" : f.name, f.typeName, {}, f.hasDefault, f.variadic});
        } else {
          const bool isVariadic = op->maxArguments > 16;
          const std::size_t shown = std::min<std::size_t>(op->minArguments, 8);
          for (std::size_t i = 0; i < shown; ++i) {
            std::string pType;
            if (op->nativeParameters && i < op->nativeParameters->size())
              pType = sqlTypeText(&(*op->nativeParameters)[i], ValueType::Unknown);
            item.parameters.push_back({"arg" + std::to_string(i + 1), pType, {}, false, false});
          }
          if (isVariadic) {
            item.parameters.push_back({"args", "", "", true, true});
          } else {
            for (std::size_t i = shown; i < std::min<std::size_t>(op->maxArguments, 8); ++i)
              item.parameters.push_back({"arg" + std::to_string(i + 1), "", "", true, false});
          }
        }
        item.label = formatSignatureLabel(displayCallName, item.parameters, item.returnType);
        result.signatures.push_back(std::move(item));
      }
    }
  }

  if (result.signatures.empty()) return {};

  // Pick the best overload matching commas so far.
  std::size_t bestSig = result.signatures.size() - 1;
  for (std::size_t i = 0; i < result.signatures.size(); ++i) {
    const auto &sig = result.signatures[i];
    const bool hasVar = !sig.parameters.empty() && sig.parameters.back().variadic;
    if (hasVar || (!sig.parameters.empty() && commas < sig.parameters.size()) ||
        (sig.parameters.empty() && commas == 0)) {
      bestSig = i;
      break;
    }
  }
  result.activeSignature = bestSig;
  result.activeParameter = commas;
  const auto &chosen = result.signatures[bestSig];
  if (!chosen.parameters.empty() && chosen.parameters.back().variadic &&
      result.activeParameter >= chosen.parameters.size()) {
    result.activeParameter = chosen.parameters.size() - 1;
  }
  return result;
}

} // namespace quesail::sql::compiler
