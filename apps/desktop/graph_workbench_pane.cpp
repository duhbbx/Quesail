#include "graph_workbench_pane.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "query_session_controller.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QSaveFile>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
using namespace quesail::ui;
using Icon = quesail::ui::QuickActionIcon;

constexpr int kTabGraph = 0;
constexpr int kTabTable = 1;
constexpr int kTabJson = 2;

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

QColor blendColor(const QColor &base, const QColor &tint, qreal ratio) {
    const qreal t = std::clamp(ratio, 0.0, 1.0);
    const qreal inv = 1.0 - t;
    QColor out = base;
    out.setRedF(base.redF() * inv + tint.redF() * t);
    out.setGreenF(base.greenF() * inv + tint.greenF() * t);
    out.setBlueF(base.blueF() * inv + tint.blueF() * t);
    out.setAlphaF(base.alphaF());
    return out;
}

QVector<QColor> buildThemeAccentPalette(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    return {
        QColor(c.accent),
        QColor(c.success),
        QColor(ed.functionName),
        QColor(ed.identifierSchema),
        QColor(c.warning),
        QColor(ed.stringLiteral),
        QColor(ed.keyword),
        QColor(ed.variableName),
        QColor(c.badgeProdFg),
        QColor(ed.number)
    };
}

QStringList buildThemeAccentHexPalette(const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    return {
        c.accent,
        c.success,
        ed.functionName,
        ed.identifierSchema,
        c.warning,
        ed.stringLiteral,
        ed.keyword,
        ed.variableName,
        c.badgeProdFg,
        ed.number
    };
}

QColor colorForNodeLabels(const QStringList &labels, const QVector<QColor> &palette, const QColor &fallback) {
    if (labels.isEmpty() || palette.isEmpty())
        return fallback;
    const uint hash = qHash(labels.front(), 0);
    return palette.at(static_cast<int>(hash % static_cast<uint>(palette.size())));
}

double pointToSegmentDistance(const QPointF &p, const QPointF &a, const QPointF &b, QPointF *closestOut = nullptr) {
    const QPointF ab = b - a;
    const double len2 = ab.x() * ab.x() + ab.y() * ab.y();
    if (len2 <= 1e-6) {
        if (closestOut)
            *closestOut = a;
        return QLineF(p, a).length();
    }
    const double t = std::clamp(((p.x() - a.x()) * ab.x() + (p.y() - a.y()) * ab.y()) / len2, 0.0, 1.0);
    const QPointF proj = a + ab * t;
    if (closestOut)
        *closestOut = proj;
    return QLineF(p, proj).length();
}

QPointF quadraticPoint(const QPointF &p0, const QPointF &p1, const QPointF &p2, double t) {
    const double u = 1.0 - t;
    return p0 * (u * u) + p1 * (2.0 * u * t) + p2 * (t * t);
}

QTableWidget *makeReadOnlyTable(const QStringList &headers, QWidget *parent = nullptr) {
    auto *table = new QTableWidget(0, headers.size(), parent);
    QStringList translated;
    for (const QString &header : headers)
        translated << quesail::trText(header);
    table->setHorizontalHeaderLabels(translated);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

QString formatVariantText(const QVariant &val) {
    if (!val.isValid() || val.isNull())
        return QStringLiteral("NULL");
    const int type = val.userType();
    if (type == QMetaType::Bool)
        return val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (type == QMetaType::QVariantMap || type == QMetaType::QVariantList)
        return QString::fromUtf8(QJsonDocument::fromVariant(val).toJson(QJsonDocument::Compact));
    return val.toString();
}

QString unlabeledFilterKey() {
    return QStringLiteral("(unlabeled)");
}

} // namespace

// ============================================================================
// GraphCanvasWidget
// ============================================================================

GraphCanvasWidget::GraphCanvasWidget(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("graphCanvasWidget"));
    setMinimumSize(320, 220);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAutoFillBackground(false);
}

void GraphCanvasWidget::setGraph(const quesail::GraphDocument &doc, bool relayout) {
    doc_ = doc;
    if (relayout)
        quesail::computeGraphLayout(doc_, layoutMode_);

    if (!selectedNodeId_.isEmpty() && doc_.findNodeIndex(selectedNodeId_) < 0)
        selectedNodeId_.clear();
    if (!selectedEdgeId_.isEmpty() && doc_.findEdgeIndex(selectedEdgeId_) < 0)
        selectedEdgeId_.clear();
    if (!hoveredNodeId_.isEmpty() && doc_.findNodeIndex(hoveredNodeId_) < 0)
        hoveredNodeId_.clear();
    draggedNodeIndex_ = -1;

    fitToView();
    emit selectionChanged();
}

void GraphCanvasWidget::clear() {
    doc_ = quesail::GraphDocument{};
    hiddenLabels_.clear();
    pathNodeIds_.clear();
    pathEdgeIds_.clear();
    selectedNodeId_.clear();
    selectedEdgeId_.clear();
    hoveredNodeId_.clear();
    draggedNodeIndex_ = -1;
    fitToView();
    emit selectionChanged();
}

void GraphCanvasWidget::setLayoutMode(quesail::GraphLayoutMode mode) {
    layoutMode_ = mode;
    if (!doc_.nodes.isEmpty()) {
        quesail::computeGraphLayout(doc_, layoutMode_);
        fitToView();
    } else {
        update();
    }
}

void GraphCanvasWidget::setZoomScale(double scale) {
    const double clamped = std::clamp(scale, 0.12, 4.0);
    if (std::abs(clamped - scale_) < 1e-6)
        return;
    const QPointF center(width() / 2.0, height() / 2.0);
    const QPointF worldCenter = screenToWorld(center);
    scale_ = clamped;
    origin_ = center - worldCenter * scale_;
    fitted_ = false;
    update();
    emit zoomChanged(scale_);
}

void GraphCanvasWidget::zoomIn() {
    setZoomScale(scale_ * 1.2);
}

void GraphCanvasWidget::zoomOut() {
    setZoomScale(scale_ / 1.2);
}

void GraphCanvasWidget::fitToView() {
    const QRectF bounds = visibleContentBounds();
    if (bounds.isNull() || doc_.nodes.isEmpty()) {
        scale_ = 1.0;
        origin_ = QPointF(width() / 2.0, height() / 2.0);
        fitted_ = true;
        update();
        emit zoomChanged(scale_);
        return;
    }
    const double availW = std::max(80.0, static_cast<double>(width()) - 48.0);
    const double availH = std::max(80.0, static_cast<double>(height()) - 48.0);
    const double sx = availW / std::max(1.0, bounds.width());
    const double sy = availH / std::max(1.0, bounds.height());
    scale_ = std::clamp(std::min({sx, sy, 1.35}), 0.12, 1.35);
    origin_ = QPointF(width() / 2.0, height() / 2.0) - bounds.center() * scale_;
    fitted_ = true;
    update();
    emit zoomChanged(scale_);
}

void GraphCanvasWidget::selectNode(const QString &nodeId) {
    if (selectedNodeId_ == nodeId && selectedEdgeId_.isEmpty())
        return;
    selectedNodeId_ = (doc_.findNodeIndex(nodeId) >= 0) ? nodeId : QString();
    selectedEdgeId_.clear();
    update();
    emit selectionChanged();
}

void GraphCanvasWidget::selectEdge(const QString &edgeId) {
    if (selectedEdgeId_ == edgeId && selectedNodeId_.isEmpty())
        return;
    selectedEdgeId_ = (doc_.findEdgeIndex(edgeId) >= 0) ? edgeId : QString();
    selectedNodeId_.clear();
    update();
    emit selectionChanged();
}

void GraphCanvasWidget::clearSelection() {
    if (selectedNodeId_.isEmpty() && selectedEdgeId_.isEmpty())
        return;
    selectedNodeId_.clear();
    selectedEdgeId_.clear();
    update();
    emit selectionChanged();
}

void GraphCanvasWidget::setHighlightedPath(const QSet<QString> &nodeIds, const QSet<QString> &edgeIds) {
    pathNodeIds_ = nodeIds;
    pathEdgeIds_ = edgeIds;
    update();
}

void GraphCanvasWidget::clearHighlightedPath() {
    if (pathNodeIds_.isEmpty() && pathEdgeIds_.isEmpty())
        return;
    pathNodeIds_.clear();
    pathEdgeIds_.clear();
    update();
}

void GraphCanvasWidget::setHiddenLabels(const QSet<QString> &labels) {
    if (hiddenLabels_ == labels)
        return;
    hiddenLabels_ = labels;
    update();
}

bool GraphCanvasWidget::isNodeVisible(const quesail::GraphNode &node) const {
    if (hiddenLabels_.isEmpty())
        return true;
    if (node.labels.isEmpty())
        return !hiddenLabels_.contains(unlabeledFilterKey());
    for (const QString &lbl : node.labels) {
        if (!hiddenLabels_.contains(lbl))
            return true;
    }
    return false;
}

QPointF GraphCanvasWidget::worldToScreen(const QPointF &worldPoint) const {
    return worldPoint * scale_ + origin_;
}

QPointF GraphCanvasWidget::screenToWorld(const QPointF &screenPoint) const {
    return (screenPoint - origin_) / std::max(0.01, scale_);
}

double GraphCanvasWidget::nodeRadius(const quesail::GraphNode &node) const {
    return 22.0 + std::min(8, std::max(0, node.degree));
}

QRectF GraphCanvasWidget::visibleContentBounds() const {
    QRectF bounds;
    for (const quesail::GraphNode &node : doc_.nodes) {
        if (!isNodeVisible(node))
            continue;
        const double r = nodeRadius(node) + 28.0;
        const QRectF nodeRect(node.x - r, node.y - r, r * 2.0, r * 2.0);
        bounds = bounds.isNull() ? nodeRect : bounds.united(nodeRect);
    }
    return bounds;
}

QSet<QString> GraphCanvasWidget::connectedNodeIds() const {
    QSet<QString> ids = pathNodeIds_;
    if (!selectedNodeId_.isEmpty()) {
        ids.insert(selectedNodeId_);
        for (const quesail::GraphEdge &edge : doc_.edges) {
            if (edge.sourceId == selectedNodeId_)
                ids.insert(edge.targetId);
            if (edge.targetId == selectedNodeId_)
                ids.insert(edge.sourceId);
        }
    }
    if (!selectedEdgeId_.isEmpty()) {
        const int idx = doc_.findEdgeIndex(selectedEdgeId_);
        if (idx >= 0) {
            ids.insert(doc_.edges[idx].sourceId);
            ids.insert(doc_.edges[idx].targetId);
        }
    }
    return ids;
}

QSet<QString> GraphCanvasWidget::connectedEdgeIds() const {
    QSet<QString> ids = pathEdgeIds_;
    if (!selectedNodeId_.isEmpty()) {
        for (const quesail::GraphEdge &edge : doc_.edges) {
            if (edge.sourceId == selectedNodeId_ || edge.targetId == selectedNodeId_)
                ids.insert(edge.id);
        }
    }
    if (!selectedEdgeId_.isEmpty())
        ids.insert(selectedEdgeId_);
    return ids;
}

int GraphCanvasWidget::hitTestNode(const QPointF &screenPoint) const {
    const QPointF worldPt = screenToWorld(screenPoint);
    for (int i = doc_.nodes.size() - 1; i >= 0; --i) {
        const quesail::GraphNode &node = doc_.nodes.at(i);
        if (!isNodeVisible(node))
            continue;
        const double r = nodeRadius(node) + 3.0 / std::max(0.25, scale_);
        if (QLineF(worldPt, QPointF(node.x, node.y)).length() <= r)
            return i;
    }
    return -1;
}

int GraphCanvasWidget::hitTestEdge(const QPointF &screenPoint) const {
    const QPointF worldPt = screenToWorld(screenPoint);
    const double threshold = 8.0 / std::max(0.25, scale_);

    QHash<QString, int> nodeIdx;
    for (int i = 0; i < doc_.nodes.size(); ++i)
        nodeIdx.insert(doc_.nodes[i].id, i);

    // Count parallel edges per undirected pair so curved offsets match paintScene.
    QHash<QString, int> pairTotal;
    for (const quesail::GraphEdge &edge : doc_.edges) {
        const QString key = edge.sourceId < edge.targetId
            ? edge.sourceId + QChar(0x1f) + edge.targetId
            : edge.targetId + QChar(0x1f) + edge.sourceId;
        pairTotal[key] += 1;
    }

    QHash<QString, int> pairSeen;
    for (int i = 0; i < doc_.edges.size(); ++i) {
        const quesail::GraphEdge &edge = doc_.edges.at(i);
        const int si = nodeIdx.value(edge.sourceId, -1);
        const int ti = nodeIdx.value(edge.targetId, -1);
        if (si < 0 || ti < 0)
            continue;
        const quesail::GraphNode &src = doc_.nodes.at(si);
        const quesail::GraphNode &dst = doc_.nodes.at(ti);
        if (!isNodeVisible(src) || !isNodeVisible(dst))
            continue;

        if (si == ti) {
            const QPointF loopCenter(src.x, src.y - nodeRadius(src) - 24.0);
            if (QLineF(worldPt, loopCenter).length() <= 22.0 + threshold)
                return i;
            continue;
        }

        const QString key = edge.sourceId < edge.targetId
            ? edge.sourceId + QChar(0x1f) + edge.targetId
            : edge.targetId + QChar(0x1f) + edge.sourceId;
        const int total = pairTotal.value(key, 1);
        const int slot = pairSeen[key]++;

        const QPointF p1(src.x, src.y);
        const QPointF p2(dst.x, dst.y);
        if (total == 1) {
            if (pointToSegmentDistance(worldPt, p1, p2) <= threshold)
                return i;
        } else {
            const QPointF delta = p2 - p1;
            const double len = std::max(1.0, std::hypot(delta.x(), delta.y()));
            const QPointF perp(-delta.y() / len, delta.x() / len);
            const double dirSign = (edge.sourceId < edge.targetId) ? 1.0 : -1.0;
            const double curveOffset = ((slot - (total - 1) / 2.0) * 34.0) * dirSign;
            const QPointF ctrl = (p1 + p2) * 0.5 + perp * curveOffset;
            for (int step = 0; step < 8; ++step) {
                const QPointF a = quadraticPoint(p1, ctrl, p2, step / 8.0);
                const QPointF b = quadraticPoint(p1, ctrl, p2, (step + 1) / 8.0);
                if (pointToSegmentDistance(worldPt, a, b) <= threshold)
                    return i;
            }
        }
    }
    return -1;
}

QImage GraphCanvasWidget::renderPng(const QSize &size) const {
    const QSize target = size.isValid() && !size.isEmpty()
        ? size
        : this->size().expandedTo(QSize(960, 640));
    QImage image(target, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    paintScene(painter, target);
    return image;
}

QByteArray GraphCanvasWidget::exportSvgBytes() const {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    quesail::GraphSvgOptions opts;
    opts.bgColor = c.bgCanvas;
    opts.surfaceColor = c.bgSurface;
    opts.borderColor = c.border;
    opts.textPrimary = c.textPrimary;
    opts.textSecondary = c.textSecondary;
    opts.edgeColor = c.textMuted;
    opts.accentColor = c.accent;
    opts.accentPalette = buildThemeAccentHexPalette(spec);
    opts.hiddenLabels = hiddenLabels_.values();
    opts.selectedNodeId = selectedNodeId_;
    opts.selectedEdgeId = selectedEdgeId_;
    return quesail::renderGraphSvg(doc_, opts);
}

void GraphCanvasWidget::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    paintScene(painter, size());
}

void GraphCanvasWidget::paintScene(QPainter &painter, const QSize &viewportSize) const {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QColor canvasBg(c.bgCanvas);
    const QColor surfaceBg(c.bgSurface);
    const QColor borderCol(c.border);
    const QColor subtleGrid(c.borderSubtle);
    const QColor textPrimary(c.textPrimary);
    const QColor textSecondary(c.textSecondary);
    const QColor textMuted(c.textMuted);
    const QColor accentCol(c.accent);
    const QColor accentHoverCol(c.accentHover);
    const QColor edgeBaseCol(c.textMuted);
    const QVector<QColor> palette = buildThemeAccentPalette(spec);

    const QRect fullRect(QPoint(0, 0), viewportSize);
    painter.fillRect(fullRect, canvasBg);

    if (doc_.nodes.isEmpty()) {
        painter.setPen(textMuted);
        painter.setFont(quesail::ui::adjustedFont(painter.font(), 1.0));
        const QString emptyMsg = quesail::trText(QStringLiteral("运行 Cypher 或 nGQL 查询以可视化图谱"));
        painter.drawText(fullRect.adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap, emptyMsg);
        return;
    }

    // Subtle background dot grid in screen coordinates.
    painter.save();
    const int step = 28;
    const int offX = static_cast<int>(std::fmod(origin_.x(), step));
    const int offY = static_cast<int>(std::fmod(origin_.y(), step));
    QColor dotCol = subtleGrid;
    dotCol.setAlphaF(0.45);
    painter.setPen(dotCol);
    for (int gx = offX; gx < viewportSize.width(); gx += step) {
        for (int gy = offY; gy < viewportSize.height(); gy += step)
            painter.drawPoint(gx, gy);
    }
    painter.restore();

    double renderScale = scale_;
    QPointF renderOrigin = origin_;
    if (viewportSize != size()) {
        const QRectF bounds = visibleContentBounds();
        if (!bounds.isNull()) {
            const double availW = std::max(80.0, static_cast<double>(viewportSize.width()) - 64.0);
            const double availH = std::max(80.0, static_cast<double>(viewportSize.height()) - 64.0);
            renderScale = std::clamp(std::min({availW / std::max(1.0, bounds.width()),
                                               availH / std::max(1.0, bounds.height()), 1.4}),
                                     0.12, 1.4);
            renderOrigin = QPointF(viewportSize.width() / 2.0, viewportSize.height() / 2.0) -
                bounds.center() * renderScale;
        }
    }

    painter.save();
    painter.translate(renderOrigin);
    painter.scale(renderScale, renderScale);

    QHash<QString, int> nodeIdx;
    nodeIdx.reserve(doc_.nodes.size());
    for (int i = 0; i < doc_.nodes.size(); ++i)
        nodeIdx.insert(doc_.nodes[i].id, i);

    const bool hasFocus = !selectedNodeId_.isEmpty() || !selectedEdgeId_.isEmpty() || !pathNodeIds_.isEmpty();
    const QSet<QString> activeNodes = connectedNodeIds();
    const QSet<QString> activeEdges = connectedEdgeIds();

    // Count parallel edges per undirected pair for curved separation.
    QHash<QString, int> pairTotal;
    for (const quesail::GraphEdge &edge : doc_.edges) {
        const QString key = edge.sourceId < edge.targetId
            ? edge.sourceId + QChar(0x1f) + edge.targetId
            : edge.targetId + QChar(0x1f) + edge.sourceId;
        pairTotal[key] += 1;
    }

    QHash<QString, int> pairSeen;
    QFont edgeFont = painter.font();
    edgeFont.setPointSizeF(8.5);
    const QFontMetricsF edgeMetrics(edgeFont);

    // Draw edges first so nodes cleanly cover endpoints.
    for (const quesail::GraphEdge &edge : doc_.edges) {
        const int si = nodeIdx.value(edge.sourceId, -1);
        const int ti = nodeIdx.value(edge.targetId, -1);
        if (si < 0 || ti < 0)
            continue;
        const quesail::GraphNode &src = doc_.nodes.at(si);
        const quesail::GraphNode &dst = doc_.nodes.at(ti);
        if (!isNodeVisible(src) || !isNodeVisible(dst))
            continue;

        const bool highlighted = activeEdges.contains(edge.id);
        const bool isSelected = (edge.id == selectedEdgeId_);
        QColor stroke = highlighted ? accentHoverCol : edgeBaseCol;
        if (hasFocus && !highlighted)
            stroke.setAlphaF(0.22);
        else if (!highlighted)
            stroke.setAlphaF(0.78);

        const double srcR = nodeRadius(src);
        const double dstR = nodeRadius(dst);
        const QPointF p1(src.x, src.y);
        const QPointF p2(dst.x, dst.y);

        painter.setPen(QPen(stroke, isSelected ? 2.6 : (highlighted ? 2.1 : 1.3)));
        painter.setBrush(Qt::NoBrush);

        if (si == ti) {
            QPainterPath loop;
            const QPointF start(src.x + srcR * 0.55, src.y - srcR * 0.82);
            const QPointF end(src.x - srcR * 0.55, src.y - srcR * 0.82);
            const QPointF c1(src.x + srcR + 28.0, src.y - srcR - 44.0);
            const QPointF c2(src.x - srcR - 28.0, src.y - srcR - 44.0);
            loop.moveTo(start);
            loop.cubicTo(c1, c2, end);
            painter.drawPath(loop);

            const double angle = std::atan2(end.y() - c2.y(), end.x() - c2.x());
            const double arrowLen = highlighted ? 8.5 : 7.0;
            QPolygonF arrow;
            arrow << end
                  << end - QPointF(std::cos(angle - 0.42) * arrowLen, std::sin(angle - 0.42) * arrowLen)
                  << end - QPointF(std::cos(angle + 0.42) * arrowLen, std::sin(angle + 0.42) * arrowLen);
            painter.setBrush(stroke);
            painter.setPen(Qt::NoPen);
            painter.drawPolygon(arrow);

            if (!edge.caption.isEmpty() && renderScale >= 0.45) {
                const QPointF labelPos(src.x, src.y - srcR - 36.0);
                painter.setFont(edgeFont);
                QColor labelCol = highlighted ? textPrimary : textSecondary;
                if (hasFocus && !highlighted)
                    labelCol.setAlphaF(0.32);
                painter.setPen(labelCol);
                const QString text = edgeMetrics.elidedText(edge.caption, Qt::ElideRight, 110);
                painter.drawText(QRectF(labelPos.x() - 60.0, labelPos.y() - 10.0, 120.0, 20.0),
                                 Qt::AlignCenter, text);
            }
            continue;
        }

        const QPointF delta = p2 - p1;
        const double dist = std::hypot(delta.x(), delta.y());
        if (dist <= srcR + dstR + 2.0)
            continue;

        const QString key = edge.sourceId < edge.targetId
            ? edge.sourceId + QChar(0x1f) + edge.targetId
            : edge.targetId + QChar(0x1f) + edge.sourceId;
        const int total = pairTotal.value(key, 1);
        const int slot = pairSeen[key]++;

        QPointF midLabelPos;
        QPointF endPt;
        QPointF tangentDir;

        if (total == 1) {
            const QPointF unit = delta / dist;
            const QPointF startPt = p1 + unit * srcR;
            endPt = p2 - unit * dstR;
            painter.drawLine(startPt, endPt);
            midLabelPos = (startPt + endPt) * 0.5;
            tangentDir = unit;
        } else {
            const QPointF unit = delta / dist;
            const QPointF perp(-unit.y(), unit.x());
            const double dirSign = (edge.sourceId < edge.targetId) ? 1.0 : -1.0;
            const double curveOffset = ((slot - (total - 1) / 2.0) * 34.0) * dirSign;
            const QPointF ctrl = (p1 + p2) * 0.5 + perp * curveOffset;

            const QPointF startDir = ctrl - p1;
            const double startLen = std::max(1.0, std::hypot(startDir.x(), startDir.y()));
            const QPointF startPt = p1 + (startDir / startLen) * srcR;

            const QPointF endDir = p2 - ctrl;
            const double endLen = std::max(1.0, std::hypot(endDir.x(), endDir.y()));
            endPt = p2 - (endDir / endLen) * dstR;
            tangentDir = endDir / endLen;

            QPainterPath curve(startPt);
            curve.quadTo(ctrl, endPt);
            painter.drawPath(curve);
            midLabelPos = quadraticPoint(startPt, ctrl, endPt, 0.5);
        }

        const double angle = std::atan2(tangentDir.y(), tangentDir.x());
        const double arrowLen = highlighted ? 9.0 : 7.0;
        QPolygonF arrow;
        arrow << endPt
              << endPt - QPointF(std::cos(angle - 0.40) * arrowLen, std::sin(angle - 0.40) * arrowLen)
              << endPt - QPointF(std::cos(angle + 0.40) * arrowLen, std::sin(angle + 0.40) * arrowLen);
        painter.setBrush(stroke);
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(arrow);

        if (!edge.caption.isEmpty() && renderScale >= 0.42) {
            painter.setFont(edgeFont);
            const QString text = edgeMetrics.elidedText(edge.caption, Qt::ElideRight, 110);
            const QSizeF textSize = edgeMetrics.size(Qt::TextSingleLine, text);
            const QRectF pillRect(midLabelPos.x() - textSize.width() / 2.0 - 4.0,
                                  midLabelPos.y() - textSize.height() / 2.0 - 1.5,
                                  textSize.width() + 8.0,
                                  textSize.height() + 3.0);
            QColor pillBg = canvasBg;
            pillBg.setAlphaF(hasFocus && !highlighted ? 0.35 : 0.88);
            painter.setBrush(pillBg);
            painter.setPen(Qt::NoPen);
            painter.drawRoundedRect(pillRect, 4.0, 4.0);

            QColor labelCol = highlighted ? textPrimary : textSecondary;
            if (hasFocus && !highlighted)
                labelCol.setAlphaF(0.32);
            painter.setPen(labelCol);
            painter.drawText(pillRect, Qt::AlignCenter, text);
        }
    }

    // Draw nodes on top.
    QFont nodeFont = painter.font();
    nodeFont.setBold(true);
    nodeFont.setPointSizeF(9.5);
    const QFontMetricsF nodeMetrics(nodeFont);

    QFont labelFont = painter.font();
    labelFont.setBold(false);
    labelFont.setPointSizeF(8.0);
    const QFontMetricsF labelMetrics(labelFont);

    for (const quesail::GraphNode &node : doc_.nodes) {
        if (!isNodeVisible(node))
            continue;

        const double r = nodeRadius(node);
        const QPointF center(node.x, node.y);
        const bool isSelected = (node.id == selectedNodeId_);
        const bool isHovered = (node.id == hoveredNodeId_);
        const bool isActive = activeNodes.contains(node.id);
        const double alpha = (hasFocus && !isActive) ? 0.28 : 1.0;

        const QColor nodeAccent = colorForNodeLabels(node.labels, palette, accentCol);
        QColor fill = blendColor(surfaceBg, nodeAccent, isSelected ? 0.26 : (isHovered ? 0.20 : 0.14));
        QColor stroke = isSelected ? accentCol : (isHovered ? accentHoverCol : nodeAccent);
        fill.setAlphaF(alpha);
        stroke.setAlphaF(alpha);

        if (isSelected) {
            QColor halo = accentCol;
            halo.setAlphaF(0.22);
            painter.setPen(Qt::NoPen);
            painter.setBrush(halo);
            painter.drawEllipse(center, r + 6.0, r + 6.0);
        }

        painter.setPen(QPen(stroke, isSelected ? 2.8 : (isActive && hasFocus ? 2.2 : 1.6)));
        painter.setBrush(fill);
        painter.drawEllipse(center, r, r);

        if (renderScale >= 0.28) {
            painter.setFont(nodeFont);
            QColor captionCol = textPrimary;
            captionCol.setAlphaF(alpha);
            painter.setPen(captionCol);
            const QString elidedCaption = nodeMetrics.elidedText(node.caption, Qt::ElideRight, int(r * 1.75));
            painter.drawText(QRectF(center.x() - r + 3.0, center.y() - r + 3.0, (r - 3.0) * 2.0, (r - 3.0) * 2.0),
                             Qt::AlignCenter, elidedCaption);
        }

        if (!node.labels.isEmpty() && renderScale >= 0.5) {
            painter.setFont(labelFont);
            const QString tagText = labelMetrics.elidedText(node.labels.join(QStringLiteral(":")), Qt::ElideRight, 110);
            QColor tagCol = textSecondary;
            tagCol.setAlphaF(alpha);
            painter.setPen(tagCol);
            painter.drawText(QRectF(center.x() - 60.0, center.y() + r + 3.0, 120.0, 16.0),
                             Qt::AlignHCenter | Qt::AlignTop, tagText);
        }
    }

    painter.restore();
}

void GraphCanvasWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!event)
        return;
    switch (event->type()) {
    case QEvent::PaletteChange:
    case QEvent::ApplicationPaletteChange:
    case QEvent::StyleChange:
    case QEvent::LanguageChange:
        update();
        break;
    default:
        break;
    }
}

void GraphCanvasWidget::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (fitted_)
        fitToView();
}

void GraphCanvasWidget::wheelEvent(QWheelEvent *event) {
    if (doc_.nodes.isEmpty()) return;
    if (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd) { event->accept(); return; }
    qreal delta = event->angleDelta().y();
    if (delta == 0.0 && std::abs(event->pixelDelta().y()) >= std::abs(event->pixelDelta().x())) delta = event->pixelDelta().y() * 2.0;
    if (delta == 0.0) { event->accept(); return; }
    const QPointF cursor = wheelPos(event), before = screenToWorld(cursor);
    scale_ = std::clamp(scale_ * std::pow(1.0018, std::clamp(delta, -240.0, 240.0)), 0.12, 4.0);
    origin_ = cursor - before * scale_;
    fitted_ = false;
    update(); emit zoomChanged(scale_);
    event->accept();
}

void GraphCanvasWidget::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        const QPointF pos = mousePos(event);
        pressMousePos_ = pos;
        lastMousePos_ = pos;
        movedDuringPress_ = false;
        draggedNodeIndex_ = hitTestNode(pos);
        panning_ = (draggedNodeIndex_ < 0);
        if (draggedNodeIndex_ >= 0) {
            selectedNodeId_ = doc_.nodes.at(draggedNodeIndex_).id;
            selectedEdgeId_.clear();
            emit selectionChanged();
            update();
        }
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void GraphCanvasWidget::mouseMoveEvent(QMouseEvent *event) {
    const QPointF pos = mousePos(event);
    if (event->buttons() & Qt::LeftButton) {
        if (QLineF(pressMousePos_, pos).length() > 3.0)
            movedDuringPress_ = true;
        if (draggedNodeIndex_ >= 0 && draggedNodeIndex_ < doc_.nodes.size()) {
            const QPointF worldPt = screenToWorld(pos);
            doc_.nodes[draggedNodeIndex_].x = worldPt.x();
            doc_.nodes[draggedNodeIndex_].y = worldPt.y();
            fitted_ = false;
            update();
        } else if (panning_) {
            origin_ += (pos - lastMousePos_);
            fitted_ = false;
            update();
        }
        lastMousePos_ = pos;
        event->accept();
        return;
    }

    const int hoverIdx = hitTestNode(pos);
    const QString nextHover = (hoverIdx >= 0) ? doc_.nodes.at(hoverIdx).id : QString();
    if (nextHover != hoveredNodeId_) {
        hoveredNodeId_ = nextHover;
        setCursor(hoverIdx >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void GraphCanvasWidget::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        const QPointF pos = mousePos(event);
        const bool wasDraggingNode = (draggedNodeIndex_ >= 0);
        draggedNodeIndex_ = -1;
        panning_ = false;
        if (!movedDuringPress_ && !wasDraggingNode) {
            const int nodeIdx = hitTestNode(pos);
            if (nodeIdx >= 0) {
                selectNode(doc_.nodes.at(nodeIdx).id);
            } else {
                const int edgeIdx = hitTestEdge(pos);
                if (edgeIdx >= 0)
                    selectEdge(doc_.edges.at(edgeIdx).id);
                else
                    clearSelection();
            }
        }
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void GraphCanvasWidget::mouseDoubleClickEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        const int nodeIdx = hitTestNode(mousePos(event));
        if (nodeIdx >= 0) {
            const quesail::GraphNode &node = doc_.nodes.at(nodeIdx);
            emit nodeExpandRequested(node.id, node.labels);
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

// ============================================================================
// GraphWorkbenchPane
// ============================================================================

GraphWorkbenchPane::GraphWorkbenchPane(const quesail::ConnectionProfile &profile,
                                       quesail::QueryService &service,
                                       ResolveProfile resolveProfile,
                                       std::function<void(const QString &)> openQueryDraft,
                                       QWidget *parent)
    : WorkspacePane(parent),
      service_(&service),
      resolveProfile_(std::move(resolveProfile)),
      openQueryDraft_(std::move(openQueryDraft)),
      sessionId_(QuerySessionController::createLocalResultSessionId()),
      driver_(profile.driver),
      readOnly_(profile.readOnly),
      connectionName_(profile.name) {
    profileId = profile.id;
    database = profile.database;
    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("graphWorkbenchPane"));

    setupUi();

    if (service_) {
        connect(service_, &quesail::QueryService::completed,
                this, &GraphWorkbenchPane::handleOutcome);
    }
    bindThemeRefresh(this, [this] { refreshThemeStyles(); });

    populateDatabaseChoices(database.isEmpty() ? QStringList{} : QStringList{database}, database);
    loadTemplates();

    if (queryEditor_ && queryEditor_->toPlainText().trimmed().isEmpty() && templateSelect_->count() > 0) {
        queryEditor_->setPlainText(templateSelect_->itemData(0).toString());
    }

    refreshThemeStyles();
    updateControls();
}

GraphWorkbenchPane::~GraphWorkbenchPane() {
    disconnect();
}

void GraphWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    // Header row
    auto *header = new QHBoxLayout;
    compactToolbarRow(header, 0, 0, 0);
    titleLabel_ = new QLabel(connectionName_.isEmpty() ? quesail::databaseKindName(driver_) : connectionName_);
    titleLabel_->setProperty("i18nSkip", true);
    quesail::ui::applyRelativeFont(titleLabel_, 1, true);
    header->addWidget(titleLabel_);

    engineBadge_ = new QLabel(quesail::databaseKindName(driver_));
    engineBadge_->setObjectName(QStringLiteral("graphEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    header->addWidget(engineBadge_);

    readOnlyBadge_ = new QLabel(quesail::trText(QStringLiteral("只读连接")), this);
    readOnlyBadge_->setObjectName(QStringLiteral("graphReadOnlyBadge"));
    header->addWidget(readOnlyBadge_);
    readOnlyBadge_->setVisible(readOnly_);

    countsBadge_ = new QLabel(quesail::trText(QStringLiteral("节点 0 · 边 0")));
    countsBadge_->setObjectName(QStringLiteral("graphCountsBadge"));
    header->addWidget(countsBadge_);

    truncatedBadge_ = new QLabel(quesail::trText(QStringLiteral("结果已截断")));
    truncatedBadge_->setObjectName(QStringLiteral("graphTruncatedBadge"));
    truncatedBadge_->setVisible(false);
    header->addWidget(truncatedBadge_);

    header->addStretch(1);

    openInQueryTabBtn_ = new Button(quesail::trText(QStringLiteral("在查询标签页打开")),
                                    QStringLiteral("graphOpenQueryTabBtn"), Icon::Query);
    connect(openInQueryTabBtn_, &QToolButton::clicked, this, [this] {
        if (openQueryDraft_ && queryEditor_)
            openQueryDraft_(queryEditor_->toPlainText());
    });
    header->addWidget(openInQueryTabBtn_);
    root->addLayout(header);

    // Query control toolbar
    auto *queryBar = new QHBoxLayout;
    compactToolbarRow(queryBar, 0, 0, 0);

    auto *dbLabel = new QLabel(driver_ == quesail::DatabaseKind::NebulaGraph
                                   ? quesail::trText(QStringLiteral("图空间"))
                                   : quesail::trText(QStringLiteral("数据库")));
    queryBar->addWidget(dbLabel);

    databaseSelect_ = new Select;
    databaseSelect_->setObjectName(QStringLiteral("graphDatabaseSelect"));
    databaseSelect_->setEditable(true);
    databaseSelect_->setMinimumWidth(140);
    queryBar->addWidget(databaseSelect_);

    queryBar->addWidget(new QLabel(quesail::trText(QStringLiteral("查询模板"))));
    templateSelect_ = new Select;
    templateSelect_->setObjectName(QStringLiteral("graphTemplateSelect"));
    templateSelect_->setMinimumWidth(160);
    queryBar->addWidget(templateSelect_);

    runBtn_ = new Button(quesail::trText(QStringLiteral("运行查询")), QStringLiteral("runQuery"), Icon::Run);
    stopBtn_ = new Button(quesail::trText(QStringLiteral("停止")), QStringLiteral("stopQuery"), Icon::Stop);
    formatBtn_ = new Button(quesail::trText(QStringLiteral("格式化")), QStringLiteral("graphFormatBtn"), Icon::Format);

    queryBar->addWidget(runBtn_);
    queryBar->addWidget(stopBtn_);
    queryBar->addWidget(formatBtn_);
    queryBar->addStretch(1);
    root->addLayout(queryBar);

    // Main vertical splitter: query editor above, 3-mode result area below.
    auto *mainSplitter = new QSplitter(Qt::Vertical);
    mainSplitter->setObjectName(QStringLiteral("graphMainSplitter"));

    queryEditor_ = new SqlEditor;
    queryEditor_->setObjectName(QStringLiteral("graphQueryEditor"));
    queryEditor_->setDiagnosticContext(driver_);
    queryEditor_->setMinimumHeight(72);
    queryEditor_->setMaximumHeight(220);
    mainSplitter->addWidget(queryEditor_);

    resultTabs_ = new QTabWidget;
    resultTabs_->setObjectName(QStringLiteral("graphResultTabs"));
    resultTabs_->addTab(buildGraphTab(), quesail::trText(QStringLiteral("图谱视图")));
    resultTabs_->addTab(buildTableTab(), quesail::trText(QStringLiteral("表格视图")));
    resultTabs_->addTab(buildJsonTab(), quesail::trText(QStringLiteral("JSON 视图")));
    mainSplitter->addWidget(resultTabs_);
    mainSplitter->setStretchFactor(0, 1);
    mainSplitter->setStretchFactor(1, 4);
    mainSplitter->setSizes({105, 520});
    root->addWidget(mainSplitter, 1);

    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")));
    statusLabel_->setObjectName(QStringLiteral("graphWorkbenchStatus"));
    root->addWidget(statusLabel_);

    connect(databaseSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        database = currentDatabase();
        if (!suppressingDatabaseRun_)
            loadTemplates();
    });
    connect(templateSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (suppressingTemplateApply_ || idx < 0 || !queryEditor_)
            return;
        const QString sql = templateSelect_->itemData(idx).toString();
        if (!sql.isEmpty())
            queryEditor_->setPlainText(sql);
    });
    connect(runBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::runQuery);
    connect(stopBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::stopQuery);
    connect(formatBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::formatQuery);

    auto *runShortcut = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Return), queryEditor_);
    runShortcut->setContext(Qt::WidgetShortcut);
    connect(runShortcut, &QShortcut::activated, this, &GraphWorkbenchPane::runQuery);
}

QWidget *GraphWorkbenchPane::buildGraphTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->setSpacing(6);

    auto *toolbar = new QHBoxLayout;
    compactToolbarRow(toolbar, 0, 0, 0);

    toolbar->addWidget(new QLabel(quesail::trText(QStringLiteral("布局"))));
    layoutSelect_ = new Select;
    layoutSelect_->setObjectName(QStringLiteral("graphLayoutSelect"));
    layoutSelect_->addItem(quesail::graphLayoutModeLabel(quesail::GraphLayoutMode::ForceDirected),
                           quesail::graphLayoutModeKey(quesail::GraphLayoutMode::ForceDirected));
    layoutSelect_->addItem(quesail::graphLayoutModeLabel(quesail::GraphLayoutMode::Circular),
                           quesail::graphLayoutModeKey(quesail::GraphLayoutMode::Circular));
    layoutSelect_->addItem(quesail::graphLayoutModeLabel(quesail::GraphLayoutMode::Hierarchical),
                           quesail::graphLayoutModeKey(quesail::GraphLayoutMode::Hierarchical));
    toolbar->addWidget(layoutSelect_);

    fitBtn_ = new Button(quesail::trText(QStringLiteral("适应画布")), QStringLiteral("graphFitBtn"), Icon::Focus);
    zoomInBtn_ = new Button(quesail::trText(QStringLiteral("放大")), QStringLiteral("graphZoomInBtn"), Icon::Add);
    zoomOutBtn_ = new Button(quesail::trText(QStringLiteral("缩小")), QStringLiteral("graphZoomOutBtn"), Icon::Remove);
    exportPngBtn_ = new Button(quesail::trText(QStringLiteral("导出 PNG")), QStringLiteral("graphExportPngBtn"), Icon::Export);
    exportSvgBtn_ = new Button(quesail::trText(QStringLiteral("导出 SVG")), QStringLiteral("graphExportSvgBtn"), Icon::Export);
    exportJsonBtn_ = new Button(quesail::trText(QStringLiteral("导出 JSON")), QStringLiteral("graphExportJsonBtn"), Icon::Export);

    toolbar->addWidget(fitBtn_);
    toolbar->addWidget(zoomInBtn_);
    toolbar->addWidget(zoomOutBtn_);
    toolbar->addWidget(exportPngBtn_);
    toolbar->addWidget(exportSvgBtn_);
    toolbar->addWidget(exportJsonBtn_);
    toolbar->addStretch(1);
    layout->addLayout(toolbar);

    // Label filter bar
    labelFilterScroll_ = new QScrollArea;
    labelFilterScroll_->setObjectName(QStringLiteral("graphLabelFilterScroll"));
    labelFilterScroll_->setWidgetResizable(true);
    labelFilterScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    labelFilterScroll_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    labelFilterScroll_->setFixedHeight(34);
    labelFilterScroll_->setFrameShape(QFrame::NoFrame);
    labelFilterScroll_->setVisible(false);

    labelFilterHost_ = new QWidget;
    labelFilterHost_->setObjectName(QStringLiteral("graphLabelFilterHost"));
    labelFilterLayout_ = new QHBoxLayout(labelFilterHost_);
    labelFilterLayout_->setContentsMargins(0, 2, 0, 2);
    labelFilterLayout_->setSpacing(4);
    labelFilterLayout_->addStretch(1);
    labelFilterScroll_->setWidget(labelFilterHost_);
    layout->addWidget(labelFilterScroll_);

    // Canvas + Right Inspector Drawer
    graphSplitter_ = new QSplitter(Qt::Horizontal);
    graphSplitter_->setObjectName(QStringLiteral("graphCanvasSplitter"));

    canvas_ = new GraphCanvasWidget;
    graphSplitter_->addWidget(canvas_);

    inspectorPanel_ = new QFrame;
    inspectorPanel_->setObjectName(QStringLiteral("graphInspectorPanel"));
    inspectorPanel_->setMinimumWidth(240);
    auto *inspLayout = new QVBoxLayout(inspectorPanel_);
    inspLayout->setContentsMargins(10, 8, 10, 8);
    inspLayout->setSpacing(6);

    inspectorTitleLabel_ = new QLabel(quesail::trText(QStringLiteral("属性检查器")));
    inspectorTitleLabel_->setObjectName(QStringLiteral("graphInspectorTitle"));
    QFont titleFont = inspectorTitleLabel_->font();
    titleFont.setBold(true);
    inspectorTitleLabel_->setFont(titleFont);
    inspLayout->addWidget(inspectorTitleLabel_);

    inspectorSubtitleLabel_ = new QLabel(quesail::trText(QStringLiteral("点击图谱中的节点或边查看详情")));
    inspectorSubtitleLabel_->setObjectName(QStringLiteral("graphInspectorSubtitle"));
    inspectorSubtitleLabel_->setWordWrap(true);
    inspLayout->addWidget(inspectorSubtitleLabel_);

    auto *inspActions = new QHBoxLayout;
    compactToolbarRow(inspActions, 0, 0, 0);
    copyIdBtn_ = new Button(quesail::trText(QStringLiteral("复制 ID")), QStringLiteral("graphCopyIdBtn"), Icon::Copy);
    copyJsonBtn_ = new Button(quesail::trText(QStringLiteral("复制 JSON")), QStringLiteral("graphCopyJsonBtn"), Icon::Copy);
    expandNeighborsBtn_ = new Button(quesail::trText(QStringLiteral("展开邻接节点")),
                                     QStringLiteral("graphExpandNeighborsBtn"), Icon::Network);
    inspActions->addWidget(copyIdBtn_);
    inspActions->addWidget(copyJsonBtn_);
    inspActions->addWidget(expandNeighborsBtn_);
    inspActions->addStretch(1);
    inspLayout->addLayout(inspActions);

    inspectorTable_ = makeReadOnlyTable({QStringLiteral("属性"), QStringLiteral("值")});
    inspectorTable_->setObjectName(QStringLiteral("graphInspectorTable"));
    inspLayout->addWidget(inspectorTable_, 1);

    graphSplitter_->addWidget(inspectorPanel_);
    graphSplitter_->setStretchFactor(0, 3);
    graphSplitter_->setStretchFactor(1, 1);
    graphSplitter_->setSizes({700, 290});
    layout->addWidget(graphSplitter_, 1);

    connect(layoutSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0 || !canvas_)
            return;
        const auto mode = quesail::graphLayoutModeFromKey(layoutSelect_->itemData(idx).toString());
        canvas_->setLayoutMode(mode);
        doc_ = canvas_->document();
        updateJsonView();
    });
    connect(fitBtn_, &QToolButton::clicked, canvas_, &GraphCanvasWidget::fitToView);
    connect(zoomInBtn_, &QToolButton::clicked, canvas_, &GraphCanvasWidget::zoomIn);
    connect(zoomOutBtn_, &QToolButton::clicked, canvas_, &GraphCanvasWidget::zoomOut);
    connect(exportPngBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::exportPng);
    connect(exportSvgBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::exportSvg);
    connect(exportJsonBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::exportJson);
    connect(copyIdBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::copySelectedId);
    connect(copyJsonBtn_, &QToolButton::clicked, this, &GraphWorkbenchPane::copySelectedJson);
    connect(expandNeighborsBtn_, &QToolButton::clicked, this, [this] {
        if (!canvas_ || canvas_->selectedNodeId().isEmpty())
            return;
        const int idx = doc_.findNodeIndex(canvas_->selectedNodeId());
        const QStringList labels = (idx >= 0) ? doc_.nodes.at(idx).labels : QStringList{};
        expandNodeNeighbors(canvas_->selectedNodeId(), labels);
    });
    connect(canvas_, &GraphCanvasWidget::selectionChanged, this, [this] {
        updateInspector();
        updateControls();
    });
    connect(canvas_, &GraphCanvasWidget::nodeExpandRequested,
            this, &GraphWorkbenchPane::expandNodeNeighbors);

    return page;
}

QWidget *GraphWorkbenchPane::buildTableTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->setSpacing(6);

    resultTable_ = makeReadOnlyTable({QStringLiteral("列")});
    resultTable_->setObjectName(QStringLiteral("graphResultTable"));
    layout->addWidget(resultTable_, 1);
    return page;
}

QWidget *GraphWorkbenchPane::buildJsonTab() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 6, 0, 0);
    layout->setSpacing(6);

    auto *bar = new QHBoxLayout;
    compactToolbarRow(bar, 0, 0, 0);
    copyJsonViewBtn_ = new Button(quesail::trText(QStringLiteral("复制 JSON")),
                                  QStringLiteral("graphCopyJsonViewBtn"), Icon::Copy);
    bar->addWidget(copyJsonViewBtn_);
    bar->addStretch(1);
    layout->addLayout(bar);

    jsonViewEditor_ = new SqlEditor;
    jsonViewEditor_->setObjectName(QStringLiteral("graphJsonViewEditor"));
    jsonViewEditor_->setDiagnosticContext(quesail::DatabaseKind::Elasticsearch);
    jsonViewEditor_->setReadOnly(true);
    layout->addWidget(jsonViewEditor_, 1);

    connect(copyJsonViewBtn_, &QToolButton::clicked, this, [this] {
        if (!jsonViewEditor_)
            return;
        if (auto *clip = QApplication::clipboard())
            clip->setText(jsonViewEditor_->toPlainText());
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("已复制 JSON 结果")));
    });

    return page;
}

QString GraphWorkbenchPane::currentDatabase() const {
    if (!databaseSelect_)
        return database;
    const QString text = databaseSelect_->currentText().trimmed();
    return text.isEmpty() ? database : text;
}

void GraphWorkbenchPane::populateDatabaseChoices(const QStringList &items, const QString &selectDb) {
    if (!databaseSelect_)
        return;
    const QSignalBlocker blocker(databaseSelect_);
    const QString previous = selectDb.isEmpty() ? currentDatabase() : selectDb;
    databaseSelect_->clear();
    QStringList unique;
    for (const QString &item : items) {
        const QString trimmed = item.trimmed();
        if (!trimmed.isEmpty() && !unique.contains(trimmed))
            unique.append(trimmed);
    }
    if (!previous.isEmpty() && !unique.contains(previous))
        unique.prepend(previous);
    for (const QString &item : unique)
        databaseSelect_->addItem(item, item);
    if (!previous.isEmpty())
        databaseSelect_->setCurrentText(previous);
    database = currentDatabase();
}

void GraphWorkbenchPane::loadTemplates() {
    if (!templateSelect_)
        return;
    const QSignalBlocker blocker(templateSelect_);
    suppressingTemplateApply_ = true;
    const QString prevId = templateSelect_->currentData().toString();
    templateSelect_->clear();
    const auto templates = quesail::graphQueryTemplates(driver_, currentDatabase());
    for (const auto &tpl : templates) {
        templateSelect_->addItem(tpl.title, tpl.query);
        const int idx = templateSelect_->count() - 1;
        templateSelect_->setItemData(idx, tpl.description, Qt::ToolTipRole);
    }
    if (!prevId.isEmpty()) {
        const int found = templateSelect_->findData(prevId);
        if (found >= 0)
            templateSelect_->setCurrentIndex(found);
    }
    suppressingTemplateApply_ = false;
}

void GraphWorkbenchPane::openDatabase(const QString &databaseName, bool loadSample) {
    const QString trimmed = databaseName.trimmed();
    if (!trimmed.isEmpty()) {
        suppressingDatabaseRun_ = true;
        populateDatabaseChoices(QStringList{trimmed}, trimmed);
        suppressingDatabaseRun_ = false;
        loadTemplates();
    }
    if (!databasesLoaded_ && service_) {
        databasesLoaded_ = true;
        const QString listQuery = (driver_ == quesail::DatabaseKind::NebulaGraph)
            ? QStringLiteral("SHOW SPACES")
            : QStringLiteral("SHOW DATABASES");
        enqueueTask(TaskKind::ListDatabases, QString(), listQuery);
    }
    if (loadSample) {
        if (queryEditor_ && queryEditor_->toPlainText().trimmed().isEmpty() && templateSelect_ && templateSelect_->count() > 0)
            queryEditor_->setPlainText(templateSelect_->itemData(0).toString());
        runQuery();
    }
}

void GraphWorkbenchPane::setInitialQuery(const QString &query, const QString &databaseName, bool autoRun) {
    if (!databaseName.trimmed().isEmpty()) {
        suppressingDatabaseRun_ = true;
        populateDatabaseChoices(QStringList{databaseName.trimmed()}, databaseName.trimmed());
        suppressingDatabaseRun_ = false;
    }
    if (queryEditor_ && !query.trimmed().isEmpty())
        queryEditor_->setPlainText(query);
    if (autoRun)
        runQuery();
}

void GraphWorkbenchPane::runQuery() {
    if (!queryEditor_)
        return;
    const QString sql = queryEditor_->toPlainText().trimmed();
    if (sql.isEmpty()) {
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("请输入 Cypher 或 nGQL 查询语句")));
        return;
    }
    enqueueTask(TaskKind::RunQuery, currentDatabase(), sql);
}

void GraphWorkbenchPane::stopQuery() {
    queue_.clear();
    if (activeTask_ && service_) {
        service_->cancelQuery(profileId, activeTask_->database, sessionId_);
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("正在停止查询")));
    }
    updateControls();
}

void GraphWorkbenchPane::formatQuery() {
    if (!queryEditor_)
        return;
    const QString formatted = quesail::formatGraphQuery(driver_, queryEditor_->toPlainText());
    if (!formatted.isEmpty())
        queryEditor_->setPlainText(formatted);
}

void GraphWorkbenchPane::expandNodeNeighbors(const QString &nodeId, const QStringList &labels) {
    const QString query = quesail::buildExpandNeighborsQuery(driver_, nodeId, labels, 50);
    if (query.isEmpty())
        return;
    enqueueTask(TaskKind::ExpandNeighbors, currentDatabase(), query);
}

void GraphWorkbenchPane::enqueueTask(TaskKind kind, const QString &databaseName, const QString &query) {
    queue_.enqueue({kind, databaseName, query, requestGeneration_});
    pumpQueue();
}

void GraphWorkbenchPane::pumpQueue() {
    if (activeTask_ || queue_.isEmpty() || !service_) {
        updateControls();
        return;
    }
    auto profile = resolveProfile_ ? resolveProfile_() : std::nullopt;
    if (!profile) {
        queue_.clear();
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("无法解析连接配置，请重新连接")));
        updateControls();
        return;
    }
    const QueuedTask task = queue_.dequeue();
    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }
    if (!task.database.isEmpty())
        profile->database = task.database;
    profile->readOnly |= readOnly_;

    quesail::QueryExecutionOptions options;
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    limits.maxRows = 500;
    limits.maxCellBytes = 256 * 1024;
    limits.maxBytes = 8 * 1024 * 1024;

    if (!service_->run(*profile, task.query, limits, options)) {
        queue_.prepend(task);
        if (statusLabel_)
            statusLabel_->setText(quesail::trText(QStringLiteral("查询通道正忙，等待重试")));
        updateControls();
        return;
    }
    openedDatabases_.insert(profile->database);
    activeTask_ = task;
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("正在执行图查询")));
    updateControls();
}

void GraphWorkbenchPane::handleOutcome(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId != sessionId_ || !activeTask_)
        return;
    const QueuedTask task = *activeTask_;
    activeTask_.reset();

    if (task.generation != requestGeneration_) {
        pumpQueue();
        return;
    }

    if (outcome.result.cancelled || !outcome.result.error.isEmpty()) {
        if (task.kind != TaskKind::ListDatabases && statusLabel_) {
            statusLabel_->setText(outcome.result.cancelled
                ? quesail::trText(QStringLiteral("操作已取消"))
                : outcome.result.error);
        }
        pumpQueue();
        return;
    }

    if (task.kind == TaskKind::ListDatabases) {
        QStringList dbs;
        for (const auto &row : outcome.result.rows) {
            const QString name = row.value(0).toString().trimmed();
            if (!name.isEmpty())
                dbs.append(name);
        }
        if (!dbs.isEmpty())
            populateDatabaseChoices(dbs, currentDatabase());
        pumpQueue();
        return;
    }

    applyQueryResult(outcome.result, task.kind == TaskKind::ExpandNeighbors);
    if (statusLabel_) {
        statusLabel_->setText(quesail::trText(QStringLiteral("就绪 · 耗时 %1 ms · 节点 %2 · 边 %3"))
                                  .arg(outcome.result.elapsedMs)
                                  .arg(doc_.nodes.size())
                                  .arg(doc_.edges.size()));
    }
    pumpQueue();
}

void GraphWorkbenchPane::setGraphDocument(const quesail::GraphDocument &doc) {
    doc_ = doc;
    if (canvas_) {
        canvas_->setGraph(doc_, true);
        doc_ = canvas_->document();
    }
    rebuildLabelFilters();
    updateSummaryBadges();
    updateInspector();
    updateJsonView();
    updateControls();
}

void GraphWorkbenchPane::applyQueryResult(const quesail::QueryResult &result, bool mergeNeighbors) {
    lastResult_ = result;
    populateResultTable(result);

    quesail::GraphDocument extracted = quesail::extractGraphFromQueryResult(result, driver_);
    if (mergeNeighbors && !doc_.isEmpty()) {
        quesail::mergeGraphDocuments(doc_, extracted);
    } else {
        doc_ = std::move(extracted);
    }

    if (canvas_) {
        canvas_->setGraph(doc_, true);
        doc_ = canvas_->document();
    }

    rebuildLabelFilters();
    updateSummaryBadges();
    updateInspector();
    updateJsonView();
    updateControls();
}

void GraphWorkbenchPane::populateResultTable(const quesail::QueryResult &result) {
    if (!resultTable_)
        return;
    resultTable_->setRowCount(0);
    const int colCount = result.columns.size();
    if (colCount <= 0) {
        resultTable_->setColumnCount(1);
        resultTable_->setHorizontalHeaderLabels({quesail::trText(QStringLiteral("结果"))});
        return;
    }
    resultTable_->setColumnCount(colCount);
    resultTable_->setHorizontalHeaderLabels(result.columns);
    const int rowCount = std::min(static_cast<int>(result.rows.size()), quesail::kMaxGraphNodes);
    for (int r = 0; r < rowCount; ++r) {
        resultTable_->insertRow(r);
        const auto &row = result.rows.at(r);
        for (int c = 0; c < colCount; ++c) {
            auto *item = new QTableWidgetItem(formatVariantText(row.value(c)));
            resultTable_->setItem(r, c, item);
        }
    }
}

void GraphWorkbenchPane::updateJsonView() {
    if (!jsonViewEditor_)
        return;
    QJsonObject payload = doc_.toJson();
    if (doc_.isEmpty() && !lastResult_.columns.isEmpty()) {
        QJsonArray rowsArr;
        const int cap = std::min(static_cast<int>(lastResult_.rows.size()), quesail::kMaxGraphNodes);
        for (int r = 0; r < cap; ++r) {
            QJsonObject rowObj;
            const auto &row = lastResult_.rows.at(r);
            for (int c = 0; c < lastResult_.columns.size(); ++c) {
                rowObj.insert(lastResult_.columns.at(c), QJsonValue::fromVariant(row.value(c)));
            }
            rowsArr.append(rowObj);
        }
        payload.insert(QStringLiteral("tabularRows"), rowsArr);
    }
    jsonViewEditor_->setPlainText(QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Indented)));
}

void GraphWorkbenchPane::updateSummaryBadges() {
    if (countsBadge_) {
        countsBadge_->setText(quesail::trText(QStringLiteral("节点 %1 · 边 %2"))
                                  .arg(doc_.nodes.size())
                                  .arg(doc_.edges.size()));
    }
    if (truncatedBadge_)
        truncatedBadge_->setVisible(doc_.truncated);
}

void GraphWorkbenchPane::rebuildLabelFilters() {
    if (!labelFilterLayout_ || !labelFilterScroll_ || !labelFilterHost_)
        return;

    for (auto *btn : std::as_const(labelFilterButtons_)) {
        labelFilterLayout_->removeWidget(btn);
        btn->deleteLater();
    }
    labelFilterButtons_.clear();

    if (doc_.nodes.isEmpty()) {
        labelFilterScroll_->setVisible(false);
        return;
    }

    QHash<QString, int> counts;
    int unlabeledCount = 0;
    for (const auto &node : std::as_const(doc_.nodes)) {
        if (node.labels.isEmpty()) {
            ++unlabeledCount;
        } else {
            for (const QString &lbl : node.labels)
                counts[lbl] += 1;
        }
    }

    QSet<QString> hidden = canvas_ ? canvas_->hiddenLabels() : QSet<QString>{};
    const auto addPill = [&](const QString &key, const QString &display, int count) {
        auto *pill = new Button(QStringLiteral("%1 (%2)").arg(display).arg(count),
                                QStringLiteral("graphLabelFilterPill"), labelFilterHost_);
        pill->setCheckable(true);
        pill->setChecked(!hidden.contains(key));
        pill->setProperty("graphLabelKey", key);
        pill->setProperty("i18nSkip", true);
        connect(pill, &QToolButton::toggled, this, [this, key](bool checked) {
            if (!canvas_)
                return;
            QSet<QString> nextHidden = canvas_->hiddenLabels();
            if (checked)
                nextHidden.remove(key);
            else
                nextHidden.insert(key);
            canvas_->setHiddenLabels(nextHidden);
        });
        labelFilterLayout_->insertWidget(labelFilterLayout_->count() - 1, pill);
        labelFilterButtons_.append(pill);
    };

    for (const QString &lbl : std::as_const(doc_.availableLabels))
        addPill(lbl, lbl, counts.value(lbl, 0));
    if (unlabeledCount > 0)
        addPill(unlabeledFilterKey(), quesail::trText(QStringLiteral("未标记")), unlabeledCount);

    labelFilterScroll_->setVisible(!labelFilterButtons_.isEmpty());
}

void GraphWorkbenchPane::updateInspector() {
    if (!inspectorTitleLabel_ || !inspectorSubtitleLabel_ || !inspectorTable_)
        return;

    inspectorTable_->setRowCount(0);
    if (!canvas_)
        return;

    const QString nodeId = canvas_->selectedNodeId();
    if (!nodeId.isEmpty()) {
        const int idx = doc_.findNodeIndex(nodeId);
        if (idx >= 0) {
            const quesail::GraphNode &node = doc_.nodes.at(idx);
            inspectorTitleLabel_->setText(node.caption);
            inspectorSubtitleLabel_->setText(quesail::trText(QStringLiteral("节点 · 标签: %1 · 度: %2"))
                                                 .arg(node.labels.isEmpty()
                                                          ? quesail::trText(QStringLiteral("无"))
                                                          : node.labels.join(QStringLiteral(", ")))
                                                 .arg(node.degree));
            auto addRow = [&](const QString &key, const QString &val) {
                const int r = inspectorTable_->rowCount();
                inspectorTable_->insertRow(r);
                inspectorTable_->setItem(r, 0, new QTableWidgetItem(key));
                inspectorTable_->setItem(r, 1, new QTableWidgetItem(val));
            };
            addRow(quesail::trText(QStringLiteral("节点 ID")), node.id);
            if (!node.labels.isEmpty())
                addRow(quesail::trText(QStringLiteral("标签")), node.labels.join(QStringLiteral(", ")));
            for (auto it = node.properties.constBegin(); it != node.properties.constEnd(); ++it)
                addRow(it.key(), formatVariantText(it.value()));
            return;
        }
    }

    const QString edgeId = canvas_->selectedEdgeId();
    if (!edgeId.isEmpty()) {
        const int idx = doc_.findEdgeIndex(edgeId);
        if (idx >= 0) {
            const quesail::GraphEdge &edge = doc_.edges.at(idx);
            inspectorTitleLabel_->setText(edge.caption);
            inspectorSubtitleLabel_->setText(quesail::trText(QStringLiteral("关系 · %1 -> %2"))
                                                 .arg(edge.sourceId, edge.targetId));
            auto addRow = [&](const QString &key, const QString &val) {
                const int r = inspectorTable_->rowCount();
                inspectorTable_->insertRow(r);
                inspectorTable_->setItem(r, 0, new QTableWidgetItem(key));
                inspectorTable_->setItem(r, 1, new QTableWidgetItem(val));
            };
            addRow(quesail::trText(QStringLiteral("关系 ID")), edge.id);
            addRow(quesail::trText(QStringLiteral("类型")), edge.type);
            addRow(quesail::trText(QStringLiteral("起点")), edge.sourceId);
            addRow(quesail::trText(QStringLiteral("终点")), edge.targetId);
            for (auto it = edge.properties.constBegin(); it != edge.properties.constEnd(); ++it)
                addRow(it.key(), formatVariantText(it.value()));
            return;
        }
    }

    inspectorTitleLabel_->setText(quesail::trText(QStringLiteral("属性检查器")));
    inspectorSubtitleLabel_->setText(doc_.isEmpty()
                                         ? quesail::trText(QStringLiteral("点击图谱中的节点或边查看详情"))
                                         : quesail::trText(QStringLiteral("当前共 %1 个节点、%2 条边"))
                                               .arg(doc_.nodes.size())
                                               .arg(doc_.edges.size()));
}

void GraphWorkbenchPane::copySelectedId() {
    if (!canvas_)
        return;
    const QString id = !canvas_->selectedNodeId().isEmpty()
        ? canvas_->selectedNodeId()
        : canvas_->selectedEdgeId();
    if (id.isEmpty())
        return;
    if (auto *clip = QApplication::clipboard())
        clip->setText(id);
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制对象 ID：%1")).arg(id));
}

void GraphWorkbenchPane::copySelectedJson() {
    if (!canvas_)
        return;
    QJsonObject obj;
    if (!canvas_->selectedNodeId().isEmpty()) {
        const int idx = doc_.findNodeIndex(canvas_->selectedNodeId());
        if (idx >= 0) {
            const auto &node = doc_.nodes.at(idx);
            obj = QJsonObject{
                {QStringLiteral("id"), node.id},
                {QStringLiteral("labels"), QJsonArray::fromStringList(node.labels)},
                {QStringLiteral("caption"), node.caption},
                {QStringLiteral("properties"), QJsonObject::fromVariantMap(node.properties)}
            };
        }
    } else if (!canvas_->selectedEdgeId().isEmpty()) {
        const int idx = doc_.findEdgeIndex(canvas_->selectedEdgeId());
        if (idx >= 0) {
            const auto &edge = doc_.edges.at(idx);
            obj = QJsonObject{
                {QStringLiteral("id"), edge.id},
                {QStringLiteral("type"), edge.type},
                {QStringLiteral("source"), edge.sourceId},
                {QStringLiteral("target"), edge.targetId},
                {QStringLiteral("properties"), QJsonObject::fromVariantMap(edge.properties)}
            };
        }
    }
    if (obj.isEmpty())
        return;
    if (auto *clip = QApplication::clipboard())
        clip->setText(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制选中对象 JSON")));
}

void GraphWorkbenchPane::exportPng() {
    if (!canvas_ || doc_.nodes.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出图谱为 PNG")),
        QStringLiteral("graph.png"),
        quesail::trText(QStringLiteral("PNG 图片 (*.png)")));
    if (path.isEmpty())
        return;
    const QImage image = canvas_->renderPng(QSize(1600, 1080));
    if (!image.save(path, "PNG")) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")),
                               quesail::trText(QStringLiteral("无法写入 PNG 文件。")));
        return;
    }
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已导出 PNG：%1")).arg(path));
}

void GraphWorkbenchPane::exportSvg() {
    if (!canvas_ || doc_.nodes.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出图谱为 SVG")),
        QStringLiteral("graph.svg"),
        quesail::trText(QStringLiteral("SVG 矢量图 (*.svg)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    const QByteArray bytes = canvas_->exportSvgBytes();
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已导出 SVG：%1")).arg(path));
}

void GraphWorkbenchPane::exportJson() {
    if (doc_.isEmpty())
        return;
    const QString path = QFileDialog::getSaveFileName(
        this,
        quesail::trText(QStringLiteral("导出图谱为 JSON")),
        QStringLiteral("graph.json"),
        quesail::trText(QStringLiteral("JSON 文件 (*.json)")));
    if (path.isEmpty())
        return;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    const QByteArray bytes = QJsonDocument(doc_.toJson()).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        MessageDialog::warning(this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已导出 JSON：%1")).arg(path));
}

void GraphWorkbenchPane::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(
            "QLabel#graphEngineBadge { background:%1; color:%2; border:1px solid %3; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QLabel#graphReadOnlyBadge { background:%4; color:%5; border:1px solid %3; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QLabel#graphCountsBadge { background:%6; color:%7; border:1px solid %3; border-radius:4px; padding:2px 8px; }"
            "QLabel#graphTruncatedBadge { background:%8; color:%9; border:1px solid %3; border-radius:4px; padding:2px 8px; font-weight:600; }"
            "QFrame#graphInspectorPanel { background:%10; border:1px solid %3; border-radius:6px; }"
            "QLabel#graphInspectorTitle { color:%11; }"
            "QLabel#graphInspectorSubtitle { color:%7; }"
            "QLabel#graphWorkbenchStatus { color:%7; }"
            "QWidget#graphLabelFilterHost { background:transparent; }"
            "QToolButton#graphLabelFilterPill { background:%10; color:%11; border:1px solid %3; border-radius:11px; padding:2px 10px; }"
            "QToolButton#graphLabelFilterPill:checked { background:%1; color:%2; border-color:%12; font-weight:600; }")
            .arg(c.accentSoft, c.accentText, c.borderSubtle,
                 c.badgeProdBg, c.badgeProdFg,
                 c.bgSubtle, c.textSecondary,
                 c.badgeTestBg, c.badgeTestFg,
                 c.bgSurface, c.textPrimary, c.accentBorder));

    if (queryEditor_)
        queryEditor_->refreshTheme();
    if (jsonViewEditor_)
        jsonViewEditor_->refreshTheme();
    if (canvas_)
        canvas_->update();
}

void GraphWorkbenchPane::updateControls() {
    const bool busy = activeTask_.has_value();
    const bool hasNodes = !doc_.nodes.isEmpty();
    const bool hasAnyData = !doc_.isEmpty();
    const bool hasSelectedNode = canvas_ && !canvas_->selectedNodeId().isEmpty();
    const bool hasSelectedObj = hasSelectedNode || (canvas_ && !canvas_->selectedEdgeId().isEmpty());

    if (runBtn_)
        runBtn_->setEnabled(!busy);
    if (stopBtn_)
        stopBtn_->setEnabled(busy);
    if (formatBtn_)
        formatBtn_->setEnabled(queryEditor_ != nullptr);
    if (openInQueryTabBtn_)
        openInQueryTabBtn_->setEnabled(static_cast<bool>(openQueryDraft_));
    if (fitBtn_)
        fitBtn_->setEnabled(hasNodes);
    if (zoomInBtn_)
        zoomInBtn_->setEnabled(hasNodes);
    if (zoomOutBtn_)
        zoomOutBtn_->setEnabled(hasNodes);
    if (exportPngBtn_)
        exportPngBtn_->setEnabled(hasNodes);
    if (exportSvgBtn_)
        exportSvgBtn_->setEnabled(hasNodes);
    if (exportJsonBtn_)
        exportJsonBtn_->setEnabled(hasAnyData);
    if (copyIdBtn_)
        copyIdBtn_->setEnabled(hasSelectedObj);
    if (copyJsonBtn_)
        copyJsonBtn_->setEnabled(hasSelectedObj);
    if (expandNeighborsBtn_)
        expandNeighborsBtn_->setEnabled(hasSelectedNode && !busy);
}

QJsonObject GraphWorkbenchPane::sessionState() const {
    const QString layoutKey = layoutSelect_
        ? layoutSelect_->currentData().toString()
        : quesail::graphLayoutModeKey(canvas_ ? canvas_->layoutMode() : quesail::GraphLayoutMode::ForceDirected);
    return QJsonObject{
        {QStringLiteral("kind"), QStringLiteral("graphWorkbench")},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("database"), currentDatabase()},
        {QStringLiteral("query"), queryEditor_ ? queryEditor_->toPlainText() : QString()},
        {QStringLiteral("layout"), layoutKey},
        {QStringLiteral("resultView"), resultTabs_ ? resultTabs_->currentIndex() : kTabGraph}
    };
}

void GraphWorkbenchPane::restoreView(const QJsonObject &state) {
    const QString db = state.value(QStringLiteral("database")).toString().trimmed();
    if (!db.isEmpty()) {
        suppressingDatabaseRun_ = true;
        populateDatabaseChoices(QStringList{db}, db);
        suppressingDatabaseRun_ = false;
        loadTemplates();
    }
    const QString query = state.value(QStringLiteral("query")).toString();
    if (queryEditor_ && !query.trimmed().isEmpty())
        queryEditor_->setPlainText(query);

    const QString layoutKey = state.value(QStringLiteral("layout")).toString();
    if (layoutSelect_ && !layoutKey.isEmpty()) {
        const int idx = layoutSelect_->findData(layoutKey);
        if (idx >= 0)
            layoutSelect_->setCurrentIndex(idx);
    }

    if (resultTabs_) {
        const int tab = qBound(0, state.value(QStringLiteral("resultView")).toInt(kTabGraph),
                               resultTabs_->count() - 1);
        resultTabs_->setCurrentIndex(tab);
    }
}

void GraphWorkbenchPane::disconnect() {
    ++requestGeneration_;
    queue_.clear();
    activeTask_.reset();
    if (service_) {
        for (const QString &db : std::as_const(openedDatabases_))
            service_->disconnectSession(profileId, db, sessionId_);
    }
    openedDatabases_.clear();
    updateControls();
}
