// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/schema_payload_codec.hpp"

#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/mq_payload_codec.hpp"

#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QMutexLocker>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

#ifdef QUESAIL_SCHEMA_ZLIB
#include <zlib.h>
#endif

namespace quesail {
namespace {

constexpr int kMaxDecodeNodes = 16384;
constexpr int kMaxSchemaTextBytes = 2 * 1024 * 1024;
constexpr int kMaxOcfDecompressedBytes = 4 * 1024 * 1024;
constexpr int kMaxOcfRecords = 4096;
constexpr double kMaxSafeJsonInt = 9007199254740991.0;

inline bool fail(QString &err, const QString &msg) {
    err = msg;
    return false;
}

bool readVarint(const unsigned char *buf, int len, int &pos, quint64 &out) {
    quint64 result = 0;
    for (int i = 0, shift = 0; i < 10; ++i, shift += 7) {
        if (pos >= len) return false;
        const unsigned char b = buf[pos++];
        if (i == 9 && b > 1U) return false;
        result |= static_cast<quint64>(b & 0x7FU) << shift;
        if ((b & 0x80U) == 0U) { out = result; return true; }
    }
    return false;
}

bool readLe32(const unsigned char *buf, int len, int &pos, quint32 &out) {
    if (pos < 0 || pos > len - 4) return false;
    out = quint32(buf[pos]) | (quint32(buf[pos + 1]) << 8) |
          (quint32(buf[pos + 2]) << 16) | (quint32(buf[pos + 3]) << 24);
    pos += 4;
    return true;
}

bool readLe64(const unsigned char *buf, int len, int &pos, quint64 &out) {
    quint32 lo = 0, hi = 0;
    if (!readLe32(buf, len, pos, lo) || !readLe32(buf, len, pos, hi)) return false;
    out = quint64(lo) | (quint64(hi) << 32);
    return true;
}

bool readBeUint(const unsigned char *buf, int len, int &pos, int width, quint64 &out) {
    if (pos < 0 || width <= 0 || width > 8 || pos > len - width) return false;
    quint64 v = 0;
    for (int i = 0; i < width; ++i) v = (v << 8) | quint64(buf[pos + i]);
    pos += width;
    out = v;
    return true;
}

inline qint32 zigzag32(quint32 n) { return static_cast<qint32>((n >> 1) ^ (0U - (n & 1U))); }
inline qint64 zigzag64(quint64 n) { return static_cast<qint64>((n >> 1) ^ (0ULL - (n & 1ULL))); }

double bitsToFloat(quint32 bits) { float f = 0.0f; std::memcpy(&f, &bits, sizeof(float)); return double(f); }
double bitsToDouble(quint64 bits) { double d = 0.0; std::memcpy(&d, &bits, sizeof(double)); return d; }

double halfToDouble(quint16 h) {
    const int sign = (h >> 15) & 1, exp = (h >> 10) & 0x1F, mant = h & 0x3FF;
    double v = (exp == 0) ? std::ldexp(double(mant), -24)
             : (exp == 31) ? (mant == 0 ? std::numeric_limits<double>::infinity() : std::numeric_limits<double>::quiet_NaN())
                           : std::ldexp(double(mant + 1024), exp - 25);
    return sign ? -v : v;
}

QJsonValue jsonDouble(double d) {
    if (std::isnan(d)) return QJsonValue(QStringLiteral("NaN"));
    if (std::isinf(d)) return QJsonValue(d > 0 ? QStringLiteral("Infinity") : QStringLiteral("-Infinity"));
    return QJsonValue(d);
}
QJsonValue jsonS64(qint64 v) { return (double(v) >= -kMaxSafeJsonInt && double(v) <= kMaxSafeJsonInt) ? QJsonValue(double(v)) : QJsonValue(QString::number(v)); }
QJsonValue jsonU64(quint64 v) { return (double(v) <= kMaxSafeJsonInt) ? QJsonValue(double(v)) : QJsonValue(QString::number(v)); }

QString jsonKey(const QJsonValue &v) {
    if (v.isString()) return v.toString();
    if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (v.isNull() || v.isUndefined()) return QStringLiteral("null");
    if (v.isDouble()) {
        const double d = v.toDouble();
        return (std::trunc(d) == d && d >= -kMaxSafeJsonInt && d <= kMaxSafeJsonInt)
                   ? QString::number(static_cast<qint64>(d)) : QString::number(d, 'g', 15);
    }
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

QString toPrettyJson(const QJsonValue &v, int maxBytes, bool *truncated = nullptr) {
    if (truncated) *truncated = false;
    QByteArray utf8;
    if (v.isObject()) utf8 = QJsonDocument(v.toObject()).toJson(QJsonDocument::Indented);
    else if (v.isArray()) utf8 = QJsonDocument(v.toArray()).toJson(QJsonDocument::Indented);
    else {
        QJsonArray w; w.append(v);
        const QByteArray c = QJsonDocument(w).toJson(QJsonDocument::Compact);
        utf8 = (c.size() >= 2 && c.front() == '[' && c.back() == ']') ? c.mid(1, int(c.size()) - 2) : c;
    }
    if (utf8.endsWith('\n')) utf8.chop(1);
    const int limit = std::max(64, maxBytes);
    if (int(utf8.size()) > limit) {
        if (truncated) *truncated = true;
        int cut = limit;
        while (cut > 0 && (static_cast<unsigned char>(utf8.at(cut)) & 0xC0U) == 0x80U) --cut;
        return QString::fromUtf8(utf8.left(cut));
    }
    return QString::fromUtf8(utf8);
}

bool isStrictUtf8(const QByteArray &bytes) {
    const auto *b = reinterpret_cast<const unsigned char *>(bytes.constData());
    const int len = int(bytes.size());
    for (int i = 0; i < len;) {
        const unsigned char b0 = b[i];
        quint32 cp = 0; int seq = 0;
        if (b0 < 0x80U) { cp = b0; seq = 1; }
        else if ((b0 & 0xE0U) == 0xC0U && b0 >= 0xC2U) { cp = b0 & 0x1FU; seq = 2; }
        else if ((b0 & 0xF0U) == 0xE0U) { cp = b0 & 0x0FU; seq = 3; }
        else if ((b0 & 0xF8U) == 0xF0U && b0 <= 0xF4U) { cp = b0 & 0x07U; seq = 4; }
        else return false;
        if (i + seq > len) return false;
        for (int j = 1; j < seq; ++j) {
            if ((b[i + j] & 0xC0U) != 0x80U) return false;
            cp = (cp << 6) | (b[i + j] & 0x3FU);
        }
        if ((seq == 3 && cp < 0x800U) || (seq == 4 && (cp < 0x10000U || cp > 0x10FFFFU)) ||
            (cp >= 0xD800U && cp <= 0xDFFFU) || (cp < 0x20U && cp != '\t' && cp != '\n' && cp != '\r'))
            return false;
        i += seq;
    }
    return true;
}

bool parseJsonContainer(const QByteArray &bytes, QJsonValue &out) {
    const QByteArray t = bytes.trimmed();
    if (t.isEmpty() || (t.front() != '{' && t.front() != '[')) return false;
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(t, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) return false;
    out = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
    return true;
}

// ---------------------------------------------------------------------------
// Lightweight .proto (proto2 / proto3) parser & wire decoder
// ---------------------------------------------------------------------------

struct ProtoField { int number = 0; QString name, typeName, mapKeyType, mapValueType; bool repeated = false, isMap = false; };
struct ProtoEnum { QString fullName; QHash<qint64, QString> valueNames; };
struct ProtoMessage { QString fullName; QHash<int, ProtoField> fieldsByNumber; };
struct ProtoSchema { QString packageName, rootMessage; QHash<QString, ProtoMessage> messages; QHash<QString, ProtoEnum> enums; };

QString joinQualified(const QString &scope, const QString &name) {
    if (name.startsWith(QLatin1Char('.'))) return name.mid(1);
    return scope.isEmpty() ? name : (scope + QLatin1Char('.') + name);
}

QStringList tokenizeProto(const QString &src) {
    static const QString kPunct = QStringLiteral("{};=<>,[]()");
    static const QString kStop = QStringLiteral("{};=<>,[]()\"'/");
    QStringList tokens;
    const int n = int(src.size());
    for (int i = 0; i < n;) {
        const QChar ch = src.at(i);
        if (ch.isSpace()) { ++i; continue; }
        if (ch == QLatin1Char('/') && i + 1 < n && src.at(i + 1) == QLatin1Char('/')) {
            i += 2; while (i < n && src.at(i) != QLatin1Char('\n')) ++i; continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && src.at(i + 1) == QLatin1Char('*')) {
            i += 2; while (i + 1 < n && !(src.at(i) == QLatin1Char('*') && src.at(i + 1) == QLatin1Char('/'))) ++i;
            i += 2; continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            const QChar q = ch; QString lit; lit.append(ch); ++i;
            while (i < n) {
                const QChar c = src.at(i++); lit.append(c);
                if (c == QLatin1Char('\\') && i < n) lit.append(src.at(i++));
                else if (c == q) break;
            }
            tokens.append(lit); continue;
        }
        if (kPunct.contains(ch)) { tokens.append(QString(ch)); ++i; continue; }
        const int start = i;
        while (i < n && !src.at(i).isSpace() && !kStop.contains(src.at(i))) ++i;
        tokens.append(i > start ? src.mid(start, i - start) : QString());
        if (i == start) ++i;
    }
    return tokens;
}

void skipProtoStmt(const QStringList &tok, int &pos) {
    int depth = 0;
    while (pos < int(tok.size())) {
        const QString &t = tok.at(pos++);
        if (t == QLatin1String("{")) ++depth;
        else if (t == QLatin1String("}")) { if (depth == 0 || --depth == 0) return; }
        else if (t == QLatin1String(";") && depth == 0) return;
    }
}

bool parseProtoEnum(const QStringList &tok, int &pos, const QString &scope, ProtoSchema &schema, QString &err) {
    if (pos >= int(tok.size())) return fail(err, quesail::trText(QStringLiteral("Proto enum 缺少名称")));
    const QString name = tok.at(pos++);
    if (pos >= int(tok.size()) || tok.at(pos) != QLatin1String("{"))
        return fail(err, quesail::trText(QStringLiteral("Proto enum '%1' 缺少 '{'")).arg(name));
    ++pos;
    ProtoEnum en; en.fullName = joinQualified(scope, name);
    while (pos < int(tok.size()) && tok.at(pos) != QLatin1String("}")) {
        const QString &t = tok.at(pos);
        if (t == QLatin1String("option") || t == QLatin1String("reserved")) { ++pos; skipProtoStmt(tok, pos); continue; }
        if (t == QLatin1String(";")) { ++pos; continue; }
        const QString valName = tok.at(pos++);
        if (pos < int(tok.size()) && tok.at(pos) == QLatin1String("=")) {
            ++pos;
            if (pos < int(tok.size())) {
                bool ok = false;
                const qint64 num = tok.at(pos++).toLongLong(&ok, 0);
                if (ok && !en.valueNames.contains(num)) en.valueNames.insert(num, valName);
            }
        }
        skipProtoStmt(tok, pos);
    }
    if (pos < int(tok.size())) ++pos;
    schema.enums.insert(en.fullName, en);
    return true;
}

bool parseProtoMsgBody(const QStringList &tok, int &pos, ProtoMessage &msg, ProtoSchema &schema, int depth, QString &err);

bool parseProtoMsg(const QStringList &tok, int &pos, const QString &scope, ProtoSchema &schema, int depth, QString &err) {
    if (depth > 32) return fail(err, quesail::trText(QStringLiteral("Proto message 嵌套层级过深")));
    if (pos >= int(tok.size())) return fail(err, quesail::trText(QStringLiteral("Proto message 缺少名称")));
    const QString name = tok.at(pos++);
    if (pos >= int(tok.size()) || tok.at(pos) != QLatin1String("{"))
        return fail(err, quesail::trText(QStringLiteral("Proto message '%1' 缺少 '{'")).arg(name));
    ++pos;
    ProtoMessage msg; msg.fullName = joinQualified(scope, name);
    if (scope == schema.packageName && schema.rootMessage.isEmpty()) schema.rootMessage = msg.fullName;
    if (!parseProtoMsgBody(tok, pos, msg, schema, depth + 1, err)) return false;
    schema.messages.insert(msg.fullName, msg);
    return true;
}

bool parseProtoMsgBody(const QStringList &tok, int &pos, ProtoMessage &msg, ProtoSchema &schema, int depth, QString &err) {
    while (pos < int(tok.size()) && tok.at(pos) != QLatin1String("}")) {
        const QString &t = tok.at(pos);
        if (t == QLatin1String(";")) { ++pos; continue; }
        if (t == QLatin1String("option") || t == QLatin1String("reserved") || t == QLatin1String("extensions")) {
            ++pos; skipProtoStmt(tok, pos); continue;
        }
        if (t == QLatin1String("message")) { ++pos; if (!parseProtoMsg(tok, pos, msg.fullName, schema, depth, err)) return false; continue; }
        if (t == QLatin1String("enum")) { ++pos; if (!parseProtoEnum(tok, pos, msg.fullName, schema, err)) return false; continue; }
        if (t == QLatin1String("oneof")) {
            pos += 2;
            if (pos < int(tok.size()) && tok.at(pos) == QLatin1String("{")) {
                ++pos; if (!parseProtoMsgBody(tok, pos, msg, schema, depth + 1, err)) return false;
            }
            continue;
        }
        ProtoField f;
        if (t == QLatin1String("map") && pos + 1 < int(tok.size()) && tok.at(pos + 1) == QLatin1String("<")) {
            pos += 2;
            if (pos + 4 >= int(tok.size())) return fail(err, quesail::trText(QStringLiteral("Proto map 定义不完整")));
            f.isMap = true; f.mapKeyType = tok.at(pos++);
            if (tok.at(pos) == QLatin1String(",")) ++pos;
            f.mapValueType = tok.at(pos++);
            if (pos < int(tok.size()) && tok.at(pos) == QLatin1String(">")) ++pos;
            if (pos < int(tok.size())) f.name = tok.at(pos++);
        } else {
            if (t == QLatin1String("repeated")) { f.repeated = true; ++pos; }
            else if (t == QLatin1String("optional") || t == QLatin1String("required")) { ++pos; }
            if (pos + 1 >= int(tok.size())) { skipProtoStmt(tok, pos); continue; }
            f.typeName = tok.at(pos++); f.name = tok.at(pos++);
        }
        if (pos < int(tok.size()) && tok.at(pos) == QLatin1String("=")) {
            ++pos;
            if (pos < int(tok.size())) {
                bool ok = false; f.number = tok.at(pos++).toInt(&ok);
                if (ok && f.number > 0) msg.fieldsByNumber.insert(f.number, f);
            }
        }
        skipProtoStmt(tok, pos);
    }
    if (pos < int(tok.size()) && tok.at(pos) == QLatin1String("}")) ++pos;
    return true;
}

bool parseProtoSchema(const QString &src, ProtoSchema &schema, QString &err) {
    if (src.size() > kMaxSchemaTextBytes) return fail(err, quesail::trText(QStringLiteral("Schema 文本超过 2 MiB 上限")));
    const QStringList tok = tokenizeProto(src);
    for (int pos = 0; pos < int(tok.size());) {
        const QString &t = tok.at(pos);
        if (t == QLatin1String("package")) {
            ++pos; if (pos < int(tok.size())) schema.packageName = tok.at(pos++); skipProtoStmt(tok, pos);
        } else if (t == QLatin1String("message")) {
            ++pos; if (!parseProtoMsg(tok, pos, schema.packageName, schema, 0, err)) return false;
        } else if (t == QLatin1String("enum")) {
            ++pos; if (!parseProtoEnum(tok, pos, schema.packageName, schema, err)) return false;
        } else if (t == QLatin1String("syntax") || t == QLatin1String("edition") || t == QLatin1String("import") ||
                   t == QLatin1String("option") || t == QLatin1String("service") || t == QLatin1String("extend")) {
            ++pos; skipProtoStmt(tok, pos);
        } else { ++pos; }
    }
    return schema.messages.isEmpty() ? fail(err, quesail::trText(QStringLiteral("未在 .proto 中找到 message 定义"))) : true;
}

template <typename Map>
QString resolveProtoType(const Map &table, const QString &curMsg, const QString &pkg, const QString &raw) {
    if (raw.isEmpty()) return {};
    if (raw.startsWith(QLatin1Char('.'))) { const QString c = raw.mid(1); return table.contains(c) ? c : QString(); }
    for (QString scope = curMsg; !scope.isEmpty();) {
        const QString cand = scope + QLatin1Char('.') + raw;
        if (table.contains(cand)) return cand;
        const int dot = scope.lastIndexOf(QLatin1Char('.'));
        scope = (dot >= 0) ? scope.left(dot) : QString();
    }
    if (!pkg.isEmpty() && table.contains(pkg + QLatin1Char('.') + raw)) return pkg + QLatin1Char('.') + raw;
    if (table.contains(raw)) return raw;
    const QString suffix = QLatin1Char('.') + raw;
    for (auto it = table.constBegin(); it != table.constEnd(); ++it)
        if (it.key().endsWith(suffix)) return it.key();
    return {};
}

bool isPackableScalar(const QString &t) {
    static const QStringList kTypes = QStringList{
        QStringLiteral("int32"), QStringLiteral("int64"), QStringLiteral("uint32"), QStringLiteral("uint64"),
        QStringLiteral("sint32"), QStringLiteral("sint64"), QStringLiteral("bool"), QStringLiteral("fixed32"),
        QStringLiteral("sfixed32"), QStringLiteral("fixed64"), QStringLiteral("sfixed64"),
        QStringLiteral("float"), QStringLiteral("double")};
    return kTypes.contains(t);
}

QJsonObject decodeProtoMsgBytes(const ProtoSchema &schema, const ProtoMessage &msg, const unsigned char *buf,
                                int len, int depth, int maxDepth, int &nodes, bool &ok, QString &err);

bool decodeProtoScalar(const ProtoSchema &schema, const QString &curMsg, const QString &typeName, int wireType,
                       const unsigned char *buf, int len, int &pos, int depth, int maxDepth, int &nodes,
                       QJsonValue &out, QString &err) {
    if (wireType == 0) {
        quint64 v = 0;
        if (!readVarint(buf, len, pos, v)) return fail(err, quesail::trText(QStringLiteral("Protobuf varint 数据被截断")));
        if (typeName == QLatin1String("int32")) out = QJsonValue(static_cast<qint32>(v));
        else if (typeName == QLatin1String("int64")) out = jsonS64(static_cast<qint64>(v));
        else if (typeName == QLatin1String("uint32")) out = QJsonValue(double(static_cast<quint32>(v)));
        else if (typeName == QLatin1String("uint64")) out = jsonU64(v);
        else if (typeName == QLatin1String("sint32")) out = QJsonValue(zigzag32(static_cast<quint32>(v)));
        else if (typeName == QLatin1String("sint64")) out = jsonS64(zigzag64(v));
        else if (typeName == QLatin1String("bool")) out = QJsonValue(v != 0);
        else {
            const QString ek = resolveProtoType(schema.enums, curMsg, schema.packageName, typeName);
            const qint64 sv = static_cast<qint64>(v);
            out = (!ek.isEmpty() && schema.enums[ek].valueNames.contains(sv))
                      ? QJsonValue(schema.enums[ek].valueNames.value(sv)) : jsonS64(sv);
        }
        return true;
    }
    if (wireType == 1) {
        quint64 v = 0;
        if (!readLe64(buf, len, pos, v)) return fail(err, quesail::trText(QStringLiteral("Protobuf 64 位字段被截断")));
        out = (typeName == QLatin1String("double")) ? jsonDouble(bitsToDouble(v))
            : (typeName == QLatin1String("sfixed64")) ? jsonS64(static_cast<qint64>(v)) : jsonU64(v);
        return true;
    }
    if (wireType == 5) {
        quint32 v = 0;
        if (!readLe32(buf, len, pos, v)) return fail(err, quesail::trText(QStringLiteral("Protobuf 32 位字段被截断")));
        out = (typeName == QLatin1String("float")) ? jsonDouble(bitsToFloat(v))
            : (typeName == QLatin1String("sfixed32")) ? QJsonValue(static_cast<qint32>(v)) : QJsonValue(double(v));
        return true;
    }
    if (wireType == 2) {
        quint64 size = 0;
        if (!readVarint(buf, len, pos, size) || size > static_cast<quint64>(len - pos))
            return fail(err, quesail::trText(QStringLiteral("Protobuf length-delimited 字段越界")));
        const int sliceLen = static_cast<int>(size);
        const unsigned char *ptr = buf + pos; pos += sliceLen;
        if (typeName == QLatin1String("string")) { out = QJsonValue(QString::fromUtf8(reinterpret_cast<const char *>(ptr), sliceLen)); return true; }
        const QByteArray raw(reinterpret_cast<const char *>(ptr), sliceLen);
        if (typeName == QLatin1String("bytes")) { out = QJsonValue(QString::fromLatin1(raw.toBase64())); return true; }
        const QString mk = resolveProtoType(schema.messages, curMsg, schema.packageName, typeName);
        if (!mk.isEmpty()) {
            bool subOk = false;
            const QJsonObject sub = decodeProtoMsgBytes(schema, schema.messages[mk], ptr, sliceLen, depth + 1, maxDepth, nodes, subOk, err);
            if (!subOk) return false;
            out = QJsonValue(sub); return true;
        }
        out = isStrictUtf8(raw) ? QJsonValue(QString::fromUtf8(raw)) : QJsonValue(QString::fromLatin1(raw.toBase64()));
        return true;
    }
    return fail(err, quesail::trText(QStringLiteral("不支持的 Protobuf wire type: %1")).arg(wireType));
}

QJsonObject decodeProtoMsgBytes(const ProtoSchema &schema, const ProtoMessage &msg, const unsigned char *buf,
                                int len, int depth, int maxDepth, int &nodes, bool &ok, QString &err) {
    QJsonObject obj;
    if (depth > maxDepth) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf 嵌套深度超过上限 %1")).arg(maxDepth)); return obj; }
    for (int pos = 0; pos < len;) {
        if (++nodes > kMaxDecodeNodes) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf 节点数量超过安全上限"))); return obj; }
        quint64 tag = 0;
        if (!readVarint(buf, len, pos, tag)) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf tag 被截断"))); return obj; }
        const int fieldNo = static_cast<int>(tag >> 3), wireType = static_cast<int>(tag & 7U);
        if (fieldNo <= 0) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf 字段编号无效: %1")).arg(fieldNo)); return obj; }
        const auto it = msg.fieldsByNumber.constFind(fieldNo);
        if (it == msg.fieldsByNumber.constEnd()) {
            QJsonValue fb;
            if (!decodeProtoScalar(schema, msg.fullName, QString(), wireType, buf, len, pos, depth, maxDepth, nodes, fb, err)) { ok = false; return obj; }
            obj.insert(QStringLiteral("_field_%1").arg(fieldNo), fb); continue;
        }
        const ProtoField &f = it.value();
        if (f.isMap && wireType == 2) {
            quint64 sz = 0;
            if (!readVarint(buf, len, pos, sz) || sz > static_cast<quint64>(len - pos)) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf map 条目越界"))); return obj; }
            const unsigned char *ep = buf + pos; const int elen = static_cast<int>(sz); pos += elen;
            QJsonValue k, v(QJsonValue::Null);
            for (int epos = 0; epos < elen;) {
                quint64 etag = 0;
                if (!readVarint(ep, elen, epos, etag)) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf map tag 被截断"))); return obj; }
                const int efno = int(etag >> 3), ewire = int(etag & 7U);
                QJsonValue dummy;
                QJsonValue &target = (efno == 1) ? k : (efno == 2 ? v : dummy);
                const QString &ft = (efno == 1) ? f.mapKeyType : (efno == 2 ? f.mapValueType : QString());
                if (!decodeProtoScalar(schema, msg.fullName, ft, ewire, ep, elen, epos, depth + 1, maxDepth, nodes, target, err)) { ok = false; return obj; }
            }
            QJsonObject m = obj.value(f.name).toObject(); m.insert(jsonKey(k), v); obj.insert(f.name, m); continue;
        }
        const bool isEnum = !resolveProtoType(schema.enums, msg.fullName, schema.packageName, f.typeName).isEmpty();
        if (f.repeated && wireType == 2 && (isPackableScalar(f.typeName) || isEnum)) {
            quint64 sz = 0;
            if (!readVarint(buf, len, pos, sz) || sz > static_cast<quint64>(len - pos)) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf packed repeated 字段越界"))); return obj; }
            const unsigned char *pb = buf + pos; const int plen = static_cast<int>(sz); pos += plen;
            const int ew = (f.typeName == QLatin1String("fixed32") || f.typeName == QLatin1String("sfixed32") || f.typeName == QLatin1String("float")) ? 5
                         : (f.typeName == QLatin1String("fixed64") || f.typeName == QLatin1String("sfixed64") || f.typeName == QLatin1String("double")) ? 1 : 0;
            QJsonArray arr = obj.value(f.name).toArray();
            for (int pp = 0; pp < plen;) {
                if (++nodes > kMaxDecodeNodes) { ok = fail(err, quesail::trText(QStringLiteral("Protobuf 节点数量超过安全上限"))); return obj; }
                QJsonValue item;
                if (!decodeProtoScalar(schema, msg.fullName, f.typeName, ew, pb, plen, pp, depth + 1, maxDepth, nodes, item, err)) { ok = false; return obj; }
                arr.append(item);
            }
            obj.insert(f.name, arr); continue;
        }
        QJsonValue val;
        if (!decodeProtoScalar(schema, msg.fullName, f.typeName, wireType, buf, len, pos, depth, maxDepth, nodes, val, err)) { ok = false; return obj; }
        if (f.repeated) { QJsonArray a = obj.value(f.name).toArray(); a.append(val); obj.insert(f.name, a); }
        else obj.insert(f.name, val);
    }
    ok = true;
    return obj;
}

// ---------------------------------------------------------------------------
// Lightweight Avro .avsc parser & binary decoder + OCF reader
// ---------------------------------------------------------------------------

QString qualifyAvro(const QString &name, const QString &ns) {
    return (name.contains(QLatin1Char('.')) || ns.isEmpty()) ? name : (ns + QLatin1Char('.') + name);
}

void indexAvroTypes(const QJsonValue &val, const QString &curNs, QHash<QString, QJsonObject> &types, int depth) {
    if (depth > 32) return;
    if (val.isArray()) {
        const QJsonArray a = val.toArray();
        for (int i = 0; i < int(a.size()); ++i) indexAvroTypes(a.at(i), curNs, types, depth + 1);
        return;
    }
    if (!val.isObject()) return;
    const QJsonObject obj = val.toObject();
    const QString t = obj.value(QStringLiteral("type")).toString();
    const QString ns = obj.contains(QStringLiteral("namespace")) ? obj.value(QStringLiteral("namespace")).toString() : curNs;
    if (t == QLatin1String("record") || t == QLatin1String("error") || t == QLatin1String("enum") || t == QLatin1String("fixed")) {
        const QString name = obj.value(QStringLiteral("name")).toString();
        if (!name.isEmpty()) types.insert(qualifyAvro(name, ns), obj);
        if (t == QLatin1String("record") || t == QLatin1String("error")) {
            const QJsonArray fs = obj.value(QStringLiteral("fields")).toArray();
            for (int i = 0; i < int(fs.size()); ++i) indexAvroTypes(fs.at(i).toObject().value(QStringLiteral("type")), ns, types, depth + 1);
        }
    } else if (t == QLatin1String("array")) indexAvroTypes(obj.value(QStringLiteral("items")), curNs, types, depth + 1);
    else if (t == QLatin1String("map")) indexAvroTypes(obj.value(QStringLiteral("values")), curNs, types, depth + 1);
}

bool readAvroLong(const unsigned char *buf, int len, int &pos, qint64 &out) {
    quint64 raw = 0;
    if (!readVarint(buf, len, pos, raw)) return false;
    out = zigzag64(raw);
    return true;
}

bool readAvroBytes(const unsigned char *buf, int len, int &pos, QByteArray &out) {
    qint64 count = 0;
    if (!readAvroLong(buf, len, pos, count) || count < 0 || count > qint64(len - pos)) return false;
    out = QByteArray(reinterpret_cast<const char *>(buf + pos), int(count));
    pos += int(count);
    return true;
}

bool readAvroBlockCount(const unsigned char *buf, int len, int &pos, qint64 &countOut, QString &err) {
    qint64 count = 0;
    if (!readAvroLong(buf, len, pos, count)) return fail(err, quesail::trText(QStringLiteral("Avro 块计数被截断")));
    if (count < 0) {
        if (count == std::numeric_limits<qint64>::min()) return fail(err, quesail::trText(QStringLiteral("Avro 块计数溢出")));
        count = -count;
        qint64 blockBytes = 0;
        if (!readAvroLong(buf, len, pos, blockBytes) || blockBytes < 0)
            return fail(err, quesail::trText(QStringLiteral("Avro 块字节长度无效")));
    }
    countOut = count;
    return true;
}

bool decodeAvroValue(const QJsonValue &sv, const QString &curNs, const QHash<QString, QJsonObject> &types,
                     const unsigned char *buf, int len, int &pos, int depth, int maxDepth, int &nodes,
                     QJsonValue &out, QString &err) {
    if (depth > maxDepth) return fail(err, quesail::trText(QStringLiteral("Avro 嵌套深度超过上限 %1")).arg(maxDepth));
    if (++nodes > kMaxDecodeNodes) return fail(err, quesail::trText(QStringLiteral("Avro 节点数量超过安全上限")));
    if (sv.isArray()) {
        const QJsonArray br = sv.toArray();
        qint64 idx = -1;
        if (!readAvroLong(buf, len, pos, idx) || idx < 0 || idx >= int(br.size()))
            return fail(err, quesail::trText(QStringLiteral("Avro union 分支索引越界: %1")).arg(idx));
        return decodeAvroValue(br.at(int(idx)), curNs, types, buf, len, pos, depth + 1, maxDepth, nodes, out, err);
    }
    if (sv.isString()) {
        const QString t = sv.toString();
        if (t == QLatin1String("null")) { out = QJsonValue(QJsonValue::Null); return true; }
        if (t == QLatin1String("boolean")) {
            if (pos >= len) return fail(err, quesail::trText(QStringLiteral("Avro boolean 被截断")));
            out = QJsonValue(buf[pos++] != 0); return true;
        }
        if (t == QLatin1String("int") || t == QLatin1String("long")) {
            qint64 v = 0; if (!readAvroLong(buf, len, pos, v)) return fail(err, quesail::trText(QStringLiteral("Avro 整数被截断")));
            out = jsonS64(v); return true;
        }
        if (t == QLatin1String("float")) {
            quint32 bits = 0; if (!readLe32(buf, len, pos, bits)) return fail(err, quesail::trText(QStringLiteral("Avro float 被截断")));
            out = jsonDouble(bitsToFloat(bits)); return true;
        }
        if (t == QLatin1String("double")) {
            quint64 bits = 0; if (!readLe64(buf, len, pos, bits)) return fail(err, quesail::trText(QStringLiteral("Avro double 被截断")));
            out = jsonDouble(bitsToDouble(bits)); return true;
        }
        if (t == QLatin1String("string") || t == QLatin1String("bytes")) {
            QByteArray raw; if (!readAvroBytes(buf, len, pos, raw)) return fail(err, quesail::trText(QStringLiteral("Avro 字符串/字节数组越界")));
            out = (t == QLatin1String("string")) ? QJsonValue(QString::fromUtf8(raw)) : QJsonValue(QString::fromLatin1(raw.toBase64()));
            return true;
        }
        const QString full = qualifyAvro(t, curNs);
        if (types.contains(full)) return decodeAvroValue(types.value(full), curNs, types, buf, len, pos, depth + 1, maxDepth, nodes, out, err);
        if (types.contains(t)) return decodeAvroValue(types.value(t), curNs, types, buf, len, pos, depth + 1, maxDepth, nodes, out, err);
        return fail(err, quesail::trText(QStringLiteral("未知的 Avro 类型引用: %1")).arg(t));
    }
    if (!sv.isObject()) return fail(err, quesail::trText(QStringLiteral("Avro Schema 节点格式无效")));
    const QJsonObject obj = sv.toObject();
    const QJsonValue tv = obj.value(QStringLiteral("type"));
    const QString ns = obj.contains(QStringLiteral("namespace")) ? obj.value(QStringLiteral("namespace")).toString() : curNs;
    if (!tv.isString()) return decodeAvroValue(tv, ns, types, buf, len, pos, depth + 1, maxDepth, nodes, out, err);
    const QString t = tv.toString();
    if (t == QLatin1String("record") || t == QLatin1String("error")) {
        const QJsonArray fs = obj.value(QStringLiteral("fields")).toArray();
        QJsonObject rec;
        for (int i = 0; i < int(fs.size()); ++i) {
            const QJsonObject f = fs.at(i).toObject();
            QJsonValue fv;
            if (!decodeAvroValue(f.value(QStringLiteral("type")), ns, types, buf, len, pos, depth + 1, maxDepth, nodes, fv, err)) return false;
            rec.insert(f.value(QStringLiteral("name")).toString(), fv);
        }
        out = QJsonValue(rec); return true;
    }
    if (t == QLatin1String("enum")) {
        const QJsonArray syms = obj.value(QStringLiteral("symbols")).toArray();
        qint64 idx = -1;
        if (!readAvroLong(buf, len, pos, idx) || idx < 0 || idx >= int(syms.size()))
            return fail(err, quesail::trText(QStringLiteral("Avro enum 索引越界: %1")).arg(idx));
        out = syms.at(int(idx)); return true;
    }
    if (t == QLatin1String("fixed")) {
        const int sz = int(jsonInteger(obj.value(QStringLiteral("size")), -1));
        if (sz < 0 || sz > len - pos) return fail(err, quesail::trText(QStringLiteral("Avro fixed 字段越界")));
        out = QJsonValue(QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(buf + pos), sz).toBase64()));
        pos += sz; return true;
    }
    if (t == QLatin1String("array") || t == QLatin1String("map")) {
        const bool isMap = (t == QLatin1String("map"));
        const QJsonValue subSchema = obj.value(isMap ? QStringLiteral("values") : QStringLiteral("items"));
        QJsonArray arr; QJsonObject mapObj;
        for (;;) {
            qint64 count = 0;
            if (!readAvroBlockCount(buf, len, pos, count, err)) return false;
            if (count == 0) break;
            for (qint64 i = 0; i < count; ++i) {
                QByteArray key;
                if (isMap && !readAvroBytes(buf, len, pos, key)) return fail(err, quesail::trText(QStringLiteral("Avro map key 越界")));
                QJsonValue val;
                if (!decodeAvroValue(subSchema, curNs, types, buf, len, pos, depth + 1, maxDepth, nodes, val, err)) return false;
                if (isMap) mapObj.insert(QString::fromUtf8(key), val); else arr.append(val);
            }
        }
        out = isMap ? QJsonValue(mapObj) : QJsonValue(arr);
        return true;
    }
    return decodeAvroValue(QJsonValue(t), ns, types, buf, len, pos, depth + 1, maxDepth, nodes, out, err);
}

bool parseAvroSchemaRoot(const QString &text, QJsonValue &rootOut, QHash<QString, QJsonObject> &types, QString &err) {
    if (text.size() > kMaxSchemaTextBytes) return fail(err, quesail::trText(QStringLiteral("Avro Schema 文本超过 2 MiB 上限")));
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &perr);
    if (perr.error != QJsonParseError::NoError || doc.isNull())
        return fail(err, quesail::trText(QStringLiteral("Avro Schema JSON 解析失败: %1")).arg(perr.errorString()));
    if (!doc.isObject() && !doc.isArray()) return fail(err, quesail::trText(QStringLiteral("Avro Schema 必须为 JSON 对象或数组")));
    rootOut = doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(doc.array());
    indexAvroTypes(rootOut, QString(), types, 0);
    return true;
}

bool inflateRawDeflate(const QByteArray &in, QByteArray &out, int maxOut, QString &err) {
#ifdef QUESAIL_SCHEMA_ZLIB
    z_stream strm{};
    if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) return fail(err, quesail::trText(QStringLiteral("初始化 deflate 解压失败")));
    strm.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.constData()));
    strm.avail_in = static_cast<uInt>(in.size());
    out.clear(); char chunk[16384]; int status = Z_OK;
    while (status == Z_OK) {
        strm.next_out = reinterpret_cast<Bytef *>(chunk);
        strm.avail_out = static_cast<uInt>(sizeof(chunk));
        status = inflate(&strm, Z_NO_FLUSH);
        const int n = int(sizeof(chunk) - strm.avail_out);
        if (n > 0) {
            if (int(out.size()) + n > maxOut) { inflateEnd(&strm); return fail(err, quesail::trText(QStringLiteral("Avro deflate 解压后超出安全大小上限"))); }
            out.append(chunk, n);
        }
    }
    inflateEnd(&strm);
    return status == Z_STREAM_END ? true : fail(err, quesail::trText(QStringLiteral("Avro deflate 数据块损坏")));
#else
    Q_UNUSED(in); Q_UNUSED(out); Q_UNUSED(maxOut);
    return fail(err, quesail::trText(QStringLiteral("当前构建未启用 zlib，暂不支持 Avro OCF deflate 编解码器")));
#endif
}

bool decodeAvroOcfBytes(const QByteArray &raw, int maxDepth, QJsonValue &out, QString &err) {
    if (raw.size() < 20 || std::memcmp(raw.constData(), "Obj\x01", 4) != 0)
        return fail(err, quesail::trText(QStringLiteral("无效的 Avro OCF 文件头 (缺少 Obj\\x01)")));
    const auto *buf = reinterpret_cast<const unsigned char *>(raw.constData());
    const int len = int(raw.size()); int pos = 4;
    QHash<QString, QByteArray> meta;
    for (;;) {
        qint64 count = 0;
        if (!readAvroBlockCount(buf, len, pos, count, err)) return false;
        if (count == 0) break;
        for (qint64 i = 0; i < count; ++i) {
            QByteArray k, v;
            if (!readAvroBytes(buf, len, pos, k) || !readAvroBytes(buf, len, pos, v))
                return fail(err, quesail::trText(QStringLiteral("Avro OCF 元数据键值越界")));
            meta.insert(QString::fromUtf8(k), v);
        }
    }
    if (pos + 16 > len) return fail(err, quesail::trText(QStringLiteral("Avro OCF 缺少 16 字节同步标记")));
    const QByteArray sync(reinterpret_cast<const char *>(buf + pos), 16); pos += 16;
    const QString codec = meta.contains(QStringLiteral("avro.codec")) ? QString::fromUtf8(meta.value(QStringLiteral("avro.codec"))) : QStringLiteral("null");
    QJsonValue schemaRoot; QHash<QString, QJsonObject> types;
    if (!parseAvroSchemaRoot(QString::fromUtf8(meta.value(QStringLiteral("avro.schema"))), schemaRoot, types, err)) return false;

    QJsonArray records; int nodes = 0;
    while (pos < len) {
        qint64 objCount = 0, byteLen = 0;
        if (!readAvroLong(buf, len, pos, objCount) || !readAvroLong(buf, len, pos, byteLen))
            return fail(err, quesail::trText(QStringLiteral("Avro OCF 数据块头被截断")));
        if (objCount < 0 || byteLen < 0 || byteLen > qint64(len - pos))
            return fail(err, quesail::trText(QStringLiteral("Avro OCF 数据块长度越界")));
        const QByteArray comp(reinterpret_cast<const char *>(buf + pos), int(byteLen)); pos += int(byteLen);
        if (pos + 16 > len || std::memcmp(buf + pos, sync.constData(), 16) != 0)
            return fail(err, quesail::trText(QStringLiteral("Avro OCF 数据块同步标记不匹配")));
        pos += 16;
        QByteArray block;
        if (codec == QLatin1String("null")) block = comp;
        else if (codec == QLatin1String("deflate")) { if (!inflateRawDeflate(comp, block, kMaxOcfDecompressedBytes, err)) return false; }
        else return fail(err, quesail::trText(QStringLiteral("不支持的 Avro OCF 编解码器: %1")).arg(codec));
        const auto *bb = reinterpret_cast<const unsigned char *>(block.constData());
        int bpos = 0;
        for (qint64 i = 0; i < objCount && int(records.size()) < kMaxOcfRecords; ++i) {
            QJsonValue rec;
            if (!decodeAvroValue(schemaRoot, QString(), types, bb, int(block.size()), bpos, 0, maxDepth, nodes, rec, err)) return false;
            records.append(rec);
        }
    }
    out = QJsonValue(records);
    return true;
}

// ---------------------------------------------------------------------------
// RFC 8949 CBOR decoder
// ---------------------------------------------------------------------------

bool readCborArg(const unsigned char *buf, int len, int &pos, unsigned char add, quint64 &out, bool &indef) {
    indef = false;
    if (add < 24) { out = add; return true; }
    if (add == 24) return readBeUint(buf, len, pos, 1, out);
    if (add == 25) return readBeUint(buf, len, pos, 2, out);
    if (add == 26) return readBeUint(buf, len, pos, 4, out);
    if (add == 27) return readBeUint(buf, len, pos, 8, out);
    if (add == 31) { indef = true; return true; }
    return false;
}

bool decodeCborValue(const unsigned char *buf, int len, int &pos, int depth, int maxDepth, int &nodes, QJsonValue &out, QString &err) {
    if (depth > maxDepth) return fail(err, quesail::trText(QStringLiteral("CBOR 嵌套深度超过上限 %1")).arg(maxDepth));
    if (++nodes > kMaxDecodeNodes) return fail(err, quesail::trText(QStringLiteral("CBOR 节点数量超过安全上限")));
    if (pos >= len) return fail(err, quesail::trText(QStringLiteral("CBOR 数据被截断")));
    const unsigned char init = buf[pos++], major = init >> 5, add = init & 0x1FU;
    quint64 arg = 0; bool indef = false;

    if (major == 0 || major == 1) {
        if (!readCborArg(buf, len, pos, add, arg, indef) || indef) return fail(err, quesail::trText(QStringLiteral("CBOR 整数编码无效")));
        if (major == 0) out = jsonU64(arg);
        else out = (arg <= quint64(std::numeric_limits<qint64>::max())) ? jsonS64(-1 - qint64(arg)) : QJsonValue(QStringLiteral("-%1").arg(arg));
        return true;
    }
    if (major == 2 || major == 3) {
        if (!readCborArg(buf, len, pos, add, arg, indef)) return fail(err, quesail::trText(QStringLiteral("CBOR 字符串长度编码无效")));
        QByteArray acc;
        if (indef) {
            while (pos < len && buf[pos] != 0xFFU) {
                const unsigned char cm = buf[pos] >> 5, ca = buf[pos++] & 0x1FU;
                quint64 carg = 0; bool ci = false;
                if (cm != major || !readCborArg(buf, len, pos, ca, carg, ci) || ci || carg > quint64(len - pos))
                    return fail(err, quesail::trText(QStringLiteral("CBOR 不定长字符串分块无效")));
                acc.append(reinterpret_cast<const char *>(buf + pos), int(carg)); pos += int(carg);
            }
            if (pos >= len) return fail(err, quesail::trText(QStringLiteral("CBOR 不定长字符串缺少结束符 0xFF")));
            ++pos;
        } else {
            if (arg > quint64(len - pos)) return fail(err, quesail::trText(QStringLiteral("CBOR 字符串长度越界")));
            acc = QByteArray(reinterpret_cast<const char *>(buf + pos), int(arg)); pos += int(arg);
        }
        out = (major == 3) ? QJsonValue(QString::fromUtf8(acc)) : QJsonValue(QString::fromLatin1(acc.toBase64()));
        return true;
    }
    if (major == 4 || major == 5) {
        if (!readCborArg(buf, len, pos, add, arg, indef)) return fail(err, quesail::trText(QStringLiteral("CBOR 容器长度编码无效")));
        const bool isMap = (major == 5);
        QJsonArray arr; QJsonObject obj;
        for (quint64 i = 0; indef || i < arg; ++i) {
            if (indef) {
                if (pos >= len) return fail(err, quesail::trText(QStringLiteral("CBOR 不定长容器缺少结束符 0xFF")));
                if (buf[pos] == 0xFFU) { ++pos; break; }
            }
            if (isMap) {
                QJsonValue k, v;
                if (!decodeCborValue(buf, len, pos, depth + 1, maxDepth, nodes, k, err) ||
                    !decodeCborValue(buf, len, pos, depth + 1, maxDepth, nodes, v, err)) return false;
                obj.insert(jsonKey(k), v);
            } else {
                QJsonValue item;
                if (!decodeCborValue(buf, len, pos, depth + 1, maxDepth, nodes, item, err)) return false;
                arr.append(item);
            }
        }
        out = isMap ? QJsonValue(obj) : QJsonValue(arr);
        return true;
    }
    if (major == 6) {
        if (!readCborArg(buf, len, pos, add, arg, indef) || indef) return fail(err, quesail::trText(QStringLiteral("CBOR Tag 编码无效")));
        return decodeCborValue(buf, len, pos, depth + 1, maxDepth, nodes, out, err);
    }
    if (add == 20 || add == 21) { out = QJsonValue(add == 21); return true; }
    if (add == 22 || add == 23) { out = QJsonValue(QJsonValue::Null); return true; }
    if (add >= 24 && add <= 27) {
        const int w = 1 << (add - 24); quint64 bits = 0;
        if (!readBeUint(buf, len, pos, w, bits)) return fail(err, quesail::trText(QStringLiteral("CBOR 浮点/simple 值被截断")));
        if (add == 24) out = QJsonValue(int(bits));
        else if (add == 25) out = jsonDouble(halfToDouble(static_cast<quint16>(bits)));
        else if (add == 26) out = jsonDouble(bitsToFloat(static_cast<quint32>(bits)));
        else out = jsonDouble(bitsToDouble(bits));
        return true;
    }
    return fail(err, quesail::trText(QStringLiteral("无效的 CBOR simple/break 字节")));
}

// ---------------------------------------------------------------------------
// Bounded HTTP helper & schema decode dispatch
// ---------------------------------------------------------------------------

QByteArray httpGetBounded(const QString &urlString, int timeoutMs, int &httpStatus, QString &err) {
    httpStatus = 0;
    const QUrl url(urlString.trimmed());
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        err = quesail::trText(QStringLiteral("Schema Registry URL 必须为有效的 http/https 地址"));
        return {};
    }
    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setRawHeader("Accept", "application/vnd.schemaregistry.v1+json, application/json, text/plain, */*");
    QNetworkReply *reply = nam.get(req);
    QByteArray body; bool overflow = false, timedOut = false;
    QEventLoop loop; QTimer timer; timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&]() { timedOut = true; reply->abort(); loop.quit(); });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        const QByteArray chunk = reply->readAll();
        if (int(body.size()) + int(chunk.size()) > kMaxSchemaRegistryResponseBytes) { overflow = true; reply->abort(); loop.quit(); return; }
        body.append(chunk);
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(qBound(500, timeoutMs, 30000));
    loop.exec();
    timer.stop();
    if (overflow) { err = quesail::trText(QStringLiteral("Schema Registry 响应超过 2 MiB 安全上限")); reply->deleteLater(); return {}; }
    if (timedOut) { err = quesail::trText(QStringLiteral("连接 Schema Registry 超时")); reply->deleteLater(); return {}; }
    body.append(reply->readAll());
    httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError) {
        err = quesail::trText(QStringLiteral("Schema Registry 请求失败 (HTTP %1): %2")).arg(httpStatus).arg(reply->errorString());
        reply->deleteLater(); return {};
    }
    reply->deleteLater();
    return body;
}

SchemaPayloadFormat detectSchemaFormat(const QString &text, const QString &hint = {}) {
    const QString h = hint.trimmed().toUpper();
    if (h == QLatin1String("AVRO")) return SchemaPayloadFormat::AvroSchema;
    if (h == QLatin1String("PROTOBUF")) return SchemaPayloadFormat::ProtobufSchema;
    const QString t = text.trimmed();
    return (t.startsWith(QLatin1Char('{')) || t.startsWith(QLatin1Char('[')))
               ? SchemaPayloadFormat::AvroSchema : SchemaPayloadFormat::ProtobufSchema;
}

SchemaDecodeResult decodeWithSchema(const QByteArray &raw, SchemaPayloadFormat fmt, const QString &name,
                                    const QString &text, int schemaId, int maxOut, int maxDepth) {
    SchemaDecodeResult res;
    res.format = schemaPayloadFormatName(fmt); res.schemaName = name; res.schemaId = schemaId;
    if (text.trimmed().isEmpty()) { res.error = quesail::trText(QStringLiteral("未提供有效的 Schema 定义")); return res; }
    if (fmt == SchemaPayloadFormat::ProtobufSchema) {
        ProtoSchema schema; QString err;
        if (!parseProtoSchema(text, schema, err)) { res.error = err; return res; }
        const ProtoMessage *root = schema.messages.contains(schema.rootMessage) ? &schema.messages[schema.rootMessage] : &schema.messages.constBegin().value();
        QByteArray payload = raw;
        if (schemaId >= 0) {
            const ConfluentHeaderInfo hdr = parseConfluentWireHeader(raw, true);
            if (hdr.present && hdr.payloadOffset <= int(raw.size())) payload = raw.mid(hdr.payloadOffset);
        }
        int nodes = 0; bool ok = false;
        QJsonObject obj = decodeProtoMsgBytes(schema, *root, reinterpret_cast<const unsigned char *>(payload.constData()), int(payload.size()), 0, std::max(1, maxDepth), nodes, ok, err);
        if (!ok && schemaId >= 0 && int(raw.size()) > 5) {
            const QByteArray alt = raw.mid(5); int an = 0; bool aok = false; QString ae;
            const QJsonObject aobj = decodeProtoMsgBytes(schema, *root, reinterpret_cast<const unsigned char *>(alt.constData()), int(alt.size()), 0, std::max(1, maxDepth), an, aok, ae);
            if (aok) { obj = aobj; ok = true; }
        }
        if (!ok) { res.error = err; return res; }
        res.ok = true; res.jsonText = toPrettyJson(QJsonValue(obj), maxOut, &res.truncated); return res;
    }
    if (fmt == SchemaPayloadFormat::AvroSchema) {
        QJsonValue root; QHash<QString, QJsonObject> types; QString err;
        if (!parseAvroSchemaRoot(text, root, types, err)) { res.error = err; return res; }
        const QByteArray payload = (schemaId >= 0 && int(raw.size()) >= 5 && raw.at(0) == '\x00') ? raw.mid(5) : raw;
        int pos = 0, nodes = 0; QJsonValue val;
        if (!decodeAvroValue(root, QString(), types, reinterpret_cast<const unsigned char *>(payload.constData()), int(payload.size()), pos, 0, std::max(1, maxDepth), nodes, val, err)) {
            res.error = err; return res;
        }
        res.ok = true; res.jsonText = toPrettyJson(val, maxOut, &res.truncated); return res;
    }
    res.error = quesail::trText(QStringLiteral("Schema 格式不受支持"));
    return res;
}

} // namespace

// ---------------------------------------------------------------------------
// Public API & SchemaPayloadRegistry
// ---------------------------------------------------------------------------

QString schemaPayloadFormatName(SchemaPayloadFormat fmt) {
    switch (fmt) {
    case SchemaPayloadFormat::Auto: return QStringLiteral("auto");
    case SchemaPayloadFormat::ProtobufSchema: return QStringLiteral("protobuf-schema");
    case SchemaPayloadFormat::ProtobufRaw: return QStringLiteral("protobuf-raw");
    case SchemaPayloadFormat::AvroSchema: return QStringLiteral("avro-schema");
    case SchemaPayloadFormat::AvroOcf: return QStringLiteral("avro-ocf");
    case SchemaPayloadFormat::Cbor: return QStringLiteral("cbor");
    case SchemaPayloadFormat::MsgPack: return QStringLiteral("msgpack");
    case SchemaPayloadFormat::Utf8Json: return QStringLiteral("utf8-json");
    }
    return QStringLiteral("auto");
}

SchemaPayloadFormat schemaPayloadFormatFromName(const QString &name) {
    const QString k = name.trimmed().toLower();
    if (k == QLatin1String("protobuf-schema") || k == QLatin1String("protobuf") || k == QLatin1String("proto")) return SchemaPayloadFormat::ProtobufSchema;
    if (k == QLatin1String("protobuf-raw")) return SchemaPayloadFormat::ProtobufRaw;
    if (k == QLatin1String("avro-schema") || k == QLatin1String("avro")) return SchemaPayloadFormat::AvroSchema;
    if (k == QLatin1String("avro-ocf")) return SchemaPayloadFormat::AvroOcf;
    if (k == QLatin1String("cbor")) return SchemaPayloadFormat::Cbor;
    if (k == QLatin1String("msgpack")) return SchemaPayloadFormat::MsgPack;
    if (k == QLatin1String("utf8-json") || k == QLatin1String("json")) return SchemaPayloadFormat::Utf8Json;
    return SchemaPayloadFormat::Auto;
}

ConfluentHeaderInfo parseConfluentWireHeader(const QByteArray &raw, bool expectMessageIndexes) {
    ConfluentHeaderInfo info;
    if (int(raw.size()) < 5 || raw.at(0) != '\x00') return info;
    const auto *buf = reinterpret_cast<const unsigned char *>(raw.constData());
    int pos = 1; quint64 id = 0;
    if (!readBeUint(buf, int(raw.size()), pos, 4, id)) return info;
    info.present = true; info.schemaId = int(id & 0x7FFFFFFFU); info.payloadOffset = 5;
    if (expectMessageIndexes && pos < int(raw.size())) {
        quint64 count = 0; int ip = pos;
        if (readVarint(buf, int(raw.size()), ip, count)) {
            if (count == 0) { info.messageIndexes.append(0); info.payloadOffset = ip; }
            else if (count <= 32) {
                QVector<int> idx; bool ok = true;
                for (quint64 i = 0; i < count; ++i) {
                    quint64 zz = 0;
                    if (!readVarint(buf, int(raw.size()), ip, zz)) { ok = false; break; }
                    idx.append(zigzag32(static_cast<quint32>(zz)));
                }
                if (ok) { info.messageIndexes = idx; info.payloadOffset = ip; }
            }
        }
    }
    return info;
}

ApicurioHeaderInfo parseApicurioWireHeader(const QByteArray &raw) {
    ApicurioHeaderInfo info;
    if (int(raw.size()) < 9 || raw.at(0) != '\x00') return info;
    int pos = 1; quint64 gid = 0;
    if (!readBeUint(reinterpret_cast<const unsigned char *>(raw.constData()), int(raw.size()), pos, 8, gid)) return info;
    info.present = true; info.globalId = gid; info.payloadOffset = 9;
    return info;
}

QString decodeCborPreview(const QByteArray &data, QString *errorOut, int maxDepth) {
    if (data.isEmpty()) { if (errorOut) *errorOut = quesail::trText(QStringLiteral("CBOR 输入为空")); return {}; }
    int pos = 0, nodes = 0; QJsonValue val; QString err;
    if (!decodeCborValue(reinterpret_cast<const unsigned char *>(data.constData()), int(data.size()), pos, 0, std::max(1, maxDepth), nodes, val, err)) {
        if (errorOut) *errorOut = err; return {};
    }
    if (pos != int(data.size())) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("CBOR 解码后仍有 %1 字节多余数据")).arg(int(data.size()) - pos);
        return {};
    }
    if (errorOut) errorOut->clear();
    return toPrettyJson(val, kMaxSchemaPayloadOutputBytes);
}

SchemaPayloadRegistry &SchemaPayloadRegistry::instance() { static SchemaPayloadRegistry reg; return reg; }

void SchemaPayloadRegistry::addOrUpdate(const SchemaEntry &entry) {
    if (entry.name.trimmed().isEmpty()) return;
    QMutexLocker locker(&mutex_);
    for (int i = 0; i < int(entries_.size()); ++i)
        if (entries_[i].name == entry.name) { entries_[i] = entry; return; }
    entries_.append(entry);
}

bool SchemaPayloadRegistry::remove(const QString &name) {
    QMutexLocker locker(&mutex_);
    for (int i = 0; i < int(entries_.size()); ++i)
        if (entries_[i].name == name) { entries_.removeAt(i); return true; }
    return false;
}

void SchemaPayloadRegistry::clear() { QMutexLocker locker(&mutex_); entries_.clear(); }
QVector<SchemaEntry> SchemaPayloadRegistry::list() const { QMutexLocker locker(&mutex_); return entries_; }

bool SchemaPayloadRegistry::findByName(const QString &name, SchemaEntry &out) const {
    QMutexLocker locker(&mutex_);
    for (int i = 0; i < int(entries_.size()); ++i)
        if (entries_.at(i).name == name) { out = entries_.at(i); return true; }
    return false;
}

bool SchemaPayloadRegistry::findByRegistryId(int registryId, SchemaEntry &out) const {
    if (registryId < 0) return false;
    QMutexLocker locker(&mutex_);
    for (int i = 0; i < int(entries_.size()); ++i)
        if (entries_.at(i).registryId == registryId) { out = entries_.at(i); return true; }
    return false;
}

QJsonObject SchemaPayloadRegistry::exportJson() const {
    QMutexLocker locker(&mutex_);
    QJsonArray arr;
    for (int i = 0; i < int(entries_.size()); ++i) {
        const SchemaEntry &e = entries_.at(i);
        arr.append(QJsonObject{{QStringLiteral("name"), e.name}, {QStringLiteral("format"), schemaPayloadFormatName(e.format)},
                               {QStringLiteral("registryId"), e.registryId}, {QStringLiteral("subject"), e.subject},
                               {QStringLiteral("sourceText"), e.sourceText}});
    }
    return QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("schemas"), arr}};
}

bool SchemaPayloadRegistry::importJson(const QJsonObject &obj, QString *errorOut) {
    if (!obj.contains(QStringLiteral("schemas")) || !obj.value(QStringLiteral("schemas")).isArray()) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("导入 JSON 缺少 schemas 数组"));
        return false;
    }
    const QJsonArray arr = obj.value(QStringLiteral("schemas")).toArray();
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject it = arr.at(i).toObject();
        const QString name = it.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) continue;
        SchemaEntry e; e.name = name; e.format = schemaPayloadFormatFromName(it.value(QStringLiteral("format")).toString());
        e.registryId = int(jsonInteger(it.value(QStringLiteral("registryId")), -1));
        e.subject = it.value(QStringLiteral("subject")).toString(); e.sourceText = it.value(QStringLiteral("sourceText")).toString();
        addOrUpdate(e);
    }
    return true;
}

SchemaRegistryFetchResult fetchSchemaFromRegistry(SchemaRegistryKind kind, const QString &baseUrl, int schemaId, const QString &subject, int timeoutMs) {
    SchemaRegistryFetchResult res;
    QString root = baseUrl.trimmed(); while (root.endsWith(QLatin1Char('/'))) root.chop(1);
    const QString enc = QString::fromLatin1(QUrl::toPercentEncoding(subject.trimmed()));
    QString endpoint;
    if (kind == SchemaRegistryKind::Confluent) {
        endpoint = (schemaId >= 0) ? QStringLiteral("%1/schemas/ids/%2").arg(root).arg(schemaId)
                 : (!subject.trimmed().isEmpty() ? QStringLiteral("%1/subjects/%2/versions/latest").arg(root, enc) : QString());
    } else {
        endpoint = (schemaId >= 0) ? QStringLiteral("%1/apis/registry/v2/ids/globalIds/%2").arg(root).arg(schemaId)
                 : (!subject.trimmed().isEmpty() ? QStringLiteral("%1/apis/registry/v2/groups/default/artifacts/%2").arg(root, enc) : QString());
    }
    if (endpoint.isEmpty()) { res.error = quesail::trText(QStringLiteral("请填写 Schema ID 或 Subject")); return res; }
    int status = 0;
    const QByteArray body = httpGetBounded(endpoint, timeoutMs, status, res.error);
    if (body.isEmpty() && !res.error.isEmpty()) return res;
    if (kind == SchemaRegistryKind::Confluent) {
        QJsonParseError perr{}; const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) { res.error = quesail::trText(QStringLiteral("Confluent 响应不是有效的 JSON 对象")); return res; }
        const QJsonObject obj = doc.object();
        res.schemaText = obj.value(QStringLiteral("schema")).toString();
        res.schemaId = int(jsonInteger(obj.value(QStringLiteral("id")), schemaId));
        res.subject = obj.value(QStringLiteral("subject")).toString(subject);
        res.format = detectSchemaFormat(res.schemaText, obj.value(QStringLiteral("schemaType")).toString());
        res.ok = !res.schemaText.isEmpty();
        if (!res.ok) res.error = quesail::trText(QStringLiteral("Confluent 响应缺少 schema 字段"));
        return res;
    }
    res.schemaText = QString::fromUtf8(body); res.schemaId = schemaId; res.subject = subject;
    res.format = detectSchemaFormat(res.schemaText); res.ok = !res.schemaText.trimmed().isEmpty();
    return res;
}

QStringList listSubjectsFromRegistry(SchemaRegistryKind kind, const QString &baseUrl, QString *errorOut, int timeoutMs) {
    QString root = baseUrl.trimmed(); while (root.endsWith(QLatin1Char('/'))) root.chop(1);
    const QString endpoint = root + (kind == SchemaRegistryKind::Confluent ? QStringLiteral("/subjects") : QStringLiteral("/apis/registry/v2/groups/default/artifacts"));
    int status = 0; QString err;
    const QByteArray body = httpGetBounded(endpoint, timeoutMs, status, err);
    if (!err.isEmpty()) { if (errorOut) *errorOut = err; return {}; }
    QJsonParseError perr{}; const QJsonDocument doc = QJsonDocument::fromJson(body, &perr);
    if (perr.error != QJsonParseError::NoError) { if (errorOut) *errorOut = quesail::trText(QStringLiteral("Subject 列表 JSON 解析失败")); return {}; }
    QStringList out;
    if (doc.isArray()) { const QJsonArray a = doc.array(); for (int i = 0; i < int(a.size()); ++i) out.append(a.at(i).toString()); }
    else if (doc.isObject()) {
        const QJsonArray a = doc.object().value(QStringLiteral("artifacts")).toArray();
        for (int i = 0; i < int(a.size()); ++i) { const QString id = a.at(i).toObject().value(QStringLiteral("id")).toString(); if (!id.isEmpty()) out.append(id); }
    }
    return out;
}

SchemaDecodeResult decodeBinaryPayloadWithSchema(const QByteArray &raw, const SchemaDecodeRequest &req) {
    SchemaDecodeResult res;
    if (raw.isEmpty()) { res.error = quesail::trText(QStringLiteral("输入数据为空")); return res; }
    const int maxOut = std::max(64, req.maxOutputBytes), maxDepth = std::max(1, req.maxDepth);
    auto finishText = [&](SchemaPayloadFormat fmt, const QString &text) {
        res.ok = true; res.format = schemaPayloadFormatName(fmt);
        res.truncated = int(text.toUtf8().size()) > maxOut;
        res.jsonText = res.truncated ? text.left(maxOut) : text;
        return res;
    };

    if (req.format == SchemaPayloadFormat::AvroOcf) {
        QJsonValue val; if (!decodeAvroOcfBytes(raw, maxDepth, val, res.error)) return res;
        res.ok = true; res.format = schemaPayloadFormatName(SchemaPayloadFormat::AvroOcf);
        res.jsonText = toPrettyJson(val, maxOut, &res.truncated); return res;
    }
    if (req.format == SchemaPayloadFormat::Cbor) {
        QString err; const QString t = decodeCborPreview(raw, &err, maxDepth);
        if (!err.isEmpty()) { res.error = err; return res; }
        return finishText(SchemaPayloadFormat::Cbor, t);
    }
    if (req.format == SchemaPayloadFormat::MsgPack) {
        QString err; const QString t = decodeMsgPackPreview(raw, &err);
        if (!err.isEmpty()) { res.error = err; return res; }
        return finishText(SchemaPayloadFormat::MsgPack, t);
    }
    if (req.format == SchemaPayloadFormat::ProtobufRaw) return finishText(SchemaPayloadFormat::ProtobufRaw, decodeProtobufWirePreview(raw, maxDepth));
    if (req.format == SchemaPayloadFormat::Utf8Json) {
        QJsonValue parsed;
        if (parseJsonContainer(raw, parsed)) { res.ok = true; res.format = schemaPayloadFormatName(SchemaPayloadFormat::Utf8Json); res.jsonText = toPrettyJson(parsed, maxOut, &res.truncated); return res; }
        if (isStrictUtf8(raw)) return finishText(SchemaPayloadFormat::Utf8Json, QString::fromUtf8(raw));
        res.error = quesail::trText(QStringLiteral("输入不是有效的 UTF-8 或 JSON")); return res;
    }
    if (!req.inlineSchema.trimmed().isEmpty()) {
        const SchemaPayloadFormat fmt = (req.format == SchemaPayloadFormat::Auto) ? detectSchemaFormat(req.inlineSchema) : req.format;
        const ConfluentHeaderInfo hdr = parseConfluentWireHeader(raw);
        return decodeWithSchema(raw, fmt, req.schemaName, req.inlineSchema, hdr.present ? hdr.schemaId : -1, maxOut, maxDepth);
    }
    if (!req.schemaName.trimmed().isEmpty()) {
        SchemaEntry e;
        if (!SchemaPayloadRegistry::instance().findByName(req.schemaName.trimmed(), e)) {
            res.error = quesail::trText(QStringLiteral("未找到名为 '%1' 的已注册 Schema")).arg(req.schemaName); return res;
        }
        const ConfluentHeaderInfo hdr = parseConfluentWireHeader(raw);
        return decodeWithSchema(raw, req.format == SchemaPayloadFormat::Auto ? e.format : req.format, e.name, e.sourceText, hdr.present ? hdr.schemaId : -1, maxOut, maxDepth);
    }
    if (req.format == SchemaPayloadFormat::ProtobufSchema || req.format == SchemaPayloadFormat::AvroSchema) {
        const ConfluentHeaderInfo hdr = parseConfluentWireHeader(raw); SchemaEntry e;
        if (hdr.present && SchemaPayloadRegistry::instance().findByRegistryId(hdr.schemaId, e))
            return decodeWithSchema(raw, req.format, e.name, e.sourceText, hdr.schemaId, maxOut, maxDepth);
        res.error = quesail::trText(QStringLiteral("请选择或提供对应的 Schema 定义")); return res;
    }

    // Auto detection cascade
    if (int(raw.size()) >= 4 && std::memcmp(raw.constData(), "Obj\x01", 4) == 0) {
        QJsonValue val;
        if (decodeAvroOcfBytes(raw, maxDepth, val, res.error)) {
            res.ok = true; res.format = schemaPayloadFormatName(SchemaPayloadFormat::AvroOcf);
            res.jsonText = toPrettyJson(val, maxOut, &res.truncated); return res;
        }
    }
    const ConfluentHeaderInfo chdr = parseConfluentWireHeader(raw);
    if (chdr.present) {
        SchemaEntry e;
        if (SchemaPayloadRegistry::instance().findByRegistryId(chdr.schemaId, e))
            return decodeWithSchema(raw, e.format, e.name, e.sourceText, chdr.schemaId, maxOut, maxDepth);
    }
    QJsonValue jsonVal;
    if (parseJsonContainer(raw, jsonVal)) {
        res.ok = true; res.format = schemaPayloadFormatName(SchemaPayloadFormat::Utf8Json);
        res.jsonText = toPrettyJson(jsonVal, maxOut, &res.truncated); return res;
    }
    if (int(raw.size()) > 1) {
        QString cborErr; const QString ct = decodeCborPreview(raw, &cborErr, maxDepth);
        if (cborErr.isEmpty() && !ct.isEmpty()) return finishText(SchemaPayloadFormat::Cbor, ct);
        QString msgErr; const QString mt = decodeMsgPackPreview(raw, &msgErr);
        if (msgErr.isEmpty() && !mt.isEmpty()) return finishText(SchemaPayloadFormat::MsgPack, mt);
    }
    if (isStrictUtf8(raw)) return finishText(SchemaPayloadFormat::Utf8Json, QString::fromUtf8(raw));
    return finishText(SchemaPayloadFormat::ProtobufRaw, decodeProtobufWirePreview(raw, maxDepth));
}

} // namespace quesail
