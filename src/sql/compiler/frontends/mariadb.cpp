#include "frontends_mysql.hpp"
#include "frontends_other.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <array>
namespace quesail::sql::compiler {
MariaDBParser::MariaDBParser(Compilation &c) : MySQLParser(c) {
  hooks_.ddl.sequenceOptions = +[](Parser &p, ModelDdl & a0, bool a1) { static_cast<MariaDBParser &>(p).sequenceOptions(a0, a1); };
  hooks_.query.tableRevision = +[](Parser &p, ModelTable &t, bool rowSource) { static_cast<MariaDBParser &>(p).tableRevision(t, rowSource); };
  hooks_.query.tableRevisionAfterAlias = +[](Parser &p, ModelTable &t, bool rowSource) { static_cast<MariaDBParser &>(p).tableRevision(t, rowSource); };
  hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const MariaDBParser &>(p).precedence(a0); };
  hooks_.ddl.allowsCreateOrReplace = +[](const Parser &, ObjectKind kind) -> bool {
    return kind == ObjectKind::Table || kind == ObjectKind::View || kind == ObjectKind::Sequence ||
           kind == ObjectKind::Database || kind == ObjectKind::Schema || kind == ObjectKind::Index;
  };
  hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view word) -> bool {
    const auto &m = static_cast<const MariaDBParser &>(p);
    return m.MySQLParser::contextualIdentifier(word) ||
           ((asciiUpper(word) == "ROW" || asciiUpper(word) == "FILTER" || asciiUpper(word) == "MATCH") && !m.at("(", 1));
  };
}
std::optional<ModelStatement> MariaDBParser::dialectStatement() {
  const bool mariadbExplainExt =
      (at("EXPLAIN") || at("DESCRIBE") || at("DESC")) && (at("EXTENDED", 1) || at("PARTITIONS", 1));
  const bool mariadbUserRole =
      (at("ALTER") && (at("DATABASE", 1) || at("SCHEMA", 1))) ||
      ((at("CREATE") || at("ALTER") || at("DROP")) &&
       (at("USER", 1) || at("ROLE", 1) || at("SERVER", 1) || at("EVENT", 1) ||
        (at("LOGFILE", 1) && at("GROUP", 2)) ||
        (at("CREATE") && at("OR", 1) && at("REPLACE", 2) && (at("USER", 3) || at("ROLE", 3) || at("SERVER", 3) || at("EVENT", 3)))));
  if (at("ALTER") && ((at("IGNORE", 1) && at("TABLE", 2)) ||
                      (at("ONLINE", 1) && (at("TABLE", 2) || (at("IGNORE", 2) && at("TABLE", 3))))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE")) {
    std::size_t off = (at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("TEMPORARY", off)) ++off;
    if (at("TABLE", off)) {
      std::size_t tblEnd = off + 1;
      if (at("IF", tblEnd) && at("NOT", tblEnd + 1) && at("EXISTS", tblEnd + 2)) tblEnd += 3;
      if (cursor_ + tblEnd < tokens_.size()) ++tblEnd;
      while (cursor_ + tblEnd + 1 < tokens_.size() && at(".", tblEnd)) tblEnd += 2;
      if (cursor_ + tblEnd < tokens_.size() && at("VALUES", tblEnd))
        return DialectAstParser::parseAdminDdl(*this);
      int pDepth = 0;
      bool sawCols = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("(", i)) { ++pDepth; sawCols = true; }
        else if (at(")", i) && pDepth > 0) --pDepth;
        else if ((sawCols && pDepth == 0 && (at("TRANSACTIONAL", i) || at("PAGE_CHECKSUM", i) ||
                  (at("WITH", i) && at("SYSTEM", i + 1) && at("VERSIONING", i + 2)) ||
                  (at("PARTITION", i) && at("BY", i + 1) && at("SYSTEM_TIME", i + 2)))) ||
                 (sawCols && pDepth == 1 && ((at("PERIOD", i) && at("FOR", i + 1)) ||
                                             (at("VECTOR", i) && at("INDEX", i + 1)))))
          return DialectAstParser::parseAdminDdl(*this);
        if (at("PARTITION", i) && cursor_ + i + 3 < tokens_.size() &&
            (tokens_[cursor_ + i + 1].kind == TokenKind::Word || tokens_[cursor_ + i + 1].kind == TokenKind::Identifier) &&
            at("DEFAULT", i + 2) && (at(")", i + 3) || at(",", i + 3)))
          return DialectAstParser::parseAdminDdl(*this);
        if (at("VALUES", i) && at("IN", i + 1) && at("(", i + 2)) {
          int vDepth = 1;
          for (std::size_t j = i + 3; vDepth > 0 && cursor_ + j < tokens_.size() && !at(";", j); ++j) {
            if (at("(", j)) ++vDepth;
            else if (at(")", j)) --vDepth;
            else if (vDepth == 1 && at("DEFAULT", j)) return DialectAstParser::parseAdminDdl(*this);
          }
        }
      }
    }
  }
  if (at("ALTER") && at("TABLE", 1)) {
    std::size_t tOff = 2;
    while (cursor_ + tOff + 1 < tokens_.size() && at(".", tOff + 1)) tOff += 2;
    ++tOff;
    if (cursor_ + tOff < tokens_.size()) {
      const auto w = asciiUpper(tokens_[cursor_ + tOff].value);
      if (w == ";" || w.empty() || w == "ENGINE" || w == "AUTO_INCREMENT" || w == "ROW_FORMAT" ||
          w == "CHARSET" || w == "COLLATE" || w == "UNION" || (w == "CHARACTER" && at("SET", tOff + 1)) ||
          (w == "DEFAULT" && (at("CHARACTER", tOff + 1) || at("CHARSET", tOff + 1) || at("COLLATE", tOff + 1))))
        return DialectAstParser::parseAdminDdl(*this);
    }
    if (cursor_ + tOff >= tokens_.size() || tokens_[cursor_ + tOff].kind == TokenKind::End || at(";", tOff))
      return DialectAstParser::parseAdminDdl(*this);
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("RENAME", i) && at("TO", i + 1)) {
        for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j); ++j)
          if (at(",", j)) return DialectAstParser::parseAdminDdl(*this);
      }
    }
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("PARTITION", i) && at("BY", i + 1)) ||
          ((at("ADD", i) || at("DROP", i)) &&
           ((at("SYSTEM", i + 1) && at("VERSIONING", i + 2)) ||
            (at("PERIOD", i + 1) && at("FOR", i + 2)))) ||
          ((at("ADD", i) || at("DROP", i) || at("REBUILD", i) || at("OPTIMIZE", i) || at("CHECK", i) || at("REPAIR", i) ||
            at("ANALYZE", i) || at("COALESCE", i) || at("REORGANIZE", i) || at("REMOVE", i) ||
            at("EXCHANGE", i) || at("DISCARD", i) || at("IMPORT", i) || at("TRUNCATE", i)) &&
           (at("PARTITION", i + 1) || at("PARTITIONS", i + 1) || at("PARTITIONING", i + 1))))
        return DialectAstParser::parseAdminDdl(*this);
      if (at("ADD", i)) {
        std::size_t k = i + 1;
        if (at("CONSTRAINT", k)) { k += 2; }
        if ((at("SPATIAL", k) || at("FULLTEXT", k) || at("UNIQUE", k) || at("PRIMARY", k) || at("FOREIGN", k)) &&
            (at("KEY", k + 1) || at("INDEX", k + 1)) &&
            at("IF", k + 2) && at("NOT", k + 3) && at("EXISTS", k + 4))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  if ((at("CREATE") || at("DROP"))) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    const bool aggregateFn = at("CREATE") && at("AGGREGATE", off) && at("FUNCTION", off + 1);
    if (at("PROCEDURE", off) || at("FUNCTION", off) || aggregateFn) {
      bool loadableUdf = false;
      for (std::size_t i = off + (aggregateFn ? 2 : 1); cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("SONAME", i)) { loadableUdf = true; break; }
      }
      if (!loadableUdf) return DialectAstParser::parseRoutineBlock(*this, false);
    }
  }
  if (at("SET") && (at("ROLE", 1) || (at("DEFAULT", 1) && at("ROLE", 2)))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  if (at("RESET") && (at("SLAVE", 1) || at("REPLICA", 1) || at("MASTER", 1) || at("QUERY", 1))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("LOAD") && (at("DATA", 1) || at("XML", 1))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectDataTransferStatement, current().range.begin);
    return DialectAstParser::parseDataTransfer(*this);
  }
  if (at("SET") && at("STATEMENT", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  if (at("SET") && (at("TRANSACTION", 1) ||
                    ((at("GLOBAL", 1) || at("SESSION", 1)) && at("TRANSACTION", 2)))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  if (at("EXECUTE") && at("IMMEDIATE", 1)) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectDynamicExecStatement, current().range.begin);
    return DialectAstParser::parseDynamicExec(*this);
  }
  if (at("ANALYZE") || at("OPTIMIZE") || at("KILL") ||
      ((at("CHECK") || at("REPAIR")) && (at("TABLE", 1) || at("VIEW", 1) ||
                                         at("NO_WRITE_TO_BINLOG", 1) || at("LOCAL", 1)))) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("FLUSH") || at("SHUTDOWN")) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectMaintenanceStatement, current().range.begin);
    return DialectAstParser::parseMaintenance(*this);
  }
  if (at("XA")) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectSessionStatement, current().range.begin);
    return DialectAstParser::parseSession(*this);
  }
  if (at("GRANT") || at("REVOKE")) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectGrantStatement, current().range.begin);
    return DialectAstParser::parseGrantRevoke(*this);
  }
  if (mariadbExplainExt) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectExplainStatement, current().range.begin);
    return DialectAstParser::parseDialectExplain(*this);
  }
  if (mariadbUserRole) {
    CstSpanGuard g(*this, cst::SyntaxKind::DialectAdminDdlStatement, current().range.begin);
    return DialectAstParser::parseAdminDdl(*this);
  }
  if (eat("USE")) {
    CstSpanGuard stmtGuard(*this, cst::SyntaxKind::UseSchemaStatement, previous().range.begin);
    ModelStatement statement;
    statement.kind = StatementKind::UseSchema;
    const auto database = referencedName(NameCompletionKind::Database);
    if (database.size() != 1) fail("MariaDB USE requires one database name");
    statement.useSchema = canon(database.front());
    return statement;
  }
  if (at("DROP") || at("ALTER") || at("CREATE")) {
    std::size_t off = 1;
    if (at("CREATE") && at("OR", off) && at("REPLACE", off + 1)) off += 2;
    while (at("TEMPORARY", off) || at("ONLINE", off) || at("IGNORE", off) ||
           at("UNIQUE", off) || at("FULLTEXT", off) || at("SPATIAL", off)) ++off;
    if (at("TABLE", off) || at("TABLES", off) || at("INDEX", off) || at("VIEW", off)) {
      int pDepth = 0;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("(", i)) ++pDepth;
        else if (at(")", i) && pDepth > 0) --pDepth;
        else if (pDepth == 0 &&
                 (at("NOWAIT", i) ||
                  (at("WAIT", i) && cursor_ + i + 1 < tokens_.size() &&
                   tokens_[cursor_ + i + 1].kind == TokenKind::Number)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  return MySQLParser::dialectStatement();
}
void MariaDBParser::tableRevision(ModelTable &table, bool rowSource) {
  if (context_.options.extension != SqlExtension::None && context_.options.extension != SqlExtension::MariaDbOracle) return;
  if (at("FOR") && at("PORTION", 1)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
    take(); // FOR
    take(); // PORTION
    expect("OF");
    (void)namePart();
    expect("FROM");
    const auto from = expression();
    requireScalar(from);
    expect("TO");
    const auto to = expression();
    requireScalar(to);
    table.sourceRange.end = previous().range.end;
    return;
  }
  if (!rowSource || !at("FOR") || !at("SYSTEM_TIME", 1)) return;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
  take(); // FOR
  take(); // SYSTEM_TIME
  if (eat("AS")) {
    expect("OF");
    (void)expression();
  } else if (eat("BETWEEN")) {
    (void)expression(precedence("AND") + 1);
    expect("AND");
    (void)expression();
  } else if (eat("FROM")) {
    (void)expression();
    expect("TO");
    (void)expression();
  } else if (eat("ALL")) {
    // FOR SYSTEM_TIME ALL
  } else {
    fail("MariaDB FOR SYSTEM_TIME requires AS OF, BETWEEN ... AND, FROM ... TO, or ALL");
  }
  table.sourceRange.end = previous().range.end;
}
Parser::DmlGrammar MariaDBParser::dmlGrammar() const {
  auto grammar = MySQLParser::dmlGrammar();
  grammar.returning = true;
  return grammar;
}
void MariaDBParser::pagination(ModelStatement &s) {
  MySQLParser::pagination(s);
  if (!s.limit && !s.offset && (at("OFFSET") || at("FETCH"))) {
    offsetFetch(s, false);
  }
}
void MariaDBParser::queryTail(ModelStatement &s) {
  if (at("PROCEDURE") && at("ANALYSE", 1)) {
    CstSpanGuard cstGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
    take(); // PROCEDURE
    take(); // ANALYSE
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    }
  }
  MySQLParser::queryTail(s);
}
int MariaDBParser::precedence(std::string_view op) const {
  // MariaDB's recursive predicate/boolean_test productions additionally allow
  // predicate chains and comparisons after truth tests; expression() enforces
  // those dialect-specific operand categories.
  return MySQLParser::precedence(op);
}
void MariaDBParser::sequenceOptions(ModelDdl &ddl, bool alter) {
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  using Kind = SequenceOptionKind;
  if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) != FeatureStatus::Available)
    fail("sequences require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);
  if (ddl.name.size() > 2)
    fail("MariaDB sequence names accept at most one database qualifier");
  const auto readType = [&] {
    if (ddl.mariaDbSequenceType) fail("duplicate MariaDB sequence type");
    if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbTypedSequences) != FeatureStatus::Available)
      fail("typed sequences require MariaDB 11.5 or later", DiagnosticCode::UnsupportedVersion);
    take();
    auto type = typeSpec();
    const auto base = asciiUpper(type.name.back());
    if (type.name.size() != 1 || type.isQuoted(0) || !type.arguments.empty() ||
        (base != "TINYINT" && base != "SMALLINT" && base != "MEDIUMINT" && base != "INT" &&
         base != "INTEGER" && base != "BIGINT") ||
         (!type.modifiers.empty() && type.modifiers != std::vector<std::string>{"UNSIGNED"} &&
          type.modifiers != std::vector<std::string>{"SIGNED"}))
      fail("a MariaDB sequence requires an unqualified integer type without a display width");
    if (type.modifiers.empty() && eat("SIGNED")) {
      type.modifiers.push_back("SIGNED");
      type.origin.end = previous().range.end;
    }
    ddl.mariaDbSequenceType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  };
  struct Option {
    std::string_view spelling, connector;
    Kind kind, group;
    bool value;
  };
  static constexpr Option options[]{
      {"START", "WITH", Kind::Start, Kind::Start, true},
      {"INCREMENT", "BY", Kind::Increment, Kind::Increment, true},
      {"MINVALUE", "", Kind::Minimum, Kind::Minimum, true},
      {"MAXVALUE", "", Kind::Maximum, Kind::Maximum, true},
      {"CACHE", "", Kind::Cache, Kind::Cache, true},
      {"CYCLE", "", Kind::Cycle, Kind::Cycle, false},
      {"NOMINVALUE", "", Kind::NoMinimum, Kind::Minimum, false},
      {"NOMAXVALUE", "", Kind::NoMaximum, Kind::Maximum, false},
      {"NOCACHE", "", Kind::NoCache, Kind::Cache, false},
      {"NOCYCLE", "", Kind::NoCycle, Kind::Cycle, false},
      {"RESTART", "WITH", Kind::Restart, Kind::Restart, true}};
  std::array<bool, static_cast<std::size_t>(Kind::Restart) + 1> seen{};
  while (true) {
    if (completionNameAhead()) {
      for (const auto &option : options)
        if (!seen[static_cast<std::size_t>(option.group)] && (alter || option.kind != Kind::Restart))
          nameCompletionProbe_->keywords.emplace_back(option.spelling);
      if (!ddl.mariaDbSequenceType && context_.options.mariaDbAtLeast(11, 5))
        nameCompletionProbe_->keywords.emplace_back("AS");
    }
    if (at("AS")) {
      readType();
      continue;
    }
    const bool spaced = eat("NO");
    const auto option = std::find_if(std::begin(options), std::end(options), [&](const auto &choice) {
      if (!spaced) return at(choice.spelling);
      return (choice.kind == Kind::NoMinimum || choice.kind == Kind::NoMaximum ||
              choice.kind == Kind::NoCycle) && at(choice.spelling.substr(2));
    });
    if (option == std::end(options)) {
      if (spaced) fail("expected MINVALUE, MAXVALUE or CYCLE after NO");
      break;
    }
    auto &used = seen[static_cast<std::size_t>(option->group)];
    if (used) fail("duplicate MariaDB sequence option");
    used = true;
    if (option->kind == Kind::Restart && !alter) fail("RESTART requires ALTER SEQUENCE");
    take();
    const bool connector = !option->connector.empty() && eat(option->connector);
    const bool equals = !connector && option->value && eat("=");
    const bool implicitRestart = option->kind == Kind::Restart && !connector && !equals &&
        current().kind != TokenKind::Number && !at("+") && !at("-");
    ddl.sequenceOptions.push_back({option->kind, option->value && !implicitRestart ? sequenceIntegerLiteral(true) : 0});
  }
  if (!alter && (at("ENGINE") || at("COMMENT"))) tableOptions(ddl);
  if (alter && !ddl.mariaDbSequenceType && ddl.sequenceOptions.empty())
    fail("ALTER SEQUENCE requires a type or sequence option");
}

ExprId MariaDBParser::specializedValue() {
  if (at("MATCH") && !at("(", 1)) {
    // Only treat unparenthesized MATCH as full-text search when followed by col[, col...] AGAINST (...).
    std::size_t look = 1;
    bool hasAgainst = false;
    auto isNameTok = [&](std::size_t off) {
      if (cursor_ + off >= tokens_.size()) return false;
      const auto k = tokens_[cursor_ + off].kind;
      return k == TokenKind::Word || k == TokenKind::Identifier;
    };
    while (isNameTok(look)) {
      ++look;
      while (at(".", look) && isNameTok(look + 1)) look += 2;
      if (at(",", look)) { ++look; continue; }
      if (at("AGAINST", look) && at("(", look + 1)) hasAgainst = true;
      break;
    }
    if (hasAgainst) {
    CstSpanGuard ftGuard(*this, cst::SyntaxKind::MySqlFullTextExpr, current().range.begin);
    const auto matchTok = take();
    std::vector<ExprId> operands;
    do {
      auto col = qualifiedName();
      if (col.size() > 3)
        fail("MATCH columns allow at most database and table qualifiers");
      const SourceRange range{col.front().range.begin, col.back().range.end};
      operands.push_back(node(ExprKind::Name, range, {}, std::move(col), {}));
    } while (eat(","));
    expect("AGAINST");
    expect("(");
    const auto term = expression(Parser::precedence("IN") + 1);
    requireScalar(term);
    operands.push_back(term);
    auto mode = MySqlFullTextMode::Default;
    if (eat("IN")) {
      if (eat("BOOLEAN")) {
        expect("MODE");
        mode = MySqlFullTextMode::Boolean;
      } else {
        expect("NATURAL");
        expect("LANGUAGE");
        expect("MODE");
        mode = MySqlFullTextMode::NaturalLanguage;
      }
    }
    if (mode != MySqlFullTextMode::Boolean && eat("WITH")) {
      expect("QUERY");
      expect("EXPANSION");
      mode = mode == MySqlFullTextMode::NaturalLanguage
          ? MySqlFullTextMode::NaturalLanguageExpansion
          : MySqlFullTextMode::QueryExpansion;
    }
    expect(")");
    auto result = makeExpr(ExprKind::Call, {matchTok.range.begin, previous().range.end}, {},
                {{"MATCH", false, matchTok.range}}, std::move(operands));
    result.mysqlMut().fullText = mode;
    return node(std::move(result));
    }
  }
  if ((at("COLUMN_GET") || at("COLUMN_CREATE") || at("COLUMN_ADD") || at("WITHIN")) && at("(", 1)) {
    CstSpanGuard fnGuard(*this, cst::SyntaxKind::FunctionCall, current().range.begin);
    const auto fn = take();
    CstSpanGuard argsGuard(*this, cst::SyntaxKind::ArgumentList, current().range.begin);
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) {
      do {
        args.push_back(expression());
        if (asciiUpper(fn.value) != "WITHIN" && eat("AS")) (void)typeSpec();
      } while (eat(","));
    }
    expect(")");
    return node(ExprKind::Call, {fn.range.begin, previous().range.end}, {},
                 {{asciiUpper(fn.value), false, fn.range}}, std::move(args));
  }
  const auto completionAt = [&](std::size_t ahead) {
    return nameCompletionProbe_ && cursor_ + ahead < tokens_.size() &&
        tokens_[cursor_ + ahead].range.begin == nameCompletionProbe_->offset;
  };
  const bool keywordForm = (at("NEXT") || at("PREVIOUS")) && (at("VALUE", 1) || completionAt(1));
  const bool callForm = (at("NEXTVAL") || at("LASTVAL") || at("SETVAL")) && at("(", 1);
  if (!keywordForm && !callForm) return MySQLParser::specializedValue();
  if (featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbSequences) !=
      FeatureStatus::Available)
    fail("sequence values require MariaDB 10.3 or later", DiagnosticCode::UnsupportedVersion);

  const auto first = take();
  auto operation = asciiUpper(first.value);
  if (keywordForm) {
    if (completionAt(0)) nameCompletionProbe_->keywords = {"VALUE FOR"};
    expect("VALUE");
    if (completionAt(0)) nameCompletionProbe_->keywords = {"FOR"};
    expect("FOR");
    operation += " VALUE FOR";
  } else {
    expect("(");
  }
  auto sequence = referencedName(NameCompletionKind::Sequence);
  if (sequence.size() > 2) fail("MariaDB sequence names accept at most one database qualifier");
  std::vector<ExprId> arguments;
  if (operation == "SETVAL") {
    expect(",");
    arguments.push_back(sequenceIntegerLiteral(true));
    if (eat(",")) {
      if (at("TRUE") || at("FALSE")) {
        const auto flag = take();
        arguments.push_back(node(ExprKind::Boolean, flag.range, asciiUpper(flag.value), {}, {}));
      } else {
        arguments.push_back(sequenceIntegerLiteral(false));
      }
    }
  }
  if (!keywordForm) expect(")");
  return node(ExprKind::SequenceValue, {first.range.begin, previous().range.end},
               std::move(operation), std::move(sequence), std::move(arguments));
}
} // namespace quesail::sql::compiler
