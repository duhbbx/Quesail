#pragma once
#include <cstdint>
#include "../parser/parser.hpp"
#include "family_mixins.hpp"
namespace quesail::sql::compiler {
class H2Parser final : public Parser {
public:
  explicit H2Parser(Compilation &c) : Parser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<H2Parser &>(p).dmlTop(a0); };
    hooks_.ddl.dialectTableHints = +[](Parser &p) { static_cast<H2Parser &>(p).dialectTableHints(); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<H2Parser &>(p).limitValue(); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<H2Parser &>(p).lockingRead(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<H2Parser &>(p).writeStatementTail(a0); };
    caps_.fullJoin = false;
    caps_.nullOrdering = true;
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl & a0, BasicAlterAction<std::string, std::vector<std::string>> & a1) -> bool { return static_cast<H2Parser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const H2Parser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const ModelDdl & a0) -> BasicTableIndex<std::string> { return static_cast<H2Parser &>(p).customInlineIndex(a0); };
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<H2Parser &>(p).customConstraintColumns(a0); };
    hooks_.type.allowsNumericTypeModifier = +[](const Parser &p, const BasicTypeSpec<std::vector<std::string>> & a0, std::string_view a1) -> bool { return static_cast<const H2Parser &>(p).allowsNumericTypeModifier(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const H2Parser &>(p).dialectRowSourceAhead(); }; hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<H2Parser &>(p).dialectRowSource(); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<H2Parser &>(p).dialectPredicate(a0, a1); };
  }
private: bool dialectRowSourceAhead() const; ModelTable dialectRowSource(); ExprId dialectPredicate(ExprId left, int minimum);
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override;
  bool nameToken() const override;
  ExprId postfix(ExprId) override;
  void selectPrefix(ModelStatement &) override;
  void dmlTop(ModelStatement &);
  void dialectTableHints();
  void pagination(ModelStatement &) override;
  ExprId limitValue();
  void lockingRead(ModelStatement &);
  void queryTail(ModelStatement &) override;
  void writeStatementTail(ModelStatement &);
  void isolationSuffix(ModelStatement &);
  ExprId specializedValue() override;
  std::optional<ModelStatement> dialectStatement() override;
  bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  bool customInlineIndexAhead(std::size_t) const;
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl &);
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool allowsNumericTypeModifier(const BasicTypeSpec<std::vector<std::string>> &, std::string_view) const;
  std::pair<std::string, int> binaryOperator() const override;
};
class IgniteParser : public Parser {
public:
  explicit IgniteParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const IgniteParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<IgniteParser &>(p).dialectExplain(); };
  }

protected:
  std::optional<ModelStatement> dialectStatement() override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectExplainAhead() const { return at("EXPLAIN") && at("PLAN", 1); }
  ModelStatement dialectExplain();
  void pagination(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
};
class Ignite2Parser final : public IgniteParser {
public:
  using IgniteParser::IgniteParser;

private:
  bool customTableOption(ModelDdl &) override;
  void selectPrefix(ModelStatement &) override;
};
class Ignite3Parser final : public IgniteParser {
public:
  explicit Ignite3Parser(Compilation &c) : IgniteParser(c) {
    hooks_.ddl.customConstraintColumns = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<Ignite3Parser &>(p).customConstraintColumns(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableOption(ModelDdl &) override;
  bool customConstraintColumns(BasicConstraint<std::string, std::vector<std::string>> &);
  void zoneOptions(BasicIgniteZone<std::string> &, bool creating);
  void zoneOption(BasicIgniteZone<std::string> &);
};
class AccessParser final : public Parser {
public:
  explicit AccessParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<AccessParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void selectBeforeQuantifier(ModelStatement &);
  void selectPrefix(ModelStatement &) override;
  void queryTail(ModelStatement &) override;
  ExprId specializedValue() override;
  std::pair<std::string, int> binaryOperator() const override;
};
class InterSystemsParser final : public Parser {
public:
  explicit InterSystemsParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<InterSystemsParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  void selectBeforeQuantifier(ModelStatement &);
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class EmbeddedJavaParser : public Parser {
public:
  explicit EmbeddedJavaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    caps_.supportsGeneratedIdentity = true;
    hooks_.ddl.customIdentityOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<EmbeddedJavaParser &>(p).customIdentityOptions(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  bool customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> &);
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool ctasColumnListAhead() const;
};
class HsqlDbParser final : public EmbeddedJavaParser {
public:
  explicit HsqlDbParser(Compilation &c) : EmbeddedJavaParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const HsqlDbParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<HsqlDbParser &>(p).dialectExplain(); };
    hooks_.ddl.customGeneratedAs = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0, IdentityKind a1) -> bool { return static_cast<HsqlDbParser &>(p).customGeneratedAs(a0, a1); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<HsqlDbParser &>(p).tableRevision(a0, a1); };
    hooks_.query.tableRevisionAfterAlias = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<HsqlDbParser &>(p).tableRevisionAfterAlias(a0, a1); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<HsqlDbParser &>(p).dialectPredicate(a0, a1); };
  }

private:
  bool dialectExplainAhead() const { return at("EXPLAIN") && at("PLAN", 1); }
  ModelStatement dialectExplain();
  void tableStorePrefix(ModelDdl &) override;
  bool customGeneratedAs(BasicColumnSpec<std::string, std::vector<std::string>> &, IdentityKind);
  bool customTableElement(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void validateDialectStatement(const ModelStatement &) override;
  void tableRevision(ModelTable &, bool rowSource);
  void tableRevisionAfterAlias(ModelTable &, bool rowSource);
  ExprId postfix(ExprId base) override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  std::vector<ExprId> periodBounds();
  BasicHsqlDbPeriod<std::string> period();
  void requireTemporalVersion(SourceRange);
  void offerTemporal(std::initializer_list<const char *>);
  bool temporalBound_ = false;
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class DerbyParser final : public EmbeddedJavaParser {
public:
  explicit DerbyParser(Compilation &c) : EmbeddedJavaParser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const DerbyParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<DerbyParser &>(p).dialectRowSource(); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> ModelStatement { return static_cast<DerbyParser &>(p).triggerStatement(); };
  }

private:
  bool dialectRowSourceAhead() const { return at("TABLE") && at("(", 1); }
  ModelTable dialectRowSource();
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement triggerStatement();
  void validateDialectStatement(const ModelStatement &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void pagination(ModelStatement &) override;
  void queryTail(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class FirebirdParser final : public Parser {
public:
  explicit FirebirdParser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<FirebirdParser &>(p).sessionStatement(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<FirebirdParser &>(p).dialectRowSource(); };
    hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const FirebirdParser &>(p).callAhead(); };
    hooks_.stmt.callStatement = +[](Parser &p) -> ModelStatement { return static_cast<FirebirdParser &>(p).callStatement(); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<FirebirdParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.stmt.beforeWriteReturning = +[](Parser &p, ModelStatement & a0) { static_cast<FirebirdParser &>(p).beforeWriteReturning(a0); };
    hooks_.stmt.update = +[](Parser &p) -> ModelStatement { return static_cast<FirebirdParser &>(p).update(); };
    caps_.nullOrdering = true; caps_.allowsGlobalTemporaryTables = true; caps_.supportsGeneratedIdentity = true;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const FirebirdParser &>(p).requiredFromMessage(); }; hooks_.expr.dialectPredicate = +[](Parser &p, ExprId l, int m) -> ExprId { return static_cast<FirebirdParser &>(p).dialectPredicate(l, m); }; hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &c) -> bool { return static_cast<FirebirdParser &>(p).customColumnType(c); }; hooks_.ddl.columnTypeOptions = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &c) { static_cast<FirebirdParser &>(p).columnTypeOptions(c); }; hooks_.ddl.customColumnGeneration = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> &c) -> bool { return static_cast<FirebirdParser &>(p).customColumnGeneration(c); }; hooks_.ddl.sequenceOptions = +[](Parser &p, ModelDdl &d, bool a) { static_cast<FirebirdParser &>(p).sequenceOptions(d, a); }; hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl &d, BasicAlterAction<std::string, std::vector<std::string>> &a) -> bool { return static_cast<FirebirdParser &>(p).alterDialectTableAction(d, a); };
  }

private:
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  std::shared_ptr<const FirebirdLiteralCharset> literalCharset();
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool callAhead() const { return at("CALL") || (at("EXECUTE") && at("PROCEDURE", 1)); }
  ModelStatement callStatement();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  ExprId specializedValue() override;
  ExprId postfix(ExprId base) override;
  bool nameToken() const override;
  void selectBeforeQuantifier(ModelStatement &);
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void beforeWriteReturning(ModelStatement &);
  ModelStatement update();
  void rowsClause(ModelStatement &);
  bool firstSkipBoundAhead() const;
  ExprId firstSkipValue();
  std::string_view requiredFromMessage() const { return "Firebird SELECT requires FROM"; }
  std::pair<std::string, int> binaryOperator() const override; void queryTail(ModelStatement &) override; std::optional<ModelStatement> dialectStatement() override; ExprId dialectPredicate(ExprId, int); bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &); void columnTypeOptions(BasicColumnSpec<std::string, std::vector<std::string>> &); bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &); void sequenceOptions(ModelDdl &, bool); bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
};
class SQLiteParser : public Parser {
public:
  explicit SQLiteParser(Compilation &c) : Parser(c) {
    hooks_.stmt.pragmaStatement = +[](Parser &p) -> ModelStatement { return static_cast<SQLiteParser &>(p).pragmaStatement(); };
    hooks_.ddl.createVirtualTable = +[](Parser &p, ModelDdl & a0) { static_cast<SQLiteParser &>(p).createVirtualTable(a0); };
    hooks_.stmt.triggerStatement = +[](Parser &p) -> ModelStatement { return static_cast<SQLiteParser &>(p).triggerStatement(); };
    caps_.nullOrdering = true; hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const SQLiteParser &>(p).precedence(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const SQLiteParser &>(p).contextualIdentifier(a0); }; hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<SQLiteParser &>(p).dialectPredicate(a0, a1); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SQLiteParser &>(p).dialectRowSourceAhead(); }; hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SQLiteParser &>(p).dialectRowSource(); }; }

private:
  ModelStatement pragmaStatement(); void createVirtualTable(ModelDdl &); ModelStatement triggerStatement();
  bool contextualIdentifier(std::string_view word) const; ExprId dialectPredicate(ExprId left, int minimum);
  bool customTableOption(ModelDdl &) override; ExprId specializedValue() override; bool customTableElement(ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override; bool dialectRowSourceAhead() const; ModelTable dialectRowSource();
  DmlGrammar dmlGrammar() const override; DdlGrammar ddlGrammar() const override;
  void pagination(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view op) const;
};
class CloudflareD1Parser final : public SQLiteParser {
public:
  using SQLiteParser::SQLiteParser;

private:
  void validateDialectStatement(const ModelStatement &) override;
};
} // namespace quesail::sql::compiler
