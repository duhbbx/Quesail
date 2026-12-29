#pragma once
#include "../parser/parser.hpp"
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
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<SQLServerParser &>(p).sessionStatement(); };
    hooks_.query.selectAfterProjections = +[](Parser &p, ModelStatement & a0, bool a1) { static_cast<SQLServerParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, ModelStatement & a0) { static_cast<SQLServerParser &>(p).finishDialectStatement(a0); };
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> ModelStatement { return static_cast<SQLServerParser &>(p).privilegeStatement(); };
    hooks_.expr.functionNameToken = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).functionNameToken(); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SQLServerParser &>(p).contextualIdentifier(a0); };
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<SQLServerParser &>(p).dmlTop(a0); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<SQLServerParser &>(p).limitValue(); };
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const SQLServerParser &>(p).precedence(a0); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SQLServerParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SQLServerParser &>(p).dialectRowSource(); };
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) { static_cast<SQLServerParser &>(p).customConstraintTail(a0); };
  }

protected:
  std::optional<ModelStatement> dialectStatement() override;
  bool nameToken() const override;
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  void queryTail(ModelStatement &) override;
  void pagination(ModelStatement &) override;

  void selectAfterProjections(ModelStatement &, bool);
  void finishDialectStatement(ModelStatement &);

private:
  ModelStatement triggerModeStatement();
  std::optional<ModelStatement> extendedDdlStatement();
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  ExprId specializedValue() override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool customTableOption(ModelDdl &) override;
  ExprId postfix(ExprId base) override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  bool privilegeStatementAhead() const;
  ModelStatement privilegeStatement();
  bool customAliasBoundary() const override {
    return at("TABLESAMPLE") && (at("(", 1) || at("SYSTEM", 1));
  }
  bool functionNameToken() const;
  bool contextualIdentifier(std::string_view) const;
  void selectPrefix(ModelStatement &) override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  virtual ExprId topExpression();
  virtual void validateTopPercent() const;
  void dmlTop(ModelStatement &);
  RowLimit sqlServerTopLimit(bool select);
  ExprId limitValue();
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
};
class BabelfishParser final : public SQLServerParser {
public:
  explicit BabelfishParser(Compilation &c) : SQLServerParser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const BabelfishParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<BabelfishParser &>(p).sessionStatement(); };
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<BabelfishParser &>(p).dmlTop(a0); };
    hooks_.stmt.finishDialectStatement = +[](Parser &p, ModelStatement & a0) { static_cast<BabelfishParser &>(p).finishDialectStatement(a0); };
  }

private:
  ExprId topExpression() override;
  void validateTopPercent() const override;
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  void queryTail(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void dmlTop(ModelStatement &);
  void validateDialectStatement(const ModelStatement &) override;
  void finishDialectStatement(ModelStatement &);
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool rowversionType(const QualifiedName &) const;
  void reportSettingError(SourceRange, std::string);
};
class SapAseParser final : public SQLServerParser {
public:
  explicit SapAseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<SapAseParser &>(p).dmlTop(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, ModelStatement & a0, bool a1) { static_cast<SapAseParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<SapAseParser &>(p).typePrefix(a0); };
  }

private:
  bool nameToken() const override;
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void queryTail(ModelStatement &) override;
  void dmlTop(ModelStatement &);
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void validateDialectStatement(const ModelStatement &) override;
  void selectAfterProjections(ModelStatement &, bool);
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
  std::optional<ModelStatement> dialectStatement() override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> &);
  void layoutOptions(BasicSynapseTable<std::string> &);
};
class FabricWarehouseParser final : public SQLServerParser {
public:
  explicit FabricWarehouseParser(Compilation &c) : SQLServerParser(c) {
    hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) { static_cast<FabricWarehouseParser &>(p).customConstraintTail(a0); };
    hooks_.ddl.validateColumnType = +[](Parser &p, const BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<FabricWarehouseParser &>(p).validateColumnType(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, ModelStatement & a0, bool a1) { static_cast<FabricWarehouseParser &>(p).selectAfterProjections(a0, a1); };
  }

private:
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &);
  void validateDialectStatement(const ModelStatement &) override;
  void validateColumnType(const BasicTypeSpec<std::vector<std::string>> &);
  void validateColumn(const BasicColumnSpec<std::string, std::vector<std::string>> &, bool adding);
  void selectAfterProjections(ModelStatement &, bool embedded);
  std::optional<ModelStatement> dialectStatement() override;
  void queryTail(ModelStatement &) override;
};
} // namespace quesail::sql::compiler
