#pragma once
#include "../parser/parser.hpp"
#include "family_mixins.hpp"
namespace quesail::sql::compiler {
class CouchbaseSqlParser final : public Parser {
public:
  explicit CouchbaseSqlParser(Compilation &c) : Parser(c) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const CouchbaseSqlParser &>(p).dialectRowSourceAhead(); };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<CouchbaseSqlParser &>(p).dialectRowSource(); };
    hooks_.query.dialectLateralJoin = +[](Parser &p) -> std::optional<ModelTable> { return static_cast<CouchbaseSqlParser &>(p).dialectLateralJoin(); };
    caps_.fullJoin = false;
    caps_.nullOrdering = true;
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CouchbaseSqlParser &>(p).dialectPredicate(a0, a1); };
    hooks_.expr.precedence = +[](const Parser &p, std::string_view a0) -> int { return static_cast<const CouchbaseSqlParser &>(p).precedence(a0); };
    hooks_.query.selectAfterProjections = +[](Parser &p, ModelStatement & a0, bool a1) { static_cast<CouchbaseSqlParser &>(p).selectAfterProjections(a0, a1); };
    hooks_.query.afterSelectFrom = +[](Parser &p, ModelStatement & a0) { static_cast<CouchbaseSqlParser &>(p).afterSelectFrom(a0); };
    hooks_.query.dialectGroupingClause = +[](Parser &p, ModelStatement & a0) -> bool { return static_cast<CouchbaseSqlParser &>(p).dialectGroupingClause(a0); };
    hooks_.query.beforeSelectHaving = +[](Parser &p, ModelStatement & a0) { static_cast<CouchbaseSqlParser &>(p).beforeSelectHaving(a0); };
  }

private:
  bool nameToken() const override;
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool dialectRowSourceAhead() const;
  ModelTable dialectRowSource();
  ModelTable keyspace(NameCompletionKind, bool allowAlias = true);
  std::optional<NamePart> namespaceName(bool systemAllowed);
  ModelStatement namespaceDdl();
  void requireStaticOption(ExprId);
  void useKeyspaceHint(ModelTable &);
  CouchbaseIndexEngine indexEngine();
  ModelStatement indexDdl();
  void createIndexKeys(ModelStatement &);
  void buildIndexList(ModelDdl &);
  std::optional<ModelTable> dialectLateralJoin();
  ExprId specializedValue() override;
  ExprId postfix(ExprId) override;
  ExprId dialectPredicate(ExprId, int precedence);
  std::pair<std::string, int> binaryOperator() const override;
  int precedence(std::string_view) const;
  void selectPrefix(ModelStatement &) override;
  void selectAfterProjections(ModelStatement &, bool);
  void afterSelectFrom(ModelStatement &);
  bool dialectGroupingClause(ModelStatement &);
  void beforeSelectHaving(ModelStatement &);
  void bindings(ModelStatement &, CouchbaseBindingKind);
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement insertDocuments();
  ModelStatement modifyDocuments(bool update);
  void documentUpdateTerms(ModelStatement &, bool set);
  void documentUpdateFor(ModelStatement &, CouchbaseUpdateTerm &);
  ExprId updatePath();
  ExprId expirationPath();
  void returningDocuments(ModelStatement &);
  std::optional<CouchbaseProjectionMode> projectionMode();
  void pagination(ModelStatement &) override;
  void validateDialectStatement(const ModelStatement &) override;
};
class CubridParser final : public Parser {
public:
  explicit CubridParser(Compilation &c) : Parser(c) {
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).selectBeforeQuantifier(a0); };
    hooks_.query.selectAfterBody = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).selectAfterBody(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).writeStatementTail(a0); };
    hooks_.query.lockingRead = +[](Parser &p, ModelStatement & a0) { static_cast<CubridParser &>(p).lockingRead(a0); };
    hooks_.expr.dialectPredicate = +[](Parser &p, ExprId a0, int a1) -> ExprId { return static_cast<CubridParser &>(p).dialectPredicate(a0, a1); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  void selectBeforeQuantifier(ModelStatement &);
  void selectAfterBody(ModelStatement &);
  void queryTail(ModelStatement &) override;
  void writeStatementTail(ModelStatement &);
  void lockingRead(ModelStatement &);
  bool customAliasBoundary() const override;
  ExprId specializedValue() override;
  ExprId dialectPredicate(ExprId, int);
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void applyDialectTypeRules(BasicTypeSpec<std::vector<std::string>> &) override;
  void collectionType(BasicTypeSpec<std::vector<std::string>> &, StructuredTypeKind);
  void indexHints(ModelStatement &);
  ExprId limitExpression(int precedence = 0, std::size_t nesting = 0);
  void limitClause(RowLimit &, bool allowOffset);
  void orderFilter(ModelStatement &);
  void serialOptions(ModelDdl &, bool alter);
  void validateDialectStatement(const ModelStatement &) override;
};
class SqlAnywhereParser : public Parser {
public:
  explicit SqlAnywhereParser(Compilation &);

protected:
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void queryTail(ModelStatement &) override;
  void writeStatementTail(ModelStatement &);
  bool customTableOption(ModelDdl &) override;
  bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void validateDialectStatement(const ModelStatement &) override;

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  void beforeStatementParsed();
  void afterStatementParsed(const ModelStatement &);
  bool nameToken() const override;
  bool customAliasBoundary() const override;
  void selectPrefix(ModelStatement &) override;
  void dmlTop(ModelStatement &);
  bool allowsCreateOrReplace(ObjectKind) const;
  void createTableQueryTail(ModelDdl &);
  ExprId paginationValue(std::size_t nesting = 0);
  ExprId paginationArithmetic(int precedence, std::size_t nesting);
  ExprId specializedValue() override;
  void cursorMode(ModelStatement &);
  ModelStatement sessionOption(std::size_t begin, bool temporary, bool option);
  ModelStatement variable(SqlAnywhereVariableAction);
  ModelStatement createVariable();
  bool quotedIdentifier_ = true;
  bool limitReserved_ = false, limitExcluded_ = false;
};
class SapIqParser final : public SqlAnywhereParser {
public:
  explicit SapIqParser(Compilation &c) : SqlAnywhereParser(c) {
    hooks_.stmt.dmlTop = +[](Parser &p, ModelStatement & a0) { static_cast<SapIqParser &>(p).dmlTop(a0); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<SapIqParser &>(p).writeStatementTail(a0); };
    hooks_.type.typePrefix = +[](Parser &p, BasicTypeSpec<std::vector<std::string>> & a0) { static_cast<SapIqParser &>(p).typePrefix(a0); };
    hooks_.ddl.customColumnGeneration = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<SapIqParser &>(p).customColumnGeneration(a0); };
  }

private:
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  void queryTail(ModelStatement &) override;
  void dmlTop(ModelStatement &) {}
  void writeStatementTail(ModelStatement &);
  void typePrefix(BasicTypeSpec<std::vector<std::string>> &);
  bool customTableOption(ModelDdl &) override;
  bool customColumnGeneration(BasicColumnSpec<std::string, std::vector<std::string>> &);
  void validateDialectStatement(const ModelStatement &) override;
};
class YdbParser final : public Parser {
public:
  explicit YdbParser(Compilation &c) : Parser(c) {
    hooks_.ddl.customInlineIndexAhead = +[](const Parser &p, std::size_t a0) -> bool { return static_cast<const YdbParser &>(p).customInlineIndexAhead(a0); };
    hooks_.ddl.customInlineIndex = +[](Parser &p, const ModelDdl & a0) -> BasicTableIndex<std::string> { return static_cast<YdbParser &>(p).customInlineIndex(a0); };
    hooks_.ddl.alterDialectTableAction = +[](Parser &p, const ModelDdl & a0, BasicAlterAction<std::string, std::vector<std::string>> & a1) -> bool { return static_cast<YdbParser &>(p).alterDialectTableAction(a0, a1); };
    hooks_.query.tableRevision = +[](Parser &p, ModelTable & a0, bool a1) { static_cast<YdbParser &>(p).tableRevision(a0, a1); };
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const YdbParser &>(p).nativeUpsertMode(); };
  }

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  bool customAliasBoundary() const override;
  bool customInlineIndexAhead(std::size_t offset) const;
  BasicTableIndex<std::string> customInlineIndex(const ModelDdl &);
  bool alterDialectTableAction(const ModelDdl &, BasicAlterAction<std::string, std::vector<std::string>> &);
  void tableRevision(ModelTable &, bool rowSource);
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  std::pair<std::string, int> binaryOperator() const override;
  void pagination(ModelStatement &) override;
  ExprId specializedValue() override;
  void tableSettings(ModelDdl &, SourceRange, bool reset);
  BasicYdbTtl<std::string, std::vector<std::string>> ttlPolicy();
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  std::optional<ModelStatement> dialectStatement() override;
  void validateDialectStatement(const ModelStatement &) override;
};
class HanaParser final : public Parser {
public:
  explicit HanaParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const HanaParser &>(p).requiredFromMessage(); };
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const HanaParser &>(p).nativeUpsertMode(); };
    hooks_.stmt.nativeUpsertTail = +[](Parser &p, ModelStatement & a0) { static_cast<HanaParser &>(p).nativeUpsertTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  std::string_view requiredFromMessage() const { return "SAP HANA SELECT requires FROM"; }
  void selectPrefix(ModelStatement &) override;
  void pagination(ModelStatement &) override;
  void tableStorePrefix(ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  void nativeUpsertTail(ModelStatement &);
};
class PhoenixParser final : public Parser {
public:
  explicit PhoenixParser(Compilation &c) : Parser(c) {
    caps_.nullOrdering = true;
    hooks_.stmt.nativeUpsertMode = +[](const Parser &p) -> std::optional<NativeUpsertMode> { return static_cast<const PhoenixParser &>(p).nativeUpsertMode(); };
    hooks_.stmt.nativeUpsertTail = +[](Parser &p, ModelStatement & a0) { static_cast<PhoenixParser &>(p).nativeUpsertTail(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  void pagination(ModelStatement &) override;
  bool customTableOption(ModelDdl &) override;
  std::optional<NativeUpsertMode> nativeUpsertMode() const;
  void nativeUpsertTail(ModelStatement &);
  void validateDialectStatement(const ModelStatement &) override;
};
class InformixParser : public Parser {
public:
  explicit InformixParser(Compilation &c) : Parser(c) {
    hooks_.query.namedTableReference = +[](Parser &p, ModelTable & a0, bool a1, NameCompletionKind a2) { static_cast<InformixParser &>(p).namedTableReference(a0, a1, a2); };
    hooks_.query.selectBeforeQuantifier = +[](Parser &p, ModelStatement & a0) { static_cast<InformixParser &>(p).selectBeforeQuantifier(a0); };
  }

private:
  DmlGrammar dmlGrammar() const override { return {}; }
  DdlGrammar ddlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  bool nameToken() const override;
  bool validInformixDatabaseName(std::string_view) const;
  bool informixLocationAhead() const;
  BasicInformixRelationLocation<NamePart> informixLocation();
  ExprId specializedValue() override;
  void namedTableReference(ModelTable &, bool, NameCompletionKind);
  void selectBeforeQuantifier(ModelStatement &);
  void pagination(ModelStatement &) override;

protected:
  bool customTableOption(ModelDdl &) override;
};
class GBase8sParser final : public InformixParser {
public:
  using InformixParser::InformixParser;

private:
  void tableStorePrefix(ModelDdl &) override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customTableOption(ModelDdl &) override;
  void fragmentation(BasicGBase8sLayout<std::string> &);
};
class VoltDbParser final : public Parser {
public:
  using Parser::Parser;

private:
  DdlGrammar ddlGrammar() const override { return {}; }
  DmlGrammar dmlGrammar() const override { return {}; }
  std::optional<ModelStatement> dialectStatement() override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &) override;
  bool nameToken() const override;
  bool specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &) override;
  void pagination(ModelStatement &) override;
  ExprId specializedValue() override;
  ModelStatement streamStatement(bool drop);
  ModelStatement partitionStatement();
  void partitionColumn(BasicVoltTable<std::string> &);
  void tableDefinition(ModelDdl &, bool stream);
  BasicVoltRoute<std::string> route(bool stream);
  BasicVoltTtl<std::string> ttl();
};
class Db2Parser : public Parser {
public:
  explicit Db2Parser(Compilation &c) : Parser(c) {
    hooks_.stmt.sessionStatementAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).sessionStatementAhead(); };
    hooks_.stmt.sessionStatement = +[](Parser &p) -> ModelStatement { return static_cast<Db2Parser &>(p).sessionStatement(); };
    hooks_.stmt.dialectExplainAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).dialectExplainAhead(); };
    hooks_.stmt.dialectExplain = +[](Parser &p) -> ModelStatement { return static_cast<Db2Parser &>(p).dialectExplain(); };
    hooks_.stmt.writeStatementTail = +[](Parser &p, ModelStatement & a0) { static_cast<Db2Parser &>(p).writeStatementTail(a0); };
    hooks_.query.requiredFromMessage = +[](const Parser &p) -> std::string_view { return static_cast<const Db2Parser &>(p).requiredFromMessage(); };
    hooks_.ddl.customIndexTail = +[](Parser &p, ModelDdl &a0) { static_cast<Db2Parser &>(p).customIndexTail(a0); }; hooks_.stmt.dialectInsertValues = +[](Parser &p, ModelStatement &a0) -> bool { return static_cast<Db2Parser &>(p).dialectInsertValues(a0); }; hooks_.stmt.callAhead = +[](const Parser &p) -> bool { return static_cast<const Db2Parser &>(p).callAhead(); }; caps_.nullOrdering = true; caps_.supportsGeneratedIdentity = true;
  }

protected:
  std::optional<ModelStatement> dialectStatement() override;
  bool customTableOption(ModelDdl &) override; bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
private:
  bool sessionStatementAhead() const; ModelStatement sessionStatement();
  bool dialectExplainAhead() const { return at("EXPLAIN"); }
  ModelStatement dialectExplain();
  void writeStatementTail(ModelStatement &);
  void pagination(ModelStatement &) override;
  std::optional<Db2Isolation> isolationLevel(); void customIndexTail(ModelDdl &); bool dialectInsertValues(ModelStatement &); bool callAhead() const; ExprId postfix(ExprId) override;
  bool customTableElement(ModelDdl &) override;
  ModelStatement setIsolation(); ModelStatement setPath(); ModelStatement setLockTimeout();
  DmlGrammar dmlGrammar() const override;
  DdlGrammar ddlGrammar() const override { return {}; }
  bool nameToken() const override;
  std::string_view requiredFromMessage() const;
  void queryTail(ModelStatement &) override;
  std::pair<std::string, int> binaryOperator() const override;
};
class Db2iParser final : public Db2Parser {
public:
  explicit Db2iParser(Compilation &c) : Db2Parser(c) {
    hooks_.ddl.customColumnType = +[](Parser &p, BasicColumnSpec<std::string, std::vector<std::string>> & a0) -> bool { return static_cast<Db2iParser &>(p).customColumnType(a0); };
    hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind a0) -> bool { return static_cast<const Db2iParser &>(p).allowsCreateOrReplace(a0); };
  }

private:
  std::optional<ModelStatement> dialectStatement() override;
  ModelStatement labelStatement();
  ExprId specializedValue() override;
  bool createDialectDdl(ModelStatement &, ModelDdl &) override;
  bool customColumnType(BasicColumnSpec<std::string, std::vector<std::string>> &);
  bool customTableOption(ModelDdl &) override;
  bool allowsCreateOrReplace(ObjectKind) const;
  Db2iPhysicalName physicalName();
};
class Db2zParser final : public Db2Parser {
public:
  using Db2Parser::Db2Parser;

private:
  std::optional<ModelStatement> dialectStatement() override;
  Db2zIdentifier storageName();
  Db2zEncodingClause encodingScheme();
  Db2zDatabaseOptions databaseOptions(bool create);
  Db2zStorageGroupOptions stogroupOptions(bool create);
  void tableSpaceCommand(Db2zStorageCommand &, StatementKind);
  bool customTableOption(ModelDdl &) override;
  bool alterDialectDdl(ModelStatement &, ModelDdl &) override;
  bool db2zTableOption(ModelDdl &, bool create);
  Db2zTableLocation tableLocation();
  bool tableSpaceOption(Db2zTableSpaceOptions &, bool create);
  bool spaceTuningOption(Db2zSpaceTuning &, bool alter);
  Db2zSpacePartition spacePartition(bool alter);
  Db2zSpaceValue<std::uint64_t> spaceNumber();
  Db2zSpaceValue<std::int64_t> spaceSignedNumber();
  Db2zSpaceValue<bool> spaceYesNo();
  std::vector<Db2zIdentifier> storageVolumes();
};
} // namespace quesail::sql::compiler
