#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <charconv>
#include <utility>

namespace quesail::sql::compiler {
namespace {
bool unitFraction(std::string_view text, bool negative) {
  if (text.empty() || text.size() > 512) return false;
  int exponent = 0;
  if (const auto at = text.find_first_of("eE"); at != std::string_view::npos) {
    auto suffix = text.substr(at + 1);
    if (!suffix.empty() && suffix.front() == '+') suffix.remove_prefix(1);
    const auto *end = suffix.data() + suffix.size();
    const auto parsed = std::from_chars(suffix.data(), end, exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != end || exponent < -1000 || exponent > 1000) return false;
    text = text.substr(0, at);
  }
  std::string digits(text);
  auto point = digits.find('.');
  if (point == std::string::npos) point = digits.size();
  else digits.erase(point, 1);
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) return false;
  const auto first = digits.find_first_not_of('0');
  if (first == std::string::npos) return true;
  if (negative) return false;
  const int integralDigits = int(point) + exponent - int(first);
  return integralDigits <= 0 || (integralDigits == 1 && digits[first] == '1' &&
                                digits.find_first_not_of('0', first + 1) == std::string::npos);
}
}

ExprId Parser::starRocksQualify(const ModelStatement &select) {
  for (const auto &projection : select.projections) {
    const auto &item = astExpr(projection.expression);
    if (item.kind != ExprKind::Name) {
      context_.report(DiagnosticCode::ExpectedToken, item.origin,
                      "StarRocks QUALIFY requires named columns in the SELECT list");
      throw ParseFailure{};
    }
  }

  // The server treats the last comparison as part of the clause, even
  // when the left operand has a lower-precedence operator of its own.
  const auto tail = [&](std::size_t index) {
    if (index >= tokens_.size() || tokens_[index].kind == TokenKind::End) return true;
    const auto ahead = index - cursor_;
    return at(";", ahead) || at(")", ahead) || at("ORDER", ahead) ||
           at("LIMIT", ahead) || at("UNION", ahead) || at("INTERSECT", ahead) ||
           at("EXCEPT", ahead) || at("INTO", ahead);
  };
  std::optional<std::size_t> comparison;
  std::size_t nesting = 0;
  for (auto i = cursor_; i < tokens_.size(); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (!nesting && tail(i)) break;
    if (token.kind != TokenKind::Symbol) continue;
    if (token.value == "(" || token.value == "[") {
      ++nesting;
    } else if (token.value == ")" || token.value == "]") {
      if (!nesting) break;
      --nesting;
    } else if (!nesting &&
               (token.value == "=" || token.value == "!=" || token.value == "<>" ||
                token.value == "<" || token.value == ">" || token.value == "<=" ||
                token.value == ">=" || token.value == "<=>")) {
      if (i + 1 < tokens_.size() && tokens_[i + 1].kind == TokenKind::Number && tail(i + 2)) {
        comparison = i;
        break;
      }
    }
  }
  if (!comparison)
    fail("StarRocks QUALIFY must end with a comparison to an unsigned integer literal");
  const auto begin = current().range.begin;
  const auto left = [&] {
    struct RestoreComparison {
      std::optional<std::size_t> &slot, saved;
      ~RestoreComparison() { slot = saved; }
    } restore{qualifyComparison_, qualifyComparison_};
    qualifyComparison_ = comparison;
    return expression();
  }();
  requireScalar(left);
  if (cursor_ < *comparison) (void)alias(false);
  if (cursor_ != *comparison)
    fail("expected a comparison operator in StarRocks QUALIFY");
  const auto op = binaryOperator().first;
  take();
  const auto &literal = current();
  std::int64_t value = 0;
  const auto end = literal.value.data() + literal.value.size();
  const auto parsed = std::from_chars(literal.value.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value < 0)
    fail("StarRocks QUALIFY requires an integer literal between 0 and 9223372036854775807");
  const auto right = primary();
  return node(ExprKind::Binary, {begin, previous().range.end}, op, {}, {left, right});
}

std::string unpivotDefaultLabel(const std::vector<std::string> &columns) {
  std::string label;
  for (std::size_t i=0;i<columns.size();++i) {
    if (i) label+='_';
    label+=columns[i];
  }
  return label;
}
bool Parser::pivotAhead() const {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool calcite = (syn.isPostgres && context_.options.calciteExtensions) || context_.options.extension == SqlExtension::BigQuery || context_.options.extension == SqlExtension::StarRocks || context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::DatabricksSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules;
  return (calcite || syn.isOracle || syn.isSqlServer) && at("PIVOT") && (at("(", 1) || at("XML", 1));
}
void Parser::pivotClause(ModelTable &table) {
  if (!pivotAhead()) return;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oracle = syn.isOracle;
  const bool calcite = syn.isPostgres || context_.options.extension == SqlExtension::BigQuery || context_.options.extension == SqlExtension::StarRocks || context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::DatabricksSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules;
  auto pivot = std::make_shared<ModelPivot>();
  pivot->origin.begin = take().range.begin;
  if (at("XML")) fail("PIVOT XML requires dynamic XML result types", DiagnosticCode::UnsupportedSyntax);
  expect("(");
  if (current().kind != TokenKind::Word)
    fail("expected a native aggregate in PIVOT");
  const auto name = asciiUpper(current().value);
  if (name != "SUM" && name != "AVG" && name != "MIN" && name != "MAX" && name != "COUNT" &&
      !(name == "COUNT_BIG" && !oracle && !calcite))
    fail("PIVOT aggregate is outside the supported native subset", DiagnosticCode::UnsupportedSyntax);
  pivot->aggregate = asciiUpper(take().value);
  expect("(");
  pivot->argumentOrigin.begin = current().range.begin;
  if ((oracle || calcite) && name == "COUNT" && eat("*")) {
    // An empty argument represents COUNT(*).
  } else pivot->argument = canonicalNames(context_.dialect, qualifiedName());
  pivot->argumentOrigin.end = previous().range.end;
  expect(")");
  if ((oracle || calcite) && (eat("AS") || (nameToken() && !at("FOR")))) {
    const auto a = namePart();
    pivot->aggregateAlias = canonicalIdentifier(context_.dialect, a.text, a.quoted);
  }
  while ((oracle || context_.options.extension == SqlExtension::StarRocks || dialectParserTraits(context_.dialect).hasSnowflakeParserRules || context_.options.extension == SqlExtension::BigQuery) && eat(",")) {
    if (current().kind != TokenKind::Word) fail("expected a native aggregate in PIVOT");
    const auto extraName = asciiUpper(current().value);
    if (extraName != "SUM" && extraName != "AVG" && extraName != "MIN" && extraName != "MAX" && extraName != "COUNT")
      fail("PIVOT aggregate is outside the supported native subset", DiagnosticCode::UnsupportedSyntax);
    take();
    expect("(");
    if (extraName == "COUNT" && eat("*")) {
    } else (void)expression();
    expect(")");
    if (eat("AS") || (nameToken() && !at("FOR"))) (void)namePart();
  }
  expect("FOR");
  pivot->axisOrigin.begin = current().range.begin;
  const bool parenthesized=(calcite || oracle) && eat("(");
  do {
    if (pivot->axes.size()>=context_.options.limits.columnsPerQuery)
      fail("PIVOT axis width limit exceeded",DiagnosticCode::ResourceLimit);
    syntaxNode();
    const auto axis = namePart();
    pivot->axes.push_back(canonicalIdentifier(context_.dialect, axis.text, axis.quoted));
  } while (parenthesized && eat(","));
  if (parenthesized) expect(")");
  pivot->axisOrigin.end = previous().range.end;
  expect("IN");
  expect("(");
  do {
    if (pivot->buckets.size() >= context_.options.limits.columnsPerQuery)
      fail("PIVOT output column limit exceeded", DiagnosticCode::ResourceLimit);
    BasicPivotBucket<std::string> bucket;
    bucket.origin.begin = current().range.begin;
    if (oracle || calcite) {
      const bool tuple = (calcite || oracle) && eat("(");
      do {
        if (bucket.values.size()>=context_.options.limits.columnsPerQuery)
          fail("PIVOT bucket width limit exceeded",DiagnosticCode::ResourceLimit);
        const auto id=expression();
        const auto &value=astExpr(id);
        const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
            (value.value=="+" || value.value=="-") &&
            astExpr(value.operands.front()).kind==ExprKind::Number;
        if (!signedNumber && value.kind!=ExprKind::Number && value.kind!=ExprKind::String &&
            value.kind!=ExprKind::Null)
          fail("PIVOT requires static scalar IN values in this subset",DiagnosticCode::UnsupportedSyntax);
        bucket.values.push_back(id);
      } while (tuple && eat(","));
      if (tuple) expect(")");
      if (eat("AS") || nameToken()) { const auto b = namePart(); bucket.name = canonicalIdentifier(context_.dialect, b.text, b.quoted); }
    } else { const auto b = namePart(); bucket.name = canonicalIdentifier(context_.dialect, b.text, b.quoted); }
    bucket.origin.end = previous().range.end;
    pivot->buckets.push_back(std::move(bucket));
  } while (eat(","));
  expect(")");
  expect(")");
  pivot->origin.end = previous().range.end;
  if (cstRecorder_ && pivot->origin.end > pivot->origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::PivotClause, pivot->origin);
  if (oracle && !table.alias.empty())
    fail("Oracle PIVOT accepts the relation alias after the clause");
  if (!table.alias.empty()) pivot->inputAlias = table.alias;
  if (const auto a = alias(true)) pivot->relationAlias = canonicalIdentifier(context_.dialect, a->text, a->quoted);
  if (!oracle && context_.options.extension != SqlExtension::BigQuery && context_.options.extension != SqlExtension::StarRocks && context_.options.extension != SqlExtension::Redshift && !pivot->relationAlias)
    fail("PIVOT needs an output relation alias");
  if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules && pivot->relationAlias && eat("(")) {
    do { (void)namePart(true); } while (eat(","));
    expect(")");
  }
  table.pivot = std::move(pivot);
}
bool Parser::unpivotAhead() const {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oracle = syn.isOracle;
  const bool calcite = (syn.isPostgres && context_.options.calciteExtensions) || context_.options.extension == SqlExtension::BigQuery || context_.options.extension == SqlExtension::StarRocks || context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::DatabricksSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules;
  if (!oracle && !calcite && !syn.isSqlServer) return false;
  return at("UNPIVOT") && (at("(",1) || ((oracle || calcite) && (at("INCLUDE",1) || at("EXCLUDE",1))));
}
void Parser::unpivotClause(ModelTable &table) {
  if (!unpivotAhead()) return;
  if (table.pivot || table.rowMatch)
    fail("chaining UNPIVOT with another table transform requires a subquery",DiagnosticCode::UnsupportedSyntax);
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool oracle = syn.isOracle;
  const bool calcite = syn.isPostgres || context_.options.extension == SqlExtension::BigQuery || context_.options.extension == SqlExtension::StarRocks || context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::DatabricksSql || dialectParserTraits(context_.dialect).hasSnowflakeParserRules;
  auto unpivot=std::make_shared<ModelUnpivot>();
  unpivot->origin.begin=take().range.begin;
  if ((oracle || calcite) && (at("INCLUDE") || at("EXCLUDE"))) {
    unpivot->includeNulls=eat("INCLUDE");
    if (!*unpivot->includeNulls) expect("EXCLUDE");
    expect("NULLS");
  }
  const auto columns=[&] {
    std::vector<std::string> result;
    const bool tuple=(oracle || calcite) && eat("(");
    do {
      if (result.size()>=context_.options.limits.columnsPerQuery)
        fail("UNPIVOT tuple width limit exceeded",DiagnosticCode::ResourceLimit);
      syntaxNode();
      auto part=namePart();
      if ((oracle || context_.options.extension == SqlExtension::DatabricksSql) && eat(".")) part=namePart();
      result.push_back(canonicalIdentifier(context_.dialect, part.text, part.quoted));
    } while (tuple && eat(","));
    if (tuple) expect(")");
    return result;
  };
  expect("(");
  unpivot->measures=columns();
  expect("FOR");
  unpivot->descriptors=columns();
  expect("IN");
  expect("(");
  do {
    if (unpivot->inputs.size()>=context_.options.limits.columnsPerQuery)
      fail("UNPIVOT input column limit exceeded",DiagnosticCode::ResourceLimit);
    syntaxNode();
    ModelUnpivot::Input input;
    input.origin.begin=current().range.begin;
    input.columns=columns();
    if ((oracle || calcite) && eat("AS")) {
      const bool tuple=eat("(");
      do {
        if (input.labels.size()>=context_.options.limits.columnsPerQuery)
          fail("UNPIVOT label width limit exceeded",DiagnosticCode::ResourceLimit);
        const auto id=expression();
        const auto &value=astExpr(id);
        if (calcite && context_.options.extension != SqlExtension::DatabricksSql && context_.options.extension != SqlExtension::BigQuery && value.kind!=ExprKind::String && value.kind!=ExprKind::Null)
          fail("Calcite UNPIVOT currently requires text or NULL labels",DiagnosticCode::UnsupportedSyntax);
        const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
            (value.value=="-" || value.value=="+") &&
            astExpr(value.operands.front()).kind==ExprKind::Number;
        if (context_.options.extension != SqlExtension::DatabricksSql && context_.options.extension != SqlExtension::BigQuery && !signedNumber && value.kind!=ExprKind::Number && value.kind!=ExprKind::String &&
            value.kind!=ExprKind::Null && value.kind!=ExprKind::TypedLiteral && value.kind!=ExprKind::Interval)
          fail("UNPIVOT labels require static literals",DiagnosticCode::UnsupportedSyntax);
        input.labels.push_back(id);
      } while (tuple && eat(","));
      if (tuple) expect(")");
    }
    input.origin.end=previous().range.end;
    unpivot->inputs.push_back(std::move(input));
  } while (eat(","));
  expect(")");
  expect(")");
  unpivot->origin.end=previous().range.end;
  if (cstRecorder_ && unpivot->origin.end > unpivot->origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::UnpivotClause, unpivot->origin);
  if (oracle && !table.alias.empty())
    fail("Oracle UNPIVOT accepts the relation alias after the clause");
  if (!table.alias.empty()) unpivot->inputAlias=table.alias;
  if (const auto a = alias(true)) unpivot->relationAlias = canonicalIdentifier(context_.dialect, a->text, a->quoted);
  if (!oracle && context_.options.extension != SqlExtension::BigQuery && context_.options.extension != SqlExtension::StarRocks && context_.options.extension != SqlExtension::DatabricksSql && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules && !unpivot->relationAlias)
    fail("UNPIVOT needs an output relation alias in this dialect");
  table.unpivot=std::move(unpivot);
}
std::string_view windowNullTreatmentName(WindowNullTreatment mode) {
  switch (mode) {
  case WindowNullTreatment::Respect: return "RESPECT NULLS";
  case WindowNullTreatment::Ignore: return "IGNORE NULLS";
  }
  return {};
}

std::string_view windowValuePositionName(WindowValuePosition position) {
  switch (position) {
  case WindowValuePosition::First: return "FROM FIRST";
  case WindowValuePosition::Last: return "FROM LAST";
  }
  return {};
}
const char *windowExclusionName(WindowExclusion exclusion) {
  switch(exclusion) {
  case WindowExclusion::None:return "";
  case WindowExclusion::NoOthers:return "NO OTHERS";
  case WindowExclusion::CurrentRow:return "CURRENT ROW";
  case WindowExclusion::Group:return "GROUP";
  case WindowExclusion::Ties:return "TIES";
  }
  return "INVALID";
}
QueryId Parser::nestedQuery() {
  if (!queryAhead())
    fail("expected a query expression", DiagnosticCode::UnsupportedSyntax);
  struct CompletionScope {
    bool &active;
    bool previous;
    ~CompletionScope() { active = previous; }
  } scope{oraclePaginationExpression_, oraclePaginationExpression_};
  oraclePaginationExpression_ = false;
  auto query = select(true);
  return storeQuery(std::move(query));
}

bool Parser::namedWindowsAllowed() const {
  return syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsNamedWindows ||
         dmlGrammar().mysql ||
         featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerNamedWindows) == FeatureStatus::Available;
}
void Parser::requireNamedWindows() const {
  if (namedWindowsAllowed()) return;
  if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlServer)
    fail("named windows require SQL Server 2022 or later and database compatibility level 160 or higher",
         DiagnosticCode::UnsupportedVersion);
  if (context_.options.extension == SqlExtension::PrestoSql)
    fail("PrestoSQL 350 requires an inline OVER specification", DiagnosticCode::UnsupportedVersion);
  fail("named windows are unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
}
std::string Parser::windowName(const NamePart &part) const {
  auto value = canonicalIdentifier(
      context_.dialect, part.text, part.quoted);
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool sqlServerIgnoreCase = syn.isSqlServer &&
      !context_.options.sqlServerCaseSensitiveIdentifiers.value_or(
          context_.names.fabricWarehouseCaseSensitive.value_or(false));
  if (dmlGrammar().mysql || syn.isSqlite || sqlServerIgnoreCase ||
      context_.options.extension == SqlExtension::BigQuery)
    for (auto &c : value)
      if (c >= 'A' && c <= 'Z')
        c += 32;
  return value;
}
Parser::PendingWindow Parser::windowBody() {
  expect("(");
  PendingWindow result;
  auto &spec = result.spec;
  auto &operands = result.keys;
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool isSpark = lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql;
  if ((namedWindowsAllowed() || syn.isSqlServer) &&
      nameToken() && !at("PARTITION") && !at("RANGE") && !at("GROUPS") && !at("ROWS") && !at("EXCLUDE")) {
    requireNamedWindows();
    result.parent = namePart();
  }
  if (eat("PARTITION") || (isSpark && eat("DISTRIBUTE"))) {
    expect("BY");
    do {
      operands.push_back(expression());
      ++spec.partitions;
    } while (eat(","));
  }
  if (isSpark && eat("CLUSTER")) {
    expect("BY");
    std::vector<ExprId> clusterKeys;
    do {
      clusterKeys.push_back(expression());
    } while (eat(","));
    for (ExprId key : clusterKeys) {
      operands.push_back(key);
      ++spec.partitions;
    }
    for (ExprId key : clusterKeys) {
      operands.push_back(key);
      spec.ordering.emplace_back();
    }
  }
  if (eat("ORDER") || (isSpark && eat("SORT"))) {
    expect("BY");
    do {
      if (syn.isDb2) {
        if (const auto inherited = db2OrderOf(true)) {
          operands.push_back(*inherited);
          spec.ordering.emplace_back();
          continue;
        }
      }
      operands.push_back(expression());
      WindowOrdering order;
      if (eat("DESC"))
        order.descending = true;
      else
        order.explicitAscending = eat("ASC");
      if (eat("NULLS")) {
        if (!nullOrdering())
          fail("NULLS FIRST/LAST is not supported by this dialect");
        if (eat("FIRST"))
          order.nulls = "FIRST";
        else {
          expect("LAST");
          order.nulls = "LAST";
        }
      }
      spec.ordering.push_back(std::move(order));
    } while (eat(","));
  }
  if (at("ROWS") || at("RANGE") || at("GROUPS")) {
    const auto frameBegin = current().range.begin;
    spec.frameUnit = asciiUpper(take().value);
    if (spec.frameUnit == "GROUPS" &&
        (dmlGrammar().mysql || ddlGrammar().sqlserver || ddlGrammar().oracle ||
         syn.isDb2))
      fail("GROUPS window frames are not supported in this dialect baseline");
    spec.between = eat("BETWEEN");
    auto bound = [&] {
      const auto bBegin = current().range.begin;
      auto fin = [&](WindowBound b) { if (cstRecorder_ && previous().range.end > bBegin) cstRecorder_->recordSpan(cst::SyntaxKind::WindowBoundClause, {bBegin, previous().range.end}); return b; };
      if (eat("UNBOUNDED")) {
        if (eat("PRECEDING"))
          return fin(WindowBound::UnboundedPreceding);
        expect("FOLLOWING");
        return fin(WindowBound::UnboundedFollowing);
      }
      if (eat("CURRENT")) {
        expect("ROW");
        return fin(WindowBound::CurrentRow);
      }
      if (ddlGrammar().sqlserver && spec.frameUnit=="RANGE")
        fail("SQL Server RANGE does not allow numeric offsets");
      operands.push_back(expression(61));
      if (eat("PRECEDING"))
        return fin(WindowBound::Preceding);
      expect("FOLLOWING");
      return fin(WindowBound::Following);
    };
    spec.start = bound();
    if (spec.between) {
      expect("AND");
      spec.end = bound();
    }
    if (spec.start == WindowBound::UnboundedFollowing ||
        spec.end == WindowBound::UnboundedPreceding ||
        (!spec.between && spec.start == WindowBound::Following) ||
        (spec.between &&
         static_cast<int>(spec.start) > static_cast<int>(spec.end)))
      fail("invalid window frame bound order");
    if (cstRecorder_ && previous().range.end > frameBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::WindowFrameClause, {frameBegin, previous().range.end});
  }
  if (eat("EXCLUDE")) {
    const auto excludeBegin = previous().range.begin;
    if (!syn.supportsWindowExclude)
      fail("EXCLUDE window frames are unavailable in this dialect baseline",DiagnosticCode::UnsupportedSyntax);
    if(spec.frameUnit.empty())fail("EXCLUDE requires an explicit window frame");
    if(eat("NO")){expect("OTHERS");spec.exclusion=WindowExclusion::NoOthers;}
    else if(eat("CURRENT")){expect("ROW");spec.exclusion=WindowExclusion::CurrentRow;}
    else if(eat("GROUP"))spec.exclusion=WindowExclusion::Group;
    else if(eat("TIES"))spec.exclusion=WindowExclusion::Ties;
    else fail("expected NO OTHERS, CURRENT ROW, GROUP or TIES after EXCLUDE");
    if (cstRecorder_ && previous().range.end > excludeBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {excludeBegin, previous().range.end});
  }
  expect(")");
  if (syn.isPostgres)
    result.source=WindowSource{result.parent?windowName(*result.parent):std::string{},false,result.spec,result.keys.size()};
  return result;
}
bool Parser::deferWindowError(DiagnosticCode code,SourceRange range,std::string message) {
  if (!syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isPostgres) return false;
  if(analysisDiagnostics_.size()<std::max<std::size_t>(1,context_.options.limits.diagnostics))
    analysisDiagnostics_.push_back({code,range,std::move(message)});
  return true;
}
Parser::PendingWindow Parser::inheritWindow(PendingWindow child,
                                            const PendingWindow &parent) {
  const auto location=child.parent?child.parent->range:previous().range;
  if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlServer) {
    const char *conflict = child.spec.partitions && parent.spec.partitions ? "PARTITION BY" :
        !child.spec.ordering.empty() && !parent.spec.ordering.empty() ? "ORDER BY" :
        !child.spec.frameUnit.empty() && !parent.spec.frameUnit.empty() ? "frame" : nullptr;
    if (conflict) {
      context_.report(DiagnosticCode::InvalidQueryShape, location,
                      std::string("a named window cannot redefine ") + conflict);
      throw ParseFailure{};
    }
    const auto &partition = child.spec.partitions ? child : parent;
    const auto &order = child.spec.ordering.empty() ? parent : child;
    const auto &frame = child.spec.frameUnit.empty() ? parent : child;
    PendingWindow out;
    out.spec = frame.spec;
    out.spec.partitions = partition.spec.partitions;
    out.spec.ordering = order.spec.ordering;
    out.keys.insert(out.keys.end(), partition.keys.begin(), partition.keys.begin() + out.spec.partitions);
    const auto orderStart = order.keys.begin() + order.spec.partitions;
    out.keys.insert(out.keys.end(), orderStart, orderStart + out.spec.ordering.size());
    const auto frameStart = frame.keys.begin() + frame.spec.partitions + frame.spec.ordering.size();
    out.keys.insert(out.keys.end(), frameStart, frame.keys.end());
    return out;
  }
  if (context_.options.extension == SqlExtension::BigQuery &&
      !child.spec.partitions && child.spec.ordering.empty() && child.spec.frameUnit.empty())
    return parent;
  if (child.spec.partitions) {
    if(deferWindowError(DiagnosticCode::InvalidQueryShape,location,"a copied window cannot override PARTITION BY")) return parent;
    fail("a copied window cannot override PARTITION BY",
         DiagnosticCode::InvalidQueryShape);
  }
  if (!parent.spec.frameUnit.empty() && deferWindowError(DiagnosticCode::InvalidQueryShape,location,
        "a window with a frame cannot be copied; reference it directly with OVER name")) {
    // Retain a bounded recovery shape so the parser can finish recognizing
    // the statement. Compilation stops before lowering this invalid expansion.
    return parent;
  }
  if (!parent.spec.frameUnit.empty())
    fail("a window with a frame cannot be copied; reference it directly with "
         "OVER name",
         DiagnosticCode::InvalidQueryShape);
  if (!child.spec.ordering.empty() && !parent.spec.ordering.empty()) {
    if(deferWindowError(DiagnosticCode::InvalidQueryShape,location,"a copied window cannot override ORDER BY")) return parent;
    fail("a copied window cannot override ORDER BY",
         DiagnosticCode::InvalidQueryShape);
  }
  PendingWindow out = parent;
  out.parent.reset();
  if (!child.spec.ordering.empty())
    out.spec.ordering = child.spec.ordering;
  out.spec.frameUnit = child.spec.frameUnit;
  out.spec.between = child.spec.between;
  out.spec.start = child.spec.start;
  out.spec.end = child.spec.end;
  out.spec.exclusion = child.spec.exclusion;
  out.keys.insert(out.keys.end(), child.keys.begin(), child.keys.end());
  return out;
}
void Parser::rowMatchClause(ModelTable &source) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool matchRecognize = dialectParserTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsMatchRecognize;
  if ((!syn.isOracle && !matchRecognize) || !eat("MATCH_RECOGNIZE")) return;
  bool oracleStructuredMatch = false;
  if (syn.isOracle && source.alias.empty() && !source.name.empty() && at("(")) {
    int depth = 0;
    for (std::size_t i = 0; cursor_ + i < tokens_.size(); ++i) {
      if (at("(", i)) ++depth;
      else if (at(")", i)) { if (--depth == 0) break; }
      else if (depth == 1 && at("MEASURES", i) && at("COUNT", i + 1) &&
               at("(", i + 2) && at("*", i + 3) && at(")", i + 4) && at("AS", i + 5)) {
        oracleStructuredMatch = true;
        break;
      }
    }
  }
  if (!syn.isOracle || !oracleStructuredMatch) {
    const auto start = previous().range.begin;
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    ModelRowMatch match;
    match.origin = {start, previous().range.end};
    if (cstRecorder_ && match.origin.end > match.origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::MatchRecognizeClause, match.origin);
    source.rowMatch = std::move(match);
    if (const auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
    if (syn.isTrino && eat("TABLESAMPLE")) {
      (void)(eat("BERNOULLI") || eat("SYSTEM"));
      if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    }
    return;
  }
  if (!source.alias.empty() || source.name.empty())
    fail("MATCH_RECOGNIZE requires a direct named input in this subset",DiagnosticCode::UnsupportedSyntax);
  const auto start=previous().range.begin;
  const auto canon=[&](const NamePart &p){ return canonicalIdentifier(context_.dialect,p.text,p.quoted); };
  ModelRowMatch match;
  expect("(");
  if (eat("PARTITION")) {
    expect("BY");
    match.partition=canon(namePart());
  }
  expect("ORDER");
  expect("BY");
  match.order=canon(namePart());
  match.descending=eat("DESC");
  if (!match.descending) eat("ASC");
  if (eat("NULLS")) {
    if (eat("FIRST")) match.nullOrdering="FIRST";
    else { expect("LAST"); match.nullOrdering="LAST"; }
  }
  expect("MEASURES");
  expect("COUNT");
  expect("(");
  expect("*");
  expect(")");
  expect("AS");
  match.measure=canon(namePart());
  if (eat("ONE")) {
    expect("ROW");
    expect("PER");
    expect("MATCH");
  }
  if (eat("AFTER")) {
    expect("MATCH");
    expect("SKIP");
    expect("PAST");
    expect("LAST");
    expect("ROW");
  }
  expect("PATTERN");
  expect("(");
  const auto variable=namePart();
  match.variable=canon(variable);
  expect("+");
  expect(")");
  expect("DEFINE");
  const auto definition=namePart();
  expect("AS");
  const auto reference=namePart();
  if (windowName(definition)!=windowName(variable) ||
      windowName(reference)!=windowName(variable))
    fail("DEFINE must bind the variable declared by the single row pattern");
  expect(".");
  match.testColumn=canon(namePart());
  if (!at("=") && !at("<>") && !at("<") && !at(">") && !at("<=") && !at(">="))
    fail("row pattern DEFINE requires a direct numeric comparison");
  match.comparison=take().value;
  const bool negative=eat("-");
  if (!negative) eat("+");
  if (current().kind!=TokenKind::Number || current().value.size()>18 ||
      current().value.find_first_not_of("0123456789")!=std::string::npos)
    fail("row pattern comparison requires a bounded integer literal");
  const auto magnitude=std::stoll(take().value);
  match.threshold=negative?-magnitude:magnitude;
  expect(")");
  match.origin={start,previous().range.end};
  if (cstRecorder_ && match.origin.end > match.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::MatchRecognizeClause, match.origin);
  source.rowMatch=std::move(match);
  if (const auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
}
bool Parser::windowProbeHere(std::size_t ahead) const {
  return nameCompletionProbe_ && cursor_ + ahead < tokens_.size() &&
         tokens_[cursor_ + ahead].range.begin == nameCompletionProbe_->offset;
}
void Parser::noteWindowModifiers(std::initializer_list<const char *> keywords) {
  if (!windowProbeHere()) return;
  nameCompletionProbe_->windowModifiers = true;
  nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
}
bool Parser::windowNullTreatmentAhead() const {
  return (at("IGNORE") || at("RESPECT")) && (at("NULLS", 1) || windowProbeHere(1));
}
WindowNullTreatmentSyntax Parser::readWindowNullTreatment() {
  const auto mode = at("IGNORE") ? WindowNullTreatment::Ignore : WindowNullTreatment::Respect;
  if (mode == WindowNullTreatment::Ignore && !windowSupportsIgnoringNulls(context_.dialect) && context_.options.extension != SqlExtension::StarRocks)
    fail("this dialect does not support IGNORE NULLS", DiagnosticCode::UnsupportedSyntax);
  const auto start = take().range.begin;
  noteWindowModifiers({"NULLS"});
  expect("NULLS");
  if (cstRecorder_ && previous().range.end > start)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {start, previous().range.end});
  return {mode, {start, previous().range.end}};
}
std::pair<std::optional<WindowNullTreatmentSyntax>, std::optional<WindowValuePositionSyntax>>
Parser::windowCallModifiers(ExprId base) {
  auto &call = astExprMut(base);
  if (oracleWindowValueArgument_ && !call.extraOrEmpty().windowNullTreatment && windowNullTreatmentAhead() && !at("OVER", 2))
    return {}; // The containing Oracle FIRST_VALUE/LAST_VALUE argument owns this suffix.
  std::optional<WindowNullTreatmentSyntax> mode;
  if (call.extra() && call.extra()->windowNullTreatment) { mode = *call.extra()->windowNullTreatment; call.extraMut().windowNullTreatment = std::nullopt; }
  std::optional<WindowValuePositionSyntax> position;
  const bool from = at("FROM") && (at("FIRST", 1) || at("LAST", 1) || windowProbeHere(1));
  if (!mode && !from && !windowProbeHere() && !windowNullTreatmentAhead()) return {};
  const auto dialect = context_.dialect;
  const auto status = featureStatus(dialect, context_.options, SqlFeature::WindowNullTreatment);
  std::optional<OperatorInfo> function;
  const auto callQuoted = [&](std::size_t i) { return i < call.nameQuoted.size() && call.nameQuoted[i]; };
  if (status != FeatureStatus::Unavailable && call.kind == ExprKind::Call &&
      !call.distinct && !call.extraOrEmpty().withinGroup && !call.extraOrEmpty().aggregateInputOrder) {
    std::vector<std::string> name;
    std::vector<bool> quoted;
    for (std::size_t i = 0; i < call.name.size(); ++i) {
      const bool q = callQuoted(i);
      name.push_back(canonicalIdentifier(dialect, call.name[i], q));
      quoted.push_back(q);
    }
    function = builtinOperator(dialect, name, quoted, call.operands.size());
    const auto synLocal = syntaxDialectTraits(DialectProfile{dialect, context_.options.extension});
    if (!function && (context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::StarRocks || context_.options.extension == SqlExtension::BigQuery || synLocal.isH2 || synLocal.isTrino) && call.name.size() == 1 && !callQuoted(0)) {
      const auto upper = asciiUpper(call.name.front());
      if (windowSupportsNullTreatment(dialect, upper) ||
          (context_.options.extension == SqlExtension::BigQuery &&
           (upper == "ARRAY_AGG" || upper == "ANY_VALUE" || upper == "STRING_AGG" ||
            upper == "PERCENTILE_CONT" || upper == "PERCENTILE_DISC" ||
            upper == "SUM" || upper == "AVG" || upper == "MIN" || upper == "MAX" || upper == "COUNT"))) {
        OperatorInfo info; info.name = upper; info.kind = RoutineKind::Window; info.minArguments = 1; info.maxArguments = 3;
        function = std::move(info);
      }
    }
  }
  const auto callUpper = call.name.size() == 1 && !callQuoted(0) ? asciiUpper(call.name.front()) : std::string{};
  const bool bqNullOk = context_.options.extension == SqlExtension::BigQuery && call.kind == ExprKind::Call && !callUpper.empty() &&
                        (windowSupportsNullTreatment(dialect, callUpper) || callUpper == "ARRAY_AGG" || callUpper == "ANY_VALUE" || callUpper == "STRING_AGG" ||
                         callUpper == "PERCENTILE_CONT" || callUpper == "PERCENTILE_DISC" || callUpper == "SUM" || callUpper == "AVG" ||
                         callUpper == "MIN" || callUpper == "MAX" || callUpper == "COUNT");
  const bool knownFunction = bqNullOk || (function && function->kind == RoutineKind::Window &&
                             windowSupportsNullTreatment(dialect, function->name));
  const bool innerNullOk = knownFunction && (context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::StarRocks);
  (void)innerNullOk;
  const auto positionStatus = featureStatus(dialect, context_.options, SqlFeature::WindowValuePosition);
  const bool positioned = knownFunction && function->name == "NTH_VALUE" &&
                          positionStatus != FeatureStatus::Unavailable;
  const auto syn = syntaxDialectTraits(DialectProfile{dialect, context_.options.extension});
  const bool suffixAllowed = !syn.isDb2 || isDb2ForI(context_.options.extension) || positioned;
  if (syn.isDb2 && function && function->kind == RoutineKind::Window && !knownFunction)
    noteWindowModifiers({"OVER"});
  const auto noteOptions = [&] {
    if (!windowProbeHere() || status != FeatureStatus::Available || !knownFunction) return;
    auto &probe = *nameCompletionProbe_;
    probe.windowModifiers = true;
    probe.keywords = {"OVER"};
    if (!mode && suffixAllowed) {
      probe.keywords.push_back("RESPECT NULLS");
      if (windowSupportsIgnoringNulls(dialect)) probe.keywords.push_back("IGNORE NULLS");
    }
    if (positioned && !position && !mode) {
      probe.keywords.push_back("FROM FIRST");
      if (windowSupportsLastPosition(dialect)) probe.keywords.push_back("FROM LAST");
    }
  };
  noteOptions();
  if (from && positioned && !mode) {
    if (positionStatus == FeatureStatus::RequiresNewerVersion)
      fail("NTH_VALUE position requires MySQL 8.0 or later", DiagnosticCode::UnsupportedVersion);
    const auto start = take().range.begin;
    const bool allowsLast = windowSupportsLastPosition(dialect) || context_.options.extension == SqlExtension::OpenGauss || syntaxDialectTraits(dialect).isTiDb || syntaxDialectTraits(dialect).isH2;
    if (allowsLast) noteWindowModifiers({"FIRST", "LAST"});
    else noteWindowModifiers({"FIRST"});
    if (at("LAST") && !allowsLast)
      fail("this dialect does not support NTH_VALUE FROM LAST", DiagnosticCode::UnsupportedSyntax);
    const auto direction = eat("LAST") ? WindowValuePosition::Last : WindowValuePosition::First;
    if (direction == WindowValuePosition::First) expect("FIRST");
    position = WindowValuePositionSyntax{direction, {start, previous().range.end}};
    if (cstRecorder_ && previous().range.end > start)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {start, previous().range.end});
    noteOptions();
  }
  const bool h2ExtremumNulls = syn.isH2 && call.kind == ExprKind::Call &&
      (callUpper == "LEAST" || callUpper == "GREATEST");
  if (windowNullTreatmentAhead()) {
    if (mode) fail("use one window NULL treatment");
    if (status == FeatureStatus::RequiresNewerVersion) {
      const auto version = syn.isPostgres ? "PostgreSQL 19" :
                           syn.isSqlServer ? "SQL Server 2022" : "MySQL 8.0";
      fail(std::string("window NULL treatment requires ") + version + " or later", DiagnosticCode::UnsupportedVersion);
    }
    if (status == FeatureStatus::Unavailable)
      fail("this dialect profile does not support window NULL treatment", DiagnosticCode::UnsupportedSyntax);
    if (!knownFunction && !h2ExtremumNulls)
      fail("this function does not support IGNORE/RESPECT NULLS", DiagnosticCode::InvalidQueryShape);
    if (!suffixAllowed)
      fail("Db2 requires a final 'IGNORE NULLS' or 'RESPECT NULLS' string argument here",
           DiagnosticCode::InvalidQueryShape);
    mode = readWindowNullTreatment();
  }
  if (mode || position) {
    if (mode) noteWindowModifiers({"OVER"});
    const bool sparkAgg = lexerDialectTraits(context_.dialect).isSparkSql &&
        (callUpper == "FIRST" || callUpper == "LAST");
    if (!at("OVER") && !sparkAgg && !h2ExtremumNulls) fail("window function modifiers require an OVER clause");
  }
  return {mode, position};
}

ExprId Parser::window(ExprId base) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (astExpr(base).mysqlOrEmpty().fullText && (at("OVER") || at("FILTER") || at("WITHIN")))
    fail("MATCH AGAINST does not accept aggregate or window clauses");
  if ((astExpr(base).extraOrEmpty().jsonConstructor || astExpr(base).kind==ExprKind::Convert) &&
      (at("OVER") || at("FILTER") || at("WITHIN")))
    fail("scalar JSON constructors and conversions do not accept aggregate/window clauses");
  const bool withinGroup=at("WITHIN") && at("GROUP",1);
  const auto &baseExpression = astExpr(base);
  const auto baseQuoted = [&](std::size_t i) { return i < baseExpression.nameQuoted.size() && baseExpression.nameQuoted[i]; };
  if (at("OVER") && baseExpression.kind == ExprKind::Call && baseExpression.name.size() == 1 &&
      !baseQuoted(0) &&
      mySqlJsonAggregate(context_.model.sourceProfile(),
                         asciiUpper(baseExpression.name.front()))) {
    if (syn.isMariaDb)
      fail("MariaDB JSON aggregates cannot be used as window functions");
    if (!context_.options.mySqlAtLeast(8, 0, 14))
      fail("windowed JSON aggregates require MySQL 8.0.14 or later", DiagnosticCode::UnsupportedVersion);
  }
  const auto sqlServerCallName = syn.isSqlServer &&
      baseExpression.kind == ExprKind::Call && baseExpression.name.size() == 1 && !baseQuoted(0)
      ? asciiUpper(baseExpression.name.front()) : std::string{};
  const bool sqlServerApprox = sqlServerApproxPercentile(sqlServerCallName);
  const bool sqlServerExact = sqlServerExactPercentile(sqlServerCallName);
  const bool sqlServerPercentile = sqlServerExact || sqlServerApprox;
  if (sqlServerPercentile && featureStatus(context_.dialect, context_.options, sqlServerExact
          ? SqlFeature::SqlServerExactPercentiles : SqlFeature::SqlServerApproxPercentiles) != FeatureStatus::Available)
    fail(sqlServerExact ? "exact percentiles require SQL Server 2012 and compatibility level 110 or later"
                        : "approximate percentiles require SQL Server 2022 and compatibility level 110 or later",
         DiagnosticCode::UnsupportedVersion);
  if (sqlServerExact && !withinGroup)
    fail("SQL Server PERCENTILE_CONT/DISC requires WITHIN GROUP (ORDER BY ...) OVER (...)");
  if (withinGroup) {
    auto call=astExpr(base);
    const auto isName=[&](std::size_t idx,std::string_view expected) {
      return canonicalIdentifier(context_.dialect,call.name[idx],idx<call.nameQuoted.size()&&call.nameQuoted[idx])==expected;
    };
    const bool isSparkWithin = lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql;
    const bool isSnowflakeWithin = dialectParserTraits(context_.dialect).hasSnowflakeParserRules;
    const bool isTrinoWithin = dialectParserTraits(context_.dialect).hasTrinoParserRules;
    const bool dialectWithinGroup = (syn.isOracle || syn.isDb2 || syn.isSqlite || syn.isH2 || context_.options.extension == SqlExtension::OpenGauss || context_.options.extension == SqlExtension::Redshift || isSparkWithin || isSnowflakeWithin || isTrinoWithin) && call.kind == ExprKind::Call && !call.name.empty();
    if (!sqlServerPercentile && !dialectWithinGroup && (!syn.isPostgres || call.kind!=ExprKind::Call ||
        call.name.empty() || call.name.size()>2 ||
        (call.name.size()==2 && !isName(0,"pg_catalog"))))
      fail("WITHIN GROUP requires a supported native aggregate",DiagnosticCode::UnsupportedSyntax);
    const auto lastIdx=call.name.size()-1;
    const bool mode=isName(lastIdx,"mode");
    if (!sqlServerPercentile && !dialectWithinGroup && !mode && !isName(lastIdx,"percentile_disc") && !isName(lastIdx,"percentile_cont"))
      fail("unknown PostgreSQL ordered-set aggregate in this frontend",DiagnosticCode::UnsupportedSyntax);
    const bool star=call.operands.size()==1 &&
        astExpr(call.operands.front()).kind==ExprKind::Star &&
        astExpr(call.operands.front()).name.empty();
    if (call.extraOrEmpty().aggregateInputOrder)
      fail("WITHIN GROUP cannot be combined with aggregate ORDER BY");
    if (call.distinct && !isSparkWithin && !isSnowflakeWithin && !isTrinoWithin)
      fail("ordered-set aggregates do not accept DISTINCT");
    if (!dialectWithinGroup) {
      if (mode && !call.operands.empty() && !star)
        fail("MODE takes no direct arguments before WITHIN GROUP");
      if (!mode && (call.operands.size()!=1 || star))
        fail("percentile requires one direct fraction argument");
    }
    if (sqlServerPercentile) {
      const auto &fraction = astExpr(call.operands.front());
      const bool signedLiteral = fraction.kind == ExprKind::Unary && fraction.operands.size() == 1 &&
          (fraction.value == "-" || fraction.value == "+");
      const auto &literal = signedLiteral ? astExpr(fraction.operands.front()) : fraction;
      if (literal.kind != ExprKind::Number || !unitFraction(literal.value, signedLiteral && fraction.value == "-")) {
        context_.report(DiagnosticCode::InvalidQueryShape, fraction.origin,
                        "SQL Server percentile requires a numeric literal between 0 and 1");
        throw ParseFailure{};
      }
    }
    const auto withinBegin = current().range.begin;
    take();
    take();
    expect("(");
    expect("ORDER");
    expect("BY");
    const auto key=expression();
    requireScalar(key);
    WindowOrdering ordering;
    ordering.descending=eat("DESC");
    if (!ordering.descending) eat("ASC");
    if (eat("NULLS")) {
      if (sqlServerPercentile) fail("SQL Server WITHIN GROUP does not allow an explicit NULL ordering");
      if (eat("FIRST")) ordering.nulls="FIRST";
      else { expect("LAST"); ordering.nulls="LAST"; }
    }
    while (dialectWithinGroup && eat(",")) (void)orderItem();
    expect(")");
    if (cstRecorder_ && previous().range.end > withinBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::WithinGroupClause, {withinBegin, previous().range.end});
      cstRecorder_->recordSpan(cst::SyntaxKind::FunctionCall, {astExpr(base).origin.begin, previous().range.end});
    }
    if (mode) call.operands.clear();
    call.operands.push_back(key);
    call.extraMut().withinGroup=std::make_shared<const WindowOrdering>(std::move(ordering));
    call.origin.end=previous().range.end;
    base=node(std::move(call));
  }
  const bool withinDistinct = syn.isPostgres &&
      context_.options.calciteExtensions && at("WITHIN") && at("DISTINCT",1);
  if (withinDistinct) {
    const auto wdBegin = current().range.begin;
    take();
    take();
    auto call=astExpr(base);
    if (call.kind!=ExprKind::Call || call.distinct || call.name.size()!=1 ||
        (!call.nameQuoted.empty() && call.nameQuoted.front()) ||
        asciiUpper(call.name.front())!="COUNT" ||
        call.operands.size()!=1 || astExpr(call.operands.front()).kind!=ExprKind::Star)
      fail("Calcite WITHIN DISTINCT currently supports COUNT(*)",DiagnosticCode::UnsupportedSyntax);
    expect("(");
    const auto start=current().range.begin;
    std::vector<ExprId> keys;
    do {
      if (keys.size()>=8)
        fail("WITHIN DISTINCT key count exceeds eight",DiagnosticCode::ResourceLimit);
      const auto key=expression();
      const auto kind=astExpr(key).kind;
      if (kind!=ExprKind::Name && kind!=ExprKind::Number && kind!=ExprKind::Cast)
        fail("WITHIN DISTINCT requires an integer column, literal or cast",DiagnosticCode::UnsupportedSyntax);
      keys.push_back(key);
    } while (eat(","));
    expect(")");
    if (cstRecorder_ && previous().range.end > wdBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {wdBegin, previous().range.end});
    // A native composite is non-NULL for COUNT even when all its fields
    // are NULL. Therefore a nullable key retains its own distinct bucket.
    const SourceRange range{start,previous().range.end};
    call.operands={node(ExprKind::Row,range,"ROW",{},std::move(keys))};
    call.name.insert(call.name.begin(),"pg_catalog");
    if (!call.nameQuoted.empty()) call.nameQuoted.insert(call.nameQuoted.begin(),false); else call.nameQuoted={false,false};
    if (call.extra() && call.extra()->parseNameRanges) { auto r=std::make_shared<std::vector<SourceRange>>(*call.extra()->parseNameRanges); r->insert(r->begin(),call.origin); call.extraMut().parseNameRanges=std::move(r); }
    call.origin.end=range.end;
    call.value="withinDistinct";
    call.distinct=true;
    base=node(std::move(call));
  }
  if (eat("FILTER")) {
    const auto filterBegin = previous().range.begin;
    if (!syn.supportsWindowFilter && !syn.isMariaDb && !lexerDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSparkSql)
      fail("FILTER aggregate clauses are unavailable in this dialect baseline");
    if (astExpr(base).kind != ExprKind::Call)
      fail("FILTER requires an aggregate call");
    expect("(");
    if (context_.options.extension == SqlExtension::DuckDb) eat("WHERE");
    else expect("WHERE");
    auto predicate = expression();
    expect(")");
    if (cstRecorder_ && previous().range.end > filterBegin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {filterBegin, previous().range.end});
      cstRecorder_->recordSpan(cst::SyntaxKind::AggregateFilterExpr, {astExpr(base).origin.begin, previous().range.end});
    }
    base =
        node(ExprKind::AggregateFilter,
              {astExpr(base).origin.begin, previous().range.end},
              "",
              {},
              {base, predicate});
  }
  auto [nullTreatment, valuePosition] = windowCallModifiers(base);
  if (syn.isOracle && at("KEEP") && at("(", 1) && eat("KEEP")) {
    const auto keepBegin = previous().range.begin;
    expect("(");
    expect("DENSE_RANK");
    if (!eat("FIRST")) expect("LAST");
    expect("ORDER");
    expect("BY");
    do { (void)orderItem(); } while (eat(","));
    expect(")");
    if (cstRecorder_ && previous().range.end > keepBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::DialectClause, {keepBegin, previous().range.end});
  }
  if (!eat("OVER")) {
    if (sqlServerExact) fail("SQL Server PERCENTILE_CONT/DISC requires OVER after WITHIN GROUP");
    return base;
  }
  const auto overBegin = previous().range.begin;
  if (withinGroup && !sqlServerExact && context_.options.extension != SqlExtension::OpenGauss &&
      !dialectParserTraits(context_.dialect).hasSnowflakeParserRules)
    fail("OVER is unavailable for this ordered-set aggregate");
  if (withinDistinct)
    fail("WITHIN DISTINCT does not support OVER",DiagnosticCode::UnsupportedSyntax);
  if (astExpr(base).kind != ExprKind::Call &&
      astExpr(base).kind != ExprKind::AggregateFilter)
    fail("OVER requires a function call");
  PendingWindow pending;
  bool copy = at("(");
  if (sqlServerExact && !copy)
    fail("SQL Server PERCENTILE_CONT/DISC requires a parenthesized OVER clause");
  if (copy) {
    pending = windowBody();
    if (sqlServerExact && (pending.parent || !pending.spec.ordering.empty() || !pending.spec.frameUnit.empty()))
      fail("SQL Server PERCENTILE_CONT/DISC allows only PARTITION BY inside OVER");
  } else {
    requireNamedWindows();
    pending.parent = namePart();
    if (syn.isPostgres)
      pending.source=WindowSource{windowName(*pending.parent),true,{},0};
  }
  if (cstRecorder_ && previous().range.end > overBegin) {
    cstRecorder_->recordSpan(cst::SyntaxKind::OverClause, {overBegin, previous().range.end});
    cstRecorder_->recordSpan(cst::SyntaxKind::WindowExpr, {astExpr(base).origin.begin, previous().range.end});
  }
  std::vector<ExprId> operands{base};
  operands.insert(operands.end(), pending.keys.begin(), pending.keys.end());
  auto result = makeExpr(ExprKind::Window,
              {astExpr(base).origin.begin, previous().range.end},
              "",
              {},
              std::move(operands));
  auto &rx = result.extraMut();
  rx.window = pending.spec; rx.windowNullTreatment = nullTreatment;
  rx.windowValuePosition = valuePosition; rx.windowSource = pending.source;
  if (pending.parent)
    result.value = "window:" + windowName(*pending.parent);
  const auto id = node(std::move(result));
  if (pending.parent) {
    if (windowScopes_.empty())
      fail("named window reference outside SELECT",
           DiagnosticCode::InvalidQueryShape);
    windowScopes_.back()->references.push_back({id, std::move(pending), copy});
  }
  return id;
}
void Parser::windowClause(ModelStatement &) {
  if (!at("WINDOW")) return;
  requireNamedWindows();
  const auto winBegin = current().range.begin;
  take();
  auto *scope = windowScopes_.back().get();
  do {
    if (scope->names.size() >= 1024)
      fail("named window count limit exceeded", DiagnosticCode::ResourceLimit);
    auto name = namePart();
    const auto key = windowName(name);
    expect("AS");
    PendingWindow definition;
    if ((lexerDialectTraits(context_.dialect).isSparkSql || context_.options.extension == SqlExtension::BigQuery) && !at("(")) {
      auto ref = namePart();
      definition.parent = std::move(ref);
      definition.pureAlias = true;
    } else {
      definition = windowBody();
    }
    if (definition.parent && !syntaxDialectTraits(context_.dialect).isMySql && !syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isSqlServer && !lexerDialectTraits(context_.dialect).isSparkSql &&
        !scope->definitions.count(windowName(*definition.parent))) {
      if(!deferWindowError(DiagnosticCode::InvalidQueryShape,definition.parent->range,
                          "copied window must refer to an earlier WINDOW definition"))
        fail("copied window must refer to an earlier WINDOW definition",DiagnosticCode::InvalidQueryShape);
    }
    if (!scope->definitions.emplace(key, std::move(definition)).second) {
      if(deferWindowError(DiagnosticCode::DuplicateAlias,name.range,"duplicate window name: "+key)) continue;
      context_.report(DiagnosticCode::DuplicateAlias, name.range,
                      "duplicate window name: " + key);
      throw ParseFailure{};
    }
    scope->names.push_back(name);
  } while (eat(","));
  if (cstRecorder_ && previous().range.end > winBegin) {
    cstRecorder_->recordSpan(cst::SyntaxKind::WindowClause, {winBegin, previous().range.end});
  }
}
void Parser::resolveWindows(ModelStatement &statement) {
  auto *scope = windowScopes_.back().get();
  std::map<std::string, int> state;
  std::function<PendingWindow(const NamePart &, std::size_t)> resolve;
  auto charge = [&](std::size_t count) {
    if (count > context_.options.limits.nodes - expandedWindowOperands_)
      fail("named window expansion limit exceeded",
           DiagnosticCode::ResourceLimit);
    expandedWindowOperands_ += count;
  };
  resolve = [&](const NamePart &name, std::size_t depth) -> PendingWindow {
    checkStop(context_);
    const auto key = windowName(name);
    auto found = scope->definitions.find(key);
    if (found == scope->definitions.end()) {
      if(deferWindowError(DiagnosticCode::InvalidQueryShape,name.range,"window not found in this SELECT scope: "+key)) return {};
      context_.report(DiagnosticCode::InvalidQueryShape, name.range,
                      "window not found in this SELECT scope: " + key);
      throw ParseFailure{};
    }
    if (depth > context_.options.limits.nesting)
      fail("named window inheritance depth exceeded",
           DiagnosticCode::ResourceLimit);
    if (state[key] == 1) {
      if(deferWindowError(DiagnosticCode::InvalidQueryShape,name.range,"cyclic named window inheritance: "+key)) return {};
      context_.report(DiagnosticCode::InvalidQueryShape, name.range,
                      "cyclic named window inheritance: " + key);
      throw ParseFailure{};
    }
    if (state[key] == 2)
      return found->second;
    state[key] = 1;
    auto value = found->second;
    const auto source=value.source;
    if (value.parent) {
      if (value.pureAlias) value = resolve(*value.parent, depth + 1);
      else value = inheritWindow(value, resolve(*value.parent, depth + 1));
    }
    value.source=source;
    charge(value.keys.size());
    found->second = value;
    state[key] = 2;
    return value;
  };
  for (const auto &name : scope->names) {
    auto value = resolve(name, 0);
    statement.namedWindows.push_back({canonicalIdentifier(context_.dialect, name.text, name.quoted), value.spec, value.keys, name.range, value.source});
  }
  for (const auto &ref : scope->references) {
    auto value = resolve(*ref.window.parent, 0);
    if (ref.copy)
      value = inheritWindow(ref.window, value);
    charge(value.keys.size());
    auto &expression = astExprMut(ref.expression);
    const auto base = expression.operands.front();
    expression.extraMut().window = value.spec;
    expression.operands = {base};
    expression.operands.insert(expression.operands.end(), value.keys.begin(),
                               value.keys.end());
  }
}

bool Parser::queryAhead(std::size_t ahead) const {
  const std::size_t probeIndex = cursor_ + ahead;
  const std::uint64_t memoKey =
      LookaheadMemoCache::makeKey(probeIndex, LookaheadMemoCache::ProbeKind::QueryAhead);
  if (const auto it = lookaheadMemo_.entries.find(memoKey); it != lookaheadMemo_.entries.end()) {
    ++lookaheadMemo_.hits;
    return it->second.hit;
  }
  std::size_t scan = ahead;
  while (at("(", scan) && scan < context_.options.limits.nesting)
    ++scan;
  const bool hit = at("SELECT", scan) || at("WITH", scan) ||
         ((context_.options.extension == SqlExtension::DuckDb ||
           context_.options.extension == SqlExtension::FabricWarehouse) && at("FROM", scan)) ||
         tableQueryAhead(scan) ||
         valuesQueryAhead(scan);
  if (lookaheadMemo_.entries.size() < LookaheadMemoCache::kMaxEntries) {
    lookaheadMemo_.entries.emplace(memoKey, LookaheadMemoCache::Entry{hit, cursor_ + scan});
  }
  return hit;
}
bool Parser::mysqlParenthesizedScalarQueryAhead() {
  const auto traits = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  if (!(traits.isNativeMySql || traits.isMariaDb) ||
      !at("(") || !queryAhead(1))
    return false;
  if (mysqlClosingParens_.empty()) mysqlClosingParens_.resize(tokens_.size());
  if (!mysqlClosingParens_[cursor_]) {
    std::vector<std::size_t> openings;
    for (auto index = cursor_; index < tokens_.size(); ++index) {
      if ((index & 255u) == 0) checkStop(context_);
      const auto ahead = index - cursor_;
      if (tokens_[index].kind == TokenKind::End || at(";", ahead)) break;
      if (at("(", ahead)) {
        if (const auto end = mysqlClosingParens_[index]; end && end < tokens_.size()) index = end;
        else openings.push_back(index);
      } else if (at(")", ahead)) {
        mysqlClosingParens_[openings.back()] = index;
        openings.pop_back();
        if (openings.empty()) break;
      }
    }
    for (const auto open : openings) mysqlClosingParens_[open] = tokens_.size();
  }
  const auto end = mysqlClosingParens_[cursor_];
  if (end >= tokens_.size()) return false;
  const auto next = end + 1 - cursor_;
  // An arithmetic or row expression can also begin with a nested SELECT.
  return at("ORDER", next) || at("LIMIT", next) || at("UNION", next) || at("INTERSECT", next) ||
      at("EXCEPT", next) || at("FOR", next) || at("LOCK", next);
}
bool Parser::tableQueryAhead(std::size_t ahead) const {
  return syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsTableQuery && at("TABLE", ahead);
}
bool Parser::valuesQueryAhead(std::size_t ahead) const {
  return syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).supportsValuesQuery && at("VALUES", ahead);
}
int Parser::setPrecedence() const {
  if (at("INTERSECT"))
    return context_.options.extension != SqlExtension::MariaDbOracle &&
        intersectBindsTighter(context_.dialect) ? 20 : 10;
  if (at("UNION") || at("EXCEPT") || at("MINUS"))
    return 10;
  if (context_.options.extension == SqlExtension::BigQuery &&
      (((at("LEFT") || at("FULL")) && (at("UNION", 1) || (at("OUTER", 1) && at("UNION", 2)))) ||
       ((at("OUTER") || at("INNER")) && at("UNION", 1))))
    return 10;
  return 0;
}
void Parser::setTail(ModelStatement &left, int minimum, bool mysqlOuterResult, std::size_t mySqlCteBase,
                          bool setDestinationAllowed) {
  while (setPrecedence() && setPrecedence() >= minimum) {
    const auto precedence = setPrecedence();
    bool outerSetOp = false;
    if (context_.options.extension == SqlExtension::BigQuery && (eat("LEFT") || eat("FULL"))) {
      outerSetOp = true;
      (void)eat("OUTER");
    } else if (context_.options.extension == SqlExtension::BigQuery && (eat("OUTER") || eat("INNER"))) {
      outerSetOp = true;
    }
    const auto token = take();
    const auto op = asciiUpper(token.value);
    const auto dialect = context_.dialect;
    const DialectProfile profile{dialect, context_.options.extension};
    const auto syn = syntaxDialectTraits(profile);
    const auto oracleModern = featureStatus(dialect, context_.options, SqlFeature::OracleModernSetOperators);
    const auto indicate = [&](std::string message, DiagnosticCode code) {
      context_.report(code, token.range, std::move(message));
      throw ParseFailure{};
    };
    if (left.ext().mysqlFileOutput || left.ext().mysqlSelectInto)
      indicate("INTO belongs to the final operand or end of a set query", DiagnosticCode::InvalidQueryShape);
    if (syn.isFirebird && op != "UNION")
      indicate("Firebird set queries support UNION only", DiagnosticCode::ExpectedToken);
    if (op == "MINUS") {
      if (syn.isH2 && !supportsH2ModeFeature(profile.extension, H2ModeFeature::Minus))
        indicate("this H2 mode uses EXCEPT in place of MINUS", DiagnosticCode::UnsupportedSyntax);
      if (profile.extension == SqlExtension::MariaDbOracle) {
        if (!context_.options.mariaDbAtLeast(10, 6))
          indicate("MINUS in MariaDB Oracle mode requires MariaDB 10.6 or later", DiagnosticCode::UnsupportedVersion);
      } else if (!syn.allowsMinusOperator) {
        indicate("MINUS set operator is not enabled in this SQL dialect", DiagnosticCode::UnsupportedSyntax);
      }
    }
    if (op == "EXCEPT" && syn.isOracleNonDameng && oracleModern != FeatureStatus::Available)
      indicate("Oracle EXCEPT requires native Oracle 21c or later; use MINUS for distinct results",
               oracleModern == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                  : DiagnosticCode::UnsupportedSyntax);
    const auto kind = op == "UNION" ? SetKind::Union : op == "INTERSECT" ? SetKind::Intersect : SetKind::Except;
    if (syn.isExactMySql && kind != SetKind::Union &&
        featureStatus(dialect, context_.options, SqlFeature::MySqlIntersectExcept) == FeatureStatus::RequiresNewerVersion)
      indicate("INTERSECT and EXCEPT require MySQL 8.0.31 or later", DiagnosticCode::UnsupportedVersion);
    const bool oracleQuantifier = syn.isOracleNonDameng;
    const bool edbMinus = profile.extension == SqlExtension::EdbAdvancedServer && op == "MINUS";
    const auto allowAll = !edbMinus && supportsSetAll(profile, kind) &&
        (!oracleQuantifier || kind == SetKind::Union || oracleModern == FeatureStatus::Available);
    const auto allowDistinct = !edbMinus && supportsExplicitSetDistinct(profile, kind) &&
        (!oracleQuantifier || oracleModern == FeatureStatus::Available);
    const auto offer = [&](bool quantifier) {
      if (!completionNameAhead()) return;
      auto &site = *nameCompletionProbe_;
      site.keywords = {"SELECT"};
      if (syn.supportsSetOperandParens) site.keywords.emplace_back("(");
      if (syn.supportsTableQuery) site.keywords.emplace_back("TABLE");
      if (syn.isExactMySql || syn.isPostgres || syn.isSqlite || syn.isH2 || syn.isDb2 || syn.isTrino)
        site.keywords.emplace_back("VALUES");
      if (quantifier && allowAll) site.keywords.emplace_back("ALL");
      if (quantifier && allowDistinct) site.keywords.emplace_back("DISTINCT");
      site.keywordPunctuation = true;
    };
    offer(true);
    const bool all = eat("ALL");
    if (all && !allowAll) {
      if (edbMinus) indicate("EDB MINUS does not accept ALL", DiagnosticCode::ExpectedToken);
      if (syn.isH2) fail("H2 only permits ALL with UNION");
      indicate("ALL is unavailable for this set operator on the selected server",
               oracleModern == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                  : DiagnosticCode::UnsupportedSyntax);
    }
    const bool distinct = at("DISTINCT");
    if (distinct) {
      if (all || !allowDistinct)
        fail("DISTINCT is unavailable after this set operator or quantifier",
             !all && oracleModern == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                                         : DiagnosticCode::ExpectedToken);
      take();
    }
    if (all || distinct) offer(false);
    bool setByName = outerSetOp;
    if ((profile.extension == SqlExtension::DuckDb || dialectParserTraits(dialect).hasSnowflakeParserRules) && at("BY") && at("NAME", 1)) { take(); take(); setByName = true; }
    if (profile.extension == SqlExtension::BigQuery) {
      (void)eat("STRICT");
      if (eat("CORRESPONDING")) {
        setByName = true;
        if (eat("BY")) { expect("("); do { (void)namePart(true); } while (eat(",")); expect(")"); }
      } else if (at("BY") && at("NAME", 1)) {
        take(); take();
        setByName = true;
        if (eat("ON")) { expect("("); do { (void)namePart(true); } while (eat(",")); expect(")"); }
      }
    }
    ModelStatement right;
    if (eat("(")) {
      if (syn.isSqlite)
        fail("SQLite set operands require a SELECT/derived-query wrapper, not "
             "direct parentheses",
             DiagnosticCode::UnsupportedSyntax);
      right = select(true, false, false, mysqlOuterResult, mySqlCteBase);
      if ((right.ext().mysqlSelectInto && right.ext().mysqlSelectInto->placement != MySqlIntoPlacement::Projection) ||
          (right.ext().mysqlFileOutput && right.ext().mysqlFileOutput->placement != MySqlIntoPlacement::Projection)) {
        const auto origin = right.ext().mysqlSelectInto ? right.ext().mysqlSelectInto->origin : right.ext().mysqlFileOutput->origin;
        context_.report(DiagnosticCode::InvalidQueryShape, origin,
                        "a trailing INTO belongs outside the parenthesized set operand");
        throw ParseFailure{};
      }
      expect(")");
    } else {
      if (!at("SELECT") && !tableQueryAhead() && !valuesQueryAhead())
        fail("expected query operand after set operator");
      right = select(false, true, true, false, mySqlCteBase, {}, setDestinationAllowed);
    }
    if ((right.ext().mysqlFileOutput || right.ext().mysqlSelectInto) && setPrecedence())
      fail("INTO belongs to the final operand or end of a set query", DiagnosticCode::InvalidQueryShape);
    if (setPrecedence() > precedence)
      setTail(right, precedence + 1, mysqlOuterResult, mySqlCteBase, setDestinationAllowed);
    ModelStatement parent;
    parent.kind = StatementKind::Select;
    parent.origin = {left.origin.begin, right.origin.end};
    parent.mutExt().mysqlSelectInto = std::move(right.mutExt().mysqlSelectInto);
    parent.mutExt().mysqlFileOutput = std::move(right.mutExt().mysqlFileOutput);
    if (setDestinationAllowed) {
      const bool leftDestination = left.ddl && left.ddl->fabricWarehouseTable &&
                                   left.ddl->fabricWarehouseTable->selectInto;
      const bool rightDestination = right.ddl && right.ddl->fabricWarehouseTable &&
                                    right.ddl->fabricWarehouseTable->selectInto;
      if (leftDestination && rightDestination) {
        context_.report(DiagnosticCode::InvalidQueryShape, *right.ddl->fabricWarehouseTable->selectInto,
                        "Fabric Warehouse set queries allow only one SELECT INTO destination");
        throw ParseFailure{};
      }
      if (leftDestination) parent.ddl = std::exchange(left.ddl, std::nullopt);
      if (rightDestination) parent.ddl = std::exchange(right.ddl, std::nullopt);
    }
    if (left.ddl && (left.ddl->sapAseSelectInto || left.ddl->sqlServerSelectInto)) {
      parent.ddl = std::move(left.ddl);
      left.ddl.reset();
    }
    SetOperation set;
    set.kind = kind;
    set.all = all;
    set.byName = setByName;
    set.origin = token.range;
    set.left = storeQuery(std::move(left));
    set.right = storeQuery(std::move(right));
    parent.setOperation = set;
    syntaxNode();
    left = std::move(parent);
    if (cstRecorder_ && previous().range.end > token.range.begin) {
      cstRecorder_->recordSpan(cst::SyntaxKind::SetOperationClause,
                               {token.range.begin, previous().range.end});
    }
  }
}

ExprId Parser::caseExpression(std::size_t begin) {
  std::vector<ExprId> operands;
  // Only offer branch delimiters once the preceding operand has been parsed.
  // A nested CASE consumes its own END before the outer branch is considered.
  const auto indexCase = [&](std::initializer_list<const char *> choices) {
    if (!nameCompletionProbe_ || !mysqlExpressionIndex_ ||
        !syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeMySql ||
        current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywordPunctuation = true;
    site.keywords.clear();
    for (const auto *word : choices)
      if (!at(word, 1)) site.keywords.emplace_back(word);
  };
  indexCase({"WHEN"});
  const bool simple = !at("WHEN");
  if (simple) {
    operands.push_back(expression());
    indexCase({"WHEN"});
  }
  expect("WHEN");
  auto whenBegin = previous().range.begin;
  const bool h2ExtCase = simple && dialectParserTraits(context_.dialect).hasH2ParserRules;
  do {
    if (h2ExtCase) {
      const auto h2WhenStart = current().range.begin;
      const auto isH2PredicateOp = [&] {
        return at("IS") || at("IN") || at("LIKE") || at("ILIKE") || at("REGEXP") || at("BETWEEN") ||
               (at("NOT") && (at("IN", 1) || at("LIKE", 1) || at("ILIKE", 1) || at("REGEXP", 1) || at("BETWEEN", 1))) ||
               at("=") || at("<>") || at("!=") || at("<") || at("<=") || at(">") || at(">=");
      };
      if (isH2PredicateOp()) {
        std::string op;
        if (eat("IS")) {
          op = "IS";
          if (eat("NOT")) op += " NOT";
          if (eat("NULL")) op += " NULL";
          else if (eat("TRUE")) op += " TRUE";
          else if (eat("FALSE")) op += " FALSE";
          else if (eat("UNKNOWN")) op += " UNKNOWN";
          else if (eat("DISTINCT")) { expect("FROM"); (void)expression(); }
          else if (eat("JSON")) { (void)(eat("VALUE") || eat("ARRAY") || eat("OBJECT") || eat("SCALAR")); }
        } else {
          const bool neg = eat("NOT");
          if (eat("IN")) {
            op = neg ? "NOT IN" : "IN";
            expect("(");
            int d = 1;
            while (d > 0 && current().kind != TokenKind::End) {
              if (at("(")) ++d;
              else if (at(")")) { if (--d == 0) break; }
              take();
            }
            expect(")");
          } else if (eat("BETWEEN")) {
            op = neg ? "NOT BETWEEN" : "BETWEEN";
            (void)expression(50);
            expect("AND");
            (void)expression(50);
          } else if (eat("LIKE") || eat("ILIKE") || eat("REGEXP")) {
            op = (neg ? "NOT " : "") + asciiUpper(previous().value);
            (void)expression(50);
            if (eat("ESCAPE")) (void)expression(50);
          } else {
            op = take().value;
            (void)expression(50);
          }
        }
        operands.push_back(node(ExprKind::Binary, {h2WhenStart, previous().range.end}, std::move(op), {}, {operands.front()}));
      } else {
        operands.push_back(expression());
      }
      while (eat(",")) {
        if (isH2PredicateOp()) {
          while (current().kind != TokenKind::End && !at(",") && !at("THEN")) {
            if (at("(")) { take(); int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
            else take();
          }
        } else {
          (void)expression();
        }
      }
    } else {
      operands.push_back(expression());
    }
    indexCase({"THEN"});
    if (expectRecoverable("THEN")) operands.push_back(parseRecoverableCaseBranchExpr(current().range.begin));
    else operands.push_back(makeErrorExpr({begin, current().range.begin}));
    indexCase({"WHEN", "ELSE", "END"});
    if (cstRecorder_ && previous().range.end > whenBegin) cstRecorder_->recordSpan(cst::SyntaxKind::WhenClause, {whenBegin, previous().range.end});
  } while (eat("WHEN") ? (whenBegin = previous().range.begin, true) : false);
  const bool hasElse = eat("ELSE");
  if (hasElse) {
    const auto elseBegin = previous().range.begin;
    operands.push_back(parseRecoverableCaseBranchExpr(current().range.begin));
    if (cstRecorder_ && previous().range.end > elseBegin) cstRecorder_->recordSpan(cst::SyntaxKind::ElseClause, {elseBegin, previous().range.end});
    indexCase({"END"});
  }
  expectRecoverable("END");
  auto e = makeExpr(ExprKind::Case,
         {begin, previous().range.end},
         simple ? "simple" : "searched",
         {},
         std::move(operands));
  if (!hasElse) e.extraMut().implicitCaseElse = true;
  if (cstRecorder_ && previous().range.end > begin) {
    cstRecorder_->recordSpan(cst::SyntaxKind::CaseExpression, {begin, previous().range.end});
  }
  return node(std::move(e));
}
} // namespace quesail::sql::compiler
