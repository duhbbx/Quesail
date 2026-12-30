// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_bucket_extra.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QEvent>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSslError>
#include <QTableWidget>
#include <QVBoxLayout>
#include <exception>

namespace quesail::ui {
namespace {

QNetworkRequest makeExtraReq(const quesail::SignedS3Request &s) {
    QNetworkRequest req(s.url);
    req.setTransferTimeout(30000);
    for (auto it = s.headers.cbegin(); it != s.headers.cend(); ++it)
        req.setRawHeader(it.key(), it.value());
    return req;
}

void attachExtraSsl(QNetworkReply *reply, bool ignoreSsl) {
    if (reply && ignoreSsl) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
}

QString extraErrorText(const QByteArray &body, const QString &fallback) {
    const QString s3 = quesail::parseS3ErrorXml(body).friendlySummary();
    return s3.isEmpty() ? fallback : s3;
}

} // namespace

// ============================================================================
// ObjectStorageLifecycleTab (#4)
// ============================================================================

ObjectStorageLifecycleTab::ObjectStorageLifecycleTab(const quesail::ObjectStorageProfile &profile,
                                                     const QString &bucket,
                                                     QNetworkAccessManager *network,
                                                     QWidget *parent)
    : QWidget(parent), profile_(profile), bucket_(bucket), network_(network) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    auto *addBtn = new PushButton(quesail::trText(QStringLiteral("添加规则")), this);
    auto *delBtn = new PushButton(quesail::trText(QStringLiteral("删除规则")), this);
    auto *tplBtn = new PushButton(quesail::trText(QStringLiteral("推荐模板")), this);
    auto *refBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    auto *clearBtn = new PushButton(quesail::trText(QStringLiteral("清空规则")), this);
    auto *saveBtn = new PushButton(quesail::trText(QStringLiteral("保存规则")), this);
    saveBtn->setProperty("primary", true);
    bar->addWidget(addBtn);
    bar->addWidget(delBtn);
    bar->addWidget(tplBtn);
    bar->addStretch(1);
    bar->addWidget(refBtn);
    bar->addWidget(clearBtn);
    bar->addWidget(saveBtn);
    layout->addLayout(bar);

    table_ = new QTableWidget(0, 7, this);
    table_->setObjectName(QStringLiteral("objectStorageLifecycleTable"));
    table_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("规则 ID")),
        quesail::trText(QStringLiteral("前缀")),
        quesail::trText(QStringLiteral("启用")),
        quesail::trText(QStringLiteral("转换天数")),
        quesail::trText(QStringLiteral("目标存储类型")),
        quesail::trText(QStringLiteral("过期天数")),
        quesail::trText(QStringLiteral("碎片清理天数"))
    });
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->verticalHeader()->hide();
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setColumnWidth(0, 110);
    table_->setColumnWidth(1, 100);
    table_->setColumnWidth(2, 50);
    table_->setColumnWidth(3, 72);
    table_->setColumnWidth(4, 115);
    table_->setColumnWidth(5, 72);
    layout->addWidget(table_, 1);

    connect(addBtn, &QPushButton::clicked, this, [this] {
        quesail::S3LifecycleRule r;
        r.id = QStringLiteral("rule-%1").arg(table_->rowCount() + 1);
        r.enabled = true;
        r.expirationDays = 90;
        addRuleRow(r);
    });
    connect(delBtn, &QPushButton::clicked, this, [this] {
        const int row = table_->currentRow();
        if (row >= 0) table_->removeRow(row);
    });
    connect(tplBtn, &QPushButton::clicked, this, [this] {
        quesail::S3LifecycleRule logsRule;
        logsRule.id = QStringLiteral("archive-logs");
        logsRule.prefix = QStringLiteral("logs/");
        logsRule.enabled = true;
        logsRule.transitionDays = 30;
        const auto classes = quesail::objectStorageProviderCapabilities(profile_.provider).storageClasses;
        logsRule.transitionStorageClass = classes.size() > 1 ? classes.at(1) : QStringLiteral("STANDARD_IA");
        logsRule.expirationDays = 180;
        logsRule.abortIncompleteDays = 7;
        addRuleRow(logsRule);
    });
    connect(refBtn, &QPushButton::clicked, this, &ObjectStorageLifecycleTab::loadRules);
    connect(clearBtn, &QPushButton::clicked, this, &ObjectStorageLifecycleTab::clearRules);
    connect(saveBtn, &QPushButton::clicked, this, &ObjectStorageLifecycleTab::saveRules);

    loadRules();
}

void ObjectStorageLifecycleTab::addRuleRow(const quesail::S3LifecycleRule &r) {
    const int row = table_->rowCount();
    table_->insertRow(row);
    table_->setItem(row, 0, new QTableWidgetItem(r.id));
    table_->setItem(row, 1, new QTableWidgetItem(r.prefix));

    auto *chkItem = new QTableWidgetItem();
    chkItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    chkItem->setCheckState(r.enabled ? Qt::Checked : Qt::Unchecked);
    table_->setItem(row, 2, chkItem);

    table_->setItem(row, 3, new QTableWidgetItem(r.transitionDays > 0 ? QString::number(r.transitionDays) : QString{}));

    auto *clsCombo = new Select(table_);
    const auto classes = quesail::objectStorageProviderCapabilities(profile_.provider).storageClasses;
    clsCombo->addItem(QString{}, QString{});
    for (const QString &cls : classes)
        clsCombo->addItem(cls, cls);
    const int idx = clsCombo->findData(r.transitionStorageClass);
    if (idx >= 0) clsCombo->setCurrentIndex(idx);
    table_->setCellWidget(row, 4, clsCombo);

    table_->setItem(row, 5, new QTableWidgetItem(r.expirationDays > 0 ? QString::number(r.expirationDays) : QString{}));
    table_->setItem(row, 6, new QTableWidgetItem(r.abortIncompleteDays > 0 ? QString::number(r.abortIncompleteDays) : QString{}));
}

QVector<quesail::S3LifecycleRule> ObjectStorageLifecycleTab::collectRules() const {
    QVector<quesail::S3LifecycleRule> rules;
    for (int r = 0; r < table_->rowCount(); ++r) {
        quesail::S3LifecycleRule rule;
        rule.id = table_->item(r, 0) ? table_->item(r, 0)->text().trimmed() : QString{};
        rule.prefix = table_->item(r, 1) ? table_->item(r, 1)->text().trimmed() : QString{};
        rule.enabled = table_->item(r, 2) && table_->item(r, 2)->checkState() == Qt::Checked;
        rule.transitionDays = table_->item(r, 3) ? table_->item(r, 3)->text().toInt() : 0;
        if (auto *combo = qobject_cast<QComboBox *>(table_->cellWidget(r, 4)))
            rule.transitionStorageClass = combo->currentData().toString();
        rule.expirationDays = table_->item(r, 5) ? table_->item(r, 5)->text().toInt() : 0;
        rule.abortIncompleteDays = table_->item(r, 6) ? table_->item(r, 6)->text().toInt() : 0;
        rules.append(rule);
    }
    return rules;
}

void ObjectStorageLifecycleTab::loadRules() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("lifecycle"), QString{}}});
        auto *reply = network_->get(makeExtraReq(s));
        attachExtraSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            table_->setRowCount(0);
            if (code == 404 || code >= 400) return;
            const auto rules = quesail::parseS3LifecycleXml(body);
            for (const auto &rule : rules) addRuleRow(rule);
        });
    } catch (const std::exception &ex) {
        emit statusChanged(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageLifecycleTab::saveRules() {
    const auto rules = collectRules();
    if (rules.isEmpty()) {
        clearRules();
        return;
    }
    QByteArray md5;
    const QByteArray xml = quesail::buildS3LifecycleXml(rules, &md5);
    QMap<QByteArray, QByteArray> extra;
    if (!md5.isEmpty()) extra.insert(QByteArrayLiteral("Content-MD5"), md5);
    try {
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, {},
                                              {{QStringLiteral("lifecycle"), QString{}}},
                                              xml, QByteArrayLiteral("application/xml"), {}, extra);
        auto *reply = network_->put(makeExtraReq(s), xml);
        attachExtraSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                emit statusChanged(extraErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            emit statusChanged(quesail::trText(QStringLiteral("已保存生命周期规则")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        emit statusChanged(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageLifecycleTab::clearRules() {
    try {
        const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, {}, {{QStringLiteral("lifecycle"), QString{}}});
        auto *reply = network_->deleteResource(makeExtraReq(s));
        attachExtraSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                emit statusChanged(extraErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            table_->setRowCount(0);
            emit statusChanged(quesail::trText(QStringLiteral("已清空生命周期规则")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        emit statusChanged(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

// ============================================================================
// ObjectStorageWebsiteCdnTab (#8)
// ============================================================================

ObjectStorageWebsiteCdnTab::ObjectStorageWebsiteCdnTab(const quesail::ObjectStorageProfile &profile,
                                                       const QString &bucket,
                                                       QNetworkAccessManager *network,
                                                       QWidget *parent)
    : QWidget(parent), profile_(profile), bucket_(bucket), network_(network) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(10);

    auto *webBox = new QGroupBox(quesail::trText(QStringLiteral("静态网站托管")), this);
    auto *webForm = new QFormLayout(webBox);
    indexEdit_ = new TextInput(webBox);
    indexEdit_->setPlaceholderText(QStringLiteral("index.html"));
    errorEdit_ = new TextInput(webBox);
    errorEdit_->setPlaceholderText(QStringLiteral("404.html"));
    webForm->addRow(quesail::trText(QStringLiteral("默认首页")), indexEdit_);
    webForm->addRow(quesail::trText(QStringLiteral("错误页面")), errorEdit_);
    auto *webBtns = new QHBoxLayout;
    auto *refWebBtn = new PushButton(quesail::trText(QStringLiteral("刷新")), webBox);
    auto *delWebBtn = new PushButton(quesail::trText(QStringLiteral("关闭网站托管")), webBox);
    auto *saveWebBtn = new PushButton(quesail::trText(QStringLiteral("保存网站配置")), webBox);
    saveWebBtn->setProperty("primary", true);
    webBtns->addWidget(refWebBtn);
    webBtns->addStretch(1);
    webBtns->addWidget(delWebBtn);
    webBtns->addWidget(saveWebBtn);
    webForm->addRow(QString{}, webBtns);
    layout->addWidget(webBox);

    auto *cdnBox = new QGroupBox(quesail::trText(QStringLiteral("CDN 缓存刷新命令")), this);
    auto *cdnLayout = new QVBoxLayout(cdnBox);
    cdnUrlsEdit_ = new QPlainTextEdit(cdnBox);
    cdnUrlsEdit_->setPlaceholderText(quesail::trText(QStringLiteral("每行输入一个需要刷新的 URL")));
    cdnUrlsEdit_->setMaximumHeight(88);
    cdnUrlsEdit_->setProperty("i18nSkip", true);
    cdnLayout->addWidget(cdnUrlsEdit_);
    auto *cdnBtns = new QHBoxLayout;
    auto *genBtn = new PushButton(quesail::trText(QStringLiteral("生成刷新命令")), cdnBox);
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制命令")), cdnBox);
    cdnBtns->addWidget(genBtn);
    cdnBtns->addWidget(copyBtn);
    cdnBtns->addStretch(1);
    cdnLayout->addLayout(cdnBtns);
    cdnCmdEdit_ = new QPlainTextEdit(cdnBox);
    cdnCmdEdit_->setReadOnly(true);
    cdnCmdEdit_->setProperty("i18nSkip", true);
    cdnLayout->addWidget(cdnCmdEdit_, 1);
    layout->addWidget(cdnBox, 1);

    connect(refWebBtn, &QPushButton::clicked, this, &ObjectStorageWebsiteCdnTab::loadWebsite);
    connect(saveWebBtn, &QPushButton::clicked, this, &ObjectStorageWebsiteCdnTab::saveWebsite);
    connect(delWebBtn, &QPushButton::clicked, this, &ObjectStorageWebsiteCdnTab::deleteWebsite);
    connect(genBtn, &QPushButton::clicked, this, &ObjectStorageWebsiteCdnTab::generatePurgeCmd);
    connect(copyBtn, &QPushButton::clicked, this, [this] {
        if (auto *cb = QApplication::clipboard()) cb->setText(cdnCmdEdit_->toPlainText());
        emit statusChanged(quesail::trText(QStringLiteral("已复制 CDN 刷新命令")), QStringLiteral("success"));
    });

    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    loadWebsite();
}

void ObjectStorageWebsiteCdnTab::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
        applyTheme();
}

void ObjectStorageWebsiteCdnTab::applyTheme() {
    if (applyingTheme_) return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &spec = quesail::activeThemeSpec();
    const QString edCss = QStringLiteral("QPlainTextEdit { background: %1; color: %2; border: 1px solid %3; border-radius: 3px; padding: 6px; }")
                              .arg(spec.editor.background, spec.editor.foreground, spec.colors.borderSubtle);
    if (cdnUrlsEdit_) cdnUrlsEdit_->setStyleSheet(edCss);
    if (cdnCmdEdit_) cdnCmdEdit_->setStyleSheet(edCss);
}

void ObjectStorageWebsiteCdnTab::loadWebsite() {
    try {
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, {{QStringLiteral("website"), QString{}}});
        auto *reply = network_->get(makeExtraReq(s));
        attachExtraSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (code == 404 || code >= 400) return;
            const auto cfg = quesail::parseS3WebsiteXml(body);
            indexEdit_->setText(cfg.indexDocument);
            errorEdit_->setText(cfg.errorDocument);
        });
    } catch (const std::exception &) {
    }
}

void ObjectStorageWebsiteCdnTab::saveWebsite() {
    quesail::S3WebsiteConfig cfg{indexEdit_->text().trimmed(), errorEdit_->text().trimmed()};
    const QByteArray xml = quesail::buildS3WebsiteXml(cfg);
    try {
        const auto s = quesail::signS3Request(profile_, "PUT", bucket_, {},
                                              {{QStringLiteral("website"), QString{}}},
                                              xml, QByteArrayLiteral("application/xml"));
        auto *reply = network_->put(makeExtraReq(s), xml);
        attachExtraSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                emit statusChanged(extraErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            emit statusChanged(quesail::trText(QStringLiteral("已保存静态网站配置")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        emit statusChanged(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageWebsiteCdnTab::deleteWebsite() {
    try {
        const auto s = quesail::signS3Request(profile_, "DELETE", bucket_, {}, {{QStringLiteral("website"), QString{}}});
        auto *reply = network_->deleteResource(makeExtraReq(s));
        attachExtraSsl(reply, profile_.ignoreSslErrors);
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto err = reply->error();
            const QString errStr = reply->errorString();
            reply->deleteLater();
            if (err != QNetworkReply::NoError || code >= 400) {
                emit statusChanged(extraErrorText(body, errStr), QStringLiteral("danger"));
                return;
            }
            indexEdit_->clear();
            errorEdit_->clear();
            emit statusChanged(quesail::trText(QStringLiteral("已关闭静态网站托管")), QStringLiteral("success"));
        });
    } catch (const std::exception &ex) {
        emit statusChanged(QString::fromUtf8(ex.what()), QStringLiteral("danger"));
    }
}

void ObjectStorageWebsiteCdnTab::generatePurgeCmd() {
    const QStringList urls = cdnUrlsEdit_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    cdnCmdEdit_->setPlainText(quesail::buildCdnPurgeCommandHint(profile_, urls));
}

} // namespace quesail::ui
