#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
ModelTable Parser::defaultDialectRowSource() {
  fail("unsupported dialect row source", DiagnosticCode::UnsupportedSyntax);
}

RelationId Parser::relation(ModelStatement &s, ModelRelation r) {
  if (syntaxNodes_ + astExprCount() + astQueryCount() >=
      context_.options.limits.nodes)
    fail("relation node limit exceeded", DiagnosticCode::ResourceLimit);
  ++syntaxNodes_;
  s.relations.push_back(std::move(r));
  return static_cast<RelationId>(s.relations.size());
}
bool Parser::derivedTableAhead() {
  if ((syntaxDialectTraits(context_.dialect).isSqlServer || dialectParserTraits(context_.dialect).supportsConnectBy) && at("VALUES", 1))
    return true;
  if (context_.options.extension == SqlExtension::DuckDb && (at("PIVOT", 1) || at("UNPIVOT", 1)))
    return true;
  const std::uint64_t memoKey =
      LookaheadMemoCache::makeKey(cursor_, LookaheadMemoCache::ProbeKind::DerivedTableAhead);
  if (const auto it = lookaheadMemo_.entries.find(memoKey); it != lookaheadMemo_.entries.end()) {
    ++lookaheadMemo_.hits;
    return it->second.hit;
  }
  auto memoize = [&](bool hit, std::size_t endToken) {
    if (lookaheadMemo_.entries.size() < LookaheadMemoCache::kMaxEntries) {
      lookaheadMemo_.entries.emplace(memoKey, LookaheadMemoCache::Entry{hit, endToken});
    }
    return hit;
  };
  if (!queryAhead(1))
    return memoize(false, cursor_);
  if (!at("(", 1))
    return memoize(true, cursor_ + 1);

  // A joined table group may start with a parenthesized SELECT as its
  // first table. Only tokens following its closing parenthesis can
  // distinguish that group from a parenthesized set operand.
  std::size_t prefix = 1;
  while (at("(", prefix))
    ++prefix;
  std::size_t depth = prefix;
  for (std::size_t ahead = prefix; cursor_ + ahead < tokens_.size(); ++ahead) {
    if (ahead % 256 == 0)
      checkStop(context_);
    if (at("(", ahead)) {
      ++depth;
    } else if (at(")", ahead)) {
      if (--depth == 0)
        return memoize(true, cursor_ + ahead);
      if (depth < prefix) {
        prefix = depth;
        const auto next = ahead + 1;
        if (!at(")", next) && !at("UNION", next) && !at("EXCEPT", next) &&
            !at("INTERSECT", next) && !at("MINUS", next) && !at("ORDER", next) &&
            !at("LIMIT", next) && !at("OFFSET", next) && !at("FETCH", next))
          return memoize(false, cursor_ + ahead);
      }
    }
  }
  return memoize(true, tokens_.size()); // Let the query parser diagnose missing closing tokens.
}
PostgresRowFunction Parser::postgresRowFunctionAhead() const {
  if (!syntaxDialectTraits(context_.dialect).isPostgres) return PostgresRowFunction::None;
  const auto name=at("PG_CATALOG") && at(".",1)?2u:0u;
  if (at("(",name+1)) {
    if (at("UNNEST",name)) return PostgresRowFunction::Unnest;
    if (at("GENERATE_SERIES",name)) return PostgresRowFunction::GenerateSeries;
  }
  return PostgresRowFunction::None;
}
ModelTable Parser::postgresFunctionSource(PostgresRowFunction kind) {
  const auto start=current().range.begin;
  const auto call=primary();
  const auto &expression=astExpr(call);
  const auto location=expression.origin;
  const bool unnest=kind==PostgresRowFunction::Unnest;
  const auto count=expression.operands.size();
  if (unnest && postgresMultiUnnest(call)) {
    ModelTable source;
    setTableName(source, context_.dialect, exprNameAsQualified(expression));
    auto function = std::make_shared<ModelPostgresTableFunction>();
    function->members.push_back({call, {}});
    return finishPostgresTableFunction(std::move(source), std::move(function), start);
  }
  if (expression.kind!=ExprKind::Call || expression.distinct || count<(unnest?1u:2u) ||
      count>(unnest?1u:4u) || std::any_of(expression.operands.begin(),expression.operands.end(),[&](auto operand) {
        return astExpr(operand).kind==ExprKind::Star;
      }))
    fail(unnest?"UNNEST relation requires one array expression":"GENERATE_SERIES relation requires two to four arguments",
         DiagnosticCode::UnsupportedSyntax);
  ModelTable source;
  source.postgresFunction=kind;
  source.sourceFunctionColumnAliases = 0;
  if (at("WITH") && at("ORDINALITY",1)) {
    const auto ordBegin = current().range.begin;
    take();
    const auto ordinal=take().range;
    if (cstRecorder_ && ordinal.end > ordBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {ordBegin, ordinal.end});
    source.ordinalityColumn = std::string("ordinality");
  }
  auto rawAlias = alias(true);
  if (rawAlias) setTableAlias(source, context_.dialect, *rawAlias);
  source.inferredFunctionAlias = source.alias.empty();
  const NamePart defaultName{unnest?"unnest":"generate_series",false,location};
  auto field = rawAlias.value_or(defaultName);
  if (!source.alias.empty() && eat("(")) {
    field=declaredAlias();
    source.sourceFunctionColumnAliases=1;
    if (source.ordinalityColumn && eat(",")) {
      const auto ord = declaredAlias();
      source.ordinalityColumn = canonicalIdentifier(context_.dialect, ord.text, ord.quoted);
      source.sourceFunctionColumnAliases=2;
    }
    expect(")");
  }
  if (source.alias.empty()) setTableAlias(source, context_.dialect, defaultName);
  ModelStatement rows;
  rows.origin=location;
  ModelProjection row{call, canonicalIdentifier(context_.dialect, field.text, field.quoted)};
  row.aliasOrigin = field.range;
  rows.projections = {std::move(row)};
  source.query=storeQuery(std::move(rows));
  source.sourceRange={start,previous().range.end};
  if (cstRecorder_ && source.sourceRange.end > source.sourceRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::PostgresTableFunctionClause, source.sourceRange);
  return source;
}
bool Parser::postgresTableFunctionAhead() const {
  if (!syntaxDialectTraits(context_.dialect).isPostgres) return false;
  if (at("ROWS") && at("FROM", 1) && at("(", 2)) return true;
  if (!nameToken()) return false;
  std::size_t name = 0;
  while (name < 6 && at(".", name + 1)) name += 2;
  return at("(", name + 1);
}
bool Parser::postgresMultiUnnest(ExprId call) {
  auto &expression = astExprMut(call);
  if (!usesCoreSqlGrammar(context_.options.extension) || expression.kind != ExprKind::Call ||
      expression.name.size() != 1 || expression.operands.size() < 2 || expression.distinct ||
      expression.extraOrEmpty().aggregateInputOrder || expression.extraOrEmpty().withinGroup || expression.extraOrEmpty().window) return false;
  if (canonicalIdentifier(context_.dialect, expression.name.front(), !expression.nameQuoted.empty() && expression.nameQuoted.front()) != "unnest")
    return false;
  if (expression.operands.size() > std::min<std::size_t>(64, context_.options.limits.columnsPerQuery))
    fail("UNNEST array count exceeds the local limit", DiagnosticCode::ResourceLimit);
  for (const auto id : expression.operands) {
    const auto &argument = astExpr(id);
    if (argument.kind == ExprKind::Star || argument.kind == ExprKind::NamedArgument)
      fail("multiple-array UNNEST requires positional array expressions");
  }
  expression.kind = ExprKind::PostgresMultiUnnest;
  if (cstRecorder_ && expression.origin.end > expression.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::PostgresMultiUnnestExpr, expression.origin);
  return true;
}
void Parser::postgresFunctionColumns(std::vector<ModelPostgresTableFunction::Column> &columns, NamePart name) {
  for (;;) {
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("function output column limit exceeded", DiagnosticCode::ResourceLimit);
    auto type = typeSpec();
    if (cstRecorder_ && type.origin.end > type.origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin);
    const SourceRange origin{name.range.begin, type.origin.end};
    columns.push_back({canonicalIdentifier(context_.dialect, name.text, name.quoted), std::move(type), origin});
    if (!eat(",")) break;
    name = declaredAlias();
  }
  expect(")");
}
ModelTable Parser::postgresTableFunctionSource() {
  const auto start = current().range.begin;
  auto function = std::make_shared<ModelPostgresTableFunction>();
  function->rowsFrom = at("ROWS") && at("FROM", 1);
  if (function->rowsFrom) {
    take();
    take();
    expect("(");
  }
  ModelTable source;
  do {
    if (function->members.size() >=
        std::min<std::size_t>(64, context_.options.limits.columnsPerQuery))
      fail("ROWS FROM function limit exceeded", DiagnosticCode::ResourceLimit);
    noteReferencedName(NameCompletionKind::RowFunction);
    const auto call = primary();
    const auto &expression = astExpr(call);
    if (expression.kind != ExprKind::Call || expression.name.empty() ||
        expression.distinct || expression.extraOrEmpty().withinGroup || expression.extraOrEmpty().window ||
        std::any_of(expression.operands.begin(), expression.operands.end(), [&](auto arg) {
          return astExpr(arg).kind == ExprKind::Star;
        }))
      fail("expected an ordinary function call at this PostgreSQL row source");
    if (source.name.empty()) setTableName(source, context_.dialect, exprNameAsQualified(expression));
    const bool multiUnnest = postgresMultiUnnest(call);
    auto &member = function->members.emplace_back();
    member.call = call;
    if (function->rowsFrom && eat("AS")) {
      if (multiUnnest) fail("multiple-array UNNEST takes output aliases, not typed record columns");
      expect("(");
      postgresFunctionColumns(member.columns, declaredAlias());
    }
  } while (function->rowsFrom && eat(","));
  if (function->rowsFrom) {
    expect(")");
    if (cstRecorder_ && previous().range.end > start)
      cstRecorder_->recordSpan(cst::SyntaxKind::PostgresTableFunctionClause, {start, previous().range.end});
  }
  return finishPostgresTableFunction(std::move(source), std::move(function), start);
}
ModelTable Parser::finishPostgresTableFunction(ModelTable source,
    std::shared_ptr<ModelPostgresTableFunction> function, std::size_t start) {
  const bool multiUnnest = astExpr(function->members.front().call).kind == ExprKind::PostgresMultiUnnest;
  if (at("WITH") && at("ORDINALITY", 1)) {
    const auto ordBegin = current().range.begin;
    take();
    take();
    if (cstRecorder_ && previous().range.end > ordBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {ordBegin, previous().range.end});
    function->withOrdinality = true;
  }
  if (at("AS") && at("(", 1)) {
    take();
    take();
    if (multiUnnest || function->members.size() != 1 || function->withOrdinality ||
        !function->members.front().columns.empty())
      fail("put typed column definitions on the individual ROWS FROM member");
    postgresFunctionColumns(function->members.front().columns, declaredAlias());
  } else {
    if (const auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
    if (!source.alias.empty() && eat("(")) {
      auto first = declaredAlias();
      if (!at(",") && !at(")")) {
        if (multiUnnest || function->members.size() != 1 || function->withOrdinality ||
            !function->members.front().columns.empty())
          fail("put typed column definitions on the individual ROWS FROM member");
        postgresFunctionColumns(function->members.front().columns, std::move(first));
      } else {
        source.columnAliases.push_back(canonicalIdentifier(context_.dialect, first.text, first.quoted));
        source.columnAliasOrigins.push_back(first.range);
        while (eat(",")) {
          if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
            fail("function output column alias limit exceeded", DiagnosticCode::ResourceLimit);
          const auto col = declaredAlias();
          source.columnAliases.push_back(canonicalIdentifier(context_.dialect, col.text, col.quoted));
          source.columnAliasOrigins.push_back(col.range);
        }
        expect(")");
      }
    }
  }
  source.inferredFunctionAlias = source.alias.empty();
  if (source.alias.empty()) {
    source.alias = source.name.back();
    source.aliasOrigin = source.sourceNameOrigin;
  }
  source.sourceRange = {start, previous().range.end};
  if (!function->rowsFrom && cstRecorder_ && source.sourceRange.end > source.sourceRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::PostgresTableFunctionClause, source.sourceRange);
  source.postgresTableFunction = std::move(function);
  return source;
}
RelationId Parser::tableFactor(ModelStatement &s, RelationId preceding, std::unordered_set<std::string> *aliases) {
  std::optional<NamePart> prefixAlias;
  if (context_.options.extension == SqlExtension::DuckDb && s.kind == StatementKind::Select &&
      nameToken() && at(":", 1)) {
    prefixAlias = declaredAlias();
    expect(":");
    if (nameToken() && at(":", 1)) fail("a table reference cannot have two prefix aliases");
  }
  if (dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary && at("{") && at("OJ", 1)) {
    if (depth_ >= context_.options.limits.nesting) fail("join nesting limit exceeded", DiagnosticCode::ResourceLimit);
    struct Guard { std::size_t &d; Guard(std::size_t &n) : d(n) { ++d; } ~Guard() { --d; } } guard(depth_);
    const auto ojBegin = current().range.begin;
    take(); take();
    auto root = joinedTable(s, preceding, aliases);
    expect("}");
    if (cstRecorder_ && previous().range.end > ojBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {ojBegin, previous().range.end});
    return root;
  }
  if (at("(") && !derivedTableAhead() && !dialectRowSourceAhead()) {
    if (prefixAlias)
      fail("aliases on joined table groups require a separate namespace",
           DiagnosticCode::UnsupportedSyntax);
    if (depth_ >= context_.options.limits.nesting)
      fail("join nesting limit exceeded", DiagnosticCode::ResourceLimit);
    struct Guard {
      std::size_t &d;
      Guard(std::size_t &n) : d(n) { ++d; }
      ~Guard() { --d; }
    } guard(depth_);
    const auto groupBegin = current().range.begin;
    take();
    std::unordered_set<std::string> groupAliases;
    auto root = joinedTable(s, aliases ? 0 : preceding, aliases ? &groupAliases : nullptr);
    while (eat(",")) {
      const auto next = tableFactor(s, preceding, aliases ? &groupAliases : nullptr);
      ModelRelation cross;
      cross.left = root;
      cross.right = next;
      cross.join = JoinKind::Cross;
      s.relations.push_back(std::move(cross));
      root = s.relations.size();
    }
    if (aliases) aliases->merge(groupAliases);
    expect(")");
    if (cstRecorder_ && previous().range.end > groupBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::ParenthesizedGroup, {groupBegin, previous().range.end});
    if (dialectParserTraits(context_.dialect).hasTrinoParserRules && at("MATCH_RECOGNIZE")) {
      const auto mrBegin = current().range.begin;
      take();
      expect("(");
      int mrDepth = 1;
      while (mrDepth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++mrDepth;
        else if (at(")")) --mrDepth;
        take();
      }
      if (cstRecorder_ && previous().range.end > mrBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::MatchRecognizeClause, {mrBegin, previous().range.end});
      if (!atSelectClauseBoundary() && !atJoinBoundary()) (void)alias(true);
      return root;
    }
    if (!historicalReadAhead() && !customAliasBoundary() && !atJoinBoundary() &&
        !(dialectParserTraits(context_.dialect).hasTrinoParserRules && at("MATCH_RECOGNIZE")) &&
        !(dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
          ((at("ASOF") && at("JOIN", 1)) || (at("MATCH_CONDITION") && at("(", 1)))) &&
        (at("AS") || nameToken())) {
      if (ddlGrammar().postgres || dialectParserTraits(context_.dialect).hasH2ParserRules ||
          dialectParserTraits(context_.dialect).hasSnowflakeParserRules) {
        if (eat("AS")) (void)namePart();
        else (void)namePart();
        if (at("(")) {
          expect("(");
          do { (void)namePart(); } while (eat(","));
          expect(")");
        }
        return root;
      }
      fail("aliases on joined table groups require a separate namespace",
           DiagnosticCode::UnsupportedSyntax);
    }
    return root;
  }
  const auto lateralBegin = current().range.begin;
  const bool sparkDerivedLateral =
      lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql &&
      at("LATERAL") && at("(", 1);
  const bool lateralKeyword = sparkDerivedLateral
      ? (take(), true)
      : ((syntaxDialectTraits(context_.dialect).isPostgres ||
          dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary ||
          ((dialectParserTraits(context_.dialect).hasSnowflakeParserRules || dialectParserTraits(context_.dialect).hasTrinoParserRules || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isDb2 || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isFirebird) && at("LATERAL") && at("(", 1))) &&
         eat("LATERAL"));
  if (lateralKeyword && cstRecorder_ && previous().range.end > lateralBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {lateralBegin, previous().range.end});
  const bool lateralDerived = lateralKeyword && derivedTableAhead();
  if (lateralKeyword && !lateralDerived) noteReferencedName(NameCompletionKind::RowFunction);
  const bool json = at("JSON_TABLE") && at("(", 1);
  const auto jSyn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool pgJson = json && jSyn.isPostgres && usesCoreSqlGrammar(context_.options.extension);
  if (json && !pgJson && ((!jSyn.isMySql && !jSyn.isMariaDb && !jSyn.isOracle) || s.kind != StatementKind::Select))
    fail("JSON_TABLE is unavailable in this statement or dialect", DiagnosticCode::UnsupportedSyntax);
  const bool productSource = dialectRowSourceAhead();
  if (productSource && context_.options.extension == SqlExtension::ClickHouse && s.kind != StatementKind::Select)
    fail("ClickHouse merge is only supported as a SELECT source", DiagnosticCode::UnsupportedSyntax);
  const auto function = productSource ? PostgresRowFunction::None : postgresRowFunctionAhead();
  const bool builtin = function != PostgresRowFunction::None && s.kind == StatementKind::Select;
  const bool postgresFunction = builtin || (!productSource && postgresTableFunctionAhead());
  if (context_.options.extension == SqlExtension::Redshift && completionNameAhead())
    nameCompletionProbe_->expressionKeywords = {"UNNEST", "UNPIVOT"};
  if (lateralKeyword && !lateralDerived && !postgresFunction && !pgJson)
    fail("LATERAL requires a PostgreSQL table function or a parenthesized query");
  auto source = pgJson ? postgresJsonTableSource() : json ? jsonTableSource()
      : builtin ? postgresFunctionSource(function)
      : postgresFunction ? postgresTableFunctionSource()
      : productSource ? dialectRowSource()
      : sqlServerTableFunctionAhead() ? sqlServerTableFunctionSource()
      : sqliteJsonWalkAhead() ? sqliteJsonWalkSource()
      : table(JoinKind::First, false, false, SqlServerHintSite::From, true);
  if (lateralDerived) source.sourceRange.begin = lateralBegin;
  if (prefixAlias) {
    // Table functions install an implicit relation name. Keep their output
    // columns intact and replace only the relation binding before scope entry.
    if (!source.alias.empty() && !source.inferredFunctionAlias)
      fail("a table reference cannot have both prefix and postfix aliases");
    setTableAlias(source, context_.dialect, *prefixAlias);
    source.inferredFunctionAlias = false;
    source.sourceRange.begin = prefixAlias->range.begin;
  }
  if (aliases) {
    implicitRowSource(source, *aliases);
    if (!source.alias.empty() || !source.name.empty())
      aliases->insert(asciiUpper(!source.alias.empty() ? source.alias : source.name.back()));
  }
  source.sourceLateralKeyword |= lateralKeyword;
  if (postgresFunction || pgJson || lateralDerived || source.oracleRowSource || source.trinoUnnest ||
      source.googleSqlUnnest || source.firebirdProcedure || source.derbyTableFunction ||
      source.snowflakeFlatten || source.redshiftSuperSource ||
      (source.sparkGenerator && source.sourceLateralKeyword) ||
      (source.couchbaseSource && source.couchbaseSource->expression))
    source.lateralOuter = preceding;
  if (cstRecorder_ && source.sourceRange.end > source.sourceRange.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, source.sourceRange);
  ModelRelation r;
  r.table = s.tables.size();
  r.range = source.sourceRange;
  s.tables.push_back(std::move(source));
  return relation(s, std::move(r));
}
RelationId Parser::joinedTable(ModelStatement &s, RelationId preceding, std::unordered_set<std::string> *aliases) {
  auto left = tableFactor(s, preceding, aliases);
  auto &head = s.relations[left - 1];
  if (s.kind == StatementKind::Select && !head.left) {
    auto &source = s.tables.at(head.table);
    fromPrimarySuffix(source);
    head.range = source.sourceRange;
  }
  const bool sqlite = syntaxDialectTraits(context_.dialect).isSqlite;
  while (true) {
    const auto begin = s.relations[left - 1].range.begin;
    const auto joinKeywordBegin = current().range.begin;
    if (auto source = dialectLateralJoin()) {
      source->lateralLeft = left;
      source->lateralOuter = preceding;
      ModelRelation leaf;
      leaf.table = s.tables.size();
      leaf.range = source->sourceRange;
      ModelRelation joined;
      joined.left = left;
      joined.right = relation(s, std::move(leaf));
      joined.join = source->join;
      joined.lateral = joined.implicitLateral = true;
      joined.range = {begin, source->sourceRange.end};
      if (cstRecorder_ && previous().range.end > joinKeywordBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::JoinClause, {joinKeywordBegin, previous().range.end});
      s.tables.push_back(std::move(*source));
      left = relation(s, std::move(joined));
      continue;
    }
    ModelRelation r;
    JoinKind kind;
    bool apply = false;
    bool positional = false;
    bool fixedOrder = false;
    bool natural = false;
    bool comma = false;
    bool sparkSemiOrAnti = false;
    if (context_.options.extension == SqlExtension::ClickHouse &&
        (at("LEFT") || at("INNER")) && at("ARRAY", 1) && at("JOIN", 2)) break;
    if (sqlite) {
      if (!sqliteJoinOperator(kind, natural, comma)) break;
      fixedOrder = kind == JoinKind::Cross && !comma;
    } else if (const auto native = dialectJoinOperator(r)) {
      kind = *native;
    } else {
      natural = eat("NATURAL");
      if (natural && (!dmlGrammar().naturalUsing || syntaxDialectTraits(context_.dialect).isTrino))
        fail("NATURAL JOIN is unavailable in this dialect",
             DiagnosticCode::UnsupportedSyntax);
      if (eat("STRAIGHT_JOIN")) {
        if (!dmlGrammar().mysql || natural)
          fail("STRAIGHT_JOIN requires a non-NATURAL MySQL-family join", DiagnosticCode::UnsupportedSyntax);
        kind = JoinKind::Inner;
        fixedOrder = true;
      } else if (eat("JOIN")) {
        if (context_.options.extension == SqlExtension::DuckDb && at("BY") && at("(", 1)) {
          take();
          expect("(");
          int d = 1;
          while (d > 0 && current().kind != TokenKind::End) {
            if (at("(")) ++d;
            else if (at(")")) { if (--d == 0) break; }
            take();
          }
          expect(")");
        }
        kind = JoinKind::Inner;
      } else if (eat("INNER")) {
        if (natural && syntaxDialectTraits(context_.dialect).isTiDb)
          fail("TiDB NATURAL JOIN does not accept an explicit INNER keyword");
        if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeSqlServer)
          (void)(eat("LOOP") || eat("HASH") || eat("MERGE") || eat("REMOTE"));
        if (context_.options.extension == SqlExtension::CockroachDb)
          (void)(eat("LOOKUP") || eat("HASH") || eat("MERGE") || eat("INVERTED"));
        if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)eat("DIRECTED");
        expect("JOIN");
        kind = JoinKind::Inner;
      } else if (eat("CROSS")) {
        if (natural)
          fail("NATURAL CROSS JOIN is not supported");
        apply = eat("APPLY");
        if (!apply && dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)eat("DIRECTED");
        if (!apply) expect("JOIN");
        kind = JoinKind::Cross;
      } else if (eat("OUTER")) {
        expect("APPLY");
        apply = true;
        kind = JoinKind::Left;
      } else if ((context_.options.extension == SqlExtension::DuckDb ||
                  context_.options.extension == SqlExtension::BigQuery) && (eat("SEMI") || eat("ANTI"))) {
        expect("JOIN");
        kind = JoinKind::Left;
      } else if ((lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql ||
                  dialectParserTraits(context_.dialect).hasSnowflakeParserRules) &&
                 eat("ASOF")) {
        expect("JOIN");
        kind = JoinKind::Left;
      } else if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && eat("DIRECTED")) {
        expect("JOIN");
        kind = JoinKind::Inner;
      } else if (eat("LEFT")) {
        const bool sparkAsof =
            (lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql ||
             dialectParserTraits(context_.dialect).hasSnowflakeParserRules) &&
            eat("ASOF");
        const bool hiveOrDuckDbSemiOrAnti =
            !sparkAsof &&
            (context_.options.extension == SqlExtension::Hive ||
             context_.options.extension == SqlExtension::DuckDb ||
             isOlapExtension(context_.options.extension) ||
             lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql) &&
            (eat("SEMI") || eat("ANTI"));
        sparkSemiOrAnti = hiveOrDuckDbSemiOrAnti &&
            lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql;
        if (!sparkAsof && !hiveOrDuckDbSemiOrAnti) eat("OUTER");
        if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeSqlServer)
          (void)(eat("LOOP") || eat("HASH") || eat("MERGE") || eat("REMOTE"));
        if (context_.options.extension == SqlExtension::CockroachDb)
          (void)(eat("LOOKUP") || eat("HASH") || eat("MERGE") || eat("INVERTED"));
        if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)eat("DIRECTED");
        expect("JOIN");
        kind = JoinKind::Left;
      } else if (eat("RIGHT")) {
        if (!((context_.options.extension == SqlExtension::DuckDb || isOlapExtension(context_.options.extension)) && (eat("SEMI") || eat("ANTI")))) eat("OUTER");
        if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeSqlServer)
          (void)(eat("LOOP") || eat("HASH") || eat("MERGE") || eat("REMOTE"));
        if (context_.options.extension == SqlExtension::CockroachDb)
          (void)(eat("LOOKUP") || eat("HASH") || eat("MERGE") || eat("INVERTED"));
        if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)eat("DIRECTED");
        expect("JOIN");
        kind = JoinKind::Right;
      } else if ((context_.options.extension == SqlExtension::DuckDb && eat("POSITIONAL")) ||
                 (context_.options.extension == SqlExtension::ClickHouse && eat("PASTE"))) {
        expect("JOIN");
        kind = JoinKind::Full;
        positional = true;
      } else if (eat("FULL")) {
        if (!fullJoin() && context_.options.extension != SqlExtension::ClickHouse &&
            !isDorisGrammar(context_.options.extension))
          fail("FULL JOIN is unavailable in this dialect",
               DiagnosticCode::UnsupportedSyntax);
        eat("OUTER");
        if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeSqlServer)
          (void)(eat("LOOP") || eat("HASH") || eat("MERGE") || eat("REMOTE"));
        if (context_.options.extension == SqlExtension::CockroachDb)
          (void)(eat("LOOKUP") || eat("HASH") || eat("MERGE") || eat("INVERTED"));
        if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)eat("DIRECTED");
        expect("JOIN");
        kind = JoinKind::Full;
      } else {
        if (natural)
          fail("expected JOIN after NATURAL");
        break;
      }
    }
    const bool sparkDerivedLateral =
      lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql &&
      at("LATERAL") && at("(", 1);
  const auto joinSyn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool lateralKeyword = sparkDerivedLateral
      ? (take(), true)
      : ((joinSyn.isPostgres ||
          dialectParserTraits(context_.dialect).supportsMySqlOrMariaDbBinary ||
          ((dialectParserTraits(context_.dialect).hasSnowflakeParserRules || dialectParserTraits(context_.dialect).hasTrinoParserRules || joinSyn.isDb2 || joinSyn.isFirebird) && at("LATERAL") && at("(", 1))) &&
         eat("LATERAL"));
    const bool lateral = apply || lateralKeyword;
    if (lateral && (joinSyn.isSqlServer || joinSyn.isPostgres))
      noteReferencedName(NameCompletionKind::RowFunction);
    if (apply && !joinSyn.isSqlServer && !joinSyn.isOracle)
      fail("APPLY is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
    const bool pgJsonAhead = joinSyn.isPostgres &&
        usesCoreSqlGrammar(context_.options.extension) && at("JSON_TABLE") && at("(", 1);
    const bool genericPostgresAhead = pgJsonAhead || (postgresTableFunctionAhead() &&
        (s.kind != StatementKind::Select || postgresRowFunctionAhead() == PostgresRowFunction::None));
    if (lateral && !genericPostgresAhead && !(apply && !nameCompletionProbe_ && joinSyn.isNativeSqlServer) &&
        (s.kind != StatementKind::Select || natural ||
        (!(at("(") && derivedTableAhead()) && !postgresTableFunctionAhead() &&
         !sqlServerTableFunctionAhead() && !dialectRowSourceAhead()) ||
        (kind != JoinKind::Cross && kind != JoinKind::Inner && kind != JoinKind::Left)))
      fail("lateral joins require a supported table function or derived query and a CROSS, INNER or LEFT join",
           DiagnosticCode::UnsupportedSyntax);
    r.left = left;
    if (context_.options.extension == SqlExtension::StarRocks && at("[")) {
      take();
      while (current().kind != TokenKind::End && !at("]")) take();
      expect("]");
    }
    r.right = tableFactor(s, preceding, aliases);
    const bool nativePgRightNested =
        joinSyn.isPostgres && usesCoreSqlGrammar(context_.options.extension) &&
        !natural && (kind == JoinKind::Inner || kind == JoinKind::Left || kind == JoinKind::Right || kind == JoinKind::Full);
    if (((dmlGrammar().mysql && (kind == JoinKind::Left || kind == JoinKind::Right || fixedOrder) && !natural) ||
         nativePgRightNested || dialectParserTraits(context_.dialect).hasH2ParserRules)) {
      const auto nextJoinAhead = [&] {
        return at("JOIN") || (at("INNER") && at("JOIN", 1)) || at("STRAIGHT_JOIN") ||
               (at("CROSS") && at("JOIN", 1)) ||
               ((at("LEFT") || at("RIGHT") || (nativePgRightNested && at("FULL"))) &&
                (at("JOIN", 1) || (at("OUTER", 1) && at("JOIN", 2))));
      };
      if (nextJoinAhead()) {
        struct RightGuard {
          std::size_t &d;
          explicit RightGuard(std::size_t &n) : d(n) { ++d; }
          ~RightGuard() { --d; }
        } rightGuard(depth_);
        if (depth_ >= context_.options.limits.nesting)
          fail("query nesting limit exceeded", DiagnosticCode::ResourceLimit);
        auto &rightRel = s.relations[r.right - 1];
        auto nestedJoinStart = [&]() -> std::optional<JoinKind> {
          if (eat("STRAIGHT_JOIN")) return JoinKind::Inner;
          if (eat("JOIN")) return JoinKind::Inner;
          if (eat("INNER")) { expect("JOIN"); return JoinKind::Inner; }
          if (eat("CROSS")) { expect("JOIN"); return JoinKind::Cross; }
          if (eat("LEFT")) { eat("OUTER"); expect("JOIN"); return JoinKind::Left; }
          if (eat("RIGHT")) { eat("OUTER"); expect("JOIN"); return JoinKind::Right; }
          if (nativePgRightNested && eat("FULL")) { eat("OUTER"); expect("JOIN"); return JoinKind::Full; }
          return std::nullopt;
        };
        while (true) {
          const auto innerJoinBegin = current().range.begin;
          auto innerKind = nestedJoinStart();
          if (!innerKind) break;
          ModelRelation inner;
          inner.left = r.right;
          inner.right = tableFactor(s, preceding, aliases);
          inner.join = *innerKind;
          inner.range.begin = rightRel.range.begin;
          if (eat("ON")) {
            const auto onBegin = previous().range.begin;
            inner.condition = expression();
            requireScalar(inner.condition);
            if (cstRecorder_ && previous().range.end > onBegin)
              cstRecorder_->recordSpan(cst::SyntaxKind::OnClause, {onBegin, previous().range.end});
          } else if (eat("USING")) {
            const auto usingBegin = previous().range.begin;
            expect("(");
            do { const auto col = namePart(); inner.usingColumns.push_back(canon(col)); inner.usingOrigins.push_back(col.range); } while (eat(","));
            expect(")");
            if (cstRecorder_ && previous().range.end > usingBegin)
              cstRecorder_->recordSpan(cst::SyntaxKind::UsingClause, {usingBegin, previous().range.end});
          } else if (*innerKind != JoinKind::Inner && *innerKind != JoinKind::Cross) {
            fail("expected ON or USING join condition");
          }
          inner.range.end = previous().range.end;
          if (cstRecorder_ && previous().range.end > innerJoinBegin)
            cstRecorder_->recordSpan(cst::SyntaxKind::JoinClause, {innerJoinBegin, previous().range.end});
          r.right = relation(s, std::move(inner));
        }
      }
    }
    if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
        (at("LIMIT") || at("OFFSET")) && at("MATCH_CONDITION", 1)) {
      auto &rightTable = s.tables.at(s.relations.at(r.right - 1).table);
      if (rightTable.alias.empty()) {
        const auto tok = take();
        setTableAlias(rightTable, context_.dialect, {tok.value, false, tok.range});
      }
    }
    const auto &rightRelation = s.relations[r.right - 1];
    const auto *rightTable = rightRelation.left ? nullptr : &s.tables[rightRelation.table];
    const bool genericPostgresFunction = rightTable &&
        (rightTable->postgresTableFunction || rightTable->postgresJsonTable);
    const bool postgresFunction = rightTable &&
        (genericPostgresFunction || rightTable->postgresFunction != PostgresRowFunction::None);
    const bool unnest = rightTable && (rightTable->trinoUnnest || rightTable->googleSqlUnnest);
    const bool snowflakeFlatten = rightTable && rightTable->snowflakeFlatten;
    const bool redshiftSuper = rightTable && rightTable->redshiftSuperSource;
    if (redshiftSuper && (kind == JoinKind::Right || kind == JoinKind::Full))
      fail("Redshift SUPER row sources do not support RIGHT or FULL joins", DiagnosticCode::InvalidQueryShape);
    if (snowflakeFlatten && (natural || (kind != JoinKind::Cross && kind != JoinKind::Inner) ||
                            at("ON") || at("USING")))
      fail("Snowflake FLATTEN joins cannot use ON, USING, NATURAL or outer join syntax",
           DiagnosticCode::UnsupportedSyntax);
    const bool sparkLateral = rightTable && rightTable->sparkGenerator && rightTable->sourceLateralKeyword;
    const bool couchbaseLateral = rightTable && rightTable->couchbaseSource &&
        rightTable->couchbaseSource->kind == CouchbaseSourceKind::Expression &&
        (kind == JoinKind::Inner || kind == JoinKind::Left);
    if (sparkLateral && (natural || kind == JoinKind::Right || kind == JoinKind::Full))
      fail("Spark LATERAL table functions require a non-NATURAL CROSS, INNER or LEFT join");
    const bool postgresLateral = (!sparkDerivedLateral && lateralKeyword) || postgresFunction;
    r.implicitLateral = couchbaseLateral || (!rightRelation.left && s.tables[rightRelation.table].jsonTable != nullptr);
    if (r.implicitLateral && (natural ||
        (kind != JoinKind::Cross && kind != JoinKind::Inner && kind != JoinKind::Left)))
      fail("JSON_TABLE requires a CROSS, INNER or LEFT join to the preceding relation",
           DiagnosticCode::UnsupportedSyntax);
    if (postgresFunction && !genericPostgresFunction &&
        (natural || (kind!=JoinKind::Cross && kind!=JoinKind::Inner && kind!=JoinKind::Left)))
      fail("PostgreSQL set-returning function requires CROSS, INNER or LEFT join in this subset",DiagnosticCode::UnsupportedSyntax);
    r.join = kind;
    r.natural = natural;
    const bool forbidsLeftReference = (genericPostgresFunction || unnest) &&
        (kind == JoinKind::Right || kind == JoinKind::Full);
    r.lateral = !forbidsLeftReference && (lateral || r.implicitLateral || postgresFunction || unnest || sparkLateral || snowflakeFlatten || redshiftSuper);
    r.explicitLateral = lateralKeyword || sparkLateral || (snowflakeFlatten && rightTable->sourceLateralKeyword);
    r.fixedOrder = fixedOrder;
    r.comma = comma;
    beforeJoinCondition(r);
    if ((lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql ||
         dialectParserTraits(context_.dialect).hasSnowflakeParserRules) &&
        eat("MATCH_CONDITION")) {
      const auto mcBegin = previous().range.begin;
      expect("(");
      r.condition = expression();
      requireScalar(r.condition);
      expect(")");
      if (cstRecorder_ && previous().range.end > mcBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {mcBegin, previous().range.end});
    }
    if ((context_.options.extension == SqlExtension::DuckDb || lexerDialectTraits(context_.dialect).isSparkSql) &&
        ((at("APPROX") && at("NEAREST", 1)) || at("NEAREST"))) {
      const auto nrBegin = current().range.begin;
      eat("APPROX");
      expect("NEAREST");
      if (!at("BY")) (void)primary();
      expect("BY");
      (void)(eat("DISTANCE") || eat("SIMILARITY"));
      r.condition = expression();
      requireScalar(r.condition);
      if (cstRecorder_ && previous().range.end > nrBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {nrBegin, previous().range.end});
    }
    const bool mergeOwnsOn = syntaxDialectTraits(context_.dialect).isDb2 &&
        s.kind == StatementKind::Merge && kind == JoinKind::Cross;
    if (dialectJoinCondition(r)) {
      // The frontend owns the condition and any native trailing clauses.
    } else if (!mergeOwnsOn && eat("ON")) {
      if (positional || apply || natural || (kind == JoinKind::Cross && !dmlGrammar().mysql && !sqlite))
        fail("ON is invalid on this join");
      const auto onBegin = previous().range.begin;
      if (auto err = recoverMissingExpression(onBegin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) {
        r.condition = *err;
      } else {
        try {
          r.condition = expression();
          requireScalar(r.condition);
          if (postgresLateral && !genericPostgresFunction) {
            const auto &on = astExpr(r.condition);
            if (on.kind != ExprKind::Boolean || asciiUpper(on.value) != "TRUE")
              fail("lateral joins with a nontrivial ON condition require dependent predicate lowering",
                   DiagnosticCode::UnsupportedSyntax);
          }
        } catch (const ParseFailure &) {
          if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
          r.condition = makeErrorExpr({onBegin, current().range.begin});
          syncToJoinOrClauseBoundary(/*stopAtComma=*/true);
        }
      }
      if (cstRecorder_ && previous().range.end > onBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::OnClause, {onBegin, previous().range.end});
    } else if (eat("USING")) {
      const auto usingBegin = previous().range.begin;
      if (sparkLateral) fail("Spark LATERAL joins require ON in place of USING");
      if (postgresLateral && !genericPostgresFunction)
        fail("lateral joins with USING require correlated column coalescing", DiagnosticCode::UnsupportedSyntax);
      if (r.implicitLateral)
        fail("JSON_TABLE JOIN USING requires implicit lateral column coalescing", DiagnosticCode::UnsupportedSyntax);
      if (positional || apply || (natural && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules) || (!sqlite && !dmlGrammar().mysql && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules && kind == JoinKind::Cross) ||
          !dmlGrammar().naturalUsing)
        fail("USING is invalid on this join");
      expect("(");
      do {
        auto col = namePart();
        if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && eat(".")) col = namePart();
        r.usingOrigins.push_back(col.range); r.usingColumns.push_back(canon(col));
      } while (eat(","));
      expect(")");
      if (cstRecorder_ && previous().range.end > usingBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::UsingClause, {usingBegin, previous().range.end});
    } else if (!sqlite && !apply && !natural && !positional && kind != JoinKind::Cross &&
               !snowflakeFlatten && !(dmlGrammar().mysql && kind == JoinKind::Inner) &&
               !dialectParserTraits(context_.dialect).hasH2ParserRules &&
               context_.options.extension != SqlExtension::BigQuery &&
               !(lexerDialectTraits(context_.dialect).isSparkSql && (kind == JoinKind::Inner || kind == JoinKind::Full || kind == JoinKind::Left || kind == JoinKind::Right || r.lateral)) &&
               !(dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
                 (kind == JoinKind::Inner ||
                  ((kind == JoinKind::Left || kind == JoinKind::Right || kind == JoinKind::Full) &&
                   (atSelectClauseBoundary() || atJoinBoundary() || at(";") || at(")") || current().kind == TokenKind::End)))) &&
               !sparkSemiOrAnti && !r.condition) {
      if (recoveryEnabled_ && recoveryBudgetRemaining() &&
          (atJoinBoundary() || atSelectClauseBoundary() || at(","))) {
        reportDiagnostic(DiagnosticCode::ExpectedToken, current().range,
                         "expected ON or USING join condition", "ON");
        r.condition = makeErrorExpr(current().range);
      } else {
        fail("expected ON or USING join condition");
      }
    }
    r.range = {begin, previous().range.end};
    if (s.relations[r.right - 1].left == 0) {
      auto &leaf = s.tables[s.relations[r.right - 1].table];
      if (r.lateral || leaf.trinoUnnest || leaf.googleSqlUnnest || leaf.firebirdProcedure ||
          (leaf.oracleRowSource && kind != JoinKind::Right && kind != JoinKind::Full))
        leaf.lateralLeft = left;
      leaf.join = r.join;
      leaf.condition = r.condition;
    }
    if (cstRecorder_ && previous().range.end > joinKeywordBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::JoinClause,
                               {joinKeywordBegin, previous().range.end});
    }
    left = relation(s, std::move(r));
  }
  return left;
}
void Parser::fromClause(ModelStatement &s) {
  std::unordered_set<std::string> rangeAliases;
  auto *aliases = syntaxDialectTraits(context_.dialect).isGoogleSql || context_.options.extension == SqlExtension::Redshift
      ? &rangeAliases : nullptr;
  auto left = joinedTable(s, 0, aliases);
  while (eat(",")) {
    if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
        (at("WHERE") || at("GROUP") || at("HAVING") || at("QUALIFY") || at("ORDER") ||
         at("LIMIT") || at("OFFSET") || at("FETCH") || at("UNION") || at("INTERSECT") ||
         at("EXCEPT") || at(";") || at(")") || current().kind == TokenKind::End))
      break;
    ModelRelation r;
    r.left = left;
    const auto firstRightTable = s.tables.size();
    try {
      r.right = joinedTable(s, left, aliases);
    } catch (const ParseFailure &) {
      if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
      statementRecovered_ = true;
      syncToJoinOrClauseBoundary(/*stopAtComma=*/true);
      if (!at(",")) break;
      continue;
    }
    r.join = JoinKind::Cross;
    r.comma = true;
    r.range = {s.relations[left - 1].range.begin, previous().range.end};
    if (dialectParserTraits(context_.dialect).supportsCommaJoinLateral)
      r.lateral = std::any_of(s.tables.begin() + firstRightTable, s.tables.end(),
                             [&](const auto &table) { return table.lateralOuter == left; });
    if (!s.relations[r.right - 1].left) {
      auto &leaf = s.tables[s.relations[r.right - 1].table];
      leaf.join = JoinKind::Cross;
      if ((leaf.sparkGenerator || leaf.snowflakeFlatten || leaf.query) && leaf.sourceLateralKeyword)
        r.explicitLateral = true;
      if (leaf.jsonTable) {
        r.lateral = r.implicitLateral = true;
        leaf.lateralLeft = left;
      }
    }
    left = relation(s, std::move(r));
  }
  s.from = left;
}
} // namespace quesail::sql::compiler
