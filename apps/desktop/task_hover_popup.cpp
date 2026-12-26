// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "task_hover_popup.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMouseEvent>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {
using Icon = QuickActionIcon;

constexpr int kPopupWidth = 416;
constexpr int kPopupMaxRows = 10;
constexpr int kInlineIconSpacing = 2;
constexpr int kRightActionColMinWidth = 24 * 3 + kInlineIconSpacing * 2;

QStringList resolvedTaskArtifacts(const TaskInfo& task) {
    if (!task.artifacts.isEmpty())
        return task.artifacts;
    if (task.state == TaskState::Succeeded && !task.spec.output.isEmpty() &&
        QFileInfo::exists(task.spec.output)) {
        return {QFileInfo(task.spec.output).absoluteFilePath()};
    }
    return {};
}

Icon stateIcon(TaskState state) {
    switch (state) {
    case TaskState::Queued: return Icon::Events;
    case TaskState::Running: return Icon::Run;
    case TaskState::Cancelling: return Icon::Pause;
    case TaskState::Succeeded: return Icon::Check;
    case TaskState::Failed: return Icon::Info;
    case TaskState::Cancelled: return Icon::Stop;
    }
    return Icon::Tasks;
}

QColor stateColor(TaskState state) {
    const auto& c = quesail::activeThemeSpec().colors;
    switch (state) {
    case TaskState::Succeeded: return parseThemeColor(c.success, parseThemeColor(c.accentText, Qt::darkGreen));
    case TaskState::Failed: return parseThemeColor(c.danger, Qt::red);
    case TaskState::Running:
    case TaskState::Queued: return parseThemeColor(c.accentText, Qt::blue);
    case TaskState::Cancelling: return parseThemeColor(c.warning, parseThemeColor(c.textSecondary, Qt::darkYellow));
    case TaskState::Cancelled: break;
    }
    return parseThemeColor(c.textMuted, parseThemeColor(c.textSecondary, Qt::gray));
}

QString shortAmount(qint64 value, TaskUnit unit) {
    if (unit == TaskUnit::Bytes)
        return QLocale().formattedDataSize(value);
    const QString count = QLocale().toString(value);
    switch (unit) {
    case TaskUnit::Rows: return quesail::trText(QStringLiteral("%1 行")).arg(count);
    case TaskUnit::Pages: return quesail::trText(QStringLiteral("%1 页")).arg(count);
    case TaskUnit::Tables: return quesail::trText(QStringLiteral("%1 张表")).arg(count);
    case TaskUnit::Statements: return quesail::trText(QStringLiteral("%1 条语句")).arg(count);
    case TaskUnit::Files: return quesail::trText(QStringLiteral("%1 个文件")).arg(count);
    case TaskUnit::Items: return quesail::trText(QStringLiteral("%1 项")).arg(count);
    case TaskUnit::Bytes: break;
    }
    return count;
}

QString rowSummary(const TaskInfo& task) {
    QStringList parts;
    if (!task.spec.scope.isEmpty())
        parts << task.spec.scope;
    if (task.active()) {
        if (task.progress.total > 0)
            parts << (shortAmount(task.progress.done, task.progress.unit) + QStringLiteral(" / ") +
                      shortAmount(task.progress.total, task.progress.unit));
        else if (task.progress.done > 0)
            parts << shortAmount(task.progress.done, task.progress.unit);
        else if (!task.progress.phase.isEmpty())
            parts << task.progress.phase;
    } else if (!task.error.isEmpty()) {
        parts << task.error.section(QLatin1Char('\n'), 0, 0).left(80);
    } else if (!task.detail.isEmpty()) {
        parts << task.detail.section(QLatin1Char('\n'), 0, 0).left(80);
    }
    return parts.join(QStringLiteral(" · "));
}

QString rowTimeText(const QDateTime& dt) {
    if (!dt.isValid())
        return {};
    if (dt.date() == QDate::currentDate())
        return dt.time().toString(QStringLiteral("HH:mm"));
    return dt.toString(QStringLiteral("MM-dd HH:mm"));
}

class TaskHoverRow final : public QFrame {
public:
    TaskHoverRow(const QString& taskId, QWidget* parent, std::function<void(const QString&)> onClick)
        : QFrame(parent), taskId_(taskId), onClick_(std::move(onClick)) {
        setObjectName(QStringLiteral("taskHoverRow"));
        setCursor(Qt::PointingHandCursor);
    }

protected:
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->pos()) && onClick_)
            onClick_(taskId_);
        QFrame::mouseReleaseEvent(event);
    }

private:
    QString taskId_;
    std::function<void(const QString&)> onClick_;
};

PushButton* makeInlineIconButton(QWidget* parent, const QString& objName, Icon icon, const QString& tip) {
    auto* btn = new PushButton(QString(), parent);
    btn->setObjectName(objName);
    btn->setFlat(true);
    btn->setFixedSize(24, 24);
    btn->setIconSize(QSize(14, 14));
    btn->setToolTip(tip);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setIcon(quickActionIcon(icon, false, parseThemeColor(quesail::activeThemeSpec().colors.textSecondary, Qt::gray)));
    return btn;
}

} // namespace

TaskHoverPopup::TaskHoverPopup(BackgroundTasks& tasks, QWidget& owner)
    : PopupSurface(&owner, Qt::Tool | Qt::WindowDoesNotAcceptFocus), tasks_(tasks) {
    setObjectName(QStringLiteral("taskCenterHoverPopup"));
    setAttribute(Qt::WA_ShowWithoutActivating);
    setFocusPolicy(Qt::NoFocus);
    setFixedWidth(kPopupWidth);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 9, 10, 8);
    root->setSpacing(6);

    auto* header = new QHBoxLayout;
    header->setSpacing(6);
    auto* glyph = new QLabel(this);
    glyph->setFixedSize(16, 16);
    bindThemeRefresh(glyph, [glyph] {
        const auto c = quesail::activeThemeSpec().colors;
        glyph->setPixmap(quickActionIcon(Icon::Tasks, false, parseThemeColor(c.accentText, Qt::blue)).pixmap(15, 15));
    });
    header->addWidget(glyph);
    auto* heading = new QLabel(QStringLiteral("后台任务"), this);
    heading->setObjectName(QStringLiteral("taskHoverHeading"));
    header->addWidget(heading);
    countLabel_ = new QLabel(this);
    countLabel_->setObjectName(QStringLiteral("taskHoverCount"));
    header->addWidget(countLabel_);
    header->addStretch();

    clearButton_ = new PushButton(QStringLiteral("清理"), this);
    clearButton_->setObjectName(QStringLiteral("taskHoverClearFinished"));
    clearButton_->setFlat(true);
    clearButton_->setFocusPolicy(Qt::NoFocus);
    openAllButton_ = new PushButton(QStringLiteral("全部"), this);
    openAllButton_->setObjectName(QStringLiteral("taskHoverOpenDialog"));
    openAllButton_->setFlat(true);
    openAllButton_->setFocusPolicy(Qt::NoFocus);
    header->addWidget(clearButton_);
    header->addWidget(openAllButton_);
    root->addLayout(header);

    auto* divider = new QFrame(this);
    divider->setObjectName(QStringLiteral("taskHoverDivider"));
    divider->setFrameShape(QFrame::HLine);
    divider->setFixedHeight(1);
    root->addWidget(divider);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setObjectName(QStringLiteral("taskHoverScroll"));
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->setMaximumHeight(290);

    listContainer_ = new QWidget(scrollArea_);
    listContainer_->setObjectName(QStringLiteral("taskHoverList"));
    listLayout_ = new QVBoxLayout(listContainer_);
    listLayout_->setContentsMargins(0, 2, 0, 2);
    listLayout_->setSpacing(4);
    emptyLabel_ = new QLabel(QStringLiteral("暂无后台任务"), listContainer_);
    emptyLabel_->setObjectName(QStringLiteral("taskHoverEmpty"));
    emptyLabel_->setAlignment(Qt::AlignCenter);
    emptyLabel_->setMinimumHeight(54);
    listLayout_->addWidget(emptyLabel_);
    listLayout_->addStretch();
    scrollArea_->setWidget(listContainer_);
    root->addWidget(scrollArea_);

    auto* footer = new QLabel(QStringLiteral("点击左下角「任务」打开完整任务窗口"), this);
    footer->setObjectName(QStringLiteral("taskHoverFooter"));
    root->addWidget(footer);

    bindThemeRefresh(this, [this] {
        const auto& c = quesail::activeThemeSpec().colors;
        setStyleSheet(
            QStringLiteral(
                "QLabel#taskHoverHeading { color:%1; font-weight:600; font-size:12px; background:transparent; }"
                "QLabel#taskHoverCount { color:%2; font-size:11px; background:transparent; }"
                "QLabel#taskHoverEmpty, QLabel#taskHoverFooter { color:%3; font-size:11px; background:transparent; }"
                "QFrame#taskHoverDivider { background:%4; border:0; }"
                "QScrollArea#taskHoverScroll, QWidget#taskHoverList, QWidget#taskHoverRightCol { background:transparent; border:0; }"
                "QFrame#taskHoverRow { background:%5; border:1px solid transparent; border-radius:6px; }"
                "QFrame#taskHoverRow:hover { background:%6; border-color:%4; }"
                "QLabel#taskHoverRowTitle { color:%1; font-size:12px; font-weight:500; background:transparent; }"
                "QLabel#taskHoverRowSub { color:%2; font-size:11px; background:transparent; }"
                "QLabel#taskHoverRowTime { color:%3; font-size:10px; background:transparent; }"
                "QPushButton#taskHoverClearFinished, QPushButton#taskHoverOpenDialog { color:%7; font-size:11px; padding:2px 6px; border:0; border-radius:4px; background:transparent; }"
                "QPushButton#taskHoverClearFinished:hover, QPushButton#taskHoverOpenDialog:hover { background:%6; }"
                "QPushButton#taskHoverClearFinished:disabled { color:%3; }")
                .arg(c.textPrimary, c.textSecondary, c.textMuted, c.borderSubtle,
                     c.bgCanvas, c.bgHover, c.accentText));
        if (isVisible())
            refresh();
    });

    connect(clearButton_, &QPushButton::clicked, this, [this] {
        tasks_.clearFinished();
    });
    connect(openAllButton_, &QPushButton::clicked, this, [this] {
        emit openDialogRequested({});
    });
}

void TaskHoverPopup::refresh() {
    while (listLayout_->count() > 0) {
        QLayoutItem* item = listLayout_->takeAt(0);
        if (QWidget* w = item->widget()) {
            if (w == emptyLabel_) {
                w->hide();
            } else {
                w->deleteLater();
            }
        }
        delete item;
    }

    const auto all = tasks_.history();
    const int active = tasks_.activeCount();
    countLabel_->setText(quesail::trText(QStringLiteral("%1 进行中 / %2")).arg(active).arg(all.size()));
    clearButton_->setEnabled(all.size() > active);

    if (all.isEmpty()) {
        listLayout_->addWidget(emptyLabel_);
        emptyLabel_->show();
        listLayout_->addStretch();
        scrollArea_->setFixedHeight(64);
        adjustSize();
        return;
    }

    const int shown = std::min(int(all.size()), kPopupMaxRows);
    const auto& c = quesail::activeThemeSpec().colors;
    QFont timeFont = font();
    timeFont.setPixelSize(10);
    const int rightColWidth = std::max(
        kRightActionColMinWidth,
        QFontMetrics(timeFont).horizontalAdvance(QStringLiteral("88-88 88:88")) + 4);
    for (int i = 0; i < shown; ++i) {
        const TaskInfo& task = all.at(i);
        auto* row = new TaskHoverRow(task.id, listContainer_, [this](const QString& id) {
            emit openDialogRequested(id);
        });
        auto* rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(8, 6, 6, 6);
        rowLayout->setSpacing(7);

        auto* iconLabel = new QLabel(row);
        iconLabel->setFixedSize(16, 16);
        iconLabel->setPixmap(quickActionIcon(stateIcon(task.state), false, stateColor(task.state)).pixmap(14, 14));
        rowLayout->addWidget(iconLabel, 0, Qt::AlignVCenter);

        auto* textCol = new QVBoxLayout;
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(1);
        auto* titleLabel = new QLabel(task.spec.title, row);
        titleLabel->setObjectName(QStringLiteral("taskHoverRowTitle"));
        titleLabel->setProperty("i18nSkip", true);
        titleLabel->setTextFormat(Qt::PlainText);
        const QString titleText = titleLabel->fontMetrics().elidedText(task.spec.title, Qt::ElideRight, 210);
        titleLabel->setText(titleText);
        titleLabel->setToolTip(task.spec.title);
        textCol->addWidget(titleLabel);

        const QString sub = rowSummary(task);
        if (!sub.isEmpty()) {
            auto* subLabel = new QLabel(row);
            subLabel->setObjectName(QStringLiteral("taskHoverRowSub"));
            subLabel->setProperty("i18nSkip", true);
            subLabel->setTextFormat(Qt::PlainText);
            subLabel->setText(subLabel->fontMetrics().elidedText(sub, Qt::ElideRight, 225));
            subLabel->setToolTip(sub);
            textCol->addWidget(subLabel);
        }
        rowLayout->addLayout(textCol, 1);

        auto* rightBox = new QWidget(row);
        rightBox->setObjectName(QStringLiteral("taskHoverRightCol"));
        rightBox->setFixedWidth(rightColWidth);
        auto* rightCol = new QVBoxLayout(rightBox);
        rightCol->setContentsMargins(0, 0, 0, 0);
        rightCol->setSpacing(2);
        auto* timeLabel = new QLabel(rowTimeText(task.submittedAt), rightBox);
        timeLabel->setObjectName(QStringLiteral("taskHoverRowTime"));
        timeLabel->setAlignment(Qt::AlignRight);
        rightCol->addWidget(timeLabel);

        auto* btnRow = new QHBoxLayout;
        btnRow->setContentsMargins(0, 0, 0, 0);
        btnRow->setSpacing(kInlineIconSpacing);
        const QString taskId = task.id;
        if (task.active()) {
            if (task.state != TaskState::Cancelling) {
                auto* stopBtn = makeInlineIconButton(rightBox, QStringLiteral("taskHoverCancelBtn"),
                                                     Icon::Stop, quesail::trText(QStringLiteral("取消任务")));
                connect(stopBtn, &QPushButton::clicked, this, [this, taskId] {
                    tasks_.cancel(taskId);
                });
                btnRow->addWidget(stopBtn);
            }
        } else {
            const QStringList files = resolvedTaskArtifacts(task);
            if (!files.isEmpty()) {
                const QString firstFile = files.front();
                auto* fileBtn = makeInlineIconButton(rightBox, QStringLiteral("taskHoverOpenFileBtn"),
                                                     Icon::Document, quesail::trText(QStringLiteral("打开文件")));
                fileBtn->setIcon(quickActionIcon(Icon::Document, false, parseThemeColor(c.accentText, Qt::blue)));
                connect(fileBtn, &QPushButton::clicked, this, [this, firstFile] {
                    emit openArtifactRequested(firstFile, false);
                });
                auto* dirBtn = makeInlineIconButton(rightBox, QStringLiteral("taskHoverOpenFolderBtn"),
                                                    Icon::Open, quesail::trText(QStringLiteral("打开所在文件夹")));
                connect(dirBtn, &QPushButton::clicked, this, [this, firstFile] {
                    emit openArtifactRequested(firstFile, true);
                });
                btnRow->addWidget(fileBtn);
                btnRow->addWidget(dirBtn);
            }
            auto* delBtn = makeInlineIconButton(rightBox, QStringLiteral("taskHoverDeleteBtn"),
                                                Icon::Remove, quesail::trText(QStringLiteral("删除任务")));
            connect(delBtn, &QPushButton::clicked, this, [this, taskId] {
                tasks_.removeTask(taskId);
            });
            btnRow->addWidget(delBtn);
        }
        btnRow->addStretch(1);
        rightCol->addLayout(btnRow);
        rowLayout->addWidget(rightBox, 0);

        listLayout_->addWidget(row);
    }
    listLayout_->addStretch();
    const int contentHeight = std::min(290, shown * 52 + 8);
    scrollArea_->setFixedHeight(contentHeight);
    adjustSize();
}

void TaskHoverPopup::showAbove(QWidget* anchor) {
    if (!anchor)
        return;
    refresh();
    const QPoint topRight = anchor->mapToGlobal(QPoint(anchor->width(), 0));
    QPoint pos(topRight.x() - width(), topRight.y() - height() - 6);
    if (QScreen* screen = anchor->screen()) {
        const QRect avail = screen->availableGeometry();
        pos.setX(std::clamp(pos.x(), avail.left() + 4, std::max(avail.left() + 4, avail.right() - width() - 4)));
        if (pos.y() < avail.top() + 4)
            pos.setY(topRight.y() + anchor->height() + 6);
    }
    move(pos);
    show();
    raise();
}

} // namespace quesail::ui
