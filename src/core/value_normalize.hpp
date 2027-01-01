// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QMetaType>
#include <QString>
#include <QTime>
#include <QVariant>
#include <cmath>
#include <functional>
#include <optional>

namespace quesail::transfer_detail {

inline QString extractBaseColumnType(const QString &typeSql) {
    QString t = typeSql.trimmed();
    const int paren = t.indexOf(QLatin1Char('('));
    if (paren >= 0)
        t = t.left(paren).trimmed();
    const int sp = t.indexOf(QLatin1Char(' '));
    if (sp >= 0)
        t = t.left(sp).trimmed();
    return t.toUpper();
}

inline QVariant normalizeValueForTargetColumn(const QVariant &value,
                                              const TableColumn &targetCol,
                                              DatabaseKind /*targetKind*/) {
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::QDateTime)
        return value.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (value.userType() == QMetaType::QDate)
        return value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    if (value.userType() == QMetaType::QTime)
        return value.toTime().toString(QStringLiteral("HH:mm:ss"));

    const QString base = extractBaseColumnType(targetCol.type);
    const bool isBoolTarget = (base == QLatin1String("BOOLEAN") || base == QLatin1String("BOOL"));
    const bool isIntTarget =
        (base == QLatin1String("TINYINT") || base == QLatin1String("INT1") ||
         base == QLatin1String("SMALLINT") || base == QLatin1String("INT2") ||
         base == QLatin1String("SMALLSERIAL") || base == QLatin1String("SERIAL2") ||
         base == QLatin1String("MEDIUMINT") || base == QLatin1String("INT") ||
         base == QLatin1String("INTEGER") || base == QLatin1String("INT4") ||
         base == QLatin1String("SERIAL") || base == QLatin1String("SERIAL4") ||
         base == QLatin1String("BIGINT") || base == QLatin1String("INT8") ||
         base == QLatin1String("BIGSERIAL") || base == QLatin1String("SERIAL8"));
    const bool isFloatTarget =
        (base == QLatin1String("FLOAT") || base == QLatin1String("FLOAT4") ||
         base == QLatin1String("REAL") || base == QLatin1String("DOUBLE") ||
         base == QLatin1String("FLOAT8") || base == QLatin1String("BINARY_FLOAT") ||
         base == QLatin1String("BINARY_DOUBLE"));
    const bool isTextTarget =
        (base == QLatin1String("TEXT") || base == QLatin1String("CLOB") ||
         base == QLatin1String("NCLOB") || base == QLatin1String("CHAR") ||
         base == QLatin1String("NCHAR") || base == QLatin1String("CHARACTER") ||
         base.startsWith(QLatin1String("VARCHAR")) || base.startsWith(QLatin1String("NVARCHAR")));

    const int typeId = value.userType();
    if (typeId == QMetaType::Bool) {
        if (isBoolTarget)
            return value;
        if (isTextTarget)
            return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return QVariant(qint64(value.toBool() ? 1 : 0));
    }

    if (isBoolTarget) {
        if (typeId == QMetaType::Int || typeId == QMetaType::LongLong ||
            typeId == QMetaType::UInt || typeId == QMetaType::ULongLong) {
            return QVariant(value.toLongLong() != 0);
        }
        if (typeId == QMetaType::QByteArray) {
            const QByteArray bytes = value.toByteArray();
            if (bytes.size() == 1 && (bytes.at(0) == 0 || bytes.at(0) == 1))
                return QVariant(bytes.at(0) != 0);
        }
        if (typeId == QMetaType::QString) {
            const QString s = value.toString().trimmed().toLower();
            if (s == QLatin1String("1") || s == QLatin1String("true") ||
                s == QLatin1String("t") || s == QLatin1String("y") ||
                s == QLatin1String("yes")) {
                return QVariant(true);
            }
            if (s == QLatin1String("0") || s == QLatin1String("false") ||
                s == QLatin1String("f") || s == QLatin1String("n") ||
                s == QLatin1String("no")) {
                return QVariant(false);
            }
        }
    } else if (isIntTarget) {
        if (typeId == QMetaType::QString) {
            const QString s = value.toString().trimmed();
            bool ok = false;
            const qlonglong n = s.toLongLong(&ok, 10);
            if (ok)
                return QVariant(qint64(n));
            const QString lower = s.toLower();
            if (lower == QLatin1String("true") || lower == QLatin1String("t"))
                return QVariant(qint64(1));
            if (lower == QLatin1String("false") || lower == QLatin1String("f"))
                return QVariant(qint64(0));
        }
    } else if (isFloatTarget) {
        if (typeId == QMetaType::QString) {
            bool ok = false;
            const double d = value.toString().trimmed().toDouble(&ok);
            if (ok && std::isfinite(d))
                return QVariant(d);
        }
    }

    return value;
}

inline bool isBooleanLikeColumnType(const QString &typeSql) {
    const QString compact = typeSql.trimmed().toUpper().remove(QLatin1Char(' '));
    return compact == QLatin1String("BOOLEAN") || compact == QLatin1String("BOOL") ||
           compact == QLatin1String("BIT") || compact == QLatin1String("BIT(1)") ||
           compact == QLatin1String("TINYINT(1)");
}

inline std::optional<bool> parseCanonicalBoolText(const QString &s, bool allowSingleCharTF) {
    const QString norm = s.trimmed().toLower();
    if (norm == QLatin1String("true") || norm == QLatin1String("1"))
        return true;
    if (norm == QLatin1String("false") || norm == QLatin1String("0"))
        return false;
    if (allowSingleCharTF) {
        if (norm == QLatin1String("t"))
            return true;
        if (norm == QLatin1String("f"))
            return false;
    }
    return std::nullopt;
}

inline bool compareNormalizedSampleValues(const QVariant &a, const QVariant &b,
                                          const QString &srcType, const QString &dstType,
                                          const std::function<QString(const QString &)> &normalizeTs) {
    if ((!a.isValid() || a.isNull()) && (!b.isValid() || b.isNull()))
        return true;
    if ((!a.isValid() || a.isNull()) != (!b.isValid() || b.isNull()))
        return false;
    if (a == b)
        return true;
    auto normStr = [&](const QVariant &v) -> QString {
        if (v.userType() == QMetaType::Bool)
            return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        if (v.userType() == QMetaType::QDateTime)
            return normalizeTs(v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")));
        if (v.userType() == QMetaType::QDate)
            return v.toDate().toString(QStringLiteral("yyyy-MM-dd"));
        if (v.userType() == QMetaType::QTime)
            return normalizeTs(v.toTime().toString(QStringLiteral("HH:mm:ss.zzz")));
        if (v.userType() == QMetaType::QByteArray)
            return QString::fromLatin1(v.toByteArray().toHex());
        return normalizeTs(v.toString());
    };
    const QString sa = normStr(a);
    const QString sb = normStr(b);
    if (sa == sb)
        return true;
    if (a.userType() == QMetaType::Bool || b.userType() == QMetaType::Bool ||
        isBooleanLikeColumnType(srcType) || isBooleanLikeColumnType(dstType)) {
        const auto ba = parseCanonicalBoolText(sa, true);
        const auto bb = parseCanonicalBoolText(sb, true);
        if (ba && bb)
            return *ba == *bb;
    }
    bool okA = false, okB = false;
    const double da = sa.toDouble(&okA);
    const double db = sb.toDouble(&okB);
    if (okA && okB)
        return std::abs(da - db) <= 1e-9 * qMax(1.0, qMax(std::abs(da), std::abs(db)));
    if ((sa.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 && sb == QLatin1String("1")) ||
        (sa.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 && sb == QLatin1String("0")) ||
        (sb.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 && sa == QLatin1String("1")) ||
        (sb.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 && sa == QLatin1String("0"))) {
        return true;
    }
    return false;
}

} // namespace quesail::transfer_detail
