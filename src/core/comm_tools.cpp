#include "quesail/comm_tools.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFileInfo>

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
