// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql.hpp"
#include "quesail/types.hpp"

#include <QMap>
#include <QString>
#include <exception>
#include <utility>

namespace quesail {

struct SessionRetryContext {
    bool reusedSession = false;
    bool alreadyRetried = false;
    bool cancelled = false;
    bool readOnlyOperation = false;
    bool inActiveTransaction = false;
    bool atomicScript = false;
    bool protectedSessionContext = false;
    bool sessionHealthy = true;
    bool hadPartialOutput = false;
    int executedStatements = 0;
    QString errorMessage;
};

bool isSessionDisconnectError(const QString &errorMessage);
bool isPreSendWriteDisconnectError(const QString &errorMessage);
bool shouldEvictSessionOnError(bool sessionHealthy, const QString &errorMessage);
bool canTransparentlyRetryAfterDisconnect(const SessionRetryContext &ctx);

bool isReadOnlySqlStatement(const QString &sql, sql::Dialect dialect, bool compound = false);
bool isReadOnlyRedisCommand(const QString &line);
bool isReadOnlyCommandScript(DatabaseKind kind, const QString &script);

void applyJdbcKeepAliveProperties(DatabaseKind kind,
                                  const ConnectionProfile &profile,
                                  QMap<QString, QString> &properties,
                                  const QString &jdbcUrl);

template <class RunOnce, class ResetSession>
auto executeReadWithDisconnectRetry(bool reusedSession,
                                    const Cancellation &cancel,
                                    RunOnce &&runOnce,
                                    ResetSession &&resetSession)
    -> decltype(runOnce(false).first) {
    const auto isCancelled = [&cancel] { return cancel && cancel->load(); };
    bool retry = false;
    try {
        auto attempt = runOnce(false);
        const bool cancelled = isCancelled() || attempt.first.cancelled;
        SessionRetryContext ctx;
        ctx.reusedSession = reusedSession;
        ctx.alreadyRetried = false;
        ctx.cancelled = cancelled;
        ctx.readOnlyOperation = true;
        ctx.sessionHealthy = attempt.second;
        ctx.errorMessage = attempt.first.error;
        if (attempt.first.error.isEmpty() || !canTransparentlyRetryAfterDisconnect(ctx)) {
            if (!attempt.first.error.isEmpty() && shouldEvictSessionOnError(attempt.second, attempt.first.error))
                resetSession();
            return std::move(attempt.first);
        }
        resetSession();
        retry = true;
    } catch (const std::exception &e) {
        SessionRetryContext ctx;
        ctx.reusedSession = reusedSession;
        ctx.alreadyRetried = false;
        ctx.cancelled = isCancelled();
        ctx.readOnlyOperation = true;
        ctx.sessionHealthy = true;
        ctx.errorMessage = QString::fromUtf8(e.what());
        if (!canTransparentlyRetryAfterDisconnect(ctx)) {
            if (shouldEvictSessionOnError(true, ctx.errorMessage))
                resetSession();
            throw;
        }
        resetSession();
        retry = true;
    }
    if (retry && reusedSession && !isCancelled()) {
        auto second = runOnce(true);
        if (!second.first.error.isEmpty() && shouldEvictSessionOnError(second.second, second.first.error))
            resetSession();
        return std::move(second.first);
    }
    decltype(runOnce(false).first) empty;
    empty.cancelled = isCancelled();
    return empty;
}

} // namespace quesail
