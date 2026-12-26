#include "parser.hpp"

#include <algorithm>

namespace quesail::sql::compiler {

void Parser::oracleModifyConstraint(const ModelDdl &table, BasicAlterAction<std::string, std::vector<std::string>> &action) {
  const bool dameng = context_.options.extension == SqlExtension::Dameng;
  expect("MODIFY");
  action.kind = AlterKind::ModifyConstraint;
  if (!dameng && (at("PRIMARY") || at("UNIQUE"))) {
    auto &selector = action.constraint.emplace();
    selector.origin.begin = current().range.begin;
    if (eat("PRIMARY")) {
      expect("KEY");
      selector.kind = ConstraintKind::PrimaryKey;
    } else {
      expect("UNIQUE");
      selector.kind = ConstraintKind::Unique;
      expect("(");
      do {
        syntaxNode();
        if (completionNameAhead() && !table.name.empty()) {
          auto &site = *nameCompletionProbe_;
          site.kind = NameCompletionKind::TableColumn;
          site.columnTable = table.name;
          site.columnAlias = table.name.back();
        }
        selector.columns.push_back(canon(namePart()));
      } while (eat(","));
      expect(")");
    }
    selector.origin.end = previous().range.end;
    if (cstRecorder_ && selector.origin.end > selector.origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::ConstraintDef, selector.origin);
  } else {
    expect("CONSTRAINT");
    action.name = canon(namePart());
    if (at(".")) fail("constraint names must be unqualified");
  }

  auto &options = action.constraintModification.emplace();
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto toggle = [&](std::string_view positive, std::string_view negative) -> std::optional<bool> {
    if (eat(positive)) return true;
    if (eat(negative)) return false;
    return {};
  };

  if (dameng) {
    suggest({"TO", "ENABLE", "DISABLE"});
    if (eat("TO")) {
      suggest({"CHECK", "UNIQUE", "PRIMARY KEY", "FOREIGN KEY"});
      action.constraint = constraintSpec();
      if (action.constraint->name)
        fail("the replacement constraint already has its name in MODIFY CONSTRAINT");
    } else {
      options.enabled = toggle("ENABLE", "DISABLE");
      if (!options.enabled) fail("expected TO, ENABLE or DISABLE after the constraint name");
    }
    if (options.enabled == true) suggest({"VALIDATE", "NOVALIDATE"});
    else if (options.enabled == false) suggest({"NOVALIDATE", "RESTRICT", "CASCADE"});
    else suggest({"VALIDATE", "NOVALIDATE", "RESTRICT", "CASCADE"});
    options.validateExisting = toggle("VALIDATE", "NOVALIDATE");
    if (options.enabled == false && options.validateExisting == true)
      fail("Dameng does not support disabling a constraint with VALIDATE", DiagnosticCode::InvalidQueryShape);
    if (options.enabled != true) {
      if (eat("CASCADE")) action.dropBehavior = DropBehavior::Cascade;
      else if (eat("RESTRICT")) action.dropBehavior = DropBehavior::Restrict;
    }
    return;
  }

  suggest({"INITIALLY", "RELY", "NORELY", "ENABLE", "DISABLE", "VALIDATE", "NOVALIDATE"});
  if (eat("INITIALLY")) {
    suggest({"IMMEDIATE", "DEFERRED"});
    options.initiallyDeferred = toggle("DEFERRED", "IMMEDIATE");
    if (!options.initiallyDeferred) fail("expected IMMEDIATE or DEFERRED after INITIALLY");
  }
  if (options.initiallyDeferred) suggest({"RELY", "NORELY", "ENABLE", "DISABLE", "VALIDATE", "NOVALIDATE"});
  options.rely = toggle("RELY", "NORELY");
  if (options.rely) suggest({"ENABLE", "DISABLE", "VALIDATE", "NOVALIDATE"});
  options.enabled = toggle("ENABLE", "DISABLE");
  if (options.enabled == true) suggest({"VALIDATE", "NOVALIDATE"});
  if (options.enabled == false) suggest({"VALIDATE", "NOVALIDATE", "CASCADE"});
  options.validateExisting = toggle("VALIDATE", "NOVALIDATE");
  if (options.validateExisting && options.enabled == false) suggest({"CASCADE"});
  if (eat("CASCADE")) {
    if (options.enabled != false)
      fail("CASCADE requires DISABLE in MODIFY CONSTRAINT", DiagnosticCode::InvalidQueryShape);
    action.dropBehavior = DropBehavior::Cascade;
  }
  if (!options.initiallyDeferred && !options.rely && !options.enabled && !options.validateExisting)
    fail("expected a constraint state to modify");
  if (at("INITIALLY") || at("RELY") || at("NORELY") || at("ENABLE") || at("DISABLE") ||
      at("VALIDATE") || at("NOVALIDATE") || at("CASCADE"))
    fail("constraint state options cannot be repeated or reordered", DiagnosticCode::InvalidQueryShape);
}

namespace {

using KnownConstraints = std::vector<OracleConstraintDefinition>;

template<class Constraint>
void remember(KnownConstraints &known, const Constraint &definition,
              const std::optional<std::string> &name) {
  if (!name && definition.kind != ConstraintKind::PrimaryKey && definition.kind != ConstraintKind::Unique)
    return;
  known.push_back({name, definition.kind, definition.columns,
                   definition.deferrable.value_or(definition.initiallyDeferred.value_or(false))});
}

} // namespace

void rememberOracleTableConstraints(TableDefinition &table, const ModelDdl &ddl) {
  auto known = std::make_shared<KnownConstraints>();
  for (const auto &definition : ddl.constraints) remember(*known, definition, definition.name);
  for (const auto &column : ddl.definitions)
    for (const auto &definition : column.constraints) remember(*known, definition, definition.name);
  if (!known->empty()) table.oracleConstraints = std::move(known);
}

std::optional<Diagnostic> alterOracleTableConstraints(TableDefinition &table, const ModelDdl &ddl, bool dameng) {
  const auto relevant = [](const auto &action) {
    return action.kind == AlterKind::AddConstraint || action.kind == AlterKind::DropConstraint ||
           action.kind == AlterKind::RenameConstraint || action.kind == AlterKind::ModifyConstraint ||
           action.kind == AlterKind::DropColumn || action.kind == AlterKind::RenameColumn ||
           (action.column && !action.column->constraints.empty());
  };
  if (std::none_of(ddl.actions.begin(), ddl.actions.end(), relevant)) return {};
  KnownConstraints known = table.oracleConstraints ? *table.oracleConstraints : KnownConstraints{};
  for (const auto &action : ddl.actions) {
    if (!relevant(action)) continue;
    const auto target = std::find_if(known.begin(), known.end(), [&](const auto &item) {
      if (action.name) return item.name == action.name;
      return action.constraint && item.kind == action.constraint->kind &&
          (item.kind == ConstraintKind::PrimaryKey || item.columns == action.constraint->columns);
    });
    switch (action.kind) {
      case AlterKind::AddConstraint:
        if (action.constraint) remember(known, *action.constraint, action.constraint->name);
        break;
      case AlterKind::AddColumn:
      case AlterKind::ModifyColumn:
        if (action.column && !action.ifNotExists) {
          for (const auto &definition : action.column->constraints) remember(known, definition, definition.name);
        }
        break;
      case AlterKind::DropColumn:
        // A CHECK may depend on a dropped column even when the constraint is out of line.
        known.clear();
        break;
      case AlterKind::RenameColumn:
        if (action.name && action.newName)
          for (auto &item : known)
            std::replace(item.columns.begin(), item.columns.end(), *action.name, *action.newName);
        break;
      case AlterKind::DropConstraint:
        if (target != known.end()) {
          if (action.oracleConstraintDropOnline && target->deferrable)
            return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "a deferrable constraint cannot be dropped ONLINE"};
          known.erase(target);
        }
        break;
      case AlterKind::RenameConstraint:
        if (target != known.end() && action.newName) target->name = *action.newName;
        break;
      case AlterKind::ModifyConstraint:
        if (table.complete && action.constraint)
          for (const auto &field : action.constraint->columns)
            if (std::none_of(table.columns.begin(), table.columns.end(), [&](const auto &column) {
                  return column.name == field;
                }))
              return Diagnostic{DiagnosticCode::UnknownColumn, action.constraint->origin,
                                "constraint references an unknown column: " + field};
        if (target != known.end() && action.constraintModification && !dameng &&
            action.constraintModification->initiallyDeferred == true && !target->deferrable)
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "a non-deferrable constraint cannot be INITIALLY DEFERRED"};
        if (dameng && action.name && action.constraint) {
          if (target != known.end()) known.erase(target);
          remember(known, *action.constraint, action.name);
        }
        break;
      default:
        break;
    }
  }
  table.oracleConstraints = known.empty() ? nullptr : std::make_shared<const KnownConstraints>(std::move(known));
  return {};
}

} // namespace quesail::sql::compiler
