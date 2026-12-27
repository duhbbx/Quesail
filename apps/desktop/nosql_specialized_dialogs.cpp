// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "nosql_specialized_dialogs.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScopeGuard>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimeZone>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {
using namespace quesail::ui;

QStringList splitAttrLines(const QString &text) {
    QString normalized = text;
    normalized.replace(QLatin1Char(','), QLatin1Char('\n'));
    normalized.replace(QLatin1Char(';'), QLatin1Char('\n'));
    const QStringList raw = normalized.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QStringList out;
    for (const QString &item : raw) {
        const QString trimmed = item.trimmed();
        if (!trimmed.isEmpty() && !out.contains(trimmed))
            out.append(trimmed);
    }
    return out;
}

void copyText(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return;
    if (auto *cb = QApplication::clipboard())
        cb->setText(trimmed);
}

QVector<QColor> metricPalette(const quesail::ThemeSpec &spec) {
    return QVector<QColor>{
        QColor(spec.colors.accent),
        QColor(spec.colors.success),
        QColor(spec.colors.warning),
        QColor(spec.colors.danger),
        QColor(spec.editor.identifierSchema),
        QColor(spec.editor.functionName),
        QColor(spec.editor.stringLiteral),
        QColor(spec.editor.keyword)
    };
}

QString formatMetricNumber(double v) {
    if (!std::isfinite(v))
        return QStringLiteral("-");
    const double av = std::abs(v);
    if (av >= 1e6)
        return QString::number(v / 1e6, 'f', 2) + QLatin1Char('M');
    if (av >= 1e4)
        return QString::number(v / 1e3, 'f', 2) + QLatin1Char('K');
    if (std::abs(v - std::round(v)) < 1e-6 && av < 1e12)
        return QString::number(static_cast<qlonglong>(std::llround(v)));
    return QString::number(v, 'f', 2);
}

QString formatEpochShort(qint64 ms) {
    if (ms <= 0)
        return QStringLiteral("0");
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc());
#else
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(ms, Qt::UTC);
#endif
    return dt.toString(QStringLiteral("MM-dd HH:mm"));
}

QVector<quesail::TsSeries> buildDefaultSampleSeries() {
    QVector<quesail::TsSeries> out;
    const qint64 baseMs = 1735689600000LL; // 2025-01-01T00:00:00Z
    quesail::TsSeries cpu;
    cpu.name = QStringLiteral("cpu_usage");
    cpu.tags = QStringLiteral("host=node-1");
    quesail::TsSeries mem;
    mem.name = QStringLiteral("mem_usage");
    mem.tags = QStringLiteral("host=node-1");
    for (int i = 0; i < 12; ++i) {
        const qint64 ts = baseMs + static_cast<qint64>(i) * 300000LL;
        cpu.points.append(quesail::TsSeriesPoint{ts, 32.0 + 18.0 * std::sin(i * 0.55)});
        mem.points.append(quesail::TsSeriesPoint{ts, 58.0 + 10.0 * std::cos(i * 0.4)});
    }
    out.append(cpu);
    out.append(mem);
    return out;
}

} // namespace

// ---------------------------------------------------------------------------
// DynamoDbQueryDialog
// ---------------------------------------------------------------------------

DynamoDbQueryDialog::DynamoDbQueryDialog(const QString &initialTable,
                                         ExecuteCallback onExecute,
                                         QWidget *parent)
    : quesail::ui::Dialog(parent), onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("dynamoDbQueryDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("DynamoDB 条件查询构建器")));
    resize(820, 620);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *formCard = new QFrame(this);
    formCard->setProperty("nosqlCard", true);
    auto *form = new QFormLayout(formCard);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(6);

    tableEdit_ = new TextInput(initialTable.trimmed().isEmpty() ? QStringLiteral("orders") : initialTable.trimmed(), formCard);
    tableEdit_->setObjectName(QStringLiteral("dynamoTableEdit"));
    form->addRow(quesail::trText(QStringLiteral("表名")), tableEdit_);

    indexSelect_ = new Select(formCard);
    indexSelect_->setObjectName(QStringLiteral("dynamoIndexSelect"));
    indexSelect_->setEditable(true);
    indexSelect_->addItem(quesail::trText(QStringLiteral("主表（不使用索引）")), QString());
    indexSelect_->addItem(QStringLiteral("gsi_status_created"), QStringLiteral("gsi_status_created"));
    indexSelect_->addItem(QStringLiteral("lsi_created_at"), QStringLiteral("lsi_created_at"));
    form->addRow(quesail::trText(QStringLiteral("GSI / LSI 索引")), indexSelect_);

    auto *pkRow = new QHBoxLayout();
    pkNameEdit_ = new TextInput(QStringLiteral("pk"), formCard);
    pkValueEdit_ = new TextInput(QStringLiteral("USER#1001"), formCard);
    pkRow->addWidget(pkNameEdit_, 1);
    pkRow->addWidget(new QLabel(QStringLiteral("="), formCard));
    pkRow->addWidget(pkValueEdit_, 2);
    form->addRow(quesail::trText(QStringLiteral("分区键 (PK)")), pkRow);

    auto *skRow = new QHBoxLayout();
    skNameEdit_ = new TextInput(QStringLiteral("sk"), formCard);
    skOpSelect_ = new Select(formCard);
    skOpSelect_->setObjectName(QStringLiteral("dynamoSkOpSelect"));
    for (const QString &op : QStringList{
             QStringLiteral("="), QStringLiteral("BEGINS_WITH"),
             QStringLiteral("<"), QStringLiteral("<="),
             QStringLiteral(">"), QStringLiteral(">="),
             QStringLiteral("BETWEEN")}) {
        skOpSelect_->addItem(op, op);
    }
    skValueEdit_ = new TextInput(QStringLiteral("ORDER#2026"), formCard);
    skValueEndEdit_ = new TextInput(formCard);
    skValueEndEdit_->setPlaceholderText(quesail::trText(QStringLiteral("结束值")));
    skRow->addWidget(skNameEdit_, 1);
    skRow->addWidget(skOpSelect_);
    skRow->addWidget(skValueEdit_, 1);
    skRow->addWidget(skValueEndEdit_, 1);
    form->addRow(quesail::trText(QStringLiteral("排序键 (SK)")), skRow);

    auto *optRow = new QHBoxLayout();
    limitSpin_ = new NumberInput(formCard);
    limitSpin_->setRange(1, 10000);
    limitSpin_->setValue(50);
    scanDirSelect_ = new Select(formCard);
    scanDirSelect_->addItem(quesail::trText(QStringLiteral("正序 (ASC)")), true);
    scanDirSelect_->addItem(quesail::trText(QStringLiteral("倒序 (DESC)")), false);
    optRow->addWidget(new QLabel(QStringLiteral("Limit"), formCard));
    optRow->addWidget(limitSpin_);
    optRow->addWidget(new QLabel(quesail::trText(QStringLiteral("扫描方向")), formCard));
    optRow->addWidget(scanDirSelect_);
    optRow->addStretch(1);
    form->addRow(quesail::trText(QStringLiteral("查询选项")), optRow);
    root->addWidget(formCard);

    auto *previewTabs = new QTabWidget(this);
    jsonPreview_ = new MultiLineInput(previewTabs);
    jsonPreview_->setObjectName(QStringLiteral("dynamoJsonPreview"));
    jsonPreview_->setReadOnly(true);
    jsonPreview_->setProperty("i18nSkip", true);
    partiQlPreview_ = new MultiLineInput(previewTabs);
    partiQlPreview_->setObjectName(QStringLiteral("dynamoPartiQlPreview"));
    partiQlPreview_->setReadOnly(true);
    partiQlPreview_->setProperty("i18nSkip", true);
    previewTabs->addTab(jsonPreview_, QStringLiteral("AWS JSON Payload"));
    previewTabs->addTab(partiQlPreview_, QStringLiteral("PartiQL"));
    root->addWidget(previewTabs, 1);

    auto *btnRow = new QHBoxLayout();
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制当前预览")), this);
    auto *execBtn = new PushButton(quesail::trText(QStringLiteral("执行查询")), this);
    execBtn->setObjectName(QStringLiteral("dynamoExecuteBtn"));
    execBtn->setProperty("primary", true);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    btnRow->addStretch(1);
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(execBtn);
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);

    for (auto *edit : {tableEdit_, pkNameEdit_, pkValueEdit_, skNameEdit_, skValueEdit_, skValueEndEdit_})
        connect(edit, &QLineEdit::textChanged, this, &DynamoDbQueryDialog::updatePreviews);
    connect(indexSelect_, &QComboBox::currentTextChanged, this, &DynamoDbQueryDialog::updatePreviews);
    connect(skOpSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        updateSortControls();
        updatePreviews();
    });
    connect(scanDirSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &DynamoDbQueryDialog::updatePreviews);
    connect(limitSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &DynamoDbQueryDialog::updatePreviews);
    connect(copyBtn, &QPushButton::clicked, this, [this, previewTabs] {
        copyText(previewTabs->currentIndex() == 0 ? awsJsonPreview() : partiQlPreview());
    });
    connect(execBtn, &QPushButton::clicked, this, [this] {
        const QString cmd = awsJsonPreview();
        emit executeCommandRequested(cmd);
        if (onExecute_)
            onExecute_(cmd);
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateSortControls();
    updatePreviews();
}

DynamoDbQueryDialog::~DynamoDbQueryDialog() = default;

QString DynamoDbQueryDialog::awsJsonPreview() const {
    return jsonPreview_ ? jsonPreview_->toPlainText() : QString();
}

QString DynamoDbQueryDialog::partiQlPreview() const {
    return partiQlPreview_ ? partiQlPreview_->toPlainText() : QString();
}

void DynamoDbQueryDialog::setTableAndKeys(const QString &table,
                                          const QString &partitionKey,
                                          const QString &sortKey) {
    if (tableEdit_)
        tableEdit_->setText(table);
    if (pkNameEdit_)
        pkNameEdit_->setText(partitionKey);
    if (skNameEdit_)
        skNameEdit_->setText(sortKey);
    updatePreviews();
}

void DynamoDbQueryDialog::updateSortControls() {
    if (!skOpSelect_ || !skValueEndEdit_)
        return;
    const bool isBetween = skOpSelect_->currentData().toString() == QLatin1String("BETWEEN");
    skValueEndEdit_->setEnabled(isBetween);
}

void DynamoDbQueryDialog::updatePreviews() {
    quesail::DynamoQuerySpec spec;
    spec.table = tableEdit_ ? tableEdit_->text().trimmed() : QString();
    if (indexSelect_) {
        const QString data = indexSelect_->currentData().toString();
        const QString text = indexSelect_->currentText().trimmed();
        spec.indexName = (indexSelect_->currentIndex() == 0 && data.isEmpty()) ? QString() : text;
    }
    spec.partitionKey = pkNameEdit_ ? pkNameEdit_->text().trimmed() : QString();
    spec.partitionValue = pkValueEdit_ ? pkValueEdit_->text().trimmed() : QString();
    spec.sortKey = skNameEdit_ ? skNameEdit_->text().trimmed() : QString();
    spec.sortOp = skOpSelect_ ? skOpSelect_->currentData().toString() : QStringLiteral("=");
    spec.sortValue = skValueEdit_ ? skValueEdit_->text().trimmed() : QString();
    spec.sortValueEnd = skValueEndEdit_ ? skValueEndEdit_->text().trimmed() : QString();
    spec.limit = limitSpin_ ? limitSpin_->value() : 50;
    spec.scanForward = scanDirSelect_ ? scanDirSelect_->currentData().toBool() : true;

    if (jsonPreview_)
        jsonPreview_->setPlainText(quesail::buildDynamoQueryJson(spec));
    if (partiQlPreview_)
        partiQlPreview_->setPlainText(quesail::buildDynamoPartiQl(spec));
}

void DynamoDbQueryDialog::changeEvent(QEvent *event) {
    quesail::ui::Dialog::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::StyleChange)) {
        applyTheme();
    }
}

void DynamoDbQueryDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QFrame[nosqlCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }")
                      .arg(c.bgSurface, c.borderSubtle));
}

// ---------------------------------------------------------------------------
// HBaseScannerDialog
// ---------------------------------------------------------------------------

HBaseScannerDialog::HBaseScannerDialog(const QString &initialTable,
                                       ExecuteCallback onExecute,
                                       QWidget *parent)
    : quesail::ui::Dialog(parent), onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("hbaseScannerDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("HBase 多版本单元扫描器")));
    resize(860, 620);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *formCard = new QFrame(this);
    formCard->setProperty("nosqlCard", true);
    auto *form = new QFormLayout(formCard);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(6);

    tableEdit_ = new TextInput(initialTable.trimmed().isEmpty() ? QStringLiteral("default:events") : initialTable.trimmed(), formCard);
    rowPrefixEdit_ = new TextInput(formCard);
    rowPrefixEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选：RowKey 前缀过滤")));
    auto *rangeRow = new QHBoxLayout();
    startRowEdit_ = new TextInput(formCard);
    startRowEdit_->setPlaceholderText(QStringLiteral("startRow"));
    stopRowEdit_ = new TextInput(formCard);
    stopRowEdit_->setPlaceholderText(QStringLiteral("stopRow"));
    rangeRow->addWidget(startRowEdit_);
    rangeRow->addWidget(new QLabel(QStringLiteral("~"), formCard));
    rangeRow->addWidget(stopRowEdit_);

    auto *cfRow = new QHBoxLayout();
    columnFamilyEdit_ = new TextInput(formCard);
    columnFamilyEdit_->setPlaceholderText(quesail::trText(QStringLiteral("例如 cf 或 info")));
    maxVersionsSpin_ = new NumberInput(formCard);
    maxVersionsSpin_->setObjectName(QStringLiteral("hbaseMaxVersionsSpin"));
    maxVersionsSpin_->setRange(1, 100);
    maxVersionsSpin_->setValue(3);
    limitSpin_ = new NumberInput(formCard);
    limitSpin_->setRange(1, 10000);
    limitSpin_->setValue(100);
    cfRow->addWidget(columnFamilyEdit_, 1);
    cfRow->addWidget(new QLabel(QStringLiteral("MaxVersions"), formCard));
    cfRow->addWidget(maxVersionsSpin_);
    cfRow->addWidget(new QLabel(QStringLiteral("Limit"), formCard));
    cfRow->addWidget(limitSpin_);

    form->addRow(quesail::trText(QStringLiteral("表名")), tableEdit_);
    form->addRow(quesail::trText(QStringLiteral("RowKey 前缀")), rowPrefixEdit_);
    form->addRow(quesail::trText(QStringLiteral("RowKey 范围")), rangeRow);
    form->addRow(quesail::trText(QStringLiteral("列族与版本")), cfRow);
    root->addWidget(formCard);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    scanCmdPreview_ = new MultiLineInput(splitter);
    scanCmdPreview_->setObjectName(QStringLiteral("hbaseScanCmdPreview"));
    scanCmdPreview_->setReadOnly(true);
    scanCmdPreview_->setMaximumHeight(110);
    scanCmdPreview_->setProperty("i18nSkip", true);

    auto *treeWrap = new QWidget(splitter);
    auto *treeLayout = new QVBoxLayout(treeWrap);
    treeLayout->setContentsMargins(0, 0, 0, 0);
    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("等待加载扫描结果")), treeWrap);
    summaryLabel_->setProperty("i18nSkip", true);
    treeLayout->addWidget(summaryLabel_);

    versionTree_ = new QTreeWidget(treeWrap);
    versionTree_->setObjectName(QStringLiteral("hbaseVersionTree"));
    versionTree_->setHeaderLabels(QStringList{
        QStringLiteral("RowKey"),
        QStringLiteral("Column"),
        QStringLiteral("Timestamp"),
        QStringLiteral("Value")
    });
    versionTree_->setAlternatingRowColors(true);
    versionTree_->header()->setStretchLastSection(true);
    treeLayout->addWidget(versionTree_, 1);

    splitter->addWidget(scanCmdPreview_);
    splitter->addWidget(treeWrap);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 3);
    root->addWidget(splitter, 1);

    auto *btnRow = new QHBoxLayout();
    auto *genBtn = new PushButton(quesail::trText(QStringLiteral("生成扫描命令")), this);
    auto *execBtn = new PushButton(quesail::trText(QStringLiteral("执行扫描")), this);
    execBtn->setProperty("primary", true);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    btnRow->addStretch(1);
    btnRow->addWidget(genBtn);
    btnRow->addWidget(execBtn);
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);

    for (auto *edit : {tableEdit_, rowPrefixEdit_, startRowEdit_, stopRowEdit_, columnFamilyEdit_})
        connect(edit, &QLineEdit::textChanged, this, &HBaseScannerDialog::updateCommandPreview);
    connect(maxVersionsSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &HBaseScannerDialog::updateCommandPreview);
    connect(limitSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &HBaseScannerDialog::updateCommandPreview);
    connect(genBtn, &QPushButton::clicked, this, &HBaseScannerDialog::updateCommandPreview);
    connect(execBtn, &QPushButton::clicked, this, [this] {
        updateCommandPreview();
        const QString cmd = scanCommandPreview();
        emit executeCommandRequested(cmd);
        if (onExecute_)
            onExecute_(cmd);
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateCommandPreview();
}

HBaseScannerDialog::~HBaseScannerDialog() = default;

QString HBaseScannerDialog::scanCommandPreview() const {
    return scanCmdPreview_ ? scanCmdPreview_->toPlainText() : QString();
}

void HBaseScannerDialog::updateCommandPreview() {
    quesail::HBaseScanSpec spec;
    spec.table = tableEdit_ ? tableEdit_->text().trimmed() : QString();
    spec.rowPrefix = rowPrefixEdit_ ? rowPrefixEdit_->text().trimmed() : QString();
    spec.startRow = startRowEdit_ ? startRowEdit_->text().trimmed() : QString();
    spec.stopRow = stopRowEdit_ ? stopRowEdit_->text().trimmed() : QString();
    spec.columnFamily = columnFamilyEdit_ ? columnFamilyEdit_->text().trimmed() : QString();
    spec.maxVersions = maxVersionsSpin_ ? maxVersionsSpin_->value() : 3;
    spec.limit = limitSpin_ ? limitSpin_->value() : 100;
    if (scanCmdPreview_)
        scanCmdPreview_->setPlainText(quesail::buildHBaseScanCommand(spec));
}

void HBaseScannerDialog::setVersions(const QVector<quesail::HBaseScannedCellVersion> &versions) {
    if (!versionTree_)
        return;
    versionTree_->clear();
    QHash<QString, QTreeWidgetItem *> rowNodes;
    for (int i = 0; i < int(versions.size()); ++i) {
        const auto &cell = versions.at(i);
        QTreeWidgetItem *parentItem = rowNodes.value(cell.rowKey, nullptr);
        if (!parentItem) {
            parentItem = new QTreeWidgetItem(versionTree_);
            parentItem->setText(0, cell.rowKey);
            rowNodes.insert(cell.rowKey, parentItem);
        }
        auto *child = new QTreeWidgetItem(parentItem);
        const QString col = cell.qualifier.isEmpty()
            ? cell.columnFamily
            : QStringLiteral("%1:%2").arg(cell.columnFamily, cell.qualifier);
        child->setText(0, cell.rowKey);
        child->setText(1, col);
        child->setText(2, QString::number(cell.timestamp));
        child->setText(3, cell.value);
    }
    versionTree_->expandAll();
    if (summaryLabel_) {
        summaryLabel_->setText(
            quesail::trText(QStringLiteral("共 %1 个 RowKey，%2 条版本记录"))
                .arg(int(rowNodes.size()))
                .arg(int(versions.size())));
    }
}

bool HBaseScannerDialog::loadVersionsJson(const QByteArray &json, QString *error) {
    const QVector<quesail::HBaseScannedCellVersion> parsed = quesail::parseHBaseVersionsJson(json, error);
    if (error && !error->isEmpty())
        return false;
    setVersions(parsed);
    return true;
}

void HBaseScannerDialog::changeEvent(QEvent *event) {
    quesail::ui::Dialog::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::StyleChange)) {
        applyTheme();
    }
}

void HBaseScannerDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QFrame[nosqlCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }")
                      .arg(c.bgSurface, c.borderSubtle));
}

// ---------------------------------------------------------------------------
// MeilisearchTuningDialog
// ---------------------------------------------------------------------------

MeilisearchTuningDialog::MeilisearchTuningDialog(const QString &initialIndex,
                                                 ExecuteCallback onExecute,
                                                 QWidget *parent)
    : quesail::ui::Dialog(parent), onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("meilisearchTuningDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("Meilisearch 相关性与同义词调优")));
    resize(820, 640);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *topRow = new QHBoxLayout();
    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("索引名称")), this));
    indexEdit_ = new TextInput(initialIndex.trimmed().isEmpty() ? QStringLiteral("articles") : initialIndex.trimmed(), this);
    topRow->addWidget(indexEdit_, 1);
    validationLabel_ = new QLabel(this);
    validationLabel_->setObjectName(QStringLiteral("meiliValidationLabel"));
    validationLabel_->setProperty("i18nSkip", true);
    topRow->addWidget(validationLabel_);
    root->addLayout(topRow);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    auto *leftFormCard = new QFrame(splitter);
    leftFormCard->setProperty("nosqlCard", true);
    auto *form = new QFormLayout(leftFormCard);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(6);

    searchableEdit_ = new MultiLineInput(leftFormCard);
    searchableEdit_->setMaximumHeight(64);
    searchableEdit_->setPlainText(QStringLiteral("title\ncontent\ntags"));
    searchableEdit_->setProperty("i18nSkip", true);

    filterableEdit_ = new MultiLineInput(leftFormCard);
    filterableEdit_->setMaximumHeight(64);
    filterableEdit_->setPlainText(QStringLiteral("category\nauthor\npublished_at"));
    filterableEdit_->setProperty("i18nSkip", true);

    sortableEdit_ = new MultiLineInput(leftFormCard);
    sortableEdit_->setMaximumHeight(54);
    sortableEdit_->setPlainText(QStringLiteral("published_at\nscore"));
    sortableEdit_->setProperty("i18nSkip", true);

    rankingRulesEdit_ = new MultiLineInput(leftFormCard);
    rankingRulesEdit_->setMaximumHeight(92);
    rankingRulesEdit_->setPlainText(QStringLiteral("words\ntypo\nproximity\nattribute\nsort\nexactness"));
    rankingRulesEdit_->setProperty("i18nSkip", true);

    synonymsJsonEdit_ = new MultiLineInput(leftFormCard);
    synonymsJsonEdit_->setObjectName(QStringLiteral("meiliSynonymsEdit"));
    synonymsJsonEdit_->setPlainText(QStringLiteral("{\"db\": [\"database\"], \"pg\": [\"postgresql\"]}"));
    synonymsJsonEdit_->setProperty("i18nSkip", true);

    form->addRow(quesail::trText(QStringLiteral("可检索字段")), searchableEdit_);
    form->addRow(quesail::trText(QStringLiteral("可过滤字段")), filterableEdit_);
    form->addRow(quesail::trText(QStringLiteral("可排序字段")), sortableEdit_);
    form->addRow(quesail::trText(QStringLiteral("排序规则")), rankingRulesEdit_);
    form->addRow(quesail::trText(QStringLiteral("同义词 JSON")), synonymsJsonEdit_);

    previewEdit_ = new MultiLineInput(splitter);
    previewEdit_->setObjectName(QStringLiteral("meiliSettingsPreview"));
    previewEdit_->setReadOnly(true);
    previewEdit_->setProperty("i18nSkip", true);

    splitter->addWidget(leftFormCard);
    splitter->addWidget(previewEdit_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    root->addWidget(splitter, 1);

    auto *btnRow = new QHBoxLayout();
    auto *resetBtn = new PushButton(quesail::trText(QStringLiteral("重置默认规则")), this);
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制 JSON")), this);
    auto *applyBtn = new PushButton(quesail::trText(QStringLiteral("应用配置")), this);
    applyBtn->setProperty("primary", true);
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    btnRow->addWidget(resetBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(applyBtn);
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);

    for (auto *edit : {searchableEdit_, filterableEdit_, sortableEdit_, rankingRulesEdit_, synonymsJsonEdit_})
        connect(edit, &QPlainTextEdit::textChanged, this, &MeilisearchTuningDialog::updatePreview);
    connect(indexEdit_, &QLineEdit::textChanged, this, &MeilisearchTuningDialog::updatePreview);
    connect(resetBtn, &QPushButton::clicked, this, [this] {
        rankingRulesEdit_->setPlainText(QStringLiteral("words\ntypo\nproximity\nattribute\nsort\nexactness"));
    });
    connect(copyBtn, &QPushButton::clicked, this, [this] { copyText(settingsJsonPreview()); });
    connect(applyBtn, &QPushButton::clicked, this, [this] {
        updatePreview();
        if (!validSynonyms_)
            return;
        const QString json = settingsJsonPreview();
        emit applySettingsRequested(json);
        if (onExecute_)
            onExecute_(json);
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updatePreview();
}

MeilisearchTuningDialog::~MeilisearchTuningDialog() = default;

QString MeilisearchTuningDialog::settingsJsonPreview() const {
    return previewEdit_ ? previewEdit_->toPlainText() : QString();
}

void MeilisearchTuningDialog::updatePreview() {
    QString err;
    const QString json = quesail::buildMeilisearchSettingsJson(
        splitAttrLines(rankingRulesEdit_ ? rankingRulesEdit_->toPlainText() : QString()),
        synonymsJsonEdit_ ? synonymsJsonEdit_->toPlainText() : QString(),
        splitAttrLines(filterableEdit_ ? filterableEdit_->toPlainText() : QString()),
        splitAttrLines(searchableEdit_ ? searchableEdit_->toPlainText() : QString()),
        splitAttrLines(sortableEdit_ ? sortableEdit_->toPlainText() : QString()),
        &err);
    validSynonyms_ = err.isEmpty();
    if (validationLabel_) {
        validationLabel_->setText(
            validSynonyms_
                ? quesail::trText(QStringLiteral("语法有效"))
                : err);
    }
    if (previewEdit_)
        previewEdit_->setPlainText(validSynonyms_ ? json : err);
}

void MeilisearchTuningDialog::changeEvent(QEvent *event) {
    quesail::ui::Dialog::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::StyleChange)) {
        applyTheme();
    }
}

void MeilisearchTuningDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QFrame[nosqlCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }"
        "QLabel#meiliValidationLabel { color:%3; }")
                      .arg(c.bgSurface, c.borderSubtle, c.textSecondary));
}

// ---------------------------------------------------------------------------
// TimeSeriesMetricChartWidget
// ---------------------------------------------------------------------------

TimeSeriesMetricChartWidget::TimeSeriesMetricChartWidget(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("timeSeriesMetricChartWidget"));
    setMinimumHeight(260);
    setMouseTracking(true);
    bindThemeRefresh(this, [this] { refreshTheme(); });
}

void TimeSeriesMetricChartWidget::setSeries(const QVector<quesail::TsSeries> &series) {
    series_ = series;
    visible_.fill(true, int(series_.size()));
    hovering_ = false;
    hoveredTooltip_.clear();
    update();
}

void TimeSeriesMetricChartWidget::setSeriesVisible(int index, bool visible) {
    if (index < 0 || index >= int(visible_.size()))
        return;
    if (visible_.at(index) == visible)
        return;
    visible_[index] = visible;
    emit seriesVisibilityChanged(index, visible);
    update();
}

bool TimeSeriesMetricChartWidget::isSeriesVisible(int index) const {
    if (index < 0 || index >= int(visible_.size()))
        return false;
    return visible_.at(index);
}

void TimeSeriesMetricChartWidget::refreshTheme() {
    applyTheme();
}

void TimeSeriesMetricChartWidget::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    update();
}

void TimeSeriesMetricChartWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::StyleChange)) {
        applyTheme();
    }
}

QRectF TimeSeriesMetricChartWidget::plotRectForSize(const QSize &sz) const {
    return QRectF(66.0, 38.0, qMax(20.0, sz.width() - 88.0), qMax(20.0, sz.height() - 74.0));
}

void TimeSeriesMetricChartWidget::updateHoverAt(const QPointF &pos) {
    const QRectF plot = plotRectForSize(size());
    if (!plot.contains(pos) || series_.isEmpty()) {
        if (hovering_) {
            hovering_ = false;
            hoveredTooltip_.clear();
            update();
        }
        return;
    }

    qint64 minTs = std::numeric_limits<qint64>::max();
    qint64 maxTs = std::numeric_limits<qint64>::min();
    for (int i = 0; i < int(series_.size()); ++i) {
        if (!isSeriesVisible(i))
            continue;
        for (const auto &pt : series_.at(i).points) {
            minTs = std::min(minTs, pt.epochMs);
            maxTs = std::max(maxTs, pt.epochMs);
        }
    }
    if (minTs > maxTs)
        return;

    const double frac = (pos.x() - plot.left()) / qMax(1.0, plot.width());
    const qint64 targetTs = minTs + static_cast<qint64>(frac * static_cast<double>(maxTs - minTs));
    hoverAnchorTs_ = targetTs;
    hoverPos_ = pos;
    hovering_ = true;

    QStringList lines;
    lines.append(formatEpochShort(targetTs));
    for (int i = 0; i < int(series_.size()); ++i) {
        if (!isSeriesVisible(i) || series_.at(i).points.isEmpty())
            continue;
        const auto &pts = series_.at(i).points;
        int bestIdx = 0;
        qint64 bestDelta = std::numeric_limits<qint64>::max();
        for (int j = 0; j < int(pts.size()); ++j) {
            const qint64 d = std::abs(pts.at(j).epochMs - targetTs);
            if (d < bestDelta) {
                bestDelta = d;
                bestIdx = j;
            }
        }
        lines.append(QStringLiteral("%1: %2")
                         .arg(series_.at(i).name, formatMetricNumber(pts.at(bestIdx).value)));
    }
    hoveredTooltip_ = lines.join(QLatin1Char('\n'));
    update();
}

void TimeSeriesMetricChartWidget::mouseMoveEvent(QMouseEvent *event) {
    if (!event)
        return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    updateHoverAt(event->position());
#else
    updateHoverAt(event->localPos());
#endif
    QWidget::mouseMoveEvent(event);
}

void TimeSeriesMetricChartWidget::mousePressEvent(QMouseEvent *event) {
    if (event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPointF pt = event->position();
#else
        const QPointF pt = event->localPos();
#endif
        for (const LegendChip &chip : legendChips_) {
            if (chip.rect.contains(pt)) {
                setSeriesVisible(chip.seriesIndex, !isSeriesVisible(chip.seriesIndex));
                return;
            }
        }
    }
    QWidget::mousePressEvent(event);
}

void TimeSeriesMetricChartWidget::leaveEvent(QEvent *event) {
    hovering_ = false;
    hoveredTooltip_.clear();
    update();
    QWidget::leaveEvent(event);
}

void TimeSeriesMetricChartWidget::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QVector<QColor> palette = metricPalette(spec);

    painter.setPen(QPen(QColor(c.borderSubtle), 1.0));
    painter.setBrush(QColor(c.bgSurface));
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);

    const QRectF plot = plotRectForSize(size());
    legendChips_.clear();
    if (series_.isEmpty()) {
        painter.setPen(QColor(c.textMuted));
        painter.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("暂无时序指标数据")));
        return;
    }

    const QFont smallFont = quesail::ui::adjustedFont(painter.font(), -1.0, 9.0);
    painter.setFont(smallFont);

    // Interactive legend strip
    qreal lx = plot.left();
    const qreal ly = 10.0;
    for (int i = 0; i < int(series_.size()); ++i) {
        const bool vis = isSeriesVisible(i);
        const QColor col = palette.at(i % int(palette.size()));
        const QString name = series_.at(i).name;
        const int textW = painter.fontMetrics().horizontalAdvance(name) + 6;
        const QRectF chipRect(lx, ly - 2.0, 18.0 + textW, 20.0);
        if (chipRect.right() > width() - 10.0)
            break;
        legendChips_.append(LegendChip{i, chipRect});
        painter.setPen(Qt::NoPen);
        painter.setBrush(vis ? col : QColor(c.border));
        painter.drawRoundedRect(QRectF(lx, ly + 5.0, 11.0, 4.0), 2.0, 2.0);
        painter.setPen(vis ? QColor(c.textPrimary) : QColor(c.textMuted));
        painter.drawText(QRectF(lx + 15.0, ly - 2.0, textW, 18.0), Qt::AlignLeft | Qt::AlignVCenter, name);
        lx = chipRect.right() + 12.0;
    }

    qint64 minTs = std::numeric_limits<qint64>::max();
    qint64 maxTs = std::numeric_limits<qint64>::min();
    double minVal = std::numeric_limits<double>::infinity();
    double maxVal = -std::numeric_limits<double>::infinity();
    for (int i = 0; i < int(series_.size()); ++i) {
        if (!isSeriesVisible(i))
            continue;
        for (const auto &pt : series_.at(i).points) {
            minTs = std::min(minTs, pt.epochMs);
            maxTs = std::max(maxTs, pt.epochMs);
            minVal = std::min(minVal, pt.value);
            maxVal = std::max(maxVal, pt.value);
        }
    }

    if (!std::isfinite(minVal) || !std::isfinite(maxVal) || minTs > maxTs) {
        painter.setPen(QColor(c.textMuted));
        painter.drawText(plot, Qt::AlignCenter, quesail::trText(QStringLiteral("所有序列已隐藏，点击图例恢复显示")));
        return;
    }

    if (std::abs(maxVal - minVal) < 1e-9) {
        const double pad = std::abs(maxVal) > 1e-6 ? std::abs(maxVal) * 0.1 : 1.0;
        minVal -= pad;
        maxVal += pad;
    } else {
        const double pad = (maxVal - minVal) * 0.08;
        minVal -= pad;
        maxVal += pad;
    }
    const double valSpan = maxVal - minVal;
    const qint64 tsSpan = maxTs - minTs;

    // Y grid + ticks
    constexpr int kYTicks = 4;
    for (int t = 0; t <= kYTicks; ++t) {
        const double frac = static_cast<double>(t) / static_cast<double>(kYTicks);
        const qreal y = plot.bottom() - frac * plot.height();
        painter.setPen(QPen(QColor(c.borderSubtle), 1.0, t == 0 ? Qt::SolidLine : Qt::DashLine));
        painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        painter.setPen(QColor(c.textMuted));
        painter.drawText(QRectF(4.0, y - 9.0, plot.left() - 10.0, 18.0),
                         Qt::AlignRight | Qt::AlignVCenter,
                         formatMetricNumber(minVal + frac * valSpan));
    }

    // X ticks
    constexpr int kXTicks = 4;
    for (int t = 0; t <= kXTicks; ++t) {
        const double frac = static_cast<double>(t) / static_cast<double>(kXTicks);
        const qreal x = plot.left() + frac * plot.width();
        const qint64 ts = minTs + static_cast<qint64>(frac * static_cast<double>(tsSpan));
        painter.setPen(QPen(QColor(c.borderSubtle), 1.0, Qt::DotLine));
        painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
        painter.setPen(QColor(c.textMuted));
        painter.drawText(QRectF(x - 45.0, plot.bottom() + 6.0, 90.0, 18.0),
                         Qt::AlignCenter,
                         formatEpochShort(ts));
    }

    // Series lines
    for (int i = 0; i < int(series_.size()); ++i) {
        if (!isSeriesVisible(i) || series_.at(i).points.isEmpty())
            continue;
        const QColor col = palette.at(i % int(palette.size()));
        const auto &pts = series_.at(i).points;
        QPainterPath path;
        for (int j = 0; j < int(pts.size()); ++j) {
            const qreal x = tsSpan > 0
                ? plot.left() + (static_cast<double>(pts.at(j).epochMs - minTs) / static_cast<double>(tsSpan)) * plot.width()
                : plot.center().x();
            const qreal y = qBound(plot.top(),
                                   plot.bottom() - ((pts.at(j).value - minVal) / valSpan) * plot.height(),
                                   plot.bottom());
            if (j == 0)
                path.moveTo(x, y);
            else
                path.lineTo(x, y);
        }
        painter.setPen(QPen(col, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }

    // Hover crosshair & tooltip
    if (hovering_ && !hoveredTooltip_.isEmpty()) {
        const qreal crossX = tsSpan > 0
            ? plot.left() + (static_cast<double>(hoverAnchorTs_ - minTs) / static_cast<double>(tsSpan)) * plot.width()
            : plot.center().x();
        painter.setPen(QPen(QColor(c.textSecondary), 1.0, Qt::DashLine));
        painter.drawLine(QPointF(crossX, plot.top()), QPointF(crossX, plot.bottom()));

        const QRect bounds = painter.fontMetrics().boundingRect(
            QRect(0, 0, 260, 200), Qt::AlignLeft | Qt::TextWordWrap, hoveredTooltip_);
        const QSize tipSize(bounds.width() + 18, bounds.height() + 12);
        qreal bx = crossX + 12.0;
        if (bx + tipSize.width() > plot.right())
            bx = crossX - 12.0 - tipSize.width();
        bx = qMax(plot.left() + 4.0, bx);
        const qreal by = qBound(plot.top() + 4.0,
                                hoverPos_.y() - tipSize.height() * 0.5,
                                qMax(plot.top() + 4.0, plot.bottom() - tipSize.height() - 4.0));
        const QRectF tipRect(bx, by, tipSize.width(), tipSize.height());
        painter.setPen(QPen(QColor(c.border), 1.0));
        painter.setBrush(QColor(c.menuPopupBg));
        painter.drawRoundedRect(tipRect, 5.0, 5.0);
        painter.setPen(QColor(c.textPrimary));
        painter.drawText(tipRect.adjusted(9.0, 6.0, -9.0, -6.0),
                         Qt::AlignLeft | Qt::AlignVCenter,
                         hoveredTooltip_);
    }
}

// ---------------------------------------------------------------------------
// TimeSeriesOverlayDialog
// ---------------------------------------------------------------------------

TimeSeriesOverlayDialog::TimeSeriesOverlayDialog(quesail::DatabaseKind initialKind,
                                                 const QString &initialTarget,
                                                 ExecuteCallback onExecute,
                                                 QWidget *parent)
    : quesail::ui::Dialog(parent), onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("timeSeriesOverlayDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("时序多指标叠加与保留策略")));
    resize(900, 640);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("tsOverlayTabs"));
    tabs_->addTab(buildOverlayTab(), quesail::trText(QStringLiteral("多指标叠加图表")));
    tabs_->addTab(buildRetentionTab(), quesail::trText(QStringLiteral("保留策略 (Retention)")));
    root->addWidget(tabs_, 1);

    auto *footer = new QHBoxLayout();
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    footer->addStretch(1);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    if (engineSelect_) {
        const int idx = engineSelect_->findData(static_cast<int>(initialKind));
        if (idx >= 0)
            engineSelect_->setCurrentIndex(idx);
    }
    if (targetEdit_ && !initialTarget.trimmed().isEmpty())
        targetEdit_->setText(initialTarget.trimmed());

    setSeriesData(buildDefaultSampleSeries());
    updateRetentionSql();
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

TimeSeriesOverlayDialog::~TimeSeriesOverlayDialog() = default;

QWidget *TimeSeriesOverlayDialog::buildOverlayTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    legendHost_ = new QWidget(page);
    auto *legendRow = new QHBoxLayout(legendHost_);
    legendRow->setContentsMargins(0, 0, 0, 0);
    legendRow->setSpacing(10);
    legendRow->addStretch(1);
    layout->addWidget(legendHost_);

    chartWidget_ = new TimeSeriesMetricChartWidget(page);
    layout->addWidget(chartWidget_, 2);

    statsTable_ = new QTableWidget(0, 6, page);
    statsTable_->setObjectName(QStringLiteral("tsOverlayStatsTable"));
    statsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("指标序列")),
        quesail::trText(QStringLiteral("采样数")),
        QStringLiteral("Min"),
        QStringLiteral("Max"),
        QStringLiteral("Avg"),
        QStringLiteral("Last")
    });
    statsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    statsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    statsTable_->verticalHeader()->setVisible(false);
    statsTable_->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(statsTable_, 1);

    connect(chartWidget_, &TimeSeriesMetricChartWidget::seriesVisibilityChanged, this, [this](int idx, bool vis) {
        if (idx >= 0 && idx < int(legendChecks_.size()) && legendChecks_.at(idx))
            legendChecks_.at(idx)->setChecked(vis);
    });
    return page;
}

QWidget *TimeSeriesOverlayDialog::buildRetentionTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *formCard = new QFrame(page);
    formCard->setProperty("nosqlCard", true);
    auto *form = new QFormLayout(formCard);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(6);

    engineSelect_ = new Select(formCard);
    engineSelect_->setObjectName(QStringLiteral("tsRetentionEngineSelect"));
    engineSelect_->addItem(QStringLiteral("InfluxDB"), static_cast<int>(quesail::DatabaseKind::InfluxDb));
    engineSelect_->addItem(QStringLiteral("InfluxDB 3"), static_cast<int>(quesail::DatabaseKind::InfluxDb3));
    engineSelect_->addItem(QStringLiteral("TDengine"), static_cast<int>(quesail::DatabaseKind::Tdengine));
    engineSelect_->addItem(QStringLiteral("TimescaleDB"), static_cast<int>(quesail::DatabaseKind::TimescaleDb));
    engineSelect_->addItem(QStringLiteral("QuestDB"), static_cast<int>(quesail::DatabaseKind::QuestDb));
    engineSelect_->addItem(QStringLiteral("IoTDB"), static_cast<int>(quesail::DatabaseKind::IoTDb));
    engineSelect_->addItem(QStringLiteral("VictoriaMetrics"), static_cast<int>(quesail::DatabaseKind::VictoriaMetrics));

    targetEdit_ = new TextInput(QStringLiteral("metrics"), formCard);
    targetEdit_->setObjectName(QStringLiteral("tsRetentionTargetEdit"));
    daysSpin_ = new NumberInput(formCard);
    daysSpin_->setObjectName(QStringLiteral("tsRetentionDaysSpin"));
    daysSpin_->setRange(1, 36500);
    daysSpin_->setValue(30);

    form->addRow(quesail::trText(QStringLiteral("时序引擎")), engineSelect_);
    form->addRow(quesail::trText(QStringLiteral("目标库 / 表 / 路径")), targetEdit_);
    form->addRow(quesail::trText(QStringLiteral("保留天数")), daysSpin_);
    layout->addWidget(formCard);

    retentionSqlView_ = new MultiLineInput(page);
    retentionSqlView_->setObjectName(QStringLiteral("tsRetentionSqlView"));
    retentionSqlView_->setReadOnly(true);
    retentionSqlView_->setProperty("i18nSkip", true);
    layout->addWidget(retentionSqlView_, 1);

    auto *btnRow = new QHBoxLayout();
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制策略 SQL")), page);
    auto *execBtn = new PushButton(quesail::trText(QStringLiteral("执行策略")), page);
    execBtn->setProperty("primary", true);
    btnRow->addStretch(1);
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(execBtn);
    layout->addLayout(btnRow);

    connect(engineSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &TimeSeriesOverlayDialog::updateRetentionSql);
    connect(targetEdit_, &QLineEdit::textChanged, this, &TimeSeriesOverlayDialog::updateRetentionSql);
    connect(daysSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &TimeSeriesOverlayDialog::updateRetentionSql);
    connect(copyBtn, &QPushButton::clicked, this, [this] { copyText(retentionSqlPreview()); });
    connect(execBtn, &QPushButton::clicked, this, [this] {
        const QString sql = retentionSqlPreview();
        emit executeSqlRequested(sql);
        if (onExecute_)
            onExecute_(sql);
    });
    return page;
}

QString TimeSeriesOverlayDialog::retentionSqlPreview() const {
    return retentionSqlView_ ? retentionSqlView_->toPlainText() : QString();
}

void TimeSeriesOverlayDialog::setSeriesData(const QVector<quesail::TsSeries> &series) {
    if (chartWidget_)
        chartWidget_->setSeries(series);
    rebuildLegendCheckboxes();
    refreshStatsTable();
}

void TimeSeriesOverlayDialog::loadFromTable(const QVector<QString> &cols,
                                            const QVector<QVector<QString>> &rows) {
    setSeriesData(quesail::parseTimeSeriesMultiResult(cols, rows));
}

void TimeSeriesOverlayDialog::rebuildLegendCheckboxes() {
    if (!legendHost_ || !chartWidget_)
        return;
    for (CheckBox *chk : legendChecks_)
        delete chk;
    legendChecks_.clear();

    auto *row = qobject_cast<QHBoxLayout *>(legendHost_->layout());
    if (!row)
        return;
    const auto &series = chartWidget_->series();
    for (int i = 0; i < int(series.size()); ++i) {
        auto *chk = new CheckBox(series.at(i).name, legendHost_);
        chk->setChecked(chartWidget_->isSeriesVisible(i));
        chk->setProperty("i18nSkip", true);
        connect(chk, &QCheckBox::toggled, this, [this, i](bool checked) {
            if (chartWidget_)
                chartWidget_->setSeriesVisible(i, checked);
        });
        row->insertWidget(i, chk);
        legendChecks_.append(chk);
    }
}

void TimeSeriesOverlayDialog::refreshStatsTable() {
    if (!statsTable_ || !chartWidget_)
        return;
    const auto &series = chartWidget_->series();
    statsTable_->setRowCount(0);
    for (int i = 0; i < int(series.size()); ++i) {
        const quesail::TsSeriesStats st = quesail::computeSeriesStats(series.at(i));
        statsTable_->insertRow(i);
        statsTable_->setItem(i, 0, new QTableWidgetItem(series.at(i).name));
        statsTable_->setItem(i, 1, new QTableWidgetItem(QString::number(st.count)));
        statsTable_->setItem(i, 2, new QTableWidgetItem(formatMetricNumber(st.minValue)));
        statsTable_->setItem(i, 3, new QTableWidgetItem(formatMetricNumber(st.maxValue)));
        statsTable_->setItem(i, 4, new QTableWidgetItem(formatMetricNumber(st.avgValue)));
        statsTable_->setItem(i, 5, new QTableWidgetItem(formatMetricNumber(st.lastValue)));
    }
}

void TimeSeriesOverlayDialog::updateRetentionSql() {
    if (!retentionSqlView_ || !engineSelect_)
        return;
    const auto kind = static_cast<quesail::DatabaseKind>(engineSelect_->currentData().toInt());
    const QString target = targetEdit_ ? targetEdit_->text().trimmed() : QStringLiteral("metrics");
    const int days = daysSpin_ ? daysSpin_->value() : 30;
    retentionSqlView_->setPlainText(quesail::buildRetentionPolicySql(kind, target, days));
}

void TimeSeriesOverlayDialog::changeEvent(QEvent *event) {
    quesail::ui::Dialog::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange ||
                  event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::StyleChange)) {
        applyTheme();
    }
}

void TimeSeriesOverlayDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QFrame[nosqlCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }")
                      .arg(c.bgSurface, c.borderSubtle));
    if (chartWidget_)
        chartWidget_->refreshTheme();
}
