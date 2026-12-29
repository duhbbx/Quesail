// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <cstdint>
#include <functional>

namespace quesail {

enum class ZmodemTrigger {
    None,
    ReceiveFromRemote, // remote sz -> ZRQINIT (**\x18B00)
    SendToRemote,      // remote rz -> ZRINIT (**\x18B01)
    Abort,             // 5x CAN (0x18)
};

enum class ZmodemRole {
    Idle,
    Receiver,
    Sender,
};

enum class ZmodemState {
    Idle,
    WaitingForHeader,
    WaitingForFileData,
    WaitingForDataSubpacket,
    WaitingForOverAndOut,
    Completed,
    Aborted,
    Failed,
};

enum class ZmodemFrameType : std::uint8_t {
    ZRQINIT = 0,
    ZRINIT = 1,
    ZSINIT = 2,
    ZACK = 3,
    ZFILE = 4,
    ZSKIP = 5,
    ZNAK = 6,
    ZABORT = 7,
    ZFIN = 8,
    ZRPOS = 9,
    ZDATA = 10,
    ZEOF = 11,
    ZFERR = 12,
    ZCRC = 13,
    ZCHALLENGE = 14,
    ZCOMPL = 15,
    ZCAN = 16,
    ZFREECNT = 17,
    ZCOMMAND = 18,
    ZSTDERR = 19,
};

enum class ZmodemHeaderFormat : std::uint8_t {
    Hex = 0,
    Bin16 = 1,
    Bin32 = 2,
};

struct ZmodemHeader {
    ZmodemFrameType type = ZmodemFrameType::ZRQINIT;
    ZmodemHeaderFormat format = ZmodemHeaderFormat::Hex;
    std::uint8_t p0 = 0;
    std::uint8_t p1 = 0;
    std::uint8_t p2 = 0;
    std::uint8_t p3 = 0;

    std::uint32_t position() const {
        return std::uint32_t(p0) |
               (std::uint32_t(p1) << 8) |
               (std::uint32_t(p2) << 16) |
               (std::uint32_t(p3) << 24);
    }

    static ZmodemHeader withPosition(ZmodemFrameType t, std::uint32_t pos,
                                     ZmodemHeaderFormat fmt = ZmodemHeaderFormat::Hex) {
        ZmodemHeader h;
        h.type = t;
        h.format = fmt;
        h.p0 = static_cast<std::uint8_t>(pos & 0xFFu);
        h.p1 = static_cast<std::uint8_t>((pos >> 8) & 0xFFu);
        h.p2 = static_cast<std::uint8_t>((pos >> 16) & 0xFFu);
        h.p3 = static_cast<std::uint8_t>((pos >> 24) & 0xFFu);
        return h;
    }
};

std::uint16_t zmodemCrc16(const QByteArray &data);
std::uint32_t zmodemCrc32(const QByteArray &data);
QByteArray zmodemEncodeZdle(const QByteArray &raw);
QByteArray zmodemEncodeHeader(const ZmodemHeader &header);
QByteArray zmodemEncodeSubpacket(const QByteArray &payload, std::uint8_t frameEnd, bool useCrc32);
QByteArray zmodemAbortSequence();
ZmodemTrigger detectZmodemTrigger(const QByteArray &bytes);

class SshZmodemSession final {
public:
    static constexpr qint64 kDefaultMaxFileBytes = 256LL * 1024 * 1024;
    static constexpr int kDefaultChunkBytes = 4096;

    std::function<void(const QByteArray &bytes)> sendBytes;
    std::function<void(const QString &fileName, qint64 expectedSize)> onFileStarted;
    std::function<bool(const QByteArray &chunk)> onFileChunk;
    std::function<void(const QString &fileName, qint64 totalBytes)> onFileFinished;
    std::function<void(qint64 transferred, qint64 total)> onProgress;
    std::function<void(const QString &error)> onError;
    std::function<void()> onCompleted;

    explicit SshZmodemSession(qint64 maxFileBytes = kDefaultMaxFileBytes);

    void setMaxFileBytes(qint64 maxBytes) { maxFileBytes_ = maxBytes > 0 ? maxBytes : kDefaultMaxFileBytes; }
    qint64 maxFileBytes() const { return maxFileBytes_; }

    void setUseCrc32(bool useCrc32) { useCrc32_ = useCrc32; }
    bool useCrc32() const { return useCrc32_; }

    ZmodemRole role() const { return role_; }
    ZmodemState state() const { return state_; }
    QString lastError() const { return lastError_; }
    QString currentFileName() const { return fileName_; }
    qint64 expectedFileSize() const { return expectedSize_; }
    qint64 transferredBytes() const { return transferredBytes_; }
    bool isFinished() const {
        return state_ == ZmodemState::Completed ||
               state_ == ZmodemState::Aborted ||
               state_ == ZmodemState::Failed;
    }

    /// Initiates a receive session (responding to remote `sz` / `ZRQINIT`).
    void startReceive();

    /// Initiates a send session (responding to remote `rz` / `ZRINIT`).
    bool startSend(const QString &fileName, const QByteArray &payload);

    /// Feeds incoming transport bytes into the ZMODEM state machine.
    void feed(const QByteArray &bytes);

    /// Sends the canonical ZMODEM cancel sequence (5+ CAN, 5+ BS) and aborts locally.
    void abort();

    void reset();

private:
    bool detectCanAbort(const QByteArray &chunk);
    bool tryParseHeader(ZmodemHeader &outHeader);
    bool tryParseSubpacket(bool useCrc32, QByteArray &outPayload, std::uint8_t &outFrameEnd, bool &outCrcOk);
    void handleHeader(const ZmodemHeader &header);
    void handleReceiverHeader(const ZmodemHeader &header);
    void handleSenderHeader(const ZmodemHeader &header);
    void sendZrInit();
    void sendZrPos(std::uint32_t pos);
    void sendZFileAndMaybeWait();
    void sendZDataFromOffset(std::uint32_t offset);
    void emitHeader(const ZmodemHeader &header);
    void fail(const QString &reason);
    static bool parseFileMeta(const QByteArray &subpacket, QString &outName, qint64 &outSize);

    qint64 maxFileBytes_ = kDefaultMaxFileBytes;
    bool useCrc32_ = true;
    bool activeDataCrc32_ = false;
    ZmodemRole role_ = ZmodemRole::Idle;
    ZmodemState state_ = ZmodemState::Idle;
    QByteArray rxBuffer_;
    int consecutiveCans_ = 0;

    QString fileName_;
    qint64 expectedSize_ = -1;
    qint64 transferredBytes_ = 0;
    QByteArray sendPayload_;
    bool sentFileHeader_ = false;
    bool sentFileData_ = false;
    bool receivedZFin_ = false;
    QString lastError_;
};

} // namespace quesail
