// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/query_cursor_paging.hpp"

#include "quesail/search_index.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>

namespace quesail {
namespace {

QJsonObject parseJsonObject(const QString &text) {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return {};
    return doc.object();
}

int effectivePageLimit(DatabaseKind driver, const QString &command, const QueryLimits &limits) {
    const QJsonObject obj = parseJsonObject(command);
    if (isSearchService(driver)) {
        const QJsonObject body = obj.value(QStringLiteral("body")).toObject();
        const int sz = body.value(QStringLiteral("size")).toInt(0);
        if (sz > 0)
            return sz;
        return limits.maxRows > 0 ? limits.maxRows : 20;
    }
    if (isMongoFamily(driver)) {
        if (obj.contains(QStringLiteral("limit"))) {
            const int lim = obj.value(QStringLiteral("limit")).toInt(0);
            if (lim > 0)
                return lim;
        }
        return limits.maxRows > 0 ? limits.maxRows : 20;
    }
    return limits.maxRows > 0 ? limits.maxRows : 50;
}

} // namespace

bool supportsQueryCursorPaging(DatabaseKind driver) {
    return isCqlFamily(driver) ||
           isSearchService(driver) ||
           isMongoFamily(driver) ||
           driver == DatabaseKind::DynamoDb;
}

QString injectCursorIntoCommand(DatabaseKind driver,
                                const QString &command,
                                const QByteArray &cursor) {
    if (cursor.isEmpty())
        return command;
    QJsonObject obj = parseJsonObject(command);
    if (obj.isEmpty())
        return command;

    if (isSearchService(driver)) {
        QJsonParseError err{};
        const QJsonDocument cursorDoc = QJsonDocument::fromJson(cursor, &err);
        if (err.error == QJsonParseError::NoError && cursorDoc.isArray()) {
            QJsonObject body = obj.value(QStringLiteral("body")).toObject();
            body.insert(QStringLiteral("search_after"), cursorDoc.array());
            body.remove(QStringLiteral("from"));
            obj.insert(QStringLiteral("body"), body);
            return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        }
        return command;
    }

    if (isMongoFamily(driver)) {
        bool ok = false;
        const qint64 skipVal = cursor.toLongLong(&ok);
        if (!ok || skipVal < 0)
            return command;
        if (obj.contains(QStringLiteral("find"))) {
            obj.insert(QStringLiteral("skip"), skipVal);
            return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        }
        if (obj.contains(QStringLiteral("aggregate"))) {
            QJsonArray pipeline = obj.value(QStringLiteral("pipeline")).toArray();
            bool replaced = false;
            for (int i = 0; i < pipeline.size(); ++i) {
                const QJsonObject stage = pipeline.at(i).toObject();
                if (stage.contains(QStringLiteral("$skip"))) {
                    pipeline.replace(i, QJsonObject{{QStringLiteral("$skip"), skipVal}});
                    replaced = true;
                    break;
                }
            }
            if (!replaced)
                pipeline.append(QJsonObject{{QStringLiteral("$skip"), skipVal}});
            obj.insert(QStringLiteral("pipeline"), pipeline);
            return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        }
        return command;
    }

    if (driver == DatabaseKind::DynamoDb) {
        QJsonParseError err{};
        const QJsonDocument cursorDoc = QJsonDocument::fromJson(cursor, &err);
        if (err.error == QJsonParseError::NoError && cursorDoc.isObject()) {
            obj.insert(QStringLiteral("exclusiveStartKey"), cursorDoc.object());
        } else {
            obj.insert(QStringLiteral("nextToken"), QString::fromUtf8(cursor));
        }
        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    }

    return command;
}

void extractNextCursorFromResult(DatabaseKind driver,
                                 const QString &command,
                                 const QueryLimits &limits,
                                 QueryResult &result) {
    result.nextPageCursor.clear();
    result.nextPageCursorKind.clear();
    if (!result.error.isEmpty() || result.cancelled || result.rows.isEmpty() || result.columns.isEmpty())
        return;

    if (isSearchService(driver)) {
        const int pageLimit = effectivePageLimit(driver, command, limits);
        if (result.rows.size() < pageLimit)
            return;
        const auto &lastRow = result.rows.last();
        int sortCol = -1;
        int docCol = -1;
        for (int c = 0; c < result.columns.size(); ++c) {
            const QString col = result.columns.at(c).toLower();
            if (col == QLatin1String("sort"))
                sortCol = c;
            else if (col == QLatin1String("document") || col == QLatin1String("_source") || col == QLatin1String("raw"))
                docCol = c;
        }
        auto tryParseSortArray = [&](const QVariant &cell) -> QByteArray {
            const QString text = cell.toString().trimmed();
            if (text.isEmpty())
                return {};
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &err);
            if (err.error == QJsonParseError::NoError && doc.isArray() && !doc.array().isEmpty())
                return doc.toJson(QJsonDocument::Compact);
            if (err.error == QJsonParseError::NoError && doc.isObject()) {
                const QJsonValue sortVal = doc.object().value(QStringLiteral("sort"));
                if (sortVal.isArray() && !sortVal.toArray().isEmpty())
                    return QJsonDocument(sortVal.toArray()).toJson(QJsonDocument::Compact);
            }
            return {};
        };
        QByteArray token;
        if (sortCol >= 0 && sortCol < lastRow.size())
            token = tryParseSortArray(lastRow.at(sortCol));
        if (token.isEmpty() && docCol >= 0 && docCol < lastRow.size())
            token = tryParseSortArray(lastRow.at(docCol));
        if (!token.isEmpty()) {
            result.nextPageCursor = token;
            result.nextPageCursorKind = QStringLiteral("search_after");
        }
        return;
    }

    if (isMongoFamily(driver)) {
        const QJsonObject obj = parseJsonObject(command);
        if (!obj.contains(QStringLiteral("find")))
            return;
        const int pageLimit = effectivePageLimit(driver, command, limits);
        if (pageLimit <= 0 || result.rows.size() < pageLimit)
            return;
        const qint64 prevSkip = qMax<qint64>(0, obj.value(QStringLiteral("skip")).toVariant().toLongLong());
        result.nextPageCursor = QByteArray::number(prevSkip + result.rows.size());
        result.nextPageCursorKind = QStringLiteral("mongo");
        return;
    }

    if (driver == DatabaseKind::DynamoDb) {
        int keyCol = -1;
        int tokenCol = -1;
        for (int c = 0; c < result.columns.size(); ++c) {
            const QString col = result.columns.at(c).toLower();
            if (col == QLatin1String("lastevaluatedkey"))
                keyCol = c;
            else if (col == QLatin1String("nexttoken"))
                tokenCol = c;
        }
        const auto &lastRow = result.rows.last();
        if (keyCol >= 0 && keyCol < lastRow.size()) {
            const QString raw = lastRow.at(keyCol).toString().trimmed();
            if (!raw.isEmpty() && raw.startsWith(QLatin1Char('{'))) {
                result.nextPageCursor = raw.toUtf8();
                result.nextPageCursorKind = QStringLiteral("dynamodb");
                return;
            }
        }
        if (tokenCol >= 0 && tokenCol < lastRow.size()) {
            const QString raw = lastRow.at(tokenCol).toString().trimmed();
            if (!raw.isEmpty()) {
                result.nextPageCursor = raw.toUtf8();
                result.nextPageCursorKind = QStringLiteral("dynamodb");
                return;
            }
        }
    }
}

QueryResult executeWithCursorPaging(Database &db,
                                    const ConnectionProfile &profile,
                                    const QString &text,
                                    const QVector<QVariant> &params,
                                    QueryLimits limits,
                                    const QByteArray &cursor,
                                    const Cancellation &cancel) {
    if (isCqlFamily(profile.driver)) {
        const auto page = db.readCqlPage(text, params, cursor, limits, cancel);
        QueryResult res = page.result;
        if (!page.nextState.isEmpty() && res.error.isEmpty() && !res.cancelled) {
            res.nextPageCursor = page.nextState;
            res.nextPageCursorKind = QStringLiteral("cql");
        }
        return res;
    }
    if (isSearchService(profile.driver) || isMongoFamily(profile.driver) ||
        profile.driver == DatabaseKind::DynamoDb) {
        const QString effective = injectCursorIntoCommand(profile.driver, text, cursor);
        QueryResult res = params.isEmpty()
            ? db.execute(effective, limits, cancel)
            : db.executeBound(effective, params, limits, cancel);
        extractNextCursorFromResult(profile.driver, effective, limits, res);
        return res;
    }
    return params.isEmpty()
        ? db.execute(text, limits, cancel)
        : db.executeBound(text, params, limits, cancel);
}

} // namespace quesail
