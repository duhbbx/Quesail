#include "debug_why_not_panel.hpp"
#include "components.hpp"
#include "debug_timeline_bar.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QStandardItemModel>
#include <QTreeView>
#include <QVBoxLayout>

DebugDiagnosticsPanel::DebugDiagnosticsPanel(QWidget *parent) : QWidget(parent) {
    using quesail::ui::debug_helpers::makeCell;
    using quesail::ui::debug_helpers::makeDebugTable;
    using Icon = quesail::ui::QuickActionIcon;

    setObjectName(QStringLiteral("debugDiagnosticsPanel"));
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    // Slice indicator bar (hidden until user activates dynamic slicing).
    sliceBanner_ = new QWidget(this);
    sliceBanner_->setObjectName(QStringLiteral("debugSliceBanner"));
    sliceBanner_->setAutoFillBackground(true);
    auto *sliceLayout = new QHBoxLayout(sliceBanner_);
    sliceLayout->setContentsMargins(8, 3, 8, 3);
    sliceLayout->setSpacing(8);
    sliceLabel_ = new QLabel(sliceBanner_);
    sliceLabel_->setTextFormat(Qt::PlainText);
    clearSliceBtn_ = new quesail::ui::Button(
        QStringLiteral("清除切片"), QStringLiteral("debugClearSlice"), Icon::Close);
    sliceLayout->addWidget(sliceLabel_, 1);
    sliceLayout->addWidget(clearSliceBtn_);
    layout->addWidget(sliceBanner_);
    sliceBanner_->hide();

    // Why-Not / WHERE funnel section.
    auto *wnRow = new QHBoxLayout;
    whyNotBtn_ = new quesail::ui::Button(
        QStringLiteral("分析当前 SQL 条件漏斗"), QStringLiteral("debugWhyNotRun"), Icon::Filter);
    whyNotBtn_->setToolTip(
        QStringLiteral("代入当前变量值，逐步统计 WHERE 子句过滤行数并定位归零条件"));
    whyNotSummary_ = new QLabel(this);
    whyNotSummary_->setObjectName(QStringLiteral("debugWhyNotSummary"));
    whyNotSummary_->setTextFormat(Qt::PlainText);
    whyNotSummary_->setWordWrap(true);
    wnRow->addWidget(whyNotBtn_);
    wnRow->addWidget(whyNotSummary_, 1);
    layout->addLayout(wnRow);

    whyNotView_ = makeDebugTable(
        whyNotModel_,
        QStringList{QStringLiteral("步骤 / 谓词条件"), QStringLiteral("剩余行数"),
                    QStringLiteral("过滤行数"), QStringLiteral("诊断")},
        this);
    whyNotView_->setObjectName(QStringLiteral("debugWhyNotTable"));
    whyNotView_->setRootIsDecorated(false);
    whyNotView_->setMaximumHeight(140);
    layout->addWidget(whyNotView_);

    // Uncommitted transaction live peek section.
    auto *peekRow = new QHBoxLayout;
    peekInput_ = new quesail::ui::TextInput(this);
    peekInput_->setObjectName(QStringLiteral("debugPeekSql"));
    peekInput_->setPlaceholderText(
        QStringLiteral("输入只读 SELECT 透视未提交事务数据（自动代入当前变量），如 SELECT * FROM orders LIMIT 20"));
    peekBtn_ = new quesail::ui::Button(
        QStringLiteral("透视事务数据"), QStringLiteral("debugPeekRun"), Icon::Search);
    peekBtn_->setEnabled(false);
    peekStatus_ = new QLabel(this);
    peekStatus_->setObjectName(QStringLiteral("debugPeekStatus"));
    peekStatus_->setTextFormat(Qt::PlainText);
    peekRow->addWidget(peekInput_, 1);
    peekRow->addWidget(peekBtn_);
    layout->addLayout(peekRow);
    layout->addWidget(peekStatus_);

    peekView_ = makeDebugTable(peekModel_, QStringList{QStringLiteral("结果")}, this);
    peekView_->setObjectName(QStringLiteral("debugPeekTable"));
    peekView_->setRootIsDecorated(false);
    layout->addWidget(peekView_, 1);

    connect(clearSliceBtn_, &QToolButton::clicked, this, [this] {
        clearSliceBanner();
        emit clearSliceRequested();
    });
    connect(whyNotBtn_, &QToolButton::clicked, this,
            &DebugDiagnosticsPanel::whyNotRequested);
    connect(peekBtn_, &QToolButton::clicked, this, [this] {
        const QString sql = peekInput_->text().trimmed();
        if (sql.isEmpty())
            return;
        peekStatus_->setText(quesail::trText(QStringLiteral("正在透视未提交事务数据…")));
        emit peekRequested(sql);
    });
    connect(peekInput_, &QLineEdit::returnPressed, peekBtn_, &QToolButton::click);

    applyTheme();
}

void DebugDiagnosticsPanel::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    QPalette bannerPal = sliceBanner_->palette();
    bannerPal.setColor(QPalette::Window, QColor(c.accentSoft));
    sliceBanner_->setPalette(bannerPal);
    QPalette labelPal = sliceLabel_->palette();
    labelPal.setColor(QPalette::WindowText, QColor(c.textPrimary));
    sliceLabel_->setPalette(labelPal);
}

void DebugDiagnosticsPanel::setPeekAvailable(bool available) {
    peekAvailable_ = available;
    peekBtn_->setEnabled(available);
    peekInput_->setEnabled(available);
    if (!available && peekStatus_->text().isEmpty()) {
        peekStatus_->setText(quesail::trText(
            QStringLiteral("仅在 MySQL 调试会话暂停期间可透视未提交事务数据。")));
    } else if (available) {
        peekStatus_->setText(quesail::trText(
            QStringLiteral("目标会话暂停中，可查询未提交变更（最多返回 50 行）。")));
    }
}

void DebugDiagnosticsPanel::showWhyNotReport(const quesail::WhyNotReport &report) {
    using quesail::ui::debug_helpers::makeCell;
    const auto &c = quesail::activeThemeSpec().colors;
    whyNotModel_->removeRows(0, whyNotModel_->rowCount());
    culpritPresent_ = false;
    if (!report.error.isEmpty()) {
        whyNotSummary_->setText(report.error);
        return;
    }
    whyNotSummary_->setText(report.summary);
    for (const auto &step : report.steps) {
        auto *pred = makeCell(step.predicate);
        auto *rem = makeCell(step.remainingRows >= 0
                                 ? QString::number(step.remainingRows)
                                 : QStringLiteral("-"));
        auto *drop = makeCell(step.droppedRows > 0
                                  ? QStringLiteral("-") + QString::number(step.droppedRows)
                                  : QStringLiteral("0"));
        const QString note = !step.error.isEmpty()
                                 ? step.error
                                 : step.isCulprit
                                       ? quesail::trText(QStringLiteral("归零 / 最大过滤"))
                                       : QString{};
        auto *diag = makeCell(note);
        if (step.isCulprit) {
            culpritPresent_ = true;
            const QColor bg(c.badgeProdBg), fg(c.badgeProdFg);
            for (auto *item : {pred, rem, drop, diag}) {
                item->setBackground(bg);
                item->setForeground(fg);
            }
        } else if (!step.error.isEmpty()) {
            diag->setForeground(QColor(c.danger));
        }
        whyNotModel_->appendRow({pred, rem, drop, diag});
    }
}

void DebugDiagnosticsPanel::showPeekResult(const quesail::QueryResult &result) {
    using quesail::ui::debug_helpers::makeCell;
    peekModel_->clear();
    if (!result.error.isEmpty()) {
        peekModel_->setHorizontalHeaderLabels(QStringList{QStringLiteral("结果")});
        peekStatus_->setText(result.error);
        return;
    }
    peekModel_->setHorizontalHeaderLabels(
        result.columns.isEmpty() ? QStringList{QStringLiteral("结果")} : result.columns);
    for (const auto &row : result.rows) {
        QList<QStandardItem *> items;
        items.reserve(int(row.size()));
        for (const auto &cell : row) {
            items << makeCell(cell.isNull() || !cell.isValid()
                                  ? QStringLiteral("NULL")
                                  : cell.toString());
        }
        peekModel_->appendRow(items);
    }
    peekStatus_->setText(
        quesail::trText(QStringLiteral("已透视 %1 行未提交数据（仅只读查看，结束时仍会回滚）。"))
            .arg(int(result.rows.size())));
}

void DebugDiagnosticsPanel::setSliceBanner(const QString &varName,
                                           int writeCount, int readCount) {
    sliceLabel_->setText(
        quesail::trText(QStringLiteral("动态切片 · 变量 %1（写入 %2 行 · 读取 %3 行）"))
            .arg(varName)
            .arg(writeCount)
            .arg(readCount));
    sliceBanner_->show();
}

void DebugDiagnosticsPanel::clearSliceBanner() {
    sliceLabel_->clear();
    sliceBanner_->hide();
}

void DebugDiagnosticsPanel::clearAll() {
    clearSliceBanner();
    whyNotSummary_->clear();
    whyNotModel_->removeRows(0, whyNotModel_->rowCount());
    peekModel_->clear();
    peekModel_->setHorizontalHeaderLabels(QStringList{QStringLiteral("结果")});
    peekStatus_->clear();
    culpritPresent_ = false;
}

QString DebugDiagnosticsPanel::whyNotSummaryText() const {
    return whyNotSummary_->text();
}

int DebugDiagnosticsPanel::whyNotRowCount() const {
    return whyNotModel_->rowCount();
}

int DebugDiagnosticsPanel::peekRowCount() const {
    return peekModel_->rowCount();
}

bool DebugDiagnosticsPanel::hasCulpritRow() const {
    return culpritPresent_;
}
