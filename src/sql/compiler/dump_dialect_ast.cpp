// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dump_internal.hpp"
#include "quesail/sql/compiler/ast_dialect_statements.hpp"

namespace quesail::sql::compiler::dump_detail {
namespace {

void clausesJson(std::ostream &out, const std::vector<DialectDdlClause> &clauses) {
  out << '[';
  for (std::size_t i = 0; i < clauses.size(); ++i) {
    if (i) out << ',';
    const auto &cl = clauses[i];
    out << "{\"kind\":" << json(dialectClauseKindName(cl.kind))
        << ",\"keyword\":" << json(cl.keyword)
        << ",\"value\":" << json(cl.value);
    if (!cl.entries.empty()) {
      out << ",\"entries\":[";
      for (std::size_t j = 0; j < cl.entries.size(); ++j) {
        if (j) out << ',';
        out << "{\"key\":" << json(cl.entries[j].first)
            << ",\"value\":" << json(cl.entries[j].second) << '}';
      }
      out << ']';
    }
    if (!cl.tokens.empty()) {
      out << ",\"tokens\":";
      strings(out, cl.tokens);
    }
    out << ",\"range\":";
    range(out, cl.origin);
    out << '}';
  }
  out << ']';
}

template <class Stmt, class QNameFn>
void emitDialectAst(std::ostream &out, const Stmt &s, const QNameFn &qname) {
  using Q = std::conditional_t<std::is_same_v<Stmt, Statement>, QualifiedName, std::vector<std::string>>;
  if (const auto *d = s.template ext<BasicDialectAdminDdl<Q>>()) {
    out << ",\"dialectAdminDdl\":{\"verb\":" << json(dialectDdlVerbName(d->verb))
        << ",\"objectKind\":" << json(dialectObjectKindName(d->objectKind))
        << ",\"objectKeyword\":" << json(d->objectKeyword)
        << ",\"orReplace\":" << (d->orReplace ? "true" : "false")
        << ",\"orAlter\":" << (d->orAlter ? "true" : "false")
        << ",\"ifExists\":" << (d->ifExists ? "true" : "false")
        << ",\"ifNotExists\":" << (d->ifNotExists ? "true" : "false")
        << ",\"temporary\":" << (d->temporary ? "true" : "false")
        << ",\"external\":" << (d->external ? "true" : "false")
        << ",\"transient\":" << (d->transient ? "true" : "false")
        << ",\"name\":";
    qname(d->name);
    if (!d->targetTable.empty()) {
      out << ",\"targetTable\":";
      qname(d->targetTable);
    }
    if (!d->onCluster.empty()) {
      out << ",\"onCluster\":";
      qname(d->onCluster);
    }
    if (!d->definer.empty()) out << ",\"definer\":" << json(d->definer);
    if (!d->sqlSecurity.empty()) out << ",\"sqlSecurity\":" << json(d->sqlSecurity);
    out << ",\"clauses\":";
    clausesJson(out, d->clauses);
    out << ",\"range\":";
    range(out, d->origin);
    out << '}';
  }
  if (const auto *g = s.template ext<BasicDialectPrivilege<Q>>()) {
    out << ",\"dialectPrivilege\":{\"action\":" << json(dialectPrivilegeActionName(g->action))
        << ",\"privileges\":";
    strings(out, g->privileges);
    out << ",\"objectKind\":" << json(dialectObjectKindName(g->objectKind))
        << ",\"objectKeyword\":" << json(g->objectKeyword)
        << ",\"objectName\":";
    qname(g->objectName);
    out << ",\"principals\":";
    strings(out, g->principals);
    out << ",\"withGrantOption\":" << (g->withGrantOption ? "true" : "false")
        << ",\"withAdminOption\":" << (g->withAdminOption ? "true" : "false")
        << ",\"cascade\":" << (g->cascade ? "true" : "false");
    if (!g->onCluster.empty()) {
      out << ",\"onCluster\":";
      qname(g->onCluster);
    }
    out << ",\"clauses\":";
    clausesJson(out, g->clauses);
    out << ",\"range\":";
    range(out, g->origin);
    out << '}';
  }
  if (const auto *m = s.template ext<BasicDialectMaintenance<Q>>()) {
    out << ",\"dialectMaintenance\":{\"command\":" << json(dialectMaintenanceCommandName(m->command))
        << ",\"targets\":[";
    for (std::size_t i = 0; i < m->targets.size(); ++i) {
      if (i) out << ',';
      qname(m->targets[i]);
    }
    out << ']';
    if (!m->onCluster.empty()) {
      out << ",\"onCluster\":";
      qname(m->onCluster);
    }
    out << ",\"sync\":" << (m->sync ? "true" : "false")
        << ",\"local\":" << (m->local ? "true" : "false")
        << ",\"noWriteToBinlog\":" << (m->noWriteToBinlog ? "true" : "false")
        << ",\"computeStatistics\":" << (m->computeStatistics ? "true" : "false");
    if (!m->killScope.empty()) out << ",\"killScope\":" << json(m->killScope);
    if (!m->killTarget.empty()) out << ",\"killTarget\":" << json(m->killTarget);
    out << ",\"clauses\":";
    clausesJson(out, m->clauses);
    out << ",\"range\":";
    range(out, m->origin);
    out << '}';
  }
  if (const auto *ss = s.template ext<BasicDialectSession<Q>>()) {
    out << ",\"dialectSession\":{\"command\":" << json(dialectSessionCommandName(ss->command));
    if (!ss->scopeKind.empty()) out << ",\"scopeKind\":" << json(ss->scopeKind);
    out << ",\"target\":";
    qname(ss->target);
    if (!ss->sourcePath.empty()) out << ",\"sourcePath\":" << json(ss->sourcePath);
    if (!ss->alias.empty()) out << ",\"alias\":" << json(ss->alias);
    if (!ss->assignedValue.empty()) out << ",\"assignedValue\":" << json(ss->assignedValue);
    out << ",\"clauses\":";
    clausesJson(out, ss->clauses);
    out << ",\"range\":";
    range(out, ss->origin);
    out << '}';
  }
  if (const auto *dt = s.template ext<BasicDialectDataTransfer<Q>>()) {
    out << ",\"dialectDataTransfer\":{\"kind\":" << json(dialectDataTransferKindName(dt->kind))
        << ",\"target\":";
    qname(dt->target);
    if (!dt->targetUri.empty()) out << ",\"targetUri\":" << json(dt->targetUri);
    if (!dt->sourceUri.empty()) out << ",\"sourceUri\":" << json(dt->sourceUri);
    out << ",\"isExport\":" << (dt->isExport ? "true" : "false")
        << ",\"options\":";
    clausesJson(out, dt->options);
    out << ",\"range\":";
    range(out, dt->origin);
    out << '}';
  }
  if (const auto *dm = s.template ext<BasicDialectDml<Q>>()) {
    out << ",\"dialectDml\":{\"kind\":" << json(dialectDmlKindName(dm->kind))
        << ",\"target\":";
    qname(dm->target);
    out << ",\"overwrite\":" << (dm->overwrite ? "true" : "false")
        << ",\"localDirectory\":" << (dm->localDirectory ? "true" : "false")
        << ",\"isDirectory\":" << (dm->isDirectory ? "true" : "false")
        << ",\"byName\":" << (dm->byName ? "true" : "false");
    if (!dm->directoryPath.empty()) out << ",\"directoryPath\":" << json(dm->directoryPath);
    if (!dm->remoteSourceFunction.empty()) out << ",\"remoteSourceFunction\":" << json(dm->remoteSourceFunction);
    out << ",\"partitionSpecs\":";
    clausesJson(out, dm->partitionSpecs);
    out << ",\"clauses\":";
    clausesJson(out, dm->clauses);
    out << ",\"range\":";
    range(out, dm->origin);
    out << '}';
  }
  if (const auto *ex = s.template ext<BasicDialectDynamicExec<Q>>()) {
    out << ",\"dialectDynamicExec\":{\"commandText\":" << json(ex->commandText)
        << ",\"intoTargets\":[";
    for (std::size_t i = 0; i < ex->intoTargets.size(); ++i) {
      if (i) out << ',';
      qname(ex->intoTargets[i]);
    }
    out << "],\"usingBindings\":";
    clausesJson(out, ex->usingBindings);
    out << ",\"clauses\":";
    clausesJson(out, ex->clauses);
    out << ",\"range\":";
    range(out, ex->origin);
    out << '}';
  }
  if (const auto *ep = s.template ext<BasicDialectExplain<Q>>()) {
    out << ",\"dialectExplain\":{\"isDescribe\":" << (ep->isDescribe ? "true" : "false")
        << ",\"analyze\":" << (ep->analyze ? "true" : "false")
        << ",\"extended\":" << (ep->extended ? "true" : "false")
        << ",\"partitions\":" << (ep->partitions ? "true" : "false")
        << ",\"formatted\":" << (ep->formatted ? "true" : "false")
        << ",\"cost\":" << (ep->cost ? "true" : "false");
    if (!ep->targetKeyword.empty()) out << ",\"targetKeyword\":" << json(ep->targetKeyword);
    out << ",\"target\":";
    qname(ep->target);
    out << ",\"clauses\":";
    clausesJson(out, ep->clauses);
    out << ",\"range\":";
    range(out, ep->origin);
    out << '}';
  }
  if (const auto *r = s.template ext<BasicDialectRoutine<Q>>()) {
    out << ",\"routineBlock\":{\"action\":" << json(dialectRoutineActionName(r->action))
        << ",\"kind\":" << json(dialectRoutineKindName(r->kind))
        << ",\"orReplace\":" << (r->orReplace ? "true" : "false")
        << ",\"ifExists\":" << (r->ifExists ? "true" : "false")
        << ",\"hasDeclare\":" << (r->hasDeclare ? "true" : "false")
        << ",\"name\":";
    qname(r->name);
    out << ",\"parameters\":[";
    for (std::size_t i = 0; i < r->parameters.size(); ++i) {
      if (i) out << ',';
      const auto &p = r->parameters[i];
      out << "{\"name\":" << json(p.name)
          << ",\"mode\":" << json(p.mode)
          << ",\"typeText\":" << json(p.typeText)
          << ",\"defaultText\":" << json(p.defaultText) << '}';
    }
    out << ']';
    if (!r->returnType.empty()) out << ",\"returnType\":" << json(r->returnType);
    if (!r->language.empty()) out << ",\"language\":" << json(r->language);
    auto emitStmts = [&](const char *key, const std::vector<DialectRoutineStmt> &list) {
      out << ",\"" << key << "\":[";
      for (std::size_t i = 0; i < list.size(); ++i) {
        if (i) out << ',';
        out << "{\"kind\":" << json(list[i].kind)
            << ",\"summary\":" << json(list[i].summary)
            << ",\"range\":";
        range(out, list[i].origin);
        out << '}';
      }
      out << ']';
    };
    emitStmts("declarations", r->declarations);
    emitStmts("bodyStatements", r->bodyStatements);
    out << ",\"bodyRange\":";
    range(out, r->bodyRange);
    out << ",\"range\":";
    range(out, r->origin);
    out << '}';
  }
}

} // namespace

void dumpDialectAstStatements(std::ostream &out, const Compilation &c, const Statement &s) {
  emitDialectAst(out, s, [&](const QualifiedName &q) { names(out, c, q); });
}

void dumpDialectAstStatements(std::ostream &out, const Compilation &, const ModelStatement &m) {
  emitDialectAst(out, m, [&](const std::vector<std::string> &q) { strings(out, q); });
}

} // namespace quesail::sql::compiler::dump_detail
