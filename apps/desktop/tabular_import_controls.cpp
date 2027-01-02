// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tabular_import_controls.hpp"

#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QVBoxLayout>

using namespace quesail;
using namespace quesail::ui;

TabularSourceOptionsBar::TabularSourceOptionsBar(bool showWriteMode, QWidget *parent)
    : QWidget(parent), showWriteMode_(showWriteMode) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto *row1 = new QHBoxLayout;
    row1->setSpacing(8);
    row1->addWidget(new QLabel(quesail::trText(QStringLiteral("编码")), this));
    encodingSelect_ = new Select(this);
    encodingSelect_->setObjectName(QStringLiteral("tabularEncodingSelect"));
    const QStringList encs = supportedImportEncodings();
    for (int i = 0; i < int(encs.size()); ++i) {
        const QString e = encs.at(i);
        encodingSelect_->addItem(e == QLatin1String("auto") ? quesail::trText(QStringLiteral("自动探测")) : e, e);
    }
    row1->addWidget(encodingSelect_);

    row1->addWidget(new QLabel(quesail::trText(QStringLiteral("表头行")), this));
    headerRowSpin_ = new NumberInput(this);
    headerRowSpin_->setObjectName(QStringLiteral("tabularHeaderRowSpin"));
    headerRowSpin_->setRange(0, 100);
    headerRowSpin_->setValue(1);
    headerRowSpin_->setToolTip(quesail::trText(QStringLiteral("0 表示无表头，按 col_1, col_2 命名")));
    row1->addWidget(headerRowSpin_);

    row1->addWidget(new QLabel(quesail::trText(QStringLiteral("数据起始行")), this));
    dataStartSpin_ = new NumberInput(this);
    dataStartSpin_->setObjectName(QStringLiteral("tabularDataStartSpin"));
    dataStartSpin_->setRange(1, 200);
    dataStartSpin_->setValue(2);
    row1->addWidget(dataStartSpin_);

    if (showWriteMode_) {
        row1->addWidget(new QLabel(quesail::trText(QStringLiteral("写入方式")), this));
        writeModeSelect_ = new Select(this);
        writeModeSelect_->setObjectName(QStringLiteral("tabularWriteModeSelect"));
        writeModeSelect_->addItem(quesail::trText(QStringLiteral("追加写入")), int(TabularWriteMode::Append));
        writeModeSelect_->addItem(quesail::trText(QStringLiteral("清空后写入")), int(TabularWriteMode::TruncateAndLoad));
        row1->addWidget(writeModeSelect_);
    }

    fastPathCheck_ = new CheckBox(quesail::trText(QStringLiteral("优先极速导入")), this);
    fastPathCheck_->setObjectName(QStringLiteral("tabularFastPathCheck"));
    fastPathCheck_->setChecked(true);
    row1->addWidget(fastPathCheck_);
    row1->addStretch(1);
    root->addLayout(row1);

    jsonRow_ = new QWidget(this);
    jsonRow_->setObjectName(QStringLiteral("tabularJsonOptionsRow"));
    auto *jsonLayout = new QHBoxLayout(jsonRow_);
    jsonLayout->setContentsMargins(0, 0, 0, 0);
    jsonLayout->setSpacing(8);
    jsonLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("JSON 根路径")), jsonRow_));
    jsonRootEdit_ = new TextInput(jsonRow_);
    jsonRootEdit_->setObjectName(QStringLiteral("tabularJsonRootEdit"));
    jsonRootEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选，例如 $.data.items")));
    jsonLayout->addWidget(jsonRootEdit_, 1);

    jsonLayout->addWidget(new QLabel(quesail::trText(QStringLiteral("嵌套对象处理")), jsonRow_));
    jsonNestingSelect_ = new Select(jsonRow_);
    jsonNestingSelect_->setObjectName(QStringLiteral("tabularJsonNestingSelect"));
    jsonNestingSelect_->addItem(quesail::trText(QStringLiteral("扁平化 (a_b)")),
                                int(TabularJsonNestingMode::FlattenUnderscore));
    jsonNestingSelect_->addItem(quesail::trText(QStringLiteral("点号扁平化 (a.b)")),
                                int(TabularJsonNestingMode::FlattenDot));
    jsonNestingSelect_->addItem(quesail::trText(QStringLiteral("保留 JSON 字符串")),
                                int(TabularJsonNestingMode::KeepJsonString));
    jsonLayout->addWidget(jsonNestingSelect_);
    root->addWidget(jsonRow_);
    jsonRow_->setVisible(false);

    connect(encodingSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &TabularSourceOptionsBar::optionsChanged);
    connect(headerRowSpin_, qOverload<int>(&QSpinBox::valueChanged), this, &TabularSourceOptionsBar::optionsChanged);
    connect(dataStartSpin_, qOverload<int>(&QSpinBox::valueChanged), this, &TabularSourceOptionsBar::optionsChanged);
    connect(jsonRootEdit_, &QLineEdit::textChanged, this, &TabularSourceOptionsBar::optionsChanged);
    connect(jsonNestingSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &TabularSourceOptionsBar::optionsChanged);
    if (writeModeSelect_)
        connect(writeModeSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, &TabularSourceOptionsBar::optionsChanged);
    connect(fastPathCheck_, &QCheckBox::toggled, this, &TabularSourceOptionsBar::optionsChanged);
}

void TabularSourceOptionsBar::setFormatHint(TabularSourceFormat format) {
    const bool isJson = (format == TabularSourceFormat::JsonArray || format == TabularSourceFormat::JsonLines);
    jsonRow_->setVisible(isJson);
    headerRowSpin_->setEnabled(!isJson);
    dataStartSpin_->setEnabled(!isJson);
    encodingSelect_->setEnabled(format != TabularSourceFormat::Xlsx);
}

void TabularSourceOptionsBar::applyOptions(const TabularSourceOptions &options) {
    const int encIdx = encodingSelect_->findData(options.encoding);
    if (encIdx >= 0) encodingSelect_->setCurrentIndex(encIdx);
    headerRowSpin_->setValue(options.headerRow);
    dataStartSpin_->setValue(options.dataStartRow);
    jsonRootEdit_->setText(options.jsonRootPath);
    const int nestIdx = jsonNestingSelect_->findData(int(options.jsonNesting));
    if (nestIdx >= 0) jsonNestingSelect_->setCurrentIndex(nestIdx);
}

TabularSourceOptions TabularSourceOptionsBar::currentOptions(TabularSourceFormat formatHint, int sheetIndex) const {
    TabularSourceOptions opts;
    opts.format = formatHint;
    opts.encoding = encodingSelect_->currentData().toString();
    opts.headerRow = headerRowSpin_->value();
    opts.dataStartRow = dataStartSpin_->value();
    opts.sheetIndex = sheetIndex;
    opts.jsonRootPath = jsonRootEdit_->text().trimmed();
    opts.jsonNesting = static_cast<TabularJsonNestingMode>(jsonNestingSelect_->currentData().toInt());
    return opts;
}

TabularWriteMode TabularSourceOptionsBar::writeMode() const {
    if (!writeModeSelect_)
        return TabularWriteMode::Append;
    return static_cast<TabularWriteMode>(writeModeSelect_->currentData().toInt());
}

void TabularSourceOptionsBar::setWriteMode(TabularWriteMode mode) {
    if (!writeModeSelect_)
        return;
    const int idx = writeModeSelect_->findData(int(mode));
    if (idx >= 0) writeModeSelect_->setCurrentIndex(idx);
}

bool TabularSourceOptionsBar::preferBulkFastPath() const {
    return fastPathCheck_ ? fastPathCheck_->isChecked() : true;
}

void TabularSourceOptionsBar::setPreferBulkFastPath(bool enabled) {
    if (fastPathCheck_)
        fastPathCheck_->setChecked(enabled);
}

TabularColumnTransformDialog::TabularColumnTransformDialog(const QString &columnName,
                                                           const TabularColumnTransform &initial,
                                                           QWidget *parent)
    : Dialog(parent) {
    setObjectName(QStringLiteral("tabularColumnTransformDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("列清洗转换：%1")).arg(columnName));
    resize(460, 320);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setSpacing(8);

    trimCheck_ = new CheckBox(quesail::trText(QStringLiteral("去除首尾空格 (Trim)")), this);
    trimCheck_->setChecked(initial.trimWhitespace);
    form->addRow(QString{}, trimCheck_);

    emptyAsNullCheck_ = new CheckBox(quesail::trText(QStringLiteral("空字符串转为 NULL")), this);
    emptyAsNullCheck_->setChecked(initial.emptyAsNull);
    form->addRow(QString{}, emptyAsNullCheck_);

    nullTokensEdit_ = new TextInput(this);
    nullTokensEdit_->setPlaceholderText(quesail::trText(QStringLiteral("逗号分隔，例如 NULL, \\N, N/A")));
    nullTokensEdit_->setText(initial.nullTokens.join(QStringLiteral(", ")));
    form->addRow(quesail::trText(QStringLiteral("自定义 NULL 标记")), nullTokensEdit_);

    commaDecimalCheck_ = new CheckBox(quesail::trText(QStringLiteral("欧式逗号小数 (12,34 → 12.34)")), this);
    commaDecimalCheck_->setChecked(initial.commaDecimal);
    form->addRow(QString{}, commaDecimalCheck_);

    dateFormatSelect_ = new Select(this);
    dateFormatSelect_->setEditable(true);
    const QStringList fmts = supportedDateInputFormats();
    for (int i = 0; i < int(fmts.size()); ++i)
        dateFormatSelect_->addItem(fmts.at(i).isEmpty() ? quesail::trText(QStringLiteral("保持原样")) : fmts.at(i), fmts.at(i));
    dateFormatSelect_->setCurrentText(initial.dateInputFormat);
    form->addRow(quesail::trText(QStringLiteral("日期解析格式")), dateFormatSelect_);

    defaultValueEdit_ = new TextInput(this);
    defaultValueEdit_->setPlaceholderText(quesail::trText(QStringLiteral("为空时填入默认值，或作为常量写入")));
    defaultValueEdit_->setText(initial.defaultValue);
    form->addRow(quesail::trText(QStringLiteral("默认值 / 常量")), defaultValueEdit_);

    constantCheck_ = new CheckBox(quesail::trText(QStringLiteral("忽略源列，始终写入上方常量")), this);
    constantCheck_->setChecked(initial.useConstant);
    form->addRow(QString{}, constantCheck_);
    root->addLayout(form);
    root->addStretch(1);

    auto *btns = new QHBoxLayout;
    btns->addStretch(1);
    auto *cancelBtn = new Button(quesail::trText(QStringLiteral("取消")), QStringLiteral("transformCancelBtn"), this);
    auto *okBtn = new Button(quesail::trText(QStringLiteral("确定")), QStringLiteral("transformOkBtn"), this);
    okBtn->setProperty("primary", true);
    btns->addWidget(cancelBtn);
    btns->addWidget(okBtn);
    root->addLayout(btns);

    connect(cancelBtn, &QToolButton::clicked, this, &QDialog::reject);
    connect(okBtn, &QToolButton::clicked, this, &QDialog::accept);
    applyTheme(this);
}

TabularColumnTransform TabularColumnTransformDialog::resultTransform() const {
    TabularColumnTransform t;
    t.trimWhitespace = trimCheck_->isChecked();
    t.emptyAsNull = emptyAsNullCheck_->isChecked();
    const QStringList rawTokens = nullTokensEdit_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(rawTokens.size()); ++i) {
        const QString s = rawTokens.at(i).trimmed();
        if (!s.isEmpty()) t.nullTokens.append(s);
    }
    t.commaDecimal = commaDecimalCheck_->isChecked();
    const QString rawFmt = dateFormatSelect_->currentText().trimmed();
    t.dateInputFormat = (rawFmt == quesail::trText(QStringLiteral("保持原样"))) ? QString{} : rawFmt;
    t.defaultValue = defaultValueEdit_->text();
    t.useConstant = constantCheck_->isChecked();
    return t;
}

namespace quesail::ui {

bool saveTabularImportTemplateFile(QWidget *parent, const TabularImportTemplate &tpl) {
    const QString path = QFileDialog::getSaveFileName(
        parent,
        quesail::trText(QStringLiteral("保存导入模板")),
        tpl.name.isEmpty() ? QStringLiteral("import_template.json") : (tpl.name + QStringLiteral(".json")),
        quesail::trText(QStringLiteral("JSON 模板 (*.json);;所有文件 (*)")));
    if (path.isEmpty())
        return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        MessageDialog::warning(parent, quesail::trText(QStringLiteral("保存失败")), file.errorString());
        return false;
    }
    file.write(QJsonDocument(tpl.toJson()).toJson(QJsonDocument::Indented));
    return true;
}

bool loadTabularImportTemplateFile(QWidget *parent, TabularImportTemplate *outTpl) {
    if (!outTpl)
        return false;
    const QString path = QFileDialog::getOpenFileName(
        parent,
        quesail::trText(QStringLiteral("加载导入模板")),
        QString{},
        quesail::trText(QStringLiteral("JSON 模板 (*.json);;所有文件 (*)")));
    if (path.isEmpty())
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        MessageDialog::warning(parent, quesail::trText(QStringLiteral("加载失败")), file.errorString());
        return false;
    }
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        MessageDialog::warning(parent, quesail::trText(QStringLiteral("模板格式无效")), err.errorString());
        return false;
    }
    QString parseErr;
    const TabularImportTemplate loaded = TabularImportTemplate::fromJson(doc.object(), &parseErr);
    if (!parseErr.isEmpty()) {
        MessageDialog::warning(parent, quesail::trText(QStringLiteral("模板版本不支持")), parseErr);
        return false;
    }
    *outTpl = loaded;
    return true;
}

QString chooseRejectedRowsCsvPath(QWidget *parent, const QString &defaultBaseName) {
    const QString suggested = defaultBaseName.trimmed().isEmpty()
                                  ? QStringLiteral("rejected_rows.csv")
                                  : (defaultBaseName.trimmed() + QStringLiteral("_rejected.csv"));
    return QFileDialog::getSaveFileName(
        parent,
        quesail::trText(QStringLiteral("导出失败行 CSV")),
        suggested,
        quesail::trText(QStringLiteral("CSV 文件 (*.csv);;所有文件 (*)")));
}

} // namespace quesail::ui
