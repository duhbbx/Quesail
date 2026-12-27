// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_inspector.hpp"
#include "object_storage_bookmarks.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QEvent>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSslError>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

namespace quesail::ui {
namespace {

constexpr qint64 kMaxInspectorPreviewBytes = 512 * 1024;
constexpr int kMaxHexPreviewBytes = 4096;

QFont inspectorMonoFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
#endif
    return quesail::ui::adjustedFont(f, 0, 11.0);
}

QString formatInspectorSize(qint64 bytes) {
    if (bytes < 0) return QStringLiteral("-");
    if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024) return QStringLiteral("%1 KiB").arg(QString::number(bytes / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024 * 1024) return QStringLiteral("%1 MiB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
    return QStringLiteral("%1 GiB").arg(QString::number(bytes / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QNetworkRequest makeInspectorRequest(const quesail::SignedS3Request &s) {
    QNetworkRequest req(s.url);
    req.setTransferTimeout(30000);
    for (auto it = s.headers.cbegin(); it != s.headers.cend(); ++it)
        req.setRawHeader(it.key(), it.value());
    return req;
}

void attachInspectorSsl(QNetworkReply *reply, bool ignoreSsl) {
    if (reply && ignoreSsl) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
}

QString inspectorErrorText(const QByteArray &body, const QString &fallback) {
    const QString s3 = quesail::parseS3ErrorXml(body).friendlySummary();
    return s3.isEmpty() ? fallback : s3;
}

bool isImageKeyOrMime(const QString &key, const QByteArray &contentType) {
    const QByteArray lowerCt = contentType.toLower();
    if (lowerCt.startsWith("image/"))
        return true;
    const QString ext = QFileInfo(key).suffix().toLower();
    static const QStringList kImageExts = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("gif"), QStringLiteral("webp"), QStringLiteral("bmp"),
        QStringLiteral("svg"), QStringLiteral("ico")
    };
    return kImageExts.contains(ext);
}

bool isLikelyBinary(const QByteArray &data) {
    if (data.isEmpty())
        return false;
    const int checkLen = std::min(int(data.size()), 4096);
    int controlCount = 0;
    for (int i = 0; i < checkLen; ++i) {
        const unsigned char ch = static_cast<unsigned char>(data.at(i));
        if (ch == 0)
            return true;
        if (ch < 0x09 || (ch > 0x0d && ch < 0x20))
            ++controlCount;
    }
    return controlCount * 10 > checkLen;
}

QString buildHexDump(const QByteArray &data) {
    const int total = std::min(int(data.size()), kMaxHexPreviewBytes);
    QStringList lines;
    lines.reserve((total + 15) / 16);
    for (int offset = 0; offset < total; offset += 16) {
        const int lineLen = std::min(16, total - offset);
        QString hexPart;
        QString asciiPart;
        hexPart.reserve(48);
        asciiPart.reserve(16);
        for (int i = 0; i < 16; ++i) {
            if (i < lineLen) {
                const unsigned char b = static_cast<unsigned char>(data.at(offset + i));
                hexPart += QStringLiteral("%1 ").arg(b, 2, 16, QLatin1Char('0')).toUpper();
                asciiPart += (b >= 0x20 && b <= 0x7e) ? QChar(b) : QLatin1Char('.');
            } else {
                hexPart += QStringLiteral("   ");
            }
            if (i == 7)
                hexPart += QLatin1Char(' ');
        }
        lines.append(QStringLiteral("%1  %2 |%3|")
                         .arg(offset, 8, 16, QLatin1Char('0'))
                         .arg(hexPart, asciiPart));
    }
    if (int(data.size()) > kMaxHexPreviewBytes) {
        lines.append(QStringLiteral("... (%1 bytes shown)").arg(kMaxHexPreviewBytes));
    }
    return lines.join(QLatin1Char('\n'));
}

QStringList protectedSystemMetaKeys() {
    return {
        QStringLiteral("content-type"),
        QStringLiteral("cache-control"),
        QStringLiteral("content-disposition"),
        QStringLiteral("content-encoding")
    };
}

} // namespace

ObjectStorageInspector::ObjectStorageInspector(QWidget *parent)
    : QWidget(parent), network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageInspector"));
    setMinimumWidth(260);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("对象详情")), this);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);
    titleLabel_->setWordWrap(true);
    titleLabel_->setProperty("i18nSkip", true);
    root->addWidget(titleLabel_);

    subtitleLabel_ = new QLabel(quesail::trText(QStringLiteral("选择右侧对象以查看预览、元数据、标签与版本")), this);
    subtitleLabel_->setWordWrap(true);
    root->addWidget(subtitleLabel_);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("objectStorageInspectorTabs"));
    setupPreviewTab();
    setupMetadataTab();
    setupTagsTab();
    setupVersionsTab();
    root->addWidget(tabs_, 1);

    bannerLabel_ = new QLabel(this);
    bannerLabel_->setWordWrap(true);
    root->addWidget(bannerLabel_);

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    uiReady_ = true;
    applyTheme();
    clearObject();
}

ObjectStorageInspector::~ObjectStorageInspector() {
    uiReady_ = false;
    abortPending();
}

void ObjectStorageInspector::setupPreviewTab() {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    bar->setSpacing(4);
    reloadPreviewBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), page);
    reloadPreviewBtn_->setIcon(quesail::ui::quickActionIcon(QuickActionIcon::Refresh, false));
    mdToggleBtn_ = new PushButton(quesail::trText(QStringLiteral("渲染预览")), page);
    mdToggleBtn_->setCheckable(true);
    mdToggleBtn_->hide();
    copyPreviewBtn_ = new PushButton(quesail::trText(QStringLiteral("复制内容")), page);
    copyPreviewBtn_->setIcon(quesail::ui::quickActionIcon(QuickActionIcon::Copy, false));
    saveEditBtn_ = new PushButton(quesail::trText(QStringLiteral("保存编辑")), page);
    saveEditBtn_->setProperty("primary", true);
    saveEditBtn_->setIcon(quesail::ui::quickActionIcon(QuickActionIcon::Save, false, Qt::white));
    bar->addWidget(reloadPreviewBtn_);
    bar->addWidget(mdToggleBtn_);
    bar->addWidget(copyPreviewBtn_);
    bar->addStretch(1);
    bar->addWidget(saveEditBtn_);
    layout->addLayout(bar);

    previewStack_ = new QStackedWidget(page);

    // Index 0: Text/JSON editor
    previewEdit_ = new QPlainTextEdit(previewStack_);
    previewEdit_->setObjectName(QStringLiteral("objectStoragePreviewText"));
    previewEdit_->setFont(inspectorMonoFont());
    previewEdit_->setProperty("i18nSkip", true);
    previewStack_->addWidget(previewEdit_);

    // Index 1: Image preview
    auto *imgWrap = new QWidget(previewStack_);
    auto *imgLayout = new QVBoxLayout(imgWrap);
    imgLayout->setContentsMargins(0, 0, 0, 0);
    imgLayout->setSpacing(4);
    imageInfoLabel_ = new QLabel(imgWrap);
    imageInfoLabel_->setProperty("i18nSkip", true);
    imgLayout->addWidget(imageInfoLabel_);
    imageProcessBar_ = new QWidget(imgWrap);
    auto *ipLayout = new QHBoxLayout(imageProcessBar_);
    ipLayout->setContentsMargins(0, 0, 0, 0);
    ipLayout->setSpacing(4);
    auto *copyOrigBtn = new PushButton(quesail::trText(QStringLiteral("复制原图链接")), imageProcessBar_);
    auto *copy800Btn = new PushButton(quesail::trText(QStringLiteral("宽 800px")), imageProcessBar_);
    auto *copyWebpBtn = new PushButton(quesail::trText(QStringLiteral("WebP 80%")), imageProcessBar_);
    ipLayout->addWidget(copyOrigBtn);
    ipLayout->addWidget(copy800Btn);
    ipLayout->addWidget(copyWebpBtn);
    ipLayout->addStretch(1);
    imgLayout->addWidget(imageProcessBar_);
    connect(copyOrigBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(quesail::buildObjectPublicUrl(profile_, bucket_, entry_.key));
        setBanner(quesail::trText(QStringLiteral("已复制图片链接")), QStringLiteral("success"));
    });
    connect(copy800Btn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(quesail::buildImageProcessUrl(profile_, bucket_, entry_.key, 800, 0));
        setBanner(quesail::trText(QStringLiteral("已复制缩放处理链接")), QStringLiteral("success"));
    });
    connect(copyWebpBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(quesail::buildImageProcessUrl(profile_, bucket_, entry_.key, 0, 80, QStringLiteral("webp")));
        setBanner(quesail::trText(QStringLiteral("已复制 WebP 处理链接")), QStringLiteral("success"));
    });
    imageProcessBar_->hide();
    imageScroll_ = new QScrollArea(imgWrap);
    imageScroll_->setWidgetResizable(true);
    imageScroll_->setAlignment(Qt::AlignCenter);
    imageLabel_ = new QLabel(imageScroll_);
    imageLabel_->setAlignment(Qt::AlignCenter);
    imageLabel_->setProperty("i18nSkip", true);
    imageScroll_->setWidget(imageLabel_);
    imgLayout->addWidget(imageScroll_, 1);
    previewStack_->addWidget(imgWrap);

    // Index 2: Binary hex dump
    hexEdit_ = new QPlainTextEdit(previewStack_);
    hexEdit_->setObjectName(QStringLiteral("objectStorageHexView"));
    hexEdit_->setReadOnly(true);
    hexEdit_->setFont(inspectorMonoFont());
    hexEdit_->setProperty("i18nSkip", true);
    previewStack_->addWidget(hexEdit_);

    // Index 3: Markdown rendered view
    markdownView_ = new QTextBrowser(previewStack_);
    markdownView_->setObjectName(QStringLiteral("objectStorageMarkdownView"));
    markdownView_->setOpenExternalLinks(true);
    markdownView_->setProperty("i18nSkip", true);
    previewStack_->addWidget(markdownView_);

    // Index 4: Remote ZIP archive listing
    zipTree_ = new QTreeWidget(previewStack_);
    zipTree_->setObjectName(QStringLiteral("objectStorageZipTree"));
    zipTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("压缩包内文件")),
        quesail::trText(QStringLiteral("原始大小")),
        quesail::trText(QStringLiteral("压缩后")),
        quesail::trText(QStringLiteral("压缩率"))
    });
    zipTree_->setRootIsDecorated(false);
    zipTree_->setAlternatingRowColors(true);
    zipTree_->header()->setStretchLastSection(true);
    zipTree_->setColumnWidth(0, 175);
    zipTree_->setColumnWidth(1, 72);
    zipTree_->setColumnWidth(2, 72);
    previewStack_->addWidget(zipTree_);

    connect(mdToggleBtn_, &QPushButton::toggled, this, [this](bool render) {
        if (render) {
            markdownView_->setMarkdown(previewEdit_->toPlainText());
            previewStack_->setCurrentIndex(3);
            mdToggleBtn_->setText(quesail::trText(QStringLiteral("编辑源码")));
        } else {
            previewStack_->setCurrentIndex(0);
            mdToggleBtn_->setText(quesail::trText(QStringLiteral("渲染预览")));
        }
    });

    layout->addWidget(previewStack_, 1);
    tabs_->addTab(page, quesail::trText(QStringLiteral("预览")));

    connect(reloadPreviewBtn_, &QPushButton::clicked, this, [this] {
        if (hasObject_) loadPreview(requestSeq_);
    });
    connect(copyPreviewBtn_, &QPushButton::clicked, this, [this] {
        const QString text = previewStack_->currentIndex() == 2
            ? hexEdit_->toPlainText()
            : previewEdit_->toPlainText();
        if (auto *cb = QApplication::clipboard())
            cb->setText(text);
        setBanner(quesail::trText(QStringLiteral("已复制预览内容")), QStringLiteral("success"));
    });
    connect(saveEditBtn_, &QPushButton::clicked, this, &ObjectStorageInspector::savePreviewEdit);
}

void ObjectStorageInspector::setupMetadataTab() {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *sysTitle = new QLabel(quesail::trText(QStringLiteral("系统响应头")), page);
    quesail::ui::applyRelativeFont(sysTitle, 0, true);
    layout->addWidget(sysTitle);

    systemMetaTree_ = new QTreeWidget(page);
    systemMetaTree_->setHeaderLabels(QStringList{quesail::trText(QStringLiteral("属性")), quesail::trText(QStringLiteral("值"))});
    systemMetaTree_->setRootIsDecorated(false);
    systemMetaTree_->setAlternatingRowColors(true);
    systemMetaTree_->header()->setStretchLastSection(true);
    systemMetaTree_->setColumnWidth(0, 120);
    systemMetaTree_->setMaximumHeight(180);
    layout->addWidget(systemMetaTree_);

    auto *userTitle = new QLabel(quesail::trText(QStringLiteral("可编辑元数据与 HTTP 头")), page);
    quesail::ui::applyRelativeFont(userTitle, 0, true);
    layout->addWidget(userTitle);

    editableMetaTable_ = new QTableWidget(0, 2, page);
    editableMetaTable_->setHorizontalHeaderLabels(QStringList{quesail::trText(QStringLiteral("键")), quesail::trText(QStringLiteral("值"))});
    editableMetaTable_->horizontalHeader()->setStretchLastSection(true);
    editableMetaTable_->setColumnWidth(0, 130);
    editableMetaTable_->verticalHeader()->hide();
    editableMetaTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(editableMetaTable_, 1);

    auto *metaBar = new QHBoxLayout;
    metaBar->setSpacing(4);
    auto *addMetaBtn = new PushButton(quesail::trText(QStringLiteral("添加")), page);
    auto *delMetaBtn = new PushButton(quesail::trText(QStringLiteral("删除")), page);
    saveMetaBtn_ = new PushButton(quesail::trText(QStringLiteral("保存元数据")), page);
    saveMetaBtn_->setProperty("primary", true);
    metaBar->addWidget(addMetaBtn);
    metaBar->addWidget(delMetaBtn);
    metaBar->addStretch(1);
    metaBar->addWidget(saveMetaBtn_);
    layout->addLayout(metaBar);

    auto *aclBar = new QHBoxLayout;
    aclBar->setSpacing(4);
    aclBar->addWidget(new QLabel(quesail::trText(QStringLiteral("访问权限")), page));
    aclSelect_ = new Select(page);
    aclSelect_->addItem(QStringLiteral("private"), QStringLiteral("private"));
    aclSelect_->addItem(QStringLiteral("public-read"), QStringLiteral("public-read"));
    aclSelect_->addItem(QStringLiteral("public-read-write"), QStringLiteral("public-read-write"));
    applyAclBtn_ = new PushButton(quesail::trText(QStringLiteral("应用 ACL")), page);
    aclBar->addWidget(aclSelect_, 1);
    aclBar->addWidget(applyAclBtn_);
    layout->addLayout(aclBar);

    tabs_->addTab(page, quesail::trText(QStringLiteral("属性与元数据")));

    connect(addMetaBtn, &QPushButton::clicked, this, [this] { addMetadataRow(QStringLiteral("x-amz-meta-"), {}); });
    connect(delMetaBtn, &QPushButton::clicked, this, [this] {
        const int row = editableMetaTable_->currentRow();
        if (row >= 0) editableMetaTable_->removeRow(row);
    });
    connect(saveMetaBtn_, &QPushButton::clicked, this, &ObjectStorageInspector::saveMetadata);
    connect(applyAclBtn_, &QPushButton::clicked, this, &ObjectStorageInspector::applyObjectAcl);
}

void ObjectStorageInspector::setupTagsTab() {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    tagsTable_ = new QTableWidget(0, 2, page);
    tagsTable_->setObjectName(QStringLiteral("objectStorageTagsTable"));
    tagsTable_->setHorizontalHeaderLabels(QStringList{quesail::trText(QStringLiteral("标签键")), quesail::trText(QStringLiteral("标签值"))});
    tagsTable_->horizontalHeader()->setStretchLastSection(true);
    tagsTable_->setColumnWidth(0, 120);
    tagsTable_->verticalHeader()->hide();
    tagsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    layout->addWidget(tagsTable_, 1);

    auto *bar = new QHBoxLayout;
    bar->setSpacing(4);
    auto *addBtn = new PushButton(quesail::trText(QStringLiteral("添加标签")), page);
    auto *delBtn = new PushButton(quesail::trText(QStringLiteral("删除")), page);
    saveTagsBtn_ = new PushButton(quesail::trText(QStringLiteral("保存标签")), page);
    saveTagsBtn_->setProperty("primary", true);
    bar->addWidget(addBtn);
    bar->addWidget(delBtn);
    bar->addStretch(1);
    bar->addWidget(saveTagsBtn_);
    layout->addLayout(bar);

    tabs_->addTab(page, quesail::trText(QStringLiteral("标签")));

    connect(addBtn, &QPushButton::clicked, this, [this] { addTagRow({}, {}); });
    connect(delBtn, &QPushButton::clicked, this, [this] {
        const int row = tagsTable_->currentRow();
        if (row >= 0) tagsTable_->removeRow(row);
    });
    connect(saveTagsBtn_, &QPushButton::clicked, this, &ObjectStorageInspector::saveTags);
}

void ObjectStorageInspector::setupVersionsTab() {
    auto *page = new QWidget(tabs_);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    versionsTree_ = new QTreeWidget(page);
    versionsTree_->setObjectName(QStringLiteral("objectStorageVersionsTree"));
    versionsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("版本 ID")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("更新时间"))
    });
    versionsTree_->setRootIsDecorated(false);
    versionsTree_->setAlternatingRowColors(true);
    versionsTree_->header()->setStretchLastSection(true);
    versionsTree_->setColumnWidth(0, 120);
    versionsTree_->setColumnWidth(1, 70);
    versionsTree_->setColumnWidth(2, 70);
    layout->addWidget(versionsTree_, 1);

    auto *bar = new QHBoxLayout;
    bar->setSpacing(4);
    auto *refreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), page);
    downloadVersionBtn_ = new PushButton(quesail::trText(QStringLiteral("下载此版本")), page);
    deleteVersionBtn_ = new PushButton(quesail::trText(QStringLiteral("删除此版本")), page);
    bar->addWidget(refreshBtn);
    bar->addStretch(1);
    bar->addWidget(downloadVersionBtn_);
    bar->addWidget(deleteVersionBtn_);
    layout->addLayout(bar);

    tabs_->addTab(page, quesail::trText(QStringLiteral("版本")));

    connect(refreshBtn, &QPushButton::clicked, this, [this] {
        if (hasObject_) loadVersions(requestSeq_);
    });
    connect(downloadVersionBtn_, &QPushButton::clicked, this, [this] {
        auto *item = versionsTree_->currentItem();
        if (!item || !hasObject_) return;
        const int idx = versionsTree_->indexOfTopLevelItem(item);
        if (idx < 0 || idx >= int(versions_.size()) || versions_.at(idx).deleteMarker) return;
        emit downloadVersionRequested(bucket_, entry_.key, versions_.at(idx).versionId);
    });
    connect(deleteVersionBtn_, &QPushButton::clicked, this, &ObjectStorageInspector::deleteSelectedVersion);
}

void ObjectStorageInspector::abortPending() {
    ++requestSeq_;
    const auto replies = pendingReplies_;
    pendingReplies_.clear();
    for (const auto &ptr : replies) {
        if (ptr) {
            ptr->disconnect(this);
            ptr->abort();
            ptr->deleteLater();
        }
    }
}

void ObjectStorageInspector::trackReply(QNetworkReply *reply) {
    if (!reply) return;
    attachInspectorSsl(reply, profile_.ignoreSslErrors);
    pendingReplies_.append(reply);
    connect(reply, &QObject::destroyed, this, [this, reply] {
        pendingReplies_.removeAll(reply);
    });
}

void ObjectStorageInspector::clearObject() {
    abortPending();
    ++requestSeq_;
    hasObject_ = false;
    editablePreview_ = false;
    bucket_.clear();
    entry_ = {};
    loadedContentType_.clear();
    versions_.clear();

    titleLabel_->setText(quesail::trText(QStringLiteral("对象详情")));
    subtitleLabel_->setText(quesail::trText(QStringLiteral("选中文件后自动加载预览、属性、标签与历史版本")));
    previewEdit_->clear();
    previewEdit_->setReadOnly(true);
    imageLabel_->clear();
    imageInfoLabel_->clear();
    imageProcessBar_->hide();
    mdToggleBtn_->hide();
    mdToggleBtn_->setChecked(false);
    markdownView_->clear();
    zipTree_->clear();
    hexEdit_->clear();
    previewStack_->setCurrentIndex(0);
    systemMetaTree_->clear();
    editableMetaTable_->setRowCount(0);
    tagsTable_->setRowCount(0);
    versionsTree_->clear();
    saveEditBtn_->setEnabled(false);
    copyPreviewBtn_->setEnabled(false);
    reloadPreviewBtn_->setEnabled(false);
    saveMetaBtn_->setEnabled(false);
    applyAclBtn_->setEnabled(false);
    saveTagsBtn_->setEnabled(false);
    downloadVersionBtn_->setEnabled(false);
    deleteVersionBtn_->setEnabled(false);
    setBanner({});
}

void ObjectStorageInspector::inspectObject(const quesail::ObjectStorageProfile &profile,
                                           const QString &bucket,
                                           const quesail::ObjectStorageEntry &entry) {
    if (entry.folder || bucket.trimmed().isEmpty()) {
        clearObject();
        return;
    }
    abortPending();
    const quint64 seq = ++requestSeq_;
    profile_ = profile;
    bucket_ = bucket.trimmed();
    entry_ = entry;
    hasObject_ = true;
    loadedContentType_ = quesail::guessObjectContentType(entry.key);
    editablePreview_ = false;

    titleLabel_->setText(entry.displayName.isEmpty() ? entry.key : entry.displayName);
    subtitleLabel_->setText(QStringLiteral("%1 · %2").arg(entry.key, formatInspectorSize(entry.size)));

    const auto caps = quesail::objectStorageProviderCapabilities(profile_.provider);
    reloadPreviewBtn_->setEnabled(true);
    copyPreviewBtn_->setEnabled(true);
    saveEditBtn_->setEnabled(false);
    saveMetaBtn_->setEnabled(true);
    applyAclBtn_->setEnabled(caps.acl);
    saveTagsBtn_->setEnabled(caps.tagging);
    downloadVersionBtn_->setEnabled(caps.versioning);
    deleteVersionBtn_->setEnabled(caps.versioning);

    setBanner(quesail::trText(QStringLiteral("正在加载对象详情")));
    loadPreview(seq);
    loadMetadata(seq);
    if (caps.acl) loadObjectAcl(seq);
    if (caps.tagging) loadTags(seq);
    if (caps.versioning) loadVersions(seq);
}

void ObjectStorageInspector::loadPreview(quint64 seq) {
    mdToggleBtn_->hide();
    mdToggleBtn_->setChecked(false);
    imageProcessBar_->hide();
    if (entry_.key.endsWith(QLatin1String(".zip"), Qt::CaseInsensitive) && entry_.size >= 22) {
        loadZipPreview(seq);
        return;
    }
    try {
        QNetworkRequest req;
        if (profile_.provider == quesail::ObjectStorageProvider::WebDav) {
            req = makeObjectStorageWebDavRequest(profile_, bucket_, entry_.key);
        } else {
            const auto s = quesail::signS3Request(profile_, "GET", bucket_, entry_.key);
            req = makeInspectorRequest(s);
        }
        req.setRawHeader("Range", QStringLiteral("bytes=0-%1").arg(kMaxInspectorPreviewBytes - 1).toLatin1());
        auto *reply = network_->get(req);
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq] {
            const QByteArray data = reply->read(kMaxInspectorPreviewBytes);
            const QByteArray ct = reply->rawHeader("Content-Type");
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (seq != requestSeq_ || !hasObject_)
                return;
            if (err != QNetworkReply::NoError && status != 206) {
                previewStack_->setCurrentIndex(0);
                previewEdit_->setReadOnly(true);
                previewEdit_->clear();
                setBanner(inspectorErrorText(data, errStr), QStringLiteral("danger"));
                return;
            }
            if (!ct.isEmpty())
                loadedContentType_ = ct;

            const bool isTruncated = (entry_.size > kMaxInspectorPreviewBytes) || (status == 206 && data.size() >= kMaxInspectorPreviewBytes);

            if (isImageKeyOrMime(entry_.key, loadedContentType_)) {
                QPixmap pix;
                if (pix.loadFromData(data)) {
                    const QSize maxSz(420, 320);
                    imageLabel_->setPixmap(pix.width() > maxSz.width() || pix.height() > maxSz.height()
                                               ? pix.scaled(maxSz, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                               : pix);
                    imageInfoLabel_->setText(QStringLiteral("%1 × %2 px · %3 · %4")
                                                 .arg(pix.width())
                                                 .arg(pix.height())
                                                 .arg(QString::fromUtf8(loadedContentType_), formatInspectorSize(entry_.size)));
                    const bool hasCloudImg = (profile_.provider == quesail::ObjectStorageProvider::AliyunOss ||
                                              profile_.provider == quesail::ObjectStorageProvider::QiniuKodo ||
                                              profile_.provider == quesail::ObjectStorageProvider::TencentCos ||
                                              profile_.provider == quesail::ObjectStorageProvider::HuaweiObs);
                    imageProcessBar_->setVisible(hasCloudImg);
                    previewStack_->setCurrentIndex(1);
                    editablePreview_ = false;
                    saveEditBtn_->setEnabled(false);
                    setBanner(quesail::trText(QStringLiteral("已加载图片预览")), QStringLiteral("success"));
                    return;
                }
            }

            if (isLikelyBinary(data)) {
                hexEdit_->setPlainText(buildHexDump(data));
                previewStack_->setCurrentIndex(2);
                editablePreview_ = false;
                saveEditBtn_->setEnabled(false);
                setBanner(quesail::trText(QStringLiteral("二进制文件（十六进制摘要）")));
                return;
            }

            QString text = QString::fromUtf8(data);
            const QByteArray lowerCt = loadedContentType_.toLower();
            if (!isTruncated && (lowerCt.contains("json") || entry_.key.endsWith(QLatin1String(".json"), Qt::CaseInsensitive))) {
                QJsonParseError pe;
                const auto doc = QJsonDocument::fromJson(data, &pe);
                if (pe.error == QJsonParseError::NoError && !doc.isNull())
                    text = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
            }
            previewEdit_->setPlainText(text);
            editablePreview_ = !isTruncated;
            previewEdit_->setReadOnly(!editablePreview_);
            saveEditBtn_->setEnabled(editablePreview_);
            const bool isMd = entry_.key.endsWith(QLatin1String(".md"), Qt::CaseInsensitive) ||
                              entry_.key.endsWith(QLatin1String(".markdown"), Qt::CaseInsensitive);
            mdToggleBtn_->setVisible(isMd);
            if (isMd) {
                markdownView_->setMarkdown(text);
                mdToggleBtn_->setChecked(true);
                previewStack_->setCurrentIndex(3);
            } else {
                previewStack_->setCurrentIndex(0);
            }
            setBanner(isTruncated
                          ? quesail::trText(QStringLiteral("已预览前 %1（只读）")).arg(formatInspectorSize(data.size()))
                          : quesail::trText(QStringLiteral("已预览 %1（%2）")).arg(entry_.displayName, formatInspectorSize(data.size())),
                      QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::loadZipPreview(quint64 seq) {
    try {
        const qint64 tailLen = std::min<qint64>(entry_.size, 65557);
        const qint64 startByte = std::max<qint64>(0, entry_.size - tailLen);
        QNetworkRequest req;
        if (profile_.provider == quesail::ObjectStorageProvider::WebDav) {
            req = makeObjectStorageWebDavRequest(profile_, bucket_, entry_.key);
        } else {
            req = makeInspectorRequest(quesail::signS3Request(profile_, "GET", bucket_, entry_.key));
        }
        req.setRawHeader("Range", QStringLiteral("bytes=%1-%2").arg(startByte).arg(entry_.size - 1).toLatin1());
        auto *reply = network_->get(req);
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq] {
            const QByteArray tail = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (seq != requestSeq_ || !hasObject_) return;
            if (status >= 400) {
                setBanner(quesail::trText(QStringLiteral("无法读取 ZIP 目录信息")), QStringLiteral("warning"));
                return;
            }
            qint64 cdOffset = 0;
            qint64 cdSize = 0;
            if (!quesail::parseZipEndOfCentralDirectory(tail, entry_.size, &cdOffset, &cdSize) || cdSize <= 0 || cdSize > 4 * 1024 * 1024) {
                setBanner(quesail::trText(QStringLiteral("ZIP 结构不支持免下载预览")), QStringLiteral("warning"));
                return;
            }
            // Fast path: if the full file was returned (e.g. status 200) or CD is inside tail
            if (status == 200 && cdOffset + cdSize <= tail.size()) {
                const auto entries = quesail::parseZipCentralDirectory(tail.mid(int(cdOffset), int(cdSize)));
                zipTree_->clear();
                for (const auto &ze : entries) {
                    const QString ratio = ze.uncompressedSize > 0
                        ? QStringLiteral("%1%").arg(QString::number(100.0 - double(ze.compressedSize) * 100.0 / double(ze.uncompressedSize), 'f', 0))
                        : QStringLiteral("-");
                    new QTreeWidgetItem(zipTree_, QStringList{
                        ze.name,
                        ze.isDir ? QStringLiteral("-") : formatInspectorSize(qint64(ze.uncompressedSize)),
                        ze.isDir ? QStringLiteral("-") : formatInspectorSize(qint64(ze.compressedSize)),
                        ze.isDir ? QStringLiteral("-") : ratio
                    });
                }
                previewStack_->setCurrentIndex(4);
                saveEditBtn_->setEnabled(false);
                setBanner(quesail::trText(QStringLiteral("已解析 ZIP 目录（共 %1 项）")).arg(entries.size()), QStringLiteral("success"));
                return;
            }
            try {
                QNetworkRequest cdReq = (profile_.provider == quesail::ObjectStorageProvider::WebDav)
                    ? makeObjectStorageWebDavRequest(profile_, bucket_, entry_.key)
                    : makeInspectorRequest(quesail::signS3Request(profile_, "GET", bucket_, entry_.key));
                cdReq.setRawHeader("Range", QStringLiteral("bytes=%1-%2").arg(cdOffset).arg(cdOffset + cdSize - 1).toLatin1());
                auto *cr = network_->get(cdReq);
                trackReply(cr);
                connect(cr, &QNetworkReply::finished, this, [this, cr, seq] {
                    const QByteArray cdBytes = cr->readAll();
                    const int cStatus = cr->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    cr->deleteLater();
                    if (seq != requestSeq_ || !hasObject_ || cStatus >= 400) return;
                    const auto entries = quesail::parseZipCentralDirectory(cdBytes);
                    zipTree_->clear();
                    for (const auto &ze : entries) {
                        const QString ratio = ze.uncompressedSize > 0
                            ? QStringLiteral("%1%").arg(QString::number(100.0 - double(ze.compressedSize) * 100.0 / double(ze.uncompressedSize), 'f', 0))
                            : QStringLiteral("-");
                        new QTreeWidgetItem(zipTree_, QStringList{
                            ze.name,
                            ze.isDir ? QStringLiteral("-") : formatInspectorSize(qint64(ze.uncompressedSize)),
                            ze.isDir ? QStringLiteral("-") : formatInspectorSize(qint64(ze.compressedSize)),
                            ze.isDir ? QStringLiteral("-") : ratio
                        });
                    }
                    previewStack_->setCurrentIndex(4);
                    saveEditBtn_->setEnabled(false);
                    setBanner(quesail::trText(QStringLiteral("已免下载解析 ZIP（共 %1 项）")).arg(entries.size()), QStringLiteral("success"));
                });
            } catch (const std::exception &) {}
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::loadMetadata(quint64 seq) {
    try {
        QNetworkRequest req;
        if (profile_.provider == quesail::ObjectStorageProvider::WebDav) {
            req = makeObjectStorageWebDavRequest(profile_, bucket_, entry_.key);
        } else {
            req = makeInspectorRequest(quesail::signS3Request(profile_, "HEAD", bucket_, entry_.key));
        }
        auto *reply = network_->head(req);
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq] {
            const auto rawPairs = reply->rawHeaderPairs();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            reply->deleteLater();
            if (seq != requestSeq_ || !hasObject_)
                return;
            if (err != QNetworkReply::NoError || status >= 400)
                return;

            const auto meta = quesail::parseS3HeadHeaders(rawPairs);
            if (!meta.contentType.isEmpty())
                loadedContentType_ = meta.contentType.toUtf8();

            systemMetaTree_->clear();
            auto addSys = [this](const QString &k, const QString &v) {
                if (!v.isEmpty())
                    new QTreeWidgetItem(systemMetaTree_, QStringList{k, v});
            };
            addSys(QStringLiteral("Content-Length"), formatInspectorSize(meta.contentLength));
            addSys(QStringLiteral("Content-Type"), meta.contentType);
            addSys(QStringLiteral("ETag"), meta.etag);
            addSys(QStringLiteral("Last-Modified"), meta.lastModified);
            addSys(QStringLiteral("StorageClass"), meta.storageClass);
            addSys(QStringLiteral("VersionId"), meta.versionId);
            addSys(QStringLiteral("Encryption"), meta.encryption);
            addSys(QStringLiteral("Cache-Control"), meta.cacheControl);
            addSys(QStringLiteral("Content-Disposition"), meta.contentDisposition);
            addSys(QStringLiteral("Content-Encoding"), meta.contentEncoding);
            for (const auto &pair : rawPairs) {
                if (pair.first.toLower() == "x-amz-restore") {
                    addSys(QStringLiteral("Restore"), quesail::parseS3RestoreStatusHeader(QString::fromUtf8(pair.second)));
                    break;
                }
            }

            editableMetaTable_->setRowCount(0);
            addMetadataRow(QStringLiteral("content-type"), meta.contentType);
            if (!meta.cacheControl.isEmpty())
                addMetadataRow(QStringLiteral("cache-control"), meta.cacheControl);
            if (!meta.contentDisposition.isEmpty())
                addMetadataRow(QStringLiteral("content-disposition"), meta.contentDisposition);
            if (!meta.contentEncoding.isEmpty())
                addMetadataRow(QStringLiteral("content-encoding"), meta.contentEncoding);
            for (auto it = meta.userMetadata.cbegin(); it != meta.userMetadata.cend(); ++it)
                addMetadataRow(QStringLiteral("x-amz-meta-") + it.key(), it.value());
        });
    } catch (const std::exception &) {
    }
}

void ObjectStorageInspector::loadObjectAcl(quint64 seq) {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, entry_.key,
                                              {{QStringLiteral("acl"), QString{}}});
        auto *reply = network_->get(makeInspectorRequest(s));
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (seq != requestSeq_ || !hasObject_ || status >= 400)
                return;
            const auto acl = quesail::parseS3AclXml(body);
            const int idx = aclSelect_->findData(acl.inferredCannedAcl);
            if (idx >= 0) aclSelect_->setCurrentIndex(idx);
        });
    } catch (const std::exception &) {
    }
}

void ObjectStorageInspector::loadTags(quint64 seq) {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, entry_.key,
                                              {{QStringLiteral("tagging"), QString{}}});
        auto *reply = network_->get(makeInspectorRequest(s));
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (seq != requestSeq_ || !hasObject_)
                return;
            tagsTable_->setRowCount(0);
            if (status >= 400)
                return;
            const auto tags = quesail::parseS3TaggingXml(body);
            for (auto it = tags.cbegin(); it != tags.cend(); ++it)
                addTagRow(it.key(), it.value());
        });
    } catch (const std::exception &) {
    }
}

void ObjectStorageInspector::loadVersions(quint64 seq) {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {},
                                              {{QStringLiteral("versions"), QString{}},
                                               {QStringLiteral("prefix"), entry_.key}});
        auto *reply = network_->get(makeInspectorRequest(s));
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (seq != requestSeq_ || !hasObject_)
                return;
            versionsTree_->clear();
            versions_.clear();
            if (status >= 400)
                return;
            const auto parsed = quesail::parseS3ObjectVersionsXml(body);
            for (const auto &v : parsed) {
                if (v.key != entry_.key)
                    continue;
                versions_.append(v);
                const QString state = v.deleteMarker
                    ? quesail::trText(QStringLiteral("删除标记"))
                    : (v.isLatest ? quesail::trText(QStringLiteral("当前")) : quesail::trText(QStringLiteral("历史")));
                new QTreeWidgetItem(versionsTree_, QStringList{
                    v.versionId.isEmpty() ? QStringLiteral("null") : v.versionId,
                    state,
                    v.deleteMarker ? QStringLiteral("-") : formatInspectorSize(v.size),
                    v.lastModified
                });
            }
        });
    } catch (const std::exception &) {
    }
}

void ObjectStorageInspector::savePreviewEdit() {
    if (!hasObject_ || !editablePreview_) return;
    const QByteArray payload = previewEdit_->toPlainText().toUtf8();
    const QByteArray ct = loadedContentType_.isEmpty() ? quesail::guessObjectContentType(entry_.key) : loadedContentType_;
    try {
        QNetworkRequest req;
        if (profile_.provider == quesail::ObjectStorageProvider::WebDav) {
            req = makeObjectStorageWebDavRequest(profile_, bucket_, entry_.key);
            req.setRawHeader("Content-Type", ct);
        } else {
            req = makeInspectorRequest(quesail::signS3Request(profile_, "PUT", bucket_, entry_.key, {}, payload, ct));
        }
        auto *reply = network_->put(req, payload);
        trackReply(reply);
        saveEditBtn_->setEnabled(false);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq = requestSeq_, size = payload.size()] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (seq != requestSeq_) return;
            saveEditBtn_->setEnabled(editablePreview_);
            if (err != QNetworkReply::NoError || status >= 400) {
                setBanner(inspectorErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            entry_.size = size;
            subtitleLabel_->setText(QStringLiteral("%1 · %2").arg(entry_.key, formatInspectorSize(entry_.size)));
            setBanner(quesail::trText(QStringLiteral("已保存对象内容")), QStringLiteral("success"));
            emit objectUpdated(bucket_, entry_.key);
            loadMetadata(seq);
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::addMetadataRow(const QString &key, const QString &value) {
    const int row = editableMetaTable_->rowCount();
    editableMetaTable_->insertRow(row);
    editableMetaTable_->setItem(row, 0, new QTableWidgetItem(key));
    editableMetaTable_->setItem(row, 1, new QTableWidgetItem(value));
}

void ObjectStorageInspector::saveMetadata() {
    if (!hasObject_) return;
    QMap<QByteArray, QByteArray> extra;
    extra.insert(QByteArrayLiteral("x-amz-copy-source"), quesail::buildS3CopySourceHeader(bucket_, entry_.key));
    extra.insert(QByteArrayLiteral("x-amz-metadata-directive"), QByteArrayLiteral("REPLACE"));
    QByteArray contentType = loadedContentType_;

    const QStringList sysKeys = protectedSystemMetaKeys();
    for (int r = 0; r < editableMetaTable_->rowCount(); ++r) {
        const QString k = editableMetaTable_->item(r, 0) ? editableMetaTable_->item(r, 0)->text().trimmed().toLower() : QString{};
        const QString v = editableMetaTable_->item(r, 1) ? editableMetaTable_->item(r, 1)->text().trimmed() : QString{};
        if (k.isEmpty()) continue;
        if (k == QLatin1String("content-type")) {
            contentType = v.toUtf8();
            loadedContentType_ = contentType;
        } else if (sysKeys.contains(k) || k.startsWith(QLatin1String("x-amz-meta-"))) {
            extra.insert(k.toLatin1(), v.toUtf8());
        } else {
            extra.insert(QByteArrayLiteral("x-amz-meta-") + k.toUtf8(), v.toUtf8());
        }
    }

    try {
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, entry_.key, {}, {}, contentType, {}, extra);
        auto *reply = network_->put(makeInspectorRequest(s), QByteArray{});
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq = requestSeq_] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (seq != requestSeq_) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                setBanner(inspectorErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            setBanner(quesail::trText(QStringLiteral("已更新对象元数据")), QStringLiteral("success"));
            loadMetadata(seq);
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::applyObjectAcl() {
    if (!hasObject_) return;
    try {
        const QString acl = aclSelect_->currentData().toString();
        QMap<QByteArray, QByteArray> extra;
        extra.insert(QByteArrayLiteral("x-amz-acl"), acl.toLatin1());
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, entry_.key,
                                              {{QStringLiteral("acl"), QString{}}}, {}, {}, {}, extra);
        auto *reply = network_->put(makeInspectorRequest(s), QByteArray{});
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq = requestSeq_] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (seq != requestSeq_) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                setBanner(inspectorErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            setBanner(quesail::trText(QStringLiteral("已更新对象 ACL")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::addTagRow(const QString &key, const QString &value) {
    const int row = tagsTable_->rowCount();
    tagsTable_->insertRow(row);
    tagsTable_->setItem(row, 0, new QTableWidgetItem(key));
    tagsTable_->setItem(row, 1, new QTableWidgetItem(value));
}

void ObjectStorageInspector::saveTags() {
    if (!hasObject_) return;
    QMap<QString, QString> tags;
    for (int r = 0; r < tagsTable_->rowCount(); ++r) {
        const QString k = tagsTable_->item(r, 0) ? tagsTable_->item(r, 0)->text().trimmed() : QString{};
        const QString v = tagsTable_->item(r, 1) ? tagsTable_->item(r, 1)->text() : QString{};
        if (!k.isEmpty())
            tags.insert(k, v);
    }
    const QByteArray xml = quesail::buildS3TaggingXml(tags);
    const QByteArray md5 = QCryptographicHash::hash(xml, QCryptographicHash::Md5).toBase64();
    QMap<QByteArray, QByteArray> extra;
    extra.insert(QByteArrayLiteral("Content-MD5"), md5);
    try {
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, entry_.key,
                                              {{QStringLiteral("tagging"), QString{}}},
                                              xml, QByteArrayLiteral("application/xml"), {}, extra);
        auto *reply = network_->put(makeInspectorRequest(s), xml);
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq = requestSeq_] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (seq != requestSeq_) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                setBanner(inspectorErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            setBanner(quesail::trText(QStringLiteral("已保存对象标签")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::deleteSelectedVersion() {
    auto *item = versionsTree_->currentItem();
    if (!item || !hasObject_) return;
    const int idx = versionsTree_->indexOfTopLevelItem(item);
    if (idx < 0 || idx >= int(versions_.size())) return;
    const auto v = versions_.at(idx);
    if (QMessageBox::question(this,
                              quesail::trText(QStringLiteral("删除对象版本")),
                              quesail::trText(QStringLiteral("确定永久删除版本 %1 ？")).arg(v.versionId)) != QMessageBox::Yes) {
        return;
    }
    try {
        const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, entry_.key,
                                              {{QStringLiteral("versionId"), v.versionId}});
        auto *reply = network_->deleteResource(makeInspectorRequest(s));
        trackReply(reply);
        connect(reply, &QNetworkReply::finished, this, [this, reply, seq = requestSeq_] {
            const QByteArray body = reply->readAll();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (seq != requestSeq_) return;
            if (err != QNetworkReply::NoError || status >= 400) {
                setBanner(inspectorErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            setBanner(quesail::trText(QStringLiteral("已删除指定版本")), QStringLiteral("success"));
            loadVersions(seq);
            emit objectUpdated(bucket_, entry_.key);
        });
    } catch (const std::exception &ex) {
        setBanner(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageInspector::setBanner(const QString &text, const QString &tone) {
    if (!uiReady_ || !bannerLabel_) return;
    const auto &c = quesail::activeThemeSpec().colors;
    const QString color = (tone == QLatin1String("success")) ? c.success
        : (tone == QLatin1String("danger")) ? c.danger
        : (tone == QLatin1String("warning")) ? c.warning : c.textSecondary;
    bannerLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    bannerLabel_->setText(text);
    if (!text.isEmpty())
        emit statusMessage(text, tone);
}

void ObjectStorageInspector::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!uiReady_) return;
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStorageInspector::applyTheme() {
    if (!uiReady_ || applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QString edCss = QStringLiteral(
        "QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 6px; }")
        .arg(spec.editor.background, spec.editor.foreground, c.borderSubtle);
    if (previewEdit_) previewEdit_->setStyleSheet(edCss);
    if (hexEdit_) hexEdit_->setStyleSheet(edCss);
    if (markdownView_) {
        markdownView_->setStyleSheet(QStringLiteral(
            "QTextBrowser { background: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 8px; }")
            .arg(spec.editor.background, spec.editor.foreground, c.borderSubtle));
    }
    if (subtitleLabel_)
        subtitleLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textSecondary));
    if (imageInfoLabel_)
        imageInfoLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textSecondary));
}

} // namespace quesail::ui
