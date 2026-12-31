// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/driver_traits.hpp"

#include <QByteArray>
#include <QDataStream>
#include <QString>
#include <QStringList>

namespace quesail::detail {

constexpr qint32 kMaxJdbcPreparedBatchRows = 8192;
constexpr int kJdbcCopyInChunkBytes = 8 * 1024 * 1024;

inline QString escapeCopyNullLiteral(const QString &value) {
    QString out = value.isEmpty() ? QStringLiteral("\\N") : value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

inline QByteArray splitCopyChunkAtNewline(QByteArray &carry, int maxBytes) {
    if (int(carry.size()) <= maxBytes) {
        QByteArray out = std::move(carry);
        carry.clear();
        return out;
    }
    const int nl = carry.lastIndexOf('\n', maxBytes - 1);
    const int cut = (nl >= 0) ? (nl + 1) : maxBytes;
    QByteArray out = carry.left(cut);
    carry.remove(0, cut);
    return out;
}

template <typename ExchangeFn, typename ConfigureFn>
BulkIngestResult runJdbcCopyInStream(const BulkIngestRequest &req,
                                     const BulkChunkProducer &producer,
                                     const Cancellation &cancel,
                                     int readTimeoutSec,
                                     bool accessReadOnly,
                                     ExchangeFn &&exchangeCopyIn,
                                     ConfigureFn &&configureStream) {
    BulkIngestResult result;
    result.engineLabel = QStringLiteral("JDBC CopyManager COPY IN");
    if (accessReadOnly || req.qualifiedTable.trimmed().isEmpty() || req.quotedColumns.isEmpty() || !producer) {
        result.supported = false;
        return result;
    }
    const QString copySql = QStringLiteral("COPY %1 (%2) FROM STDIN WITH (FORMAT csv, NULL '%3')")
                                .arg(req.qualifiedTable,
                                     req.quotedColumns.join(QStringLiteral(", ")),
                                     escapeCopyNullLiteral(req.nullMarker));
    QByteArray carry;
    QByteArray pending;
    pending.reserve(kJdbcCopyInChunkBytes);

    auto flushOne = [&](const QByteArray &bytes) -> bool {
        if (bytes.isEmpty())
            return true;
        QByteArray payload;
        QDataStream out(&payload, QIODevice::WriteOnly);
        configureStream(out);
        out << qint32(readTimeoutSec) << copySql << bytes;
        quint8 supportedFlag = 0;
        qint64 copied = 0;
        QString err;
        const bool completed = exchangeCopyIn(payload, readTimeoutSec > 0 ? (readTimeoutSec + 10) * 1000 : 0, cancel,
            [&](QDataStream &in) {
                in >> supportedFlag >> copied >> err;
            });
        if (!completed) {
            result.supported = true;
            result.cancelled = true;
            return false;
        }
        if (supportedFlag == 0) {
            result.supported = false;
            return false;
        }
        result.supported = true;
        if (!err.isEmpty()) {
            result.error = err;
            return false;
        }
        result.rowsInserted += qMax<qint64>(0, copied);
        return true;
    };

    while (true) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const QByteArray next = producer();
        if (next.isEmpty())
            break;
        carry.append(next);
        while (int(carry.size()) >= kJdbcCopyInChunkBytes) {
            const int nl = carry.lastIndexOf('\n', kJdbcCopyInChunkBytes - 1);
            if (nl < 0)
                break;
            const QByteArray slice = carry.left(nl + 1);
            carry.remove(0, nl + 1);
            if (!flushOne(slice))
                return result;
        }
    }
    while (!carry.isEmpty()) {
        const QByteArray slice = splitCopyChunkAtNewline(carry, kJdbcCopyInChunkBytes);
        if (!flushOne(slice))
            return result;
    }
    return result;
}

} // namespace quesail::detail
