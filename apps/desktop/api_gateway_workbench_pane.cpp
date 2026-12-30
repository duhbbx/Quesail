// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "api_gateway_workbench_pane.hpp"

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
#include <algorithm>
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

namespace quesail::ui {
namespace {

constexpr int kIdRole = Qt::UserRole;
constexpr int kRawJsonRole = Qt::UserRole + 1;
constexpr int kStateRole = Qt::UserRole + 2;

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

enum ResourceTabIndex {
    kTabRoutes = 0,
    kTabServices = 1,
    kTabUpstreams = 2,
    kTabPlugins = 3,
    kTabConsumers = 4
};

QString engineBadgeText(quesail::DatabaseKind kind) {
    switch (kind) {
    case quesail::DatabaseKind::Apisix:
        return QStringLiteral("Apache APISIX");
    case quesail::DatabaseKind::Kong:
        return QStringLiteral("Kong Gateway");
    default:
        return quesail::databaseKindName(kind);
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
}

QColor statusForegroundColor(const QString &status, const quesail::ThemeColorTokens &c) {
    const QString lower = status.trimmed().toLower();
    if (lower == QLatin1String("enabled") ||
        lower == QLatin1String("available") ||
        lower == QLatin1String("active") ||
        lower == QLatin1String("1")) {
        const QColor ok(c.success);
        return ok.isValid() ? ok : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("disabled") ||
        lower == QLatin1String("inactive") ||
        lower == QLatin1String("0")) {
        const QColor warn(c.warning);
        return warn.isValid() ? warn : QColor(c.textPrimary);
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

QTableWidgetItem *makeStatusItem(const QString &rawStatus, const quesail::ThemeColorTokens &c) {
    auto *item = makeTextItem(rawStatus);
    item->setData(kStateRole, rawStatus);
    const QColor fg = statusForegroundColor(rawStatus, c);
    if (fg.isValid()) {
        item->setForeground(fg);
    }
    return item;
}

QString formatTabCount(quesail::ApiGatewayResourceKind kind, int visibleCount, int totalCount) {
    const QString label = quesail::apiGatewayResourceDisplayName(kind);
    if (totalCount <= 0) {
        return label;
    }
    if (visibleCount != totalCount) {
        return QStringLiteral("%1 (%2/%3)")
            .arg(label, QString::number(visibleCount), QString::number(totalCount));
    }
    return QStringLiteral("%1 (%2)").arg(label, QString::number(totalCount));
}

} // namespace

ApiGatewayWorkbenchPane::ApiGatewayWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                 QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    bindThemeRefresh(this, [this]() { applyThemeVisuals(); });
    applyThemeVisuals();
    updateActionButtons();
}

ApiGatewayWorkbenchPane::~ApiGatewayWorkbenchPane() = default;

void ApiGatewayWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    engineBadge_ = makeBadgeLabel(engineBadgeText(profile_.driver), QStringLiteral("default"), this);
    engineBadge_->setObjectName(QStringLiteral("gwEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(engineBadge_->font(), -1.0));
    topBar->addWidget(engineBadge_);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("gwFilterInput"));
    filterInput_->setClearButtonEnabled(true);
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索路由、服务、上游、插件或消费者")));
    topBar->addWidget(filterInput_, 1);

    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("gwRefreshButton"));
    topBar->addWidget(refreshBtn_);

    deleteRouteBtn_ = new PushButton(quesail::trText(QStringLiteral("删除路由")), this);
    deleteRouteBtn_->setObjectName(QStringLiteral("gwDeleteRouteButton"));
    topBar->addWidget(deleteRouteBtn_);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("gwStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    auto *mainSplit = new QSplitter(Qt::Vertical, this);
    mainSplit->setChildrenCollapsible(false);

    resourceTabs_ = new QTabWidget(mainSplit);
    resourceTabs_->setObjectName(QStringLiteral("gwResourceTabs"));

    routesTable_ = new QTableWidget(0, 7, resourceTabs_);
    routesTable_->setObjectName(QStringLiteral("gwRoutesTable"));
    routesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("URI/路径")),
        quesail::trText(QStringLiteral("方法")),
        quesail::trText(QStringLiteral("主机")),
        quesail::trText(QStringLiteral("服务/上游")),
        quesail::trText(QStringLiteral("状态"))
    });
    configureTable(routesTable_);
    resourceTabs_->addTab(routesTable_, quesail::apiGatewayResourceDisplayName(quesail::ApiGatewayResourceKind::Routes));

    servicesTable_ = new QTableWidget(0, 6, resourceTabs_);
    servicesTable_->setObjectName(QStringLiteral("gwServicesTable"));
    servicesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("主机")),
        quesail::trText(QStringLiteral("协议")),
        quesail::trText(QStringLiteral("端口")),
        quesail::trText(QStringLiteral("上游/备注"))
    });
    configureTable(servicesTable_);
    resourceTabs_->addTab(servicesTable_, quesail::apiGatewayResourceDisplayName(quesail::ApiGatewayResourceKind::Services));

    upstreamsTable_ = new QTableWidget(0, 5, resourceTabs_);
    upstreamsTable_->setObjectName(QStringLiteral("gwUpstreamsTable"));
    upstreamsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("算法/类型")),
        quesail::trText(QStringLiteral("节点/Slots")),
        quesail::trText(QStringLiteral("协议/Host 头"))
    });
    configureTable(upstreamsTable_);
    resourceTabs_->addTab(upstreamsTable_, quesail::apiGatewayResourceDisplayName(quesail::ApiGatewayResourceKind::Upstreams));

    pluginsTable_ = new QTableWidget(0, 7, resourceTabs_);
    pluginsTable_->setObjectName(QStringLiteral("gwPluginsTable"));
    pluginsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("作用域")),
        quesail::trText(QStringLiteral("路由")),
        quesail::trText(QStringLiteral("服务")),
        quesail::trText(QStringLiteral("消费者")),
        quesail::trText(QStringLiteral("状态"))
    });
    configureTable(pluginsTable_);
    resourceTabs_->addTab(pluginsTable_, quesail::apiGatewayResourceDisplayName(quesail::ApiGatewayResourceKind::Plugins));

    consumersTable_ = new QTableWidget(0, 5, resourceTabs_);
    consumersTable_->setObjectName(QStringLiteral("gwConsumersTable"));
    consumersTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("ID")),
        quesail::trText(QStringLiteral("用户名")),
        quesail::trText(QStringLiteral("自定义 ID/说明")),
        quesail::trText(QStringLiteral("标签")),
        quesail::trText(QStringLiteral("插件"))
    });
    configureTable(consumersTable_);
    resourceTabs_->addTab(consumersTable_, quesail::apiGatewayResourceDisplayName(quesail::ApiGatewayResourceKind::Consumers));

    mainSplit->addWidget(resourceTabs_);

    auto *detailContainer = new QWidget(mainSplit);
    auto *detailLayout = new QVBoxLayout(detailContainer);
    detailLayout->setContentsMargins(0, 4, 0, 0);
    detailLayout->setSpacing(4);

    detailHeader_ = new QLabel(quesail::trText(QStringLiteral("JSON 详情")), detailContainer);
    detailLayout->addWidget(detailHeader_);

    detailEdit_ = new QPlainTextEdit(detailContainer);
    detailEdit_->setObjectName(QStringLiteral("gwDetailEdit"));
    detailEdit_->setReadOnly(true);
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中任意资源行查看完整 JSON 配置")));
    detailLayout->addWidget(detailEdit_, 1);

    mainSplit->addWidget(detailContainer);
    mainSplit->setStretchFactor(0, 3);
    mainSplit->setStretchFactor(1, 2);

    root->addWidget(mainSplit, 1);

    connect(filterInput_, &QLineEdit::textChanged, this, [this](const QString &) {
        applyFilter();
    });
    connect(refreshBtn_, &QPushButton::clicked, this, &ApiGatewayWorkbenchPane::refreshAll);
    connect(deleteRouteBtn_, &QPushButton::clicked, this, &ApiGatewayWorkbenchPane::onDeleteRouteClicked);
    connect(resourceTabs_, &QTabWidget::currentChanged, this, [this](int) {
        updateDetailFromCurrentSelection();
        updateActionButtons();
    });

    auto hookTable = [this](QTableWidget *table) {
        connect(table, &QTableWidget::itemSelectionChanged, this, [this]() {
            updateDetailFromCurrentSelection();
            updateActionButtons();
        });
    };
    hookTable(routesTable_);
    hookTable(servicesTable_);
    hookTable(upstreamsTable_);
    hookTable(pluginsTable_);
    hookTable(consumersTable_);
}

void ApiGatewayWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void ApiGatewayWorkbenchPane::applyThemeVisuals() {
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

void ApiGatewayWorkbenchPane::recolorTableStates() {
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    applyStatusTint(routesTable_, 6, c);
    applyStatusTint(pluginsTable_, 6, c);
}

void ApiGatewayWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (statusLabel_) {
        statusLabel_->setText(message);
        setStatusLabelTone(statusLabel_, tone.isEmpty() ? QStringLiteral("normal") : tone);
    }
}

void ApiGatewayWorkbenchPane::refreshAll() {
    const quint64 gen = ++snapshotGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载网关资源")), QStringLiteral("muted"));

    QPointer<ApiGatewayWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "api_gateway",
        [self, profile, gen]() {
            QString err;
            const quesail::ApiGatewaySnapshot snap = quesail::fetchApiGatewaySnapshot(profile, &err);
            postToGui(self, [self, gen, snap, err]() {
                if (!self || gen != self->snapshotGen_) {
                    return;
                }
                const bool hasAnyData = !snap.routes.isEmpty() || !snap.services.isEmpty() ||
                                        !snap.upstreams.isEmpty() || !snap.plugins.isEmpty() ||
                                        !snap.consumers.isEmpty();
                if (!err.isEmpty() && !hasAnyData) {
                    self->snapshot_ = quesail::ApiGatewaySnapshot{};
                    self->applyFilter();
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                self->snapshot_ = snap;
                self->applyFilter();
                if (!err.isEmpty()) {
                    self->setStatus(err, QStringLiteral("warning"));
                } else if (snap.truncated) {
                    self->setStatus(quesail::trText(QStringLiteral("已加载网关资源（部分列表已截断）")),
                                    QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("路由 %1 · 服务 %2 · 上游 %3 · 插件 %4 · 消费者 %5"))
                            .arg(int(snap.routes.size()))
                            .arg(int(snap.services.size()))
                            .arg(int(snap.upstreams.size()))
                            .arg(int(snap.plugins.size()))
                            .arg(int(snap.consumers.size())),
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

void ApiGatewayWorkbenchPane::applyFilter() {
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString{};
    populateRoutesTable(needle);
    populateServicesTable(needle);
    populateUpstreamsTable(needle);
    populatePluginsTable(needle);
    populateConsumersTable(needle);
    updateTabLabels();
    updateDetailFromCurrentSelection();
    updateActionButtons();
}

void ApiGatewayWorkbenchPane::populateRoutesTable(const QString &needle) {
    visibleRoutes_.clear();
    if (!routesTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    const QString prevId = selectedRouteId();
    for (int i = 0; i < int(snapshot_.routes.size()); ++i) {
        const auto &r = snapshot_.routes.at(i);
        if (containsNeedle(needle, QStringList{r.id, r.name, r.uri, r.methods, r.hosts,
                                               r.serviceId, r.upstreamId, r.status})) {
            visibleRoutes_.append(r);
        }
    }
    routesTable_->setRowCount(int(visibleRoutes_.size()));
    int restoreRow = -1;
    for (int row = 0; row < int(visibleRoutes_.size()); ++row) {
        const auto &r = visibleRoutes_.at(row);
        auto *idItem = makeTextItem(r.id);
        idItem->setData(kIdRole, r.id);
        idItem->setData(kRawJsonRole, r.rawJson);
        routesTable_->setItem(row, 0, idItem);
        routesTable_->setItem(row, 1, makeTextItem(r.name));
        routesTable_->setItem(row, 2, makeTextItem(r.uri));
        routesTable_->setItem(row, 3, makeTextItem(r.methods));
        routesTable_->setItem(row, 4, makeTextItem(r.hosts));
        QStringList refs;
        if (!r.serviceId.isEmpty()) refs.append(QStringLiteral("svc:") + r.serviceId);
        if (!r.upstreamId.isEmpty()) refs.append(QStringLiteral("up:") + r.upstreamId);
        routesTable_->setItem(row, 5, makeTextItem(refs.join(QStringLiteral(", "))));
        routesTable_->setItem(row, 6, makeStatusItem(r.status, c));
        if (!prevId.isEmpty() && r.id == prevId) {
            restoreRow = row;
        }
    }
    autoFitBoundedColumns(routesTable_);
    if (restoreRow >= 0) {
        routesTable_->selectRow(restoreRow);
    } else if (routesTable_->rowCount() > 0) {
        routesTable_->selectRow(0);
    }
}

void ApiGatewayWorkbenchPane::populateServicesTable(const QString &needle) {
    visibleServices_.clear();
    if (!servicesTable_) {
        return;
    }
    for (int i = 0; i < int(snapshot_.services.size()); ++i) {
        const auto &s = snapshot_.services.at(i);
        if (containsNeedle(needle, QStringList{s.id, s.name, s.host, s.protocol, s.port, s.upstreamId})) {
            visibleServices_.append(s);
        }
    }
    servicesTable_->setRowCount(int(visibleServices_.size()));
    for (int row = 0; row < int(visibleServices_.size()); ++row) {
        const auto &s = visibleServices_.at(row);
        auto *idItem = makeTextItem(s.id);
        idItem->setData(kIdRole, s.id);
        idItem->setData(kRawJsonRole, s.rawJson);
        servicesTable_->setItem(row, 0, idItem);
        servicesTable_->setItem(row, 1, makeTextItem(s.name));
        servicesTable_->setItem(row, 2, makeTextItem(s.host));
        servicesTable_->setItem(row, 3, makeTextItem(s.protocol));
        servicesTable_->setItem(row, 4, makeTextItem(s.port));
        servicesTable_->setItem(row, 5, makeTextItem(s.upstreamId));
    }
    autoFitBoundedColumns(servicesTable_);
    if (servicesTable_->rowCount() > 0 && servicesTable_->currentRow() < 0) {
        servicesTable_->selectRow(0);
    }
}

void ApiGatewayWorkbenchPane::populateUpstreamsTable(const QString &needle) {
    visibleUpstreams_.clear();
    if (!upstreamsTable_) {
        return;
    }
    for (int i = 0; i < int(snapshot_.upstreams.size()); ++i) {
        const auto &u = snapshot_.upstreams.at(i);
        if (containsNeedle(needle, QStringList{u.id, u.name, u.type, u.nodes, u.scheme})) {
            visibleUpstreams_.append(u);
        }
    }
    upstreamsTable_->setRowCount(int(visibleUpstreams_.size()));
    for (int row = 0; row < int(visibleUpstreams_.size()); ++row) {
        const auto &u = visibleUpstreams_.at(row);
        auto *idItem = makeTextItem(u.id);
        idItem->setData(kIdRole, u.id);
        idItem->setData(kRawJsonRole, u.rawJson);
        upstreamsTable_->setItem(row, 0, idItem);
        upstreamsTable_->setItem(row, 1, makeTextItem(u.name));
        upstreamsTable_->setItem(row, 2, makeTextItem(u.type));
        upstreamsTable_->setItem(row, 3, makeTextItem(u.nodes));
        upstreamsTable_->setItem(row, 4, makeTextItem(u.scheme));
    }
    autoFitBoundedColumns(upstreamsTable_);
    if (upstreamsTable_->rowCount() > 0 && upstreamsTable_->currentRow() < 0) {
        upstreamsTable_->selectRow(0);
    }
}

void ApiGatewayWorkbenchPane::populatePluginsTable(const QString &needle) {
    visiblePlugins_.clear();
    if (!pluginsTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(snapshot_.plugins.size()); ++i) {
        const auto &p = snapshot_.plugins.at(i);
        if (containsNeedle(needle, QStringList{p.id, p.name, p.scope, p.routeId,
                                               p.serviceId, p.consumerId, p.status})) {
            visiblePlugins_.append(p);
        }
    }
    pluginsTable_->setRowCount(int(visiblePlugins_.size()));
    for (int row = 0; row < int(visiblePlugins_.size()); ++row) {
        const auto &p = visiblePlugins_.at(row);
        auto *idItem = makeTextItem(p.id);
        idItem->setData(kIdRole, p.id);
        idItem->setData(kRawJsonRole, p.rawJson);
        pluginsTable_->setItem(row, 0, idItem);
        pluginsTable_->setItem(row, 1, makeTextItem(p.name));
        pluginsTable_->setItem(row, 2, makeTextItem(p.scope));
        pluginsTable_->setItem(row, 3, makeTextItem(p.routeId));
        pluginsTable_->setItem(row, 4, makeTextItem(p.serviceId));
        pluginsTable_->setItem(row, 5, makeTextItem(p.consumerId));
        pluginsTable_->setItem(row, 6, makeStatusItem(p.status, c));
    }
    autoFitBoundedColumns(pluginsTable_);
    if (pluginsTable_->rowCount() > 0 && pluginsTable_->currentRow() < 0) {
        pluginsTable_->selectRow(0);
    }
}

void ApiGatewayWorkbenchPane::populateConsumersTable(const QString &needle) {
    visibleConsumers_.clear();
    if (!consumersTable_) {
        return;
    }
    for (int i = 0; i < int(snapshot_.consumers.size()); ++i) {
        const auto &cm = snapshot_.consumers.at(i);
        if (containsNeedle(needle, QStringList{cm.id, cm.username, cm.customId,
                                               cm.tags, cm.pluginsSummary})) {
            visibleConsumers_.append(cm);
        }
    }
    consumersTable_->setRowCount(int(visibleConsumers_.size()));
    for (int row = 0; row < int(visibleConsumers_.size()); ++row) {
        const auto &cm = visibleConsumers_.at(row);
        auto *idItem = makeTextItem(cm.id);
        idItem->setData(kIdRole, cm.id);
        idItem->setData(kRawJsonRole, cm.rawJson);
        consumersTable_->setItem(row, 0, idItem);
        consumersTable_->setItem(row, 1, makeTextItem(cm.username));
        consumersTable_->setItem(row, 2, makeTextItem(cm.customId));
        consumersTable_->setItem(row, 3, makeTextItem(cm.tags));
        consumersTable_->setItem(row, 4, makeTextItem(cm.pluginsSummary));
    }
    autoFitBoundedColumns(consumersTable_);
    if (consumersTable_->rowCount() > 0 && consumersTable_->currentRow() < 0) {
        consumersTable_->selectRow(0);
    }
}

void ApiGatewayWorkbenchPane::updateTabLabels() {
    if (!resourceTabs_) {
        return;
    }
    resourceTabs_->setTabText(kTabRoutes,
                              formatTabCount(quesail::ApiGatewayResourceKind::Routes,
                                             int(visibleRoutes_.size()), int(snapshot_.routes.size())));
    resourceTabs_->setTabText(kTabServices,
                              formatTabCount(quesail::ApiGatewayResourceKind::Services,
                                             int(visibleServices_.size()), int(snapshot_.services.size())));
    resourceTabs_->setTabText(kTabUpstreams,
                              formatTabCount(quesail::ApiGatewayResourceKind::Upstreams,
                                             int(visibleUpstreams_.size()), int(snapshot_.upstreams.size())));
    resourceTabs_->setTabText(kTabPlugins,
                              formatTabCount(quesail::ApiGatewayResourceKind::Plugins,
                                             int(visiblePlugins_.size()), int(snapshot_.plugins.size())));
    resourceTabs_->setTabText(kTabConsumers,
                              formatTabCount(quesail::ApiGatewayResourceKind::Consumers,
                                             int(visibleConsumers_.size()), int(snapshot_.consumers.size())));
}

QString ApiGatewayWorkbenchPane::selectedRouteId(QString *nameOut) const {
    if (!routesTable_) {
        return {};
    }
    const int row = routesTable_->currentRow();
    if (row < 0 || row >= int(visibleRoutes_.size())) {
        return {};
    }
    if (nameOut) {
        *nameOut = visibleRoutes_.at(row).name;
    }
    return visibleRoutes_.at(row).id;
}

QString ApiGatewayWorkbenchPane::activeSelectedRawJson() const {
    if (!resourceTabs_) {
        return {};
    }
    QTableWidget *table = nullptr;
    switch (resourceTabs_->currentIndex()) {
    case kTabRoutes: table = routesTable_; break;
    case kTabServices: table = servicesTable_; break;
    case kTabUpstreams: table = upstreamsTable_; break;
    case kTabPlugins: table = pluginsTable_; break;
    case kTabConsumers: table = consumersTable_; break;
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

void ApiGatewayWorkbenchPane::updateDetailFromCurrentSelection() {
    if (!detailEdit_) {
        return;
    }
    const QString raw = activeSelectedRawJson();
    if (raw.isEmpty()) {
        detailEdit_->clear();
        return;
    }
    detailEdit_->setPlainText(quesail::formatApiGatewayPrettyJson(raw));
}

void ApiGatewayWorkbenchPane::updateActionButtons() {
    if (!deleteRouteBtn_) {
        return;
    }
    const bool onRoutesTab = resourceTabs_ && resourceTabs_->currentIndex() == kTabRoutes;
    const bool hasRoute = !selectedRouteId().isEmpty();
    const bool enabled = !profile_.readOnly && !mutating_ && onRoutesTab && hasRoute;
    deleteRouteBtn_->setEnabled(enabled);
    if (profile_.readOnly) {
        deleteRouteBtn_->setToolTip(quesail::trText(QStringLiteral("只读连接不允许删除路由")));
    } else if (!onRoutesTab) {
        deleteRouteBtn_->setToolTip(quesail::trText(QStringLiteral("请切换到路由标签页后删除路由")));
    } else if (!hasRoute) {
        deleteRouteBtn_->setToolTip(quesail::trText(QStringLiteral("请先选择要删除的路由")));
    } else {
        deleteRouteBtn_->setToolTip(quesail::trText(QStringLiteral("删除当前选中的路由")));
    }
}

void ApiGatewayWorkbenchPane::onDeleteRouteClicked() {
    if (profile_.readOnly || mutating_) {
        return;
    }
    QString routeName;
    const QString routeId = selectedRouteId(&routeName);
    if (routeId.isEmpty()) {
        return;
    }
    const QString label = routeName.isEmpty() || routeName == routeId
                              ? routeId
                              : QStringLiteral("%1 (%2)").arg(routeName, routeId);
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认删除路由")),
        quesail::trText(QStringLiteral("确定要删除路由 %1 吗？此操作不可撤销。")).arg(label),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    mutating_ = true;
    updateActionButtons();
    setStatus(quesail::trText(QStringLiteral("正在删除路由 %1")).arg(routeId), QStringLiteral("muted"));

    const quesail::ConnectionProfile profile = profile_;
    QPointer<ApiGatewayWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "api_gateway",
        [self, profile, routeId]() {
            const quesail::ApiGatewayOpResult res = quesail::deleteApiGatewayRoute(profile, routeId);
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
