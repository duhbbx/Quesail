#include "dependency_graph_view.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/source_design.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"
#include <QEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMap>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QWheelEvent>
#include <QLineF>
#include <QPolygonF>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace quesail::ui {
namespace {
QPointF mousePosition(const QMouseEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position();
#else
    return event->localPos();
#endif
}

QPointF mousePosition(const QWheelEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position();
#else
    return event->posF();
#endif
}

QPointF gesturePosition(const QNativeGestureEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return event->position();
#else
    return event->localPos();
#endif
}

QString folded(const QString &value) { return value.toCaseFolded(); }

QColor kindColor(const QString &kind, const quesail::ThemeSpec &spec) {
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    if (kind == "view") return QColor(c.success);
    if (kind == "materializedView") return QColor(ed.identifierSchema);
    if (kind == "function" || kind == "procedure" || kind == "package" || kind == "packageBody")
        return QColor(c.warning);
    if (kind == "trigger") return QColor(ed.functionName);
    if (kind == "sequence") return QColor(ed.number);
    if (kind == "external" || kind == "object") return QColor(c.textMuted);
    return QColor(c.accent);
}

QColor blendColor(const QColor &base, const QColor &tint, qreal ratio) {
    QColor out = base;
    const qreal inv = 1.0 - ratio;
    out.setRedF(base.redF() * inv + tint.redF() * ratio);
    out.setGreenF(base.greenF() * inv + tint.greenF() * ratio);
    out.setBlueF(base.blueF() * inv + tint.blueF() * ratio);
    out.setAlphaF(base.alphaF());
    return out;
}

QString kindLabel(const QString &kind) {
    if (kind == "view") return quesail::trText(QStringLiteral("视图"));
    if (kind == "materializedView") return quesail::trText(QStringLiteral("物化视图"));
    if (kind == "function") return quesail::trText(QStringLiteral("函数"));
    if (kind == "procedure") return quesail::trText(QStringLiteral("过程"));
    if (kind == "trigger") return quesail::trText(QStringLiteral("触发器"));
    if (kind == "sequence") return quesail::trText(QStringLiteral("序列"));
    if (kind == "package") return quesail::trText(QStringLiteral("程序包"));
    if (kind == "packageBody") return quesail::trText(QStringLiteral("包体"));
    if (kind == "external") return quesail::trText(QStringLiteral("外部对象"));
    return quesail::trText(QStringLiteral("表"));
}

QPointF boundaryPoint(const QRectF &rect, const QPointF &towards) {
    const auto center = rect.center();
    QPointF direction = towards - center;
    if (direction.isNull()) return center;
    const auto dx = direction.x(), dy = direction.y();
    const auto halfW = rect.width() / 2, halfH = rect.height() / 2;
    const auto scaleX = dx == 0 ? std::numeric_limits<qreal>::max() : halfW / std::abs(dx);
    const auto scaleY = dy == 0 ? std::numeric_limits<qreal>::max() : halfH / std::abs(dy);
    const auto factor = std::min(scaleX, scaleY);
    return center + direction * factor;
}
} // namespace

DependencyGraphView::DependencyGraphView(QWidget *parent) : QWidget(parent) {
    setObjectName("dependencyGraphView");
    setMinimumSize(360, 220);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::OpenHandCursor);
    setAutoFillBackground(false);
}

QString DependencyGraphView::keyOf(const quesail::CatalogDependencyObject &object) const {
    return folded(object.kind) + QChar(0x1f) + folded(object.database) + QChar(0x1f) +
        folded(object.schema) + QChar(0x1f) + folded(object.object) + QChar(0x1f) +
        folded(object.container);
}

int DependencyGraphView::addNode(const quesail::CatalogDependencyObject &object) {
    const auto key = keyOf(object);
    if (const auto it = index_.constFind(key); it != index_.cend()) return it.value();
    Node node;
    node.object = object;
    const auto index = nodes_.size();
    nodes_ << node;
    index_.insert(key, index);
    return index;
}

void DependencyGraphView::setGraph(const QVector<quesail::CatalogDependencyObject> &nodes,
                                   const QVector<quesail::CatalogDependencyEdge> &edges,
                                   const QVector<quesail::CatalogDependencyObject> &focus) {
    nodes_.clear();
    edges_.clear();
    index_.clear();
    selected_ = -1;
    for (const auto &object : nodes) addNode(object);
    QSet<QString> seen;
    for (const auto &edge : edges) {
        if (edges_.size() >= 2500) break;
        const auto dependent = addNode(edge.dependent);
        const auto referenced = addNode(edge.referenced);
        if (dependent == referenced) continue;
        auto key = QString::number(dependent) + '>' + QString::number(referenced);
        if (seen.contains(key)) continue;
        seen.insert(key);
        edges_ << edge;
    }
    for (auto &node : nodes_) {
        for (const auto &object : focus)
            if (quesail::catalogDependencyMatches(node.object, object)) node.focus = true;
    }
    rebuildLayout();
    fitted_ = false;
    update();
}

void DependencyGraphView::clear() {
    nodes_.clear();
    edges_.clear();
    index_.clear();
    selected_ = -1;
    fitted_ = false;
    update();
}

void DependencyGraphView::setEmptyText(const QString &text) {
    emptyText_ = text;
    update();
}

void DependencyGraphView::rebuildLayout() {
    const int count = nodes_.size();
    if (count == 0) return;
    QVector<QVector<int>> out(count), in(count);
    for (const auto &edge : edges_) {
        const auto left = index_.value(keyOf(edge.dependent), -1);
        const auto right = index_.value(keyOf(edge.referenced), -1);
        if (left < 0 || right < 0) continue;
        out[left] << right;
        in[right] << left;
    }

    // Tarjan SCC keeps dependency cycles (mutually recursive views and
    // procedures) on one layer instead of looping the layout.
    QVector<int> disc(count, -1), low(count, 0), stack, component(count, -1);
    QVector<bool> onStack(count, false);
    int nextDisc = 0, nextComponent = 0;
    std::function<void(int)> visit = [&](int node) {
        disc[node] = low[node] = nextDisc++;
        stack.push_back(node);
        onStack[node] = true;
        for (const auto next : out[node]) {
            if (disc[next] < 0) {
                visit(next);
                low[node] = std::min(low[node], low[next]);
            } else if (onStack[next]) {
                low[node] = std::min(low[node], disc[next]);
            }
        }
        if (low[node] != disc[node]) return;
        while (!stack.isEmpty()) {
            const auto member = stack.back();
            stack.pop_back();
            onStack[member] = false;
            component[member] = nextComponent;
            if (member == node) break;
        }
        ++nextComponent;
    };
    for (int i = 0; i < count; ++i)
        if (disc[i] < 0) visit(i);

    QVector<QSet<int>> componentOut(nextComponent), componentIn(nextComponent);
    for (int from = 0; from < count; ++from) {
        for (const auto to : out[from]) {
            if (component[from] == component[to]) continue;
            componentOut[component[from]].insert(component[to]);
            componentIn[component[to]].insert(component[from]);
        }
    }
    QVector<int> indegree(nextComponent, 0), layer(nextComponent, 0);
    for (int c = 0; c < nextComponent; ++c) indegree[c] = componentIn[c].size();
    QVector<int> queue;
    for (int c = 0; c < nextComponent; ++c)
        if (indegree[c] == 0) queue << c;
    for (int head = 0; head < queue.size(); ++head) {
        const auto c = queue[head];
        for (const auto next : componentOut[c]) {
            layer[next] = std::max(layer[next], layer[c] + 1);
            if (--indegree[next] == 0) queue << next;
        }
    }
    // A malformed condensation must not drop nodes from the canvas.
    if (queue.size() != nextComponent) {
        for (int c = 0; c < nextComponent; ++c)
            if (indegree[c] > 0) queue << c;
    }

    QMap<int, QVector<int>> byLayer;
    for (int i = 0; i < count; ++i) {
        nodes_[i].component = component[i];
        nodes_[i].layer = layer[component[i]];
        byLayer[nodes_[i].layer] << i;
    }
    int maxRows = 0;
    for (auto it = byLayer.begin(); it != byLayer.end(); ++it) {
        auto &members = *it;
        std::sort(members.begin(), members.end(), [&](int left, int right) {
            return QString::localeAwareCompare(quesail::catalogDependencyObjectLabel(nodes_[left].object),
                                               quesail::catalogDependencyObjectLabel(nodes_[right].object)) < 0;
        });
        for (int row = 0; row < members.size(); ++row) {
            auto &node = nodes_[members[row]];
            node.row = row;
            node.rect = QRectF(node.layer * 250.0, row * 84.0, 192, 58);
            maxRows = std::max(maxRows, row + 1);
        }
    }
    // Center every layer vertically so long chains read left to right.
    for (auto &node : nodes_)
        node.rect.moveTop(node.rect.top() + (maxRows - byLayer.value(node.layer).size()) * 42.0);
}

QRectF DependencyGraphView::contentRect() const {
    if (nodes_.isEmpty()) return {};
    auto bounds = nodes_.front().rect;
    for (const auto &node : nodes_) bounds = bounds.united(node.rect);
    return bounds.adjusted(-24, -24, 24, 24);
}

void DependencyGraphView::fit() {
    if (nodes_.isEmpty()) {
        origin_ = QPointF(width() / 2.0, height() / 2.0);
        scale_ = 1;
        fitted_ = true;
        update();
        emit zoomChanged(scale_);
        return;
    }
    const auto content = contentRect();
    const auto availableWidth = std::max(80, width() - 24);
    const auto availableHeight = std::max(80, height() - 24);
    scale_ = std::min({availableWidth / std::max(1.0, content.width()),
                       availableHeight / std::max(1.0, content.height()), 1.35});
    scale_ = std::clamp(scale_, 0.12, 1.35);
    origin_ = QPointF(width() / 2.0, height() / 2.0) - content.center() * scale_;
    fitted_ = true;
    update();
    emit zoomChanged(scale_);
}

void DependencyGraphView::zoomAt(qreal factor, const QPointF &anchor) {
    if (nodes_.isEmpty() || factor <= 0.0) return;
    const auto before = world(anchor);
    scale_ = std::clamp(scale_ * factor, 0.08, 4.0);
    origin_ = anchor - before * scale_;
    fitted_ = false;
    update();
    emit zoomChanged(scale_);
}

void DependencyGraphView::zoomIn() {
    zoomAt(1.25, QPointF(width() / 2.0, height() / 2.0));
}

void DependencyGraphView::zoomOut() {
    zoomAt(1.0 / 1.25, QPointF(width() / 2.0, height() / 2.0));
}

void DependencyGraphView::resetZoom() {
    if (nodes_.isEmpty()) {
        fit();
        return;
    }
    const auto content = contentRect();
    scale_ = 1.0;
    origin_ = QPointF(width() / 2.0, height() / 2.0) - content.center() * scale_;
    fitted_ = false;
    update();
    emit zoomChanged(scale_);
}

QPointF DependencyGraphView::world(const QPointF &point) const {
    return (point - origin_) / scale_;
}

int DependencyGraphView::hit(const QPointF &point) const {
    const auto scene = world(point);
    for (int i = nodes_.size() - 1; i >= 0; --i)
        if (nodes_[i].rect.contains(scene)) return i;
    return -1;
}

void DependencyGraphView::paintEvent(QPaintEvent *) {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const QColor canvasBg(c.bgCanvas);
    const QColor cardBg(c.bgSurface);
    const QColor edgeDefault(c.border);
    const QColor edgeActive(c.accentText);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.fillRect(rect(), canvasBg);
    if (nodes_.isEmpty()) {
        painter.setPen(QColor(c.textMuted));
        painter.setFont(quesail::ui::adjustedFont(painter.font(), 1.0));
        painter.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap,
                         quesail::trText(emptyText_));
        return;
    }
    painter.save();
    painter.translate(origin_);
    painter.scale(scale_, scale_);
    painter.setPen(Qt::NoPen);

    // Edges first so node cards cover their endpoints.
    for (const auto &edge : edges_) {
        const auto from = index_.value(keyOf(edge.dependent), -1);
        const auto to = index_.value(keyOf(edge.referenced), -1);
        if (from < 0 || to < 0) continue;
        const auto start = boundaryPoint(nodes_[from].rect, nodes_[to].rect.center());
        const auto end = boundaryPoint(nodes_[to].rect, nodes_[from].rect.center());
        const auto relevant = nodes_[from].focus || nodes_[to].focus ||
            from == selected_ || to == selected_;
        QPainterPath path(start);
        const auto dx = std::max(36.0, std::abs(end.x() - start.x()) * 0.45);
        path.cubicTo(start + QPointF(dx, 0), end - QPointF(dx, 0), end);
        const QColor edgeColor = relevant ? edgeActive : edgeDefault;
        painter.setPen(QPen(edgeColor, relevant ? 1.8 : 1.2));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
        const auto angle = std::atan2(end.y() - (end - QPointF(dx, 0)).y(),
                                      end.x() - (end - QPointF(dx, 0)).x());
        const auto size = relevant ? 8.0 : 6.5;
        QPolygonF arrow;
        arrow << end
              << end - QPointF(std::cos(angle - 0.38) * size, std::sin(angle - 0.38) * size)
              << end - QPointF(std::cos(angle + 0.38) * size, std::sin(angle + 0.38) * size);
        painter.setBrush(edgeColor);
        painter.setPen(Qt::NoPen);
        painter.drawPolygon(arrow);
    }

    for (int i = 0; i < nodes_.size(); ++i) {
        const auto &node = nodes_[i];
        const auto color = kindColor(node.object.kind, spec);
        const auto selected = i == selected_;
        const QColor fill = blendColor(cardBg, color, node.focus ? 0.18 : (selected ? 0.15 : 0.10));
        const QColor borderColor = node.focus
            ? QColor(c.accent)
            : (selected ? QColor(c.accentHover) : QColor(c.border));

        painter.setPen(QPen(borderColor, node.focus || selected ? 2.2 : 1.0));
        painter.setBrush(fill);
        painter.drawRoundedRect(node.rect, 9, 9);

        painter.save();
        QPainterPath clipPath;
        clipPath.addRoundedRect(node.rect, 9, 9);
        painter.setClipPath(clipPath);
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRect(QRectF(node.rect.left(), node.rect.top(), 4.5, node.rect.height()));
        painter.restore();

        auto font = painter.font();
        font.setBold(true);
        font.setPointSizeF(10.5);
        painter.setFont(font);
        painter.setPen(QColor(c.textPrimary));
        const auto label = QFontMetrics(font).elidedText(
            quesail::catalogDependencyObjectLabel(node.object), Qt::ElideMiddle,
            int(node.rect.width() - 22));
        painter.drawText(node.rect.adjusted(12, 8, -10, -28), Qt::AlignLeft | Qt::AlignVCenter, label);
        font.setBold(false);
        font.setPointSizeF(8.5);
        painter.setFont(font);
        painter.setPen(QColor(c.textSecondary));
        auto sub = kindLabel(node.object.kind);
        if (!node.object.schema.isEmpty() && node.object.schema.compare(node.object.database, Qt::CaseInsensitive) != 0)
            sub += QStringLiteral(" · ") + node.object.schema;
        painter.drawText(node.rect.adjusted(12, 32, -10, -7), Qt::AlignLeft | Qt::AlignVCenter,
                         QFontMetrics(font).elidedText(sub, Qt::ElideRight,
                                                       int(node.rect.width() - 22)));
        if (node.focus) {
            font.setBold(true);
            font.setPointSizeF(8);
            painter.setFont(font);
            painter.setPen(QColor(c.accentText));
            painter.drawText(node.rect.adjusted(0, -15, 0, 0), Qt::AlignHCenter | Qt::AlignBottom,
                             quesail::trText(QStringLiteral("当前对象")));
        }
    }
    painter.restore();
}

void DependencyGraphView::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!event) return;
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

void DependencyGraphView::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    if (fitted_) fit();
}

bool DependencyGraphView::event(QEvent *ev) {
    if (ev && ev->type() == QEvent::NativeGesture) {
        auto *gesture = static_cast<QNativeGestureEvent *>(ev);
        if (gesture->gestureType() == Qt::ZoomNativeGesture && !nodes_.isEmpty()) {
            const qreal factor = 1.0 + gesture->value();
            if (factor > 0.0)
                zoomAt(factor, gesturePosition(gesture));
            gesture->accept();
            return true;
        }
    }
    return QWidget::event(ev);
}

void DependencyGraphView::keyPressEvent(QKeyEvent *event) {
    if (!event) { QWidget::keyPressEvent(event); return; }
    if (event->key() == Qt::Key_Plus || event->key() == Qt::Key_Equal) {
        zoomIn();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Minus) {
        zoomOut();
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_0) {
        fit();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void DependencyGraphView::wheelEvent(QWheelEvent *event) {
    if (nodes_.isEmpty()) return;
    if (event->phase() == Qt::ScrollBegin || event->phase() == Qt::ScrollEnd) {
        event->accept();
        return;
    }
    qreal delta = event->angleDelta().y();
    if (delta == 0.0 && std::abs(event->pixelDelta().y()) >= std::abs(event->pixelDelta().x()))
        delta = event->pixelDelta().y() * 2.0;
    if (delta == 0.0) {
        event->accept();
        return;
    }
    const qreal factor = std::pow(1.0018, std::clamp(delta, -240.0, 240.0));
    zoomAt(factor, mousePosition(event));
    event->accept();
}

void DependencyGraphView::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        press_ = last_ = mousePosition(event);
        panning_ = true;
        dragged_ = false;
        selected_ = hit(press_);
        setCursor(Qt::ClosedHandCursor);
        update();
    }
    QWidget::mousePressEvent(event);
}

void DependencyGraphView::mouseMoveEvent(QMouseEvent *event) {
    const auto position = mousePosition(event);
    if (panning_ && (event->buttons() & Qt::LeftButton)) {
        if (QLineF(press_, position).length() > 3) dragged_ = true;
        origin_ += position - last_;
        last_ = position;
        fitted_ = false;
        update();
    } else if (!panning_) {
        setCursor(hit(position) >= 0 ? Qt::PointingHandCursor : Qt::OpenHandCursor);
    }
    QWidget::mouseMoveEvent(event);
}

void DependencyGraphView::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && panning_) {
        panning_ = false;
        const auto pos = mousePosition(event);
        if (!dragged_) selected_ = hit(pos);
        setCursor(hit(pos) >= 0 ? Qt::PointingHandCursor : Qt::OpenHandCursor);
        update();
    }
    QWidget::mouseReleaseEvent(event);
}

void DependencyGraphView::mouseDoubleClickEvent(QMouseEvent *event) {
    const auto node = hit(mousePosition(event));
    if (node >= 0 && activated) activated(nodes_[node].object);
    QWidget::mouseDoubleClickEvent(event);
}
} // namespace quesail::ui
