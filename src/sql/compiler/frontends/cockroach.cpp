#include "../cockroach_hints.hpp"
#include "../cockroach_index.hpp"
#include "../dialect_ast_parser.hpp"
#include <algorithm>
#include <charconv>
#include <set>
#include "frontends_postgres.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
namespace {
std::optional<std::uint32_t> bucketCount(const Token &token) {
  if (token.kind != TokenKind::Number) return {};
  std::uint32_t count = 0;
  const auto end = token.value.data() + token.value.size();
  const auto parsed = std::from_chars(token.value.data(), end, count);
  if (parsed.ec != std::errc{} || parsed.ptr != end || count < 2) return {};
  return count;
}
} // namespace

void CockroachParser::namedTableReference(TableSource &source, bool allowWildcard, NameCompletionKind role) {
  Parser::defaultNamedTableReference(source, allowWildcard, role);
  // DML uses table_name_opt_idx, before the optional descendant marker.
  // Row sources attach flags to the whole relation expression instead.
  if (role == NameCompletionKind::Relation) indexFlags(source);
}

void CockroachParser::tableRevision(TableSource &source, bool rowSource) {
  if (rowSource) indexFlags(source);
}

void CockroachParser::indexFlags(TableSource &source) {
  if (!eat("@")) return;
  using H = CockroachHintKind;
  auto flags = std::make_shared<BasicCockroachTableHints<NamePart>>();
  flags->origin = previous().range;
  flags->shorthand = !eat("{");
  CockroachHintState state;
  std::set<std::string> zigzagNames;
  std::set<std::uint32_t> zigzagIds;
  SourceRange direction{};
  do {
    syntaxNode();
    BasicCockroachTableHint<NamePart> hint;
    hint.origin = current().range;
    if (!flags->shorthand) {
      if (completionNameAhead()) {
        nameCompletionProbe_->keywordPunctuation = true;
        auto &words = nameCompletionProbe_->keywords;
        for (std::size_t i = 0; i < cockroachHintNames.size(); ++i) {
          const auto kind = static_cast<H>(i);
          if (state.permits(kind, kind == H::ForceIndex || kind == H::ForceZigzag))
            words.emplace_back(cockroachHintNames[i]);
        }
      }
      if (current().kind != TokenKind::Word) fail("需要 CockroachDB 索引提示参数");
      const auto kind = cockroachHintKind(asciiUpper(current().value));
      if (!kind) fail("无法识别的 CockroachDB 索引提示参数");
      hint.kind = *kind;
      take();
      if (hint.kind == H::ForceIndex) expect("=");
    }
    const bool withIndex = hint.kind == H::ForceIndex || (hint.kind == H::ForceZigzag && eat("="));
    if (!state.accept(hint.kind, withIndex))
      context_.report(DiagnosticCode::InvalidQueryShape, hint.origin, "索引提示重复或与其他参数冲突");
    if (hint.kind == H::Asc || hint.kind == H::Desc) direction = hint.origin;
    if (withIndex) {
      hint.indexOrigin = current().range;
      if (eat("[")) {
        std::uint32_t id = 0;
        const auto &token = current();
        if (token.kind != TokenKind::Number) fail("索引编号必须是正整数");
        const auto end = token.value.data() + token.value.size();
        const auto parsed = std::from_chars(token.value.data(), end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || id == 0) fail("索引编号必须是有效的正整数");
        take();
        expect("]");
        hint.indexOrigin.end = previous().range.end;
        hint.index = id;
        if (hint.kind == H::ForceZigzag && !zigzagIds.insert(id).second)
          context_.report(DiagnosticCode::InvalidQueryShape, hint.indexOrigin, "FORCE_ZIGZAG 索引编号重复");
      } else {
        if (completionNameAhead()) {
          noteTableColumn(source);
          auto &site = *nameCompletionProbe_;
          site.kind = NameCompletionKind::PostgresTableIndexName;
          site.cockroachIndexShorthand = flags->shorthand;
          site.cockroachExcludedIndexes.assign(zigzagNames.begin(), zigzagNames.end());
        }
        const auto name = namePart(true);
        hint.index = name;
        if (hint.kind == H::ForceZigzag) {
          const auto value = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
          if (!zigzagNames.insert(value).second)
            context_.report(DiagnosticCode::InvalidQueryShape, hint.indexOrigin, "FORCE_ZIGZAG 索引名重复");
        }
      }
    }
    hint.origin.end = previous().range.end;
    flags->items.push_back(std::move(hint));
  } while (!flags->shorthand && eat(","));
  if (!flags->shorthand) expect("}");
  if (!state.complete())
    context_.report(DiagnosticCode::InvalidQueryShape, direction, "索引方向 ASC 或 DESC 必须与 FORCE_INDEX 一起使用");
  flags->origin.end = previous().range.end;
  source.cockroachHints = std::move(flags);
}

void CockroachParser::indexStorage(DdlSyntax &ddl, CockroachIndexSyntax &index) {
  const auto canonical = [&](const NamePart &part) {
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
  };
  const auto buckets = [&] {
    if (index.bucketCount) fail("BUCKET_COUNT 不能重复指定", DiagnosticCode::InvalidQueryShape);
    index.bucketCount = bucketCount(current());
    if (!index.bucketCount) fail("BUCKET_COUNT 需要不小于 2 的整数");
    index.bucketOrigin = take().range;
  };
  if (eat("USING")) {
    index.hashOrigin = previous().range;
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"HASH"};
    expect("HASH");
    index.hashOrigin.end = previous().range.end;
    index.hashSharded = true;
    // Older spelling precedes the storing list, unlike parenthesized storage options.
    if (at("WITH") && at("BUCKET_COUNT", 1)) {
      take();
      take();
      expect("=");
      buckets();
      index.legacyBucketCount = true;
    }
  }
  if (eat("STORING")) index.stored = CockroachStoredColumns::Storing;
  else if (eat("COVERING")) index.stored = CockroachStoredColumns::Covering;
  else if (eat("INCLUDE")) index.stored = CockroachStoredColumns::Include;
  if (index.stored != CockroachStoredColumns::None) {
    columnList(ddl.includeColumns);
    if (at("STORING") || at("COVERING") || at("INCLUDE"))
      fail("duplicate stored column clause");
  }
  if (!eat("WITH")) return;
  expect("(");
  std::set<std::string> names;
  do {
    syntaxNode();
    if (completionNameAhead() && index.hashSharded) {
      auto &choices = nameCompletionProbe_->postgresIndexChoices;
      if (!index.bucketCount) choices.emplace_back("bucket_count");
      if (index.shardColumns.empty()) choices.emplace_back("shard_columns");
    }
    const auto name = current().kind == TokenKind::Identifier ? current().value :
                      canonicalIdentifier(context_.dialect, current().value, false);
    if (!names.insert(name).second) fail("索引存储参数重复", DiagnosticCode::InvalidQueryShape);
    if (name == "bucket_count" || name == "shard_columns") {
      if (!index.hashSharded) fail("分片参数需要 USING HASH", DiagnosticCode::InvalidQueryShape);
      namePart(true);
      expect("=");
      if (name == "bucket_count") {
        buckets();
      } else {
        expect("(");
        do {
          syntaxNode();
          if (completionNameAhead()) {
            auto &choices = nameCompletionProbe_->cockroachShardColumns.emplace();
            const auto next = index.shardColumns.size();
            if (next < ddl.keys.size()) {
              const auto &key = context_.ast.expression(ddl.keys[next].expression);
              if (key.kind == ExprKind::Name && key.name.size() == 1)
                choices.push_back(canonical(key.name.front()));
            }
          }
          const auto column = namePart();
          index.shardColumns.push_back(canonical(column));
          index.shardOrigins.push_back(column.range);
        } while (eat(","));
        expect(")");
      }
    } else {
      auto option = postgresIndexOption(true);
      if (option.name.size() != 1 || option.argument.kind == TokenKind::End)
        fail("索引存储参数需要名称和值");
      ddl.postgresIndexStorage.push_back(std::move(option));
    }
  } while (eat(","));
  expect(")");
}

bool CockroachParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  if (ddl.orReplace || ddl.temporary || ddl.unlogged || ddl.globalTemporary)
    fail("CockroachDB CREATE INDEX 不接受替换、临时或无日志修饰符");
  auto index = std::make_shared<CockroachIndexSyntax>();
  if (ddl.cockroachIndex) *index = *ddl.cockroachIndex;
  else index->origin = previous().range;
  expect("ON");
  ddl.indexedTable = referencedName(NameCompletionKind::IndexRelation);
  auto kind = index->prefix;
  if (at("USING")) {
    if (kind != CockroachIndexPrefix::Ordinary)
      fail("已指定 INVERTED 或 VECTOR，不能再指定索引访问方法");
    take();
    if (completionNameAhead()) nameCompletionProbe_->postgresIndexChoices = {"btree", "gin", "gist", "cspann", "hnsw"};
    const auto part = namePart();
    const auto method = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
    kind = cockroachIndexKind(kind, method);
    if (kind == CockroachIndexPrefix::Ordinary && method != "btree")
      context_.report(DiagnosticCode::UnsupportedSyntax, part.range,
                      method == "hash" ? "CockroachDB 的 USING HASH 应放在索引键列表之后" : "CockroachDB 不支持该索引访问方法");
    ddl.indexMethod.push_back(part);
  }
  expect("(");
  do {
    syntaxNode();
    StandaloneIndexElement<QualifiedName> key;
    key.expression = postgresIndexExpression();
    requireScalar(key.expression);
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->postgresIndexChoices;
      if (kind == CockroachIndexPrefix::Vector)
        choices = {"vector_l2_ops", "vector_ip_ops", "vector_cosine_ops"};
      else if (kind == CockroachIndexPrefix::Inverted)
        choices = {"gin_trgm_ops", "gist_trgm_ops", "array_ops", "jsonb_ops"};
    }
    if (!at("ASC") && !at("DESC") && !at("NULLS") &&
        (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier))
      key.operatorClass.push_back(namePart());
    key.descending = eat("DESC");
    if (!key.descending) eat("ASC");
    if (eat("NULLS")) {
      if (eat("FIRST")) key.nulls = "FIRST";
      else { expect("LAST"); key.nulls = "LAST"; }
      if ((key.nulls == "FIRST") == key.descending)
        context_.report(DiagnosticCode::UnsupportedSyntax, previous().range,
                        "CockroachDB 索引只支持升序 NULLS FIRST 或降序 NULLS LAST");
    }
    ddl.keys.push_back(std::move(key));
  } while (eat(","));
  expect(")");
  indexStorage(ddl, *index);
  if (eat("WHERE")) {
    ddl.predicate = expression();
    requireScalar(ddl.predicate);
  }
  indexVisibility(*index);
  index->origin.end = previous().range.end;
  if (index->prefix != CockroachIndexPrefix::Ordinary || index->hashSharded || ddl.postgresIndexConcurrently ||
      index->visibility != CockroachVisibility::Default || index->stored != CockroachStoredColumns::None ||
      !ddl.indexMethod.empty() || !ddl.postgresIndexStorage.empty())
    ddl.cockroachIndex = std::move(index);
  return true;
}

void CockroachParser::indexVisibility(CockroachIndexSyntax &index) {
  if (at("NOT") || at("VISIBLE") || at("INVISIBLE") || at("VISIBILITY")) {
    index.visibilityOrigin = current().range;
    if (eat("NOT")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"VISIBLE"};
      expect("VISIBLE");
      index.visibility = CockroachVisibility::NotVisible;
    } else if (eat("VISIBLE")) index.visibility = CockroachVisibility::Visible;
    else if (eat("INVISIBLE")) index.visibility = CockroachVisibility::Invisible;
    else {
      expect("VISIBILITY");
      if (current().kind != TokenKind::Number || !cockroachVisibilityFraction(current().value))
        fail("VISIBILITY 需要 0.0 到 1.0 之间的浮点常量");
      index.fraction = take().value;
      index.visibility = CockroachVisibility::Fraction;
    }
    index.visibilityOrigin.end = previous().range.end;
  }
}

// In db.schema.table@index the left side identifies a table, not a schema.
// Keep ordinary qualified index names in the shared DDL name slots.
void CockroachParser::indexTarget(QualifiedName &name, DdlSyntax &ddl, CockroachIndexSyntax &index) {
  if (name.empty() || name.size() > 3) fail("索引或表名最多允许三级限定");
  auto &target = index.targets.emplace_back();
  target.origin.begin = name.front().range.begin;
  if (eat("@")) {
    if (completionNameAhead()) {
      noteTableColumn(name);
      nameCompletionProbe_->kind = NameCompletionKind::PostgresTableIndexName;
    }
    for (const auto &part : name)
      target.owner.push_back(canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
    if (index.targets.size() == 1) ddl.indexedTable = std::move(name);
    name = {namePart(true)};
  }
  if (index.targets.size() > 1) ddl.indexedTable.clear();
  target.origin.end = name.back().range.end;
}

bool CockroachParser::dropDialectDdl(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  if (ddl.temporary) fail("DROP INDEX 不支持 TEMPORARY");
  auto index = std::make_shared<CockroachIndexSyntax>();
  index->origin = previous().range;
  ddl.postgresIndexConcurrently = eat("CONCURRENTLY");
  ifExists(ddl);
  do {
    syntaxNode();
    auto name = qualifiedName();
    indexTarget(name, ddl, *index);
    ddl.names.push_back(std::move(name));
  } while (eat(","));
  ddl.name = ddl.names.front();
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"CASCADE", "RESTRICT"};
  if (eat("CASCADE")) ddl.dropBehavior = DropBehavior::Cascade;
  else if (eat("RESTRICT")) ddl.dropBehavior = DropBehavior::Restrict;
  index->origin.end = previous().range.end;
  ddl.cockroachIndex = std::move(index);
  return true;
}

void CockroachParser::commentDialectTarget(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return;
  auto index = std::make_shared<CockroachIndexSyntax>();
  indexTarget(ddl.name, ddl, *index);
  index->origin = index->targets.front().origin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"IS"};
  ddl.cockroachIndex = std::move(index);
}

bool CockroachParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  auto index = std::make_shared<CockroachIndexSyntax>();
  index->origin = ddl.name.front().range;
  indexTarget(ddl.name, ddl, *index);
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"RENAME TO", "VISIBLE", "NOT VISIBLE", "INVISIBLE", "VISIBILITY"};
  if (eat("RENAME")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
    expect("TO");
    const auto part = namePart(true);
    index->renameTo = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
    index->renameOrigin = part.range;
  } else {
    indexVisibility(*index);
    if (index->visibility == CockroachVisibility::Default)
      fail("当前支持 ALTER INDEX 修改名称或可见性", DiagnosticCode::UnsupportedSyntax);
  }
  index->origin.end = previous().range.end;
  ddl.cockroachIndex = std::move(index);
  return true;
}

void validateCockroachIndex(Compilation &c, const ModelStatement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl ||
      statement.ddl->object != ObjectKind::Index) return;
  const auto &ddl = *statement.ddl;
  const auto &index = ddl.cockroachIndex;
  const auto kind = cockroachIndexKind(ddl);
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (kind != CockroachIndexPrefix::Ordinary) {
    if (ddl.unique) report(statement.origin, "倒排索引和向量索引不支持 UNIQUE");
    if (index && index->hashSharded) report(index->hashOrigin, "倒排索引和向量索引不支持 USING HASH");
    if (!ddl.includeColumns.empty()) report(statement.origin, "倒排索引和向量索引不能附加存储列");
  }
  if (index && index->shardColumns.size() > ddl.keys.size())
    report(index->shardOrigins.at(ddl.keys.size()), "分片列数量超过了索引键数量");

  std::set<std::string> names;
  for (std::size_t i = 0; i < ddl.keys.size(); ++i) {
    checkStop(c);
    const auto &key = ddl.keys[i];
    const auto &expr = statement.expressions.at(key.expression);
    const bool simple = expr.kind == ExprKind::Name && expr.name.size() == 1;
    if (simple && !names.insert(expr.name.front()).second)
      report(expr.origin, "索引键列重复：" + expr.name.front());
    if (index && i < index->shardColumns.size() && (!simple || index->shardColumns[i] != expr.name.front()))
      report(index->shardOrigins.at(i), "SHARD_COLUMNS 必须按顺序匹配索引键前缀");
    if (kind == CockroachIndexPrefix::Ordinary || i + 1 != ddl.keys.size()) {
      if (!key.operatorClass.empty()) report(expr.origin, "只有倒排索引或向量索引的最后一列可以指定操作符类");
      continue;
    }
    if (key.descending) report(expr.origin, "倒排索引和向量索引的最后一列不能降序排列");
    const std::string_view op = key.operatorClass.empty() ? std::string_view{} : std::string_view(key.operatorClass.back());
    const bool vectorOp = op == "vector_l2_ops" || op == "vector_ip_ops" || op == "vector_cosine_ops";
    const bool trigrams = op == "gin_trgm_ops" || op == "gist_trgm_ops";
    if (kind == CockroachIndexPrefix::Inverted && (op == "jsonb_path_ops" || vectorOp)) {
      report(expr.origin, "CockroachDB 倒排索引不支持此操作符类");
      continue;
    }

    // Only use bound column descriptors or an explicit cast. An unknown
    // catalog type is not enough to infer a trigram or JSON operator class.
    SqlType input;
    if (expr.castType) {
      input = resolveDeclaredType(*expr.castType, c.model.sourceProfile(statement), TypeUse::Cast).type;
    } else if (expr.binding && expr.binding->scope == statement.id && expr.binding->table < statement.tables.size()) {
      const auto &table = statement.tables[expr.binding->table].definition;
      if (table && expr.binding->column < table->columns.size()) {
        const auto &column = table->columns[expr.binding->column];
        if (column.sqlType) input = *column.sqlType;
        if (kind == CockroachIndexPrefix::Inverted && simple && table->primaryKeyKnown &&
            std::find(table->primaryKey.begin(), table->primaryKey.end(), expr.name.front()) != table->primaryKey.end())
          report(expr.origin, "主键列不能用作倒排索引的最后一列");
      }
    }
    if (kind == CockroachIndexPrefix::Vector) {
      if (!op.empty() && !vectorOp) report(expr.origin, "无效的向量索引操作符类");
      if (input.arrayDimensions || (input.opaqueName.empty() && input.family != TypeFamily::Unknown) ||
          postgresNativeType(input, "jsonb") || postgresNativeType(input, "uuid"))
        report(expr.origin, "向量索引的最后一列必须为 VECTOR 类型");
      continue;
    }
    if (input.arrayDimensions) {
      if (!op.empty() && op != "array_ops") report(expr.origin, "数组倒排索引需要 array_ops");
    } else if (postgresNativeType(input, "jsonb") || postgresNativeType(input, "json")) {
      if (!op.empty() && op != "jsonb_ops") report(expr.origin, "JSON 倒排索引需要 jsonb_ops");
    } else if (input.opaqueName.empty() && (input.family == TypeFamily::Character ||
               input.family == TypeFamily::VarCharacter || input.family == TypeFamily::String)) {
      if (!trigrams) report(expr.origin, "文本倒排索引需要 gin_trgm_ops 或 gist_trgm_ops");
    }
  }
}

ExprId CockroachParser::typeAnnotation(ExprId input, std::size_t begin, bool functionForm) {
  auto type = typeSpec();
  if (functionForm) expect(")");
  // An annotation constrains inference. It must never become a converting CAST.
  Expr result{ExprKind::TypeAnnotation, {begin, previous().range.end}, {}, type.name, {input}};
  result.castType = std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
  return node(std::move(result));
}

ExprId CockroachParser::specializedValue() {
  if (current().kind == TokenKind::BinaryLiteral) {
    auto literal = take();
    return node({ExprKind::BinaryLiteral, literal.range, std::move(literal.value), {}, {}});
  }
  if (!at("ANNOTATE_TYPE") || !at("(", 1)) return 0;
  const auto begin = take().range.begin;
  expect("(");
  const auto input = expression();
  expect(",");
  return typeAnnotation(input, begin, true);
}

ExprId CockroachParser::postfix(ExprId base) {
  for (;;) {
    base = PostgreSQLParser::postfix(base);
    if (!eat(":::")) return base;
    base = typeAnnotation(base, context_.ast.expression(base).range.begin, false);
  }
}

Parser::DmlGrammar CockroachParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  const DialectProfile profile{context_.dialect, context_.options.extension};
  grammar.cockroachUpsert = hasFeatureGrammar(profile, SqlFeature::CockroachUpsert);
  grammar.returningNothing = hasFeatureGrammar(profile, SqlFeature::CockroachReturningNothing);
  return grammar;
}
bool CockroachParser::historicalReadAhead() const {
  return at("AS") && at("OF", 1) && at("SYSTEM", 2);
}
void CockroachParser::lockingRead(SelectStatement &query) {
  if (query.systemTime && at("FOR") && !at("READ", 1))
    fail("AS OF SYSTEM TIME is read-only and does not accept locking reads", DiagnosticCode::InvalidQueryShape);
  PostgreSQLParser::lockingRead(query);
}
bool CockroachParser::setTransactionCharacteristicsAhead() const {
  return at("SET") && at("TRANSACTION", 1);
}
void CockroachParser::noteTransactionOptions(const TransactionSyntax &control) {
  if (!completionNameAhead()) return;
  auto &site = *nameCompletionProbe_;
  site.cockroachTransactionOptions = true;
  site.keywords.clear();
  if (control.isolation == TransactionIsolation::Default) site.keywords.emplace_back("ISOLATION LEVEL");
  if (control.access == TransactionAccess::Default) {
    site.keywords.emplace_back("READ ONLY");
    if (!control.cockroachTimestamp) site.keywords.emplace_back("READ WRITE");
  }
  if (control.cockroachPriority == TransactionPriority::Default) site.keywords.emplace_back("PRIORITY");
  if (!control.cockroachTimestamp && control.access != TransactionAccess::ReadWrite)
    site.keywords.emplace_back("AS OF SYSTEM TIME");
}
bool CockroachParser::dialectTransactionCharacteristic(TransactionSyntax &control) {
  if (at("AS")) {
    if (control.cockroachTimestamp)
      fail("AS OF SYSTEM TIME specified more than once");
    control.cockroachSnapshotOrigin.begin = current().range.begin;
    control.cockroachTimestamp = historicalTimestamp();
    control.cockroachSnapshotOrigin.end = previous().range.end;
    return true;
  }
  if (!eat("PRIORITY")) return false;
  if (control.cockroachPriority != TransactionPriority::Default)
    fail("transaction priority specified more than once");
  if (completionNameAhead()) {
    nameCompletionProbe_->cockroachTransactionOptions = true;
    nameCompletionProbe_->keywords = {"LOW", "NORMAL", "HIGH"};
  }
  if (eat("LOW")) control.cockroachPriority = TransactionPriority::Low;
  else if (eat("HIGH")) control.cockroachPriority = TransactionPriority::High;
  else {
    expect("NORMAL");
    control.cockroachPriority = TransactionPriority::Normal;
  }
  return true;
}
ExprId CockroachParser::historicalTimestamp() {
  const auto note = [&](const char *suffix) {
    if (completionNameAhead()) {
      nameCompletionProbe_->cockroachTransactionOptions = true;
      nameCompletionProbe_->keywords = {suffix};
    }
  };
  expect("AS");
  note("OF SYSTEM TIME");
  expect("OF");
  note("SYSTEM TIME");
  expect("SYSTEM");
  note("TIME");
  expect("TIME");
  const auto value = expression();
  requireScalar(value);
  return value;
}
void CockroachParser::historicalReadClause(SelectStatement &query) {
  if (!query.tables.empty() && Parser::historicalReadAhead())
    query.systemTime = historicalTimestamp();
}

std::optional<Statement> CockroachParser::dialectStatement() {
  if (at("SET") && !setTransactionCharacteristicsAhead() &&
      !(at("SESSION", 1) && at("CHARACTERISTICS", 2)) &&
      !(at("LOCAL", 1) && at("TRANSACTION", 2)))
    return DialectAstParser::parseSession(*this);
  if (at("RESET") || at("SHOW") || at("PREPARE") || at("EXECUTE") || at("DEALLOCATE"))
    return DialectAstParser::parseSession(*this);
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) && (at("USER", 1) || at("ROLE", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("VIEW", 1) || (at("MATERIALIZED", 1) && at("VIEW", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("BACKUP") || at("RESTORE") || at("IMPORT"))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("ALTER") && at("RANGE", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("DATABASE", 1) || at("TABLE", 1) || at("INDEX", 1))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("CONFIGURE", i) && at("ZONE", i + 1)) ||
          (at("SPLIT", i) && at("AT", i + 1)) ||
          (at("VALIDATE", i) && at("CONSTRAINT", i + 1)) ||
          ((at("SET", i) || at("RESET", i)) && at("(", i + 1)) ||
          at("EXPERIMENTAL_RELOCATE", i) ||
          at("UNSPLIT", i) || at("SCATTER", i) || at("RELOCATE", i) ||
          (at("SET", i) && at("LOCALITY", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if ((at("CREATE") || at("DROP")) && (at("SCHEDULE", 1) || at("CHANGEFEED", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  return PostgreSQLParser::dialectStatement();
}

bool CockroachParser::customTableElement(DdlSyntax &) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  if (at("INDEX") || ((at("UNIQUE") || at("INVERTED") || at("VECTOR")) && at("INDEX", 1))) {
    (void)(eat("UNIQUE") || eat("INVERTED") || eat("VECTOR"));
    expect("INDEX");
    if (!at("(")) (void)namePart();
    skipBalancedParens();
    for (;;) {
      if (eat("STORING") || eat("COVERING")) {
        skipBalancedParens();
      } else if (eat("USING")) {
        expect("HASH");
        if (eat("WITH")) {
          if (at("(")) skipBalancedParens();
          else if (eat("BUCKET_COUNT")) {
            eat("=");
            if (current().kind != TokenKind::Number) fail("expected bucket count");
            take();
          }
        }
      } else if (eat("WHERE")) {
        const auto pred = expression();
        requireScalar(pred);
      } else if (eat("WITH")) {
        skipBalancedParens();
      } else if (eat("VISIBLE") || eat("INVISIBLE")) {
        continue;
      } else if (at("NOT") && at("VISIBLE", 1)) {
        take(); take();
      } else if (eat("VISIBILITY")) {
        if (current().kind != TokenKind::Number) fail("expected visibility fraction");
        take();
      } else {
        break;
      }
    }
    return true;
  }
  if (at("FAMILY") && (at("(", 1) || at("(", 2))) {
    expect("FAMILY");
    if (!at("(")) (void)namePart();
    skipBalancedParens();
    return true;
  }
  return false;
}

bool CockroachParser::customTableOption(DdlSyntax &d) {
  auto skipBalancedParens = [&]() {
    expect("(");
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) {
        if (++depth > context_.options.limits.nesting)
          fail("parenthesis nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at(")")) {
        --depth;
      }
      take();
    }
  };
  if (eat("LOCALITY")) {
    if (eat("GLOBAL")) return true;
    expect("REGIONAL");
    expect("BY");
    if (eat("TABLE")) {
      if (eat("IN")) {
        if (at("PRIMARY") && at("REGION", 1)) { take(); take(); }
        else (void)namePart();
      }
      return true;
    }
    expect("ROW");
    if (eat("AS")) (void)namePart();
    return true;
  }
  if (eat("INTERLEAVE")) {
    expect("IN");
    expect("PARENT");
    (void)referencedName(NameCompletionKind::Table);
    skipBalancedParens();
    eat("CASCADE");
    return true;
  }
  return PostgreSQLParser::customTableOption(d);
}

bool CockroachParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &col) {
  if (at("AS") && at("(", 1)) {
    take();
    expect("(");
    col.generated = expression();
    requireScalar(col.generated);
    expect(")");
    if (eat("STORED")) col.stored = true;
    else if (eat("VIRTUAL")) col.stored = false;
    return true;
  }
  return false;
}

bool CockroachParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || !at("(")) return false;
  const auto upper = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (upper != "GEOMETRY" && upper != "GEOGRAPHY") return false;
  take();
  if (!at(")")) {
    do {
      if (current().kind == TokenKind::Word || current().kind == TokenKind::Number ||
          current().kind == TokenKind::Identifier) {
        const auto tok = take();
        type.arguments.push_back({tok.kind, tok.value});
      } else {
        fail("expected spatial type modifier or SRID");
      }
    } while (eat(","));
  }
  expect(")");
  return true;
}

bool CockroachParser::dialectRowSourceAhead() const {
  return at("[") && (at("SHOW", 1) || at("SELECT", 1) || at("WITH", 1) ||
                     at("VALUES", 1) || at("EXPLAIN", 1) || at("TABLE", 1));
}

TableSource CockroachParser::dialectRowSource() {
  TableSource source;
  source.range.begin = current().range.begin;
  expect("[");
  if (at("SELECT") || at("WITH") || at("VALUES")) {
    source.query = nestedQuery();
    expect("]");
  } else {
    std::size_t depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("[")) {
        if (++depth > context_.options.limits.nesting)
          fail("bracket nesting limit exceeded", DiagnosticCode::ResourceLimit);
      } else if (at("]")) {
        --depth;
      }
      take();
    }
    source.name = {{context_.ast.intern("__crdb_bracket_source"), false, source.range}};
  }
  source.alias = alias(true);
  source.range.end = previous().range.end;
  return source;
}
} // namespace quesail::sql::compiler
