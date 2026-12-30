#include "frontends_mysql.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {
ModelStatement Parser::tiDbRecovery() {
  using Action = TiDbRecoveryAction;
  ModelStatement statement;
  statement.kind = StatementKind::TiDbRecovery;
  auto &command = statement.mutExt().tiDbRecovery.emplace();
  command.origin.begin = current().range.begin;
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::TiDbRecoveryStatement, command.origin.begin);
  const auto probe = [&]() -> NameCompletionProbe * {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset
        ? nameCompletionProbe_ : nullptr;
  };
  const auto offer = [&](std::initializer_list<std::string_view> choices) {
    if (auto *site = probe())
      for (const auto choice : choices) site->keywords.emplace_back(choice);
  };
  const auto jobNumber = [&]() {
    const auto origin = current().range;
    const auto job = ddlUnsignedInteger();
    if (job > static_cast<std::uint64_t>(INT64_MAX)) {
      context_.report(DiagnosticCode::ExpectedToken, origin, "TiDB recovery job number exceeds the signed 64-bit range");
      throw ParseFailure{};
    }
    return job;
  };
  const auto historicalName = [&](bool database) -> QualifiedName {
    if (auto *site = probe()) site->tiDbHistoricalName = command.action;
    QualifiedName name{namePart()};
    if (!database && eat(".")) {
      if (auto *site = probe()) site->tiDbHistoricalName = command.action;
      name.push_back(namePart());
    }
    return name;
  };
  if (eat("RECOVER")) {
    offer({"TABLE"});
    expect("TABLE");
    offer({"BY JOB"});
    if (eat("BY")) {
      command.action = Action::RecoverJob;
      offer({"JOB"});
      expect("JOB");
      if (auto *site = probe()) site->tiDbRecoveryDestination = true;
      command.job = jobNumber();
    } else {
      const auto raw = historicalName(false);
      command.historicalName = canon(raw);
      if (!raw.empty()) command.destinationOrigin = raw.back().range;
      if (current().kind == TokenKind::Number) command.job = jobNumber();
      if (at("TO")) fail("RECOVER TABLE keeps the original name. Use FLASHBACK TABLE to set a new name");
    }
  } else {
    expect("FLASHBACK");
    offer({"TABLE", "DATABASE", "SCHEMA"});
    if (at("CLUSTER"))
      fail("TiDB cluster point-in-time flashback requires server-side planning", DiagnosticCode::UnsupportedSyntax);
    if (eat("DATABASE") || eat("SCHEMA"))
      command.action = Action::FlashbackDatabase;
    else {
      expect("TABLE");
      command.action = Action::FlashbackTable;
    }
    const auto raw = historicalName(command.action == Action::FlashbackDatabase);
    command.historicalName = canon(raw);
    if (!raw.empty()) command.destinationOrigin = raw.back().range;
    offer({"TO"});
    if (at(",") || (at("TO") && (at("TSO", 1) || at("TIMESTAMP", 1)) &&
        (tokens_[cursor_ + 2].kind == TokenKind::String || tokens_[cursor_ + 2].kind == TokenKind::Number)))
      fail("TiDB point-in-time flashback requires server-side planning", DiagnosticCode::UnsupportedSyntax);
    if (eat("TO")) {
      if (auto *site = probe()) site->tiDbRecoveryDestination = true;
      const auto rawNew = namePart();
      command.newName = canon(rawNew);
      command.destinationOrigin = rawNew.range;
      if (at(".")) fail("a TiDB recovery destination is an unqualified name");
    }
  }
  command.origin.end = previous().range.end;
  return statement;
}

bool TiDBParser::nameToken() const {
  if (current().kind==TokenKind::Word && (at("SSL") || at("REQUIRE"))) return false;
  return MySQLParser::nameToken();
}
void TiDBParser::validateColumnType(const BasicTypeSpec<std::vector<std::string>> &type) {
  // TiDB Type is a closed union of NumericType, StringType and DateAndTimeType;
  // PostgreSQL-style user-defined/qualified/quoted type names are not allowed.
  static const std::unordered_set<std::string> names{
      "TINYINT","SMALLINT","MEDIUMINT","MIDDLEINT","INT","INT1","INT2","INT3","INT4","INT8","INTEGER","BIGINT",
      "BOOL","BOOLEAN","DECIMAL","NUMERIC","FIXED","FLOAT","REAL","DOUBLE","FLOAT4","FLOAT8","BIT",
      "CHARACTER","CHAR","NCHAR","NATIONAL","VARCHAR","VARCHARACTER","NVARCHAR","BINARY","VARBINARY",
      "TINYBLOB","BLOB","MEDIUMBLOB","LONGBLOB","TINYTEXT","TEXT","MEDIUMTEXT","LONGTEXT","ENUM","SET","JSON","LONG","VECTOR",
      "DATE","DATETIME","TIMESTAMP","TIME","YEAR","SQL_TSI_YEAR"};
  if (type.name.size()!=1 || type.isQuoted(0) ||
      !names.count(asciiUpper(type.name.front())))
    fail("expected a built-in TiDB column type");
  const auto base=asciiUpper(type.name.front());
  if (base=="NATIONAL")
    fail("multiword TiDB NATIONAL character types require a dedicated prefix model",DiagnosticCode::UnsupportedSyntax);
  const bool varying=std::find(type.modifiers.begin(),type.modifiers.end(),"VARYING")!=type.modifiers.end();
  if (type.arguments.empty() && (base=="VARCHAR" || base=="VARCHARACTER" || base=="NVARCHAR" ||
      base=="VARBINARY" || ((base=="CHAR" || base=="CHARACTER") && varying)))
    fail("this TiDB character/binary column type requires a length");
  if ((base=="ENUM" || base=="SET") && (type.arguments.empty() ||
      std::any_of(type.arguments.begin(),type.arguments.end(),[](const auto &argument){return argument.kind!=TokenKind::String;})))
    fail("TiDB ENUM/SET require a nonempty list of string literals");
  if (base=="ENUM" || base=="SET") return;
  static constexpr std::array<std::string_view, 11> noArguments{{"BOOL","BOOLEAN","DATE","JSON","LONG","LONGBLOB","LONGTEXT","MEDIUMBLOB","MEDIUMTEXT","TINYBLOB","TINYTEXT"}};
  static_assert(quesail::sql::compiler::isSortedWords(noArguments));
  static constexpr std::array<std::string_view, 8> precisionScale{{"DECIMAL","DOUBLE","FIXED","FLOAT","FLOAT4","FLOAT8","NUMERIC","REAL"}};
  static_assert(quesail::sql::compiler::isSortedWords(precisionScale));
  const auto maximum=quesail::sql::compiler::containsSortedWord(noArguments, base)?0u:quesail::sql::compiler::containsSortedWord(precisionScale, base)?2u:1u;
  if (type.arguments.size()>maximum)
    fail("too many TiDB column type arguments");
  for (const auto &argument:type.arguments)
    if (argument.kind!=TokenKind::Number || argument.value.empty() ||
        argument.value.find_first_not_of("0123456789")!=std::string::npos)
      fail("TiDB column lengths/precision require unsigned integer tokens");
  if ((base=="DOUBLE" || base=="REAL" || base=="FLOAT8") && type.arguments.size()==1)
    fail("TiDB double-precision column types require either zero or two arguments in the default parser profile");
}
Parser::DdlGrammar TiDBParser::ddlGrammar() const {
  auto grammar = MySQLParser::ddlGrammar();
  grammar.tidb = true;
  return grammar;
}

bool TiDBParser::contextualIdentifier(std::string_view word) const {
  return MySQLParser::contextualIdentifier(word) || asciiUpper(word) == "FIRST";
}

bool TiDBParser::customAliasBoundary() const {
  return at("TABLESAMPLE");
}

void TiDBParser::customIndexTail(ModelDdl &) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  while (eat("PRE_SPLIT_REGIONS") || eat("SECONDARY_ENGINE_ATTRIBUTE")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (previous().value.size() == 26 || asciiUpper(previous().value) == "SECONDARY_ENGINE_ATTRIBUTE") {
      eat("=");
      if (current().kind == TokenKind::String) take();
      else (void)namePart();
      continue;
    }
    eat("=");
    if (eat("AUTO")) continue;
    if (at("(")) {
      skipBalancedParens();
    } else if (current().kind == TokenKind::Number) {
      take();
    } else {
      fail("expected AUTO, numeric count, or parenthesized split range after PRE_SPLIT_REGIONS");
    }
  }
}

bool TiDBParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || !at("<")) return false;
  if (asciiUpper(type.name.front()) != "VECTOR") return false;
  take();
  (void)namePart();
  expect(">");
  if (eat("(")) {
    if (current().kind == TokenKind::Number) {
      const auto tok = take();
      type.arguments.push_back({tok.kind, tok.value});
    }
    expect(")");
  }
  if (cstRecorder_ && previous().range.end > type.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, {type.origin.begin, previous().range.end});
  return true;
}

std::optional<ModelStatement> TiDBParser::dialectStatement() {
  if (at("EXPLAIN") && at("EXPLORE", 1))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("CREATE") || at("DROP")) && at("STATISTICS", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ANALYZE") && (at("TABLE", 1) || ((at("LOCAL", 1) || at("NO_WRITE_TO_BINLOG", 1) || at("INCREMENTAL", 1)) && at("TABLE", 2))))
    return DialectAstParser::parseMaintenance(*this);
  if (at("LOAD") && (at("DATA", 1) || at("STATS", 1)))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("FLUSH"))
    return DialectAstParser::parseMaintenance(*this);
  if (at("ADMIN") && !(at("SHOW", 1) && at("DDL", 2)))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("USER", 1) || (at("MASKING", 1) && at("POLICY", 2)) ||
       (at("MATERIALIZED", 1) && at("VIEW", 2) && at("LOG", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE") && (at("VECTOR", 1) || at("COLUMNAR", 1)) && at("INDEX", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("DROP") && at("STATS", 1))
    return DialectAstParser::parseMaintenance(*this);
  if (at("ALTER") && (at("RANGE", 1) || at("INSTANCE", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("BACKUP") || at("RESTORE"))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("KILL"))
    return DialectAstParser::parseSession(*this);
  if (at("SET") && at("BINDING", 1))
    return DialectAstParser::parseSession(*this);
  if ((at("CREATE") || at("DROP")) &&
      (at("BINDING", 1) || ((at("GLOBAL", 1) || at("SESSION", 1)) && at("BINDING", 2))))
    return DialectAstParser::parseSession(*this);
  if (at("SPLIT") && (at("TABLE", 1) || (at("REGION", 1) && at("FOR", 2) && at("TABLE", 3))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      ((at("PLACEMENT", 1) && at("POLICY", 2)) || (at("RESOURCE", 1) && at("GROUP", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("DATABASE", 1) || at("SCHEMA", 1))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("TIFLASH", i) || at("PLACEMENT", i) || at("CHARSET", i) || at("CHARACTER", i) || at("COLLATE", i) ||
          (at("READ", i) && at("ONLY", i + 1)) || at("ENCRYPTION", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("ALTER") && at("SEQUENCE", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (((at("CREATE") && (at("INDEX", 1) || (at("UNIQUE", 1) && at("INDEX", 2)))) ||
       (at("DROP") && at("INDEX", 1)))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("ALGORITHM", i) || at("LOCK", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("SET") && at("CONFIG", 1))
    return DialectAstParser::parseSession(*this);
  if ((at("CREATE") || at("DROP")) && at("ROLE", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("SET") && at("ROLE", 1))
    return DialectAstParser::parseSession(*this);
  if (at("EXPLAIN")) {
    std::size_t off = 1;
    if (at("ANALYZE", off)) ++off;
    if (at("FORMAT", off) && at("=", off + 1) && cursor_ + off + 2 < tokens_.size()) off += 3;
    if (at("ALTER", 1) || (cursor_ + off < tokens_.size() && tokens_[cursor_ + off].kind == TokenKind::String))
      return DialectAstParser::parseDialectExplain(*this);
  }
  if (at("PURGE") && at("BACKUP", 1))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) && at("MATERIALIZED", 1) && at("VIEW", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && at("TABLE", 1)) {
    bool hasForbiddenSpatial = false;
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("FULLTEXT", i) || at("SPATIAL", i) || at("POINT", i) || at("GEOMETRY", i)) {
        hasForbiddenSpatial = true;
        break;
      }
    }
    if (!hasForbiddenSpatial) for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("AFFINITY_POLICY", i) || at("AFFINITY", i) || at("PLACEMENT", i) || at("TIFLASH", i) ||
          at("COMPACT", i) || at("SPLIT", i) || at("CACHE", i) || at("NOCACHE", i) ||
          ((at("REPAIR", i) || at("CHECK", i) || at("ANALYZE", i) || at("OPTIMIZE", i) || at("REBUILD", i) || at("TRUNCATE", i)) &&
           at("PARTITION", i + 1)) ||
          ((at("FIRST", i) || at("LAST", i)) && at("PARTITION", i + 1)) ||
          (at("MERGE", i) && at("FIRST", i + 1) && at("PARTITION", i + 2)) ||
          ((at("DISCARD", i) || at("IMPORT", i)) && (at("PARTITION", i + 1) || at("TABLESPACE", i + 1))) ||
          (at("ORDER", i) && at("BY", i + 1)) ||
          (at("CONVERT", i) && at("TO", i + 1)) ||
          ((at("REORGANIZE", i) || at("COALESCE", i)) && at("PARTITION", i + 1)) ||
          (at("REMOVE", i) && at("PARTITIONING", i + 1)) ||
          (at("PARTITION", i) && at("BY", i + 1)) ||
          (at("PARTITION", i) && cursor_ + i + 2 < tokens_.size() && at("ATTRIBUTES", i + 2)) ||
          ((at("WITH", i) || at("WITHOUT", i)) && at("VALIDATION", i + 1)) ||
          (at("READ", i) && (at("WRITE", i + 1) || at("ONLY", i + 1))) ||
          at("STATS_OPTIONS", i) || at("STATS_SAMPLE_PAGES", i) || at("STATS_PERSISTENT", i) ||
          at("ENCRYPTION", i) ||
          at("SECONDARY_LOAD", i) || at("SECONDARY_UNLOAD", i) ||
          at("AUTO_RANDOM_BASE", i) ||
          (at("FORCE", i) && at("AUTO_RANDOM_BASE", i + 1)) ||
          at("PRE_SPLIT_REGIONS", i) ||
          ((at("ENABLE", i) || at("DISABLE", i)) && at("MASKING", i + 1) && at("POLICY", i + 2)) ||
          ((at("ADD", i) || at("DROP", i)) && at("PARTITION", i + 1)) ||
          (at("ADD", i) && ((at("COLUMN", i + 1) && at("(", i + 2) && at("CONSTRAINT", i + 3)) || (at("(", i + 1) && at("CONSTRAINT", i + 2)))) ||
          (at("ALTER", i) && (at("CHECK", i + 1) || at("CONSTRAINT", i + 1))) ||
          (at("DROP", i) && at("CHECK", i + 1)) ||
          (at("ADD", i) && at("VECTOR", i + 1) && at("INDEX", i + 2)) ||
          (at("GENERATED", i) && at("ALWAYS", i + 1) && at("AS", i + 2) && at("ROW", i + 3)) ||
          at("STATS_AUTO_RECALC", i) ||
          at("ATTRIBUTES", i) ||
          (at("DROP", i) && at("FOREIGN", i + 1) && at("KEY", i + 2)) ||
          (at("RENAME", i) && at("=", i + 1)) ||
          (at("DROP", i) && at("PARTITION", i + 1) && at("IF", i + 2) && at("EXISTS", i + 3)) ||
          (at("ENGINE", i) && ((at("=", i + 1) && cursor_ + i + 2 < tokens_.size() &&
                                tokens_[cursor_ + i + 2].kind == TokenKind::String) ||
                               (cursor_ + i + 1 < tokens_.size() &&
                                tokens_[cursor_ + i + 1].kind == TokenKind::String))) ||
          (at("COLUMNAR", i) && at("INDEX", i + 1)) ||
          (at("COMPRESSION", i) && (at("=", i + 1) || (cursor_ + i + 1 < tokens_.size() &&
                                    (tokens_[cursor_ + i + 1].kind == TokenKind::String ||
                                     tokens_[cursor_ + i + 1].kind == TokenKind::Identifier)))) ||
          (at("FORCE", i) && at("AUTO_INCREMENT", i + 1)) ||
          (at("AUTO_INCREMENT", i) && (at("=", i + 1) || (cursor_ + i + 1 < tokens_.size() &&
                                       tokens_[cursor_ + i + 1].kind == TokenKind::Number))) ||
          (at("STORAGE", i) && (at("DISK", i + 1) || at("MEMORY", i + 1))) ||
          at("COLUMN_FORMAT", i) ||
          (at("NATIONAL", i) && at("VARCHARACTER", i + 1)) ||
          (at(",", i) && at("ENGINE", i + 1)) ||
          at("SECONDARY_ENGINE_ATTRIBUTE", i))
        return DialectAstParser::parseAdminDdl(*this);
      if (at("ADD", i) && at("PARTITION", i + 1)) {
        for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j); ++j) {
          if (at("COMMENT", j) || at("ATTRIBUTES", j)) return DialectAstParser::parseAdminDdl(*this);
          if (at("VALUES", j) && at("IN", j + 1) && at("(", j + 2)) {
            int depth = 1;
            for (std::size_t k = j + 3; depth > 0 && cursor_ + k < tokens_.size() && !at(";", k); ++k) {
              if (at("(", k)) ++depth;
              else if (at(")", k)) --depth;
              else if (depth == 1 && at("DEFAULT", k)) return DialectAstParser::parseAdminDdl(*this);
            }
          }
        }
      }
    }
  }
  if (at("CREATE") && (at("TABLE", 1) || (at("TEMPORARY", 1) && at("TABLE", 2)) || (at("TEMP", 1) && at("TABLE", 2)))) {
    bool hasForbiddenSpatial = false;
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("FULLTEXT", i) || at("SPATIAL", i) || at("POINT", i) || at("GEOMETRY", i)) {
        hasForbiddenSpatial = true;
        break;
      }
    }
    if (!hasForbiddenSpatial) for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("SECONDARY_ENGINE_ATTRIBUTE", i) ||
          (at("VECTOR", i) && at("INDEX", i + 1)) ||
          (at("NATIONAL", i) && (at("CHAR", i + 1) || at("CHARACTER", i + 1) || at("VARCHAR", i + 1) || at("VARCHARACTER", i + 1))) ||
          ((at("REPLACE", i) || at("IGNORE", i)) && at("AS", i + 1) && (at("SELECT", i + 2) || at("(", i + 2))) ||
          ((at("INDEX", i) || at("KEY", i)) && cursor_ + i + 2 < tokens_.size() && (at("TYPE", i + 2) || at("USING", i + 2))) ||
          (at("AS", i) && at("ROW", i + 1) && (at("START", i + 2) || at("END", i + 2))) ||
          (at("PARTITION", i) && at("BY", i + 1) && at("SYSTEM_TIME", i + 2)) ||
          (at("LONG", i) && (at("VARCHAR", i + 1) || at("VARBINARY", i + 1) ||
                             at("VARCHARACTER", i + 1) || (at("CHAR", i + 1) && at("VARYING", i + 2)))) ||
          at("STATS_AUTO_RECALC", i) || at("STATS_PERSISTENT", i) || at("STATS_SAMPLE_PAGES", i) ||
          at("ATTRIBUTES", i) ||
          (at("SERIAL", i) && at("DEFAULT", i + 1) && at("VALUE", i + 2)) ||
          (at("NCHAR", i) && (at("VARYING", i + 1) || at("VARCHARACTER", i + 1) || at("VARCHAR", i + 1))) ||
          ((at("KEY", i) || at("UNIQUE", i)) && (at("GLOBAL", i + 1) || at("LOCAL", i + 1))) ||
          (at("(", i) && at("LIKE", i + 1)) ||
          (at("DEFAULT", i) && [&] {
            for (std::size_t j = i + 1; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j) {
              if (at("CONVERT", j) && at("(", j + 1)) return true;
              if (at(",", j) && cursor_ + j + 1 < tokens_.size() && tokens_[cursor_ + j + 1].kind == TokenKind::Word) break;
            }
            return false;
          }()) ||
          (at("COLUMNAR", i) && at("INDEX", i + 1)) ||
          (at("MATCH", i) && (at("SIMPLE", i + 1) || at("PARTIAL", i + 1) || at("FULL", i + 1))) ||
          (at("CHECK", i) && at("(", i + 1) && [&] {
            int d = 1;
            std::size_t j = i + 2;
            while (d > 0 && cursor_ + j < tokens_.size() && !at(";", j)) {
              if (at("(", j)) ++d;
              else if (at(")", j)) --d;
              ++j;
            }
            return cursor_ + j < tokens_.size() && (at("ENFORCED", j) || (at("NOT", j) && at("ENFORCED", j + 1)));
          }()) ||
          (at("PARTITION", i) && at("BY", i + 1) && [&] {
            for (std::size_t j = i + 2; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j)
              if (at("PLACEMENT", j) && at("POLICY", j + 1)) return true;
            return false;
          }()) ||
          (at("TYPE", i) && (at("BTREE", i + 1) || at("HASH", i + 1))) ||
          (at("UUID", i) && !at("(", i + 1) && i >= 3))
        return DialectAstParser::parseAdminDdl(*this);
      if (at("YEAR", i) || at("SQL_TSI_YEAR", i)) {
        std::size_t j = i + 1;
        if (at("(", j)) {
          int depth = 1;
          ++j;
          while (depth > 0 && cursor_ + j < tokens_.size() && !at(";", j)) {
            if (at("(", j)) ++depth;
            else if (at(")", j)) --depth;
            ++j;
          }
        }
        if (cursor_ + j < tokens_.size() && (at("UNSIGNED", j) || at("SIGNED", j) || at("ZEROFILL", j)))
          return DialectAstParser::parseAdminDdl(*this);
      }
      if (at("PRIMARY", i) && at("KEY", i + 1)) {
        std::size_t j = i + 2;
        if (at("(", j)) {
          int depth = 1;
          ++j;
          while (depth > 0 && cursor_ + j < tokens_.size() && !at(";", j)) {
            if (at("(", j)) ++depth;
            else if (at(")", j)) --depth;
            ++j;
          }
          if (cursor_ + j < tokens_.size() && at("USING", j))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
      if (at("PARTITION", i) && at("BY", i + 1) && at("RANGE", i + 2)) {
        int depth = 0;
        for (std::size_t j = i + 3; cursor_ + j < tokens_.size() && !at(";", j); ++j) {
          if (at("(", j)) ++depth;
          else if (at(")", j) && depth > 0) --depth;
          else if (depth == 0 && at("INTERVAL", j)) return DialectAstParser::parseAdminDdl(*this);
        }
      }
      if (at("PARTITION", i) && cursor_ + i + 3 < tokens_.size() &&
          (tokens_[cursor_ + i + 1].kind == TokenKind::Word || tokens_[cursor_ + i + 1].kind == TokenKind::Identifier) &&
          at("DEFAULT", i + 2) && (at(")", i + 3) || at(",", i + 3)))
        return DialectAstParser::parseAdminDdl(*this);
      if (at("VALUES", i) && at("IN", i + 1) && at("(", i + 2)) {
        int depth = 1;
        for (std::size_t j = i + 3; depth > 0 && cursor_ + j < tokens_.size() && !at(";", j); ++j) {
          if (at("(", j)) ++depth;
          else if (at(")", j)) --depth;
          else if (depth == 1 && at("DEFAULT", j)) return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
  }
  if (at("SHOW")) {
    const std::size_t off = (at("GLOBAL", 1) || at("SESSION", 1)) ? 2 : 1;
    const bool tiDbShow =
        (at("TRAFFIC", 1) && at("JOBS", 2)) ||
        at("PLACEMENT", 1) || at("AFFINITY", 1) ||
        at("STATS_META", 1) || at("STATS_HEALTHY", 1) || at("STATS_HISTOGRAMS", 1) ||
        at("STATS_BUCKETS", 1) || at("STATS_TOPN", 1) || at("STATS_LOCKED", 1) ||
        at("BINDINGS", off) || at("CONFIG", 1) ||
        ((at("DRAINER", 1) || at("PUMP", 1)) && at("STATUS", 2)) ||
        at("BACKUPS", 1) || at("BACKUP", 1) || at("RESTORES", 1) ||
        (at("IMPORT", 1) && at("JOBS", 2)) ||
        (at("ANALYZE", 1) && at("STATUS", 2)) ||
        (at("MASKING", 1) && at("POLICIES", 2)) ||
        at("BUILTINS", 1) || at("STATS_EXTENDED", 1) ||
        at("BR", 1) ||
        at("BINDING_CACHE", 1) ||
        at("COLUMN_STATS_USAGE", 1) ||
        at("HISTOGRAMS_IN_FLIGHT", 1) ||
        (at("MATERIALIZED", 1) && (at("VIEW", 2) || at("VIEWS", 2))) ||
        (at("CREATE", 1) && ((at("PLACEMENT", 2) && at("POLICY", 3)) ||
                             (at("MATERIALIZED", 2) && at("VIEW", 3)))) ||
        at("SESSION_STATES", 1) ||
        at("STORAGE_CLASS", 1) ||
        at("REGIONS", 1);
    if (tiDbShow) return DialectAstParser::parseSession(*this);
    if (at("TABLE", 1)) {
      std::size_t i = 2;
      while (cursor_ + i + 1 < tokens_.size() && at(".", i + 1)) i += 2;
      ++i;
      if (at("PARTITION", i) && at("(", i + 1)) {
        int depth = 1;
        i += 2;
        while (depth > 0 && cursor_ + i < tokens_.size() && !at(";", i)) {
          if (at("(", i)) ++depth;
          else if (at(")", i)) --depth;
          ++i;
        }
      }
      if (cursor_ + i < tokens_.size() && (at("REGIONS", i) || at("NEXT_ROW_ID", i) || at("DISTRIBUTIONS", i)))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (at("SELECT") || at("WITH")) {
    bool hasForbiddenSpatial = false;
    bool hasCastArray = false;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("POINT", i) || at("GEOMETRY", i) || at("LINESTRING", i) || at("POLYGON", i))
        hasForbiddenSpatial = true;
      if (at("ARRAY", i) && at(")", i + 1)) hasCastArray = true;
    }
    if (hasCastArray && !hasForbiddenSpatial) {
      for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if ((at("CAST", i) || at("JSON_SUM_CRC32", i)) && at("(", i + 1)) return DialectAstParser::parseSession(*this);
    }
    if (!hasForbiddenSpatial) {
      for (std::size_t i = 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
        if (at("CAST", i) && at("(", i + 1)) {
          int d = 1;
          for (std::size_t j = i + 2; d > 0 && cursor_ + j < tokens_.size() && !at(";", j); ++j) {
            if (at("(", j)) ++d;
            else if (at(")", j)) --d;
            else if (at("CHARSET", j) || (at("CHARACTER", j) && at("SET", j + 1)))
              return DialectAstParser::parseSession(*this);
          }
        }
      }
    }
  }
  if (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("LOCK") || at("UNLOCK")) && (at("TABLE", 1) || at("TABLES", 1)))
    return DialectAstParser::parseSession(*this);
  if (at("SET")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at(",", i) && (at("NAMES", i + 1) || at("CHARSET", i + 1)))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (!nameCompletionProbe_ && (at("DELETE") || at("UPDATE"))) {
    int pDepth = 0;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pDepth;
      else if (at(")", i) && pDepth > 0) --pDepth;
      else if (pDepth == 0 && at("RETURNING", i))
        return at("DELETE") ? DialectAstParser::parseDialectDelete(*this)
                            : DialectAstParser::parseExtendedUpdate(*this);
    }
  }
  if (!nameCompletionProbe_ && at("INSERT")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at(":=", i))
        return DialectAstParser::parseExtendedInsert(*this);
    }
  }
  if (at("SET") && at("RESOURCE", 1) && at("GROUP", 2))
    return DialectAstParser::parseSession(*this);
  return MySQLParser::dialectStatement();
}

bool TiDBParser::customTableOption(ModelDdl &) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  if (eat("SPLIT")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (eat("INDEX")) (void)namePart();
    else if (at("PRIMARY") && at("KEY", 1)) { take(); take(); }
    expect("BETWEEN");
    skipBalancedParens();
    expect("AND");
    skipBalancedParens();
    expect("REGIONS");
    if (current().kind != TokenKind::Number) fail("expected region count");
    take();
    return true;
  }
  if (eat("AFFINITY_POLICY") || eat("AFFINITY")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    eat("=");
    if (current().kind == TokenKind::String) take();
    else (void)namePart();
    return true;
  }
  if (eat("PLACEMENT")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    expect("POLICY");
    eat("=");
    (void)namePart();
    return true;
  }
  if (eat("TIFLASH")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    expect("REPLICA");
    if (current().kind != TokenKind::Number) fail("expected TiFlash replica count");
    take();
    if (eat("LOCATION")) {
      expect("LABELS");
      while (current().kind == TokenKind::String) {
        take();
        if (!eat(",")) break;
      }
    }
    return true;
  }
  if (eat("SECONDARY_ENGINE_ATTRIBUTE") || eat("SEQUENCE") || eat("IETF_QUOTES") ||
      eat("TRANSACTIONAL") || eat("PAGE_COMPRESSION_LEVEL") || eat("PAGE_COMPRESSED") ||
      eat("PAGE_CHECKSUM") || eat("STATS_AUTO_RECALC") || eat("STATS_SAMPLE_PAGES") ||
      eat("STATS_PERSISTENT") || eat("ENCRYPTION")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    eat("=");
    if (current().kind == TokenKind::String || current().kind == TokenKind::Number) take();
    else (void)namePart();
    return true;
  }
  return false;
}

ModelStatement TiDBParser::inspectionStatement() {
  const auto adminBegin = current().range.begin;
  if (!eat("ADMIN")) {
    auto result = MySQLParser::inspectionStatement();
    if (result.inspection && result.inspection->kind == InspectionKind::Describe && result.inspection->pattern)
      fail("TiDB table inspection expects a column identifier");
    return result;
  }
  if (!eat("SHOW") || !eat("DDL"))
    fail("only ADMIN SHOW DDL and ADMIN SHOW DDL JOBS are covered",
         DiagnosticCode::UnsupportedSyntax);
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::InspectStatement, adminBegin);
  ModelStatement statement;
  statement.kind = StatementKind::Inspect;
  auto &inspection = statement.inspection.emplace();
  inspection.kind = InspectionKind::DdlStatus;
  if (eat("JOBS")) {
    inspection.kind = InspectionKind::DdlJobs;
    if (current().kind == TokenKind::Number) {
      inspection.jobCount = ddlUnsignedInteger();
      if (*inspection.jobCount > static_cast<std::uint64_t>(INT64_MAX))
        fail("DDL JOBS count exceeds the signed 64-bit range",
             DiagnosticCode::InvalidQueryShape);
    }
    if (eat("WHERE")) {
      statement.where = expression();
      requireScalar(statement.where);
    }
  } else if (at("JOB")) {
    fail("ADMIN SHOW DDL JOB QUERIES is not covered", DiagnosticCode::UnsupportedSyntax);
  }
  return statement;
}

ModelStatement TiDBParser::triggerStatement() {
  fail("TiDB does not support triggers", DiagnosticCode::UnsupportedSyntax);
}

void TiDBParser::pagination(ModelStatement &s) {
  MySQLParser::pagination(s);
  if (!s.limit && eat("FETCH")) {
    CstSpanGuard limGuard(*this, cst::SyntaxKind::LimitClause, previous().range.begin);
    if (!eat("FIRST")) expect("NEXT");
    if (!at("ROW") && !at("ROWS")) {
      s.limit = expression();
      requireScalar(s.limit);
    } else {
      const auto tok = previous();
      s.limit = node(ExprKind::Number, tok.range, "1", {}, {});
    }
    if (!eat("ROW")) expect("ROWS");
    expect("ONLY");
    s.limitSyntax = LimitSyntax::Fetch;
  }
}

ExprId TiDBParser::specializedValue() {
  if (at("NEXT") && at("VALUE", 1) && at("FOR", 2)) {
    const auto begin = take().range.begin;
    expect("VALUE");
    expect("FOR");
    auto sequence = referencedName(NameCompletionKind::Sequence);
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::SequenceValueExpr, {begin, previous().range.end});
    return node(ExprKind::SequenceValue, {begin, previous().range.end}, "NEXT VALUE FOR",
                 std::move(sequence), {});
  }
  if (at("JSON_OBJECTAGG") && at("(", 1)) {
    bool hasAll = at("ALL", 2);
    if (!hasAll) {
      int depth = 1;
      for (std::size_t i = 2; depth > 0 && cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("(", i)) ++depth;
        else if (at(")", i)) --depth;
        else if (depth == 1 && at(",", i) && at("ALL", i + 1)) { hasAll = true; break; }
      }
    }
    if (hasAll) {
      const auto tok = take();
      expect("(");
      (void)eat("ALL");
      const auto key = expression();
      expect(",");
      (void)eat("ALL");
      const auto val = expression();
      expect(")");
      if (cstRecorder_ && previous().range.end > tok.range.begin)
        cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall, {tok.range.begin, previous().range.end});
      return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{"JSON_OBJECTAGG", false, tok.range}}, {key, val});
    }
  }
  return MySQLParser::specializedValue();
}
} // namespace quesail::sql::compiler
