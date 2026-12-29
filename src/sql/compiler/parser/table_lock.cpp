#include "parser.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include <algorithm>
#include <array>

namespace quesail::sql::compiler {
namespace {
struct LockModeSpelling {
  TableLockMode mode;
  std::string_view words;
};

constexpr std::array<LockModeSpelling, 12> lockModes{{
    {TableLockMode::AccessShare, "ACCESS SHARE"},
    {TableLockMode::RowShare, "ROW SHARE"},
    {TableLockMode::RowExclusive, "ROW EXCLUSIVE"},
    {TableLockMode::ShareUpdateExclusive, "SHARE UPDATE EXCLUSIVE"},
    {TableLockMode::Share, "SHARE"},
    {TableLockMode::ShareRowExclusive, "SHARE ROW EXCLUSIVE"},
    {TableLockMode::Exclusive, "EXCLUSIVE"},
    {TableLockMode::AccessExclusive, "ACCESS EXCLUSIVE"},
    {TableLockMode::ShareUpdate, "SHARE UPDATE"},
    {TableLockMode::IntentShare, "INTENT SHARE"},
    {TableLockMode::IntentExclusive, "INTENT EXCLUSIVE"},
    {TableLockMode::ShareIntentExclusive, "SHARE INTENT EXCLUSIVE"},
}};
constexpr std::array<LockModeSpelling, 5> mysqlLockModes{{
    {TableLockMode::Read, "READ"},
    {TableLockMode::ReadLocal, "READ LOCAL"},
    {TableLockMode::Write, "WRITE"},
    {TableLockMode::LowPriorityWrite, "LOW_PRIORITY WRITE"},
    {TableLockMode::WriteConcurrent, "WRITE CONCURRENT"},
}};

bool available(TableLockMode mode, Dialect dialect, SqlExtension extension) {
  if (mode == TableLockMode::IntentShare ||
      mode == TableLockMode::IntentExclusive ||
      mode == TableLockMode::ShareIntentExclusive)
    return extension == SqlExtension::Dameng;
  if (syntaxDialectTraits(dialect).isDb2) return mode == TableLockMode::Share || mode == TableLockMode::Exclusive;
  const bool postgres = syntaxDialectTraits(dialect).isPostgres;
  if (mode == TableLockMode::ShareUpdate) return !postgres;
  return postgres || (mode != TableLockMode::AccessShare &&
         mode != TableLockMode::AccessExclusive &&
         mode != TableLockMode::ShareUpdateExclusive);
}
} // namespace

std::string_view tableLockModeName(TableLockMode mode) {
  for (const auto &syntax : lockModes)
    if (syntax.mode == mode) return syntax.words;
  for (const auto &syntax : mysqlLockModes)
    if (syntax.mode == mode) return syntax.words;
  return {};
}

ModelStatement Parser::tableLockStatement() {
  const bool pg = syntaxDialectTraits(context_.dialect).isPostgres;
  const bool db2 = syntaxDialectTraits(context_.dialect).isDb2;
  ModelStatement result;
  result.kind = StatementKind::LockTable;
  auto lock = std::make_shared<ModelTableLock>();
  const auto words = [&](const std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (const auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
  };

  expect("LOCK");
  CstSpanGuard lockGuard(*this, cst::SyntaxKind::LockTableStatement, previous().range.begin);
  if (pg) {
    words({"TABLE"});
    eat("TABLE");
  } else {
    words({"TABLE"});
    expect("TABLE");
  }
  do {
    syntaxNode();
    BasicTableLockTarget<std::string, std::vector<std::string>> target;
    target.origin.begin = current().range.begin;
    if (pg) words({"ONLY"});
    if (pg && eat("ONLY")) target.inheritance = TableInheritance::Only;
    const auto rawName = referencedName(NameCompletionKind::LockRelation);
    target.name = canon(rawName);
    if (!rawName.empty())
      target.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
    if (target.name.size() > (pg ? 3u : 2u))
      fail("LOCK TABLE target has too many qualifiers");
    if (pg && target.inheritance == TableInheritance::Default && eat("*"))
      target.inheritance = TableInheritance::IncludeDescendants;
    if (!pg && !db2) {
      if (at("PARTITION") || at("SUBPARTITION")) {
        CstSpanGuard partGuard(*this, cst::SyntaxKind::PartitionClause, current().range.begin);
        target.subpartition = eat("SUBPARTITION");
        if (!target.subpartition) expect("PARTITION");
        if (at("FOR"))
          fail("LOCK TABLE PARTITION FOR requires a partition-key expression model",
               DiagnosticCode::UnsupportedSyntax);
        expect("(");
        target.partition = canon(namePart());
        expect(")");
      }
      if (at("@") || current().kind == TokenKind::Variable || current().kind == TokenKind::Parameter)
        fail("remote table locks use Oracle database link semantics", DiagnosticCode::UnsupportedSyntax);
    }
    target.origin.end = previous().range.end;
    if (cstRecorder_ && target.origin.end > target.origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.origin);
    lock->targets.push_back(std::move(target));
  } while (!db2 && eat(","));

  if (db2) {
    if (at(",")) fail("Db2 LUW LOCK TABLE accepts one relation per statement");
    words({"IN"});
  } else if (pg) words({"IN", "NOWAIT"});
  else if (!lock->targets.back().partition) words({"IN", "PARTITION", "SUBPARTITION"});
  else words({"IN"});
  if (!pg || at("IN")) {
    expect("IN");
    CstSpanGuard modeGuard(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    std::string prefix;
    while (!at("MODE")) {
      if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin) {
        auto &choices = nameCompletionProbe_->keywords;
        for (const auto &syntax : lockModes) {
          if (!available(syntax.mode, context_.dialect, context_.options.extension)) continue;
          if (syntax.words == prefix) choices.emplace_back("MODE");
          else if (prefix.empty()) choices.emplace_back(syntax.words);
          else if (syntax.words.size() > prefix.size() && syntax.words[prefix.size()] == ' ' &&
                   syntax.words.substr(0, prefix.size()) == prefix)
            choices.emplace_back(syntax.words.substr(prefix.size() + 1));
        }
      }
      if (current().kind != TokenKind::Word || prefix.size() >= 32 || current().value.size() > 12)
        fail("expected a table lock mode");
      if (!prefix.empty()) prefix += ' ';
      prefix += asciiUpper(current().value);
      const auto validPrefix = [&](const auto &syntax) {
        return available(syntax.mode, context_.dialect, context_.options.extension) &&
            (syntax.words == prefix || (syntax.words.size() > prefix.size() &&
             syntax.words[prefix.size()] == ' ' && syntax.words.substr(0, prefix.size()) == prefix));
      };
      if (std::none_of(lockModes.begin(), lockModes.end(), validPrefix))
        fail("unknown table lock mode");
      take();
    }
    for (const auto &syntax : lockModes)
      if (syntax.words == prefix && available(syntax.mode, context_.dialect, context_.options.extension)) lock->mode = syntax.mode;
    if (!lock->mode) fail("expected a complete table lock mode before MODE");
    expect("MODE");
    if (pg) words({"NOWAIT"});
    else if (!db2) words({"NOWAIT", "WAIT"});
  }
  if (db2 && (at("WAIT") || at("NOWAIT")))
    fail("Db2 LUW LOCK TABLE uses the session lock timeout");
  if (eat("NOWAIT")) {
    lock->nowait = true;
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
  } else if (!pg && eat("WAIT")) {
    const auto waitBegin = previous().range.begin;
    lock->waitSeconds = ddlUnsignedInteger();
    if (cstRecorder_ && previous().range.end > waitBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {waitBegin, previous().range.end});
  }
  if (pg && at("WAIT")) fail("PostgreSQL LOCK TABLE accepts NOWAIT instead of WAIT");
  result.tableLock = std::move(lock);
  return result;
}

ModelStatement Parser::mysqlSessionLocks() {
  using Mode = TableLockMode;
  const bool maria = syntaxDialectTraits(context_.dialect).isMariaDb;
  const bool lowPriority = maria || context_.options.mysqlLegacyLockPriority;
  auto offer = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (const auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
  };
  const auto stmtBegin = current().range.begin;
  const bool release = eat("UNLOCK");
  if (!release) expect("LOCK");
  offer({"TABLES"});
  if (!eat("TABLES")) expect("TABLE");

  ModelStatement result;
  if (release) {
    result.kind = StatementKind::UnlockTables;
    if (cstRecorder_ && previous().range.end > stmtBegin)
      cstRecorder_->recordSpan(cst::SyntaxKind::UnlockTablesStatement, {stmtBegin, previous().range.end});
    return result;
  }
  CstSpanGuard lockGuard(*this, cst::SyntaxKind::LockTableStatement, stmtBegin);
  result.kind = StatementKind::LockTable;
  auto lock = std::make_shared<ModelTableLock>();
  do {
    syntaxNode();
    auto &target = lock->targets.emplace_back();
    target.origin.begin = current().range.begin;
    const auto rawName = referencedName(NameCompletionKind::LockRelation);
    target.name = canon(rawName);
    if (!rawName.empty())
      target.nameOrigin = {rawName.front().range.begin, rawName.back().range.end};
    if (target.name.size() > 2) fail("MySQL-family table locks allow a database qualifier");
    const auto modeHints = [&] {
      offer({"READ", "READ LOCAL", "WRITE"});
      if (lowPriority) offer({"LOW_PRIORITY WRITE"});
      if (maria) offer({"WRITE CONCURRENT"});
    };
    offer({"AS"});
    modeHints();
    if (eat("AS")) {
      const auto aliasBegin = previous().range.begin;
      target.alias = canon(namePart());
      if (cstRecorder_ && previous().range.end > aliasBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::TableAliasClause, {aliasBegin, previous().range.end});
    } else if (!at("READ") && !at("WRITE") && !at("LOW_PRIORITY") &&
               !at("NOWAIT") && !at("WAIT") && nameToken()) {
      const auto rawAlias = namePart();
      target.alias = canon(rawAlias);
      if (cstRecorder_ && rawAlias.range.end > rawAlias.range.begin)
        cstRecorder_->recordSpan(cst::SyntaxKind::TableAliasClause, rawAlias.range);
    }
    if (target.alias) modeHints();
    {
      CstSpanGuard modeGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
      if (eat("READ")) {
        offer({"LOCAL"});
        target.sessionMode = eat("LOCAL") ? Mode::ReadLocal : Mode::Read;
      } else if (eat("LOW_PRIORITY")) {
        if (!lowPriority)
          fail("LOW_PRIORITY WRITE was removed in MySQL 8.4", DiagnosticCode::UnsupportedVersion);
        offer({"WRITE"});
        expect("WRITE");
        target.sessionMode = Mode::LowPriorityWrite;
      } else {
        expect("WRITE");
        if (maria) offer({"CONCURRENT"});
        if (eat("CONCURRENT")) {
          if (!maria) fail("WRITE CONCURRENT requires MariaDB");
          target.sessionMode = Mode::WriteConcurrent;
        } else target.sessionMode = Mode::Write;
      }
    }
    target.origin.end = previous().range.end;
    if (cstRecorder_ && target.origin.end > target.origin.begin)
      cstRecorder_->recordSpan(cst::SyntaxKind::TableSourceNode, target.origin);
  } while (eat(","));

  if (maria) {
    offer({"WAIT", "NOWAIT"});
    if (eat("NOWAIT")) {
      lock->nowait = true;
      if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, previous().range);
    } else if (eat("WAIT")) {
      const auto waitBegin = previous().range.begin;
      eat("+");
      if (current().kind != TokenKind::Number)
        fail("MariaDB WAIT requires a nonnegative numeric literal");
      lock->decimalWaitSeconds = take().value;
      if (cstRecorder_ && previous().range.end > waitBegin)
        cstRecorder_->recordSpan(cst::SyntaxKind::OptionClause, {waitBegin, previous().range.end});
    }
  } else if (at("NOWAIT") || at("WAIT"))
    fail("explicit WAIT/NOWAIT on LOCK TABLES requires MariaDB");
  if (at(",") || at("WAIT") || at("NOWAIT"))
    fail("WAIT or NOWAIT may occur once after the entire table lock list");
  result.tableLock = std::move(lock);
  return result;
}
} // namespace quesail::sql::compiler
