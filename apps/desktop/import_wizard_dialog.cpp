#include "import_wizard_dialog.hpp"
#include "tabular_import_controls.hpp"
#include "task_tracker.hpp"
#include "quesail/i18n.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {

constexpr int kPreviewMaxRows = 200;
constexpr int kPreviewMaxCols = 256;
constexpr int kSqlPreviewMaxRows = 20;
constexpr int kMaxImportErrors = 100;
constexpr int kImportBatchSize = 250;

struct ImportColumnMapping {
    int sourceIndex = -1;
    QString sourceName;
    quesail::TableColumn targetColumn;
};

quesail::TabularConflictMode toCoreConflictMode(ImportWizardDialog::ImportConflictMode mode) {
    switch (mode) {
    case ImportWizardDialog::ImportConflictMode::IgnoreDuplicates:
        return quesail::TabularConflictMode::IgnoreDuplicates;
    case ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey:
        return quesail::TabularConflictMode::UpsertByPrimaryKey;
    case ImportWizardDialog::ImportConflictMode::FailOnConflict:
    default:
        return quesail::TabularConflictMode::FailOnConflict;
    }
}

QStringList mappedPrimaryKeys(const quesail::TableDefinition &tableDef,
                              const QVector<ImportColumnMapping> &mappings) {
    QList<QPair<int, QString>> pks;
    for (const auto &col : tableDef.columns) {
        if (col.primaryKey <= 0)
            continue;
        const bool mapped = std::any_of(mappings.cbegin(), mappings.cend(), [&](const auto &m) {
            return m.targetColumn.name.compare(col.name, Qt::CaseInsensitive) == 0;
        });
        if (mapped)
            pks.append({col.primaryKey, col.name});
    }
    std::stable_sort(pks.begin(), pks.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });
    QStringList names;
    names.reserve(pks.size());
    for (const auto &entry : pks)
        names << entry.second;
    return names;
}

QString cellSummary(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
    QString text = v.toString();
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    if (text.size() > 80)
        return text.left(80) + QStringLiteral("…");
    return text;
}

QString formatPreviewSqlLiteral(const QString &value, quesail::DatabaseKind kind, bool emptyAsNull) {
    if (emptyAsNull && value.isEmpty())
        return QStringLiteral("NULL");
    QString escaped = value;
    const bool pgEscape = quesail::usesPostgresResultValues(kind) && escaped.contains(QLatin1Char('\\'));
    if (pgEscape)
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return (pgEscape ? QStringLiteral("E'") : QStringLiteral("'")) + escaped + QLatin1Char('\'');
}

} // namespace

class ImportMappingModel final : public QAbstractTableModel {
public:
    struct Entry {
        int sourceIndex = -1;
        QString sourceName;
        QString sampleValue;
        int targetIndex = -1; // -1 means ignore
    };

    explicit ImportMappingModel(const quesail::TableDefinition &tableDef, QObject *parent = nullptr)
        : QAbstractTableModel(parent), tableDef_(tableDef) {}

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(entries_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("源列"));
        case 1: return quesail::trText(QStringLiteral("示例值"));
        case 2: return quesail::trText(QStringLiteral("目标字段"));
        case 3: return quesail::trText(QStringLiteral("目标类型"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
            return {};
        const auto &entry = entries_.at(index.row());
        if (role == Qt::ForegroundRole && index.column() == 2 && entry.targetIndex < 0)
            return QColor(QStringLiteral("#7e8fa2"));
        if (role != Qt::DisplayRole && role != Qt::EditRole)
            return {};
        switch (index.column()) {
        case 0: return entry.sourceName;
        case 1: return entry.sampleValue;
        case 2:
            if (role == Qt::EditRole)
                return entry.targetIndex;
            return entry.targetIndex >= 0 && entry.targetIndex < tableDef_.columns.size()
                ? tableDef_.columns.at(entry.targetIndex).name
                : QStringLiteral("<忽略>");
        case 3: {
            if (entry.targetIndex < 0 || entry.targetIndex >= tableDef_.columns.size())
                return QString();
            const auto &col = tableDef_.columns.at(entry.targetIndex);
            QStringList tags;
            if (!col.type.isEmpty())
                tags << col.type;
            if (col.primaryKey > 0)
                tags << QStringLiteral("PK");
            if (!col.nullable)
                tags << QStringLiteral("NOT NULL");
            return tags.join(QStringLiteral(" · "));
        }
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        auto f = QAbstractTableModel::flags(index);
        if (index.isValid() && index.column() == 2)
            f |= Qt::ItemIsEditable;
        return f;
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (role != Qt::EditRole || !index.isValid() || index.column() != 2)
            return false;
        const int targetIdx = value.toInt();
        if (targetIdx < -1 || targetIdx >= tableDef_.columns.size())
            return false;
        if (entries_[index.row()].targetIndex == targetIdx)
            return true;
        entries_[index.row()].targetIndex = targetIdx;
        emit dataChanged(this->index(index.row(), 2), this->index(index.row(), 3));
        return true;
    }

    void setSourceColumns(const QStringList &columns, const QVector<QVector<QVariant>> &rows) {
        beginResetModel();
        entries_.clear();
        entries_.reserve(columns.size());
        for (int c = 0; c < columns.size(); ++c) {
            Entry e;
            e.sourceIndex = c;
            e.sourceName = columns.at(c).isEmpty() ? quesail::trText(QStringLiteral("列 %1")).arg(c + 1) : columns.at(c);
            for (const auto &row : rows) {
                const QVariant cell = row.value(c);
                if (cell.isValid() && !cell.isNull() && !cell.toString().isEmpty()) {
                    e.sampleValue = cellSummary(cell);
                    break;
                }
            }
            e.targetIndex = findMatch(e.sourceName);
            entries_.push_back(std::move(e));
        }
        endResetModel();
    }

    void autoMatch() {
        if (entries_.isEmpty())
            return;
        for (int i = 0; i < entries_.size(); ++i)
            entries_[i].targetIndex = findMatch(entries_.at(i).sourceName);
        emit dataChanged(index(0, 2), index(int(entries_.size()) - 1, 3));
    }

    void clearMappings() {
        if (entries_.isEmpty())
            return;
        for (int i = 0; i < entries_.size(); ++i)
            entries_[i].targetIndex = -1;
        emit dataChanged(index(0, 2), index(int(entries_.size()) - 1, 3));
    }

    QVector<ImportColumnMapping> activeMappings() const {
        QVector<ImportColumnMapping> out;
        for (const auto &e : entries_) {
            if (e.targetIndex >= 0 && e.targetIndex < tableDef_.columns.size())
                out.push_back({e.sourceIndex, e.sourceName, tableDef_.columns.at(e.targetIndex)});
        }
        return out;
    }

    QString sourceNameAt(int row) const {
        return (row >= 0 && row < int(entries_.size())) ? entries_.at(row).sourceName : QString{};
    }

    void applyTemplateMappings(const QVector<quesail::TabularColumnMapping> &mappings) {
        if (entries_.isEmpty())
            return;
        for (int i = 0; i < int(entries_.size()); ++i) {
            entries_[i].targetIndex = -1;
            for (int m = 0; m < int(mappings.size()); ++m) {
                const auto &tm = mappings.at(m);
                if (tm.sourceName.compare(entries_.at(i).sourceName, Qt::CaseInsensitive) == 0) {
                    for (int c = 0; c < int(tableDef_.columns.size()); ++c) {
                        if (tableDef_.columns.at(c).name.compare(tm.targetColumn.name, Qt::CaseInsensitive) == 0) {
                            entries_[i].targetIndex = c;
                            break;
                        }
                    }
                    break;
                }
            }
        }
        emit dataChanged(index(0, 2), index(int(entries_.size()) - 1, 3));
    }

    const QVector<quesail::TableColumn> &targetColumns() const { return tableDef_.columns; }

private:
    int findMatch(const QString &sourceName) const {
        const QString trimmed = sourceName.trimmed();
        if (trimmed.isEmpty())
            return -1;
        for (int i = 0; i < tableDef_.columns.size(); ++i) {
            if (tableDef_.columns.at(i).name.compare(trimmed, Qt::CaseInsensitive) == 0)
                return i;
        }
        return -1;
    }

    quesail::TableDefinition tableDef_;
    QVector<Entry> entries_;
};

class MappingTargetDelegate final : public QStyledItemDelegate {
public:
    explicit MappingTargetDelegate(const ImportMappingModel *model, QObject *parent = nullptr)
        : QStyledItemDelegate(parent), model_(model) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const override {
        auto *combo = new quesail::ui::Select(parent);
        combo->addItem(QStringLiteral("<忽略>"), -1);
        const auto &cols = model_->targetColumns();
        for (int i = 0; i < cols.size(); ++i) {
            const auto &col = cols.at(i);
            const QString label = col.type.isEmpty()
                ? col.name
                : QStringLiteral("%1 (%2)").arg(col.name, col.type);
            combo->addItem(label, i);
        }
        connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this, combo](int) {
            auto *self = const_cast<MappingTargetDelegate *>(this);
            emit self->commitData(combo);
            emit self->closeEditor(combo);
        });
        return combo;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        const int targetIdx = index.data(Qt::EditRole).toInt();
        const int comboIdx = combo->findData(targetIdx);
        combo->setCurrentIndex(comboIdx >= 0 ? comboIdx : 0);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model, const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        model->setData(index, combo->currentData(), Qt::EditRole);
    }

private:
    const ImportMappingModel *model_;
};

class ImportPreviewModel final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(rows_.size());
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(columns_.size());
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        return columns_.value(section);
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const QVariant value = rows_.at(index.row()).value(index.column());
        const bool isNull = !value.isValid() || value.isNull();
        if (role == Qt::ForegroundRole && isNull)
            return QColor(QStringLiteral("#8291a1"));
        if (role != Qt::DisplayRole && role != Qt::ToolTipRole)
            return {};
        if (isNull)
            return QStringLiteral("NULL");
        QString text = value.userType() == QMetaType::QByteArray
            ? QString::fromLatin1(value.toByteArray().toHex())
            : value.toString();
        const int maxLen = role == Qt::ToolTipRole ? 1024 : 160;
        return text.size() > maxLen ? text.left(maxLen) + QStringLiteral("…") : text;
    }

    void setPreview(QStringList columns, QVector<QVector<QVariant>> rows) {
        beginResetModel();
        columns_ = std::move(columns);
        rows_ = std::move(rows);
        endResetModel();
    }

private:
    QStringList columns_;
    QVector<QVector<QVariant>> rows_;
};

ImportWizardDialog::ImportWizardDialog(const quesail::ConnectionProfile &profile,
                                       const quesail::CatalogNode &tableNode,
                                       const quesail::TableDefinition &tableDef,
                                       QWidget *parent)
    : quesail::ui::Dialog(parent), profile_(profile), tableNode_(tableNode), tableDef_(tableDef) {
    setObjectName(QStringLiteral("importWizardDialog"));
    setWindowTitle(QStringLiteral("导入数据"));
    resize(880, 660);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(8);
    auto *titleLabel = new QLabel(QStringLiteral("导入数据到表"), this);
    titleLabel->setObjectName(QStringLiteral("sectionTitle"));
    headerRow->addWidget(titleLabel);
    const QString targetText = quesail::tableQualifiedName(profile_, tableNode_).isEmpty()
        ? tableNode_.object
        : quesail::tableQualifiedName(profile_, tableNode_);
    headerRow->addWidget(quesail::ui::makeBadgeLabel(targetText, QStringLiteral("dev"), this));
    headerRow->addStretch();
    root->addLayout(headerRow);

    globalSourceBanner_ = new QLabel(formatImportSourceBanner(QString()), this);
    globalSourceBanner_->setObjectName(QStringLiteral("importGlobalSourceBanner"));
    globalSourceBanner_->setTextFormat(Qt::PlainText);
    globalSourceBanner_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    globalSourceBanner_->setProperty("muted", true);
    root->addWidget(globalSourceBanner_);

    auto *sourceCard = new QFrame(this);
    quesail::ui::styleCardPanel(sourceCard);
    auto *sourceLayout = new QVBoxLayout(sourceCard);
    sourceLayout->setContentsMargins(12, 10, 12, 10);
    sourceLayout->setSpacing(8);

    auto *fileRow = new QHBoxLayout;
    fileRow->setSpacing(8);
    fileRow->addWidget(new QLabel(QStringLiteral("源文件"), sourceCard));
    filePath_ = new quesail::ui::TextInput(sourceCard);
    filePath_->setObjectName(QStringLiteral("importSourcePath"));
    filePath_->setReadOnly(true);
    filePath_->setPlaceholderText(QStringLiteral("请选择 .xlsx、.csv、.tsv、.json、.jsonl 或 .ndjson 文件"));
    fileRow->addWidget(filePath_, 1);
    browseButton_ = new quesail::ui::PushButton(QStringLiteral("选择文件"), sourceCard);
    browseButton_->setObjectName(QStringLiteral("importBrowseButton"));
    fileRow->addWidget(browseButton_);
    sourceLayout->addLayout(fileRow);

    auto *optionsRow = new QHBoxLayout;
    optionsRow->setSpacing(12);
    sheetLabel_ = new QLabel(QStringLiteral("工作表"), sourceCard);
    sheetSelect_ = new quesail::ui::Select(sourceCard);
    sheetSelect_->setObjectName(QStringLiteral("importSheetSelect"));
    sheetSelect_->setMinimumWidth(160);
    optionsRow->addWidget(sheetLabel_);
    optionsRow->addWidget(sheetSelect_);

    delimiterLabel_ = new QLabel(QStringLiteral("分隔符"), sourceCard);
    delimiterSelect_ = new quesail::ui::Select(sourceCard);
    delimiterSelect_->setObjectName(QStringLiteral("importDelimiterSelect"));
    delimiterSelect_->addItem(QStringLiteral("自动"), QStringLiteral("auto"));
    delimiterSelect_->addItem(QStringLiteral("逗号 (,)"), QStringLiteral(","));
    delimiterSelect_->addItem(QStringLiteral("制表符 (Tab)"), QStringLiteral("\t"));
    delimiterSelect_->addItem(QStringLiteral("分号 (;)"), QStringLiteral(";"));
    delimiterSelect_->addItem(QStringLiteral("竖线 (|)"), QStringLiteral("|"));
    optionsRow->addWidget(delimiterLabel_);
    optionsRow->addWidget(delimiterSelect_);

    firstRowHeader_ = new quesail::ui::CheckBox(QStringLiteral("首行作为列名"), sourceCard);
    firstRowHeader_->setChecked(true);
    optionsRow->addWidget(firstRowHeader_);

    emptyAsNull_ = new quesail::ui::CheckBox(QStringLiteral("空文本视为 NULL"), sourceCard);
    emptyAsNull_->setChecked(true);
    optionsRow->addWidget(emptyAsNull_);
    commaDecimal_ = new quesail::ui::CheckBox(QStringLiteral("欧式逗号小数 (12,34 → 12.34)"), sourceCard);
    commaDecimal_->setObjectName(QStringLiteral("importCommaDecimalCheck"));
    commaDecimal_->setChecked(false);
    optionsRow->addWidget(commaDecimal_);
    optionsRow->addStretch();
    sourceLayout->addLayout(optionsRow);

    optionsBar_ = new TabularSourceOptionsBar(true, sourceCard);
    sourceLayout->addWidget(optionsBar_);

    auto *txRow = new QHBoxLayout;
    txRow->setSpacing(14);
    useTransaction_ = new quesail::ui::CheckBox(QStringLiteral("在事务中导入"), sourceCard);
    useTransaction_->setChecked(true);
    txRow->addWidget(useTransaction_);
    stopOnError_ = new quesail::ui::CheckBox(QStringLiteral("遇到错误时停止"), sourceCard);
    stopOnError_->setChecked(true);
    txRow->addWidget(stopOnError_);
    ignoreDuplicates_ = new quesail::ui::CheckBox(QStringLiteral("冲突时忽略重复行"), sourceCard);
    ignoreDuplicates_->setObjectName(QStringLiteral("importIgnoreDuplicatesCheck"));
    ignoreDuplicates_->setChecked(false);
    ignoreDuplicates_->hide();
    txRow->addWidget(new QLabel(QStringLiteral("冲突策略"), sourceCard));
    conflictModeSelect_ = new quesail::ui::Select(sourceCard);
    conflictModeSelect_->setObjectName(QStringLiteral("importConflictModeSelect"));
    conflictModeSelect_->addItem(QStringLiteral("遇到重复报错"), static_cast<int>(ImportConflictMode::FailOnConflict));
    conflictModeSelect_->addItem(QStringLiteral("忽略重复行"), static_cast<int>(ImportConflictMode::IgnoreDuplicates));
    conflictModeSelect_->addItem(QStringLiteral("按主键更新 (Upsert)"), static_cast<int>(ImportConflictMode::UpsertByPrimaryKey));
    txRow->addWidget(conflictModeSelect_);
    txRow->addStretch();
    summaryLabel_ = new QLabel(QStringLiteral("未加载文件"), sourceCard);
    summaryLabel_->setObjectName(QStringLiteral("muted"));
    txRow->addWidget(summaryLabel_);
    sourceLayout->addLayout(txRow);
    root->addWidget(sourceCard);

    tabs_ = new QTabWidget(this);

    auto *mappingPage = new QWidget(tabs_);
    auto *mappingLayout = new QVBoxLayout(mappingPage);
    mappingLayout->setContentsMargins(8, 8, 8, 8);
    mappingLayout->setSpacing(6);
    auto *mappingBar = new QHBoxLayout;
    autoMapButton_ = new quesail::ui::PushButton(QStringLiteral("自动匹配"), mappingPage);
    clearMapButton_ = new quesail::ui::PushButton(QStringLiteral("清空映射"), mappingPage);
    transformButton_ = new quesail::ui::PushButton(QStringLiteral("列清洗规则"), mappingPage);
    transformButton_->setObjectName(QStringLiteral("importColumnTransformButton"));
    saveTemplateButton_ = new quesail::ui::PushButton(QStringLiteral("保存模板"), mappingPage);
    saveTemplateButton_->setObjectName(QStringLiteral("importSaveTemplateButton"));
    loadTemplateButton_ = new quesail::ui::PushButton(QStringLiteral("加载模板"), mappingPage);
    loadTemplateButton_->setObjectName(QStringLiteral("importLoadTemplateButton"));
    rejectedPathButton_ = new quesail::ui::PushButton(QStringLiteral("失败行导出"), mappingPage);
    rejectedPathButton_->setObjectName(QStringLiteral("importRejectedPathButton"));
    mappingBar->addWidget(autoMapButton_);
    mappingBar->addWidget(clearMapButton_);
    mappingBar->addWidget(transformButton_);
    mappingBar->addWidget(saveTemplateButton_);
    mappingBar->addWidget(loadTemplateButton_);
    mappingBar->addWidget(rejectedPathButton_);
    mappingBar->addStretch();
    mappingLayout->addLayout(mappingBar);

    mappingModel_ = new ImportMappingModel(tableDef_, mappingPage);
    mappingView_ = new QTableView(mappingPage);
    mappingView_->setObjectName(QStringLiteral("importMappingTable"));
    mappingView_->setModel(mappingModel_);
    mappingView_->setItemDelegateForColumn(2, new MappingTargetDelegate(mappingModel_, mappingView_));
    mappingView_->setAlternatingRowColors(true);
    mappingView_->setSelectionBehavior(QAbstractItemView::SelectRows);
    mappingView_->setEditTriggers(QAbstractItemView::CurrentChanged |
                                  QAbstractItemView::SelectedClicked |
                                  QAbstractItemView::DoubleClicked);
    mappingView_->verticalHeader()->setDefaultSectionSize(26);
    mappingView_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    mappingView_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    mappingView_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    mappingView_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    mappingLayout->addWidget(mappingView_, 1);
    tabs_->addTab(mappingPage, QStringLiteral("字段映射"));

    auto *previewPage = new QWidget(tabs_);
    auto *previewLayout = new QVBoxLayout(previewPage);
    previewLayout->setContentsMargins(8, 8, 8, 8);
    previewModel_ = new ImportPreviewModel(previewPage);
    previewView_ = new QTableView(previewPage);
    previewView_->setObjectName(QStringLiteral("importPreviewTable"));
    previewView_->setModel(previewModel_);
    previewView_->setAlternatingRowColors(true);
    previewView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewView_->verticalHeader()->setDefaultSectionSize(24);
    previewView_->horizontalHeader()->setDefaultSectionSize(140);
    previewLayout->addWidget(previewView_, 1);
    tabs_->addTab(previewPage, QStringLiteral("数据预览"));

    sqlPreviewPage_ = new QWidget(tabs_);
    auto *sqlPreviewLayout = new QVBoxLayout(sqlPreviewPage_);
    sqlPreviewLayout->setContentsMargins(8, 8, 8, 8);
    sqlPreviewLayout->setSpacing(6);
    auto *sqlPreviewBar = new QHBoxLayout;
    copyImportSqlButton_ = new quesail::ui::PushButton(QStringLiteral("复制 SQL"), sqlPreviewPage_);
    copyImportSqlButton_->setObjectName(QStringLiteral("copyImportSqlButton"));
    openImportSqlButton_ = new quesail::ui::PushButton(QStringLiteral("在新建查询中打开"), sqlPreviewPage_);
    openImportSqlButton_->setObjectName(QStringLiteral("openImportSqlButton"));
    sqlPreviewBar->addWidget(copyImportSqlButton_);
    sqlPreviewBar->addWidget(openImportSqlButton_);
    sqlPreviewBar->addStretch();
    sqlPreviewLayout->addLayout(sqlPreviewBar);

    sqlPreviewEdit_ = new QPlainTextEdit(sqlPreviewPage_);
    sqlPreviewEdit_->setObjectName(QStringLiteral("importSqlPreviewEdit"));
    sqlPreviewEdit_->setReadOnly(true);
    sqlPreviewEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    sqlPreviewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreviewLayout->addWidget(sqlPreviewEdit_, 1);
    tabs_->addTab(sqlPreviewPage_, QStringLiteral("SQL 预览"));

    root->addWidget(tabs_, 1);

    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 0);
    progressBar_->setTextVisible(false);
    progressBar_->hide();
    root->addWidget(progressBar_);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QString(), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    statusLabel_->setWordWrap(true);
    root->addWidget(statusLabel_);

    errorLog_ = new QPlainTextEdit(this);
    errorLog_->setObjectName(QStringLiteral("importErrorLog"));
    errorLog_->setReadOnly(true);
    errorLog_->setMaximumHeight(110);
    errorLog_->hide();
    root->addWidget(errorLog_);

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    stopButton_ = new quesail::ui::PushButton(QStringLiteral("停止"), this);
    stopButton_->setEnabled(false);
    startButton_ = new quesail::ui::PushButton(QStringLiteral("开始导入"), this);
    startButton_->setProperty("primary", true);
    startButton_->setDefault(true);
    closeButton_ = new quesail::ui::PushButton(QStringLiteral("关闭"), this);
    footer->addWidget(stopButton_);
    footer->addWidget(startButton_);
    footer->addWidget(closeButton_);
    root->addLayout(footer);

    connect(browseButton_, &QPushButton::clicked, this, &ImportWizardDialog::chooseFile);
    connect(sheetSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { reloadPreview(); });
    connect(delimiterSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { reloadPreview(); });
    connect(firstRowHeader_, &QCheckBox::toggled, this, [this](bool) { reloadPreview(); });
    connect(emptyAsNull_, &QCheckBox::toggled, this, [this](bool) { updateSqlPreview(); });
    connect(useTransaction_, &QCheckBox::toggled, this, [this](bool) { updateSqlPreview(); });
    connect(conflictModeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        const auto mode = static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt());
        {
            const QSignalBlocker blocker(ignoreDuplicates_);
            ignoreDuplicates_->setChecked(mode == ImportConflictMode::IgnoreDuplicates);
        }
        updateSqlPreview();
    });
    connect(ignoreDuplicates_, &QCheckBox::toggled, this, [this](bool checked) {
        const int targetIdx = conflictModeSelect_->findData(
            static_cast<int>(checked ? ImportConflictMode::IgnoreDuplicates : ImportConflictMode::FailOnConflict));
        if (targetIdx >= 0 && conflictModeSelect_->currentIndex() != targetIdx) {
            const QSignalBlocker blocker(conflictModeSelect_);
            conflictModeSelect_->setCurrentIndex(targetIdx);
        }
        updateSqlPreview();
    });
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int index) {
        if (tabs_->widget(index) == sqlPreviewPage_)
            updateSqlPreview();
    });
    connect(copyImportSqlButton_, &QPushButton::clicked, this, [this] {
        updateSqlPreview();
        const QString sql = sqlPreviewEdit_->toPlainText();
        if (!sql.isEmpty())
            QApplication::clipboard()->setText(sql);
        statusLabel_->setText(QStringLiteral("已复制预览 SQL 到剪贴板"));
    });
    connect(openImportSqlButton_, &QPushButton::clicked, this, [this] {
        updateSqlPreview();
        const QString sql = sqlPreviewEdit_->toPlainText();
        emit openSqlInNewQueryRequested(sql);
        reject();
    });
    connect(autoMapButton_, &QPushButton::clicked, this, [this] {
        mappingModel_->autoMatch();
        updateControls();
    });
    connect(clearMapButton_, &QPushButton::clicked, this, [this] {
        mappingModel_->clearMappings();
        updateControls();
    });
    connect(transformButton_, &QPushButton::clicked, this, &ImportWizardDialog::editSelectedColumnTransform);
    connect(saveTemplateButton_, &QPushButton::clicked, this, &ImportWizardDialog::saveTemplate);
    connect(loadTemplateButton_, &QPushButton::clicked, this, &ImportWizardDialog::loadTemplate);
    connect(rejectedPathButton_, &QPushButton::clicked, this, &ImportWizardDialog::chooseRejectedRowsPath);
    connect(optionsBar_, &TabularSourceOptionsBar::optionsChanged, this, [this] { reloadPreview(); });
    connect(mappingModel_, &QAbstractItemModel::dataChanged, this, [this] { updateControls(); });
    connect(mappingModel_, &QAbstractItemModel::modelReset, this, [this] { updateControls(); });
    connect(startButton_, &QPushButton::clicked, this, &ImportWizardDialog::startImport);
    connect(stopButton_, &QPushButton::clicked, this, &ImportWizardDialog::stopImport);
    connect(closeButton_, &QPushButton::clicked, this, &ImportWizardDialog::reject);

    updateControls();
}

QString ImportWizardDialog::formatImportSourceBanner(const QString &filePath) {
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("原文件：未选择导入文件");
    const QFileInfo info(trimmed);
    const QString nativePath = QDir::toNativeSeparators(info.absoluteFilePath().isEmpty() ? trimmed : info.absoluteFilePath());
    return quesail::trText(QStringLiteral("原文件：%1 · %2")).arg(info.fileName().isEmpty() ? trimmed : info.fileName(), nativePath);
}

ImportWizardDialog::~ImportWizardDialog() {
    if (previewCancel_)
        previewCancel_->store(true);
    if (importCancel_)
        importCancel_->store(true);
    if (previewThread_) {
        previewThread_->wait();
        delete previewThread_;
        previewThread_ = nullptr;
    }
    if (importThread_) {
        importThread_->wait();
        delete importThread_;
        importThread_ = nullptr;
    }
}

void ImportWizardDialog::reject() {
    if (importing_) {
        stopImport();
        if (importThread_)
            importThread_->wait();
    }
    if (previewCancel_)
        previewCancel_->store(true);
    if (previewThread_)
        previewThread_->wait();
    quesail::ui::Dialog::reject();
}

void ImportWizardDialog::chooseFile() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this,
        QStringLiteral("选择导入文件（可多选 CSV/TSV/JSONL）"),
        quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("数据文件 (*.xlsx *.csv *.tsv *.json *.jsonl *.ndjson);;Excel 工作簿 (*.xlsx);;CSV 文件 (*.csv);;TSV 文件 (*.tsv);;JSON 文件 (*.json *.jsonl *.ndjson);;所有文件 (*)"));
    if (paths.isEmpty())
        return;

    batchSourceFiles_ = paths;
    const QString path = paths.front();
    filePath_->setText(path);
    if (globalSourceBanner_) {
        globalSourceBanner_->setText(formatImportBatchBanner(batchSourceFiles_));
        globalSourceBanner_->setToolTip(QDir::toNativeSeparators(paths.join(QLatin1Char('\n'))));
    }
    resolvedFormat_ = quesail::detectTabularSourceFormat(path);
    isXlsx_ = (resolvedFormat_ == quesail::TabularSourceFormat::Xlsx);
    if (optionsBar_)
        optionsBar_->setFormatHint(resolvedFormat_);
    {
        const QSignalBlocker blocker(sheetSelect_);
        sheetSelect_->clear();
    }
    errorLog_->clear();
    errorLog_->hide();
    reloadPreview();
}

quesail::TabularSourceOptions ImportWizardDialog::currentSourceOptions(int sheetIndex) const {
    quesail::TabularSourceOptions opts = optionsBar_
                                             ? optionsBar_->currentOptions(resolvedFormat_, sheetIndex)
                                             : quesail::TabularSourceOptions{};
    opts.format = quesail::TabularSourceFormat::Auto;
    opts.csvDelimiter = delimiterSelect_->currentData().toString();
    opts.sheetIndex = sheetIndex;
    if (!firstRowHeader_->isChecked()) {
        opts.headerRow = 0;
        opts.dataStartRow = 1;
    } else if (opts.headerRow <= 0) {
        opts.headerRow = 1;
        if (opts.dataStartRow <= 1)
            opts.dataStartRow = 2;
    }
    return opts;
}

QVector<quesail::TabularColumnMapping> ImportWizardDialog::buildTabularMappings() const {
    const auto active = mappingModel_->activeMappings();
    QVector<quesail::TabularColumnMapping> out;
    out.reserve(int(active.size()));
    const bool emptyNull = emptyAsNull_->isChecked();
    const bool commaDec = commaDecimal_ && commaDecimal_->isChecked();
    for (int i = 0; i < int(active.size()); ++i) {
        quesail::TabularColumnMapping m;
        m.sourceIndex = active.at(i).sourceIndex;
        m.sourceName = active.at(i).sourceName;
        m.targetColumn = active.at(i).targetColumn;
        m.transform = columnTransforms_.value(m.sourceName);
        m.transform.emptyAsNull = emptyNull;
        if (commaDec)
            m.transform.commaDecimal = true;
        out.push_back(std::move(m));
    }
    return out;
}

void ImportWizardDialog::editSelectedColumnTransform() {
    const QModelIndex cur = mappingView_->currentIndex();
    if (!cur.isValid()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("列清洗规则"), QStringLiteral("请先在字段映射表中选中一行源列。"));
        return;
    }
    const QString srcName = mappingModel_->sourceNameAt(cur.row());
    TabularColumnTransformDialog dlg(srcName, columnTransforms_.value(srcName), this);
    QPointer<ImportWizardDialog> self(this);
    if (dlg.exec() == QDialog::Accepted && self) {
        self->columnTransforms_.insert(srcName, dlg.resultTransform());
        self->statusLabel_->setText(quesail::trText(QStringLiteral("已更新列清洗规则：%1")).arg(srcName));
    }
}

void ImportWizardDialog::saveTemplate() {
    quesail::TabularImportTemplate tpl;
    tpl.name = tableNode_.object.isEmpty() ? QStringLiteral("import_template") : tableNode_.object;
    tpl.source = currentSourceOptions(qMax(0, sheetSelect_->currentIndex()));
    tpl.writeMode = optionsBar_ ? optionsBar_->writeMode() : quesail::TabularWriteMode::Append;
    tpl.conflictMode = toCoreConflictMode(static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt()));
    tpl.conflictKeyColumns = mappedPrimaryKeys(tableDef_, mappingModel_->activeMappings());
    tpl.mappings = buildTabularMappings();
    tpl.useTransaction = useTransaction_->isChecked();
    tpl.stopOnError = stopOnError_->isChecked();
    tpl.preferBulkFastPath = optionsBar_ ? optionsBar_->preferBulkFastPath() : true;
    if (quesail::ui::saveTabularImportTemplateFile(this, tpl))
        statusLabel_->setText(QStringLiteral("已保存导入模板"));
}

void ImportWizardDialog::loadTemplate() {
    quesail::TabularImportTemplate tpl;
    if (!quesail::ui::loadTabularImportTemplateFile(this, &tpl))
        return;
    if (optionsBar_) {
        optionsBar_->applyOptions(tpl.source);
        optionsBar_->setWriteMode(tpl.writeMode);
        optionsBar_->setPreferBulkFastPath(tpl.preferBulkFastPath);
    }
    const int dIdx = delimiterSelect_->findData(tpl.source.csvDelimiter);
    if (dIdx >= 0) delimiterSelect_->setCurrentIndex(dIdx);
    firstRowHeader_->setChecked(tpl.source.headerRow > 0);
    useTransaction_->setChecked(tpl.useTransaction);
    stopOnError_->setChecked(tpl.stopOnError);
    const int cIdx = conflictModeSelect_->findData(int(tpl.conflictMode));
    if (cIdx >= 0) conflictModeSelect_->setCurrentIndex(cIdx);
    columnTransforms_.clear();
    for (int i = 0; i < int(tpl.mappings.size()); ++i) {
        const auto &m = tpl.mappings.at(i);
        if (!m.sourceName.isEmpty() && m.transform.hasAnyRule())
            columnTransforms_.insert(m.sourceName, m.transform);
    }
    mappingModel_->applyTemplateMappings(tpl.mappings);
    updateControls();
    statusLabel_->setText(QStringLiteral("已加载导入模板"));
}

void ImportWizardDialog::chooseRejectedRowsPath() {
    const QString path = quesail::ui::chooseRejectedRowsCsvPath(this, tableNode_.object);
    if (path.isEmpty())
        return;
    rejectedRowsPath_ = path;
    quesail::ui::setStatusLabelText(
        statusLabel_,
        quesail::trText(QStringLiteral("失败行将导出至：%1")).arg(QFileInfo(path).fileName()),
        quesail::ui::StatusTone::Info);
}

QString ImportWizardDialog::formatImportBatchBanner(const QStringList &filePaths) {
    if (filePaths.isEmpty())
        return QStringLiteral("当前数据源：尚未选择导入文件");
    if (filePaths.size() == 1)
        return formatImportSourceBanner(filePaths.front());
    const QFileInfo firstInfo(filePaths.front());
    return quesail::trText(QStringLiteral("已选 %1 个文件（首个：%2）"))
        .arg(filePaths.size())
        .arg(firstInfo.fileName());
}

QVector<ImportWizardDialog::CsvParsedCell> ImportWizardDialog::parseCsvLineWithQuotes(const QString &line,
                                                                                        QChar delimiter) {
    QVector<CsvParsedCell> cells;
    QString field;
    bool inQuotes = false;
    bool fieldWasQuoted = false;
    bool atFieldStart = true;

    const int n = line.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = line.at(i);
        if (inQuotes) {
            if (ch == QLatin1Char('"')) {
                if (i + 1 < n && line.at(i + 1) == QLatin1Char('"')) {
                    field.append(QLatin1Char('"'));
                    ++i;
                } else {
                    inQuotes = false;
                }
            } else {
                field.append(ch);
            }
            continue;
        }
        if (atFieldStart && ch == QLatin1Char('"')) {
            inQuotes = true;
            fieldWasQuoted = true;
            atFieldStart = false;
        } else if (ch == delimiter) {
            cells.push_back({field, fieldWasQuoted});
            field.clear();
            fieldWasQuoted = false;
            atFieldStart = true;
        } else if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            break;
        } else {
            field.append(ch);
            atFieldStart = false;
        }
    }
    cells.push_back({field, fieldWasQuoted});
    return cells;
}

QVariant ImportWizardDialog::resolveImportedCellValue(const CsvParsedCell &cell,
                                                      bool unquotedEmptyAsNull,
                                                      bool allEmptyAsNull) {
    if (cell.text.isEmpty()) {
        if (allEmptyAsNull)
            return QVariant{};
        if (unquotedEmptyAsNull && !cell.quoted)
            return QVariant{};
        return QStringLiteral("");
    }
    if (!cell.quoted && cell.text.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0)
        return QVariant{};
    return cell.text;
}

QVariant ImportWizardDialog::normalizeEuropeanDecimal(const QVariant &value,
                                                      const QString &targetColumnType,
                                                      bool enabled) {
    if (!enabled || !value.isValid() || value.isNull())
        return value;
    const QString upperType = targetColumnType.trimmed().section(QLatin1Char('('), 0, 0).trimmed().toUpper();
    const bool numericTarget =
        upperType == QLatin1String("DECIMAL") || upperType == QLatin1String("NUMERIC") ||
        upperType == QLatin1String("NUMBER") || upperType == QLatin1String("FLOAT") ||
        upperType == QLatin1String("DOUBLE") || upperType == QLatin1String("DOUBLE PRECISION") ||
        upperType == QLatin1String("REAL") || upperType == QLatin1String("MONEY");
    if (!numericTarget)
        return value;

    const QString raw = value.toString().trimmed();
    // Accept optional sign, optional dot/space thousands groups, and single decimal comma: e.g. "1.234,56" or "-12,5"
    static const QRegularExpression euRe(
        QStringLiteral("\\A([+-]?(?:\\d{1,3}(?:\\.\\d{3})+|\\d+)),(\\d+)\\z"));
    const auto m = euRe.match(raw);
    if (!m.hasMatch())
        return value;
    QString intPart = m.captured(1);
    intPart.remove(QLatin1Char('.'));
    return intPart + QLatin1Char('.') + m.captured(2);
}

void ImportWizardDialog::reloadPreview() {
    const QString path = filePath_->text().trimmed();
    if (path.isEmpty()) {
        previewLoaded_ = false;
        previewRows_.clear();
        updateControls();
        return;
    }

    if (previewCancel_)
        previewCancel_->store(true);
    if (previewThread_) {
        previewThread_->wait();
        delete previewThread_;
        previewThread_ = nullptr;
    }

    const quint64 generation = ++previewGeneration_;
    loadingPreview_ = true;
    previewLoaded_ = false;
    statusLabel_->setText(QStringLiteral("正在读取文件预览"));
    updateControls();

    const auto opts = currentSourceOptions(qMax(0, sheetSelect_->currentIndex()));
    auto cancel = quesail::cancellation();
    previewCancel_ = cancel;

    QPointer<ImportWizardDialog> self(this);
    previewThread_ = QThread::create([self, generation, path, opts, cancel] {
        LoadedSourcePreview result;
        try {
            const auto preview = quesail::loadTabularPreview(path, opts, kPreviewMaxRows, kPreviewMaxCols);
            result.resolvedFormat = preview.resolvedFormat;
            result.detectedEncoding = preview.detectedEncoding;
            result.isXlsx = (preview.resolvedFormat == quesail::TabularSourceFormat::Xlsx);
            result.sheets = preview.sheets;
            result.selectedSheet = preview.selectedSheet;
            result.detectedDelimiter = preview.detectedDelimiter;
            result.columns = preview.headers;
            result.rows = preview.rows;
            result.totalRowsEstimate = preview.totalRowsEstimate;
            result.truncated = preview.truncated;
            result.error = preview.error;
        } catch (const std::exception &e) {
            result.error = QString::fromUtf8(e.what());
        } catch (...) {
            result.error = quesail::trText(QStringLiteral("未知内部异常"));
        }

        if (cancel->load())
            return;
        if (self) {
            QMetaObject::invokeMethod(self, [self, generation, result] {
                if (self)
                    self->applyLoadedPreview(generation, result);
            }, Qt::QueuedConnection);
        }
    });
    previewThread_->start();
}

void ImportWizardDialog::applyLoadedPreview(quint64 generation, const LoadedSourcePreview &preview) {
    if (generation != previewGeneration_)
        return;
    loadingPreview_ = false;
    resolvedFormat_ = preview.resolvedFormat;
    isXlsx_ = preview.isXlsx;
    if (optionsBar_)
        optionsBar_->setFormatHint(resolvedFormat_);

    if (!preview.error.isEmpty()) {
        previewLoaded_ = false;
        previewRows_.clear();
        previewModel_->setPreview({}, {});
        mappingModel_->setSourceColumns({}, {});
        summaryLabel_->setText(QStringLiteral("文件读取失败"));
        quesail::ui::setStatusLabelText(statusLabel_, preview.error, quesail::ui::StatusTone::Error);
        quesail::ui::MessageDialog::warning(this, QStringLiteral("读取文件失败"), preview.error);
        updateControls();
        return;
    }

    if (preview.isXlsx) {
        const QSignalBlocker blocker(sheetSelect_);
        if (sheetSelect_->count() != int(preview.sheets.size())) {
            sheetSelect_->clear();
            sheetSelect_->addItems(preview.sheets);
        }
        if (preview.selectedSheet >= 0 && preview.selectedSheet < sheetSelect_->count())
            sheetSelect_->setCurrentIndex(preview.selectedSheet);
    }

    previewRows_ = preview.rows;
    previewModel_->setPreview(preview.columns, preview.rows);
    mappingModel_->setSourceColumns(preview.columns, preview.rows);
    previewLoaded_ = !preview.columns.isEmpty();

    const QString fmtTag = quesail::tabularSourceFormatLabel(preview.resolvedFormat);
    const QString countText = preview.truncated
        ? quesail::trText(QStringLiteral("%1 · %2 · 预览前 %3 行 · %4 列"))
              .arg(fmtTag, preview.detectedEncoding)
              .arg(int(preview.rows.size()))
              .arg(int(preview.columns.size()))
        : quesail::trText(QStringLiteral("%1 · %2 · 共 %3 行 · %4 列"))
              .arg(fmtTag, preview.detectedEncoding)
              .arg(int(preview.rows.size()))
              .arg(int(preview.columns.size()));
    summaryLabel_->setText(countText);
    statusLabel_->setText(previewLoaded_
                              ? QStringLiteral("请核对字段映射后点击“开始导入”")
                              : QStringLiteral("文件中没有可导入的数据列"));
    updateControls();
}

void ImportWizardDialog::updateControls() {
    const bool busy = importing_ || loadingPreview_;
    const bool isDelimited = (resolvedFormat_ == quesail::TabularSourceFormat::Csv ||
                              resolvedFormat_ == quesail::TabularSourceFormat::Tsv ||
                              resolvedFormat_ == quesail::TabularSourceFormat::Auto);
    sheetLabel_->setVisible(isXlsx_);
    sheetSelect_->setVisible(isXlsx_);
    delimiterLabel_->setVisible(isDelimited);
    delimiterSelect_->setVisible(isDelimited);

    browseButton_->setEnabled(!importing_);
    sheetSelect_->setEnabled(!busy && isXlsx_ && sheetSelect_->count() > 0);
    delimiterSelect_->setEnabled(!busy && isDelimited);
    firstRowHeader_->setEnabled(!busy && !isXlsx_ && isDelimited);
    emptyAsNull_->setEnabled(!importing_);
    useTransaction_->setEnabled(!importing_);
    stopOnError_->setEnabled(!importing_);
    ignoreDuplicates_->setEnabled(!importing_);
    conflictModeSelect_->setEnabled(!importing_);
    autoMapButton_->setEnabled(!importing_ && previewLoaded_);
    clearMapButton_->setEnabled(!importing_ && previewLoaded_);
    if (transformButton_) transformButton_->setEnabled(!importing_ && previewLoaded_);
    if (saveTemplateButton_) saveTemplateButton_->setEnabled(!importing_ && previewLoaded_);
    if (loadTemplateButton_) loadTemplateButton_->setEnabled(!importing_);
    if (rejectedPathButton_) rejectedPathButton_->setEnabled(!importing_);
    mappingView_->setEnabled(!importing_);

    const bool hasMapping = !mappingModel_->activeMappings().isEmpty();
    const bool canUseSqlPreview = !busy && previewLoaded_ && hasMapping && !previewRows_.isEmpty();
    copyImportSqlButton_->setEnabled(canUseSqlPreview);
    openImportSqlButton_->setEnabled(canUseSqlPreview);
    startButton_->setEnabled(!busy && previewLoaded_ && hasMapping);
    stopButton_->setEnabled(importing_);
    closeButton_->setEnabled(!importing_);
    updateSqlPreview();
}

QString ImportWizardDialog::buildInsertPreviewSql(quesail::DatabaseKind kind,
                                                  const QString &schema,
                                                  const QString &table,
                                                  const QStringList &targetColumns,
                                                  const QList<QStringList> &sampleRows,
                                                  bool emptyAsNull,
                                                  bool useTransaction,
                                                  int maxRows,
                                                  bool ignoreDuplicates) {
    return buildInsertPreviewSql(
        kind, schema, table, targetColumns, sampleRows, emptyAsNull, useTransaction, maxRows,
        ignoreDuplicates ? ImportConflictMode::IgnoreDuplicates : ImportConflictMode::FailOnConflict,
        {});
}

QString ImportWizardDialog::buildInsertPreviewSql(quesail::DatabaseKind kind,
                                                  const QString &schema,
                                                  const QString &table,
                                                  const QStringList &targetColumns,
                                                  const QList<QStringList> &sampleRows,
                                                  bool emptyAsNull,
                                                  bool useTransaction,
                                                  int maxRows,
                                                  ImportConflictMode conflictMode,
                                                  const QStringList &primaryKeyColumns) {
    const QString trimmedTable = table.trimmed();
    if (trimmedTable.isEmpty())
        return QStringLiteral("-- 目标表名为空，无法生成 SQL 预览\n");
    if (targetColumns.isEmpty())
        return QStringLiteral("-- 请至少映射一个目标字段以生成 SQL 预览\n");
    if (sampleRows.isEmpty() || maxRows <= 0)
        return QStringLiteral("-- 暂无可预览的数据行\n");

    const QString trimmedSchema = schema.trimmed();
    const QString qualifiedTable = trimmedSchema.isEmpty()
        ? quesail::quoteIdentifier(trimmedTable, kind)
        : quesail::quoteIdentifier(trimmedSchema, kind) + QLatin1Char('.') +
              quesail::quoteIdentifier(trimmedTable, kind);

    const quesail::TabularInsertPlan insertPlan = quesail::buildTabularInsertPlan(
        kind, qualifiedTable, targetColumns, toCoreConflictMode(conflictMode), primaryKeyColumns);

    const int rowCount = qMin(maxRows, int(sampleRows.size()));
    QStringList lines;
    lines.reserve(rowCount + 5);
    if (!insertPlan.nativeConflictSupported && !insertPlan.notice.isEmpty())
        lines << insertPlan.notice;
    if (sampleRows.size() > maxRows) {
        lines << quesail::trText(QStringLiteral("-- 仅预览前 %1 行（共 %2 行样本数据）"))
                     .arg(maxRows)
                     .arg(sampleRows.size());
    }

    if (useTransaction) {
        lines << (kind == quesail::DatabaseKind::SQLServer
                      ? QStringLiteral("BEGIN TRANSACTION;")
                      : QStringLiteral("BEGIN;"));
    }

    const bool oracleMerge = insertPlan.usesMerge &&
                             (quesail::usesOracleSql(kind) || kind == quesail::DatabaseKind::Dameng);
    for (int r = 0; r < rowCount; ++r) {
        const QStringList &row = sampleRows.at(r);
        QStringList values;
        values.reserve(targetColumns.size());
        for (int c = 0; c < int(targetColumns.size()); ++c) {
            const QString cell = c < int(row.size()) ? row.at(c) : QString();
            const QString lit = formatPreviewSqlLiteral(cell, kind, emptyAsNull);
            values << (oracleMerge
                           ? (lit + QStringLiteral(" AS ") + quesail::quoteIdentifier(targetColumns.at(c), kind))
                           : lit);
        }
        if (insertPlan.usesMerge) {
            const QString body = oracleMerge
                                     ? values.join(QStringLiteral(", "))
                                     : (QLatin1Char('(') + values.join(QStringLiteral(", ")) + QLatin1Char(')'));
            const QString end = insertPlan.suffix.endsWith(QLatin1Char(';')) ? QString{} : QStringLiteral(";");
            lines << insertPlan.prefix + body + insertPlan.suffix + end;
        } else {
            lines << insertPlan.prefix + QLatin1Char('(') + values.join(QStringLiteral(", ")) +
                         QLatin1Char(')') + insertPlan.suffix + QLatin1Char(';');
        }
    }

    if (useTransaction)
        lines << QStringLiteral("COMMIT;");

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void ImportWizardDialog::updateSqlPreview() {
    if (!sqlPreviewEdit_)
        return;

    QString sql;
    if (!previewLoaded_) {
        sql = QStringLiteral("-- 请先选择文件以生成 SQL 预览\n");
    } else {
        const auto mappings = mappingModel_->activeMappings();
        QStringList targetCols;
        targetCols.reserve(mappings.size());
        for (const auto &m : mappings)
            targetCols << m.targetColumn.name;

        QList<QStringList> sampleRows;
        sampleRows.reserve(previewRows_.size());
        for (const auto &rawRow : previewRows_) {
            QStringList rowValues;
            rowValues.reserve(mappings.size());
            for (const auto &m : mappings) {
                const QVariant cell = rawRow.value(m.sourceIndex);
                if (!cell.isValid() || cell.isNull())
                    rowValues << QString();
                else if (cell.userType() == QMetaType::QByteArray)
                    rowValues << QString::fromLatin1(cell.toByteArray().toHex());
                else
                    rowValues << cell.toString();
            }
            sampleRows.push_back(std::move(rowValues));
        }

        const QString schema = tableNode_.schema.isEmpty() && quesail::isMySqlFamily(profile_.driver)
            ? tableNode_.database
            : tableNode_.schema;
        const auto conflictMode = static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt());
        const QStringList pkCols = mappedPrimaryKeys(tableDef_, mappings);
        sql = buildInsertPreviewSql(
            profile_.driver,
            schema,
            tableNode_.object,
            targetCols,
            sampleRows,
            emptyAsNull_->isChecked(),
            useTransaction_->isChecked(),
            kSqlPreviewMaxRows,
            conflictMode,
            pkCols);
    }

    if (sqlPreviewEdit_->toPlainText() != sql)
        sqlPreviewEdit_->setPlainText(sql);
}

void ImportWizardDialog::startImport() {
    if (importing_ || loadingPreview_ || !previewLoaded_)
        return;
    if (profile_.readOnly) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法导入"), QStringLiteral("只读连接不能执行数据导入。"));
        return;
    }

    const auto mappings = mappingModel_->activeMappings();
    if (mappings.isEmpty()) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("缺少映射"), QStringLiteral("请至少映射一个目标字段。"));
        return;
    }

    if (importThread_) {
        importThread_->wait();
        delete importThread_;
        importThread_ = nullptr;
    }

    const auto conflictMode = static_cast<ImportConflictMode>(conflictModeSelect_->currentData().toInt());
    const QStringList pkCols = mappedPrimaryKeys(tableDef_, mappings);
    if (conflictMode == ImportConflictMode::UpsertByPrimaryKey) {
        QStringList targetCols;
        for (const auto &m : mappings)
            targetCols << m.targetColumn.name;
        const auto checkPlan = quesail::buildTabularInsertPlan(
            profile_.driver, QStringLiteral("tbl"), targetCols, toCoreConflictMode(conflictMode), pkCols);
        if (!checkPlan.nativeConflictSupported) {
            quesail::ui::MessageDialog::warning(
                this, QStringLiteral("无法按主键更新"),
                pkCols.isEmpty()
                    ? QStringLiteral("请确保目标表包含主键且已映射至少一个主键字段。")
                    : QStringLiteral("当前数据库方言暂不支持导入向导按主键更新 (Upsert)。"));
            return;
        }
    }

    quesail::TabularImportJob job;
    job.profile = profile_;
    job.targetNode = tableNode_;
    const QString primaryPath = filePath_->text().trimmed();
    job.sourceFiles = (batchSourceFiles_.isEmpty() || batchSourceFiles_.front().trimmed() != primaryPath)
                          ? QStringList{primaryPath}
                          : batchSourceFiles_;
    job.source = currentSourceOptions(qMax(0, sheetSelect_->currentIndex()));
    job.writeMode = optionsBar_ ? optionsBar_->writeMode() : quesail::TabularWriteMode::Append;
    job.conflictMode = toCoreConflictMode(conflictMode);
    job.conflictKeyColumns = pkCols;
    job.mappings = buildTabularMappings();
    job.useTransaction = useTransaction_->isChecked();
    job.stopOnError = stopOnError_->isChecked();
    job.preferBulkFastPath = optionsBar_ ? optionsBar_->preferBulkFastPath() : true;
    job.batchSize = kImportBatchSize;
    job.rejectedRowsOutputPath = rejectedRowsPath_;

    importing_ = true;
    importedRows_ = 0;
    failedRows_ = 0;
    errorLog_->clear();
    errorLog_->hide();
    progressBar_->setRange(0, 0);
    progressBar_->show();
    statusLabel_->setText(QStringLiteral("正在连接数据库并导入数据"));
    updateControls();

    auto cancel = quesail::cancellation();
    importCancel_ = cancel;

    QPointer<ImportWizardDialog> self(this);
    const auto tracked = quesail::ui::trackBackgroundTask(
        this,
        buildBackgroundTaskSpec(tableNode_.object + QStringLiteral(" · ") + QFileInfo(primaryPath).fileName()),
        cancel);
    const QString targetObject = tableNode_.object;
    importThread_ = QThread::create([self, job, targetObject, cancel, tracked] {
        quesail::TabularImportResult res;
        try {
            const auto onProg = [self, tracked, targetObject](const quesail::TabularImportProgress &p) {
                tracked->reportProgress({p.importedRows, 0, quesail::TaskUnit::Rows, targetObject});
                if (self) {
                    QMetaObject::invokeMethod(self, [self, p] {
                        if (self)
                            self->statusLabel_->setText(p.statusMessage);
                    }, Qt::QueuedConnection);
                }
            };
            const auto onErr = [self](const QString &line) {
                if (self) {
                    QMetaObject::invokeMethod(self, [self, line] {
                        if (self)
                            self->appendLogLine(line);
                    }, Qt::QueuedConnection);
                }
            };
            res = quesail::executeTabularImport(job, cancel, onProg, onErr);
        } catch (const std::exception &e) {
            res.fatalError = QString::fromUtf8(e.what());
        } catch (...) {
            res.fatalError = quesail::trText(QStringLiteral("未知内部异常"));
        }
        tracked->finish({quesail::trText(QStringLiteral("成功 %1 行，失败 %2 行"))
                             .arg(res.importedRows)
                             .arg(res.failedRows),
                         res.fatalError, {}, {}, res.cancelled, {}});
        if (self) {
            QMetaObject::invokeMethod(self, [self, res] {
                if (self)
                    self->finishImport(res);
            }, Qt::QueuedConnection);
        }
    });
    importThread_->start();
}

void ImportWizardDialog::stopImport() {
    if (importCancel_)
        importCancel_->store(true);
    stopButton_->setEnabled(false);
    statusLabel_->setText(QStringLiteral("正在停止导入"));
}

void ImportWizardDialog::appendLogLine(const QString &line) {
    if (errorLog_->isHidden())
        errorLog_->show();
    errorLog_->appendPlainText(line);
}

void ImportWizardDialog::finishImport(const quesail::TabularImportResult &result) {
    importing_ = false;
    importedRows_ = result.importedRows;
    failedRows_ = result.failedRows;
    progressBar_->hide();

    if (!result.sampleErrors.isEmpty() && errorLog_->toPlainText().isEmpty()) {
        errorLog_->setPlainText(result.sampleErrors.join(QLatin1Char('\n')));
        errorLog_->show();
    }
    if (result.failedRows > kMaxImportErrors) {
        appendLogLine(quesail::trText(QStringLiteral("其余 %1 条错误已省略（仅显示前 %2 条）"))
                          .arg(result.failedRows - kMaxImportErrors)
                          .arg(kMaxImportErrors));
    }
    QString extraInfo;
    if (!result.engineUsed.isEmpty())
        extraInfo += quesail::trText(QStringLiteral(" · 引擎：%1")).arg(result.engineUsed);
    if (!result.rejectedRowsPath.isEmpty())
        extraInfo += quesail::trText(QStringLiteral(" · 失败行已导出：%1")).arg(result.rejectedRowsPath);

    if (result.cancelled) {
        quesail::ui::setStatusLabelText(
            statusLabel_,
            quesail::trText(QStringLiteral("导入已停止：已导入 %1 行，失败 %2 行")).arg(result.importedRows).arg(result.failedRows) + extraInfo,
            quesail::ui::StatusTone::Warning);
    } else if (!result.fatalError.isEmpty()) {
        quesail::ui::setStatusLabelText(
            statusLabel_,
            quesail::trText(QStringLiteral("导入未完成：%1")).arg(result.fatalError),
            quesail::ui::StatusTone::Error);
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"), result.fatalError);
    } else if (result.failedRows > 0) {
        quesail::ui::setStatusLabelText(
            statusLabel_,
            quesail::trText(QStringLiteral("导入完成：成功 %1 行，失败 %2 行")).arg(result.importedRows).arg(result.failedRows) + extraInfo,
            quesail::ui::StatusTone::Warning);
        quesail::ui::MessageDialog::information(
            this,
            QStringLiteral("导入完成"),
            quesail::trText(QStringLiteral("成功导入 %1 行，%2 行失败，详情请查看错误列表。")).arg(result.importedRows).arg(result.failedRows) + extraInfo);
    } else {
        quesail::ui::setStatusLabelText(
            statusLabel_,
            quesail::trText(QStringLiteral("导入完成：共导入 %1 行")).arg(result.importedRows) + extraInfo,
            quesail::ui::StatusTone::Success);
        quesail::ui::MessageDialog::information(
            this,
            QStringLiteral("导入完成"),
            quesail::trText(QStringLiteral("已成功导入 %1 行数据。")).arg(result.importedRows) + extraInfo);
    }
    updateControls();
}

ImportWizardDialog::CsvNewTablePlan ImportWizardDialog::planCsvNewTableImport(
    quesail::DatabaseKind kind,
    const QString &schema,
    const QString &csvFilePath,
    const QString &customTableName,
    const QStringList &headers,
    const QList<QStringList> &sampleRows) {
    CsvNewTablePlan plan;
    QString rawName = customTableName.trimmed();
    if (rawName.isEmpty() && !csvFilePath.trimmed().isEmpty())
        rawName = QFileInfo(csvFilePath.trimmed()).completeBaseName().trimmed();
    QString sanitized;
    sanitized.reserve(rawName.size());
    for (QChar ch : rawName) {
        if (ch.isPrint() && !ch.isSpace() && ch != QLatin1Char(';') && ch != QLatin1Char('\0'))
            sanitized.append(ch);
        else if (ch.isSpace() || ch == QLatin1Char('-'))
            sanitized.append(QLatin1Char('_'));
    }
    sanitized = sanitized.trimmed();
    if (sanitized.isEmpty()) {
        plan.error = QStringLiteral("请指定有效的目标新建表名。");
        return plan;
    }
    if (headers.isEmpty()) {
        plan.error = QStringLiteral("CSV 至少需要一列标题才能生成建表 DDL。");
        return plan;
    }

    static const QRegularExpression intRe(QStringLiteral(R"(^[+-]?\d{1,18}$)"));
    static const QRegularExpression floatRe(QStringLiteral(R"(^[+-]?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?$)"));
    static const QRegularExpression dateRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}$)"));
    static const QRegularExpression tsRe(QStringLiteral(R"(^\d{4}-\d{2}-\d{2}[ T]\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:?\d{2})?$)"));

    auto inferTypeForColumn = [&](int colIdx) -> QString {
        bool sawNonEmpty = false;
        bool allBool = true;
        bool allInt = true;
        bool allFloat = true;
        bool allDate = true;
        bool allTimestamp = true;
        int maxLen = 0;

        for (const QStringList &row : sampleRows) {
            const QString cell = row.value(colIdx).trimmed();
            if (cell.isEmpty())
                continue;
            sawNonEmpty = true;
            maxLen = qMax(maxLen, cell.size());
            const QString lower = cell.toLower();
            if (lower != QLatin1String("true") && lower != QLatin1String("false"))
                allBool = false;
            if (!intRe.match(cell).hasMatch())
                allInt = false;
            if (!floatRe.match(cell).hasMatch())
                allFloat = false;
            if (!dateRe.match(cell).hasMatch())
                allDate = false;
            if (!tsRe.match(cell).hasMatch() && !dateRe.match(cell).hasMatch())
                allTimestamp = false;
        }

        const bool sqliteLike = (kind == quesail::DatabaseKind::SQLite);
        const bool mysqlLike = quesail::isMySqlFamily(kind);
        const bool mssql = (kind == quesail::DatabaseKind::SQLServer);

        if (!sawNonEmpty)
            return mysqlLike ? QStringLiteral("VARCHAR(255)")
                             : (mssql ? QStringLiteral("NVARCHAR(255)") : QStringLiteral("TEXT"));
        if (allBool)
            return mssql ? QStringLiteral("BIT") : (sqliteLike ? QStringLiteral("INTEGER") : QStringLiteral("BOOLEAN"));
        if (allInt)
            return sqliteLike ? QStringLiteral("INTEGER") : QStringLiteral("BIGINT");
        if (allFloat)
            return sqliteLike ? QStringLiteral("REAL")
                              : (mysqlLike ? QStringLiteral("DOUBLE")
                                           : (mssql ? QStringLiteral("FLOAT") : QStringLiteral("DOUBLE PRECISION")));
        if (allDate)
            return sqliteLike ? QStringLiteral("TEXT") : QStringLiteral("DATE");
        if (allTimestamp)
            return sqliteLike ? QStringLiteral("TEXT")
                              : (mssql ? QStringLiteral("DATETIME2") : QStringLiteral("TIMESTAMP"));
        if (mysqlLike)
            return maxLen <= 255 ? QStringLiteral("VARCHAR(255)") : QStringLiteral("TEXT");
        if (mssql)
            return maxLen <= 255 ? QStringLiteral("NVARCHAR(255)") : QStringLiteral("NVARCHAR(MAX)");
        return QStringLiteral("TEXT");
    };

    QSet<QString> usedLowerCols;
    QStringList defs;
    defs.reserve(headers.size());
    for (int i = 0; i < headers.size(); ++i) {
        QString col = headers.at(i).trimmed();
        if (col.isEmpty())
            col = QStringLiteral("col_%1").arg(i + 1);
        QString uniqueCol = col;
        int suffix = 2;
        while (usedLowerCols.contains(uniqueCol.toLower())) {
            uniqueCol = QStringLiteral("%1_%2").arg(col).arg(suffix++);
        }
        usedLowerCols.insert(uniqueCol.toLower());
        const QString colType = inferTypeForColumn(i);
        plan.columnNames << uniqueCol;
        plan.columnTypes << colType;
        defs << QStringLiteral("  %1 %2").arg(quesail::quoteIdentifier(uniqueCol, kind), colType);
    }

    const QString qualifiedTable = schema.trimmed().isEmpty()
        ? quesail::quoteIdentifier(sanitized, kind)
        : quesail::quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') +
              quesail::quoteIdentifier(sanitized, kind);

    plan.valid = true;
    plan.tableName = sanitized;
    plan.createTableSql = QStringLiteral("CREATE TABLE %1 (\n%2\n);")
                              .arg(qualifiedTable, defs.join(QStringLiteral(",\n")));
    return plan;
}
