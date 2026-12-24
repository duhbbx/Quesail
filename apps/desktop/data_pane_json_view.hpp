// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_edit.hpp"

#include <QString>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QSplitter;
class QStackedWidget;
class QToolButton;
class QTreeWidget;

class DataJsonSurfaceWidget final : public QWidget {
    Q_OBJECT
public:
    explicit DataJsonSurfaceWidget(QWidget *parent = nullptr);

    void setPageData(const quesail::DataPageResult &page);
    void showTreeMode();
    void showTextMode();
    bool isTreeMode() const;
    QString currentJsonText() const { return currentJson_; }
    QString selectedJsonPath() const;

signals:
    void tableViewRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void refreshThemeStyles();
    void updateModeButtons();

    QString currentJson_;
    QToolButton *tableBtn_ = nullptr;
    QToolButton *treeModeBtn_ = nullptr;
    QToolButton *textModeBtn_ = nullptr;
    QToolButton *expandAllBtn_ = nullptr;
    QToolButton *collapseAllBtn_ = nullptr;
    QToolButton *copyPathBtn_ = nullptr;
    QToolButton *copyAllBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QStackedWidget *bodyStack_ = nullptr;
    QTreeWidget *jsonTree_ = nullptr;
    QPlainTextEdit *jsonText_ = nullptr;
};

void attachDataJsonSurface(QSplitter *splitter,
                           QWidget *grid,
                           QToolButton *toggleBtn,
                           QStackedWidget **stackOut,
                           DataJsonSurfaceWidget **jsonViewOut);
