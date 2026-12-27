#pragma once

#include "quesail/comm_tools.hpp"
#include "workspace_pane.hpp"

#include <QPointer>
#include <QVector>
#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QTabWidget;
class QTcpServer;
class QTcpSocket;
class QThread;
class QToolButton;
class CommHexToolbarWidget;
class CommSerialPlotterWidget;
class CommTcpClientListWidget;

class CommPane final : public WorkspacePane {
    Q_OBJECT
public:
    explicit CommPane(QWidget *parent = nullptr);
    explicit CommPane(const quesail::ConnectionProfile &profile, QWidget *parent = nullptr);
    ~CommPane() override;

    QJsonObject sessionState() const override;

private:
    QWidget *buildTcpTab();
    QWidget *buildTelnetTab();
    QWidget *buildSerialTab();

    void toggleTcp();
    void sendTcpPayload();
    void stopTcp();

    void toggleTelnet();
    void sendTelnetCommand();

    void refreshSerialList();
    void toggleSerial();
    void sendSerialPayload();
    void stopSerialWorker();
    void exportTrafficLog(QPlainTextEdit *log, const QString &defaultName, QLabel *statusLabel);
    void savePacketTemplateFromInput(CommHexToolbarWidget *toolbar, const QString &payload,
                                     QComboBox *lineEndingCombo);

    static void appendTrafficLog(QPlainTextEdit *log, const QString &direction,
                                 const QByteArray &bytes, bool hexMode);

    QTabWidget *tabs_ = nullptr;

    // TCP state
    QComboBox *tcpModeCombo_ = nullptr;
    QLineEdit *tcpHostEdit_ = nullptr;
    QSpinBox *tcpPortSpin_ = nullptr;
    QComboBox *tcpPeerCombo_ = nullptr;
    QToolButton *tcpToggleBtn_ = nullptr;
    QLineEdit *tcpSendEdit_ = nullptr;
    QComboBox *tcpLineEndingCombo_ = nullptr;
    CommHexToolbarWidget *tcpHexToolbar_ = nullptr;
    CommTcpClientListWidget *tcpClientList_ = nullptr;
    QPlainTextEdit *tcpLog_ = nullptr;
    QLabel *tcpStatus_ = nullptr;
    QTcpSocket *tcpClient_ = nullptr;
    QTcpServer *tcpServer_ = nullptr;
    QVector<QTcpSocket *> tcpServerPeers_;

    // Telnet state
    QLineEdit *telnetHostEdit_ = nullptr;
    QSpinBox *telnetPortSpin_ = nullptr;
    QToolButton *telnetToggleBtn_ = nullptr;
    QLineEdit *telnetCommandEdit_ = nullptr;
    QCheckBox *telnetHexCheck_ = nullptr;
    QPlainTextEdit *telnetLog_ = nullptr;
    QLabel *telnetStatus_ = nullptr;
    QTcpSocket *telnetSocket_ = nullptr;

    // Serial state (I/O stays off GUI thread)
    QComboBox *serialPortCombo_ = nullptr;
    QComboBox *serialBaudCombo_ = nullptr;
    QComboBox *serialDataBitsCombo_ = nullptr;
    QComboBox *serialParityCombo_ = nullptr;
    QComboBox *serialStopBitsCombo_ = nullptr;
    QToolButton *serialToggleBtn_ = nullptr;
    QLineEdit *serialSendEdit_ = nullptr;
    QComboBox *serialLineEndingCombo_ = nullptr;
    CommHexToolbarWidget *serialHexToolbar_ = nullptr;
    CommSerialPlotterWidget *serialPlotter_ = nullptr;
    QPlainTextEdit *serialLog_ = nullptr;
    QLabel *serialStatus_ = nullptr;
    QObject *serialWorker_ = nullptr;
    QThread *serialThread_ = nullptr;
    std::shared_ptr<std::atomic_bool> serialStopFlag_;
    QString serialPlotPartial_;
    QLabel *titleLabel_ = nullptr;
};
