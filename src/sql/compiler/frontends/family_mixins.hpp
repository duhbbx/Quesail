#pragma once

#include "quesail/sql/compiler/dialect_registry.hpp"
#include "../parser/parser.hpp"
#include <optional>

namespace quesail::sql::compiler {

template <class Derived, class Base>
class PostgresFamilyMixinBase : public Base {
public:
  using Base::Base;
  static constexpr DialectFamily family() noexcept { return DialectFamily::Postgres; }

protected:
  void bindSessionStatementAhead() {
    this->hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool {
      return static_cast<const Derived &>(p).sessionStatementAhead();
    };
  }
  void bindSessionStatement() {
    this->hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement {
      return static_cast<Derived &>(p).sessionStatement();
    };
  }
  void bindInspectionStatement() {
    this->hooks_.stmt.inspectionStatement = +[](Parser &p) -> ModelStatement {
      return static_cast<Derived &>(p).inspectionStatement();
    };
  }
  void bindTableRevision() {
    this->hooks_.query.tableRevision = +[](Parser &p, ModelTable &source, bool readable) {
      static_cast<Derived &>(p).tableRevision(source, readable);
    };
  }
  void bindMaterializedViewQueryTail() {
    this->hooks_.ddl.materializedViewQueryTail = +[](Parser &p, ModelDdl &ddl) {
      static_cast<Derived &>(p).materializedViewQueryTail(ddl);
    };
  }
  void bindCustomConstraintTail() {
    this->hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &constraint) {
      static_cast<Derived &>(p).customConstraintTail(constraint);
    };
  }
  void bindCreateTableQueryTail() {
    this->hooks_.ddl.createTableQueryTail = +[](Parser &p, ModelDdl &ddl) {
      static_cast<Derived &>(p).createTableQueryTail(ddl);
    };
  }
};

template <class Derived, class Base>
class MySqlFamilyMixinBase : public Base {
public:
  using Base::Base;
  static constexpr DialectFamily family() noexcept { return DialectFamily::MySql; }

protected:
  void bindGlobalIndexPrefix() {
    this->hooks_.ddl.takeGlobalIndexPrefix = +[](Parser &p, ModelDdl &ddl) -> bool {
      return static_cast<Derived &>(p).takeGlobalIndexPrefix(ddl);
    };
  }
  void bindInlineIndexHooks() {
    this->hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t offset) -> bool {
      return static_cast<const Derived &>(p).customInlineIndexAhead(offset);
    };
    this->hooks_.ddl.customInlineIndex = +[](Parser &p, const ModelDdl &ddl) -> BasicTableIndex<std::string> {
      return static_cast<Derived &>(p).customInlineIndex(ddl);
    };
    this->hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl &ddl) {
      static_cast<Derived &>(p).customIndexTail(ddl);
    };
  }
  void bindAlterDialectTableOption() {
    this->hooks_.ddl.alterDialectTableOption = +[](Parser &p, ModelDdl &ddl) -> bool {
      return static_cast<Derived &>(p).alterDialectTableOption(ddl);
    };
  }
  void bindFinishDialectStatement() {
    this->hooks_.stmt.finishDialectStatement = +[](Parser &p, ModelStatement &statement) {
      static_cast<Derived &>(p).finishDialectStatement(statement);
    };
  }

  std::optional<ModelStatement> parseSimpleUseSchemaStatement(const char *errorMessage) {
    if (!this->eat("USE")) return {};
    ModelStatement statement;
    statement.kind = StatementKind::UseSchema;
    const auto schema = this->referencedName(NameCompletionKind::Schema);
    if (schema.size() != 1) this->fail(errorMessage);
    statement.useSchema = canonicalIdentifier(this->context_.dialect, schema.front().text, schema.front().quoted);
    return statement;
  }
};

} // namespace quesail::sql::compiler
