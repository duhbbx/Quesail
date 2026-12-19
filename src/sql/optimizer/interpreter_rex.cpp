#include "interpreter_internal.hpp"

namespace quesail::sql::optimizer::interpreter_detail {

bool compileRexNode(RexCompileContext &ctx, RexId id, const RelNode *input,
                    SourceRange fallbackOrigin, Scalar &out, std::size_t depth) {
  const auto &plan = ctx.plan;
  const bool sqlite = ctx.sqlite;
  if (id == 0 || id >= plan.rex.nodes.size() || depth >= ctx.limits.maxDepth) return false;
  const auto &rn = plan.rex.get(id);
  const SourceRange origin = rn.origin.begin < rn.origin.end ? rn.origin : fallbackOrigin;
  ctx.step(origin);

  auto boolean = [&](bool v) -> LocalValue {
    if (sqlite) return std::int64_t(v);
    return v;
  };
  auto ok = [&](RexId x) {
    return compileRexNode(ctx, x, input, origin, out, depth + 1);
  };

  switch (rn.kind) {
  case RexKind::Null:
    ctx.emit(out, {Op::Literal, origin, std::monostate{}});
    return true;
  case RexKind::Boolean:
    ctx.emit(out, {Op::Literal, origin, boolean(rn.boolValue)});
    return true;
  case RexKind::Int64: {
    const auto &t = plan.program.types.get(rn.sqlType);
    if (!sqlite && numericType(t)) {
      ctx.charge(origin, LocalNumeric::storageBytes);
      ctx.emit(out, {Op::Literal, origin, LocalNumeric(rn.intValue)});
    } else {
      ctx.emit(out, {Op::Literal, origin, rn.intValue});
    }
    return true;
  }
  case RexKind::Double:
    return false;
  case RexKind::String:
    if (!ctx.limits.binaryTextComparison)
      ctx.fail(origin, "text comparison requires an explicit local collation");
    ctx.charge(origin, sizeof(std::string) + rn.text.size());
    ctx.emit(out, {Op::Literal, origin, LocalText(rn.text)});
    return true;
  case RexKind::InputRef:
    if (!input || rn.inputOrdinal >= input->outputs.size()) return false;
    ctx.emit(out, {Op::Load, origin, std::monostate{}, rn.inputOrdinal});
    return true;
  case RexKind::Not:
    if (rn.args.size() != 1 || !ok(rn.args[0])) return false;
    ctx.emit(out, {Op::Not, origin});
    return true;
  case RexKind::IsNull:
  case RexKind::IsNotNull:
    if (rn.args.size() != 1 || !ok(rn.args[0])) return false;
    ctx.emit(out, {rn.kind == RexKind::IsNull ? Op::IsNull : Op::IsNotNull, origin});
    return true;
  case RexKind::And:
  case RexKind::Or: {
    if (rn.args.empty() || !ok(rn.args[0])) return false;
    const Op combineOp = rn.kind == RexKind::And ? Op::And : Op::Or;
    for (std::size_t i = 1; i < rn.args.size(); ++i) {
      if (!ok(rn.args[i])) return false;
      ctx.emit(out, {combineOp, origin});
    }
    return true;
  }
  case RexKind::InList:
    if (rn.args.size() < 2) return false;
    for (const RexId arg : rn.args) {
      if (!ok(arg)) return false;
    }
    ctx.emit(out, {Op::In, origin, std::monostate{}, rn.args.size() - 1});
    return true;
  case RexKind::Unary: {
    if (rn.args.size() != 1 || (rn.text != "-" && rn.text != "+") || !ok(rn.args[0])) return false;
    const auto &type = plan.program.types.get(rn.sqlType);
    if (!sqlite && numericType(type)) {
      ctx.emit(out, {rn.text == "-" ? Op::NumericNegative : Op::ExactNumeric, origin});
      return true;
    }
    const std::size_t width = sqlite ? 64 : signedIntegerBits(type).value_or(0);
    if (!width) return false;
    ctx.emit(out, {rn.text == "-" ? Op::Negative : Op::Positive, origin, std::monostate{}, width});
    return true;
  }
  case RexKind::Binary: {
    if (rn.args.size() != 2) return false;
    std::optional<Op> cmp = comparisonOperation(rn.text);
    if (!cmp && !sqlite && (rn.text == "IS DISTINCT FROM" || rn.text == "IS NOT DISTINCT FROM"))
      cmp = rn.text == "IS DISTINCT FROM" ? Op::Distinct : Op::NotDistinct;
    if (cmp) {
      if (!ok(rn.args[0]) || !ok(rn.args[1])) return false;
      ctx.emit(out, {*cmp, origin});
      return true;
    }
    if ((rn.text != "+" && rn.text != "-" && rn.text != "*" &&
         rn.text != "/" && rn.text != "%") ||
        !ok(rn.args[0]) || !ok(rn.args[1]))
      return false;
    const auto &type = plan.program.types.get(rn.sqlType);
    const Op arithOp = rn.text == "+" ? Op::Add
                     : rn.text == "-" ? Op::Subtract
                     : rn.text == "*" ? Op::Multiply
                     : rn.text == "/" ? Op::Divide
                                      : Op::Modulo;
    if (!sqlite && numericType(type)) {
      const Op numOp = arithOp == Op::Add      ? Op::NumericAdd
                     : arithOp == Op::Subtract ? Op::NumericSubtract
                     : arithOp == Op::Multiply ? Op::NumericMultiply
                     : arithOp == Op::Divide   ? Op::NumericDivide
                                               : Op::NumericModulo;
      ctx.emit(out, {numOp, origin});
      return true;
    }
    const std::size_t width = sqlite ? 64 : signedIntegerBits(type).value_or(0);
    if (!width) return false;
    ctx.emit(out, {arithOp, origin, std::monostate{}, width});
    return true;
  }
  case RexKind::Call: {
    if (sqlite || !nativePostgres(plan.program.sourceProfile()) || rn.distinct || rn.args.empty())
      return false;
    const auto fn = uppercase(rn.text);
    if ((fn != "COALESCE" && fn != "NULLIF" && fn != "GREATEST" && fn != "LEAST") ||
        (fn == "NULLIF" && rn.args.size() != 2))
      return false;
    const auto &resType = plan.program.types.get(rn.sqlType);
    if (!signedIntegerBits(resType) && !numericType(resType) && !plainBoolean(resType))
      return false;
    for (const RexId arg : rn.args) {
      const auto &an = plan.rex.get(arg);
      const auto &at = plan.program.types.get(an.sqlType);
      if (an.kind != RexKind::Null &&
          !(plainBoolean(resType)
                ? plainBoolean(at)
                : (signedIntegerBits(at) ||
                   ((numericType(resType) || fn == "NULLIF") && numericType(at)))))
        return false;
    }
    if (fn == "COALESCE") {
      std::vector<std::size_t> finish;
      for (std::size_t i = 0; i < rn.args.size(); ++i) {
        if (!ok(rn.args[i])) return false;
        if (i + 1 == rn.args.size()) break;
        ctx.emit(out, {Op::Duplicate, origin});
        ctx.emit(out, {Op::IsNull, origin});
        finish.push_back(out.size());
        ctx.emit(out, {Op::JumpUnlessTrue, origin});
        ctx.emit(out, {Op::Pop, origin});
      }
      for (auto jump : finish) out[jump].argument = out.size();
    } else if (fn == "NULLIF") {
      if (!ok(rn.args[0]) || !ok(rn.args[1])) return false;
      ctx.emit(out, {Op::NullIf, origin});
    } else {
      for (std::size_t i = 0; i < rn.args.size(); ++i) {
        if (!ok(rn.args[i])) return false;
        if (i > 0) ctx.emit(out, {fn == "GREATEST" ? Op::Greatest : Op::Least, origin});
      }
    }
    if (numericType(resType)) ctx.emit(out, {Op::ExactNumeric, origin});
    return true;
  }
  case RexKind::Case: {
    if (!rn.text.empty() || rn.args.size() < 2) return false;
    const std::size_t pairCount = rn.args.size() / 2;
    const bool hasElse = (rn.args.size() % 2) == 1;
    bool sawInt = false, sawBool = false;
    std::vector<std::size_t> finish;
    auto trackVal = [&](RexId vid) {
      const auto &vt = plan.program.types.get(plan.rex.get(vid).sqlType);
      sawInt |= static_cast<bool>(signedIntegerBits(vt));
      sawBool |= plainBoolean(vt);
      return ok(vid);
    };
    for (std::size_t i = 0; i < pairCount; ++i) {
      const auto &cn = plan.rex.get(rn.args[i * 2]);
      if ((!sqlite && cn.kind != RexKind::Null &&
           !plainBoolean(plan.program.types.get(cn.sqlType))) ||
          !ok(rn.args[i * 2]))
        return false;
      const std::size_t next = out.size();
      ctx.emit(out, {Op::JumpUnlessTrue, origin});
      if (!trackVal(rn.args[i * 2 + 1])) return false;
      finish.push_back(out.size());
      ctx.emit(out, {Op::Jump, origin});
      out[next].argument = out.size();
    }
    if (hasElse) {
      if (!trackVal(rn.args.back())) return false;
    } else {
      ctx.emit(out, {Op::Literal, origin, std::monostate{}});
    }
    if (!sqlite && sawInt && sawBool) return false;
    for (auto jump : finish) out[jump].argument = out.size();
    if (!sqlite && numericType(plan.program.types.get(rn.sqlType)))
      ctx.emit(out, {Op::ExactNumeric, origin});
    return true;
  }
  case RexKind::ModelRef:
    if (!rn.modelRef.query || !rn.modelRef.expression || !ctx.compileFallbackModel) return false;
    ctx.compileFallbackModel(rn.modelRef, out, depth + 1);
    return true;
  case RexKind::Parameter:
    return false;
  default:
    return false;
  }
}

bool compileRexKeyList(RexCompileContext &ctx, const std::vector<RexId> &rexKeys,
                       const RelNode *input, SourceRange fallbackOrigin,
                       std::vector<Scalar> &out) {
  if (rexKeys.empty()) return false;
  out.clear();
  out.reserve(rexKeys.size());
  for (const RexId rid : rexKeys) {
    Scalar script;
    if (!compileRexNode(ctx, rid, input, fallbackOrigin, script, 0)) {
      out.clear();
      return false;
    }
    out.push_back(std::move(script));
  }
  return true;
}

} // namespace quesail::sql::optimizer::interpreter_detail
