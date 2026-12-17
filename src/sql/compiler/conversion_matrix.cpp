#include "quesail/sql/compiler/conversion_matrix.hpp"
#include "conversion_internal.hpp"
#include <algorithm>
#include <cctype>
#include <sstream>

namespace quesail::sql::compiler {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    if (ch >= 'a' && ch <= 'z')
      ch = static_cast<char>(ch - ('a' - 'A'));
  }
  return out;
}

std::string joinQualifiedName(const std::vector<std::string> &parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i)
      out.push_back('.');
    out += parts[i];
  }
  return out;
}

std::vector<std::size_t> identityOrder(std::size_t n) {
  std::vector<std::size_t> order(n);
  for (std::size_t i = 0; i < n; ++i)
    order[i] = i;
  return order;
}

bool isMySqlFamilyTarget(Dialect d) {
  return d == Dialect::MySQL || d == Dialect::MariaDB ||
         d == Dialect::OceanBase || d == Dialect::TiDB;
}

bool isOracleFamilyTarget(Dialect d) {
  return d == Dialect::Oracle;
}

bool isPostgresFamilyTarget(Dialect d) {
  return d == Dialect::PostgreSQL;
}

bool isSqliteTarget(Dialect d) {
  return d == Dialect::SQLite;
}

bool isSqlServerTarget(Dialect d) {
  return d == Dialect::SQLServer;
}

bool isClickHouseProfile(DialectProfile p) {
  return p.dialect == Dialect::MySQL && p.extension == SqlExtension::ClickHouse;
}

bool isDuckDbProfile(DialectProfile p) {
  return p.dialect == Dialect::PostgreSQL && p.extension == SqlExtension::DuckDb;
}

ExprId addIntExpr(ModelStatement &q, std::string digits) {
  ModelExpression expr;
  expr.kind = ExprKind::Number;
  expr.value = std::move(digits);
  expr.type = ValueType::Integer;
  q.expressions.push_back(std::move(expr));
  return static_cast<ExprId>(q.expressions.size() - 1);
}

} // namespace

std::string fidelityLevelName(FidelityLevel level) {
  switch (level) {
  case FidelityLevel::Exact: return "Exact";
  case FidelityLevel::SemanticallyEquivalent: return "SemanticallyEquivalent";
  case FidelityLevel::Approximate: return "Approximate";
  case FidelityLevel::ManualReviewRequired: return "ManualReviewRequired";
  case FidelityLevel::Unsupported: return "Unsupported";
  }
  return "Unknown";
}

std::string ConversionFidelityReport::summary() const {
  std::ostringstream oss;
  oss << fidelityLevelName(overall) << " (exact=" << exactCount
      << ", equivalent=" << equivalentCount
      << ", approximate=" << approximateCount
      << ", manual=" << manualReviewCount
      << ", unsupported=" << unsupportedCount << ")";
  return oss.str();
}

std::vector<CanonicalFunctionDescriptor> listCanonicalFunctionMatrix() {
  return {
      {CanonicalFunction::Coalesce, "COALESCE", 2, 16},
      {CanonicalFunction::CurrentTimestamp, "CURRENT_TIMESTAMP", 0, 1},
      {CanonicalFunction::CurrentDate, "CURRENT_DATE", 0, 0},
      {CanonicalFunction::StringLength, "CHAR_LENGTH", 1, 1},
      {CanonicalFunction::Substring, "SUBSTR", 2, 3},
      {CanonicalFunction::StringPosition, "STRPOS", 2, 2},
      {CanonicalFunction::Lower, "LOWER", 1, 1},
      {CanonicalFunction::Upper, "UPPER", 1, 1},
      {CanonicalFunction::Trim, "TRIM", 1, 2},
      {CanonicalFunction::LeftStr, "LEFT", 2, 2},
      {CanonicalFunction::RightStr, "RIGHT", 2, 2},
      {CanonicalFunction::Replace, "REPLACE", 3, 3},
      {CanonicalFunction::Concat, "CONCAT", 1, 16},
      {CanonicalFunction::Ceiling, "CEIL", 1, 1},
      {CanonicalFunction::Floor, "FLOOR", 1, 1},
      {CanonicalFunction::Mod, "MOD", 2, 2},
      {CanonicalFunction::Abs, "ABS", 1, 1},
      {CanonicalFunction::Power, "POWER", 2, 2},
      {CanonicalFunction::Round, "ROUND", 1, 2},
      {CanonicalFunction::Random, "RANDOM", 0, 0},
      {CanonicalFunction::DateTrunc, "DATE_TRUNC", 2, 2},
      {CanonicalFunction::ConditionalIf, "IF", 3, 3},
      {CanonicalFunction::JsonExtract, "JSON_EXTRACT", 2, 2},
  };
}

std::optional<CanonicalFunctionMapping> lookupCanonicalFunctionMapping(
    DialectProfile source,
    DialectProfile target,
    std::string_view funcName,
    std::size_t arity) {
  const std::string upper = toUpperAscii(funcName);
  const Dialect td = target.dialect;

  // 1. Null coalescing: NVL / IFNULL / ISNULL / COALESCE
  if ((upper == "NVL" || upper == "IFNULL" || upper == "ISNULL" || upper == "COALESCE") &&
      arity >= 2) {
    if (upper != "COALESCE" && arity != 2)
      return {};
    FidelityLevel fid = FidelityLevel::SemanticallyEquivalent;
    std::string note = "Mapped null-fallback call to ANSI COALESCE";
    if (source.dialect == Dialect::SQLServer && upper == "ISNULL") {
      fid = FidelityLevel::Approximate;
      note = "COALESCE widens result types via ANSI precedence whereas SQL Server ISNULL keeps the first operand type";
    } else if (source.dialect == Dialect::Oracle && upper == "NVL") {
      fid = FidelityLevel::Approximate;
      note = "Oracle treats empty strings as NULL; COALESCE on target preserves empty strings";
    }
    return CanonicalFunctionMapping{
        CanonicalFunction::Coalesce, "COALESCE", identityOrder(arity), false, false, fid, std::move(note)};
  }

  // 2. Current timestamp: NOW / GETDATE / SYSDATE / SYSTIMESTAMP / CURRENT_TIMESTAMP
  if ((upper == "NOW" || upper == "GETDATE" || upper == "CURRENT_TIMESTAMP" ||
       upper == "SYSDATE" || upper == "SYSTIMESTAMP") &&
      arity == 0) {
    if (isClickHouseProfile(target)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::CurrentTimestamp, "now", {}, false, false,
          FidelityLevel::Approximate, "ClickHouse now() returns current evaluation timestamp"};
    }
    if (isSqlServerTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::CurrentTimestamp, "CURRENT_TIMESTAMP", {}, false, true,
          FidelityLevel::Approximate, "Timestamp timezone and statement-vs-clock semantics differ across dialects"};
    }
    return CanonicalFunctionMapping{
        CanonicalFunction::CurrentTimestamp, "CURRENT_TIMESTAMP", {}, false, true,
        FidelityLevel::Approximate, "Transaction-start vs clock-time and timezone offsets vary by database"};
  }

  // 3. Current date: CURDATE / CURRENT_DATE
  if ((upper == "CURDATE" || upper == "CURRENT_DATE") && arity == 0) {
    if (isClickHouseProfile(target)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::CurrentDate, "today", {}, false, false,
          FidelityLevel::Approximate, "ClickHouse today() uses server session timezone"};
    }
    if (isSqlServerTarget(td)) {
      // Lowered as CAST(GETDATE() AS DATE) in applyCanonicalFunctionMatrix or keyword fallback
      return CanonicalFunctionMapping{
          CanonicalFunction::CurrentDate, "CURRENT_DATE", {}, false, true,
          FidelityLevel::Approximate, "Mapped current date expression to SQL Server CAST(GETDATE() AS DATE)"};
    }
    return CanonicalFunctionMapping{
        CanonicalFunction::CurrentDate, "CURRENT_DATE", {}, false, true,
        FidelityLevel::SemanticallyEquivalent, "Mapped current date expression to ANSI CURRENT_DATE"};
  }

  // 4. String length: CHAR_LENGTH / CHARACTER_LENGTH / LENGTH / LEN
  if ((upper == "CHAR_LENGTH" || upper == "CHARACTER_LENGTH" ||
       upper == "LENGTH" || upper == "LEN") &&
      arity == 1) {
    if (isSqlServerTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::StringLength, "LEN", {0}, false, false,
          FidelityLevel::Approximate, "SQL Server LEN excludes trailing spaces unlike CHAR_LENGTH/LENGTH"};
    }
    if (isSqliteTarget(td) || isOracleFamilyTarget(td)) {
      const bool trailingNote = source.dialect == Dialect::SQLServer && upper == "LEN";
      return CanonicalFunctionMapping{
          CanonicalFunction::StringLength, "LENGTH", {0}, false, false,
          trailingNote ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
          trailingNote ? "SQLite/Oracle LENGTH counts trailing spaces unlike SQL Server LEN"
                       : "Mapped string length function to LENGTH"};
    }
    const bool clickHouse = isClickHouseProfile(target);
    return CanonicalFunctionMapping{
        CanonicalFunction::StringLength, clickHouse ? "lengthUTF8" : "CHAR_LENGTH", {0}, false, false,
        source.dialect == Dialect::SQLServer ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
        source.dialect == Dialect::SQLServer
            ? "Target CHAR_LENGTH counts trailing spaces unlike SQL Server LEN"
            : "Mapped character length function to CHAR_LENGTH"};
  }

  // 5. Substring: SUBSTR / SUBSTRING
  if ((upper == "SUBSTR" || upper == "SUBSTRING") && (arity == 2 || arity == 3)) {
    std::string targetName = "SUBSTRING";
    FidelityLevel fid = FidelityLevel::SemanticallyEquivalent;
    std::string note = "Mapped substring function";
    if (isSqliteTarget(td) || isOracleFamilyTarget(td) || isClickHouseProfile(target))
      targetName = isClickHouseProfile(target) ? "substringUTF8" : "SUBSTR";
    if (arity == 2 && isSqlServerTarget(td)) {
      fid = FidelityLevel::Approximate;
      note = "SQL Server SUBSTRING requires 3 arguments (length synthesized)";
    }
    return CanonicalFunctionMapping{
        CanonicalFunction::Substring, std::move(targetName), identityOrder(arity),
        false, false, fid, std::move(note)};
  }

  // 6. String position: INSTR(hay, needle), STRPOS(hay, needle), CHARINDEX(needle, hay), LOCATE(needle, hay)
  if ((upper == "INSTR" || upper == "STRPOS" || upper == "CHARINDEX" || upper == "LOCATE" ||
       upper == "POSITION") &&
      arity == 2) {
    const bool sourceNeedleFirst = (upper == "CHARINDEX" || upper == "LOCATE");
    const bool targetNeedleFirst = isSqlServerTarget(td);
    const std::vector<std::size_t> order =
        (sourceNeedleFirst == targetNeedleFirst) ? std::vector<std::size_t>{0, 1}
                                                 : std::vector<std::size_t>{1, 0};

    if (isSqlServerTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::StringPosition, "CHARINDEX", order, false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped string search to CHARINDEX(needle, haystack)"};
    }
    if (isPostgresFamilyTarget(td) || isDuckDbProfile(target)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::StringPosition, "STRPOS", order, false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped string search to STRPOS(haystack, needle)"};
    }
    if (isClickHouseProfile(target)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::StringPosition, "positionUTF8", order, false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped string search to ClickHouse positionUTF8(haystack, needle)"};
    }
    return CanonicalFunctionMapping{
        CanonicalFunction::StringPosition, "INSTR", order, false, false,
        FidelityLevel::SemanticallyEquivalent, "Mapped string search to INSTR(haystack, needle)"};
  }

  // 7. Conditional 3-arg IF / IIF -> CASE WHEN ... THEN ... ELSE ... END
  if ((upper == "IF" || upper == "IIF") && arity == 3) {
    return CanonicalFunctionMapping{
        CanonicalFunction::ConditionalIf, "CASE", {0, 1, 2}, true, false,
        FidelityLevel::SemanticallyEquivalent, "Rewrote 3-argument IF/IIF conditional to ANSI CASE WHEN"};
  }

  // 8. Ceiling / Floor / Abs / Power / Round / Mod
  if ((upper == "CEIL" || upper == "CEILING") && arity == 1) {
    const bool useCeiling = isSqlServerTarget(td);
    return CanonicalFunctionMapping{
        CanonicalFunction::Ceiling, useCeiling ? "CEILING" : "CEIL", {0}, false, false,
        FidelityLevel::Exact, "Mapped ceiling function"};
  }
  if ((upper == "LOWER" || upper == "LCASE") && arity == 1) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Lower, "LOWER", {0}, false, false,
        FidelityLevel::Exact, "Portable lowercase string mapping"};
  }
  if ((upper == "UPPER" || upper == "UCASE") && arity == 1) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Upper, "UPPER", {0}, false, false,
        FidelityLevel::Exact, "Portable uppercase string mapping"};
  }
  if (upper == "REPLACE" && arity == 3) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Replace, isClickHouseProfile(target) ? "replaceAll" : "REPLACE",
        {0, 1, 2}, false, false, FidelityLevel::Exact, "Portable substring replacement"};
  }
  if (upper == "ABS" && arity == 1) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Abs, "ABS", {0}, false, false, FidelityLevel::Exact, "Exact ABS"};
  }
  if (upper == "FLOOR" && arity == 1) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Floor, "FLOOR", {0}, false, false, FidelityLevel::Exact, "Exact FLOOR"};
  }
  if ((upper == "POWER" || upper == "POW") && arity == 2) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Power, "POWER", {0, 1}, false, false,
        FidelityLevel::SemanticallyEquivalent, "Portable POWER mapping"};
  }
  if (upper == "ROUND" && (arity == 1 || arity == 2)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Round, "ROUND", identityOrder(arity), false, false,
        FidelityLevel::Approximate, "Half-away-from-zero vs bank rounding depends on engine/type"};
  }
  if (upper == "MOD" && arity == 2 && !isSqlServerTarget(td)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Mod, isClickHouseProfile(target) ? "modulo" : "MOD", {0, 1},
        false, false, FidelityLevel::SemanticallyEquivalent, "Portable MOD modulo mapping"};
  }
  if ((upper == "RAND" || upper == "RANDOM") && arity == 0) {
    const std::string tName = (isPostgresFamilyTarget(td) || isSqliteTarget(td)) ? "RANDOM" : "RAND";
    return CanonicalFunctionMapping{
        CanonicalFunction::Random, tName, {}, false, false,
        FidelityLevel::Approximate, "Random value domain differs ([0,1) float vs 64-bit integer in SQLite)"};
  }
  if (upper == "CONCAT" && arity >= 1 && !isSqliteTarget(td) && !isOracleFamilyTarget(td)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Concat, isClickHouseProfile(target) ? "concat" : "CONCAT",
        identityOrder(arity), false, false, FidelityLevel::Approximate,
        "NULL propagation inside CONCAT differs across MySQL/Oracle vs PostgreSQL/SQL Server"};
  }
  if ((upper == "LEFT" || upper == "RIGHT") && arity == 2 && !isOracleFamilyTarget(td) && !isSqliteTarget(td)) {
    return CanonicalFunctionMapping{
        upper == "LEFT" ? CanonicalFunction::LeftStr : CanonicalFunction::RightStr,
        upper, {0, 1}, false, false, FidelityLevel::SemanticallyEquivalent,
        "Mapped LEFT/RIGHT prefix/suffix helper"};
  }
  if ((upper == "BTRIM" || upper == "TRIM") && (arity == 1 || arity == 2)) {
    if (arity == 1 || isSqliteTarget(td) || isPostgresFamilyTarget(td) || isSqlServerTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::Trim, "TRIM", identityOrder(arity), false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped TRIM whitespace helper"};
    }
  }
  if (upper == "DATE_TRUNC" && arity == 2 &&
      (isPostgresFamilyTarget(td) || isDuckDbProfile(target) || td == Dialect::TiDB)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::DateTrunc, "DATE_TRUNC", {0, 1}, false, false,
        FidelityLevel::Approximate, "Date truncation boundary respects target session timezone"};
  }
  if (upper == "JSON_EXTRACT" && arity == 2) {
    if (isMySqlFamilyTarget(td) || isSqliteTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::JsonExtract, "JSON_EXTRACT", {0, 1}, false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped JSON_EXTRACT(doc, path)"};
    }
    if (isSqlServerTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::JsonExtract, "JSON_VALUE", {0, 1}, false, false,
          FidelityLevel::Approximate, "Mapped JSON_EXTRACT to SQL Server scalar JSON_VALUE"};
    }
  }
  return {};
}

namespace detail {

void applyCanonicalFunctionMatrix(const ModelProgram &model,
                                  ModelStatement &q,
                                  Dialect source,
                                  Dialect target,
                                  DialectProfile targetProfile,
                                  std::size_t statementNumber,
                                  std::size_t nodeLimit,
                                  std::vector<Diagnostic> &errors,
                                  std::unordered_set<ExprId> &rewrittenIds,
                                  std::vector<FidelityEntry> &fidelityEntries) {
  if (source == target && model.sourceProfile(q) == targetProfile)
    return;
  const DialectProfile srcProfile = model.sourceProfile(q);
  const std::size_t initialSize = q.expressions.size();

  for (ExprId id = 1; id < initialSize; ++id) {
    const auto &snap = q.expressions[id];
    std::string rawName;
    if (snap.kind == ExprKind::Call && snap.name.size() == 1 && !snap.routineResolved &&
        (snap.nameQuoted.empty() || !snap.nameQuoted.front()) && !snap.distinct &&
        !snap.extraOrEmpty().window) {
      rawName = snap.name.front();
    } else if (snap.kind == ExprKind::Case && snap.name.size() == 1 &&
               toUpperAscii(snap.name.front()) == "IIF" && snap.operands.size() == 3) {
      rawName = "IIF";
    } else {
      continue;
    }

    const SourceRange origOrigin = snap.origin;
    const ValueType origType = snap.type;
    const TypeId origSqlType = snap.sqlType;
    const std::vector<ExprId> origOperands = snap.operands;

    const auto mapping =
        lookupCanonicalFunctionMapping(srcProfile, targetProfile, rawName, origOperands.size());
    if (!mapping)
      continue;

    const std::string srcUpper = toUpperAscii(rawName);
    if (mapping->emitAsCaseWhen) {
      if (origOperands.size() != 3)
        continue;
      ModelExpression rewritten;
      rewritten.kind = ExprKind::Case;
      rewritten.origin = origOrigin;
      rewritten.type = origType;
      rewritten.sqlType = origSqlType;
      rewritten.value = "searched";
      rewritten.operands = origOperands;
      const auto &cond = q.expressions[rewritten.operands.front()];
      const SourceRange condOrigin = cond.origin;
      const bool looksBoolean =
          cond.kind == ExprKind::Boolean || cond.kind == ExprKind::IsNull ||
          cond.kind == ExprKind::Between || cond.kind == ExprKind::In ||
          cond.kind == ExprKind::TruthTest ||
          (cond.kind == ExprKind::Binary &&
           (cond.value == "=" || cond.value == "<>" || cond.value == "!=" ||
            cond.value == "<" || cond.value == "<=" || cond.value == ">" ||
            cond.value == ">=" || cond.value == "AND" || cond.value == "OR")) ||
          (cond.kind == ExprKind::Unary && cond.value == "NOT");
      if (!looksBoolean && q.expressions.size() + 2 <= nodeLimit) {
        ModelExpression zero;
        zero.kind = ExprKind::Number;
        zero.value = "0";
        zero.type = ValueType::Integer;
        zero.origin = condOrigin;
        const ExprId zeroId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(zero));

        ModelExpression cmp;
        cmp.kind = ExprKind::Binary;
        cmp.value = "<>";
        cmp.type = ValueType::Boolean;
        cmp.origin = condOrigin;
        cmp.operands = {rewritten.operands.front(), zeroId};
        const ExprId cmpId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(cmp));
        rewritten.operands.front() = cmpId;
      }
      q.expressions[id] = std::move(rewritten);
      rewrittenIds.insert(id);
      fidelityEntries.push_back({mapping->fidelity, statementNumber, "function", srcUpper,
                                 "CASE WHEN ... THEN ... ELSE ... END", mapping->note, origOrigin});
      continue;
    }

    if (mapping->emitAsKeyword) {
      if (mapping->canonical == CanonicalFunction::CurrentDate && isSqlServerTarget(target)) {
        if (q.expressions.size() + 1 > nodeLimit) {
          errors.push_back({DiagnosticCode::ResourceLimit, origOrigin,
                            "canonical CURRENT_DATE rewrite exceeds expression limit"});
          return;
        }
        ModelExpression getDate;
        getDate.kind = ExprKind::Call;
        getDate.origin = origOrigin;
        getDate.name = {"GETDATE"};
        getDate.nameQuoted = {false};
        const ExprId callId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(getDate));
        rewrittenIds.insert(callId);

        ModelExpression castExpr;
        castExpr.kind = ExprKind::Cast;
        castExpr.origin = origOrigin;
        castExpr.operands = {callId};
        BasicTypeSpec<std::vector<std::string>> dateType;
        dateType.name = {"DATE"};
        dateType.nameQuoted = {false};
        dateType.origin = origOrigin;
        castExpr.castType =
            std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(dateType));
        q.expressions[id] = std::move(castExpr);
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "function", srcUpper,
                                   "CAST(GETDATE() AS DATE)", mapping->note, origOrigin});
        continue;
      }
      auto &targetExpr = q.expressions[id];
      targetExpr.kind = ExprKind::Call;
      targetExpr.value = "KEYWORD";
      targetExpr.name = {mapping->targetName};
      targetExpr.nameQuoted = {false};
      targetExpr.operands.clear();
      rewrittenIds.insert(id);
      fidelityEntries.push_back({mapping->fidelity, statementNumber, "function", srcUpper,
                                 mapping->targetName, mapping->note, origOrigin});
      continue;
    }

    std::vector<ExprId> reordered;
    reordered.reserve(mapping->argOrder.size());
    bool validOrder = mapping->argOrder.size() == origOperands.size();
    for (const std::size_t idx : mapping->argOrder) {
      if (idx >= origOperands.size()) {
        validOrder = false;
        break;
      }
      reordered.push_back(origOperands[idx]);
    }
    if (!validOrder)
      continue;

    if (mapping->canonical == CanonicalFunction::Substring &&
        reordered.size() == 2 && isSqlServerTarget(target)) {
      if (q.expressions.size() + 1 <= nodeLimit) {
        reordered.push_back(addIntExpr(q, "2147483647"));
      }
    }

    auto &targetExpr = q.expressions[id];
    targetExpr.kind = ExprKind::Call;
    targetExpr.value.clear();
    targetExpr.name = {mapping->targetName};
    targetExpr.nameQuoted = {false};
    targetExpr.operands = std::move(reordered);
    rewrittenIds.insert(id);
    fidelityEntries.push_back({mapping->fidelity, statementNumber, "function", srcUpper,
                               mapping->targetName, mapping->note, origOrigin});
  }
}

bool applyCanonicalDdlColumnMatrix(ModelStatement &q,
                                   BasicColumnSpec<std::string, std::vector<std::string>> &col,
                                   Dialect source,
                                   Dialect target,
                                   DialectProfile targetProfile,
                                   std::size_t statementNumber,
                                   std::vector<FidelityEntry> &fidelityEntries) {
  (void)q;
  auto &type = col.type;
  const std::string rawUpper =
      type.name.empty() ? std::string{} : toUpperAscii(joinQualifiedName(type.name));

  const bool isSerial = rawUpper == "SERIAL" || rawUpper == "SERIAL4" ||
                        rawUpper == "SMALLSERIAL" || rawUpper == "SERIAL2" ||
                        rawUpper == "BIGSERIAL" || rawUpper == "SERIAL8";
  const bool hasIdentity = col.identity != IdentityKind::None || isSerial;

  bool rewritten = false;
  auto setTypeName = [&](std::string name, std::vector<TypeArgument> args = {}) {
    type.name = {std::move(name)};
    type.nameQuoted = {false};
    type.arguments = std::move(args);
    rewritten = true;
  };

  if (isSerial) {
    const bool big = rawUpper == "BIGSERIAL" || rawUpper == "SERIAL8";
    const bool small = rawUpper == "SMALLSERIAL" || rawUpper == "SERIAL2";
    if (isSqliteTarget(target)) {
      setTypeName("INTEGER");
    } else if (isMySqlFamilyTarget(target)) {
      setTypeName(big ? "BIGINT" : small ? "SMALLINT" : "INT");
    } else {
      setTypeName(big ? "BIGINT" : small ? "SMALLINT" : "INTEGER");
    }
  } else if (rawUpper == "INT" || rawUpper == "INTEGER" || rawUpper == "INT4") {
    if (isSqliteTarget(target))
      setTypeName("INTEGER");
    else if (isOracleFamilyTarget(target))
      setTypeName("NUMBER", {TypeArgument{TokenKind::Number, "10"}});
    else
      setTypeName("INTEGER");
  } else if (rawUpper == "BIGINT" || rawUpper == "INT8") {
    if (isSqliteTarget(target))
      setTypeName("INTEGER");
    else if (isOracleFamilyTarget(target))
      setTypeName("NUMBER", {TypeArgument{TokenKind::Number, "19"}});
    else
      setTypeName("BIGINT");
  } else if (rawUpper == "SMALLINT" || rawUpper == "INT2" || rawUpper == "TINYINT") {
    if (isSqliteTarget(target))
      setTypeName("INTEGER");
    else if (isOracleFamilyTarget(target))
      setTypeName("NUMBER", {TypeArgument{TokenKind::Number, "5"}});
    else
      setTypeName("SMALLINT");
  } else if (rawUpper == "BOOLEAN" || rawUpper == "BOOL" || rawUpper == "BIT") {
    if (isSqlServerTarget(target))
      setTypeName("BIT");
    else if (isOracleFamilyTarget(target))
      setTypeName("NUMBER", {TypeArgument{TokenKind::Number, "1"}});
    else
      setTypeName("BOOLEAN");
  } else if (rawUpper == "JSONB" || rawUpper == "JSON") {
    if (isMySqlFamilyTarget(target))
      setTypeName("JSON");
    else if (isPostgresFamilyTarget(target) || isDuckDbProfile(targetProfile))
      setTypeName("JSONB");
    else if (isSqliteTarget(target))
      setTypeName("TEXT");
    else if (isSqlServerTarget(target))
      setTypeName("NVARCHAR", {TypeArgument{TokenKind::Identifier, "MAX"}});
    else if (isOracleFamilyTarget(target))
      setTypeName("CLOB");
  } else if (rawUpper == "BYTEA" || rawUpper == "BLOB" || rawUpper == "LONGBLOB" ||
             rawUpper == "MEDIUMBLOB" || rawUpper == "TINYBLOB" || rawUpper == "VARBINARY") {
    if (isPostgresFamilyTarget(target))
      setTypeName("BYTEA");
    else if (isSqlServerTarget(target))
      setTypeName("VARBINARY", {TypeArgument{TokenKind::Identifier, "MAX"}});
    else if (isOracleFamilyTarget(target) || isSqliteTarget(target) || isMySqlFamilyTarget(target))
      setTypeName("BLOB");
  } else if (rawUpper == "TEXT" || rawUpper == "LONGTEXT" || rawUpper == "MEDIUMTEXT" ||
             rawUpper == "TINYTEXT" || rawUpper == "CLOB" || rawUpper == "NCLOB") {
    if (isSqlServerTarget(target))
      setTypeName("NVARCHAR", {TypeArgument{TokenKind::Identifier, "MAX"}});
    else if (isOracleFamilyTarget(target))
      setTypeName("CLOB");
    else
      setTypeName("TEXT");
  } else if (rawUpper == "VARCHAR" || rawUpper == "VARCHAR2" ||
             rawUpper == "NVARCHAR" || rawUpper == "NVARCHAR2") {
    setTypeName(isOracleFamilyTarget(target) ? "VARCHAR2" : "VARCHAR", std::move(type.arguments));
  } else if (rawUpper == "DOUBLE PRECISION" || rawUpper == "DOUBLE" || rawUpper == "FLOAT8") {
    setTypeName(isOracleFamilyTarget(target) ? "BINARY_DOUBLE" :
                isSqlServerTarget(target) ? "FLOAT" : "DOUBLE PRECISION");
  } else if (rawUpper == "NUMERIC" || rawUpper == "DECIMAL" || rawUpper == "NUMBER") {
    if (isSqliteTarget(target))
      setTypeName("REAL");
    else
      setTypeName(isOracleFamilyTarget(target) ? "NUMBER" : "DECIMAL", std::move(type.arguments));
  } else if (rawUpper == "TIMESTAMP" || rawUpper == "DATETIME" || rawUpper == "DATETIME2") {
    if (isSqlServerTarget(target))
      setTypeName("DATETIME2");
    else if (isMySqlFamilyTarget(target))
      setTypeName("DATETIME");
    else if (isSqliteTarget(target))
      setTypeName("TEXT");
    else
      setTypeName("TIMESTAMP");
  } else if (rawUpper == "DATE") {
    if (isSqliteTarget(target))
      setTypeName("TEXT");
    else
      setTypeName("DATE");
  } else if (rawUpper == "UUID" || rawUpper == "UNIQUEIDENTIFIER") {
    if (isPostgresFamilyTarget(target))
      setTypeName("UUID");
    else if (isSqlServerTarget(target))
      setTypeName("UNIQUEIDENTIFIER");
    else
      setTypeName("VARCHAR", {TypeArgument{TokenKind::Number, "36"}});
  }

  if (rewritten) {
    const std::string afterSpelling = joinQualifiedName(type.name);
    const FidelityLevel lvl =
        (isSqliteTarget(target) && (rawUpper == "NUMERIC" || rawUpper == "DECIMAL" || rawUpper == "TIMESTAMP")) ||
                rawUpper == "JSONB"
            ? FidelityLevel::Approximate
            : FidelityLevel::SemanticallyEquivalent;
    fidelityEntries.push_back({lvl, statementNumber, "type", rawUpper, afterSpelling,
                               "Mapped DDL column type " + rawUpper + " to " + afterSpelling,
                               type.origin});
  }

  if (hasIdentity && source != target) {
    const IdentityKind beforeId = col.identity;
    if (isSqliteTarget(target)) {
      col.identity = IdentityKind::None;
      col.identityStart = 0;
      col.identityIncrement = 0;
      if (toUpperAscii(joinQualifiedName(type.name)) != "INTEGER") {
        setTypeName("INTEGER");
      }
      fidelityEntries.push_back({FidelityLevel::SemanticallyEquivalent, statementNumber, "ddl",
                                 "IDENTITY/AUTO_INCREMENT", "INTEGER",
                                 "Mapped identity column to SQLite INTEGER PRIMARY KEY rowid affinity",
                                 col.origin});
    } else if (isMySqlFamilyTarget(target)) {
      col.identity = IdentityKind::AutoIncrement;
      col.identityStart = 0;
      col.identityIncrement = 0;
      fidelityEntries.push_back({FidelityLevel::SemanticallyEquivalent, statementNumber, "ddl",
                                 "IDENTITY/SERIAL", "AUTO_INCREMENT",
                                 "Mapped identity column to MySQL AUTO_INCREMENT", col.origin});
    } else if (isSqlServerTarget(target)) {
      col.identity = IdentityKind::Identity;
      if (beforeId != IdentityKind::Identity) {
        col.identityStart = 0;
        col.identityIncrement = 0;
      }
      fidelityEntries.push_back({FidelityLevel::SemanticallyEquivalent, statementNumber, "ddl",
                                 "AUTO_INCREMENT/SERIAL", "IDENTITY",
                                 "Mapped identity column to SQL Server IDENTITY", col.origin});
    } else if (isPostgresFamilyTarget(target) || isOracleFamilyTarget(target)) {
      col.identity = IdentityKind::GeneratedByDefault;
      if (beforeId != IdentityKind::GeneratedAlways && beforeId != IdentityKind::GeneratedByDefault) {
        col.identityStart = 0;
        col.identityIncrement = 0;
      }
      fidelityEntries.push_back({FidelityLevel::SemanticallyEquivalent, statementNumber, "ddl",
                                 "AUTO_INCREMENT/IDENTITY", "GENERATED BY DEFAULT AS IDENTITY",
                                 "Mapped identity column to ANSI GENERATED BY DEFAULT AS IDENTITY",
                                 col.origin});
    }
  }

  if (col.comment || !col.collation.empty() || !col.characterSet.empty()) {
    col.comment.reset();
    col.collation.clear();
    col.characterSet.clear();
    fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "ddl",
                               "column comment/charset/collation", "(omitted)",
                               "Stripped source-specific column metadata for cross-dialect DDL portability",
                               col.origin});
  }
  return rewritten;
}

void stripUnsupportedDdlMetadataForMatrix(ModelStatement &q,
                                         Dialect source,
                                         Dialect target,
                                         std::size_t statementNumber,
                                         std::vector<FidelityEntry> &fidelityEntries) {
  if (!q.ddl || source == target)
    return;
  auto &d = *q.ddl;
  if (!d.engine.empty() || !d.characterSet.empty() || !d.collation.empty() ||
      !d.tablespace.empty() || d.tableComment) {
    d.engine.clear();
    d.characterSet.clear();
    d.collation.clear();
    d.tablespace.clear();
    d.tableComment.reset();
    fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "ddl",
                               "table storage/charset/comment options", "(omitted)",
                               "Stripped source-specific table storage options (ENGINE/CHARSET/COMMENT) for target DDL",
                               q.origin});
  }
}

void finalizeConversionFidelity(ConversionResult &result,
                                std::vector<FidelityEntry> matrixEntries) {
  ConversionFidelityReport report;
  report.entries = std::move(matrixEntries);

  for (const auto &ch : result.changes) {
    FidelityLevel lvl = FidelityLevel::SemanticallyEquivalent;
    std::string cat = "rewrite";
    if (ch.kind == ConversionChangeKind::Type)
      cat = "type";
    else if (ch.kind == ConversionChangeKind::Pagination)
      cat = "pagination";
    else if (ch.kind == ConversionChangeKind::NullOrdering)
      cat = "ordering";
    else if (ch.kind == ConversionChangeKind::DdlCommit) {
      cat = "transaction";
      lvl = FidelityLevel::Approximate;
    } else if (ch.kind == ConversionChangeKind::Qualifier) {
      cat = "qualifier";
      lvl = FidelityLevel::Exact;
    }
    const bool alreadyCovered = std::any_of(report.entries.begin(), report.entries.end(),
        [&](const FidelityEntry &e) {
          return e.statement == ch.statement && e.range.begin == ch.origin.begin &&
                 e.range.end == ch.origin.end && e.sourceConstruct == ch.before;
        });
    if (!alreadyCovered) {
      report.entries.push_back({lvl, ch.statement, std::move(cat), ch.before, ch.after,
                                "Converted " + ch.before + " -> " + ch.after, ch.origin});
    }
  }

  for (const auto &out : result.statementOutcomes) {
    if (out.disposition == ConversionDisposition::Degraded) {
      report.entries.push_back({FidelityLevel::ManualReviewRequired, out.statement, "statement",
                                "statement", "degraded",
                                out.diagnostics.empty() ? "Degraded statement translation"
                                                        : out.diagnostics.front().message,
                                out.origin});
    } else if (out.disposition == ConversionDisposition::ManualRequired) {
      report.entries.push_back({FidelityLevel::Unsupported, out.statement, "statement",
                                "statement", "manual_required",
                                out.diagnostics.empty() ? "Manual migration required"
                                                        : out.diagnostics.front().message,
                                out.origin});
    }
  }

  for (const auto &diag : result.diagnostics) {
    if (result.statementOutcomes.empty() || result.manualStatements == 0) {
      report.entries.push_back({FidelityLevel::Unsupported, 1, "diagnostic",
                                "statement", "unsupported", diag.message, diag.range});
    }
  }

  FidelityLevel worst = FidelityLevel::Exact;
  const auto rank = [](FidelityLevel l) {
    switch (l) {
    case FidelityLevel::Exact: return 0;
    case FidelityLevel::SemanticallyEquivalent: return 1;
    case FidelityLevel::Approximate: return 2;
    case FidelityLevel::ManualReviewRequired: return 3;
    case FidelityLevel::Unsupported: return 4;
    }
    return 0;
  };

  for (const auto &entry : report.entries) {
    if (rank(entry.level) > rank(worst))
      worst = entry.level;
    switch (entry.level) {
    case FidelityLevel::Exact: ++report.exactCount; break;
    case FidelityLevel::SemanticallyEquivalent: ++report.equivalentCount; break;
    case FidelityLevel::Approximate: ++report.approximateCount; break;
    case FidelityLevel::ManualReviewRequired: ++report.manualReviewCount; break;
    case FidelityLevel::Unsupported: ++report.unsupportedCount; break;
    }
  }
  if (report.entries.empty() && result.targetValidated)
    report.exactCount = std::max<std::size_t>(1, result.statementOutcomes.size());
  report.overall = worst;
  result.fidelity = std::move(report);
}

} // namespace detail
} // namespace quesail::sql::compiler
