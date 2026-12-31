// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "wire_proxy_pane.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QVBoxLayout>

namespace {

QString formatByteCount(qint64 bytes) {
    if (bytes < 1024)
        return quesail::trText(QStringLiteral("%1 B")).arg(bytes);
    const double kb = static_cast<double>(bytes) / 1024.0;
    if (kb < 1024.0)
        return quesail::trText(QStringLiteral("%1 KB")).arg(QString::number(kb, 'f', 1));
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return quesail::trText(QStringLiteral("%1 MB")).arg(QString::number(mb, 'f', 2));
    const double gb = mb / 1024.0;
    return quesail::trText(QStringLiteral("%1 GB")).arg(QString::number(gb, 'f', 2));
}

QString singleLinePreview(const QString &text, int maxChars = 160) {
    QString out;
    out.reserve(qMin(text.size(), maxChars + 1));
    bool prevSpace = false;
    for (int i = 0; i < text.size() && out.size() < maxChars; ++i) {
        const QChar c = text.at(i);
        if (c.isSpace()) {
            if (!prevSpace && !out.isEmpty()) {
                out.append(QLatin1Char(' '));
                prevSpace = true;
            }
        } else {
            out.append(c);
            prevSpace = false;
        }
    }
    if (text.size() > maxChars)
        out.append(QStringLiteral("…"));
    return out;
}

QString formatTimestampShort(qint64 epochMs) {
    return QDateTime::fromMSecsSinceEpoch(epochMs).toString(QStringLiteral("HH:mm:ss.zzz"));
}

QFont makeMonoFont() {
    QFont font(QStringLiteral("Menlo"));
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    return font;
}

} // namespace

// ---------------------------------------------------------------------------
// EventTableModel
// ---------------------------------------------------------------------------

class WireProxyPane::EventTableModel final : public QAbstractTableModel {
public:
    enum Column {
        ColTime = 0,
        ColSession,
        ColProtocol,
        ColCommand,
        ColDuration,
        ColFlags,
        ColSql,
        ColCount
    };

    explicit EventTableModel(const QVector<quesail::WireCaptureEvent> *events,
                             const QVector<int> *filtered, QObject *parent = nullptr)
        : QAbstractTableModel(parent), events_(events), filtered_(filtered) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid() || !filtered_)
            return 0;
        return filtered_->size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        if (parent.isValid())
            return 0;
        return ColCount;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case ColTime: return quesail::trText(QStringLiteral("时间"));
        case ColSession: return quesail::trText(QStringLiteral("会话"));
        case ColProtocol: return quesail::trText(QStringLiteral("协议"));
        case ColCommand: return quesail::trText(QStringLiteral("命令"));
        case ColDuration: return quesail::trText(QStringLiteral("耗时 (ms)"));
        case ColFlags: return quesail::trText(QStringLiteral("标记"));
        case ColSql: return quesail::trText(QStringLiteral("SQL / 命令摘要"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || !events_ || !filtered_)
            return {};
        const int row = index.row();
        if (row < 0 || row >= filtered_->size())
            return {};
        const int srcIdx = filtered_->at(row);
        if (srcIdx < 0 || srcIdx >= events_->size())
            return {};
        const quesail::WireCaptureEvent &ev = events_->at(srcIdx);

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case ColTime: return formatTimestampShort(ev.timestampMs);
            case ColSession: return QStringLiteral("#%1").arg(ev.sessionId);
            case ColProtocol: return quesail::wireProtocolName(ev.protocol);
            case ColCommand: return ev.command;
            case ColDuration: return QString::number(ev.durationMs, 'f', 2);
            case ColFlags: {
                QStringList flags;
                if (ev.isError)
                    flags.append(quesail::trText(QStringLiteral("报错")));
                if (ev.isSlow)
                    flags.append(quesail::trText(QStringLiteral("慢查询")));
                if (ev.isNPlusOne)
                    flags.append(quesail::trText(QStringLiteral("N+1(%1)")).arg(ev.nPlusOneCount));
                return flags.join(QStringLiteral(" / "));
            }
            case ColSql: return singleLinePreview(ev.sqlText);
            default: return {};
            }
        }
        if (role == Qt::TextAlignmentRole && index.column() == ColDuration)
            return QVariant(int(Qt::AlignRight | Qt::AlignVCenter));
        if (role == Qt::ForegroundRole) {
            const quesail::ThemeSpec spec = quesail::activeThemeSpec();
            if (ev.isError)
                return QColor(spec.colors.danger);
            if (ev.isSlow && index.column() == ColDuration)
                return QColor(spec.colors.warning);
            if (ev.isNPlusOne && index.column() == ColFlags)
                return QColor(spec.colors.accent);
        }
        if (role == Qt::ToolTipRole && index.column() == ColSql)
            return ev.sqlText.left(1024);
        return {};
    }

    void resetModel() {
        beginResetModel();
        endResetModel();
    }

    void notifyThemeChanged() {
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, ColCount - 1), {Qt::ForegroundRole});
    }

private:
    const QVector<quesail::WireCaptureEvent> *events_ = nullptr;
    const QVector<int> *filtered_ = nullptr;
};

// ---------------------------------------------------------------------------
// HotspotTableModel
// ---------------------------------------------------------------------------

class WireProxyPane::HotspotTableModel final : public QAbstractTableModel {
public:
    enum Column {
        ColFingerprint = 0,
        ColCountCol,
        ColAvgMs,
        ColMaxMs,
        ColSample,
        ColTotal
    };

    explicit HotspotTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : items_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : ColTotal;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case ColFingerprint: return quesail::trText(QStringLiteral("SQL 指纹"));
        case ColCountCol: return quesail::trText(QStringLiteral("次数"));
        case ColAvgMs: return quesail::trText(QStringLiteral("平均 (ms)"));
        case ColMaxMs: return quesail::trText(QStringLiteral("最大 (ms)"));
        case ColSample: return quesail::trText(QStringLiteral("示例 SQL"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= items_.size())
            return {};
        const quesail::WireNPlusOneHotspot &h = items_.at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case ColFingerprint: return singleLinePreview(h.fingerprint, 180);
            case ColCountCol: return h.count;
            case ColAvgMs: return QString::number(h.avgMs, 'f', 2);
            case ColMaxMs: return QString::number(h.maxMs, 'f', 2);
            case ColSample: return singleLinePreview(h.sampleSql, 140);
            default: return {};
            }
        }
        if (role == Qt::TextAlignmentRole &&
            (index.column() == ColCountCol || index.column() == ColAvgMs || index.column() == ColMaxMs)) {
            return QVariant(int(Qt::AlignRight | Qt::AlignVCenter));
        }
        if (role == Qt::ForegroundRole && index.column() == ColCountCol && h.count >= 5) {
            return QColor(quesail::activeThemeSpec().colors.warning);
        }
        if (role == Qt::ToolTipRole && (index.column() == ColFingerprint || index.column() == ColSample))
            return index.column() == ColFingerprint ? h.fingerprint : h.sampleSql;
        return {};
    }

    void setItems(const QVector<quesail::WireNPlusOneHotspot> &items) {
        beginResetModel();
        items_ = items;
        endResetModel();
    }

    void notifyThemeChanged() {
        if (!items_.isEmpty())
            emit dataChanged(index(0, 0), index(items_.size() - 1, ColTotal - 1), {Qt::ForegroundRole});
    }

private:
    QVector<quesail::WireNPlusOneHotspot> items_;
};

// ---------------------------------------------------------------------------
// WireProxyPane
// ---------------------------------------------------------------------------

WireProxyPane::WireProxyPane(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("wireProxyPane"));
    proxy_ = new quesail::LocalWireProxyServer(this);
    eventModel_ = new EventTableModel(&allEvents_, &filteredIndexes_, this);
    hotspotModel_ = new HotspotTableModel(this);

    buildUi();
    wireSignals();
    refreshTheme();

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
}

WireProxyPane::~WireProxyPane() {
    if (proxy_)
        proxy_->stop();
}

QString WireProxyPane::tabTitle() const {
    return quesail::trText(QStringLiteral("抓包代理"));
}

void WireProxyPane::stopProxy() {
    if (proxy_)
        proxy_->stop();
}

void WireProxyPane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    // 1. Top configuration bar
    auto *configCard = new QFrame(this);
    configCard->setObjectName(QStringLiteral("wireProxyConfigCard"));
    auto *configLayout = new QHBoxLayout(configCard);
    configLayout->setContentsMargins(10, 8, 10, 8);
    configLayout->setSpacing(6);

    configLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("上游主机")), configCard));
    upstreamHostInput_ = new quesail::ui::TextInput(configCard);
    upstreamHostInput_->setObjectName(QStringLiteral("wireProxyUpstreamHost"));
    upstreamHostInput_->setText(QStringLiteral("127.0.0.1"));
    upstreamHostInput_->setMinimumWidth(120);
    upstreamHostInput_->setMaximumWidth(200);
    configLayout->addWidget(upstreamHostInput_);

    configLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("端口")), configCard));
    upstreamPortSpin_ = new QSpinBox(configCard);
    upstreamPortSpin_->setObjectName(QStringLiteral("wireProxyUpstreamPort"));
    upstreamPortSpin_->setRange(1, 65535);
    upstreamPortSpin_->setValue(3306);
    configLayout->addWidget(upstreamPortSpin_);

    configLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("协议")), configCard));
    protocolSelect_ = new quesail::ui::Select(configCard);
    protocolSelect_->setObjectName(QStringLiteral("wireProxyProtocol"));
    protocolSelect_->addItem(quesail::trText(QStringLiteral("自动识别")), static_cast<int>(quesail::WireProtocolKind::Auto));
    protocolSelect_->addItem(QStringLiteral("MySQL"), static_cast<int>(quesail::WireProtocolKind::MySql));
    protocolSelect_->addItem(QStringLiteral("PostgreSQL"), static_cast<int>(quesail::WireProtocolKind::PostgreSql));
    protocolSelect_->addItem(QStringLiteral("SQL Server (TDS)"), static_cast<int>(quesail::WireProtocolKind::SqlServerTds));
    protocolSelect_->addItem(QStringLiteral("HTTP SQL"), static_cast<int>(quesail::WireProtocolKind::HttpSql));
    protocolSelect_->addItem(QStringLiteral("Redis (RESP)"), static_cast<int>(quesail::WireProtocolKind::RedisResp));
    protocolSelect_->addItem(QStringLiteral("Generic TCP"), static_cast<int>(quesail::WireProtocolKind::GenericTcp));
    configLayout->addWidget(protocolSelect_);

    configLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("本地端口")), configCard));
    localPortSpin_ = new QSpinBox(configCard);
    localPortSpin_->setObjectName(QStringLiteral("wireProxyLocalPort"));
    localPortSpin_->setRange(0, 65535);
    localPortSpin_->setValue(13306);
    configLayout->addWidget(localPortSpin_);

    upstreamTlsCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("上游 TLS")), configCard);
    upstreamTlsCheck_->setObjectName(QStringLiteral("wireProxyUpstreamTls"));
    configLayout->addWidget(upstreamTlsCheck_);

    configLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("慢查询阈值")), configCard));
    slowThresholdSpin_ = new QSpinBox(configCard);
    slowThresholdSpin_->setObjectName(QStringLiteral("wireProxySlowThreshold"));
    slowThresholdSpin_->setRange(0, 600000);
    slowThresholdSpin_->setSingleStep(50);
    slowThresholdSpin_->setValue(200);
    slowThresholdSpin_->setSuffix(quesail::trText(QStringLiteral(" ms")));
    configLayout->addWidget(slowThresholdSpin_);

    configLayout->addStretch();

    toggleButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("启动代理")),
                                            QStringLiteral("wireProxyToggle"),
                                            quesail::ui::QuickActionIcon::Run, configCard);
    toggleButton_->setProperty("primary", true);
    copyAddrButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制本地地址")),
                                              QStringLiteral("wireProxyCopyAddr"),
                                              quesail::ui::QuickActionIcon::Copy, configCard);
    clearButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("清空")),
                                           QStringLiteral("wireProxyClear"),
                                           quesail::ui::QuickActionIcon::Erase, configCard);
    configLayout->addWidget(toggleButton_);
    configLayout->addWidget(copyAddrButton_);
    configLayout->addWidget(clearButton_);
    root->addWidget(configCard);

    // 2. Stats strip
    auto *statsFrame = new QFrame(this);
    statsFrame->setObjectName(QStringLiteral("wireProxyStatsStrip"));
    auto *statsLayout = new QHBoxLayout(statsFrame);
    statsLayout->setContentsMargins(10, 4, 10, 4);
    statsLayout->setSpacing(14);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("未运行")), statsFrame);
    sessionsLabel_ = new QLabel(quesail::trText(QStringLiteral("活跃会话: 0")), statsFrame);
    capturedLabel_ = new QLabel(quesail::trText(QStringLiteral("已捕获: 0")), statsFrame);
    slowLabel_ = new QLabel(quesail::trText(QStringLiteral("慢查询: 0")), statsFrame);
    errorLabel_ = new QLabel(quesail::trText(QStringLiteral("报错: 0")), statsFrame);
    nPlusOneLabel_ = new QLabel(quesail::trText(QStringLiteral("N+1: 0")), statsFrame);
    trafficLabel_ = new QLabel(quesail::trText(QStringLiteral("流量: ↑ 0 B / ↓ 0 B")), statsFrame);

    statsLayout->addWidget(statusLabel_);
    statsLayout->addWidget(sessionsLabel_);
    statsLayout->addWidget(capturedLabel_);
    statsLayout->addWidget(slowLabel_);
    statsLayout->addWidget(errorLabel_);
    statsLayout->addWidget(nPlusOneLabel_);
    statsLayout->addWidget(trafficLabel_);
    statsLayout->addStretch();
    root->addWidget(statsFrame);

    // 3. Filter bar
    auto *filterBar = new QWidget(this);
    auto *filterLayout = new QHBoxLayout(filterBar);
    filterLayout->setContentsMargins(2, 2, 2, 2);
    filterLayout->setSpacing(8);

    filterInput_ = new quesail::ui::TextInput(filterBar);
    filterInput_->setObjectName(QStringLiteral("wireProxyFilter"));
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("按 SQL、命令或报错关键字过滤")));
    filterLayout->addWidget(filterInput_, 1);

    onlySlowCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("仅慢查询")), filterBar);
    onlyErrorCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("仅报错")), filterBar);
    onlyNPlusOneCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("仅 N+1")), filterBar);
    filterLayout->addWidget(onlySlowCheck_);
    filterLayout->addWidget(onlyErrorCheck_);
    filterLayout->addWidget(onlyNPlusOneCheck_);
    root->addWidget(filterBar);

    // 4. Splitter with capture table and bottom detail tabs
    auto *splitter = new QSplitter(Qt::Vertical, this);

    eventTable_ = new QTableView(splitter);
    eventTable_->setObjectName(QStringLiteral("wireProxyEventTable"));
    eventTable_->setModel(eventModel_);
    eventTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    eventTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    eventTable_->setAlternatingRowColors(true);
    eventTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    eventTable_->verticalHeader()->setVisible(false);
    eventTable_->horizontalHeader()->setStretchLastSection(true);
    eventTable_->setColumnWidth(EventTableModel::ColTime, 96);
    eventTable_->setColumnWidth(EventTableModel::ColSession, 64);
    eventTable_->setColumnWidth(EventTableModel::ColProtocol, 118);
    eventTable_->setColumnWidth(EventTableModel::ColCommand, 132);
    eventTable_->setColumnWidth(EventTableModel::ColDuration, 86);
    eventTable_->setColumnWidth(EventTableModel::ColFlags, 128);
    splitter->addWidget(eventTable_);

    detailTabs_ = new QTabWidget(splitter);
    detailTabs_->setObjectName(QStringLiteral("wireProxyDetailTabs"));

    // Tab 1: 语句详情
    auto *detailPage = new QWidget(detailTabs_);
    auto *detailLayout = new QVBoxLayout(detailPage);
    detailLayout->setContentsMargins(6, 6, 6, 6);
    detailLayout->setSpacing(6);

    auto *detailToolbar = new QHBoxLayout();
    detailToolbar->setSpacing(6);
    copySqlButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 SQL")),
                                             QStringLiteral("wireProxyCopySql"),
                                             quesail::ui::QuickActionIcon::Copy, detailPage);
    sendEditorButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("发送到查询编辑器")),
                                                QStringLiteral("wireProxySendToEditor"),
                                                quesail::ui::QuickActionIcon::NewQuery, detailPage);
    detailToolbar->addWidget(copySqlButton_);
    detailToolbar->addWidget(sendEditorButton_);
    detailToolbar->addStretch();
    detailLayout->addLayout(detailToolbar);

    sqlDetailView_ = new QPlainTextEdit(detailPage);
    sqlDetailView_->setObjectName(QStringLiteral("wireProxySqlDetail"));
    sqlDetailView_->setReadOnly(true);
    sqlDetailView_->setFont(makeMonoFont());
    sqlDetailView_->setProperty("i18nSkip", true);
    detailLayout->addWidget(sqlDetailView_, 1);
    detailTabs_->addTab(detailPage, quesail::trText(QStringLiteral("语句详情")));

    // Tab 2: N+1 热点聚合
    hotspotTable_ = new QTableView(detailTabs_);
    hotspotTable_->setObjectName(QStringLiteral("wireProxyHotspotTable"));
    hotspotTable_->setModel(hotspotModel_);
    hotspotTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    hotspotTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    hotspotTable_->setAlternatingRowColors(true);
    hotspotTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    hotspotTable_->verticalHeader()->setVisible(false);
    hotspotTable_->horizontalHeader()->setStretchLastSection(true);
    hotspotTable_->setColumnWidth(HotspotTableModel::ColFingerprint, 360);
    hotspotTable_->setColumnWidth(HotspotTableModel::ColCountCol, 72);
    hotspotTable_->setColumnWidth(HotspotTableModel::ColAvgMs, 88);
    hotspotTable_->setColumnWidth(HotspotTableModel::ColMaxMs, 88);
    detailTabs_->addTab(hotspotTable_, quesail::trText(QStringLiteral("N+1 热点聚合")));

    splitter->addWidget(detailTabs_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);
}

void WireProxyPane::wireSignals() {
    connect(toggleButton_, &QToolButton::clicked, this, [this] { toggleProxy(); });
    connect(copyAddrButton_, &QToolButton::clicked, this, [this] { copyLocalAddress(); });
    connect(clearButton_, &QToolButton::clicked, this, [this] { clearAll(); });
    connect(copySqlButton_, &QToolButton::clicked, this, [this] { copySelectedSql(); });
    connect(sendEditorButton_, &QToolButton::clicked, this, [this] { sendSelectedSqlToEditor(); });

    connect(slowThresholdSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int ms) { proxy_->updateSlowThreshold(ms); });

    connect(filterInput_, &QLineEdit::textChanged, this, [this] { applyFilters(); });
    connect(onlySlowCheck_, &QCheckBox::toggled, this, [this] { applyFilters(); });
    connect(onlyErrorCheck_, &QCheckBox::toggled, this, [this] { applyFilters(); });
    connect(onlyNPlusOneCheck_, &QCheckBox::toggled, this, [this] { applyFilters(); });

    if (eventTable_->selectionModel()) {
        connect(eventTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
                [this](const QModelIndex &, const QModelIndex &) { updateDetailPanel(); });
    }

    connect(proxy_, &quesail::LocalWireProxyServer::statusChanged, this,
            [this](bool running, quint16 port, const QString &error) {
                running_ = running;
                boundPort_ = port;
                if (running) {
                    toggleButton_->setText(quesail::trText(QStringLiteral("停止代理")));
                    quesail::ui::setButtonIcon(toggleButton_, quesail::ui::QuickActionIcon::Stop);
                    statusLabel_->setText(
                        quesail::trText(QStringLiteral("运行中: 127.0.0.1:%1")).arg(port));
                } else {
                    toggleButton_->setText(quesail::trText(QStringLiteral("启动代理")));
                    quesail::ui::setButtonIcon(toggleButton_, quesail::ui::QuickActionIcon::Run);
                    if (!error.isEmpty())
                        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("启动失败: %1")).arg(error), quesail::ui::StatusTone::Error);
                    else
                        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("已停止")), quesail::ui::StatusTone::Normal);
                }
                refreshTheme();
            });

    connect(proxy_, &quesail::LocalWireProxyServer::eventsBatch, this,
            [this](const QVector<quesail::WireCaptureEvent> &events) {
                if (events.isEmpty())
                    return;
                for (int i = 0; i < events.size(); ++i) {
                    if (allEvents_.size() >= maxEvents_)
                        allEvents_.removeFirst();
                    allEvents_.append(events.at(i));
                }
                applyFilters();
                refreshHotspots();
            });

    connect(proxy_, &quesail::LocalWireProxyServer::statsUpdated, this,
            [this](const quesail::WireProxyStats &stats) { updateStatsStrip(stats); });
}

void WireProxyPane::toggleProxy() {
    if (running_) {
        proxy_->stop();
        return;
    }
    quesail::WireProxyConfig cfg;
    cfg.listenHost = QStringLiteral("127.0.0.1");
    cfg.listenPort = static_cast<quint16>(localPortSpin_->value());
    cfg.upstreamHost = upstreamHostInput_->text().trimmed();
    if (cfg.upstreamHost.isEmpty())
        cfg.upstreamHost = QStringLiteral("127.0.0.1");
    cfg.upstreamPort = static_cast<quint16>(upstreamPortSpin_->value());
    cfg.protocol = selectedProtocol();
    cfg.upstreamTls = upstreamTlsCheck_->isChecked();
    cfg.slowThresholdMs = slowThresholdSpin_->value();
    cfg.maxEvents = maxEvents_;
    proxy_->start(cfg);
}

void WireProxyPane::copyLocalAddress() {
    const quint16 port = boundPort_ > 0 ? boundPort_ : static_cast<quint16>(localPortSpin_->value());
    if (QClipboard *cb = QApplication::clipboard())
        cb->setText(QStringLiteral("127.0.0.1:%1").arg(port));
}

void WireProxyPane::copySelectedSql() {
    const quesail::WireCaptureEvent *ev = selectedEvent();
    if (!ev)
        return;
    if (QClipboard *cb = QApplication::clipboard())
        cb->setText(ev->sqlText);
}

void WireProxyPane::sendSelectedSqlToEditor() {
    const quesail::WireCaptureEvent *ev = selectedEvent();
    if (!ev || ev->sqlText.trimmed().isEmpty())
        return;
    emit openSqlInEditor(ev->sqlText, ev->protocol);
}

void WireProxyPane::clearAll() {
    allEvents_.clear();
    filteredIndexes_.clear();
    eventModel_->resetModel();
    hotspotModel_->setItems({});
    sqlDetailView_->clear();
    proxy_->clear();
}

void WireProxyPane::applyFilters() {
    const QString keyword = filterInput_->text().trimmed().toLower();
    const bool onlySlow = onlySlowCheck_->isChecked();
    const bool onlyError = onlyErrorCheck_->isChecked();
    const bool onlyNPlusOne = onlyNPlusOneCheck_->isChecked();

    filteredIndexes_.clear();
    filteredIndexes_.reserve(allEvents_.size());
    for (int i = 0; i < allEvents_.size(); ++i) {
        const quesail::WireCaptureEvent &ev = allEvents_.at(i);
        if (onlySlow && !ev.isSlow)
            continue;
        if (onlyError && !ev.isError)
            continue;
        if (onlyNPlusOne && !ev.isNPlusOne)
            continue;
        if (!keyword.isEmpty()) {
            const bool match = ev.sqlText.toLower().contains(keyword) ||
                               ev.command.toLower().contains(keyword) ||
                               ev.errorMessage.toLower().contains(keyword) ||
                               ev.paramsSummary.toLower().contains(keyword);
            if (!match)
                continue;
        }
        filteredIndexes_.append(i);
    }
    eventModel_->resetModel();
    updateDetailPanel();
}

void WireProxyPane::updateStatsStrip(const quesail::WireProxyStats &stats) {
    sessionsLabel_->setText(quesail::trText(QStringLiteral("活跃会话: %1")).arg(stats.activeSessions));
    capturedLabel_->setText(quesail::trText(QStringLiteral("已捕获: %1")).arg(stats.capturedCount));
    slowLabel_->setText(quesail::trText(QStringLiteral("慢查询: %1")).arg(stats.slowCount));
    errorLabel_->setText(quesail::trText(QStringLiteral("报错: %1")).arg(stats.errorCount));
    nPlusOneLabel_->setText(quesail::trText(QStringLiteral("N+1: %1")).arg(stats.nPlusOneCount));
    trafficLabel_->setText(quesail::trText(QStringLiteral("流量: ↑ %1 / ↓ %2"))
                               .arg(formatByteCount(stats.bytesUp), formatByteCount(stats.bytesDown)));
}

void WireProxyPane::updateDetailPanel() {
    const quesail::WireCaptureEvent *ev = selectedEvent();
    if (!ev) {
        sqlDetailView_->clear();
        return;
    }
    QString detail = ev->sqlText;
    if (!ev->paramsSummary.isEmpty()) {
        detail += QStringLiteral("\n\n-- ") + quesail::trText(QStringLiteral("参数 / 附加信息")) +
                  QStringLiteral(":\n") + ev->paramsSummary;
    }
    if (ev->isError && !ev->errorMessage.isEmpty()) {
        detail += QStringLiteral("\n\n-- ") + quesail::trText(QStringLiteral("错误信息")) +
                  QStringLiteral(":\n") + ev->errorMessage;
    }
    sqlDetailView_->setPlainText(detail);
}

void WireProxyPane::refreshHotspots() {
    hotspotModel_->setItems(proxy_->hotspots());
}

quesail::WireProtocolKind WireProxyPane::selectedProtocol() const {
    return static_cast<quesail::WireProtocolKind>(protocolSelect_->currentData().toInt());
}

const quesail::WireCaptureEvent *WireProxyPane::selectedEvent() const {
    if (!eventTable_ || !eventTable_->selectionModel())
        return nullptr;
    const QModelIndex cur = eventTable_->selectionModel()->currentIndex();
    if (!cur.isValid() || cur.row() < 0 || cur.row() >= filteredIndexes_.size())
        return nullptr;
    const int srcIdx = filteredIndexes_.at(cur.row());
    if (srcIdx < 0 || srcIdx >= allEvents_.size())
        return nullptr;
    return &allEvents_.at(srcIdx);
}

void WireProxyPane::refreshTheme() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const quesail::ui::ThemeMode mode = spec.isDark ? quesail::ui::ThemeMode::Dark : quesail::ui::ThemeMode::Light;
    if (auto *configCard = findChild<QFrame *>(QStringLiteral("wireProxyConfigCard")))
        quesail::ui::styleCardPanel(configCard, mode);
    if (auto *statsStrip = findChild<QFrame *>(QStringLiteral("wireProxyStatsStrip")))
        quesail::ui::styleCardPanel(statsStrip, mode);

    QPalette statusPal = statusLabel_->palette();
    statusPal.setColor(QPalette::WindowText, QColor(running_ ? spec.colors.success : spec.colors.textMuted));
    statusLabel_->setPalette(statusPal);

    if (sqlDetailView_) {
        QPalette editorPal = sqlDetailView_->palette();
        editorPal.setColor(QPalette::Base, QColor(spec.editor.background));
        editorPal.setColor(QPalette::Text, QColor(spec.editor.foreground));
        sqlDetailView_->setPalette(editorPal);
    }

    if (eventModel_)
        eventModel_->notifyThemeChanged();
    if (hotspotModel_)
        hotspotModel_->notifyThemeChanged();
}
