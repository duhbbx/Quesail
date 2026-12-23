#pragma once

#include "quesail/object_dependencies.hpp"
#include <QHash>
#include <QPointF>
#include <QVector>
#include <QWidget>
#include <functional>

namespace quesail::ui {
// Read-only directed dependency canvas. Edges point from the dependent object
// to the object it references. The widget is intentionally independent from
// the ER designer: it does not edit the database or the layout.
class DependencyGraphView final : public QWidget {
    Q_OBJECT
public:
    explicit DependencyGraphView(QWidget *parent = nullptr);
    void setGraph(const QVector<quesail::CatalogDependencyObject> &nodes,
                  const QVector<quesail::CatalogDependencyEdge> &edges,
                  const QVector<quesail::CatalogDependencyObject> &focus = {});
    void clear();
    void fit();
    void zoomIn();
    void zoomOut();
    void resetZoom();
    qreal scale() const { return scale_; }
    void setEmptyText(const QString &text);
    int nodeCount() const { return nodes_.size(); }
    int edgeCount() const { return edges_.size(); }
    std::function<void(const quesail::CatalogDependencyObject &)> activated;

signals:
    void zoomChanged(qreal scale);

protected:
    bool event(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void changeEvent(QEvent *event) override;
    void resizeEvent(QResizeEvent *) override;
    void wheelEvent(QWheelEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;

private:
    struct Node {
        quesail::CatalogDependencyObject object;
        QRectF rect;
        int layer = 0;
        int row = 0;
        int component = 0;
        bool focus = false;
    };
    QVector<Node> nodes_;
    QVector<quesail::CatalogDependencyEdge> edges_;
    QHash<QString, int> index_;
    QString emptyText_ = QStringLiteral("暂无依赖关系");
    QPointF origin_;
    QPointF press_;
    QPointF last_;
    qreal scale_ = 1;
    int selected_ = -1;
    bool panning_ = false, dragged_ = false, fitted_ = false;
    QRectF contentRect() const;
    QString keyOf(const quesail::CatalogDependencyObject &) const;
    int addNode(const quesail::CatalogDependencyObject &);
    int hit(const QPointF &) const;
    void rebuildLayout();
    void zoomAt(qreal factor, const QPointF &anchor);
    QPointF world(const QPointF &) const;
};
} // namespace quesail::ui
