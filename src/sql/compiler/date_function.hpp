#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"

namespace quesail::sql::compiler {
// The name alone cannot resolve DATEDIFF. Delay reclassifying its first
// operand until arity is known. Completion offers both forms for DM8.
struct DateFunctionSyntax {
  enum class Units { Tsql, Dameng, MySql, None } units;
  unsigned minArgs, maxArgs;
  int sqlServerSince = 0;

  bool usesPart(std::size_t arity) const {
    return units != Units::None && arity == maxArgs;
  }
  std::string_view label() const {
    return units == Units::Tsql ? "T-SQL" : units == Units::Dameng ? "DM8" : "MySQL";
  }
  template <typename Visitor>
  void visitParts(std::string_view function, Visitor visit) const {
    if (!usesPart(maxArgs)) return;
    if (units == Units::Tsql) {
      for (const auto &part : sqlServerDateParts)
        if (part.accepts(function)) visit(part.spelling, part.unit);
    } else if (units == Units::Dameng) {
      for (const auto &part : damengDateParts) visit(part.spelling, part.unit);
    } else {
      for (const auto &part : mySqlDateParts) visit(part.spelling, part.unit);
    }
  }
  bool acceptsPart(std::string_view function, std::string_view spelling) const {
    bool found = false;
    visitParts(function, [&](auto candidate, auto) { found |= candidate == spelling; });
    return found;
  }
};

inline std::optional<DateFunctionSyntax> dateFunctionSyntax(DialectProfile profile, std::string_view name) {
  if (profile == DialectProfile{Dialect::SQLServer}) {
    if (const auto *fn = sqlServerDateFunction(name))
      return DateFunctionSyntax{DateFunctionSyntax::Units::Tsql, fn->arguments, fn->arguments, fn->since};
  } else if (profile.extension == SqlExtension::Dameng && damengDateFunction(name)) {
    if (damengDateShift(name)) return DateFunctionSyntax{DateFunctionSyntax::Units::None, 2, 2};
    const unsigned arity = name == "DATEPART" || name == "DATE_PART" ? 2 : 3;
    return DateFunctionSyntax{DateFunctionSyntax::Units::Dameng, name == "DATEDIFF" ? 2u : arity, arity};
  } else if (profile == DialectProfile{Dialect::MySQL} && mySqlDateFunction(name)) {
    const unsigned arity = name == "DATEDIFF" ? 2 : 3;
    return DateFunctionSyntax{arity == 2 ? DateFunctionSyntax::Units::None : DateFunctionSyntax::Units::MySql,
                              arity, arity};
  }
  return {};
}
} // namespace quesail::sql::compiler
