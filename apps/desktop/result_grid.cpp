#include "result_grid.hpp"
#include "quesail/i18n.hpp"
#include "cell_inspector_drawer.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "database_action_form.hpp"
#include "hex_viewer.hpp"
#include "json_code_view.hpp"
#include "quesail/ui_theme.hpp"
#include "result_model.hpp"
#include "structured_code_view.hpp"
#include "quesail/catalog.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/result_export.hpp"
#include <QAbstractTableModel>
#include <algorithm>
#include <QCheckBox>
#include <QTextBrowser>
#include <QStackedWidget>
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDate>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMetaObject>
#include <QPainter>
#include <QPolygonF>
#include <QRegularExpression>
#include <QPointer>
#include "message_dialog.hpp"
#include <QPlainTextEdit>
#include <QSet>
#include <QScrollBar>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTableView>
#include <QTime>
#include <QTableWidget>
#include <QTabWidget>
#include <QTreeWidget>
#include <QResizeEvent>
#include <QShowEvent>
#include <QVBoxLayout>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <stdexcept>
namespace quesail::ui {
namespace {
constexpr qint64 maxCopyCells=10000,maxCopyChars=2*1024*1024;
QString valueText(const QVariant& value){
    if(!value.isValid() || value.isNull())return "NULL";
    return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value.toString();
}
QString tsvField(QString value){
    if(value.contains('\t') || value.contains('\n') || value.contains('\r') || value.contains('"')){value.replace('"',"\"\"");return '"'+value+'"';}return value;
}

QString markdownCellText(QString value) {
    value.replace(QStringLiteral("\r\n"), QStringLiteral("<br>"));
    value.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    value.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
    value.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    return value;
}

quesail::DatabaseKind gridDialect(const QTableView* grid) {
    if (!grid)
        return quesail::DatabaseKind::SQLite;
    const auto dialect = static_cast<quesail::DatabaseKind>(
        grid->property("quesailDialect").toInt());
    return dialect == quesail::DatabaseKind::Unknown
        ? quesail::DatabaseKind::SQLite
        : dialect;
}

quesail::IdentifierQuoting gridQuoting(const QTableView* grid) {
    const bool minimalQuoting = grid && grid->property("quesailMinimalQuoting").toBool();
    return minimalQuoting
        ? quesail::IdentifierQuoting::Minimal
        : quesail::IdentifierQuoting::Always;
}

QString sqlLiteral(const QVariant& value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int type = value.userType();
    if (type == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    if (type == QMetaType::Int || type == QMetaType::UInt ||
        type == QMetaType::LongLong || type == QMetaType::ULongLong ||
        type == QMetaType::Short || type == QMetaType::UShort ||
        type == QMetaType::SChar || type == QMetaType::UChar)
        return value.toString();
    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (std::isfinite(d))
            return QString::number(d, 'g', 17);
        return QLatin1Char('\'') + QString::number(d) + QLatin1Char('\'');
    }
    if (type == QMetaType::QByteArray)
        return QStringLiteral("X'") + QString::fromLatin1(value.toByteArray().toHex()) + QLatin1Char('\'');
    QString text = value.toString();
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

QJsonValue jsonCellValue(const QVariant& value) {
    return quesail::serializeCellToJsonValue(value, quesail::DatabaseKind::Unknown, {}, false);
}

struct SelectionSnapshot {
    QVector<int> columns;
    QStringList headers;
    QVector<QVector<std::optional<QVariant>>> rows;
};

SelectionSnapshot extractSelection(QTableView* grid, int valueRole) {
    SelectionSnapshot snapshot;
    if (!grid || !grid->model() || !grid->selectionModel())
        return snapshot;
    qint64 count = 0;
    for (const auto& range : grid->selectionModel()->selection()) {
        count += qint64(range.height()) * range.width();
        if (count > maxCopyCells)
            throw std::runtime_error("最多复制 10000 个单元格，请缩小选择范围或使用导出。");
    }
    auto indexes = grid->selectionModel()->selectedIndexes();
    if (indexes.isEmpty() && grid->currentIndex().isValid())
        indexes << grid->currentIndex();
    indexes.erase(std::remove_if(indexes.begin(), indexes.end(), [grid](const auto& index) {
        return grid->isColumnHidden(index.column());
    }), indexes.end());
    if (indexes.isEmpty())
        return snapshot;
    std::sort(indexes.begin(), indexes.end(), [](auto a, auto b) {
        return a.row() == b.row() ? a.column() < b.column() : a.row() < b.row();
    });
    QSet<int> selectedColumns, selectedRows;
    for (const auto& index : indexes) {
        selectedColumns.insert(index.column());
        selectedRows.insert(index.row());
    }
    if (qint64(selectedRows.size()) * selectedColumns.size() > maxCopyCells)
        throw std::runtime_error("不连续选择展开后超过 10000 个单元格，请缩小选择范围或使用导出。");

    snapshot.columns.reserve(selectedColumns.size());
    for (int col : std::as_const(selectedColumns))
        snapshot.columns.append(col);
    std::sort(snapshot.columns.begin(), snapshot.columns.end(), [grid](int a, int b) {
        return grid->horizontalHeader()->visualIndex(a) < grid->horizontalHeader()->visualIndex(b);
    });
    snapshot.headers.reserve(snapshot.columns.size());
    for (int col : snapshot.columns)
        snapshot.headers << grid->model()->headerData(col, Qt::Horizontal, Qt::UserRole).toString();

    QHash<int, int> colPositions;
    for (int i = 0; i < snapshot.columns.size(); ++i)
        colPositions.insert(snapshot.columns.at(i), i);

    int pos = 0;
    while (pos < indexes.size()) {
        const int rowNum = indexes.at(pos).row();
        QVector<std::optional<QVariant>> rowCells(snapshot.columns.size());
        while (pos < indexes.size() && indexes.at(pos).row() == rowNum) {
            const auto& idx = indexes.at(pos);
            const int c = colPositions.value(idx.column(), -1);
            if (c >= 0)
                rowCells[c] = idx.data(valueRole);
            ++pos;
        }
        snapshot.rows.push_back(std::move(rowCells));
    }
    return snapshot;
}

enum class CopyAsFormat { Markdown, Json, SqlInsert, SqlUpdate, InList };

QString formatSelectionAs(QTableView* grid, CopyAsFormat format) {
    const auto snapshot = extractSelection(grid, Qt::UserRole);
    if (snapshot.columns.isEmpty() || snapshot.rows.isEmpty())
        return {};

    QString out;
    auto append = [&](const QString& chunk) {
        if (out.size() + chunk.size() > maxCopyChars)
            throw std::runtime_error("复制内容超过 4 MiB，请缩小选择范围或使用导出。");
        out += chunk;
    };

    switch (format) {
    case CopyAsFormat::Markdown: {
        QStringList heads, seps;
        heads.reserve(snapshot.headers.size());
        seps.reserve(snapshot.headers.size());
        for (const auto& h : snapshot.headers) {
            heads << markdownCellText(h.isEmpty() ? QStringLiteral("col") : h);
            seps << QStringLiteral("---");
        }
        append(QStringLiteral("| ") + heads.join(QStringLiteral(" | ")) + QStringLiteral(" |\n"));
        append(QStringLiteral("| ") + seps.join(QStringLiteral(" | ")) + QStringLiteral(" |\n"));
        for (const auto& row : snapshot.rows) {
            QStringList cells;
            cells.reserve(row.size());
            for (const auto& cell : row)
                cells << (cell.has_value() ? markdownCellText(valueText(*cell)) : QString());
            append(QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |\n"));
        }
        return out;
    }
    case CopyAsFormat::Json: {
        QJsonArray rows;
        for (const auto& row : snapshot.rows) {
            QJsonObject obj;
            for (int c = 0; c < snapshot.columns.size(); ++c) {
                if (!row.at(c).has_value())
                    continue;
                const QString key = snapshot.headers.at(c).isEmpty()
                    ? QStringLiteral("col_%1").arg(c + 1)
                    : snapshot.headers.at(c);
                obj.insert(key, jsonCellValue(*row.at(c)));
            }
            rows.append(obj);
        }
        const QString json = QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Indented));
        if (json.size() > maxCopyChars)
            throw std::runtime_error("复制内容超过 4 MiB，请缩小选择范围或使用导出。");
        return json;
    }
    case CopyAsFormat::SqlInsert: {
        QString tableName = grid ? grid->property("quesailTableName").toString().trimmed() : QString();
        if (tableName.isEmpty())
            tableName = QStringLiteral("table_name");
        const auto dialect = gridDialect(grid);
        const auto quoting = gridQuoting(grid);
        const auto* resultModel = grid ? dynamic_cast<const ResultModel*>(grid->model()) : nullptr;
        auto colTypeAt = [&](int snapColIdx) -> QString {
            if (!resultModel || snapColIdx < 0 || snapColIdx >= snapshot.columns.size())
                return {};
            return resultModel->result().columnTypes.value(snapshot.columns.at(snapColIdx));
        };
        const QString quotedTable = quesail::quoteIdentifier(tableName, dialect, quoting);
        QStringList cols;
        cols.reserve(snapshot.headers.size());
        for (int c = 0; c < snapshot.headers.size(); ++c) {
            const QString colName = snapshot.headers.at(c).isEmpty()
                ? QStringLiteral("col_%1").arg(c + 1)
                : snapshot.headers.at(c);
            cols << quesail::quoteIdentifier(colName, dialect, quoting);
        }
        const QString prefix = QStringLiteral("INSERT INTO ") + quotedTable + QStringLiteral(" (") +
                               cols.join(QStringLiteral(", ")) + QStringLiteral(") VALUES (");
        for (const auto& row : snapshot.rows) {
            QStringList vals;
            vals.reserve(row.size());
            for (int c = 0; c < row.size(); ++c) {
                const auto& cell = row.at(c);
                vals << (cell.has_value() ? formatGridSqlLiteral(*cell, dialect, colTypeAt(c))
                                          : QStringLiteral("NULL"));
            }
            append(prefix + vals.join(QStringLiteral(", ")) + QStringLiteral(");\n"));
        }
        return out;
    }
    case CopyAsFormat::SqlUpdate: {
        QString tableName = grid ? grid->property("quesailTableName").toString().trimmed() : QString();
        if (tableName.isEmpty())
            tableName = QStringLiteral("table_name");
        const auto dialect = gridDialect(grid);
        const auto quoting = gridQuoting(grid);
        const auto* resultModel = grid ? dynamic_cast<const ResultModel*>(grid->model()) : nullptr;
        QStringList colTypes;
        colTypes.reserve(snapshot.columns.size());
        for (int c = 0; c < snapshot.columns.size(); ++c)
            colTypes << (resultModel ? resultModel->result().columnTypes.value(snapshot.columns.at(c)) : QString());
        const QStringList keyColumns = grid ? grid->property("quesailKeyColumns").toStringList() : QStringList();
        const QString sql = formatGridRowsAsSqlUpdate(
            dialect, tableName, snapshot.headers, colTypes, snapshot.rows, keyColumns, quoting);
        if (sql.size() > maxCopyChars)
            throw std::runtime_error("复制内容超过 4 MiB，请缩小选择范围或使用导出。");
        return sql;
    }
    case CopyAsFormat::InList: {
        const auto dialect = gridDialect(grid);
        const auto* resultModel = grid ? dynamic_cast<const ResultModel*>(grid->model()) : nullptr;
        auto colTypeAt = [&](int snapColIdx) -> QString {
            if (!resultModel || snapColIdx < 0 || snapColIdx >= snapshot.columns.size())
                return {};
            return resultModel->result().columnTypes.value(snapshot.columns.at(snapColIdx));
        };
        QStringList items;
        QSet<QString> seen;
        for (const auto& row : snapshot.rows) {
            for (int c = 0; c < row.size(); ++c) {
                const auto& cell = row.at(c);
                if (!cell.has_value())
                    continue;
                const QString lit = formatGridSqlLiteral(*cell, dialect, colTypeAt(c));
                if (!seen.contains(lit)) {
                    seen.insert(lit);
                    items << lit;
                }
            }
        }
        const QString joined = QLatin1Char('(') + items.join(QStringLiteral(", ")) + QLatin1Char(')');
        if (joined.size() > maxCopyChars)
            throw std::runtime_error("复制内容超过 4 MiB，请缩小选择范围或使用导出。");
        return joined;
    }
    }
    return {};
}

QStringList columnNames(const QAbstractItemModel& model) {
    QStringList names;
    names.reserve(model.columnCount());
    for (int column = 0; column < model.columnCount(); ++column)
        names << model.headerData(column, Qt::Horizontal, Qt::UserRole).toString();
    return names;
}

void chooseColumns(QTableView& grid, bool visibility) {
    QPointer<QAbstractItemModel> model = grid.model();
    if (!model || model->columnCount() == 0)
        return;
    const auto names = columnNames(*model);
    Dialog dialog(&grid);
    dialog.setObjectName(visibility ? "resultColumnVisibilityDialog" : "resultColumnJumpDialog");
    dialog.setWindowTitle(visibility ? "显示字段" : "跳转到列");
    dialog.resize(510, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* search = new TextInput(&dialog);
    search->setObjectName("resultColumnSearch");
    search->setAccessibleName("搜索字段");
    search->setPlaceholderText("输入字段名称");
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto* list = new ObjectTree(&dialog);
    list->setObjectName("resultColumnList");
    list->setAccessibleName("字段列表");
    list->setColumnCount(2);
    list->setHeaderLabels({"字段", "列号"});
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->header()->setStretchLastSection(false);
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(list, 1);
    auto* empty = new QLabel("没有匹配的字段", &dialog);
    empty->setObjectName("muted");
    empty->hide();
    layout->addWidget(empty);
    FormButtons* buttons = new FormButtons(&dialog);
    auto* confirm = buttons->button(QDialogButtonBox::Save);
    confirm->setText(visibility ? "应用" : "跳转");
    layout->addWidget(buttons);
    QVector<QTreeWidgetItem*> items;
    items.reserve(names.size());
    for (int visual = 0; visual < names.size(); ++visual) {
        const int column = grid.horizontalHeader()->logicalIndex(visual);
        if (column < 0)
            continue;
        auto* item = new QTreeWidgetItem(list, {names[column].isEmpty() ? quesail::trText(QStringLiteral("未命名字段")) : names[column], QString::number(visual + 1)});
        item->setData(0, Qt::UserRole, column);
        if (visibility)
            item->setCheckState(0, grid.isColumnHidden(column) ? Qt::Unchecked : Qt::Checked);
        items << item;
    }
    const auto updateConfirm = [&] {
        confirm->setEnabled(visibility
            ? std::any_of(items.cbegin(), items.cend(), [](const auto* item) { return item->checkState(0) == Qt::Checked; })
            : list->currentItem() && !list->currentItem()->isHidden());
    };
    QObject::connect(list, &QTreeWidget::itemChanged, &dialog, updateConfirm);
    QObject::connect(list, &QTreeWidget::currentItemChanged, &dialog, updateConfirm);
    QObject::connect(search, &QLineEdit::textChanged, &dialog, [&](const QString& text) {
        QTreeWidgetItem* first = nullptr;
        for (auto* item : items) {
            item->setHidden(!item->text(0).contains(text.trimmed(), Qt::CaseInsensitive));
            if (!first && !item->isHidden())
                first = item;
        }
        if (!list->currentItem() || list->currentItem()->isHidden())
            list->setCurrentItem(first);
        empty->setVisible(!first);
        updateConfirm();
    });
    if (visibility) {
        auto* selectFiltered = new PushButton("全选筛选", &dialog);
        selectFiltered->setObjectName(QStringLiteral("selectFilteredColumns"));
        auto* invertFiltered = new PushButton("反选筛选", &dialog);
        invertFiltered->setObjectName(QStringLiteral("invertFilteredColumns"));
        auto* all = new PushButton("显示全部", &dialog);
        buttons->addButton(selectFiltered, QDialogButtonBox::ActionRole);
        buttons->addButton(invertFiltered, QDialogButtonBox::ActionRole);
        buttons->addButton(all, QDialogButtonBox::ActionRole);
        QObject::connect(selectFiltered, &QPushButton::clicked, &dialog, [&] {
            selectFilteredColumnItems(*list, true);
            updateConfirm();
        });
        QObject::connect(invertFiltered, &QPushButton::clicked, &dialog, [&] {
            invertFilteredColumnItems(*list);
            updateConfirm();
        });
        QObject::connect(all, &QPushButton::clicked, &dialog, [&] {
            const QSignalBlocker blocker(list);
            for (auto* item : items)
                item->setCheckState(0, Qt::Checked);
            updateConfirm();
        });
    } else {
        QObject::connect(list, &QTreeWidget::itemActivated, &dialog, [&] {
            if (confirm->isEnabled())
                dialog.accept();
        });
    }
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    list->setCurrentItem(items.value(0));
    search->setFocus();
    updateConfirm();
    if (dialog.exec() != QDialog::Accepted || !model || model != grid.model() ||
        names != columnNames(*model) || !confirm->isEnabled())
        return;
    if (visibility) {
        for (const auto* item : items)
            grid.setColumnHidden(item->data(0, Qt::UserRole).toInt(), item->checkState(0) != Qt::Checked);
        return;
    }
    const int column = list->currentItem()->data(0, Qt::UserRole).toInt();
    grid.setColumnHidden(column, false);
    const int row = grid.currentIndex().isValid() ? grid.currentIndex().row() : 0;
    const auto index = model->index(row, column);
    if (index.isValid()) {
        grid.setCurrentIndex(index);
        grid.scrollTo(index, QAbstractItemView::EnsureVisible);
    } else {
        auto* header = grid.horizontalHeader();
        const int visual = header->visualIndex(column);
        int sections = 0;
        for (int i = 0; i < visual; ++i)
            if (!header->isSectionHidden(header->logicalIndex(i)))
                ++sections;
        grid.horizontalScrollBar()->setValue(grid.horizontalScrollMode() == QAbstractItemView::ScrollPerPixel
            ? header->sectionPosition(column) : sections);
    }
    grid.setFocus();
}

void copySelection(QTableView* grid,bool headers){
    try{auto text=resultSelectionText(grid,headers);if(!text.isNull())QApplication::clipboard()->setText(text);}
    catch(const std::exception& e){quesail::ui::MessageDialog::information(grid,"选择范围过大",QString::fromUtf8(e.what()));}
}
void copySelectionAs(QTableView* grid, CopyAsFormat format) {
    try {
        const auto text = formatSelectionAs(grid, format);
        if (!text.isEmpty())
            QApplication::clipboard()->setText(text);
    } catch (const std::exception& e) {
        quesail::ui::MessageDialog::information(grid, "选择范围过大", QString::fromUtf8(e.what()));
    }
}
constexpr int kDefaultResultRowHeight = 24;
constexpr int kMinResultRowHeight = 20;
constexpr int kMaxResultRowHeight = 320;

QVector<int> targetRowsForRowHeight(QTableView* grid, const QModelIndex& index) {
    QVector<int> rows;
    if (!grid || !grid->model())
        return rows;
    if (grid->selectionModel()) {
        QSet<int> seen;
        for (const auto& idx : grid->selectionModel()->selectedIndexes()) {
            if (idx.isValid() && !seen.contains(idx.row())) {
                seen.insert(idx.row());
                rows.push_back(idx.row());
            }
        }
        std::sort(rows.begin(), rows.end());
    }
    if (rows.isEmpty() && index.isValid())
        rows.push_back(index.row());
    return rows;
}

int fittedResultRowHeight(QTableView* grid, int row) {
    if (!grid || !grid->model() || row < 0 || row >= grid->model()->rowCount())
        return kDefaultResultRowHeight;
    const auto* model = grid->model();
    const QFontMetrics fm(grid->font());
    const int cols = qMin(model->columnCount(), 256);
    int best = kDefaultResultRowHeight;
    for (int col = 0; col < cols; ++col) {
        if (grid->isColumnHidden(col))
            continue;
        const QString text = model->index(row, col).data(Qt::DisplayRole).toString();
        if (text.isEmpty())
            continue;
        const int colWidth = qMax(48, grid->columnWidth(col) - 12);
        const QRect bounds = fm.boundingRect(QRect(0, 0, colWidth, 10000),
                                             Qt::TextWordWrap | Qt::AlignLeft | Qt::AlignTop,
                                             text);
        best = qMax(best, bounds.height() + 8);
        if (best >= kMaxResultRowHeight)
            return kMaxResultRowHeight;
    }
    return qBound(kDefaultResultRowHeight, best, kMaxResultRowHeight);
}
}

void inspectCell(QTableView* grid,const QModelIndex& index){
    if(!grid || !index.isValid() || !index.model())return;
    QPointer<QAbstractItemModel> modelPtr = grid->model();
    QPersistentModelIndex persistent(index);
    const auto value=index.data(Qt::UserRole);const auto name=modelPtr->headerData(index.column(),Qt::Horizontal,Qt::UserRole).toString();
    const bool editable = (index.flags() & Qt::ItemIsEditable) != 0;
    Dialog dialog(grid);dialog.setObjectName("resultCellDialog");
    const auto title = name + quesail::trText(QString(" · 第 %1 行")).arg(index.row()+1);
    dialog.setWindowTitle(title);dialog.resize(760,540);
    const bool binary=value.userType()==QMetaType::QByteArray,isNull=!value.isValid() || value.isNull();
    const auto summary = isNull?QString("NULL"):binary?quesail::trText(QString("二进制 · %1 字节")).arg(value.toByteArray().size()):quesail::trText(QString("文本 · %1 字符")).arg(value.toString().size());
    auto* layout = databaseActionForm::layout(dialog, title, summary, "database");
    auto* panel = databaseActionForm::panel(layout, "databaseActionPanel", 1);
    auto* tabs=new QTabWidget;panel->addWidget(tabs,1);
    const QString initialEditorText = editable
        ? (isNull ? QString{} : index.data(Qt::EditRole).toString())
        : (binary ? QString::fromLatin1(value.toByteArray().toHex(' ')) : valueText(value));
    QJsonDocument parsedJson;
    const QString rawStringValue = (!isNull && !binary) ? value.toString() : QString();
    const bool textLooksJson = !isNull && !binary && quesail::ui::looksLikeJsonText(rawStringValue, &parsedJson);
    QString formattedXml;
    const bool textLooksXml = !isNull && !binary && !textLooksJson &&
                              quesail::ui::looksLikeXmlText(rawStringValue, &formattedXml);
    const bool textLooksToml = !isNull && !binary && !textLooksJson && !textLooksXml &&
                               quesail::ui::looksLikeTomlText(rawStringValue);
    const bool textLooksYaml = !isNull && !binary && !textLooksJson && !textLooksXml && !textLooksToml &&
                               quesail::ui::looksLikeYamlText(rawStringValue);

    auto* mainEditor = new quesail::ui::StructuredCodeEdit;
    mainEditor->setObjectName("resultCellText");
    mainEditor->setReadOnly(!editable);
    if (textLooksJson)
        mainEditor->setFormat(quesail::ui::StructuredCodeFormat::Json);
    else if (textLooksXml)
        mainEditor->setFormat(quesail::ui::StructuredCodeFormat::Xml);
    else if (textLooksToml)
        mainEditor->setFormat(quesail::ui::StructuredCodeFormat::Toml);
    else if (textLooksYaml)
        mainEditor->setFormat(quesail::ui::StructuredCodeFormat::Yaml);
    else
        mainEditor->setFormat(quesail::ui::StructuredCodeFormat::Plain);
    mainEditor->setPlainText(initialEditorText);
    tabs->addTab(mainEditor, binary ? QStringLiteral("十六进制") : QStringLiteral("文本"));
    if (editable && isNull)
        mainEditor->setPlaceholderText(QStringLiteral("NULL"));
    if (binary) {
        auto* hexViewer = new quesail::ui::HexViewerWidget;
        hexViewer->setObjectName(QStringLiteral("resultCellHex"));
        hexViewer->setData(value.toByteArray());
        tabs->addTab(hexViewer, QStringLiteral("Hex 三栏"));
    }
    if (textLooksJson) {
        auto* jsonViewer = new quesail::ui::JsonViewerWidget;
        jsonViewer->setEditorObjectName(QStringLiteral("resultCellJson"));
        jsonViewer->setReadOnly(true);
        jsonViewer->setJsonFeaturesEnabled(true);
        jsonViewer->setPlainText(QString::fromUtf8(parsedJson.toJson(QJsonDocument::Indented)));
        tabs->addTab(jsonViewer, QStringLiteral("JSON"));
    } else if (textLooksXml) {
        auto* xmlViewer = new quesail::ui::StructuredCodeViewerWidget;
        xmlViewer->setEditorObjectName(QStringLiteral("resultCellXml"));
        xmlViewer->setFormat(quesail::ui::StructuredCodeFormat::Xml);
        xmlViewer->setReadOnly(true);
        xmlViewer->setPlainText(formattedXml);
        tabs->addTab(xmlViewer, QStringLiteral("XML"));
    } else if (textLooksYaml) {
        auto* yamlViewer = new quesail::ui::StructuredCodeViewerWidget;
        yamlViewer->setEditorObjectName(QStringLiteral("resultCellYaml"));
        yamlViewer->setFormat(quesail::ui::StructuredCodeFormat::Yaml);
        yamlViewer->setReadOnly(true);
        yamlViewer->setPlainText(rawStringValue);
        tabs->addTab(yamlViewer, QStringLiteral("YAML"));
    } else if (textLooksToml) {
        auto* tomlViewer = new quesail::ui::StructuredCodeViewerWidget;
        tomlViewer->setEditorObjectName(QStringLiteral("resultCellToml"));
        tomlViewer->setFormat(quesail::ui::StructuredCodeFormat::Toml);
        tomlViewer->setReadOnly(true);
        tomlViewer->setPlainText(rawStringValue);
        tabs->addTab(tomlViewer, QStringLiteral("TOML"));
    }
    auto* feedback = databaseActionForm::message({});
    feedback->hide();
    panel->addWidget(feedback);
    auto* footer = databaseActionForm::footerBar(layout);
    auto* copy = new PushButton("复制原值", &dialog);
    copy->setAutoDefault(false);
    auto* copied = databaseActionForm::message("已复制");
    copied->hide();
    footer->addWidget(copy);
    footer->addWidget(copied);
    footer->addStretch();
    if (editable) {
        auto* setNullBtn = new PushButton("设为 NULL", &dialog);
        setNullBtn->setObjectName(QStringLiteral("resultCellSetNull"));
        setNullBtn->setAutoDefault(false);
        auto* applyBtn = new PushButton("应用修改", &dialog);
        applyBtn->setObjectName(QStringLiteral("resultCellApply"));
        applyBtn->setProperty("primary", true);
        applyBtn->setAutoDefault(false);
        footer->addWidget(setNullBtn);
        footer->addWidget(applyBtn);
        QObject::connect(setNullBtn, &QPushButton::clicked, &dialog, [modelPtr, persistent, &dialog] {
            if (modelPtr && persistent.isValid())
                modelPtr->setData(persistent, QVariant{});
            dialog.accept();
        });
        QObject::connect(applyBtn, &QPushButton::clicked, &dialog, [modelPtr, persistent, mainEditor, feedback, &dialog] {
            if (!modelPtr || !persistent.isValid()) {
                dialog.reject();
                return;
            }
            if (!modelPtr->setData(persistent, mainEditor->toPlainText())) {
                feedback->setText(quesail::trText(QStringLiteral("值格式无效或超出允许长度，未能写入单元格")));
                feedback->show();
                return;
            }
            dialog.accept();
        });
    }
    auto* close = new PushButton("关闭", &dialog);
    if (!editable) {
        close->setProperty("primary", true);
        close->setDefault(true);
    }
    footer->addWidget(close);
    QObject::connect(copy,&QPushButton::clicked,&dialog,[value, copied]{QApplication::clipboard()->setText(valueText(value)); copied->show();});
    QObject::connect(close,&QPushButton::clicked,&dialog,&QDialog::reject);
    dialog.exec();
}

void retainResultColumnVisibility(QTableView& grid) {
    auto* model = grid.model();
    if (!model)
        return;
    struct Visibility {
        QStringList names;
        QSet<int> hidden;
    };
    const auto before = std::make_shared<Visibility>();
    QObject::connect(model, &QAbstractItemModel::modelAboutToBeReset, &grid, [&grid, model, before] {
        before->names = columnNames(*model);
        before->hidden.clear();
        for (int column = 0; column < model->columnCount(); ++column)
            if (grid.isColumnHidden(column))
                before->hidden.insert(column);
    });
    QObject::connect(model, &QAbstractItemModel::modelReset, &grid, [&grid, model, before] {
        const bool sameColumns = before->names == columnNames(*model);
        for (int column = 0; column < model->columnCount(); ++column)
            grid.setColumnHidden(column, sameColumns && before->hidden.contains(column));
    });
}

void selectFilteredColumnItems(QTreeWidget& list, bool checked) {
    const QSignalBlocker blocker(&list);
    for (int i = 0; i < list.topLevelItemCount(); ++i) {
        if (auto* item = list.topLevelItem(i); item && !item->isHidden())
            item->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
    }
}

void invertFilteredColumnItems(QTreeWidget& list) {
    const QSignalBlocker blocker(&list);
    for (int i = 0; i < list.topLevelItemCount(); ++i) {
        if (auto* item = list.topLevelItem(i); item && !item->isHidden())
            item->setCheckState(0, item->checkState(0) == Qt::Checked ? Qt::Unchecked : Qt::Checked);
    }
}

QString columnCommentAt(const QAbstractItemModel& model, int column) {
    if (column < 0 || column >= model.columnCount())
        return {};
    return model.headerData(column, Qt::Horizontal, kColumnCommentRole).toString().trimmed();
}

QString resultSelectionSqlInsert(QTableView* grid) {
    return formatSelectionAs(grid, CopyAsFormat::SqlInsert);
}

QString formatGridSqlLiteral(const QVariant& value, quesail::DatabaseKind dialect,
                             const QString& columnType) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");

    if (!columnType.trimmed().isEmpty() && quesail::isBitColumnType(columnType)) {
        if (quesail::isMySqlFamily(dialect) && value.userType() == QMetaType::QByteArray) {
            const QByteArray bytes = value.toByteArray();
            return bytes.isEmpty()
                ? QStringLiteral("b'0'")
                : (QStringLiteral("0x") + QString::fromLatin1(bytes.toHex()));
        }
        const QString bitText = quesail::formatBitCellValue(value, columnType);
        if (!bitText.isEmpty())
            return bitText;
    }

    if (value.userType() == QMetaType::QByteArray) {
        const QString hex = QString::fromLatin1(value.toByteArray().toHex());
        if (quesail::usesPostgresResultValues(dialect))
            return QStringLiteral("'\\x") + hex + QStringLiteral("'::bytea");
        if (dialect == quesail::DatabaseKind::SQLServer || dialect == quesail::DatabaseKind::Dameng)
            return QStringLiteral("0x") + hex;
        if (quesail::usesOracleSql(dialect) || dialect == quesail::DatabaseKind::YashanDb)
            return QStringLiteral("HEXTORAW('") + hex + QStringLiteral("')");
        return QStringLiteral("X'") + hex + QLatin1Char('\'');
    }

    return sqlLiteral(value);
}

namespace {
class TransposedResultTableModel final : public QAbstractTableModel {
public:
    TransposedResultTableModel(const QAbstractItemModel* source, int maxRows, QObject* parent)
        : QAbstractTableModel(parent), source_(source), maxRows_(qMax(1, maxRows)) {
        if (source_) {
            displayedRows_ = qBound(0, source_->rowCount(), maxRows_);
            connect(source_, &QAbstractItemModel::modelReset, this, &TransposedResultTableModel::refreshFromSource);
            connect(source_, &QAbstractItemModel::layoutChanged, this, [this] { refreshFromSource(); });
            connect(source_, &QAbstractItemModel::rowsInserted, this, [this] { refreshFromSource(); });
            connect(source_, &QAbstractItemModel::rowsRemoved, this, [this] { refreshFromSource(); });
            connect(source_, &QAbstractItemModel::columnsInserted, this, [this] { refreshFromSource(); });
            connect(source_, &QAbstractItemModel::columnsRemoved, this, [this] { refreshFromSource(); });
            connect(source_, &QAbstractItemModel::headerDataChanged, this, [this] { refreshFromSource(); });
            connect(source_, &QAbstractItemModel::dataChanged, this,
                    [this](const QModelIndex& topLeft, const QModelIndex& bottomRight) {
                        if (!source_) return;
                        if (source_->rowCount() != displayedRows_ && source_->rowCount() <= maxRows_) {
                            refreshFromSource();
                            return;
                        }
                        const int minField = qBound(0, topLeft.column(), qMax(0, rowCount() - 1));
                        const int maxField = qBound(minField, bottomRight.column(), qMax(0, rowCount() - 1));
                        const int minRecCol = qBound(3, 3 + topLeft.row(), qMax(3, columnCount() - 1));
                        const int maxRecCol = qBound(minRecCol, 3 + bottomRight.row(), qMax(3, columnCount() - 1));
                        if (rowCount() > 0 && columnCount() > 3)
                            emit dataChanged(index(minField, minRecCol), index(maxField, maxRecCol));
                    });
        }
    }

    int rowCount(const QModelIndex& parent = {}) const override {
        return (parent.isValid() || !source_) ? 0 : source_->columnCount();
    }

    int columnCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : 3 + displayedRows_;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Vertical)
            return section + 1;
        if (section == 0)
            return quesail::trText(QStringLiteral("字段名"));
        if (section == 1)
            return quesail::trText(QStringLiteral("类型"));
        if (section == 2)
            return quesail::trText(QStringLiteral("注释"));
        return quesail::trText(QStringLiteral("行 %1")).arg(section - 2);
    }

    QVariant data(const QModelIndex& idx, int role) const override {
        if (!source_ || !idx.isValid() || idx.row() < 0 || idx.row() >= source_->columnCount())
            return {};
        if (role == Qt::FontRole && idx.column() == 0) {
            QFont bold;
            bold.setBold(true);
            return bold;
        }
        if (role != Qt::DisplayRole && role != Qt::ToolTipRole && role != Qt::UserRole)
            return {};
        const int srcCol = idx.row();
        if (idx.column() == 0) {
            QString name = source_->headerData(srcCol, Qt::Horizontal, Qt::UserRole).toString().trimmed();
            if (name.isEmpty())
                name = source_->headerData(srcCol, Qt::Horizontal, Qt::DisplayRole).toString().section(QLatin1Char('\n'), 0, 0);
            return name;
        }
        if (idx.column() == 1) {
            if (const auto* rm = dynamic_cast<const ResultModel*>(source_.data()))
                return rm->result().columnTypes.value(srcCol);
            const QString headerText = source_->headerData(srcCol, Qt::Horizontal, Qt::DisplayRole).toString();
            return headerText.section(QLatin1Char('\n'), 1, 1);
        }
        if (idx.column() == 2) {
            return columnCommentAt(*source_, srcCol);
        }
        const int srcRow = idx.column() - 3;
        if (srcRow < 0 || srcRow >= displayedRows_)
            return {};
        if (role == Qt::UserRole) {
            const QVariant raw = source_->data(source_->index(srcRow, srcCol), Qt::UserRole);
            if (raw.isValid())
                return raw;
        }
        return source_->data(source_->index(srcRow, srcCol), Qt::DisplayRole);
    }

private:
    void refreshFromSource() {
        beginResetModel();
        displayedRows_ = source_ ? qBound(0, source_->rowCount(), maxRows_) : 0;
        endResetModel();
    }

    QPointer<const QAbstractItemModel> source_;
    int maxRows_ = 50;
    int displayedRows_ = 0;
};

class TransposedResultGrid final : public ObjectGrid {
public:
    explicit TransposedResultGrid(QWidget* parent = nullptr)
        : ObjectGrid(parent), frozenView_(new QTableView(this)) {
        frozenView_->setObjectName(QStringLiteral("frozenTransposedColumnsView"));
        frozenView_->setFocusPolicy(Qt::NoFocus);
        frozenView_->setAlternatingRowColors(true);
        frozenView_->setSelectionBehavior(QAbstractItemView::SelectItems);
        frozenView_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        frozenView_->setEditTriggers(QAbstractItemView::NoEditTriggers);
        frozenView_->setWordWrap(false);
        frozenView_->setFrameShape(QFrame::NoFrame);
        frozenView_->verticalHeader()->hide();
        frozenView_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        frozenView_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        frozenView_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        frozenView_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        frozenView_->setSortingEnabled(false);

        setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);

        installResultHeader(this);
        installResultHeader(frozenView_);

        if (auto* fh = frozenView_->horizontalHeader()) {
            fh->setSectionResizeMode(QHeaderView::Interactive);
            fh->setStretchLastSection(false);
            fh->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            fh->setHighlightSections(false);
            connect(fh, &QHeaderView::sectionResized, this, [this](int logical, int, int newSize) {
                if (syncingWidth_ || logical < 0 || logical > 1)
                    return;
                syncingWidth_ = true;
                setColumnWidth(logical, newSize);
                syncingWidth_ = false;
                updateFrozenGeometry();
            });
        }

        if (auto* mh = horizontalHeader()) {
            connect(mh, &QHeaderView::sectionResized, this, [this](int logical, int, int newSize) {
                if (syncingWidth_ || !frozenView_ || logical < 0 || logical > 1)
                    return;
                syncingWidth_ = true;
                frozenView_->setColumnWidth(logical, newSize);
                syncingWidth_ = false;
                updateFrozenGeometry();
            });
        }

        if (auto* mv = verticalHeader()) {
            connect(mv, &QHeaderView::sectionResized, this, [this](int logical, int, int newSize) {
                if (frozenView_ && logical >= 0)
                    frozenView_->setRowHeight(logical, newSize);
            });
        }

        if (auto* vsb = verticalScrollBar(); vsb && frozenView_->verticalScrollBar()) {
            connect(vsb, &QAbstractSlider::valueChanged, this, [this](int value) {
                if (syncingScroll_ || !frozenView_ || !frozenView_->verticalScrollBar())
                    return;
                syncingScroll_ = true;
                frozenView_->verticalScrollBar()->setValue(value);
                syncingScroll_ = false;
            });
            connect(frozenView_->verticalScrollBar(), &QAbstractSlider::valueChanged, this, [this](int value) {
                if (syncingScroll_ || !verticalScrollBar())
                    return;
                syncingScroll_ = true;
                verticalScrollBar()->setValue(value);
                syncingScroll_ = false;
            });
        }

        viewport()->stackUnder(frozenView_);
        bindThemeRefresh(this, [this] { applyFrozenTheme(); });
        frozenView_->hide();
    }

    void setFreezeFieldColumns(bool freeze) {
        if (freezeFieldColumns_ == freeze)
            return;
        freezeFieldColumns_ = freeze;
        syncFrozenColumns();
    }

    bool freezeFieldColumns() const { return freezeFieldColumns_; }

    void setModel(QAbstractItemModel* model) override {
        ObjectGrid::setModel(model);
        if (model) {
            connect(model, &QAbstractItemModel::modelReset, this, &TransposedResultGrid::syncFrozenColumns,
                    Qt::UniqueConnection);
            connect(model, &QAbstractItemModel::layoutChanged, this, &TransposedResultGrid::syncFrozenColumns,
                    Qt::UniqueConnection);
        }
        syncFrozenColumns();
    }

    void syncFrozenColumns() {
        if (!frozenView_)
            return;
        auto* m = model();
        if (!freezeFieldColumns_ || !m || m->columnCount() <= 0) {
            frozenView_->hide();
            return;
        }
        if (frozenView_->model() != m)
            frozenView_->setModel(m);
        if (selectionModel() && frozenView_->selectionModel() != selectionModel())
            frozenView_->setSelectionModel(selectionModel());

        const int cols = m->columnCount();
        syncingWidth_ = true;
        for (int c = 0; c < cols; ++c) {
            const bool keep = (c == 0 || c == 1) && !isColumnHidden(c);
            frozenView_->setColumnHidden(c, !keep);
            if (keep)
                frozenView_->setColumnWidth(c, columnWidth(c));
        }
        syncingWidth_ = false;

        if (auto* vh = verticalHeader(); vh && frozenView_->verticalHeader()) {
            frozenView_->verticalHeader()->setDefaultSectionSize(vh->defaultSectionSize());
            const int rows = m->rowCount();
            for (int r = 0; r < rows; ++r)
                frozenView_->setRowHeight(r, rowHeight(r));
        }

        updateFrozenGeometry();
        if (frozenView_->width() > 0 && isVisible()) {
            frozenView_->show();
            frozenView_->raise();
        } else if (!freezeFieldColumns_) {
            frozenView_->hide();
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        ObjectGrid::resizeEvent(event);
        updateFrozenGeometry();
    }

    void showEvent(QShowEvent* event) override {
        ObjectGrid::showEvent(event);
        syncFrozenColumns();
    }

    QModelIndex moveCursor(CursorAction cursorAction, Qt::KeyboardModifiers modifiers) override {
        const QModelIndex current = ObjectGrid::moveCursor(cursorAction, modifiers);
        if (freezeFieldColumns_ && frozenView_ && frozenView_->isVisible() &&
            cursorAction == MoveLeft && current.column() > 1 && horizontalScrollBar()) {
            const int x = visualRect(current).topLeft().x();
            if (x < frozenView_->width()) {
                const int shifted = horizontalScrollBar()->value() - (frozenView_->width() - x);
                horizontalScrollBar()->setValue(qMax(0, shifted));
            }
        }
        return current;
    }

    void scrollTo(const QModelIndex& index, ScrollHint hint = EnsureVisible) override {
        if (freezeFieldColumns_ && index.isValid() && index.column() < 2) {
            const int prevH = horizontalScrollBar() ? horizontalScrollBar()->value() : 0;
            ObjectGrid::scrollTo(index, hint);
            if (horizontalScrollBar())
                horizontalScrollBar()->setValue(prevH);
            updateFrozenGeometry();
            return;
        }
        ObjectGrid::scrollTo(index, hint);
        updateFrozenGeometry();
    }

private:
    void applyFrozenTheme() {
        if (!frozenView_)
            return;
        const auto& c = quesail::activeThemeSpec().colors;
        frozenView_->setStyleSheet(QStringLiteral(
            "QTableView#frozenTransposedColumnsView { border:0; border-right:1px solid %1; background:%2; }")
                                       .arg(c.border, c.bgSurface));
    }

    void updateFrozenGeometry() {
        if (!frozenView_ || !freezeFieldColumns_ || !model())
            return;
        int frozenWidth = 0;
        if (model()->columnCount() > 0 && !isColumnHidden(0))
            frozenWidth += columnWidth(0);
        if (model()->columnCount() > 1 && !isColumnHidden(1))
            frozenWidth += columnWidth(1);

        const int vHeaderW = (verticalHeader() && !verticalHeader()->isHidden()) ? verticalHeader()->width() : 0;
        const int hHeaderH = (horizontalHeader() && !horizontalHeader()->isHidden()) ? horizontalHeader()->height() : 0;
        if (frozenView_->horizontalHeader())
            frozenView_->horizontalHeader()->setFixedHeight(qMax(0, hHeaderH));

        frozenView_->setGeometry(vHeaderW + frameWidth(), frameWidth(), frozenWidth,
                                 viewport()->height() + hHeaderH);
        if (frozenWidth > 0 && isVisible()) {
            frozenView_->show();
            frozenView_->raise();
        } else if (frozenWidth <= 0) {
            frozenView_->hide();
        }
    }

    QTableView* frozenView_ = nullptr;
    bool freezeFieldColumns_ = true;
    bool syncingWidth_ = false;
    bool syncingScroll_ = false;
};
} // namespace

QAbstractTableModel* createTransposedResultModel(const QAbstractItemModel* source, int maxRows, QObject* parent) {
    return new TransposedResultTableModel(source, maxRows, parent);
}

ObjectGrid* createTransposedResultGrid(QWidget* parent) {
    return new TransposedResultGrid(parent);
}

void setTransposedResultGridFreezeFieldColumns(QTableView* grid, bool freeze) {
    if (auto* tg = dynamic_cast<TransposedResultGrid*>(grid))
        tg->setFreezeFieldColumns(freeze);
}

bool transposedResultGridFreezeFieldColumns(const QTableView* grid) {
    const auto* tg = dynamic_cast<const TransposedResultGrid*>(grid);
    return tg ? tg->freezeFieldColumns() : false;
}

void syncTransposedResultGridFrozenColumns(QTableView* grid) {
    if (auto* tg = dynamic_cast<TransposedResultGrid*>(grid))
        tg->syncFrozenColumns();
}

void showTransposedResultDialog(QTableView* grid) {
    if (!grid || !grid->model() || grid->model()->columnCount() <= 0)
        return;
    Dialog dialog(grid);
    dialog.setObjectName(QStringLiteral("transposedResultDialog"));
    dialog.setWindowTitle(QStringLiteral("转置视图（含字段类型与注释）"));
    dialog.resize(860, 560);
    auto* layout = new QVBoxLayout(&dialog);
    auto* view = createTransposedResultGrid(&dialog);
    view->setObjectName(QStringLiteral("transposedResultGrid"));
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setAlternatingRowColors(true);
    auto* transposed = createTransposedResultModel(grid->model(), 50, &dialog);
    view->setModel(transposed);
    view->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    view->horizontalHeader()->setDefaultSectionSize(165);
    autoFitGridColumns(view, kDefaultMaxGridColumnWidth);
    syncTransposedResultGridFrozenColumns(view);
    layout->addWidget(view, 1);
    auto* closeBtn = new PushButton(QStringLiteral("关闭"), &dialog);
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    layout->addWidget(closeBtn, 0, Qt::AlignRight);
    dialog.exec();
}

void editResultColumns(QTableView& grid) { chooseColumns(grid, true); }
void jumpToResultColumn(QTableView& grid) { chooseColumns(grid, false); }

QStringList currentGridColumnOrder(const QTableView& grid) {
    auto* model = grid.model();
    auto* header = grid.horizontalHeader();
    if (!model || !header || header->count() <= 0)
        return {};
    QStringList names;
    names.reserve(header->count());
    for (int visual = 0; visual < header->count(); ++visual) {
        const int logical = header->logicalIndex(visual);
        if (logical < 0 || logical >= model->columnCount())
            continue;
        QString colName = model->headerData(logical, Qt::Horizontal, Qt::UserRole).toString().trimmed();
        if (colName.isEmpty())
            colName = model->headerData(logical, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
        names << colName;
    }
    return names;
}

QStringList loadSavedGridColumnOrder(const QString& tableKey) {
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return {};
    QSettings settings;
    return settings.value(QStringLiteral("grid/columnOrder/") + trimmed).toStringList();
}

bool applySavedGridColumnOrder(QTableView& grid, const QString& tableKey) {
    const QStringList saved = loadSavedGridColumnOrder(tableKey);
    auto* model = grid.model();
    auto* header = grid.horizontalHeader();
    if (saved.isEmpty() || !model || !header || model->columnCount() <= 1)
        return false;
    QHash<QString, int> logicalByName;
    for (int col = 0; col < model->columnCount(); ++col) {
        QString name = model->headerData(col, Qt::Horizontal, Qt::UserRole).toString().trimmed();
        if (name.isEmpty())
            name = model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
        if (!name.isEmpty() && !logicalByName.contains(name))
            logicalByName.insert(name, col);
    }
    int targetVisual = 0;
    for (const QString& name : saved) {
        const auto it = logicalByName.constFind(name);
        if (it == logicalByName.cend())
            continue;
        const int logical = it.value();
        const int currentVisual = header->visualIndex(logical);
        if (currentVisual >= 0 && currentVisual != targetVisual)
            header->moveSection(currentVisual, targetVisual);
        ++targetVisual;
    }
    return targetVisual > 0;
}

void saveGridColumnOrder(const QTableView& grid, const QString& tableKey) {
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return;
    const QStringList order = currentGridColumnOrder(grid);
    if (order.isEmpty())
        return;
    QSettings settings;
    settings.setValue(QStringLiteral("grid/columnOrder/") + trimmed, order);
}

void resetGridColumnOrder(QTableView& grid, const QString& tableKey) {
    const QString trimmed = tableKey.trimmed();
    if (!trimmed.isEmpty()) {
        QSettings settings;
        settings.remove(QStringLiteral("grid/columnOrder/") + trimmed);
    }
    if (auto* header = grid.horizontalHeader()) {
        for (int logical = 0; logical < header->count(); ++logical) {
            const int currentVisual = header->visualIndex(logical);
            if (currentVisual >= 0 && currentVisual != logical)
                header->moveSection(currentVisual, logical);
        }
    }
}

QString resultSelectionText(QTableView* grid,bool includeHeaders,int valueRole){
    const auto snapshot = extractSelection(grid, valueRole);
    if (snapshot.columns.isEmpty() || snapshot.rows.isEmpty())
        return {};
    QString text;
    auto append=[&](const QString& value){if(text.size()+value.size()>maxCopyChars)throw std::runtime_error("复制内容超过 4 MiB，请缩小选择范围或使用导出。");text+=value;};
    if(includeHeaders){bool first=true;for(const auto& header:snapshot.headers){if(!first)append("\t");append(tsvField(header));first=false;}append("\n");}
    for (int r = 0; r < snapshot.rows.size(); ++r) {
        if (r > 0) append("\n");
        const auto& row = snapshot.rows.at(r);
        for (int c = 0; c < row.size(); ++c) {
            if (c > 0) append("\t");
            if (row.at(c).has_value())
                append(tsvField(valueText(*row.at(c))));
        }
    }
    return text;
}
void configureResultGrid(ObjectGrid* grid, std::function<void(QMenu&, const QModelIndex&)> appendActions){
    retainResultColumnVisibility(*grid);
    if (auto* resultModel = dynamic_cast<ResultModel*>(grid->model())) {
        if (auto* selection = grid->selectionModel()) {
            QObject::connect(selection, &QItemSelectionModel::currentChanged, grid,
                             [resultModel](const QModelIndex& current, const QModelIndex&) {
                                 resultModel->setHighlightedMatchValue(
                                     current.isValid()
                                         ? std::optional<QVariant>(resultModel->data(current, Qt::UserRole))
                                         : std::nullopt);
                             });
        }
    }
    grid->setAlternatingRowColors(true);grid->setSelectionBehavior(QAbstractItemView::SelectItems);grid->setSelectionMode(QAbstractItemView::ExtendedSelection);grid->setEditTriggers(QAbstractItemView::NoEditTriggers);grid->setWordWrap(false);
    auto* verticalHeader = grid->verticalHeader();
    verticalHeader->setSectionResizeMode(QHeaderView::Interactive);
    verticalHeader->setDefaultSectionSize(kDefaultResultRowHeight);
    verticalHeader->setMinimumSectionSize(kMinResultRowHeight);
    verticalHeader->setMinimumWidth(38);
    verticalHeader->setHighlightSections(true);
    auto* header=grid->horizontalHeader();
    installResultHeader(grid);
    header=grid->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);header->setDefaultSectionSize(155);header->setStretchLastSection(false);header->setDefaultAlignment(Qt::AlignLeft|Qt::AlignVCenter);header->setSectionsMovable(true);header->setHighlightSections(false);
    auto* copy=new QShortcut(QKeySequence::Copy,grid);copy->setContext(Qt::WidgetWithChildrenShortcut);QObject::connect(copy,&QShortcut::activated,grid,[grid]{copySelection(grid,false);});
    auto* inspect=new QShortcut(QKeySequence(Qt::Key_F2),grid);inspect->setContext(Qt::WidgetWithChildrenShortcut);QObject::connect(inspect,&QShortcut::activated,grid,[grid]{inspectCell(grid,grid->currentIndex());});
    QObject::connect(grid,&QTableView::doubleClicked,grid,[grid](const QModelIndex& index) {
        if (grid->editTriggers().testFlag(QAbstractItemView::DoubleClicked) && (index.flags() & Qt::ItemIsEditable))
            return;
        grid->afterDoubleClick(index,[grid](const QModelIndex& activated) { inspectCell(grid,activated); });
    });
    grid->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(grid,&QWidget::customContextMenuRequested,grid,[grid,appendActions=std::move(appendActions)](QPoint point) {
        const auto index=grid->indexAt(point);
        ContextMenu menu(grid);
        using Icon = QuickActionIcon;
        if (index.isValid()) {
            if (!grid->selectionModel()->isSelected(index)) grid->setCurrentIndex(index);
            addIconAction(menu,Icon::Views,"查看单元格",grid,[grid,index] { inspectCell(grid,index); })
                ->setShortcut(QKeySequence(Qt::Key_F2));
            addIconAction(menu, Icon::Transpose, "转置视图", grid, [grid] {
                showTransposedResultDialog(grid);
            })->setObjectName(QStringLiteral("resultViewTransposed"));
            addIconAction(menu, Icon::Views, "表单视图", grid, [grid, index] {
                showRecordFormDialog(grid, index.row());
            })->setObjectName(QStringLiteral("resultRecordForm"));
            menu.addSeparator();
            addIconAction(menu, Icon::Unfold, "自动调整行高", grid, [grid, index] {
                for (int row : targetRowsForRowHeight(grid, index))
                    grid->setRowHeight(row, fittedResultRowHeight(grid, row));
            });
            addIconAction(menu, Icon::Undo, "重置行高", grid, [grid, index] {
                for (int row : targetRowsForRowHeight(grid, index))
                    grid->setRowHeight(row, kDefaultResultRowHeight);
            });
            menu.addSeparator();
            addIconAction(menu,Icon::Copy,"复制",grid,[grid] { copySelection(grid,false); })->setShortcut(QKeySequence::Copy);
            addIconAction(menu,Icon::Copy,"复制并包含列名",grid,[grid] { copySelection(grid,true); });
            if (grid->model()) {
                const QString comment = columnCommentAt(*grid->model(), index.column());
                if (!comment.isEmpty()) {
                    addIconAction(menu, Icon::Copy, "复制列注释", grid, [comment] {
                        QApplication::clipboard()->setText(comment);
                    })->setObjectName(QStringLiteral("copyResultColumnComment"));
                }
            }
            auto* copyAs = addIconMenu(menu, Icon::Copy, "复制为");
            addIconAction(*copyAs, Icon::Copy, "复制为 Markdown", grid, [grid] { copySelectionAs(grid, CopyAsFormat::Markdown); });
            addIconAction(*copyAs, Icon::Copy, "复制为 JSON", grid, [grid] { copySelectionAs(grid, CopyAsFormat::Json); });
            addIconAction(*copyAs, Icon::Copy, "复制为 SQL INSERT", grid, [grid] { copySelectionAs(grid, CopyAsFormat::SqlInsert); });
            addIconAction(*copyAs, Icon::Copy, "复制为 SQL UPDATE", grid, [grid] { copySelectionAs(grid, CopyAsFormat::SqlUpdate); });
            addIconAction(*copyAs, Icon::Copy, "复制为 IN 列表", grid, [grid] { copySelectionAs(grid, CopyAsFormat::InList); });
            auto* quickFilter = addIconMenu(menu, Icon::Filter, "快速筛选 SQL");
            const auto addFilterOp = [&](const QString& label, quesail::QuickFilterOp op) {
                addIconAction(*quickFilter, Icon::Filter, label, grid, [grid, index, op] {
                    if (!grid->model() || !index.isValid())
                        return;
                    const QString col = grid->model()->headerData(index.column(), Qt::Horizontal, Qt::UserRole).toString();
                    const QVariant val = grid->model()->data(index, Qt::UserRole);
                    const auto dialect = gridDialect(grid);
                    const auto quoting = gridQuoting(grid);
                    const QString pred = quesail::buildQuickFilterSql(
                        col.isEmpty() ? QStringLiteral("col") : col, val, op, dialect, quoting);
                    QApplication::clipboard()->setText(pred);
                });
            };
            addFilterOp("复制 = 条件", quesail::QuickFilterOp::Equals);
            addFilterOp("复制 != 条件", quesail::QuickFilterOp::NotEquals);
            addFilterOp("复制 LIKE 条件", quesail::QuickFilterOp::Contains);
            addFilterOp("复制 IS NULL", quesail::QuickFilterOp::IsNull);
            addFilterOp("复制 IS NOT NULL", quesail::QuickFilterOp::IsNotNull);
            if (auto* resultModel = dynamic_cast<ResultModel*>(grid->model())) {
                const int col = index.column();
                const QVariant val = resultModel->data(index, Qt::UserRole);
                const bool isNullVal = !val.isValid() || val.isNull();
                const QString valText = val.userType() == QMetaType::QByteArray
                    ? QString::fromLatin1(val.toByteArray().toHex()) : val.toString();
                auto* freqAct = addIconAction(menu, Icon::Bi, "列值分布与排序", grid, [grid, resultModel, col] {
                    showColumnValueFrequencyDialog(grid, col, [resultModel, col](const QString& value, bool isNull) {
                        resultModel->setFilter(ResultModel::Filter{
                            col,
                            isNull ? ResultModel::FilterOperator::IsNull : ResultModel::FilterOperator::Equals,
                            isNull ? QString{} : value});
                    });
                });
                freqAct->setObjectName(QStringLiteral("gridColumnValueFrequency"));
                auto* filterMenu = addIconMenu(menu, Icon::Filter, "按当前值筛选结果");
                if (!isNullVal) {
                    addIconAction(*filterMenu, Icon::Filter, "等于当前值", grid, [resultModel, col, valText] {
                        resultModel->setFilter(ResultModel::Filter{col, ResultModel::FilterOperator::Equals, valText});
                    });
                    addIconAction(*filterMenu, Icon::Filter, "不等于当前值", grid, [resultModel, col, valText] {
                        resultModel->setFilter(ResultModel::Filter{col, ResultModel::FilterOperator::NotEquals, valText});
                    });
                    if (!valText.isEmpty()) {
                        addIconAction(*filterMenu, Icon::Filter, "包含当前值", grid, [resultModel, col, valText] {
                            resultModel->setFilter(ResultModel::Filter{col, ResultModel::FilterOperator::Contains, valText});
                        });
                    }
                }
                addIconAction(*filterMenu, Icon::Filter, "为 NULL", grid, [resultModel, col] {
                    resultModel->setFilter(ResultModel::Filter{col, ResultModel::FilterOperator::IsNull, {}});
                });
                addIconAction(*filterMenu, Icon::Filter, "非 NULL", grid, [resultModel, col] {
                    resultModel->setFilter(ResultModel::Filter{col, ResultModel::FilterOperator::IsNotNull, {}});
                });
                filterMenu->addSeparator();
                auto* clearAct = addIconAction(*filterMenu, Icon::Undo, "清除结果筛选", grid, [resultModel] {
                    resultModel->setFilter(std::nullopt);
                });
                clearAct->setEnabled(resultModel->hasFilter());

                auto* formatMenu = addIconMenu(menu, Icon::Edit, "列显示格式");
                const auto currentFmt = resultModel->columnFormat(col);
                const auto addFmt = [&](const QString& label, ResultModel::ColumnDisplayFormat fmt) {
                    auto* act = formatMenu->addAction(label, grid, [resultModel, col, fmt] {
                        resultModel->setColumnFormat(col, fmt);
                    });
                    act->setCheckable(true);
                    act->setChecked(currentFmt == fmt);
                };
                addFmt("默认格式", ResultModel::ColumnDisplayFormat::Default);
                addFmt("Unix 时间戳 (秒 · 本地)", ResultModel::ColumnDisplayFormat::UnixSeconds);
                addFmt("Unix 时间戳 (毫秒 · 本地)", ResultModel::ColumnDisplayFormat::UnixMilliseconds);
                addFmt("Unix 时间戳 (秒 · UTC)", ResultModel::ColumnDisplayFormat::UnixSecondsUtc);
                addFmt("Unix 时间戳 (毫秒 · UTC)", ResultModel::ColumnDisplayFormat::UnixMillisecondsUtc);
                addFmt("日期 (DD/MM/YYYY)", ResultModel::ColumnDisplayFormat::DateDmy);
                addFmt("日期时间 (DD/MM/YYYY HH:mm:ss)", ResultModel::ColumnDisplayFormat::DateTimeDmy);
                addFmt("UUID (RAW(16) / BINARY(16))", ResultModel::ColumnDisplayFormat::Uuid);
                formatMenu->addSeparator();
                auto* colorAct = formatMenu->addAction("按数据类型着色", grid, [resultModel](bool checked) {
                    resultModel->setTypeColorCodingEnabled(checked);
                });
                colorAct->setCheckable(true);
                colorAct->setChecked(resultModel->typeColorCodingEnabled());
                auto* highlightAct = formatMenu->addAction("高亮相同值单元格", grid, [resultModel, val](bool checked) {
                    resultModel->setHighlightMatchingValues(checked);
                    if (checked)
                        resultModel->setHighlightedMatchValue(val);
                });
                highlightAct->setCheckable(true);
                highlightAct->setChecked(resultModel->highlightMatchingValuesEnabled());
                auto* invisibleAct = menu.addAction("显示零宽与不可见字符", grid, [resultModel](bool checked) {
                    resultModel->setShowInvisibleChars(checked);
                });
                invisibleAct->setObjectName(QStringLiteral("gridToggleInvisibleChars"));
                invisibleAct->setCheckable(true);
                invisibleAct->setChecked(resultModel->showInvisibleChars());
            } else if (auto* dataModel = dynamic_cast<DataGridModel*>(grid->model())) {
                const int col = index.column();
                const QVariant val = dataModel->data(index, Qt::UserRole);
                auto* formatMenu = addIconMenu(menu, Icon::Edit, "列显示格式");
                const auto currentFmt = dataModel->columnFormat(col);
                const auto addFmt = [&](const QString& label, ResultModel::ColumnDisplayFormat fmt) {
                    auto* act = formatMenu->addAction(label, grid, [dataModel, col, fmt] {
                        dataModel->setColumnFormat(col, fmt);
                    });
                    act->setCheckable(true);
                    act->setChecked(currentFmt == fmt);
                };
                addFmt("默认格式", ResultModel::ColumnDisplayFormat::Default);
                addFmt("Unix 时间戳 (秒 · 本地)", ResultModel::ColumnDisplayFormat::UnixSeconds);
                addFmt("Unix 时间戳 (毫秒 · 本地)", ResultModel::ColumnDisplayFormat::UnixMilliseconds);
                addFmt("Unix 时间戳 (秒 · UTC)", ResultModel::ColumnDisplayFormat::UnixSecondsUtc);
                addFmt("Unix 时间戳 (毫秒 · UTC)", ResultModel::ColumnDisplayFormat::UnixMillisecondsUtc);
                addFmt("日期 (DD/MM/YYYY)", ResultModel::ColumnDisplayFormat::DateDmy);
                addFmt("日期时间 (DD/MM/YYYY HH:mm:ss)", ResultModel::ColumnDisplayFormat::DateTimeDmy);
                addFmt("UUID (RAW(16) / BINARY(16))", ResultModel::ColumnDisplayFormat::Uuid);
                formatMenu->addSeparator();
                auto* highlightAct = formatMenu->addAction("高亮相同值单元格", grid, [dataModel, val](bool checked) {
                    dataModel->setHighlightMatchingValues(checked);
                    if (checked)
                        dataModel->setHighlightedMatchValue(val);
                });
                highlightAct->setCheckable(true);
                highlightAct->setChecked(dataModel->highlightMatchingValuesEnabled());
                auto* invisibleAct = menu.addAction("显示零宽与不可见字符", grid, [dataModel](bool checked) {
                    dataModel->setShowInvisibleChars(checked);
                });
                invisibleAct->setObjectName(QStringLiteral("gridToggleInvisibleChars"));
                invisibleAct->setCheckable(true);
                invisibleAct->setChecked(dataModel->showInvisibleChars());
            }
            menu.addSeparator();
            addIconAction(menu,Icon::SelectAll,"全选",grid,&QTableView::selectAll);
        }
        const QString colOrderKey = grid->property("quesailColumnOrderKey").toString().trimmed();
        if (!colOrderKey.isEmpty() && grid->horizontalHeader() && grid->horizontalHeader()->count() > 1) {
            menu.addSeparator();
            addIconAction(menu, Icon::Check, QStringLiteral("保存当前列顺序"), grid, [grid, colOrderKey] {
                saveGridColumnOrder(*grid, colOrderKey);
            });
            auto* resetColAct = addIconAction(menu, Icon::Undo, QStringLiteral("重置列顺序"), grid, [grid, colOrderKey] {
                resetGridColumnOrder(*grid, colOrderKey);
            });
            resetColAct->setEnabled(!loadSavedGridColumnOrder(colOrderKey).isEmpty());
        }
        if (appendActions) appendActions(menu,index);
        if (!menu.isEmpty()) menu.execAt(grid->viewport()->mapToGlobal(point),grid);
    });
}

void showColumnValueFrequencyDialog(QTableView* grid, int column,
                                    const std::function<void(const QString&, bool)>& onFilter) {
    if (!grid || !grid->model() || column < 0 || column >= grid->model()->columnCount())
        return;
    auto* model = grid->model();
    const int rowCount = model->rowCount();
    QVector<QVariant> values;
    values.reserve(qMin(rowCount, 100000));
    for (int r = 0; r < rowCount && r < 100000; ++r)
        values << model->data(model->index(r, column), Qt::UserRole);

    auto freq = quesail::computeValueFrequencies(values);
    QString columnName = model->headerData(column, Qt::Horizontal, Qt::UserRole).toString().trimmed();
    if (columnName.isEmpty())
        columnName = model->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
    if (columnName.isEmpty())
        columnName = quesail::trText(QStringLiteral("第 %1 列")).arg(column + 1);

    Dialog dialog(grid);
    dialog.setObjectName(QStringLiteral("columnValueFrequencyDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("列值分布与排序 - %1")).arg(columnName));
    dialog.resize(620, 440);

    auto* layout = new QVBoxLayout(&dialog);
    auto* summary = new QLabel(&dialog);
    summary->setObjectName(QStringLiteral("columnFrequencySummary"));
    summary->setText(quesail::trText(QStringLiteral("共统计 %1 行 · 不同值 %2 个%3（点击表头“值”或“数量”可切换排序）"))
                         .arg(freq.totalRows)
                         .arg(freq.distinctCount)
                         .arg(freq.truncated ? QStringLiteral("（已按上限截断）") : QString{}));
    layout->addWidget(summary);

    auto* table = new QTableWidget(0, 3, &dialog);
    table->setObjectName(QStringLiteral("columnFrequencyTable"));
    table->setHorizontalHeaderLabels({QStringLiteral("值"), QStringLiteral("数量"), QStringLiteral("占比")});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 320);
    table->setColumnWidth(1, 110);
    layout->addWidget(table, 1);

    auto currentSort = quesail::ValueFrequencySort::CountDesc;
    const auto repopulate = [&] {
        QSignalBlocker blocker(table);
        table->setRowCount(freq.entries.size());
        for (int i = 0; i < freq.entries.size(); ++i) {
            const auto& entry = freq.entries.at(i);
            auto* valItem = new QTableWidgetItem(entry.displayValue);
            valItem->setData(Qt::UserRole, entry.isNull);
            if (entry.isNull) {
                QFont f = valItem->font();
                f.setItalic(true);
                valItem->setFont(f);
            }
            auto* cntItem = new QTableWidgetItem(QString::number(entry.count));
            cntItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            auto* pctItem = new QTableWidgetItem(QString::number(entry.percent, 'f', 2) + QLatin1Char('%'));
            pctItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            table->setItem(i, 0, valItem);
            table->setItem(i, 1, cntItem);
            table->setItem(i, 2, pctItem);
        }
        table->horizontalHeader()->setSortIndicatorShown(true);
        const int colIdx = (currentSort == quesail::ValueFrequencySort::ValueAsc ||
                            currentSort == quesail::ValueFrequencySort::ValueDesc) ? 0 : 1;
        const Qt::SortOrder order = (currentSort == quesail::ValueFrequencySort::ValueAsc ||
                                     currentSort == quesail::ValueFrequencySort::CountAsc)
            ? Qt::AscendingOrder : Qt::DescendingOrder;
        table->horizontalHeader()->setSortIndicator(colIdx, order);
    };
    repopulate();

    QObject::connect(table->horizontalHeader(), &QHeaderView::sectionClicked, &dialog, [&](int section) {
        if (section == 0) {
            currentSort = currentSort == quesail::ValueFrequencySort::ValueAsc
                ? quesail::ValueFrequencySort::ValueDesc
                : quesail::ValueFrequencySort::ValueAsc;
        } else if (section == 1 || section == 2) {
            currentSort = currentSort == quesail::ValueFrequencySort::CountDesc
                ? quesail::ValueFrequencySort::CountAsc
                : quesail::ValueFrequencySort::CountDesc;
        }
        quesail::sortValueFrequencies(freq.entries, currentSort);
        repopulate();
    });

    auto* buttons = new QHBoxLayout;
    auto* copyBtn = new PushButton(QStringLiteral("复制统计"), &dialog);
    copyBtn->setObjectName(QStringLiteral("columnFrequencyCopy"));
    buttons->addWidget(copyBtn);
    PushButton* filterBtn = nullptr;
    if (onFilter) {
        filterBtn = new PushButton(QStringLiteral("按选中值筛选"), &dialog);
        filterBtn->setObjectName(QStringLiteral("columnFrequencyFilter"));
        filterBtn->setEnabled(false);
        buttons->addWidget(filterBtn);
    }
    buttons->addStretch();
    auto* closeBtn = new PushButton(QStringLiteral("关闭"), &dialog);
    buttons->addWidget(closeBtn);
    layout->addLayout(buttons);

    QObject::connect(copyBtn, &QPushButton::clicked, &dialog, [&] {
        QStringList lines{QStringLiteral("值\t数量\t占比")};
        for (const auto& entry : std::as_const(freq.entries)) {
            lines << QStringLiteral("%1\t%2\t%3%")
                         .arg(entry.displayValue)
                         .arg(entry.count)
                         .arg(QString::number(entry.percent, 'f', 2));
        }
        QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')));
    });

    if (onFilter && filterBtn) {
        const auto triggerFilter = [&](int row) {
            if (row < 0 || row >= freq.entries.size())
                return;
            const auto& entry = freq.entries.at(row);
            onFilter(entry.displayValue, entry.isNull);
            dialog.accept();
        };
        QObject::connect(table, &QTableWidget::currentCellChanged, &dialog,
                         [filterBtn](int row, int, int, int) { filterBtn->setEnabled(row >= 0); });
        QObject::connect(filterBtn, &QPushButton::clicked, &dialog, [&] {
            triggerFilter(table->currentRow());
        });
        QObject::connect(table, &QTableWidget::cellDoubleClicked, &dialog, [&](int row, int) {
            triggerFilter(row);
        });
    }
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    dialog.exec();
}

RecordFormColumnWidths computeRecordFormColumnWidths(const QVector<RecordFormField>& fields,
                                                     int availableWidth) {
    RecordFormColumnWidths w;
    int maxNameChars = 6;
    int maxTypeChars = 4;
    int maxCommentChars = 0;
    bool hasComments = false;
    for (const auto& f : fields) {
        maxNameChars = qMax(maxNameChars, f.name.size());
        maxTypeChars = qMax(maxTypeChars, f.type.size());
        if (!f.comment.trimmed().isEmpty()) {
            hasComments = true;
            maxCommentChars = qMax(maxCommentChars, f.comment.trimmed().size());
        }
    }
    w.nameWidth = qBound(110, maxNameChars * 8 + 24, 260);
    w.typeWidth = qBound(72, maxTypeChars * 8 + 20, 160);
    w.commentWidth = hasComments ? qBound(80, maxCommentChars * 8 + 20, 180) : 0;
    const int safeTotal = qMax(availableWidth, w.nameWidth + w.typeWidth + w.commentWidth + 140);
    w.summaryWidth = qMax(140, safeTotal - w.nameWidth - w.typeWidth - w.commentWidth);
    return w;
}

QString formatRecordFormSummaryValue(const RecordFormField& field, int maxChars) {
    if (field.isNull)
        return QStringLiteral("NULL");
    const int cap = qBound(32, maxChars, 4096);
    QString text = !field.rawText.isEmpty() ? field.rawText : field.displayValue;
    text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (text.size() <= cap)
        return text;
    return text.left(cap) + quesail::trText(QStringLiteral("…（共 %1 字符）")).arg(text.size());
}

QVector<RecordFormField> extractRecordFormFields(const QAbstractItemModel* model, int row) {
    QVector<RecordFormField> fields;
    if (!model || row < 0 || row >= model->rowCount())
        return fields;
    const int cols = model->columnCount();
    fields.reserve(cols);
    for (int c = 0; c < cols; ++c) {
        RecordFormField f;
        f.name = model->headerData(c, Qt::Horizontal, Qt::UserRole).toString().trimmed();
        if (f.name.isEmpty())
            f.name = model->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
        f.type = model->headerData(c, Qt::Horizontal, Qt::UserRole + 2).toString().trimmed();
        f.comment = model->headerData(c, Qt::Horizontal, kColumnCommentRole).toString().trimmed();
        const QModelIndex idx = model->index(row, c);
        const QVariant raw = model->data(idx, Qt::UserRole);
        f.isNull = !raw.isValid() || raw.isNull();
        f.displayValue = model->data(idx, Qt::DisplayRole).toString();
        if (f.isNull) {
            f.rawText.clear();
        } else {
            const int rawType = raw.userType();
            if (rawType == QMetaType::QByteArray) {
                f.rawText = QString::fromUtf8(raw.toByteArray());
            } else if (rawType == QMetaType::QDate) {
                const QDate d = raw.toDate();
                f.rawText = d.isValid() ? d.toString(Qt::ISODate) : raw.toString();
            } else if (rawType == QMetaType::QTime) {
                const QTime t = raw.toTime();
                f.rawText = t.isValid() ? t.toString(t.msec() != 0 ? Qt::ISODateWithMs : Qt::ISODate) : raw.toString();
            } else if (rawType == QMetaType::QDateTime) {
                const QDateTime dt = raw.toDateTime();
                f.rawText = dt.isValid() ? dt.toString(dt.time().msec() != 0 ? Qt::ISODateWithMs : Qt::ISODate) : raw.toString();
            } else {
                f.rawText = raw.toString();
            }
        }
        f.rawCharLength = f.rawText.size();
        f.summaryTruncated = !f.isNull && f.rawCharLength > 240;
        const QString trimmed = f.rawText.trimmed();
        if (!f.isNull && !trimmed.isEmpty()) {
            const QString lower = trimmed.left(512).toLower();
            f.isHtml = (lower.startsWith(QLatin1String("<!doctype html")) ||
                        lower.startsWith(QLatin1String("<html")) ||
                        (trimmed.startsWith(QLatin1Char('<')) && trimmed.contains(QLatin1Char('>')) &&
                         (lower.contains(QLatin1String("</div")) || lower.contains(QLatin1String("</p")) ||
                          lower.contains(QLatin1String("</span")) || lower.contains(QLatin1String("</table")) ||
                          lower.contains(QLatin1String("</body")))));
            if (!f.isHtml && (trimmed.startsWith(QLatin1Char('{')) || trimmed.startsWith(QLatin1Char('[')))) {
                QJsonParseError err;
                const auto doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
                if (err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
                    f.isJson = true;
                    f.rawText = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
                }
            }
        }
        fields.push_back(std::move(f));
    }
    return fields;
}

void showRecordFormDialog(QTableView* grid, int initialRow) {
    if (!grid || !grid->model() || grid->model()->rowCount() <= 0)
        return;
    const auto* model = grid->model();
    int currentRow = initialRow >= 0 ? initialRow : qMax(0, grid->currentIndex().row());
    currentRow = qBound(0, currentRow, model->rowCount() - 1);

    Dialog dialog(grid);
    dialog.setWindowTitle(QStringLiteral("单行表单视图"));
    dialog.resize(840, 560);
    auto* root = new QVBoxLayout(&dialog);

    auto* nav = new QHBoxLayout;
    auto* prevBtn = new PushButton(QStringLiteral("上一条"), &dialog);
    auto* nextBtn = new PushButton(QStringLiteral("下一条"), &dialog);
    auto* rowPos = new QLabel(&dialog);
    auto* richToggle = new QCheckBox(QStringLiteral("富文本预览 HTML"), &dialog);
    richToggle->setChecked(true);
    nav->addWidget(prevBtn);
    nav->addWidget(nextBtn);
    nav->addWidget(rowPos);
    nav->addStretch();
    nav->addWidget(richToggle);
    root->addLayout(nav);

    auto* splitter = new QSplitter(Qt::Horizontal, &dialog);
    splitter->setChildrenCollapsible(false);
    auto* table = new QTableWidget(splitter);
    table->setColumnCount(4);
    table->setHorizontalHeaderLabels({QStringLiteral("字段名"), QStringLiteral("类型"), QStringLiteral("注释"), QStringLiteral("值摘要")});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* tableHeader = table->horizontalHeader();
    tableHeader->setSectionResizeMode(QHeaderView::Interactive);
    tableHeader->setMinimumSectionSize(48);
    tableHeader->setStretchLastSection(true);
    splitter->addWidget(table);

    auto* previewBox = new QStackedWidget(splitter);
    auto* plainView = new quesail::ui::StructuredCodeEdit(&dialog);
    plainView->setReadOnly(true);
    plainView->setFormat(quesail::ui::StructuredCodeFormat::Plain);
    auto* htmlView = new QTextBrowser(&dialog);
    htmlView->setOpenExternalLinks(false);
    auto* hexView = new quesail::ui::HexViewerWidget(&dialog);
    hexView->setObjectName(QStringLiteral("recordFormHexViewer"));
    previewBox->addWidget(plainView);
    previewBox->addWidget(htmlView);
    previewBox->addWidget(hexView);
    splitter->addWidget(previewBox);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({500, 340});
    root->addWidget(splitter, 1);

    QVector<RecordFormField> activeFields;
    bool initializedWidths = false;
    const auto updatePreview = [&](int fieldRow) {
        if (fieldRow < 0 || fieldRow >= activeFields.size()) {
            plainView->setFormat(quesail::ui::StructuredCodeFormat::Plain);
            plainView->clear();
            htmlView->clear();
            hexView->clear();
            previewBox->setCurrentWidget(plainView);
            return;
        }
        const auto& f = activeFields.at(fieldRow);
        const QVariant rawVal = model->data(model->index(currentRow, fieldRow), Qt::UserRole);
        if (f.isNull) {
            plainView->setFormat(quesail::ui::StructuredCodeFormat::Plain);
            plainView->setPlainText(QStringLiteral("<NULL>"));
            previewBox->setCurrentWidget(plainView);
        } else if (rawVal.userType() == QMetaType::QByteArray) {
            hexView->setData(rawVal.toByteArray());
            previewBox->setCurrentWidget(hexView);
        } else if (f.isHtml && richToggle->isChecked()) {
            htmlView->setHtml(f.rawText);
            previewBox->setCurrentWidget(htmlView);
        } else {
            const QString fullText = f.rawText.isEmpty() ? f.displayValue : f.rawText;
            QJsonDocument parsedDoc;
            QString formattedXml;
            quesail::ui::StructuredCodeFormat fmt = quesail::ui::StructuredCodeFormat::Plain;
            QString formattedText = fullText;
            if (fullText.size() <= 1024 * 1024) {
                if (f.isJson || quesail::ui::looksLikeJsonText(fullText, &parsedDoc)) {
                    fmt = quesail::ui::StructuredCodeFormat::Json;
                    if (!parsedDoc.isNull())
                        formattedText = QString::fromUtf8(parsedDoc.toJson(QJsonDocument::Indented));
                } else if (quesail::ui::looksLikeXmlText(fullText, &formattedXml)) {
                    fmt = quesail::ui::StructuredCodeFormat::Xml;
                    formattedText = formattedXml;
                } else if (quesail::ui::looksLikeTomlText(fullText)) {
                    fmt = quesail::ui::StructuredCodeFormat::Toml;
                } else if (quesail::ui::looksLikeYamlText(fullText)) {
                    fmt = quesail::ui::StructuredCodeFormat::Yaml;
                } else if (quesail::ui::looksLikePropertiesText(fullText)) {
                    fmt = quesail::ui::StructuredCodeFormat::Properties;
                }
            }
            const bool isPlain = (fmt == quesail::ui::StructuredCodeFormat::Plain);
            const auto previewPlan = CellInspectorDrawer::prepareBoundedTextPreview(
                formattedText, isPlain);
            plainView->setFormat(fmt);
            plainView->setLineWrapMode(
                previewPlan.disableWordWrap ? QPlainTextEdit::NoWrap : QPlainTextEdit::WidgetWidth);
            plainView->setPlainText(previewPlan.displayText);
            previewBox->setCurrentWidget(plainView);
        }
    };

    const auto loadRow = [&](int targetRow) {
        currentRow = qBound(0, targetRow, model->rowCount() - 1);
        activeFields = extractRecordFormFields(model, currentRow);
        rowPos->setText(quesail::trText(QStringLiteral("第 %1 / %2 行")).arg(currentRow + 1).arg(model->rowCount()));
        prevBtn->setEnabled(currentRow > 0);
        nextBtn->setEnabled(currentRow + 1 < model->rowCount());

        table->setRowCount(activeFields.size());
        for (int r = 0; r < activeFields.size(); ++r) {
            const auto& f = activeFields.at(r);
            table->setItem(r, 0, new QTableWidgetItem(f.name));
            table->setItem(r, 1, new QTableWidgetItem(f.type));
            table->setItem(r, 2, new QTableWidgetItem(f.comment));
            table->setItem(r, 3, new QTableWidgetItem(formatRecordFormSummaryValue(f)));
        }
        if (!initializedWidths) {
            const auto widths = computeRecordFormColumnWidths(activeFields, 500);
            table->setColumnWidth(0, widths.nameWidth);
            table->setColumnWidth(1, widths.typeWidth);
            if (widths.commentWidth > 0) {
                table->setColumnHidden(2, false);
                table->setColumnWidth(2, widths.commentWidth);
            } else {
                table->setColumnHidden(2, true);
            }
            table->setColumnWidth(3, widths.summaryWidth);
            initializedWidths = true;
        }
        if (!activeFields.isEmpty()) {
            table->setCurrentCell(0, 0);
            updatePreview(0);
        } else {
            updatePreview(-1);
        }
    };

    QObject::connect(table, &QTableWidget::currentCellChanged, &dialog,
                     [&](int row, int, int, int) { updatePreview(row); });
    QObject::connect(richToggle, &QCheckBox::toggled, &dialog,
                     [&] { updatePreview(table->currentRow()); });
    QObject::connect(prevBtn, &QPushButton::clicked, &dialog, [&] { loadRow(currentRow - 1); });
    QObject::connect(nextBtn, &QPushButton::clicked, &dialog, [&] { loadRow(currentRow + 1); });

    auto* footer = new QHBoxLayout;
    auto* copyFieldBtn = new PushButton(QStringLiteral("复制字段值"), &dialog);
    auto* closeBtn = new PushButton(QStringLiteral("关闭"), &dialog);
    footer->addWidget(copyFieldBtn);
    footer->addStretch();
    footer->addWidget(closeBtn);
    root->addLayout(footer);
    QObject::connect(copyFieldBtn, &QPushButton::clicked, &dialog, [&] {
        const int r = table->currentRow();
        if (r >= 0 && r < activeFields.size())
            QApplication::clipboard()->setText(activeFields.at(r).rawText);
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    loadRow(currentRow);
    dialog.exec();
}

QVector<GridSearchMatch> findGridMatches(const QAbstractItemModel* model,
                                         const QString& query,
                                         bool caseSensitive,
                                         bool wholeCell,
                                         int maxMatches) {
    QVector<GridSearchMatch> matches;
    const QString needle = query;
    if (!model || needle.isEmpty())
        return matches;
    const int cap = qBound(1, maxMatches, 50000);
    const int rows = model->rowCount();
    const int cols = model->columnCount();
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            const QString cell = model->data(model->index(r, c), Qt::DisplayRole).toString();
            const bool matched = wholeCell ? (QString::compare(cell, needle, cs) == 0)
                                           : cell.contains(needle, cs);
            if (matched) {
                matches.push_back({r, c});
                if (matches.size() >= cap)
                    return matches;
            }
        }
    }
    return matches;
}

TreeScrollAnchor captureTreeScrollAnchor(const QTreeWidget& tree, int keyRole) {
    TreeScrollAnchor anchor;
    if (const auto* sb = tree.verticalScrollBar())
        anchor.scrollValue = sb->value();
    if (const auto* item = tree.currentItem())
        anchor.currentItemKey = item->data(0, keyRole).toString();
    return anchor;
}

void restoreTreeScrollAnchor(QTreeWidget& tree, const TreeScrollAnchor& anchor, int keyRole) {
    if (!anchor.currentItemKey.isEmpty()) {
        QTreeWidgetItemIterator it(&tree);
        while (*it) {
            if ((*it)->data(0, keyRole).toString() == anchor.currentItemKey) {
                const QSignalBlocker blocker(&tree);
                tree.setCurrentItem(*it);
                break;
            }
            ++it;
        }
    }
    if (auto* sb = tree.verticalScrollBar())
        sb->setValue(qBound(sb->minimum(), anchor.scrollValue, sb->maximum()));
}

ResultViewStateSnapshot captureResultViewState(const ResultModel& model, const QTableView& grid) {
    ResultViewStateSnapshot snapshot;
    snapshot.filter = model.filter();
    snapshot.whereFilter = model.whereFilter();
    snapshot.sortColumns = model.sortColumns();
    if (const auto* vsb = grid.verticalScrollBar())
        snapshot.verticalScroll = vsb->value();
    if (const auto* hsb = grid.horizontalScrollBar())
        snapshot.horizontalScroll = hsb->value();
    const QModelIndex current = grid.currentIndex();
    if (current.isValid()) {
        snapshot.currentRow = current.row();
        snapshot.currentColumn = current.column();
    }
    return snapshot;
}

void restoreResultViewState(ResultModel& model, QTableView& grid,
                            const ResultViewStateSnapshot& snapshot,
                            const QVector<int>& matchedWhereRows) {
    if (!snapshot.whereFilter.isEmpty())
        model.setWhereFilter(snapshot.whereFilter, matchedWhereRows);
    else if (snapshot.filter.has_value())
        model.setFilter(snapshot.filter);
    else
        model.setFilter(std::nullopt);

    model.setSortColumn(-1, Qt::AscendingOrder, false);
    for (int i = 0; i < snapshot.sortColumns.size(); ++i)
        model.setSortColumn(snapshot.sortColumns.at(i).column, snapshot.sortColumns.at(i).order, i > 0);

    if (snapshot.currentRow >= 0 && snapshot.currentColumn >= 0 &&
        snapshot.currentRow < model.rowCount() && snapshot.currentColumn < model.columnCount()) {
        const QModelIndex idx = model.index(snapshot.currentRow, snapshot.currentColumn);
        if (idx.isValid())
            grid.setCurrentIndex(idx);
    }
    if (auto* vsb = grid.verticalScrollBar())
        vsb->setValue(qBound(vsb->minimum(), snapshot.verticalScroll, vsb->maximum()));
    if (auto* hsb = grid.horizontalScrollBar())
        hsb->setValue(qBound(hsb->minimum(), snapshot.horizontalScroll, hsb->maximum()));
}

int computeTrailingColumnExtraWidth(int contentWidth, int headerWidth, int padding, int maxExtra) {
    const int safeContent = qMax(0, contentWidth);
    const int safeHeader = qMax(0, headerWidth);
    const int safePad = qBound(0, padding, 64);
    const int safeMax = qMax(0, maxExtra);
    const int target = qMax(safeContent, safeHeader) + safePad;
    return qBound(0, target - safeContent, safeMax);
}

void saveTableViewPreferences(const QString& tableKey, const TableViewPreferences& prefs) {
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return;
    QSettings settings;
    settings.beginGroup(QStringLiteral("grid/viewPrefs/") + trimmed);
    settings.setValue(QStringLiteral("sortColumn"), prefs.sortColumn);
    settings.setValue(QStringLiteral("sortOrder"),
                      prefs.sortOrder == Qt::DescendingOrder ? QStringLiteral("desc") : QStringLiteral("asc"));
    settings.setValue(QStringLiteral("valuePanelWordWrap"), prefs.valuePanelWordWrap);
    settings.endGroup();
}

TableViewPreferences loadTableViewPreferences(const QString& tableKey) {
    TableViewPreferences prefs;
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return prefs;
    QSettings settings;
    settings.beginGroup(QStringLiteral("grid/viewPrefs/") + trimmed);
    prefs.sortColumn = settings.value(QStringLiteral("sortColumn"), -1).toInt();
    const QString orderStr = settings.value(QStringLiteral("sortOrder"), QStringLiteral("asc")).toString();
    prefs.sortOrder = (orderStr == QLatin1String("desc")) ? Qt::DescendingOrder : Qt::AscendingOrder;
    prefs.valuePanelWordWrap = settings.value(QStringLiteral("valuePanelWordWrap"), true).toBool();
    settings.endGroup();
    return prefs;
}

void resetTableViewPreferences(const QString& tableKey) {
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return;
    QSettings settings;
    settings.remove(QStringLiteral("grid/viewPrefs/") + trimmed);
}

int computeBoundedHeaderColumnWidth(int nameWidthPx, int commentWidthPx, int sampleDataWidthPx,
                                    bool showComments, int minWidthPx, int maxWidthPx) {
    const int lo = qMax(32, minWidthPx);
    const int hi = qMax(lo, maxWidthPx);
    const int base = qMax(qMax(0, nameWidthPx), qMax(0, sampleDataWidthPx));
    int width = base;
    if (showComments) {
        const int cappedComment = qMin(qMax(0, commentWidthPx), qMax(base, 180));
        width = qMax(width, cappedComment);
    }
    return qBound(lo, width, hi);
}

QStringList loadTableFilterHistory(const QString& tableKey) {
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return {};
    QSettings settings;
    return settings.value(QStringLiteral("grid/filterHistory/") + trimmed).toStringList();
}

void recordTableFilterHistory(const QString& tableKey, const QString& filterExpr, int maxEntries) {
    const QString trimmedKey = tableKey.trimmed();
    const QString trimmedExpr = filterExpr.trimmed();
    if (trimmedKey.isEmpty() || trimmedExpr.isEmpty())
        return;
    const int cap = qBound(1, maxEntries, 100);
    QSettings settings;
    const QString key = QStringLiteral("grid/filterHistory/") + trimmedKey;
    QStringList list = settings.value(key).toStringList();
    list.removeAll(trimmedExpr);
    list.prepend(trimmedExpr);
    while (list.size() > cap)
        list.removeLast();
    settings.setValue(key, list);
}

void clearTableFilterHistory(const QString& tableKey) {
    const QString trimmed = tableKey.trimmed();
    if (trimmed.isEmpty())
        return;
    QSettings settings;
    settings.remove(QStringLiteral("grid/filterHistory/") + trimmed);
}

Qt::SortOrder nextGridColumnSortOrder(int currentSortColumn,
                                      Qt::SortOrder currentOrder,
                                      int clickedColumn,
                                      Qt::SortOrder defaultInitialOrder) {
    if (clickedColumn == currentSortColumn && clickedColumn >= 0) {
        return (currentOrder == Qt::AscendingOrder)
            ? Qt::DescendingOrder
            : Qt::AscendingOrder;
    }
    return defaultInitialOrder;
}

GridVisibleRowRange computeVirtualGridRowRange(int totalRows,
                                               int scrollOffsetPx,
                                               int viewportHeightPx,
                                               int rowHeightPx,
                                               int overscanRows) {
    if (totalRows <= 0)
        return {0, -1, true};
    const int safeRowH = qMax(1, rowHeightPx);
    const int safeScroll = qMax(0, scrollOffsetPx);
    const int safeViewH = qMax(safeRowH, viewportHeightPx);
    const int safeOverscan = qBound(0, overscanRows, 100);

    const int visibleTop = qMin(totalRows - 1, safeScroll / safeRowH);
    const int visibleBottom = qMin(totalRows - 1, (safeScroll + safeViewH + safeRowH - 1) / safeRowH);
    const bool atBottom = (visibleBottom >= totalRows - 1) ||
                          (static_cast<qint64>(safeScroll) + safeViewH >= static_cast<qint64>(totalRows) * safeRowH);

    const int firstRow = qMax(0, visibleTop - safeOverscan);
    const int lastRow = qMin(totalRows - 1, visibleBottom + safeOverscan);
    return {firstRow, lastRow, atBottom};
}

CopySelectionBudgetCheck checkGridCopySelectionBudget(int selectedCellCount,
                                                      qint64 accumulatedBytes,
                                                      int maxCells,
                                                      qint64 maxBytes) {
    const int cellCap = qBound(1, maxCells, 1000000);
    const qint64 byteCap = qBound<qint64>(1024, maxBytes, 128LL * 1024 * 1024);
    const qint64 safeBytes = qMax<qint64>(0, accumulatedBytes);
    if (selectedCellCount > cellCap) {
        return {false, safeBytes,
                QStringLiteral("Selection of %1 cells exceeds copy limit (%2 cells).")
                    .arg(selectedCellCount)
                    .arg(cellCap)};
    }
    if (safeBytes > byteCap) {
        return {false, safeBytes,
                QStringLiteral("Selection payload (%1 bytes) exceeds clipboard size cap (%2 bytes).")
                    .arg(safeBytes)
                    .arg(byteCap)};
    }
    return {true, safeBytes, {}};
}

QString formatGridRowsAsSqlUpdate(quesail::DatabaseKind dialect,
                                  const QString& tableName,
                                  const QStringList& columns,
                                  const QStringList& columnTypes,
                                  const QVector<QVector<std::optional<QVariant>>>& rows,
                                  const QStringList& keyColumns,
                                  quesail::IdentifierQuoting quoting) {
    if (columns.isEmpty() || rows.isEmpty())
        return {};
    const QString effectiveTable = tableName.trimmed().isEmpty()
        ? QStringLiteral("table_name")
        : tableName.trimmed();
    const QString quotedTable = quesail::quoteIdentifier(effectiveTable, dialect, quoting);

    QStringList normCols;
    normCols.reserve(columns.size());
    for (int c = 0; c < columns.size(); ++c) {
        const QString col = columns.at(c).trimmed();
        normCols << (col.isEmpty() ? QStringLiteral("col_%1").arg(c + 1) : col);
    }

    QSet<QString> keySetLower;
    for (const QString& k : keyColumns) {
        if (!k.trimmed().isEmpty())
            keySetLower.insert(k.trimmed().toLower());
    }

    QVector<int> whereCols;
    for (int c = 0; c < normCols.size(); ++c) {
        if (keySetLower.contains(normCols.at(c).toLower()))
            whereCols.push_back(c);
    }
    if (whereCols.isEmpty())
        whereCols.push_back(0);

    QSet<int> whereSet;
    for (int wc : whereCols)
        whereSet.insert(wc);
    QVector<int> setCols;
    for (int c = 0; c < normCols.size(); ++c) {
        if (!whereSet.contains(c))
            setCols.push_back(c);
    }
    if (setCols.isEmpty()) {
        for (int c = 0; c < normCols.size(); ++c)
            setCols.push_back(c);
    }

    QStringList quotedColNames;
    quotedColNames.reserve(normCols.size());
    for (const QString& c : normCols)
        quotedColNames << quesail::quoteIdentifier(c, dialect, quoting);

    QString out;
    for (const auto& row : rows) {
        QStringList setClauses;
        setClauses.reserve(setCols.size());
        for (int c : setCols) {
            const auto& cell = row.value(c);
            const QString valSql = (cell.has_value() && cell->isValid() && !cell->isNull())
                ? formatGridSqlLiteral(*cell, dialect, columnTypes.value(c))
                : QStringLiteral("NULL");
            setClauses << QStringLiteral("%1 = %2").arg(quotedColNames.at(c), valSql);
        }

        QStringList whereClauses;
        whereClauses.reserve(whereCols.size());
        for (int c : whereCols) {
            const auto& cell = row.value(c);
            if (!cell.has_value() || !cell->isValid() || cell->isNull()) {
                whereClauses << QStringLiteral("%1 IS NULL").arg(quotedColNames.at(c));
            } else {
                whereClauses << QStringLiteral("%1 = %2")
                                    .arg(quotedColNames.at(c),
                                         formatGridSqlLiteral(*cell, dialect, columnTypes.value(c)));
            }
        }

        out += QStringLiteral("UPDATE %1 SET %2 WHERE %3;\n")
                   .arg(quotedTable, setClauses.join(QStringLiteral(", ")),
                        whereClauses.join(QStringLiteral(" AND ")));
    }
    return out;
}

QString formatResultTabTooltip(const QString& sql, bool enabled, int maxChars) {
    if (!enabled)
        return {};
    const QString compact = sql.simplified();
    if (compact.isEmpty())
        return {};
    const int cap = qMax(16, maxChars);
    if (compact.size() > cap)
        return compact.left(cap) + QStringLiteral("...");
    return compact;
}

bool shouldEnterCellEditOnKey(int qtKey, Qt::KeyboardModifiers modifiers, bool gridEditable) {
    return gridEditable && qtKey == Qt::Key_F2 && modifiers == Qt::NoModifier;
}

QString formatFixedPrecisionDecimal(const QString& rawNumericText,
                                    int minFractionDigits,
                                    int maxFractionDigits,
                                    bool trimTrailingZeros) {
    QString s = rawNumericText.trimmed();
    if (s.isEmpty())
        return {};

    static const QRegularExpression numRe(
        QStringLiteral("^([+-]?)(?:(\\d+)(?:\\.(\\d*))?|\\.(\\d+))(?:[eE]([+-]?\\d+))?$"));
    const QRegularExpressionMatch m = numRe.match(s);
    if (!m.hasMatch())
        return rawNumericText.trimmed();

    const QString sign = (m.captured(1) == QLatin1String("-")) ? QStringLiteral("-") : QString();
    QString intPart = m.captured(2);
    QString fracPart = !m.captured(3).isEmpty() ? m.captured(3) : m.captured(4);
    int expShift = 0;
    if (!m.captured(5).isEmpty()) {
        bool okExp = false;
        const int parsedExp = m.captured(5).toInt(&okExp);
        if (!okExp || parsedExp < -200 || parsedExp > 200)
            return rawNumericText.trimmed();
        expShift = parsedExp;
    }

    QString digits = intPart + fracPart;
    int pointPos = intPart.size() + expShift;

    if (pointPos <= 0) {
        digits.prepend(QString(-pointPos, QLatin1Char('0')));
        intPart = QStringLiteral("0");
        fracPart = digits;
    } else if (pointPos >= digits.size()) {
        digits.append(QString(pointPos - digits.size(), QLatin1Char('0')));
        intPart = digits;
        fracPart.clear();
    } else {
        intPart = digits.left(pointPos);
        fracPart = digits.mid(pointPos);
    }

    int i = 0;
    while (i + 1 < intPart.size() && intPart.at(i) == QLatin1Char('0'))
        ++i;
    intPart = intPart.mid(i);
    if (intPart.isEmpty())
        intPart = QStringLiteral("0");

    const int minFrac = qBound(0, minFractionDigits, 30);
    const int maxFrac = qBound(minFrac, maxFractionDigits, 30);
    if (fracPart.size() > maxFrac)
        fracPart.truncate(maxFrac);

    if (trimTrailingZeros) {
        while (fracPart.size() > minFrac && fracPart.endsWith(QLatin1Char('0')))
            fracPart.chop(1);
    }
    while (fracPart.size() < minFrac)
        fracPart.append(QLatin1Char('0'));

    const bool allZeroInt = (intPart == QLatin1String("0"));
    bool allZeroFrac = true;
    for (const QChar c : fracPart) {
        if (c != QLatin1Char('0')) {
            allZeroFrac = false;
            break;
        }
    }
    const QString outSign = (allZeroInt && allZeroFrac) ? QString() : sign;
    return fracPart.isEmpty() ? (outSign + intPart) : (outSign + intPart + QLatin1Char('.') + fracPart);
}

void GridFilterRestoreHistory::recordClearedFilter(const QString& filterExpr) {
    const QString trimmed = filterExpr.trimmed();
    if (trimmed.isEmpty())
        return;
    if (!stack_.isEmpty() && stack_.last() == trimmed)
        return;
    stack_.append(trimmed);
    while (stack_.size() > 20)
        stack_.removeFirst();
}

QString GridFilterRestoreHistory::popLastClearedFilter() {
    if (stack_.isEmpty())
        return {};
    return stack_.takeLast();
}

QVector<int> findAllNullColumnIndices(const QAbstractItemModel* model, int maxScanRows) {
    QVector<int> result;
    if (!model || model->rowCount() <= 0 || model->columnCount() <= 0)
        return result;

    const int rows = qMin(model->rowCount(), qBound(1, maxScanRows, 100000));
    const int cols = model->columnCount();
    for (int c = 0; c < cols; ++c) {
        bool allNull = true;
        for (int r = 0; r < rows; ++r) {
            const QModelIndex idx = model->index(r, c);
            const QVariant editVal = model->data(idx, Qt::EditRole);
            if (editVal.isValid() && !editVal.isNull()) {
                const bool isNullSentinel = (editVal.userType() == QMetaType::QString &&
                                             editVal.toString() == QLatin1String("<NULL>"));
                if (!isNullSentinel) {
                    allNull = false;
                    break;
                }
            } else {
                const QVariant dispVal = model->data(idx, Qt::DisplayRole);
                if (dispVal.isValid() && !dispVal.isNull()) {
                    const QString txt = dispVal.toString();
                    if (!txt.isEmpty() && txt != QLatin1String("<NULL>") && txt != QLatin1String("NULL")) {
                        allNull = false;
                        break;
                    }
                }
            }
        }
        if (allNull)
            result.append(c);
    }
    return result;
}

GridFindReplacePlan planGridFindAndReplace(const QAbstractItemModel* model,
                                           const QString& findText,
                                           const QString& replaceWith,
                                           bool caseSensitive,
                                           bool wholeCell,
                                           int targetColumn,
                                           int maxEdits) {
    GridFindReplacePlan plan;
    if (!model || findText.isEmpty() || maxEdits <= 0)
        return plan;

    const int rows = model->rowCount();
    const int cols = model->columnCount();
    if (rows <= 0 || cols <= 0)
        return plan;

    if (targetColumn >= cols)
        return plan;

    const int startCol = targetColumn >= 0 ? targetColumn : 0;
    const int endCol = targetColumn >= 0 ? (targetColumn + 1) : cols;
    const int cappedEdits = qMin(maxEdits, 50000);
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;

    for (int r = 0; r < rows; ++r) {
        for (int c = startCol; c < endCol; ++c) {
            ++plan.scannedCells;
            const QModelIndex idx = model->index(r, c);
            const QVariant rawVal = model->data(idx, Qt::EditRole);
            const QVariant dispVal = rawVal.isValid() ? rawVal : model->data(idx, Qt::DisplayRole);
            const bool isNull = !dispVal.isValid() || dispVal.isNull();
            if (isNull)
                continue;

            const QString cellText = dispVal.toString();
            const bool matched = wholeCell
                                     ? (QString::compare(cellText, findText, cs) == 0)
                                     : cellText.contains(findText, cs);
            if (!matched)
                continue;

            ++plan.matchedCount;
            if (plan.previewEdits.size() >= cappedEdits) {
                plan.capped = true;
                continue;
            }

            GridCellReplacement edit;
            edit.row = r;
            edit.column = c;
            edit.beforeText = cellText;
            edit.afterText = wholeCell
                                 ? replaceWith
                                 : QString(cellText).replace(findText, replaceWith, cs);
            edit.isNullInput = false;
            plan.previewEdits.append(std::move(edit));
        }
    }
    return plan;
}

QStringList generateExcelDragFillSeries(const QStringList& seedValues, int targetCount) {
    QStringList out;
    const int boundedTarget = qBound(0, targetCount, 100000);
    if (boundedTarget == 0 || seedValues.isEmpty())
        return out;

    out.reserve(boundedTarget);
    if (boundedTarget <= seedValues.size()) {
        for (int i = 0; i < boundedTarget; ++i)
            out.append(seedValues.at(i));
        return out;
    }

    // Check pure integer or decimal numeric arithmetic series
    QVector<double> nums;
    QVector<qint64> ints;
    bool allDouble = true;
    bool allInt = true;
    for (const QString& s : seedValues) {
        const QString trimmed = s.trimmed();
        bool okInt = false;
        const qint64 iv = trimmed.toLongLong(&okInt);
        if (okInt) {
            ints.append(iv);
            nums.append(double(iv));
        } else {
            allInt = false;
            bool okDbl = false;
            const double dv = trimmed.toDouble(&okDbl);
            if (!okDbl || !std::isfinite(dv)) {
                allDouble = false;
                break;
            }
            nums.append(dv);
        }
    }

    if (allInt && !ints.isEmpty()) {
        bool arithmetic = true;
        const qint64 step = (ints.size() == 1) ? 1 : (ints.at(1) - ints.at(0));
        for (int i = 2; i < ints.size(); ++i) {
            if (ints.at(i) - ints.at(i - 1) != step) {
                arithmetic = false;
                break;
            }
        }
        if (arithmetic) {
            for (int i = 0; i < boundedTarget; ++i)
                out.append(QString::number(ints.at(0) + qint64(i) * step));
            return out;
        }
    } else if (allDouble && !nums.isEmpty()) {
        bool arithmetic = true;
        const double step = (nums.size() == 1) ? 1.0 : (nums.at(1) - nums.at(0));
        for (int i = 2; i < nums.size(); ++i) {
            if (std::abs((nums.at(i) - nums.at(i - 1)) - step) > 1e-9) {
                arithmetic = false;
                break;
            }
        }
        if (arithmetic) {
            for (int i = 0; i < boundedTarget; ++i)
                out.append(QString::number(nums.at(0) + double(i) * step, 'g', 12));
            return out;
        }
    }

    // Check ISO date series (yyyy-MM-dd)
    QVector<QDate> dates;
    bool allDates = true;
    for (const QString& s : seedValues) {
        const QDate d = QDate::fromString(s.trimmed(), Qt::ISODate);
        if (!d.isValid()) {
            allDates = false;
            break;
        }
        dates.append(d);
    }
    if (allDates && !dates.isEmpty()) {
        bool linearDays = true;
        const qint64 stepDays = (dates.size() == 1) ? 1 : dates.at(0).daysTo(dates.at(1));
        for (int i = 2; i < dates.size(); ++i) {
            if (dates.at(i - 1).daysTo(dates.at(i)) != stepDays) {
                linearDays = false;
                break;
            }
        }
        if (linearDays) {
            for (int i = 0; i < boundedTarget; ++i)
                out.append(dates.at(0).addDays(qint64(i) * stepDays).toString(Qt::ISODate));
            return out;
        }
    }

    // Check trailing integer suffix pattern (e.g. item_01, item_02 or Q1)
    static const QRegularExpression trailingIntRe(QStringLiteral("^(.*?)(\\d+)$"));
    QString commonPrefix;
    int maxWidth = 0;
    QVector<qint64> suffixNums;
    bool allSuffix = true;
    for (int i = 0; i < seedValues.size(); ++i) {
        const auto m = trailingIntRe.match(seedValues.at(i));
        if (!m.hasMatch()) {
            allSuffix = false;
            break;
        }
        if (i == 0)
            commonPrefix = m.captured(1);
        else if (m.captured(1) != commonPrefix) {
            allSuffix = false;
            break;
        }
        const QString digits = m.captured(2);
        maxWidth = qMax(maxWidth, int(digits.size()));
        bool ok = false;
        const qint64 v = digits.toLongLong(&ok);
        if (!ok) {
            allSuffix = false;
            break;
        }
        suffixNums.append(v);
    }
    if (allSuffix && !suffixNums.isEmpty()) {
        bool linear = true;
        const qint64 step = (suffixNums.size() == 1) ? 1 : (suffixNums.at(1) - suffixNums.at(0));
        for (int i = 2; i < suffixNums.size(); ++i) {
            if (suffixNums.at(i) - suffixNums.at(i - 1) != step) {
                linear = false;
                break;
            }
        }
        if (linear) {
            const bool zeroPadded = seedValues.first().mid(commonPrefix.size()).startsWith(QLatin1Char('0')) && maxWidth > 1;
            for (int i = 0; i < boundedTarget; ++i) {
                const qint64 nextVal = suffixNums.at(0) + qint64(i) * step;
                if (nextVal >= 0 && zeroPadded) {
                    out.append(commonPrefix + QStringLiteral("%1").arg(nextVal, maxWidth, 10, QLatin1Char('0')));
                } else {
                    out.append(commonPrefix + QString::number(nextVal));
                }
            }
            return out;
        }
    }

    // Fallback: cycle existing seed values
    for (int i = 0; i < boundedTarget; ++i)
        out.append(seedValues.at(i % seedValues.size()));
    return out;
}

QVector<GridColumnMatch> searchGridColumnsForJump(const QAbstractItemModel* model,
                                                    const QString& query,
                                                    int maxResults) {
    QVector<GridColumnMatch> matches;
    if (!model || maxResults <= 0)
        return matches;

    const int cols = model->columnCount();
    const int cap = qMin(maxResults, 500);
    const QString q = query.trimmed();

    for (int c = 0; c < cols; ++c) {
        const QString colName = model->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
        if (q.isEmpty()) {
            matches.append({c, colName, 100});
            if (matches.size() >= cap)
                break;
            continue;
        }

        int score = 0;
        if (QString::compare(colName, q, Qt::CaseInsensitive) == 0) {
            score = 1000;
        } else if (colName.startsWith(q, Qt::CaseInsensitive)) {
            score = 700;
        } else {
            const int idx = colName.indexOf(q, 0, Qt::CaseInsensitive);
            if (idx > 0) {
                const QChar prev = colName.at(idx - 1);
                const bool wordBoundary = (prev == QLatin1Char('_') || prev == QLatin1Char(' ') ||
                                           prev == QLatin1Char('-'));
                score = wordBoundary ? 500 : 300;
            } else {
                // Ordered subsequence match
                const QString colLower = colName.toLower();
                const QString qLower = q.toLower();
                int qi = 0;
                int gapPenalty = 0;
                int lastPos = -1;
                for (int ci = 0; ci < colLower.size() && qi < qLower.size(); ++ci) {
                    if (colLower.at(ci) == qLower.at(qi)) {
                        if (lastPos >= 0)
                            gapPenalty += (ci - lastPos - 1);
                        lastPos = ci;
                        ++qi;
                    }
                }
                if (qi == qLower.size())
                    score = qMax(10, 120 - gapPenalty * 2);
            }
        }
        if (score > 0)
            matches.append({c, colName, score});
    }

    if (!q.isEmpty()) {
        std::sort(matches.begin(), matches.end(), [](const GridColumnMatch& a, const GridColumnMatch& b) {
            if (a.score != b.score)
                return a.score > b.score;
            return a.columnIndex < b.columnIndex;
        });
        if (matches.size() > cap)
            matches.resize(cap);
    }
    return matches;
}

GridFindReplacePlan planSelectedRowsBatchEdit(const QAbstractItemModel* model,
                                              const QVector<int>& selectedRows,
                                              int targetColumn,
                                              const QString& newValue,
                                              int maxEdits) {
    GridFindReplacePlan plan;
    if (!model || targetColumn < 0 || targetColumn >= model->columnCount() ||
        selectedRows.isEmpty() || maxEdits <= 0) {
        return plan;
    }

    const int rowCount = model->rowCount();
    const int cappedEdits = qMin(maxEdits, 50000);
    QSet<int> seenRows;
    QVector<int> uniqueSortedRows;
    uniqueSortedRows.reserve(selectedRows.size());
    for (const int r : selectedRows) {
        if (r >= 0 && r < rowCount && !seenRows.contains(r)) {
            seenRows.insert(r);
            uniqueSortedRows.append(r);
        }
    }
    std::sort(uniqueSortedRows.begin(), uniqueSortedRows.end());

    for (const int r : uniqueSortedRows) {
        ++plan.scannedCells;
        const QModelIndex idx = model->index(r, targetColumn);
        const QVariant rawVal = model->data(idx, Qt::EditRole);
        const QVariant dispVal = rawVal.isValid() ? rawVal : model->data(idx, Qt::DisplayRole);
        const bool wasNull = !dispVal.isValid() || dispVal.isNull();
        const QString beforeText = wasNull ? QString() : dispVal.toString();

        if (!wasNull && beforeText == newValue)
            continue;

        ++plan.matchedCount;
        if (plan.previewEdits.size() >= cappedEdits) {
            plan.capped = true;
            continue;
        }
        GridCellReplacement edit;
        edit.row = r;
        edit.column = targetColumn;
        edit.beforeText = beforeText;
        edit.afterText = newValue;
        edit.isNullInput = wasNull;
        plan.previewEdits.append(std::move(edit));
    }
    return plan;
}

QVariant retainPendingNewRowDraftEdit(const QVariant& editedValue,
                                      const QVariant& columnDefaultValue,
                                      bool userModifiedCell) {
    if (userModifiedCell)
        return editedValue;
    return columnDefaultValue;
}

int computeAutoFitColumnPixelWidth(const QString& headerText,
                                   const QStringList& sampledCellTexts,
                                   int avgCharWidthPx,
                                   int minWidthPx,
                                   int maxWidthPx) {
    const int charPx = qBound(4, avgCharWidthPx, 32);
    const int lo = qBound(24, minWidthPx, 400);
    const int hi = qMax(lo, qMin(maxWidthPx, 1600));

    auto displayColumns = [](const QString& s) {
        int cols = 0;
        for (const QChar ch : s) {
            if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r'))
                break;
            cols += (ch.unicode() > 0x02E0) ? 2 : 1;
        }
        return cols;
    };

    int maxCols = displayColumns(headerText);
    const int sampleCap = qMin(sampledCellTexts.size(), 500);
    for (int i = 0; i < sampleCap; ++i)
        maxCols = qMax(maxCols, displayColumns(sampledCellTexts.at(i)));

    // Add 32px for cell horizontal padding & sort indicator so content doesn't clip to "..."
    const int rawPx = maxCols * charPx + 32;
    return qBound(lo, rawPx, hi);
}

QVector<int> filterStructureRowsByQuery(const QStringList& names,
                                        const QStringList& types,
                                        const QStringList& comments,
                                        const QString& query) {
    const int count = names.size();
    QVector<int> matching;
    matching.reserve(count);
    const QString q = query.trimmed();
    for (int i = 0; i < count; ++i) {
        if (q.isEmpty()) {
            matching.append(i);
            continue;
        }
        const QString name = names.at(i);
        const QString type = (i < types.size()) ? types.at(i) : QString();
        const QString comment = (i < comments.size()) ? comments.at(i) : QString();
        if (name.contains(q, Qt::CaseInsensitive) ||
            type.contains(q, Qt::CaseInsensitive) ||
            comment.contains(q, Qt::CaseInsensitive)) {
            matching.append(i);
        }
    }
    return matching;
}

GridColumnLayoutState reconcileGridColumnLayoutOnRefresh(const GridColumnLayoutState& savedLayout,
                                                         const QStringList& refreshedColumns) {
    GridColumnLayoutState next;
    QSet<QString> refreshedSet;
    refreshedSet.reserve(refreshedColumns.size());
    for (const QString& col : refreshedColumns) {
        if (!col.isEmpty())
            refreshedSet.insert(col);
    }

    QSet<QString> emitted;
    emitted.reserve(refreshedColumns.size());
    for (const QString& savedCol : savedLayout.orderedColumns) {
        if (refreshedSet.contains(savedCol) && !emitted.contains(savedCol)) {
            emitted.insert(savedCol);
            next.orderedColumns.append(savedCol);
        }
    }
    for (const QString& newCol : refreshedColumns) {
        if (!newCol.isEmpty() && !emitted.contains(newCol)) {
            emitted.insert(newCol);
            next.orderedColumns.append(newCol);
        }
    }

    for (const QString& hidden : savedLayout.hiddenColumns) {
        if (refreshedSet.contains(hidden))
            next.hiddenColumns.insert(hidden);
    }
    for (auto it = savedLayout.columnWidthsPx.constBegin(); it != savedLayout.columnWidthsPx.constEnd(); ++it) {
        if (refreshedSet.contains(it.key()) && it.value() > 0)
            next.columnWidthsPx.insert(it.key(), qBound(32, it.value(), 1600));
    }
    return next;
}

int computeAlternatingRowGroupBand(int rowIndex, int groupSize) {
    if (rowIndex < 0 || groupSize <= 0)
        return 0;
    return (rowIndex / groupSize) % 2;
}

QVector<int> computeFitToViewportColumnWidths(const QVector<int>& naturalWidthsPx,
                                              int viewportWidthPx,
                                              int minColWidthPx) {
    const int count = naturalWidthsPx.size();
    if (count == 0)
        return {};

    const int minW = qMax(24, minColWidthPx);
    const int vp = qMax(minW, viewportWidthPx);

    QVector<int> out;
    out.reserve(count);
    qint64 naturalSum = 0;
    for (int w : naturalWidthsPx) {
        const int clamped = qMax(minW, w);
        out.append(clamped);
        naturalSum += clamped;
    }
    if (naturalSum <= 0)
        return out;

    qint64 assigned = 0;
    for (int i = 0; i < count; ++i) {
        const int scaled = qMax(minW, int((qint64(out.at(i)) * vp) / naturalSum));
        out[i] = scaled;
        assigned += scaled;
    }

    // Rebalance surplus across wider columns only when total fits >= count * minW
    if (vp >= count * minW && assigned > vp) {
        int excess = int(assigned - vp);
        for (int i = count - 1; i >= 0 && excess > 0; --i) {
            const int reducible = out.at(i) - minW;
            if (reducible > 0) {
                const int delta = qMin(reducible, excess);
                out[i] -= delta;
                excess -= delta;
            }
        }
    }
    return out;
}

QStringList buildVisibleColumnsProjection(const QStringList& allColumns,
                                          const QSet<QString>& selectedVisibleColumns) {
    if (selectedVisibleColumns.isEmpty())
        return allColumns;

    QStringList out;
    out.reserve(allColumns.size());
    for (const QString& col : allColumns) {
        if (selectedVisibleColumns.contains(col))
            out.append(col);
    }
    return out.isEmpty() ? allColumns : out;
}

QString formatGridCopyWithOptionalHeader(const QStringList& headers,
                                         const QVector<QStringList>& selectedRows,
                                         bool includeHeaderRow,
                                         QChar delimiter) {
    auto sanitizeCell = [delimiter](const QString& cell) {
        QString s = cell;
        s.replace(QLatin1Char('\r'), QLatin1Char(' '));
        s.replace(QLatin1Char('\n'), QLatin1Char(' '));
        if (delimiter == QLatin1Char('\t'))
            s.replace(QLatin1Char('\t'), QLatin1Char(' '));
        return s;
    };

    QStringList lines;
    if (includeHeaderRow && !headers.isEmpty()) {
        QStringList hdr;
        hdr.reserve(headers.size());
        for (const QString& h : headers)
            hdr.append(sanitizeCell(h));
        lines.append(hdr.join(delimiter));
    }

    for (const QStringList& row : selectedRows) {
        QStringList cells;
        cells.reserve(row.size());
        for (const QString& cell : row)
            cells.append(sanitizeCell(cell));
        lines.append(cells.join(delimiter));
    }
    return lines.join(QLatin1Char('\n'));
}

QString formatColumnValuesForClipboard(const QStringList& values,
                                       bool quoteAsSqlInList) {
    if (!quoteAsSqlInList)
        return values.join(QLatin1Char('\n'));

    QStringList quoted;
    quoted.reserve(values.size());
    for (const QString& v : values) {
        QString escaped = v;
        escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
        quoted.append(QLatin1Char('\'') + escaped + QLatin1Char('\''));
    }
    return quoted.join(QStringLiteral(", "));
}

DataEditorNavState navigateDataEditorHistory(const DataEditorNavState& state, int delta) {
    DataEditorNavState next = state;
    if (next.historyFilters.isEmpty()) {
        next.currentIndex = -1;
        return next;
    }
    const int cur = (next.currentIndex < 0)
                        ? (next.historyFilters.size() - 1)
                        : qBound(0, next.currentIndex, next.historyFilters.size() - 1);
    next.currentIndex = qBound(0, cur + delta, next.historyFilters.size() - 1);
    return next;
}

QString elideExportTableNameMiddle(const QString& tableName, int maxChars) {
    const QString t = tableName.trimmed();
    const int cap = qBound(12, maxChars, 256);
    if (t.size() <= cap)
        return t;
    const int keep = (cap - 3) / 2;
    const int tailKeep = cap - 3 - keep;
    return t.left(keep) + QStringLiteral("...") + t.right(tailKeep);
}

QVector<QPair<QString, QString>> buildVerticalRecordViewPairs(const QStringList& columnNames,
                                                              const QStringList& rowValues) {
    QVector<QPair<QString, QString>> pairs;
    pairs.reserve(columnNames.size());
    for (int i = 0; i < columnNames.size(); ++i) {
        const QString val = (i < rowValues.size()) ? rowValues.at(i) : QString();
        pairs.append(qMakePair(columnNames.at(i), val));
    }
    return pairs;
}

QString formatUnformattedIntegerCellSafely(qint64 value) {
    return QString::number(value);
}

QVector<VerticalRecordFormField> buildSortedVerticalRecordFormFields(const QStringList& columnNames,
                                                                     const QStringList& rowValues,
                                                                     bool sortAlphabetically,
                                                                     const QString& fieldFilter) {
    const QString filter = fieldFilter.trimmed();
    QVector<VerticalRecordFormField> fields;
    fields.reserve(columnNames.size());
    for (int i = 0; i < columnNames.size(); ++i) {
        const QString& name = columnNames.at(i);
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive))
            continue;
        VerticalRecordFormField f;
        f.fieldName = name;
        f.displayValue = (i < rowValues.size()) ? rowValues.at(i) : QString();
        f.originalColumnIndex = i;
        fields.append(f);
    }
    if (sortAlphabetically) {
        std::stable_sort(fields.begin(), fields.end(), [](const VerticalRecordFormField& a, const VerticalRecordFormField& b) {
            const int ci = QString::compare(a.fieldName, b.fieldName, Qt::CaseInsensitive);
            if (ci != 0)
                return ci < 0;
            return a.originalColumnIndex < b.originalColumnIndex;
        });
    }
    return fields;
}

bool shouldShowFilterDropHint(bool hideFilterDropHintPreference, bool hasActiveFilter) {
    return !hideFilterDropHintPreference && !hasActiveFilter;
}

SelectAllScope resolveScopedSelectAllTarget(bool textInputHasFocus, bool resultGridHasFocus) {
    if (textInputHasFocus)
        return SelectAllScope::ActiveTextInput;
    if (resultGridHasFocus)
        return SelectAllScope::ResultGrid;
    return SelectAllScope::None;
}

QString buildQuickSelectAllTableSql(DatabaseKind kind,
                                      const QString& schemaName,
                                      const QString& tableName,
                                      int limit) {
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || schemaName.contains(QChar::Null) || tbl.contains(QChar::Null))
        return {};
    auto qId = [kind](QString id) {
        id = id.trimmed();
        if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
            kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX ||
            kind == DatabaseKind::ClickHouse || kind == DatabaseKind::Hive ||
            kind == DatabaseKind::DatabricksSql || kind == DatabaseKind::BigQuery) {
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QLatin1Char('`') + id + QLatin1Char('`');
        }
        if (kind == DatabaseKind::SQLServer) {
            id.replace(QLatin1Char(']'), QStringLiteral("]]"));
            return QLatin1Char('[') + id + QLatin1Char(']');
        }
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    const QString target = schemaName.trimmed().isEmpty()
        ? qId(tbl)
        : (qId(schemaName) + QLatin1Char('.') + qId(tbl));
    const int capped = qBound(1, limit, 100000);
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP %1 * FROM %2;").arg(capped).arg(target);
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Db2)
        return QStringLiteral("SELECT * FROM %1 FETCH FIRST %2 ROWS ONLY;").arg(target).arg(capped);
    return QStringLiteral("SELECT * FROM %1 LIMIT %2;").arg(target).arg(capped);
}

int computeBindVariablesDialogMinHeightPx(int fontPointSize, int variableCount) {
    const int pt = qBound(9, fontPointSize, 36);
    const int rows = qBound(1, variableCount, 12);
    const int rowHeight = pt * 3;
    const int buttonBarAndPadding = 96 + pt * 2;
    return qBound(200, buttonBarAndPadding + rows * rowHeight, 900);
}

QStringList preserveTableColumnOrderForFilterDialog(const QStringList& originalColumns,
                                                    const QStringList& selectedColumns) {
    if (selectedColumns.isEmpty())
        return originalColumns;
    QSet<QString> chosen;
    for (const QString& s : selectedColumns)
        chosen.insert(s.trimmed().toLower());
    QStringList ordered;
    for (const QString& orig : originalColumns) {
        if (chosen.contains(orig.trimmed().toLower()))
            ordered.append(orig);
    }
    return ordered;
}

Qt::SortOrder alignFilterDialogSortArrow(Qt::SortOrder gridSortOrder) {
    return gridSortOrder;
}

bool shouldApplyFilterDialogOnKey(int qtKey, Qt::KeyboardModifiers modifiers) {
    const bool isEnter = (qtKey == Qt::Key_Return || qtKey == Qt::Key_Enter);
    return isEnter && !modifiers.testFlag(Qt::ShiftModifier);
}

int recommendedFilterDebounceMs(int cachedRowCount) {
    if (cachedRowCount <= 2000)
        return 80;
    if (cachedRowCount <= 20000)
        return 180;
    return 300;
}

GridPaginationState computeGridPaginationState(qint64 totalRows,
                                               int requestedPage,
                                               int pageSize) {
    GridPaginationState st;
    st.pageSize = qBound(10, pageSize, 10000);
    const qint64 safeRows = qMax<qint64>(0, totalRows);
    st.totalPages = qMax(1, static_cast<int>((safeRows + st.pageSize - 1) / st.pageSize));
    st.currentPage = qBound(1, requestedPage, st.totalPages);
    st.offset = static_cast<qint64>(st.currentPage - 1) * st.pageSize;
    st.hasPrev = (st.currentPage > 1);
    st.hasNext = (st.currentPage < st.totalPages);
    return st;
}

bool shouldAutoOpenEnumComboOnFocus(bool isEnumColumn, bool focusedViaTabKey) {
    return isEnumColumn && focusedViaTabKey;
}

QVector<QStringList> parseTabularClipboardTextForNewRows(const QString& clipboardText,
                                                        QChar delimiter) {
    QVector<QStringList> rows;
    if (clipboardText.isEmpty())
        return rows;
    QString norm = clipboardText;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = norm.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).isEmpty() && i == lines.size() - 1)
            continue;
        rows.append(lines.at(i).split(delimiter, Qt::KeepEmptyParts));
    }
    return rows;
}

int resolveHorizontalWheelDelta(int angleDeltaX,
                                int angleDeltaY,
                                Qt::KeyboardModifiers modifiers) {
    if (angleDeltaX != 0)
        return angleDeltaX;
    if (modifiers.testFlag(Qt::ShiftModifier) && angleDeltaY != 0)
        return angleDeltaY;
    return 0;
}

int computeScaledGridHeaderHeightPx(int fontPixelHeight,
                                    double devicePixelRatio,
                                    int headerLines) {
    const int fontH = qBound(10, fontPixelHeight, 48);
    const int lines = qBound(1, headerLines, 4);
    const double dpr = (devicePixelRatio > 0.5 && devicePixelRatio <= 4.0) ? devicePixelRatio : 1.0;
    const int basePx = fontH * lines + 14;
    return qMax(24, static_cast<int>(basePx * (dpr > 1.25 ? 1.1 : 1.0)));
}

QStringList preserveResultColumnDisplayOrder(const QStringList& statementProjectionOrder,
                                            const QStringList& returnedColumns) {
    if (statementProjectionOrder.isEmpty())
        return returnedColumns;
    QSet<QString> availableLower;
    QHash<QString, QString> canonicalByLower;
    for (const QString& col : returnedColumns) {
        const QString key = col.trimmed().toLower();
        if (!key.isEmpty() && !availableLower.contains(key)) {
            availableLower.insert(key);
            canonicalByLower.insert(key, col);
        }
    }
    QStringList ordered;
    QSet<QString> emittedLower;
    for (const QString& proj : statementProjectionOrder) {
        const QString key = proj.trimmed().toLower();
        if (availableLower.contains(key) && !emittedLower.contains(key)) {
            emittedLower.insert(key);
            ordered.append(canonicalByLower.value(key));
        }
    }
    for (const QString& col : returnedColumns) {
        const QString key = col.trimmed().toLower();
        if (!emittedLower.contains(key)) {
            emittedLower.insert(key);
            ordered.append(col);
        }
    }
    return ordered;
}

QString formatBinary16AsUuidIfApplicable(const QVariant& cellValue,
                                         const QString& columnTypeName,
                                         bool autoFormatBinary16Uuid) {
    if (!autoFormatBinary16Uuid || !cellValue.isValid() || cellValue.isNull())
        return {};
    if (cellValue.userType() != QMetaType::QByteArray)
        return {};
    const QByteArray bytes = cellValue.toByteArray();
    if (bytes.size() != 16)
        return {};
    const QString t = columnTypeName.trimmed().toLower();
    if (!t.isEmpty() && !t.contains(QLatin1String("binary(16)")) &&
        !t.contains(QLatin1String("uuid")) && !t.contains(QLatin1String("raw(16)")) &&
        t != QLatin1String("binary")) {
        return {};
    }
    const QString hex = QString::fromLatin1(bytes.toHex()).toLower();
    return QStringLiteral("%1-%2-%3-%4-%5")
        .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
}

QVector<GridFindMatch> findTextInResultGridByColumnIndex(const QStringList& headers,
                                                          const QVector<QVariantList>& rows,
                                                          const QString& needle,
                                                          bool caseSensitive) {
    QVector<GridFindMatch> matches;
    if (needle.isEmpty())
        return matches;
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    for (int r = 0; r < rows.size(); ++r) {
        const QVariantList& row = rows.at(r);
        for (int c = 0; c < row.size(); ++c) {
            const QString cellText = row.at(c).isNull() ? QStringLiteral("NULL") : row.at(c).toString();
            if (cellText.contains(needle, cs)) {
                GridFindMatch m;
                m.row = r;
                m.column = c;
                m.columnHeader = (c < headers.size()) ? headers.at(c) : QString();
                matches.append(m);
            }
        }
    }
    return matches;
}

QString preparePastedCellValue(const QString& rawClipboardText, bool trimWhitespace) {
    return trimWhitespace ? rawClipboardText.trimmed() : rawClipboardText;
}

QString resolveResultColumnThemeRole(bool isForeignKey,
                                     bool isPrimaryKey,
                                     const QString& columnTypeName) {
    if (isForeignKey)
        return QStringLiteral("foreignKey");
    if (isPrimaryKey)
        return QStringLiteral("primaryKey");
    if (quesail::isRightAlignedNumericColumnType(columnTypeName))
        return QStringLiteral("numeric");
    return QStringLiteral("text");
}

bool shouldClearCellSelectionOverlayAfterEditorClose(bool editorClosed,
                                                   bool wasJsonOrDetailDialog) {
    return editorClosed && wasJsonOrDetailDialog;
}

int resolvePaginatedTableOpenLimit(int configuredPageSize) {
    if (configuredPageSize <= 0)
        return 100;
    return qBound(25, configuredPageSize, 10000);
}

namespace {
class ResultHeaderView final : public QHeaderView {
public:
    explicit ResultHeaderView(QWidget* parent = nullptr)
        : QHeaderView(Qt::Horizontal, parent) {
        setObjectName(QStringLiteral("resultHorizontalHeader"));
        setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        setHighlightSections(false);
        setTextElideMode(Qt::ElideRight);
        bindThemeRefresh(this, [this] { refreshLayout(); });
    }

    QFont primaryFont() const {
        QFont f = font();
        f.setWeight(QFont::Medium);
        return f;
    }

    QFont secondaryFont() const {
        QFont f = font();
        f.setWeight(QFont::Normal);
        if (f.pixelSize() > 0)
            f.setPixelSize(qMax(9, f.pixelSize() - 2));
        else if (f.pointSizeF() > 0.0)
            f.setPointSizeF(qMax<qreal>(8.0, f.pointSizeF() - 2.0));
        else
            f.setPixelSize(10);
        return f;
    }

    QSize sectionSizeFromContents(int logicalIndex) const override {
        const auto* m = model();
        if (!m || logicalIndex < 0 || logicalIndex >= m->columnCount())
            return QHeaderView::sectionSizeFromContents(logicalIndex);
        const QString raw = m->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString();
        const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const QFontMetrics pfm(primaryFont());
        const QFontMetrics sfm(secondaryFont());
        const QFontMetricsF pfmF(primaryFont());
        const QFontMetricsF sfmF(secondaryFont());
        const int line0H = qMax(13, pfm.height() - 1);
        const int subH = qMax(11, sfm.height() - 2);
        const int h = lines.size() <= 1
            ? qMax(24, line0H + 6)
            : 2 + line0H + int(lines.size() - 1) * subH + 3;
        auto lineWidth = [](const QFontMetricsF& fm, const QString& s) {
            return int(std::ceil(qMax(fm.horizontalAdvance(s), fm.boundingRect(s).width())));
        };
        int textW = lines.isEmpty() ? 0 : lineWidth(pfmF, lines[0]);
        for (qsizetype i = 1; i < lines.size(); ++i)
            textW = qMax(textW, lineWidth(sfmF, lines[i]));
        const bool hasSort = isSortIndicatorShown() && sortIndicatorSection() == logicalIndex;
        const int widthPad = 22 + (hasSort ? 14 : 0);
        return QSize(qMax(48, textW + widthPad), h);
    }

    QSize sizeHint() const override {
        const QFontMetrics pfm(primaryFont());
        int maxH = qMax(24, (pfm.height() - 1) + 6);
        const int limit = qMin(count(), 128);
        for (int i = 0; i < limit; ++i) {
            if (!isSectionHidden(i))
                maxH = qMax(maxH, sectionSizeFromContents(i).height());
        }
        return QSize(QHeaderView::sizeHint().width(), maxH);
    }

    void setModel(QAbstractItemModel* model) override {
        for (const auto& conn : modelConnections_)
            QObject::disconnect(conn);
        modelConnections_.clear();
        QHeaderView::setModel(model);
        if (model) {
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::modelReset, this, [this] {
                refreshLayout();
            }));
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::headerDataChanged, this,
                [this](Qt::Orientation orientation, int, int) {
                    if (orientation == Qt::Horizontal)
                        refreshLayout();
                }));
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::columnsInserted, this, [this] {
                refreshLayout();
            }));
            modelConnections_.push_back(QObject::connect(model, &QAbstractItemModel::columnsRemoved, this, [this] {
                refreshLayout();
            }));
        }
        refreshLayout();
    }

protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override {
        if (!painter || !rect.isValid() || logicalIndex < 0)
            return;
        painter->save();
        const auto& colors = quesail::activeThemeSpec().colors;
        const bool hovered = sectionsClickable() && isEnabled() && underMouse() && viewport() &&
            rect.contains(viewport()->mapFromGlobal(QCursor::pos()));
        const QColor bg(hovered ? colors.bgHover : colors.bgPanelHeader);
        painter->fillRect(rect, bg);

        painter->setPen(QColor(colors.borderSubtle));
        painter->drawLine(rect.topRight(), rect.bottomRight());
        painter->setPen(QColor(colors.border));
        painter->drawLine(rect.bottomLeft(), rect.bottomRight());

        const auto* m = model();
        const QString raw = m ? m->headerData(logicalIndex, Qt::Horizontal, Qt::DisplayRole).toString() : QString{};
        const QStringList lines = raw.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        const bool showSort = isSortIndicatorShown() && sortIndicatorSection() == logicalIndex;
        const QRect textRect = rect.adjusted(7, 2, -(showSort ? 20 : 7), -2);

        if (!lines.isEmpty() && textRect.width() > 2 && textRect.height() > 2) {
            const QFont pf = primaryFont();
            const QFont sf = secondaryFont();
            const QFontMetrics pfm(pf);
            const QFontMetrics sfm(sf);
            const QColor primaryColor(colors.textPrimary);
            const QColor mutedColor(colors.textMuted);

            if (lines.size() == 1) {
                painter->setFont(pf);
                painter->setPen(primaryColor);
                const QString elided = pfm.elidedText(lines[0], Qt::ElideRight, textRect.width());
                painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elided);
            } else {
                const int line0H = qMax(13, pfm.height() - 1);
                const int subH = qMax(11, sfm.height() - 2);
                int y = textRect.top();
                painter->setFont(pf);
                painter->setPen(primaryColor);
                const QString line0 = pfm.elidedText(lines[0], Qt::ElideRight, textRect.width());
                painter->drawText(QRect(textRect.left(), y, textRect.width(), line0H),
                                  Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, line0);
                y += line0H;
                painter->setFont(sf);
                for (qsizetype i = 1; i < lines.size() && y < rect.bottom(); ++i) {
                    QColor subColor = mutedColor;
                    if (i >= 2)
                        subColor.setAlphaF(0.84);
                    painter->setPen(subColor);
                    const QString subLine = sfm.elidedText(lines[i], Qt::ElideRight, textRect.width());
                    painter->drawText(QRect(textRect.left(), y, textRect.width(), subH),
                                      Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, subLine);
                    y += subH;
                }
            }
        }

        if (showSort) {
            painter->setRenderHint(QPainter::Antialiasing, true);
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(colors.textMuted));
            const qreal cx = rect.right() - 11.0;
            const qreal cy = rect.center().y() + 0.5;
            QPolygonF tri;
            if (sortIndicatorOrder() == Qt::AscendingOrder)
                tri << QPointF(cx, cy - 2.5) << QPointF(cx - 3.5, cy + 2.0) << QPointF(cx + 3.5, cy + 2.0);
            else
                tri << QPointF(cx - 3.5, cy - 2.0) << QPointF(cx + 3.5, cy - 2.0) << QPointF(cx, cy + 2.5);
            painter->drawPolygon(tri);
        }
        painter->restore();
    }

    void changeEvent(QEvent* event) override {
        QHeaderView::changeEvent(event);
        if (!event)
            return;
        const auto type = event->type();
        if (type == QEvent::StyleChange || type == QEvent::FontChange || type == QEvent::Polish) {
            refreshLayout();
            ensureHeaderWidthsAfterFontChange();
        } else if (type == QEvent::PaletteChange || type == QEvent::LanguageChange) {
            refreshLayout();
        }
    }

public:
    void refreshLayout() {
        updateGeometries();
        emit geometriesChanged();
        if (viewport())
            viewport()->update();
    }

private:
    void ensureHeaderWidthsAfterFontChange() {
        if (adjustingWidths_)
            return;
        auto* table = qobject_cast<QTableView*>(parentWidget());
        const auto* m = model();
        if (!table || !m)
            return;
        const QVariant prop = table->property("quesailMaxGridColumnWidth");
        if (!prop.isValid())
            return;
        const int maxWidth = prop.toInt();
        if (maxWidth <= 0)
            return;
        adjustingWidths_ = true;
        const int cols = qMin(m->columnCount(), count());
        for (int col = 0; col < cols; ++col) {
            if (isSectionHidden(col))
                continue;
            const int target = qMin(maxWidth, sectionSizeFromContents(col).width());
            if (target > sectionSize(col))
                resizeSection(col, target);
        }
        adjustingWidths_ = false;
    }

    QVector<QMetaObject::Connection> modelConnections_;
    bool adjustingWidths_ = false;
};
} // namespace

void installResultHeader(QTableView* grid) {
    if (!grid || dynamic_cast<ResultHeaderView*>(grid->horizontalHeader()))
        return;
    const auto* oldHeader = grid->horizontalHeader();
    const bool movable = oldHeader ? oldHeader->sectionsMovable() : true;
    const bool clickable = oldHeader ? oldHeader->sectionsClickable() : true;
    const bool stretchLast = oldHeader ? oldHeader->stretchLastSection() : false;
    const int defaultSize = oldHeader ? oldHeader->defaultSectionSize() : 155;
    const Qt::ContextMenuPolicy menuPolicy = oldHeader ? oldHeader->contextMenuPolicy() : Qt::CustomContextMenu;
    auto* header = new ResultHeaderView(grid);
    header->setSectionsMovable(movable);
    header->setSectionsClickable(clickable);
    header->setStretchLastSection(stretchLast);
    header->setDefaultSectionSize(defaultSize);
    header->setContextMenuPolicy(menuPolicy);
    grid->setHorizontalHeader(header);
}

void autoFitGridColumns(QTableView* grid, int maxColumnWidth, int minColumnWidth, int maxSampleRows) {
    if (!grid)
        return;
    const int maxWidth = qBound(kMinMaxGridColumnWidth, maxColumnWidth, kMaxMaxGridColumnWidth);
    const int minWidth = qBound(48, minColumnWidth, maxWidth);
    grid->setProperty("quesailMaxGridColumnWidth", maxWidth);
    const auto* model = grid->model();
    auto* header = grid->horizontalHeader();
    if (!model || !header)
        return;
    grid->ensurePolished();
    header->ensurePolished();
    const int colCount = model->columnCount();
    const int rowCount = model->rowCount();
    if (colCount <= 0)
        return;
    if (header->count() < colCount)
        header->doItemsLayout();
    const int sampleRows = qMin(rowCount, qMax(1, maxSampleRows));
    const QFontMetricsF cellFm(grid->font());
    const QFontMetricsF headerFm(header->font());
    auto* rh = dynamic_cast<ResultHeaderView*>(header);
    for (int col = 0; col < colCount; ++col) {
        if (header->isSectionHidden(col))
            continue;
        int width = header->sectionSizeHint(col);
        if (rh) {
            width = qMax(width, rh->sectionSizeFromContents(col).width());
        } else {
            const QString rawHeader = model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
            const QStringList headerLines = rawHeader.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            int headerTextW = 0;
            for (const QString& line : headerLines)
                headerTextW = qMax(headerTextW, int(std::ceil(qMax(headerFm.horizontalAdvance(line), headerFm.boundingRect(line).width()))));
            const bool hasSort = header->isSortIndicatorShown() && header->sortIndicatorSection() == col;
            width = qMax(width, headerTextW + 22 + (hasSort ? 14 : 0));
        }
        if (width >= maxWidth) {
            header->resizeSection(col, maxWidth);
            continue;
        }
        for (int r = 0; r < sampleRows; ++r) {
            QString text = model->data(model->index(r, col), Qt::DisplayRole).toString();
            const int nl = text.indexOf(QLatin1Char('\n'));
            if (nl >= 0)
                text.truncate(nl);
            if (text.size() > 200)
                text.truncate(200);
            if (!text.isEmpty())
                width = qMax(width, int(std::ceil(cellFm.horizontalAdvance(text))) + 22);
            if (width >= maxWidth) {
                width = maxWidth;
                break;
            }
        }
        header->resizeSection(col, qBound(minWidth, width, maxWidth));
    }
    if (rh)
        rh->refreshLayout();
}
}
