// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QElapsedTimer>
#include <QSemaphore>
#include <algorithm>
#include <functional>
#include <memory>

namespace quesail {

/**
 * @brief Worker-side streaming query preview batcher.
 *
 * Emits the first row immediately so slow streaming queries still surface rows
 * before completion, throttles intermediate chunks (128 rows or 30 ms, max 2
 * in flight), and flushes any remaining buffered rows once statement execution
 * finishes so post-fetch metadata lookups (e.g. queryDataSource) never strand
 * the UI on a single preview row.
 */
class QueryPreviewDispatcher {
public:
    using EmitFn = std::function<void(QueryResult &&, std::shared_ptr<QSemaphore>)>;

    QueryPreviewDispatcher(Cancellation token, EmitFn emitBatch,
                           qsizetype rowBatch = 128,
                           qint64 intervalMs = 30,
                           qsizetype flushChunk = 512)
        : token_(std::move(token)),
          deliverySlots_(std::make_shared<QSemaphore>(2)),
          emitBatch_(std::move(emitBatch)),
          rowBatch_(rowBatch),
          intervalMs_(intervalMs),
          flushChunk_(flushChunk) {}

    void onRow(const QueryResult &partial) {
        if (!emitBatch_ || (token_ && token_->load()))
            return;
        const qsizetype available = partial.rows.size() - sentRows_;
        if (available <= 0)
            return;
        if (sentRows_ > 0 && available < rowBatch_ && delivery_.elapsed() < intervalMs_)
            return;
        if (!deliverySlots_->tryAcquire())
            return;
        emitSlice(partial, std::min<qsizetype>(rowBatch_, available));
    }

    void flush(const QueryResult &finalResult) {
        if (!emitBatch_ || (token_ && token_->load()))
            return;
        if (sentRows_ <= 0 || !finalResult.error.isEmpty() || finalResult.cancelled)
            return;
        while (!(token_ && token_->load()) && sentRows_ < finalResult.rows.size()) {
            if (!deliverySlots_->tryAcquire(1, 50))
                break;
            const qsizetype remaining = finalResult.rows.size() - sentRows_;
            emitSlice(finalResult, std::min<qsizetype>(flushChunk_, remaining));
        }
    }

    qsizetype sentRows() const { return sentRows_; }

private:
    void emitSlice(const QueryResult &source, qsizetype count) {
        QueryResult batch;
        batch.columns = source.columns;
        batch.columnTypes = source.columnTypes;
        batch.rows.reserve(int(count));
        for (qsizetype i = 0; i < count; ++i)
            batch.rows.push_back(source.rows.at(int(sentRows_ + i)));
        if (source.rows.size() > 0 && source.cachedBytes > 0)
            batch.cachedBytes = (source.cachedBytes * count) / source.rows.size();
        sentRows_ += count;
        delivery_.start();
        emitBatch_(std::move(batch), deliverySlots_);
    }

    Cancellation token_;
    std::shared_ptr<QSemaphore> deliverySlots_;
    qsizetype sentRows_ = 0;
    QElapsedTimer delivery_;
    EmitFn emitBatch_;
    qsizetype rowBatch_ = 128;
    qint64 intervalMs_ = 30;
    qsizetype flushChunk_ = 512;
};

} // namespace quesail
