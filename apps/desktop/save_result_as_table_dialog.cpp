// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "save_result_as_table_dialog.hpp"

#include "quesail/i18n.hpp"
#include "scope_catalog_service.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>
#include <exception>

namespace quesail::ui {
namespace {

constexpr int kDefaultMaxInsertRows = 1000;
constexpr int kMaxAllowedUiInsertRows = 100000;

QString defaultSuggestedTableName(const QString &raw) {
    const QString trimmed = raw.trimmed();
    return trimmed.isEmpty() ? QStringLiteral("query_result") : trimmed;
}

} // namespace

SaveResultAsTableDialog::SaveResultAsTableDialog(quesail::DatabaseKind kind,
                                                 const QString &connectionLabel,
                                                 const quesail::QueryResult &result,
                                                 const QString &sourceSelectSql,
                                                 const QString &defaultSchema,
                                                 const QString &defaultTableName,
                                                 QWidget *parent)
    : Dialog(parent),
      kind_(kind),
      connectionLabel_(connectionLabel),
      result_(result),
      sourceSelectSql_(sourceSelectSql) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(quesail::trText(QStringLiteral("另存结果集为表")));
    resize(860, 660);
    setMinimumSize(720, 520);

    buildUi();
    schemaEdit_->setCurrentText(defaultSchema.trimmed());
    tableEdit_->setText(defaultSuggestedTableName(defaultTableName));

    applyTheme(this);
    refreshThemeStyles();
    bindThemeRefresh(this, [this]() { refreshThemeStyles(); });

    updatePlanAndPreview();
}

SaveResultAsTableDialog::~SaveResultAsTableDialog() {
    if (cancelFlag_)
        cancelFlag_->store(true);
}

void SaveResultAsTableDialog::setExecutor(Executor executor) {
    executor_ = std::move(executor);
    updateExecuteButtonState();
}

void SaveResultAsTableDialog::setAllowExecuteSignal(bool allow) {
    allowExecuteSignal_ = allow;
    updateExecuteButtonState();
}

void SaveResultAsTableDialog::setSchemaChoices(const QStringList &schemas) {
    if (!schemaEdit_)
        return;
    const QString cur = schemaEdit_->currentText().trimmed();
    const QSignalBlocker b(schemaEdit_);
    schemaEdit_->clear();
    schemaEdit_->addItem(QString{});
    for (int i = 0; i < int(schemas.size()); ++i)
        schemaEdit_->addItem(schemas.at(i), schemas.at(i));
    schemaEdit_->setCurrentText(cur);
}

void SaveResultAsTableDialog::bindProfileForAutoSchemas(const quesail::ConnectionProfile &profile,
                                                        const QString &database) {
    boundProfileId_ = profile.id;
    const QString dbName = database.trimmed().isEmpty() ? profile.database.trimmed() : database.trimmed();
    const QStringList cached = ScopeCatalogService::instance().cachedSchemas(profile.id, dbName);
    if (!cached.isEmpty())
        setSchemaChoices(cached);
    QPointer<SaveResultAsTableDialog> self(this);
    auto requestSchemas = [self, profile, dbName]() {
        if (!self)
            return;
        ScopeCatalogService::instance().fetchSchemas(
            profile, dbName, true, self.data(),
            [self](const ScopeListResult &res) {
                if (self && !res.cancelled && res.error.isEmpty() && !res.needsCredentials)
                    self->setSchemaChoices(res.items);
            });
    };
    connect(&ScopeCatalogService::instance(), &ScopeCatalogService::profileAuthenticated,
            this, [this, requestSchemas](const QString &pid) {
                if (!pid.isEmpty() && pid == boundProfileId_)
                    requestSchemas();
            });
    requestSchemas();
}

quesail::SaveResultTableOptions SaveResultAsTableDialog::currentOptions() const {
    quesail::SaveResultTableOptions opts;
    if (modeSelect_) {
        const int modeVal = modeSelect_->currentData().toInt();
        opts.mode = modeVal == static_cast<int>(quesail::SaveResultTableMode::CreateTableAsSelect)
                        ? quesail::SaveResultTableMode::CreateTableAsSelect
                        : quesail::SaveResultTableMode::CreateAndInsertCached;
    }
    opts.schema = schemaEdit_ ? schemaEdit_->currentText().trimmed() : QString();
    opts.tableName = tableEdit_ ? tableEdit_->text().trimmed() : QString();
    opts.includeData = includeDataCheck_ ? includeDataCheck_->isChecked() : true;
    opts.maxInsertRows = maxRowsSpin_ ? maxRowsSpin_->value() : kDefaultMaxInsertRows;
    opts.dropIfExists = dropIfExistsCheck_ ? dropIfExistsCheck_->isChecked() : false;
    opts.wrapInTransaction = wrapTransactionCheck_ ? wrapTransactionCheck_->isChecked() : true;
    return opts;
}

QString SaveResultAsTableDialog::previewSql() const {
    return sqlPreview_ ? sqlPreview_->toPlainText() : QString();
}

void SaveResultAsTableDialog::refreshThemeStyles() {
    const ThemeMode mode = currentThemeMode();
    for (int i = 0; i < int(cards_.size()); ++i) {
        styleCardPanel(cards_.at(i), mode);
    }
}

void SaveResultAsTableDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    // Top Header Banner Card
    auto *headerCard = new QFrame(this);
    cards_.append(headerCard);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(16, 12, 16, 12);
    headerLayout->setSpacing(12);

    auto *iconLabel = new QLabel(headerCard);
    iconLabel->setFixedSize(28, 28);
    iconLabel->setPixmap(databaseIcon(kind_).pixmap(28, 28));
    headerLayout->addWidget(iconLabel, 0, Qt::AlignVCenter);

    auto *titleBox = new QVBoxLayout();
    titleBox->setContentsMargins(0, 0, 0, 0);
    titleBox->setSpacing(2);
    auto *titleLabel = new QLabel(quesail::trText(QStringLiteral("另存结果集为表 (CTAS)")), headerCard);
    applyRelativeFont(titleLabel, 3, true);
    titleBox->addWidget(titleLabel);

    const QString subtitleText = connectionLabel_.trimmed().isEmpty()
                                     ? quesail::databaseKindName(kind_)
                                     : connectionLabel_.trimmed();
    auto *subtitleLabel = new QLabel(subtitleText, headerCard);
    subtitleLabel->setProperty("i18nSkip", true);
    subtitleLabel->setProperty("muted", true);
    titleBox->addWidget(subtitleLabel);
    headerLayout->addLayout(titleBox, 1);

    summaryBadge_ = makeBadgeLabel(
        quesail::trText(QStringLiteral("%1 列 / %2 行"))
            .arg(int(result_.columns.size()))
            .arg(int(result_.rows.size())),
        QStringLiteral("default"),
        headerCard);
    summaryBadge_->setProperty("i18nSkip", true);
    headerLayout->addWidget(summaryBadge_, 0, Qt::AlignVCenter);
    root->addWidget(headerCard);

    // Target & Options Card
    auto *optsCard = new QFrame(this);
    cards_.append(optsCard);
    auto *optsLayout = new QVBoxLayout(optsCard);
    optsLayout->setContentsMargins(16, 12, 16, 12);
    optsLayout->setSpacing(10);

    auto *optsTitle = new QLabel(quesail::trText(QStringLiteral("目标表与生成选项")), optsCard);
    applyRelativeFont(optsTitle, 1, true);
    optsLayout->addWidget(optsTitle);

    auto *form = new QFormLayout();
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(8);

    auto *targetRow = new QWidget(optsCard);
    auto *targetRowLayout = new QHBoxLayout(targetRow);
    targetRowLayout->setContentsMargins(0, 0, 0, 0);
    targetRowLayout->setSpacing(8);

    schemaEdit_ = new Select(targetRow);
    schemaEdit_->setEditable(true);
    schemaEdit_->enableTextFilter();
    schemaEdit_->setSearchMode(Select::SearchMode::Always);
    if (auto *le = schemaEdit_->lineEdit()) {
        le->setPlaceholderText(quesail::trText(QStringLiteral("可选 Schema")));
        le->setClearButtonEnabled(true);
    }
    schemaEdit_->setMinimumWidth(160);
    schemaEdit_->setMaximumWidth(220);

    tableEdit_ = new TextInput(targetRow);
    tableEdit_->setPlaceholderText(quesail::trText(QStringLiteral("必填目标表名")));

    targetRowLayout->addWidget(schemaEdit_, 0);
    auto *dotLabel = new QLabel(QStringLiteral("."), targetRow);
    dotLabel->setProperty("i18nSkip", true);
    dotLabel->setProperty("muted", true);
    targetRowLayout->addWidget(dotLabel, 0);
    targetRowLayout->addWidget(tableEdit_, 1);
    form->addRow(quesail::trText(QStringLiteral("目标表")), targetRow);

    modeSelect_ = new Select(optsCard);
    modeSelect_->setObjectName(QStringLiteral("saveResultModeSelect"));
    modeSelect_->addItem(quesail::trText(QStringLiteral("基于缓存结果建表并写入")),
                         static_cast<int>(quesail::SaveResultTableMode::CreateAndInsertCached));
    modeSelect_->addItem(quesail::trText(QStringLiteral("基于源 SQL 生成 CTAS")),
                         static_cast<int>(quesail::SaveResultTableMode::CreateTableAsSelect));
    if (sourceSelectSql_.trimmed().isEmpty()) {
        modeSelect_->setItemData(1, 0, Qt::UserRole - 1);
    }
    form->addRow(quesail::trText(QStringLiteral("生成模式")), modeSelect_);

    maxRowsSpin_ = new NumberInput(optsCard);
    maxRowsSpin_->setRange(1, kMaxAllowedUiInsertRows);
    maxRowsSpin_->setValue(kDefaultMaxInsertRows);
    form->addRow(quesail::trText(QStringLiteral("最大写入行数")), maxRowsSpin_);
    optsLayout->addLayout(form);

    auto *checksRow = new QHBoxLayout();
    checksRow->setContentsMargins(0, 2, 0, 0);
    checksRow->setSpacing(18);
    includeDataCheck_ = new CheckBox(quesail::trText(QStringLiteral("包含数据行")), optsCard);
    includeDataCheck_->setChecked(true);
    dropIfExistsCheck_ = new CheckBox(quesail::trText(QStringLiteral("建表前先 DROP IF EXISTS")), optsCard);
    wrapTransactionCheck_ = new CheckBox(quesail::trText(QStringLiteral("包裹事务")), optsCard);
    wrapTransactionCheck_->setChecked(true);
    checksRow->addWidget(includeDataCheck_);
    checksRow->addWidget(dropIfExistsCheck_);
    checksRow->addWidget(wrapTransactionCheck_);
    checksRow->addStretch(1);
    optsLayout->addLayout(checksRow);
    root->addWidget(optsCard);

    // Middle splitter: inferred columns table + live SQL preview
    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);

    auto *schemaCard = new QFrame(splitter);
    cards_.append(schemaCard);
    auto *schemaCardLayout = new QVBoxLayout(schemaCard);
    schemaCardLayout->setContentsMargins(16, 12, 16, 12);
    schemaCardLayout->setSpacing(8);

    auto *schemaHeader = new QHBoxLayout();
    schemaHeader->setContentsMargins(0, 0, 0, 0);
    auto *schemaTitle = new QLabel(quesail::trText(QStringLiteral("推断列结构")), schemaCard);
    applyRelativeFont(schemaTitle, 1, true);
    schemaHeader->addWidget(schemaTitle);
    schemaHeader->addStretch(1);
    schemaSummaryLabel_ = new QLabel(schemaCard);
    schemaSummaryLabel_->setProperty("i18nSkip", true);
    schemaSummaryLabel_->setProperty("muted", true);
    schemaHeader->addWidget(schemaSummaryLabel_);
    schemaCardLayout->addLayout(schemaHeader);

    schemaTable_ = new QTableWidget(schemaCard);
    schemaTable_->setColumnCount(3);
    schemaTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("列名")),
        quesail::trText(QStringLiteral("推断类型")),
        quesail::trText(QStringLiteral("示例值")),
    });
    schemaTable_->setAlternatingRowColors(true);
    schemaTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    schemaTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    schemaTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    schemaTable_->setShowGrid(false);
    schemaTable_->verticalHeader()->setVisible(false);
    schemaTable_->verticalHeader()->setDefaultSectionSize(28);
    schemaTable_->horizontalHeader()->setStretchLastSection(true);
    schemaTable_->setColumnWidth(0, 220);
    schemaTable_->setColumnWidth(1, 180);
    schemaTable_->setMinimumHeight(130);
    schemaCardLayout->addWidget(schemaTable_, 1);

    auto *sqlCard = new QFrame(splitter);
    cards_.append(sqlCard);
    auto *sqlCardLayout = new QVBoxLayout(sqlCard);
    sqlCardLayout->setContentsMargins(16, 12, 16, 12);
    sqlCardLayout->setSpacing(8);

    auto *sqlHeader = new QHBoxLayout();
    sqlHeader->setContentsMargins(0, 0, 0, 0);
    auto *sqlTitle = new QLabel(quesail::trText(QStringLiteral("SQL 预览")), sqlCard);
    applyRelativeFont(sqlTitle, 1, true);
    sqlHeader->addWidget(sqlTitle);
    sqlHeader->addStretch(1);
    copyBtn_ = new PushButton(quesail::trText(QStringLiteral("复制 SQL")), sqlCard);
    sqlHeader->addWidget(copyBtn_);
    sqlCardLayout->addLayout(sqlHeader);

    sqlPreview_ = new MultiLineInput(sqlCard);
    sqlPreview_->setReadOnly(true);
    sqlPreview_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlPreview_->setLineWrapMode(QPlainTextEdit::NoWrap);
    sqlCardLayout->addWidget(sqlPreview_, 1);

    splitter->addWidget(schemaCard);
    splitter->addWidget(sqlCard);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 3);
    splitter->setSizes(QList<int>{170, 240});
    root->addWidget(splitter, 1);

    // Footer bar
    auto *footer = new QHBoxLayout();
    footer->setContentsMargins(0, 2, 0, 0);
    footer->setSpacing(8);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setProperty("i18nSkip", true);
    footer->addWidget(statusLabel_, 1);

    cancelBtn_ = new PushButton(quesail::trText(QStringLiteral("取消任务")), this);
    cancelBtn_->setEnabled(false);
    openTabBtn_ = new PushButton(quesail::trText(QStringLiteral("在新查询页打开 SQL")), this);
    executeBtn_ = new PushButton(quesail::trText(QStringLiteral("立即执行建表")), this);
    executeBtn_->setProperty("primary", true);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);

    footer->addWidget(cancelBtn_);
    footer->addWidget(openTabBtn_);
    footer->addWidget(executeBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    // Signals
    connect(schemaEdit_, &QComboBox::currentTextChanged, this, [this]() { updatePlanAndPreview(); });
    connect(tableEdit_, &QLineEdit::textChanged, this, [this]() { updatePlanAndPreview(); });
    connect(modeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this]() { updatePlanAndPreview(); });
    connect(maxRowsSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this]() { updatePlanAndPreview(); });
    connect(includeDataCheck_, &QCheckBox::toggled, this, [this]() { updatePlanAndPreview(); });
    connect(dropIfExistsCheck_, &QCheckBox::toggled, this, [this]() { updatePlanAndPreview(); });
    connect(wrapTransactionCheck_, &QCheckBox::toggled, this, [this]() { updatePlanAndPreview(); });

    connect(copyBtn_, &QPushButton::clicked, this, [this]() { onCopySql(); });
    connect(openTabBtn_, &QPushButton::clicked, this, [this]() { onOpenInQueryTab(); });
    connect(executeBtn_, &QPushButton::clicked, this, [this]() { onExecuteClicked(); });
    connect(cancelBtn_, &QPushButton::clicked, this, [this]() { onCancelTask(); });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);
}

void SaveResultAsTableDialog::updatePlanAndPreview() {
    const quesail::SaveResultTableOptions opts = currentOptions();
    const bool isCtas = opts.mode == quesail::SaveResultTableMode::CreateTableAsSelect;
    includeDataCheck_->setEnabled(!isCtas);
    maxRowsSpin_->setEnabled(!isCtas && opts.includeData);
    wrapTransactionCheck_->setEnabled(!isCtas);

    currentPlan_ = quesail::buildSaveResultTablePlan(result_, sourceSelectSql_, kind_, opts);
    populateSchemaTable(currentPlan_);

    if (!currentPlan_.valid) {
        sqlPreview_->setPlainText(QString());
        statusLabel_->setText(currentPlan_.error);
        setStatusLabelTone(statusLabel_, QStringLiteral("error"));
        copyBtn_->setEnabled(false);
        openTabBtn_->setEnabled(false);
        updateExecuteButtonState();
        return;
    }

    sqlPreview_->setPlainText(currentPlan_.fullScript);
    if (isCtas) {
        statusLabel_->setText(quesail::trText(QStringLiteral("已生成 CTAS 语句，目标表：%1"))
                                  .arg(opts.tableName));
        setStatusLabelTone(statusLabel_, QStringLiteral("default"));
    } else if (currentPlan_.truncated) {
        statusLabel_->setText(quesail::trText(QStringLiteral("已生成 %1 行 INSERT（超出上限已截断）"))
                                  .arg(currentPlan_.rowCount));
        setStatusLabelTone(statusLabel_, QStringLiteral("warning"));
    } else {
        statusLabel_->setText(quesail::trText(QStringLiteral("已就绪：%1 列，%2 行待写入"))
                                  .arg(int(currentPlan_.inferredColumns.size()))
                                  .arg(currentPlan_.rowCount));
        setStatusLabelTone(statusLabel_, QStringLiteral("default"));
    }

    copyBtn_->setEnabled(true);
    openTabBtn_->setEnabled(true);
    updateExecuteButtonState();
}

void SaveResultAsTableDialog::populateSchemaTable(const quesail::SaveResultTablePlan &plan) {
    const int count = int(plan.inferredColumns.size());
    schemaTable_->setRowCount(count);
    schemaSummaryLabel_->setText(quesail::trText(QStringLiteral("%1 列")).arg(count));

    for (int i = 0; i < count; ++i) {
        auto *colItem = new QTableWidgetItem(plan.inferredColumns.at(i));
        const QString typeText = i < int(plan.inferredTypes.size()) ? plan.inferredTypes.at(i) : QString();
        auto *typeItem = new QTableWidgetItem(typeText);

        QString sample;
        for (int r = 0; r < int(result_.rows.size()) && r < 20; ++r) {
            const auto &row = result_.rows.at(r);
            if (i < int(row.size()) && row.at(i).isValid() && !row.at(i).isNull()) {
                sample = row.at(i).toString();
                if (int(sample.size()) > 60)
                    sample = sample.left(60);
                break;
            }
        }
        auto *sampleItem = new QTableWidgetItem(sample);

        schemaTable_->setItem(i, 0, colItem);
        schemaTable_->setItem(i, 1, typeItem);
        schemaTable_->setItem(i, 2, sampleItem);
    }
}

void SaveResultAsTableDialog::updateExecuteButtonState() {
    const bool canExecute = !busy_ && currentPlan_.valid && (static_cast<bool>(executor_) || allowExecuteSignal_);
    executeBtn_->setEnabled(canExecute);
}

void SaveResultAsTableDialog::setBusy(bool busy) {
    busy_ = busy;
    schemaEdit_->setEnabled(!busy);
    tableEdit_->setEnabled(!busy);
    modeSelect_->setEnabled(!busy);
    const bool isCtas = currentOptions().mode == quesail::SaveResultTableMode::CreateTableAsSelect;
    includeDataCheck_->setEnabled(!busy && !isCtas);
    maxRowsSpin_->setEnabled(!busy && !isCtas && includeDataCheck_->isChecked());
    dropIfExistsCheck_->setEnabled(!busy);
    wrapTransactionCheck_->setEnabled(!busy && !isCtas);
    cancelBtn_->setEnabled(busy);
    openTabBtn_->setEnabled(!busy && currentPlan_.valid);
    copyBtn_->setEnabled(!busy && currentPlan_.valid);
    updateExecuteButtonState();
}

void SaveResultAsTableDialog::onCopySql() {
    const QString sql = previewSql();
    if (sql.isEmpty())
        return;
    if (auto *clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(sql);
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制 SQL 到剪贴板")));
        setStatusLabelTone(statusLabel_, QStringLiteral("success"));
    }
}

void SaveResultAsTableDialog::onOpenInQueryTab() {
    if (!currentPlan_.valid)
        return;
    const QString table = tableEdit_->text().trimmed();
    const QString title = quesail::trText(QStringLiteral("建表_%1")).arg(table);
    emit openSqlRequested(title, currentPlan_.fullScript);
}

void SaveResultAsTableDialog::onCancelTask() {
    if (cancelFlag_) {
        cancelFlag_->store(true);
        statusLabel_->setText(quesail::trText(QStringLiteral("正在取消任务")));
        setStatusLabelTone(statusLabel_, QStringLiteral("warning"));
    }
}

void SaveResultAsTableDialog::onExecuteClicked() {
    if (busy_ || !currentPlan_.valid)
        return;

    const QString sql = currentPlan_.fullScript;
    if (!executor_) {
        if (allowExecuteSignal_) {
            emit executeSqlRequested(sql);
        }
        return;
    }

    auto cancelFlag = std::make_shared<std::atomic_bool>(false);
    cancelFlag_ = cancelFlag;
    setBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行建表脚本")));
    setStatusLabelTone(statusLabel_, QStringLiteral("default"));

    const Executor execFn = executor_;
    QPointer<SaveResultAsTableDialog> self(this);
    auto *thread = QThread::create([self, execFn, sql, cancelFlag]() {
        QString err;
        try {
            quesail::Cancellation token(cancelFlag);
            err = execFn(sql, token);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("执行建表脚本时发生未知异常"));
        }
        const bool wasCancelled = cancelFlag->load();
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self.data(),
            [self, err, wasCancelled]() {
                if (!self)
                    return;
                self->cancelFlag_.reset();
                self->setBusy(false);
                if (wasCancelled) {
                    self->statusLabel_->setText(quesail::trText(QStringLiteral("已取消建表执行")));
                    setStatusLabelTone(self->statusLabel_, QStringLiteral("warning"));
                } else if (!err.isEmpty()) {
                    self->statusLabel_->setText(
                        quesail::trText(QStringLiteral("执行失败：%1")).arg(err));
                    setStatusLabelTone(self->statusLabel_, QStringLiteral("error"));
                } else {
                    self->statusLabel_->setText(quesail::trText(QStringLiteral("建表并写入已完成")));
                    setStatusLabelTone(self->statusLabel_, QStringLiteral("success"));
                }
            },
            Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace quesail::ui
