// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_compare_pane.hpp"
#include "background_job.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "task_tracker.hpp"

#include <QAbstractTableModel>
#include <QButtonGroup>
#include <QColor>
#include <QDateTime>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

namespace {

constexpr int kMaxPreviewStatements = 5000;
constexpr int kDefaultSyncBatchSize = 200;

QString schemaStatusLabel(quesail::SchemaDataTableStatus status) {
    switch (status) {
    case quesail::SchemaDataTableStatus::Identical:
        return quesail::trText(QStringLiteral("一致"));
    case quesail::SchemaDataTableStatus::Different:
        return quesail::trText(QStringLiteral("有差异"));
    case quesail::SchemaDataTableStatus::OnlyInSource:
        return quesail::trText(QStringLiteral("仅源端"));
    case quesail::SchemaDataTableStatus::OnlyInTarget:
        return quesail::trText(QStringLiteral("仅目标"));
    case quesail::SchemaDataTableStatus::NoPrimaryKey:
        return quesail::trText(QStringLiteral("无主键"));
    case quesail::SchemaDataTableStatus::Truncated:
        return quesail::trText(QStringLiteral("截断"));
    case quesail::SchemaDataTableStatus::Error:
        return quesail::trText(QStringLiteral("出错"));
    case quesail::SchemaDataTableStatus::Skipped:
        return quesail::trText(QStringLiteral("已跳过"));
    }
    return {};
}

bool tableCanSync(const quesail::SchemaDataTableResult &tbl) {
    const bool hasDiffs = (tbl.detail.onlyInSourceCount + tbl.detail.onlyInTargetCount +
                           tbl.detail.differentCount) > 0;
    return hasDiffs && !tbl.targetTable.object.isEmpty() && !tbl.detail.columns.isEmpty();
}

QString formatScopeLabel(const quesail::ConnectionProfile &profile,
                         const quesail::CatalogNode &scope) {
    const QString connName = profile.name.isEmpty() ? profile.database : profile.name;
    QString scopeName = scope.database;
    if (!scope.schema.isEmpty()) {
        scopeName = scopeName.isEmpty()
                        ? scope.schema
                        : QStringLiteral("%1.%2").arg(scopeName, scope.schema);
    }
    return scopeName.isEmpty() ? connName : QStringLiteral("%1 · %2").arg(connName, scopeName);
}

} // namespace

class DataComparePane::SchemaSummaryModel final : public QAbstractTableModel {
public:
    explicit SchemaSummaryModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setResult(const quesail::SchemaDataCompareResult *result) {
        beginResetModel();
        result_ = result;
        checked_.clear();
        if (result_) {
            checked_.resize(result_->tables.size());
            for (int i = 0; i < int(result_->tables.size()); ++i)
                checked_[i] = tableCanSync(result_->tables.at(i));
        }
        rebuildVisible();
        endResetModel();
    }

    void setFilter(SchemaTableFilter filter) {
        if (filter_ == filter)
            return;
        beginResetModel();
        filter_ = filter;
        rebuildVisible();
        endResetModel();
    }

    void setSearchText(const QString &text) {
        const QString normalized = text.trimmed();
        if (searchText_.compare(normalized, Qt::CaseInsensitive) == 0)
            return;
        beginResetModel();
        searchText_ = normalized;
        rebuildVisible();
        endResetModel();
    }

    void setVisibleChecked(bool checked) {
        if (!result_ || visibleRows_.isEmpty())
            return;
        for (int idx : visibleRows_) {
            if (tableCanSync(result_->tables.at(idx)))
                checked_[idx] = checked;
        }
        emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }

    int tableIndexForVisibleRow(int row) const {
        if (row < 0 || row >= int(visibleRows_.size()))
            return -1;
        return visibleRows_.at(row);
    }

    int visibleRowForTableIndex(int tableIndex) const {
        for (int r = 0; r < int(visibleRows_.size()); ++r) {
            if (visibleRows_.at(r) == tableIndex)
                return r;
        }
        return -1;
    }

    QVector<int> selectedTableIndexes() const {
        QVector<int> out;
        if (!result_)
            return out;
        for (int i = 0; i < int(result_->tables.size()); ++i) {
            if (checked_.value(i) && tableCanSync(result_->tables.at(i)))
                out.append(i);
        }
        return out;
    }

    int checkedTableCount() const {
        int count = 0;
        if (!result_)
            return 0;
        for (int i = 0; i < int(result_->tables.size()); ++i) {
            if (checked_.value(i) && tableCanSync(result_->tables.at(i)))
                ++count;
        }
        return count;
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        if (parent.isValid() || !result_)
            return 0;
        return int(visibleRows_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        if (parent.isValid())
            return 0;
        return 9;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("状态"));
        case 1: return quesail::trText(QStringLiteral("表名"));
        case 2: return quesail::trText(QStringLiteral("源行数"));
        case 3: return quesail::trText(QStringLiteral("目标行数"));
        case 4: return quesail::trText(QStringLiteral("新增 (+)"));
        case 5: return quesail::trText(QStringLiteral("更新 (~)"));
        case 6: return quesail::trText(QStringLiteral("删除 (-)"));
        case 7: return quesail::trText(QStringLiteral("一致 (=)"));
        case 8: return quesail::trText(QStringLiteral("说明"));
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid() || !result_ || index.row() >= int(visibleRows_.size()))
            return Qt::NoItemFlags;
        Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0) {
            const int idx = visibleRows_.at(index.row());
            if (tableCanSync(result_->tables.at(idx)))
                f |= Qt::ItemIsUserCheckable;
        }
        return f;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (!index.isValid() || !result_ || index.row() >= int(visibleRows_.size()))
            return false;
        if (index.column() == 0 && role == Qt::CheckStateRole) {
            const int idx = visibleRows_.at(index.row());
            if (!tableCanSync(result_->tables.at(idx)))
                return false;
            checked_[idx] = (value.toInt() == Qt::Checked);
            emit dataChanged(index, index, {Qt::CheckStateRole});
            return true;
        }
        return false;
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || !result_ || index.row() >= int(visibleRows_.size()))
            return {};
        const auto &tbl = result_->tables.at(visibleRows_.at(index.row()));
        const int col = index.column();

        if (role == Qt::CheckStateRole && col == 0) {
            if (!tableCanSync(tbl))
                return {};
            return checked_.value(visibleRows_.at(index.row())) ? Qt::Checked : Qt::Unchecked;
        }

        if (role == Qt::DisplayRole) {
            switch (col) {
            case 0: return schemaStatusLabel(tbl.status);
            case 1: return tbl.tableName;
            case 2:
                return (tbl.status == quesail::SchemaDataTableStatus::OnlyInSource ||
                        tbl.status == quesail::SchemaDataTableStatus::OnlyInTarget ||
                        tbl.status == quesail::SchemaDataTableStatus::NoPrimaryKey ||
                        tbl.status == quesail::SchemaDataTableStatus::Skipped ||
                        tbl.status == quesail::SchemaDataTableStatus::Error)
                           ? QStringLiteral("—")
                           : QString::number(tbl.sourceRowCount);
            case 3:
                return (tbl.status == quesail::SchemaDataTableStatus::OnlyInSource ||
                        tbl.status == quesail::SchemaDataTableStatus::OnlyInTarget ||
                        tbl.status == quesail::SchemaDataTableStatus::NoPrimaryKey ||
                        tbl.status == quesail::SchemaDataTableStatus::Skipped ||
                        tbl.status == quesail::SchemaDataTableStatus::Error)
                           ? QStringLiteral("—")
                           : QString::number(tbl.targetRowCount);
            case 4: return tbl.detail.onlyInSourceCount > 0 ? QString::number(tbl.detail.onlyInSourceCount) : QStringLiteral("0");
            case 5: return tbl.detail.differentCount > 0 ? QString::number(tbl.detail.differentCount) : QStringLiteral("0");
            case 6: return tbl.detail.onlyInTargetCount > 0 ? QString::number(tbl.detail.onlyInTargetCount) : QStringLiteral("0");
            case 7: return tbl.detail.identicalCount > 0 ? QString::number(tbl.detail.identicalCount) : QStringLiteral("0");
            case 8: return tbl.message;
            default: return {};
            }
        }

        if (role == Qt::TextAlignmentRole && col >= 2 && col <= 7)
            return QVariant(Qt::AlignRight | Qt::AlignVCenter);

        if (role == Qt::BackgroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            switch (tbl.status) {
            case quesail::SchemaDataTableStatus::Different:
            case quesail::SchemaDataTableStatus::Truncated:
                return QColor(p.badgeStagingBg);
            case quesail::SchemaDataTableStatus::OnlyInSource:
                return QColor(p.badgeDevBg);
            case quesail::SchemaDataTableStatus::OnlyInTarget:
            case quesail::SchemaDataTableStatus::Error:
                return QColor(p.badgeProdBg);
            case quesail::SchemaDataTableStatus::NoPrimaryKey:
            case quesail::SchemaDataTableStatus::Skipped:
                return QColor(p.badgeTestBg);
            case quesail::SchemaDataTableStatus::Identical:
                return QColor(p.bgSurface);
            }
        }

        if (role == Qt::ForegroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (col == 0) {
                switch (tbl.status) {
                case quesail::SchemaDataTableStatus::Different:
                case quesail::SchemaDataTableStatus::Truncated:
                    return QColor(p.badgeStagingFg);
                case quesail::SchemaDataTableStatus::OnlyInSource:
                    return QColor(p.badgeDevFg);
                case quesail::SchemaDataTableStatus::OnlyInTarget:
                case quesail::SchemaDataTableStatus::Error:
                    return QColor(p.badgeProdFg);
                case quesail::SchemaDataTableStatus::NoPrimaryKey:
                case quesail::SchemaDataTableStatus::Skipped:
                    return QColor(p.badgeTestFg);
                case quesail::SchemaDataTableStatus::Identical:
                    return QColor(p.textMuted);
                }
            }
            if (col == 4 && tbl.detail.onlyInSourceCount > 0)
                return QColor(p.badgeDevFg);
            if (col == 5 && tbl.detail.differentCount > 0)
                return QColor(p.badgeStagingFg);
            if (col == 6 && tbl.detail.onlyInTargetCount > 0)
                return QColor(p.badgeProdFg);
            if (tbl.status == quesail::SchemaDataTableStatus::Identical)
                return QColor(p.textSecondary);
            return QColor(p.textPrimary);
        }

        if (role == Qt::FontRole && (col == 0 || col == 1)) {
            QFont f;
            f.setBold(col == 0 || tbl.status == quesail::SchemaDataTableStatus::Different);
            return f;
        }
        return {};
    }

private:
    void rebuildVisible() {
        visibleRows_.clear();
        if (!result_)
            return;
        for (int i = 0; i < int(result_->tables.size()); ++i) {
            const auto &tbl = result_->tables.at(i);
            if (!searchText_.isEmpty() && !tbl.tableName.contains(searchText_, Qt::CaseInsensitive))
                continue;
            bool match = false;
            switch (filter_) {
            case SchemaTableFilter::All:
                match = true;
                break;
            case SchemaTableFilter::Different:
                match = (tbl.status == quesail::SchemaDataTableStatus::Different ||
                         tbl.status == quesail::SchemaDataTableStatus::Truncated);
                break;
            case SchemaTableFilter::Identical:
                match = (tbl.status == quesail::SchemaDataTableStatus::Identical);
                break;
            case SchemaTableFilter::Unmatched:
                match = (tbl.status == quesail::SchemaDataTableStatus::OnlyInSource ||
                         tbl.status == quesail::SchemaDataTableStatus::OnlyInTarget);
                break;
            case SchemaTableFilter::SkippedOrError:
                match = (tbl.status == quesail::SchemaDataTableStatus::NoPrimaryKey ||
                         tbl.status == quesail::SchemaDataTableStatus::Skipped ||
                         tbl.status == quesail::SchemaDataTableStatus::Error);
                break;
            }
            if (match)
                visibleRows_.append(i);
        }
    }

    const quesail::SchemaDataCompareResult *result_ = nullptr;
    QVector<bool> checked_;
    QVector<int> visibleRows_;
    SchemaTableFilter filter_ = SchemaTableFilter::All;
    QString searchText_;
};

QWidget *DataComparePane::buildSchemaSummaryPanel(QWidget *parent) {
    schemaSummaryPanel_ = new QFrame(parent);
    schemaSummaryPanel_->setObjectName(QStringLiteral("dataCompareSchemaSummaryPanel"));
    quesail::ui::styleCardPanel(schemaSummaryPanel_);

    auto *layout = new QVBoxLayout(schemaSummaryPanel_);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    schemaFilterBar_ = new QWidget(schemaSummaryPanel_);
    schemaFilterBar_->setObjectName(QStringLiteral("dataCompareSchemaFilterBar"));
    auto *barLayout = new QHBoxLayout(schemaFilterBar_);
    barLayout->setContentsMargins(0, 0, 0, 0);
    barLayout->setSpacing(6);

    auto *title = new QLabel(QStringLiteral("表级汇总"), schemaFilterBar_);
    title->setObjectName(QStringLiteral("sectionTitle"));
    barLayout->addWidget(title);

    schemaFilterGroup_ = new QButtonGroup(this);
    schemaFilterGroup_->setExclusive(true);

    auto addFilter = [&](const QString &label, SchemaTableFilter filter) {
        auto *btn = new quesail::ui::Button(label, QString(), schemaFilterBar_);
        btn->setCheckable(true);
        schemaFilterGroup_->addButton(btn);
        barLayout->addWidget(btn);
        connect(btn, &QToolButton::clicked, this, [this, filter] {
            if (schemaSummaryModel_)
                schemaSummaryModel_->setFilter(filter);
        });
        return btn;
    };

    schemaFilterAll_ = addFilter(QStringLiteral("全部"), SchemaTableFilter::All);
    schemaFilterDiff_ = addFilter(QStringLiteral("有差异"), SchemaTableFilter::Different);
    schemaFilterIdentical_ = addFilter(QStringLiteral("一致"), SchemaTableFilter::Identical);
    schemaFilterUnmatched_ = addFilter(QStringLiteral("仅单端"), SchemaTableFilter::Unmatched);
    schemaFilterSkipped_ = addFilter(QStringLiteral("跳过/出错"), SchemaTableFilter::SkippedOrError);
    schemaFilterAll_->setChecked(true);

    schemaSearchInput_ = new quesail::ui::TextInput(schemaFilterBar_);
    schemaSearchInput_->setObjectName(QStringLiteral("dataCompareSchemaSearch"));
    schemaSearchInput_->setPlaceholderText(QStringLiteral("搜索表名"));
    schemaSearchInput_->setMinimumWidth(140);
    schemaSearchInput_->setMaximumWidth(220);
    connect(schemaSearchInput_, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (schemaSummaryModel_)
            schemaSummaryModel_->setSearchText(text);
    });

    schemaSelectAllDiffBtn_ = new quesail::ui::Button(QStringLiteral("全选差异表"), QString(), schemaFilterBar_);
    schemaDeselectAllBtn_ = new quesail::ui::Button(QStringLiteral("取消全选"), QString(), schemaFilterBar_);
    connect(schemaSelectAllDiffBtn_, &QToolButton::clicked, this, [this] {
        if (schemaSummaryModel_)
            schemaSummaryModel_->setVisibleChecked(true);
    });
    connect(schemaDeselectAllBtn_, &QToolButton::clicked, this, [this] {
        if (schemaSummaryModel_)
            schemaSummaryModel_->setVisibleChecked(false);
    });

    schemaStatsLabel_ = new quesail::ui::SingleLineStatusLabel(
        QStringLiteral("选择源端与目标端库/Schema 后开始整库比对"), schemaFilterBar_);
    schemaStatsLabel_->setObjectName(QStringLiteral("muted"));

    barLayout->addWidget(schemaSearchInput_);
    barLayout->addWidget(schemaSelectAllDiffBtn_);
    barLayout->addWidget(schemaDeselectAllBtn_);
    barLayout->addStretch();
    barLayout->addWidget(schemaStatsLabel_);
    layout->addWidget(schemaFilterBar_);

    schemaProgressBar_ = new QProgressBar(schemaSummaryPanel_);
    schemaProgressBar_->setObjectName(QStringLiteral("dataCompareSchemaProgress"));
    schemaProgressBar_->setTextVisible(true);
    schemaProgressBar_->setMaximumHeight(16);
    schemaProgressBar_->setVisible(false);
    layout->addWidget(schemaProgressBar_);

    schemaSummaryModel_ = new SchemaSummaryModel(this);
    schemaSummaryTable_ = new QTableView(schemaSummaryPanel_);
    schemaSummaryTable_->setObjectName(QStringLiteral("dataCompareSchemaSummaryTable"));
    schemaSummaryTable_->setModel(schemaSummaryModel_);
    schemaSummaryTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    schemaSummaryTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    schemaSummaryTable_->setWordWrap(false);
    schemaSummaryTable_->setAlternatingRowColors(false);
    schemaSummaryTable_->verticalHeader()->setDefaultSectionSize(24);
    schemaSummaryTable_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    schemaSummaryTable_->horizontalHeader()->setStretchLastSection(true);
    schemaSummaryTable_->setColumnWidth(0, 96);
    schemaSummaryTable_->setColumnWidth(1, 180);
    schemaSummaryTable_->setColumnWidth(2, 76);
    schemaSummaryTable_->setColumnWidth(3, 76);
    schemaSummaryTable_->setColumnWidth(4, 72);
    schemaSummaryTable_->setColumnWidth(5, 72);
    schemaSummaryTable_->setColumnWidth(6, 72);
    schemaSummaryTable_->setColumnWidth(7, 72);
    layout->addWidget(schemaSummaryTable_, 1);

    connect(schemaSummaryTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) { onSchemaSummarySelectionChanged(); });
    connect(schemaSummaryModel_, &QAbstractItemModel::dataChanged, this, [this] {
        generatedStatements_.clear();
        generatedRollback_ = {};
        schemaSyncBundle_ = {};
        sqlPreview_->setSourceSql({});
        rollbackPreview_->setSourceSql({});
        updateActionStates();
    });

    return schemaSummaryPanel_;
}

void DataComparePane::setCompareMode(CompareMode mode) {
    if (mode_ == mode)
        return;
    mode_ = mode;
    const bool isWhole = (mode_ == CompareMode::WholeScope);

    if (singleModeBtn_) {
        const QSignalBlocker b(singleModeBtn_);
        singleModeBtn_->setChecked(!isWhole);
    }
    if (wholeScopeModeBtn_) {
        const QSignalBlocker b(wholeScopeModeBtn_);
        wholeScopeModeBtn_->setChecked(isWhole);
    }

    if (keyLabel_) keyLabel_->setVisible(!isWhole);
    if (keyColumnsInput_) keyColumnsInput_->setVisible(!isWhole);
    if (tableFilterLabel_) tableFilterLabel_->setVisible(isWhole);
    if (tableFilterInput_) tableFilterInput_->setVisible(isWhole);
    if (maxRowsLabel_) maxRowsLabel_->setVisible(isWhole);
    if (maxRowsSpin_) maxRowsSpin_->setVisible(isWhole);
    if (skipNoPkCheck_) skipNoPkCheck_->setVisible(isWhole);
    if (schemaSummaryPanel_) schemaSummaryPanel_->setVisible(isWhole);

    generatedStatements_.clear();
    generatedRollback_ = {};
    schemaSyncBundle_ = {};
    sqlPreview_->setSourceSql({});
    rollbackPreview_->setSourceSql({});

    updateEndpointFieldStates(Side::Source);
    updateEndpointFieldStates(Side::Target);

    if (!isWhole) {
        if (sourceTable_->count() == 0 && !currentProfileId(Side::Source).isEmpty())
            onEndpointSchemaChanged(Side::Source);
        if (targetTable_->count() == 0 && !currentProfileId(Side::Target).isEmpty())
            onEndpointSchemaChanged(Side::Target);
    }
    updateActionStates();
}

void DataComparePane::saveActiveSchemaRowChecks() {
    if (mode_ != CompareMode::WholeScope || activeSchemaTableIndex_ < 0 ||
        activeSchemaTableIndex_ >= int(schemaRowChecked_.size())) {
        return;
    }
    schemaRowChecked_[activeSchemaTableIndex_] = currentDiffRowCheckedStates();
}

void DataComparePane::updateSchemaFilterButtons() {
    if (!schemaFilterAll_)
        return;
    const int unmatched = schemaResult_.onlyInSourceTables + schemaResult_.onlyInTargetTables;
    const int skippedOrErr = schemaResult_.skippedTables + schemaResult_.errorTables;
    schemaFilterAll_->setText(quesail::trText(QStringLiteral("全部 (%1)")).arg(schemaResult_.tables.size()));
    schemaFilterDiff_->setText(quesail::trText(QStringLiteral("有差异 (%1)")).arg(schemaResult_.differentTables));
    schemaFilterIdentical_->setText(quesail::trText(QStringLiteral("一致 (%1)")).arg(schemaResult_.identicalTables));
    schemaFilterUnmatched_->setText(quesail::trText(QStringLiteral("仅单端 (%1)")).arg(unmatched));
    schemaFilterSkipped_->setText(quesail::trText(QStringLiteral("跳过/出错 (%1)")).arg(skippedOrErr));
}

void DataComparePane::updateSchemaStatsSummary() {
    if (!schemaStatsLabel_)
        return;
    QString text = quesail::trText(QStringLiteral("共 %1 张表：有差异 %2，一致 %3，新增行 %4，更新行 %5，删除行 %6"))
                       .arg(schemaResult_.tables.size())
                       .arg(schemaResult_.differentTables)
                       .arg(schemaResult_.identicalTables)
                       .arg(schemaResult_.totalOnlyInSourceRows)
                       .arg(schemaResult_.totalDifferentRows)
                       .arg(schemaResult_.totalOnlyInTargetRows);
    if (schemaResult_.skippedTables > 0)
        text += quesail::trText(QStringLiteral("，跳过 %1")).arg(schemaResult_.skippedTables);
    if (schemaResult_.errorTables > 0)
        text += quesail::trText(QStringLiteral("，出错 %1")).arg(schemaResult_.errorTables);
    if (schemaResult_.truncated || schemaResult_.budgetExceeded)
        text += quesail::trText(QStringLiteral("（已截断）"));
    schemaStatsLabel_->setText(text);
}

void DataComparePane::onSchemaSummarySelectionChanged() {
    if (mode_ != CompareMode::WholeScope || !schemaSummaryModel_ || !schemaSummaryTable_)
        return;
    saveActiveSchemaRowChecks();

    const int visibleRow = schemaSummaryTable_->currentIndex().isValid()
                               ? schemaSummaryTable_->currentIndex().row()
                               : -1;
    const int tableIdx = schemaSummaryModel_->tableIndexForVisibleRow(visibleRow);
    activeSchemaTableIndex_ = tableIdx;

    if (tableIdx < 0 || tableIdx >= int(schemaResult_.tables.size())) {
        compareResult_ = {};
        loadCompareResultIntoDiffModel(nullptr, {});
        updateFilterButtons();
        statsLabel_->setText(QStringLiteral("选择上方表级汇总中的表以查看行级差异"));
        updateActionStates();
        return;
    }

    const auto &tbl = schemaResult_.tables.at(tableIdx);
    compareResult_ = tbl.detail;
    const QVector<bool> savedChecks = (tableIdx < int(schemaRowChecked_.size()))
                                          ? schemaRowChecked_.at(tableIdx)
                                          : QVector<bool>{};
    loadCompareResultIntoDiffModel(&compareResult_, savedChecks);
    updateFilterButtons();
    updateStatsSummary();
    if (!tbl.tableName.isEmpty())
        statsLabel_->setText(QStringLiteral("[%1] %2").arg(tbl.tableName, statsLabel_->text()));
    updateActionStates();
}

void DataComparePane::startSchemaCompare() {
    if (busy_)
        return;
    const auto srcProfile = resolveProfile(Side::Source, currentProfileId(Side::Source));
    const auto dstProfile = resolveProfile(Side::Target, currentProfileId(Side::Target));
    if (!srcProfile) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法开始比对"), QStringLiteral("请先选择源端连接。"));
        return;
    }
    if (!dstProfile) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法开始比对"), QStringLiteral("请先选择目标端连接。"));
        return;
    }

    const quesail::ConnectionProfile scopedSrc = scopedProfileForSide(Side::Source, *srcProfile);
    const quesail::ConnectionProfile scopedDst = scopedProfileForSide(Side::Target, *dstProfile);
    const quesail::CatalogNode srcScope = currentScopeNode(Side::Source);
    const quesail::CatalogNode dstScope = currentScopeNode(Side::Target);

    quesail::SchemaDataCompareOptions options;
    options.tableOptions.caseInsensitiveStrings = caseInsensitiveCheck_->isChecked();
    options.tableOptions.nullEqualsEmpty = nullEqualsEmptyCheck_->isChecked();
    options.tableOptions.trimStrings = trimStringsCheck_->isChecked();
    options.maxRowsPerTable = maxRowsSpin_ ? maxRowsSpin_->value() : 10000;
    options.skipTablesWithoutPrimaryKey = !skipNoPkCheck_ || skipNoPkCheck_->isChecked();
    if (tableFilterInput_) {
        for (const QString &part : tableFilterInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const QString t = part.trimmed();
            if (!t.isEmpty())
                options.includedTables.append(t);
        }
    }

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    lastSourceProfile_ = scopedSrc;
    lastTargetProfile_ = scopedDst;
    lastSourceScope_ = srcScope;
    lastTargetScope_ = dstScope;
    generatedStatements_.clear();
    generatedRollback_ = {};
    schemaSyncBundle_ = {};
    activeSchemaTableIndex_ = -1;
    sqlPreview_->setSourceSql({});
    rollbackPreview_->setSourceSql({});
    schemaProgressBar_->setRange(0, 0);
    schemaProgressBar_->setValue(0);
    schemaProgressBar_->setFormat(quesail::trText(QStringLiteral("正在扫描表列表")));
    schemaProgressBar_->setVisible(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在扫描表列表")));
    updateActionStates();

    struct JobResult {
        std::optional<quesail::SchemaDataCompareResult> data;
        QString error;
    };
    auto out = std::make_shared<JobResult>();
    const QString scopeTitle = formatScopeLabel(scopedSrc, srcScope) + QStringLiteral(" ↔ ") +
                               formatScopeLabel(scopedDst, dstScope);
    const auto tracked = quesail::ui::trackBackgroundTask(
        this, buildBackgroundTaskSpec(QStringLiteral("整库数据比对"), scopeTitle), cancel);
    QPointer<DataComparePane> guard(this);

    auto progressCb = [guard](const quesail::SchemaDataCompareProgress &p) {
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, p] {
                if (!guard || !guard->busy_)
                    return;
                if (p.totalTables > 0) {
                    guard->schemaProgressBar_->setRange(0, p.totalTables);
                    guard->schemaProgressBar_->setValue(p.completedTables);
                    const QString text = p.currentTable.isEmpty()
                                             ? p.phase
                                             : quesail::trText(QStringLiteral("正在比对 (%1/%2): %3"))
                                                   .arg(p.completedTables + 1)
                                                   .arg(p.totalTables)
                                                   .arg(p.currentTable);
                    guard->schemaProgressBar_->setFormat(text);
                    guard->statusLabel_->setText(text);
                } else if (!p.phase.isEmpty()) {
                    guard->schemaProgressBar_->setRange(0, 0);
                    guard->schemaProgressBar_->setFormat(p.phase);
                    guard->statusLabel_->setText(p.phase);
                }
            },
            Qt::QueuedConnection);
    };

    auto *thread = quesail::ui::createGuardedThread(
        "schema-data-compare",
        [scopedSrc, srcScope, scopedDst, dstScope, options, progressCb, cancel, out] {
            out->data = quesail::compareSchemaData(
                scopedSrc, srcScope, scopedDst, dstScope, options, progressCb, cancel);
        },
        [out](const QString &err) { out->error = err; });

    connect(thread, &QThread::finished, this, [guard, out, cancel, tracked] {
        if (!guard)
            return;
        guard->busy_ = false;
        guard->activeCancel_.reset();
        guard->schemaProgressBar_->setVisible(false);

        if (!out->error.isEmpty()) {
            tracked->finish({{}, out->error, {}, {}, false, {}});
            quesail::ui::setStatusLabelText(guard->statusLabel_, QStringLiteral("整库比对失败"), quesail::ui::StatusTone::Error);
            quesail::ui::MessageDialog::warning(guard, QStringLiteral("整库数据比对失败"), out->error);
            guard->updateActionStates();
            return;
        }
        if (!out->data || out->data->cancelled || cancel->load()) {
            tracked->finish({QStringLiteral("比对已停止"), {}, {}, {}, true, {}});
            quesail::ui::setStatusLabelText(guard->statusLabel_, QStringLiteral("比对已停止"), quesail::ui::StatusTone::Warning);
            guard->updateActionStates();
            return;
        }

        guard->schemaResult_ = std::move(*out->data);
        guard->schemaRowChecked_.clear();
        guard->schemaRowChecked_.resize(guard->schemaResult_.tables.size());
        for (int i = 0; i < int(guard->schemaResult_.tables.size()); ++i) {
            const auto &tbl = guard->schemaResult_.tables.at(i);
            QVector<bool> checks(tbl.detail.diffs.size(), false);
            for (int r = 0; r < int(tbl.detail.diffs.size()); ++r)
                checks[r] = (tbl.detail.diffs.at(r).kind != quesail::DataRowDiffKind::Identical);
            guard->schemaRowChecked_[i] = std::move(checks);
        }

        guard->schemaSummaryModel_->setResult(&guard->schemaResult_);
        guard->updateSchemaFilterButtons();
        guard->updateSchemaStatsSummary();

        // Auto-select first table with diffs, otherwise row 0.
        int preferredTable = -1;
        for (int i = 0; i < int(guard->schemaResult_.tables.size()); ++i) {
            if (tableCanSync(guard->schemaResult_.tables.at(i))) {
                preferredTable = i;
                break;
            }
        }
        if (preferredTable < 0 && !guard->schemaResult_.tables.isEmpty())
            preferredTable = 0;
        if (preferredTable >= 0) {
            const int visRow = guard->schemaSummaryModel_->visibleRowForTableIndex(preferredTable);
            if (visRow >= 0)
                guard->schemaSummaryTable_->selectRow(visRow);
        } else {
            guard->onSchemaSummarySelectionChanged();
        }

        const QString summary = guard->schemaResult_.warnings.isEmpty()
                                    ? guard->schemaStatsLabel_->text()
                                    : guard->schemaResult_.warnings.join(QStringLiteral("；"));
        tracked->finish({summary, {}, {}, {}, false, {}});
        guard->statusLabel_->setText(summary);
        guard->updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::generateSchemaSyncSql() {
    if (!lastTargetProfile_ || !schemaSummaryModel_)
        return;
    saveActiveSchemaRowChecks();

    const QVector<int> checkedTables = schemaSummaryModel_->selectedTableIndexes();
    if (checkedTables.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("生成同步 SQL"),
                                                QStringLiteral("请先在表级汇总中勾选至少一张存在差异的表。"));
        return;
    }

    QVector<quesail::SchemaDataSyncSelection> selections;
    for (int tableIdx : checkedTables) {
        if (tableIdx < 0 || tableIdx >= int(schemaResult_.tables.size()))
            continue;
        const auto &tbl = schemaResult_.tables.at(tableIdx);
        QVector<int> rowIdxs;
        const auto checks = schemaRowChecked_.value(tableIdx);
        for (int r = 0; r < int(tbl.detail.diffs.size()); ++r) {
            if (checks.value(r, true) && tbl.detail.diffs.at(r).kind != quesail::DataRowDiffKind::Identical)
                rowIdxs.append(r);
        }
        if (rowIdxs.isEmpty())
            continue;
        quesail::SchemaDataSyncSelection sel;
        sel.tableIndex = tableIdx;
        sel.diffIndexes = std::move(rowIdxs);
        selections.append(std::move(sel));
    }

    if (selections.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("生成同步 SQL"),
                                                QStringLiteral("所选表没有已勾选的差异行。"));
        return;
    }

    try {
        schemaSyncBundle_ = quesail::generateSchemaDataSyncBundle(
            *lastTargetProfile_, schemaResult_, selections);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("生成同步 SQL 失败"),
                                            QString::fromUtf8(e.what()));
        return;
    }

    generatedStatements_ = schemaSyncBundle_.forwardStatements;
    generatedRollback_ = {};
    generatedRollback_.rollbackStatements = schemaSyncBundle_.rollbackStatements;
    generatedRollback_.preChangeBackupStatements = schemaSyncBundle_.preChangeBackupStatements;
    generatedRollback_.rollbackScript = schemaSyncBundle_.rollbackScript;
    generatedRollback_.riskWarnings = schemaSyncBundle_.warnings;

    QString preview;
    const int limit = qMin(int(generatedStatements_.size()), kMaxPreviewStatements);
    for (int i = 0; i < limit; ++i)
        preview += generatedStatements_.at(i) + QStringLiteral(";\n");
    if (generatedStatements_.size() > kMaxPreviewStatements) {
        preview += quesail::trText(QStringLiteral("-- 预览已截断，仅显示前 %1 条，共 %2 条语句；导出或执行将包含全部语句。\n"))
                       .arg(kMaxPreviewStatements)
                       .arg(generatedStatements_.size());
    }
    sqlPreview_->setDatabaseKind(lastTargetProfile_->driver);
    rollbackPreview_->setDatabaseKind(lastTargetProfile_->driver);
    sqlPreview_->setSourceSql(preview);
    rollbackPreview_->setSourceSql(generatedRollback_.rollbackScript);
    statusLabel_->setText(
        quesail::trText(QStringLiteral("已按外键顺序生成 %1 张表的 %2 条同步 SQL 与 %3 条回滚语句"))
            .arg(schemaSyncBundle_.syncedTableCount)
            .arg(generatedStatements_.size())
            .arg(schemaSyncBundle_.rollbackStatements.size()));
    updateActionStates();
}

void DataComparePane::applySchemaSyncSql() {
    if (busy_ || generatedStatements_.isEmpty() || !lastTargetProfile_)
        return;
    const auto targetProfile = resolveProfile(Side::Target, lastTargetProfile_->id);
    if (!targetProfile) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("执行同步"),
                                            QStringLiteral("无法获取目标连接的认证凭据。"));
        return;
    }
    if (targetProfile->readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("执行同步"),
                                            QStringLiteral("目标连接处于只读模式，无法执行同步。"));
        return;
    }

    const quesail::ConnectionProfile scopedTarget = scopedProfileForSide(Side::Target, *targetProfile);
    const QString targetDesc = formatScopeLabel(scopedTarget, lastTargetScope_);
    const auto answer = quesail::ui::MessageDialog::question(
        this, QStringLiteral("确认批量执行同步"),
        quesail::trText(QStringLiteral("确认向目标库/模式 %1 执行 %2 张表的 %3 条同步 SQL 语句？\n语句已按外键拓扑顺序排列（INSERT/UPDATE 先父后子，DELETE 先子后父），按每批 %4 条事务提交。"))
            .arg(targetDesc)
            .arg(schemaSyncBundle_.syncedTableCount)
            .arg(generatedStatements_.size())
            .arg(kDefaultSyncBatchSize),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    const QStringList statements = generatedStatements_;
    statusLabel_->setText(QStringLiteral("正在批量执行同步 SQL"));
    updateActionStates();

    auto out = std::make_shared<quesail::DataSyncApplyResult>();
    QPointer<DataComparePane> guard(this);
    auto *thread = quesail::ui::createGuardedThread(
        "schema-data-sync",
        [scopedTarget, statements, cancel, out] {
            *out = quesail::applyDataSyncSql(scopedTarget, statements, kDefaultSyncBatchSize, cancel);
        },
        [out](const QString &err) { out->error = err; });

    connect(thread, &QThread::finished, this, [guard, out] {
        if (!guard)
            return;
        guard->busy_ = false;
        guard->activeCancel_.reset();
        guard->updateActionStates();

        if (out->cancelled) {
            quesail::ui::setStatusLabelText(guard->statusLabel_, quesail::trText(QStringLiteral("同步已取消（已提交 %1 条%2）"))
                                             .arg(out->appliedStatements)
                                             .arg(out->rolledBack ? QStringLiteral("，当前批次已回滚") : QString()), quesail::ui::StatusTone::Warning);
            return;
        }
        if (!out->error.isEmpty()) {
            quesail::ui::setStatusLabelText(guard->statusLabel_, quesail::trText(QStringLiteral("同步失败（已提交 %1 条）")).arg(out->appliedStatements), quesail::ui::StatusTone::Error);
            quesail::ui::MessageDialog::warning(
                guard, QStringLiteral("执行同步失败"),
                quesail::trText(QStringLiteral("%1\n已提交语句：%2 条；未提交批次：%3"))
                    .arg(out->error)
                    .arg(out->appliedStatements)
                    .arg(out->rolledBack ? QStringLiteral("已回滚") : QStringLiteral("未回滚")));
            return;
        }
        quesail::ui::setStatusLabelText(guard->statusLabel_, quesail::trText(QStringLiteral("批量同步完成：已执行 %1 条语句")).arg(out->appliedStatements), quesail::ui::StatusTone::Success);
        quesail::ui::MessageDialog::information(
            guard, QStringLiteral("批量同步完成"),
            quesail::trText(QStringLiteral("已成功执行 %1 条同步语句。可点击“开始比对”重新校验。")).arg(out->appliedStatements));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::exportSchemaChangeReport() {
    if (!lastTargetProfile_ || schemaResult_.tables.isEmpty())
        return;
    const auto context = quesail::ui::exportContext(*lastTargetProfile_, lastTargetScope_.database,
                                                    lastTargetScope_.schema);
    const QString scopeName = lastTargetScope_.schema.isEmpty()
                                  ? lastTargetScope_.database
                                  : lastTargetScope_.schema;
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出整库数据比对报告"), context,
        quesail::trText(QStringLiteral("整库数据比对-%1")).arg(scopeName.isEmpty() ? QStringLiteral("report") : scopeName),
        QStringLiteral("Markdown 报告 (*.md)"));
    if (path.isEmpty())
        return;

    const QString srcLabel = lastSourceProfile_ ? formatScopeLabel(*lastSourceProfile_, lastSourceScope_) : QString{};
    const QString dstLabel = formatScopeLabel(*lastTargetProfile_, lastTargetScope_);
    const QString content = quesail::formatSchemaDataCompareReportMarkdown(
        schemaResult_, srcLabel, dstLabel, generatedStatements_.isEmpty() ? nullptr : &schemaSyncBundle_);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出报告失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出报告失败"),
                                            quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出整库比对报告：%1")).arg(QFileInfo(path).fileName()));
}

int DataComparePane::checkedSchemaTableCount() const {
    return schemaSummaryModel_ ? schemaSummaryModel_->checkedTableCount() : 0;
}
