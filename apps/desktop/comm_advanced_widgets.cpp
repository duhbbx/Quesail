// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "comm_advanced_widgets.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QScopeGuard>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {

QVector<quesail::CommPacketTemplate> defaultPacketTemplates() {
    QVector<quesail::CommPacketTemplate> list;
    quesail::CommPacketTemplate atPing;
    atPing.name = QStringLiteral("AT 握手");
    atPing.payload = QStringLiteral("AT");
    atPing.hexMode = false;
    atPing.lineEnding = quesail::LineEnding::CrLf;
    atPing.checksum = quesail::CommChecksumType::None;
    list.append(atPing);

    quesail::CommPacketTemplate modbusRead;
    modbusRead.name = QStringLiteral("Modbus 读保持寄存器");
    modbusRead.payload = QStringLiteral("01 03 00 00 00 02");
    modbusRead.hexMode = true;
    modbusRead.lineEnding = quesail::LineEnding::None;
    modbusRead.checksum = quesail::CommChecksumType::Crc16Modbus;
    list.append(modbusRead);

    return list;
}

class TemplateManagerDialog final : public quesail::ui::Dialog {
public:
    explicit TemplateManagerDialog(const QVector<quesail::CommPacketTemplate> &templates,
                                   QWidget *parent = nullptr)
        : quesail::ui::Dialog(parent), items_(templates) {
        setWindowTitle(QStringLiteral("数据包模板管理"));
        resize(640, 420);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(10, 10, 10, 10);
        root->setSpacing(8);

        auto *bar = new QHBoxLayout();
        bar->setSpacing(6);
        auto *delBtn = new quesail::ui::Button(QStringLiteral("删除选中"), QStringLiteral("tplDelete"),
                                               quesail::ui::QuickActionIcon::Erase, this);
        auto *importBtn = new quesail::ui::Button(QStringLiteral("导入 JSON"), QStringLiteral("tplImport"),
                                                  quesail::ui::QuickActionIcon::Open, this);
        auto *exportBtn = new quesail::ui::Button(QStringLiteral("导出 JSON"), QStringLiteral("tplExport"),
                                                  quesail::ui::QuickActionIcon::Export, this);
        bar->addWidget(delBtn);
        bar->addStretch();
        bar->addWidget(importBtn);
        bar->addWidget(exportBtn);
        root->addLayout(bar);

        table_ = new QTableWidget(0, 4, this);
        table_->setHorizontalHeaderLabels(QStringList{QStringLiteral("名称"), QStringLiteral("模式"),
                                                      QStringLiteral("校验"), QStringLiteral("内容")});
        table_->setSelectionBehavior(QAbstractItemView::SelectRows);
        table_->setSelectionMode(QAbstractItemView::SingleSelection);
        table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table_->verticalHeader()->hide();
        table_->horizontalHeader()->setStretchLastSection(true);
        root->addWidget(table_, 1);

        auto *buttons = new quesail::ui::FormButtons(this);
        root->addWidget(buttons);

        refresh();

        connect(delBtn, &QToolButton::clicked, this, [this] {
            const int r = table_->currentRow();
            if (r >= 0 && r < items_.size()) {
                items_.removeAt(r);
                refresh();
            }
        });
        connect(importBtn, &QToolButton::clicked, this, [this] {
            const QString path = QFileDialog::getOpenFileName(
                this, QStringLiteral("导入模板 JSON"), quesail::ui::defaultOpenDirectory(this),
                QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
            if (path.isEmpty())
                return;
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly)) {
                quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"), f.errorString());
                return;
            }
            QVector<quesail::CommPacketTemplate> parsed;
            QString err;
            if (!quesail::parseCommPacketTemplates(f.readAll(), parsed, &err)) {
                quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"), err);
                return;
            }
            items_ = parsed;
            refresh();
        });
        connect(exportBtn, &QToolButton::clicked, this, [this] {
            const QString path = QFileDialog::getSaveFileName(
                this, QStringLiteral("导出模板 JSON"),
                quesail::ui::defaultSaveFilePath(this, QStringLiteral("comm_templates.json")),
                QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
            if (path.isEmpty())
                return;
            QFile f(path);
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), f.errorString());
                return;
            }
            f.write(quesail::serializeCommPacketTemplates(items_));
        });
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    }

    const QVector<quesail::CommPacketTemplate> &templates() const { return items_; }

private:
    void refresh() {
        table_->setRowCount(items_.size());
        for (int i = 0; i < items_.size(); ++i) {
            const auto &t = items_.at(i);
            table_->setItem(i, 0, new QTableWidgetItem(t.name));
            table_->setItem(i, 1, new QTableWidgetItem(t.hexMode ? QStringLiteral("HEX") : QStringLiteral("ASCII")));
            table_->setItem(i, 2, new QTableWidgetItem(quesail::commChecksumName(t.checksum)));
            table_->setItem(i, 3, new QTableWidgetItem(t.payload));
        }
    }

    QVector<quesail::CommPacketTemplate> items_;
    QTableWidget *table_ = nullptr;
};

} // namespace

// ---------------------------------------------------------------------------
// CommHexToolbarWidget
// ---------------------------------------------------------------------------

CommHexToolbarWidget::CommHexToolbarWidget(QWidget *parent, const QString &hexObjectName)
    : QWidget(parent) {
    setObjectName(QStringLiteral("commHexToolbarWidget"));
    templates_ = defaultPacketTemplates();

    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);

    hexCheck_ = new quesail::ui::CheckBox(QStringLiteral("Hex 收发"), this);
    if (!hexObjectName.isEmpty())
        hexCheck_->setObjectName(hexObjectName);
    row->addWidget(hexCheck_);

    row->addWidget(new QLabel(QStringLiteral("校验"), this));
    checksumCombo_ = new quesail::ui::Select(this);
    checksumCombo_->setObjectName(QStringLiteral("commChecksumSelect"));
    checksumCombo_->addItem(QStringLiteral("无校验"), int(quesail::CommChecksumType::None));
    checksumCombo_->addItem(QStringLiteral("CRC16-Modbus"), int(quesail::CommChecksumType::Crc16Modbus));
    checksumCombo_->addItem(QStringLiteral("CRC32-IEEE"), int(quesail::CommChecksumType::Crc32Ieee));
    checksumCombo_->addItem(QStringLiteral("LRC"), int(quesail::CommChecksumType::Lrc));
    checksumCombo_->addItem(QStringLiteral("XOR8"), int(quesail::CommChecksumType::Xor8));
    row->addWidget(checksumCombo_);

    row->addWidget(new QLabel(QStringLiteral("周期(ms)"), this));
    intervalSpin_ = new quesail::ui::NumberInput(this);
    intervalSpin_->setObjectName(QStringLiteral("commCyclicIntervalSpin"));
    intervalSpin_->setRange(20, 60000);
    intervalSpin_->setValue(1000);
    intervalSpin_->setSingleStep(100);
    row->addWidget(intervalSpin_);

    cyclicBtn_ = new quesail::ui::Button(QStringLiteral("循环发送"), QStringLiteral("commCyclicToggle"),
                                         quesail::ui::QuickActionIcon::Run, this);
    row->addWidget(cyclicBtn_);

    row->addWidget(new QLabel(QStringLiteral("模板"), this));
    templateCombo_ = new quesail::ui::Select(this);
    templateCombo_->setObjectName(QStringLiteral("commTemplateSelect"));
    templateCombo_->setMinimumWidth(140);
    row->addWidget(templateCombo_);

    saveTplBtn_ = new quesail::ui::Button(QStringLiteral("存为模板"), QStringLiteral("commTemplateSave"),
                                          quesail::ui::QuickActionIcon::Save, this);
    manageTplBtn_ = new quesail::ui::Button(QStringLiteral("管理模板"), QStringLiteral("commTemplateManage"),
                                            quesail::ui::QuickActionIcon::Edit, this);
    row->addWidget(saveTplBtn_);
    row->addWidget(manageTplBtn_);
    row->addStretch();

    cyclicTimer_ = new QTimer(this);
    cyclicTimer_->setInterval(intervalSpin_->value());

    reloadTemplateCombo();

    connect(hexCheck_, &QCheckBox::toggled, this, &CommHexToolbarWidget::hexModeChanged);
    connect(checksumCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        emit checksumChanged(checksumType());
    });
    connect(intervalSpin_, qOverload<int>(&QSpinBox::valueChanged), cyclicTimer_, qOverload<int>(&QTimer::setInterval));
    connect(cyclicBtn_, &QToolButton::clicked, this, &CommHexToolbarWidget::toggleCyclicSend);
    connect(cyclicTimer_, &QTimer::timeout, this, &CommHexToolbarWidget::cyclicSendTriggered);
    connect(templateCombo_, qOverload<int>(&QComboBox::activated), this, [this](int idx) {
        if (idx > 0 && (idx - 1) < templates_.size())
            emit templateSelected(templates_.at(idx - 1));
    });
    connect(saveTplBtn_, &QToolButton::clicked, this, &CommHexToolbarWidget::saveTemplateRequested);
    connect(manageTplBtn_, &QToolButton::clicked, this, &CommHexToolbarWidget::openTemplateManager);
}

bool CommHexToolbarWidget::isHexMode() const {
    return hexCheck_ && hexCheck_->isChecked();
}

void CommHexToolbarWidget::setHexMode(bool hex) {
    if (hexCheck_)
        hexCheck_->setChecked(hex);
}

quesail::CommChecksumType CommHexToolbarWidget::checksumType() const {
    return static_cast<quesail::CommChecksumType>(checksumCombo_ ? checksumCombo_->currentData().toInt() : 0);
}

void CommHexToolbarWidget::setChecksumType(quesail::CommChecksumType type) {
    if (!checksumCombo_)
        return;
    const int idx = checksumCombo_->findData(int(type));
    if (idx >= 0)
        checksumCombo_->setCurrentIndex(idx);
}

int CommHexToolbarWidget::cyclicIntervalMs() const {
    return intervalSpin_ ? intervalSpin_->value() : 1000;
}

bool CommHexToolbarWidget::isCyclicActive() const {
    return cyclicTimer_ && cyclicTimer_->isActive();
}

void CommHexToolbarWidget::stopCyclicSend() {
    if (cyclicTimer_)
        cyclicTimer_->stop();
    if (cyclicBtn_)
        cyclicBtn_->setText(QStringLiteral("循环发送"));
}

void CommHexToolbarWidget::toggleCyclicSend() {
    if (!cyclicTimer_)
        return;
    if (cyclicTimer_->isActive()) {
        stopCyclicSend();
    } else {
        cyclicTimer_->setInterval(intervalSpin_->value());
        cyclicTimer_->start();
        cyclicBtn_->setText(QStringLiteral("停止循环"));
    }
}

void CommHexToolbarWidget::setTemplates(const QVector<quesail::CommPacketTemplate> &templates) {
    templates_ = templates;
    reloadTemplateCombo();
}

void CommHexToolbarWidget::reloadTemplateCombo() {
    if (!templateCombo_)
        return;
    templateCombo_->clear();
    templateCombo_->addItem(QStringLiteral("选择模板"), -1);
    for (int i = 0; i < templates_.size(); ++i)
        templateCombo_->addItem(templates_.at(i).name, i);
}

void CommHexToolbarWidget::openTemplateManager() {
    TemplateManagerDialog dlg(templates_, this);
    if (dlg.exec() == QDialog::Accepted) {
        templates_ = dlg.templates();
        reloadTemplateCombo();
    }
}

// ---------------------------------------------------------------------------
// CommSerialPlotterWidget
// ---------------------------------------------------------------------------

class CommSerialPlotterWidget::CanvasWidget final : public QWidget {
public:
    explicit CanvasWidget(CommSerialPlotterWidget *owner) : QWidget(owner), owner_(owner) {
        setMinimumHeight(130);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const quesail::ThemeSpec spec = quesail::activeThemeSpec();
        const QColor bgColor(spec.editor.background);
        QColor gridColor(spec.colors.borderSubtle);
        gridColor.setAlphaF(0.65);
        const QColor textColor(spec.colors.textMuted);
        const QColor borderColor(spec.colors.border);

        const QRect r = rect();
        p.fillRect(r, bgColor);
        p.setPen(QPen(borderColor, 1));
        p.drawRect(r.adjusted(0, 0, -1, -1));

        const int padLeft = 52;
        const int padRight = 12;
        const int padTop = 18;
        const int padBottom = 18;
        const QRect plotRect = r.adjusted(padLeft, padTop, -padRight, -padBottom);
        if (plotRect.width() < 20 || plotRect.height() < 20)
            return;

        if (!owner_ || owner_->channels_.isEmpty()) {
            p.setPen(textColor);
            p.drawText(plotRect, Qt::AlignCenter,
                       quesail::trText(QStringLiteral("等待数值遥测数据（如 temp=25.4, hum=60.1 或 12.5, 24.0）")));
            return;
        }

        double minV = 0.0;
        double maxV = 0.0;
        bool hasAny = false;
        for (int c = 0; c < owner_->channels_.size(); ++c) {
            const auto &vals = owner_->channels_.at(c).values;
            for (int i = 0; i < vals.size(); ++i) {
                const double v = vals.at(i);
                if (!hasAny) {
                    minV = maxV = v;
                    hasAny = true;
                } else {
                    if (v < minV) minV = v;
                    if (v > maxV) maxV = v;
                }
            }
        }
        if (!hasAny)
            return;
        if (qFuzzyCompare(minV, maxV)) {
            minV -= 1.0;
            maxV += 1.0;
        } else {
            const double margin = (maxV - minV) * 0.1;
            minV -= margin;
            maxV += margin;
        }

        // Grid lines + Y labels
        p.setFont(quesail::ui::adjustedFont(font(), -2, 8));
        constexpr int kGridLines = 4;
        for (int i = 0; i <= kGridLines; ++i) {
            const qreal frac = qreal(i) / qreal(kGridLines);
            const int y = plotRect.top() + int(frac * plotRect.height());
            p.setPen(QPen(gridColor, 1, Qt::DashLine));
            p.drawLine(plotRect.left(), y, plotRect.right(), y);
            const double labelVal = maxV - frac * (maxV - minV);
            p.setPen(textColor);
            p.drawText(QRect(2, y - 8, padLeft - 6, 16), Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(labelVal, 'g', 4));
        }

        // Curves
        const double span = maxV - minV;
        for (int c = 0; c < owner_->channels_.size(); ++c) {
            const auto &ch = owner_->channels_.at(c);
            if (ch.values.size() < 2)
                continue;
            const QColor stroke = owner_->channelColor(c);
            QPainterPath path;
            const int n = ch.values.size();
            const qreal xStep = qreal(plotRect.width()) / qreal(qMax(1, n - 1));
            for (int i = 0; i < n; ++i) {
                const qreal x = plotRect.left() + i * xStep;
                const qreal norm = (ch.values.at(i) - minV) / span;
                const qreal y = plotRect.bottom() - norm * plotRect.height();
                if (i == 0)
                    path.moveTo(x, y);
                else
                    path.lineTo(x, y);
            }
            p.setPen(QPen(stroke, 1.8));
            p.drawPath(path);
        }

        // Inline legend
        int lx = plotRect.left();
        const int ly = 2;
        for (int c = 0; c < owner_->channels_.size(); ++c) {
            const auto &ch = owner_->channels_.at(c);
            const QColor col = owner_->channelColor(c);
            const QString txt = QStringLiteral("%1: %2").arg(ch.name, QString::number(ch.latest, 'g', 5));
            p.fillRect(lx, ly + 4, 8, 8, col);
            p.setPen(col);
            const int tw = p.fontMetrics().horizontalAdvance(txt);
            p.drawText(lx + 12, ly, tw + 2, 16, Qt::AlignLeft | Qt::AlignVCenter, txt);
            lx += tw + 22;
            if (lx > plotRect.right() - 60)
                break;
        }
    }

private:
    CommSerialPlotterWidget *owner_ = nullptr;
};

CommSerialPlotterWidget::CommSerialPlotterWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("commSerialPlotterWidget"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto *header = new QHBoxLayout();
    header->setSpacing(6);
    auto *title = new QLabel(QStringLiteral("实时波形绘图"), this);
    header->addWidget(title);
    summaryLabel_ = new QLabel(QStringLiteral("0 通道"), this);
    summaryLabel_->setProperty("i18nSkip", true);
    header->addWidget(summaryLabel_);
    header->addStretch();

    pauseBtn_ = new quesail::ui::Button(QStringLiteral("暂停"), QStringLiteral("commPlotPause"),
                                        quesail::ui::QuickActionIcon::Stop, this);
    clearBtn_ = new quesail::ui::Button(QStringLiteral("清空波形"), QStringLiteral("commPlotClear"),
                                        quesail::ui::QuickActionIcon::Erase, this);
    header->addWidget(pauseBtn_);
    header->addWidget(clearBtn_);
    root->addLayout(header);

    canvas_ = new CanvasWidget(this);
    root->addWidget(canvas_, 1);

    connect(pauseBtn_, &QToolButton::clicked, this, [this] { setPaused(!paused_); });
    connect(clearBtn_, &QToolButton::clicked, this, &CommSerialPlotterWidget::clear);

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void CommSerialPlotterWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    if (canvas_)
        canvas_->update();
    update();
}

void CommSerialPlotterWidget::paintEvent(QPaintEvent *event) {
    QWidget::paintEvent(event);
}

void CommSerialPlotterWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyTheme();
}

QColor CommSerialPlotterWidget::channelColor(int index) const {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const QStringList palette{
        spec.colors.accent,
        spec.colors.success,
        spec.colors.warning,
        spec.colors.danger,
        spec.editor.keyword,
        spec.editor.stringLiteral,
        spec.editor.functionName,
        spec.editor.number
    };
    const int safeIdx = (index >= 0 ? index : 0) % palette.size();
    return QColor(palette.at(safeIdx));
}

void CommSerialPlotterWidget::appendLine(const QString &line) {
    if (paused_)
        return;
    const auto samples = quesail::extractNumericChannels(line);
    if (samples.isEmpty())
        return;
    for (int i = 0; i < samples.size(); ++i)
        appendSample(samples.at(i).name, samples.at(i).value);
}

void CommSerialPlotterWidget::appendSample(const QString &channel, double value) {
    if (paused_ || !std::isfinite(value))
        return;
    const QString key = channel.trimmed().isEmpty() ? QStringLiteral("CH1") : channel.trimmed();
    auto it = channelIndex_.constFind(key);
    int idx = -1;
    if (it != channelIndex_.constEnd()) {
        idx = it.value();
    } else {
        if (channels_.size() >= kMaxChannels)
            return;
        ChannelBuffer buf;
        buf.name = key;
        idx = channels_.size();
        channels_.append(buf);
        channelIndex_.insert(key, idx);
    }
    ChannelBuffer &buf = channels_[idx];
    if (buf.values.size() >= kMaxSamplesPerChannel)
        buf.values.removeFirst();
    buf.values.append(value);
    buf.latest = value;

    summaryLabel_->setText(quesail::trText(QStringLiteral("%1 通道")).arg(channels_.size()));
    if (canvas_)
        canvas_->update();
}

void CommSerialPlotterWidget::clear() {
    channels_.clear();
    channelIndex_.clear();
    summaryLabel_->setText(QStringLiteral("0 通道"));
    if (canvas_)
        canvas_->update();
}

void CommSerialPlotterWidget::setPaused(bool paused) {
    paused_ = paused;
    if (pauseBtn_)
        pauseBtn_->setText(paused ? QStringLiteral("继续") : QStringLiteral("暂停"));
}

int CommSerialPlotterWidget::sampleCount(const QString &channel) const {
    auto it = channelIndex_.constFind(channel);
    if (it == channelIndex_.constEnd())
        return 0;
    return channels_.at(it.value()).values.size();
}

// ---------------------------------------------------------------------------
// CommTcpClientListWidget
// ---------------------------------------------------------------------------

CommTcpClientListWidget::CommTcpClientListWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("commTcpClientListWidget"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto *header = new QHBoxLayout();
    header->setSpacing(6);
    header->addWidget(new QLabel(QStringLiteral("已连接客户端"), this));
    countLabel_ = new QLabel(QStringLiteral("0"), this);
    countLabel_->setProperty("i18nSkip", true);
    header->addWidget(countLabel_);
    header->addStretch();

    broadcastCheck_ = new quesail::ui::CheckBox(QStringLiteral("广播发送"), this);
    broadcastCheck_->setObjectName(QStringLiteral("commTcpBroadcastCheck"));
    header->addWidget(broadcastCheck_);

    disconnectBtn_ = new quesail::ui::Button(QStringLiteral("断开选中"), QStringLiteral("commTcpDisconnectOne"),
                                             quesail::ui::QuickActionIcon::Stop, this);
    disconnectAllBtn_ = new quesail::ui::Button(QStringLiteral("全部断开"), QStringLiteral("commTcpDisconnectAll"),
                                                quesail::ui::QuickActionIcon::Erase, this);
    header->addWidget(disconnectBtn_);
    header->addWidget(disconnectAllBtn_);
    root->addLayout(header);

    table_ = new QTableWidget(0, 3, this);
    table_->setObjectName(QStringLiteral("commTcpClientTable"));
    table_->setHorizontalHeaderLabels(QStringList{QStringLiteral("客户端"), QStringLiteral("RX (B)"), QStringLiteral("TX (B)")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->setColumnWidth(0, 170);
    table_->setColumnWidth(1, 80);
    table_->setMaximumHeight(140);
    root->addWidget(table_);

    connect(broadcastCheck_, &QCheckBox::toggled, this, [this] { emitTarget(); });
    connect(table_, &QTableWidget::currentCellChanged, this, [this] { emitTarget(); });
    connect(disconnectBtn_, &QToolButton::clicked, this, [this] {
        const quintptr id = selectedClientId();
        if (id != 0)
            emit disconnectRequested(id);
    });
    connect(disconnectAllBtn_, &QToolButton::clicked, this, &CommTcpClientListWidget::disconnectAllRequested);
}

void CommTcpClientListWidget::addClient(quintptr clientId, const QString &endpoint) {
    ClientInfo info;
    info.id = clientId;
    info.endpoint = endpoint;
    clients_.append(info);
    rebuildTable();
    if (clients_.size() == 1)
        table_->selectRow(0);
    emitTarget();
}

void CommTcpClientListWidget::removeClient(quintptr clientId) {
    for (int i = 0; i < clients_.size(); ++i) {
        if (clients_.at(i).id == clientId) {
            clients_.removeAt(i);
            break;
        }
    }
    rebuildTable();
    emitTarget();
}

void CommTcpClientListWidget::recordBytes(quintptr clientId, qint64 rxDelta, qint64 txDelta) {
    for (int i = 0; i < clients_.size(); ++i) {
        if (clients_.at(i).id == clientId) {
            clients_[i].rxBytes += rxDelta;
            clients_[i].txBytes += txDelta;
            if (table_->rowCount() > i) {
                if (auto *rxItem = table_->item(i, 1))
                    rxItem->setText(QString::number(clients_[i].rxBytes));
                if (auto *txItem = table_->item(i, 2))
                    txItem->setText(QString::number(clients_[i].txBytes));
            }
            break;
        }
    }
}

void CommTcpClientListWidget::clearClients() {
    clients_.clear();
    rebuildTable();
    emitTarget();
}

quintptr CommTcpClientListWidget::selectedClientId() const {
    const int row = table_ ? table_->currentRow() : -1;
    if (row >= 0 && row < clients_.size())
        return clients_.at(row).id;
    return 0;
}

bool CommTcpClientListWidget::isBroadcastMode() const {
    return broadcastCheck_ && broadcastCheck_->isChecked();
}

void CommTcpClientListWidget::rebuildTable() {
    const quintptr prevId = selectedClientId();
    table_->setRowCount(clients_.size());
    int restoreRow = -1;
    for (int i = 0; i < clients_.size(); ++i) {
        const auto &c = clients_.at(i);
        table_->setItem(i, 0, new QTableWidgetItem(c.endpoint));
        table_->setItem(i, 1, new QTableWidgetItem(QString::number(c.rxBytes)));
        table_->setItem(i, 2, new QTableWidgetItem(QString::number(c.txBytes)));
        if (c.id == prevId)
            restoreRow = i;
    }
    if (restoreRow >= 0)
        table_->selectRow(restoreRow);
    countLabel_->setText(QString::number(clients_.size()));
}

void CommTcpClientListWidget::emitTarget() {
    emit targetChanged(selectedClientId(), isBroadcastMode());
}
