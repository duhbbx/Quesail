#include "quesail/sql/c_api.h"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/optimizer/counterexample_generator.hpp"
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/sql_pattern_dsl.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/materialized_view.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include <algorithm>
#include <charconv>
#include <fstream>
#include <iostream>

using namespace quesail::sql::compiler;
namespace {
enum class VersionOption { None, MariaDb, MySql, TiDb, OceanBase, Oracle, Postgres, Sqlite, SqlServer, Compatibility,
                           SqlServerAnsiNulls, SqlServerQuotedIdentifier, Db2LargeAggregation, Db2DecimalMode,
                           DuckDbIntegerDivision, OpenGauss, OpenGaussMode, NativeProduct };
VersionOption versionOption(std::string_view option) {
  if (option == "mariadb-version") return VersionOption::MariaDb;
  if (option == "mysql-version") return VersionOption::MySql;
  if (option == "tidb-version") return VersionOption::TiDb;
  if (option == "oceanbase-version") return VersionOption::OceanBase;
  if (option == "opengauss-version") return VersionOption::OpenGauss;
  if (option == "opengauss-mode") return VersionOption::OpenGaussMode;
  if (option == "product-version") return VersionOption::NativeProduct;
  if (option == "oracle-version") return VersionOption::Oracle;
  if (option == "postgres-major") return VersionOption::Postgres;
  if (option == "sqlite-version") return VersionOption::Sqlite;
  if (option == "sqlserver-major") return VersionOption::SqlServer;
  if (option == "sqlserver-compatibility") return VersionOption::Compatibility;
  if (option == "sqlserver-ansi-nulls") return VersionOption::SqlServerAnsiNulls;
  if (option == "sqlserver-quoted-identifier") return VersionOption::SqlServerQuotedIdentifier;
  if (option == "db2-large-aggregation") return VersionOption::Db2LargeAggregation;
  if (option == "db2-decimal-mode") return VersionOption::Db2DecimalMode;
  if (option == "duckdb-integer-division") return VersionOption::DuckDbIntegerDivision;
  return VersionOption::None;
}
Dialect versionDialect(VersionOption option) {
  switch (option) {
  case VersionOption::MariaDb: return Dialect::MariaDB;
  case VersionOption::MySql: return Dialect::MySQL;
  case VersionOption::TiDb: return Dialect::TiDB;
  case VersionOption::OceanBase: return Dialect::OceanBase;
  case VersionOption::Oracle: return Dialect::Oracle;
  case VersionOption::Postgres:
  case VersionOption::OpenGauss:
  case VersionOption::OpenGaussMode:
  case VersionOption::DuckDbIntegerDivision: return Dialect::PostgreSQL;
  case VersionOption::Sqlite: return Dialect::SQLite;
  case VersionOption::SqlServer:
  case VersionOption::SqlServerAnsiNulls:
  case VersionOption::SqlServerQuotedIdentifier:
  case VersionOption::Compatibility: return Dialect::SQLServer;
  case VersionOption::Db2LargeAggregation:
  case VersionOption::Db2DecimalMode: return Dialect::Db2;
  case VersionOption::NativeProduct:
  case VersionOption::None: throw std::logic_error("version option does not select a dialect");
  }
  throw std::logic_error("invalid version option");
}
bool readVersion(VersionOption option, std::string_view value, LanguageOptions &language) {
  if (option == VersionOption::NativeProduct) {
    language.nativeProductVersion = parseEngineVersion(value);
    return language.nativeProductVersion.has_value();
  }
  if (option == VersionOption::OpenGaussMode) {
    language.openGaussMode = parseOpenGaussMode(value);
    return language.openGaussMode.has_value();
  }
  if (option == VersionOption::OpenGauss) {
    language.openGaussVersion = parseEngineVersion(value);
    return language.openGaussVersion.has_value();
  }
  if (option == VersionOption::DuckDbIntegerDivision) {
    if (value != "on" && value != "off") return false;
    language.duckDbIntegerDivision = value == "on";
    return true;
  }
  if (option == VersionOption::SqlServerAnsiNulls || option == VersionOption::SqlServerQuotedIdentifier) {
    if (value != "on" && value != "off") return false;
    if (option == VersionOption::SqlServerAnsiNulls) language.sqlServerAnsiNulls = value == "on";
    else language.sqlServerQuotedIdentifier = value == "on";
    return true;
  }
  if (option == VersionOption::Db2LargeAggregation) {
    if (value != "yes" && value != "no") return false;
    language.db2Aggregates.largeAggregation = value == "yes";
    return true;
  }
  if (option == VersionOption::Db2DecimalMode) {
    if (value == "default") language.db2Aggregates.decimalMode = Db2DecimalMode::Default;
    else if (value == "dec15") language.db2Aggregates.decimalMode = Db2DecimalMode::Dec15;
    else if (value == "dec31") language.db2Aggregates.decimalMode = Db2DecimalMode::Dec31;
    else return false;
    return true;
  }
  if (option == VersionOption::TiDb || option == VersionOption::OceanBase) {
    const auto version = parseEngineVersion(value);
    if (!version || (option == VersionOption::TiDb && version->revision)) return false;
    if (option == VersionOption::TiDb) language.tiDbVersion = version;
    else language.oceanBaseVersion = version;
    return true;
  }
  if (option == VersionOption::Postgres || option == VersionOption::SqlServer ||
      option == VersionOption::Compatibility) {
    if (value.empty()) return false;
    const auto end = value.data() + value.size();
    int version = 0;
    const auto parsed = std::from_chars(value.data(), end, version);
    if (parsed.ec != std::errc{} || parsed.ptr != end || version <= 0) return false;
    if (option == VersionOption::Postgres) language.postgresMajor = version;
    else if (option == VersionOption::SqlServer) language.sqlServerMajor = version;
    else language.sqlServerCompatibilityLevel = version;
    return true;
  }
  const auto version = parseMySqlVersion(value);
  if (!version) return false;
  switch (option) {
  case VersionOption::MariaDb:
    if (version->patch) return false;
    language.mariaDbVersion = std::pair{version->major, version->minor};
    return true;
  case VersionOption::MySql:
    language.mySqlVersion = version;
    return true;
  case VersionOption::Oracle:
    language.oracleMajor = version->major;
    language.oracleReleaseUpdate = version->minor;
    return true;
  case VersionOption::Sqlite:
    if (version->major > 999 || version->minor > 999 || version->patch.value_or(0) > 999) return false;
    language.sqliteVersionNumber = version->major * 1000000 + version->minor * 1000 + version->patch.value_or(0);
    return true;
  default:
    return false;
  }
}
int rewriteUsingDeclarations(const std::string &path, std::string query,
                             const LanguageOptions &options, bool allowPartial) {
  using namespace quesail::sql::optimizer;
  std::ifstream input(path, std::ios::binary);
  if (!input) {
    std::cerr << "Cannot open materialization declarations\n";
    return 2;
  }
  std::string bytes;
  char chunk[8192];
  while (input.read(chunk, sizeof(chunk)) || input.gcount()) {
    bytes.append(chunk, static_cast<std::size_t>(input.gcount()));
    if (bytes.size() > options.limits.sourceBytes) {
      std::cerr << "Materialization declarations exceed the source byte limit\n";
      return 1;
    }
  }
  if (input.bad()) {
    std::cerr << "Failed to read materialization declarations\n";
    return 2;
  }
  const NameResolutionContext names{"offline", "public", Dialect::PostgreSQL};
  auto syntax = compile(names.dialect, bytes, options, nullptr, names);
  const auto report = [](const auto &entries) {
    for (const auto &error : entries) std::cerr << error.message << '\n';
    return 1;
  };
  if (!syntax->syntaxValid)
    return report(syntax->diagnostics);

  ScriptContext catalog(names.dialect, nullptr, names);
  std::vector<std::unique_ptr<Compilation>> definitions;
  for (const auto rootId : syntax->model.roots) {
    if (!rootId || rootId > syntax->model.queries.size()) continue;
    const auto &statement = syntax->model.queries[rootId - 1];
    auto unit = compile(names.dialect, std::string(syntax->source.slice(statement.origin)), options, &catalog, names);
    if (!unit->ok())
      return report(unit->diagnostics);
    const auto &root = unit->model.front();
    if (root.kind != StatementKind::Create || !root.ddl ||
        (root.ddl->object != ObjectKind::Table && root.ddl->object != ObjectKind::MaterializedView) ||
        (root.ddl->object == ObjectKind::Table &&
         (root.source || root.ddl->definitions.empty() || root.ddl->temporary))) {
      std::cerr << "Declarations require explicit CREATE TABLE and CREATE MATERIALIZED VIEW definitions\n";
      return 1;
    }
    if (auto error = catalog.observe(unit->model, root.id))
      return report(std::vector<Diagnostic>{*error});
    if (root.ddl->object == ObjectKind::MaterializedView) {
      if (definitions.size()>=32) {
        std::cerr << "At most 32 materialized views can be registered per invocation\n";
        return 1;
      }
      definitions.push_back(std::move(unit));
    }
  }
  if (definitions.empty()) {
    std::cerr << "A materialized view definition is required\n";
    return 1;
  }
  std::vector<TableDefinition> storage;
  std::vector<RegisteredMaterialization> registered;
  storage.reserve(definitions.size());
  for (const auto &definition:definitions) {
    auto view=catalog.findTable(names,definition->model.front().ddl->name);
    if (!view) {
      std::cerr << "A declared materialized view output schema is unavailable\n";
      return 1;
    }
    if (std::any_of(storage.begin(),storage.end(),[&](const auto &existing) {
          return existing.database==view->database && existing.schema==view->schema && existing.name==view->name;
        })) {
      std::cerr << "Materialized view declarations must have distinct storage identities\n";
      return 1;
    }
    storage.push_back(std::move(*view));
    registered.push_back({&definition->model,&storage.back(),MaterializationSnapshot::Equivalent});
  }
  auto parsedQuery = compile(names.dialect, std::move(query), options, &catalog, names);
  if (!parsedQuery->ok()) return report(parsedQuery->diagnostics);
  GenerationOptions generation;
  generation.shouldStop=options.shouldStop;
  const auto rewrites=rewriteMaterializedViews(parsedQuery->model,registered,std::move(generation),
      allowPartial ? MaterializationCoverage::AllowPartial : MaterializationCoverage::FullOnly);
  if (rewrites.candidates.empty()) return report(rewrites.diagnostics);
  std::cout << rewrites.candidates.front().sql << '\n';
  return 0;
}
} // namespace

int main(int argc, char **argv) {
  std::optional<Dialect> dialect;
  SqlExtension extension = SqlExtension::None;
  bool ast = false, format = false, dumpStyle = false, optimize = false, evaluate = false;
  bool lsp = false, lint = false, deepLint = false, inferStyle = false, checkMigration = false;
  std::string lintFormat = "text", lintConfigPath, patternDslPath, checkEquivPath, cApiOp;
  std::vector<std::string> lspSchemaPaths;
  std::string stylePath, preset = "Readable";
  std::optional<std::size_t> formatCursor;
  std::optional<unsigned> formatBlankLines, formatRoutineEmptyLines;
  std::optional<DialectProfile> emitDialect, convertDialect;
  std::string materializationPath;
  bool verifiedMaterialization = false, allowPartialMaterialization = false;
  bool ddlReview = false, emitPlan = false;
  bool calciteExtensions = false;
  bool mysqlIgnoreSpace = false;
  NameResolutionContext names;
  LanguageOptions options, targetLanguage;
  std::optional<Dialect> targetVersionDialect;
  quesail::sql::optimizer::LocalRow bindings;
  quesail::sql::optimizer::LocalExchangeSpec exchange;
  bool exchangeCountSpecified=false;
  std::string path;
  auto usage = [] {
    std::cerr << "Usage: quesail-sql --dialect "
                 "mysql|postgresql|oracle|sqlite|sqlserver|mariadb|oceanbase|tidb|"
                 "duckdb|clickhouse|cockroachdb|doris|starrocks|yugabytedb|opengauss|h2|db2|firebird|dameng|trino|"
                 "dolt|greatsql|polardb-mysql|selectdb|timescaledb|turso|cloudflare-d1|rqlite|"
                 "sparksql|hive|databricks-sql|googlesql|bigquery|spanner|spanner-postgresql|redshift|snowflake|"
                 "impala|dremio|databend|kylin|sap-hana|phoenix|informix|vertica|teradata|exasol|questdb|influxdb3|cnosdb|tdengine|iotdb-tree|iotdb-table|cloudberry|greenplum|risingwave|materialize|ignite2|ignite3|access|iris|intersystems-cache|hsqldb|derby|kwdb|yashandb|tdsql|opentenbase|polardbx|gbase8a|gbase8s|gbase8c|xugudb|goldendb|manticoresearch|inceptor|argodb|doltgres|ivorysql|sundb|oscar|vastbase|highgo|highgo-mysql|flink|cassandra|scylladb|singlestore|hologres|monetdb|ydb|druid|firebolt|firebolt-core "
                 "[--ast|--model|--emit source-dialect|--convert "
                 "target-dialect|--optimize|--emit-plan|--evaluate [--bind number|true|false|null]...|--format] [--style file] "
                 "[--preset Readable|Compact|Expanded|River|Navicat|DataGrip|PgFormatter|OneLine] [--cursor byte] [--blank-lines 0-3] [--routine-empty-lines 0-3] [--list-format-presets] [--dump-format-config] [--calcite-extensions] [--mysql-ignore-space] "
                 "[--mariadb-version major.minor] [--mysql-version major.minor[.patch]] [--postgres-major major] [--oracle-version major.update] [--sqlserver-major major] [--sqlserver-compatibility level] [--sqlite-version major.minor[.patch]]\n"
                 "                 [--tidb-version major[.minor[.patch]]] [--oceanbase-version major[.minor[.patch[.revision]]]] "
                 "[--sqlserver-ansi-nulls on|off] [--sqlserver-quoted-identifier on|off] "
                 "[--db2-large-aggregation yes|no] [--db2-decimal-mode default|dec15|dec31] "
                 "[--oracle-group-by-position] [--duckdb-integer-division on|off] "
                 "[--opengauss-version major[.minor[.patch]]] [--opengauss-mode A|B|C|PG] "
                 "[--product-version major[.minor[.patch]]] [file|-]\n"
                 "       Conversion accepts independent --target-<version option>, for example --target-postgres-major 18.\n"
                 "       quesail-sql --dialect postgresql --evaluate --exchange-key column "
                 "[--exchange-key column]... [--exchange-partitions 4] [file|-]\n"
                 "       quesail-sql --dialect postgresql --rewrite-materialized-view declarations.sql "
                 "--verified-materialized-snapshot [--allow-partial-materialization] [query.sql|-]\n"
                 "       quesail-sql --lsp [--dialect postgresql] [--lint-config file] [--schema file]\n"
                 "       quesail-sql lint --dialect postgresql [--lint-format text|json|sarif] [--lint-config file] [file|-]\n"
                 "       quesail-sql --c-api parse_cst|lint|format|complete|convert|optimize|explain_feedback [request.json|-]\n";
  };
  for (int i = 1; i < argc; ++i) {
    std::string arg = argv[i];
    if (i == 1 && arg == "lint") {
      lint = true;
      continue;
    }
    const auto isTargetVersion = arg.rfind("--target-", 0) == 0;
    const auto setting = arg.rfind("--", 0) == 0 ?
        versionOption(std::string_view(arg).substr(isTargetVersion ? 9 : 2)) : VersionOption::None;
    if (setting != VersionOption::None) {
      auto &language = isTargetVersion ? targetLanguage : options;
      if (i + 1 == argc || !readVersion(setting, argv[++i], language)) {
        std::cerr << arg << " requires a valid option value\n";
        return 2;
      }
      if (isTargetVersion && setting != VersionOption::NativeProduct) {
        const auto expected = versionDialect(setting);
        if (targetVersionDialect && *targetVersionDialect != expected) {
          std::cerr << "Target version options must describe a single dialect\n";
          return 2;
        }
        targetVersionDialect = expected;
      }
      continue;
    }
    if (arg == "--help") {
      usage();
      return 0;
    }
    if (arg == "--dialect" && i + 1 < argc) {
      const auto profile = parseDialectProfile(argv[++i]);
      if (!profile) {
        usage();
        return 2;
      }
      dialect = profile->dialect;
      extension = profile->extension;
    } else if (arg == "--emit" && i + 1 < argc) {
      emitDialect = parseDialectProfile(argv[++i]);
      if (!emitDialect) {
        usage();
        return 2;
      }
    } else if (arg == "--convert" && i + 1 < argc) {
      convertDialect = parseDialectProfile(argv[++i]);
      if (!convertDialect) {
        usage();
        return 2;
      }
    } else if (arg == "--allow-ddl-transaction-change")
      ddlReview = true;
    else if (arg == "--calcite-extensions")
      calciteExtensions = true;
    else if (arg == "--mysql-ignore-space")
      mysqlIgnoreSpace = true;
    else if (arg == "--oracle-group-by-position")
      names.oracleGroupByPositionEnabled = true;
    else if (arg == "--optimize")
      optimize = true;
    else if (arg == "--evaluate")
      evaluate = true;
    else if (arg == "--emit-plan")
      emitPlan = true;
    else if ((arg=="--exchange-key" || arg=="--exchange-partitions") && i+1<argc) {
      const std::string_view input=argv[++i];
      std::size_t number=0;
      const auto parsed=std::from_chars(input.data(),input.data()+input.size(),number);
      if (parsed.ec!=std::errc{} || parsed.ptr!=input.data()+input.size() || !number) {
        std::cerr << "Exchange keys and partition count need positive integers\n";
        return 2;
      }
      if (arg=="--exchange-key")
        exchange.keys.push_back(number-1);
      else {
        exchange.partitions=number;
        exchangeCountSpecified=true;
      }
    }
    else if (arg == "--bind" && i + 1 < argc) {
      auto value=quesail::sql::optimizer::parseLocalBinding(argv[++i]);
      if (!value || bindings.size()>=1024) {
        std::cerr << "--bind needs an integer, exact decimal, true, false or null with at most 1024 arguments\n";
        return 2;
      }
      bindings.push_back(std::move(*value));
    } else if (arg == "--rewrite-materialized-view" && i + 1 < argc)
      materializationPath = argv[++i];
    else if (arg == "--verified-materialized-snapshot")
      verifiedMaterialization = true;
    else if (arg == "--allow-partial-materialization")
      allowPartialMaterialization = true;
    else if (arg == "--format")
      format = true;
    else if (arg == "--dump-format-config")
      dumpStyle = true;
    else if (arg == "--list-format-presets") {
      for (const auto &p : formatPresets())
        std::cout << p.id << '\t' << p.displayName << '\t' << p.description << '\n';
      return 0;
    }
    else if (arg == "--style" && i + 1 < argc)
      stylePath = argv[++i];
    else if (arg == "--preset" && i + 1 < argc)
      preset = argv[++i];
    else if (arg == "--cursor" && i + 1 < argc) {
      std::size_t v = 0;
      std::string_view sv = argv[++i];
      auto r = std::from_chars(sv.data(), sv.data() + sv.size(), v);
      if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size()) { std::cerr << "--cursor requires a non-negative integer\n"; return 2; }
      formatCursor = v;
    } else if (arg == "--blank-lines" && i + 1 < argc) {
      unsigned v = 0;
      std::string_view sv = argv[++i];
      auto r = std::from_chars(sv.data(), sv.data() + sv.size(), v);
      if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size() || v > 3) { std::cerr << "--blank-lines must be 0..3\n"; return 2; }
      formatBlankLines = v;
    } else if (arg == "--routine-empty-lines" && i + 1 < argc) {
      unsigned v = 0;
      std::string_view sv = argv[++i];
      auto r = std::from_chars(sv.data(), sv.data() + sv.size(), v);
      if (r.ec != std::errc{} || r.ptr != sv.data() + sv.size() || v > 3) { std::cerr << "--routine-empty-lines must be 0..3\n"; return 2; }
      formatRoutineEmptyLines = v;
    }
    else if (arg == "--ast")
      ast = true;
    else if (arg == "--model")
      ast = false;
    else if (arg == "--lsp")
      lsp = true;
    else if (arg == "--lint")
      lint = true;
    else if (arg == "--deep-lint")
      deepLint = true;
    else if (arg == "--infer-style")
      inferStyle = true;
    else if (arg == "--check-migration")
      checkMigration = true;
    else if (arg == "--pattern-dsl" && i + 1 < argc)
      patternDslPath = argv[++i];
    else if (arg == "--check-equiv" && i + 1 < argc)
      checkEquivPath = argv[++i];
    else if (arg == "--lint-format" && i + 1 < argc)
      lintFormat = argv[++i];
    else if (arg == "--lint-config" && i + 1 < argc)
      lintConfigPath = argv[++i];
    else if (arg == "--c-api" && i + 1 < argc)
      cApiOp = argv[++i];
    else if (arg == "--schema" && i + 1 < argc)
      lspSchemaPaths.push_back(argv[++i]);
    else if (path.empty() && (arg == "-" || arg.empty() || arg[0] != '-'))
      path = arg;
    else {
      usage();
      return 2;
    }
  }
  if (!cApiOp.empty()) {
    std::ifstream cfgFile;
    std::istream *in = &std::cin;
    if (!path.empty() && path != "-") {
      cfgFile.open(path, std::ios::binary);
      if (!cfgFile) {
        std::cerr << "Cannot open request JSON file\n";
        return 2;
      }
      in = &cfgFile;
    }
    std::string req((std::istreambuf_iterator<char>(*in)), std::istreambuf_iterator<char>());
    char *resp = quesail_sql_invoke(cApiOp.c_str(), req.c_str());
    if (!resp) {
      std::cerr << "quesail_sql_invoke returned null\n";
      return 1;
    }
    const std::string outStr(resp);
    quesail_sql_free(resp);
    std::cout << outStr << '\n';
    return outStr.find("\"ok\":true") != std::string::npos ? 0 : 1;
  }
  if (lsp && !dialect)
    dialect = Dialect::PostgreSQL;
  if (!dialect) {
    usage();
    return 2;
  }
  if (lintFormat != "text" && lintFormat != "json" && lintFormat != "sarif") {
    std::cerr << "--lint-format must be text, json, or sarif\n";
    return 2;
  }
  if (names.oracleGroupByPositionEnabled &&
      featureStatus(*dialect, options, SqlFeature::OracleGroupingPositions) != FeatureStatus::Available) {
    std::cerr << "--oracle-group-by-position requires Oracle 26ai\n";
    return 2;
  }
  if (targetVersionDialect &&
      (!convertDialect || *targetVersionDialect !=
           (convertDialect->extension == SqlExtension::OceanBaseOracle ? Dialect::OceanBase : convertDialect->dialect))) {
    std::cerr << "Target version options require --convert with the matching dialect\n";
    return 2;
  }
  const auto acceptsProductVersion = [](DialectProfile profile) {
    return profile.extension != SqlExtension::None || profile.dialect == Dialect::H2 ||
        profile.dialect == Dialect::Trino || profile.dialect == Dialect::Firebird ||
        profile.dialect == Dialect::Pinot || profile.dialect == Dialect::Cubrid ||
        profile.dialect == Dialect::SqlAnywhere || profile.dialect == Dialect::KsqlDb || profile.dialect == Dialect::VoltDb;
  };
  if ((options.nativeProductVersion && !acceptsProductVersion({*dialect, extension})) ||
      (targetLanguage.nativeProductVersion && (!convertDialect || !acceptsProductVersion(*convertDialect)))) {
    std::cerr << "Product version options require a native product version profile\n";
    return 2;
  }
  if ((extension == SqlExtension::PolarDbPostgres || extension == SqlExtension::AlloyDb) && options.nativeProductVersion && !options.postgresMajor)
    options.postgresMajor = options.nativeProductVersion->major;
  if (convertDialect && (convertDialect->extension == SqlExtension::PolarDbPostgres ||
                         convertDialect->extension == SqlExtension::AlloyDb) &&
      targetLanguage.nativeProductVersion && !targetLanguage.postgresMajor)
    targetLanguage.postgresMajor = targetLanguage.nativeProductVersion->major;
  if ((options.duckDbIntegerDivision && extension != SqlExtension::DuckDb) ||
      (targetLanguage.duckDbIntegerDivision &&
       (!convertDialect || convertDialect->extension != SqlExtension::DuckDb))) {
    std::cerr << "The integer division option requires the DuckDB profile\n";
    return 2;
  }
  if (((options.openGaussVersion || options.openGaussMode) && extension != SqlExtension::OpenGauss) ||
      ((targetLanguage.openGaussVersion || targetLanguage.openGaussMode) &&
       (!convertDialect || convertDialect->extension != SqlExtension::OpenGauss))) {
    std::cerr << "The openGauss version and mode options require the openGauss profile\n";
    return 2;
  }
  if ((!materializationPath.empty() && (!verifiedMaterialization || *dialect != Dialect::PostgreSQL ||
       ast || format || dumpStyle || optimize || evaluate || emitPlan || emitDialect || convertDialect)) ||
      (materializationPath.empty() && (verifiedMaterialization || allowPartialMaterialization))) {
    std::cerr << "Materialized view rewrite needs an independent PostgreSQL invocation and verified snapshot\n";
    return 2;
  }
  if (evaluate && (ast || format || emitDialect || convertDialect || optimize || dumpStyle)) {
    std::cerr << "--evaluate requires a separate invocation\n";
    return 2;
  }
  if (emitPlan && (*dialect!=Dialect::PostgreSQL || ast || format || dumpStyle ||
                   optimize || evaluate || emitDialect || convertDialect)) {
    std::cerr << "--emit-plan requires a separate PostgreSQL invocation\n";
    return 2;
  }
  if (!bindings.empty() && (!evaluate || *dialect!=Dialect::PostgreSQL)) {
    std::cerr << "--bind requires --evaluate with the PostgreSQL dialect\n";
    return 2;
  }
  if ((!exchange.keys.empty() || exchangeCountSpecified) &&
      (!evaluate || exchange.keys.empty() || !bindings.empty() || *dialect!=Dialect::PostgreSQL)) {
    std::cerr << "Hash exchange needs one or more output positions and PostgreSQL --evaluate without --bind\n";
    return 2;
  }
  FormatStyle style;
  try {
    style = formatPreset(preset);
    if (!stylePath.empty()) {
      std::ifstream config(stylePath, std::ios::binary);
      if (!config)
        throw std::runtime_error("Cannot open format style");
      std::string bytes;
      char buffer[4096];
      while (config.read(buffer, sizeof(buffer)) || config.gcount()) {
        bytes.append(buffer, static_cast<std::size_t>(config.gcount()));
        if (bytes.size() > 65536)
          throw std::runtime_error("Format style exceeds 64 KiB");
      }
      style = parseFormatStyle(bytes, style);
    } else if (format && !path.empty() && path != "-") {
      LayeredFormatConfig layered;
      layered.base = style;
      layered.discoverProjectFile = true;
      style = resolveFormatStyle(*dialect, layered, path);
    }
    if (dumpStyle) {
      std::cout << dumpFormatStyle(style);
      return 0;
    }
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 2;
  }
  std::ifstream file;
  std::istream *input = &std::cin;
  if (!path.empty() && path != "-") {
    file.open(path, std::ios::binary);
    if (!file) {
      std::cerr << "Cannot open input file\n";
      return 2;
    }
    input = &file;
  }
  options.extension = extension;
  options.calciteExtensions=calciteExtensions;
  options.mysqlIgnoreSpace=mysqlIgnoreSpace;

  quesail::sql::optimizer::LintOptions lintOptions;
  if (!lintConfigPath.empty()) {
    std::ifstream cfg(lintConfigPath, std::ios::binary);
    if (!cfg) {
      std::cerr << "Cannot open lint config file\n";
      return 2;
    }
    std::string cfgBytes((std::istreambuf_iterator<char>(cfg)),
                         std::istreambuf_iterator<char>());
    std::string errMsg;
    auto parsed = quesail::sql::optimizer::LintOptions::parseConfig(
        cfgBytes, &errMsg);
    if (!parsed) {
      std::cerr << "Invalid lint config: " << errMsg << '\n';
      return 2;
    }
    lintOptions = std::move(*parsed);
  }
  if (lsp) {
    quesail::sql::lsp::LspServerOptions lspOpts;
    lspOpts.defaultDialect = *dialect;
    lspOpts.language = options;
    lspOpts.names = names;
    lspOpts.formatStyle = style;
    lspOpts.lintOptions = lintOptions;
    quesail::sql::lsp::SqlLspServer server(std::move(lspOpts));
    for (const auto &schemaPath : lspSchemaPaths) {
      std::ifstream sf(schemaPath, std::ios::binary);
      if (!sf) {
        std::cerr << "Cannot open schema file: " << schemaPath << '\n';
        return 2;
      }
      std::string schemaSql((std::istreambuf_iterator<char>(sf)),
                            std::istreambuf_iterator<char>());
      server.loadSchemaSql(schemaPath, schemaSql, *dialect);
    }
    return server.runStdioLoop(std::cin, std::cout);
  }
  std::string source;
  char chunk[8192];
  while (input->read(chunk, sizeof(chunk)) || input->gcount()) {
    source.append(chunk, static_cast<std::size_t>(input->gcount()));
    if (source.size() > options.limits.sourceBytes) {
      std::cerr << "Source byte limit exceeded\n";
      return 1;
    }
  }
  if (input->bad()) {
    std::cerr << "Failed to read input\n";
    return 2;
  }
  if (!materializationPath.empty())
    return rewriteUsingDeclarations(materializationPath, std::move(source), options, allowPartialMaterialization);
  if (checkMigration) {
    const auto rep = quesail::sql::optimizer::proveMigrationSafety({*dialect, extension}, source);
    auto jsonEscape = [](std::string_view s) {
      std::string out;
      out.reserve(s.size() + 8);
      for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out.push_back(static_cast<char>(c)); break;
        }
      }
      return out;
    };
    std::cout << "{\"ok\":true,\"zeroDowntimeSafe\":" << (rep.zeroDowntimeSafe ? "true" : "false")
              << ",\"reversible\":" << (rep.reversible ? "true" : "false")
              << ",\"roundTripEquivalent\":" << (rep.roundTripEquivalent ? "true" : "false")
              << ",\"statementsAnalyzed\":" << rep.statementsAnalyzed
              << ",\"hazards\":[";
    for (std::size_t i = 0; i < rep.hazards.size(); ++i) {
      const auto &h = rep.hazards[i];
      const char *sev = (h.severity == quesail::sql::optimizer::MigrationHazardSeverity::Blocking)
                            ? "blocking"
                            : (h.severity == quesail::sql::optimizer::MigrationHazardSeverity::Warning)
                                  ? "warning"
                                  : "info";
      if (i > 0) std::cout << ',';
      std::cout << "{\"code\":\"" << jsonEscape(h.code)
                << "\",\"severity\":\"" << sev
                << "\",\"statementIndex\":" << h.statementIndex
                << ",\"objectName\":\"" << jsonEscape(h.objectName)
                << "\",\"message\":\"" << jsonEscape(h.message)
                << "\",\"remediationHint\":\"" << jsonEscape(h.remediationHint) << "\"}";
    }
    std::cout << "],\"downMigrationStatements\":[";
    for (std::size_t i = 0; i < rep.downMigrationStatements.size(); ++i) {
      if (i > 0) std::cout << ',';
      std::cout << '"' << jsonEscape(rep.downMigrationStatements[i]) << '"';
    }
    std::cout << "]}\n";
    return rep.zeroDowntimeSafe ? 0 : 1;
  }
  if (inferStyle) {
    const std::vector<std::string_view> samples{source};
    const auto rep = inferFormatStyleFromCorpus({*dialect, extension}, samples);
    std::cout << "{\"ok\":true,\"confidence\":" << rep.confidence
              << ",\"styleJson\":" << (rep.jsonConfig.empty() ? "{}" : rep.jsonConfig) << "}\n";
    return 0;
  }
  if (!checkEquivPath.empty()) {
    std::ifstream rhsFile(checkEquivPath, std::ios::binary);
    if (!rhsFile) {
      std::cerr << "Cannot open --check-equiv RHS file: " << checkEquivPath << '\n';
      return 2;
    }
    const std::string rhsSql((std::istreambuf_iterator<char>(rhsFile)), std::istreambuf_iterator<char>());
    MemoryCatalog emptyCat;
    const auto rep = quesail::sql::optimizer::checkEquivalenceWithCounterexample(
        {*dialect, extension}, source, rhsSql, emptyCat, names);
    using S = quesail::sql::optimizer::USemiringStatus;
    const char *statusStr = rep.verdict.status == S::ProvenEquivalent ? "proven_equivalent"
                          : rep.verdict.status == S::ProvenNotEquivalent ? "proven_not_equivalent"
                          : "unknown";
    std::cout << "{\"status\":\"" << statusStr << "\",\"witnessFound\":"
              << (rep.counterexample.found ? "true" : "false") << "}\n";
    return rep.verdict.status == S::ProvenEquivalent ? 0
         : rep.verdict.status == S::ProvenNotEquivalent ? 1
         : 2;
  }
  if (deepLint) {
    const DialectProfile profile{*dialect, extension};
    auto allDiags = quesail::sql::optimizer::runDeepSemanticLint(profile, source, nullptr, names);
    if (!patternDslPath.empty()) {
      std::ifstream pf(patternDslPath, std::ios::binary);
      if (!pf) {
        std::cerr << "Cannot open --pattern-dsl file: " << patternDslPath << '\n';
        return 2;
      }
      const std::string dslText((std::istreambuf_iterator<char>(pf)), std::istreambuf_iterator<char>());
      std::string perr;
      const auto rules = quesail::sql::optimizer::parseSqlPatternRulePack(dslText, &perr);
      const auto pDiags = quesail::sql::optimizer::lintWithPatternRules(profile, source, rules);
      allDiags.insert(allDiags.end(), pDiags.begin(), pDiags.end());
    }
    const std::string uri = path.empty() || path == "-" ? "<stdin>" : path;
    if (lintFormat == "sarif") {
      std::cout << quesail::sql::lsp::formatLintDiagnosticsAsSarif(uri, source, allDiags) << '\n';
    } else if (lintFormat == "json") {
      std::cout << quesail::sql::lsp::formatLintDiagnosticsAsJson(uri, source, allDiags) << '\n';
    } else {
      SourceBuffer buf(source, uri);
      for (const auto &d : allDiags) {
        const auto pos = buf.position(d.range.begin);
        std::cerr << uri << ':' << pos.line << ':' << pos.byteColumn << ": [" << d.ruleId << "] " << d.message << '\n';
      }
    }
    const bool hasFailure = std::any_of(allDiags.begin(), allDiags.end(), [](const Diagnostic &d) {
      return d.severity == DiagnosticSeverity::Error || d.severity == DiagnosticSeverity::Warning;
    });
    return hasFailure ? 1 : 0;
  }
  if (convertDialect) {
    if (format || emitDialect || optimize) {
      std::cerr << "conversion cannot be combined with formatting/emission\n";
      return 2;
    }
    ConversionOptions conversion;
    conversion.language = options;
    conversion.names = names;
    const bool explicitTarget = targetVersionDialect.has_value() || targetLanguage.nativeProductVersion.has_value();
    if (explicitTarget || convertDialect->extension != SqlExtension::None) {
      conversion.targetLanguage = explicitTarget ? targetLanguage : options;
      if (!explicitTarget && options.extension != convertDialect->extension)
        conversion.targetLanguage->nativeProductVersion.reset();
      conversion.targetLanguage->extension = convertDialect->extension;
    }
    conversion.allowDdlTransactionChange = ddlReview;
    if (!ast) conversion.maxModelBytes = 0;
    auto result = convertSql(*dialect, convertDialect->dialect, source, conversion);
    if (result.ok() && ast && result.modelReportTruncated) {
      std::cerr << "Converted SQL model report exceeds its size limit\n";
      return 1;
    }
    if (result.ok())
      std::cout << (ast ? result.modelJson : result.sql) << '\n';
    SourceBuffer original(source, path.empty() ? "<stdin>" : path);
    for (const auto &d : result.diagnostics) {
      auto pos = original.position(d.range.begin);
      std::cerr << pos.line << ':' << pos.byteColumn << ": " << d.message
                << '\n';
    }
    return result.ok() ? 0 : 1;
  }
  if (format) {
    if (emitDialect || ast || optimize) {
      std::cerr << "--format cannot be combined with --ast or --emit\n";
      return 2;
    }
    FormatOptions formatting;
    formatting.language = options;
    formatting.bestEffortOnSyntaxError = true;
    if (formatBlankLines) style.blankLinesBetweenStatements = *formatBlankLines;
    if (formatRoutineEmptyLines) style.routineMaxEmptyLines = *formatRoutineEmptyLines;
    if (formatCursor) {
      const std::size_t off = std::min(*formatCursor, source.size());
      const auto edRes = quesail::sql::cst::formatStatementRangePreservingTrivia(
          *dialect, source, SourceRange{off, off}, style, formatting);
      if (!edRes.ok) {
        std::cerr << edRes.error << '\n';
        return 1;
      }
      std::cout << edRes.newText;
      return 0;
    }
    auto formatted = quesail::sql::cst::formatSqlPreferred(*dialect, source, style, formatting);
    if (!formatted.ok()) {
      for (const auto &error : formatted.diagnostics)
        std::cerr << error.message << '\n';
      return 1;
    }
    std::cout << formatted.sql;
    return 0;
  }
  auto result = compile(*dialect, std::move(source), options, nullptr, names,
                        path.empty() ? "<stdin>" : path);
  const auto reportDiagnostics = [&](const auto &diagnostics) {
    for (const auto &diagnostic : diagnostics) {
      auto pos = result->source.position(diagnostic.range.begin);
      std::cerr << result->source.name() << ':' << pos.line << ':'
                << pos.byteColumn << ": " << diagnostic.message << '\n';
    }
  };
  if (lint) {
    std::vector<Diagnostic> allDiags = result->diagnostics;
    if (lintOptions.enabled) {
      auto lintDiags = quesail::sql::optimizer::lintSql(
          *dialect, result->source.text(), *result, nullptr, names, lintOptions);
      allDiags.insert(allDiags.end(),
                      std::make_move_iterator(lintDiags.begin()),
                      std::make_move_iterator(lintDiags.end()));
    }
    const std::string uri = path.empty() || path == "-" ? "<stdin>" : path;
    if (lintFormat == "sarif") {
      std::cout << quesail::sql::lsp::formatLintDiagnosticsAsSarif(
                       uri, result->source.text(), allDiags)
                << '\n';
    } else if (lintFormat == "json") {
      std::cout << quesail::sql::lsp::formatLintDiagnosticsAsJson(
                       uri, result->source.text(), allDiags)
                << '\n';
    } else {
      reportDiagnostics(allDiags);
    }
    const bool hasFailure = std::any_of(allDiags.begin(), allDiags.end(),
                                        [](const Diagnostic &d) {
      return d.severity == DiagnosticSeverity::Error ||
             d.severity == DiagnosticSeverity::Warning;
    });
    return hasFailure ? 1 : 0;
  }
  if (evaluate) {
    if (!result->ok()) {
      reportDiagnostics(result->diagnostics);
      return 1;
    }
    using namespace quesail::sql::optimizer;
    Interpretation rows;
    if (!exchange.keys.empty()) rows=interpretPartitioned(result->model,exchange);
    else if (bindings.empty()) rows=interpret(result->model);
    else {
      const auto prepared=prepareLocalQuery(result->model);
      if (!prepared.ok()) {
        reportDiagnostics(prepared.diagnostics);
        return 1;
      }
      rows=executeLocalQuery(*prepared.query,bindings);
    }
    if (rows.ok()) std::cout << quesail::sql::optimizer::dumpInterpretation(rows) << '\n';
    else reportDiagnostics(rows.diagnostics);
    return rows.ok() ? 0 : 1;
  }
  if (emitPlan) {
    if (!result->ok()) {
      reportDiagnostics(result->diagnostics);
      return 1;
    }
    using namespace quesail::sql::optimizer;
    const auto plan=quesail::sql::optimizer::optimize(result->model);
    if (!plan.ok()) {
      reportDiagnostics(plan.diagnostics);
      return 1;
    }
    const auto generated=generatePlanSql(plan);
    if (!generated.ok()) {
      reportDiagnostics(generated.diagnostics);
      return 1;
    }
    std::cout << generated.sql << '\n';
    return 0;
  }
  if (optimize && result->ok()) {
    if (emitDialect || ast) {
      std::cerr << "--optimize cannot be combined with --ast/--emit\n";
      return 2;
    }
    auto plan = quesail::sql::optimizer::optimize(result->model);
    std::cout << quesail::sql::optimizer::dumpOptimization(plan) << '\n';
    return plan.ok() ? 0 : 1;
  }
  if (emitDialect && result->ok()) {
    auto generated = generateSql(result->model, *emitDialect);
    if (generated.ok())
      std::cout << generated.sql << '\n';
    else {
      for (const auto &d : generated.diagnostics)
        std::cerr << d.message << '\n';
      return 1;
    }
  } else if (!emitDialect)
    std::cout << (ast ? dumpAST(*result) : dumpModel(*result)) << '\n';
  reportDiagnostics(result->diagnostics);
  return result->ok() ? 0 : 1;
}
