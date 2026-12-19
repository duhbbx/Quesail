#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <climits>
#include <cstdint>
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

opt::RelId addRel(opt::LogicalPlan &plan, opt::RelNode node) {
  if (plan.nodes.empty())
    plan.nodes.emplace_back();
  plan.nodes.push_back(std::move(node));
  return static_cast<opt::RelId>(plan.nodes.size() - 1);
}

opt::RexId makeInputRef(opt::LogicalPlan &plan, std::size_t ord, opt::ColumnRef col,
                        std::optional<std::uint8_t> signedBits = std::nullopt,
                        bool isUnsigned = false,
                        sc::TypeFamily fam = sc::TypeFamily::Integer) {
  opt::RexNode n;
  n.kind = opt::RexKind::InputRef;
  n.inputOrdinal = ord;
  n.column = std::move(col);
  n.typeFamily = fam;
  n.signedIntBits = signedBits;
  n.isUnsignedInt = isUnsigned;
  return plan.rex.intern(std::move(n));
}

opt::RexId makeInt(opt::LogicalPlan &plan, std::int64_t value,
                   std::optional<std::uint8_t> signedBits = 64) {
  opt::RexNode n;
  n.kind = opt::RexKind::Int64;
  n.intValue = value;
  n.text = std::to_string(value);
  n.typeFamily = sc::TypeFamily::Integer;
  n.signedIntBits = signedBits;
  n.nullable = false;
  return plan.rex.intern(std::move(n));
}

opt::RexId makeBinary(opt::LogicalPlan &plan, std::string op, opt::RexId lhs, opt::RexId rhs) {
  opt::RexNode n;
  n.kind = opt::RexKind::Binary;
  n.text = std::move(op);
  n.args = {lhs, rhs};
  n.typeFamily = sc::TypeFamily::Boolean;
  return plan.rex.intern(std::move(n));
}

opt::RexId makeCall(opt::LogicalPlan &plan, std::string name, std::vector<opt::RexId> args,
                    bool isAgg = false, bool isWin = false, bool isVol = false,
                    bool hasSubq = false) {
  opt::RexNode n;
  n.kind = opt::RexKind::Call;
  n.text = std::move(name);
  n.args = std::move(args);
  n.isAggregateCall = isAgg;
  n.isWindowCall = isWin;
  n.isVolatile = isVol;
  n.hasSubquery = hasSubq;
  return plan.rex.intern(std::move(n));
}

sc::TypeId internIntType(opt::LogicalPlan &plan, int bits, bool unsignedInt,
                         sc::Nullability nullability = sc::Nullability::Unknown) {
  sc::SqlType t;
  t.family = sc::TypeFamily::Integer;
  t.bits = bits;
  t.unsignedInteger = unsignedInt;
  t.nullability = nullability;
  return plan.program.types.intern(t);
}

sc::TableDefinition makeUsersDef() {
  sc::TableDefinition def;
  def.name = "users";
  def.kind = sc::ObjectKind::Table;
  def.complete = true;
  def.primaryKeyKnown = true;
  def.primaryKey = {"id"};
  auto intTy = std::make_shared<sc::SqlType>();
  intTy->family = sc::TypeFamily::Integer;
  intTy->bits = 32;
  intTy->unsignedInteger = false;
  intTy->nullability = sc::Nullability::NotNull;
  auto ageTy = std::make_shared<sc::SqlType>();
  ageTy->family = sc::TypeFamily::Integer;
  ageTy->bits = 32;
  ageTy->unsignedInteger = false;
  def.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"age", sc::ValueType::Integer, ageTy, false, false},
  };
  return def;
}

void testRexSemanticFieldsAndInterning() {
  opt::LogicalPlan plan;
  opt::ColumnRef col{1, 0, "a"};
  const opt::RexId i32 = makeInputRef(plan, 0, col, 32, false);
  const opt::RexId i64 = makeInputRef(plan, 0, col, 64, false);
  const opt::RexId u32 = makeInputRef(plan, 0, col, std::nullopt, true);
  const opt::RexId i32Dup = makeInputRef(plan, 0, col, 32, false);

  check(i32 == i32Dup, "identical semantic RexNode must intern to same id");
  check(i32 != i64, "32-bit vs 64-bit signedIntBits must not collide in interning");
  check(i32 != u32, "signed vs unsigned int must not collide in interning");
  check(!plan.rex.structurallyEqual(i32, i64), "structurallyEqual must compare signedIntBits");
  check(!plan.rex.structurallyEqual(i32, u32), "structurallyEqual must compare isUnsignedInt");

  opt::RexNode outAlias;
  outAlias.kind = opt::RexKind::InputRef;
  outAlias.inputOrdinal = 0;
  outAlias.column = col;
  outAlias.typeFamily = sc::TypeFamily::Integer;
  outAlias.signedIntBits = 32;
  outAlias.outputColumn = std::size_t{2};
  const opt::RexId aliasId = plan.rex.intern(outAlias);
  check(aliasId != i32, "outputColumn must participate in hash-consing");
  check(!plan.rex.structurallyEqual(aliasId, i32),
        "structurallyEqual must compare outputColumn");

  opt::RexNode c1;
  c1.kind = opt::RexKind::Call;
  c1.text = "FOO";
  c1.isVolatile = false;
  opt::RexNode c2 = c1;
  c2.isVolatile = true;
  opt::RexNode c3 = c1;
  c3.isAggregateCall = true;
  opt::RexNode c4 = c1;
  c4.isWindowCall = true;
  opt::RexNode c5 = c1;
  c5.hasSubquery = true;

  const opt::RexId id1 = plan.rex.intern(c1);
  const opt::RexId id2 = plan.rex.intern(c2);
  const opt::RexId id3 = plan.rex.intern(c3);
  const opt::RexId id4 = plan.rex.intern(c4);
  const opt::RexId id5 = plan.rex.intern(c5);
  check(id1 != id2 && id1 != id3 && id1 != id4 && id1 != id5,
        "effect flags must keep distinct intern entries");
  check(!plan.rex.structurallyEqual(id1, id2), "structurallyEqual must compare isVolatile");
  check(!plan.rex.structurallyEqual(id1, id3), "structurallyEqual must compare isAggregateCall");
  check(!plan.rex.structurallyEqual(id1, id4), "structurallyEqual must compare isWindowCall");
  check(!plan.rex.structurallyEqual(id1, id5), "structurallyEqual must compare hasSubquery");
}

void testLoweringPopulatesSemanticFields() {
  opt::LogicalPlan plan;
  sc::ModelSelect q;
  q.id = 1;
  sc::ModelTable tbl;
  tbl.name = {"users"};
  tbl.definition = std::make_shared<sc::TableDefinition>(makeUsersDef());
  q.tables.push_back(tbl);
  q.expressions.emplace_back(); // 0 reserved

  const sc::TypeId tI32 = internIntType(plan, 32, false, sc::Nullability::NotNull);
  const sc::TypeId tU32 = internIntType(plan, 32, true, sc::Nullability::Unknown);
  const sc::TypeId tI64 = internIntType(plan, 64, false, sc::Nullability::Unknown);

  sc::ModelExpression colExpr;
  colExpr.kind = sc::ExprKind::Name;
  colExpr.name = {"id"};
  colExpr.binding = sc::ColumnBinding{0, 0, 1};
  colExpr.sqlType = tI32;
  const sc::ExprId colEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(colExpr);

  sc::ModelExpression uNum;
  uNum.kind = sc::ExprKind::Number;
  uNum.value = "7";
  uNum.sqlType = tU32;
  const sc::ExprId uNumEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(uNum);

  sc::ModelExpression aggExpr;
  aggExpr.kind = sc::ExprKind::Call;
  aggExpr.name = {"sum"};
  aggExpr.operands = {colEid};
  aggExpr.sqlType = tI64;
  aggExpr.routineResolved = true;
  aggExpr.routineKind = sc::RoutineKind::Aggregate;
  const sc::ExprId aggEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(aggExpr);

  sc::ModelExpression addAgg;
  addAgg.kind = sc::ExprKind::Binary;
  addAgg.value = "+";
  addAgg.operands = {aggEid, uNumEid};
  addAgg.sqlType = tI64;
  const sc::ExprId addAggEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(addAgg);

  sc::ModelExpression aliasExpr;
  aliasExpr.kind = sc::ExprKind::Name;
  aliasExpr.name = {"id"};
  aliasExpr.outputColumn = std::size_t{0};
  aliasExpr.sqlType = tI32;
  const sc::ExprId aliasEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(aliasExpr);

  sc::ModelExpression subqExpr;
  subqExpr.kind = sc::ExprKind::Subquery;
  subqExpr.query = 1;
  subqExpr.sqlType = tI32;
  const sc::ExprId subqEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(subqExpr);

  plan.program.queries.push_back(std::move(q));
  const std::vector<opt::ColumnRef> inputs = {{1, 0, "id"}, {1, 0, "age"}};

  const opt::RexId loweredCol = plan.rex.lowerModelExpression(plan, {1, colEid}, inputs);
  check(plan.rex.get(loweredCol).signedIntBits == 32, "lowered id must have signedIntBits=32");
  check(!plan.rex.get(loweredCol).isUnsignedInt, "lowered id must not be unsigned");
  check(!plan.rex.get(loweredCol).nullable, "lowered NOT NULL id must have nullable=false");

  const opt::RexId loweredU = plan.rex.lowerModelExpression(plan, {1, uNumEid}, inputs);
  check(plan.rex.get(loweredU).isUnsignedInt, "lowered unsigned literal must set isUnsignedInt");
  check(!plan.rex.get(loweredU).signedIntBits.has_value(),
        "unsigned literal must not set signedIntBits");

  const opt::RexId loweredAgg = plan.rex.lowerModelExpression(plan, {1, aggEid}, inputs);
  check(plan.rex.get(loweredAgg).isAggregateCall, "lowered SUM must set isAggregateCall");
  check(plan.rex.get(loweredAgg).signedIntBits == 64, "lowered SUM must have signedIntBits=64");
  check(opt::rexCallUpperName(plan, loweredAgg) == "SUM", "rexCallUpperName must return SUM");

  const opt::RexId loweredAddAgg = plan.rex.lowerModelExpression(plan, {1, addAggEid}, inputs);
  check(plan.rex.get(loweredAddAgg).isAggregateCall,
        "isAggregateCall must propagate from child operand");
  check(opt::rexHasSideEffects(plan, loweredAddAgg),
        "rexHasSideEffects must detect propagated aggregate call");

  const opt::RexId loweredAlias = opt::lowerExpressionExtended(plan, {1, aliasEid}, inputs);
  check(plan.rex.get(loweredAlias).kind == opt::RexKind::InputRef,
        "lowerExpressionExtended must lower outputColumn to InputRef");
  check(opt::rexOutputColumnOrdinal(plan, loweredAlias) == std::size_t{0},
        "rexOutputColumnOrdinal must return lowered outputColumn");
  check(!opt::rexIsBoundScalarColumn(plan, loweredAlias).has_value(),
        "outputColumn alias must not be treated as direct base bound scalar column");

  const opt::RexId loweredSubq = plan.rex.lowerModelExpression(plan, {1, subqEid}, inputs);
  check(plan.rex.get(loweredSubq).hasSubquery, "lowered subquery must set hasSubquery");
  check(opt::rexHasSideEffects(plan, loweredSubq),
        "rexHasSideEffects must return true for subquery");
}

void testSemanticPredicatesAndModelRefFallback() {
  opt::LogicalPlan plan;
  sc::ModelSelect q;
  q.id = 1;
  sc::ModelTable tbl;
  tbl.name = {"users"};
  tbl.definition = std::make_shared<sc::TableDefinition>(makeUsersDef());
  q.tables.push_back(tbl);
  q.expressions.emplace_back();

  const sc::TypeId tI32 = internIntType(plan, 32, false);
  sc::ModelExpression rawName;
  rawName.kind = sc::ExprKind::Name;
  rawName.name = {"age"};
  rawName.binding = sc::ColumnBinding{0, 1, 1};
  rawName.sqlType = tI32;
  const sc::ExprId nameEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(rawName);

  sc::ModelExpression rawVol;
  rawVol.kind = sc::ExprKind::Call;
  rawVol.name = {"custom_tick"};
  rawVol.routineResolved = true;
  rawVol.routineVolatility = sc::FunctionVolatility::Volatile;
  rawVol.sqlType = tI32;
  const sc::ExprId volEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(rawVol);

  sc::ModelExpression rawNum;
  rawNum.kind = sc::ExprKind::Number;
  rawNum.value = "42";
  rawNum.sqlType = tI32;
  const sc::ExprId numEid = static_cast<sc::ExprId>(q.expressions.size());
  q.expressions.push_back(rawNum);

  plan.program.queries.push_back(std::move(q));

  opt::RexNode mrName;
  mrName.kind = opt::RexKind::ModelRef;
  mrName.modelRef = {1, nameEid};
  const opt::RexId mrNameId = plan.rex.add(mrName);
  check(opt::rexSignedIntBits(plan, mrNameId) == 32, "ModelRef signedIntBits fallback");
  const auto mrCol = opt::rexIsBoundScalarColumn(plan, mrNameId);
  check(mrCol.has_value() && mrCol->name == "age", "ModelRef bound scalar column fallback");

  opt::RexNode mrVol;
  mrVol.kind = opt::RexKind::ModelRef;
  mrVol.modelRef = {1, volEid};
  const opt::RexId mrVolId = plan.rex.add(mrVol);
  check(opt::rexHasSideEffects(plan, mrVolId), "ModelRef volatile call fallback");
  check(opt::rexCallUpperName(plan, mrVolId) == "CUSTOM_TICK", "ModelRef call upper name");

  opt::RexNode mrNum;
  mrNum.kind = opt::RexKind::ModelRef;
  mrNum.modelRef = {1, numEid};
  const opt::RexId mrNumId = plan.rex.add(mrNum);
  check(opt::rexIsExactIntLiteral(plan, mrNumId) == 42, "ModelRef exact int literal fallback");

  const opt::RexId pureI32A = makeInputRef(plan, 0, {1, 0, "id"}, 32, false);
  const opt::RexId pureI32B = makeInputRef(plan, 1, {1, 0, "age"}, 32, false);
  const opt::RexId pureI64 = makeInputRef(plan, 2, {1, 0, "big"}, 64, false);
  check(opt::rexSameIntegerType(plan, pureI32A, pureI32B), "same signed 32-bit int");
  check(!opt::rexSameIntegerType(plan, pureI32A, pureI64), "32-bit vs 64-bit mismatch");
  check(opt::rexIsExactIntLiteral(plan, makeInt(plan, -99)) == -99, "pure int64 literal");

  opt::RexNode negMin;
  negMin.kind = opt::RexKind::Unary;
  negMin.text = "-";
  negMin.args = {makeInt(plan, INT64_MIN)};
  const opt::RexId negMinId = plan.rex.intern(negMin);
  check(!opt::rexIsExactIntLiteral(plan, negMinId).has_value(),
        "unary minus INT64_MIN must return nullopt");

  const opt::RexId eqId = makeBinary(plan, "=", pureI32A, pureI32B);
  const auto eq = opt::rexExtractEqualityPair(plan, eqId);
  check(eq && !eq->nullSafe && eq->left == pureI32A && eq->right == pureI32B,
        "rexExtractEqualityPair '='");

  const opt::RexId nsEqId = makeBinary(plan, "IS NOT DISTINCT FROM", pureI32A, pureI32B);
  const auto nsEq = opt::rexExtractEqualityPair(plan, nsEqId);
  check(nsEq && nsEq->nullSafe, "rexExtractEqualityPair null-safe");

  opt::RexNode isNullNode;
  isNullNode.kind = opt::RexKind::IsNull;
  isNullNode.args = {pureI32A};
  const opt::RexId isNullId = plan.rex.intern(isNullNode);
  const auto nt = opt::rexExtractNullTest(plan, isNullId);
  check(nt && nt->testsNull && nt->argument == pureI32A, "rexExtractNullTest IsNull");

  const opt::RexId pureCall = makeCall(plan, "lower", {pureI32A});
  check(opt::rexCallUpperName(plan, pureCall) == "LOWER", "pure Call upper name");
  check(!opt::rexHasSideEffects(plan, pureCall), "LOWER must not have side effects");
  const opt::RexId randCall = makeCall(plan, "RANDOM", {}, false, false, true);
  check(opt::rexHasSideEffects(plan, randCall), "RANDOM must have side effects");
}

void testAllTwelveDeclarativeAlgebraicRules() {
  const auto &reg = opt::sharedDeclarativeRelRules();
  const std::vector<std::string> expectedRules = {
      "DeclarativeFilterOverUnionPushdown",
      "DeclarativeProjectOverUnionPushdown",
      "DeclarativeLimitOverEmptyFold",
      "DeclarativeFilterOverJoinSplit",
      "DeclarativeAggregateEmptyKeysFold",
      "DeclarativeDistinctOverUniqueRemove",
      "DeclarativeSortOverSingletonRemove",
      "DeclarativeSortMergeConsecutive",
      "DeclarativeJoinCommuteSmallBuild",
      "DeclarativeSemiJoinDuplicateRemove",
      "DeclarativeProjectMergeIdentity",
      "DeclarativeCalcPushFilterBelowProject",
  };
  for (const auto &name : expectedRules) {
    check(reg.find(name) != nullptr, "Missing declarative rule: " + name);
  }
  check(reg.rules().size() >= 40, "Expected at least 40 total declarative rules");

  // 1. DeclarativeFilterOverUnionPushdown (positive + volatile guard)
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"};
    opt::RelNode v1; v1.kind = opt::RelKind::Values; v1.outputs = {c0}; v1.valueCount = 2;
    opt::RelNode v2 = v1;
    const opt::RelId b1 = addRel(p, v1);
    const opt::RelId b2 = addRel(p, v2);
    opt::RelNode u;
    u.kind = opt::RelKind::SetOperation;
    u.setKind = sc::SetKind::Union;
    u.inputs = {b1, b2};
    u.outputs = {c0};
    const opt::RelId uid = addRel(p, u);
    opt::RelNode flt;
    flt.kind = opt::RelKind::Filter;
    flt.inputs = {uid};
    flt.outputs = {c0};
    flt.rexPredicates = {makeBinary(p, ">", makeInputRef(p, 0, c0, 32), makeInt(p, 10))};
    const opt::RelId fid = addRel(p, flt);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, fid, "DeclarativeFilterOverUnionPushdown");
    check(out != fid && p.nodes[out].kind == opt::RelKind::SetOperation &&
              p.nodes[p.nodes[out].inputs[0]].kind == opt::RelKind::Filter &&
              p.nodes[p.nodes[out].inputs[1]].kind == opt::RelKind::Filter,
          "DeclarativeFilterOverUnionPushdown positive");

    // Volatile predicate must NOT push into Union branches.
    opt::RelNode vFlt = flt;
    vFlt.rexPredicates = {makeCall(p, "RANDOM", {}, false, false, true)};
    const opt::RelId vfid = addRel(p, vFlt);
    check(reg.applyNamedRule(ctx, vfid, "DeclarativeFilterOverUnionPushdown") == vfid,
          "DeclarativeFilterOverUnionPushdown must block volatile predicate");
  }

  // 2. DeclarativeProjectOverUnionPushdown (positive + UNION DISTINCT guard)
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"}, c1{1, 0, "b"};
    opt::RelNode v1; v1.kind = opt::RelKind::Values; v1.outputs = {c0, c1}; v1.valueCount = 2;
    const opt::RelId b1 = addRel(p, v1);
    const opt::RelId b2 = addRel(p, v1);
    opt::RelNode u;
    u.kind = opt::RelKind::SetOperation; u.setKind = sc::SetKind::Union;
    u.distinct = false; u.inputs = {b1, b2}; u.outputs = {c0, c1};
    const opt::RelId uid = addRel(p, u);
    opt::RelNode proj;
    proj.kind = opt::RelKind::Project; proj.inputs = {uid}; proj.outputs = {c1};
    proj.rexKeys = {makeInputRef(p, 1, c1, 32)};
    const opt::RelId pid = addRel(p, proj);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, pid, "DeclarativeProjectOverUnionPushdown");
    check(out != pid && p.nodes[out].kind == opt::RelKind::SetOperation &&
              p.nodes[out].outputs.size() == 1 &&
              p.nodes[p.nodes[out].inputs[0]].kind == opt::RelKind::Project,
          "DeclarativeProjectOverUnionPushdown positive");

    // Must NOT push through UNION DISTINCT.
    opt::RelNode ud = u; ud.distinct = true;
    const opt::RelId udid = addRel(p, ud);
    opt::RelNode pd = proj; pd.inputs = {udid};
    const opt::RelId pdid = addRel(p, pd);
    check(reg.applyNamedRule(ctx, pdid, "DeclarativeProjectOverUnionPushdown") == pdid,
          "DeclarativeProjectOverUnionPushdown must skip UNION DISTINCT");
  }

  // 3. DeclarativeLimitOverEmptyFold
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"};
    opt::RelNode v2; v2.kind = opt::RelKind::Values; v2.outputs = {c0}; v2.valueCount = 2;
    const opt::RelId vid = addRel(p, v2);
    opt::RelNode lim;
    lim.kind = opt::RelKind::Limit; lim.inputs = {vid}; lim.outputs = {c0};
    lim.rowOffset = 5.0; lim.rowLimit = 10.0;
    const opt::RelId lid = addRel(p, lim);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, lid, "DeclarativeLimitOverEmptyFold");
    check(out != lid && p.nodes[out].kind == opt::RelKind::Values && p.nodes[out].valueCount == 0,
          "DeclarativeLimitOverEmptyFold offset >= rows");
  }

  // 4. DeclarativeFilterOverJoinSplit (LEFT join blocks right-side pushdown)
  {
    opt::LogicalPlan p;
    const opt::ColumnRef l0{1, 0, "l"}, r0{1, 1, "r"};
    opt::RelNode ln; ln.kind = opt::RelKind::Scan; ln.outputs = {l0};
    opt::RelNode rn; rn.kind = opt::RelKind::Scan; rn.outputs = {r0};
    const opt::RelId lid = addRel(p, ln), rid = addRel(p, rn);
    opt::RelNode j;
    j.kind = opt::RelKind::Join; j.join = sc::JoinKind::Left;
    j.inputs = {lid, rid}; j.outputs = {l0, r0};
    const opt::RelId jid = addRel(p, j);
    const opt::RexId lp = makeBinary(p, "=", makeInputRef(p, 0, l0, 32), makeInt(p, 1));
    const opt::RexId rp = makeBinary(p, "=", makeInputRef(p, 1, r0, 32), makeInt(p, 2));
    opt::RelNode flt;
    flt.kind = opt::RelKind::Filter; flt.inputs = {jid}; flt.outputs = {l0, r0};
    flt.rexPredicates = {lp, rp};
    const opt::RelId fid = addRel(p, flt);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, fid, "DeclarativeFilterOverJoinSplit");
    check(out != fid && p.nodes[out].kind == opt::RelKind::Filter &&
              p.nodes[out].rexPredicates.size() == 1 &&
              p.nodes[p.nodes[out].inputs[0]].kind == opt::RelKind::Join &&
              p.nodes[p.nodes[p.nodes[out].inputs[0]].inputs[0]].kind == opt::RelKind::Filter &&
              p.nodes[p.nodes[p.nodes[out].inputs[0]].inputs[1]].kind == opt::RelKind::Scan,
          "DeclarativeFilterOverJoinSplit LEFT pushes only left predicate");
  }

  // 5. DeclarativeAggregateEmptyKeysFold (grouped folds, global does NOT)
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"};
    opt::RelNode empty; empty.kind = opt::RelKind::Values; empty.outputs = {c0}; empty.valueCount = 0;
    const opt::RelId eid = addRel(p, empty);
    opt::RelNode keyed;
    keyed.kind = opt::RelKind::Aggregate; keyed.inputs = {eid}; keyed.outputs = {c0};
    keyed.rexKeys = {makeInputRef(p, 0, c0, 32)};
    const opt::RelId kid = addRel(p, keyed);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, kid, "DeclarativeAggregateEmptyKeysFold");
    check(out != kid && p.nodes[out].kind == opt::RelKind::Values && p.nodes[out].valueCount == 0,
          "DeclarativeAggregateEmptyKeysFold keyed aggregate over empty");

    opt::RelNode globalAgg;
    globalAgg.kind = opt::RelKind::Aggregate; globalAgg.inputs = {eid}; globalAgg.outputs = {c0};
    const opt::RelId gid = addRel(p, globalAgg);
    check(reg.applyNamedRule(ctx, gid, "DeclarativeAggregateEmptyKeysFold") == gid,
          "DeclarativeAggregateEmptyKeysFold must NOT fold global aggregate");
  }

  // 6. DeclarativeDistinctOverUniqueRemove (primaryKeyKnown)
  {
    opt::LogicalPlan p;
    sc::ModelSelect q; q.id = 1;
    sc::ModelTable tbl; tbl.name = {"users"};
    tbl.definition = std::make_shared<sc::TableDefinition>(makeUsersDef());
    q.tables.push_back(tbl);
    p.program.queries.push_back(q);
    const opt::ColumnRef cid{1, 0, "id"}, cage{1, 0, "age"};
    opt::RelNode scan;
    scan.kind = opt::RelKind::Scan; scan.query = 1; scan.table = std::size_t{0};
    scan.outputs = {cid, cage};
    const opt::RelId sid = addRel(p, scan);
    opt::RelNode proj;
    proj.kind = opt::RelKind::Project; proj.distinct = true; proj.inputs = {sid};
    proj.outputs = {cid}; proj.rexKeys = {makeInputRef(p, 0, cid, 32)};
    const opt::RelId pid = addRel(p, proj);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, pid, "DeclarativeDistinctOverUniqueRemove");
    check(out != pid && !p.nodes[out].distinct,
          "DeclarativeDistinctOverUniqueRemove primary key");
  }

  // 7. DeclarativeSortOverSingletonRemove
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"};
    opt::RelNode v1; v1.kind = opt::RelKind::Values; v1.outputs = {c0}; v1.valueCount = 1;
    const opt::RelId vid = addRel(p, v1);
    opt::RelNode s;
    s.kind = opt::RelKind::Sort; s.inputs = {vid}; s.outputs = {c0};
    s.rexKeys = {makeInputRef(p, 0, c0, 32)};
    s.descending = {false}; s.nullOrdering = {""};
    const opt::RelId sid = addRel(p, s);
    opt::RelRuleContext ctx{p, {}, 4096};
    check(reg.applyNamedRule(ctx, sid, "DeclarativeSortOverSingletonRemove") == vid,
          "DeclarativeSortOverSingletonRemove singleton");
  }

  // 8. DeclarativeSortMergeConsecutive
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"}, c1{1, 0, "b"};
    opt::RelNode scan; scan.kind = opt::RelKind::Scan; scan.outputs = {c0, c1};
    const opt::RelId scId = addRel(p, scan);
    opt::RelNode sIn;
    sIn.kind = opt::RelKind::Sort; sIn.inputs = {scId}; sIn.outputs = {c0, c1};
    sIn.rexKeys = {makeInputRef(p, 1, c1, 32)};
    sIn.descending = {false}; sIn.nullOrdering = {""};
    const opt::RelId inId = addRel(p, sIn);
    opt::RelNode sOut = sIn;
    sOut.inputs = {inId};
    sOut.rexKeys = {makeInputRef(p, 0, c0, 32)};
    sOut.descending = {true};
    const opt::RelId outId = addRel(p, sOut);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId merged = reg.applyNamedRule(ctx, outId, "DeclarativeSortMergeConsecutive");
    check(merged != outId && p.nodes[merged].inputs.size() == 1 &&
              p.nodes[merged].inputs[0] == scId && p.nodes[merged].descending[0],
          "DeclarativeSortMergeConsecutive");
  }

  // 9. DeclarativeJoinCommuteSmallBuild
  {
    opt::LogicalPlan p;
    const opt::ColumnRef l0{1, 0, "l"}, r0{1, 1, "r"};
    opt::RelNode small; small.kind = opt::RelKind::Values; small.outputs = {l0}; small.valueCount = 1;
    opt::RelNode large; large.kind = opt::RelKind::Scan; large.outputs = {r0};
    const opt::RelId smId = addRel(p, small), lgId = addRel(p, large);
    opt::RelNode j;
    j.kind = opt::RelKind::Join; j.join = sc::JoinKind::Inner;
    j.inputs = {smId, lgId}; j.outputs = {l0, r0};
    j.rexPredicates = {makeBinary(p, "=", makeInputRef(p, 0, l0, 32), makeInputRef(p, 1, r0, 32))};
    const opt::RelId jid = addRel(p, j);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, jid, "DeclarativeJoinCommuteSmallBuild");
    check(out != jid && p.nodes[out].kind == opt::RelKind::Project &&
              p.nodes[out].outputs.size() == 2 &&
              p.nodes[out].outputs[0].name == "l" &&
              p.nodes[out].outputs[1].name == "r",
          "DeclarativeJoinCommuteSmallBuild restores output shape");
    const opt::RelNode &comm = p.nodes[p.nodes[out].inputs[0]];
    check(comm.kind == opt::RelKind::Join && comm.inputs[0] == lgId && comm.inputs[1] == smId,
          "DeclarativeJoinCommuteSmallBuild swaps small side to right build");
  }

  // 10. DeclarativeSemiJoinDuplicateRemove
  {
    opt::LogicalPlan p;
    const opt::ColumnRef l0{1, 0, "l"}, r0{1, 1, "r"};
    opt::RelNode ln; ln.kind = opt::RelKind::Scan; ln.outputs = {l0};
    opt::RelNode rn; rn.kind = opt::RelKind::Scan; rn.outputs = {r0};
    const opt::RelId lid = addRel(p, ln), rid = addRel(p, rn);
    opt::RelNode dist;
    dist.kind = opt::RelKind::Project; dist.distinct = true;
    dist.inputs = {rid}; dist.outputs = {r0}; dist.rexKeys = {makeInputRef(p, 0, r0, 32)};
    const opt::RelId did = addRel(p, dist);
    opt::RelNode semi;
    semi.kind = opt::RelKind::SemiJoin; semi.inputs = {lid, did}; semi.outputs = {l0};
    const opt::RelId sid = addRel(p, semi);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, sid, "DeclarativeSemiJoinDuplicateRemove");
    check(out != sid && p.nodes[out].kind == opt::RelKind::SemiJoin &&
              p.nodes[out].inputs[1] == rid,
          "DeclarativeSemiJoinDuplicateRemove");
  }

  // 11. DeclarativeProjectMergeIdentity (swap twice -> identity -> base scan)
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"}, c1{1, 0, "b"};
    opt::RelNode scan; scan.kind = opt::RelKind::Scan; scan.outputs = {c0, c1};
    const opt::RelId scId = addRel(p, scan);
    opt::RelNode p1;
    p1.kind = opt::RelKind::Project; p1.inputs = {scId}; p1.outputs = {c1, c0};
    p1.rexKeys = {makeInputRef(p, 1, c1, 32), makeInputRef(p, 0, c0, 32)};
    const opt::RelId p1Id = addRel(p, p1);
    opt::RelNode p2;
    p2.kind = opt::RelKind::Project; p2.inputs = {p1Id}; p2.outputs = {c0, c1};
    p2.rexKeys = {makeInputRef(p, 1, c0, 32), makeInputRef(p, 0, c1, 32)};
    const opt::RelId p2Id = addRel(p, p2);
    opt::RelRuleContext ctx{p, {}, 4096};
    check(reg.applyNamedRule(ctx, p2Id, "DeclarativeProjectMergeIdentity") == scId,
          "DeclarativeProjectMergeIdentity collapses double swap to scan");
  }

  // 12. DeclarativeCalcPushFilterBelowProject
  {
    opt::LogicalPlan p;
    const opt::ColumnRef c0{1, 0, "a"}, c1{1, 0, "b"};
    opt::RelNode scan; scan.kind = opt::RelKind::Scan; scan.outputs = {c0, c1};
    const opt::RelId scId = addRel(p, scan);
    opt::RelNode calc;
    calc.kind = opt::RelKind::Calc; calc.inputs = {scId}; calc.outputs = {c0};
    calc.rexKeys = {makeInputRef(p, 0, c0, 32)};
    calc.rexPredicates = {makeBinary(p, ">", makeInputRef(p, 1, c1, 32), makeInt(p, 0))};
    const opt::RelId cid = addRel(p, calc);
    opt::RelRuleContext ctx{p, {}, 4096};
    const opt::RelId out = reg.applyNamedRule(ctx, cid, "DeclarativeCalcPushFilterBelowProject");
    check(out != cid && p.nodes[out].kind == opt::RelKind::Project &&
              p.nodes[p.nodes[out].inputs[0]].kind == opt::RelKind::Filter &&
              p.nodes[p.nodes[p.nodes[out].inputs[0]].inputs[0]].kind == opt::RelKind::Scan,
          "DeclarativeCalcPushFilterBelowProject");
  }
}

} // namespace

int main() {
  try {
    testRexSemanticFieldsAndInterning();
    testLoweringPopulatesSemanticFields();
    testSemanticPredicatesAndModelRefFallback();
    testAllTwelveDeclarativeAlgebraicRules();
    std::cout << "optimizer_pure_rex_test: PASS\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "optimizer_pure_rex_test: FAIL: " << e.what() << "\n";
    return 1;
  }
}
