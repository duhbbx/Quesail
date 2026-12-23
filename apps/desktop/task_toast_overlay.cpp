// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "task_toast_overlay.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "single_line_status_label.hpp"

#include <QDateTime>
#include <QEvent>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QStatusBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace quesail::ui {
namespace {
using Icon = QuickActionIcon;

constexpr int kOverlayWidth = 348;
constexpr int kOverlayMarginRight = 14;
constexpr int kOverlayMarginBottom = 10;

QStringList resolvedToastArtifacts(const TaskInfo& task) {
    if (!task.artifacts.isEmpty())
        return task.artifacts;
    if (task.state == TaskState::Succeeded && !task.spec.output.isEmpty() &&
        QFileInfo::exists(task.spec.output)) {
        return {QFileInfo(task.spec.output).absoluteFilePath()};
    }
    return {};
}

QString formatUnitAmount(qint64 value, TaskUnit unit) {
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

Icon toastStateIcon(TaskState state) {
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

QColor toastStateColor(TaskState state) {
    const auto& c = quesail::activeThemeSpec().colors;
    switch (state) {
    case TaskState::Succeeded: return parseThemeColor(c.success, parseThemeColor(c.accentText, Qt::darkGreen));
    case TaskState::Failed: return parseThemeColor(c.danger, Qt::red);
    case TaskState::Running: return parseThemeColor(c.accentText, Qt::blue);
    case TaskState::Queued: return parseThemeColor(c.textSecondary, Qt::gray);
    case TaskState::Cancelling: return parseThemeColor(c.warning, parseThemeColor(c.textSecondary, Qt::darkYellow));
    case TaskState::Cancelled: break;
    }
    return parseThemeColor(c.textMuted, parseThemeColor(c.textSecondary, Qt::gray));
}

QString toastTitleSuffix(TaskState state) {
    switch (state) {
    case TaskState::Succeeded: return quesail::trText(QStringLiteral("已完成"));
    case TaskState::Failed: return quesail::trText(QStringLiteral("执行失败"));
    case TaskState::Cancelled: return quesail::trText(QStringLiteral("已取消"));
    default: return {};
    }
}

PushButton* makeToastIconButton(QWidget* parent, const QString& objName, Icon icon, const QString& tip) {
    auto* btn = new PushButton(QString(), parent);
    btn->setObjectName(objName);
    btn->setFlat(true);
    btn->setFixedSize(22, 22);
    btn->setIconSize(QSize(13, 13));
    btn->setToolTip(tip);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setIcon(quickActionIcon(icon, false, parseThemeColor(quesail::activeThemeSpec().colors.textSecondary, Qt::gray)));
    return btn;
}

PushButton* makeToastActionButton(QWidget* parent, const QString& objName, const QString& text) {
    auto* btn = new PushButton(text, parent);
    btn->setObjectName(objName);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

class ToastProgressBar final : public QWidget {
public:
    explicit ToastProgressBar(QWidget* parent = nullptr) : QWidget(parent) {
        setFixedHeight(4);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }

    void setState(TaskProgressMode mode, int percent, TaskState state, int phase) {
        if (mode_ == mode && percent_ == percent && state_ == state && phase_ == phase)
            return;
        mode_ = mode;
        percent_ = percent;
        state_ = state;
        phase_ = phase;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = rect();
        const auto& c = quesail::activeThemeSpec().colors;
        const QColor track = parseThemeColor(c.bgSubtle, palette().window().color());
        const qreal radius = r.height() / 2.0;

        QPainterPath trackPath;
        trackPath.addRoundedRect(r, radius, radius);
        p.fillPath(trackPath, track);

        if (state_ == TaskState::Queued)
            return;

        QColor fill = toastStateColor(state_);
        p.setClipPath(trackPath);

        if (mode_ == TaskProgressMode::Determinate) {
            const qreal frac = qBound<qreal>(0.0, percent_ / 100.0, 1.0);
            if (frac > 0.0)
                p.fillRect(QRectF(0.0, 0.0, r.width() * frac, r.height()), fill);
        } else if (mode_ == TaskProgressMode::MultiStage) {
            const qreal baseFrac = qBound<qreal>(0.0, percent_ / 100.0, 0.98);
            if (baseFrac > 0.0)
                p.fillRect(QRectF(0.0, 0.0, r.width() * baseFrac, r.height()), fill);
            const qreal segW = qMax<qreal>(28.0, r.width() * 0.22);
            const qreal startX = r.width() * baseFrac;
            const qreal span = qMax<qreal>(1.0, r.width() - startX + segW);
            const qreal offset = std::fmod(double(phase_) * 8.0, double(span)) - segW;
            QColor glow = fill;
            glow.setAlpha(155);
            p.fillRect(QRectF(startX + offset, 0.0, segW, r.height()), glow);
        } else {
            const qreal segW = qMax<qreal>(36.0, r.width() * 0.28);
            const qreal span = r.width() + segW;
            const qreal offset = std::fmod(double(phase_) * 10.0, double(span)) - segW;
            p.fillRect(QRectF(offset, 0.0, segW, r.height()), fill);
        }
    }

private:
    TaskProgressMode mode_ = TaskProgressMode::IndeterminatePhase;
    int percent_ = -1;
    TaskState state_ = TaskState::Running;
    int phase_ = 0;
};

int taskPriorityBucket(const TaskInfo& task) {
    // Higher number = higher priority (placed closer to the bottom-right corner).
    if (!task.active())
        return 3;
    if (task.state == TaskState::Running || task.state == TaskState::Cancelling)
        return 2;
    return 1; // Queued
}

bool isHigherPriority(const TaskInfo& a, const TaskInfo& b) {
    const int ba = taskPriorityBucket(a);
    const int bb = taskPriorityBucket(b);
    if (ba != bb)
        return ba > bb;
    if (ba == 3) {
        if (a.finishedAt != b.finishedAt)
            return a.finishedAt > b.finishedAt;
        if (a.state == TaskState::Failed && b.state != TaskState::Failed)
            return true;
        if (b.state == TaskState::Failed && a.state != TaskState::Failed)
            return false;
    } else if (ba == 2) {
        if (a.submittedAt != b.submittedAt)
            return a.submittedAt > b.submittedAt;
    } else {
        // Queued: oldest waiting first so user sees which runs next.
        if (a.submittedAt != b.submittedAt)
            return a.submittedAt < b.submittedAt;
    }
    return a.id > b.id;
}

} // namespace

QString formatTaskDuration(qint64 elapsedMs) {
    const qint64 totalSec = qMax<qint64>(0, elapsedMs / 1000);
    const qint64 h = totalSec / 3600;
    const qint64 m = (totalSec % 3600) / 60;
    const qint64 s = totalSec % 60;
    if (h > 0)
        return QStringLiteral("%1:%2:%3").arg(h).arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(s, 2, 10, QLatin1Char('0'));
}

TaskProgressSummary describeTaskProgress(const TaskInfo& task, qint64 elapsedMs) {
    TaskProgressSummary out;
    const auto& p = task.progress;
    const QString elapsed = elapsedMs >= 1000 ? formatTaskDuration(elapsedMs) : QString{};
    QStringList parts;

    if (p.percentOverride >= 0) {
        out.mode = TaskProgressMode::Determinate;
        out.percent = qBound(0, p.percentOverride, 100);
        out.badgeText = QStringLiteral("%1%").arg(out.percent);
        if (p.stageCount > 1 && p.stageIndex > 0)
            parts << quesail::trText(QStringLiteral("步骤 %1/%2")).arg(p.stageIndex).arg(p.stageCount);
        if (!p.phase.isEmpty())
            parts << p.phase;
        if (p.total > 0)
            parts << (formatUnitAmount(p.done, p.unit) + QStringLiteral(" / ") + formatUnitAmount(p.total, p.unit));
        else if (p.done > 0)
            parts << formatUnitAmount(p.done, p.unit);
        if (p.secondaryDone > 0)
            parts << formatUnitAmount(p.secondaryDone, p.secondaryUnit);
        if (!elapsed.isEmpty())
            parts << elapsed;
        out.detailText = parts.join(QStringLiteral(" · "));
        return out;
    }

    if (p.total > 0) {
        out.mode = TaskProgressMode::Determinate;
        out.percent = qBound(0, int(std::round(100.0 * double(p.done) / double(p.total))), 100);
        out.badgeText = QStringLiteral("%1%").arg(out.percent);
        if (p.stageCount > 1 && p.stageIndex > 0)
            parts << quesail::trText(QStringLiteral("步骤 %1/%2")).arg(p.stageIndex).arg(p.stageCount);
        if (!p.phase.isEmpty())
            parts << p.phase;
        parts << (formatUnitAmount(p.done, p.unit) + QStringLiteral(" / ") + formatUnitAmount(p.total, p.unit));
        if (p.secondaryDone > 0)
            parts << formatUnitAmount(p.secondaryDone, p.secondaryUnit);
        if (!elapsed.isEmpty())
            parts << elapsed;
        out.detailText = parts.join(QStringLiteral(" · "));
        return out;
    }

    if (p.stageCount > 1 && p.stageIndex > 0) {
        out.mode = TaskProgressMode::MultiStage;
        const int clampedStage = qBound(1, p.stageIndex, p.stageCount);
        out.percent = qBound(0, int(100.0 * double(clampedStage - 1) / double(p.stageCount)), 99);
        out.badgeText = QStringLiteral("%1/%2").arg(clampedStage).arg(p.stageCount);
        parts << quesail::trText(QStringLiteral("步骤 %1/%2")).arg(clampedStage).arg(p.stageCount);
        if (!p.phase.isEmpty())
            parts << p.phase;
        if (p.done > 0)
            parts << formatUnitAmount(p.done, p.unit);
        if (p.secondaryDone > 0)
            parts << formatUnitAmount(p.secondaryDone, p.secondaryUnit);
        if (!elapsed.isEmpty())
            parts << elapsed;
        out.detailText = parts.join(QStringLiteral(" · "));
        return out;
    }

    if (p.done > 0) {
        out.mode = TaskProgressMode::IndeterminateCounter;
        out.percent = -1;
        out.badgeText = elapsed;
        if (!p.phase.isEmpty())
            parts << p.phase;
        parts << formatUnitAmount(p.done, p.unit);
        if (p.secondaryDone > 0)
            parts << formatUnitAmount(p.secondaryDone, p.secondaryUnit);
        if (!elapsed.isEmpty())
            parts << elapsed;
        out.detailText = parts.join(QStringLiteral(" · "));
        return out;
    }

    out.mode = TaskProgressMode::IndeterminatePhase;
    out.percent = -1;
    out.badgeText = elapsed;
    if (task.state == TaskState::Queued) {
        parts << quesail::trText(QStringLiteral("等待同资源任务完成"));
    } else if (task.state == TaskState::Cancelling) {
        parts << quesail::trText(QStringLiteral("正在停止"));
    } else if (!p.phase.isEmpty()) {
        parts << p.phase;
    } else {
        parts << quesail::trText(QStringLiteral("正在执行"));
    }
    if (!task.spec.scope.isEmpty())
        parts.prepend(task.spec.scope);
    out.detailText = parts.join(QStringLiteral(" · "));
    return out;
}

bool shouldPopupTaskCompletionToast(const TaskInfo& task,
                                    bool runningCardWasShown,
                                    qint64 elapsedMs,
                                    bool hasArtifacts) {
    if (task.state == TaskState::Failed)
        return true;
    if (task.state == TaskState::Succeeded)
        return hasArtifacts || runningCardWasShown || (!task.spec.silentSuccess && elapsedMs >= 300);
    if (task.state == TaskState::Cancelled)
        return runningCardWasShown;
    return false;
}

QVector<QString> orderToastTasksForStack(const QVector<TaskInfo>& visibleTasks) {
    QVector<TaskInfo> sorted = visibleTasks;
    std::sort(sorted.begin(), sorted.end(), isHigherPriority);
    // Reverse so highest-priority task sits at the bottom (last index).
    QVector<QString> out;
    out.reserve(sorted.size());
    for (int i = int(sorted.size()) - 1; i >= 0; --i)
        out.append(sorted.at(i).id);
    return out;
}

ToastStackSlice sliceToastStack(const QVector<TaskInfo>& visibleTasks, int maxVisible) {
    ToastStackSlice slice;
    const int cap = qMax(1, maxVisible);
    QVector<TaskInfo> sorted = visibleTasks;
    std::sort(sorted.begin(), sorted.end(), isHigherPriority);
    const int shown = qMin(cap, int(sorted.size()));
    slice.displayedTopToBottom.reserve(shown);
    for (int i = shown - 1; i >= 0; --i)
        slice.displayedTopToBottom.append(sorted.at(i).id);
    slice.hiddenCount = int(sorted.size()) - shown;
    for (int i = shown; i < sorted.size(); ++i) {
        if (sorted.at(i).active())
            ++slice.hiddenActiveCount;
        else
            ++slice.hiddenFinishedCount;
    }
    return slice;
}

class TaskToastCard final : public QFrame {
public:
    TaskToastCard(const QString& taskId, QWidget* parent)
        : QFrame(parent), taskId_(taskId) {
        setObjectName(QStringLiteral("taskToastCard"));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(13, 9, 10, 9);
        root->setSpacing(5);

        auto* topRow = new QHBoxLayout;
        topRow->setSpacing(6);
        iconLabel_ = new QLabel(this);
        iconLabel_->setFixedSize(16, 16);
        titleLabel_ = new SingleLineStatusLabel(this);
        titleLabel_->setObjectName(QStringLiteral("taskToastTitle"));
        titleLabel_->setProperty("i18nSkip", true);
        QFont tf = titleLabel_->font();
        tf.setBold(true);
        titleLabel_->setFont(tf);
        closeBtn_ = makeToastIconButton(
            this,
            QStringLiteral("taskToastClose"),
            Icon::Close,
            quesail::trText(QStringLiteral("隐藏卡片（任务继续在后台运行）")));
        topRow->addWidget(iconLabel_, 0, Qt::AlignVCenter);
        topRow->addWidget(titleLabel_, 1, Qt::AlignVCenter);
        topRow->addWidget(closeBtn_, 0, Qt::AlignVCenter);
        root->addLayout(topRow);

        detailLabel_ = new SingleLineStatusLabel(this);
        detailLabel_->setObjectName(QStringLiteral("taskToastDetail"));
        detailLabel_->setProperty("i18nSkip", true);
        root->addWidget(detailLabel_);

        progressRow_ = new QWidget(this);
        auto* pLayout = new QHBoxLayout(progressRow_);
        pLayout->setContentsMargins(0, 1, 0, 1);
        pLayout->setSpacing(8);
        progressBar_ = new ToastProgressBar(progressRow_);
        badgeLabel_ = new QLabel(progressRow_);
        badgeLabel_->setObjectName(QStringLiteral("taskToastBadge"));
        badgeLabel_->setProperty("i18nSkip", true);
        pLayout->addWidget(progressBar_, 1, Qt::AlignVCenter);
        pLayout->addWidget(badgeLabel_, 0, Qt::AlignVCenter);
        root->addWidget(progressRow_);

        auto* actionsRow = new QHBoxLayout;
        actionsRow->setContentsMargins(0, 1, 0, 0);
        actionsRow->setSpacing(6);
        actionsRow->addStretch(1);
        openFileBtn_ = makeToastActionButton(this, QStringLiteral("taskToastOpenFile"),
                                             quesail::trText(QStringLiteral("打开文件")));
        openFolderBtn_ = makeToastActionButton(this, QStringLiteral("taskToastOpenFolder"),
                                               quesail::trText(QStringLiteral("打开目录")));
        detailBtn_ = makeToastActionButton(this, QStringLiteral("taskToastDetailBtn"),
                                           quesail::trText(QStringLiteral("详情")));
        centerBtn_ = makeToastActionButton(this, QStringLiteral("taskToastCenterBtn"),
                                           quesail::trText(QStringLiteral("任务中心")));
        stopBtn_ = makeToastIconButton(this, QStringLiteral("taskToastStop"),
                                       Icon::Stop, quesail::trText(QStringLiteral("停止任务")));
        actionsRow->addWidget(openFileBtn_);
        actionsRow->addWidget(openFolderBtn_);
        actionsRow->addWidget(detailBtn_);
        actionsRow->addWidget(centerBtn_);
        actionsRow->addWidget(stopBtn_);
        root->addLayout(actionsRow);

        QObject::connect(closeBtn_, &QPushButton::clicked, this, [this] {
            if (onDismiss) onDismiss(taskId_);
        });
        QObject::connect(stopBtn_, &QPushButton::clicked, this, [this] {
            if (onCancel) onCancel(taskId_);
        });
        QObject::connect(detailBtn_, &QPushButton::clicked, this, [this] {
            if (isFailed_) {
                if (onInspectFailure) onInspectFailure(taskId_);
            } else {
                if (onRestoreOrigin) onRestoreOrigin(taskId_);
            }
        });
        QObject::connect(centerBtn_, &QPushButton::clicked, this, [this] {
            if (onOpenCenter) onOpenCenter(taskId_);
        });
        QObject::connect(openFileBtn_, &QPushButton::clicked, this, [this] {
            if (onOpenArtifact)
                onOpenArtifact(taskId_, false, openFileBtn_->mapToGlobal(QPoint(0, openFileBtn_->height())));
        });
        QObject::connect(openFolderBtn_, &QPushButton::clicked, this, [this] {
            if (onOpenArtifact)
                onOpenArtifact(taskId_, true, openFolderBtn_->mapToGlobal(QPoint(0, openFolderBtn_->height())));
        });

        applyTheme();
    }

    std::function<void(const QString&)> onDismiss;
    std::function<void(const QString&)> onCancel;
    std::function<void(const QString&)> onRestoreOrigin;
    std::function<void(const QString&)> onInspectFailure;
    std::function<void(const QString&)> onOpenCenter;
    std::function<void(const QString&, bool, const QPoint&)> onOpenArtifact;
    std::function<void(const QString&, bool)> onHoverChanged;

    void applyTheme() {
        const auto& c = quesail::activeThemeSpec().colors;
        const QString sig = c.bgSurface + QLatin1Char('|') + c.border + QLatin1Char('|') +
                            c.textPrimary + QLatin1Char('|') + c.textSecondary + QLatin1Char('|') +
                            QString::number(int(state_));
        if (themeSig_ == sig)
            return;
        themeSig_ = sig;
        setStyleSheet(QStringLiteral(
            "QFrame#taskToastCard { background:%1; border:1px solid %2; border-radius:8px; }"
            "QLabel#taskToastTitle { color:%3; background:transparent; }"
            "QLabel#taskToastDetail, QLabel#taskToastBadge { color:%4; background:transparent; font-size:11px; }"
            "QPushButton#taskToastClose, QPushButton#taskToastStop { border:none; background:transparent; border-radius:4px; }"
            "QPushButton#taskToastClose:hover, QPushButton#taskToastStop:hover { background:%5; }")
                          .arg(c.bgSurface, c.border, c.textPrimary, c.textSecondary, c.bgHover));
        iconLabel_->setPixmap(quickActionIcon(toastStateIcon(state_), false, toastStateColor(state_)).pixmap(14, 14));
        closeBtn_->setIcon(quickActionIcon(Icon::Close, false, parseThemeColor(c.textSecondary, Qt::gray)));
        stopBtn_->setIcon(quickActionIcon(Icon::Stop, false, parseThemeColor(c.danger, Qt::red)));
        update();
    }

    void updateFrom(const TaskInfo& task, qint64 elapsedMs, int animPhase, bool hasOrigin) {
        const bool stateChanged = (state_ != task.state);
        state_ = task.state;
        isFailed_ = (task.state == TaskState::Failed);
        const bool active = task.active();
        const QString suffix = toastTitleSuffix(task.state);
        const QString fullTitle = suffix.isEmpty()
            ? task.spec.title
            : (task.spec.title + QStringLiteral(" · ") + suffix);
        titleLabel_->setText(fullTitle);
        closeBtn_->setToolTip(active
            ? quesail::trText(QStringLiteral("隐藏卡片（任务继续在后台运行）"))
            : quesail::trText(QStringLiteral("关闭")));

        if (active) {
            const TaskProgressSummary prog = describeTaskProgress(task, elapsedMs);
            setStatusLabelTone(detailLabel_, {});
            detailLabel_->setText(prog.detailText);
            progressRow_->setVisible(true);
            progressBar_->setState(prog.mode, prog.percent, task.state, animPhase);
            badgeLabel_->setText(prog.badgeText);
            badgeLabel_->setVisible(!prog.badgeText.isEmpty());
            openFileBtn_->setVisible(false);
            openFolderBtn_->setVisible(false);
            detailBtn_->setText(quesail::trText(QStringLiteral("详情")));
            detailBtn_->setVisible(true);
            centerBtn_->setVisible(false);
            stopBtn_->setVisible(true);
            stopBtn_->setEnabled(task.state != TaskState::Cancelling);
        } else {
            progressRow_->setVisible(false);
            stopBtn_->setVisible(false);
            const QStringList artifacts = resolvedToastArtifacts(task);
            const bool hasArtifacts = (task.state == TaskState::Succeeded && !artifacts.isEmpty());
            if (task.state == TaskState::Failed) {
                setStatusLabelTone(detailLabel_, QStringLiteral("error"));
                detailLabel_->setText(task.error.isEmpty()
                    ? quesail::trText(QStringLiteral("任务执行失败"))
                    : task.error);
                openFileBtn_->setVisible(false);
                openFolderBtn_->setVisible(false);
                detailBtn_->setText(quesail::trText(QStringLiteral("查看详情")));
                detailBtn_->setVisible(true);
                centerBtn_->setText(quesail::trText(QStringLiteral("任务中心")));
                centerBtn_->setVisible(true);
            } else if (task.state == TaskState::Succeeded) {
                setStatusLabelTone(detailLabel_, QStringLiteral("success"));
                QStringList parts;
                if (!artifacts.isEmpty())
                    parts << QFileInfo(artifacts.first()).fileName();
                if (!task.detail.isEmpty())
                    parts << task.detail;
                if (elapsedMs > 0)
                    parts << quesail::trText(QStringLiteral("耗时 %1")).arg(quesail::formatElapsedDuration(elapsedMs));
                detailLabel_->setText(parts.isEmpty()
                    ? quesail::trText(QStringLiteral("执行完成"))
                    : parts.join(QStringLiteral(" · ")));
                openFileBtn_->setText(quesail::trText(QStringLiteral("打开文件")));
                openFolderBtn_->setText(quesail::trText(QStringLiteral("打开目录")));
                openFileBtn_->setVisible(hasArtifacts);
                openFolderBtn_->setVisible(hasArtifacts);
                detailBtn_->setText(quesail::trText(QStringLiteral("详情")));
                detailBtn_->setVisible(hasOrigin || !hasArtifacts);
                centerBtn_->setVisible(false);
            } else {
                setStatusLabelTone(detailLabel_, {});
                detailLabel_->setText(task.detail.isEmpty()
                    ? quesail::trText(QStringLiteral("任务已取消"))
                    : task.detail);
                openFileBtn_->setVisible(false);
                openFolderBtn_->setVisible(false);
                detailBtn_->setText(quesail::trText(QStringLiteral("详情")));
                detailBtn_->setVisible(hasOrigin);
                centerBtn_->setVisible(false);
            }
        }
        if (stateChanged)
            applyTheme();
        else
            progressBar_->update();
    }

protected:
    bool event(QEvent* e) override {
        if (e && e->type() == QEvent::Enter) {
            if (onHoverChanged) onHoverChanged(taskId_, true);
        } else if (e && e->type() == QEvent::Leave) {
            if (onHoverChanged) onHoverChanged(taskId_, false);
        }
        return QFrame::event(e);
    }

    void paintEvent(QPaintEvent* e) override {
        QFrame::paintEvent(e);
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor stripe = toastStateColor(state_);
        QPainterPath clip;
        clip.addRoundedRect(QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0), 7.0, 7.0);
        p.setClipPath(clip);
        p.fillRect(QRectF(1.0, 1.0, 3.0, height() - 2.0), stripe);
    }

private:
    QString taskId_;
    TaskState state_ = TaskState::Queued;
    bool isFailed_ = false;
    QString themeSig_;
    QLabel* iconLabel_ = nullptr;
    SingleLineStatusLabel* titleLabel_ = nullptr;
    SingleLineStatusLabel* detailLabel_ = nullptr;
    QWidget* progressRow_ = nullptr;
    ToastProgressBar* progressBar_ = nullptr;
    QLabel* badgeLabel_ = nullptr;
    PushButton* closeBtn_ = nullptr;
    PushButton* openFileBtn_ = nullptr;
    PushButton* openFolderBtn_ = nullptr;
    PushButton* detailBtn_ = nullptr;
    PushButton* centerBtn_ = nullptr;
    PushButton* stopBtn_ = nullptr;
};

TaskToastOverlay::TaskToastOverlay(BackgroundTasks& tasks, QWidget& ownerWindow, QStatusBar& statusBar)
    : QWidget(&ownerWindow), tasks_(tasks), ownerWindow_(ownerWindow), statusBar_(statusBar) {
    setObjectName(QStringLiteral("taskToastOverlay"));
    setAttribute(Qt::WA_NoSystemBackground);
    setFocusPolicy(Qt::NoFocus);
    setFixedWidth(kOverlayWidth);

    stackLayout_ = new QVBoxLayout(this);
    stackLayout_->setContentsMargins(0, 0, 0, 0);
    stackLayout_->setSpacing(8);

    overflowBar_ = new QFrame(this);
    overflowBar_->setObjectName(QStringLiteral("taskToastOverflowBar"));
    auto* overflowLayout = new QHBoxLayout(overflowBar_);
    overflowLayout->setContentsMargins(10, 5, 8, 5);
    overflowLayout->setSpacing(6);
    overflowLabel_ = new SingleLineStatusLabel(overflowBar_);
    overflowLabel_->setObjectName(QStringLiteral("taskToastOverflowLabel"));
    overflowLabel_->setProperty("i18nSkip", true);
    overflowExpandBtn_ = makeToastActionButton(
        overflowBar_, QStringLiteral("taskToastExpandAll"), quesail::trText(QStringLiteral("展开全部")));
    overflowDismissBtn_ = makeToastActionButton(
        overflowBar_, QStringLiteral("taskToastDismissAll"), quesail::trText(QStringLiteral("全部隐藏")));
    overflowLayout->addWidget(overflowLabel_, 1);
    overflowLayout->addWidget(overflowExpandBtn_);
    overflowLayout->addWidget(overflowDismissBtn_);
    stackLayout_->addWidget(overflowBar_);
    overflowBar_->hide();

    connect(overflowExpandBtn_, &QPushButton::clicked, this, [this] {
        emit openTaskCenterRequested({});
    });
    connect(overflowDismissBtn_, &QPushButton::clicked, this, &TaskToastOverlay::dismissAll);

    // Never pop persisted historical finished tasks at startup.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (const TaskInfo& task : tasks_.history()) {
        ToastRecord rec;
        rec.firstSeenMs = task.submittedAt.isValid() ? task.submittedAt.toMSecsSinceEpoch() : nowMs;
        if (!task.active())
            rec.dismissedTerminal = true;
        records_.insert(task.id, rec);
    }

    tickTimer_.setInterval(kTickIntervalMs);
    connect(&tickTimer_, &QTimer::timeout, this, [this] { processTick(kTickIntervalMs); });

    ownerWindow_.installEventFilter(this);
    applyOverflowTheme();
    hide();
}

void TaskToastOverlay::setHasOriginResolver(std::function<bool(const QString&)> resolver) {
    hasOrigin_ = std::move(resolver);
}

void TaskToastOverlay::setSuppressed(bool suppressed) {
    if (suppressed_ == suppressed)
        return;
    suppressed_ = suppressed;
    if (suppressed_)
        hide();
    else
        rebuildStack();
}

void TaskToastOverlay::retranslate() {
    overflowExpandBtn_->setText(quesail::trText(QStringLiteral("展开全部")));
    overflowDismissBtn_->setText(quesail::trText(QStringLiteral("全部隐藏")));
    rebuildStack();
}

void TaskToastOverlay::applyOverflowTheme() {
    const auto& c = quesail::activeThemeSpec().colors;
    overflowBar_->setStyleSheet(QStringLiteral(
        "QFrame#taskToastOverflowBar { background:%1; border:1px solid %2; border-radius:6px; }"
        "QLabel#taskToastOverflowLabel { color:%3; background:transparent; font-size:11px; }")
                                    .arg(c.bgSurface, c.border, c.textSecondary));
}

bool TaskToastOverlay::eventFilter(QObject* watched, QEvent* event) {
    if (watched == &ownerWindow_) {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
            reposition();
        } else if (event->type() == QEvent::Hide) {
            hide();
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TaskToastOverlay::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        applyOverflowTheme();
        for (TaskToastCard* card : cards_)
            card->applyTheme();
    }
}

qint64 TaskToastOverlay::taskElapsedMs(const TaskInfo& task, const ToastRecord& rec, qint64 nowMs) const {
    const qint64 startMs = task.submittedAt.isValid() ? task.submittedAt.toMSecsSinceEpoch() : rec.firstSeenMs;
    const qint64 endMs = (!task.active() && task.finishedAt.isValid())
        ? task.finishedAt.toMSecsSinceEpoch()
        : nowMs;
    return qMax<qint64>(0, endMs - startMs);
}

bool TaskToastOverlay::isTaskEligibleForDisplay(const TaskInfo& task, const ToastRecord& rec) const {
    if (task.active())
        return rec.runningCardShown && !rec.dismissedWhileActive;
    return !rec.dismissedTerminal;
}

void TaskToastOverlay::onTaskChanged(const QString& id) {
    if (id.isEmpty()) {
        // Bulk removal / clearFinished: prune missing task records.
        for (auto it = records_.begin(); it != records_.end();) {
            if (!tasks_.info(it.key()))
                it = records_.erase(it);
            else
                ++it;
        }
        rebuildStack();
        return;
    }
    const TaskInfo* task = tasks_.info(id);
    if (!task)
        return;
    auto it = records_.find(id);
    if (it == records_.end()) {
        ToastRecord rec;
        rec.firstSeenMs = QDateTime::currentMSecsSinceEpoch();
        if (!task->active())
            rec.dismissedTerminal = true;
        it = records_.insert(id, rec);
    }
    ensureTimerState();
    rebuildStack();
}

void TaskToastOverlay::onTaskFinished(const QString& id) {
    const TaskInfo* task = tasks_.info(id);
    if (!task)
        return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    ToastRecord& rec = records_[id];
    if (rec.firstSeenMs <= 0)
        rec.firstSeenMs = task->submittedAt.isValid() ? task->submittedAt.toMSecsSinceEpoch() : nowMs;
    rec.hovered = false;

    const qint64 elapsedMs = taskElapsedMs(*task, rec, nowMs);
    const bool hasArtifacts = !resolvedToastArtifacts(*task).isEmpty();
    const bool shouldShow = shouldPopupTaskCompletionToast(*task, rec.runningCardShown, elapsedMs, hasArtifacts);
    if (!shouldShow) {
        rec.dismissedTerminal = true;
        rec.autoDismissRemainingMs = 0;
    } else {
        // Re-pop even if dismissed while active!
        rec.dismissedTerminal = false;
        if (task->state == TaskState::Succeeded)
            rec.autoDismissRemainingMs = kSuccessAutoDismissMs;
        else if (task->state == TaskState::Cancelled)
            rec.autoDismissRemainingMs = kCancelledAutoDismissMs;
        else
            rec.autoDismissRemainingMs = 0; // Failed stays persistent until manually closed.
    }
    ensureTimerState();
    rebuildStack();
}

void TaskToastOverlay::dismissTask(const QString& id) {
    auto it = records_.find(id);
    if (it == records_.end())
        return;
    const TaskInfo* task = tasks_.info(id);
    if (task && task->active())
        it->dismissedWhileActive = true;
    else
        it->dismissedTerminal = true;
    it->hovered = false;
    it->autoDismissRemainingMs = 0;
    ensureTimerState();
    rebuildStack();
}

void TaskToastOverlay::dismissAll() {
    for (auto it = records_.begin(); it != records_.end(); ++it) {
        const TaskInfo* task = tasks_.info(it.key());
        if (task && task->active())
            it->dismissedWhileActive = true;
        else
            it->dismissedTerminal = true;
        it->hovered = false;
        it->autoDismissRemainingMs = 0;
    }
    ensureTimerState();
    rebuildStack();
}

QStringList TaskToastOverlay::visibleCardIds() const {
    return visibleOrder_;
}

void TaskToastOverlay::advanceTickForTest(int elapsedMs) {
    processTick(qMax(0, elapsedMs));
}

void TaskToastOverlay::processTick(int stepMs) {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    ++animationPhase_;
    bool needRebuild = false;

    for (auto it = records_.begin(); it != records_.end(); ++it) {
        const TaskInfo* task = tasks_.info(it.key());
        if (!task)
            continue;
        if (task->active()) {
            if (!it->runningCardShown && !it->dismissedWhileActive &&
                (nowMs - it->firstSeenMs >= kGracePeriodMs || stepMs >= kGracePeriodMs)) {
                it->runningCardShown = true;
                needRebuild = true;
            }
        } else if (!it->dismissedTerminal && it->autoDismissRemainingMs > 0 && !it->hovered) {
            it->autoDismissRemainingMs -= stepMs;
            if (it->autoDismissRemainingMs <= 0) {
                it->autoDismissRemainingMs = 0;
                it->dismissedTerminal = true;
                needRebuild = true;
            }
        }
    }

    ensureTimerState();
    if (needRebuild) {
        rebuildStack();
        return;
    }

    // Lightweight in-place update for active cards (elapsed clock + progress animation).
    if (!suppressed_ && isVisible()) {
        for (const QString& id : visibleOrder_) {
            const TaskInfo* task = tasks_.info(id);
            TaskToastCard* card = cards_.value(id);
            if (!task || !card || !task->active())
                continue;
            const auto rec = records_.value(id);
            const bool hasOrigin = hasOrigin_ && hasOrigin_(id);
            card->updateFrom(*task, taskElapsedMs(*task, rec, nowMs), animationPhase_, hasOrigin);
        }
    }
}

void TaskToastOverlay::ensureTimerState() {
    bool needsTick = false;
    for (auto it = records_.cbegin(); it != records_.cend(); ++it) {
        const TaskInfo* task = tasks_.info(it.key());
        if (!task)
            continue;
        if (task->active() && !it->dismissedWhileActive) {
            needsTick = true;
            break;
        }
        if (!task->active() && !it->dismissedTerminal && it->autoDismissRemainingMs > 0) {
            needsTick = true;
            break;
        }
    }
    if (needsTick && !tickTimer_.isActive())
        tickTimer_.start();
    else if (!needsTick && tickTimer_.isActive())
        tickTimer_.stop();
}

void TaskToastOverlay::rebuildStack() {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    QVector<TaskInfo> eligible;
    for (auto it = records_.cbegin(); it != records_.cend(); ++it) {
        const TaskInfo* task = tasks_.info(it.key());
        if (task && isTaskEligibleForDisplay(*task, it.value()))
            eligible.append(*task);
    }

    const ToastStackSlice slice = sliceToastStack(eligible, kMaxVisibleCards);
    hiddenOverflowCount_ = slice.hiddenCount;
    visibleOrder_.clear();
    for (const QString& id : slice.displayedTopToBottom)
        visibleOrder_.append(id);

    // Delete cards no longer visible.
    for (auto it = cards_.begin(); it != cards_.end();) {
        if (!visibleOrder_.contains(it.key())) {
            TaskToastCard* card = it.value();
            stackLayout_->removeWidget(card);
            card->deleteLater();
            it = cards_.erase(it);
        } else {
            ++it;
        }
    }

    // Overflow bar at index 0.
    if (slice.hiddenCount > 0) {
        overflowLabel_->setText(quesail::trText(QStringLiteral("还有 %1 个后台任务")).arg(slice.hiddenCount));
        overflowBar_->show();
    } else {
        overflowBar_->hide();
    }

    // Create / reorder / update visible cards.
    int insertIdx = 1; // Index 0 is overflowBar_.
    for (const QString& id : visibleOrder_) {
        const TaskInfo* task = tasks_.info(id);
        if (!task)
            continue;
        TaskToastCard* card = cards_.value(id);
        if (!card) {
            card = new TaskToastCard(id, this);
            card->onDismiss = [this](const QString& tid) { dismissTask(tid); };
            card->onCancel = [this](const QString& tid) { emit cancelRequested(tid); };
            card->onRestoreOrigin = [this](const QString& tid) { emit restoreOriginRequested(tid); };
            card->onInspectFailure = [this](const QString& tid) { emit inspectFailureRequested(tid); };
            card->onOpenCenter = [this](const QString& tid) { emit openTaskCenterRequested(tid); };
            card->onOpenArtifact = [this](const QString& tid, bool dir, const QPoint& pos) {
                emit openArtifactRequested(tid, dir, pos);
            };
            card->onHoverChanged = [this](const QString& tid, bool hovered) {
                if (auto it = records_.find(tid); it != records_.end())
                    it->hovered = hovered;
            };
            cards_.insert(id, card);
        }
        const int curIdx = stackLayout_->indexOf(card);
        if (curIdx != insertIdx) {
            if (curIdx >= 0)
                stackLayout_->removeWidget(card);
            stackLayout_->insertWidget(insertIdx, card);
        }
        const ToastRecord rec = records_.value(id);
        const bool hasOrigin = hasOrigin_ && hasOrigin_(id);
        card->updateFrom(*task, taskElapsedMs(*task, rec, nowMs), animationPhase_, hasOrigin);
        card->show();
        ++insertIdx;
    }

    if (visibleOrder_.isEmpty() || suppressed_ || !ownerWindow_.isVisible()) {
        hide();
        return;
    }
    stackLayout_->activate();
    adjustSize();
    reposition();
    show();
    raise();
}

void TaskToastOverlay::reposition() {
    if (visibleOrder_.isEmpty() || suppressed_)
        return;
    const int statusH = statusBar_.isVisible() ? statusBar_.height() : 0;
    const QSize targetSize(kOverlayWidth, sizeHint().height());
    resize(targetSize);
    const int x = qMax(8, ownerWindow_.width() - targetSize.width() - kOverlayMarginRight);
    const int y = qMax(8, ownerWindow_.height() - statusH - targetSize.height() - kOverlayMarginBottom);
    move(x, y);
    if (isVisible())
        raise();
}

} // namespace quesail::ui
