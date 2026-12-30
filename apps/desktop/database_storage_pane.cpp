// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_storage_pane.hpp"

#include "background_job.hpp"
#include "connection_categories.hpp"
#include "theme_style.hpp"
#include "quesail/credentials.hpp"
#include "quesail/i18n.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace quesail::ui {

class DatabaseStoragePane::BreakdownBar final : public QWidget {
public:
    struct Segment {
        QString label;
        qint64 bytes = 0;
        int paletteSlot = 0;
    };

    explicit BreakdownBar(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumHeight(34);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        bindThemeRefresh(this, [this] { update(); });
    }

    void setSegments(qint64 totalBytes, QVector<Segment> segments) {
        totalBytes_ = qMax<qint64>(0, totalBytes);
        segments_ = std::move(segments);
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto &c = quesail::activeThemeSpec().colors;
        const QRectF barRect(0.0, 2.0, width(), 12.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(c.bgSubtle));
        p.drawRoundedRect(barRect, 4.0, 4.0);

        const QVector<QColor> palette{
            QColor(c.accent),
            QColor(c.badgeDevFg),
            QColor(c.warning),
            QColor(c.danger),
            QColor(c.textSecondary),
        };

        if (totalBytes_ > 0 && !segments_.isEmpty()) {
            double x = 0.0;
            for (int i = 0; i < int(segments_.size()); ++i) {
                const auto &s = segments_.at(i);
                if (s.bytes <= 0)
                    continue;
                const double w = qMax(3.0, double(width()) * double(s.bytes) / double(totalBytes_));
                const double clampedW = qMin(w, double(width()) - x);
                if (clampedW <= 0.5)
                    break;
                p.setBrush(palette.at(s.paletteSlot % int(palette.size())));
                p.drawRoundedRect(QRectF(x, 2.0, clampedW, 12.0), 3.0, 3.0);
                x += clampedW + 1.5;
            }
        }

        // Compact legend row underneath
        double lx = 0.0;
        const double ly = 20.0;
        const QFont f = quesail::ui::adjustedFont(font(), -1.5, 9.0);
        p.setFont(f);
        const QFontMetrics fm(f);
        for (int i = 0; i < int(segments_.size()) && i < 5; ++i) {
            const auto &s = segments_.at(i);
            const QString text = s.label + QLatin1Char(' ') + quesail::formatUsageBytes(s.bytes);
            const int tw = fm.horizontalAdvance(text);
            if (lx + tw + 18.0 > width() && i > 0)
                break;
            p.setBrush(palette.at(s.paletteSlot % int(palette.size())));
            p.setPen(Qt::NoPen);
            p.drawEllipse(QRectF(lx, ly + 3.0, 8.0, 8.0));
            p.setPen(QColor(c.textSecondary));
            p.drawText(QRectF(lx + 12.0, ly - 1.0, tw + 4.0, 16.0), Qt::AlignVCenter | Qt::AlignLeft, text);
            lx += tw + 24.0;
        }
    }

private:
    qint64 totalBytes_ = 0;
    QVector<Segment> segments_;
};

namespace {

QFrame *buildKpiCard(const QString &title,
                     QLabel **valueOut,
                     QLabel **subOut,
                     QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("storageKpiCard"));
    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(12, 8, 12, 8);
    lay->setSpacing(2);
    auto *lbl = new QLabel(quesail::trText(title), card);
    lbl->setObjectName(QStringLiteral("muted"));
    auto *val = new QLabel(QStringLiteral("-"), card);
    val->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(val, 3, true);
    lay->addWidget(lbl);
    lay->addWidget(val);
    if (subOut) {
        auto *sub = new QLabel(QString{}, card);
        sub->setObjectName(QStringLiteral("muted"));
        sub->setProperty("i18nSkip", true);
        lay->addWidget(sub);
        *subOut = sub;
    }
    if (valueOut)
        *valueOut = val;
    return card;
}

class NumericTreeItem final : public QTreeWidgetItem {
public:
    using QTreeWidgetItem::QTreeWidgetItem;
    bool operator<(const QTreeWidgetItem &other) const override {
        const int col = treeWidget() ? treeWidget()->sortColumn() : 0;
        const QVariant a = data(col, Qt::UserRole + 10);
        const QVariant b = other.data(col, Qt::UserRole + 10);
        if (a.isValid() && b.isValid())
            return a.toDouble() < b.toDouble();
        return text(col).compare(other.text(col), Qt::CaseInsensitive) < 0;
    }
};

void setSortNum(QTreeWidgetItem *item, int col, double value) {
    item->setData(col, Qt::UserRole + 10, value);
}

bool needsPromptCreds(const quesail::ConnectionProfile &base) {
    if (quesail::isFileDatabase(base.driver))
        return false;
    quesail::ConnectionProfile copy = base;
    quesail::useSessionCredentialsOnly(copy);
    if (quesail::hasRememberedSecrets(copy) && !copy.secretsLoaded)
        quesail::loadConnectionSecrets(copy);
    return copy.password.isEmpty() &&
           copy.credentialSource != quesail::CredentialSource::Passwordless &&
           !quesail::usesExternalDatabaseAuth(copy);
}

} // namespace

DatabaseStoragePane::DatabaseStoragePane(
    const QVector<quesail::ConnectionProfile> &profiles,
    const QString &storePath,
    ResolveProfile resolveProfile,
    PolicyGetter getPolicy,
    PolicySetter savePolicy,
    SnapshotObserver onSnapshot,
    const QString &initialProfileId,
    const QString &initialDatabase,
    const QString &initialSchema,
    QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      storePath_(storePath),
      resolveProfile_(std::move(resolveProfile)),
      getPolicy_(std::move(getPolicy)),
      savePolicy_(std::move(savePolicy)),
      onSnapshot_(std::move(onSnapshot)),
      initialSchema_(initialSchema.trimmed()) {
    setObjectName(QStringLiteral("databaseStoragePane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Top toolbar
    auto *topRow = new QHBoxLayout;
    topRow->setSpacing(6);
    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("连接")), this));
    connectionSelect_ = new Select(this);
    connectionSelect_->setObjectName(QStringLiteral("storageConnectionSelect"));
    connectionSelect_->setSearchMode(Select::SearchMode::Always);
    for (int i = 0; i < int(profiles_.size()); ++i) {
        const auto &p = profiles_.at(i);
        if (!quesail::supportsDatabaseStorageUsage(p.driver))
            continue;
        connectionSelect_->addItem(connectionListIcon(p.driver), p.name, p.id);
    }

    topRow->addWidget(connectionSelect_, 2);
    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("数据库")), this));
    databaseSelect_ = new Select(this);
    databaseSelect_->setObjectName(QStringLiteral("storageDatabaseSelect"));
    databaseSelect_->setSearchMode(Select::SearchMode::Always);
    databaseSelect_->setMinimumWidth(140);
    databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
    topRow->addWidget(databaseSelect_, 1);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新空间")),
                             QStringLiteral("storageRefresh"), QuickActionIcon::Refresh, this);
    policyBtn_ = new Button(quesail::trText(QStringLiteral("预警设置")),
                            QStringLiteral("storagePolicy"), QuickActionIcon::Settings, this);
    wasteBtn_ = new Button(quesail::trText(QStringLiteral("存储瘦身顾问")),
                           QStringLiteral("storageOpenWaste"), QuickActionIcon::Check, this);
    copyBtn_ = new Button(quesail::trText(QStringLiteral("复制报告")),
                          QStringLiteral("storageCopyReport"), QuickActionIcon::Copy, this);
    topRow->addWidget(refreshBtn_);
    topRow->addWidget(policyBtn_);
    topRow->addWidget(wasteBtn_);
    topRow->addWidget(copyBtn_);
    root->addLayout(topRow);

    // Alert banner (hidden when Normal)
    alertBanner_ = new QFrame(this);
    alertBanner_->setObjectName(QStringLiteral("storageAlertBanner"));
    auto *bannerLay = new QHBoxLayout(alertBanner_);
    bannerLay->setContentsMargins(10, 6, 10, 6);
    alertBannerText_ = new QLabel(alertBanner_);
    alertBannerText_->setWordWrap(true);
    bannerLay->addWidget(alertBannerText_, 1);
    alertBanner_->hide();
    root->addWidget(alertBanner_);

    // KPI row
    auto *kpiRow = new QHBoxLayout;
    kpiRow->setSpacing(8);
    kpiRow->addWidget(buildKpiCard(QStringLiteral("磁盘总占用"), &kpiTotal_, &kpiDelta_, this), 1);
    kpiRow->addWidget(buildKpiCard(QStringLiteral("内存占用"), &kpiMemory_, &kpiMemorySub_, this), 1);
    kpiRow->addWidget(buildKpiCard(QStringLiteral("数据 / 索引"), &kpiDataIndex_, &kpiWaterSub_, this), 1);
    kpiRow->addWidget(buildKpiCard(QStringLiteral("最大占用源"), &kpiTop_, nullptr, this), 1);
    root->addLayout(kpiRow);

    breakdownBar_ = new BreakdownBar(this);
    root->addWidget(breakdownBar_);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 0);
    progressBar_->hide();
    root->addWidget(progressBar_);

    // Drill-down tabs
    detailTabs_ = new QTabWidget(this);
    detailTabs_->setObjectName(QStringLiteral("storageDetailTabs"));

    dbTree_ = new QTreeWidget(detailTabs_);
    dbTree_->setRootIsDecorated(false);
    dbTree_->setAlternatingRowColors(true);
    dbTree_->setSortingEnabled(true);
    dbTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("数据库 / Schema")),
        quesail::trText(QStringLiteral("总占用")),
        quesail::trText(QStringLiteral("数据")),
        quesail::trText(QStringLiteral("索引")),
        quesail::trText(QStringLiteral("空闲/碎片")),
        quesail::trText(QStringLiteral("说明"))
    });
    dbTree_->header()->setStretchLastSection(true);
    detailTabs_->addTab(dbTree_, quesail::trText(QStringLiteral("数据库 / Schema")));

    auto *tableTab = new QWidget(detailTabs_);
    auto *tableLay = new QVBoxLayout(tableTab);
    tableLay->setContentsMargins(6, 6, 6, 6);
    tableLay->setSpacing(6);
    tableFilter_ = new TextInput(tableTab);
    tableFilter_->setPlaceholderText(quesail::trText(QStringLiteral("筛选表名或 Schema")));
    tableFilter_->setClearButtonEnabled(true);
    tableLay->addWidget(tableFilter_);
    tableTree_ = new QTreeWidget(tableTab);
    tableTree_->setRootIsDecorated(false);
    tableTree_->setAlternatingRowColors(true);
    tableTree_->setSortingEnabled(true);
    tableTree_->setContextMenuPolicy(Qt::CustomContextMenu);
    tableTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表 / 对象")),
        quesail::trText(QStringLiteral("总占用")),
        quesail::trText(QStringLiteral("数据")),
        quesail::trText(QStringLiteral("索引")),
        quesail::trText(QStringLiteral("空闲/碎片")),
        quesail::trText(QStringLiteral("估算行数")),
        quesail::trText(QStringLiteral("占比"))
    });
    tableTree_->header()->resizeSection(0, 220);
    tableTree_->header()->setStretchLastSection(true);
    tableLay->addWidget(tableTree_, 1);
    detailTabs_->addTab(tableTab, quesail::trText(QStringLiteral("大表与索引")));

    tablespaceTree_ = new QTreeWidget(detailTabs_);
    tablespaceTree_->setRootIsDecorated(false);
    tablespaceTree_->setAlternatingRowColors(true);
    tablespaceTree_->setSortingEnabled(true);
    tablespaceTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("表空间 / 文件")),
        quesail::trText(QStringLiteral("已用")),
        quesail::trText(QStringLiteral("上限")),
        quesail::trText(QStringLiteral("使用率")),
        quesail::trText(QStringLiteral("详情"))
    });
    tablespaceTree_->header()->setStretchLastSection(true);
    detailTabs_->addTab(tablespaceTree_, quesail::trText(QStringLiteral("表空间 / 数据文件")));

    logTree_ = new QTreeWidget(detailTabs_);
    logTree_->setRootIsDecorated(false);
    logTree_->setAlternatingRowColors(true);
    logTree_->setSortingEnabled(true);
    logTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("日志 / WAL / Binlog")),
        quesail::trText(QStringLiteral("占用")),
        quesail::trText(QStringLiteral("详情"))
    });
    logTree_->header()->setStretchLastSection(true);
    detailTabs_->addTab(logTree_, quesail::trText(QStringLiteral("日志 / WAL / Binlog")));

    memoryTree_ = new QTreeWidget(detailTabs_);
    memoryTree_->setRootIsDecorated(false);
    memoryTree_->setAlternatingRowColors(true);
    memoryTree_->setSortingEnabled(true);
    memoryTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("指标 / 内存池")),
        quesail::trText(QStringLiteral("已用 / 配置")),
        quesail::trText(QStringLiteral("上限")),
        quesail::trText(QStringLiteral("使用率")),
        quesail::trText(QStringLiteral("说明"))
    });
    memoryTree_->header()->resizeSection(0, 220);
    memoryTree_->header()->setStretchLastSection(true);
    detailTabs_->addTab(memoryTree_, quesail::trText(QStringLiteral("内存占用")));

    root->addWidget(detailTabs_, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("正在准备空间统计")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    root->addWidget(statusLabel_);

    connect(connectionSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!initializing_)
            onConnectionChanged();
    });
    connect(databaseSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
        if (!initializing_)
            onDatabaseChanged();
    });
    connect(refreshBtn_, &QToolButton::clicked, this, [this] { refreshNow(); });
    connect(policyBtn_, &QToolButton::clicked, this, [this] { openAlertPolicyDialog(); });
    connect(wasteBtn_, &QToolButton::clicked, this, [this] {
        emit openStorageWasteRequested(currentProfileId(), currentDatabase(), initialSchema_);
    });
    connect(copyBtn_, &QToolButton::clicked, this, [this] { copyMarkdownReport(); });
    connect(tableFilter_, &QLineEdit::textChanged, this, [this] { filterTables(); });
    connect(dbTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item)
            return;
        const QString dbName = item->data(0, Qt::UserRole).toString();
        if (dbName.isEmpty())
            return;
        const int idx = databaseSelect_->findData(dbName);
        if (idx >= 0) {
            databaseSelect_->setCurrentIndex(idx);
        } else {
            const QSignalBlocker b(databaseSelect_);
            databaseSelect_->addItem(dbName, dbName);
            databaseSelect_->setCurrentIndex(databaseSelect_->count() - 1);
            onDatabaseChanged();
        }
        detailTabs_->setCurrentIndex(1);
    });
    connect(tableTree_, &QTreeWidget::customContextMenuRequested, this, [this](const QPoint &pt) {
        auto *item = tableTree_->itemAt(pt);
        if (!item)
            return;
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx < 0 || idx >= int(lastSnapshot_.tables.size()))
            return;
        const auto &t = lastSnapshot_.tables.at(idx);
        QMenu menu(this);
        menu.addAction(quesail::trText(QStringLiteral("打开表数据")), this, [this, t] {
            quesail::CatalogNode node;
            node.kind = QStringLiteral("table");
            node.database = t.database.isEmpty() ? currentDatabase() : t.database;
            node.schema = t.schema;
            node.object = t.name;
            node.name = t.name;
            emit openTableRequested(currentProfileId(), node);
        });
        menu.exec(tableTree_->viewport()->mapToGlobal(pt));
    });

    bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    refreshThemeStyles();

    focusProfile(initialProfileId, initialDatabase, initialSchema);
    initializing_ = false;
    QPointer<DatabaseStoragePane> self(this);
    QTimer::singleShot(0, this, [self] {
        if (self)
            self->refreshNow();
    });
}

DatabaseStoragePane::~DatabaseStoragePane() {
    cancelLoad();
    if (workerThread_ && workerThread_->isRunning())
        workerThread_->wait(5000);
}

QJsonObject DatabaseStoragePane::sessionState() const {
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("databaseStorage")},
        {QStringLiteral("profileId"), currentProfileId()},
        {QStringLiteral("database"), currentDatabase()},
        {QStringLiteral("schema"), initialSchema_},
    };
}

void DatabaseStoragePane::focusProfile(const QString &profId,
                                       const QString &dbName,
                                       const QString &schemaName) {
    const QSignalBlocker bc(connectionSelect_);
    if (!profId.isEmpty()) {
        const int idx = connectionSelect_->findData(profId);
        if (idx >= 0)
            connectionSelect_->setCurrentIndex(idx);
    }
    initialSchema_ = schemaName.trimmed();
    const QSignalBlocker bd(databaseSelect_);
    databaseSelect_->clear();
    databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
    if (!dbName.trimmed().isEmpty()) {
        databaseSelect_->addItem(dbName.trimmed(), dbName.trimmed());
        databaseSelect_->setCurrentIndex(1);
    }
    profileId = currentProfileId();
    database = currentDatabase();
    if (!initializing_)
        refreshNow();
}

QString DatabaseStoragePane::currentProfileId() const {
    return connectionSelect_ ? connectionSelect_->currentData().toString() : QString{};
}

QString DatabaseStoragePane::currentDatabase() const {
    return databaseSelect_ ? databaseSelect_->currentData().toString().trimmed() : QString{};
}

quesail::ConnectionProfile DatabaseStoragePane::currentProfile(bool *ok) const {
    const QString id = currentProfileId();
    for (int i = 0; i < int(profiles_.size()); ++i) {
        if (profiles_.at(i).id == id) {
            if (ok) *ok = true;
            return profiles_.at(i);
        }
    }
    if (ok) *ok = false;
    return {};
}

void DatabaseStoragePane::onConnectionChanged() {
    initialSchema_.clear();
    const QSignalBlocker bd(databaseSelect_);
    databaseSelect_->clear();
    databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
    profileId = currentProfileId();
    database.clear();
    refreshNow();
}

void DatabaseStoragePane::onDatabaseChanged() {
    database = currentDatabase();
    refreshNow();
}

void DatabaseStoragePane::cancelLoad() {
    ++requestSeq_;
    if (cancel_)
        cancel_->store(true);
}

void DatabaseStoragePane::setBusy(bool busy) {
    busy_ = busy;
    refreshBtn_->setEnabled(!busy);
    progressBar_->setVisible(busy);
}

void DatabaseStoragePane::refreshNow() {
    bool ok = false;
    const quesail::ConnectionProfile base = currentProfile(&ok);
    if (!ok) {
        statusLabel_->setText(quesail::trText(QStringLiteral("请选择支持空间探测的数据库连接")));
        return;
    }
    quesail::ConnectionProfile work = base;
    if (resolveProfile_ && needsPromptCreds(base)) {
        const auto authed = resolveProfile_(base.id);
        if (!authed) {
            statusLabel_->setText(quesail::trText(QStringLiteral("未完成连接认证，可点击刷新重试")));
            return;
        }
        work = *authed;
    } else if (!quesail::isFileDatabase(work.driver)) {
        quesail::useSessionCredentialsOnly(work);
        if (quesail::hasRememberedSecrets(work) && !work.secretsLoaded)
            quesail::loadConnectionSecrets(work);
    }

    cancelLoad();
    const quint64 seq = requestSeq_;
    cancel_ = quesail::cancellation();
    const quesail::Cancellation cancel = cancel_;
    const QString dbScope = currentDatabase();
    const QString schemaScope = initialSchema_;
    const QString storePath = storePath_;
    setBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在统计数据库服务器空间占用")));

    auto outcome = std::make_shared<quesail::DatabaseStorageSnapshot>();
    QPointer<DatabaseStoragePane> self(this);
    auto *thread = quesail::ui::createGuardedThread(
        "db_storage_usage",
        [work, dbScope, schemaScope, storePath, cancel, outcome] {
            *outcome = quesail::collectDatabaseStorageUsage(work, dbScope, schemaScope, false, cancel);
            if (outcome->error.isEmpty() && !outcome->cancelled)
                quesail::recordStorageUsageSnapshot(storePath, *outcome);
        });
    workerThread_ = thread;
    connect(thread, &QThread::finished, this, [self, seq, outcome] {
        if (!self || self->requestSeq_ != seq)
            return;
        self->setBusy(false);
        if (outcome->cancelled)
            return;
        self->applySnapshot(*outcome);
        if (self->onSnapshot_ && outcome->error.isEmpty())
            self->onSnapshot_(*outcome);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DatabaseStoragePane::populateDatabases(const QVector<quesail::StorageUsageItem> &dbs,
                                            const QString &selectedDb) {
    if (dbs.isEmpty())
        return;
    const QSignalBlocker blocker(databaseSelect_);
    databaseSelect_->clear();
    databaseSelect_->addItem(quesail::trText(QStringLiteral("全部数据库")), QString{});
    for (int i = 0; i < int(dbs.size()); ++i) {
        const auto &d = dbs.at(i);
        if (d.kind == quesail::StorageBreakdownKind::Database && !d.name.isEmpty())
            databaseSelect_->addItem(d.name, d.name);
    }
    const int idx = databaseSelect_->findData(selectedDb);
    databaseSelect_->setCurrentIndex(idx >= 0 ? idx : 0);
}

void DatabaseStoragePane::applySnapshot(const quesail::DatabaseStorageSnapshot &snap) {
    lastSnapshot_ = snap;
    const quesail::StorageAlertPolicy policy = getPolicy_ ? getPolicy_() : quesail::StorageAlertPolicy{};
    lastEval_ = quesail::evaluateStorageAlert(snap, policy);

    if (!snap.error.isEmpty()) {
        statusLabel_->setText(quesail::trText(QStringLiteral("空间统计失败：%1")).arg(snap.error));
        alertBanner_->hide();
        return;
    }

    if (snap.databaseScope.isEmpty())
        populateDatabases(snap.databases, snap.databaseScope);

    kpiTotal_->setText(quesail::formatUsageBytes(snap.totalBytes));
    if (snap.previousCapturedAtMs > 0) {
        const QString sign = snap.deltaBytes >= 0 ? QStringLiteral("+") : QString{};
        kpiDelta_->setText(quesail::trText(QStringLiteral("较上次 %1%2 (%3%4%)"))
                               .arg(sign, quesail::formatUsageBytes(snap.deltaBytes),
                                    sign, QString::number(snap.deltaPercent, 'f', 1)));
    } else {
        kpiDelta_->setText(quesail::trText(QStringLiteral("首次快照已记录")));
    }
    if (snap.memoryUsedBytes >= 0) {
        kpiMemory_->setText(quesail::formatUsageBytes(snap.memoryUsedBytes));
        QString memSub;
        if (snap.memoryLimitBytes > 0) {
            memSub = quesail::trText(QStringLiteral("上限 %1")).arg(quesail::formatUsageBytes(snap.memoryLimitBytes));
            if (snap.memoryUsagePercent >= 0.0)
                memSub += QStringLiteral(" · %1%").arg(QString::number(snap.memoryUsagePercent, 'f', 1));
        } else if (!snap.memoryLabel.isEmpty()) {
            memSub = snap.memoryLabel;
        }
        kpiMemorySub_->setText(memSub);
    } else {
        kpiMemory_->setText(QStringLiteral("-"));
        kpiMemorySub_->setText(quesail::trText(QStringLiteral("暂无内存指标")));
    }
    kpiDataIndex_->setText(QStringLiteral("%1 / %2")
                               .arg(quesail::formatUsageBytes(snap.dataBytes),
                                    quesail::formatUsageBytes(snap.indexBytes)));
    kpiWaterSub_->setText(snap.maxUsagePercent >= 0.0
                              ? quesail::trText(QStringLiteral("最高水位 %1% (%2)"))
                                    .arg(QString::number(snap.maxUsagePercent, 'f', 1), snap.maxUsageLabel)
                              : (snap.logBytes > 0
                                     ? quesail::trText(QStringLiteral("日志 %1")).arg(quesail::formatUsageBytes(snap.logBytes))
                                     : QString{}));
    kpiTop_->setText(lastEval_.topItemName.isEmpty()
                         ? QStringLiteral("-")
                         : QStringLiteral("%1 (%2)").arg(lastEval_.topItemName, quesail::formatUsageBytes(lastEval_.topItemBytes)));

    // Segmented breakdown bar
    QVector<BreakdownBar::Segment> segs;
    const qint64 barTotal = qMax<qint64>(snap.totalBytes, snap.dataBytes + snap.indexBytes + snap.logBytes);
    if (snap.dataBytes > 0 || snap.indexBytes > 0 || snap.logBytes > 0) {
        if (snap.dataBytes > 0) segs.append({quesail::trText(QStringLiteral("数据")), snap.dataBytes, 0});
        if (snap.indexBytes > 0) segs.append({quesail::trText(QStringLiteral("索引")), snap.indexBytes, 1});
        if (snap.logBytes > 0) segs.append({quesail::trText(QStringLiteral("日志")), snap.logBytes, 2});
        const qint64 other = qMax<qint64>(0, barTotal - snap.dataBytes - snap.indexBytes - snap.logBytes);
        if (other > 0) segs.append({quesail::trText(QStringLiteral("其他")), other, 4});
    } else {
        for (int i = 0; i < int(snap.databases.size()) && i < 4; ++i)
            segs.append({snap.databases.at(i).name, snap.databases.at(i).totalBytes, i});
    }
    breakdownBar_->setSegments(barTotal, std::move(segs));

    if (lastEval_.severity != quesail::StorageAlertSeverity::Normal) {
        alertBannerText_->setText(lastEval_.headline + QStringLiteral(" — ") + lastEval_.detail);
        alertBanner_->setProperty("severity",
                                  lastEval_.severity == quesail::StorageAlertSeverity::Critical
                                      ? QStringLiteral("critical")
                                      : QStringLiteral("warning"));
        alertBanner_->show();
    } else {
        alertBanner_->hide();
    }
    refreshThemeStyles();

    // Populate Database / Schema tree
    dbTree_->setSortingEnabled(false);
    dbTree_->clear();
    for (int i = 0; i < int(snap.databases.size()); ++i) {
        const auto &d = snap.databases.at(i);
        auto *item = new NumericTreeItem(dbTree_);
        item->setData(0, Qt::UserRole, d.kind == quesail::StorageBreakdownKind::Database ? d.name : QString{});
        item->setText(0, d.name);
        item->setText(1, quesail::formatUsageBytes(d.totalBytes));
        setSortNum(item, 1, double(d.totalBytes));
        item->setText(2, d.dataBytes > 0 ? quesail::formatUsageBytes(d.dataBytes) : QStringLiteral("-"));
        setSortNum(item, 2, double(d.dataBytes));
        item->setText(3, d.indexBytes > 0 ? quesail::formatUsageBytes(d.indexBytes) : QStringLiteral("-"));
        setSortNum(item, 3, double(d.indexBytes));
        item->setText(4, d.freeBytes > 0 ? quesail::formatUsageBytes(d.freeBytes) : QStringLiteral("-"));
        setSortNum(item, 4, double(d.freeBytes));
        item->setText(5, d.detail);
    }
    dbTree_->setSortingEnabled(true);

    // Populate Top Tables tree
    tableTree_->setSortingEnabled(false);
    tableTree_->clear();
    for (int i = 0; i < int(snap.tables.size()); ++i) {
        const auto &t = snap.tables.at(i);
        auto *item = new NumericTreeItem(tableTree_);
        item->setData(0, Qt::UserRole, i);
        const QString display = t.schema.isEmpty() ? (t.database.isEmpty() ? t.name : t.database + QLatin1Char('.') + t.name)
                                                   : (t.schema + QLatin1Char('.') + t.name);
        item->setText(0, display);
        item->setText(1, quesail::formatUsageBytes(t.totalBytes));
        setSortNum(item, 1, double(t.totalBytes));
        item->setText(2, quesail::formatUsageBytes(t.dataBytes));
        setSortNum(item, 2, double(t.dataBytes));
        item->setText(3, quesail::formatUsageBytes(t.indexBytes));
        setSortNum(item, 3, double(t.indexBytes));
        item->setText(4, t.freeBytes > 0 ? quesail::formatUsageBytes(t.freeBytes) : QStringLiteral("-"));
        setSortNum(item, 4, double(t.freeBytes));
        item->setText(5, t.estimatedRows >= 0 ? QString::number(qlonglong(t.estimatedRows)) : QStringLiteral("-"));
        setSortNum(item, 5, double(t.estimatedRows));
        const double pct = snap.totalBytes > 0 ? double(t.totalBytes) * 100.0 / double(snap.totalBytes) : 0.0;
        item->setText(6, QString::number(pct, 'f', 1) + QLatin1Char('%'));
        setSortNum(item, 6, pct);
    }
    tableTree_->setSortingEnabled(true);
    filterTables();

    // Populate Tablespaces tree
    tablespaceTree_->setSortingEnabled(false);
    tablespaceTree_->clear();
    for (int i = 0; i < int(snap.tablespaces.size()); ++i) {
        const auto &ts = snap.tablespaces.at(i);
        auto *item = new NumericTreeItem(tablespaceTree_);
        item->setText(0, ts.name);
        item->setText(1, quesail::formatUsageBytes(ts.totalBytes));
        setSortNum(item, 1, double(ts.totalBytes));
        item->setText(2, ts.limitBytes > 0 ? quesail::formatUsageBytes(ts.limitBytes) : quesail::trText(QStringLiteral("无上限/未知")));
        setSortNum(item, 2, double(ts.limitBytes));
        item->setText(3, ts.usagePercent >= 0.0 ? QString::number(ts.usagePercent, 'f', 1) + QLatin1Char('%') : QStringLiteral("-"));
        setSortNum(item, 3, ts.usagePercent);
        item->setText(4, ts.detail);
    }
    tablespaceTree_->setSortingEnabled(true);

    // Populate Logs tree
    logTree_->setSortingEnabled(false);
    logTree_->clear();
    for (int i = 0; i < int(snap.logs.size()); ++i) {
        const auto &lg = snap.logs.at(i);
        auto *item = new NumericTreeItem(logTree_);
        item->setText(0, lg.name);
        item->setText(1, quesail::formatUsageBytes(lg.totalBytes));
        setSortNum(item, 1, double(lg.totalBytes));
        item->setText(2, lg.detail);
    }
    logTree_->setSortingEnabled(true);

    // Populate Memory tree
    memoryTree_->setSortingEnabled(false);
    memoryTree_->clear();
    for (int i = 0; i < int(snap.memoryItems.size()); ++i) {
        const auto &m = snap.memoryItems.at(i);
        auto *item = new NumericTreeItem(memoryTree_);
        item->setText(0, m.name);
        item->setText(1, quesail::formatUsageBytes(m.totalBytes));
        setSortNum(item, 1, double(m.totalBytes));
        item->setText(2, m.limitBytes > 0 ? quesail::formatUsageBytes(m.limitBytes) : QStringLiteral("-"));
        setSortNum(item, 2, double(m.limitBytes));
        item->setText(3, m.usagePercent >= 0.0 ? QString::number(m.usagePercent, 'f', 1) + QLatin1Char('%') : QStringLiteral("-"));
        setSortNum(item, 3, m.usagePercent);
        item->setText(4, m.detail);
    }
    memoryTree_->setSortingEnabled(true);

    const QString timeText = QDateTime::fromMSecsSinceEpoch(snap.capturedAtMs).toString(QStringLiteral("HH:mm:ss"));
    QString status = quesail::trText(QStringLiteral("统计完成（%1）· 库/Schema %2 · 表 %3 · 表空间 %4 · 日志 %5 · 内存项 %6"))
                         .arg(timeText)
                         .arg(int(snap.databases.size()))
                         .arg(int(snap.tables.size()))
                         .arg(int(snap.tablespaces.size()))
                         .arg(int(snap.logs.size()))
                         .arg(int(snap.memoryItems.size()));
    if (!snap.warnings.isEmpty())
        status += QStringLiteral(" · ") + snap.warnings.join(QStringLiteral("；"));
    statusLabel_->setText(status);
}

void DatabaseStoragePane::filterTables() {
    const QString f = tableFilter_->text().trimmed();
    for (int i = 0; i < tableTree_->topLevelItemCount(); ++i) {
        auto *item = tableTree_->topLevelItem(i);
        item->setHidden(!f.isEmpty() && !item->text(0).contains(f, Qt::CaseInsensitive));
    }
}

void DatabaseStoragePane::openAlertPolicyDialog() {
    quesail::StorageAlertPolicy policy = getPolicy_ ? getPolicy_() : quesail::StorageAlertPolicy{};
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("磁盘与内存预警设置")));
    dialog.resize(460, 440);
    auto *form = new QFormLayout(&dialog);

    auto *enabled = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用数据库空间预警")), &dialog);
    enabled->setChecked(policy.enabled);
    auto *autoProbe = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("打开连接后自动轻探测一次（延迟 12 秒）")), &dialog);
    autoProbe->setChecked(policy.autoProbeOnConnect);
    auto *probeProd = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("允许对生产环境连接自动探测")), &dialog);
    probeProd->setChecked(policy.probeProductionConnections);

    auto *periodic = new quesail::ui::Select(&dialog);
    periodic->addItem(quesail::trText(QStringLiteral("关闭（推荐）")), 0);
    periodic->addItem(quesail::trText(QStringLiteral("每 30 分钟")), 30);
    periodic->addItem(quesail::trText(QStringLiteral("每 60 分钟")), 60);
    periodic->addItem(quesail::trText(QStringLiteral("每 120 分钟")), 120);
    const int pIdx = periodic->findData(policy.periodicProbeMinutes);
    periodic->setCurrentIndex(pIdx >= 0 ? pIdx : 0);

    auto *warnGiB = new quesail::ui::NumberInput(&dialog);
    warnGiB->setRange(1, 102400);
    warnGiB->setValue(int(policy.warnTotalGiB));
    warnGiB->setSuffix(QStringLiteral(" GB"));
    auto *critGiB = new quesail::ui::NumberInput(&dialog);
    critGiB->setRange(1, 204800);
    critGiB->setValue(int(policy.criticalTotalGiB));
    critGiB->setSuffix(QStringLiteral(" GB"));

    auto *warnPct = new quesail::ui::NumberInput(&dialog);
    warnPct->setRange(10, 99);
    warnPct->setValue(policy.warnUsagePercent);
    warnPct->setSuffix(QStringLiteral(" %"));
    auto *critPct = new quesail::ui::NumberInput(&dialog);
    critPct->setRange(10, 100);
    critPct->setValue(policy.criticalUsagePercent);
    critPct->setSuffix(QStringLiteral(" %"));

    auto *warnMemPct = new quesail::ui::NumberInput(&dialog);
    warnMemPct->setRange(10, 99);
    warnMemPct->setValue(policy.warnMemoryPercent);
    warnMemPct->setSuffix(QStringLiteral(" %"));
    auto *critMemPct = new quesail::ui::NumberInput(&dialog);
    critMemPct->setRange(10, 100);
    critMemPct->setValue(policy.criticalMemoryPercent);
    critMemPct->setSuffix(QStringLiteral(" %"));

    auto *spikeGiB = new quesail::ui::NumberInput(&dialog);
    spikeGiB->setRange(1, 10240);
    spikeGiB->setValue(int(policy.spikeDeltaGiB));
    spikeGiB->setSuffix(QStringLiteral(" GB"));
    auto *spikePct = new quesail::ui::NumberInput(&dialog);
    spikePct->setRange(5, 1000);
    spikePct->setValue(policy.spikeDeltaPercent);
    spikePct->setSuffix(QStringLiteral(" %"));

    auto *cooldown = new quesail::ui::NumberInput(&dialog);
    cooldown->setRange(1, 168);
    cooldown->setValue(policy.cooldownHours);
    cooldown->setSuffix(quesail::trText(QStringLiteral(" 小时")));

    form->addRow(enabled);
    form->addRow(autoProbe);
    form->addRow(probeProd);
    form->addRow(quesail::trText(QStringLiteral("定时巡检（仅在线连接）")), periodic);
    form->addRow(quesail::trText(QStringLiteral("总占用警告阈值")), warnGiB);
    form->addRow(quesail::trText(QStringLiteral("总占用严重阈值")), critGiB);
    form->addRow(quesail::trText(QStringLiteral("水位使用率警告")), warnPct);
    form->addRow(quesail::trText(QStringLiteral("水位使用率严重")), critPct);
    form->addRow(quesail::trText(QStringLiteral("内存使用率警告")), warnMemPct);
    form->addRow(quesail::trText(QStringLiteral("内存使用率严重")), critMemPct);
    form->addRow(quesail::trText(QStringLiteral("激增提醒最小增量")), spikeGiB);
    form->addRow(quesail::trText(QStringLiteral("激增提醒最小涨幅")), spikePct);
    form->addRow(quesail::trText(QStringLiteral("同级提醒冷却时间")), cooldown);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;

    policy.enabled = enabled->isChecked();
    policy.autoProbeOnConnect = autoProbe->isChecked();
    policy.probeProductionConnections = probeProd->isChecked();
    policy.periodicProbeMinutes = periodic->currentData().toInt();
    policy.warnTotalGiB = warnGiB->value();
    policy.criticalTotalGiB = qMax<qint64>(policy.warnTotalGiB, critGiB->value());
    policy.warnUsagePercent = warnPct->value();
    policy.criticalUsagePercent = qMax(policy.warnUsagePercent, critPct->value());
    policy.warnMemoryPercent = warnMemPct->value();
    policy.criticalMemoryPercent = qMax(policy.warnMemoryPercent, critMemPct->value());
    policy.spikeDeltaGiB = spikeGiB->value();
    policy.spikeDeltaPercent = spikePct->value();
    policy.cooldownHours = cooldown->value();
    if (savePolicy_)
        savePolicy_(policy);
    if (!lastSnapshot_.profileId.isEmpty() && lastSnapshot_.error.isEmpty())
        applySnapshot(lastSnapshot_);
}

void DatabaseStoragePane::copyMarkdownReport() {
    if (lastSnapshot_.profileId.isEmpty())
        return;
    QApplication::clipboard()->setText(quesail::formatStorageReportMarkdown(lastSnapshot_, lastEval_));
    statusLabel_->setText(quesail::trText(QStringLiteral("已复制空间占用 Markdown 报告")));
}

void DatabaseStoragePane::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    const bool critical = alertBanner_->property("severity").toString() == QLatin1String("critical");
    const QString bg = critical ? c.badgeProdBg : c.accentSoft;
    const QString fg = critical ? c.danger : c.warning;
    alertBanner_->setStyleSheet(QStringLiteral(
        "QFrame#storageAlertBanner { background:%1; border:1px solid %2; border-radius:4px; }"
        "QFrame#storageAlertBanner QLabel { color:%2; font-weight:600; }")
        .arg(bg, fg));
    breakdownBar_->update();
}

} // namespace quesail::ui
