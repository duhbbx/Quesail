// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QMap>
#include <QMetaObject>
#include <QObject>
#include <QPair>
#include <QString>
#include <QTextBlock>
#include <QTimer>
#include <QVector>

class QPainter;
class QTextDocument;
class SqlEditor;

QPair<int, int> diagnosticVisualRange(const QTextDocument *doc, int begin, int end);

class EditorStatementGutter final : public QObject {
    Q_OBJECT
public:
    struct Anchor {
        int spanBeginUtf16 = 0;
        int spanEndUtf16 = 0;
        int firstTokenUtf16 = 0;
    };

    explicit EditorStatementGutter(SqlEditor &editor);
    ~EditorStatementGutter() override;

    void setEnabled(bool enabled);
    bool isEnabled() const noexcept { return enabled_; }
    bool isActive() const;
    int markerWidth() const;

    void onContextChanged();
    void scheduleRefresh(int delayMs = 120);
    void refreshNow();

    void setExecutionError(int line, const QString &error);
    void clearExecutionErrorAtLine(int line);
    void clearExecutionErrorsInRange(int startPos, int endPos);
    void clearExecutionErrors();
    QString executionErrorAtLine(int line) const;
    int resolveAnchorLineForRange(int startPos, int endPos) const;

    int anchorCount() const { return int(anchors_.size()); }
    QVector<int> anchorLines() const;

    void paint(QPainter &painter, const QTextBlock &block, int top,
               bool problem, bool warn, bool info, bool hint, bool safety) const;
    void handleClick(const QTextBlock &block, int x, Qt::KeyboardModifiers modifiers);
    QString tooltipAt(const QTextBlock &block, int x) const;
    void handleHover(const QTextBlock &block, int x);
    void handleHoverLeft();

private:
    enum class HoverZone {
        None = 0,
        Play = 1,
        Error = 2
    };

    struct ErrorMark {
        QTextBlock block;
        QString error;
    };

    void rebindDocument();
    void handleContentsChange(int pos, int charsRemoved, int charsAdded);
    void pruneInvalidErrors();
    void updateGutter();
    HoverZone hitZone(int line, int x) const;

    SqlEditor &editor_;
    bool enabled_ = false;
    bool anchorsDirty_ = true;
    QTimer refreshTimer_;
    QMap<int, Anchor> anchors_;
    QVector<ErrorMark> errors_;
    int hoverLine_ = -1;
    HoverZone hoverZone_ = HoverZone::None;
    QMetaObject::Connection contentsChangeConn_;
};
