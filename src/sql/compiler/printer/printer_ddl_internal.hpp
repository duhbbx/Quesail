#pragma once

#include "printer_internal.hpp"

namespace quesail::sql::compiler::printer_detail {

// Stack-allocated bridge allowing sibling DDL printer units to invoke
// Printer helpers and Printer::ddl local lambdas without modifying
// printer_internal.hpp.
struct DdlAlterHost {
  const ModelProgram &program;
  Dialect dialect;
  SqlExtension targetExtension;

  DdlAlterHost(const ModelProgram &p, Dialect d, SqlExtension ext)
      : program(p), dialect(d), targetExtension(ext) {}

  virtual bool mysql() const = 0;
  virtual bool pg() const = 0;
  virtual bool oracle() const = 0;
  virtual bool mssql() const = 0;
  virtual bool dameng() const = 0;
  virtual void put(std::string_view text) const = 0;
  virtual void identifier(const std::string &value) const = 0;
  virtual void name(const std::vector<std::string> &parts, bool allowOmittedSchema = false) const = 0;
  virtual void literal(const std::string &value, bool unicode = false) const = 0;
  virtual void expr(const ModelStatement &q, ExprId root) const = 0;
  virtual const ModelExpression &expression(const ModelStatement &q, ExprId id) const = 0;
  [[noreturn]] virtual void fail(std::string message,
                                 DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) const = 0;
  virtual void object() const = 0;
  virtual void behavior(DropBehavior b) const = 0;
  virtual void emitPgViewOptions(bool altering) const = 0;
  virtual void mysqlDdlDirectives(const ModelDdl &d) const = 0;
  virtual void mysqlIndexVisibility(const MySqlIndexVisibility &visibility) const = 0;
  virtual void oracleMaterializedOptions(const ModelOracleView &view) const = 0;
  virtual void oraclePartitionOperation(
      const ModelStatement &q,
      const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation) const = 0;
  virtual void oracleViewKey(const BasicOracleViewKey<std::string> &key) const = 0;
  virtual void postgresForeignOptions(const std::vector<PgForeignOption> &options,
                                      bool leadingSpace = true) const = 0;
  virtual void postgresPartitionBounds(const ModelStatement &q, const PgPartitionBounds &bounds) const = 0;
  virtual void tableIndex(const ModelStatement &q, const BasicTableIndex<std::string> &definition,
                          bool guard = false) const = 0;

  template <class T, class Emit>
  void separated(const std::vector<T> &values, Emit emit) const {
    for (std::size_t i = 0; i < values.size(); ++i) {
      if (i)
        put(", ");
      emit(values[i]);
    }
  }

protected:
  ~DdlAlterHost() = default;
};

void printAlterDdl(Printer &printer, const DdlAlterHost &host, const ModelStatement &q,
                   const ModelDdl &d, bool alterPgView);

} // namespace quesail::sql::compiler::printer_detail
