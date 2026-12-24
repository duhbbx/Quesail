#include "quesail/sql/compiler/conversion_matrix.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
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
  return dialectSpecFor(d).isFamily(DialectFamily::MySql);
}

bool isOracleFamilyTarget(Dialect d) {
  return dialectSpecFor(d).isFamily(DialectFamily::Oracle);
}

bool isPostgresFamilyTarget(Dialect d) {
  return dialectSpecFor(d).isFamily(DialectFamily::Postgres);
}

bool isSqliteTarget(Dialect d) {
  return dialectSpecFor(d).isFamily(DialectFamily::Sqlite);
}

bool isSqlServerTarget(Dialect d) {
  return dialectSpecFor(d).isFamily(DialectFamily::SqlServer);
}



ExprId addIntExpr(ModelStatement &q, std::string digits) {
  ModelExpression expr;
  expr.kind = ExprKind::Number;
  expr.value = std::move(digits);
  expr.type = ValueType::Integer;
  q.expressions.push_back(std::move(expr));
  return static_cast<ExprId>(q.expressions.size() - 1);
}

ExprId addStringExpr(ModelStatement &q, std::string val, SourceRange origin) {
  ModelExpression expr;
  expr.kind = ExprKind::String;
  expr.value = std::move(val);
  expr.type = ValueType::String;
  expr.origin = origin;
  q.expressions.push_back(std::move(expr));
  return static_cast<ExprId>(q.expressions.size() - 1);
}

ModelExpression makeCastExpr(ExprId operand, std::string typeName, SourceRange origin) {
  ModelExpression castExpr;
  castExpr.kind = ExprKind::Cast;
  castExpr.origin = origin;
  castExpr.operands = {operand};
  BasicTypeSpec<std::vector<std::string>> spec;
  spec.name = {std::move(typeName)};
  spec.nameQuoted = {false};
  spec.origin = origin;
  castExpr.castType =
      std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(spec));
  return castExpr;
}

std::optional<std::vector<std::string>> parseSimpleJsonPath(std::string_view path) {
  if (path.size() < 3 || path[0] != '$' || path[1] != '.')
    return std::nullopt;
  std::vector<std::string> keys;
  std::size_t pos = 2;
  while (pos < path.size()) {
    const std::size_t dot = path.find('.', pos);
    const std::string_view seg =
        dot == std::string_view::npos ? path.substr(pos) : path.substr(pos, dot - pos);
    if (seg.empty() || seg.find('*') != std::string_view::npos ||
        seg.find('[') != std::string_view::npos || seg.find(']') != std::string_view::npos ||
        seg.find(' ') != std::string_view::npos)
      return std::nullopt;
    keys.emplace_back(seg);
    if (dot == std::string_view::npos)
      break;
    pos = dot + 1;
    if (pos == path.size())
      return std::nullopt;
  }
  return keys.empty() ? std::nullopt : std::optional<std::vector<std::string>>{std::move(keys)};
}

std::optional<std::string> translateMysqlDateFormatToPg(std::string_view fmt) {
  std::string out;
  out.reserve(fmt.size() * 2);
  for (std::size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%') {
      out.push_back(fmt[i]);
      continue;
    }
    if (i + 1 >= fmt.size())
      return std::nullopt;
    const char spec = fmt[++i];
    switch (spec) {
    case 'Y': out += "YYYY"; break;
    case 'y': out += "YY"; break;
    case 'm': out += "MM"; break;
    case 'd': out += "DD"; break;
    case 'H': out += "HH24"; break;
    case 'I': out += "HH12"; break;
    case 'i': out += "MI"; break;
    case 's':
    case 'S': out += "SS"; break;
    case '%': out.push_back('%'); break;
    default: return std::nullopt;
    }
  }
  return out;
}

std::string_view sqliteExtractFormat(std::string_view part) {
  if (part == "YEAR") return "%Y";
  if (part == "MONTH") return "%m";
  if (part == "DAY") return "%d";
  if (part == "HOUR") return "%H";
  if (part == "MINUTE") return "%M";
  if (part == "SECOND") return "%S";
  return {};
}

bool exprUsesExcluded(const ModelStatement &q, ExprId id, std::size_t depth = 0) {
  if (!id || id >= q.expressions.size() || depth > 64)
    return false;
  const auto &e = q.expressions[id];
  if (e.kind == ExprKind::Name && e.name.size() >= 2 &&
      toUpperAscii(e.name.front()) == "EXCLUDED")
    return true;
  for (const ExprId child : e.operands) {
    if (exprUsesExcluded(q, child, depth + 1))
      return true;
  }
  return false;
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
      {CanonicalFunction::DateAdd, "DATE_ADD", 2, 3},
      {CanonicalFunction::DateDiff, "DATEDIFF", 2, 3},
      {CanonicalFunction::DateFormat, "DATE_FORMAT", 2, 2},
      {CanonicalFunction::ExtractPart, "EXTRACT", 1, 1},
      {CanonicalFunction::ConcatWs, "CONCAT_WS", 2, 16},
      {CanonicalFunction::Ltrim, "LTRIM", 1, 2},
      {CanonicalFunction::Rtrim, "RTRIM", 1, 2},
      {CanonicalFunction::Lpad, "LPAD", 2, 3},
      {CanonicalFunction::Rpad, "RPAD", 2, 3},
      {CanonicalFunction::Reverse, "REVERSE", 1, 1},
      {CanonicalFunction::Repeat, "REPEAT", 2, 2},
      {CanonicalFunction::RegexpLike, "REGEXP_LIKE", 2, 2},
      {CanonicalFunction::RegexpReplace, "REGEXP_REPLACE", 3, 4},
      {CanonicalFunction::NullIf, "NULLIF", 2, 2},
      {CanonicalFunction::Greatest, "GREATEST", 2, 16},
      {CanonicalFunction::Least, "LEAST", 2, 16},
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
    if (dialectConversionTraits(source.dialect).supportsIsNullFunc && upper == "ISNULL") {
      fid = FidelityLevel::Approximate;
      note = "COALESCE widens result types via ANSI precedence whereas SQL Server ISNULL keeps the first operand type";
    } else if (dialectSpecFor(source.dialect).isFamily(DialectFamily::Oracle) && upper == "NVL") {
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
    if (dialectConversionTraits(target).isClickHouseAnalytics) {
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
    if (dialectConversionTraits(target).isClickHouseAnalytics) {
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
      const bool trailingNote = dialectConversionTraits(source.dialect).supportsLenFunc && upper == "LEN";
      return CanonicalFunctionMapping{
          CanonicalFunction::StringLength, "LENGTH", {0}, false, false,
          trailingNote ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
          trailingNote ? "SQLite/Oracle LENGTH counts trailing spaces unlike SQL Server LEN"
                       : "Mapped string length function to LENGTH"};
    }
    const bool clickHouse = dialectConversionTraits(target).isClickHouseAnalytics;
    return CanonicalFunctionMapping{
        CanonicalFunction::StringLength, clickHouse ? "lengthUTF8" : "CHAR_LENGTH", {0}, false, false,
        dialectConversionTraits(source.dialect).usesSqlServerLenSemantics ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
        dialectConversionTraits(source.dialect).usesSqlServerLenSemantics
            ? "Target CHAR_LENGTH counts trailing spaces unlike SQL Server LEN"
            : "Mapped character length function to CHAR_LENGTH"};
  }

  // 5. Substring: SUBSTR / SUBSTRING
  if ((upper == "SUBSTR" || upper == "SUBSTRING") && (arity == 2 || arity == 3)) {
    std::string targetName = "SUBSTRING";
    FidelityLevel fid = FidelityLevel::SemanticallyEquivalent;
    std::string note = "Mapped substring function";
    if (isSqliteTarget(td) || isOracleFamilyTarget(td) || dialectConversionTraits(target).isClickHouseAnalytics)
      targetName = dialectConversionTraits(target).isClickHouseAnalytics ? "substringUTF8" : "SUBSTR";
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
    if (isPostgresFamilyTarget(td) || dialectConversionTraits(target).isDuckDbAnalytics) {
      return CanonicalFunctionMapping{
          CanonicalFunction::StringPosition, "STRPOS", order, false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped string search to STRPOS(haystack, needle)"};
    }
    if (dialectConversionTraits(target).isClickHouseAnalytics) {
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
        CanonicalFunction::Replace, dialectConversionTraits(target).isClickHouseAnalytics ? "replaceAll" : "REPLACE",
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
        CanonicalFunction::Mod, dialectConversionTraits(target).isClickHouseAnalytics ? "modulo" : "MOD", {0, 1},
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
        CanonicalFunction::Concat, dialectConversionTraits(target).isClickHouseAnalytics ? "concat" : "CONCAT",
        identityOrder(arity), false, false, FidelityLevel::Approximate,
        "NULL propagation inside CONCAT differs across MySQL/Oracle vs PostgreSQL/SQL Server"};
  }
  if (upper == "CONCAT" && arity >= 2 && (isSqliteTarget(td) || isOracleFamilyTarget(td))) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Concat, "||", identityOrder(arity), false, false,
        FidelityLevel::Approximate, "Lowered multi-arg CONCAT to concatenation operator ||"};
  }
  if ((upper == "CONCAT_WS") && arity >= 2 &&
      (isPostgresFamilyTarget(td) || isMySqlFamilyTarget(td) || isSqlServerTarget(td) ||
       dialectConversionTraits(target).isDuckDbAnalytics)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::ConcatWs, "CONCAT_WS", identityOrder(arity), false, false,
        FidelityLevel::Approximate, "Mapped CONCAT_WS separator join"};
  }
  if ((upper == "LEFT" || upper == "RIGHT") && arity == 2 && !isOracleFamilyTarget(td) && !isSqliteTarget(td)) {
    return CanonicalFunctionMapping{
        upper == "LEFT" ? CanonicalFunction::LeftStr : CanonicalFunction::RightStr,
        upper, {0, 1}, false, false, FidelityLevel::SemanticallyEquivalent,
        "Mapped LEFT/RIGHT prefix/suffix helper"};
  }
  if ((upper == "LEFT" || upper == "RIGHT") && arity == 2 &&
      (isSqliteTarget(td) || isOracleFamilyTarget(td))) {
    return CanonicalFunctionMapping{
        upper == "LEFT" ? CanonicalFunction::LeftStr : CanonicalFunction::RightStr,
        "SUBSTR", {0, 1}, false, false,
        upper == "LEFT" ? FidelityLevel::SemanticallyEquivalent : FidelityLevel::Approximate,
        upper == "LEFT" ? "Lowered LEFT(s, n) to SUBSTR(s, 1, n)"
                        : "Lowered RIGHT(s, n) to SUBSTR(s, -n) for positive lengths"};
  }
  if ((upper == "LTRIM" || upper == "RTRIM") && (arity == 1 || arity == 2)) {
    if (arity == 1 || isSqliteTarget(td) || isPostgresFamilyTarget(td) || isOracleFamilyTarget(td)) {
      return CanonicalFunctionMapping{
          upper == "LTRIM" ? CanonicalFunction::Ltrim : CanonicalFunction::Rtrim,
          upper, identityOrder(arity), false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped directional trim helper"};
    }
  }
  if ((upper == "LPAD" || upper == "RPAD") && (arity == 2 || arity == 3) &&
      (isPostgresFamilyTarget(td) || isMySqlFamilyTarget(td) || isOracleFamilyTarget(td) ||
       dialectConversionTraits(target).isDuckDbAnalytics)) {
    return CanonicalFunctionMapping{
        upper == "LPAD" ? CanonicalFunction::Lpad : CanonicalFunction::Rpad,
        upper, identityOrder(arity), false, false,
        FidelityLevel::SemanticallyEquivalent, "Mapped LPAD/RPAD padding helper"};
  }
  if (upper == "REVERSE" && arity == 1 && !isSqliteTarget(td)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Reverse, dialectConversionTraits(target).isClickHouseAnalytics ? "reverseUTF8" : "REVERSE",
        {0}, false, false, FidelityLevel::SemanticallyEquivalent, "Mapped string reversal"};
  }
  if ((upper == "REPEAT" || upper == "REPLICATE") && arity == 2 && !isSqliteTarget(td)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::Repeat, isSqlServerTarget(td) ? "REPLICATE" : "REPEAT",
        {0, 1}, false, false, FidelityLevel::SemanticallyEquivalent, "Mapped REPEAT/REPLICATE"};
  }
  if (upper == "REGEXP_REPLACE" && (arity == 3 || arity == 4) &&
      (isPostgresFamilyTarget(td) || isMySqlFamilyTarget(td) || isOracleFamilyTarget(td) ||
       dialectConversionTraits(target).isClickHouseAnalytics)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::RegexpReplace,
        dialectConversionTraits(target).isClickHouseAnalytics ? "replaceRegexpAll" : "REGEXP_REPLACE",
        identityOrder(arity), false, false, FidelityLevel::Approximate,
        "Regex engine syntax and flag defaults differ across dialects"};
  }
  if (upper == "REGEXP_LIKE" && arity == 2 &&
      (isPostgresFamilyTarget(td) || isMySqlFamilyTarget(td) || isOracleFamilyTarget(td) ||
       dialectConversionTraits(target).isClickHouseAnalytics)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::RegexpLike,
        dialectConversionTraits(target).isClickHouseAnalytics ? "match" : "REGEXP_LIKE",
        {0, 1}, false, false, FidelityLevel::Approximate,
        "Regex matching flags and dialect syntax vary across engines"};
  }
  if (upper == "NULLIF" && arity == 2) {
    return CanonicalFunctionMapping{
        CanonicalFunction::NullIf, "NULLIF", {0, 1}, false, false,
        FidelityLevel::Exact, "Exact ANSI NULLIF mapping"};
  }
  if ((upper == "GREATEST" || upper == "LEAST") && arity >= 2 && isSqliteTarget(td)) {
    return CanonicalFunctionMapping{
        upper == "GREATEST" ? CanonicalFunction::Greatest : CanonicalFunction::Least,
        upper == "GREATEST" ? "MAX" : "MIN", identityOrder(arity), false, false,
        FidelityLevel::Approximate,
        "SQLite scalar MAX/MIN propagate NULL if any argument is NULL"};
  }
  if ((upper == "BTRIM" || upper == "TRIM") && (arity == 1 || arity == 2)) {
    if (arity == 1 || isSqliteTarget(td) || isPostgresFamilyTarget(td) || isSqlServerTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::Trim, "TRIM", identityOrder(arity), false, false,
          FidelityLevel::SemanticallyEquivalent, "Mapped TRIM whitespace helper"};
    }
  }
  if ((upper == "YEAR" || upper == "MONTH" || upper == "DAY" ||
       upper == "HOUR" || upper == "MINUTE" || upper == "SECOND") && arity == 1) {
    if (isSqliteTarget(td) || isPostgresFamilyTarget(td) || isOracleFamilyTarget(td) ||
        isMySqlFamilyTarget(td) || dialectConversionTraits(target).isDuckDbAnalytics) {
      return CanonicalFunctionMapping{
          CanonicalFunction::ExtractPart, "EXTRACT", {0}, false, false,
          isSqliteTarget(td) ? FidelityLevel::Approximate : FidelityLevel::SemanticallyEquivalent,
          isSqliteTarget(td) ? "Lowered datetime part function to CAST(STRFTIME(...) AS INTEGER)"
                             : "Rewrote datetime part function to ANSI EXTRACT"};
    }
  }
  if (upper == "DATEDIFF" && arity == 2 && (isSqliteTarget(td) || isPostgresFamilyTarget(td))) {
    return CanonicalFunctionMapping{
        CanonicalFunction::DateDiff, isSqliteTarget(td) ? "JULIANDAY" : "DATE",
        {0, 1}, false, false, FidelityLevel::Approximate,
        "Day-precision date difference (timezone and time-of-day rounding may differ)"};
  }
  if (upper == "DATE_FORMAT" && arity == 2) {
    if (isSqliteTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::DateFormat, "STRFTIME", {1, 0}, false, false,
          FidelityLevel::Approximate, "Mapped MySQL DATE_FORMAT to SQLite STRFTIME(format, expr)"};
    }
    if (isPostgresFamilyTarget(td) || isOracleFamilyTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::DateFormat, "TO_CHAR", {0, 1}, false, false,
          FidelityLevel::Approximate, "Translated MySQL format string to TO_CHAR format pattern"};
    }
  }
  if (upper == "STRFTIME" && arity == 2 && isMySqlFamilyTarget(td)) {
    return CanonicalFunctionMapping{
        CanonicalFunction::DateFormat, "DATE_FORMAT", {1, 0}, false, false,
        FidelityLevel::Approximate, "Mapped SQLite STRFTIME to MySQL DATE_FORMAT(expr, format)"};
  }
  if (upper == "DATE_TRUNC" && arity == 2 &&
      dialectConversionTraits(target).supportsDateTruncTarget) {
    return CanonicalFunctionMapping{
        CanonicalFunction::DateTrunc, "DATE_TRUNC", {0, 1}, false, false,
        FidelityLevel::Approximate, "Date truncation boundary respects target session timezone"};
  }
  if ((upper == "JSON_EXTRACT" || upper == "JSON_VALUE") && arity == 2) {
    if (isSqliteTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::JsonExtract, "JSON_EXTRACT", {0, 1}, false, false,
          FidelityLevel::Approximate, "Mapped JSON path extraction to SQLite JSON_EXTRACT(doc, path)"};
    }
    if (isMySqlFamilyTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::JsonExtract,
          upper == "JSON_VALUE" ? "JSON_UNQUOTE" : "JSON_EXTRACT",
          {0, 1}, false, false, FidelityLevel::Approximate,
          "Mapped JSON path lookup to MySQL JSON_EXTRACT"};
    }
    if (isSqlServerTarget(td) || isOracleFamilyTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::JsonExtract, "JSON_VALUE", {0, 1}, false, false,
          FidelityLevel::Approximate, "Mapped JSON path extraction to scalar JSON_VALUE"};
    }
    if (isPostgresFamilyTarget(td)) {
      return CanonicalFunctionMapping{
          CanonicalFunction::JsonExtract, "JSON_EXTRACT_PATH_TEXT", {0, 1}, false, false,
          FidelityLevel::Approximate, "Lowered literal $.a.b JSON path to PostgreSQL JSON_EXTRACT_PATH_TEXT"};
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

    if (mapping->canonical == CanonicalFunction::ExtractPart && origOperands.size() == 1) {
      if (isSqliteTarget(target)) {
        const auto fmt = sqliteExtractFormat(srcUpper);
        if (fmt.empty() || q.expressions.size() + 3 > nodeLimit)
          continue;
        const ExprId fmtId = addStringExpr(q, std::string(fmt), origOrigin);
        ModelExpression strf;
        strf.kind = ExprKind::Call;
        strf.origin = origOrigin;
        strf.name = {"STRFTIME"};
        strf.nameQuoted = {false};
        strf.operands = {fmtId, origOperands[0]};
        const ExprId strfId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(strf));
        rewrittenIds.insert(strfId);
        q.expressions[id] = makeCastExpr(strfId, "INTEGER", origOrigin);
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "datetime", srcUpper,
                                   "CAST(STRFTIME(...) AS INTEGER)", mapping->note, origOrigin});
      } else {
        ModelExpression ext;
        ext.kind = ExprKind::Extract;
        ext.origin = origOrigin;
        ext.value = srcUpper;
        ext.type = ValueType::Integer;
        ext.operands = {origOperands[0]};
        q.expressions[id] = std::move(ext);
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "datetime", srcUpper,
                                   "EXTRACT(" + srcUpper + " FROM ...)", mapping->note, origOrigin});
      }
      continue;
    }

    if (mapping->canonical == CanonicalFunction::DateDiff && origOperands.size() == 2) {
      if (isSqliteTarget(target)) {
        if (q.expressions.size() + 4 > nodeLimit)
          continue;
        auto makeJulian = [&](ExprId arg) {
          ModelExpression j;
          j.kind = ExprKind::Call;
          j.origin = origOrigin;
          j.name = {"JULIANDAY"};
          j.nameQuoted = {false};
          j.operands = {arg};
          q.expressions.push_back(std::move(j));
          const ExprId jId = static_cast<ExprId>(q.expressions.size() - 1);
          rewrittenIds.insert(jId);
          return jId;
        };
        const ExprId j1 = makeJulian(origOperands[0]);
        const ExprId j2 = makeJulian(origOperands[1]);
        ModelExpression diff;
        diff.kind = ExprKind::Binary;
        diff.value = "-";
        diff.origin = origOrigin;
        diff.operands = {j1, j2};
        const ExprId diffId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(diff));
        rewrittenIds.insert(diffId);
        q.expressions[id] = makeCastExpr(diffId, "INTEGER", origOrigin);
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "datetime", srcUpper,
                                   "CAST(JULIANDAY(...) - JULIANDAY(...) AS INTEGER)",
                                   mapping->note, origOrigin});
      } else if (isPostgresFamilyTarget(target)) {
        if (q.expressions.size() + 3 > nodeLimit)
          continue;
        const ExprId d1 = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(makeCastExpr(origOperands[0], "DATE", origOrigin));
        rewrittenIds.insert(d1);
        const ExprId d2 = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(makeCastExpr(origOperands[1], "DATE", origOrigin));
        rewrittenIds.insert(d2);
        ModelExpression diff;
        diff.kind = ExprKind::Binary;
        diff.value = "-";
        diff.type = ValueType::Integer;
        diff.origin = origOrigin;
        diff.operands = {d1, d2};
        q.expressions[id] = std::move(diff);
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "datetime", srcUpper,
                                   "CAST(... AS DATE) - CAST(... AS DATE)",
                                   mapping->note, origOrigin});
      }
      continue;
    }

    if (mapping->canonical == CanonicalFunction::DateFormat && origOperands.size() == 2 &&
        (isPostgresFamilyTarget(target) || isOracleFamilyTarget(target))) {
      const auto &fmtExpr = q.expressions[origOperands[1]];
      if (fmtExpr.kind != ExprKind::String)
        continue;
      const auto translated = translateMysqlDateFormatToPg(fmtExpr.value);
      if (!translated || q.expressions.size() + 2 > nodeLimit)
        continue;
      const ExprId fmtId = addStringExpr(q, *translated, fmtExpr.origin);
      auto &targetExpr = q.expressions[id];
      targetExpr.kind = ExprKind::Call;
      targetExpr.value.clear();
      targetExpr.name = {"TO_CHAR"};
      targetExpr.nameQuoted = {false};
      targetExpr.operands = {origOperands[0], fmtId};
      rewrittenIds.insert(id);
      fidelityEntries.push_back({mapping->fidelity, statementNumber, "datetime", srcUpper,
                                 "TO_CHAR", mapping->note, origOrigin});
      continue;
    }

    if ((mapping->canonical == CanonicalFunction::LeftStr ||
         mapping->canonical == CanonicalFunction::RightStr) &&
        (isSqliteTarget(target) || isOracleFamilyTarget(target)) && origOperands.size() == 2) {
      if (q.expressions.size() + 2 > nodeLimit)
        continue;
      std::vector<ExprId> nextOps;
      if (mapping->canonical == CanonicalFunction::LeftStr) {
        const ExprId oneId = addIntExpr(q, "1");
        nextOps = {origOperands[0], oneId, origOperands[1]};
      } else {
        ModelExpression neg;
        neg.kind = ExprKind::Unary;
        neg.value = "-";
        neg.origin = origOrigin;
        neg.operands = {origOperands[1]};
        const ExprId negId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(neg));
        rewrittenIds.insert(negId);
        nextOps = {origOperands[0], negId};
      }
      auto &targetExpr = q.expressions[id];
      targetExpr.kind = ExprKind::Call;
      targetExpr.value.clear();
      targetExpr.name = {"SUBSTR"};
      targetExpr.nameQuoted = {false};
      targetExpr.operands = std::move(nextOps);
      rewrittenIds.insert(id);
      fidelityEntries.push_back({mapping->fidelity, statementNumber, "string", srcUpper,
                                 "SUBSTR", mapping->note, origOrigin});
      continue;
    }

    if (mapping->canonical == CanonicalFunction::Concat &&
        (isSqliteTarget(target) || isOracleFamilyTarget(target)) && origOperands.size() >= 2) {
      if (q.expressions.size() + origOperands.size() * 3 > nodeLimit)
        continue;
      std::vector<ExprId> parts;
      parts.reserve(origOperands.size());
      for (const ExprId op : origOperands) {
        if (dialectSpecFor(srcProfile).isFamily(DialectFamily::Postgres) && isSqliteTarget(target)) {
          const ExprId emptyId = addStringExpr(q, "", origOrigin);
          ModelExpression coal;
          coal.kind = ExprKind::Call;
          coal.name = {"COALESCE"};
          coal.nameQuoted = {false};
          coal.origin = origOrigin;
          coal.operands = {op, emptyId};
          q.expressions.push_back(std::move(coal));
          const ExprId coalId = static_cast<ExprId>(q.expressions.size() - 1);
          rewrittenIds.insert(coalId);
          parts.push_back(coalId);
        } else {
          parts.push_back(op);
        }
      }
      ExprId acc = parts.front();
      for (std::size_t k = 1; k + 1 < parts.size(); ++k) {
        ModelExpression bin;
        bin.kind = ExprKind::Binary;
        bin.value = "CONCAT";
        bin.type = ValueType::String;
        bin.origin = origOrigin;
        bin.operands = {acc, parts[k]};
        q.expressions.push_back(std::move(bin));
        acc = static_cast<ExprId>(q.expressions.size() - 1);
        rewrittenIds.insert(acc);
      }
      ModelExpression rootCat;
      rootCat.kind = ExprKind::Binary;
      rootCat.value = "CONCAT";
      rootCat.type = ValueType::String;
      rootCat.origin = origOrigin;
      rootCat.operands = {acc, parts.back()};
      q.expressions[id] = std::move(rootCat);
      rewrittenIds.insert(id);
      fidelityEntries.push_back({mapping->fidelity, statementNumber, "string", srcUpper,
                                 "||", mapping->note, origOrigin});
      continue;
    }

    if (mapping->canonical == CanonicalFunction::JsonExtract && origOperands.size() == 2) {
      if (isPostgresFamilyTarget(target)) {
        const auto &pathExpr = q.expressions[origOperands[1]];
        if (pathExpr.kind != ExprKind::String)
          continue;
        const auto keys = parseSimpleJsonPath(pathExpr.value);
        if (!keys || q.expressions.size() + keys->size() + 1 > nodeLimit)
          continue;
        std::vector<ExprId> argsOut{origOperands[0]};
        for (const auto &k : *keys)
          argsOut.push_back(addStringExpr(q, k, pathExpr.origin));
        auto &targetExpr = q.expressions[id];
        targetExpr.kind = ExprKind::Call;
        targetExpr.value.clear();
        targetExpr.name = {"JSON_EXTRACT_PATH_TEXT"};
        targetExpr.nameQuoted = {false};
        targetExpr.operands = std::move(argsOut);
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "json", srcUpper,
                                   "JSON_EXTRACT_PATH_TEXT", mapping->note, origOrigin});
        continue;
      }
      if (isMySqlFamilyTarget(target) && srcUpper == "JSON_VALUE") {
        if (q.expressions.size() + 2 > nodeLimit)
          continue;
        ModelExpression ext;
        ext.kind = ExprKind::Call;
        ext.origin = origOrigin;
        ext.name = {"JSON_EXTRACT"};
        ext.nameQuoted = {false};
        ext.operands = origOperands;
        const ExprId extId = static_cast<ExprId>(q.expressions.size());
        q.expressions.push_back(std::move(ext));
        rewrittenIds.insert(extId);
        auto &targetExpr = q.expressions[id];
        targetExpr.kind = ExprKind::Call;
        targetExpr.value.clear();
        targetExpr.name = {"JSON_UNQUOTE"};
        targetExpr.nameQuoted = {false};
        targetExpr.operands = {extId};
        rewrittenIds.insert(id);
        fidelityEntries.push_back({mapping->fidelity, statementNumber, "json", srcUpper,
                                   "JSON_UNQUOTE(JSON_EXTRACT(...))", mapping->note, origOrigin});
        continue;
      }
    }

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
    else if (isPostgresFamilyTarget(target) || dialectConversionTraits(targetProfile).isDuckDbAnalytics)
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
      !d.tablespace.empty() || d.tableComment || d.damengStorage) {
    d.engine.clear();
    d.characterSet.clear();
    d.collation.clear();
    d.tablespace.clear();
    d.tableComment.reset();
    d.damengStorage.reset();
    fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "ddl",
                               "table storage/charset/comment options", "(omitted)",
                               "Stripped source-specific table storage options (STORAGE/TABLESPACE/ENGINE/CHARSET/COMMENT) for target DDL",
                               q.origin});
  }
  bool strippedClustering = false;
  for (auto &k : d.constraints) {
    if (k.clustering != PrimaryKeyClustering::Unspecified) {
      k.clustering = PrimaryKeyClustering::Unspecified;
      strippedClustering = true;
    }
  }
  for (auto &col : d.definitions) {
    for (auto &k : col.constraints) {
      if (k.clustering != PrimaryKeyClustering::Unspecified) {
        k.clustering = PrimaryKeyClustering::Unspecified;
        strippedClustering = true;
      }
    }
  }
  for (auto &act : d.actions) {
    if (act.constraint && act.constraint->clustering != PrimaryKeyClustering::Unspecified) {
      act.constraint->clustering = PrimaryKeyClustering::Unspecified;
      strippedClustering = true;
    }
  }
  if (strippedClustering) {
    fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "ddl",
                               "CLUSTER / NOT CLUSTER PRIMARY KEY", "PRIMARY KEY",
                               "Stripped source primary-key clustering hint in Portable DDL conversion",
                               q.origin});
  }
}

bool applyCanonicalUpsertMatrix(ModelStatement &q,
                                Dialect source,
                                Dialect target,
                                std::size_t statementNumber,
                                std::vector<FidelityEntry> &fidelityEntries) {
  if (q.kind != StatementKind::Insert || source == target)
    return false;
  const bool pgOrSqliteSrc = (dialectSpecFor(source).isFamily(DialectFamily::Postgres) || dialectConversionTraits(source).supportsSqliteMaintenance);
  const bool pgOrSqliteDst = (dialectSpecFor(target).isFamily(DialectFamily::Postgres) || dialectConversionTraits(target).supportsSqliteMaintenance);

  // Case 1: PostgreSQL <-> SQLite ON CONFLICT
  if (pgOrSqliteSrc && pgOrSqliteDst && !q.conflicts.empty() && q.insertSource != InsertSource::DefaultValues) {
    bool supported = q.conflicts.size() == 1 || dialectConversionTraits(target).supportsSqliteMaintenance;
    for (const auto &arm : q.conflicts) {
      if (arm.action == ConflictClause::Action::Select || !arm.constraint.empty()) {
        supported = false;
        break;
      }
      for (const auto &t : arm.targets) {
        if (!t.operatorClass.empty()) {
          supported = false;
          break;
        }
      }
    }
    if (supported) {
      fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "upsert",
                                 "ON CONFLICT", "ON CONFLICT",
                                 "Mapped ON CONFLICT clause between PostgreSQL and SQLite; verify unique index and trigger semantics",
                                 q.origin});
      return true;
    }
  }

  // Case 2: PostgreSQL / SQLite ON CONFLICT DO NOTHING -> MySQL INSERT IGNORE
  if (pgOrSqliteSrc && isMySqlFamilyTarget(target) && q.conflicts.size() == 1 &&
      q.conflicts.front().action == ConflictClause::Action::Nothing &&
      !q.conflicts.front().where && q.conflicts.front().constraint.empty() &&
      q.modifiers.empty()) {
    q.conflicts.clear();
    q.modifiers.emplace_back("IGNORE");
    fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "upsert",
                               "ON CONFLICT DO NOTHING", "INSERT IGNORE",
                               "Mapped ON CONFLICT DO NOTHING to MySQL INSERT IGNORE (also suppresses non-key row warnings)",
                               q.origin});
    return true;
  }

  // Case 3: MySQL INSERT IGNORE -> PostgreSQL / SQLite ON CONFLICT DO NOTHING
  if (isMySqlFamilyTarget(source) && pgOrSqliteDst && q.conflicts.empty() &&
      q.insertSource != InsertSource::DefaultValues) {
    const auto ignoreIt = std::find(q.modifiers.begin(), q.modifiers.end(), "IGNORE");
    if (ignoreIt != q.modifiers.end()) {
      q.modifiers.erase(ignoreIt);
      ModelConflict conflict;
      conflict.action = ConflictClause::Action::Nothing;
      conflict.origin = q.origin;
      q.conflicts.push_back(std::move(conflict));
      fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "upsert",
                                 "INSERT IGNORE", "ON CONFLICT DO NOTHING",
                                 "Mapped MySQL INSERT IGNORE to ON CONFLICT DO NOTHING",
                                 q.origin});
      return true;
    }
  }

  // Case 4: PostgreSQL / SQLite ON CONFLICT (...) DO UPDATE SET ... -> MySQL ON DUPLICATE KEY UPDATE ...
  if (pgOrSqliteSrc && isMySqlFamilyTarget(target) && q.conflicts.size() == 1 &&
      q.conflicts.front().action == ConflictClause::Action::Update &&
      !q.conflicts.front().where && !q.conflicts.front().targetWhere &&
      q.conflicts.front().constraint.empty()) {
    auto &arm = q.conflicts.front();
    const bool usesExcluded = std::any_of(arm.assignments.begin(), arm.assignments.end(),
        [&](const Assignment &a) { return exprUsesExcluded(q, a.value); });
    if (!usesExcluded && !arm.assignments.empty()) {
      arm.action = ConflictClause::Action::DuplicateKey;
      arm.targets.clear();
      arm.incomingTable.reset();
      fidelityEntries.push_back({FidelityLevel::Approximate, statementNumber, "upsert",
                                 "ON CONFLICT DO UPDATE", "ON DUPLICATE KEY UPDATE",
                                 "Mapped ON CONFLICT DO UPDATE without EXCLUDED references to MySQL ON DUPLICATE KEY UPDATE",
                                 arm.origin});
      return true;
    }
  }

  return false;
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
