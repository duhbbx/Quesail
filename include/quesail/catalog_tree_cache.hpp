// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include <QString>
#include <QVector>
#include <memory>
#include <optional>

namespace quesail {

enum class CatalogAdaptiveTier {
    Standard = 0,
    Lightweight = 1,
    Large = 2
};

struct CatalogScopePerf {
    qint64 lastElapsedMs = 0;
    int lastNodeCount = 0;
    bool lastTruncated = false;
    int consecutiveSlowCount = 0;
    qint64 updatedMs = 0;
};

struct CachedCatalogFolder {
    QVector<CatalogNode> nodes;
    bool truncated = false;
    QString nextCursor;
    qint64 updatedMs = 0;
    qint64 elapsedMs = 0;
};

CatalogAdaptiveTier evaluateCatalogAdaptiveTier(CatalogLoadMode mode,
                                                const CatalogScopePerf &perf);

void updateCatalogScopePerf(CatalogScopePerf &perf,
                            qint64 elapsedMs,
                            int nodeCount,
                            bool truncated,
                            qint64 nowMs);

QString catalogTreeScopeKey(const CatalogNode &parent,
                            const QString &filterSignature = {});

QString catalogPerfScopeKey(const CatalogNode &parent);

class CatalogTreeCache final {
public:
    struct Detail;

    static constexpr int kDefaultMaxScopes = 256;
    static constexpr qint64 kDefaultMaxBytes = 32LL * 1024LL * 1024LL;

    explicit CatalogTreeCache(QString dbPath,
                              int maxScopes = kDefaultMaxScopes,
                              qint64 maxBytes = kDefaultMaxBytes);

    std::optional<CachedCatalogFolder> loadFolder(const QString &profileId,
                                                  const QString &scopeKey) const;
    bool saveFolder(const QString &profileId,
                    const QString &scopeKey,
                    const CachedCatalogFolder &folder);
    void saveFolderAsync(const QString &profileId,
                         const QString &scopeKey,
                         const CachedCatalogFolder &folder);

    CatalogScopePerf loadPerf(const QString &profileId,
                              const QString &perfKey) const;
    bool savePerf(const QString &profileId,
                  const QString &perfKey,
                  const CatalogScopePerf &perf);
    void savePerfAsync(const QString &profileId,
                       const QString &perfKey,
                       const CatalogScopePerf &perf);

    void invalidateScope(const QString &profileId,
                         const QString &database = {},
                         const QString &schema = {},
                         bool clearPerf = false);
    void invalidateProfile(const QString &profileId);

    void flush() const;
    void clearMemoryCache() const;

private:
    QString dbPath_;
    int maxScopes_;
    qint64 maxBytes_;
    std::shared_ptr<Detail> detail_;
};

} // namespace quesail
