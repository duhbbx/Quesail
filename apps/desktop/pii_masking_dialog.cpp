#include "pii_masking_dialog.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTableView>
#include <QUuid>
#include <QVBoxLayout>

using namespace quesail;
using namespace quesail::ui;

namespace {

constexpr int kColName = 0;
constexpr int kColKind = 1;
constexpr int kColPattern = 2;
constexpr int kColPrefix = 3;
constexpr int kColSuffix = 4;
constexpr int kColEnabled = 5;

void applyBadgeStyle(QLabel *badge, const QString &kind) {
    if (!badge)
        return;
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setProperty("badgeKind", kind);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:2px 9px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

} // namespace

PiiMaskingDialog::PiiMaskingDialog(const PiiMaskingConfig &initial, QWidget *parent)
    : QDialog(parent), config_(initial) {
    setObjectName(QStringLiteral("piiMaskingDialog"));
    setWindowTitle(QStringLiteral("敏感数据脱敏规则"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(860, 680);
    setMinimumSize(720, 560);
    applyTheme(this);

    const auto p = themePalette(currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    // Header bar: master toggle + status badge + description
    auto *headerCard = new QFrame(this);
    headerCard->setObjectName(QStringLiteral("piiMaskingHeaderCard"));
    styleCardPanel(headerCard, currentThemeMode());
    auto *headerLayout = new QVBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(6);

    auto *headerTop = new QHBoxLayout;
    headerTop->setSpacing(10);
    masterEnabledCheck_ = new CheckBox(QStringLiteral("启用敏感数据脱敏"), headerCard);
    masterEnabledCheck_->setObjectName(QStringLiteral("piiMasterEnabledCheck"));
    masterEnabledCheck_->setChecked(config_.enabled);
    masterBadge_ = makeBadgeLabel(
        config_.enabled ? QStringLiteral("已开启") : QStringLiteral("已关闭"),
        config_.enabled ? QStringLiteral("success") : QStringLiteral("warning"),
        headerCard);
    masterBadge_->setObjectName(QStringLiteral("piiMasterBadge"));
    headerTop->addWidget(masterEnabledCheck_);
    headerTop->addWidget(masterBadge_);
    headerTop->addStretch();

    auto *subtitle = new QLabel(
        QStringLiteral("命中规则的列会在查询结果展示、导出及发送给 AI 助手的上下文中自动脱敏，支持按列名正则或值正则匹配。"),
        headerCard);
    subtitle->setObjectName(QStringLiteral("piiSubtitle"));
    subtitle->setWordWrap(true);
    subtitle->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));

    headerLayout->addLayout(headerTop);
    headerLayout->addWidget(subtitle);
    root->addWidget(headerCard);

    // Toolbar + rule table
    auto *toolbar = new QHBoxLayout;
    toolbar->setSpacing(6);
    addButton_ = new Button(QStringLiteral("添加规则"), QStringLiteral("piiAddRule"), QuickActionIcon::Add, this);
    removeButton_ = new Button(QStringLiteral("删除规则"), QStringLiteral("piiRemoveRule"), QuickActionIcon::Remove, this);
    restoreDefaultsButton_ = new Button(QStringLiteral("恢复默认"), QStringLiteral("piiRestoreDefaults"), QuickActionIcon::Refresh, this);
    toolbar->addWidget(addButton_);
    toolbar->addWidget(removeButton_);
    toolbar->addWidget(restoreDefaultsButton_);
    toolbar->addStretch();
    root->addLayout(toolbar);

    rulesModel_ = new QStandardItemModel(0, 6, this);
    rulesModel_->setHorizontalHeaderLabels({
        QStringLiteral("规则名称"),
        QStringLiteral("类型"),
        QStringLiteral("列名正则"),
        QStringLiteral("保留前N"),
        QStringLiteral("保留后N"),
        QStringLiteral("启用状态"),
    });

    rulesTable_ = new QTableView(this);
    rulesTable_->setObjectName(QStringLiteral("piiRulesTable"));
    rulesTable_->setModel(rulesModel_);
    rulesTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    rulesTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    rulesTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    rulesTable_->setAlternatingRowColors(true);
    rulesTable_->verticalHeader()->hide();
    rulesTable_->horizontalHeader()->setStretchLastSection(false);
    rulesTable_->horizontalHeader()->setSectionResizeMode(kColName, QHeaderView::Interactive);
    rulesTable_->horizontalHeader()->setSectionResizeMode(kColKind, QHeaderView::ResizeToContents);
    rulesTable_->horizontalHeader()->setSectionResizeMode(kColPattern, QHeaderView::Stretch);
    rulesTable_->horizontalHeader()->setSectionResizeMode(kColPrefix, QHeaderView::ResizeToContents);
    rulesTable_->horizontalHeader()->setSectionResizeMode(kColSuffix, QHeaderView::ResizeToContents);
    rulesTable_->horizontalHeader()->setSectionResizeMode(kColEnabled, QHeaderView::ResizeToContents);
    rulesTable_->setColumnWidth(kColName, 140);
    rulesTable_->setMinimumHeight(180);
    root->addWidget(rulesTable_, 1);

    // Rule editor card
    editorCard_ = new QFrame(this);
    editorCard_->setObjectName(QStringLiteral("piiRuleEditorCard"));
    styleCardPanel(editorCard_, currentThemeMode());
    auto *editorLayout = new QVBoxLayout(editorCard_);
    editorLayout->setContentsMargins(14, 10, 14, 10);
    editorLayout->setSpacing(8);

    auto *editorTitleRow = new QHBoxLayout;
    auto *editorTitle = new QLabel(QStringLiteral("规则详情"), editorCard_);
    editorTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1; background:transparent; border:0;").arg(p.textPrimary));
    regexStatusLabel_ = new QLabel(editorCard_);
    regexStatusLabel_->setObjectName(QStringLiteral("piiRegexStatus"));
    regexStatusLabel_->setStyleSheet(QStringLiteral("color:%1; font-size:11px; background:transparent; border:0;").arg(p.danger));
    editorTitleRow->addWidget(editorTitle);
    editorTitleRow->addStretch();
    editorTitleRow->addWidget(regexStatusLabel_);
    editorLayout->addLayout(editorTitleRow);

    auto *form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 0);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(8);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    auto *rowOne = new QHBoxLayout;
    rowOne->setSpacing(10);
    ruleNameEdit_ = new TextInput(editorCard_);
    ruleNameEdit_->setObjectName(QStringLiteral("piiRuleNameEdit"));
    ruleNameEdit_->setPlaceholderText(QStringLiteral("例如：员工编号"));
    ruleKindSelect_ = new Select(editorCard_);
    ruleKindSelect_->setObjectName(QStringLiteral("piiRuleKindSelect"));
    for (const PiiRuleKind kind : {PiiRuleKind::MobilePhone, PiiRuleKind::IdCard, PiiRuleKind::Email,
                                   PiiRuleKind::BankCard, PiiRuleKind::SecretToken, PiiRuleKind::CustomRegex}) {
        ruleKindSelect_->addItem(piiRuleKindLabel(kind), piiRuleKindKey(kind));
    }
    ruleEnabledCheck_ = new CheckBox(QStringLiteral("启用此规则"), editorCard_);
    ruleEnabledCheck_->setObjectName(QStringLiteral("piiRuleEnabledCheck"));
    rowOne->addWidget(ruleNameEdit_, 2);
    rowOne->addWidget(ruleKindSelect_, 1);
    rowOne->addWidget(ruleEnabledCheck_);
    form->addRow(QStringLiteral("名称与类型"), rowOne);

    columnPatternEdit_ = new TextInput(editorCard_);
    columnPatternEdit_->setObjectName(QStringLiteral("piiColumnPatternEdit"));
    columnPatternEdit_->setPlaceholderText(QStringLiteral("不区分大小写正则，例如：phone|mobile|tel"));
    form->addRow(QStringLiteral("列名正则"), columnPatternEdit_);

    valueRegexEdit_ = new TextInput(editorCard_);
    valueRegexEdit_->setObjectName(QStringLiteral("piiValueRegexEdit"));
    valueRegexEdit_->setPlaceholderText(QStringLiteral("可选，用于自定义正则匹配或 AI 上下文文本脱敏"));
    form->addRow(QStringLiteral("值正则"), valueRegexEdit_);

    auto *boundsRow = new QHBoxLayout;
    boundsRow->setSpacing(10);
    keepPrefixSpin_ = new NumberInput(editorCard_);
    keepPrefixSpin_->setObjectName(QStringLiteral("piiKeepPrefixSpin"));
    keepPrefixSpin_->setRange(0, 64);
    keepSuffixSpin_ = new NumberInput(editorCard_);
    keepSuffixSpin_->setObjectName(QStringLiteral("piiKeepSuffixSpin"));
    keepSuffixSpin_->setRange(0, 64);
    maskCharEdit_ = new TextInput(editorCard_);
    maskCharEdit_->setObjectName(QStringLiteral("piiMaskCharEdit"));
    maskCharEdit_->setMaxLength(1);
    maskCharEdit_->setFixedWidth(48);
    maskCharEdit_->setAlignment(Qt::AlignCenter);
    maskCharEdit_->setPlaceholderText(QStringLiteral("*"));
    boundsRow->addWidget(new QLabel(QStringLiteral("前"), editorCard_));
    boundsRow->addWidget(keepPrefixSpin_);
    boundsRow->addWidget(new QLabel(QStringLiteral("后"), editorCard_));
    boundsRow->addWidget(keepSuffixSpin_);
    boundsRow->addSpacing(8);
    boundsRow->addWidget(new QLabel(QStringLiteral("脱敏字符"), editorCard_));
    boundsRow->addWidget(maskCharEdit_);
    boundsRow->addStretch();
    form->addRow(QStringLiteral("保留位数"), boundsRow);

    editorLayout->addLayout(form);
    root->addWidget(editorCard_);

    // Live interactive test card
    previewCard_ = new QFrame(this);
    previewCard_->setObjectName(QStringLiteral("piiLivePreviewCard"));
    styleCardPanel(previewCard_, currentThemeMode());
    auto *previewLayout = new QVBoxLayout(previewCard_);
    previewLayout->setContentsMargins(14, 10, 14, 10);
    previewLayout->setSpacing(8);

    auto *previewHeader = new QHBoxLayout;
    auto *previewTitle = new QLabel(QStringLiteral("实时脱敏测试"), previewCard_);
    previewTitle->setStyleSheet(QStringLiteral("font-weight:600; color:%1; background:transparent; border:0;").arg(p.textPrimary));
    previewStatusLabel_ = new QLabel(previewCard_);
    previewStatusLabel_->setObjectName(QStringLiteral("piiPreviewStatus"));
    previewStatusLabel_->setStyleSheet(QStringLiteral("font-size:11px; color:%1; background:transparent; border:0;").arg(p.textSecondary));
    previewHeader->addWidget(previewTitle);
    previewHeader->addStretch();
    previewHeader->addWidget(previewStatusLabel_);
    previewLayout->addLayout(previewHeader);

    auto *previewRow = new QHBoxLayout;
    previewRow->setSpacing(10);
    previewColumnEdit_ = new TextInput(QStringLiteral("phone"), previewCard_);
    previewColumnEdit_->setObjectName(QStringLiteral("piiPreviewColumnEdit"));
    previewColumnEdit_->setPlaceholderText(QStringLiteral("列名，例如 phone"));
    previewValueEdit_ = new TextInput(QStringLiteral("13800138000"), previewCard_);
    previewValueEdit_->setObjectName(QStringLiteral("piiPreviewValueEdit"));
    previewValueEdit_->setPlaceholderText(QStringLiteral("样本值，例如 13800138000"));
    previewBadge_ = makeBadgeLabel(QString(), QStringLiteral("success"), previewCard_);
    previewBadge_->setObjectName(QStringLiteral("piiPreviewBadge"));
    previewBadge_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    previewBadge_->setMinimumWidth(140);
    previewBadge_->setAlignment(Qt::AlignCenter);

    previewRow->addWidget(new QLabel(QStringLiteral("列名"), previewCard_));
    previewRow->addWidget(previewColumnEdit_, 1);
    previewRow->addWidget(new QLabel(QStringLiteral("样本值"), previewCard_));
    previewRow->addWidget(previewValueEdit_, 2);
    previewRow->addWidget(new QLabel(QStringLiteral("脱敏结果"), previewCard_));
    previewRow->addWidget(previewBadge_);
    previewLayout->addLayout(previewRow);
    root->addWidget(previewCard_);

    // Footer buttons
    auto *footer = new QHBoxLayout;
    footer->addStretch();
    cancelButton_ = new PushButton(QStringLiteral("取消"), this);
    cancelButton_->setObjectName(QStringLiteral("piiCancelButton"));
    cancelButton_->setAutoDefault(false);
    saveButton_ = new PushButton(QStringLiteral("确定"), this);
    saveButton_->setObjectName(QStringLiteral("piiSaveButton"));
    saveButton_->setProperty("primary", true);
    saveButton_->setDefault(true);
    footer->addWidget(cancelButton_);
    footer->addWidget(saveButton_);
    root->addLayout(footer);

    // Signal wiring (Qt 5.15 & Qt 6 compatible)
    connect(masterEnabledCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        config_.enabled = checked;
        masterBadge_->setText(checked ? QStringLiteral("已开启") : QStringLiteral("已关闭"));
        applyBadgeStyle(masterBadge_, checked ? QStringLiteral("success") : QStringLiteral("warning"));
        updateControlStates();
        updateLivePreview();
    });

    connect(addButton_, &QToolButton::clicked, this, &PiiMaskingDialog::addRule);
    connect(removeButton_, &QToolButton::clicked, this, &PiiMaskingDialog::removeSelectedRule);
    connect(restoreDefaultsButton_, &QToolButton::clicked, this, &PiiMaskingDialog::restoreDefaults);

    connect(rulesTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                loadRuleToEditor(current.isValid() ? current.row() : -1);
            });

    connect(rulesModel_, &QStandardItemModel::itemChanged, this, [this](QStandardItem *item) {
        if (syncing_ || !item || item->column() != kColEnabled)
            return;
        const int row = item->row();
        if (row < 0 || row >= config_.rules.size())
            return;
        const bool enabled = item->checkState() == Qt::Checked;
        config_.rules[row].enabled = enabled;
        {
            const QSignalBlocker blocker(rulesModel_);
            item->setText(enabled ? QStringLiteral("已启用") : QStringLiteral("已停用"));
        }
        if (row == currentRow_) {
            const QSignalBlocker blocker(ruleEnabledCheck_);
            ruleEnabledCheck_->setChecked(enabled);
        }
        updateLivePreview();
    });

    connect(ruleNameEdit_, &QLineEdit::textChanged, this, &PiiMaskingDialog::applyEditorToRule);
    connect(ruleKindSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            &PiiMaskingDialog::applyEditorToRule);
    connect(columnPatternEdit_, &QLineEdit::textChanged, this, &PiiMaskingDialog::applyEditorToRule);
    connect(valueRegexEdit_, &QLineEdit::textChanged, this, &PiiMaskingDialog::applyEditorToRule);
    connect(keepPrefixSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this,
            &PiiMaskingDialog::applyEditorToRule);
    connect(keepSuffixSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this,
            &PiiMaskingDialog::applyEditorToRule);
    connect(maskCharEdit_, &QLineEdit::textChanged, this, &PiiMaskingDialog::applyEditorToRule);
    connect(ruleEnabledCheck_, &QCheckBox::toggled, this, &PiiMaskingDialog::applyEditorToRule);

    connect(previewColumnEdit_, &QLineEdit::textChanged, this, &PiiMaskingDialog::updateLivePreview);
    connect(previewValueEdit_, &QLineEdit::textChanged, this, &PiiMaskingDialog::updateLivePreview);

    connect(cancelButton_, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveButton_, &QPushButton::clicked, this, &QDialog::accept);

    rebuildTable();
    selectRow(config_.rules.isEmpty() ? -1 : 0);
    updateControlStates();
    updateLivePreview();
}

PiiMaskingConfig PiiMaskingDialog::config() const {
    return config_;
}

void PiiMaskingDialog::rebuildTable() {
    const QSignalBlocker blocker(rulesModel_);
    rulesModel_->setRowCount(config_.rules.size());
    for (int row = 0; row < config_.rules.size(); ++row)
        updateTableRow(row);
}

void PiiMaskingDialog::updateTableRow(int row) {
    if (row < 0 || row >= config_.rules.size())
        return;
    const QSignalBlocker blocker(rulesModel_);
    const PiiMaskRule &rule = config_.rules.at(row);

    auto ensureItem = [this, row](int col) -> QStandardItem * {
        QStandardItem *item = rulesModel_->item(row, col);
        if (!item) {
            item = new QStandardItem();
            rulesModel_->setItem(row, col, item);
        }
        return item;
    };

    QStandardItem *nameItem = ensureItem(kColName);
    nameItem->setText(rule.name.isEmpty() ? QStringLiteral("未命名规则") : rule.name);

    QStandardItem *kindItem = ensureItem(kColKind);
    kindItem->setText(piiRuleKindLabel(rule.kind));

    QStandardItem *patternItem = ensureItem(kColPattern);
    patternItem->setText(rule.columnNamePattern);
    patternItem->setToolTip(rule.columnNamePattern);

    QStandardItem *prefixItem = ensureItem(kColPrefix);
    prefixItem->setText(QString::number(rule.keepPrefix));
    prefixItem->setTextAlignment(Qt::AlignCenter);

    QStandardItem *suffixItem = ensureItem(kColSuffix);
    suffixItem->setText(QString::number(rule.keepSuffix));
    suffixItem->setTextAlignment(Qt::AlignCenter);

    QStandardItem *enabledItem = ensureItem(kColEnabled);
    enabledItem->setCheckable(true);
    enabledItem->setCheckState(rule.enabled ? Qt::Checked : Qt::Unchecked);
    enabledItem->setText(rule.enabled ? QStringLiteral("已启用") : QStringLiteral("已停用"));
}

void PiiMaskingDialog::selectRow(int row) {
    if (row < 0 || row >= config_.rules.size()) {
        rulesTable_->clearSelection();
        loadRuleToEditor(-1);
        return;
    }
    const QModelIndex idx = rulesModel_->index(row, kColName);
    rulesTable_->setCurrentIndex(idx);
    rulesTable_->selectRow(row);
    loadRuleToEditor(row);
}

void PiiMaskingDialog::loadRuleToEditor(int row) {
    currentRow_ = (row >= 0 && row < config_.rules.size()) ? row : -1;
    syncing_ = true;

    const bool hasRow = currentRow_ >= 0;
    if (hasRow) {
        const PiiMaskRule &rule = config_.rules.at(currentRow_);
        ruleNameEdit_->setText(rule.name);
        const int kindIdx = ruleKindSelect_->findData(piiRuleKindKey(rule.kind));
        ruleKindSelect_->setCurrentIndex(kindIdx >= 0 ? kindIdx : 0);
        columnPatternEdit_->setText(rule.columnNamePattern);
        valueRegexEdit_->setText(rule.valueRegex);
        keepPrefixSpin_->setValue(rule.keepPrefix);
        keepSuffixSpin_->setValue(rule.keepSuffix);
        maskCharEdit_->setText(QString(rule.maskChar.isNull() ? QLatin1Char('*') : rule.maskChar));
        ruleEnabledCheck_->setChecked(rule.enabled);
    } else {
        ruleNameEdit_->clear();
        ruleKindSelect_->setCurrentIndex(0);
        columnPatternEdit_->clear();
        valueRegexEdit_->clear();
        keepPrefixSpin_->setValue(3);
        keepSuffixSpin_->setValue(4);
        maskCharEdit_->setText(QStringLiteral("*"));
        ruleEnabledCheck_->setChecked(false);
    }

    syncing_ = false;
    updateControlStates();
}

void PiiMaskingDialog::applyEditorToRule() {
    if (syncing_ || currentRow_ < 0 || currentRow_ >= config_.rules.size())
        return;

    PiiMaskRule &rule = config_.rules[currentRow_];
    rule.name = ruleNameEdit_->text().trimmed();
    rule.kind = piiRuleKindFromKey(ruleKindSelect_->currentData().toString());
    rule.columnNamePattern = columnPatternEdit_->text();
    rule.valueRegex = valueRegexEdit_->text();
    rule.keepPrefix = keepPrefixSpin_->value();
    rule.keepSuffix = keepSuffixSpin_->value();
    const QString maskStr = maskCharEdit_->text();
    rule.maskChar = maskStr.isEmpty() ? QLatin1Char('*') : maskStr.at(0);
    rule.enabled = ruleEnabledCheck_->isChecked();

    syncing_ = true;
    updateTableRow(currentRow_);
    syncing_ = false;

    updateControlStates();
    updateLivePreview();
}

void PiiMaskingDialog::addRule() {
    PiiMaskRule rule;
    rule.id = QStringLiteral("custom-") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    rule.name = QStringLiteral("自定义规则");
    rule.kind = PiiRuleKind::CustomRegex;
    rule.columnNamePattern = QStringLiteral("custom_secret");
    rule.valueRegex = QString();
    rule.keepPrefix = 2;
    rule.keepSuffix = 2;
    rule.maskChar = QLatin1Char('*');
    rule.enabled = true;

    config_.rules.push_back(rule);
    rebuildTable();
    selectRow(config_.rules.size() - 1);
    updateLivePreview();
    ruleNameEdit_->setFocus();
    ruleNameEdit_->selectAll();
}

void PiiMaskingDialog::removeSelectedRule() {
    if (currentRow_ < 0 || currentRow_ >= config_.rules.size())
        return;
    const int removed = currentRow_;
    config_.rules.removeAt(removed);
    rebuildTable();
    const int nextRow = config_.rules.isEmpty() ? -1 : qMin(removed, config_.rules.size() - 1);
    selectRow(nextRow);
    updateLivePreview();
}

void PiiMaskingDialog::restoreDefaults() {
    config_ = defaultPiiMaskingConfig();
    {
        const QSignalBlocker blocker(masterEnabledCheck_);
        masterEnabledCheck_->setChecked(config_.enabled);
    }
    masterBadge_->setText(config_.enabled ? QStringLiteral("已开启") : QStringLiteral("已关闭"));
    applyBadgeStyle(masterBadge_, config_.enabled ? QStringLiteral("success") : QStringLiteral("warning"));
    rebuildTable();
    selectRow(config_.rules.isEmpty() ? -1 : 0);
    updateControlStates();
    updateLivePreview();
}

void PiiMaskingDialog::updateControlStates() {
    const bool hasRow = currentRow_ >= 0 && currentRow_ < config_.rules.size();
    removeButton_->setEnabled(hasRow);
    editorCard_->setEnabled(hasRow);

    QString regexError;
    if (hasRow) {
        const PiiMaskRule &rule = config_.rules.at(currentRow_);
        const QString colPattern = rule.columnNamePattern.trimmed();
        const QString valPattern = rule.valueRegex.trimmed();
        if (!colPattern.isEmpty()) {
            const QRegularExpression colRe(colPattern, QRegularExpression::CaseInsensitiveOption);
            if (!colRe.isValid())
                regexError = quesail::trText(QStringLiteral("列名正则无效：%1")).arg(colRe.errorString());
        }
        if (regexError.isEmpty() && !valPattern.isEmpty()) {
            const QRegularExpression valRe(valPattern);
            if (!valRe.isValid())
                regexError = quesail::trText(QStringLiteral("值正则无效：%1")).arg(valRe.errorString());
        }
    }
    regexStatusLabel_->setText(regexError);
}

void PiiMaskingDialog::updateLivePreview() {
    const QString col = previewColumnEdit_->text().trimmed();
    const QString sample = previewValueEdit_->text();

    if (!config_.enabled) {
        previewBadge_->setText(sample.isEmpty() ? QStringLiteral("（空值）") : sample);
        applyBadgeStyle(previewBadge_, QStringLiteral("warning"));
        previewStatusLabel_->setText(QStringLiteral("总开关已关闭，结果将原样显示"));
        return;
    }

    bool masked = false;
    const QVariant result = maskCellValue(col, sample, config_, &masked);
    const QString display = result.isNull() ? QStringLiteral("NULL") : result.toString();
    previewBadge_->setText(display.isEmpty() ? QStringLiteral("（空值）") : display);
    applyBadgeStyle(previewBadge_, masked ? QStringLiteral("success") : QStringLiteral("neutral"));
    previewStatusLabel_->setText(masked ? QStringLiteral("已命中脱敏规则") : QStringLiteral("未命中任何启用规则"));
}
