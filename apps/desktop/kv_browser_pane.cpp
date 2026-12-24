// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "kv_browser_pane.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "query_session_controller.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSplitter>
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
           kind == DatabaseKind::Nacos;
}

QString kvListCommandJson(DatabaseKind kind, const QString &prefix, const QString &namespaceId) {
    const QString p = prefix.trimmed();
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
    openCmdBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("原始命令")), QStringLiteral("kvOpenCommandBtn"), Icon::Query, this);
    header->addWidget(refreshBtn_);
    header->addWidget(newKeyBtn_);
    header->addStretch();
    header->addWidget(openCmdBtn_);
    root->addLayout(header);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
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
    copyValueBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制值")), QStringLiteral("kvCopyValueBtn"), Icon::Copy, rightHost);
    saveBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("保存修改")), QStringLiteral("kvSaveBtn"), Icon::Save, rightHost);
    deleteBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("删除键")), QStringLiteral("kvDeleteBtn"), Icon::Remove, rightHost);
    valTools->addWidget(formatJsonBtn_);
    valTools->addWidget(copyValueBtn_);
    valTools->addStretch();
    valTools->addWidget(saveBtn_);
    valTools->addWidget(deleteBtn_);
    rightLayout->addLayout(valTools);

    valueEditor_ = new QPlainTextEdit(rightHost);
    valueEditor_->setObjectName(QStringLiteral("kvValueEditor"));
    valueEditor_->setReadOnly(readOnly_);
    valueEditor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    rightLayout->addWidget(valueEditor_, 1);
    splitter->addWidget(rightHost);

    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    root->addWidget(splitter, 1);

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
    connect(copyValueBtn_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(valueEditor_->toPlainText());
    });
    connect(saveBtn_, &QToolButton::clicked, this, &KvBrowserPane::saveCurrentValue);
    connect(deleteBtn_, &QToolButton::clicked, this, &KvBrowserPane::deleteCurrentKey);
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
    saveBtn_->setEnabled(!busy && !readOnly_ && hasKey);
    deleteBtn_->setEnabled(!busy && !readOnly_ && hasKey);
    formatJsonBtn_->setEnabled(hasKey);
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
    applyFilter(filterInput_ ? filterInput_->text() : QString{});
}

void KvBrowserPane::applyFilter(const QString &filterText) {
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

void KvBrowserPane::handleOutcome(const quesail::QueryOutcome &outcome) {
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
            if (valCol < row.size())
                valueEditor_->setPlainText(row.at(valCol).toString());
        }
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已读取键：%1")).arg(selectedKey_));
    } else if (finished == PendingOp::Put) {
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

QJsonObject KvBrowserPane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("kvBrowser")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("prefix"), currentPrefix()},
    };
}
