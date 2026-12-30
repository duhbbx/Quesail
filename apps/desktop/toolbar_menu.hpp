#pragma once

#include <QElapsedTimer>
#include <QList>
#include <QMenu>
#include <QWidget>

class QHBoxLayout;
class QToolButton;

namespace quesail::ui {

class Button;

class ToolbarMenu final : public QMenu {
public:
    explicit ToolbarMenu(QToolButton *anchor, Qt::AlignmentFlag alignment);
    void setVisible(bool visible) override;
    void setStayOpenOnTrigger(bool stayOpen);
    bool stayOpenOnTrigger() const { return stayOpenOnTrigger_; }
    void togglePopup();

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    QRect targetGeometry() const;

    QToolButton *anchor_;
    Qt::AlignmentFlag alignment_;
    bool stayOpenOnTrigger_ = false;
    bool hiddenByAnchorPress_ = false;
    QElapsedTimer lastHiddenTimer_;
};

QMenu *attachToolbarMenu(QToolButton *button, Qt::AlignmentFlag alignment = Qt::AlignLeft);
void compactToolbarRow(QHBoxLayout *row, int top = 2, int bottom = 2, int sides = 4);

// Compact command row with reachable overflow actions at narrow window sizes.
class OverflowStrip : public QWidget {
    QHBoxLayout *row_;
    Button *more_;
    QMenu *menu_;
    QList<QToolButton *> buttons_;
    QWidget *status_ = nullptr;
    bool pending_ = false;
    bool statusExcluded_ = false;
    bool fitting_ = false;
    void schedule();
    void fit();

protected:
    void showEvent(QShowEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    bool event(QEvent *e) override;

public:
    explicit OverflowStrip(QWidget *parent = nullptr);
    QHBoxLayout *row() const { return row_; }
    void complete(QList<QToolButton *> buttons, QWidget *status = nullptr);
    void setButtonExcluded(QToolButton *button, bool excluded);
    void setStatusExcluded(bool excluded);
    void relayout() { schedule(); }
    QSize minimumSizeHint() const override;
};

class ContextMenu : public QMenu {
public:
    explicit ContextMenu(QWidget *parent = nullptr);
    void execAt(const QPoint &globalPosition, QWidget *anchor, bool fitScreen = false);

private:
    class ColumnStyle;
};

} // namespace quesail::ui
