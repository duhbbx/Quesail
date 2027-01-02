// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/debugger.hpp"

namespace quesail {

bool supportsPostgresTempFallback(DatabaseKind kind);

struct PlPgSqlInstrumentation {
    QString rewrittenSql;
    QSet<int> executableLines;
    QStringList variableNames;
};

// Instruments a PL/pgSQL routine into pg_temp.<tempFuncName> writing trace rows
// into pg_temp.<traceTableName> for zero-plugin, rollback-isolated debugging.
PlPgSqlInstrumentation instrumentPlPgSql(const QString &sourceSql,
                                         const QString &tempFuncName,
                                         const QString &traceTableName);

class PostgresTempDebugger {
  public:
    PostgresTempDebugger(ConnectionProfile profile,
                         DebugSession::Factory factory);
    ~PostgresTempDebugger();

    DebugCapabilities inspect(const CatalogNode &node,
                              const Cancellation &cancel);
    DebugSnapshot start(const DebugStart &start,
                        QVector<DebugBreakpoint> breakpoints,
                        const Cancellation &cancel,
                        const Cancellation &targetCancel);
    DebugSnapshot advance(DebugCommand command, const Cancellation &cancel);
    DebugSnapshot refresh(QVector<DebugBreakpoint> breakpoints);
    DebugSnapshot stop();
    std::optional<DebugSnapshot> heartbeat();

  private:
    ConnectionProfile profile_;
    DebugSession::Factory factory_;
    DebugSnapshot snapshot_;
    QVector<DebugBreakpoint> breakpoints_;
    bool ready_ = false;
};

} // namespace quesail
