#pragma once
#include "../parser.hpp"
#include "family_mixins.hpp"
#include "sqlserver_corpus_extensions.hpp"

namespace quesail::sql::compiler {
class SQLServerParser : public Parser {
public:
  explicit SQLServerParser(Compilation &c) : Parser(c) {
    hooks_.query.tableRevision = &SqlServerCorpusExtensions::tableRevision;
    hooks_.query.tableRevisionAfterAlias = &SqlServerCorpusExtensions::tableRevision;
    hooks_.ddl.customInlineIndexAhead = &SqlServerCorpusExtensions::inlineIndexAhead;
    hooks_.ddl.customInlineIndex = &SqlServerCorpusExtensions::inlineIndex;
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<SQLServerParser &>(p).sessionStatement(); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<SQLServerParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, Statement & a0) { static_cast<SQLServerParser &>(p).finishDialectStatement(a0); };
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> Statement { return static_cast<SQLServerParser &>(p).privilegeStatement(); };
    hooks_.expr.functionNameToken = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).functionNameToken(); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SQLServerParser &>(p).contextualIdentifier(a0); };
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<SQLServerParser &>(p).dmlTop(a0); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<SQLServerParser &>(p).limitValue(); };
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const SQLServerParser &>(p).precedence(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SQLServerParser &>(p).dialectRowSource(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) { static_cast<SQLServerParser &>(p).customConstraintTail(a0); };
  }

protected:
  std::optional<Statement> dialectStatement() override;
  bool nameToken() const override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  void queryTail(SelectStatement &) override;
  void pagination(SelectStatement &) override;

  void selectAfterProjections(SelectStatement &, bool);
  void finishDialectStatement(Statement &);

private:
  Statement triggerModeStatement();
  std::optional<Statement> extendedDdlStatement();
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool alterDialectDdl(Statement &, ModelDdl &) override;
  ExprId specializedValue() override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  ExprId postfix(ExprId base) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  bool privilegeStatementAhead() const;
  Statement privilegeStatement();
  bool customAliasBoundary() const override {
    return at("TABLESAMPLE") && (at("(", 1) || at("SYSTEM", 1));
  }
  bool functionNameToken() const;
  bool contextualIdentifier(std::string_view) const;
  void selectPrefix(SelectStatement &) override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  virtual ExprId topExpression();
  virtual void validateTopPercent() const;
  void dmlTop(Statement &);
  RowLimit sqlServerTopLimit(bool select);
  ExprId limitValue();
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
};
class BabelfishParser final : public SQLServerParser {
public:
  explicit BabelfishParser(Compilation &c) : SQLServerParser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const BabelfishParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> Statement { return static_cast<BabelfishParser &>(p).sessionStatement(); };
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<BabelfishParser &>(p).dmlTop(a0); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, Statement & a0) { static_cast<BabelfishParser &>(p).finishDialectStatement(a0); };
  }

private:
  ExprId topExpression() override;
  void validateTopPercent() const override;
  bool sessionStatementAhead() const;
  Statement sessionStatement();
  void queryTail(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void dmlTop(Statement &);
  void validateDialectStatement(const Statement &) override;
  void finishDialectStatement(Statement &);
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool rowversionType(const QualifiedName &) const;
  void reportSettingError(SourceRange, std::string);
};
class SapAseParser final : public SQLServerParser {
public:
  explicit SapAseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, Statement & a0) { static_cast<SapAseParser &>(p).dmlTop(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<SapAseParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<SapAseParser &>(p).typePrefix(a0); };
  }

private:
  bool nameToken() const override;
  void selectPrefix(SelectStatement &) override;
  void pagination(SelectStatement &) override;
  void queryTail(SelectStatement &) override;
  void dmlTop(Statement &);
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(Statement &, ModelDdl &) override;
  void validateDialectStatement(const Statement &) override;
  void selectAfterProjections(SelectStatement &, bool);
  void typePrefix(BasicTypeSpec<std::vector<std::string>> &);
  ExprId unsignedCount(std::string_view clause);
  ExprId pageCount();
};
class SynapseParser final : public SQLServerParser {
public:
  explicit SynapseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<SynapseParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<SynapseParser &>(p).validateColumnType(a0); };
  }

private:
  std::optional<Statement> dialectStatement() override;
  bool createDialectDdl(Statement &, ModelDdl &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> &);
  void layoutOptions(BasicSynapseTable<std::string> &);
};
class FabricWarehouseParser final : public SQLServerParser {
public:
  explicit FabricWarehouseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<FabricWarehouseParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<FabricWarehouseParser &>(p).validateColumnType(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, SelectStatement & a0, bool a1) { static_cast<FabricWarehouseParser &>(p).selectAfterProjections(a0, a1); };
  }

private:
  bool createDialectDdl(Statement &, ModelDdl &) override;
  bool alterDialectDdl(Statement &, ModelDdl &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  void validateDialectStatement(const Statement &) override;
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> &);
  void validateColumn(const BasicColumnSpec<std::string, std::vector<std::string>> &, bool adding);
  void selectAfterProjections(SelectStatement &, bool embedded);
  std::optional<Statement> dialectStatement() override;
  void queryTail(SelectStatement &) override;
};
} // namespace quesail::sql::compiler
