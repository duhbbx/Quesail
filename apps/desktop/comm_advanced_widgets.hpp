// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/comm_tools.hpp"

#include <QHash>
#include <QString>
#include <QVector>
#include <QWidget>

class QLabel;
class QTableWidget;
class QTimer;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class Select;
} // namespace quesail::ui

class CommHexToolbarWidget final : public QWidget {
    Q_OBJECT
public:
    explicit CommHexToolbarWidget(QWidget *parent = nullptr,
                                  const QString &hexObjectName = {});

    bool isHexMode() const;
    void setHexMode(bool hex);
    quesail::CommChecksumType checksumType() const;
    void setChecksumType(quesail::CommChecksumType type);
    int cyclicIntervalMs() const;
    bool isCyclicActive() const;
    void stopCyclicSend();

    const QVector<quesail::CommPacketTemplate> &templates() const { return templates_; }
    void setTemplates(const QVector<quesail::CommPacketTemplate> &templates);

signals:
    void hexModeChanged(bool hex);
    void checksumChanged(quesail::CommChecksumType type);
    void cyclicSendTriggered();
    void templateSelected(const quesail::CommPacketTemplate &tpl);
    void saveTemplateRequested();

private:
    void reloadTemplateCombo();
    void openTemplateManager();
    void toggleCyclicSend();

    quesail::ui::CheckBox *hexCheck_ = nullptr;
    quesail::ui::Select *checksumCombo_ = nullptr;
    quesail::ui::NumberInput *intervalSpin_ = nullptr;
    quesail::ui::Button *cyclicBtn_ = nullptr;
    quesail::ui::Select *templateCombo_ = nullptr;
    quesail::ui::Button *saveTplBtn_ = nullptr;
    quesail::ui::Button *manageTplBtn_ = nullptr;
    QTimer *cyclicTimer_ = nullptr;
    QVector<quesail::CommPacketTemplate> templates_;
};

class CommSerialPlotterWidget final : public QWidget {
    Q_OBJECT
public:
    static constexpr int kMaxSamplesPerChannel = 500;
    static constexpr int kMaxChannels = 8;

    explicit CommSerialPlotterWidget(QWidget *parent = nullptr);

    void appendLine(const QString &line);
    void appendSample(const QString &channel, double value);
    void clear();
    void setPaused(bool paused);
    bool isPaused() const { return paused_; }
    int channelCount() const { return channels_.size(); }
    int sampleCount(const QString &channel) const;

protected:
    void paintEvent(QPaintEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    struct ChannelBuffer {
        QString name;
        QVector<double> values;
        double latest = 0.0;
    };

    class CanvasWidget;

    void applyTheme();
    QColor channelColor(int index) const;

    CanvasWidget *canvas_ = nullptr;
    quesail::ui::Button *pauseBtn_ = nullptr;
    quesail::ui::Button *clearBtn_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QVector<ChannelBuffer> channels_;
    QHash<QString, int> channelIndex_;
    bool paused_ = false;
    bool applyingTheme_ = false;
};

class CommTcpClientListWidget final : public QWidget {
    Q_OBJECT
public:
    explicit CommTcpClientListWidget(QWidget *parent = nullptr);

    void addClient(quintptr clientId, const QString &endpoint);
    void removeClient(quintptr clientId);
    void recordBytes(quintptr clientId, qint64 rxDelta, qint64 txDelta);
    void clearClients();

    quintptr selectedClientId() const;
    bool isBroadcastMode() const;
    int clientCount() const { return clients_.size(); }

signals:
    void disconnectRequested(quintptr clientId);
    void disconnectAllRequested();
    void targetChanged(quintptr clientId, bool broadcast);

private:
    struct ClientInfo {
        quintptr id = 0;
        QString endpoint;
        qint64 rxBytes = 0;
        qint64 txBytes = 0;
    };

    void rebuildTable();
    void emitTarget();

    QTableWidget *table_ = nullptr;
    quesail::ui::CheckBox *broadcastCheck_ = nullptr;
    quesail::ui::Button *disconnectBtn_ = nullptr;
    quesail::ui::Button *disconnectAllBtn_ = nullptr;
    QLabel *countLabel_ = nullptr;
    QVector<ClientInfo> clients_;
};
