#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace {
constexpr std::size_t kMaxFuzzInputBytes = 16 * 1024;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (!data || size < 2 || size > kMaxFuzzInputBytes)
    return 0;

  using namespace quesail::sql::compiler;
  static constexpr Dialect kDialects[] = {
      Dialect::MySQL,
      Dialect::PostgreSQL,
      Dialect::Oracle,
      Dialect::SQLServer,
      Dialect::SQLite,
  };

  const std::size_t selector = data[0];
  const Dialect dialect = kDialects[selector % 5];
  const Dialect target = kDialects[(selector / 5 + 1) % 5];
  LanguageOptions lang;
  if (dialect == Dialect::Oracle && ((selector >> 4) & 1u) != 0u)
    lang.extension = SqlExtension::Dameng;

  std::string sql(reinterpret_cast<const char *>(data + 1), size - 1);

  (void)compile(dialect, sql, lang);

  const auto cst = quesail::sql::cst::parseSqlCst(dialect, sql, lang);
  if (cst.green && cst.green->toText() != sql)
    __builtin_trap();

  (void)quesail::sql::cst::formatSqlCstPreservingTrivia(dialect, sql);

  const std::size_t cursor =
      sql.empty() ? 0 : (static_cast<std::size_t>(data[1]) % (sql.size() + 1));
  (void)completeSql(dialect, sql, cursor);

  ConversionOptions convOpts;
  convOpts.language = lang;
  convOpts.mode = ConversionMode::Portable;
  (void)convertSql(dialect, target, sql, convOpts);
  return 0;
}
