#include "lineage_plan_pane.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/ui_theme.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quick_action_icons.hpp"
#include <QAbstractTableModel>
#include <QCoreApplication>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMetaObject>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QRunnable>
#include <QSet>
#include <QSplitter>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>
#include <QThreadPool>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace {

constexpr int kMaxLoadedFileBytes = 4 * 1024 * 1024;

QPointF mousePos(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position();
#else
    return event->localPos();
#endif
}

QPointF wheelPos(const QWheelEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position();
#else
    return event->posF();
#endif
}

QString nodeKindLabel(quesail::LineageNodeKind kind) {
    switch (kind) {
    case quesail::LineageNodeKind::SourceTable: return QStringLiteral("源表");
    case quesail::LineageNodeKind::Cte: return QStringLiteral("CTE");
    case quesail::LineageNodeKind::Subquery: return QStringLiteral("子查询");
    case quesail::LineageNodeKind::Output: return QStringLiteral("输出");
    case quesail::LineageNodeKind::TargetTable: return QStringLiteral("目标表");
    case quesail::LineageNodeKind::Unknown: return QStringLiteral("未知");
    }
    return QStringLiteral("节点");
}

QColor nodeKindColor(quesail::LineageNodeKind kind) {
    switch (kind) {
    case quesail::LineageNodeKind::SourceTable: return QColor(QStringLiteral("#2b6cb0"));
    case quesail::LineageNodeKind::Cte: return QColor(QStringLiteral("#2c7a7b"));
    case quesail::LineageNodeKind::Subquery: return QColor(QStringLiteral("#4c51bf"));
    case quesail::LineageNodeKind::Output: return QColor(QStringLiteral("#2f855a"));
    case quesail::LineageNodeKind::TargetTable: return QColor(QStringLiteral("#276749"));
    case quesail::LineageNodeKind::Unknown: return QColor(QStringLiteral("#b7791f"));
    }
    return QColor(QStringLiteral("#4a5568"));
}

QString planStatusLabel(quesail::PlanDiffStatus status) {
    switch (status) {
    case quesail::PlanDiffStatus::Improved: return QStringLiteral("改善");
    case quesail::PlanDiffStatus::Regressed: return QStringLiteral("退化");
    case quesail::PlanDiffStatus::Added: return QStringLiteral("新增");
    case quesail::PlanDiffStatus::Removed: return QStringLiteral("移除");
    case quesail::PlanDiffStatus::Unchanged: return QStringLiteral("不变");
    }
    return QStringLiteral("不变");
}

QString formatOptionalDouble(const std::optional<double> &value) {
    return value ? QString::number(*value, 'g', 8) : QStringLiteral("—");
}

QString defaultLineageSampleSql() {
    return QStringLiteral(
        "WITH user_totals AS (\n"
        "    SELECT u.id AS user_id, u.name AS user_name, SUM(o.amount) AS total_amount\n"
        "    FROM users u\n"
        "    JOIN orders o ON o.user_id = u.id\n"
        "    GROUP BY u.id, u.name\n"
        ")\n"
        "SELECT ut.user_id,\n"
        "       ut.user_name AS customer,\n"
        "       ut.total_amount * 2 AS doubled_amount,\n"
        "       COUNT(*) AS row_cnt\n"
        "FROM user_totals ut;");
}

QString defaultBeforePlanSampleJson() {
    return QStringLiteral(
        "{\n"
        "  \"version\": 1,\n"
        "  \"driver\": \"postgresql\",\n"
        "  \"format\": \"postgresql-json\",\n"
        "  \"complete\": true,\n"
        "  \"roots\": [0],\n"
        "  \"nodes\": [\n"
        "    {\"id\": 0, \"operation\": \"Hash Join\", \"object\": \"\", \"index\": \"\", \"alias\": \"\", \"estimatedRows\": 1000, \"totalCost\": 450.5, \"children\": [1, 2]},\n"
        "    {\"id\": 1, \"operation\": \"Seq Scan\", \"object\": \"public.orders\", \"index\": \"\", \"alias\": \"o\", \"estimatedRows\": 50000, \"totalCost\": 320.0, \"children\": []},\n"
        "    {\"id\": 2, \"operation\": \"Sort\", \"object\": \"\", \"index\": \"\", \"alias\": \"\", \"estimatedRows\": 1000, \"totalCost\": 95.0, \"children\": []}\n"
        "  ]\n"
        "}");
}

QString defaultAfterPlanSampleJson() {
    return QStringLiteral(
        "{\n"
        "  \"version\": 1,\n"
        "  \"driver\": \"postgresql\",\n"
        "  \"format\": \"postgresql-json\",\n"
        "  \"complete\": true,\n"
        "  \"roots\": [0],\n"
        "  \"nodes\": [\n"
        "    {\"id\": 0, \"operation\": \"Hash Join\", \"object\": \"\", \"index\": \"\", \"alias\": \"\", \"estimatedRows\": 400, \"totalCost\": 120.2, \"children\": [1, 2]},\n"
        "    {\"id\": 1, \"operation\": \"Index Scan\", \"object\": \"public.orders\", \"index\": \"idx_orders_user_id\", \"alias\": \"o\", \"estimatedRows\": 400, \"totalCost\": 24.5, \"children\": []},\n"
        "    {\"id\": 2, \"operation\": \"Limit\", \"object\": \"\", \"index\": \"\", \"alias\": \"\", \"estimatedRows\": 100, \"totalCost\": 18.0, \"children\": []}\n"
        "  ]\n"
        "}");
}

} // namespace

// ---------------------------------------------------------------------------
// Custom Layered QPainter Canvas for Column Lineage
// ---------------------------------------------------------------------------

class LineageGraphCanvas final : public QWidget {
public:
    explicit LineageGraphCanvas(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("columnLineageCanvas"));
        setMinimumSize(340, 220);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setAutoFillBackground(false);
    }

    void setGraph(const quesail::ColumnLineageGraph &graph) {
        nodes_.clear();
        edges_.clear();
        indexById_.clear();
        selectedNode_ = -1;
        highlightedNodes_.clear();
        highlightedEdges_.clear();

        nodes_.reserve(graph.nodes.size());
        for (int i = 0; i < graph.nodes.size(); ++i) {
            VisualNode vn;
            vn.data = graph.nodes[i];
            indexById_.insert(vn.data.id, i);
            nodes_.append(std::move(vn));
        }
        edges_ = graph.edges;
        rebuildLayout();
        fitted_ = false;
        fit();
    }

    void clear() {
        nodes_.clear();
        edges_.clear();
        indexById_.clear();
        selectedNode_ = -1;
        highlightedNodes_.clear();
        highlightedEdges_.clear();
        fitted_ = false;
        update();
    }

    void fit() {
        if (nodes_.isEmpty()) {
            origin_ = QPointF(width() / 2.0, height() / 2.0);
            scale_ = 1.0;
            fitted_ = true;
            update();
            return;
        }
        const QRectF bounds = contentRect();
        const double availW = std::max(80, width() - 28);
        const double availH = std::max(80, height() - 28);
        scale_ = std::min({availW / std::max(1.0, bounds.width()),
                           availH / std::max(1.0, bounds.height()), 1.25});
        scale_ = std::clamp(scale_, 0.15, 1.25);
        origin_ = QPointF(width() / 2.0, height() / 2.0) - bounds.center() * scale_;
        fitted_ = true;
        update();
    }

    std::function<void(const QString &nodeId)> nodeSelected;

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        painter.fillRect(rect(), QColor(palette.bgCanvas));

        if (nodes_.isEmpty()) {
            painter.setPen(QColor(palette.textMuted));
            painter.setFont(quesail::ui::adjustedFont(painter.font(), 1.0));
            painter.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap,
                             QStringLiteral("在上方输入 SQL 后点击“分析血缘”，展示字段级数据流向图。"));
            return;
        }

        painter.save();
        painter.translate(origin_);
        painter.scale(scale_, scale_);

        const bool hasSelection = selectedNode_ >= 0 && selectedNode_ < nodes_.size();

        // Draw edges first so cards sit cleanly on top of endpoints
        for (int ei = 0; ei < edges_.size(); ++ei) {
            const auto &edge = edges_[ei];
            const int fromIdx = indexById_.value(edge.fromNodeId, -1);
            const int toIdx = indexById_.value(edge.toNodeId, -1);
            if (fromIdx < 0 || toIdx < 0)
                continue;

            const bool highlighted = !hasSelection || highlightedEdges_.contains(ei);
            const QRectF &fromRect = nodes_[fromIdx].rect;
            const QRectF &toRect = nodes_[toIdx].rect;

            const QPointF start(fromRect.right(), fromRect.center().y());
            const QPointF end(toRect.left(), toRect.center().y());
            const qreal dx = std::max<qreal>(44.0, std::abs(end.x() - start.x()) * 0.45);

            QPainterPath path(start);
            path.cubicTo(start + QPointF(dx, 0), end - QPointF(dx, 0), end);

            QColor lineColor = highlighted
                ? (hasSelection ? QColor(palette.accent) : QColor(QStringLiteral("#7b93ab")))
                : QColor(palette.border);
            if (hasSelection && !highlighted)
                lineColor.setAlphaF(0.3);

            painter.setPen(QPen(lineColor, (hasSelection && highlighted) ? 2.2 : 1.35));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(path);

            // Arrowhead
            const qreal angle = std::atan2(end.y() - (end - QPointF(dx, 0)).y(),
                                           end.x() - (end - QPointF(dx, 0)).x());
            const qreal arrowSize = (hasSelection && highlighted) ? 8.0 : 6.5;
            QPolygonF arrow;
            arrow << end
                  << end - QPointF(std::cos(angle - 0.36) * arrowSize, std::sin(angle - 0.36) * arrowSize)
                  << end - QPointF(std::cos(angle + 0.36) * arrowSize, std::sin(angle + 0.36) * arrowSize);
            painter.setBrush(lineColor);
            painter.setPen(Qt::NoPen);
            painter.drawPolygon(arrow);

            // Transform label pill at midpoint when legible
            if (scale_ >= 0.5 && !edge.transform.isEmpty() && (!hasSelection || highlighted)) {
                const QPointF mid = path.pointAtPercent(0.5);
                auto labelFont = painter.font();
                labelFont.setPointSizeF(8.0);
                painter.setFont(labelFont);
                const QFontMetrics fm(labelFont);
                const QString text = fm.elidedText(edge.transform, Qt::ElideRight, 96);
                const QRectF pillRect(mid.x() - fm.horizontalAdvance(text) / 2.0 - 6.0,
                                      mid.y() - 9.0,
                                      fm.horizontalAdvance(text) + 12.0,
                                      18.0);
                painter.setBrush(QColor(palette.bgSurface));
                painter.setPen(QPen(lineColor, 1.0));
                painter.drawRoundedRect(pillRect, 6.0, 6.0);
                painter.setPen(QColor(palette.textSecondary));
                painter.drawText(pillRect, Qt::AlignCenter, text);
            }
        }

        // Draw node cards
        for (int i = 0; i < nodes_.size(); ++i) {
            const auto &vn = nodes_[i];
            const bool isSelected = (i == selectedNode_);
            const bool isConnected = !hasSelection || highlightedNodes_.contains(i);

            painter.save();
            if (hasSelection && !isConnected)
                painter.setOpacity(0.32);

            const QColor accentColor = nodeKindColor(vn.data.kind);
            const QColor borderColor = isSelected
                ? QColor(palette.borderFocus)
                : (hasSelection && isConnected ? accentColor : QColor(palette.border));

            // Card background
            painter.setPen(QPen(borderColor, isSelected ? 2.4 : 1.1));
            painter.setBrush(QColor(palette.bgSurface));
            painter.drawRoundedRect(vn.rect, 8.0, 8.0);

            // Colored top header strip
            const QRectF headerRect(vn.rect.left(), vn.rect.top(), vn.rect.width(), 22.0);
            QPainterPath headerPath;
            headerPath.addRoundedRect(headerRect, 8.0, 8.0);
            QPainterPath bottomSquare;
            bottomSquare.addRect(QRectF(headerRect.left(), headerRect.bottom() - 8.0, headerRect.width(), 8.0));
            painter.setPen(Qt::NoPen);
            painter.setBrush(accentColor);
            painter.drawPath(headerPath.united(bottomSquare));

            // Header text: kind · tableOrScope
            auto headerFont = painter.font();
            headerFont.setPointSizeF(8.5);
            headerFont.setBold(true);
            painter.setFont(headerFont);
            painter.setPen(Qt::white);
            const QString scopeText = nodeKindLabel(vn.data.kind) + QStringLiteral(" · ") + vn.data.tableOrScope;
            painter.drawText(headerRect.adjusted(8, 0, -8, 0), Qt::AlignLeft | Qt::AlignVCenter,
                             QFontMetrics(headerFont).elidedText(scopeText, Qt::ElideMiddle, int(vn.rect.width() - 16)));

            // Column name body
            auto colFont = painter.font();
            colFont.setPointSizeF(10.5);
            colFont.setBold(true);
            painter.setFont(colFont);
            painter.setPen(QColor(palette.textPrimary));
            const QRectF bodyRect(vn.rect.left() + 8.0, headerRect.bottom() + 2.0,
                                  vn.rect.width() - 16.0, vn.rect.height() - 24.0);
            painter.drawText(bodyRect, Qt::AlignLeft | Qt::AlignVCenter,
                             QFontMetrics(colFont).elidedText(vn.data.columnName, Qt::ElideRight, int(bodyRect.width())));

            painter.restore();
        }

        painter.restore();
    }

    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        if (fitted_)
            fit();
    }

    void wheelEvent(QWheelEvent *event) override {
        if (nodes_.isEmpty()) return;
        if (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd) { event->accept(); return; }
        qreal delta = event->angleDelta().y();
        if (delta == 0.0 && std::abs(event->pixelDelta().y()) >= std::abs(event->pixelDelta().x())) delta = event->pixelDelta().y() * 2.0;
        if (delta == 0.0) { event->accept(); return; }
        const QPointF cursor = wheelPos(event), before = toWorld(cursor);
        scale_ = std::clamp(scale_ * std::pow(1.0018, std::clamp(delta, -240.0, 240.0)), 0.12, 4.0);
        origin_ = cursor - before * scale_;
        fitted_ = false;
        update(); event->accept();
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            pressPos_ = lastPos_ = mousePos(event);
            panning_ = true;
            dragged_ = false;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        if (panning_ && (event->buttons() & Qt::LeftButton)) {
            const QPointF pos = mousePos(event);
            if (QLineF(pressPos_, pos).length() > 3.0)
                dragged_ = true;
            origin_ += pos - lastPos_;
            lastPos_ = pos;
            fitted_ = false;
            update();
        }
        QWidget::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && panning_) {
            panning_ = false;
            if (!dragged_) {
                const int hitIdx = hitTest(mousePos(event));
                selectNode(hitIdx);
            }
        }
        QWidget::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (hitTest(mousePos(event)) < 0) {
            selectNode(-1);
            fit();
        }
        QWidget::mouseDoubleClickEvent(event);
    }

private:
    struct VisualNode {
        quesail::ColumnLineageNode data;
        QRectF rect;
    };

    QVector<VisualNode> nodes_;
    QVector<quesail::ColumnLineageEdge> edges_;
    QHash<QString, int> indexById_;
    QSet<int> highlightedNodes_;
    QSet<int> highlightedEdges_;
    int selectedNode_ = -1;

    QPointF origin_;
    QPointF pressPos_;
    QPointF lastPos_;
    qreal scale_ = 1.0;
    bool panning_ = false;
    bool dragged_ = false;
    bool fitted_ = false;

    QPointF toWorld(const QPointF &p) const { return (p - origin_) / scale_; }

    int hitTest(const QPointF &p) const {
        const QPointF w = toWorld(p);
        for (int i = nodes_.size() - 1; i >= 0; --i) {
            if (nodes_[i].rect.contains(w))
                return i;
        }
        return -1;
    }

    void selectNode(int idx) {
        selectedNode_ = idx;
        highlightedNodes_.clear();
        highlightedEdges_.clear();

        if (idx >= 0 && idx < nodes_.size()) {
            const int n = nodes_.size();
            QVector<QVector<QPair<int, int>>> forward(n), backward(n);
            for (int ei = 0; ei < edges_.size(); ++ei) {
                const int u = indexById_.value(edges_[ei].fromNodeId, -1);
                const int v = indexById_.value(edges_[ei].toNodeId, -1);
                if (u < 0 || v < 0)
                    continue;
                forward[u].append({v, ei});
                backward[v].append({u, ei});
            }

            highlightedNodes_.insert(idx);

            // BFS upstream
            QVector<int> upQueue{idx};
            QSet<int> upVisited{idx};
            for (int h = 0; h < upQueue.size(); ++h) {
                const int cur = upQueue[h];
                for (const auto &pr : backward[cur]) {
                    highlightedEdges_.insert(pr.second);
                    highlightedNodes_.insert(pr.first);
                    if (!upVisited.contains(pr.first)) {
                        upVisited.insert(pr.first);
                        upQueue.append(pr.first);
                    }
                }
            }

            // BFS downstream
            QVector<int> downQueue{idx};
            QSet<int> downVisited{idx};
            for (int h = 0; h < downQueue.size(); ++h) {
                const int cur = downQueue[h];
                for (const auto &pr : forward[cur]) {
                    highlightedEdges_.insert(pr.second);
                    highlightedNodes_.insert(pr.first);
                    if (!downVisited.contains(pr.first)) {
                        downVisited.insert(pr.first);
                        downQueue.append(pr.first);
                    }
                }
            }

            if (nodeSelected)
                nodeSelected(nodes_[idx].data.id);
        } else {
            if (nodeSelected)
                nodeSelected({});
        }
        update();
    }

    void rebuildLayout() {
        if (nodes_.isEmpty())
            return;

        QHash<int, QVector<int>> byLayer;
        for (int i = 0; i < nodes_.size(); ++i)
            byLayer[nodes_[i].data.layer].append(i);

        QList<int> layers = byLayer.keys();
        std::sort(layers.begin(), layers.end());

        constexpr qreal kCardW = 212.0;
        constexpr qreal kCardH = 56.0;
        constexpr qreal kLayerStep = 310.0;
        constexpr qreal kRowStep = 72.0;

        qreal maxLayerHeight = 0.0;
        QHash<int, qreal> layerHeights;

        for (int layerIdx = 0; layerIdx < layers.size(); ++layerIdx) {
            const int layer = layers[layerIdx];
            auto &members = byLayer[layer];
            std::sort(members.begin(), members.end(), [&](int a, int b) {
                const int scopeCmp = QString::localeAwareCompare(nodes_[a].data.tableOrScope,
                                                                 nodes_[b].data.tableOrScope);
                if (scopeCmp != 0)
                    return scopeCmp < 0;
                return QString::localeAwareCompare(nodes_[a].data.columnName,
                                                   nodes_[b].data.columnName) < 0;
            });

            qreal y = 0.0;
            QString prevScope;
            for (int r = 0; r < members.size(); ++r) {
                auto &vn = nodes_[members[r]];
                if (r > 0 && vn.data.tableOrScope != prevScope)
                    y += 14.0;
                vn.rect = QRectF(layerIdx * kLayerStep, y, kCardW, kCardH);
                prevScope = vn.data.tableOrScope;
                y += kRowStep;
            }
            const qreal h = members.isEmpty() ? 0.0 : (y - (kRowStep - kCardH));
            layerHeights.insert(layer, h);
            maxLayerHeight = std::max(maxLayerHeight, h);
        }

        // Vertically center each layer relative to tallest layer
        for (const int layer : layers) {
            const qreal offset = (maxLayerHeight - layerHeights.value(layer)) * 0.5;
            for (const int idx : byLayer[layer])
                nodes_[idx].rect.translate(0.0, offset);
        }
    }

    QRectF contentRect() const {
        if (nodes_.isEmpty())
            return {};
        QRectF bounds = nodes_.front().rect;
        for (const auto &vn : nodes_)
            bounds = bounds.united(vn.rect);
        return bounds.adjusted(-28, -28, 28, 28);
    }
};

// ---------------------------------------------------------------------------
// Edge Table Model (QAbstractTableModel)
// ---------------------------------------------------------------------------

class LineageEdgeTableModel final : public QAbstractTableModel {
public:
    explicit LineageEdgeTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setGraph(const quesail::ColumnLineageGraph &graph) {
        beginResetModel();
        edges_ = graph.edges;
        nodesById_.clear();
        for (const auto &n : graph.nodes)
            nodesById_.insert(n.id, n);
        endResetModel();
    }

    void clear() {
        beginResetModel();
        edges_.clear();
        nodesById_.clear();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : edges_.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Horizontal) {
            static const QStringList headers = {
                QStringLiteral("源作用域"),
                QStringLiteral("源字段"),
                QStringLiteral("转换关系"),
                QStringLiteral("目标作用域"),
                QStringLiteral("目标字段")
            };
            return (section >= 0 && section < headers.size()) ? QVariant(quesail::trText(headers[section])) : QVariant{};
        }
        return section + 1;
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= edges_.size())
            return {};
        const auto &e = edges_[index.row()];
        const auto fromNode = nodesById_.value(e.fromNodeId);
        const auto toNode = nodesById_.value(e.toNodeId);

        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return fromNode.tableOrScope;
            case 1: return fromNode.columnName;
            case 2: return e.transform;
            case 3: return toNode.tableOrScope;
            case 4: return toNode.columnName;
            }
        }
        if (role == Qt::ForegroundRole && index.column() == 2) {
            const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return QColor(palette.accent);
        }
        return {};
    }

private:
    QVector<quesail::ColumnLineageEdge> edges_;
    QHash<QString, quesail::ColumnLineageNode> nodesById_;
};

// ---------------------------------------------------------------------------
// Plan Diff Table Model (QAbstractTableModel)
// ---------------------------------------------------------------------------

class PlanDiffTableModel final : public QAbstractTableModel {
public:
    explicit PlanDiffTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setDiff(const quesail::PlanDiffResult &diff) {
        beginResetModel();
        rows_ = diff.diffs;
        endResetModel();
    }

    void clear() {
        beginResetModel();
        rows_.clear();
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : rows_.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : 10;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole)
            return {};
        if (orientation == Qt::Horizontal) {
            static const QStringList headers = {
                QStringLiteral("#"),
                QStringLiteral("状态"),
                QStringLiteral("算子"),
                QStringLiteral("对象 / 索引"),
                QStringLiteral("Before Cost"),
                QStringLiteral("After Cost"),
                QStringLiteral("Cost 变化"),
                QStringLiteral("Before Rows"),
                QStringLiteral("After Rows"),
                QStringLiteral("变化说明")
            };
            return (section >= 0 && section < headers.size())
                ? QVariant(section == 0 || section == 4 || section == 5 || section == 7 || section == 8
                               ? headers[section]
                               : quesail::trText(headers[section]))
                : QVariant{};
        }
        return section + 1;
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const auto &d = rows_[index.row()];
        const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        const bool dark = quesail::ui::currentThemeMode() == quesail::ui::ThemeMode::Dark;

        if (role == Qt::TextAlignmentRole &&
            (index.column() == 0 || (index.column() >= 4 && index.column() <= 8))) {
            return int(Qt::AlignRight | Qt::AlignVCenter);
        }

        if (role == Qt::BackgroundRole) {
            switch (d.status) {
            case quesail::PlanDiffStatus::Improved:
                return QColor(dark ? QStringLiteral("#123124") : QStringLiteral("#ecfdf3"));
            case quesail::PlanDiffStatus::Regressed:
                return QColor(dark ? QStringLiteral("#3b181c") : QStringLiteral("#fef2f2"));
            case quesail::PlanDiffStatus::Added:
                return QColor(dark ? QStringLiteral("#172b45") : QStringLiteral("#eff6ff"));
            case quesail::PlanDiffStatus::Removed:
                return QColor(dark ? QStringLiteral("#332515") : QStringLiteral("#fffbeb"));
            case quesail::PlanDiffStatus::Unchanged:
                break;
            }
            return {};
        }

        if (role == Qt::ForegroundRole && index.column() == 1) {
            switch (d.status) {
            case quesail::PlanDiffStatus::Improved: return QColor(palette.badgeDevFg);
            case quesail::PlanDiffStatus::Regressed: return QColor(palette.badgeProdFg);
            case quesail::PlanDiffStatus::Added: return QColor(palette.accent);
            case quesail::PlanDiffStatus::Removed: return QColor(palette.badgeTestFg);
            case quesail::PlanDiffStatus::Unchanged: return QColor(palette.textMuted);
            }
        }

        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return d.index + 1;
            case 1: return planStatusLabel(d.status);
            case 2: return QString(std::min(d.depth, 16) * 2, QLatin1Char(' ')) + d.operation;
            case 3: return d.objectName;
            case 4: return formatOptionalDouble(d.beforeCost);
            case 5: return formatOptionalDouble(d.afterCost);
            case 6: {
                if (!d.costDeltaPct)
                    return QStringLiteral("—");
                return QStringLiteral("%1%2%")
                    .arg(*d.costDeltaPct >= 0.0 ? QStringLiteral("+") : QString(),
                         QString::number(*d.costDeltaPct, 'f', 1));
            }
            case 7: return formatOptionalDouble(d.beforeRows);
            case 8: return formatOptionalDouble(d.afterRows);
            case 9: return d.detail;
            }
        }
        return {};
    }

private:
    QVector<quesail::PlanNodeDiff> rows_;
};

// ---------------------------------------------------------------------------
// LineagePlanPane
// ---------------------------------------------------------------------------

LineagePlanPane::LineagePlanPane(QWidget *parent) : WorkspacePane(parent) {
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("lineagePlanPane"));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("lineagePlanTabs"));
    tabs_->addTab(buildLineageTab(), QStringLiteral("字段血缘"));
    tabs_->addTab(buildPlanDiffTab(), QStringLiteral("执行计划对比"));
    rootLayout->addWidget(tabs_, 1);

    // Populate initial sample SQL & plans so the workspace is immediately interactive
    sqlInput_->setPlainText(defaultLineageSampleSql());
    beforeJsonEdit_->setPlainText(defaultBeforePlanSampleJson());
    afterJsonEdit_->setPlainText(defaultAfterPlanSampleJson());
    runLineageAnalysis();
    runPlanDiff();
    updateOptimizationControls();
}

LineagePlanPane::~LineagePlanPane() {
    if (localOptCancel_)
        localOptCancel_->store(true);
    if (aiCompletion_)
        aiCompletion_->cancel();
    if (planService_)
        planService_->cancel();
}

QJsonObject LineagePlanPane::sessionState() const {
    return {};
}

QWidget *LineagePlanPane::buildLineageTab() {
    using Icon = quesail::ui::QuickActionIcon;
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Toolbar
    auto *toolbar = new QWidget(page);
    toolbar->setObjectName(QStringLiteral("queryToolbar"));
    auto *barLayout = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(barLayout, 4, 4, 8);
    barLayout->setSpacing(6);

    auto *dialectLabel = new QLabel(QStringLiteral("方言"), toolbar);
    barLayout->addWidget(dialectLabel);

    dialectSelect_ = new quesail::ui::Select(toolbar);
    dialectSelect_->setObjectName(QStringLiteral("lineageDialectSelect"));
    static const quesail::DatabaseKind dialects[] = {
        quesail::DatabaseKind::PostgreSQL,
        quesail::DatabaseKind::MySQL,
        quesail::DatabaseKind::SQLite,
        quesail::DatabaseKind::Oracle,
        quesail::DatabaseKind::SQLServer,
        quesail::DatabaseKind::MariaDB,
        quesail::DatabaseKind::TiDB,
        quesail::DatabaseKind::DuckDb,
        quesail::DatabaseKind::ClickHouse,
        quesail::DatabaseKind::Dameng,
        quesail::DatabaseKind::OceanBase
    };
    for (const auto dk : dialects) {
        dialectSelect_->addItem(quesail::ui::connectionListIcon(dk),
                                quesail::databaseKindName(dk),
                                QVariant::fromValue(dk));
    }
    barLayout->addWidget(dialectSelect_);

    analyzeBtn_ = new quesail::ui::Button(QStringLiteral("分析血缘"),
                                          QStringLiteral("analyzeLineageBtn"),
                                          Icon::Run,
                                          toolbar);
    analyzeBtn_->setProperty("primary", true);
    barLayout->addWidget(analyzeBtn_);

    fitGraphBtn_ = new quesail::ui::Button(QStringLiteral("适应画布"),
                                           QStringLiteral("fitLineageGraphBtn"),
                                           Icon::Focus,
                                           toolbar);
    barLayout->addWidget(fitGraphBtn_);

    sampleSqlBtn_ = new quesail::ui::Button(QStringLiteral("示例 SQL"),
                                            QStringLiteral("sampleLineageSqlBtn"),
                                            Icon::Query,
                                            toolbar);
    barLayout->addWidget(sampleSqlBtn_);

    clearLineageBtn_ = new quesail::ui::Button(QStringLiteral("清空"),
                                               QStringLiteral("clearLineageBtn"),
                                               Icon::Erase,
                                               toolbar);
    barLayout->addWidget(clearLineageBtn_);

    barLayout->addStretch(1);

    lineageSummaryLabel_ = new QLabel(toolbar);
    lineageSummaryLabel_->setObjectName(QStringLiteral("muted"));
    lineageSummaryLabel_->setTextFormat(Qt::PlainText);
    barLayout->addWidget(lineageSummaryLabel_);

    layout->addWidget(toolbar);

    lineageWarningLabel_ = new QLabel(page);
    lineageWarningLabel_->setObjectName(QStringLiteral("lineageWarningBanner"));
    lineageWarningLabel_->setTextFormat(Qt::PlainText);
    lineageWarningLabel_->setWordWrap(true);
    const auto palette = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    lineageWarningLabel_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-bottom:1px solid %3; padding:6px 10px; }")
            .arg(palette.badgeTestBg, palette.badgeTestFg, palette.border));
    lineageWarningLabel_->hide();
    layout->addWidget(lineageWarningLabel_);

    auto *mainSplit = new QSplitter(Qt::Vertical, page);

    // SQL Editor Card
    auto *sqlPanel = new QFrame(mainSplit);
    quesail::ui::styleCardPanel(sqlPanel);
    auto *sqlLayout = new QVBoxLayout(sqlPanel);
    sqlLayout->setContentsMargins(8, 6, 8, 8);
    sqlLayout->setSpacing(4);
    auto *sqlHeader = new QLabel(QStringLiteral("SQL 查询 / 视图 / INSERT-SELECT 脚本"), sqlPanel);
    sqlHeader->setObjectName(QStringLiteral("sectionTitle"));
    sqlLayout->addWidget(sqlHeader);

    sqlInput_ = new QPlainTextEdit(sqlPanel);
    sqlInput_->setObjectName(QStringLiteral("lineageSqlInput"));
    sqlInput_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlInput_->setTabStopDistance(28.0);
    sqlInput_->setPlaceholderText(QStringLiteral("输入 SELECT / WITH CTE / CREATE VIEW / INSERT INTO ... SELECT 语句"));
    sqlLayout->addWidget(sqlInput_, 1);
    mainSplit->addWidget(sqlPanel);

    // Bottom: Graph Canvas + Edge Table
    auto *bottomSplit = new QSplitter(Qt::Horizontal, mainSplit);

    graphCanvas_ = new LineageGraphCanvas(bottomSplit);
    bottomSplit->addWidget(graphCanvas_);

    auto *edgePanel = new QFrame(bottomSplit);
    quesail::ui::styleCardPanel(edgePanel);
    auto *edgeLayout = new QVBoxLayout(edgePanel);
    edgeLayout->setContentsMargins(8, 6, 8, 8);
    edgeLayout->setSpacing(4);
    auto *edgeTitle = new QLabel(QStringLiteral("字段映射明细"), edgePanel);
    edgeTitle->setObjectName(QStringLiteral("sectionTitle"));
    edgeLayout->addWidget(edgeTitle);

    edgeModel_ = new LineageEdgeTableModel(edgePanel);
    edgeTable_ = new QTableView(edgePanel);
    edgeTable_->setObjectName(QStringLiteral("lineageEdgeTable"));
    edgeTable_->setModel(edgeModel_);
    edgeTable_->setAlternatingRowColors(true);
    edgeTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    edgeTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    edgeTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    edgeTable_->verticalHeader()->setVisible(false);
    edgeTable_->horizontalHeader()->setStretchLastSection(true);
    edgeLayout->addWidget(edgeTable_, 1);
    bottomSplit->addWidget(edgePanel);
    bottomSplit->setStretchFactor(0, 3);
    bottomSplit->setStretchFactor(1, 2);

    mainSplit->addWidget(bottomSplit);
    mainSplit->setStretchFactor(0, 2);
    mainSplit->setStretchFactor(1, 5);
    layout->addWidget(mainSplit, 1);

    connect(analyzeBtn_, &QToolButton::clicked, this, &LineagePlanPane::runLineageAnalysis);
    connect(fitGraphBtn_, &QToolButton::clicked, graphCanvas_, &LineageGraphCanvas::fit);
    connect(sampleSqlBtn_, &QToolButton::clicked, this, [this] {
        sqlInput_->setPlainText(defaultLineageSampleSql());
        runLineageAnalysis();
    });
    connect(clearLineageBtn_, &QToolButton::clicked, this, &LineagePlanPane::clearLineage);
    graphCanvas_->nodeSelected = [this](const QString &nodeId) {
        if (nodeId.isEmpty()) {
            edgeTable_->clearSelection();
        }
    };

    return page;
}

QWidget *LineagePlanPane::buildPlanDiffTab() {
    using Icon = quesail::ui::QuickActionIcon;
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Toolbar
    auto *toolbar = new QWidget(page);
    toolbar->setObjectName(QStringLiteral("queryToolbar"));
    auto *barLayout = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(barLayout, 4, 4, 8);
    barLayout->setSpacing(6);

    comparePlanBtn_ = new quesail::ui::Button(QStringLiteral("对比执行计划"),
                                              QStringLiteral("comparePlanBtn"),
                                              Icon::Compare,
                                              toolbar);
    comparePlanBtn_->setProperty("primary", true);
    barLayout->addWidget(comparePlanBtn_);

    samplePlanBtn_ = new quesail::ui::Button(QStringLiteral("示例计划"),
                                             QStringLiteral("samplePlanDiffBtn"),
                                             Icon::Document,
                                             toolbar);
    barLayout->addWidget(samplePlanBtn_);

    barLayout->addSpacing(8);

    improvedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("改善 0"), QStringLiteral("success"), toolbar);
    regressedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("退化 0"), QStringLiteral("danger"), toolbar);
    addedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("新增 0"), QStringLiteral("staging"), toolbar);
    removedBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("移除 0"), QStringLiteral("warning"), toolbar);
    barLayout->addWidget(improvedBadge_);
    barLayout->addWidget(regressedBadge_);
    barLayout->addWidget(addedBadge_);
    barLayout->addWidget(removedBadge_);

    barLayout->addStretch(1);

    diffSummaryLabel_ = new QLabel(toolbar);
    diffSummaryLabel_->setObjectName(QStringLiteral("muted"));
    diffSummaryLabel_->setTextFormat(Qt::PlainText);
    barLayout->addWidget(diffSummaryLabel_);

    layout->addWidget(toolbar);

    // Monitor -> Plan -> AI Optimize Closed Loop Card
    auto *loopCard = new QFrame(page);
    loopCard->setObjectName(QStringLiteral("planOptimizeLoopCard"));
    quesail::ui::styleCardPanel(loopCard);
    auto *loopLayout = new QVBoxLayout(loopCard);
    loopLayout->setContentsMargins(10, 8, 10, 8);
    loopLayout->setSpacing(6);

    auto *loopBar = new QHBoxLayout;
    loopBar->setContentsMargins(0, 0, 0, 0);
    loopBar->setSpacing(6);

    auto *loopTitle = new QLabel(quesail::trText(QStringLiteral("监控 -> 执行计划 -> AI 优化闭环")), loopCard);
    loopTitle->setObjectName(QStringLiteral("sectionTitle"));
    loopBar->addWidget(loopTitle);

    targetConnLabel_ = new QLabel(quesail::trText(QStringLiteral("未绑定实时连接（可粘贴计划 JSON 或离线优化）")), loopCard);
    targetConnLabel_->setObjectName(QStringLiteral("planTargetConnLabel"));
    targetConnLabel_->setTextFormat(Qt::PlainText);
    loopBar->addWidget(targetConnLabel_, 1);

    fetchBeforeBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("采集当前计划")),
                                              QStringLiteral("fetchBeforePlanBtn"),
                                              Icon::Run,
                                              loopCard);
    loopBar->addWidget(fetchBeforeBtn_);

    aiOptimizeBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("AI 优化与索引建议")),
                                             QStringLiteral("aiOptimizePlanBtn"),
                                             Icon::Settings,
                                             loopCard);
    aiOptimizeBtn_->setProperty("primary", true);
    loopBar->addWidget(aiOptimizeBtn_);

    compareOptimizedBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("生成/对比优化后计划")),
                                                   QStringLiteral("compareOptimizedPlanBtn"),
                                                   Icon::Compare,
                                                   loopCard);
    loopBar->addWidget(compareOptimizedBtn_);
    loopLayout->addLayout(loopBar);

    loopStatusLabel_ = new QLabel(loopCard);
    loopStatusLabel_->setObjectName(QStringLiteral("muted"));
    loopStatusLabel_->setTextFormat(Qt::PlainText);
    loopStatusLabel_->setWordWrap(true);
    loopStatusLabel_->hide();
    loopLayout->addWidget(loopStatusLabel_);

    auto *sqlLoopSplit = new QSplitter(Qt::Horizontal, loopCard);
    sqlLoopSplit->setChildrenCollapsible(false);

    auto *srcBox = new QWidget(sqlLoopSplit);
    auto *srcCol = new QVBoxLayout(srcBox);
    srcCol->setContentsMargins(0, 0, 0, 0);
    srcCol->setSpacing(3);
    srcCol->addWidget(new QLabel(quesail::trText(QStringLiteral("原始慢 SQL / 目标语句")), srcBox));
    planSourceSqlEdit_ = new QPlainTextEdit(srcBox);
    planSourceSqlEdit_->setObjectName(QStringLiteral("planSourceSqlEdit"));
    planSourceSqlEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    planSourceSqlEdit_->setMaximumHeight(96);
    planSourceSqlEdit_->setPlaceholderText(quesail::trText(QStringLiteral("从数据库监控发送 SQL 或在此粘贴需要诊断优化的 SQL")));
    srcCol->addWidget(planSourceSqlEdit_);
    sqlLoopSplit->addWidget(srcBox);

    auto *optBox = new QWidget(sqlLoopSplit);
    auto *optCol = new QVBoxLayout(optBox);
    optCol->setContentsMargins(0, 0, 0, 0);
    optCol->setSpacing(3);
    optCol->addWidget(new QLabel(quesail::trText(QStringLiteral("AI 改写建议 SQL")), optBox));
    optimizedSqlEdit_ = new QPlainTextEdit(optBox);
    optimizedSqlEdit_->setObjectName(QStringLiteral("optimizedSqlEdit"));
    optimizedSqlEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    optimizedSqlEdit_->setMaximumHeight(96);
    optimizedSqlEdit_->setPlaceholderText(quesail::trText(QStringLiteral("点击“AI 优化与索引建议”后生成优化改写 SQL")));
    optCol->addWidget(optimizedSqlEdit_);
    sqlLoopSplit->addWidget(optBox);

    auto *idxBox = new QWidget(sqlLoopSplit);
    auto *idxCol = new QVBoxLayout(idxBox);
    idxCol->setContentsMargins(0, 0, 0, 0);
    idxCol->setSpacing(3);
    idxCol->addWidget(new QLabel(quesail::trText(QStringLiteral("索引建议与优化说明")), idxBox));
    indexAdviceEdit_ = new QPlainTextEdit(idxBox);
    indexAdviceEdit_->setObjectName(QStringLiteral("planIndexAdviceEdit"));
    indexAdviceEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    indexAdviceEdit_->setReadOnly(true);
    indexAdviceEdit_->setMaximumHeight(96);
    indexAdviceEdit_->setPlaceholderText(quesail::trText(QStringLiteral("索引 CREATE INDEX 建议与根因分析将显示于此")));
    idxCol->addWidget(indexAdviceEdit_);
    sqlLoopSplit->addWidget(idxBox);

    loopLayout->addWidget(sqlLoopSplit);
    layout->addWidget(loopCard);

    connect(planSourceSqlEdit_, &QPlainTextEdit::textChanged, this, &LineagePlanPane::updateOptimizationControls);
    connect(optimizedSqlEdit_, &QPlainTextEdit::textChanged, this, &LineagePlanPane::updateOptimizationControls);
    connect(fetchBeforeBtn_, &QToolButton::clicked, this, &LineagePlanPane::fetchBeforePlan);
    connect(aiOptimizeBtn_, &QToolButton::clicked, this, &LineagePlanPane::triggerAiOptimization);
    connect(compareOptimizedBtn_, &QToolButton::clicked, this, &LineagePlanPane::compareOptimizedPlan);

    auto *mainSplit = new QSplitter(Qt::Vertical, page);

    // Top: Before / After JSON editors
    auto *jsonSplit = new QSplitter(Qt::Horizontal, mainSplit);

    auto makeJsonCard = [&](const QString &title,
                            const QString &editName,
                            const QString &btnName,
                            QPlainTextEdit *&editOut,
                            quesail::ui::Button *&btnOut) {
        auto *card = new QFrame(jsonSplit);
        quesail::ui::styleCardPanel(card);
        auto *cardLayout = new QVBoxLayout(card);
        cardLayout->setContentsMargins(8, 6, 8, 8);
        cardLayout->setSpacing(4);

        auto *header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 0);
        auto *label = new QLabel(title, card);
        label->setObjectName(QStringLiteral("sectionTitle"));
        header->addWidget(label);
        header->addStretch(1);
        btnOut = new quesail::ui::Button(QStringLiteral("加载 JSON 文件"), btnName, Icon::Open, card);
        header->addWidget(btnOut);
        cardLayout->addLayout(header);

        editOut = new QPlainTextEdit(card);
        editOut->setObjectName(editName);
        editOut->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        editOut->setTabStopDistance(24.0);
        editOut->setPlaceholderText(QStringLiteral("粘贴 Quesail 导出计划 JSON、PostgreSQL EXPLAIN (FORMAT JSON) 或 MySQL EXPLAIN FORMAT=JSON"));
        cardLayout->addWidget(editOut, 1);
        return card;
    };

    jsonSplit->addWidget(makeJsonCard(QStringLiteral("Before 计划 JSON"),
                                      QStringLiteral("beforePlanJsonEdit"),
                                      QStringLiteral("loadBeforePlanJsonBtn"),
                                      beforeJsonEdit_,
                                      loadBeforeBtn_));
    jsonSplit->addWidget(makeJsonCard(QStringLiteral("After 计划 JSON"),
                                      QStringLiteral("afterPlanJsonEdit"),
                                      QStringLiteral("loadAfterPlanJsonBtn"),
                                      afterJsonEdit_,
                                      loadAfterBtn_));
    mainSplit->addWidget(jsonSplit);

    // Bottom: Diff table
    auto *tablePanel = new QFrame(mainSplit);
    quesail::ui::styleCardPanel(tablePanel);
    auto *tableLayout = new QVBoxLayout(tablePanel);
    tableLayout->setContentsMargins(8, 6, 8, 8);
    tableLayout->setSpacing(4);

    auto *tableTitle = new QLabel(QStringLiteral("算子级执行计划对比结果"), tablePanel);
    tableTitle->setObjectName(QStringLiteral("sectionTitle"));
    tableLayout->addWidget(tableTitle);

    diffModel_ = new PlanDiffTableModel(tablePanel);
    diffTable_ = new QTableView(tablePanel);
    diffTable_->setObjectName(QStringLiteral("planDiffTable"));
    diffTable_->setModel(diffModel_);
    diffTable_->setAlternatingRowColors(false);
    diffTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    diffTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    diffTable_->verticalHeader()->setVisible(false);
    diffTable_->horizontalHeader()->setStretchLastSection(true);
    const int widths[] = {44, 66, 190, 170, 96, 96, 86, 96, 96, 260};
    for (int i = 0; i < 10; ++i)
        diffTable_->setColumnWidth(i, widths[i]);
    tableLayout->addWidget(diffTable_, 1);

    mainSplit->addWidget(tablePanel);
    mainSplit->setStretchFactor(0, 2);
    mainSplit->setStretchFactor(1, 3);
    layout->addWidget(mainSplit, 1);

    connect(comparePlanBtn_, &QToolButton::clicked, this, &LineagePlanPane::runPlanDiff);
    connect(samplePlanBtn_, &QToolButton::clicked, this, [this] {
        beforeJsonEdit_->setPlainText(defaultBeforePlanSampleJson());
        afterJsonEdit_->setPlainText(defaultAfterPlanSampleJson());
        runPlanDiff();
    });
    connect(loadBeforeBtn_, &QToolButton::clicked, this, [this] { loadPlanJsonFile(true); });
    connect(loadAfterBtn_, &QToolButton::clicked, this, [this] { loadPlanJsonFile(false); });

    return page;
}

void LineagePlanPane::runLineageAnalysis() {
    const QString sql = sqlInput_->toPlainText();
    const auto dialect = dialectSelect_->currentData().isValid()
        ? dialectSelect_->currentData().value<quesail::DatabaseKind>()
        : quesail::DatabaseKind::PostgreSQL;

    const auto graph = quesail::analyzeColumnLineage(sql, dialect);
    graphCanvas_->setGraph(graph);
    edgeModel_->setGraph(graph);
    if (edgeModel_->rowCount() <= 300) edgeTable_->resizeColumnsToContents(); // perf-allow: capped at <=300 lineage edges

    lineageSummaryLabel_->setText(
        quesail::trText(QStringLiteral("%1 个字段节点 · %2 条血缘边"))
            .arg(graph.nodes.size())
            .arg(graph.edges.size()));

    if (graph.warnings.isEmpty()) {
        lineageWarningLabel_->hide();
        lineageWarningLabel_->clear();
    } else {
        lineageWarningLabel_->setText(graph.warnings.join(QStringLiteral("；")));
        lineageWarningLabel_->show();
    }
}

void LineagePlanPane::clearLineage() {
    sqlInput_->clear();
    graphCanvas_->clear();
    edgeModel_->clear();
    lineageSummaryLabel_->clear();
    lineageWarningLabel_->hide();
    lineageWarningLabel_->clear();
}

void LineagePlanPane::loadPlanJsonFile(bool isBefore) {
    const QString path = QFileDialog::getOpenFileName(
        this,
        isBefore ? QStringLiteral("选择 Before 执行计划 JSON 文件")
                 : QStringLiteral("选择 After 执行计划 JSON 文件"),
        quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("JSON 文件 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;

    QPointer<LineagePlanPane> guard(this);
    QThreadPool::globalInstance()->start([guard, path, isBefore] {
        QFile file(path);
        QString errorText;
        QByteArray content;
        if (!file.open(QIODevice::ReadOnly)) {
            errorText = quesail::trText(QStringLiteral("无法打开文件：%1")).arg(file.errorString());
        } else if (file.size() > kMaxLoadedFileBytes) {
            errorText = QStringLiteral("文件超过 4 MiB 上限，未加载。");
        } else {
            content = file.read(kMaxLoadedFileBytes + 1);
            if (content.size() > kMaxLoadedFileBytes) {
                content.clear();
                errorText = QStringLiteral("文件内容超过 4 MiB 上限，未加载。");
            }
        }

        QMetaObject::invokeMethod(
            QCoreApplication::instance(),
            [guard, isBefore, content = std::move(content), errorText = std::move(errorText)] {
                if (!guard)
                    return;
                if (!errorText.isEmpty()) {
                    quesail::ui::MessageDialog::warning(guard, QStringLiteral("加载执行计划失败"), errorText);
                    return;
                }
                if (isBefore)
                    guard->beforeJsonEdit_->setPlainText(QString::fromUtf8(content));
                else
                    guard->afterJsonEdit_->setPlainText(QString::fromUtf8(content));
                guard->runPlanDiff();
            },
            Qt::QueuedConnection);
    });
}

void LineagePlanPane::runPlanDiff() {
    const auto beforePlan = quesail::parseEstimatedPlanJson(beforeJsonEdit_->toPlainText().toUtf8());
    const auto afterPlan = quesail::parseEstimatedPlanJson(afterJsonEdit_->toPlainText().toUtf8());

    if (!beforePlan.complete && beforePlan.nodes.isEmpty()) {
        diffModel_->clear();
        updateDiffBadges({});
        diffSummaryLabel_->setText(quesail::trText(QStringLiteral("Before 计划无效：%1")).arg(beforePlan.warning));
        return;
    }
    if (!afterPlan.complete && afterPlan.nodes.isEmpty()) {
        diffModel_->clear();
        updateDiffBadges({});
        diffSummaryLabel_->setText(quesail::trText(QStringLiteral("After 计划无效：%1")).arg(afterPlan.warning));
        return;
    }

    const auto diff = quesail::compareEstimatedPlans(beforePlan, afterPlan);
    diffModel_->setDiff(diff);
    updateDiffBadges(diff);
    diffSummaryLabel_->setText(diff.summary);
}

void LineagePlanPane::updateDiffBadges(const quesail::PlanDiffResult &diff) {
    improvedBadge_->setText(quesail::trText(QStringLiteral("改善 %1")).arg(diff.improvedCount));
    regressedBadge_->setText(quesail::trText(QStringLiteral("退化 %1")).arg(diff.regressedCount));
    addedBadge_->setText(quesail::trText(QStringLiteral("新增 %1")).arg(diff.addedCount));
    removedBadge_->setText(quesail::trText(QStringLiteral("移除 %1")).arg(diff.removedCount));
}

void LineagePlanPane::setTargetConnection(const quesail::ConnectionProfile &profile) {
    targetProfile_ = profile;
    this->profileId = profile.id;
    this->database = profile.database;
    if (dialectSelect_) {
        const int idx = dialectSelect_->findData(QVariant::fromValue(profile.driver));
        if (idx >= 0)
            dialectSelect_->setCurrentIndex(idx);
    }
    updateOptimizationControls();
}

void LineagePlanPane::setSqlForOptimization(const QString &sql) {
    if (sqlInput_)
        sqlInput_->setPlainText(sql);
    if (planSourceSqlEdit_)
        planSourceSqlEdit_->setPlainText(sql);
    if (optimizedSqlEdit_)
        optimizedSqlEdit_->clear();
    if (indexAdviceEdit_)
        indexAdviceEdit_->clear();
    updateOptimizationControls();
}

void LineagePlanPane::openPlanOptimizationLoop(const quesail::ConnectionProfile &profile,
                                               const QString &sql,
                                               const QString &sourceLabel) {
    sourceLabel_ = sourceLabel;
    setTargetConnection(profile);
    setSqlForOptimization(sql);
    if (tabs_)
        tabs_->setCurrentIndex(1); // Switch to Explain Plan Diff & AI Optimize tab
    runLineageAnalysis();
    if (loopStatusLabel_) {
        const QString origin = sourceLabel.isEmpty()
            ? quesail::trText(QStringLiteral("数据库监控"))
            : sourceLabel;
        loopStatusLabel_->setText(
            quesail::trText(QStringLiteral("已从「%1」载入 SQL，正在采集当前执行计划...")).arg(origin));
        loopStatusLabel_->show();
    }
    fetchBeforePlan();
}

void LineagePlanPane::ensurePlanService() {
    if (!planService_) {
        planService_ = new quesail::QueryService(this);
        connect(planService_, &quesail::QueryService::completed,
                this, &LineagePlanPane::handleExplainOutcome);
    }
}

void LineagePlanPane::updateOptimizationControls() {
    if (!targetConnLabel_)
        return;
    if (targetProfile_) {
        const QString dbPart = targetProfile_->database.isEmpty()
            ? QStringLiteral("-")
            : targetProfile_->database;
        targetConnLabel_->setText(
            quesail::trText(QStringLiteral("目标连接：%1 (%2 · %3)"))
                .arg(targetProfile_->name, quesail::databaseKindName(targetProfile_->driver), dbPart));
    } else {
        targetConnLabel_->setText(
            quesail::trText(QStringLiteral("未绑定实时连接（可粘贴计划 JSON 或离线优化）")));
    }

    const bool explainBusy = pendingExplain_ != PendingExplainRole::None;
    const bool hasSourceSql = planSourceSqlEdit_ && !planSourceSqlEdit_->toPlainText().trimmed().isEmpty();
    const bool hasOptSql = optimizedSqlEdit_ && !optimizedSqlEdit_->toPlainText().trimmed().isEmpty();
    const bool hasIndexAdvice = indexAdviceEdit_ && !indexAdviceEdit_->toPlainText().trimmed().isEmpty();

    if (fetchBeforeBtn_)
        fetchBeforeBtn_->setEnabled(targetProfile_.has_value() && hasSourceSql && !explainBusy);
    if (aiOptimizeBtn_)
        aiOptimizeBtn_->setEnabled(hasSourceSql && !aiRunning_ && !localOptRunning_);
    if (compareOptimizedBtn_)
        compareOptimizedBtn_->setEnabled(!explainBusy && (hasOptSql || hasIndexAdvice || hasSourceSql));
}

void LineagePlanPane::fetchBeforePlan() {
    if (!targetProfile_ || !planSourceSqlEdit_)
        return;
    const QString sql = planSourceSqlEdit_->toPlainText().trimmed();
    if (sql.isEmpty() || pendingExplain_ != PendingExplainRole::None)
        return;

    ensurePlanService();
    quesail::QueryExecutionOptions opts;
    opts.explain = true;
    opts.schema = targetProfile_->database;
    pendingExplain_ = PendingExplainRole::Before;
    if (loopStatusLabel_) {
        loopStatusLabel_->setText(quesail::trText(QStringLiteral("正在连接目标库采集 Before 执行计划...")));
        loopStatusLabel_->show();
    }
    updateOptimizationControls();
    if (!planService_->run(*targetProfile_, sql, {}, opts)) {
        pendingExplain_ = PendingExplainRole::None;
        if (loopStatusLabel_)
            loopStatusLabel_->setText(quesail::trText(QStringLiteral("采集计划未启动：服务正忙或连接不可用。")));
        updateOptimizationControls();
    }
}

void LineagePlanPane::handleExplainOutcome(const quesail::QueryOutcome &outcome) {
    const PendingExplainRole role = pendingExplain_;
    pendingExplain_ = PendingExplainRole::None;
    updateOptimizationControls();
    if (role == PendingExplainRole::None)
        return;

    if (!outcome.result.error.isEmpty() || !outcome.estimatedPlan.warning.isEmpty()) {
        const QString err = !outcome.result.error.isEmpty()
            ? outcome.result.error
            : outcome.estimatedPlan.warning;
        if (loopStatusLabel_) {
            loopStatusLabel_->setText(quesail::trText(QStringLiteral("采集执行计划返回提示：%1")).arg(err));
            loopStatusLabel_->show();
        }
        return;
    }

    const QByteArray jsonBytes = quesail::estimatedPlanJson(outcome.estimatedPlan);
    const QString jsonText = QString::fromUtf8(jsonBytes);
    if (role == PendingExplainRole::Before && beforeJsonEdit_) {
        beforeJsonEdit_->setPlainText(jsonText);
        if (loopStatusLabel_) {
            loopStatusLabel_->setText(quesail::trText(QStringLiteral("已采集 Before 执行计划（%1 个算子节点）"))
                                          .arg(outcome.estimatedPlan.nodes.size()));
            loopStatusLabel_->show();
        }
        if (afterJsonEdit_ && !afterJsonEdit_->toPlainText().trimmed().isEmpty())
            runPlanDiff();
    } else if (role == PendingExplainRole::After && afterJsonEdit_) {
        afterJsonEdit_->setPlainText(jsonText);
        runPlanDiff();
        if (loopStatusLabel_) {
            loopStatusLabel_->setText(quesail::trText(QStringLiteral("已完成优化后计划采集并生成 Before/After 算子 Diff。")));
            loopStatusLabel_->show();
        }
    }
}

void LineagePlanPane::triggerAiOptimization() {
    if (!planSourceSqlEdit_ || aiRunning_ || localOptRunning_)
        return;
    const QString sql = planSourceSqlEdit_->toPlainText().trimmed();
    if (sql.isEmpty())
        return;

    const quesail::DatabaseKind kind = targetProfile_
        ? targetProfile_->driver
        : (dialectSelect_ && dialectSelect_->currentData().isValid()
               ? dialectSelect_->currentData().value<quesail::DatabaseKind>()
               : quesail::DatabaseKind::PostgreSQL);

    if (localOptCancel_)
        localOptCancel_->store(true);
    localOptCancel_ = std::make_shared<std::atomic_bool>(false);
    localOptRunning_ = true;
    if (loopStatusLabel_) {
        loopStatusLabel_->setText(quesail::trText(QStringLiteral("正在执行本地确定性优化与索引分析...")));
        loopStatusLabel_->show();
    }
    updateOptimizationControls();

    struct LocalOptJob final : public QRunnable {
        QPointer<LineagePlanPane> pane;
        QString sql;
        quesail::DatabaseKind kind = quesail::DatabaseKind::PostgreSQL;
        std::shared_ptr<std::atomic_bool> cancel;
        void run() override {
            QString rewritten;
            QStringList indexAdvices;
            QStringList rationales;
            try {
                namespace sc = quesail::sql::compiler;
                namespace opt = quesail::sql::optimizer;
                const auto profile = quesail::compilerProfileFor(kind);
                const sc::Dialect dialect = profile ? profile->dialect : sc::Dialect::PostgreSQL;
                sc::LanguageOptions lang;
                lang.extension = quesail::compilerExtensionFor(kind);
                lang.limits.sourceBytes = 256 * 1024;
                auto flag = cancel;
                lang.shouldStop = [flag] { return flag && flag->load(); };
                sc::NameResolutionContext ctx;
                const auto compiled = sc::compile(dialect, sql.toUtf8().toStdString(), lang, nullptr, ctx);
                if (!compiled || !compiled->ok()) {
                    rationales << quesail::trText(QStringLiteral("本地编译器未生成可改写 IR，以下为静态规则建议。"));
                } else {
                    opt::PlannerOptions opts;
                    opts.shouldStop = lang.shouldStop;
                    const auto result = opt::optimize(compiled->model, nullptr, opts);
                    if (result.ok()) {
                        const auto gen = opt::generatePlanSql(result);
                        if (gen.ok() && !gen.sql.empty())
                            rewritten = QString::fromStdString(gen.sql);
                    }
                    for (const auto &adv : result.advice) {
                        rationales << QStringLiteral("%1: %2")
                                          .arg(QString::fromStdString(adv.title),
                                               QString::fromStdString(adv.detail));
                    }
                }

                // Heuristic index & SQL rewrite advice from WHERE / JOIN / SELECT * patterns
                static const QRegularExpression fromRe(
                    QStringLiteral("\\bFROM\\s+([A-Za-z_][A-Za-z0-9_$.]*)"),
                    QRegularExpression::CaseInsensitiveOption);
                static const QRegularExpression whereColRe(
                    QStringLiteral("\\b(?:WHERE|AND|OR)\\s+(?:[A-Za-z_][A-Za-z0-9_]*\\.)?([A-Za-z_][A-Za-z0-9_]*)\\s*(?:=|>|<|>=|<=|IN\\b|BETWEEN\\b)"),
                    QRegularExpression::CaseInsensitiveOption);
                const auto fromMatch = fromRe.match(sql);
                const QString tableName = fromMatch.hasMatch() ? fromMatch.captured(1) : QString();
                QStringList filterCols;
                auto it = whereColRe.globalMatch(sql);
                while (it.hasNext() && filterCols.size() < 3) {
                    const QString col = it.next().captured(1);
                    if (!col.isEmpty() && !filterCols.contains(col, Qt::CaseInsensitive))
                        filterCols << col;
                }
                if (!tableName.isEmpty() && !filterCols.isEmpty()) {
                    QString safeTable = tableName;
                    safeTable.replace(QLatin1Char('.'), QLatin1Char('_'));
                    indexAdvices << QStringLiteral("CREATE INDEX idx_%1_%2 ON %3 (%4);")
                                        .arg(safeTable,
                                             filterCols.join(QLatin1Char('_')),
                                             tableName,
                                             filterCols.join(QStringLiteral(", ")));
                    rationales << quesail::trText(QStringLiteral("建议为过滤条件列 (%1) 建立联合/单列索引以消除全表扫描。"))
                                      .arg(filterCols.join(QStringLiteral(", ")));
                }
                if (sql.contains(QRegularExpression(QStringLiteral("\\bSELECT\\s+\\*"),
                                                    QRegularExpression::CaseInsensitiveOption))) {
                    rationales << quesail::trText(QStringLiteral("建议将 SELECT * 显式收敛为所需字段列表以减少回表与网络传输。"));
                }
                if (rewritten.isEmpty())
                    rewritten = sql;
            } catch (const std::exception &ex) {
                rationales << QString::fromUtf8(ex.what());
                rewritten = sql;
            } catch (...) {
                rationales << quesail::trText(QStringLiteral("本地优化分析异常"));
                rewritten = sql;
            }

            QMetaObject::invokeMethod(
                QCoreApplication::instance(),
                [pane = this->pane, sql = this->sql, rewritten, indexAdvices, rationales] {
                    if (!pane)
                        return;
                    pane->localOptRunning_ = false;
                    pane->applyLocalOptimizationResults(sql, rewritten, indexAdvices, rationales);
                },
                Qt::QueuedConnection);
        }
    };

    auto *job = new LocalOptJob;
    job->pane = this;
    job->sql = sql;
    job->kind = kind;
    job->cancel = localOptCancel_;
    QThreadPool::globalInstance()->start(job);

    // Additionally check if an active AI profile is configured for live LLM rewrite & index advice.
    QString dataDir;
    for (QWidget *cur = this; cur; cur = cur->parentWidget()) {
        const QString prop = cur->property("quesailDataDirectory").toString().trimmed();
        if (!prop.isEmpty()) {
            dataDir = prop;
            break;
        }
    }
    if (dataDir.isEmpty())
        dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);

    const QString storePath = quesail::localStorePath(dataDir);
    const auto catalog = quesail::loadAiProfiles(storePath);
    const auto *active = quesail::activeAiProfile(catalog);
    if (active && active->provider == quesail::AiProviderKind::Api &&
        !active->endpoint.trimmed().isEmpty() && !active->model.trimmed().isEmpty()) {
        const auto secrets = quesail::loadAiProfileSecrets(storePath, *active);
        if (!active->sendApiKey || !secrets.key.isEmpty()) {
            if (!aiCompletion_) {
                aiCompletion_ = new quesail::AiCompletion(this);
                connect(aiCompletion_, &quesail::AiCompletion::completed,
                        this, &LineagePlanPane::applyAiOptimizationAnswer);
                connect(aiCompletion_, &quesail::AiCompletion::failed, this, [this](const QString &err) {
                    aiRunning_ = false;
                    if (loopStatusLabel_) {
                        loopStatusLabel_->setText(
                            quesail::trText(QStringLiteral("AI 远程请求未完成（已保留本地优化与索引建议）：%1")).arg(err));
                        loopStatusLabel_->show();
                    }
                    updateOptimizationControls();
                    emit optimizationCompleted(false);
                });
            }
            const QString beforePlan = beforeJsonEdit_ ? beforeJsonEdit_->toPlainText().left(6000) : QString();
            const QString prompt = quesail::trText(QStringLiteral(
                "你是一名资深数据库性能工程师。请针对以下 %1 SQL 与执行计划给出优化方案：\n"
                "1) 在第一个 ```sql 代码块中给出可直接执行的改写后 SELECT/DML 语句（不要包含 CREATE INDEX）；\n"
                "2) 在第二个 ```sql 代码块中给出推荐的 CREATE INDEX 语句；\n"
                "3) 用简明中文列出关键瓶颈与预期改善点。\n\n"
                "原始 SQL:\n```sql\n%2\n```\n\nBefore 执行计划 JSON:\n```json\n%3\n```"))
                .arg(quesail::databaseKindName(kind), sql, beforePlan);

            QJsonArray msgs;
            msgs.append(QJsonObject{
                {QStringLiteral("role"), QStringLiteral("user")},
                {QStringLiteral("content"), prompt}
            });
            aiRunning_ = true;
            updateOptimizationControls();
            aiCompletion_->send(quesail::aiModelRequest(*active, secrets), msgs);
            if (loopStatusLabel_) {
                loopStatusLabel_->setText(quesail::trText(QStringLiteral("本地分析已完成，正在等待 AI 模型返回改写与索引建议...")));
                loopStatusLabel_->show();
            }
        }
    }
}

void LineagePlanPane::applyLocalOptimizationResults(const QString &sourceSql,
                                                    const QString &rewrittenSql,
                                                    const QStringList &indexAdvices,
                                                    const QStringList &rationales) {
    Q_UNUSED(sourceSql);
    if (optimizedSqlEdit_ && optimizedSqlEdit_->toPlainText().trimmed().isEmpty())
        optimizedSqlEdit_->setPlainText(rewrittenSql);
    if (indexAdviceEdit_ && indexAdviceEdit_->toPlainText().trimmed().isEmpty()) {
        QStringList blocks;
        if (!indexAdvices.isEmpty())
            blocks << indexAdvices.join(QLatin1Char('\n'));
        if (!rationales.isEmpty())
            blocks << QStringLiteral("-- ") + rationales.join(QStringLiteral("\n-- "));
        indexAdviceEdit_->setPlainText(blocks.join(QStringLiteral("\n\n")));
    }
    if (!aiRunning_) {
        if (loopStatusLabel_) {
            loopStatusLabel_->setText(quesail::trText(QStringLiteral("已生成本地优化改写与索引建议，可点击“生成/对比优化后计划”。")));
            loopStatusLabel_->show();
        }
        emit optimizationCompleted(false);
    }
    updateOptimizationControls();
}

void LineagePlanPane::applyAiOptimizationAnswer(const QString &answer) {
    aiRunning_ = false;
    static const QRegularExpression codeBlockRe(
        QStringLiteral("```(?:sql)?\\s*\\n([\\s\\S]*?)```"),
        QRegularExpression::CaseInsensitiveOption);
    QString rewrittenSql;
    QStringList indexLines;
    auto it = codeBlockRe.globalMatch(answer);
    while (it.hasNext()) {
        const QString block = it.next().captured(1).trimmed();
        if (block.isEmpty())
            continue;
        if (block.contains(QRegularExpression(QStringLiteral("\\bCREATE\\s+(?:UNIQUE\\s+)?INDEX\\b"),
                                              QRegularExpression::CaseInsensitiveOption))) {
            indexLines << block;
        } else if (rewrittenSql.isEmpty()) {
            rewrittenSql = block;
        } else {
            indexLines << block;
        }
    }
    if (rewrittenSql.isEmpty())
        rewrittenSql = quesail::aiSqlDraft(answer, false);
    if (!rewrittenSql.isEmpty() && optimizedSqlEdit_)
        optimizedSqlEdit_->setPlainText(rewrittenSql);
    if (indexAdviceEdit_) {
        QStringList adviceParts;
        if (!indexLines.isEmpty())
            adviceParts << indexLines.join(QStringLiteral("\n\n"));
        adviceParts << answer.trimmed().left(2048);
        indexAdviceEdit_->setPlainText(adviceParts.join(QStringLiteral("\n\n")));
    }
    if (loopStatusLabel_) {
        loopStatusLabel_->setText(quesail::trText(QStringLiteral("AI 优化与索引建议已生成，可点击“生成/对比优化后计划”验证前后计划 Diff。")));
        loopStatusLabel_->show();
    }
    updateOptimizationControls();
    emit optimizationCompleted(true);
}

QString LineagePlanPane::buildOfflineOptimizedPlanJson(const QString &beforeJson,
                                                       const QStringList &indexAdvices) const {
    const auto beforePlan = quesail::parseEstimatedPlanJson(beforeJson.toUtf8());
    if (beforePlan.nodes.isEmpty())
        return defaultAfterPlanSampleJson();

    QString suggestedIndex = QStringLiteral("idx_optimized_lookup");
    if (!indexAdvices.isEmpty()) {
        static const QRegularExpression idxNameRe(
            QStringLiteral("\\bCREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?([A-Za-z_][A-Za-z0-9_]*)"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = idxNameRe.match(indexAdvices.first());
        if (m.hasMatch())
            suggestedIndex = m.captured(1);
    }

    QJsonArray nodesArr;
    for (int i = 0; i < beforePlan.nodes.size(); ++i) {
        auto node = beforePlan.nodes.at(i);
        const bool isFullScan = node.operation.contains(QStringLiteral("Seq Scan"), Qt::CaseInsensitive) ||
                                node.operation.contains(QStringLiteral("Table Scan"), Qt::CaseInsensitive) ||
                                node.operation.contains(QStringLiteral("ALL"), Qt::CaseInsensitive);
        if (isFullScan && !indexAdvices.isEmpty()) {
            node.operation = QStringLiteral("Index Scan");
            node.index = suggestedIndex;
            if (node.totalCost)
                *node.totalCost = std::max(1.0, *node.totalCost * 0.12);
            if (node.rows)
                *node.rows = std::max(1.0, *node.rows * 0.15);
        } else {
            if (node.totalCost)
                *node.totalCost = std::max(1.0, *node.totalCost * 0.55);
        }
        QJsonArray childArr;
        for (int c : node.children)
            childArr.append(c);
        QJsonObject obj{
            {QStringLiteral("id"), i},
            {QStringLiteral("operation"), node.operation},
            {QStringLiteral("object"), node.object},
            {QStringLiteral("index"), node.index},
            {QStringLiteral("alias"), node.alias},
            {QStringLiteral("children"), childArr}
        };
        if (node.rows)
            obj.insert(QStringLiteral("estimatedRows"), *node.rows);
        if (node.totalCost)
            obj.insert(QStringLiteral("totalCost"), *node.totalCost);
        nodesArr.append(obj);
    }

    QJsonArray rootsArr;
    for (int r : beforePlan.roots)
        rootsArr.append(r);
    const QJsonObject rootObj{
        {QStringLiteral("version"), 1},
        {QStringLiteral("driver"), quesail::databaseKindKey(beforePlan.driver)},
        {QStringLiteral("format"), beforePlan.format.isEmpty() ? QStringLiteral("quesail-estimated") : beforePlan.format},
        {QStringLiteral("complete"), true},
        {QStringLiteral("roots"), rootsArr},
        {QStringLiteral("nodes"), nodesArr}
    };
    return QString::fromUtf8(QJsonDocument(rootObj).toJson(QJsonDocument::Indented));
}

void LineagePlanPane::compareOptimizedPlan() {
    const QString rewritten = optimizedSqlEdit_ ? optimizedSqlEdit_->toPlainText().trimmed() : QString();
    const QString fallbackSql = planSourceSqlEdit_ ? planSourceSqlEdit_->toPlainText().trimmed() : QString();
    const QString sqlToExplain = rewritten.isEmpty() ? fallbackSql : rewritten;

    if (targetProfile_ && !sqlToExplain.isEmpty() && pendingExplain_ == PendingExplainRole::None) {
        ensurePlanService();
        quesail::QueryExecutionOptions opts;
        opts.explain = true;
        opts.schema = targetProfile_->database;
        pendingExplain_ = PendingExplainRole::After;
        if (loopStatusLabel_) {
            loopStatusLabel_->setText(quesail::trText(QStringLiteral("正在对优化后 SQL 采集 After 执行计划并对比 Diff...")));
            loopStatusLabel_->show();
        }
        updateOptimizationControls();
        if (planService_->run(*targetProfile_, sqlToExplain, {}, opts))
            return;
        pendingExplain_ = PendingExplainRole::None;
        updateOptimizationControls();
    }

    const QString beforeJson = beforeJsonEdit_ ? beforeJsonEdit_->toPlainText() : QString();
    const QString adviceText = indexAdviceEdit_ ? indexAdviceEdit_->toPlainText() : QString();
    const QString simulatedAfter = buildOfflineOptimizedPlanJson(beforeJson, adviceText.split(QLatin1Char('\n')));
    if (afterJsonEdit_)
        afterJsonEdit_->setPlainText(simulatedAfter);
    runPlanDiff();
    if (loopStatusLabel_) {
        loopStatusLabel_->setText(quesail::trText(QStringLiteral("已生成优化后计划并更新 Before/After 算子 Diff 对比。")));
        loopStatusLabel_->show();
    }
}
