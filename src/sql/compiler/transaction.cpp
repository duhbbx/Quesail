#include "parser.hpp"
#include "quesail/sql/compiler/dialect_script_traits.hpp"

namespace quesail::sql::compiler {
bool Parser::transactionAhead() const {
  const auto tx = dialectTransactionTraits(context_.dialect);
  if (tx.usesSimplifiedBeginCommitRollback)
    return at("BEGIN") || (at("START") && at("TRANSACTION", 1)) || at("COMMIT") || at("ROLLBACK");
  const bool mssql = tx.usesSqlServerTransactions;
  const bool pg = tx.usesPostgresTransactions;
  const bool sqlite = tx.usesSqliteTransactions;
  if (tx.supportsTiDbSetTransactionProbe && at("SET")) {
    const std::size_t transaction = at("SESSION", 1) || at("GLOBAL", 1) ? 2 : 1;
    const auto probeAt = [&](std::size_t ahead) {
      return nameCompletionProbe_ && cursor_ + ahead < tokens_.size() &&
             tokens_[cursor_ + ahead].range.begin == nameCompletionProbe_->offset;
    };
    if (at("TRANSACTION", transaction) &&
        (probeAt(transaction + 1) || (at("READ", transaction + 1) &&
         (probeAt(transaction + 2) || (at("ONLY", transaction + 2) &&
          (probeAt(transaction + 3) || at("AS", transaction + 3)))))))
      return true;
  }
  if (tx.supportsOracleSetTransaction && at("SET") && at("TRANSACTION", 1)) return true;
  if (tx.supportsInformixBegin && at("BEGIN")) return true;
  if (tx.supportsMonetDbTransactions &&
      (at("START") || at("BEGIN") || at("RELEASE") ||
       (at("SET") && (at("TRANSACTION", 1) || (at("LOCAL", 1) && at("TRANSACTION", 2))))))
    return true;
  return setTransactionCharacteristicsAhead() || at("COMMIT") || at("ROLLBACK") ||
         (!mssql && at("SAVEPOINT")) || (mssql && at("SAVE")) ||
         ((pg || sqlite || dmlGrammar().mysql) && at("RELEASE")) ||
         ((pg || sqlite) && at("END")) || (pg && at("ABORT")) ||
         ((pg || dmlGrammar().mysql) && at("START")) ||
         (at("BEGIN") && (pg || sqlite || dmlGrammar().mysql || tx.supportsNetezzaBegin ||
                        tx.supportsH2Transactions ||
                        (mssql && (at("TRAN", 1) || at("TRANSACTION", 1)))));
}

void Parser::oracleTransactionOptions(ModelTransaction &control) {
  control.action = TransactionAction::OracleSet;
  control.oracleOptionsRange.begin = current().range.begin;
  CstSpanGuard optsGuard(*this, cst::SyntaxKind::OptionClause, control.oracleOptionsRange.begin);
  const auto note = [&](std::initializer_list<const char *> choices) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->oracleTransactionOptions = true;
    nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  note({"READ ONLY", "READ WRITE", "ISOLATION LEVEL", "USE ROLLBACK SEGMENT", "NAME"});
  if (eat("READ")) {
    note({"ONLY", "WRITE"});
    if (eat("ONLY")) control.access = TransactionAccess::ReadOnly;
    else { expect("WRITE"); control.access = TransactionAccess::ReadWrite; }
  } else if (eat("ISOLATION")) {
    note({"LEVEL"});
    expect("LEVEL");
    note({"READ COMMITTED", "SERIALIZABLE"});
    if (eat("SERIALIZABLE")) control.isolation = TransactionIsolation::Serializable;
    else {
      expect("READ");
      note({"COMMITTED"});
      expect("COMMITTED");
      control.isolation = TransactionIsolation::ReadCommitted;
    }
  } else if (eat("USE")) {
    note({"ROLLBACK SEGMENT"});
    expect("ROLLBACK");
    note({"SEGMENT"});
    expect("SEGMENT");
    control.oracleRollbackSegment = canon(namePart());
  } else if (!at("NAME")) {
    fail("Oracle SET TRANSACTION requires READ, ISOLATION LEVEL, USE ROLLBACK SEGMENT or NAME");
  }
  note({"NAME"});
  if (eat("NAME")) {
    if (completionNameAhead()) nameCompletionProbe_->oracleTransactionName = true;
    if (current().kind != TokenKind::String) fail("Oracle transaction name requires a quoted character literal");
    const auto label = take();
    const auto raw = context_.source.slice(label.range);
    control.oracleNationalName = !raw.empty() && (raw.front() == 'N' || raw.front() == 'n');
    control.oracleTransactionNameRange = label.range;
    control.oracleTransactionName = label.value;
  }
  if (at("READ") || at("ISOLATION") || at("USE") || at("NAME") || at(","))
    fail("Oracle SET TRANSACTION accepts a single option and an optional NAME");
  control.oracleOptionsRange.end = previous().range.end;
}

void Parser::transactionCharacteristics(ModelTransaction &control, bool start) {
  CstSpanGuard charGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  const auto tx = dialectTransactionTraits(context_.dialect);
  const bool pg = tx.usesPostgresTransactions;
  const bool monetDb = tx.supportsMonetDbTransactions;
  const bool mysql = dmlGrammar().mysql;
  bool comma = false;
  while (true) {
    noteTransactionOptions(control);
    if (eat("READ")) {
      if (control.access != TransactionAccess::Default)
        fail("transaction access mode specified more than once");
      if (eat("ONLY")) {
        control.access = TransactionAccess::ReadOnly;
        if (tx.supportsTiDbSetTransactionProbe && start) {
          if (completionNameAhead()) tiDbSnapshotNote(TiDbSnapshotCompletion::OptionalClause, {"AS OF TIMESTAMP"});
          if (at("AS")) {
            if (comma || control.consistentSnapshot)
              fail("TiDB historical transaction clauses cannot be combined with other transaction characteristics");
            control.tiDbSnapshot = tiDbSnapshotClause();
            return;
          }
        }
      } else { expect("WRITE"); control.access = TransactionAccess::ReadWrite; }
    } else if ((pg || monetDb) && eat("ISOLATION")) {
      if (control.isolation != TransactionIsolation::Default)
        fail("transaction isolation level specified more than once");
      expect("LEVEL");
      if (eat("SERIALIZABLE")) control.isolation = TransactionIsolation::Serializable;
      else if (monetDb && eat("SNAPSHOT")) control.isolation = TransactionIsolation::Snapshot;
      else if (eat("REPEATABLE")) {
        expect("READ");
        control.isolation = TransactionIsolation::RepeatableRead;
      } else {
        expect("READ");
        if (eat("COMMITTED")) control.isolation = TransactionIsolation::ReadCommitted;
        else { expect("UNCOMMITTED"); control.isolation = TransactionIsolation::ReadUncommitted; }
      }
    } else if (pg && (at("NOT") || at("DEFERRABLE"))) {
      if (control.deferrable) fail("transaction deferrability specified more than once");
      control.deferrable = !eat("NOT");
      expect("DEFERRABLE");
    } else if (mysql && eat("WITH")) {
      if (syntaxDialectTraits(context_.dialect).isTiDb && eat("CAUSAL")) {
        expect("CONSISTENCY");
        expect("ONLY");
      } else {
        if (control.consistentSnapshot) fail("consistent snapshot specified more than once");
        expect("CONSISTENT");
        expect("SNAPSHOT");
        control.consistentSnapshot = true;
      }
    } else if (!dialectTransactionCharacteristic(control)) {
      if (comma) fail("expected transaction characteristic after comma");
      break;
    }
    comma = eat(",");
    if (!comma && !pg) break;
  }
  if (control.cockroachTimestamp && control.access == TransactionAccess::ReadWrite)
    context_.report(DiagnosticCode::InvalidQueryShape, control.cockroachSnapshotOrigin,
                    "AS OF SYSTEM TIME cannot be combined with READ WRITE");
}

ModelStatement Parser::transactionStatement() {
  CstSpanGuard txGuard(*this, cst::SyntaxKind::TransactionClause, current().range.begin);
  ModelStatement statement;
  statement.kind = StatementKind::Transaction;
  auto &control = statement.transaction.emplace();
  const auto tx = dialectTransactionTraits(context_.dialect);
  if (tx.usesSimplifiedBeginCommitRollback) {
    if (at("BEGIN") || at("START")) {
      if (eat("START")) expect("TRANSACTION");
      else {
        expect("BEGIN");
        if (!eat("WORK")) eat("TRANSACTION");
      }
      control.action = TransactionAction::Begin;
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"NAME"};
      if (eat("NAME")) control.name = canon(namePart());
    } else {
      const bool commit = eat("COMMIT");
      if (!commit) expect("ROLLBACK");
      control.action = commit ? TransactionAction::Commit : TransactionAction::Rollback;
      eat("WORK");
    }
    return statement;
  }
  const bool mssql = tx.usesSqlServerTransactions;
  const bool pg = tx.usesPostgresTransactions;
  const bool sqlite = tx.usesSqliteTransactions;
  const bool mysql = dmlGrammar().mysql;
  const bool monetDb = tx.supportsMonetDbTransactions;
  const auto transactionKeyword = [&] {
    if (!eat("TRAN")) expect("TRANSACTION");
  };
  if (tx.supportsOracleSetTransaction && eat("SET")) {
    expect("TRANSACTION");
    oracleTransactionOptions(control);
    return statement;
  }
  if (tx.supportsTiDbSetTransactionProbe && eat("SET")) {
    using Site = TiDbSnapshotCompletion;
    if (at("GLOBAL")) fail("TiDB historical transaction timestamps are session-scoped");
    control.tiDbExplicitSession = eat("SESSION");
    expect("TRANSACTION");
    if (completionNameAhead()) tiDbSnapshotNote(Site::RequiredKeyword, {"READ ONLY AS OF TIMESTAMP"});
    expect("READ");
    if (completionNameAhead()) tiDbSnapshotNote(Site::RequiredKeyword, {"ONLY AS OF TIMESTAMP"});
    expect("ONLY");
    control.action = TransactionAction::SetSnapshot;
    control.access = TransactionAccess::ReadOnly;
    control.tiDbSnapshot = tiDbSnapshotClause();
    return statement;
  }
  if (monetDb && eat("SET")) {
    eat("LOCAL");
    expect("TRANSACTION");
    control.action = TransactionAction::Begin;
    transactionCharacteristics(control, true);
    return statement;
  }
  if (setTransactionCharacteristicsAhead()) {
    take();
    expect("TRANSACTION");
    control.action = TransactionAction::SetCharacteristics;
    const auto begin = cursor_;
    transactionCharacteristics(control, false);
    if (cursor_ == begin) fail("SET TRANSACTION requires a transaction characteristic");
    return statement;
  }
  if (at("BEGIN") || at("START")) {
    const bool start = eat("START");
    if (!start) expect("BEGIN");
    control.action = TransactionAction::Begin;
    if (mssql) {
      transactionKeyword();
      if (current().kind == TokenKind::Variable || current().kind == TokenKind::Parameter) {
        const auto tok = take();
        control.name = canon(NamePart{tok.value, false, tok.range});
      } else if (nameToken()) control.name = canon(namePart());
    } else if (start || monetDb) {
      expect("TRANSACTION");
    } else if (sqlite) {
      if (eat("DEFERRED")) control.mode = TransactionStartMode::Deferred;
      else if (eat("IMMEDIATE")) control.mode = TransactionStartMode::Immediate;
      else if (eat("EXCLUSIVE")) control.mode = TransactionStartMode::Exclusive;
      eat("TRANSACTION");
    } else if (tx.supportsInformixBegin) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"WORK"};
      expect("WORK");
    } else if (!eat("WORK") && (pg || tx.supportsH2Transactions)) {
      eat("TRANSACTION");
    }

    if (pg || monetDb || (mysql && start)) transactionCharacteristics(control, start);
    return statement;
  }

  if (at("SAVEPOINT") || (mssql && at("SAVE"))) {
    take();
    if (mssql) transactionKeyword();
    control.action = TransactionAction::Savepoint;
    control.name = canon(namePart());
    return statement;
  }
  if (eat("RELEASE")) {
    if (mysql || monetDb) expect("SAVEPOINT");
    else eat("SAVEPOINT");
    control.action = TransactionAction::Release;
    control.name = canon(namePart());
    return statement;
  }

  const bool commit = eat("COMMIT") || eat("END");
  if (!commit && !eat("ABORT")) expect("ROLLBACK");
  control.action = commit ? TransactionAction::Commit : TransactionAction::Rollback;
  if (mssql && (at("TRAN") || at("TRANSACTION"))) {
    transactionKeyword();
    if (current().kind == TokenKind::Variable || current().kind == TokenKind::Parameter) {
      const auto tok = take();
      control.name = canon(NamePart{tok.value, false, tok.range});
      if (!commit) control.action = TransactionAction::NamedRollback;
    } else if (nameToken()) {
      control.name = canon(namePart());
      if (!commit) control.action = TransactionAction::NamedRollback;
    }
    if (commit && at("WITH") && at("(", 1)) {
      CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
      take(); expect("(");
      expect("DELAYED_DURABILITY"); expect("=");
      if (!eat("ON")) expect("OFF");
      expect(")");
    }
  } else if (mssql && eat("WORK")) {
    // SQL Server accepts ROLLBACK WORK and COMMIT WORK.
  } else if (sqlite) {
    eat("TRANSACTION");
  } else if (!mssql && !eat("WORK") && pg) {
    eat("TRANSACTION");
  }
  if (monetDb && eat("AND")) {
    control.chain = eat("NO") ? TransactionEndOption::No : TransactionEndOption::Yes;
    expect("CHAIN");
  }
  if (tx.supportsOracleSetTransaction && !commit && completionNameAhead()) {
    nameCompletionProbe_->oracleTransactionOptions = true;
    nameCompletionProbe_->keywords = {"TO", "TO SAVEPOINT"};
  }
  if (!commit && !mssql && eat("TO")) {
    if (tx.supportsOracleSetTransaction && completionNameAhead()) {
      nameCompletionProbe_->oracleTransactionOptions = true;
      nameCompletionProbe_->keywords = {"SAVEPOINT"};
    }
    if (monetDb) expect("SAVEPOINT");
    else eat("SAVEPOINT");
    control.action = TransactionAction::RollbackTo;
    control.name = canon(namePart());
  } else {
    if ((pg || mysql) && eat("AND")) {
      control.chain = eat("NO") ? TransactionEndOption::No : TransactionEndOption::Yes;
      expect("CHAIN");
    }
    if (mysql && (at("NO") || at("RELEASE"))) {
      control.release = eat("NO") ? TransactionEndOption::No : TransactionEndOption::Yes;
      expect("RELEASE");
      if (control.chain==TransactionEndOption::Yes && control.release==TransactionEndOption::Yes)
        fail("AND CHAIN cannot be combined with RELEASE");
    }
  }
  if (context_.options.extension == SqlExtension::CockroachDb &&
      control.chain != TransactionEndOption::Default)
    fail("CockroachDB does not support AND CHAIN transaction control");
  return statement;
}
} // namespace quesail::sql::compiler
