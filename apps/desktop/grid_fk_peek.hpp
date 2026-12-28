// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "fk_inline_preview_popup.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QList>
#include <QModelIndex>
#include <QObject>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <optional>

class QTableView;

namespace quesail::ui {

class GridFkPeekController final : public QObject {
    Q_OBJECT

public:
    struct Config {
        std::function<std::optional<quesail::FkJumpTarget>(int column, const QVariant &value)> resolveTarget;
        std::function<std::optional<quesail::ConnectionProfile>()> profileProvider;
        std::function<void(const quesail::FkJumpTarget &, const QVariant &, FkInlinePreviewPopup::FetchDoneCallback)> fetchRow;
        std::function<void(const quesail::FkJumpTarget &, const QVariant &)> openInNewTab;
        int hoverDelayMs = 450;
        int cacheTtlMs = 15000;
        int maxCacheEntries = 32;
    };

    static GridFkPeekController *attach(QTableView *view, Config config);
    static GridFkPeekController *forView(const QTableView *view);

    void triggerPreviewAt(const QModelIndex &index);
    void clearCache();
    int cacheSize() const { return int(cache_.size()); }
    void setConfig(Config config) { config_ = std::move(config); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct CacheEntry {
        quesail::QueryResult result;
        QString error;
        qint64 expiresAtMs = 0;
    };

    GridFkPeekController(QTableView *view, Config config);
    void showPopupForIndex(const QModelIndex &index);
    void dismissPopup();
    void updateHoverCursor(const QPoint &viewportPos, Qt::KeyboardModifiers mods);
    static QString makeCacheKey(const quesail::FkJumpTarget &target, const QVariant &value);
    void putCache(const QString &key, const quesail::QueryResult &result, const QString &error);
    std::optional<CacheEntry> takeValidCache(const QString &key);

    QPointer<QTableView> view_;
    Config config_;
    QTimer hoverTimer_;
    QTimer closeGraceTimer_;
    QPersistentModelIndex hoveredIndex_;
    QPointer<FkInlinePreviewPopup> popup_;
    QHash<QString, CacheEntry> cache_;
    QList<QString> cacheOrder_;
    bool pointingCursorActive_ = false;
};

std::optional<quesail::FkJumpTarget> resolveQueryResultForeignKey(
    const quesail::MetadataSnapshotPtr &metadata,
    const QString &database,
    const QString &schema,
    const QString &sourceTableHint,
    const QString &sqlText,
    const QString &columnName,
    const QVariant &value,
    quesail::DatabaseKind dialect);

struct QueryPaneFkPeekBackend {
    std::function<std::optional<quesail::ConnectionProfile>()> profileProvider;
    std::function<void(const quesail::FkJumpTarget &, const QVariant &, FkInlinePreviewPopup::FetchDoneCallback)> fetchRow;
    std::function<void(const quesail::FkJumpTarget &, const QVariant &)> openInNewTab;
};

void installQueryPaneFkPeekBackend(QWidget *queryPane, QueryPaneFkPeekBackend backend);
std::optional<QueryPaneFkPeekBackend> queryPaneFkPeekBackend(const QWidget *queryPane);

} // namespace quesail::ui
