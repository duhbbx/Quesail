#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_dialect_tables.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "quesail/sql/optimizer/ir_flat_render.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

sc::ColumnDefinition makeCol(std::string name, sc::ValueType vt,
                            std::shared_ptr<const sc::SqlType> st, bool nonNull) {
  sc::ColumnDefinition c;
  c.name = std::move(name);
  c.type = vt;
  c.sqlType = std::move(st);
  c.nonNullKnown = nonNull;
  return c;
}

sc::MemoryCatalog makeMultiTableCatalog() {
  sc::MemoryCatalog cat;
  sc::SqlType i64Val;
  i64Val.family = sc::TypeFamily::Integer;
  i64Val.nullability = sc::Nullability::NotNull;
  i64Val.bits = 64;
  i64Val.unsignedInteger = false;
  auto i64 = std::make_shared<sc::SqlType>(i64Val);
  sc::SqlType strVal;
  strVal.family = sc::TypeFamily::VarCharacter;
  auto str = std::make_shared<sc::SqlType>(strVal);

  sc::TableDefinition users;
  users.database = "app"; users.schema = "public"; users.name = "users";
  users.kind = sc::ObjectKind::Table; users.complete = true; users.arityKnown = true;
  users.columns = {
      makeCol("id", sc::ValueType::Integer, i64, true),
      makeCol("dept_id", sc::ValueType::Integer, i64, false),
      makeCol("name", sc::ValueType::String, str, false),
  };

  sc::TableDefinition depts;
  depts.database = "app"; depts.schema = "public"; depts.name = "depts";
  depts.kind = sc::ObjectKind::Table; depts.complete = true; depts.arityKnown = true;
  depts.columns = {
      makeCol("id", sc::ValueType::Integer, i64, true),
      makeCol("title", sc::ValueType::String, str, false),
  };

  sc::TableDefinition orders;
  orders.database = "app"; orders.schema = "public"; orders.name = "orders";
  orders.kind = sc::ObjectKind::Table; orders.complete = true; orders.arityKnown = true;
  orders.columns = {
      makeCol("id", sc::ValueType::Integer, i64, true),
      makeCol("user_id", sc::ValueType::Integer, i64, true),
      makeCol("amount", sc::ValueType::Integer, i64, true),
  };

  cat.tables.push_back(std::move(users));
  cat.tables.push_back(std::move(depts));
  cat.tables.push_back(std::move(orders));
  return cat;
}

void testDialectSpecAndPolicySync() {
  const auto families = opt::registeredDialectFamilies();
  check(!families.empty() && families.size() >= 10,
        "DialectSpec registry must expose at least 10 dialect families");

  const auto &pg = opt::dialectSpecFor({sc::Dialect::PostgreSQL, sc::SqlExtension::None});
  const auto &my = opt::dialectSpecFor({sc::Dialect::MySQL, sc::SqlExtension::None});
  const auto &dm = opt::dialectSpecFor({sc::Dialect::Oracle, sc::SqlExtension::Dameng});
  const auto &ms = opt::dialectSpecFor({sc::Dialect::SQLServer, sc::SqlExtension::None});

  check(pg.exceptKeyword == "EXCEPT" && dm.exceptKeyword == "MINUS",
        "Dameng/Oracle DialectSpec must emit MINUS while PG emits EXCEPT");
  check(my.concatUsesFunction && ms.concatUsesFunction && !pg.concatUsesFunction,
        "Concat capability mismatch in DialectSpec");
  check(my.mapCastType("VARCHAR(20)") == "CHAR(20)" &&
            dm.mapCastType("VARCHAR(20)") == "VARCHAR2(20)" &&
            ms.mapCastType("TEXT") == "NVARCHAR(MAX)",
        "DialectSpec CAST target type mapping mismatch");
  check(dm.mapScalarFunction("CHAR_LENGTH") == "LENGTH" &&
            ms.mapScalarFunction("CHAR_LENGTH") == "LEN" &&
            my.mapScalarFunction("NVL") == "COALESCE",
        "DialectSpec scalar function mapping mismatch");

  const auto polDm = opt::optimizerDialectPolicy({sc::Dialect::Oracle, sc::SqlExtension::Dameng});
  check(polDm.engineFamily == "dameng" && !polDm.supportsAsOnDerivedTable &&
            polDm.pagination == opt::PlanPaginationStyle::OffsetFetch,
        "optimizerDialectPolicy must mirror DialectSpec");
  check(&sc::dialectSpecFor({sc::Dialect::Oracle, sc::SqlExtension::Dameng}) ==
            &opt::dialectSpecFor({sc::Dialect::Oracle, sc::SqlExtension::Dameng}),
        "frontend and optimizer dialectSpecFor must share the exact same single source of truth");
}

void testHashConsedRexAndEquivalence() {
  // 1. Hash-consing deduplication
  opt::RexArena arena;
  opt::RexNode colA; colA.kind = opt::RexKind::InputRef; colA.inputOrdinal = 0;
  opt::RexNode colB; colB.kind = opt::RexKind::InputRef; colB.inputOrdinal = 1;
  const opt::RexId a1 = arena.add(colA);
  const opt::RexId a2 = arena.add(colA);
  check(a1 == a2 && arena.dedupHits() >= 1,
        "RexArena hash-consing must return identical RexId and track dedupHits");

  const opt::RexId b1 = arena.add(colB);
  const opt::RexId lit10 = opt::makeIntNode(arena, 10);
  const opt::RexId lit20 = opt::makeIntNode(arena, 20);
  const opt::RexId lit25 = opt::makeIntNode(arena, 25);

  // 2. Equivalence class closure: a = b AND b = 10 -> derives a = 10
  {
    opt::RexSimplifyContext ctx;
    const opt::RexId eqAB = opt::makeBinaryNode(arena, "=", a1, b1);
    const opt::RexId eqB10 = opt::makeBinaryNode(arena, "=", b1, lit10);
    const auto res = opt::deriveEquivalentPredicates(arena, {eqAB, eqB10}, ctx);
    check(!res.contradiction && !res.derivedPredicates.empty() &&
              res.constantBindings.count(0) == 1 && res.constantBindings.at(0) == lit10,
          "Equivalence closure must propagate b = 10 to a = 10 across a = b");
  }

  // 3. Inequality bound propagation: a = b AND b > 20 -> derives a > 20
  {
    opt::RexSimplifyContext ctx;
    const opt::RexId eqAB = opt::makeBinaryNode(arena, "=", a1, b1);
    const opt::RexId gtB20 = opt::makeBinaryNode(arena, ">", b1, lit20);
    const auto res = opt::deriveEquivalentPredicates(arena, {eqAB, gtB20}, ctx);
    check(!res.contradiction && !res.derivedPredicates.empty(),
          "Equivalence closure must propagate b > 20 to a > 20");
    const auto push = opt::extractPushableJoinPredicates(arena, {eqAB, gtB20}, 1, ctx);
    check(!push.first.empty() && !push.second.empty(),
          "extractPushableJoinPredicates must push derived bounds to both join inputs");
  }

  // 4. Transitive constant contradiction: a = b AND a = 10 AND b = 25 -> contradiction
  {
    opt::RexSimplifyContext ctx;
    const opt::RexId eqAB = opt::makeBinaryNode(arena, "=", a1, b1);
    const opt::RexId eqA10 = opt::makeBinaryNode(arena, "=", a1, lit10);
    const opt::RexId eqB25 = opt::makeBinaryNode(arena, "=", b1, lit25);
    const auto res = opt::deriveEquivalentPredicates(arena, {eqAB, eqA10, eqB25}, ctx);
    check(res.contradiction,
          "Equivalence closure must detect contradiction for a = b AND a = 10 AND b = 25");
  }

  // 5. Rex-First buildLogicalPlan immediately populates rexPredicates
  const auto cat = makeMultiTableCatalog();
  const auto comp = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT u.id FROM public.users u WHERE u.id > 5;",
      {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
  check(comp && comp->ok(), "Rex-First compile fixture failed");
  const opt::LogicalPlan lp = opt::buildLogicalPlan(comp->model);
  bool sawRexPred = false;
  for (const auto &n : lp.nodes) {
    if (n.kind == opt::RelKind::Filter && !n.rexPredicates.empty())
      sawRexPred = true;
  }
  check(sawRexPred && lp.rex.size() > 0,
        "buildLogicalPlan must eagerly populate RexArena and Filter rexPredicates");
}

void testMultiBlockRelToSql() {
  const auto cat = makeMultiTableCatalog();
  opt::IrQueryConversionOptions opts;
  opts.conversion.catalog = &cat;
  opts.conversion.names = {"app", "public", sc::Dialect::PostgreSQL};

  // 1. 3-table JOIN chain flattened (no FROM (SELECT wrappers)
  const auto joinRes = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::MySQL, sc::SqlExtension::None},
      "SELECT u.id, d.title, o.amount "
      "FROM public.users u "
      "INNER JOIN public.depts d ON u.dept_id = d.id "
      "LEFT JOIN public.orders o ON u.id = o.user_id "
      "WHERE o.amount > 10 AND o.amount > 2;",
      opts);
  check(joinRes.usedIrPipeline && joinRes.conversion.ok(),
        "3-table JOIN IR conversion failed: " + joinRes.fallbackReason);
  check(joinRes.conversion.sql.find("LEFT JOIN") != std::string::npos &&
            joinRes.conversion.sql.find("> 2") == std::string::npos &&
            joinRes.conversion.sql.find("FROM (SELECT") == std::string::npos,
        "3-table JOIN must render flat multi-join SQL with > 2 eliminated: " + joinRes.conversion.sql);

  // 2. CTE WITH ... AS
  const auto cteRes = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::MySQL, sc::SqlExtension::None},
      "WITH active_users AS (SELECT u.id, u.name FROM public.users u WHERE u.id > 0) "
      "SELECT a.id, COALESCE(a.name, 'x') AS nm FROM active_users a;",
      opts);
  check(cteRes.usedIrPipeline && cteRes.conversion.ok(),
        "CTE PG -> MySQL IR conversion failed: " + cteRes.fallbackReason);
  check(cteRes.conversion.sql.find("WITH ") != std::string::npos &&
            cteRes.conversion.sql.find("active_users") != std::string::npos,
        "Multi-block RelToSql must emit WITH CTE clause: " + cteRes.conversion.sql);

  // 3. EXCEPT -> Dameng MINUS
  const auto setRes = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::Oracle, sc::SqlExtension::Dameng},
      "SELECT u.id FROM public.users u EXCEPT SELECT o.user_id FROM public.orders o;",
      opts);
  check(setRes.usedIrPipeline && setRes.conversion.ok(),
        "EXCEPT -> Dameng MINUS conversion failed: " + setRes.fallbackReason);
  check(setRes.conversion.sql.find(" MINUS ") != std::string::npos,
        "Dameng RelToSql must lower EXCEPT to MINUS: " + setRes.conversion.sql);
}

void testQueryGraphEarlyCutoff() {
  opt::SqlQueryGraph graph;
  const std::string uri = "file:///test_query_graph.sql";
  graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uri, "SELECT id FROM t WHERE id > 10 AND id > 2;");

  const auto diags1 = graph.diagnostics(uri);
  const auto st1 = graph.stats();
  check(st1.cstRecomputes == 1 && st1.lintRecomputes == 1,
        "Initial query graph evaluation must compute CST and Lint once");

  // Consecutive whitespace + comment-only edits must BOTH trigger CST Early Cutoff without rerunning Lint/compile
  graph.setDocumentText(uri, "  -- harmless comment\nSELECT  id\nFROM t WHERE id > 10 AND id > 2; /* ok */ ");
  const auto diags2 = graph.diagnostics(uri);
  const auto st2 = graph.stats();
  check(st2.cstEarlyCutoffs >= 1 && st2.lintRecomputes == 1 && diags2.size() == diags1.size(),
        "First comment/whitespace edit must trigger Early Cutoff without rerunning compile/lint");

  graph.setDocumentText(uri, "\n  -- second comment\nSELECT id   FROM t   WHERE id > 10   AND id > 2;\n");
  const auto diags2b = graph.diagnostics(uri);
  const auto st2b = graph.stats();
  check(st2b.cstEarlyCutoffs >= 2 && st2b.lintRecomputes == 1 && diags2b.size() == diags1.size(),
        "Second consecutive comment/whitespace edit must also trigger Early Cutoff");

  // Real semantic edit must invalidate Early Cutoff and trigger recomputation
  graph.setDocumentText(uri, "SELECT id FROM t WHERE id > 10 AND id < 2;");
  const auto diags3 = graph.diagnostics(uri);
  const auto st3 = graph.stats();
  check(st3.cstRecomputes >= 2 && st3.lintRecomputes >= 2 && !diags3.empty(),
        "Semantic SQL change must recompute CST and detect contradictory WHERE predicate");
}

void testProceduralFlowRexConstantCondition() {
  // 1. Constant propagated condition `v := 0; IF v > 5` and literal `IF 1 = 0`
  const std::string plProc =
      "CREATE OR REPLACE FUNCTION proc_const(p_flag INT) RETURNS INT LANGUAGE plpgsql AS $$\n"
      "DECLARE\n"
      "  v_num INT := 0;\n"
      "  v_res INT := 1;\n"
      "BEGIN\n"
      "  IF v_num > 5 THEN\n"
      "    v_res := 99;\n"
      "  END IF;\n"
      "  IF p_flag > 0 THEN\n"
      "    v_res := p_flag;\n"
      "  END IF;\n"
      "  RETURN v_res;\n"
      "END;\n"
      "$$;";
  const auto diags = opt::analyzeProceduralSql(sc::Dialect::PostgreSQL, plProc);
  bool sawConstCond = false;
  bool sawUnreach = false;
  int constCount = 0;
  for (const auto &d : diags) {
    if (d.ruleId == "lint.proc_constant_condition") {
      sawConstCond = true;
      ++constCount;
    }
    if (d.ruleId == "lint.proc_unreachable_code") {
      sawUnreach = true;
    }
  }
  check(sawConstCond && constCount == 1 && sawUnreach,
        "Procedural Rex CFG must flag constant IF (v_num > 5) once with unreachable THEN without false-positiving on p_flag > 0");
}

void testLspQueryGraphEarlyCutoff() {
  quesail::sql::lsp::SqlLspServer server;
  server.handleMessage(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///lsp_qg.sql","languageId":"sql","version":1,"text":"SELECT id FROM t WHERE id > 10 AND id > 2;"}}})");
  server.handleMessage(
      R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":"file:///lsp_qg.sql","version":2},"contentChanges":[{"text":"-- ws edit\nSELECT  id FROM t WHERE id > 10 AND id > 2;"}]}})");
  const auto st = server.queryGraphStats();
  check(st.cstEarlyCutoffs >= 1 && st.lintEarlyCutoffs >= 1,
        "SqlLspServer must route document analysis through SqlQueryGraph Early Cutoff");
}

void testHepJoinEquivalencePushdown() {
  const auto cat = makeMultiTableCatalog();
  const auto comp = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT u.id, o.amount FROM public.users u INNER JOIN public.orders o "
      "ON u.id = o.user_id AND o.user_id > 10;",
      {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
  check(comp && comp->ok(), "Join equivalence pushdown compile fixture failed");
  opt::PlannerOptions opts;
  opts.heuristic.enabled = true;
  opts.heuristic.rules = {opt::HepRule::RexSimplify};
  const auto res = opt::optimize(comp->model, nullptr, opts);
  check(res.ok(), "Join equivalence optimize failed");
  bool sawPushedFilter = false;
  for (const auto &n : res.logical.nodes) {
    if (n.kind == opt::RelKind::Filter && !n.rexPredicates.empty() && n.inputs.size() == 1 &&
        res.logical.nodes[n.inputs[0]].kind == opt::RelKind::Scan) {
      sawPushedFilter = true;
      break;
    }
  }
  check(sawPushedFilter,
        "HepRule::RexSimplify must push derived equivalence predicates down onto JOIN Scan inputs");
}

class VecCursor final : public opt::RelationCursor {
  std::vector<opt::LocalRow> rows_;
  std::vector<std::size_t> cols_;
  std::size_t idx_ = 0;
public:
  VecCursor(std::vector<opt::LocalRow> rows, std::vector<std::size_t> cols)
      : rows_(std::move(rows)), cols_(std::move(cols)) {}
  std::optional<opt::LocalRow> next() override {
    if (idx_ >= rows_.size()) return std::nullopt;
    const auto &src = rows_[idx_++];
    opt::LocalRow out;
    out.reserve(cols_.size());
    for (const std::size_t c : cols_) out.push_back(src.at(c));
    return out;
  }
};

struct SimpleUsersProvider final : opt::RelationProvider {
  std::vector<opt::LocalRow> rows;
  std::unique_ptr<opt::RelationCursor> open(const opt::RelationScanRequest &req) override {
    if (req.table.name == "users")
      return std::make_unique<VecCursor>(rows, req.columns);
    return nullptr;
  }
};

void testInterpreterRexKeys() {
  sc::MemoryCatalog cat;
  sc::SqlType i64Val;
  i64Val.family = sc::TypeFamily::Integer;
  i64Val.nullability = sc::Nullability::NotNull;
  i64Val.bits = 64;
  i64Val.unsignedInteger = false;
  auto i64 = std::make_shared<sc::SqlType>(i64Val);
  sc::TableDefinition users;
  users.database = "app"; users.schema = "public"; users.name = "users";
  users.kind = sc::ObjectKind::Table; users.complete = true; users.arityKnown = true;
  users.columns = {
      makeCol("id", sc::ValueType::Integer, i64, true),
      makeCol("age", sc::ValueType::Integer, i64, true),
  };
  cat.tables.push_back(std::move(users));

  SimpleUsersProvider data;
  data.rows = {
      {std::int64_t{1}, std::int64_t{15}},
      {std::int64_t{2}, std::int64_t{25}},
      {std::int64_t{3}, std::int64_t{30}},
  };
  const auto comp = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT u.id, u.age, u.age + 1 FROM public.users u WHERE u.age > 20 ORDER BY u.age DESC;",
      {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
  check(comp && comp->ok(), "Interpreter rexKeys fixture compile failed");
  const auto out = opt::interpretWithRelations(comp->model, data, {});
  check(out.ok(), std::string("Interpreter rexKeys failed: ") +
                      (out.diagnostics.empty() ? "unknown" : out.diagnostics.front().message));
  check(out.rows.size() == 2 &&
            std::get<std::int64_t>(out.rows[0][0]) == 3 &&
            std::get<std::int64_t>(out.rows[0][2]) == 31 &&
            std::get<std::int64_t>(out.rows[1][0]) == 2 &&
            std::get<std::int64_t>(out.rows[1][2]) == 26,
        "Interpreter rexKeys Project/Sort evaluation mismatch");
}

sc::MemoryCatalog makeSubqueryCatalog() {
  sc::MemoryCatalog cat;
  sc::SqlType i64NotNull;
  i64NotNull.family = sc::TypeFamily::Integer;
  i64NotNull.nullability = sc::Nullability::NotNull;
  i64NotNull.bits = 64;
  i64NotNull.unsignedInteger = false;
  auto i64 = std::make_shared<sc::SqlType>(i64NotNull);

  sc::TableDefinition users;
  users.database = "app"; users.schema = "public"; users.name = "users";
  users.kind = sc::ObjectKind::Table; users.complete = true; users.arityKnown = true;
  users.columns = {
      makeCol("id", sc::ValueType::Integer, i64, true),
      makeCol("age", sc::ValueType::Integer, i64, true),
  };

  sc::TableDefinition orders;
  orders.database = "app"; orders.schema = "public"; orders.name = "orders";
  orders.kind = sc::ObjectKind::Table; orders.complete = true; orders.arityKnown = true;
  orders.columns = {
      makeCol("id", sc::ValueType::Integer, i64, true),
      makeCol("user_id", sc::ValueType::Integer, i64, true),
      makeCol("amount", sc::ValueType::Integer, i64, true),
  };

  cat.tables.push_back(std::move(users));
  cat.tables.push_back(std::move(orders));
  return cat;
}

struct UsersOrdersProvider final : opt::RelationProvider {
  std::vector<opt::LocalRow> usersRows;
  std::vector<opt::LocalRow> ordersRows;
  std::unique_ptr<opt::RelationCursor> open(const opt::RelationScanRequest &req) override {
    if (req.table.name == "users")
      return std::make_unique<VecCursor>(usersRows, req.columns);
    if (req.table.name == "orders")
      return std::make_unique<VecCursor>(ordersRows, req.columns);
    return nullptr;
  }
};

void testPlanSqlSingleTrackRexOnly() {
  const auto cat = makeSubqueryCatalog();
  const auto comp = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT u.id, u.age FROM public.users u WHERE u.age > 10 GROUP BY u.id, u.age ORDER BY u.age DESC;",
      {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
  check(comp && comp->ok(), "plan_sql single-track compile fixture failed");
  opt::LogicalPlan lp = opt::buildLogicalPlan(comp->model);
  for (std::size_t i = 1; i < lp.nodes.size(); ++i) {
    const auto &n = lp.nodes[i];
    if (n.kind == opt::RelKind::Filter)
      check(!n.rexPredicates.empty(), "Filter node must carry Rex predicates");
    if (n.kind == opt::RelKind::Aggregate || n.kind == opt::RelKind::Project ||
        n.kind == opt::RelKind::Sort)
      check(!n.rexKeys.empty(), "Aggregate/Project/Sort node must carry Rex keys");
  }
  const auto rendered = opt::generatePlanSql(lp, lp.root);
  check(rendered.ok() &&
            rendered.sql.find("WHERE") != std::string::npos &&
            rendered.sql.find("GROUP BY") != std::string::npos &&
            rendered.sql.find("ORDER BY") != std::string::npos,
        "plan_sql must render single-track Rex-only Filter/Aggregate/Project/Sort plans");
}

void testDeclarativeRelRuleEngine() {
  auto reg = opt::defaultDeclarativeRelRules();
  check(reg.rules().size() >= 5 && reg.isEnabled("DeclarativeFilterMerge"),
        "Default declarative RelRuleRegistry must register built-in rules");
  check(reg.setEnabled("DeclarativeFilterMerge", false) &&
            !reg.isEnabled("DeclarativeFilterMerge"),
        "RelRuleRegistry setEnabled toggle failed");
  check(reg.setEnabled("DeclarativeFilterMerge", true) &&
            reg.isEnabled("DeclarativeFilterMerge"),
        "RelRuleRegistry re-enable toggle failed");

  // 1. DeclarativeFilterMerge on stacked pure-Rex Filter(Filter(Scan))
  {
    opt::LogicalPlan lp;
    lp.nodes.emplace_back();
    opt::ColumnRef col{1, 0, "age"};
    opt::RelNode scan;
    scan.kind = opt::RelKind::Scan;
    scan.query = 1;
    scan.outputs = {col};
    lp.nodes.push_back(scan);
    const opt::RelId scanId = 1;

    opt::RexNode colRef; colRef.kind = opt::RexKind::InputRef; colRef.inputOrdinal = 0; colRef.column = col;
    const opt::RexId c0 = lp.rex.intern(colRef);
    const opt::RexId p1 = opt::makeBinaryNode(lp.rex, ">", c0, opt::makeIntNode(lp.rex, 10));
    const opt::RexId p2 = opt::makeBinaryNode(lp.rex, "<", c0, opt::makeIntNode(lp.rex, 50));

    opt::RelNode f1;
    f1.kind = opt::RelKind::Filter; f1.query = 1; f1.inputs = {scanId}; f1.outputs = {col}; f1.rexPredicates = {p1};
    lp.nodes.push_back(f1);
    const opt::RelId f1Id = 2;

    opt::RelNode f2;
    f2.kind = opt::RelKind::Filter; f2.query = 1; f2.inputs = {f1Id}; f2.outputs = {col}; f2.rexPredicates = {p2};
    lp.nodes.push_back(f2);
    const opt::RelId f2Id = 3;

    opt::RelRuleContext rctx{lp, {}, 128};
    const auto res = reg.runFixedPoint(rctx, f2Id, 4);
    check(res.totalHits >= 1 &&
              lp.nodes[res.root].kind == opt::RelKind::Filter &&
              lp.nodes[res.root].inputs.size() == 1 &&
              lp.nodes[res.root].inputs[0] == scanId &&
              lp.nodes[res.root].rexPredicates.size() == 2,
          "DeclarativeFilterMerge must collapse stacked pure-Rex filters into one Filter(Scan)");
    bool sawStats = false;
    for (const auto &st : res.stats) {
      if (st.name == "DeclarativeFilterMerge" && st.attempts >= 1 && st.hits >= 1)
        sawStats = true;
    }
    check(sawStats, "RelRuleRegistry must record attempts and hits statistics");
  }

  // 2. DeclarativeMarkJoinToSemiOrAnti 3-level pattern Project(Filter(mark, MarkJoin(L, R)))
  {
    opt::LogicalPlan lp;
    lp.nodes.emplace_back();
    opt::ColumnRef idCol{1, 0, "id"};
    opt::ColumnRef markCol{1, 1, "quesail_mark_1"};
    opt::RelNode left; left.kind = opt::RelKind::Scan; left.query = 1; left.outputs = {idCol};
    opt::RelNode right; right.kind = opt::RelKind::Scan; right.query = 2; right.outputs = {{2, 0, "user_id"}};
    lp.nodes.push_back(left);  // 1
    lp.nodes.push_back(right); // 2

    opt::RelNode mj;
    mj.kind = opt::RelKind::MarkJoin; mj.query = 1; mj.inputs = {1, 2}; mj.outputs = {idCol, markCol}; mj.distinct = false;
    lp.nodes.push_back(mj); // 3

    opt::RexNode mRef; mRef.kind = opt::RexKind::InputRef; mRef.inputOrdinal = 1; mRef.column = markCol;
    const opt::RexId mr = lp.rex.intern(mRef);
    opt::RelNode flt;
    flt.kind = opt::RelKind::Filter; flt.query = 1; flt.inputs = {3}; flt.outputs = {idCol, markCol}; flt.rexPredicates = {mr};
    lp.nodes.push_back(flt); // 4

    opt::RexNode idRef; idRef.kind = opt::RexKind::InputRef; idRef.inputOrdinal = 0; idRef.column = idCol;
    const opt::RexId ir = lp.rex.intern(idRef);
    opt::RelNode proj;
    proj.kind = opt::RelKind::Project; proj.query = 1; proj.inputs = {4}; proj.outputs = {idCol}; proj.rexKeys = {ir};
    lp.nodes.push_back(proj); // 5

    opt::RelRuleContext rctx{lp, {}, 128};
    const auto res = reg.runFixedPoint(rctx, 5, 4);
    check(res.totalHits >= 1 &&
              lp.nodes[res.root].kind == opt::RelKind::SemiJoin &&
              lp.nodes[res.root].outputs.size() == 1,
          "DeclarativeMarkJoinToSemiOrAnti must collapse Project(Filter(mark, MarkJoin)) to SemiJoin");
  }
}

void testMarkJoinOrSubqueryDecorrelation() {
  const auto cat = makeSubqueryCatalog();
  UsersOrdersProvider data;
  data.usersRows = {
      {std::int64_t{1}, std::int64_t{20}}, // has order
      {std::int64_t{2}, std::int64_t{30}}, // no order, age > 25
      {std::int64_t{3}, std::int64_t{20}}, // no order, age <= 25
  };
  data.ordersRows = {
      {std::int64_t{10}, std::int64_t{1}, std::int64_t{100}},
  };

  auto checkOrCase = [&](const std::string &sql, const char *label) {
    const auto comp = sc::compile(
        sc::Dialect::PostgreSQL, sql, {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
    check(comp && comp->ok(), std::string(label) + " compile failed");

    opt::PlannerOptions opts;
    opts.heuristic.enabled = true;
    opts.heuristic.rules = {opt::HepRule::DecorrelateOrSubquery};
    const auto res = opt::optimize(comp->model, nullptr, opts);
    check(res.ok(), std::string(label) + " optimize failed");
    bool sawMarkRule = false, sawMarkRel = false, sawMarkPhys = false;
    for (const auto &ev : res.rules)
      if (ev.rule == "HepDecorrelateOrSubquery") sawMarkRule = true;
    for (const auto &n : res.logical.nodes)
      if (n.kind == opt::RelKind::MarkJoin) sawMarkRel = true;
    for (const auto &p : res.best.nodes)
      if (p.kind == opt::PhysicalKind::NestedLoopMarkJoin || p.kind == opt::PhysicalKind::HashMarkJoin)
        sawMarkPhys = true;
    check(sawMarkRule && sawMarkRel && sawMarkPhys,
          std::string(label) + " must produce MarkJoin logical & physical operators");

    const auto rendered = opt::generatePlanSql(res.logical, res.heuristicRoot);
    check(rendered.ok(), std::string(label) + " generatePlanSql failed: " +
                             (rendered.diagnostics.empty() ? "" : rendered.diagnostics.front().message));

    const auto out = opt::interpretWithRelations(comp->model, data, {});
    check(out.ok() && out.rows.size() == 2 &&
              std::get<std::int64_t>(out.rows[0][0]) == 1 &&
              std::get<std::int64_t>(out.rows[1][0]) == 2,
          std::string(label) + " interpreter row mismatch");
  };

  checkOrCase(
      "SELECT u.id FROM public.users u WHERE u.age > 25 OR EXISTS (SELECT 1 FROM public.orders o WHERE o.user_id = u.id) ORDER BY u.id;",
      "OR EXISTS MarkJoin");
  checkOrCase(
      "SELECT u.id FROM public.users u WHERE u.age > 25 OR u.id IN (SELECT o.user_id FROM public.orders o) ORDER BY u.id;",
      "OR IN MarkJoin");
}

void testUnnestScalarProjection() {
  const auto cat = makeSubqueryCatalog();
  UsersOrdersProvider data;
  data.usersRows = {
      {std::int64_t{1}, std::int64_t{20}}, // orders: 100, 250 -> MAX=250, COUNT=2
      {std::int64_t{2}, std::int64_t{30}}, // no orders -> MAX=NULL, COUNT=0
  };
  data.ordersRows = {
      {std::int64_t{10}, std::int64_t{1}, std::int64_t{100}},
      {std::int64_t{11}, std::int64_t{1}, std::int64_t{250}},
  };

  // MAX scalar projection -> LEFT JOIN aggregate, NULL for unmatched user 2
  {
    const auto comp = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT u.id, (SELECT MAX(o.amount) FROM public.orders o WHERE o.user_id = u.id) AS max_amt FROM public.users u ORDER BY u.id;",
        {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
    check(comp && comp->ok(), "MAX scalar projection compile failed");
    opt::PlannerOptions opts;
    opts.heuristic.enabled = true;
    opts.heuristic.rules = {opt::HepRule::UnnestScalarProjection};
    const auto res = opt::optimize(comp->model, nullptr, opts);
    check(res.ok(), "MAX scalar projection optimize failed");
    bool sawRule = false, sawLeftJoin = false;
    for (const auto &ev : res.rules)
      if (ev.rule == "HepUnnestScalarProjection") sawRule = true;
    for (const auto &n : res.logical.nodes)
      if (n.kind == opt::RelKind::Join && n.join == sc::JoinKind::Left) sawLeftJoin = true;
    check(sawRule && sawLeftJoin,
          "HepUnnestScalarProjection must rewrite scalar MAX subquery to LEFT JOIN");
    check(opt::generatePlanSql(res.logical, res.heuristicRoot).ok(),
          "Unnested MAX scalar projection generatePlanSql failed");
    const auto flat = opt::renderMultiBlockRelSql(
        res.logical, res.heuristicRoot, {sc::Dialect::PostgreSQL, sc::SqlExtension::None});
    check(flat.ok() &&
              flat.sql.find("LEFT JOIN") != std::string::npos &&
              flat.sql.find("GROUP BY") != std::string::npos &&
              flat.sql.find("MAX(") != std::string::npos &&
              flat.sql.find("sub1") != std::string::npos &&
              flat.sql.find("\"u\".\"user_id\"") == std::string::npos,
          "renderMultiBlockRelSql must emit clean flat LEFT JOIN SQL for MAX scalar unnest: " + flat.sql);
    const auto flatComp = sc::compile(
        sc::Dialect::PostgreSQL, flat.sql, {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
    check(flatComp && flatComp->ok(),
          "Rendered flat MAX scalar unnest SQL failed to compile: " + flat.sql);
    const auto flatOut = opt::interpretWithRelations(flatComp->model, data, {});
    check(flatOut.ok() && flatOut.rows.size() == 2 &&
              std::get<std::int64_t>(flatOut.rows[0][1]) == 250 &&
              std::holds_alternative<std::monostate>(flatOut.rows[1][1]),
          "Rendered flat MAX scalar unnest SQL row mismatch: " + flat.sql);
    const auto out = opt::interpretWithRelations(comp->model, data, {});
    check(out.ok() && out.rows.size() == 2 &&
              std::get<std::int64_t>(out.rows[0][1]) == 250 &&
              std::holds_alternative<std::monostate>(out.rows[1][1]),
          "Scalar MAX projection must yield 250 for user 1 and NULL for user 2");
  }

  // COUNT(*) scalar projection -> LEFT JOIN aggregate + CASE WHEN IS NULL THEN 0
  {
    const auto comp = sc::compile(
        sc::Dialect::PostgreSQL,
        "SELECT u.id, (SELECT COUNT(*) FROM public.orders o WHERE o.user_id = u.id) AS order_cnt FROM public.users u ORDER BY u.id;",
        {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
    check(comp && comp->ok(), "COUNT(*) scalar projection compile failed");
    opt::PlannerOptions opts;
    opts.heuristic.enabled = true;
    opts.heuristic.rules = {opt::HepRule::UnnestScalarProjection};
    const auto res = opt::optimize(comp->model, nullptr, opts);
    check(res.ok(), "COUNT(*) scalar projection optimize failed");
    bool sawRule = false, sawLeftJoin = false;
    for (const auto &ev : res.rules)
      if (ev.rule == "HepUnnestScalarProjection") sawRule = true;
    for (const auto &n : res.logical.nodes)
      if (n.kind == opt::RelKind::Join && n.join == sc::JoinKind::Left) sawLeftJoin = true;
    check(sawRule && sawLeftJoin,
          "HepUnnestScalarProjection must rewrite scalar COUNT(*) subquery to LEFT JOIN");
    check(opt::generatePlanSql(res.logical, res.heuristicRoot).ok(),
          "Unnested COUNT(*) scalar projection generatePlanSql failed");
    const auto flat = opt::renderMultiBlockRelSql(
        res.logical, res.heuristicRoot, {sc::Dialect::PostgreSQL, sc::SqlExtension::None});
    check(flat.ok() &&
              flat.sql.find("LEFT JOIN") != std::string::npos &&
              flat.sql.find("GROUP BY") != std::string::npos &&
              flat.sql.find("COUNT(*)") != std::string::npos &&
              flat.sql.find("CASE WHEN") != std::string::npos &&
              flat.sql.find("sub1") != std::string::npos,
          "renderMultiBlockRelSql must emit clean flat LEFT JOIN SQL for COUNT(*) scalar unnest: " + flat.sql);
    const auto flatComp = sc::compile(
        sc::Dialect::PostgreSQL, flat.sql, {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
    check(flatComp && flatComp->ok(),
          "Rendered flat COUNT(*) scalar unnest SQL failed to compile: " + flat.sql);
    const auto flatOut = opt::interpretWithRelations(flatComp->model, data, {});
    check(flatOut.ok() && flatOut.rows.size() == 2 &&
              std::get<std::int64_t>(flatOut.rows[0][1]) == 2 &&
              std::get<std::int64_t>(flatOut.rows[1][1]) == 0,
          "Rendered flat COUNT(*) scalar unnest SQL row mismatch: " + flat.sql);
    const auto out = opt::interpretWithRelations(comp->model, data, {});
    check(out.ok() && out.rows.size() == 2 &&
              std::get<std::int64_t>(out.rows[0][1]) == 2 &&
              std::get<std::int64_t>(out.rows[1][1]) == 0,
          "Scalar COUNT(*) projection must yield 2 for user 1 and 0 (not NULL) for user 2");
  }
}

void testOptimizerRewriteQuickFix() {
  const auto cat = makeSubqueryCatalog();
  const std::string sql =
      "SELECT u.id, (SELECT MAX(o.amount) FROM public.orders o WHERE o.user_id = u.id) AS max_amt FROM public.users u;";
  const sc::NameResolutionContext ns{"app", "public", sc::Dialect::PostgreSQL};
  const auto comp = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat, ns);
  check(comp && comp->ok(), "QSQL049 quick-fix compile fixture failed");
  const auto diags = opt::lintSql(sc::Dialect::PostgreSQL, sql, *comp, &cat, ns);
  bool sawRewriteFix = false;
  for (const auto &d : diags) {
    if (d.ruleId == "lint.optimizer_rewrite_available" && !d.quickFixes.empty() &&
        !d.quickFixes.front().edits.empty()) {
      const auto &repl = d.quickFixes.front().edits.front().replacement;
      if (repl.find("LEFT JOIN") != std::string::npos) {
        check(repl.find("GROUP BY") != std::string::npos &&
                  repl.find("MAX(") != std::string::npos &&
                  repl.find("sub1") != std::string::npos &&
                  repl.find("\"r1\"") == std::string::npos &&
                  repl.find("FROM (SELECT") == std::string::npos,
              "QSQL049 quick-fix should emit clean flat RelToSql LEFT JOIN rewrite: " + repl);
        const auto recomp = sc::compile(sc::Dialect::PostgreSQL, repl, {}, &cat, ns);
        check(recomp && recomp->ok(),
              "QSQL049 quick-fix replacement SQL failed to re-compile: " + repl);
        sawRewriteFix = true;
      }
    }
  }
  check(sawRewriteFix,
        "lintSql must emit QSQL049 lint.optimizer_rewrite_available with compilable LEFT JOIN QuickFix");
}

void testUnifiedIrRelRenderer() {
  const auto cat = makeMultiTableCatalog();
  const auto comp = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT u.id, u.name FROM public.users u WHERE u.id > 5 ORDER BY u.id LIMIT 10;",
      {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
  check(comp && comp->ok(), "unified IR renderer compile fixture failed");
  const opt::LogicalPlan lp = opt::buildLogicalPlan(comp->model);
  const sc::DialectProfile pg{sc::Dialect::PostgreSQL, sc::SqlExtension::None};
  const auto flat = opt::renderFlatSingleBlockSql(lp, lp.root, pg);
  const auto multi = opt::renderMultiBlockRelSql(lp, lp.root, pg);
  check(flat.ok() && multi.ok() && flat.sql == multi.sql,
        "renderFlatSingleBlockSql must delegate identically to renderMultiBlockRelSql");
}

void testHepLiveDeclarativeRelRules() {
  const auto cat = makeSubqueryCatalog();
  const auto comp = sc::compile(
      sc::Dialect::PostgreSQL,
      "SELECT u.id FROM (SELECT u2.id FROM public.users u2 LIMIT 10) u LIMIT 5;",
      {}, &cat, {"app", "public", sc::Dialect::PostgreSQL});
  check(comp && comp->ok(), "live declarative Hep rule compile fixture failed");
  opt::PlannerOptions opts;
  opts.heuristic.enabled = true;
  opts.heuristic.rules = {opt::HepRule::DeclarativeRules};
  const auto res = opt::optimize(comp->model, nullptr, opts);
  check(res.ok(), "optimize with HepRule::DeclarativeRules failed");
  bool sawDecl = false;
  for (const auto &ev : res.rules) {
    if (ev.rule == "HepDeclarativeRules")
      sawDecl = true;
  }
  check(sawDecl, "HepRule::DeclarativeRules must fire DeclarativeLimitMerge inside optimize()");

  const auto &shared = opt::sharedDeclarativeRelRules();
  check(shared.find("DeclarativeFilterMerge") != nullptr &&
            shared.find("DeclarativeLimitMerge") != nullptr &&
            shared.find("DeclarativeProjectRemoveIdentity") != nullptr &&
            shared.find("DeclarativeMarkJoinToSemiOrAnti") != nullptr,
        "sharedDeclarativeRelRules must expose all built-in declarative rules");
}

void testDialectSpecExtendedCapabilities() {
  const auto &pg = sc::dialectSpecFor({sc::Dialect::PostgreSQL, sc::SqlExtension::None});
  const auto &mysql = sc::dialectSpecFor({sc::Dialect::MySQL, sc::SqlExtension::None});
  const auto &oracle = sc::dialectSpecFor({sc::Dialect::Oracle, sc::SqlExtension::None});
  const auto &dameng = sc::dialectSpecFor({sc::Dialect::Oracle, sc::SqlExtension::Dameng});
  const auto &sqlite = sc::dialectSpecFor({sc::Dialect::SQLite, sc::SqlExtension::None});
  const auto &mssql = sc::dialectSpecFor({sc::Dialect::SQLServer, sc::SqlExtension::None});
  const auto &duck = sc::dialectSpecFor({sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb});
  const auto &ch = sc::dialectSpecFor({sc::Dialect::MySQL, sc::SqlExtension::ClickHouse});

  check(pg.quoteIdentifier("a\"b") == "\"a\"\"b\"", "PG quoteIdentifier escaping mismatch");
  check(mysql.quoteIdentifier("a`b") == "`a``b`", "MySQL quoteIdentifier escaping mismatch");
  check(mssql.quoteIdentifier("a]b") == "[a]]b]", "SQL Server quoteIdentifier escaping mismatch");
  check(pg.supportsReturning && pg.supportsIlike && pg.supportsDistinctOn && pg.supportsLateral &&
            pg.nullsSortHighByDefault,
        "PG extended DialectSpec flags mismatch");
  check(!mysql.supportsReturning && !mysql.supportsFullOuterJoin && !mysql.supportsIlike &&
            mysql.supportsLateral && !mysql.nullsSortHighByDefault,
        "MySQL extended DialectSpec flags mismatch");
  check(oracle.supportsReturning && dameng.supportsReturning && oracle.nullsSortHighByDefault &&
            oracle.supportsFullOuterJoin,
        "Oracle/Dameng extended DialectSpec flags mismatch");
  check(sqlite.supportsReturning && !sqlite.supportsLateral && !sqlite.nullsSortHighByDefault,
        "SQLite extended DialectSpec flags mismatch");
  check(!mssql.supportsLateral && mssql.supportsFullOuterJoin && !mssql.nullsSortHighByDefault,
        "SQL Server extended DialectSpec flags mismatch");
  check(duck.supportsQualify && duck.supportsIlike && ch.supportsQualify && ch.supportsIlike,
        "DuckDB/ClickHouse extended DialectSpec flags mismatch");
}

void testIsolatedSqlQueryGraphs() {
  opt::SqlQueryGraph g1({64});
  opt::SqlQueryGraph g2({64});
  const std::string uri = "editor://tab-1";
  g1.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  g2.setDocumentDialect(uri, sc::Dialect::MySQL);
  g1.setDocumentText(uri, "SELECT 1;");
  g2.setDocumentText(uri, "SELECT 2;");
  (void)g1.diagnostics(uri);
  (void)g2.diagnostics(uri);
  // Comment-only edit on g1 triggers Early Cutoff without affecting g2.
  g1.setDocumentText(uri, "/* comment */ SELECT 1;");
  (void)g1.diagnostics(uri);
  check(g1.stats().cstEarlyCutoffs == 1 && g2.stats().cstEarlyCutoffs == 0 &&
            g1.stats().cstRecomputes == 1 && g2.stats().cstRecomputes == 1,
        "Independent SqlQueryGraph instances must maintain isolated Early Cutoff state");
}

void testCompletionCstBackboneAndTrace() {
  sc::MemoryCatalog cat = makeSubqueryCatalog();
  sc::TableDefinition vOrders;
  vOrders.database = "app";
  vOrders.schema = "public";
  vOrders.name = "v_customer_orders";
  vOrders.columns = {
      {"order_count", sc::ValueType::Integer, std::make_shared<sc::SqlType>(sc::SqlType{sc::TypeFamily::Integer})},
      {"lifetime_total", sc::ValueType::Decimal, std::make_shared<sc::SqlType>(sc::SqlType{sc::TypeFamily::Decimal})},
  };
  cat.tables.push_back(vOrders);
  sc::NameResolutionContext ns{"app", "public", sc::Dialect::PostgreSQL};

  // 1. Multi-line Dameng routine ORDER BY li -> suggests lifetime_total via CST/ScopeResolver backbone
  sc::CompletionOptions dmOpts;
  dmOpts.language.extension = sc::SqlExtension::Dameng;
  dmOpts.enableTrace = true;
  const std::string dmProc =
      "CREATE OR REPLACE PROCEDURE public.usp_top(p_top IN INT)\n"
      "AS\n"
      "BEGIN\n"
      "  SELECT\n"
      "    order_count, lifetime_total\n"
      "  FROM public.v_customer_orders\n"
      "  ORDER BY li\n"
      "END;\n";
  const std::size_t dmCaret = dmProc.find("ORDER BY li") + 11;
  const auto dmRes = sc::completeSql(sc::Dialect::Oracle, dmProc, dmCaret, &cat, ns, dmOpts);
  bool sawLifetime = false;
  for (const auto &it : dmRes.items) {
    if (it.label == "lifetime_total" || it.label == "LIFETIME_TOTAL")
      sawLifetime = true;
  }
  check(sawLifetime, "Multi-line Dameng routine completion must suggest lifetime_total");

  // 2. JOIN ... ON completion runs cleanly through modular completion_cst_providers.cpp
  sc::CompletionOptions pgOpts;
  pgOpts.enableTrace = true;
  const std::string joinSql = "SELECT u.id FROM public.users u LEFT JOIN public.orders o ON ";
  const auto joinRes = sc::completeSql(sc::Dialect::PostgreSQL, joinSql, joinSql.size(), &cat, ns, pgOpts);
  bool sawJoinHint = false;
  for (const auto &it : joinRes.items) {
    if (it.label.find("user_id") != std::string::npos && it.label.find('=') != std::string::npos)
      sawJoinHint = true;
  }
  check(sawJoinHint, "JOIN ON completion must emit unified join condition via completion_cst_providers");
}

void testCompletionDialectTablesAndTypeScoring() {
  auto hasKw = [](const std::vector<sc::DialectCapabilityKeyword> &kws, std::string_view target) {
    for (const auto &k : kws)
      if (k.keyword == target) return true;
    return false;
  };
  const auto pgKws = sc::dialectCapabilityKeywords({sc::Dialect::PostgreSQL, sc::SqlExtension::None});
  const auto myKws = sc::dialectCapabilityKeywords({sc::Dialect::MySQL, sc::SqlExtension::None});
  const auto dmKws = sc::dialectCapabilityKeywords({sc::Dialect::Oracle, sc::SqlExtension::Dameng});
  const auto duckKws = sc::dialectCapabilityKeywords({sc::Dialect::PostgreSQL, sc::SqlExtension::DuckDb});
  const auto chKws = sc::dialectCapabilityKeywords({sc::Dialect::MySQL, sc::SqlExtension::ClickHouse});

  check(hasKw(pgKws, "RETURNING") && hasKw(pgKws, "ILIKE") && hasKw(pgKws, "DISTINCT ON") &&
            hasKw(pgKws, "EXCEPT"),
        "PG capability keywords missing expected entries");
  check(!hasKw(myKws, "FULL OUTER JOIN") && !hasKw(myKws, "RETURNING"),
        "MySQL capability keywords should omit FULL OUTER JOIN and RETURNING");
  check(hasKw(dmKws, "MINUS") && hasKw(dmKws, "RETURNING"),
        "Dameng capability keywords should include MINUS and RETURNING");
  check(hasKw(duckKws, "QUALIFY") && hasKw(duckKws, "ILIKE") &&
            hasKw(chKws, "QUALIFY") && hasKw(chKws, "ILIKE"),
        "DuckDB/ClickHouse capability keywords should include QUALIFY and ILIKE");

  const int exactFam = sc::scoreExpectedTypeCompatibility(
      sc::ValueType::Integer, sc::TypeFamily::Integer,
      sc::ValueType::Integer, sc::TypeFamily::Integer, true);
  const int wideNum = sc::scoreExpectedTypeCompatibility(
      sc::ValueType::Integer, sc::TypeFamily::Integer,
      sc::ValueType::Decimal, sc::TypeFamily::Decimal, true);
  const int tempCompat = sc::scoreExpectedTypeCompatibility(
      sc::ValueType::String, sc::TypeFamily::Date,
      sc::ValueType::String, sc::TypeFamily::Timestamp, true);
  const int mismatch = sc::scoreExpectedTypeCompatibility(
      sc::ValueType::Integer, sc::TypeFamily::Integer,
      sc::ValueType::String, sc::TypeFamily::String, true);
  check(exactFam > wideNum && wideNum > 0 && tempCompat > 0 && mismatch == 0,
        "scoreExpectedTypeCompatibility ranking invariant violated");

  check(sc::quoteWithDialectSpec({sc::Dialect::PostgreSQL, sc::SqlExtension::None}, "a\"b") == "\"a\"\"b\"" &&
            sc::quoteWithDialectSpec({sc::Dialect::MySQL, sc::SqlExtension::None}, "a`b") == "`a``b`" &&
            sc::quoteWithDialectSpec({sc::Dialect::SQLServer, sc::SqlExtension::None}, "a]b") == "[a]]b]",
        "quoteWithDialectSpec escaping mismatch");
}

void testQueryGraphScriptContextCachedCstAndWorkspaceRev() {
  using namespace quesail::sql::optimizer;
  using namespace quesail::sql::compiler;
  SqlQueryGraph graph;
  LintOptions lintOpts;
  lintOpts.enabled = true;
  LanguageOptions lang;
  NameResolutionContext names;
  const std::string proc1 =
      "CREATE OR REPLACE PROCEDURE p_demo() LANGUAGE plpgsql AS $$ "
      "DECLARE v_unused INT := 1; BEGIN SELECT 1; END; $$;";
  const auto r1 = graph.analyzeScriptContext(
      "doc://proc.sql", proc1, Dialect::PostgreSQL, lang, nullptr, 1, names,
      lintOpts, /*procedural=*/true, /*runScriptContext=*/true, true);
  check(!r1.usedEarlyCutoff, "initial script context analysis should miss");
  check(graph.cachedCst("doc://proc.sql", proc1, Dialect::PostgreSQL, lang) != nullptr,
        "cachedCst should return green CST on exact match");
  check(graph.cachedCst("doc://proc.sql", proc1 + " ", Dialect::PostgreSQL, lang) == nullptr,
        "cachedCst should reject mismatched text");

  // Formatting/comment-only edit must hit Early Cutoff!
  const std::string proc2 =
      "-- leading comment\nCREATE OR REPLACE PROCEDURE p_demo() LANGUAGE plpgsql AS $$ "
      "DECLARE  v_unused   INT := 1;  BEGIN  SELECT   1;  END; $$;";
  const auto statsBefore = graph.stats();
  const auto r2 = graph.analyzeScriptContext(
      "doc://proc.sql", proc2, Dialect::PostgreSQL, lang, nullptr, 1, names,
      lintOpts, true, true, true);
  check(r2.usedEarlyCutoff, "comment/whitespace edit in script context should hit Early Cutoff");
  check(graph.stats().compileRecomputes == statsBefore.compileRecomputes,
        "Early Cutoff must not increment compileRecomputes");

  // Bumping workspace revision must invalidate cached script context!
  graph.bumpWorkspaceRevision();
  const auto r3 = graph.analyzeScriptContext(
      "doc://proc.sql", proc2, Dialect::PostgreSQL, lang, nullptr, 1, names,
      lintOpts, true, true, true);
  check(!r3.usedEarlyCutoff, "bumpWorkspaceRevision must invalidate cached script analysis");

  // Catalog-less mode must also participate in Early Cutoff!
  const std::string q1 = "SELECT * FROM users;";
  const auto qRes1 = graph.analyzeScriptContext(
      "doc://q.sql", q1, Dialect::PostgreSQL, lang, nullptr, 0, names,
      lintOpts, false, false, true);
  check(!qRes1.usedEarlyCutoff, "initial catalog-less analysis should miss");
  const auto qRes2 = graph.analyzeScriptContext(
      "doc://q.sql", "SELECT  *   FROM  users; -- comment", Dialect::PostgreSQL, lang,
      nullptr, 0, names, lintOpts, false, false, true);
  check(qRes2.usedEarlyCutoff, "catalog-less whitespace edit should hit Early Cutoff");
}

void testRelToSqlNoInfiniteRecursionOnUnsupportedOperator() {
  using namespace quesail::sql::optimizer;
  using namespace quesail::sql::compiler;
  LanguageOptions lang;
  lang.calciteExtensions = true;
  const std::string unpivotSql =
      "SELECT u.* FROM (VALUES (1,2,3,4)) s(q1,v1,q2,v2) "
      "UNPIVOT ((total,units) FOR (label,period) IN ((q1,v1),(q2,v2))) u";
  auto comp = compile(Dialect::PostgreSQL, unpivotSql, lang);
  check(comp && comp->ok(), "Calcite UNPIVOT query should compile");
  PlannerOptions optOpts;
  const auto res = optimize(comp->model, nullptr, optOpts);
  check(res.ok(), "Calcite UNPIVOT query should optimize");
  const RelId root = res.heuristicRoot ? res.heuristicRoot : res.logical.root;
  const auto mb = renderMultiBlockRelSql(res.logical, root, DialectProfile{Dialect::PostgreSQL}, {});
  // Must terminate cleanly (no stack overflow); either declines to PlanRenderer or emits valid SQL.
  (void)mb;
  const auto fallback = generatePlanSql(res, DialectProfile{Dialect::PostgreSQL}, {});
  check(fallback.ok() && !fallback.sql.empty(), "generatePlanSql should handle UNPIVOT");

  // Synthetic plan with an unsupported top-level RelKind (Values) must decline immediately.
  LogicalPlan synthetic;
  synthetic.program.sourceDialect = Dialect::PostgreSQL;
  ModelStatement dummyStmt;
  dummyStmt.id = 1;
  dummyStmt.kind = StatementKind::Select;
  synthetic.program.queries.push_back(std::move(dummyStmt));
  synthetic.nodes.emplace_back(); // slot 0 invalid sentinel
  RelNode vals;
  vals.kind = RelKind::Values;
  vals.query = 1;
  synthetic.nodes.push_back(std::move(vals));
  synthetic.root = 1;
  const auto synRes = renderMultiBlockRelSql(synthetic, 1, DialectProfile{Dialect::PostgreSQL}, {});
  check(!synRes.ok(), "unsupported RelKind::Values should decline cleanly");
}

} // namespace

int main() {
  try {
    testDialectSpecAndPolicySync();
    testHashConsedRexAndEquivalence();
    testMultiBlockRelToSql();
    testQueryGraphEarlyCutoff();
    testProceduralFlowRexConstantCondition();
    testLspQueryGraphEarlyCutoff();
    testHepJoinEquivalencePushdown();
    testInterpreterRexKeys();
    testPlanSqlSingleTrackRexOnly();
    testDeclarativeRelRuleEngine();
    testMarkJoinOrSubqueryDecorrelation();
    testUnnestScalarProjection();
    testOptimizerRewriteQuickFix();
    testUnifiedIrRelRenderer();
    testHepLiveDeclarativeRelRules();
    testDialectSpecExtendedCapabilities();
    testIsolatedSqlQueryGraphs();
    testCompletionCstBackboneAndTrace();
    testCompletionDialectTablesAndTypeScoring();
    testQueryGraphScriptContextCachedCstAndWorkspaceRev();
    testRelToSqlNoInfiniteRecursionOnUnsupportedOperator();
    std::cout << "PASS arch-v2: DialectSpec, Hash-Consed Rex & Equivalence, Multi-Block RelToSql, QueryGraph/LSP Early Cutoff, Hep Join Pushdown, Interpreter rexKeys, Procedural Rex CFG, Single-Track plan_sql, Declarative RelRule, MarkJoin OR, Scalar Projection Unnest, Unified IR Renderer, Live Hep RelRules, Extended DialectSpec, Isolated SqlQueryGraph\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL arch-v2: " << e.what() << '\n';
    return 1;
  }
}
