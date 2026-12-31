// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/sql.hpp"
#include "quesail/types.hpp"
#include "client_codec.hpp"

#include <QString>
#include <QVariant>
#include <QVector>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace quesail {

QString effectiveMySqlTextCodecName(const ConnectionProfile &p);

namespace detail {

[[noreturn]] inline void failDriver(const QString &message) {
    throw std::runtime_error(message.toUtf8().constData());
}

struct DatabaseCollector {
    QueryResult result;
    QueryLimits limits;
    const ClientCodec *codec = nullptr;
    const std::function<void(const QueryResult &)> *preview = nullptr;

    explicit DatabaseCollector(QueryLimits l, const ClientCodec *encoding = nullptr)
        : limits(l), codec(encoding) {
        if (!l.isValid())
            failDriver(QStringLiteral("%1 (%2)").arg(QStringLiteral("结果缓存限制无效"), l.validationDetail()));
    }

    QVariant text(const char *data, int size) {
        if (!data)
            return {};
        int count = std::min<int>(size, limits.maxCellBytes);
        if (limits.rejectInvalidTextEncoding && count == size) {
            static const ClientCodec utf8;
            return (codec ? *codec : utf8).decodeStrict(data, count);
        }
        const bool truncated = count < size;
        if (truncated && (!codec || codec->isUtf8()))
            count = int(snapUtf8TruncateLength(data, size_t(size), size_t(count)));
        QString value = codec ? codec->decode(data, count) : QString::fromUtf8(data, count);
        if (truncated) {
            value += QStringLiteral("… [已截断]");
            result.cellTruncated = true;
        }
        return value;
    }

    bool wantsRow() const { return !result.truncated; }

    bool add(QVector<QVariant> row) {
        qint64 bytes = 64 + qint64(row.size()) * 48;
        for (const auto &value : row) {
            bytes += value.userType() == QMetaType::QByteArray
                ? value.toByteArray().size()
                : qint64(value.toString().size()) * 2;
        }
        if (int(result.rows.size()) >= limits.maxRows || result.cachedBytes + bytes > limits.maxBytes) {
            result.truncated = true;
            return false;
        }
        result.cachedBytes += bytes;
        result.rows.push_back(std::move(row));
        if (preview && *preview)
            (*preview)(result);
        return true;
    }
};

inline void validateDriverSql(const QString &query, sql::Dialect dialect, bool definitionMode = false) {
    const QByteArray bytes = query.toUtf8();
    std::string error;
    if (bytes.contains('\0'))
        failDriver(QStringLiteral("SQL 包含无效的空字符"));
    if (definitionMode && sql::isCompoundDefinition(std::string_view(bytes.constData(), size_t(bytes.size())), dialect))
        return;
    if (!sql::isSingleStatement(std::string_view(bytes.constData(), size_t(bytes.size())), dialect, error))
        failDriver(QString::fromStdString(error));
}

} // namespace detail
} // namespace quesail
