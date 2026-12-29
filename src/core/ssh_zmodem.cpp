// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ssh_zmodem.hpp"

#include "quesail/i18n.hpp"

#include <QFileInfo>
#include <algorithm>

namespace quesail {
namespace {

constexpr std::uint8_t kZPad = '*';  // 0x2A
constexpr std::uint8_t kZDle = 0x18; // CAN
constexpr std::uint8_t kZBin = 'A';
constexpr std::uint8_t kZHex = 'B';
constexpr std::uint8_t kZBin32 = 'C';
constexpr std::uint8_t kXon = 0x11;
constexpr std::uint8_t kXoff = 0x13;
constexpr std::uint8_t kDle = 0x10;
constexpr std::uint8_t kCr = 0x0D;
constexpr std::uint8_t kBs = 0x08;

constexpr std::uint8_t kZCrce = 'h';
constexpr std::uint8_t kZCrcg = 'i';
constexpr std::uint8_t kZCrcq = 'j';
constexpr std::uint8_t kZCrcw = 'k';
constexpr std::uint8_t kZRub0 = 'l';
constexpr std::uint8_t kZRub1 = 'm';

constexpr std::uint8_t kCanFdx = 0x01;
constexpr std::uint8_t kCanOvio = 0x02;
constexpr std::uint8_t kCanFc32 = 0x20;

constexpr int kMaxRxBufferBytes = 4 * 1024 * 1024;

bool needsZdleEscape(std::uint8_t b) {
    return b == kZDle ||
           b == kDle || b == (kDle | 0x80u) ||
           b == kXon || b == (kXon | 0x80u) ||
           b == kXoff || b == (kXoff | 0x80u) ||
           b == kCr || b == (kCr | 0x80u);
}

void appendZdleByte(QByteArray &out, std::uint8_t b) {
    if (needsZdleEscape(b)) {
        out.append(char(kZDle));
        out.append(char(b ^ 0x40u));
    } else {
        out.append(char(b));
    }
}

void appendHexByte(QByteArray &out, std::uint8_t b) {
    static const char kHex[] = "0123456789abcdef";
    out.append(kHex[(b >> 4) & 0x0Fu]);
    out.append(kHex[b & 0x0Fu]);
}

int hexNibble(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F')
        return 10 + (c - 'A');
    return -1;
}

bool readHexByte(const QByteArray &buf, int offset, std::uint8_t &out) {
    if (offset < 0 || offset + 1 >= int(buf.size()))
        return false;
    const int hi = hexNibble(buf.at(offset));
    const int lo = hexNibble(buf.at(offset + 1));
    if (hi < 0 || lo < 0)
        return false;
    out = static_cast<std::uint8_t>((hi << 4) | lo);
    return true;
}

bool readZdleByte(const QByteArray &buf, int &pos, std::uint8_t &out, bool *isFrameEnd = nullptr) {
    if (isFrameEnd)
        *isFrameEnd = false;
    if (pos >= int(buf.size()))
        return false;
    const std::uint8_t b = static_cast<std::uint8_t>(buf.at(pos));
    if (b != kZDle) {
        out = b;
        ++pos;
        return true;
    }
    if (pos + 1 >= int(buf.size()))
        return false;
    const std::uint8_t next = static_cast<std::uint8_t>(buf.at(pos + 1));
    if (next == kZCrce || next == kZCrcg || next == kZCrcq || next == kZCrcw) {
        out = next;
        pos += 2;
        if (isFrameEnd)
            *isFrameEnd = true;
        return true;
    }
    if (next == kZRub0) {
        out = 0x7Fu;
        pos += 2;
        return true;
    }
    if (next == kZRub1) {
        out = 0xFFu;
        pos += 2;
        return true;
    }
    out = static_cast<std::uint8_t>(next ^ 0x40u);
    pos += 2;
    return true;
}

std::uint16_t crc16Update(std::uint16_t crc, std::uint8_t byte) {
    crc ^= static_cast<std::uint16_t>(byte) << 8;
    for (int i = 0; i < 8; ++i) {
        if (crc & 0x8000u)
            crc = static_cast<std::uint16_t>((crc << 1) ^ 0x1021u);
        else
            crc = static_cast<std::uint16_t>(crc << 1);
    }
    return crc;
}

std::uint32_t crc32Update(std::uint32_t crc, std::uint8_t byte) {
    crc ^= byte;
    for (int i = 0; i < 8; ++i) {
        if (crc & 1u)
            crc = (crc >> 1) ^ 0xEDB88320u;
        else
            crc >>= 1;
    }
    return crc;
}

QByteArray serializeHeaderBytes(const ZmodemHeader &h) {
    QByteArray raw;
    raw.reserve(5);
    raw.append(char(static_cast<std::uint8_t>(h.type)));
    raw.append(char(h.p0));
    raw.append(char(h.p1));
    raw.append(char(h.p2));
    raw.append(char(h.p3));
    return raw;
}

} // namespace

std::uint16_t zmodemCrc16(const QByteArray &data) {
    std::uint16_t crc = 0;
    for (int i = 0; i < int(data.size()); ++i)
        crc = crc16Update(crc, static_cast<std::uint8_t>(data.at(i)));
    return crc;
}

std::uint32_t zmodemCrc32(const QByteArray &data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < int(data.size()); ++i)
        crc = crc32Update(crc, static_cast<std::uint8_t>(data.at(i)));
    return ~crc;
}

QByteArray zmodemEncodeZdle(const QByteArray &raw) {
    QByteArray out;
    out.reserve(int(raw.size()) + 16);
    for (int i = 0; i < int(raw.size()); ++i)
        appendZdleByte(out, static_cast<std::uint8_t>(raw.at(i)));
    return out;
}

QByteArray zmodemEncodeHeader(const ZmodemHeader &header) {
    const QByteArray body = serializeHeaderBytes(header);
    QByteArray out;
    if (header.format == ZmodemHeaderFormat::Hex) {
        const std::uint16_t crc = zmodemCrc16(body);
        out.append(char(kZPad));
        out.append(char(kZPad));
        out.append(char(kZDle));
        out.append(char(kZHex));
        for (int i = 0; i < int(body.size()); ++i)
            appendHexByte(out, static_cast<std::uint8_t>(body.at(i)));
        appendHexByte(out, static_cast<std::uint8_t>((crc >> 8) & 0xFFu));
        appendHexByte(out, static_cast<std::uint8_t>(crc & 0xFFu));
        out.append('\r');
        out.append('\n');
        if (header.type != ZmodemFrameType::ZACK && header.type != ZmodemFrameType::ZFIN)
            out.append(char(kXon));
        return out;
    }

    out.append(char(kZPad));
    out.append(char(kZDle));
    if (header.format == ZmodemHeaderFormat::Bin32) {
        out.append(char(kZBin32));
        out.append(zmodemEncodeZdle(body));
        const std::uint32_t crc = zmodemCrc32(body);
        for (int i = 0; i < 4; ++i)
            appendZdleByte(out, static_cast<std::uint8_t>((crc >> (i * 8)) & 0xFFu));
    } else {
        out.append(char(kZBin));
        out.append(zmodemEncodeZdle(body));
        const std::uint16_t crc = zmodemCrc16(body);
        appendZdleByte(out, static_cast<std::uint8_t>((crc >> 8) & 0xFFu));
        appendZdleByte(out, static_cast<std::uint8_t>(crc & 0xFFu));
    }
    return out;
}

QByteArray zmodemEncodeSubpacket(const QByteArray &payload, std::uint8_t frameEnd, bool useCrc32) {
    QByteArray out = zmodemEncodeZdle(payload);
    out.append(char(kZDle));
    out.append(char(frameEnd));

    QByteArray crcInput = payload;
    crcInput.append(char(frameEnd));

    if (useCrc32) {
        const std::uint32_t crc = zmodemCrc32(crcInput);
        for (int i = 0; i < 4; ++i)
            appendZdleByte(out, static_cast<std::uint8_t>((crc >> (i * 8)) & 0xFFu));
    } else {
        const std::uint16_t crc = zmodemCrc16(crcInput);
        appendZdleByte(out, static_cast<std::uint8_t>((crc >> 8) & 0xFFu));
        appendZdleByte(out, static_cast<std::uint8_t>(crc & 0xFFu));
    }
    return out;
}

QByteArray zmodemAbortSequence() {
    QByteArray seq;
    seq.append(QByteArray(8, char(kZDle)));
    seq.append(QByteArray(10, char(kBs)));
    seq.append('\0');
    return seq;
}

ZmodemTrigger detectZmodemTrigger(const QByteArray &bytes) {
    if (bytes.contains(QByteArrayLiteral("\x18\x18\x18\x18\x18")))
        return ZmodemTrigger::Abort;
    if (bytes.contains(QByteArrayLiteral("**\x18" "B00")))
        return ZmodemTrigger::ReceiveFromRemote;
    if (bytes.contains(QByteArrayLiteral("**\x18" "B01")))
        return ZmodemTrigger::SendToRemote;
    return ZmodemTrigger::None;
}

SshZmodemSession::SshZmodemSession(qint64 maxFileBytes)
    : maxFileBytes_(maxFileBytes > 0 ? maxFileBytes : kDefaultMaxFileBytes) {}

void SshZmodemSession::reset() {
    role_ = ZmodemRole::Idle;
    state_ = ZmodemState::Idle;
    rxBuffer_.clear();
    consecutiveCans_ = 0;
    fileName_.clear();
    expectedSize_ = -1;
    transferredBytes_ = 0;
    sendPayload_.clear();
    sentFileHeader_ = false;
    sentFileData_ = false;
    receivedZFin_ = false;
    activeDataCrc32_ = false;
    lastError_.clear();
}

void SshZmodemSession::startReceive() {
    reset();
    role_ = ZmodemRole::Receiver;
    state_ = ZmodemState::WaitingForHeader;
    sendZrInit();
}

bool SshZmodemSession::startSend(const QString &fileName, const QByteArray &payload) {
    reset();
    if (qint64(payload.size()) > maxFileBytes_) {
        fail(quesail::trText(QStringLiteral("文件超出 ZMODEM 允许的大小上限 (%1 字节)")).arg(maxFileBytes_));
        return false;
    }
    role_ = ZmodemRole::Sender;
    state_ = ZmodemState::WaitingForHeader;
    const QString base = QFileInfo(fileName).fileName();
    fileName_ = base.isEmpty() ? QStringLiteral("transfer.bin") : base;
    sendPayload_ = payload;
    expectedSize_ = qint64(payload.size());
    transferredBytes_ = 0;
    return true;
}

void SshZmodemSession::emitHeader(const ZmodemHeader &header) {
    if (sendBytes)
        sendBytes(zmodemEncodeHeader(header));
}

void SshZmodemSession::sendZrInit() {
    ZmodemHeader h;
    h.type = ZmodemFrameType::ZRINIT;
    h.format = ZmodemHeaderFormat::Hex;
    h.p0 = 0;
    h.p1 = 0;
    h.p2 = 0;
    h.p3 = static_cast<std::uint8_t>(kCanFdx | kCanOvio | (useCrc32_ ? kCanFc32 : 0));
    emitHeader(h);
}

void SshZmodemSession::sendZrPos(std::uint32_t pos) {
    emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZRPOS, pos, ZmodemHeaderFormat::Hex));
}

void SshZmodemSession::sendZFileAndMaybeWait() {
    sentFileHeader_ = true;
    ZmodemHeader h;
    h.type = ZmodemFrameType::ZFILE;
    h.format = useCrc32_ ? ZmodemHeaderFormat::Bin32 : ZmodemHeaderFormat::Bin16;
    emitHeader(h);

    QByteArray meta = fileName_.toUtf8();
    meta.append('\0');
    meta.append(QByteArray::number(qint64(sendPayload_.size())));
    meta.append(QByteArrayLiteral(" 0 0 0 1 "));
    meta.append(QByteArray::number(qint64(sendPayload_.size())));
    meta.append('\0');

    if (sendBytes)
        sendBytes(zmodemEncodeSubpacket(meta, kZCrcw, useCrc32_));
}

void SshZmodemSession::sendZDataFromOffset(std::uint32_t offset) {
    const qint64 total = qint64(sendPayload_.size());
    qint64 pos = qBound<qint64>(0, qint64(offset), total);

    const ZmodemHeaderFormat fmt = useCrc32_ ? ZmodemHeaderFormat::Bin32 : ZmodemHeaderFormat::Bin16;
    emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZDATA, static_cast<std::uint32_t>(pos), fmt));

    if (pos == total) {
        if (sendBytes)
            sendBytes(zmodemEncodeSubpacket(QByteArray(), kZCrce, useCrc32_));
    } else {
        while (pos < total && !isFinished()) {
            const int chunkLen = int(qMin<qint64>(kDefaultChunkBytes, total - pos));
            const QByteArray chunk = sendPayload_.mid(int(pos), chunkLen);
            const bool isLast = (pos + chunkLen >= total);
            const std::uint8_t frameEnd = isLast ? kZCrce : kZCrcg;
            pos += chunkLen;
            if (isLast)
                sentFileData_ = true;
            if (sendBytes)
                sendBytes(zmodemEncodeSubpacket(chunk, frameEnd, useCrc32_));
            transferredBytes_ = pos;
            if (onProgress)
                onProgress(transferredBytes_, total);
        }
    }

    sentFileData_ = true;
    emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZEOF, static_cast<std::uint32_t>(total), fmt));
}

void SshZmodemSession::abort() {
    if (isFinished())
        return;
    state_ = ZmodemState::Aborted;
    lastError_ = QStringLiteral("ZMODEM 传输已取消");
    if (sendBytes)
        sendBytes(zmodemAbortSequence());
    if (onError)
        onError(lastError_);
}

void SshZmodemSession::fail(const QString &reason) {
    state_ = ZmodemState::Failed;
    lastError_ = reason;
    if (sendBytes)
        sendBytes(zmodemAbortSequence());
    if (onError)
        onError(reason);
}

bool SshZmodemSession::detectCanAbort(const QByteArray &chunk) {
    for (int i = 0; i < int(chunk.size()); ++i) {
        if (static_cast<std::uint8_t>(chunk.at(i)) == kZDle) {
            ++consecutiveCans_;
            if (consecutiveCans_ >= 5) {
                state_ = ZmodemState::Aborted;
                lastError_ = QStringLiteral("远端已取消 ZMODEM 传输");
                if (onError)
                    onError(lastError_);
                return true;
            }
        } else {
            consecutiveCans_ = 0;
        }
    }
    return false;
}

bool SshZmodemSession::parseFileMeta(const QByteArray &subpacket, QString &outName, qint64 &outSize) {
    const int nul = subpacket.indexOf('\0');
    if (nul < 0)
        return false;
    const QString rawName = QString::fromUtf8(subpacket.left(nul)).trimmed();
    outName = QFileInfo(rawName).fileName();
    if (outName.isEmpty())
        outName = QStringLiteral("download.bin");
    outSize = -1;
    const QByteArray rest = subpacket.mid(nul + 1);
    const int endMeta = rest.indexOf('\0');
    const QByteArray info = (endMeta >= 0 ? rest.left(endMeta) : rest).trimmed();
    if (!info.isEmpty()) {
        const QList<QByteArray> parts = info.split(' ');
        if (!parts.isEmpty()) {
            bool ok = false;
            const qint64 parsed = parts.at(0).toLongLong(&ok);
            if (ok && parsed >= 0)
                outSize = parsed;
        }
    }
    return true;
}

bool SshZmodemSession::tryParseHeader(ZmodemHeader &outHeader) {
    while (!rxBuffer_.isEmpty()) {
        const int padIdx = rxBuffer_.indexOf(char(kZPad));
        if (padIdx < 0) {
            rxBuffer_.clear();
            return false;
        }
        if (padIdx > 0)
            rxBuffer_.remove(0, padIdx);

        int idx = 0;
        while (idx < int(rxBuffer_.size()) && static_cast<std::uint8_t>(rxBuffer_.at(idx)) == kZPad)
            ++idx;
        if (idx >= int(rxBuffer_.size()))
            return false;
        if (static_cast<std::uint8_t>(rxBuffer_.at(idx)) != kZDle) {
            rxBuffer_.remove(0, idx);
            continue;
        }
        ++idx;
        if (idx >= int(rxBuffer_.size()))
            return false;

        const std::uint8_t kind = static_cast<std::uint8_t>(rxBuffer_.at(idx));
        ++idx;

        if (kind == kZHex) {
            if (idx + 14 > int(rxBuffer_.size()))
                return false;
            QByteArray raw(5, '\0');
            bool ok = true;
            for (int i = 0; i < 5; ++i) {
                std::uint8_t b = 0;
                if (!readHexByte(rxBuffer_, idx + i * 2, b)) {
                    ok = false;
                    break;
                }
                raw[i] = char(b);
            }
            std::uint8_t crcHi = 0, crcLo = 0;
            if (ok)
                ok = readHexByte(rxBuffer_, idx + 10, crcHi) && readHexByte(rxBuffer_, idx + 12, crcLo);
            if (!ok) {
                rxBuffer_.remove(0, idx);
                continue;
            }
            const std::uint16_t rxCrc = static_cast<std::uint16_t>((std::uint16_t(crcHi) << 8) | crcLo);
            const std::uint16_t calcCrc = zmodemCrc16(raw);
            if (rxCrc != calcCrc) {
                rxBuffer_.remove(0, idx + 14);
                emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZNAK, 0, ZmodemHeaderFormat::Hex));
                continue;
            }
            int consume = idx + 14;
            while (consume < int(rxBuffer_.size()) &&
                   (rxBuffer_.at(consume) == '\r' || rxBuffer_.at(consume) == '\n' ||
                    static_cast<std::uint8_t>(rxBuffer_.at(consume)) == kXon)) {
                ++consume;
            }
            rxBuffer_.remove(0, consume);

            outHeader.format = ZmodemHeaderFormat::Hex;
            outHeader.type = static_cast<ZmodemFrameType>(static_cast<std::uint8_t>(raw.at(0)));
            outHeader.p0 = static_cast<std::uint8_t>(raw.at(1));
            outHeader.p1 = static_cast<std::uint8_t>(raw.at(2));
            outHeader.p2 = static_cast<std::uint8_t>(raw.at(3));
            outHeader.p3 = static_cast<std::uint8_t>(raw.at(4));
            return true;
        }

        if (kind == kZBin || kind == kZBin32) {
            const bool is32 = (kind == kZBin32);
            int pos = idx;
            QByteArray raw;
            raw.reserve(5);
            for (int i = 0; i < 5; ++i) {
                std::uint8_t b = 0;
                if (!readZdleByte(rxBuffer_, pos, b))
                    return false;
                raw.append(char(b));
            }
            const int crcLen = is32 ? 4 : 2;
            QByteArray crcBytes;
            crcBytes.reserve(crcLen);
            for (int i = 0; i < crcLen; ++i) {
                std::uint8_t b = 0;
                if (!readZdleByte(rxBuffer_, pos, b))
                    return false;
                crcBytes.append(char(b));
            }
            rxBuffer_.remove(0, pos);

            bool crcOk = false;
            if (is32) {
                const std::uint32_t rxCrc =
                    std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(0))) |
                    (std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(1))) << 8) |
                    (std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(2))) << 16) |
                    (std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(3))) << 24);
                crcOk = (rxCrc == zmodemCrc32(raw));
            } else {
                const std::uint16_t rxCrc = static_cast<std::uint16_t>(
                    (std::uint16_t(static_cast<std::uint8_t>(crcBytes.at(0))) << 8) |
                    std::uint16_t(static_cast<std::uint8_t>(crcBytes.at(1))));
                crcOk = (rxCrc == zmodemCrc16(raw));
            }
            if (!crcOk) {
                emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZNAK, 0, ZmodemHeaderFormat::Hex));
                continue;
            }
            outHeader.format = is32 ? ZmodemHeaderFormat::Bin32 : ZmodemHeaderFormat::Bin16;
            outHeader.type = static_cast<ZmodemFrameType>(static_cast<std::uint8_t>(raw.at(0)));
            outHeader.p0 = static_cast<std::uint8_t>(raw.at(1));
            outHeader.p1 = static_cast<std::uint8_t>(raw.at(2));
            outHeader.p2 = static_cast<std::uint8_t>(raw.at(3));
            outHeader.p3 = static_cast<std::uint8_t>(raw.at(4));
            return true;
        }

        // Not a recognized header indicator; advance past prefix and keep scanning.
        rxBuffer_.remove(0, idx);
    }
    return false;
}

bool SshZmodemSession::tryParseSubpacket(bool useCrc32,
                                         QByteArray &outPayload,
                                         std::uint8_t &outFrameEnd,
                                         bool &outCrcOk) {
    outPayload.clear();
    outFrameEnd = 0;
    outCrcOk = false;

    int pos = 0;
    bool gotFrameEnd = false;
    while (pos < int(rxBuffer_.size())) {
        std::uint8_t b = 0;
        bool isFrameEnd = false;
        if (!readZdleByte(rxBuffer_, pos, b, &isFrameEnd))
            return false;
        if (isFrameEnd) {
            outFrameEnd = b;
            gotFrameEnd = true;
            break;
        }
        outPayload.append(char(b));
    }
    if (!gotFrameEnd)
        return false;

    const int crcLen = useCrc32 ? 4 : 2;
    QByteArray crcBytes;
    crcBytes.reserve(crcLen);
    for (int i = 0; i < crcLen; ++i) {
        std::uint8_t b = 0;
        if (!readZdleByte(rxBuffer_, pos, b))
            return false;
        crcBytes.append(char(b));
    }
    rxBuffer_.remove(0, pos);

    QByteArray crcInput = outPayload;
    crcInput.append(char(outFrameEnd));
    if (useCrc32) {
        const std::uint32_t rxCrc =
            std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(0))) |
            (std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(1))) << 8) |
            (std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(2))) << 16) |
            (std::uint32_t(static_cast<std::uint8_t>(crcBytes.at(3))) << 24);
        outCrcOk = (rxCrc == zmodemCrc32(crcInput));
    } else {
        const std::uint16_t rxCrc = static_cast<std::uint16_t>(
            (std::uint16_t(static_cast<std::uint8_t>(crcBytes.at(0))) << 8) |
            std::uint16_t(static_cast<std::uint8_t>(crcBytes.at(1))));
        outCrcOk = (rxCrc == zmodemCrc16(crcInput));
    }
    return true;
}

void SshZmodemSession::feed(const QByteArray &bytes) {
    if (bytes.isEmpty() || isFinished())
        return;

    if (detectCanAbort(bytes))
        return;

    if (rxBuffer_.size() + bytes.size() > kMaxRxBufferBytes) {
        fail(QStringLiteral("ZMODEM 接收缓冲区溢出"));
        return;
    }
    rxBuffer_.append(bytes);

    while (!isFinished() && !rxBuffer_.isEmpty()) {
        if (state_ == ZmodemState::WaitingForOverAndOut) {
            const int ooIdx = rxBuffer_.indexOf(QByteArrayLiteral("OO"));
            if (ooIdx >= 0) {
                rxBuffer_.remove(0, ooIdx + 2);
                state_ = ZmodemState::Completed;
                if (onCompleted)
                    onCompleted();
            }
            return;
        }

        if (state_ == ZmodemState::WaitingForFileData) {
            QByteArray meta;
            std::uint8_t frameEnd = 0;
            bool crcOk = false;
            if (!tryParseSubpacket(activeDataCrc32_, meta, frameEnd, crcOk))
                return;
            if (!crcOk) {
                state_ = ZmodemState::WaitingForHeader;
                sendZrInit();
                continue;
            }
            QString name;
            qint64 size = -1;
            if (!parseFileMeta(meta, name, size)) {
                fail(QStringLiteral("ZMODEM 文件头格式无效"));
                return;
            }
            if (size > maxFileBytes_) {
                fail(quesail::trText(QStringLiteral("远端文件超出大小上限 (%1 字节)")).arg(maxFileBytes_));
                return;
            }
            fileName_ = name;
            expectedSize_ = size;
            transferredBytes_ = 0;
            if (onFileStarted)
                onFileStarted(fileName_, expectedSize_);
            state_ = ZmodemState::WaitingForHeader;
            sendZrPos(0);
            continue;
        }

        if (state_ == ZmodemState::WaitingForDataSubpacket) {
            QByteArray chunk;
            std::uint8_t frameEnd = 0;
            bool crcOk = false;
            if (!tryParseSubpacket(activeDataCrc32_, chunk, frameEnd, crcOk))
                return;
            if (!crcOk) {
                state_ = ZmodemState::WaitingForHeader;
                sendZrPos(static_cast<std::uint32_t>(transferredBytes_));
                continue;
            }
            if (transferredBytes_ + qint64(chunk.size()) > maxFileBytes_) {
                fail(quesail::trText(QStringLiteral("接收数据超出大小上限 (%1 字节)")).arg(maxFileBytes_));
                return;
            }
            if (!chunk.isEmpty()) {
                if (onFileChunk && !onFileChunk(chunk)) {
                    fail(QStringLiteral("写入 ZMODEM 文件数据失败"));
                    return;
                }
                transferredBytes_ += qint64(chunk.size());
                if (onProgress)
                    onProgress(transferredBytes_, expectedSize_);
            }
            if (frameEnd == kZCrcq || frameEnd == kZCrcw) {
                emitHeader(ZmodemHeader::withPosition(
                    ZmodemFrameType::ZACK, static_cast<std::uint32_t>(transferredBytes_),
                    ZmodemHeaderFormat::Hex));
            }
            if (frameEnd == kZCrce || frameEnd == kZCrcw) {
                state_ = ZmodemState::WaitingForHeader;
            }
            continue;
        }

        ZmodemHeader header;
        if (!tryParseHeader(header))
            return;
        handleHeader(header);
    }
}

void SshZmodemSession::handleHeader(const ZmodemHeader &header) {
    if (header.type == ZmodemFrameType::ZABORT || header.type == ZmodemFrameType::ZCAN) {
        state_ = ZmodemState::Aborted;
        lastError_ = QStringLiteral("远端已中止 ZMODEM 传输");
        if (onError)
            onError(lastError_);
        return;
    }

    if (role_ == ZmodemRole::Receiver)
        handleReceiverHeader(header);
    else if (role_ == ZmodemRole::Sender)
        handleSenderHeader(header);
}

void SshZmodemSession::handleReceiverHeader(const ZmodemHeader &header) {
    switch (header.type) {
    case ZmodemFrameType::ZRQINIT:
        sendZrInit();
        break;
    case ZmodemFrameType::ZFILE:
        activeDataCrc32_ = (header.format == ZmodemHeaderFormat::Bin32);
        state_ = ZmodemState::WaitingForFileData;
        break;
    case ZmodemFrameType::ZDATA: {
        activeDataCrc32_ = (header.format == ZmodemHeaderFormat::Bin32);
        const std::uint32_t offset = header.position();
        if (qint64(offset) != transferredBytes_) {
            state_ = ZmodemState::WaitingForHeader;
            sendZrPos(static_cast<std::uint32_t>(transferredBytes_));
        } else {
            state_ = ZmodemState::WaitingForDataSubpacket;
        }
        break;
    }
    case ZmodemFrameType::ZEOF: {
        const std::uint32_t offset = header.position();
        if (qint64(offset) != transferredBytes_) {
            state_ = ZmodemState::WaitingForHeader;
            sendZrPos(static_cast<std::uint32_t>(transferredBytes_));
            break;
        }
        if (onFileFinished)
            onFileFinished(fileName_, transferredBytes_);
        state_ = ZmodemState::WaitingForHeader;
        sendZrInit();
        break;
    }
    case ZmodemFrameType::ZFIN:
        receivedZFin_ = true;
        state_ = ZmodemState::Completed;
        emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZFIN, 0, ZmodemHeaderFormat::Hex));
        if (onCompleted)
            onCompleted();
        break;
    default:
        break;
    }
}

void SshZmodemSession::handleSenderHeader(const ZmodemHeader &header) {
    switch (header.type) {
    case ZmodemFrameType::ZRINIT:
        if (!sentFileHeader_) {
            useCrc32_ = useCrc32_ && ((header.p3 & kCanFc32) != 0);
            sendZFileAndMaybeWait();
        } else if (sentFileData_) {
            emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZFIN, 0, ZmodemHeaderFormat::Hex));
        }
        break;
    case ZmodemFrameType::ZRPOS:
        sendZDataFromOffset(header.position());
        break;
    case ZmodemFrameType::ZACK:
        break;
    case ZmodemFrameType::ZSKIP:
        sentFileData_ = true;
        emitHeader(ZmodemHeader::withPosition(ZmodemFrameType::ZFIN, 0, ZmodemHeaderFormat::Hex));
        break;
    case ZmodemFrameType::ZFIN:
        state_ = ZmodemState::Completed;
        if (sendBytes)
            sendBytes(QByteArrayLiteral("OO"));
        if (onCompleted)
            onCompleted();
        break;
    case ZmodemFrameType::ZNAK:
        if (!sentFileHeader_)
            sendZFileAndMaybeWait();
        else if (!sentFileData_)
            sendZDataFromOffset(static_cast<std::uint32_t>(transferredBytes_));
        break;
    default:
        break;
    }
}

} // namespace quesail
