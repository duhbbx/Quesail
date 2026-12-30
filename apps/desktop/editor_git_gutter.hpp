// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/git_diff_engine.hpp"
#include "quesail/git_workspace.hpp"

#include <QHash>
#include <QObject>
#include <QTimer>
#include <QVector>
#include <functional>

class QPainter;
class QRect;
class QTextBlock;
class SqlEditor;

class EditorGitGutter final : public QObject {
    Q_OBJECT

public:
    explicit EditorGitGutter(SqlEditor &editor);

    void setBaselineText(const QString &repoRoot,
                         const QString &relativePath,
                         const QString &baselineText,
                         bool fileExistsInHead = true);
    void clearBaseline();
    bool hasBaseline() const { return hasBaseline_; }

    void setBlameLines(QVector<quesail::GitBlameLine> lines);
    void clearBlame();
    bool isBlameEnabled() const { return blameEnabled_; }

    void setShowDiffMarks(bool enabled);
    bool showDiffMarks() const { return showDiffMarks_; }

    void paint(QPainter &painter, const QTextBlock &block, int top);
    void paintBlame(QPainter &painter, const QRect &rect);
    bool handleClick(const QTextBlock &block, const QPoint &globalPos);
    QString tooltipForBlock(const QTextBlock &block) const;

    bool revertHunkAtLine(int lineOneBased);
    int hunkCount() const { return int(diff_.hunks.size()); }
    int changeMarkCount() const { return int(marksByLine_.size()); }

    std::function<void()> openDiffRequested;

private:
    enum class LineMark { Added, Modified, DeletedBelow, DeletedAbove };

    void recomputeDiff();
    int hunkIndexForLine(int lineOneBased) const;
    void showHunkPopup(int hunkIndex, const QPoint &globalPos);

    SqlEditor &editor_;
    QString repoRoot_;
    QString relativePath_;
    QString baselineText_;
    bool hasBaseline_ = false;
    bool existsInHead_ = true;

    quesail::GitTextDiffResult diff_;
    QHash<int, LineMark> marksByLine_;
    QHash<int, int> hunkByLine_;

    QHash<int, quesail::GitBlameLine> blameByLine_;
    bool blameEnabled_ = false;
    bool showDiffMarks_ = false;

    QTimer debounceTimer_;
};
