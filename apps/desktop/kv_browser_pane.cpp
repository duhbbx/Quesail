// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "kv_browser_pane.hpp"
#include "kv_browser_export.hpp"
#include "config_governance_dialogs.hpp"
#include "config_watch_panel.hpp"
#include "quesail/config_watch_ops.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "query_session_controller.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace {
constexpr int kRoleFullKey = Qt::UserRole + 1;
constexpr int kRoleGroup = Qt::UserRole + 2;
constexpr int kRoleIsLeaf = Qt::UserRole + 3;
} // namespace

namespace quesail {
namespace {

QString compactJson(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

} // namespace

bool supportsKvBrowser(DatabaseKind kind) {
    return isEtcd(kind) ||
           kind == DatabaseKind::ZooKeeper ||
           kind == DatabaseKind::Consul ||
           kind == DatabaseKind::Nacos ||
           kind == DatabaseKind::Apollo ||
           kind == DatabaseKind::HashiCorpVault ||
           kind == DatabaseKind::Memcached ||
           isLocalKvDatabase(kind);
}

QString kvListCommandJson(DatabaseKind kind, const QString &prefix, const QString &namespaceId) {
    const QString p = prefix.trimmed();
    if (kind == DatabaseKind::Apollo) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("items")},
            {QStringLiteral("appId"), namespaceId},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
            {QStringLiteral("namespaceName"), p.isEmpty() ? QStringLiteral("application") : p},
        });
    }
    if (kind == DatabaseKind::Nacos) {
        QJsonObject obj{{QStringLiteral("operation"), QStringLiteral("configs")}};
        if (!namespaceId.isEmpty())
            obj.insert(QStringLiteral("namespaceId"), namespaceId);
        if (!p.isEmpty())
            obj.insert(QStringLiteral("dataId"), p);
        return compactJson(obj);
    }
    if (kind == DatabaseKind::ZooKeeper) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("children")},
            {QStringLiteral("path"), p.isEmpty() ? QStringLiteral("/") : p},
        });
    }
    return compactJson(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("list")},
        {QStringLiteral("prefix"), p},
    });
}

QString kvGetCommandJson(DatabaseKind kind, const QString &key, const QString &group, const QString &namespaceId) {
    if (kind == DatabaseKind::Apollo) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("item")},
            {QStringLiteral("appId"), namespaceId},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
            {QStringLiteral("namespaceName"), group.isEmpty() ? QStringLiteral("application") : group},
            {QStringLiteral("key"), key},
        });
    }
    if (kind == DatabaseKind::Nacos) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("config")},
            {QStringLiteral("dataId"), key},
            {QStringLiteral("group"), group.isEmpty() ? QStringLiteral("DEFAULT_GROUP") : group},
        };
        if (!namespaceId.isEmpty())
            obj.insert(QStringLiteral("namespaceId"), namespaceId);
        return compactJson(obj);
    }
    if (kind == DatabaseKind::ZooKeeper) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("get")},
            {QStringLiteral("path"), key},
        });
    }
    return compactJson(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("get")},
        {QStringLiteral("key"), key},
    });
}

QString kvPutCommandJson(DatabaseKind kind, const QString &key, const QString &value, const QString &group, const QString &namespaceId) {
    if (kind == DatabaseKind::Apollo) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("updateItem")},
            {QStringLiteral("appId"), namespaceId},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
            {QStringLiteral("namespaceName"), group.isEmpty() ? QStringLiteral("application") : group},
            {QStringLiteral("key"), key},
            {QStringLiteral("value"), value},
        });
    }
    if (kind == DatabaseKind::Nacos) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("publishConfig")},
            {QStringLiteral("dataId"), key},
            {QStringLiteral("group"), group.isEmpty() ? QStringLiteral("DEFAULT_GROUP") : group},
            {QStringLiteral("content"), value},
        };
        if (!namespaceId.isEmpty())
            obj.insert(QStringLiteral("namespaceId"), namespaceId);
        return compactJson(obj);
    }
    if (kind == DatabaseKind::ZooKeeper) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("set")},
            {QStringLiteral("path"), key},
            {QStringLiteral("value"), value},
        });
    }
    return compactJson(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("put")},
        {QStringLiteral("key"), key},
        {QStringLiteral("value"), value},
    });
}

QString kvDeleteCommandJson(DatabaseKind kind, const QString &key, const QString &group, const QString &namespaceId) {
    if (kind == DatabaseKind::Apollo) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("deleteItem")},
            {QStringLiteral("appId"), namespaceId},
            {QStringLiteral("env"), QStringLiteral("DEV")},
            {QStringLiteral("cluster"), QStringLiteral("default")},
            {QStringLiteral("namespaceName"), group.isEmpty() ? QStringLiteral("application") : group},
            {QStringLiteral("key"), key},
        });
    }
    if (kind == DatabaseKind::Nacos) {
        QJsonObject obj{
            {QStringLiteral("operation"), QStringLiteral("deleteConfig")},
            {QStringLiteral("dataId"), key},
            {QStringLiteral("group"), group.isEmpty() ? QStringLiteral("DEFAULT_GROUP") : group},
        };
        if (!namespaceId.isEmpty())
            obj.insert(QStringLiteral("namespaceId"), namespaceId);
        return compactJson(obj);
    }
    if (kind == DatabaseKind::ZooKeeper) {
        return compactJson(QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("delete")},
            {QStringLiteral("path"), key},
        });
    }
    return compactJson(QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("delete")},
        {QStringLiteral("key"), key},
    });
}

QVector<KvTreeEntry> parseKvListResult(DatabaseKind, const QueryResult &result) {
    QVector<KvTreeEntry> out;
    if (result.columns.isEmpty() || result.rows.isEmpty())
        return out;
    int keyCol = -1, groupCol = -1, valCol = -1, metaCol = -1;
    for (int c = 0; c < result.columns.size(); ++c) {
        const QString col = result.columns.at(c).toLower();
        if (keyCol < 0 && (col == QLatin1String("key") || col == QLatin1String("path") ||
                           col == QLatin1String("dataid") || col == QLatin1String("name")))
            keyCol = c;
        else if (groupCol < 0 && col == QLatin1String("group"))
            groupCol = c;
        else if (valCol < 0 && (col == QLatin1String("value") || col == QLatin1String("content")))
            valCol = c;
        else if (metaCol < 0 && (col == QLatin1String("version") || col == QLatin1String("revision") ||
                                 col == QLatin1String("modrevision") || col == QLatin1String("type")))
            metaCol = c;
    }
    if (keyCol < 0)
        keyCol = 0;
    out.reserve(result.rows.size());
    for (const auto &row : result.rows) {
        if (keyCol >= row.size())
            continue;
        KvTreeEntry entry;
        entry.fullKey = row.at(keyCol).toString();
        if (entry.fullKey.isEmpty())
            continue;
        if (groupCol >= 0 && groupCol < row.size())
            entry.group = row.at(groupCol).toString();
        if (valCol >= 0 && valCol < row.size())
            entry.valuePreview = row.at(valCol).toString();
        if (metaCol >= 0 && metaCol < row.size())
            entry.meta = row.at(metaCol).toString();
        out.push_back(std::move(entry));
    }
    return out;
}

QStringList splitKvTreeSegments(DatabaseKind kind, const KvTreeEntry &entry) {
    if (kind == DatabaseKind::Nacos) {
        const QString grp = entry.group.isEmpty() ? QStringLiteral("DEFAULT_GROUP") : entry.group;
        return QStringList{grp, entry.fullKey};
    }
    const QStringList raw = entry.fullKey.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (raw.isEmpty())
        return QStringList{entry.fullKey};
    return raw;
}

} // namespace quesail

KvBrowserPane::KvBrowserPane(const quesail::ConnectionProfile &profile,
                             quesail::QueryService &service,
                             ResolveProfile resolveProfile,
                             std::function<void(const QString &)> openQueryDraft,
                             std::function<void()> onCatalogMutated,
                             QWidget *parent)
    : WorkspacePane(parent),
      driverKind_(profile.driver),
      service_(&service),
      resolveProfile_(std::move(resolveProfile)),
      openQueryDraft_(std::move(openQueryDraft)),
      onCatalogMutated_(std::move(onCatalogMutated)),
      sessionId_(QuerySessionController::createLocalResultSessionId()),
      watchSessionId_(QuerySessionController::createLocalResultSessionId()),
      connectionName_(profile.name),
      namespaceId_(profile.database.trimmed()),
      readOnly_(profile.readOnly) {
    profileId = profile.id;
    database = profile.database;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("kvBrowserPane"));

    setupUi();

    if (service_) {
        connect(service_, &quesail::QueryService::completed,
                this, &KvBrowserPane::handleOutcome);
    }
    quesail::ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();
    updateControls();
}

KvBrowserPane::~KvBrowserPane() {
    disconnect();
}

void KvBrowserPane::setupUi() {
    using Icon = quesail::ui::QuickActionIcon;
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *header = new QHBoxLayout;
    quesail::ui::compactToolbarRow(header, 0, 0, 0);

    titleLabel_ = new QLabel(connectionName_, this);
    titleLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);
    header->addWidget(titleLabel_);

    engineBadge_ = quesail::ui::makeBadgeLabel(quesail::databaseKindName(driverKind_), QStringLiteral("default"));
    engineBadge_->setObjectName(QStringLiteral("kvEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    header->addWidget(engineBadge_);
    header->addSpacing(8);

    prefixInput_ = new quesail::ui::TextInput(this);
    prefixInput_->setObjectName(QStringLiteral("kvPrefixInput"));
    prefixInput_->setPlaceholderText(driverKind_ == quesail::DatabaseKind::Nacos
        ? quesail::trText(QStringLiteral("按 dataId 前缀筛选…"))
        : quesail::trText(QStringLiteral("按路径前缀加载，例如 /app/…")));
    prefixInput_->setText(driverKind_ == quesail::DatabaseKind::ZooKeeper ? QStringLiteral("/") : QString{});
    prefixInput_->setMaximumWidth(280);
    header->addWidget(prefixInput_);

    refreshBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")), QStringLiteral("kvRefreshBtn"), Icon::Refresh, this);
    newKeyBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("新建键")), QStringLiteral("kvNewKeyBtn"), Icon::Add, this);
    exportBatchBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("批量导出")), QStringLiteral("kvExportBatchBtn"), Icon::Export, this);
    auto *exportMenu = quesail::ui::attachToolbarMenu(exportBatchBtn_);
    quesail::ui::addIconAction(*exportMenu, Icon::Document, quesail::trText(QStringLiteral("导出为 JSON")), this, [this] {
        openBatchExportDialog(quesail::KvExportFormat::Json);
    })->setObjectName(QStringLiteral("kvExportJsonAction"));
    quesail::ui::addIconAction(*exportMenu, Icon::Document, quesail::trText(QStringLiteral("导出为 YAML")), this, [this] {
        openBatchExportDialog(quesail::KvExportFormat::Yaml);
    })->setObjectName(QStringLiteral("kvExportYamlAction"));
    quesail::ui::addIconAction(*exportMenu, Icon::Document, quesail::trText(QStringLiteral("导出为 Properties")), this, [this] {
        openBatchExportDialog(quesail::KvExportFormat::Properties);
    })->setObjectName(QStringLiteral("kvExportPropertiesAction"));
    openCmdBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("原始命令")), QStringLiteral("kvOpenCommandBtn"), Icon::Query, this);
    watchToggleBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("实时监听")), QStringLiteral("kvWatchToggleBtn"), Icon::Tasks, this);
    watchToggleBtn_->setCheckable(true);
    header->addWidget(refreshBtn_);
    header->addWidget(newKeyBtn_);
    header->addWidget(exportBatchBtn_);
    header->addWidget(watchToggleBtn_);

    if (driverKind_ == quesail::DatabaseKind::Nacos || driverKind_ == quesail::DatabaseKind::Apollo) {
        historyBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("版本历史")), QStringLiteral("kvHistoryBtn"), Icon::Undo, this);
        header->addWidget(historyBtn_);
    }
    if (driverKind_ == quesail::DatabaseKind::Nacos || driverKind_ == quesail::DatabaseKind::Consul) {
        serviceGovBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("服务治理")), QStringLiteral("kvServiceGovBtn"), Icon::Network, this);
        header->addWidget(serviceGovBtn_);
    }
    if (quesail::isEtcd(driverKind_)) {
        etcdLeaseBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("租约与快照")), QStringLiteral("kvEtcdLeaseBtn"), Icon::Backup, this);
        header->addWidget(etcdLeaseBtn_);
    }
    if (driverKind_ == quesail::DatabaseKind::ZooKeeper) {
        zkAclBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("节点 ACL")), QStringLiteral("kvZkAclBtn"), Icon::Protection, this);
        header->addWidget(zkAclBtn_);
    }
    header->addStretch();
    header->addWidget(openCmdBtn_);
    root->addLayout(header);

    auto *mainVSplitter = new QSplitter(Qt::Vertical, this);
    mainVSplitter->setChildrenCollapsible(false);

    auto *splitter = new QSplitter(Qt::Horizontal, mainVSplitter);
    splitter->setChildrenCollapsible(false);

    auto *leftHost = new QWidget(splitter);
    auto *leftLayout = new QVBoxLayout(leftHost);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(6);

    filterInput_ = new quesail::ui::TextInput(leftHost);
    filterInput_->setObjectName(QStringLiteral("kvFilterInput"));
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("过滤已加载键…")));
    leftLayout->addWidget(filterInput_);

    keyTree_ = new QTreeWidget(leftHost);
    keyTree_->setObjectName(QStringLiteral("kvKeyTree"));
    keyTree_->setColumnCount(2);
    keyTree_->setHeaderLabels(QStringList{quesail::trText(QStringLiteral("键 / 路径")), quesail::trText(QStringLiteral("元数据"))});
    keyTree_->header()->setStretchLastSection(false);
    keyTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    keyTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    leftLayout->addWidget(keyTree_, 1);
    splitter->addWidget(leftHost);

    auto *rightHost = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightHost);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(6);

    auto *valHeader = new QHBoxLayout;
    quesail::ui::compactToolbarRow(valHeader, 0, 0, 0);
    selectedKeyLabel_ = new QLabel(quesail::trText(QStringLiteral("未选择键")), rightHost);
    selectedKeyLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(selectedKeyLabel_, 0, true);
    valHeader->addWidget(selectedKeyLabel_, 1);

    metaLabel_ = new QLabel(rightHost);
    metaLabel_->setProperty("muted", true);
    metaLabel_->setProperty("i18nSkip", true);
    valHeader->addWidget(metaLabel_);
    rightLayout->addLayout(valHeader);

    auto *valTools = new QHBoxLayout;
    quesail::ui::compactToolbarRow(valTools, 0, 0, 0);
    formatJsonBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("格式化 JSON")), QStringLiteral("kvFormatJsonBtn"), Icon::Format, rightHost);
    compareBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("对比")), QStringLiteral("kvCompareBtn"), Icon::Compare, rightHost);
    copyValueBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制值")), QStringLiteral("kvCopyValueBtn"), Icon::Copy, rightHost);
    saveBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("保存修改")), QStringLiteral("kvSaveBtn"), Icon::Save, rightHost);
    deleteBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("删除键")), QStringLiteral("kvDeleteBtn"), Icon::Remove, rightHost);
    valTools->addWidget(formatJsonBtn_);
    valTools->addWidget(compareBtn_);
    valTools->addWidget(copyValueBtn_);
    valTools->addStretch();
    valTools->addWidget(saveBtn_);
    valTools->addWidget(deleteBtn_);
    rightLayout->addLayout(valTools);

    valueEditor_ = new QPlainTextEdit(rightHost);
    valueEditor_->setObjectName(QStringLiteral("kvValueEditor"));
    valueEditor_->setReadOnly(readOnly_);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    valueEditor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    valueEditor_->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
    rightLayout->addWidget(valueEditor_, 1);
    splitter->addWidget(rightHost);

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    mainVSplitter->addWidget(splitter);

    watchPanel_ = new ConfigWatchPanel(driverKind_, mainVSplitter);
    watchPanel_->setPollCallback([this](const QString &prefix) {
        const QString p = prefix.isEmpty() ? currentPrefix() : prefix;
        submitRawCommand(watchSessionId_, quesail::buildConfigWatchCommand(driverKind_, p, 0, namespaceId_));
    });
    watchPanel_->setVisible(false);
    mainVSplitter->addWidget(watchPanel_);
    mainVSplitter->setStretchFactor(0, 3);
    mainVSplitter->setStretchFactor(1, 1);
    root->addWidget(mainVSplitter, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("点击“刷新”加载键空间")), this);
    statusLabel_->setObjectName(QStringLiteral("kvStatusLabel"));
    statusLabel_->setProperty("muted", true);
    root->addWidget(statusLabel_);

    connect(refreshBtn_, &QToolButton::clicked, this, &KvBrowserPane::refreshKeys);
    connect(prefixInput_, &QLineEdit::returnPressed, this, &KvBrowserPane::refreshKeys);
    connect(filterInput_, &QLineEdit::textChanged, this, &KvBrowserPane::applyFilter);
    connect(keyTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *cur) { selectTreeItem(cur); });
    connect(newKeyBtn_, &QToolButton::clicked, this, &KvBrowserPane::createNewKey);
    connect(openCmdBtn_, &QToolButton::clicked, this, [this] {
        if (openQueryDraft_)
            openQueryDraft_(quesail::kvListCommandJson(driverKind_, currentPrefix(), namespaceId_));
    });
    connect(formatJsonBtn_, &QToolButton::clicked, this, &KvBrowserPane::formatValueAsJson);
    connect(compareBtn_, &QToolButton::clicked, this, &KvBrowserPane::openConfigDiffDialog);
    connect(copyValueBtn_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(valueEditor_->toPlainText());
    });
    connect(saveBtn_, &QToolButton::clicked, this, &KvBrowserPane::saveCurrentValue);
    connect(deleteBtn_, &QToolButton::clicked, this, &KvBrowserPane::deleteCurrentKey);
    connect(watchToggleBtn_, &QToolButton::clicked, this, &KvBrowserPane::toggleWatchPanel);
    if (historyBtn_)
        connect(historyBtn_, &QToolButton::clicked, this, &KvBrowserPane::openRevisionHistoryDialog);
    if (serviceGovBtn_)
        connect(serviceGovBtn_, &QToolButton::clicked, this, &KvBrowserPane::openServiceGovernanceDialog);
    if (etcdLeaseBtn_)
        connect(etcdLeaseBtn_, &QToolButton::clicked, this, &KvBrowserPane::openEtcdLeaseDialog);
    if (zkAclBtn_)
        connect(zkAclBtn_, &QToolButton::clicked, this, &KvBrowserPane::openZkAclDialog);
}

void KvBrowserPane::refreshThemeStyles() {
    if (!engineBadge_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    engineBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:1px 8px; }")
            .arg(c.bgSubtle, c.textSecondary, c.border));
}

void KvBrowserPane::updateControls() {
    const bool busy = pendingOp_ != PendingOp::None;
    const bool hasKey = !selectedKey_.isEmpty();
    refreshBtn_->setEnabled(!busy);
    newKeyBtn_->setEnabled(!busy && !readOnly_);
    if (exportBatchBtn_)
        exportBatchBtn_->setEnabled(!allEntries_.isEmpty());
    saveBtn_->setEnabled(!busy && !readOnly_ && hasKey);
    deleteBtn_->setEnabled(!busy && !readOnly_ && hasKey);
    formatJsonBtn_->setEnabled(hasKey);
    if (historyBtn_)
        historyBtn_->setEnabled(hasKey);
    if (zkAclBtn_)
        zkAclBtn_->setEnabled(hasKey || !currentPrefix().isEmpty());
    if (compareBtn_)
        compareBtn_->setEnabled(hasKey || allEntries_.size() >= 2);
    copyValueBtn_->setEnabled(hasKey);
    valueEditor_->setReadOnly(readOnly_ || !hasKey);
}

QString KvBrowserPane::currentPrefix() const {
    return prefixInput_ ? prefixInput_->text().trimmed() : QString{};
}

void KvBrowserPane::refreshKeys() {
    submitCommand(PendingOp::List, quesail::kvListCommandJson(driverKind_, currentPrefix(), namespaceId_));
}

void KvBrowserPane::populateEntries(const QVector<quesail::KvTreeEntry> &entries) {
    allEntries_ = entries;
    for (const auto &entry : allEntries_) {
        const QString cacheKey = quesail::kvEntryExportKey(driverKind_, entry);
        if (!entry.valuePreview.isEmpty() || !cachedValues_.contains(cacheKey))
            cachedValues_.insert(cacheKey, entry.valuePreview);
    }
    applyFilter(filterInput_ ? filterInput_->text() : QString{});
    updateControls();
}

QVector<quesail::KvTreeEntry> KvBrowserPane::visibleEntries() const {
    const QString needle = activeFilter_.trimmed();
    QVector<quesail::KvTreeEntry> out;
    out.reserve(allEntries_.size());
    for (const auto &entry : allEntries_) {
        if (!needle.isEmpty() &&
            !entry.fullKey.contains(needle, Qt::CaseInsensitive) &&
            !entry.group.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        auto copy = entry;
        const QString cacheKey = quesail::kvEntryExportKey(driverKind_, entry);
        if (cachedValues_.contains(cacheKey))
            copy.valuePreview = cachedValues_.value(cacheKey);
        out.push_back(std::move(copy));
    }
    return out;
}

QString KvBrowserPane::exportVisibleEntries(quesail::KvExportFormat format) const {
    return quesail::serializeKvEntries(visibleEntries(), format, driverKind_);
}

void KvBrowserPane::applyFilter(const QString &filterText) {
    activeFilter_ = filterText;
    if (!keyTree_)
        return;
    keyTree_->clear();
    const QString needle = filterText.trimmed();
    QHash<QString, QTreeWidgetItem *> folderItems;
    int shown = 0;

    for (const auto &entry : allEntries_) {
        if (!needle.isEmpty() &&
            !entry.fullKey.contains(needle, Qt::CaseInsensitive) &&
            !entry.group.contains(needle, Qt::CaseInsensitive)) {
            continue;
        }
        const QStringList segments = quesail::splitKvTreeSegments(driverKind_, entry);
        QTreeWidgetItem *parent = nullptr;
        QString pathSoFar;
        for (int i = 0; i < segments.size(); ++i) {
            const bool isLeaf = (i == segments.size() - 1);
            const QString &seg = segments.at(i);
            pathSoFar = pathSoFar.isEmpty() ? seg : (pathSoFar + QLatin1Char('/') + seg);
            if (!isLeaf) {
                if (folderItems.contains(pathSoFar)) {
                    parent = folderItems.value(pathSoFar);
                } else {
                    auto *folder = new QTreeWidgetItem(QStringList{seg, QString{}});
                    folder->setData(0, kRoleIsLeaf, false);
                    folder->setData(0, kRoleFullKey, pathSoFar);
                    if (parent)
                        parent->addChild(folder);
                    else
                        keyTree_->addTopLevelItem(folder);
                    folderItems.insert(pathSoFar, folder);
                    parent = folder;
                }
            } else {
                auto *leaf = new QTreeWidgetItem(QStringList{seg, entry.meta});
                leaf->setData(0, kRoleIsLeaf, true);
                leaf->setData(0, kRoleFullKey, entry.fullKey);
                leaf->setData(0, kRoleGroup, entry.group);
                leaf->setToolTip(0, entry.fullKey);
                if (!entry.valuePreview.isEmpty())
                    leaf->setData(0, Qt::UserRole + 4, entry.valuePreview);
                if (parent)
                    parent->addChild(leaf);
                else
                    keyTree_->addTopLevelItem(leaf);
                ++shown;
            }
        }
    }
    keyTree_->expandToDepth(1);
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("共显示 %1 / %2 个键")).arg(shown).arg(allEntries_.size()));
}

void KvBrowserPane::selectTreeItem(QTreeWidgetItem *item) {
    if (!item || !item->data(0, kRoleIsLeaf).toBool()) {
        selectedKey_.clear();
        selectedGroup_.clear();
        selectedKeyLabel_->setText(quesail::trText(QStringLiteral("未选择键")));
        metaLabel_->clear();
        valueEditor_->clear();
        updateControls();
        return;
    }
    selectedKey_ = item->data(0, kRoleFullKey).toString();
    selectedGroup_ = item->data(0, kRoleGroup).toString();
    selectedKeyLabel_->setText(selectedGroup_.isEmpty()
        ? selectedKey_
        : QStringLiteral("%1 / %2").arg(selectedGroup_, selectedKey_));
    metaLabel_->setText(item->text(1));
    const QString preview = item->data(0, Qt::UserRole + 4).toString();
    loadedValue_ = preview;
    valueEditor_->setPlainText(preview);
    updateControls();
    submitCommand(PendingOp::Get, quesail::kvGetCommandJson(driverKind_, selectedKey_, selectedGroup_, namespaceId_),
                  selectedKey_, selectedGroup_);
}

void KvBrowserPane::submitCommand(PendingOp op, const QString &jsonCommand, const QString &, const QString &) {
    if (!service_ || !resolveProfile_)
        return;
    const auto profile = resolveProfile_();
    if (!profile) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("无法获取连接凭据")));
        return;
    }
    pendingOp_ = op;
    updateControls();
    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    limits.maxRows = 1000;
    service_->run(*profile, jsonCommand, limits, options);
}

void KvBrowserPane::submitRawCommand(const QString &sessionId, const QString &jsonCommand) {
    if (!service_ || !resolveProfile_)
        return;
    const auto profile = resolveProfile_();
    if (!profile)
        return;
    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId;
    quesail::QueryLimits limits;
    limits.maxRows = 500;
    service_->run(*profile, jsonCommand, limits, options);
}

void KvBrowserPane::handleOutcome(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId == watchSessionId_) {
        if (watchPanel_ && outcome.result.error.isEmpty()) {
            QVector<quesail::ConfigWatchEvent> events;
            for (int r = 0; r < int(outcome.result.rows.size()); ++r) {
                const auto &row = outcome.result.rows.at(r);
                QJsonObject obj;
                for (int c = 0; c < qMin(int(outcome.result.columns.size()), int(row.size())); ++c)
                    obj.insert(outcome.result.columns.at(c), row.at(c).toString());
                const QString json = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
                const auto parsed = quesail::parseConfigWatchEvents(driverKind_, json);
                for (int p = 0; p < int(parsed.size()); ++p)
                    events.push_back(parsed.at(p));
            }
            if (!events.isEmpty())
                watchPanel_->appendEvents(events);
        }
        return;
    }
    if (outcome.sessionId != sessionId_)
        return;
    const PendingOp finished = pendingOp_;
    pendingOp_ = PendingOp::None;
    updateControls();

    const QString err = outcome.result.error;
    if (!err.isEmpty()) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("操作失败：%1")).arg(err));
        return;
    }
    if (finished == PendingOp::List) {
        populateEntries(quesail::parseKvListResult(driverKind_, outcome.result));
    } else if (finished == PendingOp::Get) {
        if (!outcome.result.rows.isEmpty()) {
            const auto &row = outcome.result.rows.first();
            int valCol = 0;
            for (int c = 0; c < outcome.result.columns.size(); ++c) {
                const QString col = outcome.result.columns.at(c).toLower();
                if (col == QLatin1String("value") || col == QLatin1String("content")) {
                    valCol = c;
                    break;
                }
            }
            if (valCol < row.size()) {
                loadedValue_ = row.at(valCol).toString();
                valueEditor_->setPlainText(loadedValue_);
                quesail::KvTreeEntry entry;
                entry.fullKey = selectedKey_;
                entry.group = selectedGroup_;
                cachedValues_.insert(quesail::kvEntryExportKey(driverKind_, entry), loadedValue_);
            }
        }
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已读取键：%1")).arg(selectedKey_));
    } else if (finished == PendingOp::Put) {
        loadedValue_ = valueEditor_->toPlainText();
        quesail::KvTreeEntry entry;
        entry.fullKey = selectedKey_;
        entry.group = selectedGroup_;
        cachedValues_.insert(quesail::kvEntryExportKey(driverKind_, entry), loadedValue_);
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已保存键：%1")).arg(selectedKey_));
        if (onCatalogMutated_)
            onCatalogMutated_();
        refreshKeys();
    } else if (finished == PendingOp::Delete) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已删除键：%1")).arg(selectedKey_));
        selectedKey_.clear();
        selectedGroup_.clear();
        selectedKeyLabel_->setText(quesail::trText(QStringLiteral("未选择键")));
        valueEditor_->clear();
        if (onCatalogMutated_)
            onCatalogMutated_();
        refreshKeys();
    }
}

void KvBrowserPane::formatValueAsJson() {
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(valueEditor_->toPlainText().toUtf8(), &err);
    if (err.error != QJsonParseError::NoError) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("当前值不是有效 JSON")));
        return;
    }
    valueEditor_->setPlainText(QString::fromUtf8(doc.toJson(QJsonDocument::Indented)));
}

void KvBrowserPane::createNewKey() {
    if (readOnly_)
        return;
    bool ok = false;
    const QString key = QInputDialog::getText(
        this, quesail::trText(QStringLiteral("新建键")),
        quesail::trText(QStringLiteral("键名 / 路径")), QLineEdit::Normal, currentPrefix(), &ok).trimmed();
    if (!ok || key.isEmpty())
        return;
    selectedKey_ = key;
    selectedGroup_ = driverKind_ == quesail::DatabaseKind::Nacos ? QStringLiteral("DEFAULT_GROUP") : QString{};
    selectedKeyLabel_->setText(selectedKey_);
    valueEditor_->clear();
    updateControls();
    valueEditor_->setFocus();
}

void KvBrowserPane::saveCurrentValue() {
    if (readOnly_ || selectedKey_.isEmpty())
        return;
    submitCommand(PendingOp::Put,
                  quesail::kvPutCommandJson(driverKind_, selectedKey_, valueEditor_->toPlainText(),
                                            selectedGroup_, namespaceId_),
                  selectedKey_, selectedGroup_);
}

void KvBrowserPane::deleteCurrentKey() {
    if (readOnly_ || selectedKey_.isEmpty())
        return;
    const auto answer = quesail::ui::MessageDialog::question(
        this, quesail::trText(QStringLiteral("删除键")),
        quesail::trText(QStringLiteral("确定删除键“%1”吗？")).arg(selectedKey_),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes)
        return;
    submitCommand(PendingOp::Delete,
                  quesail::kvDeleteCommandJson(driverKind_, selectedKey_, selectedGroup_, namespaceId_),
                  selectedKey_, selectedGroup_);
}

void KvBrowserPane::openBatchExportDialog(quesail::KvExportFormat format) {
    const auto entries = visibleEntries();
    if (entries.isEmpty())
        return;
    const QString payload = quesail::serializeKvEntries(entries, format, driverKind_);
    const QString ext = quesail::kvExportFormatExtension(format);
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("kvBatchExportDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("批量导出配置（%1 项）")).arg(entries.size()));
    dialog.resize(700, 480);
    auto *layout = new QVBoxLayout(&dialog);
    auto *view = new QPlainTextEdit(&dialog);
    view->setObjectName(QStringLiteral("kvBatchExportPreview"));
    view->setReadOnly(true);
    view->setLineWrapMode(QPlainTextEdit::NoWrap);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    view->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    view->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
    view->setPlainText(payload);
    layout->addWidget(view, 1);
    auto *actions = new QHBoxLayout;
    auto *copyBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制")), &dialog);
    auto *saveFileBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("保存到文件")), &dialog);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    actions->addWidget(copyBtn);
    actions->addWidget(saveFileBtn);
    actions->addStretch();
    actions->addWidget(closeBtn);
    layout->addLayout(actions);
    connect(copyBtn, &QPushButton::clicked, &dialog, [payload] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(payload);
    });
    connect(saveFileBtn, &QPushButton::clicked, &dialog, [this, &dialog, payload, ext] {
        const QString defaultName = QStringLiteral("kv-export%1").arg(ext);
        const QString target = QFileDialog::getSaveFileName(
            &dialog, quesail::trText(QStringLiteral("保存导出文件")), defaultName);
        if (target.isEmpty())
            return;
        QFile file(target);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("保存失败：%1")).arg(file.errorString()));
            return;
        }
        file.write(payload.toUtf8());
        file.close();
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出到：%1")).arg(target));
        dialog.accept();
    });
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void KvBrowserPane::openConfigDiffDialog() {
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName(QStringLiteral("kvDiffDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("配置对比")));
    dialog.resize(760, 520);
    auto *layout = new QVBoxLayout(&dialog);

    auto *pickRow = new QHBoxLayout;
    auto *leftCombo = new quesail::ui::Select(&dialog);
    leftCombo->setObjectName(QStringLiteral("kvDiffLeftSource"));
    auto *rightCombo = new quesail::ui::Select(&dialog);
    rightCombo->setObjectName(QStringLiteral("kvDiffRightSource"));

    QHash<QString, QString> sources;
    if (!selectedKey_.isEmpty()) {
        const QString savedId = QStringLiteral("__saved__");
        const QString editorId = QStringLiteral("__editor__");
        leftCombo->addItem(quesail::trText(QStringLiteral("当前已保存值")), savedId);
        rightCombo->addItem(quesail::trText(QStringLiteral("当前已保存值")), savedId);
        leftCombo->addItem(quesail::trText(QStringLiteral("当前编辑器内容")), editorId);
        rightCombo->addItem(quesail::trText(QStringLiteral("当前编辑器内容")), editorId);
        sources.insert(savedId, loadedValue_);
        sources.insert(editorId, valueEditor_ ? valueEditor_->toPlainText() : QString{});
    }
    for (const auto &entry : allEntries_) {
        const QString label = quesail::kvEntryExportKey(driverKind_, entry);
        const QString id = QStringLiteral("key:") + label;
        leftCombo->addItem(label, id);
        rightCombo->addItem(label, id);
        sources.insert(id, cachedValues_.value(label, entry.valuePreview));
    }
    if (!selectedKey_.isEmpty()) {
        leftCombo->setCurrentIndex(0);
        const bool dirty = (valueEditor_ && valueEditor_->toPlainText() != loadedValue_);
        rightCombo->setCurrentIndex(dirty || rightCombo->count() < 3 ? 1 : 2);
    } else if (rightCombo->count() >= 2) {
        leftCombo->setCurrentIndex(0);
        rightCombo->setCurrentIndex(1);
    }

    pickRow->addWidget(new QLabel(quesail::trText(QStringLiteral("左侧")), &dialog));
    pickRow->addWidget(leftCombo, 1);
    pickRow->addSpacing(8);
    pickRow->addWidget(new QLabel(quesail::trText(QStringLiteral("右侧")), &dialog));
    pickRow->addWidget(rightCombo, 1);
    layout->addLayout(pickRow);

    auto *diffSummary = new QLabel(&dialog);
    diffSummary->setObjectName(QStringLiteral("kvDiffSummary"));
    layout->addWidget(diffSummary);

    auto *diffView = new QPlainTextEdit(&dialog);
    diffView->setObjectName(QStringLiteral("kvDiffOutput"));
    diffView->setReadOnly(true);
    diffView->setLineWrapMode(QPlainTextEdit::NoWrap);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    diffView->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    diffView->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
    layout->addWidget(diffView, 1);

    auto renderDiff = [&] {
        const QString leftText = sources.value(leftCombo->currentData().toString());
        const QString rightText = sources.value(rightCombo->currentData().toString());
        const auto lines = quesail::computeKvLineDiff(leftText, rightText);
        const auto spec = quesail::activeThemeSpec();
        QColor addedBg(spec.colors.success);
        addedBg.setAlpha(spec.isDark ? 55 : 35);
        QColor removedBg(spec.colors.danger);
        removedBg.setAlpha(spec.isDark ? 55 : 35);
        QTextCharFormat equalFmt;
        equalFmt.setForeground(QColor(spec.editor.foreground));
        QTextCharFormat addedFmt = equalFmt;
        addedFmt.setBackground(addedBg);
        QTextCharFormat removedFmt = equalFmt;
        removedFmt.setBackground(removedBg);

        int added = 0;
        int removed = 0;
        int equal = 0;
        diffView->clear();
        QTextCursor cursor(diffView->document());
        for (int i = 0; i < lines.size(); ++i) {
            if (i > 0)
                cursor.insertBlock();
            const auto &line = lines.at(i);
            if (line.kind == quesail::KvDiffLine::Kind::Added) {
                ++added;
                cursor.insertText(QStringLiteral("+ ") + line.text, addedFmt);
            } else if (line.kind == quesail::KvDiffLine::Kind::Removed) {
                ++removed;
                cursor.insertText(QStringLiteral("- ") + line.text, removedFmt);
            } else {
                ++equal;
                cursor.insertText(QStringLiteral("  ") + line.text, equalFmt);
            }
        }
        diffSummary->setText((added == 0 && removed == 0)
            ? quesail::trText(QStringLiteral("两份配置内容完全一致"))
            : quesail::trText(QStringLiteral("新增 %1 行 · 删除 %2 行 · 相同 %3 行"))
                  .arg(added).arg(removed).arg(equal));
    };

    connect(leftCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, renderDiff);
    connect(rightCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, renderDiff);
    renderDiff();

    auto *actions = new QHBoxLayout;
    auto *copyBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制差异")), &dialog);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    actions->addWidget(copyBtn);
    actions->addStretch();
    actions->addWidget(closeBtn);
    layout->addLayout(actions);
    connect(copyBtn, &QPushButton::clicked, &dialog, [diffView] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(diffView->toPlainText());
    });
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void KvBrowserPane::toggleWatchPanel() {
    if (!watchPanel_)
        return;
    const bool show = !watchPanel_->isVisible();
    watchPanel_->setVisible(show);
    if (watchToggleBtn_)
        watchToggleBtn_->setChecked(show);
    if (show && watchPanel_->watchPrefix().isEmpty())
        watchPanel_->setWatchPrefix(currentPrefix());
}

void KvBrowserPane::openRevisionHistoryDialog() {
    const QString key = selectedKey_.isEmpty() ? currentPrefix() : selectedKey_;
    const QString curVal = valueEditor_ ? valueEditor_->toPlainText() : loadedValue_;
    auto *dlg = new ConfigRevisionDiffDialog(
        driverKind_, key, selectedGroup_, curVal, namespaceId_,
        [this](const QString &cmd, const quesail::ConfigRevisionEntry &rev) {
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("已提交回滚到版本 %1")).arg(rev.versionId));
            submitCommand(PendingOp::Put, cmd, selectedKey_, selectedGroup_);
        },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setReadOnly(readOnly_);
    dlg->show();
}

void KvBrowserPane::openServiceGovernanceDialog() {
    auto *dlg = new ServiceGovernanceDialog(
        driverKind_, selectedGroup_, namespaceId_,
        [this](const QStringList &commands) {
            for (int i = 0; i < int(commands.size()); ++i)
                submitRawCommand(sessionId_, commands.at(i));
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("已提交 %1 条服务治理命令")).arg(int(commands.size())));
        },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setReadOnly(readOnly_);
    dlg->show();
}

void KvBrowserPane::openEtcdLeaseDialog() {
    QString endpoints;
    if (resolveProfile_) {
        if (const auto profile = resolveProfile_())
            endpoints = QStringLiteral("%1:%2").arg(profile->host).arg(profile->port);
    }
    auto *dlg = new EtcdLeaseSnapshotDialog(
        endpoints,
        [this](const QString &cmd) {
            submitRawCommand(sessionId_, cmd);
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("已提交 etcd 租约命令")));
        },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setReadOnly(readOnly_);
    dlg->show();
}

void KvBrowserPane::openZkAclDialog() {
    const QString path = selectedKey_.isEmpty() ? currentPrefix() : selectedKey_;
    auto *dlg = new ZkAclNodeDialog(
        path.isEmpty() ? QStringLiteral("/") : path,
        [this](const QString &cmd) {
            submitRawCommand(sessionId_, cmd);
            if (statusLabel_)
                statusLabel_->setText(quesail::trText(QStringLiteral("已提交 ZooKeeper ACL 命令")));
        },
        this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->setReadOnly(readOnly_);
    dlg->show();
}

QJsonObject KvBrowserPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("kvBrowser")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("prefix"), currentPrefix()},
    };
}
