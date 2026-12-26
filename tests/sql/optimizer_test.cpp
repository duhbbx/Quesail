#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/materialized_view.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>
#include <string_view>
using namespace quesail::sql;
namespace sc = compiler;
namespace opt = optimizer;
void check(bool value, const std::string &message) {
  if (!value)
    throw std::runtime_error(message);
}
sc::ModelProgram parse(const std::string &sql) {
  auto c = sc::compile(sc::Dialect::PostgreSQL, sql);
  check(c->ok(), c->diagnostics.empty()
                     ? "invalid SQL"
                     : c->diagnostics.front().message + " in " + sql);
  return c->model;
}
void sqlGlotPredicateSimplification() {
  // Adapted to WHERE predicates from SQLGlot v28.10.1, simplify.sql.
  // https://github.com/tobymao/sqlglot/blob/9b327224d8a8e84c8ce3636b6629215845abb1fd/tests/fixtures/optimizer/simplify.sql#L40
  const struct {
    const char *input;
    const char *expected;
    bool retainsRow;
  } cases[] = {{"1.0 = 1", "TRUE", true},
               {"NULL AND FALSE", "FALSE", false},
               {"NULL OR TRUE", "TRUE", true},
               {"FALSE OR NULL", "NULL AND TRUE", false}};
  const auto optimize = [](const char *predicate) {
    return opt::optimize(parse(std::string("SELECT 1 WHERE ") + predicate));
  };
  for (const auto &sample : cases) {
    const auto input = optimize(sample.input);
    const auto expected = optimize(sample.expected);
    const auto label = std::string("SQLGlot simplify: ") + sample.input;
    check(input.ok() && expected.ok(), label + " did not produce a plan");
    const double rowCount = sample.retainsRow ? 1 : 0;
    check(input.best.nodes.at(input.best.root).rows == rowCount &&
              expected.best.nodes.at(expected.best.root).rows == rowCount,
          label + " changed WHERE row retention");
    const std::string_view rule = sample.retainsRow ? "FilterRemoveTrue" : "FilterToEmpty";
    check(std::any_of(input.rules.begin(), input.rules.end(), [&](const auto &event) {
      return event.rule == rule;
    }), label + " did not reduce the predicate");
  }
}
void materializedViewMatching() {
  sc::SqlType nativeInt;
  nativeInt.family=sc::TypeFamily::Integer;
  nativeInt.bits=32;
  nativeInt.unsignedInteger=false;
  const auto type=std::make_shared<const sc::SqlType>(nativeInt);
  sc::TableDefinition base;
  base.database="fixture";base.schema="public";base.name="source_rows";
  base.columns={{"window_key",sc::ValueType::Integer,type},{"row_value",sc::ValueType::Integer,type},
                {"hidden",sc::ValueType::Integer,type}};
  auto storage=base;
  storage.name="mv_rows";
  storage.kind=sc::ObjectKind::MaterializedView;
  storage.columns={{"stored_value",sc::ValueType::Integer,type},{"stored_key",sc::ValueType::Integer,type}};
  sc::MemoryCatalog catalog;
  catalog.tables={base,storage};
  const sc::NameResolutionContext names{"fixture","public",sc::Dialect::PostgreSQL};
  const auto compile=[&](const std::string &sql) {
    auto result=sc::compile(names.dialect,sql,{},&catalog,names);
    check(result->ok(),result->diagnostics.empty()?"invalid materialization fixture":result->diagnostics.front().message);
    return result->model;
  };
  const auto definition=compile("CREATE MATERIALIZED VIEW public.mv_rows (stored_value,stored_key) AS "
                                "SELECT row_value,window_key FROM public.source_rows WHERE window_key>=5;");
  const auto query=compile("SELECT r.row_value AS output_value FROM public.source_rows r "
                           "WHERE r.window_key>=5 AND r.window_key<9;");
  const auto rewrite=opt::rewriteMaterializedView(query,definition,storage,opt::MaterializationSnapshot::Equivalent);
  check(rewrite.ok(),rewrite.diagnostics.empty()?"missing materialized SQL":rewrite.diagnostics.front().message);
  check(rewrite.sql.find("\"stored_value\" AS \"output_value\"")!=std::string::npos &&
        rewrite.sql.find("\"public\".\"mv_rows\"")!=std::string::npos &&
        rewrite.sql.find("\"stored_key\" < 9")!=std::string::npos &&
        rewrite.sql.find(">= 5")==std::string::npos,
        "view substitution missed name mapping or predicate compensation: "+rewrite.sql);
  check(!opt::rewriteMaterializedView(query,definition,storage).ok(),"unchecked materialization was substituted");
  auto present=base;
  present.kind=sc::ObjectKind::MaterializedView;
  present.name="mv_current";
  auto recent=present;
  recent.name="mv_recent";
  const auto currentDefinition=compile(
      "CREATE MATERIALIZED VIEW public.mv_current AS SELECT window_key,row_value,hidden "
      "FROM public.source_rows WHERE window_key>=5;");
  const auto recentDefinition=compile(
      "CREATE MATERIALIZED VIEW public.mv_recent AS SELECT window_key,row_value,hidden "
      "FROM public.source_rows WHERE window_key>=8;");
  const auto selectAll=compile("SELECT * FROM public.source_rows WHERE window_key>=6;");
  const auto candidates=opt::rewriteMaterializedViews(selectAll,{
      {&recentDefinition,&recent,opt::MaterializationSnapshot::Equivalent},
      {&currentDefinition,&present,opt::MaterializationSnapshot::Equivalent},
      {&currentDefinition,&present,opt::MaterializationSnapshot::Unverified}},
      {},opt::MaterializationCoverage::AllowPartial);
  check(candidates.candidates.size()==2 && candidates.diagnostics.empty(),
        "verified materialization registry did not find both coverage levels");
  const auto &complete=candidates.candidates.front(), &partialMatch=candidates.candidates.back();
  check(complete.registration==1 && !complete.compensates &&
        complete.pattern==opt::MaterializationPattern::FilteredScan &&
        complete.sql.find("\"mv_current\"")!=std::string::npos &&
        complete.sql.find("\"hidden\"")!=std::string::npos &&
        partialMatch.registration==0 && partialMatch.compensates &&
        partialMatch.sql.find("UNION ALL")!=std::string::npos,
        "materialized filtered scan lost columns, NULL compensation, or complete-match preference");
  const auto projectMatch=opt::rewriteMaterializedViews(query,{
      {&definition,&storage,opt::MaterializationSnapshot::Equivalent}});
  check(projectMatch.candidates.size()==1 &&
        projectMatch.candidates.front().pattern==opt::MaterializationPattern::ProjectFilter,
        "project/filter match lost its planner evidence");
  for (const auto *ineligible : {
      "SELECT row_value FROM public.source_rows WHERE window_key>=4;",
      "SELECT row_value FROM public.source_rows WHERE window_key>=6 AND hidden=8;",
      "SELECT row_value FROM public.source_rows WHERE window_key IS NULL;",
      "SELECT row_value FROM ONLY public.source_rows WHERE window_key>=5;",
      "SELECT row_value FROM public.source_rows WHERE window_key>=5 OR hidden=7;",
      "SELECT DISTINCT row_value FROM public.source_rows WHERE window_key>=5;"}) {
    check(!opt::rewriteMaterializedView(compile(ineligible),definition,storage,opt::MaterializationSnapshot::Equivalent).ok(),
          "unsafe materialization was accepted for "+std::string(ineligible));
  }
  const auto partial = [&](const sc::ModelProgram &statement, sc::GenerationOptions options = {}) {
    return opt::rewriteMaterializedView(statement, definition, storage,
        opt::MaterializationSnapshot::Equivalent, std::move(options), opt::MaterializationCoverage::AllowPartial);
  };
  const auto overlap = compile(
      "SELECT s.row_value AS result FROM public.source_rows AS s WHERE s.window_key<9;");
  const auto compensated = partial(overlap);
  check(compensated.ok(), compensated.diagnostics.empty() ?
        "missing compensation" : compensated.diagnostics.front().message);
  check(compensated.sql.find("UNION ALL") != std::string::npos &&
        compensated.sql.find("IS NOT TRUE") != std::string::npos &&
        compensated.sql.find("\"stored_key\" < 9") != std::string::npos &&
        compensated.sql.find("\"public\".\"source_rows\"") != std::string::npos,
        "partial materialization produced an invalid split: "+compensated.sql);
  check(partial(compile("SELECT row_value FROM public.source_rows;")).ok(),
        "an unfiltered query cannot use a partial materialization");
  check(!partial(compile("SELECT row_value FROM public.source_rows WHERE window_key<=4;")).ok(),
        "a disjoint materialization was used");
  check(!partial(compile("SELECT row_value FROM public.source_rows WHERE hidden=1 AND hidden=2;")).ok(),
        "an unsatisfiable query got a materialization split");
  check(!partial(compile("SELECT row_value FROM public.source_rows WHERE hidden=8;")).ok(),
        "missing materialized column was ignored in partial mode");
  sc::GenerationOptions narrowOutput;
  narrowOutput.maxBytes = compensated.sql.size() - 1;
  check(!partial(overlap, narrowOutput).ok(), "combined materialized SQL exceeded the output budget");
  auto missingColumn=storage;
  missingColumn.columns.front().name="different_name";
  check(!opt::rewriteMaterializedView(query,definition,missingColumn,opt::MaterializationSnapshot::Equivalent).ok(),
        "wrong materialization layout was accepted");
  sc::GenerationOptions cancelled;
  cancelled.shouldStop=[] { return true; };
  const auto stopped=opt::rewriteMaterializedView(query,definition,storage,opt::MaterializationSnapshot::Equivalent,cancelled);
  check(!stopped.ok() && stopped.sql.empty() && stopped.diagnostics.front().code==sc::DiagnosticCode::Stopped,
        "materialization cancellation published SQL");
  auto grouped = storage;
  grouped.name = "mv_grouped";
  auto countType = nativeInt;
  countType.bits = 64;
  grouped.columns = {{"bucket",sc::ValueType::Integer,type},
                     {"stored_count",sc::ValueType::Integer,std::make_shared<const sc::SqlType>(countType)},
                     {"stored_min",sc::ValueType::Integer,type}};
  catalog.tables.push_back(grouped);
  const auto groupedDefinition = compile(
      "CREATE MATERIALIZED VIEW public.mv_grouped (bucket,stored_count,stored_min) AS "
      "SELECT window_key,COUNT(*),MIN(row_value) FROM public.source_rows "
      "WHERE hidden IS NOT NULL GROUP BY window_key,hidden;");
  const auto rollup = compile(
      "SELECT window_key AS k,COUNT(*),MIN(row_value) AS v FROM public.source_rows "
      "WHERE hidden IS NOT NULL AND window_key>=6 GROUP BY window_key;");
  const auto summarized = opt::rewriteMaterializedView(
      rollup,groupedDefinition,grouped,opt::MaterializationSnapshot::Equivalent);
  check(summarized.ok(), summarized.diagnostics.empty()?"missing materialized rollup":
        summarized.diagnostics.front().message);
  check(summarized.sql.find("pg_catalog.sum(\"stored_count\")")!=std::string::npos &&
        summarized.sql.find("pg_catalog.min(\"stored_min\")")!=std::string::npos &&
        summarized.sql.find("GROUP BY \"bucket\"")!=std::string::npos &&
        summarized.sql.find("\"bucket\" >= 6")!=std::string::npos,
        "materialized rollup lost count/min state or a grouping-key filter");
  const auto groupedCandidates=opt::rewriteMaterializedViews(rollup,{
      {&groupedDefinition,&grouped,opt::MaterializationSnapshot::Equivalent}});
  check(groupedCandidates.candidates.size()==1 &&
        groupedCandidates.candidates.front().pattern==opt::MaterializationPattern::ProjectAggregate,
        "project/aggregate match lost its planner evidence");
  auto peer=base;
  peer.name="peer_rows";
  auto joined=storage;
  joined.name="mv_joined";
  joined.columns={{"lhs",sc::ValueType::Integer,type},{"rhs",sc::ValueType::Integer,type}};
  catalog.tables.push_back(peer);
  catalog.tables.push_back(joined);
  const auto joinedDefinition=compile(
      "CREATE MATERIALIZED VIEW public.mv_joined(lhs,rhs) AS "
      "SELECT a.row_value,b.row_value FROM public.source_rows a JOIN public.peer_rows b "
      "ON a.window_key=b.window_key WHERE b.row_value>=5;");
  const auto eachSide=compile(
      "SELECT p.row_value AS left_value,q.row_value AS right_value "
      "FROM public.source_rows p JOIN public.peer_rows q ON q.window_key=p.window_key "
      "WHERE p.row_value<50 AND q.row_value>=7;");
  const auto joinedSql=opt::rewriteMaterializedView(
      eachSide,joinedDefinition,joined,opt::MaterializationSnapshot::Equivalent);
  check(joinedSql.ok(),joinedSql.diagnostics.empty()?"missing join rewrite":joinedSql.diagnostics.front().message);
  check(joinedSql.sql.find("\"lhs\" < 50")!=std::string::npos &&
        joinedSql.sql.find("\"rhs\" >= 7")!=std::string::npos && joinedSql.sql.find("JOIN")==std::string::npos,
        "overlapping column names in the two sources changed predicate ownership");

}
void transitiveJoinPredicates() {
  const auto integer = std::make_shared<const sc::SqlType>(
      *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "integer"));
  const auto table = [&](const char *name) {
    sc::TableDefinition result;
    result.database = "fixture";
    result.schema = "public";
    result.name = name;
    result.columns = {{"key", sc::ValueType::Integer, integer}, {"payload", sc::ValueType::Integer, integer}};
    result.rowSecurityDisabledKnown = result.noDescendantsKnown = true;
    return result;
  };
  sc::MemoryCatalog catalog;
  catalog.tables = {table("left_input"), table("right_input"), table("third_input"), table("fourth_input")};
  const sc::NameResolutionContext names{"fixture", "public", sc::Dialect::PostgreSQL};
  const auto plan = [&](const char *sql, bool enabled = true) {
    auto parsed = sc::compile(names.dialect, sql, {}, &catalog, names);
    check(parsed->ok(), parsed->diagnostics.empty() ? "invalid join fixture" : parsed->diagnostics.front().message);
    opt::PlannerOptions options;
    options.filterPushdown = enabled;
    options.heuristic.rules = {opt::HepRule::JoinPushTransitivePredicates};
    const auto optimized = opt::optimize(parsed->model, nullptr, options);
    check(optimized.ok() && optimized.heuristicComplete, optimized.diagnostics.empty() ?
          "no complete transitive predicate plan" : optimized.diagnostics.front().message);
    return optimized;
  };
  const auto occurrences = [](const auto &plan) {
    return std::count_if(plan.rules.begin(), plan.rules.end(), [](const auto &rule) {
      return rule.rule == "HepJoinPushTransitivePredicates";
    });
  };
  {
    const auto parsed = sc::compile(names.dialect,
        "SELECT payload FROM left_input WHERE key >= 7 AND 7 <= key AND "
        "payload IS NOT NULL AND payload IS NOT NULL AND key < 10 AND random() >= 0 AND random() >= 0",
        {}, &catalog, names);
    check(parsed->ok(), "duplicate predicate fixture did not compile");
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::FilterDuplicatePredicates};
    const auto result = opt::optimize(parsed->model, nullptr, options);
    const auto rule = std::find_if(result.rules.begin(), result.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterDuplicatePredicates";
    });
    check(result.ok() && rule != result.rules.end() &&
          result.logical.nodes.at(rule->before).rexPredicates.size() == 7 &&
          result.logical.nodes.at(rule->after).rexPredicates.size() == 5,
          "duplicate filtering lost a distinct or volatile predicate");
  }
  {
    constexpr auto query =
        "SELECT payload FROM left_input WHERE key >= 0 AND 3 < key AND key >= 3 AND "
        "10 > key AND key < 20 AND payload IS NOT NULL AND random() >= 0 AND key > $1";
    const auto parsed = sc::compile(names.dialect, query, {}, &catalog, names);
    check(parsed->ok(), "integer-bound fixture did not compile");
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::FilterIntegerBounds};
    const auto result = opt::optimize(parsed->model, nullptr, options);
    const auto rule = std::find_if(result.rules.begin(), result.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterIntegerBounds";
    });
    check(result.ok() && rule != result.rules.end(), "integer bounds were not reduced");
    const auto &before = result.logical.nodes.at(rule->before).rexPredicates;
    const auto &after = result.logical.nodes.at(rule->after).rexPredicates;
    check(before.size() == 8 && after.size() == 5, "integer-bound filtering changed unrelated predicates");
    for (std::size_t i = 0; i < after.size(); ++i) {
      constexpr std::size_t retained[] = {1, 3, 5, 6, 7};
      const auto &am = result.logical.rex.get(after[i]).modelRef, &bm = result.logical.rex.get(before[retained[i]]).modelRef;
      check(am.query == bm.query && am.expression == bm.expression, "integer-bound filtering changed strictness, binding or predicate order");
    }
    const auto printable = sc::compile(names.dialect,
        "SELECT key FROM left_input WHERE key >= 0 AND 3 < key AND 10 > key AND key < 20",
        {}, &catalog, names);
    check(printable->ok(), "printable integer-bound fixture did not compile");
    const auto printablePlan = opt::optimize(printable->model, nullptr, options);
    const auto emitted = opt::generatePlanSql(printablePlan.logical, printablePlan.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "integer-bound plan SQL was empty" : emitted.diagnostics.front().message);
    const auto roundTrip = sc::compile(names.dialect, emitted.sql, {}, &catalog, names);
    check(roundTrip->ok(), roundTrip->diagnostics.empty() ? "integer-bound plan SQL did not reparse" :
          roundTrip->diagnostics.front().message + " in " + emitted.sql);
    auto operatorNamespace = names;
    operatorNamespace.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(
        std::vector<sc::PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    const auto shadowed = sc::compile(names.dialect,
        "SELECT key FROM public.left_input WHERE key >= 0 AND key > 3",
        {}, &catalog, operatorNamespace);
    check(shadowed->ok(), "custom operator namespace fixture did not compile");
    const auto unproven = opt::optimize(shadowed->model, nullptr, options);
    check(std::none_of(unproven.rules.begin(), unproven.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterIntegerBounds";
    }), "integer-bound rule assumed built-in operators could not be shadowed");
    options.filterPushdown = false;
    const auto disabled = opt::optimize(parsed->model, nullptr, options);
    check(std::none_of(disabled.rules.begin(), disabled.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterIntegerBounds";
    }), "integer-bound rule ran with filtering disabled");
  }
  {
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::FilterIntegerPointSets};
    const auto optimize = [&](std::string_view predicate, const sc::NameResolutionContext &scope) {
      const auto parsed = sc::compile(scope.dialect,
          "SELECT payload FROM public.left_input WHERE " + std::string(predicate), {}, &catalog, scope);
      check(parsed->ok(), "invalid integer IN fixture");
      auto optimized = opt::optimize(parsed->model, nullptr, options);
      check(optimized.ok() && optimized.heuristicComplete, "incomplete integer IN plan");
      return optimized;
    };
    const auto rewritten = optimize("key IN (1, 2, 3, 3, 4, NULL) AND key >= 2 AND key < 4 AND key <> 2", names);
    const auto rule = [](const auto &plan) {
      return std::find_if(plan.rules.begin(), plan.rules.end(), [](const auto &item) {
        return item.rule == "HepFilterIntegerPointSets";
      });
    };
    const auto step = rule(rewritten);
    check(step != rewritten.rules.end(), "integer IN candidates were not narrowed");
    const auto &before = rewritten.logical.nodes.at(step->before).rexPredicates;
    const auto &after = rewritten.logical.nodes.at(step->after).rexPredicates;
    check(before.size() == 4 && after.size() == 4, "IN narrowing dropped other predicates");
    const auto &afterRef = rewritten.logical.rex.get(after.front()).modelRef;
    const auto &query = rewritten.logical.program.at(afterRef.query - 1); const auto &narrowed = query.expressions.at(afterRef.expression);
    check(narrowed.operands.size() == 3 &&
          query.expressions.at(narrowed.operands[1]).value == "3" &&
          query.expressions.at(narrowed.operands[2]).kind == sc::ExprKind::Null,
          "IN narrowing lost the surviving integer or NULL");
    const auto emitted = opt::generatePlanSql(rewritten.logical, rewritten.heuristicRoot);
    check(emitted.ok() && sc::compile(names.dialect, emitted.sql, {}, &catalog, names)->ok(),
          "IN narrowing emitted invalid PostgreSQL");

    const auto volatileFilter = optimize("key IN (1, 2, 3) AND key > 1 AND random() > 0.2", names);
    check(rule(volatileFilter) == volatileFilter.rules.end(), "IN narrowing changed a volatile filter");
    const auto nullableNotIn = optimize("key NOT IN (1, 2, NULL) AND key > 1", names);
    check(rule(nullableNotIn) == nullableNotIn.rules.end(), "IN narrowing changed NOT IN with NULL");
    auto custom = names;
    custom.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(
        std::vector<sc::PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    const auto shadowed = optimize("key IN (1, 2, 3) AND key > 1", custom);
    check(rule(shadowed) == shadowed.rules.end(), "IN narrowing used unproven operator semantics");
  }
  {
    auto small = table("bounded_input");
    small.columns.front().sqlType = std::make_shared<const sc::SqlType>(
        *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "smallint"));
    catalog.tables.push_back(std::move(small));
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::PruneEmpty};
    const auto checkPruning = [&](const std::string &predicate, bool prune,
                                  const sc::NameResolutionContext &context = {"fixture", "public", sc::Dialect::PostgreSQL}) {
      const auto parsed = sc::compile(context.dialect,
          "SELECT key AS first_key, payload FROM public.bounded_input WHERE " + predicate, {}, &catalog, context);
      check(parsed->ok(), parsed->diagnostics.empty() ? "invalid empty-filter fixture" : parsed->diagnostics.front().message);
      const auto result = opt::optimize(parsed->model, nullptr, options);
      check(result.ok(), result.diagnostics.empty() ? "empty-filter optimization failed" : result.diagnostics.front().message);
      const auto pruned = std::any_of(result.rules.begin(), result.rules.end(), [&](const auto &step) {
        return step.rule == "HepPruneEmpty" && result.logical.nodes.at(step.before).kind == opt::RelKind::Filter;
      });
      check(pruned == prune, "unexpected filter pruning: " + predicate);
      if (prune) {
        const auto emitted = opt::generatePlanSql(result.logical, result.heuristicRoot);
        check(emitted.ok() && emitted.sql.find("bounded_input") == std::string::npos &&
              emitted.sql.find("smallint") != std::string::npos &&
              sc::compile(context.dialect, emitted.sql, {}, &catalog, context)->ok(),
              emitted.diagnostics.empty() ? "empty filter lost its typed output" : emitted.diagnostics.front().message);
      }
    };
    checkPruning("key > 32767", true);
    checkPruning("key = ANY(ARRAY[10,11,NULL]) AND key NOT BETWEEN 10 AND 11", true);
    checkPruning("key BETWEEN 3 AND 5 AND (key < 2 OR key > 8)", true);
    checkPruning("key NOT IN (1,NULL)", true);
    checkPruning("key <> ALL(ARRAY[]::int[]) AND key IS NULL", false);
    checkPruning("key > 32767 AND random() >= 0", false);
    checkPruning("key > 32767 AND payload / 0 > 1", false);
    auto shadowed = names;
    shadowed.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(
        std::vector<sc::PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    checkPruning("key > 32767", false, shadowed);
    catalog.tables.back().rowSecurityDisabledKnown = false;
    checkPruning("key NOT IN (1,NULL)", false);
    catalog.tables.pop_back();
  }
  for (const auto *query : {
        "SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE -3<a.key;",
        "SELECT a.payload,b.payload FROM left_input a LEFT JOIN right_input b ON a.key=b.key WHERE a.key>=7;",
        "SELECT a.payload,b.payload FROM left_input a RIGHT JOIN right_input b ON a.key=b.key AND b.key<=9;"}) {
    const auto optimized = plan(query);
    check(occurrences(optimized) > 0 && occurrences(optimized) <= 2, "missing or repeated partition of equijoin predicates");
    const auto emitted = opt::generatePlanSql(optimized.logical, optimized.heuristicRoot);
    check(emitted.ok() && sc::compile(names.dialect, emitted.sql, {}, &catalog, names)->ok(),
          emitted.diagnostics.empty() ? "emitted transitive filter did not reparse" : emitted.diagnostics.front().message);
  }
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a LEFT JOIN right_input b ON a.key=b.key WHERE b.key>=7;")) == 0,
        "null-extended WHERE propagated to the preserved side of a left join");
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a FULL JOIN right_input b ON a.key=b.key WHERE a.key>=7;")) == 0,
        "filter propagated through both preserved sides of a full join");
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE abs(a.key)>=7;")) == 0,
        "effectful or potentially throwing key computation was transposed");
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE a.key>=7;", false)) == 0,
        "disabled filter pushdown still inferred a join predicate");
  for (const auto &[query, copies] : std::vector<std::pair<const char *, std::size_t>>{
      {"SELECT a.payload,b.payload,c.payload FROM left_input a "
       "JOIN right_input b ON a.key=b.key JOIN third_input c ON c.key=b.key WHERE 7<=a.key;", 3},
      {"SELECT a.payload,d.payload FROM left_input a JOIN right_input b ON a.key=b.key "
       "JOIN third_input c ON c.key=b.key JOIN fourth_input d ON d.key=c.key WHERE 7<=a.key;", 4},
      {"SELECT a.payload,b.payload,c.payload FROM left_input a "
       "JOIN right_input b ON b.key=a.key JOIN third_input c ON c.payload=b.payload WHERE 7<=a.key;", 2}
  }) {
    const auto optimized = plan(query);
    check(occurrences(optimized) > 0 && optimized.heuristicComplete, "transitive graph rule did not converge");
    const auto optimizedSql = opt::generatePlanSql(optimized.logical, optimized.heuristicRoot);
    check(optimizedSql.ok(), optimizedSql.diagnostics.empty() ?
          "no graph SQL" : optimizedSql.diagnostics.front().message);
    std::size_t pushed = 0;
    for (std::size_t pos = 0; (pos = optimizedSql.sql.find(" >= 7", pos)) != std::string::npos; ++pos)
      ++pushed;
    check(pushed == copies, "integer range crossed the wrong equivalence class or was repeated: " + optimizedSql.sql);
    check(sc::compile(names.dialect, optimizedSql.sql, {}, &catalog, names)->ok(), "graph SQL did not reparse");
  }
  check(occurrences(plan("SELECT a.payload,b.payload,c.payload FROM left_input a LEFT JOIN right_input b "
      "ON a.key=b.key JOIN third_input c ON b.key=c.key WHERE 7<=c.key;")) == 0,
        "graph propagated through an outer-join boundary");
  check(occurrences(plan("SELECT a.payload,b.payload,c.payload FROM left_input a JOIN right_input b "
      "ON a.key=b.key JOIN third_input c ON b.key=c.key WHERE abs(a.key)>=7;")) == 0,
        "graph propagated a potentially effectful predicate");
  catalog.tables.front().noDescendantsKnown = false;
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE a.key>=7;")) == 0,
        "unverified table inheritance was accepted");
}
void typedUnionProjection() {
  constexpr auto pg = sc::Dialect::PostgreSQL;
  const sc::NameResolutionContext names{"fixture", "public", pg};
  sc::MemoryCatalog catalog;
  for (int i = 1; i <= 10; ++i) {
    sc::TableDefinition table;
    table.database = names.database;
    table.schema = names.schema;
    table.name = "arm_" + std::to_string(i);
    table.noDescendantsKnown = table.rowSecurityDisabledKnown = true;
    for (const auto &[name, declaration] : std::vector<std::pair<const char *, const char *>>{
        {"label", "text"}, {"amount", i == 10 ? "numeric(12,4)" : "numeric(12,3)"}, {"enabled", "boolean"},
        {"recorded", "timestamp(2) with time zone"}, {"day", "date"},
        {"unused", "varchar(17)"}, {"different", i == 9 ? "bigint" : "integer"}}) {
      auto type = sc::catalogTypeFromText(pg, declaration);
      check(type.has_value(), "fixture PostgreSQL type is invalid");
      type->nullability = i == 1 ? sc::Nullability::NotNull : sc::Nullability::Nullable;
      table.columns.push_back({name, sc::valueCategory(*type), std::make_shared<const sc::SqlType>(*type)});
    }
    catalog.tables.push_back(std::move(table));
  }
  opt::PlannerOptions options;
  options.heuristic.rules = {opt::HepRule::ProjectSetOpTranspose};
  const auto optimize = [&](const std::string &sql) {
    const auto parsed = sc::compile(pg, sql, {}, &catalog, names);
    check(parsed->ok(), parsed->diagnostics.empty() ? "invalid projection input" : parsed->diagnostics.front().message);
    auto plan = opt::optimize(parsed->model, nullptr, options);
    check(plan.ok() && plan.heuristicComplete, plan.diagnostics.empty() ? "projection optimization incomplete" :
                                                                    plan.diagnostics.front().message);
    return plan;
  };
  const auto arm = [](int i) {
    return "SELECT label,amount,enabled,recorded,day,unused,different FROM arm_" + std::to_string(i);
  };
  const auto wrap = [](const std::string &body, const std::string &order = " ORDER BY 2 NULLS FIRST,1") {
    return "SELECT label AS caption,amount,enabled,recorded,day,label AS repeated FROM (" + body + ") u" + order;
  };
  const auto fired = [](const auto &plan) {
    return std::find_if(plan.rules.begin(), plan.rules.end(),
        [](const auto &rule) { return rule.rule == "HepProjectSetOpTranspose"; });
  };
  auto body = arm(1);
  for (int i = 2; i <= 8; ++i) {
    body += " UNION ALL " + arm(i);
    const auto plan = optimize(wrap(body));
    const auto event = fired(plan);
    check(event != plan.rules.end(), "matching scalar projection did not move into " + std::to_string(i) + " arms");
    const auto &rename = plan.logical.nodes.at(event->after);
    const auto &united = plan.logical.nodes.at(rename.inputs.front());
    check(united.kind == opt::RelKind::SetOperation && united.inputs.size() == static_cast<std::size_t>(i) &&
          united.outputs.size() == 6 && rename.outputs.front().name == "caption" &&
          rename.outputs.back().name == "repeated", "rewritten projection lost order, aliases or arm count");
    const auto emitted = opt::generatePlanSql(plan.logical, plan.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "projection SQL missing" : emitted.diagnostics.front().message);
    check(emitted.sql.find("\"unused\"") == std::string::npos &&
          emitted.sql.find("\"different\"") == std::string::npos &&
          sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(), "narrowed UNION ALL SQL did not reparse");
  }
  const auto nested = optimize(wrap("(" + arm(1) + " UNION ALL " + arm(2) + ") UNION ALL (" +
                                   arm(3) + " UNION ALL " + arm(4) + ")"));
  check(fired(nested) != nested.rules.end() && opt::generatePlanSql(nested.logical, nested.heuristicRoot).ok(),
        "nested direct UNION ALL was not narrowed");
  const auto widening = optimize("SELECT different AS a,label,different AS b FROM (" + arm(1) +
      " UNION ALL " + arm(9) + ") u ORDER BY 1,2,3");
  const auto widened = fired(widening);
  check(widened != widening.rules.end(), "lossless signed integer projection was not pushed");
  const auto &rename = widening.logical.nodes.at(widened->after);
  const auto &united = widening.logical.nodes.at(rename.inputs.front());
  const auto &cast = widening.logical.nodes.at(united.inputs.front());
  check(cast.kind == opt::RelKind::Coerce && cast.integerWidenings.size() == 2 &&
        cast.integerWidenings.front().ordinal == 0 && cast.integerWidenings.back().ordinal == 2,
        "projection did not remap repeated integer casts to the narrowed output positions");
  const auto generated = opt::generatePlanSql(widening.logical, widening.heuristicRoot);
  check(generated.ok() && sc::compile(pg, generated.sql, {}, &catalog, names)->ok(),
        "narrowed integer widening did not produce valid SQL");
  for (const auto &sql : {wrap(body + " UNION ALL " + arm(1)),  // Arm budget.
       wrap(arm(1) + " UNION ALL " + arm(10)),               // Incompatible scalar precision.
       wrap(arm(1) + " UNION " + arm(2)),
       wrap(arm(1) + " UNION ALL (" + arm(2) + " LIMIT 1)"),
       wrap(arm(1) + " UNION ALL " + arm(2), " ORDER BY unused"),
       wrap(arm(1) + " UNION ALL SELECT label,amount,enabled,recorded,day,unused,1/different FROM arm_2")}) {
    const auto plan = optimize(sql);
    check(fired(plan) == plan.rules.end(), "projection crossed a UNION ALL barrier: " + sql);
  }
}
void branchUnionExtrema() {
  constexpr auto pg = sc::Dialect::PostgreSQL;
  const auto integer = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "integer"));
  const auto bigint = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "bigint"));
  const auto numeric = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "numeric(24,7)"));
  const auto mismatched = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "numeric(24,6)"));
  const auto unbounded = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "numeric"));
  const sc::NameResolutionContext names{"fixture", "public", pg};
  sc::MemoryCatalog catalog;
  for (int i = 1; i <= 10; ++i) {
    sc::TableDefinition table;
    table.database = names.database;
    table.schema = names.schema;
    table.name = "branch_" + std::to_string(i);
    table.columns = {{"g", sc::ValueType::Integer, integer}, {"a", sc::ValueType::Integer, integer},
                     {"b", sc::ValueType::Integer, i == 10 ? bigint : integer},
                     {"unused", sc::ValueType::Integer, integer}, {"amount", sc::ValueType::Integer, bigint}};
    table.columns.push_back({"price", sc::ValueType::Decimal, i == 10 ? mismatched : numeric});
    table.columns.push_back({"free_amount", sc::ValueType::Decimal, unbounded});
    table.rowSecurityDisabledKnown = table.noDescendantsKnown = true;
    catalog.tables.push_back(std::move(table));
  }
  opt::PlannerOptions options;
  options.heuristic.rules = {opt::HepRule::AggregateUnionTranspose};
  const auto optimize = [&](const std::string &sql) {
    auto model = sc::compile(pg, sql, {}, &catalog, names);
    check(model->ok(), model->diagnostics.empty() ? "invalid union fixture" : model->diagnostics.front().message);
    auto plan = opt::optimize(model->model, nullptr, options);
    check(plan.ok() && plan.heuristicComplete, plan.diagnostics.empty() ? "union optimization incomplete" :
                                                                    plan.diagnostics.front().message);
    return plan;
  };
  const auto arm = [](int i) { return "SELECT g, a, b, unused FROM branch_" + std::to_string(i); };
  const auto fired = [](const auto &plan) {
    return std::count_if(plan.rules.begin(), plan.rules.end(), [](const auto &rule) {
      return rule.rule == "HepAggregateUnionTranspose";
    }) == 1;
  };
  auto compound = arm(1);
  for (int i = 2; i <= 9; ++i) {
    compound += " UNION ALL " + arm(i);
    const auto plan = optimize("SELECT g, MIN(a) AS lo, MAX(b) AS hi FROM (" + compound + ") u GROUP BY g");
    check(fired(plan) == (i <= 8), "unexpected UNION ALL branch limit or missing aggregate pushdown at " + std::to_string(i));
    if (i > 8) continue;
    const auto emitted = opt::generatePlanSql(plan.logical, plan.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "UNION aggregate SQL missing" : emitted.diagnostics.front().message);
    check(emitted.sql.find("\"unused\"") == std::string::npos, "unused field retained in union SQL: " + emitted.sql);
    check(sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(), "emitted partial aggregates do not reparse");
  }
  const auto ungrouped = optimize("SELECT MIN(a) AS lo FROM ((" + arm(1) + " UNION ALL " + arm(2) +
                                  ") UNION ALL (" + arm(3) + " UNION ALL " + arm(4) + ")) u");
  check(fired(ungrouped) && opt::generatePlanSql(ungrouped.logical, ungrouped.heuristicRoot).ok(),
        "ungrouped nested UNION could not preaggregate");
  for (const auto &select : {
      std::string("SELECT MIN(a) AS lo, MAX(a) AS hi, MIN(a) AS repeated FROM ("),
      std::string("SELECT g, MIN(g) AS lower_group, MAX(g) AS upper_group, MIN(a) AS lo, MAX(a) AS hi FROM (")}) {
    const auto body = arm(1) + " UNION ALL " + arm(2) + " UNION ALL " + arm(3);
    const auto grouped = select.find("SELECT g,") == 0;
    const auto rewritten = optimize(select + body + ") u" + (grouped ? " GROUP BY g" : ""));
    check(fired(rewritten), "extrema that share an input should have independent intermediate states");
    const auto emitted = opt::generatePlanSql(rewritten.logical, rewritten.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "separate integer extrema did not emit" : emitted.diagnostics.front().message);
    check(sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(), "independent extrema output did not reparse");
  }
  const auto unionBody = arm(1) + " UNION ALL " + arm(2) + " UNION ALL " + arm(3);
  for (const auto *grouping : {"", " GROUP BY g ORDER BY g NULLS FIRST"}) {
    const std::string groupKey = *grouping ? "g, " : "";
    const auto counts = optimize("SELECT " + groupKey + "COUNT(*) AS rows, COUNT(a) AS present, "
                                 "COUNT(a) AS repeated, MIN(a) AS low FROM (" + unionBody + ") u" + grouping);
    check(fired(counts), "COUNT and MIN did not share the bounded UNION ALL rewrite");
    const auto emitted = opt::generatePlanSql(counts.logical, counts.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "COUNT rollup could not emit SQL" : emitted.diagnostics.front().message);
    check(emitted.sql.find("pg_catalog.sum(") != std::string::npos && emitted.sql.find("AS BIGINT") != std::string::npos &&
          sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(),
          "recombined COUNT needs a checked bigint result and valid SQL");
  }
  for (const auto *argument : {"DISTINCT a", "a + 1"}) {
    check(!fired(optimize("SELECT COUNT(" + std::string(argument) + ") FROM (" + unionBody + ") u")),
          "aggregate preaggregation accepted an unverified COUNT argument");
  }
  const auto filtered = optimize("SELECT g, COUNT(*) FILTER (WHERE a > 0) AS valid, "
      "MIN(a) FILTER (WHERE b IS NULL) AS lowest, COUNT(*) FILTER (WHERE FALSE) AS absent "
      "FROM (" + unionBody + ") u GROUP BY g ORDER BY g NULLS FIRST");
  check(fired(filtered), "total predicates blocked branch aggregate preaggregation");
  const auto filteredSql = opt::generatePlanSql(filtered.logical, filtered.heuristicRoot);
  check(filteredSql.ok() && filteredSql.sql.find("FILTER (WHERE") != std::string::npos &&
        filteredSql.sql.find("\"unused\"") == std::string::npos &&
        sc::compile(pg, filteredSql.sql, {}, &catalog, names)->ok(),
        filteredSql.diagnostics.empty() ? "filtered aggregates lost filters or pruning" : filteredSql.diagnostics.front().message);
  for (const auto *filter : {"a + 1 > 0", "random() > 0.5", "a > 0 OR b > 0"}) {
    const auto plan = optimize("SELECT COUNT(*) FILTER (WHERE " + std::string(filter) +
                               ") AS n FROM (" + unionBody + ") u");
    check(!fired(plan), "aggregate preaggregation crossed an unproven filter");
  }
  const std::string bigRows = "SELECT g,amount,unused FROM branch_1 UNION ALL "
                              "SELECT g,amount,unused FROM branch_2 UNION ALL "
                              "SELECT g,amount,unused FROM branch_3";
  const auto sums = optimize("SELECT g, SUM(amount) AS total, SUM(amount) AS repeated, "
                             "COUNT(amount) AS present FROM (" + bigRows + ") u GROUP BY g ORDER BY g");
  check(fired(sums), "exact bigint SUM did not use per-branch numeric states");
  const auto sumSql = opt::generatePlanSql(sums.logical, sums.heuristicRoot);
  check(sumSql.ok(), sumSql.diagnostics.empty() ? "numeric SUM states did not emit" : sumSql.diagnostics.front().message);
  const auto parsed = sc::compile(pg, sumSql.sql, {}, &catalog, names);
  check(parsed->ok() && sumSql.sql.find("\"unused\"") == std::string::npos,
        "numeric SUM SQL lost type or projection pruning");
  const auto &sumQuery = parsed->model.front();
  const auto &sumType = parsed->model.types.get(sumQuery.expressions.at(sumQuery.projections.at(1).expression).sqlType);
  check(sumType.family == sc::TypeFamily::Decimal, "recombined SUM lost its numeric result");
  check(!fired(optimize("SELECT SUM(a) FROM (" + unionBody + ") u")),
        "fixed-width integer SUM was reassociated without an overflow proof");
  check(!fired(optimize("SELECT SUM(DISTINCT amount) FROM (" + bigRows + ") u")),
        "DISTINCT SUM was moved across UNION ALL duplicates");
  const auto averages = optimize("SELECT g, AVG(amount) AS average, AVG(amount) AS again, COUNT(amount) AS present, "
                                 "SUM(amount) AS total FROM (" + bigRows + ") u GROUP BY g");
  check(fired(averages), "AVG(bigint) did not share sum and count in UNION ALL branches");
  const auto emittedAverage = opt::generatePlanSql(averages.logical, averages.heuristicRoot);
  check(emittedAverage.ok(), emittedAverage.diagnostics.empty() ? "average rollup SQL missing" :
                                                                  emittedAverage.diagnostics.front().message);
  check(emittedAverage.sql.find("pg_catalog.numeric_div(") != std::string::npos &&
        sc::compile(pg, emittedAverage.sql, {}, &catalog, names)->ok(),
        "AVG rewrite must use PostgreSQL exact numeric division");
  check(!fired(optimize("SELECT AVG(a) FROM (" + unionBody + ") u")),
        "unproved fixed-width average was decomposed");
  const std::string typedRows = "SELECT g, price, unused FROM branch_1 UNION ALL "
                               "SELECT g, price, unused FROM branch_2 UNION ALL "
                               "SELECT g, price, unused FROM branch_3";
  const auto decimals = optimize("SELECT g, SUM(price) AS total, AVG(price) AS mean, COUNT(price) AS n "
                                 "FROM (" + typedRows + ") u GROUP BY g ORDER BY g");
  check(fired(decimals), "bounded decimal SUM/AVG did not preaggregate");
  const auto decimalSql = opt::generatePlanSql(decimals.logical, decimals.heuristicRoot);
  check(decimalSql.ok(), decimalSql.diagnostics.empty() ? "decimal rollup SQL missing" :
                                                           decimalSql.diagnostics.front().message);
  check(decimalSql.sql.find("pg_catalog.numeric_div(") != std::string::npos &&
        decimalSql.sql.find("\"unused\"") == std::string::npos &&
        sc::compile(pg, decimalSql.sql, {}, &catalog, names)->ok(), "bounded decimal rollup lost its native types");
  const auto conditions = optimize("SELECT g, SUM(price) FILTER (WHERE unused > 4) AS total, "
      "AVG(price) FILTER (WHERE unused > 4) AS mean, COUNT(price) FILTER (WHERE unused > 4) AS n, "
      "COUNT(price) FILTER (WHERE unused > 8) AS others "
      "FROM (" + typedRows + ") u GROUP BY g ORDER BY g");
  check(fired(conditions), "filtered numeric states could not be pushed into branches");
  const auto conditionsSql = opt::generatePlanSql(conditions.logical, conditions.heuristicRoot);
  check(conditionsSql.ok() && sc::compile(pg, conditionsSql.sql, {}, &catalog, names)->ok(),
        conditionsSql.diagnostics.empty() ? "filtered numeric SQL did not reparse" : conditionsSql.diagnostics.front().message);
  std::size_t filters = 0;
  for (std::size_t i = 0; (i = conditionsSql.sql.find("FILTER (WHERE", i)) != std::string::npos; ++i)
    ++filters;
  check(filters == 9, "same filters should share sum and count; different filters must use separate states");
  const auto different = "SELECT price FROM branch_1 UNION ALL SELECT price FROM branch_10";
  check(!fired(optimize("SELECT SUM(price) FROM (" + std::string(different) + ") u")),
        "incompatible numeric typmods crossed a UNION ALL aggregate boundary");
  const auto freeRows = "SELECT free_amount FROM branch_1 UNION ALL SELECT free_amount FROM branch_2";
  check(!fired(optimize("SELECT AVG(free_amount) FROM (" + std::string(freeRows) + ") u")),
        "unconstrained numeric input preaggregated without an overflow proof");
  check(!fired(optimize("SELECT MIN(free_amount) FROM (" + std::string(freeRows) + ") u")),
        "unconstrained numeric extrema may observe different scales in a tie");
  check(!fired(optimize("SELECT MAX(price) FROM (" + std::string(different) + ") u")),
        "extrema merged differently declared scales");
  const auto extrema = optimize("SELECT g, MIN(price) AS lo, MAX(price) FILTER (WHERE unused > 0) AS hi "
                                "FROM (" + typedRows + ") u GROUP BY g ORDER BY g");
  check(fired(extrema), "fixed numeric precision and scale did not qualify for branch extrema");
  const auto extremaSql = opt::generatePlanSql(extrema.logical, extrema.heuristicRoot);
  check(extremaSql.ok() && sc::compile(pg, extremaSql.sql, {}, &catalog, names)->ok(),
        extremaSql.diagnostics.empty() ? "numeric extrema output did not reparse" : extremaSql.diagnostics.front().message);
  for (auto &branch : catalog.tables) {
    branch.primaryKeyKnown = true;
    branch.primaryKey = {"g"};
  }
  const auto groupedExtrema = "SELECT g, MIN(a) FROM (" + unionBody + ") u GROUP BY g";
  check(!fired(optimize(groupedExtrema)), "local aggregation cannot reduce any proven unique branch");
  catalog.tables[1].primaryKeyKnown = false;
  catalog.tables[1].strictUniqueKeys = {{"g"}};
  check(fired(optimize(groupedExtrema)), "a nullable UNIQUE key cannot prove one row per NULL group");
  check(!fired(optimize("SELECT AVG(DISTINCT price) FROM (" + typedRows + ") u")),
        "bounded numeric DISTINCT was split across branch duplicates");
  check(!fired(optimize("SELECT MIN(a) AS lo FROM (" + arm(1) + " UNION ALL " + arm(2) +
                        ") u ORDER BY MAX(b)")),
        "UNION column pruning removed an unprojected sort aggregate");
  for (const auto &invalid : {
      arm(1) + " UNION ALL " + arm(10),
      "(" + arm(1) + " UNION " + arm(2) + ") UNION ALL " + arm(3),
      arm(1) + " UNION ALL (" + arm(2) + " LIMIT 2)",
      arm(1) + " UNION ALL SELECT g,a+1,b,unused FROM branch_2"}) {
    check(!fired(optimize("SELECT g, MIN(a) AS lo, MAX(b) AS hi FROM (" + invalid + ") u GROUP BY g")),
          "UNION preaggregation crossed a type, DISTINCT, effect or row limit boundary");
  }
}
static bool hasPlanRule(const opt::OptimizationResult &result, const std::string &name) {
  return std::any_of(result.rules.begin(), result.rules.end(), [&](const auto &entry) { return entry.rule == name; });
}

void operatorNamespaceRules() {
  constexpr auto pg = sc::Dialect::PostgreSQL;
  sc::MemoryCatalog catalog;
  sc::TableDefinition table;
  table.name = "observed_values";
  table.schema = "public";
  table.columns = {{"n", sc::ValueType::Integer}};
  table.columns.front().sqlType = std::make_shared<const sc::SqlType>(
      sc::resolveDeclaredType({{"integer"}}, pg).type);
  table.noDescendantsKnown = table.rowSecurityDisabledKnown = true;
  catalog.tables.push_back(table);
  sc::NameResolutionContext names{"", "public", pg};
  const auto plan = [&](const std::string &sql, const std::vector<sc::PgSearchPathEntry> &path,
                        opt::PlannerOptions options = {}) {
    names.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(path);
    const auto parsed = sc::compile(pg, sql, {}, &catalog, names);
    check(parsed->ok(), parsed->diagnostics.empty() ? "operator fixture did not bind" : parsed->diagnostics.front().message);
    auto result = opt::optimize(parsed->model, nullptr, options);
    check(result.ok(), "operator fixture did not get a plan");
    return result;
  };
  const std::vector<sc::PgSearchPathEntry> builtins{{"pg_catalog"}, {"app_operators"}};
  const std::vector<sc::PgSearchPathEntry> overloads{{"app_operators"}, {"pg_catalog"}};
  const auto decimal = "SELECT n FROM public.observed_values WHERE CAST(n AS NUMERIC(12,0)) = 5.0";
  check(hasPlanRule(plan(decimal, builtins), "ReduceDecimals"), "built-in decimal comparison was not available for reduction");
  check(!hasPlanRule(plan(decimal, overloads), "ReduceDecimals"), "decimal reduction changed an overloadable PostgreSQL comparison");
  for (const auto *predicate : {"1 = 1", "5.0 = 5.0", "2 BETWEEN 1 AND 3", "2 IN (1,2,3)",
                                "GREATEST(1,NULL,-3) = 1", "LEAST(-3,0) < GREATEST(NULL,2)",
                                "(NULL = 1) IS NOT TRUE", "(1 IN (2,NULL)) IS NOT TRUE"}) {
    const auto sql = std::string("SELECT n FROM public.observed_values WHERE ") + predicate;
    check(hasPlanRule(plan(sql, builtins), "FilterRemoveTrue"), "built-in constant predicate did not fold");
    const auto unresolved = plan(sql, overloads);
    check(!hasPlanRule(unresolved, "FilterRemoveTrue") && !hasPlanRule(unresolved, "FilterToEmpty"),
          "constant folding assumed the built-in PostgreSQL comparison");
  }
  check(hasPlanRule(plan("SELECT 1 WHERE NULL IS NULL", overloads), "FilterRemoveTrue"),
        "non-overloadable NULL syntax was disabled by PostgreSQL search_path");

  const std::string contradiction = "SELECT n AS kept FROM public.observed_values WHERE n IS NULL AND n IS NOT NULL";
  opt::PlannerOptions nullTestsOnly;
  nullTestsOnly.heuristic.rules = {opt::HepRule::FilterNullability};
  for (const auto &predicate : {"n IS DISTINCT FROM NULL AND n IS NULL",
                                "NULL IS NOT DISTINCT FROM n AND n IS NOT NULL",
                                "n IS NOT DISTINCT FROM NULL AND NULL IS DISTINCT FROM n"}) {
    const auto query = std::string("SELECT n FROM public.observed_values WHERE ") + predicate;
    const auto folded = plan(query, builtins, nullTestsOnly);
    check(hasPlanRule(folded, "HepFilterNullability") &&
          folded.logical.nodes.at(folded.heuristicRoot).kind == opt::RelKind::Project,
          "NULL-safe contradiction did not preserve projection");
    check(!hasPlanRule(plan(query, overloads, nullTestsOnly), "HepFilterNullability"),
          "overloadable comparison was treated as a NULL test");
  }
  check(!hasPlanRule(plan("SELECT n FROM public.observed_values WHERE n IS DISTINCT FROM 1 AND n IS NULL",
                   builtins, nullTestsOnly), "HepFilterNullability"), "nullable rows were incorrectly discarded");
  for (const auto *predicate : {"GREATEST(n,NULL,n) IS NULL AND n IS NOT NULL",
                                "LEAST(NULL,n) IS NOT NULL AND n IS NULL"}) {
    const auto sql = std::string("SELECT n FROM public.observed_values WHERE ") + predicate;
    check(hasPlanRule(plan(sql, builtins, nullTestsOnly), "HepFilterNullability"),
          "extremum of the same binding and NULL lost column nullability");
    check(!hasPlanRule(plan(sql, overloads, nullTestsOnly), "HepFilterNullability"),
          "extremum assumed built-in ordering");
  }
  for (const auto *predicate : {"LEAST(n, 0) IS NOT NULL AND n IS NULL",
                                "GREATEST(n, 1/0) IS NULL AND n IS NOT NULL",
                                "GREATEST(n,NULL) IS NULL AND n IS NOT NULL AND CAST('bad' AS INT) > 0"}) {
    const auto sql = std::string("SELECT n FROM public.observed_values WHERE ") + predicate;
    check(!hasPlanRule(plan(sql, builtins, nullTestsOnly), "HepFilterNullability"),
          "unsafe extremum nullability rewrite");
  }
  for (const auto *predicate : {"NULLIF(n, n) IS NULL", "NULLIF(n, n) IS NOT NULL",
                                "NULLIF(n, NULL) IS NOT NULL AND n IS NULL"}) {
    const auto statement = std::string("SELECT n FROM public.observed_values WHERE ") + predicate;
    check(hasPlanRule(plan(statement, builtins, nullTestsOnly), "HepFilterNullability"),
          "bound NULLIF filter was not simplified");
    check(!hasPlanRule(plan(statement, overloads, nullTestsOnly), "HepFilterNullability"),
          "NULLIF filter ignored equality search path");
  }
  for (const auto *statement : {
      "SELECT n FROM public.observed_values WHERE NULLIF(n, 0) IS NOT NULL",
      "SELECT n FROM public.observed_values WHERE NULLIF(n, n) IS NOT NULL AND CAST('bad' AS INTEGER) > 0",
      "SELECT a.n FROM public.observed_values a, public.observed_values b WHERE NULLIF(a.n, b.n) IS NULL"})
    check(!hasPlanRule(plan(statement, builtins, nullTestsOnly), "HepFilterNullability"),
          "unsafe NULLIF filter simplification");
  const auto pruned = plan(contradiction, overloads, nullTestsOnly);
  const auto &output = pruned.logical.nodes.at(pruned.heuristicRoot);
  check(hasPlanRule(pruned, "HepFilterNullability") && output.outputs.front().name == "kept",
        "mutually exclusive scalar NULL tests did not preserve output identity");
  const auto risky = plan(contradiction + " AND CAST('bad' AS INTEGER) = 10", overloads, nullTestsOnly);
  check(!hasPlanRule(risky, "HepFilterNullability"), "contradiction skipped a potentially failing conjunct");
  catalog.tables.front().rowSecurityDisabledKnown = false;
  check(!hasPlanRule(plan("SELECT n FROM public.observed_values WHERE LEAST(n,NULL) IS NULL AND n IS NOT NULL",
                           builtins, nullTestsOnly), "HepFilterNullability"),
        "extremum pruned a scan with unknown row policies");
  check(!hasPlanRule(plan("SELECT n FROM public.observed_values WHERE NULLIF(n, n) IS NOT NULL",
                           builtins, nullTestsOnly), "HepFilterNullability"),
        "NULLIF pruned a scan with unknown row policies");
  check(!hasPlanRule(plan(contradiction, overloads, nullTestsOnly), "HepFilterNullability"),
        "contradiction pruning skipped an unverified PostgreSQL row policy");

  catalog.tables.front().postgresForeignServer = "warehouse";
  const auto remote = sc::compile(pg, "SELECT n FROM public.observed_values WHERE n = 4;", {}, &catalog, names);
  check(remote->ok(), "foreign table must remain a valid SQL row source");
  const auto rejected = opt::optimize(remote->model);
  check(!rejected.ok() && rejected.diagnostics.front().message.find("foreign table scans") != std::string::npos,
        "local optimizer assumed a known table shape established remote storage semantics");

  const auto inherited = sc::compile(pg, "CREATE TABLE public.primary_rows (n INTEGER); "
      "CREATE FOREIGN TABLE public.remote_rows () INHERITS (public.primary_rows) SERVER warehouse; "
      "SELECT n FROM public.primary_rows;", {}, nullptr, names);
  check(inherited->ok(), "foreign inheritance fixture did not compile");
  const auto &parent = inherited->model.queries.back().tables.front();
  check(parent.definition && !parent.definition->noDescendantsKnown,
        "foreign child left its parent eligible for local-table-only rewrites");
}

static void phase5RexAndMultiDialectTests() {
  // 1. RexArena lowering, constant folding, algebraic simplification, and dialect rendering
  {
    sc::MemoryCatalog catalog;
    catalog.tables.push_back(
        {"", "app", "users", {{"id", sc::ValueType::Integer}, {"name", sc::ValueType::String}}});
    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, name FROM app.users "
        "WHERE (1 + 2 = 3) AND (NULL IS NULL) AND (NOT (NOT (id > 5))) AND id > 5;",
        {}, &catalog);
    check(compiled->ok(), "phase5 rex fixture failed compilation");
    auto logical = opt::buildLogicalPlan(compiled->model);
    check(logical.root != 0 && !logical.rex.empty(),
          "buildLogicalPlan did not populate RexArena");
    bool checkedSimplifiedFilter = false;
    for (const auto &node : logical.nodes) {
      if (node.kind != opt::RelKind::Filter || node.rexPredicates.empty())
        continue;
      checkedSimplifiedFilter = true;
      check(node.rexPredicates.size() == 1, "single WHERE predicate expected");
      const std::string pgSql = logical.rex.renderSql(
          node.rexPredicates.front(),
          opt::optimizerDialectPolicy({sc::Dialect::PostgreSQL, sc::SqlExtension::None}),
          [](std::size_t ord) { return "\"r1\".\"c" + std::to_string(ord + 1) + "\""; },
          [](opt::ExpressionRef) { return std::string("FALSE"); });
      // (1+2=3) and (NULL IS NULL) fold to TRUE and disappear; duplicate (id > 5) deduplicates!
      check(pgSql.find("1 + 2") == std::string::npos &&
                pgSql.find("IS NULL") == std::string::npos &&
                pgSql.find("NOT") == std::string::npos,
            "RexArena::simplify failed constant/boolean folding: " + pgSql);
      check(pgSql.find("\"r1\".\"c1\"") != std::string::npos &&
                pgSql.find("AND") == std::string::npos,
            "RexArena::simplify failed duplicate conjunct pruning: " + pgSql);
    }
    check(checkedSimplifiedFilter, "no Filter node with rexPredicates found");

    // Manual RexNode construction + CASE/COALESCE/FALSE short-circuiting without touching ModelProgram
    auto &rex = logical.rex;
    const auto cNull = rex.add({opt::RexKind::Null});
    const auto cTrue = [&] { opt::RexNode n; n.kind = opt::RexKind::Boolean; n.boolValue = true; return rex.add(n); }();
    const auto cFalse = [&] { opt::RexNode n; n.kind = opt::RexKind::Boolean; n.boolValue = false; return rex.add(n); }();
    const auto c10 = [&] { opt::RexNode n; n.kind = opt::RexKind::Int64; n.intValue = 10; n.text = "10"; return rex.add(n); }();
    const auto c20 = [&] { opt::RexNode n; n.kind = opt::RexKind::Int64; n.intValue = 20; n.text = "20"; return rex.add(n); }();
    const auto caseNode = [&] {
      opt::RexNode n;
      n.kind = opt::RexKind::Case;
      n.args = {cFalse, c20, cTrue, c10, c20};
      return rex.add(n);
    }();
    const auto simplifiedCase = rex.simplify(caseNode);
    check(rex.get(simplifiedCase).kind == opt::RexKind::Int64 &&
              rex.get(simplifiedCase).intValue == 10,
          "RexArena CASE WHEN TRUE simplification failed");

    const auto coalNode = [&] {
      opt::RexNode n;
      n.kind = opt::RexKind::Call;
      n.text = "COALESCE";
      n.args = {cNull, c10, c20};
      return rex.add(n);
    }();
    const auto simplifiedCoal = rex.simplify(coalNode);
    check(rex.get(simplifiedCoal).kind == opt::RexKind::Int64 &&
              rex.get(simplifiedCoal).intValue == 10,
          "RexArena COALESCE NULL pruning failed");

    const auto falseOrNull = [&] {
      opt::RexNode n;
      n.kind = opt::RexKind::IsNull;
      n.args = {cNull};
      return rex.add(n);
    }();
    check(rex.get(rex.simplify(falseOrNull)).kind == opt::RexKind::Boolean &&
              rex.get(rex.simplify(falseOrNull)).boolValue,
          "RexArena NULL IS NULL folding failed");
  }

  // 2. Multi-dialect OptimizerDialectPolicy + generatePlanSql across PG, MySQL, SQLite, Oracle, SQL Server
  {
    sc::MemoryCatalog catalog;
    catalog.tables.push_back(
        {"", "app", "users", {{"id", sc::ValueType::Integer}, {"amount", sc::ValueType::Integer}}});
    sc::MemoryCatalog mysqlCatalog;
    mysqlCatalog.tables.push_back(
        {"app", "", "users", {{"id", sc::ValueType::Integer}, {"amount", sc::ValueType::Integer}}});
    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, amount FROM app.users WHERE amount > 10 ORDER BY id DESC LIMIT 5 OFFSET 2;",
        {}, &catalog);
    check(compiled->ok(), "phase5 multi-dialect fixture failed compilation");
    const auto result = opt::optimize(compiled->model);
    check(result.ok(), "phase5 optimization failed");

    struct TargetCheck {
      sc::Dialect dialect;
      std::string expectedToken;
      std::string forbiddenToken;
    };
    const std::vector<TargetCheck> targets = {
        {sc::Dialect::PostgreSQL, "LIMIT 5 OFFSET 2", ""},
        {sc::Dialect::MySQL, "`app`.`users`", "\""},
        {sc::Dialect::SQLite, "LIMIT 5 OFFSET 2", "`"},
        {sc::Dialect::Oracle, "FETCH NEXT 5 ROWS ONLY", ") AS "},
        {sc::Dialect::SQLServer, "FETCH NEXT 5 ROWS ONLY", "LIMIT "},
    };
    for (const auto &tc : targets) {
      const auto generated = opt::generatePlanSql(result, {tc.dialect, sc::SqlExtension::None});
      check(generated.ok(),
            std::string("multi-dialect plan SQL failed for ") + sc::dialectName(tc.dialect) +
                ": " + (generated.diagnostics.empty() ? "" : generated.diagnostics.front().message));
      check(generated.sql.find(tc.expectedToken) != std::string::npos,
            std::string("missing token '") + tc.expectedToken + "' in: " + generated.sql);
      if (!tc.forbiddenToken.empty()) {
        check(generated.sql.find(tc.forbiddenToken) == std::string::npos,
              std::string("unexpected token '") + tc.forbiddenToken + "' in: " + generated.sql);
      }
      const auto &reparseCat = (tc.dialect == sc::Dialect::MySQL) ? mysqlCatalog : catalog;
      const auto reparsed = sc::compile(tc.dialect, generated.sql, {}, &reparseCat);
      check(reparsed->ok(),
            std::string("generated plan SQL did not recompile cleanly under ") +
                sc::dialectName(tc.dialect) + ": " +
                (reparsed->diagnostics.empty() ? generated.sql : reparsed->diagnostics.front().message + " | " + generated.sql));
    }

    // Native MySQL / SQL Server / Oracle / SQLite source queries also generate Plan SQL
    const std::vector<std::pair<sc::Dialect, std::string>> nativeQueries = {
        {sc::Dialect::MySQL, "SELECT id, amount FROM app.users WHERE amount > 0 ORDER BY id ASC LIMIT 3 OFFSET 1;"},
        {sc::Dialect::SQLite, "SELECT id, amount FROM app.users WHERE amount > 0 ORDER BY id ASC LIMIT 3;"},
        {sc::Dialect::Oracle, "SELECT \"id\", \"amount\" FROM \"app\".\"users\" WHERE \"amount\" > 0 ORDER BY \"id\" ASC FETCH FIRST 3 ROWS ONLY;"},
        {sc::Dialect::SQLServer, "SELECT TOP 3 id, amount FROM app.users WHERE amount > 0;"},
    };
    for (const auto &[dialect, sql] : nativeQueries) {
      const auto &cat = (dialect == sc::Dialect::MySQL) ? mysqlCatalog : catalog;
      const auto natComp = sc::compile(dialect, sql, {}, &cat);
      check(natComp->ok(),
            std::string("native query failed compile for ") + sc::dialectName(dialect) +
                (natComp->diagnostics.empty() ? "" : ": " + natComp->diagnostics.front().message));
      const auto natOpt = opt::optimize(natComp->model);
      check(natOpt.ok(), std::string("native query failed optimize for ") + sc::dialectName(dialect));
      const auto natPlanSql = opt::generatePlanSql(natOpt);
      check(natPlanSql.ok(),
            std::string("native plan SQL failed for ") + sc::dialectName(dialect) + ": " +
                (natPlanSql.diagnostics.empty() ? "" : natPlanSql.diagnostics.front().message));
      const auto natRecompile = sc::compile(dialect, natPlanSql.sql, {}, &cat);
      check(natRecompile->ok(),
            std::string("native plan SQL failed recompile under ") + sc::dialectName(dialect) + ": " +
                (natRecompile->diagnostics.empty() ? natPlanSql.sql : natRecompile->diagnostics.front().message + " | " + natPlanSql.sql));
    }
  }

  // 3. RelMetadataQuery columnOrigins & Structured Memo convergence
  {
    sc::MemoryCatalog catalog;
    catalog.tables.push_back(
        {"", "app", "users", {{"id", sc::ValueType::Integer}, {"email", sc::ValueType::String}}});
    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "WITH u AS (SELECT id, email FROM app.users) SELECT id, email FROM u;",
        {}, &catalog);
    check(compiled->ok(), "phase5 lineage fixture failed compile");
    const auto logical = opt::buildLogicalPlan(compiled->model);
    check(logical.root != 0, "phase5 logical root invalid");
    opt::RelMetadataQuery metadata(logical);
    const auto *col0 = metadata.columnOrigins(logical.root, 0);
    check(col0 && col0->complete && col0->origins.size() == 1 &&
              col0->origins[0].table == "users" && col0->origins[0].column == "id",
          "RelMetadataQuery::columnOrigins failed across CTE");
  }
}

void phase6aRexSimplificationTests() {
  using sc::TypeFamily;
  const opt::OptimizerDialectPolicy pgPolicy =
      opt::optimizerDialectPolicy({sc::Dialect::PostgreSQL, sc::SqlExtension::None});
  auto render = [&](const opt::RexArena &rex, opt::RexId id) {
    return rex.renderSql(
        id, pgPolicy,
        [](std::size_t ord) { return "c" + std::to_string(ord); },
        [](opt::ExpressionRef) { return std::string("fallback"); });
  };

  // 1. Sargable integer transposition & overflow guard
  {
    opt::RexArena rex;
    opt::RexSimplifyContext ctx;
    ctx.inputTypes = {TypeFamily::Integer};
    ctx.unknownAsFalse = true;

    auto mkRef = [&](std::size_t ord, const char *name) {
      opt::RexNode n;
      n.kind = opt::RexKind::InputRef;
      n.inputOrdinal = ord;
      n.column = opt::ColumnRef{1, 0, name};
      return rex.add(std::move(n));
    };
    auto mkInt = [&](std::int64_t v) {
      opt::RexNode n;
      n.kind = opt::RexKind::Int64;
      n.intValue = v;
      n.text = std::to_string(v);
      return rex.add(std::move(n));
    };
    auto mkBin = [&](const char *op, opt::RexId l, opt::RexId r) {
      opt::RexNode n;
      n.kind = opt::RexKind::Binary;
      n.text = op;
      n.args = {l, r};
      return rex.add(std::move(n));
    };

    const auto c0 = mkRef(0, "id");
    // id + 10 > 50 -> id > 40
    const auto p1 = rex.simplify(mkBin(">", mkBin("+", c0, mkInt(10)), mkInt(50)), ctx);
    check(render(rex, p1) == "(c0 > 40)", "expected id + 10 > 50 -> (c0 > 40), got: " + render(rex, p1));

    // 100 - id >= 20 -> id <= 80
    const auto p2 = rex.simplify(mkBin(">=", mkBin("-", mkInt(100), c0), mkInt(20)), ctx);
    check(render(rex, p2) == "(c0 <= 80)", "expected 100 - id >= 20 -> (c0 <= 80), got: " + render(rex, p2));

    // -id < 5 -> id > -5
    opt::RexNode negId;
    negId.kind = opt::RexKind::Unary;
    negId.text = "-";
    negId.args = {c0};
    const auto p3 = rex.simplify(mkBin("<", rex.add(std::move(negId)), mkInt(5)), ctx);
    check(render(rex, p3) == "(c0 > -5)", "expected -id < 5 -> (c0 > -5), got: " + render(rex, p3));

    // Overflow guard: id - 10 > INT64_MAX must NOT wrap
    const std::int64_t intMax = static_cast<std::int64_t>(0x7fffffffffffffffLL);
    const auto overflow = rex.simplify(mkBin(">", mkBin("-", c0, mkInt(10)), mkInt(intMax)), ctx);
    check(render(rex, overflow) == "((c0 - 10) > 9223372036854775807)",
          "expected overflow-safe skip, got: " + render(rex, overflow));
  }

  // 2. Calendar YEAR(col) = Y & DATE(col) = 'YYYY-MM-DD' half-open ranges
  {
    opt::RexArena rex;
    opt::RexSimplifyContext ctx;
    ctx.inputTypes = {TypeFamily::Timestamp};
    ctx.unknownAsFalse = true;

    opt::RexNode col;
    col.kind = opt::RexKind::InputRef;
    col.inputOrdinal = 0;
    const auto colId = rex.add(std::move(col));

    auto mkCall = [&](const char *fn, opt::RexId arg) {
      opt::RexNode c;
      c.kind = opt::RexKind::Call;
      c.text = fn;
      c.args = {arg};
      return rex.add(std::move(c));
    };
    auto mkInt = [&](std::int64_t v) {
      opt::RexNode n;
      n.kind = opt::RexKind::Int64;
      n.intValue = v;
      n.text = std::to_string(v);
      return rex.add(std::move(n));
    };
    auto mkStr = [&](const char *s) {
      opt::RexNode n;
      n.kind = opt::RexKind::String;
      n.text = s;
      return rex.add(std::move(n));
    };
    auto mkEq = [&](opt::RexId l, opt::RexId r) {
      opt::RexNode n;
      n.kind = opt::RexKind::Binary;
      n.text = "=";
      n.args = {l, r};
      return rex.add(std::move(n));
    };

    const auto yr = rex.simplify(mkEq(mkCall("YEAR", colId), mkInt(2024)), ctx);
    check(render(rex, yr) == "((c0 >= '2024-01-01') AND (c0 < '2025-01-01'))",
          "YEAR(col)=2024 rewrite failed: " + render(rex, yr));

    const auto dtLeap = rex.simplify(mkEq(mkCall("DATE", colId), mkStr("2024-02-29")), ctx);
    check(render(rex, dtLeap) == "((c0 >= '2024-02-29') AND (c0 < '2024-03-01'))",
          "DATE(col) leap-year rewrite failed: " + render(rex, dtLeap));

    const auto dtBad = rex.simplify(mkEq(mkCall("DATE", colId), mkStr("2023-02-29")), ctx);
    check(render(rex, dtBad).find("DATE(") != std::string::npos,
          "invalid non-leap calendar date must not rewrite: " + render(rex, dtBad));
  }

  // 3. De Morgan & comparison negation + IS NULL negation
  {
    opt::RexArena rex;
    opt::RexSimplifyContext ctx;
    ctx.unknownAsFalse = true;
    auto mkRef = [&](std::size_t ord) {
      opt::RexNode n;
      n.kind = opt::RexKind::InputRef;
      n.inputOrdinal = ord;
      return rex.add(std::move(n));
    };
    auto mkInt = [&](std::int64_t v) {
      opt::RexNode n;
      n.kind = opt::RexKind::Int64;
      n.intValue = v;
      n.text = std::to_string(v);
      return rex.add(std::move(n));
    };
    auto mkBin = [&](const char *op, opt::RexId l, opt::RexId r) {
      opt::RexNode n;
      n.kind = opt::RexKind::Binary;
      n.text = op;
      n.args = {l, r};
      return rex.add(std::move(n));
    };
    auto mkNot = [&](opt::RexId a) {
      opt::RexNode n;
      n.kind = opt::RexKind::Not;
      n.text = "NOT";
      n.args = {a};
      return rex.add(std::move(n));
    };
    const auto a = mkRef(0);
    const auto b = mkRef(1);
    opt::RexNode orNode;
    orNode.kind = opt::RexKind::Or;
    orNode.args = {mkBin("=", a, mkInt(1)), mkBin("<=", b, mkInt(2))};
    const auto dm = rex.simplify(mkNot(rex.add(std::move(orNode))), ctx);
    check(render(rex, dm) == "((c0 <> 1) AND (c1 > 2))",
          "De Morgan pushdown failed: " + render(rex, dm));

    opt::RexNode isNullNode;
    isNullNode.kind = opt::RexKind::IsNull;
    isNullNode.args = {a};
    const auto notIsNull = rex.simplify(mkNot(rex.add(std::move(isNullNode))), ctx);
    check(render(rex, notIsNull) == "(c0 IS NOT NULL)",
          "NOT (IS NULL) pushdown failed: " + render(rex, notIsNull));
  }

  // 4. CNF factor extraction, absorption, and OR -> InList
  {
    opt::RexArena rex;
    opt::RexSimplifyContext ctx;
    auto mkRef = [&](std::size_t ord) {
      opt::RexNode n;
      n.kind = opt::RexKind::InputRef;
      n.inputOrdinal = ord;
      return rex.add(std::move(n));
    };
    auto mkInt = [&](std::int64_t v) {
      opt::RexNode n;
      n.kind = opt::RexKind::Int64;
      n.intValue = v;
      n.text = std::to_string(v);
      return rex.add(std::move(n));
    };
    auto mkStr = [&](const char *s) {
      opt::RexNode n;
      n.kind = opt::RexKind::String;
      n.text = s;
      return rex.add(std::move(n));
    };
    auto mkBin = [&](const char *op, opt::RexId l, opt::RexId r) {
      opt::RexNode n;
      n.kind = opt::RexKind::Binary;
      n.text = op;
      n.args = {l, r};
      return rex.add(std::move(n));
    };
    auto mkAnd = [&](std::vector<opt::RexId> args) {
      opt::RexNode n;
      n.kind = opt::RexKind::And;
      n.args = std::move(args);
      return rex.add(std::move(n));
    };
    auto mkOr = [&](std::vector<opt::RexId> args) {
      opt::RexNode n;
      n.kind = opt::RexKind::Or;
      n.args = std::move(args);
      return rex.add(std::move(n));
    };

    const auto c0 = mkRef(0), c1 = mkRef(1), c2 = mkRef(2);
    const auto aEq1 = mkBin("=", c0, mkInt(1));
    const auto bGt5 = mkBin(">", c1, mkInt(5));
    const auto cLt10 = mkBin("<", c2, mkInt(10));
    const auto factored = rex.simplify(mkOr({mkAnd({aEq1, bGt5}), mkAnd({aEq1, cLt10})}), ctx);
    check(render(rex, factored) == "((c0 = 1) AND ((c1 > 5) OR (c2 < 10)))",
          "CNF factor extraction failed: " + render(rex, factored));

    const auto absorbed = rex.simplify(mkOr({aEq1, mkAnd({aEq1, bGt5})}), ctx);
    check(render(rex, absorbed) == "(c0 = 1)",
          "absorption failed: " + render(rex, absorbed));

    const auto inChain = rex.simplify(
        mkOr({mkBin("=", c2, mkStr("a")), mkBin("=", c2, mkStr("b")), mkBin("=", c2, mkStr("c"))}),
        ctx);
    check(render(rex, inChain) == "(c2 IN ('a', 'b', 'c'))",
          "OR equality -> InList failed: " + render(rex, inChain));
  }

  // 5. Constant propagation, RangeSet reduction, and nonNullInputs folding
  {
    opt::RexArena rex;
    opt::RexSimplifyContext ctx;
    ctx.inputTypes = {TypeFamily::Integer, TypeFamily::Integer, TypeFamily::String};
    ctx.nonNullInputs = {true, false, true};
    ctx.unknownAsFalse = true;

    auto mkRef = [&](std::size_t ord) {
      opt::RexNode n;
      n.kind = opt::RexKind::InputRef;
      n.inputOrdinal = ord;
      return rex.add(std::move(n));
    };
    auto mkInt = [&](std::int64_t v) {
      opt::RexNode n;
      n.kind = opt::RexKind::Int64;
      n.intValue = v;
      n.text = std::to_string(v);
      return rex.add(std::move(n));
    };
    auto mkBin = [&](const char *op, opt::RexId l, opt::RexId r) {
      opt::RexNode n;
      n.kind = opt::RexKind::Binary;
      n.text = op;
      n.args = {l, r};
      return rex.add(std::move(n));
    };
    auto mkAnd = [&](std::vector<opt::RexId> args) {
      opt::RexNode n;
      n.kind = opt::RexKind::And;
      n.args = std::move(args);
      return rex.add(std::move(n));
    };

    const auto c0 = mkRef(0), c1 = mkRef(1);
    const auto prop = rex.simplify(
        mkAnd({mkBin("=", c0, mkInt(5)), mkBin("=", mkBin("+", c0, c1), mkInt(12))}), ctx);
    check(render(rex, prop) == "((c0 = 5) AND (c1 = 7))",
          "constant propagation + transposition failed: " + render(rex, prop));

    const auto rng = rex.simplify(
        mkAnd({mkBin(">", c0, mkInt(10)), mkBin(">=", c0, mkInt(5)),
               mkBin("<=", c0, mkInt(20)), mkBin("<>", c0, mkInt(3))}),
        ctx);
    check(render(rex, rng) == "((c0 >= 11) AND (c0 <= 20))",
          "RangeSet integer bound tightening failed: " + render(rex, rng));

    opt::RexNode inNode;
    inNode.kind = opt::RexKind::InList;
    inNode.args = {c0, mkInt(1), mkInt(5), mkInt(10)};
    const auto inPruned = rex.simplify(
        mkAnd({rex.add(std::move(inNode)), mkBin(">", c0, mkInt(4)), mkBin("<>", c0, mkInt(5))}),
        ctx);
    check(render(rex, inPruned) == "(c0 = 10)",
          "RangeSet InList pruning failed: " + render(rex, inPruned));

    const auto contra = rex.simplify(mkAnd({mkBin(">", c0, mkInt(10)), mkBin("<", c0, mkInt(5))}), ctx);
    check(rex.get(contra).kind == opt::RexKind::Boolean && !rex.get(contra).boolValue,
          "RangeSet contradiction did not fold to FALSE");

    opt::RexNode isNull0;
    isNull0.kind = opt::RexKind::IsNull;
    isNull0.args = {c0};
    check(rex.get(rex.simplify(rex.add(std::move(isNull0)), ctx)).boolValue == false,
          "nonNullInputs IS NULL fold failed");

    opt::RexNode coal;
    coal.kind = opt::RexKind::Call;
    coal.text = "COALESCE";
    coal.args = {c0, mkInt(0)};
    check(render(rex, rex.simplify(rex.add(std::move(coal)), ctx)) == "c0",
          "nonNullInputs COALESCE fold failed");
  }

  // 6. End-to-end optimize() + generatePlanSql(): Filter-Project computed expression inlining
  {
    sc::MemoryCatalog catalog;
    catalog.tables.push_back(
        {"", "app", "items", {{"id", sc::ValueType::Integer}, {"qty", sc::ValueType::Integer}}});
    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT x FROM (SELECT id + 10 AS x FROM app.items) sub WHERE x > 50;",
        {}, &catalog);
    check(compiled->ok(), "Filter-Project inlining fixture failed compile");
    const auto result = opt::optimize(compiled->model);
    check(result.ok(), "Filter-Project inlining optimize failed");
    const auto generated = opt::generatePlanSql(result);
    check(generated.ok(),
          std::string("Filter-Project inlining SQL failed: ") +
              (generated.diagnostics.empty() ? "" : generated.diagnostics.front().message));
    check(generated.sql.find("40") != std::string::npos,
          "expected pushed simplified bound 40 in Plan SQL, got: " + generated.sql);
  }
}

void phase6bPhysicalAndAdviceTests() {
  auto reachableNodes = [](const opt::PhysicalPlan &plan) {
    std::vector<const opt::PhysicalNode *> out;
    std::vector<opt::PlanId> work;
    std::set<opt::PlanId> seen;
    if (plan.root)
      work.push_back(plan.root);
    while (!work.empty()) {
      const auto pid = work.back();
      work.pop_back();
      if (!pid || pid >= plan.nodes.size() || !seen.insert(pid).second)
        continue;
      const auto &pn = plan.nodes[pid];
      out.push_back(&pn);
      for (const auto child : pn.inputs)
        work.push_back(child);
    }
    return out;
  };
  sc::MemoryCatalog catalog;
  catalog.tables.push_back(
      {"", "app", "orders",
       {{"id", sc::ValueType::Integer},
        {"tenant_id", sc::ValueType::Integer},
        {"created_at", sc::ValueType::Integer},
        {"status", sc::ValueType::String},
        {"payload", sc::ValueType::String}}});

  // 1. Backward IndexScan eliminates Sort on ORDER BY id DESC
  {
    opt::MemoryStatistics stats;
    opt::TableStatistics orders;
    orders.schema = "app";
    orders.name = "orders";
    orders.rows = 50000;
    orders.columns = {{"id", 50000, 0.0, 8}, {"payload", 5000, 0.0, 128}};
    opt::IndexStatistics pkIdx;
    pkIdx.name = "idx_orders_id";
    pkIdx.columns = {"id"};
    pkIdx.unique = true;
    pkIdx.ordered = true;
    orders.indexes.push_back(pkIdx);
    stats.tables.push_back(orders);

    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, payload FROM app.orders ORDER BY id DESC;",
        {}, &catalog);
    check(compiled->ok(), "phase6b backward scan fixture failed compile");
    const auto result = opt::optimize(compiled->model, &stats);
    check(result.ok(), "phase6b backward scan optimize failed");
    bool hasBackwardIndex = false;
    bool hasEliminatedSort = false;
    for (const auto *pn : reachableNodes(result.best)) {
      if (pn->kind == opt::PhysicalKind::IndexScan && pn->backwardIndexScan &&
          !pn->orderKeys.empty() && pn->orderKeys.front().descending)
        hasBackwardIndex = true;
      if (pn->kind == opt::PhysicalKind::Sort) {
        if (pn->self.cpu == 0.0)
          hasEliminatedSort = true;
        else
          check(false, "expected Sort cost to be 0 via backward IndexScan");
      }
    }
    check(hasBackwardIndex, "expected backward IndexScan for ORDER BY id DESC");
    check(hasEliminatedSort, "expected zero-cost Sort node satisfied by backward IndexScan");
    const std::string dump = opt::dumpOptimization(result);
    check(dump.find("\"backwardIndexScan\":true") != std::string::npos,
          "dumpOptimization missing backwardIndexScan");
  }

  // 2. Multi-column composite index seek (tenant_id, created_at)
  {
    opt::MemoryStatistics stats;
    opt::TableStatistics orders;
    orders.schema = "app";
    orders.name = "orders";
    orders.rows = 100000;
    orders.columns = {{"id", 100000, 0.0, 8}, {"tenant_id", 200, 0.0, 8},
                      {"created_at", 10000, 0.0, 8}, {"payload", 5000, 0.0, 128}};
    opt::IndexStatistics compIdx;
    compIdx.name = "idx_orders_tenant_created";
    compIdx.columns = {"tenant_id", "created_at"};
    compIdx.ordered = true;
    orders.indexes.push_back(compIdx);
    stats.tables.push_back(orders);

    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, payload FROM app.orders WHERE tenant_id = 7 AND created_at > 100;",
        {}, &catalog);
    check(compiled->ok(), "phase6b multi-col seek fixture failed compile");
    const auto result = opt::optimize(compiled->model, &stats);
    check(result.ok(), "phase6b multi-col seek optimize failed");
    bool matchedBoth = false;
    for (const auto *pn : reachableNodes(result.best)) {
      if (pn->kind == opt::PhysicalKind::IndexScan &&
          pn->index == "idx_orders_tenant_created" &&
          pn->indexSeekColumns == std::vector<std::string>{"tenant_id", "created_at"})
        matchedBoth = true;
    }
    check(matchedBoth, "expected multi-column indexSeekColumns = {tenant_id, created_at}");
  }

  // 3. Covering IndexOnlyScan with includeColumns beats heap fetch I/O
  {
    opt::MemoryStatistics heapStats, coverStats;
    opt::TableStatistics baseTable;
    baseTable.schema = "app";
    baseTable.name = "orders";
    baseTable.rows = 100000;
    baseTable.columns = {{"id", 100000, 0.0, 8}, {"status", 5, 0.0, 16}, {"payload", 5000, 0.0, 128}};
    opt::IndexStatistics plainIdx;
    plainIdx.name = "idx_orders_status";
    plainIdx.columns = {"status"};
    plainIdx.ordered = true;
    baseTable.indexes.push_back(plainIdx);
    heapStats.tables.push_back(baseTable);

    baseTable.indexes[0].includeColumns = {"id"};
    coverStats.tables.push_back(baseTable);

    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, status FROM app.orders WHERE status = 'paid';",
        {}, &catalog);
    check(compiled->ok(), "phase6b covering index fixture failed compile");
    const auto heapRes = opt::optimize(compiled->model, &heapStats);
    const auto coverRes = opt::optimize(compiled->model, &coverStats);
    check(heapRes.ok() && coverRes.ok(), "phase6b covering optimize failed");
    bool sawCovering = false;
    for (const auto *pn : reachableNodes(coverRes.best)) {
      if (pn->kind == opt::PhysicalKind::IndexScan && pn->indexOnly)
        sawCovering = true;
    }
    check(sawCovering, "expected IndexOnlyScan (indexOnly=true) with includeColumns");
    check(coverRes.best.nodes[coverRes.best.root].total.io <
              heapRes.best.nodes[heapRes.best.root].total.io,
          "covering IndexOnlyScan did not achieve strictly lower I/O cost");
    check(opt::dumpOptimization(coverRes).find("\"indexOnly\":true") != std::string::npos,
          "dumpOptimization missing indexOnly");
  }

  // 4. End-to-end Sargable RexSimplify unlock: id + 10 > 50 -> IndexScan on id
  {
    opt::MemoryStatistics stats;
    opt::TableStatistics orders;
    orders.schema = "app";
    orders.name = "orders";
    orders.rows = 100000;
    orders.columns = {{"id", 100000, 0.0, 8}, {"payload", 5000, 0.0, 128}};
    opt::IndexStatistics pkIdx;
    pkIdx.name = "idx_orders_id";
    pkIdx.columns = {"id"};
    pkIdx.unique = true;
    pkIdx.ordered = true;
    orders.indexes.push_back(pkIdx);
    stats.tables.push_back(orders);

    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id FROM app.orders WHERE id + 10 > 50;",
        {}, &catalog);
    check(compiled->ok(), "phase6b sargable unlock fixture failed compile");
    const auto result = opt::optimize(compiled->model, &stats);
    check(result.ok(), "phase6b sargable unlock optimize failed");
    bool pickedIndex = false;
    for (const auto *pn : reachableNodes(result.best)) {
      if (pn->kind == opt::PhysicalKind::IndexScan && pn->index == "idx_orders_id")
        pickedIndex = true;
    }
    check(pickedIndex, "expected Sargable transposition (id + 10 > 50 -> id > 40) to unlock IndexScan");
  }

  // 5. Multi-dialect Calc fusion (MySQL) & ORDER BY + INCLUDE IndexCandidate advice
  {
    sc::MemoryCatalog mysqlCat;
    mysqlCat.tables.push_back(
        {"app", "", "orders",
         {{"id", sc::ValueType::Integer}, {"tenant_id", sc::ValueType::Integer}}});
    const auto myCompiled = sc::compile(
        sc::Dialect::MySQL,
        "SELECT id FROM app.orders WHERE tenant_id = 1;",
        {}, &mysqlCat);
    check(myCompiled->ok(), "phase6b MySQL Calc fixture failed compile");
    const auto myRes = opt::optimize(myCompiled->model);
    check(myRes.ok(), "phase6b MySQL Calc optimize failed");
    const auto myDump = opt::dumpOptimization(myRes);
    check(myDump.find("ProjectToCalc") != std::string::npos ||
              myDump.find("\"Calc\"") != std::string::npos,
          "expected MySQL Calc fusion rule in multi-dialect optimizer");

    const auto advCompiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, payload FROM app.orders WHERE tenant_id = 1 ORDER BY created_at;",
        {}, &catalog);
    check(advCompiled->ok(), "phase6b ORDER BY advice fixture failed compile");
    const auto advRes = opt::optimize(advCompiled->model);
    check(advRes.ok(), "phase6b ORDER BY advice optimize failed");
    bool sawOrderIncludeAdvice = false;
    for (const auto &a : advRes.advice) {
      if (a.kind == opt::AdviceKind::IndexCandidate &&
          a.title.find("tenant_id, created_at") != std::string::npos &&
          a.detail.find("INCLUDE (id, payload)") != std::string::npos)
        sawOrderIncludeAdvice = true;
    }
    check(sawOrderIncludeAdvice, "expected ORDER BY composite key + INCLUDE covering advice");
  }
}

void phase10OptimizerUpgradesTests() {
  // 1. Expanded OptimizerDialectPolicy (Dameng, Kingbase/PG, openGauss, OceanBase, TiDB, DuckDB, ClickHouse)
  {
    const auto dm = opt::optimizerDialectPolicy({sc::Dialect::Oracle, sc::SqlExtension::Dameng});
    check(dm.supportsPlanSql && dm.engineFamily == "dameng" && dm.requiresDualForTablelessSelect,
          "Dameng optimizer policy mismatch");
    const auto og = opt::optimizerDialectPolicy({sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss});
    check(og.supportsPlanSql && og.engineFamily == "opengauss" && og.supportsCteMaterializedHint,
          "openGauss optimizer policy mismatch");
    const auto kb = opt::optimizerDialectPolicy({sc::Dialect::PostgreSQL, sc::SqlExtension::None});
    check(kb.supportsPlanSql && kb.engineFamily == "postgresql" && kb.supportsParallelScan,
          "Kingbase/PostgreSQL optimizer policy mismatch");
    const auto obMysql = opt::optimizerDialectPolicy({sc::Dialect::OceanBase, sc::SqlExtension::None});
    check(obMysql.supportsPlanSql && obMysql.storageLayout == opt::StorageLayout::HybridHtap &&
              obMysql.engineFamily == "oceanbase-mysql",
          "OceanBase MySQL optimizer policy mismatch");
    const auto obOra = opt::optimizerDialectPolicy({sc::Dialect::Oracle, sc::SqlExtension::OceanBaseOracle});
    check(obOra.supportsPlanSql && obOra.storageLayout == opt::StorageLayout::HybridHtap &&
              obOra.engineFamily == "oceanbase-oracle",
          "OceanBase Oracle optimizer policy mismatch");
    const auto tidb = opt::optimizerDialectPolicy({sc::Dialect::TiDB, sc::SqlExtension::None});
    check(tidb.supportsPlanSql && tidb.storageLayout == opt::StorageLayout::HybridHtap &&
              tidb.engineFamily == "tidb",
          "TiDB optimizer policy mismatch");
    const auto duck = opt::optimizerDialectPolicy({sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb});
    check(!duck.supportsPlanSql && duck.storageLayout == opt::StorageLayout::Columnar &&
              duck.scanIoMultiplier < 0.5 && duck.engineFamily == "duckdb",
          "DuckDB optimizer policy mismatch");
    const auto ch = opt::optimizerDialectPolicy({sc::Dialect::MySQL, sc::SqlExtension::ClickHouse});
    check(ch.supportsPlanSql && ch.storageLayout == opt::StorageLayout::Columnar &&
              ch.scanIoMultiplier < 0.5 && ch.engineFamily == "clickhouse",
          "ClickHouse optimizer policy mismatch");

    // Verify Plan SQL generation for newly enabled policies
    sc::MemoryCatalog policyCat;
    policyCat.tables.push_back({"", "public", "orders", {{"id", sc::ValueType::Integer}, {"amount", sc::ValueType::Decimal}}});
    const auto pgCompiledPolicy = sc::compile(
        sc::Dialect::PostgreSQL, "SELECT id, amount FROM public.orders WHERE amount > 10 ORDER BY id LIMIT 5;",
        {}, &policyCat);
    check(pgCompiledPolicy->ok(), "policy catalog query failed compile");
    const auto baseOpt = opt::optimize(pgCompiledPolicy->model);
    check(baseOpt.ok(), "base query failed optimize");
    for (const auto prof : {
             sc::DialectProfile{sc::Dialect::Oracle, sc::SqlExtension::Dameng},
             sc::DialectProfile{sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss},
             sc::DialectProfile{sc::Dialect::OceanBase, sc::SqlExtension::None},
             sc::DialectProfile{sc::Dialect::Oracle, sc::SqlExtension::OceanBaseOracle},
             sc::DialectProfile{sc::Dialect::TiDB, sc::SqlExtension::None},
             sc::DialectProfile{sc::Dialect::MySQL, sc::SqlExtension::ClickHouse}}) {
      const auto gen = opt::generatePlanSql(baseOpt, prof);
      check(gen.ok() && !gen.sql.empty(),
            std::string("Plan SQL generation failed for engine ") +
                std::string(opt::optimizerDialectPolicy(prof).engineFamily) +
                ": " + (gen.diagnostics.empty() ? "empty" : gen.diagnostics.front().message));
    }

    // Columnar DuckDB scan I/O cost must be strictly lower than row-store PostgreSQL scan I/O
    opt::MemoryStatistics scanStats;
    scanStats.tables.push_back({"", "", "orders", 100000.0, 128.0});
    const auto pgCompiled = sc::compile(sc::Dialect::PostgreSQL, "SELECT id FROM orders;");
    sc::LanguageOptions duckOpts;
    duckOpts.extension = sc::SqlExtension::DuckDb;
    const auto duckCompiled = sc::compile(sc::Dialect::PostgreSQL, "SELECT id FROM orders;", duckOpts);
    check(pgCompiled->ok() && duckCompiled->ok(), "DuckDB/PG scan fixture failed");
    const auto pgScanPlan = opt::optimize(pgCompiled->model, &scanStats);
    const auto duckScanPlan = opt::optimize(duckCompiled->model, &scanStats);
    check(pgScanPlan.ok() && duckScanPlan.ok(), "scan plans failed");
    check(duckScanPlan.best.nodes[duckScanPlan.best.root].total.io <
              pgScanPlan.best.nodes[pgScanPlan.best.root].total.io,
          "DuckDB columnar scan I/O multiplier did not reduce I/O vs row-store PG");
  }

  // 2. MCV + Equi-height Histogram selectivity & access-path differentiation
  {
    sc::MemoryCatalog cat;
    cat.tables.push_back({"", "", "orders", {
        {"id", sc::ValueType::Integer},
        {"status", sc::ValueType::String},
        {"amount", sc::ValueType::Decimal}}});
    opt::MemoryStatistics stats;
    opt::TableStatistics ts{"", "", "orders", 100000.0, 64.0};
    opt::ColumnStatistics statusCol;
    statusCol.name = "status";
    statusCol.distinct = 10.0;
    statusCol.nullFraction = 0.0;
    statusCol.mcv = {{"active", 0.90}, {"pending", 0.08}};
    opt::ColumnStatistics amountCol;
    amountCol.name = "amount";
    amountCol.distinct = 5000.0;
    amountCol.nullFraction = 0.0;
    amountCol.histogram = {
        {0.0, 200.0, 0.25, 1000.0},
        {200.0, 400.0, 0.25, 1000.0},
        {400.0, 800.0, 0.25, 1500.0},
        {800.0, 1000.0, 0.25, 1500.0},
    };
    ts.columns = {statusCol, amountCol};
    ts.indexes.push_back({"idx_orders_status", {"status"}, false, true, 80.0});
    stats.tables.push_back(ts);

    const auto compilePg = [&](const std::string &sql) {
      auto c = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat);
      check(c->ok(), "catalog PG query failed: " + sql);
      return c->model;
    };
    const auto activePlan = opt::optimize(
        compilePg("SELECT id FROM orders WHERE status = 'active';"), &stats);
    const auto rarePlan = opt::optimize(
        compilePg("SELECT id FROM orders WHERE status = 'rare';"), &stats);
    check(activePlan.ok() && rarePlan.ok(), "MCV queries failed optimize");
    const double activeRows = activePlan.best.nodes[activePlan.best.root].rows;
    const double rareRows = rarePlan.best.nodes[rarePlan.best.root].rows;
    check(std::abs(activeRows - 90000.0) < 5000.0,
          "MCV hot-value estimate off: " + std::to_string(activeRows));
    check(rareRows < 1000.0,
          "MCV rare-value estimate too high: " + std::to_string(rareRows));

    const auto findScanKind = [](const opt::PhysicalPlan &p) {
      std::vector<opt::PlanId> work;
      if (p.root) work.push_back(p.root);
      std::vector<bool> seen(p.nodes.size(), false);
      while (!work.empty()) {
        const auto id = work.back();
        work.pop_back();
        if (!id || id >= p.nodes.size() || seen[id]) continue;
        seen[id] = true;
        const auto &pn = p.nodes[id];
        if (pn.kind == opt::PhysicalKind::IndexScan) return opt::PhysicalKind::IndexScan;
        if (pn.kind == opt::PhysicalKind::TableScan) return opt::PhysicalKind::TableScan;
        for (const auto child : pn.inputs) work.push_back(child);
      }
      return opt::PhysicalKind::Empty;
    };
    check(findScanKind(activePlan.best) == opt::PhysicalKind::TableScan,
          "90% MCV equality incorrectly chose IndexScan over TableScan");
    check(findScanKind(rarePlan.best) == opt::PhysicalKind::IndexScan,
          "0.25% non-MCV equality failed to choose IndexScan");

    const auto gtPlan = opt::optimize(
        compilePg("SELECT id FROM orders WHERE amount > 900;"), &stats);
    const auto btwPlan = opt::optimize(
        compilePg("SELECT id FROM orders WHERE amount BETWEEN 200 AND 400;"), &stats);
    check(gtPlan.ok() && btwPlan.ok(), "histogram range queries failed optimize");
    const double gtRows = gtPlan.best.nodes[gtPlan.best.root].rows;
    const double btwRows = btwPlan.best.nodes[btwPlan.best.root].rows;
    check(std::abs(gtRows - 12500.0) < 500.0,
          "histogram > 900 estimate expected ~12500, got " + std::to_string(gtRows));
    check(std::abs(btwRows - 25000.0) < 500.0,
          "histogram BETWEEN 200 AND 400 estimate expected ~25000, got " + std::to_string(btwRows));
  }

  // 3. CTE Auto-Materialization (>= 2 references) vs single-use inline vs NOT MATERIALIZED
  {
    sc::MemoryCatalog cat;
    cat.tables.push_back({"", "", "orders", {{"id", sc::ValueType::Integer}, {"amount", sc::ValueType::Decimal}}});
    const auto compilePg = [&](const std::string &sql) {
      auto c = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat);
      check(c->ok(), "CTE SQL failed compile: " + sql);
      return c->model;
    };

    const auto singlePlan = opt::optimize(
        compilePg("WITH c AS (SELECT id, amount FROM orders) SELECT id FROM c WHERE amount > 10;"));
    const auto multiPlan = opt::optimize(
        compilePg("WITH c AS (SELECT id, amount FROM orders) "
                  "SELECT a.id, b.amount FROM c a JOIN c b ON a.id = b.id;"));
    const auto forcedInlinePlan = opt::optimize(
        compilePg("WITH c AS NOT MATERIALIZED (SELECT id, amount FROM orders) "
                  "SELECT a.id, b.amount FROM c a JOIN c b ON a.id = b.id;"));
    check(singlePlan.ok() && multiPlan.ok() && forcedInlinePlan.ok(), "CTE plans failed optimize");

    const auto hasMaterializedSubquery = [](const opt::OptimizationResult &res) {
      std::vector<opt::PlanId> work;
      if (res.best.root) work.push_back(res.best.root);
      std::vector<bool> seen(res.best.nodes.size(), false);
      while (!work.empty()) {
        const auto id = work.back();
        work.pop_back();
        if (!id || id >= res.best.nodes.size() || seen[id]) continue;
        seen[id] = true;
        const auto &pn = res.best.nodes[id];
        if (pn.kind == opt::PhysicalKind::Subquery && pn.cteMaterialized)
          return true;
        for (const auto child : pn.inputs) work.push_back(child);
      }
      return false;
    };
    check(!hasMaterializedSubquery(singlePlan), "single-use Default CTE must stay inlined");
    check(hasMaterializedSubquery(multiPlan), "shared 2-use Default CTE must auto-materialize");
    check(!hasMaterializedSubquery(forcedInlinePlan), "NOT MATERIALIZED CTE hint was ignored");
  }

  // 4. Top-N per Group pushdown (ROW_NUMBER() OVER (PARTITION BY dept_id ...) WHERE rn <= 3)
  {
    sc::MemoryCatalog cat;
    cat.tables.push_back({"", "", "emp", {
        {"id", sc::ValueType::Integer},
        {"dept_id", sc::ValueType::Integer},
        {"salary", sc::ValueType::Decimal}}});
    opt::MemoryStatistics stats;
    opt::TableStatistics emp{"", "", "emp", 100000.0, 48.0};
    opt::ColumnStatistics deptCol;
    deptCol.name = "dept_id";
    deptCol.distinct = 100.0;
    emp.columns = {deptCol};
    stats.tables.push_back(emp);

    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT id, dept_id, rn FROM ("
        "SELECT id, dept_id, ROW_NUMBER() OVER (PARTITION BY dept_id ORDER BY salary DESC) AS rn FROM emp"
        ") ranked WHERE rn <= 3;",
        {}, &cat);
    check(compiled->ok(), "Top-N per group query failed compile");
    const auto topPlan = opt::optimize(compiled->model, &stats);
    check(topPlan.ok(), "Top-N per group optimize failed");
    std::optional<std::size_t> foundTopN;
    {
      std::vector<opt::PlanId> work;
      if (topPlan.best.root) work.push_back(topPlan.best.root);
      std::vector<bool> seen(topPlan.best.nodes.size(), false);
      while (!work.empty()) {
        const auto id = work.back();
        work.pop_back();
        if (!id || id >= topPlan.best.nodes.size() || seen[id]) continue;
        seen[id] = true;
        const auto &pn = topPlan.best.nodes[id];
        if (pn.kind == opt::PhysicalKind::Window && pn.topNPerGroupLimit) {
          foundTopN = pn.topNPerGroupLimit;
          break;
        }
        for (const auto child : pn.inputs) work.push_back(child);
      }
    }
    check(foundTopN && *foundTopN == 3, "Top-N per group physical window pushdown not chosen");
    check(topPlan.best.nodes[topPlan.best.root].rows <= 350.0,
          "Top-N per group output rows expected <= 300, got " +
              std::to_string(topPlan.best.nodes[topPlan.best.root].rows));
  }

  // 5. Static Partition Pruning
  {
    sc::MemoryCatalog cat;
    cat.tables.push_back({"", "", "events", {
        {"id", sc::ValueType::Integer},
        {"month_id", sc::ValueType::Integer},
        {"payload", sc::ValueType::String}}});
    opt::MemoryStatistics stats;
    opt::TableStatistics ev{"", "", "events", 120000.0, 128.0};
    opt::PartitionStatistics ps;
    ps.column = "month_id";
    ps.totalPartitions = 12;
    for (int m = 1; m <= 12; ++m)
      ps.partitions.push_back({"p" + std::to_string(m), double(m), double(m + 1), {}});
    ev.partitioning = ps;
    stats.tables.push_back(ev);

    const auto compilePg = [&](const std::string &sql) {
      auto c = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat);
      check(c->ok(), "partition query failed compile: " + sql);
      return c->model;
    };
    const auto unpruned = opt::optimize(compilePg("SELECT id FROM events;"), &stats);
    const auto eqPruned = opt::optimize(compilePg("SELECT id FROM events WHERE month_id = 3;"), &stats);
    const auto rangePruned = opt::optimize(
        compilePg("SELECT id FROM events WHERE month_id BETWEEN 2 AND 4;"), &stats);
    check(unpruned.ok() && eqPruned.ok() && rangePruned.ok(), "partition plans failed optimize");

    const auto scanParts = [](const opt::PhysicalPlan &p) -> std::pair<std::size_t, std::size_t> {
      std::vector<opt::PlanId> work;
      if (p.root) work.push_back(p.root);
      std::vector<bool> seen(p.nodes.size(), false);
      while (!work.empty()) {
        const auto id = work.back();
        work.pop_back();
        if (!id || id >= p.nodes.size() || seen[id]) continue;
        seen[id] = true;
        const auto &pn = p.nodes[id];
        if (pn.kind == opt::PhysicalKind::TableScan || pn.kind == opt::PhysicalKind::IndexScan)
          return {pn.scannedPartitions, pn.totalPartitions};
        for (const auto child : pn.inputs) work.push_back(child);
      }
      return {0, 0};
    };
    check(scanParts(unpruned.best) == std::make_pair<std::size_t, std::size_t>(12, 12),
          "unpruned partition count mismatch");
    check(scanParts(eqPruned.best) == std::make_pair<std::size_t, std::size_t>(1, 12),
          "month_id = 3 should prune to 1/12 partitions");
    check(scanParts(rangePruned.best) == std::make_pair<std::size_t, std::size_t>(3, 12),
          "month_id BETWEEN 2 AND 4 should prune to 3/12 partitions");
    check(eqPruned.best.nodes[eqPruned.best.root].total.io <
              unpruned.best.nodes[unpruned.best.root].total.io,
          "partition-pruned scan I/O was not reduced vs unpruned scan");
  }

  // 6. Live EXPLAIN parsing (PG JSON/Text, MySQL JSON, SQLite EQP) & PlanComparisonReport
  {
    sc::MemoryCatalog cat;
    cat.tables.push_back({"", "", "orders", {{"id", sc::ValueType::Integer}, {"status", sc::ValueType::String}}});
    opt::MemoryStatistics stats;
    opt::TableStatistics orders{"", "", "orders", 10000.0, 64.0};
    orders.columns.push_back({"id", 10000.0, 0.0, 4.0});
    orders.indexes.push_back({"idx_orders_id", {"id"}, true, true, 12.0});
    stats.tables.push_back(orders);
    const auto compiled = sc::compile(
        sc::Dialect::PostgreSQL, "SELECT id FROM orders WHERE id = 42;", {}, &cat);
    check(compiled->ok(), "live explain test query failed compile");
    const auto localRes = opt::optimize(compiled->model, &stats);
    check(localRes.ok(), "live explain local plan failed");

    const std::string pgJsonExplain = R"([
      {
        "Plan": {
          "Node Type": "Seq Scan",
          "Relation Name": "orders",
          "Plan Rows": 100,
          "Actual Rows": 50000,
          "Actual Loops": 1,
          "Total Cost": 420.5
        }
      }
    ])";
    const auto pgParsed = opt::parseLiveExplain(sc::Dialect::PostgreSQL, pgJsonExplain);
    check(pgParsed.parsed && pgParsed.analyzeData && pgParsed.roots.size() == 1,
          "PG JSON EXPLAIN failed to parse");
    const auto report = opt::compareEstimatedAndLivePlan(localRes.best, pgParsed, 5.0);
    check(!report.compatible, "Expected plan mismatch report to be incompatible");
    bool hasMissingIdx = false, hasDriftCritical = false;
    for (const auto &f : report.findings) {
      if (f.kind == opt::PlanDiffKind::MissingLiveIndexUsage)
        hasMissingIdx = true;
      if (f.kind == opt::PlanDiffKind::CardinalityDrift &&
          f.severity == opt::PlanDiffSeverity::Critical)
        hasDriftCritical = true;
    }
    check(hasMissingIdx && hasDriftCritical,
          "Expected MissingLiveIndexUsage and Critical CardinalityDrift findings");

    const std::string mysqlJsonExplain = R"({
      "query_block": {
        "select_id": 1,
        "nested_loop": [
          {"table": {"table_name": "orders", "access_type": "ALL", "rows_examined_per_scan": 10000}},
          {"table": {"table_name": "items", "access_type": "ref", "key": "idx_items_order", "rows_examined_per_scan": 25}}
        ]
      }
    })";
    const auto mysqlParsed = opt::parseLiveExplain(sc::Dialect::MySQL, mysqlJsonExplain);
    check(mysqlParsed.parsed && mysqlParsed.roots.size() == 1 &&
              mysqlParsed.roots.front().children.size() == 2,
          "MySQL EXPLAIN FORMAT=JSON failed to parse");

    const std::string sqliteEqp = "SCAN orders\nSEARCH items USING INDEX idx_items_order (order_id=?)";
    const auto sqliteParsed = opt::parseLiveExplain(sc::Dialect::SQLite, sqliteEqp);
    check(sqliteParsed.parsed && sqliteParsed.roots.size() == 2 &&
              sqliteParsed.roots[0].sequentialScan && sqliteParsed.roots[1].usesIndex,
          "SQLite EXPLAIN QUERY PLAN failed to parse");
  }
}

void phase18UnificationDistributionAndUnnestingTests() {
  sc::MemoryCatalog catalog;
  catalog.tables.push_back({"", "public", "orders",
      {{"id", sc::ValueType::Integer}, {"customer_id", sc::ValueType::Integer}, {"amount", sc::ValueType::Integer}}});
  catalog.tables.push_back({"", "public", "items",
      {{"id", sc::ValueType::Integer}, {"order_id", sc::ValueType::Integer}, {"amount", sc::ValueType::Integer}}});

  const auto compilePg = [&](const std::string &sql) {
    const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &catalog);
    check(compiled->ok(), "phase18 fixture failed compile: " + sql);
    return compiled->model;
  };

  // 18A: Memo::estimate unified on rexPredicates (MCV, constant folding to 0 rows, pushed filter)
  {
    opt::MemoryStatistics stats;
    opt::TableStatistics orders;
    orders.schema = "public";
    orders.name = "orders";
    orders.rows = 10000;
    orders.columns = {
        {"id", 10000.0, 0.0, {}},
        {"customer_id", 100.0, 0.0, {}, {opt::McvEntry{"42", 0.35}}, {}},
        {"amount", 500.0, 0.0, {}}
    };
    stats.tables.push_back(orders);

    const auto mcvOpt = opt::optimize(
        compilePg("SELECT id FROM public.orders WHERE customer_id = 42 AND amount > 0;"), &stats);
    check(mcvOpt.ok(), "18A MCV estimation failed");
    const double estRows = mcvOpt.best.nodes.at(mcvOpt.best.root).rows;
    check(estRows > 0.0 && estRows < 4000.0,
          "18A Rex MCV cardinality estimate out of expected range");
    bool hasRexFilter = false;
    for (const auto &rel : mcvOpt.logical.nodes) {
      if ((rel.kind == opt::RelKind::Filter || rel.kind == opt::RelKind::Calc) &&
          !rel.rexPredicates.empty())
        hasRexFilter = true;
    }
    check(hasRexFilter, "18A logical Filter/Calc did not populate rexPredicates");

    const auto falseOpt = opt::optimize(
        compilePg("SELECT id FROM public.orders WHERE 1 = 0;"), &stats);
    check(falseOpt.ok() && falseOpt.best.nodes.at(falseOpt.best.root).rows == 0.0,
          "18A constant false Rex predicate did not estimate 0 rows");
  }

  // 18B: DistributionTrait & PhysicalKind::Exchange
  {
    opt::MemoryStatistics largeStats;
    largeStats.tables.push_back({"", "public", "orders", 100000.0, 64.0,
        opt::StatisticsSource::Manual, false, {{"id", 100000.0, 0.0, {}}, {"customer_id", 5000.0, 0.0, {}}}, {}});
    largeStats.tables.push_back({"", "public", "items", 100000.0, 64.0,
        opt::StatisticsSource::Manual, false, {{"id", 100000.0, 0.0, {}}, {"order_id", 50000.0, 0.0, {}}}, {}});

    const auto joinModel = compilePg(
        "SELECT o.id, i.amount FROM public.orders o JOIN public.items i ON o.id = i.order_id;");

    const auto reachableNodes = [](const opt::PhysicalPlan &p) {
      std::vector<opt::PhysicalNode> out;
      std::vector<opt::PlanId> work;
      if (p.root) work.push_back(p.root);
      std::vector<bool> seen(p.nodes.size(), false);
      while (!work.empty()) {
        const auto pid = work.back();
        work.pop_back();
        if (!pid || pid >= p.nodes.size() || seen[pid]) continue;
        seen[pid] = true;
        out.push_back(p.nodes[pid]);
        for (const auto child : p.nodes[pid].inputs) work.push_back(child);
      }
      return out;
    };

    // Default enableDistributionPlanning=false produces zero Exchange nodes.
    {
      const auto singleNode = opt::optimize(joinModel, &largeStats);
      check(singleNode.ok(), "18B single-node plan failed");
      const auto nodes = reachableNodes(singleNode.best);
      const bool anyExchange = std::any_of(nodes.begin(), nodes.end(),
          [](const opt::PhysicalNode &n) { return n.kind == opt::PhysicalKind::Exchange; });
      check(!anyExchange, "18B default plan unexpectedly inserted Exchange nodes");
    }

    // Enabled on two large unpartitioned tables -> Hash Exchange on join inputs + Singleton at root.
    {
      opt::PlannerOptions distOpts;
      distOpts.enableDistributionPlanning = true;
      const auto distOpt = opt::optimize(joinModel, &largeStats, distOpts);
      check(distOpt.ok(), "18B distributed large-large plan failed");
      std::size_t hashExchanges = 0;
      std::size_t singletonExchanges = 0;
      for (const auto &pn : reachableNodes(distOpt.best)) {
        if (pn.kind == opt::PhysicalKind::Exchange) {
          if (pn.distribution.kind == opt::DistributionKind::Hash) ++hashExchanges;
          if (pn.distribution.kind == opt::DistributionKind::Singleton) ++singletonExchanges;
        }
      }
      check(hashExchanges == 2 && singletonExchanges == 1,
            "18B large-large HashJoin did not insert expected Hash + Singleton exchanges");
      const std::string dumped = opt::dumpOptimization(distOpt);
      check(dumped.find("\"distribution\"") != std::string::npos,
            "18B JSON dump missing distribution metadata");
    }

    // Large + tiny table -> Broadcast Exchange on tiny side (cheaper than shuffling both).
    {
      opt::MemoryStatistics skewStats = largeStats;
      skewStats.tables[1].rows = 20.0;
      skewStats.tables[1].columns[0].distinct = 20.0;
      skewStats.tables[1].columns[1].distinct = 20.0;
      opt::PlannerOptions distOpts;
      distOpts.enableDistributionPlanning = true;
      const auto bcastOpt = opt::optimize(joinModel, &skewStats, distOpts);
      check(bcastOpt.ok(), "18B distributed broadcast plan failed");
      const auto nodes = reachableNodes(bcastOpt.best);
      const bool hasBroadcast = std::any_of(nodes.begin(), nodes.end(),
          [](const opt::PhysicalNode &pn) {
            return pn.kind == opt::PhysicalKind::Exchange &&
                   pn.distribution.kind == opt::DistributionKind::Broadcast;
          });
      const bool hasHashShuffle = std::any_of(nodes.begin(), nodes.end(),
          [](const opt::PhysicalNode &pn) {
            return pn.kind == opt::PhysicalKind::Exchange &&
                   pn.distribution.kind == opt::DistributionKind::Hash;
          });
      check(hasBroadcast && !hasHashShuffle,
            "18B large-tiny join did not choose Broadcast over two-sided Hash shuffle");
    }

    // Co-located pre-partitioned tables -> zero Hash exchanges below join (only root Singleton).
    {
      opt::MemoryStatistics partStats = largeStats;
      partStats.tables[0].partitioning = opt::PartitionStatistics{"id", 8, {}};
      partStats.tables[1].partitioning = opt::PartitionStatistics{"order_id", 8, {}};
      opt::PlannerOptions distOpts;
      distOpts.enableDistributionPlanning = true;
      const auto colocatedOpt = opt::optimize(joinModel, &partStats, distOpts);
      check(colocatedOpt.ok(), "18B co-located partitioned join failed");
      std::size_t hashExchanges = 0;
      std::size_t singletonExchanges = 0;
      for (const auto &pn : reachableNodes(colocatedOpt.best)) {
        if (pn.kind == opt::PhysicalKind::Exchange) {
          if (pn.distribution.kind == opt::DistributionKind::Hash) ++hashExchanges;
          if (pn.distribution.kind == opt::DistributionKind::Singleton) ++singletonExchanges;
        }
      }
      check(hashExchanges == 0 && singletonExchanges == 1,
            "18B co-located HashJoin inserted unnecessary Hash exchanges");
    }
  }

  // 18C: HepRule::UnnestDependentJoin (scalar aggregate subquery, LATERAL, COUNT-bug guard)
  {
    opt::MemoryStatistics joinStats;
    joinStats.tables.push_back({"", "public", "orders", 5000.0, 64.0,
        opt::StatisticsSource::Manual, false, {{"id", 5000.0, 0.0, {}}, {"amount", 500.0, 0.0, {}}}, {}});
    joinStats.tables.push_back({"", "public", "items", 20000.0, 64.0,
        opt::StatisticsSource::Manual, false, {{"order_id", 5000.0, 0.0, {}}, {"amount", 500.0, 0.0, {}}}, {}});

    const auto hasUnnestRule = [](const opt::OptimizationResult &res) {
      return std::any_of(res.rules.begin(), res.rules.end(), [](const opt::RuleEvent &ev) {
        return ev.rule == "HepUnnestDependentJoin";
      });
    };
    const auto hasHashJoin = [](const opt::OptimizationResult &res) {
      std::vector<opt::PlanId> work;
      if (res.best.root) work.push_back(res.best.root);
      std::vector<bool> seen(res.best.nodes.size(), false);
      while (!work.empty()) {
        const auto pid = work.back();
        work.pop_back();
        if (!pid || pid >= res.best.nodes.size() || seen[pid]) continue;
        seen[pid] = true;
        const auto &pn = res.best.nodes[pid];
        if (pn.kind == opt::PhysicalKind::HashJoin) return true;
        for (const auto child : pn.inputs) work.push_back(child);
      }
      return false;
    };

    // Scalar aggregate AVG subquery -> unnested to HashJoin.
    {
      const auto avgModel = compilePg(
          "SELECT o.id FROM public.orders o "
          "WHERE o.amount > (SELECT AVG(i.amount) FROM public.items i WHERE i.order_id = o.id);");
      const auto optRes = opt::optimize(avgModel, &joinStats);
      check(optRes.ok(), "18C correlated AVG subquery optimization failed");
      check(hasUnnestRule(optRes), "18C HepUnnestDependentJoin did not fire for AVG subquery");
      check(hasHashJoin(optRes), "18C unnested AVG subquery did not plan a HashJoin");
    }

    // LATERAL join -> RelKind::Correlate unnested to RelKind::Join / HashJoin.
    {
      const auto latModel = compilePg(
          "SELECT o.id, l.amount FROM public.orders o "
          "JOIN LATERAL (SELECT i.amount FROM public.items i WHERE i.order_id = o.id) l ON true;");
      const auto optRes = opt::optimize(latModel, &joinStats);
      check(optRes.ok(), "18C LATERAL join optimization failed");
      check(hasUnnestRule(optRes), "18C HepUnnestDependentJoin did not fire for LATERAL join");
      check(hasHashJoin(optRes), "18C unnested LATERAL join did not plan a HashJoin");
    }

    // Strict COUNT-bug guard: COUNT(*) scalar subquery MUST NOT be unnested!
    {
      const auto countModel = compilePg(
          "SELECT o.id FROM public.orders o "
          "WHERE o.amount > (SELECT COUNT(*) FROM public.items i WHERE i.order_id = o.id);");
      const auto optRes = opt::optimize(countModel, &joinStats);
      check(optRes.ok(), "18C correlated COUNT(*) subquery optimization failed");
      check(!hasUnnestRule(optRes),
            "18C HepUnnestDependentJoin violated COUNT-bug safety guard on COUNT(*)");
    }
  }
}

int main() {
  try {
    sqlGlotPredicateSimplification();
    {
      sc::LanguageOptions polar;
      polar.extension = sc::SqlExtension::PolarDbPostgres;
      const auto query = sc::compile(sc::Dialect::PostgreSQL, "SELECT /*+ SET(polar_csi.enable_query on) */ 1", polar);
      const auto plan = opt::optimize(query->model);
      check(query->ok() && !plan.ok() && !plan.diagnostics.empty() &&
                plan.diagnostics.front().range.begin == 7 &&
                plan.diagnostics.front().message.find("PolarDB") != std::string::npos,
            "local optimization ignored an opaque optimizer hint");
    }
    {
      const auto parsed = sc::compile(sc::Dialect::MySQL, "SELECT (SELECT @saved := 8);");
      const auto plan = opt::optimize(parsed->model);
      check(parsed->ok() && !plan.ok() && !plan.diagnostics.empty() &&
                plan.diagnostics.front().message.find("evaluation order") != std::string::npos,
            "the local optimizer must not plan MySQL session writes from a nested query");
    }
    {
      sc::LanguageOptions duckdb;
      duckdb.extension = sc::SqlExtension::DuckDb;
      const auto parsed = sc::compile(sc::Dialect::PostgreSQL,
          "SELECT 1 AS result WHERE 5 / 2 = 2", duckdb);
      check(parsed->ok(), "DuckDB constant predicate did not parse");
      const auto plan = opt::optimize(parsed->model);
      check(plan.ok() && plan.best.root, "DuckDB no longer has a local cost plan");
      const auto sql = opt::generatePlanSql(plan);
      check(!sql.ok() && sql.sql.empty(), "DuckDB plan reached the PostgreSQL generator");
      const auto reverse = sc::compile(sc::Dialect::PostgreSQL,
          "SELECT 1 AS result WHERE 5 / 2 = 2.5", duckdb);
      const auto reversePlan = opt::optimize(reverse->model);
      check(reverse->ok() && reversePlan.ok() &&
            reversePlan.best.nodes.at(reversePlan.best.root).rows > 0,
            "cost estimator treated DuckDB division as PostgreSQL integer division");
    }
    materializedViewMatching();
    operatorNamespaceRules();
    {
      constexpr auto pg = sc::Dialect::PostgreSQL;
      sc::MemoryCatalog catalog;
      sc::TableDefinition table{"app", "public", "readings",
          {{"raw_value", sc::ValueType::Integer}, {"dynamic_value", sc::ValueType::Integer}}};
      table.columns[1].postgresGenerated = sc::PostgresGeneratedStorage::Virtual;
      table.noDescendantsKnown = table.rowSecurityDisabledKnown = true;
      catalog.tables.push_back(std::move(table));
      const auto plan = [&](const char *sql) {
        const auto parsed = sc::compile(pg, sql, {}, &catalog, {"app", "public", pg});
        check(parsed->ok(), "generated expression planner fixture did not bind");
        auto result = opt::optimize(parsed->model);
        check(result.ok(), "generated expression query needs a readable local plan");
        return result;
      };
      const auto virtualColumn = plan("SELECT dynamic_value FROM readings WHERE raw_value > 0;");
      check(!opt::generatePlanSql(virtualColumn.logical, virtualColumn.logical.root).ok(),
            "alternative plan SQL changed native virtual-column evaluation");
      const auto ordinary = plan("SELECT raw_value FROM readings;");
      check(opt::generatePlanSql(ordinary.logical, ordinary.logical.root).ok(),
            "unused virtual column prevented emitting an ordinary scan");
    }
    {
      const auto dialect = sc::Dialect::PostgreSQL;
      sc::MemoryCatalog catalog;
      catalog.tables.push_back({"app", "public", "sales", {{"id", sc::ValueType::Integer}}, true, true});
      for (const std::string method : {"SYSTEM", "BERNOULLI"}) {
        const auto sampling = "TABLESAMPLE " + method + " (10.25) REPEATABLE (17)";
        const auto source = sc::compile(dialect, "SELECT id FROM sales " + sampling,
                                        {}, &catalog, {"app", "public", dialect});
        check(source->ok(), "sampling fixture failed to bind");
        const auto plan = opt::optimize(source->model);
        check(plan.ok(), "sampling plan failed");
        const auto output = opt::generatePlanSql(plan.logical, plan.logical.root);
        check(output.ok() && output.sql.find(sampling) != std::string::npos,
              "relational SQL changed " + method + " sampling or its repeatable seed");
      }
    }
    {
      const auto zero=opt::optimize(parse("SELECT COUNT(*) AS c WHERE FALSE;"));
      check(zero.ok() && zero.best.nodes.at(zero.best.root).kind==opt::PhysicalKind::Values &&
            zero.best.nodes.at(zero.best.root).rows==1,"empty COUNT lost its singleton output");
      const auto count=zero.logical.nodes.at(zero.best.nodes.at(zero.best.root).logical);
      check(count.outputs.size()==1 && count.outputs.front().name=="c" && count.rexKeys.size()==1 &&
            zero.logical.program.front().expressions.at(zero.logical.rex.get(count.rexKeys.front()).modelRef.expression).value=="0",
            "empty aggregate fold lost result identity or value");
      const auto distinct=opt::optimize(parse(
          "SELECT DISTINCT v.x,v.y FROM (VALUES (1,NULL),(1,NULL),(1,1),(-2,9),(-2,9)) AS v(x,y);"));
      check(distinct.ok() && distinct.best.nodes.at(distinct.best.root).kind==opt::PhysicalKind::Values &&
            distinct.best.nodes.at(distinct.best.root).rows==3 &&
            std::any_of(distinct.rules.begin(),distinct.rules.end(),[](const auto &event) {
              return event.rule=="AggregateValues";
            }),"bounded typed VALUES did not fold DISTINCT rows and NULL duplicates");
      const auto reordered=opt::optimize(parse(
          "SELECT DISTINCT v.y,v.x FROM (VALUES (1,2),(1,2)) AS v(x,y);"));
      check(reordered.ok(),"reordered VALUES failed to plan");
      const auto &physical=reordered.best.nodes.at(reordered.best.root);
      const auto &literal=reordered.logical.nodes.at(physical.logical);
      const auto literalValue=[&](opt::RexId rid) { const auto ref=reordered.logical.rex.get(rid).modelRef; return reordered.logical.program.queries.at(ref.query-1).expressions.at(ref.expression).value; };
      check(physical.kind==opt::PhysicalKind::Values && physical.rows==1 &&
            literal.outputs.size()==2 && literal.outputs[0].name=="y" && literal.outputs[1].name=="x" &&
            literal.rexKeys.size()==2 && literalValue(literal.rexKeys[0])=="2" && literalValue(literal.rexKeys[1])=="1",
            "projection and DISTINCT lost reordered literal positions");
      for (const auto *sql : {"SELECT DISTINCT v.x FROM (VALUES (1),(2147483648),(1)) AS v(x);",
                              "SELECT DISTINCT v.x FROM (VALUES ('x'),('x')) AS v(x);",
                              "SELECT COUNT(*) FROM unverified_table WHERE FALSE;",
                              "SELECT COUNT(1/0) WHERE FALSE;",
                              "SELECT COUNT(*) WHERE TRUE;"}) {
        const auto guarded=opt::optimize(parse(sql));
        check(guarded.ok() && std::none_of(guarded.rules.begin(),guarded.rules.end(),[](const auto &event) {
          return event.rule=="AggregateValues";
        }),"empty aggregate rule folded an unresolved, effectful or nonempty input");
      }
    }

    {
      auto model=parse("SELECT CAST(NULL AS INTEGER);");
      auto &query=model.queries[0];auto &expression=query.expressions[query.projections[0].expression];
      auto syntax=*expression.castType;syntax.modifiers.push_back(std::string(65536,'x'));
      expression.castType=std::make_shared<const sc::BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
      opt::PlannerOptions bounded;bounded.maxBytes=32768;
      auto rejected=opt::optimize(model,nullptr,bounded);
      check(!rejected.ok(),"structured type syntax bypassed optimizer memory budget");
    }
    {
      auto model=parse("SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE TIES);");
      auto &window=*model.queries.front().expressions.at(model.front().projections.front().expression).extraMut().window;
      window.exclusion=static_cast<sc::WindowExclusion>(99);check(!opt::optimize(model).ok(),"invalid window exclusion accepted in public optimizer IR");
      window.exclusion=sc::WindowExclusion::None;window.ordering.push_back({false,std::string(65536,'x')});opt::PlannerOptions bounded;bounded.maxBytes=32768;
      check(!opt::optimize(model,nullptr,bounded).ok(),"window payload escaped optimizer byte budget");
    }
    auto program =
        parse("SELECT a.id,b.value FROM a JOIN b ON a.id=b.a_id WHERE a.id=1;");
    opt::MemoryStatistics stats;
    opt::TableStatistics a;
    a.name = "a";
    a.rows = 100000;
    a.columns = {{"id", 100000, 0, {}}};
    a.indexes = {{"a_pk", {"id"}, true, true, {}}};
    stats.tables.push_back(a);
    auto b = a;
    b.name = "b";
    b.rows = 1000000;
    b.columns = {{"a_id", 100000, 0, {}}};
    b.indexes.clear();
    stats.tables.push_back(b);
    auto r = opt::optimize(program, &stats);
    check(r.ok(),
          r.diagnostics.empty() ? "no plan" : r.diagnostics.front().message);
    check(r.memo.groups > 1 &&
              r.memo.logicalExpressions > r.logical.program.queries.size(),
          "memo not populated");
    check(!r.rules.empty(), "no transformation rules");
    check(r.best.nodes[r.best.root].total.score() <=
              r.baseline.nodes[r.baseline.root].total.score(),
          "optimized plan costs more");
    check(r.logical.program.queries[0].where == program.queries[0].where,
          "source IR mutated");
    auto text = opt::dumpOptimization(r);
    check(text.find("FilterJoinPushDown") != std::string::npos,
          "filter pushdown trace absent");
    check(text.find("Index Scan") != std::string::npos, "index access absent");
    check(text.find("\"configuration\"") != std::string::npos &&
              text.find("\"statistics\"") != std::string::npos &&
              text.find("\"logical\"") != std::string::npos,
          "report lost provenance/configuration/logical graph");
    check(!r.configuration.shouldStop, "result retained a caller callback");
    auto outer = opt::optimize(
        parse("SELECT a.id FROM a LEFT JOIN b ON a.id=b.a_id WHERE a.id=1;"),
        &stats);
    check(outer.ok(), "outer join not represented");
    for (const auto &rule : outer.rules)
      check(rule.rule != "JoinCommute" && rule.rule != "FilterJoinPushDown",
            "outer join illegally transformed");
    {
      const auto values = opt::optimize(parse("VALUES (1, 'some'), (2, NULL), (3, 'other');"));
      check(values.ok() && values.best.nodes.at(values.best.root).rows == 3,
            "VALUES physical cardinality was not exact");
      check(values.logical.nodes.at(values.logical.root).valueCount == 3 &&
            values.logical.nodes.at(values.logical.root).outputs.size() == 2,
            "VALUES plan lost its row or column shape");
      const auto recursive = parse("WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL "
                                   "SELECT n+1 FROM seq WHERE n<6) SELECT n FROM seq;");
      auto seedNameStats = stats;
      auto unrelated = a;
      unrelated.name = "seq";
      seedNameStats.tables.push_back(unrelated);
      auto result = opt::optimize(recursive, &seedNameStats);
      check(result.ok(), result.diagnostics.empty() ? "recursive plan missing" : result.diagnostics.front().message);
      check(result.statistics.empty(), "working table borrowed statistics from a base table");
      const auto report = opt::dumpOptimization(result);
      check(report.find("Repeat Union") != std::string::npos &&
            report.find("Working Table Scan") != std::string::npos &&
            report.find("\"assumedIterations\":8") != std::string::npos,
            "recursive operator/report lost working table or iteration assumptions");
      for (const auto &node : result.logical.nodes) {
        if (node.kind == opt::RelKind::WorkingTableScan)
          check(node.inputs.empty() && node.workingSeed && node.workingTableOf,
                "working table estimate created a relational cycle");
      }
      auto emptySeed = opt::optimize(parse("WITH RECURSIVE seq(n) AS ((SELECT 1 LIMIT 0) "
                                          "UNION ALL SELECT n+1 FROM seq) SELECT n FROM seq;"));
      check(emptySeed.ok(), emptySeed.diagnostics.empty() ? "empty seed plan absent" : emptySeed.diagnostics.front().message);
      check(emptySeed.best.nodes.at(emptySeed.best.root).rows == 0 &&
            opt::dumpOptimization(emptySeed).find("recursive step is not entered") != std::string::npos,
            "empty recursive seed did not prove a zero-row output");
    }
    {
      const auto compiled = sc::compile(sc::Dialect::SQLServer,
          "SELECT d.id,d.n FROM (VALUES (1,4),(2,8)) AS d(id,n);");
      check(compiled->ok(), "SQL Server derived VALUES did not compile");
      const auto result = opt::optimize(compiled->model);
      check(result.ok() && result.best.nodes.at(result.best.root).rows == 2,
            "SQL Server constructor lost its hard row count");
    }
    auto assoc = opt::optimize(
        parse(
            "SELECT a.id FROM a JOIN b ON a.id=b.a_id JOIN c ON c.id=b.a_id;"),
        &stats);
    check(assoc.ok(), assoc.diagnostics.empty()
                          ? "association failed"
                          : assoc.diagnostics.front().message);
    check(std::any_of(assoc.rules.begin(), assoc.rules.end(),
                      [](const auto &e) { return e.rule == "JoinAssociate"; }),
          "join association absent");
    for (const auto &sql : {
           "SELECT a.id FROM a STRAIGHT_JOIN b ON a.id=b.a_id;",
           "SELECT STRAIGHT_JOIN a.id FROM a JOIN b ON a.id=b.a_id JOIN c ON c.id=b.a_id;"}) {
      auto compiled=sc::compile(sc::Dialect::MySQL,sql);
      check(compiled->ok(),"fixed-order MySQL join did not compile");
      auto fixed=opt::optimize(compiled->model,&stats);
      check(fixed.ok() && std::any_of(fixed.logical.nodes.begin(),fixed.logical.nodes.end(),
              [](const auto &node) { return node.kind==opt::RelKind::Join && node.fixedOrder; }),
            "fixed join order was lost in relational lowering");
      check(std::none_of(fixed.rules.begin(),fixed.rules.end(),
              [](const auto &event) { return event.rule=="JoinCommute" || event.rule=="JoinAssociate"; }),
            "memo reordered an explicitly ordered join");
      check(std::none_of(fixed.best.nodes.begin(),fixed.best.nodes.end(),
              [](const auto &node) { return node.kind==opt::PhysicalKind::HashJoin; }),
            "physical search switched the fixed join build order");
    }
    {
      const auto compiled=sc::compile(sc::Dialect::MySQL,
          R"(SELECT j.x FROM (SELECT '[]' AS doc) d
             LEFT JOIN JSON_TABLE(d.doc,'$[*]' COLUMNS(x INT PATH '$')) j ON 1=0;)");
      check(compiled->ok(),"JSON_TABLE fixture failed compilation");
      const auto result=opt::optimize(compiled->model);
      check(result.ok(),"JSON_TABLE dependent plan missing");
      check(result.statistics.empty(),"JSON table function was looked up as a server table");
      check(result.best.nodes.at(result.best.root).rows==1,"JSON_TABLE LEFT JOIN did not preserve unmatched row");
      const auto report=opt::dumpOptimization(result);
      check(report.find("Table Function Scan")!=std::string::npos &&
            report.find("Correlated Nested Loop")!=std::string::npos,"JSON table relation lost its dependency");
    }
    for (auto clause : {"CROSS APPLY", "OUTER APPLY"}) {
      const auto sql = "SELECT x.id, r.n FROM (SELECT 1 AS id) x " + std::string(clause) +
                       " (SELECT x.id AS n WHERE 1=0) r;";
      auto compiled = sc::compile(sc::Dialect::SQLServer, sql);
      check(compiled->ok(), "APPLY fixture failed compilation");
      auto applied = opt::optimize(compiled->model);
      check(applied.ok(), applied.diagnostics.empty() ? "APPLY plan missing" : applied.diagnostics.front().message);
      check(applied.best.nodes.at(applied.best.root).rows == (std::string(clause)=="CROSS APPLY" ? 0 : 1),
            "APPLY null extension or empty-right cardinality was incorrect");
      check(opt::dumpOptimization(applied).find("Correlated Nested Loop") != std::string::npos,
            "APPLY lost its dependent physical plan");
      check(std::none_of(applied.rules.begin(), applied.rules.end(),
                         [](const auto &rule) { return rule.rule == "JoinCommute"; }),
            "APPLY was reordered as an ordinary join");
    }
    for (auto sql :
         {"SELECT 1;", "SELECT 1 UNION ALL SELECT 2;",
          "SELECT id FROM a INTERSECT SELECT a_id FROM b;",
          "SELECT id FROM a EXCEPT SELECT a_id FROM b;",
          "SELECT COUNT(*) FROM a;", "SELECT DISTINCT id FROM a;",
          "SELECT id FROM a ORDER BY id LIMIT 5;",
          "SELECT (SELECT MAX(id) FROM a);", "INSERT INTO a(id) VALUES(1),(2);",
          "UPDATE a SET id=2 WHERE id=1;", "DELETE FROM a WHERE id=1;"}) {
      auto result = opt::optimize(parse(sql), &stats);
      check(result.ok(), result.diagnostics.empty()
                             ? std::string("no plan: ") + sql
                             : result.diagnostics.front().message);
    }
    for(auto call:{"pg_catalog.sum(id)","\"pg_catalog\".\"sum\"(id)","pg_catalog.count(*)"}) {
      auto aggregate=opt::optimize(parse(std::string("SELECT ")+call+" FROM a;"),&stats);
      check(aggregate.ok(),"qualified builtin aggregate failed");
      check(aggregate.best.nodes.at(aggregate.best.root).rows==1,"qualified aggregate lost single-row cardinality");
      check(std::any_of(aggregate.logical.nodes.begin(),aggregate.logical.nodes.end(),[](const auto& n){return n.kind==opt::RelKind::Aggregate;}),"qualified aggregate lost relational operator");
    }
    auto ordinalOrder=opt::optimize(parse("SELECT id FROM a ORDER BY 1;"),&stats);
    check(ordinalOrder.ok() && opt::dumpOptimization(ordinalOrder).find("required ordering already provided")!=std::string::npos,
          "positional ORDER BY did not reuse index ordering");
    for(auto predicate:{"1=0","NULL=1","NOT(TRUE OR NULL)","TRUE AND FALSE",
                        "COALESCE(NULL, FALSE)", "COALESCE(0, 1) = 1",
                        "NULLIF(1, 1) IS NOT NULL", "NULLIF(3, 4.0) = 8", "NULLIF(TRUE, TRUE)"}) {
      auto constant=opt::optimize(parse(std::string("SELECT id FROM a WHERE ")+predicate+";"),&stats);
      check(constant.ok(),"constant predicate analysis failed");
      check(constant.best.nodes.at(constant.best.root).rows==0,"constant FALSE/UNKNOWN produced rows");
      check(opt::dumpOptimization(constant).find("FilterToEmpty")!=std::string::npos,"constant filter did not create an empty alternative");
      check(std::any_of(constant.advice.begin(),constant.advice.end(),[](const auto &a){return a.kind==opt::AdviceKind::ConstantPredicate;}),"constant filter advice missing");
    }
    {
      const auto sql = "SELECT id FROM a WHERE NULLIF(1, 1) IS NULL";
      const auto folded = opt::optimize(parse(sql), &stats);
      check(folded.ok() && hasPlanRule(folded, "FilterRemoveTrue"), "NULLIF constant equality was not folded");
      sc::NameResolutionContext names{"", "public", sc::Dialect::PostgreSQL};
      names.postgresSearchPathUnknown = true;
      const auto shadowed = sc::compile(sc::Dialect::PostgreSQL, sql, {}, nullptr, names);
      const auto protectedPlan = opt::optimize(shadowed->model, &stats);
      check(shadowed->ok() && protectedPlan.ok() && !hasPlanRule(protectedPlan, "FilterRemoveTrue") &&
            !hasPlanRule(protectedPlan, "FilterToEmpty"), "NULLIF assumed the equality search path");
      const auto mayThrow = opt::optimize(parse("SELECT id FROM a WHERE NULLIF(NULL::int, 1/0) IS NULL"), &stats);
      check(mayThrow.ok() && !hasPlanRule(mayThrow, "FilterRemoveTrue") && !hasPlanRule(mayThrow, "FilterToEmpty"),
            "NULLIF suppressed a potential evaluation error");
    }
    const auto fallback = opt::optimize(parse("SELECT id FROM a WHERE COALESCE(NULL, TRUE);"), &stats);
    check(fallback.ok() && hasPlanRule(fallback, "FilterRemoveTrue"), "constant COALESCE failed to remove true predicate");
    const auto conditional = opt::optimize(parse("SELECT id FROM a WHERE COALESCE(id, 1) = 1;"), &stats);
    check(conditional.ok() && !hasPlanRule(conditional, "FilterRemoveTrue") && !hasPlanRule(conditional, "FilterToEmpty"),
          "COALESCE with a column was treated as a constant");
    auto tautology=opt::optimize(parse("SELECT id FROM a WHERE 1=1;"),&stats);
    check(tautology.ok() && opt::dumpOptimization(tautology).find("FilterRemoveTrue")!=std::string::npos,"tautology was not removed");
    {
      sc::LanguageOptions language;
      language.extension = sc::SqlExtension::OpenGauss;
      const auto checkFold = [&](const char *predicate, const char *wanted, const char *forbidden) {
        const auto parsed = sc::compile(sc::Dialect::PostgreSQL,
            std::string("SELECT id FROM a WHERE ") + predicate, language);
        check(parsed->ok(), "openGauss empty-string predicate did not compile");
        const auto result = opt::optimize(parsed->model, &stats);
        const auto hasRule = [&](std::string_view name) {
          return std::any_of(result.rules.begin(), result.rules.end(),
                             [&](const auto &rule) { return rule.rule == name; });
        };
        check(result.ok() && (!wanted || hasRule(wanted)) && !hasRule(forbidden),
              "openGauss filter rewrite did not follow the selected empty-string mode");
      };
      for (const bool isNull : {true, false}) {
        const auto *predicate = isNull ? "'' IS NULL" : "'' IS NOT NULL";
        const auto *keep = "FilterRemoveTrue";
        const auto *empty = "FilterToEmpty";
        language.openGaussMode.reset();
        checkFold(predicate, nullptr, empty);
        checkFold(predicate, nullptr, keep);
        language.openGaussMode = sc::OpenGaussMode::Oracle;
        checkFold(predicate, isNull ? keep : empty, isNull ? empty : keep);
        for (const auto mode : {sc::OpenGaussMode::MySql, sc::OpenGaussMode::Teradata,
                                sc::OpenGaussMode::PostgreSql}) {
          language.openGaussMode = mode;
          checkFold(predicate, isNull ? empty : keep, isNull ? keep : empty);
        }
      }
    }
    const auto mySqlFile = sc::compile(sc::Dialect::MySQL,
        "SELECT id FROM a WHERE 1 = 1 INTO OUTFILE 'test.csv';");
    check(mySqlFile->ok() && !opt::optimize(mySqlFile->model, &stats).ok(),
          "the local optimizer treated a MySQL file write as a plain SELECT");
    {
      constexpr auto tsql = sc::Dialect::SQLServer;
      sc::ScriptContext session(tsql, nullptr);
      const auto filtered = [&] {
        const auto statement = sc::compile(tsql, "SELECT id FROM a WHERE NULL = NULL;",
                                           {}, &session);
        check(statement->ok(), "SQL Server NULL equality did not compile");
        const auto analysis = opt::optimize(statement->model, &stats);
        check(analysis.ok(), "SQL Server NULL equality did not produce a cost estimate");
        return opt::dumpOptimization(analysis).find("FilterToEmpty") != std::string::npos;
      };
      check(!filtered(), "SQL Server NULL equality was folded before its mode was established");
      const auto set = [&](const std::string &sql) {
        const auto statement = sc::compile(tsql, sql);
        check(statement->ok() && !session.observe(statement->model, statement->model.roots.front()),
              "SQL Server session setting was not tracked");
      };
      set("SET NOCOUNT, ANSI_NULLS ON;");
      check(filtered(), "explicit ANSI_NULLS ON did not permit standard constant folding");
      session.sqlServerBatchBoundary();
      check(filtered(), "GO dropped the SQL Server null equality setting");
      set("SET ANSI_DEFAULTS OFF;");
      check(!filtered(), "SQL Server NULL equality was changed under ANSI_DEFAULTS OFF");
      sc::LanguageOptions server2022;
      server2022.sqlServerMajor = 16;
      const auto legacy = sc::compile(tsql, "SELECT id FROM a WHERE NULL = NULL AND 1 <> NULL;",
                                    server2022, &session);
      check(legacy->ok(), "SQL Server 2022 ANSI_NULLS OFF predicate did not parse");
      const auto reduced = opt::optimize(legacy->model, &stats);
      check(reduced.ok() && opt::dumpOptimization(reduced).find("FilterRemoveTrue") != std::string::npos,
            "SQL Server 2022 ANSI_NULLS OFF should retain all rows for the tested comparisons");
    }
    for (const auto dialect : {sc::Dialect::MySQL, sc::Dialect::PostgreSQL, sc::Dialect::Oracle,
                               sc::Dialect::SQLServer, sc::Dialect::SQLite}) {
      for (const auto *predicate : {"1 = 1 AND 1 = 1", "id > 4 AND 1 = 1 AND 1 = 1"}) {
        const auto sql = std::string("SELECT id FROM a WHERE ") + predicate + ";";
        const auto parsed = sc::compile(dialect, sql);
        check(parsed->ok(), std::string(sc::dialectName(dialect)) + " duplicate true conditions did not compile");
        const auto result = opt::optimize(parsed->model, &stats);
        check(result.ok() && std::any_of(result.advice.begin(), result.advice.end(),
            [](const auto &a) { return a.kind == opt::AdviceKind::ConstantPredicate; }),
            std::string(sc::dialectName(dialect)) + " advice missing for duplicate true conditions: " + sql);
      }
    }
    {
      auto exact = opt::optimize(parse("SELECT 1 WHERE 2 NOT IN(3,NULL);"));
      check(exact.ok() && exact.best.nodes.at(exact.best.root).rows==0 &&
            opt::dumpOptimization(exact).find("FilterToEmpty")!=std::string::npos,
            "NULL-aware exact IN predicate was not reduced");
      auto mixed = opt::optimize(parse(
          "SELECT id FROM a WHERE id>4 AND (CASE WHEN FALSE THEN 0 ELSE 1+2 END) BETWEEN 2 AND 4;"), &stats);
      const auto reduction = std::find_if(mixed.rules.begin(),mixed.rules.end(),[](const auto &rule) {
        return rule.rule=="FilterRemoveTrueConjunct";
      });
      check(mixed.ok() && reduction!=mixed.rules.end() &&
            mixed.logical.nodes.at(reduction->after).rexPredicates.size()==1,
            "true conjunct was not removed independently of the bound filter");
      for (const auto *sql : {"SELECT 1 WHERE 2147483647+1=1;", "SELECT 1 WHERE NULL IN(1,TRUE);",
                              "SELECT 1 WHERE CASE WHEN random()>0 THEN TRUE ELSE FALSE END;"}) {
        const auto unresolved=opt::optimize(parse(sql));
        const auto report=opt::dumpOptimization(unresolved);
        check(unresolved.ok() && report.find("FilterToEmpty")==std::string::npos &&
              report.find("FilterRemoveTrue")==std::string::npos,
              "an overflowing or volatile condition was treated as exact");
      }
    }
    {
      const auto known = sc::compile(sc::Dialect::SQLite, "SELECT 1 WHERE 2 IS TRUE;");
      const auto unresolved = sc::compile(sc::Dialect::SQLite, "SELECT id FROM a WHERE FALSE;");
      check(known->ok() && unresolved->ok(), "SQLite truth predicates did not compile");
      auto rows = opt::optimize(known->model);
      check(rows.ok() && rows.best.nodes.at(rows.best.root).rows == 1 &&
            opt::dumpOptimization(rows).find("FilterRemoveTrue") != std::string::npos,
            "SQLite IS TRUE used equality to integer 1");
      auto unknown = opt::optimize(unresolved->model, &stats);
      check(unknown.ok() && opt::dumpOptimization(unknown).find("FilterToEmpty") == std::string::npos,
            "SQLite optimizer folded a word which may refer to a column");
    }
    opt::PlannerOptions noReduction;noReduction.filterPushdown=false;
    auto unchanged=opt::optimize(parse("SELECT id FROM a WHERE 1=0;"),&stats,noReduction);
    check(unchanged.ok() && opt::dumpOptimization(unchanged).find("FilterToEmpty")==std::string::npos,"disabled filter rules still reduced constants");
    {
      const auto calendarPlan = [&](const char *term) {
        const auto plan = opt::optimize(parse(std::string("SELECT id FROM a WHERE ") + term), &stats);
        check(plan.ok(), "PostgreSQL temporal predicate optimization failed");
        return plan;
      };
      for (const auto *term : {"date_part('dow', DATE '2024-03-03') = 0",
                               "pg_catalog.date_part('isodow', DATE '2024-03-03') = 7",
                               "60 = date_part('doy', DATE '2000-02-29')",
                               "date_part('quarter', DATE '2025-08-01') IS NOT NULL"})
        check(hasPlanRule(calendarPlan(term), "FilterRemoveTrue"), "PostgreSQL calendar proof failed");
      check(hasPlanRule(calendarPlan("date_part('doy', DATE '1900-03-01') = 61"), "FilterToEmpty"),
            "non-leap century folded as leap year");
      for (const auto *term : {"date_part('year', DATE '2023-02-29') = 2023",
                               "date_part('year', NULL::date) IS NOT NULL",
                               "date_part('hour', TIMESTAMPTZ '2023-01-01 12:00:00+00') = 12",
                               "app.date_part('year', DATE '2020-05-01') = 2020"}) {
        const auto result = calendarPlan(term);
        check(!hasPlanRule(result, "FilterRemoveTrue") && !hasPlanRule(result, "FilterToEmpty"),
              "calendar proof crossed input validity, NULL, time zone or scope");
      }
    }
    const auto verifyExtremum = [](const auto &plan) {
      for (const auto *term : {"GREATEST(2,-11,7) >= 7", "-10 > LEAST(-11, -2)", "LEAST(-10,2) < GREATEST(-11,0)",
                               "LEAST(2147483647,2147483646) <> 2147483647", "GREATEST(-7,-2,-2) = -2"})
        check(hasPlanRule(plan(term), "FilterRemoveTrue"), "extremum did not preserve signed comparison");
      for (const auto *term : {"LEAST(4,2) > 2", "GREATEST(3,4) <= 3", "GREATEST(-9,-2) = -9",
                               "LEAST(1,2) = GREATEST(1,2)"})
        check(hasPlanRule(plan(term), "FilterToEmpty"), "unsatisfiable extremum comparison not detected");
      for (const auto *term : {"GREATEST(2,1/0) = 2", "LEAST(1,id) <= 1", "LEAST('x','y') = 1",
                               "LEAST(1,9999999999999999999) = 1", "app.GREATEST(1,2) = 2"}) {
        const auto result = plan(term);
        check(!hasPlanRule(result, "FilterRemoveTrue") && !hasPlanRule(result, "FilterToEmpty"),
              "extremum constant folding discarded an unverified argument");
      }
    };
    auto effects=opt::optimize(parse("SELECT id FROM a WHERE random()>0 AND FALSE;"),&stats);
    check(effects.ok() && opt::dumpOptimization(effects).find("FilterToEmpty")==std::string::npos,"unknown/volatile predicate was removed");
    {
      const auto conditional = [&](const char *predicate) {
        const auto parsed = sc::compile(sc::Dialect::MySQL, std::string("SELECT id FROM a WHERE ") + predicate);
        check(parsed->ok(), "MySQL conditional predicate fixture failed");
        auto result = opt::optimize(parsed->model, &stats);
        check(result.ok(), "MySQL conditional analysis failed");
        return result;
      };
      verifyExtremum(conditional);
      for (const auto *term : {
          "TIMESTAMPADD(month, 1, DATE '2024-01-31') IS NOT NULL",
          "TIMESTAMPADD(month, 1, DATE '2024-01-31') = DATE '2024-02-29'",
          "TIMESTAMPADD(year, -1, DATE '2024-02-29') < TIMESTAMPADD(day, 1, DATE '2023-02-28')",
          "DATE '2000-02-29' <=> TIMESTAMPADD(SQL_TSI_WEEK, -1, DATE '2000-03-07')",
          "DATE '2025-01-01' > DATE '2024-12-31'",
          "DATEDIFF('2024-03-01 00:00:00','2024-02-29 23:59:59') = 1",
          "TIMESTAMPDIFF(day,'2024-02-29 23:59:59','2024-03-01 00:00:00') = 0",
          "TIMESTAMPDIFF(month,'2024-02-29','2024-01-31') = 0",
          "TIMESTAMPDIFF(month,'2024-02-29 01:00:00.000001','2024-03-29 01:00:00') = 0",
          "TIMESTAMPDIFF(SQL_TSI_QUARTER,'2024-07-01','2024-01-02') = -1",
          "TIMESTAMPDIFF(year,'2024-02-29','2025-02-28') = 0",
          "TIMESTAMPDIFF(microsecond,'2024-01-01 00:00:00.000001','2024-01-01') = -1",
          "TIMESTAMPDIFF(week, DATE '2024-02-29', DATE '2024-03-07') IS NOT NULL"})
        check(hasPlanRule(conditional(term), "FilterRemoveTrue"), term);
      check(hasPlanRule(conditional("TIMESTAMPDIFF(second,'2024-01-01 00:00:00.9','2024-01-01') = -1"),
                        "FilterToEmpty"), "MySQL negative fractional second rounded away from zero");
      check(hasPlanRule(conditional("TIMESTAMPADD(day, 1, DATE '1900-02-28') < DATE '1900-03-01'"),
                        "FilterToEmpty"), "MySQL incorrectly treated 1900 as a leap year");
      for (const auto *term : {"TIMESTAMPADD(day, 1, DATE '9999-12-31') IS NOT NULL",
                               "TIMESTAMPADD(day, -1, DATE '1000-01-01') < DATE '1000-01-01'",
                               "DATE '2024-02-31' > DATE '2024-01-01'",
                               "DATE '2024-01-01' = '2024-01-01'",
                               "TIMESTAMPADD(year, id, DATE '2020-01-01') IS NOT NULL",
                               "DATEDIFF(NULL, '2024-01-01') = 1",
                               "DATEDIFF('2023-02-29','2023-03-01') IS NULL",
                               "TIMESTAMPDIFF(day, '0000-00-00', '2024-01-02') = 1",
                               "TIMESTAMPDIFF(second, '2024-01-01 00:00:00.9999999', '2024-01-01') = -1",
                               "TIMESTAMPDIFF(day, '2024-01-01 00:00:00+02:00', '2024-01-01') = 0",
                               "TIMESTAMPDIFF(year, NOW(), '2024-01-01') = 0",
                               "TIMESTAMPDIFF(month, '2024-01-01', id) = 2"}) {
        const auto result = conditional(term);
        check(!hasPlanRule(result, "FilterRemoveTrue") && !hasPlanRule(result, "FilterToEmpty"),
              "MySQL eliminated date expression requiring server evaluation");
      }
      check(hasPlanRule(conditional("GREATEST(1,NULL) IS NULL"), "FilterRemoveTrue"), "MySQL NULL discarded");
      check(hasPlanRule(conditional("LEAST(1,2) IS NULL"), "FilterToEmpty"), "MySQL nonnull LEAST");
      for (const auto *predicate : {"IF(NULL, 1, NULL) IS NULL", "IF(-0.00, NULL, 1) IS NOT NULL",
                                    "IF(0.000000000000000000000000000001, NULL, 2.0) IS NULL",
                                    "IFNULL(NULL, NULL) IS NULL"})
        check(hasPlanRule(conditional(predicate), "FilterRemoveTrue"), "MySQL constant IF did not simplify");
      for (const auto *predicate : {"IFNULL(NULL, 1.20) IS NULL", "IF(-2, 1, NULL) IS NULL"})
        check(hasPlanRule(conditional(predicate), "FilterToEmpty"), "MySQL constant false IF did not simplify");
      for (const auto *guard : {"IF(id, NULL, 1) IS NULL", "IF('x', 1, NULL) IS NULL",
                                "IFNULL(1, 1 / 0) IS NULL", "IF(0, 1e2, NULL) IS NULL"}) {
        const auto plan = conditional(guard);
        check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"),
              "MySQL simplified an unproven branch");
      }
    }
    {
      const auto fallbackPlan = [&](const char *predicate) {
        const auto parsed = sc::compile(sc::Dialect::SQLServer, std::string("SELECT id FROM a WHERE ") + predicate);
        check(parsed->ok(), "T-SQL null replacement fixture failed");
        auto result = opt::optimize(parsed->model, &stats);
        check(result.ok(), "T-SQL null replacement analysis failed");
        return result;
      };
      verifyExtremum(fallbackPlan);
      for (const auto *term : {"EOMONTH('20240331', -1) = DATEFROMPARTS(2024,2,29)",
                               "DATEPART(day,EOMONTH(DATEFROMPARTS(1900,2,1))) = 28",
                               "DATEDIFF(day,DATEFROMPARTS(2000,2,28),DATEFROMPARTS(2000,3,1)) = 2",
                               "DATEADD(mm,1.999,DATEFROMPARTS(2024,1,31)) = DATEFROMPARTS(2024,2,29)",
                               "DATEADD(qq,-1.99,EOMONTH('19000501')) = DATEFROMPARTS(1900,2,28)",
                               "DATEADD(dw,1,DATEFROMPARTS(2024,3,1)) = DATEFROMPARTS(2024,3,2)",
                               "DATEADD(day,3652058,DATEFROMPARTS(1,1,1)) = DATEFROMPARTS(9999,12,31)",
                               "DATEADD(day,-3652058,DATEFROMPARTS(9999,12,31)) = DATEFROMPARTS(1,1,1)",
                               "DATEADD(ns,49,TIMEFROMPARTS(1,2,3,0,7)) = TIMEFROMPARTS(1,2,3,0,7)",
                               "DATEADD(ns,50,TIMEFROMPARTS(1,2,3,0,7)) = TIMEFROMPARTS(1,2,3,1,7)",
                               "DATEADD(ns,-100,TIMEFROMPARTS(0,0,0,0,7)) = TIMEFROMPARTS(23,59,59,9999999,7)",
                               "DATEADD(ss,-30,SMALLDATETIMEFROMPARTS(1900,1,1,0,1)) = SMALLDATETIMEFROMPARTS(1900,1,1,0,1)",
                               "DATEADD(ss,-31,SMALLDATETIMEFROMPARTS(1900,1,1,0,1)) = SMALLDATETIMEFROMPARTS(1900,1,1,0,0)",
                               "DATEADD(day,NULL,DATEFROMPARTS(1,1,1)) IS NULL",
                               "DATEADD(day,1,DATEFROMPARTS(NULL,1,1)) IS NULL",
                               "DATEDIFF(dd,DATEFROMPARTS(2024,3,1),DATEADD(wk,-1,DATEFROMPARTS(2024,3,1))) = -7",
                               "DATETRUNC(isowk,DATEFROMPARTS(1,1,1)) = DATEFROMPARTS(1,1,1)",
                               "DATETRUNC(isoww,DATEFROMPARTS(2024,3,1)) = DATEFROMPARTS(2024,2,26)",
                               "DATETRUNC(qq,EOMONTH('20240801')) = DATEFROMPARTS(2024,7,1)",
                               "DATETRUNC(mcs,TIMEFROMPARTS(23,59,59,9999999,7)) = TIMEFROMPARTS(23,59,59,999999,6)",
                               "DATETRUNC(yy,DATEFROMPARTS(NULL,1,1)) IS NULL",
                               "DATEPART(ns,TIMEFROMPARTS(23,59,59,9999999,7)) = 999999900",
                               "DATEPART(mcs,TIMEFROMPARTS(0,0,0,1234569,7)) = 123456",
                               "DATEPART(ms,DATETIME2FROMPARTS(1900,1,1,2,3,4,56,2)) = 560",
                               "DATEDIFF(ss,DATETIME2FROMPARTS(1999,12,31,23,59,59,9999999,7),"
                               "DATETIME2FROMPARTS(2000,1,1,0,0,0,0,0)) = 1",
                               "DATEDIFF(mi,TIMEFROMPARTS(0,2,0,0,0),TIMEFROMPARTS(0,1,59,999,3)) = -1",
                               "DATEDIFF(hh,TIMEFROMPARTS(0,59,59,999,3),TIMEFROMPARTS(1,0,0,0,0)) = 1",
                               "DATEDIFF_BIG(ns,TIMEFROMPARTS(1,0,0,0,0),TIMEFROMPARTS(1,0,0,1,7)) = 100",
                               "TIMEFROMPARTS(0,0,0,1,1) = TIMEFROMPARTS(0,0,0,10,2)",
                               "TIMEFROMPARTS(0,0,0,1,7) < TIMEFROMPARTS(0,0,0,1,6)",
                               "DATEFROMPARTS(NULL,1,1) IS NULL", "EOMONTH('20240201',NULL) IS NULL",
                               "SMALLDATETIMEFROMPARTS(2079,6,6,23,59) IS NOT NULL",
                               "DATEDIFF(dd, '20000228', '20000301') = 2",
                               "DATEDIFF(yyyy, '20231231', '20240101') = 1",
                               "DATEDIFF_BIG(mm, '20240101', '20231231') = -1",
                               "DATEDIFF(quarter, '20240331', '20240401') = 1",
                               "DATEPART(dayofyear, '20241231') = 366",
                               "DATEDIFF(day, '20240229', '20240229') IS NOT NULL"})
        check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), term);
      check(hasPlanRule(fallbackPlan("DATEDIFF(day, '19000228', '19000301') = 2"), "FilterToEmpty"),
            "T-SQL leap year exception");
      check(hasPlanRule(fallbackPlan("DATEADD(mm,1,DATEFROMPARTS(2024,2,29)) = DATEFROMPARTS(2024,3,31)"),
                        "FilterToEmpty"), "T-SQL does not propagate end-of-month to longer months");
      check(hasPlanRule(fallbackPlan("DATEFROMPARTS(2024,2,28) = EOMONTH('20240201')"), "FilterToEmpty"),
            "T-SQL constructor lost a leap day");
      for (const auto *term : {"DATEFROMPARTS(id,1,1) IS NOT NULL", "EOMONTH('01/02/2024') IS NOT NULL",
                               "DATEFROMPARTS(NULL,1/0,1) IS NULL", "dbo.DATEFROMPARTS(2024,1,1) IS NOT NULL",
                               "DATETIMEFROMPARTS(2000,2,28,0,0,0,1) IS NOT NULL",
                               "DATEPART(dw, '20240229') = 5", "DATEPART(wk, '20240229') = 9",
                               "DATEDIFF(mm, NULL, '20240503') = 3", "DATEPART(yy, '19000229') = 1900",
                               "DATEDIFF(dd, '02/03/2024', '20240203') = 0",
                               "DATEDIFF(ns,TIMEFROMPARTS(0,0,0,0,0),TIMEFROMPARTS(0,0,3,0,0)) > 1",
                               "DATEDIFF_BIG(ns,DATETIME2FROMPARTS(9999,1,1,0,0,0,0,0),"
                               "DATETIME2FROMPARTS(1,1,1,0,0,0,0,0)) < 0",
                               "DATEADD(day,id,DATEFROMPARTS(2024,2,29)) IS NOT NULL",
                               "DATEADD(day,1/0,DATEFROMPARTS(NULL,1,1)) IS NULL",
                               "DATEADD(day,NULL,DATEFROMPARTS(id,1,1)) IS NULL",
                               "DATEADD(ms,1,DATETIMEFROMPARTS(2000,1,1,0,0,0,0)) IS NOT NULL",
                               "DATEADD(mcs,1,TIMEFROMPARTS(0,0,0,0,3)) IS NOT NULL",
                               "DATEADD(day,1,'01/02/2024') IS NOT NULL",
                               "DATETRUNC(week,DATEFROMPARTS(2024,2,29)) IS NOT NULL",
                               "DATETRUNC(day,DATEFROMPARTS(id,1,1)) IS NOT NULL",
                               "DATEPART(ns,TIMEFROMPARTS(id,0,0,0,7)) = 0",
                               "DATEDIFF(second, '19000101', '21000101') > 1",
                               "DATEDIFF_BIG(dd, GETDATE(), '20240229') IS NOT NULL"}) {
        const auto result = fallbackPlan(term);
        check(!hasPlanRule(result, "FilterRemoveTrue") && !hasPlanRule(result, "FilterToEmpty"),
              "T-SQL date predicate erased nulls, ambiguity, session state or errors");
      }
      check(hasPlanRule(fallbackPlan("GREATEST(1,NULL) IS NULL"), "FilterToEmpty"), "T-SQL NULL propagated");
      check(hasPlanRule(fallbackPlan("GREATEST(-9,NULL,2) = 2"), "FilterRemoveTrue"), "T-SQL skipped NULL");
      check(hasPlanRule(fallbackPlan("LEAST(NULL,NULL) IS NULL"), "FilterRemoveTrue"), "all NULL LEAST");
      const auto uncertain = fallbackPlan("LEAST(NULL, 1/0) IS NULL");
      check(!hasPlanRule(uncertain, "FilterRemoveTrue") && !hasPlanRule(uncertain, "FilterToEmpty"),
            "extremum elided a failing expression");
      check(hasPlanRule(fallbackPlan("ISNULL(NULL, 5) IS NULL"), "FilterToEmpty"), "ISNULL constant false");
      check(hasPlanRule(fallbackPlan("ISNULL(NULL, NULL) IS NULL"), "FilterRemoveTrue"), "ISNULL constant true");
      for (auto term : {"CHOOSE(NULL, 1, 2) IS NULL", "CHOOSE(-1, 1, 2) IS NULL",
                        "CHOOSE(2.99, 1, NULL) IS NULL", "CHOOSE(3, 1, 2) IS NULL",
                        "CHOOSE(1.9999999999999999999999999999, 7, NULL) IS NOT NULL"})
        check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), "incorrect CHOOSE index truncation or miss");
      for (auto term : {"CHOOSE(1,7,NULL) IS NULL", "CHOOSE(0,7,8) IS NOT NULL", "CHOOSE(2,7,NULL) IS NOT NULL"})
        check(hasPlanRule(fallbackPlan(term), "FilterToEmpty"), "CHOOSE selected the wrong arm");
      for (const auto *predicate : {"CHOOSE(id, 1, 2) IS NULL", "CHOOSE(1, 1, 1 / 0) IS NULL",
                                    "CHOOSE(0, 1, 'bad') IS NULL", "CHOOSE(2147483648,1,2) IS NULL",
                                    "ISNULL(id, 1) IS NULL", "ISNULL(1, 1 / 0) IS NULL"}) {
        const auto result = fallbackPlan(predicate);
        check(!hasPlanRule(result, "FilterRemoveTrue") && !hasPlanRule(result, "FilterToEmpty"),
              "ISNULL pruned a nonliteral or failing fallback");
      }
    }
    opt::MemoryStatistics oracleStats;auto oracleTable=a;oracleTable.name="A";oracleTable.columns={{"ID",100000,0,{}}};oracleTable.indexes.clear();oracleStats.tables.push_back(oracleTable);
    for (const auto extension : {sc::SqlExtension::None, sc::SqlExtension::Dameng}) {
      const bool dameng = extension == sc::SqlExtension::Dameng;
      sc::LanguageOptions language;
      language.extension = extension;
      const auto fallbackPlan = [&](const char *predicate) {
        const auto parsed = sc::compile(sc::Dialect::Oracle, std::string("SELECT id FROM a WHERE ") + predicate, language);
        check(parsed->ok(), "null fallback optimizer fixture did not bind");
        auto result = opt::optimize(parsed->model, &oracleStats);
        check(result.ok(), "null fallback optimization failed");
        return result;
      };
      for (const auto *term : {"NULLIF(2,2) IS NULL", "COALESCE(NULL,NULL) IS NULL",
                               "NULLIF(-3,0) = -3", "NULLIF(7,NULL) = 7", "COALESCE(NULL,0,2) = 0",
                               "COALESCE(NULL,7,3) > NULLIF(4,5)"})
        check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), "conditional lost a signed or NULL result");
      for (const auto *term : {"NULLIF(1,2) IS NULL", "NULLIF(-1,-1) IS NOT NULL", "COALESCE(NULL,2,1) = 1"})
        check(hasPlanRule(fallbackPlan(term), "FilterToEmpty"), "conditional selected the wrong operand");
      for (const auto *term : {"COALESCE(1,1/0) = 1", "COALESCE(NULL,id) IS NULL", "NULLIF(1,id) = 1",
                               "app.COALESCE(1,2) = 1", "NULLIF('x','X') IS NULL"}) {
        const auto plan = fallbackPlan(term);
        check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"),
              "conditional assumed safe coercion, binding or evaluation");
      }
      verifyExtremum(fallbackPlan);
      check(hasPlanRule(fallbackPlan("LEAST(1,2,3) IS NULL"), "FilterToEmpty"), "nonnull extremum");
      check(hasPlanRule(fallbackPlan("GREATEST(-2,1) IS NOT NULL"), "FilterRemoveTrue"), "signed extremum");
      const auto testNull = fallbackPlan("GREATEST(2,NULL) IS NULL");
      if (!dameng) {
        for (const auto *term : {"TRUNC(DATE '2024-02-29','MONTH') = DATE '2024-02-01'",
                                 "DATE '2024-01-01' = TRUNC(DATE '2024-02-15','Q')",
                                 "TRUNC(DATE '2021-01-01','IW') = DATE '2020-12-28'",
                                 "TRUNC(DATE '2024-01-16','W') = DATE '2024-01-15'",
                                 "ROUND(DATE '2024-06-30','YYYY') < ROUND(DATE '2024-07-01','YYYY')",
                                 "ROUND(TIMESTAMP '2024-02-29 12:00:00') = DATE '2024-03-01'",
                                 "TRUNC(TIMESTAMP '2024-02-29 00:01:29','MI') IS NOT NULL",
                                 "ROUND(-1.25, 1) IS NOT NULL",
                                 "ROUND(-1.005, 2) = -1.01", "TRUNC(-0.32) = 0",
                                 "ROUND(999999999999999999.5) = 1000000000000000000",
                                 "ROUND(-900.12, 1) < TRUNC(-89.99, 1)", "TRUNC(1.234, 2) < 1.231",
                                 "ROUND(999.99, -2) > 999", "CEIL(-0.025) = 0", "FLOOR(-0.025) = -1",
                                 "CEIL(DATE '2025-01-01', 'YEAR') = DATE '2025-01-01'",
                                 "FLOOR(DATE '2024-12-31', 'MM') = DATE '2024-12-01'"})
          check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), "Oracle rounding proof missing");
        check(hasPlanRule(fallbackPlan("ROUND(DATE '2024-01-16','MM') = DATE '2024-01-01'"), "FilterToEmpty"),
              "Oracle month rounded down on day 16");
        for (const auto *term : {"TRUNC(DATE '2024-01-01', 'DY') = DATE '2024-01-01'",
                                 "ROUND(DATE '9999-10-01','YYYY') IS NOT NULL",
                                 "TRUNC(DATE '2024-01-01', '') IS NOT NULL",
                                 "LAST_DAY(DATE '2024-02-01') IS NOT NULL",
                                 "TRUNC(id, 2) IS NOT NULL", "ROUND(NULL) IS NULL", "TRUNC(1 / 0) = 1",
                                 "ROUND(1.25, 1) = NULL", "ROUND(1.25, 1) = '1.3'",
                                 "app.TRUNC(DATE '2024-02-01') IS NOT NULL"}) {
          const auto plan = fallbackPlan(term);
          check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"),
                "Oracle optimizer ignored NLS settings, nulls, overloads or invalid dates");
        }
        const struct { const char *literal; std::int64_t nanos; } durations[] = {
            {"'-1' DAY", -86400000000000LL}, {"'-24' HOUR", -86400000000000LL},
            {"'-1:30' MINUTE TO SECOND", -90000000000LL}, {"'-0.000000001' SECOND(1,9)", -1},
            {"'0' DAY", 0}, {"'0.000000001' SECOND(1,9)", 1}, {"'0.000001' SECOND", 1000},
            {"'24' HOUR", 86400000000000LL}, {"'1 00:00:00.000000001' DAY TO SECOND(9)", 86400000000001LL}};
        for (const auto &a : durations) for (const auto &b : durations) {
          const auto term = std::string("INTERVAL ") + a.literal + " <= INTERVAL " + b.literal;
          const auto plan = fallbackPlan(term.c_str());
          check(hasPlanRule(plan, "FilterRemoveTrue") == (a.nanos <= b.nanos) &&
                hasPlanRule(plan, "FilterToEmpty") == (a.nanos > b.nanos), term);
        }
        for (const auto *term : {"INTERVAL '1' YEAR = INTERVAL '12' MONTH",
                                 "INTERVAL '-1-1' YEAR TO MONTH < INTERVAL '-12' MONTH",
                                 "INTERVAL '999999999' DAY(9) > INTERVAL '999999999' HOUR(9)",
                                 "INTERVAL '2.000000000' SECOND(1,9) IS NOT NULL"})
          check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), term);
        for (const auto *term : {"INTERVAL '0.9999999' SECOND = INTERVAL '1' SECOND",
                                 "INTERVAL '0.000000001' SECOND IS NOT NULL"}) {
          const auto plan = fallbackPlan(term);
          check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"), term);
        }
      }
      if (dameng) {
        const struct { const char *day; int ordinal; } days[] = {
            {"1899-12-31", -1}, {"1900-02-28", 58}, {"1900-03-01", 59},
            {"2000-01-01", 36524}, {"2000-02-29", 36583}, {"2000-03-01", 36584}};
        for (const auto &a : days) for (const auto &b : days) {
          const auto lhs = std::string("DATE '") + a.day + "'";
          const auto rhs = std::string("DATE '") + b.day + "'";
          const auto eq = " = " + std::to_string(a.ordinal - b.ordinal);
          for (const auto &test : {"DATEDIFF(" + lhs + "," + rhs + ")" + eq,
                                   "DATEDIFF(dd," + rhs + "," + lhs + ")" + eq})
            check(hasPlanRule(fallbackPlan(test.c_str()), "FilterRemoveTrue"), test);
        }
        for (const auto *term : {"DATE_PART(DATE '2000-02-29','dayofyear') = 60",
                                 "TIMESTAMPDIFF(quarter,DATE '2024-06-30',DATE '2024-07-01') = 0",
                                 "DATEDIFF(quarter,DATE '2024-06-30',DATE '2024-07-01') = 1",
                                 "TIMESTAMPDIFF(ww,DATE '2024-06-29',DATE '2024-06-30') = 0",
                                 "DATEDIFF(ww,DATE '2024-06-29',DATE '2024-06-30') = 1",
                                 "ADD_MONTHS(DATE '2024-02-29',1) = DATE '2024-03-31'",
                                 "ADD_DAYS(TIMESTAMP '2024-02-28 13:00:00',1) = DATE '2024-02-29'",
                                 "TIMESTAMPDIFF(ms,TIMESTAMP '2023-02-14 12:10:10',TIMESTAMP '2023-02-14 12:09:09.300') = -60700",
                                 "DATE_PART(TIMESTAMP '2023-02-02 13:33:40','second') = 40",
                                 "DATEADD(dd,1,DATE '2024-02-28') = TIMESTAMP '2024-02-29 00:00:00'",
                                 "DATEADD(ss,10,TIME '14:05:47.555') = TIME '14:05:57.555000'",
                                 "DATEADD(us,-1,TIMESTAMP '2000-03-01 00:00:00') = TIMESTAMP '2000-02-29 23:59:59.999999'",
                                 "DATEADD(WW,15,DATE '2023-06-09') IS NOT NULL",
                                 "DATEPART(DY, DATE '2024-02-29') = 60", "DATE_PART(Q, DATE '2024-12-01') = 4",
                                 "DATEDIFF(MM, DATE '2023-12-31', DATE '2024-01-01') = 1",
                                 "BIGDATEDIFF(YY, DATE '2023-12-31', DATE '2024-01-01') = 1",
                                 "DATEPART(YEAR, DATE '2024-01-01') IS NOT NULL"})
          check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), term);
        for (const auto *term : {"DATEDIFF(DAY, NULL, DATE '2024-02-29') = 0",
                                 "DATEADD(day,id,DATE '2020-02-29') IS NOT NULL",
                                 "DATEADD(mm,1,DATE '2024-02-29') IS NOT NULL",
                                 "DATEADD(dd,-1,DATE '1582-10-15') IS NOT NULL",
                                 "DATE_PART(DATE '2024-02-29','weekday') = 5",
                                 "DATEPART(WK, DATE '2023-12-31') = 1",
                                 "DATEDIFF(DAY, '2023-01-01', '2023-01-02') = 1",
                                 "DATEPART(DAY, DATE '1500-01-01') = 1",
                                 "app.DATEPART(id, DATE '2024-02-29') = 29"}) {
          const auto plan = fallbackPlan(term);
          check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"), term);
        }
        check(!hasPlanRule(testNull, "FilterRemoveTrue") && !hasPlanRule(testNull, "FilterToEmpty"),
              "DM extremum assumed a session NULL policy");
        const struct { const char *value; std::int64_t micros; } offsets[] = {
            {"-1 00:00:00", -86400000000LL}, {"-0 00:00:01.005", -1005000},
            {"-0 00:00:00.000001", -1}, {"-0 00:00:00", 0}, {"0 00:00:00", 0},
            {"0 00:00:00.001", 1000}, {"1 02:03:04.5", 93784500000LL}};
        for (const auto &a : offsets) for (const auto &b : offsets) {
          const auto term = std::string("INTERVAL '") + a.value + "' DAY TO SECOND < INTERVAL '" +
                            b.value + "' DAY TO SECOND";
          const auto plan = fallbackPlan(term.c_str());
          check(hasPlanRule(plan, "FilterRemoveTrue") == (a.micros < b.micros) &&
                hasPlanRule(plan, "FilterToEmpty") == (a.micros >= b.micros), term);
        }
        for (const auto *term : {"INTERVAL '-2-1' YEAR TO MONTH < INTERVAL '-2-0' YEAR TO MONTH",
                                 "INTERVAL '999999999 23:59:59.999999' DAY TO SECOND > INTERVAL '1 00:00:00' DAY TO SECOND",
                                 "INTERVAL '0.1000' SECOND(1,2) = INTERVAL '0.1' SECOND",
                                 "INTERVAL '-1' MONTH IS NOT NULL"})
          check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), term);
        for (const auto *term : {"INTERVAL '1' MONTH = INTERVAL '30' DAY",
                                 "INTERVAL '24' HOUR = INTERVAL '1' DAY",
                                 "INTERVAL '0.001' SECOND(2,2) = INTERVAL '0' SECOND",
                                 "INTERVAL '0.0000001' SECOND IS NOT NULL"}) {
          const auto plan = fallbackPlan(term);
          check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"), term);
        }
        // Independently specified microseconds around midnight, including
        // two spellings for the same instant. Exercise all comparison signs.
        const struct { const char *sql; std::int64_t micros; } instants[] = {
            {"TIMESTAMP '2024-02-28 23:59:59.999999'", -1},
            {"DATETIME '2024-02-29 00:00:00'", 0},
            {"TIMESTAMP '2024-02-29 00:00:00.10'", 100000},
            {"DATETIME '2024-02-29 00:00:00.100000'", 100000},
            {"DATETIME '2024-03-01 00:00:00'", 86400000000LL}};
        for (const auto &a : instants) for (const auto &b : instants) {
          const std::pair<const char *,bool> cases[] = {
              {"=", a.micros == b.micros}, {"<>", a.micros != b.micros},
              {"<", a.micros < b.micros}, {">", a.micros > b.micros},
              {"<=", a.micros <= b.micros}, {">=", a.micros >= b.micros}};
          for (const auto &[op, keep] : cases) {
            const auto predicate = std::string(a.sql) + " " + op + " " + b.sql;
            const auto result = fallbackPlan(predicate.c_str());
            check(hasPlanRule(result, "FilterRemoveTrue") == keep &&
                  hasPlanRule(result, "FilterToEmpty") != keep, "DM calendar equivalence: " + predicate);
          }
        }
        for (const auto *term : {"DATE '2024-02-29' < DATE '2024-03-01'",
                                 "TIME '09:00:00.12' = TIME '09:00:00.120000'",
                                 "TIMESTAMP '2024-02-29 12:00:00.000001' > DATETIME '2024-02-29 12:00:00'",
                                 "DATETIME '2024-02-29 12:00:00' IS NOT NULL"})
          check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), std::string("DM temporal proof: ") + term);
        for (const auto *term : {"DATE '2023-12-31' >= DATE '2024-01-01'",
                                 "TIME '12:00:00.001' <> TIME '12:00:00.0010'",
                                 "DATETIME '2024-02-29 23:59:59' <= TIMESTAMP '2024-02-29 00:00:01'",
                                 "DATE '2000-02-29' IS NULL"})
          check(hasPlanRule(fallbackPlan(term), "FilterToEmpty"), std::string("DM temporal order: ") + term);
        for (const auto *term : {"DATE '1582-10-10' = DATE '1582-10-15'",
                                 "DATE '2024-01-01' = TIMESTAMP '2024-01-01 00:00:00'",
                                 "TIME '01:00:00 +01:00' = TIME '00:00:00 +00:00'",
                                 "DATETIME '2024-02-29 00:00:00.000000001' IS NULL",
                                 "CURRENT_TIME IS NULL", "DATE '2024/02/29' IS NOT NULL"}) {
          const auto plan = fallbackPlan(term);
          check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"),
                std::string("unverified DM temporal rewrite: ") + term);
        }
        check(hasPlanRule(fallbackPlan("GREAT(-5,-2) >= -2"), "FilterRemoveTrue"), "DM maximum ordering");
        check(hasPlanRule(fallbackPlan("GREAT(1,3) IS NULL"), "FilterToEmpty"), "DM two-argument maximum");
      } else check(hasPlanRule(testNull, "FilterRemoveTrue"), "Oracle extremum discarded NULL");
      for (const auto *term : {"GREATEST(1,1/0,NULL) IS NULL", "LEAST(NULL,id) IS NULL",
                               "LEAST(1,'bad') IS NULL", "app.GREATEST(2,NULL) IS NULL"}) {
        const auto plan = fallbackPlan(term);
        check(!hasPlanRule(plan, "FilterRemoveTrue") && !hasPlanRule(plan, "FilterToEmpty"),
              "extremum skipped a nonliteral or assumed built-in coercion");
      }
      if (!dameng) {
        for (auto term : {"LNNVL(NULL = 1)", "LNNVL(2 < 1)", "LNNVL(NULL IS NOT NULL)",
                          "LNNVL(1 NOT IN (2,NULL))", "LNNVL(NULL IN (1,2))", "LNNVL(1 IN (2,NULL))"})
          check(hasPlanRule(fallbackPlan(term), "FilterRemoveTrue"), "LNNVL lost false or unknown");
        for (auto term : {"LNNVL(1=1)", "LNNVL(NULL IS NULL)", "LNNVL(1 IN (NULL,1))",
                          "LNNVL(1 NOT IN (2,3))", "NOT LNNVL(NULL = 1)"})
          check(hasPlanRule(fallbackPlan(term), "FilterToEmpty"), "LNNVL accepted a true input");
        for (auto term : {"LNNVL(id=1)", "LNNVL(1 IN (1, 2/0))", "LNNVL('a' = 'A')"}) {
          const auto result = fallbackPlan(term);
          check(!hasPlanRule(result, "FilterToEmpty") && !hasPlanRule(result, "FilterRemoveTrue"),
                "LNNVL removed a non-constant, exceptional or collation-sensitive input");
        }
      }
      check(hasPlanRule(fallbackPlan("NVL(NULL, 7) IS NOT NULL"), "FilterRemoveTrue"),
            "constant NVL did not simplify");
      check(hasPlanRule(fallbackPlan(dameng ? "ISNULL(NULL, 3) IS NULL" : "NVL2(0, NULL, 3) IS NOT NULL"),
                        "FilterToEmpty"), "constant fallback did not reject all rows");
      check(hasPlanRule(fallbackPlan("DECODE(1, 1, 5, 1, NULL) IS NULL"), "FilterToEmpty"),
            "DECODE did not respect the first matching pair");
      check(hasPlanRule(fallbackPlan("DECODE(-1, 2, 3) IS NULL"), "FilterRemoveTrue"),
            "missing DECODE default was not NULL");
      const auto nullMatch = fallbackPlan("DECODE(NULL, NULL, 5, NULL) IS NULL");
      check(hasPlanRule(nullMatch, "FilterToEmpty") == !dameng &&
            !hasPlanRule(nullMatch, "FilterRemoveTrue"), "DECODE NULL match escaped dialect profile");
      for (const char *guard : {"DECODE(id, 1, 2) IS NULL", "DECODE(1, 1, 2, 1 / 0) IS NULL",
                                "NVL(id, 1) IS NULL", "NVL(1, 1 / 0) IS NULL", "NVL('', 'abc') IS NULL"}) {
        const auto result = fallbackPlan(guard);
        check(!hasPlanRule(result, "FilterToEmpty") && !hasPlanRule(result, "FilterRemoveTrue"),
              "unverified null fallback was folded");
      }
    }
    for(auto predicate:{"'' IS NULL","id NOT IN(1,'')"}) {
      auto oracle=sc::compile(sc::Dialect::Oracle,std::string("SELECT id FROM a WHERE ")+predicate+";");check(oracle->ok(),"Oracle null fixture failed");
      auto nulls=opt::optimize(oracle->model,&oracleStats);check(nulls.ok(),"Oracle null analysis failed");
      check(nulls.best.nodes.at(nulls.best.root).rows==(std::string(predicate)=="'' IS NULL"?a.rows:0),"Oracle empty string did not retain NULL semantics");
    }
    {
      sc::LanguageOptions dm;
      dm.extension = sc::SqlExtension::Dameng;
      for (auto predicate : {"'' IS NULL", "'' IS NOT NULL"}) {
        auto parsed = sc::compile(sc::Dialect::Oracle, std::string("SELECT id FROM a WHERE ") + predicate, dm);
        check(parsed->ok(), "Dameng empty string fixture did not bind");
        const auto result = opt::optimize(parsed->model, &oracleStats);
        check(result.ok() && !hasPlanRule(result, "FilterRemoveTrue") && !hasPlanRule(result, "FilterToEmpty"),
              "Dameng empty string was folded without a known compatibility mode");
      }
    }
    auto ordered =
        opt::optimize(parse("SELECT id FROM a ORDER BY id;"), &stats);
    check(ordered.ok(), "ordered trait optimization failed");
    const auto orderedReport = opt::dumpOptimization(ordered);
    check(orderedReport.find("required ordering already provided") !=
                  std::string::npos &&
              orderedReport.find("Index Scan") != std::string::npos,
          "ordering traits did not consider an index with a higher standalone "
          "cost");
    auto selfEqual =
        opt::optimize(parse("SELECT id FROM a WHERE id=id;"), &stats);
    check(selfEqual.ok() &&
              selfEqual.best.nodes[selfEqual.best.root].rows == a.rows,
          "self equality cardinality was treated like two independent columns");
    opt::PlannerOptions smallMemory;
    smallMemory.maxBytes = 65536;
    auto small = opt::optimize(program, &stats, smallMemory);
    check(small.accountedBytes <= 65536,
          "planner space accounting exceeded its cap");
    for (const auto &sql : {"SELECT id AS renamed FROM a ORDER BY renamed;",
                            "SELECT * FROM a ORDER BY id;"}) {
      auto result = opt::optimize(parse(sql), &stats);
      check(result.ok(), "projection ordering failed");
      check(opt::dumpOptimization(result).find(
                "required ordering already provided") != std::string::npos,
            "projection/star alias did not preserve ordering");
    }
    for(const auto &sql:{"SELECT SUM(SUM(id)) OVER() FROM a;",
                         "SELECT ROW_NUMBER() OVER(ORDER BY SUM(id)) FROM a;",
                         "SELECT COUNT(*) OVER() FROM a ORDER BY SUM(id);"}) {
      auto nested=opt::optimize(parse(sql),&stats);
      check(nested.ok(),"aggregate beneath window failed");
      check(std::any_of(nested.logical.nodes.begin(),nested.logical.nodes.end(),
                        [](const auto &n){return n.kind==opt::RelKind::Aggregate;}),
            "query aggregate was hidden by an analytic function/order clause");
      check(nested.best.nodes.at(nested.best.root).rows==1,
            "global aggregate/window cardinality should be one");
    }
    auto analytic=opt::optimize(parse("SELECT SUM(id) OVER() FROM a;"),&stats);
    check(analytic.ok() && analytic.best.nodes.at(analytic.best.root).rows==a.rows,
          "analytic SUM was incorrectly made a global aggregate");
    for(auto predicate:{"TRUE","FALSE"}) {
      auto grouped=opt::optimize(parse(std::string("SELECT 1 FROM a HAVING ")+predicate+";"),&stats);
      check(grouped.ok(),"implicit HAVING group failed");
      check(grouped.best.nodes.at(grouped.best.root).rows==(std::string(predicate)=="TRUE"?1:0),
            "HAVING was discarded or its implicit group was lost");
    }
    auto mysqlHaving=sc::compile(sc::Dialect::MySQL,"SELECT 1 FROM a HAVING TRUE;");
    check(mysqlHaving->ok(),"MySQL row HAVING did not compile");
    auto rowHaving=opt::optimize(mysqlHaving->model,&stats);
    check(rowHaving.ok() && rowHaving.best.nodes.at(rowHaving.best.root).rows==a.rows,
          "MySQL row HAVING was incorrectly changed into a single group");
    auto expressionSort = opt::optimize(
        parse("SELECT SUM(id) AS total FROM a ORDER BY total;"), &stats);
    check(expressionSort.ok(), "computed alias ordering failed");
    {
      opt::MemoryStatistics nullable;
      auto table = a;
      table.rows = 1000;
      table.columns = {{"id", 100, .2, {}}};
      table.indexes.clear();
      nullable.tables.push_back(table);
      auto rows = [&](const std::string &predicate) {
        auto result = opt::optimize(
            parse("SELECT id FROM a WHERE " + predicate + ";"), &nullable);
        check(result.ok(), "NULL selectivity failed");
        return result.best.nodes.at(result.best.root).rows;
      };
      check(std::abs(rows("id<>1") - 792) < .01,
            "inequality included NULL rows");
      check(std::abs(rows("NOT(id=1)") - 792) < .01, "NOT erased UNKNOWN");
      check(rows("NOT NULL") == 0, "NOT NULL produced true rows");
      check(rows("id NOT IN(1,NULL)") == 0, "NOT IN lost NULL list semantics");
      check(std::abs(rows("id IN(1,2)") - 16) < .01,
            "IN non-null fraction failed");
      check(rows("id<>id") == 0, "self inequality produced true rows");
      check(std::abs(rows("id IS DISTINCT FROM NULL")-800)<.01,"DISTINCT NULL lost non-null rows");
      check(std::abs(rows("id IS NOT DISTINCT FROM NULL")-200)<.01,"NOT DISTINCT NULL lost null rows");
      check(rows("id IS DISTINCT FROM id")==0,"self DISTINCT produced true rows");
      check(rows("id IS NOT DISTINCT FROM id")==1000,"self NOT DISTINCT lost null rows");
      check(rows("NOT(id IS DISTINCT FROM id)")==1000,"NOT DISTINCT introduced UNKNOWN");
      check(std::abs(rows("NOT(id IS NULL)") - 800) < .01,
            "IS NULL complement failed");
      std::string chain = "id=1";
      for (int i = 0; i < 600; ++i)
        chain += " OR id=2";
      check(opt::optimize(parse("SELECT id FROM a WHERE " + chain + ";"),
                          &nullable)
                .ok(),
            "deep selectivity did not fall back safely");
    }
    auto projected =
        opt::optimize(parse("SELECT lower(name),COUNT(*) FROM a GROUP BY lower(name);"), &stats);
    check(projected.ok(), "projection advice analysis failed");
    for (const auto &advice : projected.advice)
      check(advice.kind != opt::AdviceKind::StarProjection &&
                advice.kind != opt::AdviceKind::NonSargablePredicate,
            "projection mistaken for filter/star projection");
    auto candidates = opt::optimize(
        parse("SELECT id FROM b WHERE a_id=1 AND amount>2;"), &stats);
    check(candidates.ok() &&
              std::any_of(candidates.advice.begin(), candidates.advice.end(),
                          [](const auto &a) {
                            return a.kind == opt::AdviceKind::IndexCandidate &&
                                   a.title.find("a_id, amount") !=
                                       std::string::npos;
                          }),
          "composite index candidate missing");
    auto disjunction = opt::optimize(
        parse("SELECT id FROM b WHERE a_id=1 OR amount>2;"), &stats);
    check(disjunction.ok(), "OR advice failed");
    for (const auto &advice : disjunction.advice)
      check(advice.kind != opt::AdviceKind::IndexCandidate,
            "OR branches unsafely combined into an index");
    auto indexed = opt::optimize(parse("SELECT id FROM a WHERE id=1;"), &stats);
    for (const auto &advice : indexed.advice)
      check(advice.kind != opt::AdviceKind::IndexCandidate,
            "existing complete key not recognized");
    {
      std::mt19937 random(20261118);
      for (int iteration = 0; iteration < 80; ++iteration) {
        const int count = 1 + random() % 4;
        std::string text = "SELECT a.id FROM a";
        opt::MemoryStatistics fixtures;
        for (int i = 0; i < count; ++i) {
          opt::TableStatistics table;
          table.name = std::string(1, char('a' + i));
          table.rows = random() % 100000;
          table.averageRowBytes = 8 + random() % 1024;
          table.columns = {{"id",
                            double(std::min(100., table.rows)),
                            double(random() % 5) / 10.,
                            {}}};
          if (random() % 2)
            table.indexes = {{table.name + "_id", {"id"}, false, true, {}}};
          fixtures.tables.push_back(table);
          if (i)
            text += " JOIN " + table.name + " ON a.id=" + table.name + ".id";
        }
        text += " WHERE a.id=" + std::to_string(random() % 50);
        if (random() % 2)
          text += " ORDER BY a.id LIMIT " + std::to_string(1 + random() % 100);
        opt::PlannerOptions settings;
        settings.weights = {double(1 + random() % 10),
                            double(1 + random() % 200),
                            double(random() % 10) / 1000.};
        settings.maxRuleMatches = 512;
        auto result = opt::optimize(parse(text), &fixtures, settings);
        check(result.ok(), result.diagnostics.empty()
                               ? "random planner produced no plan"
                               : result.diagnostics[0].message);
        auto bestCost = result.best.nodes.at(result.best.root)
                            .total.score(settings.weights),
             baseCost = result.baseline.nodes.at(result.baseline.root)
                            .total.score(settings.weights);
        check(bestCost <= baseCost + 1e-6,
              "candidate worse than baseline under effective weights");
        std::vector<opt::PlanId> queue{result.best.root};
        std::set<opt::PlanId> seen;
        while (!queue.empty()) {
          auto id = queue.back();
          queue.pop_back();
          check(id > 0 && id < result.best.nodes.size(),
                "bad physical child reference");
          if (!seen.insert(id).second)
            continue;
          const auto &node = result.best.nodes[id];
          check(std::isfinite(node.rows) && node.rows >= 0 &&
                    std::isfinite(node.total.score(settings.weights)),
                "non-finite cost/cardinality");
          queue.insert(queue.end(), node.inputs.begin(), node.inputs.end());
        }
      }
    }
    auto malformed = program;
    malformed.queries.front().rows = {{}};
    malformed.queries.front().rows[0].resize(70000, 1);
    check(!opt::optimize(malformed).ok(),
          "oversized VALUES payload copied without validation");
    opt::PlannerOptions limited;
    limited.maxRuleMatches = 1;
    auto budget = opt::optimize(program, &stats, limited);
    check(budget.ok() && !budget.searchComplete,
          "search limits not reported with a usable baseline");
    opt::PlannerOptions cancelled;
    cancelled.shouldStop = [] { return true; };
    check(!opt::optimize(program, &stats, cancelled).ok(),
          "cancellation ignored");
    opt::MemoryStatistics invalid;
    auto bad = a;
    bad.rows = -1;
    invalid.tables.push_back(bad);
    check(!opt::optimize(program, &invalid).ok(),
          "invalid statistics accepted");
    {
      opt::MemoryStatistics groupedStats;opt::TableStatistics table;
      table.name="a";table.rows=100;table.columns={{"id",10,0,{}}};groupedStats.tables.push_back(table);
      auto grouped=opt::optimize(parse("SELECT id,COUNT(*) FROM a GROUP BY GROUPING SETS ((id),(id),(),());"),&groupedStats);
      check(grouped.ok(),grouped.diagnostics.empty()?"grouping sets no plan":grouped.diagnostics.front().message);
      check(grouped.best.nodes[grouped.best.root].rows==22,"grouping-set duplicates/cardinality lost");
      sc::MemoryCatalog groupingCatalog;
      groupingCatalog.tables.push_back({"", "", "a", {{"id", sc::ValueType::Integer}}});
      const auto distinct = sc::compile(sc::Dialect::PostgreSQL,
          "SELECT id,COUNT(*) FROM a GROUP BY DISTINCT GROUPING SETS ((id),(a.id),(id,id),(),());",
          {}, &groupingCatalog);
      check(distinct->ok(), "GROUP BY DISTINCT fixture failed compilation");
      const auto distinctPlan = opt::optimize(distinct->model, &groupedStats);
      check(distinctPlan.ok() && distinctPlan.best.nodes.at(distinctPlan.best.root).rows == 11,
            "GROUP BY DISTINCT counted redundant grouping sets");
      check(!opt::optimize(parse("SELECT id+1 FROM a GROUP BY DISTINCT GROUPING SETS ((id+1),(id+1));"),
                           &groupedStats).ok(),
            "local planning guessed the identity of unresolved grouping expressions");
      bool aggregateFound=false;
      for(const auto &node:grouped.logical.nodes)if(node.kind==opt::RelKind::Aggregate && !node.distinct) {
        aggregateFound=true;check(node.rexGroupingSets.size()==4,"logical grouping sets missing");
        check(node.rexGroupingSets[2].empty() && node.rexGroupingSets[3].empty(),"empty grouping sets merged");
      }
      check(aggregateFound,"no grouping aggregate");
      for(const auto &node:grouped.best.nodes)check(node.kind!=opt::PhysicalKind::SortAggregate,"arbitrary sets costed as a single sorted aggregate");
      check(opt::dumpOptimization(grouped).find("groupingSets")!=std::string::npos,"grouping sets not serialized");
      auto nullableSubtotal=opt::optimize(parse("SELECT id,COUNT(*) FROM a GROUP BY ROLLUP(id) HAVING id IS NULL;"),&groupedStats);
      check(nullableSubtotal.ok(),"subtotal HAVING not costed");
      check(nullableSubtotal.best.nodes[nullableSubtotal.best.root].rows>0,"base NULL fraction incorrectly eliminates subtotal rows");
      groupedStats.tables[0].rows=0;groupedStats.tables[0].columns[0].distinct=0;
      auto empty=opt::optimize(parse("SELECT COUNT(*) FROM a GROUP BY CUBE(id);"),&groupedStats);
      check(empty.ok(),empty.diagnostics.empty()?"empty cube no plan":empty.diagnostics.front().message);
      check(empty.best.nodes[empty.best.root].rows==1,"empty cube grand total missing");
      auto duplicateTotals=opt::optimize(parse("SELECT DISTINCT COUNT(*) FROM a GROUP BY GROUPING SETS ((),());"),&groupedStats);
      check(duplicateTotals.ok(),"duplicate totals not planned");
      bool distinctRemains=false;for(const auto &node:duplicateTotals.logical.nodes)if(node.kind==opt::RelKind::Aggregate && node.distinct)distinctRemains=true;
      check(distinctRemains,"DISTINCT over duplicate grand totals lost");
      for(const auto &rule:duplicateTotals.rules)check(rule.rule!="HepDistinctRemove","duplicate totals incorrectly proved unique");
      auto malformed=parse("SELECT id FROM a GROUP BY ROLLUP(id);");malformed.queries[0].groupingSets[0][0]=0;
      check(!opt::optimize(malformed).ok(),"invalid grouping reference accepted");
      malformed=parse("SELECT COUNT(*) FROM a GROUP BY GROUPING SETS(());");malformed.queries[0].groupingSets.resize(257);
      check(!opt::optimize(malformed).ok(),"grouping budget ignored");
    }
    transitiveJoinPredicates();
    typedUnionProjection();
    branchUnionExtrema();
    auto unsupported = opt::optimize(parse("CREATE TABLE t(id INTEGER);"));
    check(!unsupported.ok(), "DDL incorrectly given query cost");
    const auto assigning = sc::compile(sc::Dialect::SQLServer, "SELECT @state = 7;");
    check(assigning->ok() && !opt::optimize(assigning->model).ok(), "variable assignment planned as a read query");
    const auto sequence = sc::compile(sc::Dialect::MariaDB, "SELECT NEXT VALUE FOR invoice_seq;");
    check(sequence->ok() && !opt::optimize(sequence->model).ok(),
          "MariaDB sequence advancement was accepted for local replanning");
    phase5RexAndMultiDialectTests();
    phase6aRexSimplificationTests();
    phase6bPhysicalAndAdviceTests();
    phase10OptimizerUpgradesTests();
    phase18UnificationDistributionAndUnnestingTests();
    std::cout << "PASS optimizer: relational lowering, memo, rules, costs, "
                 "indexes, barriers, resource limits\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL optimizer: " << e.what() << '\n';
    return 1;
  }
}
