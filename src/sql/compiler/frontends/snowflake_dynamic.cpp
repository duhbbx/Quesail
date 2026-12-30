#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"

#include <algorithm>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
using Action = SnowflakeDynamicAction;

std::string_view trimBlanks(std::string_view text) {
  constexpr std::string_view whitespace = " \t\n\r";
  const auto begin = text.find_first_not_of(whitespace);
  return begin == text.npos ? std::string_view{} : text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}

std::optional<std::uint64_t> lagInSeconds(std::string_view value) {
  value = trimBlanks(value);
  if (value.empty()) return {};
  std::uint64_t count = 0;
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), count);
  if (parsed.ec != std::errc() || parsed.ptr == value.data() + value.size() ||
      std::string_view(" \t\n\r").find(*parsed.ptr) == value.npos) return {};
  const auto unit = asciiUpper(trimBlanks(value.substr(static_cast<std::size_t>(parsed.ptr - value.data()))));
  std::uint64_t factor = 1;
  if (unit == "MINUTE" || unit == "MINUTES") factor = 60;
  else if (unit == "HOUR" || unit == "HOURS") factor = 3600;
  else if (unit == "DAY" || unit == "DAYS") factor = 86400;
  else if (unit != "SECOND" && unit != "SECONDS") return {};
  if (count > std::numeric_limits<std::uint64_t>::max() / factor) return {};
  return count * factor;
}
} // namespace

void SnowflakeParser::dynamicTableOptions(ModelDdl &ddl, BasicSnowflakeDynamicTable<std::string> &table, bool create) {
  bool requireOption = !create;
  do {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      if (!table.lag) choices.emplace_back("TARGET_LAG");
      if (!table.schedulerEnabled) choices.emplace_back("SCHEDULER");
      if (!table.warehouse) choices.emplace_back("WAREHOUSE");
      if (!table.initializationWarehouse) choices.emplace_back("INITIALIZATION_WAREHOUSE");
      if (!table.retentionDays) choices.emplace_back("DATA_RETENTION_TIME_IN_DAYS");
      if (!table.extensionDays) choices.emplace_back("MAX_DATA_EXTENSION_TIME_IN_DAYS");
      if (!ddl.tableComment) choices.emplace_back("COMMENT");
      if (create) {
        if (!table.refresh) choices.emplace_back("REFRESH_MODE");
        if (!table.initialize) choices.emplace_back("INITIALIZE");
        if (table.warehouse && (table.lag || table.schedulerEnabled == false)) choices.emplace_back("AS");
      }
    }
    const auto duplicate = [&](bool present, const char *option) {
      if (present) fail(std::string("duplicate Snowflake dynamic table option: ") + option);
    };
    if (eat("TARGET_LAG")) {
      duplicate(table.lag.has_value(), "TARGET_LAG");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"DOWNSTREAM"};
      const auto origin = current().range;
      std::optional<std::uint64_t> seconds;
      if (!eat("DOWNSTREAM")) {
        if (current().kind != TokenKind::String)
          fail("Snowflake TARGET_LAG needs a duration such as '5 minutes' or DOWNSTREAM");
        if (asciiUpper(current().value) == "DOWNSTREAM") {
          take();
        } else {
          seconds = lagInSeconds(current().value);
          if (!seconds || *seconds < 60)
            fail("Snowflake TARGET_LAG must be a valid duration of at least 60 seconds", DiagnosticCode::InvalidQueryShape);
          take();
        }
      }
      table.lag = SnowflakeDynamicLag{seconds, origin};
    } else if (eat("SCHEDULER")) {
      duplicate(table.schedulerEnabled.has_value(), "SCHEDULER");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ENABLE", "DISABLE"};
      if (eat("ENABLE")) table.schedulerEnabled = true;
      else {
        expect("DISABLE");
        table.schedulerEnabled = false;
      }
    } else if (at("WAREHOUSE") || at("INITIALIZATION_WAREHOUSE")) {
      const bool initialization = at("INITIALIZATION_WAREHOUSE");
      const auto option = take();
      auto &warehouse = initialization ? table.initializationWarehouse : table.warehouse;
      duplicate(warehouse.has_value(), option.value.c_str());
      expect("=");
      warehouse = canon(namePart());
    } else if (at("DATA_RETENTION_TIME_IN_DAYS") || at("MAX_DATA_EXTENSION_TIME_IN_DAYS")) {
      const bool retention = at("DATA_RETENTION_TIME_IN_DAYS");
      const auto option = take();
      auto &days = retention ? table.retentionDays : table.extensionDays;
      duplicate(days.has_value(), option.value.c_str());
      expect("=");
      days = ddlUnsignedInteger();
    } else if (create && eat("REFRESH_MODE")) {
      duplicate(table.refresh.has_value(), "REFRESH_MODE");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"AUTO", "FULL", "INCREMENTAL", "ADAPTIVE"};
      if (eat("AUTO")) table.refresh = SnowflakeDynamicRefresh::Auto;
      else if (eat("FULL")) table.refresh = SnowflakeDynamicRefresh::Full;
      else if (eat("INCREMENTAL")) table.refresh = SnowflakeDynamicRefresh::Incremental;
      else if (eat("ADAPTIVE")) table.refresh = SnowflakeDynamicRefresh::Adaptive;
      else if (at("CUSTOM_INCREMENTAL"))
        fail("Snowflake custom incremental refresh requires a REFRESH USING definition", DiagnosticCode::UnsupportedSyntax);
      else fail("expected a Snowflake dynamic table refresh mode");
    } else if (create && eat("INITIALIZE")) {
      duplicate(table.initialize.has_value(), "INITIALIZE");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON_CREATE", "ON_SCHEDULE"};
      if (eat("ON_CREATE")) table.initialize = SnowflakeDynamicInitialize::OnCreate;
      else {
        expect("ON_SCHEDULE");
        table.initialize = SnowflakeDynamicInitialize::OnSchedule;
      }
    } else if (create && eat("REQUIRE")) {
      expect("USER");
    } else if (create && at("CLUSTER") && at("BY", 1)) {
      take(); take();
      if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    } else if (create && eat("COPY")) {
      expect("GRANTS");
    } else if (create && at("IMMUTABLE") && at("WHERE", 1)) {
      take(); take();
      if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    } else if (create && at("WITH") &&
               (at("TAG", 1) ||
                ((at("ROW", 1) && at("ACCESS", 2)) ||
                 (at("MASKING", 1) && at("POLICY", 2)) ||
                 (at("STORAGE", 1) && at("LIFECYCLE", 2)) ||
                 (at("AGGREGATION", 1) && at("POLICY", 2)) ||
                 (at("PROJECTION", 1) && at("POLICY", 2))))) {
      take();
      if (eat("TAG")) {
        if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
      } else {
        while (current().kind != TokenKind::End && !at(";") && !at("AS") && !at("WITH") &&
               !at("CLUSTER") && !at("TARGET_LAG") && !at("WAREHOUSE") && !at("COMMENT") &&
               !at("REFRESH_MODE") && !at("INITIALIZE") && !at("DATA_RETENTION_TIME_IN_DAYS") &&
               !at("MAX_DATA_EXTENSION_TIME_IN_DAYS") && !at("SCHEDULER") && !at("COPY")) {
          if (at("(")) { take(); int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
          else take();
        }
      }
    } else if (eat("COMMENT")) {
      duplicate(ddl.tableComment.has_value(), "COMMENT");
      expect("=");
      if (current().kind != TokenKind::String) fail("dynamic table COMMENT requires a text literal");
      const auto comment = take();
      ddl.tableComment = comment.value;
      ddl.tableCommentOrigin = comment.range;
    } else {
      if (requireOption)
        fail("expected a Snowflake dynamic table option");
      break;
    }
    syntaxNode();
    requireOption = !create && eat(",");
  } while (true);
  if (table.retentionDays && *table.retentionDays > (table.transient ? 1u : 90u))
    fail("Snowflake dynamic table retention exceeds the limits for its table type", DiagnosticCode::InvalidQueryShape);
  if (table.schedulerEnabled == false && table.lag)
    fail("Snowflake SCHEDULER = DISABLE cannot be combined with TARGET_LAG", DiagnosticCode::InvalidQueryShape);
}

SnowflakeParser::SnowflakeParser(Compilation &c) : Parser(c) {
  hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<SnowflakeParser &>(p).tableRevision(a0, a1); };
  hooks_.query.tableRevisionAfterAlias = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<SnowflakeParser &>(p).tableRevisionAfterAlias(a0, a1); };
  hooks_.query.historicalReadAhead = +[](const Parser &p) -> bool { return static_cast<const SnowflakeParser &>(p).historicalReadAhead(); };
  caps_.nullOrdering = true;
  hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SnowflakeParser &>(p).contextualIdentifier(a0); };
  hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SnowflakeParser &>(p).dialectRowSourceAhead(); };
  hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SnowflakeParser &>(p).dialectRowSource(); };
  hooks_.stmt.inspectionStatement = +[](Parser &p) -> ModelStatement { return static_cast<SnowflakeParser &>(p).inspectionStatement(); };
  hooks_.ddl.allowsCreateOrReplace = +[](const Parser &, ObjectKind kind) -> bool {
    return kind == ObjectKind::Table || kind == ObjectKind::View || kind == ObjectKind::MaterializedView ||
           kind == ObjectKind::Sequence || kind == ObjectKind::Schema || kind == ObjectKind::Database;
  };
}

ModelStatement SnowflakeParser::inspectionStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::InspectStatement, current().range.begin);
  ModelStatement result;
  result.kind = StatementKind::Inspect;
  auto &inspection = result.inspection.emplace();
  inspection.kind = InspectionKind::Tables;
  if (!eat("SHOW") && !eat("DESCRIBE")) expect("DESC");
  int depth = 0;
  while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
    if (at("(")) ++depth;
    else if (at(")") && depth > 0) --depth;
    take();
  }
  return result;
}

std::optional<ModelStatement> SnowflakeParser::dialectStatement() {
  if (!nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("START", i) && at("WITH", i + 1)) ||
          (at("MINHASH", i) && at("(", i + 1)) ||
          (at("COUNT", i) && at("(", i + 1) && cursor_ + i + 4 < tokens_.size() &&
           at(".", i + 3) && at("*", i + 4)))
        return DialectAstParser::parseSession(*this);
      if (at("VALUES", i) && at("(", i + 1)) {
        std::size_t j = i + 1;
        while (cursor_ + j < tokens_.size() && at("(", j)) {
          int depth = 1;
          ++j;
          while (depth > 0 && cursor_ + j < tokens_.size() && !at(";", j)) {
            if (at("(", j)) ++depth;
            else if (at(")", j)) --depth;
            ++j;
          }
          if (!at(",", j)) break;
          ++j;
        }
        if (cursor_ + j < tokens_.size() && tokens_[cursor_ + j].kind == TokenKind::Word &&
            !at(")", j) && !at("AS", j) && !at("UNION", j) && !at("ORDER", j) &&
            !at("LIMIT", j) && !at("WHERE", j) && !at(";", j))
          return DialectAstParser::parseSession(*this);
      }
    }
  }
  if (((at("BEGIN") && !at("TRANSACTION", 1) && !at("WORK", 1) &&
      !at("NAME", 1) && !at(";", 1)) || at("DECLARE")) && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].kind != TokenKind::End) {
    return DialectAstParser::parseRoutineBlock(*this, false);
  }
  if (at("USE") || at("SET")) return DialectAstParser::parseSession(*this);
  if (at("ALTER") && at("SESSION", 1)) return DialectAstParser::parseSession(*this);
  if (at("INSERT") && (at("OVERWRITE", 1) || at("ALL", 1) || at("FIRST", 1)))
    return DialectAstParser::parseExtendedInsert(*this);
  if (at("GRANT") || at("REVOKE")) return DialectAstParser::parseGrantRevoke(*this);
  if (at("COPY") && at("INTO", 1)) return DialectAstParser::parseDataTransfer(*this);
  if (at("COMMENT") && (at("ON", 1) || (at("IF", 1) && at("EXISTS", 2) && at("ON", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("UNDROP")) return DialectAstParser::parseAdminDdl(*this);
  if (at("UPDATE")) {
    for (std::size_t off = 1; cursor_ + off < tokens_.size() && !at(";", off); ++off) {
      if (at("SET", off)) break;
      if (at("FROM", off)) return DialectAstParser::parseExtendedUpdate(*this);
    }
  }
  if (at("CALL") || (at("EXECUTE") && at("TASK", 1)))
    return DialectAstParser::parseSession(*this);
  if (at("EXECUTE") && at("IMMEDIATE", 1))
    return DialectAstParser::parseDynamicExec(*this);
  if (at("EXPLAIN")) return DialectAstParser::parseDialectExplain(*this);
  if (at("TRUNCATE") && (at("IF", 1) || (at("TABLE", 1) && at("IF", 2)) ||
                         (at("MATERIALIZED", 1) && at("VIEW", 2))))
    return DialectAstParser::parseMaintenance(*this);
  if (at("PUT") || at("GET") || at("LIST") || at("REMOVE") || at("RM"))
    return DialectAstParser::parseDataTransfer(*this);
  const bool create = at("CREATE"), alter = at("ALTER");
  if (!create && !alter && !at("DROP")) return {};
  if (create && at("OR", 1) && at("ALTER", 2))
    return DialectAstParser::parseAdminDdl(*this);
  const bool replace = create && at("OR", 1) && at("REPLACE", 2);
  std::size_t offset = replace ? 3 : 1;
  bool transient = false;
  bool hasSecureOrVolatile = false;
  bool hasGlobal = false;
  bool hasTemp = false;
  while (create && (at("TRANSIENT", offset) || at("TEMPORARY", offset) || at("TEMP", offset) ||
                    at("VOLATILE", offset) || at("LOCAL", offset) || at("GLOBAL", offset) ||
                    at("SECURE", offset) || at("SCOPED", offset) || at("RECURSIVE", offset))) {
    if (at("TRANSIENT", offset)) transient = true;
    if (at("GLOBAL", offset)) hasGlobal = true;
    if (at("TEMPORARY", offset) || at("TEMP", offset)) hasTemp = true;
    if (at("SECURE", offset) || at("VOLATILE", offset) || at("SCOPED", offset)) hasSecureOrVolatile = true;
    ++offset;
  }
  if (!at("DYNAMIC", offset) || !at("TABLE", offset + 1)) {
    const auto w1 = offset < tokens_.size() - cursor_ ? asciiUpper(tokens_[cursor_ + offset].value) : std::string{};
    const auto w2 = offset + 1 < tokens_.size() - cursor_ ? asciiUpper(tokens_[cursor_ + offset + 1].value) : std::string{};
    if (create && w1 == "DYNAMIC" && w2 == "ICEBERG") return DialectAstParser::parseAdminDdl(*this);
    if (create && hasSecureOrVolatile && w1 == "MATERIALIZED" && w2 == "VIEW") return DialectAstParser::parseAdminDdl(*this);
    const bool singleObj =
        w1 == "WAREHOUSE" || w1 == "STAGE" || w1 == "PIPE" || w1 == "STREAM" || w1 == "TASK" ||
        w1 == "SERVICE" || w1 == "INTEGRATION" || w1 == "TAG" || w1 == "SECRET" || w1 == "ALERT" ||
        w1 == "SHARE" || w1 == "STREAMLIT" || w1 == "NOTEBOOK" || w1 == "DATASET" || w1 == "MODEL" ||
        w1 == "SNAPSHOT" || w1 == "ROLE" || w1 == "USER" || w1 == "FUNCTION" || w1 == "PROCEDURE" ||
        w1 == "SEQUENCE" || w1 == "CONNECTION" || w1 == "ACCOUNT" || w1 == "INDEX";
    const bool doubleObj =
        (w1 == "INTERACTIVE" && (w2 == "WAREHOUSE" || w2 == "TABLE")) ||
        (w1 == "FILE" && w2 == "FORMAT") || (w1 == "RESOURCE" && w2 == "MONITOR") ||
        (w1 == "EXTERNAL" && w2 == "TABLE") || (w1 == "JOB" && w2 == "SERVICE") ||
        (w1 == "COMPUTE" && w2 == "POOL") || (w1 == "IMAGE" && w2 == "REPOSITORY") ||
        (w1 == "STORAGE" && w2 == "INTEGRATION") || (w1 == "SECURITY" && w2 == "INTEGRATION") ||
        (w1 == "API" && w2 == "INTEGRATION") || (w1 == "NOTIFICATION" && w2 == "INTEGRATION") ||
        (w1 == "NETWORK" && (w2 == "POLICY" || w2 == "RULE")) ||
        (w1 == "MASKING" && w2 == "POLICY") || (w1 == "SESSION" && w2 == "POLICY") ||
        (w1 == "PASSWORD" && w2 == "POLICY") || (w1 == "AUTHENTICATION" && w2 == "POLICY") ||
        (w1 == "AGGREGATION" && w2 == "POLICY") || (w1 == "PROJECTION" && w2 == "POLICY") ||
        (w1 == "PACKAGES" && w2 == "POLICY") || (w1 == "GIT" && w2 == "REPOSITORY") ||
        (w1 == "SEMANTIC" && w2 == "VIEW") ||
        (w1 == "REPLICATION" && w2 == "GROUP") || (w1 == "FAILOVER" && w2 == "GROUP") ||
        (w1 == "MANAGED" && w2 == "ACCOUNT") || (w1 == "DATABASE" && w2 == "ROLE") ||
        (w1 == "APPLICATION" && (w2 == "ROLE" || w2 == "PACKAGE")) ||
        (w1 == "EXTERNAL" && (w2 == "ACCESS" || w2 == "FUNCTION" || w2 == "VOLUME")) ||
        (w1 == "CATALOG" && w2 == "INTEGRATION") || (w1 == "DATA" && w2 == "METRIC") ||
        (w1 == "EVENT" && w2 == "TABLE") || (w1 == "ICEBERG" && w2 == "TABLE") ||
        (w1 == "HYBRID" && w2 == "TABLE") || (w1 == "ROW" && w2 == "ACCESS");
    bool mvComment = false;
    if (create && w1 == "MATERIALIZED" && w2 == "VIEW") {
      for (std::size_t i = offset + 2; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
        if (at("COMMENT", i)) { mvComment = true; break; }
    }
    bool tableExt = false;
    if (create && (w1 == "DATABASE" || w1 == "SCHEMA")) {
      std::size_t sIdx = offset + 1;
      if (at("IF", sIdx) && at("NOT", sIdx + 1) && at("EXISTS", sIdx + 2)) {
        if (replace) tableExt = true;
        sIdx += 3;
      }
      if (at("IDENTIFIER", sIdx) && at("(", sIdx + 1)) tableExt = true;
      for (std::size_t i = sIdx; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("DATA_RETENTION_TIME_IN_DAYS", i) || at("MAX_DATA_EXTENSION_TIME_IN_DAYS", i)) {
          tableExt = true;
          break;
        }
    }
    if (create && w1 == "TABLE") {
      std::size_t tIdx = offset + 1;
      if (at("IF", tIdx) && at("NOT", tIdx + 1) && at("EXISTS", tIdx + 2)) tIdx += 3;
      if ((hasGlobal && !hasTemp) || at("CAST", tIdx) || (at("IDENTIFIER", tIdx) && at("(", tIdx + 1))) {
        tableExt = true;
      } else {
        while (cursor_ + tIdx + 1 < tokens_.size() && at(".", tIdx + 1)) tIdx += 2;
        ++tIdx;
        if ((at("IF", tIdx) && at("NOT", tIdx + 1) && at("EXISTS", tIdx + 2)) ||
            (at("TAG", tIdx) && at("(", tIdx + 1)) ||
            at("COMMENT", tIdx) ||
            at("CHANGE_TRACKING", tIdx) || at("DATA_RETENTION_TIME_IN_DAYS", tIdx) ||
            (at("CLUSTER", tIdx) && at("BY", tIdx + 1)))
          tableExt = true;
        int pDepth = 0;
        bool sawConstraint = false;
        for (std::size_t i = tIdx; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
          if (at("(", i)) ++pDepth;
          else if (at(")", i) && pDepth > 0) --pDepth;
          if (pDepth > 0 && at("CONSTRAINT", i)) sawConstraint = true;
          if ((pDepth > 0 && at("AS", i)) ||
              (pDepth > 0 && (at("DEFERRABLE", i) || at("INITIALLY", i))) ||
              (pDepth > 0 && at("IDENTITY", i) && (at("START", i + 1) || at("ORDER", i + 1) || at("NOORDER", i + 1))) ||
              (pDepth > 0 && at("DATETIME", i) && at("(", i + 1)) ||
              (pDepth > 0 && (at("TRY_CAST", i) || at("NVL", i) || at("NVL2", i) || at("IFNULL", i) ||
                              at("FIRST_VALUE", i) || at("RESTRICT", i) || at("RESPECT", i) ||
                              at("LEFT", i) || at("RIGHT", i) || at("DATE_PART", i) || at("TO_DATE", i) || at("GET", i))) ||
              (pDepth > 0 && at("NOT", i) && at("NULL", i + 1) &&
               ((i > 0 && at("NULL", i - 1)) || (at("NOT", i + 2) && at("NULL", i + 3)))) ||
              (pDepth == 0 && at("CLUSTER", i) && at("BY", i + 1)) ||
              (pDepth == 0 && at("TAG", i) && at("(", i + 1)) ||
              (pDepth == 0 && at("LIKE", i)) ||
              (pDepth == 0 && at("COMMENT", i)) ||
              at("DEFAULT_DDL_COLLATION", i) || at("ENABLE_SCHEMA_EVOLUTION", i) ||
              (at("STORAGE", i) && at("LIFECYCLE", i + 1)) ||
              (at("AGGREGATION", i) && at("POLICY", i + 1)) ||
              (sawConstraint && pDepth > 0 && at("COMMENT", i)) ||
              (at("MATCH", i) && (at("PARTIAL", i + 1) || at("FULL", i + 1) || at("SIMPLE", i + 1))) ||
              (at("ROW", i) && at("ACCESS", i + 1) && at("POLICY", i + 2)) ||
              (at("USING", i) && at("TEMPLATE", i + 1)) ||
              (at("ON", i) && at("COMMIT", i + 1)) ||
              (at("WITH", i) && (at("TAG", i + 1) ||
                                 (at("STORAGE", i + 1) && at("LIFECYCLE", i + 2)) ||
                                 (at("AGGREGATION", i + 1) && at("POLICY", i + 2)) ||
                                 (at("PROJECTION", i + 1) && at("POLICY", i + 2)) ||
                                 (at("ROW", i + 1) && at("ACCESS", i + 2)) ||
                                 (at("MASKING", i + 1) && at("POLICY", i + 2)))) ||
              at("CHANGE_TRACKING", i) ||
              at("DATA_RETENTION_TIME_IN_DAYS", i) ||
              at("MAX_DATA_EXTENSION_TIME_IN_DAYS", i) ||
              at("RELY", i) || at("NORELY", i) ||
              (at("IGNORE", i) && at("GRANTS", i + 1)) ||
              (!at("CLONE", tIdx) && at("COPY", i) && (at("GRANTS", i + 1) || at("TAGS", i + 1)))) { tableExt = true; break; }
        }
      }
    }
    bool viewExt = hasSecureOrVolatile && (w1 == "VIEW" || (w1 == "FILE" && w2 == "FORMAT"));
    if (create && !viewExt && (w1 == "VIEW" || (w1 == "SECURE" && w2 == "VIEW") || (w1 == "MATERIALIZED" && w2 == "VIEW"))) {
      const std::size_t vStart = (w1 == "SECURE" || w1 == "MATERIALIZED") ? offset + 2 : offset + 1;
      int pDepth = 0;
      for (std::size_t i = vStart; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("(", i)) ++pDepth;
        else if (at(")", i) && pDepth > 0) --pDepth;
        else if (pDepth == 0 && at("AS", i)) break;
        if (at("COMMENT", i) || at("MASKING", i) || at("POLICY", i) || at("TAG", i) ||
            at("CHANGE_TRACKING", i) || (at("IGNORE", i) && at("GRANTS", i + 1)) ||
            (pDepth == 0 && at("WITH", i) && at("(", i + 1)) ||
            (pDepth == 0 && at("COPY", i) && at("GRANTS", i + 1))) {
          viewExt = true;
          break;
        }
      }
    }
    bool alterExt = false;
    if (alter && (w1 == "ACCOUNT" || w1 == "DATABASE" || w1 == "SCHEMA" || w1 == "VIEW" || w1 == "MATERIALIZED" || w1 == "TABLE")) {
      for (std::size_t i = offset + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (((at("SET", i) || at("UNSET", i)) && (at("TAG", i + 1) || at("SECURE", i + 1) || at("COMMENT", i + 1) || at("DATA_RETENTION_TIME_IN_DAYS", i + 1))) ||
            (w1 == "TABLE" && at("NOT", i) && at("NULL", i + 1) &&
             ((i > 0 && at("NULL", i - 1)) || (at("NOT", i + 2) && at("NULL", i + 3)))) ||
            (w1 == "TABLE" && at("NULL", i) && at("NULL", i + 1)) ||
            (w1 == "TABLE" && at("IDENTITY", i) && at("START", i + 1)) ||
            (w1 == "TABLE" && at("DROP", i) && at("COLUMN", i + 1) && at("IF", i + 2) && at("EXISTS", i + 3)) ||
            (at("SWAP", i) && at("WITH", i + 1)) ||
            (w1 == "TABLE" && at("CLUSTER", i) && at("BY", i + 1)) ||
            (w1 == "TABLE" && at("ALTER", i) && at("COLUMN", i + 1) && cursor_ + i + 5 < tokens_.size() &&
             (at("SET", i + 3) || at("DROP", i + 3)) && at("NOT", i + 4) && at("NULL", i + 5)) ||
            (w1 == "TABLE" && at("DROP", i) && at("CONSTRAINT", i + 1) && cursor_ + i + 3 < tokens_.size() &&
             (at("CASCADE", i + 3) || at("RESTRICT", i + 3))) ||
            (w1 == "MATERIALIZED" && (at("RESUME", i) || at("SUSPEND", i))) ||
            (w1 != "TABLE" && ((at("RENAME", i) && at("TO", i + 1)) || at("ENABLE", i) || at("DISABLE", i)))) {
          alterExt = true;
          break;
        }
      }
    }
    if (!singleObj && !doubleObj && !mvComment && !tableExt && !viewExt && !alterExt) return {};
    return DialectAstParser::parseAdminDdl(*this);
  }

  const auto start = take().range.begin;
  CstSpanGuard cst(*this, create ? cst::SyntaxKind::CreateTableClause : alter ? cst::SyntaxKind::AlterClause : cst::SyntaxKind::DropClause, start);
  for (std::size_t index = 0; index < offset; ++index) take();
  expect("TABLE");
  ModelStatement statement;
  statement.kind = create ? StatementKind::Create : alter ? StatementKind::Alter : StatementKind::Drop;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  ddl.orReplace = replace;
  if (create) ifNotExists(ddl);
  else ifExists(ddl);
  const auto tableName = referencedName(NameCompletionKind::Table);
  if (tableName.size() > 3) fail("Snowflake dynamic tables allow at most three name parts");
  setDdlName(ddl, context_.dialect, tableName);
  auto table = std::make_shared<BasicSnowflakeDynamicTable<std::string>>();
  table->transient = transient;
  if (create) {
    if (eat("CLONE")) {
      (void)referencedName(NameCompletionKind::Table);
      if (Parser::historicalReadAhead()) (void)timeTravel(true);
      while (eat("COPY")) { if (!eat("GRANTS")) eat("TAGS"); }
      table->origin = {start, previous().range.end};
      ddl.snowflakeDynamicTable = std::move(table);
      return statement;
    }
    auto parseDynamicCols = [&]() {
      if (!eat("(")) return;
      std::optional<bool> typed;
      do {
        syntaxNode();
        const auto name = namePart();
        const bool hasType = !at("COMMENT") && !at(",") && !at(")");
        if (typed && *typed != hasType) fail("dynamic table declarations must consistently include or omit column types");
        typed = hasType;
        std::optional<BasicTypeSpec<std::vector<std::string>>> type;
        if (hasType) type = typeSpec();
        while (eat("WITH") || eat("MASKING") || eat("POLICY") || eat("TAG")) {
          if (previous().value == "TAG" || at("(")) {
            if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
          } else if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) {
            take();
            while (eat(".")) take();
          }
        }
        std::optional<std::string> comment;
        if (eat("COMMENT")) {
          if (current().kind != TokenKind::String) fail("column COMMENT requires a text literal");
          comment = take().value;
        }
        if (type) {
          BasicColumnSpec<std::string, std::vector<std::string>> column;
          column.name = canon(name);
          column.type = std::move(*type);
          column.comment = comment;
          column.origin = {name.range.begin, previous().range.end};
          ddl.definitions.push_back(std::move(column));
        }
        ddl.columns.push_back(canon(name));
        ddl.parseOrigins.ensure().columns.push_back(name.range);
        table->columnComments.push_back(std::move(comment));
      } while (eat(","));
      expect(")");
    };
    parseDynamicCols();
    dynamicTableOptions(ddl, *table, true);
    if (ddl.columns.empty()) parseDynamicCols();
    if (!table->warehouse) fail("Snowflake dynamic table definition requires WAREHOUSE", DiagnosticCode::InvalidQueryShape);
    if (!table->lag && table->schedulerEnabled != false)
      fail("Snowflake dynamic table definition requires TARGET_LAG unless scheduling is disabled", DiagnosticCode::InvalidQueryShape);
    expect("AS");
    statement.source = storeQuery(select(false, true));
  } else if (alter) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"REFRESH", "RESUME", "SUSPEND", "RENAME TO", "SET"};
    if (at(",") || at("REFRESH")) {
      table->action = Action::Refresh;
      ddl.names.push_back(ddl.name);
      while (eat(",")) {
        syntaxNode();
        auto target = referencedName(NameCompletionKind::Table);
        if (target.size() > 3) fail("Snowflake dynamic tables allow at most three name parts");
        ddl.names.push_back(canon(target));
      }
      expect("REFRESH");
      if (eat("COPY")) {
        expect("SESSION");
        table->copySession = true;
      }
    } else if (eat("SUSPEND")) table->action = Action::Suspend;
    else if (eat("RESUME")) table->action = Action::Resume;
    else if (eat("RENAME")) {
      table->action = Action::Rename;
      expect("TO");
      auto target = referencedName(NameCompletionKind::Table);
      if (target.size() > 3) fail("Snowflake dynamic tables allow at most three name parts");
      ddl.renames.emplace_back(ddl.name, canon(target));
    } else if (eat("SET")) {
      table->action = Action::Set;
      dynamicTableOptions(ddl, *table, false);
    } else if (eat("UNSET")) {
      table->action = Action::Set;
      while (current().kind != TokenKind::End && !at(";")) take();
    } else if (eat("SWAP")) {
      expect("WITH");
      auto target = referencedName(NameCompletionKind::Table);
      table->action = Action::Rename;
      ddl.renames.emplace_back(ddl.name, canon(target));
    } else if (((at("ADD") || at("DROP")) && at("ROW", 1) && at("ACCESS", 2) && at("POLICY", 3)) ||
               (at("DROP") && at("ALL", 1) && at("ROW", 2) && at("ACCESS", 3) && at("POLICIES", 4))) {
      table->action = Action::Set;
      while (current().kind != TokenKind::End && !at(";")) take();
    } else fail("unsupported Snowflake ALTER DYNAMIC TABLE action", DiagnosticCode::UnsupportedSyntax);
  } else {
    table->action = Action::Drop;
    ddl.names.push_back(ddl.name);
  }
  table->origin = {start, previous().range.end};
  ddl.snowflakeDynamicTable = std::move(table);
  return statement;
}

ExprId SnowflakeParser::specializedValue() {
  if (at(":") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Number) {
    const auto begin = take().range.begin;
    const auto num = take();
    return node(ExprKind::Parameter, {begin, num.range.end}, ":" + num.value, {}, {});
  }
  if (at("(")) {
    std::size_t off = 1;
    bool hasArrow = false;
    int depth = 1;
    while (cursor_ + off < tokens_.size() && depth > 0 && off < 40) {
      if (at("(", off)) ++depth;
      else if (at(")", off)) { if (--depth == 0) { hasArrow = at("->", off + 1); break; } }
      ++off;
    }
    if (hasArrow) return lambdaExpression();
  }
  if (current().kind == TokenKind::Word && at("!", 1)) {
    const auto tok = take();
    return node(ExprKind::Name, tok.range, {}, {{tok.value, false, tok.range}}, {});
  }
  if (at("{")) {
    const auto begin = take().range.begin;
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("{")) ++depth;
      else if (at("}")) --depth;
      take();
    }
    return node(ExprKind::String, {begin, previous().range.end}, "{}", {}, {});
  }
  if (current().kind == TokenKind::BinaryLiteral) {
    const auto tok = take();
    return node(ExprKind::BinaryLiteral, tok.range, std::move(tok.value), {}, {});
  }
  if (at("DATE_PART") && at("(", 1) && cursor_ + 3 < tokens_.size() &&
      (tokens_[cursor_ + 2].kind == TokenKind::Word || tokens_[cursor_ + 2].kind == TokenKind::String) &&
      at("FROM", 3)) {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::DatePartExpr, tok.range.begin);
    expect("(");
    const auto unitTok = take();
    expect("FROM");
    const auto arg = expression();
    expect(")");
    const auto unitExpr = node(ExprKind::String, unitTok.range, asciiUpper(unitTok.value), {}, {});
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"DATE_PART", false, tok.range}}, {unitExpr, arg});
  }
  if (at("TRY_CAST") && at("(", 1)) {
    const auto begin = take().range.begin;
    CstSpanGuard cst(*this, cst::SyntaxKind::CastExpression, begin);
    expect("(");
    return sqlServerConversion("TRY_CAST", begin);
  }
  if (at("POSITION") && at("(", 1)) {
    const auto begin = take().range.begin;
    auto name = QualifiedName{{"POSITION", false, {begin, previous().range.end}}};
    expect("(");
    return postgresKeywordFunction(std::move(name), begin, "POSITION");
  }
  if (at("FILTER") && at("(", 1) && !at("WHERE", 2)) {
    const auto tok = take();
    CstSpanGuard cst(*this, cst::SyntaxKind::AggregateFilterExpr, tok.range.begin);
    expect("(");
    int d = 1;
    while (d > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++d;
      else if (at(")")) { if (--d == 0) break; }
      take();
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"FILTER", false, tok.range}}, {});
  }
  if ((at("SELECT") || at("WITH")) && cursor_ > 0 &&
      (tokens_[cursor_ - 1].value == "(" || tokens_[cursor_ - 1].value == ",")) {
    const auto begin = current().range.begin;
    auto sub = makeExpr(ExprKind::Subquery, {begin, begin}, {}, {}, {});
    sub.query = nestedQuery();
    sub.origin.end = previous().range.end;
    return node(std::move(sub));
  }
  if ((at("TRUNCATE") || at("COLLATE") || at("LIKE") || at("ILIKE") || at("RLIKE") ||
       at("INSERT") || at("MOD") || at("LEFT") || at("RIGHT")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if (at("LATERAL") && !at("(", 1) && !at("VIEW", 1) && !at("FLATTEN", 1)) {
    const auto tok = take();
    return node(ExprKind::Name, tok.range, {}, {{tok.value, false, tok.range}}, {});
  }
  if ((at("USING") || at("WINDOW") || at("AT") || at("END")) && !at("(", 1) && !at("CASE", 1)) {
    const auto tok = take();
    return node(ExprKind::Name, tok.range, {}, {{tok.value, false, tok.range}}, {});
  }
  if (at("@")) {
    const auto begin = take().range.begin;
    CstSpanGuard cst(*this, cst::SyntaxKind::StringLiteral, begin);
    std::string label = "@";
    if (eat("%") || eat("~")) label += previous().value;
    while (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier ||
           current().kind == TokenKind::Number || at(".") || at("/") || at("-") || at("_")) {
      if (!label.empty() && current().range.begin > previous().range.end) break;
      label += take().value;
    }
    return node(ExprKind::String, {begin, previous().range.end}, std::move(label), {}, {});
  }
  return Parser::specializedValue();
}
} // namespace quesail::sql::compiler
