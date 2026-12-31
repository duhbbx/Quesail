// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_columns.hpp"
#include "frontends/oracle_corpus_extensions.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "sqlserver_syntax.hpp"
#include "tidb_index.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
std::optional<BasicMySqlSpecialIndex<NamePart>> Parser::mysqlSpecialIndex() {
  if (!at("FULLTEXT") && !at("SPATIAL")) return {};
  if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlSpecialIndex))
    fail("FULLTEXT or SPATIAL index syntax requires a verified MySQL-family profile", DiagnosticCode::UnsupportedSyntax);
  const auto kind = at("FULLTEXT") ? MySqlIndexKind::FullText : MySqlIndexKind::Spatial;
  return BasicMySqlSpecialIndex<NamePart>{kind, {}, take().range};
}
void Parser::mysqlSpecialIndexOptions(BasicMySqlSpecialIndex<NamePart> &index) {
  if (index.kind == MySqlIndexKind::FullText && completionNameAhead())
    nameCompletionProbe_->keywords.emplace_back("WITH PARSER");
  if (!at("WITH")) return;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  if (index.kind != MySqlIndexKind::FullText)
    fail("WITH PARSER requires a FULLTEXT index", DiagnosticCode::InvalidQueryShape);
  take();
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"PARSER"};
  expect("PARSER");
  index.parser = namePart();
}
IndexElement Parser::defaultMysqlIndexKey(const ModelDdl &owner, bool special, bool alter, bool alreadyMultiValued) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  IndexElement key;
  const auto begin = current().range.begin;
  const bool suggestArray = nameCompletionProbe_ && !special && !alreadyMultiValued &&
      !context_.names.localScope && !context_.names.mySqlTriggerRows &&
      context_.names.environment == SemanticEnvironment::Sql &&
      featureStatus(context_.dialect, context_.options, SqlFeature::MySqlMultiValuedIndex) == FeatureStatus::Available;
  if (suggestArray && nameCompletionProbe_->offset == begin)
    nameCompletionProbe_->mysqlArraySlot = NameCompletionProbe::ArrayKeySlot::Key;
  if (at("(")) {
    const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlExpressionIndex);
    if (special || status != FeatureStatus::Available)
      fail(status == FeatureStatus::RequiresNewerVersion
               ? "functional index keys require MySQL 8.0.13 or later"
               : "expression keys are unavailable for this index type or dialect",
           status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                         : DiagnosticCode::UnsupportedSyntax);
    take();
    struct RestoreOwner {
      const ModelDdl *&slot;
      const ModelDdl *previous;
      bool &defining;
      bool previousDefining;
      MySqlIndexCastSite *&cast;
      MySqlIndexCastSite *previousCast;
      ~RestoreOwner() { slot = previous; defining = previousDefining; cast = previousCast; }
    } restore{mysqlExpressionIndex_, mysqlExpressionIndex_, mysqlIndexDefiningTable_, mysqlIndexDefiningTable_,
              mysqlIndexCast_, mysqlIndexCast_};
    mysqlExpressionIndex_ = &owner;
    mysqlIndexDefiningTable_ = !alter && owner.object == ObjectKind::Table && syn.isNativeMySql;
    // Only a root CAST may introduce ARRAY. Skip transparent grouping but
    // reject a CAST that turned out to be the left operand of another node.
    std::size_t depth = 0;
    while (at("(", depth)) {
      if (++depth > context_.options.limits.nesting)
        fail("函数索引表达式嵌套过深", DiagnosticCode::ResourceLimit);
    }
    MySqlIndexCastSite cast{tokens_[std::min(cursor_ + depth, tokens_.size() - 1)].range.begin, key, alreadyMultiValued};
    if (suggestArray && nameCompletionProbe_->offset == cast.begin)
      nameCompletionProbe_->mysqlArraySlot = NameCompletionProbe::ArrayKeySlot::Expression;
    mysqlIndexCast_ = syn.isNativeMySql &&
        at("CAST", depth) ? &cast : nullptr;
    key.expression = expression();
    requireScalar(key.expression);
    if (key.mysqlArray) {
      const auto &root = astExpr(key.expression);
      if (root.origin.begin != cast.begin || (root.kind != ExprKind::Cast &&
          !(root.kind == ExprKind::Convert && root.value == "CAST CHARACTER SET"))) {
        failAt(DiagnosticCode::InvalidQueryShape, key.mysqlArray->keyword,
                        "多值索引的 CAST 必须是整个键表达式");
      }
    }
    expect(")");
    key.mysqlExpressionKey = true;
  } else {
    if (alter && !special && completionNameAhead()) {
      if (!owner.name.empty()) { ModelTable t; t.name = owner.name; noteTableColumn(t); }
      nameCompletionProbe_->kind = NameCompletionKind::MySqlIndexColumn;
    }
    const auto column = namePart();
    key.expression = node(ExprKind::Name, column.range, "", {column}, {});
    if (eat("(")) {
      const auto location = current().range;
      const auto length = ddlUnsignedInteger();
      if (!length || length > UINT32_MAX) {
        failAt(DiagnosticCode::InvalidQueryShape, location, "index prefix length requires a positive integer");
      }
      key.prefixLength = node(ExprKind::Number, location, std::to_string(length), {}, {});
      expect(")");
    }
  }
  if (syn.isExactMySql && special && (at("ASC") || at("DESC")))
    fail("FULLTEXT and SPATIAL index keys cannot specify ordering", DiagnosticCode::InvalidQueryShape);
  if (!special && !alreadyMultiValued && !key.mysqlArray && syn.isNativeMySql && completionNameAhead() && !at("ASC", 1) && !at("DESC", 1)) {
    nameCompletionProbe_->keywords = {"ASC", "DESC"};
    nameCompletionProbe_->keywordPunctuation = true;
  }
  key.descending = eat("DESC");
  const bool asc = !key.descending && eat("ASC");
  if (syn.isNativeMySql) {
    key.mysqlExplicitAsc = asc;
    key.mysqlKeyRange = {begin, previous().range.end};
  }
  return key;
}
std::optional<MySqlIndexVisibility> Parser::mysqlIndexVisibility(bool required, bool suggest) {
  const bool maria = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isMariaDb;
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlIndexVisibility);
  if (suggest && status == FeatureStatus::Available && completionNameAhead())
    nameCompletionProbe_->keywords = maria ? std::vector<std::string>{"IGNORED", "NOT IGNORED"}
                                           : std::vector<std::string>{"VISIBLE", "INVISIBLE"};
  const bool written = at("VISIBLE") || at("INVISIBLE") || at("IGNORED") ||
      (at("NOT") && (required || at("IGNORED", 1)));
  if (!written && !required) return {};
  if (status != FeatureStatus::Available)
    fail(maria ? "ignored indexes require MariaDB 10.6 or later" :
                 "index visibility requires MySQL 8.0 or a supporting compatibility profile",
         status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                       : DiagnosticCode::UnsupportedSyntax);
  const auto start = current().range.begin;
  bool visible;
  if (maria) {
    if (eat("VISIBLE")) visible = true;
    else if (eat("INVISIBLE")) visible = false;
    else {
      visible = eat("NOT");
      if (visible && completionNameAhead()) nameCompletionProbe_->keywords = {"IGNORED"};
      expect("IGNORED");
    }
  } else {
    visible = eat("VISIBLE");
    if (!visible) expect("INVISIBLE");
  }
  return MySqlIndexVisibility{visible, {start, previous().range.end}};
}
ExprId Parser::tiDbIndexPredicate(const ModelDdl &owner) {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::TiDbPartialIndex);
  if (status != FeatureStatus::Available)
    fail("partial indexes require TiDB 8.5.7 or later",
         status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion
                                                       : DiagnosticCode::UnsupportedSyntax);
  take();
  const auto begin = current().range.begin;
  CstSpanGuard whereGuard(*this, cst::SyntaxKind::WhereClause, previous().range.begin);
  const auto operand = [&](bool offerColumn) {
    if (at("(")) fail("TiDB partial index predicates require unparenthesized operands");
    struct Restore {
      const ModelDdl *&slot;
      const ModelDdl *previous;
      ~Restore() { slot = previous; }
    } restore{tiDbPartialIndex_, tiDbPartialIndex_};
    tiDbPartialIndex_ = offerColumn ? &owner : nullptr;
    return primary();
  };
  const auto offer = [&](std::vector<std::string> choices) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = std::move(choices);
      nameCompletionProbe_->keywordPunctuation = true;
    }
  };
  const auto first = operand(true);
  const bool isColumn = astExpr(first).kind == ExprKind::Name;
  ModelExpression value;
  if (isColumn)
    offer({"=", "<>", "<", "<=", ">", ">=", "IS NULL", "IS NOT NULL"});
  if (eat("IS")) {
    offer({"NULL", "NOT NULL"});
    const bool negated = eat("NOT");
    if (negated) offer({"NULL"});
    expect("NULL");
    value = makeExpr(ExprKind::IsNull, {begin, previous().range.end}, negated ? "IS NOT NULL" : "IS NULL", {}, {first});
  } else {
    if (current().kind != TokenKind::Symbol || !tiDbIndexComparison(current().value))
      fail("TiDB partial indexes require a comparison or IS [NOT] NULL");
    const auto comparison = take().value;
    const auto second = operand(!isColumn);
    value = makeExpr(ExprKind::Binary, {begin, previous().range.end}, comparison, {}, {first, second});
  }
  const auto predicate = node(std::move(value));
  if (!tiDbIndexPredicateParts(predicate, [&](ExprId id) -> const ModelExpression & { return astExpr(id); }))
    fail("TiDB partial indexes compare one table column with a non-NULL literal", DiagnosticCode::InvalidQueryShape);
  if (at("AND") || at("OR") || at("IN") || at("BETWEEN"))
    fail("TiDB 8.5.7 supports a single comparison or NULL test as an index predicate", DiagnosticCode::UnsupportedSyntax);
  return predicate;
}
void Parser::tableIndexMethod(BasicTableIndex<std::string> &index) {
  if (index.mysqlSpecialIndex)
    fail("USING is unavailable on FULLTEXT and SPATIAL indexes", DiagnosticCode::UnsupportedSyntax);
  if (index.method != TableIndexMethod::Default && !syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isTiDb)
    fail("duplicate index method", DiagnosticCode::InvalidQueryShape);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"BTREE", "HASH"};
  if (eat("BTREE")) index.method = TableIndexMethod::Btree;
  else {
    expect("HASH");
    index.method = TableIndexMethod::Hash;
  }
}
// A plain UNIQUE (a, b) is still a column constraint. Only dispatch
// to the index grammar when the header or a key part requires it. This
// lookahead never parses an expression or scans past a simple column list.
bool Parser::mysqlUniqueIndexAhead(std::size_t i) const {
  if (!syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isNativeMySql) return false;
  if (at("CONSTRAINT", i)) {
    ++i;
    if (!at("UNIQUE", i) && unreservedNameAhead(i)) ++i;
  }
  if (!at("UNIQUE", i)) return false;
  ++i;
  if (at("INDEX", i) || at("KEY", i) || at("USING", i) || unreservedNameAhead(i)) return true;
  if (!at("(", i)) return false;
  for (++i; i < tokens_.size() - cursor_; ++i) {
    if (at("(", i)) return true;
    if (!unreservedNameAhead(i)) return false;
    ++i;
    if (at("(", i) || at("ASC", i) || at("DESC", i)) return true;
    if (at(")", i))
      return at("USING", i + 1) || at("COMMENT", i + 1) || at("VISIBLE", i + 1) || at("INVISIBLE", i + 1);
    if (!at(",", i)) return false;
  }
  return false;
}

void Parser::mysqlKeyOptions(BasicTableIndex<std::string> &index) {
  for (;;) {
    const auto optBegin = current().range.begin;
    if (eat("USING")) {
      tableIndexMethod(index);
    } else if (eat("COMMENT")) {
      if (index.comment) fail("索引注释不能重复", DiagnosticCode::InvalidQueryShape);
      if (current().kind != TokenKind::String) fail("索引注释需要字符串");
      index.comment = take().value;
    } else if (eat("KEY_BLOCK_SIZE")) {
      eat("=");
      if (current().kind == TokenKind::Number) take();
    } else if (at("WITH") && at("PARSER", 1)) {
      take();
      take();
      (void)namePart(true);
    } else if (eat("ENGINE_ATTRIBUTE") || eat("SECONDARY_ENGINE_ATTRIBUTE")) {
      eat("=");
      if (current().kind == TokenKind::String) take();
    } else {
      const auto visibility = mysqlIndexVisibility(false, !index.visibility);
      if (!visibility) break;
      if (index.visibility) fail("索引可见性不能重复", DiagnosticCode::InvalidQueryShape);
      index.visibility = visibility;
    }
    if (cstRecorder_ && previous().range.end > optBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {optBegin, previous().range.end});
  }
  if (completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    if (index.method == TableIndexMethod::Default) words.emplace_back("USING");
    if (!index.comment) words.emplace_back("COMMENT");
  }
}

void Parser::tiDbIndexOptions(const ModelDdl &owner, BasicTableIndex<std::string> &index) {
  while (true) {
    const auto optBegin = current().range.begin;
    bool isWhere = false;
    if (eat("USING")) {
      tableIndexMethod(index);
    } else if (eat("COMMENT")) {
      if (current().kind != TokenKind::String) fail("index COMMENT requires a string literal");
      index.comment = take().value;
    } else if (at("WHERE")) {
      if (index.predicate) fail("duplicate partial index predicate", DiagnosticCode::InvalidQueryShape);
      index.predicate = tiDbIndexPredicate(owner);
      isWhere = true;
    } else {
      const auto visibility = mysqlIndexVisibility(false, !index.visibility);
      if (!visibility) break;
      index.visibility = visibility;
    }
    if (!isWhere && cstRecorder_ && previous().range.end > optBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {optBegin, previous().range.end});
  }
  if (completionNameAhead()) {
    auto &choices = nameCompletionProbe_->keywords;
    if (index.method == TableIndexMethod::Default) choices.emplace_back("USING");
    if (!index.comment) choices.emplace_back("COMMENT");
    if (!index.predicate &&
        featureStatus(context_.dialect, context_.options, SqlFeature::TiDbPartialIndex) == FeatureStatus::Available)
      choices.emplace_back("WHERE");
  }
}
BasicTableIndex<std::string> Parser::tableIndex(const ModelDdl &owner, bool *ifNotExists) {
  syntaxNode();
  BasicTableIndex<std::string> index;
  index.origin.begin=current().range.begin;
  CstSpanGuard indexGuard(*this, cst::SyntaxKind::IndexDef, index.origin.begin);
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const bool native = syn.isNativeMySql;
  if (native && eat("CONSTRAINT")) {
    index.mysqlConstraint = true;
    if (!at("UNIQUE")) index.mysqlConstraintName = canon(namePart());
    if (!at("UNIQUE")) fail("此索引约束需要 UNIQUE");
  }
  index.unique = eat("UNIQUE");
  if (!index.unique) {
    if (auto sp = mysqlSpecialIndex())
      index.mysqlSpecialIndex.emplace(BasicMySqlSpecialIndex<std::string>{
          sp->kind, sp->parser ? std::optional<std::string>(canon(*sp->parser)) : std::nullopt, sp->origin});
  }
  if (!eat("KEY")) {
    if (index.mysqlSpecialIndex || (native && index.unique)) eat("INDEX");
    else expect("INDEX");
  }
  if (ifNotExists) {
    const auto offer = [&](const char *word) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {word};
    };
    const bool guard = mysqlAlterIndexGuard(context_.dialect, AlterKind::AddIndex, index.unique);
    if (guard) offer("IF NOT EXISTS");
    if (at("IF")) {
      if (!guard) fail("ADD INDEX IF NOT EXISTS is unavailable for this dialect and index kind",
                       DiagnosticCode::UnsupportedSyntax);
      take();
      offer("NOT EXISTS");
      expect("NOT");
      offer("EXISTS");
      expect("EXISTS");
      *ifNotExists = true;
    }
  }
  if (!at("USING") && (nameToken() || (syn.isMySqlOrMariaDb && (at("INDEX") || at("KEY")) && (at("(", 1) || at("USING", 1))))) index.name = canon(namePart(true));
  else if (index.mysqlConstraintName) {
    // Explicit index names win over the optional constraint symbol.
    index.name = index.mysqlConstraintName;
    index.mysqlNameFromConstraint = true;
  }
  if (eat("USING")) {
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    tableIndexMethod(index);
  }
  expect("(");
  bool hasArray = false;
  do {
    if (index.keys.size()>=context_.options.limits.columnsPerQuery)
      fail("table index key count exceeds the column limit",DiagnosticCode::ResourceLimit);
    index.keys.push_back(mysqlIndexKey(owner, index.mysqlSpecialIndex.has_value(), ifNotExists != nullptr, hasArray));
    hasArray = hasArray || bool(index.keys.back().mysqlArray);
  } while (eat(","));
  expect(")");
  if (syn.isTiDb) tiDbIndexOptions(owner, index);
  else if ((native || syn.isMariaDb) && !index.mysqlSpecialIndex) mysqlKeyOptions(index);
  else {
    if (eat("USING")) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
      tableIndexMethod(index);
    }
    if (index.mysqlSpecialIndex) {
      BasicMySqlSpecialIndex<NamePart> sp{index.mysqlSpecialIndex->kind, {}, index.mysqlSpecialIndex->origin};
      mysqlSpecialIndexOptions(sp);
      if (sp.parser) index.mysqlSpecialIndex->parser = canon(*sp.parser);
    }
    const auto vis = mysqlIndexVisibility(false, !index.mysqlSpecialIndex);
    if (vis && cstRecorder_ && vis->origin.end > vis->origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, vis->origin);
    index.visibility = vis;
  }
  if (ifNotExists && syn.isOceanBase && index.visibility && !index.visibility->visible) {
    failAt(DiagnosticCode::UnsupportedSyntax, index.visibility->origin,
                    "OceanBase ADD INDEX ignores INVISIBLE; set it with ALTER INDEX after creation");
  }
  index.origin.end=previous().range.end;
  return index;
}
void Parser::alterDdl(ModelStatement &s, ModelDdl &d) {
  const auto syn = syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension});
  const auto g = ddlGrammar();
  const bool hsql = syn.isHsqlDb;
  const bool maria = syn.isMariaDb;
  const bool indexAlter = hasFeatureGrammar({context_.dialect, context_.options.extension},
                                          SqlFeature::MySqlAlterIndex);
  const bool viewDefinitionSupported = g.sqlserver || g.oceanbase ||
      syn.isExactMySql || maria;
  const auto alterViewBegin = current().range.begin;
  if (viewDefinitionSupported) mysqlViewHeader(d, true);
  if (viewDefinitionSupported && eat("VIEW")) {
    CstSpanGuard viewGuard(*this, cst::SyntaxKind::ViewClause, alterViewBegin);
    d.object = ObjectKind::View;
    const auto viewName = referencedName(NameCompletionKind::View);
    setDdlName(d, context_.dialect, viewName);
    if (d.name.size() > 2 || (g.sqlserver && viewName.back().text.find('#') == 0))
      fail("ALTER VIEW requires a non-temporary name with at most one qualifier");
    viewDefinition(s, d);
    return;
  }
  if (eat("TEMPORARY")) {
    if (!g.mysql)
      fail("DROP TEMPORARY is MySQL-specific");
    d.temporary = true;
  }
  const bool foreignTable = syn.isCorePostgres &&
      at("FOREIGN") && at("TABLE", 1);
  if (foreignTable) {
    take();
    d.postgresForeignTable = std::make_shared<BasicPgForeignTable<std::string, std::vector<std::string>>>();
  }
  if (maria && (at("ONLINE") || at("OFFLINE")) && (at("TABLE", 1) || (at("IGNORE", 1) && at("TABLE", 2)))) take();
  if (maria && at("IGNORE") && at("TABLE", 1)) take();
  if (syn.supportsOpenGaussLargeSequence && at("LARGE") && at("SEQUENCE", 1)) {
    take();
    d.openGaussLargeSequence = true;
  }
  d.object = objectKind();
  if (OracleCorpusExtensions::alterDatabase(*this, s, d)) return;
  if (syn.isNativePostgres &&
      d.object == ObjectKind::Table && !foreignTable && at("ALL")) {
    postgresMoveAllTables(d);
    return;
  }
  alterDialectPrefix(d);
  ifExists(d);
  if ((g.sqlite &&
       (d.object == ObjectKind::Schema || d.object == ObjectKind::Database ||
        d.object == ObjectKind::Sequence)) ||
      (g.oracle && d.object == ObjectKind::Schema) ||
      (g.mysql && d.object == ObjectKind::Sequence &&
       !syn.isMariaDb && !syn.isOceanBase))
    fail("object kind is unavailable for ALTER in this dialect");
  if (d.ifExists && !g.postgres && !g.oracle &&
      !(g.h2 && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence || d.object == ObjectKind::Schema || d.object == ObjectKind::Index)) &&
      !(syn.isTrino && (d.object == ObjectKind::MaterializedView || (context_.options.extension != SqlExtension::PrestoSql && d.object == ObjectKind::Table))) &&
      !(lexerDialectTraits(context_.dialect).isFlink && d.object == ObjectKind::Table) &&
      !(maria && (d.object == ObjectKind::Table || d.object == ObjectKind::Sequence)) &&
      !dialectParserTraits(context_.dialect).hasSnowflakeParserRules)
    fail("ALTER IF EXISTS is unavailable for this object in this dialect");
  if (syn.isPostgres &&
      (((usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::YugabyteDb) &&
        (d.object == ObjectKind::Database || d.object == ObjectKind::Schema)) ||
       (context_.options.extension == SqlExtension::OpenGauss && d.object == ObjectKind::Database))) {
    postgresAlterNamespace(d);
    return;
  }
  if (g.sqlserver && d.object == ObjectKind::Index) {
    sqlServerAlterIndex(d);
    return;
  }
  const bool scopedAlter = (syn.isCorePostgres || context_.options.extension == SqlExtension::YugabyteDb) && d.object == ObjectKind::Table;
  const bool only = scopedAlter && eat("ONLY");
  const bool wrapped = only && eat("(");
  const bool nativeOracleIndex = g.oracle && d.object == ObjectKind::Index &&
      context_.options.extension == SqlExtension::None;
  const auto targetName = referencedName(nativeOracleIndex ? NameCompletionKind::OracleIndexName : ddlNameCompletionKind(d.object));
  setDdlName(d, context_.dialect, targetName);
  if (alterDialectDdl(s, d)) return;
  if (d.object == ObjectKind::Type) {
    if (g.sqlserver)
      fail("SQL Server does not support ALTER TYPE");
    postgresAlterType(d);
    return;
  }
  if (foreignTable && d.name.size() > 2) fail("a foreign table allows at most one schema qualifier");
  if (nativeOracleIndex) {
    oracleIndexDdl(d, OracleIndexOperation::Attributes);
    return;
  }
  if (d.object == ObjectKind::TableGroup) {
    if (d.name.size() != 1) fail("TABLEGROUP names are unqualified");
    if (!at("SHARDING"))
      fail("the supported ALTER TABLEGROUP form requires SHARDING", DiagnosticCode::UnsupportedSyntax);
    tableGroupSharding(d);
    return;
  }
  if (g.oracle && context_.options.extension == SqlExtension::None &&
      (d.object == ObjectKind::View || d.object == ObjectKind::MaterializedView)) {
    oracleAlterView(d);
    return;
  }
  if ((syn.isNativePostgres || context_.options.extension == SqlExtension::DuckDb) &&
      d.object == ObjectKind::View) {
    postgresAlterView(d);
    return;
  }
  if (wrapped) expect(")");
  if (only) d.postgresAlterScope = PgAlterTableScope::Only;
  else if (scopedAlter && eat("*")) d.postgresAlterScope = PgAlterTableScope::Descendants;
  if (d.object == ObjectKind::Sequence) {
    if (g.sqlserver && d.name.size()>2)
      fail("SQL Server sequence names permit at most a schema qualifier");
    sequenceOptions(d,true);
    return;
  }
  if (context_.options.extension == SqlExtension::YugabyteDb && d.object == ObjectKind::Index && at("ATTACH")) {
    CstSpanGuard idxGuard(*this, cst::SyntaxKind::IndexDef, current().range.begin);
    take();
    CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
    expect("PARTITION");
    (void)referencedName(NameCompletionKind::Relation);
    return;
  }
  if (d.object != ObjectKind::Table)
    fail("ALTER for this object is not implemented yet",
         DiagnosticCode::UnsupportedSyntax);
  if (scopedAlter && !foreignTable && (at("ATTACH") || at("DETACH"))) {
    postgresPartitionLink(d, false);
    return;
  }
  if (scopedAlter && !foreignTable && ((at("SPLIT") && at("PARTITION", 1)) || (at("MERGE") && at("PARTITIONS", 1)))) {
    if (postgresPartitionSplitMerge(s, d)) return;
  }
  if (syn.isMariaDb) {
    if (eat("NOWAIT")) {}
    else if (eat("WAIT")) (void)ddlUnsignedInteger();
  }
  if (syn.isOracle && oraclePartitionAlter(d)) return;
  if (syn.isOracle && oraclePartitionTableAlter(s, d)) return;
  if (distributionOption(d, true)) return;
  if (tiDbTtlOption(d, true)) {
    if (!d.tiDbTtl->remove) {
      while (tiDbTtlOption(d, true)) {}
      noteTiDbTtlOptions(d);
    }
    return;
  }
  const bool damengTableMaintenance = g.oracle && context_.options.extension == SqlExtension::Dameng;
  const bool oracleTableMaintenance = g.oracle && (context_.options.extension == SqlExtension::None ||
                                                  damengTableMaintenance);
  if (oracleTableMaintenance && completionNameAhead()) {
    auto &choices = nameCompletionProbe_->keywords;
    choices.insert(choices.end(), {"MODIFY", "MODIFY CONSTRAINT", "ENABLE CONSTRAINT", "DISABLE CONSTRAINT"});
    if (damengTableMaintenance) choices.emplace_back("ALTER COLUMN");
    else choices.insert(choices.end(), {"MODIFY PRIMARY KEY", "MODIFY UNIQUE"});
  }
  const bool postgresTableMaintenance = syn.isNativePostgres;
  const bool sqlServerTableMaintenance = g.sqlserver && context_.options.extension == SqlExtension::None;
  const bool nativeMySql = syn.isNativeMySql;
  if (sqlServerTableMaintenance && at("SWITCH")) {
    sqlServerTableSwitch(d);
    return;
  }
  const bool guardedAdd = at("WITH") && (at("CHECK", 1) || at("NOCHECK", 1)) && at("ADD", 2);
  if (sqlServerTableMaintenance && (guardedAdd || (at("ADD") && !at("COLUMN", 1)))) {
    bool validate = false;
    if (guardedAdd) {
      take();
      validate = eat("CHECK");
      if (!validate) expect("NOCHECK");
    }
    expect("ADD");
    do {
      syntaxNode();
      auto &added = d.actions.emplace_back();
      added.origin.begin = current().range.begin;
      CstSpanGuard actionGuard(*this, cst::SyntaxKind::AlterAction, added.origin.begin);
      if (guardedAdd) {
        auto &mode = added.tableConstraintMode.emplace();
        mode.enabled = true;
        mode.validateExisting = validate;
      }
      if (constraintStart()) {
        added.kind = AlterKind::AddConstraint;
        added.constraint = constraintSpec();
      } else {
        added.kind = AlterKind::AddColumn;
        added.column = columnSpec();
      }
      added.origin.end = previous().range.end;
    } while (eat(","));
    return;
  }
  if (sqlServerTableMaintenance && at("DROP") &&
      !at("INDEX", 1) && !at("PERIOD", 1) && !at("PRIMARY", 1)) {
    take();
    auto kind = AlterKind::DropConstraint;
    do {
      syntaxNode();
      auto &item = d.actions.emplace_back();
      item.origin.begin = current().range.begin;
      CstSpanGuard actionGuard(*this, cst::SyntaxKind::AlterAction, item.origin.begin);
      const bool column = eat("COLUMN");
      const bool constraint = !column && eat("CONSTRAINT");
      if (column) kind = AlterKind::DropColumn;
      else if (constraint) kind = AlterKind::DropConstraint;
      item.kind = kind;
      if (at("IF")) {
        if (!column && !constraint)
          fail("IF EXISTS requires an explicit COLUMN or CONSTRAINT");
        if (!context_.options.sqlServerAtLeast(13))
          fail("guarded ALTER TABLE DROP requires SQL Server 2016 or later", DiagnosticCode::UnsupportedVersion);
        take();
        expect("EXISTS");
        item.ifExists = true;
      }
      if (completionNameAhead() && kind == AlterKind::DropColumn) noteTableColumn(targetName);
      item.name = canon(namePart());
      if (at(".")) fail("ALTER TABLE DROP names must be unqualified");
      item.origin.end = previous().range.end;
    } while (eat(","));
    return;
  }
  do {
    if (mysqlPartitionAlter(d, !d.actions.empty() || !d.mysqlAlterDirectives.empty())) {
      if (eat(",")) continue;
      return;
    }
    syntaxNode();
    if (mysqlAlterDirective(d)) continue;
    if (g.mysql && at("COMMENT")) {
      if (d.tableComment) fail("duplicate ALTER TABLE comment");
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
      mysqlEngineOrCommentOption(d);
      continue;
    }
    if (g.mysql && at("ENGINE") && context_.options.extension == SqlExtension::None) {
      {
        CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
        mysqlEngineOrCommentOption(d);
      }
      if (syn.isMySqlOrMariaDb && at("PARTITION") && at("BY", 1)) {
        CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
        mysqlPartition(d);
        return;
      }
      continue;
    }
    if (alterDialectTableOption(d)) {
      while (alterDialectTableOption(d)) {}
      if (syn.isMySqlOrMariaDb && at("PARTITION") && at("BY", 1)) {
        CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
        mysqlPartition(d);
        return;
      }
      continue;
    }
    BasicAlterAction<std::string, std::vector<std::string>> action;
    action.origin.begin = current().range.begin;
    CstSpanGuard actionGuard(*this, cst::SyntaxKind::AlterAction, action.origin.begin);
    const bool rowSecurity = g.postgres && (usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::OpenGauss) &&
        (((at("ENABLE") || at("DISABLE") || at("FORCE")) && at("ROW", 1)) ||
         (at("NO") && at("FORCE", 1) && at("ROW", 2)));
    if (foreignTable && at("OPTIONS")) {
      action.kind = AlterKind::PostgresForeignOptions;
      action.postgresForeignOptions = postgresForeignOptions(true);
    } else if (rowSecurity) {
      if (eat("ENABLE")) action.kind = AlterKind::EnableRowSecurity;
      else if (eat("DISABLE")) action.kind = AlterKind::DisableRowSecurity;
      else if (eat("FORCE")) action.kind = AlterKind::ForceRowSecurity;
      else {
        expect("NO");
        expect("FORCE");
        action.kind = AlterKind::NoForceRowSecurity;
      }
      expect("ROW");
      expect("LEVEL");
      expect("SECURITY");
    } else if (alterDialectTableAction(d, action) || postgresTableControl(d, action)) {
      // The dialect owns the native action and has recorded its details.
    } else if ((nativeMySql || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isMariaDb) && mysqlTableMaintenance(action)) {
      if (nativeMySql && context_.options.extension == SqlExtension::None && at("ENGINE"))
        mysqlEngineOrCommentOption(d);
      // The MySQL frontend recorded a table-wide storage action.
    } else if ((nativeMySql || syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isMariaDb) &&
               at("ORDER") && at("BY", 1)) {
      take();
      take();
      action.kind = AlterKind::MySqlTableRebuild;
      do {
        (void)namePart();
        (void)(eat("ASC") || eat("DESC"));
      } while (eat(","));
    } else if (syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isMariaDb &&
               at("DROP") && at("CONSTRAINT", 1)) {
      take();
      take();
      action.kind = AlterKind::DropConstraint;
      if (eat("IF")) {
        expect("EXISTS");
        action.ifExists = true;
      }
      action.name = canon(namePart());
    } else if (nativeMySql && (at("ALTER") || at("DROP")) && (at("CHECK", 1) || at("CONSTRAINT", 1))) {
      const bool generic = at("CONSTRAINT", 1);
      if (!context_.options.mySqlAtLeast(8, 0, generic ? 19 : 16))
        fail(generic ? "generic constraint maintenance requires MySQL 8.0.19 or later" :
                       "CHECK maintenance requires MySQL 8.0.16 or later", DiagnosticCode::UnsupportedVersion);
      const bool setEnforcement = eat("ALTER");
      if (!setEnforcement) expect("DROP");
      expect(generic ? "CONSTRAINT" : "CHECK");
      if (generic) action.kind = setEnforcement ? AlterKind::MySqlSetConstraintEnforcement : AlterKind::DropConstraint;
      else action.kind = setEnforcement ? AlterKind::MySqlSetCheckEnforcement : AlterKind::MySqlDropCheck;
      action.name = canon(namePart());
      if (setEnforcement) {
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"ENFORCED", "NOT ENFORCED"};
        const bool enforced = !eat("NOT");
        expect("ENFORCED");
        action.checkEnforced = enforced;
      }
    } else if (oracleTableMaintenance && at("MODIFY") &&
               (at("CONSTRAINT", 1) || (!damengTableMaintenance && (at("PRIMARY", 1) || at("UNIQUE", 1))))) {
      oracleModifyConstraint(d, action);
      if (!d.actions.empty() || at(","))
        fail("MODIFY CONSTRAINT must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if ((oracleTableMaintenance || postgresTableMaintenance) && at("RENAME") && at("CONSTRAINT", 1)) {
      take();
      take();
      action.kind = AlterKind::RenameConstraint;
      action.name = canon(namePart());
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
      expect("TO");
      action.newName = canon(namePart());
      if (!d.actions.empty() || at(","))
        fail("RENAME CONSTRAINT must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (sqlServerTableMaintenance &&
               (((at("CHECK") || at("NOCHECK")) && at("CONSTRAINT", 1)) ||
                (at("WITH") && (at("CHECK", 1) || at("NOCHECK", 1)) && !at("ADD", 2)))) {
      action.kind = AlterKind::TableConstraintMode;
      auto &mode = action.tableConstraintMode.emplace();
      if (eat("WITH")) {
        mode.validateExisting = eat("CHECK");
        if (!*mode.validateExisting) expect("NOCHECK");
      }
      mode.enabled = eat("CHECK");
      if (!mode.enabled) expect("NOCHECK");
      expect("CONSTRAINT");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ALL"};
      if (!eat("ALL")) do {
        syntaxNode();
        mode.names.push_back(canon(namePart()));
        if (at(".")) fail("ALTER TABLE constraint names must be unqualified");
      } while (eat(","));
      if (!d.actions.empty() || at(","))
        fail("ALTER TABLE constraint control must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (oracleTableMaintenance && (at("ENABLE") || at("DISABLE")) &&
               (at("CONSTRAINT", 1) || at("VALIDATE", 1) || at("NOVALIDATE", 1))) {
      action.kind = AlterKind::TableConstraintMode;
      auto &mode = action.tableConstraintMode.emplace();
      const bool dameng = context_.options.extension == SqlExtension::Dameng;
      mode.enabled = eat("ENABLE");
      if (!mode.enabled) expect("DISABLE");
      const auto validation = [&]() -> std::optional<bool> {
        if (eat("VALIDATE")) return true;
        if (eat("NOVALIDATE")) return false;
        return {};
      };
      if (!dameng) mode.validateExisting = validation();
      expect("CONSTRAINT");
      mode.names.push_back(canon(namePart()));
      if (dameng) {
        mode.validateExisting = validation();
        if (!mode.enabled && mode.validateExisting == true)
          fail("Dameng does not support disabling a constraint with VALIDATE", DiagnosticCode::InvalidQueryShape);
      }
      if (!mode.enabled && eat("CASCADE")) action.dropBehavior = DropBehavior::Cascade;
      else if (!mode.enabled && dameng && eat("RESTRICT")) action.dropBehavior = DropBehavior::Restrict;
      if (!d.actions.empty() || at(","))
        fail("ALTER TABLE constraint control must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (nativeMySql && (at("ENABLE") || at("DISABLE")) && at("KEYS", 1)) {
      action.kind = AlterKind::MySqlIndexKeysMode;
      action.mysqlIndexKeysEnabled = eat("ENABLE");
      if (!*action.mysqlIndexKeysEnabled) expect("DISABLE");
      expect("KEYS");
    } else if ((at("ENABLE") || at("DISABLE")) &&
               ((oracleTableMaintenance && (at("ALL", 1) || at("TRIGGER", 1))) ||
                (sqlServerTableMaintenance && at("TRIGGER", 1)))) {
      action.kind = AlterKind::TableTriggerMode;
      auto &mode = action.tableTriggerMode.emplace();
      mode.enabled = eat("ENABLE");
      if (!mode.enabled) expect("DISABLE");
      if (g.oracle) {
        expect("ALL");
        expect("TRIGGERS");
      } else {
        expect("TRIGGER");
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"ALL"};
        if (!eat("ALL")) do {
          syntaxNode();
          mode.names.push_back(canon(namePart()));
          if (at(".")) fail("ALTER TABLE trigger names must be unqualified");
        } while (eat(","));
      }
      if (!d.actions.empty() || at(","))
        fail("ALTER TABLE trigger control must be a separate statement", DiagnosticCode::InvalidQueryShape);
    } else if (g.mysql && !isOlapExtension(context_.options.extension) &&
               at("ADD") && (at("FULLTEXT", 1) || at("SPATIAL", 1))) {
      take();
      action.kind = AlterKind::AddIndex;
      action.index = tableIndex(d);
    } else if (at("ADD") && customInlineIndexAhead(1)) {
      take();
      action.kind = AlterKind::AddIndex;
      action.index = customInlineIndex(d);
      if (action.index->doris) action.ifNotExists = action.index->doris->ifNotExists;
    } else if (indexAlter && at("ADD") &&
        (at("INDEX", 1) || at("KEY", 1) || mysqlUniqueIndexAhead(1) ||
         (at("UNIQUE", 1) && (at("INDEX", 2) || at("KEY", 2))))) {
      take();
      action.kind = AlterKind::AddIndex;
      action.index = tableIndex(d, &action.ifNotExists);
    } else if ((indexAlter && (at("DROP") || at("RENAME") || at("ALTER")) &&
                (at("INDEX", 1) || at("KEY", 1))) ||
               (isOlapExtension(context_.options.extension) && at("DROP") && at("INDEX", 1))) {
      const bool rename = at("RENAME"), visibility = at("ALTER");
      take();
      if (visibility && !maria) expect("INDEX");
      else take();
      action.kind = visibility ? AlterKind::SetIndexVisibility :
                    rename ? AlterKind::RenameIndex : AlterKind::DropIndex;
      const bool guard = mysqlAlterIndexGuard(context_.dialect, action.kind) ||
          (isDorisGrammar(context_.options.extension) && action.kind == AlterKind::DropIndex);
      if (at("IF")) {
        if (!guard) fail("index IF EXISTS is unavailable for this ALTER TABLE action",
                         DiagnosticCode::UnsupportedSyntax);
        take();
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"EXISTS"};
        expect("EXISTS");
        action.ifExists = true;
      }
      if (completionNameAhead()) {
        noteTableColumn(targetName);
        nameCompletionProbe_->kind = NameCompletionKind::MySqlAlterIndexName;
        if (guard && !action.ifExists) nameCompletionProbe_->keywords = {"IF EXISTS"};
      }
      action.name = canon(namePart());
      if (rename) {
        if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
        expect("TO");
        action.newName = canon(namePart());
      }
      if (visibility) action.indexVisibility = mysqlIndexVisibility(true);
    } else if (isDorisGrammar(context_.options.extension) && at("ORDER")) {
      action.kind = AlterKind::DorisColumnOrder;
    } else if (eat("ADD")) {
      const bool columnKeyword = eat("COLUMN");
      if (eat("IF")) {
        if (!g.postgres && !maria && !g.h2 && !damengTableMaintenance && !(g.tidb && columnKeyword))
          fail("ADD COLUMN IF NOT EXISTS is unavailable here in this dialect");
        expect("NOT");
        expect("EXISTS");
        action.ifNotExists = true;
      }
      if (eat("(")) {
        if (action.ifNotExists && !damengTableMaintenance)
          fail("guarded grouped ADD columns are not implemented",
               DiagnosticCode::UnsupportedSyntax);
        if (!g.oracle && !g.mysql)
          fail("grouped ADD columns are unavailable in this dialect");
        const auto groupStart = d.actions.size();
        do {
          syntaxNode();
          BasicAlterAction<std::string, std::vector<std::string>> grouped;
          grouped.origin.begin = current().range.begin;
          CstSpanGuard groupedGuard(*this, cst::SyntaxKind::AlterAction, grouped.origin.begin);
          grouped.ifNotExists = action.ifNotExists;
          if (constraintStart()) {
            if (isDorisGrammar(context_.options.extension)) fail("Doris grouped ADD accepts only column definitions");
            if (grouped.ifNotExists) fail("guarded ADD only accepts column definitions");
            grouped.kind = AlterKind::AddConstraint;
            grouped.constraint = constraintSpec();
          } else {
            grouped.kind = AlterKind::AddColumn;
            grouped.column = columnSpec();
          }
          grouped.origin.end = previous().range.end;
          d.actions.push_back(std::move(grouped));
        } while (eat(","));
        expect(")");
        if (isDorisGrammar(context_.options.extension)) {
          auto &first = d.actions[groupStart];
          dorisColumnChange(targetName, first, SourceRange{first.origin.begin, d.actions.back().origin.end});
          // One shared suffix for the group, even for large PROPERTIES lists.
          for (auto i = groupStart + 1; i < d.actions.size(); ++i) d.actions[i].dorisChange = first.dorisChange;
        }
        continue;
      }
      if (constraintStart()) {
        if (action.ifNotExists)
          fail("ADD COLUMN IF NOT EXISTS requires a column declaration");
        action.kind = AlterKind::AddConstraint;
        action.constraint = constraintSpec();
        if (postgresTableMaintenance && at("NOT") && at("VALID", 1)) {
          CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
          const auto kind = action.constraint->kind;
          if (kind != ConstraintKind::Check && kind != ConstraintKind::ForeignKey)
            fail("NOT VALID requires a CHECK or FOREIGN KEY constraint", DiagnosticCode::InvalidQueryShape);
          if (!context_.options.postgresAtLeast(9))
            fail("NOT VALID requires PostgreSQL 9 or later", DiagnosticCode::UnsupportedVersion);
          const auto begin = take().range.begin;
          expect("VALID");
          action.postgresNotValid = SourceRange{begin, previous().range.end};
        }
      } else {
        action.kind = AlterKind::AddColumn;
        action.column = columnSpec(false, foreignTable);
      }
    } else if (eat("DROP")) {
      if (eat("CONSTRAINT")) {
        action.kind = AlterKind::DropConstraint;
        if ((postgresTableMaintenance || maria || context_.options.extension == SqlExtension::AuroraDsql || context_.options.extension == SqlExtension::BigQuery) && eat("IF")) {
          expect("EXISTS");
          action.ifExists = true;
        }
        action.name = canon(namePart());
      } else if (at("PRIMARY") || ((nativeMySql || maria || dialectParserTraits(context_.dialect).hasSnowflakeParserRules) && at("FOREIGN")) ||
                 (oracleTableMaintenance && context_.options.extension == SqlExtension::None && at("UNIQUE"))) {
        action.kind = AlterKind::DropConstraint;
        auto &key = action.constraint.emplace();
        if (eat("PRIMARY")) {
          if (!g.mysql && !oracleTableMaintenance && !dialectParserTraits(context_.dialect).hasSnowflakeParserRules &&
              context_.options.extension != SqlExtension::BigQuery)
            fail("DROP PRIMARY KEY is unavailable in this dialect");
          expect("KEY");
          key.kind = ConstraintKind::PrimaryKey;
          if (context_.options.extension == SqlExtension::BigQuery && eat("IF")) {
            expect("EXISTS");
            action.ifExists = true;
          }
          if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)(eat("CASCADE") || eat("RESTRICT"));
        } else if (eat("FOREIGN")) {
          expect("KEY");
          key.kind = ConstraintKind::ForeignKey;
          if (maria && eat("IF")) {
            expect("EXISTS");
            action.ifExists = true;
          }
          action.name = canon(namePart());
          if (dialectParserTraits(context_.dialect).hasSnowflakeParserRules) (void)(eat("CASCADE") || eat("RESTRICT"));
        } else {
          expect("UNIQUE");
          key.kind = ConstraintKind::Unique;
          std::vector<NamePart> ucols;
          columnList(ucols);
          for (const auto &p : ucols) { key.columns.push_back(canon(p)); key.columnOrigins.push_back(p.range); }
        }
      } else if (lexerDialectTraits(context_.dialect).isSparkSql && eat("COLUMNS")) {
        const bool dropIfExists = eat("IF") && (expect("EXISTS"), true);
        const bool paren = eat("(");
        bool first = true;
        do {
          BasicAlterAction<std::string, std::vector<std::string>> dropCol;
          CstSpanGuard dropColGuard(*this, cst::SyntaxKind::AlterAction, current().range.begin);
          dropCol.kind = AlterKind::DropColumn;
          dropCol.ifExists = dropIfExists;
          auto col = namePart();
          while (eat(".")) col = namePart();
          dropCol.name = canon(col);
          if (first) { action = std::move(dropCol); first = false; }
          else d.actions.push_back(std::move(dropCol));
        } while (eat(","));
        if (paren) expect(")");
      } else {
        eat("COLUMN");
        action.kind = AlterKind::DropColumn;
        if (eat("IF")) {
          expect("EXISTS");
          if (!g.postgres && !g.sqlserver && !maria && !g.tidb && !g.h2 && !damengTableMaintenance &&
              context_.options.extension != SqlExtension::DatabricksSql &&
              !(syn.isTrino && context_.options.extension != SqlExtension::PrestoSql))
            fail("DROP COLUMN IF EXISTS is unavailable in this dialect");
          action.ifExists = true;
        }
        if (isDorisGrammar(context_.options.extension)) noteTableColumn(targetName);
        action.name = canon(namePart());
      }
    } else if (eat("RENAME")) {
      if (g.sqlserver)
        fail("SQL Server uses sp_rename rather than ALTER TABLE RENAME",
             DiagnosticCode::UnsupportedSyntax);
      if (eat("COLUMN") || ((g.postgres || g.sqlite || lexerDialectTraits(context_.dialect).isFlink) && !at("TO"))) {
        action.kind = AlterKind::RenameColumn;
        if (syn.isTrino && context_.options.extension != SqlExtension::PrestoSql && eat("IF")) {
          expect("EXISTS");
          action.ifExists = true;
        }
        auto oldCol = namePart();
        if (lexerDialectTraits(context_.dialect).isSparkSql || lexerDialectTraits(context_.dialect).isFlink) while (eat(".")) oldCol = namePart();
        action.name = canon(oldCol);
        expect("TO");
        auto newCol = namePart();
        if (lexerDialectTraits(context_.dialect).isFlink) while (eat(".")) newCol = namePart();
        action.newName = canon(newCol);
      } else {
        action.kind = AlterKind::RenameTable;
        if (g.mysql) {
          if (!eat("TO")) eat("AS");
          auto target = referencedName(NameCompletionKind::Table);
          if (target.size() > 2) fail("ALTER TABLE RENAME accepts at most [database.]table");
          action.newName = canon(target.back());
        } else {
          expect("TO");
          action.newName = canon(namePart());
        }
      }
    } else if (eat("MODIFY")) {
      if (oracleTableMaintenance && completionNameAhead()) {
        auto &choices = nameCompletionProbe_->keywords;
        choices.emplace_back("CONSTRAINT");
        if (!damengTableMaintenance) choices.insert(choices.end(), {"PRIMARY KEY", "UNIQUE"});
      }
      if (!g.mysql && !g.oracle)
        fail("MODIFY COLUMN is unavailable in this dialect");
      eat("COLUMN");
      action.kind = AlterKind::ModifyColumn;
      action.ifExists = mysqlColumnReplacementGuard();
      if (eat("(")) {
        if (!g.oracle)
          fail("grouped MODIFY is Oracle-specific in this baseline");
        do {
          syntaxNode();
          BasicAlterAction<std::string, std::vector<std::string>> grouped;
          grouped.kind = AlterKind::ModifyColumn;
          grouped.origin.begin = current().range.begin;
          CstSpanGuard groupedGuard(*this, cst::SyntaxKind::AlterAction, grouped.origin.begin);
          grouped.column = columnSpec(true);
          grouped.origin.end = previous().range.end;
          d.actions.push_back(std::move(grouped));
        } while (eat(","));
        expect(")");
        continue;
      }
      if (isDorisGrammar(context_.options.extension) ||
          hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlColumnPlacement)) noteTableColumn(targetName);
      action.column = columnSpec(g.oracle);
    } else if (eat("CHANGE")) {
      if (!g.mysql)
        fail("CHANGE COLUMN is MySQL-specific");
      eat("COLUMN");
      action.kind = AlterKind::ChangeColumn;
      action.ifExists = mysqlColumnReplacementGuard();
      if (hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlColumnPlacement)) noteTableColumn(targetName);
      action.name = canon(namePart());
      action.column = columnSpec();
    } else if (eat("ALTER")) {
      eat("COLUMN");
      if (g.h2 && eat("IF")) {
        expect("EXISTS");
        action.ifExists = true;
      }
      if (foreignTable || damengTableMaintenance || g.h2 || hsql ||
          (g.mysql && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::InvisibleColumns)))
        noteTableColumn(targetName);
      action.name = canon(namePart());
      if (foreignTable && completionNameAhead()) nameCompletionProbe_->keywords = {"OPTIONS", "TYPE", "SET", "DROP"};
      if (foreignTable && at("OPTIONS")) {
        action.kind = AlterKind::PostgresForeignOptions;
        action.postgresForeignOptions = postgresForeignOptions(true);
      } else if (g.sqlserver) {
        action.kind = AlterKind::AlterType;
        action.type = typeSpec();
        if (g.postgres && eat("COLLATE")) (void)collationName();
        if (eat("COLLATE")) (void)collationName();
        for (;;) {
          if (eat("SPARSE") || eat("FILESTREAM") || eat("HIDDEN")) continue;
          if (eat("MASKED")) {
            expect("WITH");
            expect("(");
            int depth = 1;
            while (depth > 0 && current().kind != TokenKind::End) {
              if (at("(")) ++depth;
              else if (at(")")) { if (--depth == 0) break; }
              take();
            }
            expect(")");
            continue;
          }
          if (eat("NOT")) {
            expect("NULL");
            action.nullable = false;
            continue;
          }
          if (eat("NULL")) {
            action.nullable = true;
            continue;
          }
          break;
        }
        if (at("WITH") && at("(", 1)) {
          take();
          expect("(");
          int depth = 1;
          while (depth > 0 && current().kind != TokenKind::End) {
            if (at("(")) ++depth;
            else if (at(")")) { if (--depth == 0) break; }
            take();
          }
          expect(")");
        }
      } else if (at("TYPE") || ((g.postgres || g.h2 || hsql || syn.isTrino) && at("SET") && at("DATA", 1))) {
        if (hsql && at("TYPE")) fail("HyperSQL uses SET DATA TYPE to change a column type");
        if (!g.postgres && !g.h2 && !hsql && !syn.isTrino)
          fail("ALTER COLUMN TYPE is unavailable in this dialect");
        if (eat("SET"))
          expect("DATA");
        expect("TYPE");
        action.kind = AlterKind::AlterType;
        action.type = typeSpec();
        if (g.postgres && eat("COLLATE")) (void)collationName();
        if (eat("USING")) {
          if (hsql) fail("HyperSQL SET DATA TYPE does not accept USING");
          action.value = expression();
        }
      } else if ((g.h2 || hsql || damengTableMaintenance) && eat("RENAME")) {
        action.kind = AlterKind::RenameColumn;
        expect("TO");
        action.newName = canon(namePart());
      } else if (eat("SET")) {
        const bool setVisibility = g.mysql && !syn.isMariaDb;
        if (setVisibility && completionNameAhead() &&
            featureStatus(context_.dialect, context_.options, SqlFeature::InvisibleColumns) == FeatureStatus::Available)
          nameCompletionProbe_->columnVisibility = true;
        if (damengTableMaintenance && completionNameAhead())
          nameCompletionProbe_->keywords = {"DEFAULT", "DEFAULT ON NULL", "NULL", "NOT NULL", "VISIBLE", "NOT VISIBLE"};
        if (alterColumnTypeOption(action)) {
          // The dialect has recorded its native ALTER COLUMN SET option.
        } else if (g.postgres && eat("STATISTICS")) {
          action.kind = AlterKind::SetDefault;
          (void)eat("-");
          (void)expression(100);
        } else if (damengTableMaintenance && (at("VISIBLE") || (at("NOT") && at("VISIBLE", 1)))) {
          const auto begin = current().range.begin;
          const bool visible = !eat("NOT");
          expect("VISIBLE");
          action.kind = AlterKind::SetColumnVisibility;
          action.columnVisibility = ColumnVisibility{visible, {begin, previous().range.end}};
        } else if (setVisibility && (at("VISIBLE") || at("INVISIBLE"))) {
          action.kind = AlterKind::SetColumnVisibility;
          action.columnVisibility = columnVisibility();
        } else if (eat("DEFAULT")) {
          action.kind = AlterKind::SetDefault;
          if (damengTableMaintenance && completionNameAhead())
            nameCompletionProbe_->keywords = {"ON NULL"};
          if (damengTableMaintenance && eat("ON")) {
            expect("NULL");
            action.defaultOnNull = true;
          }
          action.defaultParenthesized = (syn.isExactMySql || g.tidb) && eat("(");
          action.value = expression();
          if (action.defaultParenthesized) expect(")");
          if (g.tidb && !action.defaultParenthesized) {
            const auto &value=astExpr(action.value);
            const bool literal=value.kind==ExprKind::Number || value.kind==ExprKind::String ||
              value.kind==ExprKind::Null || value.kind==ExprKind::Boolean;
            const bool signedNumber=value.kind==ExprKind::Unary && value.operands.size()==1 &&
              (value.value=="+" || value.value=="-") && astExpr(value.operands.front()).kind==ExprKind::Number;
            if (!literal && !signedNumber)
              fail("TiDB ALTER COLUMN DEFAULT expressions require parentheses");
          }
        } else if (eat("EXPRESSION")) {
          const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresSetGenerationExpression);
          if (status == FeatureStatus::Unavailable)
            fail("SET EXPRESSION requires native PostgreSQL syntax", DiagnosticCode::UnsupportedSyntax);
          if (status == FeatureStatus::RequiresNewerVersion)
            fail("SET EXPRESSION requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
          action.kind = AlterKind::SetGenerationExpression;
          expect("AS");
          expect("(");
          action.value = expression();
          requireScalar(action.value);
          expect(")");
        } else if ((g.h2 || damengTableMaintenance) && eat("NULL")) {
          action.kind = AlterKind::DropNotNull;
        } else {
          expect("NOT");
          expect("NULL");
          if (!g.postgres && !g.h2 && !hsql && !damengTableMaintenance && !syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isDb2)
            fail("SET NOT NULL is unavailable in this dialect");
          action.kind = AlterKind::SetNotNull;
        }
      } else if (eat("DROP")) {
        if (eat("DEFAULT"))
          action.kind = AlterKind::DropDefault;
        else if (eat("EXPRESSION")) {
          const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresDropGenerationExpression);
          if (status == FeatureStatus::Unavailable && !g.h2)
            fail("DROP EXPRESSION is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
          if (status == FeatureStatus::RequiresNewerVersion)
            fail("DROP EXPRESSION requires PostgreSQL 13 or later", DiagnosticCode::UnsupportedVersion);
          action.kind = AlterKind::DropGenerationExpression;
          if (eat("IF")) {
            expect("EXISTS");
            action.ifExists = true;
          }
        } else {
          expect("NOT");
          expect("NULL");
          if (!g.postgres && !g.h2 && !hsql && !syntaxDialectTraits(DialectProfile{context_.dialect, context_.options.extension}).isDb2)
            fail("DROP NOT NULL is unavailable in this dialect");
          action.kind = AlterKind::DropNotNull;
        }
      } else if (g.h2 && typeNameToken()) {
        action.kind = AlterKind::AlterType;
        action.type = typeSpec();
        if (g.postgres && eat("COLLATE")) (void)collationName();
      } else
        fail("expected ALTER COLUMN action");
    } else
      fail("unsupported ALTER TABLE action", DiagnosticCode::UnsupportedSyntax);
    if (isDorisGrammar(context_.options.extension))
      dorisColumnChange(targetName, action);
    else if (g.mysql)
      mysqlColumnPlacement(targetName, action);
    if (foreignTable) {
      switch (action.kind) {
      case AlterKind::AddColumn:
        if (action.column->identity != IdentityKind::None ||
            std::any_of(action.column->constraints.begin(), action.column->constraints.end(),
                        [](const auto &constraint) { return constraint.kind != ConstraintKind::Check; }))
          fail("this column constraint cannot be added to a PostgreSQL foreign table", DiagnosticCode::InvalidQueryShape);
        break;
      case AlterKind::AddConstraint:
        if (action.constraint->kind != ConstraintKind::Check)
          fail("only CHECK is modeled for adding a foreign table constraint", DiagnosticCode::UnsupportedSyntax);
        break;
      case AlterKind::AlterType:
        if (action.value) fail("ALTER FOREIGN TABLE type changes do not accept USING");
        break;
      case AlterKind::RenameColumn:
      case AlterKind::RenameTable:
        if (!d.actions.empty() || at(",")) fail("foreign table rename must be a separate statement");
        break;
      case AlterKind::DropColumn:
      case AlterKind::SetDefault:
      case AlterKind::DropDefault:
      case AlterKind::SetNotNull:
      case AlterKind::DropNotNull:
      case AlterKind::DropConstraint:
      case AlterKind::ValidateConstraint:
      case AlterKind::PostgresTriggerMode:
      case AlterKind::PostgresForeignOptions: break;
      default: fail("ALTER action is not supported for PostgreSQL foreign tables", DiagnosticCode::UnsupportedSyntax);
      }
    }
    if (oracleTableMaintenance && action.kind == AlterKind::DropConstraint) {
      const bool dameng = context_.options.extension == SqlExtension::Dameng;
      if (eat("CASCADE")) action.dropBehavior = DropBehavior::Cascade;
      else if (at("RESTRICT")) {
        if (!dameng) fail("Oracle DROP CONSTRAINT does not accept RESTRICT");
        take();
        action.dropBehavior = DropBehavior::Restrict;
      }
      const bool hasIndexDisposition = at("KEEP") || (at("DROP") && at("INDEX", 1));
      if (hasIndexDisposition && (!dameng || action.name)) {
        if (action.dropBehavior == DropBehavior::Restrict)
          fail("RESTRICT cannot be combined with an index disposition", DiagnosticCode::InvalidQueryShape);
        action.constraintIndexDrop = eat("KEEP") ? ConstraintIndexDrop::Keep : ConstraintIndexDrop::Drop;
        if (action.constraintIndexDrop == ConstraintIndexDrop::Drop) expect("DROP");
        expect("INDEX");
      }
      if (!dameng && at("ONLINE")) {
        if (!context_.options.oracleAtLeast(12))
          fail("online constraint drops require Oracle Database 12c or later", DiagnosticCode::UnsupportedVersion);
        if (!d.actions.empty() || at(",", 1) || at("DROP", 1))
          fail("an online constraint drop must be a separate statement", DiagnosticCode::InvalidQueryShape);
        take();
        action.oracleConstraintDropOnline = true;
      }
    } else if (eat("CASCADE")) {
      if (!(g.postgres && (action.kind == AlterKind::DropColumn || action.kind == AlterKind::DropConstraint)) &&
          !((damengTableMaintenance || g.mysql) && action.kind == AlterKind::DropColumn))
        fail("CASCADE is unavailable for this ALTER action");
      action.dropBehavior = DropBehavior::Cascade;
    } else if (eat("RESTRICT")) {
      if (!(g.postgres && (action.kind == AlterKind::DropColumn || action.kind == AlterKind::DropConstraint)) &&
          !((damengTableMaintenance || g.mysql) && action.kind == AlterKind::DropColumn))
        fail("RESTRICT is unavailable for this ALTER action");
      action.dropBehavior = DropBehavior::Restrict;
    }
    action.origin.end = previous().range.end;
    d.actions.push_back(std::move(action));
    if (g.h2 && at(",")) fail("H2 ALTER TABLE requires separate statements for multiple actions");
  } while (eat(","));
  mysqlPartitionAlter(d);
}
} // namespace quesail::sql::compiler
