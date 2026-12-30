// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_pane.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "object_storage_dialogs.hpp"
#include "object_storage_inspector.hpp"
#include "object_storage_pane_ext.hpp"
#include "object_storage_transfer.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/ui_theme.hpp"
#include "search_highlights.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QScopeGuard>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QSslError>
#include <QStandardItemModel>
#include <QTimer>
#include <QToolButton>
#include <QTreeView>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>
#include <exception>

namespace {

constexpr int kEntryIndexRole = quesail::ui::kObjEntryIndexRole;
constexpr int kIsFolderRole = quesail::ui::kObjIsFolderRole;
constexpr int kNumericSizeRole = quesail::ui::kObjNumericSizeRole;

QString formatByteSize(qint64 bytes) {
    if (bytes < 0) return QStringLiteral("-");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KiB").arg(QString::number(bytes / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024 * 1024) return QStringLiteral("%1 MiB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
    return QStringLiteral("%1 GiB").arg(QString::number(bytes / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

quesail::DatabaseKind kindForObjectStorageProvider(quesail::ObjectStorageProvider provider) {
    using P = quesail::ObjectStorageProvider;
    using K = quesail::DatabaseKind;
    switch (provider) {
    case P::AmazonS3: return K::AmazonS3;
    case P::AliyunOss: return K::AliyunOss;
    case P::TencentCos: return K::TencentCos;
    case P::QiniuKodo: return K::QiniuKodo;
    case P::MinIo: return K::MinIo;
    case P::RustFs: return K::RustFs;
    case P::CephRgw: return K::CephRgw;
    case P::HuaweiObs: return K::HuaweiObs;
    case P::CloudflareR2: return K::CloudflareR2;
    case P::CustomS3: return K::CustomS3;
    case P::WebDav: return K::WebDav;
    case P::BackblazeB2: return K::BackblazeB2;
    case P::Wasabi: return K::Wasabi;
    case P::BaiduBos: return K::BaiduBos;
    case P::JdOss: return K::JdOss;
    default: return K::MinIo;
    }
    return K::MinIo;
}

QNetworkRequest makeSignedRequest(const quesail::SignedS3Request &reqData) {
    QNetworkRequest request(reqData.url);
    request.setTransferTimeout(30000);
    for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
        request.setRawHeader(it.key(), it.value());
    return request;
}

QString s3ErrorSummary(const QByteArray &body, const QString &fallback) {
    const QString s3 = quesail::parseS3ErrorXml(body).friendlySummary();
    return s3.isEmpty() ? fallback : s3;
}

} // namespace

ObjectStoragePane::ObjectStoragePane(const QString &dataDirectory, QWidget *parent)
    : WorkspacePane(parent),
      dataDirectory_(dataDirectory),
      network_(new QNetworkAccessManager(this)),
      transferManager_(new quesail::ui::ObjectStorageTransferManager(this)) {
    using namespace quesail;
    using namespace quesail::ui;
    using Icon = QuickActionIcon;

    kind = WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("objectStoragePane"));
    setAcceptDrops(true);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    // ---- Header row ----
    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    providerIconLabel_ = new QLabel(this);
    providerIconLabel_->setFixedSize(22, 22);
    providerIconLabel_->setAlignment(Qt::AlignCenter);
    topRow->addWidget(providerIconLabel_);

    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("对象存储工作台")), this);
    titleLabel_->setObjectName(QStringLiteral("sectionTitle"));
    topRow->addWidget(titleLabel_);

    providerBadge_ = new QLabel(this);
    providerBadge_->setObjectName(QStringLiteral("objectStorageProviderBadge"));
    providerBadge_->setProperty("i18nSkip", true);
    topRow->addWidget(providerBadge_);

    endpointSubtitle_ = new QLabel(this);
    endpointSubtitle_->setObjectName(QStringLiteral("objectStorageEndpointSubtitle"));
    endpointSubtitle_->setProperty("i18nSkip", true);
    topRow->addWidget(endpointSubtitle_);
    topRow->addStretch(1);

    profileCombo_ = new Select(this);
    profileCombo_->setObjectName(QStringLiteral("objectStorageProfileSelect"));
    profileCombo_->setMinimumWidth(160);
    topRow->addWidget(profileCombo_);

    auto *addProfileBtn = new Button(quesail::trText(QStringLiteral("新增配置")), "objectStorageAddProfile", Icon::Add);
    auto *saveProfileBtn = new Button(quesail::trText(QStringLiteral("保存配置")), "objectStorageSaveProfile", Icon::Save);
    auto *deleteProfileBtn = new Button(quesail::trText(QStringLiteral("删除配置")), "objectStorageDeleteProfile", Icon::Remove);
    connectBtn_ = new Button(quesail::trText(QStringLiteral("连接并刷新")), "objectStorageConnect", Icon::Refresh);
    connectBtn_->setProperty("primary", true);
    bucketSettingsBtn_ = new Button(quesail::trText(QStringLiteral("存储桶设置")), "objectStorageBucketSettings", Icon::Settings);
    transferToggleBtn_ = new Button(quesail::trText(QStringLiteral("传输队列")), "objectStorageTransferToggle", Icon::Tasks);
    transferToggleBtn_->setCheckable(true);
    stopBtn_ = new Button(quesail::trText(QStringLiteral("停止")), "objectStorageStop", Icon::Stop);
    stopBtn_->setEnabled(false);

    for (QToolButton *btn : std::initializer_list<QToolButton *>{
             addProfileBtn, saveProfileBtn, deleteProfileBtn,
             bucketSettingsBtn_, transferToggleBtn_, connectBtn_, stopBtn_}) {
        topRow->addWidget(btn);
    }
    root->addLayout(topRow);

    // ---- Standalone connection box (hidden in bound mode) ----
    auto *connBox = new QGroupBox(quesail::trText(QStringLiteral("连接配置（密钥与 STS 令牌仅在当前会话使用，不落盘保存）")), this);
    connBox_ = connBox;
    auto *connLayout = new QHBoxLayout(connBox);
    connLayout->setContentsMargins(10, 8, 10, 8);
    connLayout->setSpacing(14);
    auto *leftForm = new QFormLayout;
    auto *rightForm = new QFormLayout;
    connLayout->addLayout(leftForm, 1);
    connLayout->addLayout(rightForm, 1);

    providerCombo_ = new Select(connBox);
    providerCombo_->setObjectName(QStringLiteral("objectStorageProvider"));
    for (auto p : quesail::allObjectStorageProviders())
        providerCombo_->addItem(objectStorageProviderName(p), objectStorageProviderKey(p));

    presetCombo_ = new Select(connBox);
    presetCombo_->setObjectName(QStringLiteral("objectStorageRegionPreset"));

    nameEdit_ = new TextInput(connBox);
    nameEdit_->setObjectName(QStringLiteral("objectStorageName"));
    endpointEdit_ = new TextInput(connBox);
    endpointEdit_->setObjectName(QStringLiteral("objectStorageEndpoint"));
    regionEdit_ = new TextInput(connBox);
    regionEdit_->setObjectName(QStringLiteral("objectStorageRegion"));
    regionEdit_->setText(QStringLiteral("us-east-1"));
    customDomainEdit_ = new TextInput(connBox);
    customDomainEdit_->setObjectName(QStringLiteral("objectStorageCustomDomain"));
    customDomainEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选 CDN 或外链域名")));

    accessKeyEdit_ = new TextInput(connBox);
    accessKeyEdit_->setObjectName(QStringLiteral("objectStorageAccessKey"));
    secretKeyEdit_ = new TextInput(connBox);
    secretKeyEdit_->setObjectName(QStringLiteral("objectStorageSecretKey"));
    secretKeyEdit_->setEchoMode(QLineEdit::Password);
    sessionTokenEdit_ = new TextInput(connBox);
    sessionTokenEdit_->setObjectName(QStringLiteral("objectStorageSessionToken"));
    sessionTokenEdit_->setEchoMode(QLineEdit::Password);
    sessionTokenEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选临时凭证（STS Token）")));

    pathStyleCheck_ = new CheckBox(quesail::trText(QStringLiteral("Path-Style 请求")), connBox);
    pathStyleCheck_->setObjectName(QStringLiteral("objectStoragePathStyle"));
    tlsCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用 HTTPS")), connBox);
    tlsCheck_->setObjectName(QStringLiteral("objectStorageUseTls"));
    tlsCheck_->setChecked(true);
    ignoreSslCheck_ = new CheckBox(quesail::trText(QStringLiteral("允许自签名证书")), connBox);
    ignoreSslCheck_->setObjectName(QStringLiteral("objectStorageIgnoreSsl"));

    leftForm->addRow(quesail::trText(QStringLiteral("配置名称")), nameEdit_);
    leftForm->addRow(quesail::trText(QStringLiteral("服务厂商")), providerCombo_);
    leftForm->addRow(quesail::trText(QStringLiteral("区域预设")), presetCombo_);
    leftForm->addRow(QStringLiteral("Endpoint"), endpointEdit_);
    leftForm->addRow(QStringLiteral("Region"), regionEdit_);

    rightForm->addRow(QStringLiteral("Access Key ID"), accessKeyEdit_);
    rightForm->addRow(QStringLiteral("Secret Access Key"), secretKeyEdit_);
    rightForm->addRow(QStringLiteral("Session Token"), sessionTokenEdit_);
    rightForm->addRow(quesail::trText(QStringLiteral("自定义域名")), customDomainEdit_);
    auto *flagsRow = new QHBoxLayout;
    flagsRow->setSpacing(10);
    flagsRow->addWidget(pathStyleCheck_);
    flagsRow->addWidget(tlsCheck_);
    flagsRow->addWidget(ignoreSslCheck_);
    flagsRow->addStretch(1);
    rightForm->addRow(quesail::trText(QStringLiteral("传输选项")), flagsRow);
    root->addWidget(connBox);

    // ---- Main 3-column splitter ----
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(true);

    // Left: bucket sidebar
    auto *bucketPanel = new QWidget(mainSplitter_);
    bucketPanel->setMinimumWidth(180);
    auto *bucketLayout = new QVBoxLayout(bucketPanel);
    bucketLayout->setContentsMargins(0, 0, 4, 0);
    bucketLayout->setSpacing(4);
    auto *bucketHdr = new QHBoxLayout;
    bucketHdr->setSpacing(4);
    auto *bucketTitle = new QLabel(quesail::trText(QStringLiteral("存储桶")), bucketPanel);
    applyRelativeFont(bucketTitle, 0, true);
    auto *newBucketBtn = new Button(quesail::trText(QStringLiteral("新建桶")), "objectStorageNewBucket", Icon::Add);
    bucketHdr->addWidget(bucketTitle);
    bucketHdr->addStretch(1);
    bucketHdr->addWidget(newBucketBtn);
    bucketLayout->addLayout(bucketHdr);

    bucketFilterEdit_ = new TextInput(bucketPanel);
    bucketFilterEdit_->setObjectName(QStringLiteral("objectStorageBucketFilter"));
    bucketFilterEdit_->setPlaceholderText(quesail::trText(QStringLiteral("筛选存储桶")));
    bucketFilterEdit_->setClearButtonEnabled(true);
    bucketLayout->addWidget(bucketFilterEdit_);

    bucketList_ = new QListWidget(bucketPanel);
    bucketList_->setObjectName(QStringLiteral("objectStorageBucketList"));
    bucketList_->setContextMenuPolicy(Qt::CustomContextMenu);
    bindViewSearchHighlight(bucketList_, bucketFilterEdit_, false);
    bucketLayout->addWidget(bucketList_, 1);
    mainSplitter_->addWidget(bucketPanel);

    // Center: object browser
    auto *centerPanel = new QWidget(mainSplitter_);
    auto *centerLayout = new QVBoxLayout(centerPanel);
    centerLayout->setContentsMargins(4, 0, 4, 0);
    centerLayout->setSpacing(4);

    // Breadcrumb & prefix bar
    auto *navBar = new QHBoxLayout;
    compactToolbarRow(navBar, 0, 0, 0);
    breadcrumbBar_ = new QWidget(centerPanel);
    breadcrumbLayout_ = new QHBoxLayout(breadcrumbBar_);
    breadcrumbLayout_->setContentsMargins(0, 0, 0, 0);
    breadcrumbLayout_->setSpacing(2);
    navBar->addWidget(breadcrumbBar_, 1);

    prefixEdit_ = new TextInput(centerPanel);
    prefixEdit_->setObjectName(QStringLiteral("objectStoragePrefix"));
    prefixEdit_->setPlaceholderText(quesail::trText(QStringLiteral("输入前缀跳转，如 logs/2026/")));
    prefixEdit_->setMaximumWidth(240);
    auto *upBtn = new Button(quesail::trText(QStringLiteral("上级")), "objectStorageUpPrefix", Icon::Up);
    auto *refreshObjBtn = new Button(quesail::trText(QStringLiteral("刷新")), "objectStorageRefreshObjects", Icon::Refresh);
    navBar->addWidget(prefixEdit_);
    navBar->addWidget(upBtn);
    navBar->addWidget(refreshObjBtn);
    centerLayout->addLayout(navBar);

    // Action toolbar
    auto *actionBar = new QHBoxLayout;
    compactToolbarRow(actionBar, 0, 0, 0);
    auto *uploadBtn = new Button(quesail::trText(QStringLiteral("上传文件")), "objectStorageUpload", Icon::Import);
    auto *uploadDirBtn = new Button(quesail::trText(QStringLiteral("上传文件夹")), "objectStorageUploadFolder", Icon::Folder);
    auto *newFolderBtn = new Button(quesail::trText(QStringLiteral("新建目录")), "objectStorageNewFolder", Icon::NewFolder);
    downloadBtn_ = new Button(quesail::trText(QStringLiteral("下载")), "objectStorageDownload", Icon::Export);
    shareBtn_ = new Button(quesail::trText(QStringLiteral("分享链接")), "objectStorageShare", Icon::Link);
    copyMoveBtn_ = new Button(quesail::trText(QStringLiteral("复制或移动")), "objectStorageCopyMove", Icon::Copy);
    deleteBtn_ = new Button(quesail::trText(QStringLiteral("删除")), "objectStorageDelete", Icon::Remove);
    loadMoreBtn_ = new Button(quesail::trText(QStringLiteral("加载更多")), "objectStorageLoadMore", Icon::Next);
    loadMoreBtn_->hide();
    auto *toolsBtn = new Button(quesail::trText(QStringLiteral("更多工具")), "objectStorageMoreTools", Icon::Filter);
    for (QToolButton *btn : std::initializer_list<QToolButton *>{
             uploadBtn, uploadDirBtn, newFolderBtn, downloadBtn_, shareBtn_, copyMoveBtn_, deleteBtn_, toolsBtn})
        actionBar->addWidget(btn);
    actionBar->addStretch(1);
    actionBar->addWidget(loadMoreBtn_);
    centerLayout->addLayout(actionBar);

    // Filter bar
    auto *filterBar = new QHBoxLayout;
    filterBar->setSpacing(6);
    objectFilterEdit_ = new TextInput(centerPanel);
    objectFilterEdit_->setObjectName(QStringLiteral("objectStorageObjectFilter"));
    objectFilterEdit_->setPlaceholderText(quesail::trText(QStringLiteral("筛选当前目录对象或存储类型")));
    objectFilterEdit_->setClearButtonEnabled(true);
    kindFilterCombo_ = new Select(centerPanel);
    kindFilterCombo_->addItem(quesail::trText(QStringLiteral("全部类型")), 0);
    kindFilterCombo_->addItem(quesail::trText(QStringLiteral("仅文件")), 1);
    kindFilterCombo_->addItem(quesail::trText(QStringLiteral("仅目录")), 2);
    summaryLabel_ = new QLabel(centerPanel);
    summaryLabel_->setProperty("i18nSkip", true);
    filterBar->addWidget(objectFilterEdit_, 1);
    filterBar->addWidget(kindFilterCombo_);
    filterBar->addWidget(summaryLabel_);
    centerLayout->addLayout(filterBar);

    // Object TreeView (sortable, multi-select, drag-drop)
    objectModel_ = new QStandardItemModel(this);
    objectModel_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("存储类型")),
        quesail::trText(QStringLiteral("更新时间")),
        QStringLiteral("ETag")
    });
    auto *proxy = new quesail::ui::ObjectSortProxyModel(this);
    proxy->setSourceModel(objectModel_);
    proxyModel_ = proxy;

    objectGrid_ = new QTreeView(centerPanel);
    objectGrid_->setObjectName(QStringLiteral("objectStorageObjectGrid"));
    objectGrid_->setModel(proxyModel_);
    objectGrid_->setRootIsDecorated(false);
    objectGrid_->setAlternatingRowColors(true);
    objectGrid_->setSortingEnabled(true);
    objectGrid_->setSelectionBehavior(QAbstractItemView::SelectRows);
    objectGrid_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    objectGrid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    objectGrid_->setContextMenuPolicy(Qt::CustomContextMenu);
    objectGrid_->header()->setStretchLastSection(true);
    objectGrid_->setColumnWidth(0, 260);
    objectGrid_->setColumnWidth(1, 68);
    objectGrid_->setColumnWidth(2, 92);
    objectGrid_->setColumnWidth(3, 108);
    objectGrid_->setColumnWidth(4, 155);
    bindViewSearchHighlight(objectGrid_, objectFilterEdit_, false);
    centerLayout->addWidget(objectGrid_, 1);
    mainSplitter_->addWidget(centerPanel);

    // Right: ObjectStorageInspector
    inspector_ = new ObjectStorageInspector(mainSplitter_);
    mainSplitter_->addWidget(inspector_);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setStretchFactor(2, 0);
    mainSplitter_->setSizes({210, 620, 340});
    root->addWidget(mainSplitter_, 1);

    // Bottom: collapsible transfer panel
    transferPanel_ = new ObjectStorageTransferPanel(transferManager_, this);
    transferPanel_->hide();
    root->addWidget(transferPanel_);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("填写 Endpoint 与凭据后点击连接并刷新")), this);
    statusLabel_->setObjectName(QStringLiteral("objectStorageStatus"));
    root->addWidget(statusLabel_);

    // ---- Signal wiring ----
    connect(providerCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        if (updatingForm_) return;
        const auto provider = quesail::objectStorageProviderFromKey(providerCombo_->currentData().toString());
        updateProviderPresets(provider, true);
        updateHeaderBadge();
    });
    connect(presetCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (updatingForm_ || index < 0) return;
        const auto provider = quesail::objectStorageProviderFromKey(providerCombo_->currentData().toString());
        const auto presets = quesail::objectStorageRegionPresets(provider);
        if (index < int(presets.size())) {
            regionEdit_->setText(presets.at(index).region);
            if (!presets.at(index).endpoint.isEmpty())
                endpointEdit_->setText(presets.at(index).endpoint);
            updateHeaderBadge();
        }
    });
    connect(profileCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index >= 0 && index < int(profiles_.size()))
            applyProfileToForm(profiles_.at(index));
    });
    connect(addProfileBtn, &QToolButton::clicked, this, [this] {
        quesail::ObjectStorageProfile fresh;
        fresh.id = QUuid::createUuid().toString(QUuid::Id128);
        fresh.name = quesail::trText(QStringLiteral("存储配置 %1")).arg(profiles_.size() + 1);
        fresh.provider = quesail::ObjectStorageProvider::MinIo;
        fresh.endpoint = QStringLiteral("127.0.0.1:9000");
        fresh.region = QStringLiteral("us-east-1");
        fresh.pathStyle = true;
        fresh.useTls = false;
        profiles_.append(fresh);
        profileCombo_->addItem(fresh.name, fresh.id);
        profileCombo_->setCurrentIndex(int(profiles_.size()) - 1);
        saveProfiles();
    });
    connect(saveProfileBtn, &QToolButton::clicked, this, [this] {
        auto current = currentFormProfile();
        if (current.name.isEmpty())
            current.name = current.endpoint.isEmpty() ? quesail::trText(QStringLiteral("未命名存储")) : current.endpoint;
        const int idx = profileCombo_->currentIndex();
        if (idx >= 0 && idx < int(profiles_.size())) {
            current.id = profiles_[idx].id;
            profiles_[idx] = current;
            profileCombo_->setItemText(idx, current.name);
        } else {
            profiles_.append(current);
            profileCombo_->addItem(current.name, current.id);
            profileCombo_->setCurrentIndex(int(profiles_.size()) - 1);
        }
        saveProfiles();
        setBusyState(false, quesail::trText(QStringLiteral("已保存对象存储连接配置（不含 Secret Key 与 Token）")), QStringLiteral("success"));
    });
    connect(deleteProfileBtn, &QToolButton::clicked, this, [this] {
        const int idx = profileCombo_->currentIndex();
        if (idx < 0 || idx >= int(profiles_.size())) return;
        profiles_.removeAt(idx);
        profileCombo_->removeItem(idx);
        saveProfiles();
        setBusyState(false, quesail::trText(QStringLiteral("已删除对象存储配置")));
    });

    connect(connectBtn_, &QToolButton::clicked, this, [this] {
        if (boundMode_ && !currentBucket_.isEmpty())
            listObjects(currentBucket_, currentPrefix_);
        else
            listBuckets();
    });
    connect(stopBtn_, &QToolButton::clicked, this, &ObjectStoragePane::abortActiveReply);
    connect(bucketSettingsBtn_, &QToolButton::clicked, this, [this] { openBucketSettingsDialog(currentBucket_); });
    connect(newBucketBtn, &QToolButton::clicked, this, &ObjectStoragePane::openCreateBucketDialog);
    connect(transferToggleBtn_, &QToolButton::toggled, transferPanel_, &QWidget::setVisible);

    connect(bucketFilterEdit_, &QLineEdit::textChanged, this, [this](const QString &text) {
        const QString q = text.trimmed();
        for (int i = 0; i < bucketList_->count(); ++i) {
            auto *item = bucketList_->item(i);
            item->setHidden(!q.isEmpty() && !item->text().contains(q, Qt::CaseInsensitive));
        }
    });
    connect(bucketList_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const QString b = item->text();
        if (b == currentBucket_ && !entries_.isEmpty()) return;
        currentBucket_ = b;
        currentPrefix_.clear();
        prefixEdit_->clear();
        listObjects(currentBucket_, currentPrefix_);
    });
    connect(bucketList_, &QListWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        auto *item = bucketList_->itemAt(pos);
        const QString bucket = item ? item->text() : currentBucket_;
        QMenu menu(this);
        menu.addAction(quesail::trText(QStringLiteral("刷新列表")), this, &ObjectStoragePane::listBuckets);
        menu.addAction(quesail::trText(QStringLiteral("新建存储桶")), this, &ObjectStoragePane::openCreateBucketDialog);
        if (!bucket.isEmpty()) {
            menu.addSeparator();
            menu.addAction(quesail::trText(QStringLiteral("存储桶属性与策略")), this, [this, bucket] { openBucketSettingsDialog(bucket); });
            menu.addAction(quesail::trText(QStringLiteral("复制存储桶名称")), this, [bucket] {
                if (auto *cb = QApplication::clipboard()) cb->setText(bucket);
            });
            menu.addSeparator();
            menu.addAction(quesail::trText(QStringLiteral("删除存储桶")), this, [this, bucket] { deleteBucketWithConfirm(bucket); });
        }
        menu.exec(bucketList_->viewport()->mapToGlobal(pos));
    });

    connect(prefixEdit_, &QLineEdit::returnPressed, this, [this] {
        if (currentBucket_.isEmpty()) return;
        currentPrefix_ = quesail::normalizeObjectStoragePrefix(prefixEdit_->text());
        prefixEdit_->setText(currentPrefix_);
        listObjects(currentBucket_, currentPrefix_);
    });
    connect(upBtn, &QToolButton::clicked, this, [this] {
        if (currentBucket_.isEmpty()) return;
        currentPrefix_ = quesail::parentObjectStoragePrefix(currentPrefix_);
        prefixEdit_->setText(currentPrefix_);
        listObjects(currentBucket_, currentPrefix_);
    });
    connect(refreshObjBtn, &QToolButton::clicked, this, [this] {
        if (!currentBucket_.isEmpty()) listObjects(currentBucket_, currentPrefix_);
        else listBuckets();
    });
    connect(uploadBtn, &QToolButton::clicked, this, &ObjectStoragePane::uploadObjectFiles);
    connect(uploadDirBtn, &QToolButton::clicked, this, &ObjectStoragePane::uploadObjectFolder);
    connect(newFolderBtn, &QToolButton::clicked, this, &ObjectStoragePane::createFolder);
    connect(downloadBtn_, &QToolButton::clicked, this, &ObjectStoragePane::downloadSelectedObjects);
    connect(shareBtn_, &QToolButton::clicked, this, &ObjectStoragePane::openPresignDialog);
    connect(copyMoveBtn_, &QToolButton::clicked, this, [this] { openCopyMoveDialog(false); });
    connect(deleteBtn_, &QToolButton::clicked, this, &ObjectStoragePane::deleteSelectedObjects);
    quesail::ui::ObjectStorageExtCallbacks extCbs;
    extCbs.profile = [this] { return currentFormProfile(); };
    extCbs.bucket = [this] { return currentBucket_; };
    extCbs.prefix = [this] { return currentPrefix_; };
    extCbs.savedProfiles = [this] { return profiles_; };
    extCbs.selectedFileKeys = [this] {
        QVector<quesail::ObjectStorageEntry> sel; selectedObjectEntries(sel); QStringList keys;
        for (const auto &e : sel) if (!e.folder) keys.append(e.key); return keys;
    };
    extCbs.transferManager = [this] { return transferManager_; };
    extCbs.dataDirectory = [this] { return dataDirectory_; };
    extCbs.locateObject = [this](const QString &b, const QString &k) {
        currentBucket_ = b; currentPrefix_ = quesail::parentObjectStoragePrefix(k);
        prefixEdit_->setText(currentPrefix_); listObjects(currentBucket_, currentPrefix_);
    };
    extCbs.navigateTo = [this](const QString &b, const QString &p) {
        currentBucket_ = b; currentPrefix_ = quesail::normalizeObjectStoragePrefix(p);
        prefixEdit_->setText(currentPrefix_); listObjects(currentBucket_, currentPrefix_);
    };
    extCbs.refreshCurrent = [this] { if (!currentBucket_.isEmpty()) listObjects(currentBucket_, currentPrefix_); };
    extCbs.showTransfers = [this] { transferToggleBtn_->setChecked(true); };
    extCbs.onOpenOrInspect = [this] { bool ok = false; const auto e = currentSelectedEntry(&ok); if (!ok) return; if (e.folder) { currentPrefix_ = e.key; prefixEdit_->setText(currentPrefix_); listObjects(currentBucket_, currentPrefix_); } else inspectCurrentObject(); };
    extCbs.onParentFolder = [this] { if (currentBucket_.isEmpty()) return; currentPrefix_ = quesail::parentObjectStoragePrefix(currentPrefix_); prefixEdit_->setText(currentPrefix_); listObjects(currentBucket_, currentPrefix_); };
    extCbs.onToggleInspector = [this] { inspector_->setVisible(!inspector_->isVisible()); };
    extCbs.onDeleteSelected = [this] { deleteSelectedObjects(); };
    quesail::ui::installObjectStorageKeyboardFilter(objectGrid_, extCbs);
    connect(toolsBtn, &QToolButton::clicked, this, [this, toolsBtn, extCbs] {
        quesail::ui::openObjectStorageToolsMenu(this, toolsBtn->mapToGlobal(QPoint(0, toolsBtn->height())), extCbs);
    });
    connect(loadMoreBtn_, &QToolButton::clicked, this, [this] {
        if (!currentBucket_.isEmpty() && listTruncated_ && !nextContinuationToken_.isEmpty())
            listObjects(currentBucket_, currentPrefix_, nextContinuationToken_);
    });

    connect(objectFilterEdit_, &QLineEdit::textChanged, this, [this] { updateFilterAndSummary(); });
    connect(kindFilterCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { updateFilterAndSummary(); });
    connect(objectGrid_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        updateSelectionActions();
        inspectCurrentObject();
    });
    connect(objectGrid_, &QTreeView::doubleClicked, this, [this](const QModelIndex &proxyIdx) {
        if (!proxyIdx.isValid()) return;
        const QModelIndex srcIdx = proxyModel_->mapToSource(proxyIdx);
        const int entryIdx = srcIdx.siblingAtColumn(0).data(kEntryIndexRole).toInt();
        if (entryIdx < 0 || entryIdx >= int(entries_.size())) return;
        const auto &entry = entries_.at(entryIdx);
        if (entry.folder) {
            currentPrefix_ = entry.key;
            prefixEdit_->setText(currentPrefix_);
            listObjects(currentBucket_, currentPrefix_);
        } else {
            inspectCurrentObject();
        }
    });
    connect(objectGrid_, &QTreeView::customContextMenuRequested, this, [this](const QPoint &pos) {
        QMenu menu(this);
        QVector<quesail::ObjectStorageEntry> sel;
        selectedObjectEntries(sel);
        if (sel.size() == 1 && sel.first().folder) {
            const QString folderKey = sel.first().key;
            menu.addAction(quesail::trText(QStringLiteral("打开目录")), this, [this, folderKey] {
                currentPrefix_ = folderKey;
                prefixEdit_->setText(currentPrefix_);
                listObjects(currentBucket_, currentPrefix_);
            });
            menu.addAction(quesail::trText(QStringLiteral("下载目录")), this, &ObjectStoragePane::downloadSelectedObjects);
            menu.addSeparator();
        } else if (sel.size() == 1) {
            menu.addAction(quesail::trText(QStringLiteral("预览与属性")), this, &ObjectStoragePane::inspectCurrentObject);
            menu.addAction(quesail::trText(QStringLiteral("下载")), this, &ObjectStoragePane::downloadSelectedObjects);
            menu.addAction(quesail::trText(QStringLiteral("分享链接")), this, &ObjectStoragePane::openPresignDialog);
            menu.addAction(quesail::trText(QStringLiteral("复制或移动")), this, [this] { openCopyMoveDialog(false); });
            menu.addAction(quesail::trText(QStringLiteral("重命名")), this, [this] { openCopyMoveDialog(true); });
            menu.addSeparator();
            menu.addAction(quesail::trText(QStringLiteral("复制 S3 URI")), this, [this] { copySelectedUri(false); });
            menu.addAction(quesail::trText(QStringLiteral("复制访问地址")), this, [this] { copySelectedUri(true); });
            menu.addSeparator();
        } else if (sel.size() > 1) {
            menu.addAction(quesail::trText(QStringLiteral("批量下载")), this, &ObjectStoragePane::downloadSelectedObjects);
            menu.addSeparator();
        }
        menu.addAction(quesail::trText(QStringLiteral("上传文件")), this, &ObjectStoragePane::uploadObjectFiles);
        menu.addAction(quesail::trText(QStringLiteral("上传文件夹")), this, &ObjectStoragePane::uploadObjectFolder);
        menu.addAction(quesail::trText(QStringLiteral("新建目录")), this, &ObjectStoragePane::createFolder);
        if (!sel.isEmpty()) {
            menu.addSeparator();
            menu.addAction(quesail::trText(QStringLiteral("删除")), this, &ObjectStoragePane::deleteSelectedObjects);
        }
        menu.exec(objectGrid_->viewport()->mapToGlobal(pos));
    });

    connect(inspector_, &ObjectStorageInspector::objectUpdated, this, [this](const QString &bucket, const QString &) {
        if (bucket == currentBucket_) listObjects(currentBucket_, currentPrefix_);
    });
    connect(inspector_, &ObjectStorageInspector::downloadVersionRequested, this,
            [this](const QString &bucket, const QString &key, const QString &versionId) {
                const QString suggested = QFileInfo(key).fileName();
                const QString savePath = QFileDialog::getSaveFileName(
                    this, quesail::trText(QStringLiteral("下载历史版本")),
                    quesail::ui::defaultSaveFilePath(this, suggested.isEmpty() ? QStringLiteral("download") : suggested));
                if (savePath.isEmpty()) return;
                transferManager_->enqueueDownload(currentFormProfile(), bucket, key, savePath, versionId);
                transferToggleBtn_->setChecked(true);
            });
    connect(inspector_, &ObjectStorageInspector::statusMessage, this, [this](const QString &text, const QString &tone) {
        setBusyState(false, text, tone);
    });

    connect(transferManager_, &ObjectStorageTransferManager::itemsChanged, this, [this] {
        const int active = transferManager_->activeCount();
        transferToggleBtn_->setText(active > 0
            ? quesail::trText(QStringLiteral("传输队列 (%1)")).arg(active)
            : quesail::trText(QStringLiteral("传输队列")));
    });
    connect(transferManager_, &ObjectStorageTransferManager::transferFinished, this,
            [this](const QString &, bool ok, const QString &bucket, const QString &key, const QString &err) {
                if (ok && bucket == currentBucket_ && !currentBucket_.isEmpty()) {
                    listObjects(currentBucket_, currentPrefix_);
                    setBusyState(false, quesail::trText(QStringLiteral("传输完成：%1")).arg(key), QStringLiteral("success"));
                } else if (!ok && !err.isEmpty()) {
                    setBusyState(false, quesail::trText(QStringLiteral("传输失败：%1")).arg(err), QStringLiteral("danger"));
                }
            });

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    loadProfiles();
    if (!profiles_.isEmpty()) {
        applyProfileToForm(profiles_.first());
    } else {
        updateProviderPresets(quesail::ObjectStorageProvider::MinIo, true);
    }
    updateHeaderBadge();
    rebuildBreadcrumbs();
    updateSelectionActions();
    uiReady_ = true;
    applyTheme();
}

ObjectStoragePane::ObjectStoragePane(const quesail::ConnectionProfile &profile,
                                     const QString &initialBucket,
                                     QWidget *parent)
    : ObjectStoragePane(QString{}, parent) {
    boundMode_ = true;
    boundInitialBucket_ = initialBucket.trimmed();
    profileId = profile.id;
    database = boundInitialBucket_;
    kind = quesail::WorkspaceTabKind::Definition;

    auto s3 = quesail::objectStorageProfileFromConnection(profile);
    if (!boundInitialBucket_.isEmpty())
        s3.bucket = boundInitialBucket_;
    titleLabel_->setText(profile.name);

    profileCombo_->hide();
    if (connBox_) connBox_->hide();
    for (const char *btnName : {"objectStorageAddProfile", "objectStorageSaveProfile", "objectStorageDeleteProfile"}) {
        if (auto *btn = findChild<QToolButton *>(QString::fromLatin1(btnName)))
            btn->hide();
    }
    if (connectBtn_) connectBtn_->setText(quesail::trText(QStringLiteral("刷新")));

    applyProfileToForm(s3);
    if (!s3.bucket.isEmpty()) {
        currentBucket_ = s3.bucket;
        bucketNames_ = QStringList{s3.bucket};
        bucketList_->addItem(s3.bucket);
        bucketList_->setCurrentRow(0);
    }
    updateHeaderBadge();
    rebuildBreadcrumbs();

    QTimer::singleShot(0, this, [this, bucket = s3.bucket] {
        if (!uiReady_) return;
        if (!bucket.isEmpty()) listObjects(bucket, {});
        else listBuckets();
    });
}

ObjectStoragePane::~ObjectStoragePane() {
    uiReady_ = false;
    abortActiveReply();
}

QJsonObject ObjectStoragePane::sessionState() const {
    return {
        {QStringLiteral("kind"), QStringLiteral("objectStorage")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("bucket"), currentBucket_}
    };
}

void ObjectStoragePane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (!uiReady_) return;
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStoragePane::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData()->hasUrls() && !currentBucket_.isEmpty())
        event->acceptProposedAction();
}

void ObjectStoragePane::dropEvent(QDropEvent *event) {
    if (!event->mimeData()->hasUrls() || currentBucket_.isEmpty())
        return;
    QStringList paths;
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile())
            paths.append(url.toLocalFile());
    }
    if (!paths.isEmpty()) {
        enqueueLocalDropPaths(paths);
        event->acceptProposedAction();
    }
}

void ObjectStoragePane::applyTheme() {
    if (!uiReady_ || applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &c = quesail::activeThemeSpec().colors;
    if (providerBadge_) {
        providerBadge_->setStyleSheet(QStringLiteral(
            "QLabel#objectStorageProviderBadge { background: %1; color: %2; border: 1px solid %3; "
            "border-radius: 10px; padding: 2px 8px; font-weight: 600; }")
            .arg(c.accentSoft, c.accentText, c.accentBorder));
    }
    if (endpointSubtitle_)
        endpointSubtitle_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textSecondary));
    if (summaryLabel_)
        summaryLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    updateHeaderBadge();
}

void ObjectStoragePane::loadProfiles() {
    profiles_.clear();
    profileCombo_->clear();
    if (dataDirectory_.isEmpty()) return;
    try {
        const quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        if (const auto bytes = store.document(QStringLiteral("object-storage-profiles"))) {
            const auto doc = QJsonDocument::fromJson(*bytes);
            for (const auto &item : doc.array()) {
                auto p = quesail::readObjectStorageProfile(item.toObject());
                profiles_.append(p);
                profileCombo_->addItem(p.name, p.id);
            }
        }
    } catch (...) {
    }
}

void ObjectStoragePane::saveProfiles() {
    if (dataDirectory_.isEmpty()) return;
    try {
        QJsonArray arr;
        for (const auto &p : profiles_)
            arr.append(quesail::objectStorageProfileJson(p));
        quesail::LocalStore store(quesail::localStorePath(dataDirectory_));
        store.putDocument(QStringLiteral("object-storage-profiles"),
                          QJsonDocument(arr).toJson(QJsonDocument::Compact));
    } catch (...) {
    }
}

void ObjectStoragePane::updateProviderPresets(quesail::ObjectStorageProvider provider, bool applyDefaults) {
    updatingForm_ = true;
    const auto guard = qScopeGuard([this] { updatingForm_ = false; });

    presetCombo_->clear();
    const auto presets = quesail::objectStorageRegionPresets(provider);
    for (const auto &p : presets)
        presetCombo_->addItem(p.label, p.region);

    endpointEdit_->setPlaceholderText(quesail::objectStorageDefaultEndpointHint(provider));
    if (applyDefaults) {
        if (!presets.isEmpty()) {
            regionEdit_->setText(presets.first().region);
            endpointEdit_->setText(presets.first().endpoint);
        } else {
            regionEdit_->setText(quesail::objectStorageDefaultRegion(provider));
            endpointEdit_->setText(quesail::objectStorageDefaultEndpointHint(provider));
        }
        pathStyleCheck_->setChecked(quesail::objectStorageDefaultPathStyle(provider));
        tlsCheck_->setChecked(quesail::objectStorageDefaultTls(provider));
    }
}

void ObjectStoragePane::updateHeaderBadge() {
    if (!providerCombo_ || !providerBadge_ || !providerIconLabel_ || !endpointSubtitle_ || !endpointEdit_)
        return;
    const auto provider = quesail::objectStorageProviderFromKey(providerCombo_->currentData().toString());
    providerBadge_->setText(quesail::objectStorageProviderName(provider));
    providerIconLabel_->setPixmap(quesail::ui::databaseIcon(kindForObjectStorageProvider(provider)).pixmap(20, 20));
    endpointSubtitle_->setText(endpointEdit_->text().trimmed());
}

void ObjectStoragePane::applyProfileToForm(const quesail::ObjectStorageProfile &p) {
    updatingForm_ = true;
    nameEdit_->setText(p.name);
    const int idx = providerCombo_->findData(quesail::objectStorageProviderKey(p.provider));
    if (idx >= 0) providerCombo_->setCurrentIndex(idx);
    presetCombo_->clear();
    for (const auto &preset : quesail::objectStorageRegionPresets(p.provider))
        presetCombo_->addItem(preset.label, preset.region);
    endpointEdit_->setText(p.endpoint);
    endpointEdit_->setPlaceholderText(quesail::objectStorageDefaultEndpointHint(p.provider));
    regionEdit_->setText(p.region);
    customDomainEdit_->setText(p.customDomain);
    accessKeyEdit_->setText(p.accessKeyId);
    secretKeyEdit_->setText(p.secretAccessKey);
    sessionTokenEdit_->setText(p.sessionToken);
    pathStyleCheck_->setChecked(p.pathStyle);
    tlsCheck_->setChecked(p.useTls);
    ignoreSslCheck_->setChecked(p.ignoreSslErrors);
    currentBucket_ = p.bucket;
    updatingForm_ = false;
    updateHeaderBadge();
}

quesail::ObjectStorageProfile ObjectStoragePane::currentFormProfile() const {
    quesail::ObjectStorageProfile p;
    p.id = profileCombo_->currentData().toString();
    if (p.id.isEmpty()) p.id = QUuid::createUuid().toString(QUuid::Id128);
    p.name = nameEdit_->text().trimmed();
    p.provider = quesail::objectStorageProviderFromKey(providerCombo_->currentData().toString());
    p.endpoint = endpointEdit_->text().trimmed();
    p.region = regionEdit_->text().trimmed();
    p.bucket = currentBucket_;
    p.customDomain = customDomainEdit_->text().trimmed();
    p.accessKeyId = accessKeyEdit_->text().trimmed();
    p.secretAccessKey = secretKeyEdit_->text();
    p.sessionToken = sessionTokenEdit_->text().trimmed();
    p.pathStyle = pathStyleCheck_->isChecked();
    p.useTls = tlsCheck_->isChecked();
    p.ignoreSslErrors = ignoreSslCheck_->isChecked();
    return p;
}

void ObjectStoragePane::rebuildBreadcrumbs() {
    while (breadcrumbLayout_->count() > 0) {
        QLayoutItem *item = breadcrumbLayout_->takeAt(0);
        if (QWidget *w = item->widget()) w->deleteLater();
        delete item;
    }
    if (currentBucket_.isEmpty()) {
        auto *lbl = new QLabel(quesail::trText(QStringLiteral("未选择存储桶")), breadcrumbBar_);
        breadcrumbLayout_->addWidget(lbl);
        breadcrumbLayout_->addStretch(1);
        return;
    }
    auto *rootBtn = new quesail::ui::PushButton(currentBucket_, breadcrumbBar_);
    rootBtn->setProperty("i18nSkip", true);
    rootBtn->setFlat(true);
    connect(rootBtn, &QPushButton::clicked, this, [this] {
        currentPrefix_.clear();
        prefixEdit_->clear();
        listObjects(currentBucket_, {});
    });
    breadcrumbLayout_->addWidget(rootBtn);

    const QString norm = quesail::normalizeObjectStoragePrefix(currentPrefix_);
    const QStringList parts = norm.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString accum;
    for (const QString &seg : parts) {
        auto *sep = new QLabel(QStringLiteral("/"), breadcrumbBar_);
        breadcrumbLayout_->addWidget(sep);
        accum += seg + QLatin1Char('/');
        const QString targetPrefix = accum;
        auto *btn = new quesail::ui::PushButton(seg, breadcrumbBar_);
        btn->setProperty("i18nSkip", true);
        btn->setFlat(true);
        connect(btn, &QPushButton::clicked, this, [this, targetPrefix] {
            currentPrefix_ = targetPrefix;
            prefixEdit_->setText(currentPrefix_);
            listObjects(currentBucket_, currentPrefix_);
        });
        breadcrumbLayout_->addWidget(btn);
    }
    breadcrumbLayout_->addStretch(1);
}

void ObjectStoragePane::updateFilterAndSummary() {
    if (auto *proxy = static_cast<quesail::ui::ObjectSortProxyModel *>(proxyModel_)) {
        proxy->setKindFilter(kindFilterCombo_->currentData().toInt());
        proxy->setQueryText(objectFilterEdit_->text());
    }
    qint64 totalBytes = 0;
    const int visible = proxyModel_->rowCount();
    for (int r = 0; r < visible; ++r) {
        const QModelIndex idx = proxyModel_->index(r, 0);
        if (!idx.data(kIsFolderRole).toBool())
            totalBytes += proxyModel_->index(r, 2).data(kNumericSizeRole).toLongLong();
    }
    const int selected = objectGrid_->selectionModel()->selectedRows().size();
    summaryLabel_->setText(quesail::trText(QStringLiteral("%1 项 · 已选 %2 · %3"))
                               .arg(visible)
                               .arg(selected)
                               .arg(formatByteSize(totalBytes)));
}

void ObjectStoragePane::updateSelectionActions() {
    QVector<quesail::ObjectStorageEntry> sel;
    selectedObjectEntries(sel);
    const bool hasAny = !sel.isEmpty();
    const bool singleFile = (sel.size() == 1 && !sel.first().folder);
    downloadBtn_->setEnabled(hasAny);
    deleteBtn_->setEnabled(hasAny);
    shareBtn_->setEnabled(singleFile);
    copyMoveBtn_->setEnabled(singleFile);
    bucketSettingsBtn_->setEnabled(!currentBucket_.isEmpty());
    updateFilterAndSummary();
}

void ObjectStoragePane::selectedObjectEntries(QVector<quesail::ObjectStorageEntry> &out) const {
    out.clear();
    const auto rows = objectGrid_->selectionModel()->selectedRows(0);
    for (const QModelIndex &proxyIdx : rows) {
        const QModelIndex srcIdx = proxyModel_->mapToSource(proxyIdx);
        const int entryIdx = srcIdx.data(kEntryIndexRole).toInt();
        if (entryIdx >= 0 && entryIdx < int(entries_.size()))
            out.append(entries_.at(entryIdx));
    }
}

quesail::ObjectStorageEntry ObjectStoragePane::currentSelectedEntry(bool *ok) const {
    if (ok) *ok = false;
    QVector<quesail::ObjectStorageEntry> sel;
    selectedObjectEntries(sel);
    if (sel.size() != 1) return {};
    if (ok) *ok = true;
    return sel.first();
}

void ObjectStoragePane::inspectCurrentObject() {
    bool ok = false;
    const auto entry = currentSelectedEntry(&ok);
    if (!ok || entry.folder || currentBucket_.isEmpty()) {
        inspector_->clearObject();
        return;
    }
    inspector_->inspectObject(currentFormProfile(), currentBucket_, entry);
}

void ObjectStoragePane::attachSslHandler(QNetworkReply *reply) {
    if (reply && ignoreSslCheck_->isChecked()) {
        connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
}

void ObjectStoragePane::abortActiveReply() {
    if (activeReply_) {
        QNetworkReply *reply = activeReply_.data();
        activeReply_.clear();
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    if (inspector_) inspector_->abortPending();
    if (uiReady_) setBusyState(false);
}

void ObjectStoragePane::setBusyState(bool busy, const QString &status, const QString &tone) {
    if (connectBtn_) connectBtn_->setEnabled(!busy);
    if (stopBtn_) stopBtn_->setEnabled(busy);
    if (!status.isEmpty() && statusLabel_) {
        const auto &c = quesail::activeThemeSpec().colors;
        const QString color = (tone == QLatin1String("success")) ? c.success
            : (tone == QLatin1String("danger")) ? c.danger
            : (tone == QLatin1String("warning")) ? c.warning : c.textSecondary;
        statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
        statusLabel_->setText(status);
    }
}

void ObjectStoragePane::listBuckets() {
    abortActiveReply();
    const auto prof = currentFormProfile();
    if (prof.provider == quesail::ObjectStorageProvider::WebDav) {
        setBusyState(true, quesail::trText(QStringLiteral("正在读取存储桶列表")));
        quesail::ui::startWebDavListRequest(network_, prof, {}, {}, this, [this](const auto &list, const QString &err) {
            bucketList_->clear(); bucketNames_.clear();
            if (!err.isEmpty()) { setBusyState(false, err, QStringLiteral("danger")); return; }
            for (const auto &e : list) if (e.folder) { bucketList_->addItem(e.displayName); bucketNames_.append(e.key); }
            if (bucketNames_.isEmpty()) { bucketList_->addItem(QStringLiteral("/")); bucketNames_.append(QStringLiteral("/")); }
            bucketList_->setCurrentRow(0); currentBucket_ = bucketNames_.first(); currentPrefix_.clear();
            setBusyState(false, quesail::trText(QStringLiteral("已读取 %1 个存储桶")).arg(bucketNames_.size()), QStringLiteral("success"));
            listObjects(currentBucket_, {});
        });
        return;
    }
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "GET", {}, {});
        setBusyState(true, quesail::trText(QStringLiteral("正在读取存储桶列表")));
        auto *reply = network_->get(makeSignedRequest(reqData));
        attachSslHandler(reply);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError || code >= 400) {
                setBusyState(false, quesail::trText(QStringLiteral("读取存储桶失败：%1")).arg(s3ErrorSummary(body, errText)), QStringLiteral("danger"));
                return;
            }
            const auto buckets = quesail::parseS3BucketsXml(body);
            bucketList_->clear();
            bucketNames_.clear();
            for (const auto &b : buckets) {
                bucketList_->addItem(b.name);
                bucketNames_.append(b.name);
            }
            setBusyState(false, quesail::trText(QStringLiteral("已读取 %1 个存储桶")).arg(buckets.size()), QStringLiteral("success"));
            if (!buckets.isEmpty()) {
                const int keepIdx = currentBucket_.isEmpty() ? 0 : std::max(0, int(bucketNames_.indexOf(currentBucket_)));
                bucketList_->setCurrentRow(keepIdx);
                currentBucket_ = bucketNames_.at(keepIdx);
                currentPrefix_.clear();
                prefixEdit_->clear();
                listObjects(currentBucket_, currentPrefix_);
            }
        });
    } catch (const std::exception &e) {
        setBusyState(false, QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ObjectStoragePane::openCreateBucketDialog() {
    auto *dlg = new quesail::ui::ObjectStorageCreateBucketDialog(currentFormProfile(), this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &quesail::ui::ObjectStorageCreateBucketDialog::bucketCreated, this, [this](const QString &name) {
        currentBucket_ = name;
        setBusyState(false, quesail::trText(QStringLiteral("已创建存储桶 %1")).arg(name), QStringLiteral("success"));
        listBuckets();
    });
    dlg->open();
}

void ObjectStoragePane::openBucketSettingsDialog(const QString &bucket) {
    const QString target = bucket.trimmed().isEmpty() ? currentBucket_ : bucket.trimmed();
    if (target.isEmpty()) return;
    auto *dlg = new quesail::ui::ObjectStorageBucketDialog(currentFormProfile(), target, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->open();
}

void ObjectStoragePane::deleteBucketWithConfirm(const QString &bucket) {
    if (bucket.isEmpty()) return;
    bool ok = false;
    const QString typed = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("删除存储桶")),
        quesail::trText(QStringLiteral("请输入存储桶名称 %1 以确认删除（仅支持删除空桶）")).arg(bucket),
        QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || typed != bucket) return;
    try {
        const auto s = quesail::signS3Request(currentFormProfile(), "DELETE", bucket, {});
        auto *reply = network_->deleteResource(makeSignedRequest(s));
        attachSslHandler(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, bucket] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setBusyState(false, quesail::trText(QStringLiteral("删除存储桶失败：%1")).arg(s3ErrorSummary(body, errStr)), QStringLiteral("danger"));
                return;
            }
            if (currentBucket_ == bucket) {
                currentBucket_.clear();
                entries_.clear();
                populateObjectModel();
                inspector_->clearObject();
                rebuildBreadcrumbs();
            }
            setBusyState(false, quesail::trText(QStringLiteral("已删除存储桶 %1")).arg(bucket), QStringLiteral("success"));
            listBuckets();
        });
    } catch (const std::exception &ex) {
        setBusyState(false, QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStoragePane::listObjects(const QString &bucket, const QString &prefix, const QString &continuationToken) {
    abortActiveReply();
    const auto prof = currentFormProfile();
    if (prof.provider == quesail::ObjectStorageProvider::WebDav) {
        setBusyState(true, quesail::trText(QStringLiteral("正在列举 %1/%2")).arg(bucket, prefix));
        quesail::ui::startWebDavListRequest(network_, prof, bucket, prefix, this, [this](const auto &list, const QString &err) {
            if (!err.isEmpty()) { setBusyState(false, err, QStringLiteral("danger")); return; }
            entries_ = list; listTruncated_ = false; nextContinuationToken_.clear(); loadMoreBtn_->hide();
            populateObjectModel(); rebuildBreadcrumbs(); updateSelectionActions(); inspector_->clearObject();
            setBusyState(false, quesail::trText(QStringLiteral("当前目录共 %1 项%2")).arg(entries_.size()).arg(QString{}), QStringLiteral("success"));
        });
        return;
    }
    const bool append = !continuationToken.isEmpty();
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("delimiter"), QStringLiteral("/")},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        if (!prefix.isEmpty()) query.insert(QStringLiteral("prefix"), prefix);
        if (append) query.insert(QStringLiteral("continuation-token"), continuationToken);

        const auto reqData = quesail::signS3Request(currentFormProfile(), "GET", bucket, {}, query);
        setBusyState(true, quesail::trText(QStringLiteral("正在列举 %1/%2")).arg(bucket, prefix));
        auto *reply = network_->get(makeSignedRequest(reqData));
        attachSslHandler(reply);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, bucket, prefix, append] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errText = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setBusyState(false, quesail::trText(QStringLiteral("读取对象失败：%1")).arg(s3ErrorSummary(body, errText)), QStringLiteral("danger"));
                return;
            }
            const auto list = quesail::parseS3ListObjectsV2Xml(body, prefix);
            if (append) entries_.append(list.entries);
            else entries_ = list.entries;
            listTruncated_ = list.truncated;
            nextContinuationToken_ = list.nextContinuationToken;
            loadMoreBtn_->setVisible(listTruncated_ && !nextContinuationToken_.isEmpty());
            populateObjectModel();
            rebuildBreadcrumbs();
            updateSelectionActions();
            if (!append) inspector_->clearObject();
            setBusyState(false, quesail::trText(QStringLiteral("当前目录共 %1 项%2"))
                                    .arg(entries_.size())
                                    .arg(listTruncated_ ? quesail::trText(QStringLiteral("（尚有更多）")) : QString{}),
                         QStringLiteral("success"));
        });
    } catch (const std::exception &e) {
        setBusyState(false, QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ObjectStoragePane::populateObjectModel() {
    using Icon = quesail::ui::QuickActionIcon;
    objectModel_->removeRows(0, objectModel_->rowCount());
    const QIcon folderIcon = quesail::ui::quickActionIcon(Icon::Folder, false);
    const QIcon fileIcon = quesail::ui::quickActionIcon(Icon::Document, false);
    for (int i = 0; i < int(entries_.size()); ++i) {
        const auto &entry = entries_.at(i);
        auto *name = new QStandardItem(entry.folder ? folderIcon : fileIcon, entry.displayName);
        name->setData(i, kEntryIndexRole);
        name->setData(entry.folder, kIsFolderRole);
        name->setData(entry.key, Qt::ToolTipRole);
        auto *kindItem = new QStandardItem(quesail::trText(entry.folder ? QStringLiteral("目录") : QStringLiteral("文件")));
        auto *sizeItem = new QStandardItem(entry.folder ? QStringLiteral("-") : formatByteSize(entry.size));
        sizeItem->setData(entry.folder ? -1LL : entry.size, kNumericSizeRole);
        sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto *classItem = new QStandardItem(entry.folder ? QString{} : entry.storageClass);
        auto *modItem = new QStandardItem(entry.lastModified);
        auto *etagItem = new QStandardItem(entry.etag);
        objectModel_->appendRow({name, kindItem, sizeItem, classItem, modItem, etagItem});
    }
    updateFilterAndSummary();
}

void ObjectStoragePane::uploadObjectFiles() {
    if (currentBucket_.isEmpty()) {
        setBusyState(false, quesail::trText(QStringLiteral("请先选择一个存储桶")), QStringLiteral("warning"));
        return;
    }
    const QStringList files = QFileDialog::getOpenFileNames(
        this, quesail::trText(QStringLiteral("选择要上传的文件")), quesail::ui::defaultOpenDirectory(this));
    if (files.isEmpty()) return;
    enqueueLocalDropPaths(files);
}

void ObjectStoragePane::uploadObjectFolder() {
    if (currentBucket_.isEmpty()) {
        setBusyState(false, quesail::trText(QStringLiteral("请先选择一个存储桶")), QStringLiteral("warning"));
        return;
    }
    const QString dirPath = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择要上传的文件夹")), quesail::ui::defaultOpenDirectory(this));
    if (dirPath.isEmpty()) return;
    const QString dirName = QFileInfo(dirPath).fileName();
    const QString basePrefix = dirName.isEmpty() ? currentPrefix_ : quesail::normalizeObjectStoragePrefix(currentPrefix_ + dirName);
    const int queued = transferManager_->enqueueUploadFolder(currentFormProfile(), currentBucket_, basePrefix, dirPath);
    if (queued > 0) {
        transferToggleBtn_->setChecked(true);
        setBusyState(false, quesail::trText(QStringLiteral("已加入 %1 个上传任务")).arg(queued));
    }
}

void ObjectStoragePane::enqueueLocalDropPaths(const QStringList &paths) {
    int queued = 0;
    const auto prof = currentFormProfile();
    for (const QString &path : paths) {
        const QFileInfo fi(path);
        if (!fi.exists()) continue;
        if (fi.isDir()) {
            const QString basePrefix = quesail::normalizeObjectStoragePrefix(currentPrefix_ + fi.fileName());
            queued += transferManager_->enqueueUploadFolder(prof, currentBucket_, basePrefix, path);
        } else {
            transferManager_->enqueueUpload(prof, currentBucket_, currentPrefix_ + fi.fileName(), path);
            ++queued;
        }
    }
    if (queued > 0) {
        transferToggleBtn_->setChecked(true);
        setBusyState(false, quesail::trText(QStringLiteral("已加入 %1 个上传任务")).arg(queued));
    }
}

void ObjectStoragePane::downloadSelectedObjects() {
    QVector<quesail::ObjectStorageEntry> sel;
    selectedObjectEntries(sel);
    if (sel.isEmpty() || currentBucket_.isEmpty()) return;
    const auto prof = currentFormProfile();
    if (sel.size() == 1 && !sel.first().folder) {
        const auto &e = sel.first();
        const QString savePath = QFileDialog::getSaveFileName(
            this, quesail::trText(QStringLiteral("下载对象")),
            quesail::ui::defaultSaveFilePath(this, e.displayName.isEmpty() ? QStringLiteral("download") : e.displayName));
        if (savePath.isEmpty()) return;
        transferManager_->enqueueDownload(prof, currentBucket_, e.key, savePath);
        transferToggleBtn_->setChecked(true);
        return;
    }
    const QString targetDir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择下载保存目录")), quesail::ui::defaultOpenDirectory(this));
    if (targetDir.isEmpty()) return;
    int queued = 0;
    for (const auto &e : sel) {
        if (e.folder) {
            downloadFolderRecursive(currentBucket_, e.key, targetDir, {}, e.key);
        } else {
            transferManager_->enqueueDownload(prof, currentBucket_, e.key,
                                              QDir(targetDir).filePath(e.displayName));
            ++queued;
        }
    }
    transferToggleBtn_->setChecked(true);
    if (queued > 0)
        setBusyState(false, quesail::trText(QStringLiteral("已加入 %1 个下载任务")).arg(queued));
}

void ObjectStoragePane::downloadFolderRecursive(const QString &bucket, const QString &prefix,
                                                const QString &localDir, const QString &token,
                                                const QString &rootPrefix) {
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("prefix"), prefix},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        if (!token.isEmpty()) query.insert(QStringLiteral("continuation-token"), token);
        const auto s = quesail::signS3Request(currentFormProfile(), "GET", bucket, {}, query);
        auto *reply = network_->get(makeSignedRequest(s));
        attachSslHandler(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, bucket, prefix, localDir, rootPrefix] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (code >= 400) return;
            const auto list = quesail::parseS3ListObjectsV2Xml(body);
            const auto prof = currentFormProfile();
            const QString folderBase = QFileInfo(rootPrefix.chopped(rootPrefix.endsWith('/') ? 1 : 0)).fileName();
            for (const auto &e : list.entries) {
                if (e.folder || e.key.endsWith('/')) continue;
                QString rel = e.key.startsWith(rootPrefix) ? e.key.mid(int(rootPrefix.size())) : e.displayName;
                const QString dst = QDir(localDir).filePath(folderBase.isEmpty() ? rel : (folderBase + QLatin1Char('/') + rel));
                transferManager_->enqueueDownload(prof, bucket, e.key, dst);
            }
            if (list.truncated && !list.nextContinuationToken.isEmpty())
                downloadFolderRecursive(bucket, prefix, localDir, list.nextContinuationToken, rootPrefix);
        });
    } catch (const std::exception &) {
    }
}

void ObjectStoragePane::createFolder() {
    if (currentBucket_.isEmpty()) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, quesail::trText(QStringLiteral("新建目录")),
                                               quesail::trText(QStringLiteral("目录名称")),
                                               QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const QString key = quesail::normalizeObjectStoragePrefix(currentPrefix_ + name);
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "PUT", currentBucket_, key,
                                                    {}, {}, QByteArrayLiteral("application/x-directory"));
        auto *reply = network_->put(makeSignedRequest(reqData), QByteArray{});
        attachSslHandler(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setBusyState(false, quesail::trText(QStringLiteral("新建目录失败：%1")).arg(s3ErrorSummary(body, errStr)), QStringLiteral("danger"));
                return;
            }
            listObjects(currentBucket_, currentPrefix_);
        });
    } catch (const std::exception &e) {
        setBusyState(false, QString::fromUtf8(e.what()), QStringLiteral("danger"));
    }
}

void ObjectStoragePane::openCopyMoveDialog(bool defaultMove) {
    bool ok = false;
    const auto entry = currentSelectedEntry(&ok);
    if (!ok || entry.folder || currentBucket_.isEmpty()) return;
    QStringList buckets = bucketNames_;
    if (buckets.isEmpty()) buckets.append(currentBucket_);
    auto *dlg = new quesail::ui::ObjectStorageCopyMoveDialog(currentFormProfile(), currentBucket_, entry.key, buckets, defaultMove, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    connect(dlg, &quesail::ui::ObjectStorageCopyMoveDialog::operationCompleted, this, [this](const QString &, const QString &, bool) {
        listObjects(currentBucket_, currentPrefix_);
    });
    dlg->open();
}

void ObjectStoragePane::openPresignDialog() {
    bool ok = false;
    const auto entry = currentSelectedEntry(&ok);
    if (!ok || entry.folder || currentBucket_.isEmpty()) return;
    auto *dlg = new quesail::ui::ObjectStoragePresignDialog(currentFormProfile(), currentBucket_, entry.key, this);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->open();
}

void ObjectStoragePane::copySelectedUri(bool publicUrl) {
    bool ok = false;
    const auto entry = currentSelectedEntry(&ok);
    if (!ok || currentBucket_.isEmpty()) return;
    const QString text = publicUrl
        ? quesail::buildObjectPublicUrl(currentFormProfile(), currentBucket_, entry.key)
        : quesail::buildS3Uri(currentBucket_, entry.key);
    if (auto *cb = QApplication::clipboard())
        cb->setText(text);
    setBusyState(false, publicUrl
        ? quesail::trText(QStringLiteral("已复制访问地址"))
        : quesail::trText(QStringLiteral("已复制 S3 URI")),
        QStringLiteral("success"));
}

void ObjectStoragePane::deleteSelectedObjects() {
    QVector<quesail::ObjectStorageEntry> sel;
    selectedObjectEntries(sel);
    if (sel.isEmpty() || currentBucket_.isEmpty()) return;
    const QString prompt = sel.size() == 1
        ? quesail::trText(QStringLiteral("确定删除 %1 ？")).arg(sel.first().key)
        : quesail::trText(QStringLiteral("确定删除所选的 %1 项（含目录下全部对象）？")).arg(sel.size());
    if (QMessageBox::question(this, quesail::trText(QStringLiteral("删除对象")), prompt) != QMessageBox::Yes)
        return;

    QStringList directKeys;
    QStringList folderPrefixes;
    for (const auto &e : sel) {
        if (e.folder) folderPrefixes.append(e.key);
        else directKeys.append(e.key);
    }
    if (!directKeys.isEmpty())
        executeBatchDelete(currentBucket_, directKeys);
    for (const QString &fp : folderPrefixes)
        collectFolderKeysForDelete(currentBucket_, fp, {}, {});
}

void ObjectStoragePane::collectFolderKeysForDelete(const QString &bucket, const QString &prefix,
                                                   const QString &token, const QStringList &accumulated) {
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("prefix"), prefix},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        if (!token.isEmpty()) query.insert(QStringLiteral("continuation-token"), token);
        const auto s = quesail::signS3Request(currentFormProfile(), "GET", bucket, {}, query);
        auto *reply = network_->get(makeSignedRequest(s));
        attachSslHandler(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, bucket, prefix, accumulated] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (code >= 400) return;
            const auto list = quesail::parseS3ListObjectsV2Xml(body);
            QStringList keys = accumulated;
            for (const auto &e : list.entries) keys.append(e.key);
            if (list.truncated && !list.nextContinuationToken.isEmpty()) {
                collectFolderKeysForDelete(bucket, prefix, list.nextContinuationToken, keys);
            } else if (!keys.isEmpty()) {
                executeBatchDelete(bucket, keys);
            }
        });
    } catch (const std::exception &) {
    }
}

void ObjectStoragePane::executeBatchDelete(const QString &bucket, const QStringList &keys) {
    if (keys.isEmpty()) return;
    try {
        if (keys.size() == 1) {
            const auto s = quesail::signS3Request(currentFormProfile(), "DELETE", bucket, keys.first());
            auto *reply = network_->deleteResource(makeSignedRequest(s));
            attachSslHandler(reply);
            connect(reply, &QNetworkReply::finished, this, [this, reply] {
                const auto body = reply->readAll();
                const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = reply->error();
                const QString errStr = reply->errorString();
                reply->deleteLater();
                if (err != QNetworkReply::NoError || code >= 400) {
                    setBusyState(false, quesail::trText(QStringLiteral("删除失败：%1")).arg(s3ErrorSummary(body, errStr)), QStringLiteral("danger"));
                    return;
                }
                listObjects(currentBucket_, currentPrefix_);
            });
            return;
        }
        QByteArray contentMd5;
        const QByteArray xml = quesail::buildS3DeleteObjectsXml(keys, &contentMd5);
        QMap<QByteArray, QByteArray> extra;
        if (!contentMd5.isEmpty()) extra.insert(QByteArrayLiteral("Content-MD5"), contentMd5);
        const auto s = quesail::signS3Request(currentFormProfile(), "POST", bucket, {},
                                              {{QStringLiteral("delete"), QString{}}},
                                              xml, QByteArrayLiteral("application/xml"), {}, extra);
        auto *reply = network_->post(makeSignedRequest(s), xml);
        attachSslHandler(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, total = keys.size()] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setBusyState(false, quesail::trText(QStringLiteral("批量删除失败：%1")).arg(s3ErrorSummary(body, errStr)), QStringLiteral("danger"));
                return;
            }
            const auto res = quesail::parseS3DeleteObjectsResultXml(body);
            setBusyState(false, res.errors.isEmpty()
                ? quesail::trText(QStringLiteral("已删除 %1 个对象")).arg(total)
                : quesail::trText(QStringLiteral("已删除 %1 项，%2 项失败")).arg(res.deleted.size()).arg(res.errors.size()),
                res.errors.isEmpty() ? QStringLiteral("success") : QStringLiteral("warning"));
            listObjects(currentBucket_, currentPrefix_);
        });
    } catch (const std::exception &ex) {
        setBusyState(false, QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}
