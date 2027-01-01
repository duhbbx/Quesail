#include "visual_query_builder_pane.hpp"
#include "catalog_node_context.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_tools.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "object_list_filter.hpp"
#include "search_highlights.hpp"
#include "scope_catalog_service.hpp"
#include "message_dialog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"

#include <QAbstractTableModel>
#include <QApplication>
#include <QComboBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsView>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QMetaObject>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace {

constexpr const char *kTableMimeType = "application/x-quesail-vq-table";
constexpr qreal kCardWidth = 240.0;
constexpr qreal kCardHeaderHeight = 28.0;
constexpr qreal kCardRowHeight = 22.0;
constexpr int kMaxCardRows = 32;
constexpr int kMaxCatalogTables = 500;

QString joinKindLabel(quesail::VisualJoinKind kind) {
    switch (kind) {
    case quesail::VisualJoinKind::Inner: return QStringLiteral("INNER");
    case quesail::VisualJoinKind::Left: return QStringLiteral("LEFT");
    case quesail::VisualJoinKind::Right: return QStringLiteral("RIGHT");
    case quesail::VisualJoinKind::Full: return QStringLiteral("FULL");
    case quesail::VisualJoinKind::Cross: return QStringLiteral("CROSS");
    }
    return QStringLiteral("INNER");
}

quesail::VisualJoinKind joinKindFromLabel(const QString &label) {
    const auto upper = label.trimmed().toUpper();
    if (upper == QLatin1String("LEFT"))
        return quesail::VisualJoinKind::Left;
    if (upper == QLatin1String("RIGHT"))
        return quesail::VisualJoinKind::Right;
    if (upper == QLatin1String("FULL"))
        return quesail::VisualJoinKind::Full;
    if (upper == QLatin1String("CROSS"))
        return quesail::VisualJoinKind::Cross;
    return quesail::VisualJoinKind::Inner;
}

class ComboBoxDelegate final : public QStyledItemDelegate {
public:
    ComboBoxDelegate(QStringList options, QObject *parent = nullptr)
        : QStyledItemDelegate(parent), options_(std::move(options)) {}

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &,
                          const QModelIndex &) const override {
        auto *combo = new quesail::ui::Select(parent);
        combo->addItems(options_);
        return combo;
    }

    void setEditorData(QWidget *editor, const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        const QString current = index.model()->data(index, Qt::EditRole).toString();
        const int idx = combo->findText(current, Qt::MatchFixedString);
        combo->setCurrentIndex(idx >= 0 ? idx : 0);
    }

    void setModelData(QWidget *editor, QAbstractItemModel *model,
                      const QModelIndex &index) const override {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo || !model)
            return;
        model->setData(index, combo->currentText(), Qt::EditRole);
    }

private:
    QStringList options_;
};

QString tableDisplayLabel(const quesail::VisualTableNode &node) {
    return node.alias.trimmed().isEmpty()
               ? node.tableName
               : QStringLiteral("%1 (%2)").arg(node.tableName, node.alias.trimmed());
}

QString findTableNameById(const quesail::VisualQueryModel &model, const QString &tableId) {
    for (const auto &t : model.tables) {
        if (t.tableId == tableId)
            return tableDisplayLabel(t);
    }
    return tableId;
}

QString findColumnFieldLabel(const quesail::VisualQueryModel &model, const QString &tableId,
                             const QString &columnName) {
    return findTableNameById(model, tableId) + QLatin1Char('.') + columnName;
}

QString schemaCacheKey(const QString &schema, const QString &tableName) {
    return schema.toCaseFolded() + QLatin1Char('|') + tableName.toCaseFolded();
}

} // namespace

// ---------------------------------------------------------------------------
// Left Draggable Table Palette
// ---------------------------------------------------------------------------

class VisualQueryBuilderPane::PaletteListWidget final : public QListWidget {
public:
    explicit PaletteListWidget(QWidget *parent = nullptr) : QListWidget(parent) {
        setDragEnabled(true);
        setSelectionMode(QAbstractItemView::SingleSelection);
        setDragDropMode(QAbstractItemView::DragOnly);
    }

protected:
    void startDrag(Qt::DropActions supportedActions) override {
        Q_UNUSED(supportedActions);
        auto *item = currentItem();
        if (!item)
            return;
        const QString tableName = item->data(Qt::UserRole).toString();
        if (tableName.isEmpty())
            return;

        auto *mime = new QMimeData;
        mime->setData(QString::fromLatin1(kTableMimeType), tableName.toUtf8());
        mime->setText(tableName);

        auto *drag = new QDrag(this);
        drag->setMimeData(mime);
        drag->exec(Qt::CopyAction);
#ifdef Q_OS_MACOS
        quesail::ui::syncNativeMouseButtons(this);
#endif
    }
};

// ---------------------------------------------------------------------------
// Center Graphics Canvas View
// ---------------------------------------------------------------------------

class VisualQueryBuilderPane::CanvasView final : public QGraphicsView {
public:
    std::function<void(const QString &, const QPointF &)> onTableDropped;

    explicit CanvasView(QGraphicsScene *scene, QWidget *parent = nullptr)
        : QGraphicsView(scene, parent) {
        setAcceptDrops(true);
        setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
        setDragMode(QGraphicsView::ScrollHandDrag);
        setViewportUpdateMode(QGraphicsView::BoundingRectViewportUpdate);
        setFrameShape(QFrame::NoFrame);
    }

protected:
    void dragEnterEvent(QDragEnterEvent *event) override {
        if (event->mimeData() && event->mimeData()->hasFormat(QString::fromLatin1(kTableMimeType))) {
            event->acceptProposedAction();
            return;
        }
        QGraphicsView::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent *event) override {
        if (event->mimeData() && event->mimeData()->hasFormat(QString::fromLatin1(kTableMimeType))) {
            event->acceptProposedAction();
            return;
        }
        QGraphicsView::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent *event) override {
        if (event->mimeData() && event->mimeData()->hasFormat(QString::fromLatin1(kTableMimeType))) {
            const QString tableName = QString::fromUtf8(
                event->mimeData()->data(QString::fromLatin1(kTableMimeType)));
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPoint viewPos = event->position().toPoint();
#else
            const QPoint viewPos = event->pos();
#endif
            const QPointF scenePos = mapToScene(viewPos);
            event->acceptProposedAction();
            if (onTableDropped && !tableName.isEmpty())
                onTableDropped(tableName, scenePos);
            return;
        }
        QGraphicsView::dropEvent(event);
    }
};

// ---------------------------------------------------------------------------
// Graphics Items: Table Card & Join Edge
// ---------------------------------------------------------------------------

class VisualQueryBuilderPane::TableCardItem final : public QGraphicsItem {
public:
    TableCardItem(VisualQueryBuilderPane *pane, const quesail::VisualTableNode &node,
                  const QSet<QString> &selectedColumns)
        : pane_(pane), node_(node), selectedColumns_(selectedColumns) {
        setFlag(QGraphicsItem::ItemIsMovable, true);
        setFlag(QGraphicsItem::ItemIsSelectable, true);
        setFlag(QGraphicsItem::ItemSendsGeometryChanges, true);
        setPos(node.canvasPos);
        setZValue(2.0);
    }

    const QString &tableId() const { return node_.tableId; }

    QRectF boundingRect() const override {
        const int shownRows = std::min<int>(node_.columns.size(), kMaxCardRows);
        const int extraRow = node_.columns.size() > kMaxCardRows ? 1 : 0;
        const int rows = std::max(1, shownRows + extraRow);
        return QRectF(0.0, 0.0, kCardWidth, kCardHeaderHeight + rows * kCardRowHeight + 6.0);
    }

    qreal portYForColumn(const QString &columnName) const {
        const int shownRows = std::min<int>(node_.columns.size(), kMaxCardRows);
        for (int i = 0; i < shownRows; ++i) {
            if (node_.columns[i].name.compare(columnName, Qt::CaseInsensitive) == 0) {
                return scenePos().y() + kCardHeaderHeight + i * kCardRowHeight + kCardRowHeight * 0.5;
            }
        }
        return scenePos().y() + kCardHeaderHeight * 0.5;
    }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) override {
        const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        const QRectF rect = boundingRect();
        const bool selected = isSelected();

        painter->setRenderHint(QPainter::Antialiasing, true);

        // Card container
        painter->setPen(QPen(QColor(selected ? pal.accent : pal.border), selected ? 1.8 : 1.1));
        painter->setBrush(QColor(pal.bgSurface));
        painter->drawRoundedRect(rect, 3.0, 3.0);

        // Header strip
        QPainterPath headerPath;
        headerPath.addRoundedRect(QRectF(rect.left() + 0.5, rect.top() + 0.5, rect.width() - 1.0, kCardHeaderHeight),
                                  6.0, 6.0);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(pal.bgSubtle));
        painter->drawPath(headerPath);
        painter->drawRect(QRectF(rect.left() + 0.5, rect.top() + kCardHeaderHeight - 6.0, rect.width() - 1.0, 6.5));

        painter->setPen(QPen(QColor(pal.border), 1.0));
        painter->drawLine(QPointF(rect.left(), rect.top() + kCardHeaderHeight),
                          QPointF(rect.right(), rect.top() + kCardHeaderHeight));

        // Title
        QFont titleFont = painter->font();
        titleFont.setBold(true);
        titleFont.setPixelSize(12);
        painter->setFont(titleFont);
        painter->setPen(QColor(pal.accent));
        const QRectF titleRect(10.0, 2.0, rect.width() - 36.0, kCardHeaderHeight - 2.0);
        const QString titleText = painter->fontMetrics().elidedText(
            tableDisplayLabel(node_), Qt::ElideRight, int(titleRect.width()));
        painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, titleText);

        // Close button [x]
        const QRectF closeRect = closeButtonRect();
        painter->setPen(QPen(QColor(pal.textMuted), 1.4, Qt::SolidLine, Qt::RoundCap));
        painter->drawLine(closeRect.topLeft() + QPointF(4, 4), closeRect.bottomRight() - QPointF(4, 4));
        painter->drawLine(closeRect.topRight() + QPointF(-4, 4), closeRect.bottomLeft() + QPointF(4, -4));

        // Columns
        QFont rowFont = painter->font();
        rowFont.setBold(false);
        rowFont.setPixelSize(11);
        painter->setFont(rowFont);

        if (node_.columns.isEmpty()) {
            painter->setPen(QColor(pal.textMuted));
            painter->drawText(QRectF(10.0, kCardHeaderHeight + 2.0, rect.width() - 20.0, kCardRowHeight),
                              Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("无字段信息"));
            return;
        }

        const int shownRows = std::min<int>(node_.columns.size(), kMaxCardRows);
        for (int i = 0; i < shownRows; ++i) {
            const auto &col = node_.columns[i];
            const qreal y = kCardHeaderHeight + i * kCardRowHeight;
            const bool checked = selectedColumns_.contains(col.name.toCaseFolded());

            if (checked) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(QColor(pal.bgSelected));
                painter->drawRect(QRectF(1.0, y, rect.width() - 2.0, kCardRowHeight));
            }

            // Checkbox square
            const QRectF cbRect(9.0, y + 5.0, 12.0, 12.0);
            painter->setPen(QPen(QColor(checked ? pal.accent : pal.border), 1.2));
            painter->setBrush(checked ? QColor(pal.accent) : QColor(pal.bgSurface));
            painter->drawRoundedRect(cbRect, 2.5, 2.5);
            if (checked) {
                painter->setPen(QPen(Qt::white, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter->drawLine(QPointF(cbRect.left() + 2.5, cbRect.center().y()),
                                  QPointF(cbRect.center().x() - 0.5, cbRect.bottom() - 3.0));
                painter->drawLine(QPointF(cbRect.center().x() - 0.5, cbRect.bottom() - 3.0),
                                  QPointF(cbRect.right() - 2.2, cbRect.top() + 3.0));
            }

            qreal nameX = 27.0;
            if (col.primaryKey > 0) {
                const QRectF pkRect(nameX, y + 4.0, 22.0, 14.0);
                painter->setPen(Qt::NoPen);
                painter->setBrush(QColor(pal.badgeTestBg));
                painter->drawRoundedRect(pkRect, 3.0, 3.0);
                QFont pkFont = rowFont;
                pkFont.setPixelSize(9);
                pkFont.setBold(true);
                painter->setFont(pkFont);
                painter->setPen(QColor(pal.badgeTestFg));
                painter->drawText(pkRect, Qt::AlignCenter, QStringLiteral("PK"));
                painter->setFont(rowFont);
                nameX += 26.0;
            }

            const qreal typeWidth = 74.0;
            const QRectF nameRect(nameX, y, rect.width() - nameX - typeWidth - 8.0, kCardRowHeight);
            painter->setPen(QColor(pal.textPrimary));
            painter->drawText(nameRect, Qt::AlignLeft | Qt::AlignVCenter,
                              painter->fontMetrics().elidedText(col.name, Qt::ElideRight, int(nameRect.width())));

            const QRectF typeRect(rect.width() - typeWidth - 8.0, y, typeWidth, kCardRowHeight);
            painter->setPen(QColor(pal.textMuted));
            painter->drawText(typeRect, Qt::AlignRight | Qt::AlignVCenter,
                              painter->fontMetrics().elidedText(col.type, Qt::ElideRight, int(typeRect.width())));
        }

        if (node_.columns.size() > kMaxCardRows) {
            const qreal y = kCardHeaderHeight + kMaxCardRows * kCardRowHeight;
            painter->setPen(QColor(pal.textMuted));
            painter->drawText(QRectF(10.0, y, rect.width() - 20.0, kCardRowHeight),
                              Qt::AlignLeft | Qt::AlignVCenter,
                              quesail::trText(QStringLiteral("其余 %1 个字段已折叠")).arg(node_.columns.size() - kMaxCardRows));
        }
    }

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override {
        if (change == QGraphicsItem::ItemPositionHasChanged && pane_) {
            pane_->updateTableCanvasPos(node_.tableId, value.toPointF());
        }
        return QGraphicsItem::itemChange(change, value);
    }

    void mousePressEvent(QGraphicsSceneMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            const QPointF p = event->pos();
            if (closeButtonRect().contains(p)) {
                event->accept();
                QPointer<VisualQueryBuilderPane> safePane(pane_);
                const QString id = node_.tableId;
                QTimer::singleShot(0, pane_, [safePane, id] {
                    if (safePane)
                        safePane->removeTableById(id);
                });
                return;
            }
            if (p.y() >= kCardHeaderHeight) {
                const int row = int((p.y() - kCardHeaderHeight) / kCardRowHeight);
                const int shownRows = std::min<int>(node_.columns.size(), kMaxCardRows);
                if (row >= 0 && row < shownRows) {
                    event->accept();
                    const QString colName = node_.columns[row].name;
                    if (selectedColumns_.contains(colName.toCaseFolded()))
                        selectedColumns_.remove(colName.toCaseFolded());
                    else
                        selectedColumns_.insert(colName.toCaseFolded());
                    update();
                    if (pane_)
                        pane_->toggleColumnSelected(node_.tableId, colName);
                    return;
                }
            }
        }
        QGraphicsItem::mousePressEvent(event);
    }

private:
    QRectF closeButtonRect() const {
        return QRectF(kCardWidth - 23.0, 5.0, 18.0, 18.0);
    }

    VisualQueryBuilderPane *pane_ = nullptr;
    quesail::VisualTableNode node_;
    QSet<QString> selectedColumns_;
};

class VisualQueryBuilderPane::JoinEdgeItem final : public QGraphicsItem {
public:
    JoinEdgeItem(quesail::VisualJoinEdge edge, TableCardItem *leftCard, TableCardItem *rightCard)
        : edge_(std::move(edge)), leftCard_(leftCard), rightCard_(rightCard) {
        setZValue(1.0);
        updateGeometry();
    }

    void updateGeometry() {
        prepareGeometryChange();
        if (!leftCard_ || !rightCard_) {
            path_ = QPainterPath();
            labelPos_ = QPointF();
            bounds_ = QRectF();
            return;
        }
        const QRectF lb = leftCard_->boundingRect().translated(leftCard_->scenePos());
        const QRectF rb = rightCard_->boundingRect().translated(rightCard_->scenePos());
        const qreal ly = leftCard_->portYForColumn(edge_.leftColumn);
        const qreal ry = rightCard_->portYForColumn(edge_.rightColumn);

        QPointF p1, p2, c1, c2;
        if (leftCard_ == rightCard_) {
            p1 = QPointF(lb.right(), ly);
            p2 = QPointF(lb.right(), std::min(lb.bottom() - 8.0, ry + 18.0));
            c1 = p1 + QPointF(54.0, -10.0);
            c2 = p2 + QPointF(54.0, 10.0);
        } else {
            const bool rightIsOnRight = rb.center().x() >= lb.center().x();
            p1 = QPointF(rightIsOnRight ? lb.right() : lb.left(), ly);
            p2 = QPointF(rightIsOnRight ? rb.left() : rb.right(), ry);
            const qreal dir = rightIsOnRight ? 1.0 : -1.0;
            const qreal span = std::max(44.0, std::abs(p2.x() - p1.x()) * 0.45);
            c1 = QPointF(p1.x() + dir * span, p1.y());
            c2 = QPointF(p2.x() - dir * span, p2.y());
        }

        path_ = QPainterPath(p1);
        path_.cubicTo(c1, c2, p2);
        labelPos_ = path_.pointAtPercent(0.5);
        bounds_ = path_.boundingRect().adjusted(-32.0, -18.0, 32.0, 18.0);
    }

    QRectF boundingRect() const override { return bounds_; }

    void paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) override {
        if (path_.isEmpty())
            return;
        const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        painter->setRenderHint(QPainter::Antialiasing, true);

        QPen pen(QColor(pal.accent), 1.8);
        if (edge_.joinKind == quesail::VisualJoinKind::Cross)
            pen.setStyle(Qt::DashLine);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(path_);

        const QString badge = joinKindLabel(edge_.joinKind);
        QFont f = painter->font();
        f.setPixelSize(10);
        f.setBold(true);
        painter->setFont(f);
        const QRectF pill(labelPos_.x() - 24.0, labelPos_.y() - 9.0, 48.0, 18.0);
        painter->setPen(QPen(QColor(pal.accent), 1.0));
        painter->setBrush(QColor(pal.bgSurface));
        painter->drawRoundedRect(pill, 4.0, 4.0);
        painter->setPen(QColor(pal.accent));
        painter->drawText(pill, Qt::AlignCenter, badge);
    }

private:
    quesail::VisualJoinEdge edge_;
    TableCardItem *leftCard_ = nullptr;
    TableCardItem *rightCard_ = nullptr;
    QPainterPath path_;
    QPointF labelPos_;
    QRectF bounds_;
};

// ---------------------------------------------------------------------------
// QAbstractTableModel Implementations for Config Tabs
// ---------------------------------------------------------------------------

class VisualQueryBuilderPane::OutputColumnsModel final : public QAbstractTableModel {
public:
    OutputColumnsModel(quesail::VisualQueryModel *model, std::function<void()> onEdited, QObject *parent = nullptr)
        : QAbstractTableModel(parent), model_(model), onEdited_(std::move(onEdited)) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() || !model_ ? 0 : model_->columns.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("表"));
        case 1: return quesail::trText(QStringLiteral("字段"));
        case 2: return quesail::trText(QStringLiteral("聚合"));
        case 3: return quesail::trText(QStringLiteral("输出别名"));
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 2 || index.column() == 3)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!model_ || !index.isValid() || index.row() < 0 || index.row() >= model_->columns.size())
            return {};
        const auto &col = model_->columns[index.row()];
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case 0: return findTableNameById(*model_, col.tableId);
            case 1: return col.columnName;
            case 2: return col.aggregate;
            case 3: return col.outputAlias;
            default: return {};
            }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (role != Qt::EditRole || !model_ || !index.isValid() ||
            index.row() < 0 || index.row() >= model_->columns.size())
            return false;
        auto &col = model_->columns[index.row()];
        if (index.column() == 2) {
            col.aggregate = value.toString().trimmed().toUpper();
        } else if (index.column() == 3) {
            col.outputAlias = value.toString().trimmed();
        } else {
            return false;
        }
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        if (onEdited_)
            onEdited_();
        return true;
    }

private:
    quesail::VisualQueryModel *model_ = nullptr;
    std::function<void()> onEdited_;
};

class VisualQueryBuilderPane::JoinsTableModel final : public QAbstractTableModel {
public:
    JoinsTableModel(quesail::VisualQueryModel *model, std::function<void()> onEdited, QObject *parent = nullptr)
        : QAbstractTableModel(parent), model_(model), onEdited_(std::move(onEdited)) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() || !model_ ? 0 : model_->joins.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("左表"));
        case 1: return quesail::trText(QStringLiteral("左字段"));
        case 2: return quesail::trText(QStringLiteral("连接方式"));
        case 3: return quesail::trText(QStringLiteral("右表"));
        case 4: return quesail::trText(QStringLiteral("右字段"));
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 2)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!model_ || !index.isValid() || index.row() < 0 || index.row() >= model_->joins.size())
            return {};
        const auto &edge = model_->joins[index.row()];
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case 0: return findTableNameById(*model_, edge.leftTableId);
            case 1: return edge.leftColumn;
            case 2: return joinKindLabel(edge.joinKind);
            case 3: return findTableNameById(*model_, edge.rightTableId);
            case 4: return edge.rightColumn;
            default: return {};
            }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (role != Qt::EditRole || !model_ || !index.isValid() ||
            index.row() < 0 || index.row() >= model_->joins.size() || index.column() != 2)
            return false;
        model_->joins[index.row()].joinKind = joinKindFromLabel(value.toString());
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        if (onEdited_)
            onEdited_();
        return true;
    }

private:
    quesail::VisualQueryModel *model_ = nullptr;
    std::function<void()> onEdited_;
};

class VisualQueryBuilderPane::FiltersTableModel final : public QAbstractTableModel {
public:
    FiltersTableModel(quesail::VisualQueryModel *model, std::function<void()> onEdited, QObject *parent = nullptr)
        : QAbstractTableModel(parent), model_(model), onEdited_(std::move(onEdited)) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() || !model_ ? 0 : model_->filters.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("逻辑"));
        case 1: return quesail::trText(QStringLiteral("字段"));
        case 2: return quesail::trText(QStringLiteral("运算符"));
        case 3: return quesail::trText(QStringLiteral("值表达式"));
        default: return {};
        }
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 0 || index.column() == 2 || index.column() == 3)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!model_ || !index.isValid() || index.row() < 0 || index.row() >= model_->filters.size())
            return {};
        const auto &f = model_->filters[index.row()];
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            switch (index.column()) {
            case 0: return index.row() == 0 ? QStringLiteral("WHERE") : (f.conjunctionOr ? QStringLiteral("OR") : QStringLiteral("AND"));
            case 1: return findColumnFieldLabel(*model_, f.tableId, f.columnName);
            case 2: return f.op;
            case 3: return f.valueSql;
            default: return {};
            }
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (role != Qt::EditRole || !model_ || !index.isValid() ||
            index.row() < 0 || index.row() >= model_->filters.size())
            return false;
        auto &f = model_->filters[index.row()];
        if (index.column() == 0) {
            f.conjunctionOr = value.toString().trimmed().compare(QStringLiteral("OR"), Qt::CaseInsensitive) == 0;
        } else if (index.column() == 2) {
            f.op = value.toString().trimmed().toUpper();
        } else if (index.column() == 3) {
            f.valueSql = value.toString().trimmed();
        } else {
            return false;
        }
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        if (onEdited_)
            onEdited_();
        return true;
    }

private:
    quesail::VisualQueryModel *model_ = nullptr;
    std::function<void()> onEdited_;
};

class VisualQueryBuilderPane::OrdersTableModel final : public QAbstractTableModel {
public:
    OrdersTableModel(quesail::VisualQueryModel *model, std::function<void()> onEdited, QObject *parent = nullptr)
        : QAbstractTableModel(parent), model_(model), onEdited_(std::move(onEdited)) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() || !model_ ? 0 : model_->orders.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 2;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        return quesail::trText(section == 0 ? QStringLiteral("字段") : QStringLiteral("排序方向"));
    }

    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid())
            return Qt::NoItemFlags;
        auto base = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (index.column() == 1)
            base |= Qt::ItemIsEditable;
        return base;
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!model_ || !index.isValid() || index.row() < 0 || index.row() >= model_->orders.size())
            return {};
        const auto &o = model_->orders[index.row()];
        if (role == Qt::DisplayRole || role == Qt::EditRole) {
            if (index.column() == 0)
                return findColumnFieldLabel(*model_, o.tableId, o.columnName);
            return o.descending ? QStringLiteral("DESC") : QStringLiteral("ASC");
        }
        return {};
    }

    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override {
        if (role != Qt::EditRole || !model_ || !index.isValid() ||
            index.row() < 0 || index.row() >= model_->orders.size() || index.column() != 1)
            return false;
        model_->orders[index.row()].descending =
            value.toString().trimmed().compare(QStringLiteral("DESC"), Qt::CaseInsensitive) == 0;
        emit dataChanged(index, index, {Qt::DisplayRole, Qt::EditRole});
        if (onEdited_)
            onEdited_();
        return true;
    }

private:
    quesail::VisualQueryModel *model_ = nullptr;
    std::function<void()> onEdited_;
};

// ---------------------------------------------------------------------------
// VisualQueryBuilderPane
// ---------------------------------------------------------------------------

VisualQueryBuilderPane::VisualQueryBuilderPane(QWidget *parent)
    : WorkspacePane(parent) {
    setObjectName(QStringLiteral("visualQueryBuilderPane"));
    kind = quesail::WorkspaceTabKind::Definition;
    setupUi();
    applyPaneTheme();
    rebuildSqlPreview();
    updateActionStates();
}

VisualQueryBuilderPane::~VisualQueryBuilderPane() {
    cancelPendingLoads();
    for (auto &worker : workers_) {
        if (worker.thread.joinable())
            worker.thread.join();
    }
    workers_.clear();
}

void VisualQueryBuilderPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Top Source Toolbar
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName(QStringLiteral("queryToolbar"));
    auto *toolbarRow = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(toolbarRow, 4, 4, 8);
    toolbarRow->setSpacing(6);

    connectionSelect_ = new quesail::ui::Select(toolbar);
    connectionSelect_->setMinimumWidth(160); connectionSelect_->enableTextFilter();
    connectionSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    toolbarRow->addWidget(connectionSelect_);

    databaseSelect_ = new quesail::ui::Select(toolbar);
    databaseSelect_->setObjectName(QStringLiteral("vqDatabaseSelect"));
    databaseSelect_->setMinimumWidth(130); databaseSelect_->enableTextFilter();
    databaseSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    toolbarRow->addWidget(databaseSelect_); databaseSelect_->hide();

    schemaSelect_ = new quesail::ui::Select(toolbar);
    schemaSelect_->setMinimumWidth(130); schemaSelect_->enableTextFilter();
    schemaSelect_->setSearchMode(quesail::ui::Select::SearchMode::Always);
    toolbarRow->addWidget(schemaSelect_);

    inferJoinsButton_ = new quesail::ui::Button(QStringLiteral("自动推导关联"), QStringLiteral("vqInferJoins"),
                                                quesail::ui::QuickActionIcon::Link, toolbar);
    generateSqlButton_ = new quesail::ui::Button(QStringLiteral("生成 SQL"), QStringLiteral("vqGenerateSql"),
                                                 quesail::ui::QuickActionIcon::Format, toolbar);
    runInQueryButton_ = new quesail::ui::Button(QStringLiteral("在查询页运行"), QStringLiteral("runQuery"),
                                                quesail::ui::QuickActionIcon::Run, toolbar);
    runInQueryButton_->setProperty("primary", true);
    clearCanvasButton_ = new quesail::ui::Button(QStringLiteral("清空画布"), QStringLiteral("vqClearCanvas"),
                                                 quesail::ui::QuickActionIcon::Erase, toolbar);

    toolbarRow->addWidget(inferJoinsButton_);
    toolbarRow->addWidget(generateSqlButton_);
    toolbarRow->addWidget(runInQueryButton_);
    toolbarRow->addWidget(clearCanvasButton_);
    toolbarRow->addStretch(1);

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QStringLiteral("选择连接并拖入数据表到画布"), toolbar);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    toolbarRow->addWidget(statusLabel_);
    root->addWidget(toolbar);

    // Main horizontal splitter: Left palette + Right workspace
    auto *mainSplitter = new QSplitter(Qt::Horizontal, this);
    root->addWidget(mainSplitter, 1);

    auto *palettePanel = new QWidget(mainSplitter);
    palettePanel->setMinimumWidth(200);
    palettePanel->setMaximumWidth(320);
    auto *paletteLayout = new QVBoxLayout(palettePanel);
    paletteLayout->setContentsMargins(8, 8, 6, 8); paletteLayout->setSpacing(6);
    auto *paletteTitle = new QLabel(QStringLiteral("数据表列表"), palettePanel);
    paletteTitle->setObjectName(QStringLiteral("sectionTitle")); paletteLayout->addWidget(paletteTitle);

    auto *tableFilterBox = new quesail::ui::ObjectFilterBox(palettePanel, QStringLiteral("vqTableFilter"));
    tableFilterBox->setPlaceholderText(QStringLiteral("筛选表名"));
    tableFilterInput_ = tableFilterBox->input(); paletteLayout->addWidget(tableFilterBox);

    tablePalette_ = new PaletteListWidget(palettePanel);
    paletteLayout->addWidget(tablePalette_, 1);

    addTableButton_ = new quesail::ui::Button(QStringLiteral("添加到画布"), QStringLiteral("vqAddTable"),
                                              quesail::ui::QuickActionIcon::Add, palettePanel);
    paletteLayout->addWidget(addTableButton_);

    // Right vertical splitter: Top Canvas + Bottom Config/Preview
    auto *rightSplitter = new QSplitter(Qt::Vertical, mainSplitter);

    scene_ = new QGraphicsScene(this);
    scene_->setSceneRect(-1200, -900, 3200, 2400);
    canvasView_ = new CanvasView(scene_, rightSplitter);
    canvasView_->setMinimumHeight(240);
    canvasView_->onTableDropped = [this](const QString &tableName, const QPointF &scenePos) {
        requestAddPaletteTable(tableName, scenePos, true);
    };
    rightSplitter->addWidget(canvasView_);

    // Bottom horizontal splitter: Left Config Tabs + Right SQL Preview
    auto *bottomSplitter = new QSplitter(Qt::Horizontal, rightSplitter);
    bottomSplitter->setMinimumHeight(220);

    configTabs_ = new QTabWidget(bottomSplitter);

    // Tab 1: 输出字段
    {
        auto *tab = new QWidget(configTabs_);
        auto *layout = new QVBoxLayout(tab);
        layout->setContentsMargins(6, 6, 6, 6);
        layout->setSpacing(6);

        auto *topRow = new QHBoxLayout();
        topRow->setSpacing(8);
        distinctCheck_ = new quesail::ui::CheckBox(QStringLiteral("DISTINCT 去重"), tab);
        distinctCheck_->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        topRow->addWidget(distinctCheck_);
        topRow->addSpacing(8);
        topRow->addWidget(new QLabel(QStringLiteral("LIMIT:"), tab));
        limitSpin_ = new quesail::ui::NumberInput(tab);
        limitSpin_->setRange(0, 100000);
        limitSpin_->setValue(model_.limit);
        topRow->addWidget(limitSpin_);
        topRow->addStretch(1);

        auto *upBtn = new quesail::ui::Button(QStringLiteral("上移"), QStringLiteral("vqColUp"),
                                              quesail::ui::QuickActionIcon::Up, tab);
        auto *downBtn = new quesail::ui::Button(QStringLiteral("下移"), QStringLiteral("vqColDown"),
                                                quesail::ui::QuickActionIcon::Down, tab);
        auto *delBtn = new quesail::ui::Button(QStringLiteral("移除"), QStringLiteral("vqColRemove"),
                                               quesail::ui::QuickActionIcon::Remove, tab);
        topRow->addWidget(upBtn);
        topRow->addWidget(downBtn);
        topRow->addWidget(delBtn);
        layout->addLayout(topRow);

        outputColumnsModel_ = new OutputColumnsModel(&model_, [this] { rebuildSqlPreview(); }, tab);
        outputColumnsView_ = new QTableView(tab);
        outputColumnsView_->setModel(outputColumnsModel_);
        outputColumnsView_->setSelectionBehavior(QAbstractItemView::SelectRows);
        outputColumnsView_->setSelectionMode(QAbstractItemView::SingleSelection);
        outputColumnsView_->setAlternatingRowColors(true);
        outputColumnsView_->verticalHeader()->setVisible(false);
        outputColumnsView_->horizontalHeader()->setStretchLastSection(true);
        outputColumnsView_->setItemDelegateForColumn(
            2, new ComboBoxDelegate({QString(), QStringLiteral("COUNT"), QStringLiteral("SUM"),
                                     QStringLiteral("AVG"), QStringLiteral("MIN"), QStringLiteral("MAX")},
                                    outputColumnsView_));
        layout->addWidget(outputColumnsView_, 1);

        connect(upBtn, &QToolButton::clicked, this, [this] { moveSelectedOutputColumn(-1); });
        connect(downBtn, &QToolButton::clicked, this, [this] { moveSelectedOutputColumn(1); });
        connect(delBtn, &QToolButton::clicked, this, [this] { removeSelectedOutputColumn(); });
        connect(distinctCheck_, &QCheckBox::toggled, this, [this](bool checked) {
            model_.distinct = checked;
            rebuildSqlPreview();
        });
        connect(limitSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int val) {
            model_.limit = val;
            rebuildSqlPreview();
        });

        configTabs_->addTab(tab, QStringLiteral("输出字段"));
    }

    // Tab 2: 表关联 JOIN
    {
        auto *tab = new QWidget(configTabs_);
        auto *layout = new QVBoxLayout(tab);
        layout->setContentsMargins(6, 6, 6, 6);
        layout->setSpacing(6);

        auto *addBar = new QHBoxLayout();
        addBar->setSpacing(4);
        joinLeftPicker_ = new quesail::ui::Select(tab);
        joinKindPicker_ = new quesail::ui::Select(tab);
        joinKindPicker_->addItems({QStringLiteral("INNER"), QStringLiteral("LEFT"),
                                   QStringLiteral("RIGHT"), QStringLiteral("FULL"), QStringLiteral("CROSS")});
        joinRightPicker_ = new quesail::ui::Select(tab);
        auto *addJoinBtn = new quesail::ui::Button(QStringLiteral("添加关联"), QStringLiteral("vqAddJoin"),
                                                   quesail::ui::QuickActionIcon::Add, tab);
        auto *delJoinBtn = new quesail::ui::Button(QStringLiteral("删除"), QStringLiteral("vqDelJoin"),
                                                   quesail::ui::QuickActionIcon::Remove, tab);
        addBar->addWidget(joinLeftPicker_, 1);
        addBar->addWidget(joinKindPicker_);
        addBar->addWidget(joinRightPicker_, 1);
        addBar->addWidget(addJoinBtn);
        addBar->addWidget(delJoinBtn);
        layout->addLayout(addBar);

        joinsModel_ = new JoinsTableModel(&model_, [this] {
            updateCanvasEdgePaths();
            rebuildSqlPreview();
        }, tab);
        joinsView_ = new QTableView(tab);
        joinsView_->setModel(joinsModel_);
        joinsView_->setSelectionBehavior(QAbstractItemView::SelectRows);
        joinsView_->setSelectionMode(QAbstractItemView::SingleSelection);
        joinsView_->setAlternatingRowColors(true);
        joinsView_->verticalHeader()->setVisible(false);
        joinsView_->horizontalHeader()->setStretchLastSection(true);
        joinsView_->setItemDelegateForColumn(
            2, new ComboBoxDelegate({QStringLiteral("INNER"), QStringLiteral("LEFT"),
                                     QStringLiteral("RIGHT"), QStringLiteral("FULL"), QStringLiteral("CROSS")},
                                    joinsView_));
        layout->addWidget(joinsView_, 1);

        connect(addJoinBtn, &QToolButton::clicked, this, &VisualQueryBuilderPane::addJoinFromBar);
        connect(delJoinBtn, &QToolButton::clicked, this, &VisualQueryBuilderPane::removeSelectedJoin);

        configTabs_->addTab(tab, QStringLiteral("表关联 JOIN"));
    }

    // Tab 3: 过滤与排序
    {
        auto *tab = new QWidget(configTabs_);
        auto *layout = new QVBoxLayout(tab);
        layout->setContentsMargins(6, 6, 6, 6);
        layout->setSpacing(6);

        // Filters bar
        auto *filterBar = new QHBoxLayout();
        filterBar->setSpacing(4);
        filterLogicPicker_ = new quesail::ui::Select(tab);
        filterLogicPicker_->addItems({QStringLiteral("AND"), QStringLiteral("OR")});
        filterColumnPicker_ = new quesail::ui::Select(tab);
        filterOpPicker_ = new quesail::ui::Select(tab);
        filterOpPicker_->addItems({QStringLiteral("="), QStringLiteral("!="), QStringLiteral(">"),
                                   QStringLiteral(">="), QStringLiteral("<"), QStringLiteral("<="),
                                   QStringLiteral("LIKE"), QStringLiteral("NOT LIKE"),
                                   QStringLiteral("IN"), QStringLiteral("IS NULL"), QStringLiteral("IS NOT NULL")});
        filterValueInput_ = new quesail::ui::TextInput(tab);
        filterValueInput_->setPlaceholderText(QStringLiteral("值表达式，如 'active' 或 100"));
        auto *addFilterBtn = new quesail::ui::Button(QStringLiteral("添加条件"), QStringLiteral("vqAddFilter"),
                                                     quesail::ui::QuickActionIcon::Add, tab);
        auto *delFilterBtn = new quesail::ui::Button(QStringLiteral("删除"), QStringLiteral("vqDelFilter"),
                                                     quesail::ui::QuickActionIcon::Remove, tab);
        filterBar->addWidget(filterLogicPicker_);
        filterBar->addWidget(filterColumnPicker_, 1);
        filterBar->addWidget(filterOpPicker_);
        filterBar->addWidget(filterValueInput_, 1);
        filterBar->addWidget(addFilterBtn);
        filterBar->addWidget(delFilterBtn);
        layout->addLayout(filterBar);

        filtersModel_ = new FiltersTableModel(&model_, [this] { rebuildSqlPreview(); }, tab);
        filtersView_ = new QTableView(tab);
        filtersView_->setModel(filtersModel_);
        filtersView_->setSelectionBehavior(QAbstractItemView::SelectRows);
        filtersView_->setSelectionMode(QAbstractItemView::SingleSelection);
        filtersView_->setAlternatingRowColors(true);
        filtersView_->verticalHeader()->setVisible(false);
        filtersView_->horizontalHeader()->setStretchLastSection(true);
        filtersView_->setItemDelegateForColumn(
            0, new ComboBoxDelegate({QStringLiteral("AND"), QStringLiteral("OR")}, filtersView_));
        filtersView_->setItemDelegateForColumn(
            2, new ComboBoxDelegate({QStringLiteral("="), QStringLiteral("!="), QStringLiteral(">"),
                                     QStringLiteral(">="), QStringLiteral("<"), QStringLiteral("<="),
                                     QStringLiteral("LIKE"), QStringLiteral("NOT LIKE"),
                                     QStringLiteral("IN"), QStringLiteral("IS NULL"), QStringLiteral("IS NOT NULL")},
                                    filtersView_));
        layout->addWidget(filtersView_, 1);

        // Orders bar
        auto *orderBar = new QHBoxLayout();
        orderBar->setSpacing(4);
        orderColumnPicker_ = new quesail::ui::Select(tab);
        orderDirPicker_ = new quesail::ui::Select(tab);
        orderDirPicker_->addItems({QStringLiteral("ASC"), QStringLiteral("DESC")});
        auto *addOrderBtn = new quesail::ui::Button(QStringLiteral("添加排序"), QStringLiteral("vqAddOrder"),
                                                    quesail::ui::QuickActionIcon::Add, tab);
        auto *delOrderBtn = new quesail::ui::Button(QStringLiteral("删除"), QStringLiteral("vqDelOrder"),
                                                    quesail::ui::QuickActionIcon::Remove, tab);
        orderBar->addWidget(new QLabel(QStringLiteral("排序:"), tab));
        orderBar->addWidget(orderColumnPicker_, 1);
        orderBar->addWidget(orderDirPicker_);
        orderBar->addWidget(addOrderBtn);
        orderBar->addWidget(delOrderBtn);
        layout->addLayout(orderBar);

        ordersModel_ = new OrdersTableModel(&model_, [this] { rebuildSqlPreview(); }, tab);
        ordersView_ = new QTableView(tab);
        ordersView_->setModel(ordersModel_);
        ordersView_->setSelectionBehavior(QAbstractItemView::SelectRows);
        ordersView_->setSelectionMode(QAbstractItemView::SingleSelection);
        ordersView_->setAlternatingRowColors(true);
        ordersView_->verticalHeader()->setVisible(false);
        ordersView_->horizontalHeader()->setStretchLastSection(true);
        ordersView_->setItemDelegateForColumn(
            1, new ComboBoxDelegate({QStringLiteral("ASC"), QStringLiteral("DESC")}, ordersView_));
        layout->addWidget(ordersView_, 1);

        connect(addFilterBtn, &QToolButton::clicked, this, &VisualQueryBuilderPane::addFilterFromBar);
        connect(delFilterBtn, &QToolButton::clicked, this, &VisualQueryBuilderPane::removeSelectedFilter);
        connect(addOrderBtn, &QToolButton::clicked, this, &VisualQueryBuilderPane::addOrderFromBar);
        connect(delOrderBtn, &QToolButton::clicked, this, &VisualQueryBuilderPane::removeSelectedOrder);

        configTabs_->addTab(tab, QStringLiteral("过滤与排序"));
    }

    // Right SQL Preview Card
    sqlPreviewCard_ = new QFrame(bottomSplitter);
    quesail::ui::styleCardPanel(sqlPreviewCard_);
    auto *previewLayout = new QVBoxLayout(sqlPreviewCard_);
    previewLayout->setContentsMargins(8, 8, 8, 8);
    previewLayout->setSpacing(6);

    auto *previewHeader = new QLabel(QStringLiteral("SQL 预览"), sqlPreviewCard_);
    previewHeader->setObjectName(QStringLiteral("sectionTitle"));
    previewLayout->addWidget(previewHeader);

    sqlPreview_ = new SqlReadOnlyView(sqlPreviewCard_);
    sqlPreview_->setFormattingEnabled(false);
    previewLayout->addWidget(sqlPreview_->withActions(true), 1);

    bottomSplitter->setStretchFactor(0, 3);
    bottomSplitter->setStretchFactor(1, 2);
    rightSplitter->setStretchFactor(0, 3);
    rightSplitter->setStretchFactor(1, 2);
    mainSplitter->setStretchFactor(0, 1);
    mainSplitter->setStretchFactor(1, 4);

    // Signal wiring
    connect(connectionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onConnectionChanged(); });
    connect(databaseSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onDatabaseChanged(); });
    connect(schemaSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { onSchemaChanged(); });
    connect(&quesail::ui::ScopeCatalogService::instance(), &quesail::ui::ScopeCatalogService::profileAuthenticated, this, [this](const QString &pid) {
        if (pid.isEmpty() || pid != currentProfile_.id) return;
        if (usesDatabaseSelector() && discoveredDatabases_.isEmpty()) fetchDatabasesAsync();
        if (pid == needsAuthProfileId_) { needsAuthProfileId_.clear(); startLoadSchemasAndTables(effectiveProfile(), currentSchema_); }
    });
    connect(inferJoinsButton_, &QToolButton::clicked, this, &VisualQueryBuilderPane::inferJoins);
    connect(generateSqlButton_, &QToolButton::clicked, this, [this] {
        rebuildSqlPreview();
        statusLabel_->setText(QStringLiteral("SQL 已更新"));
    });
    connect(runInQueryButton_, &QToolButton::clicked, this, &VisualQueryBuilderPane::runInQueryPage);
    connect(clearCanvasButton_, &QToolButton::clicked, this, &VisualQueryBuilderPane::clearCanvas);
    quesail::ui::bindViewSearchHighlight(tablePalette_, tableFilterInput_, false);
    connect(tableFilterBox, &quesail::ui::ObjectFilterBox::filterChanged, this, &VisualQueryBuilderPane::populateTablePalette);
    connect(tablePalette_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
        if (!item)
            return;
        requestAddPaletteTable(item->data(Qt::UserRole).toString(), QPointF(), false);
    });
    connect(addTableButton_, &QToolButton::clicked, this, [this] {
        auto *item = tablePalette_->currentItem();
        if (!item)
            return;
        requestAddPaletteTable(item->data(Qt::UserRole).toString(), QPointF(), false);
    });
}

void VisualQueryBuilderPane::applyPaneTheme() {
    const auto pal = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    if (scene_)
        scene_->setBackgroundBrush(QColor(pal.bgCanvas));
    if (sqlPreviewCard_)
        quesail::ui::styleCardPanel(sqlPreviewCard_);
}

void VisualQueryBuilderPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void VisualQueryBuilderPane::refreshConnections() {
    QVector<quesail::ConnectionProfile> list;
    if (connectionsProvider)
        list = connectionsProvider();

    if (!currentProfile_.id.isEmpty()) {
        const bool present = std::any_of(list.cbegin(), list.cend(), [&](const auto &p) {
            return p.id == currentProfile_.id;
        });
        if (!present)
            list.prepend(currentProfile_);
    }

    profiles_ = std::move(list);
    const QString prevId = currentProfile_.id;
    const QSignalBlocker blocker(connectionSelect_);
    connectionSelect_->clear();
    for (const auto &profile : profiles_) {
        connectionSelect_->addItem(quesail::ui::connectionListIcon(profile.driver),
                                   profile.name.isEmpty() ? profile.id : profile.name,
                                   profile.id);
    }
    if (!prevId.isEmpty()) {
        const int idx = connectionSelect_->findData(prevId);
        if (idx >= 0)
            connectionSelect_->setCurrentIndex(idx);
    }
    updateActionStates();
}

void VisualQueryBuilderPane::setConnection(const quesail::ConnectionProfile &profile, const QString &schema, const QString &db) {
    currentProfile_ = profile; profileId = profile.id;
    currentDatabase_ = !db.trimmed().isEmpty() ? db.trimmed() : profile.database.trimmed();
    database = currentDatabase_; currentSchema_ = schema;
    discoveredDatabases_.clear(); cachedDefinitions_.clear(); availableTables_.clear();
    populateTablePalette(); refreshConnections();
    {
        const QSignalBlocker blocker(connectionSelect_);
        const int idx = connectionSelect_->findData(profile.id);
        if (idx >= 0) connectionSelect_->setCurrentIndex(idx);
    }
    syncDatabaseControl(currentDatabase_); fetchDatabasesAsync();
    rebuildSqlPreview(); startLoadSchemasAndTables(effectiveProfile(), schema);
}

void VisualQueryBuilderPane::onConnectionChanged() {
    if (syncingUi_)
        return;
    const QString selectedId = connectionSelect_->currentData().toString();
    if (selectedId.isEmpty()) {
        refreshConnections();
        return;
    }
    for (const auto &p : profiles_) {
        if (p.id == selectedId) {
            setConnection(p, {});
            return;
        }
    }
}

void VisualQueryBuilderPane::onSchemaChanged() {
    if (syncingUi_ || currentProfile_.id.isEmpty())
        return;
    const QString schema = schemaSelect_->currentText().trimmed();
    if (schema.isEmpty())
        return;
    currentSchema_ = schema;
    startLoadTablesForSchema(effectiveProfile(), schema);
}

void VisualQueryBuilderPane::cancelPendingLoads() {
    ++loadGeneration_;
    if (activeCancel_) { activeCancel_->store(true); activeCancel_.reset(); }
}

void VisualQueryBuilderPane::launchBackgroundTask(std::function<void(const quesail::Cancellation &)> work) {
    cancelPendingLoads();
    // Prune completed worker threads before spawning a new one.
    workers_.erase(std::remove_if(workers_.begin(), workers_.end(), [](BackgroundWorker &w) {
        if (w.finished && w.finished->load()) {
            if (w.thread.joinable())
                w.thread.join();
            return true;
        }
        return false;
    }), workers_.end());

    const auto cancel = quesail::cancellation();
    activeCancel_ = cancel;
    loading_ = true;
    updateActionStates();

    auto finishedFlag = std::make_shared<std::atomic_bool>(false);
    BackgroundWorker worker;
    worker.finished = finishedFlag;
    worker.thread = std::thread([work = std::move(work), cancel, finishedFlag]() mutable {
        try {
            work(cancel);
        } catch (...) {
        }
        finishedFlag->store(true);
    });
    workers_.push_back(std::move(worker));
}

void VisualQueryBuilderPane::startLoadSchemasAndTables(const quesail::ConnectionProfile &profile,
                                                       const QString &preferredSchema) {
    if (profile.id.isEmpty() && profile.database.isEmpty() && profile.host.isEmpty()) return;
    quesail::ConnectionProfile work = profile;
    if (!quesail::tryPrepareSilentCredentials(work)) { cancelPendingLoads(); loading_ = false; needsAuthProfileId_ = profile.id; statusLabel_->setText(quesail::trText(QStringLiteral("连接需要验证后自动读取表列表"))); updateActionStates(); return; }
    needsAuthProfileId_.clear();
    statusLabel_->setText(QStringLiteral("正在加载 Schema 与表列表"));
    QPointer<VisualQueryBuilderPane> self(this);
    launchBackgroundTask([self, profile = work, preferredSchema](const quesail::Cancellation &cancel) {
        QStringList schemas;
        QVector<quesail::CatalogNode> tables;
        QString selectedSchema = preferredSchema.trimmed();
        QString error;

        try {
            auto db = quesail::connectDatabase(profile);
            if (!db)
                throw std::runtime_error("无法建立数据库连接");

            if (profile.driver == quesail::DatabaseKind::SQLite) {
                schemas << QStringLiteral("main");
            } else {
                quesail::CatalogNode root;
                root.kind = QStringLiteral("connection");
                const auto rootRes = quesail::loadCatalog(*db, profile, root, cancel);
                if (!rootRes.error.isEmpty())
                    throw std::runtime_error(rootRes.error.toStdString());

                QVector<quesail::CatalogNode> dbNodes;
                for (const auto &node : rootRes.nodes) {
                    if (node.kind == QLatin1String("schema")) {
                        schemas << node.name;
                    } else if (node.kind == QLatin1String("database")) {
                        dbNodes << node;
                    }
                }

                if (schemas.isEmpty() && !dbNodes.isEmpty()) {
                    if (quesail::isMySqlFamily(profile.driver) || quesail::isAnalyticalMySql(profile.driver)) {
                        for (const auto &node : dbNodes)
                            schemas << node.name;
                    } else {
                        const quesail::CatalogNode targetDb = quesail::ui::pickPreferredDatabaseNode(dbNodes, profile.database, profile.driver);
                        const auto schRes = quesail::loadCatalog(*db, profile, targetDb, cancel);
                        if (!schRes.error.isEmpty())
                            throw std::runtime_error(schRes.error.toStdString());
                        for (const auto &node : schRes.nodes) {
                            if (node.kind == QLatin1String("schema"))
                                schemas << node.name;
                        }
                    }
                }
            }

            if (cancel->load())
                return;

            if (selectedSchema.isEmpty() && !schemas.isEmpty()) {
                for (const auto &s : schemas) {
                    if (!profile.database.isEmpty() && s.compare(profile.database, Qt::CaseInsensitive) == 0) {
                        selectedSchema = s;
                        break;
                    }
                }
                if (selectedSchema.isEmpty() && schemas.contains(QStringLiteral("public"), Qt::CaseInsensitive)) {
                    for (const auto &s : schemas) {
                        if (s.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0) {
                            selectedSchema = s;
                            break;
                        }
                    }
                }
                if (selectedSchema.isEmpty())
                    selectedSchema = schemas.first();
            }

            if (!selectedSchema.isEmpty() || profile.driver == quesail::DatabaseKind::SQLite) {
                quesail::CatalogNode folder;
                folder.kind = QStringLiteral("tables");
                if (quesail::isMySqlFamily(profile.driver) || quesail::isAnalyticalMySql(profile.driver) ||
                    profile.driver == quesail::DatabaseKind::SQLite) {
                    folder.database = selectedSchema.isEmpty() ? QStringLiteral("main") : selectedSchema;
                    if (profile.driver == quesail::DatabaseKind::SQLite)
                        folder.schema = folder.database;
                } else {
                    folder.database = profile.database;
                    folder.schema = selectedSchema;
                }

                const auto tablesRes = quesail::loadCatalog(*db, profile, folder, cancel);
                if (!tablesRes.error.isEmpty())
                    throw std::runtime_error(tablesRes.error.toStdString());
                for (const auto &node : tablesRes.nodes) {
                    if (node.kind == QLatin1String("table") || node.kind == QLatin1String("view")) {
                        tables << node;
                        if (tables.size() >= kMaxCatalogTables)
                            break;
                    }
                }
            }
        } catch (const std::exception &e) {
            if (!cancel->load())
                error = QString::fromUtf8(e.what());
        }

        if (!self || cancel->load())
            return;

        QMetaObject::invokeMethod(self, [self, cancel, schemas, selectedSchema, tables, error]() mutable {
            if (!self || cancel->load() || self->activeCancel_ != cancel)
                return;
            self->loading_ = false;
            self->activeCancel_.reset();
            self->updateActionStates();

            if (!error.isEmpty()) {
                quesail::ui::setStatusLabelText(self->statusLabel_, QStringLiteral("加载表列表失败"), quesail::ui::StatusTone::Error);
                quesail::ui::MessageDialog::warning(self, QStringLiteral("加载数据表失败"), error);
                return;
            }

            {
                const QSignalBlocker blocker(self->schemaSelect_);
                self->syncingUi_ = true;
                self->schemaSelect_->clear();
                self->schemaSelect_->addItems(schemas);
                quesail::ui::selectOrInsertFallbackText(self->schemaSelect_, selectedSchema);
                self->syncingUi_ = false;
            }
            self->currentSchema_ = self->schemaSelect_->currentText().trimmed();
            self->availableTables_ = std::move(tables);
            self->populateTablePalette();
            quesail::ui::setStatusLabelText(self->statusLabel_,
                quesail::trText(QStringLiteral("已加载 %1 张表")).arg(self->availableTables_.size()), quesail::ui::StatusTone::Success);
        }, Qt::QueuedConnection);
    });
}

void VisualQueryBuilderPane::startLoadTablesForSchema(const quesail::ConnectionProfile &profile,
                                                      const QString &schema) {
    quesail::ConnectionProfile work = profile;
    if (!quesail::tryPrepareSilentCredentials(work)) { cancelPendingLoads(); loading_ = false; needsAuthProfileId_ = profile.id; statusLabel_->setText(quesail::trText(QStringLiteral("连接需要验证后自动读取表列表"))); updateActionStates(); return; }
    needsAuthProfileId_.clear();
    statusLabel_->setText(quesail::trText(QStringLiteral("正在加载 %1 中的表")).arg(schema));
    QPointer<VisualQueryBuilderPane> self(this);
    launchBackgroundTask([self, profile = work, schema](const quesail::Cancellation &cancel) {
        QVector<quesail::CatalogNode> tables;
        QString error;
        try {
            auto db = quesail::connectDatabase(profile);
            if (!db)
                throw std::runtime_error("无法建立数据库连接");

            quesail::CatalogNode folder;
            folder.kind = QStringLiteral("tables");
            if (quesail::isMySqlFamily(profile.driver) || quesail::isAnalyticalMySql(profile.driver) ||
                profile.driver == quesail::DatabaseKind::SQLite) {
                folder.database = schema.isEmpty() ? QStringLiteral("main") : schema;
                if (profile.driver == quesail::DatabaseKind::SQLite)
                    folder.schema = folder.database;
            } else {
                folder.database = profile.database;
                folder.schema = schema;
            }

            const auto tablesRes = quesail::loadCatalog(*db, profile, folder, cancel);
            if (!tablesRes.error.isEmpty())
                throw std::runtime_error(tablesRes.error.toStdString());
            for (const auto &node : tablesRes.nodes) {
                if (node.kind == QLatin1String("table") || node.kind == QLatin1String("view")) {
                    tables << node;
                    if (tables.size() >= kMaxCatalogTables)
                        break;
                }
            }
        } catch (const std::exception &e) {
            if (!cancel->load())
                error = QString::fromUtf8(e.what());
        }

        if (!self || cancel->load())
            return;

        QMetaObject::invokeMethod(self, [self, cancel, tables, error]() mutable {
            if (!self || cancel->load() || self->activeCancel_ != cancel)
                return;
            self->loading_ = false;
            self->activeCancel_.reset();
            self->updateActionStates();

            if (!error.isEmpty()) {
                quesail::ui::setStatusLabelText(self->statusLabel_, QStringLiteral("加载表列表失败"), quesail::ui::StatusTone::Error);
                quesail::ui::MessageDialog::warning(self, QStringLiteral("加载数据表失败"), error);
                return;
            }

            self->availableTables_ = std::move(tables);
            self->populateTablePalette();
            quesail::ui::setStatusLabelText(self->statusLabel_,
                quesail::trText(QStringLiteral("已加载 %1 张表")).arg(self->availableTables_.size()), quesail::ui::StatusTone::Success);
        }, Qt::QueuedConnection);
    });
}

void VisualQueryBuilderPane::populateTablePalette() {
    tablePalette_->clear();
    const QString filter = tableFilterInput_->text().trimmed();
    auto nameOf = [](const quesail::CatalogNode &n) { return n.object.isEmpty() ? n.name : n.object; };
    const auto part = quesail::ui::partitionMatchedIndices(int(availableTables_.size()), !filter.isEmpty(), quesail::ui::onlyShowMatchesFor(tableFilterInput_), nullptr, [&](int i) { return nameOf(availableTables_.at(i)).contains(filter, Qt::CaseInsensitive); });
    for (int row = 0; row < part.ordered.size(); ++row) {
        const auto &node = availableTables_.at(part.ordered.at(row));
        auto *item = new QListWidgetItem(quesail::ui::objectIcon(node.kind), nameOf(node), tablePalette_);
        item->setData(Qt::UserRole, nameOf(node)); item->setData(quesail::ui::searchMatchMutedRole, row >= part.matchedCount);
    }
}

void VisualQueryBuilderPane::requestAddPaletteTable(const QString &tableName, const QPointF &scenePos,
                                                   bool hasExplicitPos) {
    if (tableName.trimmed().isEmpty())
        return;

    const QString key = schemaCacheKey(currentSchema_, tableName);
    if (cachedDefinitions_.contains(key)) {
        addTableDefinition(cachedDefinitions_.value(key), hasExplicitPos ? scenePos : QPointF());
        return;
    }

    quesail::CatalogNode targetNode;
    bool found = false;
    for (const auto &node : availableTables_) {
        const QString name = node.object.isEmpty() ? node.name : node.object;
        if (name.compare(tableName, Qt::CaseInsensitive) == 0) {
            targetNode = node;
            found = true;
            break;
        }
    }
    if (!found) {
        const auto eff = effectiveProfile();
        targetNode.kind = QStringLiteral("table"); targetNode.name = tableName; targetNode.object = tableName;
        targetNode.schema = currentSchema_; targetNode.database = eff.database;
    }

    statusLabel_->setText(quesail::trText(QStringLiteral("正在读取表 %1 结构")).arg(tableName));
    QPointer<VisualQueryBuilderPane> self(this);
    const auto profile = effectiveProfile();

    launchBackgroundTask([self, profile, targetNode, key, scenePos, hasExplicitPos](const quesail::Cancellation &cancel) {
        quesail::TableDefinition def;
        QString error;
        try {
            const auto scoped = quesail::scopeDatabase(profile, targetNode);
            auto db = quesail::connectDatabase(scoped);
            if (!db) throw std::runtime_error("无法建立数据库连接");
            def = quesail::readTableDefinition(*db, scoped, targetNode, cancel, true);
        } catch (const std::exception &e) {
            if (!cancel->load())
                error = QString::fromUtf8(e.what());
        }

        if (!self || cancel->load())
            return;

        QMetaObject::invokeMethod(self, [self, cancel, def, key, scenePos, hasExplicitPos, error]() {
            if (!self || cancel->load() || self->activeCancel_ != cancel)
                return;
            self->loading_ = false;
            self->activeCancel_.reset();
            self->updateActionStates();

            if (!error.isEmpty()) {
                quesail::ui::setStatusLabelText(self->statusLabel_, QStringLiteral("读取表结构失败"), quesail::ui::StatusTone::Error);
                quesail::ui::MessageDialog::warning(self, QStringLiteral("读取表结构失败"), error);
                return;
            }

            self->cachedDefinitions_.insert(key, def);
            self->addTableDefinition(def, hasExplicitPos ? scenePos : QPointF());
            quesail::ui::setStatusLabelText(self->statusLabel_, quesail::trText(QStringLiteral("已添加表 %1")).arg(def.node.object), quesail::ui::StatusTone::Success);
        }, Qt::QueuedConnection);
    });
}

void VisualQueryBuilderPane::addTableDefinition(const quesail::TableDefinition &definition, const QPointF &pos) {
    quesail::VisualTableNode node;
    node.tableId = QStringLiteral("t%1").arg(nextTableSeq_++);
    node.tableName = definition.node.object.isEmpty() ? definition.node.name : definition.node.object;
    node.schema = !definition.node.schema.isEmpty()
                      ? definition.node.schema
                      : (quesail::isMySqlFamily(currentDialect()) ? definition.node.database : currentSchema_);
    node.columns = definition.columns;
    node.objects = definition.objects;

    // Assign an alias automatically if the same table appears more than once on the canvas.
    int sameNameCount = 0;
    for (const auto &existing : model_.tables) {
        if (existing.tableName.compare(node.tableName, Qt::CaseInsensitive) == 0)
            ++sameNameCount;
    }
    if (sameNameCount > 0)
        node.alias = QStringLiteral("%1_%2").arg(node.tableName).arg(sameNameCount + 1);

    if (pos.isNull() && !model_.tables.isEmpty()) {
        const int idx = model_.tables.size();
        node.canvasPos = QPointF(40.0 + (idx % 3) * 290.0, 40.0 + (idx / 3) * 260.0);
    } else if (pos.isNull()) {
        node.canvasPos = QPointF(40.0, 40.0);
    } else {
        node.canvasPos = pos;
    }

    model_.tables.push_back(std::move(node));
    rebuildCanvas();
    refreshFieldPickers();
    refreshAllConfigModels();
    rebuildSqlPreview();
    updateActionStates();
}

void VisualQueryBuilderPane::removeTableById(const QString &tableId) {
    model_.tables.erase(
        std::remove_if(model_.tables.begin(), model_.tables.end(),
                       [&](const auto &t) { return t.tableId == tableId; }),
        model_.tables.end());
    model_.joins.erase(
        std::remove_if(model_.joins.begin(), model_.joins.end(),
                       [&](const auto &j) { return j.leftTableId == tableId || j.rightTableId == tableId; }),
        model_.joins.end());
    model_.columns.erase(
        std::remove_if(model_.columns.begin(), model_.columns.end(),
                       [&](const auto &c) { return c.tableId == tableId; }),
        model_.columns.end());
    model_.filters.erase(
        std::remove_if(model_.filters.begin(), model_.filters.end(),
                       [&](const auto &f) { return f.tableId == tableId; }),
        model_.filters.end());
    model_.orders.erase(
        std::remove_if(model_.orders.begin(), model_.orders.end(),
                       [&](const auto &o) { return o.tableId == tableId; }),
        model_.orders.end());

    rebuildCanvas();
    refreshFieldPickers();
    refreshAllConfigModels();
    rebuildSqlPreview();
    updateActionStates();
}

void VisualQueryBuilderPane::toggleColumnSelected(const QString &tableId, const QString &columnName) {
    const auto existing = std::find_if(model_.columns.begin(), model_.columns.end(), [&](const auto &col) {
        return col.tableId == tableId && col.columnName.compare(columnName, Qt::CaseInsensitive) == 0;
    });
    if (existing != model_.columns.end()) {
        model_.columns.erase(existing);
    } else {
        quesail::VisualSelectColumn sel;
        sel.tableId = tableId;
        sel.columnName = columnName;
        model_.columns.push_back(std::move(sel));
    }
    outputColumnsModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::updateTableCanvasPos(const QString &tableId, const QPointF &pos) {
    for (auto &t : model_.tables) {
        if (t.tableId == tableId) {
            t.canvasPos = pos;
            break;
        }
    }
    updateCanvasEdgePaths();
}

void VisualQueryBuilderPane::rebuildCanvas() {
    edgeItems_.clear();
    cardItems_.clear();
    scene_->clear();

    for (const auto &node : model_.tables) {
        QSet<QString> selectedCols;
        for (const auto &sel : model_.columns) {
            if (sel.tableId == node.tableId)
                selectedCols.insert(sel.columnName.toCaseFolded());
        }
        auto *card = new TableCardItem(this, node, selectedCols);
        scene_->addItem(card);
        cardItems_.insert(node.tableId, card);
    }

    for (const auto &edge : model_.joins) {
        auto *leftCard = cardItems_.value(edge.leftTableId, nullptr);
        auto *rightCard = cardItems_.value(edge.rightTableId, nullptr);
        if (!leftCard || !rightCard)
            continue;
        auto *edgeItem = new JoinEdgeItem(edge, leftCard, rightCard);
        scene_->addItem(edgeItem);
        edgeItems_.push_back(edgeItem);
    }
}

void VisualQueryBuilderPane::updateCanvasEdgePaths() {
    for (auto *edge : edgeItems_)
        edge->updateGeometry();
}

void VisualQueryBuilderPane::refreshAllConfigModels() {
    outputColumnsModel_->refresh();
    joinsModel_->refresh();
    filtersModel_->refresh();
    ordersModel_->refresh();
}

void VisualQueryBuilderPane::refreshFieldPickers() {
    const auto populate = [&](quesail::ui::Select *combo) {
        combo->clear();
        for (const auto &t : model_.tables) {
            const QString tLabel = tableDisplayLabel(t);
            for (const auto &col : t.columns) {
                const QString label = tLabel + QLatin1Char('.') + col.name;
                combo->addItem(label, QStringList{t.tableId, col.name});
            }
        }
    };
    populate(joinLeftPicker_);
    populate(joinRightPicker_);
    populate(filterColumnPicker_);
    populate(orderColumnPicker_);
}

void VisualQueryBuilderPane::rebuildSqlPreview() {
    const auto dialect = currentDialect();
    sqlPreview_->setDatabaseKind(dialect);
    sqlPreview_->setSourceSql(quesail::buildVisualQuerySql(model_, dialect));
}

void VisualQueryBuilderPane::inferJoins() {
    const auto inferred = quesail::inferForeignKeyJoins(model_.tables);
    int added = 0;
    for (const auto &edge : inferred) {
        const bool exists = std::any_of(model_.joins.cbegin(), model_.joins.cend(), [&](const auto &cur) {
            const bool forward = cur.leftTableId == edge.leftTableId &&
                                 cur.leftColumn.compare(edge.leftColumn, Qt::CaseInsensitive) == 0 &&
                                 cur.rightTableId == edge.rightTableId &&
                                 cur.rightColumn.compare(edge.rightColumn, Qt::CaseInsensitive) == 0;
            const bool reverse = cur.leftTableId == edge.rightTableId &&
                                 cur.leftColumn.compare(edge.rightColumn, Qt::CaseInsensitive) == 0 &&
                                 cur.rightTableId == edge.leftTableId &&
                                 cur.rightColumn.compare(edge.leftColumn, Qt::CaseInsensitive) == 0;
            return forward || reverse;
        });
        if (!exists) {
            model_.joins.push_back(edge);
            ++added;
        }
    }
    rebuildCanvas();
    joinsModel_->refresh();
    rebuildSqlPreview();
    statusLabel_->setText(
        added > 0 ? quesail::trText(QStringLiteral("已自动推导 %1 条外键关联")).arg(added)
                  : QStringLiteral("未发现新的外键关联"));
}

void VisualQueryBuilderPane::clearCanvas() {
    model_.tables.clear();
    model_.joins.clear();
    model_.columns.clear();
    model_.filters.clear();
    model_.orders.clear();
    rebuildCanvas();
    refreshFieldPickers();
    refreshAllConfigModels();
    rebuildSqlPreview();
    updateActionStates();
    statusLabel_->setText(QStringLiteral("画布已清空"));
}

void VisualQueryBuilderPane::runInQueryPage() {
    if (model_.tables.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("无法运行"),
                                                QStringLiteral("请先向画布添加至少一张数据表。"));
        return;
    }
    const QString sql = quesail::buildVisualQuerySql(model_, currentDialect());
    if (openInQueryRequested) {
        openInQueryRequested(currentProfile_.id, effectiveProfile().database, currentSchema_, sql);
    } else {
        statusLabel_->setText(QStringLiteral("已生成可执行 SQL"));
    }
}

void VisualQueryBuilderPane::addJoinFromBar() {
    const QStringList leftData = joinLeftPicker_->currentData().toStringList();
    const QStringList rightData = joinRightPicker_->currentData().toStringList();
    if (leftData.size() != 2 || rightData.size() != 2)
        return;
    quesail::VisualJoinEdge edge;
    edge.leftTableId = leftData[0];
    edge.leftColumn = leftData[1];
    edge.rightTableId = rightData[0];
    edge.rightColumn = rightData[1];
    edge.joinKind = joinKindFromLabel(joinKindPicker_->currentText());
    model_.joins.push_back(std::move(edge));
    rebuildCanvas();
    joinsModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::removeSelectedJoin() {
    const auto idx = joinsView_->currentIndex();
    if (!idx.isValid() || idx.row() < 0 || idx.row() >= model_.joins.size())
        return;
    model_.joins.removeAt(idx.row());
    rebuildCanvas();
    joinsModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::addFilterFromBar() {
    const QStringList colData = filterColumnPicker_->currentData().toStringList();
    if (colData.size() != 2)
        return;
    quesail::VisualFilterClause clause;
    clause.tableId = colData[0];
    clause.columnName = colData[1];
    clause.op = filterOpPicker_->currentText().trimmed().toUpper();
    clause.valueSql = filterValueInput_->text().trimmed();
    clause.conjunctionOr = filterLogicPicker_->currentText().compare(QStringLiteral("OR"), Qt::CaseInsensitive) == 0;
    if (clause.op != QLatin1String("IS NULL") && clause.op != QLatin1String("IS NOT NULL") &&
        clause.valueSql.isEmpty()) {
        quesail::ui::MessageDialog::information(this, QStringLiteral("缺少过滤值"),
                                                QStringLiteral("请输入过滤条件的值表达式。"));
        return;
    }
    model_.filters.push_back(std::move(clause));
    filtersModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::removeSelectedFilter() {
    const auto idx = filtersView_->currentIndex();
    if (!idx.isValid() || idx.row() < 0 || idx.row() >= model_.filters.size())
        return;
    model_.filters.removeAt(idx.row());
    filtersModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::addOrderFromBar() {
    const QStringList colData = orderColumnPicker_->currentData().toStringList();
    if (colData.size() != 2)
        return;
    quesail::VisualOrderClause clause;
    clause.tableId = colData[0];
    clause.columnName = colData[1];
    clause.descending = orderDirPicker_->currentText().compare(QStringLiteral("DESC"), Qt::CaseInsensitive) == 0;
    model_.orders.push_back(std::move(clause));
    ordersModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::removeSelectedOrder() {
    const auto idx = ordersView_->currentIndex();
    if (!idx.isValid() || idx.row() < 0 || idx.row() >= model_.orders.size())
        return;
    model_.orders.removeAt(idx.row());
    ordersModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::moveSelectedOutputColumn(int delta) {
    const auto idx = outputColumnsView_->currentIndex();
    if (!idx.isValid())
        return;
    const int row = idx.row();
    const int target = row + delta;
    if (row < 0 || row >= model_.columns.size() || target < 0 || target >= model_.columns.size())
        return;
    model_.columns.swapItemsAt(row, target);
    outputColumnsModel_->refresh();
    outputColumnsView_->selectRow(target);
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::removeSelectedOutputColumn() {
    const auto idx = outputColumnsView_->currentIndex();
    if (!idx.isValid() || idx.row() < 0 || idx.row() >= model_.columns.size())
        return;
    model_.columns.removeAt(idx.row());
    rebuildCanvas();
    outputColumnsModel_->refresh();
    rebuildSqlPreview();
}

void VisualQueryBuilderPane::updateActionStates() {
    const bool disabled = externalBusy_ || loading_;
    const bool hasTables = !model_.tables.isEmpty();
    connectionSelect_->setEnabled(!disabled);
    if (databaseSelect_) databaseSelect_->setEnabled(!disabled);
    schemaSelect_->setEnabled(!disabled);
    addTableButton_->setEnabled(!disabled && tablePalette_->count() > 0);
    inferJoinsButton_->setEnabled(!disabled && model_.tables.size() >= 2);
    generateSqlButton_->setEnabled(!disabled);
    runInQueryButton_->setEnabled(!disabled && hasTables);
    clearCanvasButton_->setEnabled(!disabled && hasTables);
}

quesail::DatabaseKind VisualQueryBuilderPane::currentDialect() const {
    return currentProfile_.driver != quesail::DatabaseKind::Unknown
               ? currentProfile_.driver
               : quesail::DatabaseKind::PostgreSQL;
}

QJsonObject VisualQueryBuilderPane::sessionState() const {
    QJsonArray tablesJson;
    for (const auto &t : model_.tables) {
        tablesJson.append(QJsonObject{
            {QStringLiteral("tableId"), t.tableId},
            {QStringLiteral("schema"), t.schema},
            {QStringLiteral("tableName"), t.tableName},
            {QStringLiteral("alias"), t.alias},
            {QStringLiteral("x"), t.canvasPos.x()},
            {QStringLiteral("y"), t.canvasPos.y()}
        });
    }
    QJsonArray joinsJson;
    for (const auto &j : model_.joins) {
        joinsJson.append(QJsonObject{
            {QStringLiteral("leftTableId"), j.leftTableId},
            {QStringLiteral("leftColumn"), j.leftColumn},
            {QStringLiteral("rightTableId"), j.rightTableId},
            {QStringLiteral("rightColumn"), j.rightColumn},
            {QStringLiteral("joinKind"), joinKindLabel(j.joinKind)}
        });
    }
    QJsonArray columnsJson;
    for (const auto &c : model_.columns) {
        columnsJson.append(QJsonObject{
            {QStringLiteral("tableId"), c.tableId},
            {QStringLiteral("columnName"), c.columnName},
            {QStringLiteral("aggregate"), c.aggregate},
            {QStringLiteral("outputAlias"), c.outputAlias}
        });
    }
    QJsonArray filtersJson;
    for (const auto &f : model_.filters) {
        filtersJson.append(QJsonObject{
            {QStringLiteral("tableId"), f.tableId},
            {QStringLiteral("columnName"), f.columnName},
            {QStringLiteral("op"), f.op},
            {QStringLiteral("valueSql"), f.valueSql},
            {QStringLiteral("conjunctionOr"), f.conjunctionOr}
        });
    }
    QJsonArray ordersJson;
    for (const auto &o : model_.orders) {
        ordersJson.append(QJsonObject{
            {QStringLiteral("tableId"), o.tableId},
            {QStringLiteral("columnName"), o.columnName},
            {QStringLiteral("descending"), o.descending}
        });
    }

    // Never persist passwords or connection secrets in session state.
    return QJsonObject{
        {QStringLiteral("profileId"), currentProfile_.id}, {QStringLiteral("database"), currentDatabase_},
        {QStringLiteral("schema"), currentSchema_}, {QStringLiteral("distinct"), model_.distinct},
        {QStringLiteral("limit"), model_.limit}, {QStringLiteral("tables"), tablesJson},
        {QStringLiteral("joins"), joinsJson}, {QStringLiteral("columns"), columnsJson},
        {QStringLiteral("filters"), filtersJson}, {QStringLiteral("orders"), ordersJson}
    };
}
