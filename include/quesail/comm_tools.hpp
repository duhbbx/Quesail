// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

enum class LineEnding {
    None,
    Lf,
    CrLf
};

enum class CommChecksumType {
    None,
    Crc16Modbus,
    Crc32Ieee,
    Lrc,
    Xor8
};

struct TelemetryChannelValue {
    QString name;
    double value = 0.0;
};

struct CommPacketTemplate {
    QString name;
    QString payload;
    bool hexMode = false;
    LineEnding lineEnding = LineEnding::None;
    CommChecksumType checksum = CommChecksumType::None;
};

QByteArray applyLineEnding(const QByteArray &data, LineEnding ending);
std::optional<QByteArray> parseHexPayload(const QString &text, QString *error = nullptr);
QString formatHexPayload(const QByteArray &data);

/// Formats raw bytes as space-separated uppercase hexadecimal pairs (e.g. "01 0A FF").
QString bytesToHexSpaced(const QByteArray &data);
/// Parses hexadecimal text tolerating whitespace, hyphens, colons, and "0x"/"0X" prefixes.
std::optional<QByteArray> hexStringToBytes(const QString &text, QString *error = nullptr);

/// Returns a display label for the checksum algorithm.
QString commChecksumName(CommChecksumType type);
/// Modbus RTU CRC-16 (poly 0xA001, init 0xFFFF).
quint16 crc16Modbus(const QByteArray &data);
/// IEEE 802.3 CRC-32 (poly 0xEDB88320, init 0xFFFFFFFF, xorout 0xFFFFFFFF).
quint32 crc32Ieee(const QByteArray &data);
/// Longitudinal Redundancy Check (two's complement of byte sum mod 256).
quint8 checksumLrc(const QByteArray &data);
/// Simple 8-bit XOR checksum.
quint8 checksumXor8(const QByteArray &data);
/// Appends the selected checksum bytes (CRC16/CRC32 in little-endian order).
QByteArray appendChecksum(const QByteArray &data, CommChecksumType type);

/// Extracts numeric telemetry channels from a CSV or key=value/key:value text line.
QVector<TelemetryChannelValue> extractNumericChannels(const QString &line);

/// Serializes packet templates to UTF-8 JSON.
QByteArray serializeCommPacketTemplates(const QVector<CommPacketTemplate> &templates);
/// Parses packet templates from UTF-8 JSON.
bool parseCommPacketTemplates(const QByteArray &jsonBytes,
                              QVector<CommPacketTemplate> &outTemplates,
                              QString *error = nullptr);

// Filters RFC 854 Telnet IAC commands from incoming stream bytes and appends
// safe WONT/DONT negotiation replies into iacReplies.
QByteArray processTelnetStream(const QByteArray &incoming, QByteArray &iacReplies);

struct SerialPortInfo {
    QString devicePath;
    QString displayName;
};

struct SerialPortConfig {
    QString devicePath;
    int baudRate = 115200;
    int dataBits = 8;
    int stopBits = 1;
    char parity = 'N'; // 'N', 'E', 'O'
};

QVector<SerialPortInfo> listSerialPorts();

class SerialPortHandle {
public:
    SerialPortHandle() = default;
    ~SerialPortHandle();
    SerialPortHandle(const SerialPortHandle &) = delete;
    SerialPortHandle &operator=(const SerialPortHandle &) = delete;

    bool open(const SerialPortConfig &config, QString *error = nullptr);
    void close();
    bool isOpen() const { return fd_ >= 0; }
    qint64 write(const QByteArray &data, QString *error = nullptr);
    QByteArray readAvailable(int timeoutMs, QString *error = nullptr);

private:
    int fd_ = -1;
};

} // namespace quesail
