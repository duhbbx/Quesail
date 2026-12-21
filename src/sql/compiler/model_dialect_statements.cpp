// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "model_internal.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"

namespace quesail::sql::compiler::model_detail {

void lowerDialectStatement(Compilation &c, const SelectStatement &s, ModelSelect &m) {
  auto lowerList = [&](const std::vector<QualifiedName> &src) {
    std::vector<std::vector<std::string>> out;
    out.reserve(src.size());
    for (const auto &q : src) out.push_back(qualified(c, q));
    return out;
  };
  switch (s.kind) {
  case StatementKind::DialectAdminDdl: {
    if (const auto *in = s.ext<DialectAdminDdlSyntax>()) {
      ModelDialectAdminDdl out;
      out.verb = in->verb;
      out.objectKind = in->objectKind;
      out.objectKeyword = in->objectKeyword;
      out.orReplace = in->orReplace;
      out.orAlter = in->orAlter;
      out.ifExists = in->ifExists;
      out.ifNotExists = in->ifNotExists;
      out.temporary = in->temporary;
      out.external = in->external;
      out.transient = in->transient;
      out.publicScope = in->publicScope;
      out.editionable = in->editionable;
      out.nonEditionable = in->nonEditionable;
      out.trusted = in->trusted;
      out.procedural = in->procedural;
      out.remote = in->remote;
      out.clustered = in->clustered;
      out.nonClustered = in->nonClustered;
      out.primary = in->primary;
      out.name = qualified(c, in->name);
      out.nameOrigin = in->nameOrigin;
      out.targetTable = qualified(c, in->targetTable);
      out.onCluster = qualified(c, in->onCluster);
      out.definer = in->definer;
      out.sqlSecurity = in->sqlSecurity;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectAdminDdl>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectGrant: {
    if (const auto *in = s.ext<DialectPrivilegeSyntax>()) {
      ModelDialectPrivilege out;
      out.action = in->action;
      out.grantOptionFor = in->grantOptionFor;
      out.adminOptionFor = in->adminOptionFor;
      out.privileges = in->privileges;
      out.objectKind = in->objectKind;
      out.objectKeyword = in->objectKeyword;
      out.objectName = qualified(c, in->objectName);
      out.objectOrigin = in->objectOrigin;
      out.principals = in->principals;
      out.withGrantOption = in->withGrantOption;
      out.withAdminOption = in->withAdminOption;
      out.cascade = in->cascade;
      out.onCluster = qualified(c, in->onCluster);
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectPrivilege>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectMaintenance: {
    if (const auto *in = s.ext<DialectMaintenanceSyntax>()) {
      ModelDialectMaintenance out;
      out.command = in->command;
      out.targets = lowerList(in->targets);
      out.onCluster = qualified(c, in->onCluster);
      out.sync = in->sync;
      out.local = in->local;
      out.noWriteToBinlog = in->noWriteToBinlog;
      out.computeStatistics = in->computeStatistics;
      out.killScope = in->killScope;
      out.killTarget = in->killTarget;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectMaintenance>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectSession: {
    if (const auto *in = s.ext<DialectSessionSyntax>()) {
      ModelDialectSession out;
      out.command = in->command;
      out.scopeKind = in->scopeKind;
      out.target = qualified(c, in->target);
      out.sourcePath = in->sourcePath;
      out.alias = in->alias;
      out.assignedValue = in->assignedValue;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectSession>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectDataTransfer: {
    if (const auto *in = s.ext<DialectDataTransferSyntax>()) {
      ModelDialectDataTransfer out;
      out.kind = in->kind;
      out.target = qualified(c, in->target);
      out.targetUri = in->targetUri;
      out.sourceUri = in->sourceUri;
      out.isExport = in->isExport;
      out.options = in->options;
      out.origin = in->origin;
      m.setExt<ModelDialectDataTransfer>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectDml: {
    if (const auto *in = s.ext<DialectDmlSyntax>()) {
      ModelDialectDml out;
      out.kind = in->kind;
      out.target = qualified(c, in->target);
      out.targetOrigin = in->targetOrigin;
      out.overwrite = in->overwrite;
      out.localDirectory = in->localDirectory;
      out.isDirectory = in->isDirectory;
      out.directoryPath = in->directoryPath;
      out.byName = in->byName;
      out.remoteSourceFunction = in->remoteSourceFunction;
      out.partitionSpecs = in->partitionSpecs;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectDml>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectDynamicExec: {
    if (const auto *in = s.ext<DialectDynamicExecSyntax>()) {
      ModelDialectDynamicExec out;
      out.commandText = in->commandText;
      out.intoTargets = lowerList(in->intoTargets);
      out.usingBindings = in->usingBindings;
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectDynamicExec>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::DialectExplain: {
    if (const auto *in = s.ext<DialectExplainSyntax>()) {
      ModelDialectExplain out;
      out.isDescribe = in->isDescribe;
      out.analyze = in->analyze;
      out.extended = in->extended;
      out.partitions = in->partitions;
      out.formatted = in->formatted;
      out.cost = in->cost;
      out.targetKeyword = in->targetKeyword;
      out.target = qualified(c, in->target);
      out.clauses = in->clauses;
      out.origin = in->origin;
      m.setExt<ModelDialectExplain>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  case StatementKind::RoutineBlock: {
    if (const auto *in = s.ext<DialectRoutineSyntax>()) {
      ModelDialectRoutine out;
      out.action = in->action;
      out.kind = in->kind;
      out.orReplace = in->orReplace;
      out.ifExists = in->ifExists;
      out.hasDeclare = in->hasDeclare;
      out.name = qualified(c, in->name);
      out.nameOrigin = in->nameOrigin;
      out.parameters = in->parameters;
      out.returnType = in->returnType;
      out.language = in->language;
      out.declarations = in->declarations;
      out.bodyStatements = in->bodyStatements;
      out.bodyRange = in->bodyRange;
      out.origin = in->origin;
      m.setExt<ModelDialectRoutine>(std::move(out));
    }
    m.transactionEffect = TransactionEffect::NonTransactionalWithoutCommit;
    break;
  }
  default:
    break;
  }
}

} // namespace quesail::sql::compiler::model_detail
