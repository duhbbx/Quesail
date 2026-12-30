// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/tair_support.hpp"
#include "quesail/types.hpp"

#if __has_include(<hiredis.h>)
#include <hiredis.h>
#else
#include <hiredis/hiredis.h>
#endif

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QSslSocket>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <functional>
#include <limits>
#include <stdexcept>

namespace quesail::redis_tair {

inline QSslSocket::PeerVerifyMode sslVerifyMode(const ConnectionProfile &profile) {
    return profile.ssl.verification == SslVerification::Encryption
               ? QSslSocket::VerifyNone
               : QSslSocket::VerifyPeer;
}

template <typename CommandFn, typename ReplyBytesFn, typename FailFn>
void authenticateWire(const ConnectionProfile &profile,
                      CommandFn &&runCmd,
                      ReplyBytesFn &&bytesOf,
                      FailFn &&failFn) {
    if (profile.password.isEmpty())
        return;
    const QByteArray pass = profile.password.toUtf8();
    const QByteArray user = profile.user.toUtf8();
    QVector<QByteArray> creds{"AUTH"};
    if (!user.isEmpty())
        creds << user;
    creds << pass;
    auto reply = runCmd(creds);
    if (reply->type != REDIS_REPLY_ERROR)
        return;

    QByteArray err = bytesOf(*reply);
    if (!user.isEmpty() && shouldFallbackSingleArgAuth(err, profile.driver)) {
        // Redis 5.0 / Aliyun Tair 5.0 expects single-arg AUTH account:password.
        auto combined = runCmd(QVector<QByteArray>{"AUTH", user + ':' + pass});
        if (combined->type != REDIS_REPLY_ERROR)
            return;
        err = bytesOf(*combined);
        if (profile.user.compare(QLatin1String("default"), Qt::CaseInsensitive) == 0) {
            auto passOnly = runCmd(QVector<QByteArray>{"AUTH", pass});
            if (passOnly->type != REDIS_REPLY_ERROR)
                return;
            err = bytesOf(*passOnly);
        }
    }
    const QString detail = QString::fromUtf8(err).trimmed();
    if (detail.isEmpty())
        failFn(QStringLiteral("Redis 认证失败，请检查 ACL 用户和密码"));
    failFn(QStringLiteral("%1 (%2)").arg(QStringLiteral("Redis 认证失败，请检查 ACL 用户和密码"), detail));
}

template <typename CommandFn, typename ReplyBytesFn>
QStringList probeLoadedModules(CommandFn &&runCmd, ReplyBytesFn &&bytesOf) {
    try {
        const auto reply = runCmd(QVector<QByteArray>{"MODULE", "LIST"});
        if (!reply || reply->type != REDIS_REPLY_ARRAY)
            return {};
        QStringList names;
        for (size_t i = 0; i < reply->elements; ++i) {
            const auto &entry = *reply->element[i];
            if (entry.type != REDIS_REPLY_ARRAY)
                continue;
            for (size_t j = 0; j + 1 < entry.elements; j += 2) {
                if (bytesOf(*entry.element[j]).toLower() == "name") {
                    names.append(QString::fromUtf8(bytesOf(*entry.element[j + 1])));
                    break;
                }
            }
        }
        return parseTairLoadedModules(names);
    } catch (const std::exception &) {
        return {};
    }
}

template <typename CheckedFn, typename CommandFn, typename ReplyBytesFn>
std::pair<bool, std::pair<QByteArray, qint64>> readKeySnapshot(
    const QByteArray &key,
    CheckedFn &&runCmd,
    CommandFn &&runOptionalCmd,
    ReplyBytesFn &&bytesOf,
    QString *errorOut) {
    static const QByteArray script =
        "local value = redis.call('DUMP',KEYS[1]); if not value then return false end; "
        "return {value,redis.call('PEXPIRETIME',KEYS[1])}";
    const auto reply = runCmd(QVector<QByteArray>{"EVAL_RO", script, "1", key}, key);
    if (reply->type != REDIS_REPLY_ERROR) {
        if (reply->type == REDIS_REPLY_NIL)
            return {false, {}};
        if (reply->type == REDIS_REPLY_ARRAY && reply->elements == 2 &&
            reply->element[0]->type == REDIS_REPLY_STRING &&
            reply->element[1]->type == REDIS_REPLY_INTEGER) {
            return {true, {bytesOf(*reply->element[0]), qint64(reply->element[1]->integer)}};
        }
    }
    const QByteArray err = reply->type == REDIS_REPLY_ERROR ? bytesOf(*reply) : QByteArray{};
    const QByteArray lower = err.toLower();
    const bool evalRoUnsupported = lower.contains("unknown command") ||
                                   lower.contains("eval_ro") ||
                                   lower.contains("pexpiretime");
    if (!evalRoUnsupported && reply->type == REDIS_REPLY_ERROR) {
        if (errorOut)
            *errorOut = QString::fromUtf8(err);
        return {false, {}};
    }
    // Fallback for Redis 5.0 / Aliyun Tair 5.0 without EVAL_RO / PEXPIRETIME.
    qint64 expiresAtMs = -1;
    const auto pttlReply = runOptionalCmd(QVector<QByteArray>{"PTTL", key}, key);
    if (pttlReply && pttlReply->type == REDIS_REPLY_INTEGER && pttlReply->integer > 0)
        expiresAtMs = QDateTime::currentMSecsSinceEpoch() + qint64(pttlReply->integer);
    const auto dumpReply = runOptionalCmd(QVector<QByteArray>{"DUMP", key}, key);
    if (!dumpReply || dumpReply->type == REDIS_REPLY_NIL)
        return {false, {}};
    if (dumpReply->type == REDIS_REPLY_ERROR) {
        const auto typeReply = runOptionalCmd(QVector<QByteArray>{"TYPE", key}, key);
        if (typeReply && typeReply->type == REDIS_REPLY_STATUS && isTairModuleType(bytesOf(*typeReply)))
            return {true, {QByteArrayLiteral("__tair_module__"), expiresAtMs}};
        if (errorOut)
            *errorOut = QString::fromUtf8(bytesOf(*dumpReply));
        return {false, {}};
    }
    if (dumpReply->type != REDIS_REPLY_STRING)
        return {false, {}};
    return {true, {bytesOf(*dumpReply), expiresAtMs}};
}

template <typename CommandFn, typename ReplyBytesFn, typename CellFn, typename RowFn>
bool previewModuleKey(QueryResult &result,
                      const QByteArray &key,
                      const QByteArray &rawType,
                      const RedisValuePage &page,
                      int count,
                      int cellLimit,
                      CommandFn &&runCmd,
                      ReplyBytesFn &&bytesOf,
                      CellFn &&toCell,
                      RowFn &&addRow) {
    if (!isTairModuleType(rawType))
        return false;
    const QByteArray lower = rawType.toLower();
    const QByteArray countArg = QByteArray::number(count);
    const QByteArray cursor = page.cursor.isEmpty() ? QByteArray("0") : page.cursor;

    const auto appendKvReply = [&](const redisReply &reply) {
        if (reply.type == REDIS_REPLY_ARRAY) {
            if (reply.elements % 2 == 0) {
                for (size_t i = 0; i + 1 < reply.elements; i += 2) {
                    if (!addRow({toCell(*reply.element[i]), toCell(*reply.element[i + 1])}))
                        break;
                }
            } else {
                for (size_t i = 0; i < reply.elements; ++i) {
                    if (!addRow({QString::number(qulonglong(i)), toCell(*reply.element[i])}))
                        break;
                }
            }
        } else if (reply.type != REDIS_REPLY_NIL) {
            addRow({QStringLiteral("value"), toCell(reply)});
        }
    };

    if (lower == "exstrtype") {
        result.columns = QStringList{QStringLiteral("值"), QStringLiteral("版本")};
        const auto reply = runCmd(QVector<QByteArray>{"EXGET", key}, key);
        if (reply->type == REDIS_REPLY_ERROR) {
            result.error = QString::fromUtf8(bytesOf(*reply));
            return true;
        }
        if (reply->type == REDIS_REPLY_ARRAY && reply->elements >= 1) {
            result.redisRawValue = bytesOf(*reply->element[0]).left(cellLimit);
            const QVariant ver = reply->elements >= 2 ? toCell(*reply->element[1]) : QVariant{};
            addRow({toCell(*reply->element[0]), ver});
        } else if (reply->type == REDIS_REPLY_STRING) {
            result.redisRawValue = bytesOf(*reply).left(cellLimit);
            addRow({toCell(*reply), QVariant{}});
        }
        return true;
    }

    if (lower == "tairdoc--") {
        result.columns = QStringList{QStringLiteral("值")};
        const auto reply = runCmd(QVector<QByteArray>{"JSON.GET", key, "."}, key);
        if (reply->type == REDIS_REPLY_ERROR) {
            result.error = QString::fromUtf8(bytesOf(*reply));
            return true;
        }
        if (reply->type == REDIS_REPLY_STRING) {
            result.redisRawValue = bytesOf(*reply).left(cellLimit);
            addRow({toCell(*reply)});
        }
        return true;
    }

    if (lower == "tairhash-") {
        result.columns = QStringList{QStringLiteral("字段"), QStringLiteral("值"),
                                     QStringLiteral("TTL (s)"), QStringLiteral("版本")};
        if (const auto len = runCmd(QVector<QByteArray>{"EXHLEN", key}, key); len && len->type == REDIS_REPLY_INTEGER)
            result.redisValueLength = len->integer;
        auto appendHashField = [&](const redisReply &fieldReply, const redisReply &valReply, int idx) -> bool {
            const QByteArray rawField = bytesOf(fieldReply);
            QString ttlText = QStringLiteral("-");
            QString verText = QStringLiteral("-");
            if (idx < 200) {
                if (const auto ttlRep = runCmd(QVector<QByteArray>{"EXHTTL", key, rawField}, key);
                    ttlRep && ttlRep->type == REDIS_REPLY_INTEGER) {
                    ttlText = ttlRep->integer == -1 ? QStringLiteral("永久")
                            : ttlRep->integer >= 0 ? QString::number(qlonglong(ttlRep->integer))
                                                   : QStringLiteral("-");
                }
                if (const auto verRep = runCmd(QVector<QByteArray>{"EXHVER", key, rawField}, key);
                    verRep && verRep->type == REDIS_REPLY_INTEGER && verRep->integer >= 0) {
                    verText = QString::number(qlonglong(verRep->integer));
                }
            }
            if (!addRow({toCell(fieldReply), toCell(valReply), ttlText, verText}))
                return false;
            result.redisMembers.append(rawField.size() <= cellLimit ? std::optional<QByteArray>(rawField) : std::nullopt);
            return true;
        };
        auto scan = runCmd(QVector<QByteArray>{"EXHSCAN", key, cursor, "COUNT", countArg}, key);
        if (scan && scan->type == REDIS_REPLY_ARRAY && scan->elements == 2 &&
            scan->element[1]->type == REDIS_REPLY_ARRAY) {
            const QByteArray next = bytesOf(*scan->element[0]);
            const auto &entries = *scan->element[1];
            int fieldIdx = 0;
            for (size_t i = 0; i + 1 < entries.elements; i += 2, ++fieldIdx) {
                if (!appendHashField(*entries.element[i], *entries.element[i + 1], fieldIdx))
                    break;
            }
            if (next != "0") {
                result.redisNextCursor = next;
                result.truncated = true;
            }
            return true;
        }
        const auto all = runCmd(QVector<QByteArray>{"EXHGETALL", key}, key);
        if (all->type == REDIS_REPLY_ERROR) {
            result.error = QString::fromUtf8(bytesOf(*all));
        } else if (all->type == REDIS_REPLY_ARRAY) {
            int fieldIdx = 0;
            for (size_t i = 0; i + 1 < all->elements; i += 2, ++fieldIdx) {
                if (!appendHashField(*all->element[i], *all->element[i + 1], fieldIdx))
                    break;
            }
        }
        return true;
    }

    if (lower == "tairzset_") {
        result.columns = QStringList{QStringLiteral("成员"), QStringLiteral("Score")};
        if (const auto len = runCmd(QVector<QByteArray>{"EXZCARD", key}, key); len && len->type == REDIS_REPLY_INTEGER)
            result.redisValueLength = len->integer;
        bool ok = false;
        const qint64 start = qMax<qint64>(0, cursor.toLongLong(&ok));
        const QByteArray verb = page.descending ? QByteArrayLiteral("EXZREVRANGE") : QByteArrayLiteral("EXZRANGE");
        const auto reply = runCmd(QVector<QByteArray>{
            verb, key, QByteArray::number(start), QByteArray::number(start + count - 1), "WITHSCORES"}, key);
        if (reply->type == REDIS_REPLY_ERROR) {
            result.error = QString::fromUtf8(bytesOf(*reply));
            return true;
        }
        if (reply->type == REDIS_REPLY_ARRAY) {
            for (size_t i = 0; i + 1 < reply->elements; i += 2) {
                if (!addRow({toCell(*reply->element[i]), toCell(*reply->element[i + 1])}))
                    break;
                const QByteArray rawMember = bytesOf(*reply->element[i]);
                result.redisMembers.append(rawMember.size() <= cellLimit ? std::optional<QByteArray>(rawMember) : std::nullopt);
            }
            if (reply->elements / 2 >= size_t(count)) {
                result.redisNextCursor = QByteArray::number(start + count);
                result.truncated = true;
            }
        }
        return true;
    }

    result.columns = QStringList{QStringLiteral("属性"), QStringLiteral("值")};
    if (lower == "tairgis--") {
        result.columns = QStringList{QStringLiteral("字段"), QStringLiteral("WKT")};
        const auto reply = runCmd(QVector<QByteArray>{"GIS.GETALL", key}, key);
        if (reply->type == REDIS_REPLY_ERROR) {
            result.error = QString::fromUtf8(bytesOf(*reply));
        } else if (reply->type == REDIS_REPLY_ARRAY) {
            for (size_t i = 0; i + 1 < reply->elements; i += 2) {
                if (!addRow({toCell(*reply->element[i]), toCell(*reply->element[i + 1])}))
                    break;
                const QByteArray rawField = bytesOf(*reply->element[i]);
                result.redisMembers.append(rawField.size() <= cellLimit ? std::optional<QByteArray>(rawField) : std::nullopt);
            }
        }
        return true;
    }
    if (lower == "tairbloom") {
        const auto reply = runCmd(QVector<QByteArray>{"BF.DEBUG", key}, key);
        if (reply->type == REDIS_REPLY_ERROR)
            result.error = QString::fromUtf8(bytesOf(*reply));
        else
            appendKvReply(*reply);
        return true;
    }
    if (lower == "taircpc--") {
        const auto reply = runCmd(QVector<QByteArray>{"CPC.ESTIMATE", key}, key);
        if (reply->type == REDIS_REPLY_ERROR)
            result.error = QString::fromUtf8(bytesOf(*reply));
        else
            addRow({QStringLiteral("estimate"), toCell(*reply)});
        return true;
    }
    if (lower == "tairroari") {
        const auto cnt = runCmd(QVector<QByteArray>{"TR.BITCOUNT", key}, key);
        if (cnt && cnt->type == REDIS_REPLY_INTEGER)
            addRow({QStringLiteral("bitcount"), qlonglong(cnt->integer)});
        const auto stat = runCmd(QVector<QByteArray>{"TR.STAT", key}, key);
        if (stat && stat->type == REDIS_REPLY_STRING)
            addRow({QStringLiteral("stat"), toCell(*stat)});
        return true;
    }
    if (lower == "tairts---") {
        const auto info = runCmd(QVector<QByteArray>{"EXTS.S.INFO", key}, key);
        if (info && info->type == REDIS_REPLY_ARRAY)
            appendKvReply(*info);
        const auto latest = runCmd(QVector<QByteArray>{"EXTS.S.GET", key}, key);
        if (latest && latest->type == REDIS_REPLY_ARRAY && latest->elements >= 2)
            addRow({QStringLiteral("latest"), QStringLiteral("%1 = %2").arg(toCell(*latest->element[0]).toString(), toCell(*latest->element[1]).toString())});
        return true;
    }
    if (lower == "tairsearc") {
        const auto reply = runCmd(QVector<QByteArray>{"TFT.GETINDEX", key}, key);
        if (reply->type == REDIS_REPLY_ERROR)
            result.error = QString::fromUtf8(bytesOf(*reply));
        else
            appendKvReply(*reply);
        return true;
    }
    if (lower == "tairvecto") {
        const auto reply = runCmd(QVector<QByteArray>{"TVS.GETINDEX", key}, key);
        if (reply->type == REDIS_REPLY_ERROR)
            result.error = QString::fromUtf8(bytesOf(*reply));
        else
            appendKvReply(*reply);
        return true;
    }
    return false;
}

inline QVector<QByteArray> buildTairMutationCommand(const RedisOperationRequest &request,
                                                    const QByteArray &key,
                                                    bool isCreate) {
    if (request.operation == RedisOperation::RemoveMember) {
        switch (request.editKind) {
        case RedisEditKind::TairHashField:
            return QVector<QByteArray>{"EXHDEL", key, request.field};
        case RedisEditKind::TairZsetMember:
            return QVector<QByteArray>{"EXZREM", key, request.field};
        case RedisEditKind::TairGisField:
            return QVector<QByteArray>{"GIS.DEL", key, request.field};
        default:
            return {};
        }
    }
    switch (request.editKind) {
    case RedisEditKind::TairString: {
        QVector<QByteArray> args{"EXSET", key, request.value};
        if (request.fieldTtlSeconds > 0) {
            args << "EX" << QByteArray::number(request.fieldTtlSeconds);
        } else if (!isCreate) {
            args << "KEEPTTL";
        }
        if (!isCreate && request.version >= 0) {
            args << "VER" << QByteArray::number(request.version);
        }
        return args;
    }
    case RedisEditKind::TairHashField: {
        QVector<QByteArray> args{"EXHSET", key, request.field, request.value};
        if (request.fieldTtlSeconds > 0)
            args << "EX" << QByteArray::number(request.fieldTtlSeconds);
        return args;
    }
    case RedisEditKind::TairZsetMember:
        return QVector<QByteArray>{"EXZADD", key, request.score, request.value};
    case RedisEditKind::TairDoc:
        return QVector<QByteArray>{"JSON.SET", key, ".", request.value};
    case RedisEditKind::TairGisField:
        return QVector<QByteArray>{"GIS.ADD", key, request.field, request.value};
    case RedisEditKind::TairBloomItem:
        return QVector<QByteArray>{"BF.ADD", key, request.value};
    case RedisEditKind::TairRoaringBit: {
        const QByteArray offset = request.field.isEmpty() ? request.value : request.field;
        const QByteArray bit = (!isCreate && !request.field.isEmpty() && request.value.trimmed() == "0")
                                   ? QByteArrayLiteral("0")
                                   : QByteArrayLiteral("1");
        return QVector<QByteArray>{"TR.SETBIT", key, offset, bit};
    }
    case RedisEditKind::TairCpcItem:
        return QVector<QByteArray>{"CPC.UPDATE", key, request.value};
    default:
        return {};
    }
}

template <typename CommandFn, typename ReplyBytesFn, typename DisplayKeyFn, typename AddRowFn, typename FailFn>
bool applyTairCreate(const RedisOperationRequest &request,
                     QueryResult &result,
                     CommandFn &&runCmd,
                     ReplyBytesFn &&bytesOf,
                     DisplayKeyFn &&displayKey,
                     AddRowFn &&addRow,
                     FailFn &&failFn) {
    if (!isTairEditKind(request.editKind))
        return false;
    const QByteArray &key = request.keys.first();
    const auto exists = runCmd(QVector<QByteArray>{"EXISTS", key}, key);
    if (exists && exists->type == REDIS_REPLY_ERROR)
        failFn(QString::fromUtf8(bytesOf(*exists)));
    if (exists && exists->type == REDIS_REPLY_INTEGER && exists->integer != 0) {
        addRow({displayKey(key), QStringLiteral("已跳过"), QStringLiteral("同名键已存在")});
        return true;
    }
    if (request.editKind == RedisEditKind::TairZsetMember && !isValidTairZsetScore(QString::fromUtf8(request.score)))
        failFn(QStringLiteral("TairZset 分数格式无效"));
    if (request.editKind == RedisEditKind::TairRoaringBit) {
        const QByteArray offset = request.field.isEmpty() ? request.value : request.field;
        bool ok = false;
        const qlonglong bitIndex = offset.trimmed().toLongLong(&ok);
        if (!ok || bitIndex < 0)
            failFn(QStringLiteral("TairRoaring 位偏移量须为非负整数"));
    }
    const auto cmd = buildTairMutationCommand(request, key, true);
    if (cmd.isEmpty())
        failFn(QStringLiteral("不支持的 Tair 键类型"));
    const auto reply = runCmd(cmd, key);
    if (reply && reply->type == REDIS_REPLY_ERROR)
        failFn(QString::fromUtf8(bytesOf(*reply)));
    result.affectedRows = 1;
    addRow({displayKey(key), QStringLiteral("已创建"), QString{}});
    return true;
}

inline QVector<QByteArray> buildDirectRedisMutationCommand(const RedisOperationRequest &request,
                                                           const QByteArray &key) {
    if (request.operation == RedisOperation::Edit) {
        switch (request.editKind) {
        case RedisEditKind::String: return QVector<QByteArray>{"SET", key, request.value, "KEEPTTL"};
        case RedisEditKind::HashField: return QVector<QByteArray>{"HSET", key, request.field, request.value};
        case RedisEditKind::ListItem: return QVector<QByteArray>{"LSET", key, request.field, request.value};
        case RedisEditKind::SetMember: return QVector<QByteArray>{"SADD", key, request.value};
        case RedisEditKind::SortedMember: return QVector<QByteArray>{"ZADD", key, request.score, request.value};
        case RedisEditKind::StreamEntry: return QVector<QByteArray>{"XADD", key, "*", request.field, request.value};
        default: return {};
        }
    }
    if (request.operation == RedisOperation::Expire) {
        return request.number == -1
                   ? QVector<QByteArray>{"PERSIST", key}
                   : QVector<QByteArray>{"PEXPIRE", key, QByteArray::number(request.number)};
    }
    if (request.operation == RedisOperation::Remove)
        return QVector<QByteArray>{"UNLINK", key};
    if (request.operation == RedisOperation::RemoveMember) {
        switch (request.editKind) {
        case RedisEditKind::HashField: return QVector<QByteArray>{"HDEL", key, request.field};
        case RedisEditKind::SetMember: return QVector<QByteArray>{"SREM", key, request.field};
        case RedisEditKind::SortedMember: return QVector<QByteArray>{"ZREM", key, request.field};
        default: return {};
        }
    }
    return {};
}

struct MutationStatus {
    QString status;
    QString detail;
    bool applied = false;
};

inline MutationStatus mapDirectMutationReply(const RedisOperationRequest &request,
                                             bool hasReply,
                                             int replyType,
                                             long long replyInteger,
                                             const QByteArray &errorBytes) {
    if (!hasReply)
        return {QStringLiteral("失败"), QStringLiteral("无响应"), false};
    if (replyType == REDIS_REPLY_ERROR) {
        const bool busy = errorBytes.startsWith("BUSYKEY ");
        return {busy ? QStringLiteral("已跳过") : QStringLiteral("失败"),
                busy ? QStringLiteral("目标键已存在") : QString::fromUtf8(errorBytes), false};
    }
    if (request.operation == RedisOperation::RemoveMember || request.operation == RedisOperation::Remove ||
        request.operation == RedisOperation::Expire) {
        if (replyType == REDIS_REPLY_INTEGER && replyInteger >= 1)
            return {QStringLiteral("已应用"), {}, true};
        return {QStringLiteral("已跳过"), QStringLiteral("键或成员不存在"), false};
    }
    if (request.editKind == RedisEditKind::TairString && request.version >= 0 &&
        replyType == REDIS_REPLY_NIL) {
        return {QStringLiteral("已跳过"), QStringLiteral("版本不匹配，键已变化"), false};
    }
    if (replyType == REDIS_REPLY_NIL)
        return {QStringLiteral("已跳过"), QStringLiteral("内容、过期时间或键状态已变化"), false};
    return {QStringLiteral("已应用"), {}, true};
}

template <typename CommandFn, typename ReplyBytesFn>
MutationStatus executeMutationEntry(const RedisOperationRequest &request,
                                    const RedisKeySnapshot &entry,
                                    const QByteArray &mutation,
                                    const QByteArray &strictScript,
                                    CommandFn &&runCmd,
                                    ReplyBytesFn &&bytesOf) {
    const auto mapDirectReply = [&](const auto &reply) -> MutationStatus {
        if (!reply)
            return mapDirectMutationReply(request, false, 0, 0, {});
        return mapDirectMutationReply(
            request,
            true,
            reply->type,
            reply->integer,
            reply->type == REDIS_REPLY_ERROR ? bytesOf(*reply) : QByteArray{});
    };

    if (isTairEditKind(request.editKind) &&
        (request.operation == RedisOperation::Edit || request.operation == RedisOperation::RemoveMember)) {
        const auto cmd = buildTairMutationCommand(request, entry.key, false);
        if (cmd.isEmpty())
            return {QStringLiteral("失败"), QStringLiteral("不支持的 Tair 操作"), false};
        return mapDirectReply(runCmd(cmd, entry.key));
    }
    if (request.operation == RedisOperation::Restore) {
        QVector<QByteArray> args{"RESTORE", entry.key, QByteArray::number(qMax(qint64(0), entry.expiresAtMs)), entry.dump};
        if (entry.expiresAtMs >= 0) args << "ABSTTL";
        return mapDirectReply(runCmd(args, entry.key));
    }
    const QByteArray arg3 = request.operation == RedisOperation::Expire ? QByteArray::number(request.number) : request.field;
    auto reply = runCmd(QVector<QByteArray>{"EVAL", strictScript, "1", entry.key, entry.dump,
                                            QByteArray::number(entry.expiresAtMs), arg3, request.value, request.score},
                        entry.key);
    if (reply && reply->type == REDIS_REPLY_ERROR) {
        const QByteArray lower = bytesOf(*reply).toLower();
        if (lower.contains("pexpiretime") || lower.contains("unknown command") || lower.contains("eval")) {
            if (!lower.contains("unknown command 'eval'") && !lower.contains("eval is disabled") &&
                entry.dump != "__tair_module__") {
                static const QByteArray r5Compare =
                    "local current = redis.call('DUMP', KEYS[1]); "
                    "if not current or current ~= ARGV[1] then return 0 end; ";
                const QByteArray r5Script = r5Compare + mutation +
                                            (request.operation == RedisOperation::RemoveMember ? QByteArray{} : QByteArrayLiteral("return 1"));
                auto retry = runCmd(QVector<QByteArray>{"EVAL", r5Script, "1", entry.key, entry.dump,
                                                        QByteArray::number(entry.expiresAtMs), arg3, request.value, request.score},
                                    entry.key);
                if (retry && retry->type != REDIS_REPLY_ERROR) {
                    if (retry->type == REDIS_REPLY_INTEGER && retry->integer == 1)
                        return {QStringLiteral("已应用"), {}, true};
                    return {QStringLiteral("已跳过"), QStringLiteral("内容、过期时间或键状态已变化"), false};
                }
                if (retry && !bytesOf(*retry).toLower().contains("unknown command") &&
                    !bytesOf(*retry).toLower().contains("disabled")) {
                    return {QStringLiteral("失败"), QString::fromUtf8(bytesOf(*retry)), false};
                }
            }
            const auto direct = buildDirectRedisMutationCommand(request, entry.key);
            if (!direct.isEmpty()) {
                auto directReply = runCmd(direct, entry.key);
                if (directReply && directReply->type == REDIS_REPLY_ERROR && request.operation == RedisOperation::Remove &&
                    bytesOf(*directReply).toLower().contains("unknown command")) {
                    directReply = runCmd(QVector<QByteArray>{"DEL", entry.key}, entry.key);
                }
                return mapDirectReply(directReply);
            }
        }
        return {QStringLiteral("失败"), QString::fromUtf8(bytesOf(*reply)), false};
    }
    if (reply && reply->type == REDIS_REPLY_INTEGER && reply->integer == 1)
        return {QStringLiteral("已应用"), {}, true};
    return {QStringLiteral("已跳过"), QStringLiteral("内容、过期时间或键状态已变化"), false};
}

inline QString topologyRoleLabel(const ConnectionProfile &profile, bool proxyClusterFallback) {
    if (profile.redis.mode == RedisMode::Sentinel)
        return QStringLiteral("Sentinel 主节点");
    if (proxyClusterFallback)
        return QStringLiteral("Tair Proxy");
    if (profile.driver == DatabaseKind::AliyunTair)
        return QStringLiteral("Tair 节点");
    return QStringLiteral("单机");
}

} // namespace quesail::redis_tair
