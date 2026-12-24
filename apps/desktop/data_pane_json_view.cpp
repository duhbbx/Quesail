// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_pane_json_view.hpp"

#include "components.hpp"
#include "data_surface_spec.hpp"
#include "query_result_surface.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStackedWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
constexpr int kJsonPathRole = Qt::UserRole + 1;
} // namespace

DataJsonSurfaceWidget::DataJsonSurfaceWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("dataJsonSurface"));
    setupUi();
    refreshThemeStyles();
}

void DataJsonSurfaceWidget::setupUi() {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("dataJsonHeader"));
    auto *row = new QHBoxLayout(header);
    quesail::ui::compactToolbarRow(row, 4, 4, 6);

    tableBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("表格")),
                                        "dataViewModeTable",
                                        quesail::ui::QuickActionIcon::Tables, header);
    treeModeBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("JSON 树")),
                                           "dataViewModeJsonTree",
                                           quesail::ui::QuickActionIcon::Outline, header);
    textModeBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("JSON 文本")),
                                           "dataViewModeJsonText",
                                           quesail::ui::QuickActionIcon::Document, header);
    treeModeBtn_->setCheckable(true);
    textModeBtn_->setCheckable(true);
    treeModeBtn_->setChecked(true);

    expandAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全部展开")),
                                            "dataJsonExpandAll",
                                            quesail::ui::QuickActionIcon::Unfold, header);
    collapseAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全部折叠")),
                                              "dataJsonCollapseAll",
                                              quesail::ui::QuickActionIcon::Fold, header);
    copyPathBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 JSONPath")),
                                           "dataJsonCopyPath",
                                           quesail::ui::QuickActionIcon::Copy, header);
    copyAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("复制 JSON")),
                                          "dataJsonCopyAll",
                                          quesail::ui::QuickActionIcon::Copy, header);

    statusLabel_ = new QLabel(header);
    statusLabel_->setObjectName(QStringLiteral("dataJsonStatus"));
    statusLabel_->setProperty("i18nSkip", true);

    row->addWidget(tableBtn_);
    row->addWidget(treeModeBtn_);
    row->addWidget(textModeBtn_);
    row->addSpacing(8);
    row->addWidget(expandAllBtn_);
    row->addWidget(collapseAllBtn_);
    row->addWidget(copyPathBtn_);
    row->addWidget(copyAllBtn_);
    row->addStretch(1);
    row->addWidget(statusLabel_);
    layout->addWidget(header);

    bodyStack_ = new QStackedWidget(this);
    bodyStack_->setObjectName(QStringLiteral("dataJsonBodyStack"));

    jsonTree_ = new QTreeWidget(bodyStack_);
    jsonTree_->setObjectName(QStringLiteral("dataJsonTree"));
    jsonTree_->setColumnCount(3);
    jsonTree_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("字段 / 索引")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("值")),
    });
    jsonTree_->setUniformRowHeights(true);
    jsonTree_->setAlternatingRowColors(true);
    jsonTree_->header()->setStretchLastSection(true);
    jsonTree_->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    jsonTree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    jsonTree_->setColumnWidth(0, 260);
    bodyStack_->addWidget(jsonTree_);

    jsonText_ = new QPlainTextEdit(bodyStack_);
    jsonText_->setObjectName(QStringLiteral("dataJsonText"));
    jsonText_->setReadOnly(true);
    jsonText_->setLineWrapMode(QPlainTextEdit::NoWrap);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    jsonText_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    jsonText_->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
    bodyStack_->addWidget(jsonText_);

    layout->addWidget(bodyStack_, 1);

    connect(tableBtn_, &QToolButton::clicked, this, &DataJsonSurfaceWidget::tableViewRequested);
    connect(treeModeBtn_, &QToolButton::clicked, this, &DataJsonSurfaceWidget::showTreeMode);
    connect(textModeBtn_, &QToolButton::clicked, this, &DataJsonSurfaceWidget::showTextMode);
    connect(expandAllBtn_, &QToolButton::clicked, jsonTree_, &QTreeWidget::expandAll);
    connect(collapseAllBtn_, &QToolButton::clicked, jsonTree_, &QTreeWidget::collapseAll);
    connect(copyPathBtn_, &QToolButton::clicked, this, [this] {
        const QString path = selectedJsonPath();
        if (!path.isEmpty()) {
            if (auto *cb = QApplication::clipboard())
                cb->setText(path);
        }
    });
    connect(copyAllBtn_, &QToolButton::clicked, this, [this] {
        if (!currentJson_.isEmpty()) {
            if (auto *cb = QApplication::clipboard())
                cb->setText(currentJson_);
        }
    });
    updateModeButtons();
}

void DataJsonSurfaceWidget::refreshThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    if (auto *header = findChild<QWidget *>(QStringLiteral("dataJsonHeader"))) {
        header->setStyleSheet(
            QStringLiteral("QWidget#dataJsonHeader { background: %1; border-bottom: 1px solid %2; }")
                .arg(c.bgToolbar, c.borderSubtle));
    }
    if (jsonText_) {
        QPalette pal = jsonText_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        jsonText_->setPalette(pal);
    }
    if (statusLabel_) {
        QPalette pal = statusLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        statusLabel_->setPalette(pal);
    }
}

void DataJsonSurfaceWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        refreshThemeStyles();
    }
}

void DataJsonSurfaceWidget::setPageData(const quesail::DataPageResult &page) {
    currentJson_ = quesail::formatDataPageResultJson(page);
    if (jsonText_)
        jsonText_->setPlainText(currentJson_);
    if (jsonTree_)
        quesail::populateQueryJsonTree(jsonTree_, currentJson_);
    if (statusLabel_) {
        const int count = int(page.result.rows.size());
        statusLabel_->setText(count > 0
            ? quesail::trText(QStringLiteral("当前页 %1 条文档")).arg(count)
            : quesail::trText(QStringLiteral("当前页无文档")));
    }
}

void DataJsonSurfaceWidget::showTreeMode() {
    if (bodyStack_ && jsonTree_)
        bodyStack_->setCurrentWidget(jsonTree_);
    updateModeButtons();
}

void DataJsonSurfaceWidget::showTextMode() {
    if (bodyStack_ && jsonText_)
        bodyStack_->setCurrentWidget(jsonText_);
    updateModeButtons();
}

bool DataJsonSurfaceWidget::isTreeMode() const {
    return bodyStack_ && jsonTree_ && bodyStack_->currentWidget() == jsonTree_;
}

QString DataJsonSurfaceWidget::selectedJsonPath() const {
    if (!jsonTree_)
        return {};
    auto *item = jsonTree_->currentItem();
    return item ? item->data(0, kJsonPathRole).toString() : QString{};
}

void DataJsonSurfaceWidget::updateModeButtons() {
    const bool tree = isTreeMode();
    if (treeModeBtn_)
        treeModeBtn_->setChecked(tree);
    if (textModeBtn_)
        textModeBtn_->setChecked(!tree);
    if (expandAllBtn_)
        expandAllBtn_->setVisible(tree);
    if (collapseAllBtn_)
        collapseAllBtn_->setVisible(tree);
    if (copyPathBtn_)
        copyPathBtn_->setVisible(tree);
}

void attachDataJsonSurface(QSplitter *splitter,
                           QWidget *grid,
                           QToolButton *toggleBtn,
                           QStackedWidget **stackOut,
                           DataJsonSurfaceWidget **jsonViewOut) {
    auto *stack = new QStackedWidget(splitter);
    stack->setObjectName(QStringLiteral("dataViewStack"));
    stack->addWidget(grid);
    auto *jsonView = new DataJsonSurfaceWidget(stack);
    stack->addWidget(jsonView);
    splitter->addWidget(stack);
    if (toggleBtn) {
        QObject::connect(toggleBtn, &QToolButton::toggled, stack, [stack, jsonView, grid](bool checked) {
            stack->setCurrentWidget(checked ? static_cast<QWidget *>(jsonView) : grid);
        });
    }
    QObject::connect(jsonView, &DataJsonSurfaceWidget::tableViewRequested, stack, [stack, toggleBtn, grid] {
        if (toggleBtn)
            toggleBtn->setChecked(false);
        else
            stack->setCurrentWidget(grid);
    });
    if (stackOut)
        *stackOut = stack;
    if (jsonViewOut)
        *jsonViewOut = jsonView;
}
