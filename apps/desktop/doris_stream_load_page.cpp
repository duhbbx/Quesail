// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_stream_load_page.hpp"

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QComboBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>

namespace quesail::ui {

DorisStreamLoadPage::DorisStreamLoadPage(
    const ConnectionProfile &profile,
    std::function<void(const DorisStreamLoadRequest &)> onPreviewCurl,
    std::function<void(const DorisStreamLoadRequest &)> onExecute,
    QWidget *parent)
    : QWidget(parent),
      profile_(profile),
      onPreviewCurl_(std::move(onPreviewCurl)),
      onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("dorisStreamLoadPage"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);

    auto *card = new QFrame(this);
    styleCardPanel(card);
    auto *cardLayout = new QVBoxLayout(card);
    cardLayout->setContentsMargins(14, 12, 14, 12);
    cardLayout->setSpacing(10);

    auto *title = new QLabel(trText(QStringLiteral("HTTP Stream Load 极速导入")), card);
    applyRelativeFont(title, 1, true);
    cardLayout->addWidget(title);

    auto *hint = new QLabel(
        trText(QStringLiteral("直连 Doris FE HTTP 接口（默认 8030），自动处理 307 重定向至 BE；预览命令会自动隐藏密码。")),
        card);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    cardLayout->addWidget(hint);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(8);

    auto *portRow = new QHBoxLayout;
    portRow->setContentsMargins(0, 0, 0, 0);
    portRow->setSpacing(10);
    portSpin_ = new NumberInput(card);
    portSpin_->setObjectName(QStringLiteral("dorisStreamLoadPort"));
    portSpin_->setRange(1, 65535);
    portSpin_->setValue(8030);
    httpsCheck_ = new CheckBox(trText(QStringLiteral("使用 HTTPS")), card);
    httpsCheck_->setObjectName(QStringLiteral("dorisStreamLoadHttps"));
    portRow->addWidget(portSpin_);
    portRow->addWidget(httpsCheck_);
    portRow->addStretch(1);
    form->addRow(trText(QStringLiteral("HTTP 端口")), portRow);

    dbInput_ = new TextInput(card);
    dbInput_->setObjectName(QStringLiteral("dorisStreamLoadDb"));
    dbInput_->setText(profile_.database);
    form->addRow(trText(QStringLiteral("目标数据库")), dbInput_);

    tableInput_ = new TextInput(card);
    tableInput_->setObjectName(QStringLiteral("dorisStreamLoadTable"));
    form->addRow(trText(QStringLiteral("目标表")), tableInput_);

    auto *fileRow = new QHBoxLayout;
    fileRow->setContentsMargins(0, 0, 0, 0);
    fileRow->setSpacing(8);
    fileInput_ = new TextInput(card);
    fileInput_->setObjectName(QStringLiteral("dorisStreamLoadFile"));
    browseBtn_ = new PushButton(trText(QStringLiteral("选择文件")), card);
    browseBtn_->setObjectName(QStringLiteral("dorisStreamLoadBrowseBtn"));
    fileRow->addWidget(fileInput_, 1);
    fileRow->addWidget(browseBtn_);
    form->addRow(trText(QStringLiteral("导入文件")), fileRow);

    formatSelect_ = new Select(card);
    formatSelect_->setObjectName(QStringLiteral("dorisStreamLoadFormat"));
    formatSelect_->addItem(QStringLiteral("CSV"), int(DorisStreamLoadFormat::Csv));
    formatSelect_->addItem(trText(QStringLiteral("JSON 数组")), int(DorisStreamLoadFormat::Json));
    formatSelect_->addItem(QStringLiteral("JSON Lines"), int(DorisStreamLoadFormat::JsonLines));
    form->addRow(trText(QStringLiteral("数据格式")), formatSelect_);

    separatorInput_ = new TextInput(card);
    separatorInput_->setObjectName(QStringLiteral("dorisStreamLoadSeparator"));
    separatorInput_->setText(QStringLiteral(","));
    form->addRow(trText(QStringLiteral("列分隔符")), separatorInput_);

    lineDelimInput_ = new TextInput(card);
    lineDelimInput_->setObjectName(QStringLiteral("dorisStreamLoadLineDelimiter"));
    lineDelimInput_->setText(QStringLiteral("\\n"));
    form->addRow(trText(QStringLiteral("行分隔符")), lineDelimInput_);

    labelInput_ = new TextInput(card);
    labelInput_->setObjectName(QStringLiteral("dorisStreamLoadLabel"));
    labelInput_->setPlaceholderText(trText(QStringLiteral("留空则由 Doris 自动生成")));
    form->addRow(trText(QStringLiteral("导入 Label")), labelInput_);

    columnsInput_ = new TextInput(card);
    columnsInput_->setObjectName(QStringLiteral("dorisStreamLoadColumns"));
    columnsInput_->setPlaceholderText(trText(QStringLiteral("可选，例如 id, name, amount")));
    form->addRow(trText(QStringLiteral("列映射")), columnsInput_);

    auto *optRow = new QHBoxLayout;
    optRow->setContentsMargins(0, 0, 0, 0);
    optRow->setSpacing(12);
    strictCheck_ = new CheckBox(trText(QStringLiteral("严格模式")), card);
    strictCheck_->setObjectName(QStringLiteral("dorisStreamLoadStrict"));
    maxFilterSpin_ = new DecimalInput(card);
    maxFilterSpin_->setObjectName(QStringLiteral("dorisStreamLoadMaxFilter"));
    maxFilterSpin_->setRange(0.0, 1.0);
    maxFilterSpin_->setSingleStep(0.05);
    maxFilterSpin_->setDecimals(2);
    timeoutSpin_ = new NumberInput(card);
    timeoutSpin_->setObjectName(QStringLiteral("dorisStreamLoadTimeout"));
    timeoutSpin_->setRange(10, 3600);
    timeoutSpin_->setValue(300);
    timeoutSpin_->setSuffix(QStringLiteral(" s"));
    optRow->addWidget(strictCheck_);
    optRow->addWidget(new QLabel(trText(QStringLiteral("最大容错率")), card));
    optRow->addWidget(maxFilterSpin_);
    optRow->addWidget(new QLabel(trText(QStringLiteral("超时")), card));
    optRow->addWidget(timeoutSpin_);
    optRow->addStretch(1);
    form->addRow(trText(QStringLiteral("导入选项")), optRow);

    cardLayout->addLayout(form);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch(1);
    previewBtn_ = new PushButton(trText(QStringLiteral("预览 curl 命令")), card);
    previewBtn_->setObjectName(QStringLiteral("dorisStreamLoadPreviewBtn"));
    previewBtn_->setIcon(quickActionIcon(QuickActionIcon::Copy, false));
    executeBtn_ = new PushButton(trText(QStringLiteral("执行 Stream Load")), card);
    executeBtn_->setObjectName(QStringLiteral("dorisStreamLoadExecuteBtn"));
    executeBtn_->setIcon(quickActionIcon(QuickActionIcon::Run, false));
    btnRow->addWidget(previewBtn_);
    btnRow->addWidget(executeBtn_);
    cardLayout->addLayout(btnRow);

    root->addWidget(card);
    root->addStretch(1);

    auto syncFormat = [this] {
        const bool isCsv = formatSelect_->currentData().toInt() == int(DorisStreamLoadFormat::Csv);
        separatorInput_->setEnabled(isCsv);
        lineDelimInput_->setEnabled(isCsv);
    };
    connect(formatSelect_, qOverload<int>(&QComboBox::currentIndexChanged), this, syncFormat);
    syncFormat();

    connect(browseBtn_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, trText(QStringLiteral("选择 Stream Load 导入文件")), {},
            trText(QStringLiteral("数据文件 (*.csv *.tsv *.txt *.json *.jsonl);;所有文件 (*)")));
        if (!path.isEmpty())
            fileInput_->setText(path);
    });
    connect(previewBtn_, &QPushButton::clicked, this, [this] {
        if (onPreviewCurl_)
            onPreviewCurl_(buildRequest());
    });
    connect(executeBtn_, &QPushButton::clicked, this, [this] {
        if (onExecute_)
            onExecute_(buildRequest());
    });
}

DorisStreamLoadRequest DorisStreamLoadPage::buildRequest() const {
    DorisStreamLoadRequest req;
    req.host = profile_.host.trimmed();
    req.httpPort = portSpin_->value();
    req.useHttps = httpsCheck_->isChecked();
    req.database = dbInput_->text().trimmed();
    req.table = tableInput_->text().trimmed();
    req.filePath = fileInput_->text().trimmed();
    req.format = static_cast<DorisStreamLoadFormat>(formatSelect_->currentData().toInt());
    req.columnSeparator = separatorInput_->text();
    req.lineDelimiter = lineDelimInput_->text();
    req.label = labelInput_->text().trimmed();
    req.columnsMapping = columnsInput_->text().trimmed();
    req.strictMode = strictCheck_->isChecked();
    req.maxFilterRatio = maxFilterSpin_->value();
    req.timeoutSeconds = timeoutSpin_->value();
    return req;
}

void DorisStreamLoadPage::setTarget(const QString &dbName, const QString &tableName, const QString &filePath) {
    dbInput_->setText(dbName);
    tableInput_->setText(tableName);
    if (!filePath.isEmpty())
        fileInput_->setText(filePath);
}

void DorisStreamLoadPage::setBusy(bool busy) {
    previewBtn_->setEnabled(!busy);
    executeBtn_->setEnabled(!busy);
    browseBtn_->setEnabled(!busy);
}

} // namespace quesail::ui
