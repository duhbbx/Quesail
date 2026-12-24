// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/function_signatures.hpp"
#include <unordered_map>

namespace quesail::sql::compiler {
namespace {

constexpr DialectFamilyMask kFamPg = dialectFamilyBit(DialectFamily::Postgres);
constexpr DialectFamilyMask kFamMy = dialectFamilyBit(DialectFamily::MySql);
constexpr DialectFamilyMask kFamOr = dialectFamilyBit(DialectFamily::Oracle);
constexpr DialectFamilyMask kFamMs = dialectFamilyBit(DialectFamily::SqlServer);
constexpr DialectFamilyMask kFamSq = dialectFamilyBit(DialectFamily::Sqlite);
constexpr DialectFamilyMask kFamDb2 = dialectFamilyBit(DialectFamily::Db2);
constexpr DialectFamilyMask kFamFb = dialectFamilyBit(DialectFamily::Firebird);
constexpr DialectFamilyMask kFamWh = dialectFamilyBit(DialectFamily::Warehouse) |
                                     dialectFamilyBit(DialectFamily::Lakehouse) |
                                     dialectFamilyBit(DialectFamily::Mpp);

std::vector<FunctionSignatureEntry> buildRegistry() {
  using R = ReturnTypeRule;
  using N = NullPropagation;
  const auto kAll = kAllDialectFamilies;

  std::vector<FunctionSignatureEntry> v = {
      // Null handling & conditionals
      {"COALESCE", "COALESCE", kAll, 1, -1, R::CommonArg, N::NonNullIfAnyArgNonNull, "ANY",
       "Return the first non-null argument.",
       {{"value1", "ANY", "First candidate value", false, false},
        {"value2", "ANY", "Fallback candidate values", true, true}}},
      {"NULLIF", "NULLIF", kAll, 2, 2, R::FirstArg, N::AlwaysNullable, "ANY",
       "Return NULL if value1 equals value2, otherwise value1.",
       {{"value1", "ANY", "Primary value", false, false},
        {"value2", "ANY", "Comparison value", false, false}}},
      {"NVL", "COALESCE", kFamOr | kFamDb2 | kFamWh, 2, 2, R::CommonArg, N::NonNullIfAnyArgNonNull, "ANY",
       "Return replacement when value is NULL.",
       {{"value", "ANY", "Nullable input value", false, false},
        {"fallback", "ANY", "Replacement when NULL", false, false}}},
      {"IFNULL", "COALESCE", kFamMy | kFamSq | kFamWh, 2, 2, R::CommonArg, N::NonNullIfAnyArgNonNull, "ANY",
       "Return replacement when value is NULL.",
       {{"value", "ANY", "Nullable input value", false, false},
        {"fallback", "ANY", "Replacement when NULL", false, false}}},
      {"ISNULL", "COALESCE", kFamMs, 2, 2, R::CommonArg, N::NonNullIfAnyArgNonNull, "ANY",
       "Return replacement when value is NULL.",
       {{"value", "ANY", "Nullable input value", false, false},
        {"fallback", "ANY", "Replacement when NULL", false, false}}},
      {"NVL2", "CASE", kFamOr | kFamWh, 3, 3, R::CommonArg, N::Custom, "ANY",
       "Return value_if_not_null when expr is not NULL, otherwise value_if_null.",
       {{"expr", "ANY", "Tested expression", false, false},
        {"value_if_not_null", "ANY", "Result when expr IS NOT NULL", false, false},
        {"value_if_null", "ANY", "Result when expr IS NULL", false, false}}},
      {"GREATEST", "GREATEST", kFamPg | kFamMy | kFamOr | kFamDb2 | kFamWh, 1, -1, R::CommonArg, N::Custom, "ANY",
       "Return the greatest value among arguments.",
       {{"val1", "ANY", "First value", false, false},
        {"val2", "ANY", "Additional values", true, true}}},
      {"LEAST", "LEAST", kFamPg | kFamMy | kFamOr | kFamDb2 | kFamWh, 1, -1, R::CommonArg, N::Custom, "ANY",
       "Return the smallest value among arguments.",
       {{"val1", "ANY", "First value", false, false},
        {"val2", "ANY", "Additional values", true, true}}},
      {"IF", "CASE", kFamMy | kFamWh, 3, 3, R::CommonArg, N::Custom, "ANY",
       "Return true_val if condition is true, otherwise false_val.",
       {{"cond", "BOOLEAN", "Condition predicate", false, false},
        {"true_val", "ANY", "Value when true", false, false},
        {"false_val", "ANY", "Value when false", false, false}}},
      {"IIF", "CASE", kFamMs | kFamSq | kFamFb, 3, 3, R::CommonArg, N::Custom, "ANY",
       "Return true_val if condition is true, otherwise false_val.",
       {{"cond", "BOOLEAN", "Condition predicate", false, false},
        {"true_val", "ANY", "Value when true", false, false},
        {"false_val", "ANY", "Value when false", false, false}}},
      {"DECODE", "CASE", kFamOr | kFamFb, 3, -1, R::CommonArg, N::Custom, "ANY",
       "Compare expr against search values and return matching result or default.",
       {{"expr", "ANY", "Input expression", false, false},
        {"search", "ANY", "Candidate match value", false, false},
        {"result", "ANY", "Result on match", false, false},
        {"default", "ANY", "Optional fallback", true, true}}},

      // String functions
      {"CONCAT", "CONCAT", kAll, 1, -1, R::String, N::Custom, "STRING",
       "Concatenate string arguments.",
       {{"str1", "STRING", "First string", false, false},
        {"str2", "STRING", "Additional strings", true, true}}},
      {"CONCAT_WS", "CONCAT_WS", kFamPg | kFamMy | kFamMs | kFamWh, 2, -1, R::String, N::Custom, "STRING",
       "Join non-null strings with a separator.",
       {{"separator", "STRING", "Delimiter inserted between values", false, false},
        {"str1", "STRING", "First value", false, false},
        {"str2", "STRING", "Additional values", true, true}}},
      {"SUBSTRING", "SUBSTRING", kAll, 2, 3, R::String, N::PropagatesAnyNull, "STRING",
       "Extract substring starting at 1-based position.",
       {{"str", "STRING", "Source string", false, false},
        {"start", "INTEGER", "1-based start offset", false, false},
        {"length", "INTEGER", "Maximum characters to extract", true, false}}},
      {"SUBSTR", "SUBSTRING", kFamPg | kFamMy | kFamOr | kFamSq | kFamDb2 | kFamWh, 2, 3, R::String, N::PropagatesAnyNull, "STRING",
       "Extract substring starting at 1-based position.",
       {{"str", "STRING", "Source string", false, false},
        {"start", "INTEGER", "1-based start offset", false, false},
        {"length", "INTEGER", "Maximum characters to extract", true, false}}},
      {"LENGTH", "LENGTH", kFamPg | kFamMy | kFamOr | kFamSq | kFamDb2 | kFamWh, 1, 1, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Return character or byte length of string.",
       {{"str", "STRING", "Input string", false, false}}},
      {"CHAR_LENGTH", "LENGTH", kFamPg | kFamMy | kFamFb | kFamWh, 1, 1, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Return number of characters in string.",
       {{"str", "STRING", "Input string", false, false}}},
      {"CHARACTER_LENGTH", "LENGTH", kAll, 1, 1, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Return number of characters in string.",
       {{"str", "STRING", "Input string", false, false}}},
      {"LEN", "LENGTH", kFamMs, 1, 1, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Return number of characters in string (excluding trailing spaces).",
       {{"str", "STRING", "Input string", false, false}}},
      {"LOWER", "LOWER", kAll, 1, 1, R::String, N::PropagatesAnyNull, "STRING",
       "Convert string to lowercase.",
       {{"str", "STRING", "Input string", false, false}}},
      {"UPPER", "UPPER", kAll, 1, 1, R::String, N::PropagatesAnyNull, "STRING",
       "Convert string to uppercase.",
       {{"str", "STRING", "Input string", false, false}}},
      {"TRIM", "TRIM", kAll, 1, 2, R::String, N::PropagatesAnyNull, "STRING",
       "Remove leading and trailing characters.",
       {{"str", "STRING", "Input string", false, false},
        {"chars", "STRING", "Characters to trim", true, false}}},
      {"LTRIM", "LTRIM", kAll, 1, 2, R::String, N::PropagatesAnyNull, "STRING",
       "Remove leading whitespace or characters.",
       {{"str", "STRING", "Input string", false, false},
        {"chars", "STRING", "Characters to trim", true, false}}},
      {"RTRIM", "RTRIM", kAll, 1, 2, R::String, N::PropagatesAnyNull, "STRING",
       "Remove trailing whitespace or characters.",
       {{"str", "STRING", "Input string", false, false},
        {"chars", "STRING", "Characters to trim", true, false}}},
      {"LPAD", "LPAD", kFamPg | kFamMy | kFamOr | kFamDb2 | kFamFb | kFamWh, 2, 3, R::String, N::PropagatesAnyNull, "STRING",
       "Pad string on the left to target length.",
       {{"str", "STRING", "Input string", false, false},
        {"length", "INTEGER", "Target string length", false, false},
        {"pad", "STRING", "Padding characters", true, false}}},
      {"RPAD", "RPAD", kFamPg | kFamMy | kFamOr | kFamDb2 | kFamFb | kFamWh, 2, 3, R::String, N::PropagatesAnyNull, "STRING",
       "Pad string on the right to target length.",
       {{"str", "STRING", "Input string", false, false},
        {"length", "INTEGER", "Target string length", false, false},
        {"pad", "STRING", "Padding characters", true, false}}},
      {"REPLACE", "REPLACE", kAll, 3, 3, R::String, N::PropagatesAnyNull, "STRING",
       "Replace occurrences of target substring.",
       {{"str", "STRING", "Input string", false, false},
        {"from_str", "STRING", "Substring to find", false, false},
        {"to_str", "STRING", "Replacement string", false, false}}},
      {"INSTR", "POSITION", kFamMy | kFamOr | kFamSq | kFamDb2, 2, 4, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Locate first occurrence of substring.",
       {{"str", "STRING", "Source string", false, false},
        {"substr", "STRING", "Substring to search for", false, false}}},
      {"CHARINDEX", "POSITION", kFamMs, 2, 3, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Locate substring position within expression.",
       {{"substr", "STRING", "Substring to search for", false, false},
        {"str", "STRING", "Source string", false, false},
        {"start", "INTEGER", "1-based start position", true, false}}},
      {"POSITION", "POSITION", kFamPg | kFamMy | kFamFb | kFamWh, 1, 1, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Locate substring position: POSITION(substr IN str).",
       {{"substr IN str", "STRING", "Substring and target expression", false, false}}},
      {"SPLIT_PART", "SPLIT_PART", kFamPg | kFamWh, 3, 3, R::String, N::PropagatesAnyNull, "STRING",
       "Split string by delimiter and return field at 1-based position.",
       {{"str", "STRING", "Source string", false, false},
        {"delimiter", "STRING", "Field delimiter", false, false},
        {"field", "INTEGER", "1-based field index", false, false}}},
      {"REVERSE", "REVERSE", kAll, 1, 1, R::String, N::PropagatesAnyNull, "STRING",
       "Reverse characters in a string.",
       {{"str", "STRING", "Input string", false, false}}},
      {"LEFT", "LEFT", kFamPg | kFamMy | kFamMs | kFamDb2 | kFamWh, 2, 2, R::String, N::PropagatesAnyNull, "STRING",
       "Return the leftmost N characters.",
       {{"str", "STRING", "Input string", false, false},
        {"count", "INTEGER", "Number of characters", false, false}}},
      {"RIGHT", "RIGHT", kFamPg | kFamMy | kFamMs | kFamDb2 | kFamWh, 2, 2, R::String, N::PropagatesAnyNull, "STRING",
       "Return the rightmost N characters.",
       {{"str", "STRING", "Input string", false, false},
        {"count", "INTEGER", "Number of characters", false, false}}},
      {"REGEXP_REPLACE", "REGEXP_REPLACE", kFamPg | kFamMy | kFamOr | kFamWh, 3, 4, R::String, N::PropagatesAnyNull, "STRING",
       "Replace substrings matching a regular expression.",
       {{"source", "STRING", "Input string", false, false},
        {"pattern", "STRING", "Regular expression", false, false},
        {"replacement", "STRING", "Replacement text", false, false},
        {"flags", "STRING", "Regex flags", true, false}}},
      {"REGEXP_LIKE", "REGEXP_LIKE", kFamPg | kFamMy | kFamOr | kFamWh, 2, 3, R::Boolean, N::PropagatesAnyNull, "BOOLEAN",
       "Test if source matches regular expression.",
       {{"source", "STRING", "Input string", false, false},
        {"pattern", "STRING", "Regular expression", false, false},
        {"flags", "STRING", "Match options", true, false}}},

      // Numeric & math functions
      {"ABS", "ABS", kAll, 1, 1, R::FirstArg, N::PropagatesAnyNull, "NUMERIC",
       "Return absolute value.",
       {{"value", "NUMERIC", "Numeric input", false, false}}},
      {"CEIL", "CEIL", kAll, 1, 1, R::Integer, N::PropagatesAnyNull, "NUMERIC",
       "Round up to nearest integer.",
       {{"value", "NUMERIC", "Numeric input", false, false}}},
      {"CEILING", "CEIL", kAll, 1, 1, R::Integer, N::PropagatesAnyNull, "NUMERIC",
       "Round up to nearest integer.",
       {{"value", "NUMERIC", "Numeric input", false, false}}},
      {"FLOOR", "FLOOR", kAll, 1, 1, R::Integer, N::PropagatesAnyNull, "NUMERIC",
       "Round down to nearest integer.",
       {{"value", "NUMERIC", "Numeric input", false, false}}},
      {"ROUND", "ROUND", kAll, 1, 2, R::Decimal, N::PropagatesAnyNull, "NUMERIC",
       "Round or truncate numeric expression.",
       {{"value", "NUMERIC", "Numeric input", false, false},
        {"scale", "INTEGER", "Decimal digits", true, false}}},
      {"ROUND", "ROUND", kFamOr | kFamPg | kFamWh, 1, 2, R::Date, N::PropagatesAnyNull, "DATE",
       "Round date/timestamp to precision unit (Oracle/PG).",
       {{"value", "DATE | TIMESTAMP", "Temporal input", false, false},
        {"format", "STRING", "Unit mask such as 'DAY' or 'MONTH'", true, false}}},
      {"TRUNC", "TRUNC", kFamPg | kFamOr | kFamDb2 | kFamFb | kFamWh, 1, 2, R::Decimal, N::PropagatesAnyNull, "NUMERIC",
       "Truncate numeric expression toward zero.",
       {{"value", "NUMERIC", "Numeric input", false, false},
        {"scale", "INTEGER", "Decimal digits", true, false}}},
      {"TRUNC", "TRUNC", kFamOr | kFamPg | kFamWh, 1, 2, R::Date, N::PropagatesAnyNull, "DATE",
       "Truncate date/timestamp to precision unit (Oracle/PG).",
       {{"value", "DATE | TIMESTAMP", "Temporal input", false, false},
        {"format", "STRING", "Unit mask such as 'DAY' or 'MONTH'", true, false}}},
      {"MOD", "MOD", kFamPg | kFamMy | kFamOr | kFamDb2 | kFamFb | kFamWh, 2, 2, R::FirstArg, N::PropagatesAnyNull, "NUMERIC",
       "Return remainder of division.",
       {{"dividend", "NUMERIC", "Dividend", false, false},
        {"divisor", "NUMERIC", "Divisor", false, false}}},
      {"POWER", "POWER", kAll, 2, 2, R::Floating, N::PropagatesAnyNull, "DOUBLE",
       "Raise base to exponent power.",
       {{"base", "NUMERIC", "Base value", false, false},
        {"exponent", "NUMERIC", "Exponent", false, false}}},
      {"SQRT", "SQRT", kAll, 1, 1, R::Floating, N::PropagatesAnyNull, "DOUBLE",
       "Return square root.",
       {{"value", "NUMERIC", "Non-negative numeric input", false, false}}},
      {"SIGN", "SIGN", kAll, 1, 1, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Return -1, 0, or 1 indicating sign.",
       {{"value", "NUMERIC", "Numeric input", false, false}}},

      // Temporal functions
      {"NOW", "CURRENT_TIMESTAMP", kFamPg | kFamMy | kFamWh, 0, 0, R::Timestamp, N::NeverNull, "TIMESTAMP",
       "Return current date and time.", {}},
      {"GETDATE", "CURRENT_TIMESTAMP", kFamMs, 0, 0, R::Timestamp, N::NeverNull, "TIMESTAMP",
       "Return current database system timestamp.", {}},
      {"SYSDATE", "CURRENT_TIMESTAMP", kFamOr | kFamMy, 0, 0, R::Timestamp, N::NeverNull, "TIMESTAMP",
       "Return current date and time.", {}},
      {"CURRENT_TIMESTAMP", "CURRENT_TIMESTAMP", kAll, 0, 1, R::Timestamp, N::NeverNull, "TIMESTAMP",
       "Return current date and time with optional precision.", {}},
      {"CURRENT_DATE", "CURRENT_DATE", kAll, 0, 0, R::Date, N::NeverNull, "DATE",
       "Return current date.", {}},
      {"DATE_TRUNC", "DATE_TRUNC", kFamPg | kFamWh, 2, 2, R::Timestamp, N::PropagatesAnyNull, "TIMESTAMP",
       "Truncate date/timestamp to specified precision.",
       {{"field", "STRING", "Unit: 'year', 'month', 'day', 'hour', ...", false, false},
        {"source", "TIMESTAMP", "Input date or timestamp", false, false}}},
      {"DATE_ADD", "DATE_ADD", kFamMy | kFamWh, 2, 2, R::Date, N::PropagatesAnyNull, "DATE",
       "Add an interval to a date.",
       {{"date", "DATE | TIMESTAMP", "Base date/time", false, false},
        {"interval", "INTERVAL", "Interval expression", false, false}}},
      {"DATE_SUB", "DATE_SUB", kFamMy | kFamWh, 2, 2, R::Date, N::PropagatesAnyNull, "DATE",
       "Subtract an interval from a date.",
       {{"date", "DATE | TIMESTAMP", "Base date/time", false, false},
        {"interval", "INTERVAL", "Interval expression", false, false}}},
      {"DATE_PART", "EXTRACT", kFamPg | kFamWh, 2, 2, R::Floating, N::PropagatesAnyNull, "NUMERIC",
       "Extract subfield (year, month, day, ...) from temporal value.",
       {{"field", "STRING", "Subfield name", false, false},
        {"source", "TIMESTAMP | INTERVAL", "Input temporal value", false, false}}},
      {"EXTRACT", "EXTRACT", kAll, 1, 1, R::Decimal, N::PropagatesAnyNull, "NUMERIC",
       "Extract subfield (year, month, day, ...) from temporal value.",
       {{"field FROM source", "TEMPORAL", "Subfield and input value", false, false}}},
      {"DATEDIFF", "DATEDIFF", kFamMy | kFamWh, 2, 2, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Difference between two dates (MySQL 2-arg).",
       {{"date1", "DATE", "End date", false, false},
        {"date2", "DATE", "Start date", false, false}}},
      {"DATEDIFF", "DATEDIFF", kFamMs | kFamFb | kFamWh, 3, 3, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Difference counted in specified datepart boundaries.",
       {{"datepart", "KEYWORD", "Unit: day, month, year, ...", false, false},
        {"startdate", "TIMESTAMP", "Start value", false, false},
        {"enddate", "TIMESTAMP", "End value", false, false}}},
      {"TIMESTAMPDIFF", "TIMESTAMPDIFF", kFamMy, 3, 3, R::Integer, N::PropagatesAnyNull, "INTEGER",
       "Integer difference between two timestamps.",
       {{"unit", "KEYWORD", "Unit: SECOND, MINUTE, HOUR, DAY, MONTH, YEAR", false, false},
        {"datetime1", "TIMESTAMP", "Start timestamp", false, false},
        {"datetime2", "TIMESTAMP", "End timestamp", false, false}}},
      {"TO_CHAR", "TO_CHAR", kFamPg | kFamOr | kFamDb2 | kFamWh, 1, 2, R::String, N::PropagatesAnyNull, "STRING",
       "Format temporal or numeric value using format mask.",
       {{"value", "ANY", "Date, timestamp, or numeric value", false, false},
        {"format", "STRING", "Format pattern", true, false}}},
      {"TO_DATE", "TO_DATE", kFamPg | kFamOr | kFamWh, 1, 2, R::Date, N::PropagatesAnyNull, "DATE",
       "Parse formatted string into date value.",
       {{"text", "STRING", "Input date text", false, false},
        {"format", "STRING", "Format pattern", true, false}}},
      {"TO_TIMESTAMP", "TO_TIMESTAMP", kFamPg | kFamOr | kFamWh, 1, 2, R::Timestamp, N::PropagatesAnyNull, "TIMESTAMP",
       "Parse formatted string into timestamp value.",
       {{"text", "STRING", "Input timestamp text", false, false},
        {"format", "STRING", "Format pattern", true, false}}},
      {"CAST", "CAST", kAll, 1, 1, R::Any, N::PropagatesAnyNull, "ANY",
       "Convert an expression to a target SQL type.",
       {{"expr AS type", "EXPRESSION", "Source expression AS target data type", false, false}}},

      // Aggregates
      {"COUNT", "COUNT", kAll, 1, 1, R::Integer, N::NeverNull, "INTEGER",
       "Count matching rows or non-null values.",
       {{"expr", "ANY", "Expression or *", false, false}}},
      {"SUM", "SUM", kAll, 1, 1, R::Decimal, N::AlwaysNullable, "ANY",
       "Sum non-null numeric values across input rows.",
       {{"expr", "ANY", "Input column or expression", false, false}}},
      {"AVG", "AVG", kAll, 1, 1, R::Decimal, N::AlwaysNullable, "NUMERIC",
       "Average non-null numeric values across input rows.",
       {{"expr", "ANY", "Input column or expression", false, false}}},
      {"MIN", "MIN", kAll, 1, 1, R::FirstArg, N::AlwaysNullable, "ANY",
       "Return minimum non-null value across input rows.",
       {{"expr", "ANY", "Input column or expression", false, false}}},
      {"MAX", "MAX", kAll, 1, 1, R::FirstArg, N::AlwaysNullable, "ANY",
       "Return maximum non-null value across input rows.",
       {{"expr", "ANY", "Input column or expression", false, false}}},
      {"STRING_AGG", "STRING_AGG", kFamPg | kFamMs | kFamWh, 2, 2, R::String, N::AlwaysNullable, "STRING",
       "Concatenate non-null values per group.",
       {{"expr", "STRING", "Expression to aggregate", false, false},
        {"delimiter", "STRING", "Separator between values", false, false}}},
      {"GROUP_CONCAT", "STRING_AGG", kFamMy | kFamSq, 1, 2, R::String, N::AlwaysNullable, "STRING",
       "Concatenate non-null values per group.",
       {{"expr", "STRING", "Expression to aggregate", false, false},
        {"delimiter", "STRING", "Separator between values", true, false}}},
      {"LISTAGG", "STRING_AGG", kFamOr | kFamDb2 | kFamFb | kFamWh, 1, 2, R::String, N::AlwaysNullable, "STRING",
       "Concatenate non-null values per group in order.",
       {{"expr", "STRING", "Expression to aggregate", false, false},
        {"delimiter", "STRING", "Separator between values", true, false}}},

      // Window functions
      {"ROW_NUMBER", "ROW_NUMBER", kAll, 0, 0, R::Integer, N::NeverNull, "INTEGER",
       "Assign sequential number within window partition.", {}},
      {"RANK", "RANK", kAll, 0, 0, R::Integer, N::NeverNull, "INTEGER",
       "Assign rank with gaps within window partition.", {}},
      {"DENSE_RANK", "DENSE_RANK", kAll, 0, 0, R::Integer, N::NeverNull, "INTEGER",
       "Assign rank without gaps within window partition.", {}},
      {"NTILE", "NTILE", kAll, 1, 1, R::Integer, N::NeverNull, "INTEGER",
       "Distribute ordered partition rows into buckets.",
       {{"num_buckets", "INTEGER", "Number of buckets (> 0)", false, false}}},
      {"LAG", "LAG", kAll, 1, 3, R::FirstArg, N::Custom, "ANY",
       "Access value from preceding row in window.",
       {{"expr", "ANY", "Evaluated column or expression", false, false},
        {"offset", "INTEGER", "Row offset (default 1)", true, false},
        {"default", "ANY", "Value when offset is out of window", true, false}}},
      {"LEAD", "LEAD", kAll, 1, 3, R::FirstArg, N::Custom, "ANY",
       "Access value from following row in window.",
       {{"expr", "ANY", "Evaluated column or expression", false, false},
        {"offset", "INTEGER", "Row offset (default 1)", true, false},
        {"default", "ANY", "Value when offset is out of window", true, false}}},
      {"FIRST_VALUE", "FIRST_VALUE", kAll, 1, 1, R::FirstArg, N::AlwaysNullable, "ANY",
       "Return first value in the window frame.",
       {{"expr", "ANY", "Expression to evaluate", false, false}}},
      {"LAST_VALUE", "LAST_VALUE", kAll, 1, 1, R::FirstArg, N::AlwaysNullable, "ANY",
       "Return last value in the window frame.",
       {{"expr", "ANY", "Expression to evaluate", false, false}}},

      // JSON functions
      {"JSON_EXTRACT", "JSON_EXTRACT", kFamMy | kFamSq | kFamWh, 2, -1, R::String, N::AlwaysNullable, "STRING",
       "Extract value from JSON document using path expression.",
       {{"json_doc", "JSON | STRING", "Source JSON document", false, false},
        {"path", "STRING", "JSONPath expression e.g. '$.key'", false, false}}},
      {"JSON_VALUE", "JSON_EXTRACT", kFamPg | kFamMy | kFamOr | kFamMs | kFamWh, 2, 2, R::String, N::AlwaysNullable, "STRING",
       "Extract scalar value from JSON document using path expression.",
       {{"json_doc", "JSON | STRING", "Source JSON document", false, false},
        {"path", "STRING", "JSONPath expression e.g. '$.key'", false, false}}},
      {"JSONB_SET", "JSONB_SET", kFamPg, 3, 4, R::String, N::PropagatesAnyNull, "JSONB",
       "Replace or insert value at path in JSONB document.",
       {{"target", "JSONB", "Source JSONB value", false, false},
        {"path", "TEXT[]", "Array path", false, false},
        {"new_value", "JSONB", "Replacement JSONB value", false, false},
        {"create_if_missing", "BOOLEAN", "Create missing keys", true, false}}},
  };
  return v;
}

const std::unordered_map<std::string_view, std::vector<std::size_t>> &nameIndex() {
  static const std::unordered_map<std::string_view, std::vector<std::size_t>> idx = [] {
    std::unordered_map<std::string_view, std::vector<std::size_t>> m;
    const auto &all = allFunctionSignatures();
    for (std::size_t i = 0; i < all.size(); ++i) {
      m[all[i].name].push_back(i);
    }
    return m;
  }();
  return idx;
}

} // namespace

const std::vector<FunctionSignatureEntry> &allFunctionSignatures() {
  static const std::vector<FunctionSignatureEntry> kRegistry = buildRegistry();
  return kRegistry;
}

std::vector<const FunctionSignatureEntry *> findFunctionSignatures(std::string_view upperName) {
  std::vector<const FunctionSignatureEntry *> out;
  const auto &idx = nameIndex();
  const auto it = idx.find(upperName);
  if (it == idx.end()) return out;
  const auto &all = allFunctionSignatures();
  out.reserve(it->second.size());
  for (std::size_t i : it->second) {
    out.push_back(&all[i]);
  }
  return out;
}

const FunctionSignatureEntry *findFunctionSignature(std::string_view upperName,
                                                    DialectFamily family) {
  const auto matches = findFunctionSignatures(upperName);
  if (matches.empty()) return nullptr;
  const DialectFamilyMask bit = dialectFamilyBit(family);
  for (const auto *entry : matches) {
    if ((entry->families & bit) != 0u) return entry;
  }
  return matches.front();
}

std::string_view canonicalFunctionName(std::string_view upperName) {
  const auto *entry = findFunctionSignature(upperName);
  if (!entry || entry->canonicalFunction.empty()) return upperName;
  return entry->canonicalFunction;
}

std::optional<std::string_view> preferredFunctionNameForFamily(
    std::string_view canonicalUpper,
    DialectFamily targetFamily) {
  const DialectFamilyMask bit = dialectFamilyBit(targetFamily);
  const auto &all = allFunctionSignatures();
  // Prefer exact name match if supported in target family.
  for (const auto &entry : all) {
    if (entry.name == canonicalUpper && entry.canonicalFunction == canonicalUpper &&
        (entry.families & bit) != 0u) {
      return entry.name;
    }
  }
  // Prefer dialect-family-specific alias before universal ANSI fallbacks.
  for (const auto &entry : all) {
    if (entry.canonicalFunction == canonicalUpper && entry.families != kAllDialectFamilies &&
        (entry.families & bit) != 0u) {
      return entry.name;
    }
  }
  // Otherwise return any supported alias mapping to canonicalUpper.
  for (const auto &entry : all) {
    if (entry.canonicalFunction == canonicalUpper && (entry.families & bit) != 0u) {
      return entry.name;
    }
  }
  return std::nullopt;
}

namespace {

TypeFamily promoteCommonFamily(const std::vector<SqlType> &args) {
  TypeFamily cur = TypeFamily::Unknown;
  for (const auto &a : args) {
    if (a.family == TypeFamily::Null || a.family == TypeFamily::Unknown) continue;
    if (cur == TypeFamily::Unknown) {
      cur = a.family;
      continue;
    }
    if (cur == a.family) continue;
    const auto isNum = [](TypeFamily f) {
      return f == TypeFamily::Integer || f == TypeFamily::Numeric ||
             f == TypeFamily::Decimal || f == TypeFamily::Floating;
    };
    const auto isStr = [](TypeFamily f) {
      return f == TypeFamily::String || f == TypeFamily::Character || f == TypeFamily::VarCharacter;
    };
    if (isNum(cur) && isNum(a.family)) {
      if (cur == TypeFamily::Floating || a.family == TypeFamily::Floating) cur = TypeFamily::Floating;
      else cur = TypeFamily::Decimal;
    } else if (isStr(cur) && isStr(a.family)) {
      cur = TypeFamily::VarCharacter;
    } else {
      return TypeFamily::Unknown;
    }
  }
  return cur;
}

Nullability computeCallNullability(NullPropagation rule, const std::vector<SqlType> &args) {
  switch (rule) {
  case NullPropagation::NeverNull:
    return Nullability::NotNull;
  case NullPropagation::AlwaysNullable:
    return Nullability::Nullable;
  case NullPropagation::NonNullIfAnyArgNonNull: {
    bool allNull = true;
    for (const auto &a : args) {
      if (a.nullability == Nullability::NotNull && a.family != TypeFamily::Null) {
        return Nullability::NotNull;
      }
      if (a.family != TypeFamily::Null) allNull = false;
    }
    return allNull ? Nullability::Nullable : Nullability::Unknown;
  }
  case NullPropagation::PropagatesAnyNull: {
    bool anyUnknown = false;
    for (const auto &a : args) {
      if (a.nullability == Nullability::Nullable || a.family == TypeFamily::Null) {
        return Nullability::Nullable;
      }
      if (a.nullability == Nullability::Unknown) anyUnknown = true;
    }
    return anyUnknown ? Nullability::Unknown : Nullability::NotNull;
  }
  case NullPropagation::Custom:
    return Nullability::Unknown;
  }
  return Nullability::Unknown;
}

} // namespace

std::optional<SqlType> inferCallTypeFromRegistry(
    std::string_view upperName,
    DialectFamily family,
    const std::vector<SqlType> &argTypes) {
  const auto *entry = findFunctionSignature(upperName, family);
  if (!entry) return std::nullopt;
  const int argc = static_cast<int>(argTypes.size());
  if (argc < entry->minArgs) return std::nullopt;
  if (entry->maxArgs >= 0 && argc > entry->maxArgs) return std::nullopt;

  SqlType out;
  switch (entry->returnRule) {
  case ReturnTypeRule::Any:
    out.family = TypeFamily::Unknown;
    break;
  case ReturnTypeRule::FirstArg:
    if (!argTypes.empty()) out = argTypes.front();
    break;
  case ReturnTypeRule::FirstNonNullArg:
    for (const auto &a : argTypes) {
      if (a.family != TypeFamily::Null) {
        out = a;
        break;
      }
    }
    break;
  case ReturnTypeRule::CommonArg:
    out.family = promoteCommonFamily(argTypes);
    break;
  case ReturnTypeRule::Integer:
    out.family = TypeFamily::Integer;
    out.unsignedInteger = false;
    out.bits = 64;
    break;
  case ReturnTypeRule::Decimal:
    out.family = TypeFamily::Decimal;
    break;
  case ReturnTypeRule::Floating:
    out.family = TypeFamily::Floating;
    out.bits = 64;
    break;
  case ReturnTypeRule::String:
    out.family = TypeFamily::VarCharacter;
    break;
  case ReturnTypeRule::Boolean:
    out.family = TypeFamily::Boolean;
    break;
  case ReturnTypeRule::Date:
    out.family = TypeFamily::Date;
    break;
  case ReturnTypeRule::Time:
    out.family = TypeFamily::Time;
    break;
  case ReturnTypeRule::Timestamp:
    out.family = TypeFamily::Timestamp;
    break;
  case ReturnTypeRule::Binary:
    out.family = TypeFamily::VarBinary;
    break;
  }
  out.nullability = computeCallNullability(entry->nullPropagation, argTypes);
  return out;
}

} // namespace quesail::sql::compiler
