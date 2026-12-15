#include "quesail/ssh_tunnel.hpp"
#include "quesail/i18n.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/database.hpp"
#include "quesail/ssh_session.hpp"
#include "../drivers/sqlite_ssh_protocol.hpp"
#include <QDeadlineTimer>
#include <utility>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <cstring>
#include <limits>
#include <QHostInfo>
#include <QNetworkInterface>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QtEndian>
#include <QTemporaryFile>
#include <QUuid>
#include <deque>
#include <iterator>
#include <mutex>
#include <thread>
#include <vector>
#ifdef Q_OS_MACOS
#include <Security/Security.h>
#endif
#ifdef QUESAIL_HAS_SSH
#ifdef Q_OS_WIN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#endif
#include <libssh2.h>
#include <libssh2_sftp.h>
#endif
namespace quesail {
SshHostKeyError::SshHostKeyError(QString key,QString hash,bool changed):std::runtime_error(changed?"SSH 主机密钥与已保存的密钥不一致，请核实服务器身份":"SSH 主机密钥尚未信任，请核对指纹"),publicKey(std::move(key)),fingerprint(std::move(hash)),mismatch(changed){}
namespace {
[[noreturn]] void fail(const QString& error){throw std::runtime_error(error.toStdString());}

QList<QByteArray> publicKeyFields(const QByteArray &input) {
    const auto key = input.trimmed();
    if (key.isEmpty() || key.size() > 16384 || key.contains('\n') || key.contains('\r') || key.contains('\0'))
        return {};
    auto fields = key.simplified().split(' ');
    if (fields.size() < 2) return {};
    const auto &type = fields[0];
    if (type != "ssh-ed25519" && type != "ssh-rsa" && type != "ecdsa-sha2-nistp256" &&
        type != "ecdsa-sha2-nistp384" && type != "ecdsa-sha2-nistp521") return {};
    const auto blob = QByteArray::fromBase64(fields[1]);
    if (blob.size() < 4 + type.size() || blob.toBase64() != fields[1]) return {};
    const auto length = qFromBigEndian<quint32>(blob.constData());
    if (length != quint32(type.size()) || blob.mid(4, length) != type) return {};
    return {type, fields[1], blob};
}
}

QString sshPublicKeyFingerprint(const QByteArray &key) {
    const auto fields = publicKeyFields(key);
    if (fields.isEmpty()) return {};
    return "SHA256:" + QString::fromLatin1(QCryptographicHash::hash(fields[2], QCryptographicHash::Sha256)
                                             .toBase64(QByteArray::OmitTrailingEquals));
}

namespace {
QString keychainEntry(const QString &privateKey) {
    if (privateKey.isEmpty()) return {};
    QFile publicFile(privateKey + ".pub");
    if (!publicFile.open(QIODevice::ReadOnly) || publicFile.size() > 16384) return {};
    return sshPublicKeyFingerprint(publicFile.read(16385));
}

#ifdef Q_OS_MACOS
CFMutableDictionaryRef keychainQuery(const QString &fingerprint, bool previous = false) {
    auto query = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    const auto account = fingerprint.toCFString();
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    if (previous) {
        const auto service = (quesail::previousProductName() + " SSH key passphrase").toCFString();
        CFDictionarySetValue(query, kSecAttrService, service);
        CFRelease(service);
    } else {
        CFDictionarySetValue(query, kSecAttrService, CFSTR("Quesail SSH key passphrase"));
    }
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
    return query;
}
#endif

QByteArray sshKeychainPassphrase(const QString &privateKey) {
#ifdef Q_OS_MACOS
    const auto fingerprint = keychainEntry(privateKey);
    if (fingerprint.isEmpty() || !QSettings().value("ssh/keychain/" + fingerprint).toBool()) return {};
    CFTypeRef value = nullptr;
    const auto lookup = [&](bool previous) {
        auto query = keychainQuery(fingerprint, previous);
        CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
        const auto status = SecItemCopyMatching(query, &value);
        CFRelease(query);
        return status;
    };
    auto status = lookup(false);
    if (status == errSecItemNotFound) status = lookup(true);
    if (status != errSecSuccess) fail("无法读取钥匙串中的私钥密码。请在密钥管理中重新保存或清除。");
    const auto result = QByteArray::fromCFData(static_cast<CFDataRef>(value));
    CFRelease(value);
    return result;
#else
    Q_UNUSED(privateKey);
    return {};
#endif
}
}

bool hasSshKeychainPassphrase(const QString &privateKey) {
#ifdef Q_OS_MACOS
    const auto fingerprint = keychainEntry(privateKey);
    return !fingerprint.isEmpty() && QSettings().value("ssh/keychain/" + fingerprint).toBool();
#else
    Q_UNUSED(privateKey);
    return false;
#endif
}

void setSshKeychainPassphrase(const QString &privateKey, const QString &passphrase) {
#ifdef Q_OS_MACOS
    const auto fingerprint = keychainEntry(privateKey);
    if (fingerprint.isEmpty()) fail("找不到有效的公钥指纹");
    auto query = keychainQuery(fingerprint);
    OSStatus status;
    if (passphrase.isEmpty()) {
        status = SecItemDelete(query);
        if (status == errSecSuccess || status == errSecItemNotFound) {
            const auto previous = keychainQuery(fingerprint, true);
            status = SecItemDelete(previous);
            CFRelease(previous);
            if (status == errSecItemNotFound) status = errSecSuccess;
        }
    } else {
        auto secret = passphrase.toUtf8();
        const auto data = secret.toCFData();
        const void *keys[] = {kSecValueData};
        const void *values[] = {data};
        const auto update = CFDictionaryCreate(nullptr, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                &kCFTypeDictionaryValueCallBacks);
        status = SecItemUpdate(query, update);
        if (status == errSecItemNotFound) {
            CFDictionarySetValue(query, kSecValueData, data);
            status = SecItemAdd(query, nullptr);
        }
        CFRelease(update);
        CFRelease(data);
        secret.fill('\0');
    }
    CFRelease(query);
    if (status != errSecSuccess) fail(quesail::trText(QString("无法更新钥匙串中的私钥密码（%1）")).arg(status));
    QSettings().setValue("ssh/keychain/" + fingerprint, !passphrase.isEmpty());
#else
    Q_UNUSED(privateKey);
    Q_UNUSED(passphrase);
    fail("此平台未配置系统密钥密码存储");
#endif
}

namespace {
#ifdef QUESAIL_HAS_SSH
using Socket=libssh2_socket_t;
#ifdef Q_OS_WIN
constexpr Socket invalid=INVALID_SOCKET;
void closeSocket(Socket s){if(s!=invalid)closesocket(s);}int socketError(){return WSAGetLastError();}bool again(int error){return error==WSAEWOULDBLOCK || error==WSAEINPROGRESS;}void nonblocking(Socket s){u_long yes=1;if(ioctlsocket(s,FIONBIO,&yes))fail("无法设置 SSH 非阻塞套接字");}
void shutdownSocket(Socket s){if(s!=invalid)shutdown(s,SD_BOTH);}
#else
constexpr Socket invalid=-1;
void closeSocket(Socket s){if(s!=invalid)::close(s);}int socketError(){return errno;}bool again(int error){return error==EAGAIN || error==EWOULDBLOCK || error==EINPROGRESS;}void nonblocking(Socket s){
#ifdef SO_NOSIGPIPE
int yes=1;setsockopt(s,SOL_SOCKET,SO_NOSIGPIPE,&yes,sizeof(yes));
#endif
auto flags=fcntl(s,F_GETFL,0);if(flags<0 || fcntl(s,F_SETFL,flags|O_NONBLOCK))fail("无法设置 SSH 非阻塞套接字");}
void shutdownSocket(Socket s){if(s!=invalid)shutdown(s,SHUT_RDWR);}
#endif
bool selectable(Socket s){
#ifdef Q_OS_WIN
    return s!=invalid;
#else
    return s>=0 && s<FD_SETSIZE;
#endif
}
struct OwnedSocket {Socket value=invalid;~OwnedSocket(){closeSocket(value);}OwnedSocket()=default;explicit OwnedSocket(Socket fd):value(fd){}OwnedSocket(const OwnedSocket&)=delete;OwnedSocket& operator=(const OwnedSocket&)=delete;Socket release(){auto s=value;value=invalid;return s;}};
QString lastError(LIBSSH2_SESSION* session){char* text=nullptr;int length=0;libssh2_session_last_error(session,&text,&length,0);return text?QString::fromUtf8(text,length):QString("SSH 请求失败");}
Socket connectSocket(const QString& name,int port,int seconds){QList<QHostAddress> addresses;QHostAddress literal;if(literal.setAddress(name))addresses<<literal;else{for(const auto& ip:cachedHostAddressLookup(name)){QHostAddress parsed;if(parsed.setAddress(ip))addresses<<parsed;}}if(addresses.isEmpty())fail("无法解析 SSH 主机");QElapsedTimer elapsed;elapsed.start();
    for(auto address:addresses){auto family=address.protocol()==QAbstractSocket::IPv6Protocol?AF_INET6:AF_INET;OwnedSocket socket(::socket(family,SOCK_STREAM,0));if(!selectable(socket.value))continue;nonblocking(socket.value);sockaddr_storage target{};int size=0;if(family==AF_INET6){auto* value=reinterpret_cast<sockaddr_in6*>(&target);value->sin6_family=AF_INET6;value->sin6_port=htons(port);auto bytes=address.toIPv6Address();memcpy(&value->sin6_addr,bytes.c,16);if(!address.scopeId().isEmpty())value->sin6_scope_id=QNetworkInterface::interfaceIndexFromName(address.scopeId());size=sizeof(sockaddr_in6);}else{auto* value=reinterpret_cast<sockaddr_in*>(&target);value->sin_family=AF_INET;value->sin_port=htons(port);value->sin_addr.s_addr=htonl(address.toIPv4Address());size=sizeof(sockaddr_in);}
        int rc=::connect(socket.value,reinterpret_cast<sockaddr*>(&target),size);if(rc && !again(socketError()))continue;if(rc){int remaining=seconds*1000-int(elapsed.elapsed());if(remaining<=0)break;fd_set writable;FD_ZERO(&writable);FD_SET(socket.value,&writable);timeval timeout{remaining/1000,(remaining%1000)*1000};if(select(int(socket.value)+1,nullptr,&writable,nullptr,&timeout)<=0)continue;int error=0;
#ifdef Q_OS_WIN
            int len=sizeof(error);getsockopt(socket.value,SOL_SOCKET,SO_ERROR,reinterpret_cast<char*>(&error),&len);
#else
            socklen_t len=sizeof(error);getsockopt(socket.value,SOL_SOCKET,SO_ERROR,&error,&len);
#endif
            if(error)continue;}
        return socket.release();
    }fail("SSH TCP 连接失败或超时");
}
QString keyType(int type){switch(type){case LIBSSH2_HOSTKEY_TYPE_RSA:return "ssh-rsa";case LIBSSH2_HOSTKEY_TYPE_DSS:return "ssh-dss";case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:return "ecdsa-sha2-nistp256";case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:return "ecdsa-sha2-nistp384";case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:return "ecdsa-sha2-nistp521";case LIBSSH2_HOSTKEY_TYPE_ED25519:return "ssh-ed25519";default:fail("不支持该 SSH 主机密钥类型");}}
int knownKeyType(int type){switch(type){case LIBSSH2_HOSTKEY_TYPE_RSA:return LIBSSH2_KNOWNHOST_KEY_SSHRSA;case LIBSSH2_HOSTKEY_TYPE_DSS:return LIBSSH2_KNOWNHOST_KEY_SSHDSS;case LIBSSH2_HOSTKEY_TYPE_ECDSA_256:return LIBSSH2_KNOWNHOST_KEY_ECDSA_256;case LIBSSH2_HOSTKEY_TYPE_ECDSA_384:return LIBSSH2_KNOWNHOST_KEY_ECDSA_384;case LIBSSH2_HOSTKEY_TYPE_ECDSA_521:return LIBSSH2_KNOWNHOST_KEY_ECDSA_521;default:return LIBSSH2_KNOWNHOST_KEY_ED25519;}}
void verifyHostKey(LIBSSH2_SESSION *session,const ConnectionProfile &p) {
    size_t length=0;
    int type=0;
    const auto *key=libssh2_session_hostkey(session,&length,&type);
    if (!key || !length) fail("SSH 服务器没有提供主机密钥");
    const QByteArray raw(key,length);
    const auto publicKey=keyType(type)+" "+QString::fromLatin1(raw.toBase64());
    const auto fingerprint="SHA256:"+QString::fromLatin1(
        QCryptographicHash::hash(raw,QCryptographicHash::Sha256).toBase64(QByteArray::OmitTrailingEquals));
    if (!p.ssh.hostKey.isEmpty()) {
        if (p.ssh.hostKey!=publicKey) throw SshHostKeyError(publicKey,fingerprint,true);
        return;
    }
    std::unique_ptr<LIBSSH2_KNOWNHOSTS,decltype(&libssh2_knownhost_free)>
        hosts(libssh2_knownhost_init(session),&libssh2_knownhost_free);
    if (!hosts) fail("无法创建 SSH 主机密钥校验器");
    const auto file=p.ssh.knownHostsFile.trimmed().isEmpty() ? QDir::home().filePath(".ssh/known_hosts") : expandLocalPath(p.ssh.knownHostsFile);
    if (QFileInfo::exists(file))
        libssh2_knownhost_readfile(hosts.get(),QFile::encodeName(file).constData(),LIBSSH2_KNOWNHOST_FILE_OPENSSH);
    libssh2_knownhost *match=nullptr;
    const auto name=p.ssh.host.toUtf8();
    const int flags=LIBSSH2_KNOWNHOST_TYPE_PLAIN|LIBSSH2_KNOWNHOST_KEYENC_RAW|knownKeyType(type);
    const int status=libssh2_knownhost_checkp(hosts.get(),name.constData(),p.ssh.port,key,length,flags,&match);
    if (status!=LIBSSH2_KNOWNHOST_CHECK_MATCH)
        throw SshHostKeyError(publicKey,fingerprint,status==LIBSSH2_KNOWNHOST_CHECK_MISMATCH);
}

void authenticate(LIBSSH2_SESSION *session,const ConnectionProfile &p) {
    const auto user=p.ssh.user.toUtf8();
    const auto mode=p.ssh.authentication;
    if (mode==SshAuthentication::PublicKey || mode==SshAuthentication::PasswordAndKey) {
        const auto resolvedKey=expandLocalPath(p.ssh.keyFile);
        const auto file=QFile::encodeName(resolvedKey);
        auto phrase=p.ssh.passphrase.toUtf8();
        if (phrase.isEmpty()) phrase = sshKeychainPassphrase(resolvedKey);
        const int rc=libssh2_userauth_publickey_fromfile_ex(session,user.constData(),user.size(),nullptr,
                file.constData(),phrase.isEmpty()?nullptr:phrase.constData());
        phrase.fill('\0');
        if (rc && (mode!=SshAuthentication::PasswordAndKey || libssh2_userauth_authenticated(session)))
            fail(quesail::trText(QStringLiteral("SSH 公钥验证失败：%1")).arg(lastError(session)));
    }
    if ((mode==SshAuthentication::Password || mode==SshAuthentication::PasswordAndKey) &&
        !libssh2_userauth_authenticated(session)) {
        auto password=p.ssh.password.toUtf8();
        const int rc=libssh2_userauth_password_ex(session,user.constData(),user.size(),password.constData(),
                                                 password.size(),nullptr);
        password.fill('\0');
        if (rc) fail(quesail::trText(QStringLiteral("SSH 密码验证失败：%1")).arg(lastError(session)));
    }
    if (mode==SshAuthentication::Agent) {
        struct Release {
            void operator()(LIBSSH2_AGENT *agent) const {
                libssh2_agent_disconnect(agent);
                libssh2_agent_free(agent);
            }
        };
        std::unique_ptr<LIBSSH2_AGENT,Release> agent(libssh2_agent_init(session));
        if (!agent) fail("无法打开 SSH Agent");
        if (libssh2_agent_connect(agent.get()) || libssh2_agent_list_identities(agent.get()))
            fail("无法读取 SSH Agent 密钥");
        libssh2_agent_publickey *previous=nullptr,*key=nullptr;
        while (libssh2_agent_get_identity(agent.get(),&key,previous)==0) {
            if (libssh2_agent_userauth(agent.get(),user.constData(),key)==0) break;
            previous=key;
        }
    }
    if (!libssh2_userauth_authenticated(session)) fail("SSH 身份验证没有完成");
}

void ensureSshInitialized() {
    static std::once_flag init;
    std::call_once(init,[] {
#ifdef Q_OS_WIN
        WSADATA data;
        if (WSAStartup(MAKEWORD(2,2),&data)) fail("无法初始化 Windows 网络");
#endif
        if (libssh2_init(0)) fail("无法初始化 libssh2");
    });
}

void startSsh(const ConnectionProfile &p,Socket &socket,LIBSSH2_SESSION *&session, Socket routed = invalid) {
    socket=routed;
    ensureSshInitialized();
    const auto options=effectiveSshSessionOptions(p);
    if (socket==invalid) socket=connectSocket(p.ssh.host,p.ssh.port,options.connectTimeout);
    session=libssh2_session_init();
    if (!session) fail("无法创建 SSH 会话");
    if (options.compression && libssh2_session_flag(session,LIBSSH2_FLAG_COMPRESS,1)) fail("SSH 无法启用传输压缩");
    libssh2_session_set_timeout(session,options.connectTimeout*1000L);
    libssh2_session_set_blocking(session,1);
    if (libssh2_session_handshake(session,socket)) fail(quesail::trText(QStringLiteral("SSH 握手失败：%1")).arg(lastError(session)));
    verifyHostKey(session,p);
    authenticate(session,p);
    libssh2_keepalive_config(session,1,options.keepAliveSeconds);
    libssh2_session_set_timeout(session,options.operationTimeout*1000L);
}

class JumpRoute {
    std::vector<std::unique_ptr<SshTunnel>> hops_;
public:
    ~JumpRoute() { while (!hops_.empty()) hops_.pop_back(); }
    void connect(const ConnectionProfile &, Socket &, LIBSSH2_SESSION *&, const Cancellation & = {},
                 const std::function<void(int)> & = {});
};

struct LocalX11Target {
    bool valid = false;
    bool unixSocket = false;
    QString unixPath;
    QString host = QStringLiteral("127.0.0.1");
    int port = 6000;
    int screen = 0;
    QString error;
};

LocalX11Target resolveLocalX11Target(const SshConnectionOptions &ssh) {
    LocalX11Target target;
    target.screen = qMax(0, ssh.x11Screen);
    QString display = ssh.x11Display.trimmed();
    if (display.isEmpty()) display = qEnvironmentVariable("DISPLAY").trimmed();
    if (display.isEmpty()) {
        target.error = QStringLiteral("未设置 DISPLAY 环境变量且未指定本地 X11 Display");
        return target;
    }
    const qsizetype lastColon = display.lastIndexOf(':');
    if (lastColon < 0) {
        target.error = quesail::trText(QStringLiteral("DISPLAY 格式无效：%1")).arg(display);
        return target;
    }
    const QString hostPart = display.left(lastColon);
    QString numPart = display.mid(lastColon + 1);
    const qsizetype dotPos = numPart.indexOf('.');
    if (dotPos >= 0) {
        bool screenOk = false;
        const int parsedScreen = numPart.mid(dotPos + 1).toInt(&screenOk);
        if (screenOk && parsedScreen >= 0) target.screen = parsedScreen;
        numPart = numPart.left(dotPos);
    }
    bool numOk = false;
    const int displayNumber = numPart.toInt(&numOk);
    if (!hostPart.isEmpty() && hostPart.startsWith('/')) {
        // XQuartz on macOS exposes DISPLAY like /private/tmp/.../org.xquartz:0.
        if (QFileInfo::exists(display)) {
            target.valid = true;
            target.unixSocket = true;
            target.unixPath = display;
            return target;
        }
    }
    if (!numOk || displayNumber < 0) {
        target.error = quesail::trText(QStringLiteral("DISPLAY 编号无效：%1")).arg(display);
        return target;
    }
    if (hostPart.isEmpty() || hostPart == QLatin1String("unix")) {
#ifndef Q_OS_WIN
        const QString sockPath = QStringLiteral("/tmp/.X11-unix/X%1").arg(displayNumber);
        if (QFileInfo::exists(sockPath)) {
            target.valid = true;
            target.unixSocket = true;
            target.unixPath = sockPath;
            return target;
        }
#endif
        target.valid = true;
        target.unixSocket = false;
        target.host = QStringLiteral("127.0.0.1");
        target.port = 6000 + displayNumber;
        return target;
    }
    target.valid = true;
    target.unixSocket = false;
    target.host = hostPart;
    target.port = 6000 + displayNumber;
    return target;
}

Socket connectLocalX11Socket(const LocalX11Target &target) {
    if (!target.valid) return invalid;
    if (target.unixSocket) {
#ifndef Q_OS_WIN
        const QByteArray bytes = QFile::encodeName(target.unixPath);
        sockaddr_un addr{};
        if (bytes.size() >= int(sizeof(addr.sun_path))) return invalid;
        OwnedSocket fd(::socket(AF_UNIX, SOCK_STREAM, 0));
        if (!selectable(fd.value)) return invalid;
        nonblocking(fd.value);
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, bytes.constData(), size_t(bytes.size()));
        const int rc = ::connect(fd.value, reinterpret_cast<sockaddr *>(&addr), sizeof(addr));
        if (rc == 0 || again(socketError())) return fd.release();
#endif
        return invalid;
    }
    try {
        return connectSocket(target.host, target.port, 2);
    } catch (...) {
        return invalid;
    }
}

QByteArray generateX11MagicCookieHex() {
    QByteArray raw(16, Qt::Uninitialized);
    for (int i = 0; i < 16; i += 4) {
        const quint32 v = QRandomGenerator::global()->generate();
        std::memcpy(raw.data() + i, &v, 4);
    }
    return raw.toHex();
}

class Session final : public SshSession {
    JumpRoute route_;
    OwnedSocket socket_;
    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *shell_ = nullptr;
    LIBSSH2_SFTP *sftp_ = nullptr;
    QByteArray queuedInput_, currentWrite_;
    int writeOffset_ = 0;
    int columns_ = 0, rows_ = 0;
    bool shellFinished_ = false;
    SshConnectionOptions sshOptions_;
    bool x11Active_ = false;
    QString x11Status_;
    LocalX11Target x11Target_;
    struct X11Stream {
        Socket socket = invalid;
        LIBSSH2_CHANNEL *channel = nullptr;
        QByteArray toRemote, toLocal;
        bool remoteEof = false, localEof = false, eofSent = false;
    };
    std::mutex x11Mutex_;
    std::vector<X11Stream> x11Streams_;

    static LIBSSH2_X11_OPEN_FUNC(onX11Open) {
        Q_UNUSED(shost);
        Q_UNUSED(sport);
        void **sessAbs = libssh2_session_abstract(session);
        auto *self = sessAbs ? static_cast<Session *>(*sessAbs) : nullptr;
        if (!self && abstract) self = static_cast<Session *>(*abstract);
        if (!self || !channel) {
            if (channel) libssh2_channel_free(channel);
            return;
        }
        self->acceptX11Channel(channel);
    }

    void acceptX11Channel(LIBSSH2_CHANNEL *channel) {
        Socket sock = connectLocalX11Socket(x11Target_);
        if (sock == invalid) {
            libssh2_channel_free(channel);
            return;
        }
        std::lock_guard<std::mutex> lock(x11Mutex_);
        if (x11Streams_.size() >= 16) {
            closeSocket(sock);
            libssh2_channel_free(channel);
            return;
        }
        X11Stream stream;
        stream.socket = sock;
        stream.channel = channel;
        x11Streams_.push_back(std::move(stream));
    }

    void pumpX11Streams() {
        std::lock_guard<std::mutex> lock(x11Mutex_);
        if (x11Streams_.empty()) return;
        char buf[16384];
        for (auto it = x11Streams_.begin(); it != x11Streams_.end();) {
            auto &s = *it;
            if (!s.localEof && s.toRemote.size() < 512 * 1024) {
                const int n = ::recv(s.socket, buf, sizeof(buf), 0);
                if (n > 0) s.toRemote.append(buf, n);
                else if (n == 0 || (n < 0 && !again(socketError()))) s.localEof = true;
            }
            if (!s.toRemote.isEmpty() && s.channel) {
                const auto written = libssh2_channel_write(s.channel, s.toRemote.constData(), s.toRemote.size());
                if (written > 0) s.toRemote.remove(0, int(written));
                else if (written != LIBSSH2_ERROR_EAGAIN && written < 0) s.localEof = s.remoteEof = true;
            }
            if (s.localEof && s.toRemote.isEmpty() && !s.eofSent && s.channel)
                s.eofSent = libssh2_channel_send_eof(s.channel) == 0;
            if (s.channel && s.toLocal.size() < 512 * 1024) {
                for (int k = 0; k < 4; ++k) {
                    const auto n = libssh2_channel_read(s.channel, buf, sizeof(buf));
                    if (n > 0) s.toLocal.append(buf, int(n));
                    else {
                        if (n != LIBSSH2_ERROR_EAGAIN && n < 0) s.remoteEof = true;
                        break;
                    }
                }
                if (libssh2_channel_eof(s.channel)) s.remoteEof = true;
            }
            if (!s.toLocal.isEmpty() && s.socket != invalid) {
                const int n = ::send(s.socket, s.toLocal.constData(), s.toLocal.size(), 0);
                if (n > 0) s.toLocal.remove(0, n);
                else if (n < 0 && !again(socketError())) { s.localEof = true; s.toLocal.clear(); }
            }
            if (s.remoteEof && s.toLocal.isEmpty()) s.localEof = true;
            if (s.localEof && s.remoteEof && s.toRemote.isEmpty() && s.toLocal.isEmpty()) {
                if (s.channel) libssh2_channel_free(s.channel);
                closeSocket(s.socket);
                it = x11Streams_.erase(it);
            } else {
                ++it;
            }
        }
    }

    static QByteArray pathBytes(const QString &path) {
        if (path.isEmpty() || path.contains(QChar(0))) fail("请输入有效的远程路径");
        return path.toUtf8();
    }

    void release() {
        shutdownSocket(socket_.value);
        {
            std::lock_guard<std::mutex> lock(x11Mutex_);
            for (auto &stream : x11Streams_) {
                if (stream.channel && session_) {
                    libssh2_session_set_blocking(session_, 1);
                    libssh2_channel_free(stream.channel);
                }
                shutdownSocket(stream.socket);
                closeSocket(stream.socket);
            }
            x11Streams_.clear();
        }
        if (!session_) return;
        libssh2_session_set_blocking(session_, 1);
        if (shell_) libssh2_channel_free(shell_);
        if (sftp_) libssh2_sftp_shutdown(sftp_);
        libssh2_session_free(std::exchange(session_, nullptr));
    }

    void checked(int result, const QString &operation) {
        if (result < 0) fail(quesail::trText(QStringLiteral("%1：%2")).arg(operation, lastError(session_)));
    }

    void prepareSftp() {
        if (sftp_) return;
        sftp_ = libssh2_sftp_init(session_);
        if (!sftp_) fail(quesail::trText(QStringLiteral("无法打开 SFTP：%1")).arg(lastError(session_)));
    }

    using File = std::unique_ptr<LIBSSH2_SFTP_HANDLE, decltype(&libssh2_sftp_close_handle)>;
    File openFile(const QByteArray &path, unsigned long flags, int type = LIBSSH2_SFTP_OPENFILE) {
        prepareSftp();
        auto *file = libssh2_sftp_open_ex(sftp_, path.constData(), path.size(), flags, 0600, type);
        if (!file) fail(quesail::trText(QStringLiteral("无法打开远程路径：%1")).arg(lastError(session_)));
        return File(file, &libssh2_sftp_close_handle);
    }

    static void checkCancelled(const Cancellation &cancel) {
        if (cancel && cancel->load()) fail("传输已取消");
    }

    void unlink(const QByteArray &path) {
        checked(libssh2_sftp_unlink_ex(sftp_, path.constData(), path.size()), "无法删除远程文件");
    }

    std::optional<LIBSSH2_SFTP_ATTRIBUTES> attributes(const QByteArray &path) {
        prepareSftp();
        LIBSSH2_SFTP_ATTRIBUTES result{};
        const int status = libssh2_sftp_stat_ex(sftp_, path.constData(), path.size(), LIBSSH2_SFTP_LSTAT, &result);
        if (status == LIBSSH2_ERROR_SFTP_PROTOCOL && libssh2_sftp_last_error(sftp_) == LIBSSH2_FX_NO_SUCH_FILE)
            return std::nullopt;
        checked(status, "无法读取远程文件属性");
        return result;
    }

    static bool regularFile(const LIBSSH2_SFTP_ATTRIBUTES &attrs) {
        return (attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && LIBSSH2_SFTP_S_ISREG(attrs.permissions);
    }

    static QJsonArray fileVersion(const LIBSSH2_SFTP_ATTRIBUTES &attrs) {
        if (!regularFile(attrs) || !(attrs.flags & LIBSSH2_SFTP_ATTR_SIZE) ||
            !(attrs.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) || attrs.filesize > std::numeric_limits<qint64>::max())
            fail("无法确认远程文件的类型、大小或修改时间");
        return {QString::number(attrs.filesize), QString::number(attrs.mtime)};
    }

    LIBSSH2_SFTP_ATTRIBUTES handleAttributes(const File &file) {
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        checked(libssh2_sftp_fstat(file.get(), &attrs), "无法读取远程文件属性");
        return attrs;
    }

    void writeRemote(const File &file, const char *data, qint64 size, const Cancellation &cancel = {}) {
        while (size > 0) {
            checkCancelled(cancel);
            const auto written = libssh2_sftp_write(file.get(), data, size);
            if (written <= 0) fail(quesail::trText(QStringLiteral("无法写入远程文件：%1")).arg(lastError(session_)));
            data += written;
            size -= written;
        }
    }

    QByteArray readRemote(const File &file, qint64 size) {
        QByteArray data(int(size), Qt::Uninitialized);
        for (qint64 offset = 0; offset < size;) {
            const auto count = libssh2_sftp_read(file.get(), data.data() + offset, size - offset);
            checked(int(count), "无法读取远程文件");
            if (!count) fail("远程文件在读取过程中发生变化");
            offset += count;
        }
        return data;
    }

    static QJsonArray localVersion(const QString &path) {
        const QFileInfo info(path);
        if (info.isSymLink() || (info.exists() && !info.isFile())) fail("本地路径被目录或符号链接占用");
        if (!info.exists()) return {};
        return {QString::number(info.size()), QString::number(info.lastModified().toMSecsSinceEpoch())};
    }

    void positionTransfer(const File &remote, QFile &local, qint64 offset, const Cancellation &cancel) {
        // Compare the existing prefix before reusing any bytes. Stream the check to bound memory.
        char buffer[65536];
        for (qint64 checkedBytes = 0; checkedBytes < offset;) {
            checkCancelled(cancel);
            const auto count = libssh2_sftp_read(remote.get(), buffer, qMin(qint64(sizeof(buffer)), offset - checkedBytes));
            checked(int(count), "无法核对续传数据");
            if (!count || local.read(count) != QByteArray::fromRawData(buffer, int(count)))
                fail("已传输字节与源文件不一致。请选择重新传输。");
            checkedBytes += count;
        }
        if (!local.seek(offset)) fail(local.errorString());
        libssh2_sftp_seek64(remote.get(), offset);
    }

    QByteArray transferIdentity_;

public:
    explicit Session(const ConnectionProfile &profile, const Cancellation &cancel,
                     const std::function<void(int)> &connecting)
        : sshOptions_(profile.ssh) {
        try {
            route_.connect(profile, socket_.value, session_, cancel, connecting);
            if (void **abs = libssh2_session_abstract(session_)) *abs = this;
            size_t keyLength = 0;
            const auto *key = libssh2_session_hostkey(session_, &keyLength, nullptr);
            QJsonArray route;
            for (const auto &hop : profile.sshJumps) route.append(QJsonArray{hop.host, hop.port, hop.user, hop.hostKey});
            route.append(QJsonArray{profile.ssh.host, profile.ssh.port, profile.ssh.user,
                                  QString::fromLatin1(QByteArray(key, int(keyLength)).toBase64())});
            transferIdentity_ = QJsonDocument(QJsonArray{profile.id, route}).toJson(QJsonDocument::Compact);
        } catch (...) {
            release();
            throw;
        }
    }

    ~Session() override { release(); }

    QString serverBanner() const override {
        const auto *banner = libssh2_session_banner_get(session_);
        return banner ? QString::fromLatin1(banner).trimmed() : QString{};
    }

    bool x11ForwardingActive() const override { return x11Active_; }
    QString x11StatusMessage() const override { return x11Status_; }

    void openShell(int columns, int rows, const QString &startupCommand) override {
        if (shell_) fail("SSH 终端已打开");
        shell_ = libssh2_channel_open_session(session_);
        if (!shell_) fail(quesail::trText(QStringLiteral("无法打开 SSH 终端：%1")).arg(lastError(session_)));
        checked(libssh2_channel_handle_extended_data2(shell_, LIBSSH2_CHANNEL_EXTENDED_DATA_MERGE),
                "无法合并终端输出");
        if (sshOptions_.x11Forwarding) {
            x11Target_ = resolveLocalX11Target(sshOptions_);
            if (!x11Target_.valid) {
                x11Active_ = false;
                x11Status_ = x11Target_.error;
            } else {
                if (void **abs = libssh2_session_abstract(session_)) *abs = this;
#if LIBSSH2_VERSION_NUM >= 0x010b01
                libssh2_session_callback_set2(session_, LIBSSH2_CALLBACK_X11,
                                              reinterpret_cast<libssh2_cb_generic *>(onX11Open));
#else
                libssh2_session_callback_set(session_, LIBSSH2_CALLBACK_X11,
                                             reinterpret_cast<void *>(onX11Open));
#endif
                const QByteArray cookie = generateX11MagicCookieHex();
                const int rc = libssh2_channel_x11_req_ex(
                    shell_, sshOptions_.x11SingleConnection ? 1 : 0,
                    "MIT-MAGIC-COOKIE-1", cookie.constData(), x11Target_.screen);
                if (rc == 0) {
                    x11Active_ = true;
                    x11Status_ = x11Target_.unixSocket
                        ? quesail::trText(QStringLiteral("X11 已转发 -> %1 (screen %2)")).arg(x11Target_.unixPath).arg(x11Target_.screen)
                        : quesail::trText(QStringLiteral("X11 已转发 -> %1:%2 (screen %3)"))
                              .arg(x11Target_.host).arg(x11Target_.port).arg(x11Target_.screen);
                } else {
                    x11Active_ = false;
                    x11Status_ = quesail::trText(QStringLiteral("X11 转发请求被服务端拒绝：%1")).arg(lastError(session_));
                }
            }
        }
        constexpr char terminal[] = "xterm-256color";
        // RFC 4254 VERASE followed by the TTY_OP_END opcode.
        constexpr char modes[] = {3, 0, 0, 0, 127, 0};
        checked(libssh2_channel_request_pty_ex(shell_, terminal, sizeof(terminal) - 1,
                modes, sizeof(modes), qMax(1, columns), qMax(1, rows), 0, 0),
                "服务器未分配 SSH 伪终端");
        if (startupCommand.trimmed().isEmpty()) checked(libssh2_channel_shell(shell_), "无法启动远程 Shell");
        else {
            if (startupCommand.size()>maxSshStartupCommand || startupCommand.contains(QChar(0)))
                fail("SSH 登录后命令无效或超过 4096 字符");
            const auto command = startupCommand.toUtf8() + "\nexec \"${SHELL:-/bin/sh}\" -i";
            checked(libssh2_channel_process_startup(shell_, "exec", 4, command.constData(), command.size()),
                    "无法执行 SSH 登录后命令");
        }
        libssh2_session_set_blocking(session_, 0);
    }

    void keepAlive() override {
        int next=0;
        const auto result=libssh2_keepalive_send(session_, &next);
        if (result!=LIBSSH2_ERROR_EAGAIN) checked(result,"SSH 会话已断开");
    }

    void resizeShell(int columns, int rows) override {
        columns_ = qMax(1, columns);
        rows_ = qMax(1, rows);
    }

    void sendShell(QByteArray bytes) override {
        if (shellFinished_) return;
        constexpr int maxPending = 1024 * 1024;
        if (bytes.size() > maxPending - queuedInput_.size() - currentWrite_.size())
            fail("终端发送缓冲区已满");
        queuedInput_.append(bytes);
    }

    SshShellOutput pollShell() override {
        SshShellOutput output;
        if (!shell_ || shellFinished_) {
            output.finished = true;
            return output;
        }
        keepAlive();
        if (columns_ > 0) {
            const auto result = libssh2_channel_request_pty_size(shell_, columns_, rows_);
            if (result != LIBSSH2_ERROR_EAGAIN) columns_ = 0;
        }
        if (currentWrite_.isEmpty() && !queuedInput_.isEmpty()) {
            currentWrite_ = queuedInput_.left(32768);
            queuedInput_.remove(0, currentWrite_.size());
            writeOffset_ = 0;
        }
        if (!currentWrite_.isEmpty() && !libssh2_channel_eof(shell_)) {
            const auto count = libssh2_channel_write(shell_, currentWrite_.constData() + writeOffset_,
                                                     currentWrite_.size() - writeOffset_);
            if (count > 0) {
                writeOffset_ += static_cast<int>(count);
                if (writeOffset_ == currentWrite_.size()) currentWrite_.clear();
            } else if (count != LIBSSH2_ERROR_EAGAIN) {
                checked(static_cast<int>(count), "无法发送终端输入");
            }
        }
        char buffer[16384];
        for (int i = 0; i < 4; ++i) {
            const auto count = libssh2_channel_read(shell_, buffer, sizeof(buffer));
            if (count > 0) {
                output.bytes.append(buffer, static_cast<int>(count));
                continue;
            }
            if (count != LIBSSH2_ERROR_EAGAIN) checked(static_cast<int>(count), "无法读取终端输出");
            if (!libssh2_channel_eof(shell_)) break;
            const auto status = libssh2_channel_wait_closed(shell_);
            if (status == LIBSSH2_ERROR_EAGAIN) break;
            output.exitStatus = libssh2_channel_get_exit_status(shell_);
            output.finished = shellFinished_ = true;
            break;
        }
        pumpX11Streams();
        return output;
    }

    SftpDirectory list(const QString &path) override {
        prepareSftp();
        const auto source = pathBytes(path);
        QByteArray resolved(32768, Qt::Uninitialized);
        const auto size = libssh2_sftp_symlink_ex(sftp_, source.constData(), source.size(),
            resolved.data(), resolved.size(), LIBSSH2_SFTP_REALPATH);
        checked(size, "无法解析远程目录");
        resolved.resize(size);
        auto file = openFile(resolved, 0, LIBSSH2_SFTP_OPENDIR);
        SftpDirectory result;
        result.path = QString::fromUtf8(resolved);
        char name[4096];
        for (int i = 0; i <= 10000; ++i) {
            LIBSSH2_SFTP_ATTRIBUTES attributes{};
            const auto count = libssh2_sftp_readdir_ex(file.get(), name, sizeof(name), nullptr, 0, &attributes);
            checked(count, "无法列出远程目录");
            if (count == 0) break;
            const QByteArray raw(name, count);
            const auto label = QString::fromUtf8(raw);
            if (label == "." || label == ".." || label.contains('/') || label.contains(QChar(0)) ||
                label.toUtf8() != raw) continue;
            if (i == 10000) { result.truncated = true; break; }
            SftpEntry entry;
            entry.name = label;
            if (attributes.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) {
                entry.directory = LIBSSH2_SFTP_S_ISDIR(attributes.permissions);
                entry.symlink = LIBSSH2_SFTP_S_ISLNK(attributes.permissions);
                entry.permissions = int(attributes.permissions & 07777);
            }
            if ((attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) && attributes.filesize <= std::numeric_limits<qint64>::max())
                entry.size = static_cast<qint64>(attributes.filesize);
            if (attributes.flags & LIBSSH2_SFTP_ATTR_ACMODTIME)
                entry.modified = QDateTime::fromSecsSinceEpoch(attributes.mtime);
            result.entries << entry;
        }
        return result;
    }

    void mkdir(const QString &path) override {
        prepareSftp();
        const auto remote = pathBytes(path);
        checked(libssh2_sftp_mkdir_ex(sftp_, remote.constData(), remote.size(), 0755), "无法创建远程目录");
    }
    void rename(const QString &path, const QString &destination) override {
        prepareSftp();
        const auto source = pathBytes(path), target = pathBytes(destination);
        checked(libssh2_sftp_rename_ex(sftp_, source.constData(), source.size(), target.constData(),
                                      target.size(), 0), "无法重命名远程项目");
    }
    void remove(const QString &path, bool directory) override {
        prepareSftp();
        const auto remote = pathBytes(path);
        if (directory)
            checked(libssh2_sftp_rmdir_ex(sftp_, remote.constData(), remote.size()), "无法删除远程目录");
        else
            unlink(remote);
    }

    void setPermissions(const QString &path, int expected, int permissions) override {
        const auto remote = pathBytes(path);
        const auto before = attributes(remote);
        if (!before || !(before->flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ||
            (!LIBSSH2_SFTP_S_ISDIR(before->permissions) && !regularFile(*before)) ||
            int(before->permissions & 07777) != expected)
            fail("权限或文件类型已变化，请刷新后再修改");
        LIBSSH2_SFTP_ATTRIBUTES update{};
        update.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
        update.permissions = (expected & 07000) | (permissions & 0777);
        checked(libssh2_sftp_stat_ex(sftp_, remote.constData(), remote.size(), LIBSSH2_SFTP_SETSTAT, &update),
                "无法修改远程权限");
    }

    SftpFileSnapshot readFile(const QString &path) override {
        const auto remote = pathBytes(path);
        const auto before = attributes(remote);
        if (!before) fail("远程文件不存在");
        const auto version = fileVersion(*before);
        if (before->filesize > 2 * 1024 * 1024) fail("只能打开不超过 2 MiB 的远程文件");
        auto file = openFile(remote, LIBSSH2_FXF_READ);
        auto contents = readRemote(file, qint64(before->filesize));
        if (fileVersion(handleAttributes(file)) != version) fail("远程文件在读取过程中发生变化");
        return {std::move(contents), qint64(before->mtime), int(before->permissions & 07777)};
    }

    std::optional<SftpFileSnapshot> saveFile(const QString &remote, const QByteArray &contents,
                                            const std::optional<SftpFileSnapshot> &expected,
                                            SftpFileSnapshot *savedVersion) override {
        if (contents.size() > 2 * 1024 * 1024) fail("只能保存不超过 2 MiB 的远程文件");
        const auto destination = pathBytes(remote);
        const auto temporary = remote.left(remote.lastIndexOf('/') + 1) +
            ".quesail-edit-" + QUuid::createUuid().toString(QUuid::Id128);
        const auto temporaryBytes = pathBytes(temporary);
        const auto before = attributes(destination);
        if (bool(before) != bool(expected))
            fail(expected ? "原文件已删除。请另存远程文件。" : "远程目标已存在，请选择另一个文件名");
        if (before && (!regularFile(*before) || (before->permissions & 07000)))
            fail("请选择没有特殊权限位的普通文件进行编辑");
        auto file = openFile(temporaryBytes, LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL);
        try {
            writeRemote(file, contents.constData(), contents.size());
            if (expected) {
                LIBSSH2_SFTP_ATTRIBUTES mode{};
                mode.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
                mode.permissions = expected->permissions & 0777;
                const auto staged = handleAttributes(file);
                if ((before->flags & LIBSSH2_SFTP_ATTR_UIDGID) &&
                    (before->uid != staged.uid || before->gid != staged.gid)) {
                    mode.flags |= LIBSSH2_SFTP_ATTR_UIDGID;
                    mode.uid = before->uid;
                    mode.gid = before->gid;
                }
                checked(libssh2_sftp_fsetstat(file.get(), &mode), "无法保留远程文件权限");
            }
            const auto staged = handleAttributes(file);
            fileVersion(staged);
            checked(libssh2_sftp_close_handle(file.release()), "无法完成远程编辑写入");
            const auto current = attributes(destination);
            if (current) {
                if (!expected) fail("远程目标已存在，请选择另一个文件名");
                auto latest = readFile(remote);
                if (latest.content != expected->content || latest.modified != expected->modified ||
                    latest.permissions != expected->permissions) {
                    unlink(temporaryBytes);
                    return latest;
                }
#if LIBSSH2_VERSION_NUM >= 0x010b01
                checked(libssh2_sftp_posix_rename_ex(sftp_, temporaryBytes.constData(), temporaryBytes.size(),
                            destination.constData(), destination.size()), "服务端无法原子替换远程文件");
#else
                fail("当前 libssh2 版本不支持原子替换。请另存远程文件。");
#endif
            } else {
                if (expected) fail("原文件已删除。请另存远程文件。");
                rename(temporary, remote);
            }
            if (savedVersion) *savedVersion = {contents, qint64(staged.mtime), int(staged.permissions & 07777)};
        } catch (...) {
            file.reset();
            libssh2_sftp_unlink_ex(sftp_, temporaryBytes.constData(), temporaryBytes.size());
            throw;
        }
        return std::nullopt;
    }

    bool authorizePublicKey(const QByteArray &publicKey) override {
        const auto fields = publicKeyFields(publicKey);
        if (fields.isEmpty()) fail("不支持此 OpenSSH 公钥");
        const auto home = list(".").path;
        const auto sshDir = home.endsWith('/') ? home + ".ssh" : home + "/.ssh";
        const auto sshDirBytes = pathBytes(sshDir);
        auto directory = attributes(sshDirBytes);
        if (!directory) {
            checked(libssh2_sftp_mkdir_ex(sftp_, sshDirBytes.constData(), sshDirBytes.size(), 0700),
                    "无法创建远程 .ssh 目录");
            directory = attributes(sshDirBytes);
        }
        if (!directory || !(directory->flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) ||
            !LIBSSH2_SFTP_S_ISDIR(directory->permissions) || (directory->permissions & 0022))
            fail("远程 .ssh 目录的类型或权限不适合写入公钥");
        const auto path = sshDir + "/authorized_keys";
        std::optional<SftpFileSnapshot> before;
        if (attributes(pathBytes(path))) {
            before = readFile(path);
            if (before->permissions & 0022) fail("请先修正远程 authorized_keys 的权限");
            for (const auto &line : before->content.split('\n')) {
                const auto text = line.simplified();
                if (text.isEmpty() || text.startsWith('#')) continue;
                // Also preserve restrictions on keys already present with authorized_keys options.
                const auto tokens = text.split(' ');
                for (int index = 1; index < tokens.size(); ++index)
                    if (tokens[index - 1] == fields[0] && tokens[index] == fields[1]) return false;
            }
        }
        auto updated = before ? before->content : QByteArray{};
        if (!updated.isEmpty() && !updated.endsWith('\n')) updated.append('\n');
        updated += fields[0] + ' ' + fields[1] + " Quesail\n";
        if (saveFile(path, updated, before, nullptr)) fail("authorized_keys 已被其他会话修改。请检查后重试。");
        return true;
    }

    SshExecResult execCommand(const QString &command, const Cancellation &cancel, qint64 maxBytes) override {
        if (command.contains(QChar::Null)) fail("远程命令包含非法空字符");
        checkCancelled(cancel);
        libssh2_session_set_blocking(session_, 1);
        LIBSSH2_CHANNEL *chan = libssh2_channel_open_session(session_);
        if (!chan) fail(quesail::trText(QStringLiteral("无法打开 SSH 命令通道：%1")).arg(lastError(session_)));
        struct ChannelGuard {
            LIBSSH2_SESSION *s;
            LIBSSH2_CHANNEL *c;
            ~ChannelGuard() {
                libssh2_session_set_blocking(s, 1);
                libssh2_channel_close(c);
                libssh2_channel_wait_closed(c);
                libssh2_channel_free(c);
            }
        } guard{session_, chan};
        const QByteArray cmdBytes = command.toUtf8();
        checked(libssh2_channel_exec(chan, cmdBytes.constData()), "执行远程命令失败");
        libssh2_session_set_blocking(session_, 0);
        SshExecResult result;
        QByteArray outBytes, errBytes;
        char buffer[16384];
        for (;;) {
            if (cancel && cancel->load()) {
                result.cancelled = true;
                break;
            }
            bool progressed = false;
            const auto nOut = libssh2_channel_read(chan, buffer, sizeof(buffer));
            if (nOut > 0) {
                progressed = true;
                if (outBytes.size() + nOut <= maxBytes) outBytes.append(buffer, int(nOut));
                else result.truncated = true;
            } else if (nOut < 0 && nOut != LIBSSH2_ERROR_EAGAIN) {
                checked(int(nOut), "读取命令输出失败");
            }
            const auto nErr = libssh2_channel_read_stderr(chan, buffer, sizeof(buffer));
            if (nErr > 0) {
                progressed = true;
                if (errBytes.size() + nErr <= maxBytes) errBytes.append(buffer, int(nErr));
                else result.truncated = true;
            } else if (nErr < 0 && nErr != LIBSSH2_ERROR_EAGAIN) {
                checked(int(nErr), "读取命令错误输出失败");
            }
            if (libssh2_channel_eof(chan)) {
                const auto waitRc = libssh2_channel_wait_closed(chan);
                if (waitRc != LIBSSH2_ERROR_EAGAIN) {
                    result.exitStatus = libssh2_channel_get_exit_status(chan);
                    break;
                }
            }
            if (!progressed)
                std::this_thread::sleep_for(std::chrono::milliseconds(12));
        }
        result.stdoutText = QString::fromUtf8(outBytes);
        result.stderrText = QString::fromUtf8(errBytes);
        return result;
    }

    void transferFile(bool uploading, const QString &local, const QString &remote, bool overwrite,
                      const QString &checkpointDirectory, bool restart,
                      const Cancellation &cancel, const SftpProgress &progress) override {
        checkCancelled(cancel);
        const QDir checkpoints(checkpointDirectory);
        if (!QDir().mkpath(checkpoints.absolutePath()) || QFileInfo(checkpoints.absolutePath()).isSymLink() ||
            !QFile::setPermissions(checkpoints.absolutePath(), QFileDevice::ReadOwner |
                QFileDevice::WriteOwner | QFileDevice::ExeOwner))
            fail("无法创建私有 SFTP 续传目录");
        const auto scope = QJsonDocument(QJsonArray{QString::fromUtf8(transferIdentity_), uploading, local, remote})
                               .toJson(QJsonDocument::Compact);
        const auto key = QString::fromLatin1(QCryptographicHash::hash(scope, QCryptographicHash::Sha256).toHex());
        const auto record = checkpoints.filePath(key + ".json");
        QLockFile lock(checkpoints.filePath(key + ".lock"));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0)) fail("此文件正在另一个会话中传输");
        QJsonObject state;
        const bool resuming = QFileInfo::exists(record);
        if (resuming) {
            QFile input(record);
            if (!input.open(QIODevice::ReadOnly) || input.size() > 4096) fail("无法读取 SFTP 续传记录");
            state = QJsonDocument::fromJson(input.readAll()).object();
        }
        QString id = state["id"].toString();
        if (resuming && (id.size() != 36 || QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id))
            fail("SFTP 续传记录无效");
        if (!resuming) id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const auto localPart = QFileInfo(local).absoluteDir().filePath(".quesail-download-" + id);
        const auto remotePart = remote.left(remote.lastIndexOf('/') + 1) + ".quesail-upload-" + id;
        const auto remotePartBytes = pathBytes(remotePart);
        const auto remoteBytes = pathBytes(remote);
        const auto localBefore = localVersion(local);
        const auto remoteBefore = attributes(remoteBytes);
        if (uploading && remoteBefore) fail("远程目标已存在，请选择另一个位置");
        if (!uploading && !remoteBefore) fail("远程源文件不存在");
        if (uploading && localBefore.isEmpty()) fail("本地源文件不存在");
        if (!uploading && !overwrite && !localBefore.isEmpty()) fail("本地目标已存在，请选择另一个位置");
        const auto remoteVersion = remoteBefore ? fileVersion(*remoteBefore) : QJsonArray{};
        const auto size = (uploading ? localBefore : remoteVersion).first().toString().toLongLong();

        if (resuming && restart) {
            if (uploading) {
                if (const auto part = attributes(remotePartBytes); part) {
                    if (!regularFile(*part)) fail("远程暂存路径已被占用");
                    unlink(remotePartBytes);
                }
            } else if (QFileInfo::exists(localPart) && !QFile::remove(localPart)) {
                fail("无法删除本地暂存文件");
            }
            if (!QFile::remove(record)) fail("无法删除 SFTP 续传记录");
        }
        if (!resuming || restart) {
            QSaveFile output(record);
            const auto json = QJsonDocument(QJsonObject{{"id", id}, {"local", localBefore}, {"remote", remoteVersion}})
                                  .toJson(QJsonDocument::Compact);
            if (!output.open(QIODevice::WriteOnly) ||
                !output.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner) ||
                output.write(json) != json.size() || !output.commit())
                fail("无法保存 SFTP 续传记录");
        } else if (state["local"].toArray() != localBefore || state["remote"].toArray() != remoteVersion) {
            fail("源文件或目标自上次传输后已变化。请重新检查后选择重新传输。");
        }

        QFile localFile(uploading ? local : localPart);
        if (!uploading && QFileInfo(localPart).isSymLink()) fail("本地暂存文件是符号链接");
        if (uploading) {
            if (!localFile.open(QIODevice::ReadOnly)) fail(localFile.errorString());
        } else {
            const bool existing = resuming && !restart && QFileInfo::exists(localPart);
            if (!localFile.open(QIODevice::ReadWrite | (existing ? QIODevice::ExistingOnly : QIODevice::NewOnly)) ||
                !localFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
                fail(quesail::trText(QStringLiteral("无法打开本地暂存文件：%1")).arg(localFile.errorString()));
        }
        const auto partial = uploading ? attributes(remotePartBytes) : std::nullopt;
        if (partial && (!resuming || restart)) fail("远程暂存路径已被占用");
        qint64 offset = uploading ? (partial ? fileVersion(*partial).first().toString().toLongLong() : 0)
                                  : localFile.size();
        if (offset > size) fail("暂存文件超过源文件大小。请选择重新传输。");
        auto remoteFile = uploading
            ? openFile(remotePartBytes, LIBSSH2_FXF_READ | LIBSSH2_FXF_WRITE |
                      (partial ? 0 : LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL))
            : openFile(remoteBytes, LIBSSH2_FXF_READ);
        if (!uploading && fileVersion(handleAttributes(remoteFile)) != remoteVersion)
            fail("远程源文件已变化");
        positionTransfer(remoteFile, localFile, offset, cancel);
        if (progress) progress(offset);

        char buffer[65536];
        while (offset < size) {
            checkCancelled(cancel);
            const auto limit = qMin(qint64(sizeof(buffer)), size - offset);
            const auto count = uploading ? localFile.read(buffer, limit)
                                         : qint64(libssh2_sftp_read(remoteFile.get(), buffer, limit));
            if (count <= 0) fail(uploading ? quesail::trText(QStringLiteral("本地源文件已变化或无法读取"))
                                           : quesail::trText(QStringLiteral("远程源文件已变化或无法读取：%1")).arg(lastError(session_)));
            if (uploading) writeRemote(remoteFile, buffer, count, cancel);
            else if (localFile.write(buffer, count) != count) fail(localFile.errorString());
            offset += count;
            if (progress) progress(offset);
        }
        checkCancelled(cancel);
        if (localVersion(local) != localBefore) fail("本地文件在传输时已变化");
        const auto end = handleAttributes(remoteFile);
        if (uploading ? end.filesize != quint64(size) : fileVersion(end) != remoteVersion)
            fail("文件大小或版本在传输过程中已变化");
        checked(libssh2_sftp_close_handle(remoteFile.release()), "无法完成远程传输");
        if (uploading) {
            rename(remotePart, remote);
        } else {
            if (!localFile.flush()) fail(localFile.errorString());
            if (overwrite && !localBefore.isEmpty()) {
                QSaveFile replacement(local);
                if (!replacement.open(QIODevice::WriteOnly) || !localFile.seek(0)) fail("无法准备本地目标文件");
                for (;;) {
                    checkCancelled(cancel);
                    const auto count = localFile.read(buffer, sizeof(buffer));
                    if (count == 0) break;
                    if (count < 0 || replacement.write(buffer, count) != count) fail("无法保存本地目标文件");
                }
                if (localVersion(local) != localBefore || !replacement.commit()) fail("本地目标已变化或无法替换");
                localFile.remove();
            } else {
                localFile.close();
                if (!localFile.rename(local)) fail(quesail::trText(QStringLiteral("无法保存本地文件：%1")).arg(localFile.errorString()));
            }
        }
        QFile::remove(record);
    }
    void download(const QString &remote, const QString &local, const Cancellation &cancel,
                  const SftpProgress &progress, bool overwrite) override {
        auto source = openFile(pathBytes(remote), LIBSSH2_FXF_READ);
        LIBSSH2_SFTP_ATTRIBUTES attrs{};
        checked(libssh2_sftp_fstat(source.get(), &attrs), "无法读取远程文件属性");
        if ((attrs.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && !LIBSSH2_SFTP_S_ISREG(attrs.permissions))
            fail("请选择常规文件下载");
        if (QFileInfo(local).isSymLink()) fail("下载目标是符号链接");
        QTemporaryFile temporary(QFileInfo(local).absoluteDir().filePath(".quesail-download-XXXXXX"));
        QSaveFile replacement(local);
        QFileDevice &target = overwrite ? static_cast<QFileDevice&>(replacement) : static_cast<QFileDevice&>(temporary);
        const bool opened = overwrite ? replacement.open(QIODevice::WriteOnly) : temporary.open();
        if (!opened) fail(target.errorString());
        char buffer[65536];
        qint64 bytes = 0;
        for (;;) {
            checkCancelled(cancel);
            const auto count = libssh2_sftp_read(source.get(), buffer, sizeof(buffer));
            checked(static_cast<int>(count), "下载失败");
            if (!count) break;
            if (target.write(buffer, count) != count) fail(target.errorString());
            bytes += count;
            if (progress) progress(bytes);
        }
        checkCancelled(cancel);
        if (overwrite) {
            if (QFileInfo(local).isSymLink() || !replacement.commit()) fail(quesail::trText(QStringLiteral("无法替换本地文件：%1")).arg(target.errorString()));
        } else {
            if (!temporary.flush()) fail(temporary.errorString());
            temporary.close();
            if (!temporary.rename(local)) fail(quesail::trText(QStringLiteral("无法保存下载文件：%1")).arg(temporary.errorString()));
            temporary.setAutoRemove(false);
        }
    }
    void upload(const QString &local, const QString &remote, const Cancellation &cancel,
                const SftpProgress &progress) override {
        QFile source(local);
        if (!QFileInfo(source).isFile()) fail("请选择要上传的本地文件");
        if (!source.open(QIODevice::ReadOnly)) fail(source.errorString());
        const auto temporary = remote.left(remote.lastIndexOf('/') + 1) +
            ".quesail-upload-" + QUuid::createUuid().toString(QUuid::Id128);
        const auto temporaryBytes = pathBytes(temporary);
        checkCancelled(cancel);
        auto target = openFile(temporaryBytes, LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL);
        try {
            char buffer[65536];
            qint64 bytes = 0;
            for (;;) {
                checkCancelled(cancel);
                const auto read = source.read(buffer, sizeof(buffer));
                if (read < 0) fail(source.errorString());
                if (!read) break;
                for (qint64 offset = 0; offset < read;) {
                    checkCancelled(cancel);
                    const auto written = libssh2_sftp_write(target.get(), buffer + offset, read - offset);
                    if (written <= 0) fail(quesail::trText(QStringLiteral("上传失败：%1")).arg(lastError(session_)));
                    offset += written;
                    bytes += written;
                }
                if (progress) progress(bytes);
            }
            checkCancelled(cancel);
            checked(libssh2_sftp_close_handle(target.release()), "无法完成上传");
            rename(temporary, remote);
        } catch (...) {
            target.reset();
            libssh2_sftp_unlink_ex(sftp_, temporaryBytes.constData(), temporaryBytes.size());
            throw;
        }
    }
};

class WorkerChannel final : public SshWorkerChannel {
    OwnedSocket socket_;
    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_CHANNEL *channel_ = nullptr;
    QByteArray pending_;

    void release() {
        shutdownSocket(socket_.value);
        if (session_) libssh2_session_set_blocking(session_,1);
        if (channel_) libssh2_channel_free(std::exchange(channel_,nullptr));
        if (session_) libssh2_session_free(std::exchange(session_,nullptr));
    }

    void poll(int milliseconds) {
        fd_set readable,writable;
        FD_ZERO(&readable);
        FD_ZERO(&writable);
        const auto directions=libssh2_session_block_directions(session_);
        FD_SET(socket_.value,&readable);
        if (directions & LIBSSH2_SESSION_BLOCK_OUTBOUND) FD_SET(socket_.value,&writable);
        timeval duration{milliseconds/1000,(milliseconds%1000)*1000};
        select(int(socket_.value)+1,&readable,&writable,nullptr,&duration);
    }

    void write(const QByteArray &data,QDeadlineTimer &deadline) {
        qsizetype size=0;
        while (size<data.size()) {
            if (deadline.hasExpired()) fail("SQLite SSH Worker 写入超时");
            const auto written=libssh2_channel_write(channel_,data.constData()+size,data.size()-size);
            if (written>0) size+=written;
            else if (written==LIBSSH2_ERROR_EAGAIN) poll(25);
            else fail("SQLite SSH Worker 连接已断开");
        }
    }

public:
    explicit WorkerChannel(const ConnectionProfile &p) {
        try {
            startSsh(p,socket_.value,session_);
            channel_=libssh2_channel_open_session(session_);
            const auto previous = previousProductName().toLower().toLatin1() + "-sqlite-worker";
            const auto worker = QByteArray("if command -v quesail-sqlite-worker >/dev/null 2>&1; then exec ") +
                sqlite_worker::command + "; else exec " + previous + " --stdio-v1; fi";
            if (!channel_ || libssh2_channel_exec(channel_, worker.constData()))
                fail("无法在远端启动 quesail-sqlite-worker");
            libssh2_channel_handle_extended_data2(channel_,LIBSSH2_CHANNEL_EXTENDED_DATA_IGNORE);
            libssh2_session_set_blocking(session_,0);
        } catch (...) {
            release();
            throw;
        }
    }

    ~WorkerChannel() override { release(); }

    QByteArray exchange(const QByteArray &request,const QByteArray &stop,
                        const Cancellation &cancel,int timeoutMs) override {
        QDeadlineTimer deadline(timeoutMs);
        bool stopping=false;
        QByteArray chunk(64*1024,Qt::Uninitialized);
        try {
            write(request,deadline);
            for (;;) {
                if (cancel && cancel->load() && !stopping && !stop.isEmpty()) {
                    stopping=true;
                    deadline=QDeadlineTimer(3000);
                    write(stop,deadline);
                }
                if (const auto end=pending_.indexOf('\n'); end>=0) {
                    const auto reply=pending_.left(end);
                    pending_.remove(0,end+1);
                    return reply;
                }
                if (deadline.hasExpired()) fail("SQLite SSH Worker 响应超时");
                const auto count=libssh2_channel_read(channel_,chunk.data(),chunk.size());
                if (count>0) {
                    pending_.append(chunk.constData(),count);
                    if (pending_.size()>sqlite_worker::maxReplyBytes)
                        fail("SQLite SSH Worker 响应超过上限");
                    continue;
                }
                if ((count<0 && count!=LIBSSH2_ERROR_EAGAIN) || libssh2_channel_eof(channel_))
                    fail("SQLite SSH Worker 连接已断开，请检查远端程序");
                poll(25);
            }
        } catch (...) {
            release();
            throw;
        }
    }
};

class Tunnel final:public SshTunnel {
    JumpRoute route_;
    Socket socket_=invalid,listener_=invalid;LIBSSH2_SESSION* session_=nullptr;std::thread io_;std::atomic_bool stop_{false}, active_{false};int port_=0;QByteArray remote_;int remotePort_;
    struct Stream {Socket socket=invalid;LIBSSH2_CHANNEL* channel=nullptr;QByteArray incoming,outgoing,writing;int written=0;bool clientEOF=false,remoteEOF=false,eofSent=false;};
    void loop(Stream initial){std::vector<Stream> streams;std::vector<LIBSSH2_CHANNEL*> closing;QElapsedTimer keepTimer;keepTimer.start();QByteArray scratch(64*1024,Qt::Uninitialized);
        if (initial.socket!=invalid) streams.push_back(std::move(initial));
        while(!stop_){if(keepTimer.elapsed()>1000){int next=0;libssh2_keepalive_send(session_,&next);keepTimer.restart();}for(auto it=closing.begin();it!=closing.end();){if(libssh2_channel_free(*it)!=LIBSSH2_ERROR_EAGAIN)it=closing.erase(it);else ++it;}fd_set readable,writable;FD_ZERO(&readable);FD_ZERO(&writable);if(listener_!=invalid) FD_SET(listener_,&readable);FD_SET(socket_,&readable);if(libssh2_session_block_directions(session_) & LIBSSH2_SESSION_BLOCK_OUTBOUND) FD_SET(socket_,&writable);int maxfd=listener_==invalid?int(socket_):int(qMax(listener_,socket_));bool pending=false;
            for(const auto& s:streams){if(!s.clientEOF && s.incoming.size()+s.writing.size()<1024*1024)FD_SET(s.socket,&readable);if(!s.outgoing.isEmpty())FD_SET(s.socket,&writable);maxfd=qMax(maxfd,int(s.socket));pending|=!s.incoming.isEmpty() || !s.writing.isEmpty() || !s.channel;}
            timeval timeout{0,pending?2000:20000};int ready=select(maxfd+1,&readable,&writable,nullptr,&timeout);if(ready<0){if(stop_)break;continue;}
            if(listener_!=invalid && FD_ISSET(listener_,&readable)){auto client=::accept(listener_,nullptr,nullptr);if(client!=invalid){if(streams.size()>=4 || !selectable(client))closeSocket(client);else{nonblocking(client);Stream s;s.socket=client;streams.push_back(std::move(s));}}}
            bool opening=false;for(auto& s:streams){if(!s.channel && !opening){s.channel=libssh2_channel_direct_tcpip_ex(session_,remote_.constData(),remotePort_,"127.0.0.1",0);if(!s.channel){if(libssh2_session_last_errno(session_)!=LIBSSH2_ERROR_EAGAIN){s.clientEOF=s.remoteEOF=true;}else opening=true;}}
                if(!s.channel)continue;
                if(!s.clientEOF && s.incoming.size()+s.writing.size()<1024*1024 && FD_ISSET(s.socket,&readable)){int n=::recv(s.socket,scratch.data(),scratch.size(),0);if(n>0)s.incoming.append(scratch.constData(),n);else if(n==0 || !again(socketError()))s.clientEOF=true;}
                if(s.writing.isEmpty() && !s.incoming.isEmpty()){s.writing=s.incoming.left(64*1024);s.incoming.remove(0,s.writing.size());s.written=0;}
                if(!s.writing.isEmpty()){auto n=libssh2_channel_write(s.channel,s.writing.constData()+s.written,s.writing.size()-s.written);if(n>0){s.written+=n;if(s.written==s.writing.size()){s.writing.clear();s.written=0;}}else if(n!=LIBSSH2_ERROR_EAGAIN){s.clientEOF=s.remoteEOF=true;s.incoming.clear();s.writing.clear();}}
                if(s.clientEOF && s.incoming.isEmpty() && s.writing.isEmpty() && !s.eofSent)s.eofSent=libssh2_channel_send_eof(s.channel)==0;
                for(int attempt=0;attempt<8 && s.outgoing.size()<1024*1024;++attempt){auto n=libssh2_channel_read(s.channel,scratch.data(),scratch.size());if(n>0)s.outgoing.append(scratch.constData(),n);else{if(n!=LIBSSH2_ERROR_EAGAIN && n<0)s.remoteEOF=true;break;}}
                s.remoteEOF|=libssh2_channel_eof(s.channel)!=0;
                if(!s.outgoing.isEmpty()){int n=::send(s.socket,s.outgoing.constData(),s.outgoing.size(),0);if(n>0)s.outgoing.remove(0,n);else if(n<0 && !again(socketError())){s.clientEOF=true;s.outgoing.clear();}}
                if(s.remoteEOF && s.outgoing.isEmpty())s.clientEOF=true;
            }
            for(auto it=streams.begin();it!=streams.end();){if(it->clientEOF && it->remoteEOF && it->incoming.isEmpty() && it->writing.isEmpty() && it->outgoing.isEmpty()){if(it->channel && libssh2_channel_free(it->channel)==LIBSSH2_ERROR_EAGAIN)closing.push_back(it->channel);closeSocket(it->socket);it=streams.erase(it);}else ++it;}
            if((listener_==invalid && streams.empty()) || libssh2_session_last_errno(session_)==LIBSSH2_ERROR_SOCKET_DISCONNECT)break;
        }
        for(auto* channel:closing)libssh2_channel_free(channel);
        for(auto& s:streams){if(s.channel)libssh2_channel_free(s.channel);shutdownSocket(s.socket);closeSocket(s.socket);}
    }
public:
    explicit Tunnel(const ConnectionProfile& p, int localPort):remote_(p.host.toUtf8()),remotePort_(p.port) {
        try {
            route_.connect(p,socket_,session_);
            libssh2_session_set_blocking(session_,0);
            listener_=::socket(AF_INET,SOCK_STREAM,0);if(!selectable(listener_))fail("无法创建本地隧道监听");sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=htons(localPort);if(::bind(listener_,reinterpret_cast<sockaddr*>(&address),sizeof(address)) || ::listen(listener_,4))fail("无法打开本地隧道端口");
#ifdef Q_OS_WIN
            int length=sizeof(address);
#else
            socklen_t length=sizeof(address);
#endif
            if(getsockname(listener_,reinterpret_cast<sockaddr*>(&address),&length))fail("无法获取本地隧道端口");port_=ntohs(address.sin_port);nonblocking(listener_);startRelay({});
        }catch(...){if(session_)libssh2_session_free(session_);closeSocket(listener_);closeSocket(socket_);throw;}
    }
    Tunnel(const ConnectionProfile &hop, OwnedSocket &upstream, OwnedSocket &relay,
           const SshConnectionOptions &target):remote_(target.host.toUtf8()),remotePort_(target.port) {
        try {
            startSsh(hop, socket_, session_, upstream.release());
            auto *channel=libssh2_channel_direct_tcpip_ex(session_, remote_.constData(), remotePort_, "127.0.0.1", 0);
            if (!channel) fail(quesail::trText(QStringLiteral("跳板无法转发到 %1：%2")).arg(target.host, lastError(session_)));
            libssh2_session_set_blocking(session_,0);
            Stream stream;
            stream.socket=relay.value;
            stream.channel=channel;
            startRelay(std::move(stream));
            relay.release();
        } catch (...) {
            shutdownSocket(socket_);
            if (session_) libssh2_session_free(session_);
            closeSocket(socket_);
            throw;
        }
    }
    ~Tunnel()override{stop_=true;shutdownSocket(socket_);if(io_.joinable())io_.join();if(session_)libssh2_session_free(session_);closeSocket(listener_);closeSocket(socket_);}
    int port()const override{return port_;}
    bool active() const override { return active_; }
private:
    void startRelay(Stream stream) {
        active_=true;
        io_=std::thread([this, stream=std::move(stream)]() mutable {
            try { loop(std::move(stream)); } catch (...) { shutdownSocket(socket_); }
            active_=false;
        });
    }
};

void connectPrivateRelay(OwnedSocket &client, OwnedSocket &relay) {
#ifdef Q_OS_WIN
    OwnedSocket listener(::socket(AF_INET,SOCK_STREAM,0));
    if (!selectable(listener.value)) fail("无法创建 SSH 跳板转发");
    int exclusive=1;
    setsockopt(listener.value,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&exclusive),sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    int length=sizeof(address);
    if (::bind(listener.value,reinterpret_cast<sockaddr*>(&address),length) || ::listen(listener.value,1) ||
        getsockname(listener.value,reinterpret_cast<sockaddr*>(&address),&length)) fail("无法创建 SSH 跳板转发");
    client.value=connectSocket("127.0.0.1",ntohs(address.sin_port),3);
    sockaddr_in clientAddress{}, peer{};
    length=sizeof(clientAddress);
    if (getsockname(client.value,reinterpret_cast<sockaddr*>(&clientAddress),&length)) fail("无法验证 SSH 跳板转发");
    length=sizeof(peer);
    relay.value=::accept(listener.value,reinterpret_cast<sockaddr*>(&peer),&length);
    if (peer.sin_port!=clientAddress.sin_port || peer.sin_addr.s_addr!=clientAddress.sin_addr.s_addr)
        fail("SSH 跳板转发连接校验失败");
#else
    Socket sockets[2];
    if (::socketpair(AF_UNIX,SOCK_STREAM,0,sockets)) fail("无法创建 SSH 跳板转发");
    client.value=sockets[0];
    relay.value=sockets[1];
    if (fcntl(client.value,F_SETFD,FD_CLOEXEC)<0 || fcntl(relay.value,F_SETFD,FD_CLOEXEC)<0)
        fail("无法隔离 SSH 跳板套接字");
#endif
    if (!selectable(client.value) || !selectable(relay.value)) fail("SSH 跳板连接达到系统上限");
    nonblocking(client.value);
    nonblocking(relay.value);
}

QString endpoint(const SshConnectionOptions &ssh) {
    return QString("%1@%2:%3").arg(ssh.user,ssh.host).arg(ssh.port);
}

void JumpRoute::connect(const ConnectionProfile &profile, Socket &socket, LIBSSH2_SESSION *&session,
                        const Cancellation &cancel, const std::function<void(int)> &connecting) {
    const auto &jumps=profile.sshJumps;
    if ((!profile.ssh.jumpIds.isEmpty() && jumps.isEmpty()) || jumps.size()>maxSshJumpHosts) fail("SSH 跳板配置尚未解析");
    auto check=[&] { if (cancel && cancel->load()) fail("SSH 连接已取消"); };
    OwnedSocket upstream;
    for (int index=0;index<=jumps.size();++index) {
        check();
        const bool target=index==jumps.size();
        const auto &options=target?profile.ssh:jumps.at(index);
        if (connecting) connecting(index);
        check();
        try {
            if (target) startSsh(profile,socket,session,upstream.release());
            else {
                ConnectionProfile hop;
                hop.driver=DatabaseKind::Ssh;
                hop.ssh=options;
                hop.ssh.jumpIds.clear();
                hop.advanced=profile.advanced;
                validateConnectionOptions(hop);
                OwnedSocket client,relay;
                // The first hop initializes Winsock before the private relay is created.
                if (!index) ensureSshInitialized();
                connectPrivateRelay(client,relay);
                hops_.push_back(std::make_unique<Tunnel>(hop,upstream,relay,
                    index+1==jumps.size()?profile.ssh:jumps.at(index+1)));
                upstream.value=client.release();
            }
        } catch (SshHostKeyError &error) {
            error.hop=target?-1:index;
            throw;
        } catch (const std::exception &error) {
            if (jumps.isEmpty()) throw;
            const auto stage=target?QStringLiteral("目标"):QString("第 %1 跳").arg(index+1);
            fail(QString("%1 %2：%3").arg(stage,endpoint(options),QString::fromUtf8(error.what())));
        }
    }
    check();
}

class PortForwardRunner final : public SshPortForwardHandle {
    JumpRoute route_;
    Socket socket_ = invalid, listener_ = invalid;
    LIBSSH2_SESSION *session_ = nullptr;
    LIBSSH2_LISTENER *remoteListener_ = nullptr;
    SshPortForwardRule rule_;
    int boundPort_ = 0;
    std::thread io_;
    std::atomic_bool stop_{false}, active_{false};
    mutable std::mutex statusMutex_;
    QString statusText_, errorText_;

    enum class StreamStage { Direct, SocksGreeting, SocksRequest, SocksReady };
    struct Stream {
        Socket socket = invalid;
        LIBSSH2_CHANNEL *channel = nullptr;
        QByteArray incoming, outgoing, writing, socksBuf;
        int written = 0;
        bool clientEOF = false, remoteEOF = false, eofSent = false;
        StreamStage stage = StreamStage::Direct;
        QString dstHost;
        int dstPort = 0;
    };

    void setStatus(const QString &status, const QString &error = {}) {
        std::lock_guard<std::mutex> lock(statusMutex_);
        statusText_ = status;
        if (!error.isEmpty()) errorText_ = error;
    }

    static bool tryAdvanceSocks5(Stream &s) {
        if (s.stage == StreamStage::SocksGreeting) {
            if (s.socksBuf.size() < 2) return true;
            const auto *b = reinterpret_cast<const unsigned char *>(s.socksBuf.constData());
            if (b[0] != 5) return false;
            const int nmethods = b[1];
            if (s.socksBuf.size() < 2 + nmethods) return true;
            bool supportsNoAuth = false;
            for (int i = 0; i < nmethods; ++i) {
                if (b[2 + i] == 0x00) supportsNoAuth = true;
            }
            s.socksBuf.remove(0, 2 + nmethods);
            if (!supportsNoAuth) {
                s.outgoing.append(QByteArray("\x05\xff", 2));
                s.clientEOF = true;
                return false;
            }
            s.outgoing.append(QByteArray("\x05\x00", 2));
            s.stage = StreamStage::SocksRequest;
        }
        if (s.stage == StreamStage::SocksRequest) {
            if (s.socksBuf.size() < 4) return true;
            const auto *b = reinterpret_cast<const unsigned char *>(s.socksBuf.constData());
            if (b[0] != 5 || b[1] != 1) {
                s.outgoing.append(QByteArray("\x05\x07\x00\x01\x00\x00\x00\x00\x00\x00", 10));
                s.clientEOF = true;
                return false;
            }
            const int atyp = b[3];
            int headerLen = 0;
            QString host;
            if (atyp == 1) {
                headerLen = 4 + 4 + 2;
                if (s.socksBuf.size() < headerLen) return true;
                host = QStringLiteral("%1.%2.%3.%4").arg(b[4]).arg(b[5]).arg(b[6]).arg(b[7]);
            } else if (atyp == 3) {
                if (s.socksBuf.size() < 5) return true;
                const int domLen = b[4];
                headerLen = 5 + domLen + 2;
                if (s.socksBuf.size() < headerLen) return true;
                host = QString::fromUtf8(s.socksBuf.constData() + 5, domLen);
            } else if (atyp == 4) {
                headerLen = 4 + 16 + 2;
                if (s.socksBuf.size() < headerLen) return true;
                Q_IPV6ADDR addr6{};
                std::memcpy(addr6.c, b + 4, 16);
                host = QHostAddress(addr6).toString();
            } else {
                s.outgoing.append(QByteArray("\x05\x08\x00\x01\x00\x00\x00\x00\x00\x00", 10));
                s.clientEOF = true;
                return false;
            }
            const int port = (int(b[headerLen - 2]) << 8) | int(b[headerLen - 1]);
            s.socksBuf.remove(0, headerLen);
            if (!s.socksBuf.isEmpty()) {
                s.incoming.append(s.socksBuf);
                s.socksBuf.clear();
            }
            s.dstHost = host;
            s.dstPort = port;
            s.stage = StreamStage::SocksReady;
        }
        return true;
    }

    Socket createLocalListener(const QString &bindHost, int requestedPort, int &outPort) {
        QHostAddress addr;
        const QString effective = bindHost.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : bindHost.trimmed();
        if (!addr.setAddress(effective)) fail(quesail::trText(QStringLiteral("无效绑定地址：%1")).arg(effective));
        const int family = addr.protocol() == QAbstractSocket::IPv6Protocol ? AF_INET6 : AF_INET;
        OwnedSocket fd(::socket(family, SOCK_STREAM, 0));
        if (!selectable(fd.value)) fail("无法创建本地转发监听套接字");
        int reuse = 1;
        setsockopt(fd.value, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
        sockaddr_storage storage{};
        int addrLen = 0;
        if (family == AF_INET6) {
            auto *a6 = reinterpret_cast<sockaddr_in6 *>(&storage);
            a6->sin6_family = AF_INET6;
            a6->sin6_port = htons(quint16(requestedPort));
            const auto bytes = addr.toIPv6Address();
            std::memcpy(&a6->sin6_addr, bytes.c, 16);
            addrLen = sizeof(sockaddr_in6);
        } else {
            auto *a4 = reinterpret_cast<sockaddr_in *>(&storage);
            a4->sin_family = AF_INET;
            a4->sin_port = htons(quint16(requestedPort));
            a4->sin_addr.s_addr = htonl(addr.toIPv4Address());
            addrLen = sizeof(sockaddr_in);
        }
        if (::bind(fd.value, reinterpret_cast<sockaddr *>(&storage), addrLen) != 0 || ::listen(fd.value, 8) != 0)
            fail(quesail::trText(QStringLiteral("无法监听本地端口 %1:%2")).arg(effective).arg(requestedPort));
#ifdef Q_OS_WIN
        int nameLen = sizeof(storage);
#else
        socklen_t nameLen = sizeof(storage);
#endif
        if (getsockname(fd.value, reinterpret_cast<sockaddr *>(&storage), &nameLen) != 0)
            fail("无法获取监听端口");
        outPort = family == AF_INET6
            ? int(ntohs(reinterpret_cast<sockaddr_in6 *>(&storage)->sin6_port))
            : int(ntohs(reinterpret_cast<sockaddr_in *>(&storage)->sin_port));
        nonblocking(fd.value);
        return fd.release();
    }

    void loop() {
        std::vector<Stream> streams;
        std::vector<LIBSSH2_CHANNEL *> closing;
        QElapsedTimer keepTimer;
        keepTimer.start();
        QByteArray scratch(64 * 1024, Qt::Uninitialized);
        while (!stop_) {
            if (keepTimer.elapsed() > 1000) {
                int next = 0;
                const int kr = libssh2_keepalive_send(session_, &next);
                if (kr < 0 && kr != LIBSSH2_ERROR_EAGAIN) {
                    setStatus("已断开", lastError(session_));
                    break;
                }
                keepTimer.restart();
            }
            for (auto it = closing.begin(); it != closing.end();) {
                if (libssh2_channel_free(*it) != LIBSSH2_ERROR_EAGAIN) it = closing.erase(it);
                else ++it;
            }
            fd_set readable, writable;
            FD_ZERO(&readable);
            FD_ZERO(&writable);
            if (listener_ != invalid) FD_SET(listener_, &readable);
            FD_SET(socket_, &readable);
            if (libssh2_session_block_directions(session_) & LIBSSH2_SESSION_BLOCK_OUTBOUND)
                FD_SET(socket_, &writable);
            int maxfd = listener_ == invalid ? int(socket_) : int(qMax(listener_, socket_));
            bool pending = (rule_.mode == SshForwardMode::Remote);
            for (const auto &s : streams) {
                if (s.socket != invalid) {
                    if (!s.clientEOF && s.incoming.size() + s.writing.size() + s.socksBuf.size() < 1024 * 1024)
                        FD_SET(s.socket, &readable);
                    if (!s.outgoing.isEmpty()) FD_SET(s.socket, &writable);
                    maxfd = qMax(maxfd, int(s.socket));
                }
                pending |= !s.incoming.isEmpty() || !s.writing.isEmpty() ||
                           (!s.channel && s.stage == StreamStage::Direct) ||
                           (!s.channel && s.stage == StreamStage::SocksReady);
            }
            timeval timeout{0, pending ? 4000 : 20000};
            const int ready = select(maxfd + 1, &readable, &writable, nullptr, &timeout);
            if (ready < 0) {
                if (stop_) break;
                continue;
            }
            if (listener_ != invalid && FD_ISSET(listener_, &readable)) {
                auto client = ::accept(listener_, nullptr, nullptr);
                if (client != invalid) {
                    if (streams.size() >= 16 || !selectable(client)) {
                        closeSocket(client);
                    } else {
                        nonblocking(client);
                        Stream s;
                        s.socket = client;
                        if (rule_.mode == SshForwardMode::Dynamic) {
                            s.stage = StreamStage::SocksGreeting;
                        } else {
                            s.stage = StreamStage::Direct;
                            s.dstHost = rule_.targetHost;
                            s.dstPort = rule_.targetPort;
                        }
                        streams.push_back(std::move(s));
                    }
                }
            }
            if (remoteListener_) {
                if (LIBSSH2_CHANNEL *incomingChan = libssh2_channel_forward_accept(remoteListener_)) {
                    if (streams.size() >= 16) {
                        libssh2_channel_free(incomingChan);
                    } else {
                        Socket localSock = invalid;
                        try {
                            localSock = connectSocket(rule_.targetHost, rule_.targetPort, 3);
                            nonblocking(localSock);
                        } catch (...) {
                            localSock = invalid;
                        }
                        if (localSock == invalid || !selectable(localSock)) {
                            closeSocket(localSock);
                            libssh2_channel_free(incomingChan);
                        } else {
                            Stream s;
                            s.socket = localSock;
                            s.channel = incomingChan;
                            s.stage = StreamStage::Direct;
                            streams.push_back(std::move(s));
                        }
                    }
                }
            }
            bool opening = false;
            for (auto &s : streams) {
                if (s.stage == StreamStage::SocksGreeting || s.stage == StreamStage::SocksRequest) {
                    if (!s.clientEOF && s.socket != invalid && FD_ISSET(s.socket, &readable)) {
                        const int n = ::recv(s.socket, scratch.data(), scratch.size(), 0);
                        if (n > 0) s.socksBuf.append(scratch.constData(), n);
                        else if (n == 0 || !again(socketError())) s.clientEOF = true;
                    }
                    if (!tryAdvanceSocks5(s)) s.remoteEOF = true;
                    if (!s.outgoing.isEmpty() && s.socket != invalid) {
                        const int n = ::send(s.socket, s.outgoing.constData(), s.outgoing.size(), 0);
                        if (n > 0) s.outgoing.remove(0, n);
                    }
                    if (s.stage != StreamStage::SocksReady) continue;
                }
                if (!s.channel && !opening && (s.stage == StreamStage::Direct || s.stage == StreamStage::SocksReady)) {
                    const QByteArray targetHost = s.dstHost.toUtf8();
                    const QByteArray bindHost = (rule_.bindHost.isEmpty() ? QStringLiteral("127.0.0.1") : rule_.bindHost).toUtf8();
                    s.channel = libssh2_channel_direct_tcpip_ex(session_, targetHost.constData(), s.dstPort,
                                                                bindHost.constData(), boundPort_);
                    if (!s.channel) {
                        const int err = libssh2_session_last_errno(session_);
                        if (err != LIBSSH2_ERROR_EAGAIN) {
                            if (rule_.mode == SshForwardMode::Dynamic)
                                s.outgoing.append(QByteArray("\x05\x05\x00\x01\x00\x00\x00\x00\x00\x00", 10));
                            s.clientEOF = s.remoteEOF = true;
                        } else {
                            opening = true;
                        }
                    } else if (s.stage == StreamStage::SocksReady) {
                        s.outgoing.append(QByteArray("\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10));
                        s.stage = StreamStage::Direct;
                    }
                }
                if (!s.channel) {
                    if (!s.outgoing.isEmpty() && s.socket != invalid) {
                        const int n = ::send(s.socket, s.outgoing.constData(), s.outgoing.size(), 0);
                        if (n > 0) s.outgoing.remove(0, n);
                    }
                    continue;
                }
                if (!s.clientEOF && s.incoming.size() + s.writing.size() < 1024 * 1024 &&
                    s.socket != invalid && FD_ISSET(s.socket, &readable)) {
                    const int n = ::recv(s.socket, scratch.data(), scratch.size(), 0);
                    if (n > 0) s.incoming.append(scratch.constData(), n);
                    else if (n == 0 || !again(socketError())) s.clientEOF = true;
                }
                if (s.writing.isEmpty() && !s.incoming.isEmpty()) {
                    s.writing = s.incoming.left(64 * 1024);
                    s.incoming.remove(0, s.writing.size());
                    s.written = 0;
                }
                if (!s.writing.isEmpty()) {
                    const auto n = libssh2_channel_write(s.channel, s.writing.constData() + s.written,
                                                         s.writing.size() - s.written);
                    if (n > 0) {
                        s.written += int(n);
                        if (s.written == s.writing.size()) { s.writing.clear(); s.written = 0; }
                    } else if (n != LIBSSH2_ERROR_EAGAIN) {
                        s.clientEOF = s.remoteEOF = true;
                        s.incoming.clear();
                        s.writing.clear();
                    }
                }
                if (s.clientEOF && s.incoming.isEmpty() && s.writing.isEmpty() && !s.eofSent)
                    s.eofSent = libssh2_channel_send_eof(s.channel) == 0;
                for (int attempt = 0; attempt < 8 && s.outgoing.size() < 1024 * 1024; ++attempt) {
                    const auto n = libssh2_channel_read(s.channel, scratch.data(), scratch.size());
                    if (n > 0) s.outgoing.append(scratch.constData(), int(n));
                    else {
                        if (n != LIBSSH2_ERROR_EAGAIN && n < 0) s.remoteEOF = true;
                        break;
                    }
                }
                if (libssh2_channel_eof(s.channel)) s.remoteEOF = true;
                if (!s.outgoing.isEmpty() && s.socket != invalid) {
                    const int n = ::send(s.socket, s.outgoing.constData(), s.outgoing.size(), 0);
                    if (n > 0) s.outgoing.remove(0, n);
                    else if (n < 0 && !again(socketError())) { s.clientEOF = true; s.outgoing.clear(); }
                }
                if (s.remoteEOF && s.outgoing.isEmpty()) s.clientEOF = true;
            }
            for (auto it = streams.begin(); it != streams.end();) {
                if (it->clientEOF && it->remoteEOF && it->incoming.isEmpty() && it->writing.isEmpty() && it->outgoing.isEmpty()) {
                    if (it->channel && libssh2_channel_free(it->channel) == LIBSSH2_ERROR_EAGAIN)
                        closing.push_back(it->channel);
                    closeSocket(it->socket);
                    it = streams.erase(it);
                } else {
                    ++it;
                }
            }
            if (libssh2_session_last_errno(session_) == LIBSSH2_ERROR_SOCKET_DISCONNECT) {
                setStatus("已断开", "SSH 会话已断开");
                break;
            }
        }
        for (auto *channel : closing) libssh2_channel_free(channel);
        for (auto &s : streams) {
            if (s.channel) libssh2_channel_free(s.channel);
            shutdownSocket(s.socket);
            closeSocket(s.socket);
        }
    }

public:
    PortForwardRunner(const ConnectionProfile &profile, const SshPortForwardRule &rule) : rule_(rule) {
        try {
            route_.connect(profile, socket_, session_);
            if (rule_.mode == SshForwardMode::Remote) {
                libssh2_session_set_blocking(session_, 1);
                const QByteArray bindBytes = rule_.bindHost.trimmed().toUtf8();
                const char *bindPtr = bindBytes.isEmpty() ? nullptr : bindBytes.constData();
                int actualPort = 0;
                remoteListener_ = libssh2_channel_forward_listen_ex(
                    session_, bindPtr, rule_.bindPort, &actualPort, 4);
                if (!remoteListener_)
                    fail(quesail::trText(QStringLiteral("远端转发监听失败：%1")).arg(lastError(session_)));
                boundPort_ = actualPort > 0 ? actualPort : rule_.bindPort;
                libssh2_session_set_blocking(session_, 0);
                setStatus(quesail::trText(QStringLiteral("远端监听 %1:%2 -> %3:%4"))
                              .arg(rule_.bindHost.isEmpty() ? QStringLiteral("0.0.0.0") : rule_.bindHost)
                              .arg(boundPort_).arg(rule_.targetHost).arg(rule_.targetPort));
            } else {
                libssh2_session_set_blocking(session_, 0);
                listener_ = createLocalListener(rule_.bindHost, rule_.bindPort, boundPort_);
                if (rule_.mode == SshForwardMode::Dynamic) {
                    setStatus(quesail::trText(QStringLiteral("SOCKS5 代理监听 %1:%2"))
                                  .arg(rule_.bindHost.isEmpty() ? QStringLiteral("127.0.0.1") : rule_.bindHost)
                                  .arg(boundPort_));
                } else {
                    setStatus(quesail::trText(QStringLiteral("本地监听 %1:%2 -> %3:%4"))
                                  .arg(rule_.bindHost.isEmpty() ? QStringLiteral("127.0.0.1") : rule_.bindHost)
                                  .arg(boundPort_).arg(rule_.targetHost).arg(rule_.targetPort));
                }
            }
            active_ = true;
            io_ = std::thread([this]() {
                try { loop(); } catch (const std::exception &e) {
                    setStatus("已停止", QString::fromUtf8(e.what()));
                    shutdownSocket(socket_);
                } catch (...) {
                    shutdownSocket(socket_);
                }
                active_ = false;
            });
        } catch (...) {
            if (session_) {
                libssh2_session_set_blocking(session_, 1);
                if (remoteListener_) libssh2_channel_forward_cancel(remoteListener_);
                libssh2_session_free(session_);
            }
            closeSocket(listener_);
            closeSocket(socket_);
            throw;
        }
    }

    ~PortForwardRunner() override {
        stop_ = true;
        shutdownSocket(socket_);
        if (io_.joinable()) io_.join();
        if (session_) {
            libssh2_session_set_blocking(session_, 1);
            if (remoteListener_) libssh2_channel_forward_cancel(remoteListener_);
            libssh2_session_free(session_);
        }
        closeSocket(listener_);
        closeSocket(socket_);
    }

    int localPort() const override { return boundPort_; }
    bool active() const override { return active_; }
    QString statusText() const override {
        std::lock_guard<std::mutex> lock(statusMutex_);
        return statusText_;
    }
    QString errorText() const override {
        std::lock_guard<std::mutex> lock(statusMutex_);
        return errorText_;
    }
};
#endif
}
bool sshAvailable(){
#ifdef QUESAIL_HAS_SSH
    return true;
#else
    return false;
#endif
}
std::unique_ptr<SshTunnel> openSshTunnel(const ConnectionProfile& p, int localPort){
#ifdef QUESAIL_HAS_SSH
    if (localPort < 0 || localPort > 65535 || p.host.isEmpty() || p.host.contains(QChar(0)) ||
        p.port < 1 || p.port > 65535) fail("端口转发地址无效");
    return std::make_unique<Tunnel>(p, localPort);
#else
    Q_UNUSED(p);Q_UNUSED(localPort);fail("此构建未包含 libssh2 隧道支持");
#endif
}
std::unique_ptr<SshPortForwardHandle> openSshPortForward(const ConnectionProfile &profile,
                                                          const SshPortForwardRule &rule) {
#ifdef QUESAIL_HAS_SSH
    validateConnectionOptions(profile);
    if (rule.bindPort < 0 || rule.bindPort > 65535) fail("转发绑定端口无效");
    if (rule.mode != SshForwardMode::Dynamic) {
        if (rule.targetHost.trimmed().isEmpty() || rule.targetHost.contains(QChar(0)) ||
            rule.targetPort < 1 || rule.targetPort > 65535)
            fail("转发目标地址或端口无效");
    }
    return std::make_unique<PortForwardRunner>(profile, rule);
#else
    Q_UNUSED(profile); Q_UNUSED(rule); fail("此构建未包含 libssh2 端口转发支持");
#endif
}
std::unique_ptr<SshSession> openSshSession(const ConnectionProfile &profile, const Cancellation &cancel,
                                           const std::function<void(int)> &connecting) {
#ifdef QUESAIL_HAS_SSH
    validateConnectionOptions(profile);
    return std::make_unique<Session>(profile,cancel,connecting);
#else
    Q_UNUSED(profile);Q_UNUSED(cancel);Q_UNUSED(connecting);
    fail("此构建未包含 SSH 支持");
#endif
}
std::unique_ptr<SshWorkerChannel> openSshSqliteWorker(const ConnectionProfile &p) {
#ifdef QUESAIL_HAS_SSH
    return std::make_unique<WorkerChannel>(p);
#else
    Q_UNUSED(p);
    fail("此构建未包含 SQLite SSH Worker 支持");
#endif
}

namespace {
QString normalizeOpenSshPath(QString raw) {
    raw = raw.trimmed();
    if (raw.size() >= 2 &&
        ((raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"'))) ||
         (raw.startsWith(QLatin1Char('\'')) && raw.endsWith(QLatin1Char('\''))))) {
        raw = raw.mid(1, raw.size() - 2).trimmed();
    }
    if (raw == QLatin1String("~"))
        return QDir::homePath();
    if (raw.startsWith(QStringLiteral("~/")))
        return QDir::home().filePath(raw.mid(2));
    return raw;
}

void parseOpenSshConfigRecursive(const QString &text, const QString &baseDir, int depth,
                                 QSet<QString> &visitedFiles, QVector<OpenSshHostEntry> &entries) {
    if (depth > 8)
        return;

    QVector<OpenSshHostEntry> currentHosts;
    const auto flushCurrent = [&] {
        for (auto &h : currentHosts) {
            if (h.hostName.trimmed().isEmpty())
                h.hostName = h.alias;
            entries.push_back(std::move(h));
        }
        currentHosts.clear();
    };

    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        bool inQuotes = false;
        for (int i = 0; i < line.size(); ++i) {
            if (line.at(i) == QLatin1Char('"'))
                inQuotes = !inQuotes;
            else if (!inQuotes && line.at(i) == QLatin1Char('#')) {
                line = line.left(i).trimmed();
                break;
            }
        }
        if (line.isEmpty())
            continue;

        static const QRegularExpression kvRe(QStringLiteral("\\A(\\S+)(?:\\s*=\\s*|\\s+)(.+)\\z"));
        const auto m = kvRe.match(line);
        if (!m.hasMatch())
            continue;
        const QString key = m.captured(1).trimmed().toLower();
        const QString val = m.captured(2).trimmed();

        if (key == QLatin1String("include") && currentHosts.isEmpty()) {
            const QStringList patterns = val.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            const QString rootDir = baseDir.isEmpty() ? QDir::home().filePath(QStringLiteral(".ssh")) : baseDir;
            for (const QString &pat : patterns) {
                QString resolved = normalizeOpenSshPath(pat);
                if (!QFileInfo(resolved).isAbsolute())
                    resolved = QDir(rootDir).filePath(resolved);
                const QFileInfo fi(resolved);
                const QDir dir = fi.dir();
                QStringList matches;
                if (resolved.contains(QLatin1Char('*')) || resolved.contains(QLatin1Char('?'))) {
                    const auto infos = dir.entryInfoList({fi.fileName()}, QDir::Files | QDir::Readable, QDir::Name);
                    for (const auto &info : infos)
                        matches << info.absoluteFilePath();
                } else if (fi.exists() && fi.isFile()) {
                    matches << fi.absoluteFilePath();
                }
                for (const QString &filePath : matches) {
                    const QString canonical = QFileInfo(filePath).canonicalFilePath();
                    const QString visitKey = canonical.isEmpty() ? filePath : canonical;
                    if (visitedFiles.contains(visitKey))
                        continue;
                    visitedFiles.insert(visitKey);
                    QFile incFile(filePath);
                    if (incFile.open(QIODevice::ReadOnly | QIODevice::Text) && incFile.size() <= 1024 * 1024) {
                        parseOpenSshConfigRecursive(QString::fromUtf8(incFile.readAll()),
                                                    QFileInfo(filePath).dir().absolutePath(),
                                                    depth + 1, visitedFiles, entries);
                    }
                }
            }
            continue;
        }

        if (key == QLatin1String("host")) {
            flushCurrent();
            const QStringList aliases = val.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            for (const QString &alias : aliases) {
                if (alias.contains(QLatin1Char('*')) || alias.contains(QLatin1Char('?')) ||
                    alias.startsWith(QLatin1Char('!'))) {
                    continue;
                }
                OpenSshHostEntry entry;
                entry.alias = alias;
                currentHosts.push_back(std::move(entry));
            }
            continue;
        }

        if (key == QLatin1String("match")) {
            flushCurrent();
            continue;
        }

        for (auto &h : currentHosts) {
            if (key == QLatin1String("hostname") && h.hostName.isEmpty()) {
                h.hostName = normalizeOpenSshPath(val);
            } else if (key == QLatin1String("user") && h.user.isEmpty()) {
                h.user = normalizeOpenSshPath(val);
            } else if (key == QLatin1String("port")) {
                bool ok = false;
                const int port = val.toInt(&ok);
                if (ok && port >= 1 && port <= 65535)
                    h.port = port;
            } else if (key == QLatin1String("identityfile") && h.identityFile.isEmpty()) {
                h.identityFile = normalizeOpenSshPath(val);
            } else if (key == QLatin1String("proxyjump") && h.proxyJump.isEmpty()) {
                h.proxyJump = val.trimmed();
            }
        }
    }
    flushCurrent();
}
} // namespace

QVector<OpenSshHostEntry> parseOpenSshConfigHosts(const QString &configText, const QString &baseDir) {
    QSet<QString> visited;
    QVector<OpenSshHostEntry> entries;
    parseOpenSshConfigRecursive(configText, baseDir, 0, visited, entries);
    return entries;
}

QVector<OpenSshHostEntry> listOpenSshConfigHosts(const QString &configPath) {
    const QString target = configPath.trimmed().isEmpty()
        ? QDir::home().filePath(QStringLiteral(".ssh/config"))
        : configPath.trimmed();
    QFile file(target);
    if (!file.exists() || !file.open(QIODevice::ReadOnly | QIODevice::Text) || file.size() > 2 * 1024 * 1024)
        return {};
    const QFileInfo fi(target);
    QSet<QString> visited;
    if (!fi.canonicalFilePath().isEmpty())
        visited.insert(fi.canonicalFilePath());
    QVector<OpenSshHostEntry> entries;
    parseOpenSshConfigRecursive(QString::fromUtf8(file.readAll()), fi.dir().absolutePath(), 0, visited, entries);
    return entries;
}

SshKeyDiagnostic diagnoseSshPrivateKeyFile(const QString &keyPath, bool hasPassphrase) {
    const QString expanded = normalizeOpenSshPath(keyPath);
    if (expanded.isEmpty())
        return {SshKeyDiagnosticCode::EmptyPath, false, QStringLiteral("请先选择 SSH 私钥文件路径")};

    const QFileInfo info(expanded);
    if (!info.exists())
        return {SshKeyDiagnosticCode::NotFound, false, QStringLiteral("找不到指定的 SSH 私钥文件")};
    if (!info.isFile())
        return {SshKeyDiagnosticCode::NotAFile, false, QStringLiteral("指定的 SSH 私钥路径不是普通文件")};
    if (info.size() <= 0)
        return {SshKeyDiagnosticCode::EmptyFile, false, QStringLiteral("SSH 私钥文件为空")};

    QFile file(expanded);
    if (!file.open(QIODevice::ReadOnly))
        return {SshKeyDiagnosticCode::NotFound, false, quesail::trText(QStringLiteral("无法读取 SSH 私钥文件：%1")).arg(file.errorString())};

    const QByteArray head = file.read(8192);
    if (head.contains("PuTTY-User-Key-File")) {
        return {SshKeyDiagnosticCode::PuttyPpkUnsupported, false,
                QStringLiteral("检测到 PuTTY (.ppk) 格式私钥，请先通过 PuTTYgen / ssh-keygen 转换为 OpenSSH/PEM 格式")};
    }

    const bool hasOpenSsh = head.contains("BEGIN OPENSSH PRIVATE KEY");
    const bool hasPem = head.contains("BEGIN RSA PRIVATE KEY") ||
                        head.contains("BEGIN EC PRIVATE KEY") ||
                        head.contains("BEGIN DSA PRIVATE KEY") ||
                        head.contains("BEGIN PRIVATE KEY") ||
                        head.contains("BEGIN ENCRYPTED PRIVATE KEY");
    if (!hasOpenSsh && !hasPem) {
        return {SshKeyDiagnosticCode::UnrecognizedFormat, false,
                QStringLiteral("未识别的 SSH 私钥格式（请提供 OpenSSH 或标准 PEM 私钥）")};
    }

    bool encrypted = head.contains("BEGIN ENCRYPTED PRIVATE KEY") ||
                     head.contains("Proc-Type: 4,ENCRYPTED");
    if (!encrypted && hasOpenSsh) {
        const int firstNl = head.indexOf('\n');
        const int endPos = head.indexOf("-----END OPENSSH PRIVATE KEY");
        if (firstNl >= 0) {
            QByteArray body = endPos > firstNl ? head.mid(firstNl + 1, endPos - firstNl - 1) : head.mid(firstNl + 1);
            body.replace('\r', "");
            body.replace('\n', "");
            const QByteArray decoded = QByteArray::fromBase64(body);
            if (decoded.contains("openssh-key-v1") && decoded.contains("bcrypt") &&
                !decoded.contains(QByteArray("\x00\x00\x00\x04none\x00\x00\x00\x04none", 16))) {
                encrypted = true;
            }
        }
    }

    if (encrypted && !hasPassphrase) {
        return {SshKeyDiagnosticCode::PassphraseRequired, false,
                QStringLiteral("该 SSH 私钥受口令保护，请填写私钥密码 (Passphrase)")};
    }

#ifndef Q_OS_WIN
    const QFile::Permissions perms = info.permissions();
    if (perms & (QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                 QFileDevice::ReadOther | QFileDevice::WriteOther)) {
        return {SshKeyDiagnosticCode::WeakPermissions, true,
                QStringLiteral("警告：SSH 私钥权限过于宽松，建议执行 chmod 600 收紧为仅当前用户可读")};
    }
#endif

    return {SshKeyDiagnosticCode::Ok, true, QStringLiteral("私钥格式校验通过")};
}

SshKeyDiagnostic validateInlineSshPrivateKeyText(const QString &keyText,
                                                 bool hasPassphrase,
                                                 QString *normalizedOut) {
    QString normalized = keyText;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    normalized = normalized.trimmed();
    if (normalized.isEmpty())
        return {SshKeyDiagnosticCode::EmptyFile, false, QStringLiteral("粘贴的 SSH 私钥内容为空")};

    const QByteArray head = normalized.toUtf8();
    if (head.contains("PuTTY-User-Key-File")) {
        return {SshKeyDiagnosticCode::PuttyPpkUnsupported, false,
                QStringLiteral("检测到 PuTTY (.ppk) 格式私钥，请先转换为 OpenSSH/PEM 格式")};
    }

    const bool hasOpenSsh = head.contains("-----BEGIN OPENSSH PRIVATE KEY-----") &&
                            head.contains("-----END OPENSSH PRIVATE KEY-----");
    const bool hasPem = (head.contains("-----BEGIN RSA PRIVATE KEY-----") && head.contains("-----END RSA PRIVATE KEY-----")) ||
                        (head.contains("-----BEGIN EC PRIVATE KEY-----") && head.contains("-----END EC PRIVATE KEY-----")) ||
                        (head.contains("-----BEGIN DSA PRIVATE KEY-----") && head.contains("-----END DSA PRIVATE KEY-----")) ||
                        (head.contains("-----BEGIN PRIVATE KEY-----") && head.contains("-----END PRIVATE KEY-----")) ||
                        (head.contains("-----BEGIN ENCRYPTED PRIVATE KEY-----") && head.contains("-----END ENCRYPTED PRIVATE KEY-----"));
    if (!hasOpenSsh && !hasPem) {
        return {SshKeyDiagnosticCode::UnrecognizedFormat, false,
                QStringLiteral("未检测到完整的 OpenSSH 或 PEM 私钥起止标记")};
    }

    bool encrypted = head.contains("BEGIN ENCRYPTED PRIVATE KEY") ||
                     head.contains("Proc-Type: 4,ENCRYPTED");
    if (!encrypted && hasOpenSsh) {
        const int firstNl = head.indexOf('\n');
        const int endPos = head.indexOf("-----END OPENSSH PRIVATE KEY");
        if (firstNl >= 0 && endPos > firstNl) {
            QByteArray body = head.mid(firstNl + 1, endPos - firstNl - 1);
            body.replace('\n', "");
            const QByteArray decoded = QByteArray::fromBase64(body);
            if (decoded.contains("openssh-key-v1") && decoded.contains("bcrypt") &&
                !decoded.contains(QByteArray("\x00\x00\x00\x04none\x00\x00\x00\x04none", 16))) {
                encrypted = true;
            }
        }
    }
    if (encrypted && !hasPassphrase) {
        return {SshKeyDiagnosticCode::PassphraseRequired, false,
                QStringLiteral("该 SSH 私钥受口令保护，请填写私钥密码 (Passphrase)")};
    }
    if (normalizedOut)
        *normalizedOut = normalized + QLatin1Char('\n');
    return {SshKeyDiagnosticCode::Ok, true, QStringLiteral("私钥内容校验通过")};
}

QVector<SshConfigHostEntry> parseOpenSshConfigText(const QString &configText) {
    QVector<SshConfigHostEntry> entries;
    QVector<int> currentIndices;
    const QString home = QDir::homePath();

    auto expandHome = [&home](QString path) {
        if ((path.startsWith(QLatin1Char('"')) && path.endsWith(QLatin1Char('"'))) ||
            (path.startsWith(QLatin1Char('\'')) && path.endsWith(QLatin1Char('\'')))) {
            if (path.size() >= 2)
                path = path.mid(1, path.size() - 2);
        }
        if (path == QLatin1String("~"))
            return home;
        if (path.startsWith(QLatin1String("~/")))
            return home + path.mid(1);
        return path;
    };

    const QStringList lines = configText.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        // Strip inline comments not inside quotes (simple scan)
        bool inQuotes = false;
        for (int i = 0; i < line.size(); ++i) {
            const QChar ch = line.at(i);
            if (ch == QLatin1Char('"'))
                inQuotes = !inQuotes;
            else if (ch == QLatin1Char('#') && !inQuotes) {
                line = line.left(i).trimmed();
                break;
            }
        }
        if (line.isEmpty())
            continue;

        int sepIdx = -1;
        for (int i = 0; i < line.size(); ++i) {
            const QChar ch = line.at(i);
            if (ch.isSpace() || ch == QLatin1Char('=')) {
                sepIdx = i;
                break;
            }
        }
        if (sepIdx <= 0)
            continue;
        const QString key = line.left(sepIdx).trimmed().toLower();
        QString val = line.mid(sepIdx + 1).trimmed();
        if (val.startsWith(QLatin1Char('=')))
            val = val.mid(1).trimmed();
        if (val.isEmpty())
            continue;

        if (key == QLatin1String("host")) {
            currentIndices.clear();
            static const QRegularExpression wsRe(QStringLiteral("\\s+"));
            for (const QString &pattern : val.split(wsRe, Qt::SkipEmptyParts)) {
                if (pattern.contains(QLatin1Char('*')) || pattern.contains(QLatin1Char('?')) ||
                    pattern.startsWith(QLatin1Char('!'))) {
                    continue;
                }
                if (entries.size() >= 512)
                    break;
                SshConfigHostEntry entry;
                entry.alias = pattern;
                currentIndices.push_back(entries.size());
                entries.push_back(std::move(entry));
            }
            continue;
        }
        if (currentIndices.isEmpty())
            continue;

        for (int idx : currentIndices) {
            auto &e = entries[idx];
            if (key == QLatin1String("hostname") && e.hostName.isEmpty()) {
                e.hostName = val;
            } else if (key == QLatin1String("user") && e.user.isEmpty()) {
                e.user = val;
            } else if (key == QLatin1String("port")) {
                bool ok = false;
                const int parsed = val.toInt(&ok);
                if (ok && parsed >= 1 && parsed <= 65535)
                    e.port = parsed;
            } else if (key == QLatin1String("identityfile") && e.identityFile.isEmpty()) {
                e.identityFile = expandHome(val);
            } else if (key == QLatin1String("proxyjump") && e.proxyJump.isEmpty()) {
                e.proxyJump = val;
            }
        }
    }
    return entries;
}

QString resolveSshAgentSocketPath(const QString &configuredSocketPath,
                                  const QString &envSshAuthSock) {
    auto sanitize = [](QString raw) -> QString {
        for (const QChar ch : raw) {
            if (ch.unicode() < 32 || ch.unicode() == 127)
                return {};
        }
        raw = raw.trimmed();
        if (raw.isEmpty())
            return {};
        if (raw == QLatin1String("~"))
            return QDir::homePath();
        if (raw.startsWith(QLatin1String("~/")))
            return QDir::homePath() + raw.mid(1);
        return raw;
    };
    const QString configured = sanitize(configuredSocketPath);
    if (!configured.isEmpty())
        return configured;
    return sanitize(envSshAuthSock);
}

QString normalizeSshTunnelTargetHost(const QString &dbHost, bool preferIpv4Loopback) {
    const QString trimmed = dbHost.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("127.0.0.1");
    if (preferIpv4Loopback &&
        (trimmed.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 ||
         trimmed == QLatin1String("::1") ||
         trimmed == QLatin1String("[::1]"))) {
        return QStringLiteral("127.0.0.1");
    }
    return trimmed;
}

ResolvedCliEndpoint resolveDumpRestoreEndpoint(const ConnectionProfile &profile,
                                               const QString &localTunnelBindHost,
                                               int localTunnelPort) {
    if (profile.ssh.enabled && localTunnelPort >= 1 && localTunnelPort <= 65535) {
        return {normalizeSshTunnelTargetHost(localTunnelBindHost, true), localTunnelPort, true};
    }
    return {profile.host.trimmed(), profile.port, false};
}

bool isSafeSshTunnelLocalPort(int localPort,
                              int remoteDbPort,
                              const QString &remoteDbHost,
                              QString *warning) {
    if (localPort < 1024 || localPort > 65535) {
        if (warning) {
            *warning = QStringLiteral("SSH tunnel local bind port must be between 1024 and 65535.");
        }
        return false;
    }
    if (remoteDbPort > 0 && localPort == remoteDbPort) {
        if (warning) {
            *warning = QStringLiteral(
                           "Local tunnel port %1 matches remote DB port (%2:%1) and may collide with a local service.")
                           .arg(localPort)
                           .arg(remoteDbHost.trimmed());
        }
        return false;
    }
    return true;
}

bool syncRenamedTerminalSessionLabel(QVector<TerminalSessionDescriptor> &broadcastTargets,
                                     const QString &sessionId,
                                     const QString &newDisplayName) {
    const QString id = sessionId.trimmed();
    const QString name = newDisplayName.trimmed();
    if (id.isEmpty() || name.isEmpty())
        return false;
    bool updated = false;
    for (auto &entry : broadcastTargets) {
        if (entry.sessionId.trimmed() == id) {
            entry.displayName = name;
            updated = true;
        }
    }
    return updated;
}

SshJumpChainResult parseSshJumpHostChain(const QString &rawJumpSpec, int maxHops) {
    SshJumpChainResult res;
    const QString raw = rawJumpSpec.trimmed();
    if (raw.isEmpty() || raw.contains(QChar::Null) ||
        raw.contains(QLatin1Char('\n')) || raw.contains(QLatin1Char('\r'))) {
        res.error = QStringLiteral("SSH 跳板机链配置不能为空或包含控制字符。");
        return res;
    }

    static const QRegularExpression kUnsafeChars(QStringLiteral("[;|&$`<>()\"'\\s]"));
    const int hopLimit = qBound(1, maxHops, 10);
    const QStringList rawHops = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (rawHops.isEmpty()) {
        res.error = QStringLiteral("未提供有效的 SSH 跳板主机。");
        return res;
    }
    if (rawHops.size() > hopLimit) {
        res.error = quesail::trText(QStringLiteral("SSH 跳板主机级联数量超过最大允许跳数（%1）。")).arg(hopLimit);
        return res;
    }

    QSet<QString> seenEndpoints;
    QStringList canonicalSpecs;
    for (QString item : rawHops) {
        item = item.trimmed();
        if (item.isEmpty() || kUnsafeChars.match(item).hasMatch()) {
            res.error = quesail::trText(QStringLiteral("SSH 跳板主机节点 `%1` 包含非法字符。")).arg(item);
            return res;
        }

        SshJumpHop hop;
        const int atPos = item.indexOf(QLatin1Char('@'));
        QString hostPort = item;
        if (atPos >= 0) {
            hop.user = item.left(atPos);
            hostPort = item.mid(atPos + 1);
            if (hop.user.isEmpty() || hostPort.isEmpty()) {
                res.error = quesail::trText(QStringLiteral("SSH 跳板节点 `%1` 的用户名或主机为空。")).arg(item);
                return res;
            }
        }

        if (hostPort.startsWith(QLatin1Char('['))) {
            const int closeBracket = hostPort.indexOf(QLatin1Char(']'));
            if (closeBracket <= 1) {
                res.error = quesail::trText(QStringLiteral("IPv6 SSH 跳板地址括号不匹配: %1")).arg(item);
                return res;
            }
            hop.host = hostPort.mid(1, closeBracket - 1);
            const QString rest = hostPort.mid(closeBracket + 1);
            if (!rest.isEmpty()) {
                if (!rest.startsWith(QLatin1Char(':'))) {
                    res.error = quesail::trText(QStringLiteral("IPv6 SSH 跳板端口格式无效: %1")).arg(item);
                    return res;
                }
                bool okPort = false;
                hop.port = rest.mid(1).toInt(&okPort);
                if (!okPort || hop.port < 1 || hop.port > 65535) {
                    res.error = QStringLiteral("SSH 跳板端口号超出 1..65535 范围。");
                    return res;
                }
            }
        } else {
            const int colonPos = hostPort.lastIndexOf(QLatin1Char(':'));
            if (colonPos > 0) {
                hop.host = hostPort.left(colonPos);
                bool okPort = false;
                hop.port = hostPort.mid(colonPos + 1).toInt(&okPort);
                if (!okPort || hop.port < 1 || hop.port > 65535) {
                    res.error = QStringLiteral("SSH 跳板端口号超出 1..65535 范围。");
                    return res;
                }
            } else {
                hop.host = hostPort;
            }
        }

        if (hop.host.isEmpty()) {
            res.error = QStringLiteral("SSH 跳板主机名称不能为空。");
            return res;
        }

        const QString endpointKey = hop.host.toLower() + QLatin1Char(':') + QString::number(hop.port);
        if (seenEndpoints.contains(endpointKey)) {
            res.error = quesail::trText(QStringLiteral("SSH 跳板链存在重复节点（%1），已拒绝环路配置。")).arg(endpointKey);
            return res;
        }
        seenEndpoints.insert(endpointKey);

        QString spec;
        if (!hop.user.isEmpty())
            spec += hop.user + QLatin1Char('@');
        if (hop.host.contains(QLatin1Char(':')))
            spec += QLatin1Char('[') + hop.host + QLatin1Char(']');
        else
            spec += hop.host;
        if (hop.port != 22)
            spec += QLatin1Char(':') + QString::number(hop.port);

        canonicalSpecs << spec;
        res.hops.append(hop);
    }

    res.valid = true;
    res.proxyJumpSpec = canonicalSpecs.join(QLatin1Char(','));
    return res;
}

QStringList buildNativeSshCliTunnelArgs(const SshCliTunnelSpec &spec) {
    auto safeTok = [](const QString &tok) {
        if (tok.isEmpty() || tok.contains(QChar::Null))
            return false;
        for (const QChar ch : tok) {
            if (ch.isSpace() || ch == QLatin1Char(';') || ch == QLatin1Char('&') ||
                ch == QLatin1Char('|') || ch == QLatin1Char('$') || ch == QLatin1Char('`') ||
                ch == QLatin1Char('>') || ch == QLatin1Char('<')) {
                return false;
            }
        }
        return true;
    };

    const QString host = spec.sshHost.trimmed();
    if (!safeTok(host))
        throw std::runtime_error("SSH 隧道主机名称无效。");
    if (spec.sshPort < 1 || spec.sshPort > 65535 ||
        spec.localPort < 1 || spec.localPort > 65535) {
        throw std::runtime_error("SSH 端口或本地监听端口超出范围。");
    }

    const QString sock = spec.remoteUnixSocketPath.trimmed();
    QString forwardTarget;
    if (!sock.isEmpty()) {
        if (!sock.startsWith(QLatin1Char('/')) || sock.contains(QLatin1String("..")) ||
            !safeTok(sock)) {
            throw std::runtime_error("SSH 远端 Unix Socket 路径无效。");
        }
        forwardTarget = QStringLiteral("127.0.0.1:%1:%2").arg(spec.localPort).arg(sock);
    } else {
        const QString rHost = spec.remoteHost.trimmed().isEmpty()
                                  ? QStringLiteral("127.0.0.1")
                                  : spec.remoteHost.trimmed();
        if (!safeTok(rHost) || spec.remotePort < 1 || spec.remotePort > 65535)
            throw std::runtime_error("SSH 隧道远端主机或端口无效。");
        forwardTarget = QStringLiteral("127.0.0.1:%1:%2:%3")
                            .arg(spec.localPort)
                            .arg(rHost)
                            .arg(spec.remotePort);
    }

    QStringList args;
    args << QStringLiteral("-N") << QStringLiteral("-T")
         << QStringLiteral("-o") << QStringLiteral("ExitOnForwardFailure=yes");
    if (spec.batchMode)
        args << QStringLiteral("-o") << QStringLiteral("BatchMode=yes");
    if (spec.enableGssapiKerberos)
        args << QStringLiteral("-o") << QStringLiteral("GSSAPIAuthentication=yes");
    args << QStringLiteral("-p") << QString::number(spec.sshPort);

    const QString idFile = spec.identityFile.trimmed();
    if (!idFile.isEmpty()) {
        if (idFile.contains(QChar::Null) || idFile.contains(QLatin1Char('\n')))
            throw std::runtime_error("SSH 私钥路径无效。");
        args << QStringLiteral("-i") << idFile;
    }

    args << QStringLiteral("-L") << forwardTarget;
    const QString user = spec.sshUser.trimmed();
    if (!user.isEmpty()) {
        if (!safeTok(user))
            throw std::runtime_error("SSH 用户名包含非法字符。");
        args << (user + QLatin1Char('@') + host);
    } else {
        args << host;
    }
    return args;
}

bool isTailscaleSshHost(const QString &host) {
    const QString h = host.trimmed().toLower();
    if (h.isEmpty())
        return false;
    if (h.endsWith(QLatin1String(".ts.net")) || h.endsWith(QLatin1String(".ts.net.")))
        return true;

    const QStringList octets = h.split(QLatin1Char('.'));
    if (octets.size() == 4) {
        bool ok[4] = {false, false, false, false};
        int val[4] = {0, 0, 0, 0};
        for (int i = 0; i < 4; ++i) {
            val[i] = octets.at(i).toInt(&ok[i]);
            if (!ok[i] || val[i] < 0 || val[i] > 255)
                return false;
        }
        // Tailscale uses CGNAT IPv4 space 100.64.0.0/10 (100.64..100.127)
        return val[0] == 100 && val[1] >= 64 && val[1] <= 127;
    }
    return false;
}

SshPrivateKeyInspection inspectSshPrivateKeyPem(const QString &pemText) {
    SshPrivateKeyInspection out;
    const QString normalized = pemText.trimmed();
    if (normalized.isEmpty()) {
        out.error = QStringLiteral("私钥内容为空。");
        return out;
    }

    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QString beginLine;
    QString endLine;
    bool hasEncryptedHeader = false;
    QByteArray b64Payload;
    bool inBody = false;

    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty())
            continue;
        if (line.startsWith(QLatin1String("-----BEGIN ")) && line.endsWith(QLatin1String("-----"))) {
            beginLine = line;
            inBody = true;
            continue;
        }
        if (line.startsWith(QLatin1String("-----END ")) && line.endsWith(QLatin1String("-----"))) {
            endLine = line;
            inBody = false;
            break;
        }
        if (!inBody)
            continue;
        if (line.contains(QLatin1Char(':'))) {
            const QString upper = line.toUpper();
            if (upper.contains(QLatin1String("ENCRYPTED")) || upper.startsWith(QLatin1String("DEK-INFO:")))
                hasEncryptedHeader = true;
            continue;
        }
        b64Payload.append(line.toLatin1());
    }

    if (beginLine.isEmpty() || endLine.isEmpty() || b64Payload.isEmpty()) {
        out.error = QStringLiteral("未找到有效的 PEM 私钥起止标记或密钥体。");
        return out;
    }

    if (beginLine.contains(QLatin1String("OPENSSH PRIVATE KEY"))) {
        out.formatName = QStringLiteral("OpenSSH");
        const QByteArray raw = QByteArray::fromBase64(b64Payload);
        // OpenSSH key v1 header: "openssh-key-v1\0" (15 bytes) + uint32 len + ciphername
        static const QByteArray kMagic("openssh-key-v1\0", 15);
        if (!raw.startsWith(kMagic) || raw.size() < 23) {
            out.error = QStringLiteral("OpenSSH 私钥格式损坏。");
            return out;
        }
        const int off = kMagic.size();
        const quint32 cipherLen = (quint32(quint8(raw.at(off))) << 24) |
                                  (quint32(quint8(raw.at(off + 1))) << 16) |
                                  (quint32(quint8(raw.at(off + 2))) << 8) |
                                  quint32(quint8(raw.at(off + 3)));
        if (cipherLen == 0 || off + 4 + static_cast<int>(cipherLen) > raw.size()) {
            out.error = QStringLiteral("OpenSSH 私钥加密头长度异常。");
            return out;
        }
        const QByteArray cipherName = raw.mid(off + 4, static_cast<int>(cipherLen));
        out.validPem = true;
        out.encrypted = (cipherName != "none");
        return out;
    }

    if (beginLine.contains(QLatin1String("ENCRYPTED PRIVATE KEY"))) {
        out.validPem = true;
        out.encrypted = true;
        out.formatName = QStringLiteral("PKCS#8");
        return out;
    }

    if (beginLine.contains(QLatin1String("PRIVATE KEY"))) {
        out.validPem = true;
        out.encrypted = hasEncryptedHeader;
        if (beginLine.contains(QLatin1String("RSA")))
            out.formatName = QStringLiteral("PKCS#1 RSA");
        else if (beginLine.contains(QLatin1String("EC")))
            out.formatName = QStringLiteral("SEC1 EC");
        else if (beginLine.contains(QLatin1String("DSA")))
            out.formatName = QStringLiteral("DSA");
        else
            out.formatName = QStringLiteral("PKCS#8");
        return out;
    }

    out.error = quesail::trText(QStringLiteral("不支持的 PEM 私钥头部: %1")).arg(beginLine);
    return out;
}

bool knownHostsContainsServerEntry(const QString &knownHostsContent,
                                   const QString &host,
                                   int port) {
    const QString targetHost = host.trimmed().toLower();
    if (targetHost.isEmpty() || port < 1 || port > 65535)
        return false;

    const QString bracketedHost = QStringLiteral("[%1]:%2").arg(targetHost).arg(port);
    const QStringList lines = knownHostsContent.split(QLatin1Char('\n'));
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        int spaceIdx = -1;
        for (int i = 0; i < line.size(); ++i) {
            if (line.at(i).isSpace()) {
                spaceIdx = i;
                break;
            }
        }
        if (spaceIdx <= 0)
            continue;
        const QString hostsField = line.left(spaceIdx).toLower();
        const QStringList patterns = hostsField.split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString &pat : patterns) {
            if (port == 22 && pat == targetHost)
                return true;
            if (pat == bracketedHost)
                return true;
        }
    }
    return false;
}

QStringList appendSshPkcs11ProviderArgs(const QStringList &baseArgs,
                                        const QString &pkcs11LibraryPath,
                                        QString *error) {
    const QString raw = pkcs11LibraryPath.trimmed();
    if (raw.isEmpty() || raw.contains(QChar::Null) ||
        raw.contains(QLatin1Char('\r')) || raw.contains(QLatin1Char('\n'))) {
        if (error)
            *error = QStringLiteral("PKCS11 动态库路径无效。");
        return baseArgs;
    }
    const QString norm = QDir::fromNativeSeparators(QDir::cleanPath(raw));
    const bool isAbsoluteUnix = norm.startsWith(QLatin1Char('/'));
    const bool isAbsoluteWin = (norm.size() >= 3 && norm.at(0).isLetter() &&
                                norm.at(1) == QLatin1Char(':') && norm.at(2) == QLatin1Char('/'));
    if ((!isAbsoluteUnix && !isAbsoluteWin) || norm.contains(QStringLiteral("/../")) ||
        norm.endsWith(QStringLiteral("/.."))) {
        if (error)
            *error = QStringLiteral("PKCS11 路径必须为不包含穿越的绝对路径。");
        return baseArgs;
    }
    const QString lower = norm.toLower();
    if (!lower.endsWith(QLatin1String(".dylib")) &&
        !lower.endsWith(QLatin1String(".so")) &&
        !lower.endsWith(QLatin1String(".dll"))) {
        if (error)
            *error = QStringLiteral("PKCS11 提供程序必须为 .dylib、.so 或 .dll 库。");
        return baseArgs;
    }

    for (const QString &arg : baseArgs) {
        if (arg.startsWith(QLatin1String("PKCS11Provider="), Qt::CaseInsensitive))
            return baseArgs;
    }

    QStringList out = baseArgs;
    out << QStringLiteral("-o") << QStringLiteral("PKCS11Provider=%1").arg(norm);
    return out;
}

bool shouldParsePrivateKeyForSshAuth(SshAuthentication authMode) {
    return authMode == SshAuthentication::PublicKey ||
           authMode == SshAuthentication::PasswordAndKey;
}

SshConfigHostMatch resolveSshConfigForHostAlias(const QString &sshConfigContent,
                                                const QString &hostAlias) {
    SshConfigHostMatch match;
    const QString target = hostAlias.trimmed();
    if (target.isEmpty() || sshConfigContent.trimmed().isEmpty())
        return match;

    auto globMatch = [](const QString &pattern, const QString &value) -> bool {
        QString regexStr = QStringLiteral("^");
        for (const QChar ch : pattern) {
            if (ch == QLatin1Char('*'))
                regexStr += QStringLiteral(".*");
            else if (ch == QLatin1Char('?'))
                regexStr += QLatin1Char('.');
            else
                regexStr += QRegularExpression::escape(ch);
        }
        regexStr += QLatin1Char('$');
        const QRegularExpression re(regexStr, QRegularExpression::CaseInsensitiveOption);
        return re.match(value).hasMatch();
    };

    bool currentBlockMatches = false;
    const QStringList lines = sshConfigContent.split(QLatin1Char('\n'));
    static const QRegularExpression kWsRe(QStringLiteral("\\s+"));

    for (const QString &rawLine : lines) {
        QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        // Strip inline comments not preceded by escape (simple config lines)
        const int hashIdx = line.indexOf(QLatin1Char('#'));
        if (hashIdx > 0)
            line = line.left(hashIdx).trimmed();

        int splitIdx = -1;
        for (int i = 0; i < line.size(); ++i) {
            if (line.at(i).isSpace() || line.at(i) == QLatin1Char('=')) {
                splitIdx = i;
                break;
            }
        }
        if (splitIdx <= 0)
            continue;

        const QString key = line.left(splitIdx).trimmed().toLower();
        QString val = line.mid(splitIdx + 1).trimmed();
        if (val.startsWith(QLatin1Char('=')))
            val = val.mid(1).trimmed();

        if (key == QLatin1String("host")) {
            const QStringList patterns = val.split(kWsRe, Qt::SkipEmptyParts);
            bool positiveMatch = false;
            bool negatedMatch = false;
            for (const QString &pat : patterns) {
                if (pat.startsWith(QLatin1Char('!'))) {
                    if (globMatch(pat.mid(1), target))
                        negatedMatch = true;
                } else if (globMatch(pat, target)) {
                    positiveMatch = true;
                }
            }
            currentBlockMatches = positiveMatch && !negatedMatch;
            if (currentBlockMatches)
                match.matched = true;
            continue;
        }

        if (!currentBlockMatches || val.isEmpty())
            continue;

        if (key == QLatin1String("hostname") && match.hostName.isEmpty()) {
            match.hostName = val;
        } else if (key == QLatin1String("user") && match.user.isEmpty()) {
            match.user = val;
        } else if (key == QLatin1String("port") && match.port == 0) {
            bool ok = false;
            const int p = val.toInt(&ok);
            if (ok && p >= 1 && p <= 65535)
                match.port = p;
        } else if (key == QLatin1String("identityfile") && match.identityFile.isEmpty()) {
            match.identityFile = val;
        } else if (key == QLatin1String("proxyjump") && match.proxyJump.isEmpty()) {
            match.proxyJump = val;
        }
    }
    return match;
}

QString resolveEffectiveSshUsername(const QString &explicitSshUser,
                                    const QString &sshConfigUser,
                                    const QString &osLocalUser) {
    if (!explicitSshUser.trimmed().isEmpty())
        return explicitSshUser.trimmed();
    if (!sshConfigUser.trimmed().isEmpty())
        return sshConfigUser.trimmed();
    return osLocalUser.trimmed();
}

SshReconnectBackoffPlan computeSshTunnelReconnectPlan(int attemptCount,
                                                      int maxAttempts,
                                                      int baseDelayMs) {
    SshReconnectBackoffPlan plan;
    const int cappedMax = qBound(1, maxAttempts, 20);
    if (attemptCount < 0 || attemptCount >= cappedMax)
        return plan;

    const int safeBase = qBound(100, baseDelayMs, 10000);
    const int shift = qBound(0, attemptCount, 5);
    plan.shouldRetry = true;
    plan.delayMs = qMin(30000, safeBase * (1 << shift));
    plan.nextAttempt = attemptCount + 1;
    return plan;
}

int resolveEffectiveSshPort(int explicitProfilePort,
                            int sshConfigPort,
                            int defaultPort) {
    if (explicitProfilePort > 0 && explicitProfilePort <= 65535)
        return explicitProfilePort;
    if (sshConfigPort > 0 && sshConfigPort <= 65535)
        return sshConfigPort;
    return (defaultPort > 0 && defaultPort <= 65535) ? defaultPort : 22;
}

SshAgentSocketResolution resolveSshAgentSocketResolution(const QString& customSocketPath,
                                                         const QString& envSshAuthSock) {
    SshAgentSocketResolution res;
    QString custom = customSocketPath.trimmed();
    if (!custom.isEmpty()) {
        res.isCustomOverride = true;
        if (custom.contains(QChar::Null)) {
            res.warning = QStringLiteral("自定义 SSH Agent 套接字路径包含非法空字符。");
            return res;
        }
        if (custom == QLatin1String("~")) {
            custom = QDir::homePath();
        } else if (custom.startsWith(QLatin1String("~/"))) {
            custom = QDir::homePath() + custom.mid(1);
        }
        res.socketPath = QDir::cleanPath(custom);
        res.valid = !res.socketPath.isEmpty();
        return res;
    }

    const QString envPath = envSshAuthSock.trimmed();
    if (!envPath.isEmpty() && !envPath.contains(QChar::Null)) {
        res.socketPath = QDir::cleanPath(envPath);
        res.valid = true;
        return res;
    }

    res.warning = QStringLiteral("未配置自定义 SSH Agent 套接字路径，且环境变量 SSH_AUTH_SOCK 为空。");
    return res;
}

QVector<SshJumpHostHop> parseSshProxyJumpChain(const QString& proxyJumpSpec) {
    QVector<SshJumpHostHop> hops;
    const QString trimmed = proxyJumpSpec.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        return {};
    const QStringList parts = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (parts.size() > maxSshJumpHosts)
        return {};

    for (const QString& rawPart : parts) {
        QString part = rawPart.trimmed();
        if (part.isEmpty())
            return {};
        SshJumpHostHop hop;
        const int atPos = part.lastIndexOf(QLatin1Char('@'));
        if (atPos > 0) {
            hop.user = part.left(atPos).trimmed();
            part = part.mid(atPos + 1).trimmed();
        }
        if (part.startsWith(QLatin1Char('['))) {
            const int closeBracket = part.indexOf(QLatin1Char(']'));
            if (closeBracket <= 1)
                return {};
            hop.host = part.mid(1, closeBracket - 1).trimmed();
            const QString rest = part.mid(closeBracket + 1).trimmed();
            if (rest.startsWith(QLatin1Char(':'))) {
                bool ok = false;
                const int p = rest.mid(1).toInt(&ok);
                if (!ok || p <= 0 || p > 65535)
                    return {};
                hop.port = p;
            } else if (!rest.isEmpty()) {
                return {};
            }
        } else {
            const int colonPos = part.lastIndexOf(QLatin1Char(':'));
            if (colonPos > 0) {
                bool ok = false;
                const int p = part.mid(colonPos + 1).toInt(&ok);
                if (!ok || p <= 0 || p > 65535)
                    return {};
                hop.port = p;
                hop.host = part.left(colonPos).trimmed();
            } else {
                hop.host = part;
            }
        }
        if (hop.host.isEmpty() || hop.host.contains(QLatin1Char(' ')))
            return {};
        hops.append(hop);
    }
    return hops;
}

QStringList expandSshProxyCommandTokens(const QString& rawProxyCommand,
                                        const QString& host,
                                        int port,
                                        const QString& user) {
    const QString cmd = rawProxyCommand.trimmed();
    const QString h = host.trimmed();
    const QString u = user.trimmed();
    auto isUnsafeHostOrUser = [](const QString& v) {
        return v.contains(QLatin1Char(';')) || v.contains(QLatin1Char('|')) ||
               v.contains(QLatin1Char('&')) || v.contains(QLatin1Char('`')) ||
               v.contains(QLatin1Char('$')) || v.contains(QChar::Null);
    };
    if (cmd.isEmpty() || h.isEmpty() || port <= 0 || port > 65535 ||
        isUnsafeHostOrUser(h) || isUnsafeHostOrUser(u))
        return {};

    QStringList tokens;
    QString current;
    bool inSingle = false;
    bool inDouble = false;
    bool hasToken = false;
    for (int i = 0; i < cmd.size(); ++i) {
        const QChar c = cmd.at(i);
        if (c == QLatin1Char('\'') && !inDouble) { inSingle = !inSingle; hasToken = true; continue; }
        if (c == QLatin1Char('"') && !inSingle) { inDouble = !inDouble; hasToken = true; continue; }
        if (c.isSpace() && !inSingle && !inDouble) {
            if (hasToken) { tokens.append(current); current.clear(); hasToken = false; }
            continue;
        }
        current.append(c);
        hasToken = true;
    }
    if (inSingle || inDouble)
        return {};
    if (hasToken)
        tokens.append(current);

    const QString portStr = QString::number(port);
    for (QString& tok : tokens) {
        tok.replace(QStringLiteral("%h"), h);
        tok.replace(QStringLiteral("%p"), portStr);
        tok.replace(QStringLiteral("%r"), u);
    }
    return tokens;
}

QString resolveSshConfigHostnameAlias(const QString& sshConfigText,
                                      const QString& hostAlias) {
    const QString alias = hostAlias.trimmed();
    if (alias.isEmpty())
        return {};
    const QStringList lines = sshConfigText.split(QLatin1Char('\n'));
    bool matchedBlock = false;
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (line.startsWith(QLatin1String("Host "), Qt::CaseInsensitive) ||
            line.startsWith(QLatin1String("Host\t"), Qt::CaseInsensitive)) {
            const QStringList patterns = line.mid(5).trimmed().split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            matchedBlock = false;
            for (const QString& pat : patterns) {
                if (pat != QLatin1String("*") && pat.compare(alias, Qt::CaseInsensitive) == 0) {
                    matchedBlock = true;
                    break;
                }
            }
            continue;
        }
        if (matchedBlock &&
            (line.startsWith(QLatin1String("HostName "), Qt::CaseInsensitive) ||
             line.startsWith(QLatin1String("HostName\t"), Qt::CaseInsensitive))) {
            const QString target = line.mid(9).trimmed();
            if (!target.isEmpty())
                return target;
        }
    }
    return alias;
}

QString resolveSshTunnelLocalEndpointHost(const QString& configuredHost,
                                          bool preserveLiteralLocalhost) {
    const QString h = configuredHost.trimmed();
    if (h.isEmpty())
        return preserveLiteralLocalhost ? QStringLiteral("localhost") : QStringLiteral("127.0.0.1");
    if (h.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 && !preserveLiteralLocalhost)
        return QStringLiteral("127.0.0.1");
    return h;
}

bool sshPrivateKeyRequiresPassphrasePrompt(const QString& pemText) {
    return pemText.contains(QLatin1String("BEGIN ENCRYPTED PRIVATE KEY")) ||
           pemText.contains(QLatin1String("Proc-Type: 4,ENCRYPTED")) ||
           pemText.contains(QLatin1String("DEK-Info:")) ||
           (pemText.contains(QLatin1String("BEGIN OPENSSH PRIVATE KEY")) &&
            pemText.contains(QLatin1String("bcrypt"), Qt::CaseSensitive));
}

QString formatWallixBastionSshUsername(const QString& targetUser,
                                       const QString& targetHost,
                                       const QString& bastionUser) {
    const QString tu = targetUser.trimmed();
    const QString th = targetHost.trimmed();
    const QString bu = bastionUser.trimmed();
    if (tu.isEmpty() || th.isEmpty() || bu.isEmpty())
        return {};
    return QStringLiteral("%1@%2:SSH:%3").arg(tu, th, bu);
}

CliSshTunnelFlags parseCliSshTunnelFlags(const QStringList& args) {
    CliSshTunnelFlags out;
    for (int i = 0; i < args.size(); ++i) {
        const QString arg = args.at(i).trimmed();
        if (arg == QLatin1String("--ssh-host") && i + 1 < args.size()) {
            out.sshHost = args.at(++i).trimmed();
        } else if (arg == QLatin1String("--ssh-port") && i + 1 < args.size()) {
            bool ok = false;
            const int p = args.at(++i).toInt(&ok);
            if (ok && p > 0 && p <= 65535)
                out.sshPort = p;
        } else if (arg == QLatin1String("--ssh-user") && i + 1 < args.size()) {
            out.sshUser = args.at(++i).trimmed();
        } else if (arg == QLatin1String("--ssh-key") && i + 1 < args.size()) {
            out.sshKeyPath = args.at(++i).trimmed();
        } else if (arg == QLatin1String("--ssh-pass") || arg.startsWith(QLatin1String("--ssh-pass="))) {
            out.passwordFlagRedacted = true;
            if (arg == QLatin1String("--ssh-pass") && i + 1 < args.size())
                ++i;
        }
    }
    return out;
}

SshPrivateKeyValidation validateSshPrivateKeyContent(const QByteArray& pemOrKeyBytes,
                                                     bool hasPassphrase) {
    SshPrivateKeyValidation res;
    const QString text = QString::fromUtf8(pemOrKeyBytes).trimmed();
    if (text.isEmpty()) {
        res.error = QStringLiteral("SSH 私钥内容为空。");
        return res;
    }
    if (text.startsWith(QLatin1String("PuTTY-User-Key-File"), Qt::CaseInsensitive)) {
        res.format = QStringLiteral("ppk");
        res.encrypted = !text.contains(QLatin1String("Encryption: none"), Qt::CaseInsensitive);
        res.requiresPassphrase = res.encrypted && !hasPassphrase;
        res.error = QStringLiteral("检测到 PuTTY .ppk 格式私钥，请先转换为 OpenSSH PEM 格式。");
        return res;
    }
    if (text.contains(QLatin1String("BEGIN OPENSSH PRIVATE KEY"))) {
        res.format = QStringLiteral("openssh");
        const QByteArray body = pemOrKeyBytes;
        res.encrypted = body.contains("bcrypt") || body.contains("aes256-ctr") || body.contains("aes256-cbc");
    } else if (text.contains(QLatin1String("BEGIN ENCRYPTED PRIVATE KEY"))) {
        res.format = QStringLiteral("pkcs8-encrypted");
        res.encrypted = true;
    } else if (text.contains(QLatin1String("BEGIN RSA PRIVATE KEY")) ||
               text.contains(QLatin1String("BEGIN EC PRIVATE KEY")) ||
               text.contains(QLatin1String("BEGIN DSA PRIVATE KEY")) ||
               text.contains(QLatin1String("BEGIN PRIVATE KEY"))) {
        res.format = QStringLiteral("pem");
        res.encrypted = text.contains(QLatin1String("Proc-Type: 4,ENCRYPTED")) ||
                        text.contains(QLatin1String("DEK-Info:"));
    } else {
        res.error = QStringLiteral("私钥格式不受支持：请提供 OpenSSH 或 PEM 格式私钥。");
        return res;
    }
    if (res.encrypted && !hasPassphrase) {
        res.requiresPassphrase = true;
        res.error = QStringLiteral("该 SSH 私钥已加密，请输入私钥密码短语。");
        return res;
    }
    res.valid = true;
    return res;
}

bool isSshAgentSocketUsable(const QString& sshAuthSockEnv, bool isWindowsPlatform) {
    const QString sock = sshAuthSockEnv.trimmed();
    if (isWindowsPlatform)
        return true;
    return !sock.isEmpty() && !sock.contains(QChar::Null);
}

QString normalizeSshTunnelBindHost(const QString& requestedBindHost, bool isLinuxPlatform) {
    const QString host = requestedBindHost.trimmed();
    if (host.isEmpty())
        return QStringLiteral("127.0.0.1");
    if (isLinuxPlatform && host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("127.0.0.1");
    return host;
}

QString normalizeRemoteSqlitePathOverSsh(const QString& rawPath) {
    QString p = rawPath.trimmed();
    if (p.isEmpty())
        return {};
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (p.startsWith(QLatin1String("//")) && !p.startsWith(QLatin1String("///")))
        p = p.mid(1);
    return p;
}

QString diagnoseAlgorithmNegotiationFailure(const QString& errorText) {
    const QString l = errorText.trimmed().toLower();
    if (l.contains(QLatin1String("algorithm negotiation fail")) ||
        l.contains(QLatin1String("no matching key exchange")) ||
        l.contains(QLatin1String("no matching host key type"))) {
        return QStringLiteral("SSH 算法协商失败：请升级 OpenSSH 服务端密钥交换/主机密钥算法，或在隧道高级选项中启用兼容算法。");
    }
    return {};
}

QPair<QString, int> resolveSshTunnelTargetHostPort(DatabaseKind kind,
                                                   const QString& targetHost,
                                                   int targetPort) {
    const QString host = targetHost.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : targetHost.trimmed();
    if (targetPort >= 1 && targetPort <= 65535)
        return {host, targetPort};
    int defPort = 3306;
    if (kind == DatabaseKind::SQLServer)
        defPort = 1433;
    else if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Redshift || kind == DatabaseKind::CockroachDb)
        defPort = 5432;
    else if (kind == DatabaseKind::Oracle || kind == DatabaseKind::OceanBaseOracle)
        defPort = 1521;
    else if (kind == DatabaseKind::Redis || kind == DatabaseKind::Valkey)
        defPort = 6379;
    return {host, defPort};
}

namespace {

template <typename Fn>
auto runWithPooledSessionRetry(SshSessionPool &pool,
                               const ConnectionProfile &profile,
                               const Cancellation &cancel,
                               const std::function<SshSessionPool::Lease()> &openFreshFn,
                               const std::function<void()> &recordReconnect,
                               Fn &&fn) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已取消");
    auto lease = pool.acquire(profile, cancel);
    try {
        auto value = fn(*lease);
        if (cancel && cancel->load())
            lease.discard();
        return value;
    } catch (...) {
        const bool canRetry = lease.reused() && !(cancel && cancel->load());
        lease.discard();
        if (!canRetry)
            throw;
        recordReconnect();
        auto fresh = openFreshFn();
        try {
            auto value = fn(*fresh);
            if (cancel && cancel->load())
                fresh.discard();
            return value;
        } catch (...) {
            fresh.discard();
            throw;
        }
    }
}

} // namespace

QString sshSessionPoolKey(const ConnectionProfile &profile) {
    QCryptographicHash secretDigest(QCryptographicHash::Sha256);
    const auto feedSecret = [&secretDigest](const QString &value) {
        const QByteArray utf8 = value.toUtf8();
        secretDigest.addData(QByteArray::number(utf8.size()));
        secretDigest.addData(QByteArrayLiteral(":"));
        secretDigest.addData(utf8);
        secretDigest.addData(QByteArrayLiteral(";"));
    };
    feedSecret(profile.ssh.password);
    feedSecret(profile.ssh.passphrase);
    for (const auto &hop : profile.sshJumps) {
        feedSecret(hop.password);
        feedSecret(hop.passphrase);
    }

    const int keepAliveSec = profile.ssh.sessionOptions ? profile.ssh.sessionOptions->keepAliveSeconds : -1;
    const int opTimeoutSec = profile.ssh.sessionOptions ? profile.ssh.sessionOptions->operationTimeout : -1;
    const int compressFlag = (profile.ssh.sessionOptions && profile.ssh.sessionOptions->compression) ? 1 : 0;
    QStringList parts{
        profile.id,
        profile.ssh.host,
        QString::number(profile.ssh.port),
        profile.ssh.user,
        QString::number(int(profile.ssh.authentication)),
        profile.ssh.keyFile,
        profile.ssh.hostKey,
        profile.ssh.jumpIds.join(QLatin1Char(',')),
        QString::number(keepAliveSec),
        QString::number(opTimeoutSec),
        QString::number(compressFlag),
        QString::number(profile.ssh.x11Forwarding ? 1 : 0)
    };
    for (const auto &hop : profile.sshJumps) {
        parts.append(QStringLiteral("%1:%2:%3:%4:%5")
                         .arg(hop.host)
                         .arg(hop.port)
                         .arg(hop.user, QString::number(int(hop.authentication)), hop.hostKey));
    }
    parts.append(QString::fromLatin1(secretDigest.result().toHex()));
    return parts.join(QLatin1Char('|'));
}

SshSessionPool::Lease::Lease(SshSessionPool *pool,
                             QString profileId,
                             QString key,
                             std::unique_ptr<SshSession> session,
                             std::chrono::steady_clock::time_point lastKeepAlive,
                             quint64 clearGeneration,
                             quint64 profileGeneration,
                             bool reused)
    : pool_(pool),
      profileId_(std::move(profileId)),
      key_(std::move(key)),
      session_(std::move(session)),
      lastKeepAlive_(lastKeepAlive),
      clearGeneration_(clearGeneration),
      profileGeneration_(profileGeneration),
      reused_(reused) {}

SshSessionPool::Lease::Lease(Lease &&other) noexcept
    : pool_(std::exchange(other.pool_, nullptr)),
      profileId_(std::move(other.profileId_)),
      key_(std::move(other.key_)),
      session_(std::move(other.session_)),
      lastKeepAlive_(other.lastKeepAlive_),
      clearGeneration_(other.clearGeneration_),
      profileGeneration_(other.profileGeneration_),
      reused_(other.reused_),
      tainted_(std::exchange(other.tainted_, true)) {}

SshSessionPool::Lease &SshSessionPool::Lease::operator=(Lease &&other) noexcept {
    if (this == &other)
        return *this;
    if (pool_) {
        pool_->release(std::move(profileId_), std::move(key_), std::move(session_),
                       lastKeepAlive_, clearGeneration_, profileGeneration_, tainted_);
    }
    pool_ = std::exchange(other.pool_, nullptr);
    profileId_ = std::move(other.profileId_);
    key_ = std::move(other.key_);
    session_ = std::move(other.session_);
    lastKeepAlive_ = other.lastKeepAlive_;
    clearGeneration_ = other.clearGeneration_;
    profileGeneration_ = other.profileGeneration_;
    reused_ = other.reused_;
    tainted_ = std::exchange(other.tainted_, true);
    return *this;
}

SshSessionPool::Lease::~Lease() {
    if (pool_) {
        pool_->release(std::move(profileId_), std::move(key_), std::move(session_),
                       lastKeepAlive_, clearGeneration_, profileGeneration_, tainted_);
    }
}

SshSessionPool::SshSessionPool(SshSessionPoolOptions options)
    : options_(std::move(options)) {
    if (!options_.factory) {
        options_.factory = [](const ConnectionProfile &profile, const Cancellation &cancel) {
            return openSshSession(profile, cancel);
        };
    }
}

SshSessionPool::~SshSessionPool() {
    clear();
}

void SshSessionPool::pruneLocked(std::chrono::steady_clock::time_point now,
                                 std::vector<std::unique_ptr<SshSession>> &dispose) {
    if (options_.idleTimeoutMs <= 0)
        return;
    const auto ttl = std::chrono::milliseconds(options_.idleTimeoutMs);
    for (auto it = idle_.begin(); it != idle_.end();) {
        if ((now - it->lastUsed) >= ttl) {
            dispose.push_back(std::move(it->session));
            ++evictions_;
            it = idle_.erase(it);
        } else {
            ++it;
        }
    }
}

SshSessionPool::Lease SshSessionPool::openFresh(const ConnectionProfile &profile,
                                                const QString &key,
                                                const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已取消");
    quint64 clearGen = 0;
    quint64 profileGen = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++misses_;
        ++activeLeases_;
        clearGen = clearGeneration_;
        profileGen = profileGenerations_.value(profile.id, 0);
    }
    std::unique_ptr<SshSession> session;
    try {
        session = options_.factory(profile, cancel);
        if (!session)
            throw std::runtime_error("无法建立 SSH 会话");
    } catch (...) {
        std::lock_guard<std::mutex> lock(mutex_);
        --activeLeases_;
        throw;
    }
    const auto now = std::chrono::steady_clock::now();
    return Lease(this, profile.id, key, std::move(session), now, clearGen, profileGen, false);
}

SshSessionPool::Lease SshSessionPool::acquire(const ConnectionProfile &profile, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已取消");
    const QString key = sshSessionPoolKey(profile);
    for (;;) {
        std::vector<std::unique_ptr<SshSession>> dispose;
        IdleEntry candidate;
        bool foundCandidate = false;
        quint64 clearGen = 0;
        quint64 profileGen = 0;
        const auto now = std::chrono::steady_clock::now();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pruneLocked(now, dispose);
            for (auto it = idle_.rbegin(); it != idle_.rend(); ++it) {
                if (it->key == key) {
                    const auto baseIt = std::next(it).base();
                    candidate = std::move(*baseIt);
                    idle_.erase(baseIt);
                    foundCandidate = true;
                    ++activeLeases_;
                    clearGen = clearGeneration_;
                    profileGen = profileGenerations_.value(profile.id, 0);
                    break;
                }
            }
        }
        dispose.clear();
        if (!foundCandidate)
            return openFresh(profile, key, cancel);

        bool alive = true;
        if (options_.keepAliveIntervalMs >= 0 &&
            (now - candidate.lastKeepAlive) >= std::chrono::milliseconds(options_.keepAliveIntervalMs)) {
            try {
                candidate.session->keepAlive();
                candidate.lastKeepAlive = std::chrono::steady_clock::now();
            } catch (...) {
                alive = false;
            }
        }
        if (!alive) {
            candidate.session.reset();
            std::lock_guard<std::mutex> lock(mutex_);
            --activeLeases_;
            ++evictions_;
            if (cancel && cancel->load())
                throw std::runtime_error("操作已取消");
            continue;
        }
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++hits_;
        }
        return Lease(this, profile.id, key, std::move(candidate.session), candidate.lastKeepAlive,
                     clearGen, profileGen, true);
    }
}

void SshSessionPool::release(QString profileId,
                             QString key,
                             std::unique_ptr<SshSession> session,
                             std::chrono::steady_clock::time_point lastKeepAlive,
                             quint64 clearGeneration,
                             quint64 profileGeneration,
                             bool tainted) {
    std::vector<std::unique_ptr<SshSession>> dispose;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (activeLeases_ > 0)
            --activeLeases_;
        const bool stillValidGeneration = (clearGeneration == clearGeneration_) &&
            (profileGeneration == profileGenerations_.value(profileId, 0));
        if (tainted || !session || !stillValidGeneration ||
            options_.maxIdlePerHost <= 0 || options_.maxTotalIdle <= 0) {
            if (session)
                dispose.push_back(std::move(session));
        } else {
            const auto now = std::chrono::steady_clock::now();
            pruneLocked(now, dispose);
            idle_.push_back(IdleEntry{std::move(profileId), key, std::move(session), now, lastKeepAlive});

            int sameHostCount = 0;
            for (const auto &entry : idle_) {
                if (entry.key == key)
                    ++sameHostCount;
            }
            while (sameHostCount > options_.maxIdlePerHost) {
                for (auto it = idle_.begin(); it != idle_.end(); ++it) {
                    if (it->key == key) {
                        dispose.push_back(std::move(it->session));
                        ++evictions_;
                        idle_.erase(it);
                        --sameHostCount;
                        break;
                    }
                }
            }
            while (int(idle_.size()) > options_.maxTotalIdle && !idle_.empty()) {
                dispose.push_back(std::move(idle_.front().session));
                ++evictions_;
                idle_.pop_front();
            }
        }
    }
    dispose.clear();
}

SshExecResult SshSessionPool::execCommand(const ConnectionProfile &profile,
                                          const QString &command,
                                          const Cancellation &cancel,
                                          qint64 maxBytes) {
    const QString key = sshSessionPoolKey(profile);
    if (cancel && cancel->load())
        throw std::runtime_error("操作已取消");
    auto lease = acquire(profile, cancel);
    try {
        auto result = lease->execCommand(command, cancel, maxBytes);
        if (result.cancelled || (cancel && cancel->load()))
            lease.discard();
        return result;
    } catch (...) {
        const bool canRetry = lease.reused() && !(cancel && cancel->load());
        lease.discard();
        if (!canRetry)
            throw;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++reconnects_;
        }
        auto fresh = openFresh(profile, key, cancel);
        try {
            auto result = fresh->execCommand(command, cancel, maxBytes);
            if (result.cancelled || (cancel && cancel->load()))
                fresh.discard();
            return result;
        } catch (...) {
            fresh.discard();
            throw;
        }
    }
}

SftpFileSnapshot SshSessionPool::readFile(const ConnectionProfile &profile,
                                          const QString &remote,
                                          const Cancellation &cancel) {
    const QString key = sshSessionPoolKey(profile);
    return runWithPooledSessionRetry(
        *this, profile, cancel,
        [this, &profile, &key, &cancel] { return openFresh(profile, key, cancel); },
        [this] {
            std::lock_guard<std::mutex> lock(mutex_);
            ++reconnects_;
        },
        [&remote](SshSession &session) { return session.readFile(remote); });
}

std::optional<SftpFileSnapshot> SshSessionPool::saveFile(const ConnectionProfile &profile,
                                                         const QString &remote,
                                                         const QByteArray &content,
                                                         const std::optional<SftpFileSnapshot> &expected,
                                                         SftpFileSnapshot *savedVersion,
                                                         const Cancellation &cancel) {
    const QString key = sshSessionPoolKey(profile);
    return runWithPooledSessionRetry(
        *this, profile, cancel,
        [this, &profile, &key, &cancel] { return openFresh(profile, key, cancel); },
        [this] {
            std::lock_guard<std::mutex> lock(mutex_);
            ++reconnects_;
        },
        [&remote, &content, &expected, savedVersion](SshSession &session) {
            return session.saveFile(remote, content, expected, savedVersion);
        });
}

void SshSessionPool::invalidateProfile(const QString &profileId) {
    if (profileId.isEmpty())
        return;
    std::vector<std::unique_ptr<SshSession>> dispose;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        profileGenerations_[profileId] = profileGenerations_.value(profileId, 0) + 1;
        for (auto it = idle_.begin(); it != idle_.end();) {
            if (it->profileId == profileId) {
                dispose.push_back(std::move(it->session));
                ++evictions_;
                it = idle_.erase(it);
            } else {
                ++it;
            }
        }
    }
    dispose.clear();
}

void SshSessionPool::pruneIdle() {
    std::vector<std::unique_ptr<SshSession>> dispose;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pruneLocked(std::chrono::steady_clock::now(), dispose);
    }
    dispose.clear();
}

void SshSessionPool::clear() {
    std::vector<std::unique_ptr<SshSession>> dispose;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ++clearGeneration_;
        while (!idle_.empty()) {
            dispose.push_back(std::move(idle_.front().session));
            ++evictions_;
            idle_.pop_front();
        }
    }
    dispose.clear();
}

SshSessionPoolStats SshSessionPool::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    SshSessionPoolStats out;
    out.idleSessions = int(idle_.size());
    out.activeLeases = activeLeases_;
    out.hits = hits_;
    out.misses = misses_;
    out.reconnects = reconnects_;
    out.evictions = evictions_;
    return out;
}

SshSessionPool &sharedSshSessionPool() {
    static SshSessionPool pool;
    return pool;
}

}
