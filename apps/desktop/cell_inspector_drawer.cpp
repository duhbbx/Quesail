#include "cell_inspector_drawer.hpp"
#include "components.hpp"

#include <QApplication>
#include <QClipboard>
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
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QTabWidget>
#include <QTableView>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kMaxTransposePreviewBytes = 4096;
constexpr int kMaxTableCellDisplayChars = 256;
constexpr int kMaxCopyChars = 2 * 1024 * 1024;
constexpr int kColumnIndexRole = Qt::UserRole + 1;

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

    inspectMetaRow->addWidget(kindBadge_);
    inspectMetaRow->addWidget(fieldTitleLabel_);
    inspectMetaRow->addWidget(metaLabel_, 1);
    inspectMetaRow->addWidget(copyFormattedButton_);
    inspectLayout->addLayout(inspectMetaRow);

    imagePreviewLabel_ = new QLabel(inspectTab);
    imagePreviewLabel_->setObjectName(QStringLiteral("cellInspectorImagePreview"));
    imagePreviewLabel_->setAlignment(Qt::AlignCenter);
    imagePreviewLabel_->setMinimumHeight(80);
    imagePreviewLabel_->setMaximumHeight(200);
    imagePreviewLabel_->hide();
    inspectLayout->addWidget(imagePreviewLabel_);

    previewEdit_ = new QPlainTextEdit(inspectTab);
    previewEdit_->setObjectName(QStringLiteral("cellInspectorPreviewEdit"));
    previewEdit_->setReadOnly(true);
    previewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    previewEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    inspectLayout->addWidget(previewEdit_, 1);

    tabs_->addTab(inspectTab, QStringLiteral("内容检视"));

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

    clear();
}

void CellInspectorDrawer::inspectRow(const QStringList &columns,
                                     const QVector<QVariant> &rowValues,
                                     int focusedColumn,
                                     const QString &columnTypeHint,
                                     const QStringList &columnComments) {
    columns_ = columns;
    rowValues_ = rowValues;
    columnTypeHint_ = columnTypeHint;
    columnComments_ = columnComments;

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

        const QString hint = (i == focusedColumn_) ? columnTypeHint_ : QString();
        const CellInspection info = inspectCellValue(val, hint, kMaxTransposePreviewBytes);

        auto *fieldItem = new QStandardItem(colName);
        fieldItem->setData(i, kColumnIndexRole);

        auto *valueItem = new QStandardItem(singleLineCellPreview(val, info));
        valueItem->setData(val, Qt::UserRole);

        const QString typeSummary = info.summary.isEmpty() ? info.kindLabel : info.summary;
        auto *summaryItem = new QStandardItem(typeSummary);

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
        QStringLiteral("%1 个字段 · 非空 %2").arg(count).arg(nonNullCount));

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
    currentFormattedText_.clear();

    transposeModel_->removeRows(0, transposeModel_->rowCount());
    filterInput_->clear();
    rowSummaryBadge_->setText(QStringLiteral("未选中行"));

    applyKindBadgeStyle(CellContentKind::Null, QStringLiteral("无内容"));
    fieldTitleLabel_->clear();
    metaLabel_->clear();
    imagePreviewLabel_->clear();
    imagePreviewLabel_->hide();
    previewEdit_->clear();

    copyFieldButton_->setEnabled(false);
    copyValueButton_->setEnabled(false);
    copyRowJsonButton_->setEnabled(false);
    copyFormattedButton_->setEnabled(false);
}

QSize CellInspectorDrawer::sizeHint() const {
    return QSize(420, 520);
}

void CellInspectorDrawer::showColumnInspection(int columnIndex) {
    const int count = qMax(columns_.size(), rowValues_.size());
    if (columnIndex < 0 || columnIndex >= count)
        return;

    const QString colName = columnIndex < columns_.size() && !columns_.at(columnIndex).isEmpty()
                                ? columns_.at(columnIndex)
                                : QStringLiteral("col_%1").arg(columnIndex + 1);
    const QVariant val = columnIndex < rowValues_.size() ? rowValues_.at(columnIndex) : QVariant();
    const QString hint = (columnIndex == focusedColumn_) ? columnTypeHint_ : QString();
    const CellInspection info = inspectCellValue(val, hint);

    applyKindBadgeStyle(info.kind, info.kindLabel);
    fieldTitleLabel_->setText(colName);

    QString meta = info.extraMeta;
    if (info.truncated) {
        meta = meta.isEmpty() ? QStringLiteral("内容已截断") : meta + QStringLiteral(" · 已截断");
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

    currentFormattedText_ = info.formattedText;
    previewEdit_->setLineWrapMode(
        info.kind == CellContentKind::Plain ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    previewEdit_->setPlainText(info.formattedText);
    copyFormattedButton_->setEnabled(!info.formattedText.isEmpty());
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

} // namespace quesail::ui
