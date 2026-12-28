#include "cell_inspector_drawer.hpp"
#include "cell_inspector_smart_tabs.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "search_highlights.hpp"
#include "export_paths.hpp"
#include "hex_viewer.hpp"
#include "schema_payload_preview_widget.hpp"
#include "json_code_view.hpp"
#include "structured_code_view.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTableView>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <cmath>

namespace quesail::ui {
namespace {

constexpr int kMaxTransposePreviewBytes = 4096;
constexpr int kMaxTableCellDisplayChars = 256;
constexpr int kMaxCopyChars = 2 * 1024 * 1024;
constexpr int kMaxJsonParseBytes = 4 * 1024 * 1024;
constexpr int kMaxJsonTreeNodes = 4096;
constexpr int kMaxJsonTreeDepth = 32;
constexpr int kMaxJsonNodeDisplayChars = 512;
constexpr int kJsonAutoExpandTwoLevelsLimit = 64;
constexpr int kJsonAutoExpandOneLevelLimit = 256;
constexpr int kColumnIndexRole = Qt::UserRole + 1;
constexpr int kJsonPathStepRole = Qt::UserRole + 2;
constexpr int kJsonIsArrayIndexRole = Qt::UserRole + 3;
constexpr int kJsonIsNoteRole = Qt::UserRole + 4;

struct JsonTreeBuildState {
    int nodeCount = 0;
    bool truncatedByNodes = false;
    bool truncatedByDepth = false;
};

QString formatJsonNumber(double number) {
    if (std::isfinite(number) && std::trunc(number) == number &&
        number >= -9007199254740991.0 && number <= 9007199254740991.0) {
        return QString::number(static_cast<qint64>(number));
    }
    return QString::number(number, 'g', 15);
}

QString boundedJsonDisplayString(const QString &raw) {
    QString text = raw;
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\t'), QLatin1Char(' '));
    if (text.size() > kMaxJsonNodeDisplayChars)
        text = text.left(kMaxJsonNodeDisplayChars);
    return text;
}

QTreeWidgetItem *makeJsonTruncationNoteItem(const QString &reason) {
    auto *note = new QTreeWidgetItem(
        {QStringLiteral("(已截断)"), QStringLiteral("提示"), reason});
    note->setData(0, kJsonIsNoteRole, true);
    return note;
}

void describeJsonValue(const QJsonValue &val, QString &typeOut, QString &displayOut) {
    switch (val.type()) {
    case QJsonValue::Object: {
        const int count = val.toObject().size();
        typeOut = QStringLiteral("对象");
        displayOut = quesail::trText(QStringLiteral("{ %1 个键 }")).arg(count);
        break;
    }
    case QJsonValue::Array: {
        const int count = val.toArray().size();
        typeOut = QStringLiteral("数组");
        displayOut = quesail::trText(QStringLiteral("[ %1 项 ]")).arg(count);
        break;
    }
    case QJsonValue::String:
        typeOut = QStringLiteral("字符串");
        displayOut = boundedJsonDisplayString(val.toString());
        break;
    case QJsonValue::Double:
        typeOut = QStringLiteral("数字");
        displayOut = formatJsonNumber(val.toDouble());
        break;
    case QJsonValue::Bool:
        typeOut = QStringLiteral("布尔");
        displayOut = val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        break;
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        typeOut = QStringLiteral("null");
        displayOut = QStringLiteral("null");
        break;
    }
}

void appendJsonChildren(QTreeWidget *tree,
                        QTreeWidgetItem *parentItem,
                        const QJsonValue &container,
                        int depth,
                        JsonTreeBuildState &state) {
    auto appendEntry = [&](const QString &label,
                           const QJsonValue &childVal,
                           bool isArrayIndex,
                           const QVariant &stepData) -> bool {
        if (state.nodeCount >= kMaxJsonTreeNodes) {
            state.truncatedByNodes = true;
            return false;
        }
        QString typeText;
        QString displayText;
        describeJsonValue(childVal, typeText, displayText);

        auto *item = new QTreeWidgetItem({label, typeText, displayText});
        item->setData(0, kJsonPathStepRole, stepData);
        item->setData(0, kJsonIsArrayIndexRole, isArrayIndex);
        if (childVal.isString() && childVal.toString().size() > kMaxJsonNodeDisplayChars)
            item->setToolTip(2, childVal.toString().left(2048));

        if (parentItem)
            parentItem->addChild(item);
        else
            tree->addTopLevelItem(item);
        ++state.nodeCount;

        if (childVal.isObject() || childVal.isArray()) {
            const bool hasEntries = childVal.isObject() ? !childVal.toObject().isEmpty()
                                                        : !childVal.toArray().isEmpty();
            if (hasEntries) {
                if (depth + 1 >= kMaxJsonTreeDepth) {
                    state.truncatedByDepth = true;
                    item->addChild(makeJsonTruncationNoteItem(
                        quesail::trText(QStringLiteral("嵌套深度超过上限 %1 层")).arg(kMaxJsonTreeDepth)));
                } else {
                    appendJsonChildren(tree, item, childVal, depth + 1, state);
                }
            }
        }
        return !state.truncatedByNodes;
    };

    if (container.isObject()) {
        const QJsonObject obj = container.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (!appendEntry(it.key(), it.value(), false, it.key()))
                break;
        }
    } else if (container.isArray()) {
        const QJsonArray arr = container.toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (!appendEntry(QStringLiteral("[%1]").arg(i), arr.at(i), true, i))
                break;
        }
    }
}

QString boundedCopyValueText(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray hex = value.toByteArray().toHex();
        return QString::fromLatin1(hex.left(kMaxCopyChars));
    }
    QString text = value.toString();
    if (text.size() > kMaxCopyChars)
        text.truncate(kMaxCopyChars);
    return text;
}

QJsonValue variantToJsonValue(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue(QJsonValue::Null);
    const int type = value.userType();
    if (type == QMetaType::QByteArray)
        return QString::fromLatin1(value.toByteArray().toHex());
    if ((type == QMetaType::LongLong &&
         (value.toLongLong() > 9007199254740991LL || value.toLongLong() < -9007199254740991LL)) ||
        type == QMetaType::ULongLong) {
        return value.toString();
    }
    return QJsonValue::fromVariant(value);
}

QString singleLineCellPreview(const QVariant &value, const CellInspection &inspection) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::QByteArray)
        return inspection.summary;
    QString text = value.toString();
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\t'), QLatin1Char(' '));
    if (text.size() > kMaxTableCellDisplayChars)
        text = text.left(kMaxTableCellDisplayChars);
    return text;
}

class OfflineHtmlBrowser final : public QTextBrowser {
public:
    using QTextBrowser::QTextBrowser;
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

} // namespace

CellInspectorDrawer::CellInspectorDrawer(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("cellInspectorDrawer"));

    auto *outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(4, 4, 4, 4);
    outerLayout->setSpacing(0);

    auto *card = new QFrame(this);
    card->setObjectName(QStringLiteral("cellInspectorCard"));
    styleCardPanel(card, currentThemeMode());
    outerLayout->addWidget(card);

    auto *rootLayout = new QVBoxLayout(card);
    rootLayout->setContentsMargins(8, 8, 8, 8);
    rootLayout->setSpacing(6);

    // Compact header bar
    auto *headerLayout = new QHBoxLayout();
    headerLayout->setContentsMargins(0, 0, 0, 0);
    headerLayout->setSpacing(6);

    rowSummaryBadge_ = makeBadgeLabel(QStringLiteral("未选中行"), QStringLiteral("neutral"), card);
    rowSummaryBadge_->setObjectName(QStringLiteral("cellInspectorSummaryBadge"));
    headerLayout->addWidget(rowSummaryBadge_);
    headerLayout->addStretch(1);

    closeButton_ = new Button(QStringLiteral("关闭"), QStringLiteral("cellInspectorClose"), card);
    headerLayout->addWidget(closeButton_);
    connect(closeButton_, &QToolButton::clicked, this, [this] {
        hide();
        emit closeRequested();
    });
    rootLayout->addLayout(headerLayout);

    // Two-tab body: 行转列 & 内容检视
    tabs_ = new QTabWidget(card);
    tabs_->setObjectName(QStringLiteral("cellInspectorTabs"));
    rootLayout->addWidget(tabs_, 1);

    // Tab 1: 行转列
    auto *transposeTab = new QWidget(tabs_);
    auto *transposeLayout = new QVBoxLayout(transposeTab);
    transposeLayout->setContentsMargins(6, 6, 6, 6);
    transposeLayout->setSpacing(6);

    filterInput_ = new TextInput(transposeTab);
    filterInput_->setObjectName(QStringLiteral("cellInspectorFilter"));
    filterInput_->setPlaceholderText(QStringLiteral("搜索字段名、值或注释"));
    filterInput_->setClearButtonEnabled(true);
    transposeLayout->addWidget(filterInput_);

    transposeModel_ = new QStandardItemModel(0, 4, transposeTab);
    transposeModel_->setHorizontalHeaderLabels(
        {QStringLiteral("字段名"), QStringLiteral("值"), QStringLiteral("类型"), QStringLiteral("注释")});

    filterModel_ = new QSortFilterProxyModel(transposeTab);
    filterModel_->setSourceModel(transposeModel_);
    filterModel_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    filterModel_->setFilterKeyColumn(-1);

    transposeTable_ = new QTableView(transposeTab);
    transposeTable_->setObjectName(QStringLiteral("cellInspectorTransposeTable"));
    transposeTable_->setModel(filterModel_);
    bindViewSearchHighlight(transposeTable_, filterInput_);
    transposeTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    transposeTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    transposeTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    transposeTable_->setAlternatingRowColors(true);
    transposeTable_->setWordWrap(false);
    transposeTable_->verticalHeader()->setVisible(false);
    transposeTable_->verticalHeader()->setDefaultSectionSize(24);
    transposeTable_->horizontalHeader()->setStretchLastSection(true);
    transposeTable_->setColumnWidth(0, 115);
    transposeTable_->setColumnWidth(1, 135);
    transposeTable_->setColumnWidth(2, 90);
    transposeLayout->addWidget(transposeTable_, 1);

    auto *transposeActions = new QHBoxLayout();
    transposeActions->setContentsMargins(0, 0, 0, 0);
    transposeActions->setSpacing(4);
    copyFieldButton_ = new Button(QStringLiteral("复制字段名"), QStringLiteral("copyFieldName"), transposeTab);
    copyValueButton_ = new Button(QStringLiteral("复制值"), QStringLiteral("copyFieldValue"), transposeTab);
    copyRowJsonButton_ = new Button(QStringLiteral("复制整行 JSON"), QStringLiteral("copyRowJson"), transposeTab);
    transposeActions->addWidget(copyFieldButton_);
    transposeActions->addWidget(copyValueButton_);
    transposeActions->addWidget(copyRowJsonButton_);
    transposeActions->addStretch(1);
    transposeLayout->addLayout(transposeActions);

    tabs_->addTab(transposeTab, QStringLiteral("行转列"));

    // Tab 2: 内容检视
    auto *inspectTab = new QWidget(tabs_);
    auto *inspectLayout = new QVBoxLayout(inspectTab);
    inspectLayout->setContentsMargins(6, 6, 6, 6);
    inspectLayout->setSpacing(6);

    auto *inspectMetaRow = new QHBoxLayout();
    inspectMetaRow->setContentsMargins(0, 0, 0, 0);
    inspectMetaRow->setSpacing(6);

    kindBadge_ = makeBadgeLabel(QStringLiteral("无内容"), QStringLiteral("neutral"), inspectTab);
    kindBadge_->setObjectName(QStringLiteral("cellInspectorKindBadge"));
    fieldTitleLabel_ = new QLabel(inspectTab);
    fieldTitleLabel_->setObjectName(QStringLiteral("cellInspectorFieldTitle"));
    fieldTitleLabel_->setTextFormat(Qt::PlainText);
    metaLabel_ = new QLabel(inspectTab);
    metaLabel_->setObjectName(QStringLiteral("muted"));
    metaLabel_->setTextFormat(Qt::PlainText);
    copyFormattedButton_ = new Button(QStringLiteral("复制格式化内容"), QStringLiteral("copyFormattedCell"), inspectTab);
    exportFileButton_ = new Button(QStringLiteral("导出文件"), QStringLiteral("cellInspectorExportFile"), inspectTab);
    exportFileButton_->setEnabled(false);

    previewFormatSelect_ = new Select(inspectTab);
    previewFormatSelect_->setObjectName(QStringLiteral("cellInspectorFormatSelect"));
    previewFormatSelect_->addItem(QStringLiteral("纯文本"), int(StructuredCodeFormat::Plain));
    previewFormatSelect_->addItem(QStringLiteral("JSON"), int(StructuredCodeFormat::Json));
    previewFormatSelect_->addItem(QStringLiteral("XML"), int(StructuredCodeFormat::Xml));
    previewFormatSelect_->addItem(QStringLiteral("YAML"), int(StructuredCodeFormat::Yaml));
    previewFormatSelect_->addItem(QStringLiteral("TOML"), int(StructuredCodeFormat::Toml));
    previewFormatSelect_->addItem(QStringLiteral("Properties"), int(StructuredCodeFormat::Properties));

    inspectMetaRow->addWidget(kindBadge_);
    inspectMetaRow->addWidget(fieldTitleLabel_);
    inspectMetaRow->addWidget(metaLabel_, 1);
    inspectMetaRow->addWidget(previewFormatSelect_);
    inspectMetaRow->addWidget(copyFormattedButton_);
    inspectMetaRow->addWidget(exportFileButton_);
    inspectLayout->addLayout(inspectMetaRow);

    imagePreviewLabel_ = new QLabel(inspectTab);
    imagePreviewLabel_->setObjectName(QStringLiteral("cellInspectorImagePreview"));
    imagePreviewLabel_->setAlignment(Qt::AlignCenter);
    imagePreviewLabel_->setMinimumHeight(80);
    imagePreviewLabel_->setMaximumHeight(200);
    imagePreviewLabel_->hide();
    inspectLayout->addWidget(imagePreviewLabel_);

    previewJsonToolbar_ = new QWidget(inspectTab);
    previewJsonToolbar_->setObjectName(QStringLiteral("cellInspectorJsonToolbar"));
    auto *jsonToolLayout = new QHBoxLayout(previewJsonToolbar_);
    quesail::ui::compactToolbarRow(jsonToolLayout, 0, 0, 0);
    formatJsonButton_ = new Button(QStringLiteral("格式化"), QStringLiteral("cellInspectorJsonFormat"),
                                   quesail::ui::QuickActionIcon::Format, previewJsonToolbar_);
    minifyJsonButton_ = new Button(QStringLiteral("压缩"), QStringLiteral("cellInspectorJsonMinify"),
                                   quesail::ui::QuickActionIcon::Outdent, previewJsonToolbar_);
    foldJsonButton_ = new Button(QStringLiteral("折叠全部"), QStringLiteral("cellInspectorJsonFoldAll"),
                                 quesail::ui::QuickActionIcon::Fold, previewJsonToolbar_);
    unfoldJsonButton_ = new Button(QStringLiteral("展开全部"), QStringLiteral("cellInspectorJsonUnfoldAll"),
                                   quesail::ui::QuickActionIcon::Unfold, previewJsonToolbar_);
    jsonToolLayout->addWidget(formatJsonButton_);
    jsonToolLayout->addWidget(minifyJsonButton_);
    jsonToolLayout->addWidget(foldJsonButton_);
    jsonToolLayout->addWidget(unfoldJsonButton_);
    jsonToolLayout->addStretch(1);
    previewJsonToolbar_->hide();
    inspectLayout->addWidget(previewJsonToolbar_);

    previewEdit_ = new quesail::ui::StructuredCodeEdit(inspectTab);
    previewEdit_->setObjectName(QStringLiteral("cellInspectorPreviewEdit"));
    previewEdit_->setReadOnly(true);
    previewEdit_->setFormat(StructuredCodeFormat::Plain);
    previewEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    inspectLayout->addWidget(previewEdit_, 1);

    connect(formatJsonButton_, &QAbstractButton::clicked, this, [this] {
        if (previewEdit_->formatContent())
            currentFormattedText_ = previewEdit_->toPlainText();
    });
    connect(minifyJsonButton_, &QAbstractButton::clicked, this, [this] {
        if (previewEdit_->minifyContent())
            currentFormattedText_ = previewEdit_->toPlainText();
    });
    connect(foldJsonButton_, &QAbstractButton::clicked, this, [this] { previewEdit_->foldAll(); });
    connect(unfoldJsonButton_, &QAbstractButton::clicked, this, [this] { previewEdit_->unfoldAll(); });
    connect(previewFormatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0)
            return;
        const auto fmt = static_cast<StructuredCodeFormat>(previewFormatSelect_->itemData(idx).toInt());
        applyStructuredFormatSelection(fmt, fmt != StructuredCodeFormat::Plain);
    });

    tabs_->addTab(inspectTab, QStringLiteral("内容检视"));

    // Tab 3: JSON 结构树
    auto *jsonTab = new QWidget(tabs_);
    auto *jsonLayout = new QVBoxLayout(jsonTab);
    jsonLayout->setContentsMargins(6, 6, 6, 6);
    jsonLayout->setSpacing(6);

    auto *jsonToolbar = new QHBoxLayout();
    jsonToolbar->setContentsMargins(0, 0, 0, 0);
    jsonToolbar->setSpacing(4);

    expandJsonButton_ = new Button(QStringLiteral("展开全部"), QStringLiteral("expandJsonTree"), jsonTab);
    collapseJsonButton_ = new Button(QStringLiteral("折叠全部"), QStringLiteral("collapseJsonTree"), jsonTab);
    copyJsonNodeButton_ = new Button(QStringLiteral("复制节点值"), QStringLiteral("copyJsonNodeValue"), jsonTab);
    jsonMetaLabel_ = new QLabel(jsonTab);
    jsonMetaLabel_->setObjectName(QStringLiteral("muted"));
    jsonMetaLabel_->setTextFormat(Qt::PlainText);

    jsonToolbar->addWidget(expandJsonButton_);
    jsonToolbar->addWidget(collapseJsonButton_);
    jsonToolbar->addWidget(copyJsonNodeButton_);
    jsonToolbar->addStretch(1);
    jsonToolbar->addWidget(jsonMetaLabel_);
    jsonLayout->addLayout(jsonToolbar);

    jsonTree_ = new QTreeWidget(jsonTab);
    jsonTree_->setObjectName(QStringLiteral("cellInspectorJsonTree"));
    jsonTree_->setColumnCount(3);
    jsonTree_->setHeaderLabels(
        {QStringLiteral("键 / 索引"), QStringLiteral("类型"), QStringLiteral("值")});
    jsonTree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    jsonTree_->setSelectionMode(QAbstractItemView::SingleSelection);
    jsonTree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    jsonTree_->setAlternatingRowColors(true);
    jsonTree_->setUniformRowHeights(true);
    jsonTree_->setRootIsDecorated(true);
    jsonTree_->setIndentation(16);
    jsonTree_->header()->setStretchLastSection(true);
    jsonTree_->setColumnWidth(0, 150);
    jsonTree_->setColumnWidth(1, 72);
    jsonLayout->addWidget(jsonTree_, 1);

    jsonTabIndex_ = tabs_->addTab(jsonTab, QStringLiteral("JSON 结构树"));
    tabs_->setTabEnabled(jsonTabIndex_, false);

    // Tab 4: 离线 HTML 预览
    htmlPreview_ = new OfflineHtmlBrowser(tabs_);
    htmlPreview_->setObjectName(QStringLiteral("cellInspectorHtmlPreview"));
    htmlPreview_->setReadOnly(true);
    htmlPreview_->setOpenLinks(false);
    htmlPreview_->setOpenExternalLinks(false);
    htmlTabIndex_ = tabs_->addTab(htmlPreview_, QStringLiteral("HTML 预览"));
    tabs_->setTabVisible(htmlTabIndex_, false);

    // Tab 5: Hex 三栏视图
    hexViewer_ = new quesail::ui::HexViewerWidget(tabs_);
    hexViewer_->setObjectName(QStringLiteral("cellInspectorHexViewer"));
    hexTabIndex_ = tabs_->addTab(hexViewer_, QStringLiteral("Hex 视图"));
    tabs_->setTabVisible(hexTabIndex_, false);

    // Tab 5b: Schema 二进制载荷解码（Protobuf / Avro / CBOR / MsgPack）
    schemaPreview_ = new quesail::ui::SchemaPayloadPreviewWidget(tabs_);
    schemaPreview_->setObjectName(QStringLiteral("cellInspectorSchemaPreview"));
    schemaTabIndex_ = tabs_->addTab(schemaPreview_, quesail::trText(QStringLiteral("Schema 解码")));
    tabs_->setTabVisible(schemaTabIndex_, false);

    // Tab 6 & 7: 智能解析（时间戳 / JWT / Base64）与地理图形（GeoJSON / WKT）
    smartTabs_ = new CellInspectorSmartTabs(tabs_, this);

    // Connections
    connect(filterInput_, &QLineEdit::textChanged, this, [this](const QString &text) {
        filterModel_->setFilterFixedString(text);
    });

    if (auto *sel = transposeTable_->selectionModel()) {
        connect(sel, &QItemSelectionModel::currentRowChanged, this,
                [this](const QModelIndex &current, const QModelIndex &) {
                    if (!current.isValid())
                        return;
                    const QModelIndex sourceIdx = filterModel_->mapToSource(current);
                    if (auto *item = transposeModel_->item(sourceIdx.row(), 0))
                        showColumnInspection(item->data(kColumnIndexRole).toInt());
                });
    }
    connect(transposeTable_, &QTableView::clicked, this, [this](const QModelIndex &index) {
        if (!index.isValid())
            return;
        const QModelIndex sourceIdx = filterModel_->mapToSource(index);
        if (auto *item = transposeModel_->item(sourceIdx.row(), 0))
            showColumnInspection(item->data(kColumnIndexRole).toInt());
    });
    connect(transposeTable_, &QTableView::doubleClicked, this, [this](const QModelIndex &index) {
        if (!index.isValid())
            return;
        const QModelIndex sourceIdx = filterModel_->mapToSource(index);
        if (auto *item = transposeModel_->item(sourceIdx.row(), 0)) {
            showColumnInspection(item->data(kColumnIndexRole).toInt());
            tabs_->setCurrentIndex(1);
        }
    });

    connect(copyFieldButton_, &QToolButton::clicked, this, [this] { copySelectedFieldName(); });
    connect(copyValueButton_, &QToolButton::clicked, this, [this] { copySelectedFieldValue(); });
    connect(copyRowJsonButton_, &QToolButton::clicked, this, [this] { copyRowAsJson(); });
    connect(copyFormattedButton_, &QToolButton::clicked, this, [this] { copyFormattedInspection(); });
    connect(exportFileButton_, &QToolButton::clicked, this, [this] { exportCurrentValueToFile(); });

    connect(expandJsonButton_, &QToolButton::clicked, this, [this] { jsonTree_->expandAll(); });
    connect(collapseJsonButton_, &QToolButton::clicked, this, [this] { jsonTree_->collapseAll(); });
    connect(copyJsonNodeButton_, &QToolButton::clicked, this, [this] { copySelectedJsonNodeValue(); });
    connect(jsonTree_, &QTreeWidget::itemSelectionChanged, this, [this] {
        const auto *item = jsonTree_->currentItem();
        copyJsonNodeButton_->setEnabled(item != nullptr && !item->data(0, kJsonIsNoteRole).toBool());
    });
    connect(jsonTree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item, int) {
        if (!item || item->data(0, kJsonIsNoteRole).toBool())
            return;
        const QString text = jsonNodeCopyText(item);
        if (!text.isNull())
            QApplication::clipboard()->setText(text);
    });

    clear();
}

void CellInspectorDrawer::inspectRow(const QStringList &columns,
                                     const QVector<QVariant> &rowValues,
                                     int focusedColumn,
                                     const QString &columnTypeHint,
                                     const QStringList &columnComments,
                                     const QStringList &columnTypes) {
    columns_ = columns;
    rowValues_ = rowValues;
    columnTypeHint_ = columnTypeHint;
    columnComments_ = columnComments;
    columnTypes_ = columnTypes;

    const int count = qMax(columns_.size(), rowValues_.size());
    if (count == 0) {
        clear();
        return;
    }
    focusedColumn_ = qBound(0, focusedColumn, count - 1);

    transposeModel_->removeRows(0, transposeModel_->rowCount());
    int nonNullCount = 0;

    for (int i = 0; i < count; ++i) {
        const QString colName = i < columns_.size() && !columns_.at(i).isEmpty()
                                    ? columns_.at(i)
                                    : QStringLiteral("col_%1").arg(i + 1);
        const QVariant val = i < rowValues_.size() ? rowValues_.at(i) : QVariant();
        if (val.isValid() && !val.isNull())
            ++nonNullCount;

        const QString explicitType = columnTypes_.value(i).trimmed();
        const QString hint = !explicitType.isEmpty()
            ? explicitType
            : ((i == focusedColumn_) ? columnTypeHint_.trimmed() : QString());
        const CellInspection info = inspectCellValue(val, hint, kMaxTransposePreviewBytes);

        auto *fieldItem = new QStandardItem(colName);
        fieldItem->setData(i, kColumnIndexRole);

        auto *valueItem = new QStandardItem(singleLineCellPreview(val, info));
        valueItem->setData(val, Qt::UserRole);

        const QString typeDisplay = !hint.isEmpty() ? hint : info.kindLabel;
        auto *summaryItem = new QStandardItem(typeDisplay);
        if (!typeDisplay.isEmpty())
            summaryItem->setToolTip(typeDisplay);

        const QString rawComment = columnComments_.value(i);
        const QString singleLineComment = rawComment.simplified();
        constexpr int kMaxTransposeCommentChars = 120;
        const bool commentTruncated = singleLineComment.size() > kMaxTransposeCommentChars;
        const QString displayComment = commentTruncated
            ? singleLineComment.left(kMaxTransposeCommentChars) + QStringLiteral("…")
            : singleLineComment;
        auto *commentItem = new QStandardItem(displayComment);
        if (commentTruncated || (!rawComment.isEmpty() && rawComment != singleLineComment))
            commentItem->setToolTip(rawComment);

        transposeModel_->appendRow({fieldItem, valueItem, summaryItem, commentItem});
    }

    rowSummaryBadge_->setText(
        quesail::trText(QStringLiteral("%1 个字段 · 非空 %2")).arg(count).arg(nonNullCount));

    copyFieldButton_->setEnabled(true);
    copyValueButton_->setEnabled(true);
    copyRowJsonButton_->setEnabled(true);

    // Select the focused column in the transposed table
    for (int row = 0; row < filterModel_->rowCount(); ++row) {
        const QModelIndex proxyIdx = filterModel_->index(row, 0);
        const QModelIndex sourceIdx = filterModel_->mapToSource(proxyIdx);
        if (transposeModel_->item(sourceIdx.row(), 0)->data(kColumnIndexRole).toInt() == focusedColumn_) {
            transposeTable_->setCurrentIndex(proxyIdx);
            transposeTable_->scrollTo(proxyIdx, QAbstractItemView::PositionAtCenter);
            break;
        }
    }

    showColumnInspection(focusedColumn_);
}

void CellInspectorDrawer::clear() {
    columns_.clear();
    rowValues_.clear();
    focusedColumn_ = 0;
    columnTypeHint_.clear();
    columnComments_.clear();
    columnTypes_.clear();
    currentFormattedText_.clear();
    currentRawValue_.clear();
    currentColumnName_.clear();
    hasHtmlPreview_ = false;
    hasHexPreview_ = false;

    transposeModel_->removeRows(0, transposeModel_->rowCount());
    filterInput_->clear();
    rowSummaryBadge_->setText(QStringLiteral("未选中行"));

    applyKindBadgeStyle(CellContentKind::Null, QStringLiteral("无内容"));
    fieldTitleLabel_->clear();
    metaLabel_->clear();
    imagePreviewLabel_->clear();
    imagePreviewLabel_->hide();
    if (previewFormatSelect_) {
        const QSignalBlocker block(previewFormatSelect_);
        previewFormatSelect_->setCurrentIndex(0);
    }
    if (previewJsonToolbar_)
        previewJsonToolbar_->hide();
    previewEdit_->setFormat(StructuredCodeFormat::Plain);
    previewEdit_->clear();
    if (htmlPreview_)
        htmlPreview_->clear();
    if (htmlTabIndex_ >= 0)
        tabs_->setTabVisible(htmlTabIndex_, false);
    if (hexViewer_)
        hexViewer_->clear();
    if (hexTabIndex_ >= 0)
        tabs_->setTabVisible(hexTabIndex_, false);
    if (schemaPreview_)
        schemaPreview_->clear();
    if (schemaTabIndex_ >= 0)
        tabs_->setTabVisible(schemaTabIndex_, false);
    if (smartTabs_)
        smartTabs_->clear();

    copyFieldButton_->setEnabled(false);
    copyValueButton_->setEnabled(false);
    copyRowJsonButton_->setEnabled(false);
    copyFormattedButton_->setEnabled(false);
    exportFileButton_->setEnabled(false);

    updateJsonTree(QVariant());
    if (jsonTabIndex_ >= 0 && tabs_->currentIndex() == jsonTabIndex_)
        tabs_->setCurrentIndex(0);
}

QSize CellInspectorDrawer::sizeHint() const {
    return QSize(420, 520);
}

bool CellInspectorDrawer::hasJsonTree() const {
    return hasJsonTree_;
}

int CellInspectorDrawer::jsonTreeTopLevelCount() const {
    return jsonTree_ ? jsonTree_->topLevelItemCount() : 0;
}

namespace {

QString detectDuckDbNestedBadgeLabel(const QString &typeHint) {
    const QString upper = typeHint.trimmed().toUpper();
    if (upper.isEmpty())
        return {};
    if (upper.startsWith(QLatin1String("STRUCT(")) || upper == QLatin1String("STRUCT"))
        return QStringLiteral("STRUCT");
    if (upper.startsWith(QLatin1String("MAP(")) || upper == QLatin1String("MAP"))
        return QStringLiteral("MAP");
    if (upper.startsWith(QLatin1String("UNION(")) || upper == QLatin1String("UNION"))
        return QStringLiteral("UNION");
    if (upper.startsWith(QLatin1String("LIST<")) || upper.startsWith(QLatin1String("LIST(")) ||
        upper == QLatin1String("LIST") || upper.endsWith(QLatin1String("[]")))
        return QStringLiteral("LIST");
    if (upper.startsWith(QLatin1String("ARRAY<")) || upper.startsWith(QLatin1String("ARRAY(")) ||
        upper == QLatin1String("ARRAY") || (upper.endsWith(QLatin1Char(']')) && upper.contains(QLatin1Char('['))))
        return QStringLiteral("ARRAY");
    return {};
}

} // namespace

void CellInspectorDrawer::showColumnInspection(int columnIndex) {
    const int count = qMax(columns_.size(), rowValues_.size());
    if (columnIndex < 0 || columnIndex >= count)
        return;

    const QString colName = columnIndex < columns_.size() && !columns_.at(columnIndex).isEmpty()
                                ? columns_.at(columnIndex)
                                : QStringLiteral("col_%1").arg(columnIndex + 1);
    const QVariant val = columnIndex < rowValues_.size() ? rowValues_.at(columnIndex) : QVariant();
    const QString explicitType = columnTypes_.value(columnIndex).trimmed();
    const QString hint = !explicitType.isEmpty()
        ? explicitType
        : ((columnIndex == focusedColumn_) ? columnTypeHint_.trimmed() : QString());
    const CellInspection info = inspectCellValue(val, hint);

    const QString duckDbNestedBadge = (info.kind == CellContentKind::Json)
        ? detectDuckDbNestedBadgeLabel(hint)
        : QString{};
    applyKindBadgeStyle(info.kind, duckDbNestedBadge.isEmpty() ? info.kindLabel : duckDbNestedBadge);
    fieldTitleLabel_->setText(colName);

    QString meta = info.extraMeta;
    if (info.truncated) {
        meta = meta.isEmpty() ? quesail::trText(QStringLiteral("内容已截断"))
                              : quesail::trText(QStringLiteral("%1 · 已截断")).arg(meta);
    }
    metaLabel_->setText(meta);

    if (info.kind == CellContentKind::ImageBytes && val.userType() == QMetaType::QByteArray) {
        QPixmap pixmap;
        if (pixmap.loadFromData(val.toByteArray())) {
            const QPixmap scaled = pixmap.scaled(QSize(320, 180), Qt::KeepAspectRatio, Qt::SmoothTransformation);
            imagePreviewLabel_->setPixmap(scaled);
            imagePreviewLabel_->show();
        } else {
            imagePreviewLabel_->clear();
            imagePreviewLabel_->hide();
        }
    } else {
        imagePreviewLabel_->clear();
        imagePreviewLabel_->hide();
    }

    currentRawValue_ = val;
    currentColumnName_ = colName;

    StructuredCodeFormat detectedFmt = StructuredCodeFormat::Plain;
    QString effectiveText = info.formattedText;
    const QString rawString = (val.userType() == QMetaType::QByteArray) ? QString() : val.toString();

    if (info.kind == CellContentKind::Json) {
        detectedFmt = StructuredCodeFormat::Json;
    } else if (info.kind == CellContentKind::XmlHtml) {
        detectedFmt = StructuredCodeFormat::Xml;
        QString formattedXml;
        if (!rawString.isEmpty() && looksLikeXmlText(rawString, &formattedXml))
            effectiveText = formattedXml;
    } else if (info.kind == CellContentKind::Plain && !rawString.isEmpty()) {
        if (looksLikeTomlText(rawString)) {
            detectedFmt = StructuredCodeFormat::Toml;
            applyKindBadgeStyle(CellContentKind::Json, QStringLiteral("TOML"));
        } else if (looksLikeYamlText(rawString)) {
            detectedFmt = StructuredCodeFormat::Yaml;
            applyKindBadgeStyle(CellContentKind::Json, QStringLiteral("YAML"));
            QString formattedYaml;
            if (formatStructuredText(rawString, StructuredCodeFormat::Yaml, &formattedYaml))
                effectiveText = formattedYaml;
        } else if (looksLikePropertiesText(rawString)) {
            detectedFmt = StructuredCodeFormat::Properties;
            applyKindBadgeStyle(CellContentKind::Json, QStringLiteral("Properties"));
        }
    }

    currentFormattedText_ = effectiveText;
    if (previewFormatSelect_) {
        const QSignalBlocker block(previewFormatSelect_);
        const int fmtIdx = previewFormatSelect_->findData(int(detectedFmt));
        if (fmtIdx >= 0)
            previewFormatSelect_->setCurrentIndex(fmtIdx);
    }
    applyStructuredFormatSelection(detectedFmt, false);

    const auto previewPlan = prepareBoundedTextPreview(
        effectiveText, detectedFmt == StructuredCodeFormat::Plain && info.kind == CellContentKind::Plain);
    previewEdit_->setLineWrapMode(
        previewPlan.disableWordWrap ? QPlainTextEdit::NoWrap : QPlainTextEdit::WidgetWidth);
    previewEdit_->setPlainText(previewPlan.displayText);
    copyFormattedButton_->setEnabled(!effectiveText.isEmpty());
    exportFileButton_->setEnabled(val.isValid() && !val.isNull());

    if (val.userType() == QMetaType::QByteArray && hexViewer_) {
        hasHexPreview_ = true;
        const QByteArray bytes = val.toByteArray();
        hexViewer_->setData(bytes);
        if (hexTabIndex_ >= 0)
            tabs_->setTabVisible(hexTabIndex_, true);
        if (schemaPreview_) {
            schemaPreview_->setData(bytes);
            if (schemaTabIndex_ >= 0)
                tabs_->setTabVisible(schemaTabIndex_, true);
        }
    } else {
        hasHexPreview_ = false;
        if (hexViewer_)
            hexViewer_->clear();
        if (hexTabIndex_ >= 0)
            tabs_->setTabVisible(hexTabIndex_, false);
        if (schemaPreview_)
            schemaPreview_->clear();
        if (schemaTabIndex_ >= 0)
            tabs_->setTabVisible(schemaTabIndex_, false);
    }

    if (const auto html = extractHtmlPreview(val)) {
        hasHtmlPreview_ = true;
        if (htmlPreview_)
            htmlPreview_->setHtml(*html);
        if (htmlTabIndex_ >= 0)
            tabs_->setTabVisible(htmlTabIndex_, true);
    } else {
        hasHtmlPreview_ = false;
        if (htmlPreview_)
            htmlPreview_->clear();
        if (htmlTabIndex_ >= 0)
            tabs_->setTabVisible(htmlTabIndex_, false);
    }

    updateJsonTree(val, duckDbNestedBadge);
    if (smartTabs_)
        smartTabs_->updateForValue(val, hint);
    if (hasJsonTree_ && !duckDbNestedBadge.isEmpty() && !hasHexPreview_ && !hasHtmlPreview_ && jsonTabIndex_ >= 0)
        tabs_->setCurrentIndex(jsonTabIndex_);
}

std::optional<QString> CellInspectorDrawer::extractHtmlPreview(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return std::nullopt;
    constexpr int kMaxHtmlBytes = 512 * 1024;
    QString text;
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        if (bytes.isEmpty() || bytes.size() > kMaxHtmlBytes || bytes.contains('\0'))
            return std::nullopt;
        text = QString::fromUtf8(bytes);
    } else {
        text = value.toString();
        if (text.size() > kMaxHtmlBytes)
            return std::nullopt;
    }
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return std::nullopt;
    const QString lower = trimmed.left(2048).toLower();
    static const QStringList kHtmlPrefixes{
        QStringLiteral("<!doctype html"),
        QStringLiteral("<html"),
        QStringLiteral("<head"),
        QStringLiteral("<body"),
        QStringLiteral("<div"),
        QStringLiteral("<table"),
        QStringLiteral("<p>"),
        QStringLiteral("<p "),
        QStringLiteral("<h1"),
        QStringLiteral("<h2"),
        QStringLiteral("<h3"),
        QStringLiteral("<ul"),
        QStringLiteral("<ol"),
        QStringLiteral("<section"),
        QStringLiteral("<article"),
        QStringLiteral("<span"),
        QStringLiteral("<style"),
    };
    for (const auto &prefix : kHtmlPrefixes) {
        if (lower.startsWith(prefix))
            return text;
    }
    if ((lower.contains(QStringLiteral("<html")) || lower.contains(QStringLiteral("<body")) ||
         lower.contains(QStringLiteral("<div"))) &&
        trimmed.contains(QStringLiteral("</"), Qt::CaseInsensitive)) {
        return text;
    }
    return std::nullopt;
}

bool CellInspectorDrawer::hasHtmlPreview() const {
    return hasHtmlPreview_;
}

bool CellInspectorDrawer::hasHexPreview() const {
    return hasHexPreview_;
}

bool CellInspectorDrawer::hasSmartDecode() const {
    return smartTabs_ && smartTabs_->hasSmartDecode();
}

bool CellInspectorDrawer::hasGeoPreview() const {
    return smartTabs_ && smartTabs_->hasGeoPreview();
}

void CellInspectorDrawer::applyStructuredFormatSelection(StructuredCodeFormat format, bool reformatText) {
    if (!previewEdit_)
        return;
    previewEdit_->setFormat(format);
    const bool structured = format != StructuredCodeFormat::Plain;
    if (previewJsonToolbar_)
        previewJsonToolbar_->setVisible(structured);
    if (minifyJsonButton_)
        minifyJsonButton_->setVisible(previewEdit_->supportsMinify());
    if (reformatText && structured) {
        if (previewEdit_->formatContent())
            currentFormattedText_ = previewEdit_->toPlainText();
    } else if (reformatText && format == StructuredCodeFormat::Plain &&
               currentRawValue_.isValid() && !currentRawValue_.isNull() &&
               currentRawValue_.userType() != QMetaType::QByteArray) {
        const auto plan = prepareBoundedTextPreview(currentRawValue_.toString(), true);
        previewEdit_->setLineWrapMode(
            plan.disableWordWrap ? QPlainTextEdit::NoWrap : QPlainTextEdit::WidgetWidth);
        previewEdit_->setPlainText(plan.displayText);
        currentFormattedText_ = currentRawValue_.toString();
    }
}

bool CellInspectorDrawer::exportCurrentValueToFile(const QString &path) {
    if (!currentRawValue_.isValid() || currentRawValue_.isNull())
        return false;
    QString ext = QStringLiteral("txt");
    QString filter = QStringLiteral("文本文件 (*.txt);;所有文件 (*)");
    if (hasHtmlPreview_) {
        ext = QStringLiteral("html");
        filter = QStringLiteral("HTML 文件 (*.html *.htm);;所有文件 (*)");
    } else if (hasJsonTree_) {
        ext = QStringLiteral("json");
        filter = QStringLiteral("JSON 文件 (*.json);;所有文件 (*)");
    } else if (currentRawValue_.userType() == QMetaType::QByteArray) {
        ext = QStringLiteral("bin");
        filter = QStringLiteral("二进制文件 (*.bin);;所有文件 (*)");
    }
    QString baseName = currentColumnName_.trimmed().isEmpty() ? QStringLiteral("cell_value") : currentColumnName_.trimmed();
    for (QChar &ch : baseName) {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':') ||
            ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('|') || ch.isSpace()) {
            ch = QLatin1Char('_');
        }
    }
    QString target = path;
    if (target.isEmpty()) {
        const QString defaultName =
            (baseName.trimmed().isEmpty() ? QStringLiteral("cell-value") : baseName.trimmed()) + QLatin1Char('.') + ext;
        target = QFileDialog::getSaveFileName(this, QStringLiteral("导出单元格内容"),
                                              quesail::ui::defaultSaveFilePath(this, defaultName), filter);
    }
    if (target.isEmpty())
        return false;
    const QByteArray payload = currentRawValue_.userType() == QMetaType::QByteArray
        ? currentRawValue_.toByteArray()
        : currentRawValue_.toString().toUtf8();
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly) || file.write(payload) != payload.size() || !file.commit())
        return false;
    return true;
}

void CellInspectorDrawer::applyKindBadgeStyle(CellContentKind kind, const QString &labelText) {
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;

    switch (kind) {
    case CellContentKind::Json:
    case CellContentKind::XmlHtml:
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
        break;
    case CellContentKind::ImageBytes:
    case CellContentKind::HexBinary:
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
        break;
    case CellContentKind::UnixTimestamp:
    case CellContentKind::GeometryWkt:
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
        break;
    case CellContentKind::Null:
    case CellContentKind::Plain:
        break;
    }

    kindBadge_->setText(labelText);
    kindBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                       "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
            .arg(bg, fg, border));
}

int CellInspectorDrawer::selectedSourceColumn() const {
    const QModelIndex current = transposeTable_->currentIndex();
    if (!current.isValid())
        return focusedColumn_;
    const QModelIndex sourceIdx = filterModel_->mapToSource(current);
    if (!sourceIdx.isValid())
        return focusedColumn_;
    auto *item = transposeModel_->item(sourceIdx.row(), 0);
    return item ? item->data(kColumnIndexRole).toInt() : focusedColumn_;
}

void CellInspectorDrawer::copySelectedFieldName() {
    const int col = selectedSourceColumn();
    if (col < 0 || col >= columns_.size())
        return;
    QApplication::clipboard()->setText(columns_.at(col));
}

void CellInspectorDrawer::copySelectedFieldValue() {
    const int col = selectedSourceColumn();
    if (col < 0 || col >= rowValues_.size())
        return;
    QApplication::clipboard()->setText(boundedCopyValueText(rowValues_.at(col)));
}

void CellInspectorDrawer::copyRowAsJson() {
    const int count = qMax(columns_.size(), rowValues_.size());
    if (count == 0)
        return;
    QJsonObject obj;
    for (int i = 0; i < count; ++i) {
        const QString colName = i < columns_.size() && !columns_.at(i).isEmpty()
                                    ? columns_.at(i)
                                    : QStringLiteral("col_%1").arg(i + 1);
        const QVariant val = i < rowValues_.size() ? rowValues_.at(i) : QVariant();
        obj.insert(colName, variantToJsonValue(val));
    }
    const QByteArray json = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    QApplication::clipboard()->setText(QString::fromUtf8(json));
}

void CellInspectorDrawer::copyFormattedInspection() {
    if (!currentFormattedText_.isEmpty())
        QApplication::clipboard()->setText(currentFormattedText_);
}

void CellInspectorDrawer::updateJsonTree(const QVariant &value, const QString &duckDbNestedLabel) {
    jsonTree_->clear();
    currentJsonDoc_ = QJsonDocument();
    hasJsonTree_ = false;
    jsonMetaLabel_->clear();
    expandJsonButton_->setEnabled(false);
    collapseJsonButton_->setEnabled(false);
    copyJsonNodeButton_->setEnabled(false);

    const int type = value.userType();
    if (value.isValid() && !value.isNull() && type != QMetaType::QByteArray &&
        type != QMetaType::QDateTime && type != QMetaType::QDate && type != QMetaType::QTime) {
        const QString trimmed = value.toString().trimmed();
        if ((trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}'))) ||
            (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']')))) {
            const QByteArray utf8 = trimmed.toUtf8();
            if (utf8.size() <= kMaxJsonParseBytes) {
                QJsonParseError err{};
                const QJsonDocument doc = QJsonDocument::fromJson(utf8, &err);
                if (err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
                    currentJsonDoc_ = doc;
                    hasJsonTree_ = true;
                }
            }
        }
    }

    if (!hasJsonTree_) {
        if (jsonTabIndex_ >= 0) {
            tabs_->setTabEnabled(jsonTabIndex_, false);
            if (tabs_->currentIndex() == jsonTabIndex_)
                tabs_->setCurrentIndex(1);
        }
        return;
    }

    JsonTreeBuildState state;
    jsonTree_->setUpdatesEnabled(false);
    const auto restoreTreeUpdates = qScopeGuard([this] { jsonTree_->setUpdatesEnabled(true); });
    const QJsonValue rootVal = currentJsonDoc_.isObject()
                                   ? QJsonValue(currentJsonDoc_.object())
                                   : QJsonValue(currentJsonDoc_.array());
    appendJsonChildren(jsonTree_, nullptr, rootVal, 0, state);
    if (state.truncatedByNodes) {
        jsonTree_->addTopLevelItem(makeJsonTruncationNoteItem(
            quesail::trText(QStringLiteral("节点数超过上限 %1，已截断")).arg(kMaxJsonTreeNodes)));
    }

    if (state.nodeCount <= kJsonAutoExpandTwoLevelsLimit)
        jsonTree_->expandToDepth(1);
    else if (state.nodeCount <= kJsonAutoExpandOneLevelLimit)
        jsonTree_->expandToDepth(0);
    else
        jsonTree_->collapseAll();
    // restoreTreeUpdates re-enables updates.

    QString meta = duckDbNestedLabel.isEmpty()
        ? quesail::trText(QStringLiteral("%1 个节点")).arg(state.nodeCount)
        : quesail::trText(QStringLiteral("%1 · %2 个节点")).arg(duckDbNestedLabel).arg(state.nodeCount);
    if (state.truncatedByNodes || state.truncatedByDepth)
        meta += QStringLiteral(" · 已截断");
    jsonMetaLabel_->setText(meta);

    const bool hasItems = jsonTree_->topLevelItemCount() > 0;
    expandJsonButton_->setEnabled(hasItems);
    collapseJsonButton_->setEnabled(hasItems);
    if (jsonTabIndex_ >= 0)
        tabs_->setTabEnabled(jsonTabIndex_, true);
}

QString CellInspectorDrawer::jsonNodeCopyText(const QTreeWidgetItem *item) const {
    if (!item || item->data(0, kJsonIsNoteRole).toBool() || currentJsonDoc_.isNull())
        return {};

    QVector<const QTreeWidgetItem *> chain;
    for (const QTreeWidgetItem *cur = item; cur != nullptr; cur = cur->parent())
        chain.append(cur);

    QJsonValue current = currentJsonDoc_.isObject()
                             ? QJsonValue(currentJsonDoc_.object())
                             : QJsonValue(currentJsonDoc_.array());
    for (int i = chain.size() - 1; i >= 0; --i) {
        const QTreeWidgetItem *node = chain.at(i);
        if (node->data(0, kJsonIsArrayIndexRole).toBool()) {
            if (!current.isArray())
                return {};
            const int idx = node->data(0, kJsonPathStepRole).toInt();
            const QJsonArray arr = current.toArray();
            if (idx < 0 || idx >= arr.size())
                return {};
            current = arr.at(idx);
        } else {
            if (!current.isObject())
                return {};
            const QString key = node->data(0, kJsonPathStepRole).toString();
            const QJsonObject obj = current.toObject();
            if (!obj.contains(key))
                return {};
            current = obj.value(key);
        }
    }

    switch (current.type()) {
    case QJsonValue::Object: {
        QString text = QString::fromUtf8(QJsonDocument(current.toObject()).toJson(QJsonDocument::Indented)).trimmed();
        if (text.size() > kMaxCopyChars)
            text.truncate(kMaxCopyChars);
        return text;
    }
    case QJsonValue::Array: {
        QString text = QString::fromUtf8(QJsonDocument(current.toArray()).toJson(QJsonDocument::Indented)).trimmed();
        if (text.size() > kMaxCopyChars)
            text.truncate(kMaxCopyChars);
        return text;
    }
    case QJsonValue::String: {
        QString text = current.toString();
        if (text.size() > kMaxCopyChars)
            text.truncate(kMaxCopyChars);
        return text;
    }
    case QJsonValue::Double:
        return formatJsonNumber(current.toDouble());
    case QJsonValue::Bool:
        return current.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    case QJsonValue::Null:
    case QJsonValue::Undefined:
        return QStringLiteral("null");
    }
    return {};
}

void CellInspectorDrawer::copySelectedJsonNodeValue() {
    const QString text = jsonNodeCopyText(jsonTree_ ? jsonTree_->currentItem() : nullptr);
    if (!text.isNull())
        QApplication::clipboard()->setText(text);
}

CellInspectorDrawer::LargeTextPreviewPlan CellInspectorDrawer::prepareBoundedTextPreview(
    const QString &rawText,
    bool preferWordWrap,
    int maxPreviewChars,
    int maxWrapLineChars) {
    LargeTextPreviewPlan plan;
    plan.originalChars = rawText.size();
    const int charCap = qBound(1024, maxPreviewChars, 2 * 1024 * 1024);
    const int lineWrapCap = qBound(256, maxWrapLineChars, 65536);

    if (rawText.size() > charCap) {
        plan.truncated = true;
        plan.disableWordWrap = true;
        plan.displayText = rawText.left(charCap) +
                           quesail::trText(QStringLiteral("\n\n[内容过长，预览已截断至前 %1 字符（总计 %2 字符），可使用「复制」或「导出」获取完整内容]"))
                               .arg(charCap)
                               .arg(rawText.size());
        return plan;
    }

    plan.displayText = rawText;
    bool hasUltraLongLine = rawText.size() > 64 * 1024;
    if (!hasUltraLongLine && preferWordWrap) {
        int lineStart = 0;
        while (lineStart < rawText.size()) {
            const int nl = rawText.indexOf(QLatin1Char('\n'), lineStart);
            const int lineEnd = (nl >= 0) ? nl : rawText.size();
            if (lineEnd - lineStart > lineWrapCap) {
                hasUltraLongLine = true;
                break;
            }
            if (nl < 0)
                break;
            lineStart = nl + 1;
        }
    }
    plan.disableWordWrap = !preferWordWrap || hasUltraLongLine;
    return plan;
}

} // namespace quesail::ui
