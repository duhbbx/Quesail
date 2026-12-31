#include "frontends_mysql.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "frontends_other.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "postgres_corpus_extensions.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "../dialects/ext/postgres_vector.hpp"
#include <cmath>
#include <locale>
#include <sstream>
#include "../dialects/ext/postgres_maintenance.hpp"
#include "../parser/postgresql_keywords.hpp"
#include "../parser/polardb_postgres.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <set>
namespace quesail::sql::compiler {
std::optional<ModelStatement> PostgreSQLParser::dialectStatement() {
  if (postgresOracleInlinePartitionAhead()) return DialectAstParser::parseAdminDdl(*this);
  if (auto ext = extendedDdlStatement()) return ext;
  const bool allowPackages = context_.options.extension == SqlExtension::HighGo ||
                             context_.options.extension == SqlExtension::OpenGauss ||
                             context_.options.postgresPackages;
  if (!allowPackages || (!at("CREATE") && !at("DROP")))
    return std::nullopt;
  std::size_t object = at("CREATE") && at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
  if (at("CREATE") && (at("EDITIONABLE", object) || at("NONEDITIONABLE", object))) ++object;
  if (at("PACKAGE", object)) return compatiblePackageStatement();
  return std::nullopt;
}
namespace {
std::optional<bool> partitionValidationSwitch(const PgSettingValue &value) {
  const auto text = std::string_view(value.value);
  if (value.kind == PgSettingValueKind::Number && !text.empty()) {
    auto digits = text;
    if (digits.front() == '+') digits.remove_prefix(1);
    int number = 0;
    const auto *end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, number);
    if (parsed.ec == std::errc{} && parsed.ptr == end && (number == 0 || number == 1)) return number == 1;
  }
  if (value.kind != PgSettingValueKind::Text || text.empty()) return {};
  const auto word = asciiUpper(text);
  const auto prefix = [&](std::string_view choice) { return choice.substr(0, word.size()) == word; };
  if (word == "1" || word == "ON" || prefix("TRUE") || prefix("YES")) return true;
  if (word == "0" || prefix("FALSE") || prefix("NO") || (word.size() > 1 && prefix("OFF"))) return false;
  return {};
}
} // namespace
bool PostgreSQLParser::sessionStatementAhead() const {
  if (!usesCoreSqlGrammar(context_.options.extension) &&
      context_.options.extension != SqlExtension::OpenGauss &&
      context_.options.extension != SqlExtension::DuckDb && context_.options.extension != SqlExtension::CockroachDb) return false;
  if (at("ALTER") && at("SYSTEM", 1)) return true;
  if (at("LISTEN") || at("NOTIFY") || at("UNLISTEN")) return true;
  if (!at("SET") && !at("SHOW") && !at("RESET"))
    return false;
  if (at("SHOW") || at("RESET")) return true;
  std::size_t offset = at("LOCAL", 1) || (at("SESSION", 1) && !at("AUTHORIZATION", 2)) ? 2 : 1;
  if (context_.dialect == Dialect::MonetDb && at("CURRENT_SCHEMA", offset)) return true;
  if (at("SCHEMA", offset) || at("SEARCH_PATH", offset) || at("NAMES", offset) ||
      at("ROLE", offset) || (at("SESSION", offset) && at("AUTHORIZATION", offset + 1)) ||
      (at("TIME", offset) && at("ZONE", offset + 1))) return true;
  const auto &parameter = tokens_[std::min(cursor_ + offset, tokens_.size() - 1)];
  if (parameter.kind == TokenKind::Identifier && asciiUpper(parameter.value) == "SEARCH_PATH") return true;
  while (at(".", offset + 1) && offset < 15) offset += 2;
  const auto next = cursor_ + offset + 1;
  return at("TO", offset + 1) || at("=", offset + 1) ||
         (nameCompletionProbe_ && next < tokens_.size() && tokens_[next].range.begin == nameCompletionProbe_->offset);
}
ModelStatement PostgreSQLParser::sessionStatement() {
  if (at("LISTEN") || at("NOTIFY") || at("UNLISTEN")) return notificationStatement();
  const auto stmtBegin = current().range.begin;
  std::optional<PgRuntimeSetting::SystemOptions> system;
  if (eat("ALTER")) {
    auto &scope = system.emplace();
    scope.origin.begin = previous().range.begin;
    expect("SYSTEM");
    if (!context_.options.postgresAtLeast(9))
      fail("ALTER SYSTEM requires PostgreSQL 9.4 or later", DiagnosticCode::UnsupportedVersion);
    const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PolarDbAlterSystemOptions);
    const auto offer = [&](std::initializer_list<const char *> candidates) {
      if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), candidates.begin(), candidates.end());
      nameCompletionProbe_->keywordPunctuation = true;
    };
    if (status == FeatureStatus::Available) {
      offer({"FOR CLUSTER"});
      if (eat("FOR")) {
        const auto begin = previous().range.begin;
        offer({"CLUSTER"});
        expect("CLUSTER");
        scope.cluster = SourceRange{begin, previous().range.end};
      }
      offer({"RELOAD"});
      if (eat("RELOAD")) scope.reload = previous().range;
      offer({"FORCE"});
      if (eat("FORCE")) scope.force = previous().range;
    } else if (at("FOR") || at("RELOAD") || at("FORCE")) {
      fail("ALTER SYSTEM FOR CLUSTER, RELOAD and FORCE require PolarDB PostgreSQL 15 or later",
           status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax);
    }
    scope.origin.end = previous().range.end;
    offer({"SET", "RESET"});
    if (!at("SET") && !at("RESET")) fail("ALTER SYSTEM requires SET or RESET");
  }
  const bool set = at("SET");
  const std::size_t offset = set && !system && (at("LOCAL", 1) || (at("SESSION", 1) && !at("AUTHORIZATION", 2))) ? 2 : 1;
  const auto &parameter = tokens_[std::min(cursor_ + offset, tokens_.size() - 1)];
  if (context_.dialect == Dialect::MonetDb && !system && set &&
      (at("CURRENT_SCHEMA", offset) || (at("SCHEMA", offset) && !at("=", offset + 1)))) {
    expect("SET");
    if (!eat("SCHEMA")) expect("CURRENT_SCHEMA");
    const auto name = referencedName(NameCompletionKind::Schema);
    if (name.size() != 1 || (current().kind != TokenKind::End && !at(";")))
      fail("MonetDB SET SCHEMA requires one unqualified schema identifier");
    ModelStatement statement;
    statement.kind = StatementKind::UseSchema;
    statement.useSchema = canon(name.front());
    return statement;
  }
  if (!system && !at(".", offset + 1) && (asciiUpper(parameter.value) == "SEARCH_PATH" ||
      (set && at("SCHEMA", offset) && !at("TO", offset + 1) && !at("=", offset + 1))))
    return searchPathStatement();

  ModelStatement statement;
  statement.kind = StatementKind::PostgresRuntimeSetting;
  CstSpanGuard rsCst(*this, cst::SyntaxKind::PostgresRuntimeSettingStatement, stmtBegin);
  auto setting = std::make_shared<PgRuntimeSetting>();
  setting->system = std::move(system);
  const bool persistent = setting->system.has_value();
  statement.mutExt().postgresRuntimeSetting = setting;
  if (eat("SHOW")) setting->action = PgSettingAction::Show;
  else if (eat("RESET")) setting->action = PgSettingAction::Reset;
  else {
    expect("SET");
    if (!persistent && eat("LOCAL")) setting->action = PgSettingAction::SetLocal;
    else if (offset == 2) eat("SESSION");
  }
  if (setting->action == PgSettingAction::Show && at("TABLES"))
    fail("SHOW TABLES is a MySQL statement, not a PostgreSQL run-time setting", DiagnosticCode::UnsupportedSyntax);
  setting->parameterOrigin.begin = current().range.begin;
  if (persistent && completionNameAhead()) nameCompletionProbe_->postgresSystemParameter = true;
  bool namesAlias = false;
  bool principalAlias = false;
  if (!set && eat("ALL")) {
    setting->form = PgSettingForm::All;
  } else if (!persistent && at("TIME") && at("ZONE", 1)) {
    take();
    take();
    setting->form = PgSettingForm::TimeZone;
    setting->parameter = {"timezone"};
  } else if (!persistent && at("SESSION") && at("AUTHORIZATION", 1)) {
    take();
    take();
    principalAlias = true;
    setting->parameter = {"session_authorization"};
  } else if (!persistent && !set && at("TRANSACTION") && at("ISOLATION", 1)) {
    take();
    take();
    expect("LEVEL");
    setting->parameter = {"transaction_isolation"};
  } else if (!persistent && set && at("ROLE") && !at("TO", 1) && !at("=", 1) && !at(".", 1)) {
    take();
    principalAlias = true;
    setting->parameter = {"role"};
  } else if (!persistent && set && at("NAMES") && !at("TO", 1) && !at("=", 1) && !at(".", 1)) {
    take();
    namesAlias = true;
    setting->parameter = {"client_encoding"};
  } else {
    do {
      if (setting->parameter.size() >= 8)
        fail("PostgreSQL parameter name exceeds the identifier depth limit", DiagnosticCode::ResourceLimit);
      const auto part = namePart();
      setting->parameter.push_back(canonicalIdentifier(context_.dialect, part.text, false));
    } while (eat("."));
  }
  setting->parameterOrigin.end = previous().range.end;
  const auto &parameters = setting->parameter;
  if (persistent && parameters.size() == 1) {
    const auto &name = parameters.front();
    if (name == "data_directory" || name == "config_file" || name == "allow_alter_system" ||
        name == "server_encoding" || name == "server_version" || name == "server_version_num" ||
        name == "role" || name == "session_authorization")
      if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, setting->parameterOrigin,
                                        "this parameter cannot be changed with ALTER SYSTEM"});
  }
  const bool variableConflict = setting->form == PgSettingForm::Parameter &&
      ((parameters.size() == 2 && parameters[0] == "plpgsql" && parameters[1] == "variable_conflict") ||
       (parameters.size() == 1 && parameters.front() == "plpgsql.variable_conflict"));
  if (variableConflict && setting->action != PgSettingAction::Show)
    setting->routineNamePolicy.emplace();
  if (setting->form == PgSettingForm::Parameter && parameters.size() == 1 &&
      parameters.front() == polarSkipPartitionValidationParameter &&
      featureStatus(context_.dialect, context_.options, SqlFeature::PolarDbSkipPartitionConstraintValidation) == FeatureStatus::Available)
    setting->polarPartitionValidation.emplace();
  if (!set) return statement;
  const bool zone = setting->form == PgSettingForm::TimeZone;
  if (!zone && !namesAlias && !principalAlias && !eat("TO") && !eat("=")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
    fail("expected TO or = after the PostgreSQL parameter name");
  }
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = zone ? std::vector<std::string>{"DEFAULT", "LOCAL", "INTERVAL"}
        : namesAlias ? std::vector<std::string>{"DEFAULT"}
        : principalAlias ? std::vector<std::string>{setting->parameter.front() == "role" ? "NONE" : "DEFAULT"}
                         : std::vector<std::string>{"DEFAULT"};
    if (!zone && !namesAlias && !principalAlias && setting->parameter.size() == 1) {
      const auto &parameter = setting->parameter.front();
      if (parameter == "jit" || parameter == "enable_seqscan" || parameter == "standard_conforming_strings" ||
          setting->polarPartitionValidation || context_.options.extension == SqlExtension::Redshift)
        nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"ON", "OFF"});
    }
    if (variableConflict)
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(),
                                            {"ERROR", "USE_VARIABLE", "USE_COLUMN"});
  }
  const bool defaultAllowed = !principalAlias || setting->parameter.front() != "role";
  const bool implicitDefault = namesAlias && (at(";") || current().kind == TokenKind::End);
  if (implicitDefault || (defaultAllowed && eat("DEFAULT")) || (zone && eat("LOCAL"))) {
    const auto range = implicitDefault ? SourceRange{setting->parameterOrigin.end, setting->parameterOrigin.end} : previous().range;
    setting->values.push_back({PgSettingValueKind::Default, {}, range});
  } else if (!zone && !namesAlias && !principalAlias && at("NULL")) {
    if (!context_.options.postgresAtLeast(19))
      fail("an empty SET list written as NULL requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    setting->values.push_back({PgSettingValueKind::EmptyList, {}, take().range});
  } else if (namesAlias) {
    if (current().kind != TokenKind::String) fail("PostgreSQL SET NAMES requires a string literal or DEFAULT");
    const auto value = take();
    setting->values.push_back({PgSettingValueKind::Text, value.value, value.range});
  } else if (principalAlias) {
    const auto &token = current();
    if (token.kind != TokenKind::String && token.kind != TokenKind::Identifier &&
        (token.kind != TokenKind::Word || postgresKeywordClass(asciiUpper(token.value)) == PostgreSqlKeywordClass::Reserved))
      fail("expected a PostgreSQL authorization identifier");
    setting->values.push_back(runtimeSettingValue(false));
  } else {
    do {
      if (setting->values.size() >= 256)
        fail("PostgreSQL setting value count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      setting->values.push_back(runtimeSettingValue(zone));
    } while (!zone && eat(","));
  }
  const auto reportPolicy = [&](SourceRange where, const char *message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, where, message});
  };
  if (variableConflict) {
    if (setting->values.size() != 1) {
      reportPolicy(setting->values.at(1).origin, "plpgsql.variable_conflict accepts one value");
    } else {
      const auto &value = setting->values.front();
      const auto name = asciiUpper(value.value);
      if (value.kind == PgSettingValueKind::Text && name == "USE_VARIABLE")
        setting->routineNamePolicy->value = LocalNamePolicy::PreferLocals;
      else if (value.kind == PgSettingValueKind::Text && name == "USE_COLUMN")
        setting->routineNamePolicy->value = LocalNamePolicy::PreferColumns;
      else if (value.kind == PgSettingValueKind::Text && name == "ERROR")
        setting->routineNamePolicy->value = LocalNamePolicy::ErrorOnConflict;
      else if (value.kind != PgSettingValueKind::Default)
        reportPolicy(value.origin, "plpgsql.variable_conflict requires error, use_variable, use_column or DEFAULT");
    }
  }
  if (auto &policy = setting->polarPartitionValidation) {
    if (setting->values.size() != 1) {
      reportPolicy(setting->values.at(1).origin, "PolarDB partition constraint policy accepts one Boolean value");
    } else if (const auto &value = setting->values.front(); value.kind != PgSettingValueKind::Default) {
      policy->skip = partitionValidationSwitch(value);
      if (!policy->skip)
        reportPolicy(value.origin, "PolarDB partition constraint policy requires a Boolean value or DEFAULT");
    }
  }
  if (context_.options.postgresMajor && context_.options.postgresAtLeast(19) &&
      setting->parameter.size() == 1 && setting->parameter.front() == "standard_conforming_strings" &&
      setting->values.size() == 1) {
    const auto &value = setting->values.front();
    const auto text = asciiUpper(value.value);
    if ((text == "OFF" || text == "FALSE" || text == "NO" || text == "0") &&
        analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::UnsupportedVersion, value.origin,
          "PostgreSQL 19 and later require standard_conforming_strings to remain enabled"});
  }
  return statement;
}
ModelStatement PostgreSQLParser::notificationStatement() {
  const auto cstBegin = current().range.begin;
  ModelStatement statement;
  auto notification = std::make_shared<BasicPgNotification<std::string>>();
  if (eat("LISTEN")) statement.kind = StatementKind::PostgresListen;
  else if (eat("NOTIFY")) statement.kind = StatementKind::PostgresNotify;
  else {
    expect("UNLISTEN");
    statement.kind = StatementKind::PostgresUnlisten;
  }
  CstSpanGuard cst(*this, statement.kind == StatementKind::PostgresListen ? cst::SyntaxKind::PostgresListenStatement : statement.kind == StatementKind::PostgresNotify ? cst::SyntaxKind::PostgresNotifyStatement : cst::SyntaxKind::PostgresUnlistenStatement, cstBegin);
  if (statement.kind != StatementKind::PostgresUnlisten || !eat("*"))
    notification->channel = canon(namePart());
  if (statement.kind == StatementKind::PostgresNotify && eat(",")) {
    if (current().kind != TokenKind::String)
      fail("NOTIFY requires a string literal payload");
    auto payload = take();
    notification->payloadOrigin = payload.range;
    notification->payload = std::move(payload.value);
  }
  statement.mutExt().postgresNotification = std::move(notification);
  return statement;
}
PgSettingValue PostgreSQLParser::runtimeSettingValue(bool zone) {
  PgSettingValue value;
  value.origin.begin = current().range.begin;
  if (zone && eat("INTERVAL")) {
    value.kind = PgSettingValueKind::Interval;
    if (eat("(")) {
      int precision = 0;
      const auto &token = current();
      const auto *end = token.value.data() + token.value.size();
      const auto result = std::from_chars(token.value.data(), end, precision);
      if (token.kind != TokenKind::Number || result.ec != std::errc{} || result.ptr != end)
        fail("expected an integer time zone interval precision");
      value.intervalPrecision = precision;
      take();
      expect(")");
    }
    if (current().kind != TokenKind::String) fail("expected a time zone interval string literal");
    value.value = take().value;
    if (!value.intervalPrecision && eat("HOUR")) {
      value.intervalFields = PgSettingIntervalFields::Hour;
      if (eat("TO")) {
        expect("MINUTE");
        value.intervalFields = PgSettingIntervalFields::HourToMinute;
      }
    }
  } else if (current().kind == TokenKind::Number || at("+") || at("-")) {
    value.kind = PgSettingValueKind::Number;
    if (at("+") || at("-")) value.value = take().value;
    if (current().kind != TokenKind::Number) fail("expected a numeric PostgreSQL setting value");
    value.value += take().value;
  } else if (current().kind == TokenKind::String) {
    value.value = take().value;
  } else {
    const auto &token = current();
    const bool bare = token.kind == TokenKind::Word && postgresKeywordClass(asciiUpper(token.value)) != PostgreSqlKeywordClass::Reserved;
    if (token.kind != TokenKind::Identifier && !bare && (zone || (!at("TRUE") && !at("FALSE") && !at("ON"))))
      fail("expected a PostgreSQL setting value");
    const auto part = take();
    value.value = canonicalIdentifier(context_.dialect, part.value, part.kind == TokenKind::Identifier);
  }
  value.origin.end = previous().range.end;
  return value;
}
ModelStatement PostgreSQLParser::searchPathStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::PostgresSearchPathStatement, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::PostgresSearchPath;
  auto setting = std::make_shared<PgSearchPath>();
  statement.mutExt().postgresSearchPath = setting;
  if (eat("SHOW")) setting->action = PgSearchPathAction::Show;
  else if (eat("RESET")) setting->action = PgSearchPathAction::Reset;
  else {
    expect("SET");
    if (eat("LOCAL")) setting->action = PgSearchPathAction::SetLocal;
    else eat("SESSION");
  }
  if (eat("SCHEMA")) {
    if (current().kind != TokenKind::String)
      fail("PostgreSQL SET SCHEMA requires a string literal");
    setting->schemas.push_back({take().value});
    return statement;
  }
  take(); // SEARCH_PATH, as recognized by sessionStatementAhead().
  if (setting->action == PgSearchPathAction::Show || setting->action == PgSearchPathAction::Reset)
    return statement;
  if (!eat("TO") && !eat("=")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
    fail("expected TO or = after search_path");
  }
  if (eat("DEFAULT")) {
    setting->useDefault = true;
    return statement;
  }
  if (at("NULL")) {
    if (!context_.options.postgresAtLeast(19))
      fail("an empty SET list written as NULL requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    take();
    return statement;
  }
  do {
    if (setting->schemas.size() >= 64)
      fail("search_path schema count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) nameCompletionProbe_->postgresSearchPathSchema = true;
    if (current().kind == TokenKind::Number || at("+") || at("-")) {
      const auto sign = at("+") || at("-") ? take().value : "";
      if (current().kind != TokenKind::Number) fail("expected a numeric search_path value");
      setting->schemas.push_back({sign + take().value, true});
    } else if (current().kind == TokenKind::String) {
      setting->schemas.push_back({take().value});
    } else {
      const auto part = namePart(at("TRUE") || at("FALSE") || at("ON"));
      setting->schemas.push_back({canonicalIdentifier(context_.dialect,
          part.text, part.quoted)});
    }
  } while (eat(","));
  return statement;
}
ModelStatement PostgreSQLParser::triggerStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::TriggerClause, current().range.begin);
  ModelStatement result;
  result.kind = StatementKind::Trigger;
  auto trigger = std::make_shared<ModelTrigger>();
  auto native = std::make_shared<BasicPostgresTrigger<std::string, std::vector<std::string>>>();
  const auto keywords = [&](std::initializer_list<const char *> choices) {
    if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin)
      nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  const auto invalid = [&](const char *message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, previous().range, message});
  };
  const auto relation = [&](std::vector<std::string> &target, SourceRange &origin) {
    origin.begin = current().range.begin;
    target = canon(referencedName(NameCompletionKind::Table));
    origin.end = previous().range.end;
  };
  trigger->drop = eat("DROP");
  if (!trigger->drop) {
    expect("CREATE");
    if (eat("OR")) {
      expect("REPLACE");
      native->replace = true;
      if (context_.options.extension != SqlExtension::OpenGauss && !context_.options.postgresAtLeast(14))
        fail("CREATE OR REPLACE TRIGGER requires PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
    }
    native->constraint = eat("CONSTRAINT");
    if (native->constraint && native->replace)
      invalid("CREATE OR REPLACE CONSTRAINT TRIGGER is unavailable");
  }
  expect("TRIGGER");
  if (trigger->drop && eat("IF")) {
    expect("EXISTS");
    trigger->ifGuard = true;
  }
  trigger->name = {canon(namePart())};
  if (trigger->drop) {
    expect("ON");
    relation(trigger->target, trigger->targetOrigin);
    if (eat("CASCADE")) native->cascade = true;
    else if (eat("RESTRICT")) native->cascade = false;
    trigger->postgres = std::move(native);
    result.trigger = std::move(trigger);
    return result;
  }
  keywords(native->constraint ? std::initializer_list<const char *>{"AFTER"}
                              : std::initializer_list<const char *>{"BEFORE", "AFTER", "INSTEAD OF"});
  if (eat("BEFORE")) trigger->timing = TriggerTiming::Before;
  else if (eat("AFTER")) trigger->timing = TriggerTiming::After;
  else {
    expect("INSTEAD");
    expect("OF");
    trigger->timing = TriggerTiming::InsteadOf;
  }
  do {
    keywords({"INSERT", "UPDATE", "DELETE", "TRUNCATE"});
    TriggerEvent event;
    if (eat("INSERT")) event = TriggerEvent::Insert;
    else if (eat("DELETE")) event = TriggerEvent::Delete;
    else if (eat("TRUNCATE")) event = TriggerEvent::Truncate;
    else {
      expect("UPDATE");
      event = TriggerEvent::Update;
    }
    if (std::find(native->events.begin(), native->events.end(), event) != native->events.end())
      invalid("duplicate trigger event");
    else
      native->events.push_back(event);
    if (event == TriggerEvent::Update && eat("OF")) {
      do {
        if (trigger->updateColumns.size() >= context_.options.limits.columnsPerQuery)
          fail("trigger column limit exceeded", DiagnosticCode::ResourceLimit);
        const auto col = namePart(); trigger->updateColumns.push_back(canon(col)); trigger->updateColumnOrigins.push_back(col.range);
      } while (eat(","));
    }
  } while (eat("OR"));
  trigger->event = native->events.front();
  expect("ON");
  relation(trigger->target, trigger->targetOrigin);
  if (nameCompletionProbe_ &&
      std::any_of(trigger->updateColumnOrigins.begin(), trigger->updateColumnOrigins.end(), [&](const auto &range) {
        return range.begin == nameCompletionProbe_->offset;
      })) {
    auto &site = *nameCompletionProbe_;
    site.kind = NameCompletionKind::TableColumn;
    site.columnTable = trigger->target;
    site.columnAlias = site.columnTable.back();
  }
  if (native->constraint) {
    if (eat("FROM")) relation(native->referencedTable, native->referencedTableOrigin);
    if (eat("NOT")) {
      expect("DEFERRABLE");
      native->deferrable = false;
    } else if (eat("DEFERRABLE")) native->deferrable = true;
    if (eat("INITIALLY")) {
      if (eat("DEFERRED")) native->initiallyDeferred = true;
      else {
        expect("IMMEDIATE");
        native->initiallyDeferred = false;
      }
      if (native->initiallyDeferred.value() && !native->deferrable.value_or(true))
        invalid("INITIALLY DEFERRED requires a deferrable constraint trigger");
    }
  }
  const auto hasEvent = [&](TriggerEvent event) {
    return std::find(native->events.begin(), native->events.end(), event) != native->events.end();
  };
  if (eat("REFERENCING")) {
    if (native->constraint || trigger->timing != TriggerTiming::After ||
        native->events.size() != 1 || hasEvent(TriggerEvent::Truncate) ||
        !trigger->updateColumns.empty())
      invalid("transition tables require a single AFTER event without an UPDATE OF list or constraint");
    do {
      const bool oldRow = eat("OLD");
      if (!oldRow) expect("NEW");
      expect("TABLE");
      eat("AS");
      auto alias = canon(namePart());
      if ((oldRow && hasEvent(TriggerEvent::Insert)) || (!oldRow && hasEvent(TriggerEvent::Delete)) ||
          std::any_of(native->transitionTables.begin(), native->transitionTables.end(),
              [&](const auto &entry) { return entry.oldRow == oldRow || entry.name == alias; }))
        invalid("invalid or duplicate transition table for this trigger event");
      native->transitionTables.push_back({oldRow, std::move(alias)});
    } while (at("OLD") || at("NEW"));
  }
  if (eat("FOR")) {
    eat("EACH");
    keywords({"ROW", "STATEMENT"});
    trigger->explicitRow = eat("ROW");
    if (!trigger->explicitRow) expect("STATEMENT");
  }
  if (const auto order = parsePostgresTriggerOrderKeyword(current())) {
    take();
    trigger->order = *order;
    trigger->relativeTrigger = canon(namePart());
  }
  if (native->constraint && (!trigger->explicitRow || trigger->timing != TriggerTiming::After))
    invalid("constraint triggers require AFTER ... FOR EACH ROW");
  if (trigger->timing == TriggerTiming::InsteadOf &&
      (!trigger->explicitRow || !trigger->updateColumns.empty() || hasEvent(TriggerEvent::Truncate)))
    invalid("INSTEAD OF triggers require row events without an UPDATE OF list");
  if (trigger->explicitRow && hasEvent(TriggerEvent::Truncate))
    invalid("TRUNCATE triggers must be statement-level");
  if (eat("WHEN")) {
    if (trigger->timing == TriggerTiming::InsteadOf)
      invalid("INSTEAD OF triggers cannot include a WHEN condition");
    expect("(");
    const auto conditionStart = current().range.begin;
    const auto noteWhenScope = [&] {
      if (!nameCompletionProbe_ || nameCompletionProbe_->offset < conditionStart ||
          nameCompletionProbe_->offset > current().range.begin) return;
      auto &site = nameCompletionProbe_->postgresTriggerWhen.emplace();
      site.table = trigger->target;
      site.oldRow = trigger->explicitRow && !hasEvent(TriggerEvent::Insert);
      site.newRow = trigger->explicitRow && !hasEvent(TriggerEvent::Delete);
    };
    struct PredicateContext {
      bool &active;
      explicit PredicateContext(bool &flag) : active(flag) { active = true; }
      ~PredicateContext() { active = false; }
    } predicate(postgresTriggerPredicate_);
    try {
      trigger->when = expression();
    } catch (const ParseFailure &) {
      noteWhenScope();
      throw;
    }
    noteWhenScope();
    requireScalar(trigger->when);
    expect(")");
  }
  expect("EXECUTE");
  if (context_.options.postgresAtLeast(11))
    keywords({"FUNCTION", "PROCEDURE"});
  else
    keywords({"PROCEDURE"});
  native->useProcedureKeyword = eat("PROCEDURE");
  if (!native->useProcedureKeyword) {
    expect("FUNCTION");
    if (!context_.options.postgresAtLeast(11))
      fail("EXECUTE FUNCTION requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
  }
  native->functionOrigin.begin = current().range.begin;
  native->function = canon(referencedName(NameCompletionKind::TriggerFunction));
  native->functionOrigin.end = previous().range.end;
  expect("(");
  if (!eat(")")) {
    do {
      if (native->arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("trigger argument limit exceeded", DiagnosticCode::ResourceLimit);
      const auto kind = current().kind;
      if (kind == TokenKind::String || kind == TokenKind::Number || kind == TokenKind::Identifier ||
          (kind == TokenKind::Word && nameToken())) {
        auto argument = take();
        native->arguments.push_back(argument.kind == TokenKind::Word
            ? canonicalIdentifier(context_.dialect, argument.value, false) : std::move(argument.value));
      } else {
        fail("trigger arguments must be literal strings, numbers or identifiers");
      }
    } while (eat(","));
    expect(")");
  }
  trigger->postgres = std::move(native);
  result.trigger = std::move(trigger);
  return result;
}
int PostgreSQLParser::optionInteger(int max) {
  const bool negative = eat("-");
  if (!negative) eat("+");
  const auto &token = current();
  if (token.kind != TokenKind::Number) fail("expected an integer PostgreSQL option value");
  const auto *end = token.value.data() + token.value.size();
  int value = 0;
  const auto parsed = std::from_chars(token.value.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value > max || (negative && value != 0))
    fail("PostgreSQL option integer is outside its accepted range", DiagnosticCode::InvalidQueryShape);
  take();
  return value;
}
bool PostgreSQLParser::optionBoolean() {
  if (at(",") || at(")")) return true;
  if (current().kind == TokenKind::Number || at("+") || at("-")) return optionInteger(1) != 0;
  const auto word = asciiUpper(current().value);
  if ((current().kind != TokenKind::Word && current().kind != TokenKind::String &&
       current().kind != TokenKind::Identifier) ||
      (word != "TRUE" && word != "ON" && word != "FALSE" && word != "OFF"))
    fail("expected TRUE, FALSE, ON, OFF, 0, or 1 for this PostgreSQL option");
  take();
  return word == "TRUE" || word == "ON";
}
ModelStatement Parser::defaultCopyStatement() {
  fail("COPY requires the PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
}
ModelStatement PostgreSQLParser::copyStatement() {
  CstSpanGuard cst(*this, cst::SyntaxKind::CopyStatement, current().range.begin);
  expect("COPY");
  ModelStatement result;
  result.kind = StatementKind::Copy;
  auto copy = std::make_shared<ModelCopy>();
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto jsonStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresCopyJson);
  const auto requireJsonOptions = [&] {
    if (jsonStatus == FeatureStatus::RequiresNewerVersion)
      fail("COPY FORMAT JSON and FORCE_ARRAY require PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    if (jsonStatus == FeatureStatus::Unavailable)
      fail("COPY JSON options are unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
  };
  const auto columns = [&](std::vector<std::string> &list, std::vector<SourceRange> &origins) {
    do {
      syntaxNode();
      if (result.target) noteTableColumn(*result.target);
      const auto col = namePart(); list.push_back(canon(col)); origins.push_back(col.range);
    } while (eat(","));
    expect(")");
  };
  if (eat("(")) {
    result.source = nestedQuery();
    expect(")");
  } else {
    ModelTable target;
    target.sourceRange.begin = current().range.begin;
    setTableName(target, context_.dialect, referencedName(NameCompletionKind::Relation));
    target.sourceRange.end = previous().range.end;
    if (target.name.size() > 3) fail("COPY table name has too many qualifiers");
    result.target = std::move(target);
    if (eat("(")) columns(copy->columns, copy->columnOrigins);
  }
  if (result.source) offer({"TO"});
  else offer({"FROM", "TO"});
  if (eat("FROM")) {
    if (result.source) fail("COPY FROM requires a table destination");
  } else {
    expect("TO");
    copy->direction = CopyDirection::To;
  }
  if (current().kind == TokenKind::String || at("PROGRAM"))
    fail("COPY syntax support covers client STDIN and STDOUT transfers", DiagnosticCode::UnsupportedSyntax);
  const bool from = copy->direction == CopyDirection::From;
  offer({from ? "STDIN" : "STDOUT"});
  expect(from ? "STDIN" : "STDOUT");
  if (from) offer({"WITH", "WHERE"});
  else offer({"WITH"});
  const bool with = eat("WITH");
  if (with || at("(")) {
    expect("(");
    std::set<std::string> seen;
    const auto text = [&](bool nameAllowed, bool format = false) {
      const auto &arg = current();
      if (arg.kind != TokenKind::String && (!nameAllowed || (arg.kind != TokenKind::Word && arg.kind != TokenKind::Identifier)))
        fail("expected a COPY option value");
      auto value = arg.kind == TokenKind::Word ? canonicalIdentifier(Dialect::PostgreSQL, arg.value, false) : arg.value;
      if (format && value == "json") requireJsonOptions();
      take();
      return value;
    };
    do {
      syntaxNode();
      if (completionNameAhead()) {
        const auto add = [&](std::string_view name) {
          if (!seen.count(std::string(name))) nameCompletionProbe_->keywords.emplace_back(name);
        };
        const auto format = copy->format;
        const bool json = format == CopyFormat::Json;
        add("FORMAT");
        add("ENCODING");
        if (!json && format != CopyFormat::Binary) {
          add("HEADER");
          add("DELIMITER");
          add("NULL");
        }
        if (!format || format == CopyFormat::Csv) {
          add("QUOTE");
          add("ESCAPE");
          if (from) {
            add("FORCE_NULL");
            add("FORCE_NOT_NULL");
          } else add("FORCE_QUOTE");
        }
        if (from) add("FREEZE");
        else if (jsonStatus == FeatureStatus::Available && (!format || json)) add("FORCE_ARRAY");
      }
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
        fail("expected a COPY option");
      if (current().kind == TokenKind::Identifier &&
          current().value != canonicalIdentifier(Dialect::PostgreSQL, current().value, false))
        fail("unrecognized PostgreSQL COPY option", DiagnosticCode::InvalidQueryShape);
      const auto name = asciiUpper(current().value);
      if (!seen.insert(name).second) fail("COPY option appears more than once", DiagnosticCode::InvalidQueryShape);
      if (name == "FORCE_ARRAY") requireJsonOptions();
      const auto optionRange = take().range;
      if (name == "FORMAT") {
        if (!from && jsonStatus == FeatureStatus::Available) offer({"TEXT", "CSV", "BINARY", "JSON"});
        else offer({"TEXT", "CSV", "BINARY"});
        copy->formatOrigin = current().range;
        const auto format = text(true, true);
        if (format == "text") copy->format = CopyFormat::Text;
        else if (format == "csv") copy->format = CopyFormat::Csv;
        else if (format == "binary") copy->format = CopyFormat::Binary;
        else if (format == "json") copy->format = CopyFormat::Json;
        else fail("unknown PostgreSQL COPY format", DiagnosticCode::InvalidQueryShape);
      } else if (name == "FORCE_ARRAY") {
        offer({"TRUE", "FALSE"});
        copy->forceArray = optionBoolean();
        copy->forceArrayOrigin = {optionRange.begin, previous().range.end};
      } else if (name == "FREEZE") copy->freeze = optionBoolean();
      else if (name == "HEADER") {
        if (at("MATCH")) { take(); copy->header = CopyHeader::Match; }
        else copy->header = optionBoolean() ? CopyHeader::Enabled : CopyHeader::Disabled;
      } else if (name == "DELIMITER") copy->delimiter = text(false);
      else if (name == "NULL") copy->nullMarker = text(false);
      else if (name == "QUOTE") copy->quote = text(false);
      else if (name == "ESCAPE") copy->escape = text(false);
      else if (name == "ENCODING") copy->encoding = text(true);
      else if (name == "FORCE_QUOTE" || name == "FORCE_NOT_NULL" || name == "FORCE_NULL") {
        if (name == "FORCE_QUOTE" && eat("*")) copy->forceQuoteAll = true;
        else {
          expect("(");
          if (name == "FORCE_QUOTE") columns(copy->forceQuote, copy->forceQuoteOrigins);
          else if (name == "FORCE_NOT_NULL") columns(copy->forceNotNull, copy->forceNotNullOrigins);
          else columns(copy->forceNull, copy->forceNullOrigins);
        }
      } else if (extraCopyOption(name, from, optionRange)) {
      } else fail("COPY option is not supported by the PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
    } while (eat(","));
    expect(")");
  }
  if (eat("WHERE")) {
    if (copy->direction == CopyDirection::To) fail("COPY WHERE requires COPY FROM");
    result.where = expression();
    requireScalar(result.where);
  }
  result.copy = std::move(copy);
  return result;
}
std::optional<Diagnostic> copyOptionError(const ModelCopy &options, SourceRange origin) {
  const bool csv = options.format == CopyFormat::Csv, binary = options.format == CopyFormat::Binary;
  const bool json = options.format == CopyFormat::Json;
  const bool from = options.direction == CopyDirection::From;
  const bool forceQuote = options.forceQuoteAll || !options.forceQuote.empty();
  const bool forceInput = !options.forceNotNull.empty() || !options.forceNull.empty();
  const auto invalid = [&](const char *message, SourceRange option = {}) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, option.end ? option : origin, message};
  };
  if (options.header == CopyHeader::Match && !from) return invalid("COPY HEADER MATCH requires COPY FROM");
  if (json && from) return invalid("COPY FORMAT JSON requires COPY TO", options.formatOrigin);
  if (options.forceArray.value_or(false) && !json)
    return invalid("COPY FORCE_ARRAY requires FORMAT JSON", options.forceArrayOrigin);
  if (options.freeze.value_or(false) && !from) return invalid("COPY FREEZE requires COPY FROM");
  if ((binary || json) && (options.delimiter || options.nullMarker ||
      (options.header && options.header != CopyHeader::Disabled)))
    return invalid(json ? "JSON COPY does not allow DELIMITER, NULL, or an enabled HEADER"
                        : "binary COPY does not allow DELIMITER, NULL, or an enabled HEADER",
                   options.formatOrigin);
  if (!csv && (options.quote || options.escape || forceQuote || forceInput))
    return invalid("COPY QUOTE, ESCAPE and FORCE options require CSV format");
  if (forceQuote && from) return invalid("COPY FORCE_QUOTE requires COPY TO");
  if (forceInput && !from) return invalid("COPY FORCE_NULL and FORCE_NOT_NULL require COPY FROM");
  const auto delimiter = options.delimiter.value_or(csv ? "," : "\t");
  const auto quote = options.quote.value_or("\"");
  const auto oneCharacter = [](const std::string &value) {
    return std::count_if(value.begin(), value.end(), [](unsigned char byte) { return (byte & 0xc0) != 0x80; }) == 1;
  };
  const auto endOfLine = [](const auto &value) { return value.find_first_of("\r\n") != std::string::npos; };
  if (!oneCharacter(delimiter) || endOfLine(delimiter))
    return invalid("COPY delimiter must be one character other than a line break");
  if (!csv && delimiter.size() == 1 && std::string_view("\\.abcdefghijklmnopqrstuvwxyz0123456789").find(delimiter[0]) != std::string_view::npos)
    return invalid("COPY text delimiter conflicts with backslash escaping");
  if (csv && (!oneCharacter(quote) || !oneCharacter(options.escape.value_or(quote)) || delimiter == quote))
    return invalid("COPY CSV quote and escape must each be one character, and quote must differ from delimiter");
  if (options.nullMarker && (endOfLine(*options.nullMarker) || options.nullMarker->find(delimiter) != std::string::npos ||
      (csv && options.nullMarker->find(quote) != std::string::npos)))
    return invalid("COPY NULL marker cannot contain a delimiter, quote, or line break");
  return {};
}
ModelStatement Parser::defaultVacuumStatement() {
  fail("VACUUM syntax is only modeled for PostgreSQL", DiagnosticCode::UnsupportedSyntax);
}
ModelStatement PostgreSQLParser::vacuumStatement() {
  const auto cstBegin = current().range.begin; const bool analyze = eat("ANALYZE") || eat("ANALYSE");
  CstSpanGuard cst(*this, analyze ? cst::SyntaxKind::PostgresAnalyzeStatement : cst::SyntaxKind::VacuumStatement, cstBegin);
  if (!analyze) expect("VACUUM");
  ModelStatement statement;
  statement.kind = analyze ? StatementKind::PostgresAnalyze : StatementKind::Vacuum;
  auto vacuum = std::make_shared<ModelVacuum>();
  using Kind = VacuumOptionKind;
  if (analyze && at("(") && !context_.options.postgresAtLeast(11))
    fail("parenthesized ANALYZE options require PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
  if (eat("(")) {
    do {
      syntaxNode();
      if (analyze && completionNameAhead()) {
        auto &keywords = nameCompletionProbe_->keywords;
        keywords = {"VERBOSE"};
        if (context_.options.postgresAtLeast(12)) keywords.emplace_back("SKIP_LOCKED");
        if (context_.options.postgresAtLeast(16)) keywords.emplace_back("BUFFER_USAGE_LIMIT");
      }
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
        fail(analyze ? "expected an ANALYZE option" : "expected a VACUUM option");
      const auto begin = current().range.begin;
      if (current().kind == TokenKind::Identifier &&
          current().value != canonicalIdentifier(Dialect::PostgreSQL, current().value, false))
        fail("unrecognized PostgreSQL VACUUM option", DiagnosticCode::InvalidQueryShape);
      const auto option = asciiUpper(current().value);
      constexpr std::array kinds{Kind::Full, Kind::Freeze, Kind::Verbose, Kind::Analyze,
          Kind::DisablePageSkipping, Kind::SkipLocked, Kind::IndexCleanup, Kind::ProcessToast,
          Kind::Truncate, Kind::Parallel, Kind::BufferUsageLimit};
      const auto kind = std::find_if(kinds.begin(), kinds.end(), [&](auto k) {
        return option == vacuumOptionName(k);
      });
      if (analyze) {
        if (kind == kinds.end() ||
            (*kind != Kind::Verbose && *kind != Kind::SkipLocked && *kind != Kind::BufferUsageLimit))
          fail("unrecognized PostgreSQL ANALYZE option", DiagnosticCode::InvalidQueryShape);
        if ((*kind == Kind::SkipLocked && !context_.options.postgresAtLeast(12)) ||
            (*kind == Kind::BufferUsageLimit && !context_.options.postgresAtLeast(16)))
          fail("ANALYZE option is unavailable in this PostgreSQL version", DiagnosticCode::UnsupportedVersion);
      } else if (kind == kinds.end() || *kind == Kind::BufferUsageLimit) {
        const bool newer = option == "PROCESS_MAIN" || option == "BUFFER_USAGE_LIMIT" ||
            option == "SKIP_DATABASE_STATS" || option == "ONLY_DATABASE_STATS";
        fail("unrecognized PostgreSQL 15 VACUUM option", newer ? DiagnosticCode::UnsupportedSyntax
                                                               : DiagnosticCode::InvalidQueryShape);
      }
      take();
      VacuumOption out{*kind, {}, {begin, 0}};
      if (*kind == Kind::BufferUsageLimit) {
        if (current().kind != TokenKind::Number && current().kind != TokenKind::String && !at("+") && !at("-"))
          fail("ANALYZE BUFFER_USAGE_LIMIT requires a size");
        const auto size = maintenanceValue();
        if (!validPgAnalyzeBufferUsageLimit(size.value))
          maintenanceError(size.range, "ANALYZE BUFFER_USAGE_LIMIT must be 0 or between 128 kB and 16 GB");
        out.argument = size.value;
      } else if (*kind == Kind::Parallel) {
        out.argument = optionInteger(1024);
      } else if (!at(",") && !at(")")) {
        const auto value = asciiUpper(current().value);
        if (*kind == Kind::IndexCleanup && value == "AUTO" &&
            (current().kind == TokenKind::Word || current().kind == TokenKind::String ||
             current().kind == TokenKind::Identifier)) {
          take();
          out.argument = VacuumIndexCleanup::Auto;
        } else {
          const auto enabled = optionBoolean();
          if (*kind == Kind::IndexCleanup)
            out.argument = enabled ? VacuumIndexCleanup::Enabled : VacuumIndexCleanup::Disabled;
          else out.argument = enabled;
        }
      }
      out.origin.end = previous().range.end;
      vacuum->options.push_back(out);
    } while (eat(","));
    expect(")");
  } else if (analyze) {
    if (eat("VERBOSE")) {
      vacuum->legacyAnalyzeOptions = true;
      vacuum->options.push_back({Kind::Verbose, {}, previous().range});
    }
  } else {
    for (auto kind : {Kind::Full, Kind::Freeze, Kind::Verbose, Kind::Analyze}) {
      if (eat(vacuumOptionName(kind)) || (kind == Kind::Analyze && eat("ANALYSE")))
        vacuum->options.push_back({kind, {}, previous().range});
    }
  }
  if (!at(";") && current().kind != TokenKind::End) {
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      auto &target = vacuum->targets.emplace_back();
      if (at("ONLY") && (!analyze || !context_.options.postgresAtLeast(18)))
        fail(analyze ? "ANALYZE ONLY requires PostgreSQL 18 or later" :
                       "VACUUM ONLY requires PostgreSQL syntax newer than version 15",
             analyze ? DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax);
      target.only = analyze && eat("ONLY");
      const bool wrapped = target.only && eat("(");
      target.name = canon(referencedName(analyze ? NameCompletionKind::Relation : NameCompletionKind::Table));
      if (wrapped) expect(")");
      if (at("*") && (!analyze || !context_.options.postgresAtLeast(18)))
        fail(analyze ? "explicit ANALYZE inheritance requires PostgreSQL 18 or later" :
                       "explicit VACUUM inheritance requires PostgreSQL syntax newer than version 15",
             analyze ? DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax);
      target.descendants = analyze && eat("*");
      if (target.only && target.descendants)
        fail("ANALYZE ONLY cannot include descendants", DiagnosticCode::InvalidQueryShape);
      if (target.name.size() > 3) fail("maintenance target has too many qualifiers");
      if (eat("(")) {
        do {
          syntaxNode();
          noteTableColumn(target.name);
          const auto col = namePart(); target.columns.push_back(canon(col)); target.columnOrigins.push_back(col.range);
        } while (eat(","));
        expect(")");
      }
      target.origin = {begin, previous().range.end};
      if (analyze && at(",") && !context_.options.postgresAtLeast(11))
        fail("multiple ANALYZE targets require PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    } while (eat(","));
  }
  statement.vacuum = std::move(vacuum);
  return statement;
}
bool PostgreSQLParser::nameToken() const {
  if (current().kind==TokenKind::Identifier) return true;
  if (current().kind!=TokenKind::Word) return false;
  const auto kind=postgresKeywordClass(asciiUpper(current().value));
  return kind==PostgreSqlKeywordClass::Ordinary || kind==PostgreSqlKeywordClass::ColumnName;
}
bool PostgreSQLParser::functionNameToken() const {
  if (current().kind==TokenKind::Identifier) return true;
  if (current().kind!=TokenKind::Word) return false;
  const auto kind=postgresKeywordClass(asciiUpper(current().value));
  return kind==PostgreSqlKeywordClass::Ordinary || kind==PostgreSqlKeywordClass::TypeFunction;
}
bool PostgreSQLParser::typeNameToken() const {
  if (Parser::functionNameToken()) return true;
  if (current().kind!=TokenKind::Word) return false;
  const auto word = asciiUpper(current().value);
  if (context_.options.extension == SqlExtension::DuckDb &&
      (word == "ROW" || word == "MAP" || word == "STRUCT" || word == "UNION" || word == "LIST" || word == "ENUM"))
    return true;
  static constexpr std::array<std::string_view, 19> systemTypes{{"BIGINT","BIT","BOOLEAN","CHAR","CHARACTER","DEC","DECIMAL","FLOAT","INT","INTEGER","INTERVAL","JSON","NCHAR","NUMERIC","REAL","SMALLINT","TIME","TIMESTAMP","VARCHAR"}};
  static_assert(quesail::sql::compiler::isSortedWords(systemTypes));
  return quesail::sql::compiler::containsSortedWord(systemTypes, word);
}
bool PostgreSQLParser::bareProjectionAliasToken() const {
  if (current().kind==TokenKind::Identifier) return true;
  if (current().kind!=TokenKind::Word) return false;
  // PostgreSQL kwlist.h labels these AS_LABEL. Other words, including many
  // reserved expression keywords, are legal BareColLabel after a projection.
  return !postgresAliasNeedsAs(asciiUpper(current().value));
}
Parser::DdlGrammar PostgreSQLParser::ddlGrammar() const {
  DdlGrammar g;
  g.postgres = true;
  return g;
}
bool PostgreSQLParser::customTableOption(ModelDdl &ddl) {
  if (context_.options.extension == SqlExtension::OpenGauss &&
      (at("ENABLE") || at("DISABLE")) && at("ROW", 1) && at("MOVEMENT", 2)) {
    take(); take(); take();
    return true;
  }
  if (context_.options.extension == SqlExtension::OpenGauss && at("PARTITION") && at("BY", 1) &&
      (at("RANGE", 2) || at("LIST", 2) || at("HASH", 2))) {
    take(); take(); take();
    for (int g = 0; g < 2 && eat("("); ++g) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) --depth;
        take();
      }
    }
    return true;
  }
  if (!at("WITH") || !at("(", 1)) return false;
  if (!usesCoreSqlGrammar(context_.options.extension) &&
      context_.options.extension != SqlExtension::OpenGauss &&
      context_.options.extension != SqlExtension::DuckDb && context_.options.extension != SqlExtension::CockroachDb) return false;
  take();
  auto rawOpts = postgresIndexOptions(true);
  ddl.postgresIndexStorage.clear(); for (auto &o : rawOpts) ddl.postgresIndexStorage.push_back({canon(o.name), o.argument});
  return true;
}
void PostgreSQLParser::materializedViewOptions(ModelDdl &ddl) {
  // CREATE MATERIALIZED VIEW places its storage clauses between the column
  // list and AS: [ USING method ] [ WITH (storage_parameter) ] [ TABLESPACE name ].
  if (!usesCoreSqlGrammar(context_.options.extension) && context_.options.extension != SqlExtension::OpenGauss) return;
  CstSpanGuard cst(*this, cst::SyntaxKind::StorageClause, current().range.begin);
  if (eat("USING")) {
    auto method = namePart();
    ddl.postgresAccessMethod = canonicalIdentifier(
        context_.dialect, method.text, method.quoted);
  }
  if (eat("WITH")) { auto r = postgresIndexOptions(true); ddl.postgresIndexStorage.clear(); for (auto &o : r) ddl.postgresIndexStorage.push_back({canon(o.name), o.argument}); }
  if (eat("TABLESPACE")) {
    auto tablespace = namePart();
    ddl.tablespace = canonicalIdentifier(
        context_.dialect, tablespace.text, tablespace.quoted);
  }
}
Parser::DmlGrammar PostgreSQLParser::dmlGrammar() const {
  DmlGrammar g;
  g.updateFrom = true;
  g.deleteUsing = true;
  g.conflict = true;
  g.insertTargetAlias = true;
  g.returning = true;
  return g;
}
ExprId PostgreSQLParser::postfix(ExprId base) {
  for (;;) {
    const auto &input=astExpr(base);
    const auto begin=input.origin.begin;
    if (context_.options.extension == SqlExtension::DuckDb && eat("EXPORT_STATE")) continue;
    if (eat("::")) {
      base=castType(base,begin);
      continue;
    }
    if (at(".") && previous().range.end >= input.origin.end &&
        (input.kind == ExprKind::PostgresCompositeField || input.kind == ExprKind::Subquery ||
         input.kind == ExprKind::Subscript || input.kind == ExprKind::Parameter ||
         (previous().kind == TokenKind::Symbol && previous().value == ")" &&
          previous().range.end > input.origin.end)) &&
        hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::PostgresCompositeFields)) {
      take();
      if (eat("*")) { if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::PostgresCompositeWildcardExpr, {begin, previous().range.end}); return node(ExprKind::PostgresCompositeWildcard, {begin, previous().range.end}, {}, {}, {base}); }
      auto field = namePart(true); if (cstRecorder_ && field.range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::PostgresCompositeFieldExpr, {begin, field.range.end});
      base = node(ExprKind::PostgresCompositeField, {begin, field.range.end}, {}, {field}, {base});
      continue;
    }
    if (!at("[")) return base;
    if (context_.options.extension != SqlExtension::DuckDb && context_.options.extension != SqlExtension::CrateDb && context_.options.extension != SqlExtension::CockroachDb &&
        input.kind!=ExprKind::Name &&
        input.kind!=ExprKind::Parameter && input.kind!=ExprKind::Subquery &&
        input.kind!=ExprKind::PostgresCompositeField && previous().range.end<=input.origin.end)
      fail("a PostgreSQL subscript on this expression requires parentheses");
    auto access = makeExpr(ExprKind::Subscript,{begin,begin},{},{},{base});
    while (eat("[")) {
      if (access.value.size()>=context_.options.limits.nesting)
        fail("subscript nesting limit exceeded",DiagnosticCode::ResourceLimit);
      const bool lower=!at(":");
      if (lower) access.operands.push_back(expression());
      auto axis=SubscriptKind::Index;
      if (context_.options.extension == SqlExtension::OpenGauss && eat(",")) {
        access.operands.push_back(expression());
        axis=SubscriptKind::Range;
      } else if (eat(":")) {
        bool upper=!at("]") && !at(":");
        if (context_.options.extension == SqlExtension::DuckDb && at("-") && (at("]", 1) || at(":", 1))) { take(); upper = false; }
        if (upper) access.operands.push_back(expression());
        if (context_.options.extension == SqlExtension::DuckDb && eat(":") && !at("]")) (void)expression();
        axis=lower?(upper?SubscriptKind::Range:SubscriptKind::Lower):
                   (upper?SubscriptKind::Upper:SubscriptKind::Full);
      }
      access.value.push_back(static_cast<char>(axis));
      expect("]");
    }
    access.origin.end=previous().range.end; if (cstRecorder_ && access.origin.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::SubscriptExpr, {begin, access.origin.end});
    base=node(std::move(access));
  }
}
bool PostgreSQLParser::paginationPrimary(std::size_t begin,ExprId id) const {
  const auto symbol=[&](std::size_t i,std::string_view value) {
    return i<cursor_ && tokens_[i].kind==TokenKind::Symbol && tokens_[i].value==value;
  };
  std::size_t parentheses=0,brackets=0;
  bool enclosed=false,outerClosed=false;
  for (auto i=begin;i<cursor_;++i) {
    if (symbol(i,"(")) ++parentheses;
    else if (symbol(i,")")) {
      if (parentheses) --parentheses;
      if (!parentheses && symbol(begin,"(") && !outerClosed) {
        enclosed=i==cursor_-1;
        outerClosed=true;
      }
    } else if (symbol(i,"[")) ++brackets;
    else if (symbol(i,"]") && brackets) --brackets;
    else if (!parentheses && !brackets && symbol(i,"::")) return false;
  }
  if (enclosed) return true;
  const auto &e=astExpr(id);
  switch (e.kind) {
  case ExprKind::Binary:case ExprKind::LikeEscape:case ExprKind::Between:
  case ExprKind::In:case ExprKind::IsNull:case ExprKind::TruthTest:case ExprKind::Quantified:
  case ExprKind::Collate:
    return false;
  case ExprKind::Unary:
    return cursor_==begin+2 && (symbol(begin,"+") || symbol(begin,"-")) &&
        tokens_[begin+1].kind==TokenKind::Number;
  case ExprKind::Cast:
    return tokens_[begin].kind==TokenKind::Word && asciiUpper(tokens_[begin].value)=="CAST";
  default:return true;
  }
}
ExprId PostgreSQLParser::paginationValue(bool restricted) {
  const auto begin=cursor_;
  const auto value=expression();
  requireScalar(value);
  if (at(",") && context_.options.extension != SqlExtension::OpenGauss) fail("PostgreSQL pagination uses OFFSET rather than a comma-separated count");
  if (restricted && !paginationPrimary(begin,value))
    fail("FETCH and OFFSET ROWS require a primary expression, parentheses or a signed numeric literal");
  return value;
}
void PostgreSQLParser::selectPrefix(ModelStatement &s) {
  if (!hooks_.query.dialectRowSourceAhead) {
    hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool {
      const auto &self = static_cast<const PostgreSQLParser &>(p);
      return self.context_.dialect == Dialect::PostgreSQL &&
             usesCoreSqlGrammar(self.context_.options.extension) &&
             ((self.at("XMLTABLE") && self.at("(", 1)) ||
              (self.cursor_ + 1 < self.tokens_.size() &&
               postgresGraphTableTokenAhead(self.tokens_[self.cursor_], self.tokens_[self.cursor_ + 1])));
    };
    hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable {
      auto &self = static_cast<PostgreSQLParser &>(p);
      if (self.at("XMLTABLE")) return self.xmlTableRowSource();
      PostgresGraphTableOps ops{
          self.context_,
          self.tokens_,
          self.cursor_,
          [&](std::string_view w, std::size_t a) { return self.at(w, a); },
          [&](std::string_view w) { return self.eat(w); },
          [&](std::string_view w) { self.expect(w); },
          [&]() { return self.take(); },
          [&]() -> const Token & { return self.current(); },
          [&]() -> const Token & { return self.previous(); },
          [&](const std::string &m, DiagnosticCode c) { self.fail(m, c); },
          [&]() { return self.namePart(); },
          [&](NameCompletionKind k) { return self.referencedName(k); },
          [&]() { return self.expression(); },
          [&](ExprId e) { self.requireScalar(e); },
          [&](ModelExpression e) { return self.node(std::move(e)); },
          [&](ExprId id) -> const ModelExpression & { return self.astExpr(id); },
          [&](ModelStatement &&q) { return self.storeQuery(std::move(q)); },
          [&](ModelStatement &q, ModelRelation r) { return self.relation(q, std::move(r)); },
          [&](bool t) { return self.alias(t); },
          [&]() { self.syntaxNode(); }, self.cstRecorder_,
      };
      CstSpanGuard graphCst(self, cst::SyntaxKind::PostgresTableFunctionClause, self.current().range.begin); return parsePostgresGraphTable(ops);
    };
  }
  if (s.distinct && at("ON") && !usesCoreSqlGrammar(context_.options.extension) &&
      context_.options.extension != SqlExtension::DuckDb && context_.options.extension != SqlExtension::CockroachDb && context_.options.extension != SqlExtension::OpenGauss)
    fail("DISTINCT ON requires dialect-specific row selection rules", DiagnosticCode::UnsupportedSyntax);
  distinctOnClause(s);
}
void PostgreSQLParser::pagination(ModelStatement &s) {
  CstSpanGuard cst(*this, cst::SyntaxKind::LimitClause, current().range.begin);
  const auto note = [&](bool value, std::vector<std::string> choices) {
    if (!completionNameAhead() ||
        !hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::PostgresPaginationScope))
      return;
    if (value) nameCompletionProbe_->postgresPaginationValue = true;
    nameCompletionProbe_->postgresPageWords = std::move(choices);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  const auto limit = [&] {
    if (!eat("LIMIT")) return false;
    if (nameCompletionProbe_) note(true, {"ALL", "NULL"});
    if (!eat("ALL")) {
      if (context_.options.extension == SqlExtension::DuckDb && current().kind == TokenKind::Number &&
          at("%", 1) && (cursor_ + 2 >= tokens_.size() || tokens_[cursor_ + 2].kind == TokenKind::End ||
                         at(";", 2) || at(")", 2) || at("OFFSET", 2) ||
                         at("UNION", 2) || at("INTERSECT", 2) || at("EXCEPT", 2) || at("ORDER", 2))) {
        s.limit = primary();
        take();
      } else {
        s.limit = paginationValue();
      }
      if (context_.options.extension == SqlExtension::DuckDb) (void)(eat("%") || eat("PERCENT"));
      if (context_.options.extension == SqlExtension::OpenGauss && eat(",")) {
        s.offset = s.limit;
        s.limit = paginationValue();
      }
    }
    s.limitSyntax = LimitSyntax::LimitOffset;
    return true;
  };
  const auto offset = [&] {
    if (!eat("OFFSET")) return;
    if (nameCompletionProbe_) note(true, {"NULL"});
    const auto begin=cursor_;
    s.offset = paginationValue();
    if ((at("ROW") || at("ROWS")) && !paginationPrimary(begin,s.offset))
      fail("OFFSET ROWS requires a primary or parenthesized expression");
    if (!eat("ROW")) eat("ROWS");
    if (s.limitSyntax == LimitSyntax::None) s.limitSyntax = LimitSyntax::LimitOffset;
  };
  if (limit()) {
    offset();
    return;
  }
  offset();
  if (limit()) return;
  if (eat("FETCH")) {
    if (nameCompletionProbe_) note(false, {"FIRST", "NEXT"});
    if (!eat("FIRST")) expect("NEXT");
    if (nameCompletionProbe_) note(true, {"ROW ONLY", "ROWS ONLY", "NULL"});
    const bool omitted=(at("ROW") || at("ROWS")) && (at("ONLY",1) || at("WITH",1));
    s.limit=omitted?node(ExprKind::Number,current().range,"1",{}, {}):paginationValue(true);
    if (nameCompletionProbe_) note(false, {"ROW", "ROWS"});
    if (!eat("ROW")) expect("ROWS");
    const auto ties = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresFetchWithTies);
    const auto suggestTies = [&] {
      return ties == FeatureStatus::Available && !s.orderBy.empty() &&
             astExpr(s.limit).kind != ExprKind::Null &&
             std::none_of(s.rowLocks.begin(), s.rowLocks.end(), [](const auto &lock) {
               return lock.wait == RowLockWait::SkipLocked;
             });
    };
    if (nameCompletionProbe_) {
      std::vector<std::string> choices{"ONLY"};
      if (suggestTies()) choices.emplace_back("WITH TIES");
      note(false, std::move(choices));
    }
    if (eat("WITH")) {
      if (nameCompletionProbe_) {
        std::vector<std::string> choices;
        if (suggestTies()) choices.emplace_back("TIES");
        note(false, std::move(choices));
      }
      if (ties == FeatureStatus::RequiresNewerVersion)
        fail("FETCH WITH TIES requires PostgreSQL 13 or later", DiagnosticCode::UnsupportedVersion);
      expect("TIES");
      s.limitWithTies = true;
    }
    else expect("ONLY");
    s.limitSyntax=LimitSyntax::Fetch;
    if (!s.offset) offset();
  }
}
void PostgreSQLParser::queryTail(ModelStatement &s) {
  if (at("FOR") && rowLockGrammar(context_.dialect, context_.options).keyStrengths) {
    Parser::lockingRead(s);
    pagination(s);
    if (at("FOR")) fail("locking clauses must appear together on one side of pagination");
  } else {
    Parser::queryTail(s);
  }
}
void PostgreSQLParser::lockingRead(ModelStatement &s) {
  const auto grammar = rowLockGrammar(context_.dialect, context_.options);
  if (!grammar.keyStrengths) return;
  if (at("FOR") && at("READ", 1)) {
    take();
    take();
    expect("ONLY");
    if (at("FOR")) fail("FOR READ ONLY cannot be combined with a locking clause here");
    return;
  }
  while (at("FOR")) {
    CstSpanGuard cst(*this, cst::SyntaxKind::RowLockClause, current().range.begin);
    syntaxNode();
    ModelRowLock lock;
    lock.origin.begin = take().range.begin;
    lock.strength = postgresRowLockStrength();
    if (eat("OF")) {
      do {
        syntaxNode();
        lock.targets.push_back(canon(qualifiedName()));
      } while (eat(","));
    }
    if (eat("NOWAIT")) lock.wait = RowLockWait::NoWait;
    else if (eat("SKIP")) {
      expect("LOCKED");
      lock.wait = RowLockWait::SkipLocked;
    } else if (at("WAIT")) {
      if (grammar.update != RowLockWaitGrammar::Integer)
        fail("row locking supports NOWAIT or SKIP LOCKED in this dialect");
      take();
      lock.waitSeconds = std::to_string(ddlUnsignedInteger());
    }
    lock.origin.end = previous().range.end;
    s.rowLocks.push_back(std::move(lock));
  }
}
void validatePostgresVectorIndex(Compilation &c, const ModelStatement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl ||
      statement.ddl->object != ObjectKind::Index) return;
  const auto &index = *statement.ddl;
  if (index.indexMethod.size() != 1) return;
  const auto &method = index.indexMethod.front();
  const bool hnsw = method == "hnsw";
  if (!hnsw && method != "ivfflat") return;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (index.keys.size() != 1 || index.unique || !index.includeColumns.empty())
    report(statement.origin, method + " requires a single key without UNIQUE or INCLUDE");
  for (const auto &key : index.keys) {
    checkStop(c);
    const auto &expr = statement.expressions.at(key.expression);
    if (key.descending || !key.nulls.empty())
      report(expr.origin, method + " does not accept explicit key ordering");
    if (key.operatorClass.empty()) continue;
    // Other extensions may supply additional opclasses. Validate only the
    // classes whose input and distance semantics are known here.
    const auto &name = key.operatorClass.back();
    const PostgresVectorClass *selected = nullptr;
    for (const auto &entry : postgresVectorClasses)
      if (entry.name == name) { selected = &entry; break; }
    if (!selected) continue;
    if (!hnsw && !selected->ivfflat) {
      report(expr.origin, name + " is not an IVFFlat operator class");
      continue;
    }
    SqlType input;
    if (expr.castType) {
      input = resolveDeclaredType(*expr.castType, c.model.sourceProfile(statement), TypeUse::Cast).type;
    } else if (expr.binding && expr.binding->scope == statement.id && expr.binding->table < statement.tables.size()) {
      const auto &table = statement.tables[expr.binding->table].definition;
      if (table && expr.binding->column < table->columns.size()) {
        const auto &column = table->columns[expr.binding->column];
        if (column.sqlType) input = *column.sqlType;
      }
    }
    const auto kind = postgresVectorKind(input);
    if (kind == PostgresVectorKind::None) continue;
    if (kind != selected->kind) {
      report(expr.origin, name + " does not match the indexed vector type");
      continue;
    }
    // Sparse index limits apply to the number of nonzero entries in
    // individual rows, not to the declared dimension.
    if (kind == PostgresVectorKind::Sparse) continue;
    const std::uint64_t maximum = kind == PostgresVectorKind::Bit ? 64'000 :
                                  kind == PostgresVectorKind::Half ? 4'000 : 2'000;
    if (input.length && *input.length > maximum)
      report(expr.origin, name + " exceeds the index dimension limit of " + std::to_string(maximum));
  }

  std::set<std::string> seen;
  int m = 16, ef = 64;
  SourceRange constraint = statement.origin;
  bool valid = true;
  for (const auto &option : index.postgresIndexStorage) {
    checkStop(c);
    if (option.name.size() != 1) continue;
    const auto &name = option.name.front();
    if (name != "m" && name != "ef_construction" && name != "lists") continue;
    const auto &arg = option.argument;
    if (hnsw ? name == "lists" : name != "lists") {
      report(arg.range, name + " is not an option for " + method);
      continue;
    }
    if (!seen.insert(name).second) {
      report(arg.range, "duplicate " + method + " parameter: " + name);
      valid = false;
      continue;
    }
    const int minimum = name == "lists" ? 1 : name == "m" ? 2 : 4;
    const int maximum = name == "lists" ? 32768 : name == "m" ? 100 : 1000;
    auto spelling = std::string_view(arg.value);
    if (!spelling.empty() && spelling.front() == '+') spelling.remove_prefix(1);
    int value = 0;
    const auto end = spelling.data() + spelling.size();
    const auto parsed = std::from_chars(spelling.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value < minimum || value > maximum) {
      report(arg.range, name + " requires an integer between " + std::to_string(minimum) +
                        " and " + std::to_string(maximum));
      valid = false;
      continue;
    }
    if (name == "m") m = value;
    if (name == "ef_construction") ef = value;
    constraint = arg.range;
  }
  if (hnsw && valid && ef < 2 * m)
    report(constraint, "HNSW ef_construction must be at least twice m");
}
PostgresVectorLiteral postgresVectorLiteral(Compilation &c, const std::string &value, PostgresVectorKind kind) {
  // Leave unusually large payloads and C-library-specific hexadecimal floats
  // to the server. Storage is bounded by the input, never by a sparse dimension.
  if (value.size() > 1024 * 1024 || value.find("0x") != std::string::npos ||
      value.find("0X") != std::string::npos) return {};
  std::istringstream stream(value);
  stream.imbue(std::locale::classic());
  const bool sparse = kind == PostgresVectorKind::Sparse;
  const auto take = [&](char expected) {
    stream >> std::ws;
    if (stream.peek() != expected) return false;
    stream.get();
    return true;
  };
  const auto invalid = [&]() -> PostgresVectorLiteral {
    return {{}, sparse ? "expected a sparse vector of the form {index:value,...}/dimensions"
                       : "expected a nonempty vector of finite numbers in square brackets"};
  };
  if (!take(sparse ? '{' : '[')) return invalid();
  std::uint64_t count = 0;
  std::set<std::int64_t> nonzero;
  if (!(sparse && take('}'))) {
    for (;;) {
      if ((count & 255u) == 0) checkStop(c);
      // Do not apply pgvector's length limit to a different server.
      if (count == 16'000 && c.options.extension == SqlExtension::CockroachDb) return {};
      if (++count > 16'000)
        return {{}, "vector literal exceeds 16000 entries"};
      std::int64_t index = 0;
      if (sparse && (!(stream >> index) || !take(':'))) return invalid();
      float element = 0;
      if (!(stream >> element) || !std::isfinite(element)) return invalid();
      if (kind == PostgresVectorKind::Half && std::abs(element) >= 65520.0f)
        return {{}, "halfvec element exceeds the finite half-precision range"};
      if (sparse && element != 0 && !nonzero.insert(index).second)
        return {{}, "sparsevec contains duplicate nonzero indices"};
      if (take(sparse ? '}' : ']')) break;
      if (!take(',')) return invalid();
    }
  }
  if (sparse) {
    std::int64_t dimensions = 0;
    if (!take('/') || !(stream >> dimensions)) return invalid();
    if (dimensions < 1 || dimensions > 1'000'000'000)
      return {{}, "sparsevec dimension must be between 1 and 1000000000"};
    if (!nonzero.empty() && (*nonzero.begin() < 1 || *nonzero.rbegin() > dimensions))
      return {{}, "sparsevec index is outside the declared one-based range"};
    count = static_cast<std::uint64_t>(dimensions);
  }
  stream >> std::ws;
  if (!stream.eof()) return invalid();
  return {count, nullptr};
}
std::pair<std::string, int> PostgreSQLParser::binaryOperator() const {
  if (context_.options.extension == SqlExtension::OpenGauss && (at("<&>") || at("<<") || at(">>") || at("~="))) return {current().value, 70};
  if (usesCoreSqlGrammar(context_.options.extension) && (at("<<=") || at(">>=") || at("<<") || at(">>"))) return {current().value, 70};
  if (current().kind == TokenKind::Symbol &&
      postgresDistanceOperator(context_.model.sourceProfile(), current().value) != PostgresDistance::None)
    return {current().value, 70};
  if (usesCoreSqlGrammar(context_.options.extension) || context_.options.extension == SqlExtension::Redshift || context_.options.extension == SqlExtension::OpenGauss) {
    if (current().kind == TokenKind::Symbol &&
        (postgresRegexMatchOperator(current().value) ||
         (usesCoreSqlGrammar(context_.options.extension) && postgresOverlapOrRangeOperator(current().value))))
      return {current().value, 70};
    if (usesCoreSqlGrammar(context_.options.extension) &&
        at("SIMILAR") && (depth_ != postgresSubstringInputDepth_ || at("TO", 1)))
      return {"SIMILAR TO", 60};
  }
  if (current().kind == TokenKind::Symbol &&
      hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::PostgresJsonOperators)) {
    if (const auto op = postgresJsonOperator(current().value)) {
      if (op->right == PostgresOperatorOperand::JsonPath && current().value == "@?" &&
          featureStatus(context_.dialect, context_.options, SqlFeature::PostgresJsonPathOperators) == FeatureStatus::RequiresNewerVersion)
        fail("JSON path operator @? requires PostgreSQL 12 or later", DiagnosticCode::UnsupportedVersion);
      // PostgreSQL's general operator class binds below + and - and above LIKE.
      return {current().value, 70};
    }
  }
  if (at("ILIKE"))
    return {"ILIKE", 60};
  if (at("||"))
    return {"CONCAT", 70};
  if (at("%"))
    return {"%", 90};
  if (at("^")) return {"^", 95};
  return Parser::binaryOperator();
}
int PostgreSQLParser::precedence(std::string_view op) const {
  if (op == "BETWEEN" || op == "IN" || op == "LIKE" || op == "ILIKE")
    return 60;
  return Parser::defaultPrecedence(op);
}
} // namespace quesail::sql::compiler
