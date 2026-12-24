// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "grid_batch_edit_dialog.hpp"

#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QDate>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QSet>
#include <QStackedWidget>
#include <QTableWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kMaxPreviewRows = 100;
constexpr int kMaxPreviewCellChars = 200;

int countDistinctColumns(const QVector<GridBatchCellInput> &cells) {
    QSet<int> cols;
    for (const auto &cell : cells)
        cols.insert(cell.column);
    return int(cols.size());
}

QString formatCellPreviewText(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::QByteArray) {
        return quesail::trText(QStringLiteral("<BLOB %1 字节>"))
            .arg(int(value.toByteArray().size()));
    }
    QString text = value.toString();
    text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (int(text.size()) > kMaxPreviewCellChars)
        text = text.left(kMaxPreviewCellChars - 1) + QChar(0x2026);
    return text;
}

void setBadgeKind(QLabel *badge, const QString &kind) {
    if (!badge)
        return;
    badge->setProperty("badgeKind", kind);
    if (badge->style()) {
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);
    }
    badge->update();
}

} // namespace

GridBatchEditDialog::GridBatchEditDialog(const QVector<GridBatchCellInput> &cells,
                                         DatabaseKind dialect,
                                         QWidget *parent)
    : Dialog(parent),
      cells_(cells),
      dialect_(dialect),
      distinctColumnCount_(countDistinctColumns(cells)) {
    setWindowTitle(quesail::trText(QStringLiteral("批量编辑单元格")));
    setObjectName(QStringLiteral("gridBatchEditDialog"));
    resize(840, 600);
    setMinimumSize(680, 480);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 14);
    root->setSpacing(12);

    // Header Card
    headerCard_ = new QFrame(this);
    headerCard_->setObjectName(QStringLiteral("batchEditHeaderCard"));
    styleCardPanel(headerCard_);
    auto *headerLayout = new QHBoxLayout(headerCard_);
    headerLayout->setContentsMargins(16, 12, 16, 12);
    headerLayout->setSpacing(12);

    auto *titleBox = new QVBoxLayout();
    titleBox->setSpacing(2);
    auto *titleLabel = new QLabel(quesail::trText(QStringLiteral("批量编辑单元格")), headerCard_);
    applyRelativeFont(titleLabel, +2, true);
    auto *subtitleLabel = new QLabel(
        quesail::trText(QStringLiteral("已选 %1 个单元格，涉及 %2 列"))
            .arg(int(cells_.size()))
            .arg(distinctColumnCount_),
        headerCard_);
    subtitleLabel->setObjectName(QStringLiteral("muted"));
    subtitleLabel->setProperty("i18nSkip", true);
    titleBox->addWidget(titleLabel);
    titleBox->addWidget(subtitleLabel);

    summaryBadge_ = makeBadgeLabel(QString(), QStringLiteral("default"), headerCard_);
    summaryBadge_->setObjectName(QStringLiteral("batchEditSummaryBadge"));
    summaryBadge_->setProperty("i18nSkip", true);

    headerLayout->addLayout(titleBox, 1);
    headerLayout->addWidget(summaryBadge_, 0, Qt::AlignVCenter);
    root->addWidget(headerCard_);

    // Options Card
    optionsCard_ = new QFrame(this);
    optionsCard_->setObjectName(QStringLiteral("batchEditOptionsCard"));
    styleCardPanel(optionsCard_);
    auto *optionsLayout = new QVBoxLayout(optionsCard_);
    optionsLayout->setContentsMargins(16, 14, 16, 14);
    optionsLayout->setSpacing(10);

    auto *modeRow = new QHBoxLayout();
    modeRow->setSpacing(10);
    auto *modeLabel = new QLabel(quesail::trText(QStringLiteral("操作模式")), optionsCard_);
    applyRelativeFont(modeLabel, +1, true);
    modeSelect_ = new Select(optionsCard_);
    modeSelect_->setObjectName(QStringLiteral("batchEditModeSelect"));
    modeSelect_->setSearchMode(Select::SearchMode::Never);
    modeSelect_->setMinimumWidth(240);

    const GridBatchEditMode modes[] = {
        GridBatchEditMode::SetLiteral,
        GridBatchEditMode::SetNull,
        GridBatchEditMode::FindReplace,
        GridBatchEditMode::PrefixSuffix,
        GridBatchEditMode::CaseTransform,
        GridBatchEditMode::FillNumberSequence,
        GridBatchEditMode::FillDateSequence,
        GridBatchEditMode::FillUuid,
        GridBatchEditMode::FillCurrentTimestamp
    };
    for (const auto mode : modes)
        modeSelect_->addItem(gridBatchEditModeLabel(mode), static_cast<int>(mode));

    modeRow->addWidget(modeLabel);
    modeRow->addWidget(modeSelect_, 0);
    modeRow->addStretch(1);
    optionsLayout->addLayout(modeRow);

    optionsStack_ = new QStackedWidget(optionsCard_);
    optionsStack_->setObjectName(QStringLiteral("batchEditOptionsStack"));
    buildOptionsPages();
    optionsLayout->addWidget(optionsStack_);
    root->addWidget(optionsCard_);

    // Preview Card
    previewCard_ = new QFrame(this);
    previewCard_->setObjectName(QStringLiteral("batchEditPreviewCard"));
    styleCardPanel(previewCard_);
    auto *previewLayout = new QVBoxLayout(previewCard_);
    previewLayout->setContentsMargins(16, 12, 16, 12);
    previewLayout->setSpacing(8);

    auto *previewHeaderRow = new QHBoxLayout();
    auto *previewTitle = new QLabel(quesail::trText(QStringLiteral("变更预览")), previewCard_);
    applyRelativeFont(previewTitle, +1, true);
    previewMetaLabel_ = new QLabel(
        quesail::trText(QStringLiteral("最多预览前 %1 行")).arg(kMaxPreviewRows),
        previewCard_);
    previewMetaLabel_->setObjectName(QStringLiteral("muted"));
    previewMetaLabel_->setProperty("i18nSkip", true);
    previewHeaderRow->addWidget(previewTitle);
    previewHeaderRow->addStretch(1);
    previewHeaderRow->addWidget(previewMetaLabel_);
    previewLayout->addLayout(previewHeaderRow);

    errorLabel_ = new QLabel(previewCard_);
    errorLabel_->setObjectName(QStringLiteral("batchEditErrorLabel"));
    errorLabel_->setProperty("sqlSeverity", QStringLiteral("error"));
    errorLabel_->setProperty("i18nSkip", true);
    errorLabel_->setWordWrap(true);
    previewLayout->addWidget(errorLabel_);
    errorLabel_->setVisible(false);

    diffTable_ = new QTableWidget(previewCard_);
    diffTable_->setObjectName(QStringLiteral("batchEditDiffTable"));
    diffTable_->setColumnCount(5);
    diffTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("行")),
        quesail::trText(QStringLiteral("列名")),
        quesail::trText(QStringLiteral("原值")),
        quesail::trText(QStringLiteral("新值")),
        quesail::trText(QStringLiteral("状态"))
    });
    diffTable_->setAlternatingRowColors(true);
    diffTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diffTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    diffTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    diffTable_->setShowGrid(false);
    diffTable_->verticalHeader()->setVisible(false);
    diffTable_->verticalHeader()->setDefaultSectionSize(28);
    diffTable_->horizontalHeader()->setStretchLastSection(true);
    diffTable_->setColumnWidth(0, 52);
    diffTable_->setColumnWidth(1, 118);
    diffTable_->setColumnWidth(2, 190);
    diffTable_->setColumnWidth(3, 190);
    diffTable_->setColumnWidth(4, 80);
    previewLayout->addWidget(diffTable_, 1);

    root->addWidget(previewCard_, 1);

    // Footer Bar
    auto *footerLayout = new QHBoxLayout();
    footerLayout->setSpacing(10);
    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setProperty("i18nSkip", true);
    applyButton_ = new PushButton(quesail::trText(QStringLiteral("应用修改")), this);
    applyButton_->setObjectName(QStringLiteral("batchEditApplyButton"));
    applyButton_->setProperty("primary", true);
    applyButton_->setDefault(true);
    cancelButton_ = new PushButton(quesail::trText(QStringLiteral("取消")), this);
    cancelButton_->setObjectName(QStringLiteral("batchEditCancelButton"));
    footerLayout->addWidget(statusLabel_, 1);
    footerLayout->addWidget(applyButton_);
    footerLayout->addWidget(cancelButton_);
    root->addLayout(footerLayout);

    // Signals
    connect(modeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &GridBatchEditDialog::onModeChanged);
    connect(applyButton_, &QPushButton::clicked, this, [this]() {
        refreshPreview();
        if (!plan_.error.isEmpty())
            return;
        accept();
    });
    connect(cancelButton_, &QPushButton::clicked, this, &QDialog::reject);

    applyTheme(this);
    bindThemeRefresh(this, [this]() { applyDialogTheme(); });
    refreshPreview();
}

void GridBatchEditDialog::buildOptionsPages() {
    // 0: SetLiteral
    {
        auto *page = new QWidget(optionsStack_);
        auto *form = new QFormLayout(page);
        form->setContentsMargins(0, 4, 0, 0);
        form->setSpacing(8);
        literalInput_ = new TextInput(page);
        literalInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入要填入的固定值")));
        form->addRow(quesail::trText(QStringLiteral("目标值")), literalInput_);
        connect(literalInput_, &QLineEdit::textChanged, this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }

    // 1: SetNull
    {
        auto *page = new QWidget(optionsStack_);
        auto *layout = new QHBoxLayout(page);
        layout->setContentsMargins(0, 6, 0, 0);
        auto *hint = new QLabel(quesail::trText(QStringLiteral("将所选单元格全部设为 NULL")), page);
        hint->setObjectName(QStringLiteral("muted"));
        layout->addWidget(hint);
        layout->addStretch(1);
        optionsStack_->addWidget(page);
    }

    // 2: FindReplace
    {
        auto *page = new QWidget(optionsStack_);
        auto *form = new QFormLayout(page);
        form->setContentsMargins(0, 4, 0, 0);
        form->setSpacing(8);
        findInput_ = new TextInput(page);
        findInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入查找文本或正则表达式")));
        replaceInput_ = new TextInput(page);
        replaceInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入替换文本")));
        auto *flagsRow = new QHBoxLayout();
        flagsRow->setSpacing(16);
        regexCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用正则表达式")), page);
        caseSensitiveCheck_ = new CheckBox(quesail::trText(QStringLiteral("区分大小写")), page);
        caseSensitiveCheck_->setChecked(true);
        flagsRow->addWidget(regexCheck_);
        flagsRow->addWidget(caseSensitiveCheck_);
        flagsRow->addStretch(1);
        form->addRow(quesail::trText(QStringLiteral("查找内容")), findInput_);
        form->addRow(quesail::trText(QStringLiteral("替换为")), replaceInput_);
        form->addRow(QString(), flagsRow);
        connect(findInput_, &QLineEdit::textChanged, this, &GridBatchEditDialog::refreshPreview);
        connect(replaceInput_, &QLineEdit::textChanged, this, &GridBatchEditDialog::refreshPreview);
        connect(regexCheck_, &QCheckBox::stateChanged, this, &GridBatchEditDialog::refreshPreview);
        connect(caseSensitiveCheck_, &QCheckBox::stateChanged, this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }

    // 3: PrefixSuffix
    {
        auto *page = new QWidget(optionsStack_);
        auto *form = new QFormLayout(page);
        form->setContentsMargins(0, 4, 0, 0);
        form->setSpacing(8);
        prefixInput_ = new TextInput(page);
        prefixInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选，追加到文本开头")));
        suffixInput_ = new TextInput(page);
        suffixInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选，追加到文本末尾")));
        form->addRow(quesail::trText(QStringLiteral("前缀")), prefixInput_);
        form->addRow(quesail::trText(QStringLiteral("后缀")), suffixInput_);
        connect(prefixInput_, &QLineEdit::textChanged, this, &GridBatchEditDialog::refreshPreview);
        connect(suffixInput_, &QLineEdit::textChanged, this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }

    // 4: CaseTransform
    {
        auto *page = new QWidget(optionsStack_);
        auto *form = new QFormLayout(page);
        form->setContentsMargins(0, 4, 0, 0);
        form->setSpacing(8);
        caseSelect_ = new Select(page);
        caseSelect_->setSearchMode(Select::SearchMode::Never);
        caseSelect_->addItem(quesail::trText(QStringLiteral("全部大写")),
                             static_cast<int>(GridCaseTransform::Upper));
        caseSelect_->addItem(quesail::trText(QStringLiteral("全部小写")),
                             static_cast<int>(GridCaseTransform::Lower));
        caseSelect_->addItem(quesail::trText(QStringLiteral("去除首尾空白")),
                             static_cast<int>(GridCaseTransform::Trim));
        form->addRow(quesail::trText(QStringLiteral("转换规则")), caseSelect_);
        connect(caseSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }

    // 5: FillNumberSequence
    {
        auto *page = new QWidget(optionsStack_);
        auto *row = new QHBoxLayout(page);
        row->setContentsMargins(0, 4, 0, 0);
        row->setSpacing(12);
        auto *startLabel = new QLabel(quesail::trText(QStringLiteral("起始值")), page);
        numStartInput_ = new DecimalInput(page);
        numStartInput_->setRange(-1e12, 1e12);
        numStartInput_->setDecimals(4);
        numStartInput_->setValue(1.0);
        auto *stepLabel = new QLabel(quesail::trText(QStringLiteral("步长")), page);
        numStepInput_ = new DecimalInput(page);
        numStepInput_->setRange(-1e9, 1e9);
        numStepInput_->setDecimals(4);
        numStepInput_->setValue(1.0);
        numIntegerCheck_ = new CheckBox(quesail::trText(QStringLiteral("按整数格式化")), page);
        numIntegerCheck_->setChecked(true);
        row->addWidget(startLabel);
        row->addWidget(numStartInput_);
        row->addWidget(stepLabel);
        row->addWidget(numStepInput_);
        row->addWidget(numIntegerCheck_);
        row->addStretch(1);
        connect(numStartInput_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, &GridBatchEditDialog::refreshPreview);
        connect(numStepInput_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
                this, &GridBatchEditDialog::refreshPreview);
        connect(numIntegerCheck_, &QCheckBox::stateChanged,
                this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }

    // 6: FillDateSequence
    {
        auto *page = new QWidget(optionsStack_);
        auto *row = new QHBoxLayout(page);
        row->setContentsMargins(0, 4, 0, 0);
        row->setSpacing(12);
        auto *startLabel = new QLabel(quesail::trText(QStringLiteral("起始日期")), page);
        dateStartInput_ = new TextInput(page);
        dateStartInput_->setText(QDate::currentDate().toString(Qt::ISODate));
        dateStartInput_->setPlaceholderText(QStringLiteral("YYYY-MM-DD"));
        dateStartInput_->setMinimumWidth(160);
        auto *stepLabel = new QLabel(quesail::trText(QStringLiteral("步长")), page);
        dateStepInput_ = new NumberInput(page);
        dateStepInput_->setRange(-100000, 100000);
        dateStepInput_->setValue(1);
        dateUnitSelect_ = new Select(page);
        dateUnitSelect_->setSearchMode(Select::SearchMode::Never);
        dateUnitSelect_->addItem(quesail::trText(QStringLiteral("天")), false);
        dateUnitSelect_->addItem(quesail::trText(QStringLiteral("小时")), true);
        row->addWidget(startLabel);
        row->addWidget(dateStartInput_);
        row->addWidget(stepLabel);
        row->addWidget(dateStepInput_);
        row->addWidget(dateUnitSelect_);
        row->addStretch(1);
        connect(dateStartInput_, &QLineEdit::textChanged,
                this, &GridBatchEditDialog::refreshPreview);
        connect(dateStepInput_, QOverload<int>::of(&QSpinBox::valueChanged),
                this, &GridBatchEditDialog::refreshPreview);
        connect(dateUnitSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }

    // 7: FillUuid
    {
        auto *page = new QWidget(optionsStack_);
        auto *layout = new QHBoxLayout(page);
        layout->setContentsMargins(0, 6, 0, 0);
        auto *hint = new QLabel(
            quesail::trText(QStringLiteral("为每个选中单元格生成独立的 UUID（不含花括号）")),
            page);
        hint->setObjectName(QStringLiteral("muted"));
        layout->addWidget(hint);
        layout->addStretch(1);
        optionsStack_->addWidget(page);
    }

    // 8: FillCurrentTimestamp
    {
        auto *page = new QWidget(optionsStack_);
        auto *layout = new QHBoxLayout(page);
        layout->setContentsMargins(0, 6, 0, 0);
        layout->setSpacing(12);
        utcCheck_ = new CheckBox(quesail::trText(QStringLiteral("使用 UTC 时间戳")), page);
        auto *hint = new QLabel(
            quesail::trText(QStringLiteral("同一批次内所有单元格将写入一致的时间戳")),
            page);
        hint->setObjectName(QStringLiteral("muted"));
        layout->addWidget(utcCheck_);
        layout->addWidget(hint);
        layout->addStretch(1);
        connect(utcCheck_, &QCheckBox::stateChanged,
                this, &GridBatchEditDialog::refreshPreview);
        optionsStack_->addWidget(page);
    }
}

GridBatchEditOptions GridBatchEditDialog::currentOptions() const {
    GridBatchEditOptions opts;
    if (modeSelect_) {
        opts.mode = static_cast<GridBatchEditMode>(modeSelect_->currentData().toInt());
    }
    if (literalInput_)
        opts.literalValue = literalInput_->text();
    if (findInput_)
        opts.findText = findInput_->text();
    if (replaceInput_)
        opts.replaceText = replaceInput_->text();
    if (regexCheck_)
        opts.useRegex = regexCheck_->isChecked();
    if (caseSensitiveCheck_)
        opts.caseSensitive = caseSensitiveCheck_->isChecked();
    if (prefixInput_)
        opts.prefix = prefixInput_->text();
    if (suffixInput_)
        opts.suffix = suffixInput_->text();
    if (caseSelect_)
        opts.caseTransform = static_cast<GridCaseTransform>(caseSelect_->currentData().toInt());
    if (numStartInput_)
        opts.numberStart = numStartInput_->value();
    if (numStepInput_)
        opts.numberStep = numStepInput_->value();
    if (numIntegerCheck_)
        opts.numberIntegerFormat = numIntegerCheck_->isChecked();
    if (dateStartInput_)
        opts.dateStartIso = dateStartInput_->text();
    if (dateStepInput_)
        opts.dateStepAmount = dateStepInput_->value();
    if (dateUnitSelect_)
        opts.dateStepHours = dateUnitSelect_->currentData().toBool();
    if (utcCheck_)
        opts.useUtcTimestamp = utcCheck_->isChecked();
    return opts;
}

void GridBatchEditDialog::onModeChanged(int index) {
    if (optionsStack_ && index >= 0 && index < optionsStack_->count())
        optionsStack_->setCurrentIndex(index);
    refreshPreview();
}

void GridBatchEditDialog::refreshPreview() {
    plan_ = computeGridBatchEditPlan(cells_, currentOptions(), dialect_);

    const bool hasError = !plan_.error.isEmpty();
    errorLabel_->setText(plan_.error);
    errorLabel_->setVisible(hasError);

    if (hasError) {
        summaryBadge_->setText(quesail::trText(QStringLiteral("参数有误")));
        setBadgeKind(summaryBadge_, QStringLiteral("danger"));
        statusLabel_->setText(plan_.error);
        setStatusLabelTone(statusLabel_, QStringLiteral("error"));
        applyButton_->setEnabled(false);
    } else {
        summaryBadge_->setText(
            quesail::trText(QStringLiteral("将修改 %1 / 共 %2 格"))
                .arg(plan_.changedCount)
                .arg(int(plan_.diffs.size())));
        setBadgeKind(summaryBadge_,
                     plan_.changedCount > 0 ? QStringLiteral("success") : QStringLiteral("default"));
        QString statusText;
        if (plan_.skippedCount > 0) {
            statusText = quesail::trText(QStringLiteral("将修改 %1 格，跳过 %2 格"))
                             .arg(plan_.changedCount)
                             .arg(plan_.skippedCount);
        } else {
            statusText = quesail::trText(QStringLiteral("预计修改 %1 格")).arg(plan_.changedCount);
        }
        if (plan_.truncated) {
            statusText = quesail::trText(QStringLiteral("%1（已按上限截断）")).arg(statusText);
        }
        statusLabel_->setText(statusText);
        setStatusLabelTone(statusLabel_, QStringLiteral("muted"));
        applyButton_->setEnabled(plan_.changedCount > 0);
    }

    const int previewRows = qMin(int(plan_.diffs.size()), kMaxPreviewRows);
    if (int(plan_.diffs.size()) > kMaxPreviewRows) {
        previewMetaLabel_->setText(
            quesail::trText(QStringLiteral("仅展示前 %1 / 共 %2 行"))
                .arg(previewRows)
                .arg(int(plan_.diffs.size())));
    } else {
        previewMetaLabel_->setText(
            quesail::trText(QStringLiteral("共 %1 行")).arg(int(plan_.diffs.size())));
    }

    populateDiffTable();
}

void GridBatchEditDialog::populateDiffTable() {
    if (!diffTable_)
        return;

    const int rowCount = qMin(int(plan_.diffs.size()), kMaxPreviewRows);
    diffTable_->setRowCount(rowCount);

    for (int i = 0; i < rowCount; ++i) {
        const GridBatchCellDiff &diff = plan_.diffs.at(i);

        auto *rowItem = new QTableWidgetItem(QString::number(diff.row + 1));
        rowItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        auto *colItem = new QTableWidgetItem(diff.columnName);
        auto *beforeItem = new QTableWidgetItem(formatCellPreviewText(diff.beforeValue));
        auto *afterItem = new QTableWidgetItem(formatCellPreviewText(diff.afterValue));

        QString stateText;
        if (diff.skipped)
            stateText = quesail::trText(QStringLiteral("跳过"));
        else if (diff.changed)
            stateText = quesail::trText(QStringLiteral("修改"));
        else
            stateText = quesail::trText(QStringLiteral("无变化"));
        auto *stateItem = new QTableWidgetItem(stateText);
        stateItem->setTextAlignment(Qt::AlignCenter);

        diffTable_->setItem(i, 0, rowItem);
        diffTable_->setItem(i, 1, colItem);
        diffTable_->setItem(i, 2, beforeItem);
        diffTable_->setItem(i, 3, afterItem);
        diffTable_->setItem(i, 4, stateItem);
    }
}

void GridBatchEditDialog::applyDialogTheme() {
    styleCardPanel(headerCard_);
    styleCardPanel(optionsCard_);
    styleCardPanel(previewCard_);
    if (summaryBadge_ && summaryBadge_->style()) {
        summaryBadge_->style()->unpolish(summaryBadge_);
        summaryBadge_->style()->polish(summaryBadge_);
    }
    if (diffTable_)
        diffTable_->viewport()->update();
}

} // namespace quesail::ui
