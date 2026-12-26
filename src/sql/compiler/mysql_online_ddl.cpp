#include "mysql_array_index.hpp"
#include "mysql_online_ddl.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "parser.hpp"

#include <algorithm>
#include <iterator>
#include <list>
#include <map>
#include <utility>

namespace quesail::sql::compiler {
namespace {

using Algorithm = MySqlAlterAlgorithm;
using Lock = MySqlAlterLock;
constexpr std::pair<Algorithm, std::string_view> algorithms[] = {
    {Algorithm::Default, "DEFAULT"}, {Algorithm::Instant, "INSTANT"}, {Algorithm::Inplace, "INPLACE"},
    {Algorithm::Nocopy, "NOCOPY"}, {Algorithm::Copy, "COPY"}};
constexpr std::pair<Lock, std::string_view> locks[] = {
    {Lock::Default, "DEFAULT"}, {Lock::None, "NONE"}, {Lock::Shared, "SHARED"}, {Lock::Exclusive, "EXCLUSIVE"}};

std::optional<Diagnostic> algorithmError(Dialect dialect, const LanguageOptions &language,
                                         Algorithm algorithm, SourceRange origin) {
  if (algorithm == Algorithm::Nocopy && dialect != Dialect::MariaDB)
    return Diagnostic{DiagnosticCode::UnsupportedSyntax, origin, "ALTER TABLE ALGORITHM=NOCOPY requires MariaDB"};
  if ((algorithm == Algorithm::Instant || algorithm == Algorithm::Nocopy) &&
      dialect == Dialect::MariaDB && !language.mariaDbAtLeast(10, 3))
    return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "this ALTER TABLE algorithm requires MariaDB 10.3 or later"};
  if (algorithm == Algorithm::Instant && dialect == Dialect::MySQL && !language.mySqlAtLeast(8, 0, 12))
    return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "ALTER TABLE ALGORITHM=INSTANT requires MySQL 8.0.12 or later"};
  return {};
}
std::optional<Diagnostic> lockError(Dialect dialect, const LanguageOptions &language,
                                    Algorithm algorithm, Lock lock, SourceRange origin) {
  if (dialect == Dialect::MySQL && algorithm == Algorithm::Instant && lock != Lock::Default)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "MySQL ALGORITHM=INSTANT permits only LOCK=DEFAULT"};
  if (algorithm == Algorithm::Copy && lock == Lock::None) {
    if (dialect == Dialect::MySQL)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "MySQL ALGORITHM=COPY does not support LOCK=NONE"};
    if (dialect == Dialect::MariaDB && !language.mariaDbAtLeast(11, 2))
      return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "ALGORITHM=COPY with LOCK=NONE requires MariaDB 11.2 or later"};
  }
  return {};
}
std::optional<Diagnostic> onlineAlterError(Dialect dialect, const LanguageOptions &language, SourceRange origin) {
  const auto status = featureStatus(dialect, language, SqlFeature::MySqlOnlineDdl);
  if (status == FeatureStatus::Available) return {};
  if (status == FeatureStatus::RequiresNewerVersion)
    return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "TiDB algorithm assertions require TiDB 3.0 or later"};
  return Diagnostic{DiagnosticCode::UnsupportedSyntax, origin,
                    "online ALTER TABLE options require a native MySQL, MariaDB or TiDB profile"};
}

template<class Action>
bool tiDbIndexBuild(const std::vector<Action> &actions) {
  return std::any_of(actions.begin(), actions.end(), [](const auto &action) {
    return action.kind == AlterKind::AddIndex;
  });
}

template<class Enum, std::size_t N>
std::string_view spelling(Enum value, const std::pair<Enum, std::string_view> (&entries)[N]) {
  for (const auto &[kind, text] : entries)
    if (value == kind) return text;
  return {};
}

} // namespace

std::string_view mysqlAlterAlgorithmName(MySqlAlterAlgorithm algorithm) {
  return spelling(algorithm, algorithms);
}
std::string_view mysqlAlterLockName(MySqlAlterLock lock) {
  return spelling(lock, locks);
}
std::optional<Diagnostic> mysqlAlterDirectiveError(Dialect dialect, const LanguageOptions &language,
    const std::vector<MySqlAlterDirective> &directives) {
  if (directives.empty()) return {};
  if (auto issue = onlineAlterError(dialect, language, directives.front().origin)) return issue;
  auto algorithm = Algorithm::Default;
  auto lock = Lock::Default;
  SourceRange lockOrigin;
  for (const auto &directive : directives) {
    if (const auto *value = std::get_if<Algorithm>(&directive.value)) {
      if (auto error = algorithmError(dialect, language, *value, directive.origin)) return error;
      algorithm = *value;
    } else {
      lock = std::get<Lock>(directive.value);
      lockOrigin = directive.origin;
    }
  }
  return lockError(dialect, language, algorithm, lock, lockOrigin);
}

std::optional<Diagnostic> tiDbIndexAlgorithmError(const ModelDdl &ddl) {
  if (!tiDbIndexBuild(ddl.actions)) return {};
  for (auto i = ddl.mysqlAlterDirectives.rbegin(); i != ddl.mysqlAlterDirectives.rend(); ++i) {
    const auto *algorithm = std::get_if<Algorithm>(&i->value);
    if (!algorithm) continue;
    if (*algorithm == Algorithm::Instant)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, i->origin,
                        "TiDB ADD INDEX needs index backfill; use ALGORITHM=INPLACE or DEFAULT"};
    break;
  }
  return {};
}

bool mysqlPlacementSupported(DialectProfile profile, AlterKind action, MySqlColumnPosition position) {
  if (action != AlterKind::AddColumn && action != AlterKind::ChangeColumn && action != AlterKind::ModifyColumn)
    return false;
  if (!hasFeatureGrammar(profile, action == AlterKind::AddColumn ? SqlFeature::MySqlColumnPlacement
                                                               : SqlFeature::MySqlColumnReorder)) return false;
  return position != MySqlColumnPosition::Before || hasFeatureGrammar(profile, SqlFeature::OceanBaseBeforeColumn);
}

bool mysqlColumnShapeAction(AlterKind kind) {
  return kind == AlterKind::AddColumn || kind == AlterKind::DropColumn ||
         kind == AlterKind::ChangeColumn || kind == AlterKind::ModifyColumn ||
         kind == AlterKind::RenameColumn || kind == AlterKind::SetColumnVisibility;
}

std::optional<Diagnostic> applyMySqlColumnChanges(TableDefinition &table, const ModelDdl &ddl,
                                                 DialectProfile declarationProfile) {
  // Stable iterators let each move splice a single column. Rebuilding the
  // vector after every FIRST/AFTER makes large migration scripts quadratic.
  using Columns = std::list<ColumnDefinition>;
  using Index = std::map<std::string, Columns::iterator>;
  Columns columns;
  Index active, pending;
  for (auto &column : table.columns) {
    columns.push_back(std::move(column));
    const auto item = std::prev(columns.end());
    active.emplace(asciiUpper(item->name), item);
  }

  // MySQL can swap names, including cycles longer than two. Reserve all
  // original sources before assigning names, so a later CHANGE still sees
  // the original column, including its ordinal, and never the replacement.
  const bool simultaneous = declarationProfile.dialect == Dialect::MySQL && ddl.actions.size() > 1;
  const auto rename = [](AlterKind kind) {
    return kind == AlterKind::RenameColumn || kind == AlterKind::ChangeColumn;
  };
  if (simultaneous) {
    for (const auto &action : ddl.actions) {
      if (!rename(action.kind) || !action.name) continue;
      auto original = active.extract(asciiUpper(*action.name));
      if (original) pending.insert(std::move(original));
    }
  }
  for (const auto &action : ddl.actions) {
    const auto kind = action.kind;
    if (!mysqlColumnShapeAction(kind)) continue;
    const bool add = kind == AlterKind::AddColumn;
    const auto error = [&](DiagnosticCode code, std::string message) {
      return Diagnostic{code, action.origin, std::move(message)};
    };
    if ((!action.name && !action.column) ||
        ((add || kind == AlterKind::ChangeColumn || kind == AlterKind::ModifyColumn) && !action.column) ||
        (kind == AlterKind::RenameColumn && !action.newName))
      return error(DiagnosticCode::InvalidQueryShape, "missing column declaration in ALTER TABLE");
    const auto &input = action.name ? *action.name : action.column->name;
    const auto name = asciiUpper(input);
    auto &source = simultaneous && rename(kind) ? pending : active;
    const auto found = source.find(name);
    auto item = found == source.end() ? columns.end() : found->second;
    if (add && item != columns.end()) {
      if (action.ifNotExists) continue; // No replacement, no move.
      return error(DiagnosticCode::InvalidQueryShape, "column is already declared in this script context");
    }
    if (!add && item == columns.end()) {
      if (action.ifExists) continue;
      if (table.complete)
        return error(DiagnosticCode::UnknownColumn, "ALTER column not found in this script context");
    }

    const bool ttl = declarationProfile.dialect == Dialect::TiDB && table.tiDbTtlColumn &&
                     asciiUpper(*table.tiDbTtlColumn) == name;
    if (kind == AlterKind::DropColumn) {
      if (ttl) return error(DiagnosticCode::InvalidQueryShape, "remove TTL before dropping its column");
      if (item != columns.end()) {
        active.erase(found);
        columns.erase(item);
      }
      table.strictUniqueKeys.clear();
      continue;
    }
    if (kind == AlterKind::SetColumnVisibility) {
      if (item != columns.end() && action.columnVisibility) item->hidden = !action.columnVisibility->visible;
      continue;
    }
    if (item == columns.end()) {
      columns.emplace_back();
      item = std::prev(columns.end());
    } else {
      source.erase(found);
    }
    if (kind == AlterKind::RenameColumn) {
      item->name = *action.newName;
    } else if (action.ifNotExists && !table.complete) {
      // An unlisted column may already have a different type.
      item->name = action.column->name;
    } else {
      *item = declaredColumn(*action.column, declarationProfile);
    }
    if (!add) table.strictUniqueKeys.clear();
    const auto output = asciiUpper(item->name);
    if (!active.emplace(output, item).second)
      return error(DiagnosticCode::InvalidQueryShape, "renamed column already exists in this script context");
    if (ttl) {
      if (kind != AlterKind::RenameColumn && !possibleTiDbTtlColumn(item->type, item->sqlType.get()))
        return error(DiagnosticCode::InvalidQueryShape, "the TTL column must retain a DATE, DATETIME or TIMESTAMP type");
      table.tiDbTtlColumn = item->name;
    }

    if (!action.mysqlPlacement) continue;
    const auto &position = *action.mysqlPlacement;
    auto destination = columns.begin();
    if (position.anchor) {
      // A later CHANGE may have reserved the original name without moving
      // its column yet. It remains a valid anchor until that action runs.
      const auto reference = asciiUpper(*position.anchor);
      const auto current = active.find(reference);
      const auto reserved = pending.find(reference);
      const auto anchor = current != active.end() ? current->second :
                          reserved != pending.end() ? reserved->second : columns.end();
      if (anchor == columns.end()) {
        if (table.complete)
          return Diagnostic{DiagnosticCode::UnknownColumn, position.origin, "unknown column position anchor: " + *position.anchor};
        continue;
      }
      if (anchor == item)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, position.origin, "a column cannot be positioned relative to itself"};
      destination = position.kind == MySqlColumnPosition::Before ? anchor : std::next(anchor);
    }
    columns.splice(destination, columns, item);
  }
  table.columns.assign(std::make_move_iterator(columns.begin()), std::make_move_iterator(columns.end()));
  return {};
}

bool Parser::mysqlColumnReplacementGuard() {
  if (!hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::MySqlGuardedColumnReplacement)) return false;
  if (!eat("IF")) return false;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"EXISTS"};
  expect("EXISTS");
  return true;
}

void Parser::mysqlColumnPlacement(const QualifiedName &table, BasicAlterAction<NamePart, QualifiedName> &action) {
  const auto profile = context_.model.sourceProfile();
  if (!action.column || !mysqlPlacementSupported(profile, action.kind, MySqlColumnPosition::First)) return;
  const bool before = mysqlPlacementSupported(profile, action.kind, MySqlColumnPosition::Before);
  if (completionNameAhead()) {
    auto &probe = *nameCompletionProbe_;
    probe.keywords.insert(probe.keywords.end(), {"FIRST", "AFTER"});
    if (before) probe.keywords.emplace_back("BEFORE");
    probe.keywordPunctuation = true;
  }
  if (!at("FIRST") && !at("AFTER") && !(before && at("BEFORE"))) return;
  auto &position = action.mysqlPlacement.emplace();
  position.origin.begin = current().range.begin;
  if (!eat("FIRST")) {
    position.kind = eat("BEFORE") ? MySqlColumnPosition::Before : MySqlColumnPosition::After;
    if (position.kind == MySqlColumnPosition::After) expect("AFTER");
    if (completionNameAhead()) {
      noteTableColumn(table);
      auto &probe = *nameCompletionProbe_;
      probe.mysqlPlacementAnchor = true;
      const auto exclude = [&](const NamePart &part) {
        probe.mysqlPlacementExcluded.push_back(
            canonicalIdentifier(context_.dialect, astIdent(part.identifier), part.quoted));
      };
      exclude(action.column->name);
      if (action.name) exclude(*action.name);
    }
    position.anchor = namePart();
  }
  position.origin.end = previous().range.end;
  if (cstRecorder_ && position.origin.end > position.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, position.origin);
}

// CREATE/DROP INDEX use the same values as ALTER TABLE but no commas,
// and each option can appear only once. Neither order is privileged.
void Parser::mysqlIndexDirectives(DdlSyntax &ddl) {
  bool algorithm = false, lock = false;
  for (;;) {
    if (completionNameAhead()) {
      auto &probe = *nameCompletionProbe_;
      probe.keywordPunctuation = true;
      if (!algorithm && !at("ALGORITHM", 1)) probe.keywords.emplace_back("ALGORITHM");
      if (!lock && !at("LOCK", 1)) probe.keywords.emplace_back("LOCK");
    }
    if (!at("ALGORITHM") && !at("LOCK")) return;
    auto &seen = at("ALGORITHM") ? algorithm : lock;
    if (seen) fail("同一索引语句不能重复指定 ALGORITHM 或 LOCK", DiagnosticCode::InvalidQueryShape);
    seen = true;
    mysqlAlterDirective(ddl);
  }
}

bool Parser::mysqlAlterDirective(DdlSyntax &ddl) {
  const bool algorithm = at("ALGORITHM");
  if (!algorithm && !at("LOCK")) return false;
  const auto dialect = context_.dialect;
  const auto &language = context_.options;
  if (const auto issue = onlineAlterError(dialect, language, current().range))
    fail(issue->message, issue->code);
  const auto begin = take().range.begin;
  eat("=");
  const auto value = current().kind == TokenKind::Word ? asciiUpper(current().value) : std::string{};
  MySqlAlterDirective out;
  if (algorithm) {
    if (completionNameAhead()) {
      const bool standalone = dialect == Dialect::MySQL && ddl.object == ObjectKind::Index;
      const bool buildsIndex = standalone || (dialect == Dialect::TiDB && tiDbIndexBuild(ddl.actions));
      const bool multi = dialect == Dialect::MySQL && mysql_array_index::createsArrayIndex(ddl);
      const auto *priorLock = standalone && !ddl.mysqlAlterDirectives.empty()
          ? std::get_if<Lock>(&ddl.mysqlAlterDirectives.front().value) : nullptr;
      const bool noLock = priorLock && *priorLock == Lock::None;
      for (const auto &[kind, text] : algorithms)
        if (!algorithmError(dialect, language, kind, {}) && (!buildsIndex || kind != Algorithm::Instant) &&
            (!multi || kind == Algorithm::Copy || kind == Algorithm::Default) && (!noLock || kind != Algorithm::Copy))
          nameCompletionProbe_->keywords.emplace_back(text);
    }
    const auto found = std::find_if(std::begin(algorithms), std::end(algorithms),
                                    [&](auto choice) { return choice.second == value; });
    if (found == std::end(algorithms))
      fail(ddl.object == ObjectKind::Index ? "索引的 ALGORITHM 需要 DEFAULT、INPLACE 或 COPY" :
            "expected a valid ALTER TABLE ALGORITHM value", DiagnosticCode::InvalidQueryShape);
    if (const auto error = algorithmError(dialect, language, found->first, current().range))
      fail(error->message, error->code);
    if (dialect == Dialect::MySQL && ddl.object == ObjectKind::Index && found->first == Algorithm::Instant)
      fail("MySQL 创建或删除索引不支持 ALGORITHM=INSTANT", DiagnosticCode::InvalidQueryShape);
    out.value = found->first;
  } else {
    if (completionNameAhead()) {
      auto effective = Algorithm::Default;
      for (auto it = ddl.mysqlAlterDirectives.rbegin(); it != ddl.mysqlAlterDirectives.rend(); ++it)
        if (const auto *prior = std::get_if<Algorithm>(&it->value)) {
          effective = *prior;
          break;
        }
      const bool multi = dialect == Dialect::MySQL && mysql_array_index::createsArrayIndex(ddl);
      for (const auto &[kind, text] : locks)
        if ((!multi || kind != Lock::None) && !lockError(dialect, language, effective, kind, {}))
          nameCompletionProbe_->keywords.emplace_back(text);
    }
    const auto found = std::find_if(std::begin(locks), std::end(locks),
                                    [&](auto choice) { return choice.second == value; });
    if (found == std::end(locks))
      fail(ddl.object == ObjectKind::Index ? "索引的 LOCK 需要 DEFAULT、NONE、SHARED 或 EXCLUSIVE" :
            "expected a valid ALTER TABLE LOCK value", DiagnosticCode::InvalidQueryShape);
    out.value = found->first;
  }
  out.origin = {begin, take().range.end};
  if (cstRecorder_ && out.origin.end > out.origin.begin)
    cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, out.origin);
  ddl.mysqlAlterDirectives.push_back(std::move(out));
  return true;
}

} // namespace quesail::sql::compiler
