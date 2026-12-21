// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "printer_internal.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"

namespace quesail::sql::compiler::printer_detail {

void Printer::printDialectAstStatement(const ModelStatement &q) {
  switch (q.kind) {
  case StatementKind::DialectAdminDdl: {
    if (const auto *d = q.ext<ModelDialectAdminDdl>()) {
      fail(std::string(dialectDdlVerbName(d->verb)) + " " +
               (d->objectKeyword.empty() ? std::string(dialectObjectKindName(d->objectKind)) : d->objectKeyword) +
               " dialect DDL has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("dialect admin DDL has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  case StatementKind::DialectGrant: {
    if (const auto *g = q.ext<ModelDialectPrivilege>()) {
      fail(std::string(dialectPrivilegeActionName(g->action)) +
               (g->objectKeyword.empty() ? "" : (" ON " + g->objectKeyword)) +
               " privilege statement has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("dialect privilege statement has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  case StatementKind::DialectMaintenance: {
    if (const auto *m = q.ext<ModelDialectMaintenance>()) {
      fail(std::string(dialectMaintenanceCommandName(m->command)) +
               " maintenance command has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("dialect maintenance command has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  case StatementKind::DialectSession: {
    if (const auto *s = q.ext<ModelDialectSession>()) {
      fail(std::string(dialectSessionCommandName(s->command)) +
               " session command has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("dialect session command has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  case StatementKind::DialectDataTransfer: {
    if (const auto *d = q.ext<ModelDialectDataTransfer>()) {
      fail(std::string(dialectDataTransferKindName(d->kind)) +
               " data transfer statement has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("dialect data transfer statement has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  case StatementKind::DialectDml: {
    if (const auto *d = q.ext<ModelDialectDml>()) {
      fail(std::string(dialectDmlKindName(d->kind)) +
               " dialect DML statement has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("dialect DML statement has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  case StatementKind::DialectDynamicExec:
    fail("EXECUTE IMMEDIATE dynamic SQL has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  case StatementKind::DialectExplain:
    fail("dialect EXPLAIN/DESCRIBE statement has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  case StatementKind::RoutineBlock: {
    if (const auto *r = q.ext<ModelDialectRoutine>()) {
      fail(std::string(dialectRoutineActionName(r->action)) + " " +
               std::string(dialectRoutineKindName(r->kind)) +
               " procedural unit has no verified SQL emitter for the target dialect",
           DiagnosticCode::UnsupportedSyntax);
    }
    fail("procedural routine block has no verified SQL emitter for the target dialect",
         DiagnosticCode::UnsupportedSyntax);
  }
  default:
    fail("unsupported dialect statement kind", DiagnosticCode::UnsupportedSyntax);
  }
}

} // namespace quesail::sql::compiler::printer_detail
