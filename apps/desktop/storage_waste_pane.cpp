// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "storage_waste_pane.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "message_dialog.hpp"
#include "scope_cascade_controller.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QEvent>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QSaveFile>
#include <QSet>
#include <QSplitter>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>

namespace {

QFont monospacePreviewFont() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFont font(QStringLiteral("Menlo"));
    font.setStyleHint(QFont::Monospace);
    font.setFixedPitch(true);
    return font;
#endif
}

QColor severityToneColor(quesail::StorageWasteSeverity sev, const quesail::ThemeColorTokens &c) {
    switch (sev) {
    case quesail::StorageWasteSeverity::High: return QColor(c.danger);
    case quesail::StorageWasteSeverity::Warn: return QColor(c.warning);
    case quesail::StorageWasteSeverity::Info: return QColor(c.accent);
    }
    return QColor(c.textPrimary);
}

QString findingObjectDisplay(const quesail::StorageWasteFinding &f) {
    if (f.schema.trimmed().isEmpty())
        return f.objectName;
    return f.schema + QLatin1Char('.') + f.objectName;
}

QFrame *makeKpiCard(const QString &title, QLabel **valueOut, QWidget *parent) {
    auto *card = new QFrame(parent);
    card->setObjectName(QStringLiteral("storageWasteKpiCard"));
    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(12, 8, 12, 8);
    lay->setSpacing(2);
    auto *titleLbl = new QLabel(quesail::trText(title), card);
    titleLbl->setProperty("kpiTitle", true);
    auto *valLbl = new QLabel(QStringLiteral("0"), card);
    valLbl->setProperty("kpiValue", true);
    valLbl->setProperty("i18nSkip", true);
    lay->addWidget(titleLbl);
    lay->addWidget(valLbl);
    if (valueOut)
        *valueOut = valLbl;
    return card;
}

} // namespace

class StorageWastePane::FindingsTableModel final : public QAbstractTableModel {
public:
    explicit FindingsTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setAllFindings(const QVector<quesail::StorageWasteFinding> &findings, int categoryFilterValue) {
        beginResetModel();
        allFindings_ = findings;
        checkedIndices_.clear();
        rebuildVisibleRows(categoryFilterValue);
        endResetModel();
    }

    void setCategoryFilter(int categoryFilterValue) {
        beginResetModel();
        rebuildVisibleRows(categoryFilterValue);
        endResetModel();
    }

    void setAllVisibleChecked(bool checked) {
        for (int i = 0; i < int(visibleSourceIndices_.size()); ++i) {
            const int srcIdx = visibleSourceIndices_.at(i);
            if (checked)
                checkedIndices_.insert(srcIdx);
            else
                checkedIndices_.remove(srcIdx);
        }
        if (!visibleSourceIndices_.isEmpty())
            emit dataChanged(index(0, 0), index(int(visibleSourceIndices_.size()) - 1, 0), {Qt::CheckStateRole});
    }

    void refreshTheme() {
        if (!visibleSourceIndices_.isEmpty())
            emit dataChanged(index(0, 0), index(int(visibleSourceIndices_.size()) - 1, columnCount() - 1));
    }

    const quesail::StorageWasteFinding *findingAtRow(int row) const {
        if (row < 0 || row >= int(visibleSourceIndices_.size()))
            return nullptr;
        const int srcIdx = visibleSourceIndices_.at(row);
        if (srcIdx < 0 || srcIdx >= int(allFindings_.size()))
            return nullptr;
        return &allFindings_.at(srcIdx);
    }

    QVector<quesail::StorageWasteFinding> checkedFindings() const {
        QVector<quesail::StorageWasteFinding> out;
        for (int i = 0; i < int(allFindings_.size()); ++i) {
            if (checkedIndices_.contains(i))
                out.append(allFindings_.at(i));
        }
        return out;
    }

    int checkedCount() const {
        return int(checkedIndices_.size());
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : int(visibleSourceIndices_.size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 7;
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0)
            f |= Qt::ItemIsUserCheckable;
        return f;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("选择"));
        case 1: return quesail::trText(QStringLiteral("严重度"));
        case 2: return quesail::trText(QStringLiteral("类别"));
        case 3: return quesail::trText(QStringLiteral("对象"));
        case 4: return quesail::trText(QStringLiteral("预计释放"));
        case 5: return quesail::trText(QStringLiteral("指标摘要"));
        case 6: return quesail::trText(QStringLiteral("低锁提示"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid())
            return {};
        const int row = index.row();
        if (row < 0 || row >= int(visibleSourceIndices_.size()))
            return {};
        const int srcIdx = visibleSourceIndices_.at(row);
        const quesail::StorageWasteFinding &f = allFindings_.at(srcIdx);

        if (role == Qt::CheckStateRole && index.column() == 0)
            return checkedIndices_.contains(srcIdx) ? Qt::Checked : Qt::Unchecked;

        if (role == Qt::TextAlignmentRole && index.column() == 4)
            return QVariant(Qt::AlignRight | Qt::AlignVCenter);

        if (role == Qt::ForegroundRole && index.column() == 1) {
            const auto &c = quesail::activeThemeSpec().colors;
            return QBrush(severityToneColor(f.severity, c));
        }

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return {};
            case 1: return quesail::storageWasteSeverityLabel(f.severity);
            case 2: return quesail::storageWasteCategoryLabel(f.category);
            case 3: return findingObjectDisplay(f);
            case 4: return quesail::formatStorageBytes(f.estimatedReclaimBytes);
            case 5: return f.metricSummary;
            case 6: return f.lowLockNote;
            default: return {};
            }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (!index.isValid() || index.column() != 0 || role != Qt::CheckStateRole)
            return false;
        const int row = index.row();
        if (row < 0 || row >= int(visibleSourceIndices_.size()))
            return false;
        const int srcIdx = visibleSourceIndices_.at(row);
        const bool isChecked = (value.toInt() == Qt::Checked);
        if (isChecked)
            checkedIndices_.insert(srcIdx);
        else
            checkedIndices_.remove(srcIdx);
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }

private:
    void rebuildVisibleRows(int categoryFilterValue) {
        visibleSourceIndices_.clear();
        for (int i = 0; i < int(allFindings_.size()); ++i) {
            if (categoryFilterValue < 0 || int(allFindings_.at(i).category) == categoryFilterValue)
                visibleSourceIndices_.append(i);
        }
    }

    QVector<quesail::StorageWasteFinding> allFindings_;
    QVector<int> visibleSourceIndices_;
    QSet<int> checkedIndices_;
};

StorageWastePane::StorageWastePane(const QVector<quesail::ConnectionProfile> &profiles,
                                   const QString &initialProfileId,
                                   const QString &initialDatabase,
                                   const QString &initialSchema,
                                   QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      initialSchema_(initialSchema) {
    profileId = initialProfileId;
    database = initialDatabase;

    buildUi();
    populateProfiles(initialProfileId);
    if (!initialDatabase.isEmpty() && dbInput_->lineEdit())
        dbInput_->lineEdit()->setText(initialDatabase);
    if (!initialSchema.isEmpty() && schemaInput_->lineEdit())
        schemaInput_->lineEdit()->setText(initialSchema);

    applyThemeStyling();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyling(); });
    updateKpiCards();
    updateActionStates();
}

StorageWastePane::~StorageWastePane() {
    cancelScan();
    waitForWorkerCleanup();
}

void StorageWastePane::waitForWorkerCleanup() {
    if (!workerThread_)
        return;
    workerThread_->quit();
    workerThread_->wait(5000);
    delete workerThread_;
    workerThread_ = nullptr;
}

void StorageWastePane::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(10);

    // Top configuration bar
    topCard_ = new QFrame(this);
    topCard_->setObjectName(QStringLiteral("storageWasteTopCard"));
    auto *topLay = new QVBoxLayout(topCard_);
    topLay->setContentsMargins(12, 10, 12, 10);
    topLay->setSpacing(8);

    auto *row1 = new QHBoxLayout();
    row1->setSpacing(8);
    row1->addWidget(new QLabel(quesail::trText(QStringLiteral("连接")), topCard_));
    connSelect_ = new quesail::ui::Select(topCard_);
    connSelect_->setMinimumWidth(190);
    row1->addWidget(connSelect_);

    auto *dbLabel = new QLabel(quesail::trText(QStringLiteral("数据库")), topCard_);
    dbLabel->setObjectName(QStringLiteral("storageWasteDbLabel"));
    row1->addWidget(dbLabel);
    dbInput_ = new quesail::ui::Select(topCard_);
    dbInput_->setObjectName(QStringLiteral("storageWasteDbInput"));
    dbInput_->setEditable(true);
    dbInput_->enableTextFilter();
    dbInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = dbInput_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("默认数据库")));
        le->setClearButtonEnabled(true);
    }
    dbInput_->setMinimumWidth(140);
    dbInput_->setMaximumWidth(180);
    row1->addWidget(dbInput_);

    auto *schemaLabel = new QLabel(quesail::trText(QStringLiteral("模式")), topCard_);
    schemaLabel->setObjectName(QStringLiteral("storageWasteSchemaLabel"));
    row1->addWidget(schemaLabel);
    schemaInput_ = new quesail::ui::Select(topCard_);
    schemaInput_->setObjectName(QStringLiteral("storageWasteSchemaInput"));
    schemaInput_->setEditable(true);
    schemaInput_->enableTextFilter();
    schemaInput_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    if (auto *le = schemaInput_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("留空扫描全部")));
        le->setClearButtonEnabled(true);
    }
    schemaInput_->setMinimumWidth(140);
    schemaInput_->setMaximumWidth(180);
    row1->addWidget(schemaInput_);

    row1->addStretch(1);

    scanBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("开始扫描")), topCard_);
    scanBtn_->setProperty("primary", true);
    cancelBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("取消")), QStringLiteral("cancelScan"), topCard_);
    exportBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("导出报告")), QStringLiteral("exportReport"), topCard_);
    openSqlBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("打开勾选 SQL")), QStringLiteral("openSelectedSql"), topCard_);
    row1->addWidget(scanBtn_);
    row1->addWidget(cancelBtn_);
    row1->addWidget(exportBtn_);
    row1->addWidget(openSqlBtn_);
    topLay->addLayout(row1);

    auto *row2 = new QHBoxLayout();
    row2->setSpacing(12);
    chkUnused_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("未使用索引")), topCard_);
    chkUnused_->setChecked(true);
    chkRedundant_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("冗余索引")), topCard_);
    chkRedundant_->setChecked(true);
    chkBloat_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("表膨胀与碎片")), topCard_);
    chkBloat_->setChecked(true);
    chkOversized_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("过宽字段采样")), topCard_);
    chkOversized_->setChecked(true);
    chkColdPart_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("冷分区")), topCard_);
    chkColdPart_->setChecked(true);

    row2->addWidget(chkUnused_);
    row2->addWidget(chkRedundant_);
    row2->addWidget(chkBloat_);
    row2->addWidget(chkOversized_);
    row2->addWidget(chkColdPart_);

    row2->addSpacing(8);
    row2->addWidget(new QLabel(quesail::trText(QStringLiteral("冷分区天数")), topCard_));
    coldDaysSpin_ = new quesail::ui::NumberInput(topCard_);
    coldDaysSpin_->setRange(7, 3650);
    coldDaysSpin_->setValue(180);
    coldDaysSpin_->setFixedWidth(84);
    row2->addWidget(coldDaysSpin_);
    row2->addStretch(1);

    progressBar_ = new QProgressBar(topCard_);
    progressBar_->setRange(0, 100);
    progressBar_->setValue(0);
    progressBar_->setFixedWidth(120);
    progressBar_->setTextVisible(false);
    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪：仅执行只读元数据与有界采样查询")), topCard_);
    row2->addWidget(progressBar_);
    row2->addWidget(statusLabel_);
    topLay->addLayout(row2);

    root->addWidget(topCard_);

    // 4 KPI Cards
    auto *kpiLay = new QHBoxLayout();
    kpiLay->setSpacing(10);
    kpiCardReclaim_ = makeKpiCard(QStringLiteral("预计可释放空间"), &kpiValReclaim_, this);
    kpiCardIndex_ = makeKpiCard(QStringLiteral("僵尸与冗余索引"), &kpiValIndex_, this);
    kpiCardBloat_ = makeKpiCard(QStringLiteral("表膨胀与碎片"), &kpiValBloat_, this);
    kpiCardColPart_ = makeKpiCard(QStringLiteral("过宽字段与冷分区"), &kpiValColPart_, this);
    kpiLay->addWidget(kpiCardReclaim_);
    kpiLay->addWidget(kpiCardIndex_);
    kpiLay->addWidget(kpiCardBloat_);
    kpiLay->addWidget(kpiCardColPart_);
    root->addLayout(kpiLay);

    // Filter toolbar
    auto *filterLay = new QHBoxLayout();
    filterLay->setSpacing(8);
    filterLay->addWidget(new QLabel(quesail::trText(QStringLiteral("类别筛选")), this));
    categoryFilter_ = new quesail::ui::Select(this);
    categoryFilter_->addItem(quesail::trText(QStringLiteral("全部类别")), -1);
    categoryFilter_->addItem(quesail::storageWasteCategoryLabel(quesail::StorageWasteCategory::UnusedIndex),
                             int(quesail::StorageWasteCategory::UnusedIndex));
    categoryFilter_->addItem(quesail::storageWasteCategoryLabel(quesail::StorageWasteCategory::RedundantIndex),
                             int(quesail::StorageWasteCategory::RedundantIndex));
    categoryFilter_->addItem(quesail::storageWasteCategoryLabel(quesail::StorageWasteCategory::TableBloat),
                             int(quesail::StorageWasteCategory::TableBloat));
    categoryFilter_->addItem(quesail::storageWasteCategoryLabel(quesail::StorageWasteCategory::OverSizedColumn),
                             int(quesail::StorageWasteCategory::OverSizedColumn));
    categoryFilter_->addItem(quesail::storageWasteCategoryLabel(quesail::StorageWasteCategory::ColdPartition),
                             int(quesail::StorageWasteCategory::ColdPartition));
    filterLay->addWidget(categoryFilter_);
    selectAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全选")), QStringLiteral("selectAll"), this);
    clearAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("清空")), QStringLiteral("clearAll"), this);
    filterLay->addWidget(selectAllBtn_);
    filterLay->addWidget(clearAllBtn_);
    filterLay->addStretch(1);
    root->addLayout(filterLay);

    // Splitter: Findings table + SQL preview
    auto *splitter = new QSplitter(Qt::Vertical, this);

    findingsModel_ = new FindingsTableModel(this);
    findingsTable_ = new quesail::ui::ObjectGrid(splitter);
    findingsTable_->setModel(findingsModel_);
    findingsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    findingsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    findingsTable_->verticalHeader()->hide();
    findingsTable_->setAlternatingRowColors(true);
    findingsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    findingsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    findingsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    findingsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    findingsTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    findingsTable_->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Stretch);
    findingsTable_->horizontalHeader()->setSectionResizeMode(6, QHeaderView::Stretch);
    findingsTable_->setColumnWidth(3, 210);
    splitter->addWidget(findingsTable_);

    previewCard_ = new QFrame(splitter);
    previewCard_->setObjectName(QStringLiteral("storageWastePreviewCard"));
    auto *prevLay = new QVBoxLayout(previewCard_);
    prevLay->setContentsMargins(10, 8, 10, 8);
    prevLay->setSpacing(6);

    auto *prevHead = new QHBoxLayout();
    prevHead->addWidget(new QLabel(quesail::trText(QStringLiteral("治理 SQL 预览（只读，请审阅后发送至查询编辑器执行）")), previewCard_));
    prevHead->addStretch(1);
    copySqlBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 SQL")), QStringLiteral("copyPreviewSql"), previewCard_);
    prevHead->addWidget(copySqlBtn_);
    prevLay->addLayout(prevHead);

    riskNoteLabel_ = new QLabel(quesail::trText(QStringLiteral("低锁提示：选中结果行后将在此展示对应风险说明。")), previewCard_);
    riskNoteLabel_->setWordWrap(true);
    prevLay->addWidget(riskNoteLabel_);

    sqlPreviewEdit_ = new QPlainTextEdit(previewCard_);
    sqlPreviewEdit_->setReadOnly(true);
    sqlPreviewEdit_->setProperty("sqlTextViewport", true);
    sqlPreviewEdit_->setFont(monospacePreviewFont());
    sqlPreviewEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    prevLay->addWidget(sqlPreviewEdit_, 1);

    splitter->addWidget(previewCard_);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    // Signals
    connect(scanBtn_, &QPushButton::clicked, this, &StorageWastePane::startScan);
    connect(cancelBtn_, &QToolButton::clicked, this, &StorageWastePane::cancelScan);
    connect(exportBtn_, &QToolButton::clicked, this, &StorageWastePane::exportReport);
    connect(openSqlBtn_, &QToolButton::clicked, this, &StorageWastePane::emitOpenSelectedSql);
    connect(copySqlBtn_, &QToolButton::clicked, this, &StorageWastePane::copyPreviewSql);
    connect(selectAllBtn_, &QToolButton::clicked, this, [this] {
        findingsModel_->setAllVisibleChecked(true);
        updateActionStates();
    });
    connect(clearAllBtn_, &QToolButton::clicked, this, [this] {
        findingsModel_->setAllVisibleChecked(false);
        updateActionStates();
    });
    connect(categoryFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        applyCategoryFilter();
    });
    quesail::ui::ScopeCascadeBindings bindings;
    bindings.connection = connSelect_;
    bindings.database = dbInput_;
    bindings.databaseLabel = topCard_->findChild<QLabel *>(QStringLiteral("storageWasteDbLabel"));
    bindings.schema = schemaInput_;
    bindings.schemaLabel = topCard_->findChild<QLabel *>(QStringLiteral("storageWasteSchemaLabel"));
    bindings.allDatabasesLabel = quesail::trText(QStringLiteral("默认数据库"));
    bindings.allSchemasLabel = quesail::trText(QStringLiteral("留空扫描全部"));
    bindings.profileLookup = [this](const QString &pid) -> std::optional<quesail::ConnectionProfile> {
        for (int i = 0; i < int(profiles_.size()); ++i) {
            if (profiles_.at(i).id == pid)
                return profiles_.at(i);
        }
        return std::nullopt;
    };
    bindings.cachedNamespaces = [this](const QString &pid) {
        return cachedNamespaces_ ? cachedNamespaces_(pid) : QVector<quesail::CatalogNode>{};
    };
    bindings.onScopeChanged = [this] {
        profileId = currentProfile().id;
        updateActionStates();
    };
    scopeCascade_ = new quesail::ui::ScopeCascadeController(std::move(bindings), this);
    connect(findingsTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this, [this] {
        updateSelectionPreview();
    });
    connect(findingsModel_, &QAbstractItemModel::dataChanged, this, [this] {
        updateActionStates();
    });
}

void StorageWastePane::populateProfiles(const QString &initialProfileId) {
    connSelect_->clear();
    int selectedIdx = 0;
    for (int i = 0; i < int(profiles_.size()); ++i) {
        const quesail::ConnectionProfile &p = profiles_.at(i);
        const QString label = QStringLiteral("%1 (%2)").arg(
            quesail::sanitizeStorageConnectionLabel(p),
            quesail::databaseKindName(p.driver));
        connSelect_->addItem(label, p.id);
        if (!initialProfileId.isEmpty() && p.id == initialProfileId)
            selectedIdx = i;
    }
    if (connSelect_->count() > 0)
        connSelect_->setCurrentIndex(selectedIdx);
}

void StorageWastePane::applyThemeStyling() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;

    const QString cardCss = QStringLiteral(
        "QFrame#storageWasteTopCard, QFrame#storageWastePreviewCard, QFrame#storageWasteKpiCard { "
        "background:%1; border:1px solid %2; border-radius:3px; }")
        .arg(c.bgSurface, c.border);
    const QString fullCss = cardCss +
                            QStringLiteral(" QLabel[kpiTitle=\"true\"] { color:%1; font-size:12px; } "
                                           "QLabel[kpiValue=\"true\"] { color:%2; font-size:18px; font-weight:600; }")
                                .arg(c.textSecondary, c.textPrimary);
    if (styleSheet() != fullCss)
        setStyleSheet(fullCss);

    if (statusLabel_)
        statusLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; font-size:12px; }").arg(c.textSecondary));
    if (riskNoteLabel_)
        riskNoteLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; font-size:12px; }").arg(c.warning));
    if (sqlPreviewEdit_)
        sqlPreviewEdit_->setStyleSheet(QStringLiteral("QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:3px; }")
                                           .arg(e.background, e.foreground, c.border));
    if (findingsModel_)
        findingsModel_->refreshTheme();
}

quesail::ConnectionProfile StorageWastePane::currentProfile() const {
    const QString pid = connSelect_ ? connSelect_->currentData().toString() : QString{};
    for (int i = 0; i < int(profiles_.size()); ++i) {
        if (profiles_.at(i).id == pid)
            return profiles_.at(i);
    }
    return {};
}

void StorageWastePane::startScan() {
    if (scanning_ || externalBusy_)
        return;
    quesail::ConnectionProfile profile = currentProfile();
    if (profile.id.isEmpty()) {
        quesail::ui::MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("无法开始扫描")),
            quesail::trText(QStringLiteral("请先选择一个数据库连接。")));
        return;
    }

    const QString dbOverride = dbInput_->currentText().trimmed();
    if (!dbOverride.isEmpty())
        profile.database = dbOverride;
    database = profile.database;
    profileId = profile.id;

    quesail::StorageWasteScanOptions opts;
    opts.checkUnusedIndexes = chkUnused_->isChecked();
    opts.checkRedundantIndexes = chkRedundant_->isChecked();
    opts.checkTableBloat = chkBloat_->isChecked();
    opts.checkOversizedColumns = chkOversized_->isChecked();
    opts.checkColdPartitions = chkColdPart_->isChecked();
    opts.coldPartitionDays = coldDaysSpin_->value();

    const QString schemaFilter = schemaInput_->currentText().trimmed();

    waitForWorkerCleanup();
    scanning_ = true;
    const quint64 gen = ++scanGen_;
    activeCancel_ = quesail::cancellation();
    const quesail::Cancellation cancelToken = activeCancel_;
    progressBar_->setValue(5);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在连接并采集存储元数据")));
    updateActionStates();

    const QPointer<StorageWastePane> self(this);
    workerThread_ = quesail::ui::createGuardedThread(
        "storage-waste",
        [self, profile, schemaFilter, opts, cancelToken, gen]() mutable {
            quesail::StorageWasteReport report;
            report.engineName = quesail::databaseKindName(profile.driver);
            report.connectionLabel = quesail::sanitizeStorageConnectionLabel(profile);

            auto db = quesail::connectDatabase(profile);
            if (!db) {
                report.error = quesail::trText(QStringLiteral("无法建立数据库连接。"));
                quesail::ui::postToGui(self, [self, report, gen] {
                    if (self)
                        self->finishScanOnGui(report, gen);
                });
                return;
            }

            report = quesail::runStorageWasteAnalysis(
                *db, profile, schemaFilter, opts, cancelToken,
                [self, gen](int step, int total, const QString &msg) {
                    const int pct = total > 0 ? std::clamp((step * 100) / total, 5, 95) : 50;
                    quesail::ui::postToGui(self, [self, pct, msg, gen] {
                        if (!self || self->scanGen_.load() != gen)
                            return;
                        self->progressBar_->setValue(pct);
                        self->statusLabel_->setText(msg);
                    });
                });

            quesail::ui::postToGui(self, [self, report, gen] {
                if (self)
                    self->finishScanOnGui(report, gen);
            });
        },
        [self, gen](const QString &errMsg) {
            quesail::StorageWasteReport errReport;
            errReport.error = errMsg;
            quesail::ui::postToGui(self, [self, errReport, gen] {
                if (self)
                    self->finishScanOnGui(errReport, gen);
            });
        });
    workerThread_->start();
}

void StorageWastePane::cancelScan() {
    if (activeCancel_)
        activeCancel_->store(true);
    if (scanning_)
        statusLabel_->setText(quesail::trText(QStringLiteral("正在取消扫描")));
}

void StorageWastePane::finishScanOnGui(const quesail::StorageWasteReport &report, quint64 gen) {
    if (gen != scanGen_.load())
        return;
    scanning_ = false;
    progressBar_->setValue(report.error.isEmpty() ? 100 : 0);

    if (report.cancelled) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("扫描已取消")), quesail::ui::StatusTone::Warning);
    } else if (!report.error.isEmpty()) {
        quesail::ui::setStatusLabelText(statusLabel_, quesail::trText(QStringLiteral("扫描失败：%1")).arg(report.error), quesail::ui::StatusTone::Error);
    } else {
        lastReport_ = report;
        const int catVal = categoryFilter_->currentData().toInt();
        findingsModel_->setAllFindings(lastReport_.findings, catVal);
        updateKpiCards();
        updateSelectionPreview();
        const int totalCount = int(lastReport_.findings.size());
        const int warnCount = int(lastReport_.warnings.size());
        statusLabel_->setText(
            warnCount > 0
                ? quesail::trText(QStringLiteral("完成：发现 %1 项建议（%2 条采集告警）"))
                      .arg(totalCount)
                      .arg(warnCount)
                : quesail::trText(QStringLiteral("完成：发现 %1 项建议")).arg(totalCount));
    }
    updateActionStates();
}

void StorageWastePane::applyCategoryFilter() {
    const int catVal = categoryFilter_->currentData().toInt();
    findingsModel_->setCategoryFilter(catVal);
    updateSelectionPreview();
}

void StorageWastePane::updateKpiCards() {
    kpiValReclaim_->setText(quesail::formatStorageBytes(lastReport_.totalReclaimableBytes));
    kpiValIndex_->setText(QStringLiteral("%1").arg(lastReport_.unusedIndexCount + lastReport_.redundantIndexCount));
    kpiValBloat_->setText(QStringLiteral("%1").arg(lastReport_.bloatCount));
    kpiValColPart_->setText(QStringLiteral("%1").arg(lastReport_.oversizedColumnCount + lastReport_.coldPartitionCount));
}

void StorageWastePane::updateSelectionPreview() {
    const QModelIndex cur = findingsTable_->currentIndex();
    const quesail::StorageWasteFinding *f = cur.isValid() ? findingsModel_->findingAtRow(cur.row()) : nullptr;
    if (!f) {
        riskNoteLabel_->setText(quesail::trText(QStringLiteral("低锁提示：选中结果行后将在此展示对应风险说明。")));
        sqlPreviewEdit_->setPlainText(QString{});
        return;
    }
    riskNoteLabel_->setText(quesail::trText(QStringLiteral("低锁提示：%1"))
                                .arg(f->lowLockNote.isEmpty()
                                         ? quesail::trText(QStringLiteral("请在低峰期审阅后执行。"))
                                         : f->lowLockNote));
    sqlPreviewEdit_->setPlainText(f->remediationSql);
}

void StorageWastePane::updateActionStates() {
    const bool hasConn = connSelect_->count() > 0;
    const bool canScan = hasConn && !scanning_ && !externalBusy_;
    scanBtn_->setEnabled(canScan);
    cancelBtn_->setEnabled(scanning_);
    exportBtn_->setEnabled(!lastReport_.findings.isEmpty() || !lastReport_.warnings.isEmpty());
    const bool hasSql = (findingsModel_->checkedCount() > 0) || findingsTable_->currentIndex().isValid();
    openSqlBtn_->setEnabled(hasSql);
    copySqlBtn_->setEnabled(!sqlPreviewEdit_->toPlainText().trimmed().isEmpty());
}

void StorageWastePane::exportReport() {
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出存储瘦身报告")),
        QStringLiteral("storage-waste-report.md"),
        QStringLiteral("Markdown (*.md);;SQL Script (*.sql)"));
    if (path.isEmpty())
        return;
    const QString content = path.endsWith(QStringLiteral(".sql"), Qt::CaseInsensitive)
                                ? quesail::renderStorageWasteSql(lastReport_)
                                : quesail::renderStorageWasteMarkdown(lastReport_);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("导出失败")),
            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    file.write(content.toUtf8());
    if (!file.commit()) {
        quesail::ui::MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("导出失败")),
            quesail::trText(QStringLiteral("提交文件失败：%1")).arg(file.errorString()));
    }
}

void StorageWastePane::copyPreviewSql() {
    const QString sql = sqlPreviewEdit_->toPlainText();
    if (!sql.isEmpty())
        QApplication::clipboard()->setText(sql);
}

QString StorageWastePane::buildCheckedOrSelectedSql() const {
    const QVector<quesail::StorageWasteFinding> checked = findingsModel_->checkedFindings();
    if (!checked.isEmpty()) {
        quesail::StorageWasteReport subset;
        subset.engineName = lastReport_.engineName;
        subset.connectionLabel = lastReport_.connectionLabel;
        subset.findings = checked;
        quesail::finalizeStorageWasteReport(subset);
        return quesail::renderStorageWasteSql(subset);
    }
    const QModelIndex cur = findingsTable_->currentIndex();
    const quesail::StorageWasteFinding *f = cur.isValid() ? findingsModel_->findingAtRow(cur.row()) : nullptr;
    if (!f)
        return {};
    quesail::StorageWasteReport single;
    single.engineName = lastReport_.engineName;
    single.connectionLabel = lastReport_.connectionLabel;
    single.findings.append(*f);
    quesail::finalizeStorageWasteReport(single);
    return quesail::renderStorageWasteSql(single);
}

void StorageWastePane::emitOpenSelectedSql() {
    const QString sql = buildCheckedOrSelectedSql();
    if (sql.trimmed().isEmpty())
        return;
    emit openSqlInEditor(sql, profileId, dbInput_->currentText().trimmed(), schemaInput_->currentText().trimmed());
}

void StorageWastePane::setBusy(bool busy) {
    externalBusy_ = busy;
    if (scopeCascade_)
        scopeCascade_->setLocked(busy);
    updateActionStates();
}

void StorageWastePane::setCachedNamespacesProvider(
    std::function<QVector<quesail::CatalogNode>(const QString &)> fn) {
    cachedNamespaces_ = std::move(fn);
    if (scopeCascade_)
        scopeCascade_->onConnectionChanged({}, {}, {}, true);
}

void StorageWastePane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event->type() == QEvent::StyleChange || event->type() == QEvent::PaletteChange)
        applyThemeStyling();
}

QJsonObject StorageWastePane::sessionState() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("pane"), QStringLiteral("storage_waste_advisor"));
    obj.insert(QStringLiteral("profileId"), profileId);
    obj.insert(QStringLiteral("database"), dbInput_ ? dbInput_->currentText().trimmed() : database);
    obj.insert(QStringLiteral("schema"), schemaInput_ ? schemaInput_->currentText().trimmed() : initialSchema_);
    obj.insert(QStringLiteral("checkUnusedIndexes"), chkUnused_ && chkUnused_->isChecked());
    obj.insert(QStringLiteral("checkRedundantIndexes"), chkRedundant_ && chkRedundant_->isChecked());
    obj.insert(QStringLiteral("checkTableBloat"), chkBloat_ && chkBloat_->isChecked());
    obj.insert(QStringLiteral("checkOversizedColumns"), chkOversized_ && chkOversized_->isChecked());
    obj.insert(QStringLiteral("checkColdPartitions"), chkColdPart_ && chkColdPart_->isChecked());
    obj.insert(QStringLiteral("coldPartitionDays"), coldDaysSpin_ ? coldDaysSpin_->value() : 180);
    return obj;
}
