#include "object_storage_pane.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/local_store.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

namespace {
constexpr qint64 kMaxObjectPreviewBytes = 256 * 1024;
constexpr qint64 kMaxObjectUploadBytes = 64 * 1024 * 1024;

QString formatByteSize(qint64 bytes) {
    if (bytes < 1024) return QString::number(bytes) + QStringLiteral(" B");
    if (bytes < 1024 * 1024) return QString::number(bytes / 1024.0, 'f', 1) + QStringLiteral(" KiB");
    if (bytes < 1024LL * 1024 * 1024) return QString::number(bytes / (1024.0 * 1024.0), 'f', 2) + QStringLiteral(" MiB");
    return QString::number(bytes / (1024.0 * 1024.0 * 1024.0), 'f', 2) + QStringLiteral(" GiB");
}
} // namespace

ObjectStoragePane::ObjectStoragePane(const QString &dataDirectory, QWidget *parent)
    : WorkspacePane(parent), dataDirectory_(dataDirectory), network_(new QNetworkAccessManager(this)) {
    using namespace quesail;
    using namespace quesail::ui;
    using Icon = QuickActionIcon;

    kind = WorkspaceTabKind::Definition;
    setObjectName("objectStoragePane");

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    titleLabel_ = new QLabel("对象存储管理（OSS / COS / S3 / 七牛云）");
    titleLabel_->setObjectName("sectionTitle");
    topRow->addWidget(titleLabel_);
    topRow->addStretch();

    profileCombo_ = new Select;
    profileCombo_->setObjectName("objectStorageProfileSelect");
    profileCombo_->setMinimumWidth(180);
    topRow->addWidget(profileCombo_);

    auto *addProfileBtn = new Button("新增配置", "objectStorageAddProfile", Icon::Add);
    auto *saveProfileBtn = new Button("保存配置", "objectStorageSaveProfile", Icon::Save);
    auto *deleteProfileBtn = new Button("删除配置", "objectStorageDeleteProfile", Icon::Remove);
    connectBtn_ = new Button("连接并列出存储桶", "objectStorageConnect", Icon::Refresh);
    connectBtn_->setProperty("primary", true);
    stopBtn_ = new Button("停止", "objectStorageStop", Icon::Stop);
    stopBtn_->setEnabled(false);

    for (QToolButton *btn : std::initializer_list<QToolButton *>{addProfileBtn, saveProfileBtn, deleteProfileBtn, connectBtn_, stopBtn_})
        topRow->addWidget(btn);
    root->addLayout(topRow);

    auto *connBox = new QGroupBox("连接配置（密钥仅在当前会话使用，不落盘保存）");
    connBox_ = connBox;
    auto *connLayout = new QHBoxLayout(connBox);
    connLayout->setContentsMargins(10, 8, 10, 8);
    auto *leftForm = new QFormLayout;
    auto *rightForm = new QFormLayout;
    connLayout->addLayout(leftForm, 1);
    connLayout->addLayout(rightForm, 1);

    providerCombo_ = new Select;
    providerCombo_->setObjectName("objectStorageProvider");
    for (auto p : {ObjectStorageProvider::MinIo, ObjectStorageProvider::AliyunOss,
                   ObjectStorageProvider::TencentCos, ObjectStorageProvider::AmazonS3,
                   ObjectStorageProvider::QiniuKodo, ObjectStorageProvider::CustomS3}) {
        providerCombo_->addItem(objectStorageProviderName(p), objectStorageProviderKey(p));
    }

    nameEdit_ = new TextInput;
    nameEdit_->setObjectName("objectStorageName");
    endpointEdit_ = new TextInput;
    endpointEdit_->setObjectName("objectStorageEndpoint");
    regionEdit_ = new TextInput;
    regionEdit_->setObjectName("objectStorageRegion");
    regionEdit_->setText("us-east-1");
    accessKeyEdit_ = new TextInput;
    accessKeyEdit_->setObjectName("objectStorageAccessKey");
    secretKeyEdit_ = new TextInput;
    secretKeyEdit_->setObjectName("objectStorageSecretKey");
    secretKeyEdit_->setEchoMode(QLineEdit::Password);
    pathStyleCheck_ = new CheckBox("使用 Path-Style 请求（MinIO 建议开启）");
    pathStyleCheck_->setObjectName("objectStoragePathStyle");
    tlsCheck_ = new CheckBox("启用 HTTPS");
    tlsCheck_->setObjectName("objectStorageUseTls");
    tlsCheck_->setChecked(true);

    leftForm->addRow("配置名称", nameEdit_);
    leftForm->addRow("服务厂商", providerCombo_);
    leftForm->addRow("Endpoint", endpointEdit_);
    leftForm->addRow("Region", regionEdit_);

    rightForm->addRow("Access Key ID", accessKeyEdit_);
    rightForm->addRow("Secret Access Key", secretKeyEdit_);
    auto *flagsRow = new QHBoxLayout;
    flagsRow->addWidget(pathStyleCheck_);
    flagsRow->addWidget(tlsCheck_);
    flagsRow->addStretch();
    rightForm->addRow("传输选项", flagsRow);
    root->addWidget(connBox);

    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);

    auto *bucketPanel = new QWidget;
    auto *bucketLayout = new QVBoxLayout(bucketPanel);
    bucketLayout->setContentsMargins(0, 0, 4, 0);
    bucketLayout->addWidget(new QLabel("存储桶（Bucket）"));
    bucketList_ = new QListWidget;
    bucketList_->setObjectName("objectStorageBucketList");
    bucketLayout->addWidget(bucketList_, 1);
    splitter->addWidget(bucketPanel);

    auto *rightSplitter = new QSplitter(Qt::Vertical);
    rightSplitter->setChildrenCollapsible(false);

    auto *objectPanel = new QWidget;
    auto *objectLayout = new QVBoxLayout(objectPanel);
    objectLayout->setContentsMargins(4, 0, 0, 0);

    auto *pathBar = new QHBoxLayout;
    compactToolbarRow(pathBar, 0, 0, 0);
    prefixEdit_ = new TextInput;
    prefixEdit_->setObjectName("objectStoragePrefix");
    prefixEdit_->setPlaceholderText("对象前缀，例如 logs/2026/");
    auto *upBtn = new Button("上级目录", "objectStorageUpPrefix", Icon::Up);
    auto *refreshObjBtn = new Button("刷新", "objectStorageRefreshObjects", Icon::Refresh);
    auto *uploadBtn = new Button("上传文件", "objectStorageUpload", Icon::Import);
    auto *downloadBtn = new Button("下载", "objectStorageDownload", Icon::Export);
    auto *newFolderBtn = new Button("新建目录", "objectStorageNewFolder", Icon::NewFolder);
    auto *previewBtn = new Button("预览文本", "objectStoragePreview", Icon::Document);
    auto *deleteBtn = new Button("删除", "objectStorageDelete", Icon::Remove);
    auto *copyUrlBtn = new Button("复制地址", "objectStorageCopyUrl", Icon::Copy);
    pathBar->addWidget(prefixEdit_, 1);
    for (auto *btn : {upBtn, refreshObjBtn, uploadBtn, downloadBtn, newFolderBtn, previewBtn, deleteBtn, copyUrlBtn})
        pathBar->addWidget(btn);
    objectLayout->addLayout(pathBar);

    objectModel_ = new QStandardItemModel(this);
    objectModel_->setHorizontalHeaderLabels({"名称", "类型", "大小", "更新时间", "ETag"});
    objectGrid_ = new ObjectGrid;
    objectGrid_->setObjectName("objectStorageObjectGrid");
    objectGrid_->setModel(objectModel_);
    objectGrid_->setSelectionBehavior(QAbstractItemView::SelectRows);
    objectGrid_->setSelectionMode(QAbstractItemView::SingleSelection);
    objectGrid_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    objectGrid_->verticalHeader()->hide();
    objectGrid_->horizontalHeader()->setStretchLastSection(true);
    objectGrid_->setColumnWidth(0, 260);
    objectGrid_->setColumnWidth(1, 70);
    objectGrid_->setColumnWidth(2, 95);
    objectGrid_->setColumnWidth(3, 165);
    objectLayout->addWidget(objectGrid_, 1);
    rightSplitter->addWidget(objectPanel);

    auto *previewPanel = new QWidget;
    auto *previewLayout = new QVBoxLayout(previewPanel);
    previewLayout->setContentsMargins(4, 2, 0, 0);
    previewLayout->addWidget(new QLabel("对象内容预览（最多 256 KiB）"));
    previewEdit_ = new QPlainTextEdit;
    previewEdit_->setObjectName("objectStoragePreviewText");
    previewEdit_->setReadOnly(true);
    previewLayout->addWidget(previewEdit_, 1);
    rightSplitter->addWidget(previewPanel);
    rightSplitter->setSizes({320, 180});

    splitter->addWidget(rightSplitter);
    splitter->setSizes({210, 760});
    root->addWidget(splitter, 1);

    statusLabel_ = new QLabel("填写 Endpoint 与凭据后点击“连接并列出存储桶”");
    statusLabel_->setObjectName("objectStorageStatus");
    root->addWidget(statusLabel_);

    connect(providerCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const auto provider = quesail::objectStorageProviderFromKey(providerCombo_->currentData().toString());
        endpointEdit_->setPlaceholderText(quesail::objectStorageDefaultEndpointHint(provider));
        if (endpointEdit_->text().trimmed().isEmpty())
            pathStyleCheck_->setChecked(provider == quesail::ObjectStorageProvider::MinIo ||
                                        provider == quesail::ObjectStorageProvider::CustomS3);
    });
    connect(profileCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index >= 0 && index < profiles_.size())
            applyProfileToForm(profiles_.at(index));
    });
    connect(addProfileBtn, &QToolButton::clicked, this, [this] {
        quesail::ObjectStorageProfile fresh;
        fresh.id = QUuid::createUuid().toString(QUuid::Id128);
        fresh.name = quesail::trText(QString("存储配置 %1")).arg(profiles_.size() + 1);
        fresh.endpoint = QStringLiteral("127.0.0.1:9000");
        profiles_.append(fresh);
        profileCombo_->addItem(fresh.name, fresh.id);
        profileCombo_->setCurrentIndex(profiles_.size() - 1);
        saveProfiles();
    });
    connect(saveProfileBtn, &QToolButton::clicked, this, [this] {
        auto current = currentFormProfile();
        if (current.name.isEmpty()) current.name = current.endpoint.isEmpty() ? QStringLiteral("未命名存储") : current.endpoint;
        const int idx = profileCombo_->currentIndex();
        if (idx >= 0 && idx < profiles_.size()) {
            current.id = profiles_[idx].id;
            profiles_[idx] = current;
            profileCombo_->setItemText(idx, current.name);
        } else {
            profiles_.append(current);
            profileCombo_->addItem(current.name, current.id);
            profileCombo_->setCurrentIndex(profiles_.size() - 1);
        }
        saveProfiles();
        statusLabel_->setText("已保存对象存储连接配置（不含 Secret Key）");
    });
    connect(deleteProfileBtn, &QToolButton::clicked, this, [this] {
        const int idx = profileCombo_->currentIndex();
        if (idx < 0 || idx >= profiles_.size()) return;
        profiles_.removeAt(idx);
        profileCombo_->removeItem(idx);
        saveProfiles();
        statusLabel_->setText("已删除对象存储配置");
    });

    connect(connectBtn_, &QToolButton::clicked, this, &ObjectStoragePane::listBuckets);
    connect(stopBtn_, &QToolButton::clicked, this, &ObjectStoragePane::abortActiveReply);
    connect(bucketList_, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        if (!item) return;
        currentBucket_ = item->text();
        currentPrefix_.clear();
        prefixEdit_->clear();
        listObjects(currentBucket_, currentPrefix_);
    });
    connect(bucketList_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item || item->text() == currentBucket_) return;
        currentBucket_ = item->text();
        currentPrefix_.clear();
        prefixEdit_->clear();
        listObjects(currentBucket_, currentPrefix_);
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
        if (!currentBucket_.isEmpty())
            listObjects(currentBucket_, currentPrefix_);
        else
            listBuckets();
    });
    connect(objectGrid_, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        if (!index.isValid() || index.row() >= entries_.size()) return;
        const auto &entry = entries_.at(index.row());
        if (entry.folder) {
            currentPrefix_ = entry.key;
            prefixEdit_->setText(currentPrefix_);
            listObjects(currentBucket_, currentPrefix_);
        } else {
            previewSelectedObject();
        }
    });
    connect(previewBtn, &QToolButton::clicked, this, &ObjectStoragePane::previewSelectedObject);
    connect(downloadBtn, &QToolButton::clicked, this, &ObjectStoragePane::downloadSelectedObject);
    connect(uploadBtn, &QToolButton::clicked, this, &ObjectStoragePane::uploadObjectFile);
    connect(newFolderBtn, &QToolButton::clicked, this, &ObjectStoragePane::createFolder);
    connect(deleteBtn, &QToolButton::clicked, this, &ObjectStoragePane::deleteSelectedObject);
    connect(copyUrlBtn, &QToolButton::clicked, this, [this] {
        const auto index = objectGrid_->currentIndex();
        if (!index.isValid() || index.row() >= entries_.size() || currentBucket_.isEmpty()) return;
        try {
            const auto signedReq = quesail::signS3Request(currentFormProfile(), "GET", currentBucket_, entries_.at(index.row()).key);
            QApplication::clipboard()->setText(signedReq.url.toString());
            statusLabel_->setText("已复制对象地址到剪贴板");
        } catch (const std::exception &e) {
            statusLabel_->setText(QString::fromUtf8(e.what()));
        }
    });

    loadProfiles();
    if (!profiles_.isEmpty())
        applyProfileToForm(profiles_.first());
    else
        endpointEdit_->setPlaceholderText(quesail::objectStorageDefaultEndpointHint(quesail::ObjectStorageProvider::MinIo));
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
    if (!boundInitialBucket_.isEmpty()) s3.bucket = boundInitialBucket_;
    titleLabel_->setText(QStringLiteral("%1 · %2").arg(profile.name, quesail::databaseKindName(profile.driver)));

    profileCombo_->hide();
    if (connBox_) connBox_->hide();
    for (const char *btnName : {"objectStorageAddProfile", "objectStorageSaveProfile", "objectStorageDeleteProfile"}) {
        if (auto *btn = findChild<QToolButton *>(QString::fromLatin1(btnName))) btn->hide();
    }
    if (connectBtn_) connectBtn_->setText(QStringLiteral("刷新"));

    applyProfileToForm(s3);
    if (!s3.bucket.isEmpty()) {
        currentBucket_ = s3.bucket;
        bucketList_->addItem(s3.bucket);
        bucketList_->setCurrentRow(0);
    }

    QTimer::singleShot(0, this, [this, bucket = s3.bucket] {
        if (!bucket.isEmpty()) listObjects(bucket, {});
        else listBuckets();
    });
}

ObjectStoragePane::~ObjectStoragePane() {
    abortActiveReply();
}

QJsonObject ObjectStoragePane::sessionState() const {
    return {
        {QStringLiteral("kind"), QStringLiteral("objectStorage")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("bucket"), currentBucket_}
    };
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
    } catch (...) {}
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
    } catch (...) {}
}

void ObjectStoragePane::applyProfileToForm(const quesail::ObjectStorageProfile &p) {
    nameEdit_->setText(p.name);
    const int idx = providerCombo_->findData(quesail::objectStorageProviderKey(p.provider));
    if (idx >= 0) providerCombo_->setCurrentIndex(idx);
    endpointEdit_->setText(p.endpoint);
    regionEdit_->setText(p.region);
    accessKeyEdit_->setText(p.accessKeyId);
    secretKeyEdit_->setText(p.secretAccessKey);
    pathStyleCheck_->setChecked(p.pathStyle);
    tlsCheck_->setChecked(p.useTls);
    currentBucket_ = p.bucket;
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
    p.accessKeyId = accessKeyEdit_->text().trimmed();
    p.secretAccessKey = secretKeyEdit_->text();
    p.pathStyle = pathStyleCheck_->isChecked();
    p.useTls = tlsCheck_->isChecked();
    return p;
}

void ObjectStoragePane::abortActiveReply() {
    if (activeReply_) {
        activeReply_->abort();
        activeReply_->deleteLater();
        activeReply_.clear();
    }
    setBusyState(false);
}

void ObjectStoragePane::setBusyState(bool busy, const QString &status) {
    connectBtn_->setEnabled(!busy);
    stopBtn_->setEnabled(busy);
    if (!status.isEmpty()) statusLabel_->setText(status);
}

void ObjectStoragePane::listBuckets() {
    abortActiveReply();
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "GET", {}, {});
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        setBusyState(true, QStringLiteral("正在读取存储桶列表…"));
        auto *reply = network_->get(request);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto body = reply->readAll();
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(body.isEmpty()
                    ? quesail::trText(QStringLiteral("读取存储桶失败：%1")).arg(errText)
                    : quesail::trText(QStringLiteral("读取存储桶失败：%1 · %2")).arg(errText, QString::fromUtf8(body.left(240))));
                return;
            }
            const auto buckets = quesail::parseS3BucketsXml(body);
            bucketList_->clear();
            for (const auto &b : buckets)
                bucketList_->addItem(b.name);
            statusLabel_->setText(quesail::trText(QString("已读取 %1 个存储桶")).arg(buckets.size()));
            if (!buckets.isEmpty()) {
                bucketList_->setCurrentRow(0);
                currentBucket_ = buckets.first().name;
                currentPrefix_.clear();
                prefixEdit_->clear();
                listObjects(currentBucket_, currentPrefix_);
            }
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ObjectStoragePane::listObjects(const QString &bucket, const QString &prefix) {
    abortActiveReply();
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("delimiter"), QStringLiteral("/")},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        if (!prefix.isEmpty())
            query.insert(QStringLiteral("prefix"), prefix);
        const auto reqData = quesail::signS3Request(currentFormProfile(), "GET", bucket, {}, query);
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        setBusyState(true, quesail::trText(QString("正在列举 %1/%2…")).arg(bucket, prefix));
        auto *reply = network_->get(request);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, bucket, prefix] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto body = reply->readAll();
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(quesail::trText(QStringLiteral("读取对象失败：%1")).arg(errText));
                return;
            }
            const auto list = quesail::parseS3ListObjectsV2Xml(body, prefix);
            entries_ = list.entries;
            objectModel_->removeRows(0, objectModel_->rowCount());
            for (const auto &entry : entries_) {
                auto *name = new QStandardItem(entry.displayName);
                auto *kindItem = new QStandardItem(quesail::trText(entry.folder ? QStringLiteral("目录") : QStringLiteral("对象")));
                auto *sizeItem = new QStandardItem(entry.folder ? QStringLiteral("-") : formatByteSize(entry.size));
                auto *modItem = new QStandardItem(entry.lastModified);
                auto *etagItem = new QStandardItem(entry.etag);
                objectModel_->appendRow({name, kindItem, sizeItem, modItem, etagItem});
            }
            statusLabel_->setText(quesail::trText(QString("当前目录共 %1 项%2"))
                                      .arg(entries_.size())
                                      .arg(list.truncated ? QStringLiteral("（结果已截断）") : QString{}));
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ObjectStoragePane::previewSelectedObject() {
    const auto idx = objectGrid_->currentIndex();
    if (!idx.isValid() || idx.row() >= entries_.size() || currentBucket_.isEmpty()) return;
    const auto &entry = entries_.at(idx.row());
    if (entry.folder) return;
    abortActiveReply();
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "GET", currentBucket_, entry.key);
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        request.setRawHeader("Range", QString("bytes=0-%1").arg(kMaxObjectPreviewBytes - 1).toLatin1());
        setBusyState(true, "正在读取对象预览…");
        auto *reply = network_->get(request);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, entry] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto data = reply->read(kMaxObjectPreviewBytes);
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(quesail::trText(QStringLiteral("预览失败：%1")).arg(errText));
                return;
            }
            previewEdit_->setPlainText(QString::fromUtf8(data));
            statusLabel_->setText(quesail::trText(QString("已预览 %1（%2）")).arg(entry.key, formatByteSize(data.size())));
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ObjectStoragePane::downloadSelectedObject() {
    const auto idx = objectGrid_->currentIndex();
    if (!idx.isValid() || idx.row() >= entries_.size() || currentBucket_.isEmpty()) return;
    const auto &entry = entries_.at(idx.row());
    if (entry.folder) return;
    const QString savePath = QFileDialog::getSaveFileName(
        this, "下载对象",
        quesail::ui::defaultSaveFilePath(
            this, entry.displayName.trimmed().isEmpty() ? QStringLiteral("download") : entry.displayName.trimmed()));
    if (savePath.isEmpty()) return;
    abortActiveReply();
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "GET", currentBucket_, entry.key);
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        setBusyState(true, quesail::trText(QStringLiteral("正在下载 %1")).arg(entry.key));
        auto *reply = network_->get(request);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, savePath, key = entry.key] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto data = reply->readAll();
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(quesail::trText(QStringLiteral("下载失败：%1")).arg(errText));
                return;
            }
            QFile out(savePath);
            if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size()) {
                statusLabel_->setText("保存本地文件失败");
                return;
            }
            statusLabel_->setText(quesail::trText(QString("已下载 %1 到 %2")).arg(key, savePath));
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ObjectStoragePane::uploadObjectFile() {
    if (currentBucket_.isEmpty()) {
        statusLabel_->setText("请先选择一个存储桶");
        return;
    }
    const QString localPath = QFileDialog::getOpenFileName(
        this, "选择要上传的文件", quesail::ui::defaultOpenDirectory(this));
    if (localPath.isEmpty()) return;
    QFile file(localPath);
    if (!file.open(QIODevice::ReadOnly)) {
        statusLabel_->setText("无法读取本地文件");
        return;
    }
    if (file.size() > kMaxObjectUploadBytes) {
        statusLabel_->setText("单次上传限制为 64 MiB");
        return;
    }
    const QByteArray payload = file.readAll();
    const QString key = currentPrefix_ + QFileInfo(localPath).fileName();
    abortActiveReply();
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "PUT", currentBucket_, key, {},
                                                    payload, "application/octet-stream");
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        setBusyState(true, quesail::trText(QStringLiteral("正在上传 %1")).arg(key));
        auto *reply = network_->put(request, payload);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, key] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(quesail::trText(QStringLiteral("上传失败：%1")).arg(errText));
                return;
            }
            statusLabel_->setText(quesail::trText(QStringLiteral("已上传对象 %1")).arg(key));
            listObjects(currentBucket_, currentPrefix_);
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ObjectStoragePane::createFolder() {
    if (currentBucket_.isEmpty()) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, "新建目录", "目录名称", QLineEdit::Normal, {}, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const QString key = quesail::normalizeObjectStoragePrefix(currentPrefix_ + name);
    abortActiveReply();
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "PUT", currentBucket_, key, {}, {}, "application/x-directory");
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        setBusyState(true, quesail::trText(QStringLiteral("正在创建目录 %1")).arg(key));
        auto *reply = network_->put(request, QByteArray{});
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(quesail::trText(QStringLiteral("新建目录失败：%1")).arg(errText));
                return;
            }
            listObjects(currentBucket_, currentPrefix_);
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}

void ObjectStoragePane::deleteSelectedObject() {
    const auto idx = objectGrid_->currentIndex();
    if (!idx.isValid() || idx.row() >= entries_.size() || currentBucket_.isEmpty()) return;
    const auto &entry = entries_.at(idx.row());
    if (QMessageBox::question(this, "删除对象", quesail::trText(QStringLiteral("确定删除 %1 ？")).arg(entry.key)) != QMessageBox::Yes)
        return;
    abortActiveReply();
    try {
        const auto reqData = quesail::signS3Request(currentFormProfile(), "DELETE", currentBucket_, entry.key);
        QNetworkRequest request(reqData.url);
        for (auto it = reqData.headers.cbegin(); it != reqData.headers.cend(); ++it)
            request.setRawHeader(it.key(), it.value());
        setBusyState(true, quesail::trText(QStringLiteral("正在删除 %1")).arg(entry.key));
        auto *reply = network_->deleteResource(request);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto err = reply->error();
            const auto errText = reply->errorString();
            reply->deleteLater();
            setBusyState(false);
            if (err != QNetworkReply::NoError) {
                statusLabel_->setText(quesail::trText(QStringLiteral("删除失败：%1")).arg(errText));
                return;
            }
            listObjects(currentBucket_, currentPrefix_);
        });
    } catch (const std::exception &e) {
        statusLabel_->setText(QString::fromUtf8(e.what()));
    }
}
