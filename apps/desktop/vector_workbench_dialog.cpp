// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "vector_workbench_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QScopeGuard>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace {
using namespace quesail::ui;

class ScoreBarDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        if (!painter)
            return;

        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;

        painter->save();
        if (option.state & QStyle::State_Selected)
            painter->fillRect(option.rect, QColor(c.bgSelected));
        else
            painter->fillRect(option.rect, QColor(c.bgSurface));

        const double score = index.data(Qt::UserRole).toDouble();
        const double ratio = qBound(0.0, score, 1.0);
        const QRectF barBounds = QRectF(option.rect).adjusted(6.0, 5.0, -6.0, -5.0);

        painter->setPen(QPen(QColor(c.borderSubtle), 1.0));
        painter->setBrush(QColor(c.bgSubtle));
        painter->drawRoundedRect(barBounds, 3.0, 3.0);

        if (ratio > 0.0) {
            QRectF fillRect = barBounds.adjusted(1.0, 1.0, -1.0, -1.0);
            fillRect.setWidth(fillRect.width() * ratio);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(c.accentSoft));
            painter->drawRoundedRect(fillRect, 2.0, 2.0);
        }

        painter->setPen(QColor(c.textPrimary));
        painter->setFont(quesail::ui::adjustedFont(option.font, 0.0, 9.0));
        painter->drawText(option.rect.adjusted(8, 0, -8, 0),
                          Qt::AlignCenter,
                          QString::number(score, 'f', 4));
        painter->restore();
    }
};

void configureMetricSelect(Select *select) {
    select->addItem(quesail::trText(QStringLiteral("Cosine（余弦相似度）")),
                    static_cast<int>(quesail::VectorMetric::Cosine));
    select->addItem(quesail::trText(QStringLiteral("Dot / IP（内积）")),
                    static_cast<int>(quesail::VectorMetric::Dot));
    select->addItem(quesail::trText(QStringLiteral("L2 / Euclid（欧氏距离）")),
                    static_cast<int>(quesail::VectorMetric::L2));
}

QString compactPayloadPreview(const QString &json) {
    QString s = json;
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s = s.simplified();
    if (s.size() > 96)
        return s.left(96);
    return s;
}

} // namespace

VectorWorkbenchDialog::VectorWorkbenchDialog(quesail::DatabaseKind initialKind,
                                             const QString &initialCollection,
                                             ExecuteCallback onExecute,
                                             QWidget *parent)
    : quesail::ui::Dialog(parent), onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("vectorWorkbenchDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("向量检索工作台")));
    resize(980, 680);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    auto *header = new QHBoxLayout();
    header->setSpacing(8);
    auto *engineLabel = new QLabel(quesail::trText(QStringLiteral("向量引擎")), this);
    header->addWidget(engineLabel);

    engineSelect_ = new Select(this);
    engineSelect_->setObjectName(QStringLiteral("vectorEngineSelect"));
    engineSelect_->addItem(QStringLiteral("Qdrant"), static_cast<int>(quesail::DatabaseKind::Qdrant));
    engineSelect_->addItem(QStringLiteral("Milvus"), static_cast<int>(quesail::DatabaseKind::Milvus));
    engineSelect_->addItem(QStringLiteral("Weaviate"), static_cast<int>(quesail::DatabaseKind::Weaviate));
    engineSelect_->addItem(QStringLiteral("ChromaDB"), static_cast<int>(quesail::DatabaseKind::ChromaDb));
    const int initIdx = engineSelect_->findData(static_cast<int>(initialKind));
    engineSelect_->setCurrentIndex(initIdx >= 0 ? initIdx : 0);
    header->addWidget(engineSelect_);
    header->addStretch(1);

    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);
    header->addWidget(closeBtn);
    root->addLayout(header);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("vectorWorkbenchTabs"));
    tabs_->addTab(buildSearchTab(), quesail::trText(QStringLiteral("相似度检索 (Top-K)")));
    tabs_->addTab(buildBatchUpsertTab(), quesail::trText(QStringLiteral("批量导入")));
    tabs_->addTab(buildCollectionIndexTab(), quesail::trText(QStringLiteral("集合索引")));
    root->addWidget(tabs_, 1);

    const QString coll = initialCollection.trimmed().isEmpty()
        ? QStringLiteral("documents")
        : initialCollection.trimmed();
    searchCollectionEdit_->setText(coll);
    upsertCollectionEdit_->setText(coll);
    idxCollectionEdit_->setText(coll);

    connect(engineSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        regenerateSearchCommand();
        regenerateUpsertCommand();
        regenerateIndexSummary();
    });

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateVectorDimensionCounter();
    regenerateSearchCommand();
    updateBatchValidation();
    regenerateUpsertCommand();
    regenerateIndexSummary();
}

VectorWorkbenchDialog::~VectorWorkbenchDialog() = default;

quesail::DatabaseKind VectorWorkbenchDialog::currentDatabaseKind() const {
    if (!engineSelect_)
        return quesail::DatabaseKind::Qdrant;
    return static_cast<quesail::DatabaseKind>(engineSelect_->currentData().toInt());
}

QString VectorWorkbenchDialog::searchCommandPreview() const {
    return searchCmdPreview_ ? searchCmdPreview_->toPlainText() : QString();
}

QString VectorWorkbenchDialog::upsertCommandPreview() const {
    return upsertCmdPreview_ ? upsertCmdPreview_->toPlainText() : QString();
}

QString VectorWorkbenchDialog::indexSummaryPreview() const {
    return idxSummaryView_ ? idxSummaryView_->toPlainText() : QString();
}

QWidget *VectorWorkbenchDialog::buildSearchTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *splitter = new QSplitter(Qt::Vertical, page);

    auto *topCard = new QFrame(splitter);
    topCard->setProperty("vectorCard", true);
    auto *form = new QFormLayout(topCard);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(6);

    auto *rowMeta = new QHBoxLayout();
    rowMeta->setSpacing(8);
    searchCollectionEdit_ = new TextInput(topCard);
    searchCollectionEdit_->setObjectName(QStringLiteral("vectorSearchCollection"));
    searchCollectionEdit_->setPlaceholderText(quesail::trText(QStringLiteral("集合名称")));
    rowMeta->addWidget(searchCollectionEdit_, 1);

    rowMeta->addWidget(new QLabel(QStringLiteral("Top-K"), topCard));
    topKSpin_ = new NumberInput(topCard);
    topKSpin_->setObjectName(QStringLiteral("vectorTopKSpin"));
    topKSpin_->setRange(1, 1000);
    topKSpin_->setValue(10);
    rowMeta->addWidget(topKSpin_);

    rowMeta->addWidget(new QLabel(quesail::trText(QStringLiteral("距离度量")), topCard));
    metricSelect_ = new Select(topCard);
    metricSelect_->setObjectName(QStringLiteral("vectorMetricSelect"));
    configureMetricSelect(metricSelect_);
    rowMeta->addWidget(metricSelect_);
    form->addRow(quesail::trText(QStringLiteral("集合与参数")), rowMeta);

    auto *vecHeader = new QHBoxLayout();
    vecHeader->addWidget(new QLabel(quesail::trText(QStringLiteral("逗号或 JSON 数组")), topCard));
    vecHeader->addStretch(1);
    vectorDimLabel_ = new QLabel(quesail::trText(QStringLiteral("维度: 0")), topCard);
    vectorDimLabel_->setObjectName(QStringLiteral("vectorDimLabel"));
    vectorDimLabel_->setProperty("i18nSkip", true);
    vecHeader->addWidget(vectorDimLabel_);
    form->addRow(quesail::trText(QStringLiteral("查询向量")), vecHeader);

    queryVectorEdit_ = new MultiLineInput(topCard);
    queryVectorEdit_->setObjectName(QStringLiteral("vectorQueryVectorEdit"));
    queryVectorEdit_->setMaximumHeight(64);
    queryVectorEdit_->setPlainText(QStringLiteral("[0.12, -0.34, 0.56, 0.78]"));
    form->addRow(QString(), queryVectorEdit_);

    queryTextEdit_ = new TextInput(topCard);
    queryTextEdit_->setObjectName(QStringLiteral("vectorQueryTextEdit"));
    queryTextEdit_->setPlaceholderText(quesail::trText(QStringLiteral("可选：用于 Weaviate / ChromaDB 文本检索")));
    form->addRow(quesail::trText(QStringLiteral("文本查询")), queryTextEdit_);

    filterJsonEdit_ = new MultiLineInput(topCard);
    filterJsonEdit_->setObjectName(QStringLiteral("vectorFilterJsonEdit"));
    filterJsonEdit_->setMaximumHeight(54);
    filterJsonEdit_->setPlaceholderText(QStringLiteral("{\"must\": [{\"key\": \"lang\", \"match\": {\"value\": \"zh\"}}]}"));
    form->addRow(quesail::trText(QStringLiteral("Payload 过滤 JSON")), filterJsonEdit_);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);
    auto *genBtn = new PushButton(quesail::trText(QStringLiteral("生成查询命令")), topCard);
    genBtn->setObjectName(QStringLiteral("vectorGenSearchCmdBtn"));
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制命令")), topCard);
    auto *execBtn = new PushButton(quesail::trText(QStringLiteral("执行检索")), topCard);
    execBtn->setObjectName(QStringLiteral("vectorExecSearchBtn"));
    execBtn->setProperty("primary", true);
    btnRow->addStretch(1);
    btnRow->addWidget(genBtn);
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(execBtn);
    form->addRow(QString(), btnRow);

    searchCmdPreview_ = new MultiLineInput(splitter);
    searchCmdPreview_->setObjectName(QStringLiteral("vectorSearchCmdPreview"));
    searchCmdPreview_->setReadOnly(true);
    searchCmdPreview_->setMaximumHeight(115);
    searchCmdPreview_->setProperty("i18nSkip", true);

    auto *resultSplit = new QSplitter(Qt::Horizontal, splitter);
    hitsTable_ = new QTableWidget(0, 4, resultSplit);
    hitsTable_->setObjectName(QStringLiteral("vectorHitsTable"));
    hitsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("排名")),
        QStringLiteral("ID"),
        quesail::trText(QStringLiteral("得分")),
        quesail::trText(QStringLiteral("Payload 摘要"))
    });
    hitsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    hitsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    hitsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    hitsTable_->verticalHeader()->setVisible(false);
    hitsTable_->horizontalHeader()->setStretchLastSection(true);
    hitsTable_->setColumnWidth(0, 56);
    hitsTable_->setColumnWidth(1, 140);
    hitsTable_->setColumnWidth(2, 130);
    hitsTable_->setItemDelegateForColumn(2, new ScoreBarDelegate(hitsTable_));

    hitPayloadView_ = new MultiLineInput(resultSplit);
    hitPayloadView_->setObjectName(QStringLiteral("vectorHitPayloadView"));
    hitPayloadView_->setReadOnly(true);
    hitPayloadView_->setProperty("i18nSkip", true);
    hitPayloadView_->setPlaceholderText(quesail::trText(QStringLiteral("点击左侧命中记录查看完整 JSON Payload")));

    resultSplit->setStretchFactor(0, 3);
    resultSplit->setStretchFactor(1, 2);

    splitter->addWidget(topCard);
    splitter->addWidget(searchCmdPreview_);
    splitter->addWidget(resultSplit);
    splitter->setStretchFactor(0, 2);
    splitter->setStretchFactor(1, 1);
    splitter->setStretchFactor(2, 2);
    layout->addWidget(splitter, 1);

    connect(queryVectorEdit_, &QPlainTextEdit::textChanged, this, [this] {
        updateVectorDimensionCounter();
        regenerateSearchCommand();
    });
    connect(searchCollectionEdit_, &QLineEdit::textChanged, this, &VectorWorkbenchDialog::regenerateSearchCommand);
    connect(queryTextEdit_, &QLineEdit::textChanged, this, &VectorWorkbenchDialog::regenerateSearchCommand);
    connect(filterJsonEdit_, &QPlainTextEdit::textChanged, this, &VectorWorkbenchDialog::regenerateSearchCommand);
    connect(topKSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &VectorWorkbenchDialog::regenerateSearchCommand);
    connect(metricSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &VectorWorkbenchDialog::regenerateSearchCommand);
    connect(genBtn, &QPushButton::clicked, this, &VectorWorkbenchDialog::regenerateSearchCommand);
    connect(copyBtn, &QPushButton::clicked, this, [this] { copyToClipboard(searchCommandPreview()); });
    connect(execBtn, &QPushButton::clicked, this, [this] {
        regenerateSearchCommand();
        emitExecute(searchCommandPreview());
    });
    connect(hitsTable_, &QTableWidget::itemSelectionChanged, this, &VectorWorkbenchDialog::showSelectedHitPayload);

    return page;
}

QWidget *VectorWorkbenchDialog::buildBatchUpsertTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *topRow = new QHBoxLayout();
    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("目标集合")), page));
    upsertCollectionEdit_ = new TextInput(page);
    upsertCollectionEdit_->setObjectName(QStringLiteral("vectorUpsertCollection"));
    topRow->addWidget(upsertCollectionEdit_, 1);

    batchStatusLabel_ = new QLabel(page);
    batchStatusLabel_->setObjectName(QStringLiteral("vectorBatchStatusLabel"));
    batchStatusLabel_->setProperty("i18nSkip", true);
    topRow->addWidget(batchStatusLabel_);
    layout->addLayout(topRow);

    auto *splitter = new QSplitter(Qt::Vertical, page);
    pointsJsonEdit_ = new MultiLineInput(splitter);
    pointsJsonEdit_->setObjectName(QStringLiteral("vectorPointsJsonEdit"));
    pointsJsonEdit_->setProperty("i18nSkip", true);
    pointsJsonEdit_->setPlainText(QStringLiteral(
        "[\n"
        "  {\n"
        "    \"id\": \"doc_1\",\n"
        "    \"vector\": [0.12, -0.34, 0.56, 0.78],\n"
        "    \"payload\": {\"title\": \"Quesail Intro\", \"lang\": \"zh\"}\n"
        "  }\n"
        "]"));

    upsertCmdPreview_ = new MultiLineInput(splitter);
    upsertCmdPreview_->setObjectName(QStringLiteral("vectorUpsertCmdPreview"));
    upsertCmdPreview_->setReadOnly(true);
    upsertCmdPreview_->setProperty("i18nSkip", true);

    splitter->addWidget(pointsJsonEdit_);
    splitter->addWidget(upsertCmdPreview_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);

    auto *btnRow = new QHBoxLayout();
    auto *validateBtn = new PushButton(quesail::trText(QStringLiteral("校验并生成命令")), page);
    validateBtn->setObjectName(QStringLiteral("vectorValidateUpsertBtn"));
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制命令")), page);
    auto *execBtn = new PushButton(quesail::trText(QStringLiteral("执行导入")), page);
    execBtn->setObjectName(QStringLiteral("vectorExecUpsertBtn"));
    execBtn->setProperty("primary", true);
    btnRow->addStretch(1);
    btnRow->addWidget(validateBtn);
    btnRow->addWidget(copyBtn);
    btnRow->addWidget(execBtn);
    layout->addLayout(btnRow);

    connect(pointsJsonEdit_, &QPlainTextEdit::textChanged, this, [this] {
        updateBatchValidation();
        regenerateUpsertCommand();
    });
    connect(upsertCollectionEdit_, &QLineEdit::textChanged, this, &VectorWorkbenchDialog::regenerateUpsertCommand);
    connect(validateBtn, &QPushButton::clicked, this, [this] {
        updateBatchValidation();
        regenerateUpsertCommand();
    });
    connect(copyBtn, &QPushButton::clicked, this, [this] { copyToClipboard(upsertCommandPreview()); });
    connect(execBtn, &QPushButton::clicked, this, [this] {
        regenerateUpsertCommand();
        if (!upsertCommandPreview().isEmpty())
            emitExecute(upsertCommandPreview());
    });

    return page;
}

QWidget *VectorWorkbenchDialog::buildCollectionIndexTab() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *formCard = new QFrame(page);
    formCard->setProperty("vectorCard", true);
    auto *form = new QFormLayout(formCard);
    form->setContentsMargins(10, 8, 10, 8);
    form->setSpacing(6);

    idxCollectionEdit_ = new TextInput(formCard);
    idxDimsSpin_ = new NumberInput(formCard);
    idxDimsSpin_->setRange(1, 65536);
    idxDimsSpin_->setValue(1536);
    idxMetricSelect_ = new Select(formCard);
    configureMetricSelect(idxMetricSelect_);
    idxMSpin_ = new NumberInput(formCard);
    idxMSpin_->setRange(4, 128);
    idxMSpin_->setValue(16);
    idxEfSpin_ = new NumberInput(formCard);
    idxEfSpin_->setRange(16, 2000);
    idxEfSpin_->setValue(100);

    form->addRow(quesail::trText(QStringLiteral("集合名称")), idxCollectionEdit_);
    form->addRow(quesail::trText(QStringLiteral("向量维度")), idxDimsSpin_);
    form->addRow(quesail::trText(QStringLiteral("距离度量")), idxMetricSelect_);
    form->addRow(QStringLiteral("HNSW M"), idxMSpin_);
    form->addRow(QStringLiteral("HNSW efConstruction"), idxEfSpin_);
    layout->addWidget(formCard);

    idxSummaryView_ = new MultiLineInput(page);
    idxSummaryView_->setObjectName(QStringLiteral("vectorIndexSummaryView"));
    idxSummaryView_->setReadOnly(true);
    idxSummaryView_->setProperty("i18nSkip", true);
    layout->addWidget(idxSummaryView_, 1);

    connect(idxCollectionEdit_, &QLineEdit::textChanged, this, &VectorWorkbenchDialog::regenerateIndexSummary);
    connect(idxDimsSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &VectorWorkbenchDialog::regenerateIndexSummary);
    connect(idxMetricSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &VectorWorkbenchDialog::regenerateIndexSummary);
    connect(idxMSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &VectorWorkbenchDialog::regenerateIndexSummary);
    connect(idxEfSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, &VectorWorkbenchDialog::regenerateIndexSummary);

    return page;
}

void VectorWorkbenchDialog::updateVectorDimensionCounter() {
    if (!vectorDimLabel_ || !queryVectorEdit_)
        return;
    QString err;
    const QVector<double> vec = quesail::parseVectorVectorText(queryVectorEdit_->toPlainText(), &err);
    if (!err.isEmpty()) {
        vectorDimLabel_->setText(quesail::trText(QStringLiteral("格式错误: %1")).arg(err));
    } else {
        vectorDimLabel_->setText(quesail::trText(QStringLiteral("维度: %1")).arg(int(vec.size())));
        if (idxDimsSpin_ && !vec.isEmpty())
            idxDimsSpin_->setValue(int(vec.size()));
    }
}

void VectorWorkbenchDialog::regenerateSearchCommand() {
    if (!searchCmdPreview_)
        return;
    quesail::VectorSearchRequest req;
    req.collection = searchCollectionEdit_ ? searchCollectionEdit_->text().trimmed() : QStringLiteral("documents");
    QString err;
    if (queryVectorEdit_)
        req.queryVector = quesail::parseVectorVectorText(queryVectorEdit_->toPlainText(), &err);
    req.queryText = queryTextEdit_ ? queryTextEdit_->text().trimmed() : QString();
    req.topK = topKSpin_ ? topKSpin_->value() : 10;
    req.metric = metricSelect_
        ? static_cast<quesail::VectorMetric>(metricSelect_->currentData().toInt())
        : quesail::VectorMetric::Cosine;
    req.payloadFilterJson = filterJsonEdit_ ? filterJsonEdit_->toPlainText().trimmed() : QString();
    searchCmdPreview_->setPlainText(quesail::buildVectorSearchCommand(currentDatabaseKind(), req));
}

void VectorWorkbenchDialog::updateBatchValidation() {
    if (!batchStatusLabel_ || !pointsJsonEdit_)
        return;
    const quesail::VectorBatchValidation check = quesail::validateVectorPointsJson(pointsJsonEdit_->toPlainText());
    if (check.valid) {
        batchStatusLabel_->setText(
            quesail::trText(QStringLiteral("有效：%1 条记录，%2 维"))
                .arg(check.itemCount)
                .arg(check.vectorDims));
    } else {
        batchStatusLabel_->setText(check.error);
    }
}

void VectorWorkbenchDialog::regenerateUpsertCommand() {
    if (!upsertCmdPreview_ || !pointsJsonEdit_)
        return;
    QString err;
    const QString cmd = quesail::buildVectorBatchUpsertCommand(
        currentDatabaseKind(),
        upsertCollectionEdit_ ? upsertCollectionEdit_->text().trimmed() : QStringLiteral("documents"),
        pointsJsonEdit_->toPlainText(),
        &err);
    upsertCmdPreview_->setPlainText(err.isEmpty() ? cmd : err);
}

void VectorWorkbenchDialog::regenerateIndexSummary() {
    if (!idxSummaryView_)
        return;
    const auto metric = idxMetricSelect_
        ? static_cast<quesail::VectorMetric>(idxMetricSelect_->currentData().toInt())
        : quesail::VectorMetric::Cosine;
    idxSummaryView_->setPlainText(quesail::buildVectorCollectionIndexSummary(
        currentDatabaseKind(),
        idxCollectionEdit_ ? idxCollectionEdit_->text().trimmed() : QStringLiteral("documents"),
        metric,
        idxDimsSpin_ ? idxDimsSpin_->value() : 1536,
        idxMSpin_ ? idxMSpin_->value() : 16,
        idxEfSpin_ ? idxEfSpin_->value() : 100));
}

void VectorWorkbenchDialog::setSearchHits(const QVector<quesail::VectorSearchHit> &hits) {
    hits_ = hits;
    if (!hitsTable_)
        return;
    hitsTable_->setRowCount(0);
    for (int i = 0; i < int(hits_.size()); ++i) {
        const auto &hit = hits_.at(i);
        hitsTable_->insertRow(i);
        auto *rankItem = new QTableWidgetItem(QString::number(i + 1));
        rankItem->setTextAlignment(Qt::AlignCenter);
        hitsTable_->setItem(i, 0, rankItem);
        hitsTable_->setItem(i, 1, new QTableWidgetItem(hit.id));
        auto *scoreItem = new QTableWidgetItem(QString::number(hit.score, 'f', 4));
        scoreItem->setData(Qt::UserRole, hit.score);
        hitsTable_->setItem(i, 2, scoreItem);
        hitsTable_->setItem(i, 3, new QTableWidgetItem(compactPayloadPreview(hit.payloadJson)));
    }
    if (!hits_.isEmpty())
        hitsTable_->selectRow(0);
    else if (hitPayloadView_)
        hitPayloadView_->clear();
}

bool VectorWorkbenchDialog::setSearchResponseJson(const QByteArray &json, QString *error) {
    const QVector<quesail::VectorSearchHit> parsed =
        quesail::parseVectorSearchHits(currentDatabaseKind(), json, error);
    if (error && !error->isEmpty())
        return false;
    setSearchHits(parsed);
    return true;
}

void VectorWorkbenchDialog::showSelectedHitPayload() {
    if (!hitsTable_ || !hitPayloadView_)
        return;
    const int row = hitsTable_->currentRow();
    if (row < 0 || row >= int(hits_.size())) {
        hitPayloadView_->clear();
        return;
    }
    hitPayloadView_->setPlainText(hits_.at(row).payloadJson);
}

void VectorWorkbenchDialog::emitExecute(const QString &command) {
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty())
        return;
    emit executeCommandRequested(trimmed);
    if (onExecute_)
        onExecute_(trimmed);
}

void VectorWorkbenchDialog::copyToClipboard(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return;
    if (auto *cb = QApplication::clipboard())
        cb->setText(trimmed);
}

void VectorWorkbenchDialog::changeEvent(QEvent *event) {
    quesail::ui::Dialog::changeEvent(event);
    if (!event)
        return;
    const auto type = event->type();
    if (type == QEvent::PaletteChange || type == QEvent::ApplicationPaletteChange ||
        type == QEvent::StyleChange) {
        applyTheme();
    }
}

void VectorWorkbenchDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QFrame[vectorCard=\"true\"] { background:%1; border:1px solid %2; border-radius:6px; }"
        "QLabel#vectorDimLabel, QLabel#vectorBatchStatusLabel { color:%3; }")
                      .arg(c.bgSurface, c.borderSubtle, c.textSecondary));
    if (hitsTable_)
        hitsTable_->viewport()->update();
}
