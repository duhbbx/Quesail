// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tair_support.hpp"

#include <QSet>
#include <cmath>

namespace quesail {

const QVector<TairModuleTypeInfo> &tairModuleTypes() {
    static const QVector<TairModuleTypeInfo> kTypes{
        {QByteArrayLiteral("exstrtype"), QStringLiteral("TairString"), true},
        {QByteArrayLiteral("tairhash-"), QStringLiteral("TairHash"), false},
        {QByteArrayLiteral("tairzset_"), QStringLiteral("TairZset"), false},
        {QByteArrayLiteral("TairDoc--"), QStringLiteral("TairDoc"), true},
        {QByteArrayLiteral("tairgis--"), QStringLiteral("TairGIS"), false},
        {QByteArrayLiteral("tairbloom"), QStringLiteral("TairBloom"), false},
        {QByteArrayLiteral("taircpc--"), QStringLiteral("TairCpc"), false},
        {QByteArrayLiteral("tairroari"), QStringLiteral("TairRoaring"), false},
        {QByteArrayLiteral("tairts---"), QStringLiteral("TairTS"), false},
        {QByteArrayLiteral("tairsearc"), QStringLiteral("TairSearch"), false},
        {QByteArrayLiteral("tairvecto"), QStringLiteral("TairVector"), false},
    };
    return kTypes;
}

bool isTairModuleType(const QByteArray &rawType) {
    const auto &types = tairModuleTypes();
    for (int i = 0; i < int(types.size()); ++i) {
        if (types.at(i).rawType.compare(rawType, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

QString tairModuleDisplayName(const QString &rawType) {
    const QByteArray key = rawType.toLatin1();
    const auto &types = tairModuleTypes();
    for (int i = 0; i < int(types.size()); ++i) {
        if (types.at(i).rawType.compare(key, Qt::CaseInsensitive) == 0)
            return types.at(i).displayName;
    }
    return rawType;
}

bool isTairTextPreviewType(const QString &rawType) {
    const QByteArray key = rawType.toLatin1();
    const auto &types = tairModuleTypes();
    for (int i = 0; i < int(types.size()); ++i) {
        if (types.at(i).rawType.compare(key, Qt::CaseInsensitive) == 0)
            return types.at(i).supportsTextViewer;
    }
    return false;
}

bool isTairEditKind(RedisEditKind kind) {
    static constexpr RedisEditKind kTairKinds[] = {
        RedisEditKind::TairString, RedisEditKind::TairHashField, RedisEditKind::TairZsetMember,
        RedisEditKind::TairDoc, RedisEditKind::TairGisField, RedisEditKind::TairBloomItem,
        RedisEditKind::TairRoaringBit, RedisEditKind::TairCpcItem,
    };
    for (int i = 0; i < int(sizeof(kTairKinds) / sizeof(kTairKinds[0])); ++i) {
        if (kTairKinds[i] == kind)
            return true;
    }
    return false;
}

std::optional<RedisEditKind> tairEditKindForRawType(const QString &rawType) {
    const QByteArray lower = rawType.toLatin1().toLower();
    if (lower == "exstrtype") return RedisEditKind::TairString;
    if (lower == "tairhash-") return RedisEditKind::TairHashField;
    if (lower == "tairzset_") return RedisEditKind::TairZsetMember;
    if (lower == "tairdoc--") return RedisEditKind::TairDoc;
    if (lower == "tairgis--") return RedisEditKind::TairGisField;
    if (lower == "tairbloom") return RedisEditKind::TairBloomItem;
    if (lower == "tairroari") return RedisEditKind::TairRoaringBit;
    if (lower == "taircpc--") return RedisEditKind::TairCpcItem;
    return std::nullopt;
}

bool isTairEditableType(const QString &rawType) {
    return tairEditKindForRawType(rawType).has_value();
}

bool isTairMemberRemovableType(const QString &rawType) {
    const QByteArray lower = rawType.toLatin1().toLower();
    return lower == "tairhash-" || lower == "tairzset_" || lower == "tairgis--";
}

bool isValidTairZsetScore(const QString &scoreText) {
    const QString trimmed = scoreText.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QStringList parts = trimmed.split(QLatin1Char('#'));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString &part = parts.at(i);
        if (part.isEmpty())
            return false;
        bool ok = false;
        const double value = part.toDouble(&ok);
        if (!ok || !std::isfinite(value))
            return false;
    }
    return true;
}

QStringList tairCommandNames() {
    return QStringList{
        // TairString
        QStringLiteral("EXSET"), QStringLiteral("EXGET"), QStringLiteral("EXSETVER"),
        QStringLiteral("EXINCRBY"), QStringLiteral("EXINCRBYFLOAT"), QStringLiteral("EXCAS"),
        QStringLiteral("EXCAD"), QStringLiteral("EXAPPEND"), QStringLiteral("EXPREPEND"),
        QStringLiteral("EXGAE"),
        // TairHash
        QStringLiteral("EXHSET"), QStringLiteral("EXHSETNX"), QStringLiteral("EXHMSET"),
        QStringLiteral("EXHGET"), QStringLiteral("EXHGETWITHVER"), QStringLiteral("EXHMGET"),
        QStringLiteral("EXHMGETWITHVER"), QStringLiteral("EXHGETALL"), QStringLiteral("EXHSCAN"),
        QStringLiteral("EXHDEL"), QStringLiteral("EXHLEN"), QStringLiteral("EXHEXISTS"),
        QStringLiteral("EXHSTRLEN"), QStringLiteral("EXHKEYS"), QStringLiteral("EXHVALS"),
        QStringLiteral("EXHINCRBY"), QStringLiteral("EXHINCRBYFLOAT"), QStringLiteral("EXHVER"),
        QStringLiteral("EXHTTL"), QStringLiteral("EXHPTTL"), QStringLiteral("EXHEXPIRE"),
        QStringLiteral("EXHPEXPIRE"), QStringLiteral("EXHEXPIREAT"), QStringLiteral("EXHPEXPIREAT"),
        QStringLiteral("EXHSETVER"),
        // TairZset
        QStringLiteral("EXZADD"), QStringLiteral("EXZINCRBY"), QStringLiteral("EXZREM"),
        QStringLiteral("EXZREMRANGEBYSCORE"), QStringLiteral("EXZREMRANGEBYRANK"),
        QStringLiteral("EXZREMRANGEBYLEX"), QStringLiteral("EXZSCORE"), QStringLiteral("EXZRANGE"),
        QStringLiteral("EXZREVRANGE"), QStringLiteral("EXZRANGEBYSCORE"),
        QStringLiteral("EXZREVRANGEBYSCORE"), QStringLiteral("EXZRANGEBYLEX"),
        QStringLiteral("EXZREVRANGEBYLEX"), QStringLiteral("EXZCARD"), QStringLiteral("EXZRANK"),
        QStringLiteral("EXZREVRANK"), QStringLiteral("EXZCOUNT"), QStringLiteral("EXZLEXCOUNT"),
        // TairDoc (JSON)
        QStringLiteral("JSON.SET"), QStringLiteral("JSON.GET"), QStringLiteral("JSON.DEL"),
        QStringLiteral("JSON.TYPE"), QStringLiteral("JSON.MGET"), QStringLiteral("JSON.NUMINCRBY"),
        QStringLiteral("JSON.STRAPPEND"), QStringLiteral("JSON.STRLEN"), QStringLiteral("JSON.ARRAPPEND"),
        QStringLiteral("JSON.ARRLEN"), QStringLiteral("JSON.ARRPOP"), QStringLiteral("JSON.ARRINSERT"),
        QStringLiteral("JSON.ARRTRIM"), QStringLiteral("JSON.OBJKEYS"), QStringLiteral("JSON.OBJLEN"),
        // TairBloom
        QStringLiteral("BF.RESERVE"), QStringLiteral("BF.ADD"), QStringLiteral("BF.MADD"),
        QStringLiteral("BF.EXISTS"), QStringLiteral("BF.MEXISTS"), QStringLiteral("BF.INSERT"),
        QStringLiteral("BF.DEBUG"),
        // TairGIS
        QStringLiteral("GIS.ADD"), QStringLiteral("GIS.GET"), QStringLiteral("GIS.GETALL"),
        QStringLiteral("GIS.DEL"), QStringLiteral("GIS.SEARCH"), QStringLiteral("GIS.CONTAINS"),
        QStringLiteral("GIS.INTERSECTS"), QStringLiteral("GIS.WITHIN"),
        // TairRoaring
        QStringLiteral("TR.SETBIT"), QStringLiteral("TR.SETBITS"), QStringLiteral("TR.GETBIT"),
        QStringLiteral("TR.GETBITS"), QStringLiteral("TR.BITCOUNT"), QStringLiteral("TR.BITPOS"),
        QStringLiteral("TR.RANGE"), QStringLiteral("TR.MIN"), QStringLiteral("TR.MAX"),
        QStringLiteral("TR.STAT"), QStringLiteral("TR.CLEARBITS"), QStringLiteral("TR.FLIPRANGE"),
        // TairCpc
        QStringLiteral("CPC.UPDATE"), QStringLiteral("CPC.ESTIMATE"), QStringLiteral("CPC.ARRAY.UPDATE"),
        QStringLiteral("CPC.ARRAY.ESTIMATE"),
        // TairTS
        QStringLiteral("EXTS.S.CREATE"), QStringLiteral("EXTS.S.ADD"), QStringLiteral("EXTS.S.MADD"),
        QStringLiteral("EXTS.S.GET"), QStringLiteral("EXTS.S.MGET"), QStringLiteral("EXTS.S.RANGE"),
        QStringLiteral("EXTS.S.MRANGE"), QStringLiteral("EXTS.S.INFO"), QStringLiteral("EXTS.S.DEL"),
        QStringLiteral("EXTS.P.CREATE"), QStringLiteral("EXTS.P.ADD"), QStringLiteral("EXTS.P.RANGE"),
        // TairSearch
        QStringLiteral("TFT.CREATEINDEX"), QStringLiteral("TFT.UPDATEINDEX"), QStringLiteral("TFT.GETINDEX"),
        QStringLiteral("TFT.ADDDOC"), QStringLiteral("TFT.MGETDOC"), QStringLiteral("TFT.GETDOC"),
        QStringLiteral("TFT.DELDOC"), QStringLiteral("TFT.SEARCH"), QStringLiteral("TFT.ANALYZER"),
        // TairVector
        QStringLiteral("TVS.CREATEINDEX"), QStringLiteral("TVS.GETINDEX"), QStringLiteral("TVS.DELINDEX"),
        QStringLiteral("TVS.HSET"), QStringLiteral("TVS.HGETALL"), QStringLiteral("TVS.HMGET"),
        QStringLiteral("TVS.HDEL"), QStringLiteral("TVS.SCAN"), QStringLiteral("TVS.KNNSEARCH"),
        QStringLiteral("TVS.MKNNSEARCH"),
    };
}

bool isTairReadCommand(const QVector<QByteArray> &arguments) {
    if (arguments.isEmpty())
        return false;
    static const QSet<QByteArray> kReadVerbs{
        // TairString
        "EXGET",
        // TairHash
        "EXHGET", "EXHGETWITHVER", "EXHMGET", "EXHMGETWITHVER", "EXHGETALL", "EXHSCAN",
        "EXHLEN", "EXHEXISTS", "EXHSTRLEN", "EXHKEYS", "EXHVALS", "EXHVER", "EXHTTL", "EXHPTTL",
        // TairZset
        "EXZSCORE", "EXZRANGE", "EXZREVRANGE", "EXZRANGEBYSCORE", "EXZREVRANGEBYSCORE",
        "EXZRANGEBYLEX", "EXZREVRANGEBYLEX", "EXZCARD", "EXZRANK", "EXZREVRANK",
        "EXZCOUNT", "EXZLEXCOUNT",
        // TairDoc
        "JSON.GET", "JSON.TYPE", "JSON.MGET", "JSON.STRLEN", "JSON.ARRLEN", "JSON.OBJKEYS", "JSON.OBJLEN",
        // TairBloom
        "BF.EXISTS", "BF.MEXISTS", "BF.DEBUG",
        // TairGIS
        "GIS.GET", "GIS.GETALL", "GIS.SEARCH", "GIS.CONTAINS", "GIS.INTERSECTS", "GIS.WITHIN",
        // TairRoaring
        "TR.GETBIT", "TR.GETBITS", "TR.BITCOUNT", "TR.BITPOS", "TR.RANGE", "TR.MIN", "TR.MAX", "TR.STAT",
        // TairCpc
        "CPC.ESTIMATE", "CPC.ARRAY.ESTIMATE",
        // TairTS
        "EXTS.S.GET", "EXTS.S.MGET", "EXTS.S.RANGE", "EXTS.S.MRANGE", "EXTS.S.INFO", "EXTS.P.RANGE",
        // TairSearch
        "TFT.GETINDEX", "TFT.GETDOC", "TFT.MGETDOC", "TFT.SEARCH", "TFT.ANALYZER",
        // TairVector
        "TVS.GETINDEX", "TVS.HGETALL", "TVS.HMGET", "TVS.SCAN", "TVS.KNNSEARCH", "TVS.MKNNSEARCH",
    };
    const QByteArray verb = arguments.front().toUpper();
    if (kReadVerbs.contains(verb))
        return true;
    if (verb == "MODULE" && arguments.size() >= 2 && arguments.at(1).toUpper() == "LIST")
        return true;
    return false;
}

bool isTairKeyedCommand(const QByteArray &verb) {
    static const QSet<QByteArray> kKeyedPrefixes{
        "EXSET", "EXGET", "EXINCRBY", "EXCAS", "EXCAD", "EXAPPEND", "EXPREPEND", "EXGAE",
        "EXH", "EXZ", "JSON.", "BF.", "GIS.", "TR.", "CPC.", "EXTS.", "TFT.", "TVS.",
    };
    const QByteArray upper = verb.toUpper();
    if (upper == "JSON.MGET" || upper == "EXTS.S.MGET" || upper == "EXTS.S.MADD" ||
        upper == "EXTS.S.MRANGE" || upper == "TVS.MKNNSEARCH") {
        return false;
    }
    for (const QByteArray &prefix : kKeyedPrefixes) {
        if (upper.startsWith(prefix))
            return true;
    }
    return false;
}

QStringList parseTairLoadedModules(const QStringList &moduleNames) {
    QStringList detected;
    for (int i = 0; i < int(moduleNames.size()); ++i) {
        const QString name = moduleNames.at(i).trimmed();
        const QString lower = name.toLower();
        if (lower.contains(QLatin1String("tair")) ||
            lower.contains(QLatin1String("exstr")) ||
            lower.contains(QLatin1String("exhash")) ||
            lower.contains(QLatin1String("exzset")) ||
            lower.contains(QLatin1String("bloom")) ||
            lower.contains(QLatin1String("roaring")) ||
            lower.contains(QLatin1String("json"))) {
            if (!detected.contains(name))
                detected.append(name);
        }
    }
    return detected;
}

bool looksLikeTairOrProxyInfo(const QByteArray &infoServerReply) {
    const QByteArray lower = infoServerReply.toLower();
    return lower.contains("tair_version:") ||
           lower.contains("tair_mode:") ||
           lower.contains("proxy_version:") ||
           lower.contains("aliyun") ||
           lower.contains("tair");
}

bool shouldFallbackSingleArgAuth(const QByteArray &authError, DatabaseKind kind) {
    const QByteArray lower = authError.toLower();
    return kind == DatabaseKind::AliyunTair ||
           lower.contains("wrong number of arguments") ||
           lower.contains("syntax error") ||
           lower.contains("invalid password");
}

bool isClusterSlotsUnsupportedOnProxy(const QByteArray &errorReply) {
    const QByteArray lower = errorReply.toLower();
    return lower.contains("unknown command") ||
           lower.contains("not allowed") ||
           lower.contains("disabled") ||
           lower.contains("not support") ||
           lower.contains("permission") ||
           lower.contains("noauth");
}

} // namespace quesail
