// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QJsonValue>
#include <cmath>
#include <limits>

namespace quesail {

inline qint64 jsonInteger(const QJsonValue& value, qint64 fallback = 0) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return value.toInteger(fallback);
#else
    const double number = value.toDouble(std::numeric_limits<double>::quiet_NaN());
    constexpr double minimum = static_cast<double>(std::numeric_limits<qint64>::min());
    if (!(number >= minimum && number < -minimum) || std::trunc(number) != number) return fallback;
    return static_cast<qint64>(number);
#endif
}

}
