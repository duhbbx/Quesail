#include "data_compare_pane.hpp"
#include "background_job.hpp"
#include "task_tracker.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "quesail/table_design.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <stdexcept>

namespace {

constexpr int kMaxPreviewCellChars = 256;
constexpr int kMaxTooltipCellChars = 2048;
constexpr int kMaxPreviewStatements = 5000;
constexpr int kDefaultSyncBatchSize = 200;

QString formatCellValue(const QVariant &value, int maxChars) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    QString text;
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        text = QStringLiteral("0x") + QString::fromLatin1(bytes.left(maxChars / 2).toHex());
        if (bytes.size() * 2 + 2 > maxChars)
            text += QStringLiteral("…");
        return text;
    }
    text = value.toString();
    if (text.size() > maxChars)
        return text.left(maxChars) + QStringLiteral("…");
    return text;
}

QString diffKindLabel(quesail::DataRowDiffKind kind) {
    switch (kind) {
    case quesail::DataRowDiffKind::Identical:
        return QStringLiteral("一致");
    case quesail::DataRowDiffKind::OnlyInSource:
        return QStringLiteral("仅源端");
    case quesail::DataRowDiffKind::OnlyInTarget:
        return QStringLiteral("仅目标");
    case quesail::DataRowDiffKind::Different:
        return QStringLiteral("差异");
    }
    return {};
}

QString scopeDisplayName(const quesail::CatalogNode &node) {
    if (!node.name.isEmpty())
        return node.name;
    if (!node.schema.isEmpty())
        return node.schema;
    return node.database;
}

QString tableDisplayName(const quesail::CatalogNode &node, const quesail::CatalogNode &scope) {
    if (!node.schema.isEmpty() && scope.kind != QLatin1String("schema") &&
        node.schema != QLatin1String("main")) {
        return node.schema + QLatin1Char('.') + node.object;
    }
    return node.object;
}

QVector<quesail::CatalogNode> collectTablesFromScope(quesail::Database &db,
                                                     const quesail::ConnectionProfile &profile,
                                                     const quesail::CatalogNode &scopeNode,
                                                     const quesail::Cancellation &cancel) {
    QVector<quesail::CatalogNode> tables;
    const auto top = quesail::loadCatalog(db, profile, scopeNode, cancel);
    if (cancel && cancel->load())
        return tables;
    if (!top.error.isEmpty())
        throw std::runtime_error(top.error.toStdString());

    auto collectFromFolder = [&](const quesail::CatalogNode &folder) {
        const auto res = quesail::loadCatalog(db, profile, folder, cancel);
        if (cancel && cancel->load())
            return;
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        for (const auto &item : res.nodes) {
            if (item.kind == QLatin1String("table"))
                tables.append(item);
        }
    };

    bool foundTablesFolder = false;
    QVector<quesail::CatalogNode> schemaNodes;
    for (const auto &node : top.nodes) {
        if (node.kind == QLatin1String("tables")) {
            foundTablesFolder = true;
            collectFromFolder(node);
        } else if (node.kind == QLatin1String("table")) {
            tables.append(node);
        } else if (node.kind == QLatin1String("schema") &&
                   !quesail::isSystemCatalogNode(profile.driver, node)) {
            schemaNodes.append(node);
        }
    }

    if (!foundTablesFolder && !schemaNodes.isEmpty()) {
        std::stable_sort(schemaNodes.begin(), schemaNodes.end(),
                         [](const auto &a, const auto &b) {
                             auto rank = [](const quesail::CatalogNode &n) {
                                 if (n.schema.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0 ||
                                     n.schema.compare(QStringLiteral("dbo"), Qt::CaseInsensitive) == 0)
                                     return 0;
                                 return 1;
                             };
                             return rank(a) < rank(b);
                         });
        for (const auto &schema : schemaNodes) {
            if (cancel && cancel->load())
                break;
            const auto schemaChildren = quesail::loadCatalog(db, profile, schema, cancel);
            if (!schemaChildren.error.isEmpty())
                continue;
            for (const auto &child : schemaChildren.nodes) {
                if (cancel && cancel->load())
                    break;
                if (child.kind == QLatin1String("tables"))
                    collectFromFolder(child);
                else if (child.kind == QLatin1String("table"))
                    tables.append(child);
            }
        }
    }

    std::sort(tables.begin(), tables.end(), [](const auto &a, const auto &b) {
        const int s = a.schema.compare(b.schema, Qt::CaseInsensitive);
        if (s != 0)
            return s < 0;
        return a.object.compare(b.object, Qt::CaseInsensitive) < 0;
    });
    return tables;
}

QString joinDataSqlStatements(const QStringList &stmts, int maxCount = -1) {
    if (stmts.isEmpty())
        return {};
    const int limit = (maxCount > 0) ? qMin(stmts.size(), maxCount) : stmts.size();
    QString out;
    for (int i = 0; i < limit; ++i) {
        QString s = stmts.at(i).trimmed();
        if (s.isEmpty())
            continue;
        if (!s.endsWith(QLatin1Char(';')))
            s.append(QLatin1Char(';'));
        out += s + QLatin1Char('\n');
    }
    if (maxCount > 0 && stmts.size() > maxCount) {
        out += quesail::trText(QStringLiteral("-- 预览已截断，仅显示前 %1 条，共 %2 条语句。\n"))
                   .arg(maxCount)
                   .arg(stmts.size());
    }
    return out.trimmed();
}

void appendUniqueDataWarning(QStringList &warnings, const QString &item) {
    const QString trimmed = item.trimmed();
    if (!trimmed.isEmpty() && !warnings.contains(trimmed))
        warnings.append(trimmed);
}

QString formatCatalogTableLabel(const quesail::CatalogNode &node) {
    if (node.object.isEmpty())
        return {};
    if (!node.schema.isEmpty())
        return node.schema + QLatin1Char('.') + node.object;
    if (!node.database.isEmpty())
        return node.database + QLatin1Char('.') + node.object;
    return node.object;
}

} // namespace

class DataComparePane::DiffTableModel final : public QAbstractTableModel {
public:
    explicit DiffTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setResult(const quesail::DataCompareResult *result) {
        beginResetModel();
        result_ = result;
        checked_.clear();
        visibleRows_.clear();
        if (result_) {
            checked_.resize(result_->diffs.size());
            for (int i = 0; i < result_->diffs.size(); ++i)
                checked_[i] = (result_->diffs[i].kind != quesail::DataRowDiffKind::Identical);
        }
        rebuildVisibleRows();
        endResetModel();
    }

    void setFilter(DiffFilter filter) {
        if (filter_ == filter)
            return;
        beginResetModel();
        filter_ = filter;
        rebuildVisibleRows();
        endResetModel();
    }

    void setVisibleChecked(bool checked) {
        if (!result_ || visibleRows_.isEmpty())
            return;
        for (int diffIdx : visibleRows_) {
            if (result_->diffs[diffIdx].kind != quesail::DataRowDiffKind::Identical)
                checked_[diffIdx] = checked;
        }
        if (rowCount() > 0) {
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
        }
    }

    QVector<int> selectedDiffIndexes() const {
        QVector<int> out;
        if (!result_)
            return out;
        for (int i = 0; i < result_->diffs.size(); ++i) {
            if (checked_.value(i) && result_->diffs[i].kind != quesail::DataRowDiffKind::Identical)
                out.append(i);
        }
        return out;
    }

    int checkedDiffCount() const {
        int count = 0;
        if (!result_)
            return 0;
        for (int i = 0; i < result_->diffs.size(); ++i) {
            if (checked_.value(i) && result_->diffs[i].kind != quesail::DataRowDiffKind::Identical)
                ++count;
        }
        return count;
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        if (parent.isValid() || !result_)
            return 0;
        return visibleRows_.size();
    }

    int diffIndexForVisibleRow(int visibleRow) const {
        if (visibleRow < 0 || visibleRow >= visibleRows_.size())
            return -1;
        return visibleRows_.at(visibleRow);
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        if (parent.isValid() || !result_)
            return 0;
        return result_->columns.isEmpty() ? 0 : result_->columns.size() + 2;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole || !result_)
            return {};
        if (section == 0)
            return quesail::trText(QStringLiteral("状态"));
        if (section == 1)
            return quesail::trText(QStringLiteral("键"));
        const int colIdx = section - 2;
        if (colIdx >= 0 && colIdx < result_->columns.size())
            return result_->columns[colIdx];
        return {};
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid() || !result_ || index.row() >= visibleRows_.size())
            return Qt::NoItemFlags;
        Qt::ItemFlags base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0) {
            const int diffIdx = visibleRows_[index.row()];
            if (result_->diffs[diffIdx].kind != quesail::DataRowDiffKind::Identical)
                base |= Qt::ItemIsUserCheckable;
        }
        return base;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (!index.isValid() || !result_ || index.row() >= visibleRows_.size())
            return false;
        if (index.column() == 0 && role == Qt::CheckStateRole) {
            const int diffIdx = visibleRows_[index.row()];
            if (result_->diffs[diffIdx].kind == quesail::DataRowDiffKind::Identical)
                return false;
            checked_[diffIdx] = (value.toInt() == Qt::Checked);
            emit dataChanged(index, index, {Qt::CheckStateRole});
            return true;
        }
        return false;
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || !result_ || index.row() >= visibleRows_.size())
            return {};
        const int diffIdx = visibleRows_[index.row()];
        const quesail::DataRowDiff &diff = result_->diffs[diffIdx];
        const int col = index.column();
        const int dataCol = col - 2;
        const bool isChangedCell = (diff.kind == quesail::DataRowDiffKind::Different &&
                                    dataCol >= 0 && diff.changedColumns.contains(dataCol));

        if (role == Qt::CheckStateRole && col == 0) {
            if (diff.kind == quesail::DataRowDiffKind::Identical)
                return {};
            return checked_.value(diffIdx) ? Qt::Checked : Qt::Unchecked;
        }

        if (role == Qt::DisplayRole) {
            if (col == 0)
                return diffKindLabel(diff.kind);
            if (col == 1) {
                QStringList parts;
                for (int k = 0; k < result_->keyColumns.size(); ++k) {
                    parts.append(result_->keyColumns[k] + QLatin1Char('=') +
                                 formatCellValue(diff.keyValues.value(k), 64));
                }
                return parts.join(QStringLiteral(", "));
            }
            if (dataCol < 0 || dataCol >= result_->columns.size())
                return {};
            switch (diff.kind) {
            case quesail::DataRowDiffKind::Identical:
            case quesail::DataRowDiffKind::OnlyInSource:
                return formatCellValue(diff.sourceValues.value(dataCol), kMaxPreviewCellChars);
            case quesail::DataRowDiffKind::OnlyInTarget:
                return formatCellValue(diff.targetValues.value(dataCol), kMaxPreviewCellChars);
            case quesail::DataRowDiffKind::Different: {
                const QString src = formatCellValue(diff.sourceValues.value(dataCol), kMaxPreviewCellChars);
                if (!isChangedCell)
                    return src;
                const QString dst = formatCellValue(diff.targetValues.value(dataCol), kMaxPreviewCellChars);
                return src + QStringLiteral(" -> ") + dst;
            }
            }
        }

        if (role == Qt::ToolTipRole) {
            if (dataCol < 0 || dataCol >= result_->columns.size())
                return {};
            if (diff.kind == quesail::DataRowDiffKind::Different) {
                return quesail::trText(QStringLiteral("源端: %1\n目标: %2"))
                    .arg(formatCellValue(diff.sourceValues.value(dataCol), kMaxTooltipCellChars),
                         formatCellValue(diff.targetValues.value(dataCol), kMaxTooltipCellChars));
            }
            const QVariant &v = (diff.kind == quesail::DataRowDiffKind::OnlyInTarget)
                ? diff.targetValues.value(dataCol)
                : diff.sourceValues.value(dataCol);
            return formatCellValue(v, kMaxTooltipCellChars);
        }

        if (role == Qt::BackgroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            switch (diff.kind) {
            case quesail::DataRowDiffKind::OnlyInSource:
                return QColor(p.badgeDevBg);
            case quesail::DataRowDiffKind::OnlyInTarget:
                return QColor(p.badgeProdBg);
            case quesail::DataRowDiffKind::Different:
                return QColor(isChangedCell ? p.badgeStagingBg : p.badgeTestBg);
            case quesail::DataRowDiffKind::Identical:
                return QColor(p.bgSurface);
            }
        }

        if (role == Qt::ForegroundRole) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            if (col == 0) {
                switch (diff.kind) {
                case quesail::DataRowDiffKind::OnlyInSource:
                    return QColor(p.badgeDevFg);
                case quesail::DataRowDiffKind::OnlyInTarget:
                    return QColor(p.badgeProdFg);
                case quesail::DataRowDiffKind::Different:
                    return QColor(p.badgeTestFg);
                case quesail::DataRowDiffKind::Identical:
                    return QColor(p.textMuted);
                }
            }
            if (isChangedCell)
                return QColor(p.badgeStagingFg);
            if (diff.kind == quesail::DataRowDiffKind::Identical)
                return QColor(p.textSecondary);
            return QColor(p.textPrimary);
        }

        if (role == Qt::FontRole && (col == 0 || isChangedCell)) {
            QFont font;
            font.setBold(true);
            return font;
        }

        return {};
    }

private:
    void rebuildVisibleRows() {
        visibleRows_.clear();
        if (!result_)
            return;
        visibleRows_.reserve(result_->diffs.size());
        for (int i = 0; i < result_->diffs.size(); ++i) {
            const auto kind = result_->diffs[i].kind;
            bool include = false;
            switch (filter_) {
            case DiffFilter::AllDiffs:
                include = (kind != quesail::DataRowDiffKind::Identical);
                break;
            case DiffFilter::OnlyInSource:
                include = (kind == quesail::DataRowDiffKind::OnlyInSource);
                break;
            case DiffFilter::OnlyInTarget:
                include = (kind == quesail::DataRowDiffKind::OnlyInTarget);
                break;
            case DiffFilter::Different:
                include = (kind == quesail::DataRowDiffKind::Different);
                break;
            case DiffFilter::Identical:
                include = (kind == quesail::DataRowDiffKind::Identical);
                break;
            }
            if (include)
                visibleRows_.append(i);
        }
    }

    const quesail::DataCompareResult *result_ = nullptr;
    QVector<bool> checked_;
    QVector<int> visibleRows_;
    DiffFilter filter_ = DiffFilter::AllDiffs;
};

DataComparePane::DataComparePane(
    const QVector<quesail::ConnectionProfile> *profiles,
    std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
    QWidget *parent)
    : WorkspacePane(parent), profiles_(profiles), authenticate_(std::move(authenticate)) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("dataComparePane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // 1. Top configuration card
    auto *topCard = new QFrame(this);
    quesail::ui::styleCardPanel(topCard);
    auto *topLayout = new QVBoxLayout(topCard);
    topLayout->setContentsMargins(12, 10, 12, 10);
    topLayout->setSpacing(8);

    auto *endpointGrid = new QGridLayout;
    endpointGrid->setHorizontalSpacing(8);
    endpointGrid->setVerticalSpacing(6);

    auto *sourceBadge = quesail::ui::makeBadgeLabel(QStringLiteral("源端"), QStringLiteral("dev"), topCard);
    sourceConnection_ = new quesail::ui::Select(topCard);
    sourceScope_ = new quesail::ui::Select(topCard);
    sourceTable_ = new quesail::ui::Select(topCard);
    sourceConnection_->setMinimumWidth(180);
    sourceScope_->setMinimumWidth(150);
    sourceTable_->setMinimumWidth(200);
    sourceConnection_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    sourceScope_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    sourceTable_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    auto *targetBadge = quesail::ui::makeBadgeLabel(QStringLiteral("目标"), QStringLiteral("prod"), topCard);
    targetConnection_ = new quesail::ui::Select(topCard);
    targetScope_ = new quesail::ui::Select(topCard);
    targetTable_ = new quesail::ui::Select(topCard);
    targetConnection_->setMinimumWidth(180);
    targetScope_->setMinimumWidth(150);
    targetTable_->setMinimumWidth(200);
    targetConnection_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    targetScope_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    targetTable_->setSearchMode(quesail::ui::Select::SearchMode::Always);

    endpointGrid->addWidget(sourceBadge, 0, 0);
    endpointGrid->addWidget(sourceConnection_, 0, 1);
    endpointGrid->addWidget(sourceScope_, 0, 2);
    endpointGrid->addWidget(sourceTable_, 0, 3);
    endpointGrid->addWidget(targetBadge, 1, 0);
    endpointGrid->addWidget(targetConnection_, 1, 1);
    endpointGrid->addWidget(targetScope_, 1, 2);
    endpointGrid->addWidget(targetTable_, 1, 3);
    endpointGrid->setColumnStretch(1, 2);
    endpointGrid->setColumnStretch(2, 2);
    endpointGrid->setColumnStretch(3, 3);
    topLayout->addLayout(endpointGrid);

    auto *optionsRow = new QHBoxLayout;
    optionsRow->setSpacing(10);
    auto *keyLabel = new QLabel(QStringLiteral("比对键列"), topCard);
    keyColumnsInput_ = new quesail::ui::TextInput(topCard);
    keyColumnsInput_->setPlaceholderText(QStringLiteral("逗号分隔（留空自动识别主键）"));
    keyColumnsInput_->setMinimumWidth(210);

    caseInsensitiveCheck_ = new quesail::ui::CheckBox(QStringLiteral("忽略大小写"), topCard);
    nullEqualsEmptyCheck_ = new quesail::ui::CheckBox(QStringLiteral("NULL 等同空串"), topCard);
    trimStringsCheck_ = new quesail::ui::CheckBox(QStringLiteral("忽略前后空格"), topCard);

    compareButton_ = new quesail::ui::Button(QStringLiteral("开始比对"), QStringLiteral("startDataCompare"),
                                            quesail::ui::QuickActionIcon::Compare, topCard);
    compareButton_->setProperty("primary", true);
    stopButton_ = new quesail::ui::Button(QStringLiteral("停止"), QStringLiteral("stopDataCompare"),
                                         quesail::ui::QuickActionIcon::Stop, topCard);
    stopButton_->setObjectName(QStringLiteral("stopQuery"));

    optionsRow->addWidget(keyLabel);
    optionsRow->addWidget(keyColumnsInput_, 1);
    optionsRow->addWidget(caseInsensitiveCheck_);
    optionsRow->addWidget(nullEqualsEmptyCheck_);
    optionsRow->addWidget(trimStringsCheck_);
    optionsRow->addStretch();
    optionsRow->addWidget(compareButton_);
    optionsRow->addWidget(stopButton_);
    topLayout->addLayout(optionsRow);
    root->addWidget(topCard);

    // 2. Filter bar & stats summary
    filterBar_ = new QWidget(this);
    filterBar_->setObjectName(QStringLiteral("dataCompareFilterBar"));
    auto *filterRow = new QHBoxLayout(filterBar_);
    filterRow->setContentsMargins(2, 2, 2, 2);
    filterRow->setSpacing(6);

    filterGroup_ = new QButtonGroup(this);
    filterGroup_->setExclusive(true);

    auto makeFilterBtn = [&](const QString &label, DiffFilter filter) {
        auto *btn = new quesail::ui::Button(label, QString(), filterBar_);
        btn->setCheckable(true);
        filterGroup_->addButton(btn);
        filterRow->addWidget(btn);
        connect(btn, &QToolButton::clicked, this, [this, filter] { applyFilter(filter); });
        return btn;
    };

    filterAllDiffs_ = makeFilterBtn(QStringLiteral("全部差异"), DiffFilter::AllDiffs);
    filterOnlySource_ = makeFilterBtn(QStringLiteral("仅源端 (新增)"), DiffFilter::OnlyInSource);
    filterOnlyTarget_ = makeFilterBtn(QStringLiteral("仅目标 (删除)"), DiffFilter::OnlyInTarget);
    filterDifferent_ = makeFilterBtn(QStringLiteral("值不同 (更新)"), DiffFilter::Different);
    filterIdentical_ = makeFilterBtn(QStringLiteral("一致"), DiffFilter::Identical);
    filterAllDiffs_->setChecked(true);

    selectAllButton_ = new quesail::ui::Button(QStringLiteral("全选"), QString(), filterBar_);
    deselectAllButton_ = new quesail::ui::Button(QStringLiteral("取消全选"), QString(), filterBar_);
    toggleSideBySideButton_ = new quesail::ui::Button(QStringLiteral("左右对比"), QStringLiteral("toggleSideBySideDiff"),
                                                      quesail::ui::QuickActionIcon::Compare, filterBar_);
    toggleSideBySideButton_->setCheckable(true);
    toggleSideBySideButton_->setChecked(true);
    toggleSideBySideButton_->setToolTip(QStringLiteral("展开或收起选中差异行的源端/目标端左右字段对比"));
    filterRow->addSpacing(8);
    filterRow->addWidget(selectAllButton_);
    filterRow->addWidget(deselectAllButton_);
    filterRow->addWidget(toggleSideBySideButton_);
    filterRow->addStretch();

    statsLabel_ = new QLabel(QStringLiteral("请选择源端与目标端表后开始比对"), filterBar_);
    statsLabel_->setObjectName(QStringLiteral("muted"));
    filterRow->addWidget(statsLabel_);
    root->addWidget(filterBar_);

    // 3. Center diff table + bottom SQL preview in splitter
    auto *splitter = new QSplitter(Qt::Vertical, this);

    diffModel_ = new DiffTableModel(this);
    diffTable_ = new QTableView(splitter);
    diffTable_->setModel(diffModel_);
    diffTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diffTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    diffTable_->setWordWrap(false);
    diffTable_->setAlternatingRowColors(false);
    diffTable_->verticalHeader()->setDefaultSectionSize(24);
    diffTable_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    diffTable_->horizontalHeader()->setStretchLastSection(true);
    splitter->addWidget(diffTable_);

    sideBySidePanel_ = new QFrame(splitter);
    sideBySidePanel_->setObjectName(QStringLiteral("dataCompareSideBySidePanel"));
    quesail::ui::styleCardPanel(sideBySidePanel_);
    auto *sideLayout = new QVBoxLayout(sideBySidePanel_);
    sideLayout->setContentsMargins(10, 8, 10, 8);
    sideLayout->setSpacing(6);

    auto *sideHeader = new QHBoxLayout;
    sideHeader->setSpacing(8);
    auto *sideTitle = new QLabel(QStringLiteral("行左右差异对比"), sideBySidePanel_);
    sideTitle->setObjectName(QStringLiteral("sectionTitle"));
    sideBySideSummary_ = new quesail::ui::SingleLineStatusLabel(QStringLiteral("选择上方差异行以查看源端与目标端字段对照"), sideBySidePanel_);
    sideBySideSummary_->setObjectName(QStringLiteral("muted"));
    onlyChangedFieldsCheck_ = new quesail::ui::CheckBox(QStringLiteral("仅显示差异字段"), sideBySidePanel_);
    onlyChangedFieldsCheck_->setObjectName(QStringLiteral("dataCompareOnlyChangedFields"));
    sideHeader->addWidget(sideTitle);
    sideHeader->addWidget(sideBySideSummary_, 1);
    sideHeader->addWidget(onlyChangedFieldsCheck_);
    sideLayout->addLayout(sideHeader);

    sideBySideTable_ = new QTableWidget(0, 4, sideBySidePanel_);
    sideBySideTable_->setObjectName(QStringLiteral("dataCompareSideBySideTable"));
    sideBySideTable_->setHorizontalHeaderLabels(
        {QStringLiteral("字段"), QStringLiteral("状态"), QStringLiteral("源端 (Source)"), QStringLiteral("目标 (Target)")});
    sideBySideTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sideBySideTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    sideBySideTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    sideBySideTable_->setWordWrap(false);
    sideBySideTable_->setAlternatingRowColors(false);
    sideBySideTable_->verticalHeader()->hide();
    sideBySideTable_->verticalHeader()->setDefaultSectionSize(24);
    sideBySideTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive); sideBySideTable_->setColumnWidth(0, 140);
    sideBySideTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive); sideBySideTable_->setColumnWidth(1, 88);
    sideBySideTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    sideBySideTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    sideLayout->addWidget(sideBySideTable_, 1);
    splitter->addWidget(sideBySidePanel_);

    auto *bottomCard = new QFrame(splitter);
    quesail::ui::styleCardPanel(bottomCard);
    auto *bottomLayout = new QVBoxLayout(bottomCard);
    bottomLayout->setContentsMargins(10, 8, 10, 8);
    bottomLayout->setSpacing(6);

    auto *sqlActionsRow = new QHBoxLayout;
    sqlActionsRow->setSpacing(6);
    auto *sqlTitle = new QLabel(QStringLiteral("同步 SQL 预览"), bottomCard);
    sqlTitle->setObjectName(QStringLiteral("sectionTitle"));
    statusLabel_ = new quesail::ui::SingleLineStatusLabel(bottomCard);
    statusLabel_->setObjectName(QStringLiteral("muted"));

    generateSqlButton_ = new quesail::ui::Button(QStringLiteral("生成同步 SQL"), QStringLiteral("generateSyncSql"),
                                                 quesail::ui::QuickActionIcon::Query, bottomCard);
    copySqlButton_ = new quesail::ui::Button(QStringLiteral("复制 SQL"), QStringLiteral("copySyncSql"),
                                             quesail::ui::QuickActionIcon::Copy, bottomCard);
    exportSqlButton_ = new quesail::ui::Button(QStringLiteral("导出 SQL"), QStringLiteral("exportSyncSql"),
                                               quesail::ui::QuickActionIcon::Export, bottomCard);
    applySyncButton_ = new quesail::ui::Button(QStringLiteral("执行同步"), QStringLiteral("applyDataSyncSql"),
                                               quesail::ui::QuickActionIcon::Run, bottomCard);
    applySyncButton_->setProperty("primary", true);

    sqlActionsRow->addWidget(sqlTitle);
    sqlActionsRow->addSpacing(8);
    sqlActionsRow->addWidget(statusLabel_, 1);
    sqlActionsRow->addWidget(generateSqlButton_);
    sqlActionsRow->addWidget(copySqlButton_);
    sqlActionsRow->addWidget(exportSqlButton_);
    sqlActionsRow->addWidget(applySyncButton_);
    bottomLayout->addLayout(sqlActionsRow);

    auto *rollbackActionsRow = new QHBoxLayout;
    rollbackActionsRow->setSpacing(6);
    copyRollbackButton_ = new quesail::ui::Button(QStringLiteral("复制回滚 SQL"), QStringLiteral("copyDataRollbackSql"),
                                                  quesail::ui::QuickActionIcon::Copy, bottomCard);
    exportRollbackButton_ = new quesail::ui::Button(QStringLiteral("导出回滚 SQL"), QStringLiteral("exportDataRollbackSql"),
                                                    quesail::ui::QuickActionIcon::Export, bottomCard);
    exportReportButton_ = new quesail::ui::Button(QStringLiteral("导出审查报告"), QStringLiteral("exportDataChangeReport"),
                                                  quesail::ui::QuickActionIcon::Export, bottomCard);
    rollbackActionsRow->addStretch();
    rollbackActionsRow->addWidget(copyRollbackButton_);
    rollbackActionsRow->addWidget(exportRollbackButton_);
    rollbackActionsRow->addWidget(exportReportButton_);
    bottomLayout->addLayout(rollbackActionsRow);

    previewTabs_ = new QTabWidget(bottomCard);
    previewTabs_->setObjectName(QStringLiteral("dataComparePreviewTabs"));

    sqlPreview_ = new QPlainTextEdit(previewTabs_);
    sqlPreview_->setObjectName(QStringLiteral("dataSyncSqlPreview"));
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setLineWrapMode(QPlainTextEdit::NoWrap);
    sqlPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreview_->setPlaceholderText(QStringLiteral("勾选需要同步的行后，点击“生成同步 SQL”预览脚本"));

    rollbackPreview_ = new QPlainTextEdit(previewTabs_);
    rollbackPreview_->setObjectName(QStringLiteral("dataRollbackSqlPreview"));
    rollbackPreview_->setReadOnly(true);
    rollbackPreview_->setLineWrapMode(QPlainTextEdit::NoWrap);
    rollbackPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    rollbackPreview_->setPlaceholderText(QStringLiteral("生成同步 SQL 时将同步生成变更前快照备份与逆向回滚脚本"));

    previewTabs_->addTab(sqlPreview_, QStringLiteral("正向同步 SQL"));
    previewTabs_->addTab(rollbackPreview_, QStringLiteral("逆向回滚 SQL"));
    bottomLayout->addWidget(previewTabs_, 1);

    splitter->addWidget(bottomCard);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setStretchFactor(2, 2);
    root->addWidget(splitter, 1);

    applyThemeStyles();
    quesail::ui::bindThemeRefresh(this, [this] { applyThemeStyles(); });
    populateConnections();
    updateActionStates();

    connect(sourceConnection_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { onConnectionChanged(Side::Source); });
    connect(targetConnection_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { onConnectionChanged(Side::Target); });
    connect(sourceScope_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { onScopeChanged(Side::Source); });
    connect(targetScope_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { onScopeChanged(Side::Target); });

    connect(sourceTable_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { updateActionStates(); });
    connect(targetTable_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { updateActionStates(); });

    connect(compareButton_, &QToolButton::clicked, this, &DataComparePane::startCompare);
    connect(stopButton_, &QToolButton::clicked, this, &DataComparePane::stopOperation);
    connect(selectAllButton_, &QToolButton::clicked, this, [this] { selectVisibleRows(true); });
    connect(deselectAllButton_, &QToolButton::clicked, this, [this] { selectVisibleRows(false); });
    connect(generateSqlButton_, &QToolButton::clicked, this, &DataComparePane::generateSyncSql);
    connect(copySqlButton_, &QToolButton::clicked, this, &DataComparePane::copySql);
    connect(exportSqlButton_, &QToolButton::clicked, this, &DataComparePane::exportSql);
    connect(copyRollbackButton_, &QToolButton::clicked, this, &DataComparePane::copyRollbackSql);
    connect(exportRollbackButton_, &QToolButton::clicked, this, &DataComparePane::exportRollbackSql);
    connect(exportReportButton_, &QToolButton::clicked, this, &DataComparePane::exportChangeReport);
    connect(applySyncButton_, &QToolButton::clicked, this, &DataComparePane::applySyncSql);
    connect(diffModel_, &QAbstractItemModel::dataChanged, this, [this] {
        generatedStatements_.clear();
        generatedRollback_ = {};
        sqlPreview_->clear();
        rollbackPreview_->clear();
        updateActionStates();
    });
    connect(diffModel_, &QAbstractItemModel::modelReset, this, [this] {
        if (diffModel_->rowCount() > 0 && !diffTable_->currentIndex().isValid())
            diffTable_->selectRow(0);
        refreshSideBySideDiff();
    });
    connect(diffTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) { refreshSideBySideDiff(); });
    connect(onlyChangedFieldsCheck_, &QCheckBox::toggled, this, [this] { refreshSideBySideDiff(); });
    connect(toggleSideBySideButton_, &QToolButton::toggled, this, [this](bool visible) {
        sideBySidePanel_->setVisible(visible);
        if (visible)
            refreshSideBySideDiff();
    });
}

DataComparePane::~DataComparePane() {
    if (sourceLoadCancel_)
        sourceLoadCancel_->store(true);
    if (targetLoadCancel_)
        targetLoadCancel_->store(true);
    if (activeCancel_)
        activeCancel_->store(true);
}

void DataComparePane::populateConnections() {
    const QSignalBlocker blockSrc(sourceConnection_);
    const QSignalBlocker blockDst(targetConnection_);

    sourceConnection_->clear();
    targetConnection_->clear();
    sourceConnection_->addItem(QStringLiteral("选择源连接"));
    targetConnection_->addItem(QStringLiteral("选择目标连接"));

    if (!profiles_)
        return;
    for (const auto &profile : *profiles_) {
        if (quesail::isNonDatabaseConnection(profile.driver) || quesail::isCommandDatabase(profile.driver))
            continue;
        const QIcon icon = quesail::ui::connectionListIcon(profile.driver);
        const QString label = profile.name.isEmpty() ? profile.database : profile.name;
        sourceConnection_->addItem(icon, label, profile.id);
        targetConnection_->addItem(icon, label, profile.id);
    }
}

QString DataComparePane::currentProfileId(Side side) const {
    auto *combo = (side == Side::Source) ? sourceConnection_ : targetConnection_;
    return combo->currentData().toString();
}

quesail::CatalogNode DataComparePane::currentTableNode(Side side) const {
    auto *combo = (side == Side::Source) ? sourceTable_ : targetTable_;
    const QVariant data = combo->currentData();
    return data.canConvert<quesail::CatalogNode>() ? data.value<quesail::CatalogNode>() : quesail::CatalogNode{};
}

std::optional<quesail::ConnectionProfile> DataComparePane::resolveProfile(Side side, const QString &profileId) {
    if (profileId.isEmpty())
        return std::nullopt;
    auto &cached = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_;
    if (cached && cached->id == profileId)
        return cached;
    if (authenticate_) {
        auto auth = authenticate_(profileId);
        if (auth) {
            cached = *auth;
            return cached;
        }
        return std::nullopt;
    }
    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (p.id == profileId) {
                cached = p;
                return cached;
            }
        }
    }
    return std::nullopt;
}

void DataComparePane::onConnectionChanged(Side side) {
    auto *scopeCombo = (side == Side::Source) ? sourceScope_ : targetScope_;
    auto *tableCombo = (side == Side::Source) ? sourceTable_ : targetTable_;
    auto &authProfile = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_;
    auto &loadCancel = (side == Side::Source) ? sourceLoadCancel_ : targetLoadCancel_;

    if (loadCancel)
        loadCancel->store(true);
    authProfile.reset();

    {
        const QSignalBlocker blockScope(scopeCombo);
        const QSignalBlocker blockTable(tableCombo);
        scopeCombo->clear();
        tableCombo->clear();
    }

    const QString id = currentProfileId(side);
    if (id.isEmpty()) {
        updateActionStates();
        return;
    }

    const auto profile = resolveProfile(side, id);
    if (!profile) {
        statusLabel_->setText(QStringLiteral("未提供连接凭据，无法加载数据库对象"));
        updateActionStates();
        return;
    }

    loadScopesForSide(side, *profile);
    updateActionStates();
}

void DataComparePane::loadScopesForSide(Side side, const quesail::ConnectionProfile &profile) {
    auto &gen = (side == Side::Source) ? sourceScopeGen_ : targetScopeGen_;
    const quint64 requestGen = ++gen;

    auto &loadCancel = (side == Side::Source) ? sourceLoadCancel_ : targetLoadCancel_;
    if (loadCancel)
        loadCancel->store(true);
    loadCancel = quesail::cancellation();
    const auto cancel = loadCancel;

    auto *scopeCombo = (side == Side::Source) ? sourceScope_ : targetScope_;
    scopeCombo->clear();
    scopeCombo->addItem(QStringLiteral("正在加载库/模式"));
    scopeCombo->setEnabled(false);

    struct ScopesResult {
        QVector<quesail::CatalogNode> scopes;
        QString error;
        bool cancelled = false;
    };
    auto result = std::make_shared<ScopesResult>();

    auto *thread = QThread::create([profile, cancel, result] {
        try {
            auto db = quesail::connectDatabase(profile);
            quesail::CatalogNode root;
            root.kind = QStringLiteral("connection");
            root.database = profile.database;
            const auto catalog = quesail::loadCatalog(*db, profile, root, cancel);
            if (catalog.cancelled || cancel->load()) {
                result->cancelled = true;
                return;
            }
            if (!catalog.error.isEmpty()) {
                result->error = catalog.error;
                return;
            }
            for (const auto &node : catalog.nodes) {
                if ((node.kind == QLatin1String("database") || node.kind == QLatin1String("schema")) &&
                    !quesail::isSystemCatalogNode(profile.driver, node)) {
                    result->scopes.append(node);
                }
            }
        } catch (const std::exception &e) {
            result->error = QString::fromUtf8(e.what());
        } catch (...) {
            result->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });

    connect(thread, &QThread::finished, this, [this, side, requestGen, profile, result] {
        const quint64 currentGen = (side == Side::Source) ? sourceScopeGen_ : targetScopeGen_;
        if (requestGen != currentGen)
            return;

        auto *scopeCombo = (side == Side::Source) ? sourceScope_ : targetScope_;
        scopeCombo->setEnabled(true);
        {
            const QSignalBlocker blocker(scopeCombo);
            scopeCombo->clear();
            if (result->cancelled)
                return;
            if (!result->error.isEmpty()) {
                statusLabel_->setText(quesail::trText(QStringLiteral("加载库/模式失败：%1")).arg(result->error));
                updateActionStates();
                return;
            }
            int preferredIdx = 0;
            for (int i = 0; i < result->scopes.size(); ++i) {
                const auto &node = result->scopes[i];
                const QString label = scopeDisplayName(node);
                scopeCombo->addItem(quesail::ui::objectIcon(node.kind), label, QVariant::fromValue(node));
                if (!profile.database.isEmpty() &&
                    (node.database == profile.database || label == profile.database)) {
                    preferredIdx = i;
                }
            }
            if (scopeCombo->count() > 0)
                scopeCombo->setCurrentIndex(preferredIdx);
        }
        onScopeChanged(side);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::onScopeChanged(Side side) {
    auto *scopeCombo = (side == Side::Source) ? sourceScope_ : targetScope_;
    auto *tableCombo = (side == Side::Source) ? sourceTable_ : targetTable_;
    tableCombo->clear();

    const QVariant data = scopeCombo->currentData();
    if (!data.canConvert<quesail::CatalogNode>()) {
        updateActionStates();
        return;
    }
    const auto scopeNode = data.value<quesail::CatalogNode>();
    const auto profile = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_;
    if (!profile) {
        updateActionStates();
        return;
    }

    loadTablesForSide(side, *profile, scopeNode);
    updateActionStates();
}

void DataComparePane::loadTablesForSide(Side side, const quesail::ConnectionProfile &profile,
                                        const quesail::CatalogNode &scopeNode) {
    auto &gen = (side == Side::Source) ? sourceTableGen_ : targetTableGen_;
    const quint64 requestGen = ++gen;

    auto &loadCancel = (side == Side::Source) ? sourceLoadCancel_ : targetLoadCancel_;
    if (loadCancel)
        loadCancel->store(true);
    loadCancel = quesail::cancellation();
    const auto cancel = loadCancel;

    auto *tableCombo = (side == Side::Source) ? sourceTable_ : targetTable_;
    tableCombo->clear();
    tableCombo->addItem(QStringLiteral("正在加载表"));
    tableCombo->setEnabled(false);

    struct TablesResult {
        QVector<quesail::CatalogNode> tables;
        QString error;
        bool cancelled = false;
    };
    auto result = std::make_shared<TablesResult>();

    auto *thread = QThread::create([profile, scopeNode, cancel, result] {
        try {
            const auto scoped = quesail::scopeDatabase(profile, scopeNode);
            auto db = quesail::connectDatabase(scoped);
            result->tables = collectTablesFromScope(*db, scoped, scopeNode, cancel);
            if (cancel->load())
                result->cancelled = true;
        } catch (const std::exception &e) {
            result->error = QString::fromUtf8(e.what());
        } catch (...) {
            result->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });

    connect(thread, &QThread::finished, this, [this, side, requestGen, scopeNode, result] {
        const quint64 currentGen = (side == Side::Source) ? sourceTableGen_ : targetTableGen_;
        if (requestGen != currentGen)
            return;

        auto *tableCombo = (side == Side::Source) ? sourceTable_ : targetTable_;
        tableCombo->setEnabled(true);
        const QSignalBlocker blocker(tableCombo);
        tableCombo->clear();
        if (result->cancelled)
            return;
        if (!result->error.isEmpty()) {
            statusLabel_->setText(quesail::trText(QStringLiteral("加载表失败：%1")).arg(result->error));
            updateActionStates();
            return;
        }
        const QIcon tableIcon = quesail::ui::objectIcon(QStringLiteral("table"));
        for (const auto &node : result->tables)
            tableCombo->addItem(tableIcon, tableDisplayName(node, scopeNode), QVariant::fromValue(node));
        updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::startCompare() {
    if (busy_)
        return;

    const auto srcProfile = resolveProfile(Side::Source, currentProfileId(Side::Source));
    const auto dstProfile = resolveProfile(Side::Target, currentProfileId(Side::Target));
    const auto srcTable = currentTableNode(Side::Source);
    const auto dstTable = currentTableNode(Side::Target);

    if (!srcProfile || srcTable.object.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法开始比对"), QStringLiteral("请先选择源端连接和表。"));
        return;
    }
    if (!dstProfile || dstTable.object.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法开始比对"), QStringLiteral("请先选择目标端连接和表。"));
        return;
    }

    quesail::DataCompareOptions options;
    options.caseInsensitiveStrings = caseInsensitiveCheck_->isChecked();
    options.nullEqualsEmpty = nullEqualsEmptyCheck_->isChecked();
    options.trimStrings = trimStringsCheck_->isChecked();
    const QString rawKeys = keyColumnsInput_->text().trimmed();
    if (!rawKeys.isEmpty()) {
        for (const QString &part : rawKeys.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            const QString trimmed = part.trimmed();
            if (!trimmed.isEmpty())
                options.keyColumns.append(trimmed);
        }
    }

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    lastSourceProfile_ = *srcProfile;
    lastSourceTable_ = srcTable;
    lastTargetProfile_ = *dstProfile;
    lastTargetTable_ = dstTable;
    generatedStatements_.clear();
    generatedRollback_ = {};
    sqlPreview_->clear();
    rollbackPreview_->clear();
    statusLabel_->setText(QStringLiteral("正在比对表数据"));
    updateActionStates();

    struct JobResult {
        std::optional<quesail::DataCompareResult> data;
        QString error;
    };
    auto out = std::make_shared<JobResult>();
    const auto tracked = quesail::ui::trackBackgroundTask(this, buildBackgroundTaskSpec(QStringLiteral("数据比对"), srcTable.object + QStringLiteral(" ↔ ") + dstTable.object), cancel);
    auto *thread = QThread::create([srcProfile = *srcProfile, srcTable, dstProfile = *dstProfile, dstTable, options, cancel, out] {
        try { out->data = quesail::compareTableData(srcProfile, srcTable, dstProfile, dstTable, options, cancel); }
        catch (const std::exception &e) { out->error = QString::fromUtf8(e.what()); }
        catch (...) { out->error = quesail::trText(QStringLiteral("未知内部异常")); }
    });
    connect(thread, &QThread::finished, this, [this, out, cancel, tracked] {
        busy_ = false; activeCancel_.reset();
        if (!out->error.isEmpty()) {
            tracked->finish({{}, out->error, {}, {}, false, {}});
            statusLabel_->setText(QStringLiteral("比对失败")); quesail::ui::MessageDialog::warning(this, QStringLiteral("数据比对失败"), out->error); updateActionStates(); return;
        }
        if (!out->data || out->data->cancelled || cancel->load()) {
            tracked->finish({QStringLiteral("比对已停止"), {}, {}, {}, true, {}});
            statusLabel_->setText(QStringLiteral("比对已停止")); updateActionStates(); return;
        }
        compareResult_ = std::move(*out->data);
        diffModel_->setResult(&compareResult_);
        if (diffModel_->rowCount() <= 200) diffTable_->resizeColumnsToContents(); // perf-allow: capped at <=200 rows
        if (diffModel_->columnCount() > 1) diffTable_->setColumnWidth(1, qMin(240, qMax(110, diffTable_->columnWidth(1))));
        updateFilterButtons(); updateStatsSummary();
        const QString summary = !compareResult_.warnings.isEmpty() ? compareResult_.warnings.join(QStringLiteral("；"))
            : quesail::trText(QStringLiteral("比对完成，比对键：%1")).arg(compareResult_.keyColumns.join(QStringLiteral(", ")));
        tracked->finish({summary, {}, {}, {}, false, {}});
        statusLabel_->setText(summary); updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::stopOperation() {
    if (activeCancel_)
        activeCancel_->store(true);
    statusLabel_->setText(QStringLiteral("正在停止"));
}

void DataComparePane::applyFilter(DiffFilter filter) {
    currentFilter_ = filter;
    diffModel_->setFilter(filter);
    updateActionStates();
}

void DataComparePane::selectVisibleRows(bool checked) {
    diffModel_->setVisibleChecked(checked);
    generatedStatements_.clear();
    generatedRollback_ = {};
    sqlPreview_->clear();
    rollbackPreview_->clear();
    updateActionStates();
}

void DataComparePane::generateSyncSql() {
    if (!lastTargetProfile_ || lastTargetTable_.object.isEmpty())
        return;
    const QVector<int> selected = diffModel_->selectedDiffIndexes();
    if (selected.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("生成同步 SQL"),
                                                QStringLiteral("请先在比对结果中勾选至少一条差异记录。"));
        return;
    }

    try {
        generatedStatements_ = quesail::generateDataSyncSql(*lastTargetProfile_, lastTargetTable_,
                                                            compareResult_, selected, false);
        generatedRollback_ = buildRollbackPlan(*lastTargetProfile_, lastTargetTable_,
                                               compareResult_, selected, generatedStatements_);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("生成同步 SQL 失败"),
                                            QString::fromUtf8(e.what()));
        return;
    }

    if (generatedStatements_.isEmpty()) {
        generatedRollback_ = {};
        sqlPreview_->clear();
        rollbackPreview_->clear();
        statusLabel_->setText(QStringLiteral("没有需要生成的同步语句"));
        updateActionStates();
        return;
    }

    QString preview;
    const int limit = qMin(generatedStatements_.size(), kMaxPreviewStatements);
    for (int i = 0; i < limit; ++i)
        preview += generatedStatements_[i] + QStringLiteral(";\n");
    if (generatedStatements_.size() > kMaxPreviewStatements) {
        preview += quesail::trText(QStringLiteral("-- 预览已截断，仅显示前 %1 条，共 %2 条语句；导出或执行将包含全部语句。\n"))
                       .arg(kMaxPreviewStatements)
                       .arg(generatedStatements_.size());
    }
    sqlPreview_->setPlainText(preview);
    rollbackPreview_->setPlainText(generatedRollback_.rollbackScript);
    statusLabel_->setText(quesail::trText(QStringLiteral("已生成 %1 条同步 SQL 语句与 %2 条逆向回滚语句"))
                              .arg(generatedStatements_.size())
                              .arg(generatedRollback_.rollbackStatements.size()));
    updateActionStates();
}

void DataComparePane::copySql() {
    if (generatedStatements_.isEmpty())
        return;
    QString fullSql;
    for (const QString &stmt : generatedStatements_)
        fullSql += stmt + QStringLiteral(";\n");
    QApplication::clipboard()->setText(fullSql);
    statusLabel_->setText(quesail::trText(QStringLiteral("已复制 %1 条 SQL 语句到剪贴板")).arg(generatedStatements_.size()));
}

void DataComparePane::exportSql() {
    if (generatedStatements_.isEmpty() || !lastTargetProfile_)
        return;

    const auto context = quesail::ui::exportContext(*lastTargetProfile_, lastTargetTable_.database,
                                                    lastTargetTable_.schema);
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出同步 SQL"), context,
        quesail::trText(QStringLiteral("数据同步-%1")).arg(lastTargetTable_.object), QStringLiteral("SQL (*.sql)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出同步 SQL 失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }

    for (const QString &stmt : generatedStatements_) {
        const QByteArray line = (stmt + QStringLiteral(";\n")).toUtf8();
        if (file.write(line) != line.size()) {
            file.cancelWriting();
            quesail::ui::MessageDialog::warning(this, QStringLiteral("导出同步 SQL 失败"),
                                                quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
            return;
        }
    }
    if (!file.commit()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出同步 SQL 失败"),
                                            quesail::trText(QStringLiteral("保存文件失败：%1")).arg(file.errorString()));
        return;
    }

    statusLabel_->setText(quesail::trText(QStringLiteral("已导出 SQL 到：%1")).arg(QFileInfo(path).fileName()));
}

void DataComparePane::copyRollbackSql() {
    if (generatedRollback_.rollbackScript.trimmed().isEmpty())
        return;
    QApplication::clipboard()->setText(generatedRollback_.rollbackScript);
    statusLabel_->setText(quesail::trText(QStringLiteral("已复制逆向回滚脚本（%1 条回滚语句）到剪贴板"))
                              .arg(generatedRollback_.rollbackStatements.size()));
}

void DataComparePane::exportRollbackSql() {
    if (generatedRollback_.rollbackScript.trimmed().isEmpty() || !lastTargetProfile_)
        return;

    const auto context = quesail::ui::exportContext(*lastTargetProfile_, lastTargetTable_.database,
                                                    lastTargetTable_.schema);
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出逆向回滚 SQL"), context,
        quesail::trText(QStringLiteral("数据回滚-%1")).arg(lastTargetTable_.object), QStringLiteral("SQL (*.sql)"));
    if (path.isEmpty())
        return;

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出逆向回滚 SQL 失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray bytes = generatedRollback_.rollbackScript.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出逆向回滚 SQL 失败"),
                                            quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出逆向回滚 SQL 到：%1")).arg(QFileInfo(path).fileName()));
}

void DataComparePane::exportChangeReport() {
    if (generatedStatements_.isEmpty() || !lastTargetProfile_)
        return;

    const auto context = quesail::ui::exportContext(*lastTargetProfile_, lastTargetTable_.database,
                                                    lastTargetTable_.schema);
    QString selectedFilter;
    const QString path = quesail::ui::chooseExportFile(
        this, QStringLiteral("导出数据变更审查报告"), context,
        quesail::trText(QStringLiteral("数据变更审查报告-%1")).arg(lastTargetTable_.object),
        QStringLiteral("HTML 变更审查报告 (*.html);;Markdown 变更审查报告 (*.md)"),
        &selectedFilter);
    if (path.isEmpty())
        return;

    ChangeReviewReportInput reportInput;
    if (lastSourceProfile_) {
        reportInput.sourceLabel = lastSourceProfile_->name.isEmpty() ? lastSourceProfile_->database : lastSourceProfile_->name;
        reportInput.sourceDriver = lastSourceProfile_->driver;
    }
    reportInput.targetLabel = lastTargetProfile_->name.isEmpty() ? lastTargetProfile_->database : lastTargetProfile_->name;
    reportInput.targetDriver = lastTargetProfile_->driver;
    reportInput.targetEnvironment = lastTargetProfile_->environment;
    reportInput.sourceTableLabel = formatCatalogTableLabel(lastSourceTable_);
    reportInput.targetTableLabel = formatCatalogTableLabel(lastTargetTable_);
    reportInput.keyColumns = compareResult_.keyColumns;
    reportInput.totalRows = compareResult_.diffs.size();
    reportInput.onlyInSourceCount = compareResult_.onlyInSourceCount;
    reportInput.onlyInTargetCount = compareResult_.onlyInTargetCount;
    reportInput.differentCount = compareResult_.differentCount;
    reportInput.identicalCount = compareResult_.identicalCount;
    reportInput.selectedRowsCount = diffModel_->checkedDiffCount();
    reportInput.truncated = compareResult_.truncated;
    reportInput.forwardStatements = generatedStatements_;
    reportInput.rollbackPlan = generatedRollback_;
    reportInput.generatedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    const bool isMarkdown = path.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive) ||
                            selectedFilter.contains(QStringLiteral("Markdown"), Qt::CaseInsensitive);
    const QString content = isMarkdown
                                ? formatChangeReviewMarkdown(reportInput)
                                : formatChangeReviewHtml(reportInput);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出变更审查报告失败"),
                                            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    const QByteArray bytes = content.toUtf8();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出变更审查报告失败"),
                                            quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出变更审查报告到：%1")).arg(QFileInfo(path).fileName()));
}

void DataComparePane::applySyncSql() {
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

    const QString targetName = (targetProfile->name.isEmpty() ? targetProfile->database : targetProfile->name) +
                               QStringLiteral(" · ") + lastTargetTable_.object;
    const auto answer = quesail::ui::MessageDialog::question(
        this, QStringLiteral("确认执行同步"),
        quesail::trText(QStringLiteral("确认向目标表 %1 执行 %2 条同步 SQL 语句？\n语句将按每批 %3 条在事务中提交，单批失败将自动回滚。"))
            .arg(targetName)
            .arg(generatedStatements_.size())
            .arg(kDefaultSyncBatchSize),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;

    busy_ = true;
    activeCancel_ = quesail::cancellation();
    const auto cancel = activeCancel_;
    const QStringList statements = generatedStatements_;
    statusLabel_->setText(QStringLiteral("正在执行同步 SQL"));
    updateActionStates();

    auto out = std::make_shared<quesail::DataSyncApplyResult>();
    auto *thread = quesail::ui::createGuardedThread(
        "data-compare",
        [profile = *targetProfile, statements, cancel, out] {
            *out = quesail::applyDataSyncSql(profile, statements, kDefaultSyncBatchSize, cancel);
        },
        [out](const QString &err) { out->error = err; });

    connect(thread, &QThread::finished, this, [this, out] {
        busy_ = false;
        activeCancel_.reset();
        updateActionStates();

        if (out->cancelled) {
            statusLabel_->setText(quesail::trText(QStringLiteral("同步已取消（已提交 %1 条%2）"))
                                      .arg(out->appliedStatements)
                                      .arg(out->rolledBack ? QStringLiteral("，当前批次已回滚") : QString()));
            return;
        }
        if (!out->error.isEmpty()) {
            statusLabel_->setText(quesail::trText(QStringLiteral("同步失败（已提交 %1 条）")).arg(out->appliedStatements));
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("执行同步失败"),
                quesail::trText(QStringLiteral("%1\n已提交语句：%2 条；未提交批次：%3"))
                    .arg(out->error)
                    .arg(out->appliedStatements)
                    .arg(out->rolledBack ? QStringLiteral("已回滚") : QStringLiteral("未回滚")));
            return;
        }

        statusLabel_->setText(quesail::trText(QStringLiteral("同步完成：已执行 %1 条语句")).arg(out->appliedStatements));
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("同步完成"),
            quesail::trText(QStringLiteral("已成功执行 %1 条同步语句。可点击“开始比对”验证目标表数据。")).arg(out->appliedStatements));
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::updateFilterButtons() {
    const int allDiffs = compareResult_.onlyInSourceCount + compareResult_.onlyInTargetCount +
                         compareResult_.differentCount;
    filterAllDiffs_->setText(quesail::trText(QStringLiteral("全部差异 (%1)")).arg(allDiffs));
    filterOnlySource_->setText(quesail::trText(QStringLiteral("仅源端 (新增) (%1)")).arg(compareResult_.onlyInSourceCount));
    filterOnlyTarget_->setText(quesail::trText(QStringLiteral("仅目标 (删除) (%1)")).arg(compareResult_.onlyInTargetCount));
    filterDifferent_->setText(quesail::trText(QStringLiteral("值不同 (更新) (%1)")).arg(compareResult_.differentCount));
    filterIdentical_->setText(quesail::trText(QStringLiteral("一致 (%1)")).arg(compareResult_.identicalCount));
}

void DataComparePane::updateStatsSummary() {
    const int total = compareResult_.diffs.size();
    const int diffTotal = compareResult_.onlyInSourceCount + compareResult_.onlyInTargetCount +
                          compareResult_.differentCount;
    QString text = quesail::trText(QStringLiteral("共 %1 行：新增 %2，删除 %3，更新 %4，一致 %5"))
                       .arg(total)
                       .arg(compareResult_.onlyInSourceCount)
                       .arg(compareResult_.onlyInTargetCount)
                       .arg(compareResult_.differentCount)
                       .arg(compareResult_.identicalCount);
    if (diffTotal == 0 && total > 0)
        text += QStringLiteral("（数据一致）");
    if (compareResult_.truncated)
        text += QStringLiteral("（结果已截断）");
    statsLabel_->setText(text);
}

void DataComparePane::applyThemeStyles() {
    if (!filterBar_)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    filterBar_->setStyleSheet(QStringLiteral(
        "QWidget#dataCompareFilterBar QToolButton:checked { background:%1; border:1px solid %2; color:%3; font-weight:600; }")
                                  .arg(p.bgSelected, p.borderFocus, p.textPrimary));
}

void DataComparePane::updateActionStates() {
    const bool hasSource = !currentProfileId(Side::Source).isEmpty() && !currentTableNode(Side::Source).object.isEmpty();
    const bool hasTarget = !currentProfileId(Side::Target).isEmpty() && !currentTableNode(Side::Target).object.isEmpty();
    const bool hasChecked = diffModel_->checkedDiffCount() > 0;
    const bool hasSql = !generatedStatements_.isEmpty();
    const bool hasRollback = !generatedRollback_.rollbackScript.trimmed().isEmpty();
    const bool hasVisibleRows = diffModel_->rowCount() > 0 && currentFilter_ != DiffFilter::Identical;

    sourceConnection_->setEnabled(!busy_);
    sourceScope_->setEnabled(!busy_ && sourceScope_->count() > 0);
    sourceTable_->setEnabled(!busy_ && sourceTable_->count() > 0);
    targetConnection_->setEnabled(!busy_);
    targetScope_->setEnabled(!busy_ && targetScope_->count() > 0);
    targetTable_->setEnabled(!busy_ && targetTable_->count() > 0);
    keyColumnsInput_->setEnabled(!busy_);
    caseInsensitiveCheck_->setEnabled(!busy_);
    nullEqualsEmptyCheck_->setEnabled(!busy_);
    trimStringsCheck_->setEnabled(!busy_);

    compareButton_->setEnabled(!busy_ && hasSource && hasTarget);
    stopButton_->setEnabled(busy_);

    selectAllButton_->setEnabled(!busy_ && hasVisibleRows);
    deselectAllButton_->setEnabled(!busy_ && hasVisibleRows);
    generateSqlButton_->setEnabled(!busy_ && hasChecked);
    copySqlButton_->setEnabled(!busy_ && hasSql);
    exportSqlButton_->setEnabled(!busy_ && hasSql);
    copyRollbackButton_->setEnabled(!busy_ && hasRollback);
    exportRollbackButton_->setEnabled(!busy_ && hasRollback);
    exportReportButton_->setEnabled(!busy_ && hasSql);
    applySyncButton_->setEnabled(!busy_ && hasSql);
}

DataComparePane::SyncRollbackPlan DataComparePane::buildRollbackPlan(
    const quesail::ConnectionProfile &target,
    const quesail::CatalogNode &targetTable,
    const quesail::DataCompareResult &result,
    const QVector<int> &selectedDiffIndexes,
    const QStringList &forwardStatements) {
    SyncRollbackPlan plan;
    if (selectedDiffIndexes.isEmpty() && forwardStatements.isEmpty())
        return plan;

    const QString schema = targetTable.schema.trimmed().isEmpty()
                               ? targetTable.database.trimmed()
                               : targetTable.schema.trimmed();

    if (!forwardStatements.isEmpty()) {
        const QString boundedForward = joinDataSqlStatements(forwardStatements, 2000);
        const auto policyEval = quesail::evaluateSqlPolicy(
            target.driver, target.environment, boundedForward,
            quesail::defaultEnterpriseSqlPolicyRuleSet());
        if (!policyEval.violations.isEmpty()) {
            appendUniqueDataWarning(plan.riskWarnings, policyEval.summary);
            const int maxViolations = qMin(policyEval.violations.size(), 10);
            for (int i = 0; i < maxViolations; ++i) {
                const auto &v = policyEval.violations.at(i);
                appendUniqueDataWarning(plan.riskWarnings,
                                        quesail::trText(QStringLiteral("策略预检 [%1]: %2"))
                                            .arg(v.ruleId, v.reason));
            }
        }
    }

    bool hasDeletesOrUpdates = false;
    int deleteCount = 0;
    int updateCount = 0;
    int insertCount = 0;
    for (const QString &stmt : forwardStatements) {
        const QString upper = stmt.trimmed().left(16).toUpper();
        if (upper.startsWith(QLatin1String("DELETE"))) {
            hasDeletesOrUpdates = true;
            ++deleteCount;
        } else if (upper.startsWith(QLatin1String("UPDATE"))) {
            hasDeletesOrUpdates = true;
            ++updateCount;
        } else if (upper.startsWith(QLatin1String("INSERT"))) {
            ++insertCount;
        }
    }

    if (hasDeletesOrUpdates && !targetTable.object.trimmed().isEmpty()) {
        const QString qualTable = quesail::tableQualifiedName(target, targetTable);
        const auto tablePlan = quesail::buildPreChangeRollbackPlan(
            target.driver, schema, QStringLiteral("DELETE FROM %1;").arg(qualTable));
        if (tablePlan.supported && !tablePlan.snapshotBackupSql.trimmed().isEmpty())
            plan.preChangeBackupStatements.append(tablePlan.snapshotBackupSql.trimmed());
    }

    int probedStatements = 0;
    for (const QString &stmt : forwardStatements) {
        if (probedStatements >= 12)
            break;
        const QString upper = stmt.trimmed().left(16).toUpper();
        if (!upper.startsWith(QLatin1String("DELETE")) && !upper.startsWith(QLatin1String("UPDATE")))
            continue;
        ++probedStatements;
        const auto prePlan = quesail::buildPreChangeRollbackPlan(target.driver, schema, stmt);
        for (const QString &w : prePlan.warnings) {
            if (!w.contains(QStringLiteral("请确认回滚语句中的关联主键列")))
                appendUniqueDataWarning(plan.riskWarnings, w);
        }
    }

    if (deleteCount > 0) {
        appendUniqueDataWarning(plan.riskWarnings,
                                quesail::trText(QStringLiteral("正向同步包含 %1 条 DELETE 删除语句，建议先执行变更前快照备份。"))
                                    .arg(deleteCount));
    }
    if (updateCount > 0) {
        appendUniqueDataWarning(plan.riskWarnings,
                                quesail::trText(QStringLiteral("正向同步包含 %1 条 UPDATE 更新语句，逆向回滚脚本已按主键精确恢复目标行原值。"))
                                    .arg(updateCount));
    }

    if (!selectedDiffIndexes.isEmpty() && !targetTable.object.trimmed().isEmpty()) {
        try {
            plan.rollbackStatements = quesail::generateDataSyncSql(
                target, targetTable, result, selectedDiffIndexes, true);
        } catch (const std::exception &e) {
            appendUniqueDataWarning(plan.riskWarnings,
                                    quesail::trText(QStringLiteral("生成逆向回滚 DML 失败：%1"))
                                        .arg(QString::fromUtf8(e.what())));
        }
    }

    QStringList scriptParts;
    scriptParts << QStringLiteral("-- ======================================================================");
    scriptParts << QStringLiteral("-- Quesail 数据同步逆向回滚脚本");
    scriptParts << quesail::trText(QStringLiteral("-- 目标表: %1 | 正向语句: %2 (INSERT %3 / UPDATE %4 / DELETE %5) | 回滚语句: %6 条"))
                       .arg(formatCatalogTableLabel(targetTable))
                       .arg(forwardStatements.size())
                       .arg(insertCount)
                       .arg(updateCount)
                       .arg(deleteCount)
                       .arg(plan.rollbackStatements.size());
    scriptParts << QStringLiteral("-- ======================================================================");

    if (!plan.riskWarnings.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [风险提示]");
        for (const QString &w : plan.riskWarnings)
            scriptParts << QStringLiteral("--   * %1").arg(w);
    }

    if (!plan.preChangeBackupStatements.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [阶段 1: 变更前整表快照备份 SQL（执行正向 UPDATE/DELETE 前建议先运行）]");
        for (const QString &bk : plan.preChangeBackupStatements)
            scriptParts << bk;
    }

    if (!plan.rollbackStatements.isEmpty()) {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- [阶段 2: 逐行逆向回滚 DML]");
        for (const QString &stmt : plan.rollbackStatements) {
            QString s = stmt.trimmed();
            if (!s.isEmpty()) {
                if (!s.endsWith(QLatin1Char(';')))
                    s.append(QLatin1Char(';'));
                scriptParts << s;
            }
        }
    } else {
        scriptParts << QStringLiteral("");
        scriptParts << QStringLiteral("-- (未生成可执行的逆向回滚 DML 语句)");
    }

    plan.rollbackScript = scriptParts.join(QLatin1Char('\n'));
    return plan;
}

QString DataComparePane::formatChangeReviewMarkdown(const ChangeReviewReportInput &input) {
    const QString ts = input.generatedAtIso.trimmed().isEmpty()
                           ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                           : input.generatedAtIso.trimmed();
    const QString srcDesc = QStringLiteral("%1 (%2 / %3)")
                                .arg(input.sourceLabel.isEmpty() ? QStringLiteral("-") : input.sourceLabel,
                                     quesail::databaseKindName(input.sourceDriver),
                                     input.sourceTableLabel.isEmpty() ? QStringLiteral("-") : input.sourceTableLabel);
    const QString dstDesc = QStringLiteral("%1 (%2 / %3 · %4)")
                                .arg(input.targetLabel.isEmpty() ? QStringLiteral("-") : input.targetLabel,
                                     quesail::databaseKindName(input.targetDriver),
                                     input.targetTableLabel.isEmpty() ? QStringLiteral("-") : input.targetTableLabel,
                                     quesail::connectionEnvironmentLabel(input.targetEnvironment));

    QStringList md;
    md << QStringLiteral("# %1").arg(quesail::trText(QStringLiteral("数据变更审查报告")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("- **生成时间 (UTC)**: %1")).arg(ts);
    md << quesail::trText(QStringLiteral("- **源端**: %1")).arg(srcDesc);
    md << quesail::trText(QStringLiteral("- **目标端**: %1")).arg(dstDesc);
    md << quesail::trText(QStringLiteral("- **比对主键/键列**: %1"))
              .arg(input.keyColumns.isEmpty() ? QStringLiteral("-") : input.keyColumns.join(QStringLiteral(", ")));
    md << QStringLiteral("");
    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("行差异统计")));
    md << QStringLiteral("");
    md << quesail::trText(QStringLiteral("| 指标 | 行数 |"));
    md << QStringLiteral("| --- | ---: |");
    md << quesail::trText(QStringLiteral("| 参与比对总行数 | %1 |")).arg(input.totalRows);
    md << quesail::trText(QStringLiteral("| 仅源端（新增） | %1 |")).arg(input.onlyInSourceCount);
    md << quesail::trText(QStringLiteral("| 仅目标（删除） | %1 |")).arg(input.onlyInTargetCount);
    md << quesail::trText(QStringLiteral("| 值不同（更新） | %1 |")).arg(input.differentCount);
    md << quesail::trText(QStringLiteral("| 完全一致 | %1 |")).arg(input.identicalCount);
    md << quesail::trText(QStringLiteral("| 本次勾选同步行数 | %1 |")).arg(input.selectedRowsCount);
    if (input.truncated)
        md << quesail::trText(QStringLiteral("\n> 注意：比对结果受最大行数限制已截断。"));
    md << QStringLiteral("");

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("风险告警与策略预检")));
    md << QStringLiteral("");
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        md << quesail::trText(QStringLiteral("- 未检测到高危策略告警。"));
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            md << QStringLiteral("- %1").arg(w);
    }
    md << QStringLiteral("");

    if (!input.rollbackPlan.preChangeBackupStatements.isEmpty()) {
        md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")));
        md << QStringLiteral("");
        md << QStringLiteral("```sql");
        md << input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n"));
        md << QStringLiteral("```");
        md << QStringLiteral("");
    }

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）")).arg(input.forwardStatements.size()));
    md << QStringLiteral("");
    md << QStringLiteral("```sql");
    const QString fwdSql = joinDataSqlStatements(input.forwardStatements, kMaxPreviewStatements);
    md << (fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql);
    md << QStringLiteral("```");
    md << QStringLiteral("");

    md << QStringLiteral("## %1").arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）")).arg(input.rollbackPlan.rollbackStatements.size()));
    md << QStringLiteral("");
    md << QStringLiteral("```sql");
    md << (input.rollbackPlan.rollbackScript.trimmed().isEmpty()
               ? quesail::trText(QStringLiteral("-- 无逆向回滚语句"))
               : input.rollbackPlan.rollbackScript.trimmed());
    md << QStringLiteral("```");
    return md.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString DataComparePane::formatChangeReviewHtml(const ChangeReviewReportInput &input) {
    const auto theme = quesail::activeThemeSpec();
    const auto &c = theme.colors;
    const auto &e = theme.editor;
    const QString ts = input.generatedAtIso.trimmed().isEmpty()
                           ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                           : input.generatedAtIso.trimmed();
    const QString srcDesc = QStringLiteral("%1 (%2 / %3)")
                                .arg(input.sourceLabel.isEmpty() ? QStringLiteral("-") : input.sourceLabel,
                                     quesail::databaseKindName(input.sourceDriver),
                                     input.sourceTableLabel.isEmpty() ? QStringLiteral("-") : input.sourceTableLabel);
    const QString dstDesc = QStringLiteral("%1 (%2 / %3 · %4)")
                                .arg(input.targetLabel.isEmpty() ? QStringLiteral("-") : input.targetLabel,
                                     quesail::databaseKindName(input.targetDriver),
                                     input.targetTableLabel.isEmpty() ? QStringLiteral("-") : input.targetTableLabel,
                                     quesail::connectionEnvironmentLabel(input.targetEnvironment));

    QString warningsHtml;
    if (input.rollbackPlan.riskWarnings.isEmpty()) {
        warningsHtml = QStringLiteral("<li class=\"ok\">%1</li>")
                           .arg(quesail::trText(QStringLiteral("未检测到高危策略告警。")).toHtmlEscaped());
    } else {
        for (const QString &w : input.rollbackPlan.riskWarnings)
            warningsHtml += QStringLiteral("<li class=\"warn\">%1</li>").arg(w.toHtmlEscaped());
    }

    const QString fwdSql = joinDataSqlStatements(input.forwardStatements, kMaxPreviewStatements);
    const QString rbSql = input.rollbackPlan.rollbackScript.trimmed();

    QString styleCss = QStringLiteral(
        "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:24px;background:%1;color:%2;line-height:1.5;}"
        "h1,h2{color:%2;margin-top:20px;}section{background:%3;border:1px solid %4;border-radius:8px;padding:14px 16px;margin-bottom:14px;}"
        ".meta{color:%5;font-size:13px;}table{border-collapse:collapse;width:100%%;margin-top:8px;}")
        .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.border, c.textSecondary);
    styleCss += QStringLiteral(
        "th,td{border:1px solid %1;padding:6px 10px;text-align:left;font-size:13px;}th{background:%2;}"
        "pre{background:%3;color:%4;border:1px solid %1;border-radius:6px;padding:12px;overflow-x:auto;font-size:12px;}"
        ".warn{color:%5;}.ok{color:%6;}")
        .arg(c.border, c.bgSubtle, e.background, e.foreground, c.warning, c.success);

    auto statRow = [](const QString &label, int value) {
        return QStringLiteral("<tr><td>%1</td><td>%2</td></tr>")
            .arg(label.toHtmlEscaped(), QString::number(value));
    };

    QStringList html;
    html << QStringLiteral("<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>%1</title><style>%2</style></head><body>")
                .arg(quesail::trText(QStringLiteral("数据变更审查报告")).toHtmlEscaped(), styleCss);
    html << QStringLiteral("<h1>%1</h1>")
                .arg(quesail::trText(QStringLiteral("数据变更审查报告")).toHtmlEscaped());
    html << QStringLiteral("<section><p class=\"meta\">%1: %2<br>%3: %4<br>%5: %6<br>%7: %8</p></section>")
                .arg(quesail::trText(QStringLiteral("生成时间 (UTC)")).toHtmlEscaped(), ts.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("源端")).toHtmlEscaped(), srcDesc.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("目标端")).toHtmlEscaped(), dstDesc.toHtmlEscaped(),
                     quesail::trText(QStringLiteral("比对主键/键列")).toHtmlEscaped(),
                     (input.keyColumns.isEmpty() ? QStringLiteral("-") : input.keyColumns.join(QStringLiteral(", "))).toHtmlEscaped());
    html << QStringLiteral("<section><h2>%1</h2><table><tr><th>%2</th><th>%3</th></tr>%4%5%6%7%8%9</table></section>")
                .arg(quesail::trText(QStringLiteral("行差异统计")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("指标")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("行数")).toHtmlEscaped(),
                     statRow(quesail::trText(QStringLiteral("参与比对总行数")), input.totalRows),
                     statRow(quesail::trText(QStringLiteral("仅源端（新增）")), input.onlyInSourceCount),
                     statRow(quesail::trText(QStringLiteral("仅目标（删除）")), input.onlyInTargetCount),
                     statRow(quesail::trText(QStringLiteral("值不同（更新）")), input.differentCount),
                     statRow(quesail::trText(QStringLiteral("完全一致")), input.identicalCount),
                     statRow(quesail::trText(QStringLiteral("本次勾选同步行数")), input.selectedRowsCount));
    html << QStringLiteral("<section><h2>%1</h2><ul>%2</ul></section>")
                .arg(quesail::trText(QStringLiteral("风险告警与策略预检")).toHtmlEscaped(), warningsHtml);
    if (!input.rollbackPlan.preChangeBackupStatements.isEmpty()) {
        html << QStringLiteral("<section><h2>%1</h2><pre>%2</pre></section>")
                    .arg(quesail::trText(QStringLiteral("变更前快照备份 SQL")).toHtmlEscaped(),
                         input.rollbackPlan.preChangeBackupStatements.join(QStringLiteral("\n")).toHtmlEscaped());
    }
    html << QStringLiteral("<section><h2>%1</h2><pre>%2</pre></section>")
                .arg(quesail::trText(QStringLiteral("正向同步 SQL（%1 条）")).arg(input.forwardStatements.size()).toHtmlEscaped(),
                     (fwdSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无正向同步语句")) : fwdSql).toHtmlEscaped());
    html << QStringLiteral("<section><h2>%1</h2><pre>%2</pre></section>")
                .arg(quesail::trText(QStringLiteral("逆向回滚 SQL（%1 条）")).arg(input.rollbackPlan.rollbackStatements.size()).toHtmlEscaped(),
                     (rbSql.isEmpty() ? quesail::trText(QStringLiteral("-- 无逆向回滚语句")) : rbSql).toHtmlEscaped());
    html << QStringLiteral("</body></html>");
    return html.join(QLatin1Char('\n'));
}

QVector<DataComparePane::SideBySideFieldDiff> DataComparePane::buildRowSideBySideDiff(
    const quesail::DataCompareResult &result, int diffIndex, bool onlyChanged) {
    QVector<SideBySideFieldDiff> out;
    if (diffIndex < 0 || diffIndex >= result.diffs.size())
        return out;
    const auto &diff = result.diffs.at(diffIndex);
    const int colCount = result.columns.size();
    out.reserve(colCount);
    for (int c = 0; c < colCount; ++c) {
        SideBySideFieldDiff row;
        row.column = result.columns.at(c);
        row.rowKind = diff.kind;
        switch (diff.kind) {
        case quesail::DataRowDiffKind::OnlyInSource:
            row.sourceValue = formatCellValue(diff.sourceValues.value(c), kMaxTooltipCellChars);
            row.targetValue = QStringLiteral("—");
            row.changed = true;
            break;
        case quesail::DataRowDiffKind::OnlyInTarget:
            row.sourceValue = QStringLiteral("—");
            row.targetValue = formatCellValue(diff.targetValues.value(c), kMaxTooltipCellChars);
            row.changed = true;
            break;
        case quesail::DataRowDiffKind::Different:
            row.sourceValue = formatCellValue(diff.sourceValues.value(c), kMaxTooltipCellChars);
            row.targetValue = formatCellValue(diff.targetValues.value(c), kMaxTooltipCellChars);
            row.changed = diff.changedColumns.contains(c);
            break;
        case quesail::DataRowDiffKind::Identical:
            row.sourceValue = formatCellValue(diff.sourceValues.value(c), kMaxTooltipCellChars);
            row.targetValue = row.sourceValue;
            row.changed = false;
            break;
        }
        if (onlyChanged && !row.changed)
            continue;
        out.append(std::move(row));
    }
    return out;
}

void DataComparePane::refreshSideBySideDiff() {
    if (!sideBySideTable_ || !sideBySideSummary_)
        return;
    const int visibleRow = diffTable_->currentIndex().isValid() ? diffTable_->currentIndex().row() : -1;
    const int diffIdx = diffModel_->diffIndexForVisibleRow(visibleRow);
    if (diffIdx < 0 || diffIdx >= compareResult_.diffs.size()) {
        sideBySideTable_->setRowCount(0);
        sideBySideSummary_->setText(QStringLiteral("选择上方差异行以查看源端与目标端字段对照"));
        return;
    }

    const auto &diff = compareResult_.diffs.at(diffIdx);
    const bool onlyChanged = onlyChangedFieldsCheck_ && onlyChangedFieldsCheck_->isChecked();
    const auto fields = buildRowSideBySideDiff(compareResult_, diffIdx, onlyChanged);

    sideBySideTable_->setUpdatesEnabled(false);
    const auto restoreSideBySideUpdates = qScopeGuard([this] { sideBySideTable_->setUpdatesEnabled(true); });
    sideBySideTable_->setRowCount(fields.size());

    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    int changedFields = 0;
    for (int r = 0; r < fields.size(); ++r) {
        const auto &f = fields.at(r);
        if (f.changed)
            ++changedFields;
        QString statusText = QStringLiteral("= 一致");
        QColor rowBg(p.bgSurface);
        QColor rowFg(p.textSecondary);
        if (f.rowKind == quesail::DataRowDiffKind::OnlyInSource) {
            statusText = QStringLiteral("+ 仅源端");
            rowBg = QColor(p.badgeDevBg);
            rowFg = QColor(p.badgeDevFg);
        } else if (f.rowKind == quesail::DataRowDiffKind::OnlyInTarget) {
            statusText = QStringLiteral("- 仅目标");
            rowBg = QColor(p.badgeProdBg);
            rowFg = QColor(p.badgeProdFg);
        } else if (f.changed) {
            statusText = QStringLiteral("~ 已修改");
            rowBg = QColor(p.badgeStagingBg);
            rowFg = QColor(p.badgeStagingFg);
        }

        auto makeItem = [&](const QString &text, bool emphasize, const QColor &bg, const QColor &fg) {
            auto *item = new QTableWidgetItem(text);
            item->setBackground(bg);
            item->setForeground(fg);
            if (emphasize) {
                QFont font = item->font();
                font.setBold(true);
                item->setFont(font);
            }
            return item;
        };

        const QColor surfaceBg(p.bgSurface);
        sideBySideTable_->setItem(r, 0, makeItem(f.column, f.changed, surfaceBg, QColor(p.textPrimary)));
        sideBySideTable_->setItem(r, 1, makeItem(statusText, f.changed, rowBg, rowFg));
        sideBySideTable_->setItem(
            r, 2, makeItem(f.sourceValue, f.changed, f.rowKind == quesail::DataRowDiffKind::OnlyInTarget ? surfaceBg : rowBg,
                           f.rowKind == quesail::DataRowDiffKind::OnlyInTarget ? QColor(p.textMuted) : rowFg));
        sideBySideTable_->setItem(
            r, 3, makeItem(f.targetValue, f.changed, f.rowKind == quesail::DataRowDiffKind::OnlyInSource ? surfaceBg : rowBg,
                           f.rowKind == quesail::DataRowDiffKind::OnlyInSource ? QColor(p.textMuted) : rowFg));
    }

    QStringList keyParts;
    for (int k = 0; k < compareResult_.keyColumns.size(); ++k) {
        keyParts << compareResult_.keyColumns.at(k) + QLatin1Char('=') +
                        formatCellValue(diff.keyValues.value(k), 64);
    }
    sideBySideSummary_->setText(
        quesail::trText(QStringLiteral("%1 · %2 · 共 %3 个字段（%4 个存在差异）"))
            .arg(diffKindLabel(diff.kind),
                 keyParts.isEmpty() ? QStringLiteral("无主键") : keyParts.join(QStringLiteral(", ")))
            .arg(fields.size())
            .arg(changedFields));
}
