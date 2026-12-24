// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_export_dialog.hpp"

#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/relational_quick_ops.hpp"
#include "quesail/types.hpp"
#include "quesail/ui_theme.hpp"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QRegularExpression>
#include <QSettings>
#include <QVBoxLayout>

namespace quesail::ui {

namespace {
QString fileSuffixForFilter(const QString &filter) {
    static const QRegularExpression ext(QStringLiteral(R"(\*\.([a-zA-Z0-9.]+))"));
    return ext.match(filter).captured(1);
}

QString composeFileName(const QString &stem, const QString &suffix) {
    return suffix.isEmpty() ? stem : stem + QLatin1Char('.') + suffix;
}
} // namespace

ResultExportFormat ResultExportDialog::formatFromFilter(const QString &filter) {
    if (filter.startsWith(QLatin1String("Excel")))
        return ResultExportFormat::Xlsx;
    if (filter.startsWith(QLatin1String("Markdown")))
        return ResultExportFormat::Markdown;
    if (filter.startsWith(QLatin1String("HTML")))
        return ResultExportFormat::Html;
    if (filter.startsWith(QLatin1String("NDJSON")))
        return ResultExportFormat::Ndjson;
    if (filter.startsWith(QLatin1String("JSON")))
        return ResultExportFormat::Json;
    if (filter.startsWith(QLatin1String("SQL")))
        return ResultExportFormat::Sql;
    return ResultExportFormat::Csv;
}

QString ResultExportDialog::suffixFromFilter(const QString &filter) {
    return fileSuffixForFilter(filter);
}

ResultExportDialog::ResultExportDialog(const QueryResult &result,
                                       const ExportContext &context,
                                       const QString &purpose,
                                       DatabaseKind kind,
                                       const QString &defaultTableName,
                                       const QString &schema,
                                       const QString &filters,
                                       const QString &initialFilter,
                                       const ExportOptions &initialOptions,
                                       QWidget *parent)
    : Dialog(parent),
      context_(context),
      kind_(kind),
      schema_(schema),
      filters_(filters),
      stem_(exportStem(context, purpose)),
      initialOptions_(initialOptions) {
    setObjectName(QStringLiteral("resultExportDialog"));
    setWindowTitle(QStringLiteral("导出当前缓存结果"));
    resize(540, 420);
    setMinimumWidth(480);

    for (const QString &cmt : initialOptions_.columnComments) {
        if (!cmt.trimmed().isEmpty()) {
            hasAnyComments_ = true;
            break;
        }
    }

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    // Header summary
    auto *summaryCard = new QFrame(this);
    summaryCard->setObjectName(QStringLiteral("resultExportSummary"));
    styleCardPanel(summaryCard);
    auto *summaryLayout = new QVBoxLayout(summaryCard);
    summaryLayout->setContentsMargins(12, 10, 12, 10);
    summaryLayout->setSpacing(4);

    QStringList scopeParts;
    if (!context_.connection.trimmed().isEmpty())
        scopeParts << context_.connection.trimmed();
    if (!context_.database.trimmed().isEmpty())
        scopeParts << context_.database.trimmed();
    if (!context_.schema.trimmed().isEmpty() && context_.schema != context_.database)
        scopeParts << context_.schema.trimmed();
    const QString scopeText = scopeParts.isEmpty()
                                  ? purpose
                                  : scopeParts.join(QStringLiteral(" / "));
    auto *scopeLabel = new QLabel(scopeText, summaryCard);
    QFont scopeFont = scopeLabel->font();
    scopeFont.setBold(true);
    scopeLabel->setFont(scopeFont);
    scopeLabel->setProperty("i18nSkip", true);
    summaryLayout->addWidget(scopeLabel);

    QString statsText = quesail::trText(QStringLiteral("%1 行 · %2 列"))
                            .arg(result.rows.size())
                            .arg(result.columns.size());
    if (result.truncated)
        statsText += QStringLiteral(" · ") + quesail::trText(QStringLiteral("仅包含当前已缓存数据"));
    auto *statsLabel = new QLabel(statsText, summaryCard);
    statsLabel->setProperty("muted", true);
    summaryLayout->addWidget(statsLabel);
    root->addWidget(summaryCard);

    // Saved export presets row
    auto *presetRow = new QHBoxLayout();
    presetRow->setSpacing(6);
    auto *presetLabel = new QLabel(QStringLiteral("导出预设"), this);
    presetSelect_ = new Select(this);
    presetSelect_->setObjectName(QStringLiteral("resultExportPresetSelect"));
    auto *savePresetBtn = new PushButton(QStringLiteral("保存预设"), this);
    savePresetBtn->setObjectName(QStringLiteral("resultExportSavePresetBtn"));
    auto *delPresetBtn = new PushButton(QStringLiteral("删除预设"), this);
    delPresetBtn->setObjectName(QStringLiteral("resultExportDeletePresetBtn"));
    presetRow->addWidget(presetLabel);
    presetRow->addWidget(presetSelect_, 1);
    presetRow->addWidget(savePresetBtn);
    presetRow->addWidget(delPresetBtn);
    root->addLayout(presetRow);
    reloadPresetChoices();
    connect(presetSelect_, qOverload<int>(&Select::currentIndexChanged), this, [this](int) { applySelectedPreset(); });
    connect(savePresetBtn, &PushButton::clicked, this, [this] { saveCurrentAsPreset(); });
    connect(delPresetBtn, &PushButton::clicked, this, [this] { deleteSelectedPreset(); });

    // Base form: format & path
    auto *baseForm = new QFormLayout();
    baseForm->setContentsMargins(0, 0, 0, 0);
    baseForm->setHorizontalSpacing(12);
    baseForm->setVerticalSpacing(10);
    baseForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    baseForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    formatSelect_ = new Select(this);
    formatSelect_->setObjectName(QStringLiteral("resultExportFormat"));
    const QStringList filterItems = filters_.split(QStringLiteral(";;"), Qt::SkipEmptyParts);
    for (const QString &item : filterItems)
        formatSelect_->addItem(item, item);
    if (const int idx = formatSelect_->findData(initialFilter); idx >= 0)
        formatSelect_->setCurrentIndex(idx);
    baseForm->addRow(QStringLiteral("导出格式"), formatSelect_);

    auto *pathRow = new QWidget(this);
    auto *pathLayout = new QHBoxLayout(pathRow);
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(6);
    pathInput_ = new TextInput(pathRow);
    pathInput_->setObjectName(QStringLiteral("resultExportPath"));
    lastSuffix_ = suffixFromFilter(formatSelect_->currentData().toString());
    pathInput_->setText(QDir(exportDirectory(parent)).filePath(composeFileName(stem_, lastSuffix_)));
    auto *browseBtn = new PushButton(QStringLiteral("选择"), pathRow);
    browseBtn->setObjectName(QStringLiteral("resultExportBrowse"));
    pathLayout->addWidget(pathInput_, 1);
    pathLayout->addWidget(browseBtn);
    baseForm->addRow(QStringLiteral("保存路径"), pathRow);
    root->addLayout(baseForm);

    // Excel options group
    xlsxGroup_ = new QFrame(this);
    xlsxGroup_->setObjectName(QStringLiteral("resultExportXlsxGroup"));
    styleCardPanel(static_cast<QFrame *>(xlsxGroup_));
    auto *xlsxForm = new QFormLayout(xlsxGroup_);
    xlsxForm->setContentsMargins(12, 10, 12, 10);
    xlsxForm->setHorizontalSpacing(12);
    xlsxForm->setVerticalSpacing(8);
    xlsxForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    xlsxForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    xlsxHeaderSelect_ = new Select(xlsxGroup_);
    xlsxHeaderSelect_->setObjectName(QStringLiteral("resultExportXlsxHeader"));
    xlsxHeaderSelect_->addItem(QStringLiteral("仅字段名"), int(XlsxHeaderMode::NameOnly));
    xlsxHeaderSelect_->addItem(QStringLiteral("字段名（注释）"), int(XlsxHeaderMode::NameAndComment));
    xlsxHeaderSelect_->addItem(QStringLiteral("两行表头（字段名 + 注释）"), int(XlsxHeaderMode::TwoRowNameAndComment));
    if (const int modeIdx = xlsxHeaderSelect_->findData(int(initialOptions_.xlsxHeaderMode)); modeIdx >= 0)
        xlsxHeaderSelect_->setCurrentIndex(modeIdx);
    xlsxForm->addRow(QStringLiteral("表头样式"), xlsxHeaderSelect_);

    xlsxCommentHint_ = new QLabel(QStringLiteral("当前结果未携带字段注释，注释行将留空"), xlsxGroup_);
    xlsxCommentHint_->setProperty("muted", true);
    xlsxCommentHint_->setWordWrap(true);
    xlsxForm->addRow(QString{}, xlsxCommentHint_);

    sheetNameInput_ = new TextInput(xlsxGroup_);
    sheetNameInput_->setObjectName(QStringLiteral("resultExportSheetName"));
    sheetNameInput_->setText(defaultTableName);
    xlsxForm->addRow(QStringLiteral("工作表名"), sheetNameInput_);
    root->addWidget(xlsxGroup_);

    // CSV options group
    csvGroup_ = new QFrame(this);
    csvGroup_->setObjectName(QStringLiteral("resultExportCsvGroup"));
    styleCardPanel(static_cast<QFrame *>(csvGroup_));
    auto *csvForm = new QFormLayout(csvGroup_);
    csvForm->setContentsMargins(12, 10, 12, 10);
    csvForm->setHorizontalSpacing(12);
    csvForm->setVerticalSpacing(8);
    csvForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    csvForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    csvNullInput_ = new TextInput(csvGroup_);
    csvNullInput_->setObjectName(QStringLiteral("resultExportCsvNull"));
    csvNullInput_->setPlaceholderText(QStringLiteral("留空表示空字符串"));
    csvNullInput_->setText(initialOptions_.csvNullText);
    csvForm->addRow(QStringLiteral("NULL 表示"), csvNullInput_);
    root->addWidget(csvGroup_);

    // SQL options group (non-IoTDb)
    sqlGroup_ = new QFrame(this);
    sqlGroup_->setObjectName(QStringLiteral("resultExportSqlGroup"));
    styleCardPanel(static_cast<QFrame *>(sqlGroup_));
    auto *sqlForm = new QFormLayout(sqlGroup_);
    sqlForm->setContentsMargins(12, 10, 12, 10);
    sqlForm->setHorizontalSpacing(12);
    sqlForm->setVerticalSpacing(8);
    sqlForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    sqlForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    const QString sqlTableTitle = schema_.isEmpty()
                                      ? QStringLiteral("目标表名")
                                      : quesail::trText(QStringLiteral("目标表（%1）")).arg(schema_);
    sqlTableLabel_ = new QLabel(sqlTableTitle, sqlGroup_);
    sqlTableInput_ = new TextInput(sqlGroup_);
    sqlTableInput_->setObjectName(QStringLiteral("resultExportSqlTable"));
    sqlTableInput_->setText(defaultTableName);
    sqlForm->addRow(sqlTableLabel_, sqlTableInput_);

    minimalQuotingCheck_ = new CheckBox(QStringLiteral("最小化标识符引号"), sqlGroup_);
    minimalQuotingCheck_->setObjectName(QStringLiteral("resultExportMinimalQuoting"));
    minimalQuotingCheck_->setChecked(initialOptions_.minimalIdentifierQuoting);
    sqlForm->addRow(QString{}, minimalQuotingCheck_);
    root->addWidget(sqlGroup_);

    // IoTDB SQL options group
    iotdbGroup_ = new QFrame(this);
    iotdbGroup_->setObjectName(QStringLiteral("resultExportIotdbGroup"));
    styleCardPanel(static_cast<QFrame *>(iotdbGroup_));
    auto *iotdbForm = new QFormLayout(iotdbGroup_);
    iotdbForm->setContentsMargins(12, 10, 12, 10);
    iotdbForm->setHorizontalSpacing(12);
    iotdbForm->setVerticalSpacing(8);
    iotdbForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    iotdbForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    iotdbDbInput_ = new TextInput(iotdbGroup_);
    iotdbDbInput_->setObjectName(QStringLiteral("resultExportIotdbDatabase"));
    iotdbDbInput_->setText(context_.database);
    if (context_.iotdbTable)
        iotdbForm->addRow(QStringLiteral("目标数据库"), iotdbDbInput_);
    else
        iotdbDbInput_->hide();

    iotdbTargetInput_ = new TextInput(iotdbGroup_);
    iotdbTargetInput_->setObjectName(QStringLiteral("resultExportIotdbTarget"));
    iotdbTargetInput_->setText(defaultTableName);
    iotdbForm->addRow(context_.iotdbTable ? QStringLiteral("目标表") : QStringLiteral("目标设备路径"),
                      iotdbTargetInput_);
    root->addWidget(iotdbGroup_);

    root->addStretch(1);

    // Footer
    auto *footer = new QHBoxLayout();
    footer->setContentsMargins(0, 4, 0, 0);
    footer->setSpacing(8);
    auto *bgHint = new QLabel(QStringLiteral("导出将在后台执行，可在底部「任务」查看进度"), this);
    bgHint->setProperty("muted", true);
    auto *cancelBtn = new PushButton(QStringLiteral("取消"), this);
    cancelBtn->setObjectName(QStringLiteral("resultExportCancel"));
    auto *confirmBtn = new PushButton(QStringLiteral("导出"), this);
    confirmBtn->setObjectName(QStringLiteral("resultExportConfirm"));
    confirmBtn->setDefault(true);
    footer->addWidget(bgHint, 1);
    footer->addWidget(cancelBtn);
    footer->addWidget(confirmBtn);
    root->addLayout(footer);

    connect(browseBtn, &QPushButton::clicked, this, &ResultExportDialog::browsePath);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(confirmBtn, &QPushButton::clicked, this, &ResultExportDialog::accept);
    connect(formatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) {
        const QString newFilter = formatSelect_->currentData().toString();
        const QString newSuffix = suffixFromFilter(newFilter);
        const QString curPath = pathInput_->text().trimmed();
        if (!curPath.isEmpty() && newSuffix != lastSuffix_) {
            const QFileInfo info(curPath);
            const QString fileName = info.fileName();
            if (!lastSuffix_.isEmpty() &&
                fileName.endsWith(QLatin1Char('.') + lastSuffix_, Qt::CaseInsensitive)) {
                const QString base = fileName.left(fileName.size() - lastSuffix_.size() - 1);
                pathInput_->setText(info.dir().filePath(composeFileName(base, newSuffix)));
            } else if (info.suffix().isEmpty()) {
                pathInput_->setText(info.dir().filePath(composeFileName(fileName, newSuffix)));
            }
        }
        lastSuffix_ = newSuffix;
        updateFormatUi();
    });
    connect(xlsxHeaderSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updateXlsxCommentHint(); });

    updateFormatUi();
}

void ResultExportDialog::updateFormatUi() {
    const ResultExportFormat fmt = formatFromFilter(formatSelect_->currentData().toString());
    xlsxGroup_->setVisible(fmt == ResultExportFormat::Xlsx);
    csvGroup_->setVisible(fmt == ResultExportFormat::Csv);
    sqlGroup_->setVisible(fmt == ResultExportFormat::Sql && kind_ != DatabaseKind::IoTDb);
    iotdbGroup_->setVisible(fmt == ResultExportFormat::Sql && kind_ == DatabaseKind::IoTDb);
    updateXlsxCommentHint();
}

void ResultExportDialog::updateXlsxCommentHint() {
    if (!xlsxCommentHint_ || !xlsxHeaderSelect_)
        return;
    const auto mode = static_cast<XlsxHeaderMode>(xlsxHeaderSelect_->currentData().toInt());
    const bool needsComments = mode != XlsxHeaderMode::NameOnly;
    xlsxCommentHint_->setVisible(needsComments && !hasAnyComments_);
}

void ResultExportDialog::browsePath() {
    const QString curFilter = formatSelect_->currentData().toString();
    QFileDialog picker(this, QStringLiteral("选择保存路径"), QString{}, filters_);
    picker.setAcceptMode(QFileDialog::AcceptSave);
    picker.setFileMode(QFileDialog::AnyFile);
    picker.setOption(QFileDialog::DontConfirmOverwrite, true);
    if (!curFilter.isEmpty())
        picker.selectNameFilter(curFilter);
    const QString curPath = pathInput_->text().trimmed();
    if (!curPath.isEmpty()) {
        const QFileInfo info(curPath);
        if (info.dir().exists())
            picker.setDirectory(info.dir());
        picker.selectFile(info.fileName());
    }
    const QString expectedSuffix = suffixFromFilter(curFilter);
    picker.setDefaultSuffix(expectedSuffix);
    if (picker.exec() != QDialog::Accepted)
        return;
    const QString picked = picker.selectedFiles().value(0).trimmed();
    if (picked.isEmpty())
        return;
    const QString pickedFilter = picker.selectedNameFilter();
    if (const int idx = formatSelect_->findData(pickedFilter); idx >= 0 && idx != formatSelect_->currentIndex()) {
        QSignalBlocker b(formatSelect_);
        formatSelect_->setCurrentIndex(idx);
        lastSuffix_ = suffixFromFilter(pickedFilter);
        updateFormatUi();
    }
    pathInput_->setText(picked);
}

void ResultExportDialog::accept() {
    const QString selectedFilter = formatSelect_->currentData().toString();
    const ResultExportFormat fmt = formatFromFilter(selectedFilter);
    const QString suffix = suffixFromFilter(selectedFilter);

    QString path = pathInput_->text().trimmed();
    if (path.isEmpty()) {
        MessageDialog::warning(this, QStringLiteral("导出当前缓存结果"), QStringLiteral("请选择保存路径。"));
        pathInput_->setFocus();
        return;
    }
    if (!suffix.isEmpty() && QFileInfo(path).suffix().isEmpty())
        path += QLatin1Char('.') + suffix;

    const QFileInfo info(path);
    const QString dirPath = info.absolutePath();
    if (!isAccessibleDirectory(dirPath, true)) {
        MessageDialog::warning(this, QStringLiteral("导出当前缓存结果"),
                               quesail::trText(QStringLiteral("保存目录不存在或不可写：%1")).arg(dirPath));
        pathInput_->setFocus();
        return;
    }

    if (fmt == ResultExportFormat::Sql) {
        if (kind_ == DatabaseKind::IoTDb) {
            if (context_.iotdbTable && iotdbDbInput_->text().trimmed().isEmpty()) {
                MessageDialog::warning(this, QStringLiteral("导出当前缓存结果"), QStringLiteral("请输入目标数据库名称。"));
                iotdbDbInput_->setFocus();
                return;
            }
            if (iotdbTargetInput_->text().trimmed().isEmpty()) {
                MessageDialog::warning(this, QStringLiteral("导出当前缓存结果"), QStringLiteral("请输入目标表或设备路径。"));
                iotdbTargetInput_->setFocus();
                return;
            }
        } else if (sqlTableInput_->text().trimmed().isEmpty()) {
            MessageDialog::warning(this, QStringLiteral("导出当前缓存结果"), QStringLiteral("请输入目标表名称。"));
            sqlTableInput_->setFocus();
            return;
        }
    }

    if (info.exists() &&
        MessageDialog::question(this, QStringLiteral("替换文件"),
                                quesail::trText(QStringLiteral("是否替换已有文件？\n%1")).arg(info.absoluteFilePath()),
                                QMessageBox::Yes | QMessageBox::Cancel,
                                QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }

    ExportOptions opts = initialOptions_;
    opts.xlsxHeaderMode = static_cast<XlsxHeaderMode>(qBound(0, xlsxHeaderSelect_->currentData().toInt(), 2));
    opts.csvNullText = csvNullInput_->text();
    opts.minimalIdentifierQuoting = minimalQuotingCheck_->isChecked();

    request_.path = info.absoluteFilePath();
    request_.selectedFilter = selectedFilter;
    request_.format = fmt;
    request_.options = std::move(opts);
    if (fmt == ResultExportFormat::Xlsx)
        request_.tableName = sheetNameInput_->text().trimmed();
    else if (fmt == ResultExportFormat::Sql && kind_ == DatabaseKind::IoTDb) {
        request_.iotdbDatabase = iotdbDbInput_->text().trimmed();
        request_.iotdbTarget = iotdbTargetInput_->text().trimmed();
    } else if (fmt == ResultExportFormat::Sql) {
        request_.tableName = sqlTableInput_->text().trimmed();
    }

    QSettings settings;
    saveLastResultExportFilter(selectedFilter);
    if (fmt == ResultExportFormat::Xlsx)
        settings.setValue(QStringLiteral("exports/lastXlsxHeaderMode"), int(request_.options.xlsxHeaderMode));
    if (fmt == ResultExportFormat::Csv)
        settings.setValue(QStringLiteral("exports/lastCsvNullText"), request_.options.csvNullText);

    Dialog::accept();
}

void ResultExportDialog::reloadPresetChoices(const QString &selectName) {
    if (!presetSelect_) return;
    QSettings settings;
    presets_ = loadExportPresetsFromJson(settings.value(QStringLiteral("exports/savedPresetsJson")).toByteArray());
    const QSignalBlocker blocker(presetSelect_);
    presetSelect_->clear();
    presetSelect_->addItem(QStringLiteral("不使用预设"), QString{});
    for (const auto &preset : presets_)
        presetSelect_->addItem(preset.name, preset.name);
    if (!selectName.isEmpty()) {
        if (const int idx = presetSelect_->findData(selectName); idx >= 0)
            presetSelect_->setCurrentIndex(idx);
    }
}

void ResultExportDialog::applySelectedPreset() {
    if (!presetSelect_) return;
    const QString name = presetSelect_->currentData().toString();
    if (name.isEmpty()) return;
    for (const auto &preset : presets_) {
        if (preset.name.compare(name, Qt::CaseInsensitive) != 0) continue;
        const QString key = preset.format.trimmed().toLower();
        for (int i = 0; i < formatSelect_->count(); ++i) {
            const QString filterText = formatSelect_->itemData(i).toString().toLower();
            if (!key.isEmpty() && filterText.contains(key)) {
                formatSelect_->setCurrentIndex(i);
                break;
            }
        }
        if (!preset.outputDirectory.trimmed().isEmpty()) {
            const QString suffix = suffixFromFilter(formatSelect_->currentData().toString());
            pathInput_->setText(QDir(preset.outputDirectory).filePath(composeFileName(stem_, suffix)));
        }
        updateFormatUi();
        return;
    }
}

void ResultExportDialog::saveCurrentAsPreset() {
    bool ok = false;
    const QString name = QInputDialog::getText(
        this, QStringLiteral("保存导出预设"), QStringLiteral("预设名称"),
        QLineEdit::Normal, QString{}, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    SavedExportPreset preset;
    preset.name = name;
    preset.format = suffixFromFilter(formatSelect_->currentData().toString());
    if (preset.format.isEmpty()) preset.format = QStringLiteral("csv");
    preset.outputDirectory = QFileInfo(pathInput_->text().trimmed()).absolutePath();
    presets_ = upsertExportPreset(presets_, preset);
    QSettings settings;
    settings.setValue(QStringLiteral("exports/savedPresetsJson"), saveExportPresetsToJson(presets_));
    reloadPresetChoices(name);
}

void ResultExportDialog::deleteSelectedPreset() {
    if (!presetSelect_) return;
    const QString name = presetSelect_->currentData().toString();
    if (name.isEmpty()) return;
    presets_ = removeExportPreset(presets_, name);
    QSettings settings;
    settings.setValue(QStringLiteral("exports/savedPresetsJson"), saveExportPresetsToJson(presets_));
    reloadPresetChoices();
}

} // namespace quesail::ui
