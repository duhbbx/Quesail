// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_storage_tools_dialogs.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QComboBox>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSslError>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <exception>

namespace quesail::ui {
namespace {

QString fmtBytes(qint64 b) {
    if (b < 0) return QStringLiteral("-");
    if (b < 1024) return QStringLiteral("%1 B").arg(b);
    if (b < 1024LL * 1024) return QStringLiteral("%1 KiB").arg(QString::number(b / 1024.0, 'f', 1));
    if (b < 1024LL * 1024 * 1024) return QStringLiteral("%1 MiB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 2));
    return QStringLiteral("%1 GiB").arg(QString::number(b / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QNetworkRequest makeToolReq(const quesail::SignedS3Request &s) {
    QNetworkRequest req(s.url);
    req.setTransferTimeout(30000);
    for (auto it = s.headers.cbegin(); it != s.headers.cend(); ++it)
        req.setRawHeader(it.key(), it.value());
    return req;
}

void attachToolSsl(QNetworkReply *r, bool ignore) {
    if (r && ignore) {
        QObject::connect(r, &QNetworkReply::sslErrors, r, [r](const QList<QSslError> &) {
            r->ignoreSslErrors();
        });
    }
}

void fillRankTree(QTreeWidget *tree, const QMap<QString, QPair<int, qint64>> &stats, qint64 totalBytes) {
    struct Row { QString name; int count; qint64 bytes; };
    QVector<Row> rows;
    rows.reserve(int(stats.size()));
    for (auto it = stats.cbegin(); it != stats.cend(); ++it)
        rows.append(Row{it.key(), it.value().first, it.value().second});
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.bytes > b.bytes; });

    tree->clear();
    const auto &c = quesail::activeThemeSpec().colors;
    const QString barCss = QStringLiteral(
        "QProgressBar { background: %1; border: 1px solid %2; border-radius: 3px; height: 12px; text-align: center; }"
        "QProgressBar::chunk { background: %3; border-radius: 2px; }")
        .arg(c.bgSubtle, c.borderSubtle, c.accent);
    for (const auto &r : rows) {
        const double pct = totalBytes > 0 ? (double(r.bytes) * 100.0 / double(totalBytes)) : 0.0;
        auto *item = new QTreeWidgetItem(tree, QStringList{
            r.name, QString::number(r.count), fmtBytes(r.bytes),
            QStringLiteral("%1%").arg(QString::number(pct, 'f', 1)), QString{}
        });
        auto *bar = new QProgressBar(tree);
        bar->setRange(0, 100);
        bar->setValue(int(std::clamp(pct, 0.0, 100.0)));
        bar->setTextVisible(false);
        bar->setStyleSheet(barCss);
        tree->setItemWidget(item, 4, bar);
    }
}

} // namespace

// ============================================================================
// ObjectStorageSearchDialog (#5)
// ============================================================================

ObjectStorageSearchDialog::ObjectStorageSearchDialog(const quesail::ObjectStorageProfile &profile,
                                                     const QString &bucket,
                                                     const QString &initialPrefix,
                                                     QWidget *parent)
    : Dialog(parent), profile_(profile), bucket_(bucket), network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageSearchDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("全局递归搜索")));
    setMinimumSize(780, 500);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(8);

    auto *form = new QHBoxLayout;
    prefixEdit_ = new TextInput(this);
    prefixEdit_->setText(initialPrefix);
    prefixEdit_->setPlaceholderText(quesail::trText(QStringLiteral("限定前缀（留空搜全桶）")));
    patternEdit_ = new TextInput(this);
    patternEdit_->setPlaceholderText(quesail::trText(QStringLiteral("关键词或通配符，如 *.parquet")));
    minSizeMbSpin_ = new NumberInput(this);
    minSizeMbSpin_->setRange(0, 1024000);
    minSizeMbSpin_->setSuffix(QStringLiteral(" MiB+"));
    maxSizeMbSpin_ = new NumberInput(this);
    maxSizeMbSpin_->setRange(0, 1024000);
    maxSizeMbSpin_->setSpecialValueText(quesail::trText(QStringLiteral("不限上限")));
    maxSizeMbSpin_->setSuffix(QStringLiteral(" MiB"));
    storageClassSelect_ = new Select(this);
    storageClassSelect_->addItem(quesail::trText(QStringLiteral("全部存储类型")), QString{});
    for (const QString &cls : quesail::objectStorageProviderCapabilities(profile_.provider).storageClasses)
        storageClassSelect_->addItem(cls, cls);

    form->addWidget(prefixEdit_, 1);
    form->addWidget(patternEdit_, 2);
    form->addWidget(minSizeMbSpin_);
    form->addWidget(maxSizeMbSpin_);
    form->addWidget(storageClassSelect_);
    root->addLayout(form);

    resultsTree_ = new QTreeWidget(this);
    resultsTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("对象路径")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("存储类型")),
        quesail::trText(QStringLiteral("更新时间"))
    });
    resultsTree_->setRootIsDecorated(false);
    resultsTree_->setAlternatingRowColors(true);
    resultsTree_->header()->setStretchLastSection(true);
    resultsTree_->setColumnWidth(0, 380);
    resultsTree_->setColumnWidth(1, 95);
    resultsTree_->setColumnWidth(2, 110);
    root->addWidget(resultsTree_, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("输入条件后点击开始搜索，双击结果可直接定位")), this);
    searchBtn_ = new PushButton(quesail::trText(QStringLiteral("开始搜索")), this);
    searchBtn_->setProperty("primary", true);
    stopBtn_ = new PushButton(quesail::trText(QStringLiteral("停止")), this);
    stopBtn_->setEnabled(false);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(searchBtn_);
    footer->addWidget(stopBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(searchBtn_, &QPushButton::clicked, this, &ObjectStorageSearchDialog::startSearch);
    connect(stopBtn_, &QPushButton::clicked, this, &ObjectStorageSearchDialog::stopSearch);
    connect(patternEdit_, &QLineEdit::returnPressed, this, &ObjectStorageSearchDialog::startSearch);
    connect(resultsTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
        if (!item) return;
        emit locateObjectRequested(bucket_, item->text(0));
        accept();
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
}

ObjectStorageSearchDialog::~ObjectStorageSearchDialog() {
    stopSearch();
}

void ObjectStorageSearchDialog::startSearch() {
    stopSearch();
    cancelled_ = false;
    scanned_ = 0;
    resultsTree_->clear();
    searchBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描对象")));
    scanPage({});
}

void ObjectStorageSearchDialog::stopSearch() {
    cancelled_ = true;
    if (activeReply_) {
        activeReply_->abort();
        activeReply_->deleteLater();
        activeReply_.clear();
    }
    searchBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);
}

void ObjectStorageSearchDialog::scanPage(const QString &token) {
    if (cancelled_) return;
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        const QString pfx = quesail::normalizeObjectStoragePrefix(prefixEdit_->text());
        if (!pfx.isEmpty()) query.insert(QStringLiteral("prefix"), pfx);
        if (!token.isEmpty()) query.insert(QStringLiteral("continuation-token"), token);
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, query);
        auto *reply = network_->get(makeToolReq(s));
        attachToolSsl(reply, profile_.ignoreSslErrors);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (cancelled_ || code >= 400) {
                searchBtn_->setEnabled(true);
                stopBtn_->setEnabled(false);
                return;
            }
            const auto list = quesail::parseS3ListObjectsV2Xml(body);
            for (const auto &e : list.entries) {
                if (e.folder || e.key.endsWith('/')) continue;
                ++scanned_;
                appendIfMatched(e);
            }
            statusLabel_->setText(quesail::trText(QStringLiteral("已扫描 %1 项，命中 %2 项"))
                                      .arg(scanned_).arg(resultsTree_->topLevelItemCount()));
            if (!cancelled_ && list.truncated && !list.nextContinuationToken.isEmpty()) {
                scanPage(list.nextContinuationToken);
            } else {
                searchBtn_->setEnabled(true);
                stopBtn_->setEnabled(false);
            }
        });
    } catch (const std::exception &) {
        searchBtn_->setEnabled(true);
        stopBtn_->setEnabled(false);
    }
}

void ObjectStorageSearchDialog::appendIfMatched(const quesail::ObjectStorageEntry &e) {
    const QString pat = patternEdit_->text().trimmed();
    if (!pat.isEmpty()) {
        if (pat.contains('*') || pat.contains('?')) {
            const QRegularExpression rx(QRegularExpression::wildcardToRegularExpression(pat),
                                        QRegularExpression::CaseInsensitiveOption);
            if (!rx.match(e.key).hasMatch() && !rx.match(QFileInfo(e.key).fileName()).hasMatch())
                return;
        } else if (!e.key.contains(pat, Qt::CaseInsensitive)) {
            return;
        }
    }
    const qint64 minBytes = qint64(minSizeMbSpin_->value()) * 1024 * 1024;
    const qint64 maxBytes = qint64(maxSizeMbSpin_->value()) * 1024 * 1024;
    if (e.size < minBytes) return;
    if (maxBytes > 0 && e.size > maxBytes) return;
    const QString cls = storageClassSelect_->currentData().toString();
    if (!cls.isEmpty() && e.storageClass.compare(cls, Qt::CaseInsensitive) != 0) return;

    new QTreeWidgetItem(resultsTree_, QStringList{e.key, fmtBytes(e.size), e.storageClass, e.lastModified});
}

// ============================================================================
// ObjectStorageAnalyticsDialog (#5)
// ============================================================================

ObjectStorageAnalyticsDialog::ObjectStorageAnalyticsDialog(const quesail::ObjectStorageProfile &profile,
                                                           const QString &bucket,
                                                           const QString &initialPrefix,
                                                           QWidget *parent)
    : Dialog(parent), profile_(profile), bucket_(bucket),
      prefix_(quesail::normalizeObjectStoragePrefix(initialPrefix)),
      network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageAnalyticsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("存储空间占用分析")));
    setMinimumSize(780, 520);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *kpiRow = new QHBoxLayout;
    auto makeKpi = [this](const QString &label, QLabel *&valOut) {
        auto *card = new QGroupBox(label, this);
        auto *vl = new QVBoxLayout(card);
        vl->setContentsMargins(10, 6, 10, 6);
        valOut = new QLabel(QStringLiteral("-"), card);
        valOut->setProperty("i18nSkip", true);
        applyRelativeFont(valOut, 3, true);
        vl->addWidget(valOut);
        return card;
    };
    kpiRow->addWidget(makeKpi(quesail::trText(QStringLiteral("总对象数")), kpiObjects_));
    kpiRow->addWidget(makeKpi(quesail::trText(QStringLiteral("总容量")), kpiBytes_));
    kpiRow->addWidget(makeKpi(quesail::trText(QStringLiteral("最大对象")), kpiMax_));
    kpiRow->addWidget(makeKpi(quesail::trText(QStringLiteral("目录分组数")), kpiDirs_));
    root->addLayout(kpiRow);

    auto *tabs = new QTabWidget(this);
    auto makeRankTree = [tabs] {
        auto *t = new QTreeWidget(tabs);
        t->setHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("分组")),
            quesail::trText(QStringLiteral("文件数")),
            quesail::trText(QStringLiteral("占用大小")),
            quesail::trText(QStringLiteral("占比")),
            quesail::trText(QStringLiteral("分布"))
        });
        t->setRootIsDecorated(false);
        t->setAlternatingRowColors(true);
        t->header()->setStretchLastSection(true);
        t->setColumnWidth(0, 240);
        t->setColumnWidth(1, 80);
        t->setColumnWidth(2, 105);
        t->setColumnWidth(3, 70);
        return t;
    };
    dirTree_ = makeRankTree();
    extTree_ = makeRankTree();
    classTree_ = makeRankTree();
    topTree_ = new QTreeWidget(tabs);
    topTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("对象路径")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("存储类型")),
        quesail::trText(QStringLiteral("更新时间"))
    });
    topTree_->setRootIsDecorated(false);
    topTree_->setAlternatingRowColors(true);
    topTree_->header()->setStretchLastSection(true);
    topTree_->setColumnWidth(0, 380);

    tabs->addTab(dirTree_, quesail::trText(QStringLiteral("一级目录排行")));
    tabs->addTab(extTree_, quesail::trText(QStringLiteral("扩展名分布")));
    tabs->addTab(classTree_, quesail::trText(QStringLiteral("存储类型分布")));
    tabs->addTab(topTree_, quesail::trText(QStringLiteral("Top 50 最大对象")));
    root->addWidget(tabs, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(this);
    scanBtn_ = new PushButton(quesail::trText(QStringLiteral("重新统计")), this);
    stopBtn_ = new PushButton(quesail::trText(QStringLiteral("停止")), this);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(scanBtn_);
    footer->addWidget(stopBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(scanBtn_, &QPushButton::clicked, this, &ObjectStorageAnalyticsDialog::startScan);
    connect(stopBtn_, &QPushButton::clicked, this, &ObjectStorageAnalyticsDialog::stopScan);
    connect(topTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
        if (!item) return;
        emit locateObjectRequested(bucket_, item->text(0));
        accept();
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    startScan();
}

ObjectStorageAnalyticsDialog::~ObjectStorageAnalyticsDialog() {
    stopScan();
}

void ObjectStorageAnalyticsDialog::startScan() {
    stopScan();
    cancelled_ = false;
    scanned_.clear();
    scanBtn_->setEnabled(false);
    stopBtn_->setEnabled(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描统计")));
    scanPage({});
}

void ObjectStorageAnalyticsDialog::stopScan() {
    cancelled_ = true;
    if (activeReply_) {
        activeReply_->abort();
        activeReply_->deleteLater();
        activeReply_.clear();
    }
    scanBtn_->setEnabled(true);
    stopBtn_->setEnabled(false);
}

void ObjectStorageAnalyticsDialog::scanPage(const QString &token) {
    if (cancelled_) return;
    try {
        QMap<QString, QString> query{
            {QStringLiteral("list-type"), QStringLiteral("2")},
            {QStringLiteral("max-keys"), QStringLiteral("1000")}
        };
        if (!prefix_.isEmpty()) query.insert(QStringLiteral("prefix"), prefix_);
        if (!token.isEmpty()) query.insert(QStringLiteral("continuation-token"), token);
        const auto s = quesail::signS3Request(profile_, "GET", bucket_, {}, query);
        auto *reply = network_->get(makeToolReq(s));
        attachToolSsl(reply, profile_.ignoreSslErrors);
        activeReply_ = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply] {
            if (activeReply_ == reply) activeReply_.clear();
            const auto body = reply->readAll();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (cancelled_ || code >= 400) {
                scanBtn_->setEnabled(true);
                stopBtn_->setEnabled(false);
                rebuildReport();
                return;
            }
            const auto list = quesail::parseS3ListObjectsV2Xml(body);
            for (const auto &e : list.entries) {
                if (!e.folder && !e.key.endsWith('/'))
                    scanned_.append(e);
            }
            statusLabel_->setText(quesail::trText(QStringLiteral("已统计 %1 个对象")).arg(scanned_.size()));
            if (!cancelled_ && list.truncated && !list.nextContinuationToken.isEmpty()) {
                scanPage(list.nextContinuationToken);
            } else {
                scanBtn_->setEnabled(true);
                stopBtn_->setEnabled(false);
                rebuildReport();
            }
        });
    } catch (const std::exception &) {
        scanBtn_->setEnabled(true);
        stopBtn_->setEnabled(false);
    }
}

void ObjectStorageAnalyticsDialog::rebuildReport() {
    qint64 totalBytes = 0;
    qint64 maxBytes = 0;
    QMap<QString, QPair<int, qint64>> byDir;
    QMap<QString, QPair<int, qint64>> byExt;
    QMap<QString, QPair<int, qint64>> byClass;

    for (const auto &e : scanned_) {
        totalBytes += e.size;
        if (e.size > maxBytes) maxBytes = e.size;

        const QString rel = (!prefix_.isEmpty() && e.key.startsWith(prefix_)) ? e.key.mid(int(prefix_.size())) : e.key;
        const int slash = rel.indexOf(QLatin1Char('/'));
        const QString dir = slash >= 0 ? rel.left(slash + 1) : quesail::trText(QStringLiteral("(根目录)"));
        byDir[dir].first += 1;
        byDir[dir].second += e.size;

        const QString ext = QFileInfo(e.key).suffix().toLower();
        const QString extKey = ext.isEmpty() ? quesail::trText(QStringLiteral("(无扩展名)")) : (QLatin1Char('.') + ext);
        byExt[extKey].first += 1;
        byExt[extKey].second += e.size;

        const QString cls = e.storageClass.isEmpty() ? QStringLiteral("STANDARD") : e.storageClass;
        byClass[cls].first += 1;
        byClass[cls].second += e.size;
    }

    kpiObjects_->setText(QString::number(scanned_.size()));
    kpiBytes_->setText(fmtBytes(totalBytes));
    kpiMax_->setText(fmtBytes(maxBytes));
    kpiDirs_->setText(QString::number(byDir.size()));

    fillRankTree(dirTree_, byDir, totalBytes);
    fillRankTree(extTree_, byExt, totalBytes);
    fillRankTree(classTree_, byClass, totalBytes);

    QVector<quesail::ObjectStorageEntry> sorted = scanned_;
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) { return a.size > b.size; });
    topTree_->clear();
    const int limit = std::min(50, int(sorted.size()));
    for (int i = 0; i < limit; ++i) {
        const auto &e = sorted.at(i);
        new QTreeWidgetItem(topTree_, QStringList{e.key, fmtBytes(e.size), e.storageClass, e.lastModified});
    }
}

// ============================================================================
// ObjectStorageBatchOpsDialog (#6)
// ============================================================================

ObjectStorageBatchOpsDialog::ObjectStorageBatchOpsDialog(const quesail::ObjectStorageProfile &profile,
                                                         const QString &bucket,
                                                         const QStringList &objectKeys,
                                                         QWidget *parent)
    : Dialog(parent), profile_(profile), bucket_(bucket), keys_(objectKeys),
      network_(new QNetworkAccessManager(this)) {
    setObjectName(QStringLiteral("objectStorageBatchOpsDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("批量运维操作")));
    setMinimumSize(600, 420);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *hdr = new QLabel(quesail::trText(QStringLiteral("已选 %1 个对象（%2）")).arg(keys_.size()).arg(bucket_), this);
    applyRelativeFont(hdr, 1, true);
    root->addWidget(hdr);

    auto *tabs = new QTabWidget(this);

    // Tab 1: Storage class & restore archive
    auto *scPage = new QWidget(tabs);
    auto *scForm = new QFormLayout(scPage);
    storageClassSelect_ = new Select(scPage);
    for (const QString &cls : quesail::objectStorageProviderCapabilities(profile_.provider).storageClasses)
        storageClassSelect_->addItem(cls, cls);
    auto *applyScBtn = new PushButton(quesail::trText(QStringLiteral("批量修改存储类型")), scPage);
    applyScBtn->setProperty("primary", true);
    scForm->addRow(quesail::trText(QStringLiteral("目标存储类型")), storageClassSelect_);
    scForm->addRow(QString{}, applyScBtn);

    restoreDaysSpin_ = new NumberInput(scPage);
    restoreDaysSpin_->setRange(1, 365);
    restoreDaysSpin_->setValue(7);
    restoreDaysSpin_->setSuffix(quesail::trText(QStringLiteral(" 天")));
    restoreTierSelect_ = new Select(scPage);
    restoreTierSelect_->addItem(QStringLiteral("Standard"), QStringLiteral("Standard"));
    restoreTierSelect_->addItem(QStringLiteral("Expedited"), QStringLiteral("Expedited"));
    restoreTierSelect_->addItem(QStringLiteral("Bulk"), QStringLiteral("Bulk"));
    auto *restoreBtn = new PushButton(quesail::trText(QStringLiteral("发起归档解冻")), scPage);
    scForm->addRow(quesail::trText(QStringLiteral("解冻保留天数")), restoreDaysSpin_);
    scForm->addRow(quesail::trText(QStringLiteral("解冻速率")), restoreTierSelect_);
    scForm->addRow(QString{}, restoreBtn);
    tabs->addTab(scPage, quesail::trText(QStringLiteral("存储类型与解冻")));

    // Tab 2: HTTP headers & metadata
    auto *metaPage = new QWidget(tabs);
    auto *metaLayout = new QVBoxLayout(metaPage);
    auto *mf = new QFormLayout;
    cacheControlEdit_ = new TextInput(metaPage);
    cacheControlEdit_->setPlaceholderText(QStringLiteral("public, max-age=31536000"));
    contentTypeEdit_ = new TextInput(metaPage);
    contentTypeEdit_->setPlaceholderText(quesail::trText(QStringLiteral("留空则保留原类型")));
    mf->addRow(QStringLiteral("Cache-Control"), cacheControlEdit_);
    mf->addRow(QStringLiteral("Content-Type"), contentTypeEdit_);
    metaLayout->addLayout(mf);
    metaTable_ = new QTableWidget(0, 2, metaPage);
    metaTable_->setHorizontalHeaderLabels(QStringList{QStringLiteral("x-amz-meta-*"), quesail::trText(QStringLiteral("值"))});
    metaTable_->horizontalHeader()->setStretchLastSection(true);
    metaTable_->verticalHeader()->hide();
    metaLayout->addWidget(metaTable_, 1);
    auto *mb = new QHBoxLayout;
    auto *addMeta = new PushButton(quesail::trText(QStringLiteral("添加元数据")), metaPage);
    auto *applyMeta = new PushButton(quesail::trText(QStringLiteral("批量应用元数据")), metaPage);
    applyMeta->setProperty("primary", true);
    mb->addWidget(addMeta);
    mb->addStretch(1);
    mb->addWidget(applyMeta);
    metaLayout->addLayout(mb);
    tabs->addTab(metaPage, quesail::trText(QStringLiteral("HTTP 头与元数据")));

    // Tab 3: Tags & ACL
    auto *tagPage = new QWidget(tabs);
    auto *tagLayout = new QVBoxLayout(tagPage);
    tagsTable_ = new QTableWidget(0, 2, tagPage);
    tagsTable_->setHorizontalHeaderLabels(QStringList{quesail::trText(QStringLiteral("标签键")), quesail::trText(QStringLiteral("标签值"))});
    tagsTable_->horizontalHeader()->setStretchLastSection(true);
    tagsTable_->verticalHeader()->hide();
    tagLayout->addWidget(tagsTable_, 1);
    auto *tb = new QHBoxLayout;
    auto *addTag = new PushButton(quesail::trText(QStringLiteral("添加标签")), tagPage);
    auto *applyTag = new PushButton(quesail::trText(QStringLiteral("批量应用标签")), tagPage);
    tb->addWidget(addTag);
    tb->addStretch(1);
    tb->addWidget(applyTag);
    tagLayout->addLayout(tb);
    auto *aclRow = new QHBoxLayout;
    aclSelect_ = new Select(tagPage);
    aclSelect_->addItem(QStringLiteral("private"), QStringLiteral("private"));
    aclSelect_->addItem(QStringLiteral("public-read"), QStringLiteral("public-read"));
    aclSelect_->addItem(QStringLiteral("public-read-write"), QStringLiteral("public-read-write"));
    auto *applyAcl = new PushButton(quesail::trText(QStringLiteral("批量应用 ACL")), tagPage);
    aclRow->addWidget(new QLabel(quesail::trText(QStringLiteral("快捷权限")), tagPage));
    aclRow->addWidget(aclSelect_, 1);
    aclRow->addWidget(applyAcl);
    tagLayout->addLayout(aclRow);
    tabs->addTab(tagPage, quesail::trText(QStringLiteral("标签与 ACL")));

    root->addWidget(tabs, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(applyScBtn, &QPushButton::clicked, this, &ObjectStorageBatchOpsDialog::applyStorageClass);
    connect(restoreBtn, &QPushButton::clicked, this, &ObjectStorageBatchOpsDialog::applyRestoreArchive);
    connect(addMeta, &QPushButton::clicked, this, [this] {
        const int r = metaTable_->rowCount();
        metaTable_->insertRow(r);
        metaTable_->setItem(r, 0, new QTableWidgetItem(QStringLiteral("x-amz-meta-")));
        metaTable_->setItem(r, 1, new QTableWidgetItem(QString{}));
    });
    connect(applyMeta, &QPushButton::clicked, this, &ObjectStorageBatchOpsDialog::applyHeadersMetadata);
    connect(addTag, &QPushButton::clicked, this, [this] {
        const int r = tagsTable_->rowCount();
        tagsTable_->insertRow(r);
        tagsTable_->setItem(r, 0, new QTableWidgetItem(QString{}));
        tagsTable_->setItem(r, 1, new QTableWidgetItem(QString{}));
    });
    connect(applyTag, &QPushButton::clicked, this, &ObjectStorageBatchOpsDialog::applyTags);
    connect(applyAcl, &QPushButton::clicked, this, &ObjectStorageBatchOpsDialog::applyAcl);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
}

void ObjectStorageBatchOpsDialog::recordResult(bool ok, const QString &err) {
    if (ok) ++succeeded_; else ++failed_;
    --pending_;
    if (pending_ <= 0) {
        statusLabel_->setText(quesail::trText(QStringLiteral("完成：成功 %1，失败 %2%3"))
                                  .arg(succeeded_).arg(failed_)
                                  .arg(err.isEmpty() ? QString{} : QStringLiteral("（%1）").arg(err)));
        emit batchCompleted(succeeded_, failed_);
    }
}

void ObjectStorageBatchOpsDialog::applyStorageClass() {
    if (keys_.isEmpty()) return;
    pending_ = int(keys_.size()); succeeded_ = 0; failed_ = 0;
    const QByteArray sc = storageClassSelect_->currentData().toString().toLatin1();
    for (const QString &key : keys_) {
        try {
            QMap<QByteArray, QByteArray> extra;
            extra.insert(QByteArrayLiteral("x-amz-copy-source"), quesail::buildS3CopySourceHeader(bucket_, key));
            extra.insert(QByteArrayLiteral("x-amz-storage-class"), sc);
            extra.insert(QByteArrayLiteral("x-amz-metadata-directive"), QByteArrayLiteral("COPY"));
            const auto s = quesail::signS3Request(profile_, "PUT", bucket_, key, {}, {}, {}, {}, extra);
            auto *r = network_->put(makeToolReq(s), QByteArray{});
            attachToolSsl(r, profile_.ignoreSslErrors);
            connect(r, &QNetworkReply::finished, this, [this, r] {
                const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = r->errorString();
                r->deleteLater();
                recordResult(code < 400, code >= 400 ? err : QString{});
            });
        } catch (const std::exception &ex) { recordResult(false, QString::fromUtf8(ex.what())); }
    }
}

void ObjectStorageBatchOpsDialog::applyRestoreArchive() {
    if (keys_.isEmpty()) return;
    pending_ = int(keys_.size()); succeeded_ = 0; failed_ = 0;
    const QByteArray xml = quesail::buildS3RestoreObjectXml(restoreDaysSpin_->value(),
                                                            restoreTierSelect_->currentData().toString());
    for (const QString &key : keys_) {
        try {
            const auto s = quesail::signS3Request(profile_, "POST", bucket_, key,
                                                  {{QStringLiteral("restore"), QString{}}},
                                                  xml, QByteArrayLiteral("application/xml"));
            auto *r = network_->post(makeToolReq(s), xml);
            attachToolSsl(r, profile_.ignoreSslErrors);
            connect(r, &QNetworkReply::finished, this, [this, r] {
                const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = r->errorString();
                r->deleteLater();
                recordResult(code < 400, code >= 400 ? err : QString{});
            });
        } catch (const std::exception &ex) { recordResult(false, QString::fromUtf8(ex.what())); }
    }
}

void ObjectStorageBatchOpsDialog::applyHeadersMetadata() {
    if (keys_.isEmpty()) return;
    pending_ = int(keys_.size()); succeeded_ = 0; failed_ = 0;
    QMap<QByteArray, QByteArray> baseExtra;
    baseExtra.insert(QByteArrayLiteral("x-amz-metadata-directive"), QByteArrayLiteral("REPLACE"));
    if (!cacheControlEdit_->text().trimmed().isEmpty())
        baseExtra.insert(QByteArrayLiteral("cache-control"), cacheControlEdit_->text().trimmed().toUtf8());
    for (int r = 0; r < metaTable_->rowCount(); ++r) {
        const QString k = metaTable_->item(r, 0) ? metaTable_->item(r, 0)->text().trimmed().toLower() : QString{};
        const QString v = metaTable_->item(r, 1) ? metaTable_->item(r, 1)->text().trimmed() : QString{};
        if (k.isEmpty()) continue;
        baseExtra.insert(k.startsWith(QLatin1String("x-amz-meta-")) ? k.toLatin1() : (QByteArrayLiteral("x-amz-meta-") + k.toUtf8()),
                         v.toUtf8());
    }
    const QByteArray forcedCt = contentTypeEdit_->text().trimmed().toUtf8();
    for (const QString &key : keys_) {
        try {
            QMap<QByteArray, QByteArray> extra = baseExtra;
            extra.insert(QByteArrayLiteral("x-amz-copy-source"), quesail::buildS3CopySourceHeader(bucket_, key));
            const QByteArray ct = forcedCt.isEmpty() ? quesail::guessObjectContentType(key) : forcedCt;
            const auto s = quesail::signS3Request(profile_, "PUT", bucket_, key, {}, {}, ct, {}, extra);
            auto *r = network_->put(makeToolReq(s), QByteArray{});
            attachToolSsl(r, profile_.ignoreSslErrors);
            connect(r, &QNetworkReply::finished, this, [this, r] {
                const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = r->errorString();
                r->deleteLater();
                recordResult(code < 400, code >= 400 ? err : QString{});
            });
        } catch (const std::exception &ex) { recordResult(false, QString::fromUtf8(ex.what())); }
    }
}

void ObjectStorageBatchOpsDialog::applyTags() {
    if (keys_.isEmpty()) return;
    QMap<QString, QString> tags;
    for (int r = 0; r < tagsTable_->rowCount(); ++r) {
        const QString k = tagsTable_->item(r, 0) ? tagsTable_->item(r, 0)->text().trimmed() : QString{};
        const QString v = tagsTable_->item(r, 1) ? tagsTable_->item(r, 1)->text() : QString{};
        if (!k.isEmpty()) tags.insert(k, v);
    }
    const QByteArray xml = quesail::buildS3TaggingXml(tags);
    const QByteArray md5 = QCryptographicHash::hash(xml, QCryptographicHash::Md5).toBase64();
    QMap<QByteArray, QByteArray> extra;
    extra.insert(QByteArrayLiteral("Content-MD5"), md5);
    pending_ = int(keys_.size()); succeeded_ = 0; failed_ = 0;
    for (const QString &key : keys_) {
        try {
            const auto s = quesail::signS3Request(profile_, "PUT", bucket_, key,
                                                  {{QStringLiteral("tagging"), QString{}}},
                                                  xml, QByteArrayLiteral("application/xml"), {}, extra);
            auto *r = network_->put(makeToolReq(s), xml);
            attachToolSsl(r, profile_.ignoreSslErrors);
            connect(r, &QNetworkReply::finished, this, [this, r] {
                const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = r->errorString();
                r->deleteLater();
                recordResult(code < 400, code >= 400 ? err : QString{});
            });
        } catch (const std::exception &ex) { recordResult(false, QString::fromUtf8(ex.what())); }
    }
}

void ObjectStorageBatchOpsDialog::applyAcl() {
    if (keys_.isEmpty()) return;
    QMap<QByteArray, QByteArray> extra;
    extra.insert(QByteArrayLiteral("x-amz-acl"), aclSelect_->currentData().toString().toLatin1());
    pending_ = int(keys_.size()); succeeded_ = 0; failed_ = 0;
    for (const QString &key : keys_) {
        try {
            const auto s = quesail::signS3Request(profile_, "PUT", bucket_, key,
                                                  {{QStringLiteral("acl"), QString{}}}, {}, {}, {}, extra);
            auto *r = network_->put(makeToolReq(s), QByteArray{});
            attachToolSsl(r, profile_.ignoreSslErrors);
            connect(r, &QNetworkReply::finished, this, [this, r] {
                const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
                const auto err = r->errorString();
                r->deleteLater();
                recordResult(code < 400, code >= 400 ? err : QString{});
            });
        } catch (const std::exception &ex) { recordResult(false, QString::fromUtf8(ex.what())); }
    }
}

} // namespace quesail::ui
