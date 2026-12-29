#include "cst_formatter_internal.hpp"
#include "cst_formatter_postprocess.hpp"
#include "cst_formatter_tokens.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
namespace quesail::sql::compiler::cst_fmt_detail {
class Layout {
  Dialect dialect;
  DialectPrinterTraits pt;
  const std::string &source;
  const FormatStyle &style;
  FormatOptions options;
  unsigned nesting;
  std::vector<FToken> &tokens;
  std::vector<std::size_t> matching;
  std::vector<std::size_t> flatWidths, clauseEnds;
  std::size_t ddlListEnd = 0, ddlOptionEnd = 0;
  bool ddlVertical = false, ddlAssignmentSeen = false;
  Writer out;
  State state;
  std::vector<Paren> parens;
  std::vector<Block> blocks;
  std::vector<Declaration> declarations;
  std::map<std::size_t, unsigned> between;
  unsigned indent = 0, groups = 1;
  std::size_t visits = 0;
  bool routine = false, routineHeader = false, routinePackage = false,
       routineBodyOpened = false, viewBodyOpened = false, eventDoOpened = false,
       statementStart = true, branch = false, beginTail = false,
       endTail = false, firebirdCompoundHeader = false, trinoPrepareHeader = false,
       proceduralBody = false;
  unsigned routineBase = 0;
  bool supported;
  void tick() {
    if (++visits > options.maxVisits)
      throw Failure{
          DiagnosticCode::ResourceLimit, "SQL format work limit exceeded", {}};
    if ((visits & 255) == 0)
      stop(options);
  }
  bool top() const { return parens.size() == state.depth; }
  bool is(std::size_t i, std::string_view word) const {
    return i < tokens.size() && tokens[i].is(word);
  }
  bool sym(std::size_t i, std::string_view word) const {
    return i < tokens.size() && tokens[i].symbol(word);
  }
  bool startsStatement(std::size_t i) const {
    static const std::unordered_set<std::string> words = {
        "ALTER",     "ANALYZE",   "BEGIN",     "CALL",      "CHECKPOINT",
        "CLUSTER",   "COMMENT",   "COMMIT",    "COPY",      "CREATE",
        "DEALLOCATE", "DELETE",   "DISCARD",   "DO",        "DROP",
        "EXECUTE",   "EXPLAIN",   "GRANT",     "INSERT",    "LISTEN",
        "LOCK",      "MERGE",     "NOTIFY",    "PREPARE",   "REFRESH",
        "REINDEX",   "RELEASE",   "RESET",     "REVOKE",    "ROLLBACK",
        "SAVEPOINT", "SELECT",    "SET",       "SHOW",      "TRUNCATE",
        "UNLISTEN",  "UPDATE",    "VACUUM"};
    return i < tokens.size() && tokens[i].kind == TokenKind::Word &&
           !tokens[i].identifier && words.count(tokens[i].up) != 0;
  }
  std::size_t nextCodeToken(std::size_t i) const {
    while (i < tokens.size() && tokens[i].kind == TokenKind::Comment) ++i;
    return i;
  }
  // Keywords that introduce a parenthesized expression or query rather than a
  // routine call. A function name that happens to spell one of these words must
  // be quoted, so excluding them keeps calls adjacent to their parentheses.
  bool expressionParenthesisPrefix(std::size_t i) const {
    return i < tokens.size() && tokens[i].kind == TokenKind::Word &&
           !tokens[i].identifier &&
           cst::fmt_tokens::isExpressionParenPrefixUpper(tokens[i].up);
  }
  bool next(std::size_t i, std::string_view word) const {
    auto j = i + 1;
    while (j < tokens.size() && tokens[j].kind == TokenKind::Comment)
      ++j;
    return is(j, word) || sym(j, word);
  }
  std::size_t previousCodeToken(std::size_t i) const {
    while (i && tokens[i - 1].kind == TokenKind::Comment) --i;
    return i ? i - 1 : tokens.size();
  }
  bool fromClauseWord(std::size_t i) const {
    if (!is(i, "FROM") || tokens[i].clickHouseFillBound || tokens[i].windowPositionFrom) return false;
    const auto distinct = previousCodeToken(i);
    if (!is(distinct, "DISTINCT")) return true;
    auto before = previousCodeToken(distinct);
    if (is(before, "NOT")) before = previousCodeToken(before);
    return !is(before, "IS");
  }
  bool queryTailStart(std::size_t i) const {
    if (i < tokens.size() && (tokens[i].clickHouseInterpolation || tokens[i].clickHouseSettings)) return true;
    if (pt.formatsExasolPreferenceClause && (is(i, "PREFERRING") ||
        (is(i, "START") && next(i, "WITH")) || (is(i, "CONNECT") && next(i, "BY")))) return true;
    if (pt.formatsTeradataSampleClause && is(i, "SAMPLE")) return true;
    if (is(i, "QUALIFY") && hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::Qualify)) return true;
    if (!usesCoreSqlGrammar(options.language.extension)) return false;
    if (pt.isSqlServerEngine)
      return is(i, "FOR") && (next(i, "JSON") || next(i, "XML") || next(i, "BROWSE"));
    if (dialectPrinterTraits(dialect).isMySqlFamilyEngine)
      return (is(i, "FOR") && (next(i, "UPDATE") ||
              ((pt.isMySqlEngine || pt.isTiDbEngine) && next(i, "SHARE")))) ||
             (is(i, "LOCK") && next(i, "IN"));
    if (pt.isH2Engine) return is(i, "FOR") && next(i, "UPDATE");
    if (pt.isDb2Engine)
      return (is(i, "FOR") && (next(i, "READ") || next(i, "FETCH"))) ||
             (is(i, "OPTIMIZE") && next(i, "FOR")) ||
             (is(i, "WITH") && (next(i, "UR") || next(i, "CS") || next(i, "RS") || next(i, "RR")));
    if (pt.isOracleEngine)
      return (is(i, "FOR") && next(i, "UPDATE")) || (is(i, "START") && next(i, "WITH")) ||
             (is(i, "CONNECT") && next(i, "BY")) || (is(i, "ORDER") && next(i, "SIBLINGS"));
    return pt.isPostgresEngine && is(i, "FOR") &&
           (next(i, "UPDATE") || next(i, "SHARE") || next(i, "NO") ||
            next(i, "KEY") || next(i, "READ"));
  }
  bool conflictStart(std::size_t i) const {
    return is(i, "ON") && (next(i, "CONFLICT") ||
        ((mysql(dialect) || options.language.extension == SqlExtension::OpenGauss) && next(i, "DUPLICATE")));
  }
  bool loopJumpCondition(std::size_t i) const {
    auto previous = previousCodeToken(i);
    if (is(previous, "EXIT") || is(previous, "CONTINUE")) return true;
    if (previous >= tokens.size() ||
        (tokens[previous].kind != TokenKind::Word && tokens[previous].kind != TokenKind::Identifier)) return false;
    previous = previousCodeToken(previous);
    return is(previous, "EXIT") || is(previous, "CONTINUE");
  }
  unsigned blockIndent() const {
    if (blocks.empty())
      return declarations.empty() ? 0 : declarations.back().base + style.indentWidth;
    const auto &block = blocks.back();
    return block.base + style.indentWidth *
        (block.proceduralCase && style.indentCaseBranches ? 2 : 1);
  }
  unsigned currentBodyIndent() const {
    return !parens.empty() && parens.back().multiline
               ? parens.back().base + style.continuationIndentWidth
               : blockIndent();
  }
  // A selected PL/pgSQL body has no CREATE header to establish its block
  // context. Recognize the declaration or block prologue so BEGIN/END still
  // indent; a transaction BEGIN is excluded by its trailing command word.
  bool barePostgresProceduralBlock() const {
    if (!pt.isPostgresEngine || nesting || routine) return false;
    const auto codeToken = [&](std::size_t i) {
      while (i < tokens.size() && tokens[i].kind == TokenKind::Comment) ++i;
      return i;
    };
    auto first = codeToken(0);
    if (first == tokens.size()) return false;
    if (tokens[first].symbol("<") && first + 1 < tokens.size() &&
        tokens[first + 1].symbol("<")) {
      first += 2;
      while (first + 1 < tokens.size() &&
             !(tokens[first].symbol(">") && tokens[first + 1].symbol(">")))
        ++first;
      if (first + 1 >= tokens.size()) return false;
      first = codeToken(first + 2);
      if (first == tokens.size()) return false;
    }
    if (tokens[first].is("DECLARE")) {
      for (auto i = codeToken(first + 1); i < tokens.size();
           i = codeToken(i + 1)) {
        if (!tokens[i].is("BEGIN")) continue;
        const auto after = codeToken(i + 1);
        if (after == tokens.size() || (!tokens[after].symbol(";") &&
            !tokens[after].is("WORK") && !tokens[after].is("TRANSACTION") &&
            !tokens[after].is("TRAN")))
          return true;
      }
      return false;
    }
    if (!tokens[first].is("BEGIN")) return false;
    const auto after = codeToken(first + 1);
    return after == tokens.size() ||
           (!tokens[after].symbol(";") && !tokens[after].is("WORK") &&
            !tokens[after].is("TRANSACTION") && !tokens[after].is("TRAN"));
  }
  bool keywordAllowed(const FToken &token) const {
    return token.kind == TokenKind::Word && !token.identifier &&
           (supported || pt.isPostgresEngine ||
            pt.isOracleEngine);
  }
  std::string spelling(const FToken &token) const {
    static const std::unordered_set<std::string> keywords = {
        "OVER", "WINDOW", "QUALIFY", "FILTER", "WITHIN", "PARTITION", "RANGE", "GROUPS", "UNBOUNDED", "PRECEDING", "FOLLOWING", "EXCLUDE", "CURRENT", "NULLS", "OTHERS", "TIES", "NO",
        "SELECT",    "FROM",        "WHERE",     "GROUP",      "BY",
        "HAVING",    "ORDER",       "ASC",       "DESC",       "LIMIT",
        "OFFSET",    "FETCH",       "FIRST",     "NEXT",       "ROWS",
        "ROW",       "ARRAY",       "ONLY",       "WITH",      "RECURSIVE", "AS",
        "PARTITIONS", "SUBPARTITION", "SUBPARTITIONS", "LINEAR", "HASH", "ALGORITHM", "PIVOT", "UNPIVOT", "INCLUDE",
        "CONCURRENTLY", "TABLESPACE", "REFRESH",
        "UNION",     "ALL",         "DISTINCT",  "INTERSECT",  "EXCEPT",
        "JOIN",      "STRAIGHT_JOIN", "LEFT",    "RIGHT",      "FULL",       "INNER",
        "OUTER",     "CROSS",       "APPLY",     "NATURAL",    "ON",         "USING",
        "AND",       "OR",          "NOT",       "IN",         "EXISTS", "AT",
        "BETWEEN",   "SYMMETRIC",   "ASYMMETRIC", "LIKE",      "ILIKE", "SIMILAR", "IS", "NULL", "UNKNOWN",
        "TRUE",      "FALSE",       "CASE",      "WHEN",       "THEN",
        "ELSE",      "END",         "INSERT",    "UPSERT",    "INTO",       "VALUES",
        "DEFAULT",   "UPDATE",      "SET",       "DELETE",     "RETURNING",
        "OUTPUT",    "CONFLICT",    "DO",        "NOTHING",    "DUPLICATE",
        "KEY",       "IGNORE",      "CREATE",    "OR",         "REPLACE",
        "ALTER",     "DROP",        "TRUNCATE",  "RENAME",     "TO",
        "TABLE",     "VIEW",        "INDEX",     "SCHEMA",     "DATABASE", "DBCOMPATIBILITY",
        "SEQUENCE",  "TEMP",        "TEMPORARY", "UNIQUE",     "PRIMARY",
        "FOREIGN",   "REFERENCES",  "CHECK",     "CONSTRAINT", "GENERATED",
        "ALWAYS",    "IDENTITY",    "STORED",    "VIRTUAL",    "ADD",
        "COLUMN",    "MODIFY",      "CHANGE",    "IF",         "CASCADE",
        "RESTRICT",  "ENGINE",      "CHARSET",   "COLLATE",    "COMMENT",
        "LANGUAGE",  "FUNCTION",    "PROCEDURE", "PROC",       "PACKAGE",
        "BODY",      "TRIGGER",     "BEGIN",     "DECLARE",    "RETURN",
        "RETURNS",   "SONAME",      "AGGREGATE", "ELSIF",      "ELSEIF",    "LOOP",       "WHILE",
        "FOR",       "FOREACH", "SLICE", "REVERSE", "EACH", "DO", "REPEAT", "UNTIL", "EXIT", "CONTINUE", "LEAVE", "ITERATE",
        "LOCK", "UNLOCK", "READ", "WRITE", "CONCURRENT", "LOW_PRIORITY", "SHARE", "MODE",
        "HANDLER", "OPEN", "CLOSE", "PREV", "LAST",
        "NOWAIT", "NO_WAIT", "SKIP", "LOCKED", "WAIT",
        "EXCEPTION", "RAISE", "ASSERT", "DEBUG", "LOG", "INFO", "NOTICE", "WARNING",
        "SQLSTATE", "MESSAGE", "DETAIL", "HINT", "ERRCODE", "DATATYPE", "EXECUTE", "EXEC", "CALL",
        "SIGNAL", "RESIGNAL",
        "MERGE",     "MATCHED",     "TOP",       "PERCENT",    "TRY",
        "CATCH",     "TRANSACTION", "TRAN",      "COMMIT",     "ROLLBACK",
        "SAVEPOINT", "RELEASE",     "START",     "WORK",       "CHAIN",
        "PREPARE",   "EXECUTE",     "DEALLOCATE", "ROLE", "NONE", "PRAGMA",
        "VACUUM", "ANALYZE", "ANALYSE", "REINDEX", "FREEZE", "VERBOSE", "DISABLE_PAGE_SKIPPING",
        "SKIP_LOCKED", "INDEX_CLEANUP", "PROCESS_TOAST", "PARALLEL", "AUTO", "OFF",
        "COPY", "STDIN", "STDOUT", "FORMAT", "HEADER", "DELIMITER", "ENCODING",
        "QUOTE", "ESCAPE", "FORCE_QUOTE", "FORCE_NOT_NULL", "FORCE_NULL",
        "JSON_TABLE","COLUMNS",     "NESTED",    "PATH",       "ORDINALITY",
        "ISOLATION", "LEVEL",       "DEFERRED",  "IMMEDIATE",  "EXCLUSIVE",
        "CONSISTENT","SNAPSHOT",    "READ",      "WRITE",      "SERIALIZABLE",
        "REPEATABLE","UNCOMMITTED", "COMMITTED", "INOUT",      "OUT", "IN",
        "OF",        "BEFORE",      "AFTER",     "INSTEAD",    "ENABLE",
        "EXTRACT", "YEAR", "QUARTER", "MONTH", "WEEK", "DAY", "HOUR", "MINUTE", "SECOND", "MICROSECOND", "YEAR_MONTH", "DAY_HOUR", "DAY_MINUTE", "DAY_SECOND", "HOUR_MINUTE", "HOUR_SECOND", "MINUTE_SECOND", "DAY_MICROSECOND", "HOUR_MICROSECOND", "MINUTE_MICROSECOND", "SECOND_MICROSECOND", "EPOCH", "DOW", "DOY", "ISODOW", "ISOYEAR", "TIMEZONE", "TIMEZONE_HOUR", "TIMEZONE_MINUTE", "TIMEZONE_REGION", "TIMEZONE_ABBR", "DATE", "TIME", "TIMESTAMP", "INTERVAL", "ZONE", "WITHOUT", "LOCAL", "DISABLE", "SHOW", "DESCRIBE", "DATABASES", "SCHEMAS", "TABLES", "COLUMNS", "FIELDS", "INDEXES", "KEYS", "STATUS", "VARIABLES", "GLOBAL", "SESSION", "PROCESSLIST", "EXTENDED", "EVENT", "SCHEDULE", "EVERY", "STARTS", "ENDS", "COMPLETION", "PRESERVE", "REPLICA"};
    const bool cnosDbKeyword = pt.isCnosDbEngine &&
        (token.up == "CODEC" || token.up == "FIELD" || token.up == "TAG" || token.up == "TAGS" ||
         token.up == "TTL" || token.up == "SHARD" || token.up == "VNODE_DURATION" ||
         token.up == "REPLICA" || token.up == "PRECISION" || token.up == "MAX_MEMCACHE_SIZE" ||
         token.up == "MEMCACHE_PARTITIONS" || token.up == "WAL_MAX_FILE_SIZE" ||
         token.up == "WAL_SYNC" || token.up == "STRICT_WRITE" || token.up == "MAX_CACHE_READERS" ||
         token.up == "QUERIES");
    const bool questDbJoinKeyword = pt.isQuestDbEngine &&
        (token.up == "ASOF" || token.up == "LT" || token.up == "SPLICE" || token.up == "TOLERANCE");
    const bool monetDbKeyword = pt.isMonetDbEngine &&
        (token.up == "IMPRINTS" || token.up == "ORDERED" || token.up == "CURRENT_SCHEMA");
    const bool arithmeticKeyword = mysql(dialect) && (token.up == "DIV" || token.up == "MOD");
    const bool informixSession = pt.isInformixEngine &&
        (token.up == "DATABASE" || token.up == "CLOSE" || token.up == "EXCLUSIVE" || token.up == "WORK");
    const bool teradataSample = pt.isTeradataEngine &&
        (token.up == "SAMPLE" || token.up == "SAMPLEID" || token.up == "REPLACEMENT" ||
         token.up == "RANDOMIZED" || token.up == "ALLOCATION" || token.up == "MULTISET" ||
         token.up == "VOLATILE" || token.up == "STATISTICS");
    const bool exasolPreference = pt.isExasolEngine &&
        (token.up == "PREFERRING" || token.up == "HIGH" || token.up == "LOW" ||
         token.up == "PLUS" || token.up == "PRIOR" || token.up == "INVERSE");
    static const std::unordered_set<std::string> tidbKeywords = {
        "AUTO_RANDOM", "AUTO_RANDOM_BASE", "SHARD_ROW_ID_BITS", "PRE_SPLIT_REGIONS",
        "CLUSTERED", "NONCLUSTERED", "PLACEMENT", "POLICY", "ADMIN", "DDL", "JOBS"};
    const DialectProfile profile{dialect, options.language.extension};
    const bool distributedKeyword = (pt.isTiDbEngine && tidbKeywords.count(token.up)) ||
        (token.up == "NOCHECK_CONSTRAINT" && hasFeatureGrammar(profile, SqlFeature::PolarDbSkipPartitionConstraintValidation)) ||
        (token.up == "TABLEGROUP" && hasFeatureGrammar(profile, SqlFeature::OceanBaseTableGroup)) ||
        (token.up == "TABLEGROUPS" && hasFeatureGrammar(profile, SqlFeature::OceanBaseShowTableGroups)) ||
        (token.up == "SHARDING" && featureStatus(dialect, options.language,
            SqlFeature::OceanBaseTableGroupSharding) == FeatureStatus::Available);
    static const std::unordered_set<std::string> hierarchyKeywords = {
        "CONNECT", "NOCYCLE", "PRIOR", "CONNECT_BY_ROOT", "CONNECT_BY_ISLEAF", "CONNECT_BY_ISCYCLE", "SIBLINGS"};
    const bool hierarchyKeyword = (pt.isOracleEngine || pt.isExasolEngine) &&
                                  hierarchyKeywords.count(token.up);
    const bool h2Keyword = pt.isH2Engine && token.up == "MINUS";
    static const std::unordered_set<std::string> db2Keywords = {
        "OPTIMIZE", "UR", "CS", "RS", "RR", "USE", "KEEP", "LOCKS", "SQLID", "RESET", "DIRTY", "STABILITY",
        "SQLSTATE", "MESSAGE_TEXT", "CONCAT"};
    const bool db2Keyword = pt.isDb2Engine && (db2Keywords.count(token.up) ||
        db2SpecialRegister(token.up) || db2SpecialRegister("CURRENT " + token.up));
    const bool firebirdKeyword = pt.isFirebirdEngine &&
        (token.up == "DECFLOAT" || token.up == "INT128" || token.up == "ROUND" || token.up == "TRAPS" ||
         token.up == "RESET" || token.up == "WEEKDAY" || token.up == "YEARDAY" || token.up == "MILLISECOND" ||
         std::find(firebirdDecFloatRoundingNames.begin(), firebirdDecFloatRoundingNames.end(), token.up) != firebirdDecFloatRoundingNames.end() ||
         std::find(firebirdDecFloatTrapNames.begin(), firebirdDecFloatTrapNames.end(), token.up) != firebirdDecFloatTrapNames.end());
    const bool mysqlFullTextKeyword =
        (pt.isMySqlEngine || pt.isMariaDbEngine) &&
        options.language.extension == SqlExtension::None &&
        (token.up == "MATCH" || token.up == "AGAINST" || token.up == "EXPANSION" || token.up == "BOOLEAN");
    const bool mysqlIndexVisibilityKeyword =
        featureStatus(dialect, options.language, SqlFeature::MySqlIndexVisibility) == FeatureStatus::Available &&
        (pt.isMariaDbEngine ? token.up == "IGNORED" :
         token.up == "VISIBLE" || token.up == "INVISIBLE");
    const bool oracleTypeKeyword = pt.isOracleEngine &&
        (token.up == "TYPE" || token.up == "REF" || token.up == "CURSOR" || token.up == "ROWTYPE" ||
         token.up == "RECORD");
    static const std::unordered_set<std::string> oracleCompileKeywords = {
        "COMPILE", "DEBUG", "SPECIFICATION", "REUSE", "SETTINGS", "EDITIONABLE", "NONEDITIONABLE",
        "PLSQL_OPTIMIZE_LEVEL", "PLSQL_CODE_TYPE", "PLSQL_DEBUG", "PLSQL_WARNINGS",
        "PLSQL_CCFLAGS", "PLSCOPE_SETTINGS", "NLS_LENGTH_SEMANTICS", "INTERPRETED", "NATIVE"};
    const bool oracleCompileKeyword = pt.isOracleEngine && oracleCompileKeywords.count(token.up);
    const bool oracleWaitKeyword =
        (token.up == "FOREVER" || token.up == "SECONDS" ||
         token.up == "MILLISECONDS" || token.up == "MICROSECONDS") &&
        featureStatus(dialect, options.language, SqlFeature::OracleExtendedRowLockWait) == FeatureStatus::Available;
    const bool identityOverrideKeyword = pt.isPostgresEngine && token.up == "OVERRIDING";
    const bool damengKeyword = options.language.extension == SqlExtension::Dameng &&
        (token.up == "AUTO_INCREMENT" || token.up == "DATETIME");
    const bool postgresStatisticsKeyword = pt.isPostgresEngine && (token.up == "STATISTICS" || token.up == "OVERLAPS");
    const bool windowNullKeyword = token.up == "RESPECT" &&
        featureStatus(dialect, options.language, SqlFeature::WindowNullTreatment) == FeatureStatus::Available;
    const bool cockroachIndexKeyword = options.language.extension == SqlExtension::CockroachDb &&
        (token.up == "STORING" || token.up == "COVERING" || token.up == "INVERTED" ||
         token.up == "VECTOR" || token.up == "VISIBILITY" || token.up == "VISIBLE" ||
         token.up == "INVISIBLE" || token.up == "HASH");
    const bool yugabyteLayoutKeyword = options.language.extension == SqlExtension::YugabyteDb &&
        (token.up == "SPLIT" || token.up == "TABLETS" || token.up == "HASH" ||
         token.up == "AT" || token.up == "MINVALUE" || token.up == "MAXVALUE" || token.up == "NONCONCURRENTLY");
    static const std::unordered_set<std::string> sqlServerStatisticsKeywords = {
        "STATISTICS", "FULLSCAN", "SAMPLE", "RESAMPLE", "NORECOMPUTE",
        "PERSIST_SAMPLE_PERCENT", "INCREMENTAL", "MAXDOP", "AUTO_DROP"};
    const bool hsqlPeriodKeyword = pt.isHsqlDbEngine &&
        (token.up == "PERIOD" || token.up == "CONTAINS" || token.up == "EQUALS" || token.up == "OVERLAPS" ||
         token.up == "PRECEDES" || token.up == "SUCCEEDS" || token.up == "IMMEDIATELY");
    const bool sqlServerStatisticsKeyword = pt.isSqlServerEngine &&
        sqlServerStatisticsKeywords.count(token.up);
    if (style.keywordCase == KeywordCase::Preserve || !keywordAllowed(token) ||
        (!token.contextualKeyword && !monetDbKeyword && !arithmeticKeyword && !questDbJoinKeyword &&
         !cnosDbKeyword && !informixSession && !exasolPreference && !teradataSample && !distributedKeyword && !hierarchyKeyword &&
         !hsqlPeriodKeyword && !identityOverrideKeyword && !damengKeyword && !postgresStatisticsKeyword && !h2Keyword && !db2Keyword && !firebirdKeyword &&
         !oracleTypeKeyword && !oracleCompileKeyword && !oracleWaitKeyword && !mysqlFullTextKeyword && !mysqlIndexVisibilityKeyword && !cockroachIndexKeyword &&
         !yugabyteLayoutKeyword && !sqlServerStatisticsKeyword && !windowNullKeyword && !keywords.count(token.up)))
      return token.raw;
    return cst::fmt_post::applyKeywordCase(token.raw, style.keywordCase);
  }
  bool nonStructuralSymbol(const FToken &t) const {
    return t.kind == TokenKind::Symbol && !t.opaque && t.raw != "(" &&
           t.raw != ")" && t.raw != "," && t.raw != ";" && t.raw != "." &&
           t.raw != "[" && t.raw != "]";
  }
  bool wantSpace(std::size_t i) const {
    if (i && tokens[i - 1].adjacentStringIntroducer && tokens[i].kind == TokenKind::String)
      return false;
    if (i == 0 || out.atStart)
      return false;
    const auto &a = tokens[i - 1];
    const auto &b = tokens[i];
    if (options.language.extension == SqlExtension::CockroachDb) {
      if ((a.tableHint && a.symbol("@")) || (b.tableHint && b.symbol("@"))) return false;
      if (a.tableHint && b.tableHint && (a.symbol("{") || b.symbol("}"))) return false;
    }
    // A standalone MySQL @ joins the user and host of an account name.
    if (mysql(dialect) && (a.symbol("@") || b.symbol("@")))
      return false;
    if (pt.isOracleEngine && (a.symbol("%") || b.symbol("%") || a.symbol("@") || b.symbol("@")))
      return false;
    if (pt.isInformixEngine && (a.symbol("@") || b.symbol("@") || a.symbol(":") || b.symbol(":")))
      return false;
    const bool gap = b.range.begin > a.range.end;
    if (a.collectionType && b.collectionType) {
      if (a.symbol("<") || b.symbol("<") || b.symbol(">") || b.symbol(":")) return false;
      if (a.symbol(":")) return true;
    }
    if (a.collectionType && a.symbol(">") && b.kind == TokenKind::Word) return true;
    if (a.duckDbAliasColon) return true;
    if (nonStructuralSymbol(a) && nonStructuralSymbol(b))
      return gap;
    if (b.symbol(".") || a.symbol(".") || b.symbol("::") || a.symbol("::") ||
        b.symbol(":::") || a.symbol(":::") ||
        b.symbol(",") || b.symbol(";") || b.opaque == 2)
      return false;
    if (b.symbol(")") || a.symbol("("))
      return style.spacesInParentheses && !(a.symbol("(") && b.symbol(")"));
    // In IRIS and Caché a single [ is a binary contains predicate.
    if (isInterSystemsSql(dialect) && (a.symbol("[") || b.symbol("[")))
      return style.spacesAroundOperators;
    if (options.language.extension == SqlExtension::ClickHouse) {
      if (a.symbol("{") || b.symbol("}") || b.symbol(":") || a.symbol(":")) return false;
      if (b.symbol("[") && a.symbol("=")) return style.spacesAroundOperators;
      if (b.symbol("[") && a.symbol(",")) return style.spaceAfterComma;
    }
    if (b.arrayLiteralStart && !a.symbol("[")) {
      if (a.symbol(",")) return style.spaceAfterComma;
      if (a.symbol("=")) return style.spacesAroundOperators;
      return true;
    }
    if (b.symbol("[") || b.symbol("]") || a.symbol("["))
      return false;
    if (pt.isPostgresEngine && (a.symbol(":") || b.symbol(":"))) return false;
    if (pt.isFirebirdEngine && a.symbol(":")) return false;
    if (pt.isSparkSqlEngine && a.symbol(":") && b.kind == TokenKind::Word) return gap;
    if (a.symbol(":") && !gap && (b.kind == TokenKind::Word || b.kind == TokenKind::Identifier) &&
        !(i >= 2 && tokens[i - 2].range.end == a.range.begin && (tokens[i - 2].kind == TokenKind::Word || tokens[i - 2].kind == TokenKind::Identifier))) return false;
    if (a.symbol(","))
      return style.spaceAfterComma;
    if (b.wildcardModifier || a.clickHouseInterpolation) return true;
    if (b.symbol("(")) {
      if (b.inlineTypeModifier) return false;
      if (b.spaceBeforeParenthesis) return true;
      if (pt.isOracleEngine && a.is("EXISTS") && i > 1 && tokens[i - 2].symbol(".")) return false;
      if (state.kind == Kind::Merge &&
          (a.is("USING") || a.is("ON") || a.is("INSERT") || a.is("SET"))) return true;
      if (a.wildcardModifier || a.is("EXPLAIN")) return true;
      if ((a.is("ANALYZE") || a.is("ANALYSE")) && is(previousCodeToken(i - 1), "EXPLAIN"))
        return true;
      if (options.language.extension == SqlExtension::CockroachDb &&
          (a.is("STORING") || a.is("COVERING"))) return true;
      if (pt.isPostgresEngine && a.is("ON") && is(previousCodeToken(i - 1), "DISTINCT"))
        return true;
      if (pt.isSqlServerEngine && a.is("SETS") && is(previousCodeToken(i - 1), "RESULT"))
        return true;
      if (a.is("CONFLICT") && is(previousCodeToken(i - 1), "ON")) return true;
      if (pt.isPostgresEngine && a.is("WITH") && is(previousCodeToken(i - 1), "RETURNING"))
        return true;
      if (pt.isMySqlEngine && a.is("PARTITION") && a.contextualKeyword) return true;
      if (a.tableHint && b.tableHint && (mysql(dialect) || a.is("WITH"))) return true;
      if (pt.isMySqlEngine && (state.kind == Kind::Create || state.kind == Kind::Alter) &&
          state.ddl == "TABLE" &&
          (next(i, "PARTITION") || next(i, "SUBPARTITION") || a.is("THAN") || (a.contextualKeyword &&
           (a.is("COLUMNS") || a.is("LIST") || a.is("RANGE") || a.is("KEY") || a.is("HASH")))))
        return true;
      const bool function = a.kind == TokenKind::Identifier ||
                            a.kind == TokenKind::Word || a.symbol(")");
      if (function && !a.is("IN") && !a.is("VALUES") && !a.is("EXISTS") &&
          !a.is("AS") && !a.is("TABLE") && !a.is("CHECK") && !a.is("VACUUM") && !a.is("COPY") &&
          !a.is("OVERLAPS"))
        return mysql(dialect) ? gap : false;
      return true;
    }
    if (nonStructuralSymbol(a) || nonStructuralSymbol(b)) {
      // Unary +/- must stay adjacent to their operand unless it was a
      // separate operator token sequence in the original source.
      if ((a.symbol("-") || a.symbol("+")) &&
          (i < 2 || tokens[i - 2].symbol("(") || tokens[i - 2].symbol(",") ||
           nonStructuralSymbol(tokens[i - 2])))
        return false;
      return style.spacesAroundOperators;
    }
    return true;
  }
  void emit(std::size_t i, std::string text = {}) {
    if (text.empty())
      text = spelling(tokens[i]);
    out.indent(indent);
    if (wantSpace(i))
      out.space();
    out.raw(text);
  }
  void newLine(unsigned target, unsigned empty = 0) {
    out.line(empty);
    indent = target;
  }
  static bool hasLineBreak(std::string_view text) {
    return text.find_first_of("\r\n") != std::string_view::npos;
  }
  static bool lineComment(const FToken &t) {
    return t.kind == TokenKind::Comment && (t.raw.rfind("--", 0) == 0 ||
           t.raw.rfind('#', 0) == 0 || t.raw.rfind("//", 0) == 0);
  }
  bool trailingComment(std::size_t i) const {
    if (i + 1 >= tokens.size() || tokens[i + 1].kind != TokenKind::Comment) return false;
    const auto &comment = tokens[i + 1];
    const auto gap = std::string_view(source).substr(tokens[i].range.end, comment.range.begin - tokens[i].range.end);
    if (gap.find_first_of("\r\n") != std::string_view::npos) return false;
    if (lineComment(comment) || i + 2 == tokens.size()) return true;
    // Do not move a block comment introducing the next column or a hint.
    const auto after = std::string_view(source).substr(comment.range.end, tokens[i + 2].range.begin - comment.range.end);
    return after.find_first_of("\r\n") != std::string_view::npos;
  }
  void markSelectComment(const FToken &comment) {
    if (style.alignTrailingComments && state.clause == Clause::Select && top() &&
        comment.raw.find_first_of("\r\n") == std::string::npos)
      out.markComment(state.group);
  }
  bool wrapLineComment(const FToken &c) const {
    return lineComment(c) && !out.atStart && style.columnLimit &&
           out.column + 1 + width(c.raw, style.tabWidth) > style.columnLimit;
  }
  void emitTrailingComment(std::size_t &i) {
    if (wrapLineComment(tokens[i + 1])) { newLine(indent); out.indent(indent); out.comment(tokens[++i].raw); return; }
    out.space(); if (tokens[i].symbol(",")) markSelectComment(tokens[i + 1]); out.comment(tokens[++i].raw);
  }
  bool vertical(ListLayout layout, std::size_t begin, std::size_t end,
                unsigned base) const {
    return layout == ListLayout::Vertical ||
           (layout == ListLayout::Fit && style.columnLimit &&
            base + flatWidths[std::min(end, tokens.size())] -
                    flatWidths[begin] >
                style.columnLimit);
  }
  std::size_t clauseEnd(std::size_t begin) const { return clauseEnds[begin]; }
  ListLayout currentList() const {
    if (!parens.empty() && parens.size() > state.depth) {
      switch (parens.back().kind) {
      case ParenKind::Ddl:
        return style.ddlColumns;
      case ParenKind::InsertColumns:
        return style.insertColumns;
      case ParenKind::RoutineParameters:
        return style.routineParameters;
      default:
        return style.functionArguments;
      }
    }
    switch (state.clause) {
    case Clause::Select:
    case Clause::Returning:
      return style.selectList;
    case Clause::Set:
      return style.updateAssignments;
    case Clause::Values:
      return style.valuesRows;
    default:
      return state.kind == Kind::Alter ? style.ddlColumns : ListLayout::Fit;
    }
  }
  bool listMultiline(std::size_t i) const {
    if (!parens.empty() && parens.size() > state.depth)
      return parens.back().multiline;
    return state.listVertical || vertical(currentList(), i, clauseEnd(i),
                                          state.base + style.indentWidth);
  }
  bool joinStart(std::size_t i) const {
    return (i < tokens.size() && tokens[i].clickHouseJoinHead) ||
           is(i, "JOIN") || (is(i, "STRAIGHT_JOIN") && state.clause != Clause::Select) ||
           (pt.isQuestDbEngine && next(i, "JOIN") &&
            (is(i, "ASOF") || is(i, "LT") || is(i, "SPLICE"))) ||
           ((is(i, "LEFT") || is(i, "RIGHT") || is(i, "FULL") ||
             is(i, "INNER") || is(i, "CROSS") || is(i, "OUTER") || is(i, "NATURAL")) &&
            (next(i, "JOIN") || next(i, "OUTER") || next(i, "LEFT") ||
             next(i, "RIGHT") || next(i, "FULL") ||
             ((pt.isSqlServerEngine || pt.isOracleEngine) && next(i, "APPLY"))));
  }
  bool joinTail(std::size_t i) const {
    if (i < tokens.size() && tokens[i].clickHouseJoinTail) return true;
    return i > 0 &&
           (is(i - 1, "LEFT") || is(i - 1, "RIGHT") || is(i - 1, "FULL") ||
            is(i - 1, "INNER") || is(i - 1, "CROSS") || is(i - 1, "NATURAL") ||
            is(i - 1, "OUTER") ||
            (pt.isQuestDbEngine && (is(i - 1, "ASOF") || is(i - 1, "LT") || is(i - 1, "SPLICE"))));
  }
  void startClause(std::size_t i, Clause clause, bool multilineList = false) {
    if (style.breakBeforeClauses || clause == Clause::Select)
      newLine(state.base);
    state.clause = clause;
    state.listVertical = multilineList;
    state.group = groups++;
    emit(i);
    if (multilineList)
      newLine(state.base + style.indentWidth);
    else
      indent = state.base;
  }
  void parenthesis(std::size_t i) {
    const auto end = matching[i];
    ParenKind kind = ParenKind::Expression;
    ListLayout layout = style.functionArguments;
    const bool query = next(i, "SELECT") || next(i, "WITH");
    if (tokens[i].inlineTypeModifier) {
      kind = ParenKind::TypeModifier;
      layout = ListLayout::Inline;
    } else if (query)
      kind = ParenKind::Query;
    else if (routineHeader && state.ddl != "TABLE" && state.ddl != "INDEX") {
      kind = ParenKind::RoutineParameters;
      layout = style.routineParameters;
      routineHeader = false;
    } else if ((state.kind == Kind::Create || state.kind == Kind::Alter) &&
               state.ddl == "TABLE" && parens.size() == state.depth) {
      kind = ParenKind::Ddl;
      layout = style.ddlColumns;
    } else if (!tokens[i].tableHint && state.kind == Kind::Insert && state.clause != Clause::Values &&
               top()) {
      kind = ParenKind::InsertColumns;
      layout = style.insertColumns;
    } else if (state.clause == Clause::Values && top()) {
      kind = ParenKind::Values;
      layout = style.functionArguments;
    } else if (i > 0 &&
               (tokens[i - 1].kind == TokenKind::Word ||
                tokens[i - 1].kind == TokenKind::Identifier) &&
               (!expressionParenthesisPrefix(i - 1) ||
                (i > 1 && tokens[i - 2].symbol("."))))
      kind = ParenKind::Arguments;
    tokens[i].spaceBeforeParenthesis =
        kind != ParenKind::Arguments && kind != ParenKind::RoutineParameters &&
        kind != ParenKind::TypeModifier;
    const bool inListComments = (i > 0 && tokens[i - 1].is("IN") && !query && layout != ListLayout::Inline) &&
        std::any_of(tokens.begin() + static_cast<std::ptrdiff_t>(i + 1),
                    tokens.begin() + static_cast<std::ptrdiff_t>(end),
                    [](const FToken &tok) { return tok.kind == TokenKind::Comment; });
    bool hasArgComma = false, hasArgComment = false;
    if (kind == ParenKind::Arguments && layout == ListLayout::Fit) {
      for (std::size_t k = i + 1; k < end; ++k) {
        if (tokens[k].kind == TokenKind::Comment) {
          hasArgComment = true;
          break;
        }
        if (tokens[k].symbol(",")) hasArgComma = true;
      }
    }
    const bool multi = end == i + 1
                           ? false
                           : query ? style.indentSubqueries
                                   : (kind == ParenKind::Arguments && layout == ListLayout::Fit)
                                         ? (hasArgComment ||
                                            (hasArgComma && vertical(layout, i, end + 1, indent)))
                                         : (inListComments || vertical(layout, i, end + 1, out.column + 1));
    const auto base = indent;
    emit(i);
    Paren frame{kind, multi, base, {}};
    if (query) {
      frame.state = state;
      state = {};
      state.base =
          base + (style.indentSubqueries ? style.continuationIndentWidth : 0);
      state.depth = parens.size() + 1;
      state.group = groups++;
    }
    parens.push_back(frame);
    if (multi)
      newLine(base + (kind == ParenKind::Ddl ||
                              kind == ParenKind::RoutineParameters ||
                              kind == ParenKind::InsertColumns
                          ? style.indentWidth
                          : style.continuationIndentWidth));
  }
  std::optional<std::string> embeddedBody(std::size_t i) {
    auto &token = tokens[i];
    if (!style.formatRoutineBodies || !pt.formatsPostgresRoutineBodies ||
        nesting >= 2 || !routine || !token.postgresBodyLiteral ||
        token.raw.empty() || token.raw[0] != '$')
      return {};
    std::string language;
    const auto readLanguage = [&](std::size_t j) {
      if (!tokens[j].is("LANGUAGE")) return;
      const auto value = nextCodeToken(j + 1);
      if (value < tokens.size()) language = upper(tokens[value].raw);
    };
    // A parameter or a RETURNS TABLE column named language must not
    // override the actual LANGUAGE clause. Its value may follow comments.
    std::size_t depth = 0;
    for (auto j = i; j > 0;) {
      --j;
      tick();
      if (tokens[j].symbol(";")) break;
      if (tokens[j].symbol(")")) ++depth;
      else if (depth && tokens[j].symbol("(")) --depth;
      else if (!depth) readLanguage(j);
    }
    for (auto j = i + 1; j < tokens.size() && !tokens[j].symbol(";"); ++j) {
      tick();
      readLanguage(j);
    }
    if (language.empty() && is(previousCodeToken(i), "DO")) language = "PLPGSQL";
    const bool plpgsql = language == "PLPGSQL" || language == "'PLPGSQL'" || language == "\"PLPGSQL\"";
    if (!plpgsql && language != "SQL" && language != "'SQL'" && language != "\"SQL\"")
      return {};
    const auto end = token.raw.find('$', 1);
    if (end == std::string::npos)
      return {};
    const auto tag = token.raw.substr(0, end + 1);
    if (token.raw.size() < tag.size() * 2 ||
        token.raw.substr(token.raw.size() - tag.size()) != tag)
      return {};
    auto body = token.raw.substr(tag.size(), token.raw.size() - 2 * tag.size());
    FormatStyle bodyStyle = style;
    bodyStyle.blankLinesBetweenStatements = style.routineMaxEmptyLines;
    bodyStyle.maxEmptyLines = style.routineMaxEmptyLines;
    auto formatted = runFormat(dialect, body, bodyStyle, options, nesting + 1, plpgsql);
    if (!formatted.ok() || formatted.sql.find(tag) != std::string::npos)
      return {};
    auto text = tag + out.eol + formatted.sql;
    while (text.size() >= out.eol.size() &&
           text.compare(text.size() - out.eol.size(), out.eol.size(),
                        out.eol) == 0)
      text.resize(text.size() - out.eol.size());
    text += out.eol + tag;
    token.changedBody = true;
    return text;
  }

public:
  Layout(Dialect d, const std::string &source, const FormatStyle &style,
         FormatOptions options, unsigned nesting, std::vector<FToken> &tokens,
         bool supported)
      : dialect(d), pt(dialectPrinterTraits(d)), source(source), style(style), options(std::move(options)),
        nesting(nesting), tokens(tokens),
        matching(tokens.size(), tokens.size()), flatWidths(tokens.size() + 1),
        clauseEnds(tokens.size(), tokens.size()),
        out(style, this->options,
            style.lineEnding == LineEnding::CRLF ||
                    (style.lineEnding == LineEnding::Preserve &&
                     source.find("\r\n") != std::string::npos)
                ? "\r\n"
                : "\n"),
        supported(supported) {
    std::vector<std::size_t> stack;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      tick();
      flatWidths[i + 1] =
          flatWidths[i] + width(tokens[i].raw, style.tabWidth) + 1;
      if (tokens[i].symbol("(")) {
        if (stack.size() >= this->options.language.limits.nesting)
          throw Failure{DiagnosticCode::ResourceLimit,
                        "SQL format parenthesis nesting limit exceeded",
                        tokens[i].range};
        stack.push_back(i);
      } else if (tokens[i].symbol(")")) {
        if (stack.empty())
          throw Failure{DiagnosticCode::ExpectedToken,
                        "unmatched closing parenthesis", tokens[i].range};
        matching[i] = stack.back();
        matching[stack.back()] = i;
        stack.pop_back();
      }
    }
    // Suffix boundary cache: each nested range is skipped once, avoiding
    // rescanning the whole SELECT list at every comma.
    for (std::size_t i = tokens.size(); i > 0;) {
      --i;
      tick();
      auto j = i + 1;
      if (j < tokens.size()) {
        if (tokens[j].symbol("(") && matching[j] < tokens.size())
          clauseEnds[i] = clauseEnds[matching[j]];
        else if (tokens[j].symbol(")") || tokens[j].symbol(";") || (!tokens[j].tableHint && (
                 fromClauseWord(j) || tokens[j].is("WHERE") ||
                 tokens[j].is("GROUP") || tokens[j].is("ORDER") ||
                 tokens[j].is("HAVING") || tokens[j].is("WINDOW") || tokens[j].is("RETURNING") ||
                 tokens[j].is("OUTPUT") || tokens[j].is("VALUES") ||
                 tokens[j].is("UNION") || queryTailStart(j) || conflictStart(j))))
          clauseEnds[i] = j;
        else
          clauseEnds[i] = clauseEnds[j];
      }
    }
    if (!stack.empty()) {
      // In a draft the unmatched opener uses the existing end-of-input
      // sentinel. The normal token-preservation check still runs afterwards.
      if (!this->options.allowIncompleteParentheses || nesting ||
          std::any_of(tokens.begin() + stack.front(), tokens.end(), [](const FToken &token) {
            return token.symbol(";") || token.opaque == 1 || token.opaque == 2;
          }))
        throw Failure{DiagnosticCode::ExpectedToken,
                      "missing closing parenthesis", tokens[stack.back()].range};
    }
  }
  unsigned assignmentValueWidth(std::size_t at) const {
    if (style.assignmentAlignment != AssignmentAlignment::EqualsAndValues || at + 1 >= tokens.size())
      return 0;
    const auto &value = tokens[at + 1];
    auto end = at + 2;
    if ((value.symbol("+") || value.symbol("-")) && end < tokens.size() && tokens[end].kind == TokenKind::Number)
      ++end;
    else if (value.kind != TokenKind::Number && value.kind != TokenKind::String &&
             !value.is("TRUE") && !value.is("FALSE") && !value.is("NULL"))
      return 0;
    if (end < tokens.size() && end != ddlOptionEnd && !tokens[end].symbol(",") &&
        !tokens[end].symbol(";") && !tokens[end].is("WHERE") && !tokens[end].is("RETURNING") &&
        !tokens[end].is("OUTPUT") && !tokens[end].is("ORDER") && !tokens[end].is("LIMIT"))
      return 0;
    if (value.raw.find_first_of("\r\n") != std::string::npos)
      return 0;
    return width(value.raw, style.tabWidth) +
        (end == at + 3 ? width(tokens[at + 2].raw, style.tabWidth) : 0);
  }
  std::string format() {
    std::optional<unsigned> standaloneSetGroup;
    if (barePostgresProceduralBlock()) {
      proceduralBody = true;
      routine = true;
    }
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      tick();
      auto &t = tokens[i];
      const auto gap = i ? std::string_view(source).substr(
                               tokens[i - 1].range.end,
                               t.range.begin - tokens[i - 1].range.end)
                         : std::string_view{};
      if (t.wrappedStatementStart) {
        newLine(state.base);
        state = {};
        statementStart = true;
      }
      if (t.oracleForallDmlStart) {
        newLine(blockIndent() + style.indentWidth);
        state = {};
        statementStart = true;
      }
      if (t.pgDirectiveEnd) {
        newLine(0);
        i = *t.pgDirectiveEnd;
        out.raw(std::string_view(source).substr(t.range.begin, tokens[i].range.end - t.range.begin));
        newLine(0);
        continue;
      }
      if (t.opaque == 1) {
        standaloneSetGroup.reset();
        newLine(0);
        out.raw(t.raw);
        newLine(0);
        state = {};
        routine = routineHeader = routineBodyOpened = viewBodyOpened = eventDoOpened = false;
        statementStart = true;
        continue;
      }
      if (t.opaque == 2) {
        emit(i, t.raw);
        newLine(0, style.blankLinesBetweenStatements);
        state = {};
        routine = routineHeader = routineBodyOpened = viewBodyOpened = eventDoOpened = false;
        statementStart = true;
        continue;
      }
      if (t.opaque == 3) {
        emit(i, t.raw);
        continue;
      }
      // Preserve user section breaks before comments and clauses too.
      // Layout may already have supplied some or all of the separation.
      const bool insideRoutine = !blocks.empty() || !declarations.empty() ||
                                 routine || proceduralBody || nesting > 0;
      const unsigned emptyLimit =
          insideRoutine ? style.routineMaxEmptyLines : style.maxEmptyLines;
      if (emptyLimit && hasLineBreak(gap) && !t.inlineTypeModifier &&
          (parens.empty() || parens.back().kind != ParenKind::TypeModifier)) {
        unsigned lines = 0;
        for (std::size_t n = 0; n < gap.size() && lines <= emptyLimit; ++n)
          if (gap[n] == '\r' || (gap[n] == '\n' && (!n || gap[n - 1] != '\r'))) ++lines;
        if (lines > 1) {
          if (!out.atStart)
            newLine(indent);
          unsigned have = 0;
          for (auto j = out.text.size(); j && have < lines; --j) {
            if (out.text[j - 1] == '\n')
              ++have;
            else if (out.text[j - 1] != '\r')
              break;
          }
          if (have < lines)
            out.line(lines - have);
        }
      }
      if (t.kind == TokenKind::Comment) {
        const bool line = lineComment(t);
        const bool originalNewline = i == 0 || hasLineBreak(gap);
        const bool standalone = originalNewline && i + 1 < tokens.size() &&
            hasLineBreak(std::string_view(source).substr(t.range.end, tokens[i + 1].range.begin - t.range.end));
        if ((originalNewline || (!originalNewline && wrapLineComment(t))) && !out.atStart)
          newLine(indent);
        if (!out.atStart)
          out.space();
        const bool attached = !out.atStart && i && trailingComment(i - 1);
        out.indent(indent);
        if (attached) markSelectComment(t);
        out.comment(t.raw);
        if (line || standalone || hasLineBreak(t.raw))
          newLine(indent);
        else
          out.space();
        continue;
      }
      // While editing an unterminated script, a second SELECT can be
      // recovered as an implicit alias. Keep the user's top-level line
      // boundary even then, without inferring a separator or changing case.
      if (!supported && !routine && parens.empty() && blocks.empty() &&
          state.kind == Kind::Select && t.kind == TokenKind::Word &&
          t.up == "SELECT" && hasLineBreak(gap))
        newLine(state.base);
      // PostgreSQL concatenates adjacent string literals only across a newline.
      if (pt.isPostgresEngine && i && t.kind == TokenKind::String &&
          tokens[i - 1].kind == TokenKind::String &&
          hasLineBreak(gap))
        newLine(indent);
      if (t.symbol("(")) {
        parenthesis(i);
        statementStart = false;
        continue;
      }
      if (t.symbol(")")) {
        const auto frame = parens.back();
        parens.pop_back();
        if (frame.multiline)
          newLine(frame.base);
        else if (style.spacesInParentheses && i && !tokens[i - 1].symbol("("))
          out.space();
        emit(i);
        indent = frame.base;
        if (frame.state)
          state = *frame.state;
        statementStart = false;
        continue;
      }
      if (t.ddlOptionListEnd) {
        ddlListEnd = t.ddlOptionListEnd;
        const auto terminatorWidth = ddlListEnd < tokens.size() && tokens[ddlListEnd].symbol(";") ? 1u : 0u;
        ddlVertical = vertical(style.ddlOptions, i, ddlListEnd, out.column + terminatorWidth);
      }
      if (t.ddlOptionEnd) {
        ddlOptionEnd = t.ddlOptionEnd;
        ddlAssignmentSeen = false;
        if (ddlVertical) newLine(state.base + style.continuationIndentWidth);
      }
      if (t.symbol(",")) {
        const bool hintComma = t.tableHint && options.language.extension == SqlExtension::CockroachDb;
        if (top() && state.clause == Clause::Set && !hintComma)
          state.assignmentSeen = false;
        // A comma separating MAP parameters or STRUCT fields is not the
        // separator between CREATE TABLE columns.
        const bool multi = !hintComma && !t.collectionType && listMultiline(i);
        const auto target =
            !parens.empty() && parens.size() > state.depth
                ? parens.back().base +
                      (parens.back().kind == ParenKind::Ddl ||
                               parens.back().kind ==
                                   ParenKind::RoutineParameters ||
                               parens.back().kind == ParenKind::InsertColumns
                           ? style.indentWidth
                           : style.continuationIndentWidth)
                : state.base + style.indentWidth;
        const bool trailing = trailingComment(i);
        const bool afterComment = i && lineComment(tokens[i - 1]);
        if (multi && !trailing && (style.commaPosition == CommaPosition::Leading || afterComment))
          newLine(target);
        emit(i);
        if (trailing) emitTrailingComment(i);
        if (trailing || (multi && !afterComment && style.commaPosition == CommaPosition::Trailing))
          newLine(multi ? target : indent);
        else if (style.spaceAfterComma)
          out.space();
        statementStart = false;
        continue;
      }
      if (t.symbol(";")) {
        trinoPrepareHeader = false;
        if (style.breakBeforeSemicolon && !out.atStart)
          newLine(blockIndent());
        emit(i);
        if (trailingComment(i)) emitTrailingComment(i);
        if (!blocks.empty() || !declarations.empty() || (pt.isFirebirdEngine && routineHeader)) {
          newLine(blockIndent());
          state = {};
          state.base = indent;
          state.depth = parens.size();
          statementStart = true;
        } else {
          const auto nextCode = nextCodeToken(i + 1);
          const bool followedBySlashOrGo = nextCode < tokens.size() &&
              ((pt.formatsOracleSlashTerminator && tokens[nextCode].symbol("/")) ||
               (pt.formatsSqlServerBatchGo && tokens[nextCode].kind == TokenKind::Word && tokens[nextCode].up == "GO") ||
               (tokens[nextCode].gaussProcedureBoundary && tokens[nextCode].symbol("/")));
          newLine(0, followedBySlashOrGo ? 0u : style.blankLinesBetweenStatements);
          state = {};
          routine = routineHeader = routineBodyOpened = viewBodyOpened = eventDoOpened = false;
          statementStart = true;
        }
        between.clear();
        continue;
      }
      // Without a preceding semicolon the query parser can classify GO
      // as a projection alias. Its original line determines the batch boundary.
      const bool go = pt.formatsSqlServerBatchGo && t.kind == TokenKind::Word && t.up == "GO" &&
          (!i || gap.find_first_of("\r\n") != std::string_view::npos) &&
          ::quesail::sql::detail::sqlServerGoLine(std::string_view(source).substr(
              t.range.begin, ::quesail::sql::detail::sqlServerLineEnd(source, t.range.end) - t.range.begin));
      const bool slash = pt.formatsOracleSlashTerminator && t.symbol("/") &&
          (!i || gap.find_first_of("\r\n") != std::string_view::npos) &&
          ::quesail::sql::detail::oracleSlashLine(std::string_view(source).substr(
              t.range.begin, ::quesail::sql::detail::clientLineEnd(source, t.range.end) - t.range.begin),
              sym(previousCodeToken(i), ";"));
      if (go || slash || (t.gaussProcedureBoundary && t.symbol("/"))) {
        newLine(0);
        emit(i);
        if (go) {
          const auto end = ::quesail::sql::detail::sqlServerLineEnd(source, t.range.end);
          while (i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Comment &&
                 tokens[i + 1].range.begin < end)
            emitTrailingComment(i);
        } else if (trailingComment(i)) emitTrailingComment(i);
        newLine(0, style.blankLinesBetweenStatements);
        state = {};
        routine = routineHeader = routineBodyOpened = viewBodyOpened = eventDoOpened = false;
        statementStart = true;
        continue;
      }
      if (endTail) {
        emit(i);
        endTail = false;
        continue;
      }
      if (beginTail) {
        emit(i);
        beginTail = false;
        newLine(blockIndent());
        statementStart = true;
        continue;
      }
      if (t.is("END") && (!blocks.empty() || !declarations.empty())) {
        bool expressionCase = false, restore = false;
        unsigned restoreTo = 0;
        if (!blocks.empty()) {
          const auto block = blocks.back();
          blocks.pop_back();
          expressionCase = block.kind == "CASE" && !block.proceduralCase;
          restore = block.hasRestoreIndent;
          restoreTo = block.restoreIndent;
          if (!expressionCase || style.indentCaseBranches) newLine(block.base);
          if (block.closesDeclaration && !declarations.empty()) declarations.pop_back();
        } else {
          newLine(declarations.back().base);
          declarations.pop_back();
        }
        emit(i);
        if (restore) indent = restoreTo;
        if (next(i, "IF") || next(i, "LOOP") || next(i, "WHILE") || next(i, "REPEAT") || next(i, "CASE") || next(i, "TRY") || next(i, "CATCH")) endTail = true;
        if (!expressionCase) { state = {}; state.base = indent; }
        statementStart = pt.isFirebirdEngine && routine && !expressionCase;
        continue;
      }
      if (t.gaussProcedureBoundary && (t.is("DECLARE") || t.is("BEGIN"))) routine = true;
      if (t.is("BEGIN") && (routine || nesting || pt.isOracleEngine || pt.isSqlServerEngine ||
                           (pt.isMariaDbEngine && next(i, "NOT"))) &&
          !next(i, "TRAN") && !next(i, "TRANSACTION") &&
          !next(i, "WORK") && !next(i, ";")) {
        const auto base = routineHeader && state.ddl == "TRIGGER" ? routineBase
                          : !declarations.empty() && blocks.empty() ? declarations.back().base : indent;
        newLine(base);
        emit(i);
        routineHeader = false;
        blocks.push_back({"BEGIN", base, !declarations.empty()});
        if (next(i, "TRY") || next(i, "CATCH"))
          beginTail = true;
        else
          newLine(base + style.indentWidth);
        state = {};
        state.base = base + style.indentWidth;
        state.depth = parens.size();
        statementStart = true;
        continue;
      }
      if (t.is("DECLARE") && blocks.empty() &&
          (pt.isOracleEngine ||
           (pt.isPostgresEngine && (nesting > 0 || proceduralBody || t.gaussProcedureBoundary ||
            (previousCodeToken(i) < tokens.size() && tokens[previousCodeToken(i)].gaussProcedureBoundary))))) {
        newLine(indent);
        emit(i);
        declarations.push_back({indent, false});
        newLine(indent + style.indentWidth);
        state = {};
        statementStart = true;
        continue;
      }
      if (t.is("EXCEPTION") && !blocks.empty() && !pt.isFirebirdEngine &&
          !(previousCodeToken(i) < tokens.size() && tokens[previousCodeToken(i)].is("RAISE"))) {
        newLine(blocks.back().base);
        emit(i);
        blocks.back().handler = true;
        newLine(blocks.back().base + style.indentWidth);
        statementStart = true;
        continue;
      }
      if (t.is("CASE")) {
        const bool procedure = statementStart && !blocks.empty() && !pt.isSqlServerEngine && (routine || nesting || pt.isOracleEngine);
        if (procedure) newLine(blockIndent());
        const bool wasAtStart = out.atStart;
        const unsigned prevIndent = indent;
        const auto prevIdx = previousCodeToken(i);
        const auto prev2 = prevIdx < tokens.size() ? previousCodeToken(prevIdx) : tokens.size();
        const bool fnParen = prev2 < tokens.size() && cst::fmt_tokens::isFuncCallOpenParenBefore(tokens[prev2].raw, tokens[prev2].kind == TokenKind::Word || tokens[prev2].kind == TokenKind::Identifier, tokens[prev2].up);
        const bool blocked = prevIdx >= tokens.size() || cst::fmt_tokens::isCaseColumnAlignBlockedPrev(tokens[prevIdx].raw, fnParen, out.column <= indent + 2);
        emit(i);
        const unsigned caseBase = (!procedure && !wasAtStart && !blocked && out.column >= 4) ? out.column - 4 : indent;
        blocks.push_back({"CASE", caseBase, false, false, procedure, prevIndent, !procedure});
        if (!procedure && style.indentCaseBranches) newLine(caseBase + (style.caseWhenIndent == CaseWhenIndent::SameColumn ? 0 : style.indentWidth));
        statementStart = false;
        continue;
      }
      if (pt.isFirebirdEngine && routine && !blocks.empty() &&
          blocks.back().kind == "BEGIN" && t.is("WHEN") && statementStart) {
        newLine(blockIndent());
        emit(i);
        firebirdCompoundHeader = true;
        statementStart = false;
        continue;
      }
      if (pt.isFirebirdEngine && routine && statementStart && t.is("IN") && next(i, "AUTONOMOUS")) {
        newLine(blockIndent());
        emit(i);
        firebirdCompoundHeader = true;
        statementStart = false;
        continue;
      }
      if (pt.isFirebirdEngine && routine && t.symbol(":") && (next(i, "FOR") || next(i, "WHILE"))) {
        emit(i);
        out.space();
        statementStart = true;
        continue;
      }
      if (firebirdCompoundHeader && t.is("DO")) {
        emit(i);
        newLine(blockIndent() + style.indentWidth);
        state = {};
        state.base = indent;
        state.depth = parens.size();
        firebirdCompoundHeader = false;
        statementStart = true;
        continue;
      }
      if ((t.is("ELSE") || (t.is("WHEN") && !loopJumpCondition(i))) && !blocks.empty() &&
          (blocks.back().kind == "CASE" || (blocks.back().handler && state.kind != Kind::Merge))) {
        const bool inlineExprCase = blocks.back().kind == "CASE" && !blocks.back().proceduralCase && !style.indentCaseBranches;
        if (!inlineExprCase) newLine(blocks.back().base + (style.indentCaseBranches && style.caseWhenIndent != CaseWhenIndent::SameColumn ? style.indentWidth : 0));
        emit(i);
        statementStart = t.is("ELSE") && blocks.back().proceduralCase;
        if (statementStart) { newLine(blockIndent()); state = {}; state.base = indent; state.depth = parens.size(); }
        continue;
      }
      if (t.is("THEN") && !blocks.empty() && blocks.back().kind == "CASE" && !blocks.back().proceduralCase && style.indentCaseBranches && (style.caseThenStyle == CaseThenStyle::NewLine || style.caseThenStyle == CaseThenStyle::NewLineIndented)) {
        newLine(blocks.back().base + (style.caseWhenIndent == CaseWhenIndent::SameColumn ? 0 : style.indentWidth) + (style.caseThenStyle == CaseThenStyle::NewLineIndented ? style.indentWidth : 0));
        emit(i); continue;
      }
      if ((t.is("ELSE") || t.is("ELSIF") || t.is("ELSEIF")) &&
          !blocks.empty() && blocks.back().kind == "IF") {
        newLine(blocks.back().base);
        emit(i);
        branch = true;
        if (t.is("ELSE")) {
          newLine(blocks.back().base + style.indentWidth);
          branch = false;
          statementStart = true;
        }
        continue;
      }
      if (t.is("IF") && statementStart && !next(i, "(")) {
        newLine(blockIndent());
        emit(i);
        branch = false;
        statementStart = false;
        continue;
      }
      if (t.is("THEN") && (blocks.empty() || blocks.back().kind != "CASE" ||
                           blocks.back().proceduralCase)) {
        emit(i);
        if (state.kind == Kind::Merge) continue;
        if (pt.isFirebirdEngine && routine) {
          if (!next(i, "BEGIN")) {
            state = {};
            state.base = indent;
            state.depth = parens.size();
            statementStart = true;
          }
          continue;
        }
        if (!blocks.empty() && blocks.back().proceduralCase) {
          newLine(blockIndent());
        } else if (!blocks.empty() && blocks.back().handler) {
          newLine(blocks.back().base + 2 * style.indentWidth);
        } else {
          if (!branch)
            blocks.push_back({"IF", indent});
          branch = false;
          newLine(blocks.back().base + style.indentWidth);
        }
        statementStart = true;
        state = {};
        state.base = indent;
        state.depth = parens.size();
        continue;
      }
      if (mysql(dialect) && t.symbol(":") && !blocks.empty() &&
          (next(i, "REPEAT") || next(i, "LOOP") || next(i, "WHILE"))) {
        emit(i);
        statementStart = true;
        continue;
      }
      if (t.is("LOOP") || (t.is("DO") && !pt.isFirebirdEngine && !statementStart && !blocks.empty()) ||
          (t.is("REPEAT") && statementStart)) {
        emit(i);
        blocks.push_back({t.up, indent});
        newLine(indent + style.indentWidth);
        state = {};
        state.base = indent;
        state.depth = parens.size();
        statementStart = true;
        continue;
      }
      if (t.is("UNTIL") && !blocks.empty() && blocks.back().kind == "REPEAT") {
        newLine(blocks.back().base);
        emit(i);
        continue;
      }
      if (trinoPrepareHeader && t.is("FROM")) {
        emit(i);
        newLine(state.base + style.indentWidth);
        trinoPrepareHeader = false;
        statementStart = true;
        continue;
      }
      if (statementStart) {
        if (pt.formatsTrinoPrepareHeader && t.is("PREPARE")) trinoPrepareHeader = true;
        indent = std::max(indent, blockIndent());
        state.base = indent;
        state.depth = parens.size();
        if (!t.is("SET")) standaloneSetGroup.reset();
        state.group = standaloneSetGroup ? *standaloneSetGroup : groups++;
        if (t.is("SET")) standaloneSetGroup = state.group;
        if (t.is("SELECT") || t.is("WITH"))
          state.kind = Kind::Select;
        else if (t.is("INSERT") || (pt.formatsReplaceStatement && t.is("REPLACE")) ||
                 (t.is("UPSERT") && options.language.extension == SqlExtension::CockroachDb))
          state.kind = Kind::Insert;
        else if (t.is("UPDATE"))
          state.kind = Kind::Update;
        else if (t.is("DELETE"))
          state.kind = Kind::Delete;
        else if (t.is("CREATE") || (pt.isFirebirdEngine && t.is("RECREATE")))
          state.kind = Kind::Create;
        else if (t.is("ALTER"))
          state.kind = Kind::Alter;
        else if (t.is("MERGE"))
          state.kind = Kind::Merge;
        else {
          state.kind = Kind::Other;
          state.cursorDecl = t.is("CURSOR");
          if (t.is("SET")) state.clause = Clause::Set;
        }
        if (pt.isFirebirdEngine && t.is("EXECUTE") && next(i, "BLOCK")) {
          routine = routineHeader = true;
          routineBase = indent;
        }
        if (pt.isPostgresEngine && t.is("DO")) routine = true;
        statementStart = false;
      }
      if (pt.isFirebirdEngine && routineHeader && t.is("DECLARE") && blocks.empty() && top())
        newLine(routineBase);
      if ((state.kind == Kind::Create || state.kind == Kind::Alter) &&
          (t.is("TABLE") || t.is("INDEX") || t.is("VIEW") || t.is("FUNCTION") ||
           t.is("PROCEDURE") || t.is("PROC") || t.is("PACKAGE") ||
           t.is("TRIGGER") || (t.is("EVENT") && !next(i, "TRIGGER"))) &&
          state.ddl.empty()) {
        state.ddl = t.up;
        if (t.is("FUNCTION") || t.is("PROCEDURE") || t.is("PROC") ||
            t.is("PACKAGE") || t.is("TRIGGER")) {
          routine = routineHeader = true;
          routineBodyOpened = false;
          routinePackage = t.is("PACKAGE");
          routineBase = state.base;
        }
      }
      if (!declarations.empty() && declarations.back().package &&
          (t.is("PROCEDURE") || t.is("FUNCTION")) && top()) {
        routine = routineHeader = true;
        routineBodyOpened = false;
        routinePackage = false;
        routineBase = indent;
        state.ddl = t.up;
      }
      const bool sqlServerBodyStart = pt.isSqlServerEngine && t.is("AS") &&
          (state.ddl == "PROCEDURE" || state.ddl == "PROC" || state.ddl == "FUNCTION" || state.ddl == "TRIGGER") &&
          !is(previousCodeToken(i), "EXECUTE");
      if (routine && !routineBodyOpened &&
          (sqlServerBodyStart || t.gaussProcedureBoundary ||
           (pt.isOracleEngine && (t.is("AS") || t.is("IS")))) &&
          !(options.language.extension == SqlExtension::Dameng && state.ddl == "TRIGGER" && blocks.empty()) &&
          top()) {
        newLine(routineBase);
        emit(i);
        // An explicit DECLARE will open the declaration scope itself.
        if (t.gaussProcedureBoundary && is(nextCodeToken(i + 1), "DECLARE")) {
          newLine(routineBase);
        } else {
          declarations.push_back({routineBase, routinePackage});
          newLine(routineBase + style.indentWidth);
        }
        state = {};
        state.base = indent;
        state.depth = parens.size();
        routineHeader = false;
        routineBodyOpened = true;
        continue;
      }
      if ((state.kind == Kind::Create || state.kind == Kind::Alter) &&
          state.ddl == "EVENT" && !eventDoOpened && top() && style.breakBeforeClauses) {
        if ((t.is("ON") && (next(i, "SCHEDULE") || next(i, "COMPLETION"))) ||
            t.is("ENABLE") || t.is("DISABLE") ||
            (t.is("COMMENT") && nextCodeToken(i + 1) < tokens.size() && tokens[nextCodeToken(i + 1)].kind == TokenKind::String)) {
          newLine(state.base + style.indentWidth);
        } else if (t.is("DO")) {
          newLine(state.base);
          emit(i);
          eventDoOpened = true;
          newLine(state.base);
          continue;
        }
      }
      if ((state.kind == Kind::Create || state.kind == Kind::Alter) &&
          state.ddl == "VIEW" && !viewBodyOpened && top() &&
          (t.is("AS") || t.is("IS"))) {
        const auto nextIdx = nextCodeToken(i + 1);
        if (nextIdx < tokens.size() &&
            (tokens[nextIdx].is("SELECT") || tokens[nextIdx].is("WITH") ||
             tokens[nextIdx].is("VALUES") || tokens[nextIdx].is("TABLE") ||
             tokens[nextIdx].symbol("("))) {
          emit(i);
          viewBodyOpened = true;
          newLine(state.base);
          continue;
        }
      }
      if (top() && style.breakBeforeClauses && (t.is("IS") || t.is("AS") || (state.cursorDecl && t.is("FOR"))) &&
          !(state.ddl == "VIEW" && (state.kind == Kind::Create || state.kind == Kind::Alter))) {
        const auto nextIdx = nextCodeToken(i + 1);
        if (nextIdx < tokens.size() && (tokens[nextIdx].is("SELECT") || tokens[nextIdx].is("WITH") || tokens[nextIdx].is("VALUES") || (state.cursorDecl && tokens[nextIdx].is("TABLE")))) {
          emit(i); state.base += style.indentWidth; newLine(state.base); continue;
        }
      }
      if (t.kind == TokenKind::String) {
        if (auto body = embeddedBody(i)) {
          if (!out.atStart)
            out.space();
          out.indent(indent);
          out.raw(*body);
          const auto after = nextCodeToken(i + 1);
          if (after < tokens.size() && !tokens[after].symbol(";") &&
              startsStatement(after)) {
            newLine(0, style.blankLinesBetweenStatements);
            state = {};
            routine = routineHeader = routineBodyOpened = viewBodyOpened = eventDoOpened = false;
            statementStart = true;
          }
          continue;
        }
      }
      if (top() && (t.is("SELECT") || t.is("FOR")) &&
          featureStatus(dialect, options.language, SqlFeature::PostgresConflictSelect) == FeatureStatus::Available) {
        const auto select = t.is("SELECT") ? i : previousCodeToken(i);
        if (is(select, "SELECT") && is(previousCodeToken(select), "DO")) {
          emit(i);
          continue;
        }
      }
      if (top() && t.is("SELECT")) {
        if (state.kind != Kind::Select)
          newLine(state.base);
        state.kind = Kind::Select;
        startClause(i, Clause::Select,
                    vertical(style.selectList, i, clauseEnd(i), state.base));
        continue;
      }
      if (top() && !t.tableHint && joinStart(i) && !joinTail(i) &&
          (state.kind == Kind::Select || state.kind == Kind::Update ||
           state.kind == Kind::Delete)) {
        if (style.breakBeforeJoin)
          newLine(state.base);
        state.join = true;
        state.clause = Clause::From;
        emit(i);
        continue;
      }
      if (top() && mysql(dialect) && (state.kind == Kind::Create || state.kind == Kind::Alter) &&
          state.ddl == "TABLE" &&
          (t.is("PARTITION") || t.is("SUBPARTITION")) && next(i, "BY")) {
        startClause(i, Clause::Other);
        continue;
      }
      const bool nativeOracle = pt.isOracleEngine && options.language.extension == SqlExtension::None;
      const bool oracleMergeDelete = nativeOracle && state.kind == Kind::Merge &&
          t.is("DELETE") && next(i, "WHERE");
      if (top() && (oracleMergeDelete || (nativeOracle && t.is("LOG") && next(i, "ERRORS")))) {
        startClause(i, Clause::Other);
        continue;
      }
      // The LIMIT in REJECT LIMIT belongs to the logging clause. Likewise
      // DELETE WHERE is one conditional action on the updated MERGE row.
      if (top() && nativeOracle && ((t.is("LIMIT") && is(previousCodeToken(i), "REJECT")) ||
          (state.kind == Kind::Merge && t.is("WHERE") && is(previousCodeToken(i), "DELETE")))) {
        emit(i);
        continue;
      }
      const bool directDeleteSource = state.kind == Kind::Delete && state.clause == Clause::None &&
          !state.join && ((t.is("USING") && (pt.isPostgresEngine || pt.isOracleEngine)) ||
          (pt.isOracleEngine && fromClauseWord(i) && !is(previousCodeToken(i), "DELETE")));
      const bool paginationOffset = [&] {
        if (!t.is("OFFSET")) return false;
        const auto prevIdx = previousCodeToken(i);
        const auto nextIdx = nextCodeToken(i + 1);
        if (prevIdx >= tokens.size() || nextIdx >= tokens.size()) return false;
        const auto &pv = tokens[prevIdx];
        const auto &nx = tokens[nextIdx];
        if (pv.symbol(",") || pv.symbol("(") || pv.symbol(".") || pv.symbol("=") ||
            pv.symbol("<>") || pv.symbol("!=") || pv.symbol("<") || pv.symbol(">") ||
            pv.symbol("<=") || pv.symbol(">=") || pv.symbol("+") || pv.symbol("-") ||
            pv.symbol("*") || pv.symbol("/") || pv.symbol("||"))
          return false;
        if (pv.is("SELECT") || pv.is("DISTINCT") || pv.is("ALL") || pv.is("WHERE") ||
            pv.is("AND") || pv.is("OR") || pv.is("NOT") || pv.is("ON") || pv.is("BY") ||
            pv.is("SET") || pv.is("AS") || pv.is("FROM") || pv.is("JOIN") ||
            pv.is("INTO") || pv.is("TABLE") || pv.is("CASE") || pv.is("WHEN") ||
            pv.is("THEN") || pv.is("ELSE") || pv.is("UPDATE") || pv.is("GROUP") ||
            pv.is("ORDER") || pv.is("HAVING") || pv.is("VALUES"))
          return false;
        if (nx.symbol(",") || nx.symbol(")") || nx.symbol(";") || nx.symbol("=") ||
            nx.symbol("<>") || nx.symbol("!=") || nx.symbol("<") || nx.symbol(">") ||
            nx.symbol("<=") || nx.symbol(">=") || nx.symbol("+") || nx.symbol("-") ||
            nx.symbol("*") || nx.symbol("/"))
          return false;
        if (nx.is("FROM") || nx.is("WHERE") || nx.is("GROUP") || nx.is("ORDER") ||
            nx.is("HAVING") || nx.is("LIMIT") || nx.is("UNION") || nx.is("INTERSECT") ||
            nx.is("EXCEPT") || nx.is("AS") || nx.is("IN") || nx.is("IS") ||
            nx.is("LIKE") || nx.is("BETWEEN") || nx.is("AND") || nx.is("OR"))
          return false;
        return true;
      }();
      if (top() && !t.tableHint &&
          ((fromClauseWord(i) && state.kind != Kind::Delete) || directDeleteSource || t.is("WHERE") ||
           (t.is("GROUP") && next(i, "BY")) ||
           (t.is("ORDER") && next(i, "BY")) || t.is("HAVING") || t.is("WINDOW") ||
           t.is("LIMIT") || paginationOffset || t.is("FETCH") ||
           (pt.isFirebirdEngine && t.is("ROWS") &&
            (state.kind == Kind::Select || state.kind == Kind::Update || state.kind == Kind::Delete) &&
            (state.clause == Clause::From || state.clause == Clause::Where || state.clause == Clause::Order ||
             state.clause == Clause::Group || state.clause == Clause::Having || state.clause == Clause::Set)) ||
           ((state.kind == Kind::Select || (pt.isDb2Engine &&
             (state.kind == Kind::Update || state.kind == Kind::Delete ||
              state.kind == Kind::Insert || state.kind == Kind::Merge))) &&
             queryTailStart(i)) ||
           ((state.kind == Kind::Insert || state.kind == Kind::Select) && conflictStart(i)) ||
           t.is("RETURNING") || (pt.formatsSqlServerOutputClause && t.is("OUTPUT")) ||
           (t.is("VALUES") && (state.kind == Kind::Insert ||
                               (pt.formatsH2MergeReturning && state.kind == Kind::Merge))) ||
           (t.is("SET") && state.kind == Kind::Update) ||
           (style.breakBeforeSetOperator && (t.is("UNION") || t.is("INTERSECT") ||
            (t.is("EXCEPT") && !t.wildcardModifier))) || (t.is("ON") && state.join) ||
           (t.is("USING") && state.kind == Kind::Merge) ||
           (t.is("ON") && state.kind == Kind::Merge) ||
           (pt.formatsDb2MergeElseIgnore && state.kind == Kind::Merge && t.is("ELSE") && next(i, "IGNORE")) ||
           (t.is("WHEN") && state.kind == Kind::Merge))) {
        Clause clause = t.is("FROM") || directDeleteSource ? Clause::From
                        : t.is("WHERE")  ? Clause::Where
                        : t.is("HAVING") ? Clause::Having
                        : t.is("SET")    ? Clause::Set
                        : t.is("VALUES") ? Clause::Values
                        : t.is("RETURNING") || t.is("OUTPUT")
                            ? Clause::Returning
                        : t.is("ON")    ? Clause::Where
                        : t.is("GROUP") ? Clause::Group
                        : t.is("ORDER") ? Clause::Order
                                        : Clause::Other;
        const bool multiline =
            (clause == Clause::Values &&
             vertical(style.valuesRows, i, clauseEnd(i), state.base)) ||
            (clause == Clause::Set &&
             vertical(style.updateAssignments, i, clauseEnd(i), state.base)) ||
            (clause == Clause::Returning &&
             vertical(style.selectList, i, clauseEnd(i), state.base));
        startClause(i, clause, multiline);
        continue;
      }
      if (t.is("BETWEEN")) ++between[parens.size()];
      if (t.is("AND") && between[parens.size()]) --between[parens.size()];
      else if (style.breakBeforeBooleanOperators && (t.is("AND") || t.is("OR")) && (state.clause == Clause::Where || state.clause == Clause::Having))
        newLine((!blocks.empty() && blocks.back().kind == "CASE") ? blocks.back().base + (style.indentCaseBranches && style.caseWhenIndent != CaseWhenIndent::SameColumn ? 2 * style.indentWidth : style.indentWidth) : (top() ? state.base + style.continuationIndentWidth : currentBodyIndent()));
      if (style.columnLimit && (parens.empty() || (parens.back().kind != ParenKind::TypeModifier && !(parens.back().kind == ParenKind::Arguments && !parens.back().multiline))) &&
          out.column + width(t.raw, style.tabWidth) + 1 > style.columnLimit &&
          i && (tokens[i - 1].symbol(",") || t.is("AND") || (t.is("OR") && !tokens[i - 1].is("CREATE") && !tokens[i - 1].is("INSERT"))))
        newLine((!blocks.empty() && blocks.back().kind == "CASE" && (t.is("AND") || t.is("OR"))) ? blocks.back().base + (style.indentCaseBranches && style.caseWhenIndent != CaseWhenIndent::SameColumn ? 2 * style.indentWidth : style.indentWidth) : state.base + style.continuationIndentWidth);
      const bool ddlAssignment = ddlVertical && i < ddlListEnd && !ddlAssignmentSeen;
      const bool sqlAssignment = state.clause == Clause::Set && !state.assignmentSeen && !(style.indentCaseBranches && next(i, "CASE"));
      const bool alignAssignment = style.assignmentAlignment != AssignmentAlignment::None &&
          t.symbol("=") && top() && (ddlAssignment || sqlAssignment);
      if ((style.alignAliases && (t.is("AS") || t.projectionAlias) && state.clause == Clause::Select && top()) ||
          alignAssignment) {
        out.indent(indent);
        if (wantSpace(i))
          out.space();
        if (alignAssignment) {
          if (ddlAssignment) ddlAssignmentSeen = true;
          else state.assignmentSeen = true;
        }
        out.mark(state.group, alignAssignment ? assignmentValueWidth(i) : 0);
        out.raw(spelling(t));
      } else
        emit(i);
    }
    while (out.text.size() > out.commentEnd &&
           (out.text.back() == ' ' || out.text.back() == '\t' ||
            out.text.back() == '\r' || out.text.back() == '\n'))
      out.text.pop_back();
    out.align();
    if (style.finalNewline && !out.text.empty())
      out.raw(out.eol);
    return std::move(out.text);
  }
};

std::string formatLayoutTokens(Dialect dialect, const std::string &source,
                               const FormatStyle &style, FormatOptions options,
                               unsigned nesting, std::vector<FToken> &tokens,
                               bool syntaxSupported) {
  Layout layout(dialect, source, style, std::move(options), nesting, tokens,
                syntaxSupported);
  return layout.format();
}

} // namespace quesail::sql::compiler::cst_fmt_detail
