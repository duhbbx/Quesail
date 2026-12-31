// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QVariant>
#include <QVector>
#include <cstdint>

namespace quesail::driver_host_protocol {

inline qint64 jsonLongLong(const QJsonValue &v, qint64 fallback = 0) {
    if (v.isUndefined() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toVariant().toLongLong(&ok);
    return ok ? n : fallback;
}

inline QJsonObject encodeVariant(const QVariant &value) {
    QJsonObject obj;
    if (!value.isValid() || value.isNull()) {
        obj.insert(QStringLiteral("t"), QStringLiteral("null"));
        return obj;
    }
    const int typeId = value.userType();
    if (typeId == QMetaType::Bool) {
        obj.insert(QStringLiteral("t"), QStringLiteral("bool"));
        obj.insert(QStringLiteral("v"), value.toBool());
    } else if (typeId == QMetaType::Int || typeId == QMetaType::UInt ||
               typeId == QMetaType::LongLong || typeId == QMetaType::ULongLong ||
               typeId == QMetaType::Short || typeId == QMetaType::UShort) {
        obj.insert(QStringLiteral("t"), QStringLiteral("i64"));
        obj.insert(QStringLiteral("v"), QString::number(value.toLongLong()));
    } else if (typeId == QMetaType::Double || typeId == QMetaType::Float) {
        obj.insert(QStringLiteral("t"), QStringLiteral("f64"));
        obj.insert(QStringLiteral("v"), value.toDouble());
    } else if (typeId == QMetaType::QByteArray) {
        obj.insert(QStringLiteral("t"), QStringLiteral("bytes"));
        obj.insert(QStringLiteral("v"), QString::fromLatin1(value.toByteArray().toBase64()));
    } else {
        obj.insert(QStringLiteral("t"), QStringLiteral("str"));
        obj.insert(QStringLiteral("v"), value.toString());
    }
    return obj;
}

inline QVariant decodeVariant(const QJsonValue &raw) {
    if (!raw.isObject())
        return raw.toVariant();
    const QJsonObject obj = raw.toObject();
    const QString tag = obj.value(QStringLiteral("t")).toString();
    if (tag == QLatin1String("null"))
        return QVariant();
    if (tag == QLatin1String("bool"))
        return obj.value(QStringLiteral("v")).toBool();
    if (tag == QLatin1String("i64"))
        return obj.value(QStringLiteral("v")).toString().toLongLong();
    if (tag == QLatin1String("f64"))
        return obj.value(QStringLiteral("v")).toDouble();
    if (tag == QLatin1String("bytes"))
        return QByteArray::fromBase64(obj.value(QStringLiteral("v")).toString().toLatin1());
    return obj.value(QStringLiteral("v")).toString();
}

inline QJsonObject encodeLimits(const QueryLimits &limits) {
    QJsonObject obj;
    obj.insert(QStringLiteral("maxRows"), limits.maxRows);
    obj.insert(QStringLiteral("maxBytes"), QString::number(limits.maxBytes));
    obj.insert(QStringLiteral("maxCellBytes"), limits.maxCellBytes);
    obj.insert(QStringLiteral("rejectInvalidTextEncoding"), limits.rejectInvalidTextEncoding);
    obj.insert(QStringLiteral("collectServerOutput"), limits.collectServerOutput);
    return obj;
}

inline QueryLimits decodeLimits(const QJsonObject &obj) {
    QueryLimits limits;
    limits.maxRows = obj.value(QStringLiteral("maxRows")).toInt(limits.maxRows);
    const QString maxBytesStr = obj.value(QStringLiteral("maxBytes")).toString();
    if (!maxBytesStr.isEmpty())
        limits.maxBytes = maxBytesStr.toLongLong();
    else if (obj.contains(QStringLiteral("maxBytes")))
        limits.maxBytes = jsonLongLong(obj.value(QStringLiteral("maxBytes")), limits.maxBytes);
    limits.maxCellBytes = obj.value(QStringLiteral("maxCellBytes")).toInt(limits.maxCellBytes);
    limits.rejectInvalidTextEncoding =
        obj.value(QStringLiteral("rejectInvalidTextEncoding")).toBool(false);
    limits.collectServerOutput = obj.value(QStringLiteral("collectServerOutput")).toBool(false);
    return limits;
}

inline QJsonObject encodeProfile(const ConnectionProfile &p) {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), p.id);
    obj.insert(QStringLiteral("name"), p.name);
    obj.insert(QStringLiteral("driver"), databaseKindKey(p.driver));
    obj.insert(QStringLiteral("host"), p.host);
    obj.insert(QStringLiteral("port"), p.port);
    obj.insert(QStringLiteral("database"), p.database);
    obj.insert(QStringLiteral("user"), p.user);
    // Sent strictly over the private stdin pipe to the child host; never echoed or logged.
    obj.insert(QStringLiteral("password"), p.password);
    obj.insert(QStringLiteral("readOnly"), p.readOnly);
    obj.insert(QStringLiteral("tls"), p.tls);
    obj.insert(QStringLiteral("connectTimeout"), p.advanced.connectTimeout);
    obj.insert(QStringLiteral("readTimeout"), p.advanced.readTimeout);
    obj.insert(QStringLiteral("sqlServerOdbcDriver"), int(p.advanced.sqlServerOdbcDriver));
    obj.insert(QStringLiteral("sqlServerDriverMode"), int(p.advanced.sqlServerDriverMode));
    return obj;
}

inline ConnectionProfile decodeProfile(const QJsonObject &obj) {
    ConnectionProfile p;
    p.id = obj.value(QStringLiteral("id")).toString();
    p.name = obj.value(QStringLiteral("name")).toString();
    p.driver = databaseKindFromKey(obj.value(QStringLiteral("driver")).toString());
    p.host = obj.value(QStringLiteral("host")).toString(p.host);
    p.port = obj.value(QStringLiteral("port")).toInt(p.port);
    p.database = obj.value(QStringLiteral("database")).toString();
    p.user = obj.value(QStringLiteral("user")).toString();
    p.password = obj.value(QStringLiteral("password")).toString();
    p.readOnly = obj.value(QStringLiteral("readOnly")).toBool(false);
    p.tls = obj.value(QStringLiteral("tls")).toBool(true);
    p.advanced.connectTimeout = obj.value(QStringLiteral("connectTimeout")).toInt(p.advanced.connectTimeout);
    p.advanced.readTimeout = obj.value(QStringLiteral("readTimeout")).toInt(p.advanced.readTimeout);
    p.advanced.sqlServerOdbcDriver =
        static_cast<SqlServerOdbcDriver>(obj.value(QStringLiteral("sqlServerOdbcDriver")).toInt(0));
    p.advanced.sqlServerDriverMode =
        static_cast<SqlServerDriverMode>(obj.value(QStringLiteral("sqlServerDriverMode")).toInt(0));
    return p;
}

inline QJsonObject encodeQueryResult(const QueryResult &res) {
    QJsonObject obj;
    QJsonArray cols;
    for (const QString &col : res.columns)
        cols.append(col);
    obj.insert(QStringLiteral("columns"), cols);
    QJsonArray rows;
    for (const auto &row : res.rows) {
        QJsonArray jrow;
        for (const QVariant &cell : row)
            jrow.append(encodeVariant(cell));
        rows.append(jrow);
    }
    obj.insert(QStringLiteral("rows"), rows);
    obj.insert(QStringLiteral("affectedRows"), QString::number(res.affectedRows));
    obj.insert(QStringLiteral("cachedBytes"), QString::number(res.cachedBytes));
    obj.insert(QStringLiteral("truncated"), res.truncated);
    obj.insert(QStringLiteral("cancelled"), res.cancelled);
    obj.insert(QStringLiteral("error"), res.error);
    obj.insert(QStringLiteral("elapsedMs"), QString::number(res.elapsedMs));
    return obj;
}

inline QueryResult decodeQueryResult(const QJsonObject &obj, const QueryLimits &limits) {
    QueryResult res;
    const QJsonArray cols = obj.value(QStringLiteral("columns")).toArray();
    for (int i = 0; i < int(cols.size()); ++i)
        res.columns.push_back(cols.at(i).toString());

    const QJsonArray rows = obj.value(QStringLiteral("rows")).toArray();
    const bool enforceLimits = limits.isValid();
    for (int r = 0; r < int(rows.size()); ++r) {
        if (enforceLimits && int(res.rows.size()) >= limits.maxRows) {
            res.truncated = true;
            break;
        }
        const QJsonArray jrow = rows.at(r).toArray();
        QVector<QVariant> row;
        row.reserve(int(jrow.size()));
        qint64 rowBytes = 64 + qint64(jrow.size()) * 48;
        for (int c = 0; c < int(jrow.size()); ++c) {
            QVariant cell = decodeVariant(jrow.at(c));
            rowBytes += cell.userType() == QMetaType::QByteArray
                            ? cell.toByteArray().size()
                            : qint64(cell.toString().size()) * 2;
            row.push_back(std::move(cell));
        }
        if (enforceLimits && res.cachedBytes + rowBytes > limits.maxBytes) {
            res.truncated = true;
            break;
        }
        res.cachedBytes += rowBytes;
        res.rows.push_back(std::move(row));
    }

    res.affectedRows = obj.value(QStringLiteral("affectedRows")).toString().toLongLong();
    if (obj.value(QStringLiteral("truncated")).toBool(false))
        res.truncated = true;
    res.cancelled = obj.value(QStringLiteral("cancelled")).toBool(false);
    res.error = obj.value(QStringLiteral("error")).toString();
    res.elapsedMs = obj.value(QStringLiteral("elapsedMs")).toString().toLongLong();
    return res;
}

inline QString redactSecret(QString message, const QString &secret) {
    if (!secret.isEmpty() && secret.size() >= 2)
        message.replace(secret, QStringLiteral("***"));
    return message;
}

} // namespace quesail::driver_host_protocol
