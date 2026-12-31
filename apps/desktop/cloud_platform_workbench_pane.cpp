// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cloud_platform_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QDialogButtonBox>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonParseError>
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

constexpr int kRoleId = Qt::UserRole + 1;
constexpr int kRoleRawJson = Qt::UserRole + 2;
constexpr int kRoleHost = Qt::UserRole + 3;
constexpr int kMaxDisplayRows = 1000;

QFont monospaceFont(const QFont &base) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    QFont mono = fdb.systemFont(QFontDatabase::FixedFont);
#endif
    mono.setStyleHint(QFont::Monospace);
    const qreal pts = base.pointSizeF();
    if (pts > 0.0)
        mono.setPointSizeF(pts);
    return adjustedFont(mono, 0.0, 9.5);
}

void configureTable(QTableWidget *table) {
    table->setProperty("i18nSkip", true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
}

QString formatJsonPrettyIfPossible(const QString &raw) {
    const QByteArray bytes = raw.toUtf8();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &pe);
    if (pe.error == QJsonParseError::NoError && !doc.isNull()) {
        return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    }
    return raw;
}

} // namespace

CloudPlatformWorkbenchPane::CloudPlatformWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                       QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
    updateActionStates();
}

CloudPlatformWorkbenchPane::~CloudPlatformWorkbenchPane() = default;

QString CloudPlatformWorkbenchPane::engineDisplayName() const {
    static constexpr struct { quesail::DatabaseKind driver; const char *name; } kNames[] = {
        {quesail::DatabaseKind::Supabase, "Supabase"},
        {quesail::DatabaseKind::Neon, "Neon"},
        {quesail::DatabaseKind::PocketBase, "PocketBase"},
    };
    for (const auto &entry : kNames) {
        if (entry.driver == profile_.driver)
            return QString::fromLatin1(entry.name);
    }
    return quesail::databaseKindName(profile_.driver);
}

void CloudPlatformWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        applyThemeStyles();
    }
}

void CloudPlatformWorkbenchPane::setupUi() {
    const bool isSb = profile_.driver == quesail::DatabaseKind::Supabase;
    const bool isNeon = profile_.driver == quesail::DatabaseKind::Neon;
    const bool isPb = profile_.driver == quesail::DatabaseKind::PocketBase;

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(6);

    engineBadge_ = new QLabel(engineDisplayName(), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString baseText = quesail::buildCloudPlatformBaseUrl(profile_);
    hostLabel_ = new QLabel(baseText.isEmpty() ? QStringLiteral("-") : baseText, this);
    hostLabel_->setProperty("i18nSkip", true);
    hostLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    hostLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    hostLabel_->setMaximumWidth(260);
    topBar->addWidget(hostLabel_);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("cpRefreshBtn"),
                             QuickActionIcon::Refresh,
                             this);
    topBar->addWidget(refreshBtn_);

    healthBtn_ = new Button(quesail::trText(QStringLiteral("健康检查")),
                            QStringLiteral("cpHealthBtn"),
                            QuickActionIcon::Check,
                            this);
    topBar->addWidget(healthBtn_);
    if (!isPb)
        healthBtn_->setVisible(false);

    prevPageBtn_ = new Button(quesail::trText(QStringLiteral("上一页")),
                              QStringLiteral("cpPrevPageBtn"),
                              QuickActionIcon::Previous,
                              this);
    topBar->addWidget(prevPageBtn_);
    if (isNeon)
        prevPageBtn_->setVisible(false);

    nextPageBtn_ = new Button(quesail::trText(QStringLiteral("下一页")),
                              QStringLiteral("cpNextPageBtn"),
                              QuickActionIcon::Next,
                              this);
    topBar->addWidget(nextPageBtn_);
    if (isNeon)
        nextPageBtn_->setVisible(false);

    startEndpointBtn_ = new Button(quesail::trText(QStringLiteral("启动 Endpoint")),
                                   QStringLiteral("cpStartEndpointBtn"),
                                   QuickActionIcon::Run,
                                   this);
    topBar->addWidget(startEndpointBtn_);
    if (!isNeon)
        startEndpointBtn_->setVisible(false);

    suspendEndpointBtn_ = new Button(quesail::trText(QStringLiteral("挂起 Endpoint")),
                                     QStringLiteral("cpSuspendEndpointBtn"),
                                     QuickActionIcon::Pause,
                                     this);
    topBar->addWidget(suspendEndpointBtn_);
    if (!isNeon)
        suspendEndpointBtn_->setVisible(false);

    createRecordBtn_ = new Button(quesail::trText(QStringLiteral("新增记录")),
                                  QStringLiteral("cpCreateRecordBtn"),
                                  QuickActionIcon::Add,
                                  this);
    topBar->addWidget(createRecordBtn_);
    if (!isPb)
        createRecordBtn_->setVisible(false);

    deleteRecordBtn_ = new Button(quesail::trText(QStringLiteral("删除记录")),
                                  QStringLiteral("cpDeleteRecordBtn"),
                                  QuickActionIcon::Remove,
                                  this);
    topBar->addWidget(deleteRecordBtn_);
    if (!isPb)
        deleteRecordBtn_->setVisible(false);

    draftPgBtn_ = new Button(quesail::trText(QStringLiteral("创建 PG 连接草稿")),
                             QStringLiteral("cpDraftPgBtn"),
                             QuickActionIcon::ConnectionLink,
                             this);
    topBar->addWidget(draftPgBtn_);
    if (!isSb && !isNeon)
        draftPgBtn_->setVisible(false);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Main horizontal splitter
    mainSplitter_ = new QSplitter(Qt::Horizontal, this);
    mainSplitter_->setChildrenCollapsible(false);

    // Left panel: Resource browser (Tables / Projects / Collections)
    auto *leftPane = new QWidget(mainSplitter_);
    auto *leftLayout = new QVBoxLayout(leftPane);
    leftLayout->setContentsMargins(0, 0, 4, 0);
    leftLayout->setSpacing(6);

    resourceSearchInput_ = new TextInput(leftPane);
    resourceSearchInput_->setObjectName(QStringLiteral("cpResourceSearchInput"));
    resourceSearchInput_->setClearButtonEnabled(true);
    if (isNeon) {
        resourceSearchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索项目")));
    } else if (isPb) {
        resourceSearchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索 Collection")));
    } else {
        resourceSearchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索数据表")));
    }
    leftLayout->addWidget(resourceSearchInput_);

    resourceTable_ = new QTableWidget(0, 2, leftPane);
    resourceTable_->setObjectName(QStringLiteral("cpResourceTable"));
    configureTable(resourceTable_);
    if (isNeon) {
        resourceTable_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("项目名")),
            quesail::trText(QStringLiteral("区域 / PG"))
        });
    } else if (isPb) {
        resourceTable_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("Collection")),
            quesail::trText(QStringLiteral("类型"))
        });
    } else {
        resourceTable_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("表名")),
            quesail::trText(QStringLiteral("字段数"))
        });
    }
    resourceTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    resourceTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    leftLayout->addWidget(resourceTable_, 1);

    leftPane->setMinimumWidth(220);
    mainSplitter_->addWidget(leftPane);

    // Right panel: Filter + Tabs + JSON detail view
    auto *rightPane = new QWidget(mainSplitter_);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(4, 0, 0, 0);
    rightLayout->setSpacing(6);

    auto *filterBar = new QHBoxLayout();
    filterBar->setSpacing(6);
    filterInput_ = new TextInput(rightPane);
    filterInput_->setObjectName(QStringLiteral("cpFilterInput"));
    filterInput_->setClearButtonEnabled(true);
    if (isPb) {
        filterInput_->setPlaceholderText(
            quesail::trText(QStringLiteral("PocketBase 过滤表达式（如 status='active'），回车查询")));
    } else if (isNeon) {
        filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选当前项目 Endpoint")));
    } else {
        filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选当前页记录")));
    }
    filterBar->addWidget(filterInput_, 1);

    applyFilterBtn_ = new Button(quesail::trText(QStringLiteral("查询")),
                                 QStringLiteral("cpApplyFilterBtn"),
                                 QuickActionIcon::Filter,
                                 rightPane);
    filterBar->addWidget(applyFilterBtn_);
    if (!isPb)
        applyFilterBtn_->setVisible(false);
    rightLayout->addLayout(filterBar);

    rightSplitter_ = new QSplitter(Qt::Vertical, rightPane);
    rightSplitter_->setChildrenCollapsible(false);

    rightTabs_ = new QTabWidget(rightSplitter_);
    recordsTable_ = new QTableWidget(0, 0, rightTabs_);
    recordsTable_->setObjectName(QStringLiteral("cpRecordsTable"));
    configureTable(recordsTable_);

    if (isNeon) {
        recordsTable_->setColumnCount(5);
        recordsTable_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("Endpoint ID")),
            quesail::trText(QStringLiteral("主机")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("状态")),
            quesail::trText(QStringLiteral("CU 范围"))
        });
        recordsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        rightTabs_->addTab(recordsTable_, quesail::trText(QStringLiteral("Endpoints")));

        auxTableA_ = new QTableWidget(0, 4, rightTabs_);
        auxTableA_->setObjectName(QStringLiteral("cpBranchesTable"));
        configureTable(auxTableA_);
        auxTableA_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("分支名")),
            quesail::trText(QStringLiteral("分支 ID")),
            quesail::trText(QStringLiteral("主分支")),
            quesail::trText(QStringLiteral("状态"))
        });
        auxTableA_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        rightTabs_->addTab(auxTableA_, quesail::trText(QStringLiteral("分支")));
    } else if (isSb) {
        rightTabs_->addTab(recordsTable_, quesail::trText(QStringLiteral("记录")));

        auxTableA_ = new QTableWidget(0, 4, rightTabs_);
        auxTableA_->setObjectName(QStringLiteral("cpBucketsTable"));
        configureTable(auxTableA_);
        auxTableA_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("Bucket ID")),
            quesail::trText(QStringLiteral("名称")),
            quesail::trText(QStringLiteral("公开")),
            quesail::trText(QStringLiteral("创建时间"))
        });
        auxTableA_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        rightTabs_->addTab(auxTableA_, quesail::trText(QStringLiteral("Storage Buckets")));

        auxTableB_ = new QTableWidget(0, 4, rightTabs_);
        auxTableB_->setObjectName(QStringLiteral("cpUsersTable"));
        configureTable(auxTableB_);
        auxTableB_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("用户 ID")),
            quesail::trText(QStringLiteral("邮箱")),
            quesail::trText(QStringLiteral("角色")),
            quesail::trText(QStringLiteral("已验证"))
        });
        auxTableB_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        rightTabs_->addTab(auxTableB_, quesail::trText(QStringLiteral("Auth 用户")));
    } else {
        rightTabs_->addTab(recordsTable_, quesail::trText(QStringLiteral("记录")));
    }

    rightSplitter_->addWidget(rightTabs_);

    detailJsonEdit_ = new QPlainTextEdit(rightSplitter_);
    detailJsonEdit_->setObjectName(QStringLiteral("cpDetailJsonEdit"));
    detailJsonEdit_->setProperty("i18nSkip", true);
    detailJsonEdit_->setReadOnly(true);
    detailJsonEdit_->setFont(monospaceFont(font()));
    detailJsonEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中条目查看 JSON 详情")));
    rightSplitter_->addWidget(detailJsonEdit_);

    rightSplitter_->setStretchFactor(0, 4);
    rightSplitter_->setStretchFactor(1, 2);
    rightSplitter_->setSizes(QList<int>{400, 160});

    rightLayout->addWidget(rightSplitter_, 1);
    mainSplitter_->addWidget(rightPane);
    mainSplitter_->setStretchFactor(0, 0);
    mainSplitter_->setStretchFactor(1, 1);
    mainSplitter_->setSizes(QList<int>{260, 740});

    root->addWidget(mainSplitter_, 1);

    // Connections
    connect(refreshBtn_, &QToolButton::clicked, this, [this]() { refreshAll(); });
    connect(healthBtn_, &QToolButton::clicked, this, [this]() { checkPocketBaseHealthAsync(); });
    connect(prevPageBtn_, &QToolButton::clicked, this, [this]() { loadPrevPage(); });
    connect(nextPageBtn_, &QToolButton::clicked, this, [this]() { loadNextPage(); });
    connect(startEndpointBtn_, &QToolButton::clicked, this, [this]() { runNeonEndpointAction(true); });
    connect(suspendEndpointBtn_, &QToolButton::clicked, this, [this]() { runNeonEndpointAction(false); });
    connect(createRecordBtn_, &QToolButton::clicked, this, [this]() { createPocketBaseRecordInteractive(); });
    connect(deleteRecordBtn_, &QToolButton::clicked, this, [this]() { deleteSelectedPocketBaseRecord(); });
    connect(draftPgBtn_, &QToolButton::clicked, this, [this]() { requestPgDraft(); });

    connect(resourceSearchInput_, &QLineEdit::textChanged, this, [this]() { populateResourceTable(); });
    connect(resourceTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        onResourceSelectionChanged();
    });
    connect(filterInput_, &QLineEdit::textChanged, this, [this]() {
        if (profile_.driver != quesail::DatabaseKind::PocketBase)
            onFilterChanged();
    });
    connect(filterInput_, &QLineEdit::returnPressed, this, [this]() {
        if (profile_.driver == quesail::DatabaseKind::PocketBase && !activeResourceId_.isEmpty()) {
            loadPocketBaseRecords(activeResourceId_, 1);
        } else {
            onFilterChanged();
        }
    });
    connect(applyFilterBtn_, &QToolButton::clicked, this, [this]() {
        if (!activeResourceId_.isEmpty())
            loadPocketBaseRecords(activeResourceId_, 1);
    });

    connect(recordsTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateDetailFromSelection();
        updateActionStates();
    });
    if (auxTableA_) {
        connect(auxTableA_, &QTableWidget::itemSelectionChanged, this, [this]() {
            updateDetailFromSelection();
        });
    }
    if (auxTableB_) {
        connect(auxTableB_, &QTableWidget::itemSelectionChanged, this, [this]() {
            updateDetailFromSelection();
        });
    }
    connect(rightTabs_, &QTabWidget::currentChanged, this, [this]() {
        updateDetailFromSelection();
        updateActionStates();
    });
}

void CloudPlatformWorkbenchPane::applyThemeStyles() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (hostLabel_) {
        QPalette pal = hostLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        hostLabel_->setPalette(pal);
    }
    if (detailJsonEdit_) {
        QPalette pal = detailJsonEdit_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        pal.setColor(QPalette::Highlight, QColor(ed.selectionBg));
        pal.setColor(QPalette::HighlightedText, QColor(ed.selectionFg));
        detailJsonEdit_->setPalette(pal);
        detailJsonEdit_->setFont(monospaceFont(font()));
    }
}

void CloudPlatformWorkbenchPane::setStatus(const QString &text, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(text);
    setStatusLabelTone(statusLabel_, tone);
}

void CloudPlatformWorkbenchPane::updateActionStates() {
    const bool isSb = profile_.driver == quesail::DatabaseKind::Supabase;
    const bool isNeon = profile_.driver == quesail::DatabaseKind::Neon;
    const bool isPb = profile_.driver == quesail::DatabaseKind::PocketBase;

    if (refreshBtn_)
        refreshBtn_->setEnabled(!busy_);
    if (healthBtn_)
        healthBtn_->setEnabled(!busy_);

    if (prevPageBtn_) {
        const bool canPrev = isPb ? (currentPageNum_ > 1) : (currentOffset_ > 0);
        prevPageBtn_->setEnabled(!pageBusy_ && !activeResourceId_.isEmpty() && canPrev);
    }
    if (nextPageBtn_) {
        nextPageBtn_->setEnabled(!pageBusy_ && !activeResourceId_.isEmpty() && currentPage_.hasMore);
    }

    const bool hasEp = isNeon && !selectedNeonEndpointId().isEmpty();
    if (startEndpointBtn_)
        startEndpointBtn_->setEnabled(!busy_ && !pageBusy_ && hasEp);
    if (suspendEndpointBtn_)
        suspendEndpointBtn_->setEnabled(!busy_ && !pageBusy_ && hasEp);

    if (createRecordBtn_)
        createRecordBtn_->setEnabled(!pageBusy_ && !activeResourceId_.isEmpty());
    if (deleteRecordBtn_)
        deleteRecordBtn_->setEnabled(!pageBusy_ && !activeResourceId_.isEmpty() && !selectedRecordId().isEmpty());

    if (draftPgBtn_) {
        const bool canDraft = isSb || (isNeon && (!selectedNeonEndpointHost().isEmpty() || !neonEndpoints_.isEmpty()));
        draftPgBtn_->setEnabled(canDraft);
    }
}

QString CloudPlatformWorkbenchPane::selectedResourceId() const {
    if (!resourceTable_)
        return {};
    const int row = resourceTable_->currentRow();
    if (row < 0)
        return {};
    const QTableWidgetItem *item = resourceTable_->item(row, 0);
    return item ? item->data(kRoleId).toString() : QString();
}

QString CloudPlatformWorkbenchPane::selectedRecordId() const {
    if (!recordsTable_)
        return {};
    const int row = recordsTable_->currentRow();
    if (row < 0)
        return {};
    const QTableWidgetItem *first = recordsTable_->item(row, 0);
    if (!first)
        return {};
    const QString roleId = first->data(kRoleId).toString();
    if (!roleId.isEmpty())
        return roleId;
    for (int c = 0; c < recordsTable_->columnCount(); ++c) {
        const QTableWidgetItem *hdr = recordsTable_->horizontalHeaderItem(c);
        if (hdr && hdr->text() == QLatin1String("id")) {
            const QTableWidgetItem *cell = recordsTable_->item(row, c);
            return cell ? cell->text().trimmed() : QString();
        }
    }
    return {};
}

QString CloudPlatformWorkbenchPane::selectedNeonEndpointId() const {
    if (profile_.driver != quesail::DatabaseKind::Neon || !recordsTable_)
        return {};
    const int row = recordsTable_->currentRow();
    if (row < 0)
        return {};
    const QTableWidgetItem *item = recordsTable_->item(row, 0);
    return item ? item->data(kRoleId).toString() : QString();
}

QString CloudPlatformWorkbenchPane::selectedNeonEndpointHost() const {
    if (profile_.driver != quesail::DatabaseKind::Neon || !recordsTable_)
        return {};
    const int row = recordsTable_->currentRow();
    if (row < 0)
        return {};
    const QTableWidgetItem *item = recordsTable_->item(row, 0);
    return item ? item->data(kRoleHost).toString() : QString();
}

void CloudPlatformWorkbenchPane::refreshAll() {
    if (busy_)
        return;
    static constexpr struct {
        quesail::DatabaseKind driver;
        void (CloudPlatformWorkbenchPane::*refresh)();
    } kRefreshTable[] = {
        {quesail::DatabaseKind::Supabase, &CloudPlatformWorkbenchPane::refreshSupabase},
        {quesail::DatabaseKind::Neon, &CloudPlatformWorkbenchPane::refreshNeon},
        {quesail::DatabaseKind::PocketBase, &CloudPlatformWorkbenchPane::refreshPocketBase},
    };
    for (const auto &entry : kRefreshTable) {
        if (entry.driver == profile_.driver) {
            (this->*entry.refresh)();
            return;
        }
    }
    setStatus(quesail::trText(QStringLiteral("不支持的云平台连接类型")), QStringLiteral("error"));
}

void CloudPlatformWorkbenchPane::refreshSupabase() {
    busy_ = true;
    const quint64 gen = ++listGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Supabase 元数据")));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-sb", [self, profileCopy, gen]() {
        QString err;
        const auto tables = quesail::listSupabaseTables(profileCopy, &err);
        postToGui(self, [self, tables, err, gen]() {
            if (!self || gen != self->listGen_)
                return;
            self->busy_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载表列表失败：%1")).arg(err),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->sbTables_ = tables;
            self->populateResourceTable();
            self->setStatus(quesail::trText(QStringLiteral("已加载 %1 张数据表")).arg(int(tables.size())),
                            QStringLiteral("success"));
            self->updateActionStates();
            self->loadSupabaseAuxTabs();
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::loadSupabaseAuxTabs() {
    const quint64 gen = listGen_;
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-sb-aux", [self, profileCopy, gen]() {
        QString bucketErr, userErr;
        const auto buckets = quesail::listSupabaseBuckets(profileCopy, &bucketErr);
        const auto users = quesail::listSupabaseAuthUsers(profileCopy, &userErr);
        postToGui(self, [self, buckets, users, gen]() {
            if (!self || gen != self->listGen_)
                return;
            self->sbBuckets_ = buckets;
            self->sbUsers_ = users;
            self->populateSupabaseBuckets();
            self->populateSupabaseUsers();
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::refreshNeon() {
    busy_ = true;
    const quint64 gen = ++listGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 Neon 项目列表")));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-neon", [self, profileCopy, gen]() {
        QString err;
        const auto projects = quesail::listNeonProjects(profileCopy, &err);
        postToGui(self, [self, projects, err, gen]() {
            if (!self || gen != self->listGen_)
                return;
            self->busy_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载 Neon 项目失败：%1")).arg(err),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->neonProjects_ = projects;
            self->populateResourceTable();
            self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个项目")).arg(int(projects.size())),
                            QStringLiteral("success"));
            self->updateActionStates();
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::refreshPocketBase() {
    busy_ = true;
    const quint64 gen = ++listGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载 PocketBase Collections")));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-pb", [self, profileCopy, gen]() {
        QString err;
        const auto cols = quesail::listPocketBaseCollections(profileCopy, &err);
        postToGui(self, [self, cols, err, gen]() {
            if (!self || gen != self->listGen_)
                return;
            self->busy_ = false;
            if (!err.isEmpty()) {
                self->setStatus(quesail::trText(QStringLiteral("加载 Collections 失败：%1")).arg(err),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->pbCollections_ = cols;
            self->populateResourceTable();
            self->setStatus(
                quesail::trText(QStringLiteral("已加载 %1 个 Collections")).arg(int(cols.size())),
                QStringLiteral("success"));
            self->updateActionStates();
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::loadSupabaseTableRows(const QString &tableName, int offset) {
    if (tableName.isEmpty())
        return;
    pageBusy_ = true;
    const quint64 gen = ++detailGen_;
    currentOffset_ = qMax(0, offset);
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在读取表 %1")).arg(tableName));

    const quesail::ConnectionProfile profileCopy = profile_;
    const int reqOffset = currentOffset_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-sb-rows", [self, profileCopy, tableName, reqOffset, gen]() {
        const auto page = quesail::fetchSupabaseRows(
            profileCopy, tableName, quesail::kCloudPlatformDefaultPageSize, reqOffset);
        postToGui(self, [self, page, tableName, gen]() {
            if (!self || gen != self->detailGen_)
                return;
            self->pageBusy_ = false;
            if (!page.ok) {
                self->setStatus(quesail::trText(QStringLiteral("读取记录失败：%1")).arg(page.error),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->currentPage_ = page;
            self->populateRecordsPage(page);
            self->setStatus(quesail::trText(QStringLiteral("表 %1：第 %2 页，共 %3 行"))
                                .arg(tableName)
                                .arg(page.page)
                                .arg(int(page.rows.size())),
                            QStringLiteral("success"));
            self->updateActionStates();
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::loadNeonProjectDetails(const QString &projectId) {
    if (projectId.isEmpty())
        return;
    pageBusy_ = true;
    const quint64 gen = ++detailGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在加载项目 %1 的分支与 Endpoint")).arg(projectId));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-neon-detail", [self, profileCopy, projectId, gen]() {
        QString branchErr, epErr;
        const auto branches = quesail::listNeonBranches(profileCopy, projectId, &branchErr);
        const auto endpoints = quesail::listNeonEndpoints(profileCopy, projectId, &epErr);
        postToGui(self, [self, branches, endpoints, branchErr, epErr, projectId, gen]() {
            if (!self || gen != self->detailGen_)
                return;
            self->pageBusy_ = false;
            self->neonBranches_ = branches;
            self->neonEndpoints_ = endpoints;
            self->populateNeonBranches();
            self->populateNeonEndpoints();
            if (!epErr.isEmpty() || !branchErr.isEmpty()) {
                const QString msg = !epErr.isEmpty() ? epErr : branchErr;
                self->setStatus(quesail::trText(QStringLiteral("加载项目详情失败：%1")).arg(msg),
                                QStringLiteral("error"));
            } else {
                self->setStatus(quesail::trText(QStringLiteral("项目 %1：%2 个分支，%3 个 Endpoint"))
                                    .arg(projectId)
                                    .arg(int(branches.size()))
                                    .arg(int(endpoints.size())),
                                QStringLiteral("success"));
            }
            self->updateActionStates();
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::loadPocketBaseRecords(const QString &collectionName, int pageNum) {
    if (collectionName.isEmpty())
        return;
    pageBusy_ = true;
    const quint64 gen = ++detailGen_;
    currentPageNum_ = qMax(1, pageNum);
    const QString filter = filterInput_ ? filterInput_->text().trimmed() : QString();
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在读取 Collection %1")).arg(collectionName));

    const quesail::ConnectionProfile profileCopy = profile_;
    const int reqPage = currentPageNum_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "cloud-platform-pb-rows", [self, profileCopy, collectionName, reqPage, filter, gen]() {
            const auto page = quesail::listPocketBaseRecords(
                profileCopy, collectionName, reqPage, quesail::kCloudPlatformDefaultPageSize, filter);
            postToGui(self, [self, page, collectionName, gen]() {
                if (!self || gen != self->detailGen_)
                    return;
                self->pageBusy_ = false;
                if (!page.ok) {
                    self->setStatus(quesail::trText(QStringLiteral("读取记录失败：%1")).arg(page.error),
                                    QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                self->currentPage_ = page;
                self->populateRecordsPage(page);
                self->setStatus(
                    quesail::trText(QStringLiteral("Collection %1：第 %2/%3 页，当前 %4 行"))
                        .arg(collectionName)
                        .arg(page.page)
                        .arg(qMax(1, page.totalPages))
                        .arg(int(page.rows.size())),
                    QStringLiteral("success"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::checkPocketBaseHealthAsync() {
    setStatus(quesail::trText(QStringLiteral("正在执行健康检查")));
    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-pb-health", [self, profileCopy]() {
        const auto health = quesail::checkPocketBaseHealth(profileCopy);
        postToGui(self, [self, health]() {
            if (!self)
                return;
            if (!health.ok) {
                self->setStatus(
                    quesail::trText(QStringLiteral("健康检查失败：%1")).arg(health.error),
                    QStringLiteral("error"));
                return;
            }
            if (self->detailJsonEdit_) {
                self->detailJsonEdit_->setPlainText(health.rawJson);
            }
            self->setStatus(
                quesail::trText(QStringLiteral("健康状态正常：%1"))
                    .arg(health.message.isEmpty() ? QStringLiteral("OK") : health.message),
                QStringLiteral("success"));
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::runNeonEndpointAction(bool start) {
    const QString projectId = activeResourceId_;
    const QString endpointId = selectedNeonEndpointId();
    if (projectId.isEmpty() || endpointId.isEmpty())
        return;

    busy_ = true;
    updateActionStates();
    setStatus(start ? quesail::trText(QStringLiteral("正在启动 Endpoint %1")).arg(endpointId)
                    : quesail::trText(QStringLiteral("正在挂起 Endpoint %1")).arg(endpointId));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-neon-act", [self, profileCopy, projectId, endpointId, start]() {
        const auto res = start ? quesail::startNeonEndpoint(profileCopy, projectId, endpointId)
                               : quesail::suspendNeonEndpoint(profileCopy, projectId, endpointId);
        postToGui(self, [self, res, projectId]() {
            if (!self)
                return;
            self->busy_ = false;
            if (!res.ok) {
                self->setStatus(quesail::trText(QStringLiteral("操作失败：%1")).arg(res.error),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            if (self->detailJsonEdit_ && !res.responseJson.isEmpty()) {
                self->detailJsonEdit_->setPlainText(formatJsonPrettyIfPossible(res.responseJson));
            }
            self->setStatus(res.message, QStringLiteral("success"));
            self->loadNeonProjectDetails(projectId);
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::createPocketBaseRecordInteractive() {
    if (activeResourceId_.isEmpty())
        return;

    Dialog dlg(this);
    dlg.setWindowTitle(quesail::trText(QStringLiteral("新增记录：%1")).arg(activeResourceId_));
    auto *layout = new QVBoxLayout(&dlg);
    auto *hint = new QLabel(quesail::trText(QStringLiteral("请输入合法的 JSON 对象作为记录内容")), &dlg);
    layout->addWidget(hint);

    auto *editor = new MultiLineInput(&dlg);
    editor->setFont(monospaceFont(font()));
    editor->setPlainText(QStringLiteral("{\n  \n}"));
    editor->setMinimumHeight(180);
    layout->addWidget(editor, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("创建")));
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    layout->addWidget(buttons);

    if (dlg.exec() != QDialog::Accepted)
        return;

    const QByteArray payload = editor->toPlainText().toUtf8();
    const QString collectionName = activeResourceId_;
    const quesail::ConnectionProfile profileCopy = profile_;
    pageBusy_ = true;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在创建记录")));

    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-pb-create", [self, profileCopy, collectionName, payload]() {
        const auto res = quesail::createPocketBaseRecord(profileCopy, collectionName, payload);
        postToGui(self, [self, res, collectionName]() {
            if (!self)
                return;
            self->pageBusy_ = false;
            if (!res.ok) {
                self->setStatus(quesail::trText(QStringLiteral("创建记录失败：%1")).arg(res.error),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            if (self->detailJsonEdit_ && !res.responseJson.isEmpty()) {
                self->detailJsonEdit_->setPlainText(formatJsonPrettyIfPossible(res.responseJson));
            }
            self->setStatus(res.message, QStringLiteral("success"));
            self->loadPocketBaseRecords(collectionName, 1);
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::deleteSelectedPocketBaseRecord() {
    const QString collectionName = activeResourceId_;
    const QString recordId = selectedRecordId();
    if (collectionName.isEmpty() || recordId.isEmpty())
        return;

    const auto reply = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("删除记录")),
        quesail::trText(QStringLiteral("确定删除 Collection %1 中的记录 %2？"))
            .arg(collectionName, recordId),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes)
        return;

    const quesail::ConnectionProfile profileCopy = profile_;
    pageBusy_ = true;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在删除记录 %1")).arg(recordId));

    QPointer<CloudPlatformWorkbenchPane> self(this);
    QThread *worker = createGuardedThread("cloud-platform-pb-del", [self, profileCopy, collectionName, recordId]() {
        const auto res = quesail::deletePocketBaseRecord(profileCopy, collectionName, recordId);
        postToGui(self, [self, res, collectionName]() {
            if (!self)
                return;
            self->pageBusy_ = false;
            if (!res.ok) {
                self->setStatus(quesail::trText(QStringLiteral("删除记录失败：%1")).arg(res.error),
                                QStringLiteral("error"));
                self->updateActionStates();
                return;
            }
            self->setStatus(res.message, QStringLiteral("success"));
            self->loadPocketBaseRecords(collectionName, self->currentPageNum_);
        });
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudPlatformWorkbenchPane::loadNextPage() {
    if (activeResourceId_.isEmpty())
        return;
    if (profile_.driver == quesail::DatabaseKind::Supabase) {
        loadSupabaseTableRows(activeResourceId_, currentOffset_ + quesail::kCloudPlatformDefaultPageSize);
    } else if (profile_.driver == quesail::DatabaseKind::PocketBase) {
        loadPocketBaseRecords(activeResourceId_, currentPageNum_ + 1);
    }
}

void CloudPlatformWorkbenchPane::loadPrevPage() {
    if (activeResourceId_.isEmpty())
        return;
    if (profile_.driver == quesail::DatabaseKind::Supabase) {
        loadSupabaseTableRows(activeResourceId_,
                              qMax(0, currentOffset_ - quesail::kCloudPlatformDefaultPageSize));
    } else if (profile_.driver == quesail::DatabaseKind::PocketBase) {
        loadPocketBaseRecords(activeResourceId_, qMax(1, currentPageNum_ - 1));
    }
}

void CloudPlatformWorkbenchPane::requestPgDraft() {
    if (profile_.driver == quesail::DatabaseKind::Supabase) {
        emit createConnectionDraftRequested(quesail::buildSupabasePgDraft(profile_));
        setStatus(quesail::trText(QStringLiteral("已生成 Supabase PostgreSQL 连接草稿")),
                  QStringLiteral("success"));
        return;
    }
    if (profile_.driver == quesail::DatabaseKind::Neon) {
        QString epHost = selectedNeonEndpointHost();
        if (epHost.isEmpty() && !neonEndpoints_.isEmpty()) {
            epHost = neonEndpoints_.first().host;
        }
        if (epHost.isEmpty()) {
            setStatus(quesail::trText(QStringLiteral("请先选择一个包含 Endpoint 主机的 Neon 项目")),
                      QStringLiteral("warning"));
            return;
        }
        emit createConnectionDraftRequested(quesail::buildNeonPgDraft(profile_, epHost));
        setStatus(quesail::trText(QStringLiteral("已生成 Neon PostgreSQL 连接草稿")),
                  QStringLiteral("success"));
    }
}

void CloudPlatformWorkbenchPane::populateResourceTable() {
    if (!resourceTable_)
        return;
    const QString needle = resourceSearchInput_ ? resourceSearchInput_->text().trimmed() : QString();
    const bool prevBlocked = resourceTable_->blockSignals(true);
    resourceTable_->setUpdatesEnabled(false);
    resourceTable_->setRowCount(0);

    int row = 0;
    if (profile_.driver == quesail::DatabaseKind::Supabase) {
        for (int i = 0; i < int(sbTables_.size()); ++i) {
            const auto &t = sbTables_.at(i);
            if (!needle.isEmpty() && !t.name.contains(needle, Qt::CaseInsensitive))
                continue;
            resourceTable_->insertRow(row);
            auto *nameItem = new QTableWidgetItem(t.name);
            nameItem->setData(kRoleId, t.name);
            nameItem->setData(kRoleRawJson, t.rawJson);
            auto *countItem = new QTableWidgetItem(QString::number(int(t.columns.size())));
            countItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            resourceTable_->setItem(row, 0, nameItem);
            resourceTable_->setItem(row, 1, countItem);
            ++row;
        }
    } else if (profile_.driver == quesail::DatabaseKind::Neon) {
        for (int i = 0; i < int(neonProjects_.size()); ++i) {
            const auto &p = neonProjects_.at(i);
            if (!needle.isEmpty() &&
                !p.name.contains(needle, Qt::CaseInsensitive) &&
                !p.id.contains(needle, Qt::CaseInsensitive)) {
                continue;
            }
            resourceTable_->insertRow(row);
            auto *nameItem = new QTableWidgetItem(p.name.isEmpty() ? p.id : p.name);
            nameItem->setData(kRoleId, p.id);
            nameItem->setData(kRoleRawJson, p.rawJson);
            const QString meta = p.pgVersion > 0
                                     ? QStringLiteral("%1 / PG%2").arg(p.regionId).arg(p.pgVersion)
                                     : p.regionId;
            auto *metaItem = new QTableWidgetItem(meta);
            resourceTable_->setItem(row, 0, nameItem);
            resourceTable_->setItem(row, 1, metaItem);
            ++row;
        }
    } else if (profile_.driver == quesail::DatabaseKind::PocketBase) {
        for (int i = 0; i < int(pbCollections_.size()); ++i) {
            const auto &c = pbCollections_.at(i);
            if (!needle.isEmpty() && !c.name.contains(needle, Qt::CaseInsensitive))
                continue;
            resourceTable_->insertRow(row);
            auto *nameItem = new QTableWidgetItem(c.name);
            nameItem->setData(kRoleId, c.name);
            nameItem->setData(kRoleRawJson, c.rawJson);
            auto *typeItem = new QTableWidgetItem(c.type);
            resourceTable_->setItem(row, 0, nameItem);
            resourceTable_->setItem(row, 1, typeItem);
            ++row;
        }
    }

    resourceTable_->setUpdatesEnabled(true);
    resourceTable_->blockSignals(prevBlocked);
}

void CloudPlatformWorkbenchPane::populateRecordsPage(const quesail::CloudPlatformPageResult &page) {
    if (!recordsTable_)
        return;
    const bool prevBlocked = recordsTable_->blockSignals(true);
    recordsTable_->setUpdatesEnabled(false);
    recordsTable_->setRowCount(0);
    recordsTable_->setColumnCount(int(page.columns.size()));
    recordsTable_->setHorizontalHeaderLabels(page.columns);

    int idCol = -1;
    for (int c = 0; c < int(page.columns.size()); ++c) {
        if (page.columns.at(c) == QLatin1String("id")) {
            idCol = c;
            break;
        }
    }

    const int maxRows = qMin(int(page.rows.size()), kMaxDisplayRows);
    recordsTable_->setRowCount(maxRows);
    for (int r = 0; r < maxRows; ++r) {
        const QStringList &vals = page.rows.at(r);
        const QString rawJson = r < int(page.rawObjectsJson.size()) ? page.rawObjectsJson.at(r) : QString();
        const QString recId = (idCol >= 0 && idCol < int(vals.size())) ? vals.at(idCol) : QString();
        for (int c = 0; c < int(page.columns.size()); ++c) {
            const QString text = c < int(vals.size()) ? vals.at(c) : QString();
            auto *item = new QTableWidgetItem(text);
            if (c == 0) {
                item->setData(kRoleRawJson, rawJson);
                item->setData(kRoleId, recId);
            }
            recordsTable_->setItem(r, c, item);
        }
    }

    recordsTable_->setUpdatesEnabled(true);
    recordsTable_->blockSignals(prevBlocked);
    applyLocalRowFilter();
}

void CloudPlatformWorkbenchPane::populateSupabaseBuckets() {
    if (!auxTableA_)
        return;
    auxTableA_->setUpdatesEnabled(false);
    auxTableA_->setRowCount(0);
    for (int i = 0; i < int(sbBuckets_.size()) && i < kMaxDisplayRows; ++i) {
        const auto &b = sbBuckets_.at(i);
        auxTableA_->insertRow(i);
        auto *idItem = new QTableWidgetItem(b.id);
        idItem->setData(kRoleRawJson, b.rawJson);
        auxTableA_->setItem(i, 0, idItem);
        auxTableA_->setItem(i, 1, new QTableWidgetItem(b.name));
        auxTableA_->setItem(i, 2, new QTableWidgetItem(b.isPublic ? QStringLiteral("true") : QStringLiteral("false")));
        auxTableA_->setItem(i, 3, new QTableWidgetItem(b.createdAt));
    }
    auxTableA_->setUpdatesEnabled(true);
}

void CloudPlatformWorkbenchPane::populateSupabaseUsers() {
    if (!auxTableB_)
        return;
    auxTableB_->setUpdatesEnabled(false);
    auxTableB_->setRowCount(0);
    for (int i = 0; i < int(sbUsers_.size()) && i < kMaxDisplayRows; ++i) {
        const auto &u = sbUsers_.at(i);
        auxTableB_->insertRow(i);
        auto *idItem = new QTableWidgetItem(u.id);
        idItem->setData(kRoleRawJson, u.rawJson);
        auxTableB_->setItem(i, 0, idItem);
        auxTableB_->setItem(i, 1, new QTableWidgetItem(u.email));
        auxTableB_->setItem(i, 2, new QTableWidgetItem(u.role));
        auxTableB_->setItem(i, 3, new QTableWidgetItem(u.confirmed ? QStringLiteral("true") : QStringLiteral("false")));
    }
    auxTableB_->setUpdatesEnabled(true);
}

void CloudPlatformWorkbenchPane::populateNeonBranches() {
    if (!auxTableA_)
        return;
    auxTableA_->setUpdatesEnabled(false);
    auxTableA_->setRowCount(0);
    for (int i = 0; i < int(neonBranches_.size()) && i < kMaxDisplayRows; ++i) {
        const auto &b = neonBranches_.at(i);
        auxTableA_->insertRow(i);
        auto *nameItem = new QTableWidgetItem(b.name);
        nameItem->setData(kRoleRawJson, b.rawJson);
        auxTableA_->setItem(i, 0, nameItem);
        auxTableA_->setItem(i, 1, new QTableWidgetItem(b.id));
        auxTableA_->setItem(i, 2, new QTableWidgetItem(b.isPrimary ? QStringLiteral("true") : QStringLiteral("false")));
        auxTableA_->setItem(i, 3, new QTableWidgetItem(b.currentState));
    }
    auxTableA_->setUpdatesEnabled(true);
}

void CloudPlatformWorkbenchPane::populateNeonEndpoints() {
    if (!recordsTable_)
        return;
    const bool prevBlocked = recordsTable_->blockSignals(true);
    recordsTable_->setUpdatesEnabled(false);
    recordsTable_->setRowCount(0);
    for (int i = 0; i < int(neonEndpoints_.size()) && i < kMaxDisplayRows; ++i) {
        const auto &e = neonEndpoints_.at(i);
        recordsTable_->insertRow(i);
        auto *idItem = new QTableWidgetItem(e.id);
        idItem->setData(kRoleId, e.id);
        idItem->setData(kRoleHost, e.host);
        idItem->setData(kRoleRawJson, e.rawJson);
        recordsTable_->setItem(i, 0, idItem);
        recordsTable_->setItem(i, 1, new QTableWidgetItem(e.host));
        recordsTable_->setItem(i, 2, new QTableWidgetItem(e.type));
        recordsTable_->setItem(i, 3, new QTableWidgetItem(e.currentState));
        const QString cu = QStringLiteral("%1 - %2")
                               .arg(QString::number(e.minCu, 'g', 4),
                                    QString::number(e.maxCu, 'g', 4));
        recordsTable_->setItem(i, 4, new QTableWidgetItem(cu));
    }
    recordsTable_->setUpdatesEnabled(true);
    recordsTable_->blockSignals(prevBlocked);
    applyLocalRowFilter();
}

void CloudPlatformWorkbenchPane::onResourceSelectionChanged() {
    const QString id = selectedResourceId();
    if (id.isEmpty())
        return;
    activeResourceId_ = id;
    currentOffset_ = 0;
    currentPageNum_ = 1;

    if (detailJsonEdit_) {
        const int row = resourceTable_->currentRow();
        const QTableWidgetItem *item = resourceTable_->item(row, 0);
        if (item) {
            detailJsonEdit_->setPlainText(item->data(kRoleRawJson).toString());
        }
    }

    if (profile_.driver == quesail::DatabaseKind::Supabase) {
        loadSupabaseTableRows(id, 0);
    } else if (profile_.driver == quesail::DatabaseKind::Neon) {
        loadNeonProjectDetails(id);
    } else if (profile_.driver == quesail::DatabaseKind::PocketBase) {
        loadPocketBaseRecords(id, 1);
    }
    updateActionStates();
}

void CloudPlatformWorkbenchPane::onFilterChanged() {
    applyLocalRowFilter();
}

void CloudPlatformWorkbenchPane::applyLocalRowFilter() {
    if (!recordsTable_ || !filterInput_)
        return;
    const QString needle = filterInput_->text().trimmed();
    for (int r = 0; r < recordsTable_->rowCount(); ++r) {
        bool match = needle.isEmpty();
        if (!match) {
            for (int c = 0; c < recordsTable_->columnCount(); ++c) {
                const QTableWidgetItem *item = recordsTable_->item(r, c);
                if (item && item->text().contains(needle, Qt::CaseInsensitive)) {
                    match = true;
                    break;
                }
            }
        }
        recordsTable_->setRowHidden(r, !match);
    }
}

void CloudPlatformWorkbenchPane::updateDetailFromSelection() {
    if (!detailJsonEdit_ || !rightTabs_)
        return;
    QTableWidget *activeTable = qobject_cast<QTableWidget *>(rightTabs_->currentWidget());
    if (!activeTable)
        return;
    const int row = activeTable->currentRow();
    if (row < 0)
        return;
    const QTableWidgetItem *item = activeTable->item(row, 0);
    if (!item)
        return;
    const QString rawJson = item->data(kRoleRawJson).toString();
    if (!rawJson.isEmpty()) {
        detailJsonEdit_->setPlainText(rawJson);
    }
}

} // namespace quesail::ui
