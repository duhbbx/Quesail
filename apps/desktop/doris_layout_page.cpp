// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_layout_page.hpp"

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/doris_layout_ops.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"

#include <QComboBox>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

#include <stdexcept>
#include <utility>

namespace quesail::ui {
namespace {

constexpr Qt::Alignment kAlignL = Qt::AlignLeft | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignR = Qt::AlignRight | Qt::AlignVCenter;
constexpr Qt::Alignment kAlignC = Qt::AlignCenter;

QString boolText(bool value) {
    return value ? trText(QStringLiteral("是")) : trText(QStringLiteral("否"));
}

QString itemText(const QTableWidget *table, int row, int col) {
    if (!table)
        return {};
    const auto *item = table->item(row, col);
    return item ? item->text().trimmed() : QString();
}

} // namespace

DorisLayoutPage::DorisLayoutPage(DorisPageHost host, QWidget *parent)
    : QWidget(parent), host_(std::move(host)) {
    setObjectName(QStringLiteral("dorisLayoutPage"));
    buildUi();
    setTargetTable(host_.profile.database, QString());
}

void DorisLayoutPage::setBusy(bool busy) {
    for (int i = 0; i < int(actionButtons_.size()); ++i) {
        if (PushButton *btn = actionButtons_.at(i))
            btn->setEnabled(!busy);
    }
}

void DorisLayoutPage::refreshThemeStyles() {
    dorisUi::refreshCardsTheme(cards_);
}

void DorisLayoutPage::setTargetTable(const QString &dbName, const QString &tableName) {
    if (dbEdit_)
        dbEdit_->setText(dbName.trimmed());
    if (tableEdit_)
        tableEdit_->setText(tableName.trimmed());
}

PushButton *DorisLayoutPage::makeActionButton(const QString &text,
                                              const QString &objectName,
                                              bool primary,
                                              QWidget *parent) {
    auto *btn = new PushButton(text, parent);
    if (!objectName.isEmpty())
        btn->setObjectName(objectName);
    if (primary)
        btn->setProperty("primary", true);
    actionButtons_.append(btn);
    return btn;
}

void DorisLayoutPage::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);

    auto *targetBar = new QWidget(this);
    auto *targetRow = new QHBoxLayout(targetBar);
    targetRow->setContentsMargins(0, 0, 0, 0);
    targetRow->setSpacing(8);

    targetRow->addWidget(new QLabel(trText(QStringLiteral("数据库")), targetBar));
    dbEdit_ = new TextInput(targetBar);
    dbEdit_->setObjectName(QStringLiteral("dorisLayoutDbEdit"));
    dbEdit_->setPlaceholderText(trText(QStringLiteral("输入目标数据库")));
    dbEdit_->setMinimumWidth(160);
    targetRow->addWidget(dbEdit_);

    targetRow->addWidget(new QLabel(trText(QStringLiteral("目标表")), targetBar));
    tableEdit_ = new TextInput(targetBar);
    tableEdit_->setObjectName(QStringLiteral("dorisLayoutTableEdit"));
    tableEdit_->setPlaceholderText(trText(QStringLiteral("输入目标表名")));
    tableEdit_->setMinimumWidth(200);
    targetRow->addWidget(tableEdit_, 1);
    root->addWidget(targetBar);

    root->addWidget(buildDynamicPartitionCard());
    root->addWidget(buildPartitionsCard());
    root->addWidget(buildIndexAndAlterCard());
    root->addWidget(buildColocateCard());
    root->addStretch(1);

    updatePartitionModeControls();
    updateIndexTypeControls();
    updateHistoryControls();
}

QFrame *DorisLayoutPage::buildDynamicPartitionCard() {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);

    auto *header = new QHBoxLayout();
    header->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("动态分区管理")), card));
    header->addStretch(1);
    auto *refreshBtn = makeActionButton(
        trText(QStringLiteral("刷新")), QStringLiteral("dorisLayoutDynRefreshBtn"), false, card);
    connect(refreshBtn, &PushButton::clicked, this, [this]() { refreshDynamicPartitions(); });
    header->addWidget(refreshBtn);
    layout->addLayout(header);

    const QStringList headers = {
        trText(QStringLiteral("表名")), trText(QStringLiteral("启用")),
        trText(QStringLiteral("周期")), trText(QStringLiteral("起始")),
        trText(QStringLiteral("结束")), trText(QStringLiteral("前缀")),
        trText(QStringLiteral("桶数")), trText(QStringLiteral("副本")),
        trText(QStringLiteral("状态")), trText(QStringLiteral("上次创建消息"))
    };
    dynamicTable_ = dorisUi::makeReadOnlyTable(
        headers, QVector<int>{150, 56, 70, 60, 60, 70, 60, 60, 90, 220},
        QStringLiteral("dorisLayoutDynamicTable"), card);
    dynamicTable_->setMinimumHeight(140);
    connect(dynamicTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        const QString tbl = itemText(dynamicTable_, row, 0);
        if (!tbl.isEmpty())
            tableEdit_->setText(tbl);
        dynEnableCheck_->setChecked(itemText(dynamicTable_, row, 1) == boolText(true));
        const int unitIdx = dynTimeUnitCombo_->findData(itemText(dynamicTable_, row, 2).toUpper());
        if (unitIdx >= 0)
            dynTimeUnitCombo_->setCurrentIndex(unitIdx);
        bool ok = false;
        const int startVal = itemText(dynamicTable_, row, 3).toInt(&ok);
        if (ok)
            dynStartSpin_->setValue(startVal);
        const int endVal = itemText(dynamicTable_, row, 4).toInt(&ok);
        if (ok)
            dynEndSpin_->setValue(endVal);
        const QString prefix = itemText(dynamicTable_, row, 5);
        if (!prefix.isEmpty())
            dynPrefixEdit_->setText(prefix);
        const int bucketsVal = itemText(dynamicTable_, row, 6).toInt(&ok);
        if (ok && bucketsVal > 0)
            dynBucketsSpin_->setValue(bucketsVal);
        const int replVal = itemText(dynamicTable_, row, 7).toInt(&ok);
        if (ok && replVal > 0)
            dynReplSpin_->setValue(replVal);
    });
    layout->addWidget(dynamicTable_);

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(8);

    auto *leftForm = new QFormLayout();
    leftForm->setSpacing(6);
    dynEnableCheck_ = new CheckBox(trText(QStringLiteral("启用动态分区")), card);
    dynEnableCheck_->setChecked(true);
    leftForm->addRow(trText(QStringLiteral("状态")), dynEnableCheck_);

    dynTimeUnitCombo_ = new Select(card);
    dynTimeUnitCombo_->setObjectName(QStringLiteral("dorisLayoutDynUnitCombo"));
    dynTimeUnitCombo_->addItem(QStringLiteral("HOUR"), QStringLiteral("HOUR"));
    dynTimeUnitCombo_->addItem(QStringLiteral("DAY"), QStringLiteral("DAY"));
    dynTimeUnitCombo_->addItem(QStringLiteral("WEEK"), QStringLiteral("WEEK"));
    dynTimeUnitCombo_->addItem(QStringLiteral("MONTH"), QStringLiteral("MONTH"));
    dynTimeUnitCombo_->setCurrentIndex(1);
    leftForm->addRow(trText(QStringLiteral("时间单位")), dynTimeUnitCombo_);

    dynStartSpin_ = new NumberInput(card);
    dynStartSpin_->setRange(-100000, 100000);
    dynStartSpin_->setValue(-7);
    leftForm->addRow(trText(QStringLiteral("起始偏移")), dynStartSpin_);

    dynEndSpin_ = new NumberInput(card);
    dynEndSpin_->setRange(-100000, 100000);
    dynEndSpin_->setValue(3);
    leftForm->addRow(trText(QStringLiteral("结束偏移")), dynEndSpin_);

    auto *rightForm = new QFormLayout();
    rightForm->setSpacing(6);
    dynPrefixEdit_ = new TextInput(card);
    dynPrefixEdit_->setObjectName(QStringLiteral("dorisLayoutDynPrefixEdit"));
    dynPrefixEdit_->setText(QStringLiteral("p"));
    rightForm->addRow(trText(QStringLiteral("分区前缀")), dynPrefixEdit_);

    dynBucketsSpin_ = new NumberInput(card);
    dynBucketsSpin_->setRange(1, 10000);
    dynBucketsSpin_->setValue(8);
    rightForm->addRow(trText(QStringLiteral("桶数")), dynBucketsSpin_);

    dynReplSpin_ = new NumberInput(card);
    dynReplSpin_->setRange(1, 128);
    dynReplSpin_->setValue(1);
    rightForm->addRow(trText(QStringLiteral("副本数")), dynReplSpin_);

    auto *historyRow = new QHBoxLayout();
    dynHistoryCheck_ = new CheckBox(trText(QStringLiteral("创建历史分区")), card);
    dynHistoryNumSpin_ = new NumberInput(card);
    dynHistoryNumSpin_->setRange(0, 100000);
    dynHistoryNumSpin_->setValue(0);
    historyRow->addWidget(dynHistoryCheck_);
    historyRow->addWidget(dynHistoryNumSpin_);
    connect(dynHistoryCheck_, &CheckBox::toggled, this, [this]() { updateHistoryControls(); });
    rightForm->addRow(trText(QStringLiteral("历史分区")), historyRow);

    grid->addLayout(leftForm, 0, 0);
    grid->addLayout(rightForm, 0, 1);
    layout->addLayout(grid);

    auto *actions = new QHBoxLayout();
    actions->addStretch(1);
    auto *previewBtn = makeActionButton(
        trText(QStringLiteral("预览 SQL")), QStringLiteral("dorisLayoutDynPreviewBtn"), false, card);
    auto *applyBtn = makeActionButton(
        trText(QStringLiteral("应用动态分区")), QStringLiteral("dorisLayoutDynApplyBtn"), true, card);
    connect(previewBtn, &PushButton::clicked, this, [this]() { previewDynamicPartitionSql(); });
    connect(applyBtn, &PushButton::clicked, this, [this]() { applyDynamicPartitionSql(); });
    actions->addWidget(previewBtn);
    actions->addWidget(applyBtn);
    layout->addLayout(actions);
    return card;
}

QFrame *DorisLayoutPage::buildPartitionsCard() {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);

    auto *header = new QHBoxLayout();
    header->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("分区列表与维护")), card));
    header->addStretch(1);
    auto *refreshBtn = makeActionButton(
        trText(QStringLiteral("刷新分区")), QStringLiteral("dorisLayoutPartRefreshBtn"), false, card);
    connect(refreshBtn, &PushButton::clicked, this, [this]() { refreshPartitions(); });
    header->addWidget(refreshBtn);
    layout->addLayout(header);

    const QStringList headers = {
        trText(QStringLiteral("分区 ID")), trText(QStringLiteral("分区名")),
        trText(QStringLiteral("版本")), trText(QStringLiteral("状态")),
        trText(QStringLiteral("范围")), trText(QStringLiteral("桶数")),
        trText(QStringLiteral("副本")), trText(QStringLiteral("存储介质")),
        trText(QStringLiteral("数据大小")), trText(QStringLiteral("行数"))
    };
    partitionTable_ = dorisUi::makeReadOnlyTable(
        headers, QVector<int>{100, 120, 70, 80, 220, 60, 56, 84, 90, 90},
        QStringLiteral("dorisLayoutPartitionTable"), card);
    partitionTable_->setMinimumHeight(160);
    connect(partitionTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        partNameEdit_->setText(itemText(partitionTable_, row, 1));
    });
    layout->addWidget(partitionTable_);

    auto *form = new QGridLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(6);

    form->addWidget(new QLabel(trText(QStringLiteral("分区名")), card), 0, 0);
    partNameEdit_ = new TextInput(card);
    partNameEdit_->setObjectName(QStringLiteral("dorisLayoutPartNameEdit"));
    partNameEdit_->setPlaceholderText(QStringLiteral("p20260101"));
    form->addWidget(partNameEdit_, 0, 1);

    form->addWidget(new QLabel(trText(QStringLiteral("范围模式")), card), 0, 2);
    partModeCombo_ = new Select(card);
    partModeCombo_->setObjectName(QStringLiteral("dorisLayoutPartModeCombo"));
    partModeCombo_->addItem(QStringLiteral("LESS THAN"), false);
    partModeCombo_->addItem(trText(QStringLiteral("固定范围 [下界, 上界)")), true);
    connect(partModeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updatePartitionModeControls(); });
    form->addWidget(partModeCombo_, 0, 3);

    form->addWidget(new QLabel(trText(QStringLiteral("下界 / 上界值")), card), 1, 0);
    partLowerEdit_ = new TextInput(card);
    partLowerEdit_->setObjectName(QStringLiteral("dorisLayoutPartLowerEdit"));
    partLowerEdit_->setPlaceholderText(QStringLiteral("2026-01-01 / MAXVALUE"));
    form->addWidget(partLowerEdit_, 1, 1);

    form->addWidget(new QLabel(trText(QStringLiteral("固定范围上界")), card), 1, 2);
    partUpperEdit_ = new TextInput(card);
    partUpperEdit_->setObjectName(QStringLiteral("dorisLayoutPartUpperEdit"));
    partUpperEdit_->setPlaceholderText(QStringLiteral("2026-02-01"));
    form->addWidget(partUpperEdit_, 1, 3);

    form->addWidget(new QLabel(trText(QStringLiteral("桶数 (0=默认)")), card), 2, 0);
    partBucketsSpin_ = new NumberInput(card);
    partBucketsSpin_->setRange(0, 10000);
    partBucketsSpin_->setValue(0);
    form->addWidget(partBucketsSpin_, 2, 1);

    partForceCheck_ = new CheckBox(trText(QStringLiteral("删除时使用 FORCE")), card);
    form->addWidget(partForceCheck_, 2, 2, 1, 2);
    layout->addLayout(form);

    auto *actions = new QHBoxLayout();
    actions->addStretch(1);
    auto *prevAddBtn = makeActionButton(
        trText(QStringLiteral("预览新增")), QStringLiteral("dorisLayoutPartPreviewAddBtn"), false, card);
    auto *addBtn = makeActionButton(
        trText(QStringLiteral("新增分区")), QStringLiteral("dorisLayoutPartAddBtn"), true, card);
    auto *prevDropBtn = makeActionButton(
        trText(QStringLiteral("预览删除")), QStringLiteral("dorisLayoutPartPreviewDropBtn"), false, card);
    auto *dropBtn = makeActionButton(
        trText(QStringLiteral("删除分区")), QStringLiteral("dorisLayoutPartDropBtn"), false, card);
    auto *prevTruncBtn = makeActionButton(
        trText(QStringLiteral("预览清空")), QStringLiteral("dorisLayoutPartPreviewTruncBtn"), false, card);
    auto *truncBtn = makeActionButton(
        trText(QStringLiteral("清空分区")), QStringLiteral("dorisLayoutPartTruncBtn"), false, card);
    connect(prevAddBtn, &PushButton::clicked, this, [this]() { previewAddPartitionSql(); });
    connect(addBtn, &PushButton::clicked, this, [this]() { executeAddPartitionSql(); });
    connect(prevDropBtn, &PushButton::clicked, this, [this]() { previewDropPartitionSql(); });
    connect(dropBtn, &PushButton::clicked, this, [this]() { executeDropPartitionSql(); });
    connect(prevTruncBtn, &PushButton::clicked, this, [this]() { previewTruncatePartitionSql(); });
    connect(truncBtn, &PushButton::clicked, this, [this]() { executeTruncatePartitionSql(); });
    actions->addWidget(prevAddBtn);
    actions->addWidget(addBtn);
    actions->addWidget(prevDropBtn);
    actions->addWidget(dropBtn);
    actions->addWidget(prevTruncBtn);
    actions->addWidget(truncBtn);
    layout->addLayout(actions);
    return card;
}

QFrame *DorisLayoutPage::buildIndexAndAlterCard() {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);
    layout->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("索引与变更作业")), card));

    auto *grid = new QGridLayout();
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(6);

    auto *leftForm = new QFormLayout();
    leftForm->setSpacing(6);
    indexNameEdit_ = new TextInput(card);
    indexNameEdit_->setObjectName(QStringLiteral("dorisLayoutIndexNameEdit"));
    indexNameEdit_->setPlaceholderText(QStringLiteral("idx_message"));
    leftForm->addRow(trText(QStringLiteral("索引名")), indexNameEdit_);

    indexColumnEdit_ = new TextInput(card);
    indexColumnEdit_->setObjectName(QStringLiteral("dorisLayoutIndexColEdit"));
    indexColumnEdit_->setPlaceholderText(QStringLiteral("message"));
    leftForm->addRow(trText(QStringLiteral("列名")), indexColumnEdit_);

    indexTypeCombo_ = new Select(card);
    indexTypeCombo_->setObjectName(QStringLiteral("dorisLayoutIndexTypeCombo"));
    indexTypeCombo_->addItem(QStringLiteral("INVERTED"), static_cast<int>(DorisIndexType::Inverted));
    indexTypeCombo_->addItem(QStringLiteral("NGRAM_BF"), static_cast<int>(DorisIndexType::NGramBf));
    indexTypeCombo_->addItem(QStringLiteral("BITMAP"), static_cast<int>(DorisIndexType::Bitmap));
    connect(indexTypeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updateIndexTypeControls(); });
    leftForm->addRow(trText(QStringLiteral("索引类型")), indexTypeCombo_);

    indexCommentEdit_ = new TextInput(card);
    indexCommentEdit_->setObjectName(QStringLiteral("dorisLayoutIndexCommentEdit"));
    leftForm->addRow(trText(QStringLiteral("注释")), indexCommentEdit_);

    auto *rightForm = new QFormLayout();
    rightForm->setSpacing(6);
    indexParserCombo_ = new Select(card);
    indexParserCombo_->setObjectName(QStringLiteral("dorisLayoutIndexParserCombo"));
    indexParserCombo_->addItem(QStringLiteral("unicode"), QStringLiteral("unicode"));
    indexParserCombo_->addItem(QStringLiteral("chinese"), QStringLiteral("chinese"));
    indexParserCombo_->addItem(QStringLiteral("english"), QStringLiteral("english"));
    indexParserCombo_->addItem(QStringLiteral("standard"), QStringLiteral("standard"));
    indexParserCombo_->addItem(QStringLiteral("none"), QStringLiteral("none"));
    rightForm->addRow(trText(QStringLiteral("分词器")), indexParserCombo_);

    indexPhraseCheck_ = new CheckBox(trText(QStringLiteral("支持短语检索")), card);
    rightForm->addRow(trText(QStringLiteral("短语选项")), indexPhraseCheck_);

    auto *ngramRow = new QHBoxLayout();
    indexGramSpin_ = new NumberInput(card);
    indexGramSpin_->setRange(1, 256);
    indexGramSpin_->setValue(3);
    indexBfSizeSpin_ = new NumberInput(card);
    indexBfSizeSpin_->setRange(1, 65536);
    indexBfSizeSpin_->setValue(256);
    ngramRow->addWidget(new QLabel(QStringLiteral("gram"), card));
    ngramRow->addWidget(indexGramSpin_);
    ngramRow->addWidget(new QLabel(QStringLiteral("bf"), card));
    ngramRow->addWidget(indexBfSizeSpin_);
    rightForm->addRow(QStringLiteral("N-Gram BF"), ngramRow);

    buildPartitionsEdit_ = new TextInput(card);
    buildPartitionsEdit_->setObjectName(QStringLiteral("dorisLayoutBuildPartsEdit"));
    buildPartitionsEdit_->setPlaceholderText(trText(QStringLiteral("可选，逗号分隔分区名")));
    rightForm->addRow(trText(QStringLiteral("构建分区")), buildPartitionsEdit_);

    grid->addLayout(leftForm, 0, 0);
    grid->addLayout(rightForm, 0, 1);
    layout->addLayout(grid);

    auto *idxActions = new QHBoxLayout();
    idxActions->addStretch(1);
    auto *prevCreateBtn = makeActionButton(
        trText(QStringLiteral("预览建索引")), QStringLiteral("dorisLayoutIdxPreviewCreateBtn"), false, card);
    auto *createBtn = makeActionButton(
        trText(QStringLiteral("创建索引")), QStringLiteral("dorisLayoutIdxCreateBtn"), true, card);
    auto *prevDropBtn = makeActionButton(
        trText(QStringLiteral("预览删索引")), QStringLiteral("dorisLayoutIdxPreviewDropBtn"), false, card);
    auto *dropBtn = makeActionButton(
        trText(QStringLiteral("删除索引")), QStringLiteral("dorisLayoutIdxDropBtn"), false, card);
    auto *prevBuildBtn = makeActionButton(
        trText(QStringLiteral("预览构建")), QStringLiteral("dorisLayoutIdxPreviewBuildBtn"), false, card);
    auto *buildBtn = makeActionButton(
        trText(QStringLiteral("构建索引")), QStringLiteral("dorisLayoutIdxBuildBtn"), false, card);
    connect(prevCreateBtn, &PushButton::clicked, this, [this]() { previewCreateIndexSql(); });
    connect(createBtn, &PushButton::clicked, this, [this]() { executeCreateIndexSql(); });
    connect(prevDropBtn, &PushButton::clicked, this, [this]() { previewDropIndexSql(); });
    connect(dropBtn, &PushButton::clicked, this, [this]() { executeDropIndexSql(); });
    connect(prevBuildBtn, &PushButton::clicked, this, [this]() { previewBuildIndexSql(); });
    connect(buildBtn, &PushButton::clicked, this, [this]() { executeBuildIndexSql(); });
    idxActions->addWidget(prevCreateBtn);
    idxActions->addWidget(createBtn);
    idxActions->addWidget(prevDropBtn);
    idxActions->addWidget(dropBtn);
    idxActions->addWidget(prevBuildBtn);
    idxActions->addWidget(buildBtn);
    layout->addLayout(idxActions);

    auto *alterBar = new QHBoxLayout();
    alterRollupCheck_ = new CheckBox(trText(QStringLiteral("查看 ROLLUP 作业")), card);
    alterBar->addWidget(alterRollupCheck_);
    alterBar->addStretch(1);
    auto *refreshAlterBtn = makeActionButton(
        trText(QStringLiteral("刷新作业")), QStringLiteral("dorisLayoutAlterRefreshBtn"), false, card);
    auto *prevCancelBtn = makeActionButton(
        trText(QStringLiteral("预览取消")), QStringLiteral("dorisLayoutAlterPreviewCancelBtn"), false, card);
    auto *cancelAlterBtn = makeActionButton(
        trText(QStringLiteral("取消变更作业")), QStringLiteral("dorisLayoutAlterCancelBtn"), false, card);
    connect(refreshAlterBtn, &PushButton::clicked, this, [this]() { refreshAlterJobs(); });
    connect(prevCancelBtn, &PushButton::clicked, this, [this]() { previewCancelAlterSql(); });
    connect(cancelAlterBtn, &PushButton::clicked, this, [this]() { executeCancelAlterSql(); });
    alterBar->addWidget(refreshAlterBtn);
    alterBar->addWidget(prevCancelBtn);
    alterBar->addWidget(cancelAlterBtn);
    layout->addLayout(alterBar);

    const QStringList alterHeaders = {
        trText(QStringLiteral("作业 ID")), trText(QStringLiteral("表名")),
        trText(QStringLiteral("索引名")), trText(QStringLiteral("状态")),
        trText(QStringLiteral("进度")), trText(QStringLiteral("创建时间")),
        trText(QStringLiteral("完成时间")), trText(QStringLiteral("消息"))
    };
    alterTable_ = dorisUi::makeReadOnlyTable(
        alterHeaders, QVector<int>{100, 140, 130, 100, 76, 150, 150, 200},
        QStringLiteral("dorisLayoutAlterTable"), card);
    alterTable_->setMinimumHeight(140);
    connect(alterTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        const QString tbl = itemText(alterTable_, row, 1);
        if (!tbl.isEmpty())
            tableEdit_->setText(tbl);
    });
    layout->addWidget(alterTable_);
    return card;
}

QFrame *DorisLayoutPage::buildColocateCard() {
    QFrame *card = dorisUi::makeCard(this, cards_);
    QVBoxLayout *layout = dorisUi::makeCardLayout(card);

    auto *header = new QHBoxLayout();
    header->addWidget(dorisUi::makeSectionTitle(trText(QStringLiteral("Colocate 分组")), card));
    header->addStretch(1);
    auto *refreshBtn = makeActionButton(
        trText(QStringLiteral("刷新分组")), QStringLiteral("dorisLayoutColocateRefreshBtn"), false, card);
    connect(refreshBtn, &PushButton::clicked, this, [this]() { refreshColocateGroups(); });
    header->addWidget(refreshBtn);
    layout->addLayout(header);

    const QStringList headers = {
        trText(QStringLiteral("分组 ID")), trText(QStringLiteral("分组名")),
        trText(QStringLiteral("表 ID 列表")), trText(QStringLiteral("桶数")),
        trText(QStringLiteral("副本")), trText(QStringLiteral("分布列")),
        trText(QStringLiteral("稳定")), trText(QStringLiteral("错误信息"))
    };
    colocateTable_ = dorisUi::makeReadOnlyTable(
        headers, QVector<int>{110, 160, 160, 64, 60, 140, 64, 200},
        QStringLiteral("dorisLayoutColocateTable"), card);
    colocateTable_->setMinimumHeight(130);
    connect(colocateTable_, &QTableWidget::cellClicked, this, [this](int row, int) {
        colocateGroupEdit_->setText(itemText(colocateTable_, row, 1));
    });
    layout->addWidget(colocateTable_);

    auto *bindRow = new QHBoxLayout();
    bindRow->addWidget(new QLabel(trText(QStringLiteral("分组名称")), card));
    colocateGroupEdit_ = new TextInput(card);
    colocateGroupEdit_->setObjectName(QStringLiteral("dorisLayoutColocateGroupEdit"));
    colocateGroupEdit_->setPlaceholderText(trText(QStringLiteral("留空表示解绑 Colocate 分组")));
    bindRow->addWidget(colocateGroupEdit_, 1);

    auto *previewBtn = makeActionButton(
        trText(QStringLiteral("预览 SQL")), QStringLiteral("dorisLayoutColocatePreviewBtn"), false, card);
    auto *applyBtn = makeActionButton(
        trText(QStringLiteral("绑定分组")), QStringLiteral("dorisLayoutColocateApplyBtn"), true, card);
    connect(previewBtn, &PushButton::clicked, this, [this]() { previewSetColocateSql(); });
    connect(applyBtn, &PushButton::clicked, this, [this]() { executeSetColocateSql(); });
    bindRow->addWidget(previewBtn);
    bindRow->addWidget(applyBtn);
    layout->addLayout(bindRow);
    return card;
}

void DorisLayoutPage::updatePartitionModeControls() {
    if (partModeCombo_ && partUpperEdit_)
        partUpperEdit_->setEnabled(partModeCombo_->currentData().toBool());
}

void DorisLayoutPage::updateIndexTypeControls() {
    if (!indexTypeCombo_)
        return;
    const auto type = static_cast<DorisIndexType>(indexTypeCombo_->currentData().toInt());
    const bool isInverted = (type == DorisIndexType::Inverted);
    const bool isNGram = (type == DorisIndexType::NGramBf);
    if (indexParserCombo_)
        indexParserCombo_->setEnabled(isInverted);
    if (indexPhraseCheck_)
        indexPhraseCheck_->setEnabled(isInverted);
    if (indexGramSpin_)
        indexGramSpin_->setEnabled(isNGram);
    if (indexBfSizeSpin_)
        indexBfSizeSpin_->setEnabled(isNGram);
}

void DorisLayoutPage::updateHistoryControls() {
    if (dynHistoryCheck_ && dynHistoryNumSpin_)
        dynHistoryNumSpin_->setEnabled(dynHistoryCheck_->isChecked());
}

void DorisLayoutPage::reportError(const QString &context, const QString &detail) {
    const QString msg = trText(QStringLiteral("%1失败：%2")).arg(context, detail);
    if (host_.setStatus)
        host_.setStatus(msg, QStringLiteral("error"));
    if (host_.appendConsole)
        host_.appendConsole(msg);
}

void DorisLayoutPage::runSqlPreview(const QString &comment,
                                    const QString &statusMsg,
                                    const QString &errContext,
                                    const std::function<QString()> &builder) {
    try {
        const QString sql = builder();
        if (host_.previewSql)
            host_.previewSql(comment, sql, statusMsg);
    } catch (const std::exception &ex) {
        reportError(errContext, QString::fromUtf8(ex.what()));
    }
}

void DorisLayoutPage::runSqlExec(const QString &taskLabel,
                                 const QString &okBadge,
                                 const QString &errContext,
                                 const std::function<QString()> &builder) {
    if (!host_.runSqlAction)
        return;
    try {
        const QString sql = builder();
        host_.runSqlAction(taskLabel, sql, okBadge);
    } catch (const std::exception &ex) {
        reportError(errContext, QString::fromUtf8(ex.what()));
    }
}

QString DorisLayoutPage::buildDynamicSqlFromForm() const {
    DorisDynamicPartitionConfig cfg;
    cfg.enable = dynEnableCheck_->isChecked();
    cfg.timeUnit = dynTimeUnitCombo_->currentData().toString();
    cfg.start = dynStartSpin_->value();
    cfg.end = dynEndSpin_->value();
    cfg.prefix = dynPrefixEdit_->text();
    cfg.buckets = dynBucketsSpin_->value();
    cfg.replicationNum = dynReplSpin_->value();
    cfg.createHistoryPartition = dynHistoryCheck_->isChecked();
    cfg.historyPartitionNum = dynHistoryNumSpin_->value();
    return buildDorisAlterDynamicPartitionSql(currentDb(), currentTable(), cfg);
}

QString DorisLayoutPage::buildAddPartitionSqlFromForm() const {
    return buildDorisAddRangePartitionSql(
        currentDb(), currentTable(), partNameEdit_->text(),
        partLowerEdit_->text(), partUpperEdit_->text(),
        partModeCombo_->currentData().toBool(), partBucketsSpin_->value());
}

QString DorisLayoutPage::buildCreateIndexSqlFromForm() const {
    DorisIndexSpec spec;
    spec.indexName = indexNameEdit_->text();
    spec.columnName = indexColumnEdit_->text();
    spec.type = static_cast<DorisIndexType>(indexTypeCombo_->currentData().toInt());
    spec.parser = indexParserCombo_->currentData().toString();
    spec.supportPhrase = indexPhraseCheck_->isChecked();
    spec.gramSize = indexGramSpin_->value();
    spec.bfSize = indexBfSizeSpin_->value();
    spec.comment = indexCommentEdit_->text();
    return buildDorisCreateIndexSql(currentDb(), currentTable(), spec);
}

QString DorisLayoutPage::currentDb() const {
    return dbEdit_ ? dbEdit_->text().trimmed() : QString();
}

QString DorisLayoutPage::currentTable() const {
    return tableEdit_ ? tableEdit_->text().trimmed() : QString();
}

QStringList DorisLayoutPage::parsePartitionList(const QString &raw) const {
    QStringList out;
    const QStringList items = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(items.size()); ++i) {
        const QString p = items.at(i).trimmed();
        if (!p.isEmpty())
            out.append(p);
    }
    return out;
}

void DorisLayoutPage::refreshDynamicPartitions() {
    if (!host_.runFetchSql)
        return;
    try {
        const QString sql = buildDorisShowDynamicPartitionTablesSql(currentDb());
        host_.runFetchSql(
            trText(QStringLiteral("刷新动态分区表")),
            QStringLiteral("-- SHOW DYNAMIC PARTITION TABLES"), sql, 200,
            [this](const QueryResult &result) {
                if (!result.error.isEmpty()) {
                    reportError(trText(QStringLiteral("读取动态分区")), result.error);
                    return;
                }
                const auto rows = parseDorisDynamicPartitionTables(result);
                dynamicTable_->setRowCount(int(rows.size()));
                for (int i = 0; i < int(rows.size()); ++i) {
                    const auto &r = rows.at(i);
                    dorisUi::setTableRow(
                        dynamicTable_, i,
                        QStringList{r.tableName, boolText(r.enable), r.timeUnit, r.start, r.end,
                                    r.prefix, r.buckets, r.replicationNum, r.state,
                                    r.lastCreatePartitionMsg},
                        QVector<Qt::Alignment>{kAlignL, kAlignC, kAlignC, kAlignR, kAlignR,
                                               kAlignC, kAlignR, kAlignR, kAlignC, kAlignL});
                }
                if (host_.setStatus) {
                    host_.setStatus(
                        trText(QStringLiteral("已加载 %1 张动态分区表")).arg(int(rows.size())),
                        QStringLiteral("ok"));
                }
            });
    } catch (const std::exception &ex) {
        reportError(trText(QStringLiteral("构建动态分区查询")), QString::fromUtf8(ex.what()));
    }
}

void DorisLayoutPage::previewDynamicPartitionSql() {
    runSqlPreview(trText(QStringLiteral("-- 修改动态分区属性")),
                  trText(QStringLiteral("已生成动态分区 ALTER SQL")),
                  trText(QStringLiteral("生成动态分区 SQL")),
                  [this]() { return buildDynamicSqlFromForm(); });
}

void DorisLayoutPage::applyDynamicPartitionSql() {
    runSqlExec(trText(QStringLiteral("应用动态分区配置")),
               trText(QStringLiteral("动态分区已更新")),
               trText(QStringLiteral("应用动态分区")),
               [this]() { return buildDynamicSqlFromForm(); });
}

void DorisLayoutPage::refreshPartitions() {
    if (!host_.runFetchSql)
        return;
    try {
        const QString sql = buildDorisShowPartitionsSql(currentDb(), currentTable(), 200);
        host_.runFetchSql(
            trText(QStringLiteral("刷新分区列表")),
            QStringLiteral("-- SHOW PARTITIONS"), sql, 200,
            [this](const QueryResult &result) {
                if (!result.error.isEmpty()) {
                    reportError(trText(QStringLiteral("读取分区列表")), result.error);
                    return;
                }
                const auto rows = parseDorisPartitions(result);
                partitionTable_->setRowCount(int(rows.size()));
                for (int i = 0; i < int(rows.size()); ++i) {
                    const auto &r = rows.at(i);
                    dorisUi::setTableRow(
                        partitionTable_, i,
                        QStringList{QString::number(r.partitionId), r.partitionName,
                                    QString::number(r.visibleVersion), r.state, r.range,
                                    QString::number(r.buckets), QString::number(r.replicationNum),
                                    r.storageMedium, r.dataSize, QString::number(r.rowCount)},
                        QVector<Qt::Alignment>{kAlignR, kAlignL, kAlignR, kAlignC, kAlignL,
                                               kAlignR, kAlignR, kAlignC, kAlignR, kAlignR});
                }
                if (host_.setStatus) {
                    host_.setStatus(
                        trText(QStringLiteral("已加载 %1 个分区")).arg(int(rows.size())),
                        QStringLiteral("ok"));
                }
            });
    } catch (const std::exception &ex) {
        reportError(trText(QStringLiteral("构建分区查询")), QString::fromUtf8(ex.what()));
    }
}

void DorisLayoutPage::previewAddPartitionSql() {
    runSqlPreview(trText(QStringLiteral("-- 新增范围分区")),
                  trText(QStringLiteral("已生成新增分区 SQL")),
                  trText(QStringLiteral("生成新增分区 SQL")),
                  [this]() { return buildAddPartitionSqlFromForm(); });
}

void DorisLayoutPage::executeAddPartitionSql() {
    runSqlExec(trText(QStringLiteral("新增分区")),
               trText(QStringLiteral("分区已新增")),
               trText(QStringLiteral("新增分区")),
               [this]() { return buildAddPartitionSqlFromForm(); });
}

void DorisLayoutPage::previewDropPartitionSql() {
    runSqlPreview(trText(QStringLiteral("-- 删除分区")), trText(QStringLiteral("已生成删除分区 SQL")),
                  trText(QStringLiteral("生成删除分区 SQL")),
                  [this]() { return buildDorisDropPartitionSql(currentDb(), currentTable(), partNameEdit_->text(), partForceCheck_->isChecked()); });
}

void DorisLayoutPage::executeDropPartitionSql() {
    runSqlExec(trText(QStringLiteral("删除分区")), trText(QStringLiteral("分区已删除")),
               trText(QStringLiteral("删除分区")),
               [this]() { return buildDorisDropPartitionSql(currentDb(), currentTable(), partNameEdit_->text(), partForceCheck_->isChecked()); });
}

void DorisLayoutPage::previewTruncatePartitionSql() {
    runSqlPreview(trText(QStringLiteral("-- 清空分区数据")), trText(QStringLiteral("已生成清空分区 SQL")),
                  trText(QStringLiteral("生成清空分区 SQL")),
                  [this]() { return buildDorisTruncatePartitionSql(currentDb(), currentTable(), partNameEdit_->text()); });
}

void DorisLayoutPage::executeTruncatePartitionSql() {
    runSqlExec(trText(QStringLiteral("清空分区")), trText(QStringLiteral("分区已清空")),
               trText(QStringLiteral("清空分区")),
               [this]() { return buildDorisTruncatePartitionSql(currentDb(), currentTable(), partNameEdit_->text()); });
}

void DorisLayoutPage::previewCreateIndexSql() {
    runSqlPreview(trText(QStringLiteral("-- 创建索引")), trText(QStringLiteral("已生成创建索引 SQL")),
                  trText(QStringLiteral("生成建索引 SQL")), [this]() { return buildCreateIndexSqlFromForm(); });
}

void DorisLayoutPage::executeCreateIndexSql() {
    runSqlExec(trText(QStringLiteral("创建索引")), trText(QStringLiteral("索引创建任务已提交")),
               trText(QStringLiteral("创建索引")), [this]() { return buildCreateIndexSqlFromForm(); });
}

void DorisLayoutPage::previewDropIndexSql() {
    runSqlPreview(trText(QStringLiteral("-- 删除索引")), trText(QStringLiteral("已生成删除索引 SQL")),
                  trText(QStringLiteral("生成删索引 SQL")),
                  [this]() { return buildDorisDropIndexSql(currentDb(), currentTable(), indexNameEdit_->text()); });
}

void DorisLayoutPage::executeDropIndexSql() {
    runSqlExec(trText(QStringLiteral("删除索引")), trText(QStringLiteral("索引已删除")),
               trText(QStringLiteral("删除索引")),
               [this]() { return buildDorisDropIndexSql(currentDb(), currentTable(), indexNameEdit_->text()); });
}

void DorisLayoutPage::previewBuildIndexSql() {
    runSqlPreview(trText(QStringLiteral("-- 构建存量数据索引")), trText(QStringLiteral("已生成 BUILD INDEX SQL")),
                  trText(QStringLiteral("生成构建索引 SQL")),
                  [this]() { return buildDorisBuildIndexSql(currentDb(), currentTable(), indexNameEdit_->text(), parsePartitionList(buildPartitionsEdit_->text())); });
}

void DorisLayoutPage::executeBuildIndexSql() {
    runSqlExec(trText(QStringLiteral("构建索引")), trText(QStringLiteral("索引构建任务已提交")),
               trText(QStringLiteral("构建索引")),
               [this]() { return buildDorisBuildIndexSql(currentDb(), currentTable(), indexNameEdit_->text(), parsePartitionList(buildPartitionsEdit_->text())); });
}

void DorisLayoutPage::refreshAlterJobs() {
    if (!host_.runFetchSql)
        return;
    try {
        const QString sql = buildDorisShowAlterTableSql(currentDb(), alterRollupCheck_->isChecked());
        host_.runFetchSql(
            trText(QStringLiteral("刷新变更作业")), QStringLiteral("-- SHOW ALTER TABLE"), sql, 200,
            [this](const QueryResult &result) {
                if (!result.error.isEmpty()) {
                    reportError(trText(QStringLiteral("读取变更作业")), result.error);
                    return;
                }
                const auto jobs = parseDorisAlterJobs(result);
                alterTable_->setRowCount(int(jobs.size()));
                for (int i = 0; i < int(jobs.size()); ++i) {
                    const auto &j = jobs.at(i);
                    dorisUi::setTableRow(alterTable_, i,
                        QStringList{j.jobId, j.tableName, j.indexName, j.state, j.progress, j.createTime, j.finishTime, j.msg},
                        QVector<Qt::Alignment>{kAlignR, kAlignL, kAlignL, kAlignC, kAlignC, kAlignL, kAlignL, kAlignL});
                }
                if (host_.setStatus)
                    host_.setStatus(trText(QStringLiteral("已加载 %1 条变更作业")).arg(int(jobs.size())), QStringLiteral("ok"));
            });
    } catch (const std::exception &ex) {
        reportError(trText(QStringLiteral("构建变更作业查询")), QString::fromUtf8(ex.what()));
    }
}

void DorisLayoutPage::previewCancelAlterSql() {
    runSqlPreview(trText(QStringLiteral("-- 取消变更作业")), trText(QStringLiteral("已生成取消变更作业 SQL")),
                  trText(QStringLiteral("生成取消变更 SQL")),
                  [this]() { return buildDorisCancelAlterTableSql(currentDb(), currentTable(), alterRollupCheck_->isChecked()); });
}

void DorisLayoutPage::executeCancelAlterSql() {
    runSqlExec(trText(QStringLiteral("取消变更作业")), trText(QStringLiteral("取消指令已提交")),
               trText(QStringLiteral("取消变更作业")),
               [this]() { return buildDorisCancelAlterTableSql(currentDb(), currentTable(), alterRollupCheck_->isChecked()); });
}

void DorisLayoutPage::refreshColocateGroups() {
    if (!host_.runFetchSql)
        return;
    host_.runFetchSql(
        trText(QStringLiteral("刷新 Colocate 分组")), QStringLiteral("-- SHOW PROC '/colocation_group'"),
        buildDorisShowColocateGroupsSql(), 200,
        [this](const QueryResult &result) {
            if (!result.error.isEmpty()) {
                reportError(trText(QStringLiteral("读取 Colocate 分组")), result.error);
                return;
            }
            const auto groups = parseDorisColocateGroups(result);
            colocateTable_->setRowCount(int(groups.size()));
            for (int i = 0; i < int(groups.size()); ++i) {
                const auto &g = groups.at(i);
                dorisUi::setTableRow(colocateTable_, i,
                    QStringList{g.groupId, g.groupName, g.tableIds, QString::number(g.bucketsNum),
                                QString::number(g.replicationNum), g.distCols, boolText(g.isStable), g.errMsg},
                    QVector<Qt::Alignment>{kAlignR, kAlignL, kAlignL, kAlignR, kAlignR, kAlignL, kAlignC, kAlignL});
            }
            if (host_.setStatus)
                host_.setStatus(trText(QStringLiteral("已加载 %1 个 Colocate 分组")).arg(int(groups.size())), QStringLiteral("ok"));
        });
}

void DorisLayoutPage::previewSetColocateSql() {
    runSqlPreview(trText(QStringLiteral("-- 设置 Colocate 分组")), trText(QStringLiteral("已生成 Colocate 分组 SQL")),
                  trText(QStringLiteral("生成 Colocate SQL")),
                  [this]() { return buildDorisSetColocateGroupSql(currentDb(), currentTable(), colocateGroupEdit_->text()); });
}

void DorisLayoutPage::executeSetColocateSql() {
    runSqlExec(trText(QStringLiteral("设置 Colocate 分组")), trText(QStringLiteral("Colocate 分组已更新")),
               trText(QStringLiteral("设置 Colocate 分组")),
               [this]() { return buildDorisSetColocateGroupSql(currentDb(), currentTable(), colocateGroupEdit_->text()); });
}

} // namespace quesail::ui
