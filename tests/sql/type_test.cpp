#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <future>
#include <iostream>
#include <stdexcept>
using namespace quesail::sql::compiler;
void check(bool yes,const char *text){if(!yes)throw std::runtime_error(text);}
std::unique_ptr<Compilation> parse(Dialect d,const std::string &sql,const CatalogSnapshot *catalog=nullptr,NameResolutionContext names={}) {
  auto c=compile(d,sql,{},catalog,std::move(names));
  if(!c->ok())throw std::runtime_error(c->diagnostics.empty()?"no model":c->diagnostics.front().message+" in "+sql);
  return c;
}
SqlType declared(Dialect d,const std::string &text) {
  auto c=parse(d,"CREATE TABLE t(c "+text+");");
  auto type=resolveDeclaredType(c->model[0].ddl->definitions[0].type,d);
  check(type.error.empty(),"type resolution failed");return type.type;
}
const SqlType &projected(const Compilation &c,std::size_t column=0) {
  const auto &q=c.model.front();return c.model.types.get(q.expressions.at(q.projections.at(column).expression).sqlType);
}
void damengIntervalDomains() {
  const DialectProfile dm{Dialect::Oracle, SqlExtension::Dameng};
  LanguageOptions language;
  language.extension = dm.extension;
  const struct { const char *fields; const char *literal; } cases[] = {
      {"YEAR", "123"}, {"YEAR TO MONTH", "-10-11"}, {"MONTH", "1234"}, {"DAY", "1234"},
      {"DAY TO HOUR", "1 20"}, {"DAY TO MINUTE", "4 5:06"}, {"DAY TO SECOND", "-5 6:07:08.1"},
      {"HOUR", "9000"}, {"HOUR TO MINUTE", "25:12"}, {"HOUR TO SECOND", "23:12:14.125"},
      {"MINUTE", "9000"}, {"MINUTE TO SECOND", "-111:52.1"}, {"SECOND", "999999999.999999"}};
  for (const auto &sample : cases) {
    const auto declaration = std::string("INTERVAL ") + sample.fields;
    const auto catalog = catalogTypeFromText(dm, declaration);
    check(catalog && catalog->family == TypeFamily::Interval && catalog->intervalLeadingPrecision == 2,
          "DM8 interval declaration default");
    const auto sql = std::string("SELECT INTERVAL '") + sample.literal + "' " + sample.fields +
        ",CAST(NULL AS " + declaration + ")";
    const auto parsed = compile(dm.dialect, sql, language);
    check(parsed->ok(), "DM8 interval expression");
    const auto &literal = projected(*parsed,0), &cast = projected(*parsed,1);
    check(literal.intervalLeadingPrecision == 9 && cast.intervalLeadingPrecision == 2 &&
          literal.intervalLeading == catalog->intervalLeading && literal.intervalTrailing == catalog->intervalTrailing &&
          literal.nullability == Nullability::NotNull && cast.nullability != Nullability::NotNull &&
          literal.flavor == catalog->flavor && cast.flavor == catalog->flavor, "DM8 interval domains mixed");
    const bool seconds = declaration.find("SECOND") != std::string::npos;
    check((seconds ? literal.precision == 6 : !literal.precision) && literal.precision == catalog->precision &&
          cast.precision == catalog->precision, "DM8 interval precision without SECOND");
    const auto emitted = generateSql(parsed->model, dm);
    check(emitted.ok(), "DM8 native interval print");
    const auto again = compile(dm.dialect, emitted.sql, language);
    check(again->ok() && projected(*again,0) == literal && projected(*again,1) == cast,
          "DM8 interval roundtrip lost type details");
  }
  const auto fraction = catalogTypeFromText(dm, "INTERVAL SECOND(5,0)");
  check(fraction && fraction->precision == 0 && fraction->intervalLeadingPrecision == 5 &&
        !catalogTypeFromText(dm, "INTERVAL SECOND(0,2)") && !catalogTypeFromText(dm, "INTERVAL SECOND(1,7)") &&
        !catalogTypeFromText(dm, "INTERVAL YEAR TO DAY") && !catalogTypeFromText(dm, "INTERVAL DAY TO SECOND(9)"),
        "DM8 invalid qualifiers or scale");
  check(!catalogTypeFromText(dm.dialect, "INTERVAL SECOND(5,0)") &&
        catalogTypeFromText(dm.dialect, "INTERVAL DAY TO SECOND(9)"), "changed the Oracle type grammar");
  ScriptContext script(dm.dialect, nullptr, {});
  for (const auto *ddl : {"CREATE TABLE durations (a INTERVAL SECOND(5,0), b INTERVAL DAY(4) TO MINUTE)",
                          "ALTER TABLE durations ADD (c INTERVAL MINUTE(3) TO SECOND(2))"}) {
    const auto parsed = compile(dm.dialect, ddl, language, &script);
    check(parsed->ok() && !script.observe(parsed->model, parsed->model.roots.back()), "DM8 script intervals");
    const auto replay = generateSql(parsed->model, dm);
    check(replay.ok() && compile(dm.dialect, replay.sql, language)->ok(), "DM8 interval DDL roundtrip");
  }
  const auto columns = compile(dm.dialect, "SELECT a,b,c FROM durations", language, &script);
  check(columns->ok() && projected(*columns,0).precision == 0 && projected(*columns,1).intervalLeadingPrecision == 4 &&
        projected(*columns,2).intervalLeading == IntervalField::Minute && projected(*columns,2).precision == 2,
        "DM8 script lost interval precision");
}

void oracleCalendar() {
  constexpr auto ora = Dialect::Oracle, pg = Dialect::PostgreSQL;
  const std::string sql =
      "SELECT TRUNC(TIMESTAMP '2024-02-29 19:22:57', 'HH24'), ROUND(DATE '2024-01-16', 'mm'), "
      "ADD_MONTHS(SYSTIMESTAMP, 3), LAST_DAY(CURRENT_DATE), MONTHS_BETWEEN(CURRENT_DATE, SYSDATE), "
      "TRUNC(CAST(1.234 AS BINARY_FLOAT)), ROUND(CAST(1.234 AS BINARY_DOUBLE)), "
      "ROUND(CAST(1.234 AS BINARY_DOUBLE), 1), TRUNC(125.56, -1), TRUNC(SYSDATE, ''), "
      "ROUND(CAST(NULL AS DATE), 'YYYY') FROM SYS.DUAL";
  const auto c = parse(ora, sql);
  for (int i : {0,1,2,3,9,10})
    check(projected(*c,i).family == TypeFamily::Timestamp && projected(*c,i).flavor == "oracle-date",
          "Oracle DATE result lost whole-second time");
  for (int i : {4,7,8})
    check(projected(*c,i).family == TypeFamily::Decimal && !projected(*c,i).scale &&
          !projected(*c,i).precision, "Oracle NUMBER unexpectedly retained input scale");
  check(projected(*c,5).family == TypeFamily::Floating && projected(*c,5).bits == 32 &&
        projected(*c,6).family == TypeFamily::Floating && projected(*c,6).bits == 64,
        "Oracle unary numeric overload lost floating precision");
  check(projected(*c,0).nullability == Nullability::NotNull &&
        projected(*c,9).nullability == Nullability::Nullable && projected(*c,10).nullability == Nullability::Nullable,
        "Oracle date format failed to preserve empty string or typed NULL");
  const auto formatted = formatSql(ora, sql, {}, {});
  const auto printed = generateSql(c->model, ora);
  check(formatted.ok() && printed.ok(), "Oracle calendar rendering failed");
  for (const auto &text : {printed.sql, formatted.sql}) {
    const auto again = parse(ora, text);
    for (int i = 0; i < 11; ++i)
      check(projected(*c,i) == projected(*again,i), "Oracle date overload changed on replay");
  }
  const auto dates = parse(ora, "SELECT CEIL(TO_DATE('2024-01-01','YYYY-MM-DD'), 'YEAR'), "
      "FLOOR(TO_TIMESTAMP('2024-01-01','YYYY-MM-DD'), 'HH24'), FLOOR(2.3), CEIL(-2.3) FROM SYS.DUAL");
  check(projected(*dates,0).flavor == "oracle-date" && projected(*dates,1).flavor == "oracle-date" &&
        projected(*dates,2).family == TypeFamily::Decimal && projected(*dates,3).family == TypeFamily::Decimal,
        "Oracle date and numeric CEIL/FLOOR overloads");
  ConversionOptions legacy;
  legacy.targetLanguage.emplace().oracleMajor = 21;
  check(!convertSql(ora, ora, "SELECT FLOOR(SYSDATE) FROM SYS.DUAL", legacy).ok() &&
        !convertSql(ora, ora, "SELECT CEIL(SYSDATE,'MM') FROM SYS.DUAL", legacy).ok() &&
        convertSql(ora, ora, "SELECT FLOOR(1.2), CEIL(3) FROM SYS.DUAL", legacy).ok(),
        "Oracle 21 target must accept only numeric FLOOR and CEIL");
  const std::string invalid = "SELECT TRUNC(SYSDATE, 'SS') FROM SYS.DUAL";
  const auto error = compile(ora, invalid);
  check(!error->ok() && !error->diagnostics.empty() && error->diagnostics.front().range.begin == invalid.find("'SS'"),
        "Oracle date format diagnostic should point at the offending argument");
  LanguageOptions dm;
  dm.extension = SqlExtension::Dameng;
  check(compile(ora, "SELECT TRUNC(CURRENT_DATE, 'vendor'), LAST_DAY(1, 2) FROM SYS.DUAL", dm)->ok(),
        "Oracle calendar semantics escaped into Dameng");
  const auto output = convertSql(ora, pg,
      "SELECT TRUNC(DATE '2021-01-01', 'IYYY') AS start_dt, ROUND(TIMESTAMP '2024-02-29 23:59:30', 'MI'), "
      "TRUNC(TIMESTAMP '2024-02-29 13:22:58', 'HH24'), ROUND(DATE '2024-11-16', 'Q'), "
      "ROUND(-1.005, 2), TRUNC(999.95, -2), ROUND(999.95, 1), ROUND(999999999999999999.5) FROM SYS.DUAL");
  if (!output.ok()) throw std::runtime_error("Oracle calendar conversion failed: " + output.diagnostics.front().message);
  for (const auto *needle : {"2019-12-30 00:00:00", "2024-03-01 00:00:00", "2024-02-29 13:00:00",
                            "2025-01-01 00:00:00", "'-1.01'", "'900'", "'1000'", "'1000000000000000000'"})
    check(output.sql.find(needle) != std::string::npos, "Oracle numeric tie or date boundary changed");
  const auto translated = parse(pg, output.sql);
  check(projected(*translated).family == TypeFamily::Timestamp && projected(*translated).precision == 0 &&
        projected(*translated).timeZone == TimeZoneKind::Without &&
        projected(*translated,4).family == TypeFamily::Decimal, "Oracle conversion lost target types");
  for (const auto *term : {"ADD_MONTHS(DATE '2023-01-31', 1)", "LAST_DAY(DATE '2024-02-01')",
                           "MONTHS_BETWEEN(SYSDATE, SYSDATE)", "TRUNC(DATE '2024-02-19', 'DAY')",
                           "TRUNC(DATE '2024-01-01', '')", "TRUNC(NULL)", "ROUND(NULL, 2)",
                           "ROUND(DATE '9999-12-31', 'YEAR')", "ROUND(5, 0.5)", "ROUND(1 / 0, 1)",
                           "TRUNC(TIMESTAMP '2024-02-01 01:02:03.123')", "TRUNC(12.34, 1) + 2",
                           "TRUNC(DATE '2023-02-29')", "ROUND(SYSDATE)", "app.ROUND(1.2)"}) {
    const auto rejected = convertSql(ora, pg, std::string("SELECT ") + term + " FROM SYS.DUAL");
    check(!rejected.ok() && rejected.sql.empty(), "unsafe Oracle calendar expression was converted");
  }
}

void postgresCalendar() {
  constexpr auto pg = Dialect::PostgreSQL, ms = Dialect::SQLServer;
  const std::string sql =
      "SELECT date_part('month', DATE '2024-01-01'), date_part('year', NULL::date), "
      "date_trunc('hour', TIME '12:00:00'), date_trunc('day', DATE '2024-02-29'), "
      "date_trunc('day', TIMESTAMP '2024-02-29'), date_trunc('day', TIMESTAMP '2024-02-29','UTC'), "
      "date_bin('1 day', DATE '2020-01-01', DATE '2020-01-01'), "
      "date_bin('1 day', DATE '2020-01-01', TIMESTAMP '2020-01-01'), "
      "date_bin('1 day', TIMESTAMP '2020-01-01', TIMESTAMPTZ '2020-01-01 00:00+00')";
  const auto c = parse(pg, sql);
  check(projected(*c,0).family == TypeFamily::Floating && projected(*c,0).bits == 64 &&
        projected(*c,1).nullability != Nullability::NotNull && projected(*c,2).family == TypeFamily::Interval,
        "PostgreSQL DATE_PART or TIME overload");
  for (int i = 3; i < 9; ++i)
    check(projected(*c,i).family == TypeFamily::Timestamp &&
          projected(*c,i).timeZone == ((i == 4 || i == 7) ? TimeZoneKind::Without : TimeZoneKind::With),
          "PostgreSQL date overload chose wrong time zone");
  const auto formatted = formatSql(pg, sql, {}, {});
  const auto printed = generateSql(c->model, pg);
  check(formatted.ok() && printed.ok(), "PostgreSQL calendar replay failed");
  for (const auto &text : {printed.sql, formatted.sql}) {
    const auto again = parse(pg, text);
    for (int i = 0; i < 9; ++i)
      check(projected(*c,i) == projected(*again,i), "PostgreSQL calendar changed type on replay");
  }
  NameResolutionContext names{"", "public", pg};
  names.postgresSearchPathUnknown = true;
  check(compile(pg, "SELECT date_bin(1), date_part('day', 2)", {}, nullptr, names)->ok() &&
        !compile(pg, "SELECT pg_catalog.date_part('day', 2)", {}, nullptr, names)->ok(),
        "PostgreSQL date overload ignored search path");
  const auto result = convertSql(pg, ms,
      "SELECT date_part('doy', DATE '2000-02-29') AS ordinal_day, pg_catalog.date_part('dow', DATE '2024-03-03')");
  check(result.ok() && result.sql.find("ordinal_day") != std::string::npos &&
        result.sql.find("60") != std::string::npos && result.sql.find("DATE_PART") == std::string::npos,
        "PostgreSQL DATE_PART projection conversion failed");
  const auto translated = parse(ms, result.sql);
  check(projected(*translated).family == TypeFamily::Floating && projected(*translated).bits == 64,
        "DATE_PART lost float8 result");
  for (const auto *input : {"SELECT date_part('year', DATE '2021-02-29')",
                             "SELECT date_part('year', NULL::date)", "SELECT date_part('year', CURRENT_DATE)",
                             "SELECT date_part('day', DATE '2024-01-01') + 1",
                             "SELECT date_trunc('day', CURRENT_TIMESTAMP)",
                             "SELECT date_bin('1 day', CURRENT_TIMESTAMP, CURRENT_DATE)"}) {
    const auto unsafe = convertSql(pg, ms, input);
    check(!unsafe.ok() && unsafe.sql.empty(), "unsafe PostgreSQL date transfer generated SQL");
  }
  ConversionOptions options;
  options.targetLanguage.emplace().postgresMajor = 11;
  check(!convertSql(pg, pg, "SELECT date_trunc('hour', CURRENT_TIMESTAMP, 'UTC')", options).ok() &&
        !convertSql(pg, pg, "SELECT date_bin('1 day', CURRENT_TIMESTAMP, CURRENT_DATE)", options).ok() &&
        convertSql(pg, pg, "SELECT date_trunc('hour', CURRENT_TIMESTAMP)", options).ok(),
        "PostgreSQL destination calendar version check failed");
}

void mysqlTimestampArithmetic() {
  constexpr auto mysql = Dialect::MySQL;
  constexpr auto pg = Dialect::PostgreSQL;
  ScriptContext script(mysql, nullptr, {});
  const auto ddl = compile(mysql, "CREATE TABLE events (day DATE, finish DATETIME(4), delta INT)", {}, &script);
  check(ddl->ok() && !script.observe(ddl->model, ddl->model.roots.back()), "MySQL calendar catalog");
  const std::string sql =
      "SELECT TIMESTAMPDIFF(day, day, finish), DATEDIFF(day, finish), "
      "TIMESTAMPADD(sql_tsi_month, delta, day), TIMESTAMPADD(HOUR, 1, finish), "
      "TIMESTAMPADD(SECOND, 0.125, day), TIMESTAMPADD(MICROSECOND, 1, finish), "
      "TIMESTAMPADD(SECOND, 5, TIME '00:00:00.002'), TIMESTAMPADD(WEEK, 1, TIME '00:00:00'), "
      "TIMESTAMPADD(MONTH, 1, '2024-03-30'), TIMESTAMPDIFF(DAY, NULL, day) FROM events";
  const auto c = compile(mysql, sql, {}, &script);
  check(c->ok(), "MySQL date expression binding");
  const auto &q = c->model.front();
  const auto arg = [&](int column, int pos) -> const ModelExpression & {
    const auto &call = q.expressions.at(q.projections.at(column).expression);
    return q.expressions.at(call.operands.at(pos));
  };
  check(arg(0,0).kind == ExprKind::DatePart && !arg(0,0).binding && arg(0,1).binding && arg(1,0).binding &&
        arg(2,0).value == "SQL_TSI_MONTH" && dumpAST(*c).find("datePart") != std::string::npos &&
        dumpModel(*c).find("datePart") != std::string::npos, "MySQL DAY unit, alias and column conflated");
  check(projected(*c,0).bits == 64 && projected(*c,1).bits == 64 && projected(*c,2).family == TypeFamily::Date &&
        projected(*c,3).precision == 4 && projected(*c,3).flavor == "datetime" &&
        projected(*c,4).family == TypeFamily::Timestamp && projected(*c,4).precision == 3 &&
        projected(*c,5).precision == 6 && projected(*c,6).family == TypeFamily::Time &&
        projected(*c,6).precision == 3 && projected(*c,7).family == TypeFamily::Timestamp &&
        projected(*c,8).family == TypeFamily::VarCharacter && projected(*c,9).nullability == Nullability::Nullable,
        "MySQL timestamp domain or fractional precision");
  const auto printed = generateSql(c->model, mysql);
  const auto formatted = formatSql(mysql, sql, {}, {});
  check(printed.ok() && formatted.ok(), "MySQL date function replay failed");
  for (const auto &text : {printed.sql, formatted.sql}) {
    const auto again = compile(mysql, text, {}, &script);
    check(again->ok(), "MySQL date function did not rebind");
    for (int i = 0; i < 10; ++i)
      check(projected(*c,i) == projected(*again,i), "MySQL date function lost its result type");
  }
  const std::string badUnit = "SELECT TIMESTAMPDIFF(quarter_hour, a, b) FROM events";
  const auto invalid = compile(mysql, badUnit);
  check(!invalid->ok() && !invalid->diagnostics.empty() &&
        invalid->diagnostics.front().range.begin == badUnit.find("quarter_hour") &&
        invalid->diagnostics.front().range.end == badUnit.find(','), "MySQL unit error location");
  for (const auto *prefix : {"app.TIMESTAMPDIFF", "`TIMESTAMPDIFF`"}) {
    const auto user = compile(mysql, std::string("SELECT ") + prefix + "(day, day, finish) FROM events", {}, &script);
    check(user->ok(), "quoted routine accepted as date function");
    const auto &query = user->model.front();
    const auto &call = query.expressions.at(query.projections.front().expression);
    check(query.expressions.at(call.operands[0]).binding.has_value(), "MySQL routine argument lost its binding");
  }
  const auto result = convertSql(mysql, pg,
      "SELECT TIMESTAMPDIFF(DAY, TIMESTAMP '2024-02-29 23:59:59.999999', DATE '2024-03-01') AS elapsed, "
      "DATEDIFF(DATE '2024-02-29', DATE '2024-03-01'), "
      "TIMESTAMPDIFF(MICROSECOND, '1000-01-01', '9999-12-31 23:59:59.999999'), "
      "TIMESTAMPADD(MONTH, 1, DATE '2024-01-31'), TIMESTAMPADD(YEAR, -1, DATE '2024-02-29'), "
      "TIMESTAMPADD(SQL_TSI_WEEK, -1, DATE '2000-03-06'), TIMESTAMPADD(DAY, 1, DATE '1900-02-28')");
  check(result.ok() && result.sql.find("elapsed") != std::string::npos && result.sql.find("'0'") != std::string::npos &&
        result.sql.find("'-1'") != std::string::npos && result.sql.find("'284012524799999999'") != std::string::npos &&
        result.sql.find("'2024-02-29'") != std::string::npos && result.sql.find("'2023-02-28'") != std::string::npos &&
        result.sql.find("'2000-02-28'") != std::string::npos && result.sql.find("'1900-03-01'") != std::string::npos,
        "MySQL projected calendar result changed");
  const auto out = parse(pg, result.sql);
  check(projected(*out,0).bits == 64 && projected(*out,3).family == TypeFamily::Date,
        "MySQL date transfer lost result domain");
  for (const auto *input : {"SELECT TIMESTAMPDIFF(day, NULL, '2024-01-01')",
                             "SELECT TIMESTAMPDIFF(day, '2024-01-01', '2024-01-02') + 1",
                             "SELECT TIMESTAMPDIFF(MINUTE, '2024-01-01', NOW())",
                             "SELECT TIMESTAMPDIFF(HOUR, '2024-01-01 01:00:00+01:00', '2024-01-01')",
                             "SELECT TIMESTAMPADD(month, 1, '2024-03-31')",
                             "SELECT TIMESTAMPADD(day, 0.5, DATE '2024-01-01')",
                             "SELECT TIMESTAMPADD(year, 1, DATE '9999-01-01')",
                             "SELECT TIMESTAMPADD(day, -1, DATE '1000-01-01')",
                             "SELECT TIMESTAMPADD(hour, 1, DATE '2024-01-01')",
                             "SELECT DATEDIFF('2023-02-29', '2024-01-01')",
                             "SELECT DATEDIFF('0000-00-00', '2024-01-01')"}) {
    const auto unsafe = convertSql(mysql, pg, input);
    check(!unsafe.ok() && unsafe.sql.empty() && !unsafe.diagnostics.empty(), input);
  }
}

void sqlServerConstructorsTest() {
  constexpr auto ms = Dialect::SQLServer, pg = Dialect::PostgreSQL;
  const std::string sql =
      "SELECT DATEFROMPARTS(1,1,1), EOMONTH('20240229', -12), TIMEFROMPARTS(13,30,22,9999999,7), "
      "DATETIME2FROMPARTS(2024,1,1,0,1,2,3,4), DATETIMEOFFSETFROMPARTS(2024,1,1,0,1,2,0,-3,-30,0), "
      "DATETIMEFROMPARTS(2024,1,1,0,1,2,120), SMALLDATETIMEFROMPARTS(2024,1,1,0,1), "
      "TIMEFROMPARTS(NULL,0,0,0,3), EOMONTH(NULL), DATEFROMPARTS(NULL,1,1)";
  const auto c = parse(ms, sql);
  check(projected(*c).family == TypeFamily::Date && projected(*c).nullability == Nullability::NotNull &&
        projected(*c,1).family == TypeFamily::Date && projected(*c,2).family == TypeFamily::Time &&
        projected(*c,2).precision == 7 && projected(*c,3).precision == 4 &&
        projected(*c,3).timeZone == TimeZoneKind::Without && projected(*c,4).timeZone == TimeZoneKind::With &&
        projected(*c,4).precision == 0 && projected(*c,5).flavor == "datetime" &&
        projected(*c,6).flavor == "smalldatetime", "T-SQL constructor result types or precision");
  for (int i : {7,8,9})
    check(projected(*c,i).nullability == Nullability::Nullable, "constructed NULL inferred as not null");
  const auto generated = generateSql(c->model, ms);
  const auto pretty = formatSql(ms, sql, {}, {});
  check(generated.ok() && pretty.ok(), "T-SQL date constructor rendering");
  for (const auto &text : {generated.sql, pretty.sql}) {
    const auto replay = parse(ms, text);
    for (int i = 0; i < 10; ++i)
      check(projected(*c,i) == projected(*replay,i), "date constructor type changed on replay");
  }
  const std::string invalid = "SELECT TIMEFROMPARTS(12,0,0,1000,3)";
  const auto error = compile(ms, invalid);
  check(!error->ok() && !error->diagnostics.empty() &&
        error->diagnostics[0].range.begin == invalid.find("1000") &&
        error->diagnostics[0].range.end == invalid.find("1000") + 4,
        "fractional error lost source location");
  const auto result = convertSql(ms, pg,
      "SELECT DATEFROMPARTS(1,1,1) AS epoch_dt, EOMONTH(DATEFROMPARTS(2000,3,30),-1), "
      "TIMEFROMPARTS(1,2,3,4,6), DATETIME2FROMPARTS(2024,2,29,1,2,3,0,0), "
      "DATETIMEFROMPARTS(2020,4,30,23,59,59,120), SMALLDATETIMEFROMPARTS(2079,6,6,11,59), "
      "TIMEFROMPARTS(NULL,0,0,0,4), DATEPART(day, EOMONTH(DATEFROMPARTS(1900,2,1)))");
  if (!result.ok()) throw std::runtime_error("date constructor conversion failed: " + result.diagnostics.front().message);
  for (const auto *needle : {"epoch_dt", "0001-01-01", "2000-02-29", "01:02:03.000004", "2024-02-29 01:02:03",
                             "2020-04-30 23:59:59.120", "2079-06-06 11:59:00", "NULL", "'28'"})
    check(result.sql.find(needle) != std::string::npos, "date conversion lost digits or calendar boundaries");
  const auto replay = parse(pg, result.sql);
  check(projected(*replay).family == TypeFamily::Date && projected(*replay,2).family == TypeFamily::Time &&
        projected(*replay,2).precision == 6 && projected(*replay,3).precision == 0 &&
        projected(*replay,3).family == TypeFamily::Timestamp && projected(*replay,4).precision == 3 &&
        projected(*replay,6).precision == 4 && projected(*replay,7).bits == 32, "date constructor lost target type");
  const auto truncation = convertSql(ms, pg,
      "SELECT DATETRUNC(isowk,DATEFROMPARTS(2021,1,1)), "
      "DATETRUNC(ms,DATETIME2FROMPARTS(2024,2,29,1,2,3,456999,6)), "
      "DATETRUNC(mi,TIMEFROMPARTS(22,23,24,1,3)), DATEPART(day,DATETRUNC(isowk,EOMONTH(DATEFROMPARTS(2024,3,1)))), "
      "DATETRUNC(yy,DATEFROMPARTS(NULL,1,1))");
  check(truncation.ok() && truncation.sql.find("2020-12-28") != std::string::npos &&
        truncation.sql.find("2024-02-29 01:02:03.456000") != std::string::npos &&
        truncation.sql.find("22:23:00.000") != std::string::npos && truncation.sql.find("'25'") != std::string::npos,
        "T-SQL truncation changed ISO week or scale");
  const auto truncReplay = parse(pg, truncation.sql);
  check(projected(*truncReplay,1).precision == 6 && projected(*truncReplay,2).precision == 3 &&
        projected(*truncReplay,4).family == TypeFamily::Date, "T-SQL truncation result type");
  const auto clocks = convertSql(ms, pg,
      "SELECT DATEPART(ns,TIMEFROMPARTS(1,2,3,4567891,7)) AS exact_ns, "
      "DATEDIFF_BIG(ns,DATETIME2FROMPARTS(9999,12,31,0,0,0,0,0),"
      "DATETIME2FROMPARTS(9999,12,30,23,59,59,9999999,7)), "
      "DATEDIFF(mcs,TIMEFROMPARTS(0,35,47,483648,6),TIMEFROMPARTS(0,0,0,0,0)), "
      "DATEDIFF(mcs,TIMEFROMPARTS(0,0,0,0,0),TIMEFROMPARTS(0,35,47,483647,6))");
  check(clocks.ok() && clocks.sql.find("exact_ns") != std::string::npos &&
        clocks.sql.find("'456789100'") != std::string::npos && clocks.sql.find("'-100'") != std::string::npos &&
        clocks.sql.find("'-2147483648'") != std::string::npos && clocks.sql.find("'2147483647'") != std::string::npos,
        "T-SQL tick and integer boundaries");
  const auto clockReplay = parse(pg, clocks.sql);
  check(projected(*clockReplay).bits == 32 && projected(*clockReplay,1).bits == 64 &&
        projected(*clockReplay,2).bits == 32, "T-SQL clock conversion changed result width");
  for (const auto *expr : {"DATETRUNC(week,DATEFROMPARTS(2024,1,1))",
                           "DATETRUNC(second,TIMEFROMPARTS(1,1,1,1,7))",
                           "DATETRUNC(month,DATEFROMPARTS(y,m,d))", "EOMONTH('01/02/2024')", "DATEFROMPARTS(yy,mm,dd)", "EOMONTH(GETDATE())",
                           "dbo.DATEFROMPARTS(2024,1,1)", "DATEFROMPARTS(2024,2,29) + 1",
                           "DATEDIFF(mcs,TIMEFROMPARTS(0,0,0,0,0),TIMEFROMPARTS(0,35,47,483648,6))",
                           "DATEDIFF(mcs,TIMEFROMPARTS(0,35,47,483649,6),TIMEFROMPARTS(0,0,0,0,0))",
                           "DATEDIFF_BIG(ns,DATETIME2FROMPARTS(1,1,1,0,0,0,0,0),DATETIME2FROMPARTS(9999,1,1,0,0,0,0,0))",
                           "DATEPART(ns,TIMEFROMPARTS(NULL,0,0,1,7))",
                           "DATEDIFF(ss,TIMEFROMPARTS(0,0,0,0,0),DATETIME2FROMPARTS(1900,1,1,0,0,0,0,0))",
                           "TIMEFROMPARTS(11,0,0,1,7)", "DATETIME2FROMPARTS(2024,2,29,0,0,0,0,7)",
                           "DATETIMEOFFSETFROMPARTS(2024,2,29,0,0,0,0,8,0,0)",
                           "DATETIMEFROMPARTS(2024,2,29,0,0,0,997)", "DATEFROMPARTS(NULL,1/0,1)"}) {
    const auto unsafe = convertSql(ms, pg, std::string("SELECT ") + expr);
    check(!unsafe.ok() && unsafe.sql.empty(), "unsafe T-SQL construction converted");
  }
  ConversionOptions legacy;
  legacy.targetLanguage.emplace().sqlServerMajor = 10;
  check(!convertSql(ms, ms, sql, legacy).ok() && convertSql(ms, ms, sql).ok(),
        "T-SQL constructors escaped destination version guard");
}

void sqlServerDateAdditionTest() {
  constexpr auto ms = Dialect::SQLServer, pg = Dialect::PostgreSQL;
  const std::string sql =
      "SELECT DATEADD(mm,1.99,DATEFROMPARTS(2024,1,31)) AS clipped, "
      "DATEADD(yy,-1.9,DATEFROMPARTS(2000,2,29)), DATEADD(day,1,'20240229'), "
      "DATEADD(ss,1,DATETIME2FROMPARTS(1999,12,31,23,59,59,456789,6)), "
      "DATEADD(mcs,-1,TIMEFROMPARTS(0,0,0,0,6)), DATEADD(day,NULL,DATEFROMPARTS(1,1,1)), "
      "DATEADD(mi,1,SMALLDATETIMEFROMPARTS(1900,1,1,0,0)), "
      "DATEPART(ns,DATEADD(ns,50,DATETIME2FROMPARTS(2024,1,1,0,0,0,0,7)))";
  const auto model = parse(ms, sql);
  check(projected(*model).family == TypeFamily::Date && projected(*model,2).flavor == "datetime" &&
        projected(*model,3).precision == 6 && projected(*model,4).family == TypeFamily::Time &&
        projected(*model,5).nullability == Nullability::Nullable &&
        projected(*model,6).flavor == "smalldatetime", "T-SQL date offset lost source type");
  const auto pretty = formatSql(ms, sql, {}, {});
  const auto native = generateSql(model->model, ms);
  check(pretty.ok() && native.ok(), "DATEADD native rendering");
  for (const auto &text : {native.sql, pretty.sql}) {
    const auto replay = parse(ms, text);
    for (int i = 0; i < 8; ++i)
      check(projected(*model,i) == projected(*replay,i), "DATEADD source type changed on replay");
  }
  const auto result = convertSql(ms, pg, sql);
  if (!result.ok()) throw std::runtime_error("DATEADD conversion: " + result.diagnostics.front().message);
  for (const auto *needle : {"clipped", "2024-02-29", "1999-02-28", "2024-03-01 00:00:00.000",
                             "2000-01-01 00:00:00.456789", "23:59:59.999999", "NULL", "1900-01-01 00:01:00", "'100'"})
    check(result.sql.find(needle) != std::string::npos, needle);
  const auto replay = parse(pg, result.sql);
  check(projected(*replay).family == TypeFamily::Date && projected(*replay,2).precision == 3 &&
        projected(*replay,3).precision == 6 && projected(*replay,4).family == TypeFamily::Time &&
        projected(*replay,5).family == TypeFamily::Date && projected(*replay,6).precision == 0 &&
        projected(*replay,7).bits == 32, "DATEADD PostgreSQL type regression");
  for (const auto *expr : {"DATEADD(day,1,'02/03/2024')", "DATEADD(day,delta,DATEFROMPARTS(2024,1,1))",
                           "DATEADD(day,1/0,DATEFROMPARTS(NULL,1,1))", "DATEADD(day,NULL,DATEFROMPARTS(1/0,1,1))",
                           "DATEADD(day,1,DATEFROMPARTS(9999,12,31))", "dbo.DATEADD(day,1,DATEFROMPARTS(2024,1,1))",
                           "DATEADD(ns,50,TIMEFROMPARTS(1,2,3,4,7))", "DATEADD(ms,1,TIMEFROMPARTS(1,2,3,0,0))",
                           "DATEADD(day,1,DATETIMEOFFSETFROMPARTS(2024,1,1,0,0,0,0,8,0,0))",
                           "DATEADD(day,1,DATEFROMPARTS(2024,1,1)) + 1", "DATEADD(ms,1,'20240229')"}) {
    const auto unsafe = convertSql(ms, pg, std::string("SELECT ") + expr);
    check(!unsafe.ok() && !unsafe.diagnostics.empty() && unsafe.sql.empty(), expr);
  }
  const auto iso = convertSql(ms, pg,
      "SELECT DATEADD(ms,10,'2024-02-29T23:59:59.990'), DATEADD(q,-1,'2024-05-31T12:34:56.12')");
  check(iso.ok() && iso.sql.find("2024-03-01 00:00:00.000") != std::string::npos &&
        iso.sql.find("2024-02-29 12:34:56.120") != std::string::npos, "DATEADD ISO timestamp");
  check(!convertSql(ms, pg, "SELECT DATEADD(dd,0,'2024-01-01T00:00:00.997')").ok(),
        "legacy datetime rounding lost in translation");
  const std::string large = "SELECT DATEADD(ss,2147483648,DATETIME2FROMPARTS(1970,1,1,0,0,0,0,0))";
  ConversionOptions options;
  options.language.sqlServerMajor = 16;
  check(!convertSql(ms, pg, large, options).ok() && !convertSql(ms, pg, large).ok(), "DATEADD offset version");
  options.language.sqlServerMajor = 17;
  const auto wide = convertSql(ms, pg, large, options);
  check(wide.ok() && wide.sql.find("2038-01-19 03:14:08") != std::string::npos, "DATEADD bigint offset");
  for (const auto &test : {std::pair{"SELECT DATEADD(day,3652059,DATEFROMPARTS(1,1,1))","3652059"},
                           std::pair{"SELECT DATEADD(day,1,'19000229')","'19000229'"}}) {
    const auto invalid = compile(ms, test.first);
    const std::string term(test.second);
    const auto at = std::string(test.first).find(term);
    check(!invalid->ok() && !invalid->diagnostics.empty() && invalid->diagnostics.front().range.begin == at &&
          invalid->diagnostics.front().range.end == at + term.size(), "DATEADD diagnostic lost source span");
  }
}

void sqlServerDateFunctionsTest() {
  const auto ms = Dialect::SQLServer;
  LanguageOptions language;
  language.sqlServerMajor = 16;
  ScriptContext script(ms, nullptr, {});
  const auto ddl = compile(ms, "CREATE TABLE events (dd DATE, finish DATETIMEOFFSET(4), n INT)", language, &script);
  check(ddl->ok() && !script.observe(ddl->model, ddl->model.roots.back()), "T-SQL calendar catalog");
  const std::string sql =
      "SELECT DATEDIFF(dd, dd, finish), DATEADD(DAY, n, dd), DATEDIFF_BIG(mcs, dd, finish), "
      "DATETRUNC(ms, finish), DATENAME(mm, dd), DATEPART(tz, finish), "
      "DATETRUNC(ISO_WEEK, '20241231'), DATEADD(mm, 2, '20240201'), DATEPART(yy, NULL) FROM events";
  const auto c = compile(ms, sql, language, &script);
  check(c->ok(), "T-SQL date function binding");
  const auto &q = c->model.front();
  const auto &args = q.expressions.at(q.projections.at(0).expression).operands;
  check(q.expressions.at(args[0]).kind == ExprKind::DatePart && !q.expressions.at(args[0]).binding &&
        q.expressions.at(args[1]).binding && q.expressions.at(args[2]).binding &&
        dumpAST(*c).find("datePart") != std::string::npos && dumpModel(*c).find("datePart") != std::string::npos,
        "T-SQL date part confused with column dd");
  check(projected(*c,0).bits == 32 && projected(*c,1).family == TypeFamily::Date && projected(*c,2).bits == 64 &&
        projected(*c,3).timeZone == TimeZoneKind::With && projected(*c,3).precision == 4 &&
        projected(*c,4).nationalCharacter == true && projected(*c,5).bits == 32 &&
        projected(*c,6).precision == 7 && projected(*c,7).flavor == "datetime" &&
        projected(*c,8).nullability == Nullability::Nullable, "T-SQL temporal result domain");
  FormatOptions format;
  format.language = language;
  const auto printed = generateSql(c->model, ms);
  const auto formatted = formatSql(ms, sql, {}, format);
  check(printed.ok() && formatted.ok(), "T-SQL unit generation or formatting failed");
  for (const auto &text : {printed.sql, formatted.sql}) {
    const auto again = compile(ms, text, language, &script);
    check(again->ok(), "T-SQL date replay failed");
    for (int i = 0; i < 9; ++i)
      check(projected(*c,i) == projected(*again,i), "T-SQL temporal type lost on replay");
  }
  for (const auto *prefix : {"dbo.DATEPART", "[DATEPART]"}) {
    const auto parsed = parse(ms, std::string("SELECT ") + prefix + "(dd, finish) FROM events");
    const auto &query = parsed->model.front();
    const auto &call = query.expressions.at(query.projections.front().expression);
    check(query.expressions.at(call.operands.front()).kind == ExprKind::Name,
          "user-defined date routine argument lost its column");
  }
  const std::string invalid = "SELECT DATETRUNC(nanosecond, SYSDATETIME())";
  const auto diag = compile(ms, invalid, language);
  check(!diag->ok() && !diag->diagnostics.empty() && diag->diagnostics.front().range.begin == invalid.find("nanosecond")
        && diag->diagnostics.front().range.end == invalid.find(','), "DATETRUNC diagnostic misses the unit");
  const auto pg = Dialect::PostgreSQL;
  const auto result = convertSql(ms, pg, "SELECT DATEDIFF(dd, '20000228', '20000301') AS leap_days, "
      "DATEDIFF_BIG(mm, '20240101', '20231231'), DATEPART(dy, '20241231')");
  check(result.ok() && result.sql.find("DATEDIFF") == std::string::npos &&
        result.sql.find("leap_days") != std::string::npos && result.sql.find("'-1'") != std::string::npos &&
        result.sql.find("'366'") != std::string::npos, "T-SQL date transfer changed boundary count");
  const auto target = parse(pg, result.sql);
  check(projected(*target,0).bits == 32 && projected(*target,1).bits == 64 && projected(*target,2).bits == 32,
        "T-SQL date transfer lost integer width");
  for (const auto *input : {"SELECT DATEDIFF(day, '20240101', '20240202') + 1",
                             "SELECT DATEDIFF(day, '20240101', NULL)", "SELECT DATEPART(dw, '20240101')",
                             "SELECT DATEDIFF(dd, '19000229', '19000301')", "SELECT DATENAME(month, '20240101')",
                             "SELECT DATEDIFF(hour, '20240101', '20240102')", "SELECT DATETRUNC(week, '20240101')",
                             "SELECT DATEPART(day, '01/02/03')", "SELECT DATEADD(day, 1, GETDATE())"}) {
    const auto unsafe = convertSql(ms, pg, input);
    check(!unsafe.ok() && unsafe.sql.empty() && !unsafe.diagnostics.empty(), input);
  }
  ConversionOptions options;
  options.language.sqlServerMajor = 17;
  options.targetLanguage.emplace().sqlServerMajor = 12;
  check(!convertSql(ms, ms, "SELECT DATEADD(ms, CAST(n AS BIGINT), GETDATE()) FROM events", options).ok() &&
        convertSql(ms, ms, "SELECT DATEADD(ms, CAST(n AS INT), GETDATE()) FROM events", options).ok() &&
        convertSql(ms, ms, "SELECT DATEADD(ms, -2147483648.9, GETDATE())", options).ok(),
        "DATEADD downgrade did not distinguish narrow and wide offsets");
  for (const auto *input : {"SELECT DATEDIFF_BIG(yy, '20230101', '20230101')",
                             "SELECT DATETRUNC(week, GETDATE())",
                             "SELECT DATEADD(ms, 2147483648, GETDATE())"}) {
    check(!convertSql(ms, ms, input, options).ok(), "date function escaped target version guard");
    check(convertSql(ms, ms, input).ok(), "date function failed native transfer");
  }
}

void damengDateFunctions() {
  constexpr DialectProfile dm{Dialect::Oracle, SqlExtension::Dameng};
  LanguageOptions language;
  language.extension = dm.extension;
  ScriptContext script(dm.dialect, nullptr, {});
  const std::string invalid = "SELECT DATEADD(unsupported_unit, 1, CURRENT_DATE)";
  const auto error = compile(dm.dialect, invalid, language);
  check(!error->ok() && !error->diagnostics.empty() &&
        error->diagnostics.front().range.begin == invalid.find("unsupported_unit") &&
        error->diagnostics.front().range.end == invalid.find(','), "DM8 unit diagnostic missed invalid token");
  const auto ddl = compile(dm.dialect, "CREATE TABLE events (dd DATE, finish DATE, n INT)", language, &script);
  check(ddl->ok() && !script.observe(ddl->model, ddl->model.roots.back()), "DM8 date columns");
  const std::string sql =
      "SELECT DATEDIFF(dd, finish), DATEDIFF(dd, dd, finish), "
      "DATEADD(SQL_TSI_MONTH, n, dd), DATEADD(SS, 4, TIME '09:00:00'), "
      "BIGDATEDIFF(US, dd, finish), DATEPART(yy, NULL), DATE_PART(DY, dd) FROM events";
  const auto c = compile(dm.dialect, sql, language, &script);
  check(c->ok(), "DM8 date function binding");
  const auto &q = c->model.front();
  const auto argument = [&](int p, int i) -> const ModelExpression & {
    return q.expressions.at(q.expressions.at(q.projections.at(p).expression).operands.at(i));
  };
  check(argument(0,0).binding && argument(0,0).kind == ExprKind::Name &&
        argument(1,0).kind == ExprKind::DatePart && !argument(1,0).binding &&
        argument(1,0).value == "DD" && argument(1,1).binding && argument(1,2).binding,
        "DM8 DATEDIFF unit shadowed by column or implicit date treated as unit");
  check(dumpAST(*c).find("datePart") != std::string::npos && dumpModel(*c).find("datePart") != std::string::npos,
        "date part missing from AST or IR");
  check(projected(*c,0).bits == 32 && projected(*c,1).bits == 32 &&
        projected(*c,2).family == TypeFamily::Timestamp && projected(*c,3).family == TypeFamily::Time &&
        projected(*c,4).bits == 64 && projected(*c,5).nullability == Nullability::Nullable &&
        projected(*c,6).family == TypeFamily::Integer, "DM8 date function type or NULL semantics");
  const auto replay = generateSql(c->model, dm);
  FormatOptions format;
  format.language = language;
  const auto formatted = formatSql(dm.dialect, sql, {}, format);
  check(replay.ok() && formatted.ok(), "DM8 date unit generation or formatting");
  for (const auto &text : {formatted.sql, replay.sql}) {
    const auto again = compile(dm.dialect, text, language, &script);
    check(again->ok(), "DM8 date function replay");
    for (int i = 0; i < 7; ++i)
      check(projected(*c,i) == projected(*again,i), "DM8 date function domain changed");
  }
  const auto oracle = parse(Dialect::Oracle, "SELECT DATEPART(dd, finish) FROM events");
  const auto &native = oracle->model.front();
  check(native.expressions.at(native.expressions.at(native.projections.front().expression).operands[0]).kind ==
        ExprKind::Name, "DM8 date grammar leaked into Oracle");
  ConversionOptions options;
  options.language = language;
  const std::string firstSql = "SELECT DATE_PART(dd, 'year'), DATE_PART(COALESCE(dd,finish),'month') FROM events";
  const auto first = compile(dm.dialect, firstSql, language, &script);
  check(first->ok(), "DM8 date-first signature");
  const auto &query = first->model.front();
  const auto &args = query.expressions.at(query.projections.front().expression).operands;
  check(query.expressions.at(args[0]).binding && query.expressions.at(args[1]).kind == ExprKind::DatePart &&
        query.expressions.at(args[1]).value == "YEAR" && projected(*first).bits == 32,
        "DM8 date-first binding or date unit");
  const auto printed = generateSql(first->model, dm);
  const auto pretty = formatSql(dm.dialect, firstSql, {}, format);
  check(printed.ok() && pretty.ok() && printed.sql.find("'YEAR'") != std::string::npos &&
        compile(dm.dialect, printed.sql, language, &script)->ok() &&
        compile(dm.dialect, pretty.sql, language, &script)->ok(), "DM8 date-first replay");
  const std::string intervals =
      "SELECT TIMESTAMPADD(SQL_TSI_FRAC_SECOND,5,TIMESTAMP '2023-02-10 08:12:20.300'), "
      "TIMESTAMPDIFF(SQL_TSI_FRAC_SECOND,TIMESTAMP '2023-02-14 12:10:10.000',TIMESTAMP '2023-02-14 12:09:09.300'), "
      "ADD_MONTHS(DATE '2024-02-29',1), ADD_DAYS(TIMESTAMP '2024-02-28 10:22:33',1), ADD_WEEKS(DATE '2024-01-01',1)";
  const auto source = compile(dm.dialect, intervals, language);
  check(source->ok(), "DM8 interval function signatures");
  const auto nativeSql = generateSql(source->model, dm);
  const auto intervalFormat = formatSql(dm.dialect, intervals, {}, format);
  check(nativeSql.ok() && intervalFormat.ok(), "DM8 interval function replay");
  for (const auto &text : {nativeSql.sql, intervalFormat.sql}) {
    const auto again = compile(dm.dialect, text, language);
    check(again->ok(), "DM8 interval function round trip");
    for (int i = 0; i < 5; ++i)
      check(projected(*source,i) == projected(*again,i), "DM8 interval function type changed");
  }
  const auto converted = convertSql(dm.dialect, Dialect::PostgreSQL, intervals, options);
  if (!converted.ok()) throw std::runtime_error("DM8 time conversion: " + converted.diagnostics.front().message);
  for (const auto *needle : {"2023-02-10 08:12:20.305000", "-60700", "2024-03-31", "2024-02-29", "2024-01-08"})
    check(converted.sql.find(needle) != std::string::npos, needle);
  const auto convertedPg = parse(Dialect::PostgreSQL, converted.sql);
  check(projected(*convertedPg,0).family == TypeFamily::Timestamp && projected(*convertedPg,0).precision == 6 &&
        projected(*convertedPg,1).bits == 32 && projected(*convertedPg,2).family == TypeFamily::Date &&
        projected(*convertedPg,3).family == TypeFamily::Date && projected(*convertedPg,4).family == TypeFamily::Date,
        "DM8 interval conversion changed result type");
  const auto shifted = convertSql(dm.dialect, Dialect::PostgreSQL,
      "SELECT DATEADD(HH,4,TIMESTAMP '2022-09-19 16:09:35'), DATEADD(SS,10,TIME '14:05:47.555'), "
      "DATEADD(WW,15,DATE '2023-06-09'), DATE_PART(DATE '2024-02-29','dy'), "
      "DATEPART(MI, TIMESTAMP '2024-02-29 00:58:59.001')", options);
  if (!shifted.ok()) throw std::runtime_error("DM8 DATEADD: " + shifted.diagnostics.front().message);
  for (const auto *needle : {"2022-09-19 20:09:35.000000", "14:05:57.555000", "2023-09-22 00:00:00.000000", "60", "58"})
    check(shifted.sql.find(needle) != std::string::npos, needle);
  const auto shiftedPg = parse(Dialect::PostgreSQL, shifted.sql);
  check(projected(*shiftedPg,0).family == TypeFamily::Timestamp && projected(*shiftedPg,0).precision == 6 &&
        projected(*shiftedPg,1).family == TypeFamily::Time && projected(*shiftedPg,1).precision == 6 &&
        projected(*shiftedPg,2).family == TypeFamily::Timestamp && projected(*shiftedPg,3).bits == 32,
        "DM8 date transfer changed output type");
  for (const auto *expr : {"DATEADD(month,1,DATE '2024-02-29')",
                           "ADD_MONTHS(TIMESTAMP '2024-02-29 11:00:00',1)",
                           "TIMESTAMPDIFF(month,DATE '2024-01-31',DATE '2024-02-29')",
                           "TIMESTAMPDIFF(day,DATE '2024-01-31',TIMESTAMP '2024-02-29 00:00:00')",
                           "TIMESTAMPADD(day,NULL,DATE '2000-01-01')", "ADD_DAYS(DATE '1582-10-15',-1)", "DATEADD(ss,1,TIME '23:59:59')",
                           "DATEADD(dd,-1,DATE '1582-10-15')", "DATEADD(dd,1.5,DATE '2000-01-01')",
                           "DATEADD(dd,NULL,DATE '2024-02-29')", "DATE_PART(DATE '2024-01-01','weekday')",
                           "DATEADD(day,1,TIMESTAMP '2000-01-01 12:00:00+01:00')",
                           "DATEADD(dd,1,DATE '2024-02-29') + 1"}) {
    const auto denied = convertSql(dm.dialect, Dialect::PostgreSQL, std::string("SELECT ") + expr, options);
    check(!denied.ok() && denied.sql.empty() && !denied.diagnostics.empty(), expr);
  }
  const auto transfer = convertSql(dm.dialect, Dialect::PostgreSQL,
      "SELECT DATEDIFF(DATE '2024-03-01', DATE '2024-02-28'), "
      "DATEDIFF(dd, DATE '2024-02-28', DATE '2024-03-01')", options);
  check(transfer.ok() && transfer.sql.find("DATEDIFF") == std::string::npos, "DM8 DATEDIFF transfer rejected");
  const auto dates = parse(Dialect::PostgreSQL, transfer.sql);
  const auto &target = dates->model.front();
  for (const auto &column : target.projections) {
    const auto &delta = target.expressions.at(column.expression);
    check(delta.kind == ExprKind::Binary && delta.value == "-" &&
          target.expressions.at(delta.operands[0]).value == "2024-03-01" &&
          target.expressions.at(delta.operands[1]).value == "2024-02-28", "DM8 date subtraction reversed");
  }
  for (const auto *sql : {"SELECT DATEDIFF(MONTH, DATE '2024-02-28', DATE '2024-03-01')",
                          "SELECT DATEDIFF(DAY, DATE '1500-01-01', DATE '2020-01-02')",
                          "SELECT DATEDIFF(DAY, TIMESTAMP '2020-01-01 23:59:00', DATE '2020-01-02')",
                          "SELECT DATEDIFF(NULL, DATE '2020-01-02')",
                          "SELECT DATEDIFF(DATE '2020-01-01', DATE '2020-01-02') + 1"}) {
    const auto rejected = convertSql(dm.dialect, Dialect::PostgreSQL, sql, options);
    check(!rejected.ok() && rejected.sql.empty() && !rejected.diagnostics.empty(), sql);
  }
}

void damengCalendarDomains() {
  constexpr auto ora = Dialect::Oracle;
  const DialectProfile dm{ora, SqlExtension::Dameng};
  LanguageOptions language;
  language.extension = dm.extension;
  const auto ts = catalogTypeFromText(dm, "TIMESTAMP");
  const auto dt = catalogTypeFromText(dm, "DATETIME");
  const auto date = catalogTypeFromText(dm, "DATE");
  const auto local = catalogTypeFromText(dm, "TIMESTAMP(9) WITH LOCAL TIME ZONE");
  const auto zone = catalogTypeFromText(dm, "DATETIME WITH TIME ZONE");
  check(ts && dt && *ts == *dt && ts->precision == 6 && ts->timeZone == TimeZoneKind::Without &&
        date && date->family == TypeFamily::Date && local && local->precision == 9 &&
        local->timeZone == TimeZoneKind::Local && zone && zone->timeZone == TimeZoneKind::With &&
        !catalogTypeFromText(dm, "TIMESTAMP(10)"), "DM8 catalog temporal domains");
  const std::string sql = "select datetime '2020-02-29 00:01:02.034', timestamp '2020-02-29 00:01:02.034', "
      "date '2020-02-29', datetime '2020/2/29 0:01:02.123456789 +08:00', "
      "current_date, current_time, curtime(0), localtime(5), current_timestamp(9), localtimestamp, "
      "cast('2020-02-29 00:01:02' as timestamp(9) with local time zone)";
  const auto original = compile(ora, sql, language);
  check(original->ok(), "DM8 native temporal expressions");
  const auto type = [&](int id) -> const SqlType & { return projected(*original, id); };
  check(type(0) == type(1) && type(1).precision == 3 && type(2).family == TypeFamily::Date &&
        type(3).precision == 9 && type(3).timeZone == TimeZoneKind::With &&
        type(4).family == TypeFamily::Date && type(5).precision == 6 && type(5).timeZone == TimeZoneKind::With &&
        type(6).precision == 0 && type(6).timeZone == TimeZoneKind::With &&
        type(7).precision == 5 && type(7).timeZone == TimeZoneKind::Without &&
        type(8).precision == 9 && type(8).timeZone == TimeZoneKind::With &&
        type(9).precision == 6 && type(9).timeZone == TimeZoneKind::Without &&
        type(10).timeZone == TimeZoneKind::Local, "DM8 clock precision or time zone lost");
  const auto emitted = generateSql(original->model, dm);
  FormatOptions format;
  format.language = language;
  const auto formatted = formatSql(ora, sql, {}, format);
  check(emitted.ok() && formatted.ok() && formatted.sql.find("DATETIME '2020-02-29") != std::string::npos,
        "DM8 native generation or literal formatting");
  for (const auto &replay : {emitted.sql, formatted.sql}) {
    const auto reparsed = compile(ora, replay, language);
    check(reparsed->ok(), "DM8 temporal reparse");
    for (int i=0; i<11; ++i)
      check(type(i) == projected(*reparsed, i), "DM8 temporal domain changed on replay");
  }
  ScriptContext script(ora, nullptr, {});
  for (const auto *ddl : {"CREATE TABLE agenda (a DATE, b DATETIME, c TIME)",
                          "ALTER TABLE agenda ADD (d DATETIME WITH TIME ZONE)"}) {
    const auto entry = compile(ora, ddl, language, &script);
    check(entry->ok() && !script.observe(entry->model, entry->model.roots.back()),
          "DM8 calendar declaration in script");
  }
  const auto query = compile(ora, "SELECT a,b,c,d FROM agenda", language, &script);
  check(query->ok() && projected(*query,0).family == TypeFamily::Date &&
        projected(*query,1).precision == 6 && projected(*query,2).precision == 0 &&
        projected(*query,3).precision == 6 && projected(*query,3).timeZone == TimeZoneKind::With,
        "script DDL lost the DM8 profile");
  const auto fields = compile(ora,
      "SELECT EXTRACT(YEAR FROM DATE '2024-02-29'), EXTRACT(SECOND FROM TIME '12:00:01.35'), "
      "EXTRACT(WEEK FROM DATE '2024-12-11'), EXTRACT(MINUTE FROM NULL), NOW(9), GETDATE()", language);
  check(fields->ok() && projected(*fields,0).family == TypeFamily::Integer &&
        projected(*fields,1).family == TypeFamily::Decimal && projected(*fields,1).scale == 2 &&
        projected(*fields,2).family == TypeFamily::Integer && projected(*fields,3).nullability == Nullability::Nullable &&
        projected(*fields,4).precision == 9 && projected(*fields,5).precision == 6, "DM8 EXTRACT types or clocks");
  const auto emittedFields = generateSql(fields->model, dm);
  check(emittedFields.ok() && compile(ora, emittedFields.sql, language)->ok(), "DM8 EXTRACT native replay");
  const auto oracle = parse(ora, "SELECT DATE '2020-02-29', CURRENT_DATE FROM SYS.DUAL");
  check(projected(*oracle,0).flavor == "oracle-date" && projected(*oracle,1).flavor == "oracle-date",
        "DM8 clock semantics leaked into Oracle");
}

void damengTimeDomains() {
  const DialectProfile dm{Dialect::Oracle, SqlExtension::Dameng};
  const auto plain = catalogTypeFromText(dm, "TIME");
  const auto zoned = catalogTypeFromText(dm, "TIME(6) WITH TIME ZONE");
  check(plain && plain->precision == 0 && zoned && zoned->precision == 6 &&
        zoned->timeZone == TimeZoneKind::With && !catalogTypeFromText(dm, "TIME(7)"),
        "DM8 TIME catalog precision and offset");
  LanguageOptions options;
  options.extension = SqlExtension::Dameng;
  const auto sample = compile(Dialect::Oracle,
      "SELECT TIME '09:10:21 +8:00', COALESCE(NULL,TIME '12:01:01.123',TIME '00:00:00.000')", options);
  check(sample->ok() && projected(*sample,0).timeZone == TimeZoneKind::With &&
        projected(*sample,1).family == TypeFamily::Time && projected(*sample,1).precision == 3 &&
        projected(*sample,1).timeZone == TimeZoneKind::Without, "DM8 TIME literal and COALESCE type");
  const auto emitted = generateSql(sample->model, dm);
  check(emitted.ok(), "DM8 TIME native generation");
  const auto again = compile(Dialect::Oracle, emitted.sql, options);
  check(again->ok() && projected(*again,0) == projected(*sample,0) &&
        projected(*again,1) == projected(*sample,1), "DM8 TIME offset or fraction lost on reparse");
  check(!catalogTypeFromText(dm, "TIME WITH LOCAL TIME ZONE") &&
        !catalogTypeFromText(dm, "TIME WITHOUT TIME ZONE"), "DM8 catalog accepted an unsupported zone");
  const auto mixed = compile(Dialect::Oracle,
      "SELECT COALESCE(TIME '00:00:00',TIME '12:00:00.125 +08:00'), "
      "CAST('12:00:00' AS TIME), CAST('09:30:00 -02:00' AS TIME(6) WITH TIME ZONE)", options);
  check(mixed->ok() && projected(*mixed).family == TypeFamily::Time &&
        projected(*mixed).timeZone == TimeZoneKind::Unknown && !projected(*mixed).precision &&
        projected(*mixed,1).precision == 0 && projected(*mixed,1).timeZone == TimeZoneKind::Without &&
        projected(*mixed,2).precision == 6 && projected(*mixed,2).timeZone == TimeZoneKind::With,
        "DM8 mixed zones need a session policy and explicit casts must preserve their declared type");
}
void oracleNullExpressions() {
  constexpr auto ora = Dialect::Oracle;
  for (const auto extension : {SqlExtension::None, SqlExtension::Dameng}) {
    const DialectProfile profile{ora, extension};
    bool coalesce = false, nullif = false;
    for (const auto &entry : builtinOperators(profile)) {
      if (entry.name == "COALESCE") coalesce = entry.minArguments == 2 && entry.maxArguments > 2;
      if (entry.name == "NULLIF") nullif = entry.minArguments == 2 && entry.maxArguments == 2;
    }
    check(coalesce && nullif, "NULLIF/COALESCE completion and binder signatures disagree");
    LanguageOptions language;
    language.extension = extension;
    const bool dm = extension == SqlExtension::Dameng;
    const auto c = compile(ora,
        std::string("SELECT COALESCE(NULL,0,1), COALESCE(NULL,NULL), NULLIF(-1,-1), NULLIF(0,-1), "
                    "NULLIF(7,NULL), COALESCE(NULLIF(1,1), 5), COALESCE('',NULL)") + (dm ? "" : " FROM SYS.DUAL"),
        language);
    check(c->ok(), "native null function types");
    const auto domain = dm ? TypeFamily::Integer : TypeFamily::Decimal;
    for (int i : {0,2,3,4,5}) check(projected(*c,i).family == domain, "conditional lost numeric domain");
    for (int i : {0,3,4,5})
      check(projected(*c,i).nullability == Nullability::NotNull, "conditional lost nonnull result");
    for (int i : {1,2,6})
      check(projected(*c,i).nullability != Nullability::NotNull, "conditional declared a nullable result nonnull");
    const auto emitted = generateSql(c->model, profile);
    check(emitted.ok(), "native null expression generation");
    const auto again = compile(ora, emitted.sql, language);
    check(again->ok(), "native null expression reparse");
    for (std::size_t i=0; i<7; ++i)
      check(projected(*c,i) == projected(*again,i), "native null expression changed on reparse");
  }
  const auto c = parse(ora, "SELECT NULLIF(1,CAST(2 AS BINARY_FLOAT)), "
      "COALESCE(1,CAST(3 AS BINARY_DOUBLE),CAST(2 AS BINARY_FLOAT)), COALESCE(2, 4.5), "
      "NULLIF(CAST(NULL AS NUMBER),4), COALESCE(7,1/0), NULLIF(2,1.25) FROM SYS.DUAL");
  check(projected(*c).bits == 32 && projected(*c,1).bits == 64 &&
        projected(*c,2).family == TypeFamily::Decimal && projected(*c,5).family == TypeFamily::Decimal,
        "Oracle COALESCE and NULLIF must promote numeric arguments");
  check(projected(*c,3).nullability == Nullability::Nullable &&
        projected(*c,4).nullability == Nullability::NotNull, "typed NULL or short circuit was lost");
}
void oracleExtrema() {
  constexpr auto oracle = Dialect::Oracle;
  const auto c = parse(oracle,
      "SELECT GREATEST(10,'3'), LEAST('3',10), GREATEST(1,2.5,NULL), LEAST(3,''), "
      "GREATEST(1,CAST(3 AS BINARY_FLOAT)), LEAST(CAST(4 AS BINARY_FLOAT),CAST(3 AS BINARY_DOUBLE)), "
      "LEAST(CAST('x' AS NVARCHAR2(1)), 'longer'), GREATEST(DATE '2024-02-01', DATE '2024-02-29'), "
      "LEAST(NULL,1) FROM SYS.DUAL");
  check(projected(*c).family == TypeFamily::Decimal && projected(*c).nullability == Nullability::NotNull &&
        projected(*c,1).family == TypeFamily::VarCharacter, "Oracle extremum ignored the first expression");
  check(projected(*c,2).family == TypeFamily::Decimal && projected(*c,2).nullability == Nullability::Nullable &&
        projected(*c,3).nullability == Nullability::Nullable && projected(*c,8).nullability == Nullability::Nullable,
        "Oracle extremum lost a NULL or empty string");
  check(projected(*c,4).family == TypeFamily::Floating && projected(*c,4).bits == 32 &&
        projected(*c,5).family == TypeFamily::Floating && projected(*c,5).bits == 64,
        "Oracle extremum binary float precedence");
  check(projected(*c,6).family == TypeFamily::VarCharacter && projected(*c,6).nationalCharacter == true &&
        !projected(*c,6).length && projected(*c,7).flavor == "oracle-date",
        "Oracle extremum changed character set, length or DATE domain");
  LanguageOptions dm;
  dm.extension = SqlExtension::Dameng;
  const auto d = compile(oracle, "SELECT GREAT(1,3), GREATEST(1,NULL), LEAST('','z'), GREAT(3,2.5)", dm);
  check(d->ok() && projected(*d).family == TypeFamily::Integer && projected(*d).nullability == Nullability::NotNull &&
        projected(*d,1).nullability == Nullability::Unknown && projected(*d,2).nullability == Nullability::Unknown &&
        projected(*d,3).family == TypeFamily::Numeric, "DM extrema assumed an Oracle compatibility mode");
  for (const auto *item : {c.get(), d.get()}) {
    const auto profile = item->model.sourceProfile();
    const auto generated = generateSql(item->model, profile);
    check(generated.ok(), "extremum generation");
    const auto recompiled = compile(oracle, generated.sql, profile.extension == SqlExtension::Dameng ? dm : LanguageOptions{});
    check(recompiled->ok() && recompiled->model.front().projections.size() == item->model.front().projections.size(),
          "extremum reparse");
    for (std::size_t i=0; i<item->model.front().projections.size(); ++i)
      check(projected(*recompiled,i) == projected(*item,i), "extremum result changed after round trip");
  }
}
void extremeTypes() {
  constexpr auto sql = Dialect::SQLServer;
  const auto c = parse(sql, "SELECT GREATEST(1,NULL), LEAST(NULL,NULL), GREATEST(1,CAST(2 AS BIGINT))");
  check(projected(*c).family == TypeFamily::Integer && projected(*c).nullability == Nullability::NotNull &&
        projected(*c,1).bits == 32 && projected(*c,1).nullability == Nullability::Nullable &&
        projected(*c,2).bits == 64, "T-SQL extrema precedence or NULL handling");
  std::string args = "SELECT GREATEST(1";
  for (int i=1; i<254; ++i) args += ",1";
  check(compile(sql,args + ")")->ok() && !compile(sql,args + ",1)")->ok(), "T-SQL extrema argument limit");
  const auto my = parse(Dialect::MySQL, "SELECT GREATEST(1,NULL), LEAST(1,2)");
  check(projected(*my).nullability == Nullability::Nullable && projected(*my).bits == 64 &&
        projected(*my,1).nullability == Nullability::NotNull, "MySQL extrema must propagate NULL");
  const auto pg = parse(Dialect::PostgreSQL, "SELECT GREATEST(1,NULL), LEAST(NULL,NULL)");
  check(projected(*pg).nullability == Nullability::NotNull && projected(*pg).bits == 32 &&
        projected(*pg,1).flavor == "TEXT" && projected(*pg,1).nullability == Nullability::Nullable,
        "PostgreSQL extrema common type or NULL handling");
}
void sqlServerChoose() {
  constexpr auto dialect = Dialect::SQLServer;
  const auto c = parse(dialect,
      "SELECT CHOOSE(1,10,NULL), CHOOSE(2,10,NULL), CHOOSE(0,10,20), CHOOSE(3,10,20), "
      "CHOOSE(NULL,10,20), CHOOSE(1.999,123,NULL), CHOOSE(2.9,NULL,4), CHOOSE(-1,1,2), "
      "CHOOSE(1,CAST(1 AS SMALLINT), CAST(2 AS BIGINT)), CHOOSE(1, N'ab', N'longer'), "
      "CHOOSE(1,1.2,34.56), CHOOSE(1,1,'2'), CHOOSE(1.2, 'ab','cde')");
  for (auto i : {0, 5, 6})
    check(projected(*c,i).nullability == Nullability::NotNull, "CHOOSE missed selected branch");
  for (auto i : {1, 2, 3, 4, 7})
    check(projected(*c,i).nullability == Nullability::Nullable, "CHOOSE lost implicit or selected NULL");
  check(projected(*c,8).bits == 64 && projected(*c,9).nationalCharacter == true &&
        projected(*c,9).length == 6, "CHOOSE lost result width");
  check(projected(*c,10).precision == 4 && projected(*c,10).scale == 2 &&
        projected(*c,11).family == TypeFamily::Integer &&
        projected(*c,12).family == TypeFamily::VarCharacter && projected(*c,12).length == 3,
        "CHOOSE included index in type precedence or lost branch precision");
  const auto dynamic = parse(dialect, "SELECT CHOOSE(t.pos,1,2) FROM slots AS t");
  check(projected(*dynamic).nullability == Nullability::Nullable, "CHOOSE dynamic index can miss");
  const auto native = generateSql(c->model, dialect);
  check(native.ok() && native.sql.find("CHOOSE(") != std::string::npos, "CHOOSE native spelling");
  const auto copy = parse(dialect, native.sql);
  for (std::size_t i = 0; i < c->model.front().projections.size(); ++i) {
    const auto &a = projected(*c,i), &b = projected(*copy,i);
    check(a.family == b.family && a.nullability == b.nullability && a.length == b.length &&
          a.precision == b.precision && a.scale == b.scale, "CHOOSE result changed during native round trip");
  }
}
void sqlServerNullReplacement() {
  constexpr auto dialect = Dialect::SQLServer;
  const auto c = parse(dialect, "SELECT ISNULL(NULL, 1), ISNULL(NULL, NULL), "
      "ISNULL(CAST(NULL AS VARCHAR(3)), 'longer'), ISNULL(NULL, N'你好'), "
      "ISNULL(CAST(NULL AS SMALLINT), 42), ISNULL(CAST(NULL AS DECIMAL(9,2)), 3.14159)");
  check(projected(*c).family == TypeFamily::Integer && projected(*c).bits == 32 &&
        projected(*c).nullability == Nullability::NotNull, "ISNULL untyped first argument");
  check(projected(*c, 1).bits == 32 && projected(*c, 1).nullability == Nullability::Nullable,
        "ISNULL two NULL constants");
  check(projected(*c, 2).length == 3 && projected(*c, 2).lengthUnit == LengthUnit::Bytes,
        "ISNULL widened fixed replacement length");
  check(projected(*c, 3).length == 2 && projected(*c, 3).nationalCharacter == true,
        "ISNULL lost Unicode replacement");
  check(projected(*c, 4).bits == 16 && projected(*c, 4).nullability == Nullability::NotNull,
        "ISNULL widened first integer argument");
  check(projected(*c, 5).precision == 9 && projected(*c, 5).scale == 2, "ISNULL changed fixed precision");
  const auto sql = generateSql(c->model, dialect);
  check(sql.ok() && compile(dialect, sql.sql)->ok(), "ISNULL round trip failed");
  const auto cases = parse(dialect,
      "SELECT IIF(1 < 2, CAST(1 AS smallint), CAST(2 AS bigint)), IIF(1 < 2, 'ab', 'longer'), "
      "COALESCE(CAST(NULL AS int), CAST(2 AS bigint)), CASE 1 WHEN 2 THEN 1.25 WHEN 3 THEN 987.1 ELSE NULL END, "
      "IIF(1 < 2, 1, 2.5), IIF(1 < 2, N'你好', N'文档说明')");
  check(projected(*cases).bits == 64 && projected(*cases, 2).bits == 64, "SQL Server integer precedence");
  check(projected(*cases, 1).length == 6 && projected(*cases, 5).length == 4 &&
        projected(*cases, 5).nationalCharacter == true, "SQL Server branch text width");
  check(projected(*cases, 3).precision == 5 && projected(*cases, 3).scale == 2 &&
        projected(*cases, 3).nullability == Nullability::Nullable, "SQL Server decimal branch shape");
  check(projected(*cases, 4).family == TypeFamily::Decimal && !projected(*cases, 4).precision,
        "SQL Server parameterization-dependent precision must stay unknown");
}
void oracleConditionalTypes() {
  bool lnnvlSignature = false, decodeSignature = false;
  for (const auto &entry : builtinOperators(Dialect::Oracle)) {
    if (entry.name == "LNNVL") lnnvlSignature = entry.minArguments == 1 && entry.maxArguments == 1;
    if (entry.name == "DECODE") decodeSignature = entry.minArguments == 3 && entry.maxArguments == 255;
  }
  check(lnnvlSignature && decodeSignature, "Oracle completion and binding disagree on arity");
  const auto lnnvl = parse(Dialect::Oracle,
      "SELECT CASE WHEN LNNVL(NULL = 0) THEN 1 ELSE 0 END FROM SYS.DUAL");
  const auto &q = lnnvl->model.front();
  const auto &condition = q.expressions.at(q.expressions.at(q.projections.front().expression).operands.front());
  const auto &type = lnnvl->model.types.get(condition.sqlType);
  check(condition.kind == ExprKind::Call && condition.type == ValueType::Boolean &&
        type.family == TypeFamily::Boolean && type.nullability == Nullability::NotNull,
        "LNNVL returns a non-null truth value");
  const auto rendered = generateSql(lnnvl->model, Dialect::Oracle);
  check(rendered.ok() && rendered.sql.find("LNNVL(") != std::string::npos &&
        compile(Dialect::Oracle, rendered.sql)->ok(), "native LNNVL round trip");
  const auto decoded = parse(Dialect::Oracle,
      "SELECT DECODE(NULL,NULL,7,99), DECODE(1,2,7), DECODE(1,1,NULL,42), "
      "DECODE(1,1,CAST(2 AS BINARY_FLOAT),4), DECODE(1,1,2,1,NULL) FROM SYS.DUAL");
  check(projected(*decoded).family == TypeFamily::Decimal &&
        projected(*decoded).nullability == Nullability::NotNull &&
        projected(*decoded, 1).nullability == Nullability::Nullable &&
        projected(*decoded, 4).nullability == Nullability::NotNull, "Oracle DECODE selected branch");
  check(projected(*decoded, 2).family == TypeFamily::VarCharacter &&
        projected(*decoded, 3).family == TypeFamily::Floating, "Oracle DECODE coercion");
  std::string limit = "SELECT DECODE(0";
  for (int pair = 0; pair < 127; ++pair) limit += ",1,2";
  check(compile(Dialect::Oracle, limit + ") FROM SYS.DUAL")->ok() &&
        !compile(Dialect::Oracle, limit + ",0) FROM SYS.DUAL")->ok(), "Oracle DECODE component limit");
  auto c = parse(Dialect::Oracle, "SELECT NVL(NULL, 1), NVL('A', 3), NVL(1, 2.5), "
                 "NVL2('X', 1, NULL), NVL2('', NULL, 3), NVL2(NULL, 7, NULL) FROM SYS.DUAL");
  check(projected(*c).family == TypeFamily::Integer && projected(*c).nullability == Nullability::NotNull,
        "NVL lost its non-null fallback");
  check(projected(*c, 1).family == TypeFamily::VarCharacter &&
        valueCategory(projected(*c, 2)) == ValueType::Decimal, "Oracle NVL coercion direction");
  check(projected(*c, 3).nullability == Nullability::NotNull &&
        projected(*c, 4).nullability == Nullability::NotNull &&
        projected(*c, 5).nullability == Nullability::Nullable, "NVL2 selected the wrong nullable branch");
  LanguageOptions dm;
  dm.extension = SqlExtension::Dameng;
  auto dmDecode = compile(Dialect::Oracle, "SELECT DECODE(1,1,7), DECODE(1,2,7)", dm);
  check(dmDecode->ok() && projected(*dmDecode).family == TypeFamily::Integer &&
        projected(*dmDecode).nullability == Nullability::NotNull &&
        projected(*dmDecode, 1).nullability == Nullability::Nullable, "DM DECODE result domain");
  for (const auto *fixture : {decoded.get(), dmDecode.get()}) {
    const auto profile = fixture->model.sourceProfile();
    const auto rewritten = generateSql(fixture->model, profile);
    check(rewritten.ok() && rewritten.sql.find("DECODE(") != std::string::npos, "native DECODE generation");
    const auto roundTrip = compile(Dialect::Oracle, rewritten.sql,
                                   profile.extension == SqlExtension::Dameng ? dm : LanguageOptions{});
    check(roundTrip->ok() && roundTrip->model.front().projections.size() == fixture->model.front().projections.size(),
          "native DECODE reparse");
    for (std::size_t i = 0; i < fixture->model.front().projections.size(); ++i) {
      const auto &before = projected(*fixture, i), &after = projected(*roundTrip, i);
      check(before.family == after.family && before.nullability == after.nullability && before.bits == after.bits,
            "DECODE result changed after round trip");
    }
  }
  const auto bytes = parse(Dialect::PostgreSQL, "SELECT decode('41','hex')");
  check(valueCategory(projected(*bytes)) == ValueType::Binary, "native PostgreSQL decode lost byte result");
  auto native = compile(Dialect::Oracle, "SELECT '', ISNULL(NULL, 3), IFNULL(4, NULL), NVL('', NULL)", dm);
  check(native->ok(), "Dameng fallback fixture");
  check(projected(*native).nullability == Nullability::Unknown &&
        projected(*native, 1).nullability == Nullability::NotNull &&
        projected(*native, 2).family == TypeFamily::Integer &&
        projected(*native, 3).nullability != Nullability::NotNull, "Dameng empty-string or fallback type");
  auto sql = generateSql(native->model, DialectProfile{Dialect::Oracle, SqlExtension::Dameng});
  check(sql.ok() && compile(Dialect::Oracle, sql.sql, dm)->ok(), "Dameng fallback round trip");
  check(!compile(Dialect::Oracle, "SELECT ISNULL(1,2) FROM SYS.DUAL")->syntaxValid, "ISNULL escaped Dameng profile");
}

void mysqlConditionalTypes() {
  for (auto dialect : {Dialect::MySQL, Dialect::MariaDB, Dialect::TiDB, Dialect::OceanBase}) {
    auto c = parse(dialect, "SELECT IF(2 < 3, 11, 22), IF(NULL, 'a', 'b'), IF(1 < 2, NULL, 3), "
                            "IF(1 = 2, NULL, NULL), IFNULL(NULL, 4), IFNULL(NULL, NULL), IF(0, 'abc', 2)");
    const auto &q = c->model.front();
    auto category = [&](std::size_t i) { return q.expressions.at(q.projections.at(i).expression).type; };
    check(category(0) == ValueType::Integer && projected(*c).family == TypeFamily::Integer &&
          projected(*c).nullability == Nullability::NotNull, "IF condition polluted integer result");
    check(category(1) == ValueType::String && projected(*c, 1).nullability == Nullability::NotNull,
          "NULL condition made both string branches nullable");
    check(projected(*c, 2).family == TypeFamily::Integer && projected(*c, 2).nullability == Nullability::Nullable,
          "IF lost nullable result");
    check(category(3) == ValueType::Null && projected(*c, 3).family == TypeFamily::Null,
          "IF returned the predicate type for two NULL branches");
    check(projected(*c, 4).family == TypeFamily::Integer && projected(*c, 4).nullability == Nullability::NotNull,
          "IFNULL lost the non-null fallback");
    check(projected(*c, 5).nullability == Nullability::Nullable, "IFNULL(NULL,NULL) must stay nullable");
    check(projected(*c, 6).family == (dialect == Dialect::MySQL ? TypeFamily::String : TypeFamily::Unknown),
          "mixed IF results used the wrong dialect's coercion policy");
  }
  constexpr auto my = Dialect::MySQL;
  const auto numbers = parse(my, "SELECT IF(1, 1.25, 12.345), IFNULL(1.2, 22), IF(0, 1.1, 1e2), "
      "IF(0, 5, 9223372036854775808), CASE 7 WHEN 1 THEN 0.123 ELSE 456 END, "
      "COALESCE(NULL, 3.00, 124), IF(1, CAST(12 AS DECIMAL(7,2)), 0), "
      "IF(NULL, IF(1, 12.3, 0.04), 1000)");
  const auto exact = [&](int i, int precision, int scale) {
    const auto &type = projected(*numbers, i);
    return type.family == TypeFamily::Decimal && type.precision == precision && type.scale == scale;
  };
  check(exact(0, 5, 3) && exact(1, 3, 1), "MySQL decimal branch shape");
  check(projected(*numbers, 2).family == TypeFamily::Floating && projected(*numbers, 2).bits == 64,
        "MySQL approximate branch lost double precision");
  check(exact(3, 19, 0), "MySQL unsigned BIGINT and signed result wrapped to signed integer");
  check(exact(4, 6, 3) && exact(5, 5, 2) && exact(6, 7, 2) && exact(7, 6, 2),
        "MySQL CASE/COALESCE selected the wrong operands");
  const auto text = parse(my, "SELECT IF(1, _utf8mb4'测试', _utf8mb4'猫'), IFNULL(_binary't', _binary'abc'), "
      "IF(0, CAST('foo' AS CHAR(3)), CAST('longer' AS CHAR(12))), IF(1, _latin1'a', _utf8mb4'b'), "
      "IFNULL('value', 23), IF(1, 'xyz', 123), IF(1, 'abc', 'defgh')");
  check(projected(*text).length == 2 && projected(*text).lengthUnit == LengthUnit::Characters &&
        projected(*text).characterSet == std::vector<std::string>{"utf8mb4"}, "UTF8MB4 measured in bytes");
  check(projected(*text, 1).length == 3 && projected(*text, 1).lengthUnit == LengthUnit::Bytes,
        "binary fallback lost its byte width");
  check(projected(*text, 2).length == 12, "CHAR fallback truncated to first argument");
  check(!projected(*text, 3).length && projected(*text, 3).characterSet.empty() &&
        projected(*text, 3).collation.empty(), "mixed charset acquired a definite width or encoding");
  check(projected(*text, 4).family == TypeFamily::String && !projected(*text, 4).length &&
        projected(*text, 4).nullability == Nullability::NotNull && projected(*text, 6).length == 5 &&
        text->model.front().expressions.at(text->model.front().projections[5].expression).type == ValueType::String,
        "conditional text domain lost width or nullability");
}

void h2PostgresTypeAndCatalogModes() {
  const auto compiled = parse(Dialect::H2,
      "SET MODE PostgreSQL; CREATE TABLE ledger (value_num NUMERIC); "
      "SELECT value_num, CAST(1 AS MONEY), CAST(1 AS OID), GREATEST(NULL, 12), "
      "LOG(100), EXTRACT(DOW FROM DATE '2026-12-06'), ARRAY_SLICE(ARRAY[1,2,3], 0, 5) FROM ledger; "
      "SET MODE REGULAR; SELECT value_num, CAST(1 AS NUMERIC) FROM ledger;");
  const auto &model = compiled->model;
  const auto type = [&](const ModelStatement &query, std::size_t projection) -> const SqlType & {
    return model.types.get(query.expressions.at(query.projections.at(projection).expression).sqlType);
  };
  const auto &pg = model.at(model.roots.at(2) - 1);
  const auto &regular = model.at(model.roots.at(4) - 1);
  check(pg.ext().h2ActiveMode == SqlExtension::H2Postgres && regular.ext().h2ActiveMode == SqlExtension::None,
        "H2 IR lost the effective per-statement mode");
  check(type(pg, 0).flavor == "decfloat" && type(pg, 0).precision == 100000,
        "H2 PostgreSQL unsized NUMERIC must be a 100000-digit decimal float");
  check(type(pg, 1).family == TypeFamily::Decimal && type(pg, 1).precision == 19 && type(pg, 1).scale == 2,
        "H2 PostgreSQL MONEY lost its fixed decimal domain");
  check(type(pg, 2).family == TypeFamily::Integer && type(pg, 2).bits == 32,
        "H2 PostgreSQL OID lost its integer representation");
  check(type(pg, 3).family == TypeFamily::Integer && type(pg, 3).nullability == Nullability::NotNull,
        "H2 PostgreSQL GREATEST must ignore a NULL alongside a known non-NULL value");
  check(type(pg, 4).family == TypeFamily::Floating && type(pg, 4).bits == 64,
        "H2 LOG lost its double result");
  check(type(pg, 5).family == TypeFamily::Integer && type(pg, 5).bits == 32,
        "H2 EXTRACT except EPOCH must produce INTEGER");
  check(type(pg, 6).arrayDimensions == 1 && type(pg, 6).family == TypeFamily::Integer,
        "H2 ARRAY_SLICE lost its input's array type");
  check(type(regular, 0) == type(pg, 0) && type(regular, 1).flavor != "decfloat",
        "H2 SET MODE reinterpreted an existing field or failed to change a new cast");
}
void h2MsSqlServerModeTypes() {
  const auto compilation = parse(Dialect::H2,
      "SET MODE MSSQLServer; SELECT 'east' + 'west', '5' + 4, 0xFE00, "
      "CAST(NULL AS SMALLMONEY), CAST(NULL AS DATETIME2), CAST(NULL AS DATETIMEOFFSET(6)), "
      "CAST(NULL AS SMALLDATETIME), CAST(NULL AS UNIQUEIDENTIFIER);");
  const auto &model = compilation->model;
  const auto &query = model.at(model.roots.at(1) - 1);
  const auto type = [&](std::size_t index) -> const SqlType & {
    return model.types.get(query.expressions.at(query.projections.at(index).expression).sqlType);
  };
  check(query.ext().h2ActiveMode == SqlExtension::H2MsSqlServer && valueCategory(type(0)) == ValueType::String &&
        type(1).family == TypeFamily::Integer && type(2).length == 2,
        "H2 MSSQLServer lost concatenation, numeric coercion, or hexadecimal binary width");
  check(type(3).family == TypeFamily::Decimal && type(3).precision == 10 && type(3).scale == 4 &&
        type(4).family == TypeFamily::Timestamp && type(4).precision == 7 &&
        type(5).family == TypeFamily::Timestamp && type(5).timeZone == TimeZoneKind::With &&
        type(5).precision == 6 && type(6).precision == 0,
        "H2 MSSQLServer lost the native dimensions of a compatibility type");
  check(type(7).opaqueName == std::vector<std::string>{"UUID"}, "H2 MSSQLServer UNIQUEIDENTIFIER did not resolve to UUID");
}
void h2MySqlModeTypes() {
  const auto compilation = parse(Dialect::H2,
      "SELECT 0xFF; SET MODE MySQL; "
      "CREATE TABLE ledger (entered DATETIME(3), fiscal_year YEAR(4)); "
      "SELECT 0xFF, 0x, entered, fiscal_year FROM ledger; "
      "SET MODE MariaDB; SELECT 0x0102; SET MODE REGULAR; SELECT 0xFF;");
  const auto &program = compilation->model;
  const auto projection = [&](std::size_t statement, std::size_t column) -> const SqlType & {
    const auto &query = program.at(program.roots.at(statement) - 1);
    return program.types.get(query.expressions.at(query.projections.at(column).expression).sqlType);
  };
  check(projection(0, 0).family == TypeFamily::Integer && projection(7, 0).family == TypeFamily::Integer,
        "H2 Regular lost its hexadecimal integer type around mode changes");
  check(projection(3, 0).family == TypeFamily::VarBinary && projection(3, 0).length == 1 &&
        projection(3, 1).family == TypeFamily::VarBinary && projection(3, 1).length == 0 &&
        projection(5, 0).family == TypeFamily::VarBinary && projection(5, 0).length == 2,
        "H2 MySQL-family hexadecimal data must retain binary width, including zero bytes");
  check(projection(3, 2).family == TypeFamily::Timestamp && projection(3, 2).precision == 3 &&
        projection(3, 3).family == TypeFamily::Integer && projection(3, 3).bits == 16,
        "H2 MySQL-family DATETIME and YEAR must use H2 storage types");
}
void firebirdExtendedTypes() {
  constexpr auto fb = Dialect::Firebird;
  const auto wide = declared(fb, "INT128");
  check(wide.family == TypeFamily::Integer && wide.bits == 128 && wide.unsignedInteger == false,
        "Firebird INT128 lost its signed range");
  const auto decimal = declared(fb, "DECIMAL");
  const auto numeric = declared(fb, "NUMERIC(4,2)");
  check(decimal.precision == 9 && decimal.bits == 32 && numeric.bits == 16 && numeric.scale == 2,
        "Firebird fixed-point declarations use different physical domains");
  const auto decfloat = catalogTypeFromText(fb, "decfloat(16)");
  const auto zoned = catalogTypeFromText(fb, "timestamp with time zone");
  check(decfloat && decfloat->precision == 16 && decfloat->flavor == "firebird-decfloat",
        "Firebird decimal floating-point catalog type was confused with binary FLOAT");
  check(zoned && zoned->family == TypeFamily::Timestamp && zoned->timeZone == TimeZoneKind::With &&
        zoned->precision == 4, "Firebird zoned time lost its fractional precision or zone");

  const std::string source = "SELECT 2147483648, -2147483648, 9223372036854775808, -9223372036854775808, "
      "170141183460469231731687303715884105727, -170141183460469231731687303715884105728, "
      "170141183460469231731687303715884105728, 92233720368547758.08, "
      "CAST(1 AS INT128) * 3.14, CAST(1 AS BIGINT) / 2, "
      "CAST(1 AS DECFLOAT(16)) + CAST(2 AS DECFLOAT(16)), CAST(1 AS DECFLOAT(16)) * 2, "
      "CAST(1 AS FLOAT(24)), CAST(1 AS FLOAT(25)) FROM RDB$DATABASE;";
  const auto values = parse(fb, source);
  check(projected(*values, 0).bits == 64 && projected(*values, 1).bits == 32 &&
        projected(*values, 2).bits == 128 && projected(*values, 3).bits == 64,
        "Firebird integer literals lost asymmetric signed boundaries");
  check(projected(*values, 4).bits == 128 && projected(*values, 5).bits == 128 &&
        projected(*values, 6).family == TypeFamily::Floating && projected(*values, 6).precision == 34,
        "Firebird literal overflow must promote only past the signed 128-bit boundary");
  check(projected(*values, 7).bits == 128 && projected(*values, 7).scale == 2 &&
        projected(*values, 8).family == TypeFamily::Decimal && projected(*values, 8).scale == 2 &&
        projected(*values, 9).family == TypeFamily::Integer && projected(*values, 9).bits == 128,
        "Firebird exact numeric arithmetic changed width or scale");
  check(projected(*values, 10).precision == 16 && projected(*values, 11).precision == 34 &&
        projected(*values, 12).bits == 32 && projected(*values, 13).bits == 64,
        "Firebird arithmetic or FLOAT precision lost the decimal and binary distinction");
  const auto generated = generateSql(values->model, fb);
  check(generated.ok() && generated.sql.find("AS INT128") != std::string::npos &&
        generated.sql.find("AS DECFLOAT(16)") != std::string::npos, "Firebird built-in type names were quoted as domains");
  const auto replay = parse(fb, generated.sql);
  for (std::size_t i = 0; i < 14; ++i)
    check(projected(*replay, i) == projected(*values, i), "Firebird generated SQL changed a result type");
  const auto aggregates = parse(fb, "SELECT SUM(CAST(1 AS BIGINT)), AVG(CAST(1 AS BIGINT)), "
      "SUM(CAST(1 AS DECFLOAT(16))), AVG(CAST(1 AS DECFLOAT(16))), "
      "MIN(CAST(1 AS NUMERIC(10,3))) FROM RDB$DATABASE;");
  check(projected(*aggregates, 0).bits == 128 && projected(*aggregates, 1).bits == 64 &&
        projected(*aggregates, 2).precision == 34 && projected(*aggregates, 3).precision == 16 &&
        projected(*aggregates, 4).scale == 3 && projected(*aggregates, 0).nullability == Nullability::Nullable,
        "Firebird aggregate promotions or NULL handling do not match the native result");
  const auto ddl = convertSql(fb, Dialect::PostgreSQL, "CREATE TABLE t (x DECIMAL(19,0));");
  check(!ddl.ok() && ddl.sql.empty(), "Firebird physical decimal range was silently narrowed");

  const auto nullArithmetic = parse(fb, "SELECT CAST(1 AS REAL)+NULL, CAST(1 AS NUMERIC(9,2))*NULL, "
      "NULL / CAST(1 AS BIGINT), CAST(1 AS DECFLOAT(16))/NULL FROM RDB$DATABASE;");
  check(projected(*nullArithmetic, 0).bits == 64 && projected(*nullArithmetic, 1).scale == 4 &&
        projected(*nullArithmetic, 2).bits == 128 && projected(*nullArithmetic, 3).precision == 16 &&
        projected(*nullArithmetic, 2).nullability == Nullability::Nullable,
        "Firebird untyped NULL did not participate in native arithmetic promotion");
  const auto hex = parse(fb, "SELECT 0xffffffff, 0x000000001, 0x80000000000000000000000000000000 FROM RDB$DATABASE;");
  check(projected(*hex, 0).bits == 32 && projected(*hex, 1).bits == 64 && projected(*hex, 2).bits == 128 &&
        projected(*hex, 2).unsignedInteger == false, "Firebird hexadecimal literal lost its signed width");
  const auto hexReplay = generateSql(hex->model, fb);
  check(hexReplay.ok() && hexReplay.sql.find("0x80000000000000000000000000000000") != std::string::npos,
        "Firebird hexadecimal literal failed to round trip");

  LanguageOptions legacy;
  legacy.nativeProductVersion = parseEngineVersion("3.0.13");
  const std::string legacySql = "SELECT CAST(1 AS FLOAT(7)), CAST(1 AS FLOAT(8)), CAST(5 AS BIGINT)/2 FROM RDB$DATABASE;";
  const auto old = compile(fb, legacySql, legacy);
  check(old->ok() && projected(*old, 0).bits == 32 && projected(*old, 1).bits == 64 && projected(*old, 2).bits == 64,
        "Firebird 3 used Firebird 4 floating-point precision or integer arithmetic");
  const auto converted = generateSql(old->model, fb);
  check(converted.ok() && converted.sql.find("DOUBLE PRECISION") != std::string::npos,
        "Firebird FLOAT regeneration lost precision across server versions");
  check(projected(*parse(fb, converted.sql), 1).bits == 64,
        "regenerated Firebird 3 FLOAT changed storage width on Firebird 4 or newer");
}
void firebirdDecimalSessionContext() {
  constexpr auto fb = Dialect::Firebird;
  const auto session = parse(fb, "SET DECFLOAT ROUND HALF_EVEN; SET DECFLOAT TRAPS TO OVERFLOW; "
      "SAVEPOINT checkpoint; SET DECFLOAT ROUND FLOOR; SET DECFLOAT TRAPS TO; "
      "ROLLBACK TO SAVEPOINT checkpoint; SELECT 1 FROM RDB$DATABASE; COMMIT; "
      "ALTER SESSION RESET; SELECT 2 FROM RDB$DATABASE;");
  const auto root = [&](std::size_t index) -> const ModelStatement & {
    return session->model.at(session->model.roots.at(index) - 1);
  };
  check(root(0).ext().firebirdSession && root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit,
        "Firebird DECFLOAT setting was treated as transactional");
  check(root(3).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::HalfEven &&
        root(6).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::Floor &&
        root(6).context.firebirdDecFloat.traps && root(6).context.firebirdDecFloat.traps->mask == 0,
        "Firebird rollback restored the DECFLOAT session settings or lost explicit empty traps");
  check(root(8).transactionEffect == TransactionEffect::Dynamic &&
        !root(9).context.firebirdDecFloat.rounding && !root(9).context.firebirdDecFloat.traps,
        "Firebird reset guessed the connection's initial DECFLOAT settings");
  check(dumpAST(*session).find("\"traps\":[\"OVERFLOW\"]") != std::string::npos &&
        dumpModel(*session).find("\"firebirdDecFloatRounding\":\"FLOOR\"") != std::string::npos,
        "Firebird session settings or their effective context were omitted from the compiler output");
}
void firebirdTimeZoneExpressions() {
  constexpr auto fb = Dialect::Firebird;
  const auto session = parse(fb, "SET TIME ZONE '+05:30'; SET DECFLOAT ROUND FLOOR; SAVEPOINT mark; "
      "SET TIME ZONE '-03:45'; ROLLBACK TO SAVEPOINT mark; "
      "SELECT TIME '12:00:00' AT LOCAL, TIMESTAMP '2026-12-04 12:00:00' AT TIME ZONE NULL, "
      "EXTRACT(TIMEZONE_MINUTE FROM CURRENT_TIME), EXTRACT(SECOND FROM CURRENT_TIME) FROM RDB$DATABASE; "
      "SET TIME ZONE LOCAL; SELECT 1 FROM RDB$DATABASE; SET TIME ZONE 'UTC'; COMMIT; "
      "ALTER SESSION RESET; SELECT 2 FROM RDB$DATABASE;");
  const auto root = [&](std::size_t index) -> const ModelStatement & {
    return session->model.at(session->model.roots.at(index) - 1);
  };
  const auto setting = std::get_if<FirebirdTimeZoneSetting>(&root(0).ext().firebirdSession->action);
  check(setting && setting->zone == "+05:30" && root(0).transactionEffect == TransactionEffect::NonTransactionalWithoutCommit,
        "Firebird SET TIME ZONE did not lower as attachment state");
  check(root(5).context.firebirdTimeZone && *root(5).context.firebirdTimeZone == "-03:45" &&
        root(5).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::Floor,
        "Firebird rollback or time zone setting changed the attachment settings");
  check(!root(7).context.firebirdTimeZone && root(7).context.firebirdDecFloat.rounding == FirebirdDecFloatRounding::Floor &&
        !root(11).context.firebirdTimeZone && !root(11).context.firebirdDecFloat.rounding,
        "Firebird LOCAL guessed the default zone or reset unrelated state");
  const auto projection = [&](std::size_t index) -> const SqlType & {
    const auto &q = root(5);
    return session->model.types.get(q.expressions.at(q.projections.at(index).expression).sqlType);
  };
  check(projection(0).family == TypeFamily::Time && projection(0).timeZone == TimeZoneKind::With && projection(0).precision == 4 &&
        projection(1).family == TypeFamily::Timestamp && projection(1).timeZone == TimeZoneKind::With &&
        projection(1).nullability == Nullability::Nullable,
        "Firebird AT lost the native result zone, family or NULL propagation");
  check(projection(2).family == TypeFamily::Integer && projection(2).bits == 16 &&
        projection(3).family == TypeFamily::Decimal && projection(3).bits == 32 && projection(3).scale == 4,
        "Firebird EXTRACT changed the native descriptor type");
  check(dumpAST(*session).find("\"timeZone\":\"+05:30\"") != std::string::npos &&
        dumpModel(*session).find("\"firebirdTimeZone\":\"-03:45\"") != std::string::npos,
        "Firebird time zone spelling or effective state was omitted from the compiler output");
  const std::string sql = "SELECT TIME '12:00:00' AT TIME ZONE 'UTC' AT LOCAL FROM RDB$DATABASE;";
  const auto native = convertSql(fb, fb, sql);
  check(native.ok() && projected(*parse(fb, native.sql)).timeZone == TimeZoneKind::With,
        "Firebird AT lost its type after native regeneration");
  check(!convertSql(fb, Dialect::PostgreSQL, sql).ok() &&
        !convertSql(fb, Dialect::PostgreSQL, "SET TIME ZONE LOCAL").ok(),
        "Firebird time zone behavior crossed into a different session model");
  ConversionOptions legacy;
  legacy.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  check(!convertSql(fb, fb, sql, legacy).ok() &&
        !convertSql(fb, fb, "SELECT EXTRACT(TIMEZONE_HOUR FROM CURRENT_TIME) FROM RDB$DATABASE;", legacy).ok(),
        "Firebird zone expressions bypassed the target version boundary");
}
void firebirdTemporalLiterals() {
  constexpr auto fb = Dialect::Firebird;
  const std::string sql =
      "SELECT TIME '12:00:00 America/New_York', TIMESTAMP '2026-07-10 12:00:00-04:00', "
      "TIME '02:15.1234', TIMESTAMP '2026-07-10' FROM RDB$DATABASE";
  const auto typed = parse(fb, sql);
  check(projected(*typed, 0).family == TypeFamily::Time && projected(*typed, 0).timeZone == TimeZoneKind::With &&
        projected(*typed, 1).family == TypeFamily::Timestamp && projected(*typed, 1).timeZone == TimeZoneKind::With &&
        projected(*typed, 2).timeZone == TimeZoneKind::Without && projected(*typed, 3).timeZone == TimeZoneKind::Without,
        "Firebird typed literals lost the zone selected by the value");
  const auto emitted = convertSql(fb, fb, sql);
  check(emitted.ok() && emitted.sql.find("TIMESTAMP '2026-07-10 12:00:00-04:00'") != std::string::npos &&
        projected(*parse(fb, emitted.sql), 1) == projected(*typed, 1),
        "Firebird zoned literal spelling or type changed after regeneration");
  const auto diagnostic = compile(fb, "SELECT TIME /* zone */ '12:00:00+14:01' FROM RDB$DATABASE");
  check(!diagnostic->ok() && diagnostic->syntaxValid &&
        diagnostic->source.slice(diagnostic->diagnostics.front().range) == "+14:01",
        "Firebird offset diagnostic did not highlight the written zone");

  ConversionOptions legacyTarget;
  legacyTarget.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  check(!convertSql(fb, fb, sql, legacyTarget).ok() &&
        !convertSql(fb, fb, "SELECT TIME '12:34.01' FROM RDB$DATABASE", legacyTarget).ok() &&
        convertSql(fb, fb, "SELECT TIME '12:34:56.1234', DATE '4 DEC 2026' FROM RDB$DATABASE", legacyTarget).ok(),
        "Firebird downgrade emitted a zoned literal or changed the parsed clock value");
  ConversionOptions legacySource;
  legacySource.language.nativeProductVersion = parseEngineVersion("3.0.13");
  legacySource.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("5.0.4");
  check(!convertSql(fb, fb, "SELECT TIME '12:34-14:00' FROM RDB$DATABASE", legacySource).ok() &&
        !convertSql(fb, fb, "SELECT DATE 'TODAY' FROM RDB$DATABASE", legacySource).ok() &&
        convertSql(fb, fb, "SELECT DATE '2026-12-04' FROM RDB$DATABASE", legacySource).ok(),
        "Firebird upgrade changed a legacy date or clock literal");
}
void firebirdStringLiterals() {
  constexpr auto fb = Dialect::Firebird;
  const std::string sql = "SELECT X'55 54' /* bytes */ '43' AS octets, "
      "'a''b' /* text */ 'c' AS text_value, X'' AS empty FROM RDB$DATABASE";
  const auto source = parse(fb, sql);
  const auto &query = source->model.front();
  const auto &bytes = query.expressions.at(query.projections[0].expression);
  const auto &text = query.expressions.at(query.projections[1].expression);
  check(bytes.kind == ExprKind::BinaryLiteral && bytes.value == "555443" &&
        text.kind == ExprKind::String && text.value == "a'bc",
        "Firebird segmented literals did not produce one typed value");
  check(projected(*source).family == TypeFamily::Binary && projected(*source).length == 3 &&
        projected(*source).characterSet == std::vector<std::string>{"OCTETS"} &&
        projected(*source, 2).length == 0,
        "Firebird binary literals lost their fixed byte width or charset");
  const auto formatted = formatSql(fb, sql);
  check(formatted.ok() && formatted.sql.find("/* bytes */") != std::string::npos &&
        formatted.sql.find("/* text */") != std::string::npos && parse(fb, formatted.sql)->ok(),
        "Firebird formatter changed a segmented literal or lost its comments");
  ConversionOptions oldTarget;
  oldTarget.targetLanguage.emplace().nativeProductVersion = parseEngineVersion("3.0.13");
  const auto compact = convertSql(fb, fb, sql, oldTarget);
  check(compact.ok() && compact.sql.find("X'555443'") != std::string::npos &&
        compact.sql.find("'a''bc'") != std::string::npos,
        "Firebird IR emission did not produce a single literal for the older grammar");
  const auto broken = compile(fb, "SELECT TIME '12:00:00' /* input */ '+14:01' FROM RDB$DATABASE");
  check(broken->syntaxValid && !broken->ok() &&
        broken->source.slice(broken->diagnostics.front().range) == "+14:01",
        "Firebird diagnostic did not map a logical zone back across literal segments");
}
void firebirdLiteralCharsets() {
  constexpr auto fb = Dialect::Firebird;
  const std::string sql = "SELECT _UTF8 X'53C3A46765', _OCTETS 'ab', _ASCII X'00', _UTF8 'é' FROM RDB$DATABASE;";
  const auto source = parse(fb, sql);
  check(projected(*source, 0).family == TypeFamily::Character && projected(*source, 0).length == 4 &&
        projected(*source, 0).characterSet == std::vector<std::string>{"UTF8"} &&
        projected(*source, 1).family == TypeFamily::Binary && projected(*source, 1).length == 2 &&
        projected(*source, 2).length == 1 && projected(*source, 3).length == 1,
        "Firebird introduced literals lost their declared encoding or character width");
  const auto emitted = convertSql(fb, fb, sql);
  check(emitted.ok() && emitted.sql.find("_UTF8 X'53C3A46765'") != std::string::npos &&
        emitted.sql.find("_OCTETS 'ab'") != std::string::npos &&
        projected(*parse(fb, emitted.sql)) == projected(*source),
        "Firebird introduced literals changed encoding after regeneration");
  check(dumpAST(*source).find("\"firebirdLiteralCharset\":{\"name\":\"UTF8\"") != std::string::npos &&
        dumpModel(*source).find("\"firebirdLiteralCharset\":{\"name\":\"OCTETS\"") != std::string::npos &&
        !convertSql(fb, Dialect::PostgreSQL, "SELECT _OCTETS 'ab' FROM RDB$DATABASE").ok(),
        "Firebird character set was not retained in the compiler outputs or conversion guard");
  const auto zone = parse(fb, "SET TIME ZONE _ASCII X'2B30313A3032'; SELECT 1 FROM RDB$DATABASE");
  const auto setting = std::get_if<FirebirdTimeZoneSetting>(&zone->model.front().ext().firebirdSession->action);
  const auto &effectiveZone = zone->model.queries.back().context.firebirdTimeZone;
  check(setting && setting->binary && setting->zone == "+01:02" && setting->charset && setting->charset->name == "ASCII" &&
        effectiveZone && *effectiveZone == "+01:02",
        "Firebird encoded time zone literal did not establish the effective zone");
  const auto settingSql = generateSql(zone->model, fb);
  check(settingSql.ok() && settingSql.sql.find("SET TIME ZONE _ASCII X'2B30313A3032'") != std::string::npos,
        "Firebird SET TIME ZONE lost the binary spelling or character set");
}
void duckDbNumericDomains() {
  constexpr auto pg = Dialect::PostgreSQL;
  const DialectProfile duck{pg, SqlExtension::DuckDb};
  const auto decimal = catalogTypeFromText(duck, "DECIMAL");
  check(decimal && decimal->precision == 18 && decimal->scale == 3, "DuckDB decimal default was lost");
  const auto wide = catalogTypeFromText(duck, "UINT128");
  check(wide && wide->bits == 128 && wide->unsignedInteger == true, "DuckDB unsigned integer width was lost");
  check(!catalogTypeFromText(duck, "DECIMAL(39,1)"), "DuckDB accepted an oversized DECIMAL");
  LanguageOptions options;
  options.extension = duck.extension;
  const std::string source = "SELECT 5 / 2, -5 // 2, CAST(5 AS SMALLINT) // 2, CAST(5 AS FLOAT) / 2, 5 // 2.0";
  const auto unknown = compile(pg, source, options);
  check(unknown->ok() && projected(*unknown).family == TypeFamily::Unknown,
        "unknown DuckDB integer division setting produced a definite type");
  options.duckDbIntegerDivision = false;
  const auto floating = compile(pg, source, options);
  check(floating->ok() && projected(*floating).family == TypeFamily::Floating && projected(*floating).bits == 64,
        "DuckDB default integer operand division must return DOUBLE");
  check(projected(*floating, 1).family == TypeFamily::Integer && projected(*floating, 1).bits == 32 &&
        projected(*floating, 2).bits == 16, "DuckDB // did not preserve the signed integer width");
  check(projected(*floating, 3).family == TypeFamily::Floating && projected(*floating, 3).bits == 32 &&
        projected(*floating, 4).bits == 64, "DuckDB floating and decimal division result types differ");
  options.duckDbIntegerDivision = true;
  const auto integer = compile(pg, source, options);
  check(integer->ok() && projected(*integer).family == TypeFamily::Integer,
        "DuckDB integer_division setting did not affect /");
  check(!compile(pg, source)->ok(), "DuckDB integer division was accepted by the native PostgreSQL frontend");
  check(dumpModel(*integer).find("\"dialectProfile\":\"duckdb\"") != std::string::npos,
        "DuckDB model did not expose its actual dialect profile");
}
void canonicalArena() {
  TypeContext arena;check(arena.size()==1,"unknown type sentinel missing");
  SqlType integer;integer.family=TypeFamily::Integer;integer.bits=32;
  auto first=arena.intern(integer);check(first==arena.intern(integer),"types are not canonical");
  auto notNull=arena.withNullability(first,Nullability::NotNull);
  check(first!=notNull && arena.get(first).nullability==Nullability::Unknown,"nullability changed canonical source type");
  auto copy=arena;check(copy.get(notNull)==arena.get(notNull),"copy lost type IDs");
  copy.withNullability(first,Nullability::Nullable);check(copy.size()>arena.size(),"copy shares mutable type state");
  bool limited=false;try{arena.withNullability(first,Nullability::Nullable,arena.size());}catch(const std::length_error&){limited=true;}
  check(limited,"type count limit ignored");
  SqlType opaque;opaque.opaqueName={std::string(65537,'x')};limited=false;
  try{arena.intern(opaque);}catch(const std::length_error&){limited=true;}
  check(limited,"type payload limit ignored");
  check(categoryType(ValueType::Decimal).family==TypeFamily::Numeric,"coarse numeric facts falsely claim exact decimal");
  check(categoryType(ValueType::String).family==TypeFamily::String,"coarse string facts falsely claim a native VARCHAR domain");
}
void declaredDomains() {
  auto my=declared(Dialect::MySQL,"DECIMAL");check(my.precision==10 && my.scale==0,"MySQL decimal defaults");
  auto ms=declared(Dialect::SQLServer,"DECIMAL");check(ms.precision==18 && ms.scale==0,"SQL Server decimal defaults");
  auto pg=declared(Dialect::PostgreSQL,"NUMERIC");check(!pg.precision && !pg.scale,"unconstrained numeric invented typmod");
  auto oracleDecimal=declared(Dialect::Oracle,"DECIMAL");check(oracleDecimal.precision==38 && oracleDecimal.scale==0,"Oracle DECIMAL confused with unconstrained NUMBER");
  auto zeroFill=declared(Dialect::MySQL,"INTEGER ZEROFILL");check(zeroFill.unsignedInteger==true,"ZEROFILL unsigned domain lost");
  auto ora=declared(Dialect::Oracle,"NUMBER");check(!ora.precision && !ora.scale,"unconstrained NUMBER invented scale");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{{Dialect::MySQL,"DECIMAL(65,30)"},{Dialect::MariaDB,"DECIMAL(65,38)"},
      {Dialect::PostgreSQL,"NUMERIC(4,-2)"},{Dialect::PostgreSQL,"NUMERIC(2,3)"},{Dialect::Oracle,"NUMBER(38,-84)"},{Dialect::SQLServer,"DECIMAL(38,38)"}})
    check(declared(test.first,test.second).family==TypeFamily::Decimal,"decimal declaration not preserved");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{{Dialect::MySQL,"DECIMAL(66,2)"},{Dialect::MySQL,"DECIMAL(4,5)"},
      {Dialect::PostgreSQL,"NUMERIC(1001,2)"},{Dialect::PostgreSQL,"NUMERIC(2,-1001)"},{Dialect::Oracle,"NUMBER(0)"},
      {Dialect::Oracle,"NUMBER(2,-85)"},{Dialect::SQLServer,"DECIMAL(2,3)"},{Dialect::SQLServer,"VARCHAR(0)"},
      {Dialect::PostgreSQL,"VARCHAR(MAX)"},{Dialect::PostgreSQL,"TEXT(2)"}})
    check(!compile(test.first,"CREATE TABLE t(c "+test.second+");")->ok(),"invalid type accepted");
  check(declared(Dialect::PostgreSQL,"DOUBLE PRECISION").bits==64,"double precision width lost");
  check(declared(Dialect::SQLServer,"FLOAT(24)").bits==32,"FLOAT(24) width lost");
  check(declared(Dialect::SQLServer,"FLOAT(53)").bits==64,"FLOAT(53) width lost");
  check(declared(Dialect::Oracle,"FLOAT(63)").family==TypeFamily::Decimal,"Oracle FLOAT incorrectly IEEE");
  check(declared(Dialect::SQLite,"DECIMAL(4,2)").family==TypeFamily::Unknown,"SQLite affinity treated as exact decimal domain");
  check(declared(Dialect::PostgreSQL,"VARCHAR(30)").lengthUnit==LengthUnit::Characters,"PostgreSQL length not characters");
  check(declared(Dialect::SQLServer,"VARCHAR(30)").lengthUnit==LengthUnit::Bytes,"SQL Server VARCHAR length not bytes");
  check(declared(Dialect::SQLServer,"NVARCHAR(30)").lengthUnit==LengthUnit::Utf16CodeUnits,"SQL Server NVARCHAR length not code units");
  check(declared(Dialect::Oracle,"VARCHAR2(30 CHAR)").lengthUnit==LengthUnit::Characters,"Oracle explicit CHAR length lost");
  check(declared(Dialect::Oracle,"VARCHAR2(30)").lengthUnit==LengthUnit::Unknown,"Oracle unknown NLS length semantics invented");
  check(declared(Dialect::PostgreSQL,"VARCHAR(10485760)").length==10485760,"valid large PostgreSQL type length rejected");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{{Dialect::PostgreSQL,"VARCHAR(10485761)"},{Dialect::SQLServer,"VARCHAR(8001)"},{Dialect::SQLServer,"NVARCHAR(4001)"},{Dialect::MySQL,"CHAR(256)"}})
    check(!compile(test.first,"CREATE TABLE t(c "+test.second+");")->ok(),"known type length limit ignored");
  auto mysqlCast=parse(Dialect::MySQL,"SELECT CAST('a' AS CHAR(1000));");
  check(projected(*mysqlCast).family==TypeFamily::VarCharacter,"MySQL CHAR cast confused with fixed CHAR column");
  auto sqlite=declared(Dialect::SQLite,"DECIMAL(4,2)");check(sqlite.sqliteAffinity && !sqlite.precision,"SQLite declared precision became enforced precision");
}
void damengNumericDomains() {
  const DialectProfile dm{Dialect::Oracle, SqlExtension::Dameng};
  const auto integer = catalogTypeFromText(dm, "INTEGER");
  const auto bigint = catalogTypeFromText(dm, "BIGINT");
  const auto bit = catalogTypeFromText(dm, "BIT");
  const auto decimal = catalogTypeFromText(dm, "DECIMAL");
  check(integer && integer->family == TypeFamily::Integer && integer->bits == 32 &&
        integer->unsignedInteger == false, "DM8 INTEGER is signed 32-bit");
  check(bigint && bigint->bits == 64 && bigint->unsignedInteger == false, "DM8 BIGINT is signed 64-bit");
  check(bit && bit->bits == 1 && bit->unsignedInteger == true, "DM8 BIT stores zero or one");
  check(decimal && decimal->family == TypeFamily::Decimal && decimal->precision == 38 &&
        !decimal->scale, "DM8 unconstrained decimal preserves input scale");
  check(!catalogTypeFromText(dm, "INTEGER(3)"), "DM8 integer does not take precision");
}

void trinoStructuredTypes() {
  const auto text = "ARRAY(ROW(uid BIGINT, attrs MAP(VARCHAR, ARRAY(INTEGER)), \"Detail Name\" VARCHAR))";
  const auto type = catalogTypeFromText(Dialect::Trino, text);
  check(type && type->arrayDimensions == 1 && type->structured, "Trino array of rows lost its shape");
  const auto &row = *type->structured;
  check(row.kind == StructuredTypeKind::Row &&
        row.names == std::vector<std::string>{"uid", "attrs", "Detail Name"},
        "Trino row field names were not preserved");
  check(row.fields.size() == 3 && row.fields[0].bits == 64 && row.fields[1].structured,
        "Trino row field types were not preserved");
  const auto &map = *row.fields[1].structured;
  check(map.kind == StructuredTypeKind::Map && map.fields.size() == 2 &&
        map.fields[0].family == TypeFamily::VarCharacter &&
        map.fields[1].arrayDimensions == 1 && map.fields[1].bits == 32,
        "Trino map key or array-valued map type was lost");
  TypeContext arena;
  const auto first = arena.intern(*type);
  check(first == arena.intern(*catalogTypeFromText(Dialect::Trino, text)), "Trino type interning used object identity");
  const auto source = parse(Dialect::Trino, std::string("SELECT CAST(NULL AS ") + text + ");");
  const auto generated = generateSql(source->model, Dialect::Trino);
  check(generated.ok(), "Trino structured cast did not generate");
  const auto replay = parse(Dialect::Trino, generated.sql);
  check(projected(*replay) == projected(*source), "Trino structured cast changed type on replay");
  check(dumpAST(*source).find("\"kind\":\"map\"") != std::string::npos,
        "Trino AST left structured types untyped");
}

void catalogTypeParsing() {
  auto decimal=catalogTypeFromText(Dialect::SQLServer,"decimal");check(decimal && !decimal->precision && !decimal->scale,"catalog type invented declaration defaults");
  auto varchar=catalogTypeFromText(Dialect::SQLServer,"nvarchar");check(varchar && !varchar->length,"catalog type invented column length");
  auto known=catalogTypeFromText(Dialect::PostgreSQL,"numeric(12,3)");check(known && known->precision==12 && known->scale==3,"catalog decimal lost typmod");
  auto timestamp=catalogTypeFromText(Dialect::PostgreSQL,"timestamp(3) with time zone");check(timestamp && timestamp->timeZone==TimeZoneKind::With,"catalog timestamp timezone lost");
  for(const auto &text:{"integer); SELECT 1; --","integer, extra integer","integer DEFAULT 1","integer NOT NULL","varchar(30) COLLATE c"})
    check(!catalogTypeFromText(Dialect::PostgreSQL,text),"catalog type wrapper accepted a declaration/statement splice");
  check(!catalogTypeFromText(Dialect::PostgreSQL,std::string(4097,'x')),"catalog type budget ignored");
}
void typedCastsAndOwnership() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
      {Dialect::PostgreSQL,"SELECT '13'::NUMERIC(6,-2);"},
      {Dialect::PostgreSQL,"SELECT CAST(NULL AS NUMERIC(6,2)[]);"},
      {Dialect::PostgreSQL,"SELECT CAST(NULL AS TIMESTAMP(3) WITH TIME ZONE);"},
      {Dialect::PostgreSQL,"SELECT CAST(1 AS DOUBLE PRECISION);"},
      {Dialect::MySQL,"SELECT CAST(1 AS SIGNED INTEGER);"},
      {Dialect::MySQL,"SELECT CAST(1 AS UNSIGNED);"},
      {Dialect::SQLServer,"SELECT CAST(1 AS VARCHAR(MAX));"}}) {
    auto parsed=parse(test.first,test.second);const auto &q=parsed->model.front();
    const auto &expression=q.expressions.at(q.projections[0].expression);
    check(bool(expression.castType),"CAST type is still hidden in raw text");
    auto generated=generateSql(parsed->model,test.first);
    check(generated.ok(),generated.diagnostics.empty()?"no generated SQL":generated.diagnostics.front().message.c_str());
    auto again=parse(test.first,generated.sql);check(projected(*again)==projected(*parsed),"CAST facts changed on round trip");
    auto model=parsed->model;auto typeId=expression.sqlType;auto type=model.types.get(typeId);parsed.reset();
    check(model.types.get(typeId)==type && !model.queries[0].expressions.empty(),"type facts reference destroyed AST/source");
    check(dumpModel(*again).find("\"types\"")!=std::string::npos,"type pool absent from IR dump");
    check(dumpAST(*again).find("castType")!=std::string::npos,"structured CAST absent from AST dump");
  }
  auto timestamp=parse(Dialect::PostgreSQL,"SELECT CAST(NULL AS TIMESTAMP(3) WITH TIME ZONE);");
  check(projected(*timestamp).timeZone==TimeZoneKind::With && projected(*timestamp).precision==3 && projected(*timestamp).nullability==Nullability::Nullable,"timestamp type facts lost");
  auto mysqlCharacter=parse(Dialect::MySQL,"SELECT CAST('abcd' AS CHAR);");
  check(!projected(*mysqlCharacter).length && projected(*mysqlCharacter).family==TypeFamily::VarCharacter,"MySQL CHAR cast without N invented a one-character limit");
  auto sqlServerCount=parse(Dialect::SQLServer,"SELECT COUNT(*);");
  check(projected(*sqlServerCount).nullability==Nullability::Unknown,"SQL Server arithmetic session settings ignored for COUNT nullability");
  auto varchar=parse(Dialect::SQLServer,"SELECT CAST(1 AS VARCHAR);");check(projected(*varchar).length==30,"CAST default length confused with column default");
  check(declared(Dialect::SQLServer,"VARCHAR").length==1,"column default length confused with CAST default");
  auto conversion=convertSql(Dialect::PostgreSQL,Dialect::SQLServer,"SELECT CAST(1 AS NUMERIC(10,2));");
  check(!conversion.ok() && conversion.sql.empty(),"unproven decimal cast rounding conversion accepted");
}
void qualifiedNativeTypes() {
  auto c=parse(Dialect::PostgreSQL,"SELECT CAST(1 AS pg_catalog.int4),CAST(1 AS pg_catalog.\"int8\"),CAST(NULL AS pg_catalog.numeric(8,3)),CAST(NULL AS pg_catalog.timestamptz),CAST(NULL AS pg_catalog.bpchar),CAST(1 AS float4),CAST(1 AS float8);");
  check(projected(*c).bits==32 && projected(*c,1).bits==64,"qualified native integer types remained opaque");
  check(projected(*c,2).precision==8 && projected(*c,2).scale==3,"qualified numeric typmod lost");
  check(projected(*c,3).timeZone==TimeZoneKind::With,"qualified native timestamp timezone lost");
  check(projected(*c,4).family==TypeFamily::Character && !projected(*c,4).length,"native bpchar without typmod was confused with SQL CHAR(1)");
  check(projected(*c,5).bits==32 && projected(*c,6).bits==64,"PG float4 / float8 aliases unknown");
  auto generated=generateSql(c->model,Dialect::PostgreSQL);check(generated.ok(),"qualified native type generation failed");
  auto again=parse(Dialect::PostgreSQL,generated.sql);for(std::size_t i=0;i<c->model.front().projections.size();++i)check(projected(*c,i)==projected(*again,i),"native qualified type changed on round trip");
  for(const auto &name:{"app.int4","pg_catalog.integer","pg_catalog.\"INT4\"","\"PG_CATALOG\".int4","\"int4\""})
    check(projected(*parse(Dialect::PostgreSQL,std::string("SELECT CAST(NULL AS ")+name+");")).family==TypeFamily::Unknown,"unproved type namespace or quote folded into native type");
  for(const auto &type:{"pg_catalog.bool(1)","pg_catalog.float4(3)","float4(3)","float8(3)"})
    check(!compile(Dialect::PostgreSQL,std::string("SELECT CAST(NULL AS ")+type+");")->ok(),"native catalog type accepted unsupported typmod");
  auto upper=parse(Dialect::PostgreSQL,"SELECT CAST(1 AS PG_CATALOG.INT4);");auto upperSql=generateSql(upper->model,Dialect::PostgreSQL);check(upperSql.ok() && projected(*parse(Dialect::PostgreSQL,upperSql.sql)).bits==32,"unquoted qualified native name acquired case-sensitive quotes");
  auto names=parse(Dialect::PostgreSQL,"SELECT CAST(NULL AS app.MyType),CAST(NULL AS \"app\".\"mytype\"),CAST(NULL AS app.\"MyType\");");
  check(projected(*names,0)==projected(*names,1) && projected(*names,0)!=projected(*names,2),"opaque type identity lost quote / folding semantics");
  auto namesSql=generateSql(names->model,Dialect::PostgreSQL);check(namesSql.ok(),"opaque type generation failed");auto namesAgain=parse(Dialect::PostgreSQL,namesSql.sql);
  for(std::size_t i=0;i<3;++i)check(projected(*names,i)==projected(*namesAgain,i),"opaque type identity changed after generation");
  auto aggregate=parse(Dialect::PostgreSQL,"SELECT SUM(CAST(1 AS pg_catalog.int4));");check(projected(*aggregate).bits==64,"qualified native type not used by aggregate inference");
}
void db2AggregateDomains() {
  constexpr auto dialect = Dialect::Db2;
  constexpr auto query =
      "SELECT COUNT(*), SYSIBM.COUNT_BIG(*), SUM(CAST(n AS SMALLINT)), SUM(CAST(n AS BIGINT)), "
      "AVG(CAST(n AS BIGINT)), SUM(CAST(n AS DECIMAL(8,3))), AVG(CAST(n AS DECIMAL(8,3))), "
      "AVG(CAST(n AS DECIMAL(31,0))), SUM(CAST(n AS REAL)), MIN(CAST(n AS DECIMAL(8,3))), "
      "SUM(CAST(n AS DECFLOAT(16))) FROM (VALUES 1, 2) AS source(n);";
  const auto run = [&](std::optional<bool> large, std::optional<Db2DecimalMode> mode) {
    LanguageOptions language;
    language.db2Aggregates = {large, mode};
    auto compiled = compile(dialect, query, language);
    if (!compiled->ok())
      throw std::runtime_error(compiled->diagnostics.empty() ? "Db2 aggregate compilation failed"
                                                            : compiled->diagnostics.front().message);
    return compiled;
  };
  const auto precisionScale = [&](const Compilation &c, std::size_t i, int precision, int scale) {
    const auto &type = projected(c, i);
    return type.family == TypeFamily::Decimal && type.precision == precision && type.scale == scale;
  };
  const auto defaultMode = run(false, Db2DecimalMode::Default);
  check(projected(*defaultMode).bits == 32 && projected(*defaultMode).nullability == Nullability::NotNull,
        "Db2 default COUNT width or nullability lost");
  check(precisionScale(*defaultMode, 1, 31, 0), "Db2 COUNT_BIG must return DECIMAL(31,0)");
  check(projected(*defaultMode, 2).bits == 32 && projected(*defaultMode, 3).bits == 64 &&
        projected(*defaultMode, 4).bits == 64, "Db2 normal integer aggregation domains lost");
  check(precisionScale(*defaultMode, 5, 31, 3) && precisionScale(*defaultMode, 6, 31, 26) &&
        precisionScale(*defaultMode, 7, 31, 0), "Db2 default decimal aggregation precision or scale");
  check(projected(*defaultMode, 8).family == TypeFamily::Floating && projected(*defaultMode, 8).bits == 64 &&
        precisionScale(*defaultMode, 9, 8, 3), "Db2 REAL SUM and decimal MIN should preserve native domains");
  check(projected(*defaultMode, 10).opaqueName == std::vector<std::string>{"DECFLOAT"} &&
        projected(*defaultMode, 10).opaqueArguments ==
          std::vector<std::string>{std::to_string(int(TokenKind::Number)) + ":34"},
        "Db2 DECFLOAT aggregate changed numeric representation");
  const auto large = run(true, Db2DecimalMode::Dec15);
  check(precisionScale(*large, 0, 31, 0) && projected(*large, 2).bits == 64 &&
        precisionScale(*large, 4, 31, 6) && precisionScale(*large, 5, 15, 3) &&
        precisionScale(*large, 6, 15, 10) && precisionScale(*large, 7, 31, 0),
        "Db2 large aggregation or DEC15 result domain");
  const auto decimal31 = run(false, Db2DecimalMode::Dec31);
  check(precisionScale(*decimal31, 5, 18, 3) && precisionScale(*decimal31, 6, 31, 23),
        "Db2 DEC31 aggregate result domain");
  const auto unknown = run({}, {});
  check(projected(*unknown).family == TypeFamily::Numeric && !projected(*unknown).precision &&
        !projected(*unknown, 2).bits && projected(*unknown, 3).bits == 64 &&
        projected(*unknown, 5).scale == 3 && !projected(*unknown, 5).precision &&
        !projected(*unknown, 6).scale, "Db2 unknown settings manufactured an aggregate result type");
  const auto rank = parse(dialect, "SELECT ROW_NUMBER() OVER(ORDER BY n) FROM (VALUES 1) AS src(n);");
  check(projected(*rank).bits == 64, "Db2 ROW_NUMBER does not return bigint");
  const auto declaration = declared(dialect, "DECIMAL");
  check(declaration.precision == 5 && declaration.scale == 0, "Db2 DECIMAL declaration defaults");
  for (const auto *sql : {"CREATE TABLE t(n DECIMAL(32,2));", "CREATE TABLE t(n DECFLOAT(15));",
       "SELECT SUM(*) FROM t;", "SELECT COUNT(DISTINCT *) FROM t;", "SELECT COUNT_BIG() FROM t;",
       "SELECT AVG(CAST('x' AS VARCHAR(4))) FROM t;", "SELECT id, COUNT(*) FROM t;",
       "SELECT ROW_NUMBER() FROM t;", "SELECT id FROM t WHERE MAX(n) > 1;"})
    check(!compile(dialect, sql)->ok(), "Db2 ignored invalid aggregate or data type");
  check(!convertSql(dialect, Dialect::PostgreSQL, "SELECT COUNT(*) FROM t;").ok(),
        "Db2 count conversion lost result-domain and overflow constraints");
  check(!convertSql(Dialect::PostgreSQL, dialect, "SELECT AVG(n) FROM t;").ok(),
        "Db2 conversion guessed a configuration-dependent aggregate result");
  const auto emitted = generateSql(defaultMode->model, dialect);
  check(emitted.ok() && compile(dialect, emitted.sql, defaultMode->options)->ok(),
        "Db2 aggregate native regeneration lost syntax");
}
void aggregateResultDomains() {
  auto pg=parse(Dialect::PostgreSQL,"SELECT SUM(CAST(1 AS SMALLINT)),SUM(CAST(1 AS INTEGER)),SUM(CAST(1 AS BIGINT)),AVG(CAST(1 AS INTEGER)),AVG(CAST(1 AS REAL)),SUM(CAST(1 AS REAL)),SUM(CAST(1 AS NUMERIC(8,3))),COUNT(*);");
  check(projected(*pg).bits==64 && projected(*pg,1).bits==64,"PG small / integer SUM did not widen to bigint");
  check(projected(*pg,2).family==TypeFamily::Decimal && !projected(*pg,2).precision,"PG bigint SUM is not unconstrained numeric");
  check(projected(*pg,3).family==TypeFamily::Decimal && !projected(*pg,3).scale,"PG integer AVG is not unconstrained numeric");
  check(projected(*pg,4).family==TypeFamily::Floating && projected(*pg,4).bits==64 && projected(*pg,5).bits==32,"PG real SUM / AVG domains collapsed");
  check(projected(*pg,6).family==TypeFamily::Decimal && !projected(*pg,6).precision && !projected(*pg,6).scale,"PG numeric SUM inherited a column typmod");
  check(projected(*pg,7).bits==64 && projected(*pg,7).nullability==Nullability::NotNull,"PG COUNT result lost bigint / non-null fact");
  auto ms=parse(Dialect::SQLServer,"SELECT SUM(CAST(1 AS TINYINT)),SUM(CAST(1 AS BIGINT)),SUM(CAST(1 AS DECIMAL(8,3))),AVG(CAST(1 AS DECIMAL(8,3))),AVG(CAST(1 AS SMALLINT)),SUM(CAST(1 AS REAL)),COUNT(*),COUNT_BIG(*);");
  check(projected(*ms).bits==32 && projected(*ms).unsignedInteger==false && projected(*ms,1).bits==64,"SQL Server integer SUM promotion failed");
  check(projected(*ms,2).precision==38 && projected(*ms,2).scale==3 && projected(*ms,3).precision==38 && projected(*ms,3).scale==6,"SQL Server decimal aggregate result precision / scale wrong");
  check(projected(*ms,4).bits==32 && projected(*ms,5).bits==64,"SQL Server AVG integer / SUM real promotion failed");
  check(projected(*ms,6).bits==32 && projected(*ms,7).bits==64 && projected(*ms,6).nullability==Nullability::Unknown,"SQL Server COUNT session-sensitive nullability or width lost");
  auto my=parse(Dialect::MySQL,"SELECT SUM(CAST(1 AS SIGNED)),AVG(CAST(1 AS DECIMAL(8,3))),SUM(CAST(1 AS DOUBLE));");
  check(projected(*my).family==TypeFamily::Decimal && projected(*my,1).family==TypeFamily::Decimal && !projected(*my,1).scale,"MySQL aggregate guessed session precision / scale");
  check(projected(*my,2).family==TypeFamily::Floating && projected(*my,2).bits==64,"MySQL approximate SUM is not double");
  auto sq=parse(Dialect::SQLite,"SELECT AVG(1),SUM(1),TOTAL(NULL),COUNT(*);");
  check(projected(*sq).family==TypeFamily::Floating && projected(*sq).bits==64 && projected(*sq,1).family==TypeFamily::Numeric,"SQLite SUM runtime result claimed a fixed domain");
  check(projected(*sq,2).bits==64 && projected(*sq,2).nullability==Nullability::NotNull && projected(*sq,3).bits==64,"SQLite TOTAL / COUNT result facts wrong");
  auto interval=parse(Dialect::PostgreSQL,"SELECT SUM(INTERVAL '1' DAY),AVG(INTERVAL '1' DAY);");
  check(projected(*interval).family==TypeFamily::Interval && projected(*interval).intervalLeading==IntervalField::None && !projected(*interval).precision,"PG aggregate retained an interval input typmod");
  auto nested=parse(Dialect::PostgreSQL,"WITH q AS(SELECT SUM(CAST(1 AS INTEGER)) AS n) SELECT n FROM q;");
  check(projected(*nested).bits==64,"aggregate result type lost through CTE");
  auto window=parse(Dialect::PostgreSQL,"SELECT SUM(CAST(1 AS INTEGER)) OVER();");check(projected(*window).bits==64,"aggregate type lost through OVER");
  const auto frameValue=parse(Dialect::PostgreSQL,
      "SELECT NTH_VALUE(CAST(1 AS INT),2) OVER(ORDER BY 1 ROWS CURRENT ROW);");
  check(projected(*frameValue).bits==32 && projected(*frameValue).nullability==Nullability::Nullable,
        "the typed frame position can be missing even for a non-null value input");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT SUM(CAST('x' AS TEXT));"},{Dialect::PostgreSQL,"SELECT AVG(DATE '2024-01-01');"},
    {Dialect::PostgreSQL,"SELECT SUM(TRUE);"},{Dialect::PostgreSQL,"SELECT SUM(CAST(NULL AS INTEGER[]));"},
    {Dialect::SQLServer,"SELECT SUM(CAST(1 AS BIT));"},{Dialect::SQLServer,"SELECT AVG(CAST('1' AS VARCHAR(3)));"}})
    check(!compile(test.first,test.second)->ok(),"known unsupported numeric aggregate input accepted");
  auto unknown=parse(Dialect::PostgreSQL,"SELECT SUM(n) FROM future_table;");check(!projected(*unknown).bits,"unknown aggregate input invented a result width");
  MemoryCatalog own;RoutineDefinition f;f.name="sum";f.minArguments=f.maxArguments=1;f.kind=RoutineKind::Scalar;f.resultType=ValueType::String;
  auto text=declared(Dialect::PostgreSQL,"TEXT");f.sqlType=std::make_shared<const SqlType>(text);own.routines.push_back(f);
  auto overload=parse(Dialect::PostgreSQL,"SELECT sum(CAST('x' AS TEXT));",&own);
  check(projected(*overload).family==TypeFamily::VarCharacter,"resolved user overload was treated as native SUM");
}
void postgresNumericResolution() {
  constexpr auto pg=Dialect::PostgreSQL;
  const auto literals=parse(pg,"SELECT 2147483647,2147483648,-2147483648,-(-2147483648),"
      "9223372036854775807,9223372036854775808,-9223372036854775808,1e2,1.25;");
  for (const std::size_t index : {0u,2u})
    check(projected(*literals,index).bits==32, "PostgreSQL int4 literal boundary was lost");
  for (const std::size_t index : {1u,3u,4u,6u})
    check(projected(*literals,index).bits==64, "PostgreSQL int8 literal boundary was lost");
  for (const std::size_t index : {5u,7u,8u})
    check(projected(*literals,index).family==TypeFamily::Decimal &&
          !projected(*literals,index).precision, "PostgreSQL numeric literal received a guessed typmod");
  const auto arithmetic=parse(pg,"SELECT 1+2,CAST(1 AS SMALLINT)/CAST(2 AS SMALLINT),"
      "CAST(1 AS SMALLINT)*CAST(2 AS BIGINT),CAST(3 AS BIGINT)%1;");
  check(projected(*arithmetic).bits==32 && projected(*arithmetic,1).bits==16 &&
        projected(*arithmetic,2).bits==64 && projected(*arithmetic,3).bits==64,
        "PostgreSQL integral arithmetic result widths were not resolved");
  const auto choice=parse(pg,"SELECT CASE WHEN TRUE THEN 1 ELSE 2147483648 END,"
      "COALESCE(NULL,1,2147483648),GREATEST(1,1.25),LEAST(1,CAST(2 AS REAL));");
  check(projected(*choice).bits==64 && projected(*choice,1).bits==64 &&
        projected(*choice,2).family==TypeFamily::Decimal && projected(*choice,3).bits==32 &&
        projected(*choice,3).family==TypeFamily::Floating, "PostgreSQL scalar type selection lost promotion");
  check(projected(*parse(pg,"VALUES (1),(2147483648),(NULL);")).bits==64,
        "PostgreSQL VALUES dropped its wider numeric type");
  check(projected(*parse(pg,"SELECT 1 UNION ALL SELECT 2.5;")).family==TypeFamily::Decimal,
        "PostgreSQL UNION lost its numeric common type");
  const auto equality = parse(pg, "SELECT NULLIF(1, 2.5), NULLIF(NULL, 1), NULLIF(7, NULL), "
      "NULLIF('a'::varchar(4), 'b'::varchar), NULLIF(1::smallint, 2::bigint), NULLIF(NULL, NULL)");
  const auto &eq = equality->model.front();
  check(eq.expressions.at(eq.projections[0].expression).type == ValueType::Decimal &&
        eq.expressions.at(eq.projections[1].expression).type == ValueType::Integer &&
        projected(*equality, 1).nullability == Nullability::Nullable &&
        projected(*equality, 2).nullability == Nullability::NotNull && projected(*equality, 3).flavor == "TEXT" &&
        !projected(*equality, 3).length && projected(*equality, 4).bits == 16 &&
        projected(*equality, 5).flavor == "TEXT", "NULLIF value category or equality domain mismatch");
  const std::string routineSql = R"(SELECT NULLIF(1, 2), "nullif"(1), COALESCE(NULL, 2), "coalesce"(2), GREATEST(1,2), "greatest"(1), LEAST(3,4), "least"(2))";
  MemoryCatalog named;
  for (const auto *name : {"nullif", "coalesce", "greatest", "least"}) {
    RoutineDefinition f;
    f.name = name;
    f.kind = RoutineKind::Scalar;
    f.minArguments = f.maxArguments = 1;
    f.resultType = ValueType::String;
    f.sqlType = std::make_shared<const SqlType>(declared(pg, "TEXT"));
    named.routines.push_back(f);
  }
  const auto routines = parse(pg, routineSql, &named);
  check(projected(*routines).bits == 32 && projected(*routines, 1).flavor == "TEXT" &&
        projected(*routines, 2).bits == 32 && projected(*routines, 3).flavor == "TEXT" &&
        projected(*routines, 4).bits == 32 && projected(*routines, 5).flavor == "TEXT" &&
        projected(*routines, 6).bits == 32 && projected(*routines, 7).flavor == "TEXT",
        "quoted routine shadowed a PostgreSQL conditional expression");
  const auto roundtrip = generateSql(routines->model, pg);
  check(roundtrip.ok() && parse(pg, roundtrip.sql, &named)->ok(), "NULLIF round trip lost routine quoting");
  const auto rows = parse(pg, "SELECT NULLIF(a.*, b.*), COALESCE(b.*, a.*) FROM sales a, sales b");
  const auto &query = rows->model.front();
  for (std::size_t i = 0; i < 2; ++i) {
    const auto &call = query.expressions.at(query.projections.at(i).expression);
    for (std::size_t j = 0; j < 2; ++j) {
      const auto &arg = query.expressions.at(call.operands.at(j));
      check(arg.extraOrEmpty().rowBinding && arg.extraOrEmpty().rowBinding->scope == query.id && arg.extraOrEmpty().rowBinding->table == (i ^ j),
            "conditional whole-row argument lost its alias binding");
    }
  }
  const auto rowSql = generateSql(rows->model, pg);
  check(rowSql.ok() && compile(pg, rowSql.sql)->ok(), "whole-row conditional expression did not round trip");
  check(!convertSql(pg, Dialect::MySQL, "SELECT COALESCE(t.*, t.*) FROM sales t").ok(),
        "whole-row conditional expression crossed a dialect boundary");
  const auto mismatch = compile(pg, "SELECT NULLIF(1, TRUE)");
  check(mismatch->diagnostics.size() == 1 && mismatch->source.slice(mismatch->diagnostics.front().range) == "TRUE",
        "NULLIF equality error did not identify the conflicting operand");
  const auto contextual=parse(pg,
      "SELECT CASE WHEN TRUE THEN '2' ELSE 1 END,COALESCE(NULL,'value'),"
      "GREATEST('2',1),NULLIF(NULL,1),NULLIF(1,2.2),NULLIF(1,2147483648),"
      "NULLIF(1::REAL,2::DOUBLE PRECISION);");
  check(projected(*contextual,0).bits==32 && projected(*contextual,1).flavor=="TEXT" &&
        projected(*contextual,2).bits==32 && projected(*contextual,3).bits==32 &&
        projected(*contextual,4).family==TypeFamily::Decimal && projected(*contextual,5).bits==32 &&
        projected(*contextual,6).bits==32 && projected(*contextual,6).family==TypeFamily::Floating,
        "PostgreSQL contextual unknown and NULLIF types diverged");
  check(projected(*parse(pg,"VALUES (1),('2'),(NULL);")).bits==32 &&
        projected(*parse(pg,"SELECT NULL UNION ALL SELECT 'value';")).flavor=="TEXT",
        "untyped VALUES or UNION inputs changed the selected PostgreSQL type");
  for (const auto *sql : {
      "SELECT NULL UNION SELECT NULL UNION SELECT 1;",
      "SELECT CASE WHEN TRUE THEN 1 ELSE 'x'::TEXT END;",
      "SELECT COALESCE(1,'x'::TEXT);",
      "SELECT GREATEST(TRUE,1);"}) {
    const auto rejected=compile(pg,sql);
    check(rejected->syntaxValid && !rejected->ok(),
          ("PostgreSQL incompatible result categories accepted: "+std::string(sql)).c_str());
  }
  for (const auto *sql : {
      "WITH RECURSIVE r(n) AS (SELECT 1 UNION ALL SELECT n+2147483648 FROM r WHERE n<2) SELECT n FROM r;",
      "WITH RECURSIVE r(n) AS (VALUES (1) UNION ALL SELECT n+1.5 FROM r WHERE n<2) SELECT n FROM r;",
      "WITH RECURSIVE r(n) AS (SELECT CAST(1 AS NUMERIC(4,1)) UNION ALL SELECT n+1.0 FROM r WHERE n<2) SELECT n FROM r;"}) {
    const auto rejected=compile(pg,sql);
    check(rejected->syntaxValid && !rejected->ok() &&
          rejected->diagnostics.front().message.find("recursive CTE column 1")!=std::string::npos,
          ("recursive common-type mismatch missed for "+std::string(sql)).c_str());
  }
  check(projected(*parse(pg,
      "WITH RECURSIVE r(n) AS (SELECT 2147483648 UNION ALL SELECT 1 FROM r WHERE n>1) SELECT n FROM r;")).bits==64,
      "recursive working-table type did not match a wider seed");
  check(projected(*parse(pg,
      "WITH RECURSIVE r(n) AS (SELECT 9223372036854775808 UNION ALL SELECT 1.5 FROM r WHERE n>2) SELECT n FROM r;")).family==TypeFamily::Decimal,
      "a recursive numeric seed was classified from syntax rather than its type");
  check(projected(*parse(pg,
      "WITH RECURSIVE r(n) AS (SELECT CAST(1 AS NUMERIC(4,1)) UNION ALL SELECT CAST(n+1.0 AS NUMERIC(4,1)) FROM r WHERE n<2) SELECT n FROM r;")).scale==1,
      "recursive CTE lost its agreed numeric typmod");
}
void postgresParameterTypes() {
  constexpr auto pg=Dialect::PostgreSQL;
  const auto source=parse(pg,
      "SELECT $1::BIGINT,COALESCE($2,1),CASE WHEN $3 THEN $2 ELSE 0 END,"
      "(SELECT $1 WHERE $4=2) LIMIT $5;");
  const auto checkParameter=[&](const Compilation &program, std::string_view name,
                                TypeFamily family, std::optional<int> bits, std::size_t expectedUses) {
    std::size_t uses=0;
    for (const auto &query : program.model.queries)
      for (const auto &expression : query.expressions) {
        if (expression.kind!=ExprKind::Parameter || expression.value!=name) continue;
        ++uses;
        const auto &type=program.model.types.get(expression.sqlType);
        check(type.family==family && type.bits==bits && type.nullability==Nullability::Unknown,
              "incorrect prepared-parameter type or nullability");
      }
    check(uses==expectedUses, "prepared-parameter scope lost a reference");
  };
  const auto equality = parse(pg, "SELECT NULLIF($1, 12::bigint), NULLIF(TRUE, $2), NULLIF($3, $4), "
      "NULLIF($5, 1.50), (SELECT NULLIF(1::bigint, $1))");
  checkParameter(*equality, "$1", TypeFamily::Integer, 64, 2);
  checkParameter(*equality, "$2", TypeFamily::Boolean, {}, 1);
  checkParameter(*equality, "$3", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*equality, "$4", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*equality, "$5", TypeFamily::Decimal, {}, 1);
  NameResolutionContext shadowed{"", "public", pg};
  shadowed.postgresSearchPathUnknown = true;
  const auto unresolved = parse(pg, "SELECT NULLIF($1, 1), NULLIF(1, TRUE)", nullptr, shadowed);
  check(projected(*unresolved).family == TypeFamily::Unknown &&
        projected(*unresolved, 1).family == TypeFamily::Unknown, "assumed equality under unknown search_path");
  checkParameter(*source,"$1",TypeFamily::Integer,64,2);
  checkParameter(*source,"$2",TypeFamily::Integer,32,2);
  checkParameter(*source,"$3",TypeFamily::Boolean,{},1);
  checkParameter(*source,"$4",TypeFamily::Integer,32,1);
  checkParameter(*source,"$5",TypeFamily::Integer,64,1);

  LanguageOptions cockroach;
  cockroach.extension = SqlExtension::CockroachDb;
  const auto native = compile(pg, "SELECT with_max_staleness($1, $2), with_min_timestamp($3), hlc_to_timestamp($4);",
                              cockroach);
  check(native->ok(), "CockroachDB native function call did not bind");
  checkParameter(*native, "$1", TypeFamily::Interval, {}, 1);
  checkParameter(*native, "$2", TypeFamily::Boolean, {}, 1);
  checkParameter(*native, "$3", TypeFamily::Timestamp, {}, 1);
  checkParameter(*native, "$4", TypeFamily::Decimal, {}, 1);

  const auto set=parse(pg,"VALUES ($1),(2) UNION ALL SELECT $2;");
  checkParameter(*set,"$1",TypeFamily::Integer,32,1);
  checkParameter(*set,"$2",TypeFamily::Integer,32,1);
  const auto conflicting=parse(pg,"SELECT $1::INTEGER,$1::TEXT;");
  checkParameter(*conflicting,"$1",TypeFamily::Unknown,{},2);
  const auto batch=parse(pg,"SELECT $1::INTEGER; SELECT $1::TEXT;");
  const auto first=batch->model.queries.at(batch->model.roots.at(0)-1);
  const auto second=batch->model.queries.at(batch->model.roots.at(1)-1);
  const auto facts=[&](const ModelStatement &q) {
    const auto &cast=q.expressions.at(q.projections.front().expression);
    return batch->model.types.get(q.expressions.at(cast.operands.front()).sqlType);
  };
  check(facts(first).bits==32 && facts(second).flavor=="TEXT","parameter numbers leaked across statements");

  const auto patterns = parse(pg, "SELECT $1 ~* ANY ($2), 'a_b' SIMILAR TO $3 ESCAPE $4");
  checkParameter(*patterns, "$1", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*patterns, "$2", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*patterns, "$3", TypeFamily::VarCharacter, {}, 1);
  checkParameter(*patterns, "$4", TypeFamily::VarCharacter, {}, 1);
  const auto &patternQuery = patterns->model.at(patterns->model.roots.front() - 1);
  const auto &match = patternQuery.expressions.at(patternQuery.projections.front().expression);
  check(patterns->model.types.get(patternQuery.expressions.at(match.operands.back()).sqlType).arrayDimensions == 1,
        "quantified PostgreSQL regex lost its text array parameter");
  const auto zipped = parse(pg, "SELECT u.item_id, u.code, u.position FROM "
      "UNNEST(ARRAY[1, 2], ARRAY['x']) WITH ORDINALITY AS u(item_id, code, position)");
  check(projected(*zipped, 0).family == TypeFamily::Integer && projected(*zipped, 0).bits == 32 &&
        projected(*zipped, 0).nullability == Nullability::Nullable,
        "multi-array UNNEST must preserve the integer element type and pad NULLs");
  check(valueCategory(projected(*zipped, 1)) == ValueType::String && projected(*zipped, 1).nullability == Nullability::Nullable,
        "multi-array UNNEST must preserve the string element type and pad NULLs");
  check(projected(*zipped, 2).bits == 64 && projected(*zipped, 2).nullability == Nullability::NotNull,
        "multi-array UNNEST must expose non-null bigint ordinality");

  const auto random = parse(pg, "SELECT RANDOM(), RANDOM(1, 2::bigint), RANDOM(1, 2.5), "
      "RANDOM(DATE '2024-01-01', DATE '2024-02-01'), "
      "RANDOM(TIMESTAMP '2024-01-01', TIMESTAMPTZ '2024-02-01 00:00:00+00'), "
      "RANDOM_NORMAL(stddev => 2)");
  check(projected(*random, 0).family == TypeFamily::Floating && projected(*random, 0).bits == 64 &&
        projected(*random, 1).bits == 64 && projected(*random, 2).family == TypeFamily::Decimal,
        "PostgreSQL RANDOM resolves numeric overloads using implicit widening");
  check(projected(*random, 3).family == TypeFamily::Date &&
        projected(*random, 4).family == TypeFamily::Timestamp &&
        projected(*random, 4).timeZone == TimeZoneKind::With && projected(*random, 5).bits == 64,
        "PostgreSQL RANDOM preserves date, timestamp and normal-distribution result types");
  const auto randomParameters = parse(pg, "SELECT RANDOM(1::bigint, max => $1), RANDOM_NORMAL($2)");
  checkParameter(*randomParameters, "$1", TypeFamily::Integer, 64, 1);
  checkParameter(*randomParameters, "$2", TypeFamily::Floating, 64, 1);
  const auto overlap = parse(pg, "SELECT ARRAY[1] && $1, $2 <@ ARRAY['a'], "
      "'cat'::tsquery && 'dog'::tsquery, '[1,4)'::int4range -|- '[4,5)'::int4range");
  checkParameter(*overlap, "$1", TypeFamily::Integer, 32, 1);
  checkParameter(*overlap, "$2", TypeFamily::VarCharacter, {}, 1);
  check(projected(*overlap, 0).family == TypeFamily::Boolean &&
        projected(*overlap, 2).opaqueName == std::vector<std::string>{"tsquery"} &&
        projected(*overlap, 3).family == TypeFamily::Boolean,
        "PostgreSQL overlap must distinguish array, full-text and range result types");
  LanguageOptions noMultiranges;
  noMultiranges.postgresMajor = 13;
  const auto olderRange = compile(pg, "SELECT '[1,4)'::int4range && '{[2,3)}'::int4multirange", noMultiranges);
  check(!olderRange->ok() && olderRange->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
        "PostgreSQL 13 must report the multirange version boundary");
  for (const auto &[version, sql] : std::vector<std::pair<int, const char *>>{
      {15, "SELECT RANDOM_NORMAL()"}, {16, "SELECT RANDOM(1, 2)"},
      {18, "SELECT RANDOM(DATE '2024-01-01', DATE '2024-02-01')"}}) {
    LanguageOptions old;
    old.postgresMajor = version;
    const auto result = compile(pg, sql, old);
    check(!result->ok() && result->diagnostics.front().code == DiagnosticCode::UnsupportedVersion,
          "PostgreSQL random overload was exposed on an older server version");
  }
}
void castDialectContracts() {
  for(const auto &target:{"INTEGER","INT","BIGINT","SMALLINT","VARCHAR(30)","BOOLEAN","TIMESTAMP","SIGNED(3)","DATE(3)","DOUBLE(3)","CHAR VARYING(20)"})
    check(!compile(Dialect::MySQL,std::string("SELECT CAST(1 AS ")+target+");")->ok(),"MySQL CAST accepted a declaration-only / invalid target");
  for(const auto &target:{"SIGNED","SIGNED INTEGER","UNSIGNED","CHAR(30)","DECIMAL(8,3)","DATETIME(3)","TIME(3)","YEAR","JSON","DOUBLE","FLOAT(24)"}) {
    auto c=parse(Dialect::MySQL,std::string("SELECT CAST(NULL AS ")+target+");");
    auto sql=generateSql(c->model,Dialect::MySQL);check(sql.ok(),"native CAST target cannot be generated");
    check(compile(Dialect::MySQL,sql.sql)->ok(),"native CAST target cannot round trip");
  }
  auto signedCast=parse(Dialect::MySQL,"SELECT CAST(1 AS SIGNED),CAST(1 AS UNSIGNED);");
  check(projected(*signedCast).bits==64 && projected(*signedCast).unsignedInteger==false,"MySQL SIGNED CAST is not a signed 64-bit result");
  check(projected(*signedCast,1).bits==64 && projected(*signedCast,1).unsignedInteger==true,"MySQL UNSIGNED CAST is not a 64-bit result");
  auto forged=signedCast->model;auto &expression=forged.queries.front().expressions.at(forged.front().projections[0].expression);
  auto invalid=*expression.castType;invalid.name={"INTEGER"};expression.castType=std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(invalid);
  check(!generateSql(forged,Dialect::MySQL).ok(),"backend emitted an invalid MySQL CAST from hand-built IR");
}
void typedLiterals() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT DATE '2024-02-29', TIMESTAMP(3) WITH TIME ZONE '2024-02-29 12:34:56.123+08', TIME '12:34:56';"},
    {Dialect::PostgreSQL,"SELECT NUMERIC(6,-2) '12345', DOUBLE PRECISION '1.25', app.opaque_type 'payload', \"Date\" 'text';"},
    {Dialect::PostgreSQL,"SELECT VARCHAR(3) $$abcdef$$, INTERVAL '1 day';"},
    {Dialect::MySQL,"SELECT DATE '2024-02-29', TIME '12:34:56', TIMESTAMP '2024-02-29 12:34:56.123456';"},
    {Dialect::Oracle,"SELECT DATE '2024-02-29',TIMESTAMP '2024-02-29 12:34:56.123456' FROM dual;"}}) {
    auto c=parse(test.first,test.second);auto generated=generateSql(c->model,test.first);
    check(generated.ok(),generated.diagnostics.empty()?"no generated typed literal":generated.diagnostics.front().message.c_str());
    auto again=parse(test.first,generated.sql);
    for(std::size_t i=0;i<c->model.front().projections.size();++i)check(projected(*c,i)==projected(*again,i),"typed literal type changed after canonical generation");
    check(dumpAST(*c).find("literalType")!=std::string::npos && dumpModel(*c).find("typedLiteral")!=std::string::npos,"typed literal missing from AST/IR");
    auto model=c->model;c.reset();check(generateSql(model,test.first).ok(),"typed literal references destroyed source");
  }
  auto my=parse(Dialect::MySQL,"SELECT TIMESTAMP '2024-01-01 12:00:00';");
  check(projected(*my).family==TypeFamily::Timestamp && projected(*my).flavor=="datetime","MySQL timestamp literal confused with TIMESTAMP storage type");
  auto pg=parse(Dialect::PostgreSQL,"SELECT TIMESTAMP WITH TIME ZONE '2024-01-01 12:00:00+08';");
  check(projected(*pg).timeZone==TimeZoneKind::With,"literal timezone lost");
  check(projected(*parse(Dialect::PostgreSQL,"SELECT app.custom 'x';")).family==TypeFamily::Unknown,"custom literal type guessed as builtin");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT INTEGER[] '{1,2}';"},
    {Dialect::PostgreSQL,"SELECT DATE(3) '2024-01-01';"},
    {Dialect::PostgreSQL,"SELECT TIMESTAMP WITH LOCAL TIME ZONE '2024-01-01 12:00:00';"},
    {Dialect::Oracle,"CREATE TABLE t(c TIMESTAMP WITHOUT TIME ZONE);"},
    {Dialect::SQLServer,"SELECT DATE '2024-01-01';"},
    {Dialect::SQLite,"SELECT DATE '2024-01-01';"},
    {Dialect::Oracle,"SELECT TIME '12:00:00' FROM dual;"}})
    check(!compile(test.first,test.second)->ok(),"invalid typed literal accepted");
  // A MySQL function call with a string alias must keep its existing meaning.
  auto alias=parse(Dialect::MySQL,"SELECT DATE('2024-01-01') 'label';");
  const auto &q=alias->model.front();check(q.expressions[q.projections[0].expression].kind==ExprKind::Call,"function/string alias reinterpreted as typed literal");
}
void intervalAndExtractContexts() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT INTERVAL '1 day', INTERVAL(3) '1.234567 second', INTERVAL '1-2' YEAR TO MONTH, INTERVAL '2 03:04:05.6789' DAY TO SECOND(3), EXTRACT(YEAR FROM DATE '2024-02-29'), EXTRACT('epoch' FROM TIMESTAMP '2024-02-29 12:00:00');"},
    {Dialect::MySQL,"SELECT DATE '2024-02-29'+INTERVAL 1 DAY, DATE_ADD(DATE '2024-02-29',INTERVAL (1+2) MONTH), EXTRACT(DAY_HOUR FROM TIMESTAMP '2024-02-29 12:00:00'), INTERVAL(23,1,15,17,30);"},
    {Dialect::Oracle,"SELECT INTERVAL '123-2' YEAR(3) TO MONTH,INTERVAL '400 5:12:10.222' DAY(3) TO SECOND(3), INTERVAL '30.12345' SECOND(2,4), EXTRACT(YEAR FROM DATE '2024-02-29') FROM SYS.DUAL;"}}) {
    auto c=parse(test.first,test.second);auto emitted=generateSql(c->model,test.first);
    check(emitted.ok(),emitted.diagnostics.empty()?"no generated temporal SQL":emitted.diagnostics.front().message.c_str());
    auto again=parse(test.first,emitted.sql);
    for(std::size_t i=0;i<c->model.front().projections.size();++i)
      check(projected(*c,i)==projected(*again,i),"interval / EXTRACT type facts changed on round trip");
    check(dumpAST(*c).find("interval")!=std::string::npos && dumpModel(*c).find("extract")!=std::string::npos,"temporal syntax absent from AST/IR");
  }
  auto dateTime=parse(Dialect::PostgreSQL,"SELECT DATE '2024-01-01'+INTERVAL '1 day', NOW(), CURRENT_TIME, DATE '2024-01-02'-DATE '2024-01-01';");
  check(projected(*dateTime).family==TypeFamily::Timestamp && projected(*dateTime).timeZone==TimeZoneKind::Without,"PG date + interval domain lost");
  check(projected(*dateTime,1).family==TypeFamily::Timestamp && projected(*dateTime,1).timeZone==TimeZoneKind::With,"PG NOW timezone lost");
  check(projected(*dateTime,2).family==TypeFamily::Time && projected(*dateTime,2).timeZone==TimeZoneKind::With,"PG CURRENT_TIME timezone lost");
  check(projected(*dateTime,3).family==TypeFamily::Integer,"PG date difference domain lost");
  const auto precise = parse(Dialect::Oracle, "SELECT INTERVAL '-0.000000001' SECOND(1,9), "
      "INTERVAL '1' MONTH, INTERVAL '0.99999995' SECOND(2,6), "
      "CAST(NULL AS INTERVAL DAY(4) TO SECOND(0)) FROM SYS.DUAL");
  check(projected(*precise).precision == 9 && projected(*precise).intervalLeadingPrecision == 1 &&
        projected(*precise).nullability == Nullability::NotNull &&
        projected(*precise,1).flavor == "oracle-interval-year-month" &&
        projected(*precise,2).precision == 6 && projected(*precise,3).precision == 0,
        "Oracle interval precision, family or nullability changed");
  const auto carried = convertSql(Dialect::Oracle, Dialect::PostgreSQL,
      "SELECT INTERVAL '-25' HOUR, INTERVAL '26' MONTH, INTERVAL '-86400.1' SECOND(5,1) FROM SYS.DUAL");
  check(carried.ok() && carried.sql.find("-1 days -1 hours") != std::string::npos &&
        carried.sql.find("2 years 2 months") != std::string::npos &&
        carried.sql.find("-1 days 0 hours 0 minutes -0.1 seconds") != std::string::npos,
        "Oracle shorthand interval calendar fields changed on PostgreSQL");
  const auto targetIntervals = parse(Dialect::PostgreSQL, carried.sql);
  check(projected(*targetIntervals).intervalLeading == IntervalField::Day &&
        projected(*targetIntervals,1).intervalTrailing == IntervalField::Month &&
        projected(*targetIntervals,2).precision == 1, "PostgreSQL interval type mapping lost fields");
  const auto normalized = generateSql(precise->model, Dialect::Oracle);
  check(normalized.ok() && normalized.sql.find("0.99999995") != std::string::npos, "rounded literal changed on print");
  const auto roundTrip = parse(Dialect::Oracle, normalized.sql);
  for (std::size_t i = 0; i < 4; ++i)
    check(projected(*precise,i) == projected(*roundTrip,i), "Oracle interval IR did not round trip");
  auto ora=parse(Dialect::Oracle,"SELECT INTERVAL '123-2' YEAR(3) TO MONTH,INTERVAL '1' DAY FROM SYS.DUAL;");
  check(projected(*ora).intervalLeading==IntervalField::Year && projected(*ora).intervalTrailing==IntervalField::Month && projected(*ora).intervalLeadingPrecision==3 && !projected(*ora).scale,"interval leading precision hidden in decimal scale");
  check(projected(*ora,1).intervalLeadingPrecision==2 && projected(*ora,1).precision==6,"Oracle interval defaults lost");
  auto my=parse(Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL 1 DAY,DATE '2024-01-01'+INTERVAL 1 HOUR,NOW();");
  check(projected(*my).family==TypeFamily::Date && projected(*my,1).family==TypeFamily::Timestamp && projected(*my,2).flavor=="datetime","MySQL interval result units ignored");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"SELECT INTERVAL '1' MONTH TO YEAR;"},
    {Dialect::PostgreSQL,"SELECT INTERVAL '1' YEAR TO DAY;"},
    {Dialect::PostgreSQL,"SELECT INTERVAL '1' DAY(3);"},
    {Dialect::PostgreSQL,"SELECT INTERVAL(7) '1';"},
    {Dialect::PostgreSQL,"SELECT INTERVAL(3) '1' DAY;"},
    {Dialect::PostgreSQL,"SELECT EXTRACT(BOGUS FROM NOW());"},
    {Dialect::Oracle,"SELECT INTERVAL '1' FROM SYS.DUAL;"},
    {Dialect::Oracle,"SELECT INTERVAL '1' DAY(10) FROM SYS.DUAL;"},
    {Dialect::Oracle,"SELECT EXTRACT(HOUR FROM DATE '2024-01-01') FROM SYS.DUAL;"},
    {Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL 1 BOGUS;"},
    {Dialect::MySQL,"SELECT EXTRACT(EPOCH FROM NOW());"},
    {Dialect::MySQL,"SELECT INTERVAL 1 DAY;"},
    {Dialect::MySQL,"SELECT DATE_ADD(CURRENT_DATE,1);"},
    {Dialect::MySQL,"SELECT DATE '2024-01-01'+INTERVAL * DAY;"},
    {Dialect::PostgreSQL,"SELECT EXTRACT(YEAR FROM *);"},
    {Dialect::SQLServer,"SELECT INTERVAL '1' DAY;"},
    {Dialect::SQLite,"SELECT EXTRACT(YEAR FROM CURRENT_TIMESTAMP);"}})
    check(!compile(test.first,test.second)->ok(),"invalid interval / EXTRACT accepted");
  for(auto d:{Dialect::PostgreSQL,Dialect::MySQL,Dialect::Oracle}) {
    std::string sql=d==Dialect::Oracle?"SELECT EXTRACT(YEAR FROM DATE '2024-01-01') FROM SYS.DUAL;":"SELECT EXTRACT(YEAR FROM DATE '2024-01-01');";
    auto converted=convertSql(d,d==Dialect::PostgreSQL?Dialect::MySQL:Dialect::PostgreSQL,sql);
    check(!converted.ok() && converted.sql.empty(),"unproven temporal field conversion accepted");
  }
}
void intervalDeclarationContexts() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL,b INTERVAL(3),c INTERVAL YEAR TO MONTH,d INTERVAL DAY TO SECOND(3)[]);"},
    {Dialect::PostgreSQL,"SELECT CAST('1 day 12:34:56.1234' AS INTERVAL DAY TO SECOND(3));"},
    {Dialect::Oracle,"CREATE TABLE t(a INTERVAL YEAR(3) TO MONTH,b INTERVAL DAY(4) TO SECOND(0));"},
    {Dialect::Oracle,"SELECT CAST('123-2' AS INTERVAL YEAR(3) TO MONTH) FROM SYS.DUAL;"}}) {
    auto c=parse(test.first,test.second);auto generated=generateSql(c->model,test.first);
    check(generated.ok(),generated.diagnostics.empty()?"interval type generation failed":generated.diagnostics.front().message.c_str());
    auto again=parse(test.first,generated.sql);check(again->ok(),"generated interval type failed to parse");
    if(c->model.front().kind==StatementKind::Select)check(projected(*c)==projected(*again),"interval CAST facts changed on round trip");
    check(dumpAST(*c).find("intervalType")!=std::string::npos,"interval type missing in AST dump");
  }
  auto type=catalogTypeFromText(Dialect::PostgreSQL,"interval day to second(3)");
  check(type && type->family==TypeFamily::Interval && type->intervalLeading==IntervalField::Day && type->intervalTrailing==IntervalField::Second && type->precision==3,"catalog interval typmod lost");
  auto routine=compileRoutine(Dialect::PostgreSQL,"CREATE FUNCTION f(p INTERVAL DAY TO SECOND(3)) RETURNS INTERVAL HOUR TO SECOND(2) LANGUAGE plpgsql AS $$ DECLARE v INTERVAL DAY TO SECOND(1):=p; BEGIN RETURN v; END; $$;");
  check(routine.ok(),routine.diagnostics.empty()?"interval routine failed":routine.diagnostics.front().message.c_str());
  bool parameter=false,variable=false;
  for(const auto &node:routine.model.nodes)for(const auto &q:node.code.queries)for(const auto &e:q.expressions)if(e.localSymbol) {
    const auto &t=node.code.types.get(e.sqlType);
    if(routine.model.symbols.at(e.localSymbol).name=="p") {check(t.family==TypeFamily::Interval && t.intervalLeading==IntervalField::None && !t.precision,"ignored PG signature interval typmod became a constraint");parameter=true;}
    else if(routine.model.symbols.at(e.localSymbol).name=="v") {check(t.intervalLeading==IntervalField::Day && t.precision==1,"local interval constraint lost");variable=true;}
  }
  check(parameter && variable,"interval variables absent from local scopes");
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL YEAR(3));"},
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL DAY TO SECOND(7));"},
    {Dialect::PostgreSQL,"CREATE TABLE t(a INTERVAL(3) DAY TO SECOND);"},
    {Dialect::Oracle,"CREATE TABLE t(a INTERVAL HOUR TO SECOND);"},
    {Dialect::Oracle,"CREATE TABLE t(a INTERVAL DAY);"},
    {Dialect::MySQL,"CREATE TABLE t(a INTERVAL);"}})
    check(!compile(test.first,test.second)->ok(),"invalid interval declaration accepted");
  auto mixed=parse(Dialect::PostgreSQL,"SELECT COALESCE(INTERVAL '1' YEAR,INTERVAL '2' DAY);");
  check(projected(*mixed).intervalLeading==IntervalField::None && !projected(*mixed).precision,"mixed interval ranges retained a false subtype constraint");
  auto malformed=parse(Dialect::PostgreSQL,"SELECT INTERVAL '1' DAY;");
  auto &q=malformed->model.queries.front();auto &e=q.expressions[q.projections[0].expression];
  auto invalid=*e.interval;invalid.trailing=IntervalField::Year;e.interval=std::make_shared<const IntervalSpec>(invalid);
  check(!generateSql(malformed->model,Dialect::PostgreSQL).ok(),"backend accepted malformed interval IR");
  auto dateFunctions=parse(Dialect::MySQL,"SELECT DATE('2024-01-01'),TIME('12:34:56'),TIMESTAMP('2024-01-01'),DATE_ADD(DATE('2024-01-01'),INTERVAL 1 HOUR);");
  check(projected(*dateFunctions).family==TypeFamily::Date && projected(*dateFunctions,1).family==TypeFamily::Time && projected(*dateFunctions,3).family==TypeFamily::Timestamp,"date builtin result domain lost");
  auto badPrecision=compile(Dialect::MySQL,"SELECT NOW(9);");check(!badPrecision->ok(),"invalid NOW precision ignored");
  auto now=parse(Dialect::MySQL,"SELECT NOW(3),CURRENT_TIMESTAMP(6);");check(projected(*now).precision==3 && projected(*now,1).precision==6,"temporal intrinsic precision lost");
}
void storedNullabilityConstraints() {
  for(const auto &sql:{"CREATE TABLE t(id TEXT PRIMARY KEY);","CREATE TABLE t(id INT PRIMARY KEY);","CREATE TABLE t(id INTEGER,n INTEGER,PRIMARY KEY(id,n));"}) {
    auto c=parse(Dialect::SQLite,sql);const auto &table=c->model.front().tables.front().definition;
    check(table && table->columns[0].sqlType->nullability!=Nullability::NotNull,"DDL pseudo-table invented SQLite non-null primary key facts");
  }
  auto rowidDeclaration=parse(Dialect::SQLite,"CREATE TABLE t(id INTEGER,PRIMARY KEY(id));");
  check(rowidDeclaration->model.front().tables.front().definition->columns[0].sqlType->nullability==Nullability::NotNull,"table-level rowid alias lost its type fact");

  auto observed=[](Dialect d,const std::string &sql) {
    ScriptContext context(d,nullptr,{});auto c=compile(d,sql,{},&context);check(c->ok(),"constraint definition failed");
    check(!context.observe(c->model,c->model.roots.back()),"constraint context observation failed");
    return context.findTable({"","",d},{"t"});
  };
  for(const auto &sql:{"CREATE TABLE t(id TEXT PRIMARY KEY);","CREATE TABLE t(id INT PRIMARY KEY);"}) {
    auto table=observed(Dialect::SQLite,sql);check(table && table->primaryKey.empty() && !table->columns[0].nonNullKnown,"nullable SQLite primary key became a non-null proof");
    check(table->columns[0].sqlType->nullability!=Nullability::NotNull,"SQLite nullable key has a false inferred non-null type");
  }
  auto rowid=observed(Dialect::SQLite,"CREATE TABLE t(id INTEGER PRIMARY KEY);");check(rowid && rowid->primaryKey==std::vector<std::string>{"id"},"SQLite INTEGER rowid key was lost");
  auto explicitKey=observed(Dialect::SQLite,"CREATE TABLE t(id TEXT PRIMARY KEY NOT NULL);");check(explicitKey && explicitKey->columns[0].nonNullKnown && !explicitKey->primaryKey.empty(),"explicit SQLite NOT NULL key was lost");
  auto ctas=observed(Dialect::PostgreSQL,"CREATE TABLE t AS SELECT 1 AS id;");check(ctas && !ctas->columns[0].nonNullKnown && ctas->columns[0].sqlType->nullability==Nullability::Unknown,"CTAS inherited a runtime NOT NULL proof as a stored constraint");
  ScriptContext altered(Dialect::PostgreSQL,nullptr,{});
  auto apply=[&](const std::string &sql){auto c=compile(Dialect::PostgreSQL,sql,{},&altered);check(c->ok(),"ALTER nullability parse failed");check(!altered.observe(c->model,c->model.roots.back()),"ALTER nullability observation failed");};
  apply("CREATE TABLE t(n INTEGER);");apply("ALTER TABLE t ALTER COLUMN n SET NOT NULL;");
  check(altered.findTable({}, {"t"})->columns[0].nonNullKnown,"SET NOT NULL proof not retained");
  apply("ALTER TABLE t ALTER COLUMN n DROP NOT NULL;");check(!altered.findTable({}, {"t"})->columns[0].nonNullKnown,"DROP NOT NULL retained stale proof");
}
void nullableScopes() {
  MemoryCatalog catalog;TableDefinition table;table.name="a";
  SqlType type;type.family=TypeFamily::Integer;type.bits=32;type.nullability=Nullability::NotNull;
  table.columns={{"id",ValueType::Integer,std::make_shared<const SqlType>(type)}};catalog.tables.push_back(table);table.name="b";catalog.tables.push_back(table);
  auto joined=parse(Dialect::PostgreSQL,"SELECT a.id,b.id FROM a LEFT JOIN b ON a.id=b.id;",&catalog);
  check(projected(*joined,0).nullability==Nullability::NotNull && projected(*joined,1).nullability==Nullability::Nullable,"outer join null extension lost");
  auto nested=parse(Dialect::PostgreSQL,"WITH q AS(SELECT id FROM a) SELECT id FROM q;",&catalog);
  check(projected(*nested).bits==32 && projected(*nested).nullability==Nullability::NotNull,"CTE type propagation failed");
  auto grouped=parse(Dialect::PostgreSQL,"SELECT id,COUNT(*) FROM a GROUP BY ROLLUP(id);",&catalog);
  check(projected(*grouped).nullability==Nullability::Nullable,"subtotal falsely kept NOT NULL");
  check(projected(*grouped,1).nullability==Nullability::NotNull,"COUNT falsely nullable");
  auto scalar=parse(Dialect::PostgreSQL,"SELECT (SELECT id FROM a WHERE id=0);");
  check(projected(*scalar).nullability==Nullability::Nullable,"scalar subquery falsely non-null");
  auto coalesce=parse(Dialect::PostgreSQL,"SELECT COALESCE(NULL,1),CASE WHEN TRUE THEN 1 END,EXISTS(SELECT 1); ");
  check(projected(*coalesce,0).nullability==Nullability::NotNull,"COALESCE guaranteed fallback lost");
  check(projected(*coalesce,1).nullability==Nullability::Nullable,"implicit ELSE NULL lost");
  check(projected(*coalesce,2).nullability==Nullability::NotNull,"EXISTS falsely nullable");
}
void routineTypeContexts() {
  for(const auto &test:std::vector<std::pair<Dialect,std::string>>{
      {Dialect::PostgreSQL,"CREATE FUNCTION typed(p NUMERIC(6,2)) RETURNS NUMERIC(8,3) LANGUAGE plpgsql AS $$ DECLARE v NUMERIC(8,3):=p; BEGIN RETURN v; END; $$;"},
      {Dialect::MySQL,"CREATE FUNCTION typed(p DECIMAL(6,2)) RETURNS DECIMAL(8,3) BEGIN DECLARE v DECIMAL(8,3) DEFAULT p; RETURN v; END;"},
      {Dialect::SQLServer,"CREATE FUNCTION dbo.typed(@p DECIMAL(6,2)) RETURNS DECIMAL(8,3) AS BEGIN DECLARE @v DECIMAL(8,3)=@p; RETURN @v; END;"}}) {
    auto routine=compileRoutine(test.first,test.second);
    check(routine.ok(),routine.diagnostics.empty()?"routine type context missing":routine.diagnostics.front().message.c_str());
    bool parameter=false,variable=false;
    for(const auto &node:routine.model.nodes)for(const auto &query:node.code.queries)for(const auto &e:query.expressions)
      if(e.localSymbol) {
        const auto &type=node.code.types.get(e.sqlType);
        const auto &symbol=routine.model.symbols.at(e.localSymbol);
        if(symbol.kind==SymbolKind::Parameter){
          if(test.first==Dialect::PostgreSQL)check(!type.precision && !type.scale,"ignored PostgreSQL parameter typmod became a constraint");
          else check(type.precision==6 && type.scale==2,"formal parameter precision lost");
          parameter=true;}
        else {check(type.precision==8 && type.scale==3,"local variable precision lost");variable=true;}
      }
    check(parameter && variable,"routine expression scopes not typed");
  }
  auto multiword=compileRoutine(Dialect::PostgreSQL,"CREATE FUNCTION typed(p CHARACTER VARYING(10)) RETURNS TIMESTAMP(3) WITH TIME ZONE LANGUAGE plpgsql AS $$ DECLARE v INTEGER[]; BEGIN RETURN NULL; END; $$;");
  check(multiword.ok(),multiword.diagnostics.empty()?"shared routine type parser missing":multiword.diagnostics.front().message.c_str());
  check(multiword.model.symbols.at(1).type.arguments[0].value=="10","multiword parameter type lost length");
  bool array=false;for(const auto &symbol:multiword.model.symbols)array |= symbol.type.arrayDimensions==1;check(array,"routine local array type not parsed");
  check(!compileRoutine(Dialect::Oracle,"CREATE FUNCTION typed(p IN NUMBER(6,2)) RETURN NUMBER IS BEGIN RETURN p; END;").ok(),"Oracle constrained formal parameter accepted");
  auto ignored=compileRoutine(Dialect::PostgreSQL,"CREATE FUNCTION typed(p NUMERIC(0)) RETURNS NUMERIC(0) LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$;");
  check(!ignored.ok(),"invalid PostgreSQL signature type modifier was accepted");
  auto conversion=convertSql(Dialect::PostgreSQL,Dialect::MySQL,"CREATE FUNCTION typed(p NUMERIC(6,2)) RETURNS NUMERIC(8,3) LANGUAGE plpgsql AS $$ BEGIN RETURN p; END; $$;");
  check(!conversion.ok() && conversion.sql.empty(),"ignored source typmod converted into an enforced target constraint");
  MemoryCatalog catalog;RoutineDefinition f;f.name="typed_f";f.minArguments=f.maxArguments=1;
  f.resultType=ValueType::Decimal;f.kind=RoutineKind::Scalar;
  auto decimal=declared(Dialect::PostgreSQL,"NUMERIC(6,2)");f.sqlType=std::make_shared<const SqlType>(decimal);catalog.routines.push_back(f);
  auto call=parse(Dialect::PostgreSQL,"SELECT typed_f(1);",&catalog);
  check(projected(*call).precision==6 && projected(*call).scale==2,"resolved routine result type lost");
  decimal.precision=8;f.sqlType=std::make_shared<const SqlType>(decimal);catalog.routines.push_back(f);
  auto ambiguous=parse(Dialect::PostgreSQL,"SELECT typed_f(1);",&catalog);
  check(!projected(*ambiguous).precision,"overload ambiguity invented an exact return type");
}
void scriptTypesAndLimits() {
  ScriptContext context(Dialect::PostgreSQL,nullptr);
  auto source=parse(Dialect::PostgreSQL,"CREATE TABLE t(id NUMERIC(6,2) NOT NULL);");
  check(!context.observe(source->model,source->model.roots[0]),"script declaration failed");
  auto selected=parse(Dialect::PostgreSQL,"SELECT id FROM t;",&context);
  check(projected(*selected).precision==6 && projected(*selected).scale==2 && projected(*selected).nullability==Nullability::NotNull,"script declaration type facts lost");
  auto alter=parse(Dialect::PostgreSQL,"ALTER TABLE t ALTER COLUMN id TYPE NUMERIC(8,3);",&context);
  check(!context.observe(alter->model,alter->model.roots[0]),"script ALTER failed");
  selected=parse(Dialect::PostgreSQL,"SELECT id FROM t;",&context);check(projected(*selected).precision==8 && projected(*selected).scale==3,"ALTER kept stale type facts");
  auto nullable=parse(Dialect::PostgreSQL,"ALTER TABLE t ALTER COLUMN id DROP NOT NULL;",&context);
  check(!context.observe(nullable->model,nullable->model.roots[0]),"script nullable change failed");
  selected=parse(Dialect::PostgreSQL,"SELECT id FROM t;",&context);check(projected(*selected).nullability==Nullability::Nullable,"ALTER kept stale nullability");
  LanguageOptions limited;limited.limits.types=1;
  auto failed=compile(Dialect::PostgreSQL,"SELECT 1;",limited);check(!failed->ok() && failed->model.empty(),"type limit did not abort atomically");
  auto parallel=[] {auto own=parse(Dialect::PostgreSQL,"SELECT CAST(NULL AS NUMERIC(12,3));");return projected(*own).precision;};
  auto a=std::async(std::launch::async,parallel),b=std::async(std::launch::async,parallel);check(a.get()==12 && b.get()==12,"parallel type contexts failed");
}
void sqlServerNumericArithmetic() {
  constexpr auto ms = Dialect::SQLServer;
  const auto literals = parse(ms,"SELECT 2147483647,2147483648,9223372036854775808,12.345,0.003,1e2,-12.345;");
  check(projected(*literals,0).family==TypeFamily::Integer && projected(*literals,0).bits==32,
        "SQL Server int literal boundary mismatch");
  const auto shape=[](const SqlType &type,int precision,int scale) {
    return type.family==TypeFamily::Decimal && type.precision==precision && type.scale==scale;
  };
  check(shape(projected(*literals,1),10,0) && shape(projected(*literals,2),19,0),
        "SQL Server large literal should use decimal instead of implicit bigint");
  check(shape(projected(*literals,3),5,3) && shape(projected(*literals,4),3,3) && shape(projected(*literals,6),5,3),
        "SQL Server decimal literal precision/scale mismatch");
  check(projected(*literals,5).family==TypeFamily::Floating && projected(*literals,5).bits==64,
        "SQL Server scientific literal should use float");
  const auto arithmetic=parse(ms,
      "SELECT CAST(1 AS decimal(8,3))+CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))-CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))*CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))/CAST(2 AS decimal(5,2)),"
      "CAST(1 AS decimal(8,3))%CAST(2 AS decimal(5,2)),"
      "12.345+CAST(1 AS smallint),"
      "CAST(.0000009000 AS decimal(30,20))*CAST(1 AS decimal(30,20)),"
      "CAST(.0000009000 AS decimal(30,10))*CAST(1 AS decimal(30,10)),"
      "CAST(1 AS decimal(20,2))*CAST(1 AS decimal(20,2)),"
      "CAST(1 AS decimal(8,3))+2,"
      "CAST(1 AS decimal(8,3))+CAST(1 AS real),"
      "CAST(1 AS smallint)+CAST(1 AS bigint),-CAST(3 AS tinyint),2/3;");
  for (std::size_t i=0;i<9;++i) {
    constexpr std::pair<int,int> expected[]={{9,3},{9,3},{14,5},{16,9},{6,3},{9,3},{38,17},{38,6},{38,4}};
    check(shape(projected(*arithmetic,i),expected[i].first,expected[i].second),
          "SQL Server decimal arithmetic lost precision or scale");
  }
  const auto &modeDependent=projected(*arithmetic,9);
  check(modeDependent.family==TypeFamily::Decimal && !modeDependent.precision && !modeDependent.scale,
        "auto-parameterization-dependent precision should remain unknown");
  check(projected(*arithmetic,10).family==TypeFamily::Floating && projected(*arithmetic,10).bits==32 &&
        projected(*arithmetic,11).bits==64 && projected(*arithmetic,12).bits==16 &&
        projected(*arithmetic,12).unsignedInteger==false && projected(*arithmetic,13).bits==32,
        "SQL Server native numeric precedence / unary promotion mismatch");
}
void mysqlNumericArithmetic() {
  constexpr auto mysql = Dialect::MySQL;
  const auto shape=[](const SqlType &type,int precision,int scale) {
    return type.family==TypeFamily::Decimal && type.precision==precision && type.scale==scale;
  };
  const auto signedness=[](const SqlType &type,int bits,bool isUnsigned) {
    return type.family==TypeFamily::Integer && type.bits==bits &&
           type.unsignedInteger==isUnsigned;
  };
  const auto literals=parse(mysql,
      "SELECT 2147483647,2147483648,9223372036854775808,18446744073709551616,"
      "-2147483648,-9223372036854775808,-9223372036854775809,"
      ".05,000.0020,0.00000,-.0020,2.34E0;");
  check(signedness(projected(*literals,0),64,false) && signedness(projected(*literals,1),64,false)
        && signedness(projected(*literals,2),64,true) && shape(projected(*literals,3),20,0),
        "MySQL signed, unsigned and decimal literal boundaries");
  check(signedness(projected(*literals,4),64,false) && signedness(projected(*literals,5),64,false)
        && shape(projected(*literals,6),19,0),"MySQL negative literal boundaries");
  check(shape(projected(*literals,7),2,2) && shape(projected(*literals,8),5,4)
        && shape(projected(*literals,9),6,5) && shape(projected(*literals,10),4,4)
        && projected(*literals,11).family==TypeFamily::Floating && projected(*literals,11).bits==64,
        "MySQL fixed-point and approximate literal metadata");
  constexpr auto sql = "SELECT CAST(1 AS DECIMAL(8,3)) + CAST(2 AS DECIMAL(5,2)),"
      "CAST(1 AS DECIMAL(8,3)) - 000001,"
      "CAST(1 AS DECIMAL(60,30))*CAST(2 AS DECIMAL(60,20)),"
      "CAST(1 AS DECIMAL(8,3))/CAST(2 AS DECIMAL(5,2)),"
      "(CAST(1 AS DECIMAL(8,3))/CAST(2 AS DECIMAL(5,2)))/CAST(3 AS DECIMAL(5,2)),"
      "SUM(CAST(1 AS DECIMAL(8,3))),AVG(CAST(1 AS DECIMAL(8,3))),"
      "9223372036854775808-1;";
  auto unknown=parse(mysql,sql);
  check(!projected(*unknown,3).scale && !projected(*unknown,6).precision
        && !projected(*unknown,7).unsignedInteger,"missing MySQL session settings guessed a default");
  LanguageOptions options;
  options.mysqlDivisionPrecisionIncrement=9;
  options.mysqlNoUnsignedSubtraction=true;
  auto explicitMode=compile(mysql,sql,options);
  check(explicitMode->ok(),"explicit MySQL session options prevented compilation");
  constexpr std::pair<int,int> expected[]={{9,3},{10,3},{65,30},{19,12},{30,21},{30,3},{17,12}};
  for (std::size_t i=0;i<7;++i)
    check(shape(projected(*explicitMode,i),expected[i].first,expected[i].second),
          "MySQL exact arithmetic or aggregation precision and scale");
  check(projected(*explicitMode,3).nullability==Nullability::Nullable
        && projected(*explicitMode,7).unsignedInteger==false,
        "MySQL division nullability or NO_UNSIGNED_SUBTRACTION missing");
  const auto division=parse(mysql,"SELECT 10+15 DIV 2, 21 MOD 4 * 2, 9.9 DIV 2.1;");
  const auto &projection=division->model.front();
  const auto &sum=projection.expressions.at(projection.projections.at(0).expression);
  check(sum.value=="+" && projection.expressions.at(sum.operands.back()).value=="DIV",
        "MySQL DIV precedence differs from multiplication");
  const auto &product=projection.expressions.at(projection.projections.at(1).expression);
  check(product.value=="*" && projection.expressions.at(product.operands.front()).value=="%",
        "MySQL MOD shares multiplicative precedence with percent");
  check(projected(*division,2).family==TypeFamily::Integer && projected(*division,2).bits==64
        && projected(*division,2).nullability==Nullability::Nullable,
        "MySQL DIV did not retain its nullable integer domain");
  const auto cross=convertSql(mysql,Dialect::PostgreSQL,"SELECT 9.9 DIV 2.1;");
  check(!cross.ok(),"cross-dialect integer division guessed rounding or signedness");

}
void phase1TypeCategoryParity() {
  const auto verifyParity = [](const Compilation &c, const char *label) {
    for (const auto &q : c.model.queries) {
      for (std::size_t id = 1; id < q.expressions.size(); ++id) {
        const auto &e = q.expressions[id];
        if (!e.sqlType) continue;
        const auto &sqlType = c.model.types.get(e.sqlType);
        if (sqlType.family == TypeFamily::Unknown && sqlType.opaqueName.empty() &&
            !sqlType.structured && !sqlType.arrayDimensions)
          continue;
        const auto expected = valueCategory(sqlType);
        check(e.type == expected, label);
      }
    }
  };
  {
    const auto c = parse(Dialect::PostgreSQL,
        "SELECT 1 + 2, 1 + 2.5, 1 < 2, 1 IN (1, 2), 1 BETWEEN 0 AND 2, "
        "CASE WHEN 1 = 1 THEN 1 ELSE 2.5 END, CAST('1' AS INT), TRIM(' a '), "
        "COUNT(*), COALESCE(NULL, 1), NULLIF(1, 2);");
    verifyParity(*c, "PostgreSQL Expr.type parity with SqlType");
    const ValueType expected[] = {
        ValueType::Integer, ValueType::Decimal, ValueType::Boolean,
        ValueType::Boolean, ValueType::Boolean, ValueType::Decimal,
        ValueType::Integer, ValueType::String, ValueType::Integer,
        ValueType::Integer, ValueType::Integer};
    const auto &q = c->model.front();
    for (std::size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i)
      check(q.expressions.at(q.projections.at(i).expression).type == expected[i],
            "PostgreSQL inferred projection category");
  }
  {
    const auto c = parse(Dialect::MySQL, "SELECT IF(1 = 1, 1, 2.5), COALESCE(NULL, 'a');");
    verifyParity(*c, "MySQL Expr.type parity with SqlType");
    const auto &q = c->model.front();
    check(q.expressions.at(q.projections.at(0).expression).type == ValueType::Decimal &&
          q.expressions.at(q.projections.at(1).expression).type == ValueType::String,
          "MySQL conditional category parity");
  }
  {
    const auto c = parse(Dialect::SQLServer, "SELECT ISNULL(NULL, 1), ISNULL(NULL, NULL);");
    verifyParity(*c, "SQL Server Expr.type parity with SqlType");
    const auto &q = c->model.front();
    check(q.expressions.at(q.projections.at(0).expression).type == ValueType::Integer &&
          q.expressions.at(q.projections.at(1).expression).type == ValueType::Integer,
          "SQL Server ISNULL category parity");
  }
  {
    const auto c = parse(Dialect::Oracle, "SELECT NVL2(NULL, 1, 2.5) FROM dual;");
    verifyParity(*c, "Oracle Expr.type parity with SqlType");
    const auto &q = c->model.front();
    check(q.expressions.at(q.projections.at(0).expression).type == ValueType::Decimal,
          "Oracle NVL2 category parity");
  }
  {
    const auto c = parse(Dialect::PostgreSQL,
        "CREATE VIEW v AS SELECT 1 + 2 AS s, CAST('x' AS VARCHAR(10)) AS t; SELECT s, t FROM v;");
    verifyParity(*c, "Multi-statement view type parity");
    check(c->model.roots.size() == 2, "expected 2 root statements");
    const auto &select = c->model.queries.at(c->model.roots.back() - 1);
    const auto &sType = c->model.types.get(select.expressions.at(select.projections.at(0).expression).sqlType);
    const auto &tType = c->model.types.get(select.expressions.at(select.projections.at(1).expression).sqlType);
    check(sType.family == TypeFamily::Integer && tType.family == TypeFamily::VarCharacter && tType.length == 10,
          "CREATE VIEW -> SELECT incremental type propagation");
  }
}
int main(){try{
  damengIntervalDomains();
  oracleCalendar();
  postgresCalendar();
  mysqlTimestampArithmetic();
  sqlServerConstructorsTest();
  sqlServerDateAdditionTest();
  sqlServerDateFunctionsTest();
  damengDateFunctions();
  damengCalendarDomains();
  damengTimeDomains();
  oracleNullExpressions();
  oracleExtrema();
  extremeTypes();
  sqlServerChoose();
  sqlServerNullReplacement();
  oracleConditionalTypes();
  mysqlConditionalTypes();
  h2PostgresTypeAndCatalogModes();
  h2MySqlModeTypes();
  h2MsSqlServerModeTypes();
  firebirdExtendedTypes();
  firebirdDecimalSessionContext();
  firebirdTimeZoneExpressions();
  firebirdTemporalLiterals();
  firebirdStringLiterals();
  firebirdLiteralCharsets();
  duckDbNumericDomains();
  damengNumericDomains();
  trinoStructuredTypes();
  canonicalArena();declaredDomains();catalogTypeParsing();typedCastsAndOwnership();qualifiedNativeTypes();aggregateResultDomains();db2AggregateDomains();postgresNumericResolution();postgresParameterTypes();sqlServerNumericArithmetic();mysqlNumericArithmetic();castDialectContracts();typedLiterals();intervalAndExtractContexts();intervalDeclarationContexts();storedNullabilityConstraints();nullableScopes();routineTypeContexts();scriptTypesAndLimits();phase1TypeCategoryParity();
  std::cout<<"PASS canonical type contexts, declarations, casts, scopes, script updates and budgets\n";return 0;
}catch(const std::exception &e){std::cerr<<"FAIL SQL types: "<<e.what()<<'\n';return 1;}}
