// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_dialogs.hpp"
#include "object_storage_bucket_extra.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSslError>
#include <QTabWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <exception>

namespace quesail::ui {
namespace {

QFont monoFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
#endif
    return quesail::ui::adjustedFont(f, 0, 11.0);
}

QNetworkRequest makeReq(const quesail::SignedS3Request &s) {
    QNetworkRequest req(s.url);
    req.setTransferTimeout(30000);
    for (auto it = s.headers.cbegin(); it != s.headers.cend(); ++it)
        req.setRawHeader(it.key(), it.value());
    return req;
}

void attachIgnoreSsl(QNetworkReply *reply, bool ignore) {
    if (reply && ignore) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
}

QString replyErrorSummary(const QByteArray &body, const QString &fallback) {
    const QString s3 = quesail::parseS3ErrorXml(body).friendlySummary();
    return s3.isEmpty() ? fallback : s3;
}

} // namespace

// ============================================================================
// ObjectStoragePresignDialog
// ============================================================================

ObjectStoragePresignDialog::ObjectStoragePresignDialog(const quesail::ObjectStorageProfile &profile,
                                                       const QString &bucket,
                                                       const QString &objectKey,
                                                       QWidget *parent)
    : Dialog(parent), profile_(profile), bucket_(bucket), objectKey_(objectKey) {
    setObjectName(QStringLiteral("objectStoragePresignDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("生成分享链接")));
    setMinimumSize(600, 380);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *targetLbl = new QLabel(quesail::buildS3Uri(bucket_, objectKey_), this);
    targetLbl->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(targetLbl, 1, true);
    root->addWidget(targetLbl);

    auto *form = new QFormLayout;
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(8);

    methodSelect_ = new Select(this);
    methodSelect_->addItem(quesail::trText(QStringLiteral("下载链接 (GET)")), QByteArrayLiteral("GET"));
    methodSelect_->addItem(quesail::trText(QStringLiteral("上传链接 (PUT)")), QByteArrayLiteral("PUT"));
    form->addRow(quesail::trText(QStringLiteral("请求方法")), methodSelect_);

    auto *expRow = new QWidget(this);
    auto *expLayout = new QHBoxLayout(expRow);
    expLayout->setContentsMargins(0, 0, 0, 0);
    expLayout->setSpacing(6);
    expiresSpin_ = new NumberInput(expRow);
    expiresSpin_->setRange(1, 604800);
    expiresSpin_->setValue(3600);
    expiresSpin_->setSuffix(quesail::trText(QStringLiteral(" 秒")));
    expLayout->addWidget(expiresSpin_);
    const QVector<QPair<QString, int>> presets = {
        {quesail::trText(QStringLiteral("15 分钟")), 900},
        {quesail::trText(QStringLiteral("1 小时")), 3600},
        {quesail::trText(QStringLiteral("6 小时")), 21600},
        {quesail::trText(QStringLiteral("24 小时")), 86400},
        {quesail::trText(QStringLiteral("7 天")), 604800}
    };
    for (const auto &p : presets) {
        auto *btn = new PushButton(p.first, expRow);
        const int secs = p.second;
        connect(btn, &QPushButton::clicked, this, [this, secs] { expiresSpin_->setValue(secs); });
        expLayout->addWidget(btn);
    }
    expLayout->addStretch(1);
    form->addRow(quesail::trText(QStringLiteral("有效期")), expRow);

    if (!profile_.customDomain.trimmed().isEmpty()) {
        publicUrlEdit_ = new TextInput(this);
        publicUrlEdit_->setReadOnly(true);
        publicUrlEdit_->setProperty("i18nSkip", true);
        publicUrlEdit_->setText(quesail::buildObjectPublicUrl(profile_, bucket_, objectKey_));
        form->addRow(quesail::trText(QStringLiteral("自定义域名")), publicUrlEdit_);
    }
    root->addLayout(form);

    root->addWidget(new QLabel(quesail::trText(QStringLiteral("预签名 URL")), this));
    urlEdit_ = new QPlainTextEdit(this);
    urlEdit_->setObjectName(QStringLiteral("objectStoragePresignUrl"));
    urlEdit_->setReadOnly(true);
    urlEdit_->setFont(monoFont());
    urlEdit_->setProperty("i18nSkip", true);
    root->addWidget(urlEdit_, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(this);
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制链接")), this);
    copyBtn->setProperty("primary", true);
    copyBtn->setIcon(quesail::ui::quickActionIcon(QuickActionIcon::Copy, false, Qt::white));
    auto *curlBtn = new PushButton(quesail::trText(QStringLiteral("复制 curl 命令")), this);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(curlBtn);
    footer->addWidget(copyBtn);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(methodSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &ObjectStoragePresignDialog::rebuildUrl);
    connect(expiresSpin_, qOverload<int>(&QSpinBox::valueChanged), this, &ObjectStoragePresignDialog::rebuildUrl);
    connect(copyBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(urlEdit_->toPlainText());
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制预签名链接")));
    });
    connect(curlBtn, &QPushButton::clicked, this, [this] {
        const QString url = urlEdit_->toPlainText();
        const QString method = QString::fromLatin1(methodSelect_->currentData().toByteArray());
        const QString cmd = (method == QLatin1String("PUT"))
            ? QStringLiteral("curl -X PUT -T <local-file> '%1'").arg(url)
            : QStringLiteral("curl -o <output-file> '%1'").arg(url);
        if (auto *cb = QApplication::clipboard())
            cb->setText(cmd);
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 curl 命令")));
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    rebuildUrl();
}

QString ObjectStoragePresignDialog::generatedUrl() const {
    return urlEdit_ ? urlEdit_->toPlainText() : QString{};
}

void ObjectStoragePresignDialog::rebuildUrl() {
    try {
        const QByteArray method = methodSelect_->currentData().toByteArray();
        const QUrl url = quesail::presignS3Url(profile_, method, bucket_, objectKey_, expiresSpin_->value());
        urlEdit_->setPlainText(url.toString());
        statusLabel_->clear();
    } catch (const std::exception &ex) {
        urlEdit_->clear();
        statusLabel_->setText(QString::fromUtf8(ex.what()));
    }
}

void ObjectStoragePresignDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStoragePresignDialog::applyTheme() {
    if (applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &spec = quesail::activeThemeSpec();
    if (urlEdit_) {
        urlEdit_->setStyleSheet(QStringLiteral("QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 3px; padding: 6px; }")
                                    .arg(spec.editor.background, spec.editor.foreground, spec.colors.borderSubtle));
    }
    if (statusLabel_)
        statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(spec.colors.textSecondary));
}

// ============================================================================
// ObjectStorageCreateBucketDialog
// ============================================================================

ObjectStorageCreateBucketDialog::ObjectStorageCreateBucketDialog(const quesail::ObjectStorageProfile &profile,
                                                                 QWidget *parent)
    : Dialog(parent), profile_(profile), network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageCreateBucketDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("新建存储桶")));
    setMinimumSize(460, 270);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(8);

    nameEdit_ = new TextInput(this);
    nameEdit_->setObjectName(QStringLiteral("createBucketName"));
    nameEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如：app-assets-prod")));
    form->addRow(quesail::trText(QStringLiteral("存储桶名称")), nameEdit_);

    nameHint_ = new QLabel(this);
    nameHint_->setWordWrap(true);
    form->addRow(QString{}, nameHint_);

    presetSelect_ = new Select(this);
    const auto presets = quesail::objectStorageRegionPresets(profile_.provider);
    for (const auto &p : presets)
        presetSelect_->addItem(p.label, p.region);
    if (!presets.isEmpty())
        form->addRow(quesail::trText(QStringLiteral("区域预设")), presetSelect_);
    else
        presetSelect_->hide();

    regionEdit_ = new TextInput(this);
    regionEdit_->setText(profile_.region.trimmed().isEmpty()
                             ? quesail::objectStorageDefaultRegion(profile_.provider)
                             : profile_.region.trimmed());
    form->addRow(quesail::trText(QStringLiteral("Region")), regionEdit_);

    aclSelect_ = new Select(this);
    aclSelect_->addItem(quesail::trText(QStringLiteral("私有 (private)")), QStringLiteral("private"));
    aclSelect_->addItem(quesail::trText(QStringLiteral("公共读 (public-read)")), QStringLiteral("public-read"));
    aclSelect_->addItem(quesail::trText(QStringLiteral("公共读写 (public-read-write)")), QStringLiteral("public-read-write"));
    form->addRow(quesail::trText(QStringLiteral("访问权限")), aclSelect_);
    root->addLayout(form);

    statusLabel_ = new QLabel(this);
    statusLabel_->setWordWrap(true);
    root->addWidget(statusLabel_);
    root->addStretch(1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new PushButton(quesail::trText(QStringLiteral("取消")), this);
    createBtn_ = new PushButton(quesail::trText(QStringLiteral("创建")), this);
    createBtn_->setProperty("primary", true);
    footer->addWidget(cancelBtn);
    footer->addWidget(createBtn_);
    root->addLayout(footer);

    connect(presetSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        const QString reg = presetSelect_->currentData().toString();
        if (!reg.isEmpty()) regionEdit_->setText(reg);
    });
    connect(nameEdit_, &QLineEdit::textChanged, this, &ObjectStorageCreateBucketDialog::validateInput);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(createBtn_, &QPushButton::clicked, this, &ObjectStorageCreateBucketDialog::submitCreate);

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    validateInput();
}

QString ObjectStorageCreateBucketDialog::bucketName() const {
    return nameEdit_ ? nameEdit_->text().trimmed() : QString{};
}

void ObjectStorageCreateBucketDialog::validateInput() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString name = bucketName();
    QString reason;
    const bool valid = quesail::isValidS3BucketName(name, &reason);
    if (name.isEmpty()) {
        nameHint_->setText(quesail::trText(QStringLiteral("3–63 位小写字母、数字、点或连字符")));
        nameHint_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.textMuted));
    } else if (!valid) {
        nameHint_->setText(reason);
        nameHint_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.danger));
    } else {
        nameHint_->setText(quesail::trText(QStringLiteral("名称格式合法")));
        nameHint_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.success));
    }
    createBtn_->setEnabled(!busy_ && valid);
}

void ObjectStorageCreateBucketDialog::submitCreate() {
    if (busy_) return;
    const QString name = bucketName();
    const QString region = regionEdit_->text().trimmed();
    const QByteArray payload = quesail::buildS3CreateBucketXml(region);
    QMap<QByteArray, QByteArray> extraHeaders;
    const auto caps = quesail::objectStorageProviderCapabilities(profile_.provider);
    if (caps.acl)
        extraHeaders.insert(QByteArrayLiteral("x-amz-acl"), aclSelect_->currentData().toString().toLatin1());
    try {
        const auto s = quesail::signS3Request(profile_, "PUT", name, {}, {}, payload,
                                              payload.isEmpty() ? QByteArray{} : QByteArrayLiteral("application/xml"),
                                              {}, extraHeaders);
        busy_ = true;
        createBtn_->setEnabled(false);
        statusLabel_->setText(quesail::trText(QStringLiteral("正在创建存储桶")));
        auto *reply = network_->put(makeReq(s), payload);
        attachIgnoreSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply, name] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            busy_ = false;
            validateInput();
            if (err != QNetworkReply::NoError || code >= 400) {
                const auto &c = quesail::activeThemeSpec().colors;
                statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(c.danger));
                statusLabel_->setText(replyErrorSummary(body, errStr));
                return;
            }
            emit bucketCreated(name);
            accept();
        });
    } catch (const std::exception &ex) {
        statusLabel_->setText(QString::fromUtf8(ex.what()));
    }
}

void ObjectStorageCreateBucketDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStorageCreateBucketDialog::applyTheme() {
    if (applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    validateInput();
}

// ============================================================================
// ObjectStorageCopyMoveDialog
// ============================================================================

ObjectStorageCopyMoveDialog::ObjectStorageCopyMoveDialog(const quesail::ObjectStorageProfile &profile,
                                                         const QString &sourceBucket,
                                                         const QString &sourceKey,
                                                         const QStringList &buckets,
                                                         bool defaultMove,
                                                         QWidget *parent)
    : Dialog(parent),
      profile_(profile),
      sourceBucket_(sourceBucket),
      sourceKey_(sourceKey),
      network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageCopyMoveDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("复制或移动对象")));
    setMinimumSize(480, 240);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(8);

    auto *srcLbl = new QLabel(quesail::buildS3Uri(sourceBucket_, sourceKey_), this);
    srcLbl->setProperty("i18nSkip", true);
    form->addRow(quesail::trText(QStringLiteral("源对象")), srcLbl);

    modeSelect_ = new Select(this);
    modeSelect_->addItem(quesail::trText(QStringLiteral("复制")), false);
    modeSelect_->addItem(quesail::trText(QStringLiteral("移动或重命名")), true);
    modeSelect_->setCurrentIndex(defaultMove ? 1 : 0);
    form->addRow(quesail::trText(QStringLiteral("操作")), modeSelect_);

    targetBucketSelect_ = new Select(this);
    for (const QString &b : buckets)
        targetBucketSelect_->addItem(b, b);
    const int curIdx = targetBucketSelect_->findData(sourceBucket_);
    if (curIdx >= 0) targetBucketSelect_->setCurrentIndex(curIdx);
    form->addRow(quesail::trText(QStringLiteral("目标存储桶")), targetBucketSelect_);

    targetKeyEdit_ = new TextInput(this);
    targetKeyEdit_->setText(sourceKey_);
    targetKeyEdit_->setProperty("i18nSkip", true);
    form->addRow(quesail::trText(QStringLiteral("目标路径")), targetKeyEdit_);
    root->addLayout(form);

    statusLabel_ = new QLabel(this);
    statusLabel_->setWordWrap(true);
    root->addWidget(statusLabel_);
    root->addStretch(1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new PushButton(quesail::trText(QStringLiteral("取消")), this);
    okBtn_ = new PushButton(quesail::trText(QStringLiteral("执行")), this);
    okBtn_->setProperty("primary", true);
    footer->addWidget(cancelBtn);
    footer->addWidget(okBtn_);
    root->addLayout(footer);

    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(okBtn_, &QPushButton::clicked, this, &ObjectStorageCopyMoveDialog::submitOperation);
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
}

void ObjectStorageCopyMoveDialog::submitOperation() {
    if (busy_) return;
    const QString dstBucket = targetBucketSelect_->currentData().toString();
    QString dstKey = targetKeyEdit_->text().trimmed();
    while (dstKey.startsWith('/')) dstKey = dstKey.mid(1);
    const bool isMove = modeSelect_->currentData().toBool();
    if (dstBucket.isEmpty() || dstKey.isEmpty()) {
        statusLabel_->setText(quesail::trText(QStringLiteral("请填写目标存储桶和对象路径")));
        return;
    }
    if (dstBucket == sourceBucket_ && dstKey == sourceKey_) {
        statusLabel_->setText(quesail::trText(QStringLiteral("目标路径与源对象相同")));
        return;
    }
    try {
        QMap<QByteArray, QByteArray> extra;
        extra.insert(QByteArrayLiteral("x-amz-copy-source"), quesail::buildS3CopySourceHeader(sourceBucket_, sourceKey_));
        const auto s = quesail::signS3Request(profile_, "PUT", dstBucket, dstKey, {}, {}, {}, {}, extra);
        busy_ = true;
        okBtn_->setEnabled(false);
        statusLabel_->setText(quesail::trText(QStringLiteral("正在执行复制")));
        auto *reply = network_->put(makeReq(s), QByteArray{});
        attachIgnoreSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply, dstBucket, dstKey, isMove] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                busy_ = false;
                okBtn_->setEnabled(true);
                statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(quesail::activeThemeSpec().colors.danger));
                statusLabel_->setText(replyErrorSummary(body, errStr));
                return;
            }
            if (!isMove) {
                busy_ = false;
                emit operationCompleted(dstBucket, dstKey, false);
                accept();
                return;
            }
            try {
                const auto delReq = quesail::signS3Request(profile_, "DELETE", sourceBucket_, sourceKey_);
                auto *delReply = network_->deleteResource(makeReq(delReq));
                attachIgnoreSsl(delReply, profile_.ignoreSslErrors);
                connect(delReply, &QNetworkReply::finished, this, [this, delReply, dstBucket, dstKey] {
                    const auto dBody = delReply->readAll();
                    const int dCode = delReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                    const auto dErr = delReply->error();
                    const QString dErrStr = delReply->errorString();
                    delReply->deleteLater();
                    busy_ = false;
                    okBtn_->setEnabled(true);
                    if (dErr != QNetworkReply::NoError || dCode >= 400) {
                        statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(quesail::activeThemeSpec().colors.warning));
                        statusLabel_->setText(quesail::trText(QStringLiteral("已复制到目标，但删除源对象失败：%1"))
                                                  .arg(replyErrorSummary(dBody, dErrStr)));
                        emit operationCompleted(dstBucket, dstKey, false);
                        return;
                    }
                    emit operationCompleted(dstBucket, dstKey, true);
                    accept();
                });
            } catch (const std::exception &ex) {
                busy_ = false;
                okBtn_->setEnabled(true);
                statusLabel_->setText(QString::fromUtf8(ex.what()));
            }
        });
    } catch (const std::exception &ex) {
        statusLabel_->setText(QString::fromUtf8(ex.what()));
    }
}

void ObjectStorageCopyMoveDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStorageCopyMoveDialog::applyTheme() {
    if (applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(quesail::activeThemeSpec().colors.textSecondary));
}

// ============================================================================
// ObjectStorageBucketDialog
// ============================================================================

ObjectStorageBucketDialog::ObjectStorageBucketDialog(const quesail::ObjectStorageProfile &profile,
                                                     const QString &bucket,
                                                     QWidget *parent)
    : Dialog(parent), profile_(profile), bucket_(bucket), network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageBucketDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("存储桶属性与策略")));
    setMinimumSize(680, 480);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *hdr = new QLabel(QStringLiteral("%1 · %2").arg(quesail::objectStorageProviderName(profile_.provider), bucket_), this);
    hdr->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(hdr, 2, true);
    root->addWidget(hdr);

    tabs_ = new QTabWidget(this);

    // Tab 1: ACL
    auto *aclPage = new QWidget(tabs_);
    auto *aclLayout = new QVBoxLayout(aclPage);
    aclOwnerLabel_ = new QLabel(aclPage);
    aclOwnerLabel_->setProperty("i18nSkip", true);
    aclLayout->addWidget(aclOwnerLabel_);
    aclTree_ = new QTreeWidget(aclPage);
    aclTree_->setHeaderLabels(QStringList{quesail::trText(QStringLiteral("被授权方")), quesail::trText(QStringLiteral("权限"))});
    aclTree_->setRootIsDecorated(false);
    aclTree_->header()->setStretchLastSection(true);
    aclTree_->setColumnWidth(0, 360);
    aclLayout->addWidget(aclTree_, 1);
    auto *aclBar = new QHBoxLayout;
    aclPresetSelect_ = new Select(aclPage);
    aclPresetSelect_->addItem(QStringLiteral("private"), QStringLiteral("private"));
    aclPresetSelect_->addItem(QStringLiteral("public-read"), QStringLiteral("public-read"));
    aclPresetSelect_->addItem(QStringLiteral("public-read-write"), QStringLiteral("public-read-write"));
    auto *aclApplyBtn = new PushButton(quesail::trText(QStringLiteral("应用 ACL")), aclPage);
    auto *aclRefreshBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), aclPage);
    aclBar->addWidget(new QLabel(quesail::trText(QStringLiteral("快捷权限")), aclPage));
    aclBar->addWidget(aclPresetSelect_);
    aclBar->addWidget(aclApplyBtn);
    aclBar->addStretch(1);
    aclBar->addWidget(aclRefreshBtn);
    aclLayout->addLayout(aclBar);
    tabs_->addTab(aclPage, quesail::trText(QStringLiteral("概览与 ACL")));
    connect(aclApplyBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::applyAcl);
    connect(aclRefreshBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::loadAcl);

    // Tab 2: Versioning
    auto *verPage = new QWidget(tabs_);
    auto *verLayout = new QVBoxLayout(verPage);
    versionStateLabel_ = new QLabel(quesail::trText(QStringLiteral("正在读取版本控制状态")), verPage);
    quesail::ui::applyRelativeFont(versionStateLabel_, 1, true);
    verLayout->addWidget(versionStateLabel_);
    auto *verBtns = new QHBoxLayout;
    auto *enableVerBtn = new PushButton(quesail::trText(QStringLiteral("启用版本控制")), verPage);
    enableVerBtn->setProperty("primary", true);
    auto *suspendVerBtn = new PushButton(quesail::trText(QStringLiteral("暂停版本控制")), verPage);
    auto *refreshVerBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), verPage);
    verBtns->addWidget(enableVerBtn);
    verBtns->addWidget(suspendVerBtn);
    verBtns->addWidget(refreshVerBtn);
    verBtns->addStretch(1);
    verLayout->addLayout(verBtns);
    verLayout->addStretch(1);
    tabs_->addTab(verPage, quesail::trText(QStringLiteral("版本控制")));
    connect(enableVerBtn, &QPushButton::clicked, this, [this] { applyVersioning(true); });
    connect(suspendVerBtn, &QPushButton::clicked, this, [this] { applyVersioning(false); });
    connect(refreshVerBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::loadVersioning);

    // Tab 3: Policy JSON
    auto *polPage = new QWidget(tabs_);
    auto *polLayout = new QVBoxLayout(polPage);
    auto *polBar = new QHBoxLayout;
    auto *pubTplBtn = new PushButton(quesail::trText(QStringLiteral("只读公开模板")), polPage);
    auto *privTplBtn = new PushButton(quesail::trText(QStringLiteral("私有访问模板")), polPage);
    auto *polSaveBtn = new PushButton(quesail::trText(QStringLiteral("保存策略")), polPage);
    polSaveBtn->setProperty("primary", true);
    auto *polDelBtn = new PushButton(quesail::trText(QStringLiteral("删除策略")), polPage);
    auto *polRefBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), polPage);
    polBar->addWidget(pubTplBtn);
    polBar->addWidget(privTplBtn);
    polBar->addStretch(1);
    polBar->addWidget(polRefBtn);
    polBar->addWidget(polDelBtn);
    polBar->addWidget(polSaveBtn);
    polLayout->addLayout(polBar);
    policyEdit_ = new QPlainTextEdit(polPage);
    policyEdit_->setFont(monoFont());
    policyEdit_->setProperty("i18nSkip", true);
    polLayout->addWidget(policyEdit_, 1);
    tabs_->addTab(polPage, quesail::trText(QStringLiteral("存储桶策略")));
    connect(pubTplBtn, &QPushButton::clicked, this, [this] { policyEdit_->setPlainText(quesail::defaultBucketPolicyTemplate(bucket_, true)); });
    connect(privTplBtn, &QPushButton::clicked, this, [this] { policyEdit_->setPlainText(quesail::defaultBucketPolicyTemplate(bucket_, false)); });
    connect(polSaveBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::savePolicy);
    connect(polDelBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::deletePolicy);
    connect(polRefBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::loadPolicy);

    // Tab 4: CORS XML
    auto *corsPage = new QWidget(tabs_);
    auto *corsLayout = new QVBoxLayout(corsPage);
    auto *corsBar = new QHBoxLayout;
    auto *corsTplBtn = new PushButton(quesail::trText(QStringLiteral("插入 Web CORS 模板")), corsPage);
    auto *corsSaveBtn = new PushButton(quesail::trText(QStringLiteral("保存 CORS")), corsPage);
    corsSaveBtn->setProperty("primary", true);
    auto *corsDelBtn = new PushButton(quesail::trText(QStringLiteral("删除 CORS")), corsPage);
    auto *corsRefBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), corsPage);
    corsBar->addWidget(corsTplBtn);
    corsBar->addStretch(1);
    corsBar->addWidget(corsRefBtn);
    corsBar->addWidget(corsDelBtn);
    corsBar->addWidget(corsSaveBtn);
    corsLayout->addLayout(corsBar);
    corsEdit_ = new QPlainTextEdit(corsPage);
    corsEdit_->setFont(monoFont());
    corsEdit_->setProperty("i18nSkip", true);
    corsLayout->addWidget(corsEdit_, 1);
    tabs_->addTab(corsPage, quesail::trText(QStringLiteral("跨域规则 CORS")));
    connect(corsTplBtn, &QPushButton::clicked, this, [this] { corsEdit_->setPlainText(quesail::defaultBucketCorsXmlTemplate()); });
    connect(corsSaveBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::saveCors);
    connect(corsDelBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::deleteCors);
    connect(corsRefBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::loadCors);

    // Tab 5: Incomplete Multipart Uploads
    auto *mpPage = new QWidget(tabs_);
    auto *mpLayout = new QVBoxLayout(mpPage);
    multipartTree_ = new QTreeWidget(mpPage);
    multipartTree_->setHeaderLabels(QStringList{quesail::trText(QStringLiteral("对象路径")), QStringLiteral("UploadId"), quesail::trText(QStringLiteral("发起时间"))});
    multipartTree_->setRootIsDecorated(false);
    multipartTree_->header()->setStretchLastSection(true);
    multipartTree_->setColumnWidth(0, 260);
    multipartTree_->setColumnWidth(1, 200);
    mpLayout->addWidget(multipartTree_, 1);
    auto *mpBar = new QHBoxLayout;
    auto *mpRefBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), mpPage);
    auto *mpAbortBtn = new PushButton(quesail::trText(QStringLiteral("中止选中")), mpPage);
    auto *mpAbortAllBtn = new PushButton(quesail::trText(QStringLiteral("清理全部碎片")), mpPage);
    mpBar->addWidget(mpRefBtn);
    mpBar->addStretch(1);
    mpBar->addWidget(mpAbortBtn);
    mpBar->addWidget(mpAbortAllBtn);
    mpLayout->addLayout(mpBar);
    tabs_->addTab(mpPage, quesail::trText(QStringLiteral("分片碎片清理")));
    connect(mpRefBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::loadMultipartUploads);
    connect(mpAbortBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::abortSelectedMultipart);
    connect(mpAbortAllBtn, &QPushButton::clicked, this, &ObjectStorageBucketDialog::abortAllMultiparts);

    if (profile_.provider != quesail::ObjectStorageProvider::WebDav) {
        auto *lcTab = new ObjectStorageLifecycleTab(profile_, bucket_, network_, tabs_);
        connect(lcTab, &ObjectStorageLifecycleTab::statusChanged, this, &ObjectStorageBucketDialog::setStatus);
        tabs_->addTab(lcTab, quesail::trText(QStringLiteral("生命周期")));

        auto *webTab = new ObjectStorageWebsiteCdnTab(profile_, bucket_, network_, tabs_);
        connect(webTab, &ObjectStorageWebsiteCdnTab::statusChanged, this, &ObjectStorageBucketDialog::setStatus);
        tabs_->addTab(webTab, quesail::trText(QStringLiteral("网站与 CDN")));
    }

    root->addWidget(tabs_, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setWordWrap(true);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(closeBtn);
    root->addLayout(footer);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    loadAcl();
    loadVersioning();
    loadPolicy();
    loadCors();
    loadMultipartUploads();
}

void ObjectStorageBucketDialog::configureSsl(QNetworkReply *reply) {
    attachIgnoreSsl(reply, profile_.ignoreSslErrors);
}

void ObjectStorageBucketDialog::setStatus(const QString &text, const QString &tone) {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString color = (tone == QLatin1String("success")) ? c.success
        : (tone == QLatin1String("danger")) ? c.danger
        : (tone == QLatin1String("warning")) ? c.warning : c.textSecondary;
    statusLabel_->setStyleSheet(QStringLiteral("QLabel { color: %1; }").arg(color));
    statusLabel_->setText(text);
}

void ObjectStorageBucketDialog::loadAcl() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("acl"), QString{}}});
        auto *r = network_->get(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("warning"));
                return;
            }
            const auto acl = quesail::parseS3AclXml(body);
            aclOwnerLabel_->setText(quesail::trText(QStringLiteral("所有者：%1 · 当前权限：%2")).arg(acl.owner, acl.inferredCannedAcl));
            aclTree_->clear();
            for (const auto &g : acl.grants)
                new QTreeWidgetItem(aclTree_, QStringList{g.grantee, g.permission});
            const int idx = aclPresetSelect_->findData(acl.inferredCannedAcl);
            if (idx >= 0) aclPresetSelect_->setCurrentIndex(idx);
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::applyAcl() {
    try {
        const QString acl = aclPresetSelect_->currentData().toString();
        QMap<QByteArray, QByteArray> extra;
        extra.insert(QByteArrayLiteral("x-amz-acl"), acl.toLatin1());
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, {}, {{QStringLiteral("acl"), QString{}}}, {}, {}, {}, extra);
        auto *r = network_->put(makeReq(s), QByteArray{});
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("danger"));
                return;
            }
            setStatus(quesail::trText(QStringLiteral("已更新存储桶 ACL")), QStringLiteral("success"));
            loadAcl();
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::loadVersioning() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("versioning"), QString{}}});
        auto *r = network_->get(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                versionStateLabel_->setText(quesail::trText(QStringLiteral("当前服务不支持或无权读取版本控制")));
                return;
            }
            const auto st = quesail::parseS3VersioningXml(body);
            versionStateLabel_->setText(
                st == quesail::BucketVersioningState::Enabled ? quesail::trText(QStringLiteral("当前状态：已启用"))
                : st == quesail::BucketVersioningState::Suspended ? quesail::trText(QStringLiteral("当前状态：已暂停"))
                : quesail::trText(QStringLiteral("当前状态：未启用")));
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::applyVersioning(bool enabled) {
    try {
        const QByteArray xml = quesail::buildS3VersioningXml(enabled);
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, {}, {{QStringLiteral("versioning"), QString{}}},
                                              xml, QByteArrayLiteral("application/xml"));
        auto *r = network_->put(makeReq(s), xml);
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("danger"));
                return;
            }
            setStatus(quesail::trText(QStringLiteral("已更新版本控制状态")), QStringLiteral("success"));
            loadVersioning();
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::loadPolicy() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("policy"), QString{}}});
        auto *r = network_->get(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            r->deleteLater();
            if (code == 404) { policyEdit_->clear(); return; }
            if (code < 400 && !body.isEmpty()) {
                QJsonParseError pe;
                const auto doc = QJsonDocument::fromJson(body, &pe);
                policyEdit_->setPlainText(pe.error == QJsonParseError::NoError
                    ? QString::fromUtf8(doc.toJson(QJsonDocument::Indented))
                    : QString::fromUtf8(body));
            }
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::savePolicy() {
    const QByteArray payload = policyEdit_->toPlainText().toUtf8();
    QJsonParseError pe;
    QJsonDocument::fromJson(payload, &pe);
    if (pe.error != QJsonParseError::NoError) {
        setStatus(quesail::trText(QStringLiteral("策略 JSON 语法错误：%1")).arg(pe.errorString()), QStringLiteral("danger"));
        return;
    }
    try {
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, {}, {{QStringLiteral("policy"), QString{}}},
                                              payload, QByteArrayLiteral("application/json"));
        auto *r = network_->put(makeReq(s), payload);
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("danger"));
                return;
            }
            setStatus(quesail::trText(QStringLiteral("已保存存储桶策略")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::deletePolicy() {
    try {
        const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, {}, {{QStringLiteral("policy"), QString{}}});
        auto *r = network_->deleteResource(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("danger"));
                return;
            }
            policyEdit_->clear();
            setStatus(quesail::trText(QStringLiteral("已删除存储桶策略")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::loadCors() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("cors"), QString{}}});
        auto *r = network_->get(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            r->deleteLater();
            if (code == 404) { corsEdit_->clear(); return; }
            if (code < 400) corsEdit_->setPlainText(QString::fromUtf8(body));
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::saveCors() {
    const QByteArray xml = corsEdit_->toPlainText().toUtf8();
    try {
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, {}, {{QStringLiteral("cors"), QString{}}},
                                              xml, QByteArrayLiteral("application/xml"));
        auto *r = network_->put(makeReq(s), xml);
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("danger"));
                return;
            }
            setStatus(quesail::trText(QStringLiteral("已保存 CORS 规则")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::deleteCors() {
    try {
        const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, {}, {{QStringLiteral("cors"), QString{}}});
        auto *r = network_->deleteResource(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = r->error();
            const QString errStr = r->errorString();
            r->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                setStatus(replyErrorSummary(body, errStr), QStringLiteral("danger"));
                return;
            }
            corsEdit_->clear();
            setStatus(quesail::trText(QStringLiteral("已删除 CORS 规则")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::loadMultipartUploads() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("uploads"), QString{}}});
        auto *r = network_->get(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            const auto body = r->readAll();
            const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            r->deleteLater();
            if (code >= 400) return;
            multiparts_ = quesail::parseS3ListMultipartUploadsXml(body);
            multipartTree_->clear();
            for (const auto &u : multiparts_)
                new QTreeWidgetItem(multipartTree_, QStringList{u.key, u.uploadId, u.initiated});
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::abortSelectedMultipart() {
    auto *item = multipartTree_->currentItem();
    if (!item) return;
    const QString key = item->text(0);
    const QString uploadId = item->text(1);
    try {
        const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, key, {{QStringLiteral("uploadId"), uploadId}});
        auto *r = network_->deleteResource(makeReq(s));
        configureSsl(r);
        connect(r, &QNetworkReply::finished, this, [this, r] {
            r->deleteLater();
            setStatus(quesail::trText(QStringLiteral("已中止所选分片上传")), QStringLiteral("success"));
            loadMultipartUploads();
        });
    } catch (const std::exception &ex) {
        setStatus(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageBucketDialog::abortAllMultiparts() {
    for (const auto &u : multiparts_) {
        try {
            const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, u.key, {{QStringLiteral("uploadId"), u.uploadId}});
            auto *r = network_->deleteResource(makeReq(s));
            configureSsl(r);
            connect(r, &QNetworkReply::finished, r, &QObject::deleteLater);
        } catch (const std::exception &) {}
    }
    setStatus(quesail::trText(QStringLiteral("已发送 %1 个分片清理请求")).arg(multiparts_.size()), QStringLiteral("success"));
    multipartTree_->clear();
    multiparts_.clear();
}

void ObjectStorageBucketDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStorageBucketDialog::applyTheme() {
    if (applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &spec = quesail::activeThemeSpec();
    const QString edCss = QStringLiteral("QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 3px; padding: 6px; }")
                              .arg(spec.editor.background, spec.editor.foreground, spec.colors.borderSubtle);
    policyEdit_->setStyleSheet(edCss);
    corsEdit_->setStyleSheet(edCss);
}

} // namespace quesail::ui
