#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
bool Parser::oracleDatabaseLinkAhead() const {
  if (context_.dialect != Dialect::Oracle || context_.options.extension != SqlExtension::None ||
      (!at("CREATE") && !at("ALTER") && !at("DROP"))) return false;
  std::size_t offset = 1;
  if (at("SHARED", offset)) ++offset;
  if (at("PUBLIC", offset)) ++offset;
  return at("DATABASE", offset) && at("LINK", offset + 1);
}

std::string Parser::oracleDatabaseLinkName(const OracleDatabaseLinkOptions *ddl) {
  // Oracle stores database link names in uppercase, including quoted names.
  constexpr auto alphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#.@-";
  constexpr auto unqualifiedAlphabet = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#";
  const auto start = current().range.begin;
  const auto component = [&]() {
    const auto &token = current();
    if ((token.kind != TokenKind::Word && token.kind != TokenKind::Identifier) || token.value.empty() ||
        token.value.find_first_not_of(alphabet) != std::string::npos)
      fail("expected an Oracle database link name using ASCII letters, digits or link name punctuation");
    if (token.value.size() > 128) fail("Oracle database link names have a 128-byte limit");
    context_.identifierRanges.push_back(token.range);
    return take().value;
  };
  const auto letter = [](char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
  };
  const bool quoted = current().kind == TokenKind::Identifier;
  if (!quoted && (!nameToken() || current().value.empty() || !letter(current().value.front())))
    fail("expected an unquoted Oracle database link name beginning with a letter, or a quoted name");
  auto name = component();
  bool hasQualifier = name.find('@') != std::string::npos;
  while (!hasQualifier && (at(".") || (at("@") && previous().range.end == current().range.begin))) {
    const auto separator = take();
    hasQualifier = separator.value == "@";
    if (hasQualifier && nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
      if (ddl) {
        nameCompletionProbe_->oracleDatabaseLinkDdl = true;
        nameCompletionProbe_->oraclePublicDatabaseLink = ddl->publicLink;
      }
      if (!ddl || ddl->action != OracleDatabaseLinkAction::Create) {
        noteReferencedName(NameCompletionKind::OracleDatabaseLink);
        nameCompletionProbe_->oracleLinkConnectionPrefix = asciiUpper(name) + "@";
      }
    }
    name += separator.value + component();
    if (name.size() > 128) fail("Oracle database link names have a 128-byte limit");
  }
  // Quoted database components may start with a digit or underscore. A hyphen
  // is legal only in the domain, and the connection qualifier is a single part.
  const auto qualifier = name.find('@');
  const auto database = std::string_view(name).substr(0, qualifier);
  const auto domain = database.find('.');
  if (database.empty() || database.front() == '.' || database.back() == '.' ||
      database.find("..") != std::string_view::npos ||
      database.substr(0, domain).find_first_not_of(unqualifiedAlphabet) != std::string_view::npos ||
      (qualifier != std::string::npos && (qualifier + 1 == name.size() ||
          std::string_view(name).substr(qualifier + 1).find_first_not_of(unqualifiedAlphabet) != std::string_view::npos))) {
    context_.report(DiagnosticCode::ExpectedToken, {start, previous().range.end}, "invalid Oracle database link name");
    throw ParseFailure{};
  }
  return asciiUpper(name);
}

void Parser::oracleDatabaseLinkReference(ModelTable &table) {
  if (context_.options.extension == SqlExtension::EdbAdvancedServer) {
    if (!eat("@")) return;
    const auto begin = previous().range.begin;
    noteReferencedName(NameCompletionKind::OracleDatabaseLink);
    const auto name = namePart();
    table.oracleDatabaseLink = OracleDatabaseLinkReference{
        canonicalIdentifier(context_.dialect, name.text, name.quoted),
        {begin, name.range.end}};
    return;
  }
  if (context_.dialect == Dialect::Oracle && context_.options.extension == SqlExtension::None && at("@"))
    table.oracleDatabaseLink = oracleLinkSuffix();
}

OracleDatabaseLinkReference Parser::oracleLinkSuffix() {
  const auto begin = current().range.begin;
  expect("@");
  noteReferencedName(NameCompletionKind::OracleDatabaseLink);
  auto name = oracleDatabaseLinkName();
  return {std::move(name), {begin, previous().range.end}};
}

QualifiedName Parser::oracleQualifiedLinkSuffix() {
  const auto first = cursor_ + 1;
  const auto link = oracleLinkSuffix();
  // Sequences and synonyms store name parts. A connection qualifier belongs
  // to the link itself, never to the routine or relation on its left.
  QualifiedName parts;
  if (link.name.find('@') != std::string::npos) {
    parts.push_back({link.name, true, {tokens_[first].range.begin, link.origin.end}});
    return parts;
  }
  for (auto i = first; i < cursor_; i += 2) {
    if (parts.size() >= 32) fail("database link name exceeds the local name limit", DiagnosticCode::ResourceLimit);
    const auto &token = tokens_[i];
    parts.push_back({asciiUpper(token.value), token.kind == TokenKind::Identifier, token.range});
  }
  return parts;
}

std::shared_ptr<const OracleDatabaseLinkReference> Parser::oracleRemoteInvocation(
    const QualifiedName &routine, std::vector<ExprId> &arguments, bool procedure) {
  if (routine.empty() || routine.size() > 3 ||
      (!routine.back().quoted && routine.back().text == "*"))
    fail("expected [schema.][package.]routine before the Oracle database link");
  auto link = context_.options.extension == SqlExtension::Dameng ? damengModuleLink()
      : std::make_shared<const OracleDatabaseLinkReference>(oracleLinkSuffix());
  expect("(");
  if (!eat(")")) {
    std::unordered_set<std::string> used;
    do {
      if (at("DISTINCT") || at("ALL")) fail("remote routines cannot take aggregate quantifiers");
      const auto argument = callArgument(routine, arguments.size(), used, procedure, true);
      requireScalar(argument);
      arguments.push_back(argument);
    } while (eat(","));
    expect(")");
  }
  return link;
}

ModelOracleDatabaseLink::Identity Parser::oracleLinkIdentity(bool credential) {
  ModelOracleDatabaseLink::Identity identity;
  identity.origin.begin = current().range.begin;
  if (credential) {
    identity.credential = canon(qualifiedName());
    if (identity.credential.size() > 2)
      fail("an Oracle database link credential may have one schema qualifier");
  } else {
    identity.user = canon(namePart());
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"IDENTIFIED BY"};
    expect("IDENTIFIED");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"BY"};
    expect("BY");
    if (completionNameAhead()) nameCompletionProbe_->oracleDatabaseLinkDdl = true;
    const auto &password = current();
    if (!nameToken() || password.value.empty())
      fail("expected an unquoted or double-quoted database link password");
    if (password.kind == TokenKind::Identifier && (context_.source.text()[password.range.begin] != '"' ||
        password.value.find_first_of("\"\0", 0, 2) != std::string::npos))
      fail("invalid quoted Oracle database link password");
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::NameExpr, password.range);
    context_.identifierRanges.push_back(password.range);
    identity.password = OracleDatabaseLinkPassword{password.value, password.kind == TokenKind::Identifier, password.range};
    take();
  }
  identity.origin.end = previous().range.end;
  return identity;
}

ModelStatement Parser::oracleDatabaseLinkStatement() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::OracleDatabaseLinkStatement, current().range.begin);
  using Action = OracleDatabaseLinkAction;
  using Mode = OracleDatabaseLinkMode;
  ModelStatement statement;
  statement.kind = StatementKind::OracleDatabaseLink;
  auto link = std::make_shared<ModelOracleDatabaseLink>();
  statement.oracleDatabaseLink = link;
  const bool create = eat("CREATE");
  if (!create) {
    if (eat("ALTER")) link->action = Action::Alter;
    else {
      expect("DROP");
      link->action = Action::Drop;
    }
  }
  link->shared = eat("SHARED");
  if (link->shared && link->action == Action::Drop) fail("DROP DATABASE LINK does not accept SHARED");
  link->publicLink = eat("PUBLIC");
  expect("DATABASE");
  expect("LINK");
  const auto choices = [&](std::initializer_list<const char *> candidates) {
    if (completionNameAhead()) {
      nameCompletionProbe_->oracleDatabaseLinkDdl = true;
      nameCompletionProbe_->keywords.assign(candidates.begin(), candidates.end());
    }
  };
  const auto guards = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard);
  if (guards == FeatureStatus::Available) {
    if (create) choices({"IF NOT EXISTS"});
    else choices({"IF EXISTS"});
  }
  if (at("IF")) {
    if (guards != FeatureStatus::Available)
      fail("guarded database link DDL requires Oracle 19.28 or 23ai or later", DiagnosticCode::UnsupportedVersion);
    take();
    if (create) {
      choices({"NOT EXISTS"});
      expect("NOT");
    }
    choices({"EXISTS"});
    expect("EXISTS");
    link->guarded = true;
  }
  if (completionNameAhead()) {
    nameCompletionProbe_->oracleDatabaseLinkDdl = true;
    nameCompletionProbe_->oraclePublicDatabaseLink = link->publicLink;
  }
  if (!create) noteReferencedName(NameCompletionKind::OracleDatabaseLink);
  link->nameOrigin.begin = current().range.begin;
  link->name = oracleDatabaseLinkName(link.get());
  link->nameOrigin.end = previous().range.end;
  if (link->action == Action::Drop) {
    if (!at(";") && current().kind != TokenKind::End)
      fail("unexpected clause in DROP DATABASE LINK");
    return statement;
  }

  if (link->shared) {
    if (create) choices({"CONNECT TO", "CONNECT WITH", "AUTHENTICATED BY", "AUTHENTICATED WITH"});
    else choices({"AUTHENTICATED BY", "AUTHENTICATED WITH"});
  } else if (create) {
    choices({"CONNECT TO", "CONNECT WITH", "USING"});
  } else {
    choices({"CONNECT TO", "CONNECT WITH"});
  }
  if (eat("CONNECT")) {
    if (link->shared && !create) fail("ALTER SHARED DATABASE LINK changes the AUTHENTICATED identity");
    choices({"TO", "WITH"});
    if (eat("WITH")) {
      link->mode = Mode::Credential;
      link->connection = oracleLinkIdentity(true);
    } else {
      expect("TO");
      if (create) choices({"CURRENT_USER"});
      if (at("CURRENT_USER")) {
        if (!create) fail("ALTER DATABASE LINK cannot select CURRENT_USER");
        take();
        link->mode = Mode::CurrentUser;
      } else {
        link->mode = Mode::FixedUser;
        link->connection = oracleLinkIdentity(false);
      }
    }
    if (link->shared) choices({"AUTHENTICATED BY", "AUTHENTICATED WITH"});
    else if (create) choices({"USING"});
  }
  if (at("AUTHENTICATED") && !link->shared)
    fail("AUTHENTICATED is only valid with a SHARED database link");
  if (link->shared) {
    expect("AUTHENTICATED");
    choices({"BY", "WITH"});
    const bool credential = eat("WITH");
    if (!credential) expect("BY");
    link->authentication = oracleLinkIdentity(credential);
    if (create) choices({"USING"});
  }
  if (eat("USING")) {
    if (!create) fail("the USING service can only be specified when creating a database link");
    if (current().kind != TokenKind::String || current().value.empty())
      fail("USING requires a nonempty Oracle connect string");
    link->service = take().value;
  }
  if (!create && !link->connection && !link->authentication)
    fail("ALTER DATABASE LINK requires a connection or authentication identity");
  if (!at(";") && current().kind != TokenKind::End)
    fail("unexpected clause in Oracle database link statement");
  return statement;
}
} // namespace quesail::sql::compiler
