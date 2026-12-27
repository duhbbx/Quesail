#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <variant>
#include <vector>

namespace fs = std::filesystem;
namespace sql = quesail::sql::compiler;

namespace {
constexpr std::pair<sql::DiagnosticCode, std::string_view> diagnosticNames[] = {
    {sql::DiagnosticCode::InvalidEncoding, "InvalidEncoding"},
    {sql::DiagnosticCode::LexicalError, "LexicalError"},
    {sql::DiagnosticCode::ExpectedToken, "ExpectedToken"},
    {sql::DiagnosticCode::UnsupportedSyntax, "UnsupportedSyntax"},
    {sql::DiagnosticCode::UnsupportedVersion, "UnsupportedVersion"},
    {sql::DiagnosticCode::ResourceLimit, "ResourceLimit"},
    {sql::DiagnosticCode::DuplicateAlias, "DuplicateAlias"},
    {sql::DiagnosticCode::UnknownTable, "UnknownTable"},
    {sql::DiagnosticCode::UnknownParameter, "UnknownParameter"},
    {sql::DiagnosticCode::UnknownColumn, "UnknownColumn"},
    {sql::DiagnosticCode::AmbiguousColumn, "AmbiguousColumn"},
    {sql::DiagnosticCode::InvalidQueryShape, "InvalidQueryShape"},
    {sql::DiagnosticCode::Stopped, "Stopped"},
    {sql::DiagnosticCode::UnknownRoutine, "UnknownRoutine"},
    {sql::DiagnosticCode::RoutineArgumentCount, "RoutineArgumentCount"},
    {sql::DiagnosticCode::RoutineArgumentName, "RoutineArgumentName"},
    {sql::DiagnosticCode::CursorRuntime, "CursorRuntime"},
};

enum class Outcome {
  Valid, SyntaxError, SemanticError, Unsupported, RoutineValid, RoutineError, RoutineRuntime,
  ScriptValid, ScriptError
};

struct Expectation {
  Outcome outcome;
  std::optional<sql::DiagnosticCode> diagnostic;
};

Expectation readExpectation(const std::string &outcome, std::istringstream &entry) {
  if (outcome == "routine-runtime")
    return {Outcome::RoutineRuntime, sql::DiagnosticCode::CursorRuntime};
  if (outcome == "script-valid")
    return {Outcome::ScriptValid, {}};
  if (outcome == "valid" || outcome == "routine-valid" || outcome == "unsupported") {
    if (outcome == "unsupported")
      return {Outcome::Unsupported, sql::DiagnosticCode::UnsupportedSyntax};
    return {outcome == "valid" ? Outcome::Valid : Outcome::RoutineValid, {}};
  }
  if (outcome != "syntax-error" && outcome != "semantic-error" && outcome != "routine-error" &&
      outcome != "script-error")
    throw std::runtime_error("unknown outcome: " + outcome);
  const auto failure = outcome == "syntax-error" ? Outcome::SyntaxError :
                       outcome == "semantic-error" ? Outcome::SemanticError :
                       outcome == "routine-error" ? Outcome::RoutineError : Outcome::ScriptError;
  const auto optionStart = entry.tellg();
  std::string diagnostic;
  if ((entry >> diagnostic) && (diagnostic.compare(0, 2, "<<") == 0 ||
                               diagnostic.compare(0, 8, "catalog=") == 0 ||
                               diagnostic.compare(0, 8, "version=") == 0)) {
    entry.seekg(optionStart);
    return {failure, {}};
  }
  for (const auto &[code, name] : diagnosticNames) {
    if (diagnostic != name)
      continue;
    if (outcome == "syntax-error" && code == sql::DiagnosticCode::UnsupportedSyntax)
      throw std::runtime_error("use 'unsupported' for a known grammar gap");
    return {failure, code};
  }
  throw std::runtime_error("expected a diagnostic code after " + outcome +
                           (diagnostic.empty() ? "" : ": " + diagnostic));
}

bool matches(const Expectation &expected, bool ok, bool syntaxValid,
             const std::vector<sql::Diagnostic> &diagnostics) {
  switch (expected.outcome) {
  case Outcome::Valid:
  case Outcome::RoutineValid:
  case Outcome::ScriptValid:
    return ok;
  case Outcome::SyntaxError:
  case Outcome::Unsupported:
    if (syntaxValid) return false;
    break;
  case Outcome::SemanticError:
    if (!syntaxValid) return false;
    break;
  case Outcome::RoutineError:
  case Outcome::RoutineRuntime:
  case Outcome::ScriptError:
    break;
  }
  return !ok && std::any_of(diagnostics.begin(), diagnostics.end(),
      [&](const auto &entry) {
        if (expected.diagnostic) return entry.code == *expected.diagnostic;
        return entry.code != sql::DiagnosticCode::UnsupportedSyntax &&
               entry.code != sql::DiagnosticCode::ResourceLimit &&
               entry.code != sql::DiagnosticCode::Stopped;
      });
}

std::string_view diagnosticName(sql::DiagnosticCode code) {
  for (const auto &[value, label] : diagnosticNames)
    if (value == code) return label;
  return "unknown diagnostic";
}

void printDiagnostics(std::ostream &output, const sql::SourceBuffer &source,
                      const std::vector<sql::Diagnostic> &diagnostics, std::size_t firstLine) {
  for (const auto &diagnostic : diagnostics) {
    const auto position = source.position(diagnostic.range.begin);
    output << '\n' << "  " << firstLine + position.line - 1 << ':' << position.byteColumn
           << ' ' << diagnosticName(diagnostic.code) << " - " << diagnostic.message;
  }
}

void requireMatch(const Expectation &expected, const sql::SourceBuffer &source,
                  bool ok, bool syntaxValid, const std::vector<sql::Diagnostic> &diagnostics,
                  const std::string &outcome, std::size_t firstLine) {
  if (matches(expected, ok, syntaxValid, diagnostics))
    return;
  std::ostringstream error;
  error << "expected " << outcome;
  if (expected.diagnostic) error << ' ' << diagnosticName(*expected.diagnostic);
  error << ", got " << (ok ? "accepted" : "rejected");
  if (expected.outcome == Outcome::Valid || expected.outcome == Outcome::SyntaxError ||
      expected.outcome == Outcome::Unsupported || expected.outcome == Outcome::SemanticError)
    error << " (syntax " << (syntaxValid ? "valid" : "invalid") << ')';
  printDiagnostics(error, source, diagnostics, firstLine);
  throw std::runtime_error(error.str());
}

struct SqlBlock {
  std::string text;
  std::size_t firstLine;
};

void loadCatalog(sql::Dialect dialect, const sql::LanguageOptions &options, const SqlBlock &block, sql::ScriptContext &context) {
  // Read-only query frontends need a separate declaration dialect to seed
  // fixture catalogs. H2 and PostgreSQL supply the respective identifier rules.
  const auto declarationDialect = dialect == sql::Dialect::Kylin ? sql::Dialect::H2 :
      (dialect == sql::Dialect::InfluxDb3 || dialect == sql::Dialect::Druid || dialect == sql::Dialect::Pinot) ? sql::Dialect::PostgreSQL : dialect;
  auto schema = sql::compile(declarationDialect, block.text, options);
  if (!schema->ok()) {
    std::ostringstream error;
    error << "invalid catalog fixture";
    printDiagnostics(error, schema->source, schema->diagnostics, block.firstLine);
    throw std::runtime_error(error.str());
  }
  if (schema->model.roots.empty()) throw std::runtime_error("empty catalog fixture");
  for (auto root : schema->model.roots) {
    const auto &statement = schema->model.at(root - 1);
    const bool supportedType = dialect == sql::Dialect::SQLServer && statement.ddl &&
        statement.ddl->object == sql::ObjectKind::Type;
    const bool edbPackage = options.extension == sql::SqlExtension::EdbAdvancedServer &&
        statement.package && !statement.package->drop && !statement.package->bodyOnly;
    const bool table = statement.ddl && statement.ddl->object == sql::ObjectKind::Table;
    const bool ctas = table && statement.source;
    const bool hasColumns = statement.kind == sql::StatementKind::Create &&
        (table || supportedType) && (!statement.ddl->definitions.empty() || ctas);
    if (!hasColumns && !edbPackage)
      throw std::runtime_error("catalog fixture requires a table with known columns, a SQL Server table type, or an EDB package specification");
    if (const auto error = context.observe(schema->model, root))
      throw std::runtime_error("invalid catalog fixture: " + error->message);
    if (ctas && statement.ddl->definitions.empty()) {
      const auto inferred = context.findTable(statement.context, statement.ddl->name);
      if (!inferred || !inferred->arityKnown || !inferred->complete || inferred->columns.empty())
        throw std::runtime_error("catalog fixture CTAS requires a complete output schema");
    }
  }
}

sql::LanguageOptions fixtureLanguage(sql::DialectProfile profile, const std::string &version) {
  sql::LanguageOptions options;
  options.extension = profile.extension;
  if (version.empty()) return options;
  const auto parsed = sql::parseEngineVersion(version);
  if (!parsed) throw std::runtime_error("invalid server version: " + version);
  using Dialect = sql::Dialect;
  using Extension = sql::SqlExtension;
  if (profile.dialect == Dialect::OceanBase || profile.extension == Extension::OceanBaseOracle) {
    options.oceanBaseVersion = parsed;
    return options;
  }
  if (profile.extension == Extension::OpenGauss) {
    options.openGaussVersion = parsed;
    return options;
  }
  if (profile.extension == Extension::AlloyDb || profile.extension == Extension::EdbAdvancedServer) {
    options.nativeProductVersion = parsed;
    options.postgresMajor = parsed->major;
    return options;
  }
  if (profile.extension == Extension::HighGo || profile.extension == Extension::Hologres ||
      !sql::usesCoreSqlGrammar(profile.extension)) {
    options.nativeProductVersion = parsed;
    return options;
  }
  switch (profile.dialect) {
  case Dialect::MySQL:
    options.mySqlVersion = sql::parseMySqlVersion(version);
    if (!options.mySqlVersion) throw std::runtime_error("MySQL version requires a minor number");
    break;
  case Dialect::MariaDB:
    if (!parsed->minor || parsed->revision) throw std::runtime_error("invalid MariaDB version");
    options.mariaDbVersion = {parsed->major, *parsed->minor};
    break;
  case Dialect::PostgreSQL: options.postgresMajor = parsed->major; break;
  case Dialect::Firebird:
  case Dialect::H2:
  case Dialect::HsqlDb:
  case Dialect::Derby:
  case Dialect::Trino: options.nativeProductVersion = parsed; break;
  case Dialect::SparkSql:
  case Dialect::Snowflake:
  case Dialect::Impala:
  case Dialect::Dremio:
  case Dialect::Databend:
  case Dialect::Kylin:
  case Dialect::SapHana:
  case Dialect::Phoenix:
  case Dialect::Informix:
  case Dialect::Vertica:
  case Dialect::Teradata:
  case Dialect::Exasol:
  case Dialect::Drill:
  case Dialect::MonetDb:
  case Dialect::QuestDb:
  case Dialect::InfluxDb3:
  case Dialect::CnosDb:
  case Dialect::Tdengine:
  case Dialect::IoTDbTable:
  case Dialect::Cassandra:
  case Dialect::Druid:
  case Dialect::Pinot:
  case Dialect::Cubrid:
  case Dialect::SqlAnywhere:
  case Dialect::KsqlDb:
  case Dialect::VoltDb:
  case Dialect::GoogleSql: options.nativeProductVersion = parsed; break;
  case Dialect::Oracle:
    options.oracleMajor = parsed->major;
    options.oracleReleaseUpdate = parsed->minor;
    break;
  case Dialect::SQLServer: options.sqlServerMajor = parsed->major; break;
  case Dialect::TiDB:
    if (parsed->revision) throw std::runtime_error("invalid TiDB version");
    options.tiDbVersion = parsed;
    break;
  case Dialect::SQLite:
    if (parsed->major > 999 || parsed->minor.value_or(0) > 999 ||
        parsed->patch.value_or(0) > 999 || parsed->revision)
      throw std::runtime_error("invalid SQLite version");
    options.sqliteVersionNumber = parsed->major * 1000000 +
        parsed->minor.value_or(0) * 1000 + parsed->patch.value_or(0);
    break;
  default:
    throw std::runtime_error("server version is not modeled for this fixture dialect");
  }
  return options;
}
struct DialectCoverage {
  std::size_t validStatements = 0;
  std::size_t statementsWithoutNode = 0;
  std::size_t totalSignificantTokens = 0;
  std::size_t rootBareTokens = 0;
  std::size_t wrappedFineGrainedTokens = 0;
  std::vector<std::string> bareSamples;
};

struct CstCoverageStats {
  std::size_t validStatements = 0;
  std::size_t losslessMismatches = 0;
  std::size_t statementsWithoutNode = 0;
  std::size_t totalSignificantTokens = 0;
  std::size_t rootBareTokens = 0;
  std::size_t wrappedFineGrainedTokens = 0;
  std::map<std::string, DialectCoverage> byDialect;

  double fineGrainedPct() const {
    return totalSignificantTokens == 0
               ? 100.0
               : (100.0 * static_cast<double>(wrappedFineGrainedTokens)) /
                     static_cast<double>(totalSignificantTokens);
  }
};

struct CstCoverageBaseline {
  std::size_t validStatementsMin = 0;
  std::size_t maxLosslessMismatches = 0;
  std::size_t maxStatementsWithoutNode = 0;
  std::size_t maxRootBareTokens = 0;
  double minFineGrainedCoveragePct = 0.0;
};

bool isSignificantCoverageToken(const quesail::sql::cst::GreenToken &tok) {
  using quesail::sql::cst::SyntaxKind;
  if (tok.kind == SyntaxKind::EndOfFile || tok.kind == SyntaxKind::Semicolon) return false;
  if (tok.text == "," || tok.text == "(" || tok.text == ")") return false;
  return true;
}

void walkCoverageNode(const quesail::sql::cst::GreenNode &node, std::size_t depth,
                      CstCoverageStats &stats, DialectCoverage &dc, bool &sawBare) {
  using quesail::sql::cst::GreenNode;
  using quesail::sql::cst::GreenToken;
  for (const auto &child : node.children) {
    if (const auto *tokPtr = std::get_if<std::shared_ptr<const GreenToken>>(&child)) {
      if (!*tokPtr || !isSignificantCoverageToken(**tokPtr)) continue;
      ++stats.totalSignificantTokens;
      ++dc.totalSignificantTokens;
      if (depth == 1) {
        ++stats.rootBareTokens;
        ++dc.rootBareTokens;
        sawBare = true;
      }
      if (depth >= 3) {
        ++stats.wrappedFineGrainedTokens;
        ++dc.wrappedFineGrainedTokens;
      }
    } else if (const auto *nodePtr = std::get_if<std::shared_ptr<const GreenNode>>(&child)) {
      if (*nodePtr) walkCoverageNode(**nodePtr, depth + 1, stats, dc, sawBare);
    }
  }
}

void recordCstCoverage(const std::string &caseRef, const sql::Compilation &comp,
                       CstCoverageStats &stats) {
  using quesail::sql::cst::GreenNode;
  ++stats.validStatements;
  const std::string dialectKey = caseRef.substr(0, caseRef.find('/'));
  auto &dc = stats.byDialect[dialectKey];
  ++dc.validStatements;
  if (!comp.cstRoot || comp.cstRoot->toText() != comp.source.text()) {
    ++stats.losslessMismatches;
    return;
  }
  bool hasSubNode = false;
  for (const auto &child : comp.cstRoot->children) {
    if (const auto *nodePtr = std::get_if<std::shared_ptr<const GreenNode>>(&child)) {
      if (*nodePtr) {
        hasSubNode = true;
        break;
      }
    }
  }
  if (!hasSubNode) {
    ++stats.statementsWithoutNode;
    ++dc.statementsWithoutNode;
  }
  bool sawBare = false;
  walkCoverageNode(*comp.cstRoot, 1, stats, dc, sawBare);
  if (sawBare && dc.bareSamples.size() < 5) {
    std::string snippet(comp.source.text().substr(0, 96));
    std::replace(snippet.begin(), snippet.end(), '\n', ' ');
    std::replace(snippet.begin(), snippet.end(), '\r', ' ');
    dc.bareSamples.push_back(caseRef + " :: " + snippet);
  }
}

double extractJsonNumber(const std::string &json, const std::string &key) {
  const std::string needle = "\"" + key + "\"";
  const auto kpos = json.find(needle);
  if (kpos == std::string::npos)
    throw std::runtime_error("missing baseline key: " + key);
  auto pos = json.find(':', kpos + needle.size());
  if (pos == std::string::npos)
    throw std::runtime_error("invalid baseline JSON near key: " + key);
  ++pos;
  while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
  std::size_t consumed = 0;
  const double value = std::stod(json.substr(pos), &consumed);
  if (consumed == 0)
    throw std::runtime_error("non-numeric baseline value for key: " + key);
  return value;
}

CstCoverageBaseline loadCoverageBaseline(const fs::path &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot open CST coverage baseline: " + path.string());
  const std::string json{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  CstCoverageBaseline b;
  b.validStatementsMin = static_cast<std::size_t>(extractJsonNumber(json, "valid_statements_min"));
  b.maxLosslessMismatches = static_cast<std::size_t>(extractJsonNumber(json, "max_lossless_mismatches"));
  b.maxStatementsWithoutNode = static_cast<std::size_t>(extractJsonNumber(json, "max_statements_without_node"));
  b.maxRootBareTokens = static_cast<std::size_t>(extractJsonNumber(json, "max_root_bare_tokens"));
  b.minFineGrainedCoveragePct = extractJsonNumber(json, "min_fine_grained_coverage_pct");
  return b;
}

void printCoverageReport(const CstCoverageStats &stats, bool detailed) {
  std::cout << std::fixed << std::setprecision(2)
            << "CST coverage: valid_statements=" << stats.validStatements
            << " lossless_mismatches=" << stats.losslessMismatches
            << " statements_without_node=" << stats.statementsWithoutNode
            << " total_significant_tokens=" << stats.totalSignificantTokens
            << " root_bare_tokens=" << stats.rootBareTokens
            << " wrapped_fine_grained_tokens=" << stats.wrappedFineGrainedTokens
            << " fine_grained_coverage_pct=" << stats.fineGrainedPct() << "%\n";
  if (!detailed) return;
  std::vector<std::pair<std::string, const DialectCoverage *>> rows;
  rows.reserve(stats.byDialect.size());
  for (const auto &[name, dc] : stats.byDialect) rows.emplace_back(name, &dc);
  std::sort(rows.begin(), rows.end(), [](const auto &a, const auto &b) {
    if (a.second->rootBareTokens != b.second->rootBareTokens)
      return a.second->rootBareTokens > b.second->rootBareTokens;
    const double pa = a.second->totalSignificantTokens
                          ? 100.0 * static_cast<double>(a.second->wrappedFineGrainedTokens) /
                                static_cast<double>(a.second->totalSignificantTokens)
                          : 100.0;
    const double pb = b.second->totalSignificantTokens
                          ? 100.0 * static_cast<double>(b.second->wrappedFineGrainedTokens) /
                                static_cast<double>(b.second->totalSignificantTokens)
                          : 100.0;
    return pa < pb;
  });
  std::cout << "--- Top 20 dialects by root_bare_tokens / lowest fine_grained_pct ---\n";
  const std::size_t limit = std::min<std::size_t>(20, rows.size());
  for (std::size_t i = 0; i < limit; ++i) {
    const auto &[name, dc] = rows[i];
    const double pct = dc->totalSignificantTokens
                           ? 100.0 * static_cast<double>(dc->wrappedFineGrainedTokens) /
                                 static_cast<double>(dc->totalSignificantTokens)
                           : 100.0;
    std::cout << "  " << std::left << std::setw(20) << name << std::right
              << " stmts=" << std::setw(5) << dc->validStatements
              << " no_node=" << std::setw(4) << dc->statementsWithoutNode
              << " bare=" << std::setw(6) << dc->rootBareTokens
              << " fg=" << std::setw(6) << std::fixed << std::setprecision(2) << pct << "%\n";
    for (const auto &sample : dc->bareSamples)
      std::cout << "      sample: " << sample << '\n';
  }
}

void checkFixture(sql::DialectProfile profile, SqlBlock block, const Expectation &expected,
                  const std::string &outcome, const SqlBlock *catalogFixture,
                  const std::string &version, const std::string &caseRef = {},
                  CstCoverageStats *coverage = nullptr) {
  const auto dialect = profile.dialect;
  const auto options = fixtureLanguage(profile, version);
  sql::MemoryCatalog emptyCatalog;
  sql::ScriptContext context(dialect, &emptyCatalog);
  const sql::CatalogSnapshot *catalog = nullptr;
  if (catalogFixture) {
    loadCatalog(dialect, options, *catalogFixture, context);
    catalog = &context;
  }
  if (expected.outcome == Outcome::ScriptValid || expected.outcome == Outcome::ScriptError) {
    const auto script = sql::checkSqlScript(dialect, block.text, options, catalog);
    requireMatch(expected, sql::SourceBuffer(std::move(block.text)), script.ok(), false,
                 script.diagnostics, outcome, block.firstLine);
  } else if (expected.outcome == Outcome::RoutineValid || expected.outcome == Outcome::RoutineError ||
      expected.outcome == Outcome::RoutineRuntime) {
    const auto routine = sql::compileRoutine(dialect, block.text, options, catalog);
    const sql::SourceBuffer original(std::move(block.text));
    if (expected.outcome == Outcome::RoutineRuntime) {
      requireMatch({Outcome::RoutineValid, {}}, original, routine.ok(), false,
                   routine.diagnostics, "a valid routine", block.firstLine);
      if (routine.runtimeDiagnostics.empty())
        throw std::runtime_error("expected a cursor runtime diagnostic");
    } else
      requireMatch(expected, original, routine.ok(), false, routine.diagnostics, outcome, block.firstLine);
  } else {
    const auto statement = sql::compile(dialect, std::move(block.text), options, catalog);
    if (expected.outcome==Outcome::Valid && !statement->ok()) {
      std::vector<sql::Token> significant;
      for (const auto &token:statement->tokens)
        if (token.kind!=sql::TokenKind::Comment) significant.push_back(token);
      constexpr std::string_view delimiter = "DELIMITER";
      const bool clientRoutine = !significant.empty() &&
          significant.front().kind == sql::TokenKind::Word &&
          sql::isMySqlDialect(dialect) &&
          std::equal(significant.front().value.begin(), significant.front().value.end(),
                     delimiter.begin(), delimiter.end(),
                     [](unsigned char input, char expected) { return std::toupper(input) == expected; });
      if (clientRoutine || sql::isRoutineStart(profile,significant)) {
        const auto routine=sql::compileRoutine(dialect,std::string(statement->source.text()),options,catalog);
        requireMatch(expected,statement->source,routine.ok(),false,routine.diagnostics,outcome,block.firstLine);
        return;
      }
    }
    if (coverage && expected.outcome == Outcome::Valid && statement->ok())
      recordCstCoverage(caseRef, *statement, *coverage);
    requireMatch(expected, statement->source, statement->ok(), statement->syntaxValid,
                 statement->diagnostics, outcome, block.firstLine);
  }
}

struct Counts { std::size_t passed = 0, failed = 0; };

void runSuite(const fs::path &path, Counts &counts, bool quiet, CstCoverageStats *coverage) {
  const auto directory = path.parent_path();
  const auto dialect = sql::parseDialectProfile(directory.filename().string());
  if (!dialect) throw std::runtime_error("unknown dialect directory: " + directory.string());
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot open " + path.string());
  std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  std::size_t offset = source.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
  std::size_t line = 0;
  const auto nextLine = [&]() {
    const auto start = offset;
    const auto newline = source.find('\n', start);
    const auto end = newline == std::string::npos ? source.size() : newline;
    offset = newline == std::string::npos ? end : end + 1;
    ++line;
    auto text = std::string_view(source).substr(start, end - start);
    if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
    return text;
  };

  std::map<std::string, SqlBlock> catalogs;
  const auto label = (directory.filename() / path.filename()).generic_string();
  while (offset < source.size()) {
    const std::string header(nextLine());
    std::istringstream fields(header);
    std::string directive, name, outcome, end;
    if (!(fields >> directive) || directive.front() == '#') continue;
    const auto headerLine = line;
    std::optional<Expectation> expected;
    std::string catalog, version;
    SqlBlock block;
    bool readingBody = false;
    try {
      if (!(fields >> name) || (directive != "case" && directive != "catalog"))
        throw std::runtime_error("expected 'case <name> <outcome> <<SQL' or 'catalog <name> <<SQL'");
      if (directive == "case") {
        if (!(fields >> outcome)) throw std::runtime_error("missing expected outcome");
        expected = readExpectation(outcome, fields);
        while (fields >> end) {
          std::string *option = nullptr;
          if (end.compare(0, 8, "catalog=") == 0) option = &catalog;
          else if (end.compare(0, 8, "version=") == 0) option = &version;
          else break;
          if (!option->empty() || end.size() == 8)
            throw std::runtime_error("duplicate or empty fixture option: " + end);
          *option = end.substr(8);
          end.clear();
        }
      } else {
        fields >> end;
      }
      std::string extra;
      if (end.size() < 3 || end.compare(0, 2, "<<") != 0 || (fields >> extra))
        throw std::runtime_error("expected a final block delimiter like <<SQL");
      end.erase(0, 2);
      readingBody = true;
      const auto begin = offset;
      block.firstLine = line + 1;
      bool closed = false;
      while (offset < source.size()) {
        const auto endOffset = offset;
        if (nextLine() != end) continue;
        block.text = source.substr(begin, endOffset - begin);
        closed = true;
        break;
      }
      if (!closed) throw std::runtime_error("missing closing delimiter " + end);
    } catch (const std::exception &error) {
      ++counts.failed;
      std::cerr << "FAIL " << label << ':' << headerLine << ": " << error.what() << '\n';
      if (!readingBody && (directive == "case" || directive == "catalog")) {
        std::istringstream recovery(header);
        std::string word, last;
        while (recovery >> word) last = word;
        if (last.size() > 2 && last.compare(0, 2, "<<") == 0) {
          last.erase(0, 2);
          while (offset < source.size())
            if (nextLine() == last) break;
          continue;
        }
      }
      return;
    }

    try {
      if (!expected) {
        if (!catalogs.emplace(name, std::move(block)).second)
          throw std::runtime_error("duplicate catalog name: " + name);
        continue;
      }
      const auto fixture = catalogs.find(catalog);
      if (!catalog.empty() && fixture == catalogs.end()) throw std::runtime_error("unknown catalog: " + catalog);
      const std::string caseRef = label + ':' + std::to_string(headerLine) + " [" + name + "]";
      checkFixture(*dialect, std::move(block), *expected, outcome,
                   fixture != catalogs.end() ? &fixture->second : nullptr, version,
                   caseRef, coverage);
      ++counts.passed;
      if (!quiet)
        std::cout << "PASS " << label << ':' << headerLine << " [" << name << "]\n";
    } catch (const std::exception &error) {
      ++counts.failed;
      std::cerr << "FAIL " << label << ':' << headerLine << " [" << name << "]: " << error.what() << '\n';
    }
  }
}
} // namespace

int main(int argc, char **argv) {
  if (argc < 2) {
    std::cerr << "Usage: quesail-sql-syntax-tests <fixture-directory-or-sqltest-file> "
                 "[--quiet] [--cst-coverage-report] [--cst-coverage-gate <baseline.json>]\n";
    return 2;
  }
  bool quiet = false;
  bool coverageReport = false;
  std::optional<fs::path> gatePath;
  for (int i = 2; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--quiet") {
      quiet = true;
    } else if (arg == "--cst-coverage-report") {
      coverageReport = true;
    } else if (arg == "--cst-coverage-gate" && i + 1 < argc) {
      gatePath = fs::path(argv[++i]);
    } else {
      std::cerr << "Unknown or incomplete option: " << arg << '\n';
      return 2;
    }
  }
  try {
    const fs::path input = argv[1];
    Counts counts;
    CstCoverageStats coverage;
    CstCoverageStats *coveragePtr = (coverageReport || gatePath.has_value()) ? &coverage : nullptr;
    if (fs::is_regular_file(input)) {
      runSuite(input, counts, quiet, coveragePtr);
    } else {
      std::vector<fs::path> suites;
      for (const auto &dialect : fs::directory_iterator(input)) {
        if (!dialect.is_directory()) continue;
        for (const auto &entry : fs::directory_iterator(dialect.path()))
          if (entry.is_regular_file() && entry.path().extension() == ".sqltest")
            suites.push_back(entry.path());
      }
      std::sort(suites.begin(), suites.end());
      for (const auto &suite : suites) runSuite(suite, counts, quiet, coveragePtr);
    }
    const auto total = counts.passed + counts.failed;
    if (!total) throw std::runtime_error("no SQL fixtures found in .sqltest files");
    std::cout << counts.passed << '/' << total << " SQL fixtures passed\n";
    if (coveragePtr) printCoverageReport(coverage, coverageReport);
    if (counts.failed) return 1;
    if (gatePath) {
      const auto baseline = loadCoverageBaseline(*gatePath);
      bool ok = true;
      if (coverage.validStatements < baseline.validStatementsMin) {
        std::cerr << "CST coverage gate FAIL: valid_statements " << coverage.validStatements
                  << " < min " << baseline.validStatementsMin << '\n';
        ok = false;
      }
      if (coverage.losslessMismatches > baseline.maxLosslessMismatches) {
        std::cerr << "CST coverage gate FAIL: lossless_mismatches " << coverage.losslessMismatches
                  << " > max " << baseline.maxLosslessMismatches << '\n';
        ok = false;
      }
      if (coverage.statementsWithoutNode > baseline.maxStatementsWithoutNode) {
        std::cerr << "CST coverage gate FAIL: statements_without_node " << coverage.statementsWithoutNode
                  << " > max " << baseline.maxStatementsWithoutNode << '\n';
        ok = false;
      }
      if (coverage.rootBareTokens > baseline.maxRootBareTokens) {
        std::cerr << "CST coverage gate FAIL: root_bare_tokens " << coverage.rootBareTokens
                  << " > max " << baseline.maxRootBareTokens << '\n';
        ok = false;
      }
      if (coverage.fineGrainedPct() + 1e-9 < baseline.minFineGrainedCoveragePct) {
        std::cerr << std::fixed << std::setprecision(2)
                  << "CST coverage gate FAIL: fine_grained_coverage_pct " << coverage.fineGrainedPct()
                  << "% < min " << baseline.minFineGrainedCoveragePct << "%\n";
        ok = false;
      }
      if (!ok) return 1;
      std::cout << "CST coverage gate PASS\n";
    }
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 2;
  }
}
