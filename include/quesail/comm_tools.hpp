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

QByteArray applyLineEnding(const QByteArray &data, LineEnding ending);
std::optional<QByteArray> parseHexPayload(const QString &text, QString *error = nullptr);
QString formatHexPayload(const QByteArray &data);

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
