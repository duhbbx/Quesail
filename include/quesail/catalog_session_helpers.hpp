#pragma once

#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/kylin_catalog.hpp"

#include <exception>
#include <functional>
#include <stdexcept>
#include <utility>

namespace quesail {

// MySQL-family servers (except Dolt revision DBs and PolarDB-X) explicitly qualify
// information_schema queries with node.database, so browsing multiple databases
// on one connection can safely share a single catalog session.
inline bool sharesServerCatalogSession(DatabaseKind kind) {
    return isMySqlFamily(kind) && kind != DatabaseKind::Dolt && kind != DatabaseKind::PolarDbX;
}

inline ConnectionProfile resolveCatalogSessionProfile(ConnectionProfile profile, const CatalogNode &node) {
    if (profile.driver == DatabaseKind::Kylin)
        return scopeKylinProject(std::move(profile), node.database);
    if (usesTranswarpWarehouse(profile.driver) && !node.schema.isEmpty())
        profile.database = node.schema;
    if (!node.database.isEmpty() && !isFileDatabase(profile.driver) &&
        !usesSchemaAtConnection(profile.driver) && !sharesServerCatalogSession(profile.driver)) {
        profile.database = node.database;
    }
    if (isInterSystems(profile.driver))
        profile.advanced.initialSql.clear();
    if (isRedisFamily(profile.driver)) {
        profile.advanced.initialSql.clear();
        if (node.kind == QLatin1String("connection") && profile.driver == DatabaseKind::Redis)
            profile.database = QStringLiteral("0");
    }
    return profile;
}

inline bool shouldRetryCatalogDisconnect(bool reusedSession,
                                         bool cancelled,
                                         bool sessionHealthy,
                                         const QString &errorMessage) {
    return reusedSession && !cancelled &&
           (!sessionHealthy || isTransientDisconnectError(errorMessage) ||
            requiresSessionReconnectBeforeRetry(errorMessage) ||
            isReadOnlyDemotionError(errorMessage));
}

template <class RunOnce, class ResetSession>
CatalogResult executeCatalogWithDisconnectRetry(bool reusedSession,
                                                const Cancellation &token,
                                                RunOnce &&runOnce,
                                                ResetSession &&resetSession) {
    const auto isCancelled = [&token] { return token && token->load(); };
    bool retry = false;
    try {
        std::pair<CatalogResult, bool> attempt = runOnce();
        if (attempt.first.error.isEmpty() ||
            !shouldRetryCatalogDisconnect(reusedSession, isCancelled() || attempt.first.cancelled,
                                          attempt.second, attempt.first.error)) {
            return std::move(attempt.first);
        }
        resetSession();
        retry = true;
    } catch (const std::exception &e) {
        const QString err = QString::fromUtf8(e.what());
        if (!shouldRetryCatalogDisconnect(reusedSession, isCancelled(), true, err))
            throw;
        resetSession();
        retry = true;
    }
    if (retry && reusedSession && !isCancelled()) {
        std::pair<CatalogResult, bool> second = runOnce();
        return std::move(second.first);
    }
    CatalogResult empty;
    empty.cancelled = isCancelled();
    return empty;
}

} // namespace quesail
