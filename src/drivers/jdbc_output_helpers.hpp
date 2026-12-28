// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/server_output_helpers.hpp"
#include "quesail/types.hpp"

#include <QDataStream>
#include <stdexcept>

namespace quesail::detail {

inline void readJdbcServerMessages(QDataStream& in, QueryResult& result) {
    qint32 count = 0;
    in >> count;
    if (in.status() != QDataStream::Ok || count < 0 || count > kMaxServerMessages + 16)
        throw std::runtime_error("JDBC 服务端输出数量无效");
    ServerMessageBuffer buffer;
    for (int i = 0; i < count; ++i) {
        QString line;
        in >> line;
        if (in.status() != QDataStream::Ok)
            throw std::runtime_error("JDBC 服务端输出数据不完整");
        buffer.append(std::move(line), true);
    }
    bool truncated = false;
    in >> truncated;
    if (in.status() != QDataStream::Ok)
        throw std::runtime_error("JDBC 服务端输出状态不完整");
    buffer.truncated = buffer.truncated || truncated;
    buffer.applyTo(result);
}

} // namespace quesail::detail
