#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
bool Parser::oracleSynonymAhead() const {
  if (!hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OracleSynonym)) return false;
  std::size_t offset = 1;
  if (at("CREATE")) {
    if (at("OR", offset) && at("REPLACE", offset + 1)) offset += 2;
    if (at("EDITIONABLE", offset) || at("NONEDITIONABLE", offset)) ++offset;
  } else if (!at("ALTER") && !at("DROP")) {
    return false;
  }
  if (at("PUBLIC", offset)) ++offset;
  return at("SYNONYM", offset);
}

ModelStatement Parser::oracleSynonymStatement() {
  using Action = OracleSynonymAction;
  using Sharing = OracleSynonymSharing;
  ModelStatement result;
  result.kind = StatementKind::OracleSynonym;
  auto synonym = std::make_shared<ModelOracleSynonym>();
  result.mutExt().oracleSynonym = synonym;
  const bool native = context_.options.extension == SqlExtension::None;
  const bool create = eat("CREATE");
  if (create) {
    if (eat("OR")) {
      expect("REPLACE");
      synonym->replace = true;
    }
    if (!native && (at("EDITIONABLE") || at("NONEDITIONABLE")))
      fail("synonym editioning is not supported by this profile", DiagnosticCode::UnsupportedVersion);
    if (eat("EDITIONABLE")) synonym->editionable = true;
    else if (eat("NONEDITIONABLE")) synonym->editionable = false;
  } else if (eat("DROP")) {
    synonym->action = Action::Drop;
  } else {
    if (!native) fail("ALTER SYNONYM is not supported by this profile", DiagnosticCode::UnsupportedVersion);
    expect("ALTER");
    synonym->action = Action::Compile;
  }
  synonym->publicSynonym = eat("PUBLIC");
  expect("SYNONYM");
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto guards = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard);
  if (guards == FeatureStatus::Available && !synonym->replace) {
    if (create) choices({"IF NOT EXISTS"});
    else choices({"IF EXISTS"});
  }
  if (at("IF")) {
    if (!native) fail("guarded synonym DDL is not supported by this profile", DiagnosticCode::UnsupportedVersion);
    if (guards != FeatureStatus::Available)
      fail("guarded Oracle synonym DDL requires Oracle 19.28 or 23ai or later", DiagnosticCode::UnsupportedVersion);
    if (synonym->replace) fail("OR REPLACE cannot be combined with IF NOT EXISTS");
    take();
    if (create) {
      choices({"NOT EXISTS"});
      expect("NOT");
    }
    choices({"EXISTS"});
    expect("EXISTS");
    synonym->guarded = true;
  }
  synonym->nameOrigin.begin = current().range.begin;
  if (nameCompletionProbe_) nameCompletionProbe_->oraclePublicSynonym = synonym->publicSynonym;
  const auto rawName = referencedName(create && !synonym->replace ? NameCompletionKind::None : NameCompletionKind::OracleSynonym);
  synonym->name = canon(rawName);
  synonym->nameOrigin.end = previous().range.end;
  if (synonym->name.size() > (synonym->publicSynonym ? 1u : 2u))
    fail(synonym->publicSynonym ? "a public Oracle synonym cannot be schema-qualified"
                               : "an Oracle synonym name may specify at most one schema qualifier");
  if (create) {
    if (native) choices({"FOR", "SHARING"});
    else choices({"FOR"});
    if (!native && at("SHARING"))
      fail("synonym SHARING is not supported by this profile", DiagnosticCode::UnsupportedVersion);
    if (eat("SHARING")) {
      if (!context_.options.oracleAtLeast(12))
        fail("Oracle synonym SHARING requires Oracle Database 12c or later", DiagnosticCode::UnsupportedVersion);
      expect("=");
      choices({"METADATA", "NONE"});
      if (eat("METADATA")) synonym->sharing = Sharing::Metadata;
      else {
        expect("NONE");
        synonym->sharing = Sharing::None;
      }
    }
    expect("FOR");
    synonym->targetOrigin.begin = current().range.begin;
    synonym->target = canon(referencedName(NameCompletionKind::OracleSynonymTarget));
    if (synonym->target.size() > 2)
      fail("an Oracle synonym target may specify at most one schema qualifier");
    if (at("@")) synonym->databaseLink = canon(oracleQualifiedLinkSuffix());
    synonym->targetOrigin.end = previous().range.end;
  } else if (synonym->action == Action::Drop) {
    if (native) choices({"FORCE"});
    else if (at("FORCE")) fail("DROP SYNONYM FORCE is not supported by this profile", DiagnosticCode::UnsupportedVersion);
    synonym->force = eat("FORCE");
  } else {
    if (synonym->publicSynonym) choices({"COMPILE"});
    else choices({"COMPILE", "EDITIONABLE", "NONEDITIONABLE"});
    if (!eat("COMPILE")) {
      if (synonym->publicSynonym && (at("EDITIONABLE") || at("NONEDITIONABLE")))
        fail("Oracle does not allow changing the editioning of a public synonym", DiagnosticCode::InvalidQueryShape);
      synonym->action = Action::SetEditionable;
      if (eat("EDITIONABLE")) synonym->editionable = true;
      else {
        expect("NONEDITIONABLE");
        synonym->editionable = false;
      }
    }
  }
  return result;
}
} // namespace quesail::sql::compiler
