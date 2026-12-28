#include "result_diff_dialog.hpp"

#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QFileDialog>
#include <QFont>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace quesail::ui {
namespace {

constexpr int kMaxCompareRows = 50000;
constexpr int kMaxCellDisplayChars = 256;
constexpr int kMaxTooltipChars = 2048;
constexpr int kMaxExportBytes = 8 * 1024 * 1024;

QColor blendColors(const QColor &base, const QColor &tint, qreal factor) {
    if (!base.isValid())
        return tint;
    if (!tint.isValid())
        return base;
    const qreal clamped = qBound(0.0, factor, 1.0);
    return QColor::fromRgbF(
        base.redF() + (tint.redF() - base.redF()) * clamped,
        base.greenF() + (tint.greenF() - base.greenF()) * clamped,
        base.blueF() + (tint.blueF() - base.blueF()) * clamped,
        base.alphaF());
}

bool isNullVariant(const QVariant &v) {
    return !v.isValid() || v.isNull();
}

QString formatCellValue(const QVariant &v, int maxChars = kMaxCellDisplayChars) {
    if (isNullVariant(v))
        return QStringLiteral("NULL");
    if (v.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = v.toByteArray();
        return quesail::trText(QStringLiteral("[BLOB: %1 字节]")).arg(bytes.size());
    }
    QString text = v.toString();
    if (maxChars > 0 && text.size() > maxChars)
        text = text.left(maxChars) + QStringLiteral("...");
    return text;
}

bool sameCellValue(const QVariant &a, const QVariant &b) {
    const bool nullA = isNullVariant(a);
    const bool nullB = isNullVariant(b);
    if (nullA || nullB)
        return nullA && nullB;
    if (a.userType() == QMetaType::QByteArray || b.userType() == QMetaType::QByteArray)
        return a.toByteArray() == b.toByteArray();
    if ((a.userType() == QMetaType::Double || a.userType() == QMetaType::Int ||
         a.userType() == QMetaType::LongLong || a.userType() == QMetaType::ULongLong) &&
        (b.userType() == QMetaType::Double || b.userType() == QMetaType::Int ||
         b.userType() == QMetaType::LongLong || b.userType() == QMetaType::ULongLong)) {
        bool okA = false, okB = false;
        const double da = a.toDouble(&okA);
        const double db = b.toDouble(&okB);
        if (okA && okB && std::isfinite(da) && std::isfinite(db))
            return std::abs(da - db) <= 1e-12;
    }
    return a.toString() == b.toString();
}

QString diffKindLabel(ResultDiffRowKind kind) {
    switch (kind) {
    case ResultDiffRowKind::Added:
        return quesail::trText(QStringLiteral("新增"));
    case ResultDiffRowKind::Removed:
        return quesail::trText(QStringLiteral("移除"));
    case ResultDiffRowKind::Modified:
        return quesail::trText(QStringLiteral("修改"));
    case ResultDiffRowKind::Unchanged:
        return quesail::trText(QStringLiteral("一致"));
    }
    return {};
}

QString escapeMarkdownCell(QString text) {
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QLatin1Char('\n'), QStringLiteral("<br/>"));
    text.replace(QLatin1Char('\r'), QString());
    return text;
}

QString escapeCsvField(QString text) {
    if (text.contains(QLatin1Char('"')) || text.contains(QLatin1Char(',')) ||
        text.contains(QLatin1Char('\n')) || text.contains(QLatin1Char('\r'))) {
        text.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + text + QLatin1Char('"');
    }
    return text;
}

QString rowKeyString(const QVariant &v) {
    if (isNullVariant(v))
        return QStringLiteral("<NULL>");
    if (v.userType() == QMetaType::QByteArray)
        return QString::fromLatin1(v.toByteArray().toHex());
    return v.toString();
}

} // namespace

class ResultDiffDialog::DiffTableModel final : public QAbstractTableModel {
public:
    explicit DiffTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setReport(const ResultDiffReport &report, bool onlyDiffs) {
        beginResetModel();
        columns_ = report.columns;
        allRows_ = report.rows;
        onlyDiffs_ = onlyDiffs;
        rebuildVisibleIndices();
        endResetModel();
    }

    void setOnlyDifferences(bool onlyDiffs) {
        if (onlyDiffs_ == onlyDiffs)
            return;
        beginResetModel();
        onlyDiffs_ = onlyDiffs;
        rebuildVisibleIndices();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : visibleIndices_.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 2 + columns_.size();
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        if (section == 0)
            return quesail::trText(QStringLiteral("状态"));
        if (section == 1)
            return quesail::trText(QStringLiteral("对齐键"));
        const int colIdx = section - 2;
        if (colIdx >= 0 && colIdx < columns_.size())
            return columns_.at(colIdx);
        return {};
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= visibleIndices_.size())
            return {};
        const int sourceIdx = visibleIndices_.at(index.row());
        if (sourceIdx < 0 || sourceIdx >= allRows_.size())
            return {};
        const ResultDiffRow &row = allRows_.at(sourceIdx);
        const int col = index.column();

        if (role == Qt::DisplayRole) {
            if (col == 0)
                return diffKindLabel(row.kind);
            if (col == 1)
                return row.matchKey;
            const int dataCol = col - 2;
            if (dataCol < 0 || dataCol >= columns_.size())
                return {};
            if (row.kind == ResultDiffRowKind::Added)
                return formatCellValue(row.rightValues.value(dataCol));
            if (row.kind == ResultDiffRowKind::Removed)
                return formatCellValue(row.leftValues.value(dataCol));
            if (row.kind == ResultDiffRowKind::Modified && row.changedColumns.contains(dataCol)) {
                return QStringLiteral("%1 -> %2")
                    .arg(formatCellValue(row.leftValues.value(dataCol), 96),
                         formatCellValue(row.rightValues.value(dataCol), 96));
            }
            return formatCellValue(row.rightValues.value(dataCol));
        }

        if (role == Qt::ToolTipRole) {
            if (col == 0)
                return diffKindLabel(row.kind);
            if (col == 1)
                return row.matchKey;
            const int dataCol = col - 2;
            if (dataCol < 0 || dataCol >= columns_.size())
                return {};
            if (row.kind == ResultDiffRowKind::Modified && row.changedColumns.contains(dataCol)) {
                return quesail::trText(QStringLiteral("旧值: %1\n新值: %2"))
                    .arg(formatCellValue(row.leftValues.value(dataCol), kMaxTooltipChars),
                         formatCellValue(row.rightValues.value(dataCol), kMaxTooltipChars));
            }
            const QVariant &v = row.kind == ResultDiffRowKind::Removed
                ? row.leftValues.value(dataCol)
                : row.rightValues.value(dataCol);
            return formatCellValue(v, kMaxTooltipChars);
        }

        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        if (role == Qt::BackgroundRole) {
            const QColor surface(c.bgSurface);
            const qreal softBlend = spec.isDark ? 0.20 : 0.14;
            const qreal strongBlend = spec.isDark ? 0.36 : 0.28;
            switch (row.kind) {
            case ResultDiffRowKind::Added:
                return blendColors(surface, QColor(c.success), softBlend);
            case ResultDiffRowKind::Removed:
                return blendColors(surface, QColor(c.danger), softBlend);
            case ResultDiffRowKind::Modified: {
                const int dataCol = col - 2;
                const bool changedCell = dataCol >= 0 && row.changedColumns.contains(dataCol);
                return blendColors(surface, QColor(c.warning), changedCell ? strongBlend : softBlend);
            }
            case ResultDiffRowKind::Unchanged:
                return {};
            }
        }

        if (role == Qt::ForegroundRole) {
            if (col == 0) {
                switch (row.kind) {
                case ResultDiffRowKind::Added:
                    return QColor(c.success);
                case ResultDiffRowKind::Removed:
                    return QColor(c.danger);
                case ResultDiffRowKind::Modified:
                    return QColor(c.warning);
                case ResultDiffRowKind::Unchanged:
                    return QColor(c.textMuted);
                }
            }
            const int dataCol = col - 2;
            if (row.kind == ResultDiffRowKind::Modified && dataCol >= 0 && row.changedColumns.contains(dataCol))
                return QColor(c.textPrimary);
            if (row.kind == ResultDiffRowKind::Unchanged)
                return QColor(c.textSecondary);
        }

        if (role == Qt::FontRole) {
            if (col == 0 || (row.kind == ResultDiffRowKind::Modified && col >= 2 && row.changedColumns.contains(col - 2))) {
                QFont f;
                f.setBold(true);
                return f;
            }
            if (row.kind == ResultDiffRowKind::Removed && col >= 2) {
                QFont f;
                f.setStrikeOut(true);
                return f;
            }
        }

        return {};
    }

private:
    void rebuildVisibleIndices() {
        visibleIndices_.clear();
        visibleIndices_.reserve(allRows_.size());
        for (int i = 0; i < allRows_.size(); ++i) {
            if (onlyDiffs_ && allRows_.at(i).kind == ResultDiffRowKind::Unchanged)
                continue;
            visibleIndices_.append(i);
        }
    }

    QStringList columns_;
    QVector<ResultDiffRow> allRows_;
    QVector<int> visibleIndices_;
    bool onlyDiffs_ = false;
};

class ResultDiffDialog::ProfileDiffModel final : public QAbstractTableModel {
public:
    explicit ProfileDiffModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setDiff(const quesail::DatasetProfileDiffReport &diff) {
        beginResetModel();
        rows_ = diff.columns;
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(rows_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 7;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("字段"));
        case 1: return quesail::trText(QStringLiteral("填充率 Δ"));
        case 2: return quesail::trText(QStringLiteral("基数 Δ"));
        case 3: return quesail::trText(QStringLiteral("均值 Δ%"));
        case 4: return quesail::trText(QStringLiteral("左侧 Top-1"));
        case 5: return quesail::trText(QStringLiteral("右侧 Top-1"));
        case 6: return quesail::trText(QStringLiteral("结论"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(rows_.size()))
            return {};
        const auto &d = rows_.at(index.row());
        const int col = index.column();
        if (role == Qt::TextAlignmentRole && (col == 1 || col == 2 || col == 3))
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::ForegroundRole && col == 6) {
            const auto &colors = quesail::activeThemeSpec().colors;
            if (d.driftKind == quesail::ColumnDriftKind::Added) return QColor(colors.success);
            if (d.driftKind == quesail::ColumnDriftKind::Removed) return QColor(colors.danger);
            if (d.significantDrift) return QColor(colors.warning);
            return QColor(colors.textMuted);
        }
        if (role == Qt::DisplayRole) {
            auto signedPct = [](double v) {
                return (v >= 0.0 ? QStringLiteral("+") : QString()) + QString::number(v, 'f', 1) + QLatin1Char('%');
            };
            switch (col) {
            case 0: return d.columnName;
            case 1: return QStringLiteral("%1 → %2 (%3)")
                               .arg(QString::number(d.leftFillRate, 'f', 1) + QLatin1Char('%'),
                                    QString::number(d.rightFillRate, 'f', 1) + QLatin1Char('%'),
                                    signedPct(d.fillRateDelta));
            case 2: return QStringLiteral("%1 → %2 (%3)")
                               .arg(d.leftDistinct).arg(d.rightDistinct).arg(signedPct(d.cardinalityDelta));
            case 3: return d.hasNumericMean ? signedPct(d.meanDeltaPercent) : QStringLiteral("—");
            case 4: return d.leftTop1.left(32);
            case 5: return d.rightTop1.left(32);
            case 6: return d.summary;
            default: return {};
            }
        }
        return {};
    }

private:
    QVector<quesail::ColumnProfileDrift> rows_;
};

ResultDiffDialog::ResultDiffDialog(const QVector<ResultDiffSource> &sources,
                                   int initialLeftIndex,
                                   int initialRightIndex,
                                   QWidget *parent)
    : Dialog(parent), sources_(sources) {
    setObjectName(QStringLiteral("resultDiffDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("结果集对比")));
    resize(980, 620);
    setMinimumSize(720, 440);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    // Top selection bar
    auto *controlsRow = new QHBoxLayout;
    controlsRow->setContentsMargins(0, 0, 0, 0);
    controlsRow->setSpacing(6);

    controlsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("基准结果 (A)")), this));
    leftSelect_ = new Select(this);
    leftSelect_->setObjectName(QStringLiteral("resultDiffLeftSelect"));
    controlsRow->addWidget(leftSelect_, 1);

    swapBtn_ = new Button(quesail::trText(QStringLiteral("交换")),
                          QStringLiteral("resultDiffSwapBtn"),
                          QuickActionIcon::Compare,
                          this);
    controlsRow->addWidget(swapBtn_);

    controlsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("对比结果 (B)")), this));
    rightSelect_ = new Select(this);
    rightSelect_->setObjectName(QStringLiteral("resultDiffRightSelect"));
    controlsRow->addWidget(rightSelect_, 1);

    controlsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("对齐依据")), this));
    keySelect_ = new Select(this);
    keySelect_->setObjectName(QStringLiteral("resultDiffKeySelect"));
    controlsRow->addWidget(keySelect_);

    onlyDiffsCheck_ = new CheckBox(quesail::trText(QStringLiteral("仅显示差异行")), this);
    onlyDiffsCheck_->setObjectName(QStringLiteral("resultDiffOnlyChanges"));
    controlsRow->addWidget(onlyDiffsCheck_);

    root->addLayout(controlsRow);

    for (int i = 0; i < sources_.size(); ++i) {
        const auto &src = sources_.at(i);
        const QString itemLabel = quesail::trText(QStringLiteral("%1 (%2 行)"))
            .arg(src.title)
            .arg(src.result.rows.size());
        leftSelect_->addItem(itemLabel, i);
        rightSelect_->addItem(itemLabel, i);
    }
    if (!sources_.isEmpty()) {
        const int leftIdx = qBound(0, initialLeftIndex, sources_.size() - 1);
        int rightIdx = qBound(0, initialRightIndex, sources_.size() - 1);
        if (sources_.size() >= 2 && rightIdx == leftIdx)
            rightIdx = (leftIdx + 1) % sources_.size();
        leftSelect_->setCurrentIndex(leftIdx);
        rightSelect_->setCurrentIndex(rightIdx);
    }

    // Summary badges row
    auto *summaryRow = new QHBoxLayout;
    summaryRow->setContentsMargins(0, 0, 0, 0);
    summaryRow->setSpacing(6);

    addedBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("新增 %1")).arg(0), QStringLiteral("success"), this);
    addedBadge_->setObjectName(QStringLiteral("resultDiffAddedBadge"));
    removedBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("移除 %1")).arg(0), QStringLiteral("danger"), this);
    removedBadge_->setObjectName(QStringLiteral("resultDiffRemovedBadge"));
    modifiedBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("修改 %1")).arg(0), QStringLiteral("warning"), this);
    modifiedBadge_->setObjectName(QStringLiteral("resultDiffModifiedBadge"));
    unchangedBadge_ = makeBadgeLabel(quesail::trText(QStringLiteral("一致 %1")).arg(0), QStringLiteral("default"), this);
    unchangedBadge_->setObjectName(QStringLiteral("resultDiffUnchangedBadge"));

    summaryRow->addWidget(addedBadge_);
    summaryRow->addWidget(removedBadge_);
    summaryRow->addWidget(modifiedBadge_);
    summaryRow->addWidget(unchangedBadge_);
    summaryRow->addSpacing(8);

    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    summaryRow->addWidget(summaryLabel_, 1);
    root->addLayout(summaryRow);

    // Diff tabs: row-level diff + distribution profile drift diff
    viewTabs_ = new QTabWidget(this);
    viewTabs_->setObjectName(QStringLiteral("resultDiffViewTabs"));
    model_ = new DiffTableModel(this);
    table_ = new ObjectGrid(viewTabs_);
    table_->setObjectName(QStringLiteral("resultDiffTable"));
    table_->setModel(model_);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setAlternatingRowColors(false);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table_->horizontalHeader()->setStretchLastSection(true);
    viewTabs_->addTab(table_, quesail::trText(QStringLiteral("行级对比")));

    profileDiffModel_ = new ProfileDiffModel(this);
    profileDiffTable_ = new ObjectGrid(viewTabs_);
    profileDiffTable_->setObjectName(QStringLiteral("resultDiffProfileTable"));
    profileDiffTable_->setModel(profileDiffModel_);
    profileDiffTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    profileDiffTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    profileDiffTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    profileDiffTable_->horizontalHeader()->setStretchLastSection(true);
    viewTabs_->addTab(profileDiffTable_, quesail::trText(QStringLiteral("分布对比")));
    connect(viewTabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        if (idx == 1 && profileDiffDirty_)
            recomputeProfileDiff();
    });
    root->addWidget(viewTabs_, 1);

    // Footer buttons
    auto *footerRow = new QHBoxLayout;
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    exportMdBtn_ = new Button(quesail::trText(QStringLiteral("导出 Markdown")),
                              QStringLiteral("resultDiffExportMarkdown"),
                              QuickActionIcon::Export,
                              this);
    exportCsvBtn_ = new Button(quesail::trText(QStringLiteral("导出 CSV")),
                               QStringLiteral("resultDiffExportCsv"),
                               QuickActionIcon::Export,
                               this);
    footerRow->addWidget(exportMdBtn_);
    footerRow->addWidget(exportCsvBtn_);
    footerRow->addStretch(1);

    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeBtn_->setObjectName(QStringLiteral("resultDiffCloseBtn"));
    footerRow->addWidget(closeBtn_);
    root->addLayout(footerRow);

    connect(leftSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        rebuildKeyOptions();
        recomputeDiff();
    });
    connect(rightSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        rebuildKeyOptions();
        recomputeDiff();
    });
    connect(swapBtn_, &QToolButton::clicked, this, [this] {
        const int a = leftSelect_->currentIndex();
        const int b = rightSelect_->currentIndex();
        const QSignalBlocker bl(leftSelect_), br(rightSelect_);
        leftSelect_->setCurrentIndex(b);
        rightSelect_->setCurrentIndex(a);
        rebuildKeyOptions();
        recomputeDiff();
    });
    connect(keySelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        recomputeDiff();
    });
    connect(onlyDiffsCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        model_->setOnlyDifferences(checked);
    });
    connect(exportMdBtn_, &QToolButton::clicked, this, [this] { exportReport(true); });
    connect(exportCsvBtn_, &QToolButton::clicked, this, [this] { exportReport(false); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::accept);

    bindThemeRefresh(this, [this] { refreshThemeStyles(); });

    rebuildKeyOptions();
    recomputeDiff();
}

void ResultDiffDialog::refreshThemeStyles() {
    updateSummaryBadges();
    if (table_ && table_->viewport())
        table_->viewport()->update();
}

void ResultDiffDialog::setKeyColumnForTest(const QString &columnName) {
    if (!keySelect_)
        return;
    const int idx = keySelect_->findData(columnName);
    if (idx >= 0)
        keySelect_->setCurrentIndex(idx);
}

void ResultDiffDialog::setOnlyDifferencesForTest(bool onlyDiffs) {
    if (onlyDiffsCheck_)
        onlyDiffsCheck_->setChecked(onlyDiffs);
}

void ResultDiffDialog::rebuildKeyOptions() {
    const QString prevKey = keySelect_->currentData().toString();
    const QSignalBlocker blocker(keySelect_);
    keySelect_->clear();
    keySelect_->addItem(quesail::trText(QStringLiteral("按行号对齐")), QString());

    const int leftIdx = leftSelect_->currentData().toInt();
    const int rightIdx = rightSelect_->currentData().toInt();
    if (leftIdx >= 0 && leftIdx < sources_.size() &&
        rightIdx >= 0 && rightIdx < sources_.size()) {
        const QStringList &leftCols = sources_.at(leftIdx).result.columns;
        const QStringList &rightCols = sources_.at(rightIdx).result.columns;
        QSet<QString> rightSet;
        for (const QString &col : rightCols)
            rightSet.insert(col.toLower());
        for (const QString &col : leftCols) {
            if (rightSet.contains(col.toLower()))
                keySelect_->addItem(col, col);
        }
    }

    if (!prevKey.isEmpty()) {
        const int restored = keySelect_->findData(prevKey);
        if (restored >= 0)
            keySelect_->setCurrentIndex(restored);
    }
}

void ResultDiffDialog::recomputeDiff() {
    const int leftIdx = leftSelect_->currentData().toInt();
    const int rightIdx = rightSelect_->currentData().toInt();
    if (leftIdx < 0 || leftIdx >= sources_.size() ||
        rightIdx < 0 || rightIdx >= sources_.size()) {
        report_ = {};
        model_->setReport(report_, onlyDiffsCheck_->isChecked());
        updateSummaryBadges();
        return;
    }

    const QString keyCol = keySelect_->currentData().toString();
    report_ = computeResultDiff(sources_.at(leftIdx), sources_.at(rightIdx), keyCol);
    model_->setReport(report_, onlyDiffsCheck_->isChecked());
    profileDiffDirty_ = true;
    if (viewTabs_ && viewTabs_->currentIndex() == 1)
        recomputeProfileDiff();
    updateSummaryBadges();
    table_->resizeColumnToContents(0);
    table_->resizeColumnToContents(1);
}

void ResultDiffDialog::showDistributionDiffTab() {
    if (viewTabs_)
        viewTabs_->setCurrentIndex(1);
    if (profileDiffDirty_)
        recomputeProfileDiff();
}

void ResultDiffDialog::recomputeProfileDiff() {
    profileDiffDirty_ = false;
    const int leftIdx = leftSelect_->currentIndex();
    const int rightIdx = rightSelect_->currentIndex();
    if (leftIdx < 0 || leftIdx >= sources_.size() ||
        rightIdx < 0 || rightIdx >= sources_.size()) {
        profileDiff_ = {};
        if (profileDiffModel_)
            profileDiffModel_->setDiff(profileDiff_);
        return;
    }
    const auto &ls = sources_.at(leftIdx);
    const auto &rs = sources_.at(rightIdx);
    auto lp = quesail::computeDatasetProfile(ls.result);
    lp.title = ls.title;
    auto rp = quesail::computeDatasetProfile(rs.result);
    rp.title = rs.title;
    profileDiff_ = quesail::compareDatasetProfiles(lp, rp);
    if (profileDiffModel_)
        profileDiffModel_->setDiff(profileDiff_);
    if (profileDiffTable_) {
        profileDiffTable_->resizeColumnToContents(0);
        profileDiffTable_->resizeColumnToContents(1);
    }
}

void ResultDiffDialog::updateSummaryBadges() {
    addedBadge_->setText(quesail::trText(QStringLiteral("新增 %1")).arg(report_.addedCount));
    removedBadge_->setText(quesail::trText(QStringLiteral("移除 %1")).arg(report_.removedCount));
    modifiedBadge_->setText(quesail::trText(QStringLiteral("修改 %1")).arg(report_.modifiedCount));
    unchangedBadge_->setText(quesail::trText(QStringLiteral("一致 %1")).arg(report_.unchangedCount));

    const QString keyDesc = report_.keyColumnName.isEmpty()
        ? quesail::trText(QStringLiteral("按行号"))
        : quesail::trText(QStringLiteral("按主键列 %1")).arg(report_.keyColumnName);
    QString summary = quesail::trText(QStringLiteral("%1 · 共 %2 行 · 差异单元格 %3"))
        .arg(keyDesc)
        .arg(report_.rows.size())
        .arg(report_.changedCellCount);
    if (report_.truncated)
        summary += quesail::trText(QStringLiteral("（已按 %1 行上限截断）")).arg(kMaxCompareRows);
    summaryLabel_->setText(summary);

    const bool hasRows = !report_.rows.isEmpty();
    exportMdBtn_->setEnabled(hasRows);
    exportCsvBtn_->setEnabled(hasRows);
}

void ResultDiffDialog::exportReport(bool markdown) {
    const QString filter = markdown
        ? quesail::trText(QStringLiteral("Markdown 文件 (*.md);;所有文件 (*)"))
        : quesail::trText(QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)"));
    const QString title = markdown
        ? quesail::trText(QStringLiteral("导出结果对比报告 (Markdown)"))
        : quesail::trText(QStringLiteral("导出结果对比报告 (CSV)"));
    const QString suggestedName = markdown
        ? QStringLiteral("result_diff.md")
        : QStringLiteral("result_diff.csv");

    const QString path = QFileDialog::getSaveFileName(
        this, title, defaultSaveFilePath(this, suggestedName), filter);
    if (path.isEmpty())
        return;

    const bool isProfileTab = (viewTabs_ && viewTabs_->currentIndex() == 1 && markdown);
    const QString text = isProfileTab
        ? quesail::exportDatasetProfileDiffMarkdown(profileDiff_)
        : (markdown ? exportResultDiffMarkdown(report_) : exportResultDiffCsv(report_));
    QByteArray bytes = text.toUtf8();
    if (bytes.size() > kMaxExportBytes) {
        MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("导出超出大小限制")),
            quesail::trText(QStringLiteral("对比结果超过 %1 MiB 导出上限，请筛选或减少对比行数后重试。"))
                .arg(kMaxExportBytes / (1024 * 1024)));
        return;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("导出失败")),
            quesail::trText(QStringLiteral("无法写入文件：%1")).arg(file.errorString()));
        return;
    }
    if (!markdown)
        file.write("\xEF\xBB\xBF", 3);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        MessageDialog::warning(
            this,
            quesail::trText(QStringLiteral("导出失败")),
            quesail::trText(QStringLiteral("写入文件失败：%1")).arg(file.errorString()));
        return;
    }
}

ResultDiffReport ResultDiffDialog::computeResultDiff(const ResultDiffSource &left,
                                                     const ResultDiffSource &right,
                                                     const QString &keyColumnName) {
    ResultDiffReport report;
    report.leftTitle = left.title;
    report.rightTitle = right.title;

    // Build unified column list preserving left column order, then appending right-only columns.
    QHash<QString, int> unifiedByLower;
    for (const QString &col : left.result.columns) {
        const QString lower = col.toLower();
        if (!unifiedByLower.contains(lower)) {
            unifiedByLower.insert(lower, report.columns.size());
            report.columns.append(col);
        }
    }
    for (const QString &col : right.result.columns) {
        const QString lower = col.toLower();
        if (!unifiedByLower.contains(lower)) {
            unifiedByLower.insert(lower, report.columns.size());
            report.columns.append(col);
        }
    }

    const int colCount = report.columns.size();
    QVector<int> leftMap(colCount, -1);
    QVector<int> rightMap(colCount, -1);
    for (int i = 0; i < left.result.columns.size(); ++i) {
        const int u = unifiedByLower.value(left.result.columns.at(i).toLower(), -1);
        if (u >= 0 && leftMap.at(u) < 0)
            leftMap[u] = i;
    }
    for (int i = 0; i < right.result.columns.size(); ++i) {
        const int u = unifiedByLower.value(right.result.columns.at(i).toLower(), -1);
        if (u >= 0 && rightMap.at(u) < 0)
            rightMap[u] = i;
    }

    auto extractRow = [&](const QVector<QVector<QVariant>> &rows, int rowIdx, const QVector<int> &map) {
        QVector<QVariant> out(colCount);
        if (rowIdx < 0 || rowIdx >= rows.size())
            return out;
        const auto &src = rows.at(rowIdx);
        for (int c = 0; c < colCount; ++c) {
            const int srcCol = map.at(c);
            if (srcCol >= 0 && srcCol < src.size())
                out[c] = src.at(srcCol);
        }
        return out;
    };

    int leftKeyCol = -1;
    int rightKeyCol = -1;
    if (!keyColumnName.isEmpty()) {
        for (int i = 0; i < left.result.columns.size(); ++i) {
            if (left.result.columns.at(i).compare(keyColumnName, Qt::CaseInsensitive) == 0) {
                leftKeyCol = i;
                break;
            }
        }
        for (int i = 0; i < right.result.columns.size(); ++i) {
            if (right.result.columns.at(i).compare(keyColumnName, Qt::CaseInsensitive) == 0) {
                rightKeyCol = i;
                break;
            }
        }
        if (leftKeyCol >= 0 && rightKeyCol >= 0)
            report.keyColumnName = keyColumnName;
    }

    const int leftTotal = qMin(left.result.rows.size(), kMaxCompareRows);
    const int rightTotal = qMin(right.result.rows.size(), kMaxCompareRows);
    if (left.result.rows.size() > kMaxCompareRows || right.result.rows.size() > kMaxCompareRows)
        report.truncated = true;

    auto comparePair = [&](int leftRowIdx, int rightRowIdx, const QString &matchKey) {
        ResultDiffRow diffRow;
        diffRow.matchKey = matchKey;
        diffRow.leftRow = leftRowIdx;
        diffRow.rightRow = rightRowIdx;
        diffRow.leftValues = extractRow(left.result.rows, leftRowIdx, leftMap);
        diffRow.rightValues = extractRow(right.result.rows, rightRowIdx, rightMap);

        if (leftRowIdx < 0) {
            diffRow.kind = ResultDiffRowKind::Added;
            ++report.addedCount;
        } else if (rightRowIdx < 0) {
            diffRow.kind = ResultDiffRowKind::Removed;
            ++report.removedCount;
        } else {
            for (int c = 0; c < colCount; ++c) {
                if (!sameCellValue(diffRow.leftValues.at(c), diffRow.rightValues.at(c)))
                    diffRow.changedColumns.insert(c);
            }
            if (diffRow.changedColumns.isEmpty()) {
                diffRow.kind = ResultDiffRowKind::Unchanged;
                ++report.unchangedCount;
            } else {
                diffRow.kind = ResultDiffRowKind::Modified;
                ++report.modifiedCount;
                report.changedCellCount += diffRow.changedColumns.size();
            }
        }
        report.rows.append(std::move(diffRow));
    };

    if (report.keyColumnName.isEmpty()) {
        const int maxRows = qMax(leftTotal, rightTotal);
        report.rows.reserve(maxRows);
        for (int r = 0; r < maxRows; ++r) {
            const int l = r < leftTotal ? r : -1;
            const int rr = r < rightTotal ? r : -1;
            comparePair(l, rr, QStringLiteral("#%1").arg(r + 1));
        }
        return report;
    }

    // Keyed alignment with occurrence disambiguation for duplicate keys.
    auto buildCompositeKey = [](const QVector<QVariant> &row, int keyCol, QHash<QString, int> &counts) {
        const QString base = (keyCol >= 0 && keyCol < row.size())
            ? rowKeyString(row.at(keyCol))
            : QStringLiteral("<MISSING>");
        const int occ = counts.value(base, 0) + 1;
        counts.insert(base, occ);
        return occ == 1 ? base : QStringLiteral("%1#%2").arg(base).arg(occ);
    };

    QHash<QString, int> leftKeyCounts;
    QVector<QString> leftKeys;
    leftKeys.reserve(leftTotal);
    QHash<QString, int> leftIndexByKey;
    for (int r = 0; r < leftTotal; ++r) {
        const QString k = buildCompositeKey(left.result.rows.at(r), leftKeyCol, leftKeyCounts);
        leftKeys.append(k);
        leftIndexByKey.insert(k, r);
    }

    QHash<QString, int> rightKeyCounts;
    QVector<QString> rightKeys;
    rightKeys.reserve(rightTotal);
    QHash<QString, int> rightIndexByKey;
    for (int r = 0; r < rightTotal; ++r) {
        const QString k = buildCompositeKey(right.result.rows.at(r), rightKeyCol, rightKeyCounts);
        rightKeys.append(k);
        rightIndexByKey.insert(k, r);
    }

    report.rows.reserve(qMin(kMaxCompareRows * 2, leftTotal + rightTotal));
    for (int r = 0; r < leftTotal; ++r) {
        const QString &k = leftKeys.at(r);
        const int rr = rightIndexByKey.value(k, -1);
        comparePair(r, rr, k);
    }
    for (int r = 0; r < rightTotal; ++r) {
        const QString &k = rightKeys.at(r);
        if (!leftIndexByKey.contains(k))
            comparePair(-1, r, k);
    }

    return report;
}

QString ResultDiffDialog::exportResultDiffMarkdown(const ResultDiffReport &report, int maxRows) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("# 结果集对比报告：%1 vs %2"))
                 .arg(report.leftTitle, report.rightTitle);
    lines << QString();
    const QString keyDesc = report.keyColumnName.isEmpty()
        ? quesail::trText(QStringLiteral("按行号对齐"))
        : quesail::trText(QStringLiteral("按列 `%1` 对齐")).arg(report.keyColumnName);
    lines << quesail::trText(QStringLiteral("- 对齐方式：%1")).arg(keyDesc);
    lines << quesail::trText(QStringLiteral("- 统计：新增 %1 · 移除 %2 · 修改 %3 · 一致 %4 · 差异单元格 %5"))
                 .arg(report.addedCount)
                 .arg(report.removedCount)
                 .arg(report.modifiedCount)
                 .arg(report.unchangedCount)
                 .arg(report.changedCellCount);
    lines << QString();

    QStringList header{quesail::trText(QStringLiteral("状态")), quesail::trText(QStringLiteral("对齐键"))};
    QStringList sep{QStringLiteral("---"), QStringLiteral("---")};
    for (const QString &col : report.columns) {
        header << escapeMarkdownCell(col);
        sep << QStringLiteral("---");
    }
    lines << QLatin1Char('|') + header.join(QStringLiteral(" | ")) + QLatin1Char('|');
    lines << QLatin1Char('|') + sep.join(QStringLiteral(" | ")) + QLatin1Char('|');

    const int limit = qBound(1, maxRows, report.rows.size());
    int written = 0;
    int totalBytes = 0;
    for (const ResultDiffRow &row : report.rows) {
        if (written >= limit || totalBytes >= kMaxExportBytes)
            break;
        QStringList cells{diffKindLabel(row.kind), escapeMarkdownCell(row.matchKey)};
        for (int c = 0; c < report.columns.size(); ++c) {
            QString text;
            if (row.kind == ResultDiffRowKind::Added)
                text = formatCellValue(row.rightValues.value(c));
            else if (row.kind == ResultDiffRowKind::Removed)
                text = formatCellValue(row.leftValues.value(c));
            else if (row.kind == ResultDiffRowKind::Modified && row.changedColumns.contains(c))
                text = QStringLiteral("%1 -> %2")
                           .arg(formatCellValue(row.leftValues.value(c), 128),
                                formatCellValue(row.rightValues.value(c), 128));
            else
                text = formatCellValue(row.rightValues.value(c));
            cells << escapeMarkdownCell(text);
        }
        const QString line = QLatin1Char('|') + cells.join(QStringLiteral(" | ")) + QLatin1Char('|');
        totalBytes += line.toUtf8().size() + 1;
        lines << line;
        ++written;
    }
    if (written < report.rows.size()) {
        lines << QString();
        lines << quesail::trText(QStringLiteral("> 注：仅导出前 %1 行（共 %2 行）。"))
                     .arg(written)
                     .arg(report.rows.size());
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString ResultDiffDialog::exportResultDiffCsv(const ResultDiffReport &report, int maxRows) {
    QStringList lines;
    QStringList header{quesail::trText(QStringLiteral("状态")), quesail::trText(QStringLiteral("对齐键"))};
    for (const QString &col : report.columns)
        header << escapeCsvField(col);
    lines << header.join(QLatin1Char(','));

    const int limit = qBound(1, maxRows, report.rows.size());
    int written = 0;
    int totalBytes = 0;
    for (const ResultDiffRow &row : report.rows) {
        if (written >= limit || totalBytes >= kMaxExportBytes)
            break;
        QStringList fields{escapeCsvField(diffKindLabel(row.kind)), escapeCsvField(row.matchKey)};
        for (int c = 0; c < report.columns.size(); ++c) {
            QString text;
            if (row.kind == ResultDiffRowKind::Added)
                text = formatCellValue(row.rightValues.value(c), kMaxTooltipChars);
            else if (row.kind == ResultDiffRowKind::Removed)
                text = formatCellValue(row.leftValues.value(c), kMaxTooltipChars);
            else if (row.kind == ResultDiffRowKind::Modified && row.changedColumns.contains(c))
                text = QStringLiteral("%1 -> %2")
                           .arg(formatCellValue(row.leftValues.value(c), 512),
                                formatCellValue(row.rightValues.value(c), 512));
            else
                text = formatCellValue(row.rightValues.value(c), kMaxTooltipChars);
            fields << escapeCsvField(text);
        }
        const QString line = fields.join(QLatin1Char(','));
        totalBytes += line.toUtf8().size() + 1;
        lines << line;
        ++written;
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace quesail::ui
