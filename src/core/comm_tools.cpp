#include "quesail/comm_tools.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <cmath>

#if defined(__unix__) || defined(__APPLE__)
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace quesail {

QByteArray applyLineEnding(const QByteArray &data, LineEnding ending) {
    switch (ending) {
    case LineEnding::None:
        return data;
    case LineEnding::Lf:
        return data + '\n';
    case LineEnding::CrLf:
        return data + "\r\n";
    }
    return data;
}

std::optional<QByteArray> parseHexPayload(const QString &text, QString *error) {
    QString compact;
    compact.reserve(text.size());
    for (QChar ch : text) {
        if (!ch.isSpace())
            compact.append(ch);
    }
    if (compact.isEmpty())
        return QByteArray{};
    if ((compact.size() % 2) != 0) {
        if (error) *error = QStringLiteral("十六进制字节数必须为偶数");
        return std::nullopt;
    }
    QByteArray out;
    out.reserve(compact.size() / 2);
    for (qsizetype i = 0; i < compact.size(); i += 2) {
        bool ok = false;
        const uint byte = compact.mid(i, 2).toUInt(&ok, 16);
        if (!ok || byte > 0xFFu) {
            if (error) *error = quesail::trText(QString("无效的十六进制字节：%1")).arg(compact.mid(i, 2));
            return std::nullopt;
        }
        out.append(char(static_cast<unsigned char>(byte)));
    }
    return out;
}

QString formatHexPayload(const QByteArray &data) {
    static constexpr char hex[] = "0123456789ABCDEF";
    QString out;
    out.reserve(data.size() * 3);
    for (qsizetype i = 0; i < data.size(); ++i) {
        if (i > 0) out.append(' ');
        const unsigned char b = static_cast<unsigned char>(data.at(i));
        out.append(hex[(b >> 4) & 0xF]);
        out.append(hex[b & 0xF]);
    }
    return out;
}

QString bytesToHexSpaced(const QByteArray &data) {
    return formatHexPayload(data);
}

std::optional<QByteArray> hexStringToBytes(const QString &text, QString *error) {
    QString compact;
    compact.reserve(text.size());
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch.isSpace() || ch == QLatin1Char('-') || ch == QLatin1Char(':') || ch == QLatin1Char(','))
            continue;
        if (ch == QLatin1Char('0') && i + 1 < text.size()) {
            const QChar next = text.at(i + 1);
            if (next == QLatin1Char('x') || next == QLatin1Char('X')) {
                ++i;
                continue;
            }
        }
        compact.append(ch);
    }
    if (compact.isEmpty())
        return QByteArray{};
    if ((compact.size() % 2) != 0) {
        if (error) *error = QStringLiteral("十六进制字节数必须为偶数");
        return std::nullopt;
    }
    QByteArray out;
    out.reserve(compact.size() / 2);
    for (int i = 0; i < compact.size(); i += 2) {
        bool ok = false;
        const uint byte = compact.mid(i, 2).toUInt(&ok, 16);
        if (!ok || byte > 0xFFu) {
            if (error) {
                *error = quesail::trText(QStringLiteral("无效的十六进制字节：%1")).arg(compact.mid(i, 2));
            }
            return std::nullopt;
        }
        out.append(static_cast<char>(static_cast<unsigned char>(byte)));
    }
    return out;
}

QString commChecksumName(CommChecksumType type) {
    switch (type) {
    case CommChecksumType::None: return QStringLiteral("无校验");
    case CommChecksumType::Crc16Modbus: return QStringLiteral("CRC16-Modbus");
    case CommChecksumType::Crc32Ieee: return QStringLiteral("CRC32-IEEE");
    case CommChecksumType::Lrc: return QStringLiteral("LRC");
    case CommChecksumType::Xor8: return QStringLiteral("XOR8");
    }
    return QStringLiteral("无校验");
}

quint16 crc16Modbus(const QByteArray &data) {
    quint16 crc = 0xFFFFu;
    for (int i = 0; i < data.size(); ++i) {
        crc ^= static_cast<quint8>(data.at(i));
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x0001u) != 0u) {
                crc = static_cast<quint16>((crc >> 1) ^ 0xA001u);
            } else {
                crc = static_cast<quint16>(crc >> 1);
            }
        }
    }
    return crc;
}

quint32 crc32Ieee(const QByteArray &data) {
    quint32 crc = 0xFFFFFFFFu;
    for (int i = 0; i < data.size(); ++i) {
        crc ^= static_cast<quint8>(data.at(i));
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 1u) != 0u) {
                crc = (crc >> 1) ^ 0xEDB88320u;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

quint8 checksumLrc(const QByteArray &data) {
    quint8 sum = 0;
    for (int i = 0; i < data.size(); ++i) {
        sum = static_cast<quint8>(sum + static_cast<quint8>(data.at(i)));
    }
    return static_cast<quint8>((~sum) + 1u);
}

quint8 checksumXor8(const QByteArray &data) {
    quint8 x = 0;
    for (int i = 0; i < data.size(); ++i) {
        x = static_cast<quint8>(x ^ static_cast<quint8>(data.at(i)));
    }
    return x;
}

QByteArray appendChecksum(const QByteArray &data, CommChecksumType type) {
    QByteArray out = data;
    switch (type) {
    case CommChecksumType::None:
        break;
    case CommChecksumType::Crc16Modbus: {
        const quint16 crc = crc16Modbus(data);
        out.append(static_cast<char>(crc & 0xFFu));
        out.append(static_cast<char>((crc >> 8) & 0xFFu));
        break;
    }
    case CommChecksumType::Crc32Ieee: {
        const quint32 crc = crc32Ieee(data);
        out.append(static_cast<char>(crc & 0xFFu));
        out.append(static_cast<char>((crc >> 8) & 0xFFu));
        out.append(static_cast<char>((crc >> 16) & 0xFFu));
        out.append(static_cast<char>((crc >> 24) & 0xFFu));
        break;
    }
    case CommChecksumType::Lrc:
        out.append(static_cast<char>(checksumLrc(data)));
        break;
    case CommChecksumType::Xor8:
        out.append(static_cast<char>(checksumXor8(data)));
        break;
    }
    return out;
}

QVector<TelemetryChannelValue> extractNumericChannels(const QString &line) {
    constexpr int kMaxChannels = 16;
    QVector<TelemetryChannelValue> result;
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty())
        return result;

    // Split on commas, semicolons, or whitespace.
    static const QRegularExpression kSep(QStringLiteral("[,;\\s]+"));
    const QStringList tokens = trimmed.split(kSep, Qt::SkipEmptyParts);
    if (tokens.isEmpty())
        return result;

    // First try key=value or key:value pairs.
    QVector<TelemetryChannelValue> kvResult;
    static const QRegularExpression kKvPattern(
        QStringLiteral("^([A-Za-z_][A-Za-z0-9_\\-\\.]{0,31})[=:]\\s*([-+]?(?:\\d+\\.?\\d*|\\.\\d+)(?:[eE][-+]?\\d+)?)$"));
    for (int i = 0; i < tokens.size() && kvResult.size() < kMaxChannels; ++i) {
        const QRegularExpressionMatch m = kKvPattern.match(tokens.at(i));
        if (m.hasMatch()) {
            bool ok = false;
            const double val = m.captured(2).toDouble(&ok);
            if (ok && std::isfinite(val)) {
                TelemetryChannelValue ch;
                ch.name = m.captured(1);
                ch.value = val;
                kvResult.append(ch);
            }
        }
    }
    if (!kvResult.isEmpty())
        return kvResult;

    // Otherwise parse positional numeric CSV / whitespace values.
    int chIdx = 1;
    for (int i = 0; i < tokens.size() && result.size() < kMaxChannels; ++i) {
        bool ok = false;
        const double val = tokens.at(i).toDouble(&ok);
        if (ok && std::isfinite(val)) {
            TelemetryChannelValue ch;
            ch.name = QStringLiteral("CH%1").arg(chIdx++);
            ch.value = val;
            result.append(ch);
        }
    }
    return result;
}

static QString checksumTypeToKey(CommChecksumType type) {
    switch (type) {
    case CommChecksumType::Crc16Modbus: return QStringLiteral("crc16_modbus");
    case CommChecksumType::Crc32Ieee: return QStringLiteral("crc32_ieee");
    case CommChecksumType::Lrc: return QStringLiteral("lrc");
    case CommChecksumType::Xor8: return QStringLiteral("xor8");
    case CommChecksumType::None: return QStringLiteral("none");
    }
    return QStringLiteral("none");
}

static CommChecksumType checksumTypeFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("crc16_modbus") || k == QLatin1String("crc16")) return CommChecksumType::Crc16Modbus;
    if (k == QLatin1String("crc32_ieee") || k == QLatin1String("crc32")) return CommChecksumType::Crc32Ieee;
    if (k == QLatin1String("lrc")) return CommChecksumType::Lrc;
    if (k == QLatin1String("xor8") || k == QLatin1String("xor")) return CommChecksumType::Xor8;
    return CommChecksumType::None;
}

QByteArray serializeCommPacketTemplates(const QVector<CommPacketTemplate> &templates) {
    QJsonArray arr;
    for (int i = 0; i < templates.size(); ++i) {
        const CommPacketTemplate &tpl = templates.at(i);
        QJsonObject obj;
        obj.insert(QStringLiteral("name"), tpl.name);
        obj.insert(QStringLiteral("payload"), tpl.payload);
        obj.insert(QStringLiteral("hexMode"), tpl.hexMode);
        obj.insert(QStringLiteral("lineEnding"), static_cast<int>(tpl.lineEnding));
        obj.insert(QStringLiteral("checksum"), checksumTypeToKey(tpl.checksum));
        arr.append(obj);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("templates"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

bool parseCommPacketTemplates(const QByteArray &jsonBytes,
                              QVector<CommPacketTemplate> &outTemplates,
                              QString *error) {
    outTemplates.clear();
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (error) *error = quesail::trText(QStringLiteral("模板 JSON 解析失败：%1")).arg(parseError.errorString());
        return false;
    }
    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject() && doc.object().value(QStringLiteral("templates")).isArray()) {
        arr = doc.object().value(QStringLiteral("templates")).toArray();
    } else {
        if (error) *error = QStringLiteral("模板 JSON 格式无效：缺少 templates 数组");
        return false;
    }
    const int limit = qMin(arr.size(), 500);
    outTemplates.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        if (!arr.at(i).isObject())
            continue;
        const QJsonObject obj = arr.at(i).toObject();
        const QString name = obj.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty())
            continue;
        CommPacketTemplate tpl;
        tpl.name = name;
        tpl.payload = obj.value(QStringLiteral("payload")).toString();
        tpl.hexMode = obj.value(QStringLiteral("hexMode")).toBool(false);
        const int le = obj.value(QStringLiteral("lineEnding")).toInt(0);
        if (le == 1) tpl.lineEnding = LineEnding::Lf;
        else if (le == 2) tpl.lineEnding = LineEnding::CrLf;
        else tpl.lineEnding = LineEnding::None;
        tpl.checksum = checksumTypeFromKey(obj.value(QStringLiteral("checksum")).toString());
        outTemplates.append(tpl);
    }
    return true;
}

QByteArray processTelnetStream(const QByteArray &incoming, QByteArray &iacReplies) {
    static constexpr unsigned char IAC = 255;
    static constexpr unsigned char SE = 240;
    static constexpr unsigned char SB = 250;
    static constexpr unsigned char WILL = 251;
    static constexpr unsigned char WONT = 252;
    static constexpr unsigned char DO = 253;
    static constexpr unsigned char DONT = 254;

    QByteArray clean;
    clean.reserve(incoming.size());
    for (qsizetype i = 0; i < incoming.size(); ++i) {
        const unsigned char byte = static_cast<unsigned char>(incoming.at(i));
        if (byte != IAC) {
            clean.append(char(byte));
            continue;
        }
        if (i + 1 >= incoming.size())
            break;
        const unsigned char cmd = static_cast<unsigned char>(incoming.at(++i));
        if (cmd == IAC) {
            clean.append(char(IAC));
        } else if (cmd == WILL || cmd == WONT || cmd == DO || cmd == DONT) {
            if (i + 1 >= incoming.size())
                break;
            const unsigned char opt = static_cast<unsigned char>(incoming.at(++i));
            if (cmd == WILL) {
                iacReplies.append(char(IAC));
                iacReplies.append(char(DONT));
                iacReplies.append(char(opt));
            } else if (cmd == DO) {
                iacReplies.append(char(IAC));
                iacReplies.append(char(WONT));
                iacReplies.append(char(opt));
            }
        } else if (cmd == SB) {
            while (i + 1 < incoming.size()) {
                const unsigned char cur = static_cast<unsigned char>(incoming.at(++i));
                if (cur == IAC && i + 1 < incoming.size() &&
                    static_cast<unsigned char>(incoming.at(i + 1)) == SE) {
                    ++i;
                    break;
                }
            }
        }
    }
    return clean;
}

QVector<SerialPortInfo> listSerialPorts() {
    QVector<SerialPortInfo> ports;
#if defined(__APPLE__)
    QDir dev(QStringLiteral("/dev"));
    const QStringList candidates = dev.entryList({QStringLiteral("cu.*")}, QDir::System, QDir::Name);
    for (const auto &name : candidates) {
        const QString full = dev.filePath(name);
        ports.append({full, name});
    }
#elif defined(__linux__)
    QDir dev(QStringLiteral("/dev"));
    const QStringList candidates = dev.entryList(
        {QStringLiteral("ttyUSB*"), QStringLiteral("ttyACM*"),
         QStringLiteral("ttyS*"), QStringLiteral("ttyAMA*")},
        QDir::System, QDir::Name);
    for (const auto &name : candidates) {
        const QString full = dev.filePath(name);
        ports.append({full, name});
    }
#endif
    return ports;
}

SerialPortHandle::~SerialPortHandle() {
    close();
}

void SerialPortHandle::close() {
#if defined(__unix__) || defined(__APPLE__)
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

bool SerialPortHandle::open(const SerialPortConfig &config, QString *error) {
#if defined(__unix__) || defined(__APPLE__)
    close();
    const QByteArray devPath = QFileInfo(config.devicePath.trimmed()).filePath().toUtf8();
    if (devPath.isEmpty()) {
        if (error) *error = QStringLiteral("请选择串口设备");
        return false;
    }
    const int fd = ::open(devPath.constData(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        if (error) *error = quesail::trText(QStringLiteral("打开串口失败：%1")).arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    termios tty{};
    if (::tcgetattr(fd, &tty) != 0) {
        if (error) *error = quesail::trText(QStringLiteral("读取串口参数失败：%1")).arg(QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return false;
    }

    ::cfmakeraw(&tty);
    tty.c_cflag |= (CLOCAL | CREAD);
    tty.c_cflag &= ~CSIZE;
    switch (config.dataBits) {
    case 5: tty.c_cflag |= CS5; break;
    case 6: tty.c_cflag |= CS6; break;
    case 7: tty.c_cflag |= CS7; break;
    default: tty.c_cflag |= CS8; break;
    }

    if (config.stopBits == 2)
        tty.c_cflag |= CSTOPB;
    else
        tty.c_cflag &= ~CSTOPB;

    if (config.parity == 'E' || config.parity == 'e') {
        tty.c_cflag |= PARENB;
        tty.c_cflag &= ~PARODD;
    } else if (config.parity == 'O' || config.parity == 'o') {
        tty.c_cflag |= PARENB;
        tty.c_cflag |= PARODD;
    } else {
        tty.c_cflag &= ~PARENB;
    }

    speed_t baud = B115200;
    switch (config.baudRate) {
    case 9600: baud = B9600; break;
    case 19200: baud = B19200; break;
    case 38400: baud = B38400; break;
    case 57600: baud = B57600; break;
    case 115200: baud = B115200; break;
    case 230400: baud = B230400; break;
#ifdef B460800
    case 460800: baud = B460800; break;
#endif
#ifdef B921600
    case 921600: baud = B921600; break;
#endif
    default:
#ifdef __APPLE__
        baud = static_cast<speed_t>(config.baudRate);
#endif
        break;
    }
    ::cfsetispeed(&tty, baud);
    ::cfsetospeed(&tty, baud);

    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;
    if (::tcsetattr(fd, TCSANOW, &tty) != 0) {
        if (error) *error = quesail::trText(QStringLiteral("配置串口波特率失败：%1")).arg(QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return false;
    }
    fd_ = fd;
    return true;
#else
    Q_UNUSED(config);
    if (error) *error = QStringLiteral("当前平台暂不支持 POSIX 串口通信");
    return false;
#endif
}

qint64 SerialPortHandle::write(const QByteArray &data, QString *error) {
#if defined(__unix__) || defined(__APPLE__)
    if (fd_ < 0) {
        if (error) *error = QStringLiteral("串口未打开");
        return -1;
    }
    qsizetype sent = 0;
    while (sent < data.size()) {
        const ssize_t n = ::write(fd_, data.constData() + sent, size_t(data.size() - sent));
        if (n > 0) {
            sent += n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            pollfd pfd{fd_, POLLOUT, 0};
            if (::poll(&pfd, 1, 200) <= 0)
                break;
            continue;
        }
        if (error) *error = quesail::trText(QStringLiteral("写入串口失败：%1")).arg(QString::fromLocal8Bit(std::strerror(errno)));
        return -1;
    }
    return sent;
#else
    Q_UNUSED(data);
    if (error) *error = QStringLiteral("当前平台暂不支持 POSIX 串口通信");
    return -1;
#endif
}

QByteArray SerialPortHandle::readAvailable(int timeoutMs, QString *error) {
#if defined(__unix__) || defined(__APPLE__)
    if (fd_ < 0) return {};
    pollfd pfd{fd_, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, timeoutMs);
    if (ready < 0) {
        if (errno != EINTR && error)
            *error = quesail::trText(QStringLiteral("读取串口失败：%1")).arg(QString::fromLocal8Bit(std::strerror(errno)));
        return {};
    }
    if (ready == 0 || !(pfd.revents & POLLIN))
        return {};
    char buffer[4096];
    const ssize_t n = ::read(fd_, buffer, sizeof(buffer));
    if (n > 0)
        return QByteArray(buffer, int(n));
    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && error)
        *error = quesail::trText(QStringLiteral("读取串口失败：%1")).arg(QString::fromLocal8Bit(std::strerror(errno)));
    return {};
#else
    Q_UNUSED(timeoutMs);
    Q_UNUSED(error);
    return {};
#endif
}

} // namespace quesail
