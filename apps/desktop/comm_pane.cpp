#include "comm_pane.hpp"
#include "comm_advanced_widgets.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
quesail::LineEnding selectedLineEnding(const QComboBox *combo) {
    return static_cast<quesail::LineEnding>(combo ? combo->currentData().toInt() : 0);
}

QComboBox *lineEndingCombo() {
    auto *combo = new quesail::ui::Select;
    combo->addItem("无换行", int(quesail::LineEnding::None));
    combo->addItem("LF (\\n)", int(quesail::LineEnding::Lf));
    combo->addItem("CRLF (\\r\\n)", int(quesail::LineEnding::CrLf));
    return combo;
}

QPlainTextEdit *createCommLog(const char *objectName) {
    auto *log = new quesail::ui::MultiLineInput;
    log->setObjectName(QString::fromLatin1(objectName));
    log->setReadOnly(true);
    log->setMaximumBlockCount(2000);
    return log;
}

class SerialWorker final : public QObject {
    Q_OBJECT
public:
    explicit SerialWorker(std::shared_ptr<std::atomic_bool> stopFlag) : stop_(std::move(stopFlag)) {}

public slots:
    void startLoop(const quesail::SerialPortConfig &config) {
        QString err;
        if (!handle_.open(config, &err)) {
            emit failed(err);
            emit stopped();
            return;
        }
        emit opened(config.devicePath);
        while (!stop_->load()) {
            QString readErr;
            const QByteArray chunk = handle_.readAvailable(45, &readErr);
            if (!chunk.isEmpty())
                emit bytesReceived(chunk);
            if (!readErr.isEmpty()) {
                emit failed(readErr);
                break;
            }
        }
        handle_.close();
        emit stopped();
    }

    void writeBytes(const QByteArray &bytes) {
        QString err;
        const qint64 n = handle_.write(bytes, &err);
        if (n < 0 && !err.isEmpty())
            emit failed(err);
        else if (n >= 0)
            emit bytesSent(bytes);
    }

signals:
    void opened(const QString &path);
    void bytesReceived(const QByteArray &data);
    void bytesSent(const QByteArray &data);
    void failed(const QString &error);
    void stopped();

private:
    std::shared_ptr<std::atomic_bool> stop_;
    quesail::SerialPortHandle handle_;
};
} // namespace

CommPane::CommPane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName("commToolsPane");

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    titleLabel_ = new QLabel("通信调试（TCP / Telnet / 串口通信）");
    titleLabel_->setObjectName("sectionTitle");
    root->addWidget(titleLabel_);

    tabs_ = new QTabWidget;
    tabs_->setObjectName("commToolsTabs");
    tabs_->addTab(buildTcpTab(), "TCP 通信");
    tabs_->addTab(buildTelnetTab(), "Telnet 终端");
    tabs_->addTab(buildSerialTab(), "串口通信");
    root->addWidget(tabs_, 1);
}

CommPane::CommPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : CommPane(parent) {
    profileId = profile.id;
    titleLabel_->setText(QStringLiteral("%1 · %2").arg(profile.name, quesail::databaseKindName(profile.driver)));

    auto lineEndingFromInt = [](int val) {
        if (val == 2) return int(quesail::LineEnding::CrLf);
        if (val == 1) return int(quesail::LineEnding::Lf);
        return int(quesail::LineEnding::None);
    };

    if (profile.driver == quesail::DatabaseKind::TcpSocket) {
        tabs_->removeTab(2);
        tabs_->removeTab(1);
        const bool serverMode = profile.comm.mode.compare(QLatin1String("server"), Qt::CaseInsensitive) == 0;
        tcpModeCombo_->setCurrentIndex(serverMode ? 1 : 0);
        tcpHostEdit_->setText(profile.host);
        tcpPortSpin_->setValue(profile.port > 0 ? profile.port : 8080);
        const int leIdx = tcpLineEndingCombo_->findData(lineEndingFromInt(profile.comm.lineEnding));
        if (leIdx >= 0) tcpLineEndingCombo_->setCurrentIndex(leIdx);
        tcpHexToolbar_->setHexMode(profile.comm.hexDisplay);
        QTimer::singleShot(0, this, [this] { toggleTcp(); });
    } else if (profile.driver == quesail::DatabaseKind::Telnet) {
        tabs_->removeTab(2);
        tabs_->removeTab(0);
        telnetHostEdit_->setText(profile.host);
        telnetPortSpin_->setValue(profile.port > 0 ? profile.port : 23);
        telnetHexCheck_->setChecked(profile.comm.hexDisplay);
        QTimer::singleShot(0, this, [this] { toggleTelnet(); });
    } else if (profile.driver == quesail::DatabaseKind::SerialPort) {
        tabs_->removeTab(1);
        tabs_->removeTab(0);
        serialPortCombo_->setCurrentText(profile.host);
        if (const int idx = serialBaudCombo_->findData(profile.comm.baudRate); idx >= 0)
            serialBaudCombo_->setCurrentIndex(idx);
        if (const int idx = serialDataBitsCombo_->findData(profile.comm.dataBits); idx >= 0)
            serialDataBitsCombo_->setCurrentIndex(idx);
        if (const int idx = serialStopBitsCombo_->findData(profile.comm.stopBits); idx >= 0)
            serialStopBitsCombo_->setCurrentIndex(idx);
        const QChar parityChar = profile.comm.parity.isEmpty() ? QChar('N') : profile.comm.parity.at(0).toUpper();
        if (const int idx = serialParityCombo_->findData(parityChar); idx >= 0)
            serialParityCombo_->setCurrentIndex(idx);
        if (const int idx = serialLineEndingCombo_->findData(lineEndingFromInt(profile.comm.lineEnding)); idx >= 0)
            serialLineEndingCombo_->setCurrentIndex(idx);
        serialHexToolbar_->setHexMode(profile.comm.hexDisplay);
        QTimer::singleShot(0, this, [this] { toggleSerial(); });
    }
}

CommPane::~CommPane() {
    stopTcp();
    if (telnetSocket_) {
        telnetSocket_->abort();
        telnetSocket_->deleteLater();
        telnetSocket_ = nullptr;
    }
    stopSerialWorker();
}

QJsonObject CommPane::sessionState() const {
    return {{QStringLiteral("kind"), QStringLiteral("commTools")},
            {QStringLiteral("profileId"), profileId}};
}

QWidget *CommPane::buildTcpTab() {
    using namespace quesail::ui;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *connRow = new QHBoxLayout;
    compactToolbarRow(connRow, 0, 0, 0);
    tcpModeCombo_ = new Select;
    tcpModeCombo_->setObjectName("commTcpMode");
    tcpModeCombo_->addItems({"TCP 客户端", "TCP 服务端"});
    tcpHostEdit_ = new TextInput;
    tcpHostEdit_->setObjectName("commTcpHost");
    tcpHostEdit_->setText("127.0.0.1");
    tcpHostEdit_->setPlaceholderText("主机地址或监听地址");
    tcpPortSpin_ = new NumberInput;
    tcpPortSpin_->setObjectName("commTcpPort");
    tcpPortSpin_->setRange(1, 65535);
    tcpPortSpin_->setValue(8080);
    tcpToggleBtn_ = new Button("连接", "commTcpToggle", QuickActionIcon::Plug);
    tcpToggleBtn_->setProperty("primary", true);
    tcpPeerCombo_ = new Select;
    tcpPeerCombo_->setObjectName("commTcpPeers");
    tcpPeerCombo_->setVisible(false);
    tcpPeerCombo_->setMinimumWidth(170);

    connRow->addWidget(new QLabel("模式"));
    connRow->addWidget(tcpModeCombo_);
    connRow->addWidget(new QLabel("地址"));
    connRow->addWidget(tcpHostEdit_, 1);
    connRow->addWidget(new QLabel("端口"));
    connRow->addWidget(tcpPortSpin_);
    connRow->addWidget(tcpPeerCombo_);
    connRow->addWidget(tcpToggleBtn_);
    layout->addLayout(connRow);

    tcpClientList_ = new CommTcpClientListWidget(page);
    tcpClientList_->setVisible(false);
    layout->addWidget(tcpClientList_);

    tcpLog_ = createCommLog("commTcpLog");
    layout->addWidget(tcpLog_, 1);

    tcpHexToolbar_ = new CommHexToolbarWidget(page, QStringLiteral("commTcpHex"));
    layout->addWidget(tcpHexToolbar_);

    auto *sendRow = new QHBoxLayout;
    compactToolbarRow(sendRow, 0, 0, 0);
    tcpSendEdit_ = new TextInput;
    tcpSendEdit_->setObjectName("commTcpPayload");
    tcpSendEdit_->setPlaceholderText("输入要发送的数据（开启 Hex 时按字节序列解析，例如 48 65 6C 6C 6F）");
    tcpLineEndingCombo_ = lineEndingCombo();
    tcpLineEndingCombo_->setObjectName("commTcpLineEnding");
    auto *sendBtn = new Button("发送", "commTcpSend", QuickActionIcon::Run);
    auto *clearBtn = new Button("清屏", "commTcpClear", QuickActionIcon::Erase);
    auto *exportBtn = new Button("导出日志", "commTcpExport", QuickActionIcon::Export);
    sendRow->addWidget(tcpSendEdit_, 1);
    sendRow->addWidget(tcpLineEndingCombo_);
    sendRow->addWidget(sendBtn);
    sendRow->addWidget(clearBtn);
    sendRow->addWidget(exportBtn);
    layout->addLayout(sendRow);

    tcpStatus_ = new QLabel("未连接");
    tcpStatus_->setObjectName("commTcpStatus");
    layout->addWidget(tcpStatus_);

    connect(tcpModeCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        stopTcp();
        const bool server = idx == 1;
        tcpPeerCombo_->setVisible(server);
        tcpClientList_->setVisible(server);
        tcpToggleBtn_->setText(server ? "开始监听" : "连接");
    });
    connect(tcpToggleBtn_, &QToolButton::clicked, this, &CommPane::toggleTcp);
    connect(sendBtn, &QToolButton::clicked, this, &CommPane::sendTcpPayload);
    connect(tcpSendEdit_, &QLineEdit::returnPressed, this, &CommPane::sendTcpPayload);
    connect(clearBtn, &QToolButton::clicked, tcpLog_, &QPlainTextEdit::clear);
    connect(exportBtn, &QToolButton::clicked, this, [this] {
        exportTrafficLog(tcpLog_, QStringLiteral("tcp_traffic.log"), tcpStatus_);
    });
    connect(tcpHexToolbar_, &CommHexToolbarWidget::cyclicSendTriggered, this, &CommPane::sendTcpPayload);
    connect(tcpHexToolbar_, &CommHexToolbarWidget::saveTemplateRequested, this, [this] {
        savePacketTemplateFromInput(tcpHexToolbar_, tcpSendEdit_->text(), tcpLineEndingCombo_);
    });
    connect(tcpHexToolbar_, &CommHexToolbarWidget::templateSelected, this, [this](const quesail::CommPacketTemplate &tpl) {
        tcpSendEdit_->setText(tpl.payload);
        tcpHexToolbar_->setHexMode(tpl.hexMode);
        tcpHexToolbar_->setChecksumType(tpl.checksum);
        const int leIdx = tcpLineEndingCombo_->findData(int(tpl.lineEnding));
        if (leIdx >= 0) tcpLineEndingCombo_->setCurrentIndex(leIdx);
    });
    connect(tcpClientList_, &CommTcpClientListWidget::disconnectRequested, this, [this](quintptr clientId) {
        for (int i = 0; i < tcpServerPeers_.size(); ++i) {
            QTcpSocket *peer = tcpServerPeers_.at(i);
            if (peer && reinterpret_cast<quintptr>(peer) == clientId) {
                peer->disconnectFromHost();
                break;
            }
        }
    });
    connect(tcpClientList_, &CommTcpClientListWidget::disconnectAllRequested, this, [this] {
        const auto copy = tcpServerPeers_;
        for (int i = 0; i < copy.size(); ++i) {
            if (copy.at(i))
                copy.at(i)->disconnectFromHost();
        }
    });
    return page;
}

void CommPane::stopTcp() {
    if (tcpHexToolbar_)
        tcpHexToolbar_->stopCyclicSend();
    if (tcpClient_) {
        tcpClient_->abort();
        tcpClient_->deleteLater();
        tcpClient_ = nullptr;
    }
    for (auto *peer : tcpServerPeers_) {
        if (peer) {
            peer->abort();
            peer->deleteLater();
        }
    }
    tcpServerPeers_.clear();
    tcpPeerCombo_->clear();
    if (tcpClientList_)
        tcpClientList_->clearClients();
    if (tcpServer_) {
        tcpServer_->close();
        tcpServer_->deleteLater();
        tcpServer_ = nullptr;
    }
    tcpToggleBtn_->setText(tcpModeCombo_->currentIndex() == 1 ? "开始监听" : "连接");
}

void CommPane::toggleTcp() {
    const bool serverMode = tcpModeCombo_->currentIndex() == 1;
    if (tcpClient_ || tcpServer_) {
        stopTcp();
        tcpStatus_->setText("已断开 TCP 会话");
        return;
    }
    const QString host = tcpHostEdit_->text().trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : tcpHostEdit_->text().trimmed();
    const quint16 port = static_cast<quint16>(tcpPortSpin_->value());

    if (!serverMode) {
        tcpClient_ = new QTcpSocket(this);
        connect(tcpClient_, &QTcpSocket::connected, this, [this, host, port] {
            tcpToggleBtn_->setText("断开");
            tcpStatus_->setText(quesail::trText(QString("已连接 %1:%2")).arg(host).arg(port));
        });
        connect(tcpClient_, &QTcpSocket::readyRead, this, [this] {
            if (!tcpClient_) return;
            appendTrafficLog(tcpLog_, "RX", tcpClient_->readAll(), tcpHexToolbar_->isHexMode());
        });
        connect(tcpClient_, &QTcpSocket::disconnected, this, [this] {
            tcpStatus_->setText("对端已关闭连接");
            stopTcp();
        });
        connect(tcpClient_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
            if (tcpClient_) tcpStatus_->setText(quesail::trText(QStringLiteral("TCP 错误：%1")).arg(tcpClient_->errorString()));
        });
        tcpStatus_->setText(quesail::trText(QString("正在连接 %1:%2…")).arg(host).arg(port));
        tcpToggleBtn_->setText("停止");
        tcpClient_->connectToHost(host, port);
    } else {
        tcpServer_ = new QTcpServer(this);
        QHostAddress addr(host);
        if (addr.isNull()) addr = QHostAddress::LocalHost;
        if (!tcpServer_->listen(addr, port)) {
            tcpStatus_->setText(quesail::trText(QStringLiteral("监听失败：%1")).arg(tcpServer_->errorString()));
            stopTcp();
            return;
        }
        tcpToggleBtn_->setText("停止监听");
        tcpStatus_->setText(quesail::trText(QString("正在监听 %1:%2")).arg(addr.toString()).arg(port));
        connect(tcpServer_, &QTcpServer::newConnection, this, [this] {
            while (tcpServer_ && tcpServer_->hasPendingConnections()) {
                auto *peer = tcpServer_->nextPendingConnection();
                const quintptr peerId = reinterpret_cast<quintptr>(peer);
                const QString label = QString("%1:%2").arg(peer->peerAddress().toString()).arg(peer->peerPort());
                tcpServerPeers_.append(peer);
                tcpPeerCombo_->addItem(label, qint64(peerId));
                if (tcpClientList_)
                    tcpClientList_->addClient(peerId, label);
                tcpLog_->appendPlainText(quesail::trText(QString("[%1] 客户端已接入：%2")).arg(QTime::currentTime().toString("HH:mm:ss"), label));
                connect(peer, &QTcpSocket::readyRead, this, [this, peer, peerId, label] {
                    const QByteArray incoming = peer->readAll();
                    if (tcpClientList_)
                        tcpClientList_->recordBytes(peerId, incoming.size(), 0);
                    appendTrafficLog(tcpLog_, "RX(" + label + ")", incoming, tcpHexToolbar_->isHexMode());
                });
                connect(peer, &QTcpSocket::disconnected, this, [this, peer, peerId, label] {
                    tcpServerPeers_.removeAll(peer);
                    if (tcpClientList_)
                        tcpClientList_->removeClient(peerId);
                    for (int i = 0; i < tcpPeerCombo_->count(); ++i) {
                        if (tcpPeerCombo_->itemText(i) == label) {
                            tcpPeerCombo_->removeItem(i);
                            break;
                        }
                    }
                    peer->deleteLater();
                });
            }
        });
    }
}

void CommPane::sendTcpPayload() {
    QByteArray data;
    const bool hexMode = tcpHexToolbar_->isHexMode();
    if (hexMode) {
        QString err;
        auto parsed = quesail::hexStringToBytes(tcpSendEdit_->text(), &err);
        if (!parsed) {
            tcpStatus_->setText(err);
            return;
        }
        data = std::move(*parsed);
    } else {
        data = quesail::applyLineEnding(tcpSendEdit_->text().toUtf8(), selectedLineEnding(tcpLineEndingCombo_));
    }
    data = quesail::appendChecksum(data, tcpHexToolbar_->checksumType());

    if (tcpClient_ && tcpClient_->state() == QAbstractSocket::ConnectedState) {
        tcpClient_->write(data);
        appendTrafficLog(tcpLog_, "TX", data, hexMode);
        return;
    }
    if (tcpServer_ && !tcpServerPeers_.isEmpty()) {
        if (tcpClientList_ && tcpClientList_->isBroadcastMode()) {
            for (int i = 0; i < tcpServerPeers_.size(); ++i) {
                QTcpSocket *peer = tcpServerPeers_.at(i);
                if (peer) {
                    peer->write(data);
                    tcpClientList_->recordBytes(reinterpret_cast<quintptr>(peer), 0, data.size());
                }
            }
            appendTrafficLog(tcpLog_, QStringLiteral("TX(广播)"), data, hexMode);
            return;
        }
        const quintptr targetId = tcpClientList_ ? tcpClientList_->selectedClientId() : 0;
        QTcpSocket *target = nullptr;
        for (int i = 0; i < tcpServerPeers_.size(); ++i) {
            if (tcpServerPeers_.at(i) && reinterpret_cast<quintptr>(tcpServerPeers_.at(i)) == targetId) {
                target = tcpServerPeers_.at(i);
                break;
            }
        }
        const int idx = tcpPeerCombo_->currentIndex();
        if (!target && idx >= 0 && idx < tcpServerPeers_.size())
            target = tcpServerPeers_.at(idx);
        if (target) {
            target->write(data);
            if (tcpClientList_)
                tcpClientList_->recordBytes(reinterpret_cast<quintptr>(target), 0, data.size());
            const QString label = QStringLiteral("%1:%2").arg(target->peerAddress().toString()).arg(target->peerPort());
            appendTrafficLog(tcpLog_, "TX(" + label + ")", data, hexMode);
            return;
        }
    }
    tcpStatus_->setText("请先建立 TCP 连接或等待客户端接入");
}

QWidget *CommPane::buildTelnetTab() {
    using namespace quesail::ui;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *connRow = new QHBoxLayout;
    compactToolbarRow(connRow, 0, 0, 0);
    telnetHostEdit_ = new TextInput;
    telnetHostEdit_->setObjectName("commTelnetHost");
    telnetHostEdit_->setText("127.0.0.1");
    telnetPortSpin_ = new NumberInput;
    telnetPortSpin_->setObjectName("commTelnetPort");
    telnetPortSpin_->setRange(1, 65535);
    telnetPortSpin_->setValue(23);
    telnetToggleBtn_ = new Button("连接 Telnet", "commTelnetToggle", QuickActionIcon::Plug);
    telnetToggleBtn_->setProperty("primary", true);
    connRow->addWidget(new QLabel("主机"));
    connRow->addWidget(telnetHostEdit_, 1);
    connRow->addWidget(new QLabel("端口"));
    connRow->addWidget(telnetPortSpin_);
    connRow->addWidget(telnetToggleBtn_);
    layout->addLayout(connRow);

    telnetLog_ = createCommLog("commTelnetLog");
    layout->addWidget(telnetLog_, 1);

    auto *sendRow = new QHBoxLayout;
    compactToolbarRow(sendRow, 0, 0, 0);
    telnetCommandEdit_ = new TextInput;
    telnetCommandEdit_->setObjectName("commTelnetCommand");
    telnetCommandEdit_->setPlaceholderText("输入命令按回车发送（自动附加 CRLF 并协商 Telnet IAC）");
    telnetHexCheck_ = new CheckBox("Hex 显示");
    auto *sendBtn = new Button("发送命令", "commTelnetSend", QuickActionIcon::Run);
    auto *clearBtn = new Button("清屏", "commTelnetClear", QuickActionIcon::Erase);
    auto *exportBtn = new Button("导出日志", "commTelnetExport", QuickActionIcon::Export);
    sendRow->addWidget(telnetCommandEdit_, 1);
    sendRow->addWidget(telnetHexCheck_);
    sendRow->addWidget(sendBtn);
    sendRow->addWidget(clearBtn);
    sendRow->addWidget(exportBtn);
    layout->addLayout(sendRow);

    telnetStatus_ = new QLabel("未连接");
    telnetStatus_->setObjectName("commTelnetStatus");
    layout->addWidget(telnetStatus_);

    connect(telnetToggleBtn_, &QToolButton::clicked, this, &CommPane::toggleTelnet);
    connect(sendBtn, &QToolButton::clicked, this, &CommPane::sendTelnetCommand);
    connect(telnetCommandEdit_, &QLineEdit::returnPressed, this, &CommPane::sendTelnetCommand);
    connect(clearBtn, &QToolButton::clicked, telnetLog_, &QPlainTextEdit::clear);
    connect(exportBtn, &QToolButton::clicked, this, [this] {
        exportTrafficLog(telnetLog_, QStringLiteral("telnet_traffic.log"), telnetStatus_);
    });
    return page;
}

void CommPane::toggleTelnet() {
    if (telnetSocket_) {
        telnetSocket_->abort();
        telnetSocket_->deleteLater();
        telnetSocket_ = nullptr;
        telnetToggleBtn_->setText("连接 Telnet");
        telnetStatus_->setText("已断开");
        return;
    }
    const QString host = telnetHostEdit_->text().trimmed();
    const quint16 port = static_cast<quint16>(telnetPortSpin_->value());
    if (host.isEmpty()) {
        telnetStatus_->setText("请填写 Telnet 主机");
        return;
    }
    telnetSocket_ = new QTcpSocket(this);
    connect(telnetSocket_, &QTcpSocket::connected, this, [this, host, port] {
        telnetToggleBtn_->setText("断开");
        telnetStatus_->setText(quesail::trText(QString("已连接 Telnet %1:%2")).arg(host).arg(port));
    });
    connect(telnetSocket_, &QTcpSocket::readyRead, this, [this] {
        if (!telnetSocket_) return;
        QByteArray iacReplies;
        const QByteArray textBytes = quesail::processTelnetStream(telnetSocket_->readAll(), iacReplies);
        if (!iacReplies.isEmpty())
            telnetSocket_->write(iacReplies);
        if (!textBytes.isEmpty())
            appendTrafficLog(telnetLog_, "RX", textBytes, telnetHexCheck_->isChecked());
    });
    connect(telnetSocket_, &QTcpSocket::disconnected, this, [this] {
        telnetStatus_->setText("Telnet 会话已关闭");
        if (telnetSocket_) {
            telnetSocket_->deleteLater();
            telnetSocket_ = nullptr;
        }
        telnetToggleBtn_->setText("连接 Telnet");
    });
    connect(telnetSocket_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        if (telnetSocket_) telnetStatus_->setText(quesail::trText(QStringLiteral("Telnet 错误：%1")).arg(telnetSocket_->errorString()));
    });
    telnetToggleBtn_->setText("停止");
    telnetStatus_->setText(quesail::trText(QString("正在连接 %1:%2…")).arg(host).arg(port));
    telnetSocket_->connectToHost(host, port);
}

void CommPane::sendTelnetCommand() {
    if (!telnetSocket_ || telnetSocket_->state() != QAbstractSocket::ConnectedState) {
        telnetStatus_->setText("请先连接 Telnet");
        return;
    }
    const QByteArray payload = quesail::applyLineEnding(telnetCommandEdit_->text().toUtf8(), quesail::LineEnding::CrLf);
    telnetSocket_->write(payload);
    appendTrafficLog(telnetLog_, "TX", payload, telnetHexCheck_->isChecked());
    telnetCommandEdit_->clear();
}

QWidget *CommPane::buildSerialTab() {
    using namespace quesail::ui;
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);

    auto *connRow = new QHBoxLayout;
    compactToolbarRow(connRow, 0, 0, 0);
    serialPortCombo_ = new Select;
    serialPortCombo_->setObjectName("commSerialPort");
    serialPortCombo_->setEditable(true);
    serialPortCombo_->setMinimumWidth(180);
    auto *refreshBtn = new Button("刷新串口", "commSerialRefresh", QuickActionIcon::Refresh);
    serialBaudCombo_ = new Select;
    for (const char *rate : {"9600", "19200", "38400", "57600", "115200", "230400", "460800", "921600"})
        serialBaudCombo_->addItem(QString::fromLatin1(rate), QString::fromLatin1(rate).toInt());
    serialBaudCombo_->setCurrentText("115200");
    serialDataBitsCombo_ = new Select;
    for (int bits : {8, 7, 6, 5}) serialDataBitsCombo_->addItem(QString::number(bits), bits);
    serialParityCombo_ = new Select;
    serialParityCombo_->addItem("无校验 (N)", QChar('N'));
    serialParityCombo_->addItem("偶校验 (E)", QChar('E'));
    serialParityCombo_->addItem("奇校验 (O)", QChar('O'));
    serialStopBitsCombo_ = new Select;
    serialStopBitsCombo_->addItem("1", 1);
    serialStopBitsCombo_->addItem("2", 2);
    serialToggleBtn_ = new Button("打开串口", "commSerialToggle", QuickActionIcon::Plug);
    serialToggleBtn_->setProperty("primary", true);

    connRow->addWidget(new QLabel("串口"));
    connRow->addWidget(serialPortCombo_, 1);
    connRow->addWidget(refreshBtn);
    connRow->addWidget(new QLabel("波特率"));
    connRow->addWidget(serialBaudCombo_);
    connRow->addWidget(new QLabel("数据位"));
    connRow->addWidget(serialDataBitsCombo_);
    connRow->addWidget(new QLabel("校验"));
    connRow->addWidget(serialParityCombo_);
    connRow->addWidget(new QLabel("停止位"));
    connRow->addWidget(serialStopBitsCombo_);
    connRow->addWidget(serialToggleBtn_);
    layout->addLayout(connRow);

    auto *serialSplitter = new QSplitter(Qt::Vertical, page);
    serialSplitter->setChildrenCollapsible(false);
    serialLog_ = createCommLog("commSerialLog");
    serialPlotter_ = new CommSerialPlotterWidget(serialSplitter);
    serialSplitter->addWidget(serialLog_);
    serialSplitter->addWidget(serialPlotter_);
    serialSplitter->setSizes({260, 170});
    layout->addWidget(serialSplitter, 1);

    serialHexToolbar_ = new CommHexToolbarWidget(page, QStringLiteral("commSerialHex"));
    layout->addWidget(serialHexToolbar_);

    auto *sendRow = new QHBoxLayout;
    compactToolbarRow(sendRow, 0, 0, 0);
    serialSendEdit_ = new TextInput;
    serialSendEdit_->setObjectName("commSerialPayload");
    serialSendEdit_->setPlaceholderText("输入要发送到串口的数据");
    serialLineEndingCombo_ = lineEndingCombo();
    auto *sendBtn = new Button("发送", "commSerialSend", QuickActionIcon::Run);
    auto *clearBtn = new Button("清屏", "commSerialClear", QuickActionIcon::Erase);
    auto *exportBtn = new Button("导出日志", "commSerialExport", QuickActionIcon::Export);
    sendRow->addWidget(serialSendEdit_, 1);
    sendRow->addWidget(serialLineEndingCombo_);
    sendRow->addWidget(sendBtn);
    sendRow->addWidget(clearBtn);
    sendRow->addWidget(exportBtn);
    layout->addLayout(sendRow);

    serialStatus_ = new QLabel("串口未打开");
    serialStatus_->setObjectName("commSerialStatus");
    layout->addWidget(serialStatus_);

    connect(refreshBtn, &QToolButton::clicked, this, &CommPane::refreshSerialList);
    connect(serialToggleBtn_, &QToolButton::clicked, this, &CommPane::toggleSerial);
    connect(sendBtn, &QToolButton::clicked, this, &CommPane::sendSerialPayload);
    connect(serialSendEdit_, &QLineEdit::returnPressed, this, &CommPane::sendSerialPayload);
    connect(clearBtn, &QToolButton::clicked, serialLog_, &QPlainTextEdit::clear);
    connect(exportBtn, &QToolButton::clicked, this, [this] {
        exportTrafficLog(serialLog_, QStringLiteral("serial_traffic.log"), serialStatus_);
    });
    connect(serialHexToolbar_, &CommHexToolbarWidget::cyclicSendTriggered, this, &CommPane::sendSerialPayload);
    connect(serialHexToolbar_, &CommHexToolbarWidget::saveTemplateRequested, this, [this] {
        savePacketTemplateFromInput(serialHexToolbar_, serialSendEdit_->text(), serialLineEndingCombo_);
    });
    connect(serialHexToolbar_, &CommHexToolbarWidget::templateSelected, this, [this](const quesail::CommPacketTemplate &tpl) {
        serialSendEdit_->setText(tpl.payload);
        serialHexToolbar_->setHexMode(tpl.hexMode);
        serialHexToolbar_->setChecksumType(tpl.checksum);
        const int leIdx = serialLineEndingCombo_->findData(int(tpl.lineEnding));
        if (leIdx >= 0) serialLineEndingCombo_->setCurrentIndex(leIdx);
    });
    refreshSerialList();
    return page;
}

void CommPane::refreshSerialList() {
    const QString prev = serialPortCombo_->currentText();
    serialPortCombo_->clear();
    const auto ports = quesail::listSerialPorts();
    for (const auto &p : ports)
        serialPortCombo_->addItem(p.devicePath, p.devicePath);
    if (!prev.isEmpty())
        serialPortCombo_->setEditText(prev);
    serialStatus_->setText(ports.isEmpty() ? QStringLiteral("未发现串口设备（可手动输入设备路径）")
                                           : quesail::trText(QString("已发现 %1 个串口设备")).arg(ports.size()));
}

void CommPane::stopSerialWorker() {
    if (serialHexToolbar_)
        serialHexToolbar_->stopCyclicSend();
    if (serialStopFlag_)
        serialStopFlag_->store(true);
    if (serialThread_) {
        serialThread_->quit();
        serialThread_->wait(1000);
        serialThread_->deleteLater();
        serialThread_ = nullptr;
    }
    if (serialWorker_) {
        serialWorker_->deleteLater();
        serialWorker_ = nullptr;
    }
    serialStopFlag_.reset();
    if (serialToggleBtn_) serialToggleBtn_->setText("打开串口");
}

void CommPane::toggleSerial() {
    if (serialThread_) {
        stopSerialWorker();
        serialStatus_->setText("已关闭串口");
        return;
    }
    quesail::SerialPortConfig cfg;
    cfg.devicePath = serialPortCombo_->currentText().trimmed();
    cfg.baudRate = serialBaudCombo_->currentData().toInt();
    cfg.dataBits = serialDataBitsCombo_->currentData().toInt();
    cfg.parity = serialParityCombo_->currentData().toChar().toLatin1();
    cfg.stopBits = serialStopBitsCombo_->currentData().toInt();

    serialStopFlag_ = std::make_shared<std::atomic_bool>(false);
    serialThread_ = new QThread(this);
    auto *worker = new SerialWorker(serialStopFlag_);
    serialWorker_ = worker;
    worker->moveToThread(serialThread_);
    connect(serialThread_, &QThread::started, worker, [worker, cfg] { worker->startLoop(cfg); });
    connect(worker, &SerialWorker::opened, this, [this](const QString &path) {
        serialToggleBtn_->setText("关闭串口");
        serialStatus_->setText(quesail::trText(QStringLiteral("串口已打开：%1")).arg(path));
    });
    connect(worker, &SerialWorker::bytesReceived, this, [this](const QByteArray &bytes) {
        const bool hexMode = serialHexToolbar_->isHexMode();
        appendTrafficLog(serialLog_, "RX", bytes, hexMode);
        if (!hexMode && serialPlotter_) {
            serialPlotPartial_.append(QString::fromUtf8(bytes));
            int nl = -1;
            while ((nl = serialPlotPartial_.indexOf(QLatin1Char('\n'))) >= 0) {
                const QString line = serialPlotPartial_.left(nl).trimmed();
                serialPlotPartial_.remove(0, nl + 1);
                if (!line.isEmpty())
                    serialPlotter_->appendLine(line);
            }
        }
    });
    connect(worker, &SerialWorker::bytesSent, this, [this](const QByteArray &bytes) {
        appendTrafficLog(serialLog_, "TX", bytes, serialHexToolbar_->isHexMode());
    });
    connect(worker, &SerialWorker::failed, this, [this](const QString &err) {
        serialStatus_->setText(err);
    });
    connect(worker, &SerialWorker::stopped, this, [this] { stopSerialWorker(); });
    serialThread_->start();
}

void CommPane::sendSerialPayload() {
    if (!serialWorker_) {
        serialStatus_->setText("请先打开串口");
        return;
    }
    QByteArray data;
    if (serialHexToolbar_->isHexMode()) {
        QString err;
        auto parsed = quesail::hexStringToBytes(serialSendEdit_->text(), &err);
        if (!parsed) {
            serialStatus_->setText(err);
            return;
        }
        data = std::move(*parsed);
    } else {
        data = quesail::applyLineEnding(serialSendEdit_->text().toUtf8(), selectedLineEnding(serialLineEndingCombo_));
    }
    data = quesail::appendChecksum(data, serialHexToolbar_->checksumType());
    QMetaObject::invokeMethod(serialWorker_, "writeBytes", Qt::QueuedConnection, Q_ARG(QByteArray, data));
}

void CommPane::exportTrafficLog(QPlainTextEdit *log, const QString &defaultName, QLabel *statusLabel) {
    if (!log)
        return;
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出通信日志"),
        quesail::ui::defaultSaveFilePath(this, defaultName),
        QStringLiteral("日志文件 (*.log *.txt);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), file.errorString());
        return;
    }
    file.write(log->toPlainText().toUtf8());
    if (statusLabel)
        statusLabel->setText(quesail::trText(QStringLiteral("已导出日志到：%1")).arg(path));
}

void CommPane::savePacketTemplateFromInput(CommHexToolbarWidget *toolbar, const QString &payload,
                                           QComboBox *lineEndingCombo) {
    if (!toolbar)
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("保存数据包模板"),
                                               QStringLiteral("模板名称"), QLineEdit::Normal, QString(), &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    quesail::CommPacketTemplate tpl;
    tpl.name = name;
    tpl.payload = payload;
    tpl.hexMode = toolbar->isHexMode();
    tpl.lineEnding = selectedLineEnding(lineEndingCombo);
    tpl.checksum = toolbar->checksumType();
    auto list = toolbar->templates();
    list.append(tpl);
    toolbar->setTemplates(list);
}

void CommPane::appendTrafficLog(QPlainTextEdit *log, const QString &direction,
                                const QByteArray &bytes, bool hexMode) {
    if (!log) return;
    const QString ts = QTime::currentTime().toString(QStringLiteral("HH:mm:ss.zzz"));
    const QString text = hexMode ? quesail::formatHexPayload(bytes) : QString::fromUtf8(bytes);
    log->appendPlainText(QString("[%1] %2  %3").arg(ts, direction, text));
}

#include "comm_pane.moc"
