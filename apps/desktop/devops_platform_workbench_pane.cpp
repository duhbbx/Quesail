// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "devops_platform_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QDateTime>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kRoleEntityKey = Qt::UserRole + 1;
constexpr int kRoleStateToken = Qt::UserRole + 2;
constexpr int kRoleRawJson = Qt::UserRole + 3;

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

QString colorHexForState(const QString &state, const quesail::ThemeColorTokens &c) {
    const QString key = state.trimmed().toLower();
    if (key == QLatin1String("synced") || key == QLatin1String("healthy") ||
        key == QLatin1String("succeeded") || key == QLatin1String("enabled")) {
        return c.success;
    }
    if (key == QLatin1String("outofsync") || key == QLatin1String("progressing") ||
        key == QLatin1String("suspended") || key == QLatin1String("running")) {
        return c.warning;
    }
    if (key == QLatin1String("degraded") || key == QLatin1String("missing") ||
        key == QLatin1String("failed") || key == QLatin1String("error") ||
        key == QLatin1String("disabled")) {
        return c.danger;
    }
    return c.textSecondary;
}

void configureReadOnlyTable(QTableWidget *table, const QString &objectName, const QStringList &headers) {
    table->setObjectName(objectName);
    table->setProperty("i18nSkip", true);
    table->setColumnCount(int(headers.size()));
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->setSortingEnabled(false);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
}

QTableWidgetItem *makeTextItem(const QString &text,
                               const QString &entityKey = {},
                               const QString &stateToken = {},
                               const QByteArray &rawJson = {}) {
    auto *item = new QTableWidgetItem(text);
    if (!entityKey.isEmpty())
        item->setData(kRoleEntityKey, entityKey);
    if (!stateToken.isEmpty())
        item->setData(kRoleStateToken, stateToken);
    if (!rawJson.isEmpty())
        item->setData(kRoleRawJson, rawJson);
    return item;
}

void recolorSingleTable(QTableWidget *table, const quesail::ThemeColorTokens &c) {
    if (!table)
        return;
    const int rows = table->rowCount();
    const int cols = table->columnCount();
    for (int r = 0; r < rows; ++r) {
        for (int col = 0; col < cols; ++col) {
            QTableWidgetItem *item = table->item(r, col);
            if (!item)
                continue;
            const QString token = item->data(kRoleStateToken).toString();
            if (!token.isEmpty()) {
                item->setForeground(QColor(colorHexForState(token, c)));
            }
        }
    }
}

QString formatTimestampMs(qint64 ms) {
    if (ms <= 0)
        return QStringLiteral("-");
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ms, Qt::LocalTime);
    return dt.isValid() ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : QStringLiteral("-");
}

QString joinRepoSource(const quesail::ArgoCdApplication &app) {
    if (app.repoUrl.isEmpty())
        return app.path;
    if (app.path.isEmpty())
        return app.repoUrl;
    return app.repoUrl + QStringLiteral(" : ") + app.path;
}

QString joinGroupVersion(const quesail::ArgoCdResourceNode &node) {
    if (node.group.isEmpty())
        return node.version;
    if (node.version.isEmpty())
        return node.group;
    return node.group + QLatin1Char('/') + node.version;
}

} // namespace

DevopsPlatformWorkbenchPane::DevopsPlatformWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                         QWidget *parent)
    : QWidget(parent), profile_(profile) {
    if (isKeycloakMode()) {
        setupKeycloakUi();
    } else {
        setupArgoCdUi();
    }
    applyThemeStyles();
    bindThemeRefresh(this, [this]() {
        applyThemeStyles();
        recolorTableStates();
    });
    updateActionStates();
}

DevopsPlatformWorkbenchPane::~DevopsPlatformWorkbenchPane() = default;

bool DevopsPlatformWorkbenchPane::isArgoCdMode() const {
    return profile_.driver == quesail::DatabaseKind::ArgoCd;
}

bool DevopsPlatformWorkbenchPane::isKeycloakMode() const {
    return profile_.driver == quesail::DatabaseKind::Keycloak;
}

void DevopsPlatformWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        applyThemeStyles();
        recolorTableStates();
    }
}

void DevopsPlatformWorkbenchPane::setupArgoCdUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(QStringLiteral("Argo CD"), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString serverText = quesail::buildDevopsBaseUrl(profile_);
    serverLabel_ = new QLabel(serverText.isEmpty() ? QStringLiteral("-") : serverText, this);
    serverLabel_->setProperty("i18nSkip", true);
    serverLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    serverLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    serverLabel_->setMaximumWidth(280);
    topBar->addWidget(serverLabel_);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("doRefreshBtn"),
                             QuickActionIcon::Refresh,
                             this);
    topBar->addWidget(refreshBtn_);

    hardRefreshBtn_ = new Button(quesail::trText(QStringLiteral("硬刷新")),
                                 QStringLiteral("doHardRefreshBtn"),
                                 QuickActionIcon::Refresh,
                                 this);
    topBar->addWidget(hardRefreshBtn_);

    syncBtn_ = new Button(quesail::trText(QStringLiteral("同步")),
                          QStringLiteral("doSyncBtn"),
                          QuickActionIcon::Run,
                          this);
    topBar->addWidget(syncBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Filter bar
    auto *filterBar = new QHBoxLayout();
    filterBar->setSpacing(8);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("doFilterInput"));
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选应用、项目、命名空间或仓库")));
    filterInput_->setClearButtonEnabled(true);
    filterBar->addWidget(filterInput_, 1);

    syncFilterSelect_ = new Select(this);
    syncFilterSelect_->setObjectName(QStringLiteral("doSyncFilterSelect"));
    syncFilterSelect_->addItem(quesail::trText(QStringLiteral("全部同步状态")), QString());
    syncFilterSelect_->addItem(QStringLiteral("Synced"), QStringLiteral("Synced"));
    syncFilterSelect_->addItem(QStringLiteral("OutOfSync"), QStringLiteral("OutOfSync"));
    syncFilterSelect_->addItem(QStringLiteral("Unknown"), QStringLiteral("Unknown"));
    syncFilterSelect_->setMinimumWidth(140);
    filterBar->addWidget(syncFilterSelect_);

    healthFilterSelect_ = new Select(this);
    healthFilterSelect_->setObjectName(QStringLiteral("doHealthFilterSelect"));
    healthFilterSelect_->addItem(quesail::trText(QStringLiteral("全部健康状态")), QString());
    healthFilterSelect_->addItem(QStringLiteral("Healthy"), QStringLiteral("Healthy"));
    healthFilterSelect_->addItem(QStringLiteral("Progressing"), QStringLiteral("Progressing"));
    healthFilterSelect_->addItem(QStringLiteral("Degraded"), QStringLiteral("Degraded"));
    healthFilterSelect_->addItem(QStringLiteral("Suspended"), QStringLiteral("Suspended"));
    healthFilterSelect_->addItem(QStringLiteral("Missing"), QStringLiteral("Missing"));
    healthFilterSelect_->addItem(QStringLiteral("Unknown"), QStringLiteral("Unknown"));
    healthFilterSelect_->setMinimumWidth(140);
    filterBar->addWidget(healthFilterSelect_);

    root->addLayout(filterBar);

    // Main vertical splitter: Applications above, Resource Tree + Manifest JSON below
    mainSplitter_ = new QSplitter(Qt::Vertical, this);
    mainSplitter_->setChildrenCollapsible(false);

    primaryTable_ = new QTableWidget(mainSplitter_);
    configureReadOnlyTable(
        primaryTable_,
        QStringLiteral("doPrimaryTable"),
        QStringList{
            quesail::trText(QStringLiteral("应用")),
            quesail::trText(QStringLiteral("项目")),
            quesail::trText(QStringLiteral("命名空间")),
            quesail::trText(QStringLiteral("同步状态")),
            quesail::trText(QStringLiteral("健康状态")),
            quesail::trText(QStringLiteral("版本")),
            quesail::trText(QStringLiteral("仓库"))
        });
    primaryTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    primaryTable_->setColumnWidth(0, 180);
    primaryTable_->setColumnWidth(1, 110);
    primaryTable_->setColumnWidth(2, 130);
    primaryTable_->setColumnWidth(3, 100);
    primaryTable_->setColumnWidth(4, 100);
    primaryTable_->setColumnWidth(5, 110);
    mainSplitter_->addWidget(primaryTable_);

    argoDetailTabs_ = new QTabWidget(mainSplitter_);
    argoDetailTabs_->setObjectName(QStringLiteral("doArgoDetailTabs"));

    secondaryTable_ = new QTableWidget(argoDetailTabs_);
    configureReadOnlyTable(
        secondaryTable_,
        QStringLiteral("doSecondaryTable"),
        QStringList{
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("命名空间")),
            quesail::trText(QStringLiteral("名称")),
            quesail::trText(QStringLiteral("分组/版本")),
            quesail::trText(QStringLiteral("健康状态")),
            quesail::trText(QStringLiteral("父节点")),
            quesail::trText(QStringLiteral("消息"))
        });
    secondaryTable_->setColumnWidth(0, 130);
    secondaryTable_->setColumnWidth(1, 120);
    secondaryTable_->setColumnWidth(2, 190);
    secondaryTable_->setColumnWidth(3, 110);
    secondaryTable_->setColumnWidth(4, 95);
    secondaryTable_->setColumnWidth(5, 160);
    argoDetailTabs_->addTab(secondaryTable_, quesail::trText(QStringLiteral("资源树")));

    detailEdit_ = new QPlainTextEdit(argoDetailTabs_);
    detailEdit_->setObjectName(QStringLiteral("doDetailEdit"));
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setReadOnly(true);
    detailEdit_->setFont(makeMonospaceFont(font()));
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选择应用以查看 Manifest 与详情 JSON")));
    argoDetailTabs_->addTab(detailEdit_, quesail::trText(QStringLiteral("Manifest 与详情")));

    mainSplitter_->addWidget(argoDetailTabs_);
    mainSplitter_->setStretchFactor(0, 3);
    mainSplitter_->setStretchFactor(1, 2);
    root->addWidget(mainSplitter_, 1);

    // Signals
    connect(refreshBtn_, &QToolButton::clicked, this, [this]() { refreshAll(); });
    connect(hardRefreshBtn_, &QToolButton::clicked, this, [this]() { triggerHardRefreshSelected(); });
    connect(syncBtn_, &QToolButton::clicked, this, [this]() { triggerSyncSelected(); });
    connect(filterInput_, &QLineEdit::textChanged, this, [this]() { populateArgoAppsTable(); });
    connect(syncFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this]() { populateArgoAppsTable(); });
    connect(healthFilterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this]() { populateArgoAppsTable(); });
    connect(primaryTable_, &QTableWidget::itemSelectionChanged,
            this, [this]() { onArgoAppSelectionChanged(); });
}

void DevopsPlatformWorkbenchPane::setupKeycloakUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(QStringLiteral("Keycloak"), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString serverText = quesail::buildDevopsBaseUrl(profile_);
    serverLabel_ = new QLabel(serverText.isEmpty() ? QStringLiteral("-") : serverText, this);
    serverLabel_->setProperty("i18nSkip", true);
    serverLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    serverLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    serverLabel_->setMaximumWidth(260);
    topBar->addWidget(serverLabel_);

    auto *realmLabel = new QLabel(quesail::trText(QStringLiteral("Realm")), this);
    topBar->addWidget(realmLabel);

    realmSelect_ = new Select(this);
    realmSelect_->setObjectName(QStringLiteral("doRealmSelect"));
    realmSelect_->setMinimumWidth(150);
    const QString initialRealm = quesail::resolveKeycloakRealm(profile_);
    realmSelect_->addItem(initialRealm, initialRealm);
    topBar->addWidget(realmSelect_);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("doRefreshBtn"),
                             QuickActionIcon::Refresh,
                             this);
    topBar->addWidget(refreshBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Search / Filter bar
    auto *filterBar = new QHBoxLayout();
    filterBar->setSpacing(8);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("doFilterInput"));
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选客户端/角色，或回车搜索用户")));
    filterInput_->setClearButtonEnabled(true);
    filterBar->addWidget(filterInput_, 1);

    searchUsersBtn_ = new Button(quesail::trText(QStringLiteral("搜索用户")),
                                 QStringLiteral("doSearchUsersBtn"),
                                 QuickActionIcon::Search,
                                 this);
    filterBar->addWidget(searchUsersBtn_);

    root->addLayout(filterBar);

    // Main vertical splitter: Tabs above, JSON detail viewer below
    mainSplitter_ = new QSplitter(Qt::Vertical, this);
    mainSplitter_->setChildrenCollapsible(false);

    modeTabs_ = new QTabWidget(mainSplitter_);
    modeTabs_->setObjectName(QStringLiteral("doModeTabs"));

    primaryTable_ = new QTableWidget(modeTabs_);
    configureReadOnlyTable(
        primaryTable_,
        QStringLiteral("doPrimaryTable"),
        QStringList{
            QStringLiteral("Client ID"),
            quesail::trText(QStringLiteral("名称")),
            quesail::trText(QStringLiteral("协议")),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("公开客户端")),
            QStringLiteral("Root URL")
        });
    primaryTable_->setColumnWidth(0, 180);
    primaryTable_->setColumnWidth(1, 160);
    primaryTable_->setColumnWidth(2, 120);
    primaryTable_->setColumnWidth(3, 80);
    primaryTable_->setColumnWidth(4, 90);
    modeTabs_->addTab(primaryTable_, quesail::trText(QStringLiteral("客户端")));

    secondaryTable_ = new QTableWidget(modeTabs_);
    configureReadOnlyTable(
        secondaryTable_,
        QStringLiteral("doSecondaryTable"),
        QStringList{
            quesail::trText(QStringLiteral("用户名")),
            quesail::trText(QStringLiteral("邮箱")),
            quesail::trText(QStringLiteral("姓名")),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("邮箱已验证")),
            quesail::trText(QStringLiteral("创建时间"))
        });
    secondaryTable_->setColumnWidth(0, 150);
    secondaryTable_->setColumnWidth(1, 200);
    secondaryTable_->setColumnWidth(2, 140);
    secondaryTable_->setColumnWidth(3, 80);
    secondaryTable_->setColumnWidth(4, 90);
    modeTabs_->addTab(secondaryTable_, quesail::trText(QStringLiteral("用户")));

    rolesTable_ = new QTableWidget(modeTabs_);
    configureReadOnlyTable(
        rolesTable_,
        QStringLiteral("doRolesTable"),
        QStringList{
            quesail::trText(QStringLiteral("角色名")),
            quesail::trText(QStringLiteral("描述")),
            quesail::trText(QStringLiteral("复合角色")),
            quesail::trText(QStringLiteral("客户端角色"))
        });
    rolesTable_->setColumnWidth(0, 180);
    rolesTable_->setColumnWidth(1, 280);
    rolesTable_->setColumnWidth(2, 90);
    modeTabs_->addTab(rolesTable_, quesail::trText(QStringLiteral("角色")));

    oidcTable_ = new QTableWidget(modeTabs_);
    configureReadOnlyTable(
        oidcTable_,
        QStringLiteral("doOidcTable"),
        QStringList{
            quesail::trText(QStringLiteral("字段")),
            quesail::trText(QStringLiteral("地址"))
        });
    oidcTable_->setColumnWidth(0, 210);
    modeTabs_->addTab(oidcTable_, quesail::trText(QStringLiteral("OIDC 端点")));

    mainSplitter_->addWidget(modeTabs_);

    detailEdit_ = new QPlainTextEdit(mainSplitter_);
    detailEdit_->setObjectName(QStringLiteral("doDetailEdit"));
    detailEdit_->setProperty("i18nSkip", true);
    detailEdit_->setReadOnly(true);
    detailEdit_->setFont(makeMonospaceFont(font()));
    detailEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选择条目或切换到 OIDC 端点标签页以查看 JSON")));
    mainSplitter_->addWidget(detailEdit_);

    mainSplitter_->setStretchFactor(0, 3);
    mainSplitter_->setStretchFactor(1, 2);
    root->addWidget(mainSplitter_, 1);

    // Signals
    connect(refreshBtn_, &QToolButton::clicked, this, [this]() { refreshAll(); });
    connect(searchUsersBtn_, &QToolButton::clicked, this, [this]() { searchKeycloakUsers(); });
    connect(filterInput_, &QLineEdit::returnPressed, this, [this]() { searchKeycloakUsers(); });
    connect(filterInput_, &QLineEdit::textChanged, this, [this]() { applyKeycloakClientRoleFilter(); });
    connect(realmSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this]() {
                if (!kcPopulatingRealms_)
                    refreshKeycloak(false);
            });
    connect(modeTabs_, &QTabWidget::currentChanged, this, [this]() { updateKeycloakDetailFromActiveTab(); });
    connect(primaryTable_, &QTableWidget::itemSelectionChanged,
            this, [this]() { updateKeycloakDetailFromActiveTab(); });
    connect(secondaryTable_, &QTableWidget::itemSelectionChanged,
            this, [this]() { updateKeycloakDetailFromActiveTab(); });
    connect(rolesTable_, &QTableWidget::itemSelectionChanged,
            this, [this]() { updateKeycloakDetailFromActiveTab(); });
}

void DevopsPlatformWorkbenchPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (serverLabel_) {
        QPalette pal = serverLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        serverLabel_->setPalette(pal);
    }
    if (detailEdit_) {
        QPalette pal = detailEdit_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        detailEdit_->setPalette(pal);
    }
}

void DevopsPlatformWorkbenchPane::recolorTableStates() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    recolorSingleTable(primaryTable_, c);
    recolorSingleTable(secondaryTable_, c);
    recolorSingleTable(rolesTable_, c);
}

void DevopsPlatformWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(message);
    if (!tone.isEmpty())
        setStatusLabelTone(statusLabel_, tone);
}

void DevopsPlatformWorkbenchPane::updateActionStates() {
    if (isArgoCdMode()) {
        const bool hasSelection = !selectedArgoAppName().isEmpty();
        if (refreshBtn_)
            refreshBtn_->setEnabled(!argoAppsLoading_ && !argoActionBusy_);
        if (hardRefreshBtn_)
            hardRefreshBtn_->setEnabled(hasSelection && !argoAppsLoading_ && !argoActionBusy_);
        if (syncBtn_)
            syncBtn_->setEnabled(hasSelection && !argoAppsLoading_ && !argoActionBusy_);
    } else {
        if (refreshBtn_)
            refreshBtn_->setEnabled(!kcLoading_);
        if (searchUsersBtn_)
            searchUsersBtn_->setEnabled(!kcLoading_ && !kcUsersLoading_);
        if (realmSelect_)
            realmSelect_->setEnabled(!kcLoading_);
    }
}

void DevopsPlatformWorkbenchPane::refreshAll() {
    if (isArgoCdMode()) {
        refreshArgoCd();
    } else {
        refreshKeycloak(true);
    }
}

// ---------- Argo CD ----------

void DevopsPlatformWorkbenchPane::refreshArgoCd() {
    if (argoAppsLoading_)
        return;
    argoAppsLoading_ = true;
    const quint64 gen = ++argoAppsGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Argo CD 应用列表")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<DevopsPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "argocd",
        [self, profileCopy, gen]() {
            bool truncated = false;
            QString err;
            const QVector<quesail::ArgoCdApplication> apps =
                quesail::listArgoCdApplications(profileCopy, &truncated, &err);
            postToGui(self, [self, apps, truncated, err, gen]() {
                if (!self || gen != self->argoAppsGen_)
                    return;
                self->argoAppsLoading_ = false;
                if (!err.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("加载应用列表失败：%1")).arg(err),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                self->argoApps_ = apps;
                self->populateArgoAppsTable();
                const QString msg = truncated
                                        ? quesail::trText(QStringLiteral("已加载 %1 个应用（已达上限）")).arg(int(apps.size()))
                                        : quesail::trText(QStringLiteral("已加载 %1 个应用")).arg(int(apps.size()));
                self->setStatus(msg, QStringLiteral("success"));
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->argoAppsGen_)
                    return;
                self->argoAppsLoading_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("加载应用列表失败：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void DevopsPlatformWorkbenchPane::populateArgoAppsTable() {
    if (!primaryTable_)
        return;
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString();
    const QString syncFilter = syncFilterSelect_ ? syncFilterSelect_->currentData().toString() : QString();
    const QString healthFilter = healthFilterSelect_ ? healthFilterSelect_->currentData().toString() : QString();
    const QString previousApp = activeArgoAppName_;

    const bool prevBlocked = primaryTable_->blockSignals(true);
    primaryTable_->setUpdatesEnabled(false);
    primaryTable_->setRowCount(0);

    int rowToSelect = -1;
    int rowIdx = 0;
    for (int i = 0; i < int(argoApps_.size()); ++i) {
        const auto &app = argoApps_.at(i);
        if (!syncFilter.isEmpty() && app.syncStatus.compare(syncFilter, Qt::CaseInsensitive) != 0)
            continue;
        if (!healthFilter.isEmpty() && app.healthStatus.compare(healthFilter, Qt::CaseInsensitive) != 0)
            continue;
        if (!needle.isEmpty()) {
            const bool match = app.name.contains(needle, Qt::CaseInsensitive) ||
                               app.project.contains(needle, Qt::CaseInsensitive) ||
                               app.namespaceName.contains(needle, Qt::CaseInsensitive) ||
                               app.repoUrl.contains(needle, Qt::CaseInsensitive) ||
                               app.path.contains(needle, Qt::CaseInsensitive);
            if (!match)
                continue;
        }
        primaryTable_->insertRow(rowIdx);
        primaryTable_->setItem(rowIdx, 0, makeTextItem(app.name, app.name));
        primaryTable_->setItem(rowIdx, 1, makeTextItem(app.project));
        primaryTable_->setItem(rowIdx, 2, makeTextItem(app.namespaceName));
        primaryTable_->setItem(rowIdx, 3, makeTextItem(app.syncStatus, {}, app.syncStatus));
        primaryTable_->setItem(rowIdx, 4, makeTextItem(app.healthStatus, {}, app.healthStatus));
        primaryTable_->setItem(rowIdx, 5, makeTextItem(app.revision.left(12)));
        primaryTable_->setItem(rowIdx, 6, makeTextItem(joinRepoSource(app)));
        if (!previousApp.isEmpty() && app.name == previousApp)
            rowToSelect = rowIdx;
        ++rowIdx;
    }

    primaryTable_->setUpdatesEnabled(true);
    primaryTable_->blockSignals(prevBlocked);
    recolorTableStates();

    if (rowToSelect >= 0) {
        primaryTable_->selectRow(rowToSelect);
    } else if (primaryTable_->rowCount() > 0) {
        activeArgoAppName_.clear();
        updateActionStates();
    } else {
        activeArgoAppName_.clear();
        argoResources_.clear();
        populateArgoResourceTreeTable();
        if (detailEdit_)
            detailEdit_->clear();
        updateActionStates();
    }
}

void DevopsPlatformWorkbenchPane::populateArgoResourceTreeTable() {
    if (!secondaryTable_)
        return;
    secondaryTable_->setUpdatesEnabled(false);
    secondaryTable_->setRowCount(int(argoResources_.size()));
    for (int i = 0; i < int(argoResources_.size()); ++i) {
        const auto &node = argoResources_.at(i);
        secondaryTable_->setItem(i, 0, makeTextItem(node.kind));
        secondaryTable_->setItem(i, 1, makeTextItem(node.namespaceName));
        secondaryTable_->setItem(i, 2, makeTextItem(node.name));
        secondaryTable_->setItem(i, 3, makeTextItem(joinGroupVersion(node)));
        secondaryTable_->setItem(i, 4, makeTextItem(node.healthStatus, {}, node.healthStatus));
        secondaryTable_->setItem(i, 5, makeTextItem(node.parentRefsSummary));
        secondaryTable_->setItem(i, 6, makeTextItem(node.healthMessage));
    }
    secondaryTable_->setUpdatesEnabled(true);
    recolorTableStates();
}

const quesail::ArgoCdApplication *DevopsPlatformWorkbenchPane::selectedArgoApp() const {
    const QString name = selectedArgoAppName();
    if (name.isEmpty())
        return nullptr;
    for (int i = 0; i < int(argoApps_.size()); ++i) {
        if (argoApps_.at(i).name == name)
            return &argoApps_.at(i);
    }
    return nullptr;
}

QString DevopsPlatformWorkbenchPane::selectedArgoAppName() const {
    if (!primaryTable_)
        return {};
    const int row = primaryTable_->currentRow();
    if (row < 0)
        return {};
    const QTableWidgetItem *item = primaryTable_->item(row, 0);
    return item ? item->data(kRoleEntityKey).toString() : QString();
}

void DevopsPlatformWorkbenchPane::onArgoAppSelectionChanged() {
    const quesail::ArgoCdApplication *app = selectedArgoApp();
    if (!app) {
        activeArgoAppName_.clear();
        if (detailEdit_)
            detailEdit_->clear();
        updateActionStates();
        return;
    }
    activeArgoAppName_ = app->name;
    if (detailEdit_) {
        detailEdit_->setPlainText(QString::fromUtf8(quesail::formatDevopsJson(app->rawJson)));
    }
    updateActionStates();
    loadSelectedResourceTree();
}

void DevopsPlatformWorkbenchPane::loadSelectedResourceTree() {
    const QString appName = selectedArgoAppName();
    if (appName.isEmpty())
        return;
    argoTreeLoading_ = true;
    const quint64 gen = ++argoTreeGen_;
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<DevopsPlatformWorkbenchPane> self(this);

    QThread *worker = createGuardedThread(
        "argocd-tree",
        [self, profileCopy, appName, gen]() {
            bool truncated = false;
            QString err;
            const QVector<quesail::ArgoCdResourceNode> nodes =
                quesail::fetchArgoCdResourceTree(profileCopy, appName, &truncated, &err);
            postToGui(self, [self, nodes, truncated, err, gen, appName]() {
                if (!self || gen != self->argoTreeGen_)
                    return;
                self->argoTreeLoading_ = false;
                if (!err.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("加载资源树失败（%1）：%2")).arg(appName).arg(err),
                        QStringLiteral("error"));
                    return;
                }
                self->argoResources_ = nodes;
                self->populateArgoResourceTreeTable();
                if (truncated) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("已加载 %1 的 %2 个资源节点（已达上限）"))
                            .arg(appName)
                            .arg(int(nodes.size())),
                        QStringLiteral("muted"));
                }
            });
        },
        [self, gen, appName](const QString &err) {
            postToGui(self, [self, err, gen, appName]() {
                if (!self || gen != self->argoTreeGen_)
                    return;
                self->argoTreeLoading_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("加载资源树失败（%1）：%2")).arg(appName).arg(err),
                    QStringLiteral("error"));
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void DevopsPlatformWorkbenchPane::triggerHardRefreshSelected() {
    const QString appName = selectedArgoAppName();
    if (appName.isEmpty() || argoActionBusy_)
        return;
    argoActionBusy_ = true;
    const quint64 gen = ++argoActionGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在硬刷新应用：%1")).arg(appName), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<DevopsPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "argocd-refresh",
        [self, profileCopy, appName, gen]() {
            const quesail::ArgoCdActionResult result =
                quesail::refreshArgoCdApplication(profileCopy, appName, true);
            postToGui(self, [self, result, appName, gen]() {
                if (!self || gen != self->argoActionGen_)
                    return;
                self->argoActionBusy_ = false;
                if (!result.ok) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("硬刷新失败（%1）：%2")).arg(appName).arg(result.error),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                for (int i = 0; i < int(self->argoApps_.size()); ++i) {
                    if (self->argoApps_.at(i).name == appName) {
                        self->argoApps_[i].syncStatus = result.syncStatus;
                        self->argoApps_[i].healthStatus = result.healthStatus;
                        self->argoApps_[i].operationPhase = result.operationPhase;
                        self->argoApps_[i].message = result.message;
                        if (!result.rawJson.isEmpty())
                            self->argoApps_[i].rawJson = result.rawJson;
                        break;
                    }
                }
                self->populateArgoAppsTable();
                if (self->detailEdit_ && !result.rawJson.isEmpty())
                    self->detailEdit_->setPlainText(QString::fromUtf8(quesail::formatDevopsJson(result.rawJson)));
                self->setStatus(
                    quesail::trText(QStringLiteral("已硬刷新 %1（同步：%2，健康：%3）"))
                        .arg(appName)
                        .arg(result.syncStatus)
                        .arg(result.healthStatus),
                    QStringLiteral("success"));
                self->updateActionStates();
                self->loadSelectedResourceTree();
            });
        },
        [self, appName, gen](const QString &err) {
            postToGui(self, [self, appName, err, gen]() {
                if (!self || gen != self->argoActionGen_)
                    return;
                self->argoActionBusy_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("硬刷新失败（%1）：%2")).arg(appName).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void DevopsPlatformWorkbenchPane::triggerSyncSelected() {
    const quesail::ArgoCdApplication *app = selectedArgoApp();
    if (!app || argoActionBusy_)
        return;
    const QString appName = app->name;

    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(quesail::trText(QStringLiteral("确认同步 Argo CD 应用")));
    box.setText(quesail::trText(QStringLiteral("确定要手动同步应用 %1 吗？")).arg(appName));
    box.setInformativeText(
        quesail::trText(QStringLiteral("项目：%1\n命名空间：%2\n当前同步状态：%3"))
            .arg(app->project)
            .arg(app->namespaceName)
            .arg(app->syncStatus));
    QPushButton *confirmBtn = box.addButton(quesail::trText(QStringLiteral("确认同步")), QMessageBox::AcceptRole);
    box.addButton(quesail::trText(QStringLiteral("取消")), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != confirmBtn)
        return;

    executeArgoCdSync(appName);
}

void DevopsPlatformWorkbenchPane::executeArgoCdSync(const QString &appName) {
    argoActionBusy_ = true;
    const quint64 gen = ++argoActionGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在触发同步：%1")).arg(appName), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<DevopsPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "argocd-sync",
        [self, profileCopy, appName, gen]() {
            const quesail::ArgoCdActionResult result =
                quesail::syncArgoCdApplication(profileCopy, appName, false, false);
            postToGui(self, [self, result, appName, gen]() {
                if (!self || gen != self->argoActionGen_)
                    return;
                self->argoActionBusy_ = false;
                if (!result.ok) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("同步失败（%1）：%2")).arg(appName).arg(result.error),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                if (self->detailEdit_ && !result.rawJson.isEmpty())
                    self->detailEdit_->setPlainText(QString::fromUtf8(quesail::formatDevopsJson(result.rawJson)));
                self->setStatus(
                    quesail::trText(QStringLiteral("已触发同步：%1")).arg(appName),
                    QStringLiteral("success"));
                self->updateActionStates();
                self->refreshArgoCd();
            });
        },
        [self, appName, gen](const QString &err) {
            postToGui(self, [self, appName, err, gen]() {
                if (!self || gen != self->argoActionGen_)
                    return;
                self->argoActionBusy_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("同步失败（%1）：%2")).arg(appName).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

// ---------- Keycloak ----------

QString DevopsPlatformWorkbenchPane::currentKeycloakRealm() const {
    if (realmSelect_) {
        const QString data = realmSelect_->currentData().toString().trimmed();
        if (!data.isEmpty())
            return data;
        const QString text = realmSelect_->currentText().trimmed();
        if (!text.isEmpty())
            return text;
    }
    return quesail::resolveKeycloakRealm(profile_);
}

void DevopsPlatformWorkbenchPane::refreshKeycloak(bool reloadRealms) {
    if (kcLoading_)
        return;
    kcLoading_ = true;
    const quint64 gen = ++kcGen_;
    const QString targetRealm = currentKeycloakRealm();
    const QString userSearch = filterInput_ ? filterInput_->text().trimmed() : QString();
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Keycloak Realm：%1")).arg(targetRealm),
              QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<DevopsPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "keycloak",
        [self, profileCopy, reloadRealms, targetRealm, userSearch, gen]() {
            QString tokenErr;
            // Token stays strictly local to this worker thread.
            const QString token = quesail::exchangeKeycloakAccessToken(profileCopy, &tokenErr);

            QVector<quesail::KeycloakRealmInfo> realms;
            QString realmsErr;
            if (reloadRealms && tokenErr.isEmpty() && !token.isEmpty()) {
                realms = quesail::listKeycloakRealms(profileCopy, token, &realmsErr);
            }

            const quesail::KeycloakOidcDiscovery oidc =
                quesail::fetchKeycloakOidcDiscovery(profileCopy, targetRealm);

            QVector<quesail::KeycloakClientInfo> clients;
            QVector<quesail::KeycloakUserInfo> users;
            QVector<quesail::KeycloakRoleInfo> roles;
            QString dataErr;

            if (tokenErr.isEmpty() && !token.isEmpty()) {
                QString clientsErr;
                clients = quesail::listKeycloakClients(profileCopy, targetRealm, token, nullptr, &clientsErr);
                QString usersErr;
                users = quesail::listKeycloakUsers(profileCopy, targetRealm, userSearch, token, nullptr, &usersErr);
                QString rolesErr;
                roles = quesail::listKeycloakRoles(profileCopy, targetRealm, token, nullptr, &rolesErr);
                if (!clientsErr.isEmpty())
                    dataErr = clientsErr;
                else if (!usersErr.isEmpty())
                    dataErr = usersErr;
                else if (!rolesErr.isEmpty())
                    dataErr = rolesErr;
            }

            postToGui(self, [self, reloadRealms, realms, realmsErr, oidc, clients, users, roles,
                             tokenErr, dataErr, targetRealm, gen]() {
                if (!self || gen != self->kcGen_)
                    return;
                self->kcLoading_ = false;
                if (reloadRealms && !realms.isEmpty()) {
                    self->kcRealms_ = realms;
                    self->populateKeycloakRealms();
                }
                self->kcOidc_ = oidc;
                self->kcClients_ = clients;
                self->kcUsers_ = users;
                self->kcRoles_ = roles;
                self->populateKeycloakOidcTable();
                self->populateKeycloakClientsTable();
                self->populateKeycloakUsersTable();
                self->populateKeycloakRolesTable();
                self->updateKeycloakDetailFromActiveTab();

                if (!tokenErr.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("Keycloak 认证失败：%1")).arg(tokenErr),
                        QStringLiteral("error"));
                } else if (!dataErr.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("部分数据加载失败：%1")).arg(dataErr),
                        QStringLiteral("error"));
                } else if (!oidc.ok) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("OIDC Discovery 失败：%1")).arg(oidc.error),
                        QStringLiteral("warning"));
                } else if (reloadRealms && !realmsErr.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("已加载 %1（Realm 列表受限）")).arg(targetRealm),
                        QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("已加载 %1：%2 个客户端、%3 个用户、%4 个角色"))
                            .arg(targetRealm)
                            .arg(int(clients.size()))
                            .arg(int(users.size()))
                            .arg(int(roles.size())),
                        QStringLiteral("success"));
                }
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->kcGen_)
                    return;
                self->kcLoading_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("加载 Keycloak 失败：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void DevopsPlatformWorkbenchPane::searchKeycloakUsers() {
    if (!isKeycloakMode() || kcUsersLoading_)
        return;
    kcUsersLoading_ = true;
    const quint64 gen = ++kcUsersGen_;
    const QString targetRealm = currentKeycloakRealm();
    const QString query = filterInput_ ? filterInput_->text().trimmed() : QString();
    updateActionStates();
    if (modeTabs_ && secondaryTable_)
        modeTabs_->setCurrentWidget(secondaryTable_);
    setStatus(quesail::trText(QStringLiteral("正在搜索用户")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<DevopsPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "keycloak-users",
        [self, profileCopy, targetRealm, query, gen]() {
            QString err;
            const QVector<quesail::KeycloakUserInfo> users =
                quesail::listKeycloakUsers(profileCopy, targetRealm, query, QString(), nullptr, &err);
            postToGui(self, [self, users, err, targetRealm, gen]() {
                if (!self || gen != self->kcUsersGen_)
                    return;
                self->kcUsersLoading_ = false;
                if (!err.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("搜索用户失败：%1")).arg(err),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                self->kcUsers_ = users;
                self->populateKeycloakUsersTable();
                self->updateKeycloakDetailFromActiveTab();
                self->setStatus(
                    quesail::trText(QStringLiteral("已在 %1 中找到 %2 个用户"))
                        .arg(targetRealm)
                        .arg(int(users.size())),
                    QStringLiteral("success"));
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->kcUsersGen_)
                    return;
                self->kcUsersLoading_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("搜索用户失败：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void DevopsPlatformWorkbenchPane::populateKeycloakRealms() {
    if (!realmSelect_)
        return;
    const QString prev = currentKeycloakRealm();
    kcPopulatingRealms_ = true;
    realmSelect_->clear();
    int selectedIdx = 0;
    for (int i = 0; i < int(kcRealms_.size()); ++i) {
        const auto &r = kcRealms_.at(i);
        const QString label = r.displayName.isEmpty() ? r.realm : r.realm + QStringLiteral(" (") + r.displayName + QLatin1Char(')');
        realmSelect_->addItem(label, r.realm);
        if (r.realm == prev)
            selectedIdx = i;
    }
    if (realmSelect_->count() == 0) {
        realmSelect_->addItem(prev, prev);
    } else {
        realmSelect_->setCurrentIndex(selectedIdx);
    }
    kcPopulatingRealms_ = false;
}

void DevopsPlatformWorkbenchPane::populateKeycloakClientsTable() {
    if (!primaryTable_)
        return;
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString();
    const bool prevBlocked = primaryTable_->blockSignals(true);
    primaryTable_->setUpdatesEnabled(false);
    primaryTable_->setRowCount(0);

    int rowIdx = 0;
    for (int i = 0; i < int(kcClients_.size()); ++i) {
        const auto &cl = kcClients_.at(i);
        if (!needle.isEmpty() &&
            !cl.clientId.contains(needle, Qt::CaseInsensitive) &&
            !cl.name.contains(needle, Qt::CaseInsensitive) &&
            !cl.protocol.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        primaryTable_->insertRow(rowIdx);
        primaryTable_->setItem(rowIdx, 0, makeTextItem(cl.clientId, cl.id, {}, cl.rawJson));
        primaryTable_->setItem(rowIdx, 1, makeTextItem(cl.name));
        primaryTable_->setItem(rowIdx, 2, makeTextItem(cl.protocol));
        primaryTable_->setItem(
            rowIdx, 3,
            makeTextItem(cl.enabled ? quesail::trText(QStringLiteral("已启用")) : quesail::trText(QStringLiteral("已禁用")),
                         {}, cl.enabled ? QStringLiteral("enabled") : QStringLiteral("disabled")));
        primaryTable_->setItem(rowIdx, 4, makeTextItem(cl.publicClient ? QStringLiteral("true") : QStringLiteral("false")));
        primaryTable_->setItem(rowIdx, 5, makeTextItem(cl.rootUrl));
        ++rowIdx;
    }
    primaryTable_->setUpdatesEnabled(true);
    primaryTable_->blockSignals(prevBlocked);
    recolorTableStates();
}

void DevopsPlatformWorkbenchPane::populateKeycloakUsersTable() {
    if (!secondaryTable_)
        return;
    const bool prevBlocked = secondaryTable_->blockSignals(true);
    secondaryTable_->setUpdatesEnabled(false);
    secondaryTable_->setRowCount(int(kcUsers_.size()));
    for (int i = 0; i < int(kcUsers_.size()); ++i) {
        const auto &u = kcUsers_.at(i);
        const QString fullName = (u.firstName + QLatin1Char(' ') + u.lastName).trimmed();
        secondaryTable_->setItem(i, 0, makeTextItem(u.username, u.id, {}, u.rawJson));
        secondaryTable_->setItem(i, 1, makeTextItem(u.email));
        secondaryTable_->setItem(i, 2, makeTextItem(fullName));
        secondaryTable_->setItem(
            i, 3,
            makeTextItem(u.enabled ? quesail::trText(QStringLiteral("已启用")) : quesail::trText(QStringLiteral("已禁用")),
                         {}, u.enabled ? QStringLiteral("enabled") : QStringLiteral("disabled")));
        secondaryTable_->setItem(i, 4, makeTextItem(u.emailVerified ? QStringLiteral("true") : QStringLiteral("false")));
        secondaryTable_->setItem(i, 5, makeTextItem(formatTimestampMs(u.createdTimestampMs)));
    }
    secondaryTable_->setUpdatesEnabled(true);
    secondaryTable_->blockSignals(prevBlocked);
    recolorTableStates();
}

void DevopsPlatformWorkbenchPane::populateKeycloakRolesTable() {
    if (!rolesTable_)
        return;
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString();
    const bool prevBlocked = rolesTable_->blockSignals(true);
    rolesTable_->setUpdatesEnabled(false);
    rolesTable_->setRowCount(0);

    int rowIdx = 0;
    for (int i = 0; i < int(kcRoles_.size()); ++i) {
        const auto &role = kcRoles_.at(i);
        if (!needle.isEmpty() &&
            !role.name.contains(needle, Qt::CaseInsensitive) &&
            !role.description.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        rolesTable_->insertRow(rowIdx);
        rolesTable_->setItem(rowIdx, 0, makeTextItem(role.name, role.id, {}, role.rawJson));
        rolesTable_->setItem(rowIdx, 1, makeTextItem(role.description));
        rolesTable_->setItem(rowIdx, 2, makeTextItem(role.composite ? QStringLiteral("true") : QStringLiteral("false")));
        rolesTable_->setItem(rowIdx, 3, makeTextItem(role.clientRole ? QStringLiteral("true") : QStringLiteral("false")));
        ++rowIdx;
    }
    rolesTable_->setUpdatesEnabled(true);
    rolesTable_->blockSignals(prevBlocked);
}

void DevopsPlatformWorkbenchPane::populateKeycloakOidcTable() {
    if (!oidcTable_)
        return;
    oidcTable_->setUpdatesEnabled(false);
    oidcTable_->setRowCount(0);

    const QVector<QPair<QString, QString>> entries = {
        {QStringLiteral("issuer"), kcOidc_.issuer},
        {QStringLiteral("authorization_endpoint"), kcOidc_.authorizationEndpoint},
        {QStringLiteral("token_endpoint"), kcOidc_.tokenEndpoint},
        {QStringLiteral("userinfo_endpoint"), kcOidc_.userinfoEndpoint},
        {QStringLiteral("jwks_uri"), kcOidc_.jwksUri},
        {QStringLiteral("end_session_endpoint"), kcOidc_.endSessionEndpoint}
    };
    for (int i = 0; i < int(entries.size()); ++i) {
        oidcTable_->insertRow(i);
        oidcTable_->setItem(i, 0, makeTextItem(entries.at(i).first));
        oidcTable_->setItem(i, 1, makeTextItem(entries.at(i).second));
    }
    oidcTable_->setUpdatesEnabled(true);
}

void DevopsPlatformWorkbenchPane::applyKeycloakClientRoleFilter() {
    populateKeycloakClientsTable();
    populateKeycloakRolesTable();
}

void DevopsPlatformWorkbenchPane::updateKeycloakDetailFromActiveTab() {
    if (!detailEdit_ || !modeTabs_)
        return;
    QWidget *current = modeTabs_->currentWidget();
    if (current == oidcTable_) {
        detailEdit_->setPlainText(QString::fromUtf8(kcOidc_.rawJson));
        return;
    }
    auto *table = qobject_cast<QTableWidget *>(current);
    if (!table) {
        detailEdit_->clear();
        return;
    }
    const int row = table->currentRow();
    if (row < 0) {
        detailEdit_->clear();
        return;
    }
    const QTableWidgetItem *item = table->item(row, 0);
    if (!item) {
        detailEdit_->clear();
        return;
    }
    const QByteArray raw = item->data(kRoleRawJson).toByteArray();
    detailEdit_->setPlainText(QString::fromUtf8(quesail::formatDevopsJson(raw)));
}

} // namespace quesail::ui
