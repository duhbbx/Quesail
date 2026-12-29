#include "../dialects/ext/cockroach_hints.hpp"
#include "../dialects/ext/cockroach_index.hpp"
#include "../dialects/dialect_ast_parser.hpp"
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

void CockroachParser::namedTableReference(ModelTable &source, bool allowWildcard, NameCompletionKind role) {
  Parser::defaultNamedTableReference(source, allowWildcard, role);
  // DML uses table_name_opt_idx, before the optional descendant marker.
  // Row sources attach flags to the whole relation expression instead.
  if (role == NameCompletionKind::Relation) indexFlags(source);
}

void CockroachParser::tableRevision(ModelTable &source, bool rowSource) {
  if (rowSource) indexFlags(source);
}

void CockroachParser::indexFlags(ModelTable &source) {
  if (!eat("@")) return;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::IndexHintClause, previous().range.begin);
  using H = CockroachHintKind;
  auto flags = std::make_shared<BasicCockroachTableHints<std::string>>();
  flags->origin = previous().range;
  flags->shorthand = !eat("{");
  CockroachHintState state;
  std::set<std::string> zigzagNames;
  std::set<std::uint32_t> zigzagIds;
  SourceRange direction{};
  do {
    syntaxNode();
    BasicCockroachTableHint<std::string> hint;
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
        const auto value = canonicalIdentifier(context_.dialect, name.text, name.quoted);
        hint.index = value;
        if (hint.kind == H::ForceZigzag && !zigzagNames.insert(value).second)
          context_.report(DiagnosticCode::InvalidQueryShape, hint.indexOrigin, "FORCE_ZIGZAG 索引名重复");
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

void CockroachParser::indexStorage(ModelDdl &ddl, CockroachIndexSyntax &index) {
  const auto cstBegin = current().range.begin;
  const auto canonical = [&](const NamePart &part) {
    return canonicalIdentifier(context_.dialect, part.text, part.quoted);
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
    std::vector<NamePart> incl;
    columnList(incl);
    ddl.includeColumns = canon(incl);
    auto &origins = ddl.parseOrigins.ensure().includeColumns;
    origins.clear();
    for (const auto &part : incl) origins.push_back(part.range);
    if (at("STORING") || at("COVERING") || at("INCLUDE"))
      fail("duplicate stored column clause");
  }
  if (!eat("WITH")) {
    if (cstRecorder_ && previous().range.end > cstBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::StorageClause, {cstBegin, previous().range.end});
    return;
  }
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
              const auto &key = astExpr(ddl.keys[next].expression);
              if (key.kind == ExprKind::Name && key.name.size() == 1)
                choices.push_back(canonicalIdentifier(context_.dialect, key.name.front(), !key.nameQuoted.empty() && key.nameQuoted.front()));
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
      ddl.postgresIndexStorage.push_back({canon(option.name), std::move(option.argument)});
    }
  } while (eat(","));
  expect(")");
  if (cstRecorder_ && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::StorageClause, {cstBegin, previous().range.end});
}

bool CockroachParser::createDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  if (ddl.orReplace || ddl.temporary || ddl.unlogged || ddl.globalTemporary)
    fail("CockroachDB CREATE INDEX 不接受替换、临时或无日志修饰符");
  auto index = std::make_shared<CockroachIndexSyntax>();
  if (ddl.cockroachIndex) *index = *ddl.cockroachIndex;
  else index->origin = previous().range;
  expect("ON");
  setDdlIndexedTable(ddl, context_.dialect, referencedName(NameCompletionKind::IndexRelation));
  auto kind = index->prefix;
  if (at("USING")) {
    if (kind != CockroachIndexPrefix::Ordinary)
      fail("已指定 INVERTED 或 VECTOR，不能再指定索引访问方法");
    take();
    if (completionNameAhead()) nameCompletionProbe_->postgresIndexChoices = {"btree", "gin", "gist", "cspann", "hnsw"};
    const auto part = namePart();
    const auto method = canonicalIdentifier(context_.dialect, part.text, part.quoted);
    kind = cockroachIndexKind(kind, method);
    if (kind == CockroachIndexPrefix::Ordinary && method != "btree")
      context_.report(DiagnosticCode::UnsupportedSyntax, part.range,
                      method == "hash" ? "CockroachDB 的 USING HASH 应放在索引键列表之后" : "CockroachDB 不支持该索引访问方法");
    ddl.indexMethod.push_back(method);
  }
  expect("(");
  do {
    syntaxNode();
    StandaloneIndexElement<std::vector<std::string>> key;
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
      key.operatorClass.push_back(canon(namePart()));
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
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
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
void CockroachParser::indexTarget(std::vector<std::string> &name, SourceRange &nameOrigin, ModelDdl &ddl, CockroachIndexSyntax &index) {
  if (name.empty() || name.size() > 3) fail("索引或表名最多允许三级限定");
  auto &target = index.targets.emplace_back();
  target.origin.begin = nameOrigin.begin;
  if (eat("@")) {
    if (completionNameAhead()) {
      ModelTable ownerTable;
      ownerTable.name = name;
      noteTableColumn(ownerTable);
      nameCompletionProbe_->kind = NameCompletionKind::PostgresTableIndexName;
    }
    target.owner = name;
    if (index.targets.size() == 1) {
      ddl.indexedTable = std::move(name);
      ddl.parseOrigins.ensure().indexedTable = nameOrigin;
    }
    const auto part = namePart(true);
    name = {canon(part)};
    nameOrigin = part.range;
  }
  if (index.targets.size() > 1) ddl.indexedTable.clear();
  target.origin.end = nameOrigin.end;
}

bool CockroachParser::dropDialectDdl(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  if (ddl.temporary) fail("DROP INDEX 不支持 TEMPORARY");
  auto index = std::make_shared<CockroachIndexSyntax>();
  index->origin = previous().range;
  ddl.postgresIndexConcurrently = eat("CONCURRENTLY");
  ifExists(ddl);
  SourceRange firstOrigin;
  do {
    syntaxNode();
    auto raw = qualifiedName();
    SourceRange origin = raw.empty() ? SourceRange{} : SourceRange{raw.front().range.begin, raw.back().range.end};
    auto name = canon(raw);
    indexTarget(name, origin, ddl, *index);
    if (ddl.names.empty()) firstOrigin = origin;
    ddl.names.push_back(std::move(name));
  } while (eat(","));
  ddl.name = ddl.names.front();
  ddl.nameOrigin = firstOrigin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"CASCADE", "RESTRICT"};
  if (eat("CASCADE")) ddl.dropBehavior = DropBehavior::Cascade;
  else if (eat("RESTRICT")) ddl.dropBehavior = DropBehavior::Restrict;
  index->origin.end = previous().range.end;
  ddl.cockroachIndex = std::move(index);
  return true;
}

void CockroachParser::commentDialectTarget(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Index) return;
  auto index = std::make_shared<CockroachIndexSyntax>();
  indexTarget(ddl.name, ddl.nameOrigin, ddl, *index);
  index->origin = index->targets.front().origin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"IS"};
  ddl.cockroachIndex = std::move(index);
}

bool CockroachParser::alterDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  auto index = std::make_shared<CockroachIndexSyntax>();
  index->origin = ddl.nameOrigin;
  indexTarget(ddl.name, ddl.nameOrigin, ddl, *index);
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"RENAME TO", "VISIBLE", "NOT VISIBLE", "INVISIBLE", "VISIBILITY"};
  if (eat("RENAME")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
    expect("TO");
    const auto part = namePart(true);
    index->renameTo = canonicalIdentifier(context_.dialect, part.text, part.quoted);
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
  CstSpanGuard castGuard(*this, cst::SyntaxKind::TypeAnnotationExpr, begin);
  auto type = typeSpec();
  if (functionForm) expect(")");
  // An annotation constrains inference. It must never become a converting CAST.
  auto result = makeExpr(ExprKind::TypeAnnotation, {begin, previous().range.end}, {}, typeNameAsQualified(type), {input});
  result.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
  return node(std::move(result));
}

ExprId CockroachParser::specializedValue() {
  if (current().kind == TokenKind::BinaryLiteral) {
    auto literal = take();
    if (cstRecorder_ && literal.range.end > literal.range.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, literal.range);
    return node(ExprKind::BinaryLiteral, literal.range, std::move(literal.value), {}, {});
  }
  if ((at("CURRENT_DATE") || at("CURRENT_TIME") || at("CURRENT_TIMESTAMP") ||
       at("LOCALTIMESTAMP") || at("LOCALTIME")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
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
    base = typeAnnotation(base, astExpr(base).origin.begin, false);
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
void CockroachParser::lockingRead(ModelStatement &query) {
  if (query.systemTime && at("FOR") && !at("READ", 1))
    fail("AS OF SYSTEM TIME is read-only and does not accept locking reads", DiagnosticCode::InvalidQueryShape);
  PostgreSQLParser::lockingRead(query);
}
bool CockroachParser::setTransactionCharacteristicsAhead() const {
  return at("SET") && at("TRANSACTION", 1);
}
void CockroachParser::noteTransactionOptions(const ModelTransaction &control) {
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
bool CockroachParser::dialectTransactionCharacteristic(ModelTransaction &control) {
  const auto cstBegin = current().range.begin;
  if (at("AS")) {
    if (control.cockroachTimestamp)
      fail("AS OF SYSTEM TIME specified more than once");
    control.cockroachSnapshotOrigin.begin = current().range.begin;
    control.cockroachTimestamp = historicalTimestamp();
    control.cockroachSnapshotOrigin.end = previous().range.end;
    if (cstRecorder_ && previous().range.end > cstBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::TransactionClause, {cstBegin, previous().range.end});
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
  if (cstRecorder_ && previous().range.end > cstBegin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TransactionClause, {cstBegin, previous().range.end});
  return true;
}
ExprId CockroachParser::historicalTimestamp() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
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
void CockroachParser::historicalReadClause(ModelStatement &query) {
  if (!query.tables.empty() && Parser::historicalReadAhead())
    query.systemTime = historicalTimestamp();
}

std::optional<ModelStatement> CockroachParser::dialectStatement() {
  if (at("EXPLAIN")) {
    std::size_t off = 1;
    if (at("(", off)) {
      int depth = 1;
      ++off;
      while (depth > 0 && cursor_ + off < tokens_.size()) {
        if (at("(", off)) ++depth;
        else if (at(")", off)) --depth;
        ++off;
      }
    } else if (at("ANALYZE", off)) {
      ++off;
    }
    if (cursor_ + off < tokens_.size() &&
        (at("EXECUTE", off) || (at("CREATE", off) && at("FUNCTION", off + 1)) ||
         (at("DROP", off) && at("PROVISIONED", off + 1))))
      return DialectAstParser::parseDialectExplain(*this);
  }
  if ((at("CREATE") || at("ALTER") || at("DROP")) && at("EXTERNAL", 1) && at("CONNECTION", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (!nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    for (std::size_t i = 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      if ((at("LOCALTIMESTAMP", i) || at("CURRENT_TIMESTAMP", i) ||
           at("CURRENT_TIME", i) || at("LOCALTIME", i)) && at("(", i + 1)) {
        const bool simplePrec = tokens_[cursor_ + i + 2].kind == TokenKind::Number &&
                                cursor_ + i + 3 < tokens_.size() && at(")", i + 3);
        if (!simplePrec && !at(")", i + 2))
          return DialectAstParser::parseSession(*this);
      }
    }
  }
  if (!nameCompletionProbe_ && at("INSERT") && at("INTO", 1)) {
    std::size_t off = 2;
    while (cursor_ + off + 1 < tokens_.size() && at(".", off + 1)) off += 2;
    ++off;
    if (cursor_ + off + 1 < tokens_.size() && at("(", off) &&
        (at("SELECT", off + 1) || at("WITH", off + 1)))
      return DialectAstParser::parseExtendedInsert(*this);
  }
  if (!nameCompletionProbe_ && at("CREATE") &&
      (at("TABLE", 1) || ((at("TEMP", 1) || at("TEMPORARY", 1)) && at("TABLE", 2)))) {
    std::size_t parenEnd = 0;
    int depth = 0;
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++depth;
      else if (at(")", i) && depth > 0 && --depth == 0 && parenEnd == 0) parenEnd = i;
      if (parenEnd > 0 && i == parenEnd + 1 && at("AS", i) &&
          (at("SELECT", i + 1) || at("WITH", i + 1) || at("VALUES", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
      if ((at("UNIQUE", i) && at("WITHOUT", i + 1) && at("INDEX", i + 2)) ||
          (at("USING", i) && at("HASH", i + 1) && at("WITH", i + 2) && at("BUCKET_COUNT", i + 3)))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("EXPORT") && at("INTO", 1)) {
    CstSpanGuard stmtGuard(*this, cst::SyntaxKind::DialectDataTransferStatement, current().range.begin);
    ModelStatement stmt;
    stmt.kind = StatementKind::DialectDataTransfer;
    ModelDialectDataTransfer ast;
    ast.kind = DialectDataTransferKind::DuckDbCopy;
    ast.isExport = true;
    ast.origin.begin = current().range.begin;
    take(); // EXPORT
    take(); // INTO
    if (current().kind == TokenKind::Word) {
      DialectDdlClause fmt;
      fmt.kind = DialectClauseKind::KeywordClause;
      fmt.keyword = asciiUpper(take().value);
      ast.options.push_back(std::move(fmt));
    }
    if (current().kind == TokenKind::String)
      ast.targetUri = take().value;
    int depth = 0;
    while (current().kind != TokenKind::End && !at(";")) {
      if (at("(")) { ++depth; take(); continue; }
      if (at(")")) {
        if (depth == 0) break;
        --depth;
        take();
        continue;
      }
      take();
    }
    ast.origin.end = previous().range.end;
    stmt.origin = ast.origin;
    stmt.setExt<ModelDialectDataTransfer>(std::move(ast));
    return stmt;
  }
  if (at("SET") && !setTransactionCharacteristicsAhead() &&
      !(at("SESSION", 1) && at("CHARACTERISTICS", 2)) &&
      !(at("LOCAL", 1) && at("TRANSACTION", 2)))
    return DialectAstParser::parseSession(*this);
  if (at("RESET") || at("SHOW") || at("PREPARE") || at("EXECUTE") || at("DEALLOCATE"))
    return DialectAstParser::parseSession(*this);
  if (at("CREATE") && (at("STATISTICS", 1) || at("DATABASE", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && at("DEFAULT", 1) && at("PRIVILEGES", 2))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("DROP") && (at("OWNED", 1) || (at("PROVISIONED", 1) && at("ROLES", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) && (at("DOMAIN", 1) || at("TENANT", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("FETCH")) return DialectAstParser::parseSession(*this);
  if (at("CREATE") && at("TYPE", 1) && at("IF", 2) && at("NOT", 3) && at("EXISTS", 4))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("PARTITION", 1) || at("TYPE", 1) || at("SCHEMA", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE") || at("ALTER") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("FUNCTION", off) || at("PROCEDURE", off) || at("POLICY", off))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("CREATE") && at("SCHEMA", 1) &&
      (at("AUTHORIZATION", 2) ||
       (at("IF", 2) && at("NOT", 3) && at("EXISTS", 4) && at("AUTHORIZATION", 5))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("DECLARE") || at("USE"))
    return DialectAstParser::parseSession(*this);
  if (at("ANALYZE") || at("ANALYSE"))
    return DialectAstParser::parseMaintenance(*this);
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
          (at("PARTITION", i) && at("BY", i + 1)) ||
          (at("WITHOUT", i) && at("INDEX", i + 1)) ||
          (at("INJECT", i) && at("STATISTICS", i + 1)) ||
          (at("VALIDATE", i) && at("CONSTRAINT", i + 1)) ||
          (at("ALTER", i) && at("PRIMARY", i + 1) && at("KEY", i + 2)) ||
          (at("NOT", i) && at("VALID", i + 1)) ||
          (at("CREATE", i) && (at("FAMILY", i + 1) ||
                               (at("IF", i + 1) && at("NOT", i + 2) && at("EXISTS", i + 3) && at("FAMILY", i + 4)))) ||
          ((at("SET", i) || at("RESET", i)) && at("(", i + 1)) ||
          (at("OWNER", i) && at("TO", i + 1)) ||
          (at("SET", i) && at("SCHEMA", i + 1)) ||
          ((at("ENABLE", i) || at("DISABLE", i)) && at("ROW", i + 1) && at("LEVEL", i + 2) && at("SECURITY", i + 3)) ||
          (at("DATABASE", 1) && at("RENAME", i) && at("TO", i + 1)) ||
          at("EXPERIMENTAL_RELOCATE", i) ||
          at("UNSPLIT", i) || at("SCATTER", i) || at("RELOCATE", i) ||
          (at("UNIQUE", i) && at("(", i + 1) && at("(", i + 2)) ||
          (at("SET", i) && at("LOCALITY", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("COMMENT") && at("ON", 1) && at("CONSTRAINT", 2))
    return DialectAstParser::parseAdminDdl(*this);
  if (!nameCompletionProbe_ && at("WITH")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
      if (at("(", i) && at("SHOW", i + 1)) return DialectAstParser::parseSession(*this);
  }
  if ((at("CREATE") || at("DROP")) && (at("SCHEDULE", 1) || at("CHANGEFEED", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  return PostgreSQLParser::dialectStatement();
}

bool CockroachParser::customTableElement(ModelDdl &) {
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
    CstSpanGuard idxGuard(*this, cst::SyntaxKind::IndexDef, current().range.begin);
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
      } else if (at("PARTITION") && at("BY", 1)) {
        take(); take();
        if (!eat("RANGE")) expect("LIST");
        skipBalancedParens();
        if (at("(")) skipBalancedParens();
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
  const std::size_t cOff = at("CONSTRAINT") ? 2 : 0;
  if (at("UNIQUE", cOff) && at("(", cOff + 1) && at("(", cOff + 2)) {
    if (eat("CONSTRAINT")) (void)namePart();
    expect("UNIQUE");
    skipBalancedParens();
    return true;
  }
  if (at("UNIQUE", cOff) && at("WITHOUT", cOff + 1) && at("INDEX", cOff + 2)) {
    if (eat("CONSTRAINT")) (void)namePart();
    expect("UNIQUE"); expect("WITHOUT"); expect("INDEX");
    skipBalancedParens();
    if (eat("WHERE")) {
      const auto pred = expression();
      requireScalar(pred);
    }
    return true;
  }
  if (at("PRIMARY", cOff) && at("KEY", cOff + 1) && at("(", cOff + 2)) {
    bool needsCustom = false;
    int depth = 1;
    std::size_t scan = cOff + 3;
    while (depth > 0 && cursor_ + scan < tokens_.size()) {
      if (at("(", scan)) { ++depth; needsCustom = true; }
      else if (at(")", scan)) --depth;
      ++scan;
    }
    if (!needsCustom && cursor_ + scan + 1 < tokens_.size() &&
        at("USING", scan) && at("HASH", scan + 1))
      needsCustom = true;
    if (needsCustom) {
      if (eat("CONSTRAINT")) (void)namePart();
      expect("PRIMARY"); expect("KEY");
      skipBalancedParens();
      if (eat("USING")) {
        expect("HASH");
        if (eat("WITH")) {
          if (at("(")) skipBalancedParens();
          else if (eat("BUCKET_COUNT")) {
            eat("=");
            if (current().kind != TokenKind::Number) fail("expected bucket count");
            take();
          }
        }
      }
      return true;
    }
  }
  if (at("FOREIGN", cOff) && at("KEY", cOff + 1)) {
    bool hasMatch = false;
    int depth = 0;
    for (std::size_t i = cOff + 2; cursor_ + i < tokens_.size(); ++i) {
      if (at("(", i)) { ++depth; continue; }
      if (at(")", i)) { if (depth == 0) break; --depth; continue; }
      if (depth == 0 && (at(",", i) || at(";", i))) break;
      if (depth == 0 && at("MATCH", i) && (at("FULL", i + 1) || at("SIMPLE", i + 1) || at("PARTIAL", i + 1))) {
        hasMatch = true;
        break;
      }
    }
    if (hasMatch) {
      if (eat("CONSTRAINT")) (void)namePart();
      expect("FOREIGN"); expect("KEY");
      skipBalancedParens();
      expect("REFERENCES");
      (void)referencedName(NameCompletionKind::Table);
      if (at("(")) skipBalancedParens();
      if (eat("MATCH")) {
        if (!eat("FULL") && !eat("SIMPLE")) expect("PARTIAL");
      }
      while (eat("ON")) {
        if (!eat("DELETE")) expect("UPDATE");
        if (eat("CASCADE") || eat("RESTRICT")) continue;
        if (eat("SET")) { if (!eat("NULL")) expect("DEFAULT"); continue; }
        expect("NO"); expect("ACTION");
      }
      return true;
    }
  }
  if (eat("LIKE")) {
    (void)referencedName(NameCompletionKind::Table);
    while (eat("INCLUDING") || eat("EXCLUDING")) {
      if (eat("DEFAULTS") || eat("CONSTRAINTS") || eat("INDEXES") || eat("STORAGE") ||
          eat("COMMENTS") || eat("PARTITION") || eat("RELOPTIONS") || eat("DISTRIBUTION") ||
          eat("GENERATED") || eat("IDENTITY") || eat("STATISTICS") || eat("ALL"))
        continue;
      (void)namePart();
    }
    return true;
  }
  return false;
}

bool CockroachParser::customTableOption(ModelDdl &d) {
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
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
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
    CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    expect("IN");
    expect("PARENT");
    (void)referencedName(NameCompletionKind::Table);
    skipBalancedParens();
    eat("CASCADE");
    return true;
  }
  if (at("PARTITION") && at("BY", 1)) {
    CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
    take(); take();
    if (!eat("RANGE")) expect("LIST");
    skipBalancedParens();
    if (at("(")) skipBalancedParens();
    return true;
  }
  return PostgreSQLParser::customTableOption(d);
}

bool CockroachParser::customColumnOption(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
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
  if (at("CREATE") && (at("FAMILY", 1) || (at("IF", 1) && at("NOT", 2) && at("EXISTS", 3) && at("FAMILY", 4)))) {
    expect("CREATE");
    if (eat("IF")) { expect("NOT"); expect("EXISTS"); }
    expect("FAMILY");
    if (!at(",") && !at(")") && !at("NOT") && !at("NULL") && !at("PRIMARY") &&
        !at("UNIQUE") && !at("DEFAULT") && !at("CHECK") && !at("REFERENCES") &&
        !at("COLLATE") && !at("ON") && !at("CREATE") && !at("FAMILY") &&
        (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier))
      (void)namePart();
    return true;
  }
  if (at("ON") && at("UPDATE", 1)) {
    take(); take();
    (void)expression();
    return true;
  }
  if (eat("VISIBLE") || (at("NOT") && at("VISIBLE", 1) && (take(), take(), true)))
    return true;
  if (eat("FAMILY")) {
    (void)namePart();
    return true;
  }
  return false;
}

bool CockroachParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || !at("(")) return false;
  const auto upper = asciiUpper(type.name.front());
  if (upper != "GEOMETRY" && upper != "GEOGRAPHY") return false;
  CstSpanGuard typeGuard(*this, cst::SyntaxKind::TypeSpec, type.origin.begin);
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
                     at("VALUES", 1) || at("EXPLAIN", 1) || at("TABLE", 1) ||
                     at("DELETE", 1) || at("UPDATE", 1) || at("INSERT", 1));
}

ModelTable CockroachParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
  ModelTable source;
  source.sourceRange.begin = current().range.begin;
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
    setTableName(source, context_.dialect, {{"__crdb_bracket_source", false, source.sourceRange}});
  }
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  source.sourceRange.end = previous().range.end;
  return source;
}

ExprId CockroachParser::dialectPredicate(ExprId left, int minimum) {
  if (at("OVERLAPS")) return PostgreSQLParser::dialectPredicate(left, minimum);
  if (minimum > Parser::precedence("IS")) return 0;
  if (!at("IS")) return 0;
  const bool ofNegated = at("NOT", 1) && at("OF", 2) && at("(", 3);
  const bool ofPlain = at("OF", 1) && at("(", 2);
  if (ofPlain || ofNegated) {
    const auto begin = astExpr(left).origin.begin;
    take();
    if (ofNegated) take();
    expect("OF");
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
    if (cstRecorder_ && previous().range.end > begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::TruthTestExpr, {begin, previous().range.end});
    return node(ExprKind::Unary, {begin, previous().range.end},
                 ofNegated ? "IS NOT OF" : "IS OF", {}, {left});
  }
  const bool negated = at("NOT", 1) && at("NAN", 2);
  const bool plain = at("NAN", 1);
  if (!plain && !negated) return 0;
  const auto begin = astExpr(left).origin.begin;
  take();
  if (negated) take();
  expect("NAN");
  if (cstRecorder_ && previous().range.end > begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::TruthTestExpr, {begin, previous().range.end});
  return node(ExprKind::Unary, {begin, previous().range.end},
               negated ? "IS NOT NAN" : "IS NAN", {}, {left});
}

std::pair<std::string, int> CockroachParser::binaryOperator() const {
  if (at("SIMILAR") && at("TO", 1))
    return {"SIMILAR TO", 60};
  if (at("//"))
    return {"//", 90};
  if (at("!~") || at("!~*") || at("~") || at("~*"))
    return {current().value, 70};
  return PostgreSQLParser::binaryOperator();
}

bool CockroachParser::customIdentityOptions(BasicColumnSpec<std::string, std::vector<std::string>> &col) {
  if (!eat("(")) return false;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
  while (!at(")") && current().kind != TokenKind::End) {
    if (eat("START")) {
      (void)eat("WITH");
      col.identityStart = expression();
    } else if (eat("INCREMENT")) {
      (void)eat("BY");
      col.identityIncrement = expression();
    } else if (eat("MINVALUE") || eat("MAXVALUE") || eat("CACHE")) {
      (void)expression();
    } else if (eat("NO")) {
      if (!eat("MINVALUE") && !eat("MAXVALUE") && !eat("CACHE")) expect("CYCLE");
    } else if (eat("CYCLE")) {
    } else {
      break;
    }
    (void)eat(",");
  }
  expect(")");
  return true;
}
} // namespace quesail::sql::compiler
