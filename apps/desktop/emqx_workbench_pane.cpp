// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "emqx_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr int kRawJsonRole = Qt::UserRole + 1;
constexpr int kStateRole = Qt::UserRole + 2;

enum EmqxTabIndex {
    kTabClients = 0,
    kTabSubs = 1,
    kTabRules = 2,
    kTabBridges = 3,
    kTabNodes = 4
};

void autoFitBoundedColumns(QTableWidget *table) {
    if (!table || table->columnCount() <= 0) {
        return;
    }
    const QFontMetrics fm(table->font());
    const int sampleRows = std::min(table->rowCount(), 80);
    for (int col = 0; col < table->columnCount(); ++col) {
        int width = 80;
        if (const QTableWidgetItem *hdr = table->horizontalHeaderItem(col)) {
            width = std::max(width, fm.horizontalAdvance(hdr->text()) + 28);
        }
        for (int row = 0; row < sampleRows; ++row) {
            if (const QTableWidgetItem *item = table->item(row, col)) {
                width = std::max(width, fm.horizontalAdvance(item->text()) + 24);
            }
        }
        table->setColumnWidth(col, std::clamp(width, 72, 320));
    }
}

QFont monospaceDetailFont(QWidget *widget) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    QFont mono = fdb.systemFont(QFontDatabase::FixedFont);
#endif
    mono.setStyleHint(QFont::Monospace);
    const qreal baseSize = widget ? qreal(widget->font().pointSizeF()) : qreal(mono.pointSizeF());
    if (baseSize > 0.0) {
        mono.setPointSizeF(baseSize);
    }
    return adjustedFont(mono, 0.0);
}

void configureTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setWordWrap(false);
    table->setProperty("i18nSkip", true);
}

QColor statusForegroundColor(const QString &state, const quesail::ThemeColorTokens &c) {
    const QString lower = state.trimmed().toLower();
    if (lower == QLatin1String("true") ||
        lower == QLatin1String("connected") ||
        lower == QLatin1String("running") ||
        lower == QLatin1String("enabled") ||
        lower == QLatin1String("online")) {
        const QColor ok(c.success);
        return ok.isValid() ? ok : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("false") ||
        lower == QLatin1String("disconnected") ||
        lower == QLatin1String("disabled") ||
        lower == QLatin1String("stopped") ||
        lower == QLatin1String("offline")) {
        const QColor warn(c.warning);
        return warn.isValid() ? warn : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("error") || lower == QLatin1String("inconsistent")) {
        const QColor err(c.danger);
        return err.isValid() ? err : QColor(c.textPrimary);
    }
    const QColor sec(c.textSecondary);
    return sec.isValid() ? sec : QColor(c.textPrimary);
}

void applyStatusTint(QTableWidget *table, int statusColumn, const quesail::ThemeColorTokens &c) {
    if (!table) {
        return;
    }
    const int rows = table->rowCount();
    for (int r = 0; r < rows; ++r) {
        QTableWidgetItem *item = table->item(r, statusColumn);
        if (!item) {
            continue;
        }
        const QString raw = item->data(kStateRole).toString();
        const QColor fg = statusForegroundColor(raw.isEmpty() ? item->text() : raw, c);
        if (fg.isValid()) {
            item->setForeground(fg);
        }
    }
}

bool containsNeedle(const QString &needle, const QStringList &fields) {
    if (needle.isEmpty()) {
        return true;
    }
    for (int i = 0; i < int(fields.size()); ++i) {
        if (fields.at(i).contains(needle, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QTableWidgetItem *makeTextItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(text);
    return item;
}

QTableWidgetItem *makeStatusItem(const QString &displayText,
                                 const QString &rawState,
                                 const quesail::ThemeColorTokens &c) {
    auto *item = makeTextItem(displayText);
    item->setData(kStateRole, rawState);
    const QColor fg = statusForegroundColor(rawState, c);
    if (fg.isValid()) {
        item->setForeground(fg);
    }
    return item;
}

QString formatTabCount(quesail::EmqxResourceKind kind, int visibleCount, int totalCount) {
    const QString label = quesail::emqxResourceDisplayName(kind);
    if (totalCount <= 0) {
        return label;
    }
    if (visibleCount != totalCount) {
        return QStringLiteral("%1 (%2/%3)")
            .arg(label, QString::number(visibleCount), QString::number(totalCount));
    }
    return QStringLiteral("%1 (%2)").arg(label, QString::number(totalCount));
}

QString boolDisplay(bool value) {
    return value ? quesail::trText(QStringLiteral("是")) : quesail::trText(QStringLiteral("否"));
}

QString connectedDisplay(bool value) {
    return value ? quesail::trText(QStringLiteral("在线")) : quesail::trText(QStringLiteral("离线"));
}

QString enabledDisplay(bool value) {
    return value ? quesail::trText(QStringLiteral("启用")) : quesail::trText(QStringLiteral("停用"));
}

} // namespace

EmqxWorkbenchPane::EmqxWorkbenchPane(const quesail::ConnectionProfile &profile,
                                     QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    bindThemeRefresh(this, [this]() { applyThemeVisuals(); });
    applyThemeVisuals();
    updateActionButtons();
}

EmqxWorkbenchPane::~EmqxWorkbenchPane() = default;

void EmqxWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    engineBadge_ = makeBadgeLabel(QStringLiteral("EMQX v5"), QStringLiteral("default"), this);
    engineBadge_->setObjectName(QStringLiteral("emqxEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(engineBadge_->font(), -1.0));
    topBar->addWidget(engineBadge_);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("emqxFilterInput"));
    filterInput_->setClearButtonEnabled(true);
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索客户端、主题、规则、桥接或节点")));
    topBar->addWidget(filterInput_, 1);

    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("emqxRefreshBtn"));
    topBar->addWidget(refreshBtn_);

    kickBtn_ = new PushButton(quesail::trText(QStringLiteral("踢下线")), this);
    kickBtn_->setObjectName(QStringLiteral("emqxKickBtn"));
    topBar->addWidget(kickBtn_);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("emqxStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    auto *mainSplit = new QSplitter(Qt::Vertical, this);
    mainSplit->setChildrenCollapsible(false);

    tabs_ = new QTabWidget(mainSplit);
    tabs_->setObjectName(QStringLiteral("emqxTabs"));

    clientsTable_ = new QTableWidget(0, 8, tabs_);
    clientsTable_->setObjectName(QStringLiteral("emqxClientsTable"));
    clientsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("客户端 ID")),
        quesail::trText(QStringLiteral("用户名")),
        quesail::trText(QStringLiteral("IP 地址")),
        quesail::trText(QStringLiteral("连接状态")),
        quesail::trText(QStringLiteral("心跳(s)")),
        quesail::trText(QStringLiteral("协议版本")),
        quesail::trText(QStringLiteral("Clean Start")),
        quesail::trText(QStringLiteral("节点"))
    });
    configureTable(clientsTable_);
    tabs_->addTab(clientsTable_, quesail::emqxResourceDisplayName(quesail::EmqxResourceKind::Clients));

    subsTable_ = new QTableWidget(0, 4, tabs_);
    subsTable_->setObjectName(QStringLiteral("emqxSubsTable"));
    subsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("客户端 ID")),
        quesail::trText(QStringLiteral("主题")),
        quesail::trText(QStringLiteral("QoS")),
        quesail::trText(QStringLiteral("节点"))
    });
    configureTable(subsTable_);
    tabs_->addTab(subsTable_, quesail::emqxResourceDisplayName(quesail::EmqxResourceKind::Subscriptions));

    rulesTable_ = new QTableWidget(0, 4, tabs_);
    rulesTable_->setObjectName(QStringLiteral("emqxRulesTable"));
    rulesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("ID")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("SQL")),
        quesail::trText(QStringLiteral("描述"))
    });
    configureTable(rulesTable_);
    tabs_->addTab(rulesTable_, quesail::emqxResourceDisplayName(quesail::EmqxResourceKind::Rules));

    bridgesTable_ = new QTableWidget(0, 5, tabs_);
    bridgesTable_->setObjectName(QStringLiteral("emqxBridgesTable"));
    bridgesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("启用")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("分类/描述"))
    });
    configureTable(bridgesTable_);
    tabs_->addTab(bridgesTable_, quesail::emqxResourceDisplayName(quesail::EmqxResourceKind::Bridges));

    nodesTable_ = new QTableWidget(0, 6, tabs_);
    nodesTable_->setObjectName(QStringLiteral("emqxNodesTable"));
    nodesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("节点")),
        quesail::trText(QStringLiteral("版本")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("角色")),
        quesail::trText(QStringLiteral("连接数")),
        quesail::trText(QStringLiteral("运行时长"))
    });
    configureTable(nodesTable_);
    tabs_->addTab(nodesTable_, quesail::emqxResourceDisplayName(quesail::EmqxResourceKind::Nodes));

    mainSplit->addWidget(tabs_);

    auto *detailContainer = new QWidget(mainSplit);
    auto *detailLayout = new QVBoxLayout(detailContainer);
    detailLayout->setContentsMargins(0, 4, 0, 0);
    detailLayout->setSpacing(4);

    detailHeader_ = new QLabel(quesail::trText(QStringLiteral("JSON 详情")), detailContainer);
    detailLayout->addWidget(detailHeader_);

    detailEdit_ = new QPlainTextEdit(detailContainer);
    detailEdit_->setObjectName(QStringLiteral("emqxDetailEdit"));
    detailEdit_->setReadOnly(true);
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中任意资源行查看完整 JSON 详情")));
    detailLayout->addWidget(detailEdit_, 1);

    mainSplit->addWidget(detailContainer);
    mainSplit->setStretchFactor(0, 3);
    mainSplit->setStretchFactor(1, 2);

    root->addWidget(mainSplit, 1);

    connect(filterInput_, &QLineEdit::textChanged, this, [this](const QString &) {
        applyFilter();
    });
    connect(refreshBtn_, &QPushButton::clicked, this, &EmqxWorkbenchPane::refreshAll);
    connect(kickBtn_, &QPushButton::clicked, this, &EmqxWorkbenchPane::onKickClientClicked);
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int) {
        updateDetailFromCurrentSelection();
        updateActionButtons();
    });

    auto hookTable = [this](QTableWidget *table) {
        connect(table, &QTableWidget::itemSelectionChanged, this, [this]() {
            updateDetailFromCurrentSelection();
            updateActionButtons();
        });
    };
    hookTable(clientsTable_);
    hookTable(subsTable_);
    hookTable(rulesTable_);
    hookTable(bridgesTable_);
    hookTable(nodesTable_);
}

void EmqxWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void EmqxWorkbenchPane::applyThemeVisuals() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    if (detailEdit_) {
        QPalette pal = detailEdit_->palette();
        const QColor bg(spec.editor.background);
        const QColor fg(spec.editor.foreground);
        const QColor selBg(spec.editor.selectionBg);
        const QColor selFg(spec.editor.selectionFg);
        if (bg.isValid()) pal.setColor(QPalette::Base, bg);
        if (fg.isValid()) pal.setColor(QPalette::Text, fg);
        if (selBg.isValid()) pal.setColor(QPalette::Highlight, selBg);
        if (selFg.isValid()) pal.setColor(QPalette::HighlightedText, selFg);
        detailEdit_->setPalette(pal);
        detailEdit_->setFont(monospaceDetailFont(detailEdit_));
    }
    if (engineBadge_) {
        engineBadge_->setFont(adjustedFont(font(), -1.0));
    }
    if (detailHeader_) {
        detailHeader_->setFont(adjustedFont(font(), -1.0));
        QPalette headerPal = detailHeader_->palette();
        const QColor sec(spec.colors.textSecondary);
        if (sec.isValid()) headerPal.setColor(QPalette::WindowText, sec);
        detailHeader_->setPalette(headerPal);
    }
    recolorTableStates();
}

void EmqxWorkbenchPane::recolorTableStates() {
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    applyStatusTint(clientsTable_, 3, c);
    applyStatusTint(rulesTable_, 1, c);
    applyStatusTint(bridgesTable_, 2, c);
    applyStatusTint(bridgesTable_, 3, c);
    applyStatusTint(nodesTable_, 2, c);
}

void EmqxWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (statusLabel_) {
        statusLabel_->setText(message);
        setStatusLabelTone(statusLabel_, tone.isEmpty() ? QStringLiteral("normal") : tone);
    }
}

void EmqxWorkbenchPane::refreshAll() {
    const quint64 gen = ++snapshotGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载 EMQX 集群资源")), QStringLiteral("muted"));

    QPointer<EmqxWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "emqx",
        [self, profile, gen]() {
            QString err;
            const quesail::EmqxSnapshot snap = quesail::fetchEmqxSnapshot(profile, &err);
            postToGui(self, [self, gen, snap, err]() {
                if (!self || gen != self->snapshotGen_) {
                    return;
                }
                const bool hasAnyData = !snap.clients.isEmpty() || !snap.subscriptions.isEmpty() ||
                                        !snap.rules.isEmpty() || !snap.bridges.isEmpty() ||
                                        !snap.nodes.isEmpty();
                if (!err.isEmpty() && !hasAnyData) {
                    self->snapshot_ = quesail::EmqxSnapshot{};
                    self->applyFilter();
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                self->snapshot_ = snap;
                self->applyFilter();
                if (!err.isEmpty()) {
                    self->setStatus(err, QStringLiteral("warning"));
                } else if (snap.truncated) {
                    self->setStatus(quesail::trText(QStringLiteral("已加载 EMQX 资源（部分列表已截断）")),
                                    QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("客户端 %1 · 订阅 %2 · 规则 %3 · 桥接 %4 · 节点 %5"))
                            .arg(int(snap.clients.size()))
                            .arg(int(snap.subscriptions.size()))
                            .arg(int(snap.rules.size()))
                            .arg(int(snap.bridges.size()))
                            .arg(int(snap.nodes.size())),
                        QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->snapshotGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void EmqxWorkbenchPane::applyFilter() {
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString{};
    populateClientsTable(needle);
    populateSubsTable(needle);
    populateRulesTable(needle);
    populateBridgesTable(needle);
    populateNodesTable(needle);
    updateTabLabels();
    updateDetailFromCurrentSelection();
    updateActionButtons();
}

void EmqxWorkbenchPane::populateClientsTable(const QString &needle) {
    visibleClients_.clear();
    if (!clientsTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    const QString prevId = selectedClientId();
    for (int i = 0; i < int(snapshot_.clients.size()); ++i) {
        const auto &cl = snapshot_.clients.at(i);
        if (containsNeedle(needle, QStringList{cl.clientId, cl.username, cl.ipAddress, cl.node,
                                               connectedDisplay(cl.connected)})) {
            visibleClients_.append(cl);
        }
    }
    clientsTable_->setRowCount(int(visibleClients_.size()));
    int restoreRow = -1;
    for (int row = 0; row < int(visibleClients_.size()); ++row) {
        const auto &cl = visibleClients_.at(row);
        auto *idItem = makeTextItem(cl.clientId);
        idItem->setData(kIdRole, cl.clientId);
        idItem->setData(kRawJsonRole, cl.rawJson);
        clientsTable_->setItem(row, 0, idItem);
        clientsTable_->setItem(row, 1, makeTextItem(cl.username));
        clientsTable_->setItem(row, 2, makeTextItem(cl.ipAddress));
        clientsTable_->setItem(row, 3, makeStatusItem(connectedDisplay(cl.connected),
                                                      cl.connected ? QStringLiteral("connected")
                                                                   : QStringLiteral("disconnected"),
                                                      c));
        clientsTable_->setItem(row, 4, makeTextItem(QString::number(cl.keepalive)));
        clientsTable_->setItem(row, 5, makeTextItem(QString::number(cl.protoVer)));
        clientsTable_->setItem(row, 6, makeTextItem(boolDisplay(cl.cleanStart)));
        clientsTable_->setItem(row, 7, makeTextItem(cl.node));
        if (!prevId.isEmpty() && cl.clientId == prevId) {
            restoreRow = row;
        }
    }
    autoFitBoundedColumns(clientsTable_);
    if (restoreRow >= 0) {
        clientsTable_->selectRow(restoreRow);
    } else if (clientsTable_->rowCount() > 0) {
        clientsTable_->selectRow(0);
    }
}

void EmqxWorkbenchPane::populateSubsTable(const QString &needle) {
    visibleSubs_.clear();
    if (!subsTable_) {
        return;
    }
    for (int i = 0; i < int(snapshot_.subscriptions.size()); ++i) {
        const auto &sub = snapshot_.subscriptions.at(i);
        if (containsNeedle(needle, QStringList{sub.clientId, sub.topic,
                                               QString::number(sub.qos), sub.node})) {
            visibleSubs_.append(sub);
        }
    }
    subsTable_->setRowCount(int(visibleSubs_.size()));
    for (int row = 0; row < int(visibleSubs_.size()); ++row) {
        const auto &sub = visibleSubs_.at(row);
        auto *idItem = makeTextItem(sub.clientId);
        idItem->setData(kIdRole, sub.clientId);
        idItem->setData(kRawJsonRole, sub.rawJson);
        subsTable_->setItem(row, 0, idItem);
        subsTable_->setItem(row, 1, makeTextItem(sub.topic));
        subsTable_->setItem(row, 2, makeTextItem(QString::number(sub.qos)));
        subsTable_->setItem(row, 3, makeTextItem(sub.node));
    }
    autoFitBoundedColumns(subsTable_);
    if (subsTable_->rowCount() > 0 && subsTable_->currentRow() < 0) {
        subsTable_->selectRow(0);
    }
}

void EmqxWorkbenchPane::populateRulesTable(const QString &needle) {
    visibleRules_.clear();
    if (!rulesTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(snapshot_.rules.size()); ++i) {
        const auto &rule = snapshot_.rules.at(i);
        if (containsNeedle(needle, QStringList{rule.id, rule.sql, rule.description,
                                               enabledDisplay(rule.enable)})) {
            visibleRules_.append(rule);
        }
    }
    rulesTable_->setRowCount(int(visibleRules_.size()));
    for (int row = 0; row < int(visibleRules_.size()); ++row) {
        const auto &rule = visibleRules_.at(row);
        auto *idItem = makeTextItem(rule.id);
        idItem->setData(kIdRole, rule.id);
        idItem->setData(kRawJsonRole, rule.rawJson);
        rulesTable_->setItem(row, 0, idItem);
        rulesTable_->setItem(row, 1, makeStatusItem(enabledDisplay(rule.enable),
                                                    rule.enable ? QStringLiteral("enabled")
                                                                : QStringLiteral("disabled"),
                                                    c));
        rulesTable_->setItem(row, 2, makeTextItem(rule.sql));
        rulesTable_->setItem(row, 3, makeTextItem(rule.description));
    }
    autoFitBoundedColumns(rulesTable_);
    if (rulesTable_->rowCount() > 0 && rulesTable_->currentRow() < 0) {
        rulesTable_->selectRow(0);
    }
}

void EmqxWorkbenchPane::populateBridgesTable(const QString &needle) {
    visibleBridges_.clear();
    if (!bridgesTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(snapshot_.bridges.size()); ++i) {
        const auto &br = snapshot_.bridges.at(i);
        if (containsNeedle(needle, QStringList{br.name, br.type, br.status,
                                               br.resourceType, br.description})) {
            visibleBridges_.append(br);
        }
    }
    bridgesTable_->setRowCount(int(visibleBridges_.size()));
    for (int row = 0; row < int(visibleBridges_.size()); ++row) {
        const auto &br = visibleBridges_.at(row);
        auto *nameItem = makeTextItem(br.name);
        nameItem->setData(kIdRole, br.name);
        nameItem->setData(kRawJsonRole, br.rawJson);
        bridgesTable_->setItem(row, 0, nameItem);
        bridgesTable_->setItem(row, 1, makeTextItem(br.type));
        bridgesTable_->setItem(row, 2, makeStatusItem(enabledDisplay(br.enable),
                                                      br.enable ? QStringLiteral("enabled")
                                                                : QStringLiteral("disabled"),
                                                      c));
        bridgesTable_->setItem(row, 3, makeStatusItem(br.status, br.status, c));
        QString detail = br.resourceType;
        if (!br.description.isEmpty()) {
            detail = detail.isEmpty() ? br.description : (detail + QStringLiteral(" · ") + br.description);
        }
        bridgesTable_->setItem(row, 4, makeTextItem(detail));
    }
    autoFitBoundedColumns(bridgesTable_);
    if (bridgesTable_->rowCount() > 0 && bridgesTable_->currentRow() < 0) {
        bridgesTable_->selectRow(0);
    }
}

void EmqxWorkbenchPane::populateNodesTable(const QString &needle) {
    visibleNodes_.clear();
    if (!nodesTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(snapshot_.nodes.size()); ++i) {
        const auto &n = snapshot_.nodes.at(i);
        if (containsNeedle(needle, QStringList{n.node, n.version, n.nodeStatus, n.role})) {
            visibleNodes_.append(n);
        }
    }
    nodesTable_->setRowCount(int(visibleNodes_.size()));
    for (int row = 0; row < int(visibleNodes_.size()); ++row) {
        const auto &n = visibleNodes_.at(row);
        auto *nodeItem = makeTextItem(n.node);
        nodeItem->setData(kIdRole, n.node);
        nodeItem->setData(kRawJsonRole, n.rawJson);
        nodesTable_->setItem(row, 0, nodeItem);
        nodesTable_->setItem(row, 1, makeTextItem(n.version));
        nodesTable_->setItem(row, 2, makeStatusItem(n.nodeStatus, n.nodeStatus, c));
        nodesTable_->setItem(row, 3, makeTextItem(n.role));
        nodesTable_->setItem(row, 4, makeTextItem(QString::number(n.connections)));
        nodesTable_->setItem(row, 5, makeTextItem(n.uptime));
    }
    autoFitBoundedColumns(nodesTable_);
    if (nodesTable_->rowCount() > 0 && nodesTable_->currentRow() < 0) {
        nodesTable_->selectRow(0);
    }
}

void EmqxWorkbenchPane::updateTabLabels() {
    if (!tabs_) {
        return;
    }
    tabs_->setTabText(kTabClients,
                      formatTabCount(quesail::EmqxResourceKind::Clients,
                                     int(visibleClients_.size()), int(snapshot_.clients.size())));
    tabs_->setTabText(kTabSubs,
                      formatTabCount(quesail::EmqxResourceKind::Subscriptions,
                                     int(visibleSubs_.size()), int(snapshot_.subscriptions.size())));
    tabs_->setTabText(kTabRules,
                      formatTabCount(quesail::EmqxResourceKind::Rules,
                                     int(visibleRules_.size()), int(snapshot_.rules.size())));
    tabs_->setTabText(kTabBridges,
                      formatTabCount(quesail::EmqxResourceKind::Bridges,
                                     int(visibleBridges_.size()), int(snapshot_.bridges.size())));
    tabs_->setTabText(kTabNodes,
                      formatTabCount(quesail::EmqxResourceKind::Nodes,
                                     int(visibleNodes_.size()), int(snapshot_.nodes.size())));
}

QString EmqxWorkbenchPane::selectedClientId() const {
    if (!clientsTable_) {
        return {};
    }
    const int row = clientsTable_->currentRow();
    if (row < 0 || row >= int(visibleClients_.size())) {
        return {};
    }
    return visibleClients_.at(row).clientId;
}

QString EmqxWorkbenchPane::activeSelectedRawJson() const {
    if (!tabs_) {
        return {};
    }
    QTableWidget *table = nullptr;
    switch (tabs_->currentIndex()) {
    case kTabClients: table = clientsTable_; break;
    case kTabSubs: table = subsTable_; break;
    case kTabRules: table = rulesTable_; break;
    case kTabBridges: table = bridgesTable_; break;
    case kTabNodes: table = nodesTable_; break;
    default: break;
    }
    if (!table) {
        return {};
    }
    const int row = table->currentRow();
    if (row < 0) {
        return {};
    }
    QTableWidgetItem *item = table->item(row, 0);
    return item ? item->data(kRawJsonRole).toString() : QString{};
}

void EmqxWorkbenchPane::updateDetailFromCurrentSelection() {
    if (!detailEdit_) {
        return;
    }
    const QString raw = activeSelectedRawJson();
    if (raw.isEmpty()) {
        detailEdit_->clear();
        return;
    }
    detailEdit_->setPlainText(quesail::formatEmqxPrettyJson(raw));
}

void EmqxWorkbenchPane::updateActionButtons() {
    if (!kickBtn_) {
        return;
    }
    const bool onClientsTab = tabs_ && tabs_->currentIndex() == kTabClients;
    const bool hasClient = !selectedClientId().isEmpty();
    const bool enabled = !profile_.readOnly && !mutating_ && onClientsTab && hasClient;
    kickBtn_->setEnabled(enabled);
    if (profile_.readOnly) {
        kickBtn_->setToolTip(quesail::trText(QStringLiteral("只读连接不允许踢下线客户端")));
    } else if (!onClientsTab) {
        kickBtn_->setToolTip(quesail::trText(QStringLiteral("请切换到在线客户端标签页")));
    } else if (!hasClient) {
        kickBtn_->setToolTip(quesail::trText(QStringLiteral("请先选择要踢下线的客户端")));
    } else {
        kickBtn_->setToolTip(quesail::trText(QStringLiteral("强制断开当前选中的 MQTT 客户端")));
    }
}

void EmqxWorkbenchPane::onKickClientClicked() {
    if (profile_.readOnly || mutating_) {
        return;
    }
    const QString clientId = selectedClientId();
    if (clientId.isEmpty()) {
        return;
    }
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认踢下线")),
        quesail::trText(QStringLiteral("确定要强制断开客户端 %1 吗？")).arg(clientId),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    mutating_ = true;
    updateActionButtons();
    setStatus(quesail::trText(QStringLiteral("正在踢下线客户端 %1")).arg(clientId), QStringLiteral("muted"));

    const quesail::ConnectionProfile profile = profile_;
    QPointer<EmqxWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "emqx",
        [self, profile, clientId]() {
            const quesail::EmqxOpResult res = quesail::kickEmqxClient(profile, clientId);
            postToGui(self, [self, res]() {
                if (!self) {
                    return;
                }
                self->mutating_ = false;
                if (!res.ok) {
                    self->updateActionButtons();
                    self->setStatus(res.error, QStringLiteral("error"));
                    return;
                }
                self->setStatus(res.message, QStringLiteral("success"));
                self->refreshAll();
            });
        },
        [self](const QString &errMsg) {
            postToGui(self, [self, errMsg]() {
                if (!self) {
                    return;
                }
                self->mutating_ = false;
                self->updateActionButtons();
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace quesail::ui
