// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_filter_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSet>
#include <QVBoxLayout>

namespace {

constexpr int kMaxPreviewItems = 200;

QStringList mergeUniqueLines(const QStringList &existing, const QStringList &added) {
    QStringList out = existing;
    QSet<QString> seen;
    for (const QString &s : existing)
        seen.insert(s);
    for (const QString &s : added) {
        if (!s.isEmpty() && !seen.contains(s)) {
            seen.insert(s);
            out.append(s);
        }
    }
    return out;
}

void setLabelForeground(QLabel *label, const QColor &color) {
    if (!label)
        return;
    QPalette pal = label->palette();
    pal.setColor(QPalette::WindowText, color);
    label->setPalette(pal);
}

} // namespace

ObjectFilterDialog::ObjectFilterDialog(quesail::DatabaseKind driver,
                                       const QString &scopeTitle,
                                       const QString &folderKind,
                                       const quesail::CatalogObjectFilter &initialFilter,
                                       const QStringList &candidateNames,
                                       bool allowConnectionDefaultToggle,
                                       bool initialConnectionDefault,
                                       QWidget *parent)
    : QDialog(parent),
      driver_(driver),
      folderKind_(folderKind),
      candidateNames_(candidateNames),
      allowConnectionDefaultToggle_(allowConnectionDefaultToggle) {
    setObjectName(QStringLiteral("objectFilterDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("对象过滤器 - %1")).arg(scopeTitle));
    resize(680, 620);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    // Header scope banner
    auto *header = new QLabel(
        quesail::trText(QStringLiteral("作用域：%1（%2）"))
            .arg(scopeTitle, quesail::catalogFilterFolderDisplayName(folderKind)));
    header->setObjectName(QStringLiteral("objectFilterScopeLabel"));
    QFont headerFont = header->font();
    headerFont.setBold(true);
    header->setFont(headerFont);
    root->addWidget(header);

    auto *hint = new QLabel(
        quesail::trText(QStringLiteral("仅影响导航树展示与拉取，不阻断 SQL 查询与表名引用。包含规则留空表示默认包含全部对象。")));
    hint->setWordWrap(true);
    setLabelForeground(hint, QColor(quesail::activeThemeSpec().colors.textSecondary));
    root->addWidget(hint);

    // Options row
    auto *optionsRow = new QHBoxLayout;
    optionsRow->setSpacing(14);
    enabledCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用过滤器")), this);
    enabledCheck_->setObjectName(QStringLiteral("objectFilterEnabledCheck"));
    enabledCheck_->setChecked(initialFilter.enabled);
    optionsRow->addWidget(enabledCheck_);

    auto *modeLabel = new QLabel(quesail::trText(QStringLiteral("匹配模式")), this);
    optionsRow->addWidget(modeLabel);
    modeCombo_ = new quesail::ui::Select(this);
    modeCombo_->setObjectName(QStringLiteral("objectFilterModeCombo"));
    modeCombo_->addItem(quesail::trText(QStringLiteral("通配符（* / % / ? / _）")), false);
    modeCombo_->addItem(quesail::trText(QStringLiteral("正则表达式")), true);
    modeCombo_->setCurrentIndex(initialFilter.useRegex ? 1 : 0);
    optionsRow->addWidget(modeCombo_);

    caseSensitiveCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("区分大小写")), this);
    caseSensitiveCheck_->setObjectName(QStringLiteral("objectFilterCaseSensitiveCheck"));
    caseSensitiveCheck_->setChecked(initialFilter.caseSensitive);
    optionsRow->addWidget(caseSensitiveCheck_);
    optionsRow->addStretch();
    root->addLayout(optionsRow);

    if (allowConnectionDefaultToggle_) {
        auto *scopeRow = new QHBoxLayout;
        scopeRow->setSpacing(14);
        auto *scopeLbl = new QLabel(quesail::trText(QStringLiteral("应用范围")), this);
        scopeRow->addWidget(scopeLbl);
        folderScopeRadio_ = new QRadioButton(quesail::trText(QStringLiteral("仅当前目录")), this);
        folderScopeRadio_->setObjectName(QStringLiteral("objectFilterFolderScopeRadio"));
        connectionScopeRadio_ = new QRadioButton(quesail::trText(QStringLiteral("设为该连接默认规则")), this);
        connectionScopeRadio_->setObjectName(QStringLiteral("objectFilterConnectionScopeRadio"));
        auto *group = new QButtonGroup(this);
        group->addButton(folderScopeRadio_);
        group->addButton(connectionScopeRadio_);
        if (initialConnectionDefault)
            connectionScopeRadio_->setChecked(true);
        else
            folderScopeRadio_->setChecked(true);
        scopeRow->addWidget(folderScopeRadio_);
        scopeRow->addWidget(connectionScopeRadio_);
        scopeRow->addStretch();
        root->addLayout(scopeRow);
    }

    // Preset chips
    auto *presetRow = new QHBoxLayout;
    presetRow->setSpacing(6);
    auto *presetTitle = new QLabel(quesail::trText(QStringLiteral("常用预设")), this);
    presetRow->addWidget(presetTitle);
    const auto presets = quesail::builtinCatalogFilterPresets();
    for (int i = 0; i < int(presets.size()); ++i) {
        const auto preset = presets.at(i);
        auto *btn = new quesail::ui::PushButton(preset.label, this);
        btn->setObjectName(QStringLiteral("objectFilterPreset_%1").arg(preset.id));
        btn->setToolTip(preset.description);
        connect(btn, &QPushButton::clicked, this, [this, preset] { appendPreset(preset); });
        presetRow->addWidget(btn);
    }
    presetRow->addStretch();
    root->addLayout(presetRow);

    // Dual Include / Exclude editors
    auto *editorsRow = new QHBoxLayout;
    editorsRow->setSpacing(12);

    auto *incCol = new QVBoxLayout;
    incCol->setSpacing(4);
    auto *incLabel = new QLabel(quesail::trText(QStringLiteral("包含规则（Include，每行一条或逗号分隔）")), this);
    incCol->addWidget(incLabel);
    includeEdit_ = new QPlainTextEdit(this);
    includeEdit_->setObjectName(QStringLiteral("objectFilterIncludeEdit"));
    includeEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如：\nord_*\npay_*")));
    includeEdit_->setPlainText(initialFilter.includePatterns.join(QLatin1Char('\n')));
    includeEdit_->setMaximumHeight(120);
    incCol->addWidget(includeEdit_);
    editorsRow->addLayout(incCol, 1);

    auto *excCol = new QVBoxLayout;
    excCol->setSpacing(4);
    auto *excLabel = new QLabel(quesail::trText(QStringLiteral("排除规则（Exclude，每行一条或逗号分隔）")), this);
    excCol->addWidget(excLabel);
    excludeEdit_ = new QPlainTextEdit(this);
    excludeEdit_->setObjectName(QStringLiteral("objectFilterExcludeEdit"));
    excludeEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如：\ntmp_*\n*_bak")));
    excludeEdit_->setPlainText(initialFilter.excludePatterns.join(QLatin1Char('\n')));
    excludeEdit_->setMaximumHeight(120);
    excCol->addWidget(excludeEdit_);
    editorsRow->addLayout(excCol, 1);

    root->addLayout(editorsRow);

    // Error label & SQL pushdown badge
    errorLabel_ = new QLabel(this);
    errorLabel_->setObjectName(QStringLiteral("objectFilterErrorLabel"));
    errorLabel_->setWordWrap(true);
    root->addWidget(errorLabel_);

    auto *previewHeader = new QHBoxLayout;
    previewSummary_ = new QLabel(this);
    previewSummary_->setObjectName(QStringLiteral("objectFilterPreviewSummary"));
    QFont sumFont = previewSummary_->font();
    sumFont.setBold(true);
    previewSummary_->setFont(sumFont);
    previewHeader->addWidget(previewSummary_);
    previewHeader->addStretch();

    pushdownBadge_ = new QLabel(this);
    pushdownBadge_->setObjectName(QStringLiteral("objectFilterPushdownBadge"));
    pushdownBadge_->setFont(quesail::ui::adjustedFont(pushdownBadge_->font(), -1.0, 9.0));
    previewHeader->addWidget(pushdownBadge_);
    root->addLayout(previewHeader);

    previewList_ = new QListWidget(this);
    previewList_->setObjectName(QStringLiteral("objectFilterPreviewList"));
    previewList_->setSelectionMode(QAbstractItemView::NoSelection);
    previewList_->setMinimumHeight(140);
    root->addWidget(previewList_, 1);

    // Footer buttons
    auto *footer = new QHBoxLayout;
    auto *clearBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("清空规则")), this);
    clearBtn->setObjectName(QStringLiteral("objectFilterClearBtn"));
    connect(clearBtn, &QPushButton::clicked, this, &ObjectFilterDialog::clearRules);
    footer->addWidget(clearBtn);
    footer->addStretch();

    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    footer->addWidget(cancelBtn);

    applyButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("应用并刷新")), this);
    applyButton_->setObjectName(QStringLiteral("objectFilterApplyBtn"));
    applyButton_->setDefault(true);
    applyButton_->setProperty("primary", true);
    connect(applyButton_, &QPushButton::clicked, this, [this] {
        QString err;
        if (!quesail::validateCatalogObjectFilter(currentDraft(), &err)) {
            errorLabel_->setText(err);
            return;
        }
        accept();
    });
    footer->addWidget(applyButton_);
    root->addLayout(footer);

    connect(enabledCheck_, &QCheckBox::toggled, this, &ObjectFilterDialog::refreshPreview);
    connect(caseSensitiveCheck_, &QCheckBox::toggled, this, &ObjectFilterDialog::refreshPreview);
    connect(modeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &ObjectFilterDialog::refreshPreview);
    connect(includeEdit_, &QPlainTextEdit::textChanged, this, &ObjectFilterDialog::refreshPreview);
    connect(excludeEdit_, &QPlainTextEdit::textChanged, this, &ObjectFilterDialog::refreshPreview);

    applyThemeToStatusLabels();
    refreshPreview();
}

quesail::CatalogObjectFilter ObjectFilterDialog::currentDraft() const {
    quesail::CatalogObjectFilter f;
    f.enabled = enabledCheck_ ? enabledCheck_->isChecked() : true;
    f.caseSensitive = caseSensitiveCheck_ ? caseSensitiveCheck_->isChecked() : false;
    f.useRegex = modeCombo_ ? modeCombo_->currentData().toBool() : false;
    f.includePatterns = includeEdit_ ? quesail::parseFilterPatternLines(includeEdit_->toPlainText()) : QStringList{};
    f.excludePatterns = excludeEdit_ ? quesail::parseFilterPatternLines(excludeEdit_->toPlainText()) : QStringList{};
    return f;
}

quesail::CatalogObjectFilter ObjectFilterDialog::filter() const {
    return currentDraft();
}

bool ObjectFilterDialog::applyToConnectionDefault() const {
    return connectionScopeRadio_ && connectionScopeRadio_->isChecked();
}

void ObjectFilterDialog::applyPresetById(const QString &presetId) {
    const auto presets = quesail::builtinCatalogFilterPresets();
    for (int i = 0; i < int(presets.size()); ++i) {
        if (presets.at(i).id == presetId) {
            appendPreset(presets.at(i));
            return;
        }
    }
}

void ObjectFilterDialog::setIncludeText(const QString &text) {
    if (includeEdit_)
        includeEdit_->setPlainText(text);
}

void ObjectFilterDialog::setExcludeText(const QString &text) {
    if (excludeEdit_)
        excludeEdit_->setPlainText(text);
}

void ObjectFilterDialog::setUseRegex(bool useRegex) {
    if (modeCombo_)
        modeCombo_->setCurrentIndex(useRegex ? 1 : 0);
}

void ObjectFilterDialog::setCaseSensitive(bool caseSensitive) {
    if (caseSensitiveCheck_)
        caseSensitiveCheck_->setChecked(caseSensitive);
}

void ObjectFilterDialog::appendPreset(const quesail::CatalogFilterPreset &preset) {
    if (enabledCheck_)
        enabledCheck_->setChecked(true);
    if (preset.filter.useRegex && modeCombo_)
        modeCombo_->setCurrentIndex(1);
    if (!preset.filter.includePatterns.isEmpty() && includeEdit_) {
        const QStringList existing = quesail::parseFilterPatternLines(includeEdit_->toPlainText());
        includeEdit_->setPlainText(mergeUniqueLines(existing, preset.filter.includePatterns).join(QLatin1Char('\n')));
    }
    if (!preset.filter.excludePatterns.isEmpty() && excludeEdit_) {
        const QStringList existing = quesail::parseFilterPatternLines(excludeEdit_->toPlainText());
        excludeEdit_->setPlainText(mergeUniqueLines(existing, preset.filter.excludePatterns).join(QLatin1Char('\n')));
    }
    refreshPreview();
}

void ObjectFilterDialog::clearRules() {
    if (includeEdit_)
        includeEdit_->clear();
    if (excludeEdit_)
        excludeEdit_->clear();
    if (modeCombo_)
        modeCombo_->setCurrentIndex(0);
    if (caseSensitiveCheck_)
        caseSensitiveCheck_->setChecked(false);
    refreshPreview();
}

void ObjectFilterDialog::applyThemeToStatusLabels() {
    const auto &c = quesail::activeThemeSpec().colors;
    setLabelForeground(errorLabel_, QColor(c.danger));
}

void ObjectFilterDialog::refreshPreview() {
    const auto &c = quesail::activeThemeSpec().colors;
    const quesail::CatalogObjectFilter draft = currentDraft();
    QString err;
    const bool valid = quesail::validateCatalogObjectFilter(draft, &err);
    errorLabel_->setText(valid ? QString{} : err);
    errorLabel_->setVisible(!valid);
    if (applyButton_)
        applyButton_->setEnabled(valid);

    const bool canPushdown = valid && draft.isActive() &&
                             !quesail::buildCatalogSqlPushdownClause(driver_, QStringLiteral("name"), draft).isEmpty();
    if (!draft.isActive()) {
        pushdownBadge_->setText(quesail::trText(QStringLiteral("未生效（显示全部对象）")));
        setLabelForeground(pushdownBadge_, QColor(c.textMuted));
    } else if (canPushdown) {
        pushdownBadge_->setText(quesail::trText(QStringLiteral("已启用 SQL 服务端下推加速")));
        setLabelForeground(pushdownBadge_, QColor(c.success));
    } else {
        pushdownBadge_->setText(quesail::trText(QStringLiteral("客户端规则过滤模式")));
        setLabelForeground(pushdownBadge_, QColor(c.textSecondary));
    }

    previewShownCount_ = 0;
    previewHiddenCount_ = 0;
    previewList_->clear();

    if (candidateNames_.isEmpty()) {
        previewSummary_->setText(quesail::trText(QStringLiteral("当前目录尚未加载对象（应用后将自动重新拉取）")));
        return;
    }

    const QColor shownColor(c.textPrimary);
    const QColor hiddenColor(c.textMuted);
    int rendered = 0;
    for (int i = 0; i < int(candidateNames_.size()); ++i) {
        const QString &name = candidateNames_.at(i);
        const bool matched = !valid || quesail::matchesCatalogObjectFilter(name, draft);
        if (matched)
            ++previewShownCount_;
        else
            ++previewHiddenCount_;

        if (rendered < kMaxPreviewItems) {
            const QString tag = matched
                                    ? quesail::trText(QStringLiteral("[显示] %1")).arg(name)
                                    : quesail::trText(QStringLiteral("[隐藏] %1")).arg(name);
            auto *item = new QListWidgetItem(tag, previewList_);
            item->setForeground(matched ? shownColor : hiddenColor);
            ++rendered;
        }
    }

    if (int(candidateNames_.size()) > kMaxPreviewItems) {
        auto *more = new QListWidgetItem(
            quesail::trText(QStringLiteral("其余 %1 项未展开预览")).arg(int(candidateNames_.size()) - kMaxPreviewItems),
            previewList_);
        more->setForeground(hiddenColor);
    }

    previewSummary_->setText(
        quesail::trText(QStringLiteral("预览：显示 %1 项，隐藏 %2 项（共 %3 项）"))
            .arg(previewShownCount_)
            .arg(previewHiddenCount_)
            .arg(int(candidateNames_.size())));
}
