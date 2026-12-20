// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/i18n.hpp"

#include <QString>
#include <exception>
#include <type_traits>
#include <utility>

namespace quesail {

template <typename T>
struct SafeResult {
    bool ok = false;
    T value{};
    QString error;

    static SafeResult success(T v) {
        SafeResult out;
        out.ok = true;
        out.value = std::move(v);
        return out;
    }

    static SafeResult failure(QString msg) {
        SafeResult out;
        out.ok = false;
        out.error = msg.isEmpty() ? quesail::trText(QStringLiteral("未知内部异常")) : std::move(msg);
        return out;
    }
};

template <>
struct SafeResult<void> {
    bool ok = false;
    QString error;

    static SafeResult success() {
        SafeResult out;
        out.ok = true;
        return out;
    }

    static SafeResult failure(QString msg) {
        SafeResult out;
        out.ok = false;
        out.error = msg.isEmpty() ? quesail::trText(QStringLiteral("未知内部异常")) : std::move(msg);
        return out;
    }
};

template <typename Fn>
auto catchToSafeResult(Fn &&fn) noexcept -> SafeResult<std::decay_t<decltype(fn())>> {
    using R = std::decay_t<decltype(fn())>;
    try {
        if constexpr (std::is_void_v<R>) {
            fn();
            return SafeResult<void>::success();
        } else {
            return SafeResult<R>::success(fn());
        }
    } catch (const std::exception &error) {
        return SafeResult<R>::failure(QString::fromUtf8(error.what()));
    } catch (...) {
        return SafeResult<R>::failure(quesail::trText(QStringLiteral("未知内部异常")));
    }
}

} // namespace quesail
