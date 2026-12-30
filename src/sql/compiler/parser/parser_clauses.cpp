// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "frontends/postgres_corpus_extensions.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "stack_budget.hpp"
#include <algorithm>
#include <cstdint>
#include <set>
#include <utility>

namespace quesail::sql::compiler {
namespace {
struct DepthGuard {
  std::size_t &depth;
  explicit DepthGuard(std::size_t &d) : depth(d) { ++depth; }
  ~DepthGuard() { --depth; }
};
} // namespace
void Parser::groupingClause(ModelStatement &s) {
  using Group=std::vector<ExprId>;using Sets=std::vector<Group>;
  const auto maxSets=std::min<std::size_t>(4096,context_.options.limits.groupingSets);
  const auto maxRefs=std::min<std::size_t>(65536,context_.options.limits.groupingReferences);
  bool advanced=false;
  const bool family=syntaxDialectTraits(context_.dialect).isMySql;
  const bool cubrid=dialectParserTraits(context_.dialect).hasCubridParserRules;

  auto bound=[&](const Sets &sets){
    checkStop(context_);std::size_t refs=0;
    if(sets.size()>maxSets)fail("grouping set expansion limit exceeded",DiagnosticCode::ResourceLimit);
    for(const auto &set:sets){if(set.size()>maxRefs-refs)fail("grouping reference limit exceeded",DiagnosticCode::ResourceLimit);refs+=set.size();}
  };
  auto product=[&](const Sets &left,const Sets &right){
    if(!right.empty() && left.size()>maxSets/right.size())fail("grouping set product limit exceeded",DiagnosticCode::ResourceLimit);
    Sets out;std::size_t refs=0;
    for(const auto &a:left)for(const auto &b:right) {
      checkStop(context_);
      if(a.size()>maxRefs-refs || b.size()>maxRefs-refs-a.size())fail("grouping reference product limit exceeded",DiagnosticCode::ResourceLimit);
      refs+=a.size()+b.size();Group next=a;next.insert(next.end(),b.begin(),b.end());out.push_back(std::move(next));
    }
    return out;
  };
  std::function<Sets(std::size_t)> element;
  element=[&](std::size_t depth)->Sets {
    if(depth>=context_.options.limits.nesting)fail("grouping nesting limit exceeded",DiagnosticCode::ResourceLimit);
    checkStop(context_);
    if(at("GROUPING") && at("SETS",1)) {
      if(cubrid) fail("CUBRID groups with WITH ROLLUP", DiagnosticCode::UnsupportedSyntax);
      if(family)fail("GROUPING SETS is unavailable in the MySQL-family grammar baseline",DiagnosticCode::UnsupportedSyntax);
      advanced=true;const auto gsBegin=current().range.begin;take();take();expect("(");Sets out;
      if(at(")"))fail("GROUPING SETS requires at least one grouping set");
      do {auto child=element(depth+1);if(child.size()>maxSets-out.size())fail("grouping set list limit exceeded",DiagnosticCode::ResourceLimit);out.insert(out.end(),child.begin(),child.end());bound(out);}while(eat(","));
      expect(")");if(cstRecorder_)cstRecorder_->recordSpan(cst::SyntaxKind::GroupingSetsClause,{gsBegin,previous().range.end});return out;
    }
    if((at("ROLLUP") || at("CUBE")) && at("(",1)) {
      if(cubrid) fail("CUBRID groups with WITH ROLLUP", DiagnosticCode::UnsupportedSyntax);
      if(family && at("CUBE"))fail("CUBE is unavailable in the MySQL-family grammar baseline",DiagnosticCode::UnsupportedSyntax);
      advanced=true;const auto gfnBegin=current().range.begin;const bool cube=eat("CUBE");if(!cube)expect("ROLLUP");const auto gaBegin=current().range.begin;expect("(");
      if(at(")"))fail("ROLLUP/CUBE requires a grouping element");
      std::vector<Group> units;
      do {auto child=element(depth+1);if(child.size()!=1)fail("nested expansion inside ROLLUP/CUBE is not supported",DiagnosticCode::UnsupportedSyntax);units.push_back(std::move(child.front()));if(units.size()>maxRefs)fail("grouping element limit exceeded",DiagnosticCode::ResourceLimit);}while(eat(","));
      expect(")");if(cstRecorder_){cstRecorder_->recordSpan(cst::SyntaxKind::ArgumentList,{gaBegin,previous().range.end});cstRecorder_->recordSpan(cst::SyntaxKind::GroupingSetsClause,{gfnBegin,previous().range.end});}Sets out;
      if(cube) {
        out={{}};
        for(const auto &unit:units){Sets choices{unit,{}};out=product(out,choices);}
      } else {
        Group all;for(const auto &unit:units){if(unit.size()>maxRefs-all.size())fail("ROLLUP reference limit exceeded",DiagnosticCode::ResourceLimit);all.insert(all.end(),unit.begin(),unit.end());}
        out.push_back(all);
        for(auto it=units.rbegin();it!=units.rend();++it){all.resize(all.size()-it->size());out.push_back(all);bound(out);}
      }
      bound(out);return out;
    }
    bool tuple=false;
    if(at("(")) {
      std::size_t level=0;
      for(std::size_t ahead=0;cursor_+ahead<tokens_.size();++ahead) {
        checkStop(context_);
        if(at("(",ahead))++level;
        else if(at(",",ahead) && level==1)tuple=true;
        else if(at(")",ahead) && --level==0) {
          tuple|=ahead==1;
          const auto next=std::min(cursor_+ahead+1,tokens_.size()-1);
          bool boundary=tokens_[next].kind==TokenKind::End;
          for(auto delimiter:{",", ")", ";", "HAVING", "WINDOW", "ORDER", "LIMIT", "OFFSET", "FETCH", "UNION", "EXCEPT", "INTERSECT", "MINUS", "WITH"})
            boundary|=at(delimiter,ahead+1);
          tuple &= boundary;break;
        }
      }
    }
    if(tuple && eat("(")) {
      CstSpanGuard tg(*this,cst::SyntaxKind::ParenthesizedGroup,previous().range.begin);Group group;
      if(eat(")")){advanced=true;return Sets{{}};}
      do {auto id=expression();requireScalar(id);group.push_back(id);if(group.size()>maxRefs)fail("grouping tuple limit exceeded",DiagnosticCode::ResourceLimit);}while(eat(","));
      expect(")");return Sets{std::move(group)};
    }
    auto id=expression();requireScalar(id);return Sets{{id}};
  };
  Sets expanded{{}};
  do {
    const auto elemBegin = current().range.begin;
    if (auto err = recoverMissingExpression(elemBegin, /*stopAtComma=*/true, /*stopAtCloseParen=*/true)) {
      expanded = product(expanded, Sets{{*err}});
      continue;
    }
    try {
      expanded = product(expanded, element(0));
    } catch (const ParseFailure &) {
      if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
      const auto errId = makeErrorExpr({elemBegin, current().range.begin});
      expanded = product(expanded, Sets{{errId}});
      syncToClauseBoundary(/*stopAtComma=*/true, /*stopAtCloseParen=*/true);
    }
  } while (eat(","));
  const bool isSpark = lexerDialectTraits(context_.dialect).isSparkSql;
  if (isSpark && at("GROUPING") && at("SETS", 1)) {
    advanced = true;
    auto sets = element(0);
    expanded.insert(expanded.end(), sets.begin(), sets.end());
  }
  if (at("WITH") && (at("ROLLUP", 1) || (isSpark && at("CUBE", 1)))) {
    const auto wrBegin = current().range.begin;
    take();
    const bool isCube = eat("CUBE");
    if (!isCube) expect("ROLLUP");
    if (cstRecorder_ && previous().range.end > wrBegin) cstRecorder_->recordSpan(cst::SyntaxKind::GroupingSetsClause, {wrBegin, previous().range.end});
    if (!family && !cubrid && !isSpark) fail("WITH ROLLUP is unavailable in this SQL dialect", DiagnosticCode::UnsupportedSyntax);
    if (advanced || expanded.size() != 1 || expanded.front().empty()) fail("WITH ROLLUP requires a plain grouping list");
    advanced = true;
    auto all = expanded.front();
    expanded.clear();
    if (isCube) {
      expanded = {{}};
      for (auto id : all) {
        auto copy = expanded;
        for (auto &g : copy) g.push_back(id);
        expanded.insert(expanded.end(), copy.begin(), copy.end());
        bound(expanded);
      }
    } else {
      for (;;) { expanded.push_back(all); if (all.empty()) break; all.pop_back(); bound(expanded); }
    }
  }
  if(advanced && !dialectSpecFor(context_.dialect).supportsGroupingSets)fail("grouping sets are not supported by SQLite",DiagnosticCode::UnsupportedSyntax);
  if(advanced && family) {
    // Canonical MySQL output uses WITH ROLLUP. Other expanded grouping
    // patterns cannot be represented by that syntax without a relational rewrite.
    bool rollup=expanded.size()>1 && expanded.front().size()+1==expanded.size();
    if(rollup)for(std::size_t i=0;i<expanded.size();++i)
      rollup &= expanded[i].size()==expanded.front().size()-i && std::equal(expanded[i].begin(),expanded[i].end(),expanded.front().begin());
    if(!rollup)fail("this MySQL-family baseline supports prefix ROLLUP only",DiagnosticCode::UnsupportedSyntax);
  }
  std::set<ExprId> seen;
  for(const auto &set:expanded)for(auto id:set)if(seen.insert(id).second)s.groupBy.push_back(id);
  if(advanced) {
    std::size_t refs=0;for(const auto &set:expanded)refs+=set.size();
    if(expanded.size()>maxSets-groupingSetCount_ || refs>maxRefs-groupingReferenceCount_)
      fail("cumulative grouping set/reference budget exceeded",DiagnosticCode::ResourceLimit);
    groupingSetCount_+=expanded.size();groupingReferenceCount_+=refs;s.groupingSets=std::move(expanded);
  }
}
void Parser::selectPrefix(ModelStatement &) {}
void Parser::distinctOnClause(ModelStatement &s) {
  if (!s.distinct || !eat("ON")) return; CstSpanGuard distinctOnGuard(*this, cst::SyntaxKind::DistinctOnClause, previous().range.begin);
  expect("(");
  do {
    syntaxNode();
    if (s.distinctOn.size() >= context_.options.limits.columnsPerQuery)
      fail("DISTINCT ON expression limit exceeded", DiagnosticCode::ResourceLimit);
    if (at(")") || at(",")) fail("DISTINCT ON requires an expression");
    const auto key = expression();
    requireScalar(key);
    s.distinctOn.push_back(key);
  } while (eat(","));
  expect(")");
}
void Parser::pagination(ModelStatement &) {}
bool Parser::trailingProjectionAlias() const {
  if (!dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || !bareProjectionAliasToken()) return false;
  if (cursor_+1>=tokens_.size() || tokens_[cursor_+1].kind==TokenKind::End) return true;
  for (const auto boundary:{";",",",")","FROM","WHERE","GROUP","HAVING","WINDOW",
                            "ORDER","LIMIT","OFFSET","FETCH","UNION","INTERSECT","EXCEPT"})
    if (at(boundary,1)) return true;
  return false;
}
std::optional<NamePart> Parser::alias(bool isTable) {
  const auto extension = context_.options.extension;
  if ((extension == SqlExtension::ClickHouse && (at("PREWHERE") || (isTable && (at("FINAL") || at("SAMPLE") || at("SET"))))) ||
      (extension == SqlExtension::DuckDb && isTable &&
       (((at("POSITIONAL") || at("ANTI") || at("SEMI")) && at("JOIN", 1)) ||
        (at("USING") && at("SAMPLE", 1)) || ((at("PIVOT") || at("UNPIVOT")) && at("(", 1)) ||
        (at("APPROX") && at("NEAREST", 1)) || at("NEAREST"))) ||
      (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && isTable &&
       ((at("ASOF") && at("JOIN", 1)) || (at("MATCH_CONDITION") && at("(", 1)) ||
        ((at("SAMPLE") || at("TABLESAMPLE")) && (at("(", 1) || at("SYSTEM", 1) || at("BERNOULLI", 1) || at("BLOCK", 1) || at("ROW", 1))))) ||
      (lexerDialectTraits(context_.dialect).isSparkSql && isTable &&
       ((at("ASOF") && at("JOIN", 1)) ||
        ((at("VERSION") || at("TIMESTAMP")) && at("AS", 1) && at("OF", 2)) ||
        (at("FOR") && (at("SYSTEM_VERSION", 1) || at("SYSTEM_TIME", 1)) && at("AS", 2) && at("OF", 3)) ||
        ((at("PIVOT") || at("UNPIVOT")) && at("(", 1)) ||
        (at("APPROX") && at("NEAREST", 1)) || at("NEAREST"))) ||
      (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at("GO")) ||
      ((extension == SqlExtension::EdbAdvancedServer || extension == SqlExtension::OpenGauss) && at("MINUS")) ||
      (at("QUALIFY") && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::Qualify)) ||
      (isTable && historicalReadAhead()) || customAliasBoundary()) return {};
  if (isTable && (pivotAhead() || unpivotAhead())) return {};
  const auto aBegin = current().range.begin;
  const auto emitAlias = [&](std::optional<NamePart> out) {
    if (out && cstRecorder_ && previous().range.end > aBegin)
      cstRecorder_->recordSpan(isTable ? cst::SyntaxKind::TableAliasClause : cst::SyntaxKind::AliasClause, {aBegin, previous().range.end});
    return out;
  };
  auto aliasName=[&]() {
    if(!isTable && (dmlGrammar().mysql || dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) ||
                    dialectParserTraits(context_.dialect).hasImpalaStringPath) && current().kind==TokenKind::String) {
      const auto token=take();
      if(token.value.empty())fail("empty string aliases cannot be represented by this output model",DiagnosticCode::UnsupportedSyntax);
      return NamePart{token.value,true,token.range};
    }
    return namePart();
  };
  if (eat("AS")) {
    if (isTable && !tableAliasWithAS())
      fail("AS is not allowed for table aliases in this dialect");
    if (isTable) { if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) && (at("NATURAL") || at("LEFT") || at("RIGHT") || at("FULL") || at("INNER") || at("OUTER") || at("CROSS"))) { const auto kw = take(); return emitAlias(NamePart{kw.value, false, kw.range}); } if (context_.options.extension == SqlExtension::DatabricksSql && at("WINDOW")) { const auto kw = take(); return emitAlias(NamePart{kw.value, false, kw.range}); } return emitAlias(declaredAlias()); } if (context_.options.extension == SqlExtension::DatabricksSql && at("WINDOW")) { const auto kw = take(); return emitAlias(NamePart{kw.value, false, kw.range}); }
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres))
      return emitAlias(namePart(true));
    return emitAlias(aliasName());
  }
  if (!isTable && dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres)) {
    if (bareProjectionAliasToken()) return emitAlias(namePart(true));
    if (current().kind==TokenKind::Word && cursor_+1<tokens_.size() &&
        (tokens_[cursor_+1].kind==TokenKind::End || at(";",1) || at(")",1) || at(",",1)))
      fail("keyword requires AS for a projection label, or the following clause is incomplete");
    return {};
  }
  if (isTable && dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && !nameToken() &&
      current().kind==TokenKind::Word && cursor_+1<tokens_.size() &&
      (tokens_[cursor_+1].kind==TokenKind::End || at(";",1) || at(")",1) || at(",",1)))
    fail("a PostgreSQL table alias requires a permitted identifier or quotes; the following clause may be incomplete");
  if (isTable && dialectParserTraits(context_.dialect).hasMariaDbParserRules && ((at("PROCEDURE") && at("ANALYSE", 1)) || (at("OFFSET") && (at("ROW", 2) || at("ROWS", 2))))) return {};
  if (nameToken() || (!isTable && (dmlGrammar().mysql || dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer)) && current().kind==TokenKind::String)) {
    if (isTable && nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
      nameCompletionProbe_->implicitAlias = true;
    return emitAlias(aliasName());
  }
  return {};
}
ClickHouseSampleRatio Parser::clickHouseSampleRatio() {
  const auto begin = current().range.begin;
  const auto number = [&]() {
    const auto &token = current();
    if (token.kind != TokenKind::Number || token.value.empty() ||
        token.value.front() == '.' || token.value.find_first_not_of("0123456789.eE+-") != std::string::npos)
      fail("SAMPLE requires an unsigned number or a ratio");
    if (token.value.size() > 128)
      fail("SAMPLE number exceeds local size limit", DiagnosticCode::ResourceLimit);
    return take().value;
  };
  ClickHouseSampleRatio ratio;
  ratio.numerator = number();
  if (eat("/")) ratio.denominator = number();
  ratio.origin = {begin, previous().range.end};
  return ratio;
}

void Parser::defaultNamedTableReference(ModelTable &table, bool allowWildcard, NameCompletionKind role) {
  // T-SQL database..object keeps an omitted schema slot. Restrict it to
  // relation references. Other name grammars have separate rules.
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at(".", 1) && at(".", 2)) {
    noteReferencedName(role);
    QualifiedName parts;
    parts.push_back(namePart());
    expect(".");
    const auto gap = current().range.begin;
    parts.push_back({"", false, {gap, gap}});
    expect(".");
    noteReferencedName(role);
    parts.push_back(namePart(true));
    setTableName(table, context_.dialect, parts);
    return;
  }
  setTableName(table, context_.dialect, qualifiedName(allowWildcard, role));
}

ModelTable Parser::table(JoinKind kind, bool updateTarget, bool allowDeleteWildcard,
                         SqlServerHintSite hintSite, bool rowSource) {
  auto start = current().range.begin;
  ModelTable source;
  source.join = kind;
  const auto relationAlias = [&]() -> std::optional<NamePart> {
    if (hintSite == SqlServerHintSite::Delete && dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) &&
        context_.options.extension == SqlExtension::None && at("RETURN") &&
        cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind != TokenKind::End &&
        !at(";", 1) && !at("WHERE", 1) && !at("FROM", 1) && !at("USING", 1) &&
        !at("RETURN", 1) && !at("RETURNING", 1))
      return {};
    return alias(true);
  };
  const auto readColumnAliases = [&] {
    expect("(");
    do {
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("relation column alias limit exceeded", DiagnosticCode::ResourceLimit);
      const auto a = declaredAlias();
      source.columnAliases.push_back(canonicalIdentifier(context_.dialect, a.text, a.quoted));
      source.columnAliasOrigins.push_back(a.range);
    } while (eat(","));
    expect(")");
  };
  if (dialectParserTraits(context_.dialect).hasH2ParserRules && rowSource)
    if (const auto function = h2RowFunctionAhead()) return h2RowFunctionSource(kind, *function);
  if (eat("(")) {
    const auto groupBegin = previous().range.begin;
    const bool constructor = (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) || dialectParserTraits(context_.dialect).supportsConnectBy) && at("VALUES");
    if (constructor) {
      ModelStatement values;
      values.origin.begin = current().range.begin;
      values.sqlServerValueConstructor = true;
      valueRows(values);
      values.origin.end = previous().range.end;
      source.query = storeQuery(std::move(values));
    } else if (context_.options.extension == SqlExtension::DuckDb && (at("PIVOT") || at("UNPIVOT"))) {
      const auto pivotBegin = current().range.begin;
      int pDepth = 0;
      while (current().kind != TokenKind::End) {
        if (at("(")) ++pDepth;
        else if (at(")")) { if (pDepth == 0) break; --pDepth; }
        take();
      }
      ModelStatement pivotQuery;
      pivotQuery.kind = StatementKind::Select;
      pivotQuery.origin = {pivotBegin, previous().range.end};
      pivotQuery.projections.push_back({node(ExprKind::Star, pivotQuery.origin, "", {}, {}), {}});
      source.query = storeQuery(std::move(pivotQuery));
    } else {
      source.query = nestedQuery();
    }
    expect(")");
    if (cstRecorder_ && previous().range.end > groupBegin) {
      cstRecorder_->recordSpan(
          constructor ? cst::SyntaxKind::ParenthesizedGroup : cst::SyntaxKind::SubqueryExpression,
          {groupBegin, previous().range.end});
    }
    oracleFlashbackClause(source, rowSource);
    if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
    if (source.alias.empty() && dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at("FOR") && at("PATH", 1)) {
      take(); take();
      if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
    }
    tableRevisionAfterAlias(source, rowSource);
  if (dialectParserTraits(context_.dialect).hasTrinoParserRules && rowSource && eat("TABLESAMPLE")) { const auto tsB = previous().range.begin; (void)(eat("BERNOULLI") || eat("SYSTEM")); if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } } if (cstRecorder_ && previous().range.end > tsB) cstRecorder_->recordSpan(cst::SyntaxKind::TableSamplingClause, {tsB, previous().range.end}); }
    if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && rowSource &&
        (at("SAMPLE") || at("TABLESAMPLE"))) {
      take();
      (void)(eat("SYSTEM") || eat("BLOCK") || eat("BERNOULLI") || eat("ROW"));
      if (at("(")) {
        expect("(");
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) --depth;
          take();
        }
      }
      if (eat("REPEATABLE") || eat("SEED")) {
        if (at("(")) {
          expect("(");
          int depth = 1;
          while (depth > 0 && current().kind != TokenKind::End) {
            if (at("(")) ++depth;
            else if (at(")")) --depth;
            take();
          }
        }
      }
      if (source.alias.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
    }
    if ((context_.options.extension == SqlExtension::DuckDb || lexerDialectTraits(context_.dialect).isSparkSql) &&
        !updateTarget && (at("PIVOT") || at("UNPIVOT")) && at("(", 1)) {
      take();
      expect("(");
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
      if (source.alias.empty() && !atSelectClauseBoundary() && !atJoinBoundary())
        if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
    }
  if (context_.options.extension == SqlExtension::DuckDb && rowSource && at("USING") && at("SAMPLE", 1)) {
    take(); take();
    while (current().kind != TokenKind::End && !at(";") && !at(",") && !at(")") && !atSelectClauseBoundary() && !atJoinBoundary()) {
      if (at("(")) {
        take();
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) { if (--depth == 0) break; }
          take();
        }
        expect(")");
      } else take();
    }
    source.sourceRange.end = previous().range.end;
  }
    const bool aliasAfterTransform=dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) ||
        (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && context_.options.calciteExtensions);
    // A completion probe can use the output of a derived source while
    // the alias is still unwritten. Normal parsing keeps the dialect rule.
    if (source.alias.empty() && !(rowSource && nameCompletionProbe_) &&
        context_.options.extension != SqlExtension::ClickHouse &&
        dialectParserTraits(context_.dialect).requiresDerivedTableAlias && context_.options.extension != SqlExtension::MariaDbOracle &&
        !(aliasAfterTransform && (pivotAhead() || unpivotAhead())))
      fail("derived tables require an alias in this supported subset");
    if (at("(")) {
      if (source.alias.empty()) fail("derived column alias lists require a relation alias");
      if (!allowsDerivedColumnAliases(context_.dialect) && !dialectParserTraits(context_.dialect).supportsConnectBy)
        fail("derived table column aliases are unavailable for this dialect baseline",
             DiagnosticCode::UnsupportedSyntax);
      readColumnAliases();
    }
    if (constructor && source.columnAliases.empty())
      fail("SQL Server derived VALUES requires a name for each output column",
           DiagnosticCode::InvalidQueryShape);
    if (tableIndexHintAhead()) fail("index hints require a named table source");
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at("WITH") && at("(", 1))
      fail("SQL Server table hints require a named source");
    pivotClause(source);
    unpivotClause(source);
    if (dialectParserTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsMatchRecognize) rowMatchClause(source);
    source.sourceRange = {start, previous().range.end};
    return source;
  }
  const bool only = dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && eat("ONLY");
  const bool parenthesized = only && eat("(");
  const auto nameRole = rowSource ? NameCompletionKind::RowSource : NameCompletionKind::Relation;
  if (!sqlServerTableVariableName(source, nameRole))
    namedTableReference(source, allowDeleteWildcard, nameRole);
  oracleDatabaseLinkReference(source);
  const bool deletePartitionAfterAlias = allowDeleteWildcard && dialectParserTraits(context_.dialect).supportsColonAssign &&
      context_.options.extension == SqlExtension::None;
  if (!deletePartitionAfterAlias) mysqlPartitionSelection(source);
  oraclePartitionSelection(source);
  if (context_.options.extension == SqlExtension::DuckDb && rowSource && at("AT") && at("(", 1)) {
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
  if (parenthesized)
    expect(")");
  if (only)
    source.inheritance = TableInheritance::Only;
  else if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && eat("*"))
    source.inheritance = TableInheritance::IncludeDescendants;
  if (hintSite == SqlServerHintSite::Merge) sqlServerTableHints(source, hintSite);
  oracleFlashbackClause(source, rowSource);
  tableRevision(source, rowSource);
  if (rowSource) tiDbTableSnapshot(source, true);
  if (!(dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectParserTraits(context_.dialect).hasTrinoParserRules || context_.options.extension == SqlExtension::BigQuery) || !at("TABLESAMPLE"))
    if (!dialectParserTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsMatchRecognize || !at("MATCH_RECOGNIZE"))
      if ((!updateTarget || !dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || !at("SET")) &&
          !(deletePartitionAfterAlias && at("PARTITION")) && !tableIndexHintAhead() &&
          !(dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && at("WITH")) && !tiDbSnapshotAhead())
        if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
  // Named FROM items (including CTE references) can rename a prefix of
  // their output columns. DML targets have a different alias grammar.
  if (rowSource && ((dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && (usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::CockroachDb || context_.options.extension == SqlExtension::OpenGauss || context_.options.extension == SqlExtension::YugabyteDb)) || dialectParserTraits(context_.dialect).hasH2ParserRules) &&
      !source.alias.empty() && at("("))
    readColumnAliases();
  tableRevisionAfterAlias(source, rowSource);
  if (dialectParserTraits(context_.dialect).hasTrinoParserRules && rowSource && eat("TABLESAMPLE")) { const auto tsB = previous().range.begin; (void)(eat("BERNOULLI") || eat("SYSTEM")); if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } } if (cstRecorder_ && previous().range.end > tsB) cstRecorder_->recordSpan(cst::SyntaxKind::TableSamplingClause, {tsB, previous().range.end}); }
  if (context_.options.extension == SqlExtension::DuckDb && rowSource && at("USING") && at("SAMPLE", 1)) {
    take(); take();
    while (current().kind != TokenKind::End && !at(";") && !at(",") && !at(")") && !atSelectClauseBoundary() && !atJoinBoundary()) {
      if (at("(")) {
        take();
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) { if (--depth == 0) break; }
          take();
        }
        expect(")");
      } else take();
    }
    source.sourceRange.end = previous().range.end;
  }
  if (rowSource) tiDbTableSnapshot(source, false);
  if (deletePartitionAfterAlias) {
    mysqlPartitionSelection(source);
    if (!source.partitionSelection.empty() && (at("AS") || nameToken()))
      fail("single-table DELETE aliases must precede PARTITION");
  }
  tableIndexHints(source, allowDeleteWildcard);
  if (!source.indexHints.empty() && at("AS"))
    fail("table aliases must precede index hints");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && hintSite != SqlServerHintSite::Merge) {
    const bool legacy = sqlServerLegacyHintAhead();
    sqlServerTableHints(source, hintSite);
    if (legacy && source.alias.empty() && !source.sqlServerHints.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
    if (!source.sqlServerHints.empty() && at("AS")) fail("SQL Server aliases precede WITH table hints");
  }
  if (hintSite == SqlServerHintSite::From || hintSite == SqlServerHintSite::Update) dialectTableHints();
  if ((context_.options.extension == SqlExtension::DuckDb || lexerDialectTraits(context_.dialect).isSparkSql) &&
      !updateTarget && (at("PIVOT") || at("UNPIVOT")) && at("(", 1)) {
    take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    if (source.alias.empty() && !atSelectClauseBoundary() && !atJoinBoundary())
      if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
  }
  if (!updateTarget && context_.options.extension == SqlExtension::ClickHouse) {
    if (at("(")) {
      expect("(");
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
      if (source.alias.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
    }
    source.finalRead = eat("FINAL"); if (source.finalRead && cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    if (eat("SAMPLE")) { const auto sBegin = previous().range.begin;
      ClickHouseSampling sampling{clickHouseSampleRatio(), {}};
      if (eat("OFFSET")) sampling.offset = clickHouseSampleRatio();
      if (at("+") || at("-") || at("*") || at("/"))
        fail("SAMPLE accepts a numeric literal or ratio, not an arithmetic expression");
      if (cstRecorder_ && previous().range.end > sBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ClickHouseSamplingClause, {sBegin, previous().range.end}); source.clickHouseSampling = std::move(sampling);
    }
  }
  if (!updateTarget && lexerDialectTraits(context_.dialect).isSparkSql &&
      (((at("VERSION") || at("TIMESTAMP")) && at("AS", 1) && at("OF", 2)) ||
       (at("FOR") && (at("SYSTEM_VERSION", 1) || at("SYSTEM_TIME", 1)) && at("AS", 2) && at("OF", 3)))) {
    const auto ttBegin = current().range.begin; if (at("FOR")) take();
    take(); take(); take();
    (void)expression(); if (cstRecorder_ && previous().range.end > ttBegin) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {ttBegin, previous().range.end});
    if (source.alias.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
  }
  if (!updateTarget && (lexerDialectTraits(context_.dialect).isSparkSql || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isTiDb) && at("TABLESAMPLE") && (at("(", 1) || at("REGIONS", 1) || at("BUCKETS", 1) || at("BERNOULLI", 1) || at("SYSTEM", 1))) {
    take(); if (eat("REGIONS") || eat("BUCKETS") || eat("BERNOULLI") || eat("SYSTEM")) { if (!at("(")) { if (source.alias.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a); } } if (at("(")) {
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    if (eat("REPEATABLE") && at("(")) { expect("("); int rd = 1; while (rd > 0 && current().kind != TokenKind::End) { if (at("(")) ++rd; else if (at(")")) --rd; take(); } } if (source.alias.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a); }
  }
  if (!updateTarget && (dialectParserTraits(context_.dialect).hasSnowflakeParserRules ||
                        (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("SAMPLE") &&
                         (at("(", 1) || (at("BLOCK", 1) && at("(", 2))))) &&
      (at("TABLESAMPLE") || at("SAMPLE"))) {
    take();
    const bool system = eat("SYSTEM") || eat("BLOCK");
    if (!system) (void)(eat("BERNOULLI") || eat("ROW"));
    if (eat("(")) {
      std::uint32_t rate = 0;
      if (current().kind == TokenKind::Number) {
        const auto token = take();
        const auto point = token.value.find('.');
        const auto whole = token.value.substr(0, point);
        auto fraction = point == std::string::npos ? std::string{} : token.value.substr(point + 1);
        if (whole.size() <= 3 && whole.find_first_not_of("0123456789") == std::string::npos &&
            fraction.find_first_not_of("0123456789") == std::string::npos) {
          fraction.resize(3, '0');
          const auto w = whole.empty() ? std::optional<int>(0) : parseStrictInt(whole);
          const auto f = parseStrictInt(fraction);
          if (w && f) {
            const auto parsed = static_cast<std::uint64_t>(*w * 1000 + *f);
            rate = static_cast<std::uint32_t>(std::min<std::uint64_t>(parsed, TableSampling::full));
          }
        }
      } else if (!at(")")) {
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) { if (--depth == 0) break; }
          take();
        }
      }
      if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && eat(","))
        while (!at(")") && current().kind != TokenKind::End) take();
      (void)eat("ROWS");
      expect(")");
      source.sampling = TableSampling{rate, {}, system ? TableSamplingMethod::System : TableSamplingMethod::Bernoulli};
      if (eat("REPEATABLE") || eat("SEED")) {
        expect("(");
        int depth = 1;
        while (depth > 0 && current().kind != TokenKind::End) {
          if (at("(")) ++depth;
          else if (at(")")) --depth;
          take();
        }
      }
    }
    if (source.alias.empty()) if (const auto a = relationAlias()) setTableAlias(source, context_.dialect, *a);
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && eat("TABLESAMPLE")) {
    const auto tsBegin = previous().range.begin; const auto method = eat("SYSTEM") ? TableSamplingMethod::System : TableSamplingMethod::Bernoulli;
    if (method == TableSamplingMethod::Bernoulli && !eat("BERNOULLI"))
      fail("supported TABLESAMPLE methods are BERNOULLI and SYSTEM", DiagnosticCode::UnsupportedSyntax);
    if (method == TableSamplingMethod::System && !usesCoreSqlGrammar(context_.options.extension))
      fail("SYSTEM sampling is only modeled for PostgreSQL", DiagnosticCode::UnsupportedSyntax);
    expect("(");
    const auto token=current();
    if (token.kind!=TokenKind::Number || token.value.size()>7)
      fail("TABLESAMPLE requires a constant percentage in the range 0 to 100");
    const auto point=token.value.find('.');
    const auto whole=token.value.substr(0,point);
    auto fraction=point==std::string::npos?std::string{}:token.value.substr(point+1);
    if (whole.size()>3 || fraction.size()>3 ||
        whole.find_first_not_of("0123456789")!=std::string::npos ||
        fraction.find_first_not_of("0123456789")!=std::string::npos)
      fail("TABLESAMPLE requires a decimal percentage with at most three fractional digits");
    fraction.resize(3,'0');
    const auto w = whole.empty() ? std::optional<int>(0) : parseStrictInt(whole);
    const auto f = parseStrictInt(fraction);
    if (!w || !f) fail("TABLESAMPLE requires a decimal percentage with at most three fractional digits");
    const auto rate=static_cast<std::uint32_t>(*w*1000+*f);
    if (rate>TableSampling::full) fail("TABLESAMPLE percentage exceeds 100");
    source.sampling=TableSampling{rate,{},method};
    take(); if (context_.options.extension == SqlExtension::DuckDb) (void)(eat("%") || eat("PERCENT") || eat("ROWS"));
    expect(")");
    if (eat("REPEATABLE")) {
      expect("(");
      const bool negative=eat("-");
      if (!negative) eat("+");
      if (current().kind!=TokenKind::Number || current().value.size()>9 ||
          current().value.find_first_not_of("0123456789")!=std::string::npos)
        fail("REPEATABLE requires a bounded signed integer seed");
      const auto seed = parseStrictInt64(take().value).value_or(0);
      source.sampling->repeatable=negative?-seed:seed;
      expect(")");
    } if (cstRecorder_ && previous().range.end > tsBegin) cstRecorder_->recordSpan(cst::SyntaxKind::TableSamplingClause, {tsBegin, previous().range.end});
  }
  rowMatchClause(source);
  pivotClause(source);
  unpivotClause(source);
  source.sourceRange = {start, previous().range.end};
  return source;
}
std::string tableSamplePercent(std::uint32_t rate) {
  auto whole=std::to_string(rate/1000);
  if (rate%1000) {
    auto fraction=std::to_string(1000+rate%1000).substr(1);
    while (fraction.back()=='0') fraction.pop_back();
    whole+='.'+fraction;
  }
  return whole;
}
void Parser::valueRows(ModelStatement &s) {
  CstSpanGuard valuesGuard(*this, cst::SyntaxKind::ValuesClause, current().range.begin); expect("VALUES");
  s.valuesQuery = true;
  do {
    if (dialectParserTraits(context_.dialect).supportsColonAssign && context_.options.extension != SqlExtension::ClickHouse) expect("ROW"); else if (syntaxDialectTraits(context_.dialect).isTiDb) (void)eat("ROW");
    const auto rowBegin = current().range.begin;
    const bool enclosed = eat("(");
    if (!enclosed && !dialectParserTraits(context_.dialect).allowsUnparenthesizedValuesRow)
      fail("expected '('");
    std::vector<ExprId> row;
    do {
      const auto cell = expression();
      requireScalar(cell);
      row.push_back(cell);
    } while (enclosed && eat(","));
    if (enclosed) {
      expect(")");
      if (cstRecorder_ && previous().range.end > rowBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::ParenthesizedGroup,
                                 {rowBegin, previous().range.end});
      }
    }
    s.rows.push_back(std::move(row));
  } while (eat(",") && !(context_.options.extension == SqlExtension::DuckDb && at(")")));
}
QueryId Parser::nestedCteBody() {
  // Only the active dialect should reserve a statement on each recursive path.
  if (context_.options.extension == SqlExtension::FabricWarehouse && at("WITH"))
    return fabricCteBody();
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) && (!queryAhead() || at("WITH")))
    return postgresCteBody();
  return nestedQuery();
}
QueryId Parser::fabricCteBody() {
  const auto begin = current().range.begin;
  bool recursive = false;
  DepthGuard guard(depth_);
  if (depth_ >= context_.options.limits.nesting || detail::lowCompilerStack())
    fail("query nesting limit exceeded", DiagnosticCode::ResourceLimit);
  CompletionCteScope completionCtes(completionCtes_);
  auto ctes = withClause(recursive);
  return storeQuery(select(true, false, false, false, std::string::npos,
                           SelectWith{begin, recursive, std::move(ctes)}));
}
QueryId Parser::postgresCteBody() {
  if (depth_ >= context_.options.limits.nesting || detail::lowCompilerStack())
    fail("CTE statement nesting limit exceeded",DiagnosticCode::ResourceLimit);
  if (at("MERGE") && !context_.options.postgresAtLeast(17))
    fail("MERGE in a CTE requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
  DepthGuard guard(depth_);
  auto body=statement(true);
  if (body.kind!=StatementKind::Select && body.kind!=StatementKind::Insert &&
      body.kind!=StatementKind::Update && body.kind!=StatementKind::Delete && body.kind!=StatementKind::DialectDataTransfer &&
      (body.kind!=StatementKind::Merge || !usesCoreSqlGrammar(context_.options.extension)))
    fail("PostgreSQL CTE body requires SELECT or a data-modifying statement",
         DiagnosticCode::UnsupportedSyntax);
  return storeQuery(std::move(body));
}
ModelStatement Parser::select(bool nested, bool embedded, bool setOperand, bool mysqlParenthesizedResult,
                               std::size_t mySqlCteBase, std::optional<SelectWith> prefix, bool setDestinationAllowed) {
  if (depth_ >= context_.options.limits.nesting || detail::lowCompilerStack())
    fail("query nesting limit exceeded", DiagnosticCode::ResourceLimit);
  DepthGuard guard(depth_);
  windowScopes_.push_back(std::make_unique<WindowScope>());
  struct LeaveScope {
    decltype(windowScopes_) &scopes;
    ~LeaveScope() { scopes.pop_back(); }
  } leave{windowScopes_};
  const auto begin = prefix ? prefix->begin : current().range.begin;
  if (nested && !prefix && at("WITH") && context_.options.extension == SqlExtension::FabricWarehouse)
    fail("a Fabric Warehouse nested WITH belongs inside another CTE", DiagnosticCode::UnsupportedSyntax);
  const bool nativeMysql = dialectParserTraits(context_.dialect).supportsColonAssign && context_.options.extension == SqlExtension::None;
  const bool mariaDbLayered = syntaxDialectTraits(context_.dialect).isMariaDb && context_.options.extension == SqlExtension::None;
  const bool mysqlOuterResult = (!nested && !embedded) || mysqlParenthesizedResult;
  ModelStatement s;
  bool recursive = prefix && prefix->recursive;
  CompletionCteScope completionCtes(completionCtes_, mySqlCteBase != std::string::npos);
  if (nativeMysql && mySqlCteBase == std::string::npos) mySqlCteBase = completionCtes.size;
  std::vector<BasicClickHouseScalar<std::string>> scalars;
  auto outerCtes = prefix ? std::move(prefix->ctes) : withClause(recursive, mySqlCteBase, &scalars);
  const bool supportsLayeredTail = nativeMysql &&
      featureStatus(context_.dialect, context_.options, SqlFeature::MySqlLayeredQueryTail) == FeatureStatus::Available;
  if (specializedSelect(s)) {
    if (!outerCtes.empty() || setOperand)
      fail("Vitess SELECT NEXT requires a query without a preceding WITH or a direct set operator");
    if (!embedded && current().kind != TokenKind::End && !at(";") && !(nested && at(")")))
      fail("unexpected clause after Vitess SELECT NEXT");
    s.origin = {begin, previous().range.end};
    return s;
  }
  const bool parenthesized = eat("(");
  if (parenthesized) {
    const auto open = previous().range.begin;
    s = select(true, false, false, mysqlOuterResult, mySqlCteBase);
    expect(")");
    if (cstRecorder_ && previous().range.end > open) {
      cstRecorder_->recordSpan(cst::SyntaxKind::SubqueryExpression, {open, previous().range.end});
    }
    const bool innerTailBoundary = s.ext().mySqlQueryGroup && s.ext().mySqlQueryGroup->layeredTail;
    const bool layeredTail = (at("ORDER") && (!s.orderBy.empty() || s.limit || s.offset || innerTailBoundary)) ||
        (at("LIMIT") && (s.limit || s.offset || !s.rowLocks.empty() || innerTailBoundary));
    const bool outsideLock = at("FOR") || at("LOCK");
    const bool withBoundary = !outerCtes.empty() && !s.ctes.empty();
    const bool tailBoundary = layeredTail || outsideLock || (supportsLayeredTail && mySqlSelectIntoAhead());
    if ((nativeMysql || mariaDbLayered) && (withBoundary || tailBoundary)) {
      if (nativeMysql && tailBoundary && !supportsLayeredTail)
        fail("defined semantics for layered query tails require MySQL 8.0.31", DiagnosticCode::UnsupportedVersion);
      if (nativeMysql && withBoundary && !context_.options.mySqlAtLeast(8, 0, 22))
        fail("nested WITH on a parenthesized query requires MySQL 8.0.22", DiagnosticCode::UnsupportedVersion);
      const auto into = s.ext().mysqlSelectInto;
      const auto file = s.ext().mysqlFileOutput;
      if ((into && into->placement != MySqlIntoPlacement::Projection) ||
          (file && file->placement != MySqlFileOutputPlacement::Projection))
        fail("a trailing INTO must follow the outermost query tail");
      s.mutExt().mysqlFileOutput.reset();
      s.mutExt().mysqlSelectInto.reset();
      auto queryCtes = withBoundary ? std::vector<ModelStatement::CTE>{} : std::move(s.ctes);
      const bool queryRecursive = !withBoundary && std::exchange(s.recursiveWith, false);
      const SourceRange group{open, previous().range.end};
      ModelTable input;
      const auto storeInner = [&] {
        const auto id = storeQuery(std::move(s));
        s = {};
        return id;
      };
      input.query = storeInner();
      input.sourceRange = group;
      setTableAlias(input, context_.dialect, {"__quesail_query_result", false, {}});
      s.mutExt().mySqlQueryGroup = MySqlQueryGroup{group, 0, tailBoundary};
      s.mutExt().mysqlSelectInto = into;
      s.mutExt().mysqlFileOutput = file;
      s.ctes = std::move(queryCtes);
      s.recursiveWith = queryRecursive;
      s.tables.push_back(std::move(input));
      ModelRelation leaf;
      leaf.range = group;
      s.from = relation(s, std::move(leaf));
      s.projections.push_back({node(ExprKind::Star, group, {}, {}, {}), {}});
    }
    auto *scope = windowScopes_.back().get();
    for (const auto &w : s.namedWindows) {
      PendingWindow value;
      value.spec = w.specification;
      value.keys = w.keys;
      scope->definitions.emplace(windowName({w.name, false, w.origin}), value);
      scope->names.push_back({w.name, false, w.origin});
    }
    s.namedWindows.clear();
  } else if (valuesQueryAhead()) {
    valueRows(s);
  } else if (tableQueryAhead()) {
    const auto tableToken = take();
    const bool postgres = dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres);
    const bool only = postgres && eat("ONLY");
    const bool enclosed = only && eat("(");
    ModelTable source;
    source.sourceRange.begin = current().range.begin;
    setTableName(source, context_.dialect, referencedName(NameCompletionKind::TableQuery));
    source.sourceRange.end = previous().range.end;
    if (enclosed) expect(")");
    s.tableQuery = only ? TableQuerySyntax::Only : TableQuerySyntax::Table;
    if (postgres && !only && eat("*")) s.tableQuery = TableQuerySyntax::IncludeDescendants;
    ModelRelation leaf;
    leaf.range = source.sourceRange;
    s.tables.push_back(std::move(source));
    s.from = relation(s, std::move(leaf));
    s.projections.push_back({node(ExprKind::Star, tableToken.range, {}, {}, {}), {}});
    if (at("WHERE") || at("GROUP") || at("HAVING") || at("WINDOW") || at("JOIN"))
      fail("TABLE query accepts a relation, ordering, and pagination; use SELECT for this clause");
  } else {
    const auto extension = context_.options.extension;
    const bool fabric = extension == SqlExtension::FabricWarehouse;
    const bool fromFirst = (extension == SqlExtension::DuckDb || fabric) && eat("FROM");
    const auto fromRange = previous().range;
    if (fromFirst) { CstSpanGuard fromFirstGuard(*this, cst::SyntaxKind::FromClause, fromRange.begin);
      if (fabric) s.mutExt().fabricWarehouseFromFirst = fromRange;
      fromClause(s);
    }
    if (fromFirst && !at("SELECT")) {
      s.projections.push_back({node(ExprKind::Star, fromRange, {}, {}, {}), {}});
    } else {
      expect("SELECT");
      const auto selectClauseBegin = previous().range.begin;
      selectBeforeQuantifier(s);
      s.distinct = s.distinct || eat("DISTINCT") || (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && eat("UNIQUE"));
      if (!s.distinct) eat("ALL");
      s.fixedJoinOrder = false;
      if (dmlGrammar().mysql) {
        while (eat("HIGH_PRIORITY") || (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isTiDb && eat("LOW_PRIORITY")) || eat("SQL_SMALL_RESULT") || eat("SQL_BIG_RESULT") ||
               eat("SQL_BUFFER_RESULT") || eat("SQL_CACHE") || eat("SQL_NO_CACHE") ||
               eat("SQL_CALC_FOUND_ROWS") || eat("ALL") ||
               (eat("STRAIGHT_JOIN") && (s.fixedJoinOrder = true)) ||
               ((eat("DISTINCT") || eat("DISTINCTROW")) && (s.distinct = true))) {}
      }
      selectPrefix(s);
      if (extension == SqlExtension::ClickHouse && s.distinct && at("ON") && at("(", 1))
        distinctOnClause(s);
      const bool emptyPostgresTarget=(dialectSpecFor(context_.dialect).isFamily(DialectFamily::Postgres) || dialectParserTraits(context_.dialect).hasH2ParserRules) &&
        extension != SqlExtension::DuckDb && !s.distinct &&
        (at("FROM") || at("WHERE") || at("GROUP") || at("HAVING") || at("WINDOW") || at("QUALIFY") ||
         at("ORDER") || at("LIMIT") || at("OFFSET") || at("FETCH") || at("UNION") ||
         at("INTERSECT") || at("EXCEPT") || at(";") || (nested && at(")")) ||
         current().kind==TokenKind::End);
      if (!emptyPostgresTarget)
        projections(s.projections, true, nested);
      else if (recordingExpected_ && cursor_ == expectedTokenIndex_) {
        recordExpectedExpression();
        recordExpectedIdentifier();
      }
      selectAfterProjections(s, nested || ((embedded || setOperand) && !setDestinationAllowed));
      if (oracleBulkSelectAhead()) {
        if (nested || embedded || setOperand)
          fail("SELECT BULK COLLECT INTO requires the outer PL/SQL query", DiagnosticCode::InvalidQueryShape);
        expect("BULK");
        oracleOutputTargets(s.mutExt().oracleBulkSelectInto, true);
      }
      if (mySqlSelectIntoAhead()) mySqlSelectDestination(s, MySqlIntoPlacement::Projection);
      if (cstRecorder_ && previous().range.end > selectClauseBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::SelectClause,
                                 {selectClauseBegin, previous().range.end});
      }
    }
    const auto recoverClause = [&](auto &&body, ExprId *errorSlot = nullptr, std::size_t clauseBegin = 0) {
      const auto stmtByteBegin = current().range.begin;
    try {
        body();
      } catch (const ParseFailure &) {
        if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
        statementRecovered_ = true;
        syncToClauseBoundary(/*stopAtComma=*/false, /*stopAtCloseParen=*/nested);
        if (cstRecorder_ && previous().range.end > stmtByteBegin) {
          cstRecorder_->recordSpan(cst::SyntaxKind::ErrorNode, {stmtByteBegin, previous().range.end});
        }
        if (errorSlot && !*errorSlot)
          *errorSlot = makeErrorExpr({clauseBegin, current().range.begin});
      }
    };
    if (fromFirst && at("FROM")) fail("FROM-first query cannot declare a second FROM");
    const bool emptyTailAtFailedFrom =
        !fromFirst && s.projections.size() == 1 &&
        astExpr(s.projections.front().expression).kind == ExprKind::Error &&
        at("FROM") &&
        astExpr(s.projections.front().expression).origin.begin == current().range.begin &&
        (cursor_ + 1 >= tokens_.size() || tokens_[cursor_ + 1].kind == TokenKind::End ||
         at(";", 1) || (nested && at(")", 1)));
    if (emptyTailAtFailedFrom) {
      take();
    } else if (!fromFirst && eat("FROM")) {
      const auto fromBegin = previous().range.begin;
      recoverClause([&] { fromClause(s); });
      if (cstRecorder_ && previous().range.end > fromBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::FromClause, {fromBegin, previous().range.end});
      }
    }
    recoverClause([&] {
      historicalReadClause(s);
      afterSelectFrom(s);
    });
    if (!statementRecovered_ && s.tables.empty() && !requiredFromMessage().empty())
      fail(std::string(requiredFromMessage()));
    if (context_.options.extension == SqlExtension::ClickHouse && eat("PREWHERE")) {
      if (s.tables.empty()) fail("PREWHERE requires FROM");
      const auto clauseBegin = previous().range.begin;
      recoverClause([&] {
        s.prewhere = expression();
        requireScalar(s.prewhere);
      }, &s.prewhere, clauseBegin); if (cstRecorder_ && previous().range.end > clauseBegin) cstRecorder_->recordSpan(cst::SyntaxKind::PrewhereClause, {clauseBegin, previous().range.end});
    }
    if (eat("WHERE")) {
      const auto clauseBegin = previous().range.begin;
      if (auto err = recoverMissingExpression(clauseBegin, /*stopAtComma=*/false, /*stopAtCloseParen=*/nested)) {
        s.where = *err;
      } else {
        recoverClause([&] {
          s.where = expression();
          requireScalar(s.where);
        }, &s.where, clauseBegin);
      }
      if (cstRecorder_ && previous().range.end > clauseBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::WhereClause, {clauseBegin, previous().range.end});
      }
    }
    recoverClause([&] {
      hierarchyClause(s);
      rowPreferenceClause(s);
    });
    const auto havingClause = [&] {
      if (!eat("HAVING")) return;
      if (s.having) fail("duplicate HAVING clause");
      const auto clauseBegin = previous().range.begin;
      if (auto err = recoverMissingExpression(clauseBegin, /*stopAtComma=*/false, /*stopAtCloseParen=*/nested)) {
        s.having = *err;
      } else {
        recoverClause([&] {
          s.having = expression();
          requireScalar(s.having);
        }, &s.having, clauseBegin);
      }
      if (cstRecorder_ && previous().range.end > clauseBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::HavingClause, {clauseBegin, previous().range.end});
      }
    };
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle)) havingClause();
    if (eat("GROUP")) {
      const auto groupBegin = previous().range.begin;
      recoverClause([&] {
        if (!expectRecoverable("BY")) {
          syncToClauseBoundary(/*stopAtComma=*/false, /*stopAtCloseParen=*/nested);
          return;
        }
        if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("ALL")) {
          if (featureStatus(context_.dialect, context_.options, SqlFeature::OracleGroupingAll) != FeatureStatus::Available)
            fail("GROUP BY ALL requires Oracle 26ai", DiagnosticCode::UnsupportedVersion);
          s.groupByAll = eat("ALL");
        } else {
          s.groupByAll = (extension == SqlExtension::DuckDb || extension == SqlExtension::ClickHouse || extension == SqlExtension::BigQuery || fabric || dialectParserTraits(context_.dialect).hasSnowflakeParserRules || lexerDialectTraits(context_.dialect).isSparkSql || dialectParserTraits(context_.dialect).supportsConnectBy) && eat("ALL");
          if (dialectParserTraits(context_.dialect).hasTrinoParserRules && (at("ALL") || at("DISTINCT"))) { take(); }
        }
        const bool sqlServerGroupAll = !s.groupByAll && dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer) && !fabric && eat("ALL") && !at(",") && !at(";") && current().kind != TokenKind::End;
        const bool pgGroupAll = !s.groupByAll && handlePostgresGroupingQuantifier(
            *this, context_, s, tokens_, cursor_,
            [&](std::string_view w, std::size_t a) { return at(w, a); },
            [&]() { return take(); },
            [&](const std::string &m, DiagnosticCode c) { fail(m, c); }, cstRecorder_);
        if (!s.groupByAll && !pgGroupAll) {
          if (!dialectGroupingClause(s)) groupingClause(s);
          (void)sqlServerGroupAll;
        } else if (s.groupByAll && at(",")) {
          fail("GROUP BY ALL cannot be mixed with explicit grouping keys");
        }
      });
      if (cstRecorder_ && previous().range.end > groupBegin) {
        cstRecorder_->recordSpan(cst::SyntaxKind::GroupByClause, {groupBegin, previous().range.end});
      }
    }
    recoverClause([&] { beforeSelectHaving(s); });
    havingClause();
    const auto qualifyClause = [&] {
      if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::Qualify) || !eat("QUALIFY")) return;
      const auto clauseBegin = previous().range.begin;
      if (auto err = recoverMissingExpression(clauseBegin, /*stopAtComma=*/false, /*stopAtCloseParen=*/nested)) {
        s.qualify = *err;
      } else {
        recoverClause([&] {
          s.qualify = extension == SqlExtension::StarRocks ? starRocksQualify(s) : expression();
          requireScalar(s.qualify);
        }, &s.qualify, clauseBegin); if (cstRecorder_ && previous().range.end > clauseBegin) cstRecorder_->recordSpan(cst::SyntaxKind::QualifyClause, {clauseBegin, previous().range.end});
      }
    };
    if (dialectParserTraits(context_.dialect).hasGoogleSqlParserRules) qualifyClause();
    recoverClause([&] { windowClause(s); });
    if (!dialectParserTraits(context_.dialect).hasGoogleSqlParserRules) qualifyClause();
    recoverClause([&] { selectAfterBody(s); });
    if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && at("MODEL")) {
      recoverClause([&] {
        const auto modelBegin = take().range.begin;
        while (current().kind != TokenKind::End && !at(";") && !at(")") && !(at("ORDER") && at("BY", 1)) &&
               !at("UNION") && !at("INTERSECT") && !at("EXCEPT") && !at("MINUS") &&
               !at("FETCH") && !at("OFFSET") && !at("FOR")) {
          if (at("(") || at("[")) {
            const char *open = at("(") ? "(" : "[", *close = at("(") ? ")" : "]";
            take();
            for (int d = 1; d > 0 && current().kind != TokenKind::End; take()) {
              if (at(open)) ++d;
              else if (at(close)) --d;
            }
          } else take();
        } if (cstRecorder_ && previous().range.end > modelBegin) cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {modelBegin, previous().range.end});
      });
    }
  }
  s.origin.begin = begin;
  s.origin.end = previous().range.end;
  if (context_.options.extension == SqlExtension::ClickHouse && !parenthesized &&
      (at("ORDER") || at("LIMIT") || at("SETTINGS"))) {
    int pDepth = 0;
    bool hasSetOp = false;
    for (std::size_t off = 0; cursor_ + off < tokens_.size(); ++off) {
      if (at(";", off)) break;
      if (at("(", off)) ++pDepth;
      else if (at(")", off)) { if (pDepth == 0) break; --pDepth; }
      else if (pDepth == 0 && (at("UNION", off) || at("INTERSECT", off) || at("EXCEPT", off))) {
        hasSetOp = true;
        break;
      }
    }
    if (hasSetOp) {
      const auto recoverChTail = [&](auto &&body) {
        try { body(); } catch (const ParseFailure &) {
          if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
          statementRecovered_ = true;
          syncToClauseBoundary(/*stopAtComma=*/false, /*stopAtCloseParen=*/nested);
        }
      };
      recoverChTail([&] { orderBy(s); });
      recoverChTail([&] { queryTail(s); });
    }
  }
  const bool compound = !setOperand && setPrecedence() != 0;
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) && (setOperand || compound) &&
      s.limitSyntax == LimitSyntax::FirebirdRows)
    fail("Firebird UNION operands require FIRST/SKIP or OFFSET/FETCH; ROWS applies to the whole UNION");
  if ((setOperand || compound) && s.limitWithTies && s.orderBy.empty() &&
      dialectSpecFor(context_.dialect).isFamily(DialectFamily::SqlServer))
    fail("TOP WITH TIES in a set operand requires its own ORDER BY");
  if (compound) {
    resolveWindows(s);
    const bool allowDestination = !nested && !embedded && context_.options.extension == SqlExtension::FabricWarehouse;
    setTail(s, 0, mysqlOuterResult, mySqlCteBase, allowDestination);
  }
  if (!outerCtes.empty() || !scalars.empty()) {
    if (!s.ctes.empty() || !s.ext().clickHouseScalars.empty())
      fail("nested WITH scopes on a parenthesized query require a separate "
           "wrapper",
           DiagnosticCode::UnsupportedSyntax);
    s.ctes = std::move(outerCtes);
    s.mutExt().clickHouseScalars = std::move(scalars);
    s.recursiveWith = recursive;
  }
  if (setOperand) {
    resolveWindows(s);
    return s;
  }
  if (!nativeMysql && !mariaDbLayered && parenthesized && !compound &&
      (!s.orderBy.empty() || s.ext().fabricWarehouseOrderAll || s.limit || s.offset || s.rowNumberRange ||
       (dialectParserTraits(context_.dialect).supportsColonAssign && !s.rowLocks.empty())) &&
      (at("ORDER") || at("LIMIT") || at("OFFSET") || at("FETCH") ||
       (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) && at("ROWS"))))
    fail("outer clauses on an already limited parenthesized query require a "
         "wrapper",
         DiagnosticCode::UnsupportedSyntax);
  const bool writtenOuterPage = at("ORDER") || at("LIMIT");
  const auto recoverTailClause = [&](auto &&body) {
    const auto tailErrBegin = current().range.begin;
    try {
      body();
    } catch (const ParseFailure &) {
      if (!recoveryEnabled_ || !recoveryBudgetRemaining()) throw;
      statementRecovered_ = true;
      syncToClauseBoundary(/*stopAtComma=*/false, /*stopAtCloseParen=*/nested);
      if (cstRecorder_ && previous().range.end > tailErrBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::ErrorNode, {tailErrBegin, previous().range.end});
    }
  };
  const auto orderCursorStart = cursor_;
  const auto orderByteStart = current().range.begin;
  recoverTailClause([&] {
    beforeSelectOrder(s);
    orderBy(s);
  });
  if (cstRecorder_ && cursor_ > orderCursorStart &&
      previous().range.end > orderByteStart &&
      (!s.orderBy.empty() || s.ext().fabricWarehouseOrderAll || statementRecovered_)) {
    cstRecorder_->recordSpan(cst::SyntaxKind::OrderByClause, {orderByteStart, previous().range.end});
  }
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Firebird) && s.setOperation)
    for (const auto &order : s.orderBy) {
      const auto &value = astExpr(order.expression);
      if (value.kind == ExprKind::Number && value.value.find_first_not_of("0123456789") == std::string::npos)
        continue;
      failAt(DiagnosticCode::InvalidQueryShape, value.origin,
                      "Firebird UNION ORDER BY requires a column position");
    }
  if (dialectParserTraits(context_.dialect).supportsColonAssign && parenthesized && !s.rowLocks.empty() &&
      (at("FOR") || at("LOCK")))
    fail("outer locking on an already locked query requires a separate query block");
  const auto tailCursorStart = cursor_;
  const auto tailByteStart = current().range.begin;
  if (nativeMysql) {
    recoverTailClause([&] { pagination(s); });
    if (dialectParserTraits(context_.dialect).hasMariaDbParserRules && at("PROCEDURE") && at("ANALYSE", 1)) { take(); take(); if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } } }
    // MySQL binds a compound query's trailing lock to its last SELECT,
    // including when the final operand was parenthesized.
    auto *last = &s;
    while (const auto input = mySqlRowLockInput(*last)) last = &astQueryMut(input);
    if (mySqlSelectIntoAhead()) mySqlSelectDestination(s, MySqlIntoPlacement::Trailing);
    if (parenthesized && !compound && !writtenOuterPage && !supportsLayeredTail && (at("FOR") || at("LOCK")))
      fail("an external locking suffix on a parenthesized query requires MySQL 8.0.31", DiagnosticCode::UnsupportedVersion);
    const auto previousLocks = last->rowLocks.size();
    lockingRead(*last);
    const auto newLocks = last->rowLocks.size() - previousLocks;
    if (s.setOperation) s.setOperation->mySqlTrailingRowLocks += newLocks;
    if (s.ext().mySqlQueryGroup) s.mutExt().mySqlQueryGroup->trailingRowLocks += newLocks;
    if (mySqlSelectIntoAhead()) {
      const auto trailingLocks = last == &s ? s.rowLocks.size() : mySqlRowLockSuffixCount(s);
      if (trailingLocks && !context_.options.mySqlAtLeast(8, 0, 20))
        fail("INTO after a row lock requires MySQL 8.0.20 or later", DiagnosticCode::UnsupportedVersion);
      mySqlSelectDestination(s, MySqlIntoPlacement::Trailing);
    }
    if ((s.ext().mysqlFileOutput || s.ext().mysqlSelectInto) && !mysqlOuterResult) {
      const auto range = s.ext().mysqlFileOutput ? s.ext().mysqlFileOutput->origin : s.ext().mysqlSelectInto->origin;
      failAt(DiagnosticCode::InvalidQueryShape, range,
                      "INTO belongs to the outer SELECT result");
    }
  } else if (mariaDbLayered && mySqlSelectIntoAhead()) {
    mySqlSelectDestination(s, MySqlIntoPlacement::Trailing);
  } else if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Db2) && embedded) {
    pagination(s); // An INSERT source's isolation suffix belongs to the INSERT.
  } else {
    recoverTailClause([&] { queryTail(s); }); if (mysqlFileOutputAhead()) mySqlSelectDestination(s, MySqlIntoPlacement::Trailing); if (context_.options.extension == SqlExtension::OpenGauss && at("INTO") && (at("@", 1) || (cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Variable))) { take(); do { if (eat("@")) (void)namePart(); else take(); } while (eat(",")); }
  }
  if (cstRecorder_ && cursor_ > tailCursorStart &&
      (s.limit || s.offset || s.rowNumberRange || s.limitBy) &&
      previous().range.end > tailByteStart) {
    cstRecorder_->recordSpan(s.limitBy && !s.limit && !s.offset && !s.rowNumberRange ? cst::SyntaxKind::LimitByClause : cst::SyntaxKind::LimitClause, {tailByteStart, previous().range.end});
  }
  if (s.ext().fabricWarehouseSnapshot && (nested || setOperand || setPrecedence() != 0)) {
    failAt(DiagnosticCode::UnsupportedSyntax, s.ext().fabricWarehouseSnapshot->origin,
                    "Fabric Warehouse time travel requires the outer query");
  }
  if (s.ext().derbyCursor && (nested || embedded || setPrecedence() != 0)) {
    failAt(DiagnosticCode::ExpectedToken, s.ext().derbyCursor->origin,
                    "Derby cursor and isolation clauses require the outer query");
  }
  if (s.ext().db2Read && (nested || embedded || setPrecedence() != 0)) {
    failAt(DiagnosticCode::UnsupportedSyntax, s.ext().db2Read->origin,
                    "Db2 cursor and isolation clauses require the outer SELECT statement");
  }
  if (!s.rowLocks.empty() && setPrecedence() != 0)
    fail("parenthesize a locked SELECT when using it as a set operand");
  if (s.ext().sqlServerOutput && setPrecedence() != 0)
    fail("FOR output must follow the final SELECT in a set operation");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && (nested || embedded) && !s.rowLocks.empty())
    fail("Oracle FOR UPDATE is allowed only on a top-level SELECT");
  if (s.setOperation && s.limitBy)
    fail("LIMIT BY on a set operation requires an outer SELECT", DiagnosticCode::UnsupportedSyntax);
  if (s.limitWithTies && s.orderBy.empty() && !s.ext().fabricWarehouseOrderAll && !dialectSpecFor(context_.dialect).isFamily(DialectFamily::Oracle) && !dialectParserTraits(context_.dialect).hasTrinoParserRules)
    fail("WITH TIES requires ORDER BY in this query");
  if (dialectSpecFor(context_.dialect).isFamily(DialectFamily::Sqlite) &&
      (!s.orderBy.empty() || s.limit || s.offset)) {
    const auto *last = &s;
    while (last->setOperation) last = &astQuery(last->setOperation->right);
    if (last->valuesQuery)
      fail("SQLite queries ending in VALUES cannot have ORDER BY or LIMIT");
  }
  if (!compound && !statementRecovered_)
    resolveWindows(s);
  if (!embedded && !nested && !setOperand) {
    queryOutputTail(s);
    sqlServerQueryHints(s);
  }
  s.origin.end = previous().range.end;
  if (!embedded)
    endStatement(nested);
  return s;
}
bool Parser::recoveryBudgetRemaining() const {
  return context_.diagnostics.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics);
}
ExprId Parser::makeErrorExpr(SourceRange range) {
  statementRecovered_ = true;
  if (range.end < range.begin) range.end = range.begin;
  if (cstRecorder_ && range.end > range.begin) {
    cstRecorder_->recordSpan(cst::SyntaxKind::ErrorNode, range);
  }
  return node(ExprKind::Error, range, {}, {}, {});
}
ExprId Parser::postgresKeywordFunction(QualifiedName name, std::size_t begin, std::string_view word) {
  std::vector<ExprId> operands; CstSpanGuard kwFnGuard(*this, cst::SyntaxKind::FunctionCall, begin); CstSpanGuard kwArgsGuard(*this, cst::SyntaxKind::ArgumentList, previous().range.begin);
  if (word == "NORMALIZE") {
    operands.push_back(expression());
    if (eat(",")) {
      if (at("NFC") || at("NFD") || at("NFKC") || at("NFKD")) {
        auto form = take();
        operands.push_back(node(ExprKind::String, form.range, asciiUpper(form.value), {}, {}));
      } else {
        fail("NORMALIZE form must be NFC, NFD, NFKC or NFKD");
      }
    }
    expect(")");
    return node(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
  }
  if (word == "POSITION") {
    operands.push_back(expression(precedence("IN") + 1));
    expect("IN");
    operands.push_back(expression());
    expect(")");
    return node(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
  }
  if (word == "JSON_ARRAYAGG" || word == "JSON_OBJECTAGG" || word == "JSON_OBJECT" || word == "JSON_ARRAY") {
    if (word != "JSON_OBJECT" && word != "JSON_ARRAY") {
      operands.push_back(expression());
      if (word == "JSON_OBJECTAGG") {
        if (!eat("VALUE")) expect(":");
        operands.push_back(expression());
      }
    }
    int depth = 0;
    while (current().kind != TokenKind::End && !(depth == 0 && at(")"))) {
      if (at("(")) ++depth;
      else if (at(")") && depth > 0) --depth;
      take();
    }
    expect(")");
    return node(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
  }
  // OVERLAY(string PLACING replacement FROM start [FOR length])
  operands.push_back(expression());
  expect("PLACING");
  operands.push_back(expression());
  expect("FROM");
  operands.push_back(expression());
  if (eat("FOR")) operands.push_back(expression());
  expect(")");
  return node(ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands));
}
void Parser::recordExpectedSpelling(std::string_view spelling) const {
  if (spelling.empty())
    return;
  const unsigned char first = static_cast<unsigned char>(spelling.front());
  const bool isKeyword = (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z');
  if (isKeyword) {
    if (seenExpectedKeywords_.size() >= 256)
      return;
    const std::string upper = asciiUpper(spelling);
    if (seenExpectedKeywords_.insert(upper).second)
      context_.expectedTokens.keywords.push_back(upper);
  } else {
    if (seenExpectedSymbols_.size() >= 256)
      return;
    std::string sym(spelling);
    if (seenExpectedSymbols_.insert(sym).second)
      context_.expectedTokens.symbols.push_back(std::move(sym));
  }
}
void Parser::recordExpectedIdentifier() const {
  context_.expectedTokens.expectsIdentifier = true;
}
void Parser::recordExpectedExpression() const {
  context_.expectedTokens.expectsExpression = true;
}
void Parser::recordExpectedTypeName() const {
  context_.expectedTokens.expectsTypeName = true;
}
ExprId Parser::defaultLimitValue() {
  if (lexerDialectTraits(context_.dialect).isSparkSql || (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isDb2 && !at("ALL"))) {
    const auto e = expression();
    requireScalar(e);
    return e;
  }
  if (dmlGrammar().mysql && current().kind == TokenKind::Variable) return primary();
  if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && (at("NULL") || current().kind == TokenKind::String)) return primary();
  if (current().kind != TokenKind::Number &&
      current().kind != TokenKind::Parameter)
    fail("expected nonnegative integer or parameter for row limit");
  if (current().kind == TokenKind::Number &&
      current().value.find_first_not_of("0123456789") != std::string::npos)
    fail("row limit must be an integer");
  return primary();
}
void Parser::limitOffset(ModelStatement &s, bool comma, bool all) {
  if (eat("LIMIT")) {
    s.limitSyntax = LimitSyntax::LimitOffset;
    if (!(all && eat("ALL")))
      s.limit = limitValue();
    if (context_.options.extension == SqlExtension::DuckDb) (void)(eat("%") || eat("PERCENT"));
    if (comma && eat(",")) {
      s.offset = s.limit;
      s.limit = limitValue();
      s.limitSyntax = LimitSyntax::CommaLimit;
    } else if (eat("OFFSET"))
      s.offset = limitValue();
    if (context_.options.extension == SqlExtension::ClickHouse && eat("BY")) {
      const auto lbBegin = previous().range.begin;
      if (s.limitBy) fail("duplicate LIMIT BY clause");
      GroupedRowLimit grouped;
      grouped.count = s.limit;
      grouped.offset = s.offset;
      grouped.all = eat("ALL");
      if (!grouped.all) do {
        if (grouped.keys.size() >= context_.options.limits.columnsPerQuery)
          fail("LIMIT BY expression limit exceeded", DiagnosticCode::ResourceLimit);
        const auto key = expression();
        requireScalar(key);
        grouped.keys.push_back(key);
      } while (eat(","));
      if (cstRecorder_ && previous().range.end > lbBegin) cstRecorder_->recordSpan(cst::SyntaxKind::LimitByClause, {lbBegin, previous().range.end});
      s.limitBy = std::move(grouped);
      s.limit = 0; s.offset = 0; s.limitSyntax = LimitSyntax::None; s.limitWithTies = false; s.limitUnit = RowLimitUnit::Rows; s.rowNumberRange.reset();
      if (at("LIMIT")) limitOffset(s, comma, all);
    }
  } else if (all && eat("OFFSET")) {
    s.offset = limitValue();
    if (!eat("ROW"))
      eat("ROWS");
    s.limitSyntax = LimitSyntax::LimitOffset;
    if (eat("LIMIT")) {
      if (!eat("ALL"))
        s.limit = limitValue();
    }
  }
}
void Parser::offsetFetch(ModelStatement &s, bool requireOrder) {
  if (eat("OFFSET")) {
    if (requireOrder && s.orderBy.empty() && !s.ext().fabricWarehouseOrderAll)
      fail("OFFSET requires ORDER BY in SQL Server");
    s.offset = limitValue();
    if (!eat("ROW"))
      expect("ROWS");
    s.limitSyntax = LimitSyntax::Fetch;
  }
  if (eat("FETCH")) {
    const bool approx = requireOrder && (eat("APPROX") || eat("APPROXIMATE"));
    if (requireOrder && !approx && !s.offset)
      fail("FETCH requires OFFSET in SQL Server");
    if (!eat("FIRST")) expect("NEXT");
    if (!requireOrder && (at("ROW") || at("ROWS")))
      s.limit = node(ExprKind::Number, current().range, "1", {}, {});
    else s.limit = limitValue();
    if (dialectParserTraits(context_.dialect).hasH2ParserRules) (void)eat("PERCENT"); if (!eat("ROW"))
      expect("ROWS");
    if (!requireOrder && eat("WITH")) {
      expect("TIES");
      s.limitWithTies = true;
    } else {
      expect("ONLY");
    }
    s.limitSyntax = LimitSyntax::Fetch;
  }
}
ExprId Parser::quantifiedLikePatterns(std::size_t begin, ExprId left, const std::string &op, bool negated) {
  const bool isAll = eat("ALL");
  if (!isAll && !eat("ANY")) expect("SOME");
  expect("(");
  std::vector<ExprId> patterns;
  do {
    patterns.push_back(expression());
  } while (eat(","));
  expect(")");
  const ExprId escape = eat("ESCAPE") ? expression(precedence("LIKE") + 1) : 0;
  const std::string combiner = (isAll != negated) ? "AND" : "OR";
  const auto makeTerm = [&](ExprId pat) {
    if (escape) return node(ExprKind::LikeEscape, {begin, previous().range.end}, op, {}, {left, pat, escape});
    return node(ExprKind::Binary, {begin, previous().range.end}, op, {}, {left, pat});
  };
  ExprId result = makeTerm(patterns.front());
  for (std::size_t i = 1; i < patterns.size(); ++i) {
    const auto term = makeTerm(patterns[i]);
    result = node(ExprKind::Binary, {begin, previous().range.end}, combiner, {}, {result, term});
  }
  return cstRecorder_ && previous().range.end > begin ? (cstRecorder_->recordSpan(cst::SyntaxKind::BinaryExpression, {begin, previous().range.end}), result) : result;
}
} // namespace quesail::sql::compiler
