// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/git_diff_engine.hpp"

#include <QWidget>

class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QStackedWidget;
class QToolButton;

namespace quesail::ui {
class Button;
}

class SqlDiffView final : public QWidget {
    Q_OBJECT

public:
    explicit SqlDiffView(QWidget *parent = nullptr);

    void setDiffTexts(const QString &leftTitle,
                      const QString &leftText,
                      const QString &rightTitle,
                      const QString &rightText,
                      quesail::DatabaseKind dialect = quesail::DatabaseKind::PostgreSQL,
                      const QString &relativePath = {});

    void setUnifiedFallback(const QString &title, const QString &unifiedDiffText);
    void clearView(const QString &placeholder = {});

    void setHunkActions(bool canStage, bool canUnstage, bool canRevert);
    bool isSideBySide() const { return sideBySide_; }
    void setSideBySide(bool sideBySide);
    int hunkCount() const { return int(diffResult_.hunks.size()); }
    int currentHunkIndex() const { return currentHunk_; }
    void jumpToHunk(int index);

signals:
    void stageHunkRequested(const quesail::TextDiffHunk &hunk);
    void unstageHunkRequested(const quesail::TextDiffHunk &hunk);
    void revertHunkRequested(const quesail::TextDiffHunk &hunk);

protected:
    void changeEvent(QEvent *event) override;

private:
    void rebuildRenderedDiff();
    void renderSideBySide();
    void renderUnified();
    void updateActionStates();
    void refreshThemeStyles();

    QLabel *titleLabel_ = nullptr;
    QLabel *statsLabel_ = nullptr;
    QToolButton *prevBtn_ = nullptr;
    QToolButton *nextBtn_ = nullptr;
    QCheckBox *ignoreWsCheck_ = nullptr;
    QToolButton *sideBySideBtn_ = nullptr;
    QToolButton *unifiedBtn_ = nullptr;
    QToolButton *stageHunkBtn_ = nullptr;
    QToolButton *unstageHunkBtn_ = nullptr;
    QToolButton *revertHunkBtn_ = nullptr;

    QStackedWidget *stack_ = nullptr;
    QLabel *leftHeader_ = nullptr;
    QLabel *rightHeader_ = nullptr;
    QPlainTextEdit *leftEdit_ = nullptr;
    QPlainTextEdit *rightEdit_ = nullptr;
    QPlainTextEdit *unifiedEdit_ = nullptr;

    QString leftTitle_;
    QString rightTitle_;
    QString leftText_;
    QString rightText_;
    QString relativePath_;
    QString fallbackTitle_;
    QString fallbackUnified_;
    bool fallbackMode_ = false;
    quesail::DatabaseKind dialect_ = quesail::DatabaseKind::PostgreSQL;

    quesail::GitTextDiffResult diffResult_;
    QVector<int> hunkFirstRow_;
    int currentHunk_ = -1;
    bool sideBySide_ = true;
    bool canStage_ = false;
    bool canUnstage_ = false;
    bool canRevert_ = false;
    bool syncingScroll_ = false;
};
