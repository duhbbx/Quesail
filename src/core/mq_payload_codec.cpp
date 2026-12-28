// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mq_payload_codec.hpp"
#include "quesail/schema_payload_codec.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mq_ssh_advanced.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace quesail {
namespace {

constexpr int kMaxMsgPackDepth = 16;
constexpr int kMaxMsgPackNodes = 8192;
constexpr int kMaxMsgPackInputBytes = 4 * 1024 * 1024;
constexpr int kMaxHexBytesHardLimit = 64 * 1024;

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QByteArray encodePathPart(const QString &value) {
    return QUrl::toPercentEncoding(value);
}

bool isSafeResourceName(const QString &value, int maxLen = 256) {
    if (value.isEmpty() || value.size() > maxLen)
        return false;
    if (value == QLatin1String(".") || value == QLatin1String(".."))
        return false;
    for (int i = 0; i < value.size(); ++i) {
        const QChar ch = value.at(i);
        if (ch.unicode() < 0x20 || ch.unicode() == 0x7F)
            return false;
    }
    return true;
}

bool isPrintableUtf8Bytes(const QByteArray &data) {
    if (data.isEmpty())
        return false;
    const auto *buf = reinterpret_cast<const unsigned char *>(data.constData());
    const int len = int(data.size());
    int i = 0;
    while (i < len) {
        const unsigned char b0 = buf[i];
        quint32 cp = 0;
        int seqLen = 0;
        if (b0 < 0x80U) {
            cp = b0;
            seqLen = 1;
        } else if ((b0 & 0xE0U) == 0xC0U) {
            if (b0 < 0xC2U)
                return false;
            seqLen = 2;
            cp = b0 & 0x1FU;
        } else if ((b0 & 0xF0U) == 0xE0U) {
            seqLen = 3;
            cp = b0 & 0x0FU;
        } else if ((b0 & 0xF8U) == 0xF0U) {
            if (b0 > 0xF4U)
                return false;
            seqLen = 4;
            cp = b0 & 0x07U;
        } else {
            return false;
        }
        if (i + seqLen > len)
            return false;
        for (int j = 1; j < seqLen; ++j) {
            const unsigned char bj = buf[i + j];
            if ((bj & 0xC0U) != 0x80U)
                return false;
            cp = (cp << 6) | (bj & 0x3FU);
        }
        if (seqLen == 3 && cp < 0x800U)
            return false;
        if (seqLen == 4 && (cp < 0x10000U || cp > 0x10FFFFU))
            return false;
        if (cp >= 0xD800U && cp <= 0xDFFFU)
            return false;
        if (cp < 0x20U && cp != '\t' && cp != '\n' && cp != '\r')
            return false;
        if (cp == 0x7FU || (cp >= 0x80U && cp <= 0x9FU))
            return false;
        i += seqLen;
    }
    return true;
}

bool readBigEndianUint(const unsigned char *buf, int len, int &offset, int width, quint64 &out) {
    if (offset < 0 || width <= 0 || width > 8 || offset > len - width)
        return false;
    quint64 value = 0;
    for (int i = 0; i < width; ++i)
        value = (value << 8) | static_cast<quint64>(buf[offset + i]);
    offset += width;
    out = value;
    return true;
}

QString jsonQuote(const QString &s) {
    QString out;
    out.reserve(s.size() + 2);
    out.append(QLatin1Char('"'));
    for (int i = 0; i < s.size(); ++i) {
        const QChar ch = s.at(i);
        const ushort u = ch.unicode();
        switch (u) {
        case '"': out.append(QStringLiteral("\\\"")); break;
        case '\\': out.append(QStringLiteral("\\\\")); break;
        case '\b': out.append(QStringLiteral("\\b")); break;
        case '\f': out.append(QStringLiteral("\\f")); break;
        case '\n': out.append(QStringLiteral("\\n")); break;
        case '\r': out.append(QStringLiteral("\\r")); break;
        case '\t': out.append(QStringLiteral("\\t")); break;
        default:
            if (u < 0x20U) {
                out.append(QStringLiteral("\\u%1").arg(u, 4, 16, QLatin1Char('0')));
            } else {
                out.append(ch);
            }
            break;
        }
    }
    out.append(QLatin1Char('"'));
    return out;
}

QString msgPackIndent(int depth) {
    return QString(qMax(0, depth) * 2, QLatin1Char(' '));
}

bool decodeMsgPackValue(const unsigned char *buf,
                        int len,
                        int &offset,
                        int depth,
                        int &nodeBudget,
                        QString &out,
                        QString &errOut) {
    if (depth > kMaxMsgPackDepth) {
        errOut = trText(QStringLiteral("MsgPack 嵌套深度超过限制 (%1)")).arg(kMaxMsgPackDepth);
        return false;
    }
    if (--nodeBudget < 0) {
        errOut = trText(QStringLiteral("MsgPack 元素数量超过限制 (%1)")).arg(kMaxMsgPackNodes);
        return false;
    }
    if (offset >= len) {
        errOut = trText(QStringLiteral("MsgPack 数据在偏移 %1 处意外截断")).arg(offset);
        return false;
    }

    const unsigned char tag = buf[offset++];

    // Positive fixint (0x00 - 0x7f)
    if (tag <= 0x7FU) {
        out = QString::number(tag);
        return true;
    }
    // Negative fixint (0xe0 - 0xff)
    if (tag >= 0xE0U) {
        out = QString::number(static_cast<int>(static_cast<signed char>(tag)));
        return true;
    }

    auto readStr = [&](int byteLen) -> bool {
        if (byteLen < 0 || byteLen > len - offset) {
            errOut = trText(QStringLiteral("MsgPack 字符串长度越界 (offset=%1, len=%2)")).arg(offset).arg(byteLen);
            return false;
        }
        const QByteArray bytes(reinterpret_cast<const char *>(buf + offset), byteLen);
        offset += byteLen;
        out = jsonQuote(QString::fromUtf8(bytes));
        return true;
    };

    auto readBin = [&](int byteLen) -> bool {
        if (byteLen < 0 || byteLen > len - offset) {
            errOut = trText(QStringLiteral("MsgPack 二进制长度越界 (offset=%1, len=%2)")).arg(offset).arg(byteLen);
            return false;
        }
        const int preview = qMin(byteLen, 32);
        const QByteArray slice(reinterpret_cast<const char *>(buf + offset), preview);
        offset += byteLen;
        QString hex = QString::fromLatin1(slice.toHex(' '));
        if (byteLen > preview)
            hex += QStringLiteral(" ...");
        out = jsonQuote(QStringLiteral("<bin:%1B %2>").arg(byteLen).arg(hex));
        return true;
    };

    auto readExt = [&](int byteLen) -> bool {
        if (byteLen < 0 || byteLen > len - offset - 1) {
            errOut = trText(QStringLiteral("MsgPack Ext 长度越界 (offset=%1, len=%2)")).arg(offset).arg(byteLen);
            return false;
        }
        const int extType = static_cast<int>(static_cast<signed char>(buf[offset++]));
        offset += byteLen;
        out = jsonQuote(QStringLiteral("<ext:type=%1,%2B>").arg(extType).arg(byteLen));
        return true;
    };

    auto readArray = [&](quint64 count) -> bool {
        if (count > static_cast<quint64>(len - offset) || count > static_cast<quint64>(kMaxMsgPackNodes)) {
            errOut = trText(QStringLiteral("MsgPack 数组元素数异常 (%1)")).arg(count);
            return false;
        }
        if (count == 0) {
            out = QStringLiteral("[]");
            return true;
        }
        QString res = QStringLiteral("[\n");
        const QString childPad = msgPackIndent(depth + 1);
        for (quint64 i = 0; i < count; ++i) {
            QString elem;
            if (!decodeMsgPackValue(buf, len, offset, depth + 1, nodeBudget, elem, errOut))
                return false;
            res += childPad + elem;
            if (i + 1 < count)
                res += QLatin1Char(',');
            res += QLatin1Char('\n');
        }
        res += msgPackIndent(depth) + QLatin1Char(']');
        out = res;
        return true;
    };

    auto readMap = [&](quint64 count) -> bool {
        if (count > static_cast<quint64>((len - offset) / 2) || count > static_cast<quint64>(kMaxMsgPackNodes)) {
            errOut = trText(QStringLiteral("MsgPack Map 键值对数量异常 (%1)")).arg(count);
            return false;
        }
        if (count == 0) {
            out = QStringLiteral("{}");
            return true;
        }
        QString res = QStringLiteral("{\n");
        const QString childPad = msgPackIndent(depth + 1);
        for (quint64 i = 0; i < count; ++i) {
            QString key;
            QString val;
            if (!decodeMsgPackValue(buf, len, offset, depth + 1, nodeBudget, key, errOut))
                return false;
            if (!key.startsWith(QLatin1Char('"')))
                key = jsonQuote(key);
            if (!decodeMsgPackValue(buf, len, offset, depth + 1, nodeBudget, val, errOut))
                return false;
            res += childPad + key + QStringLiteral(": ") + val;
            if (i + 1 < count)
                res += QLatin1Char(',');
            res += QLatin1Char('\n');
        }
        res += msgPackIndent(depth) + QLatin1Char('}');
        out = res;
        return true;
    };

    // Fixmap (0x80 - 0x8f)
    if ((tag & 0xF0U) == 0x80U)
        return readMap(tag & 0x0FU);
    // Fixarray (0x90 - 0x9f)
    if ((tag & 0xF0U) == 0x90U)
        return readArray(tag & 0x0FU);
    // Fixstr (0xa0 - 0xbf)
    if ((tag & 0xE0U) == 0xA0U)
        return readStr(static_cast<int>(tag & 0x1FU));

    quint64 u = 0;
    switch (tag) {
    case 0xC0U:
        out = QStringLiteral("null");
        return true;
    case 0xC2U:
        out = QStringLiteral("false");
        return true;
    case 0xC3U:
        out = QStringLiteral("true");
        return true;
    case 0xC4U:
        if (!readBigEndianUint(buf, len, offset, 1, u)) { errOut = trText(QStringLiteral("MsgPack bin8 截断")); return false; }
        return readBin(static_cast<int>(u));
    case 0xC5U:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack bin16 截断")); return false; }
        return readBin(static_cast<int>(u));
    case 0xC6U:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack bin32 截断")); return false; }
        if (u > static_cast<quint64>(len - offset)) { errOut = trText(QStringLiteral("MsgPack bin32 越界")); return false; }
        return readBin(static_cast<int>(u));
    case 0xC7U:
        if (!readBigEndianUint(buf, len, offset, 1, u)) { errOut = trText(QStringLiteral("MsgPack ext8 截断")); return false; }
        return readExt(static_cast<int>(u));
    case 0xC8U:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack ext16 截断")); return false; }
        return readExt(static_cast<int>(u));
    case 0xC9U:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack ext32 截断")); return false; }
        if (u > static_cast<quint64>(len - offset)) { errOut = trText(QStringLiteral("MsgPack ext32 越界")); return false; }
        return readExt(static_cast<int>(u));
    case 0xCAU: {
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack float32 截断")); return false; }
        const quint32 bits = static_cast<quint32>(u);
        float f = 0.0f;
        std::memcpy(&f, &bits, sizeof(f));
        out = std::isfinite(f) ? QString::number(f, 'g', 7) : jsonQuote(QString::number(f));
        return true;
    }
    case 0xCBU: {
        if (!readBigEndianUint(buf, len, offset, 8, u)) { errOut = trText(QStringLiteral("MsgPack float64 截断")); return false; }
        double d = 0.0;
        std::memcpy(&d, &u, sizeof(d));
        out = std::isfinite(d) ? QString::number(d, 'g', 15) : jsonQuote(QString::number(d));
        return true;
    }
    case 0xCCU:
        if (!readBigEndianUint(buf, len, offset, 1, u)) { errOut = trText(QStringLiteral("MsgPack uint8 截断")); return false; }
        out = QString::number(u);
        return true;
    case 0xCDU:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack uint16 截断")); return false; }
        out = QString::number(u);
        return true;
    case 0xCEU:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack uint32 截断")); return false; }
        out = QString::number(u);
        return true;
    case 0xCFU:
        if (!readBigEndianUint(buf, len, offset, 8, u)) { errOut = trText(QStringLiteral("MsgPack uint64 截断")); return false; }
        out = QString::number(u);
        return true;
    case 0xD0U:
        if (!readBigEndianUint(buf, len, offset, 1, u)) { errOut = trText(QStringLiteral("MsgPack int8 截断")); return false; }
        out = QString::number(static_cast<qint8>(u));
        return true;
    case 0xD1U:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack int16 截断")); return false; }
        out = QString::number(static_cast<qint16>(u));
        return true;
    case 0xD2U:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack int32 截断")); return false; }
        out = QString::number(static_cast<qint32>(u));
        return true;
    case 0xD3U:
        if (!readBigEndianUint(buf, len, offset, 8, u)) { errOut = trText(QStringLiteral("MsgPack int64 截断")); return false; }
        out = QString::number(static_cast<qint64>(u));
        return true;
    case 0xD4U: return readExt(1);
    case 0xD5U: return readExt(2);
    case 0xD6U: return readExt(4);
    case 0xD7U: return readExt(8);
    case 0xD8U: return readExt(16);
    case 0xD9U:
        if (!readBigEndianUint(buf, len, offset, 1, u)) { errOut = trText(QStringLiteral("MsgPack str8 截断")); return false; }
        return readStr(static_cast<int>(u));
    case 0xDAU:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack str16 截断")); return false; }
        return readStr(static_cast<int>(u));
    case 0xDBU:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack str32 截断")); return false; }
        if (u > static_cast<quint64>(len - offset)) { errOut = trText(QStringLiteral("MsgPack str32 越界")); return false; }
        return readStr(static_cast<int>(u));
    case 0xDCU:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack array16 截断")); return false; }
        return readArray(u);
    case 0xDDU:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack array32 截断")); return false; }
        return readArray(u);
    case 0xDEU:
        if (!readBigEndianUint(buf, len, offset, 2, u)) { errOut = trText(QStringLiteral("MsgPack map16 截断")); return false; }
        return readMap(u);
    case 0xDFU:
        if (!readBigEndianUint(buf, len, offset, 4, u)) { errOut = trText(QStringLiteral("MsgPack map32 截断")); return false; }
        return readMap(u);
    default:
        errOut = trText(QStringLiteral("未知或保留的 MsgPack 标记 0x%1")).arg(tag, 2, 16, QLatin1Char('0'));
        return false;
    }
}

void sortTopicTree(MqttTopicTreeNode &node) {
    std::sort(node.children.begin(), node.children.end(),
              [](const MqttTopicTreeNode &a, const MqttTopicTreeNode &b) {
                  return a.segment < b.segment;
              });
    for (int i = 0; i < node.children.size(); ++i)
        sortTopicTree(node.children[i]);
}

void collectTopicPaths(const MqttTopicTreeNode &node, QStringList &out) {
    if (node.hasDirectMessage && !node.fullTopic.isEmpty())
        out.append(node.fullTopic);
    for (int i = 0; i < node.children.size(); ++i)
        collectTopicPaths(node.children.at(i), out);
}

MqValidatedCommand makeValidMqCmd(const QJsonObject &obj,
                                  bool writes = false,
                                  const QString &httpMethod = QString(),
                                  const QByteArray &httpPath = QByteArray(),
                                  const QJsonObject &httpBody = QJsonObject(),
                                  const QString &warning = QString()) {
    MqValidatedCommand out;
    out.valid = true;
    out.writes = writes;
    out.command = obj;
    out.commandText = compactJson(obj);
    out.httpMethod = httpMethod;
    out.httpPath = httpPath;
    out.httpBody = httpBody;
    out.warning = warning;
    return out;
}

MqValidatedCommand makeErrMqCmd(const QString &err) {
    MqValidatedCommand out;
    out.valid = false;
    out.error = err;
    return out;
}

} // namespace

QByteArray decompressMqPayload(const QByteArray &data,
                               QString *formatOut,
                               bool *truncatedOut,
                               QString *errorOut) {
    if (formatOut)
        formatOut->clear();
    if (truncatedOut)
        *truncatedOut = false;
    if (errorOut)
        errorOut->clear();

    if (data.size() < 2)
        return data;

    const unsigned char b0 = static_cast<unsigned char>(data.at(0));
    const unsigned char b1 = static_cast<unsigned char>(data.at(1));
    const bool isGzip = (b0 == 0x1FU && b1 == 0x8BU);
    const bool isZlib = (b0 == 0x78U && (b1 == 0x01U || b1 == 0x5EU || b1 == 0x9CU || b1 == 0xDAU));
    if (!isGzip && !isZlib)
        return data;

    if (formatOut)
        *formatOut = isGzip ? QStringLiteral("gzip") : QStringLiteral("zlib");

    const BlobDecompressionResult res = decompressBlobPayload(data, kMaxMqDecompressedBytes);
    if (res.decompressed) {
        if (truncatedOut)
            *truncatedOut = res.truncated;
        return res.data;
    }

    // Fallback for Zlib payloads on builds compiled without QUESAIL_GRID_ZLIB:
    // prepend a bounded big-endian size header for Qt's built-in qUncompress().
    if (isZlib && !res.error.isEmpty()) {
        const quint32 hintedSize = static_cast<quint32>(qMin<qint64>(
            qMax<qint64>(4096, qint64(data.size()) * 8), kMaxMqDecompressedBytes));
        QByteArray wrapped;
        wrapped.reserve(int(data.size()) + 4);
        wrapped.append(static_cast<char>((hintedSize >> 24) & 0xFFU));
        wrapped.append(static_cast<char>((hintedSize >> 16) & 0xFFU));
        wrapped.append(static_cast<char>((hintedSize >> 8) & 0xFFU));
        wrapped.append(static_cast<char>(hintedSize & 0xFFU));
        wrapped.append(data);
        const QByteArray qtOut = qUncompress(wrapped);
        if (!qtOut.isEmpty()) {
            if (qtOut.size() > kMaxMqDecompressedBytes) {
                if (truncatedOut)
                    *truncatedOut = true;
                return qtOut.left(kMaxMqDecompressedBytes);
            }
            return qtOut;
        }
    }

    if (errorOut)
        *errorOut = res.error.isEmpty() ? trText(QStringLiteral("解压失败或数据流损坏")) : res.error;
    return {};
}

QString decodeProtobufWirePreview(const QByteArray &data, int maxDepth) {
    if (data.isEmpty())
        return trText(QStringLiteral("（空载荷）"));
    QString err;
    const QVector<ProtobufFieldNode> nodes = decodeProtobufWire(data, maxDepth, &err);
    if (!err.isEmpty())
        return trText(QStringLiteral("Protobuf 线协议解析失败：%1")).arg(err);
    if (nodes.isEmpty())
        return trText(QStringLiteral("（未检测到 Protobuf 字段）"));
    return formatProtobufTree(nodes).trimmed();
}

QString decodeMsgPackPreview(const QByteArray &data, QString *errorOut) {
    if (errorOut)
        errorOut->clear();
    if (data.isEmpty()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("载荷为空"));
        return QString();
    }
    if (data.size() > kMaxMsgPackInputBytes) {
        const QString msg = trText(QStringLiteral("MsgPack 载荷超过 %1 字节上限")).arg(kMaxMsgPackInputBytes);
        if (errorOut)
            *errorOut = msg;
        return QString();
    }

    int offset = 0;
    int budget = kMaxMsgPackNodes;
    QString out;
    QString err;
    const auto *raw = reinterpret_cast<const unsigned char *>(data.constData());
    if (!decodeMsgPackValue(raw, int(data.size()), offset, 0, budget, out, err)) {
        if (errorOut)
            *errorOut = err;
        return QString();
    }
    if (offset < int(data.size())) {
        const QString trailing = trText(QStringLiteral("\n// 提示：尾部仍有 %1 字节未解析数据")).arg(int(data.size()) - offset);
        if (errorOut)
            *errorOut = trText(QStringLiteral("尾部存在未消费字节 (%1)")).arg(int(data.size()) - offset);
        out += trailing;
    }
    return out;
}

QString formatMqPayloadHex(const QByteArray &data, int maxBytes) {
    if (data.isEmpty())
        return trText(QStringLiteral("（空载荷，0 字节）"));
    const int cappedLimit = qBound(16, maxBytes, kMaxHexBytesHardLimit);
    const int totalLen = int(data.size());
    const int shownLen = qMin(totalLen, cappedLimit);

    QString out;
    out.reserve((shownLen / 16 + 2) * 80);
    for (int offset = 0; offset < shownLen; offset += 16) {
        out += QStringLiteral("%1  ").arg(offset, 8, 16, QLatin1Char('0'));
        QString ascii;
        ascii.reserve(16);
        for (int i = 0; i < 16; ++i) {
            if (i == 8)
                out += QLatin1Char(' ');
            if (offset + i < shownLen) {
                const unsigned char b = static_cast<unsigned char>(data.at(offset + i));
                out += QStringLiteral("%1 ").arg(b, 2, 16, QLatin1Char('0'));
                ascii.append((b >= 0x20U && b <= 0x7EU) ? QChar(b) : QLatin1Char('.'));
            } else {
                out += QStringLiteral("   ");
                ascii.append(QLatin1Char(' '));
            }
        }
        out += QStringLiteral(" |%1|\n").arg(ascii);
    }
    if (totalLen > shownLen) {
        out += trText(QStringLiteral("...（已截断：显示 %1 / %2 字节）")).arg(shownLen).arg(totalLen);
    }
    return out.trimmed();
}

QString autoDecodeMqPayload(const QByteArray &data,
                            const QString &preferredMode,
                            QString *detectedModeOut) {
    const QString mode = preferredMode.trimmed().toLower();
    auto setMode = [&](const QString &m) {
        if (detectedModeOut)
            *detectedModeOut = m;
    };

    if (data.isEmpty()) {
        setMode(QStringLiteral("empty"));
        return QString();
    }

    if (mode == QLatin1String("hex")) {
        setMode(QStringLiteral("hex"));
        return formatMqPayloadHex(data);
    }
    if (mode == QLatin1String("raw")) {
        setMode(QStringLiteral("raw"));
        return QString::fromUtf8(data);
    }
    if (mode == QLatin1String("protobuf")) {
        setMode(QStringLiteral("protobuf"));
        const SchemaDecodeResult res = decodeBinaryPayloadWithSchema(data, SchemaDecodeRequest{});
        if (res.ok && res.format != QLatin1String("protobuf-raw") && !res.jsonText.isEmpty()) {
            setMode(res.format);
            return res.jsonText;
        }
        return decodeProtobufWirePreview(data);
    }
    if (mode == QLatin1String("cbor") || mode == QLatin1String("avro") ||
        mode == QLatin1String("avro-ocf") || mode == QLatin1String("protobuf-schema")) {
        SchemaDecodeRequest req;
        req.format = mode == QLatin1String("cbor") ? SchemaPayloadFormat::Cbor
                   : mode == QLatin1String("avro") ? SchemaPayloadFormat::AvroSchema
                   : mode == QLatin1String("avro-ocf") ? SchemaPayloadFormat::AvroOcf
                                                       : SchemaPayloadFormat::ProtobufSchema;
        const SchemaDecodeResult res = decodeBinaryPayloadWithSchema(data, req);
        setMode(res.ok ? res.format : (mode + QStringLiteral("-error")));
        if (res.ok) return res.jsonText;
        return trText(QStringLiteral("%1 解码失败：%2")).arg(mode.toUpper(), res.error)
            + QStringLiteral("\n\n") + formatMqPayloadHex(data, 512);
    }
    if (mode == QLatin1String("msgpack")) {
        setMode(QStringLiteral("msgpack"));
        QString err;
        const QString decoded = decodeMsgPackPreview(data, &err);
        if (!decoded.isEmpty())
            return decoded;
        return trText(QStringLiteral("MsgPack 解码失败：%1")).arg(err)
            + QStringLiteral("\n\n") + formatMqPayloadHex(data, 512);
    }
    if (mode == QLatin1String("gzip")) {
        QString fmt;
        bool truncated = false;
        QString err;
        const QByteArray inflated = decompressMqPayload(data, &fmt, &truncated, &err);
        if (fmt.isEmpty()) {
            setMode(QStringLiteral("raw"));
            return formatPrettyJsonOrRaw(QString::fromUtf8(data));
        }
        if (!err.isEmpty()) {
            setMode(fmt + QStringLiteral("-error"));
            return trText(QStringLiteral("%1 解压失败：%2")).arg(fmt.toUpper(), err)
                + QStringLiteral("\n\n") + formatMqPayloadHex(data, 512);
        }
        setMode(fmt);
        bool isJson = false;
        QString text = formatPrettyJsonOrRaw(QString::fromUtf8(inflated), &isJson);
        if (truncated)
            text += trText(QStringLiteral("\n\n...（解压输出超过 4 MiB 上限，已截断）"));
        return text;
    }
    if (mode == QLatin1String("json")) {
        QString fmt;
        bool truncated = false;
        QString err;
        const QByteArray effective = decompressMqPayload(data, &fmt, &truncated, &err);
        const QByteArray &target = (!fmt.isEmpty() && err.isEmpty()) ? effective : data;
        bool isJson = false;
        QString text = formatPrettyJsonOrRaw(QString::fromUtf8(target), &isJson);
        setMode(isJson ? QStringLiteral("json") : (fmt.isEmpty() ? QStringLiteral("text") : fmt));
        if (truncated)
            text += trText(QStringLiteral("\n\n...（解压输出超过 4 MiB 上限，已截断）"));
        return text;
    }

    // "auto" mode:
    QString fmt;
    bool truncated = false;
    QString decompErr;
    QByteArray working = data;
    if (data.size() >= 2) {
        const QByteArray inflated = decompressMqPayload(data, &fmt, &truncated, &decompErr);
        if (!fmt.isEmpty() && decompErr.isEmpty() && !inflated.isEmpty())
            working = inflated;
    }

    const QByteArray trimmed = working.trimmed();
    if (!trimmed.isEmpty() && (trimmed.at(0) == '{' || trimmed.at(0) == '[')) {
        QJsonParseError jsonErr{};
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &jsonErr);
        if (jsonErr.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
            setMode(fmt.isEmpty() ? QStringLiteral("json") : (fmt + QStringLiteral("+json")));
            QString text = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
            if (truncated)
                text += trText(QStringLiteral("\n...（解压输出超过 4 MiB 上限，已截断）"));
            return text;
        }
    }

    if (isPrintableUtf8Bytes(working)) {
        setMode(fmt.isEmpty() ? QStringLiteral("utf8") : (fmt + QStringLiteral("+utf8")));
        QString text = QString::fromUtf8(working);
        if (truncated)
            text += trText(QStringLiteral("\n...（解压输出超过 4 MiB 上限，已截断）"));
        return text;
    }

    const unsigned char first = static_cast<unsigned char>(working.at(0));
    if ((first & 0xF0U) == 0x80U || (first & 0xF0U) == 0x90U ||
        first == 0xDCU || first == 0xDDU || first == 0xDEU || first == 0xDFU) {
        QString mpErr;
        const QString mp = decodeMsgPackPreview(working, &mpErr);
        if (!mp.isEmpty() && mpErr.isEmpty()) {
            setMode(fmt.isEmpty() ? QStringLiteral("msgpack") : (fmt + QStringLiteral("+msgpack")));
            return mp;
        }
    }

    QString pbErr;
    const QVector<ProtobufFieldNode> pbNodes = decodeProtobufWire(working, 4, &pbErr);
    if (pbErr.isEmpty() && !pbNodes.isEmpty()) {
        setMode(fmt.isEmpty() ? QStringLiteral("protobuf") : (fmt + QStringLiteral("+protobuf")));
        return formatProtobufTree(pbNodes).trimmed();
    }

    setMode(fmt.isEmpty() ? QStringLiteral("hex") : (fmt + QStringLiteral("+hex")));
    return formatMqPayloadHex(working);
}

MqttTopicTreeNode buildMqttTopicTree(const QVector<MqttSampleMessage> &messages) {
    MqttTopicTreeNode root;
    root.segment = QStringLiteral("ROOT");

    for (int i = 0; i < messages.size(); ++i) {
        const MqttSampleMessage &msg = messages.at(i);
        const QString topic = msg.topic.trimmed();
        if (topic.isEmpty())
            continue;
        const QStringList parts = topic.split(QLatin1Char('/'), Qt::KeepEmptyParts);
        root.messageCount += 1;

        MqttTopicTreeNode *cursor = &root;
        QString accum;
        for (int p = 0; p < parts.size(); ++p) {
            const QString rawSeg = parts.at(p);
            const QString seg = rawSeg.isEmpty() ? QStringLiteral("/") : rawSeg;
            if (p == 0)
                accum = rawSeg;
            else
                accum += QLatin1Char('/') + rawSeg;

            int foundIdx = -1;
            for (int c = 0; c < cursor->children.size(); ++c) {
                if (cursor->children.at(c).segment == seg) {
                    foundIdx = c;
                    break;
                }
            }
            if (foundIdx < 0) {
                MqttTopicTreeNode child;
                child.segment = seg;
                child.fullTopic = accum;
                cursor->children.append(child);
                foundIdx = int(cursor->children.size()) - 1;
            }
            cursor = &cursor->children[foundIdx];
            cursor->messageCount += 1;
            if (p == parts.size() - 1) {
                cursor->hasDirectMessage = true;
                if (msg.timestampMs >= cursor->lastTimestampMs || cursor->lastTimestampMs == 0) {
                    cursor->lastPayload = msg.payload;
                    cursor->lastQos = msg.qos;
                    cursor->lastRetained = msg.retained;
                    cursor->lastTimestampMs = msg.timestampMs;
                }
            }
        }
    }

    sortTopicTree(root);
    return root;
}

QStringList listMqttTreeTopics(const MqttTopicTreeNode &root) {
    QStringList out;
    collectTopicPaths(root, out);
    return out;
}

MqValidatedCommand buildRabbitMqTopologyCommand(const RabbitMqTopologyRequest &req) {
    const QString vhost = req.vhost.trimmed().isEmpty() ? QStringLiteral("/") : req.vhost.trimmed();
    const QString resource = req.resource.trimmed().toLower();
    if (resource != QLatin1String("exchanges") && resource != QLatin1String("queues") &&
        resource != QLatin1String("bindings") && resource != QLatin1String("consumers")) {
        return makeErrMqCmd(trText(QStringLiteral("不支持的 RabbitMQ 拓扑资源类型：%1")).arg(req.resource));
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("resource"), resource);
    obj.insert(QStringLiteral("vhost"), vhost);
    if (!req.filterName.trimmed().isEmpty())
        obj.insert(QStringLiteral("name"), req.filterName.trimmed());

    const QByteArray path = QByteArray("/api/") + resource.toUtf8() + QByteArray("/") + encodePathPart(vhost);
    return makeValidMqCmd(obj, false, QStringLiteral("GET"), path);
}

MqValidatedCommand buildRabbitMqDlqReplayCommand(bool readOnly, const RabbitMqDlqReplaySpec &spec) {
    if (readOnly)
        return makeErrMqCmd(trText(QStringLiteral("当前为只读连接，禁止重放 RabbitMQ 死信队列消息。")));
    const QString dlq = spec.dlqName.trimmed();
    if (!isSafeResourceName(dlq))
        return makeErrMqCmd(trText(QStringLiteral("死信队列名称无效。")));
    const int boundedCount = qBound(1, spec.count, kMaxMqPublishBatch);
    const QString vhost = spec.vhost.trimmed().isEmpty() ? QStringLiteral("/") : spec.vhost.trimmed();
    const QString exchange = spec.targetExchange.trimmed().isEmpty() ? QStringLiteral("amq.default") : spec.targetExchange.trimmed();
    const QString routingKey = spec.targetRoutingKey.trimmed().isEmpty() ? dlq : spec.targetRoutingKey.trimmed();

    const QJsonObject obj{
        {QStringLiteral("operation"), QStringLiteral("dlq_replay")},
        {QStringLiteral("vhost"), vhost},
        {QStringLiteral("dlq"), dlq},
        {QStringLiteral("targetExchange"), exchange},
        {QStringLiteral("targetRoutingKey"), routingKey},
        {QStringLiteral("count"), boundedCount},
        {QStringLiteral("requeueOnError"), spec.requeueOnError}
    };
    const QJsonObject body{
        {QStringLiteral("count"), boundedCount},
        {QStringLiteral("ackmode"), QStringLiteral("ack_requeue_false")},
        {QStringLiteral("encoding"), QStringLiteral("auto")}
    };
    const QByteArray path = QByteArray("/api/queues/") + encodePathPart(vhost) +
        QByteArray("/") + encodePathPart(dlq) + QByteArray("/get");
    const QString warning = trText(QStringLiteral("重放将从死信队列 %1 取出最多 %2 条消息并重新投递到 %3 (%4)。"))
                                .arg(dlq).arg(boundedCount).arg(exchange, routingKey);
    return makeValidMqCmd(obj, true, QStringLiteral("POST"), path, body, warning);
}

MqValidatedCommand buildRocketMqDlqCommand(bool readOnly, const RocketMqDlqSpec &spec) {
    const QString group = spec.consumerGroup.trimmed();
    if (!isSafeResourceName(group, 127))
        return makeErrMqCmd(trText(QStringLiteral("消费组名称无效。")));
    const QString dlqTopic = group.startsWith(QLatin1String("%DLQ%")) ? group : (QStringLiteral("%DLQ%") + group);
    if (spec.replay && readOnly)
        return makeErrMqCmd(trText(QStringLiteral("当前为只读连接，禁止重放 RocketMQ 死信消息。")));

    const int boundedCount = qBound(1, spec.count, kMaxMqMessages);
    QJsonObject obj{
        {QStringLiteral("op"), spec.replay ? QStringLiteral("dlq_replay") : QStringLiteral("preview")},
        {QStringLiteral("topic"), dlqTopic},
        {QStringLiteral("group"), group},
        {QStringLiteral("count"), boundedCount}
    };
    if (!spec.broker.trimmed().isEmpty())
        obj.insert(QStringLiteral("broker"), spec.broker.trimmed());
    if (!spec.targetTopic.trimmed().isEmpty())
        obj.insert(QStringLiteral("targetTopic"), spec.targetTopic.trimmed());
    const QString warn = spec.replay
        ? trText(QStringLiteral("将从 %1 读取最多 %2 条死信消息并尝试重投至目标主题。")).arg(dlqTopic).arg(boundedCount)
        : QString();
    return makeValidMqCmd(obj, spec.replay, QString(), QByteArray(), QJsonObject(), warn);
}

MqValidatedCommand buildRocketMqTraceCommand(const RocketMqTraceSpec &spec) {
    const QString msgId = spec.msgId.trimmed();
    const QString key = spec.key.trimmed();
    if (msgId.isEmpty() && key.isEmpty())
        return makeErrMqCmd(trText(QStringLiteral("请输入 MsgId 或 Message Key 进行轨迹查询。")));
    const QString topic = spec.topic.trimmed();
    if (topic.isEmpty())
        return makeErrMqCmd(trText(QStringLiteral("请输入 Topic 名称。")));
    QJsonObject obj{
        {QStringLiteral("op"), QStringLiteral("trace")},
        {QStringLiteral("topic"), topic},
        {QStringLiteral("count"), qBound(1, spec.count, kMaxMqMessages)}
    };
    if (!msgId.isEmpty())
        obj.insert(QStringLiteral("msgId"), msgId);
    if (!key.isEmpty())
        obj.insert(QStringLiteral("key"), key);
    return makeValidMqCmd(obj, false);
}

MqValidatedCommand buildNatsStreamConfigCommand(bool readOnly, const NatsStreamConfigSpec &spec) {
    if (readOnly)
        return makeErrMqCmd(trText(QStringLiteral("当前为只读连接，禁止修改 NATS JetStream 配置。")));
    const QString stream = spec.stream.trimmed();
    static const QRegularExpression streamRe(QStringLiteral(R"(\A[A-Za-z0-9_-]{1,128}\z)"));
    if (!streamRe.match(stream).hasMatch())
        return makeErrMqCmd(trText(QStringLiteral("JetStream Stream 名称无效。")));

    if (spec.updateConsumer) {
        const QString consumer = spec.consumerName.trimmed();
        if (!streamRe.match(consumer).hasMatch())
            return makeErrMqCmd(trText(QStringLiteral("Consumer 名称无效。")));
        const QString ack = spec.ackPolicy.trimmed().toLower();
        if (ack != QLatin1String("explicit") && ack != QLatin1String("all") && ack != QLatin1String("none"))
            return makeErrMqCmd(trText(QStringLiteral("ack_policy 必须是 explicit / all / none。")));
        const QJsonObject cfg{
            {QStringLiteral("durable_name"), consumer},
            {QStringLiteral("ack_policy"), ack},
            {QStringLiteral("max_deliver"), spec.maxDeliver},
            {QStringLiteral("ack_wait"), qMax(1, spec.ackWaitSeconds) * 1000000000LL}
        };
        const QJsonObject cmd{
            {QStringLiteral("operation"), QStringLiteral("consumer_config")},
            {QStringLiteral("stream"), stream},
            {QStringLiteral("consumer"), consumer},
            {QStringLiteral("config"), cfg}
        };
        return makeValidMqCmd(cmd, true);
    }

    QStringList cleanedSubjects;
    for (int i = 0; i < spec.subjects.size(); ++i) {
        const QString s = spec.subjects.at(i).trimmed();
        if (!s.isEmpty())
            cleanedSubjects.append(s);
    }
    if (cleanedSubjects.isEmpty())
        cleanedSubjects.append(stream + QStringLiteral(".>"));

    const QString retention = spec.retention.trimmed().toLower();
    if (retention != QLatin1String("limits") && retention != QLatin1String("interest") &&
        retention != QLatin1String("workqueue")) {
        return makeErrMqCmd(trText(QStringLiteral("retention 必须是 limits / interest / workqueue。")));
    }
    const QString storage = spec.storage.trimmed().toLower();
    if (storage != QLatin1String("file") && storage != QLatin1String("memory"))
        return makeErrMqCmd(trText(QStringLiteral("storage 必须是 file / memory。")));
    const QString discard = spec.discard.trimmed().toLower();
    if (discard != QLatin1String("old") && discard != QLatin1String("new"))
        return makeErrMqCmd(trText(QStringLiteral("discard 必须是 old / new。")));

    QJsonArray subjArr;
    for (int i = 0; i < cleanedSubjects.size(); ++i)
        subjArr.append(cleanedSubjects.at(i));

    const QJsonObject cfg{
        {QStringLiteral("name"), stream},
        {QStringLiteral("subjects"), subjArr},
        {QStringLiteral("retention"), retention},
        {QStringLiteral("storage"), storage},
        {QStringLiteral("discard"), discard},
        {QStringLiteral("max_msgs"), spec.maxMsgs},
        {QStringLiteral("max_bytes"), spec.maxBytes},
        {QStringLiteral("max_age"), qMax<qint64>(0, spec.maxAgeSeconds) * 1000000000LL}
    };
    const QJsonObject cmd{
        {QStringLiteral("operation"), QStringLiteral("stream_config")},
        {QStringLiteral("stream"), stream},
        {QStringLiteral("config"), cfg}
    };
    return makeValidMqCmd(cmd, true);
}

bool isCloudMqKind(DatabaseKind kind) {
    return kind == DatabaseKind::Pulsar ||
           kind == DatabaseKind::Artemis ||
           kind == DatabaseKind::Sqs ||
           kind == DatabaseKind::ServiceBus ||
           kind == DatabaseKind::PubSub;
}

CloudMqCommandSpec buildCloudMqCommandSpec(bool readOnly, const CloudMqCommandRequest &req) {
    CloudMqCommandSpec out;
    const QString action = req.action.trimmed().toLower();
    const bool isWriteAction = (action == QLatin1String("publish") || action == QLatin1String("replay"));
    if (isWriteAction && readOnly) {
        out.error = trText(QStringLiteral("当前为只读连接，禁止执行写入或死信重放操作。"));
        return out;
    }

    const QString ns = req.namespaceOrProject.trimmed();
    const QString res = req.resource.trimmed();
    const QString sub = req.subscriptionOrGroup.trimmed();
    const int count = qBound(1, req.count, kMaxMqMessages);

    switch (req.kind) {
    case DatabaseKind::Pulsar: {
        out.protocolName = QStringLiteral("Apache Pulsar");
        const QString nsPath = ns.isEmpty() ? QStringLiteral("public/default") : ns;
        const QString topic = res.isEmpty() ? QStringLiteral("sample-topic") : res;
        if (action == QLatin1String("list")) {
            out.httpMethod = QStringLiteral("GET");
            out.httpPath = QByteArray("/admin/v2/persistent/") + nsPath.toUtf8();
            out.commandJson = QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("topics")},
                {QStringLiteral("namespace"), nsPath}
            };
            out.operationSummary = trText(QStringLiteral("列出 Pulsar 命名空间下的持久化 Topic"));
        } else if (action == QLatin1String("dlq") || action == QLatin1String("peek")) {
            const QString targetSub = sub.isEmpty() ? QStringLiteral("default-sub") : sub;
            const QString targetTopic = (action == QLatin1String("dlq") && !topic.endsWith(QLatin1String("-DLQ")))
                ? (topic + QStringLiteral("-DLQ")) : topic;
            out.httpMethod = QStringLiteral("GET");
            out.httpPath = QByteArray("/admin/v2/persistent/") + nsPath.toUtf8() +
                QByteArray("/") + encodePathPart(targetTopic) +
                QByteArray("/subscription/") + encodePathPart(targetSub) + QByteArray("/position/1");
            out.commandJson = QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("peek")},
                {QStringLiteral("namespace"), nsPath},
                {QStringLiteral("topic"), targetTopic},
                {QStringLiteral("subscription"), targetSub},
                {QStringLiteral("count"), count}
            };
            out.operationSummary = (action == QLatin1String("dlq"))
                ? trText(QStringLiteral("查看 Pulsar 死信 Topic 消息"))
                : trText(QStringLiteral("预览 Pulsar 订阅积压消息"));
        } else if (action == QLatin1String("inspect")) {
            out.httpMethod = QStringLiteral("GET");
            out.httpPath = QByteArray("/admin/v2/persistent/") + nsPath.toUtf8() +
                QByteArray("/") + encodePathPart(topic) + QByteArray("/stats");
            out.commandJson = QJsonObject{
                {QStringLiteral("operation"), QStringLiteral("stats")},
                {QStringLiteral("namespace"), nsPath},
                {QStringLiteral("topic"), topic}
            };
            out.operationSummary = trText(QStringLiteral("查看 Pulsar Topic 分区与订阅统计"));
        } else {
            out.writes = true;
            out.httpMethod = QStringLiteral("POST");
            out.httpPath = QByteArray("/admin/v2/persistent/") + nsPath.toUtf8() +
                QByteArray("/") + encodePathPart(topic);
            out.commandJson = QJsonObject{
                {QStringLiteral("operation"), action},
                {QStringLiteral("namespace"), nsPath},
                {QStringLiteral("topic"), topic},
                {QStringLiteral("payload"), req.payload}
            };
            out.operationSummary = (action == QLatin1String("replay"))
                ? trText(QStringLiteral("重放 Pulsar 死信消息"))
                : trText(QStringLiteral("向 Pulsar Topic 发送测试消息"));
        }
        break;
    }
    case DatabaseKind::Artemis: {
        out.protocolName = QStringLiteral("ActiveMQ Artemis");
        const QString addr = req.routingKeyOrAddress.trimmed().isEmpty() ? res : req.routingKeyOrAddress.trimmed();
        const QString queue = res.isEmpty() ? QStringLiteral("DLQ") : res;
        out.httpMethod = (action == QLatin1String("list") || action == QLatin1String("inspect"))
            ? QStringLiteral("GET") : QStringLiteral("POST");
        out.httpPath = QByteArray("/console/jolokia/read/org.apache.activemq.artemis:*");
        out.writes = isWriteAction;
        out.commandJson = QJsonObject{
            {QStringLiteral("operation"), action == QLatin1String("list") ? QStringLiteral("queues") : action},
            {QStringLiteral("address"), addr.isEmpty() ? queue : addr},
            {QStringLiteral("queue"), queue},
            {QStringLiteral("count"), count}
        };
        if (isWriteAction && !req.payload.isEmpty())
            out.commandJson.insert(QStringLiteral("body"), req.payload);
        out.operationSummary = trText(QStringLiteral("Artemis 地址/队列/死信 Jolokia 操作：%1")).arg(action);
        break;
    }
    case DatabaseKind::Sqs: {
        out.protocolName = QStringLiteral("Amazon SQS");
        const QString queue = res.isEmpty() ? QStringLiteral("my-queue") : res;
        out.httpMethod = QStringLiteral("POST");
        out.httpPath = QByteArray("/");
        out.writes = isWriteAction;
        QString sqsOp = QStringLiteral("ReceiveMessage");
        if (action == QLatin1String("list"))
            sqsOp = QStringLiteral("ListQueues");
        else if (action == QLatin1String("inspect"))
            sqsOp = QStringLiteral("GetQueueAttributes");
        else if (action == QLatin1String("publish"))
            sqsOp = QStringLiteral("SendMessage");
        else if (action == QLatin1String("replay"))
            sqsOp = QStringLiteral("StartMessageMoveTask");
        out.commandJson = QJsonObject{
            {QStringLiteral("operation"), sqsOp},
            {QStringLiteral("queue"), queue},
            {QStringLiteral("maxNumberOfMessages"), qBound(1, count, 10)}
        };
        if (isWriteAction && !req.payload.isEmpty())
            out.commandJson.insert(QStringLiteral("messageBody"), req.payload);
        out.operationSummary = trText(QStringLiteral("SQS 队列操作：%1")).arg(sqsOp);
        break;
    }
    case DatabaseKind::ServiceBus: {
        out.protocolName = QStringLiteral("Azure Service Bus");
        const QString entity = res.isEmpty() ? QStringLiteral("orders") : res;
        const QString subPath = (action == QLatin1String("dlq"))
            ? (entity + (sub.isEmpty() ? QStringLiteral("/$deadletterqueue") : (QStringLiteral("/Subscriptions/") + sub + QStringLiteral("/$deadletterqueue"))))
            : (sub.isEmpty() ? entity : (entity + QStringLiteral("/Subscriptions/") + sub));
        out.httpMethod = isWriteAction ? QStringLiteral("POST") : QStringLiteral("GET");
        out.httpPath = QByteArray("/") + subPath.toUtf8() + QByteArray("/messages");
        out.writes = isWriteAction;
        out.commandJson = QJsonObject{
            {QStringLiteral("operation"), action},
            {QStringLiteral("entity"), entity},
            {QStringLiteral("subscription"), sub},
            {QStringLiteral("deadLetter"), action == QLatin1String("dlq") || action == QLatin1String("replay")},
            {QStringLiteral("count"), count}
        };
        if (isWriteAction && !req.payload.isEmpty())
            out.commandJson.insert(QStringLiteral("body"), req.payload);
        out.operationSummary = trText(QStringLiteral("Azure Service Bus 实体管理：%1")).arg(subPath);
        break;
    }
    case DatabaseKind::PubSub: {
        out.protocolName = QStringLiteral("Google Cloud Pub/Sub");
        const QString project = ns.isEmpty() ? QStringLiteral("my-project") : ns;
        const QString target = res.isEmpty() ? QStringLiteral("my-topic") : res;
        const QString targetSub = sub.isEmpty() ? (target + QStringLiteral("-sub")) : sub;
        out.httpMethod = (action == QLatin1String("list") || action == QLatin1String("inspect"))
            ? QStringLiteral("GET") : QStringLiteral("POST");
        out.httpPath = QByteArray("/v1/projects/") + encodePathPart(project) +
            ((action == QLatin1String("publish") || action == QLatin1String("list"))
                 ? (QByteArray("/topics/") + encodePathPart(target))
                 : (QByteArray("/subscriptions/") + encodePathPart(targetSub) + QByteArray(":pull")));
        out.writes = isWriteAction;
        out.commandJson = QJsonObject{
            {QStringLiteral("operation"), action},
            {QStringLiteral("project"), project},
            {QStringLiteral("topic"), target},
            {QStringLiteral("subscription"), targetSub},
            {QStringLiteral("maxMessages"), count}
        };
        if (isWriteAction && !req.payload.isEmpty())
            out.commandJson.insert(QStringLiteral("data"), req.payload);
        out.operationSummary = trText(QStringLiteral("Google Pub/Sub 操作：%1")).arg(action);
        break;
    }
    default:
        out.error = trText(QStringLiteral("不支持的云消息队列类型。"));
        return out;
    }

    out.valid = true;
    out.commandText = QString::fromUtf8(QJsonDocument(out.commandJson).toJson(QJsonDocument::Indented));
    return out;
}

} // namespace quesail
