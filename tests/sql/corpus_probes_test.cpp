#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace quesail::sql::compiler;
namespace fs = std::filesystem;

namespace {

struct JsonValue {
  enum class Type { Null, Bool, Number, String, Array, Object };

  Type type = Type::Null;
  bool boolVal = false;
  double numVal = 0.0;
  std::string strVal;
  std::vector<JsonValue> arrVal;
  std::map<std::string, JsonValue> objVal;

  const JsonValue *find(const std::string &key) const {
    if (type != Type::Object)
      return nullptr;
    const auto it = objVal.find(key);
    return it == objVal.end() ? nullptr : &it->second;
  }

  std::string getString(const std::string &key, const std::string &fallback = {}) const {
    const auto *v = find(key);
    if (!v || v->type != Type::String)
      return fallback;
    return v->strVal;
  }

  std::size_t getSize(const std::string &key) const {
    const auto *v = find(key);
    if (!v || v->type != Type::Number)
      throw std::runtime_error("Expected numeric JSON field: " + key);
    return static_cast<std::size_t>(v->numVal);
  }
};

class JsonParser {
public:
  explicit JsonParser(std::string_view input) : s_(input) {}

  JsonValue parse() {
    skipWs();
    auto v = parseValue();
    skipWs();
    if (pos_ != s_.size())
      throw std::runtime_error("Trailing data in JSON at offset " + std::to_string(pos_));
    return v;
  }

private:
  std::string_view s_;
  std::size_t pos_ = 0;

  void skipWs() {
    while (pos_ < s_.size()) {
      const unsigned char ch = static_cast<unsigned char>(s_[pos_]);
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')
        ++pos_;
      else
        break;
    }
  }

  char peek() const {
    if (pos_ >= s_.size())
      throw std::runtime_error("Unexpected end of JSON input");
    return s_[pos_];
  }

  char get() {
    const char ch = peek();
    ++pos_;
    return ch;
  }

  void expect(char ch) {
    const char actual = get();
    if (actual != ch)
      throw std::runtime_error(std::string("Expected '") + ch + "' in JSON at offset " + std::to_string(pos_ - 1));
  }

  static void appendUtf8(std::string &out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
      out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
      out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
      out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
      out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
      out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
      throw std::runtime_error("Invalid Unicode code point in JSON string");
    }
  }

  std::uint32_t parseHex4() {
    if (pos_ + 4 > s_.size())
      throw std::runtime_error("Truncated \\uXXXX escape in JSON string");
    std::uint32_t val = 0;
    for (int i = 0; i < 4; ++i) {
      const char ch = s_[pos_++];
      val <<= 4;
      if (ch >= '0' && ch <= '9') val |= static_cast<std::uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') val |= static_cast<std::uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') val |= static_cast<std::uint32_t>(ch - 'A' + 10);
      else throw std::runtime_error("Invalid hex digit in \\uXXXX escape");
    }
    return val;
  }

  std::string parseString() {
    expect('"');
    std::string out;
    while (true) {
      const char ch = get();
      if (ch == '"')
        return out;
      if (ch != '\\') {
        out.push_back(ch);
        continue;
      }
      const char esc = get();
      switch (esc) {
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case '/': out.push_back('/'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u': {
        std::uint32_t cp = parseHex4();
        if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
          pos_ += 2;
          const std::uint32_t low = parseHex4();
          if (low < 0xDC00u || low > 0xDFFFu)
            throw std::runtime_error("Invalid UTF-16 low surrogate in JSON string");
          cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
        }
        appendUtf8(out, cp);
        break;
      }
      default:
        throw std::runtime_error(std::string("Invalid escape sequence \\") + esc + " in JSON string");
      }
    }
  }

  JsonValue parseNumber() {
    const std::size_t start = pos_;
    if (s_[pos_] == '-') ++pos_;
    while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    if (pos_ < s_.size() && s_[pos_] == '.') {
      ++pos_;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
      while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
    }
    const std::string token(s_.substr(start, pos_ - start));
    char *endPtr = nullptr;
    const double val = std::strtod(token.c_str(), &endPtr);
    if (!endPtr || static_cast<std::size_t>(endPtr - token.c_str()) != token.size())
      throw std::runtime_error("Invalid JSON number: " + token);
    JsonValue out;
    out.type = JsonValue::Type::Number;
    out.numVal = val;
    return out;
  }

  JsonValue parseArray() {
    expect('[');
    JsonValue out;
    out.type = JsonValue::Type::Array;
    skipWs();
    if (peek() == ']') {
      ++pos_;
      return out;
    }
    while (true) {
      skipWs();
      out.arrVal.push_back(parseValue());
      skipWs();
      const char next = get();
      if (next == ']')
        return out;
      if (next != ',')
        throw std::runtime_error("Expected ',' or ']' in JSON array");
    }
  }

  JsonValue parseObject() {
    expect('{');
    JsonValue out;
    out.type = JsonValue::Type::Object;
    skipWs();
    if (peek() == '}') {
      ++pos_;
      return out;
    }
    while (true) {
      skipWs();
      std::string key = parseString();
      skipWs();
      expect(':');
      skipWs();
      out.objVal[std::move(key)] = parseValue();
      skipWs();
      const char next = get();
      if (next == '}')
        return out;
      if (next != ',')
        throw std::runtime_error("Expected ',' or '}' in JSON object");
    }
  }

  JsonValue parseLiteral(std::string_view lit, JsonValue value) {
    if (s_.substr(pos_, lit.size()) != lit)
      throw std::runtime_error("Invalid JSON literal at offset " + std::to_string(pos_));
    pos_ += lit.size();
    return value;
  }

  JsonValue parseValue() {
    skipWs();
    const char ch = peek();
    if (ch == '"') {
      JsonValue v;
      v.type = JsonValue::Type::String;
      v.strVal = parseString();
      return v;
    }
    if (ch == '{') return parseObject();
    if (ch == '[') return parseArray();
    if (ch == 't') {
      JsonValue v;
      v.type = JsonValue::Type::Bool;
      v.boolVal = true;
      return parseLiteral("true", v);
    }
    if (ch == 'f') {
      JsonValue v;
      v.type = JsonValue::Type::Bool;
      v.boolVal = false;
      return parseLiteral("false", v);
    }
    if (ch == 'n') {
      return parseLiteral("null", JsonValue{});
    }
    if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
      return parseNumber();
    }
    throw std::runtime_error(std::string("Unexpected character '") + ch + "' in JSON at offset " + std::to_string(pos_));
  }
};

std::string readFileText(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("Cannot open file: " + path.string());
  return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

Dialect parseDialectName(const std::string &name) {
  if (name == "mysql") return Dialect::MySQL;
  if (name == "postgresql") return Dialect::PostgreSQL;
  if (name == "sqlite") return Dialect::SQLite;
  if (name == "oracle") return Dialect::Oracle;
  throw std::runtime_error("Unknown engine/dialect in corpus test: " + name);
}

void applyMySqlSqlMode(const std::string &modeSpec, LanguageOptions &lang) {
  std::size_t start = 0;
  while (start <= modeSpec.size()) {
    const std::size_t comma = modeSpec.find(',', start);
    const std::size_t end = comma == std::string::npos ? modeSpec.size() : comma;
    std::string_view token(modeSpec.data() + start, end - start);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front()))) token.remove_prefix(1);
    while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.remove_suffix(1);
    if (token == "IGNORE_SPACE") lang.mysqlIgnoreSpace = true;
    else if (token == "NO_BACKSLASH_ESCAPES") lang.mysqlNoBackslashEscapes = true;
    else if (token == "ANSI_QUOTES") lang.mysqlAnsiQuotes = true;
    else if (token == "PIPES_AS_CONCAT") lang.mysqlPipesAsConcat = true;
    if (comma == std::string::npos)
      break;
    start = comma + 1;
  }
}

void runProbeFile(const fs::path &path, std::size_t &totalOut, std::size_t &strictOut, std::size_t &skippedOut) {
  const JsonValue root = JsonParser(readFileText(path)).parse();
  const auto *cases = root.find("cases");
  if (!cases || cases->type != JsonValue::Type::Array)
    throw std::runtime_error("Missing 'cases' array in " + path.string());

  std::size_t fileTotal = 0;
  std::size_t fileStrict = 0;
  std::size_t fileSkipped = 0;

  for (const auto &entry : cases->arrVal) {
    const std::string engine = entry.getString("engine");
    const std::string id = entry.getString("id");
    const std::string sql = entry.getString("sql");
    const std::string expect = entry.getString("expect");
    const std::string stage = entry.getString("stage");
    const std::string mysqlMode = entry.getString("mysql_sql_mode");

    const Dialect dialect = parseDialectName(engine);
    LanguageOptions lang;
    if (!mysqlMode.empty())
      applyMySqlSqlMode(mysqlMode, lang);

    const auto cst = quesail::sql::cst::parseSqlCst(dialect, sql, lang);
    if (!cst.green || cst.green->toText() != sql) {
      throw std::runtime_error("CST round-trip mismatch in " + path.filename().string() +
                               " [" + engine + "/" + id + "]");
    }

    const auto compiled = compile(dialect, sql, lang);
    if (!compiled) {
      throw std::runtime_error("Null compile result in " + path.filename().string() +
                               " [" + engine + "/" + id + "]");
    }

    ++fileTotal;
    if (stage == "runtime" || stage == "semantic-binding") {
      ++fileSkipped;
      continue;
    }

    if (expect != "accept" && expect != "reject") {
      throw std::runtime_error("Invalid expect='" + expect + "' in " + path.filename().string() +
                               " [" + engine + "/" + id + "]");
    }
    const bool wantOk = (expect == "accept");
    if (compiled->ok() != wantOk) {
      std::ostringstream err;
      err << "Probe mismatch in " << path.filename().string()
          << " [" << engine << "/" << id << "] (stage='" << stage << "', mysql_sql_mode='" << mysqlMode << "'):"
          << " expected " << expect << ", got " << (compiled->ok() ? "accept" : "reject");
      if (!compiled->diagnostics.empty())
        err << " (" << compiled->diagnostics.front().message << ")";
      throw std::runtime_error(err.str());
    }
    ++fileStrict;
  }

  std::cout << "PASS probe file " << path.filename().string()
            << ": total=" << fileTotal << " strict=" << fileStrict
            << " runtime_or_binding_skipped=" << fileSkipped << "\n";
  totalOut += fileTotal;
  strictOut += fileStrict;
  skippedOut += fileSkipped;
}

std::vector<std::string> splitWhitespace(const std::string &line) {
  std::istringstream in(line);
  std::vector<std::string> tokens;
  std::string tok;
  while (in >> tok)
    tokens.push_back(std::move(tok));
  return tokens;
}

struct SampleFileStats {
  std::size_t totalCases = 0;
  std::size_t validCases = 0;
  std::size_t validPassed = 0;
  std::size_t routineOrBlockCases = 0;
  std::size_t routineOrBlockPassed = 0;
};

std::string toAsciiUpper(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv)
    out.push_back(static_cast<char>(std::toupper(ch)));
  return out;
}

std::size_t skipLeadingSqlTrivia(std::string_view sql, std::size_t pos) {
  while (pos < sql.size()) {
    const unsigned char ch = static_cast<unsigned char>(sql[pos]);
    if (std::isspace(ch)) {
      ++pos;
      continue;
    }
    if (ch == '-' && pos + 1 < sql.size() && sql[pos + 1] == '-') {
      const std::size_t nl = sql.find('\n', pos + 2);
      pos = (nl == std::string_view::npos) ? sql.size() : nl + 1;
      continue;
    }
    if (ch == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*') {
      const std::size_t end = sql.find("*/", pos + 2);
      pos = (end == std::string_view::npos) ? sql.size() : end + 2;
      continue;
    }
    break;
  }
  return pos;
}

std::string nextSqlWord(std::string_view sql, std::size_t &pos) {
  pos = skipLeadingSqlTrivia(sql, pos);
  if (pos >= sql.size()) return {};
  const std::size_t start = pos;
  const unsigned char first = static_cast<unsigned char>(sql[pos]);
  if (!std::isalpha(first) && first != '_') return {};
  while (pos < sql.size()) {
    const unsigned char ch = static_cast<unsigned char>(sql[pos]);
    if (std::isalnum(ch) || ch == '_' || ch == '$') ++pos;
    else break;
  }
  return toAsciiUpper(sql.substr(start, pos - start));
}

bool startsWithRoutineOrBlockKeyword(std::string_view sql) {
  std::size_t pos = 0;
  std::string w = nextSqlWord(sql, pos);
  if (w == "DELIMITER" || w == "DECLARE" || w == "DO") return true;
  if (w != "CREATE") return false;
  w = nextSqlWord(sql, pos);
  if (w == "OR") {
    if (nextSqlWord(sql, pos) != "REPLACE") return false;
    w = nextSqlWord(sql, pos);
  }
  if (w == "DEFINER") {
    // Advance past DEFINER = 'user'@'host' / CURRENT_USER without exceeding header scope.
    for (int step = 0; step < 8 && pos < sql.size(); ++step) {
      const std::size_t next = skipLeadingSqlTrivia(sql, pos);
      if (next >= sql.size()) return false;
      const char ch = sql[next];
      if (ch == '=' || ch == '@' || ch == ':') {
        pos = next + 1;
        continue;
      }
      if (ch == '\'' || ch == '"' || ch == '`') {
        const std::size_t close = sql.find(ch, next + 1);
        if (close == std::string_view::npos) return false;
        pos = close + 1;
        continue;
      }
      w = nextSqlWord(sql, pos);
      if (w == "FUNCTION" || w == "PROCEDURE" || w == "TRIGGER" || w == "PACKAGE")
        return true;
    }
    return false;
  }
  while (w == "EDITIONABLE" || w == "NONEDITIONABLE" || w == "TEMP" || w == "TEMPORARY")
    w = nextSqlWord(sql, pos);
  return w == "FUNCTION" || w == "PROCEDURE" || w == "TRIGGER" || w == "PACKAGE";
}

std::size_t skipStatementSeparators(Dialect dialect, std::string_view sql, std::size_t pos) {
  while (pos < sql.size()) {
    pos = skipLeadingSqlTrivia(sql, pos);
    if (pos >= sql.size()) break;
    if (sql[pos] == ';') {
      ++pos;
      continue;
    }
    if (dialect == Dialect::Oracle && sql[pos] == '/') {
      const std::size_t next = pos + 1;
      if (next == sql.size() || std::isspace(static_cast<unsigned char>(sql[next]))) {
        pos = next;
        continue;
      }
    }
    break;
  }
  return pos;
}

bool tryCompileRoutineOrBlock(Dialect dialect, const std::string &sql) {
  std::string remaining = sql;
  for (int chunk = 0; chunk < 16; ++chunk) {
    const std::size_t start = skipStatementSeparators(dialect, remaining, 0);
    if (start >= remaining.size()) return chunk > 0;
    if (start > 0) remaining.erase(0, start);
    if (!startsWithRoutineOrBlockKeyword(remaining)) {
      const auto compiled = compile(dialect, remaining, {});
      return compiled && compiled->ok();
    }
    const auto routine = compileRoutine(dialect, remaining, {});
    if (routine.ok()) return true;
    if (routine.diagnostics.size() != 1 ||
        routine.diagnostics.front().message != "unexpected statement after routine")
      return false;
    const std::size_t end = routine.diagnostics.front().range.begin;
    if (end == 0 || end >= remaining.size()) return false;
    remaining.erase(0, end);
  }
  return false;
}

SampleFileStats runImportedSqltestFile(const fs::path &path, Dialect dialect) {
  std::string source = readFileText(path);
  std::size_t offset = source.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;

  auto nextLine = [&]() -> std::string_view {
    const std::size_t start = offset;
    const std::size_t nl = source.find('\n', start);
    const std::size_t end = (nl == std::string::npos) ? source.size() : nl;
    offset = (nl == std::string::npos) ? end : nl + 1;
    std::string_view sv(source.data() + start, end - start);
    if (!sv.empty() && sv.back() == '\r')
      sv.remove_suffix(1);
    return sv;
  };

  SampleFileStats stats;
  while (offset < source.size()) {
    const std::string header(nextLine());
    const auto tokens = splitWhitespace(header);
    if (tokens.empty() || (!tokens[0].empty() && tokens[0].front() == '#'))
      continue;
    if (tokens[0] != "case" && tokens[0] != "catalog")
      continue;

    std::string delim;
    for (auto it = tokens.rbegin(); it != tokens.rend(); ++it) {
      if (it->size() > 2 && it->compare(0, 2, "<<") == 0) {
        delim = it->substr(2);
        break;
      }
    }
    if (delim.empty())
      continue;

    const std::size_t bodyStart = offset;
    std::size_t bodyEnd = offset;
    bool closed = false;
    while (offset < source.size()) {
      const std::size_t lineStart = offset;
      if (nextLine() == delim) {
        bodyEnd = lineStart;
        closed = true;
        break;
      }
    }
    if (!closed)
      throw std::runtime_error("Unclosed block delimiter <<" + delim + " in " + path.string());

    if (tokens[0] == "catalog")
      continue;

    const std::string sql = source.substr(bodyStart, bodyEnd - bodyStart);
    const std::string caseName = tokens.size() >= 2 ? tokens[1] : "<unnamed>";
    const bool isPlainValid = (tokens.size() == 4 && tokens[2] == "valid");

    const auto cst = quesail::sql::cst::parseSqlCst(dialect, sql, {});
    if (!cst.green || cst.green->toText() != sql) {
      throw std::runtime_error("CST round-trip mismatch in " + path.filename().string() +
                               " case '" + caseName + "'");
    }

    const auto compiled = compile(dialect, sql, {});
    if (!compiled) {
      throw std::runtime_error("Null compile result in " + path.filename().string() +
                               " case '" + caseName + "'");
    }

    ++stats.totalCases;
    if (isPlainValid) {
      ++stats.validCases;
      if (compiled->ok()) {
        ++stats.validPassed;
      } else if (startsWithRoutineOrBlockKeyword(sql)) {
        ++stats.routineOrBlockCases;
        if (tryCompileRoutineOrBlock(dialect, sql))
          ++stats.routineOrBlockPassed;
      }
    }
  }
  return stats;
}

void runImportedDialectSamples(const fs::path &importedDir) {
  const fs::path baselinePath = importedDir / "baseline.json";
  const JsonValue baseline = JsonParser(readFileText(baselinePath)).parse();
  const auto *files = baseline.find("files");
  if (!files || files->type != JsonValue::Type::Array || files->arrVal.empty())
    throw std::runtime_error("Missing or empty 'files' array in " + baselinePath.string());

  std::size_t grandTotal = 0;
  std::size_t grandValid = 0;
  std::size_t grandPassed = 0;
  std::size_t grandRoutineCases = 0;
  std::size_t grandRoutinePassed = 0;
  for (const auto &entry : files->arrVal) {
    const std::string relPath = entry.getString("path");
    const std::string dialectName = entry.getString("dialect");
    const std::size_t minTotal = entry.getSize("min_total_cases");
    const std::size_t minValid = entry.getSize("min_valid_cases");
    const std::size_t minValidPassed = entry.getSize("min_valid_passed");

    const Dialect dialect = parseDialectName(dialectName);
    const SampleFileStats stats = runImportedSqltestFile(importedDir / relPath, dialect);
    const std::size_t combinedPassed = stats.validPassed + stats.routineOrBlockPassed;
    std::cout << "PASS imported " << relPath
              << ": total=" << stats.totalCases << " (min " << minTotal << ")"
              << " valid=" << stats.validCases << " (min " << minValid << ")"
              << " valid_passed=" << stats.validPassed << " (min " << minValidPassed << ")"
              << " routine_or_block=" << stats.routineOrBlockCases
              << " routine_or_block_passed=" << stats.routineOrBlockPassed
              << " combined_valid_passed=" << combinedPassed << "\n";

    if (stats.totalCases < minTotal || stats.validCases < minValid || stats.validPassed < minValidPassed) {
      std::ostringstream err;
      err << "Imported dialect sample ratchet regression in " << relPath
          << ": total=" << stats.totalCases << "/" << minTotal
          << ", valid=" << stats.validCases << "/" << minValid
          << ", valid_passed=" << stats.validPassed << "/" << minValidPassed;
      throw std::runtime_error(err.str());
    }
    grandTotal += stats.totalCases;
    grandValid += stats.validCases;
    grandPassed += stats.validPassed;
    grandRoutineCases += stats.routineOrBlockCases;
    grandRoutinePassed += stats.routineOrBlockPassed;
  }

  std::cout << "SUMMARY imported-dialect-samples: total=" << grandTotal
            << " valid=" << grandValid << " valid_passed=" << grandPassed
            << " routine_or_block=" << grandRoutineCases
            << " routine_or_block_passed=" << grandRoutinePassed
            << " combined_valid_passed=" << (grandPassed + grandRoutinePassed) << "\n";
}

} // namespace

int main(int argc, char **argv) {
  try {
    const fs::path corpusDir = argc >= 2 ? fs::path(argv[1]) : fs::path("tests/sql/corpus");
    if (!fs::exists(corpusDir) || !fs::is_directory(corpusDir))
      throw std::runtime_error("Corpus directory not found: " + corpusDir.string());

    std::size_t probeTotal = 0;
    std::size_t probeStrict = 0;
    std::size_t probeSkipped = 0;
    runProbeFile(corpusDir / "native-probes.json", probeTotal, probeStrict, probeSkipped);
    runProbeFile(corpusDir / "postgresql-ddl-probes.json", probeTotal, probeStrict, probeSkipped);
    std::cout << "SUMMARY probes: total=" << probeTotal << " strict=" << probeStrict
              << " runtime_or_binding_skipped=" << probeSkipped << "\n";

    runImportedDialectSamples(corpusDir / "imported-dialect-samples");
    std::cout << "PASS corpus_probes_test\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "FAIL corpus_probes_test: " << ex.what() << "\n";
    return 1;
  }
}
