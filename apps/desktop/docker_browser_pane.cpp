// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "docker_browser_pane.hpp"

#include "../src/core/docker_tools_ext.hpp"
#include "background_job.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>
#include <exception>

namespace quesail::ui {
namespace {

constexpr int kContainerIdRole = Qt::UserRole;

QFont monospaceEditorFont(QWidget *widget) {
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

void applyReadOnlyEditorTheme(QPlainTextEdit *edit) {
    if (!edit) {
        return;
    }
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    QPalette pal = edit->palette();
    const QColor bg(spec.editor.background);
    const QColor fg(spec.editor.foreground);
    const QColor selBg(spec.editor.selectionBg);
    const QColor selFg(spec.editor.selectionFg);
    if (bg.isValid()) {
        pal.setColor(QPalette::Base, bg);
    }
    if (fg.isValid()) {
        pal.setColor(QPalette::Text, fg);
    }
    if (selBg.isValid()) {
        pal.setColor(QPalette::Highlight, selBg);
    }
    if (selFg.isValid()) {
        pal.setColor(QPalette::HighlightedText, selFg);
    }
    edit->setPalette(pal);
    edit->setFont(monospaceEditorFont(edit));
}

bool rowMatchesFilter(const QStringList &fields, const QString &needleLower) {
    if (needleLower.isEmpty()) {
        return true;
    }
    for (int i = 0; i < int(fields.size()); ++i) {
        if (fields.at(i).toLower().contains(needleLower)) {
            return true;
        }
    }
    return false;
}

void configureReadOnlyTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->setVisible(false);
}

QString formatSizeMb(qint64 bytes) {
    const double mb = double(bytes) / (1024.0 * 1024.0);
    return QStringLiteral("%1 MB").arg(QString::number(mb, 'f', mb >= 10.0 ? 1 : 2));
}

template <typename Fn>
void runDockerWorker(Fn &&work) {
    auto *thread = QThread::create([work = std::forward<Fn>(work)]() mutable {
        try {
            work();
        } catch (...) {
        }
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace

struct DockerBrowserPane::Data {
    QVector<quesail::DockerApiContainerInfo> containers;
    QVector<quesail::DockerImageInfo> images;
    QVector<quesail::DockerVolumeInfo> volumes;
    QVector<quesail::DockerNetworkInfo> networks;

    quesail::DockerEndpoint currentEndpoint(const quesail::ConnectionProfile &profile,
                                            const QString &activeEndpointRaw) const {
        const QString raw = activeEndpointRaw.trimmed().isEmpty()
                                ? profile.host.trimmed()
                                : activeEndpointRaw.trimmed();
        const QString resolved = quesail::resolveDockerSocketPresetEndpoint(raw);
        int port = profile.port;
        bool useTls = profile.tls;
        if (resolved.startsWith(QLatin1String("tcp://"), Qt::CaseInsensitive) ||
            resolved.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
            resolved.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
            const QUrl url(resolved);
            if (url.port() > 0) port = url.port();
            if (resolved.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) useTls = true;
            else if (resolved.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
                     resolved.startsWith(QLatin1String("tcp://"), Qt::CaseInsensitive)) useTls = false;
        }
        return quesail::parseDockerEndpoint(resolved, port, useTls);
    }

    std::optional<quesail::DockerApiContainerInfo> selectedContainer(QTableWidget *table) const {
        if (!table) return std::nullopt;
        const int row = table->currentRow();
        if (row < 0) return std::nullopt;
        const QTableWidgetItem *idItem = table->item(row, 0);
        if (!idItem) return std::nullopt;
        const QString fullId = idItem->data(kContainerIdRole).toString();
        for (int i = 0; i < int(containers.size()); ++i) {
            if (containers.at(i).id == fullId) return containers.at(i);
        }
        quesail::DockerApiContainerInfo fallback;
        fallback.id = fullId.isEmpty() ? idItem->text() : fullId;
        fallback.shortId = idItem->text();
        if (const QTableWidgetItem *nameItem = table->item(row, 1)) fallback.name = nameItem->text();
        if (const QTableWidgetItem *imageItem = table->item(row, 2)) fallback.image = imageItem->text();
        return fallback;
    }
};

DockerBrowserPane::~DockerBrowserPane() = default;

DockerBrowserPane::DockerBrowserPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent),
      profile_(profile),
      activeEndpointRaw_(profile.host.trimmed()),
      data_(std::make_unique<Data>()) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *connectionBar = new QHBoxLayout;
    connectionBar->setSpacing(6);
    auto *presetLabel = new QLabel(quesail::trText(QStringLiteral("运行时")), this);
    presetSelect_ = new Select(this);
    presetSelect_->setMinimumWidth(220);
    populatePresetSelector();
    auto *reconnectBtn = new PushButton(quesail::trText(QStringLiteral("重连")), this);
    filterInput_ = new TextInput(this);
    filterInput_->setClearButtonEnabled(true);
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索容器、镜像、卷或网络")));
    connectionBar->addWidget(presetLabel);
    connectionBar->addWidget(presetSelect_);
    connectionBar->addWidget(reconnectBtn);
    connectionBar->addSpacing(8);
    connectionBar->addWidget(filterInput_, 1);
    root->addLayout(connectionBar);

    auto *actionBar = new QHBoxLayout;
    actionBar->setSpacing(6);
    auto *refreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    auto *startBtn = new PushButton(quesail::trText(QStringLiteral("启动")), this);
    auto *stopBtn = new PushButton(quesail::trText(QStringLiteral("停止")), this);
    auto *restartBtn = new PushButton(quesail::trText(QStringLiteral("重启")), this);
    auto *logsBtn = new PushButton(quesail::trText(QStringLiteral("查看日志")), this);
    auto *inspectBtn = new PushButton(quesail::trText(QStringLiteral("查看详情")), this);
    auto *draftBtn = new PushButton(quesail::trText(QStringLiteral("生成数据库连接草稿")), this);
    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setProperty("i18nSkip", true);
    actionBar->addWidget(refreshBtn);
    actionBar->addWidget(startBtn);
    actionBar->addWidget(stopBtn);
    actionBar->addWidget(restartBtn);
    actionBar->addWidget(logsBtn);
    actionBar->addWidget(inspectBtn);
    actionBar->addWidget(draftBtn);
    actionBar->addStretch(1);
    actionBar->addWidget(statusLabel_, 1);
    root->addLayout(actionBar);

    tabs_ = new QTabWidget(this);

    containersTable_ = new QTableWidget(0, 5, tabs_);
    containersTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("容器 ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("镜像")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("Compose 项目"))
    });
    configureReadOnlyTable(containersTable_);
    tabs_->addTab(containersTable_, quesail::trText(QStringLiteral("容器")));

    imagesTable_ = new QTableWidget(0, 3, tabs_);
    imagesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("镜像 ID")),
        quesail::trText(QStringLiteral("标签")),
        quesail::trText(QStringLiteral("大小"))
    });
    configureReadOnlyTable(imagesTable_);
    tabs_->addTab(imagesTable_, quesail::trText(QStringLiteral("镜像")));

    auto *volumesTab = new QWidget(tabs_);
    auto *volumesLayout = new QVBoxLayout(volumesTab);
    volumesLayout->setContentsMargins(0, 6, 0, 0);
    volumesLayout->setSpacing(6);
    auto *volumesBar = new QHBoxLayout;
    deleteVolumeBtn_ = new PushButton(quesail::trText(QStringLiteral("删除卷")), volumesTab);
    volumesBar->addWidget(deleteVolumeBtn_);
    volumesBar->addStretch(1);
    volumesLayout->addLayout(volumesBar);
    volumesTable_ = new QTableWidget(0, 5, volumesTab);
    volumesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("卷名称")),
        quesail::trText(QStringLiteral("驱动")),
        quesail::trText(QStringLiteral("作用域")),
        quesail::trText(QStringLiteral("挂载点")),
        quesail::trText(QStringLiteral("标签"))
    });
    configureReadOnlyTable(volumesTable_);
    volumesLayout->addWidget(volumesTable_, 1);
    tabs_->addTab(volumesTab, quesail::trText(QStringLiteral("卷")));

    networksTable_ = new QTableWidget(0, 7, tabs_);
    networksTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("网络 ID")),
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("驱动")),
        quesail::trText(QStringLiteral("作用域")),
        quesail::trText(QStringLiteral("内部网络")),
        quesail::trText(QStringLiteral("子网")),
        quesail::trText(QStringLiteral("网关"))
    });
    configureReadOnlyTable(networksTable_);
    tabs_->addTab(networksTable_, quesail::trText(QStringLiteral("网络")));

    logsEdit_ = new QPlainTextEdit(tabs_);
    logsEdit_->setReadOnly(true);
    logsEdit_->setProperty("i18nSkip", true);
    tabs_->addTab(logsEdit_, quesail::trText(QStringLiteral("日志")));

    inspectEdit_ = new QPlainTextEdit(tabs_);
    inspectEdit_->setReadOnly(true);
    inspectEdit_->setProperty("i18nSkip", true);
    tabs_->addTab(inspectEdit_, quesail::trText(QStringLiteral("详情")));

    root->addWidget(tabs_, 1);

    connect(reconnectBtn, &QPushButton::clicked, this, [this] {
        activeEndpointRaw_ = presetSelect_->currentData().toString().trimmed();
        refreshAll();
    });
    connect(presetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const QString selected = presetSelect_->currentData().toString().trimmed();
        if (!selected.isEmpty() && selected != activeEndpointRaw_) {
            activeEndpointRaw_ = selected;
            refreshAll();
        }
    });
    connect(filterInput_, &QLineEdit::textChanged, this, [this] { applyFilters(); });
    connect(refreshBtn, &QPushButton::clicked, this, &DockerBrowserPane::refreshAll);
    connect(startBtn, &QPushButton::clicked, this, [this] { runContainerAction(QStringLiteral("start")); });
    connect(stopBtn, &QPushButton::clicked, this, [this] { runContainerAction(QStringLiteral("stop")); });
    connect(restartBtn, &QPushButton::clicked, this, [this] { runContainerAction(QStringLiteral("restart")); });
    connect(logsBtn, &QPushButton::clicked, this, &DockerBrowserPane::loadSelectedLogs);
    connect(inspectBtn, &QPushButton::clicked, this, &DockerBrowserPane::inspectSelectedContainer);
    connect(draftBtn, &QPushButton::clicked, this, &DockerBrowserPane::requestDatabaseDraftForSelectedContainer);
    connect(deleteVolumeBtn_, &QPushButton::clicked, this, &DockerBrowserPane::deleteSelectedVolume);
    connect(containersTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        requestDatabaseDraftForSelectedContainer();
    });

    bindThemeRefresh(this, [this] { applyThemeVisuals(); });
    applyThemeVisuals();
    refreshAll();
}

void DockerBrowserPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void DockerBrowserPane::applyThemeVisuals() {
    applyReadOnlyEditorTheme(logsEdit_);
    applyReadOnlyEditorTheme(inspectEdit_);
}

void DockerBrowserPane::populatePresetSelector() {
    const QString resolvedCurrent = quesail::resolveDockerSocketPresetEndpoint(activeEndpointRaw_);
    const QVector<quesail::DockerSocketPreset> presets = quesail::dockerSocketPresets();
    int matchIndex = -1;

    for (int i = 0; i < int(presets.size()); ++i) {
        const auto &p = presets.at(i);
        QString display = p.label;
        if (p.runtimeKind != QLatin1String("tcp")) {
            display += p.exists
                           ? quesail::trText(QStringLiteral("（可用）"))
                           : quesail::trText(QStringLiteral("（未检测到）"));
        }
        presetSelect_->addItem(display, p.endpoint);
        presetSelect_->setItemData(presetSelect_->count() - 1, p.endpoint, Qt::ToolTipRole);
        if (matchIndex < 0 && !activeEndpointRaw_.isEmpty() &&
            (p.endpoint == activeEndpointRaw_ || p.endpoint == resolvedCurrent)) {
            matchIndex = i;
        }
    }

    if (!activeEndpointRaw_.isEmpty() && matchIndex < 0) {
        const QString customLabel = quesail::trText(QStringLiteral("自定义（%1）")).arg(activeEndpointRaw_);
        presetSelect_->insertItem(0, customLabel, activeEndpointRaw_);
        presetSelect_->setItemData(0, activeEndpointRaw_, Qt::ToolTipRole);
        presetSelect_->setCurrentIndex(0);
    } else if (matchIndex >= 0) {
        presetSelect_->setCurrentIndex(matchIndex);
    } else if (presetSelect_->count() > 0) {
        presetSelect_->setCurrentIndex(0);
        activeEndpointRaw_ = presetSelect_->currentData().toString();
    }
}

QString DockerBrowserPane::selectedVolumeName() const {
    if (!volumesTable_) {
        return {};
    }
    const int row = volumesTable_->currentRow();
    if (row < 0) {
        return {};
    }
    const QTableWidgetItem *item = volumesTable_->item(row, 0);
    return item ? item->text().trimmed() : QString{};
}

void DockerBrowserPane::setStatusMessage(const QString &message) {
    if (statusLabel_) {
        statusLabel_->setText(message);
    }
}

void DockerBrowserPane::applyFilters() {
    const QString needle = filterInput_ ? filterInput_->text().trimmed().toLower() : QString{};

    QVector<quesail::DockerApiContainerInfo> filteredContainers;
    for (int i = 0; i < int(data_->containers.size()); ++i) {
        const auto &c = data_->containers.at(i);
        if (rowMatchesFilter(QStringList{c.shortId, c.id, c.name, c.image, c.status, c.composeProject}, needle)) {
            filteredContainers.append(c);
        }
    }
    containersTable_->setRowCount(int(filteredContainers.size()));
    for (int r = 0; r < int(filteredContainers.size()); ++r) {
        const auto &c = filteredContainers.at(r);
        auto *idItem = new QTableWidgetItem(c.shortId);
        idItem->setData(kContainerIdRole, c.id);
        containersTable_->setItem(r, 0, idItem);
        containersTable_->setItem(r, 1, new QTableWidgetItem(c.name));
        containersTable_->setItem(r, 2, new QTableWidgetItem(c.image));
        containersTable_->setItem(r, 3, new QTableWidgetItem(c.status));
        containersTable_->setItem(r, 4, new QTableWidgetItem(c.composeProject));
    }

    QVector<quesail::DockerImageInfo> filteredImages;
    for (int i = 0; i < int(data_->images.size()); ++i) {
        const auto &im = data_->images.at(i);
        const QString tagsText = im.tags.join(QStringLiteral(", "));
        if (rowMatchesFilter(QStringList{im.id, tagsText}, needle)) {
            filteredImages.append(im);
        }
    }
    imagesTable_->setRowCount(int(filteredImages.size()));
    for (int r = 0; r < int(filteredImages.size()); ++r) {
        const auto &im = filteredImages.at(r);
        imagesTable_->setItem(r, 0, new QTableWidgetItem(im.id));
        imagesTable_->setItem(r, 1, new QTableWidgetItem(im.tags.join(QStringLiteral(", "))));
        imagesTable_->setItem(r, 2, new QTableWidgetItem(formatSizeMb(im.sizeBytes)));
    }

    QVector<quesail::DockerVolumeInfo> filteredVolumes;
    for (int i = 0; i < int(data_->volumes.size()); ++i) {
        const auto &v = data_->volumes.at(i);
        const QString labelsText = v.labels.join(QStringLiteral(", "));
        if (rowMatchesFilter(QStringList{v.name, v.driver, v.scope, v.mountpoint, labelsText}, needle)) {
            filteredVolumes.append(v);
        }
    }
    volumesTable_->setRowCount(int(filteredVolumes.size()));
    for (int r = 0; r < int(filteredVolumes.size()); ++r) {
        const auto &v = filteredVolumes.at(r);
        volumesTable_->setItem(r, 0, new QTableWidgetItem(v.name));
        volumesTable_->setItem(r, 1, new QTableWidgetItem(v.driver));
        volumesTable_->setItem(r, 2, new QTableWidgetItem(v.scope));
        volumesTable_->setItem(r, 3, new QTableWidgetItem(v.mountpoint));
        volumesTable_->setItem(r, 4, new QTableWidgetItem(v.labels.join(QStringLiteral(", "))));
    }

    QVector<quesail::DockerNetworkInfo> filteredNetworks;
    for (int i = 0; i < int(data_->networks.size()); ++i) {
        const auto &n = data_->networks.at(i);
        if (rowMatchesFilter(QStringList{n.shortId, n.id, n.name, n.driver, n.scope, n.subnet, n.gateway}, needle)) {
            filteredNetworks.append(n);
        }
    }
    networksTable_->setRowCount(int(filteredNetworks.size()));
    for (int r = 0; r < int(filteredNetworks.size()); ++r) {
        const auto &n = filteredNetworks.at(r);
        networksTable_->setItem(r, 0, new QTableWidgetItem(n.shortId));
        networksTable_->setItem(r, 1, new QTableWidgetItem(n.name));
        networksTable_->setItem(r, 2, new QTableWidgetItem(n.driver));
        networksTable_->setItem(r, 3, new QTableWidgetItem(n.scope));
        networksTable_->setItem(r, 4, new QTableWidgetItem(n.internal ? quesail::trText(QStringLiteral("是"))
                                                                     : quesail::trText(QStringLiteral("否"))));
        networksTable_->setItem(r, 5, new QTableWidgetItem(n.subnet));
        networksTable_->setItem(r, 6, new QTableWidgetItem(n.gateway));
    }
}

void DockerBrowserPane::refreshAll() {
    const auto ep = data_->currentEndpoint(profile_, activeEndpointRaw_);
    setStatusMessage(quesail::trText(QStringLiteral("正在读取容器运行时状态")));
    QPointer<DockerBrowserPane> self(this);
    runDockerWorker([self, ep] {
        QString ver;
        QString cErr;
        QString iErr;
        QString vErr;
        QString nErr;
        const bool alive = quesail::pingDockerEngine(ep, &ver, &cErr);
        const auto containers = alive ? quesail::listDockerContainers(ep, true, &cErr)
                                      : QVector<quesail::DockerApiContainerInfo>{};
        const auto images = alive ? quesail::listDockerImages(ep, &iErr)
                                  : QVector<quesail::DockerImageInfo>{};
        const auto volumes = alive ? quesail::listDockerVolumes(ep, &vErr)
                                   : QVector<quesail::DockerVolumeInfo>{};
        const auto networks = alive ? quesail::listDockerNetworks(ep, &nErr)
                                    : QVector<quesail::DockerNetworkInfo>{};
        postToGui(self, [self, alive, ver, cErr, containers, images, volumes, networks] {
            if (!self) {
                return;
            }
            self->setStatusMessage(alive ? ver : cErr);
            self->data_->containers = containers;
            self->data_->images = images;
            self->data_->volumes = volumes;
            self->data_->networks = networks;
            self->applyFilters();
        });
    });
}

void DockerBrowserPane::runContainerAction(const QString &action) {
    const auto container = data_->selectedContainer(containersTable_);
    if (!container.has_value()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个容器")));
        return;
    }
    const QString id = container->id;
    const auto ep = data_->currentEndpoint(profile_, activeEndpointRaw_);
    setStatusMessage(quesail::trText(QStringLiteral("正在执行容器操作")));
    QPointer<DockerBrowserPane> self(this);
    runDockerWorker([self, ep, id, action] {
        QString err;
        const bool ok = quesail::dockerContainerAction(ep, id, action, &err);
        postToGui(self, [self, ok, err] {
            if (!self) {
                return;
            }
            if (!ok) {
                self->setStatusMessage(err);
            } else {
                self->refreshAll();
            }
        });
    });
}

void DockerBrowserPane::loadSelectedLogs() {
    const auto container = data_->selectedContainer(containersTable_);
    if (!container.has_value()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个容器")));
        return;
    }
    const QString id = container->id;
    const auto ep = data_->currentEndpoint(profile_, activeEndpointRaw_);
    setStatusMessage(quesail::trText(QStringLiteral("正在读取容器日志")));
    QPointer<DockerBrowserPane> self(this);
    runDockerWorker([self, ep, id] {
        QString err;
        const auto lines = quesail::fetchDockerContainerLogs(ep, id, 200, &err);
        QString text;
        for (int i = 0; i < int(lines.size()); ++i) {
            const auto &l = lines.at(i);
            text += (l.streamType == 2 ? QStringLiteral("[stderr] ") : QStringLiteral("[stdout] "))
                    + l.text + QLatin1Char('\n');
        }
        postToGui(self, [self, text, err] {
            if (!self) {
                return;
            }
            self->logsEdit_->setPlainText(err.isEmpty() ? text : err);
            self->tabs_->setCurrentWidget(self->logsEdit_);
            self->setStatusMessage(err.isEmpty() ? quesail::trText(QStringLiteral("日志已加载")) : err);
        });
    });
}

void DockerBrowserPane::inspectSelectedContainer() {
    const auto container = data_->selectedContainer(containersTable_);
    if (!container.has_value()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个容器")));
        return;
    }
    const QString id = container->id;
    const auto ep = data_->currentEndpoint(profile_, activeEndpointRaw_);
    setStatusMessage(quesail::trText(QStringLiteral("正在读取容器详情")));
    QPointer<DockerBrowserPane> self(this);
    runDockerWorker([self, ep, id] {
        QString err;
        const quesail::DockerContainerInspectSummary summary =
            quesail::inspectDockerContainer(ep, id, &err);
        postToGui(self, [self, summary, err] {
            if (!self) {
                return;
            }
            self->inspectEdit_->setPlainText(err.isEmpty() ? summary.prettyJson : err);
            self->tabs_->setCurrentWidget(self->inspectEdit_);
            self->setStatusMessage(err.isEmpty() ? quesail::trText(QStringLiteral("详情已加载")) : err);
        });
    });
}

void DockerBrowserPane::requestDatabaseDraftForSelectedContainer() {
    const auto containerOpt = data_->selectedContainer(containersTable_);
    if (!containerOpt.has_value()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个容器")));
        return;
    }
    const quesail::DockerApiContainerInfo container = *containerOpt;
    const auto ep = data_->currentEndpoint(profile_, activeEndpointRaw_);
    setStatusMessage(quesail::trText(QStringLiteral("正在解析容器连接信息")));
    QPointer<DockerBrowserPane> self(this);
    runDockerWorker([self, ep, container] {
        QString err;
        const QJsonObject inspectObj = quesail::inspectDockerContainerJson(ep, container.id, &err);
        std::optional<quesail::ConnectionProfile> draft;
        if (err.isEmpty()) {
            draft = quesail::detectDatabaseDraftFromContainer(container, inspectObj);
        }
        postToGui(self, [self, err, draft] {
            if (!self) {
                return;
            }
            if (!err.isEmpty()) {
                self->setStatusMessage(err);
                return;
            }
            if (!draft.has_value()) {
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("未识别为受支持的数据库镜像或未发布宿主机端口")));
                return;
            }
            self->setStatusMessage(
                quesail::trText(QStringLiteral("已生成数据库连接草稿：%1")).arg(draft->name));
            emit self->createConnectionDraftRequested(*draft);
        });
    });
}

void DockerBrowserPane::deleteSelectedVolume() {
    const QString volumeName = selectedVolumeName();
    if (volumeName.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个卷")));
        return;
    }
    const auto reply = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("删除卷")),
        quesail::trText(QStringLiteral("确定删除卷 %1 吗？此操作不可撤销。")).arg(volumeName),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }
    const auto ep = data_->currentEndpoint(profile_, activeEndpointRaw_);
    setStatusMessage(quesail::trText(QStringLiteral("正在删除卷")));
    QPointer<DockerBrowserPane> self(this);
    runDockerWorker([self, ep, volumeName] {
        QString err;
        const bool ok = quesail::removeDockerVolume(ep, volumeName, false, &err);
        postToGui(self, [self, ok, err, volumeName] {
            if (!self) {
                return;
            }
            if (!ok) {
                self->setStatusMessage(err);
                return;
            }
            self->setStatusMessage(quesail::trText(QStringLiteral("已删除卷：%1")).arg(volumeName));
            self->refreshAll();
        });
    });
}

} // namespace quesail::ui
