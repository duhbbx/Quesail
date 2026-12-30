#include "frontends/oracle_corpus_extensions.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
void Parser::postgresCreateType(ModelDdl &type) {
  if (!eat("AS"))
    fail("CREATE TYPE supports composite attributes and ENUM labels in this grammar",
         DiagnosticCode::UnsupportedSyntax);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ENUM", "RANGE"};
  const bool enumeration = eat("ENUM");
  if (!at("(") && !enumeration)
    fail("expected composite attributes or ENUM after CREATE TYPE AS", DiagnosticCode::UnsupportedSyntax);
  expect("(");
  if (enumeration) {
    auto labels = std::make_shared<std::vector<PostgresEnumLabel>>();
    if (!eat(")")) {
      do {
        syntaxNode();
        labels->push_back(postgresEnumLabel());
      } while (eat(","));
      expect(")");
    }
    type.postgresEnumLabels = std::move(labels);
    return;
  }
  if (eat(")")) return;
  do {
    if (type.definitions.size() >= context_.options.limits.columnsPerQuery)
      fail("composite type attribute limit exceeded", DiagnosticCode::ResourceLimit);
    syntaxNode();
    BasicColumnSpec<std::string, std::vector<std::string>> attribute;
    const auto attrName = namePart();
    attribute.name = canon(attrName);
    attribute.type = typeSpec();
    if (eat("COLLATE")) attribute.collation = canon(collationName());
    attribute.origin = {attrName.range.begin, previous().range.end};
    type.definitions.push_back(std::move(attribute));
  } while (eat(","));
  expect(")");
}
PostgresEnumLabel Parser::postgresEnumLabel() {
  if (current().kind != TokenKind::String) fail("an ENUM label must be a quoted string");
  auto token = take();
  return {std::move(token.value), token.range};
}
void Parser::postgresAlterType(ModelDdl &ddl) {
  using Alter = BasicPgTypeAlter<std::string, std::vector<std::string>>;
  using Attribute = BasicPgTypeAttributeAlter<std::string, std::vector<std::string>>;
  using Action = PgTypeAttributeAction;
  if (ddl.ifExists) fail("ALTER TYPE does not accept IF EXISTS");
  const auto attributes = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresAlterTypeAttributes);
  const auto dropping = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresDropTypeAttribute);
  if (completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    words = {"ADD VALUE", "RENAME VALUE", "RENAME TO", "SET SCHEMA", "OWNER TO"};
    if (attributes == FeatureStatus::Available)
      words.insert(words.end(), {"ADD ATTRIBUTE", "ALTER ATTRIBUTE", "RENAME ATTRIBUTE"});
    if (dropping == FeatureStatus::Available) words.emplace_back("DROP ATTRIBUTE");
  }
  const auto requireAttributes = [&] {
    if (attributes != FeatureStatus::Available)
      fail("adding, retyping and renaming composite attributes is unavailable in this dialect",
           DiagnosticCode::UnsupportedSyntax);
  };
  const auto existingAttribute = [&] {
    if (completionNameAhead())
      nameCompletionProbe_->postgresTypeAttributeTarget = ddl.name;
    return namePart();
  };
  const auto setBehavior = [&](Attribute &attribute) {
    if (eat("CASCADE")) attribute.behavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) attribute.behavior = DropBehavior::Restrict;
    attribute.origin.end = previous().range.end;
  };

  if (eat("RENAME")) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"TO", "VALUE"};
      if (attributes == FeatureStatus::Available) nameCompletionProbe_->keywords.emplace_back("ATTRIBUTE");
    }
    if (eat("TO")) ddl.postgresTypeAlter = std::make_shared<Alter>(PgTypeRename<std::string>{canon(namePart())});
    else if (eat("VALUE")) {
      auto existing = postgresEnumLabel();
      expect("TO");
      ddl.postgresTypeAlter = std::make_shared<Alter>(
          PgEnumAlter{PgEnumValueAction::Rename, postgresEnumLabel(), std::move(existing)});
    } else {
      const auto begin = previous().range.begin;
      expect("ATTRIBUTE");
      requireAttributes();
      const auto attrName = existingAttribute();
      Attribute change;
      change.action = Action::Rename;
      change.attribute = canon(attrName);
      change.attributeOrigin = attrName.range;
      change.origin.begin = begin;
      expect("TO");
      change.newName = canon(namePart());
      setBehavior(change);
      ddl.postgresTypeAlter = std::make_shared<Alter>(std::vector<Attribute>{std::move(change)});
    }
    if (at(",")) fail("RENAME cannot be combined with other type alterations");
    return;
  }
  if (eat("OWNER")) {
    expect("TO");
    const auto rawOwner = postgresNamespaceOwner();
    BasicPgRoleReference<std::string> owner{rawOwner.kind, {}, rawOwner.origin};
    if (rawOwner.name) owner.name = canon(*rawOwner.name);
    ddl.postgresTypeAlter = std::make_shared<Alter>(std::move(owner));
    return;
  }
  if (eat("SET")) {
    expect("SCHEMA");
    const auto schema = referencedName(NameCompletionKind::Schema);
    if (schema.size() != 1) fail("the new schema name must be unqualified");
    ddl.postgresTypeAlter = std::make_shared<Alter>(PgTypeSetSchema<std::string>{canon(schema.front())});
    return;
  }
  if (at("ADD") && at("VALUE", 1)) {
    take();
    take();
    bool guarded = false;
    if (eat("IF")) {
      expect("NOT");
      expect("EXISTS");
      guarded = true;
    }
    PgEnumAlter change{PgEnumValueAction::Append, postgresEnumLabel(), {}, guarded};
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"BEFORE", "AFTER"};
    if (at("BEFORE") || at("AFTER")) {
      change.action = eat("BEFORE") ? PgEnumValueAction::InsertBefore : PgEnumValueAction::InsertAfter;
      if (change.action == PgEnumValueAction::InsertAfter) expect("AFTER");
      change.existing = postgresEnumLabel();
    }
    ddl.postgresTypeAlter = std::make_shared<Alter>(std::move(change));
    return;
  }

  std::vector<Attribute> changes;
  do {
    syntaxNode();
    const auto start = current().range.begin;
    Action action;
    if (eat("ADD")) action = Action::Add;
    else if (eat("DROP")) action = Action::Drop;
    else if (eat("ALTER")) action = Action::Retype;
    else fail("expected a type rename, owner, schema, enum value or composite attribute action");
    expect("ATTRIBUTE");
    if (action == Action::Drop) {
      if (dropping == FeatureStatus::RequiresNewerVersion)
        fail("DROP ATTRIBUTE requires YugabyteDB 2025.2.5 or 2026.1.1 and later", DiagnosticCode::UnsupportedVersion);
      if (dropping == FeatureStatus::Unavailable)
        fail("DROP ATTRIBUTE is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
    } else requireAttributes();
    bool guarded = false;
    if (action == Action::Drop && eat("IF")) {
      expect("EXISTS");
      guarded = true;
    }
    const auto attrName = action == Action::Add ? namePart() : existingAttribute();
    Attribute change;
    change.action = action;
    change.attribute = canon(attrName);
    change.attributeOrigin = attrName.range;
    change.origin.begin = start;
    change.ifExists = guarded;
    if (action == Action::Retype) {
      if (eat("SET")) expect("DATA");
      expect("TYPE");
    }
    if (action != Action::Drop) {
      change.type = typeSpec();
      if (eat("COLLATE")) change.collation = canon(collationName());
    }
    setBehavior(change);
    changes.push_back(std::move(change));
  } while (eat(","));
  ddl.postgresTypeAlter = std::make_shared<Alter>(std::move(changes));
}
void Parser::postgresExcludeConstraint(
    BasicConstraint<std::string, std::vector<std::string>> &constraint,
    BasicPgConstraintDetails<std::string> &postgres) {
  const auto clauseStart = current().range.begin;
  if (eat("USING")) (void)namePart();
  expect("(");
  auto skipBalanced = [&]() {
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  };
  do {
    syntaxNode();
    (void)expression();
    if (eat("COLLATE")) (void)collationName();
    if (!at("WITH") && !at("ASC") && !at("DESC") && !at("NULLS") &&
        !at(",") && !at(")") && current().kind != TokenKind::End) {
      (void)qualifiedName();
      if (eat("(")) skipBalanced();
    }
    if (eat("ASC") || eat("DESC")) {}
    if (eat("NULLS")) {
      if (!eat("FIRST")) expect("LAST");
    }
    expect("WITH");
    if (eat("OPERATOR")) {
      expect("(");
      skipBalanced();
    } else if (current().kind == TokenKind::Symbol && !at(",") && !at(")") && !at(";")) {
      while (current().kind == TokenKind::Symbol && !at(",") && !at(")") && !at(";")) take();
    } else if (current().kind == TokenKind::Word) {
      take();
    } else {
      fail("expected operator after WITH in EXCLUDE constraint");
    }
  } while (eat(","));
  expect(")");
  if (eat("INCLUDE")) {
    std::vector<NamePart> tmp;
    columnList(tmp);
  }
  if (at("WITH") && at("(", 1)) {
    take();
    expect("(");
    skipBalanced();
  }
  if (at("USING") && at("INDEX", 1) && at("TABLESPACE", 2)) {
    take(); take(); take();
    (void)namePart();
  }
  const auto clauseEnd = previous().range.end;
  if (clauseEnd > clauseStart)
    postgres.excludeClause = std::string(context_.source.slice({clauseStart, clauseEnd}));
  if (eat("WHERE")) {
    expect("(");
    constraint.check = OracleCorpusExtensions::parseCheckExpression(*this);
    requireScalar(constraint.check);
    expect(")");
  }
}
} // namespace quesail::sql::compiler
