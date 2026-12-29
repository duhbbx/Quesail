#pragma once
#include "../parser/parser.hpp"
#include "family_mixins.hpp"
#include "oracle_corpus_extensions.hpp"

namespace quesail::sql::compiler {
class OracleParser : public Parser {
public:
  explicit OracleParser(Compilation &c) : Parser(c) {
    hooks_.stmt.privilegeStatementAhead = +[](const Parser &p) -> bool { return static_cast<const OracleParser &>(p).privilegeStatementAhead(); };
    hooks_.stmt.privilegeStatement = +[](Parser &p) -> ModelStatement { return static_cast<OracleParser &>(p).privilegeStatement(); };
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const OracleParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<OracleParser &>(p).dialectRowSource(); };
    hooks_.query.hierarchyClause = +[](Parser &p, ModelStatement & a0) { static_cast<OracleParser &>(p).hierarchyClause(a0); };
    hooks_.stmt.packageStatement = +[](Parser &p) -> ModelStatement { return static_cast<OracleParser &>(p).packageStatement(); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<OracleParser &>(p).lockingRead(a0); };
    caps_.tableAliasWithAS = false;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const OracleParser &>(p).requiredFromMessage(); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl &d) { static_cast<OracleParser &>(p).customIndexTail(d); };
    hooks_.expr.dialectPredicate = &OracleCorpusExtensions::isJsonPredicate;
    caps_.nullOrdering = true;
  }

private:
  ExprId postfix(ExprId base) override;
  bool privilegeStatementAhead() const;
  ModelStatement privilegeStatement();
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  bool customAliasBoundary() const override {
    return context_.options.extension == SqlExtension::None &&
           ((at("LOG") && at("ERRORS", 1)) ||
            (at("SAMPLE") && (at("(", 1) || (at("BLOCK", 1) && at("(", 2)))));
  }
  void hierarchyClause(ModelStatement &);
  ModelStatement packageStatement();
  DdlGrammar ddlGrammar() const override;

protected:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableOption(ModelDdl &) override;
  void customIndexTail(ModelDdl &);
  ExprId specializedValue() override;
  bool nameToken() const override;
  DmlGrammar dmlGrammar() const override;
  void pagination(ModelStatement &) override;
  void lockingRead(ModelStatement &);
  ExprId paginationExpression();
  std::string_view requiredFromMessage() const {
    return "FROM is required by the Oracle 12c/19c grammar baseline";
  }
  std::pair<std::string, int> binaryOperator() const override;
};
class TimesTenParser final : public OracleParser {
public:
  explicit TimesTenParser(Compilation &c) : OracleParser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<TimesTenParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  void selectBeforeQuantifier(ModelStatement &);
  void pagination(ModelStatement &) override {}
  bool customAliasBoundary() const override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  ExprId pageBound();
  TimesTenAgingPeriod period();
};
class SunDbParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  BasicSunDbShard<std::string> shard(SunDbPlacement placement);
};
class OscarParser final : public OracleParser {
public:
  explicit OscarParser(Compilation &c) : OracleParser(c) {
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const OscarParser &>(p).requiredFromMessage(); };
  }

private:
  std::string_view requiredFromMessage() const { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
};
class XuguParser final : public OracleParser {
public:
  explicit XuguParser(Compilation &c) : OracleParser(c) {
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const XuguParser &>(p).requiredFromMessage(); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<XuguParser &>(p).tableRevision(a0, a1); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  std::string_view requiredFromMessage() const { return {}; }
  bool customTableOption(ModelDdl &) override;
  void tableRevision(ModelTable &, bool rowSource);
  BasicXuguPartitionLevel<std::string> partitionLevel(bool subpartition);
};
class OceanBaseOracleParser final : public OracleParser {
public:
  explicit OceanBaseOracleParser(Compilation &c) : OracleParser(c) {
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const OceanBaseOracleParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<OceanBaseOracleParser &>(p).dialectExplain(); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  DmlGrammar dmlGrammar() const override;
  bool dialectExplainAhead() const;
  ModelStatement dialectExplain() { return oceanBaseExplain(); }
};
class YashanParser final : public OracleParser {
public:
  using OracleParser::OracleParser;

private:
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool tableLayout(ModelDdl &, bool altering);
};
class DamengParser final : public OracleParser {
public:
  explicit DamengParser(Compilation &c) : OracleParser(c) {
    hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const DamengParser &>(p).callAhead(); };
    hooks_.stmt.callStatement = +[](Parser &p) -> ModelStatement { return static_cast<DamengParser &>(p).callStatement(); };
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const DamengParser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<DamengParser &>(p).sessionStatement(); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const DamengParser &>(p).requiredFromMessage(); };
    caps_.tableAliasWithAS = true;
    hooks_.query.beforeSelectOrder = +[](Parser &p, ModelStatement & a0) { static_cast<DamengParser &>(p).beforeSelectOrder(a0); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<DamengParser &>(p).lockingRead(a0); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const DamengParser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<DamengParser &>(p).dialectExplain(); };
    hooks_.query.limitValue = +[](Parser &p) -> ExprId { return static_cast<DamengParser &>(p).limitValue(); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl &a0) { static_cast<DamengParser &>(p).customIndexTail(a0); };
    hooks_.expr.contextualIdentifier = +[](const Parser &p, std::string_view a0) -> bool { return static_cast<const DamengParser &>(p).contextualIdentifier(a0); };
  }

private:
  bool callAhead() const;
  ModelStatement callStatement();
  bool sessionStatementAhead() const;
  ModelStatement sessionStatement();
  bool contextualIdentifier(std::string_view word) const;
  bool nameToken() const override;
  bool customAliasBoundary() const override;
  bool customTableOption(ModelDdl &) override;
  void customIndexTail(ModelDdl &);
  bool damengStorageOption(ModelDdl &);
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  std::optional<ModelStatement> dialectStatement() override;
  DmlGrammar dmlGrammar() const override;
  std::string_view requiredFromMessage() const { return {}; }
  void beforeSelectOrder(ModelStatement &);
  void queryTail(ModelStatement &) override;
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void lockingRead(ModelStatement &);
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  ModelStatement dialectExplain();
  ExprId limitValue();
};
} // namespace quesail::sql::compiler
